"""Manifest-only NDK compilation, incremental object cache and range audit."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor, wait, FIRST_COMPLETED
from pathlib import Path
import re
import subprocess
import time

from elftools.elf.elffile import ELFFile
from r_host import (FLAGS, INCLUDE, LLVM, MIB, RUNTIME, capacity, check, digest, directory,
                    encode, file_hash, load, put, ram, save, waterline)


def elf_info(path, linked=False):
    with path.open("rb") as stream:
        elf = ELFFile(stream)
        check(elf["e_machine"] == "EM_AARCH64" and elf.little_endian and elf.elfclass == 64 and
              elf["e_type"] == ("ET_DYN" if linked else "ET_REL"), f"Invalid AArch64 ELF {path}")
        text = sum(s["sh_size"] for s in elf.iter_sections() if s.name == ".text" or s.name.startswith(".text."))
        result = dict(text=text, bytes=path.stat().st_size, sha256=file_hash(path))
        if linked:
            loads = [s for s in elf.iter_segments() if s["p_type"] == "PT_LOAD"]
            check(loads and all(s["p_align"] >= 16384 and
                                (s["p_offset"] - s["p_vaddr"]) % 16384 == 0 and
                                s["p_flags"] & 3 != 3 for s in loads), "Unaligned or W+X ELF segment")
            symbols = elf.get_section_by_name(".dynsym")
            result["undefined"] = sorted(s.name for s in symbols.iter_symbols() if s.name and
                                         s["st_shndx"] == "SHN_UNDEF")
            result["load_alignments"] = [s["p_align"] for s in loads]
            result["wx_loads"] = sum(s["p_flags"] & 3 == 3 for s in loads)
            result["thunks"] = sum("Thunk_" in s.name for s in elf.get_section_by_name(".symtab").iter_symbols())
        return result


def objpath(build, item):
    return build / "objects" / (Path(item["file"]).stem + ".o")


def one_shard(item, out, cache, build, log, force, flags=FLAGS):
    waterline()
    name = item["file"]
    opt = item["optimization"]
    check(re.fullmatch(r"(code_\d{5}|registry)\.c", name) and opt in ("-O0", "-O1", "-O2"),
          "Unexpected manifest entry")
    source = out / name
    check(source.resolve() == source and file_hash(source) == item["sha256"], "Generated source changed")
    obj = objpath(build, item)
    cached, stamp = cache / obj.name, cache / (obj.name + ".json")
    if not force and cached.is_file() and stamp.is_file():
        old = load(stamp)
        if (old["source"] == item["sha256"] and opt == old["optimization"] and
                file_hash(cached) == old["sha256"]):
            if not obj.is_file() or file_hash(obj) != old["sha256"]:
                put(obj, cached.read_bytes())
            return dict(old, reused=True)
    args = [LLVM / "clang.exe", *flags, "-I", INCLUDE, "-I", RUNTIME, opt, "-c", source, "-o", obj]
    start = time.monotonic()
    proc = subprocess.run(args, cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    duration = round(time.monotonic()-start, 4)
    waterline()
    diagnostics = proc.stdout
    if diagnostics:
        put(log / (obj.name + ".txt"), diagnostics)
    report = dict(file=name, source=item["sha256"], optimization=opt, rc=proc.returncode,
                  warnings=diagnostics.count(b"warning:"), errors=diagnostics.count(b"error:"),
                  seconds=duration, reused=False)
    if proc.returncode == 0:
        report.update(elf_info(obj))
        put(cached, obj.read_bytes())
        save(stamp, report)
    return report


def compile_shards(summary, out, cache, build, log, args, monitor, *, flags=FLAGS, budget_mib=None):
    monitor.phase = "compile"
    directory(build / "objects")
    cache = directory(cache / "objects")
    items = summary["files"]
    check(len({v["file"] for v in items}) == len(items), "Duplicate object")
    start = time.monotonic()
    stalled_since = None
    next_job, peak_jobs = 0, 0
    results, active = {}, {}
    # Compiler processes are independent native executables. Only admission
    # and hashing use threads. No fork or shared translator state.
    with ThreadPoolExecutor(max_workers=args.clang_jobs) as pool:
        while next_job < len(items) or active:
            waterline()
            while next_job < len(items) and len(active) < args.clang_jobs:
                item = items[next_job]
                cost = max(160, 110 + item["bytes"] // 15000)
                total, available = ram()
                if budget_mib is not None:
                    # Account for launches not yet visible to GlobalMemoryStatusEx.
                    pending = sum(c for _, c, t in active.values() if time.monotonic()-t < 0.8)
                    cost = 145 if item["bytes"] < 1700000 else 300
                    cached = cache / (Path(item["file"]).stem + ".o")
                    if not args.recompile and cached.is_file() and cached.with_suffix(".o.json").is_file():
                        # Only reduce the reservation if no clang launch can be
                        # required. Recheck the stamp as well as the object.
                        stamp = load(cached.with_suffix(".o.json"))
                        if (stamp["optimization"] == item["optimization"] and
                                stamp["source"] == item["sha256"] and stamp["sha256"] == file_hash(cached)):
                            cost = 8
                    if total - available + (pending + cost) * MIB >= budget_mib * MIB:
                        if not active:
                            if stalled_since is None:
                                stalled_since = time.monotonic()
                                print(f"RAM hold at {len(results)}/{len(items)}, "
                                      f"host {(total-available)//MIB} MiB, reserve {cost} MiB", flush=True)
                            check(time.monotonic() - stalled_since < 90,
                                  "No RAM headroom for 90 s. Verified objects retained. Resume the same build.")
                            time.sleep(0.5)
                        break
                elif not active:
                    check(capacity(cost, 1), "Available RAM too low for even one compiler")
                elif (available - max(1900*MIB, total - 11600*MIB) <
                      (cost + sum(c for _, c, t in active.values() if time.monotonic()-t < 0.5)) * MIB):
                    break
                stalled_since = None
                future = pool.submit(one_shard, item, out, cache, build, log, args.recompile, flags)
                active[future] = next_job, cost, time.monotonic()
                next_job += 1
                peak_jobs = max(peak_jobs, len(active))
            completed, _ = wait(active, return_when=FIRST_COMPLETED)
            for future in completed:
                index, _, _ = active.pop(future)
                results[index] = value = future.result()
                if value["rc"] or len(results) % 25 == 0 or len(results) == len(items):
                    failures = sum(r["rc"] != 0 for r in results.values())
                    elapsed = round(time.monotonic()-start, 2)
                    print(f"clang {len(results)}/{len(items)} failed={failures} wall={elapsed}s", flush=True)
                    save(log / "progress.json", dict(done=len(results), total=len(items), failed=failures,
                                                      elapsed=elapsed, jobs=peak_jobs))
    rows = [results[i] for i in range(len(items))]
    success = [r for r in rows if not r["rc"]]
    code = [r for r in success if r["file"] != "registry.c"]
    save(log / "objects.json", rows)
    info = dict(total=len(items), ok=len(success), failed=[r["file"] for r in rows if r["rc"]],
                code_total=len(items)-1, code_ok=len(code), peak_jobs=peak_jobs,
                cached=sum(r["reused"] for r in rows), seconds=round(time.monotonic()-start, 3),
                compiler_seconds=round(sum(r["seconds"] for r in rows if not r["reused"]), 3),
                text_bytes=sum(r["text"] for r in success), object_bytes=sum(r["bytes"] for r in success),
                code_object_bytes=sum(r["bytes"] for r in code),
                warnings=sum(r["warnings"] for r in rows), errors=sum(r["errors"] for r in rows),
                object_set_sha256=digest(encode([[r["file"], r["sha256"]] for r in success])),
                optimization=Counter(r["optimization"] for r in success))
    save(log / "compile.json", info)
    check(len(items) == len(success), f"NDK failures: {len(items)-len(success)}. See {log}")
    return info


def thunk_probe(build, log):
    """Independent AArch64 range test with two tiny LOADs over 128 MiB apart."""
    import struct
    waterline()
    probe = directory(build / "thunk_probe")
    put(probe / "branch.S", b"""
        .section .text.near,"ax"
        .global start
        .type start,%function
    start:
        bl distant
        ret
        .section .text.far,"ax"
        .hidden distant
        .global distant
        .type distant,%function
    distant:
        ret
