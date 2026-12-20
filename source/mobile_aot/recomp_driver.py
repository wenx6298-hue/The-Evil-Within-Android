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

import recomp64 as upstream
from translator import postpasses

def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def waterline():
    require(shutil.disk_usage("C:\\").free >= 40 * 1024**3, "Below C: 40 GiB waterline")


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
