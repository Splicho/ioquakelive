#!/usr/bin/env python3
"""Generate the lit smoke flipbooks used by cg_smoke 1 (renderergl2).

Every frame is a small cloud of procedural noise that is ray marched
offline from the six axis directions, the "six way lighting" technique:
each texel stores how bright the puff looks when lit from the right, left,
top, bottom, front (camera side) and back.  The renderer blends those six
responses with the real lights of the scene, so a flat sprite reads as a
lit volume.  Frames run from a young, dense puff to an old, thin one; the
renderer picks the frame from the particle age and crossfades neighbours.

Output (PNG, 4x4 frames of 128 px):
  gfx/smoke/smoke6a.png  R right, G left, B top, A bottom
  gfx/smoke/smoke6b.png  R front, G back,  B opacity, A 255

Nothing is copied from existing art: the noise is seeded and the files are
reproducible.  Needs only numpy.

  python3 code/tools/gen_smoke_textures.py [out_dir]
"""

import os
import struct
import sys
import zlib

import numpy as np

COLS = 4
ROWS = 4
FRAMES = COLS * ROWS
SIZE = 128          # texels per frame side
DEPTH = 64          # voxels along the view axis
SEED = 0x5E0C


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


class ValueNoise:
    """Tileable 3D value noise on a 32^3 lattice with smooth interpolation."""

    def __init__(self, rng, period=32):
        self.p = period
        self.lattice = rng.random((period, period, period)).astype(np.float32)

    def __call__(self, x, y, z):
        p = self.p
        xi = np.floor(x).astype(np.int64)
        yi = np.floor(y).astype(np.int64)
        zi = np.floor(z).astype(np.int64)
        fx = x - xi
        fy = y - yi
        fz = z - zi
        fx = fx * fx * fx * (fx * (fx * 6 - 15) + 10)
        fy = fy * fy * fy * (fy * (fy * 6 - 15) + 10)
        fz = fz * fz * fz * (fz * (fz * 6 - 15) + 10)
        L = self.lattice

        def g(dx, dy, dz):
            return L[(zi + dz) % p, (yi + dy) % p, (xi + dx) % p]

        c00 = g(0, 0, 0) * (1 - fx) + g(1, 0, 0) * fx
        c10 = g(0, 1, 0) * (1 - fx) + g(1, 1, 0) * fx
        c01 = g(0, 0, 1) * (1 - fx) + g(1, 0, 1) * fx
        c11 = g(0, 1, 1) * (1 - fx) + g(1, 1, 1) * fx
        c0 = c00 * (1 - fy) + c10 * fy
        c1 = c01 * (1 - fy) + c11 * fy
        return c0 * (1 - fz) + c1 * fz


def fbm(noise, x, y, z, octaves=4):
    total = np.zeros_like(x)
    amp = 0.5
    freq = 1.0
    norm = 0.0
    for o in range(octaves):
        # each octave is shifted so the lattices do not line up
        total += amp * noise(x * freq + o * 7.31, y * freq + o * 3.17, z * freq + o * 5.53)
        norm += amp
        amp *= 0.5
        freq *= 2.03
    return total / norm


def make_blobs(rng, count=14):
    """Random billows that make up the puff: centre direction, distance, radius."""
    d = rng.normal(size=(count, 3)).astype(np.float32)
    d /= np.linalg.norm(d, axis=1, keepdims=True)
    dist = rng.uniform(0.0, 0.32, size=count).astype(np.float32)
    rad = rng.uniform(0.36, 0.50, size=count).astype(np.float32)
    drift = rng.normal(size=(count, 3)).astype(np.float32) * 0.08
    # centre the cluster so the puff sits in the middle of its frame
    centre = np.sum(d * dist[:, None] * rad[:, None] ** 3, axis=0) / np.sum(rad ** 3)
    d = d * dist[:, None] - centre
    dist = np.linalg.norm(d, axis=1) + 1e-6
    d /= dist[:, None]
    drift -= drift.mean(axis=0)
    return d, dist, rad, drift


