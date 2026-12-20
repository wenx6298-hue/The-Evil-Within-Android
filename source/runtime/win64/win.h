#pragma once
#include "r_modules.h"
#include <android/native_window.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <strings.h>

enum { W_EXIT=3, W_THREAD_EXIT=4, MAX_HANDLES=4096, MAX_LIBS=96, MAX_SLOTS=1088,
       W_INVALID_HANDLE=6, W_INVALID_PARAMETER=87, W_OUT_OF_MEMORY=8, W_NOACCESS=998 };
#define INVALID UINT64_MAX
#define W_API(dll, name) void w_##dll##_##name(CPU *c)
#define M ((RMachine *)c->thread)
#define T (M->win)
#define W (T->process)
#define SITE (M->loader->current_site)
#define A(i) w_arg(c, i)
#define D(i) ((uint32_t)A(i))
#define S(i) ((int32_t)A(i))
#define PTR(i) ((void *)(uintptr_t)A(i))
#define RET(x) do { c->rax=(uint64_t)(x); return; } while (0)
#define FAIL(err, v) do { w_error(c, err); RET(v); } while (0)
#define LOCK(p) pthread_mutex_lock(&(p)->lock)
#define UNLOCK(p) pthread_mutex_unlock(&(p)->lock)
#define LEN(arr) (sizeof(arr)/sizeof((arr)[0]))

