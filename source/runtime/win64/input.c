// Per-Activity IDirectInput8A devices. Standard Win64 keyboard / relative
// mouse formats only. Events come from the Activity, never a replay.
#include "win.h"
#include "keyboard.inc"
#include <math.h>

enum { ARG=0x80070057u, NONE=0x80004002u, BUSY=0x800700aau, LOST=0x8007000cu };
typedef struct { uint32_t offset, data, ms, seq; uint64_t app; } Event;
typedef struct {
    uint64_t *table;
    unsigned refs, size, flags, capacity, count, releases;
    bool acquired, overflow;
    uint8_t state[256];
    // A reset can owe one UP per offset, even with a small DI buffer.
    Event queue[256+256];
} Device;
// JNI values mirrored in Probe.java. Only the guest polling thread reads PE data.
typedef enum {
    UI_UNKNOWN=0, UI_OPENING_WAIT=1, UI_OPENING_READY=2, UI_TITLE_PRESS_START=3,
    UI_POINTER_MENU=4, UI_POINTER_DIALOG=5, UI_SKIPPABLE_CUTSCENE=6, UI_GAMEPLAY=7,
    UI_INTRO_MOVIE=8
} TewUiMode;
enum { UI_MODE_MASK=0xff, UI_FLAG_HAS_WEAPON=0x100 };
typedef enum { TAP_IDLE, TAP_MOVE, TAP_WAIT_MOVE, TAP_HOLD, TAP_ENTER } TapStage;
typedef struct {
    TapStage stage;
    TewUiMode mode;
    float u,v;
    bool consumed;
    unsigned corrections;
    float from_x, from_y, gain;
    int last_dx, last_dy;
    unsigned frame, seq;
    uint64_t time;
} MenuTap;
typedef struct Input {
    MenuTap tap;
    _Atomic(TewUiMode) mode;
    _Atomic(bool) has_weapon;
    _Atomic(int) target_fps;
    _Atomic(int) aspect_mode; // 0 = 16:9 (auto original during cutscenes), 1 = original 2.5:1
    gfn peek_message;
    pthread_mutex_t lock;
    uint64_t tokens[11+32];
    Device dev[3];
    unsigned first, seq;
} Input;

static const char *const ids[]={
    "bf798030-483a-4da2-aa99-5d64ed369700",
    "6f1d2b61-d5a0-11cf-bfc7-444553540000",
    "6f1d2b60-d5a0-11cf-bfc7-444553540000"
};

static void enqueue(Input *in,Device *d,unsigned offset,unsigned data) {
    if (!d->acquired || !d->capacity) return;
    if (d->count-d->releases==d->capacity) {
        Event *first=d->queue+d->releases;
        memmove(first,first+1,(d->capacity-1)*sizeof(Event));
        --d->count;
        d->overflow=true;
    }
    d->queue[d->count++]=(Event){offset,data,(uint32_t)(w_clock()/1000000),++in->seq,0};
}

// Called by the Activity thread. Publish messages under the queue lock,
// never invoke a guest window procedure on the Android UI thread.
static unsigned scan_code(unsigned key) {
    // Android DPAD arrows are dedicated cursor keys. Some layouts return
    // the keypad scan from MapVirtualKeyEx even for MAPVK_VK_TO_VSC_EX.
    return mapping[4][key] | (key>=37 && key<=40 ? 0xe000 : 0);
}
static void key_message(WinProcess *p, unsigned key, bool down) {
    unsigned previous=down?atomic_fetch_or(&p->keys[key],0x81):atomic_fetch_and(&p->keys[key],1);
    if (!!(previous&128)==down) return;
    unsigned scan=scan_code(key);
    uint32_t lp=1|((scan&255)<<16)|((scan>>8)==0xe0?1u<<24:0)|(down?0:0xc0000000u);
    LOCK(p);
    uint64_t h=p->input_hwnd;
    bool sent=h && p->queued<LEN(p->queue);
    if (sent) {
        p->queue[p->queued++]=(Msg){.hwnd=h,.id=down?0x100:0x101,.wp=key,.lp=lp,.time=w_clock()/1000000};
        w_signal(p);
    }
    UNLOCK(p);
    w_trace(p->main,"KEY hwnd=%#lx vk=%u scan=%#x down=%d queued=%d present=%u",
            h,key,scan,down,sent,atomic_load(&p->guest_presents));
}

static void keyboard_locked(Input *in,unsigned key,bool down) {
    unsigned scan=scan_code(key);
    unsigned dik=(scan&127)|((scan>>8)==0xe0?128:0);
    Device *d=&in->dev[1];
    if (scan && !!d->state[dik]!=down) {
        d->state[dik]=down?128:0;
        enqueue(in,d,dik,d->state[dik]);
    }
}

