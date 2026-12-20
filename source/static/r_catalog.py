"""Bound PE metadata and close the pinned translator's CFG over static targets."""
import bisect
from collections import Counter
import contextlib
import io
import multiprocessing as mp
from concurrent.futures import ProcessPoolExecutor
import struct
import sys

import capstone as cs
from capstone import x86 as X
import pefile

from r_host import FW, check, file_hash, load, save, waterline

sys.path.insert(0, str(FW / "win64/tools"))
import recomp64 as upstream
from pe import PE
from translator import discovery, postpasses


class BoundedPE(PE):
    """The upstream .pdata read uses VirtualSize, including padding and other data."""
    def __init__(self, path, base=None):
        with pefile.PE(path, fast_load=True) as pe:
            opt = pe.OPTIONAL_HEADER
            check(pe.FILE_HEADER.Machine == 0x8664 and opt.Magic == 0x20b, "Expected AMD64")
            check(not opt.DATA_DIRECTORY[13].Size, "Delay imports require explicit resolution")
            table = opt.DATA_DIRECTORY[3]
            section = pe.get_section_by_rva(table.VirtualAddress)
            check(table.Size and table.Size % 12 == 0 and section and
                  section.VirtualAddress == table.VirtualAddress and
                  table.Size <= min(section.SizeOfRawData, section.Misc_VirtualSize), "Exception bounds")
            self.bound = (base or opt.ImageBase) + table.VirtualAddress, section.Misc_VirtualSize
            self.table_size = table.Size
            entries = pe.get_data(table.VirtualAddress, table.Size)
        super().__init__(path, base)
        self.bound = None
        check(len(entries) == self.table_size and len(self.pdata) * 12 == self.table_size,
              "Unwind table size mismatch")
        previous = 0
        for low, high, unwind in struct.iter_unpack("<III", entries):
            check(previous <= low < high <= self.size and
                  self.pdata.get(self.base + low) == (self.base + high, unwind),
                  "Invalid/overlapping function metadata")
            previous = high

    def read(self, addr, size):
        if (addr, size) == self.bound:
            size = self.table_size
        return super().read(addr, size)


class SeedTranslator(upstream.Translator):
    def discover(self):
        pe = self.pe
        # A DLL can have no entry point. Never turn the image header into code.
        roots = set(pe.func_starts)
        roots.update(handler for handler, _ in pe.handler.values() if pe.is_code(handler))
        roots.update((pe.tls or {}).get("callbacks", []))
        pe.func_starts = sorted(roots)
        entry = pe.entry
        if entry == pe.base:
            pe.entry = pe.func_starts[0]
        try:
            super().discover()
        finally:
            pe.entry = entry


def seeds(image, base, out):
    waterline()
    previous = discovery.PE
    try:
        discovery.PE = BoundedPE
        with contextlib.redirect_stdout(io.StringIO()) as diag:
            tr = SeedTranslator(str(image), base)
    finally:
        discovery.PE = previous
    pe = tr.pe
    check(not tr.setjmp_conts and not tr.setjmp_thunks, "setjmp not bound")
    check(not (upstream.NATIVE or upstream.PROBES or upstream.PATCHES), "Non-static override")
    rows = [[a, b, pe.chain_parent.get(a, a)] for a, (b, _) in sorted(pe.pdata.items())]
    regions = [[a, tr.regions[a]] for a in sorted(tr.funcs)]
    check(all(pe.is_code(a) and a in tr.regions for a in tr.funcs), "Non-code root")
    check(all(root in tr.regions and (a, b) in tr.regions[root] for a, b, root in rows),
          ".pdata range not represented by its primary")
    record = dict(name=image.name, sha256=file_hash(image), preferred=pe.preferred_base,
                  base=pe.base, size=pe.size, entry=pe.entry, sections=pe.sections,
                  code=pe.code_ranges, imports=sorted(pe.iat.items()), exports=sorted(pe.exports.items()),
                  ordinals=sorted(pe.export_ordinals.items()), tls=pe.tls, dir64=len(pe.relocs),
                  pdata=len(rows), chains=len(pe.chain_parent), handlers=len(pe.handler),
                  roots=len(tr.funcs), eh_sites=sorted(tr.eh_sites), continuations=sorted(tr.eh_conts))
    if pe.delta:
        check(pe.relocs, "Cannot move a DLL without relocations")
    save(out / "seed.json", dict(meta=record, regions=regions))
    save(out / "ranges.json", rows)
    (out / "upstream.txt").write_text(diag.getvalue(), encoding="utf-8", newline="\n")
    print(image.name, "pdata", len(rows), "chains", len(pe.chain_parent), "seeds", len(regions), flush=True)
    return record


