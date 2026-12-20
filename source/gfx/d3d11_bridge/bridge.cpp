// The only native vtable accesses are ordinary, statically typed C++ calls.
// Guest objects contain one pointer to an array of registered guest tokens.
// A native pointer cannot be supplied by the guest as an interface.
#include "bridge.h"
#include "gfx_observer.h"
#include <android/log.h>
#include <d3d11.h>
#include "android_wsi.h"
#include <condition_variable>
#include <chrono>
#include <cmath>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <memory>
#include <mutex>
#include <linux/futex.h>
#include <linux/membarrier.h>
#include <cerrno>
#include <sys/syscall.h>
#include <stdexcept>
#include <unordered_map>
#include <vector>
#include <fcntl.h>
#include <cstdlib>
#include <ctime>
#include <sys/stat.h>
#include <unistd.h>
#include "gfx_types.inc"

// Optional Win64 runtime hooks. Standalone graphics probes have no guest.
extern "C" void w_file_probes(bool,bool) __attribute__((weak));
extern "C" uint64_t w_draw_site(void*) __attribute__((weak));
extern "C" void w_cut_io_snapshot(uint64_t*,uint64_t*,uint64_t*,uint64_t*,
                                  uint64_t*,uint64_t*,uint64_t*) __attribute__((weak));

static_assert(sizeof(DXGI_SWAP_CHAIN_DESC)==72 && offsetof(DXGI_SWAP_CHAIN_DESC,OutputWindow)==48);
static_assert(sizeof(D3D11_TEXTURE2D_DESC)==44 && sizeof(D3D11_MAPPED_SUBRESOURCE)==16);
static_assert(sizeof(D3D11_TEXTURE3D_DESC)==36 && offsetof(D3D11_TEXTURE3D_DESC,Format)==16);
static_assert(sizeof(D3D11_SHADER_RESOURCE_VIEW_DESC)==24 &&
              offsetof(D3D11_SHADER_RESOURCE_VIEW_DESC,Texture3D)==8 &&
              offsetof(D3D11_SHADER_RESOURCE_VIEW_DESC,TextureCube)==8);
static_assert(offsetof(D3D11_SUBRESOURCE_DATA,SysMemSlicePitch)==12 && sizeof(D3D11_BOX)==24);
static_assert(sizeof(D3D11_BLEND_DESC)==264 && sizeof(D3D11_RENDER_TARGET_BLEND_DESC)==32);
static_assert(sizeof(D3D11_BUFFER_DESC)==24 && sizeof(D3D11_SUBRESOURCE_DATA)==16);
static_assert(sizeof(D3D11_INPUT_ELEMENT_DESC)==32 && sizeof(D3D11_VIEWPORT)==24);
static_assert(sizeof(DWORD)==4 && sizeof(LONG)==4 && sizeof(BOOL)==4 && sizeof(GUID)==16);
static_assert(sizeof(wchar_t)==4 && sizeof(HRESULT)==4 && sizeof(size_t)==8);

namespace {
std::atomic_uint devices, swaps, presents;
VkPhysicalDevice selectedGpu;
double tickPeriod;
static uint64_t mono() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return uint64_t(ts.tv_sec)*1000000000+ts.tv_nsec;
}
#include "timing.inc"
struct Unsupported {};
struct Guest { const uint64_t *vtable; };