// Input.lock is already held. Neither helper re-enters w_input_event.
static void release_tap(WinProcess *p,Input *in) {
    Device *d=&in->dev[2];
    if (in->tap.stage==TAP_HOLD) {
        d->state[12]=0;
        enqueue(in,d,12,0);
    } else if (in->tap.stage==TAP_ENTER) {
        key_message(p,13,false);
        keyboard_locked(in,13,false);
    }
    in->tap=(MenuTap){0};
}

int w_input_context(WinProcess *p) {
    if (!p->input || p->stopping) return UI_UNKNOWN;
    if (w_video_intro_skippable(p)) return UI_INTRO_MOVIE;
    int m=(int)atomic_load(&p->input->mode);
    if (atomic_load(&p->input->has_weapon)) m|=UI_FLAG_HAS_WEAPON;
    return m;
}

void w_input_set_config(WinProcess *p,int target_fps,int aspect_mode) {
    if (!p || !p->input) return;
    int fps=(target_fps==60)?60:30;
    int asp=(aspect_mode==1)?1:0;
    atomic_store(&p->input->target_fps,fps);
    atomic_store(&p->input->aspect_mode,asp);
}

static bool confirm_mode(TewUiMode mode) {
    return mode==UI_OPENING_READY || mode==UI_TITLE_PRESS_START;
}

void w_menu_tap(WinProcess *p,float u,float v,bool cancel) {
    Input *in=p->input;
    if (!in) return;
    if (!cancel && u>=0 && u<1 && v>=0 && v<1 && w_video_intro_skippable(p)) {
        w_video_skip_intro(p);
        return;
    }
    LOCK(in);
    TewUiMode mode=atomic_load(&in->mode);
    if (cancel) release_tap(p,in);
    else if (in->tap.stage==TAP_IDLE && u>=0 && u<1 && v>=0 && v<1 &&
             (confirm_mode(mode) || mode==UI_POINTER_MENU || mode==UI_POINTER_DIALOG))
        in->tap=(MenuTap){.stage=TAP_MOVE,.mode=mode,.u=u,.v=v};
    UNLOCK(in);
}

static uint64_t game_base(WinProcess *p) {
    RMachine *m=p->main;
    if (p->stopping || !m || !m->loader || !m->loader->count) return 0;
    const RModuleSpec *spec=m->loader->modules[0].spec;
    if (!spec || spec->base!=0x140000000ull || !spec->sha256 ||
        strcmp(spec->sha256,"727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb")) return 0;
    return spec->base;
}

// Validate the whole span used at each step, including the counted pointer array.
// F_1408fdea0 / F_1408fdf20 dispatch input to active views back to front.
static uint64_t active_view(CPU *c,uint64_t list,uint64_t vtable) {
    if (!list || !w_ptr(c,list,0x2a,false)) return 0;
    uint64_t views=rd64(list+0x20);
    unsigned count=rd16(list+0x28);
    if (!count || !views || !w_ptr(c,views,8u*count,false)) return 0;
    while (count) {
        uint64_t view=rd64(views+8u*--count);
        if (!view) continue;
        if (!w_ptr(c,view,0x41,false)) return 0;
        if ((rd8(view+0x40)&3)==3 && rd64(view)==vtable) return view;
    }
    return 0;
}

static bool title_ready(CPU *c,uint64_t base,uint64_t menu,uint64_t session) {
    if (!session || !w_ptr(c,session,0x93a0,false) || rd32(session+0x28) ||
        !w_ptr(c,base+0x9abe528,4,false) || rd32(base+0x9abe528)) return false;
    uint64_t local=rd64(session+0x9398);
    if (!local || !w_ptr(c,local,0x44,false) || rd32(local+0x40) ||
        (int32_t)rd32(local+0x0c)<=0) return false;
    uint64_t title=active_view(c,rd64(menu+0xf0),base+0x1666bb8);
    return title && w_ptr(c,title,0x6c,false) && !rd32(title+0x68);
}

// Read-only equivalent of F_1407d8ea0 for local player zero. Do not create
// the player component or initialize its HUD (F_1407c0f10) from input code.
static bool movie_skip_enabled(CPU *c,uint64_t base,uint64_t game) {
    uint64_t players=rd64(game+0x68);
    if (!players || !w_ptr(c,players,0x30,false)) return false;
    uint64_t player=rd64(players+0x28);
    if (!player || !w_ptr(c,player,0x2b0,false)) return false;
    uint64_t component=rd64(player+0x2a8);
    if (!component || !w_ptr(c,component,0x16a8,false)) return false;
    uint64_t vt=rd64(component);
    // The verified +0x60 getter returns this. Never invoke a guest method.
    if (!vt || !w_ptr(c,vt,0x68,false) || rd64(vt+0x60)!=base+0x98f440 ||
        !rd8(component+0x1698)) return false;
    uint64_t hud=active_view(c,rd64(component+0x16a0),base+0x16a6d58);
    return hud && w_ptr(c,hud,0x91,false) && (rd8(hud+0x90)&2);
}

