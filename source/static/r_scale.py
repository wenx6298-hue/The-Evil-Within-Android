"""End-to-end R driver. Only the pinned game EXE or the three authored fixtures."""
import argparse
import gc
from pathlib import Path
import sys
import time

import capstone
import lief
import pefile
from r_catalog import audit_avx, batches, close_cfg, ordered_work, seeds
from r_emit import POLICY, Shards, lift_group
from r_host import (FLAGS, GAME, INCLUDE, REV, ROOT, RUNTIME, Monitor, capacity, check,
                    digest, directory, encode, file_hash, load, save, setup, waterline)

VERSION = "R2.1"
HERE = Path(__file__).resolve().parent
FIXTURE_NAMES = ("g2_main.exe", "g2_mod_a.dll", "g2_mod_b.dll")


def files(profile, build):
    if profile == "tew1_exe":
        check(GAME.resolve(strict=True) == GAME and
              file_hash(GAME) == '727d19780cc40071575d42829c3ab5d96bc61fe7be90cadd635f0168ded077bb', "GOG EXE identity mismatch")
        return [(GAME, 0x140000000)]
    result = []
    slot = 0x160000000
    for i, name in enumerate(FIXTURE_NAMES):
        image = build / name
        check(image.resolve(strict=True) == image, "Invalid fixture path")
        with pefile.PE(str(image), fast_load=True) as pe:
            opt = pe.OPTIONAL_HEADER
            check(pe.is_dll() == bool(i) and opt.ImageBase == (0x180000000 if i else 0x140000000),
                  "Wrong kind or preferred base")
            result.append((image, slot if i else opt.ImageBase))
            if i:
                slot += (opt.SizeOfImage + 65535) & -65536
                check(slot <= 0x164000000, "DLL window exhausted")
    return result


def fingerprints(names):
    return {str(p.relative_to(ROOT).as_posix()): file_hash(p) for p in names}


def discover(image, base, path, requested, fresh, monitor):
    key = digest(encode(dict(pe=file_hash(image), base=base, framework=REV,
                             capstone=capstone.__version__, lief=lief.__version__,
                             catalog_driver=file_hash(HERE / "r_catalog.py"))))
    stamp = path / "complete.json"
    artifacts = [path / name for name in ("seed.json", "ranges.json", "cfg.json", "catalog.json", "avx.json")]
    if not fresh and stamp.is_file():
        saved = load(stamp)
        if saved["key"] == key and all(f.is_file() for f in artifacts) and saved["hashes"] == fingerprints(artifacts):
            print(image.name, "catalog cache hit", flush=True)
            return dict(saved, reused=True)
    start = time.monotonic()
    monitor.phase = "discovery"
    meta = seeds(image, base, path)
    gc.collect()
    if image == GAME:
        check(meta["pdata"] == 102976 and meta["dir64"] == 497261 and
              meta["chains"] == 39642 and len(meta["imports"]) == 766, "GOG metadata drift")
    hits = audit_avx(image, path)
    check(image != GAME or len(hits) == 5, "G0 AVX candidate count disagreement")
    gc.collect()
    monitor.phase = "cfg"
    jobs = capacity(175, requested)
    check(jobs > 0, "Insufficient available RAM for CFG")
    details = close_cfg(image, path, jobs)
    for hit in hits:
        hit["in_rva_table"] = any(lo <= hit["pc"] < hi for lo, hi, _ in details["rva_table_spans"])
    save(path / "avx.json", hits)
    check(file_hash(image) == meta["sha256"], "Input changed during discovery")
    info = dict(key=key, jobs=jobs, hashes=fingerprints(artifacts),
                seconds=round(time.monotonic()-start, 3), reused=False)
    save(stamp, info)
    return info


def valid_output(out, cache, key):
    manifest = out / "manifest.json"
    stamp = cache / "lift.json"
    if not stamp.is_file() or not manifest.is_file() or load(stamp)["manifest"] != file_hash(manifest):
        return False
    doc = load(manifest)
    if doc["R_BUILD_KEY"] != key:
        return False
    expected = [(item["file"], item["sha256"]) for item in doc["files"]]
    expected.extend([("functions.jsonl", doc["functions_sha256"]), ("issues.json", doc["issues_sha256"])])
    return all((out / name).is_file() and file_hash(out / name) == sha for name, sha in expected)


