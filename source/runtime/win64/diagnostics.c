// The guest sees only its own mapped modules, public exports and .pdata.
// No PDB, symbol server, or Android process address space is exposed.
#include "win.h"
#include <time.h>

W_API(imagehlp, SymGetOptions) {
    LOCK(W); uint32_t value=W->symbol_options; UNLOCK(W); RET(value);
}
W_API(imagehlp, SymSetOptions) {
    LOCK(W); unsigned value=W->symbol_options=D(0); UNLOCK(W); RET(value);
}
W_API(imagehlp, SymInitialize) {
    char path[2048]="";
    if (A(0)!=INVALID || (A(1) && !w_string(c,A(1),false,path,sizeof path))) FAIL(87,0);
    if (!D(2) || !M->loader->count) FAIL(50,0);
    LOCK(W);
    if (W->symbols) { UNLOCK(W); FAIL(87,0); }
    W->symbols=true;
    strcpy(W->symbol_path,path);
    UNLOCK(W);
    w_trace(M,"SYMBOLS modules=%u pdata=%u search=%.1200s source=guest_PE pdb=0",
            M->loader->count,M->loader->modules[0].pdata_count,path);
    RET(1);
}
W_API(imagehlp, SymCleanup) {
    LOCK(W);
    if (!W->symbols || A(0)!=INVALID) { UNLOCK(W); FAIL(6,0); }
    W->symbols=false;
    W->symbol_path[0]=0;
    UNLOCK(W); RET(1);
}
static RModule *module(CPU *c) {
    LOCK(W); bool enabled=W->symbols; UNLOCK(W);
    return enabled && A(0)==INVALID?r_owner(M,A(1)):NULL;
}
W_API(imagehlp, SymGetModuleBase64) {
    RModule *mod=module(c);
    if (!mod) FAIL(126,0);
    RET(mod->spec->base);
}
W_API(imagehlp, SymFunctionTableAccess64) {
    if (!module(c)) FAIL(126,0);
    CPU q=*c;
    q.rcx=A(1); q.rdx=c->gsbase+0x2fb0;
    r_lookup_function_entry(&q);
    RET(q.rax);
}
W_API(imagehlp, SymFromAddr) {
    RModule *mod=module(c);
    if (!mod) FAIL(126,0);
    uint64_t out=A(3),base=mod->spec->base;
    if (!w_ptr(c,out,88,true) || rd32(out)!=88 || !rd32(out+80) ||
        (A(2) && !w_ptr(c,A(2),8,true))) FAIL(87,0);
    uint32_t dir=rd32(base+mod->dirs);
    if (!dir || !r_in_image(mod,dir,40)) FAIL(1168,0);
    uint64_t d=base+dir;
    uint32_t total=rd32(d+24),names=rd32(d+32);
    if (!r_in_image(mod,names,4ull*total)) FAIL(1168,0);
    for (unsigned i=0;i<total;i++) {
        uint64_t name=base+rd32(base+names+4ull*i);
        const char *s; size_t size;
        if (!w_ansi(c,name,&s,&size) || r_export(mod,s,0)!=A(1)) continue;
        if (size>=rd32(out+80) || !w_ptr(c,out+84,size+1,true)) FAIL(122,0);
        memset((void *)(out+4),0,76);
        wr64(out+32,base);
        wr32(out+40,0x200); // SYMFLAG_EXPORT
        wr64(out+56,A(1));
        wr32(out+76,size);
        memcpy((void *)(out+84),s,size+1);
        if (A(2)) wr64(A(2),0);
        RET(1);
    }
    FAIL(1168,0);
}
W_API(imagehlp, SymGetLineFromAddr64) {
    if (!module(c)) FAIL(126,0);
    w_trace(M,"SYMBOLS no line table for %#lx",A(1)); FAIL(1168,0);
}

// Bionic high-resolution waits already use the monotonic clock. Honor a
// period only when its measured resolution is sufficient and balance it
// against matching timeEndPeriod calls. No global system timer changes.
W_API(winmm, timeBeginPeriod) {
    struct timespec resolution;
    unsigned period=D(0);
    if (!period || period>=LEN(W->timer_requests) ||
        clock_getres(CLOCK_MONOTONIC,&resolution) || resolution.tv_sec ||
        (uint64_t)resolution.tv_nsec>period*1000000ull) RET(97);
    LOCK(W); W->timer_requests[period]++; UNLOCK(W);
    w_trace(M,"TIMER requested_ms=%u resolution_ns=%ld",period,resolution.tv_nsec);
    RET(0);
}
W_API(winmm, timeEndPeriod) {
    unsigned period=D(0);
    LOCK(W);
    bool ok=period<LEN(W->timer_requests) && W->timer_requests[period];
    if (ok) W->timer_requests[period]--;
    UNLOCK(W);
    RET(ok?0:97);
}

