#!/usr/bin/env python3
"""Generate the procedural gore assets used by cg_gore (FX-07).

Everything here is built from code: no third-party art is read. Output goes
into content/pak01 so it ends up in pak01.pk3:

  models/gore/eye.md3          eyeball with its optic nerve (2 surfaces)
  models/gore/eye.png          sclera, veins, iris, pupil (equirectangular)
  models/gore/nerve.png        pink, streaked nerve / vessel
  models/gore/flesh1.md3       lumpy flesh chunks
  models/gore/flesh2.md3
  models/gore/flesh.png
  models/gore/shard.md3        bent metal plate
  models/gore/bolt.md3         hex bolt
  models/gore/metal.png
  models/gore/metal_env.png    small environment gradient for the metal shine
  models/gore/chunk1-4.md3     FX-17: broken pieces of the dark corpse, torn faces raw
  models/gore/corpse.png       dark grey corpse shell (left) and raw torn meat (right)
  models/gore/corpse_n.png     its normal map (plate seams, scratches, meat fibres)
  models/gore/corpse_s.png     its specular map: dull shell, wet glossy meat
  (the blood's colour: dark, not very saturated red; FX-25. The stain
  shapes (mark, splat, streak, bead, puddle) store in rgb how much of the
  surface one layer takes away, premultiplied by their alpha: the shaders
  multiply the surface, so cg_goreQuality 0 stains are lit by it; the liquid
  gore reads only their alpha. FX-27: so do the mist and the drop, which
  multiply what is behind them)
  gfx/gore/mist.png            soft blood mist puff
  gfx/gore/drop.png            blood droplet
  gfx/gore/mark1.png           blood splats for floors and walls
  gfx/gore/mark2.png
  gfx/gore/splat1-4.png        organic splats for the FX-16 stains (metaballs + noise)
  gfx/gore/streak1-3.png       blood running down a wall (FX-16), top to bottom
  gfx/gore/bead.png            the drop at the head of a run
  gfx/gore/puddle1-2.png       a pool of blood that grows on the floor
  gfx/gore/dye.png             a cloud of blood dissolving in water
  gfx/gore/film.png            the blood film floating on the water surface

The shaders live in content/pak01/scripts/gore.shader (hand written).
Output is deterministic: run it again and git shows no change.

    python3 code/tools/gen_gore_assets.py [--out content/pak01]
"""

import argparse
import math
import os
import random
import struct

import numpy as np
from PIL import Image, ImageFilter
from scipy import ndimage

# ---------------------------------------------------------------- md3 writer

MD3_XYZ_SCALE = 1.0 / 64.0


def encode_normal(n):
    x, y, z = n
    length = math.sqrt(x * x + y * y + z * z) or 1.0
    x, y, z = x / length, y / length, z / length
    # ioq3 R_LoadMD3: high byte is atan2(y, x), low byte is acos(z),
    # both as fractions of 256 per full turn.
    a = int(round(math.atan2(y, x) * 256.0 / (2 * math.pi))) & 0xFF
    b = int(round(math.acos(max(-1.0, min(1.0, z))) * 256.0 / (2 * math.pi))) & 0xFF
    return (a << 8) | b


class Surface:
    def __init__(self, name, shader):
        self.name = name
        self.shader = shader
        self.verts = []   # (pos, normal, st)
        self.tris = []

    def add_vert(self, pos, normal, st):
        self.verts.append((pos, normal, st))
        return len(self.verts) - 1

    def add_tri(self, a, b, c):
        self.tris.append((a, b, c))

    def smooth_normals(self):
        acc = [[0.0, 0.0, 0.0] for _ in self.verts]
        for a, b, c in self.tris:
            pa, pb, pc = (np.array(self.verts[i][0]) for i in (a, b, c))
            n = np.cross(pb - pa, pc - pa)
            for i in (a, b, c):
                acc[i][0] += n[0]
                acc[i][1] += n[1]
                acc[i][2] += n[2]
        self.verts = [(p, tuple(acc[i]), st) for i, (p, _, st) in enumerate(self.verts)]

    def pack(self):
        nv, nt = len(self.verts), len(self.tris)
        header_size = 108
        ofs_shaders = header_size
        ofs_tris = ofs_shaders + 68
        ofs_st = ofs_tris + nt * 12
        ofs_xyz = ofs_st + nv * 8
        ofs_end = ofs_xyz + nv * 8
        out = bytearray()
        out += b"IDP3"
        out += self.name.encode().ljust(64, b"\0")
        out += struct.pack("<10i", 0, 1, 1, nv, nt, ofs_tris, ofs_shaders, ofs_st, ofs_xyz, ofs_end)
        out += self.shader.encode().ljust(64, b"\0") + struct.pack("<i", 0)
        for t in self.tris:
            out += struct.pack("<3i", *t)
        for _, _, st in self.verts:
            out += struct.pack("<2f", *st)
        for p, n, _ in self.verts:
            out += struct.pack("<3hH", *(int(round(c / MD3_XYZ_SCALE)) for c in p), encode_normal(n))
        assert len(out) == ofs_end
        return bytes(out)


