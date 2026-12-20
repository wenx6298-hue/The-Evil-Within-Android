#include "win.h"
#include <errno.h>
#include <time.h>
#include "theme.inc"

#define WINDOW_TOKEN 0x10010u
#define MONITOR_TOKEN 0x10020u
#define SYS_BRUSH 0x20000u
#define SYS_CURSOR 0x30000u
typedef struct { char name[256]; uint64_t proc, instance, style; } Class;
typedef struct {
    uint64_t hwnd,proc,parent,id,font,instance,data,style,exstyle;
    int x,y,width,height;
    unsigned tid,start,end,limit,top_line;
    bool visible,update,enabled,edit,erase;
    char name[256];
    char *text;
} Panel;
struct WinWindow {
    Class classes[64];
    char *atoms[2][256];
    unsigned n;
    Panel panels[32];
    uint64_t focus,foreground;
    uint64_t cursor;
    int cursor_shown;
};
static WinWindow *ui(CPU *c) {
    LOCK(W);
    if (!W->ui) W->ui=calloc(1,sizeof *W->ui);
    WinWindow *u=W->ui;
    UNLOCK(W);
    if (!u) r_fault(c,SITE,"window state allocation");
    return u;
}
static Panel *panel(CPU *c,uint64_t h) {
    WinWindow *u=ui(c);
    unsigned index=(h-WINDOW_TOKEN)>>8;
    if (!h || index>=LEN(u->panels) || u->panels[index].hwnd!=h) return NULL;
    return &u->panels[index];
}
static uint64_t active(CPU *c) { return W->has_display?ui(c)->foreground:0; }
void w_ui_close(WinProcess *p) {
    w_gdi_close(p);
    if (!p->ui) return;
    for (unsigned i=0;i<LEN(p->ui->panels);i++) free(p->ui->panels[i].text);
    for (unsigned a=0;a<2;a++)
        for (unsigned i=0;i<LEN(p->ui->atoms[a]);i++) free(p->ui->atoms[a][i]);
    free(p->ui);
    p->ui=NULL;
}
static void register_atom(CPU *c,bool clipboard) {
    const char *name;
    size_t n;
    if (!w_ansi(c,A(0),&name,&n) || !n || n>255) FAIL(87,0);
    WinWindow *u=ui(c);
    char **atoms=u->atoms[clipboard];
    LOCK(W);
    for (unsigned i=0;i<LEN(u->atoms[0]);i++) {
        if (!atoms[i]) {
            atoms[i]=strdup(name);
            if (!atoms[i]) break;
        }
        if (!strcasecmp(atoms[i],name)) { UNLOCK(W); RET(0xc000+i); }
    }
    UNLOCK(W); FAIL(8,0);
}
W_API(user32, RegisterWindowMessageA) { register_atom(c,false); }
W_API(user32, RegisterClipboardFormatA) { register_atom(c,true); }
static uint64_t default_token(CPU *c) {
    for (unsigned i=0;i<M->loader->host_count;i++)
        if (!strcmp(M->loader->host[i].library,"user32.dll") &&
            !strcmp(M->loader->host[i].symbol,"DefWindowProcA")) return R_HOST_BASE+16*i;
    r_fault(c,SITE,"missing default window procedure");
}
static uint64_t send_to(CPU *c,Panel *v,unsigned msg,uint64_t wp,uint64_t lp);
static void destroy(CPU *c,Panel *v);
static uint64_t message(CPU *c,Panel *v,unsigned msg,uint64_t wp,uint64_t lp) {
    if (!v) return 0;
    size_t n=strlen(v->text);
    switch(msg) {
    case 0x81: case 0x84: return 1;
    case 0x10: destroy(c,v); return 0;
    case 0x0f: v->update=v->erase=false; return 0;
    case 0x0e: return n;
    case 0x0d: {
        if (!wp || !w_ptr(c,lp,wp,true)) return 0;
        size_t len=n<wp?n:wp-1;
        memcpy((void *)lp,v->text,len); wr8(lp+len,0);
        return len;
    }
    case 0x0c: case 0xc2: { // WM_SETTEXT / EM_REPLACESEL
        size_t size=0; const char *s="";
        if (lp && !w_ansi(c,lp,&s,&size)) return 0;
        size_t a=msg==0xc2?v->start:0,b=msg==0xc2?v->end:n;
        if (b<a || b>n || size+n-(b-a)>1048576) return 0;
        char *next=malloc(size+n-(b-a)+1);
        if (!next) return 0;
        memcpy(next,v->text,a);
        memcpy(next+a,s,size);
        memcpy(next+a+size,v->text+b,n-b+1);
        free(v->text); v->text=next;
        v->start=v->end=msg==0xc2?a+size:0;
        v->update=true;
        if (v->edit && size) w_trace(M,"CONSOLE hwnd=%#lx text=%.1200s",v->hwnd,s);
        return msg==0x0c;
    }
    case 0x30: v->font=wp; return 0;
    case 0x31: return v->font;
    case 0xb1: { // EM_SETSEL
        unsigned a=(int32_t)wp<0?v->end:wp>n?n:wp;
        unsigned b=(int32_t)wp<0?a:lp>n?n:lp;
        v->start=a<b?a:b; v->end=a<b?b:a;
        return 0;
    }
    case 0xb0: // EM_GETSEL
        if (wp && w_ptr(c,wp,4,true)) wr32(wp,v->start);
        if (lp && w_ptr(c,lp,4,true)) wr32(lp,v->end);
        return v->end>65535?UINT32_MAX:v->start|(v->end<<16);
    case 0xc5: v->limit=wp?(unsigned)wp:UINT32_MAX; return 0;
    case 0xba: {
        unsigned lines=1;
        for (size_t i=0;i<n;i++) if (v->text[i]=='\n') lines++;
        return lines;
    }
    case 0xb6: case 0xb7: {
        unsigned max=message(c,v,0xba,0,0)-1;
        int64_t dest=msg==0xb6?(int64_t)v->top_line+(int32_t)lp:max;
        v->top_line=dest<0?0:dest>max?max:dest;
        return msg==0xb6;
    }
    default:
        if (v->edit && msg>=0xb0 && msg<=0xdf) w_stop(c,"unsupported edit control message");
        return 0; // unprocessed messages for the borderless desktop
    }
}
static uint64_t invoke(CPU *c, uint64_t proc, uint64_t hwnd, uint32_t msg, uint64_t wp, uint64_t lp) {
    if (proc>=R_HOST_BASE && proc==default_token(c)) return message(c,panel(c,hwnd),msg,wp,lp);
    uint64_t args[]={hwnd,msg,wp,lp};
    return r_callback(c,proc,args,4);
}
static uint64_t send_to(CPU *c,Panel *v,unsigned msg,uint64_t wp,uint64_t lp) {
    return invoke(c,v->proc,v->hwnd,msg,wp,lp);
}
static void destroy(CPU *c,Panel *v) {
    WinWindow *u=ui(c);
    send_to(c,v,2,0,0);
    for (unsigned i=0;i<LEN(u->panels);i++)
        if (u->panels[i].parent==v->hwnd) destroy(c,&u->panels[i]);
    send_to(c,v,0x82,0,0);
    if (u->focus==v->hwnd) u->focus=0;
    if (u->foreground==v->hwnd) u->foreground=0;
    LOCK(W);
    if (W->input_hwnd==v->hwnd) { W->input_hwnd=0; W->input_tid=0; }
    if (W->capture_hwnd==v->hwnd) W->capture_hwnd=0;
    UNLOCK(W);
    free(v->text); *v=(Panel){0};
}
static void register_class(CPU *c, bool ex) {
    uint64_t p=A(0);
    if (!w_ptr(c,p,ex?80:72,false) || (ex && rd32(p)!=80)) FAIL(87,0);
    WinWindow *u=ui(c);
    Class cl={.proc=rd64(p+8),.instance=rd64(p+24),.style=rd32(p+(ex?4:0))};
    if (!w_string(c,rd64(p+64),false,cl.name,sizeof cl.name) || !cl.proc) FAIL(87,0);
    r_require_guest(c,cl.proc,SITE);
    for (unsigned i=0;i<u->n;i++) if (!strcasecmp(u->classes[i].name,cl.name)) FAIL(1410,0);
    if (u->n==LEN(u->classes)) FAIL(8,0);
    u->classes[u->n++]=cl;
    w_trace(M,"CLASS name=%s wndproc=%#lx",cl.name,cl.proc);
    RET(0xc000+u->n-1);
}
W_API(user32, RegisterClassA) { register_class(c,false); }
W_API(user32, RegisterClassExA) { register_class(c,true); }
static void focus(CPU *c,Panel *v) {
    WinWindow *u=ui(c);
    uint64_t old=u->focus, h=v?v->hwnd:0;
    if (old==h) return;
    u->focus=h;
    Panel *prev=panel(c,old);
    if (prev) send_to(c,prev,8,h,0);
    if (v && u->focus==h) send_to(c,v,7,old,0);
}
static void activate(CPU *c,Panel *v) {
    WinWindow *u=ui(c);
    uint64_t old=u->foreground,h=v?v->hwnd:0;
    if (old==h) return;
    u->foreground=h;
    Panel *prev=panel(c,old);
    if (prev) send_to(c,prev,6,0,h);
    if (v) send_to(c,v,6,1,old);
    if (u->foreground==h) focus(c,v);
}
static void show(CPU *c,Panel *v,unsigned cmd) {
    bool visible=cmd!=0;
    bool change=visible!=v->visible;
    v->visible=visible;
    if (visible) v->style|=0x10000000;
    else v->style&=~0x10000000ull;
    if (change) {
        v->update=visible;
        send_to(c,v,0x18,visible,0);
    }
    if (!v->parent && visible && cmd!=4 && cmd!=7 && cmd!=8) activate(c,v);
    if (!visible && active(c)==v->hwnd) activate(c,NULL);
}
W_API(user32, CreateWindowExA) {
    WinWindow *u=ui(c);
    if (!W->has_display) FAIL(1400,0);
    uint64_t parent=A(8);
    bool child=(D(3)&0x40000000)!=0;
    if ((child || parent) && !panel(c,parent)) FAIL(1400,0);
    Class *cl=NULL;
    char name[256]="";
    if (A(1)<65536) {
        if (D(1)-0xc000u<u->n) cl=&u->classes[D(1)-0xc000u];
        if (cl) strcpy(name,cl->name);
    } else {
        if (!w_string(c,A(1),false,name,sizeof name)) FAIL(87,0);
        for (unsigned i=0;i<u->n;i++) if (!strcasecmp(u->classes[i].name,name)) cl=&u->classes[i];
    }
    bool edit=!strcasecmp(name,"edit");
    if (!cl && !edit && strcasecmp(name,"button") && strcasecmp(name,"static")) {
        w_trace(M,"WINDOW unknown class=%s",name);
        FAIL(1407,0);
    }
    unsigned i=0;
    while (i<LEN(u->panels) && u->panels[i].hwnd) i++;
    if (i==LEN(u->panels)) FAIL(8,0);
    const char *title=""; size_t len=0;
    if (A(2) && !w_ansi(c,A(2),&title,&len)) FAIL(87,0);
    uint64_t h=WINDOW_TOKEN+(i<<8);
    Panel *v=&u->panels[i];
    uint64_t old=c->rsp, data=(old-80)&~15ull;
    if (!r_in_span(data,80,c->stack_lo,c->stack_hi)) r_fault(c,SITE,"CREATESTRUCT stack");
    *v=(Panel){.hwnd=h,.proc=cl?cl->proc:default_token(c),.tid=T->tid,.parent=parent,
        .id=A(9),.instance=A(10),.style=D(3),.exstyle=D(0),.enabled=!(D(3)&0x08000000),
        .edit=edit,.text=strndup(title,len),.x=S(4),.y=S(5),.width=S(6),.height=S(7)};
    if (!v->text) { *v=(Panel){0}; FAIL(8,0); }
    strcpy(v->name,name);
    if (v->x==INT32_MIN) v->x=v->y=0;
    if (v->width==INT32_MIN) { v->width=W->width; v->height=W->height; }
    bool visible=(D(3)&0x10000000)!=0;
    wr64(data,A(11)); wr64(data+8,v->instance); wr64(data+16,v->id); wr64(data+24,parent);
    wr32(data+32,v->height); wr32(data+36,v->width); wr32(data+40,v->y); wr32(data+44,v->x);
    wr64(data+48,v->style); wr64(data+56,A(2)); wr64(data+64,A(1)); wr64(data+72,v->exstyle);
    c->rsp=data;
    bool ok=(uint32_t)send_to(c,v,0x81,0,data) && (int32_t)send_to(c,v,1,0,data)!=-1;
    c->rsp=old;
    if (!ok || !v->hwnd) { free(v->text); *v=(Panel){0}; FAIL(1400,0); }
    send_to(c,v,5,0,(uint16_t)v->width|((uint32_t)v->height<<16));
    send_to(c,v,3,0,(uint16_t)v->x|((uint32_t)v->y<<16));
    if (visible) show(c,v,1);
    w_trace(M,"WINDOW hwnd=%#lx display=%d size=%dx%d parent=%#lx class=%s title=%.100s visible=%d",
            h,W->has_display,v->width,v->height,parent,name,title,v->visible);
    RET(h);
}
W_API(user32, DestroyWindow) {
    Panel *v=panel(c,A(0));
    if (!v || T->tid!=v->tid) FAIL(1400,0);
    destroy(c,v); RET(1);
}
W_API(user32, DefWindowProcA) { RET(message(c,panel(c,A(0)),D(1),A(2),A(3))); }
W_API(user32, CallWindowProcA) { RET(invoke(c,A(0),A(1),D(2),A(3),A(4))); }
W_API(user32, SendMessageA) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    if (T->tid!=v->tid) w_stop(c,"cross-thread SendMessage");
    RET(send_to(c,v,D(1),A(2),A(3)));
}
static void window_long(CPU *c,bool write,bool ptr) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    uint64_t *slot=NULL;
    switch (S(1)) {
    case -4:
        if (!ptr) FAIL(87,0);
        if (write && A(2)!=default_token(c)) r_require_guest(c,A(2),SITE);
        slot=&v->proc; break;
    case -6: slot=&v->instance; break;
    case -8: if (write) FAIL(50,0); slot=&v->parent; break;
    case -12: slot=&v->id; break;
    case -16: slot=&v->style; ptr=false; break;
    case -20: slot=&v->exstyle; ptr=false; break;
    case -21: slot=&v->data; break;
    default: FAIL(1413,0);
    }
    uint64_t old=*slot;
    if (write) *slot=ptr?A(2):D(2);
    RET(ptr?old:(uint32_t)old);
}
W_API(user32, SetWindowLongPtrA) { window_long(c,true,true); }
W_API(user32, SetWindowLongA) { window_long(c,true,false); }
W_API(user32, GetWindowLongPtrA) { window_long(c,false,true); }
W_API(user32, GetWindowLongA) { window_long(c,false,false); }
W_API(user32, IsWindow) { RET(panel(c,A(0))!=NULL || (A(0)==0x10001 && W->has_display)); }
W_API(user32, ShowWindow) {
    Panel *v=panel(c,A(0));
    if (!v || D(1)>11) FAIL(1400,0);
    bool was=v->visible;
    show(c,v,D(1)); RET(was);
}
W_API(user32, UpdateWindow) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    if (v->update && v->visible) send_to(c,v,0xf,0,0);
    RET(1);
}
W_API(user32, IsWindowVisible) {
    Panel *v=panel(c,A(0));
    while (v && v->visible && v->parent) v=panel(c,v->parent);
    RET(v && v->visible);
}
W_API(user32, IsWindowEnabled) { Panel *v=panel(c,A(0)); RET(v && v->enabled); }
W_API(user32, GetParent) { Panel *v=panel(c,A(0)); RET(v?v->parent:0); }
W_API(user32, GetAncestor) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    unsigned flags=D(1);
    if (flags==1) RET((v->style&0x40000000)?v->parent:0x10001);
    if (flags!=2 && flags!=3) FAIL(87,0);
    while (v && v->parent && (flags==3 || (v->style&0x40000000))) v=panel(c,v->parent);
    RET(v?v->hwnd:0);
}
W_API(user32, EnumThreadWindows) {
    WinWindow *u=ui(c);
    uint64_t windows[LEN(u->panels)],proc=A(1),param=A(2);
    unsigned count=0,tid=D(0);
    if (!proc) FAIL(87,0);
    for (unsigned i=0;i<LEN(u->panels);i++) {
        Panel *v=&u->panels[i];
        if (v->hwnd && v->tid==tid && !(v->style&0x40000000)) windows[count++]=v->hwnd;
    }
    if (!count) RET(0);
    while (count) {
        uint64_t args[]={windows[--count],param};
        Panel *v=panel(c,args[0]);
        if (v && v->tid==tid && !(uint32_t)r_callback(c,proc,args,2)) RET(0);
    }
    RET(1);
}
W_API(user32, SetWindowTextA) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    if (v->tid!=T->tid) w_stop(c,"cross-thread WM_SETTEXT");
    bool ok=send_to(c,v,0xc,0,A(1))!=0;
    if (ok && v->text) {
        w_trace(M,"CAPTION hwnd=%#lx text=%.1200s",v->hwnd,v->text);
        if (!strcasecmp(v->name,"static")) {
            LOCK(W);
            snprintf(W->caption,sizeof W->caption,"%s",v->text);
            UNLOCK(W);
        }
    }
    RET(ok);
}
W_API(user32, GetActiveWindow) {
    Panel *v=panel(c,active(c)); RET(v && v->tid==T->tid?v->hwnd:0);
}
W_API(user32, GetForegroundWindow) { RET(active(c)); }
W_API(user32, SetForegroundWindow) {
    Panel *v=panel(c,A(0));
    if (!v || v->parent || !v->visible || v->tid!=T->tid) FAIL(1400,0);
    activate(c,v); RET(active(c)==v->hwnd);
}
W_API(user32, SetActiveWindow) {
    Panel *v=panel(c,A(0)); uint64_t old=active(c);
    if (A(0) && (!v || v->parent || v->tid!=T->tid)) FAIL(1400,0);
    activate(c,v); RET(old);
}
W_API(user32, GetFocus) { RET(ui(c)->focus); }
W_API(user32, SetFocus) {
    Panel *v=panel(c,A(0));
    if (A(0) && (!v || !v->enabled || v->tid!=T->tid)) FAIL(1400,0);
    uint64_t old=ui(c)->focus; focus(c,v); RET(old);
}
W_API(user32, GetDesktopWindow) { RET(W->has_display?0x10001:0); }
// Shared Android PointerIcon resource IDs. The handle is an opaque index,
// never the address of an Android object or a guest executable stub.
static const struct { uint16_t id, type; } cursors[]={
    {32512,1000},{32513,1008},{32514,1004},{32515,1007},
    {32642,1017},{32643,1016},{32644,1014},{32645,1015},{32646,1013},
    {32648,1012},{32649,1002},{32650,1004},{32651,1003}
};
W_API(user32, LoadCursorA) {
    if (!A(0)) for (unsigned i=0;i<LEN(cursors);i++)
        if (cursors[i].id==A(1)) RET(SYS_CURSOR+i);
    FAIL(1814,0);
}
W_API(user32, LoadCursorW) { w_user32_LoadCursorA(c); }
static void update_cursor(CPU *c,int delta) {
    WinWindow *u=ui(c);
    if (!delta && A(0) && A(0)-SYS_CURSOR>=LEN(cursors)) FAIL(1402,0);
    LOCK(W);
    uint64_t old=u->cursor;
    if (!delta) u->cursor=A(0);
    int visible=(u->cursor_shown+=delta);
    unsigned type=visible<0 || !u->cursor?0:cursors[u->cursor-SYS_CURSOR].type;
    UNLOCK(W);
    bool applied=W->set_pointer && W->set_pointer(type);
    w_trace(M,"CURSOR type=%u count=%d posted=%d",type,visible,applied);
    if (W->set_pointer && !applied) w_stop(c,"pointer dispatch");
    if (delta) RET(visible);
    RET(old);
}
W_API(user32, SetCursor) { update_cursor(c,0); }
W_API(user32, ShowCursor) { update_cursor(c,D(0)?1:-1); }
W_API(user32, GetCursorPos) {
    if (!W->has_display || !w_ptr(c,A(0),8,true)) FAIL(87,0);
    LOCK(W); wr32(A(0),W->cursor_x); wr32(A(0)+4,W->cursor_y); UNLOCK(W);
    RET(1);
}
W_API(user32, SetCursorPos) {
    if (!W->has_display || W->width<=0 || W->height<=0) FAIL(1400,0);
    int x=S(0),y=S(1);
    LOCK(W);
    W->cursor_x=x<0?0:x>=W->width?W->width-1:x;
    W->cursor_y=y<0?0:y>=W->height?W->height-1:y;
    UNLOCK(W); RET(1);
}
W_API(user32, SetCapture) {
    Panel *v=panel(c,A(0));
    if (!v || v->tid!=T->tid) FAIL(1400,0);
    uint64_t prev=W->capture_hwnd;
    W->capture_hwnd=A(0);
    if (prev && prev!=A(0)) send_to(c,panel(c,prev),0x215,0,A(0));
    RET(prev);
}
W_API(user32, GetCapture) {
    Panel *v=panel(c,W->capture_hwnd);
    RET(v && v->tid==T->tid?v->hwnd:0);
}
W_API(user32, ReleaseCapture) {
    Panel *v=panel(c,W->capture_hwnd);
    if (!v || v->tid!=T->tid) FAIL(1400,0);
    W->capture_hwnd=0;
    send_to(c,v,0x215,0,0);
    RET(1);
}
W_API(user32, GetSysColor) {
    RET(D(0)<LEN(colors) && colors[D(0)]>=0?colors[D(0)]:0);
}
W_API(user32, GetSysColorBrush) {
    RET(D(0)<LEN(colors) && colors[D(0)]>=0?SYS_BRUSH+D(0):0);
}
bool w_system_brush(uint64_t h,uint32_t *color) {
    if (h-SYS_BRUSH>=LEN(colors) || colors[h-SYS_BRUSH]<0) return false;
    *color=colors[h-SYS_BRUSH]; return true;
}
W_API(user32, GetSystemMetrics) {
    if (D(0)<LEN(sizes) && sizes[D(0)]>=0) RET(sizes[D(0)]);
    switch(D(0)) {
    case 0: case 16: case 61: case 78: RET(W->width);
    case 1: case 17: case 62: case 79: RET(W->height);
    case 80: RET(W->has_display);
    case 76: case 77: case 23: case 67: case 43: case 0x1000: RET(0);
    default: FAIL(50,0);
    }
}
static void rect(CPU *c,bool client) {
    Panel *v=panel(c,A(0));
    if (!v && !(W->has_display && A(0)==0x10001)) FAIL(1400,0);
    if (!w_ptr(c,A(1),16,true)) FAIL(87,0);
    int x=0,y=0,width=W->width,height=W->height;
    if (v) {
        width=v->width; height=v->height;
        if (!client) while (v) { x+=v->x; y+=v->y; v=panel(c,v->parent); }
    }
    wr32(A(1),x); wr32(A(1)+4,y); wr32(A(1)+8,x+width); wr32(A(1)+12,y+height); RET(1);
}
W_API(user32, GetClientRect) { rect(c,true); }
W_API(user32, GetWindowRect) { rect(c,false); }
static void adjust_rect(CPU *c,unsigned ex) {
    if (!w_ptr(c,A(0),16,true)) FAIL(87,0);
    unsigned style=D(1);
    uint32_t x=0,y=0;
    if (style&0x40000) { x=sizes[32]; y=sizes[33]; }
    else if (style&0x400000 || ex&1) { x=sizes[7]; y=sizes[8]; }
    else if (style&0x800000) { x=sizes[5]; y=sizes[6]; }
    if (ex&0x200) { x+=sizes[45]; y+=sizes[46]; }
    uint32_t top=y+(D(2)?sizes[15]:0);
    if ((style&0xc00000)==0xc00000) top+=sizes[ex&0x80?51:4];
    uint64_t p=A(0);
    wr32(p,rd32(p)-x); wr32(p+4,rd32(p+4)-top);
    wr32(p+8,rd32(p+8)+x); wr32(p+12,rd32(p+12)+y);
    RET(1);
}
W_API(user32, AdjustWindowRect) { adjust_rect(c,0); }
W_API(user32, AdjustWindowRectEx) { adjust_rect(c,D(3)); }
W_API(user32, MonitorFromWindow) {
    RET(W->has_display && (panel(c,A(0)) || D(1))?MONITOR_TOKEN:0);
}
W_API(user32, GetMonitorInfoA) {
    if (!W->has_display || A(0)!=MONITOR_TOKEN || !w_ptr(c,A(1),40,true)) FAIL(87,0);
    uint64_t p=A(1); unsigned size=rd32(p);
    if ((size!=40 && size!=72) || !w_ptr(c,p,size,true)) FAIL(87,0);
    memset((void *)(p+4),0,size-4);
    wr32(p+12,W->width); wr32(p+16,W->height);
    wr32(p+28,W->width); wr32(p+32,W->height); wr32(p+36,1);
    if (size==72) strcpy((char *)(p+40),"\\\\.\\DISPLAY1");
    RET(1);
}
W_API(user32, GetDC) {
    if (!W->has_display || (A(0) && A(0)!=0x10001 && !panel(c,A(0)))) FAIL(1400,0);
    RET(w_screen_dc(c,A(0)));
}
// The Android guest has one borderless client, so its window DC covers
// the same surface. A null HWND requests the entire active display.
W_API(user32, GetWindowDC) { w_user32_GetDC(c); }
W_API(user32, ReleaseDC) {
    if (!w_release_dc(c,A(0),A(1))) FAIL(6,0);
    RET(1);
}
W_API(gdi32, GetDeviceCaps) {
    if (!w_valid_dc(c,A(0))) FAIL(6,0);
    switch(D(1)) {
    case 2: RET(1);
    case 8: case 118: RET(W->width);
    case 10: case 117: RET(W->height);
    case 12: RET(32);
    case 14: RET(1);
    case 88: case 90: RET(96);
    case 116: RET((unsigned)(W->hz+0.5f));
    default: FAIL(50,0);
    }
}