// The context key (not the calling thread) selects the stripe. A relaxed
// announcement is safe only for a single producer. Register that producer
// once and send collisions/migration to the exclusive path. Never steal a
// stripe. Unsupported kernels retain the dev.9 SC claim and futex drain.
class RegistryLock {
    enum : unsigned { idle, busy, draining };
    struct alignas(64) Slot { unsigned state=idle; uintptr_t owner=0; };
    static_assert(sizeof(Slot)==64 && __atomic_always_lock_free(4,nullptr));
    std::mutex writers;
    alignas(64) unsigned closed=0;
    Slot slots[32];
    static bool barrier() noexcept {
        long rc;
        do rc=syscall(SYS_membarrier,MEMBARRIER_CMD_PRIVATE_EXPEDITED,0,0);
        while (rc<0 && errno==EINTR);
        return rc==0;
    }
    static bool supported() noexcept {
        static const bool ok=syscall(SYS_membarrier,MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED,0,0)==0
                              && barrier();
        return ok;
    }
    static void leave(unsigned *state) {
        if (__atomic_exchange_n(state,idle,__ATOMIC_RELEASE)==draining)
            syscall(SYS_futex,state,FUTEX_WAKE_PRIVATE,1,nullptr,nullptr,0);
    }
public:
    const bool expedited;
    // Updated and sampled only while the writer mutex is held.
    uint64_t writes=0, fallbacks=0;
    explicit RegistryLock(bool enable):expedited(enable && supported()) {}
    class Reader {
        unsigned *state=nullptr;
        bool fast=false;
    public:
        Reader(RegistryLock& gate,uint64_t address) noexcept {
            auto& stripe=gate.slots[(address>>3)&31];
            unsigned *slot=&stripe.state;
            if (gate.expedited) {
                const auto me=reinterpret_cast<uintptr_t>(__builtin_thread_pointer());
                auto owner=__atomic_load_n(&stripe.owner,__ATOMIC_RELAXED);
                if (!owner && __atomic_compare_exchange_n(&stripe.owner,&owner,me,false,
                                    __ATOMIC_RELAXED,__ATOMIC_RELAXED)) owner=me;
                if (!me || owner!=me || __atomic_load_n(slot,__ATOMIC_RELAXED)!=idle) return;
                __atomic_store_n(slot,busy,__ATOMIC_RELAXED);
                std::atomic_signal_fence(std::memory_order_seq_cst);
                // Pair with reopen for registry publication (LDAPR on this target).
                if (__atomic_load_n(&gate.closed,__ATOMIC_ACQUIRE)) {
                    __atomic_store_n(slot,idle,__ATOMIC_RELEASE);
                    return;
                }
                fast=true;
                state=slot;
                return;
            }
            if (__atomic_load_n(&gate.closed,__ATOMIC_RELAXED)) return;
            unsigned expected=idle;
            if (!__atomic_compare_exchange_n(slot,&expected,busy,false,
                                              __ATOMIC_SEQ_CST,__ATOMIC_RELAXED)) return;
            if (__atomic_load_n(&gate.closed,__ATOMIC_SEQ_CST)) leave(slot);
            else state=slot;
        }
        Reader(const Reader&)=delete;
        explicit operator bool() const { return state!=nullptr; }
        ~Reader() {
            if (fast) __atomic_store_n(state,idle,__ATOMIC_RELEASE);
            else if (state) leave(state);
        }
    };
    void lock() {
        writers.lock();
        ++writes;
        __atomic_store_n(&closed,1u,__ATOMIC_SEQ_CST);
        if (expedited) {
            // Force a store/load barrier on all running readers. A failure
            // after registration cannot safely switch live readers to SC.
            if (!barrier()) {
                __atomic_store_n(&closed,0u,__ATOMIC_RELEASE);
                writers.unlock();
                throw Unsupported{};
            }
            for (auto& slot:slots) {
                for (unsigned spin=0;__atomic_load_n(&slot.state,__ATOMIC_ACQUIRE)!=idle;++spin) {
                    if (spin<32) __asm__ volatile("yield");
                    else sched_yield();
                }
            }
            return;
        }
        for (auto& slot : slots) {
            auto *state=&slot.state;
            for (unsigned spin=0;;spin++) {
                unsigned seen=__atomic_load_n(state,__ATOMIC_SEQ_CST);
                if (seen==idle) break;
                if (spin<32) { __asm__ volatile("yield"); continue; }
                if (seen==busy && !__atomic_compare_exchange_n(state,&seen,draining,false,
                                                               __ATOMIC_ACQUIRE,__ATOMIC_RELAXED))
                    continue;
                syscall(SYS_futex,state,FUTEX_WAIT_PRIVATE,draining,nullptr,nullptr,0);
            }
        }
    }
    void unlock() {
        __atomic_store_n(&closed,0u,__ATOMIC_SEQ_CST);
        writers.unlock();
    }
};
#include "loading.inc"
struct CutCounts {
    unsigned draws=0, begin=0, end=0, ok=0, zero=0, pending=0, pred=0, busy=0;
    void collect(CutCounts& r) {
        draws+=r.draws; begin+=r.begin; end+=r.end; ok+=r.ok;
        zero+=r.zero; pending+=r.pending; pred+=r.pred; busy+=r.busy;
        r={};
    }
};
struct alignas(64) Recording {
    LoadingLayer loading;
    unsigned counts[12]{};
    unsigned calls=0;
    bool deferred=false;
    CutCounts cut;
};
struct Proxy {
    Guest *guest=nullptr;
    Proxy *next=nullptr;
    unsigned generation=0;
    IUnknown *object;
    Kind kind;
    uint64_t refs=0;
    uint64_t shader=0;
    std::unique_ptr<Recording> recording;
    bool sharedState() const {
        return kind==K_ID3D11BlendState || kind==K_ID3D11DepthStencilState ||
               kind==K_ID3D11RasterizerState;
    }
};
static void store(uint64_t p,uint64_t v) { std::memcpy(reinterpret_cast<void*>(p),&v,8); }
static unsigned read_count(uint64_t p) { return p?*reinterpret_cast<const uint32_t*>(p):0; }
static const GUID& guid(uint64_t p) {
    if (!p) throw Unsupported{};
    return *reinterpret_cast<const GUID*>(p);
}
static void utf16(void *dest,const wchar_t *src,size_t n) {
    auto d=static_cast<uint16_t*>(dest);
    size_t i=0;
    for (size_t j=0;j<n && src[j] && i+1<n;j++) {
        unsigned x=src[j];
        if (x<0x10000) d[i++]=uint16_t(x);
        else if (x<=0x10ffff && i+2<n) {
            x-=0x10000;
            d[i++]=uint16_t(0xd800+(x>>10)); d[i++]=uint16_t(0xdc00+(x&1023));
        } else d[i++]=0xfffd;
    }
}
class Bridge {
    std::vector<uint64_t> tokens;
    // The guest sees only vtable words. Native objects are kept separately.
    // Rotate address banks on reuse so a recently retired key fails validation
    // even if the native allocator immediately returns the same address.
    static constexpr unsigned capacity=65536, banks=16;
    const std::unique_ptr<Guest[]> keys{new Guest[capacity*banks]};
    const std::unique_ptr<Proxy[]> slots{new Proxy[capacity]()};
    std::vector<unsigned> recycled;
    unsigned high=0;
    // Only the owning path searches by native address. Keep chains in
    // stable slots, avoiding two maps and allocator traffic for each
    // temporary state. Exact pointer AND interface identify an alias.
    const std::unique_ptr<Proxy*[]> aliases{new Proxy*[capacity]()};
    Proxy*& aliasFor(void *native,Kind kind) {
        uint64_t hash=(reinterpret_cast<uint64_t>(native)>>3)*0x9e3779b97f4a7c15ull;
        static_assert(capacity==(1u<<16));
        Proxy **link=&aliases[hash>>48];
        while (*link && ((*link)->object!=native || (*link)->kind!=kind))
            link=&(*link)->next;
        return *link;
    }
    ANativeWindow *window;
    float hz;
    std::unique_ptr<tew::Window> surface;
    std::vector<Recording*> recorders;
    unsigned loadingCaptures=0;
    static bool enabled(const char *key) {
        const char *v=getenv(key);
        return v && !strcmp(v,"1");
    }
    const bool center_history_enabled=enabled("TEW1_CENTER_HISTORY");
    const bool cut_audit_enabled=enabled("TEW1_CUT_AUDIT");
    CutCounts cut;
    uint64_t cutLast=0;
    unsigned cutPrevious=0, cutRemaining=0;
    bool cutLoading=false, cutWasLoading=false;
    void merge(Recording& r,GfxCall *frame) {
        if (cut_audit_enabled) cut.collect(r.cut);
        if (frame) {
            if (r.loading.repaired)
                __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","LOADING_RESTORE n=%u total=%u",
                                    frame->frame,r.loading.restored);
            const bool releasing=r.loading.backing.p && !r.loading.seen;
            if (cut_audit_enabled) {
                if (r.loading.seen) cutLoading=true;
                if (releasing) cutRemaining=600;
            }
            // Opt-in private-slot diagnostic only. Even a short transition
            // can finish between two ADB F12 requests. Use the same staging
            // path on every repaired Present and the first art-free one.
            if (loadingCaptures && frame->frame && (r.loading.repaired || releasing)) {
                frame->captureNumber=frame->frame;
                --loadingCaptures;
            }
            r.loading.present();
            if (releasing)
                __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","LOADING_END n=%u repaired=%d backing=%d",
                                    frame->frame,r.loading.repaired,r.loading.backing.p!=nullptr);
        }
        for (unsigned i=0;i<11;i++) { cmd[i]+=r.counts[i]; r.counts[i]=0; }
        if (frame && r.deferred && r.calls) {
            ++frame->deferredContexts;
            frame->deferredCalls+=r.calls;
        }
        r.calls=0;
    }
    Proxy *lookup(uint64_t p) const noexcept {
        uint64_t offset=p-reinterpret_cast<uint64_t>(keys.get());
        if (offset>=capacity*banks*sizeof(Guest) || offset%sizeof(Guest)) return nullptr;
        Proxy& a=slots[(offset/sizeof(Guest))%capacity];
        if (!a.refs || reinterpret_cast<uint64_t>(a.guest)!=p ||
            a.guest->vtable!=tokens.data()+first[a.kind]) return nullptr;
        return &a;
    }
    Proxy& at(uint64_t p) const {
        if (Proxy *a=lookup(p)) return *a;
        throw Unsupported{};
    }