def write_md3(path, name, surfaces):
    pts = np.array([v[0] for s in surfaces for v in s.verts])
    mins, maxs = pts.min(axis=0), pts.max(axis=0)
    radius = float(np.sqrt((pts ** 2).sum(axis=1)).max())
    header_size = 108
    ofs_frames = header_size
    ofs_tags = ofs_frames + 56
    ofs_surfs = ofs_tags
    blobs = [s.pack() for s in surfaces]
    ofs_end = ofs_surfs + sum(len(b) for b in blobs)
    out = bytearray()
    out += b"IDP3" + struct.pack("<i", 15)
    out += name.encode().ljust(64, b"\0")
    out += struct.pack("<9i", 0, 1, 0, len(surfaces), 0, ofs_frames, ofs_tags, ofs_surfs, ofs_end)
    out += struct.pack("<3f3f3ff", *mins, *maxs, 0, 0, 0, radius) + b"frame0".ljust(16, b"\0")
    for b in blobs:
        out += b
    assert len(out) == ofs_end
    with open(path, "wb") as f:
        f.write(out)


# ---------------------------------------------------------------- geometry

def uv_sphere(surface, radius_fn, rings, segs, center=(0, 0, 0)):
    """Sphere with the +X axis at texture (0.5, 0.5). radius_fn(dir) -> radius."""
    idx = {}
    for i in range(rings + 1):
        lat = math.pi * (i / rings - 0.5)          # -pi/2 .. pi/2
        for j in range(segs + 1):
            lon = 2 * math.pi * (j / segs - 0.5)    # -pi .. pi
            d = (math.cos(lat) * math.cos(lon), math.cos(lat) * math.sin(lon), math.sin(lat))
            r = radius_fn(d)
            p = tuple(center[k] + d[k] * r for k in range(3))
            idx[i, j] = surface.add_vert(p, d, (j / segs, 1.0 - i / rings))
    for i in range(rings):
        for j in range(segs):
            a, b = idx[i, j], idx[i, j + 1]
            c, d = idx[i + 1, j + 1], idx[i + 1, j]
            surface.add_tri(a, c, b)
            surface.add_tri(a, d, c)


