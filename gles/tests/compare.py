#!/usr/bin/env python3
"""compare.py A B [dir]: how far the pictures of two runs of "scenes" are apart. With dir: PNGs (A, B, difference).
KNOWN="scene scene" in the environment: these may differ."""
import os, sys, zlib, struct
import numpy as np
S = 128
KNOWN = os.environ.get('KNOWN', '').split()

def load(p):
    b = open(p, 'rb').read(); i = 0; r = {}
    while i < len(b):
        j = b.index(b'\n', i); r[b[i:j].decode()] = np.frombuffer(b, np.uint8, S*S*4, j+1).reshape(S, S, 4); i = j + 1 + S*S*4
    return r

def png(p, a):
    a = np.repeat(np.repeat(a, 2, 0), 2, 1); h, w, _ = a.shape
    c = lambda t, d: struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
    raw = b''.join(b'\0' + a[y].tobytes() for y in range(h))
    open(p, 'wb').write(b'\x89PNG\r\n\x1a\n' + c(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + c(b'IDAT', zlib.compress(raw)) + c(b'IEND', b''))

def near(a, b):
    """pixels of a that equal none of b's around them (an edge or a texel one pixel aside is no fault)"""
    ok = np.zeros((S, S), bool); p = np.pad(b.astype(int), ((1, 1), (1, 1), (0, 0)), 'edge'); a = a.astype(int)
    for y in range(3):
        for x in range(3):
            ok |= (abs(a - p[y:y+S, x:x+S]).max(2) <= 8)
    return ~ok

a, b = load(sys.argv[1]), load(sys.argv[2]); worst = 0
for n in a:
    if n not in b: print(f'{n}: missing'); worst = 100; continue
    d = abs(a[n].astype(int) - b[n].astype(int)).max(2)
    bad = 100 * (near(a[n], b[n]) | near(b[n], a[n])).mean()
    if n not in KNOWN: worst = max(worst, bad)
    print(f'{n:30s} same {100*(d == 0).mean():6.2f} %  off by >8: {100*(d > 8).mean():6.2f} %  not even beside: {bad:5.2f} %' + ('' if bad <= 0.5 else '   (known)' if n in KNOWN else '   <<<'))
    if len(sys.argv) > 3:
        gap = np.zeros((S, 4, 3), np.uint8)
        png(f'{sys.argv[3]}/{n}.png', np.concatenate([a[n][::-1, :, :3], gap, b[n][::-1, :, :3], gap, np.repeat(np.minimum(d*4, 255)[::-1, :, None], 3, 2).astype(np.uint8)], 1))
sys.exit(worst > 0.5)
