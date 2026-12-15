#!/usr/bin/env python3
"""Generate the small sprites used by the event effects (cg_eventFx*).

  gfx/misc/ioql_chip.png  a chip of stone: an irregular, faceted flake with
                          premultiplied alpha (shader ioqlChip)
  gfx/misc/ioql_arc.png   a thin glowing line along s, for electric arcs
                          drawn as q3mme beams (shader ioqlArc)

Nothing is copied from existing art: everything is computed and seeded, so
the files are reproducible.  Needs only numpy.

  python3 code/tools/gen_eventfx_textures.py [out_dir]
"""

import os
import struct
import sys
import zlib

import numpy as np

SEED = 0xC41F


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


def chip(size=32):
    """An irregular polygon, lit as a few flat facets, soft 1 px edge."""
    rng = np.random.default_rng(SEED)
    n = 7
    ang = np.sort(rng.uniform(0, 2 * np.pi, n))
    rad = rng.uniform(0.55, 0.95, n)
    y, x = np.mgrid[0:size, 0:size].astype(np.float32)
    c = (size - 1) / 2.0
    px = (x - c) / c
    py = (y - c) / c
    a = np.arctan2(py, px) % (2 * np.pi)
    r = np.hypot(px, py)
    # Radius of the polygon edge in each direction: linear between corners.
    edge = np.zeros_like(r)
    facet = np.zeros(r.shape, dtype=np.int32)
    for i in range(n):
        a0, a1 = ang[i], ang[(i + 1) % n] + (2 * np.pi if i == n - 1 else 0)
        r0, r1 = rad[i], rad[(i + 1) % n]
        aa = np.where(a < a0, a + 2 * np.pi, a)
        inside = (aa >= a0) & (aa < a1)
        p0 = np.array([np.cos(a0) * r0, np.sin(a0) * r0])
        p1 = np.array([np.cos(a1) * r1, np.sin(a1) * r1])
        # Distance from the centre to the segment p0-p1 along the ray.
        d = p1 - p0
        dirx, diry = np.cos(aa), np.sin(aa)
        den = dirx * d[1] - diry * d[0]
        t = (p0[0] * d[1] - p0[1] * d[0]) / np.where(np.abs(den) < 1e-6, 1e-6, den)
        edge = np.where(inside, t, edge)
        facet = np.where(inside, i, facet)
    cover = np.clip((edge - r) * c + 0.5, 0, 1)
    shade = rng.uniform(0.55, 1.0, n)[facet]
    # A bevel: darker near the rim.
    shade *= np.clip(0.75 + 0.25 * (edge - r) * 4, 0.6, 1.0)
    rgb = np.clip(shade * cover * 255, 0, 255)
    out = np.zeros((size, size, 4), dtype=np.uint8)
    out[..., 0] = rgb
    out[..., 1] = rgb
    out[..., 2] = rgb
    out[..., 3] = np.clip(cover * 255, 0, 255)
    return out


def arc(w=32, h=16):
    """A line across t with a hot core and a soft glow, constant along s."""
    y = (np.arange(h, dtype=np.float32) - (h - 1) / 2.0) / ((h - 1) / 2.0)
    core = np.exp(-(y / 0.12) ** 2)
    glow = 0.45 * np.exp(-(y / 0.45) ** 2)
    v = np.clip(core + glow, 0, 1)
    out = np.zeros((h, w, 4), dtype=np.uint8)
    col = (v * 255).astype(np.uint8)[:, None]
    out[..., 0] = col
    out[..., 1] = col
    out[..., 2] = col
    out[..., 3] = col
    return out


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(__file__), "..", "..", "content", "pak01")
    d = os.path.join(out_dir, "gfx", "misc")
    os.makedirs(d, exist_ok=True)
    write_png(os.path.join(d, "ioql_chip.png"), chip())
    write_png(os.path.join(d, "ioql_arc.png"), arc())
    print("wrote", os.path.join(d, "ioql_chip.png"), os.path.join(d, "ioql_arc.png"))


if __name__ == "__main__":
    main()