def tube(surface, path_pts, radii, sides):
    """Closed-end tube along path_pts (list of 3-tuples)."""
    pts = [np.array(p, dtype=float) for p in path_pts]
    rings = []
    prev_n = None
    for k, p in enumerate(pts):
        if k == 0:
            t = pts[1] - pts[0]
        elif k == len(pts) - 1:
            t = pts[-1] - pts[-2]
        else:
            t = pts[k + 1] - pts[k - 1]
        t /= np.linalg.norm(t)
        if prev_n is None:
            ref = np.array([0.0, 0.0, 1.0]) if abs(t[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
            n = np.cross(t, ref)
        else:
            n = prev_n - t * np.dot(prev_n, t)
        n /= np.linalg.norm(n)
        prev_n = n
        b = np.cross(t, n)
        ring = []
        for s in range(sides + 1):
            ang = 2 * math.pi * s / sides
            d = n * math.cos(ang) + b * math.sin(ang)
            ring.append(surface.add_vert(tuple(p + d * radii[k]), tuple(d), (s / sides, k / (len(pts) - 1) * 3.0)))
        rings.append(ring)
    for k in range(len(rings) - 1):
        for s in range(sides):
            a, b = rings[k][s], rings[k][s + 1]
            c, d = rings[k + 1][s + 1], rings[k + 1][s]
            surface.add_tri(a, b, c)
            surface.add_tri(a, c, d)
    # cap the far end
    tip = surface.add_vert(tuple(pts[-1] + (pts[-1] - pts[-2]) * 0.3), tuple(pts[-1] - pts[-2]), (0.5, 3.0))
    for s in range(sides):
        surface.add_tri(rings[-1][s], rings[-1][s + 1], tip)


def make_eye(out_dir):
    eye = Surface("eye", "models/gore/eye")
    uv_sphere(eye, lambda d: 1.8, 10, 16)
    nerve = Surface("nerve", "models/gore/nerve")
    # The optic nerve leaves the back of the eye (-X) and curls a little.
    path = []
    n = 10
    for k in range(n + 1):
        t = k / n
        x = -1.5 - 9.0 * t
        y = 1.6 * math.sin(t * 2.4) * t
        z = -2.2 * t * t + 0.6 * math.sin(t * 5.0) * t
        path.append((x, y, z))
    radii = [0.62 - 0.36 * (k / n) for k in range(n + 1)]
    tube(nerve, path, radii, 6)
    nerve.smooth_normals()
    write_md3(os.path.join(out_dir, "eye.md3"), "models/gore/eye.md3", [eye, nerve])


def lumpy(rng, base, amount, lumps):
    centers = [(rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)) for _ in range(lumps)]
    centers = [np.array(c) / (np.linalg.norm(c) or 1.0) for c in centers]
    weights = [rng.uniform(-1, 1) for _ in range(lumps)]
    squash = np.array([1.0, rng.uniform(0.6, 0.85), rng.uniform(0.5, 0.75)])

    def radius(d):
        d = np.array(d)
        r = base
        for c, w in zip(centers, weights):
            r += amount * w * max(0.0, float(np.dot(d, c))) ** 3
        return r * float(np.linalg.norm(d * squash))
    return radius


def make_flesh(out_dir, seed, name, base):
    rng = random.Random(seed)
    s = Surface("flesh", "models/gore/flesh")
    uv_sphere(s, lumpy(rng, base, base * 0.55, 7), 7, 10)
    s.smooth_normals()
    write_md3(os.path.join(out_dir, name), "models/gore/" + name, [s])


def make_chunk(out_dir, seed, name, base, cuts):
    """FX-17: a broken piece of the body. A lumpy blob of the corpse's shell
    sliced by `cuts` jagged planes; the torn faces map to the raw meat side of
    corpse.png (u > 0.62), the rest to the dark shell, so the rim between them
    reads as torn edge."""
    rng = random.Random(seed)
    s = Surface("chunk", "models/gore/corpse")
    rings, segs = 9, 14
    radius = lumpy(rng, base, base * 0.5, 8)
    planes = []
    for _ in range(cuts):
        n = np.array([rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1)])
        n /= np.linalg.norm(n) or 1.0
        planes.append((n, base * rng.uniform(0.15, 0.45), rng.uniform(0, 100)))
    idx = {}
    for i in range(rings + 1):
        lat = math.pi * (i / rings - 0.5)
        for j in range(segs + 1):
            lon = 2 * math.pi * (j / segs - 0.5)
            d = np.array((math.cos(lat) * math.cos(lon), math.cos(lat) * math.sin(lon), math.sin(lat)))
            p = d * radius(tuple(d))
            st = (0.6 * j / segs, 1.0 - i / rings)
            for n, c, ph in planes:
                # a jagged cut: the plane wobbles with the angle around it
                t = np.cross(n, (0, 0, 1) if abs(n[2]) < 0.9 else (1, 0, 0))
                t /= np.linalg.norm(t)
                b = np.cross(n, t)
                ang = math.atan2(float(np.dot(p, b)), float(np.dot(p, t)))
                cj = c + base * 0.2 * (math.sin(ang * 5 + ph) + 0.6 * math.sin(ang * 11 + ph * 1.7) + 0.35 * math.sin(ang * 23 + ph * 2.3))
                h = float(np.dot(p, n))
                if h > cj:
                    # the torn face is lumpy, not a flat cut
                    q = p - n * (h - cj)
                    bump = math.sin(float(np.dot(q, t)) * 2.1 + ph) * math.sin(float(np.dot(q, b)) * 1.7 + ph * 0.5)
                    p = q + n * base * (0.16 * bump + 0.1 * rng.uniform(-1, 1))
                    # meat side of the texture, by where it lies on the cut
                    st = (0.66 + 0.15 * (1 + float(np.dot(p, t)) / (base * 1.6)), 0.5 + 0.45 * float(np.dot(p, b)) / (base * 1.6))
            idx[i, j] = s.add_vert(tuple(float(x) for x in p), tuple(float(x) for x in d), st)
    for i in range(rings):
        for j in range(segs):
            a, b2 = idx[i, j], idx[i, j + 1]
            c2, d2 = idx[i + 1, j + 1], idx[i + 1, j]
            s.add_tri(a, c2, b2)
            s.add_tri(a, d2, c2)
    s.smooth_normals()
    write_md3(os.path.join(out_dir, name), "models/gore/" + name, [s])


def extrude(surface, outline, thickness, bend):
    """Flat polygon (list of 2D points, convex-ish fan from centroid) extruded along Z and bent."""
    def place(x, y, z):
        return (x, y, z + bend * x * x)
    cx = sum(p[0] for p in outline) / len(outline)
    cy = sum(p[1] for p in outline) / len(outline)
    h = thickness / 2
    for side, zs, nz in ((0, h, 1.0), (1, -h, -1.0)):
        c = surface.add_vert(place(cx, cy, zs), (0, 0, nz), (0.5, 0.5))
        ring = [surface.add_vert(place(x, y, zs), (0, 0, nz), (0.5 + x / 12, 0.5 + y / 12)) for x, y in outline]
        for i in range(len(outline)):
            a, b = ring[i], ring[(i + 1) % len(outline)]
            if side == 0:
                surface.add_tri(c, a, b)
            else:
                surface.add_tri(c, b, a)
    for i in range(len(outline)):
        (x0, y0), (x1, y1) = outline[i], outline[(i + 1) % len(outline)]
        nx, ny = y1 - y0, -(x1 - x0)
        q = [surface.add_vert(place(x, y, z), (nx, ny, 0), (u, v))
             for (x, y, z, u, v) in ((x0, y0, h, 0, 0), (x1, y1, h, 1, 0), (x1, y1, -h, 1, 0.1), (x0, y0, -h, 0, 0.1))]
        surface.add_tri(q[0], q[2], q[1])
        surface.add_tri(q[0], q[3], q[2])


