// A small GDI object manager for the borderless diagnostic desktop. This
// implements descriptors, selection and metrics, not a GDI rasterizer.
#include "win.h"
typedef struct { unsigned index,kind; uint8_t desc[60]; } Stock;
typedef struct { uint8_t lf[60],tm[56],fs[24]; unsigned charset; } FontMetrics;
#include "fonts.inc"

enum { PEN=1, BRUSH=2, SCREEN=3, FONT=6, MEMORY_DC=10, CAP=1024, STOCK=0x40000 };
typedef struct {
    unsigned kind,gen;
    uint8_t desc[60];
    uint64_t hwnd, selected[8];
} Entry;
struct GdiState { Entry entries[CAP]; };

static uint64_t create(CPU *c,unsigned kind,const void *desc,unsigned size,uint64_t hwnd) {
    LOCK(W);
    if (!W->gdi) W->gdi=calloc(1,sizeof *W->gdi);
    if (W->gdi) for (unsigned i=0;i<CAP;i++) {
        Entry *o=&W->gdi->entries[i];
        if (o->kind) continue;
        unsigned gen=(o->gen+1)&0xffff;
        *o=(Entry){.kind=kind,.gen=gen,.hwnd=hwnd};
        if (desc) memcpy(o->desc,desc,size);
        if (kind==SCREEN || kind==MEMORY_DC) {
            o->selected[PEN]=STOCK+7;
            o->selected[BRUSH]=STOCK;
            o->selected[FONT]=STOCK+13;
        }
        UNLOCK(W);
        return 0x50000000u+(gen<<10)+i;
    }
    UNLOCK(W); w_error(c,8); return 0;
}
static Entry *entry(WinProcess *p,uint64_t h) {
    if (!p->gdi || h-0x50000000u>=(1u<<26)) return NULL;
    Entry *o=&p->gdi->entries[h&(CAP-1)];
    return o->kind && o->gen==((h>>10)&65535)?o:NULL;
}
static unsigned describe(WinProcess *p,uint64_t h,uint8_t data[60]) {
    uint32_t color;
    if (w_system_brush(h,&color)) { memset(data,0,16); memcpy(data+4,&color,4); return BRUSH; }
    for (unsigned i=0;i<LEN(w_stock);i++) if (h==STOCK+w_stock[i].index) {
        memcpy(data,w_stock[i].desc,60); return w_stock[i].kind;
    }
    Entry *o=entry(p,h);
    if (!o) return 0;
    memcpy(data,o->desc,60); return o->kind;
}
static bool dc(Entry *o) { return o && (o->kind==SCREEN || o->kind==MEMORY_DC); }
uint64_t w_screen_dc(CPU *c,uint64_t hwnd) { return create(c,SCREEN,NULL,0,hwnd); }
bool w_release_dc(CPU *c,uint64_t hwnd,uint64_t h) {
    LOCK(W);
    Entry *o=entry(W,h);
    bool ok=o && o->kind==SCREEN && o->hwnd==hwnd;
    if (ok) o->kind=0;
    UNLOCK(W); return ok;
}
bool w_valid_dc(CPU *c,uint64_t h) {
    LOCK(W);
    bool ok=dc(entry(W,h));
    UNLOCK(W); return ok;
}
uint64_t w_dc_window(CPU *c,uint64_t h) {
    LOCK(W);
    Entry *o=entry(W,h);
    uint64_t hwnd=o && o->kind==SCREEN?o->hwnd:0;
    UNLOCK(W);
    return hwnd;
}
void w_gdi_close(WinProcess *p) { free(p->gdi); p->gdi=NULL; }

W_API(gdi32, CreateSolidBrush) {
    uint32_t desc[]={0,D(0),0,0};
    RET(create(c,BRUSH,desc,16,0));
}
W_API(gdi32, CreateHatchBrush) {
    if (D(0)>5) FAIL(87,0);
    uint32_t desc[]={2,D(1),D(0),0};
    RET(create(c,BRUSH,desc,16,0));
}
W_API(gdi32, CreatePen) {
    if (D(0)>6 || S(1)==INT32_MIN) FAIL(87,0);
    uint32_t desc[]={D(0),abs(S(1)),0,D(2)};
    if (desc[0]>=1 && desc[0]<=4 && desc[1]>1) desc[0]=0;
    RET(create(c,PEN,desc,16,0));
}
W_API(gdi32, CreateFontIndirectA) {
    if (!w_ptr(c,A(0),60,false)) FAIL(87,0);
    RET(create(c,FONT,PTR(0),60,0));
}
W_API(gdi32, CreateFontA) {
    uint8_t lf[60]={0};
    for (unsigned i=0;i<5;i++) wr32((uintptr_t)lf+i*4,D(i));
    for (unsigned i=5;i<=12;i++) lf[i+15]=D(i);
    if (A(13)) {
        const char *s; size_t n;
        if (!w_ansi(c,A(13),&s,&n)) FAIL(87,0);
        memcpy(lf+28,s,n<32?n:31);
    }
    RET(create(c,FONT,lf,sizeof lf,0));
}
W_API(gdi32, CreateCompatibleDC) {
    if (A(0) && !w_valid_dc(c,A(0))) FAIL(6,0);
    RET(create(c,MEMORY_DC,NULL,0,0));
}
W_API(gdi32, GetStockObject) {
    for (unsigned i=0;i<LEN(w_stock);i++)
        if (D(0)==w_stock[i].index) RET(STOCK+D(0));
    FAIL(87,0);
}
W_API(gdi32, GetObjectType) {
    uint8_t data[60];
    LOCK(W); unsigned kind=describe(W,A(0),data); UNLOCK(W);
    if (!kind) FAIL(6,0);
    RET(kind);
}
W_API(gdi32, GetObjectA) {
    uint8_t data[60];
    LOCK(W); unsigned kind=describe(W,A(0),data); UNLOCK(W);
    unsigned size=kind==PEN || kind==BRUSH?16:kind==FONT?60:0;
    if (!size) FAIL(6,0);
    if (!A(2)) RET(size);
    if (S(1)<(int)size || !w_ptr(c,A(2),size,true)) FAIL(87,0);
    memcpy(PTR(2),data,size); RET(size);
}
W_API(gdi32, DeleteDC) {
    LOCK(W);
    Entry *o=entry(W,A(0));
    if (!o || o->kind!=MEMORY_DC) { UNLOCK(W); FAIL(6,0); }
    o->kind=0; UNLOCK(W); RET(1);
}
W_API(gdi32, DeleteObject) {
    LOCK(W);
    Entry *o=entry(W,A(0));
    if (!o || dc(o)) { UNLOCK(W); FAIL(6,0); }
    for (unsigned i=0;i<CAP;i++) {
        Entry *other=&W->gdi->entries[i];
        if (dc(other) && other->selected[o->kind]==A(0)) { UNLOCK(W); FAIL(170,0); }
    }
    o->kind=0; UNLOCK(W); RET(1);
}
W_API(gdi32, SelectObject) {
    uint8_t data[60];
    LOCK(W);
    Entry *o=entry(W,A(0));
    unsigned kind=describe(W,A(1),data);
    if (!dc(o) || (kind!=PEN && kind!=BRUSH && kind!=FONT)) { UNLOCK(W); FAIL(6,0); }
    uint64_t prev=o->selected[kind];
    o->selected[kind]=A(1);
    UNLOCK(W); RET(prev);
}