static bool skippable(CPU *c,uint64_t base,uint64_t game) {
    // F_140bec7d0: an active higher-priority source owns the decision,
    // even if its own skip flags (or the actual skip handler) forbid it.
    uint64_t scene=rd64(game+0x8ce10);
    if (scene) {
        if (!w_ptr(c,scene,0x243,false) || rd64(scene)!=base+0x15e2938) return false;
        int32_t state=(int32_t)rd32(scene+0x188);
        if (state && (int32_t)rd32(scene+0x190)>=0)
            return state!=2 && !(rd8(scene+0x241)&0x80) && !(rd8(scene+0x242)&0x06) &&
                   !(rd8(scene+0x240)&0x08);
    }
    // F_14079cd00 returns the event pointer. G.vtbl[0x5b0] is
    // F_14079eae0 (movzx eax, byte ptr [rcx+0x8ed38]), not a DWORD.
    uint64_t event=rd64(game+0x8ce18);
    if (event && rd8(game+0x8ed38))
        return w_ptr(c,event,0xeb,false) && rd8(event+0xea) && !rd8(event+0xe9);
    return w_ptr(c,base+0x88bc088,4,false) && rd32(base+0x88bc088)==6 &&
           w_ptr(c,base+0x88bbf4c,4,false) && !(rd32(base+0x88bbf4c)&0x100) &&
           movie_skip_enabled(c,base,game);
}

static TewUiMode classify_ui(CPU *c,uint64_t base) {
    if (w_video_intro_skippable(W)) return UI_INTRO_MOVIE;
    if (!base || !w_ptr(c,base+0x1d46640,8,false) || !w_ptr(c,base+0x1c13d48,8,false))
        return UI_UNKNOWN;
    uint64_t dialog=rd64(base+0x1d46640);
    if (dialog) {
        if (!w_ptr(c,dialog,0x60a,false)) return UI_UNKNOWN;
        if (rd8(dialog+0x609) && (int32_t)rd32(dialog+0x10)>0) return UI_POINTER_DIALOG;
    }
    uint64_t app=rd64(base+0x1c13d48);
    if (app) {
        if (!w_ptr(c,app,0x50c8,false)) return UI_UNKNOWN;
        if (rd64(app+0x5090))
            return rd32(app+0x5080)==4 && (int32_t)rd32(app+0x50c4)<=0 ?
                   UI_OPENING_READY : UI_OPENING_WAIT;
    }
    if (!w_ptr(c,base+0x9ab3af0,8,false) || !w_ptr(c,base+0x1d261a8,8,false))
        return UI_UNKNOWN;
    uint64_t game=rd64(base+0x9ab3af0),session=rd64(base+0x1d261a8);
    if (!game || !w_ptr(c,game,0x8ed39,false)) return UI_UNKNOWN;
    uint64_t menu=rd64(game+0x8cdf0);
    if (!menu || !w_ptr(c,menu,0x100,false)) return UI_UNKNOWN;
    // F_1407d7d40 also counts pending open/close timers as menu-open.
    bool transition=rd32(menu+0xc8) || rd32(menu+0xcc) || rd8(menu+0xf9);
    if (rd8(menu+0xf8)) {
        if (!transition && rd32(menu+0xfc)==2 && title_ready(c,base,menu,session))
            return UI_TITLE_PRESS_START;
        return UI_POINTER_MENU;
    }
    if (transition) return UI_UNKNOWN;
    if (skippable(c,base,game)) return UI_SKIPPABLE_CUTSCENE;
    if (session && w_ptr(c,session,0x2c,false) && rd32(session+0x28)==0x12)
        return UI_GAMEPLAY;
    return UI_UNKNOWN;
}

static bool menu_cursor(CPU *c,uint64_t base,float *x,float *y,int *gw,int *gh) {
    uint64_t slot=base+0x1c26690ull, dims=base+0x1ca43e4ull;
    if (!w_ptr(c,slot,8,false) || !w_ptr(c,dims,8,false)) return false;
    uint64_t obj=rd64(slot);
    if (!obj || !w_ptr(c,obj,0x40,false) || !rd32(obj+0x2c)) return false;
    uint32_t xb=rd32(obj+0x34),yb=rd32(obj+0x38);
    memcpy(x,&xb,4); memcpy(y,&yb,4);
    *gw=rd32(dims); *gh=rd32(dims+4);
    if (*gw<320 || *gw>8192 || *gh<320 || *gh>8192) {
        *gw=W->width; *gh=W->height;
    }
    return isfinite(*x) && isfinite(*y) && *gw>=10 && *gh>=10;
}

