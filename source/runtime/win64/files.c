// Component-by-component lookup. A guest path never becomes a host absolute
// path. Never follow a symlink, leave a root, or create in the input tree.
#include "win.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>

typedef struct {
    int root;
    bool private;
    char path[PATH_MAX], canonical[PATH_MAX+16];
} Path;
typedef struct { DIR *dir; char pattern[256]; bool wide; } Search;

// One WinProcess per runtime. The bridge configures these before the guest
// starts, and clears them after worker join. Never acquire the COM registry
// from here or block on the process lock while inside a draw.
static bool audit_io, audit_sites;
static _Atomic(WinProcess *) audit_process;
static pthread_mutex_t audit_lock=PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint64_t reads, writes, read_bytes, write_bytes, ns, max_ns, pending;
} io_stats;
void w_file_probes(bool cut, bool center) {
    audit_io=cut;
    audit_sites=center;
    audit_process=NULL;
    memset(&io_stats,0,sizeof io_stats);
}
uint64_t w_draw_site(void *bridge) {
    // GfxCall carries no guest PC. Resolve only the calling guest thread,
    // whose loader is thread-private. Cache it for this process lifetime.
    static _Thread_local WinThread *thread;
    static _Thread_local uint64_t cookie;
    WinProcess *p=atomic_load(&audit_process);
    if (!p || p->graphics!=bridge) return 0;
    if (!thread || cookie!=p->cookie) {
        if (pthread_mutex_trylock(&p->lock)) return 0;
        uint32_t tid=gettid();
        thread=p->main->win;
        if (thread->tid!=tid) {
            thread=p->workers;
            while (thread && (thread->finished || thread->tid!=tid)) thread=thread->next;
        }
        cookie=p->cookie;
        UNLOCK(p);
    }
    return thread?thread->machine->loader->current_site:0;
}
void w_cut_io_snapshot(uint64_t *reads,uint64_t *writes,uint64_t *rb,uint64_t *wb,
                       uint64_t *us,uint64_t *peak,uint64_t *pending) {
    pthread_mutex_lock(&audit_lock);
    *reads=io_stats.reads; *writes=io_stats.writes;
    *rb=io_stats.read_bytes; *wb=io_stats.write_bytes;
    *us=io_stats.ns/1000; *peak=io_stats.max_ns/1000; *pending=io_stats.pending;
    memset(&io_stats,0,sizeof io_stats);
    io_stats.pending=*pending;
    pthread_mutex_unlock(&audit_lock);
}
static void audit_completed(bool writing,ssize_t bytes,uint64_t begin) {
    uint64_t elapsed=w_clock()-begin;
    pthread_mutex_lock(&audit_lock);
    --io_stats.pending;
    if (writing) {
        ++io_stats.writes;
        if (bytes>0) io_stats.write_bytes+=bytes;
    } else {
        ++io_stats.reads;
        if (bytes>0) io_stats.read_bytes+=bytes;
    }
    io_stats.ns+=elapsed;
    if (elapsed>io_stats.max_ns) io_stats.max_ns=elapsed;
    pthread_mutex_unlock(&audit_lock);
}
static unsigned win_error(int rc) {
    switch (rc) {
    case ENOENT: return 2;
    case ENOTDIR: return 3;
    case EEXIST: return 80;
    case ENOSPC: return 112;
    case EINVAL: return 87;
    case EBADF: return 6;
    case EIO: return 30;
    case EROFS: case EACCES: case EPERM: case EISDIR: case ELOOP: return 5;
    case ENAMETOOLONG: return 206;
    default: return 31;
    }
}
static bool resolve(CPU *c, uint64_t name, bool wide, Path *path) {
    char raw[PATH_MAX];
    if (!w_string(c,name,wide,raw,sizeof raw) || !*raw) return false;
    char *s=raw;
    for (char *q=s;*q;q++) if (*q=='\\') *q='/';
    if (!strncmp(s,"//?/",4)) s+=4;
    if (!strncasecmp(s,"C:/",3)) s+=2;
    if (strchr(s,':') || !strncmp(s,"//",2)) return false;
    path->private=false;
    if (s[0]=='/') {
        if (!strncasecmp(s,"/game",5) && (!s[5]||s[5]=='/')) s+=5;
        else if (!strncasecmp(s,"/user",5) && (!s[5]||s[5]=='/')) { s+=5; path->private=true; }
        else return false;
    }
    path->root=path->private?W->saves:W->game;
    path->path[0]=0;
    char *save=NULL;
    for (char *k=strtok_r(s,"/",&save);k;k=strtok_r(NULL,"/",&save)) {
        if (!strcmp(k,".")) continue;
        if (!strcmp(k,"..")) {
            // The map loader names base/../virtualtextures. Normalize
            // lexically within the same guest mount, never at openat().
            // GetDiskFreeSpaceA gets the directory without a trailing slash.
            // Require a complete component for both that and the file open.
            const size_t n=sizeof("virtualtextures")-1;
            if (path->private || strcasecmp(path->path,"base") || !save ||
                strncasecmp(save,"virtualtextures",n) || (save[n] && save[n]!='/')) return false;
            path->path[0]=0;
            continue;
        }
        if (strlen(k)>255 || k[strlen(k)-1]==' ') return false;
        if (path->path[0]) strcat(path->path,"/");
        strcat(path->path,k);
    }
    snprintf(path->canonical,sizeof path->canonical,"C:\\%s\\%s",path->private?"user":"game",path->path);
    for (char *q=path->canonical;*q;q++) if (*q=='/') *q='\\';
    return path->root>=0;
}
static bool component(int fd, const char *key, char out[256]) {
    if (!*key || !strcmp(key,".") || !strcmp(key,"..") || strchr(key,'/') || strlen(key)>255) {
        errno=EINVAL; return false;
    }
    struct stat st;
    strcpy(out,key);
    if (!fstatat(fd,key,&st,AT_SYMLINK_NOFOLLOW)) {
        if (S_ISLNK(st.st_mode)) { errno=ELOOP; return false; }
        return true;
    }
    if (errno!=ENOENT) return false;
    int scan=openat(fd,".",O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (scan<0) return false;
    DIR *dir=fdopendir(scan);
    if (!dir) { close(scan); return false; }
    unsigned hits=0;
    struct dirent *e;
    while ((e=readdir(dir))) {
        if (!strcasecmp(e->d_name,key)) {
            hits++; strcpy(out,e->d_name);
        }
    }
    closedir(dir);
    if (hits>1) { errno=EEXIST; return false; }
    return true;
}
static char *strip(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *end=s+strlen(s);
    while (end>s && isspace((unsigned char)end[-1])) *--end=0;
    return s;
}
W_API(kernel32, GetProfileIntA) {
    char section[256],key[256],name[256];
    unsigned value=D(2);
    if (!w_string(c,A(0),false,section,sizeof section) || !w_string(c,A(1),false,key,sizeof key))
        FAIL(87,value);
    int fd=component(W->saves,"win.ini",name)?
           openat(W->saves,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK):-1;
    bool found=false;
    if (fd>=0) {
        struct stat st;
        FILE *f=!fstat(fd,&st)&&S_ISREG(st.st_mode)?fdopen(fd,"r"):NULL;
        if (f) {
            char line[2048];
            bool selected=false;
            while (fgets(line,sizeof line,f)) {
                char *s=strip(line),*end;
                if (*s=='[' && (end=strchr(s,']'))) {
                    *end=0; selected=!strcasecmp(section,strip(s+1));
                } else if (selected && *s!=';' && (end=strchr(s,'='))) {
                    *end=0;
                    if (!strcasecmp(strip(s),key)) {
                        char *v=strip(end+1);
                        value=strtoul(v,NULL,!strncasecmp(v,"0x",2)?16:10);
                        found=true; break;
                    }
                }
            }
            fclose(f);
        } else close(fd);
    }
    w_trace(M,"PROFILE win.ini section=%s key=%s default=%u present=%d value=%u",
            section,key,D(2),found,value);
    RET(value);
}
static int parent_cached(Path *p, char leaf[256], bool create_dirs, WinProcess *cache) {
    // The game input tree is read-only for a session. Only remember an
    // actual missing component after case-insensitive resolution. New
    // launches rebuild the cache. Never cache the writable user tree.
    if (cache) {
        bool absent=false;
        LOCK(cache);
        for (unsigned i=0;i<LEN(cache->absent);i++) {
            char *key=cache->absent[i];
            if (!*key) break;
            size_t n=strlen(key);
            if (!strncmp(p->path,key,n) && (!p->path[n] || p->path[n]=='/')) { absent=true; break; }
        }
        UNLOCK(cache);
        if (absent) { errno=ENOENT; return -1; }
    }
    char buf[PATH_MAX];
    strcpy(buf,p->path);
    int fd=openat(p->root,".",O_CLOEXEC|O_RDONLY|O_DIRECTORY);
    if (fd<0) return -1;
    if (!buf[0]) { strcpy(leaf,"."); return fd; }
    char *s=buf;
    for (;;) {
        char *end=strchr(s,'/');
        if (end) *end=0;
        if (!component(fd,s,leaf)) { close(fd); return -1; }
        if (!end) return fd;
        if (create_dirs && p->private && mkdirat(fd,leaf,0700) && errno!=EEXIST) {
            close(fd); return -1;
        }
        int sub=openat(fd,leaf,O_RDONLY|O_CLOEXEC|O_DIRECTORY|O_NOFOLLOW);
        int err=errno;
        close(fd);
        if (sub<0) {
            if (cache && err==ENOENT && (size_t)(end-buf)<sizeof cache->absent[0]) {
                LOCK(cache);
                char *key=cache->absent[cache->absent_next++%LEN(cache->absent)];
                memcpy(key,p->path,end-buf); key[end-buf]=0;
                UNLOCK(cache);
            }
            errno=err;
            return -1;
        }
        fd=sub; s=end+1;
    }
}
static int parent(Path *p, char leaf[256], bool create_dirs) {
    return parent_cached(p,leaf,create_dirs,NULL);
}
static int stat_path(Path *p, struct stat *st) {
    char leaf[256];
    int dir=parent(p,leaf,false);
    if (dir<0) return -1;
    int rc=fstatat(dir,leaf,st,AT_SYMLINK_NOFOLLOW);
    close(dir);
    if (!rc && S_ISLNK(st->st_mode)) { errno=ELOOP; return -1; }
    return rc;
}
static unsigned disk_volume(CPU *c, char *dir, struct statvfs *v) {
    int root=W->game;
    if (A(0)) {
        if (!w_string(c,A(0),false,dir,PATH_MAX)) return 87;
        if (strcasecmp(dir,"C:\\") && strcasecmp(dir,"C:/")) {
            Path p;
            struct stat st;
            if (!resolve(c,A(0),false,&p) || stat_path(&p,&st) || !S_ISDIR(st.st_mode)) return 3;
            root=p.root;
        }
    }
    if (fstatvfs(root,v)) return win_error(errno);
    return v->f_frsize?0:50;
}
W_API(kernel32, GetDiskFreeSpaceExA) {
    for (unsigned i=1;i<=3;i++) if (A(i) && !w_ptr(c,A(i),8,true)) FAIL(87,0);
    char dir[PATH_MAX]="<NULL>";
    struct statvfs v;
    unsigned err=disk_volume(c,dir,&v);
    if (err) {
        w_trace(M,"DISK_EX path=\"%.1024s\" ok=0 error=%u",dir,err);
        FAIL(err,0);
    }
    uint64_t unit=v.f_frsize, available=v.f_bavail*unit, total=v.f_blocks*unit, free_bytes=v.f_bfree*unit;
    if (A(1)) wr64(A(1),available);
    if (A(2)) wr64(A(2),total);
    if (A(3)) wr64(A(3),free_bytes);
    w_trace(M,"DISK_EX path=\"%.1024s\" ok=1 available=%lu total=%lu free=%lu",dir,available,total,free_bytes);
    RET(1);
}
static void disk_query(CPU *c, char *dir) {
    for (unsigned i=1;i<=4;i++) if (A(i) && !w_ptr(c,A(i),4,true)) FAIL(87,0);
    struct statvfs v;
    unsigned err=disk_volume(c,dir,&v);
    if (err) FAIL(err,0);
    // A guest logical sector is 512 bytes. Use the Android mount's actual
    // allocation unit and the amount available to the calling UID.
    if (!v.f_frsize || v.f_frsize%512) FAIL(50,0);
    if (A(1)) wr32(A(1),v.f_frsize/512);
    if (A(2)) wr32(A(2),512);
    if (A(3)) wr32(A(3),v.f_bavail>UINT32_MAX?UINT32_MAX:v.f_bavail);
    if (A(4)) wr32(A(4),v.f_blocks>UINT32_MAX?UINT32_MAX:v.f_blocks);
    w_trace(M,"DISK sector=512 cluster=%lu available=%lu blocks=%lu",v.f_frsize,v.f_bavail,v.f_blocks);
    RET(1);
}
W_API(kernel32, GetDiskFreeSpaceA) {
    char dir[PATH_MAX]="<NULL>";
    disk_query(c,dir);
    // At this call site the guest copies the output to this+0x68 even on
    // failure. Record the actual output slots, including unchanged values.
    bool spc=A(1) && w_ptr(c,A(1),4,false), bps=A(2) && w_ptr(c,A(2),4,false);
    w_trace(M,"DISK_QUERY site=%#lx ret=%#lx path=\"%.1024s\" ok=%lu error=%u "
            "lpSectorsPerCluster=%#lx spc=%u lpBytesPerSector=%#lx bps=%u readable=%d%d object=%#lx",
            SITE,rd64(c->rsp),dir,c->rax,c->rax?0:rd32(c->gsbase+0x68),
            A(1),spc?rd32(A(1)):0,A(2),bps?rd32(A(2)):0,spc,bps,
            SITE==0x140ce60c7?c->rsi:0);
}
static void create_file(CPU *c, bool wide) {
    if (audit_sites) atomic_store(&audit_process,W);
    Path path;
    uint32_t access=D(1), how=D(4), flags=D(5);
    bool write=(access&(0x50000000u|2|4))!=0, read=(access&(0x90000000u|1))!=0;
    if (!resolve(c,A(0),wide,&path)) {
        char denied[1024];
        if (w_string(c,A(0),wide,denied,sizeof denied))
            w_trace(M,"FILE rejected path=%s access=%#x mode=%u rip=%#lx",denied,access,how,SITE);
        FAIL(5,INVALID);
    }
    w_trace(M,"FILE op=open path=%.1000s access=%#x mode=%u rip=%#lx",path.canonical,access,how,SITE);
    if (!path.private && (write || how!=3)) FAIL(5,INVALID);
    if (how<1 || how>5 || ((how==2 || how==5) && !write)) FAIL(87,INVALID);
    // OVERLAPPED requests complete before return. Positional reads and
    // writes never move the shared cursor. Reject unbuffered writes.
    if ((flags&0x04000000) || (write && (flags&0x20000000))) FAIL(50,INVALID);
    if (flags&0x60000000) w_trace(M,"FILE_FLAGS path=%.1000s flags=%#x share=%#x",path.canonical,flags,D(2));
    if (getuid()==2000 && !path.private && how==3 && access==0x80000000 &&
        !strcasecmp(path.path,"virtualtextures/common_vmtr.pages") && getenv("TEW1_G3_PAGES")) {
        w_open_pages(c);
        return;
    }
    char leaf[256];
    int dir=parent_cached(&path,leaf,false,path.private?NULL:W);
    if (dir<0) FAIL(win_error(errno),INVALID);
    struct stat st;
    bool exists=!fstatat(dir,leaf,&st,AT_SYMLINK_NOFOLLOW);
    // Optional on-device discovery. Hold only an actual read of the first
    // map while the operator supplies the missing file by verified rename.
    // No synthetic handle or data. Ordinary launches fail immediately.
    if (!exists && !path.private && errno==ENOENT && access==0x80000000 && how==3 &&
        (!strcasecmp(path.path,"virtualtextures/an_emergency_call_vmtr.pages") ||
         !strcasecmp(path.path,"virtualtextures/an_emergency_call_vmtr.vmtr") ||
         !strcasecmp(path.path,"base/an_emergency_call.tangoresource") ||
         !strcasecmp(path.path,"base/an_emergency_call.streamed") ||
         !strcasecmp(path.path,"base/an_emergency_call_en.streamed")) &&
        getenv("TEW1_WAIT_CHAPTER") && !strcmp(getenv("TEW1_WAIT_CHAPTER"),"1")) {
        w_trace(M,"WAIT_INPUT path=%s sec=180",path.canonical);
        for (unsigned i=0;i<900 && !W->stopping;i++) {
            nanosleep(&(struct timespec){0,200000000},NULL);
            exists=!fstatat(dir,leaf,&st,AT_SYMLINK_NOFOLLOW);
            if (exists || errno!=ENOENT) break;
        }
        w_trace(M,"WAIT_DONE path=%s exists=%d",path.canonical,exists);
    }
    if (exists && !S_ISREG(st.st_mode)) { close(dir); FAIL(5,INVALID); }
    static const int modes[]={0,O_CREAT|O_EXCL,O_CREAT|O_TRUNC,0,O_CREAT,O_TRUNC};
    int oflags=O_CLOEXEC|O_NOFOLLOW|modes[how]|(write?(read?O_RDWR:O_WRONLY):O_RDONLY);
    if (flags&0x80000000) oflags|=O_SYNC;
    // Independent opens have different cursor locks. Let the kernel choose
    // EOF atomically for append-only handles even across those opens.
    bool append=(access&4) && !(access&0x50000002u);
    if (append) oflags|=O_APPEND;
    Obj *o=w_obj(FILE_OBJ);
    if (!o) { close(dir); FAIL(8,INVALID); }
    LOCK(W);
    for (unsigned i=0;exists && i<MAX_HANDLES;i++) {
        Obj *old=W->handles[i].obj;
        struct stat other;
        if (old && old->kind==FILE_OBJ && !fstat(old->fd,&other) &&
            st.st_dev==other.st_dev && st.st_ino==other.st_ino &&
            ((write && !(old->param&2)) || (read && !(old->param&1)) ||
             (old->writable && !(D(2)&2)) || (old->readable && !(D(2)&1)))) {
            UNLOCK(W); close(dir); free(o); FAIL(32,INVALID);
        }
    }
    o->fd=openat(dir,leaf,oflags,0600);
    unsigned err=win_error(errno);
    close(dir);
    if (o->fd<0) {
        if (!path.private && err==2 && strlen(path.path)<sizeof W->absent[0])
            strcpy(W->absent[W->absent_next++%LEN(W->absent)],path.path);
        UNLOCK(W); free(o); FAIL(err,INVALID);
    }
    o->readable=read; o->writable=write; o->param=D(2);
    o->overlapped=(flags&0x40000000)!=0;
    o->unbuffered=(flags&0x20000000)!=0;
    o->append=append;
    uint64_t handle=w_new_locked(W,o);
    UNLOCK(W);
    if (!handle) { close(o->fd); free(o); FAIL(8,INVALID); }
    w_error(c,exists && (how==2 || how==4)?183:0);
    w_trace(M,"OPENED handle=%#lx path=%.1000s flags=%#x",handle,path.canonical,flags);
    RET(handle);
}
W_API(kernel32, CreateFileA) { create_file(c,false); }
W_API(kernel32, CreateFileW) { create_file(c,true); }
// sync.c removes the generation token in CloseHandle, but its w_put_locked
// closes the fd only on the last reference. Pin the *object* for each I/O.
// DuplicateHandle aliases must use one cursor lock. A new generation can
// reuse the numeric handle while the old object still has outstanding I/O.
typedef struct FileIo FileIo;
typedef struct {
    pthread_mutex_t seq_lock;
    pthread_cond_t close_cv;
    unsigned active_io;
    uint32_t gen;
    bool initialized, closing;
    FileIo *pending;
} FileIoSlot;
static FileIoSlot file_io_slots[MAX_HANDLES];
struct FileIo {
    Obj *file;
    FileIoSlot *slot;
    int fd;
    uint32_t gen;
    bool pages, append, overlapped;
    uint64_t request;
    FileIo *next;
};
static bool pending_request(FileIoSlot *s,uint64_t request) {
    for (FileIo *io=s->pending;io;io=io->next)
        if (io->request==request) return true;
    return false;
}

// Caller holds the process lock. FILE_OBJ uses opaque only while pinned.
// Prefer the handle's own slot, spilling to a free slot on early reuse.
static bool file_pin_locked(Obj *f,uint64_t handle,FileIo *io) {
    FileIoSlot *s=f->opaque;
    if (!s) {
        unsigned index=((handle&65535)>>2)-1;
        for (unsigned i=0;i<MAX_HANDLES;i++) {
            s=&file_io_slots[(index+i)%MAX_HANDLES];
            if (!s->active_io && !s->closing) break;
            if (i+1==MAX_HANDLES) return false;
        }
        if (!s->initialized) {
            if (pthread_mutex_init(&s->seq_lock,NULL)) return false;
            if (pthread_cond_init(&s->close_cv,NULL)) {
                pthread_mutex_destroy(&s->seq_lock);
                return false;
            }
            s->initialized=true;
        }
        ++s->gen;
        f->opaque=s;
    }
    if (s->closing) return false;
    ++s->active_io;
    ++f->refs;
    *io=(FileIo){f,s,f->fd,s->gen,f->pc_pages,f->append,f->overlapped,0,NULL};
    return true;
}
static bool file_pin(WinProcess *p,uint64_t handle,bool writable,FileIo *io) {
    LOCK(p);
    Obj *f=w_get_locked(p,handle,FILE_OBJ);
    bool ok=f && (!writable || f->writable) && file_pin_locked(f,handle,io);
    UNLOCK(p);
    return ok;
}
// Called with the process lock held, never seq_lock. Consume the pin and
// unlock. When only I/O references remain, no token can admit a new call.
// Detach the descriptor on the last pin so even deferred close runs unlocked.
static void file_finish_locked(WinProcess *p,FileIo *io) {
    Obj *f=io->file;
    FileIoSlot *s=io->slot;
    if (s->gen!=io->gen || !s->active_io || f->opaque!=s) abort();
    if (f->refs==s->active_io) s->closing=true;
    int fd=-1;
    if (!--s->active_io) {
        f->opaque=NULL;
        if (s->closing) {
            fd=f->fd;
            f->fd=-1;
            s->closing=false;
            pthread_cond_broadcast(&s->close_cv);
        }
    }
    w_put_locked(f);
    UNLOCK(p);
    if (fd>=0) close(fd);
}
static void transfer(CPU *c, bool writing) {
    uint64_t handle=A(0), bytes=D(2), count=A(3), overlap=A(4);
    void *buffer=PTR(1);
    if (!w_ptr(c,A(1),bytes,!writing) || (!count && !overlap) ||
        (count && !w_ptr(c,count,4,true)) || (overlap && !w_ptr(c,overlap,32,true))) FAIL(87,0);
    if (count) wr32(count,0);
    off_t offset=overlap?(off_t)rd64(overlap+16):0;
    uint64_t ev=overlap?rd64(overlap+24)&~1ull:0;
    FileIo io;
    LOCK(W);
    Obj *f=w_get_locked(W,handle,FILE_OBJ);
    if (!f) { UNLOCK(W); FAIL(6,0); }
    if (!(writing?f->writable:f->readable)) { UNLOCK(W); FAIL(5,0); }
    Obj *event=ev?w_get_locked(W,ev,EVENT):NULL;
    if (ev && !event) { UNLOCK(W); FAIL(6,0); }
    if ((f->overlapped && !overlap) || (f->unbuffered && ((bytes|offset)&511))) {
        UNLOCK(W);
        w_trace(M,"FILE invalid positioned transfer offset=%ld requested=%lu overlap=%d",offset,bytes,!!overlap);
        FAIL(87,0);
    }
    if (!file_pin_locked(f,handle,&io)) { UNLOCK(W); FAIL(8,0); }
    if (event) { ++event->refs; event->count=0; }
    if (overlap) {
        io.request=overlap;
        io.next=io.slot->pending;
        io.slot->pending=&io;
        wr64(overlap+8,0); wr64(overlap,0x103);
    }
    f->count=0;
    UNLOCK(W);

    uint64_t begin=0;
    if (audit_io) {
        pthread_mutex_lock(&audit_lock);
        ++io_stats.pending;
        pthread_mutex_unlock(&audit_lock);
        begin=w_clock();
    }
    ssize_t result=-1;
    bool append=writing && (io.append || (overlap && offset==-1));
    bool positional=io.overlapped || overlap;
    bool sequential=!positional || append || io.pages;
    if (sequential) pthread_mutex_lock(&io.slot->seq_lock);
    if (io.pages) {
        // The diagnostic transport has one socket and a mutable cursor.
        uint64_t old=f->start;
        if (!overlap || w_pages_seek(f,offset,0)>=0) result=w_pages_read(c,f,buffer,bytes);
        else errno=EINVAL;
        if (overlap) f->start=old;
    } else if (!sequential) {
        do {
            result=writing?pwrite(io.fd,buffer,bytes,offset):pread(io.fd,buffer,bytes,offset);
        } while (result<0 && errno==EINTR);
    } else if (!append || io.append || lseek(io.fd,0,SEEK_END)>=0) {
        do {
            result=writing?write(io.fd,buffer,bytes):read(io.fd,buffer,bytes);
        } while (result<0 && errno==EINTR);
    }
    unsigned err=win_error(errno);
    if (sequential) pthread_mutex_unlock(&io.slot->seq_lock);
    if (audit_io) audit_completed(writing,result,begin);

    LOCK(W);
    if (count && result>=0) wr32(count,result);
    if (overlap) {
        FileIo **link=&io.slot->pending;
        while (*link!=&io) link=&(*link)->next;
        *link=io.next;
        wr64(overlap+8,result<0?0:result);
        wr64(overlap,result<0?0xc0000001:(!writing && bytes && !result)?0xc0000011:0);
        if (event) event->count=1;
    }
    f->count=1;
    if (overlap || f->multiple) w_signal(W);
    if (event) w_put_locked(event);
    file_finish_locked(W,&io);
    if (result<0 || (uint64_t)result!=bytes || bytes>=1048576)
        w_trace(M,"TRANSFER op=%s handle=%#lx requested=%lu actual=%zd error=%u",
                writing?"write":"read",handle,bytes,result,result<0?err:0);
    if (result<0) FAIL(err,0);
    if (overlap && !writing && bytes && !result) FAIL(38,0);
    RET(1);
}
W_API(kernel32, ReadFile) { transfer(c,false); }
W_API(kernel32, WriteFile) { transfer(c,true); }
W_API(kernel32, GetOverlappedResult) {
    if (!w_ptr(c,A(1),32,false) || !w_ptr(c,A(2),4,true)) FAIL(87,0);
    // Another thread can now poll while the syscall is in progress. Do
    // not report an old byte count or stop the guest on STATUS_PENDING.
    LOCK(W);
    Obj *f=w_get_locked(W,A(0),FILE_OBJ);
    if (!f) { UNLOCK(W); FAIL(6,0); }
    ++f->refs;
    while (rd32(A(1))==0x103 && D(3) && f->opaque && pending_request(f->opaque,A(1)) && !W->stopping)
        pthread_cond_wait(&W->changed,&W->lock);
    uint32_t status=rd32(A(1));
    if (status!=0x103) wr32(A(2),rd32(A(1)+8));
    w_put_locked(f);
    UNLOCK(W);
    if (status==0x103) FAIL(996,0);
    if (status) FAIL(status==0xc0000011?38:31,0);
    RET(1);
}
static void seek(CPU *c, bool extended) {
    uint64_t out=A(2);
    if (D(3)>2 || (out && !w_ptr(c,out,extended?8:4,true))) FAIL(87,extended?0:UINT32_MAX);
    int64_t delta=(int64_t)A(1);
    if (!extended) delta=out?(int64_t)(((uint64_t)rd32(out)<<32)|D(1)):S(1);
    FileIo io;
    if (!file_pin(W,A(0),false,&io)) FAIL(6,extended?0:UINT32_MAX);
    pthread_mutex_lock(&io.slot->seq_lock);
    off_t pos=io.pages?w_pages_seek(io.file,delta,D(3)):lseek(io.fd,delta,D(3));
    pthread_mutex_unlock(&io.slot->seq_lock);
    LOCK(W);
    file_finish_locked(W,&io);
    if (pos<0) FAIL(131,extended?0:UINT32_MAX);
    if (extended && out) wr64(out,pos);
    if (!extended && out) wr32(out,pos>>32);
    w_error(c,0); RET(extended?1:(uint32_t)pos);
}
W_API(kernel32, SetFilePointer) { seek(c,false); }
W_API(kernel32, SetFilePointerEx) { seek(c,true); }
static void size(CPU *c, bool extended) {
    if ((extended || A(1)) && !w_ptr(c,A(1),extended?8:4,true)) FAIL(87,extended?0:UINT32_MAX);
    Obj *o=w_get(W,A(0),FILE_OBJ); struct stat st;
    int err=!o || (!o->pc_pages && fstat(o->fd,&st));
    if (o && o->pc_pages) st.st_size=o->size;
    w_put(W,o);
    if (err) FAIL(6,extended?0:UINT32_MAX);
    if (extended) wr64(A(1),st.st_size);
    else if (A(1)) wr32(A(1),st.st_size>>32);
    w_error(c,0); RET(extended?1:(uint32_t)st.st_size);
}
W_API(kernel32, GetFileSizeEx) { size(c,true); }
W_API(kernel32, GetFileSize) { size(c,false); }
static void sync_file(CPU *c,bool flush) {
    FileIo io;
    if (!file_pin(W,A(0),true,&io)) FAIL(5,0);
    pthread_mutex_lock(&io.slot->seq_lock);
    bool ok;
    if (flush) ok=!fsync(io.fd);
    else {
        off_t pos=lseek(io.fd,0,SEEK_CUR);
        ok=pos>=0 && !ftruncate(io.fd,pos);
    }
    pthread_mutex_unlock(&io.slot->seq_lock);
    LOCK(W);
    file_finish_locked(W,&io);
    if (!ok) FAIL(5,0);
    RET(1);
}
W_API(kernel32, SetEndOfFile) { sync_file(c,false); }
W_API(kernel32, FlushFileBuffers) { sync_file(c,true); }
W_API(kernel32, GetFileType) {
    Obj *f=w_get(W,A(0),FILE_OBJ);
    if (!f) FAIL(6,0);
    w_put(W,f); RET(1);
}
W_API(kernel32, GetStdHandle) {
    if (S(0)>-10 || S(0)<-12) FAIL(87,INVALID);
    RET(W->std[-10-S(0)]);
}
W_API(kernel32, SetStdHandle) {
    if (S(0)>-10 || S(0)<-12) FAIL(87,0);
    W->std[-10-S(0)]=A(1); RET(1);
}

static uint64_t file_time(struct timespec ts) {
    return (ts.tv_sec+11644473600ull)*10000000+ts.tv_nsec/100;
}
static void fill_info(uint64_t out, struct stat *s) {
    wr32(out,S_ISDIR(s->st_mode)?16:128);
    wr64(out+4,file_time(s->st_ctim));
    wr64(out+12,file_time(s->st_atim));
    wr64(out+20,file_time(s->st_mtim));
    wr32(out+28,s->st_size>>32);
    wr32(out+32,s->st_size);
}
static void attributes(CPU *c, bool wide, bool extended) {
    Path p; struct stat st;
    if (!resolve(c,A(0),wide,&p)) FAIL(5,extended?0:UINT32_MAX);
    int rc=stat_path(&p,&st),err=win_error(errno);
    w_trace(M,"FILE op=attributes path=%.1000s found=%d rip=%#lx",p.canonical,!rc,SITE);
    if (rc) FAIL(err,extended?0:UINT32_MAX);
    if (!extended) RET(S_ISDIR(st.st_mode)?16:128);
    if (D(1) || !w_ptr(c,A(2),36,true)) FAIL(87,0);
    fill_info(A(2),&st); RET(1);
}
W_API(kernel32, GetFileAttributesA) { attributes(c,false,false); }
W_API(kernel32, GetFileAttributesW) { attributes(c,true,false); }
W_API(kernel32, GetFileAttributesExA) { attributes(c,false,true); }
W_API(kernel32, GetFileAttributesExW) { attributes(c,true,true); }
static void modify(CPU *c, bool wide, int op) {
    Path p; char leaf[256];
    if (!resolve(c,A(0),wide,&p) || !p.private || !p.path[0]) FAIL(5,0);
    int dir=parent(&p,leaf,false);
    if (dir<0) FAIL(win_error(errno),0);
    int rc=op==1?mkdirat(dir,leaf,0700):unlinkat(dir,leaf,op==2?AT_REMOVEDIR:0);
    int err=errno;
    close(dir);
    if (rc) FAIL(err==EEXIST?183:win_error(err),0);
    RET(1);
}
W_API(kernel32, CreateDirectoryW) { modify(c,true,1); }
W_API(kernel32, CreateDirectoryA) { modify(c,false,1); }
W_API(kernel32, RemoveDirectoryW) { modify(c,true,2); }
W_API(kernel32, DeleteFileW) { modify(c,true,0); }
W_API(kernel32, DeleteFileA) { modify(c,false,0); }
W_API(kernel32, MoveFileExA) {
    Path src,dst; char a[256],b[256];
    if (!resolve(c,A(0),false,&src) || !resolve(c,A(1),false,&dst) || !src.private ||
        !dst.private || !src.path[0] || !dst.path[0] || D(2)&~9u) FAIL(5,0);
    int from=parent(&src,a,false), to=parent(&dst,b,false);
    struct stat st;
    bool exists=to>=0 && !fstatat(to,b,&st,AT_SYMLINK_NOFOLLOW);
    bool ok=from>=0 && to>=0 && (!exists || (D(2)&1)) && !renameat(from,a,to,b);
    if (ok && (D(2)&8)) ok=!fsync(to);
    if (from>=0) close(from);
    if (to>=0) close(to);
    if (!ok) FAIL(exists?183:5,0);
    RET(1);
}
static void path_out(CPU *c, const char *s, unsigned size, uint64_t out, uint64_t part, bool wide) {
    size_t n=wide?w_to16(s,NULL,0):strlen(s);
    if (n>=size) RET(n+1);
    if (!w_ptr(c,out,(n+1)*(wide?2:1),true) || (part && !w_ptr(c,part,8,true))) FAIL(87,0);
    if (wide) w_to16(s,(WCHAR16 *)out,n+1);
    else memcpy((void *)out,s,n+1);
    if (part) {
        uint64_t file=0;
        for (unsigned i=0;i<n;i++) if ((wide?rd16(out+2*i):rd8(out+i))=='\\')
            file=i+1<n?out+(i+1)*(wide?2:1):0;
        wr64(part,file);
    }
    RET(n);
}
static void full(CPU *c, bool wide) {
    // Lexical Win32 normalization. This grants no filesystem access. All
    // opens re-validate the result with resolve() and directory-relative FDs.
    char raw[PATH_MAX],buf[PATH_MAX+16]="C:\\game",*state=NULL;
    if (!w_string(c,A(0),wide,raw,sizeof raw) || !*raw) FAIL(3,0);
    w_trace(M,"PATH full input=%.900s",raw);
    for (char *q=raw;*q;q++) if (*q=='/') *q='\\';
    char *s=raw;
    if (!strncasecmp(s,"C:",2)) s+=2;
    if (strchr(s,':') || !strncmp(s,"\\\\",2)) FAIL(123,0);
    if (*s=='\\') buf[3]=0;
    bool trail=raw[strlen(raw)-1]=='\\';
    for (char *k=strtok_r(s,"\\",&state);k;k=strtok_r(NULL,"\\",&state)) {
        if (!strcmp(k,".")) continue;
        if (!strcmp(k,"..")) {
            char *end=strrchr(buf,'\\');
            if (end) *(end+(end==buf+2))=0;
        } else {
            if (buf[strlen(buf)-1]!='\\') strcat(buf,"\\");
            strcat(buf,k);
        }
    }
    if (trail && buf[strlen(buf)-1]!='\\') strcat(buf,"\\");
    path_out(c,buf,D(1),A(2),A(3),wide);
}
W_API(kernel32, GetFullPathNameA) { full(c,false); }
W_API(kernel32, GetFullPathNameW) { full(c,true); }
W_API(kernel32, GetCurrentDirectoryA) { path_out(c,"C:\\game",D(0),A(1),0,false); }
W_API(kernel32, GetCurrentDirectoryW) { path_out(c,"C:\\game",D(0),A(1),0,true); }
W_API(kernel32, GetTempPathA) { path_out(c,"C:\\user\\temp\\",D(0),A(1),0,false); }
W_API(kernel32, GetWindowsDirectoryA) { path_out(c,"C:\\Windows",D(1),A(0),0,false); }
W_API(kernel32, GetDriveTypeA) {
    char name[256];
    RET(!A(0)||(w_string(c,A(0),false,name,sizeof name) && !strncasecmp(name,"C:",2))?3:1);
}
W_API(kernel32, GetDriveTypeW) {
    char name[256];
    RET(!A(0)||(w_string(c,A(0),true,name,sizeof name) && !strncasecmp(name,"C:",2))?3:1);
}
static bool next_match(Search *search, uint64_t out) {
    struct dirent *e;
    while ((e=readdir(search->dir))) {
        if (fnmatch(search->pattern,e->d_name,FNM_CASEFOLD)) continue;
        struct stat st;
        if (fstatat(dirfd(search->dir),e->d_name,&st,AT_SYMLINK_NOFOLLOW) || S_ISLNK(st.st_mode)) continue;
        memset((void *)out,0,search->wide?592:320);
        fill_info(out,&st);
        if (search->wide) w_to16(e->d_name,(WCHAR16 *)(out+44),260);
        else strcpy((char *)(out+44),e->d_name);
        return true;
    }
    return false;
}
static void first(CPU *c, bool wide, bool ex) {
    Path path; char name[256];
    uint64_t out=ex?A(2):A(1);
    if (!resolve(c,A(0),wide,&path) || !w_ptr(c,out,wide?592:320,true)) FAIL(87,INVALID);
    if (ex && (D(1)>1 || D(3)!=0 || D(5)&~2u)) FAIL(50,INVALID);
    w_trace(M,"FILE op=find path=%.1000s rip=%#lx",path.canonical,SITE);
    int fd=parent(&path,name,false);
    if (fd<0) FAIL(3,INVALID);
    Obj *o=w_obj(SEARCH);
    Search *q=calloc(1,sizeof *q);
    if (!q || !o || !(q->dir=fdopendir(fd))) { close(fd); free(q); free(o); FAIL(8,INVALID); }
    q->wide=wide; strcpy(q->pattern,!strcmp(name,"*.*")?"*":name);
    o->opaque=q;
    uint64_t h=0;
    if (next_match(q,out)) { LOCK(W); h=w_new_locked(W,o); UNLOCK(W); }
    if (!h) { w_files_close(o); free(o); FAIL(2,INVALID); }
    RET(h);
}
W_API(kernel32, FindFirstFileW) { first(c,true,false); }
W_API(kernel32, FindFirstFileA) { first(c,false,false); }
W_API(kernel32, FindFirstFileExW) { first(c,true,true); }
W_API(kernel32, FindFirstFileExA) { first(c,false,true); }
static void more(CPU *c, bool wide) {
    if (!w_ptr(c,A(1),wide?592:320,true)) FAIL(87,0);
    LOCK(W); Obj *o=w_get_locked(W,A(0),SEARCH);
    bool ok=o && ((Search *)o->opaque)->wide==wide && next_match(o->opaque,A(1));
    UNLOCK(W);
    if (!ok) FAIL(o?18:6,0);
    RET(1);
}
W_API(kernel32, FindNextFileW) { more(c,true); }
W_API(kernel32, FindNextFileA) { more(c,false); }
W_API(kernel32, FindClose) {
    Obj *o=w_get(W,A(0),SEARCH);
    if (!o) FAIL(6,0);
    w_put(W,o);
    extern void w_kernel32_CloseHandle(CPU *);
    w_kernel32_CloseHandle(c);
}
void w_files_close(Obj *o) {
    Search *q=o->opaque;
    if (q) { closedir(q->dir); free(q); }
}

W_API(kernel32, GetFileTime) {
    for (unsigned i=1;i<=3;i++) if (A(i) && !w_ptr(c,A(i),8,true)) FAIL(87,0);
    Obj *o=w_get(W,A(0),FILE_OBJ);
    if (!o) FAIL(6,0);
    if (o->pc_pages) {
        for (unsigned i=1;i<=3;i++) if (A(i)) wr64(A(i),o->file_times[i-1]);
        w_put(W,o);
        RET(1);
    }
    struct stat st;
    int rc=fstat(o->fd,&st);
    w_put(W,o);
    if (rc) FAIL(6,0);
    // ctime is the same metadata timestamp exposed in the find data.
    if (A(1)) wr64(A(1),file_time(st.st_ctim));
    if (A(2)) wr64(A(2),file_time(st.st_atim));
    if (A(3)) wr64(A(3),file_time(st.st_mtim));
    RET(1);
}
