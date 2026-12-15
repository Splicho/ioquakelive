#!/usr/bin/env python3
"""Make and convert 3D colour LUTs for the OpenQL film look (r_filmLut).

Needs only Python 3 and numpy.  PNG images (8 or 16 bit) are read and written
with a small built in codec; other image formats need Pillow.

  make_luts.py presets [--out DIR] [--size 33] [--only NAME ...]
      Write the shipped looks as .cube files (default: content/pak01/luts).

  make_luts.py hald identity.png [--level 8]
      Write a neutral HALD image.  Grade it in any photo editor exactly as you
      grade a screenshot, save it as PNG, and convert it back with hald2cube.

  make_luts.py hald2cube graded.png my_look.cube [--size 33] [--title NAME]
      Turn a graded HALD image into a .cube file.

  make_luts.py preview look.cube shot.png out.png [--strength 1]
      Apply a LUT (.cube or HALD .png) to an image, to check it without the game.

  make_luts.py list
      Show the presets and what they do.
"""

import argparse
import os
import struct
import sys
import zlib

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722])

# --------------------------------------------------------------------------
# Colour operations.  Every one takes and returns an array of RGB triples in
# 0..1, display referred (sRGB encoded), which is what the game hands the LUT.
# --------------------------------------------------------------------------


def luma(c):
    return c @ LUMA


def to_linear(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * c ** (1 / 2.4) - 0.055)


def contrast(c, amount, pivot=0.45):
    """Film like S curve: steeper mid tones, soft toe and shoulder, black and
    white stay put.  amount 1 is no change, 1.2 is a clear lift."""
    eps = 1e-6
    x = np.clip(c, eps, 1 - eps)
    logit = np.log(x / (1 - x))
    lp = np.log(pivot / (1 - pivot))
    y = 1 / (1 + np.exp(-(amount * (logit - lp) + lp)))
    # Pin the end points exactly.
    lo = 1 / (1 + np.exp(-(amount * (np.log(eps / (1 - eps)) - lp) + lp)))
    hi = 1 / (1 + np.exp(-(amount * (np.log((1 - eps) / eps) - lp) + lp)))
    return (y - lo) / (hi - lo)


def saturation(c, s):
    l = luma(c)[..., None]
    return l + (c - l) * s


def vibrance(c, v):
    """Saturates dull colours more than vivid ones, so it lifts drab
    browns and greys without blowing out reds and greens."""
    sat = (c.max(-1) - c.min(-1))[..., None]
    return saturation(c, 1 + v * (1 - sat) ** 2)


def white_balance(c, temp=0.0, tint=0.0):
    """temp > 0 warmer, < 0 cooler; tint > 0 magenta, < 0 green.  Done in
    linear light and normalised so brightness stays the same."""
    lin = to_linear(c)
    gain = np.array([1 + temp + tint * 0.3, 1 - tint, 1 - temp + tint * 0.3])
    gain /= gain @ LUMA
    return to_srgb(lin * gain)


def split_tone(c, shadows, highlights, amount=1.0):
    """Tints shadows and highlights separately.  The tints are made
    luminance neutral, so only the hue moves."""
    l = luma(c)[..., None]
    sh = np.array(shadows, float)
    hi = np.array(highlights, float)
    sh -= sh @ LUMA
    hi -= hi @ LUMA
    # Fade the tints out at pure black and white, so those stay neutral.
    ws = (1 - l) ** 2 * np.clip(l / 0.08, 0, 1)
    wh = l ** 2 * np.clip((1 - l) / 0.04, 0, 1)
    return c + (sh * ws + hi * wh) * amount


def lift_gamma_gain(c, lift=(0, 0, 0), gamma=(1, 1, 1), gain=(1, 1, 1)):
    lift = np.array(lift, float)
    gamma = np.array(gamma, float)
    gain = np.array(gain, float)
    x = np.clip(c * gain + lift * (1 - c), 0, 1)
    return x ** (1 / gamma)


def fade(c, black=0.03, white=1.0):
    """Matte look: raises black and lowers white, like a print."""
    return black + c * (white - black)


