#include "win.h"
#include "bridge.h"
#include <android/log.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <sys/random.h>
#include <time.h>
#include "win_imports.inc"

static void emit(RMachine *m, bool mirror, const char *body) {
    WinProcess *p = m->win->process;
    unsigned seq = atomic_fetch_add(&p->events, 1)+1;
    char line[2048];
    int n = snprintf(line, sizeof line, "seq=%u tid=%d %s\n", seq, gettid(), body);
    if (n <= 0 || n >= (int)sizeof line) return;
    if (p->trace_fd >= 0 && write(p->trace_fd, line, n) != n && !atomic_exchange(&p->stopping,true))
        gfx_wake_stop(p->graphics);
    if (mirror) __android_log_write(ANDROID_LOG_INFO, R_TAG, line);
}

void w_trace(RMachine *m, const char *fmt, ...) {
    char body[1920];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof body, fmt, ap);
    va_end(ap);
    // Hundreds of identical processing callbacks per second can flood both
    // logd and scoped storage. Keep the first calls and periodic samples.
    if (!strncmp(body,"ENTER context=XAudio2Callback ",30)) {
        static _Thread_local uint64_t audio_calls;
        if (++audio_calls>16 && (audio_calls & 4095)) return;
    }
    emit(m, true, body);
}

// The pinned PE shares a single idFile_Memory cursor between the foreground
// fallback path and background decompression. Another Seek between the BGL
// Seek and Read changes the compressed bytes. Give just this absolute read
// pair its own cursor. Both original lifted methods still execute, including
// bounds checks, copy and return values. Do not intercept regular Win32 files.
static void archive_cursor(RMachine *m, uint64_t site, uint64_t target) {
    CPU *c=&m->cpu;
    uint64_t file=c->rcx;
    uint64_t *view=T->archive_view;
    if (site==0x14007f496 && target==0x140ce77f0) {
        if (T->archive_owner || c->r8!=2 || rd64(file)!=0x1414a3b68 ||
            rd32(file+0x58) || c->rdx>rd64(file+0x68))
            r_fault(c,site,"BGL memory seek contract");
        T->archive_owner=file;
        // Copy immutable fields only. The lifted Seek initializes +0x88.
        view[0]=rd64(file);
        view[0x68/8]=rd64(file+0x68);
        view[0x80/8]=rd64(file+0x80);
        view[0x88/8]=0;
        c->rcx=(uintptr_t)view;
    } else if (site==0x14007f4aa && T->archive_owner) {
        uint64_t offset=view[0x88/8]-view[0x80/8];
        if (target!=0x140ce72a0 || file!=T->archive_owner ||
            rd64(file+0x80)!=view[0x80/8] || offset>view[0x68/8] || c->r8>view[0x68/8]-offset)
            r_fault(c,site,"BGL memory read contract");
        T->archive_owner=0;
        unsigned n=++T->archive_reads;
        if (!(n&(n-1))) w_trace(m,"ARCHIVE_READ n=%u offset=%#lx bytes=%lu",n,offset,c->r8);
        c->rcx=(uintptr_t)view;
    }
}

void w_indirect(RMachine *m, uint64_t site, uint64_t target) {
    if (atomic_load(&m->win->process->stopping))
        r_fault(&m->cpu,site,"process stopping");
    if (site==0x14007f496 || site==0x14007f4aa) archive_cursor(m,site,target);
    if (target==0x140ce74b0) {
        CPU *c=&m->cpu;
        unsigned n=site==0x140ce758b?++T->bounce_reads:++T->positioned_reads;
        if ((n<=12 || !(n&(n-1)) || (site!=0x140ce758b && n<160)) &&
            w_ptr(c,c->rcx,0x78,false) && (n<=12 || !(n&(n-1)) || rd32(c->rcx+0x58)==3))
            w_trace(m,"POSITIONAL source=%#lx target=%#lx n=%u object=%#lx mode=%u "
                    "sector=%u handle=%#lx offset=%#lx buffer=%#lx bytes=%lu rsp=%#lx",
                    site,target,n,c->rcx,rd32(c->rcx+0x58),rd32(c->rcx+0x68),
                    rd64(c->rcx+0x70),c->rdx,c->r8,c->r9,c->rsp);
    }
    if (m->win->process->verbose_api && m->stats.static_calls<=32768) {
        char row[128];
        snprintf(row,sizeof row,"INDIRECT source=%#lx target=%#lx",site,target);
        emit(m,false,row);
    }
}

