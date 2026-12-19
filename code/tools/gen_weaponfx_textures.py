#!/usr/bin/env python3
"""Generate the sprites of the weapon effects (cg_weaponfx.c, FX-52).

  gfx/misc/wfx_atlas.png   every sprite in one texture, so they are drawn in
                           one batch (every extra batch costs a draw call; see
                           ATLAS for the layout, which cg_weaponfx.c repeats
                           in wfxAtlas[]).  Premultiplied: the additive ones
                           are drawn with vertex alpha 0.
      glow    soft round glow, white on black
      streak  a spark streak along t: hot core, soft edges
      saw     the Plasma Saw disc: a bright rim with twelve hooked teeth
              and a faint inner field
      ring    a thin ring (spin-up glow)
      flame   a tongue of flame, base at the bottom
      cone    a light cone seen from the side: bright at the narrow end
              (s = 0), fading along s and to the edges in t
      scorch  a blotchy round scorch glow
      puff    a soft, lumpy smoke puff (rgb = alpha)
      chip0..3  (FX-41, cg_impactdebris.c) four broken chips of stone or
              metal: irregular polygons with flat facets of different
              shade, rgb = alpha * shade, drawn blended (not additive)
      splinter  (FX-41) a wood splinter along t, tapered and ragged, with
              grain
  gfx/misc/wfx_glow.png    the glow again, for the wfxHeat environment map
  gfx/misc/wfx_energy.png  tileable cellular energy noise for the BFG dome
                           (it wraps, so it cannot live in the atlas)

Everything is computed and seeded, so the files are reproducible.  Needs
only numpy.

  python3 code/tools/gen_weaponfx_textures.py [out_dir]
"""

import os
import struct
import sys
import zlib

import numpy as np


def write_png(path, rgba):
    h, w, _ = rgba.shape
    raw = b"".join(b"\x00" + rgba[y].tobytes() for y in range(h))

    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def to8(a):
    return np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8)


def grey_rgba(v, alpha=None):
    """White light of strength v (additive); alpha defaults to v."""
    v = np.clip(v, 0.0, 1.0)
    a = v if alpha is None else np.clip(alpha, 0.0, 1.0)
    return np.dstack([to8(v), to8(v), to8(v), to8(a)])


def grid(w, h):
    y, x = np.mgrid[0:h, 0:w].astype(np.float64)
    return (x + 0.5) / w * 2.0 - 1.0, (y + 0.5) / h * 2.0 - 1.0


def value_noise(w, h, cells, seed, octaves=3):
    """Tileable value noise in 0..1."""
    rng = np.random.default_rng(seed)
    out = np.zeros((h, w))
    amp, total = 1.0, 0.0
    for o in range(octaves):
        c = cells * (2 ** o)
        lat = rng.random((c, c))
        y, x = np.mgrid[0:h, 0:w].astype(np.float64)
        fx = x / w * c
        fy = y / h * c
        ix = np.floor(fx).astype(int)
        iy = np.floor(fy).astype(int)
        tx = fx - ix
        ty = fy - iy
        tx = tx * tx * (3 - 2 * tx)
        ty = ty * ty * (3 - 2 * ty)
        a = lat[iy % c, ix % c]
        b = lat[iy % c, (ix + 1) % c]
        cc = lat[(iy + 1) % c, ix % c]
        d = lat[(iy + 1) % c, (ix + 1) % c]
        v = (a * (1 - tx) + b * tx) * (1 - ty) + (cc * (1 - tx) + d * tx) * ty
        out += v * amp
        total += amp
        amp *= 0.5
    return out / total


def glow(size=64):
    x, y = grid(size, size)
    r = np.sqrt(x * x + y * y)
    v = np.exp(-r * r * 5.0) * 0.85 + np.exp(-r * r * 40.0) * 0.4
    v *= np.clip((1.0 - r) * 4.0, 0, 1)
    return grey_rgba(v)


def streak(w=16, h=64):
    x, y = grid(w, h)
    core = np.exp(-x * x * 18.0)
    along = np.clip(1.0 - np.abs(y), 0, 1) ** 0.6
    v = core * along
    v += np.exp(-x * x * 120.0) * along * 0.5
    return grey_rgba(v)