def levels(c, black=0.0, white=1.0):
    return np.clip((c - black) / (white - black), 0, 1)


def rgb_to_hsv(c):
    r, g, b = c[..., 0], c[..., 1], c[..., 2]
    mx = c.max(-1)
    mn = c.min(-1)
    d = mx - mn
    h = np.zeros_like(mx)
    nz = d > 1e-9
    rm = nz & (mx == r)
    gm = nz & (mx == g) & ~rm
    bm = nz & ~rm & ~gm
    h[rm] = ((g - b)[rm] / d[rm]) % 6
    h[gm] = (b - r)[gm] / d[gm] + 2
    h[bm] = (r - g)[bm] / d[bm] + 4
    h = h / 6.0
    s = np.where(mx > 1e-9, d / np.maximum(mx, 1e-9), 0)
    return np.stack([h, s, mx], -1)


def hsv_to_rgb(hsv):
    h, s, v = hsv[..., 0] % 1.0, hsv[..., 1], hsv[..., 2]
    i = np.floor(h * 6).astype(int) % 6
    f = h * 6 - np.floor(h * 6)
    p = v * (1 - s)
    q = v * (1 - s * f)
    t = v * (1 - s * (1 - f))
    choices = [
        np.stack([v, t, p], -1),
        np.stack([q, v, p], -1),
        np.stack([p, v, t], -1),
        np.stack([p, q, v], -1),
        np.stack([t, p, v], -1),
        np.stack([v, p, q], -1),
    ]
    out = np.zeros(hsv.shape)
    for k in range(6):
        out[i == k] = choices[k][i == k]
    return out


def hue_pull(c, target_deg, width_deg, amount, sat_gain=1.0):
    """Pulls hues near target towards it (amount 0..1) and scales their
    saturation; colours outside +-width are left alone.  Greys (no hue) are
    never touched."""
    hsv = rgb_to_hsv(c)
    h = hsv[..., 0] * 360
    d = (h - target_deg + 180) % 360 - 180
    w = np.exp(-0.5 * (d / width_deg) ** 2) * np.clip(hsv[..., 1] * 4, 0, 1)
    hsv[..., 0] = ((h - d * amount * w) / 360) % 1
    hsv[..., 1] = np.clip(hsv[..., 1] * (1 + (sat_gain - 1) * w), 0, 1)
    return hsv_to_rgb(hsv)


def complementary(c, warm_deg=30, cool_deg=195, amount=0.5):
    """Teal and orange: every hue drifts to the nearer of two opposite
    targets, so skin, fire and rust go orange and the rest goes teal."""
    hsv = rgb_to_hsv(c)
    h = hsv[..., 0] * 360
    dw = (h - warm_deg + 180) % 360 - 180
    dc = (h - cool_deg + 180) % 360 - 180
    d = np.where(np.abs(dw) < np.abs(dc), dw, dc)
    w = np.clip(hsv[..., 1] * 3, 0, 1)
    hsv[..., 0] = ((h - d * amount * w) / 360) % 1
    return hsv_to_rgb(hsv)


def bleach_bypass(c, amount=0.7):
    """Skipping the bleach leaves silver in the print: an overlay of the image
    with its own grey version, more contrast and much less colour."""
    l = luma(c)[..., None]
    mult = 2 * c * l
    screen = 1 - 2 * (1 - c) * (1 - l)
    k = np.clip(10 * (l - 0.45), 0, 1)
    blend = mult * (1 - k) + screen * k
    return c + (blend - c) * amount


def shoulder(c, start=0.8):
    """Rolls highlights off softly instead of clipping."""
    over = np.maximum(c - start, 0)
    room = 1 - start
    return np.where(c > start, start + room * (1 - np.exp(-over / room * 1.6)) / (1 - np.exp(-1.6)), c)


# --------------------------------------------------------------------------
# Presets.  Each takes the identity lattice and returns the graded one.
# --------------------------------------------------------------------------


def p_neutral(c):
    return c


