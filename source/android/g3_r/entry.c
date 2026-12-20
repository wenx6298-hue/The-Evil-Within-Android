#include "win.h"
#include "bridge.h"
#include "fh3_size.inc"
#include <android/log.h>
#include <android/native_window_jni.h>
#include <fcntl.h>
#include <jni.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>

static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static WinProcess *session;
static atomic_bool running;
static JavaVM *vm;
static jclass dispatch;
static jmethodID cursor;

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_plainYield(
        JNIEnv *env,jclass clazz,jboolean plain) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session && session->measure_frames) {
        atomic_store(&session->plain_yield,plain);
        w_trace(session->main,"YIELD_MODE plain=%d present=%u",plain,atomic_load(&session->guest_presents));
    }
    pthread_mutex_unlock(&gate);
}

// Also covers the interval between the first Surface callback and SHA
// verification. Only the UI attaches a Surface. Never reuse the launch jobject.
static pthread_cond_t available=PTHREAD_COND_INITIALIZER;
static ANativeWindow *pending;
static float pending_hz;
static bool paused, retired;

static void update_audio(WinProcess *p) {
    bool mute=paused || !atomic_load(&p->surface_attached);
    if (!atomic_exchange(&p->audio_paused,mute) && mute)
        atomic_fetch_add(&p->audio_pause_epoch,1);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_setPaused(JNIEnv *env,jclass clazz,jboolean pause) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    paused=pause;
    if (session) {
        update_audio(session);
        gfx_set_paused(session->graphics,paused);
    }
    pthread_cond_broadcast(&available);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_attachSurface(
        JNIEnv *env,jclass clazz,jobject surface,jfloat hz) {
    (void)clazz;
    ANativeWindow *w=surface?ANativeWindow_fromSurface(env,surface):NULL;
    if (!w) return;
    pthread_mutex_lock(&gate);
    if (session) {
        WinProcess *p=session;
        gfx_attach_surface(p->graphics,w,hz);
        if (p->window) ANativeWindow_release(p->window);
        p->window=w;
        atomic_store(&p->surface_attached,true);
        update_audio(p);
    } else {
        if (pending) ANativeWindow_release(pending);
        pending=w;
        pending_hz=hz;
        retired=false;
    }
    pthread_cond_broadcast(&available);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_detachSurface(JNIEnv *env,jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (pending) { ANativeWindow_release(pending); pending=NULL; }
    if (session) {
        WinProcess *p=session;
        atomic_store(&p->surface_attached,false);
        update_audio(p);
        unsigned epoch=atomic_load(&p->audio_pause_epoch);
        uint64_t until=w_clock()+100000000ull;
        gfx_detach_surface(p->graphics);
        if (p->window) { ANativeWindow_release(p->window); p->window=NULL; }
        while (atomic_load(&p->audio_started) && atomic_load(&p->audio_closed_epoch)!=epoch && w_clock()<until && !p->stopping)
            nanosleep(&(struct timespec){0,1000000},NULL);
        w_trace(p->main,"AUDIO_PAUSE epoch=%u closed=%u",epoch,atomic_load(&p->audio_closed_epoch));
    }
    pthread_mutex_unlock(&gate);
}

JNIEXPORT jint JNICALL Java_com_tew1_recomp_tew1_Probe_inputContext(JNIEnv *env,jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    jint mode=session && !paused && session->surface_attached ? w_input_context(session) : 0;
    pthread_mutex_unlock(&gate);
    return mode;
}

extern void tew_set_fg_target(int target);
extern void tew_get_present_counts(uint32_t *real_out, uint32_t *total_out);

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_setConfig(
        JNIEnv *env,jclass clazz,jint targetFps,jint aspectMode) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session) w_input_set_config(session,targetFps,aspectMode);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_setFrameGen(
        JNIEnv *env,jclass clazz,jint targetFps) {
    (void)env; (void)clazz;
    tew_set_fg_target(targetFps);
}

JNIEXPORT jlong JNICALL Java_com_tew1_recomp_tew1_Probe_presentCounts(
        JNIEnv *env,jclass clazz) {
    (void)env; (void)clazz;
    uint32_t real_n=0, total_n=0;
    tew_get_present_counts(&real_n,&total_n);
    return (((jlong)real_n)<<32) | ((jlong)total_n & 0xffffffffLL);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_menuTap(JNIEnv *env,jclass clazz,jfloat u,jfloat v) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session && !paused && session->surface_attached) w_menu_tap(session,u,v,false);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_cancelMenuTap(JNIEnv *env,jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session) w_menu_tap(session,0,0,true);
    pthread_mutex_unlock(&gate);
}