class View(PE):
    """Load the file-backed bytes once per worker. Virtual tails read as zero.
    Rebased inputs use the exact upstream, relocated PE view instead."""
    def __init__(self, path, meta):
        self.base, self.size = meta["base"], meta["size"]
        self.sections = meta["sections"]
        self.iat = dict(meta["imports"])
        self.code_ranges = meta["code"]
        self.text_lo, self.text_hi = self.code_ranges[0][0], self.code_ranges[-1][1]
        self.raw = path.read_bytes()

    def read(self, addr, size):
        for _, va, vsize, fo, raw, _ in self.sections:
            off = addr - va
            if 0 <= off < vsize:
                n = min(size, max(0, min(vsize, raw) - off))
                return self.raw[fo+off:fo+off+n].ljust(size, b"\0")
        raise KeyError(hex(addr))


class Translator(upstream.Translator):
    def __init__(self, image, catalog):
        doc = load(catalog)
        meta = doc["meta"]
        check(file_hash(image) == meta["sha256"], "Worker PE hash")
        self.pe = (View(image, meta) if meta["base"] == meta["preferred"]
                   else BoundedPE(str(image), meta["base"]))
        self.md = cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64)
        self.md.detail = True
        self.regions = dict(doc["regions"])
        self.eh_sites = set(meta["eh_sites"])
        self.funcs = self.funcs_set = set(self.regions)
        self.unsupported, self.imports_used = Counter(), set()
        self.noreturn, self.setjmp_thunks, self.builtin_entries = set(), set(), set()
        self.builtins, self.builtin_starts = {}, []
        self.flag_reading_entries = {}
        self.carry_flags, self.use_ir = True, False


def init_worker(image, catalog):
    waterline()
    check(mp.get_start_method() == "spawn", "Expected Windows spawn")
    check(not (upstream.NATIVE or upstream.PROBES or upstream.PATCHES), "Non-static override")
    postpasses.ABI_TRIM = False
    upstream.TR = Translator(image, catalog)


def ordered_work(fn, tasks, jobs, image, catalog):
    """Ordered and bounded even when the first batch is a very large function."""
    ctx = mp.get_context("spawn")
    tasks = iter(tasks)
    with ProcessPoolExecutor(jobs, mp_context=ctx, initializer=init_worker,
                             initargs=(image, catalog)) as pool:
        pending = {}
        seq = emit = 0
        done = False
        while not done or pending:
            waterline()
            while not done and len(pending) < 2 * jobs:
                task = next(tasks, None)
                if task is None:
                    done = True
                else:
                    pending[seq] = pool.submit(fn, task)
                    seq += 1
            if pending:
                yield pending.pop(emit).result()
                emit += 1


def batches(regions, max_bytes=32768, max_functions=192):
    group = []
    size = 0
    for a, ranges in regions:
        n = sum(hi-lo for lo, hi in ranges)
        if group and (size + n > max_bytes or len(group) >= max_functions):
            yield group
            group, size = [], 0
        group.append(a)
        size += n
    if group:
        yield group


class CheckedFunction(upstream.FuncGen):
    def __init__(self, tr, addr):
        self.decode_errors = []
        self.switch_spans = []
        super().__init__(tr, addr)

    def rva_table(self, table, bound):
        targets = super().rva_table(table, bound)
        if targets:
            # Each accepted slot was read from the PE as an image-relative
            # target by FunctionBody.rva_table. Retain exact consumed spans.
            self.switch_spans.append((table, table+4*len(targets), self.addr))
        return targets

    def decode(self, address):
        ins = super().decode(address)
        if ins is None:
            self.decode_errors.append(address)
        return ins

    def table_limit(self, before, k, index):
        bound = super().table_limit(before, k, index)
        # A nearby comparison alone is not proof of a switch bound. Avoid
        # allocating up to an arbitrary immediate for a speculative byte table.
        return bound if bound and 0 < bound <= 65536 else None


