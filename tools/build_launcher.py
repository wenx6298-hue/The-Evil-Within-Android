"""Build the standalone ARM64 importer. Use the pinned offline compiler from dev.17."""
from io import BytesIO
import argparse
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZipFile, ZipInfo, ZIP_DEFLATED

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_renderer import stage_host, check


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
            item.compress_type = ZIP_DEFLATED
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


APK_SHA = "3c5fc3545a8a6a669f5e961a2610bd8409f3a4cc0b55d55a0b09788afaf4e72c"
KIT_SHA = "5a43d29740ed115dafc219369a3f731dea797116289fbbe7aeee3780c32391ba"
MOBILE = ROOT / "source/mobile_aot"
DECODER = ROOT / "third_party/libbink2"
SCRIPTS = ("mobile", "mobile_pe", "fh3", "r_catalog", "r_emit", "r_host", "recomp_driver")


def compiler(data, tmp, rebuild_decoder):
    """Only replace named source modules and, optionally, decoder objects."""
    check(hashlib.sha256(data).hexdigest() == KIT_SHA, "Wrong compiler bundle")
    changes = {}
    with ZipFile(BytesIO(data)) as src:
        for name in SCRIPTS:
            path = "py/" + name + ".py"
            script = (MOBILE / (name + ".py")).read_bytes().replace(b"\r\n", b"\n")
            compile(script, path, "exec")
            if src.read(path).replace(b"\r\n", b"\n").rstrip(b"\n") != script.rstrip(b"\n"):
                changes[path] = script
        if rebuild_decoder:
            # Keep libbink2 in separate objects. LLD links them on the phone.
            clang = Path(os.environ["ANDROID_NDK_HOME"]) / "toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
            flags = (DECODER / "android-flags.txt").read_text(encoding="utf8").splitlines()
            objects = [n for n in src.namelist() if n.startswith("link/bink2") and n.endswith(".c.o")]
            check(len(objects) == 11, "Unexpected libbink2 layout")
            for entry in objects:
                obj = tmp / Path(entry).name
                source = DECODER / "src" / obj.stem
                run(clang, *flags, "-I", DECODER / "src", "-c", source, "-o", obj)
                if obj.read_bytes() != src.read(entry):
                    changes[entry] = obj.read_bytes()
        if not changes:
            return data
        print("Repacking compiler with", sorted(changes))
        buf = BytesIO()
        with ZipFile(buf, "w") as dst:
            for entry in src.infolist():
                name = entry.filename
                raw = changes[name] if name in changes else src.read(entry)
                dst.writestr(entry, raw, compress_type=ZIP_DEFLATED, compresslevel=3)
        return buf.getvalue()


def launcher(tmp, output, args):
    android = stage_host(tmp, tmp / "generated").ANDROID
    manifest = (android / "AndroidManifest.xml").read_text(encoding="utf8")
    check('package="com.tew1.recomp.launcher"' in manifest and 'android:debuggable="false"' in manifest
          and 'android:extractNativeLibs="true"' in manifest, "Need dev.17 standalone manifest")
    # No classes, manifest, resources, import catalog or signatures from the bootstrap APK.
    blob = args.dev17_apk.read_bytes()
    check(hashlib.sha256(blob).hexdigest() == APK_SHA, "Use the original dev.17 release APK")
    with ZipFile(BytesIO(blob)) as src:
        entries = {name: src.read(name) for name in src.namelist()
                   if name.startswith(("assets/LICENSES/", "lib/arm64-v8a/"))}
        kit = compiler(src.read("assets/compiler.zip"), tmp, args.rebuild_decoder)
    digest = hashlib.sha256(kit).hexdigest()
    java = android / "MobileAot.java"
    code = java.read_text(encoding="utf8")
    check(code.count(KIT_SHA) == 1, "Review MobileAot compiler key")
    java.write_text(code.replace(KIT_SHA, digest), encoding="utf8", newline="\n")
    entries["assets/compiler.zip"] = kit
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
        entries["assets/" + name] = (ROOT / name).read_bytes()
    if args.native_dir:
        for key in entries:
            if key.startswith("lib/arm64-v8a/") and not key.endswith("/libtew1_vkhook.so"):
                entries[key] = (args.native_dir / Path(key).name).read_bytes()
    print("Compiler SHA-256", digest)
    package(android, tmp, entries, output, args.keystore, args.alias, "TEW1_SIGNING_PASSWORD")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dev17-apk", required=True, type=Path, help="Original signed dev.17 standalone APK")
    p.add_argument("--rebuild-decoder", action="store_true", help="Rebuild the LGPL decoder using NDK r30")
    p.add_argument("--native-dir", type=Path, help="Optional output directory from compile_native.py")
    p.add_argument("--keystore", type=Path, help="Optional local signing keystore. Default is unsigned.")
    p.add_argument("--alias", default="launcher")
    p.add_argument("--out", type=Path)
    args = p.parse_args()
    output = args.out or ROOT / "build" / ("TEW-Launcher.apk" if args.keystore else "TEW-Launcher-unsigned.apk")
    check(not output.exists(), "Choose a new destination using --out")
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as tmp:
        launcher(Path(tmp), output, args)
