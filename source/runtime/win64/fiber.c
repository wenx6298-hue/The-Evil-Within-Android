// Cooperative fibers. Never install a guest PC as a native return address.
// Only the first host stack enters fiber_start. A resumed stack returns to
// w_swap_stack's caller on the same Bionic thread, preserving x18.
#include "win.h"
#include <sys/mman.h>

typedef struct {
    uint64_t sp, link, saved[11], d[8], fpcr, fpsr;
} HostStack;
struct Fiber {
    HostStack host;
    Fiber *next;
    WinThread *owner;
    CPU cpu;
    struct REh *eh;
    uint64_t parameter, start, site, token;
    uint64_t fls[128];
    void *arena;
    size_t bytes;
};
extern void w_swap_stack(HostStack *, HostStack *);
extern void w_fiber_trampoline(void);
_Static_assert(offsetof(HostStack,d)==104 && offsetof(HostStack,fpcr)==168, "AAPCS64 frame");

_Noreturn void w_fiber_start(Fiber *f) {
    RMachine *m=f->owner->machine;
    CPU *c=&m->cpu;
    c->rcx=f->parameter;
    c->rsp=c->stack_hi-32;
    PUSH(c,UINT64_C(0x4649424552));
    r_call_ind(c,f->start,f->site);
    f->owner->exit_code=0;
    siglongjmp(m->stop,W_THREAD_EXIT);
}
static Fiber *find_fiber(WinThread *t, uint64_t addr) {
    for (Fiber *f=t->fibers;f;f=f->next) if ((uint64_t)f==addr) return f;
    return NULL;
}
static void attach(CPU *c, Fiber *f) {
    T->fiber=f;
    wr64(c->gsbase+0x20,(uint64_t)&f->parameter);
    wr64(c->gsbase+8,M->stack_hi=c->stack_hi);
    wr64(c->gsbase+16,M->stack_lo=c->stack_lo);
}
W_API(kernel32, ConvertThreadToFiber) {
    if (T->fiber) FAIL(1280,0);
    Fiber *f=calloc(1,sizeof *f);
    if (!f) FAIL(8,0);
    f->owner=T; f->parameter=A(0); f->next=T->fibers;
    T->fibers=f;
    attach(c,f);
    RET(&f->parameter);
}
W_API(kernel32, CreateFiber) {
    if (A(0)>R_STACK_BYTES) FAIL(87,0);
    r_require_guest(c,A(1),SITE);
    Fiber *f=calloc(1,sizeof *f);
    if (!f) FAIL(8,0);
    size_t pg=M->page, size=R_STACK_BYTES;
    f->bytes=2*size+3*pg;
    uint8_t *p=mmap(NULL,f->bytes,PROT_NONE,MAP_ANONYMOUS|MAP_PRIVATE,-1,0);
    if (p==MAP_FAILED || mprotect(p+pg,size,PROT_READ|PROT_WRITE) ||
        mprotect(p+2*pg+size,size,PROT_READ|PROT_WRITE)) {
        if (p!=MAP_FAILED) munmap(p,f->bytes);
        free(f); FAIL(8,0);
    }
    f->arena=p;
    f->start=A(1); f->parameter=A(2); f->site=SITE;
    f->host.sp=(uintptr_t)p+f->bytes-pg;
    f->host.link=(uintptr_t)w_fiber_trampoline;
    f->host.saved[0]=(uint64_t)f;
    f->cpu=(CPU){.thread=M,.stack_lo=(uintptr_t)p+pg,.stack_hi=(uintptr_t)p+pg+size,
                 .gsbase=c->gsbase,.fcw=0x37f,.mxcsr=0x1f80};
    f->owner=T; f->next=T->fibers; T->fibers=f;
    RET(&f->parameter);
}
W_API(kernel32, SwitchToFiber) {
    Fiber *from=T->fiber,*to=find_fiber(T,A(0)-offsetof(Fiber,parameter));
    if (!from || !to || from==to) r_fault(c,SITE,"invalid SwitchToFiber");
    from->cpu=*c; from->eh=M->eh; from->site=SITE; from->token=M->active_token;
    LOCK(W);
    memcpy(from->fls,T->fls,sizeof from->fls);
    memcpy(T->fls,to->fls,sizeof to->fls);
    UNLOCK(W);
    M->eh=to->eh; to->eh=NULL;
    M->active_token=to->token; SITE=to->site;
    *c=to->cpu;
    attach(c,to);
    w_swap_stack(&from->host,&to->host);
}
static void release_fiber(Fiber *f) {
    free(f->eh);
    if (f->arena) munmap(f->arena,f->bytes);
    free(f);
}
W_API(kernel32, DeleteFiber) {
    Fiber **slot=&T->fibers;
    while (*slot && (uint64_t)&(*slot)->parameter!=A(0)) slot=&(*slot)->next;
    Fiber *f=*slot;
    if (!f || f==T->fiber || !f->arena) r_fault(c,SITE,"invalid DeleteFiber");
    for (unsigned i=0;i<LEN(f->fls);i++)
        if (W->fls_fn[i] && f->fls[i]) r_callback(c,W->fls_fn[i],&f->fls[i],1);
    *slot=f->next;
    release_fiber(f);
}
void w_thread_close(WinThread *t) {
    while (t->fibers) {
        Fiber *f=t->fibers; t->fibers=f->next;
        release_fiber(f);
    }
}