// Read-only weapon ownership check from idPlayer -> tngUIController_Player & idActor::inventory.
// Requires an actual player-visible weapon in inventory (excluding bare fists=15, scripted
// chapter-1 small_pistol=16, hidden internal props, and unarmed inhibit segments).
static bool is_real_weapon_type(int32_t t) {
    return (t>=0 && t<=12) || (t>=17 && t<=19);
}

static bool player_has_weapon(CPU *c,uint64_t base,int *out_eq,int *out_inv,int *out_inh,int *out_k) {
    if (out_eq) *out_eq=-1;
    if (out_inv) *out_inv=0;
    if (out_inh) *out_inh=0;
    if (out_k) *out_k=-1;
    if (!base || !w_ptr(c,base+0x9ab3af0,8,false)) return false;
    uint64_t game=rd64(base+0x9ab3af0);
    if (!game || !w_ptr(c,game,0x70,false)) return false;
    uint64_t players=rd64(game+0x68);
    if (!players || !w_ptr(c,players,0x30,false)) return false;
    uint64_t player=rd64(players+0x28);
    if (!player || !w_ptr(c,player,0x2f48,false)) return false;
    bool inh_wc=rd8(player+0x12b0)!=0;
    bool inh_fire=rd8(player+0x12b3)!=0;
    if (out_inh) *out_inh=(inh_wc?1:0)|(inh_fire?2:0);
    if (inh_fire) return false;
    uint64_t ui=rd64(player+0x2f40);
    if (!ui || !w_ptr(c,ui,0x638,false)) return false;
    if (out_eq) *out_eq=(int32_t)rd32(ui+0x14c);
    uint64_t list=rd64(player+0x0b50);
    int32_t num=(int32_t)rd32(player+0x0b58);
    if (out_inv) *out_inv=num;
    if (list && num>0 && num<=256 && w_ptr(c,list,8u*(unsigned)num,false)) {
        uint64_t wdecls[22];
        for (int k=0;k<22;k++) wdecls[k]=rd64(ui+0x588+8u*(unsigned)k);
        for (int32_t i=0;i<num;i++) {
            uint64_t item=rd64(list+8u*(unsigned)i);
            if (!item || !w_ptr(c,item,0x28,false) || (int32_t)rd32(item+0x10)<=0) continue;
            uint64_t decl=rd64(item+0x08);
            if (!decl || !w_ptr(c,decl,0x221,false)) continue;
            if (!rd8(decl+0x220)) continue; // must be playerCanSeeInInventory
            if ((wdecls[15] && decl==wdecls[15]) || (wdecls[16] && decl==wdecls[16])) continue;
            for (int k=0;k<22;k++) {
                if (is_real_weapon_type(k) && wdecls[k] && decl==wdecls[k]) {
                    if (out_k) *out_k=k;
                    return true;
                }
            }
        }
    }
    return false;
}

static void skip_button(WinProcess *p,Input *in,bool down) {
    Device *d=&in->dev[2];
    TewUiMode m=atomic_load(&in->mode);
    if (!!d->state[13]==down || (down && m!=UI_SKIPPABLE_CUTSCENE && m!=UI_GAMEPLAY)) return;
    d->state[13]=down?128:0;
    enqueue(in,d,13,d->state[13]);
    if (m==UI_SKIPPABLE_CUTSCENE || !down)
        w_trace(p->main,"CUTSCENE_SKIP %s button=13 mode=%d present=%u",
                down?"HOLD":"RELEASE",(int)m,atomic_load(&p->guest_presents));
}

