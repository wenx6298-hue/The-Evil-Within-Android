// Win64 allocations are explicit capabilities. Only reserve with NOREPLACE,
// change protection inside a recorded allocation and never grant guest X.
#include "win.h"
#include <errno.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <android/sharedmem.h>
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
enum { RESERVE=0x2000, COMMIT=0x1000, DECOMMIT=0x4000, RELEASE=0x8000, GRAN=65536 };
struct Region {
    Region *next;
    uint64_t base;
    size_t bytes;
    unsigned initial, type;
    uint8_t prot[]; // 0 = reserved. Other values are Win32 PAGE_* flags.
};
struct Heap {
    Heap *next;
    uint64_t id, limit, used;
    uint32_t flags, mode;
};
struct Block {
    Block *next;
    Heap *owner;
    void *p;
    size_t size;
    Block *child[2];
    unsigned height;
};
struct Movable {
    Movable *next;
    void *data;
    unsigned locks, flags;
};
static size_t up(size_t n, size_t a) { return (n+a-1)&~(a-1); }
static size_t down(size_t n, size_t a) { return n&~(a-1); }
static int linux_prot(unsigned p) {
    switch(p) {
    case 1: return PROT_NONE;
    case 2: return PROT_READ;
    case 4: return PROT_READ|PROT_WRITE;
    default: return -1;
    }
}
static int protect(CPU *c, unsigned prot) {
    if (prot & 0xf0) {
        M->stats.guest_exec_denied++;
        atomic_fetch_add(&W->wx_denied,1);
        w_trace(M,"EXEC_DENIED prot=%#x rip=%#lx",prot,SITE);
    }
    return linux_prot(prot);
}
static Region **region(WinProcess *p, uint64_t va) {
    Region **slot=&p->pages;
    while (*slot && va-(*slot)->base>=(*slot)->bytes) slot=&(*slot)->next;
    return slot;
}
static bool owns(Region *r, uint64_t addr, size_t n) {
    return r && r_in_span(addr,n,r->base,r->base+r->bytes);
}
static Region *track(WinProcess *p, uint64_t base, size_t bytes, unsigned prot, unsigned kind) {
    Region *r=calloc(1,sizeof *r+bytes/p->main->page);
    if (r) {
        r->base=base; r->bytes=bytes; r->initial=prot; r->type=kind;
        r->next=p->pages; p->pages=r;
    }
    return r;
}
static void forget(Region **slot) {
    Region *r=*slot;
    *slot=r->next;
    free(r);
}
static void *reserve(uint64_t base, size_t n) {
    int flags=MAP_PRIVATE|MAP_ANONYMOUS;
    if (base) flags|=MAP_FIXED_NOREPLACE;
    size_t bytes=base?n:n+GRAN;
    void *ptr=mmap((void *)base,bytes,PROT_NONE,flags,-1,0);
    if (ptr==MAP_FAILED) return NULL;
    if (base && (uint64_t)ptr!=base) { munmap(ptr,n); return NULL; }
    if (!base) {
        size_t delta=up((size_t)ptr,GRAN)-(size_t)ptr;
        if (delta) munmap(ptr,delta);
        ptr=(uint8_t *)ptr+delta;
        if (delta<GRAN) munmap((uint8_t *)ptr+n,GRAN-delta);
    }
    return ptr;
}

W_API(kernel32, VirtualAlloc) {
    uint64_t hint=A(0), bytes=A(1), page=M->page;
    unsigned flags=D(2), prot=D(3);
    int lp=protect(c,prot);
    if (lp<0 || !(flags&(RESERVE|COMMIT)) || (flags&~(RESERVE|COMMIT|0x100000)) ||
        !bytes || bytes>UINT64_MAX-hint-page-GRAN || hint>0x7fffffffffff || bytes>(1ull<<40))
        FAIL(87,0);
    bool fresh=(flags&RESERVE)||!hint;
    uint64_t lo=down(hint,fresh?GRAN:page), n=up(hint+bytes,page)-lo;
    if (hint && !lo) FAIL(487,0);
    LOCK(W);
    Region *r=NULL;
    if (fresh) {
        ++M->stats.guest_map_calls;
        void *ptr=reserve(lo,n);
        if (ptr) {
            lo=(uint64_t)ptr;
            r=track(W,lo,n,prot,0x20000);
            if (!r) munmap(ptr,n);
        }
    } else r=*region(W,lo);
    if (!owns(r,lo,n) || r->type!=0x20000) { UNLOCK(W); FAIL(hint?487:8,0); }
    if (flags&COMMIT) {
        M->stats.guest_protect_calls++;
        if (mprotect((void *)lo,n,lp)) {
            if (fresh) { munmap((void *)lo,n); forget(&W->pages); }
            UNLOCK(W); FAIL(8,0);
        }
        memset(r->prot+(lo-r->base)/page,prot,n/page);
    }
    UNLOCK(W);
    RET(lo);
}

