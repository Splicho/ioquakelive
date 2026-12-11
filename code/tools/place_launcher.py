import argparse
import hashlib
import os
import shutil
import sys
import tarfile
import time
import urllib.error
import urllib.request
import zipfile

FILES_ROOT = 'https://pub-ad23407a3c15497799842a38688c8ab4.r2.dev'

ASSETS = {
    'windows-x64':  'ioquakelive-setup-windows-x64.exe',
    'windows-arm64': 'ioquakelive-setup-windows-arm64.exe',
    'linux-x86_64': 'ioquakelive-setup-linux-x86_64.tar.gz',
    'linux-arm64':  'ioquakelive-setup-linux-arm64.tar.gz',
    'macos-arm64':  'ioquakelive-setup-macos.zip',
}

SIGNING_KEYS = (
    bytes.fromhex('9e9f178955e8b7ca27a0f1de141f9344128212838a58b6dc92d3d479b1d6050a'),
    bytes.fromhex('880b452fa542351a20cec55185ff2533a04cd9d91c36a1f46b8dac793cff7e32'),
)

ED_P = 2 ** 255 - 19
ED_L = 2 ** 252 + 27742317777372353535851937790883648493
ED_D = -121665 * pow(121666, ED_P - 2, ED_P) % ED_P
ED_I = pow(2, (ED_P - 1) // 4, ED_P)

LICENSE_NAME = 'ioquakelive-launcher-OFL.txt'
BACKGROUND = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'content', 'launcher', 'launcher.jpg')

ENGINES = {
    'windows-x64':  'engine-windows-x64',
    'windows-arm64': 'engine-windows-arm64',
    'linux-x86_64': 'engine-linux-x86_64',
    'linux-arm64':  'engine-linux-arm64',
    'macos-arm64':  'engine-macos-arm64',
}


def ed_add(a, b):
    x1, y1, z1, t1 = a
    x2, y2, z2, t2 = b
    p = (y1 - x1) * (y2 - x2) % ED_P
    q = (y1 + x1) * (y2 + x2) % ED_P
    r = 2 * t1 * t2 * ED_D % ED_P
    s = 2 * z1 * z2 % ED_P
    e, f, g, h = q - p, s - r, s + r, q + p
    return (e * f % ED_P, g * h % ED_P, f * g % ED_P, e * h % ED_P)


def ed_mul(n, a):
    out = (0, 1, 1, 0)
    while n > 0:
        if n & 1:
            out = ed_add(out, a)
        a = ed_add(a, a)
        n >>= 1
    return out


def ed_x(y, sign):
    if y >= ED_P:
        return None
    xx = (y * y - 1) * pow(ED_D * y * y + 1, ED_P - 2, ED_P) % ED_P
    if xx == 0:
        return None if sign else 0
    x = pow(xx, (ED_P + 3) // 8, ED_P)
    if (x * x - xx) % ED_P:
        x = x * ED_I % ED_P
    if (x * x - xx) % ED_P:
        return None
    if (x & 1) != sign:
        x = ED_P - x
    return x


def ed_point(raw):
    y = int.from_bytes(raw, 'little')
    sign = y >> 255
    y &= (1 << 255) - 1
    x = ed_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, x * y % ED_P)


ED_B = ed_point((4 * pow(5, ED_P - 2, ED_P) % ED_P).to_bytes(32, 'little'))


def ed25519_valid(key, message, signature):
    if len(key) != 32 or len(signature) != 64:
        return False
    a = ed_point(key)
    r = ed_point(signature[:32])
    s = int.from_bytes(signature[32:], 'little')
    if a is None or r is None or s >= ED_L:
        return False
    h = int.from_bytes(hashlib.sha512(signature[:32] + key + message).digest(), 'little') % ED_L
    left = ed_mul(s, ED_B)
    right = ed_add(r, ed_mul(h, a))
    return (left[0] * right[2] - right[0] * left[2]) % ED_P == 0 and (left[1] * right[2] - right[1] * left[2]) % ED_P == 0


def signed(version, text):
    try:
        signature = bytes.fromhex(get(f'{FILES_ROOT}/launcher/v{version}/files.txt.sig').decode('ascii').strip())
    except (urllib.error.HTTPError, UnicodeDecodeError, ValueError):
        return False
    message = f'ioquakezero launcher v{version}\n'.encode('utf-8') + text
    return any(ed25519_valid(key, message, signature) for key in SIGNING_KEYS)