public:
    // Selected under the registry writer lock. The normal reader checks
    // one mode instead of two pending flags and counts no diagnostic work.
    enum class FastMode { Normal, Cut, Exclusive };
    FastMode fastMode=cut_audit_enabled?FastMode::Cut:FastMode::Normal;
    // Every guest call, including creation (UINT32_MAX), enters before
    // touching the COM registry. No registry lock is taken by lifecycle code.
    std::mutex admission;
    std::condition_variable changed;
    bool paused=false, surface_detached=false, stopping=false;
    unsigned active_calls=0;
    uint64_t epoch=0;
    ANativeWindow *pendingWindow=nullptr;
    float pendingHz=0;
    bool deferredDetach=false;
    struct Call {
        Bridge& b;
        explicit Call(Bridge& owner):b(owner) {
            std::unique_lock lk(b.admission);
            b.changed.wait(lk,[&]{return b.stopping || (!b.paused && !b.surface_detached);});
            ++b.active_calls;
        }
        ~Call() {
            std::lock_guard lk(b.admission);
            if (!--b.active_calls && b.surface_detached) {
#ifdef TEW_WSI_V262
                if (b.deferredDetach && !b.stopping) b.finishDetach();
#endif
                b.changed.notify_all();
            }
        }
    };
#ifdef TEW_WSI_V262
    bool detach(std::unique_lock<std::mutex>& lk) {
        surface_detached=true;
        tew::setPresentationSuspended(true);
        bool ok=changed.wait_for(lk,std::chrono::milliseconds(1800),
                                 [&]{ return !active_calls || stopping; }) && !stopping;
        // Never free a window still used by a guest call. If the driver is
        // slow, the last caller completes teardown after releasing COM locks.
        if (ok) finishDetach();
        else {
            deferredDetach=!stopping;
            __android_log_print(ANDROID_LOG_ERROR,"TEW1_G3_R",
                    "WSI_DETACH epoch=%lu ok=0 active=%u deferred=%d",epoch,active_calls,deferredDetach);
        }
        return ok;
    }
    void finishDetach() {
        deferredDetach=false;
        if (window) {
            tew::suspendActivePresentation();
            if (surface) surface->detachPhysical();
            ANativeWindow_release(window);
            window=nullptr;
        }
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","WSI_DETACH epoch=%lu ok=1",epoch);
        if (pendingWindow) {
            bindPhysical(pendingWindow,pendingHz);
            pendingWindow=nullptr;
        }
    }
    void discardPending() {
        if (pendingWindow) ANativeWindow_release(pendingWindow);
        pendingWindow=nullptr;
    }
    void attach(ANativeWindow *w,float refresh) {
        std::unique_lock lk(admission);
        if (stopping || !w || (window==w && !surface_detached)) return;
        if (deferredDetach || (window && !detach(lk))) {
            if (!stopping) {
                discardPending();
                ANativeWindow_acquire(w);
                pendingWindow=w;
                pendingHz=refresh;
            }
            return;
        }
        ANativeWindow_acquire(w);
        bindPhysical(w,refresh);
    }
    void bindPhysical(ANativeWindow *w,float refresh) {
        window=w;
        hz=refresh;
        if (surface) surface->attachPhysical(w,hz);
        surface_detached=false;
        if (!paused) {
            tew::setPresentationSuspended(false);
            changed.notify_all();
        }
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","WSI_ATTACH epoch=%lu size=%dx%d",
                ++epoch,ANativeWindow_getWidth(w),ANativeWindow_getHeight(w));
    }