def p_filmic(c):
    c = contrast(c, 1.18, 0.42)
    c = shoulder(c, 0.82)
    c = white_balance(c, temp=0.035)
    c = split_tone(c, (0.0, 0.03, 0.05), (0.05, 0.03, -0.02), 0.6)
    c = saturation(c, 1.04)
    return fade(c, 0.012, 0.995)


def p_teal_orange(c):
    c = complementary(c, 32, 195, 0.45)
    c = hue_pull(c, 32, 30, 0.0, sat_gain=1.25)
    c = hue_pull(c, 195, 35, 0.0, sat_gain=1.15)
    c = split_tone(c, (-0.04, 0.05, 0.10), (0.10, 0.04, -0.06), 0.9)
    c = contrast(c, 1.15, 0.43)
    return saturation(c, 1.05)


def p_steel(c):
    c = white_balance(c, temp=-0.15, tint=-0.01)
    c = saturation(c, 0.7)
    c = split_tone(c, (-0.04, 0.01, 0.10), (-0.02, 0.02, 0.05), 1.0)
    c = contrast(c, 1.22, 0.45)
    return levels(c, 0.01, 1.0)


def p_golden(c):
    c = white_balance(c, temp=0.10, tint=0.01)
    c = split_tone(c, (0.04, 0.015, -0.03), (0.08, 0.04, -0.08), 0.8)
    c = contrast(c, 1.08, 0.42)
    c = shoulder(c, 0.8)
    c = saturation(c, 1.08)
    return fade(c, 0.02, 0.99)


def p_bleach_bypass(c):
    c = bleach_bypass(c, 0.75)
    c = saturation(c, 0.6)
    c = split_tone(c, (0.0, 0.01, 0.02), (0.01, 0.01, 0.0), 1.0)
    return contrast(c, 1.05, 0.45)


def p_gritty(c):
    c = saturation(c, 0.5)
    c = contrast(c, 1.3, 0.40)
    c = split_tone(c, (-0.02, 0.03, 0.015), (0.03, 0.02, -0.04), 1.0)
    c = white_balance(c, temp=0.01, tint=-0.02)
    return fade(c, 0.035, 0.97)


def p_punchy(c):
    c = levels(c, 0.015, 0.99)
    c = contrast(c, 1.4, 0.45)
    c = vibrance(c, 0.3)
    return saturation(c, 1.06)


def p_quake(c):
    # Quake Live maps are mostly brown metal and rust over grey stone, lit
    # dim.  Separate the two (warm the browns, cool the greys), give the dull
    # browns colour without blowing out the saturated item and player
    # colours, and add contrast pivoted low so dark maps do not get darker.
    c = lift_gamma_gain(c, lift=(0.0, 0.0, 0.01), gamma=(1.06, 1.06, 1.06))
    c = hue_pull(c, 28, 22, 0.35, sat_gain=1.4)
    c = vibrance(c, 0.4)
    c = split_tone(c, (-0.02, 0.01, 0.05), (0.05, 0.025, -0.03), 0.8)
    c = contrast(c, 1.2, 0.36)
    c = shoulder(c, 0.85)
    return saturation(c, 1.03)


def p_natural(c):
    # Photographic grade: neutral white balance, a gentle filmic toe and
    # shoulder on brightness only, highlights that lose colour as they near
    # white (like ACES), and the most saturated colours (Quake Live's armour,
    # items, plasma, blood) eased a little.  Every step either scales a colour
    # or moves it towards its own grey, which keeps its hue exactly, so skin,
    # blood and the map's materials keep theirs.
    y = luma(c)[..., None]
    mx = c.max(-1, keepdims=True)
    mn = c.min(-1, keepdims=True)
    sat = np.where(mx > 1e-6, (mx - mn) / np.maximum(mx, 1e-6), 0)
    # tame only what is already very saturated: 1 - 0.12 s^2 (s = 1: -12%)
    c = y + (c - y) * (1 - 0.12 * sat ** 2)
    # highlight desaturation by brightness: from 60% luma up, at most 30%
    c = c + (y - c) * np.clip((y - 0.6) / 0.4, 0, 1) ** 2 * 0.3
    # filmic curve on the brightness, applied as a gain (keeps the hue)
    curve = shoulder(contrast(y, 1.08, 0.42), 0.86)
    c = np.where(y > 1e-6, c * curve / np.maximum(y, 1e-6), c)
    # anything pushed past white goes towards its grey instead of clipping
    # (clipping one channel would shift the hue)
    y = luma(c)
    mx = c.max(-1)
    t = np.where(mx > 1, np.clip((mx - 1) / np.maximum(mx - y, 1e-6), 0, 1), 0)
    return c + (y[..., None] - c) * t[..., None]


