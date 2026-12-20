#include "win.h"
#include "bridge.h"
#include <time.h>
#include <errno.h>
#include <sys/resource.h>

static uint64_t *tls_value(WinThread *t, unsigned i) {
    return i<64?(uint64_t *)(t->machine->teb+R_TLS_OFFSET+i*8):&t->expansion[i-64];
}

static void slot_alloc(CPU *c, bool fls) {
    unsigned limit=fls?128:MAX_SLOTS;
    if (fls && A(0)) r_require_guest(c,A(0),SITE);
    LOCK(W);
    atomic_ulong *used=fls?W->fls:W->tls;
    unsigned i=0;
    while (i<limit && used[i]) i++;
    if (i==limit) { UNLOCK(W); FAIL(8,UINT32_MAX); }
    if (fls) W->fls_fn[i]=A(0);
    WinThread *main=W->main->win;
    __atomic_store_n(fls?main->fls+i:tls_value(main,i),0,__ATOMIC_RELAXED);
    for (WinThread *t=W->workers;t;t=t->next) if (t->machine && !t->finished) {
        __atomic_store_n(fls?t->fls+i:tls_value(t,i),0,__ATOMIC_RELAXED);
    }
    atomic_store_explicit(&used[i],1,memory_order_release);
    UNLOCK(W);
    RET(i);
}
static void slot_access(CPU *c, bool fls, unsigned op) {
    unsigned i=D(0), limit=fls?128:MAX_SLOTS;
    atomic_ulong *used=fls?W->fls:W->tls;
    if (!op) {
        if (i>=limit || !atomic_load_explicit(&used[i],memory_order_acquire)) FAIL(87,0);
        uint64_t value=__atomic_load_n(fls?T->fls+i:tls_value(T,i),__ATOMIC_RELAXED);
        w_error(c,0);
        RET(value);
    }
    LOCK(W);
    if (i>=limit || !used[i]) { UNLOCK(W); FAIL(87,0); }
    uint64_t *slot=fls?T->fls+i:tls_value(T,i);
    uint64_t v=*slot, fn=0;
    if (op==1) *slot=A(1);
    if (op==2) {
        used[i]=*slot=0;
        if (fls) { fn=W->fls_fn[i]; W->fls_fn[i]=0; }
    }
    UNLOCK(W);
    if (fn && v) r_callback(c,fn,&v,1);
    RET(1);
}
W_API(kernel32, FlsAlloc) { slot_alloc(c,true); }
W_API(kernel32, FlsFree) { slot_access(c,true,2); }
W_API(kernel32, FlsGetValue) { slot_access(c,true,0); }
W_API(kernel32, FlsSetValue) { slot_access(c,true,1); }
W_API(kernel32, TlsAlloc) { slot_alloc(c,false); }
W_API(kernel32, TlsFree) { slot_access(c,false,2); }
W_API(kernel32, TlsGetValue) { slot_access(c,false,0); }
W_API(kernel32, TlsSetValue) { slot_access(c,false,1); }

static bool thread_tls(RMachine *m) {
    w_init_teb(m);
    uint64_t next=m->teb+R_TLS_DATA;
    for (unsigned i=0;i<m->loader->count;i++) {
        RModule *mod=&m->loader->modules[i];
        if (mod->tls_index==UINT32_MAX) continue;
        uint64_t base=mod->spec->base;
        uint64_t tls=base+rd32(base+mod->dirs+8*9);
        size_t bytes=rd64(tls+8)-rd64(tls);
        unsigned shift=(rd32(tls+36)>>20)&15;
        size_t align=shift?1ull<<(shift-1):16;
        next=(next+align-1)&~(align-1);
        if (!r_in_span(next,bytes+rd32(tls+32),m->teb+R_TLS_DATA,m->teb+R_DATA_BYTES)) return false;
        memcpy((void *)next,(const void *)rd64(tls),bytes);
        mod->tls_block=next;
        wr64(m->teb+R_TLS_VECTOR+mod->tls_index*8,next);
        next+=bytes+rd32(tls+32);
    }
    return true;
}