static void post(CPU *c, uint64_t hwnd, uint32_t id, uint64_t wp, uint64_t lp) {
    if (hwnd && !panel(c,hwnd)) FAIL(1400,0);
    LOCK(W);
    if (W->queued==LEN(W->queue)) { UNLOCK(W); FAIL(1816,0); }
    W->queue[W->queued++]=(Msg){.hwnd=hwnd,.id=id,.wp=wp,.lp=lp,.time=w_clock()/1000000};
    w_signal(W); UNLOCK(W); RET(1);
}
W_API(user32, PostMessageA) { post(c,A(0),D(1),A(2),A(3)); }
W_API(user32, PostThreadMessageA) {
    if (D(0)!=W->main->win->tid) FAIL(1444,0);
    post(c,0,D(1),A(2),A(3));
}
W_API(user32, PostQuitMessage) { post(c,0,18,D(0),0); }
W_API(user32, InvalidateRect) {
    WinWindow *u=ui(c);
    uint64_t h=A(0);
    if (h && !panel(c,h)) FAIL(1400,0);
    if (A(1) && !w_ptr(c,A(1),16,false)) FAIL(87,0);
    // The Android surface redraws its full client. Coalesce invalidations
    // until WM_PAINT runs. A null HWND addresses all local windows.
    unsigned invalidated=0;
    LOCK(W);
    for (unsigned i=0;i<LEN(u->panels);i++) {
        Panel *v=&u->panels[i];
        if (!v->hwnd || (h && v->hwnd!=h)) continue;
        if (A(1) && ((int32_t)rd32(A(1)+8)<=0 || (int32_t)rd32(A(1)+12)<=0 ||
                    (int32_t)rd32(A(1))>=v->width || (int32_t)rd32(A(1)+4)>=v->height)) continue;
        v->update=true;
        v->erase|=D(2)!=0;
        invalidated++;
    }
    w_signal(W);
    UNLOCK(W);
    if (W->verbose_api) w_trace(M,"INVALIDATE hwnd=%#lx windows=%u erase=%u",h,invalidated,D(2));
    RET(1);
}
W_API(user32, BeginPaint) {
    Panel *v=panel(c,A(0));
    if (!v || v->tid!=T->tid) FAIL(1400,0);
    if (!w_ptr(c,A(1),72,true)) FAIL(87,0);
    uint64_t dc=w_screen_dc(c,v->hwnd);
    if (!dc) FAIL(8,0);
    memset(PTR(1),0,72); wr64(A(1),dc);
    if (v->update) {
        wr32(A(1)+8,v->erase); wr32(A(1)+20,v->width); wr32(A(1)+24,v->height);
        v->update=v->erase=false;
    }
    RET(dc);
}
W_API(user32, EndPaint) {
    if (!w_ptr(c,A(1),72,false) || !w_release_dc(c,A(0),rd64(A(1)))) FAIL(6,0);
    RET(1);
}
static void receive(CPU *c, bool block) {
    if (!w_ptr(c,A(0),sizeof(Msg),true)) FAIL(87,block?UINT32_MAX:0);
    bool remove=block || (D(4)&1);
    struct timespec end;
    if (block) { clock_gettime(CLOCK_REALTIME,&end); end.tv_sec+=3; }
    LOCK(W);
    for (;;) {
        for (unsigned i=0;i<W->queued;i++) {
            Msg m=W->queue[i];
            if (m.hwnd && m.hwnd==W->input_hwnd && W->input_tid!=T->tid) continue;
            if (m.id!=18 && ((A(1) && (A(1)==INVALID?m.hwnd!=0:m.hwnd!=A(1))) ||
                ((D(2)||D(3)) && (m.id<D(2) || m.id>D(3))))) continue;
            memcpy(PTR(0),&m,sizeof m);
            if (remove) memmove(W->queue+i,W->queue+i+1,(--W->queued-i)*sizeof m);
            W->message_time=m.time;
            UNLOCK(W); RET(!block || m.id!=18);
        }
        if (W->ui && W->input_hwnd && T->tid==W->input_tid &&
            (!A(1) || A(1)==W->input_hwnd) && ((!D(2) && !D(3)) || (D(2)<=15 && D(3)>=15))) {
            Panel *v=&W->ui->panels[(W->input_hwnd-WINDOW_TOKEN)>>8];
            if (v->visible && v->update) {
                Msg paint={.hwnd=v->hwnd,.id=15,.time=w_clock()/1000000};
                memcpy(PTR(0),&paint,sizeof paint);
                W->message_time=paint.time;
                UNLOCK(W); RET(1);
            }
        }
        if (!block || W->stopping) break;
        if (pthread_cond_timedwait(&W->changed,&W->lock,&end)==ETIMEDOUT) {
            UNLOCK(W);
            // No fabricated WM_QUIT or key press to dismiss a guest dialog.
            w_stop(c,"GetMessageA idle for 3s, diagnostic input boundary");
        }
    }
    UNLOCK(W);
    if (block) FAIL(995,UINT32_MAX);
    RET(0);
}
W_API(user32, PeekMessageA) { receive(c,false); }
W_API(user32, GetMessageA) { receive(c,true); }
W_API(user32, GetMessageTime) { RET(W->message_time); }
W_API(user32, DispatchMessageA) {
    if (!w_ptr(c,A(0),sizeof(Msg),false)) FAIL(87,0);
    Msg m; memcpy(&m,PTR(0),sizeof m);
    if (!m.hwnd) RET(0);
    Panel *v=panel(c,m.hwnd);
    if (!v || v->tid!=T->tid) FAIL(1400,0);
    if (m.id>=0x100 && m.id<=0x102)
        w_trace(M,"KEY_DISPATCH hwnd=%#lx msg=%#x wp=%lu lp=%#lx",m.hwnd,m.id,m.wp,m.lp);
    RET(send_to(c,v,m.id,m.wp,m.lp));
}
W_API(user32, TranslateMessage) {
    if (!w_ptr(c,A(0),sizeof(Msg),false)) FAIL(87,0);
    Msg m; memcpy(&m,PTR(0),sizeof m);
    if (m.id!=0x100 && m.id!=0x101 && m.id!=0x104 && m.id!=0x105) RET(0);
    // The Activity maps only unmodified Latin letters, digits and menu keys.
    // Arrow keys generate WM_KEY* but no WM_CHAR.
    if (m.id==0x100) {
        unsigned k=m.wp;
        if (k>='A' && k<='Z') k+='a'-'A';
        if ((k>='a' && k<='z') || (k>='0' && k<='9') || k==8 || k==9 || k==13 || k==27 || k==32) {
            post(c,m.hwnd,0x102,k,m.lp);
            return;
        }
    }
    RET(1);
}
W_API(user32, MessageBoxA) {
    char text[1536],title[128];
    if (!A(1) || !w_string(c,A(1),false,text,sizeof text)) strcpy(text,"<missing or oversized>");
    if (!A(2) || !w_string(c,A(2),false,title,sizeof title)) strcpy(title,"<untitled>");
    w_trace(M,"MESSAGEBOX caption=%s text=%s",title,text);
    w_stop(c,"modal dialog requires user input");
}