W_API(kernel32, VirtualFree) {
    uint64_t addr=A(0), n=A(1), page=M->page;
    unsigned mode=D(2);
    if (addr>0x7fffffffffff || n>UINT64_MAX-addr-page) FAIL(87,0);
    LOCK(W);
    Region **slot=region(W,addr), *r=*slot;
    int err=87;
    if (!r || r->type!=0x20000) err=487;
    else if (mode==RELEASE && !n && addr==r->base && !munmap((void *)addr,r->bytes)) {
        forget(slot); err=0;
    } else if (mode==DECOMMIT && (n || addr==r->base)) {
        uint64_t lo=down(addr,page), size=n?up(addr+n,page)-lo:r->bytes;
        if (owns(r,lo,size) && !madvise((void *)lo,size,MADV_DONTNEED) &&
            !mprotect((void *)lo,size,PROT_NONE)) {
            memset(r->prot+(lo-r->base)/page,0,size/page);
            err=0;
        }
    }
    UNLOCK(W);
    if (err) FAIL(err,0);
    RET(1);
}

W_API(kernel32, VirtualProtect) {
    uint64_t addr=A(0), bytes=A(1), page=M->page, out=A(3);
    unsigned prot=D(2);
    int lp=protect(c,prot);
    if (!bytes || lp<0 || addr>0x7fffffffffff || bytes>UINT64_MAX-addr-page || !w_ptr(c,out,4,true))
        FAIL(87,0);
    uint64_t lo=down(addr,page), n=up(addr+bytes,page)-lo;
    LOCK(W);
    Region *r=*region(W,lo);
    if (!owns(r,lo,n) || (r->type==0x40000 && prot==4 && r->initial!=4)) {
        UNLOCK(W); FAIL(487,0);
    }
    uint8_t *p=r->prot+(lo-r->base)/page;
    if (memchr(p,0,n/page) || (r_in_span(out,4,lo,lo+n) && prot!=4)) {
        UNLOCK(W); FAIL(487,0);
    }
    M->stats.guest_protect_calls++;
    if (mprotect((void *)lo,n,lp)) { UNLOCK(W); FAIL(5,0); }
    wr32(out,*p);
    memset(p,prot,n/page);
    UNLOCK(W);
    RET(1);
}

typedef struct {
    uint64_t base, allocation;
    uint32_t initial, partition;
    uint64_t bytes;
    uint32_t state, prot, type, pad;
} MemoryInfo;