static const FontMetrics *selected_font(CPU *c) {
    uint8_t lf[60];
    LOCK(W);
    Entry *o=entry(W,A(0));
    bool ok=dc(o) && describe(W,o->selected[FONT],lf)==FONT;
    UNLOCK(W);
    if (!ok) return NULL;
    // Match the GDI logical face, height, weight and italic attributes.
    // Unsupported requests must not be reported as measured fonts.
    for (unsigned i=0;i<LEN(w_fonts);i++) {
        const uint8_t *f=w_fonts[i].lf;
        if (!memcmp(lf,f,8) && !memcmp(lf+16,f+16,5) &&
            !strncasecmp((const char*)lf+28,(const char*)f+28,32)) return &w_fonts[i];
    }
    w_trace(M,"FONT missing metric height=%d weight=%d face=%.32s",
            (int)rd32((uintptr_t)lf),(int)rd32((uintptr_t)lf+16),lf+28);
    return NULL;
}
W_API(gdi32, GetTextMetricsA) {
    const FontMetrics *f=selected_font(c);
    if (!f || !w_ptr(c,A(1),56,true)) FAIL(87,0);
    memcpy(PTR(1),f->tm,56); RET(1);
}
W_API(gdi32, GetTextCharsetInfo) {
    const FontMetrics *f=selected_font(c);
    if (!f || D(2) || (A(1) && !w_ptr(c,A(1),24,true))) FAIL(87,1);
    if (A(1)) memcpy(PTR(1),f->fs,24);
    RET(f->charset);
}
W_API(gdi32, EnumFontFamiliesA) {
    char requested[128]="";
    if (!w_valid_dc(c,A(0)) || (A(1) && !w_string(c,A(1),false,requested,sizeof requested))) FAIL(87,0);
    uint64_t proc=A(2),context=A(3),sp=c->rsp,buf=(sp-288)&~15ull;
    r_require_guest(c,proc,SITE);
    if (!r_in_span(buf,288,c->stack_lo,c->stack_hi)) r_fault(c,SITE,"font callback stack");
    c->rsp=buf;
    unsigned result=1;
    for (unsigned i=0;i<LEN(w_fonts);i++) {
        const FontMetrics *f=&w_fonts[i];
        const char *name=(const char*)f->lf+28;
        if (requested[0] && strncasecmp(name,requested,32)) continue;
        unsigned j=0;
        if (!requested[0]) for (;j<i;j++)
            if (!strncasecmp((const char*)w_fonts[j].lf+28,name,32)) break;
        if (!requested[0] && j<i) continue;
        memset((void *)buf,0,288);
        memcpy((void *)buf,f->lf,60);
        memcpy((void *)(buf+60),name,32);
        memcpy((void *)(buf+160),f->tm,56);
        uint64_t args[]={buf,buf+160,(f->tm[51]&4)?4:1,context};
        result=r_callback(c,proc,args,4);
        if (!result) break;
    }
    c->rsp=sp; RET(result);
}
W_API(user32, SystemParametersInfoA) {
    uint32_t action=D(0);
    if (action==41) {
        unsigned n=D(1);
        if ((n!=344 && n!=340) || !w_ptr(c,A(2),n,true) || rd32(A(2))!=n) FAIL(87,0);
        memcpy((void *)(A(2)+4),w_nonclient+4,n-4); RET(1);
    }
    if (action==0x30) {
        if (!W->has_display || !w_ptr(c,A(2),16,true)) FAIL(87,0);
        wr64(A(2),0); wr32(A(2)+8,W->width); wr32(A(2)+12,W->height); RET(1);
    }
    const unsigned codes[]={0x1002,0x1012,0x100a};
    for (unsigned i=0;i<LEN(codes);i++) if (action==codes[i]) {
        if (!w_ptr(c,A(2),4,true)) FAIL(87,0);
        wr32(A(2),w_spi[i]); RET(1);
    }
    w_trace(M,"SPI unsupported action=%#x",action); FAIL(50,0);
}