def puff_density(noise, blobs, f):
    """Density volume [z, y, x] for frame f (0 = young, FRAMES-1 = old)."""
    life = f / (FRAMES - 1)

    ax = (np.arange(SIZE, dtype=np.float32) + 0.5) / SIZE * 2 - 1
    az = (np.arange(DEPTH, dtype=np.float32) + 0.5) / DEPTH * 2 - 1
    z, y, x = np.meshgrid(az, ax, ax, indexing="ij")
    r = np.sqrt(x * x + y * y + z * z)
    # the cluster below spans about +-0.7; zoom so it fills the frame
    x, y, z = x * 0.72, y * 0.72, z * 0.72

    # cauliflower body: a cluster of soft spheres that spreads with age
    dirs, dist, rad, drift = blobs
    spread = 1.0 + 0.45 * life
    grow = 1.0 + 0.25 * life
    field = np.zeros_like(x)
    for i in range(len(rad)):
        c = dirs[i] * dist[i] * spread + drift[i] * life
        rr = ((x - c[0]) ** 2 + (y - c[1]) ** 2 + (z - c[2]) ** 2) / (rad[i] * grow) ** 2
        field += np.clip(1.0 - rr, 0.0, None) ** 2

    # noise erodes the surface: little at first, wispy at the end
    t = life * 1.3
    nx = x * 3.1 + 11.0
    ny = y * 3.1 + 3.0 - t * 0.7
    nz = z * 3.1 + 5.0 + t
    warp = fbm(noise, nx * 0.6 + 19.0, ny * 0.6, nz * 0.6, octaves=3) - 0.5
    n = fbm(noise, nx + warp * 1.5, ny + warp * 1.5, nz + warp * 1.5)

    n = np.clip((n - 0.3) / 0.4, 0.0, 1.0)
    erosion = 0.55 + 0.6 * life
    d = np.clip(field, 0.0, 1.5) - (1.0 - n) * erosion
    d = np.clip(d, 0.0, None)

    # keep everything well inside the frame so sprites never show a cut edge
    d *= np.clip((0.97 - r) / 0.25, 0.0, 1.0)

    # old puffs are thinner
    d *= 7.0 * (1.0 - 0.6 * life)
    return d.astype(np.float32)


def transmittance(sigma, axis, reverse):
    """exp(-optical depth) from the edge of the volume up to each voxel."""
    s = np.flip(sigma, axis) if reverse else sigma
    c = np.cumsum(s, axis=axis) - 0.5 * s
    tr = np.exp(-c)
    return np.flip(tr, axis) if reverse else tr


def light_frame(d):
    """Six lighting responses and opacity for one density volume."""
    step = 2.0 / DEPTH
    sigma = d * step
    # light that reaches a voxel goes through less smoke than a direct ray
    # would say: a cheap stand-in for multiple scattering
    sigma_l = sigma * 0.55

    t_view = transmittance(sigma, 0, False)          # camera sits at z = -1
    weight = t_view * (1.0 - np.exp(-sigma))          # in-scatter weight per voxel
    alpha = 1.0 - np.exp(-np.sum(sigma, axis=0))

    dirs = {
        "right": transmittance(sigma_l, 2, True),
        "left": transmittance(sigma_l, 2, False),
        "top": transmittance(sigma_l, 1, False),      # row 0 is the top
        "bottom": transmittance(sigma_l, 1, True),
        "front": transmittance(sigma_l, 0, False),
        "back": transmittance(sigma_l, 0, True),
    }

    out = {}
    safe = np.maximum(alpha, 1e-4)
    for k, tl in dirs.items():
        lit = np.sum(weight * tl, axis=0)
        out[k] = np.clip(lit / safe, 0.0, 1.0)        # response per unit opacity
    out["alpha"] = alpha
    return out


def to_byte(a):
    return np.clip(np.round(a * 255.0), 0, 255).astype(np.uint8)


def main():
    root = os.path.dirname(os.path.abspath(__file__))
    default_out = os.path.join(root, "..", "..", "content", "pak01", "gfx", "smoke")
    out_dir = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else default_out)
    os.makedirs(out_dir, exist_ok=True)

    rng = np.random.default_rng(SEED)
    noise = ValueNoise(rng)
    blobs = make_blobs(rng)

    a = np.zeros((ROWS * SIZE, COLS * SIZE, 4), np.uint8)
    b = np.zeros((ROWS * SIZE, COLS * SIZE, 4), np.uint8)

    for f in range(FRAMES):
        lit = light_frame(puff_density(noise, blobs, f))
        r, c = divmod(f, COLS)
        ys = slice(r * SIZE, (r + 1) * SIZE)
        xs = slice(c * SIZE, (c + 1) * SIZE)
        # where the puff is transparent the response is meaningless; fade it
        # to a neutral grey so bilinear filtering at the edge stays clean
        edge = np.clip(lit["alpha"] * 8.0, 0.0, 1.0)

        def resp(k):
            return lit[k] * edge + 0.5 * (1.0 - edge)

        a[ys, xs, 0] = to_byte(resp("right"))
        a[ys, xs, 1] = to_byte(resp("left"))
        a[ys, xs, 2] = to_byte(resp("top"))
        a[ys, xs, 3] = to_byte(resp("bottom"))
        b[ys, xs, 0] = to_byte(resp("front"))
        b[ys, xs, 1] = to_byte(resp("back"))
        b[ys, xs, 2] = to_byte(lit["alpha"])
        b[ys, xs, 3] = 255
        print("frame %2d/%d  max alpha %.2f" % (f + 1, FRAMES, lit["alpha"].max()))

    write_png(os.path.join(out_dir, "smoke6a.png"), a)
    write_png(os.path.join(out_dir, "smoke6b.png"), b)
    print("wrote", out_dir)


if __name__ == "__main__":
    main()
