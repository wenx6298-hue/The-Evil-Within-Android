#include "win.h"
#include "bridge.h"
#include <time.h>

// Top-level host spans on the presenting thread. Nested callbacks stay
// charged to their host call. Worker CPU and GPU overlap this timeline.
void w_profile_end(CPU *c,uint64_t ns) {
    WinThread *t=T;
    const char *name=M->loader->host[M->active_token].symbol;
    t->host_ns+=ns;
    t->frame_calls++;
    if (!strncmp(name,"WaitFor",7) || !strcmp(name,"Sleep") || !strcmp(name,"SwitchToThread"))
        t->wait_ns+=ns;
    if (!t->timed_present) return;
    struct timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts);
    uint64_t cpu=ts.tv_sec*1000000000ul+ts.tv_nsec;
    w_trace(M,"COST n=%u cpu_us=%lu host_us=%lu wait_us=%lu com_us=%lu lock_us=%lu "
            "dxvk_us=%lu present_us=%lu host_calls=%u com_calls=%u",
            t->timed_present,t->cpu_at_present?(cpu-t->cpu_at_present)/1000:0,
            t->host_ns/1000,t->wait_ns/1000,t->com_ns/1000,t->lock_ns/1000,
            t->dxvk_ns/1000,t->present_ns/1000,t->frame_calls,t->frame_com);
    t->cpu_at_present=cpu;
    t->host_ns=t->wait_ns=t->com_ns=t->lock_ns=t->dxvk_ns=t->present_ns=0;
    t->timed_present=t->frame_calls=t->frame_com=0;
}