def emit(targets, out, cache, key, args, monitor):
    start = time.monotonic()
    monitor.phase = "lift"
    stamp = cache / "lift.json"
    if not args.reemit and valid_output(out, cache, key):
        print("lift cache hit", key, flush=True)
        return dict(load(stamp), reused=True, validation_seconds=round(time.monotonic()-start, 3))
    writer = Shards(out, args.phase2)
    jobs = capacity(190, args.jobs)
    check(jobs > 0, "Insufficient available RAM for lift")
    with (out / "functions.tmp").open("wb") as index:
        for image, path in targets:
            catalog = path / "catalog.json"
            doc = load(catalog)
            count = len(doc["regions"])
            groups = ordered_work(lift_group, batches(doc["regions"]), min(jobs, count), image, catalog)
            writer.module(doc["meta"], groups, index)
            check(file_hash(image) == doc["meta"]["sha256"], "Input changed during lift")
            del doc
            gc.collect()
    (out / "functions.tmp").replace(out / "functions.jsonl")
    summary = writer.finish(key)
    print("entries", summary["entries"], "emitted", summary["emitted"], "issues", dict(summary["events"]),
          "TUs", len(summary["files"]), flush=True)
    info = dict(manifest=file_hash(out / "manifest.json"), seconds=round(time.monotonic()-start, 3),
                jobs=jobs, reused=False)
    save(stamp, info)
    return info


def run(args):
    profile = args.phase2
    build = directory(ROOT / "build" / profile)
    out = directory(ROOT / "generated/R" / profile)
    logs = directory(ROOT / "logs" / ("p2-tew1" if profile == "tew1_exe" else "p2-g2-r"))
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime()) + f"-{time.time_ns() % 1000000:06d}"
    log = directory(logs / ("scale-" + stamp))
    monitor = Monitor(log / "resources.json")
    stats = dict(profile=profile, run=log.relative_to(ROOT).as_posix(), discovery=[], completed=False)
    try:
        version = setup(profile)
        targets = []
        for image, base in files(profile, build):
            path = directory(build / "discovery" / image.stem)
            targets.append((image, path))
            stats["discovery"].append(discover(image, base, path, args.jobs, args.rediscover, monitor))
            gc.collect()
        inputs = dict(route="R_STATIC_LOCKED", driver=VERSION, framework=REV,
                      pe=[file_hash(image) for image, _ in targets],
                      catalogs=[file_hash(path / "catalog.json") for _, path in targets],
                      sources=fingerprints([HERE / name for name in
                                            ("recomp_driver.py", "r_catalog.py", "r_emit.py")] +
                                           [INCLUDE / "cpu.h", RUNTIME / "r_bridge.h"]),
                      python=sys.version, capstone=capstone.__version__, lief=lief.__version__,
                      runtime_abi=2, flags=FLAGS, profile=profile, shard_policy=POLICY,
                      ndk="30.0.16248370", clang=version)
        key = stats["R_BUILD_KEY"] = digest(encode(inputs))
        cache = directory(ROOT / "cache/R" / profile / key)
        save(cache / "inputs.json", inputs)
        save(log / "inputs.json", inputs)
        print("R_BUILD_KEY", key, log, flush=True)
        if args.stop_after != "catalog":
            stats["lift"] = emit(targets, out, cache, key, args, monitor)
            summary = load(out / "manifest.json")
            # Retain the hash inventory for independent comparisons across
            # worker counts, even after a later run replaces the output tree.
            save(log / "manifest.json", summary)
            check(summary["entries"] == sum(load(d / "cfg.json")["counts"]["entries_visited"]
                                            for _, d in targets), "Incomplete function catalog")
            if profile == "g2_r":
                check(not summary["events"], "Fixture has unsupported events")
                for _, d in targets:
                    cfg = load(d / "cfg.json")
                    check(not (cfg["errors"] or cfg["outside_code"] or cfg["pdata_unreached"]),
                          "Fixture discovery issues")
        if args.stop_after in ("compile", "link"):
            from r_compile import compile_shards
            stats["compile"] = compile_shards(summary, out, cache, build, log, args, monitor)
        if args.stop_after == "link":
            from r_compile import scale_link
            check(profile == "tew1_exe", "Fixture linking is outside the public driver")
            check(not (set(summary["events"]) - {"trap", "system"}),
                  "Unresolved lifter diagnostics. See local issues.json before linking")
            for _, d in targets:
                cfg = load(d / "cfg.json")
                check(not (cfg["errors"] or cfg["outside_code"] or cfg["pdata_unreached"]),
                      "Incomplete CFG. See local cfg.json before linking")
            stats["link"] = scale_link(summary, build, log, monitor)
        stats["completed"] = True
        stats["stage"] = args.stop_after
    finally:
        stats["resources"] = monitor.finish()
        save(log / "run.json", stats)
    save(build / "last_run.json", stats)
    print("completed", args.stop_after, log, "seconds", stats["resources"]["seconds"], flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--phase2", required=True, choices=("g2_r", "tew1_exe"))
    parser.add_argument("--jobs", type=int, default=4, choices=range(1, 7))
    parser.add_argument("--clang-jobs", type=int, default=3, choices=range(1, 5))
    parser.add_argument("--stop-after", choices=("catalog", "lift", "compile", "link"))
    parser.add_argument("--rediscover", action="store_true")
    parser.add_argument("--reemit", action="store_true")
    parser.add_argument("--recompile", action="store_true")
    args = parser.parse_args()
    args.stop_after = args.stop_after or ("link" if args.phase2 == "tew1_exe" else "compile")
    waterline()
    run(args)
