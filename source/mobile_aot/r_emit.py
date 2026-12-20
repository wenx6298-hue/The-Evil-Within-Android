"""Project-owned static bindings, diagnostics and deterministic streaming shard writer."""
from collections import Counter
import json
import re
import traceback

from r_host import check, digest, encode, file_hash, put, save, waterline
from r_catalog import CheckedFunction, upstream, X
from recomp_driver import StaticFunction

HEAD = b'#include "r_bridge.h"\n#pragma clang diagnostic ignored "-Wunused-label"\n'
PROTOTYPE = re.compile(rb"\bF_([0-9a-f]+)\(c\)")
DIRECT_MISS = re.compile(r"missing_func\(c, (0x[0-9a-f]+)ull, (0x[0-9a-f]+)ull\)")
FORBIDDEN = re.compile(rb"\b(call_ind|I_\w+|rt_native_enabled|unimpl_import)\(")
# Isolate giant translation units. The scale profile favors bounded build
# time and code size over peak optimization. The diagnostic uses all tiers.
POLICY = dict(shard_bytes=1536 * 1024, shard_functions=300, o1_bytes=65536,
              o0_bytes=192 * 1024, o0_instructions=1536)


class LockedFunction(StaticFunction, CheckedFunction):
    """Use in-memory IAT slots for both calls and tail calls.

    Let upstream take its ordinary indirect path (and its register barrier).
    The callee owns exactly one guest return slot, including for host tokens.
    """
    def __init__(self, tr, addr):
        self.iat_sites = []
        self.events = []
        self.avx = []
        super().__init__(tr, addr)

    def import_slot(self, instruction, op):
        slot = super().import_slot(instruction, op)
        if slot in self.pe.iat:
            if not self.iat_sites or self.iat_sites[-1][0] != instruction.address:
                self.iat_sites.append((instruction.address, slot))
            return None
        return slot

    def translate_instruction(self, instruction):
        if instruction.mnemonic.startswith("v") and any(
                g in instruction.groups for g in (X.X86_GRP_AVX, X.X86_GRP_AVX2,
                                                   X.X86_GRP_AVX512, X.X86_GRP_FMA, X.X86_GRP_FMA4)):
            self.avx.append(instruction.address)
        super().translate_instruction(instruction)

    def emit(self, statement):
        if "bad_insn(" in statement or "cpu_syscall_trap(" in statement:
            ins = self.current
            kind = ("trap" if ins.mnemonic in ("int3", "hlt", "ud2") else
                    "system" if "cpu_syscall_trap(" in statement else "unsupported")
            self.events.append([kind, ins.address, ins.mnemonic])
        super().emit(statement)


def lift_group(addrs):
    tr = upstream.TR
    stats, results = Counter(), []
    for addr in addrs:
        meta = dict(va=addr)
        tr.unsupported.clear()
        try:
            fn = LockedFunction(tr, addr)
            body = fn.gen_bound()
            check(fn.instructions, "No instructions decoded at entry")
            events = fn.events + [["decode", pc, "invalid"] for pc in fn.decode_errors]
            for target, source in DIRECT_MISS.findall(body):
                events.append(["missing_direct", int(source, 16), target])
            check(Counter(v for kind, _, v in events if kind == "unsupported") == tr.unsupported,
                  "Unsupported instruction accounting disagreement")
            data = (body.rstrip() + "\n").encode()
            check(not FORBIDDEN.search(data), "Unbound dispatch in emitter output")
            counts = Counter(i.mnemonic for i in fn.instructions)
            metrics = dict(instructions=len(fn.instructions), guest_bytes=sum(i.size for i in fn.instructions),
                           jump_tables=len(fn.tables), indirect_calls=len(fn.sites),
                           iat_sites=len(fn.iat_sites))
            stats.update(metrics)
            stats.update({s: counts[s] for s in ("cpuid", "rdtsc", "xgetbv")})
            meta.update(metrics, events=events, avx=fn.avx, c_bytes=len(data),
                        c_sha256=digest(data), indirect_rips=fn.sites, iat=fn.iat_sites)
        except Exception as exc:
            # Preserve every failure in local logs. No synthetic return body.
            data = b""
            meta.update(events=[["emitter", addr, type(exc).__name__]],
                        error=traceback.format_exc(), c_bytes=0)
            stats["failed"] += 1
        results.append((meta, data))
    return results, stats


