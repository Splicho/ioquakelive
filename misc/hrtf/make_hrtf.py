import cmath, math, os, re, struct, sys

src, oldp, outp = sys.argv[1], sys.argv[2], sys.argv[3]
TAPS = int(sys.argv[4]) if len(sys.argv) > 4 else 32
RATE_IN, RATE = 44100, 22050
EL_MIN, EL_STEP, NUM_EL = -40, 10, 14
AZ_STEP, NUM_AZ = 5, 72
FRAC = 16
NFFT = 1024

def fft(a, inv=False):
    n = len(a)
    a = list(a)
    j = 0
    for i in range(1, n):
        bit = n >> 1
        while j & bit:
            j ^= bit
            bit >>= 1
        j |= bit
        if i < j:
            a[i], a[j] = a[j], a[i]
    size = 2
    sign = 1 if inv else -1
    while size <= n:
        w = cmath.exp(sign * 2j * math.pi / size)
        half = size // 2
        tw = [w ** k for k in range(half)]
        for s in range(0, n, size):
            for k in range(half):
                u = a[s + k]
                v = a[s + k + half] * tw[k]
                a[s + k] = u + v
                a[s + k + half] = u - v
        size <<= 1
    if inv:
        a = [x / n for x in a]
    return a

def read_wav(p):
    b = open(p, 'rb').read()
    n = struct.unpack_from('<i', b, 40)[0] // 4
    d = struct.unpack_from('<%dh' % (n * 2), b, 44)
    return [d[i * 2] / 32768.0 for i in range(n)], [d[i * 2 + 1] / 32768.0 for i in range(n)]

LP = []
M = 63
for k in range(-M, M + 1):
    x = 2 * 10900.0 / RATE_IN
    s = x if k == 0 else math.sin(math.pi * x * k) / (math.pi * k)
    w = 0.42 + 0.5 * math.cos(math.pi * k / (M + 1)) + 0.08 * math.cos(2 * math.pi * k / (M + 1))
    LP.append(s * w)
g = sum(LP)
LP = [v / g for v in LP]

def decimate(h):
    n = len(h)
    y = []
    for i in range(0, n + M, 2):
        acc = 0.0
        for k in range(-M, M + 1):
            j = i - k
            if 0 <= j < n:
                acc += LP[k + M] * h[j]
        y.append(acc)
    return y

def onset(h):
    pk = max(abs(v) for v in h)
    th = 0.15 * pk
    for i, v in enumerate(h):
        if abs(v) >= th:
            if i == 0:
                return 0.0
            a = abs(h[i - 1])
            return i - 1 + (th - a) / (abs(v) - a)
    return 0.0

def minphase(h):
    X = fft(h + [0.0] * (NFFT - len(h)))
    mags = [abs(x) for x in X]
    k400, k700 = int(400.0 * NFFT / RATE), int(700.0 * NFFT / RATE)
    ref = math.sqrt(sum(m * m for m in mags[k400:k700 + 1]) / (k700 - k400 + 1))
    for k in range(0, k400):
        mags[k] = ref
        if k: mags[NFFT - k] = ref
    floor = max(mags) * 1e-5
    logm = [math.log(max(m, floor)) for m in mags]
    c = [v.real for v in fft(logm, inv=True)]
    f = [0.0] * NFFT
    f[0] = c[0]
    for i in range(1, NFFT // 2):
        f[i] = 2 * c[i]
    f[NFFT // 2] = c[NFFT // 2]
    Y = fft(f)
    Y = [cmath.exp(v) for v in Y]
    y = [v.real for v in fft(Y, inv=True)]
    return y

def prep(h):
    hd = decimate(h)
    d = onset(h) / 2.0
    mp = minphase(hd)[:TAPS]
    fade = 6
    for i in range(fade):
        mp[TAPS - fade + i] *= 0.5 * (1 + math.cos(math.pi * (i + 1) / (fade + 1)))
    return mp, d

meas = {}
near_is_ch = None
for e in range(NUM_EL):
    el = EL_MIN + e * EL_STEP
    folder = os.path.join(src, 'elev%d' % el)
    rows = {}
    for fn in os.listdir(folder):
        m = re.match(r'H(-?\d+)e(\d+)a\.wav$', fn)
        if not m:
            continue
        az = int(m.group(2))
        L, R = read_wav(os.path.join(folder, fn))
        rows[az] = (L, R)
    if near_is_ch is None and 90 in rows:
        L, R = rows[90]
        el_ = sum(v * v for v in L)
        er_ = sum(v * v for v in R)
        near_is_ch = 1 if er_ > el_ else 0
        print('at az 90 the louder channel is', 'R' if near_is_ch else 'L', '(%.1f dB)' % (10 * math.log10(max(er_, el_) / min(er_, el_))))
    out = {}
    for az, (L, R) in rows.items():
        chans = (L, R) if near_is_ch == 1 else (R, L)
        p0 = prep(chans[0])
        p1 = prep(chans[1])
        out[az] = (p0, p1)
        if 0 < az < 180:
            out[360 - az] = (p1, p0)
    meas[e] = out
    print('elev %d: %d positions' % (el, len(out)))

cells = []
for e in range(NUM_EL):
    m = meas[e]
    azs = sorted(m)
    for a in range(NUM_AZ):
        az = a * AZ_STEP
        if len(azs) == 1:
            p = m[azs[0]]
            cells.append(p)
            continue
        if az in m:
            cells.append(m[az])
            continue
        lo = max([x for x in azs if x <= az], default=azs[-1] - 360)
        hi = min([x for x in azs if x > az], default=azs[0] + 360)
        t = (az - lo) / float(hi - lo)
        plo, phi = m[lo % 360], m[hi % 360]
        res = []
        for ear in (0, 1):
            c = [(1 - t) * x + t * y for x, y in zip(plo[ear][0], phi[ear][0])]
            d = (1 - t) * plo[ear][1] + t * phi[ear][1]
            res.append((c, d))
        cells.append(tuple(res))

ob = open(oldp, 'rb').read()
_, _, otaps, oel, oaz = struct.unpack_from('<5i', ob, 8)
oscale = struct.unpack_from('<f', ob, 44)[0]
ocells = oel * oaz * 2
oco = struct.unpack_from('<%dh' % (ocells * otaps), ob, 48 + ocells * 2)
old_e = sum((v * oscale) ** 2 for v in oco) / ocells
new_e = sum(sum(v * v for v in ear[0]) for c in cells for ear in c) / (len(cells) * 2)
gain = math.sqrt(old_e / new_e)
print('loudness match gain %.3f' % gain)

peak = max(abs(v) * gain for c in cells for ear in c for v in ear[0])
scale = peak / 32767.0
hdr = b'QZROHRTF' + struct.pack('<9if', 1, RATE, TAPS, NUM_EL, NUM_AZ, EL_MIN, EL_STEP, AZ_STEP, FRAC, scale)
delays, coefs = [], []
for c in cells:
    for ear in (0, 1):
        delays.append(max(0, min(32767, int(round(c[ear][1] * FRAC)))))
        coefs.extend(max(-32767, min(32767, int(round(v * gain / scale)))) for v in c[ear][0])
with open(outp, 'wb') as f:
    f.write(hdr)
    f.write(struct.pack('<%dh' % len(delays), *delays))
    f.write(struct.pack('<%dh' % len(coefs), *coefs))
print('wrote', outp, os.path.getsize(outp), 'bytes; max delay %.2f samples' % (max(delays) / FRAC))
