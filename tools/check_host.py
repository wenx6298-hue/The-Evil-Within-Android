"""Compile the handwritten Android host without a game EXE. Does not link a game."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_renderer import GFX, PORT, check, verify_checkout
import keyboard
import nls
from probe_shader import compile_request

RUNTIME = ROOT / "source/runtime"
WIN = RUNTIME / "win64"
FRAMEWORK = "6ed4f200b54deb00b8692beedc84c22438deb922"
BINK_SOURCE = "763dd70df46747861205965f29d14180a62a9b0e42132e1b7a90ec4030258055"


def local_headers(gen):
    g = SimpleNamespace(GEN=gen, check=check, put=lambda p, data: p.write_bytes(data),
                        digest=lambda data: hashlib.sha256(data).hexdigest())
    nls.generate(g)
    keyboard.generate(g)
    # Compile-only fixtures. Real FH3 entries and the game's shader cache are private inputs.
    (gen / "fh3_size.inc").write_text("#define FH3_ADDITIONS 0u\n")
    (gen / "fh3_additions.inc").write_text("static const RStaticEntry fh3_additions[] = {};\n")
    (gen / "shader_cache.inc").write_text("static const Shader shader_cache[]={{0}};\n")
    bindings = {}
    for path in sorted(WIN.glob("*.c")):
        for dll, sym in re.findall(r"^W_API\((\w+),\s*(\w+)\)", path.read_text(encoding="utf8"), re.M):
            key = (dll, re.sub("^ord([0-9]+)$", r"#\1", sym))
            check(key not in bindings, "Duplicate binding " + str(key))
            bindings[key] = "w_" + dll + "_" + sym
    lines = ["void " + fn + "(CPU *);" for fn in sorted(bindings.values())]
    lines.append("static const RHostBinding win_imports[] = {")
    for (dll, sym), fn in sorted(bindings.items()):
        lines.append(f'    {{"{dll}.dll", "{sym}", {fn}}},')
    lines.append("};\n")
    (gen / "win_imports.inc").write_bytes("\n".join(lines).encode())
    triangles = (GFX / "dxvk_android/triangles.hlsl").read_bytes()
    shaders = []
    for kind in ("vs", "ps"):
        job = bytes(8) + (kind + "Main\0" + kind + "_5_0\0\0").encode() + triangles
        values = ",".join(map(str, compile_request(job)))
        shaders.append(f"alignas(4) static const unsigned char {kind}DXBC[]={{" + values + "};\n")
    (gen / "test_dxbc.h").write_bytes("".join(shaders).encode())
    print("Host bindings:", len(bindings), flush=True)


def check_host(up, fw, bink, renderer, tmp):
    verify_checkout(up)
    rev = subprocess.check_output(["git", "-C", fw, "rev-parse", "HEAD"], text=True).strip()
    check(rev == FRAMEWORK, "Wrong Recomp-Framework revision")
    check((renderer / "generated/slot_checks.inc").is_file(), "Run build_renderer.py first")
    llvm = Path(os.environ["ANDROID_NDK_HOME"]) / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    clang, clangpp = llvm / "clang.exe", llvm / "clang++.exe"
    target = ["--target=aarch64-linux-android29", "-fPIC", "-march=armv8.2-a+rcpc+lse"]
    flags = [*target, "-O2", "-fvisibility=hidden", "-fno-strict-aliasing", "-fwrapv",
             "-ffp-contract=off", "-fno-fast-math", "-fno-crash-diagnostics"]
    bridge, android = renderer / "bridge", renderer / "android"
    local_headers(tmp)

    def includes(*folders):
        return [a for directory in folders for a in ("-I", directory)]

    def compile_unit(compiler, opts, path):
        check(shutil.disk_usage(ROOT).free >= 40 * 1024**3, "Less than 40 GiB free")
        obj = tmp / (path.name + ".o")
        subprocess.run([compiler, *opts, "-c", path, "-o", obj], cwd=tmp, check=True)
        return obj

    cflags = [*flags, "-std=gnu17", "-DRT_TSO=1", "-DRT_RELAX_FP", "-DR_MULTI=1", "-DR_G3=1",
              "-DR_HLE=1", "-mno-outline-atomics", "-Werror=implicit-function-declaration",
              "-Werror=return-type", "-Wno-parentheses-equality",
              *includes(tmp, RUNTIME, fw / "win64/runtime", WIN, bridge, bink / "src")]
    sources = sorted([*RUNTIME.glob("*.c"), *WIN.glob("*.c"), *android.glob("*.c")])
    for path in sources:
        compile_unit(clang, cflags, path)
    compile_unit(clang, target, WIN / "stack.S")
    print("Compiled", len(sources), "C units and stack.S", flush=True)
    inc = up / "include"
    cppflags = [*flags, "-std=c++17", "-DVK_USE_PLATFORM_ANDROID_KHR", "-DNOMINMAX",
                "-Wno-deprecated-declarations", "-Wno-ignored-attributes", "-Wno-extern-c-compat",
                *includes(tmp, renderer / "generated", bridge, renderer, inc, inc / "vulkan/include",
                          inc / "spirv/include", inc / "native", inc / "native/windows",
                          inc / "native/directx", GFX / "dxvk_android")]
    for path in sorted(bridge.glob("*.cpp")):
        compile_unit(clangpp, cppflags, path)
    slot_obj = compile_unit(clangpp, cppflags, ROOT / "tests/check_slots.cpp")
    dis = subprocess.check_output([llvm / "llvm-objdump.exe", "-d", "--no-show-raw-insn",
                                   "--disassemble-symbols=check_slots", slot_obj], text=True)
    check(re.search(r"<check_slots>:\s+0:\s+mov\s+w0, wzr\s+4:\s+ret\s*$", dis),
          "Unexpected ARM64 slot representation")
    print("Verified D3D11 bridge and ARM64 slot offsets", flush=True)
    subprocess.run([clang, *flags, "-shared", "-mno-outline-atomics",
                    "-Wl,-z,max-page-size=16384,-soname,libtew1_vkhook.so",
                    "-Wl,--version-script=" + str(PORT / "vk_hook.map"), PORT / "vk_hook.c",
                    "-llog", "-ldl", "-o", tmp / "libtew1_vkhook.so"], check=True)
    # KB2i interleaves signs using the standard 8-bit band quantization.
    # This is a local modification to LGPL-2.1 libbink2, made only in the temporary directory.
    raw = (bink / "src/bink2.c").read_bytes()
    check(hashlib.sha256(raw.replace(b"\r\n", b"\n")).hexdigest() == BINK_SOURCE,
          "Unexpected libbink2 source")
    old = b"(desc[3] & 0x10) ? 1 : 0, 1,"
    check(raw.count(old) == 1, "Audio format patch mismatch")
    (tmp / "bink2.c").write_bytes(raw.replace(old, old[:-2] + b"0,"))
    for name in ("bink2", "bink2_audio", "bink2_bits", "bink2_dsp", "bink2_dsp_neon",
                 "bink2_filter", "bink2_tables", "bink2_thread", "bink2_video",
                 "bink2_video_new", "bink2_video_old"):
        src = tmp if name == "bink2" else bink / "src"
        compile_unit(clang, [*flags, "-std=c99", "-fsigned-char", "-fno-math-errno",
                             "-fno-signed-zeros", "-mno-outline-atomics", "-I", bink / "src"],
                     src / (name + ".c"))
    print("PASS: host compilation, Vulkan loader and libbink2. No game library linked.")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dxvk", type=Path, default=ROOT / "upstream/dxvk")
    p.add_argument("--framework", type=Path, default=ROOT / "upstream/Recomp-Framework")
    p.add_argument("--bink", type=Path, default=ROOT / "upstream/libbink2")
    p.add_argument("--renderer", type=Path, default=ROOT / "build/renderer")
    args = p.parse_args()
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as work:
        check_host(args.dxvk.resolve(), args.framework.resolve(), args.bink.resolve(),
                   args.renderer.resolve(), Path(work))