#endif
    uint64_t guestWindow=0;
    static bool useExpedited() {
        const char *mode=getenv("TEW1_REGISTRY");
        if (mode && !strcmp(mode,"sc")) return false;
        if (mode && !strcmp(mode,"expedited")) return true;
        return false; // SC won both Yard metrics. Expedited is diagnostic only.
    }
    RegistryLock lock{useExpedited()};
    GpuTimer timer;
    unsigned adds=0,releases=0,live=0;
    unsigned states=0;
    uint64_t guestRefs=0,shared=0;
    unsigned proxies() const { return high-unsigned(recycled.size()); }
    Bridge(uint64_t base,ANativeWindow *w,float refresh):window(w),hz(refresh) {
        const char *capture=getenv("TEW1_CAPTURE_LOADING");
        if (capture && !strcmp(capture,"1")) loadingCaptures=48;
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","REGISTRY membarrier=%d",lock.expedited);
        recycled.reserve(capacity);
        for (size_t i=0;i<std::size(methods);i++) tokens.push_back(base+16*i);
        devices=0; swaps=0; presents=0;
        if (window) { ANativeWindow_acquire(window); epoch=1; }
        if (cut_audit_enabled || center_history_enabled) {
            if (w_file_probes) w_file_probes(cut_audit_enabled,center_history_enabled);
            __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","PROBES center_history=%d cut_audit=%d file_hooks=%d",
                                center_history_enabled,cut_audit_enabled,w_file_probes!=nullptr);
        }
    }
    ~Bridge() {
        if ((cut_audit_enabled || center_history_enabled) && w_file_probes)
            w_file_probes(false,false);
        // Drop only references explicitly returned to the guest and still
        // outstanding on process stop. No implicit hold was added on adopt.
        for (unsigned i=0;i<high;i++) {
            Proxy& p=slots[i];
            if (!p.refs) continue;
            if (p.sharedState()) p.object->Release();
            else while (p.refs) { p.object->Release(); --p.refs; }
        }
        if (pendingWindow) ANativeWindow_release(pendingWindow);
        if (window) ANativeWindow_release(window);
    }
    Kind kind(REFIID id) const {
        for (unsigned i=1;i<KindCount;i++) if (!memcmp(&id,&ids[i],16)) return Kind(i);
        return Invalid;
    }
    uint64_t adopt(void *native,Kind k) {
        if (!native) return 0;
        if (k==Invalid) throw Unsupported{};
        IUnknown *object=static_cast<IUnknown*>(native);
        // A successful factory has already transferred one native reference.
        // Retain it only after all potentially throwing allocations succeed.
        Proxy *alias=nullptr;
        try {
            auto& entry=aliasFor(native,k);
            if (!entry) {
                if (recycled.empty() && high==capacity) throw Unsupported{};
                std::unique_ptr<Recording> recording;
                if (k==K_ID3D11DeviceContext) {
                    recording=std::make_unique<Recording>();
                    recording->deferred=static_cast<ID3D11DeviceContext*>(native)->GetType()==D3D11_DEVICE_CONTEXT_DEFERRED;
                    recorders.push_back(recording.get());
                }
                unsigned i;
                if (recycled.empty()) i=high++;
                else { i=recycled.back(); recycled.pop_back(); }
                Proxy& p=slots[i];
                p.guest=&keys[i+capacity*(p.generation++%banks)];
                p.guest->vtable=tokens.data()+first[k];
                p.kind=k;
                p.object=object;
                p.recording=std::move(recording);
                p.shader=0;
                entry=&p;
            }
            alias=entry;
        } catch (...) {
            object->Release();
            throw;
        }
        // DXVK interns immutable state objects. The guest creates the same
        // states per draw, without releasing them. Keep all logical owners,
        // but only one native hold per identical interface pointer. Never
        // evict a state while a guest reference can still use it.
        if (alias->sharedState() && alias->refs) {
            alias->object->Release();
            ++shared;
        } else {
            ++live;
            if (alias->sharedState()) ++states;
        }
        ++alias->refs; ++guestRefs;
        return reinterpret_cast<uint64_t>(alias->guest);
    }
    template<typename T> T *tryUnwrap(uint64_t p,Kind wanted) const noexcept {
        Proxy *a=lookup(p);
        if (!a) return nullptr;
        for (Kind k=a->kind;k!=Invalid;k=baseKind[k])
            if (k==wanted) return reinterpret_cast<T*>(a->object);
        return nullptr;
    }
    template<typename T,size_t N>
    bool tryArray(T *(&dst)[N],uint64_t p,unsigned n,Kind kind) const noexcept {
        if (!p || n==UINT32_MAX) return true;
        if (n>N) return false;
        for (unsigned i=0;i<n;i++) {
            uint64_t key;
            memcpy(&key,reinterpret_cast<void*>(p+8*i),8);
            dst[i]=tryUnwrap<T>(key,kind);
            if (key && !dst[i]) return false;
        }
        return true;
    }
    Proxy *tryContext(uint64_t p) const noexcept {
        Proxy *a=lookup(p);
        return a && a->kind==K_ID3D11DeviceContext ? a : nullptr;
    }
    void beforeDraw(Proxy& self,unsigned indices) {
        auto& r=*self.recording;
        if (r.deferred || (indices!=3 && indices!=6)) return;
        auto *ctx=static_cast<ID3D11DeviceContext*>(self.object);
        Owned<ID3D11PixelShader> ps;
        ctx->PSGetShader(&ps.p,nullptr,nullptr);
        if (!ps.p) return;
        auto *pixel=aliasFor(ps.p,K_ID3D11PixelShader);
        if (!pixel || (pixel->shader!=LoadingLayer::blitPS && pixel->shader!=LoadingLayer::artPS)) return;
        Owned<ID3D11VertexShader> vs;
        ctx->VSGetShader(&vs.p,nullptr,nullptr);
        if (!vs.p) return;
        auto *vertex=aliasFor(vs.p,K_ID3D11VertexShader);
        if (!vertex) return;
        Owned<ID3D11ShaderResourceView> srv;
        Owned<ID3D11RenderTargetView> rtv;
        ctx->PSGetShaderResources(0,1,&srv.p);
        ctx->OMGetRenderTargets(1,&rtv.p,nullptr);
        if (!srv.p || !rtv.p) return;
        Owned<ID3D11Resource> src,dst;
        srv.p->GetResource(&src.p);
        rtv.p->GetResource(&dst.p);
        D3D11_RESOURCE_DIMENSION a,b;
        src.p->GetType(&a); dst.p->GetType(&b);
        if (a!=D3D11_RESOURCE_DIMENSION_TEXTURE2D || b!=a) return;
        D3D11_TEXTURE2D_DESC sd,dd;
        auto target=static_cast<ID3D11Texture2D*>(dst.p);
        target->GetDesc(&dd);
        static_cast<ID3D11Texture2D*>(src.p)->GetDesc(&sd);
        D3D11_VIEWPORT vp{};
        D3D11_RECT sc{};
        UINT nv=1,ns=1;
        ctx->RSGetViewports(&nv,&vp);
        ctx->RSGetScissorRects(&ns,&sc);
        if (nv!=1 || ns!=1) return;
        auto pass=LoadingLayer::classify(indices,vertex->shader,pixel->shader,sd,dd,vp,sc);
        r.loading.apply(ctx,target,dd,pass);
    }
    template<typename T> T *unwrap(uint64_t p,Kind wanted) {
        if (!p) return nullptr;
        Proxy& a=at(p);
        for (Kind k=a.kind;k!=Invalid;k=baseKind[k])
            if (k==wanted) return reinterpret_cast<T*>(a.object);
        throw Unsupported{};
    }
    Proxy& validate(uint64_t p,const Method& m) {
        Proxy& a=at(p);
        if (a.kind!=m.kind || &methods[first[m.kind]+m.slot]!=&m) throw Unsupported{};
        return a;
    }
    uint64_t ref(uint64_t p,bool add) {
        Proxy& a=at(p);
        if (add) {
            ++a.refs; ++guestRefs; ++adds;
            if (a.sharedState()) return uint32_t(a.refs);
            ++live;
            return a.object->AddRef();
        }
        --a.refs; --guestRefs; ++releases;
        if (a.sharedState() && a.refs) return uint32_t(a.refs);
        --live;
        auto *object=a.object;
        if (!a.refs) {
            if (a.sharedState()) --states;
            auto& link=aliasFor(object,a.kind);
            if (link!=&a) throw Unsupported{};
            link=a.next;
            a.next=nullptr;
            if (a.recording) {
                merge(*a.recording,nullptr);
                auto it=std::find(recorders.begin(),recorders.end(),a.recording.get());
                if (it!=recorders.end()) recorders.erase(it);
            }
            a.guest->vtable=nullptr;
            a.recording.reset();
            a.object=nullptr;
            recycled.push_back(unsigned(&a-slots.get()));
        }
        return object->Release();
    }
    HWND hwnd(uint64_t p) {
        if (!p) return nullptr;
        if (p!=guestWindow || !window) throw Unsupported{};
        if (!surface) surface=std::make_unique<tew::Window>(window,hz);
        return surface->handle();
    }
    DXGI_SWAP_CHAIN_DESC descriptor(uint64_t p) {
        DXGI_SWAP_CHAIN_DESC d;
        memcpy(&d,reinterpret_cast<const void*>(p),sizeof d);
        d.OutputWindow=hwnd(reinterpret_cast<uint64_t>(d.OutputWindow));
        return d;
    }
    uint32_t create(uint64_t *a) {
        DXGI_SWAP_CHAIN_DESC d{};
        if (a[7]) d=descriptor(a[7]);
        if (a[2]) throw Unsupported{}; // no native software DLLs
        ID3D11Device *dev=nullptr;
        ID3D11DeviceContext *ctx=nullptr;
        IDXGISwapChain *chain=nullptr;
        HRESULT hr=D3D11CreateDeviceAndSwapChain(unwrap<IDXGIAdapter>(a[0],K_IDXGIAdapter),
            static_cast<D3D_DRIVER_TYPE>(a[1]),nullptr,UINT(a[3]),
            reinterpret_cast<const D3D_FEATURE_LEVEL*>(a[4]),UINT(a[5]),UINT(a[6]),
            a[7]?&d:nullptr,a[8]?&chain:nullptr,a[9]?&dev:nullptr,
            reinterpret_cast<D3D_FEATURE_LEVEL*>(a[10]),a[11]?&ctx:nullptr);
        if (a[8]) store(a[8],adopt(chain,K_IDXGISwapChain));
        if (a[9]) store(a[9],adopt(dev,K_ID3D11Device));
        if (a[11]) store(a[11],adopt(ctx,K_ID3D11DeviceContext));
        return uint32_t(hr);
    }
    uint32_t create_chain(IDXGIFactory *o,uint64_t *a) {
        if (!a[2] || !a[3]) return E_INVALIDARG;
        auto d=descriptor(a[2]);
        IDXGISwapChain *chain=nullptr;
        HRESULT hr=o->CreateSwapChain(unwrap<IUnknown>(a[1],K_IUnknown),&d,&chain);
        store(a[3],adopt(chain,K_IDXGISwapChain));
        return uint32_t(hr);
    }
    uint32_t get_window(IDXGIFactory *o,uint64_t *a) {
        if (!a[1]) return E_INVALIDARG;
        HWND native=nullptr;
        HRESULT hr=o->GetWindowAssociation(&native);
        store(a[1],native?guestWindow:0);
        return uint32_t(hr);
    }
    uint32_t set_window(IDXGIFactory *o,uint64_t *a) {
        return uint32_t(o->MakeWindowAssociation(hwnd(a[1]),UINT(a[2])));
    }
    uint32_t chain_desc(IDXGISwapChain *o,uint64_t addr) {
        if (!addr) return E_INVALIDARG;
        DXGI_SWAP_CHAIN_DESC d{};
        HRESULT hr=o->GetDesc(&d);
        if (SUCCEEDED(hr)) {
            d.OutputWindow=d.OutputWindow?reinterpret_cast<HWND>(guestWindow):nullptr;
            memcpy(reinterpret_cast<void*>(addr),&d,sizeof d);
        }
        return uint32_t(hr);
    }
    template<class Desc, class Adapter> uint32_t adapter_desc(Adapter *o,uint64_t addr) {
        if (!addr) return E_INVALIDARG;
        Desc d{};
        HRESULT hr;
        if constexpr (std::is_same_v<Desc,DXGI_ADAPTER_DESC1>) hr=o->GetDesc1(&d);
        else hr=o->GetDesc(&d);
        if (SUCCEEDED(hr)) {
            static_assert(offsetof(Desc,VendorId)==512);
            auto p=reinterpret_cast<uint8_t*>(addr);
            memset(p,0,256);
            utf16(p,d.Description,128);
            memcpy(p+256,&d.VendorId,sizeof d-512);
        }
        return uint32_t(hr);
    }
    uint32_t output_desc(IDXGIOutput *o,uint64_t addr) {
        if (!addr) return E_INVALIDARG;
        DXGI_OUTPUT_DESC d{};
        HRESULT hr=o->GetDesc(&d);
        if (SUCCEEDED(hr)) {
            auto p=reinterpret_cast<uint8_t*>(addr);
            memset(p,0,96);
            utf16(p,d.DeviceName,32);
            memcpy(p+64,&d.DesktopCoordinates,16);
            memcpy(p+80,&d.AttachedToDesktop,4);
            memcpy(p+84,&d.Rotation,4);
            store(addr+88,d.Monitor?0x10020:0);
        }
        return uint32_t(hr);
    }
