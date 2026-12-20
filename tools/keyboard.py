"""Snapshot the build thread's keyboard mapping without reading any key state."""
import ctypes as c


def generate(g):
    u = c.WinDLL("user32")
    u.GetKeyboardLayout.restype = c.c_void_p
    h = c.c_void_p(u.GetKeyboardLayout(0))
    u.MapVirtualKeyExA.restype = c.c_uint
    u.VkKeyScanExA.restype = c.c_short
    vk = [u.VkKeyScanExA(i, h) for i in range(256)]
    rows = [[u.MapVirtualKeyExA(i | ext, mode, h) for i in range(256)]
            for ext in (0, 0xe000, 0xe100) for mode in range(5)]
    g.check(h.value and rows[0][65] and rows[1][rows[0][65]] == 65 and vk[97] == 65,
            "Win32 Latin keyboard mapping required")
    def data(values):
        return "{" + ",".join(map(str, values)) + "}"
    out = f"static const uint64_t layout={h.value:#x}ull;\n"
    out += "static const int16_t vk[256]=" + data(vk) + ";\n"
    out += "static const uint32_t mapping[15][256]={\n" + ",\n".join(map(data, rows)) + "};\n"
    # Synthetic states only. Flag 4 leaves Windows' composition state alone.
    translations = []
    for mask in range(32):
        state = (c.c_ubyte*256)()
        for bit, key in enumerate((16, 17, 18, 20, 144)):
            if mask & (1 << bit):
                state[key] = 128 if bit < 3 else 1
        row = []
        for key, scan in enumerate(rows[0]):
            buf = (c.c_uint16*8)()
            n = u.ToUnicodeEx(key, scan, state, buf, 8, 4, h) if scan else 0
            # Reject multi-character/dead-key paths in the adapter.
            row.append(buf[0] if n == 1 else 0 if not n else -1)
        translations.append(row)
    g.check(translations[0][65] == ord('a') and translations[1][65] == ord('A'), "Latin key tables")
    out += "static const int32_t characters[32][256]={\n" + ",\n".join(map(data, translations)) + "};\n"
    names = []
    for scan in range(512):
        buf = c.create_string_buffer(128)
        n = u.GetKeyNameTextA(scan << 16, buf, len(buf))
        names.append(data(buf.raw[:n+1]))
    out += "static const unsigned char key_names[512][128]={\n" + ",\n".join(names) + "};\n"
    g.put(g.GEN / "keyboard.inc", out.encode())
    return dict(hkl=hex(h.value), sha256=g.digest(out.encode()))
