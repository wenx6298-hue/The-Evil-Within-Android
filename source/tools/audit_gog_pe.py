"""Read-only TEW1 PE32+ audit. Only metadata is written to docs/game_manifest.json.

Run with CPython -I -B. Needs pefile and capstone. No module is loaded or executed.
Use --check to recompute in memory and compare the committed manifest byte for byte.
"""

import argparse
import os
from collections import Counter
import hashlib
import importlib.metadata
import json
from pathlib import Path
import struct
import sys

import capstone as cs
from capstone import x86_const as x86
import pefile


ROOT = Path(__file__).resolve().parents[2]
GAME = Path(os.environ.get("TEW1_GAME_DIR", ROOT / "game")).absolute()
NAMES = ("EvilWithin.exe", "bink2w64.dll", "common64.dll", "cudart64_40_17.dll", "Galaxy64.dll")
MANIFEST = ROOT / "docs" / "game_manifest.json"
EXECUTE = 0x20000000
RUNTIME_FUNCTION = struct.Struct("<III")
GROUPS = {
    getattr(x86, "X86_GRP_" + group): group
    for group in ("SSE1", "SSE2", "SSE3", "SSSE3", "SSE41", "SSE42", "SSE4A", "AVX",
                  "AVX2", "AVX512", "FMA", "FMA4", "FPU", "MMX", "F16C", "BMI", "BMI2")
}
SPECIAL = {getattr(x86, "X86_INS_" + op): op for op in ("CPUID", "RDTSC", "RDTSCP", "XGETBV")}
CHECK_PATHS = {"AVX", "AVX2", "AVX512", "FMA", "FMA4", "SSE41", "SSE42", *SPECIAL.values()}


def check(condition, message):
    if not condition:
        raise ValueError(message)


def plain(path):
    check(not path.is_symlink() and not path.is_junction(), f"Refusing redirected path: {path}")
    return path


def directory_info(folder):
    """Stat files only. Never open assets or follow links into another tree."""
    sizes = Counter()
    counts = Counter()
    subdirs = 0
    for item in plain(folder).iterdir():
        plain(item)
        if item.is_dir():
            sub = directory_info(item)
            subdirs += 1 + sub["subdirectories"]
            for suffix, stats in sub["by_extension"].items():
                counts[suffix] += stats["files"]
                sizes[suffix] += stats["bytes"]
        else:
            check(item.is_file(), f"Unexpected directory entry: {item}")
            suffix = item.suffix.lower() or "(none)"
            counts[suffix] += 1
            sizes[suffix] += item.stat().st_size
    return {
        "files": sum(counts.values()), "bytes": sum(sizes.values()), "subdirectories": subdirs,
        "by_extension": {s: {"files": counts[s], "bytes": sizes[s]} for s in sorted(counts)},
    }


def rva_bytes(pe, rva, size):
    data = pe.get_data(rva, size)
    check(len(data) == size, f"Short file-backed metadata read at {rva:#x}")
    return data


def directory_bytes(pe, index):
    directory = pe.OPTIONAL_HEADER.DATA_DIRECTORY[index]
    return rva_bytes(pe, directory.VirtualAddress, directory.Size) if directory.Size else b""


def section_name(section):
    return section.Name.rstrip(b"\0").decode("ascii")


def relocations(pe):
    # Count the relocation directory only. The containing section may include unrelated padding.
    data = directory_bytes(pe, 5)
    position = blocks = 0
    kinds = Counter()
    while position < len(data):
        page, size = struct.unpack_from("<II", data, position)
        check(size >= 8 and size % 4 == 0 and position + size <= len(data), "Invalid relocation block")
        check(page % 4096 == 0, "Misaligned PE relocation page")
        for (slot,) in struct.iter_unpack("<H", data[position + 8:position + size]):
            kind = slot >> 12
            if kind:
                end = page + (slot & 4095) + (8 if kind == 10 else 1)
                check(end <= pe.OPTIONAL_HEADER.SizeOfImage, "Relocation outside image")
            kinds[pefile.RELOCATION_TYPE.get(kind, f"TYPE_{kind}")] += 1
        position += size
        blocks += 1
    return {"bytes": len(data), "blocks": blocks, "type_counts": dict(kinds),
            "non_padding_entries": sum(kinds.values()) - kinds["IMAGE_REL_BASED_ABSOLUTE"]}