W_API(kernel32, VirtualQuery) {
    uint64_t lo=down(A(0),M->page);
    if (lo>=0x7fffffff0000 || A(2)<sizeof(MemoryInfo) || !w_ptr(c,A(1),sizeof(MemoryInfo),true))
        FAIL(87,0);
    MemoryInfo info={.base=lo};
    LOCK(W);
    Region *r=*region(W,lo);
    if (r) {
        size_t i=(lo-r->base)/M->page, end=i+1;
        while (end<r->bytes/M->page && r->prot[end]==r->prot[i]) end++;
        info.allocation=r->base; info.initial=r->initial;
        info.state=r->prot[i]?COMMIT:RESERVE; info.prot=r->prot[i];
        info.bytes=(end-i)*M->page; info.type=r->type;
    } else {
        RModule *mod=r_owner(M,lo);
        if (mod) {
            info.allocation=mod->spec->base; info.initial=2; info.type=0x1000000;
            info.prot=2; info.state=COMMIT;
            uint64_t high=up(info.allocation+mod->spec->size,M->page);
            for (unsigned j=0;j<mod->sections;j++) {
                uint64_t s=info.allocation+mod->section_table+40*j;
                if (!(rd32(s+36)&0x80000000u)) continue;
                uint64_t start=info.allocation+rd32(s+12);
                uint64_t end=up(start+rd32(s+8),M->page);
                start=down(start,M->page);
                if (lo<start) { high=start; break; }
                if (lo<end) { info.prot=4; high=end; break; }
            }
            info.bytes=high-lo;
        } else {
            // Include the actual stack and live heap pages, and bound free
            // regions by real host VMAs. Queries never confer protect rights.
            FILE *fp=fopen("/proc/self/maps","re");
            unsigned long start,end;
            char line[1024], mode[5];
            uint64_t limit=0x7fffffff0000;
            if (!fp) { UNLOCK(W); FAIL(31,0); }
            while (fgets(line,sizeof line,fp)) {
                if (sscanf(line,"%lx-%lx %4s",&start,&end,mode)!=3 || end<=lo) continue;
                if (start>lo) { if (start<limit) limit=start; break; }
                info.allocation=start;
                info.prot=mode[1]=='w'?4:mode[0]=='r'?2:1;
                info.initial=info.prot;
                info.state=info.prot==1?RESERVE:COMMIT;
                info.type=0x20000; limit=end;
                break;
            }
            fclose(fp);
            info.bytes=limit-lo;
            if (!info.state) info.state=0x10000;
        }
    }
    UNLOCK(W);
    memcpy(PTR(1),&info,sizeof info);
    RET(sizeof info);
}

static Heap *find_heap(WinProcess *p, uint64_t id) {
    for (Heap *h=p->heaps;h;h=h->next) if (h->id==id) return h;
    return NULL;
}
static unsigned bucket(void *p) { return ((uintptr_t)p>>4)&2047; }
static Block **block(WinProcess *p, void *ptr) {
    Block **slot=&p->blocks[bucket(ptr)];
    while (*slot && (*slot)->p!=ptr) slot=&(*slot)->next;
    return slot;
}
// Guest strings and page buffers often point *inside* a live allocation.
// A full scan of ~100k blocks while holding the process lock stalls file I/O
// and every worker. Keep a non-overlapping AVL index alongside exact handles.
// Every mutation is under the same lock, including failed reallocations.
static unsigned height(Block *b) { return b?b->height:0; }
static void measure(Block *b) {
    unsigned l=height(b->child[0]), r=height(b->child[1]);
    b->height=1+(l>r?l:r);
}
static Block *rotate(Block *b,unsigned side) {
    Block *top=b->child[side];
    b->child[side]=top->child[!side];
    top->child[!side]=b;
    measure(b); measure(top);
    return top;
}
static Block *balance(Block *b) {
    measure(b);
    for (unsigned s=0;s<2;s++) {
        Block *high=b->child[s];
        if (height(high)<=1+height(b->child[!s])) continue;
        if (height(high->child[s])<height(high->child[!s]))
            b->child[s]=rotate(high,!s);
        return rotate(b,s);
    }
    return b;
}
static Block *insert_range(Block *root,Block *b) {
    if (!root) {
        b->child[0]=b->child[1]=NULL;
        b->height=1;
        return b;
    }
    unsigned s=(uintptr_t)b->p>(uintptr_t)root->p;
    unsigned old=height(root->child[s]);
    root->child[s]=insert_range(root->child[s],b);
    // A rotation can change the child pointer without changing its height.
    // Only the height affects this parent's balance factor.
    return height(root->child[s])==old ? root : balance(root);
}
static Block *erase_range(Block *root,Block *b) {
    if (root==b) {
        if (!b->child[0]) return b->child[1];
        if (!b->child[1]) return b->child[0];
        Block *next=b->child[1];
        while (next->child[0]) next=next->child[0];
        Block *right=erase_range(b->child[1],next);
        next->child[0]=b->child[0]; next->child[1]=right;
        return balance(next);
    }
    unsigned s=(uintptr_t)b->p>(uintptr_t)root->p;
    unsigned old=height(root->child[s]);
    root->child[s]=erase_range(root->child[s],b);
    return height(root->child[s])==old ? root : balance(root);
}
static void drop(WinProcess *p,Block **slot) {
    Block *b=*slot;
    p->ranges=erase_range(p->ranges,b);
    b->owner->used-=b->size;
    *slot=b->next;
    free(b->p); free(b);
}
bool w_memory_init(WinProcess *p) {
    p->heaps=calloc(1,sizeof(Heap));
    if (!p->heaps) return false;
    p->process_heap=p->heaps->id=(uint64_t)p->heaps;
    return true;
}
uint64_t w_heap(WinProcess *p) {
    return p->process_heap;
}