def make_shard(out_dir):
    rng = random.Random(7)
    outline = []
    for i in range(7):
        a = 2 * math.pi * i / 7
        r = rng.uniform(2.5, 5.0)
        outline.append((r * math.cos(a) * 1.3, r * math.sin(a)))
    s = Surface("shard", "models/gore/metal")
    extrude(s, outline, 0.7, 0.06)
    write_md3(os.path.join(out_dir, "shard.md3"), "models/gore/shard.md3", [s])


def make_bolt(out_dir):
    s = Surface("bolt", "models/gore/metal")
    # Hex head and a round shank, both as tubes along X.
    head = [(-1.6, 0, 0), (-0.4, 0, 0)]
    tube(s, head, [1.8, 1.8], 6)
    shank = [(-0.4 + 6.0 * k / 4, 0, 0) for k in range(5)]
    tube(s, shank, [0.8] * 5, 8)
    write_md3(os.path.join(out_dir, "bolt.md3"), "models/gore/bolt.md3", [s])


# ---------------------------------------------------------------- textures

def noise2d(rng, w, h, octaves, wrap_x=True):
    out = np.zeros((h, w))
    amp, total = 1.0, 0.0
    for o in range(octaves):
        gw, gh = 4 * 2 ** o, 2 * 2 ** o
        grid = rng.random((gh + 1, gw + 1))
        if wrap_x:
            grid[:, -1] = grid[:, 0]
        img = Image.fromarray((grid * 255).astype(np.uint8)).resize((w, h), Image.BICUBIC)
        out += amp * np.asarray(img, dtype=float) / 255.0
        total += amp
        amp *= 0.5
    return out / total


def save_rgba(path, arr):
    Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGBA").save(path, optimize=True)


def save_rgb(path, arr):
    Image.fromarray(np.clip(arr, 0, 255).astype(np.uint8), "RGB").save(path, optimize=True)


def make_eye_texture(path):
    rng = np.random.default_rng(11)
    w, h = 128, 64
    u = (np.arange(w) + 0.5) / w
    v = (np.arange(h) + 0.5) / h
    uu, vv = np.meshgrid(u, v)
    lon = (uu - 0.5) * 2 * math.pi
    lat = (0.5 - vv) * math.pi
    # angular distance from +X (the pupil axis)
    cosang = np.cos(lat) * np.cos(lon)
    ang = np.degrees(np.arccos(np.clip(cosang, -1, 1)))
    n = noise2d(rng, w, h, 4)
    sclera = np.stack([235 - 25 * n, 222 - 30 * n, 210 - 30 * n], axis=-1)
    # bloodshot veins: thin ridges of a noise field, stronger towards the back
    vein_field = noise2d(rng, w, h, 5)
    veins = np.clip(1.0 - np.abs(vein_field - 0.5) * 28.0, 0, 1) * np.clip((ang - 30) / 60, 0, 1)
    col = sclera * (1 - veins[..., None] * 0.8) + np.array([150, 10, 15]) * veins[..., None] * 0.8
    # back of the eye goes pink/red where it was torn
    back = np.clip((ang - 120) / 50, 0, 1)[..., None]
    col = col * (1 - back) + np.array([140, 30, 35]) * back
    # iris with radial fibres, pupil
    theta = np.arctan2(np.sin(lat), np.cos(lat) * np.sin(lon))
    fibres = 0.5 + 0.5 * np.sin(theta * 40 + n * 6)
    iris_col = np.stack([40 + 50 * fibres, 90 + 60 * fibres, 60 + 40 * fibres], axis=-1)
    iris = np.clip((32 - ang) / 2.0, 0, 1)[..., None]
    col = col * (1 - iris) + iris_col * iris
    ring = np.clip(1 - np.abs(ang - 31) / 2.0, 0, 1)[..., None]
    col = col * (1 - ring * 0.7) + np.array([20, 30, 25]) * ring * 0.7
    pupil = np.clip((14 - ang) / 1.5, 0, 1)[..., None]
    col = col * (1 - pupil) + np.array([8, 6, 6]) * pupil
    save_rgb(path, col)


def make_nerve_texture(path):
    rng = np.random.default_rng(12)
    w, h = 32, 64
    n = noise2d(rng, w, h, 3)
    streak = 0.5 + 0.5 * np.sin((np.arange(w)[None, :] / w) * 2 * math.pi * 5 + n * 3)
    r = 190 + 40 * streak - 30 * n
    g = 95 + 40 * streak - 30 * n
    b = 100 + 30 * streak - 20 * n
    save_rgb(path, np.stack([r, g, b], axis=-1))


def make_flesh_texture(path):
    rng = np.random.default_rng(13)
    w, h = 64, 64
    n = noise2d(rng, w, h, 4)
    fat = np.clip((noise2d(rng, w, h, 3) - 0.62) * 6, 0, 1)
    r = 120 + 70 * n
    g = 18 + 25 * n
    b = 22 + 20 * n
    col = np.stack([r, g, b], axis=-1)
    col = col * (1 - fat[..., None]) + np.array([225, 200, 160]) * fat[..., None]
    dark = np.clip((0.35 - n) * 4, 0, 1)[..., None]
    col = col * (1 - dark * 0.6) + np.array([50, 5, 8]) * dark * 0.6
    save_rgb(path, col)