PRESETS = {
    "neutral": (p_neutral, "Identity: no change. A starting point and a test."),
    "filmic": (p_filmic, "Subtle film: gentle S curve, soft highlights, a little warmth."),
    "teal_orange": (p_teal_orange, "Blockbuster: warm skin, fire and rust, teal shadows and walls."),
    "steel": (p_steel, "Cold blue steel: cool, less colour, firm contrast."),
    "golden": (p_golden, "Warm golden hour: amber highlights, soft contrast."),
    "bleach_bypass": (p_bleach_bypass, "Bleach bypass: silvery, high contrast, little colour."),
    "gritty": (p_gritty, "Desaturated and gritty: half colour, hard mid tones, matte blacks."),
    "punchy": (p_punchy, "High contrast and punchy: deep blacks, vivid colour."),
    "quake": (p_quake, "Tuned for Quake Live maps: richer rust and brown, cooler stone, more depth."),
    "natural": (p_natural, "Photographic: neutral balance, gentle filmic curve, ACES-like highlight roll-off, tamed saturation, no hue shifts."),
}


def identity(size):
    """size^3 lattice, red fastest, then green, then blue (the .cube order)."""
    r = np.linspace(0, 1, size)
    b, g, rr = np.meshgrid(r, r, r, indexing="ij")
    return np.stack([rr, g, b], -1).reshape(-1, 3)


# --------------------------------------------------------------------------
# .cube files
# --------------------------------------------------------------------------


def write_cube(path, lattice, size, title):
    lattice = np.clip(lattice, 0, 1)
    with open(path, "w", newline="\n") as f:
        f.write(f'TITLE "{title}"\n')
        f.write("# Made by misc/luts/make_luts.py for the OpenQL film look\n")
        f.write(f"LUT_3D_SIZE {size}\n")
        f.write("DOMAIN_MIN 0.0 0.0 0.0\nDOMAIN_MAX 1.0 1.0 1.0\n")
        np.savetxt(f, lattice, fmt="%.5f")


def read_cube(path):
    size = None
    dmin = np.zeros(3)
    dmax = np.ones(3)
    rows = []
    one_d = False
    with open(path) as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            head = s.split()[0].upper()
            if head == "LUT_3D_SIZE":
                size = int(s.split()[1])
            elif head == "LUT_1D_SIZE":
                size = int(s.split()[1])
                one_d = True
            elif head == "DOMAIN_MIN":
                dmin = np.array([float(v) for v in s.split()[1:4]])
            elif head == "DOMAIN_MAX":
                dmax = np.array([float(v) for v in s.split()[1:4]])
            elif head[0].isdigit() or head[0] in "-+.":
                rows.append([float(v) for v in s.split()[:3]])
    data = np.array(rows)
    if one_d:
        n = 33
        ident = identity(n)
        x = (ident - dmin) / (dmax - dmin) * (size - 1)
        out = np.empty_like(ident)
        for k in range(3):
            out[:, k] = np.interp(x[:, k], np.arange(size), data[:, k])
        return out, n
    if size is None or len(data) != size ** 3:
        sys.exit(f"{path}: not a valid 3D .cube file")
    if np.any(dmin != 0) or np.any(dmax != 1):
        ident = identity(size)
        data = sample(data, size, (ident - dmin) / (dmax - dmin))
    return data, size