static void *alloc_locked(WinProcess *p, uint64_t heap, uint32_t flags, size_t bytes) {
    if (bytes>SIZE_MAX/2) return NULL;
    Heap *h=find_heap(p,heap);
    void *ptr=NULL;
    if (h && (!h->limit || bytes<=h->limit-h->used)) {
        Block *b=malloc(sizeof *b);
        if (b) {
            ptr=(flags&8)?calloc(1,bytes?bytes:1):malloc(bytes?bytes:1);
            if (ptr) {
                unsigned i=bucket(ptr);
                *b=(Block){.next=p->blocks[i],.owner=h,.p=ptr,.size=bytes}; p->blocks[i]=b;
                p->ranges=insert_range(p->ranges,b);
                h->used+=bytes;
            } else free(b);
        }
    }
    return ptr;
}
void *w_alloc(WinProcess *p, uint64_t heap, uint32_t flags, size_t bytes) {
    LOCK(p);
    void *ptr=alloc_locked(p,heap,flags,bytes);
    UNLOCK(p); return ptr;
}
bool w_free(WinProcess *p, uint64_t heap, void *addr) {
    LOCK(p);
    Block **slot=block(p,addr);
    bool ok=*slot && (*slot)->owner->id==heap;
    if (ok) drop(p,slot);
    UNLOCK(p);
    return ok;
}
static bool live(WinProcess *p, uint64_t ptr, size_t n, bool write) {
    Region *r=*region(p,ptr);
    if (r && n && owns(r,ptr,n)) {
        size_t first=(ptr-r->base)/p->main->page;
        size_t last=(ptr+n-1-r->base)/p->main->page;
        for (size_t i=first;i<=last;i++)
            if (r->prot[i]<(write?4:2)) return false;
        return true;
    }
    if (r_in_span(ptr,n,p->main->teb,p->main->teb+R_DATA_BYTES) ||
        r_in_span(ptr,n,p->main->stack_lo,p->main->stack_hi)) return true;
    for (WinThread *t=p->workers;t;t=t->next)
        if (t->machine && (r_in_span(ptr,n,t->machine->stack_lo,t->machine->stack_hi) ||
            r_in_span(ptr,n,t->machine->teb,t->machine->teb+R_DATA_BYTES))) return true;
    for (Block *b=p->ranges;b;) {
        uintptr_t base=(uintptr_t)b->p;
        if (ptr-base<b->size) return n<=b->size-(ptr-base);
        b=b->child[ptr>base];
    }
    return false;
}
bool w_contains(RMachine *m, uint64_t va, size_t n, bool write) {
    if (!m->win || !va) return false;
    WinProcess *p=m->win->process;
    LOCK(p);
    bool ok=live(p,va,n,write);
    UNLOCK(p);
    return ok;
}
W_API(kernel32, GetProcessHeap) { RET(w_heap(W)); }
W_API(kernel32, HeapCreate) {
    if ((D(0)&~5u) || (A(2) && A(1)>A(2))) FAIL(87,0);
    Heap *h=calloc(1,sizeof *h);
    if (!h) FAIL(8,0);
    h->id=(uintptr_t)h; h->flags=D(0); h->limit=A(2);
    LOCK(W); h->next=W->heaps; W->heaps=h; UNLOCK(W);
    RET(h->id);
}
W_API(kernel32, HeapDestroy) {
    LOCK(W);
    Heap **slot=&W->heaps;
    while (*slot && (*slot)->id!=A(0)) slot=&(*slot)->next;
    Heap *h=*slot;
    if (!h || !h->next) { UNLOCK(W); FAIL(6,0); }
    for (unsigned i=0;i<LEN(W->blocks);i++) {
        Block **b=&W->blocks[i];
        while (*b) {
            if ((*b)->owner==h) drop(W,b);
            else b=&(*b)->next;
        }
    }
    *slot=h->next; free(h); UNLOCK(W);
    RET(1);
}
W_API(kernel32, HeapAlloc) {
    void *p=w_alloc(W,A(0),D(1),A(2));
    if (!p && (D(1)&4)) w_stop(c,"HEAP_GENERATE_EXCEPTIONS");
    RET(p);
}
W_API(kernel32, HeapFree) { RET(w_free(W,A(0),PTR(2))); }
W_API(kernel32, HeapSize) {
    LOCK(W);
    Block *b=*block(W,PTR(2));
    size_t n=(b && b->owner->id==A(0))?b->size:SIZE_MAX;
    UNLOCK(W); RET(n);
}
static void *resize_locked(WinProcess *p, uint64_t heap, void *ptr, size_t n, uint32_t flags) {
    Block **slot=block(p,ptr), *b=*slot;
    void *q=NULL;
    if (b && b->owner->id==heap && n<SIZE_MAX/2 && (!(flags&16)||n<=b->size) &&
        (!b->owner->limit || n<=b->owner->limit-(b->owner->used-b->size))) {
        // HEAP_REALLOC_IN_PLACE_ONLY here permits only shrink or equal.
        // The block's start key stays valid in both indices under the lock.
        if ((flags&16) || n==b->size) {
            b->owner->used-=b->size-n;
            b->size=n;
            return ptr;
        }
        p->ranges=erase_range(p->ranges,b);
        q=realloc(ptr,n?n:1);
        if (q) {
            if ((flags&8) && n>b->size) memset((uint8_t *)q+b->size,0,n-b->size);
            b->owner->used=b->owner->used-b->size+n;
            *slot=b->next; b->p=q; b->size=n;
            b->next=p->blocks[bucket(q)]; p->blocks[bucket(q)]=b;
        }
        p->ranges=insert_range(p->ranges,b);
    }
    return q;
}
W_API(kernel32, HeapReAlloc) {
    LOCK(W);
    void *p=resize_locked(W,A(0),PTR(2),A(3),D(1));
    UNLOCK(W);
    if (!p && (D(1)&4)) w_stop(c,"HEAP_GENERATE_EXCEPTIONS");
    RET(p);
}
W_API(kernel32, HeapSetInformation) {
    // Android chooses its own allocator. LFH/termination modes cannot be set.
    FAIL(50,0);
}
W_API(kernel32, HeapQueryInformation) {
    if (D(1)!=0) FAIL(50,0);
    if (A(4) && w_ptr(c,A(4),8,true)) wr64(A(4),4);
    if (A(3)<4 || !w_ptr(c,A(2),4,true)) FAIL(122,0);
    LOCK(W);
    Heap *h=find_heap(W,A(0));
    if (h) wr32(A(2),h->mode);
    UNLOCK(W);
    if (!h) FAIL(6,0);
    RET(1);
}
// Keep movable handles stable across reallocations. The low nibble follows
// HGLOBAL's x64 convention. The handle itself never grants a data range.
static uint64_t ident(Movable *m) { return (uintptr_t)m+8; }
static Movable **movable(WinProcess *p,uint64_t h) {
    Movable **s=&p->movable;
    while (*s && ident(*s)!=h) s=&(*s)->next;
    return s;
}
W_API(kernel32, LocalAlloc) {
    unsigned flags=D(0);
    uint64_t bytes=A(1);
    if (flags&~0x7f42u) FAIL(87,0);
    if (!(flags&2)) {
        void *data=w_alloc(W,w_heap(W),flags&64?8:0,bytes);
        if (!data) FAIL(8,0);
        RET(data);
    }
    Movable *m=calloc(1,sizeof *m);
    if (!m) FAIL(8,0);
    m->flags=flags&0x0f00;
    if (bytes && !(m->data=w_alloc(W,w_heap(W),flags&64?8:0,bytes))) {
        free(m); FAIL(8,0);
    }
    LOCK(W);
    m->next=W->movable; W->movable=m;
    UNLOCK(W);
    RET(ident(m));
}
W_API(kernel32, GlobalAlloc) { w_kernel32_LocalAlloc(c); }
W_API(kernel32, LocalFree) {
    if (!A(0)) RET(0);
    LOCK(W);
    Movable **slot=movable(W,A(0)), *m=*slot;
    void *ptr=m?m->data:PTR(0);
    if (ptr) {
        Block **b=block(W,ptr);
        if (!*b || (*b)->owner->id!=w_heap(W)) { UNLOCK(W); FAIL(6,A(0)); }
        drop(W,b);
    }
    if (m) { *slot=m->next; free(m); }
    UNLOCK(W); RET(0);
}
W_API(kernel32, GlobalFree) { w_kernel32_LocalFree(c); }
W_API(kernel32, LocalReAlloc) {
    unsigned flags=D(2);
    if (flags&~0x7f42u) FAIL(50,0);
    uint64_t n=A(1);
    LOCK(W);
    Movable *m=*movable(W,A(0));
    if (m && !n) {
        if (!(flags&2) || m->locks) { UNLOCK(W); FAIL(87,0); }
        if (m->data) drop(W,block(W,m->data));
        m->data=NULL;
        UNLOCK(W); RET(A(0));
    }
    unsigned opts=(flags&64?8:0)|(!(flags&2) && (!m || m->locks)?16:0);
    void *ptr=m?m->data:PTR(0);
    void *out=m && !ptr ? alloc_locked(W,w_heap(W),opts,n)
                        : resize_locked(W,w_heap(W),ptr,n,opts);
    if (m && out) m->data=out;
    UNLOCK(W);
    if (!out) FAIL(8,0);
    RET(m?A(0):(uintptr_t)out);
}
W_API(kernel32, GlobalReAlloc) { w_kernel32_LocalReAlloc(c); }
enum { G_SIZE, G_LOCK, G_UNLOCK, L_UNLOCK, G_HANDLE, G_FLAGS };
static void global_info(CPU *c,unsigned op) {
    LOCK(W);
    Movable *m=*movable(W,A(0));
    if (!m && op==G_HANDLE && A(0)) {
        for (m=W->movable;m && m->data!=PTR(0);m=m->next) {}
    }
    Block *b=*block(W,m?m->data:PTR(0));
    uint64_t v=0;
    int err=-1;
    if (!m && (!b || b->owner->id!=w_heap(W))) { err=6; v=op==G_FLAGS?0x8000:0; }
    else switch (op) {
    case G_LOCK:
        if (!m) v=A(0);
        else if (!m->data) err=157;
        else { if (m->locks<255) m->locks++; v=(uintptr_t)m->data; }
        break;
    case G_UNLOCK: case L_UNLOCK:
        if (!m && op==G_UNLOCK) v=1;
        else if (!m || !m->locks) err=158;
        else if (--m->locks) v=1;
        else err=0;
        break;
    case G_SIZE: v=b?b->size:0; break;
    case G_HANDLE: v=m?ident(m):A(0); break;
    case G_FLAGS: v=m?m->flags|m->locks|(m->data?0:0x4000):0; break;
    }
    UNLOCK(W);
    if (err>=0) w_error(c,err);
    RET(v);
}
W_API(kernel32, GlobalSize) { global_info(c,G_SIZE); }
W_API(kernel32, GlobalLock) { global_info(c,G_LOCK); }
W_API(kernel32, GlobalUnlock) { global_info(c,G_UNLOCK); }
W_API(kernel32, GlobalFlags) { global_info(c,G_FLAGS); }
W_API(kernel32, GlobalHandle) { global_info(c,G_HANDLE); }
W_API(kernel32, LocalSize) { global_info(c,G_SIZE); }
W_API(kernel32, LocalLock) { global_info(c,G_LOCK); }
W_API(kernel32, LocalUnlock) { global_info(c,L_UNLOCK); }
W_API(kernel32, LocalFlags) { global_info(c,G_FLAGS); }
W_API(kernel32, LocalHandle) { global_info(c,G_HANDLE); }