def make_corpse_textures(base_path):
    """FX-17: the debris reads as the dark, broken body (Quake Live darkens a
    corpse to about cg_deadBodyColor 0x101010 x2): a dark grey shell with
    plate seams and scratches on the left 60%, raw wet meat on the right.
    Writes corpse.png, corpse_n.png (normal) and corpse_s.png (specular, gloss
    in alpha)."""
    rng = np.random.default_rng(171)
    w = h = 128
    n = noise2d(rng, w, h, 5)
    n2 = noise2d(rng, w, h, 3)
    u = (np.arange(w)[None, :] + 0.5) / w + 0.0 * n
    # the torn boundary is ragged
    edge = 0.6 + 0.05 * (n2 - 0.5) * 2
    meat = np.clip((u - edge) * 40, 0, 1)
    meat = np.broadcast_to(meat, (h, w))

    # shell: dark grey plates, engraved seams, scratches, grime
    yy, xx = np.mgrid[0:h, 0:w]
    seam = ((np.abs(((xx + 6 * n2 * 8) % 32) - 16) > 15.0) | (np.abs(((yy + 5 * n * 8) % 40) - 20) > 19.0)).astype(float)
    seam = ndimage.gaussian_filter(seam, 0.7)
    scratch = np.clip((noise2d(rng, w, h, 6) - 0.72) * 6, 0, 1) * np.clip(np.sin(xx * 0.9 + yy * 0.4 + n * 9) * 2 - 1.2, 0, 1)
    grey = 30 + 16 * n - 16 * seam + 14 * scratch
    shell = np.stack([grey, grey * 0.97, grey * 0.95], axis=-1)
    # a few smears of blood on the shell
    smear = np.clip((noise2d(rng, w, h, 4) - 0.66) * 4, 0, 1)[..., None]
    shell = shell * (1 - smear * 0.7) + np.array([38, 4, 5]) * smear * 0.7

    # meat: dark red fibres with fat and darker clots
    fib = 0.5 + 0.5 * np.sin(yy * 0.55 + n * 14)
    fat = np.clip((n2 - 0.7) * 5, 0, 1)
    r = 48 + 26 * fib * n + 10 * n
    g = 4 + 6 * fib
    b = 5 + 4 * fib
    raw = np.stack([r, g, b], axis=-1)
    raw = raw * (1 - fat[..., None] * 0.6) + np.array([85, 58, 46]) * fat[..., None] * 0.6
    clot = np.clip((0.35 - n) * 4, 0, 1)[..., None]
    raw = raw * (1 - clot * 0.6) + np.array([16, 1, 2]) * clot * 0.6

    m = meat[..., None]
    col = shell * (1 - m) + raw * m
    save_rgb(base_path + ".png", col)

    # height: seams down, scratches down a little, fibres and lumps on the meat
    height = (0.6 + 0.25 * n - 0.45 * seam - 0.12 * scratch) * (1 - meat) + (0.45 + 0.3 * fib * 0.5 + 0.3 * n2) * meat
    height = ndimage.gaussian_filter(height, 0.8)
    gy, gx = np.gradient(height)
    k = 3.0
    nx, ny, nz = -gx * k, gy * k, np.ones_like(height)
    l = np.sqrt(nx * nx + ny * ny + nz * nz)
    nrm = np.stack([(nx / l * 0.5 + 0.5) * 255, (ny / l * 0.5 + 0.5) * 255, (nz / l * 0.5 + 0.5) * 255], axis=-1)
    save_rgb(base_path + "_n.png", nrm)

    # specular: the shell dull with a sheen on the scratches, the meat wet
    spec = 0.04 + 0.05 * scratch
    spec = spec * (1 - meat) + 0.06 * meat
    gloss = (0.35 + 0.2 * scratch - 0.2 * seam) * (1 - meat) + (0.6 + 0.12 * n) * meat
    sp = np.stack([spec * 255, spec * 255, spec * 255, np.clip(gloss, 0, 1) * 255], axis=-1)
    save_rgba(base_path + "_s.png", sp)


def make_metal_texture(path):
    rng = np.random.default_rng(14)
    w, h = 64, 64
    brushed = rng.random((h, 1)) * np.ones((1, w))
    brushed = np.asarray(Image.fromarray((brushed * 255).astype(np.uint8)).filter(
        ImageFilter.BoxBlur(1)), dtype=float) / 255
    n = noise2d(rng, w, h, 3)
    base = 95 + 50 * brushed + 30 * n
    col = np.stack([base, base * 0.98, base * 1.04], axis=-1)
    burn = np.clip((n - 0.62) * 5, 0, 1)[..., None]
    col = col * (1 - burn) + np.array([60, 45, 40]) * burn
    for _ in range(14):
        y = rng.integers(0, h)
        x0 = rng.integers(0, w - 16)
        col[y, x0:x0 + rng.integers(6, 16)] = 200
    save_rgb(path, col)