#include "material_audit.inc"
#include "pixel_history.inc"
#include "pass_audit.inc"
};

template<typename I> struct Objects {
    Bridge& h;
    uint64_t dest;
    Kind kind;
    I* local[16];
    std::unique_ptr<I*[]> large;
    I **objects=nullptr;
    unsigned size=0;
    Objects(Bridge& host,uint64_t address,unsigned count,Kind k,bool input):
        h(host),dest(address),kind(k) {
        if (!dest || count==UINT32_MAX) { dest=0; return; }
        if (count>4096) throw Unsupported{};
        size=count;
        if (count>std::size(local)) large=std::make_unique<I*[]>(count);
        if (count) objects=large?large.get():local;
        if (!input && !large && count) std::fill_n(objects,count,nullptr);
        if (input) for (unsigned j=0;j<count;j++) {
            uint64_t p;
            memcpy(&p,reinterpret_cast<const void*>(address+8*j),8);
            objects[j]=h.unwrap<I>(p,k);
        }
    }
    I **data() { return objects; }
    void publish(unsigned count=UINT32_MAX) {
        for (size_t i=0;i<size && i<count;i++)
            store(dest+8*i,h.adopt(objects[i],kind));
    }
};
#include "gfx_thunks.inc"

template<bool Audit>
static FastResult recordFast(Bridge& h,GfxCall& frame,unsigned slot,Proxy& self) {
    if (slot==12) h.beforeDraw(self,uint32_t(frame.args[1]));
    auto status=invokeFast(h,frame,slot,static_cast<ID3D11DeviceContext*>(self.object));
    if (status==Done) {
        auto& r=*self.recording;
        ++r.calls;
        h.count(slot,frame,r.counts);
        if constexpr (Audit) h.countCut(slot,frame,r.cut);
    }
    return status;
}

