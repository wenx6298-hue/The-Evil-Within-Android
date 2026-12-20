// Android SDR, one retained window per DXGI session.
// DXVK's Vulkan loader must declare native compatibility types first.
#include "src/wsi/wsi_platform.h"

#define TEW_WSI_V262
#include "android_wsi.h"
#include <android/log.h>
#include <condition_variable>
#include <map>
#include <atomic>
#include "gfx_observer.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <stdexcept>

#include "src/wsi/wsi_window.h"

namespace tew {
struct LogicalWindow {
  ANativeWindow* physical = nullptr;
  uint64_t epoch = 0;
  bool attached = false, suspended = false;
  int inUseCount = 0;
  uint32_t width = 0, height = 0, refreshMilliHz = 60000;
};
}
namespace {
std::mutex guard;
std::condition_variable idle;
tew::LogicalWindow* active = nullptr;
std::atomic<bool> suspended{false};
char display;
HMONITOR monitor() { return &display; }

std::mutex registry;
std::map<void*, std::function<void()>> presentations;
void cacheSize(tew::LogicalWindow& w) {
  if (!w.attached) return;
  int x = ANativeWindow_getWidth(w.physical);
  int y = ANativeWindow_getHeight(w.physical);
  if (x > 0 && y > 0) {
    w.width = x;
    w.height = y;
  }
}
}

namespace tew {
void logSwapchainCreation(const VkSurfaceCapabilitiesKHR& caps,
                          const VkSwapchainCreateInfoKHR& info) noexcept {
  // Read the retained physical window after vkCreateSwapchainKHR. Never
  // reinterpret the logical HWND or keep a pointer across detach/reattach.
  int format = -1;
  {
    std::lock_guard lock(guard);
    if (active && active->attached && active->physical)
      format = ANativeWindow_getFormat(active->physical);
  }
  __android_log_print(ANDROID_LOG_INFO, "TEW1_G3_R",
      "WSI_CAPS supportedTransforms=0x%x currentTransform=0x%x supportedCompositeAlpha=0x%x currentExtent=%ux%u",
      caps.supportedTransforms, unsigned(caps.currentTransform), caps.supportedCompositeAlpha,
      caps.currentExtent.width, caps.currentExtent.height);
  __android_log_print(ANDROID_LOG_INFO, "TEW1_G3_R",
      "WSI_CREATE imageFormat=%d imageColorSpace=%d imageExtent=%ux%u preTransform=0x%x compositeAlpha=0x%x nativeWindowFormat=%d",
      int(info.imageFormat), int(info.imageColorSpace), info.imageExtent.width, info.imageExtent.height,
      unsigned(info.preTransform), unsigned(info.compositeAlpha), format);
}

void registerPresentation(void* owner, std::function<void()> suspend) {
  std::lock_guard lock(registry);
  presentations.emplace(owner, std::move(suspend));
}
void unregisterPresentation(void* owner) {
  std::lock_guard lock(registry);
  presentations.erase(owner);
}
void suspendActivePresentation() {
  std::vector<std::function<void()>> snapshot;
  {
    std::lock_guard lock(registry);
    for (auto& row : presentations) snapshot.push_back(row.second);
  }
  for (auto& drain : snapshot) drain();
  __android_log_print(ANDROID_LOG_INFO, "TEW1_G3_R",
      "VK_WSI_SUSPEND chains=%zu drained=1", snapshot.size());
}
bool isPresentationSuspended() { return suspended.load(); }
void setPresentationSuspended(bool value) {
  std::lock_guard lock(guard);
  suspended = value;
  if (active) active->suspended = value;
}

Window::Window(ANativeWindow* window, float hz) {
  {
    std::lock_guard lock(guard);
    if (!window || active)
      throw std::runtime_error("Missing or overlapping SurfaceView");
    active = logical_ = new LogicalWindow;
    logical_->suspended = suspended.load();
  }
  attachPhysical(window, hz);
}

void Window::attachPhysical(ANativeWindow* window, float hz) {
  ANativeWindow_acquire(window);
  std::lock_guard lock(guard);
  auto& w = *logical_;
  if (w.physical) ANativeWindow_release(w.physical);
  w.physical = window;
  ++w.epoch;
  w.attached = true;
  cacheSize(w);
  w.refreshMilliHz = hz > 1 && hz <= 1000 ? uint32_t(std::lround(hz * 1000)) : 60000;
}

void Window::detachPhysical() {
  std::unique_lock lock(guard);
  auto& w = *logical_;
  w.attached = false;
  idle.wait(lock, [&] { return !w.inUseCount; });
  if (w.physical) ANativeWindow_release(w.physical);
  w.physical = nullptr;
}

Window::~Window() {
  detachPhysical();
  std::lock_guard lock(guard);
  active = nullptr;
  delete logical_;
}
} // namespace tew

