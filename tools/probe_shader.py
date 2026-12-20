"""Compile the project-authored triangle shaders with Windows D3DCompiler."""
import ctypes as c
import struct
from build_renderer import check

PTR=c.c_void_p
STR=c.c_char_p


def blob(p):
    if not p.value:
        return b""
    vt=c.cast(p,c.POINTER(c.POINTER(PTR))).contents
    try:
        addr=c.WINFUNCTYPE(PTR,PTR)(vt[3])(p)
        n=c.WINFUNCTYPE(c.c_size_t,PTR)(vt[4])(p)
        return c.string_at(addr,n)
    finally:
        c.WINFUNCTYPE(c.c_uint,PTR)(vt[2])(p)


def compile_request(job):
    flags,extra=struct.unpack_from("<II",job)
    entry,profile,name,src=job[8:].split(b"\0",3)
    check(0<len(entry)<128 and 0<len(profile)<32 and len(name)<512 and 0<len(src)<=4<<20,
            "Invalid offline shader job")
    fn=c.WinDLL("d3dcompiler_47.dll", winmode=0x800).D3DCompile
    fn.argtypes=[PTR,c.c_size_t,STR,PTR,PTR,STR,STR,c.c_uint,c.c_uint,c.POINTER(PTR),c.POINTER(PTR)]
    fn.restype=c.c_int32
    out,err=PTR(),PTR()
    hr=fn(src,len(src),name or None,None,None,entry,profile,flags,extra,c.byref(out),c.byref(err))
    code,diagnostic=blob(out),blob(err)
    check(hr==0 and code[:4]==b"DXBC" and len(code)>=32 and
            struct.unpack_from("<I",code,24)[0]==len(code),f"Shader compiler {hr:#x}: {diagnostic[:200]!r}")
    return code