// Called under Input.lock on guest polls. Only a consuming mouse data read
// can advance cursor refinement. Keyboard-only screens still get both edges.
static void poll_input(CPU *c,Input *in,bool mouse_data) {
    WinProcess *p=W;
    uint64_t base=game_base(p);
    TewUiMode mode=classify_ui(c,base),previous=atomic_load(&in->mode);
    int weq=-1, winv=0, winh=0, wk=-1;
    bool weapon=(mode==UI_GAMEPLAY) && player_has_weapon(c,base,&weq,&winv,&winh,&wk);
    bool prev_weapon=atomic_load(&in->has_weapon);
    if (weapon!=prev_weapon || (mode==UI_GAMEPLAY && previous!=UI_GAMEPLAY)) {
        atomic_store(&in->has_weapon,weapon);
        w_trace(p->main,"WEAPON_STATE has=%d k=%d eq=%d inv=%d inh=%d mode=%d present=%u",
                weapon,wk,weq,winv,winh,(int)mode,atomic_load(&p->guest_presents));
    }
    // Live 30/60 FPS control via official r_swapInterval CVar (base+0x88c4fd8: -2=30fps, -1=60fps).
    if (base && w_ptr(c,base+0x88c4fd8,8,true)) {
        int32_t cur_swap=(int32_t)rd32(base+0x88c4fd8);
        int fps=atomic_load(&in->target_fps);
        int32_t want_swap=(fps==60)?-1:-2;
        if ((cur_swap==-1 || cur_swap==-2) && cur_swap!=want_swap) {
            wr32(base+0x88c4fd8,(uint32_t)want_swap);
            float fswap=(float)want_swap;
            uint32_t fbits=0;
            memcpy(&fbits,&fswap,4);
            wr32(base+0x88c4fdc,fbits);
            w_trace(p->main,"ENGINE_FPS target=%d swapInterval=%d present=%u",
                    fps,want_swap,atomic_load(&p->guest_presents));
        }
    }
    // Live 16:9 vs original 2.5:1 aspect control via official letterbox flag (base+0x2820b48: 0=16:9, 1=2.5:1).
    // In 16:9 mode (aspect_mode==0), cutscenes/loading automatically use original 2.5:1 ratio and
    // player control (UI_GAMEPLAY) immediately restores true 16:9 fullscreen.
    if (base && w_ptr(c,base+0x2820b48,4,true)) {
        int asp=atomic_load(&in->aspect_mode);
        uint32_t want_lb=(asp==0 && mode==UI_GAMEPLAY)?0u:1u;
        uint32_t cur_lb=rd32(base+0x2820b48);
        if ((cur_lb==0u || cur_lb==1u) && cur_lb!=want_lb) {
            wr32(base+0x2820b48,want_lb);
            w_trace(p->main,"ENGINE_ASPECT pref=%s mode=%d letterbox=%u present=%u",
                    asp==0?"16:9":"orig",(int)mode,want_lb,atomic_load(&p->guest_presents));
        }
    }
    Device *d=&in->dev[2];
    if (mode!=previous) {
        atomic_store(&in->mode,mode);
        w_trace(p->main,"UI_CTX mode=%d -> %d present=%u",previous,mode,atomic_load(&p->guest_presents));
        if (previous==UI_SKIPPABLE_CUTSCENE) {
            // Never deliver an unread skip DOWN as an aim press on the next frame.
            unsigned kept=0;
            for (unsigned i=0;i<d->count;i++)
                if (d->queue[i].offset!=13 || !d->queue[i].data) d->queue[kept++]=d->queue[i];
            d->count=kept;
            skip_button(p,in,false);
        }
    }
    MenuTap *t=&in->tap;
    if (t->stage==TAP_IDLE) return;
    uint64_t now=w_clock(),elapsed=now-t->time;
    unsigned frame=atomic_load(&p->guest_presents),frames=frame-t->frame;
    if (t->stage==TAP_ENTER || t->stage==TAP_HOLD) {
        if (elapsed>=155000000 && (t->stage==TAP_ENTER || (t->consumed && frames>=2))) {
            w_trace(p->main,"MENU_TAP stage=UP present=%u ms=%lu mode=%d",frame,elapsed/1000000,t->mode);
            release_tap(p,in);
        }
        return;
    }
    // A queued tap must never change meaning across a screen transition.
    if (t->mode!=mode) { release_tap(p,in); return; }
    if (confirm_mode(mode)) {
        if (p->keys[13]&128) { release_tap(p,in); return; }
        key_message(p,13,true);
        keyboard_locked(in,13,true);
        t->stage=TAP_ENTER;
        t->time=w_clock();
        w_trace(p->main,"MENU_TAP stage=ENTER mode=%d vk=13 dik=28 u=%.4f v=%.4f present=%u",
                mode,t->u,t->v,frame);
        return;
    }
    if (!mouse_data || (mode!=UI_POINTER_MENU && mode!=UI_POINTER_DIALOG)) return;
    if (t->stage==TAP_WAIT_MOVE && (!t->consumed ||
        (frames<2 && elapsed<120000000))) return;
    int gw,gh;
    float x,y;
    if (!menu_cursor(c,base,&x,&y,&gw,&gh)) { release_tap(p,in); return; }
    float tx=fminf(fmaxf(t->u*gw,0),gw-10.f),ty=fminf(fmaxf(t->v*gh,0),gh-10.f);
    int dx=0,dy=0;
    if (t->stage==TAP_MOVE || fabsf(tx-x)>2.5f || fabsf(ty-y)>2.5f) {
        if (t->stage==TAP_MOVE) {
            t->gain=1.75f*gh/720.f;
        } else {
            // Estimate gain from an unclamped axis. Never press a stale
            // hover after an overshoot or a menu transition.
            if (t->corrections>=4) {
                w_trace(p->main,"MENU_TAP stage=CANCEL cur=%.1f,%.1f target=%.1f,%.1f",x,y,tx,ty);
                release_tap(p,in);
                return;
            }
            float ax=x>0 && x<gw-10 && t->last_dx ? (x-t->from_x)/t->last_dx : 0;
            float ay=y>0 && y<gh-10 && t->last_dy ? (y-t->from_y)/t->last_dy : 0;
            float gain=ax>0 && (ay<=0 || fabsf((float)t->last_dx)>=fabsf((float)t->last_dy)) ? ax : ay;
            if (gain>=.25f && gain<=8.f) t->gain=gain;
            ++t->corrections;
        }
        float rx=(tx-x)/t->gain,ry=(ty-y)/t->gain;
        if (!(fabsf(rx)<2147483648.f && fabsf(ry)<2147483648.f)) { release_tap(p,in); return; }
        dx=lroundf(rx); dy=lroundf(ry);
        enqueue(in,d,0,(unsigned)dx);
        enqueue(in,d,4,(unsigned)dy);
        LOCK(p);
        p->cursor_x=lroundf(tx); p->cursor_y=lroundf(ty);
        UNLOCK(p);
        t->from_x=x; t->from_y=y; t->last_dx=dx; t->last_dy=dy;
        t->stage=TAP_WAIT_MOVE;
    } else {
        w_trace(p->main,"MENU_TAP stage=HOVER frames=%u consumed=%d present=%u",frames,t->consumed,frame);
        d->state[12]=128;
        enqueue(in,d,12,128);
        t->stage=TAP_HOLD;
    }
    t->consumed=false; t->seq=in->seq; t->time=now; t->frame=frame;
    w_trace(p->main,"MENU_TAP u=%.4f v=%.4f cur=%.1f,%.1f target=%.1f,%.1f delta=%d,%d stage=%s present=%u",
            t->u,t->v,x,y,tx,ty,dx,dy,t->stage==TAP_HOLD?"PRESS":t->corrections?"ADJUST":"MOVE",frame);
}

