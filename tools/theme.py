"""Win32 UI metrics for the diagnostic desktop. No font or glyph data."""
import ctypes as C
import struct



def array(data):
    return "{" + ",".join(map(str, data)) + "}"


def capture(user, check):
    ptr, uint, integer = C.c_void_p, C.c_uint, C.c_int
    gdi = C.WinDLL("gdi32", use_last_error=True)
    def proto(dll, name, ret, *args):
        api = getattr(dll, name)
        api.argtypes, api.restype = list(args), ret
        return api

    getdc = proto(user, "GetDC", ptr, ptr)
    releasedc = proto(user, "ReleaseDC", integer, ptr, ptr)
    spi = proto(user, "SystemParametersInfoA", integer, uint, uint, ptr, uint)
    stock = proto(gdi, "GetStockObject", ptr, integer)
    get = proto(gdi, "GetObjectA", integer, ptr, integer, ptr)
    select = proto(gdi, "SelectObject", ptr, ptr, ptr)
    metrics = proto(gdi, "GetTextMetricsA", integer, ptr, ptr)
    font = proto(gdi, "CreateFontIndirectA", ptr, ptr)
    destroy = proto(gdi, "DeleteObject", integer, ptr)
    charset = proto(gdi, "GetTextCharsetInfo", integer, ptr, ptr, uint)
    buf = C.create_string_buffer(344)
    uint.from_buffer(buf).value = 344
    check(spi(41,344,buf,0), "NONCLIENTMETRICSA")
    names = [buf.raw[i:i+60] for i in (24,92,160,220,280)]
    lines = ["static const uint8_t w_nonclient[344]="+array(buf.raw)+";"]
    flags = []
    for code in (0x1002,0x1012,0x100a):
        v=uint()
        check(spi(code,0,C.byref(v),0), "SPI query")
        flags.append(v.value)
    lines.append("static const uint32_t w_spi[]="+array(flags)+";")
    dc = getdc(None)
    check(dc, "Win32 display DC")
    try:
        lines.append("static const Stock w_stock[]={")
        for index in (0,1,2,3,4,5,6,7,8,10,11,12,13,14,16,17,18,19):
            raw = C.create_string_buffer(60)
            h = stock(index)
            n = get(h, 60, raw)
            check(n in (16,60), "Stock GDI descriptor")
            if n==60: names.append(raw.raw)
            kind = 2 if index<=5 or index==18 else 1 if index<=8 or index==19 else 6
            lines.append("{%d,%d,%s},"%(index,kind,array(raw.raw)))
        lines.append("};")
        lines.append("static const FontMetrics w_fonts[]={")
        samples = set(names)
        for face in (b"Arial",b"Tahoma",b"Segoe UI",b"MS Sans Serif"):
            samples.add(names[2][:28]+face.ljust(32,b"\0"))
        for lf in sorted(samples):
            for weight, italic in {(struct.unpack_from("<i",lf,16)[0],lf[20]),(400,0),(700,0),(400,1)}:
                for height in sorted({struct.unpack_from("<i",lf)[0],-11,-12,-14,-16}):
                    desc=bytearray(lf)
                    struct.pack_into("<i",desc,0,height)
                    struct.pack_into("<iB",desc,16,weight,italic)
                    h=font(bytes(desc))
                    check(h,"Font metrics")
                    old=select(dc,h)
                    try:
                        tm=C.create_string_buffer(56)
                        fs=C.create_string_buffer(24)
                        check(old and metrics(dc,tm),"Win32 TEXTMETRICA")
                        cs=charset(dc,fs,0)
                        lines.append("{%s,%s,%s,%d},"%(array(desc),array(tm.raw),array(fs.raw),cs))
                    finally:
                        if old: select(dc,old)
                        destroy(h)
        lines.append("};")
    finally:
        releasedc(None,dc)
    return ("\n".join(lines)+"\n").encode()