typedef uint16_t WCHAR16;
typedef struct Region Region;
typedef struct Heap Heap;
typedef struct Block Block;
typedef struct Movable Movable;
typedef struct Section Section;
typedef struct Settings Settings;
typedef struct WinWindow WinWindow;
typedef struct GdiState GdiState;
typedef struct Fiber Fiber;
typedef struct Sync Sync;
typedef struct WinThread WinThread;
typedef struct WinProcess WinProcess;
typedef struct Obj Obj;
typedef struct Subscription Subscription;
typedef struct Audio Audio;
enum Kind { ANY, EVENT, SEMAPHORE, MUTEX, THREAD, FILE_OBJ, MAPPING, SEARCH, REGKEY, TIMER };
struct Obj {
    enum Kind kind;
    unsigned refs;
    int fd;
    bool manual, abandoned, writable, readable, append, pc_pages, overlapped, unbuffered;
    uint64_t file_times[3];
    uint32_t owner, count, max, status, suspend, tid;
    pthread_cond_t ready;
    unsigned single, multiple;
    uint64_t size, param, start, due, period;
    void *opaque;
    char name[256];
};
typedef struct { Obj *obj; uint32_t gen; } Handle;
typedef struct { const char *name; unsigned refs; bool pinned; } Library;
typedef struct { uint64_t hwnd; uint32_t id, pad; uint64_t wp, lp; uint32_t time; int x,y; uint32_t priv; } Msg;
struct WinThread {
    WinProcess *process;
    WinThread *next;
    RMachine *machine;
    Obj *self;
    pthread_cond_t *sleeping;
    unsigned local_hits[R_MAX_HOST], unreported;
    uint64_t yields, targeted_waits, targeted_wakes, critical_waits;
    // Per-thread only. Fold after join. Calls through the import thunk
    // share a SITE, so retain the actual PE return address as well.
    struct { uint64_t site, ret, calls, sleeps; } yield_sites[48];
    uint64_t yield_overflow, yield_last, yield_sleeps;
    unsigned yield_run;
    pthread_t host;
    uint32_t tid, exit_code, com_init, apartment;
    uint64_t fls[128], expansion[1024];
    Fiber *fibers, *fiber;
    uint64_t last_site;
    uint64_t last_created_state, state_consumer;
    struct { uint64_t target; gfn fn; } dispatch_cache[4096];
    uint64_t host_ns, com_ns, lock_ns, dxvk_ns, present_ns, cpu_at_present, wait_ns;
    unsigned host_depth, frame_calls, frame_com, timed_present;
    // Read-only idFile_Memory view for the paired background archive operations.
    uint64_t archive_owner, archive_view[0x90/8];
    unsigned archive_reads, positioned_reads, bounce_reads;
    char debug_name[128];
    bool finished;
};
struct WinProcess {
    pthread_mutex_t lock;
    pthread_cond_t changed;
    RMachine *main;
    int trace_fd, game, saves;
    ANativeWindow *window;
    bool has_display;
    int pixel_format;
    atomic_bool surface_attached;
    atomic_uint audio_pause_epoch, audio_closed_epoch;
    bool (*set_pointer)(unsigned);
    int width, height;
    bool verbose_api, measure_frames, profile;
    atomic_bool plain_yield;
    float hz;
    atomic_bool stopping;
    atomic_uint winsock_refs;
    atomic_uint events, calls, late, unimpl, misses, child_faults, threads, completed, wx_denied;
    atomic_long peak_rss;
    atomic_uint counts[R_MAX_HOST];
    const struct GfxMethod *com_table;
    unsigned com_base, com_count;
    bool immediate_count[R_MAX_HOST];
    atomic_uint shaders, draws, dispatches, guest_presents, calls_at_present;
    atomic_uint transient_state_releases;
    unsigned frame_limit;
    atomic_bool snapshot, finish_capture;
    atomic_uchar keys[256];
    uint64_t input_hwnd;
    uint32_t input_tid;
    int cursor_x, cursor_y;
    uint64_t capture_hwnd;
    bool pad_connected;
    uint32_t pad_state[4];
    struct Input *input;
    char absent[32][256];
    unsigned absent_next;
    char first[512];
    char caption[384];
    WinThread *workers;
    Region *pages;
    Heap *heaps;
    uint64_t process_heap;
    Movable *movable;
    Block *blocks[2048];
    Block *ranges;
    Sync *sync[256];
    Handle handles[MAX_HANDLES];
    Library libs[MAX_LIBS];
    unsigned library_count;
    atomic_ulong tls[MAX_SLOTS], fls[128];
    uint64_t fls_fn[128];
    uint64_t peb, command, wcommand, cookie, std[3];
    unsigned error_mode;
    void *graphics;
    Audio *audio;
    atomic_bool audio_paused, audio_started;
    uint64_t last_present;
    struct {
        uint32_t io_size, tracks, track[16];
        uint64_t sound_system, sound_param;
        struct BinkMovie *movies;
    } video;
    Settings *registry;
    Subscription *subscriptions;
    WinWindow *ui;
    GdiState *gdi;
    Msg queue[512];
    unsigned queued, message_time;
    uint64_t filter;
    uint32_t codepage;
    uint32_t symbol_options;
    bool symbols;
    char symbol_path[2048];
    unsigned timer_requests[1001];
};
static inline uint64_t w_arg(CPU *c, unsigned i) {
    switch (i) {
    case 0: return c->rcx;
    case 1: return c->rdx;
    case 2: return c->r8;
    case 3: return c->r9;
    default:
        if (i >= 64 || !r_in_span(c->rsp, (i+2)*8, c->stack_lo, c->stack_hi))
            r_fault(c, SITE, "Win64 argument outside stack");
        return rd64(c->rsp+8*(i+1));
    }
}
static inline void w_error(CPU *c, uint32_t err) { wr32(c->gsbase+0x68, err); }
static inline bool w_ptr(CPU *c, uint64_t p, size_t n, bool write) {
    return !n || r_guest_range(M, p, n, write);
}
void w_trace(RMachine *, const char *, ...) __attribute__((format(printf,2,3)));
void w_enter(CPU *c);
void w_flush_calls(WinThread *t);
void w_com_call(CPU *c, unsigned index);
void w_profile_end(CPU *c,uint64_t ns);
void w_indirect(RMachine *m, uint64_t site, uint64_t target);
_Noreturn void w_unimplemented(CPU *c);
_Noreturn void w_stop(CPU *c, const char *reason);
void w_init_teb(RMachine *m);
bool r_thread_arena(RMachine *m);
bool w_contains(RMachine *m, uint64_t va, size_t n, bool write);
bool w_memory_init(WinProcess *p);
void w_memory_close(WinProcess *p);
void *w_alloc(WinProcess *p, uint64_t heap, uint32_t flags, size_t bytes);
bool w_free(WinProcess *p, uint64_t heap, void *addr);
uint64_t w_heap(WinProcess *p);
uint64_t w_clock(void);
size_t w_to16(const char *s, WCHAR16 *out, size_t size);
size_t w_to8(const WCHAR16 *s, char *out, size_t size);
bool w_string(CPU *c, uint64_t ptr, bool wide, char *out, size_t size);
bool w_ansi(CPU *c, uint64_t ptr, const char **out, size_t *length);
bool w_wide(CPU *c, uint64_t ptr, const WCHAR16 **out, size_t *length);
void w_guid(char out[40], uint64_t addr);
uint64_t w_new_locked(WinProcess *p, Obj *obj);
Obj *w_get_locked(WinProcess *p, uint64_t token, enum Kind kind);
Obj *w_get(WinProcess *p, uint64_t token, enum Kind kind);
void w_put_locked(Obj *obj);
void w_put(WinProcess *p, Obj *obj);
Obj *w_obj(enum Kind kind);
void w_signal(WinProcess *p);
void w_sync_close(WinProcess *p);
bool w_workers_finish(WinProcess *p);
void w_thread_close(WinThread *t);
void w_files_close(Obj *o);
void w_open_pages(CPU *c);
off_t w_pages_seek(Obj *o,int64_t delta,unsigned origin);
ssize_t w_pages_read(CPU *c,Obj *o,void *buf,uint32_t n);
void w_ui_close(WinProcess *p);
void w_gdi_close(WinProcess *p);
uint64_t w_screen_dc(CPU *c,uint64_t hwnd);
bool w_release_dc(CPU *c,uint64_t hwnd,uint64_t dc);
bool w_valid_dc(CPU *c,uint64_t dc);
uint64_t w_dc_window(CPU *c,uint64_t dc);
bool w_main_window(CPU *c,uint64_t hwnd);
bool w_system_brush(uint64_t handle,uint32_t *color);
void w_registry_close(WinProcess *p);
void w_subscriptions_close(WinProcess *p);
void w_registration(WinProcess *p, RHostBinding *host, unsigned *count);
void w_modules(WinProcess *p);
void w_graphics_init(WinProcess *p, RHostBinding *host, unsigned *count);
void w_graphics_close(WinProcess *p);
void w_graphics_test(CPU *c);
void w_audio_init(WinProcess *p, RHostBinding *host, unsigned *count);
void w_input_init(WinProcess *p, RHostBinding *host, unsigned *count);
void w_input_event(WinProcess *p,int key,int data);
int w_input_context(WinProcess *p);
void w_input_set_config(WinProcess *p,int target_fps,int aspect_mode);
void w_menu_tap(WinProcess *p,float u,float v,bool cancel);
void w_input_close(WinProcess *p);
void w_audio_close(WinProcess *p);
void w_video_close(WinProcess *p);
void w_video_mix(WinProcess *p, float mix[][2], unsigned frames, unsigned out_rate);
bool w_video_intro_skippable(WinProcess *p);
bool w_video_skip_intro(WinProcess *p);
uint32_t w_audio_create(CPU *c, const char *clsid, const char *iid);
int w_audio_loop(RMachine *m);
bool w_audio_worker(CPU *c);
void w_file_mapping(CPU *c, bool wide);
void w_fls_exit(CPU *c);
bool w_process_init(WinProcess *p, RMachine *m, WinThread *t);
bool w_process_close(WinProcess *p);
void w_attach_faults(RMachine *m);
void w_detach_faults(void);