def saw(size=128):
    x, y = grid(size, size)
    r = np.sqrt(x * x + y * y)
    ang = np.arctan2(y, x)
    teeth = 12
    # Each tooth: a ramp around the rim that ends in a sharp hook.
    ph = (ang / (2 * np.pi) * teeth) % 1.0
    tooth_r = 0.80 + 0.16 * ph ** 2.2
    tooth = np.clip((tooth_r - r) * 30.0, 0, 1) * np.clip((r - 0.70) * 12.0, 0, 1)
    tooth_edge = np.exp(-((r - tooth_r) * 40.0) ** 2)
    rim = np.exp(-((r - 0.74) * 22.0) ** 2)
    inner = np.clip(1.0 - r / 0.72, 0, 1) ** 0.5 * 0.18
    hub = np.exp(-((r - 0.22) * 30.0) ** 2) * 0.6
    swirl = 0.5 + 0.5 * np.sin(ang * 3.0 + r * 9.0)
    v = tooth * 0.55 + tooth_edge * 0.9 + rim + inner * (0.6 + 0.4 * swirl) + hub
    v *= np.clip((1.0 - r) * 12.0, 0, 1)
    return grey_rgba(v)


def ring(size=128):
    x, y = grid(size, size)
    r = np.sqrt(x * x + y * y)
    v = np.exp(-((r - 0.82) * 16.0) ** 2) + np.exp(-((r - 0.82) * 5.0) ** 2) * 0.25
    v *= np.clip((1.0 - r) * 10.0, 0, 1)
    return grey_rgba(v)


def flame(w=32, h=64):
    x, y = grid(w, h)
    t = (y + 1.0) * 0.5  # 0 top, 1 bottom
    n = value_noise(w, h, 4, 52, 3)
    width = 0.15 + 0.75 * np.clip(t, 0, 1) ** 0.8
    xx = x + (n - 0.5) * 0.5 * (1 - t)
    body = np.clip(1.0 - np.abs(xx) / width, 0, 1) ** 1.5
    tip = np.clip(t * 1.4 - 0.05 + (n - 0.5) * 0.3, 0, 1)
    base = np.clip((1.0 - t) * 8.0, 0, 1)
    v = body * tip * base
    v = v * (0.7 + 0.3 * n)
    return grey_rgba(v)


def cone(w=128, h=32):
    x, y = grid(w, h)
    s = (x + 1.0) * 0.5  # along the cone, 0 at the muzzle
    t = y
    n = value_noise(w, h, 8, 7, 3)
    fall = (1.0 - s) ** 1.6
    edge = np.exp(-t * t * (2.0 + 2.5 * (1.0 - s)))
    dust = 0.75 + 0.5 * (n - 0.5)
    v = np.clip(fall * edge * dust * 1.8, 0, 1)
    v *= np.clip(s * 20.0, 0, 1) * np.clip((1.0 - np.abs(t)) * 6.0, 0, 1)
    return grey_rgba(v)


def scorch(size=128):
    x, y = grid(size, size)
    r = np.sqrt(x * x + y * y)
    n = value_noise(size, size, 6, 21, 4)
    rr = r + (n - 0.5) * 0.35
    v = np.clip(1.0 - rr, 0, 1) ** 1.4
    v *= 0.55 + 0.9 * (n - 0.3)
    v = np.clip(v, 0, 1)
    v *= np.clip((1.0 - r) * 6.0, 0, 1)
    return grey_rgba(v)


def energy(size=64):
    rng = np.random.default_rng(91)
    pts = rng.random((14, 2)) * size
    y, x = np.mgrid[0:size, 0:size].astype(np.float64) + 0.5
    d1 = np.full((size, size), 1e9)
    d2 = np.full((size, size), 1e9)
    for px, py in pts:
        for ox in (-size, 0, size):
            for oy in (-size, 0, size):
                d = np.hypot(x - px - ox, y - py - oy)
                closer = d < d1
                d2 = np.where(closer, d1, np.minimum(d2, d))
                d1 = np.where(closer, d, d1)
    edge = np.clip(1.0 - (d2 - d1) / 4.0, 0, 1) ** 2
    v = 0.08 + 0.92 * edge
    return grey_rgba(v)


def puff(size=64):
    x, y = grid(size, size)
    r = np.sqrt(x * x + y * y)
    n = value_noise(size, size, 4, 33, 4)
    d = np.clip(1.0 - (r + (n - 0.5) * 0.5) ** 2, 0, 1)
    d *= np.clip((1.0 - r) * 5.0, 0, 1)
    a = d * 0.9
    # Premultiplied grey: the colour comes from the vertex colour, so the
    # texture only carries the shape (rgb = alpha).
    return np.dstack([to8(a), to8(a), to8(a), to8(a)])