// Keep a protected UP prefix across consecutive resets, Unacquire and buffer
// reconfiguration. Mouse axes (including zero deltas) are never button edges.
static void reset_device(WinProcess *p,Input *in,unsigned type) {
    Device *d=&in->dev[type];
    unsigned first=type==1?0:12,limit=type==1?256:20;
    if (type==1) {
        for (unsigned i=0;i<256;i++) {
            if (atomic_load(&p->keys[i])&128) key_message(p,i,false);
            p->keys[i]=0;
        }
    } else if (d->state[13]) {
        w_trace(p->main,"CUTSCENE_SKIP RELEASE button=13 reset=1 present=%u",atomic_load(&p->guest_presents));
    }
    if ((type==1 && confirm_mode(in->tap.mode)) || (type==2 && !confirm_mode(in->tap.mode)))
        in->tap=(MenuTap){0};
    for (unsigned j=0;j<d->count;j++) {
        unsigned off=d->queue[j].offset;
        if (off>=first && off<limit && !d->queue[j].data) d->state[off]=128;
    }
    d->count=0; d->overflow=false;
    uint32_t ms=w_clock()/1000000;
    for (unsigned off=first;off<limit;off++)
        if (d->state[off]) d->queue[d->count++]=(Event){off,0,ms,++in->seq,0};
    d->releases=d->count;
    memset(d->state,0,sizeof d->state);
}

void w_input_event(WinProcess *p,int key,int data) {
    if (data && (key==13 || key==32 || key==27) && w_video_intro_skippable(p)) {
        w_video_skip_intro(p);
        return;
    }
    LOCK(p);
    Input *in=p->input;
    if (key==256 || key==260) {
        int *coord=key==256?&p->cursor_x:&p->cursor_y;
        int size=key==256?p->width:p->height;
        int64_t pos=(int64_t)*coord+data;
        if (size>0) *coord=pos<0?0:pos>=size?size-1:(int)pos;
    }
    UNLOCK(p);
    if (!in) return;
    LOCK(in);
    if (key>=0 && key<256) {
        key_message(p,key,data!=0);
        keyboard_locked(in,key,data!=0);
    } else if (key==256+13) {
        skip_button(p,in,data!=0);
    } else if (key>=256 && key<=275) {
        unsigned off=key-256;
        Device *d=&in->dev[2];
        if (off>=12) d->state[off]=data?128:0;
        else if (!(off%4)) {
            uint32_t sum; memcpy(&sum,d->state+off,4);
            sum+=(uint32_t)data; memcpy(d->state+off,&sum,4);
        }
        enqueue(in,d,off,off>=12?d->state[off]:(uint32_t)data);
    } else if (key==-1) {
        reset_device(p,in,1);
        reset_device(p,in,2);
    }
    UNLOCK(in);
}