""")
    put(probe / "range.ld", b"""
    PHDRS { near PT_LOAD FLAGS(5); far PT_LOAD FLAGS(5); }
    SECTIONS {
        . = 0x4000;
        .text : { *(.text.near) } :near
        . = 0x9004000;
        .far : { *(.text.far) } :far
    }
""")
    subprocess.run([LLVM / "clang.exe", FLAGS[0], "-fPIC", "-c", "branch.S", "-o", "branch.o"],
                   cwd=probe, check=True)
    subprocess.run([LLVM / "ld.lld.exe", "-m", "aarch64elf", "-e", "start", "-z", "max-page-size=16384",
                    "-T", "range.ld", "-o", "branch.elf", "branch.o"], cwd=probe, check=True)
    obj = probe / "branch.elf"
    put(log / "thunk-test.txt", subprocess.check_output([LLVM / "llvm-objdump.exe", "-d", obj]))
    with obj.open("rb") as stream:
        elf = ELFFile(stream)
        syms = {s.name: s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
        thunks = {k: v for k, v in syms.items() if "Thunk_" in k}
        word, = struct.unpack_from("<I", elf.get_section_by_name(".text").data())
        offset = ((word & 0x3ffffff) ^ 0x2000000) - 0x2000000
        target = syms["start"] + offset*4
        distance = syms["distant"]-syms["start"]
        check(distance > 128 * MIB and word >> 26 == 0x25 and target in thunks.values() and
              all(p["p_align"] >= 16384 for p in elf.iter_segments() if p["p_type"] == "PT_LOAD"),
              "No proven BL to range-extension thunk")
    return dict(distance=distance, branch_to_thunk=target-syms["start"], thunks=len(thunks),
                elf_bytes=obj.stat().st_size, sha256=file_hash(obj))


def scale_link(summary, build, log, monitor):
    monitor.phase = "link"
    check(summary["emitted"] == summary["entries"], "Do not link missing C bodies")
    info = dict(probe=thunk_probe(build, log))
    objects = [objpath(build, item) for item in summary["files"]]
    rsp = build / "scale.rsp"
    put(rsp, "".join(f'"{p.as_posix()}"\n' for p in objects).encode())
    output = build / "libtew1_scale.so"
    # lld-only layout experiment. Keep host imports unresolved to make the
    # absence of actual host implementations visible, never insert weak stubs.
    args = [LLVM / "ld.lld.exe", "-m", "aarch64elf", "-shared", "--threads=1",
            "-soname", output.name, "--build-id=sha1", "-z", "max-page-size=16384",
            "-z", "relro", "-z", "now", "-z", "noexecstack", "--fatal-warnings",
            "-Map=" + str(build / "scale.map"), "-o", output, "@" + str(rsp)]
    waterline()
    start = time.monotonic()
    proc = subprocess.run(args, cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    put(log / "lld.txt", proc.stdout)
    info.update(rc=proc.returncode, seconds=round(time.monotonic()-start, 3),
                kind="layout_only_unbound_host", objects=len(objects))
    save(log / "link.json", info)
    check(proc.returncode == 0, f"lld layout failed: {log}")
    info.update(elf_info(output, True))
    check(not any(name.startswith("F_") for name in info["undefined"]), "Missing lifted target")
    put(log / "scale-elf.txt", subprocess.check_output([LLVM / "llvm-readelf.exe", "-h", "-l", "-W",
                                                        "--dyn-syms", output]))
    save(log / "link.json", info)
    print("linked layout text", info["text"], "thunks", info["thunks"],
          "host imports", len(info["undefined"]), flush=True)
    return info
