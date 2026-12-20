#include "win.h"
#include <errno.h>
#include <sched.h>
#include <time.h>

// A generation token, not an unchecked native pointer. Handle ownership and
// outstanding waits are distinct references to the underlying kernel object.
Obj *w_obj(enum Kind kind) {
    Obj *o=calloc(1,sizeof *o);
    if (o && kind==SEMAPHORE && pthread_cond_init(&o->ready,NULL)) {
        free(o); return NULL;
    }
    if (o) { o->fd=-1; o->kind=kind; }
    return o;
}
uint64_t w_new_locked(WinProcess *p, Obj *o) {
    for (unsigned i=0;i<MAX_HANDLES;i++) {
        Handle *h=&p->handles[i];
        if (!h->obj) {
            h->obj=o; o->refs++;
            h->gen=h->gen%0x7fff+1;
            return ((uint64_t)h->gen<<16)|((i+1)<<2);
        }
    }
    return 0;
}
Obj *w_get_locked(WinProcess *p, uint64_t token, enum Kind kind) {
    unsigned i=((token&65535)>>2)-1;
    if (i>=MAX_HANDLES || token&3) return NULL;
    Handle *h=&p->handles[i];
    if (h->gen!=(token>>16) || !h->obj || (kind!=ANY && h->obj->kind!=kind)) return NULL;
    return h->obj;
}
Obj *w_get(WinProcess *p, uint64_t token, enum Kind kind) {
    LOCK(p);
    Obj *o=w_get_locked(p,token,kind);
    if (o) o->refs++;
    UNLOCK(p);
    return o;
}
void w_put_locked(Obj *o) {
    if (o && !--o->refs) {
        if (o->fd>=0) close(o->fd);
        if (o->kind==SEARCH) w_files_close(o);
        if (o->kind==SEMAPHORE) pthread_cond_destroy(&o->ready);
        free(o);
    }
}
void w_put(WinProcess *p, Obj *o) { LOCK(p); w_put_locked(o); UNLOCK(p); }
// All wait-set transitions are under p->lock. A held object outlives
// CloseHandle. Shutdown also wakes private queues, even for closed handles.
void w_signal(WinProcess *p) {
    pthread_cond_broadcast(&p->changed);
    if (p->stopping) {
        WinThread *t=p->main->win;
        if (t->sleeping) pthread_cond_broadcast(t->sleeping);
        for (t=p->workers;t;t=t->next)
            if (t->sleeping) pthread_cond_broadcast(t->sleeping);
    }
}
static void notify_ready(WinThread *t,Obj *o) {
    if (o->single) {
        t->targeted_wakes++;
        if (o->manual || o->count>1) pthread_cond_broadcast(&o->ready);
        else pthread_cond_signal(&o->ready);
    }
    if (o->multiple) w_signal(t->process);
}
static bool close_locked(WinProcess *p, uint64_t h) {
    Obj *o=w_get_locked(p,h,ANY);
    if (!o) return false;
    p->handles[((h&65535)>>2)-1].obj=NULL;
    w_put_locked(o); return true;
}
W_API(kernel32, CloseHandle) {
    LOCK(W); bool ok=close_locked(W,A(0)); UNLOCK(W);
    if (!ok) FAIL(6,0);
    RET(1);
}
W_API(kernel32, DuplicateHandle) {
    if (A(0)!=INVALID || A(2)!=INVALID || !w_ptr(c,A(3),8,true) || !(D(6)&2)) FAIL(50,0);
    LOCK(W);
    Obj *o=w_get_locked(W,A(1),ANY);
    uint64_t h=o?w_new_locked(W,o):0;
    if (D(6)&1) close_locked(W,A(1));
    UNLOCK(W);
    if (!h) FAIL(o?8:6,0);
    wr64(A(3),h); RET(1);
}
static void create(CPU *c, enum Kind kind, bool wide) {
    char name[256]="";
    unsigned index=kind==EVENT||kind==SEMAPHORE?3:2;
    if (A(index) && !w_string(c,A(index),wide,name,sizeof name)) FAIL(87,0);
    if (kind==SEMAPHORE && (S(1)<0 || S(2)<=0 || S(1)>S(2))) FAIL(87,0);
    LOCK(W);
    Obj *o=NULL;
    if (name[0]) {
        for (unsigned i=0;i<MAX_HANDLES;i++) {
            Obj *q=W->handles[i].obj;
            if (q && !strcmp(q->name,name)) { o=q; break; }
        }
    }
    if (o && o->kind!=kind) { UNLOCK(W); FAIL(6,0); }
    bool exists=o!=NULL;
    if (!o) {
        o=w_obj(kind);
        if (!o) { UNLOCK(W); FAIL(8,0); }
        strcpy(o->name,name);
        if (kind==MUTEX && D(1)) { o->owner=T->tid; o->count=1; }
        if (kind==EVENT || kind==TIMER) { o->manual=!!D(1); o->count=kind==EVENT && !!D(2); }
        if (kind==SEMAPHORE) { o->count=D(1); o->max=D(2); }
    }
    uint64_t token=w_new_locked(W,o);
    if (!token && !exists) {
        if (kind==SEMAPHORE) pthread_cond_destroy(&o->ready);
        free(o);
    }
    UNLOCK(W);
    if (!token) FAIL(8,0);
    w_error(c,exists?183:0); RET(token);
}
W_API(kernel32, CreateMutexA) { create(c,MUTEX,false); }
W_API(kernel32, CreateMutexW) { create(c,MUTEX,true); }
W_API(kernel32, CreateEventA) { create(c,EVENT,false); }
W_API(kernel32, CreateEventW) { create(c,EVENT,true); }
W_API(kernel32, CreateSemaphoreA) { create(c,SEMAPHORE,false); }
W_API(kernel32, CreateSemaphoreW) { create(c,SEMAPHORE,true); }
W_API(kernel32, CreateWaitableTimerA) { create(c,TIMER,false); }
W_API(kernel32, SetWaitableTimer) {
    if (A(3) || D(5) || S(2)<0 || !w_ptr(c,A(1),8,false)) FAIL(50,0);
    int64_t due=(int64_t)rd64(A(1));
    uint64_t delay;
    if (due<0) delay=0ull-(uint64_t)due;
    else {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME,&ts);
        uint64_t now=(ts.tv_sec+11644473600ull)*10000000+ts.tv_nsec/100;
        delay=(uint64_t)due>now?due-now:0;
    }
    if (delay>INT64_MAX/100) FAIL(87,0);
    LOCK(W);
    Obj *o=w_get_locked(W,A(0),TIMER);
    if (o) {
        o->due=w_clock()+delay*100; o->period=1000000ull*D(2); o->count=0;
        w_signal(W);
    }
    UNLOCK(W);
    if (!o) FAIL(6,0);
    RET(1);
}
static void set_event(CPU *c, bool set) {
    LOCK(W); Obj *o=w_get_locked(W,A(0),EVENT);
    if (o) { o->count=set; if (set) w_signal(W); }
    UNLOCK(W);
    if (!o) FAIL(6,0);
    RET(1);
}
W_API(kernel32, SetEvent) { set_event(c,true); }
W_API(kernel32, ResetEvent) { set_event(c,false); }
W_API(kernel32, ReleaseSemaphore) {
    if (S(1)<=0 || (A(2) && !w_ptr(c,A(2),4,true))) FAIL(87,0);
    LOCK(W); Obj *o=w_get_locked(W,A(0),SEMAPHORE);
    if (!o || D(1)>o->max-o->count) { UNLOCK(W); FAIL(o?298:6,0); }
    if (A(2)) wr32(A(2),o->count);
    o->count+=D(1); notify_ready(T,o); UNLOCK(W); RET(1);
}
W_API(kernel32, ReleaseMutex) {
    LOCK(W); Obj *o=w_get_locked(W,A(0),MUTEX);
    if (!o || o->owner!=T->tid) { UNLOCK(W); FAIL(o?288:6,0); }
    if (!--o->count) { o->owner=0; w_signal(W); }
    UNLOCK(W); RET(1);
}
static bool ready(Obj *o, uint32_t tid, uint64_t now, uint64_t *wake) {
    if (o->kind==MUTEX) return !o->owner || o->owner==tid;
    if (o->kind==TIMER && o->due) {
        if (o->due<=now) {
            o->count=1;
            o->due=o->period?o->due+((now-o->due)/o->period+1)*o->period:0;
        }
        if (o->due && o->due<*wake) *wake=o->due;
    }
    return o->count>0;
}
static bool take(Obj *o, uint32_t tid) {
    if (o->kind==MUTEX) {
        o->owner=tid; o->count++;
        bool abandoned=o->abandoned; o->abandoned=false;
        return abandoned;
    }
    if (o->kind==SEMAPHORE || ((o->kind==EVENT || o->kind==TIMER) && !o->manual)) o->count--;
    return false;
}
static void wait_objects(CPU *c, unsigned n, uint64_t array, bool all, uint32_t ms) {
    if (!n || n>64 || (!array && n>1) || (array && !w_ptr(c,array,8*n,false))) FAIL(87,UINT32_MAX);
    Obj *held[64]={0};
    uint64_t deadline=ms==UINT32_MAX?UINT64_MAX:w_clock()+ms*1000000ull;
    unsigned result=UINT32_MAX,err=0;
    LOCK(W);
    for (unsigned i=0;i<n;i++) {
        uint64_t h=array?rd64(array+8*i):A(0);
        Obj *o=w_get_locked(W,h,ANY);
        if (!o || (o->kind!=MUTEX && o->kind!=EVENT && o->kind!=SEMAPHORE &&
                   o->kind!=THREAD && o->kind!=TIMER && o->kind!=FILE_OBJ)) { err=6; break; }
        for (unsigned j=0;j<i;j++) if (o==held[j] && all) err=87;
        o->refs++; held[i]=o;
    }
    // Overlapped file completions can signal events via w_signal, so
    // only semaphores have a private queue. Events retain the broad wake.
    Obj *one=!err && n==1 && held[0]->kind==SEMAPHORE ? held[0] : NULL;
    if (one) one->single++;
    else for (unsigned i=0;i<n;i++) if (held[i]) held[i]->multiple++;
    while (!err && !W->stopping) {
        uint64_t now=w_clock(), wake=deadline;
        unsigned available=0, first=n;
        for (unsigned i=0;i<n;i++) if (ready(held[i],T->tid,now,&wake)) {
            if (first==n) first=i;
            available++;
        }
        if (all?available==n:available>0) {
            result=all?0:first;
            for (unsigned i=0;i<n;i++) if (all || first==i)
                if (take(held[i],T->tid) && result<128) result=128+i;
            break;
        }
        if (now>=deadline) { result=258; break; }
        pthread_cond_t *cv=one?&one->ready:&W->changed;
        if (one) { T->sleeping=cv; T->targeted_waits++; }
        if (wake==UINT64_MAX) pthread_cond_wait(cv,&W->lock);
        else {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME,&ts);
            uint64_t ns=ts.tv_nsec+wake-now;
            ts.tv_sec+=ns/1000000000; ts.tv_nsec=ns%1000000000;
            int rc=pthread_cond_timedwait(cv,&W->lock,&ts);
            if (rc && rc!=ETIMEDOUT) err=87;
        }
    }
    T->sleeping=NULL;
    if (one) one->single--;
    else for (unsigned i=0;i<n;i++) if (held[i]) held[i]->multiple--;
    for (unsigned i=0;i<n;i++) w_put_locked(held[i]);
    UNLOCK(W);
    if (W->stopping) r_fault(c,SITE,"wait interrupted by process stop");
    if (err) FAIL(err,UINT32_MAX);
    RET(result);
}
W_API(kernel32, WaitForSingleObject) { wait_objects(c,1,0,false,D(1)); }
W_API(kernel32, WaitForMultipleObjects) { wait_objects(c,D(0),A(1),!!D(2),D(3)); }
W_API(kernel32, SwitchToThread) {
    WinThread *t=T;
    ++t->yields;
    // r_call_ind already validated the Win64 frame. An import tail jump
    // keeps the caller's original return PC at the top of the guest stack.
    uint64_t ret=rds64(c->rsp);
    // Only these pinned call sites discard EAX and immediately re-read
    // a job-list completion/dependency counter. Never sleep in the job
    // executor, GetData, CRT initialization or an arbitrary guest lock.
    bool poll=SITE==0x140cb3710 && (ret==0x140cdcbab || ret==0x140cdbdac ||
                                   ret==0x140cdbc86 || ret==0x140cdbdf5 || ret==0x140cdcbf5);
    if (t->yield_last!=ret) { t->yield_last=ret; t->yield_run=0; }
    // Give short dependencies a chance to complete without timer wakeup
    // latency. The 8-yield / 20 us experiment saved CPU but cost frame time.
    bool backoff=poll && !atomic_load_explicit(&W->plain_yield,memory_order_relaxed)
                 && ++t->yield_run>32;
    if (W->measure_frames) {
        unsigned i=0;
        for (;i<LEN(t->yield_sites);++i) {
            typeof(t->yield_sites[0]) *s=&t->yield_sites[i];
            if (s->calls && (s->ret!=ret || s->site!=SITE)) continue;
            s->ret=ret; s->site=SITE; ++s->calls; s->sleeps+=backoff;
            break;
        }
        if (i==LEN(t->yield_sites)) ++t->yield_overflow;
    }
    if (backoff) {
        ++t->yield_sleeps;
        const struct timespec pause={.tv_nsec=10000};
        RET(nanosleep(&pause,NULL)==0);
    }
    RET(sched_yield()==0);
}
W_API(kernel32, Sleep) {
    if (!D(0)) { sched_yield(); return; }
    uint64_t deadline=w_clock()+D(0)*1000000ull;
    for (;;) {
        uint64_t now=w_clock();
        if (now>=deadline) return;
        if (W->stopping) r_fault(c,SITE,"sleep interrupted by process stop");
        uint64_t ns=deadline-now;
        struct timespec ts={0,ns<50000000?ns:50000000};
        nanosleep(&ts,NULL);
    }
}