typedef struct { int32_t left,top,right,bottom; } Rect;
static bool empty(Rect r) { return r.right<=r.left || r.bottom<=r.top; }
static Rect intersect(Rect a,Rect b) {
    Rect v={a.left>b.left?a.left:b.left,a.top>b.top?a.top:b.top,
            a.right<b.right?a.right:b.right,a.bottom<b.bottom?a.bottom:b.bottom};
    return empty(v)?(Rect){0}:v;
}
W_API(user32, SetRectEmpty) {
    if (!w_ptr(c,A(0),16,true)) FAIL(87,0);
    memset(PTR(0),0,16); RET(1);
}
W_API(user32, SetRect) {
    if (!w_ptr(c,A(0),16,true)) FAIL(87,0);
    *(Rect *)PTR(0)=(Rect){S(1),S(2),S(3),S(4)}; RET(1);
}
W_API(user32, CopyRect) {
    if (!w_ptr(c,A(0),16,true) || !w_ptr(c,A(1),16,false)) FAIL(87,0);
    memmove(PTR(0),PTR(1),16); RET(1);
}
W_API(user32, IsRectEmpty) {
    RET(!w_ptr(c,A(0),16,false) || empty(*(Rect *)PTR(0)));
}
W_API(user32, IntersectRect) {
    if (!w_ptr(c,A(0),16,true) || !w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),16,false)) FAIL(87,0);
    Rect r=intersect(*(Rect *)PTR(1),*(Rect *)PTR(2));
    *(Rect *)PTR(0)=r;
    RET(!empty(r));
}
W_API(user32, EnumDisplayMonitors) {
    if (!W->has_display || (A(0) && !w_valid_dc(c,A(0)))) FAIL(6,0);
    Rect r={0,0,W->width,W->height};
    if (A(1)) {
        if (!w_ptr(c,A(1),16,false)) FAIL(87,0);
        r=intersect(r,*(Rect *)PTR(1));
        if (empty(r)) RET(1);
    }
    uint64_t old=c->rsp,buf=(old-sizeof r)&~15ull,proc=A(2),args[]={MONITOR_TOKEN,A(0),buf,A(3)};
    if (!r_in_span(buf,sizeof r,c->stack_lo,c->stack_hi)) r_fault(c,SITE,"monitor callback stack");
    c->rsp=buf;
    memcpy((void *)buf,&r,sizeof r);
    bool ok=(uint32_t)r_callback(c,proc,args,4)!=0;
    c->rsp=old; RET(ok);
}
W_API(dwmapi, DwmIsCompositionEnabled) {
    if (!w_ptr(c,A(0),4,true)) RET(0x80070057u);
    // There is no DWM desktop in the Android host.
    wr32(A(0),0); RET(0);
}