static bool pointer(unsigned type) {
    JNIEnv *env=NULL;
    bool attach=(*vm)->GetEnv(vm,(void **)&env,JNI_VERSION_1_6)==JNI_EDETACHED;
    if (attach && (*vm)->AttachCurrentThread(vm,&env,NULL)!=JNI_OK) return false;
    if (!env) return false;
    bool ok=(*env)->CallStaticBooleanMethod(env,dispatch,cursor,(jint)type);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionDescribe(env); (*env)->ExceptionClear(env); ok=false;
    }
    if (attach) (*vm)->DetachCurrentThread(vm);
    return ok;
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_key(JNIEnv *env, jclass clazz, jint vk, jboolean down) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session) w_input_event(session,vk,down);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_pad(
        JNIEnv *env,jclass clazz,jboolean connected,jint buttons,jint left,jint right) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session) {
        WinProcess *p=session;
        LOCK(p);
        uint32_t *s=p->pad_state;
        bool changed=p->pad_connected!=!!connected || s[1]!=(uint32_t)buttons ||
                     s[2]!=(uint32_t)left || s[3]!=(uint32_t)right;
        if (changed) {
            p->pad_connected=connected;
            ++s[0]; s[1]=buttons; s[2]=left; s[3]=right;
        }
        UNLOCK(p);
        if (changed && !(s[0]&(s[0]-1)))
            w_trace(p->main,"GAMEPAD connected=%d packet=%u buttons=%#x",connected,s[0],buttons&65535);
    }
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_capture(
        JNIEnv *env,jclass clazz,jboolean finish) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session) {
        if (finish) session->finish_capture=true;
        else session->snapshot=true;
    }
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_motion(JNIEnv *env, jclass clazz, jint dx, jint dy) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    if (session && dx) w_input_event(session,256,dx);
    if (session && dy) w_input_event(session,260,dy);
    pthread_mutex_unlock(&gate);
}

JNIEXPORT void JNICALL Java_com_tew1_recomp_tew1_Probe_retire(JNIEnv *env, jclass clazz) {
    (void)env; (void)clazz;
    pthread_mutex_lock(&gate);
    retired=true;
    if (pending) { ANativeWindow_release(pending); pending=NULL; }
    pthread_cond_broadcast(&available);
    if (session) {
        atomic_store(&session->stopping,true);
        gfx_wake_stop(session->graphics);
        LOCK(session);
        w_signal(session);
        UNLOCK(session);
    }
    pthread_mutex_unlock(&gate);
}

static int diagnostic(RMachine *m, int mode) {
    CPU *c=&m->cpu;
    *c=(CPU){.thread=m,.gsbase=m->teb,.rsp=m->stack_hi-40,.stack_lo=m->stack_lo,
             .stack_hi=m->stack_hi,.mxcsr=0x1f80,.fcw=0x37f};
    m->context="GFX_PROBE";
    if (sigsetjmp(m->stop,1)) return R_FAULT;
    if (mode!=1) r_fault(c,0,"unknown diagnostic mode");
    w_graphics_test(c);
    return 0;
}

static int execute(WinProcess *p, RMachine *m, RInput input, int mode,
                   RHostBinding *host, unsigned count) {
    bool loaded=p->graphics && r_modules_open(m,m->loader,&input,1,host,count);
    if (!loaded) {
        w_trace(m,"LOAD_FAILED reason=%s",m->error);
        return -1;
    }
    RModule *mod=&m->loader->modules[0];
    long wx=r_wx_pages(m);
    w_trace(m,"LOAD dual=%d rollback=%d exe=%#lx-%#lx dll=%#lx-%#lx page=%zu nonexec=%d "
            "guard=%d wx_pages=%ld DIR64=%u iat=%u tls=%u tls_callbacks=%u pdata=%u "
            "chains=%u static=%u VmRSS=%ld",m->dual_reserved,m->rolled_back,R_EXE_LO,R_EXE_HI,
            R_DLL_LO,R_DLL_HI,m->page,m->nonexec,m->guarded,wx,mod->relocations,mod->host_iat,
            m->loader->tls_count,mod->callback_count,mod->pdata_count,mod->chains,
            mod->spec->code_count+FH3_ADDITIONS,r_vmrss_kib());
    uint64_t entry=mod->spec->base+mod->spec->entry_rva;
    if (entry!=0x141213e30 || !m->nonexec || wx<0 || !m->guarded || !m->dual_reserved ||
        mod->host_iat!=766 || mod->relocations!=497261 || m->loader->tls_count!=1 ||
        mod->spec->code_count!=84061 || mod->pdata_count!=102976 ||
        rd64(m->teb+R_TLS_VECTOR)!=mod->tls_block || mod->attached!=2) {
        w_trace(m,"LOAD_FAILED invariant");
        return -1;
    }
    return mode?diagnostic(m,mode):r_invoke(m,"EvilWithin.exe",entry,0,0,0);
}