W_API(dinput8, DirectInput8Create) {
    if (!w_ptr(c,A(2),16,false) || !w_ptr(c,A(3),8,true)) RET(ARG);
    char iid[40]; w_guid(iid,A(2)); wr64(A(3),0);
    if (D(1)!=0x800 || A(0)!=0x140000000) RET(ARG);
    if (A(4)) RET(0x80040110u);
    if (strcmp(iid,ids[0])) RET(NONE);
    if (!W->input) RET(0x8007000eu);
    Device *d=W->input->dev;
    LOCK(W->input); d->refs++; UNLOCK(W->input);
    wr64(A(3),(uintptr_t)d);
    w_trace(M,"DINPUT version=%#x iid=%s backend=Activity",D(1),iid);
    RET(0);
}

static uint32_t operation(CPU *c,Input *in,unsigned type,unsigned slot) {
    Device *d=&in->dev[type];
    if (!d->refs) return ARG;
    if (slot==0) {
        if (!w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),8,true)) return ARG;
        char iid[40]; w_guid(iid,A(1)); wr64(A(2),0);
        if (strcmp(iid,"00000000-0000-0000-c000-000000000046") &&
            strcmp(iid,type?"54d41080-dc15-4833-a41b-748f73a38179":ids[0])) return NONE;
        ++d->refs; wr64(A(2),(uintptr_t)d); return 0;
    }
    if (slot==1) return ++d->refs;
    if (slot==2) {
        if (!--d->refs) {
            if (type) reset_device(W,in,type);
            d->acquired=false; d->capacity=d->flags=d->size=0;
        }
        return d->refs;
    }
    if (!type && slot==3) {
        if (!w_ptr(c,A(1),16,false) || !w_ptr(c,A(2),8,true) || A(3)) return ARG;
        char guid[40]; w_guid(guid,A(1)); wr64(A(2),0);
        unsigned id=!strcmp(guid,ids[1])?1:!strcmp(guid,ids[2])?2:0;
        if (!id) return 0x80040154u;
        Device *obj=&in->dev[id];
        if (obj->refs) return BUSY;
        obj->refs=1; wr64(A(2),(uintptr_t)obj); return 0;
    }
    if (!type) return 0x80004001u;
    switch (slot) {
    case 6:
        if (d->acquired) return BUSY;
        if (A(1)!=1 || !w_ptr(c,A(2),20,false) || rd32(A(2))!=20 || rd32(A(2)+4)!=16 ||
            rd64(A(2)+8)!=0 || rd32(A(2)+16)>LEN(d->state)) return ARG;
        d->capacity=rd32(A(2)+16); return 0;
    case 7:
        if (!d->flags || !d->size) return 0x80070015u;
        if (d->acquired) return 1;
        d->acquired=true; return 0;
    case 8:
        if (!d->acquired) return 1;
        reset_device(W,in,type);
        d->acquired=false; return 0;
    case 9:
        if (!d->acquired) return LOST;
        if (D(1)!=d->size || !w_ptr(c,A(2),d->size,true)) return ARG;
        poll_input(c,in,false);
        memcpy(PTR(2),d->state,d->size);
        if (type==2) memset(d->state,0,12);
        return 0;
    case 10: {
        if (!d->acquired) return LOST;
        if (!d->capacity) return 0x80040207u;
        if (D(1)!=sizeof(Event) || !w_ptr(c,A(3),4,true) || D(4)>1) return ARG;
        unsigned n=rd32(A(3)),overflow=d->overflow;
        poll_input(c,in,type==2 && !D(4) && n && A(2));
        if (n>d->count) n=d->count;
        if (n && A(2)) {
            if (!w_ptr(c,A(2),n*sizeof(Event),true)) return ARG;
            memcpy(PTR(2),d->queue,n*sizeof(Event));
            if (type==2 && !D(4)) {
                for (unsigned i=0;i<n;i++)
                    if (d->queue[i].seq==in->tap.seq) {
                        in->tap.consumed=true;
                        w_trace(M,"MENU_TAP stage=CONSUMED seq=%u offset=%u present=%u",
                                in->tap.seq,d->queue[i].offset,atomic_load(&W->guest_presents));
                    }
            }
            if (!D(4) && (type==1 || d->queue[0].offset>=12))
                w_trace(M,"DINPUT_READ device=%u n=%u first=%u value=%u present=%u",
                        type,n,d->queue[0].offset,d->queue[0].data,atomic_load(&W->guest_presents));
        }
        wr32(A(3),n);
        if (!D(4)) {
            memmove(d->queue,d->queue+n,(d->count-n)*sizeof(Event));
            d->releases=d->releases>n?d->releases-n:0;
            d->count-=n; d->overflow=false;
        }
        return overflow;
    }
    case 11: {
        uint64_t f=A(1);
        if (d->acquired) return BUSY;
        if (!w_ptr(c,f,32,false) || rd32(f)!=32 || rd32(f+4)!=24 || rd32(f+8)!=2 ||
            rd32(f+12)!=(type==1?256:20) || rd32(f+16)!=(type==1?256:11)) return ARG;
        uint64_t objects=rd64(f+24);
        if (!w_ptr(c,objects,24*rd32(f+16),false)) return ARG;
        for (unsigned i=0;i<rd32(f+16);i++)
            if (rd32(objects+24*i+8)!=(type==1?i:i<3?i*4:9+i)) return ARG;
        d->size=rd32(f+12); return 0;
    }
    case 13:
        if (!w_main_window(c,A(1)) || (D(2)!=0x16 && D(2)!=5)) return ARG;
        d->flags=D(2); return 0;
    default: return 0x80004001u;
    }
}

