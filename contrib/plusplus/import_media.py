"""Build an optional local media pack from the user's PlusPlus checkout.

Python 3 and FFmpeg. No network. No changes to the source checkout.
Use --fonts DIR to include locally installed TTF files for personal use.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import io
from pathlib import Path
import re
import struct
import subprocess
import wave
import zipfile

def supported_font(data):
    """Match the renderer's TrueType outline and Unicode character map requirements."""
    if len(data) < 12 or data[:4] not in (b'\0\1\0\0', b'true'):
        return False
    count = struct.unpack_from('>H', data, 4)[0]
    if 12 + count * 16 > len(data):
        return False
    tables = {}
    for i in range(count):
        tag, _, pos, length = struct.unpack_from('>4sIII', data, 12 + i * 16)
        if pos + length > len(data):
            return False
        tables[tag] = (pos, length)
    if not {b'head', b'hhea', b'hmtx', b'loca', b'glyf', b'cmap'} <= tables.keys():
        return False
    pos, length = tables[b'cmap']
    if length < 4:
        return False
    count = struct.unpack_from('>H', data, pos + 2)[0]
    if 4 + 8 * count > length:
        return False
    for i in range(count):
        platform, encoding, offset = struct.unpack_from('>HHI', data, pos + 4 + 8 * i)
        if platform == 0 or (platform == 3 and encoding in (1, 10)):
            if offset + 2 <= length and struct.unpack_from('>H', data, pos + offset)[0] in (0, 4, 6, 12, 13):
                return True
    return False

def convert(pair):
    path, dest = pair
    if dest.endswith('.ttf'):
        data = path.read_bytes()
        return dest, data if supported_font(data) else None
    cmd = ['ffmpeg', '-nostdin', '-v', 'error', '-threads', '1', '-i', str(path),
           '-filter_threads', '1']
    if dest.endswith('.tga'):
        # Q3 reads bottom-up scanlines regardless of the TGA orientation bit.
        # FFmpeg encodes from the upper left, so flip first and mark the result.
        data = bytearray(subprocess.check_output(cmd + ['-frames:v', '1', '-vf', 'vflip',
            '-pix_fmt', 'bgra', '-c:v', 'targa', '-f', 'image2pipe', '-']))
        if len(data) < 18 or data[17] & 0x30 != 0x20:
            raise ValueError('Unexpected TGA orientation: ' + str(path))
        data[17] &= ~0x20
        return dest, data
    data = subprocess.check_output(cmd + ['-ar', '44100', '-ac', '1', '-f', 's16le', '-'])
    if not data:
        raise ValueError('empty sound: ' + str(path))
    # Trim quiet leading samples only. Retain a 1 ms attack margin.
    offset = 0
    for i in range(0, len(data), 2):
        if abs(int.from_bytes(data[i:i+2], 'little', signed=True)) > 96:
            offset = max(0, i - 88)
            break
    out = io.BytesIO()
    with wave.open(out, 'wb') as w:
        w.setparams((1, 2, 44100, 0, 'NONE', ''))
        w.writeframes(data[offset:])
    return dest, out.getvalue()

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('source', type=Path)
    p.add_argument('output', type=Path)
    p.add_argument('--fonts', type=Path, action='append', default=[])
    args = p.parse_args()
    root = args.source / 'bin'
    jobs = []
    used = set()
    for category, sources, pattern, ext in (
        ('sounds', [root/'sounds'], ('.ogg','.wav'), '.wav'),
        ('cross', [root/'crosshairs'], ('.png',), '.tga'),
        ('fonts', args.fonts, ('.ttf',), '.ttf')):
        paths = sorted((f for src in sources for f in src.rglob('*') if f.suffix.lower() in pattern),
                       key=lambda f: (f.name.casefold(), str(f)))
        if not paths and category == 'sounds':
            p.error('Expected unpacked PlusPlus source under ' + str(root))
        print(category, len(paths), flush=True)
        for path in paths:
            stem = re.sub('[^a-z0-9_-]+', '_', path.stem.lower()).strip('_')[:40] or 'custom'
            prefix = 'pp/' + category + '/' + stem
            dest = prefix + ext
            serial = 1
            while dest in used:
                serial += 1
                dest = prefix + '_' + str(serial) + ext
            used.add(dest)
            jobs.append((path, dest))
    tmp = args.output.with_suffix('.tmp')
    with ThreadPoolExecutor(3) as pool, zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as z:
        for dest, data in pool.map(convert, jobs):
            if data is None:
                print('Skipping unsupported HUD font', dest, flush=True)
                continue
            if not data: raise ValueError(dest)
            # Do not vary the package by wall clock or host OS. Operators
            # can compare identical builds made with the same input/toolchain.
            entry = zipfile.ZipInfo(dest, (1980, 1, 1, 0, 0, 0))
            entry.create_system = 3
            entry.external_attr = 0o100644 << 16
            z.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED)
    tmp.replace(args.output)
    digest = hashlib.sha256()
    with args.output.open("rb") as archive:
        for block in iter(lambda: archive.read(1 << 20), b""):
            digest.update(block)
    print("SHA-256", digest.hexdigest(), args.output)

if __name__ == '__main__':
    main()