def walk(addrs):
    tr = upstream.TR
    new, reached, errors = set(), set(), []
    metrics, spans = Counter(), []
    for a in addrs:
        try:
            fn = CheckedFunction(tr, a)
            spans.extend(fn.switch_spans)
            starts = fn.instruction_addresses
            reached.update(lo for lo, _ in fn.ranges if lo in starts)
            targets = set()
            for ins in fn.instructions:
                if ins.mnemonic == "call" or ins.group(cs.CS_GRP_JUMP):
                    if ins.operands and ins.operands[0].type == X.X86_OP_IMM:
                        dest = ins.operands[0].imm
                        if ins.mnemonic == "call" or dest not in starts:
                            targets.add(dest)
                if not fn.ends_block(ins) and ins.address + ins.size not in starts:
                    targets.add(ins.address + ins.size)
            for cases in fn.tables.values():
                targets.update(set(cases) - starts)
            new.update(targets - tr.funcs_set)
            metrics["instructions"] += len(starts)
            metrics["jump_tables"] += len(fn.tables)
            metrics["entries_visited"] += 1
            errors.extend([a, pc, "decode"] for pc in fn.decode_errors)
        except Exception as exc:
            errors.append([a, a, f"{type(exc).__name__}: {exc}"])
    return sorted(new), sorted(reached), errors, metrics, spans


def close_cfg(image, folder, jobs):
    """Keep known regions intact. New targets in cold/handwritten code enter
    their owner's entire region, like an upstream EH continuation."""
    seed = load(folder / "seed.json")
    meta = seed["meta"]
    regions = dict(seed["regions"])
    pdata = load(folder / "ranges.json")
    primary = {a: p for a, _, p in pdata}
    hit, waiting, skipped = set(), set(regions), set()
    ordered = sorted((lo, hi, primary.get(lo, a)) for a, rs in seed["regions"] for lo, hi in rs)
    lows = [lo for lo, _, _ in ordered]
    stats, issues, rounds, spans = Counter(), [], [], set()
    catalog = folder / "catalog.json"
    while waiting:
        save(catalog, dict(meta=meta, regions=sorted(regions.items())))
        new = set()
        work = [(a, regions[a]) for a in sorted(waiting)]
        for i, (found, reached, errors, counts, tables) in enumerate(
                ordered_work(walk, batches(work), min(jobs, len(work)), image, catalog)):
            new.update(found)
            hit.update(reached)
            issues.extend(errors)
            stats.update(counts)
            spans.update(tables)
            if (i+1) % 100 == 0:
                print("CFG", stats["entries_visited"], "of", len(regions), flush=True)
        # An unwind range can start at embedded switch data, including byte
        # index arrays following the RVA slots. Do not recursively decode
        # those slots as x86. A real branch target still takes precedence.
        table_starts = {lo for lo, _, _ in spans} & primary.keys() - hit
        unhit = set(primary) - hit - regions.keys() - table_starts
        waiting = set()
        for a in sorted((new | unhit) - regions.keys()):
            end = next((hi for lo, hi in meta["code"] if lo <= a < hi), None)
            if end is None:
                skipped.add(a)
                continue
            k = bisect.bisect_right(lows, a) - 1
            if k >= 0 and a < ordered[k][1]:
                regions[a] = regions[ordered[k][2]]
            else:
                cap = min(end, lows[k+1] if k+1 < len(lows) else end)
                regions[a] = [[a, cap]]
            waiting.add(a)
        rounds.append(dict(visited=len(work), uncovered_pdata=len(unhit), new_roots=len(waiting)))
        print(image.name, "CFG", rounds[-1], "errors", len(issues), flush=True)
    detail = dict(counts=stats, rounds=rounds, errors=issues, outside_code=sorted(skipped),
                  rva_table_spans=sorted(spans), pdata_table_starts=sorted(table_starts),
                  pdata_reached=len(hit & primary.keys()),
                  pdata_unreached=sorted(primary.keys() - hit - table_starts))
    save(folder / "cfg.json", detail)
    check(len(regions) == stats["entries_visited"] + sum(e[2] != "decode" for e in issues),
          "Incomplete CFG accounting")
    return detail


def audit_avx(image, folder):
    # Repeat G0 range-local sweep. Only VEX/EVEX mnemonics need the more
    # expensive group lookup. Compare every candidate against actual CFGs later.
    meta = load(folder / "seed.json")["meta"]
    view = View(image, meta)
    fast, detail = [cs.Cs(cs.CS_ARCH_X86, cs.CS_MODE_64) for _ in range(2)]
    fast.skipdata = True
    detail.detail = True
    groups = {getattr(X, "X86_GRP_" + kind): kind for kind in ("AVX", "AVX2", "AVX512", "FMA", "FMA4")}
    hits = []
    for start, end, _ in load(folder / "ranges.json"):
        data = view.read(start, end-start)
        for pc, size, mnemonic, _ in fast.disasm_lite(data, start):
            if mnemonic.startswith("v"):
                ins = next(detail.disasm(data[pc-start:pc-start+size], pc))
                matched = sorted(groups[g] for g in ins.groups if g in groups)
                if matched:
                    hits.append(dict(pc=pc, mnemonic=mnemonic, groups=matched))
    save(folder / "avx.json", hits)
    return hits