static void marshal(CPU *c, unsigned method, unsigned argc, unsigned flags) {
    uint64_t begin=W->profile ? w_clock() : 0;
    GfxCall in;
    in.frame=in.captureNumber=0;
    in.floatResult=false;
    in.profile=W->profile;
    if (in.profile) in.lockNs=in.driverNs=0;
    if (argc>LEN(in.args)) r_fault(c,SITE,"COM argument count");
    if (argc>0) in.args[0]=c->rcx;
    if (argc>1) in.args[1]=c->rdx;
    if (argc>2) in.args[2]=c->r8;
    if (argc>3) in.args[3]=c->r9;
    if (argc>4) {
        if (!r_in_span(c->rsp,(argc+1)*8,c->stack_lo,c->stack_hi))
            r_fault(c,SITE,"Win64 argument outside stack");
        for (unsigned i=4;i<argc;i++) in.args[i]=rd64(c->rsp+8*(i+1));
    }
    if (flags&GFX_FP_ARGS)
        for (unsigned i=1;i<4;i++) in.fp[i]=c->xmm[i].f[0];
    RHostBinding *binding=&M->loader->host[M->active_token];
    const char *symbol=binding->symbol;
    // On the pinned PE there are two callers of each factory. At 1f20a2,
    // 1f20b4 and 1f20c6 the result is retained in a cache. At 1f27a4,
    // 1f27d6 and 1f280b it only flows from RAX to RDX for a single bind.
    // Require both ends of the pair on this thread, the exact interface
    // and the same pointer. Never change ownership of a cache hit or probe.
    in.releaseAfterBind = argc>1 && T->last_created_state && T->last_created_state==in.args[1] &&
        T->state_consumer==SITE &&
        ((SITE==0x1401f27b7 && (flags&GFX_BLEND_BIND)) ||
         (SITE==0x1401f27e2 && (flags&GFX_RASTER_BIND)) ||
         (SITE==0x1401f281a && (flags&GFX_DEPTH_BIND)));
    T->last_created_state=T->state_consumer=0;
    bool present=flags&GFX_PRESENT;
    if (present) {
        in.inspect=in.captured=false;
        in.width=in.height=in.format=in.gpuFrame=0;
        in.deferredCalls=in.deferredContexts=0;
    }
    if (present && !(in.args[2]&1) && atomic_load(&W->draws)) {
        unsigned n=atomic_load(&W->guest_presents)+1;
        in.frame=n;
        in.captureDir=W->saves;
        in.inspect=atomic_exchange(&W->snapshot,false) && !W->finish_capture;
        if (in.inspect || W->finish_capture || (W->frame_limit && n==W->frame_limit) || (W->verbose_api && (
            n<=3 || n==10 || n==60 || n==180 || n==2190 || n==2500 || n==3000 ||
            (n>3000 && n<=6000 && !(n%1000))))) {
            in.captureNumber=n;
        }
    }
    if (!gfx_invoke(W->graphics,method,&in)) {
        w_trace(M,"COM_REJECT %s",in.error);
        w_stop(c,"unsupported COM contract");
    }
    if (begin && T->host_depth==1) {
        T->com_ns+=w_clock()-begin;
        T->frame_com++;
        T->lock_ns+=in.lockNs;
        T->dxvk_ns+=in.driverNs;
        if (in.frame) T->present_ns+=in.driverNs;
    }
    if (in.releaseAfterBind) ++W->transient_state_releases;
    if ((flags&(GFX_BLEND_NEW|GFX_RASTER_NEW|GFX_DEPTH_NEW)) && !in.result && in.args[2]) {
        if (SITE==0x1401f03d3 && (flags&GFX_BLEND_NEW)) T->state_consumer=0x1401f27b7;
        if (SITE==0x1401f0a72 && (flags&GFX_RASTER_NEW)) T->state_consumer=0x1401f27e2;
        if (SITE==0x1401f0938 && (flags&GFX_DEPTH_NEW)) T->state_consumer=0x1401f281a;
        if (T->state_consumer) T->last_created_state=rd64(in.args[2]);
    }
    if (in.floatResult) c->xmm[0].f[0]=in.value;
    else c->rax=in.result;
    if (in.captureNumber) w_trace(M,"BACKBUFFER n=%u width=%u height=%u format=%u stored=%d hr=%#x",
            in.captureNumber,in.width,in.height,in.format,in.captured,(unsigned)in.result);
    if ((flags&GFX_SHADER) && !in.result && in.args[argc-1] &&
        rd64(in.args[argc-1])) {
        unsigned n=++W->shaders;
        if (n<=8 || !(n&(n-1))) w_trace(M,"GAME_SHADER count=%u method=%s bytes=%lu rip=%#lx",
                n,symbol,in.args[2],SITE);
    }
    if (flags&GFX_DRAW) {
        unsigned n=++W->draws;
        if (n<=8 || !(n&(n-1))) w_trace(M,"D3D_DRAW count=%u method=%s arg1=%u rip=%#lx",
                n,symbol,argc>1?(unsigned)in.args[1]:0,SITE);
    }
    if (flags&GFX_DISPATCH) W->dispatches++;
    bool presented=present && !in.result && !(in.args[2]&1);
    if (presented) {
        T->yield_run=0;
        unsigned n=++W->guest_presents;
        if (!(n%60) || in.captureNumber) w_flush_calls(T);
        atomic_store(&W->calls_at_present,atomic_load(&W->calls));
        uint64_t now=w_clock();
        uint64_t elapsed=W->last_present ? now-W->last_present : 0;
        W->last_present=now;
        if (W->profile) T->timed_present=n;
        if (in.gpuFrame) w_trace(M,"GPU n=%u span_us=%lu read_at=%u",in.gpuFrame,in.gpuNs/1000,n);
        if (W->measure_frames || W->verbose_api || n<=3 || !(n%60) || in.captureNumber)
            w_trace(M,"COM_RESULT %s!Present hr=0 rip=%#lx n=%u ns=%lu dt_us=%lu capture=%u",
                binding->library,SITE,n,now,elapsed/1000,in.captureNumber);
        if (n%60==0 || in.captureNumber) {
            if (W->measure_frames) {
                struct timespec ts;
                clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts);
                w_trace(M,"PRESENTER n=%u yields=%lu sleeps=%lu cpu_ns=%lu plain=%d",n,T->yields,
                        T->yield_sleeps,ts.tv_sec*1000000000ul+ts.tv_nsec,atomic_load(&W->plain_yield));
            }
            GfxStats s={0};
            gfx_stats(W->graphics,&s);
            unsigned *u=in.commands;
            w_trace(M,"PASS n=%u ns=%lu dt_us=%lu draws=%u shaders=%u vk=%u VmRSS=%ld live_com=%u "
                    "proxies=%u states=%u guest_refs=%lu shared=%lu cb=%u recorded=%u maps=%u busy=%u "
                    "om=%u update=%u clear=%u depth=%u execute=%u finish=%u failed=%u views=%u inspect=%u transient=%u deferred_calls=%u deferred_contexts=%u",
                    n,now,elapsed/1000,atomic_load(&W->draws),atomic_load(&W->shaders),s.presents,
                    r_vmrss_kib(),s.live,s.proxies,s.states,s.guest_refs,s.shared,
                    u[0],u[1],u[2],u[3],u[4],u[5],u[6],u[7],u[8],u[9],u[10],u[11],in.inspect,
                    atomic_load(&W->transient_state_releases),in.deferredCalls,in.deferredContexts);
        }
        if (n<=8 || !(n&(n-1)) || !(n%250)) w_trace(M,"D3D_PRESENT count=%u draws=%u shaders=%u VmRSS=%ld rip=%#lx",
                n,atomic_load(&W->draws),atomic_load(&W->shaders),r_vmrss_kib(),SITE);
    }
    bool creating=flags&(GFX_FACTORY|GFX_BUFFER);
    if (method==UINT32_MAX || (uint32_t)in.result>=0x80000000u || (!presented && present) ||
        (creating && atomic_load(&W->counts[M->active_token])==1))
        w_trace(M,"COM_RESULT %s!%s hr=%#x rip=%#lx",binding->library,symbol,(unsigned)in.result,SITE);
    if (method==UINT32_MAX && !(uint32_t)in.result)
        w_trace(M,"D3D11_OUTPUT device=%d immediate=%d swapchain=%d feature_level=%#x",
                in.args[9] && rd64(in.args[9]),in.args[11] && rd64(in.args[11]),
                in.args[8] && rd64(in.args[8]),in.args[10]?rd32(in.args[10]):0);
    // Explicit, opt-in diagnostic endpoint. All COM and WSI work must
    // already have happened. Do not claim a normal game exit.
    if (W->finish_capture && in.captureNumber && in.captured && !in.result)
        W->frame_limit=in.captureNumber;
    if (W->frame_limit && presented &&
        atomic_load(&W->guest_presents)>=W->frame_limit) {
        GfxStats stats={0};
        gfx_stats(W->graphics,&stats);
        // The submit thread can lag the guest. A stored F11 frame and
        // successful DXGI Present suffice even after a dropped surface frame.
        if (stats.presents>=W->frame_limit ||
            (W->finish_capture && in.captured && stats.presents)) {
            w_trace(M,"STOP frame observation limit=%u vk=%u rip=%#lx",W->frame_limit,stats.presents,SITE);
            W->stopping=true;
            gfx_wake_stop(W->graphics);
            LOCK(W);
            w_signal(W);
            UNLOCK(W);
            siglongjmp(M->stop,W_THREAD_EXIT);
        }
    }
}
W_API(d3d11, D3D11CreateDeviceAndSwapChain) { marshal(c,UINT32_MAX,12,0); }
void w_com_call(CPU *c,unsigned index) {
    const Method *m=W->com_table+index;
    marshal(c,index,m->argc,m->flags);
}
static void method_call(CPU *c) {
    unsigned index=M->active_token-W->com_base;
    if (index>=W->com_count) r_fault(c,SITE,"invalid COM token");
    w_com_call(c,index);
}
void w_graphics_init(WinProcess *p, RHostBinding *host, unsigned *count) {
    unsigned n;
    const Method *table=gfx_methods(&n);
    // r_modules_open prepends two Rtl entries. Dispatch validates the final
    // table size and This interface on every call.
    if (*count+n+2>R_MAX_HOST) return;
    p->graphics=gfx_open(R_HOST_BASE+16ull*(*count+2),p->window,p->hz);
    if (!p->graphics) return;
    p->com_table=table;
    p->com_base=*count+2;
    p->com_count=n;
    for (unsigned i=0;i<n;i++)
        host[(*count)++]=(RHostBinding){table[i].iface,table[i].name,method_call};
}
void w_graphics_close(WinProcess *p) {
    gfx_close(p->graphics); p->graphics=NULL;
}

