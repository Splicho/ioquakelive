#!/usr/bin/env python3
"""Generate the sprites of the zone particles (FX-02).

Everything is drawn from code: no third-party art is read. Output goes into
content/pak01/gfx/misc so it ends up in pak01.pk3:

  ioql_fly.png     a fly seen from above: dark body, two clear wings
  ioql_leaf.png    a light leaf with its veins, tinted by the vertex colour
  ioql_bubble.png  a bubble: bright rim, clear middle, a highlight
  ioql_spark.png   a four-pointed glint
  ioql_drop.png    a water drop: rounded, bright edge and highlight
  ioql_wisp.png    a soft, uneven puff of steam or smoke

The images are premultiplied (rgb already times alpha), for the shaders in
content/pak01/scripts/ioql_zones.shader, which blend with
GL_ONE GL_ONE_MINUS_SRC_ALPHA: rgb is the light a particle adds, alpha how
much of what is behind it it covers.
Output is deterministic: run it again and git shows no change.

    python3 code/tools/gen_zone_sprites.py [--out content/pak01]
"""

import argparse
import os

import numpy as np
from PIL import Image

N = 64


def grid(n=N):
    # Pixel centres in -1..1, y up.
    c = (np.arange(n) + 0.5) / n * 2.0 - 1.0
    x, y = np.meshgrid(c, -c)
    return x, y