def unwind(pe):
    data = directory_bytes(pe, 3)
    functions = list(RUNTIME_FUNCTION.iter_unpack(data))
    locations, flags, versions = Counter(), Counter(), Counter()
    targets = set()
    cache = {}
    previous_end = 0
    for begin, end, unwind_rva in functions:
        check(previous_end <= begin < end <= pe.OPTIONAL_HEADER.SizeOfImage,
              "Unordered, overlapping or invalid runtime function")
        previous_end = end
        check(unwind_rva and not unwind_rva & 1, "Indirect or missing UNWIND_INFO requires manual review")
        if unwind_rva not in cache:
            section = pe.get_section_by_rva(unwind_rva)
            check(section is not None, "Unmapped UNWIND_INFO")
            header, _, slots, _ = rva_bytes(pe, unwind_rva, 4)
            version, tag = header & 7, header >> 3
            check(version in (1, 2) and tag <= 4, "Unexpected UNWIND_INFO format")
            tail = unwind_rva + 4 + 2 * ((slots + 1) & ~1)
            if tag == 4:
                parent, stop, info = RUNTIME_FUNCTION.unpack(rva_bytes(pe, tail, 12))
                check(0 < parent < stop <= pe.OPTIONAL_HEADER.SizeOfImage and info, "Bad chain")
            elif tag & 3:
                (target,) = struct.unpack("<I", rva_bytes(pe, tail, 4))
                check(0 < target < pe.OPTIONAL_HEADER.SizeOfImage, "Handler outside image")
                targets.add(target)
            cache[unwind_rva] = (section_name(section), version, tag)
        name, version, tag = cache[unwind_rva]
        locations[name] += 1
        versions[str(version)] += 1
        flags[("none", "EHANDLER", "UHANDLER", "EHANDLER|UHANDLER", "CHAININFO")[tag]] += 1
    return functions, {
        "directory_bytes": len(data), "runtime_function_entries": len(functions),
        "unique_unwind_records": len(cache), "unwind_sections_by_entry": dict(locations),
        "versions_by_entry": dict(versions), "flags_by_entry": dict(flags),
        "direct_handler_entries": sum(v for k, v in flags.items() if "HANDLER" in k),
        "distinct_direct_handlers": len(targets),
        "largest_runtime_range_bytes": max((b - a for a, b, _ in functions), default=0),
    }


def tls_info(pe):
    if not pe.OPTIONAL_HEADER.DATA_DIRECTORY[9].Size:
        return None
    tls = pe.DIRECTORY_ENTRY_TLS.struct
    base = pe.OPTIONAL_HEADER.ImageBase
    callbacks = []
    if tls.AddressOfCallBacks:
        for index in range(4096):
            slot = tls.AddressOfCallBacks - base + index * 8
            (address,) = struct.unpack("<Q", rva_bytes(pe, slot, 8))
            if not address:
                break
            check(0 <= address - base < pe.OPTIONAL_HEADER.SizeOfImage, "TLS callback outside image")
            callbacks.append(hex(address - base))
        else:
            raise ValueError("Unterminated TLS callback list")
    return {
        "template_bytes": tls.EndAddressOfRawData - tls.StartAddressOfRawData,
        "zero_fill_bytes": tls.SizeOfZeroFill, "characteristics": hex(tls.Characteristics),
        "index_rva": hex(tls.AddressOfIndex - base) if tls.AddressOfIndex else None,
        "callback_rvas": callbacks,
    }


def load_config(pe):
    if not pe.OPTIONAL_HEADER.DATA_DIRECTORY[10].Size:
        return None
    config = pe.DIRECTORY_ENTRY_LOAD_CONFIG.struct
    fields = ("Size", "TimeDateStamp", "MajorVersion", "MinorVersion", "SEHandlerCount",
              "GuardCFFunctionCount", "GuardFlags", "GuardEHContinuationCount")
    result = {k: getattr(config, k) for k in fields if hasattr(config, k)}
    for key in ("SecurityCookie", "SEHandlerTable", "GuardCFCheckFunctionPointer",
                "GuardCFDispatchFunctionPointer", "GuardCFFunctionTable", "GuardEHContinuationTable"):
        value = getattr(config, key, 0)
        if value:
            result[key + "Rva"] = hex(value - pe.OPTIONAL_HEADER.ImageBase)
    return result


