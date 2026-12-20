"""Project-local Windows build environment and measured resource limits for Route R."""
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import threading
import time

ROOT = Path(__file__).resolve().parents[2]
FW = ROOT / "upstream/Recomp-Framework"
INCLUDE = FW / "win64/runtime"
RUNTIME = ROOT / "source/runtime"
PY = Path(sys.executable)
GIT = Path(shutil.which("git") or "git.exe")
NDK = Path(os.environ.get("ANDROID_NDK_HOME", ROOT / "toolchains/ndk")).resolve()
LLVM = NDK / "toolchains/llvm/prebuilt/windows-x86_64/bin"
GAME = Path(os.environ.get("TEW1_GAME_DIR", ROOT / "game")).absolute() / "EvilWithin.exe"
REV = "6ed4f200b54deb00b8692beedc84c22438deb922"
GIB = 1024**3
MIB = 1024**2
FLAGS = ["--target=aarch64-linux-android29", "-std=gnu17", "-fPIC", "-fvisibility=hidden",
         "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off", "-fno-fast-math",
         "-Werror=implicit-function-declaration", "-Werror=return-type", "-DRT_TSO=1",
         "-Wno-parentheses-equality", "-fno-color-diagnostics", "-ferror-limit=0", "-fno-crash-diagnostics"]


def check(ok, why):
    if not ok:
        raise RuntimeError(why)


def waterline():
    free = shutil.disk_usage(ROOT).free
    check(free >= 40 * GIB, "Stop: project disk free space below 40 GiB")
    return free