JNIEXPORT jstring JNICALL Java_com_tew1_recomp_tew1_Probe_nativeRun(
        JNIEnv *env,jclass clazz,jbyteArray bytes,jstring hash,jstring game,jstring saves,jstring trace,
        jobject surface,jfloat hz,jint mode,jboolean has_view,jint limit) {
    if (atomic_exchange(&running,true)) return (*env)->NewStringUTF(env,"Busy");
    char result[1024]="Host initialization failure";
    const char *g=(*env)->GetStringUTFChars(env,game,NULL);
    const char *s=(*env)->GetStringUTFChars(env,saves,NULL);
    const char *t=(*env)->GetStringUTFChars(env,trace,NULL);
    const char *sha=(*env)->GetStringUTFChars(env,hash,NULL);
    RHostBinding *host=calloc(R_MAX_HOST,sizeof *host);
    unsigned count=0;
    RLoader *l=calloc(1,sizeof *l);
    RMachine *m=calloc(1,sizeof *m);
    WinProcess *p=calloc(1,sizeof *p);
    WinThread *main=calloc(1,sizeof *main);
    if (p) p->trace_fd=p->game=p->saves=-1;
    if (!g || !s || !t || !sha || !host || !l || !m || !p || !main || r_catalog_count!=1 ||
        strcmp(sha,r_catalog[0].sha256) || (*env)->GetArrayLength(env,bytes)!=38104064) goto done;
    p->trace_fd=open(t,O_CREAT|O_WRONLY|O_TRUNC|O_NOFOLLOW|O_CLOEXEC,0600);
    p->game=open(g,O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    p->saves=open(s,O_DIRECTORY|O_RDONLY|O_NOFOLLOW|O_CLOEXEC);
    if (p->game<0 || p->saves<0 || p->trace_fd<0) goto done;
    mkdirat(p->saves,"temp",0700);
    if (has_view) {
        if ((*env)->GetJavaVM(env,&vm)!=JNI_OK) goto done;
        dispatch=(*env)->NewGlobalRef(env,clazz);
        cursor=(*env)->GetStaticMethodID(env,clazz,"setPointer","(I)Z");
        if (!dispatch || !cursor) goto done;
        p->set_pointer=pointer;
    }
    // Keep gate until w_registration has published the Bridge and Input.
    pthread_mutex_lock(&gate);
    if (has_view) {
        while (!retired && (paused || !pending)) pthread_cond_wait(&available,&gate);
        if (retired) { pthread_mutex_unlock(&gate); goto done; }
        p->window=pending;
        pending=NULL;
        hz=pending_hz;
    } else if (surface) {
        p->window=ANativeWindow_fromSurface(env,surface);
        if (!p->window) { pthread_mutex_unlock(&gate); goto done; }
    }
    if (p->window) {
        p->has_display=true;
        atomic_store(&p->surface_attached,true);
        p->width=ANativeWindow_getWidth(p->window);
        p->height=ANativeWindow_getHeight(p->window);
        p->pixel_format=ANativeWindow_getFormat(p->window);
        p->hz=hz;
    }
    m->loader=l;
    if (!w_process_init(p,m,main)) { pthread_mutex_unlock(&gate); goto done; }
    if (!mode && has_view && limit>0) p->frame_limit=limit;
    w_registration(p,host,&count);
    session=p;
    gfx_set_paused(p->graphics,paused);
    pthread_mutex_unlock(&gate);
    w_attach_faults(m);
    w_trace(m,"BEGIN pid=%d uid=%d mode=%s sha256=%s route=" R_ROUTE
            " window=%dx%d VmRSS=%ld",getpid(),getuid(),mode?"bridge":"entry",
            sha,p->width,p->height,r_vmrss_kib());
    jbyte *buf=(*env)->GetByteArrayElements(env,bytes,NULL);
    int status=buf?execute(p,m,(RInput){(const uint8_t*)buf,38104064},mode,host,count):-1;
    if (buf) (*env)->ReleaseByteArrayElements(env,bytes,buf,JNI_ABORT);
    pthread_mutex_lock(&gate); session=NULL; pthread_mutex_unlock(&gate);
    atomic_store(&p->stopping,true);
    gfx_wake_stop(p->graphics);
    LOCK(p);
    w_signal(p);
    UNLOCK(p);
    bool quiet=w_workers_finish(p);
    GfxStats gfx={0};
    if (quiet && p->graphics) gfx_stats(p->graphics,&gfx);
    if (quiet) for (unsigned i=0;i<l->host_count;i++) {
        unsigned hits=atomic_load(&p->counts[i]);
        if (hits) w_trace(m,"COUNT %s!%s calls=%u",l->host[i].library,l->host[i].symbol,hits);
    }
    long wx=r_wx_pages(m),rss=r_vmrss_kib();
    struct rusage usage={0};
    getrusage(RUSAGE_SELF,&usage);
    w_trace(m,"RESULT status=%d exit=%u calls=%u late=%u unimpl=%u misses=%u "
            "guest_jit_calls=%u gameplay_guest_codegen=%u static_dispatch=%u cpuid=%u "
            "wx_pages=%ld nonexec=%d exec_denied=%u VmRSS=%ld sampled_peak=%ld threads=%u "
            "completed=%u child_faults=%u devices=%u swaps=%u presents=%u live_com=%u "
            "adds=%u releases=%u quiet=%d fn=%#lx rip=%#lx max_rss_kib=%ld "
            "shaders=%u draws=%u dispatches=%u guest_presents=%u",status,main->exit_code,
            atomic_load(&p->calls),atomic_load(&p->late),atomic_load(&p->unimpl),
            m->stats.recomp_miss_count+atomic_load(&p->misses),m->stats.guest_jit_calls,
            m->stats.gameplay_guest_codegen,m->stats.static_calls,m->stats.cpuid_calls,
            wx,m->nonexec,atomic_load(&p->wx_denied),rss,atomic_load(&p->peak_rss),
            atomic_load(&p->threads),atomic_load(&p->completed),atomic_load(&p->child_faults),
            gfx.devices,gfx.swaps,gfx.presents,gfx.live,gfx.adds,gfx.releases,quiet,m->cpu.fn,main->last_site,
            usage.ru_maxrss,atomic_load(&p->shaders),atomic_load(&p->draws),
            atomic_load(&p->dispatches),atomic_load(&p->guest_presents));
    snprintf(result,sizeof result,"pid=%d status=%d calls=%u VmRSS=%ld KiB\n"
             "devices=%u swaps=%u presents=%u misses=%u\n%.370s%s%.460s",
             getpid(),status,atomic_load(&p->calls),rss,gfx.devices,gfx.swaps,gfx.presents,
             m->stats.recomp_miss_count+atomic_load(&p->misses),quiet?p->caption:"",
             quiet && p->caption[0]?"\n":"",p->first[0]?p->first:m->miss[0]?m->miss:m->error);
    // The trace retains the source bytes. Never pass arbitrary ANSI bytes
    // from a guest caption to JNI's modified UTF-8 decoder.
    for (char *ch=result;*ch;ch++) if ((unsigned char)*ch>=128) *ch='?';
    if (!quiet) {
        w_trace(m,"STOP live worker retained, restart diagnostic process");
        fsync(p->trace_fd);
        return (*env)->NewStringUTF(env,result);
    }
    w_detach_faults();
    bool released=w_process_close(p);
    w_trace(m,"END released=%d",released);
    fsync(p->trace_fd);
done:
    if (dispatch) { (*env)->DeleteGlobalRef(env,dispatch); dispatch=NULL; }
    if (p) {
        if (p->game>=0) close(p->game);
        if (p->saves>=0) close(p->saves);
        if (p->trace_fd>=0) close(p->trace_fd);
        if (p->window) ANativeWindow_release(p->window);
    }
    free(host); free(p); free(m); free(l); free(main);
    if (g) (*env)->ReleaseStringUTFChars(env,game,g);
    if (s) (*env)->ReleaseStringUTFChars(env,saves,s);
    if (t) (*env)->ReleaseStringUTFChars(env,trace,t);
    if (sha) (*env)->ReleaseStringUTFChars(env,hash,sha);
    atomic_store(&running,false);
    return (*env)->NewStringUTF(env,result);
}