// Observe the unmodified game backbuffer. No guest proxies, shader work,
// clearing, compositing or new Present calls are involved in readback.
static void snapshot(IDXGISwapChain *chain,GfxCall& f) {
    ID3D11Texture2D *src=nullptr,*stage=nullptr;
    ID3D11Device *dev=nullptr;
    ID3D11DeviceContext *ctx=nullptr;
    if (FAILED(chain->GetBuffer(0,__uuidof(ID3D11Texture2D),reinterpret_cast<void**>(&src)))) return;
    D3D11_TEXTURE2D_DESC desc{};
    src->GetDesc(&desc);
    f.width=desc.Width; f.height=desc.Height; f.format=desc.Format;
    src->GetDevice(&dev);
    dev->GetImmediateContext(&ctx);
    desc.Usage=D3D11_USAGE_STAGING; desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    desc.BindFlags=0; desc.MiscFlags=0;
    if (desc.SampleDesc.Count==1 && (f.format==28 || f.format==29 || f.format==87 || f.format==91)
        && f.width<=4096 && f.height<=4096 && SUCCEEDED(dev->CreateTexture2D(&desc,nullptr,&stage))) {
        ctx->CopyResource(stage,src);
        D3D11_MAPPED_SUBRESOURCE map{};
        if (SUCCEEDED(ctx->Map(stage,0,D3D11_MAP_READ,0,&map))) {
            char path[96];
            snprintf(path,sizeof path,"backbuffer-%d-%u.raw",getpid(),f.captureNumber);
            int fd=openat(f.captureDir,path,O_CREAT|O_WRONLY|O_CLOEXEC|O_NOFOLLOW|O_TRUNC,0600);
            if (fd>=0) {
                unsigned y=0;
                for (;y<f.height && map.RowPitch>=4*f.width;y++)
                    if (write(fd,static_cast<char*>(map.pData)+y*map.RowPitch,4*f.width)!=ssize_t(4*f.width)) break;
                f.captured=close(fd)==0 && y==f.height;
            }
            ctx->Unmap(stage,0);
        }
        stage->Release();
    }
    ctx->Release(); dev->Release(); src->Release();
}
}

