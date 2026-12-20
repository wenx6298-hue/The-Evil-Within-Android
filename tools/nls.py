"""Capture the build machine's single-code-unit Win32 NLS profile (local only)."""
import ctypes as C
import sys
import theme as desktop


def generate(g):
    kernel = C.WinDLL("kernel32", use_last_error=True)
    size = 65536
    plain = (C.c_uint16 * size)(*range(size))
    result = (C.c_uint16 * size)()
    pages = {}
    lines = []
    for name, flags in [("c1", 1), ("c2", 2), ("c3", 4), ("lower", 256), ("upper", 512)]:
        if flags < 256:
            g.check(kernel.GetStringTypeW(flags, plain, size, result), "CType table")
        else:
            g.check(kernel.LCMapStringEx("en-US", flags, plain, size, result, size,
                                        None, None, 0) == size, "Case table")
        indices = []
        for i in range(0, size, 256):
            vals = result[i:i+256]
            if flags >= 256:
                vals = [(v - (i+j)) & 0xffff for j,v in enumerate(vals)]
            indices.append(pages.setdefault(tuple(vals), len(pages)))
        lines.append("static const uint16_t w_" + name + "[]={"+",".join(map(str,indices))+"};")
    lines.append("static const uint16_t w_table[][256]={")
    for page in pages:
        lines.append("{"+",".join(map(str,page))+"},")
    lines.append("};")
    src = ("\n".join(lines)+"\n").encode("ascii")
    g.put(g.GEN/"nls.inc", src)
    # A fixed Win32 desktop theme for non-client metrics. Window dimensions,
    # refresh and monitor count come from the active Android surface.
    user = C.WinDLL("user32")
    user.GetSysColorBrush.restype = C.c_void_p
    colors = [user.GetSysColor(i) if user.GetSysColorBrush(i) else -1 for i in range(31)]
    sizes = [user.GetSystemMetrics(i) if i in {2,3,4,5,6,7,8,9,10,11,12,13,14,15,18,20,21,
             28,29,30,31,32,33,34,35,36,37,38,39,45,46,49,50,51,52,53,54,55,56,57,58,
             59,60,68,69,71,72,83,84,92} else -1 for i in range(93)]
    theme = ("static const int colors[]={" + ",".join(map(str, colors)) + "};\n" +
             "static const int sizes[]={" + ",".join(map(str, sizes)) + "};\n").encode()
    g.put(g.GEN/"theme.inc", theme)
    gdi=desktop.capture(user, g.check)
    g.put(g.GEN/"fonts.inc",gdi)
    return dict(locale="en-US", build=sys.getwindowsversion().build,
                pages=len(pages), sha256=g.digest(src), theme_sha256=g.digest(theme+gdi))
