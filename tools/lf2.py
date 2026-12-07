#!/usr/bin/env python3
"""LF2 ("LEAF256") image decoder for ToHeart (LVNS3).

Header (little endian):
  0x00 "LEAF256\\0"
  0x08 u16 x, u16 y        draw position on the 640x480 screen
  0x0C u16 w, u16 h
  0x10 u16 data_offset     = 0x18 + npal*3
  0x12 u16 transparent     palette index, 0xFFFF = opaque image
  0x14 u16 (0)
  0x16 u16 npal            number of palette entries
  0x18 npal * (B, G, R)
  data_offset: LZSS stream
LZSS: 4096-byte ring, write position starts at 0xFEE, ring initially 0xFF.
  flag byte read MSB first; bit 0 = literal byte (stored as-is),
  bit 1 = back reference: two bytes, both inverted (^0xFF):
      a, b -> ring_pos = (a >> 4) | (b << 4), length = (a & 0x0F) + 3
Decoded byte v gives palette index 255 - v. Rows are stored bottom-up.
"""
import struct, sys, os

def parse_header(d):
    assert d[:8] == b'LEAF256\0', 'not LF2'
    x, y, w, h, doff, trans, _, npal = struct.unpack_from('<8H', d, 8)
    pal = [(d[0x18 + i*3 + 2], d[0x18 + i*3 + 1], d[0x18 + i*3]) for i in range(npal)]  # -> RGB
    return dict(x=x, y=y, w=w, h=h, doff=doff, trans=None if trans == 0xFFFF else trans, pal=pal)

def lzss(src, need):
    ring = bytearray(b"\xff" * 4096); r = 0xFEE; out = bytearray(); i = 0; n = len(src)
    while i < n and len(out) < need:
        f = src[i]; i += 1
        for b in range(7, -1, -1):
            if i >= n or len(out) >= need: break
            if not (f >> b) & 1:
                c = src[i]; i += 1
                out.append(c); ring[r] = c; r = (r + 1) & 0xFFF
            else:
                a = src[i] ^ 0xFF; c2 = src[i + 1] ^ 0xFF; i += 2
                off = (a >> 4) | (c2 << 4)
                for k in range((a & 0xF) + 3):
                    c = ring[(off + k) & 0xFFF]
                    out.append(c); ring[r] = c; r = (r + 1) & 0xFFF
    return out[:need]

def decode(d):
    """Returns header dict plus 'pixels': top-down palette indices, w*h bytes."""
    hd = parse_header(d)
    w, h = hd['w'], hd['h']
    raw = lzss(d[hd['doff']:], w * h)
    idx = bytes(255 - v for v in raw)
    hd['pixels'] = b''.join(idx[(h - 1 - yy) * w:(h - yy) * w] for yy in range(h))
    return hd

def to_png(d, path):
    from PIL import Image
    hd = decode(d)
    im = Image.frombytes('P', (hd['w'], hd['h']), hd['pixels'])
    flat = [c for rgb in hd['pal'] for c in rgb]
    im.putpalette(flat + [0] * (768 - len(flat)))
    if hd['trans'] is not None:
        im.info['transparency'] = hd['trans']
    im.save(path)

if __name__ == '__main__':
    if len(sys.argv) < 3:
        print('usage: lf2.py OUTDIR FILE.LF2 ...'); sys.exit()
    out = sys.argv[1]; os.makedirs(out, exist_ok=True)
    for p in sys.argv[2:]:
        dst = os.path.join(out, os.path.splitext(os.path.basename(p))[0] + '.png')
        if os.path.exists(dst): continue
        to_png(open(p, 'rb').read(), dst)
