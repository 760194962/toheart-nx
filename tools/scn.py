#!/usr/bin/env python3
"""ToHeart SCN container.
File: 16-byte header (u16 1, u16 nblocks?, zeros), then blocks:
  u32 decompressed_size, LZSS stream (same LZSS as LF2).
Decompressed bytes are inverted (^0xFF). Each block = u16 count, u16 offsets[count+1], data.
"""
import struct
def lzss(src, need):
    ring=bytearray(b"\xff"*4096); r=0xFEE; out=bytearray(); i=0
    while len(out)<need:
        f=src[i]; i+=1
        for b in range(7,-1,-1):
            if len(out)>=need: break
            if not (f>>b)&1:
                c=src[i]; i+=1; out.append(c); ring[r]=c; r=(r+1)&0xFFF
            else:
                a=src[i]^0xFF; c2=src[i+1]^0xFF; i+=2
                off=(a>>4)|(c2<<4)
                for k in range((a&0xF)+3):
                    c=ring[(off+k)&0xFFF]; out.append(c); ring[r]=c; r=(r+1)&0xFFF
    return out,i
def blocks(d):
    res=[]; p=16
    while p+4<=len(d):
        n=struct.unpack_from('<I',d,p)[0]
        if n==0: break
        o,used=lzss(d[p+4:],n)
        res.append(bytes(x^0xFF for x in o)); p=(p+4+used+15)&~15  # blocks are 16-byte aligned
    return res
def entries(blk):
    n=struct.unpack_from('<H',blk,0)[0]
    offs=list(struct.unpack_from(f'<{n}H',blk,2))+[len(blk)]
    return [blk[offs[i]:offs[i+1]] for i in range(n)]