// StackWalk64 for the local AMD64 pseudo-handles and the registered .pdata
// callbacks. Never unwind Android frames or expose a host return address.
static bool walk_callback(CPU *c,uint64_t token,void (*fn)(CPU *)) {
    if (!token) return true;
    uint64_t off=token-R_HOST_BASE;
    return !(off&15) && off/16<M->loader->host_count && M->loader->host[off/16].fn==fn;
}
W_API(imagehlp, StackWalk64) {
    uint64_t f=A(3),ctx=A(4);
    if (D(0)!=0x8664 || A(1)!=INVALID || A(2)!=INVALID-1 || A(5) || A(8) ||
        !walk_callback(c,A(6),w_imagehlp_SymFunctionTableAccess64) ||
        !walk_callback(c,A(7),w_imagehlp_SymGetModuleBase64)) FAIL(50,0);
    if (!w_ptr(c,f,264,true) || !w_ptr(c,ctx,1232,true) ||
        rd32(f+12)!=3 || rd32(f+44)!=3 || rd32(f+60)!=3) FAIL(87,0);
    const uint64_t pc=rd64(ctx+248),sp=rd64(ctx+152);
    if (!pc || !r_owner(M,pc-1) || !r_in_span(sp,8,c->stack_lo,c->stack_hi)) FAIL(259,0);
    uint64_t frame,data,row,primary;
    r_walk_frame(c,ctx,pc-1,&frame,&data,&row,&primary,0);
    uint64_t next=rd64(ctx+248),above=rd64(ctx+152);
    // The Win64 unwind restored nonvolatile RSI at the allocator's error
    // call. The PE moves this requested byte count into RDX at 0x140cebd76.
    if (next==0x140cebd7e)
        w_trace(M,"ALLOC_ERROR return=%#lx requested=%lu positioned=%u bounce=%u",
                next,rd64(ctx+168),T->positioned_reads,T->bounce_reads);
    if (above<=sp || above>c->stack_hi) FAIL(13,0);
    if (!next || !r_owner(M,next-1)) next=0;
    wr64(f,pc); wr64(f+16,next); wr32(f+28,3);
    wr64(f+32,frame); wr64(f+48,sp); wr64(f+80,row);
    w_trace(M,"STACK pc=%#lx return=%#lx frame=%#lx rsp=%#lx",pc,next,frame,sp);
    RET(1);
}

W_API(imagehlp, SymGetModuleInfo64) {
    RModule *mod=module(c);
    uint64_t p=A(2);
    if (!mod) FAIL(126,0);
    if (!w_ptr(c,p,0x690,true) || rd32(p)!=0x690) FAIL(87,0);
    const uint64_t base=mod->spec->base;
    const uint64_t nt=base+rd32(base+0x3c);
    memset((void *)(p+4),0,0x690-4);
    wr64(p+8,base); wr32(p+16,mod->spec->size);
    wr32(p+20,rd32(nt+8)); wr32(p+24,rd32(nt+24+64));
    // SymNone, no loaded PDB or public symbols for this EXE.
    snprintf((char *)(p+36),32,"%.31s",mod->spec->name);
    char *dot=strrchr((char *)(p+36),'.');
    if (dot) *dot=0;
    snprintf((char *)(p+68),256,"C:\\game\\%.247s",mod->spec->name);
    strcpy((char *)(p+324),(char *)(p+68));
    wr32(p+1672,rd16(nt+4));
    RET(1);
}
W_API(imagehlp, UnDecorateSymbolName) {
    // No MSVC undecorator. Plain, already undecorated names pass through.
    const char *s; size_t n;
    if (!w_ansi(c,A(0),&s,&n) || !n || !w_ptr(c,A(1),D(2),true)) FAIL(87,0);
    if (*s=='?' || *s=='_' || *s=='@') FAIL(50,0);
    if (n>=D(2)) FAIL(122,0);
    memmove(PTR(1),s,n+1); RET(n);
}