def sample(lattice, size, rgb):
    """Trilinear lookup of colours rgb (..., 3) in a lattice."""
    cube = lattice.reshape(size, size, size, 3)  # [b, g, r]
    p = np.clip(rgb, 0, 1) * (size - 1)
    i0 = np.minimum(np.floor(p).astype(int), size - 2)
    f = p - i0
    r0, g0, b0 = i0[..., 0], i0[..., 1], i0[..., 2]
    fr, fg, fb = f[..., 0:1], f[..., 1:2], f[..., 2:3]

    def at(dr, dg, db):
        return cube[b0 + db, g0 + dg, r0 + dr]

    c00 = at(0, 0, 0) * (1 - fr) + at(1, 0, 0) * fr
    c10 = at(0, 1, 0) * (1 - fr) + at(1, 1, 0) * fr
    c01 = at(0, 0, 1) * (1 - fr) + at(1, 0, 1) * fr
    c11 = at(0, 1, 1) * (1 - fr) + at(1, 1, 1) * fr
    return (c00 * (1 - fg) + c10 * fg) * (1 - fb) + (c01 * (1 - fg) + c11 * fg) * fb


# --------------------------------------------------------------------------
# Images: Pillow if it is there, else a small PNG codec of our own.
# --------------------------------------------------------------------------


def read_image(path):
    """Returns float RGB in 0..1, shape (h, w, 3).  PNG (8 or 16 bit) is read
    here; other formats need Pillow."""
    if path.lower().endswith(".png"):
        return read_png(path)
    try:
        from PIL import Image
    except ImportError:
        sys.exit(f"{path}: without Pillow only PNG images can be read")
    return np.array(Image.open(path).convert("RGB"), float) / 255.0


def read_png(path):
    with open(path, "rb") as f:
        data = f.read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        sys.exit(f"{path}: not a PNG file")
    pos = 8
    idat = b""
    palette = None
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos : pos + 8])
        body = data[pos + 8 : pos + 8 + length]
        pos += 12 + length
        if kind == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
        elif kind == b"PLTE":
            palette = np.frombuffer(body, np.uint8).reshape(-1, 3)
        elif kind == b"IDAT":
            idat += body
        elif kind == b"IEND":
            break
    if interlace:
        sys.exit(f"{path}: interlaced PNG; save it without interlacing")
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}[ctype]
    if depth not in (8, 16) or (ctype == 3 and depth != 8):
        sys.exit(f"{path}: {depth} bit PNG not supported")
    bpp = channels * depth // 8
    stride = w * bpp
    raw = zlib.decompress(idat)
    out = np.zeros((h, stride), np.uint8)
    prev = np.zeros(stride, np.int32)
    for y in range(h):
        ftype = raw[y * (stride + 1)]
        line = np.frombuffer(raw, np.uint8, stride, y * (stride + 1) + 1).astype(np.int32)
        if ftype == 0:
            cur = line
        elif ftype == 1:
            cur = np.cumsum(line.reshape(w, bpp), 0).reshape(-1) & 255
        elif ftype == 2:
            cur = (line + prev) & 255
        else:
            cur = line.copy()
            for x in range(stride):
                a = cur[x - bpp] if x >= bpp else 0
                b = prev[x]
                if ftype == 3:
                    cur[x] = (cur[x] + ((a + b) >> 1)) & 255
                else:
                    c = prev[x - bpp] if x >= bpp else 0
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    pred = a if pa <= pb and pa <= pc else (b if pb <= pc else c)
                    cur[x] = (cur[x] + pred) & 255
        out[y] = cur
        prev = cur
    if depth == 16:
        px = out.reshape(h, w, channels, 2).astype(np.uint32)
        px = (px[..., 0] << 8 | px[..., 1]) / 65535.0
    else:
        px = out.reshape(h, w, channels) / 255.0
    if ctype == 3:
        return palette[out.reshape(h, w)] / 255.0
    if channels <= 2:
        return np.repeat(px[..., :1], 3, -1)
    return px[..., :3]


