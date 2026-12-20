"""Windows R_STATIC_LOCKED driver. Use --phase2 g2_r or --phase2 tew1_exe.

Reuses recomp64's discovery, function generator, register pass and tables. The
project owns scheduling and policy. No upstream edits, native substitutions,
instruction patches, multiprocessing inheritance or runtime fallback.
The original positional interface preserves the G1 import-free regression.
"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import re
import shutil
import sys
import tempfile

import pefile

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / "build/g1_r"
OUTPUT = ROOT / "generated/R/g1_r"
WIN64 = ROOT / "upstream/Recomp-Framework/win64"
INCLUDE = WIN64 / "runtime"  # root/runtime is a text symlink on Windows
sys.path.insert(0, str(WIN64 / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import recomp64 as upstream
from translator import postpasses

HEADER = ('#include "cpu.h"\n#include "funcs.h"\n#include "r_static.h"\n'
          '#pragma clang diagnostic ignored "-Wunused-label"\n')
FORBIDDEN = re.compile(r"\b(bad_insn|missing_func|unimpl_import|cpu_syscall_trap|call_ind|rt_native_enabled)\s*\(")


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def waterline():
    require(shutil.disk_usage(ROOT).free >= 40 * 1024**3, "Below 40 GiB waterline")


def sha(data):
    return hashlib.sha256(data).hexdigest()


def relative(path):
    return path.relative_to(ROOT).as_posix()


def check_pe(path):
    with pefile.PE(str(path)) as pe:
        opt = pe.OPTIONAL_HEADER
        require(pe.FILE_HEADER.Machine == 0x8664 and opt.Magic == 0x20B, "Expected AMD64 PE32+")
        require(not any(opt.DATA_DIRECTORY[i].Size for i in (1, 9, 13)),
                "Imports, PE TLS directories and delay imports need a module loader")
        # The pinned PE reader uses the virtual .pdata size. Reject a mismatch
        # instead of treating adjacent metadata as more function records.
        table = opt.DATA_DIRECTORY[3]
        pdata = pe.get_section_by_rva(table.VirtualAddress)
        require(pdata and pdata.Name.rstrip(b"\0") == b".pdata" and table.Size > 0
                and table.Size % 12 == 0 and pdata.VirtualAddress == table.VirtualAddress
                and pdata.Misc_VirtualSize == table.Size, "Unbounded exception directory")
        return table.Size // 12


class StaticFunction(upstream.FuncGen):
    """Keep upstream CPU barriers and bind indirect sites to exact x64 RIPs."""

    def __init__(self, tr, address):
        super().__init__(tr, address)
        self.sites = []

    def emit(self, statement):
        if "call_ind(" in statement:
            require(statement.count("call_ind(") == 1 and "call_ind(c, t);" in statement,
                    "Review changed upstream dispatch form")
            self.sites.append(self.current.address)
        super().emit(statement)

    def system(self, instruction, mnemonic, ops):
        if mnemonic == "xgetbv":
            # Upstream emits literal 7 in codegen.py. Pass RCX explicitly,
            # before the register-caching pass, so the helper sees live state.
            self.emit("{ uint64_t xcr = r_xgetbv(c, (uint32_t)C.rcx, 0x%xull);"
                      " C.rax = (uint32_t)xcr; C.rdx = xcr >> 32; }" % instruction.address)
            return True
        return super().system(instruction, mnemonic, ops)

    def sse_rounding_and_mxcsr(self, mnemonic, ops):
        handled = super().sse_rounding_and_mxcsr(mnemonic, ops)
        if handled and mnemonic in ("roundps", "roundpd", "roundss", "roundsd") and ops[2].imm & 4:
            # ARM's ambient FPCR need not match guest RC. Bit 3 suppresses PE.
            require("nearbyint(" in self.lines[-1], "Review upstream MXCSR emission")
            helper = "r_round_quiet" if ops[2].imm & 8 else "sse_round"
            self.lines[-1] = self.lines[-1].replace("nearbyint(", helper + "(c, ")
        return handled

    def gen_bound(self):
        body = super().gen()
        # After cache_registers: call_ind is an upstream barrier, so GPR/XMM
        # state and the guest return address are already visible to the host.
        sites = iter(self.sites)
        body, count = re.subn(r"\bcall_ind\(c, t\);",
                               lambda _: f"r_call_ind(c, t, {next(sites):#x}ull);", body)
        require(count == len(self.sites), "Unbound indirect site")
        return body

    def gen(self):
        body = self.gen_bound()
        require(not FORBIDDEN.search(body) and self.instructions,
                f"Unsupported or incomplete static function {self.addr:#x}\n" +
                "\n".join(line for line in body.splitlines() if FORBIDDEN.search(line)))
        return body


class Emitter:
    """Bound ordinary shards by bytes. Capped functions always own their TU."""

    def __init__(self, out, args):
        self.out = out
        self.args = args
        self.files = {}
        self.functions = []
        self.bodies = []
        self.size = len(HEADER.encode())
        self.count = 0

    def put(self, name, data, opt=None):
        waterline()
        target = self.out / name
        require(target.resolve().parent == self.out, "Output redirection")
        if not target.exists() or target.read_bytes() != data:
            target.write_bytes(data)
        self.files[name] = dict(bytes=len(data), sha256=sha(data))
        if opt is not None:
            self.files[name]["optimization"] = opt

    def flush(self, opt="-O2"):
        if self.bodies:
            self.put(f"code_{self.count:04d}.c", HEADER.encode() + b"\n".join(self.bodies), opt)
            self.count += 1
            self.bodies.clear()
            self.size = len(HEADER.encode())

    def add(self, fn):
        body = (fn.gen().rstrip() + "\n").encode("utf-8")
        n = len(body)
        opt = "-O0" if n >= self.args.o0_bytes else "-O1" if n >= self.args.o1_bytes else "-O2"
        if opt != "-O2" or self.size + n + 1 > self.args.shard_bytes:
            self.flush()
        self.functions.append(dict(va=hex(fn.addr), rva=hex(fn.addr - fn.pe.base),
                                   guest_bytes=sum(ins.size for ins in fn.instructions),
                                   instructions=len(fn.instructions), indirect_rips=list(map(hex, fn.sites)),
                                   c_bytes=n, c_sha256=sha(body), optimization=opt,
                                   shard=f"code_{self.count:04d}.c"))
        self.bodies.append(body)
        self.size += n + 1
        if opt != "-O2":
            self.flush(opt)


def lift(args):
    waterline()
    image, out = args.image.resolve(strict=True), args.out.resolve()
    require(BUILD in image.parents and (out == OUTPUT or OUTPUT in out.parents or BUILD in out.parents),
            "This integration only accepts project-owned G1-R inputs and outputs")
    require(0 < args.o1_bytes <= args.o0_bytes and args.shard_bytes > len(HEADER),
            "Invalid optimization or shard budget")
    require(all((INCLUDE / name).is_file() for name in ("cpu.h", "tables.h")), "Missing Win64 headers")
    require(not (upstream.NATIVE or upstream.PROBES or upstream.PATCHES), "Non-static overrides")
    pdata_count = check_pe(image)
    out.mkdir(exist_ok=True, parents=True)
    emit = Emitter(out, args)
    # Only this process owns TR. Never enter upstream's fork-based scheduler.
    postpasses.ABI_TRIM = False  # assembly is permitted to change all registers
    tr = upstream.TR = upstream.Translator(str(image))
    tr.use_ir = False
    tr.carry_flags = True
    tr.funcs = tr.funcs_set = set(tr.funcs)
    require(not tr.pe.iat and len(tr.pe.pdata) == pdata_count, "PE parser disagreement")
    opcodes = Counter()
    for address in sorted(tr.funcs_set):
        waterline()
        fn = StaticFunction(tr, address)
        emit.add(fn)
        opcodes.update(ins.mnemonic for ins in fn.instructions)
    emit.flush()
    require(not tr.unsupported and not tr.imports_used, f"Translation incomplete: {tr.unsupported}")
    # Use the primary-image tables even when the fixture has a DLL header.
    # Normalize upstream's native CRLF output before accounting and hashing.
    with tempfile.TemporaryDirectory(dir=BUILD, prefix="tables-") as tmp:
        upstream.write_funcs_header(tmp, [])
        upstream.write_exe_tables(tmp, tr.pe, [])
        for name in ("funcs.h", "tables.c"):
            data = (Path(tmp) / name).read_text(encoding="ascii").encode("ascii")
            require(b"weak" not in data, "No weak imports allowed")
            emit.put(name, data, "-O1" if name.endswith(".c") else None)
    inputs = [Path(__file__).resolve(), INCLUDE / "cpu.h", INCLUDE / "tables.h",
              WIN64 / "tools/recomp64.py", WIN64 / "tools/pe.py"]
    inputs.extend(sorted((WIN64 / "tools/translator").glob("*.py")))
    manifest = dict(schema=1, route="R_STATIC_LOCKED", scheduler="serial", abi_trim=False,
                    runtime_include=relative(INCLUDE), pe_sha256=sha(image.read_bytes()),
                    base=hex(tr.pe.base), loaded_sha256=tr.pe.loaded_sha256, image_size=tr.pe.size,
                    instruction_counts=dict(opcodes), unsupported={}, functions=emit.functions,
                    limits=dict(o1_bytes=args.o1_bytes, o0_bytes=args.o0_bytes, shard_bytes=args.shard_bytes),
                    sources={relative(p): sha(p.read_bytes()) for p in inputs}, files=dict(emit.files))
    payload = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode("utf-8")
    emit.put("manifest.json", payload)
    print(f"{len(emit.functions)} functions, {sum(opcodes.values())} instructions, {emit.count} shards,"
          f" unsupported=0, manifest SHA-256={sha(payload)}")


if __name__ == "__main__":
    require(sys.platform == "win32" and sys.flags.isolated and sys.dont_write_bytecode,
            "Run with Windows CPython -I -B")
    if "--phase2" in sys.argv:
        from r_scale import main
        raise SystemExit(main())
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("--out", type=Path, default=OUTPUT)
    parser.add_argument("--o1-bytes", type=int, default=32 * 1024)
    parser.add_argument("--o0-bytes", type=int, default=256 * 1024)
    parser.add_argument("--shard-bytes", type=int, default=512 * 1024)
    lift(parser.parse_args())
