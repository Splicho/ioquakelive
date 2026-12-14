#!/usr/bin/env python3
"""Generate the ash flakes that rise from lava (FX-18).

Everything is drawn from code: no third-party art is read. Output goes into
content/pak01/gfx/misc so it ends up in pak01.pk3:

  ioql_flake.png       eight flakes of burnt paper or cardboard ash side by
                       side, each in a square cell: broken, ragged and
                       asymmetric, thin and a little crumpled. rgb is the
                       crumpled shading of the black body (times a near
                       black in the shader), alpha its shape.
  ioql_flake_glow.png  the ember of each flake, premultiplied for additive
                       blending: a thin incandescent rim along part of its
                       torn edge only (one or two stretches of it), with a
                       few hot specks just inside; the face never glows.

Both are read by ioqlAmbientFlake in content/pak01/scripts/ioql_ambient.shader.
Output is deterministic: run it again and git shows no change.

    python3 code/tools/gen_flake_sprites.py [--out content/pak01]
"""

import argparse
import os

import numpy as np
from PIL import Image

N = 96           # cell size
SHAPES = 8


def value_noise(n, cells, rng):
    g = rng.rand(cells + 1, cells + 1)
    c = np.arange(n) / n * cells
    i = c.astype(int)
    f = c - i
    f = f * f * (3 - 2 * f)
    a = g[np.ix_(i, i)]
    b = g[np.ix_(i, i + 1)]
    cc = g[np.ix_(i + 1, i)]
    d = g[np.ix_(i + 1, i + 1)]
    fx = f[None, :]
    fy = f[:, None]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (cc * (1 - fx) + d * fx) * fy


def fbm(n, rng, base=3, octaves=5, gain=0.55):
    v = np.zeros((n, n))
    amp, total = 1.0, 0.0
    for o in range(octaves):
        v += amp * value_noise(n, base << o, rng)
        total += amp
        amp *= gain
    return v / total