const Method *gfx_methods(unsigned *count) { *count=std::size(methods); return methods; }
void *gfx_open(uint64_t base, ANativeWindow *window, float hz) {
    try { return new Bridge(base,window,hz); } catch (...) { return nullptr; }
}
void gfx_set_paused(Gfx *g,bool paused) {
    if (!g) return;
    auto& h=*static_cast<Bridge*>(g);
    std::lock_guard lk(h.admission);
    if (h.stopping) return;
    h.paused=paused;
#ifdef TEW_WSI_V262
    tew::setPresentationSuspended(paused || h.surface_detached);
#endif
    if (!paused && !h.surface_detached) h.changed.notify_all();
}
void gfx_wake_stop(Gfx *g) {
    if (!g) return;
    auto& h=*static_cast<Bridge*>(g);
    std::lock_guard lk(h.admission);
    h.stopping=true;
#ifdef TEW_WSI_V262
    tew::setPresentationSuspended(true);
#endif
    h.changed.notify_all();
}
void gfx_detach_surface(Gfx *g) {
#ifdef TEW_WSI_V262
    if (!g) return;
    auto& h=*static_cast<Bridge*>(g);
    std::unique_lock lk(h.admission);
    h.discardPending();
    if (!h.deferredDetach) h.detach(lk);
#else
    (void)g;
#endif
}
void gfx_attach_surface(Gfx *g,ANativeWindow *w,float hz) {
#ifdef TEW_WSI_V262
    if (g) static_cast<Bridge*>(g)->attach(w,hz);
#else
    (void)g; (void)w; (void)hz;
#endif
}
void gfx_close(void *opaque) { delete static_cast<Bridge*>(opaque); }
bool gfx_bind_window(void *opaque,uint64_t hwnd) {
    auto& h=*static_cast<Bridge*>(opaque);
    Bridge::Call call(h);
    std::lock_guard guard(h.lock);
    if (!hwnd || h.guestWindow) return false;
    h.guestWindow=hwnd;
    return true;
}
void gfx_stats(void *opaque,GfxStats *stats) {
    auto& h=*static_cast<Bridge*>(opaque);
    std::lock_guard guard(h.lock);
    *stats=GfxStats{devices.load(),swaps.load(),presents.load(),h.live,h.adds,h.releases,
                    h.proxies(),h.states,h.guestRefs,h.shared};
}
bool gfx_invoke(void *opaque,unsigned method,GfxCall *frame) {
    try {
        auto& h=*static_cast<Bridge*>(opaque);
        Bridge::Call call(h);
        // Slots 7..71 are input-only with respect to COM ownership. Keep
        // target bookkeeping, command-list replay, transient Release pairs,
        // and opt-in diagnostics on the exclusive path. Never upgrade a lock.
        bool attempted=false;
        if (!frame->profile && !frame->releaseAfterBind && method<std::size(methods)) {
            const Method& m=methods[method];
            if (m.flags&GFX_CONTEXT_FAST) {
                attempted=true;
                RegistryLock::Reader read(h.lock,frame->args[0]);
                if (read && h.fastMode!=Bridge::FastMode::Exclusive) {
                    if (auto *self=h.tryContext(frame->args[0])) {
                        auto status=h.fastMode==Bridge::FastMode::Normal
                            ? recordFast<false>(h,*frame,m.slot,*self)
                            : recordFast<true>(h,*frame,m.slot,*self);
                        if (status==DriverError) return false; // Never replay a native failure.
                        if (status==Done) return true;
                    }
                }
            }
        }
        uint64_t before=frame->profile ? mono() : 0;
        std::lock_guard guard(h.lock);
        if (attempted) ++h.lock.fallbacks;
        if (frame->profile) frame->lockNs=mono()-before;
        if (method==UINT32_MAX) frame->result=h.create(frame->args);
        else {
            if (method>=std::size(methods)) throw Unsupported{};
            Proxy& self=h.validate(frame->args[0],methods[method]);
            if (self.kind==K_ID3D11DeviceContext && methods[method].slot==12)
                h.beforeDraw(self,uint32_t(frame->args[1]));
            if (frame->profile && !h.timer.active && methods[method].kind==K_ID3D11DeviceContext) {
                unsigned s=methods[method].slot;
                if (s==12 || s==13 || s==50 || s==53 || s==58)
                    h.timer.start(h.unwrap<ID3D11DeviceContext>(frame->args[0],K_ID3D11DeviceContext));
            }
            if (methods[method].kind==K_IDXGISwapChain && methods[method].slot==8 && !(frame->args[2]&1)) {
                if (frame->profile) h.timer.finish(*frame);
                h.finishAudit(*frame);
                if (frame->frame && frame->frame%60==0)
                    __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R",
                        "REGISTRY n=%u membarrier=%d writes=%llu fallback=%llu",frame->frame,
                        h.lock.expedited,(unsigned long long)h.lock.writes,(unsigned long long)h.lock.fallbacks);
                if (frame->captureNumber)
                    snapshot(h.unwrap<IDXGISwapChain>(frame->args[0],K_IDXGISwapChain),*frame);
            }
            frame->result=invoke(h,*frame,method,self.object);
            const Method& info=methods[method];
            if (info.kind==K_ID3D11Device && (info.slot==12 || info.slot==15) &&
                    !frame->result && frame->args[4] && frame->args[1] && frame->args[2]>=20) {
                uint64_t key=0;
                memcpy(&key,reinterpret_cast<void*>(frame->args[4]),8);
                auto obj=h.shaderProxy(key);
                if (obj) memcpy(&obj->shader,reinterpret_cast<void*>(frame->args[1]+4),8);
            }
            if (frame->releaseAfterBind) {
                const auto& m=methods[method];
                if (m.kind!=K_ID3D11DeviceContext || (m.slot!=35 && m.slot!=36 && m.slot!=43) ||
                    !frame->args[1]) throw Unsupported{};
                // The context now owns the bound state. Drop only the returned
                // temporary identified in the pinned guest by the Win64 side.
                h.ref(frame->args[1],false);
            }
            if (methods[method].kind==K_ID3D11DeviceContext) h.observe(methods[method].slot,*frame);
            if ((info.flags&GFX_PRESENT) && !(frame->args[2]&1))
                h.presentCut(*frame);
        }
        return true;
    } catch (const Unsupported&) {
        snprintf(frame->error,sizeof frame->error,"unsupported method, interface, count or window");
    } catch (const std::exception& e) {
        snprintf(frame->error,sizeof frame->error,"DXVK %.176s",e.what());
    } catch (...) { snprintf(frame->error,sizeof frame->error,"DXVK native exception"); }
    return false;
}