// Probe enters the same Win64 dispatcher via the exact IAT and vtable tokens.
// Its C++ harness never calls DXVK directly. No game code or gate credit.
static uint64_t drive(void *arg, int slot, const uint64_t *argv, unsigned count) {
    CPU *c=arg;
    uint64_t addr=0;
    if (slot<0) {
        for (unsigned i=0;i<M->loader->host_count;i++)
            if (M->loader->host[i].fn==w_d3d11_D3D11CreateDeviceAndSwapChain) addr=R_HOST_BASE+i*16;
    } else if (argv[0]) addr=rd64(rd64(argv[0])+slot*8);
    if (!addr || count>16) r_fault(c,SITE,"COM probe dispatch");
    c->rsp=(c->stack_hi-16*8)&~15ull;
    for (unsigned i=4;i<count;i++) wr64(c->rsp+i*8,argv[i]);
    c->rcx=count>0?argv[0]:0; c->rdx=count>1?argv[1]:0;
    c->r8=count>2?argv[2]:0; c->r9=count>3?argv[3]:0;
    uint64_t expected=c->rsp;
    PUSH(c,UINT64_C(0x475846));
    r_call_ind(c,addr,0);
    if (c->rsp!=expected) r_fault(c,0,"COM stack restoration");
    return c->rax;
}
void w_graphics_test(CPU *c) {
    char result[384];
    if (W->has_display && !gfx_bind_window(W->graphics,0x10010))
        r_fault(c,0,"probe window binding");
    if (!gfx_probe(c,drive,W->has_display,result,sizeof result)) {
        w_trace(M,"GFX_PROBE failed=%s",result);
        r_fault(c,0,"COM probe failure");
    }
    w_trace(M,"GFX_PROBE passed %s",result);
}