static bool notify(RMachine *m, unsigned reason) {
    RLoader *l=m->loader;
    for (unsigned i=0;i<l->attach_count;i++) {
        RModule *mod=&l->modules[l->order[reason==2?i:l->attach_count-1-i]];
        for (unsigned j=0;j<mod->callback_count;j++)
            if (r_invoke(m,"TLS_THREAD",rd64(mod->callbacks+8*j),mod->spec->base,reason,0)) return false;
        if (mod->id && mod->spec->entry_rva && r_invoke(m,"DLL_THREAD",
            mod->spec->base+mod->spec->entry_rva,mod->spec->base,reason,0)) return false;
    }
    return true;
}
static void *worker(void *arg) {
    WinThread *t=arg;
    WinProcess *p=t->process;
    RMachine *m=t->machine;
    Obj *self=t->self;
    w_attach_faults(m);
    LOCK(p);
    t->tid=self->tid=gettid();
    bool ok=thread_tls(m);
    w_signal(p);
    while (self->suspend && !p->stopping) pthread_cond_wait(&p->changed,&p->lock);
    UNLOCK(p);
    int status=R_INVOKE_OK;
    if (!p->stopping) {
        if (ok && notify(m,2)) {
            status=self->start?r_invoke(m,"CreateThread",self->start,self->param,0,0):w_audio_loop(m);
            if (!status) t->exit_code=(uint32_t)m->cpu.rax;
            if (status==W_THREAD_EXIT) status=0;
        } else status=R_FAULT;
        if (!status && !p->stopping) {
            for (unsigned i=0;i<LEN(t->fls);i++) {
                LOCK(p); uint64_t fn=p->fls_fn[i], value=t->fls[i]; t->fls[i]=0; UNLOCK(p);
                if (value && fn && r_invoke(m,"FLS_DESTRUCTOR",fn,value,0,0)) { status=R_FAULT; break; }
            }
            if (!status && !notify(m,3)) status=R_FAULT;
        }
    }
    w_flush_calls(t);
    w_trace(m,"THREAD_EXIT status=%d code=%u",status,t->exit_code);
    w_detach_faults();
    LOCK(p);
    if (status && status!=W_EXIT && !p->stopping) {
        p->child_faults++; p->stopping=true;
        if (!p->first[0]) snprintf(p->first,sizeof p->first,"thread %u %.450s",t->tid,
                                  m->miss[0]?m->miss:m->error);
    }
    p->misses+=m->stats.recomp_miss_count;
    for (unsigned i=0;i<MAX_HANDLES;i++) {
        Obj *o=p->handles[i].obj;
        if (o && o->kind==MUTEX && o->owner==t->tid) {
            o->owner=o->count=0; o->abandoned=true;
        }
    }
    self->status=t->exit_code; self->count=1;
    t->finished=true; p->completed++;
    w_put_locked(self); t->self=NULL;
    w_signal(p); UNLOCK(p);
    if (p->stopping) gfx_wake_stop(p->graphics);
    return NULL;
}
static void destroy_worker(WinThread *t) {
    RMachine *m=t->machine;
    w_thread_close(t);
    r_eh_reset(m);
    r_close(m);
    free(m->loader); free(m); free(t);
}
static uint64_t spawn_worker(CPU *c, uint64_t start, uint64_t arg, uint64_t tid, unsigned flags);
W_API(kernel32, CreateThread) {
    uint64_t start=A(2), arg=A(3), tid=A(5);
    unsigned flags=D(4);
    w_trace(M,"THREAD_CREATE origin=%#lx entry=%#lx stack=%lu param=%#lx flags=%#x",
            SITE,start,A(1),arg,flags);
    // Record only exact stack words in the PE code range for post-run
    // call-site validation. These candidates are not an unwind or new seeds.
    for (uint64_t q=c->rsp;q<c->stack_hi && q-c->rsp<1024;q+=8) {
        uint64_t word=rd64(q);
        RModule *mod=r_owner(M,word);
        if (mod && mod->spec->base==R_EXE_LO)
            w_trace(M,"THREAD_STACK offset=%#lx candidate=%#lx",q-c->rsp,word);
    }
    if ((flags&~0x10004u) || A(1)>R_STACK_BYTES || (tid && !w_ptr(c,tid,4,true))) FAIL(87,0);
    r_require_guest(c,start,SITE);
    uint64_t id=spawn_worker(c,start,arg,tid,flags);
    if (!id) FAIL(8,0);
    RET(id);
}
// The mixer needs its own TEB, stack, callback CPU, fault handler and join.
// A null entry is internal only. CreateThread validates every guest target.
bool w_audio_worker(CPU *c) {
    uint64_t id=spawn_worker(c,0,0,0,0);
    if (!id) return false;
    LOCK(W);
    Handle *h=&W->handles[((id&65535)>>2)-1];
    w_put_locked(h->obj);
    h->obj=NULL;
    UNLOCK(W);
    return true;
}
static uint64_t spawn_worker(CPU *c, uint64_t start, uint64_t arg, uint64_t tid, unsigned flags) {
    WinThread *t=calloc(1,sizeof *t);
    RMachine *m=calloc(1,sizeof *m);
    RLoader *l=calloc(1,sizeof *l);
    Obj *o=w_obj(THREAD);
    if (!t || !m || !l || !o) { free(t); free(m); free(l); free(o); return 0; }
    // Only copy the immutable PE plan and binding table. Diagnostic counters,
    // active host call site, guest CPU, EH and stop context are per thread.
    RLoader *src=M->loader;
    l->count=src->count; l->host_count=src->host_count; l->attach_count=src->attach_count;
    l->tls_count=src->tls_count;
    memcpy(l->modules,src->modules,sizeof l->modules);
    memcpy(l->order,src->order,sizeof l->order);
    memcpy(l->host,src->host,l->host_count*sizeof *l->host);
    m->module=M->module; m->loader=l; m->win=t;
    t->machine=m; t->process=W; t->self=o;
    o->suspend=!!(flags&4); o->start=start; o->param=arg; o->status=259;
    if (!r_thread_arena(m)) { free(o); destroy_worker(t); return 0; }
    LOCK(W);
    uint64_t id=w_new_locked(W,o);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a,8u<<20);
    int err=id?pthread_create(&t->host,&a,worker,t):EAGAIN;
    pthread_attr_destroy(&a);
    if (err) {
        if (id) W->handles[((id&65535)>>2)-1].obj=NULL;
        UNLOCK(W); free(o); destroy_worker(t); return 0;
    }
    o->refs++;
    t->next=W->workers; W->workers=t; W->threads++;
    while (!t->tid) pthread_cond_wait(&W->changed,&W->lock);
    if (tid) wr32(tid,t->tid);
    UNLOCK(W);
    return id;
}
static unsigned target_tid(CPU *c) {
    if (A(0)==INVALID-1) return T->tid;
    Obj *o=w_get_locked(W,A(0),THREAD);
    return o && !o->count?o->tid:0;
}
W_API(kernel32, SetThreadIdealProcessor) {
    LOCK(W);
    unsigned tid=target_tid(c);
    UNLOCK(W);
    if (!tid) FAIL(W_INVALID_HANDLE,UINT32_MAX);
    unsigned cpu=D(1);
    if (cpu!=64 && cpu>=(unsigned)sysconf(_SC_NPROCESSORS_ONLN)) FAIL(W_INVALID_PARAMETER,UINT32_MAX);
    // Linux affinity restricts scheduling. This API is only a soft hint.
    // Bionic has no equivalent hint. Leave affinity untouched and report
    // ERROR_NOT_SUPPORTED instead of claiming a previous preference.
    w_trace(M,"IDEAL_PROCESSOR tid=%u requested=%u error=50 affinity_unchanged=1",tid,cpu);
    FAIL(50,UINT32_MAX);
}
W_API(kernel32, SetThreadPriority) {
    int priority=S(1);
    if ((priority<-2 || priority>2) && priority!=-15 && priority!=15) FAIL(87,0);
    int value=priority==-15?19:priority==15?-10:-2*priority;
    LOCK(W);
    unsigned tid=target_tid(c);
    int rc=tid?setpriority(PRIO_PROCESS,tid,value):-1;
    int reason=tid && rc?errno:0;
    UNLOCK(W);
    w_trace(M,"PRIORITY tid=%u win=%d nice=%d rc=%d errno=%d",tid,priority,value,rc,reason);
    if (rc) FAIL(tid?5:6,0);
    RET(1);
}
W_API(kernel32, GetThreadPriority) {
    LOCK(W);
    unsigned tid=target_tid(c);
    errno=0;
    int v=tid?getpriority(PRIO_PROCESS,tid):0,err=errno;
    UNLOCK(W);
    if (!tid || err) FAIL(6,INT32_MAX);
    RET(v<=-10?15:v<=-4?2:v>=19?-15:v>=4?-2:-v/2);
}
W_API(kernel32, ResumeThread) {
    LOCK(W);
    Obj *o=w_get_locked(W,A(0),THREAD);
    unsigned previous=o?o->suspend:UINT32_MAX;
    if (o && previous) { o->suspend--; w_signal(W); }
    UNLOCK(W);
    if (!o) FAIL(6,UINT32_MAX);
    RET(previous);
}
W_API(kernel32, GetExitCodeThread) {
    if (!w_ptr(c,A(1),4,true)) FAIL(87,0);
    LOCK(W); Obj *o=w_get_locked(W,A(0),THREAD);
    if (o) wr32(A(1),o->status);
    UNLOCK(W);
    if (!o) FAIL(6,0);
    RET(1);
}
void w_flush_calls(WinThread *t) {
    WinProcess *p=t->process;
    for (unsigned i=0;i<p->main->loader->host_count;i++)
        if (t->local_hits[i]) {
            atomic_fetch_add_explicit(&p->counts[i],t->local_hits[i],memory_order_relaxed);
            t->local_hits[i]=0;
        }
    if (t->unreported) atomic_fetch_add_explicit(&p->calls,t->unreported,memory_order_relaxed);
    t->unreported=0;
}
static void fold_counts(WinProcess *p,WinThread *t) {
    w_flush_calls(t);
    for (unsigned i=0;i<LEN(t->yield_sites) && t->yield_sites[i].calls;i++) {
        const typeof(t->yield_sites[0]) *s=&t->yield_sites[i];
        w_trace(p->main,"YIELD_SITE thread=%u site=%#lx ret=%#lx calls=%lu sleeps=%lu",
                t->tid,s->site,s->ret,s->calls,s->sleeps);
    }
    if (t->yield_overflow) w_trace(p->main,"YIELD_OVERFLOW thread=%u calls=%lu",t->tid,t->yield_overflow);
    if (t->yields || t->targeted_waits || t->targeted_wakes || t->critical_waits)
        w_trace(p->main,"WORKER_SYNC thread=%u yields=%lu sem_wait=%lu sem_notify=%lu cs_wait=%lu",
                t->tid,t->yields,t->targeted_waits,t->targeted_wakes,t->critical_waits);
}

bool w_workers_finish(WinProcess *p) {
    if (p->stopping) gfx_wake_stop(p->graphics);
    struct timespec end;
    clock_gettime(CLOCK_REALTIME,&end); end.tv_sec+=3;
    LOCK(p);
    w_signal(p);
    while (p->completed!=p->threads) {
        int rc=pthread_cond_timedwait(&p->changed,&p->lock,&end);
        if (rc) { UNLOCK(p); return false; }
    }
    UNLOCK(p);
    fold_counts(p,p->main->win);
    while (p->workers) {
        WinThread *t=p->workers;
        pthread_join(t->host,NULL);
        p->workers=t->next;
        fold_counts(p,t);
        // Each guest worker owns a distinct RMachine. Include its dispatch
        // and execution-policy counters only after it has stopped.
        p->main->stats.static_calls+=t->machine->stats.static_calls;
        p->main->stats.cpuid_calls+=t->machine->stats.cpuid_calls;
        p->main->stats.guest_jit_calls+=t->machine->stats.guest_jit_calls;
        p->main->stats.gameplay_guest_codegen+=t->machine->stats.gameplay_guest_codegen;
        destroy_worker(t);
    }
    return true;
}
