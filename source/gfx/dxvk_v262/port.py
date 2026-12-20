"""Edits for a private source copy of DXVK 9d6f54a. Never patch a checkout."""
from pathlib import Path
import shutil

HERE = Path(__file__).resolve().parent


def replace(text, old, new, count=1):
    if text.count(old) != count:
        raise ValueError("Unexpected pinned source around " + old)
    return text.replace(old, new)


def patch(src):
    def edit(name, *changes):
        path = src / name
        text = path.read_text(encoding="utf8")
        for change in changes:
            text = replace(text, *change)
        path.write_bytes(("// TEW1 Android adaptation of DXVK v2.6.2\n"+text).encode())

    edit("dxgi/dxgi_main.cpp", ('Logger Logger::s_instance("dxgi.log");', ''))
    # Both dummy resources specify ALIASED and RESIDENCY. Vulkan sparseBinding
    # alone does not permit those flags. Mirror DetermineTiledResourcesTier.
    edit("dxvk/dxvk_memory.cpp",
         ("if (device->features().core.features.sparseBinding)\n      m_sparseMemoryTypes",
          """const auto& sparse = device->features().core.features;
    if (sparse.sparseBinding && sparse.sparseResidencyBuffer
     && sparse.sparseResidencyImage2D && sparse.sparseResidencyAliased)
      m_sparseMemoryTypes"""))
    # No EDID API on ANativeWindow. Keep DXGI's SDR normalization, and
    # preserve the error for an actual failure to parse nonempty data.
    edit("dxgi/dxgi_output.cpp",
         ("if (metadata)\n      m_metadata = metadata.value();\n    else",
          """if (metadata)
      m_metadata = metadata.value();
    else if (edidData.empty())
      Logger::info("DXGI: Android window has no EDID, using default display metadata");
    else"""))
    wsi = '\n#define TEW_WSI_V262\n#include "android_wsi.h"'
    edit("d3d11/d3d11_swapchain.cpp",
         ('#include "d3d11_swapchain.h"', '#include "d3d11_swapchain.h"'+wsi+"""
#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>
extern "C" int tew_get_fg_target(void) __attribute__((weak));
extern "C" void tew_observe_fg_present(void) __attribute__((weak));
namespace dxvk {
  void tewFgCaptureFrame(DxvkDevice* device, const DxvkContextObjects& ctx, const Rc<DxvkImageView>& srcView);
  Rc<DxvkImageView> tewFgInterpolate(DxvkDevice* device, const DxvkContextObjects& ctx, const Rc<DxvkImageView>& currView, float blendT);
  void tewFgDiscardHistory(DxvkDevice* device);
  void tewFgReset(DxvkDevice* device);
  struct TewFgPacer {
    std::mutex mu;
    std::chrono::steady_clock::time_point lastReal;
    double accum = 0.0;
    double lastSleepMs = 0.0;
    bool active = false;
  };
  static TewFgPacer g_tewFgPacer;
}"""),
         ("    CreateBlitter();", """    CreateBlitter();
    tew::registerPresentation(this, [device = m_device, presenter = m_presenter,
        ctx = m_parent->GetContext()] {
      ctx->SynchronizeCsThread(DxvkCsThread::SynchronizeAll);
      device->waitForIdle();
      {
        std::lock_guard<std::mutex> lk(g_tewFgPacer.mu);
        g_tewFgPacer.active = false;
        g_tewFgPacer.accum = 0.0;
      }
      tewFgReset(device.ptr());
      presenter->destroyResources();
    });"""),
         ("D3D11SwapChain::~D3D11SwapChain() {",
          """D3D11SwapChain::~D3D11SwapChain() {
    {
      std::lock_guard<std::mutex> lk(g_tewFgPacer.mu);
      g_tewFgPacer.active = false;
      g_tewFgPacer.accum = 0.0;
    }
    tew::unregisterPresentation(this);"""),
         ("    CloseHandle(m_frameLatencyEvent);",
          "    if (m_frameLatencyEvent)\n      CloseHandle(m_frameLatencyEvent);"),
         ("    m_presenter->setSyncInterval(SyncInterval);",
          """    m_presenter->setSyncInterval(SyncInterval);

    const int fgTarget = tew_get_fg_target ? tew_get_fg_target() : 0;
    if (fgTarget <= 0) {
      bool wasActive = false;
      {
        std::lock_guard<std::mutex> lk(g_tewFgPacer.mu);
        wasActive = g_tewFgPacer.active;
        g_tewFgPacer.active = false;
        g_tewFgPacer.accum = 0.0;
      }
      if (wasActive) {
        immediateContext->EmitCs([cDevice = m_device] (DxvkContext*) {
          // Prior frames can still reference the pipeline on the GPU.
          tewFgDiscardHistory(cDevice.ptr());
        });
      }
    } else {
      auto now = std::chrono::steady_clock::now();
      int extraFrames = 0;
      double nativeDtMs = 0.0;
      const double targetMs = 1000.0 / double(fgTarget);
      {
        std::lock_guard<std::mutex> lk(g_tewFgPacer.mu);
        if (g_tewFgPacer.active) {
          double rawDtMs = std::chrono::duration<double, std::milli>(now - g_tewFgPacer.lastReal).count();
          nativeDtMs = std::max(8.0, rawDtMs - g_tewFgPacer.lastSleepMs);
          if (rawDtMs > 8.0 && rawDtMs < 250.0) {
            // Cap at max 1 interpolated frame per real frame (2x output, low jello, never stalls native engine).
            double need = std::min(1.0, std::max(0.0, (nativeDtMs / targetMs) - 1.0));
            g_tewFgPacer.accum = std::clamp(g_tewFgPacer.accum + need, 0.0, 1.5);
            if (g_tewFgPacer.accum >= 0.80) {
              extraFrames = 1;
              g_tewFgPacer.accum -= 1.0;
            }
          } else {
            g_tewFgPacer.accum = 0.0;
          }
        }
        g_tewFgPacer.active = true;
        g_tewFgPacer.lastReal = now;
        g_tewFgPacer.lastSleepMs = 0.0;
      }
      if (extraFrames > 0) {
        // Only pace-sleep when engine has idle headroom (e.g. 30fps cap); avoid sleeping in GPU-bound scenes.
        const double paceMs = (nativeDtMs <= 36.0)
          ? std::min(targetMs * 0.72, nativeDtMs * 0.40)
          : 4.0;
        for (int k = 0; k < extraFrames; k++) {
          PresenterSync fgSync;
          Rc<DxvkImage> fgBackBuffer;
          VkResult fgStatus = m_presenter->acquireNextImage(fgSync, fgBackBuffer);
          if (fgStatus != VK_SUCCESS)
            break;
          m_frameId += 1;
          DxvkImageViewKey fgViewInfo = { };
          fgViewInfo.viewType   = VK_IMAGE_VIEW_TYPE_2D;
          fgViewInfo.usage      = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
          fgViewInfo.format     = fgBackBuffer->info().format;
          fgViewInfo.aspects    = VK_IMAGE_ASPECT_COLOR_BIT;
          fgViewInfo.mipIndex   = 0u;
          fgViewInfo.mipCount   = 1u;
          fgViewInfo.layerIndex = 0u;
          fgViewInfo.layerCount = 1u;
          const float blendT = 0.5f;
          immediateContext->EmitCs([
            cDevice     = m_device,
            cBlitter    = m_blitter,
            cBackBuffer = fgBackBuffer->createView(fgViewInfo),
            cSwapImage  = GetBackBufferView(),
            cColorSpace = m_colorSpace,
            cSync       = fgSync,
            cPresenter  = m_presenter,
            cFrameId    = m_frameId,
            cBlendT     = blendT
          ] (DxvkContext* ctx) {
            if (cSwapImage->image()->info().colorSpace != cColorSpace) {
              DxvkImageUsageInfo usage = { };
              usage.colorSpace = cColorSpace;
              ctx->ensureImageCompatibility(cSwapImage->image(), usage);
            }
            auto contextObjects = ctx->beginExternalRendering();
            auto generated = tewFgInterpolate(cDevice.ptr(), contextObjects, cSwapImage, cBlendT);
            // Both paths must apply the same gamma, output transfer, scaling and HUD.
            // An acquired WSI image must be filled even when history is unavailable.
            cBlitter->present(contextObjects, cBackBuffer, VkRect2D(),
              generated ? generated : cSwapImage, VkRect2D());
            ctx->synchronizeWsi(cSync);
            ctx->flushCommandList(nullptr, nullptr);
            cDevice->presentImage(cPresenter, nullptr, cFrameId, nullptr);
            if (generated && tew_observe_fg_present)
              tew_observe_fg_present();
          });
          immediateContext->FlushCsChunk();
          if (paceMs >= 2.0) {
            auto t0 = std::chrono::steady_clock::now();
            std::this_thread::sleep_for(std::chrono::microseconds(int64_t(paceMs * 1000.0)));
            double slept = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lk(g_tewFgPacer.mu);
            g_tewFgPacer.lastSleepMs += slept;
          }
        }
      }
    }"""),
         ("      cColorSpace     = m_colorSpace,",
          "      cColorSpace     = m_colorSpace,\n      cCaptureFg      = fgTarget > 0,"),
         ("""      cBlitter->present(contextObjects,
        cBackBuffer, VkRect2D(),
        cSwapImage, VkRect2D());""",
          """      cBlitter->present(contextObjects,
        cBackBuffer, VkRect2D(),
        cSwapImage, VkRect2D());

      if (cCaptureFg)
        tewFgCaptureFrame(cDevice.ptr(), contextObjects, cSwapImage);"""))
    edit("vulkan/vulkan_loader.cpp",
         ("static std::pair<HMODULE, PFN_vkGetInstanceProcAddr> loadVulkanLibrary() {",
          """extern "C" void* tew_load_custom_vulkan(void** outHandle) __attribute__((weak));

  static std::pair<HMODULE, PFN_vkGetInstanceProcAddr> loadVulkanLibrary() {
    if (tew_load_custom_vulkan) {
      void* customLib = nullptr;
      void* customProc = tew_load_custom_vulkan(&customLib);
      if (customProc) {
        Logger::info("Vulkan: Using custom imported Vulkan driver");
        return std::make_pair(reinterpret_cast<HMODULE>(customLib),
                              reinterpret_cast<PFN_vkGetInstanceProcAddr>(customProc));
      }
    }"""))

    edit("wsi/wsi_platform.cpp",
         ("static const WsiBootstrap *wsiBootstrap[] = {",
          "extern WsiBootstrap AndroidWSI;\n  static const WsiBootstrap *wsiBootstrap[] = {\n    &AndroidWSI,"),
         ('throw DxvkError("DXVK_WSI_DRIVER environment variable unset");', 'hint = "Android";'))
    shutil.copyfile(HERE/"android_driver.cpp", src/"wsi/android_driver.cpp")

    compiler = "dxbc/dxbc_compiler.cpp"
    text = (src/compiler).read_text(encoding="utf8")
    start = text.index("void DxbcCompiler::emitVectorAlu(")
    prefix = text[start:text.index("    switch (ins.op)", start)]
    ctor = "  DxbcCompiler::DxbcCompiler("
    process = "void DxbcCompiler::processInstruction(const DxbcShaderInstruction& ins) {"
    edit(compiler, (ctor, '#include "normalize.inc"\n'+ctor),
         ("m_analysis   (&analysis) {", "m_analysis   (&analysis) {\n    normalization = {};"),
         (process, process+"\n    normalization.observe(this, ins);"),
         # Keep the declared PS input width. Adreno 735 can lose an entire
         # submission when a vec4 producer feeds a narrowed fragment input.
         ("        DxbcRegMask used(0u);\n", ""),
         ("            used |= e.componentUsed;\n", ""),
         ("""        if (m_programInfo.type() == DxbcProgramType::PixelShader) {
          if ((used.raw() & mask.raw()) == used.raw())
            mask = used;
        }

""", ""),
         (prefix, prefix+"    normalization.lower(m_module, typeId, dst.type.ccount, src.data());\n"))

    # All five Present fragments finish here, after any HUD/cursor composition.
    edit("dxvk/shaders/dxvk_present_common.glsl",
         ("vec4 sc_rgb_to_output(vec4 color) {\n  if (c_gamma) {",
          """vec4 sc_rgb_to_output(vec4 color) {
  // Android game surface is opaque; guest back-buffer alpha must never leak to compositor/TaskSnapshot.
  color.a = 1.0;
  if (c_gamma) {"""))
    # Only the destination clear is opaque. The intermediate HUD must stay transparent.
    edit("dxvk/dxvk_swapchain_blitter.cpp",
         ('#include <dxvk_present_vert.h>', '#include <dxvk_present_vert.h>\n#include <tew_fg_frag.h>'),
         ("  DxvkSwapchainBlitter::~DxvkSwapchainBlitter() {",
          "  void tewFgReset(DxvkDevice* device);\n\n  DxvkSwapchainBlitter::~DxvkSwapchainBlitter() {\n    tewFgReset(m_device.ptr());"),
         ("""    if (srcRect.extent != dstRect.extent)
      attachmentInfo.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;""",
          """    if (srcRect.extent != dstRect.extent) {
      attachmentInfo.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
      attachmentInfo.clearValue.color.float32[3] = 1.0f;
    }"""),
         ("      default:\n        return true;\n    }\n  }\n\n}",
          "      default:\n        return true;\n    }\n  }\n\n#include <tew_fg_impl.inc>\n\n}"))

    for unit in ("adapter", "presenter"):
        header = '#include "dxvk_'+unit+'.h"'
        edit("dxvk/dxvk_"+unit+".cpp", (header, header+'\n#include "gfx_observer.h"'))
    device = "m_vki->vkCreateDevice(m_handle, &info, nullptr, &device);"
    edit("dxvk/dxvk_adapter.cpp", (device, device+"\n    tew::observeDevice(m_handle, info, vr);", 2))

    # Android may keep returning SUBOPTIMAL while SurfaceFlinger rotates
    # the unrotated buffer. Consume the signalled acquire semaphore. Let a
    # real resize, OUT_OF_DATE or SURFACE_LOST drive upstream recreation.
    acquire = "} while (m_acquireStatus == VK_TIMEOUT);"
    queue = "m_device->queues().graphics.queueHandle, &info);"
    create = "status = m_vkd->vkCreateSwapchainKHR(m_vkd->device(), &swapInfo, nullptr, &m_swapchain)"
    # Only the application thread may acquire. Never leave VK_TIMEOUT in
    # m_acquireStatus across suspension, or the next frame will recreate.
    prefetch = """    // On a successful present, try to acquire next image already, in
    // order to hide potential delays from the application thread.
    if (status == VK_SUCCESS) {
      PresenterSync& nextSync = m_semaphores.at(m_frameIndex);
      waitForSwapchainFence(nextSync);

      m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
        m_swapchain, std::numeric_limits<uint64_t>::max(),
        nextSync.acquire, VK_NULL_HANDLE, &m_imageIndex);
    }"""
    blocking = """      m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
        m_swapchain, std::numeric_limits<uint64_t>::max(),
        sync.acquire, VK_NULL_HANDLE, &m_imageIndex);"""
    edit("dxvk/dxvk_presenter.cpp",
         ('#include "dxvk_presenter.h"', '#include "dxvk_presenter.h"'+wsi+"""
namespace tew {
  void logSwapchainCreation(const VkSurfaceCapabilitiesKHR&, const VkSwapchainCreateInfoKHR&) noexcept;
}"""),
         # Pause can race an already admitted D3D11CreateDeviceAndSwapChain.
         # Only defer the initial surface if our driver explicitly suspended it.
         ("if (vr != VK_SUCCESS && vr != VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)",
          """if (vr != VK_SUCCESS && vr != VK_ERROR_NATIVE_WINDOW_IN_USE_KHR
       && !(vr == VK_ERROR_SURFACE_LOST_KHR && tew::isPresentationSuspended()))"""),
         (prefetch, "    m_acquireStatus = VK_NOT_READY;"),
         ("PresenterSync sync = m_semaphores.at(m_frameIndex);",
          "PresenterSync& sync = m_semaphores.at(m_frameIndex);", 2),
         (blocking, """      do {
        if (tew::isPresentationSuspended()) {
          m_acquireStatus = VK_NOT_READY;
          return VK_NOT_READY;
        }
        m_acquireStatus = m_vkd->vkAcquireNextImageKHR(m_vkd->device(),
          m_swapchain, 10000000ull, sync.acquire, VK_NULL_HANDLE, &m_imageIndex);
      } while (m_acquireStatus == VK_TIMEOUT);""", 2),
         (acquire, acquire+"""
      tew::observeAcquire(m_acquireStatus);
      if (m_acquireStatus == VK_SUBOPTIMAL_KHR)
        m_acquireStatus = VK_SUCCESS;""", 2),
         (queue, queue+"""
    tew::observePresent(status);
    if (status == VK_SUBOPTIMAL_KHR)
      status = VK_SUCCESS;"""),
         ("if (("+create+")) {", create+""";
    tew::logSwapchainCreation(androidCaps, swapInfo);
    tew::observeSwapchain(swapInfo, status);
    if (status != VK_SUCCESS) {"""),
         ("swapInfo.preTransform           = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;\n"
          "    swapInfo.compositeAlpha         = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;",
          """const auto& androidCaps = caps.surfaceCapabilities;
    swapInfo.preTransform = (androidCaps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR)
      ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : androidCaps.currentTransform;
    const auto alpha = androidCaps.supportedCompositeAlpha;
    if (!alpha) return VK_ERROR_INITIALIZATION_FAILED;
    swapInfo.compositeAlpha = VkCompositeAlphaFlagBitsKHR(alpha & -alpha);"""),
         # Track present semaphores by image even without present fences.
         ("    sync = m_semaphores.at(m_frameIndex);",
          "    sync = m_semaphores.at(m_frameIndex);\n    sync.present = m_semaphores.at(m_imageIndex).present;"),
         ("&currSync.present;", "&m_semaphores.at(m_imageIndex).present;"))
