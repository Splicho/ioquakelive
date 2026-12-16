#!/usr/bin/env python3
"""Generate the sprites used by the rail trail styles 3 to 6 (cg_railStyle).

  gfx/misc/ioql_railbeam.png   cross-section of a glowing line along t: a hot
                               narrow core inside a soft halo (ribbons)
  gfx/misc/ioql_railglow.png   a round glowing dot: sharp core, soft halo
                               (ash, sparkles, flashes)
  gfx/misc/ioql_railvapor.png  a wisp of vapour: soft, lumpy, premultiplied
                               alpha (condensation trail)
  gfx/misc/ioql_railshard.png  a crystal shard: a long faceted diamond with
                               bright edges (Reality Tear impact)

Nothing is copied from existing art: everything is computed and seeded, so
the files are reproducible.  Needs only numpy.

  python3 code/tools/gen_railfx_textures.py [out_dir]
"""

import os
import struct
import sys
import zlib

import numpy as np

SEED = 0x46A1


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


def to_rgba(lum, alpha=None):
    lum = np.clip(lum, 0.0, 1.0)
    a = lum if alpha is None else np.clip(alpha, 0.0, 1.0)
    out = np.stack([lum, lum, lum, a], axis=-1)
    return (out * 255.0 + 0.5).astype(np.uint8)


def beam(w=8, h=64):
    """Across t: exp core plus a wider halo; constant along s."""
    t = (np.arange(h, dtype=np.float32) + 0.5) / h * 2.0 - 1.0
    core = np.exp(-(t / 0.16) ** 2)
    halo = np.exp(-(t / 0.5) ** 2) * 0.45
    edge = 1.0 - np.abs(t) ** 6  # nothing left at the quad edge
    lum = (core + halo) * edge
    lum = lum / lum.max()
    img = np.repeat(lum[:, None], w, axis=1)
    return to_rgba(img)


def glow(size=64):
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    c = (size - 1) / 2.0
    r = np.hypot(x - c, y - c) / c
    lum = np.exp(-(r / 0.14) ** 2) + 0.4 * np.exp(-(r / 0.45) ** 2)
    lum *= np.clip(1.0 - r, 0.0, 1.0) ** 0.5
    return to_rgba(lum / lum.max())


def value_noise(size, cells, rng):
    g = rng.uniform(0.0, 1.0, (cells + 1, cells + 1)).astype(np.float32)
    g[-1, :] = g[0, :]
    g[:, -1] = g[:, 0]
    y, x = np.mgrid[0:size, 0:size].astype(np.float32) / size * cells
    x0 = np.floor(x).astype(int)
    y0 = np.floor(y).astype(int)
    fx = x - x0
    fy = y - y0
    fx = fx * fx * (3 - 2 * fx)
    fy = fy * fy * (3 - 2 * fy)
    a = g[y0, x0]
    b = g[y0, x0 + 1]
    c = g[y0 + 1, x0]
    d = g[y0 + 1, x0 + 1]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def vapor(size=64):
    """Premultiplied: rgb = alpha (white), so the vertex colour tints it."""
    rng = np.random.default_rng(SEED)
    n = (value_noise(size, 4, rng) * 0.55 + value_noise(size, 8, rng) * 0.3 +
         value_noise(size, 16, rng) * 0.15)
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    c = (size - 1) / 2.0
    r = np.hypot(x - c, y - c) / c
    fall = np.clip(1.0 - r, 0.0, 1.0)
    fall = fall * fall * (3 - 2 * fall)
    a = np.clip((n - 0.25) * 1.8, 0.0, 1.0) * fall
    a = a / a.max() * 0.9
    return to_rgba(a, a)


def shard(w=32, h=64):
    """A long diamond with two facets per side; the edges catch the light."""
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    u = (x + 0.5) / w * 2.0 - 1.0  # across
    v = (y + 0.5) / h * 2.0 - 1.0  # along
    half = 0.85 * (1.0 - np.abs(v)) ** 0.9  # half width at v
    inside = np.abs(u) < half
    d = 1.0 - np.abs(u) / np.maximum(half, 1e-3)  # 1 on the spine, 0 at the edge
    facet = np.where(u * (1 + 0.3 * v) > 0, 0.55, 0.3)  # two flat sides
    edge = np.exp(-(d / 0.12) ** 2) * 0.9 + np.exp(-(u / 0.06) ** 2) * 0.5
    lum = np.where(inside, facet + edge, 0.0)
    # anti-aliased outline
    aa = np.clip(d * half * w * 0.5, 0.0, 1.0)
    lum = lum * np.where(inside, aa, 0.0)
    return to_rgba(lum / lum.max())


def main():
    out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(__file__), "..", "..", "content", "pak01", "gfx", "misc")
    os.makedirs(out, exist_ok=True)
    write_png(os.path.join(out, "ioql_railbeam.png"), beam())
    write_png(os.path.join(out, "ioql_railglow.png"), glow())
    write_png(os.path.join(out, "ioql_railvapor.png"), vapor())
    write_png(os.path.join(out, "ioql_railshard.png"), shard())


if __name__ == "__main__":
    main()