def published(name):
    return name.replace('ioquakelive-setup', 'ioquakezero-setup')


def get(url):
    req = urllib.request.Request(f'{url}?t={int(time.time())}', headers={'User-Agent': 'ioquakelive-ci'})
    with urllib.request.urlopen(req, timeout=300) as r:
        return r.read()


def launcher_version(version, channel):
    try:
        get(f'{FILES_ROOT}/launcher/v{version}/files.txt')
        return version
    except urllib.error.HTTPError as e:
        if e.code not in (403, 404):
            raise
    try:
        return get(f'{FILES_ROOT}/launcher/{channel}.txt').decode('utf-8').strip()
    except urllib.error.HTTPError as e:
        raise SystemExit(f'no launcher for {version} and no {channel}.txt on R2 ({e.code})')


def fetch_assets(stage, version):
    root = f'{FILES_ROOT}/launcher/v{version}'
    listed = {}
    text = get(f'{root}/files.txt')
    if not signed(version, text):
        raise SystemExit(f'launcher {version} is not signed')
    for line in text.decode('utf-8').splitlines():
        parts = line.split()
        if len(parts) == 3:
            listed[parts[0]] = (int(parts[1]), parts[2])
    os.makedirs(stage, exist_ok=True)
    for name in list(ASSETS.values()) + [LICENSE_NAME]:
        if name not in listed:
            raise SystemExit(f'launcher {version} does not list {name}')
        data = get(f'{root}/{name}')
        size, digest = listed[name]
        if len(data) != size or hashlib.sha256(data).hexdigest() != digest:
            raise SystemExit(f'{name} from launcher {version} does not match its files.txt')
        with open(os.path.join(stage, name), 'wb') as f:
            f.write(data)
        print(f'  {name} from launcher {version}')
    return stage


def license_text(stage):
    with open(os.path.join(stage, LICENSE_NAME), 'rb') as f:
        return f.read()


def place(stage, engines, text):
    for key, name in ASSETS.items():
        dest = os.path.join(engines, ENGINES[key])
        if not os.path.isdir(dest):
            print(f'  no {ENGINES[key]}, skipping')
            continue
        src = os.path.join(stage, name)
        if key.startswith('windows'):
            shutil.copyfile(src, os.path.join(dest, 'ioquakelive-launcher.exe'))
            with open(os.path.join(dest, LICENSE_NAME), 'wb') as f:
                f.write(text)
        elif key.startswith('linux'):
            with tarfile.open(src) as t:
                t.extractall(dest, filter='data')
            os.chmod(os.path.join(dest, 'ioquakelive-launcher'), 0o755)
        else:
            root = os.path.realpath(dest)
            with zipfile.ZipFile(src) as zf:
                for zi in zf.infolist():
                    parts = zi.filename.split('/')
                    path = os.path.realpath(os.path.join(dest, *parts))
                    if zi.filename.startswith('/') or '..' in parts or '\\' in zi.filename or not path.startswith(root + os.sep):
                        raise SystemExit(f'{name} has an unsafe path: {zi.filename}')
                    if zi.is_dir():
                        os.makedirs(path, exist_ok=True)
                        continue
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    with open(path, 'wb') as f:
                        f.write(zf.read(zi))
                    mode = (zi.external_attr >> 16) & 0o777
                    if mode:
                        os.chmod(path, mode)
            with open(os.path.join(dest, LICENSE_NAME), 'wb') as f:
                f.write(text)
        os.makedirs(os.path.join(dest, 'baseq3'), exist_ok=True)
        shutil.copyfile(BACKGROUND, os.path.join(dest, 'baseq3', 'launcher.jpg'))
        print(f'  {name} -> {ENGINES[key]}')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--engines', required=True)
    ap.add_argument('--output', required=True)
    ap.add_argument('--version', required=True)
    ap.add_argument('--channel', choices=['latest', 'preview'], required=True)
    args = ap.parse_args()

    os.makedirs(args.output, exist_ok=True)
    stage = os.path.join(args.output, '.launcher')
    if os.path.isdir(stage):
        shutil.rmtree(stage)
    fetch_assets(stage, launcher_version(args.version, args.channel))
    place(stage, args.engines, license_text(stage))
    for name in ASSETS.values():
        out = os.path.join(args.output, published(name))
        shutil.move(os.path.join(stage, name), out)
        print(f'  {published(name)} ({os.path.getsize(out)} bytes)')
    shutil.rmtree(stage)


if __name__ == '__main__':
    sys.exit(main())