def _poly_mask(x, y, verts):
    """Inside test of a convex-ish polygon (list of (x, y)), by edge signs."""
    inside = np.ones(x.shape, dtype=bool)
    n = len(verts)
    for i in range(n):
        ax, ay = verts[i]
        bx, by = verts[(i + 1) % n]
        inside &= (bx - ax) * (y - ay) - (by - ay) * (x - ax) >= 0
    return inside


def chip(seed, size=32, ss=4):
    """A broken chip: a 5..8 sided polygon, each facet (a fan round an
    off-centre point) shaded on its own, so it reads as a solid fragment
    catching the light.  Supersampled ss x ss for clean edges."""
    rng = np.random.default_rng(seed)
    n = int(rng.integers(5, 9))
    ang = np.sort((np.arange(n) + rng.uniform(-0.3, 0.3, n)) / n * 2 * np.pi)
    rad = rng.uniform(0.55, 0.95, n)
    verts = [(np.cos(a) * r, np.sin(a) * r) for a, r in zip(ang, rad)]
    cx, cy = rng.uniform(-0.2, 0.2, 2)
    shades = rng.uniform(0.5, 1.0, n)
    big = size * ss
    x, y = grid(big, big)
    a = np.zeros((big, big))
    sh = np.zeros((big, big))
    for i in range(n):
        tri = [(cx, cy), verts[i], verts[(i + 1) % n]]
        m = _poly_mask(x, y, tri)
        a[m] = 1.0
        sh[m] = shades[i]
    grain = value_noise(big, big, 8, seed + 100, 2)
    sh = sh * (0.85 + 0.3 * (grain - 0.5))
    a = a.reshape(size, ss, size, ss).mean(axis=(1, 3))
    rgb = sh.reshape(size, ss, size, ss).mean(axis=(1, 3))  # premultiplied: sh is 0 outside
    rgb = np.clip(rgb, 0, 1)
    return np.dstack([to8(rgb), to8(rgb), to8(rgb), to8(a)])


def splinter(w=16, h=32, ss=4):
    """A wood splinter along t: tapered to points, ragged edges, grain."""
    rng = np.random.default_rng(77)
    bw, bh = w * ss, h * ss
    x, y = grid(bw, bh)
    t = (y + 1.0) * 0.5
    prof = np.sin(np.clip(t, 0, 1) * np.pi) ** 0.6 * 0.8
    rag = (value_noise(bw, bh, 6, 78, 2) - 0.5) * 0.35
    a = (np.abs(x + rag * 0.5) < prof + rag).astype(np.float64)
    grain = 0.5 + 0.5 * np.sin(x * 9.0 + value_noise(bw, bh, 3, 79, 2) * 6.0)
    sh = 0.62 + 0.38 * grain
    a = a.reshape(h, ss, w, ss).mean(axis=(1, 3))
    sh = sh.reshape(h, ss, w, ss).mean(axis=(1, 3)) * a
    return np.dstack([to8(sh), to8(sh), to8(sh), to8(a)])


# Atlas layout: name -> (x, y) of the tile in pixels, with a black gutter of
# at least 4 pixels round every tile so bilinear filtering never reaches the
# neighbour (the shader has no mipmaps).
ATLAS_W, ATLAS_H = 512, 256
ATLAS = (("saw", saw, 4, 4), ("ring", ring, 140, 4), ("scorch", scorch, 276, 4),
         ("glow", glow, 412, 4), ("puff", puff, 412, 76),
         ("cone", cone, 4, 140), ("flame", flame, 140, 140), ("streak", streak, 180, 140),
         # FX-41 impact debris
         ("chip0", lambda: chip(410), 204, 148), ("chip1", lambda: chip(411), 240, 148),
         ("chip2", lambda: chip(412), 276, 148), ("chip3", lambda: chip(413), 312, 148),
         ("splinter", splinter, 348, 148))


def atlas():
    img = np.zeros((ATLAS_H, ATLAS_W, 4), dtype=np.uint8)
    for name, fn, x, y in ATLAS:
        tile = fn()
        h, w = tile.shape[:2]
        img[y:y + h, x:x + w] = tile
        print("  %-6s at %3d,%3d size %3dx%3d" % (name, x, y, w, h))
    return img


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(__file__), "..", "..", "content", "pak01", "gfx", "misc")
    os.makedirs(out, exist_ok=True)
    for name, img in (("wfx_atlas", atlas()), ("wfx_glow", glow()), ("wfx_energy", energy())):
        write_png(os.path.join(out, name + ".png"), img)
        print("wrote", name)


if __name__ == "__main__":
    main()
