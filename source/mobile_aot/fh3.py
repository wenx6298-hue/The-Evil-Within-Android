"""Supplement the pinned catalog with verified FH3 leaf cleanup actions only."""
import struct
import capstone as cs
from capstone import x86 as x
import r_host as g
from r_catalog import init_worker
from r_emit import HEAD, PROTOTYPE, lift_group

# Primary ranges in the observed StackWalk64 path. In particular, the
# unwind map of 0x2c8e50 supplied the actual miss at 0x1327c90.
OWNERS = {0x33050, 0x2c8e50, 0x346410, 0xcc1350}

# Verified stack from the installed game at the D3D compiler load failure.
# 0x131c5a0 is state 0 of 0x1cf6c0. Review direct-only leaf routines
# separately from the FH3 actions. All must have a proven incoming edge.
P4_OWNERS = {0x65150,0x75120,0x1c0940,0x1cf6c0,0x1e21e0,0x23d1b0,0x38e330,0x39f780}
P4_OWNERS.update({0x46260,0x315470,0x7b400,0x7b890})
P4_LEAVES = {
    0x74230: (11, ["cmp","jne","repz ret"], 0x96d3d0),
    0x2fca0: (10, ["mov","mov","jmp"], None),
    0x21ecb0: (7, ["mov","jmp"], 0x7b9b00),
    0x1df6c0: (24, ["mov","lock or","mov","mov","ret"], None),
    0x1df6e0: (15, ["mov","lock or","mov","ret"], None),
}


def discover(doc):
    meta = doc["meta"]
    base = meta["base"]
    code = g.GAME.read_bytes()
    g.check(g.digest(code)==g.EXE_SHA==meta["sha256"],"FH3 image identity")
    original = dict(doc["regions"])

    def read(rva,n,execute=False):
        for _,va,_,off,size,flags in meta["sections"]:
            delta=base+rva-va
            if 0<=delta<=size-n and (not execute or flags & 0x20000000):
                return code[off+delta:off+delta+n]
        raise ValueError(f"Invalid PE range {rva:#x}+{n}")

    def word(rva):
        return int.from_bytes(read(rva,4),"little")

    md=cs.Cs(cs.CS_ARCH_X86,cs.CS_MODE_64)
    md.detail=True
    pdata=next(sec[1]-base for sec in meta["sections"] if sec[0]==".pdata")
    added={}
    owners=set()
    expected=OWNERS | (P4_OWNERS if g.VERSION_CODE>=2 else set())
    for start,end,uw in struct.iter_unpack("<III",read(pdata,meta["pdata"]*12)):
        if start not in expected:
            continue
        owners.add(start)
        hdr=word(uw)
        g.check(hdr&7==1 and hdr&24 and not hdr&32,"Expected primary EH row")
        tail=uw+4+((hdr>>16&255)+1)//2*4
        fi=word(tail+4)
        g.check(word(fi) in range(0x19930520,0x19930523),"Expected FH3")
        count,actions=word(fi+4),word(fi+8)
        for i in range(count):
            state,rva=struct.unpack("<iI",read(actions+8*i,8))
            g.check(-1<=state<i,"Invalid FH3 state")
            if not rva or base+rva in original:
                continue
            # Frame-relative address, optional member displacement in the
            # second engine initialization's FH3 owner, then a known tail.
            raw=read(rva,19,True)
            ins=list(md.disasm(raw,base+rva,count=2))
            if start==0x46260 and ins[1].mnemonic=="add":
                ins=list(md.disasm(raw,base+rva,count=3))
                g.check(len(ins)==3 and ins[1].operands[0].reg==x.X86_REG_RCX and
                        ins[1].operands[1].type==x.X86_OP_IMM and
                        ins[1].operands[1].imm in (8,0x130),"Invalid cleanup member")
            raw=raw[:sum(k.size for k in ins)]
            g.check(len(ins) in (2,3) and ins[0].mnemonic in ("lea","mov") and
                    ins[0].operands[0].reg==x.X86_REG_RCX and ins[0].operands[1].type==x.X86_OP_MEM and
                    ins[0].operands[1].mem.base==x.X86_REG_RDX and not ins[0].operands[1].mem.index and
                    ins[-1].mnemonic=="jmp" and ins[-1].operands[0].type==x.X86_OP_IMM and
                    (ins[-1].operands[0].imm in original or ins[-1].operands[0].imm==base+0x346160 or
                     (g.VERSION_CODE>=2 and ins[-1].operands[0].imm-base in P4_LEAVES))
                    and sum(k.size for k in ins)==len(raw),
                    f"Review additional cleanup {rva:#x}")
            added[rva]=dict(owner=hex(start),state=i,target=hex(ins[-1].operands[0].imm-base),
                            bytes=len(raw),instructions=len(ins),sha256=g.digest(raw))
    # This second, direct-only leaf is shared by two of the cleanup actions.
    raw=read(0x346160,15,True)
    ins=list(md.disasm(raw,base+0x346160))
    g.check(0x346160+base not in original and [i.mnemonic for i in ins]==["lea","mov","jmp"] and
            ins[0].operands[1].mem.base==x.X86_REG_RIP and ins[1].operands[0].mem.base==x.X86_REG_RCX and
            ins[2].operands[0].imm==base+0xcc1670 and base+0xcc1670 in original and
            any(v["target"]=="0x346160" for v in added.values()),"Unverified direct cleanup tail")
    added[0x346160]=dict(owner="0x132a1e8",target="0xcc1670",bytes=15,instructions=3,sha256=g.digest(raw))
    if g.VERSION_CODE>=2:
        g.check(added[0x1310f70]["owner"]=="0x7b890" and added[0x1310f70]["state"]==0 and
                added[0x1310f70]["target"]=="0x366570","Incorrect title cleanup target")
        g.check(added[0x1310f50]["owner"]=="0x7b400" and added[0x1310f50]["state"]==0 and
                added[0x1310f50]["target"]=="0x366570","Incorrect map cleanup target")
        g.check(added[0x130b1af]["owner"]=="0x46260" and added[0x130b1af]["state"]==3 and
                added[0x130b1af]["target"]=="0x2fbc0","Incorrect audio unwind target")
        g.check(added[0x131c5a0]["owner"]=="0x1cf6c0" and added[0x131c5a0]["state"]==0 and
                added[0x131c5a0]["target"]=="0x366570","Incorrect D3D unwind target")
        for rva,(n,ops,target) in P4_LEAVES.items():
            parents=[k for k,v in added.items() if v["target"]==hex(rva)]
            raw=read(rva,n,True)
            ins=list(md.disasm(raw,base+rva))
            g.check(parents and rva+base not in original and [i.mnemonic for i in ins]==ops and
                    sum(i.size for i in ins)==n,f"Leaf boundary {rva:#x}")
            if target is not None:
                edge=next(i for i in ins if i.group(cs.CS_GRP_JUMP))
                g.check(edge.operands[0].type==x.X86_OP_IMM and edge.operands[0].imm==base+target
                        and base+target in original,"Unknown static leaf edge")
            elif rva==0x2fca0:
                g.check(ins[-1].operands[0].mem.base==x.X86_REG_RAX and
                        ins[-1].operands[0].mem.disp==8,"Unverified virtual tail")
            added[rva]=dict(owner=hex(parents[0]),target=hex(target) if target else ops[-1],
                            bytes=n,instructions=len(ins),sha256=g.digest(raw))
    g.check(owners==expected and added[0x1327c90]["target"]=="0x366570","Missing verified cleanup")
    return added