static void di_call(CPU *c) {
    Input *in=W->input;
    unsigned i=M->active_token-in->first,slot=i<11?i:i-11;
    unsigned type=A(0)==(uintptr_t)&in->dev[0]?0:A(0)==(uintptr_t)&in->dev[1]?1:2;
    if (A(0)!=(uintptr_t)&in->dev[type] || (i<11)!=(type==0)) w_stop(c,"DirectInput This");
    LOCK(in);
    unsigned hr=operation(c,in,type,slot);
    UNLOCK(in);
    if (hr==0x80004001u) w_stop(c,"DirectInput method");
    if ((W->verbose_api && slot!=10) || hr) w_trace(M,"DINPUT device=%u slot=%u result=%#x rip=%#lx",type,slot,hr,SITE);
    RET(hr);
}

// Some frames pump Win32 messages without polling either DirectInput device.
// Sample on the main guest thread before PeekMessageA takes the process lock.
static void input_peek_message(CPU *c) {
    Input *in=W->input;
    if (M==W->main) {
        LOCK(in);
        poll_input(c,in,false);
        UNLOCK(in);
    }
    in->peek_message(c);
}

void w_input_init(WinProcess *p,RHostBinding *host,unsigned *count) {
    static const char *const names[]={"QueryInterface","AddRef","Release","GetCapabilities","EnumObjects",
        "GetProperty","SetProperty","Acquire","Unacquire","GetDeviceState","GetDeviceData","SetDataFormat",
        "SetEventNotification","SetCooperativeLevel"};
    Input *in=calloc(1,sizeof *in);
    if (!in || *count+2+LEN(in->tokens)>R_MAX_HOST) { free(in); return; }
    if (pthread_mutex_init(&in->lock,NULL)) { free(in); return; }
    atomic_init(&in->mode,UI_UNKNOWN);
    atomic_init(&in->has_weapon,false);
    const char *env_fps=getenv("TEW1_TARGET_FPS");
    const char *env_asp=getenv("TEW1_ASPECT_MODE");
    atomic_init(&in->target_fps,(env_fps && !strcmp(env_fps,"60"))?60:30);
    atomic_init(&in->aspect_mode,(env_asp && !strcmp(env_asp,"orig"))?1:0);
    for (unsigned i=0;i<*count;i++) {
        if (!strcasecmp(host[i].library,"user32.dll") && !strcmp(host[i].symbol,"PeekMessageA")) {
            in->peek_message=host[i].fn;
            host[i].fn=input_peek_message;
            break;
        }
    }
    in->first=*count+2;
    for (unsigned i=0;i<LEN(in->tokens);i++) {
        unsigned s=i<11?i:i-11;
        const char *name=i==3?"CreateDevice":i>=4 && i<11?"Unsupported":s<LEN(names)?names[s]:"Unsupported";
        in->tokens[i]=R_HOST_BASE+16ull*(in->first+i);
        host[(*count)++]=(RHostBinding){i<11?"IDirectInput8A":"IDirectInputDevice8A",name,di_call};
    }
    in->dev[0].table=in->tokens;
    in->dev[1].table=in->dev[2].table=in->tokens+11;
    LOCK(p); p->input=in; UNLOCK(p);
}
void w_input_close(WinProcess *p) {
    if (p->input) pthread_mutex_destroy(&p->input->lock);
    free(p->input); p->input=NULL;
}