void w_enter(CPU *c) {
    WinProcess *p = W;
    RHostBinding *b = &M->loader->host[M->active_token];
    if (atomic_load(&p->stopping)) r_fault(c, SITE, "process stopping");
    T->last_site = SITE;
    // No shared increment on every Draw, TLS access or SwitchToThread.
    // Keep exact first-call evidence for factories and entry witnesses.
    // Join folds every token and the partial tail into the final totals.
    uint32_t hit=0,seq;
    if (p->verbose_api) {
        hit=atomic_fetch_add_explicit(&p->counts[M->active_token],1,memory_order_relaxed)+1;
        seq=atomic_fetch_add_explicit(&p->calls,1,memory_order_relaxed)+1;
    } else {
        if (SITE==0x140354a20 || SITE==0x140261dac || p->immediate_count[M->active_token])
            hit=atomic_fetch_add_explicit(&p->counts[M->active_token],1,memory_order_relaxed)+1;
        else
            ++T->local_hits[M->active_token];
        if (++T->unreported<256) {
            if (SITE!=0x140354a20 && SITE!=0x140261dac) return;
            seq=1; // witness only, no budget sample
        } else {
            T->unreported=0;
            seq=atomic_fetch_add_explicit(&p->calls,256,memory_order_relaxed)+256;
        }
    }
    // Count every call. Bound repetitive CRT and polling traces while retaining
    // first calls, intervals and platform, path, COM and stop diagnostics.
    // Keep the two entry witnesses used by the installed-release audit.
    bool witness=(SITE==0x140354a20 || SITE==0x140261dac) && hit<=16;
    if (witness || (p->verbose_api && (hit<=16 || !(hit&(hit-1)) ||
        !strcmp(b->library,"common64.dll") || !strcmp(b->library,"bink2w64.dll")))) {
        char row[640];
        snprintf(row, sizeof row, "API %s!%s rip=%#" PRIx64 " ret=%#" PRIx64 " rcx=%#" PRIx64
                 " rdx=%#" PRIx64 " r8=%#" PRIx64 " r9=%#" PRIx64 " count=%u", b->library,
                 b->symbol, SITE, rd64(c->rsp), c->rcx, c->rdx, c->r8, c->r9, hit);
        emit(M, hit == 1, row);
    }
    // A completed worker or a PASS may have published a partial batch.
    if (p->verbose_api ? !(seq & 65535) : seq!=1 && (seq & 65535)<256) {
        if (p->verbose_api || (seq & 1048575)<256) {
            long rss = r_vmrss_kib(), peak = atomic_load(&p->peak_rss);
            while (rss > peak && !atomic_compare_exchange_weak(&p->peak_rss, &peak, rss)) {}
            if (p->verbose_api) w_trace(M, "VmRSS=%ld KiB calls=%u", rss, seq);
        }
        // Budget work without rendering progress across wraparound. Other
        // threads may already have presented after our fetch_add.
        uint32_t idle=seq-atomic_load(&p->calls_at_present);
        if (idle>=30000000u && idle<0x80000000u)
            r_fault(c, SITE, "diagnostic trace budget without present");
    }
}

_Noreturn void w_stop(CPU *c, const char *reason) {
    RHostBinding *b = &M->loader->host[M->active_token];
    char text[224];
    snprintf(text, sizeof text, "[HLE_UNIMPL] %.40s!%.96s %.60s", b->library, b->symbol, reason);
    atomic_fetch_add(&W->unimpl, 1);
    r_fault(c, SITE, text);
}

_Noreturn void w_unimplemented(CPU *c) {
    RHostBinding *b = &M->loader->host[M->active_token];
    if (!strcasecmp(b->library, "common64.dll")) w_stop(c, "GOG platform service required");
    if (!strcasecmp(b->library, "bink2w64.dll")) w_stop(c, "video middleware required");
    w_stop(c, "unbound contract");
}

