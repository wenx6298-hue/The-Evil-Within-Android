"""Compile the dev.15 Android UI in a temporary directory. No signing or device access."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_renderer import stage_host, check


def main():
    sdk = Path(os.environ["ANDROID_HOME"])
    jdk = Path(os.environ["JAVA_HOME"])
    aapt = sdk / "build-tools" / os.getenv("ANDROID_BUILD_TOOLS", "37.0.0") / "aapt2.exe"
    jar = sdk / "platforms" / os.getenv("ANDROID_PLATFORM", "android-37.0") / "android.jar"
    javac = jdk / "bin/javac.exe"
    for tool in (jar, aapt, javac):
        check(tool.is_file(), f"Missing {tool}")
    (ROOT / "build").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=ROOT / "build") as work:
        tmp = Path(work)
        android = stage_host(tmp, tmp / "generated").ANDROID
        resources = tmp / "resources.zip"
        subprocess.run([aapt, "compile", "--dir", android / "res", "-o", resources], check=True)
        subprocess.run([aapt, "link", "-I", jar, "--manifest", android / "AndroidManifest.xml",
                        "-o", tmp / "resources.ap_", resources], check=True)
        sources = sorted(android.glob("*.java"))
        subprocess.run([javac, "-J-XX:-UsePerfData", "-J-Duser.home=" + str(tmp),
                        "-encoding", "UTF-8", "--release", "8",
                        "-classpath", jar, "-g:none", "-d", tmp, *sources], check=True)
        main_class = tmp / "com/tew1/recomp/tew1/MainActivity.class"
        check(main_class.is_file(), "Missing MainActivity")
        for text in ("帧生成（实验型）", "Frame Gen (Experimental)"):
            check(text in (android / "MainActivity.java").read_text(encoding="utf8"),
                  "Missing experimental frame generation label: " + text)
        print("PASS: Android resources, manifest, %d Java files and both FG labels" % len(sources))


if __name__ == "__main__":
    main()