void w_file_mapping(CPU *c, bool wide) {
    if (A(5)) w_stop(c,wide?"named mapping W":"named mapping A");
    uint64_t size=((uint64_t)D(3)<<32)|D(4);
    unsigned prot=D(2);
    if (prot!=2 && prot!=4 && prot!=8) FAIL(87,0);
    Obj *o=w_obj(MAPPING);
    if (!o) FAIL(8,0);
    o->writable=prot==4;
    if (A(0)==INVALID) {
        if (!size || size>INT64_MAX) { free(o); FAIL(87,0); }
        o->fd=ASharedMemory_create("tew1-section",size);
        if (o->fd<0 || ASharedMemory_setProt(o->fd,PROT_READ|(prot==2?0:PROT_WRITE))) {
            if (o->fd>=0) close(o->fd);
            free(o); FAIL(8,0);
        }
    } else {
        Obj *f=w_get(W,A(0),FILE_OBJ);
        if (!f) { free(o); FAIL(6,0); }
        if (f->pc_pages) { w_put(W,f); free(o); FAIL(50,0); }
        struct stat st;
        bool ok=f->readable && (!o->writable || f->writable) && !fstat(f->fd,&st);
        if (ok && !size) size=st.st_size;
        if (ok && size>(uint64_t)st.st_size)
            ok=o->writable && !ftruncate(f->fd,size);
        if (ok) o->fd=dup(f->fd);
        w_put(W,f);
        if (o->fd<0 || !size) {
            if (o->fd>=0) close(o->fd);
            free(o); FAIL(!size?1006:5,0);
        }
    }
    o->size=size;
    LOCK(W); uint64_t id=w_new_locked(W,o); UNLOCK(W);
    if (!id) { if (o->fd>=0) close(o->fd); free(o); FAIL(8,0); }
    RET(id);
}
W_API(kernel32, CreateFileMappingA) { w_file_mapping(c,false); }
W_API(kernel32, CreateFileMappingW) { w_file_mapping(c,true); }
W_API(kernel32, MapViewOfFile) {
    uint64_t offset=((uint64_t)D(2)<<32)|D(3);
    unsigned access=D(1);
    if ((offset&(GRAN-1)) || !access || (access&0x20)) FAIL(87,0);
    Obj *o=w_get(W,A(0),MAPPING);
    if (!o) FAIL(6,0);
    bool cow=(access&7)==1, write=(access&2)||cow;
    size_t n=A(4)?A(4):o->size-offset;
    if (offset>=o->size || !n || n>o->size-offset || (write && !cow && !o->writable)) {
        w_put(W,o); FAIL(5,0);
    }
    int flags=cow?MAP_PRIVATE:MAP_SHARED;
    unsigned prot=write?4:2;
    void *data=mmap(NULL,n,linux_prot(prot),flags,o->fd,offset);
    w_put(W,o);
    if (data==MAP_FAILED) FAIL(8,0);
    LOCK(W);
    Region *r=track(W,(uint64_t)data,up(n,M->page),prot,0x40000);
    if (r) memset(r->prot,prot,r->bytes/M->page);
    UNLOCK(W);
    if (!r) { munmap(data,n); FAIL(8,0); }
    RET(data);
}
W_API(kernel32, UnmapViewOfFile) {
    LOCK(W);
    Region **slot=region(W,A(0)), *r=*slot;
    if (!r || r->type!=0x40000 || r->base!=A(0) || munmap(PTR(0),r->bytes)) {
        UNLOCK(W); FAIL(487,0);
    }
    forget(slot); UNLOCK(W); RET(1);
}

void w_memory_close(WinProcess *p) {
    while (p->movable) {
        Movable *m=p->movable; p->movable=m->next; free(m);
    }
    while (p->pages) {
        munmap((void *)p->pages->base,p->pages->bytes);
        forget(&p->pages);
    }
    for (unsigned i=0;i<LEN(p->blocks);++i) while (p->blocks[i]) drop(p,&p->blocks[i]);
    while (p->heaps) { Heap *h=p->heaps; p->heaps=h->next; free(h); }
}