def directory(path):
    waterline()
    check(ROOT in path.parents and path.resolve() == path, f"Invalid output: {path}")
    path.mkdir(exist_ok=True, parents=True)
    return path


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_hash(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def encode(obj):
    return (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode()


def put(path, data):
    waterline()
    check(ROOT in path.parents and path.resolve() == path, "Output redirection")
    tmp = path.with_name(path.name + f".{os.getpid()}.tmp")
    check(tmp.resolve() == tmp, "Temporary output redirection")
    tmp.write_bytes(data)
    tmp.replace(path)


def save(path, obj):
    put(path, encode(obj))


def load(path):
    return json.loads(path.read_bytes())


def setup(profile):
    check((RUNTIME / "r_static.h").is_file() and sys.platform == "win32" and
          Path(sys.executable) == PY and sys.flags.isolated and sys.dont_write_bytecode,
          "Use Windows CPython -I -B in this project")
    check(profile in ("g2_r", "tew1_exe"), "Unknown R target")
    tmp = str(directory(ROOT / "build" / profile / "tmp"))
    os.environ.update(TEMP=tmp, TMP=tmp, TMPDIR=tmp, ANDROID_NDK=str(NDK),
                      CLANG_MODULE_CACHE_PATH=tmp, PYTHONDONTWRITEBYTECODE="1")
    check("30.0.16248370" in (NDK / "source.properties").read_text(), "NDK pin")
    version = subprocess.check_output([LLVM / "clang.exe", "--version"], text=True).splitlines()[0]
    check("21.0.0" in version, version)
    git = [GIT, "--no-optional-locks", "-C", FW]
    check(subprocess.check_output([*git, "rev-parse", "HEAD"], text=True).strip() == REV, "Framework pin")
    check(not subprocess.check_output([*git, "status", "--porcelain", "--", "win64/tools",
                                       "win64/runtime", "tools/ir"]), "Dirty upstream inputs")
    return version


# Win64 native structures. A private job covers the driver and every spawned
# worker, compiler and linker. Never enumerate or terminate unrelated tasks.
U32, U64, P = ct.c_uint32, ct.c_uint64, ct.c_void_p
kernel = ct.WinDLL("kernel32", use_last_error=True)


def api(name, result, *args):
    fn = getattr(kernel, name)
    fn.argtypes, fn.restype = args, result
    return fn


def checked(ok):
    if not ok:
        raise ct.WinError(ct.get_last_error())
    return ok


class Memory(ct.Structure):
    _fields_ = [("length", U32), ("load", U32), ("total", U64), ("avail", U64), ("rest", U64 * 5)]


class Limits(ct.Structure):
    _fields_ = [("user", U64), ("job", U64), ("flags", U32), ("min", U64), ("max", U64),
                ("active", U32), ("affinity", U64), ("priority", U32), ("schedule", U32),
                ("io", U64 * 6), ("proc_limit", U64), ("job_limit", U64),
                ("peak_process", U64), ("peak_job", U64)]


class Members(ct.Structure):
    _fields_ = [("assigned", U32), ("count", U32), ("pids", U64 * 128)]


class Counters(ct.Structure):
    _fields_ = [("size", U32), ("faults", U32), ("peak_ws", U64), ("ws", U64), ("rest", U64 * 7)]


status = api("GlobalMemoryStatusEx", ct.c_int, P)
query = api("QueryInformationJobObject", ct.c_int, P, U32, P, U32, P)
close = api("CloseHandle", ct.c_int, P)
open_process = api("OpenProcess", P, U32, ct.c_int, U32)
process_memory = api("K32GetProcessMemoryInfo", ct.c_int, P, P, U32)


def ram():
    m = Memory(length=ct.sizeof(Memory))
    checked(status(ct.byref(m)))
    return m.total, m.avail


def capacity(cost_mib, requested):
    total, avail = ram()
    # Leave a reserve even if other apps already consume the budget. Never
    # start a build at critical available RAM, even with just one worker.
    reserve = max(1900 * MIB, total - 11600 * MIB)
    if avail < 1100 * MIB + cost_mib * MIB:
        return 0
    return min(requested, max(1, (avail - reserve) // (cost_mib * MIB)))


class Monitor:
    def __init__(self, log):
        check(ct.sizeof(Limits) == 144 and ct.sizeof(Memory) == 64, "Win64 structures")
        self.job = checked(api("CreateJobObjectW", P, P, P)(None, None))
        # JOB_OBJECT_LIMIT_JOB_MEMORY. Keep the whole build under 3.5 GiB of
        # private committed memory, independently of queue admission.
        limits = Limits(flags=0x200, job_limit=3584 * MIB)
        checked(api("SetInformationJobObject", ct.c_int, P, U32, P, U32)(
            self.job, 9, ct.byref(limits), ct.sizeof(limits)))
        checked(api("AssignProcessToJobObject", ct.c_int, P, P)(self.job, P(-1)))
        self.log = log
        self.start = time.monotonic()
        total, available = ram()
        self.data = dict(host_total=total, host_used_start=total-available, disk_min=waterline(),
                         host_used_max=0, build_ws_max=0, job_commit_limit=limits.job_limit,
                         sample_seconds=0.25, samples=0, phases={})
        self.phase = "setup"
        self.stop = threading.Event()
        self.sample()
        self.thread = threading.Thread(target=self.watch, daemon=True)
        self.thread.start()

    def sample(self):
        free = waterline()
        total, avail = ram()
        members, limits = Members(), Limits()
        for kind, obj in [(3, members), (9, limits)]:
            checked(query(self.job, kind, ct.byref(obj), ct.sizeof(obj), None))
        ws = 0
        for pid in members.pids[:members.count]:
            proc = open_process(0x0410, 0, pid)
            if proc:
                counters = Counters(size=ct.sizeof(Counters))
                if process_memory(proc, ct.byref(counters), ct.sizeof(counters)):
                    ws += counters.ws
                close(proc)
        d = self.data
        d["disk_min"] = min(d["disk_min"], free)
        d["peak_job_commit"] = limits.peak_job
        d["peak_process_commit"] = limits.peak_process
        d["samples"] += 1
        phase = self.phase
        p = d["phases"].setdefault(phase, dict(build_ws_max=0, host_used_max=0, processes_max=0))
        p["processes_max"] = max(p["processes_max"], members.count)
        for item in (p, d):
            item["build_ws_max"] = max(item["build_ws_max"], ws)
            item["host_used_max"] = max(item["host_used_max"], total-avail)
        if d["samples"] % 20 == 1:
            save(self.log, dict(**d, active=phase, seconds=round(time.monotonic()-self.start, 3)))

    def watch(self):
        while not self.stop.wait(0.25):
            try:
                self.sample()
            except BaseException as err:
                print("Aborting this build job:", err, file=sys.stderr, flush=True)
                api("TerminateJobObject", ct.c_int, P, U32)(self.job, 7)
                os._exit(7)

    def finish(self):
        self.stop.set()
        self.thread.join()
        self.sample()
        self.data["seconds"] = round(time.monotonic()-self.start, 3)
        save(self.log, self.data)
        return self.data
