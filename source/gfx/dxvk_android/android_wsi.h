#pragma once
#include <android/native_window.h>

#ifdef TEW_WSI_V262
#include <functional>
#endif

namespace tew {
#ifdef TEW_WSI_V262
struct LogicalWindow;
void setPresentationSuspended(bool);
bool isPresentationSuspended();
void registerPresentation(void*, std::function<void()>);
void unregisterPresentation(void*);
void suspendActivePresentation();
#endif
// One SurfaceView per render job. Construct before creating the factory,
// destroy only after releasing its swapchain, context and device.
class Window final {
public:
    Window(ANativeWindow* window, float refreshHz);
    ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
#ifdef TEW_WSI_V262
    HWND handle() const { return reinterpret_cast<HWND>(logical_); }
    void detachPhysical();
    void attachPhysical(ANativeWindow*, float hz);
private:
    LogicalWindow* logical_;
#else
    // Legacy native harness passes this directly to ANativeWindow APIs.
    ANativeWindow* handle() const { return window_; }
private:
    ANativeWindow* window_;
#endif
};
}