def registration(modules):
    lines = ['#include "r_bridge.h"']
    descriptors = []
    for index, (meta, addresses) in enumerate(modules):
        lines.extend(f"void F_{a:x}(CPU *);" for a in addresses)
        lines.append(f"static const RStaticEntry code_{index}[] = {{")
        lines.extend(f"  {{0x{a-meta['base']:x}u, F_{a:x}}}," for a in addresses)
        lines.append("};")
        fields = [json.dumps(meta["name"]), json.dumps(meta["sha256"]), hex(meta["preferred"])+"ull",
                  hex(meta["base"])+"ull", str(meta["size"]), str(meta["entry"]-meta["base"]),
                  str(meta["dir64"]), str(meta["pdata"]), str(len(addresses)), f"code_{index}"]
        descriptors.append("  {" + ", ".join(fields) + "},")
    lines.extend(["const RModuleSpec r_catalog[] = {", *descriptors, "};",
                  f"const unsigned r_catalog_count = {len(modules)};", ""])
    return "\n".join(lines).encode()


class Shards:
    def __init__(self, folder, profile):
        self.folder, self.profile = folder, profile
        self.normal = "-O1" if profile == "tew1_exe" else "-O2"
        self.files, self.bodies, self.modules = [], [], []
        self.size = 0
        self.stats, self.issues, self.events, self.avx = Counter(), [], Counter(), set()
        self.last = 0
        self.largest = 0
        self.row_count = 0

    def write(self, data, name, opt, reason, count):
        put(self.folder / name, data)
        self.files.append(dict(file=name, sha256=digest(data), bytes=len(data), optimization=opt,
                               reason=reason, functions=count))

    def flush(self, opt=None, reason="batch"):
        if not self.bodies:
            return
        content = b"\n".join(self.bodies)
        # Only declare references needed by this shard. Re-parsing 84k+
        # declarations in each TU is particularly expensive on Windows.
        decls = b"".join(b"void F_" + a + b"(CPU *);\n" for a in sorted(set(PROTOTYPE.findall(content))))
        self.write(HEAD + decls + content, f"code_{len(self.files):05d}.c", opt or self.normal,
                   reason, len(self.bodies))
        self.bodies.clear()
        self.size = 0

    def module(self, meta, groups, index):
        addresses = []
        self.modules.append((meta, addresses))
        for count, (results, metrics) in enumerate(groups, 1):
            waterline()
            self.stats.update(metrics)
            for row, data in results:
                self.row_count += 1
                a = row["va"]
                check(a > self.last, "Out-of-order or duplicate static target")
                self.last = a
                row["module"] = meta["name"]
                if row["events"]:
                    self.issues.append(row)
                    self.events.update(e[0] for e in row["events"])
                if data:
                    addresses.append(a)
                    self.avx.update(row["avx"])
                    size = len(data)
                    self.largest = max(self.largest, size)
                    giant = size >= POLICY["o0_bytes"] or row["instructions"] >= POLICY["o0_instructions"]
                    medium = self.normal == "-O2" and size >= POLICY["o1_bytes"]
                    if (giant or medium or self.size + size > POLICY["shard_bytes"] or
                            len(self.bodies) >= POLICY["shard_functions"]):
                        self.flush()
                    row["shard"] = len(self.files)
                    self.bodies.append(data)
                    self.size += size + 1
                    if giant or medium:
                        self.flush("-O0" if giant else "-O1", "giant" if giant else "large")
                index.write(encode(row))
            if count % 50 == 0:
                print("lifted", self.row_count, "shards", len(self.files), "events", dict(self.events), flush=True)
        self.flush()

    def finish(self, key):
        self.write(registration(self.modules), "registry.c", "-O0", "registry", 0)
        save(self.folder / "issues.json", self.issues)
        summary = dict(R_BUILD_KEY=key, files=self.files, counts=self.stats, events=self.events,
                       functions_with_events=len(self.issues), entries=self.row_count,
                       emitted=sum(len(v) for _, v in self.modules), largest_body_bytes=self.largest,
                       avx_in_cfg=sorted(self.avx), functions_sha256=file_hash(self.folder / "functions.jsonl"),
                       issues_sha256=file_hash(self.folder / "issues.json"))
        save(self.folder / "manifest.json", summary)
        return summary
