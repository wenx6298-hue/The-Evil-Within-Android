"""Build the standalone ARM64 importer. Only the Vulkan helper may enter lib/."""
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZipFile, ZipInfo, ZIP_STORED

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_renderer import PORT, stage_host, check


def run(*args):
    subprocess.run(args, check=True)


def package(android, tmp, entries, output, key, alias, password_env):
    sdk = Path(os.environ["ANDROID_HOME"])
    jdk = Path(os.environ["JAVA_HOME"]) / "bin"
    tools = sdk / "build-tools" / os.getenv("ANDROID_BUILD_TOOLS", "37.0.0")
    platform = sdk / "platforms" / os.getenv("ANDROID_PLATFORM", "android-37.0") / "android.jar"
    aapt = tools / "aapt2.exe"
    java = [jdk / "java.exe", "-XX:-UsePerfData", "-Duser.home=" + str(tmp), "-jar"]
    sign = [*java, tools / "lib/apksigner.jar"]
    raw, aligned, signed = (tmp / (name + ".apk") for name in ("raw", "aligned", "signed"))
    classes, dex = tmp / "classes", tmp / "dex"
    classes.mkdir()
    dex.mkdir()
    run(aapt, "compile", "--dir", android / "res", "-o", tmp / "res.zip")
    run(aapt, "link", "-I", platform, "--manifest", android / "AndroidManifest.xml",
        "-o", raw, tmp / "res.zip")
    run(jdk / "javac.exe", "-J-XX:-UsePerfData", "-J-Duser.home=" + str(tmp), "-encoding", "UTF-8",
        "--release", "8", "-classpath", platform, "-g:none", "-d", classes, *sorted(android.glob("*.java")))
    run(*java[:-1], "-cp", tools / "lib/d8.jar", "com.android.tools.r8.D8",
        "--release", "--min-api", "29", "--lib", platform,
        "--output", dex, *sorted(classes.rglob("*.class")))
    entries = {**entries, "classes.dex": (dex / "classes.dex").read_bytes(),
               "assets/gog-files.tsv": (android / "assets/gog-files.tsv").read_bytes()}
    with ZipFile(raw, "a") as arc:
        for name, data in entries.items():
            item = ZipInfo(name, (2000, 1, 1, 0, 0, 0))
            item.compress_type = ZIP_STORED
            arc.writestr(item, data)
    run(tools / "zipalign.exe", "-P", "16", "4", raw, aligned)
    if key:
        check(password_env in os.environ, "Set " + password_env + " for signing")
        run(*sign, "sign", "--ks", key, "--ks-key-alias", alias, "--ks-pass", "env:" + password_env,
            "--key-pass", "env:" + password_env, "--v4-signing-enabled", "false", "--out", signed, aligned)
        run(*sign, "verify", "--verbose", "--print-certs", signed)
    else:
        signed = aligned
    run(tools / "zipalign.exe", "-c", "-P", "16", "4", signed)
    with ZipFile(signed) as apk:
        check(len(apk.namelist()) == len(set(apk.namelist())) and apk.testzip() is None, "Archive error")
        for name, expected in entries.items():
            check(apk.read(name) == expected, "Payload mismatch: " + name)
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("xb") as dst:
        dst.write(signed.read_bytes())
    print(output, "SHA-256", hashlib.sha256(output.read_bytes()).hexdigest())


def launcher(tmp, output, key, alias):
    android = stage_host(tmp, tmp / "generated").ANDROID
    manifest = (android / "AndroidManifest.xml").read_text(encoding="utf8")
    check('package="com.tew1.recomp.launcher"' in manifest and 'android:debuggable="false"' in manifest,
          "Need standalone manifest")
    llvm = Path(os.environ["ANDROID_NDK_HOME"]) / "toolchains/llvm/prebuilt/windows-x86_64/bin"
    hook = tmp / "libtew1_vkhook.so"
    run(llvm / "clang.exe", "--target=aarch64-linux-android29", "-O2", "-fPIC", "-shared",
        "-mno-outline-atomics", "-Wl,-z,max-page-size=16384,-soname,libtew1_vkhook.so",
        "-Wl,--version-script=" + str(PORT / "vk_hook.map"), PORT / "vk_hook.c",
        "-llog", "-ldl", "-o", tmp / "hook.so")
    run(llvm / "llvm-strip.exe", "--strip-all", tmp / "hook.so", "-o", hook)
    entries = {"lib/arm64-v8a/libtew1_vkhook.so": hook.read_bytes(),
               "assets/LICENSE": (ROOT / "LICENSE").read_bytes(),
               "assets/THIRD_PARTY_NOTICES.md": (ROOT / "THIRD_PARTY_NOTICES.md").read_bytes()}
    entries.update({"assets/LICENSES/" + p.name: p.read_bytes() for p in sorted((ROOT / "LICENSES").glob("*.txt"))})
    package(android, tmp, entries, output, key, alias, "TEW1_SIGNING_PASSWORD")
    with ZipFile(output) as apk:
        check([n for n in apk.namelist() if n.startswith("lib/")] == ["lib/arm64-v8a/libtew1_vkhook.so"],
              "Unexpected native code")
        check(not any(n.lower().endswith((".exe", ".dll", ".pages", ".bk2", ".streamed", ".tangoresource"))
                      for n in apk.namelist()), "Unexpected game files")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--keystore", type=Path, help="Optional local signing keystore. Default is unsigned.")
    p.add_argument("--alias", default="launcher")
    p.add_argument("--out", type=Path)
    args = p.parse_args()
    output = args.out or ROOT / "build" / ("TEW-Launcher.apk" if args.keystore else "TEW-Launcher-unsigned.apk")
    check(not output.exists(), "Choose a new destination using --out")
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as tmp:
        launcher(Path(tmp), output, args.keystore, args.alias)