def make_env_texture(path):
    h = 32
    v = np.linspace(0, 1, h)[:, None] * np.ones((1, 32))
    sky = np.clip(1 - v * 1.6, 0, 1)
    r = 30 + 170 * sky
    g = 30 + 175 * sky
    b = 40 + 190 * sky
    save_rgb(path, np.stack([r, g, b], axis=-1))


def soft_disc(size, rng, rough):
    c = (np.arange(size) + 0.5) / size * 2 - 1
    xx, yy = np.meshgrid(c, c)
    rr = np.sqrt(xx * xx + yy * yy)
    ang = np.arctan2(yy, xx)
    wobble = np.zeros_like(rr)
    for k in range(3, 9):
        wobble += rng.uniform(-1, 1) * np.cos(ang * k + rng.uniform(0, 6.28)) / k
    return rr * (1 + rough * wobble)


def make_mist(path):
    rng = np.random.default_rng(15)
    size = 64
    rr = soft_disc(size, rng, 0.25)
    n = noise2d(rng, size, size, 4, wrap_x=False)
    a = np.clip(1 - rr, 0, 1) ** 1.5 * (0.55 + 0.9 * n)
    a = np.clip(a, 0, 1) * 255
    col = np.stack([np.full_like(a, 110), np.full_like(a, 30), np.full_like(a, 28), a], axis=-1)
    save_rgba(path, _absorb(col))


def make_drop(path):
    size = 32
    c = (np.arange(size) + 0.5) / size * 2 - 1
    xx, yy = np.meshgrid(c, c)
    rr = np.sqrt(xx * xx + yy * yy)
    a = np.clip((0.85 - rr) * 6, 0, 1) * 255
    hl = np.clip(1 - np.sqrt((xx + 0.3) ** 2 + (yy + 0.3) ** 2) * 4, 0, 1)
    r = 96 + 110 * hl
    g = 24 + 90 * hl
    b = 22 + 90 * hl
    save_rgba(path, _absorb(np.stack([r, g, b, a], axis=-1)))


def make_mark(path, seed):
    rng = np.random.default_rng(seed)
    size = 128
    c = (np.arange(size) + 0.5) / size * 2 - 1
    xx, yy = np.meshgrid(c, c)
    rr = soft_disc(size, rng, 0.45)
    a = np.clip((0.45 - rr) * 10, 0, 1)
    # satellite droplets and a couple of streaks
    for _ in range(26):
        ang = rng.uniform(0, 2 * math.pi)
        dist = rng.uniform(0.4, 0.92)
        rad = rng.uniform(0.015, 0.06) * (1.2 - dist)
        px, py = math.cos(ang) * dist, math.sin(ang) * dist
        d = np.sqrt((xx - px) ** 2 + (yy - py) ** 2)
        a = np.maximum(a, np.clip((rad - d) / 0.01, 0, 1))
    for _ in range(5):
        ang = rng.uniform(0, 2 * math.pi)
        dx, dy = math.cos(ang), math.sin(ang)
        along = xx * dx + yy * dy
        across = np.abs(-xx * dy + yy * dx)
        width = 0.04 * np.clip(1 - along / 0.85, 0, 1)
        a = np.maximum(a, ((along > 0.2) & (along < 0.85) & (across < width)).astype(float))
    n = noise2d(rng, size, size, 4, wrap_x=False)
    # edge fade so the clamped decal never shows a square border
    edge = np.clip((1 - np.maximum(np.abs(xx), np.abs(yy))) * 12, 0, 1)
    a = a * edge
    r = 64 + 30 * n
    g = 20 + 8 * n
    b = 19 + 8 * n
    alpha = a * (200 + 55 * n)
    save_rgba(path, _absorb(np.stack([r, g, b, alpha], axis=-1)))


def _grid(w, h):
    x = (np.arange(w) + 0.5) / w * 2 - 1
    y = (np.arange(h) + 0.5) / h * 2 - 1
    return np.meshgrid(x, y)


def _warp(rng, xx, yy, amount, octaves=3):
    """Domain warp: wobbly, liquid outlines instead of geometric ones."""
    h, w = xx.shape
    nx = noise2d(rng, w, h, octaves, wrap_x=False) * 2 - 1
    ny = noise2d(rng, w, h, octaves, wrap_x=False) * 2 - 1
    return xx + amount * nx, yy + amount * ny


def _metaballs(xx, yy, balls):
    """Compact (Wyvill) metaballs, influence 2r: neighbours melt together
    but far ones do not, so thin fingers stay thin. 1.0 is the surface of a
    lone ball."""
    f = np.zeros_like(xx)
    for cx, cy, r in balls:
        q = 1 - ((xx - cx) ** 2 + (yy - cy) ** 2) / (4 * r * r)
        f += np.maximum(q, 0) ** 3
    return f / 0.421875


