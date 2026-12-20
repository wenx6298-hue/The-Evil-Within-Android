"""Stage the Android host against the pinned v2.6.2 renderer."""
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "dxvk_v262"))
from port import replace
import generate


def stage(g, dx):
    bridge, android = g.BUILD/"bridge", g.BUILD/"android"
    shutil.copytree(HERE,bridge,dirs_exist_ok=g.VERSION_CODE==13)
    shutil.copytree(g.ANDROID,android,dirs_exist_ok=g.VERSION_CODE==13)
    java = android/"MainActivity.java"
    text = java.read_text(encoding="utf8")
    text = replace(text, """        // The guest executes some command lists more than once. DXVK 1.9's
        // default discards the recorded chunks on their first execution.
        File config = new File(getCacheDir(), "tew1-dxvk.conf");""",
                   '        File config = new File(getCacheDir(), "tew1-dxvk262.conf");')
    text = replace(text, 'String options = "d3d11.dcSingleUseMode = False\\n";', 'String options = "";')
    text = replace(text, 'Cannot configure DXVK command list replay', 'Cannot configure DXVK 2.6.2')
    g.put(java,text.encode())

    src = bridge/"bridge.cpp"
    text = src.read_text(encoding="utf8")
    text = replace(text, '#include "bridge.h"', '#define TEW_WSI_V262\n#include "bridge.h"')
    text = replace(text,'/gfx5-', '/gfx262-')
    text = replace(text,'    VkPhysicalDeviceProperties props{};',"""    VkPhysicalDeviceProperties props{};
    auto feature = static_cast<const VkBaseInStructure*>(info.pNext);
    for (; feature; feature=feature->pNext) {
        if (feature->sType!=VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) continue;
        auto f=reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(feature);
        __android_log_print(ANDROID_LOG_INFO,"TEW1_G3_R",
            "VK_CREATE %s dynamicRendering=%u synchronization2=%u maintenance4=%u",
            r==VK_SUCCESS?"VK_SUCCESS":"failure",f->dynamicRendering,f->synchronization2,f->maintenance4);
    }""")
    text = replace(text,'const VkDeviceCreateInfo&,VkResult r','const VkDeviceCreateInfo& info,VkResult r')
    text = replace(text,'driver=%#x rc=%d",','driver=%#x api=%u.%u.%u rc=%d",')
    text = replace(text,'props.driverVersion,int(r));','''props.driverVersion,
                        VK_API_VERSION_MAJOR(props.apiVersion),VK_API_VERSION_MINOR(props.apiVersion),
                        VK_API_VERSION_PATCH(props.apiVersion),int(r));''')
    text = replace(text, 'supported=%#x rc=%d', 'supported=%#x alpha=%#x allowed=%#x rc=%d')
    text = replace(text, 'caps.supportedTransforms,int(r)', 'caps.supportedTransforms,info.compositeAlpha,caps.supportedCompositeAlpha,int(r)')
    text = replace(text,'    if (r<0) __android_log_print(ANDROID_LOG_ERROR,"TEW1_G3_R","Acquire rc=%d",int(r));',
                   '''    if (r!=VK_SUCCESS || !presents.load())
        __android_log_print(r<0?ANDROID_LOG_ERROR:ANDROID_LOG_INFO,"TEW1_G3_R","VK_ACQUIRE rc=%d",int(r));''')
    text = replace(text, '    if (r==VK_SUCCESS) {\n        selectedGpu=gpu;',
                   '''    if (r==VK_SUCCESS) {
        // A failed path validation must not reuse another device's directory.
        setenv("DXVK_STATE_CACHE","0",1);
        unsetenv("DXVK_STATE_CACHE_PATH");
        selectedGpu=gpu;''')
    text = replace(text, '#include "gfx_types.inc"', '''#include "gfx_types.inc"
static_assert(sizeof(GfxCall)==464 && offsetof(GfxCall,result)==152 && offsetof(GfxCall,error)==160);
static_assert(sizeof(D3D11_DEPTH_STENCIL_DESC)==52 && sizeof(D3D11_RASTERIZER_DESC)==40);
static_assert(sizeof(D3D11_SAMPLER_DESC)==52 && sizeof(D3D11_RECT)==16);
static_assert(sizeof(D3D11_RENDER_TARGET_VIEW_DESC)==20 && sizeof(D3D11_UNORDERED_ACCESS_VIEW_DESC)==20);
static_assert(sizeof(D3D11_DEPTH_STENCIL_VIEW_DESC)==24 && sizeof(D3D11_TEXTURE1D_DESC)==32);
static_assert(sizeof(D3D11_QUERY_DESC)==8 && sizeof(D3D11_COUNTER_DESC)==8);
static_assert(sizeof(D3D11_SO_DECLARATION_ENTRY)==24 && sizeof(DXGI_MODE_DESC)==28);
static_assert(sizeof(DXGI_FRAME_STATISTICS)==32 && sizeof(DXGI_SURFACE_DESC)==20);
static_assert(sizeof(DXGI_MAPPED_RECT)==16 && offsetof(DXGI_MAPPED_RECT,pBits)==8);
// Adapter and output descriptions are explicitly converted from host WCHAR to UTF-16.
static_assert(sizeof(DXGI_OUTPUT_DESC)==160 && sizeof(DXGI_ADAPTER_DESC)==560);
static_assert(sizeof(DXGI_ADAPTER_DESC1)==568 && offsetof(DXGI_ADAPTER_DESC1,Flags)==560);''')
    g.put(src,text.encode())
    g.GFX,g.ANDROID = bridge,android
    return {p.name:g.file_hash(p) for p in (java,src,bridge/"loading.inc",bridge/"generate.py",bridge/"probe.cpp")}


def generate_abi(g, dx):
    data = generate.generate(dx.UP,g.GEN)
    # Compare every declaration and guest dispatch body, then independently
    # check Clang's virtual member offsets on the target (including inheritance).
    for name,sha in [("gfx_types.inc","643afb348275cc3451ae695450f299c62389b45faea467996a0b77d037d67f93"),
                     ("gfx_thunks.inc","3c0d9ce2c45776395379124d6379753a0f082c0ebc80309e748f2509b5471fc7")]:
        g.check(g.file_hash(g.GEN/name)==sha,"ABI drift "+name)
    classes = generate.parse(dx.UP)
    def chain(name):
        base,methods = classes[name]
        return (chain(base) if base else [])+[method for _,method,_ in methods]
    def pointer(kind,method):
        expr = f"&{kind}::{method}"
        if method=="QueryInterface":  # Native headers also have a template overload.
            return f"static_cast<HRESULT ({kind}::*)(REFIID, void**)>({expr})"
        return expr
    checks = [f"slot({pointer(kind,method)},{i});" for kind in classes for i,method in enumerate(chain(kind))]
    g.check(len(checks)==data["slots"]==568,"Unexpected bridge ABI")
    g.put(g.GEN/"slot_checks.inc",("\n".join(checks)+"\n").encode())
    return data
