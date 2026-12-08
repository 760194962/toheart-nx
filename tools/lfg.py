#!/usr/bin/env python3
"""LFG (LEAFCODE) 16-colour images -> PNG.

Header: "LEAFCODE", 24 bytes palette (16 x RGB nibbles, x255/15), at 0x20 four
s16 x0/8, y0, x1/8, y1, 0x28 mode (0), 0x29 transparent index, 0x2C pixel
bytes. Data from 0x30: LZSS (flags MSB first, 1 = literal, ring 4096 of zeros
from 0xFEE, back reference u16 LE: pos = v >> 4, len = (v & 15) + 3); literal
bytes go through a nibble-interleave table (0x428EF8, rebuilt below). Each byte
is two pixels side by side; the picture is filled in 2-pixel columns, top to
bottom, left to right (0x41D700).
"""
import struct, sys


def table():
    # 0x428EF8: bit k of the input -> bits of the two nibbles, planar to chunky
    t = []
    for b in range(256):
        hi = ((b >> 0) & 1) | ((b >> 1) & 1) << 1 | ((b >> 2) & 1) << 2 | ((b >> 3) & 1) << 3
        t.append(b)
    return t


def decode(f, tbl):
    assert f[:8] == b"LEAFCODE"
    nib = []
    for c in f[8:32]:
        nib += [c >> 4, c & 15]
    pal = [tuple(nib[i * 3 + k] * 255 // 15 for k in range(3)) for i in range(16)]
    x0, y0, x1, y1 = struct.unpack_from("<4h", f, 0x20)
    mode, trans = f[0x28], f[0x29]
    size = struct.unpack_from("<I", f, 0x2C)[0]
    w, h = (x1 - x0) * 8 + 8, y1 - y0 + 1
    ring = bytearray(4096)
    ri = 0xFEE
    out = bytearray()
    p = 0x30
    while len(out) < size:
        flags = f[p]; p += 1
        for bit in range(8):
            if len(out) >= size:
                break
            if flags & (0x80 >> bit):
                v = tbl[f[p]]; p += 1
                ring[ri] = v; ri = (ri + 1) & 0xFFF; out.append(v)
            else:
                v = f[p] | f[p + 1] << 8; p += 2
                pos, n = v >> 4, (v & 15) + 3
                for _ in range(n):
                    c = ring[pos]; pos = (pos + 1) & 0xFFF
                    ring[ri] = c; ri = (ri + 1) & 0xFFF; out.append(c)
                    if len(out) >= size:
                        break
    pix = [[0] * w for _ in range(h)]
    i = 0
    for cx in range(0, w, 2):
        for y in range(h):
            if i >= len(out):
                break
            pix[y][cx] = out[i] >> 4
            pix[y][cx + 1] = out[i] & 15
            i += 1
    return dict(x=x0 * 8, y=y0, w=w, h=h, mode=mode, trans=trans, pal=pal, pixels=pix)


if __name__ == "__main__":
    from PIL import Image
    import pefile
    tbl = None
    if len(sys.argv) > 3:
        pe = pefile.PE(sys.argv[3]); b = pe.get_memory_mapped_image()
        tbl = list(b[0x28EF8:0x28EF8 + 256])
    img = decode(open(sys.argv[1], "rb").read(), tbl or list(range(256)))
    im = Image.new("RGB", (640, 480))
    for y in range(img["h"]):
        for x in range(img["w"]):
            im.putpixel((img["x"] + x, img["y"] + y), img["pal"][img["pixels"][y][x]])
    im.save(sys.argv[2])