def smooth(e0, e1, v):
    t = np.clip((v - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def edge_distance(mask):
    """Chamfer distance, in pixels, from each inside pixel to the outside."""
    inf = 1e9
    d = np.where(mask, inf, 0.0)
    n, m = d.shape
    for _ in range(2):
        for y in range(n):
            for x in range(m):
                if d[y, x] == 0.0:
                    continue
                best = d[y, x]
                if y > 0:
                    best = min(best, d[y - 1, x] + 1.0)
                    if x > 0:
                        best = min(best, d[y - 1, x - 1] + 1.414)
                    if x + 1 < m:
                        best = min(best, d[y - 1, x + 1] + 1.414)
                if x > 0:
                    best = min(best, d[y, x - 1] + 1.0)
                d[y, x] = best
        for y in range(n - 1, -1, -1):
            for x in range(m - 1, -1, -1):
                if d[y, x] == 0.0:
                    continue
                best = d[y, x]
                if y + 1 < n:
                    best = min(best, d[y + 1, x] + 1.0)
                    if x + 1 < m:
                        best = min(best, d[y + 1, x + 1] + 1.414)
                    if x > 0:
                        best = min(best, d[y + 1, x - 1] + 1.414)
                if x + 1 < m:
                    best = min(best, d[y, x + 1] + 1.0)
                d[y, x] = best
    d[d >= inf] = 0.0
    return d


def flake(seed):
    """One flake: returns (shade, alpha, glow) in a cell of N x N."""
    rng = np.random.RandomState(seed)
    c = (np.arange(N) + 0.5) / N * 2.0 - 1.0
    x, y = np.meshgrid(c, -c)

    # An off-centre, stretched blob whose outline is eaten by noise at every
    # scale: no symmetry, no smooth curve anywhere.
    ang = rng.uniform(0, np.pi)
    sx, sy = rng.uniform(0.8, 1.05), rng.uniform(0.5, 0.95)
    ox, oy = rng.uniform(-0.06, 0.06), rng.uniform(-0.06, 0.06)
    xr = ((x - ox) * np.cos(ang) - (y - oy) * np.sin(ang)) / sx
    yr = ((x - ox) * np.sin(ang) + (y - oy) * np.cos(ang)) / sy
    r = np.hypot(xr, yr)
    coarse = fbm(N, rng, base=2, octaves=3) - 0.5
    fine = fbm(N, rng, base=8, octaves=3, gain=0.6) - 0.5
    fray = fbm(N, rng, base=24, octaves=2, gain=0.6) - 0.5
    field = 0.86 - r + 0.5 * coarse + 0.34 * fine + 0.22 * fray

    # Pieces broken off along straight-ish cracks.
    for _ in range(rng.randint(1, 3)):
        a = rng.uniform(0, 2 * np.pi)
        off = rng.uniform(0.35, 0.7)
        wob = 0.05 * (fbm(N, rng, base=6, octaves=2) - 0.5)
        field = np.minimum(field, off - (x * np.cos(a) + y * np.sin(a)) + wob)

    # Burnt-through holes and bites.
    holes = fbm(N, rng, base=5, octaves=3)
    field = np.minimum(field, (0.66 - holes) * 0.6 + 0.05)

    mask = field > 0.0
    # Keep the largest piece only, so a flake is one flake.
    lab = np.zeros(mask.shape, int)
    best, bestn, cur = 0, 0, 0
    for sy0 in range(N):
        for sx0 in range(N):
            if mask[sy0, sx0] and not lab[sy0, sx0]:
                cur += 1
                stack = [(sy0, sx0)]
                lab[sy0, sx0] = cur
                cnt = 0
                while stack:
                    py, px = stack.pop()
                    cnt += 1
                    for qy, qx in ((py + 1, px), (py - 1, px), (py, px + 1), (py, px - 1)):
                        if 0 <= qy < N and 0 <= qx < N and mask[qy, qx] and not lab[qy, qx]:
                            lab[qy, qx] = cur
                            stack.append((qy, qx))
                if cnt > bestn:
                    best, bestn = cur, cnt
    mask = lab == best
    # Nothing touches the border of the cell.
    mask[:2, :] = mask[-2:, :] = False
    mask[:, :2] = mask[:, -2:] = False

    alpha = mask * smooth(0.0, 0.03, field)
    alpha = np.clip(alpha + 0.6 * mask * (1.0 - alpha) * (fine + 0.5), 0.0, 1.0) * mask

    # Crumpled: facets of light and shade across the thin sheet.
    crumple = fbm(N, rng, base=4, octaves=4, gain=0.6)
    shade = 0.55 + 0.9 * (crumple - 0.5) + 0.25 * (fine + 0.5)
    shade = np.clip(shade, 0.25, 1.0)

    # Glow: a thin rim along one or two stretches of the edge, never the
    # face, with a few hot specks right behind it.
    d = edge_distance(mask)
    rim = np.exp(-np.maximum(d - 1.0, 0.0) / 1.6) * mask
    cy, cx = np.argwhere(mask).mean(axis=0)
    ang = np.arctan2(np.arange(N)[:, None] - cy, np.arange(N)[None, :] - cx)
    arcs = np.zeros((N, N))
    for _ in range(rng.randint(1, 3)):
        a0 = rng.uniform(-np.pi, np.pi)
        w = rng.uniform(0.5, 1.4)
        da = np.abs((ang - a0 + np.pi) % (2 * np.pi) - np.pi)
        arcs = np.maximum(arcs, smooth(w, w * 0.55, da))
    flicker = 0.55 + 0.9 * fbm(N, rng, base=10, octaves=2)
    specks = np.clip((fbm(N, rng, base=14, octaves=2) - 0.6) * 5.0, 0.0, 1.0) * (d < 6.0) * (d > 0)
    glow = np.clip(rim * arcs * flicker + 0.6 * specks * arcs, 0.0, 1.0) * alpha
    return shade, alpha, glow


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "..", "content", "pak01"))
    args = ap.parse_args()

    body = np.zeros((N, N * SHAPES, 4))
    glow = np.zeros((N, N * SHAPES, 3))
    for i in range(SHAPES):
        shade, a, g = flake(1801 + 37 * i)
        sl = slice(i * N, (i + 1) * N)
        body[:, sl, 0] = shade
        body[:, sl, 1] = shade
        body[:, sl, 2] = shade
        body[:, sl, 3] = a
        glow[:, sl, 0] = g
        glow[:, sl, 1] = g
        glow[:, sl, 2] = g

    out = os.path.join(args.out, "gfx", "misc")
    Image.fromarray((np.clip(body, 0, 1) * 255.0 + 0.5).astype(np.uint8), "RGBA").save(
        os.path.join(out, "ioql_flake.png"), optimize=True)
    Image.fromarray((np.clip(glow, 0, 1) * 255.0 + 0.5).astype(np.uint8), "RGB").save(
        os.path.join(out, "ioql_flake_glow.png"), optimize=True)
    print(out)


if __name__ == "__main__":
    main()
