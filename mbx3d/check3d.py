#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Judge the pictures of `mbx3d tex|persp|cross|cube -o FILE`: check3d.py FILE [SHEET.png]

Works out every pixel again from the corners in FILE.N.tri. Not judged are pixels within one pixel
of a visible edge, and where two triangles are equally far away. A texel counts as right when it is
the calculated one or a neighbour of it; three ways are compared how the texture may be laid on.
"""
import glob
import sys

import numpy as np

W, H, N, BACK = 240, 320, 128, (0x10, 0x20, 0x40)


def rgb(a):
    return np.stack([a >> 16 & 255, a >> 8 & 255, a & 255], -1).astype(int)


def judge(base, tex):
    pic = rgb(np.fromfile(base + ".raw", "<u4").reshape(H, W))
    rows = [line.split() for line in open(base + ".tri")]
    v = np.array([[float(x) for x in r] for r in rows]).reshape(-1, 3, 8)
    textured = v[0, 0, 7] != 0
    y, x = np.mgrid[0:H, 0:W] + 0.5
    best, second = np.full((H, W), 1.0), np.full((H, W), 9.0)
    who = np.full((H, W), -1)
    bary, near = [], []
    for k, t in enumerate(v):
        d, b = [], []
        area = (t[1, 0] - t[0, 0]) * (t[2, 1] - t[0, 1]) - (t[2, 0] - t[0, 0]) * (t[1, 1] - t[0, 1])
        for n in range(3):
            p, q = t[(n + 1) % 3], t[(n + 2) % 3]
            e = (q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])
            b.append(e / area)
            d.append(e / np.hypot(q[0] - p[0], q[1] - p[1]) * np.sign(area))
        b, d = np.array(b), np.array(d).min(0)
        z = np.tensordot(t[:, 2], b, 1)
        bary.append(b)
        near.append((abs(d) < 1, z))
        hit = (d >= 0) & (z <= best)
        second = np.where(hit, best, np.where((d >= 0) & (z < second), z, second))
        best, who = np.where(hit, z, best), np.where(hit, k, who)
    skip = np.zeros((H, W), bool)
    for close, z in near:
        skip |= close & (z < best + 0.01)
    if not textured:
        skip |= abs(second - best) < 0.01
    ok = {}
    bg = who < 0
    fine = (pic == BACK).all(-1)
    print(f"{base}: background {np.sum(fine & bg & ~skip)} of {np.sum(bg & ~skip)} right;"
          f" {np.sum(skip)} pixels at edges not judged")
    good = np.all(fine[bg & ~skip])
    b = np.zeros((3, H, W))
    for k in range(len(v)):
        b = np.where(who == k, bary[k], b)
    t = v[np.maximum(who, 0)]
    colour = rgb(t[..., 4].astype(np.int64))                       # H W corner channel
    light = np.einsum("nyx,yxnc->yxc", b, colour)
    use = ~bg & ~skip
    if not textured:
        right = (abs(pic - light) <= 3).all(-1)
        print(f"  triangles: {np.sum(right & use)} of {np.sum(use)} right")
        return good and np.all(right[use]), pic
    iw, u, w = t[..., 3], t[..., 5], t[..., 6]

    def lin(a):
        return np.where(use, np.einsum("nyx,yxn->yx", b, a), 1)

    ways = {"perspective": (lin(u * iw) / lin(iw), lin(w * iw) / lin(iw)),
            "no perspective": (lin(u), lin(w)),
            "u, v divided once more": (lin(u) / lin(iw), lin(w) / lin(iw))}
    for name, (uu, vv) in ways.items():
        tx, ty = np.floor(uu * N).astype(int), np.floor(vv * N).astype(int)
        exact, around = None, np.zeros((H, W), bool)
        for dy in (0, -1, 1):
            for dx in (0, -1, 1):
                c = tex[np.clip(ty + dy, 0, N - 1), np.clip(tx + dx, 0, N - 1)]
                m = (abs(pic - c * light / 255) <= 4).all(-1)
                exact = m if exact is None else exact
                around |= m
        ok[name] = np.all(around[use])
        print(f"  {name}: texel right {np.mean(exact[use]):.2%}, or a neighbour {np.mean(around[use]):.2%}"
              f" of {np.sum(use)}")
    return good and ok["perspective"], pic


def main():
    base = sys.argv[1]
    tex = rgb(np.fromfile(base + ".tex", "<u4").reshape(N, N))
    good, pics = True, []
    for raw in sorted(glob.glob(glob.escape(base) + ".[0-9].raw")):
        g, p = judge(raw[:-4], tex)
        good &= bool(g)
        pics.append(p)
    if len(sys.argv) > 2:
        from PIL import Image
        Image.fromarray(np.concatenate(pics, 1).astype(np.uint8)).save(sys.argv[2])
    print("PICTURES: RIGHT" if good and pics else "PICTURES: NOT RIGHT")
    return 0 if good and pics else 1


sys.exit(main())