def write_png(path, rgb, depth=8):
    rgb = np.clip(rgb, 0, 1)
    h, w, _ = rgb.shape
    if depth == 16:
        px = np.round(rgb * 65535).astype(">u2").tobytes()
        stride = w * 6
    else:
        px = np.round(rgb * 255).astype(np.uint8).tobytes()
        stride = w * 3
    raw = b"".join(b"\x00" + px[y * stride : (y + 1) * stride] for y in range(h))

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, depth, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


# --------------------------------------------------------------------------
# HALD images: level L is an L^3 x L^3 picture holding an L^2 point lattice,
# one pixel per point, red fastest.  Level 8 = 512 x 512 = 64 points per axis.
# --------------------------------------------------------------------------


def hald_level(img):
    h, w, _ = img.shape
    for level in range(2, 17):
        if w == h == level ** 3:
            return level
    sys.exit(f"{w}x{h} is not a HALD image (512x512 for level 8, 216x216 for level 6, ...)")


def load_lut(path):
    if path.lower().endswith(".cube"):
        return read_cube(path)
    img = read_image(path)
    level = hald_level(img)
    return img.reshape(-1, 3), level * level


def cmd_presets(args):
    os.makedirs(args.out, exist_ok=True)
    names = args.only or list(PRESETS)
    ident = identity(args.size)
    for name in names:
        if name not in PRESETS:
            sys.exit(f"unknown preset {name}; try: {', '.join(PRESETS)}")
        fn, desc = PRESETS[name]
        lattice = np.clip(fn(ident.copy()), 0, 1)
        path = os.path.join(args.out, name + ".cube")
        write_cube(path, lattice, args.size, f"OpenQL {name}")
        print(f"{path}: {desc}")


def cmd_hald(args):
    level = args.level
    size = level * level
    img = identity(size).reshape(level ** 3, level ** 3, 3)
    write_png(args.output, img, 16 if args.sixteen else 8)
    print(f"{args.output}: level {level} HALD, {img.shape[1]}x{img.shape[0]}, {size} points per axis")


def cmd_hald2cube(args):
    img = read_image(args.input)
    level = hald_level(img)
    size = level * level
    lattice = img.reshape(-1, 3)
    if args.size and args.size != size:
        lattice = sample(lattice, size, identity(args.size))
        size = args.size
    title = args.title or os.path.splitext(os.path.basename(args.output))[0]
    write_cube(args.output, lattice, size, title)
    print(f"{args.output}: {size} points per axis")


def cmd_preview(args):
    lattice, size = load_lut(args.lut)
    img = read_image(args.input)
    out = sample(lattice, size, img)
    out = img + (out - img) * args.strength
    write_png(args.output, out)
    print(f"{args.output}: {args.lut} at strength {args.strength}")


def cmd_list(args):
    for name, (_, desc) in PRESETS.items():
        print(f"{name:14s} {desc}")


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    default_out = os.path.normpath(os.path.join(here, "..", "..", "content", "pak01", "luts"))

    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("presets", help="write the preset looks as .cube files")
    p.add_argument("--out", default=default_out)
    p.add_argument("--size", type=int, default=33, help="points per axis (17, 33 or 65)")
    p.add_argument("--only", nargs="*", help="just these presets")
    p.set_defaults(fn=cmd_presets)

    p = sub.add_parser("hald", help="write a neutral HALD image to grade")
    p.add_argument("output")
    p.add_argument("--level", type=int, default=8, help="8 gives 512x512 and 64 points per axis")
    p.add_argument("--16", dest="sixteen", action="store_true", help="16 bit PNG")
    p.set_defaults(fn=cmd_hald)

    p = sub.add_parser("hald2cube", help="turn a graded HALD image into a .cube file")
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--size", type=int, default=33, help="points per axis of the .cube, 0 keeps the HALD's")
    p.add_argument("--title")
    p.set_defaults(fn=cmd_hald2cube)

    p = sub.add_parser("preview", help="apply a LUT to an image")
    p.add_argument("lut")
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--strength", type=float, default=1.0)
    p.set_defaults(fn=cmd_preview)

    p = sub.add_parser("list", help="describe the presets")
    p.set_defaults(fn=cmd_list)

    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
