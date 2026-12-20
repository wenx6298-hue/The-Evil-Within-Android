"""Build the Android DXVK archive and D3D11 ABI headers without game data."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
GFX = ROOT / "source/gfx"
PORT = GFX / "dxvk_v262"
sys.path[:0] = [str(PORT), str(GFX / "d3d11_bridge")]
import port
import v262

PIN = "9d6f54a1ade20d1d27dd421024717a636f3d8c68"


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify_checkout(up):
    def git(directory, *args):
        return subprocess.check_output(["git", "--no-optional-locks", "-C", directory, *args],
                                       text=True).strip()

    def verify(directory, expected):
        check(git(directory, "rev-parse", "HEAD") == expected, "Wrong revision at " + str(directory))
        check(not git(directory, "status", "--porcelain", "--ignore-submodules=none",
                      "--untracked-files=all"), "Dirty source tree at " + str(directory))

    verify(up, PIN)
    modules = re.findall(r"^160000 commit ([a-f0-9]{40})\t(.+)$", git(up, "ls-tree", "-r", "HEAD"), re.M)
    check(len(modules) == 4, "DXVK gitlink count")
    for sha, name in modules:
        verify(up / name, sha)


def inputs(src):
    for group in ("util", "vulkan", "spirv", "dxvk", "dxbc", "dxgi", "d3d11"):
        meson = (src / group / "meson.build").read_text(encoding="utf8")
        for name in re.findall(r"'([\w./_-]+\.(?:cpp|c|vert|frag|comp|geom))'", meson):
            if name not in ("dxvk_openxr.cpp", "dxvk_openvr.cpp"):
                yield (src / group / name).resolve()
    yield src / "wsi/wsi_platform.cpp"
    yield src / "wsi/android_driver.cpp"


def stage_host(work, gen):
    g = SimpleNamespace(BUILD=work, GEN=gen, ANDROID=ROOT / "source/android/g3_r",
                        VERSION_CODE=17, check=check,
                        file_hash=lambda p: hashlib.sha256(p.read_bytes()).hexdigest(),
                        put=lambda p, data: p.write_bytes(data))
    v262.stage(g, None)
    return g


def compile_shader(path, gen):
    spv = gen / (path.stem + ".spv")
    header = gen / (path.stem + ".h")
    args = ["glslangValidator", "--quiet", "--target-env", "vulkan1.3", path]
    subprocess.run([*args, "-o", spv], check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.3", spv], check=True)
    subprocess.run([*args, "--vn", path.stem, "-o", header], check=True)
    words = re.findall(r"0x[0-9a-fA-F]+", header.read_text())
    check(spv.read_bytes() == b"".join(struct.pack("<I", int(x, 16)) for x in words),
          "Header does not match " + path.name)


def build(up, work, jobs, shaders_only):
    verify_checkout(up)
    for tool in ("glslangValidator", "spirv-val"):
        check(shutil.which(tool), "Missing tool on PATH: " + tool)
    if not shaders_only:
        llvm = Path(os.environ["ANDROID_NDK_HOME"]) / "toolchains/llvm/prebuilt/windows-x86_64/bin"
        check((llvm / "clang++.exe").is_file(), "Need Windows NDK r30")
    check(shutil.disk_usage(ROOT).free >= 40 * 1024**3, "Less than 40 GiB free")
    check(work.is_relative_to(ROOT / "build") and not work.is_relative_to(up),
          "Use a fresh output folder inside build/ and outside DXVK")
    work.mkdir(parents=True, exist_ok=False)
    src, gen, obj = work / "src", work / "generated", work / "objects"
    gen.mkdir()
    shutil.copytree(up / "src", src)
    shutil.copyfile(up / "LICENSE", work / "LICENSE")
    port.patch(src)
    g = stage_host(work, gen)
    abi = v262.generate_abi(g, SimpleNamespace(UP=up))
    print("D3D11 ABI slots:", abi["slots"], flush=True)
    for name, values in [("version.h", {"VCS_TAG": "v2.6.2-tew1-android"}),
                         ("buildenv.h", {"BUILD_TARGET": "aarch64", "BUILD_COMPILER": "clang",
                                         "BUILD_COMPILER_VERSION": "21.0.0"})]:
        text = (up / (name + ".in")).read_text()
        for key, val in values.items():
            text = text.replace("@" + key + "@", val)
        (gen / name).write_bytes(text.encode())
    files = sorted(set(inputs(src)))
    units = [p for p in files if p.suffix in (".cpp", ".c")]
    shaders = [p for p in files if p not in units] + [PORT / "tew_fg_frag.frag"]
    check(len(units) == len({p.name for p in units}) == 151, "Unexpected unit count")
    check(len(shaders) == len({p.stem for p in shaders}) == 56, "Unexpected shader count")
    shutil.copyfile(PORT / "tew_fg_impl.inc", gen / "tew_fg_impl.inc")
    for shader in shaders:
        compile_shader(shader, gen)
    print("Validated", len(shaders), "Vulkan 1.3 shaders including frame generation", flush=True)
    if shaders_only:
        return
    obj.mkdir()
    inc = up / "include"
    includes = [work, gen, inc, inc / "vulkan/include", inc / "spirv/include", inc / "native",
                inc / "native/windows", inc / "native/directx", GFX / "dxvk_android"]

    def compile_unit(path):
        check(shutil.disk_usage(ROOT).free >= 40 * 1024**3, "Less than 40 GiB free")
        cpp = path.suffix == ".cpp"
        compiler = llvm / ("clang++.exe" if cpp else "clang.exe")
        target = obj / (path.name + ".o")
        subprocess.run([compiler, "--target=aarch64-linux-android29", "-O2", "-fPIC",
                        "-fvisibility=hidden", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off",
                        "-fno-fast-math", "-march=armv8.2-a+rcpc+lse", "-DVK_USE_PLATFORM_ANDROID_KHR",
                        "-DNOMINMAX", "-fno-crash-diagnostics", "-std=c++17" if cpp else "-std=gnu17",
                        "-DNDEBUG", "-Wno-deprecated-declarations", "-Wno-ignored-attributes",
                        "-ferror-limit=4", *(arg for p in includes for arg in ("-I", p)),
                        "-c", path, "-o", target], check=True, cwd=obj)
        return target

    with ThreadPoolExecutor(max_workers=jobs) as pool:
        objects = []
        for path in pool.map(compile_unit, units):
            objects.append(path)
            if len(objects) % 10 == 0:
                print("Compiled", len(objects), "of", len(units), flush=True)
    blitter = (obj / "dxvk_swapchain_blitter.cpp.o").read_bytes()
    check((gen / "tew_fg_frag.spv").read_bytes() in blitter, "FG shader missing from blitter")
    archive = work / "libdxvk_v262.a"
    subprocess.run([llvm / "llvm-ar.exe", "rcsD", archive, *objects], check=True)
    print("Built", archive, "from", len(objects), "objects")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dxvk", type=Path, help="DXVK v2.6.2 checkout with its submodules")
    parser.add_argument("--out", type=Path, default=ROOT / "build/renderer")
    parser.add_argument("--shaders-only", action="store_true")
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=1)
    args = parser.parse_args()
    build(args.dxvk.resolve(), args.out.resolve(), args.jobs, args.shaders_only)