void w_libraries(WinProcess *p, RHostBinding *host, unsigned *count) {
    (void)p;
    _Static_assert(LEN(win_imports) < R_MAX_HOST-2, "Win32 import table overflow");
    memcpy(host, win_imports, sizeof win_imports);
    *count = LEN(win_imports);
}
void w_registration(WinProcess *p, RHostBinding *host, unsigned *count) {
    w_libraries(p,host,count);
    w_audio_init(p,host,count);
    w_input_init(p,host,count);
    w_graphics_init(p, host, count);
    // r_modules_open prepends the two Rtl entries for R_HLE.
    for (unsigned i=0;i<*count && i+2<R_MAX_HOST;i++) {
        const char *name=host[i].symbol;
        p->immediate_count[i+2]=!strncmp(name,"Cr",2) || !strcmp(name,"GetBuffer");
    }
}

void w_init_teb(RMachine *m) {
    WinProcess *p = m->win->process;
    uint64_t teb = m->teb;
    wr64(teb+0x40, getpid());
    wr64(teb+0x48, m->win->tid);
    wr64(teb+0x58, teb+R_TLS_VECTOR);
    wr64(teb+0x60, p->peb);
    wr64(teb+0x1780, (uintptr_t)m->win->expansion);
}

bool w_process_init(WinProcess *p, RMachine *m, WinThread *t) {
    p->verbose_api=getenv("TEW1_VERBOSE_API") && !strcmp(getenv("TEW1_VERBOSE_API"),"1");
    p->profile=getenv("TEW1_PROFILE") && !strcmp(getenv("TEW1_PROFILE"),"1");
    p->measure_frames=p->profile || (getenv("TEW1_FRAMES") && !strcmp(getenv("TEW1_FRAMES"),"1"));
    p->main = m;
    m->win = t;
    *t = (WinThread){.process=p, .machine=m, .tid=(uint32_t)gettid(), .host=pthread_self()};
    if (pthread_mutex_init(&p->lock, NULL) || pthread_cond_init(&p->changed, NULL) ||
        !w_memory_init(p) || getrandom(&p->cookie, 8, 0) != 8) return false;
    p->cookie |= 1;
    p->codepage = 1252;
    p->peb = (uintptr_t)w_alloc(p, w_heap(p), 8, 0x2000);
    if (!p->peb) return false;
    p->command = p->peb+0x1000;
    p->wcommand = p->peb+0x1100;
    strcpy((char *)p->command, "\"C:\\game\\EvilWithin.exe\"");
    w_to16((char *)p->command, (WCHAR16 *)p->wcommand, 256);
    wr64(p->peb+0x10, R_EXE_LO);
    wr64(p->peb+0x20, p->peb+0x800);
    wr64(p->peb+0x30, w_heap(p));
    wr32(p->peb+0xb8, sysconf(_SC_NPROCESSORS_ONLN));
    wr32(p->peb+0x118, 10);
    wr16(p->peb+0x120, 19045);
    wr16(p->peb+0x870, (strlen((char *)p->command)-2)*2);
    wr16(p->peb+0x872, (strlen((char *)p->command)-1)*2);
    wr64(p->peb+0x878, p->wcommand+2);
    wr16(p->peb+0x880, strlen((char *)p->command)*2);
    wr16(p->peb+0x882, (strlen((char *)p->command)+1)*2);
    wr64(p->peb+0x888, p->wcommand);
    for (unsigned i=0; i<3; i++) p->std[i] = 0;
    w_modules(p);
    return true;
}

bool w_process_close(WinProcess *p) {
    atomic_store(&p->stopping, true);
    if (!w_workers_finish(p)) return false;
    w_graphics_close(p);
    w_video_close(p);
    w_audio_close(p);
    w_input_close(p);
    w_ui_close(p);
    w_registry_close(p);
    w_subscriptions_close(p);
    w_sync_close(p);
    w_thread_close(p->main->win);
    for (unsigned i=0; i<MAX_HANDLES; ++i)
        if (p->handles[i].obj) w_put_locked(p->handles[i].obj);
    w_memory_close(p);
    r_eh_reset(p->main);
    pthread_cond_destroy(&p->changed);
    pthread_mutex_destroy(&p->lock);
    return r_close(p->main);
}