namespace tew {
void observeDevice(VkPhysicalDevice gpu,const VkDeviceCreateInfo&,VkResult r) noexcept {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu,&props);
    __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","VULKAN gpu=%s vendor=%#x driver=%#x rc=%d",
                        props.deviceName,props.vendorID,props.driverVersion,int(r));
    if (r==VK_SUCCESS) {
        selectedGpu=gpu;
        tickPeriod=props.limits.timestampPeriod;
        devices++;
        // DXVK constructs the pipeline manager after vkCreateDevice returns.
        // The driver UUID changes independently of Android's build number.
        const char *root=getenv("TEW1_CACHE_ROOT");
        if (root && *root=='/') {
            char uuid[VK_UUID_SIZE*2+1]{}, dir[1024];
            for (unsigned i=0;i<VK_UUID_SIZE;i++) snprintf(uuid+2*i,3,"%02x",props.pipelineCacheUUID[i]);
            int len=snprintf(dir,sizeof dir,"%s/gfx5-%x-%x-%x-%s",root,props.vendorID,
                             props.deviceID,props.driverVersion,uuid);
            struct stat st{};
            bool ok=len>0 && size_t(len)<sizeof dir && (!mkdir(dir,0700) || errno==EEXIST) &&
                !lstat(dir,&st) && S_ISDIR(st.st_mode) && st.st_uid==getuid() &&
                !setenv("DXVK_STATE_CACHE_PATH",dir,1) && !setenv("DXVK_STATE_CACHE","1",1);
            __android_log_print(ok?ANDROID_LOG_INFO:ANDROID_LOG_ERROR,"TEW1_G3_R",
                                "GFX_CACHE ready=%d path=%s tick_ns=%.8f",ok,dir,tickPeriod);
        }
    }
}
void observeSwapchain(const VkSwapchainCreateInfoKHR& info,VkResult r) noexcept {
    __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","VK_SWAPCHAIN extent=%ux%u images=%u rc=%d",
                        info.imageExtent.width,info.imageExtent.height,info.minImageCount,int(r));
    VkSurfaceCapabilitiesKHR caps{};
    if (selectedGpu && vkGetPhysicalDeviceSurfaceCapabilitiesKHR(selectedGpu,info.surface,&caps)==VK_SUCCESS)
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R",
                "VK_WSI extent=%ux%u current=%ux%u transform=%#x currentTransform=%#x supported=%#x rc=%d",
                info.imageExtent.width,info.imageExtent.height,caps.currentExtent.width,caps.currentExtent.height,
                info.preTransform,caps.currentTransform,caps.supportedTransforms,int(r));
    if (r==VK_SUCCESS) swaps++;
}
void observeAcquire(VkResult r) noexcept {
    if (r<0) __android_log_print(ANDROID_LOG_ERROR,"TEW1_G3_R","Acquire rc=%d",int(r));
}
void observePresent(VkResult r) noexcept {
    if (r==VK_SUCCESS || r==VK_SUBOPTIMAL_KHR) presents++;
    if (r<0 || presents<=3 || !(presents%300))
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","VK_PRESENT rc=%d n=%u",int(r),presents.load());
}
void observeSurface(VkResult r) noexcept {
    __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","VK_SURFACE rc=%d",int(r));
}
}

static std::atomic<int> g_fg_target{0};
static std::atomic<uint32_t> g_fg_presents{0};

extern "C" int tew_get_fg_target(void) {
    return g_fg_target.load(std::memory_order_relaxed);
}
extern "C" void tew_set_fg_target(int target) {
    int v=(target==30 || target==45 || target==60)?target:0;
    int prev=g_fg_target.exchange(v,std::memory_order_relaxed);
    if (prev!=v)
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","FG_CONFIG target=%d",v);
}
extern "C" void tew_observe_fg_present(void) {
    uint32_t n=g_fg_presents.fetch_add(1,std::memory_order_relaxed)+1;
    if (n<=3 || !(n%60))
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R","FG_PRESENT n=%u target=%d",
                            n,g_fg_target.load(std::memory_order_relaxed));
}
extern "C" void tew_get_present_counts(uint32_t *real_out, uint32_t *total_out) {
    uint32_t tot=presents.load(std::memory_order_relaxed);
    uint32_t fg=g_fg_presents.load(std::memory_order_relaxed);
    if (total_out) *total_out=tot;
    if (real_out) *real_out=(tot>=fg)?(tot-fg):tot;
}