def imports(pe, delay=False):
    table = getattr(pe, "DIRECTORY_ENTRY_" + ("DELAY_" if delay else "") + "IMPORT", [])
    check(bool(table) == bool(pe.OPTIONAL_HEADER.DATA_DIRECTORY[13 if delay else 1].Size),
          "Import directory mismatch")
    result = {}
    for descriptor in table:
        slots = result.setdefault(descriptor.dll.decode("ascii"), [])
        for item in descriptor.imports:
            # pefile may attach inferred names to ordinal-only imports. Preserve the actual ABI.
            slots.append(f"#{item.ordinal}" if item.import_by_ordinal else item.name.decode("ascii"))
    return result


def exports(pe):
    if not pe.OPTIONAL_HEADER.DATA_DIRECTORY[0].Size:
        return {}
    symbols = pe.DIRECTORY_ENTRY_EXPORT.symbols
    return {str(s.ordinal): (s.name.decode("ascii") if s.name else None) for s in symbols}


def direct_paths(decoder, data, lo, candidates, counts):
    """Corroborate selected hits without following indirect jumps or crossing range ends."""
    edges = {}
    for insn in decoder.disasm(data, lo):
        if not insn.id or insn.id in (x86.X86_INS_INT3, x86.X86_INS_UD2, x86.X86_INS_HLT):
            continue
        if insn.group(cs.CS_GRP_RET) or insn.group(cs.CS_GRP_IRET):
            continue
        targets = []
        if insn.group(cs.CS_GRP_JUMP):
            op = insn.operands[0]
            if op.type == x86.X86_OP_IMM:
                targets.append(op.imm)
        if insn.id not in (x86.X86_INS_JMP, x86.X86_INS_LJMP):
            targets.append(insn.address + insn.size)
        edges[insn.address] = targets
    todo, seen = [lo], set()
    while todo:
        pc = todo.pop()
        if pc in seen:
            continue
        seen.add(pc)
        todo.extend(edges.get(pc, ()))
        counts.update(candidates.get(pc, ()))


def instruction_profile(pe, functions):
    """Reset decoding at each runtime-function boundary. Keep less reliable gaps separate."""
    decoder = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64)
    decoder.detail = True
    decoder.skipdata = True
    result = {}
    for section in pe.sections:
        if not section.Characteristics & EXECUTE:
            continue
        start = section.VirtualAddress
        data = section.get_data()[:section.Misc_VirtualSize]
        limit = start + len(data)
        ranges = [(lo, hi) for lo, hi, _ in functions if start <= lo < limit]
        stats = {key: Counter(dict.fromkeys([*GROUPS.values(), *SPECIAL.values(), "bytes",
                                             "instructions", "skipped_bytes", "ranges"], 0))
                 for key in ("runtime", "gaps")}
        supported = Counter(dict.fromkeys(CHECK_PATHS, 0))

        def decode(lo, hi, kind):
            if lo >= hi:
                return
            count = stats[kind]
            count["ranges"] += 1
            count["bytes"] += hi - lo
            consumed = 0
            candidates = {}
            for insn in decoder.disasm(data[lo - start:hi - start], lo):
                consumed += insn.size
                if not insn.id:  # SKIPDATA pseudo instruction
                    count["skipped_bytes"] += insn.size
                    continue
                count["instructions"] += 1
                if insn.id in SPECIAL:
                    count[SPECIAL[insn.id]] += 1
                    candidates.setdefault(insn.address, []).append(SPECIAL[insn.id])
                for group in insn.groups:
                    if group in GROUPS:
                        count[GROUPS[group]] += 1
                        if GROUPS[group] in CHECK_PATHS:
                            candidates.setdefault(insn.address, []).append(GROUPS[group])
            count["skipped_bytes"] += hi - lo - consumed
            if kind == "runtime" and candidates:
                direct_paths(decoder, data[lo - start:hi - start], lo, candidates, supported)

        current = start
        for begin, end in ranges:
            check(current <= begin < end <= limit, "Function extends beyond file-backed code")
            decode(current, begin, "gaps")
            decode(begin, end, "runtime")
            current = end
        decode(current, limit, "gaps")
        check(sum(count["bytes"] for count in stats.values()) == len(data), "Incomplete scan")
        stats["direct_path_subset"] = supported
        result[section_name(section)] = stats
    check(sum(s["runtime"]["ranges"] for s in result.values()) == len(functions), "Unscanned functions")
    return result