def smooth(e0, e1, v):
    t = np.clip((v - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def save(path, rgb, a):
    rgb = np.clip(rgb, 0.0, 1.0)
    a = np.clip(a, 0.0, 1.0)
    if rgb.ndim == 2:
        rgb = np.stack([rgb] * 3, axis=-1)
    # Premultiply: the shader adds rgb and covers by alpha.
    out = np.concatenate([rgb * a[..., None], a[..., None]], axis=-1)
    img = Image.fromarray((out * 255.0 + 0.5).astype(np.uint8), "RGBA")
    img.save(path, optimize=True)


def value_noise(n, cells, seed):
    rng = np.random.RandomState(seed)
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


def fbm(n, seed):
    v = np.zeros((n, n))
    amp, total = 1.0, 0.0
    for o, cells in enumerate((3, 6, 12, 24)):
        v += amp * value_noise(n, cells, seed + o)
        total += amp
        amp *= 0.5
    return v / total


def ellipse(x, y, cx, cy, rx, ry, soft):
    d = np.sqrt(((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2)
    return 1.0 - smooth(1.0 - soft, 1.0, d)


def fly(out):
    x, y = grid()
    # Head, thorax and abdomen along y, dark and nearly opaque.
    head = ellipse(x, y, 0, 0.42, 0.15, 0.13, 0.35)
    thorax = ellipse(x, y, 0, 0.17, 0.2, 0.2, 0.3)
    abdomen = ellipse(x, y, 0, -0.25, 0.19, 0.33, 0.3)
    body = np.maximum(np.maximum(head, thorax), abdomen)
    # Two wings, swept back, faintly milky.
    wings = np.zeros_like(x)
    for s in (-1, 1):
        ang = np.radians(-30 * s)
        wx = (x - 0.3 * s) * np.cos(ang) - (y + 0.02) * np.sin(ang)
        wy = (x - 0.3 * s) * np.sin(ang) + (y + 0.02) * np.cos(ang)
        wings = np.maximum(wings, ellipse(wx, wy, 0, 0, 0.32, 0.5, 0.4))
    vein = wings * (np.abs(np.sin(np.arctan2(y, x) * 7.0)) < 0.12) * 0.25
    a = np.maximum(body * 0.98, wings * 0.38 + vein)
    # The eyes catch a little light, the wings a sheen; the body stays dark.
    eyes = ellipse(np.abs(x), y, 0.08, 0.45, 0.06, 0.06, 0.5)
    rgb = wings * (1 - body) * 0.55 + eyes * 0.35 + body * 0.06
    save(os.path.join(out, "ioql_fly.png"), rgb, a)


def leaf(out):
    x, y = grid()
    # Rotated a bit so a spinning leaf does not look like a stamp.
    ang = np.radians(25)
    u = x * np.cos(ang) - y * np.sin(ang)
    v = x * np.sin(ang) + y * np.cos(ang)
    # Width along the leaf: pointed at both ends, fuller near the stem.
    t = (v + 0.85) / 1.7
    half = 0.42 * np.sin(np.clip(t, 0, 1) * np.pi) ** 0.8 * (1.0 + 0.25 * (0.5 - t))
    inside = smooth(0.0, 0.05, half - np.abs(u)) * (t > 0) * (t < 1)
    stem = (np.abs(u) < 0.025) * (v < -0.8) * (v > -0.98)
    rib = np.exp(-(u / 0.025) ** 2)
    side = np.abs(np.sin((v - np.abs(u) * 0.9) * np.pi / 0.22))
    side_veins = (side < 0.12) * (np.abs(u) < half * 0.85)
    shade = 0.82 + 0.18 * fbm(N, 7) - 0.18 * rib - 0.12 * side_veins - 0.12 * smooth(0.6, 1.0, np.abs(u) / np.maximum(half, 1e-3))
    a = np.maximum(inside, stem * 0.9)
    save(os.path.join(out, "ioql_leaf.png"), shade, a)


def bubble(out):
    x, y = grid()
    r = np.sqrt(x * x + y * y)
    rim = np.exp(-((r - 0.78) / 0.09) ** 2)
    inside = 1.0 - smooth(0.82, 0.9, r)
    spot = np.exp(-(((x + 0.3) / 0.14) ** 2 + ((y - 0.32) / 0.1) ** 2))
    spot2 = np.exp(-(((x - 0.35) / 0.08) ** 2 + ((y + 0.38) / 0.06) ** 2)) * 0.5
    rgb = np.clip(rim * 0.9 + spot * 1.0 + spot2 + inside * 0.05, 0, 1)
    a = np.clip(inside * 0.08 + rim * 0.45 + spot * 0.6, 0, 1)
    # Premultiplied: rgb may be up to alpha only, so carry the light in a
    # little more coverage where it is bright.
    a = np.maximum(a, rgb * 0.8)
    save(os.path.join(out, "ioql_bubble.png"), np.where(a > 0, np.minimum(rgb / np.maximum(a, 1e-4), 1.0), 0), a)


def spark(out):
    x, y = grid()
    r = np.sqrt(x * x + y * y)
    core = np.exp(-(r / 0.12) ** 2)
    rays = np.exp(-(x / 0.035) ** 2) * np.exp(-(np.abs(y) / 0.6) ** 1.5)
    rays += np.exp(-(y / 0.035) ** 2) * np.exp(-(np.abs(x) / 0.6) ** 1.5)
    halo = np.exp(-(r / 0.35) ** 2) * 0.35
    v = np.clip(core + rays * 0.8 + halo, 0, 1) * (1.0 - smooth(0.9, 1.0, r))
    save(os.path.join(out, "ioql_spark.png"), np.ones_like(v), v)


def drop(out):
    x, y = grid()
    r = np.sqrt(x * x + y * y)
    body = 1.0 - smooth(0.62, 0.8, r)
    edge = np.exp(-((r - 0.62) / 0.12) ** 2) * body
    spot = np.exp(-(((x + 0.22) / 0.13) ** 2 + ((y - 0.25) / 0.13) ** 2))
    rgb = np.clip(0.35 * body + 0.6 * edge + spot, 0, 1)
    a = np.clip(body * 0.35 + edge * 0.3 + spot * 0.5, 0, 1)
    a = np.maximum(a, rgb * 0.7)
    save(os.path.join(out, "ioql_drop.png"), np.where(a > 0, np.minimum(rgb / np.maximum(a, 1e-4), 1.0), 0), a)


def wisp(out):
    x, y = grid()
    r = np.sqrt(x * x + y * y)
    n = fbm(N, 21)
    fall = 1.0 - smooth(0.25, 1.0, r + (n - 0.5) * 0.5)
    a = np.clip(fall * (0.55 + 0.6 * n), 0, 1) ** 1.3
    save(os.path.join(out, "ioql_wisp.png"), np.ones_like(a), a * 0.9)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "..", "content", "pak01"))
    args = ap.parse_args()
    out = os.path.join(args.out, "gfx", "misc")
    os.makedirs(out, exist_ok=True)
    for f in (fly, leaf, bubble, spark, drop, wisp):
        f(out)


if __name__ == "__main__":
    main()