W_API(kernel32, GetLastError) { RET(rd32(c->gsbase+0x68)); }
W_API(kernel32, SetLastError) { w_error(c, D(0)); }
W_API(kernel32, GetCurrentThreadId) { RET(T->tid); }
W_API(kernel32, GetCurrentProcessId) { RET(getpid()); }
W_API(kernel32, GetCurrentProcess) { RET(INVALID); }
W_API(kernel32, GetCurrentThread) { RET(INVALID-1); }
W_API(kernel32, GetProcessId) {
    if (A(0) != INVALID) FAIL(W_INVALID_HANDLE, 0);
    RET(getpid());
}
W_API(kernel32, GetCommandLineA) { RET(W->command); }
W_API(kernel32, GetCommandLineW) { RET(W->wcommand); }
W_API(kernel32, SetErrorMode) {
    LOCK(W);
    unsigned old=W->error_mode;
    W->error_mode=D(0);
    UNLOCK(W);
    RET(old);
}
W_API(kernel32, SetUnhandledExceptionFilter) {
    LOCK(W);
    uint64_t old=W->filter;
    W->filter=A(0);
    UNLOCK(W);
    RET(old);
}
W_API(kernel32, IsDebuggerPresent) {
    FILE *fp=fopen("/proc/self/status","re");
    char line[160];
    int tracer=0;
    if (fp) {
        while (fgets(line,sizeof line,fp) && sscanf(line,"TracerPid: %d",&tracer)!=1) {}
        fclose(fp);
    }
    RET(!!tracer);
}
W_API(kernel32, EncodePointer) {
    uint64_t x=A(0)^W->cookie;
    RET((x>>17)|(x<<47));
}
W_API(kernel32, DecodePointer) {
    uint64_t x=A(0);
    RET(((x<<17)|(x>>47))^W->cookie);
}
W_API(kernel32, IsProcessorFeaturePresent) {
    switch (D(0)) {
    case 2: case 3: case 6: case 8: case 10: case 12: case 13: case 14:
    case 15: case 17: case 36: case 37: case 38: RET(1);
    default: RET(0); // including AVX, AVX2 and AVX-512
    }
}
W_API(kernel32, GetStartupInfoW) {
    if (!w_ptr(c,A(0),104,true)) r_fault(c,SITE,"STARTUPINFO");
    memset(PTR(0),0,104);
    wr32(A(0),104);
}
W_API(kernel32, GetStartupInfoA) { w_kernel32_GetStartupInfoW(c); }
W_API(kernel32, GetSystemInfo) {
    uint64_t p=A(0);
    if (!w_ptr(c,p,48,true)) r_fault(c,SITE,"SYSTEM_INFO");
    unsigned n=sysconf(_SC_NPROCESSORS_ONLN);
    memset((void *)p,0,48);
    wr16(p,9); wr32(p+4,M->page); wr64(p+8,65536);
    wr64(p+16,0x7ffffffeffff); wr64(p+24,n>=64?UINT64_MAX:(1ull<<n)-1);
    wr32(p+32,n); wr32(p+36,8664); wr32(p+40,65536); wr16(p+44,6);
}
W_API(kernel32, GetNativeSystemInfo) { w_kernel32_GetSystemInfo(c); }
W_API(kernel32, GlobalMemoryStatusEx) {
    uint64_t p=A(0);
    if (!w_ptr(c,p,64,true) || rd32(p)!=64) FAIL(87,0);
    uint64_t total=(uint64_t)sysconf(_SC_PHYS_PAGES)*M->page;
    uint64_t avail=(uint64_t)sysconf(_SC_AVPHYS_PAGES)*M->page;
    if (!total || avail>total) FAIL(31,0);
    wr32(p+4,(total-avail)*100/total);
    wr64(p+8,total); wr64(p+16,avail);
    wr64(p+24,total); wr64(p+32,avail);
    wr64(p+40,0x7ffffffe0000ull);
    wr64(p+48,0x7ffffffe0000ull-(uint64_t)r_vmrss_kib()*1024);
    wr64(p+56,0);
    RET(1);
}
// One Win64 compatibility profile, shared with PEB.OSMajorVersion etc.
static void version(CPU *c,bool wide) {
    if (!w_ptr(c,A(0),4,false)) FAIL(87,0);
    unsigned bytes=rd32(A(0));
    unsigned short_size=wide?276:148;
    if ((bytes!=short_size && bytes!=short_size+8) || !w_ptr(c,A(0),bytes,true)) FAIL(87,0);
    memset((void *)(A(0)+4),0,bytes-4);
    wr32(A(0)+4,10); wr32(A(0)+12,19045); wr32(A(0)+16,2);
    if (bytes==short_size+8) wr8(A(0)+short_size+6,1);
    RET(1);
}
W_API(kernel32, GetVersionExA) { version(c,false); }
W_API(kernel32, GetVersionExW) { version(c,true); }
W_API(kernel32, VerSetConditionMask) {
    unsigned mask=D(1)&255,op=D(2)&7;
    if (!mask || !op) RET(A(0));
    unsigned bit=31-__builtin_clz(mask);
    RET(A(0)|UINT64_C(0x8000000000000000)|((uint64_t)op<<(3*bit)));
}
static bool cmp_version(unsigned a,unsigned b,unsigned condition) {
    switch (condition) {
    case 1: return a==b;
    case 2: return a>b;
    case 3: return a>=b;
    case 4: return a<b;
    case 5: return a<=b;
    default: return false;
    }
}
static void verify_version(CPU *c,bool wide) {
    uint64_t p=A(0),last=p+(wide?276:148),conditions=A(2);
    unsigned mask=D(1);
    if (!mask || mask>255 || !w_ptr(c,p,last-p+8,false) || rd32(p)!=last-p+8) FAIL(87,0);
    unsigned requested[]={rd32(p+8),rd32(p+4),rd32(p+12),rd32(p+16),rd16(last+2),
                          rd16(last),rd16(last+4),rd8(last+6)};
    const unsigned profile[]={0,10,19045,2,0,0,0,1};
    const unsigned order[]={1,0,5,4,2,3,6,7};
    bool decided=false;
    unsigned condition=0;
    for (unsigned j=0;j<8;j++) {
        unsigned i=order[j];
        if (!(mask&(1u<<i)) || (j<4 && decided)) continue;
        unsigned op=(conditions>>(3*i))&7;
        if (i==6) {
            if (op!=6 && op!=7) FAIL(87,0);
            if (requested[i] && !(profile[i]&requested[i])) FAIL(1150,0);
            continue;
        }
        if (!op || op>5) FAIL(87,0);
        if (j<4) {
            if (!condition || condition==1) condition=op;
            op=condition;
            if (profile[i]==requested[i]) continue;
            decided=true;
        }
        if (!cmp_version(profile[i],requested[i],op)) FAIL(1150,0);
    }
    if (condition && !decided && !cmp_version(0,0,condition)) FAIL(1150,0);
    RET(1);
}
W_API(kernel32, VerifyVersionInfoA) { verify_version(c,false); }
W_API(kernel32, VerifyVersionInfoW) { verify_version(c,true); }
W_API(kernel32, RtlCaptureContext) { r_capture_context(c); }
W_API(kernel32, RtlUnwindEx) { r_unwind_ex(c); }
W_API(kernel32, RaiseException) {
    if (D(0)==0xe06d7363) r_raise_exception(c);
    // MS_VC_EXCEPTION is a first-chance debugger notification. Consume
    // only a fully validated THREADNAME_INFO. Store the full debugger
    // name and request the kernel's shorter comm name for this same thread.
    if (D(0)==0x406d1388 && !D(1) && (D(2)==3 || D(2)==6)) {
        uint64_t a=A(3);
        char name[128];
        if (w_ptr(c,a,24,false) && rd32(a)==0x1000 && !rd32(a+20) &&
            w_string(c,rd64(a+8),false,name,sizeof name) && name[0]) {
            unsigned tid=rd32(a+16);
            if (tid==UINT32_MAX) tid=T->tid;
            LOCK(W);
            WinThread *target=tid==W->main->win->tid?W->main->win:W->workers;
            while (target && target->tid!=tid) target=target->next;
            if (target && !target->finished) {
                if (!W->verbose_api && !strcmp(target->debug_name,name)) { UNLOCK(W); return; }
                strcpy(target->debug_name,name);
                char comm[16];
                snprintf(comm,sizeof comm,"%.15s",name);
                int result=pthread_setname_np(target->host,comm);
                UNLOCK(W);
                w_trace(M,"DEBUG_NAME tid=%u name=%s pthread_rc=%d rip=%#lx",tid,name,result,SITE);
                return;
            }
            UNLOCK(W);
        }
    }
    w_trace(M,"EXCEPTION code=%#x flags=%#x count=%u args=%#lx",D(0),D(1),D(2),A(3));
    w_stop(c,"unhandled SEH code");
}
W_API(kernel32, RtlPcToFileHeader) {
    RModule *mod=r_owner(M,A(0));
    if (!mod || !w_ptr(c,A(1),8,true)) RET(0);
    wr64(A(1),mod->spec->base);
    RET(mod->spec->base);
}
static void exit_guest(CPU *c, uint32_t status, bool thread) {
    T->exit_code=status;
    w_trace(M, "EXIT kind=%s status=%#x site=%#lx",thread?"thread":"process",status,SITE);
    if (!thread) {
        atomic_store(&W->stopping,true);
        gfx_wake_stop(W->graphics);
        LOCK(W);
        w_signal(W);
        UNLOCK(W);
    }
    siglongjmp(M->stop,thread?W_THREAD_EXIT:W_EXIT);
}
W_API(kernel32, ExitProcess) { exit_guest(c,D(0),false); }
W_API(kernel32, ExitThread) { exit_guest(c,D(0),true); }
W_API(kernel32, TerminateProcess) {
    if (A(0)!=INVALID) FAIL(5,0);
    exit_guest(c,D(1),false);
}
W_API(kernel32, OutputDebugStringA) {
    char text[1024];
    if (w_string(c,A(0),false,text,sizeof text)) w_trace(M,"DEBUG %.970s", text);
    else r_fault(c,SITE,"debug string");
}
W_API(kernel32, OutputDebugStringW) {
    char text[1024];
    if (w_string(c,A(0),true,text,sizeof text)) w_trace(M,"DEBUG %.970s", text);
    else r_fault(c,SITE,"debug string");
}
uint64_t w_clock(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return (uint64_t)ts.tv_sec*1000000000+ts.tv_nsec;
}
W_API(kernel32, QueryPerformanceFrequency) {
    if (!w_ptr(c,A(0),8,true)) FAIL(87,0);
    wr64(A(0),1000000000); RET(1);
}
W_API(kernel32, QueryPerformanceCounter) {
    if (!w_ptr(c,A(0),8,true)) FAIL(87,0);
    wr64(A(0),w_clock()); RET(1);
}
W_API(kernel32, GetTickCount64) { RET(w_clock()/1000000); }
W_API(kernel32, GetTickCount) { RET((uint32_t)(w_clock()/1000000)); }
W_API(winmm, timeGetTime) { w_kernel32_GetTickCount(c); }
W_API(kernel32, GetSystemTimeAsFileTime) {
    struct timespec ts;
    if (!w_ptr(c,A(0),8,true) || clock_gettime(CLOCK_REALTIME,&ts))
        r_fault(c,SITE,"FILETIME");
    wr64(A(0),((uint64_t)ts.tv_sec+11644473600ull)*10000000+ts.tv_nsec/100);
}
W_API(kernel32, GetSystemTimePreciseAsFileTime) { w_kernel32_GetSystemTimeAsFileTime(c); }
W_API(kernel32, GetLocalTime) {
    struct timespec ts;
    struct tm tm;
    if (!w_ptr(c,A(0),16,true) || clock_gettime(CLOCK_REALTIME,&ts) || !localtime_r(&ts.tv_sec,&tm))
        r_fault(c,SITE,"SYSTEMTIME");
    uint16_t fields[]={tm.tm_year+1900,tm.tm_mon+1,tm.tm_wday,tm.tm_mday,
                       tm.tm_hour,tm.tm_min,tm.tm_sec,ts.tv_nsec/1000000};
    memcpy(PTR(0),fields,sizeof fields);
}

W_API(kernel32, SetPriorityClass) {
    if (A(0)!=INVALID) FAIL(6,0);
    // Android schedules the Activity and its workers. There is no Win32
    // class to change. Never alter another process or claim an elevation.
    w_trace(M,"PRIORITY class=%#x process scheduling controlled by Android",D(1));
    FAIL(5,0);
}