def _blood(rng, f, px, alpha_in=0.93):
    """Colour and alpha of a blood field: soft but defined edge about `px`
    texels wide, a darker, thicker rim (drying first) and a slightly uneven
    wet interior."""
    h, w = f.shape
    inside = f >= 1.0
    sd = ndimage.distance_transform_edt(inside) - ndimage.distance_transform_edt(~inside)  # texels to the outline
    edge = np.clip(sd / px + 0.5, 0, 1)
    edge = edge * edge * (3 - 2 * edge)
    rim = np.exp(-np.maximum(sd, 0) / (1.6 * px))  # 1 at the outline, 0 inside
    n = noise2d(rng, w, h, 4, wrap_x=False)
    a = edge * (alpha_in + (1 - alpha_in) * rim) * (0.94 + 0.06 * n)
    r = (70 + 20 * n) * (1 - 0.12 * rim)
    g = (22 + 8 * n) * (1 - 0.1 * rim) + 2 * rim
    b = (20 + 8 * n) * (1 - 0.1 * rim) + 1 * rim
    return np.stack([r, g, b, a * 255], axis=-1)


def _absorb(col):
    """FX-25: a stain texture keeps its shape in the alpha (the liquid gore
    reads only that) and in rgb how much of the surface it takes away,
    premultiplied: the blood's colour is what one layer lets through, so the
    stain is lit by the surface under it (gore.shader multiplies it)."""
    a = col[..., 3:4] / 255.0
    out = col.copy()
    out[..., :3] = (255.0 - col[..., :3]) * a
    return out


def _border(xx, yy, margin=0.06):
    return np.clip((1 - np.maximum(np.abs(xx), np.abs(yy))) / margin, 0, 1)


def make_splat(path, seed):
    """A splash of blood: merged blobs, splash fingers ending in beads and
    satellite droplets, some elongated towards the centre."""
    rng = np.random.default_rng(seed)
    size = 256
    xx, yy = _grid(size, size)
    wx, wy = _warp(rng, xx, yy, 0.07, octaves=4)
    balls = [(rng.uniform(-0.05, 0.05), rng.uniform(-0.05, 0.05), rng.uniform(0.24, 0.29))]
    for _ in range(rng.integers(6, 11)):
        ang, d = rng.uniform(0, 2 * math.pi), rng.uniform(0.1, 0.34)
        balls.append((math.cos(ang) * d, math.sin(ang) * d, rng.uniform(0.08, 0.17)))
    # fingers: chains of shrinking balls ending in a bead
    for _ in range(rng.integers(3, 7)):
        ang = rng.uniform(0, 2 * math.pi)
        length = rng.uniform(0.35, 0.72)
        steps = 12
        for k in range(steps):
            t = (k + 1) / steps
            d = 0.2 + (length - 0.2) * t
            wob = 0.04 * math.sin(t * 5 + ang * 3)
            r = 0.05 * (1 - 0.6 * t)
            balls.append((math.cos(ang + wob) * d, math.sin(ang + wob) * d, r))
        d = length + 0.02
        balls.append((math.cos(ang) * d, math.sin(ang) * d, rng.uniform(0.03, 0.05)))
    f = _metaballs(wx, wy, balls)
    # satellite droplets, the faster ones stretched along their flight
    for _ in range(rng.integers(14, 26)):
        ang, d = rng.uniform(0, 2 * math.pi), rng.uniform(0.45, 0.88)
        r = rng.uniform(0.01, 0.035) * (1.15 - d)
        cx, cy = math.cos(ang) * d, math.sin(ang) * d
        f += _metaballs(wx, wy, [(cx, cy, r)])
        if rng.random() < 0.4:
            f += _metaballs(wx, wy, [(cx - math.cos(ang) * r * 1.4, cy - math.sin(ang) * r * 1.4, r * 0.6),
                                     (cx - math.cos(ang) * r * 2.6, cy - math.sin(ang) * r * 2.6, r * 0.35)])
    col = _blood(rng, f, 2.0)
    col[..., 3] *= _border(xx, yy)
    save_rgba(path, _absorb(col))


def make_streak(path, seed):
    """Blood running down a wall, top (t = 0, under the splat) to the head
    (t = 1). It wobbles, thins out and thickens where it paused; the rows
    past the head and the side columns are transparent, so the clamped decal
    is revealed by stretching t. The head itself is gore/bead."""
    rng = np.random.default_rng(seed)
    w, h = 32, 256
    xx, yy = _grid(w, h)
    t = (yy + 1) / 2
    p1, p2 = rng.uniform(0, 2 * math.pi, 2)
    f1, f2 = rng.uniform(1.2, 2.2), rng.uniform(3.5, 6.0)
    centre = (0.16 * np.sin(2 * math.pi * f1 * t + p1) + 0.07 * np.sin(2 * math.pi * f2 * t + p2)) * np.clip(t * 5, 0, 1)
    width = 0.2 + 0.5 * (1 - np.clip(t / 0.95, 0, 1)) ** 1.3
    for _ in range(rng.integers(2, 4)):
        tk = rng.uniform(0.2, 0.85)
        width += rng.uniform(0.1, 0.22) * np.exp(-((t - tk) / 0.035) ** 2)
    width = width * (1 - 0.6 * np.clip((t - 0.9) / 0.08, 0, 1))
    d = np.abs(xx - centre)
    f = np.exp((width - d) * 3.0)  # 1 at the edge, the same as a metaball
    col = _blood(rng, f, 1.2, alpha_in=0.95)
    col[..., 3] *= np.clip((0.985 - t) * 80, 0, 1) * np.clip((1 - np.abs(xx)) * 8, 0, 1)
    save_rgba(path, _absorb(col))


