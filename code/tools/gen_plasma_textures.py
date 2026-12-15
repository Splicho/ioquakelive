#!/usr/bin/env python3
"""Textures for the FX-47 plasma styles (cg_plasmaStyle 3..7).

Writes content/pak01/gfx/plasma/*.png:
  glow.png   soft round glow (white, alpha = brightness) for additive sprites
  bead.png   a shaded liquid-metal bead with an alpha mask
  splat.png  an irregular goo splat with drips, white with an alpha mask
  line.png   a soft line across v, for electric arcs

Deterministic (fixed seeds).  Usage: python3 code/tools/gen_plasma_textures.py
"""
import os
import numpy as np
from PIL import Image

OUT = os.path.join(os.path.dirname(__file__), "..", "..", "content", "pak01", "gfx", "plasma")


def save(name, rgba):
    os.makedirs(OUT, exist_ok=True)
    img = Image.fromarray(np.clip(rgba * 255.0 + 0.5, 0, 255).astype(np.uint8), "RGBA")
    img.save(os.path.join(OUT, name), optimize=True)


def grid(n):
    y, x = np.mgrid[0:n, 0:n].astype(np.float64)
    return (x + 0.5) / n * 2.0 - 1.0, (y + 0.5) / n * 2.0 - 1.0


def glow():
    x, y = grid(64)
    r2 = x * x + y * y
    a = np.exp(-r2 * 5.0) * np.clip(1.0 - r2, 0.0, 1.0)
    a = a / a.max()
    rgba = np.stack([a, a, a, a], axis=-1)
    save("glow.png", rgba)


def bead():
    x, y = grid(64)
    r2 = x * x + y * y
    inside = r2 < 1.0
    z = np.sqrt(np.clip(1.0 - r2, 0.0, 1.0))
    n = np.stack([x, -y, z], axis=-1)
    light = np.array([-0.45, 0.6, 0.66])
    light /= np.linalg.norm(light)
    ndl = np.clip((n * light).sum(-1), 0.0, 1.0)
    refl = 2.0 * z[..., None] * n - np.array([0.0, 0.0, 1.0])
    spec = np.clip((refl * light).sum(-1), 0.0, 1.0) ** 40
    # Sky above, dark floor below, as a liquid metal mirrors them.
    env = np.where(refl[..., 1] > 0.0, 0.55 + 0.4 * refl[..., 1], 0.12 + 0.1 * (1.0 + refl[..., 1]))
    fres = (1.0 - z) ** 3
    v = np.clip(env * (0.6 + 0.4 * ndl) + spec * 1.2 + fres * 0.25, 0.0, 1.0)
    edge = np.clip((1.0 - np.sqrt(r2)) * 32.0, 0.0, 1.0)
    a = np.where(inside, edge, 0.0)
    rgba = np.stack([v * 0.96, v * 0.97, v, a], axis=-1)
    save("bead.png", rgba)


def splat():
    n = 128
    rng = np.random.default_rng(4747)
    x, y = grid(n)
    ang = np.arctan2(y, x)
    rad = np.sqrt(x * x + y * y)
    # A lumpy outline from a few low harmonics.
    edge = 0.52 * np.ones_like(ang)
    for k in range(2, 9):
        edge += rng.uniform(0.01, 0.05) / (k * 0.5) * np.cos(k * ang + rng.uniform(0, 6.283))
    a = np.clip((edge - rad) * 18.0, 0.0, 1.0)
    # Drips and droplets thrown out radially.
    for i in range(9):
        th = rng.uniform(0, 6.283)
        length = rng.uniform(0.15, 0.42)
        width = rng.uniform(0.035, 0.07)
        dx, dy = np.cos(th), np.sin(th)
        along = x * dx + y * dy
        across = -x * dy + y * dx
        r0 = 0.45
        t = np.clip((along - r0) / length, 0.0, 1.0)
        w = width * (1.0 - 0.6 * t)
        streak = np.clip((w - np.abs(across)) * 40.0, 0.0, 1.0) * (along > r0 - 0.05) * (along < r0 + length)
        a = np.maximum(a, streak)
        # A droplet at the end.
        cx, cy = dx * (r0 + length + 0.05), dy * (r0 + length + 0.05)
        d = np.sqrt((x - cx) ** 2 + (y - cy) ** 2)
        a = np.maximum(a, np.clip((width * 1.3 - d) * 40.0, 0.0, 1.0))
    for i in range(14):
        th = rng.uniform(0, 6.283)
        rr = rng.uniform(0.62, 0.92)
        cx, cy = np.cos(th) * rr, np.sin(th) * rr
        d = np.sqrt((x - cx) ** 2 + (y - cy) ** 2)
        a = np.maximum(a, np.clip((rng.uniform(0.015, 0.04) - d) * 50.0, 0.0, 1.0))
    # Thicker in the middle: brighter when it glows, denser as a stain.
    body = np.clip(1.0 - rad * 0.8, 0.35, 1.0)
    alpha = a * (0.55 + 0.45 * body)
    # Premultiplied: the additive glow (GL_ONE GL_ONE) ignores alpha, so the
    # colour must already be zero outside the shape.
    v = np.clip(body * alpha, 0.0, 1.0)
    rgba = np.stack([v, v, v, alpha], axis=-1)
    save("splat.png", rgba)


def line():
    w, h = 16, 32
    y = (np.arange(h) + 0.5) / h * 2.0 - 1.0
    core = np.exp(-(y * y) * 60.0)
    halo = np.exp(-(y * y) * 5.0) * 0.35
    v = np.clip(core + halo, 0.0, 1.0)
    col = np.tile(v[:, None], (1, w))
    rgba = np.stack([col, col, col, col], axis=-1)
    save("line.png", rgba)


if __name__ == "__main__":
    glow()
    bead()
    splat()
    line()
    print("wrote", os.path.abspath(OUT))
