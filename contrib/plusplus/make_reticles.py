#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate the original geometric crosshairs shipped with the client."""

import argparse
from math import hypot
from pathlib import Path
from struct import pack


SIZE = 64
SAMPLES = 4
DEST = Path(__file__).resolve().parents[2] / "content/pak01/gfx/pp"


def plus(x, y, radius, width, gap=0):
    return max(min(x, y) - width, max(x, y) - radius, gap - max(x, y))


def corners(x, y):
    return max(abs(max(x, y) - 18) - 2, 9 - min(x, y))


def tee(x, y):
    return min(max(abs(x - 15) - 8, abs(y) - 2), max(x - 2, abs(y - 15) - 8))


# Each function returns a negative value inside its shape. x and v are
# distances to the vertical and horizontal axes. y increases downwards.
# The last column gives the width of a black keyline around the white ink.
SHAPES = {
    "dot":          (lambda x, v, r, y: r - 5, 0),
    "dotoutline":   (lambda x, v, r, y: r - 5, 2.5),
    "square":       (lambda x, v, r, y: max(x, v) - 5, 0),
    "diamond":      (lambda x, v, r, y: abs(x + v - 18) - 3, 0),
    "diamonddot":   (lambda x, v, r, y: min(r - 4, abs(x + v - 20) - 2.5), 1.5),
    "ring":         (lambda x, v, r, y: abs(r - 13) - 2.5, 0),
    "circleopen":   (lambda x, v, r, y: max(abs(r - 17) - 2.5, 4 - min(x, v)), 0),
    "bullseye":     (lambda x, v, r, y: min(r - 4, abs(r - 17) - 2), 0),
    "boxdot":       (lambda x, v, r, y: min(r - 4, abs(max(x, v) - 14) - 2), 0),
    "bigplus":      (lambda x, v, r, y: plus(x, v, 24, 4), 0),
    "plusdot":      (lambda x, v, r, y: min(r - 3.5, plus(x, v, 22, 2, 9)), 0),
    "splitplus":    (lambda x, v, r, y: plus(x, v, 20, 3, 6), 0),
    "thinplus":     (lambda x, v, r, y: plus(x, v, 20, 2), 0),
    "plusoutline":  (lambda x, v, r, y: plus(x, v, 16, 2), 2),
    "x":            (lambda x, v, r, y: max(abs(x - v) - 3, x + v - 30), 0),
    "xdot":         (lambda x, v, r, y: min(r - 4, max(abs(x - v) - 3, abs(x + v - 23) - 9)), 0),
    "brackets":     (lambda x, v, r, y: max(x - 19, v - 14, 10 - x, min(15 - x, 10 - v)), 0),
    "corners":      (lambda x, v, r, y: corners(x, v), 0),
    "cornerdot":    (lambda x, v, r, y: min(r - 4, corners(x, v)), 0),
    "chevron":      (lambda x, v, r, y: max(x - 17, abs(y - x) - 3), 0),
    "triangle":     (lambda x, v, r, y: abs(max(0.8 * x - 0.6 * y - 7, y - 13)) - 2, 0),
    "tee":          (lambda x, v, r, y: tee(x, y), 0),
    "teedot":       (lambda x, v, r, y: min(r - 3.5, tee(x, y)), 0),
    "arc":          (lambda x, v, r, y: min(r - 4, max(abs(r - 16) - 2, -y)), 0),
    "wings":        (lambda x, v, r, y: min(r - 3.5, max(abs(x - 16) - 8, abs(y + x / 2 - 4) - 2.5)), 0),
    "compass":      (lambda x, v, r, y: max(r - 24, 7 - r, min(x, v) - (r - 6) / 3), 0),
    "petals":       (lambda x, v, r, y: hypot(max(x, v) - 14, 1.6 * min(x, v)) - 8, 0),
    "halo":         (lambda x, v, r, y: min(abs(r - 15) - 2, plus(x, v, 26, 2, 12)), 0),
}


def pixel(shape, outline, column, row):
    white = covered = 0
    for j in range(SAMPLES):
        y = row + (j + 0.5) / SAMPLES - SIZE / 2
        for i in range(SAMPLES):
            x = column + (i + 0.5) / SAMPLES
            d = shape(x, abs(y), hypot(x, y), y)
            white += d <= 0
            covered += d <= outline
    # Use straight alpha. Extend the edge color into transparent texels
    # so linear texture filtering doesn't introduce a dark or light fringe.
    color = round(255 * white / covered) if covered else (0 if outline else 255)
    return bytes((color, color, color, round(255 * covered / SAMPLES**2)))


def render(shape, outline):
    # Uncompressed 32-bit BGRA, bottom row first, eight bits of alpha.
    data = bytearray(pack("<BBB9xHHBB", 0, 0, 2, SIZE, SIZE, 32, 8))
    for y in reversed(range(SIZE)):
        half = [pixel(shape, outline, x, y) for x in range(SIZE // 2)]
        data.extend(b"".join(half[::-1] + half))
    return data


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="verify committed files without writing")
    args = parser.parse_args()
    if not args.check:
        DEST.mkdir(parents=True, exist_ok=True)
    for name, parameters in SHAPES.items():
        path = DEST / f"{name}.tga"
        image = render(*parameters)
        if args.check:
            if not path.is_file() or path.read_bytes() != image:
                raise SystemExit(f"Missing or stale crosshair {path}")
        else:
            path.write_bytes(image)
    print(f"{len(SHAPES)} crosshairs {'verified' if args.check else 'generated'}")