def audit(path):
    raw = plain(path).read_bytes()
    pe = pefile.PE(data=raw, fast_load=True)
    h = pe.OPTIONAL_HEADER
    check(pe.FILE_HEADER.Machine == 0x8664 and h.Magic == 0x20B, "Expected AMD64 PE32+")
    pe.parse_data_directories(directories=[0, 1, 9, 10, 13])
    check(not pe.get_warnings(), f"Review pefile warnings for {path.name} before proceeding")
    normal, delayed = imports(pe), imports(pe, delay=True)
    functions, exception = unwind(pe)
    print(f"{path.name}: {len(functions)} runtime ranges, scanning executable sections", flush=True)
    result = {
        "sha256": hashlib.sha256(raw).hexdigest(), "file_bytes": len(raw),
        "machine": hex(pe.FILE_HEADER.Machine), "magic": hex(h.Magic),
        "file_characteristics": hex(pe.FILE_HEADER.Characteristics),
        "timestamp": pe.FILE_HEADER.TimeDateStamp,
        "image_base": hex(h.ImageBase), "size_of_image": h.SizeOfImage,
        "image_end_exclusive": hex(h.ImageBase + h.SizeOfImage), "entry_rva": hex(h.AddressOfEntryPoint),
        "section_alignment": h.SectionAlignment, "file_alignment": h.FileAlignment,
        "size_of_headers": h.SizeOfHeaders, "subsystem": h.Subsystem,
        "dll_characteristics": hex(h.DllCharacteristics), "dynamic_base": bool(h.DllCharacteristics & 0x40),
        "relocs_stripped": bool(pe.FILE_HEADER.Characteristics & 1),
        "directories": {
            d.name.removeprefix("IMAGE_DIRECTORY_ENTRY_"): {
                ("file_offset" if i == 4 else "rva"): hex(d.VirtualAddress), "bytes": d.Size}
            for i, d in enumerate(h.DATA_DIRECTORY)
        },
        "sections": [{"name": section_name(s), "rva": hex(s.VirtualAddress),
                      "virtual_bytes": s.Misc_VirtualSize, "raw_bytes": s.SizeOfRawData,
                      "file_offset": s.PointerToRawData, "characteristics": hex(s.Characteristics)}
                     for s in pe.sections],
        "base_relocations": relocations(pe), "exception": exception, "tls": tls_info(pe),
        "load_config": load_config(pe), "imports": normal, "delay_imports": delayed,
        "import_slots": sum(map(len, normal.values())), "delay_import_slots": sum(map(len, delayed.values())),
        "exports_by_ordinal": exports(pe), "instruction_scan": instruction_profile(pe, functions),
    }
    pe.close()
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="compare only, no output file writes")
    options = parser.parse_args()
    check(plain(ROOT / "docs").resolve() == ROOT / "docs", "Unexpected output directory")
    plain(MANIFEST)
    check(GAME.resolve(strict=True) == GAME, "Unexpected game input")
    totals = directory_info(GAME)
    report = {
        "schema": 1, "root": str(GAME),
        "tools": {"pefile": pefile.__version__, "capstone_distribution": importlib.metadata.version("capstone"),
                  "capstone_binding": cs.__version__, "capstone_api": list(cs.cs_version()[:2])},
        "method": {
            "scope": "Read-only file audit. No execution. Asset totals are logical bytes, no asset hashes.",
            "exceptions": "12-byte x64 runtime functions in directory 3. Flags counted per range before chaining.",
            "imports": "Actual slots by DLL. #N means by ordinal. Dynamic resolution is outside this report.",
            "scan": ("Capstone x86-64 detail groups and special instruction IDs. Linear sweep of file-backed "
                     "executable sections with resets at each runtime range. FPU is the x87 group. Counts may "
                     "overlap. Gaps include leaves, padding and data. Neither group proves reachability or absence."),
            "direct_path_subset": ("Selected runtime hits reachable from that range's first linear instruction "
                                   "via fallthrough and local direct branches, assuming calls return. Does not "
                                   "follow indirect jumps or prove global reachability."),
        },
        "total_bytes": totals["bytes"], "total_files": totals["files"],
        "directories": {d: directory_info(GAME / d) for d in ("base", "virtualtextures")},
        "modules": {name: audit(GAME / name) for name in NAMES},
    }
    payload = (json.dumps(report, indent=2, sort_keys=True) + "\n").encode("utf-8")
    if options.check:
        if MANIFEST.read_bytes() != payload:
            sys.exit("Mismatch against docs/game_manifest.json. Review input or tool version changes.")
    else:
        temp = MANIFEST.with_suffix(".json.tmp")
        with temp.open("xb") as out:
            out.write(payload)
        temp.replace(MANIFEST)
    print("Verified" if options.check else "Wrote", MANIFEST, hashlib.sha256(payload).hexdigest())


if __name__ == "__main__":
    main()