namespace dxvk::wsi {
std::optional<WsiDisplayMetadata> parseColorimetryInfo(const WsiEdidData &) {
  return std::nullopt;
}
class AndroidDriver final : public WsiDriver {
public:
  std::vector<const char *> getInstanceExtensions() override {
    return {VK_KHR_SURFACE_EXTENSION_NAME,
            VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
  }
  HMONITOR enumMonitors(const LUID *[], uint32_t, uint32_t i) override {
    return enumMonitors(i);
  }
  WsiEdidData getMonitorEdid(HMONITOR) override { return {}; }
  bool isMinimized(HWND h) override {
    std::lock_guard lock(guard);
    return !h || h != active || !active->attached || active->suspended;
  }
  bool isOccluded(HWND h) override { return isMinimized(h); }
  void updateFullscreenWindow(HMONITOR, HWND, bool) override {}
  VkResult createSurface(HWND window, PFN_vkGetInstanceProcAddr get,
                         VkInstance instance, VkSurfaceKHR *out) override {
    *out = VK_NULL_HANDLE;
    VkResult result = VK_ERROR_SURFACE_LOST_KHR;
    ANativeWindow* physical = nullptr;
    {
      std::lock_guard lock(guard);
      if (window && window == active && active->attached && !active->suspended && active->physical) {
        physical = active->physical;
        ANativeWindow_acquire(physical);
        ++active->inUseCount;
      }
    }
    if (physical) {
      auto create = reinterpret_cast<PFN_vkCreateAndroidSurfaceKHR>(
          get(instance, "vkCreateAndroidSurfaceKHR"));
      VkAndroidSurfaceCreateInfoKHR info{};
      info.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
      info.window = physical;
      result = create ? create(instance, &info, nullptr, out)
                      : VK_ERROR_EXTENSION_NOT_PRESENT;
      ANativeWindow_release(physical);
      std::lock_guard lock(guard);
      if (!--active->inUseCount) idle.notify_all();
    }
    tew::observeSurface(result);
    return result;
  }

  HMONITOR getDefaultMonitor() override { return monitor(); }
  HMONITOR enumMonitors(uint32_t index) override {
    return index == 0 ? monitor() : nullptr;
  }
  bool getDisplayName(HMONITOR h, WCHAR (&name)[32]) override {
    if (h != monitor())
      return false;
    constexpr WCHAR device[] = L"\\\\.\\DISPLAY1";
    std::fill_n(name, 32, 0);
    std::copy_n(device, std::size(device), name);
    return true;
  }
  bool getCurrentDisplayMode(HMONITOR h, WsiMode *mode) override {
    std::lock_guard<std::mutex> lock(guard);
    if (h != monitor() || !mode || !active) return false;
    cacheSize(*active);
    *mode = {active->width, active->height, {active->refreshMilliHz, 1000}, 32, false};
    return true;
  }
  bool getDisplayMode(HMONITOR h, uint32_t index, WsiMode *m) override {
    return index == 0 && getCurrentDisplayMode(h, m);
  }
  bool getDesktopDisplayMode(HMONITOR h, WsiMode *m) override {
    return getCurrentDisplayMode(h, m);
  }
  bool getDesktopCoordinates(HMONITOR h, RECT *rect) override {
    WsiMode mode{};
    if (!rect || !getCurrentDisplayMode(h, &mode))
      return false;
    *rect = {0, 0, LONG(mode.width), LONG(mode.height)};
    return true;
  }
  bool isWindow(HWND h) override {
    std::lock_guard<std::mutex> lock(guard);
    return h && h == active;
  }
  HMONITOR getWindowMonitor(HWND h) override {
    return isWindow(h) ? monitor() : nullptr;
  }
  void getWindowSize(HWND h, uint32_t *x, uint32_t *y) override {
    std::lock_guard<std::mutex> lock(guard);
    uint32_t width = 0, height = 0;
    if (h && h == active) {
      cacheSize(*active);
      width = active->width;
      height = active->height;
    }
    if (x)
      *x = width;
    if (y)
      *y = height;
  }
  void resizeWindow(HWND h, DxvkWindowState *, uint32_t w,
                    uint32_t height) override {
    std::lock_guard<std::mutex> lock(guard);
    // Activity owns layout. Only adjust the buffer geometry here.
    if (h && h == active && active->attached && !active->suspended && w && height && w <= INT32_MAX &&
        height <= INT32_MAX)
      ANativeWindow_setBuffersGeometry(active->physical, int32_t(w), int32_t(height), 0);
  }
  // SurfaceFlinger owns display modes.

  bool setWindowMode(HMONITOR, HWND, DxvkWindowState *,
                     const WsiMode &) override {
    return false;
  }
  bool enterFullscreenMode(HMONITOR, HWND, DxvkWindowState *, bool) override {
    return false;
  }
  bool leaveFullscreenMode(HWND h, DxvkWindowState *, bool) override {
    return isWindow(h);
  }
  bool restoreDisplayMode() override { return true; }
};
WsiBootstrap AndroidWSI = {"Android", [](WsiDriver **d) {
                             *d = new AndroidDriver;
                             return true;
                           }};
} // namespace dxvk::wsi
