#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate the three procedural alpha masks used by the native ++ shaders."""

from pathlib import Path
from struct import pack


def write_mask(name, width, height, alpha):
    target = Path(__file__).resolve().parents[2] / "content/pak01/gfx/plusplus"
    target.mkdir(parents=True, exist_ok=True)
    # Bottom-up, uncompressed BGRA with eight alpha bits.
    data = bytearray(pack("<BBB9xHHBB", 0, 0, 2, width, height, 32, 8))
    for y in reversed(range(height)):
        for x in range(width):
            sample = alpha((x + 0.5) / width, (y + 0.5) / height)
            data.extend((255, 255, 255, round(255 * min(1, max(0, sample)))))
    (target / f"{name}.tga").write_bytes(data)


if __name__ == "__main__":
    write_mask("shade", 16, 64, lambda x, y: 1 - (1 - y) ** 3 + 0.12 * (x - 0.5))
    write_mask("tone", 16, 64, lambda x, y: float(y + 0.12 * (x - 0.5) > 0.52))
    write_mask("glow", 4, 32, lambda x, y: (1 - abs(y * 2 - 1)) ** 2)