struct Sync {
    Sync *next;
    uint64_t address;
    uint32_t owner, count, waiters;
    pthread_cond_t ready;
    bool once;
};
static Sync **bucket(WinProcess *p, uint64_t address) {
    return &p->sync[((address>>3)^(address>>12)) & (LEN(p->sync)-1)];
}
static Sync **sync_slot(WinProcess *p, uint64_t address, bool once) {
    Sync **s=bucket(p,address);
    while (*s && ((*s)->address!=address || (*s)->once!=once)) s=&(*s)->next;
    return s;
}
static Sync *new_sync_locked(WinProcess *p, uint64_t addr, bool once) {
    Sync *s=calloc(1,sizeof *s);
    if (s && pthread_cond_init(&s->ready,NULL)) { free(s); return NULL; }
    if (s) {
        Sync **head=bucket(p,addr);
        s->next=*head; s->address=addr; s->once=once;
        *head=s;
    }
    return s;
}
static void init_cs(CPU *c, unsigned spin) {
    uint64_t addr=A(0);
    if (!w_ptr(c,addr,40,true)) r_fault(c,SITE,"critical section address");
    LOCK(W);
    Sync *s=*sync_slot(W,addr,false);
    if (s || !new_sync_locked(W,addr,false)) { UNLOCK(W); r_fault(c,SITE,"critical section init"); }
    memset((void *)addr,0,40); wr32(addr+8,UINT32_MAX); wr64(addr+32,spin);
    UNLOCK(W); RET(1);
}
W_API(kernel32, InitializeCriticalSection) { init_cs(c,0); }
W_API(kernel32, InitializeCriticalSectionAndSpinCount) { init_cs(c,D(1)); }
W_API(kernel32, InitializeCriticalSectionEx) { init_cs(c,D(1)); }
static void cs(CPU *c, int action) {
    uint64_t addr=A(0);
    LOCK(W);
    Sync **slot=sync_slot(W,addr,false), *s=*slot;
    if (!s) { UNLOCK(W); r_fault(c,SITE,"unknown critical section"); }
    if (!action) {
        if (s->owner || s->waiters) { UNLOCK(W); r_fault(c,SITE,"deleting busy critical section"); }
        *slot=s->next;
        pthread_cond_destroy(&s->ready);
        free(s); UNLOCK(W); return;
    }
    if (action<0) {
        if (s->owner!=T->tid) { UNLOCK(W); r_fault(c,SITE,"critical section owner"); }
        // A critical section cannot satisfy a kernel-object wait. Only
        // contenders on this address need a wakeup, under the same lock.
        if (!--s->count) { s->owner=0; if (s->waiters) pthread_cond_signal(&s->ready); }
    } else {
        if (action==2 && s->owner && s->owner!=T->tid) { UNLOCK(W); RET(0); }
        s->waiters++;
        while (s->owner && s->owner!=T->tid && !W->stopping) {
            T->sleeping=&s->ready;
            T->critical_waits++;
            pthread_cond_wait(T->sleeping,&W->lock);
            T->sleeping=NULL;
        }
        s->waiters--;
        if (W->stopping) { UNLOCK(W); r_fault(c,SITE,"critical section interrupted"); }
        s->owner=T->tid; s->count++;
    }
    wr32(addr+8,s->count-1); wr32(addr+12,s->count); wr64(addr+16,s->owner);
    UNLOCK(W); RET(1);
}
W_API(kernel32, EnterCriticalSection) { cs(c,1); }
W_API(kernel32, TryEnterCriticalSection) { cs(c,2); }
W_API(kernel32, LeaveCriticalSection) { cs(c,-1); }
W_API(kernel32, DeleteCriticalSection) { cs(c,0); }
W_API(kernel32, InitOnceExecuteOnce) {
    uint64_t addr=A(0),callback=A(1),parameter=A(2),out=A(3);
    if ((addr&7) || !w_ptr(c,addr,8,true) || (out && !w_ptr(c,out,8,true))) FAIL(87,0);
    LOCK(W);
    Sync *s=*sync_slot(W,addr,true);
    if (!s) s=new_sync_locked(W,addr,true);
    if (!s || s->owner==T->tid) { UNLOCK(W); r_fault(c,SITE,"InitOnce recursion or allocation"); }
    while (s->owner && !W->stopping) pthread_cond_wait(&W->changed,&W->lock);
    if (W->stopping) { UNLOCK(W); r_fault(c,SITE,"InitOnce interrupted"); }
    uint64_t state=rd64(addr);
    if ((state&3)==2) {
        if (out) wr64(out,state&~3ull);
        UNLOCK(W); RET(1);
    }
    if (state) { UNLOCK(W); FAIL(87,0); }
    s->owner=T->tid; wr64(addr,1); UNLOCK(W);
    uint64_t args[]={addr,parameter,out};
    bool ok=(uint32_t)r_callback(c,callback,args,3)!=0;
    uint64_t context=ok && out?rd64(out):0;
    LOCK(W);
    wr64(addr,ok && !(context&3)?context|2:0);
    s->owner=0; w_signal(W); UNLOCK(W);
    if (context&3) FAIL(87,0);
    RET(ok);
}

void w_sync_close(WinProcess *p) {
    for (unsigned i=0;i<LEN(p->sync);i++)
        while (p->sync[i]) { Sync *s=p->sync[i]; p->sync[i]=s->next; pthread_cond_destroy(&s->ready); free(s); }
}