def make_bead(path):
    """The drop that gathers at the head of a run: heavier at the bottom."""
    rng = np.random.default_rng(45)
    size = 64
    xx, yy = _grid(size, size)
    wx, wy = _warp(rng, xx, yy, 0.03)
    f = _metaballs(wx, wy, [(0, 0.12, 0.42), (0, -0.22, 0.28), (0, -0.45, 0.16)])
    col = _blood(rng, f, 1.5, alpha_in=0.95)
    col[..., 3] *= _border(xx, yy, 0.1)
    save_rgba(path, _absorb(col))


def make_puddle(path, seed):
    """A pool that spreads on the floor: one smooth body with a few lobes."""
    rng = np.random.default_rng(seed)
    size = 256
    xx, yy = _grid(size, size)
    wx, wy = _warp(rng, xx, yy, 0.05, octaves=2)
    balls = [(0, 0, 0.42)]
    for _ in range(rng.integers(4, 7)):
        ang, d = rng.uniform(0, 2 * math.pi), rng.uniform(0.2, 0.45)
        balls.append((math.cos(ang) * d, math.sin(ang) * d, rng.uniform(0.14, 0.26)))
    f = _metaballs(wx, wy, balls)
    col = _blood(rng, f, 3.0, alpha_in=0.93)
    col[..., 3] *= _border(xx, yy)
    save_rgba(path, _absorb(col))


def make_dye(path):
    rng = np.random.default_rng(43)
    size = 64
    rr = soft_disc(size, rng, 0.3)
    n = noise2d(rng, size, size, 4, wrap_x=False)
    a = np.clip(1 - rr, 0, 1) ** 2.2 * (0.45 + 0.9 * n)
    a = np.clip(a, 0, 1) * 235
    col = np.stack([np.full_like(a, 92) + 20 * n, np.full_like(a, 4), np.full_like(a, 7), a], axis=-1)
    save_rgba(path, col)


def make_film(path):
    rng = np.random.default_rng(44)
    size = 128
    rr = soft_disc(size, rng, 0.35)
    n = noise2d(rng, size, size, 5, wrap_x=False)
    # thin, streaky film: denser in the middle, tendrils at the edge
    a = np.clip((0.85 - rr) * 3, 0, 1) * np.clip((n - 0.3) * 2.2, 0, 1)
    c = (np.arange(size) + 0.5) / size * 2 - 1
    xx, yy = np.meshgrid(c, c)
    a *= np.clip((1 - np.maximum(np.abs(xx), np.abs(yy))) * 12, 0, 1)
    col = np.stack([np.full_like(a, 105) + 25 * n, np.full_like(a, 6), np.full_like(a, 9), a * 210], axis=-1)
    save_rgba(path, col)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    here = os.path.dirname(os.path.abspath(__file__))
    ap.add_argument("--out", default=os.path.join(here, "..", "..", "content", "pak01"))
    args = ap.parse_args()

    models = os.path.join(args.out, "models", "gore")
    gfx = os.path.join(args.out, "gfx", "gore")
    os.makedirs(models, exist_ok=True)
    os.makedirs(gfx, exist_ok=True)

    make_eye(models)
    make_flesh(models, 21, "flesh1.md3", 3.2)
    make_flesh(models, 22, "flesh2.md3", 2.4)
    make_shard(models)
    make_bolt(models)
    make_chunk(models, 171, "chunk1.md3", 3.4, 1)
    make_chunk(models, 172, "chunk2.md3", 2.8, 2)
    make_chunk(models, 173, "chunk3.md3", 2.3, 1)
    make_chunk(models, 174, "chunk4.md3", 3.0, 2)

    make_eye_texture(os.path.join(models, "eye.png"))
    make_nerve_texture(os.path.join(models, "nerve.png"))
    make_flesh_texture(os.path.join(models, "flesh.png"))
    make_metal_texture(os.path.join(models, "metal.png"))
    make_env_texture(os.path.join(models, "metal_env.png"))
    make_corpse_textures(os.path.join(models, "corpse"))

    make_mist(os.path.join(gfx, "mist.png"))
    make_drop(os.path.join(gfx, "drop.png"))
    make_mark(os.path.join(gfx, "mark1.png"), 31)
    make_mark(os.path.join(gfx, "mark2.png"), 32)
    for i in range(4):
        make_splat(os.path.join(gfx, "splat%d.png" % (i + 1)), 51 + i)
    for i in range(3):
        make_streak(os.path.join(gfx, "streak%d.png" % (i + 1)), 61 + i)
    make_bead(os.path.join(gfx, "bead.png"))
    for i in range(2):
        make_puddle(os.path.join(gfx, "puddle%d.png" % (i + 1)), 71 + i)
    make_dye(os.path.join(gfx, "dye.png"))
    make_film(os.path.join(gfx, "film.png"))


if __name__ == "__main__":
    main()
