#!/usr/bin/env python3
"""LEAFPACK (Leaf Visual Novel Series: Shizuku / Kizuato / ToHeart) unpacker.

Layout:
  0x00  "LEAFPACK"
  0x08  u16 file count (n)
  0x0A  file data ...
  EOF - n*24: file table, n entries of 24 bytes:
        name[8] ext[3] pad[1]  (space padded)
        u32 offset, u32 size, u32 next_offset
All of the table and each file's data are encrypted: plain = enc - key[i % 11],
where i restarts at 0 for the table and for each file.
The key is derived from the table itself (derive_key); it is not stored here.
"""
import struct, sys, os

def derive_key(data):
    """Recover the 11-byte key from known plaintext in the first two table
    entries (entry 0 at offset 0x0A, zero pad bytes, first sizes < 64 KiB)."""
    n = struct.unpack_from('<H', data, 8)[0]
    t = data[-n * 24:]
    k = [0] * 11
    def setk(pos, plain): k[pos % 11] = (t[pos] - plain) & 0xFF
    for pos, plain in ((11, 0), (12, 0x0A), (13, 0), (14, 0), (15, 0),
                       (18, 0), (19, 0), (35, 0), (38, 0), (39, 0)):
        setk(pos, plain)
    lo = (t[36] - k[36 % 11]) & 0xFF; hi = (t[37] - k[37 % 11]) & 0xFF
    setk(20, lo); setk(21, hi)
    return bytes(k)

def decrypt(b, key):
    k = len(key)
    return bytes((x - key[i % k]) & 0xff for i, x in enumerate(b))

def read_table(data, key):
    assert data[:8] == b'LEAFPACK', 'not a LEAFPACK'
    n = struct.unpack_from('<H', data, 8)[0]
    t = decrypt(data[-n * 24:], key)
    ents = []
    for i in range(n):
        e = t[i * 24:(i + 1) * 24]
        name = e[:8].rstrip(b' ').decode('ascii')
        ext = e[8:11].rstrip(b' ').decode('ascii')
        off, size, nxt = struct.unpack_from('<III', e, 12)
        ents.append((f'{name}.{ext}' if ext else name, off, size))
    return ents

def encrypt(b, key):
    k = len(key)
    return bytes((x + key[i % k]) & 0xff for i, x in enumerate(b))

def pack(names, read, key):
    """names: list in table order; read(name)->plain bytes. Returns PAK bytes."""
    out = bytearray(b'LEAFPACK' + struct.pack('<H', len(names)))
    tbl = bytearray()
    for name in names:
        b = read(name)
        n, _, e = name.partition('.')
        off = len(out)
        out += encrypt(b, key)
        tbl += n.ljust(8).encode() + e.ljust(3).encode() + b'\0'
        tbl += struct.pack('<III', off, len(b), off + len(b))
    return bytes(out + encrypt(bytes(tbl), key))

def main():
    if len(sys.argv) >= 2 and sys.argv[1] == 'pack':
        # leafpack.py pack ORIGINAL_PAK INDIR OUT_PAK [KEYNAME]  (keeps original file order)
        orig, indir, outp = sys.argv[2:5]
        od = open(orig, 'rb').read(); key = derive_key(od)
        names = [e[0] for e in read_table(od, key)]
        data = pack(names, lambda n: open(os.path.join(indir, n), 'rb').read(), key)
        open(outp, 'wb').write(data); print(f'{outp}: {len(names)} files'); return
    if len(sys.argv) < 3:
        print('usage: leafpack.py PAK OUTDIR | leafpack.py pack ORIG_PAK INDIR OUT_PAK'); return
    pak, out = sys.argv[1], sys.argv[2]
    data = open(pak, 'rb').read()
    key = derive_key(data)
    os.makedirs(out, exist_ok=True)
    ents = read_table(data, key)
    for name, off, size in ents:
        with open(os.path.join(out, name), 'wb') as f:
            f.write(decrypt(data[off:off + size], key))
    print(f'{pak}: {len(ents)} files -> {out}')

if __name__ == '__main__':
    main()