bool w_main_window(CPU *c,uint64_t hwnd) {
    Panel *v=panel(c,hwnd);
    return v && !v->parent && !(v->style&0x40000000);
}
W_API(user32, GetWindowThreadProcessId) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    if (A(1)) {
        if (!w_ptr(c,A(1),4,true)) FAIL(87,0);
        wr32(A(1),getpid());
    }
    RET(v->tid);
}
W_API(user32, AttachThreadInput) {
    if (!D(0) || !D(1) || D(0)==D(1)) FAIL(87,0);
    w_trace(M,"INPUT cannot attach distinct queues %u %u",D(0),D(1));
    FAIL(50,0);
}
W_API(user32, SetWindowPos) {
    Panel *v=panel(c,A(0));
    if (!v || v->tid!=T->tid) FAIL(1400,0);
    unsigned flags=D(6);
    if (!(flags&4) && A(1)>1 && A(1)<INVALID-1) FAIL(50,0);
    uint64_t old=c->rsp,buf=(old-40)&~15ull;
    if (!r_in_span(buf,40,c->stack_lo,c->stack_hi)) r_fault(c,SITE,"WINDOWPOS stack");
    wr64(buf,v->hwnd); wr64(buf+8,A(1));
    for (unsigned i=0;i<5;i++) wr32(buf+16+4*i,D(2+i));
    c->rsp=buf;
    if (!(flags&0x400)) send_to(c,v,0x46,0,buf);
    flags=rd32(buf+32);
    if (!(flags&2)) { v->x=rd32(buf+16); v->y=rd32(buf+20); }
    if (!(flags&1)) {
        v->width=rd32(buf+24); v->height=rd32(buf+28);
        if (v->width<0) v->width=0;
        if (v->height<0) v->height=0;
    }
    if (!(flags&4)) {
        if (rd64(buf+8)==INVALID) v->exstyle|=8;
        if (rd64(buf+8)==INVALID-1) v->exstyle&=~8ull;
    }
    if (!(flags&8)) v->update=true;
    if (flags&0x80) show(c,v,0);
    else if (flags&0x40) show(c,v,flags&16?8:1);
    else if (!(flags&16) && !v->parent && v->visible) activate(c,v);
    send_to(c,v,0x47,0,buf);
    if (!(flags&2)) send_to(c,v,3,0,(uint16_t)v->x|((uint32_t)v->y<<16));
    if (!(flags&1) || (flags&32)) send_to(c,v,5,0,(uint16_t)v->width|((uint32_t)v->height<<16));
    c->rsp=old;
    w_trace(M,"POSITION hwnd=%#lx at=%d,%d size=%dx%d visible=%d",v->hwnd,v->x,v->y,
            v->width,v->height,v->visible);
    RET(1);
}

static void point(CPU *c,bool to_screen) {
    Panel *v=panel(c,A(0));
    if (!v) FAIL(1400,0);
    if (!w_ptr(c,A(1),8,true)) FAIL(87,0);
    uint32_t x=rd32(A(1)),y=rd32(A(1)+4);
    while (v) {
        x+=to_screen?v->x:-v->x;
        y+=to_screen?v->y:-v->y;
        v=panel(c,v->parent);
    }
    wr32(A(1),x); wr32(A(1)+4,y); RET(1);
}
W_API(user32, ClientToScreen) { point(c,true); }
W_API(user32, ScreenToClient) { point(c,false); }
