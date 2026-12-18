// Copyright (c) 2026 jcStani. MIT, see COPYING.plusplus.txt.
#ifndef QLFIX_HITCORE_H
#define QLFIX_HITCORE_H


#define HC_PL        64
#define HC_SNAPS     64
#define HC_SHOTS     64
#define HC_WINS      16
#define HC_FINAL     4
#define HC_NW        41
#define HC_WSTEP     25
#define HC_WFULL     (HC_NW - 1)
#define HC_CHECK     200
#define HC_CHECKMIN  40
#define HC_OPEN_PM   980
#define HC_CLOSE_PM  975
#define HC_BETTER_OPEN 2
#define HC_BETTER_KEEP 1
#define HC_NEEDS     16
#define HC_EVS       64
#define HC_DSTS      32
#define HC_FIND_OK   10

#define HC_CYL_R     16.5
#define HC_HEAD_R    10.5
#define HC_BOTTOM    (-24.0)
#define HC_CROUCH_TOP 16.0
#define HC_CROUCH_CUT 5.2
#define HC_BODIES    8
#define HC_BODY_TOP  (-8.0)
#define HC_MUZZLE    5.0
#define HC_LG_RANGE  768.0
#define HC_RG_RANGE  8192.0

enum { HC_OK = 0, HC_NOTYET = 1, HC_NEVER = 2, HC_ABSENT = 3 };
enum { HC_FIND_NONE = 0, HC_FIND_COVERED = 1, HC_FIND_CANDIDATE = 2, HC_FIND_FOUND = 3 };

typedef struct {
    int t, ct, dst;
    unsigned long long have, dead, tele;
    unsigned long long unk;
    int nbody; float body[HC_BODIES][3];
    float pos[HC_PL][3];
    signed char top[HC_PL];
} hcSnap;

typedef struct {
    int used, id, S, weapon, self, now;
    double o[3], u[3], range;
    unsigned long long skip;
    char st;
    signed char pred, conf, beep;
    signed char owned;
    signed char wall, wallAny;
    signed char old;
    float margin;
    int target;
    int nt, t[3];
    int win;
    int wUsed;
} hcShot;

typedef struct {
    int idx, lo, hi, t, dst, gap;
    int rise, k, matched, srvHeard, done;
} hcWin;

typedef struct { int id, S, weapon, pred, target, wall, wUsed, waitMs; char st; float margin; } hcEvent;

typedef struct {
    int shots, inst, late, srv, hits;
    int beeps, falseBeeps, missed, srvHeard, risesLost, undecided, checked, agree;
    int whyPair, whyPlayer, whyFrame;
    long long waitMs; int waitN;
} hcStats;

typedef int (*hcWallFn)(void *ctx, const double from[3], const double to[3], int self);

typedef struct {
    hcWallFn wall; void *wallCtx;
    hcSnap snap[HC_SNAPS];
    int nsnap, newest;
    int dsts[HC_DSTS], ndst, frame;
    hcShot shot[HC_SHOTS];
    int nextId, pending;
    int why;
    hcWin win[HC_WINS];
    int nwin, finalNext, lastCt, haveCt;
    unsigned char chk[HC_CHECK];
    int chkN, chkAt, chkAgree, gate;
    int chkOldN, chkOldAgree, chkOldExact;
    int gateWhy;
    int fMis[HC_NW], fN[HC_NW], fDec[HC_NW], fDecOk[HC_NW], fSamples, fState, fW, fFound, fFoundAt;
    int needV[HC_NEEDS], needN, needAt, needLast;
    hcEvent ev[HC_EVS];
    int evHead, evN;
    hcStats tot, win10;
} hcCore;

static ID_INLINE void hc_muzzle(const double org[3], double viewheight, double cp, double sp, double cy, double sy, double o[3], double u[3])
{
    u[0] = cp * cy; u[1] = cp * sy; u[2] = -sp;
    for (int k = 0; k < 3; k++) o[k] = (double)(long long)org[k] + (k == 2 ? viewheight : 0.0) + HC_MUZZLE * u[k];
}

static ID_INLINE double hc_clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static ID_INLINE double hc_margin(const double o[3], const double u[3], double L, const double c[3], double top, double *entry)
{
    double z0 = c[2] + HC_BOTTOM, z1 = c[2] + top, s0, s1, m = 1e9, en = -1.0;
    int band = 1;
    if (u[2] < 1e-9 && u[2] > -1e-9) {
        if (!(z0 <= o[2] && o[2] <= z1)) band = 0;
        s0 = 0.0; s1 = L;
    } else {
        double a = (z0 - o[2]) / u[2], b = (z1 - o[2]) / u[2];
        s0 = a < b ? a : b; s1 = a < b ? b : a;
        if (s0 < 0.0) s0 = 0.0;
        if (s1 > L) s1 = L;
        if (s0 > s1) band = 0;
    }
    double dx = o[0] - c[0], dy = o[1] - c[1], uu = u[0] * u[0] + u[1] * u[1];
    if (band) {
        double s = uu < 1e-12 ? s0 : hc_clamp(-(dx * u[0] + dy * u[1]) / uu, s0, s1);
        double ex = dx + s * u[0], ey = dy + s * u[1];
        m = sqrt(ex * ex + ey * ey) - HC_CYL_R;
        if (entry && m <= 0.0) {
            double e = s0;
            if (uu >= 1e-12) {
                double b = dx * u[0] + dy * u[1], cc = dx * dx + dy * dy - HC_CYL_R * HC_CYL_R, disc = b * b - uu * cc;
                if (disc >= 0.0) { double r = (-b - sqrt(disc)) / uu; if (r > e) e = r; }
            }
            en = e;
        }
    }
    {
        double hx = c[0] - o[0], hy = c[1] - o[1], hz = c[2] + top - o[2], w = hx * u[0] + hy * u[1] + hz * u[2];
        double s = hc_clamp(w, 0.0, L), qx = s * u[0] - hx, qy = s * u[1] - hy, qz = s * u[2] - hz;
        double mh = sqrt(qx * qx + qy * qy + qz * qz) - HC_HEAD_R, e = -1.0;
        double cut = top <= HC_CROUCH_TOP ? c[2] + top + HC_CROUCH_CUT : 1e30;
        if (mh <= 0.0) {
            double disc = w * w - (hx * hx + hy * hy + hz * hz - HC_HEAD_R * HC_HEAD_R), r = disc > 0.0 ? sqrt(disc) : 0.0;
            double sa = w - r < 0.0 ? 0.0 : w - r, sb = w + r > L ? L : w + r;
            double za = o[2] + sa * u[2], zb = o[2] + sb * u[2], zl = za < zb ? za : zb;
            if (zl > cut) mh = zl - cut;
            else {
                if (cut - zl < -mh) mh = -(cut - zl);
                e = za <= cut ? sa : (u[2] < 0.0 ? (cut - o[2]) / u[2] : sa);
            }
        }
        if (mh < m) m = mh;
        if (entry && mh <= 0.0 && e >= 0.0 && (en < 0.0 || e < en)) en = e;
    }
    if (entry) *entry = en;
    return m;
}

static void hc_reset(hcCore *h)
{
    hcWallFn w = h->wall; void *ctx = h->wallCtx;
    unsigned char *p = (unsigned char *)h;
    for (unsigned long i = 0; i < (unsigned long)sizeof *h; i++) p[i] = 0;
    h->wall = w; h->wallCtx = ctx;
    h->newest = -1; h->fW = -1; h->needLast = -1;
}

static void hc_init(hcCore *h, hcWallFn wall, void *ctx)
{
    h->wall = wall; h->wallCtx = ctx;
    hc_reset(h);
}

static ID_INLINE void hc_stats_clear(hcStats *s) { hcStats z = { 0 }; *s = z; }

static ID_INLINE const hcSnap *hc_newest(const hcCore *h) { return h->nsnap ? &h->snap[h->newest] : 0; }
static ID_INLINE int hc_frame(const hcCore *h) { return h->frame > 0 ? h->frame : 25; }

static hcSnap *hc_snap_begin(hcCore *h, int t, int ct)
{
    const hcSnap *nw = hc_newest(h);
    if (nw && t <= nw->t) return 0;
    int i = h->nsnap ? (h->newest + 1) % HC_SNAPS : 0;
    hcSnap *s = &h->snap[i];
    s->dst = nw ? t - nw->t : -1;
    s->t = t; s->ct = ct; s->have = s->dead = s->tele = s->unk = 0; s->nbody = 0;
    if (h->nsnap < HC_SNAPS) h->nsnap++;
    h->newest = i;

    if (s->dst > 0 && (!h->frame || s->dst < h->frame)) h->frame = s->dst;
    return s;
}

static ID_INLINE void hc_snap_player(hcSnap *s, int n, const float pos[3], int top, int dead, int tele)
{
    if (n < 0 || n >= HC_PL) return;
    unsigned long long b = 1ULL << n;
    s->have |= b;
    if (dead) s->dead |= b;
    if (tele) s->tele |= b;
    s->pos[n][0] = pos[0]; s->pos[n][1] = pos[1]; s->pos[n][2] = pos[2];
    s->top[n] = (signed char)(top < -127 ? -127 : top > 127 ? 127 : top);
}

static ID_INLINE void hc_snap_body(hcSnap *s, const float pos[3])
{
    if (s->nbody >= HC_BODIES) return;
    for (int k = 0; k < 3; k++) s->body[s->nbody][k] = pos[k];
    s->nbody++;
}

static ID_INLINE void hc_snap_unknown(hcSnap *s, int n)
{
    if (n < 0 || n >= HC_PL) return;
    s->have |= 1ULL << n; s->unk |= 1ULL << n;
}

#define HC_WIDE     8.0
#define HC_WIDE_MAX 4
static int hc_bracket(const hcCore *h, int t, const hcSnap **sa, const hcSnap **sb, int *gaps)
{
    *gaps = 0;
    if (!h->nsnap) return HC_NEVER;
    int i = h->newest;
    const hcSnap *a = &h->snap[i];
    if (t > a->t) return HC_NOTYET;
    for (int k = 0; k < h->nsnap; k++, i = (i + HC_SNAPS - 1) % HC_SNAPS) {
        const hcSnap *s = &h->snap[i];
        if (s->t == t) { *sa = *sb = s; return HC_OK; }
        if (s->t < t) {
            int f = h->frame;
            if (f <= 0 || f > 25 || a->t - s->t < f || (a->t - s->t) % f || a->t - s->t > HC_WIDE_MAX * f) return HC_NEVER;
            *sa = s; *sb = a; *gaps = (a->t - s->t) / f - 1;
            return HC_OK;
        }
        a = s;
    }
    return HC_NEVER;
}

static ID_INLINE int hc_pos2(const hcSnap *sa, const hcSnap *sb, int n, int t, double out[3], int *top, int *dead)
{
    unsigned long long b = 1ULL << n;
    int ha = (sa->have & b) != 0, hb = (sb->have & b) != 0;
    if (!ha && !hb) return HC_ABSENT;
    if (!ha || !hb || ((sa->tele ^ sb->tele) & b) || ((sa->unk | sb->unk) & b)) return HC_NEVER;
    double fr = sa == sb ? 0.0 : (double)(t - sa->t) / (double)(sb->t - sa->t);
    for (int j = 0; j < 3; j++) out[j] = sa->pos[n][j] + fr * ((double)sb->pos[n][j] - (double)sa->pos[n][j]);
    *top = sb->top[n];
    *dead = ((sa->dead | sb->dead) & b) != 0;
    return HC_OK;
}

static ID_INLINE int hc_pos(const hcCore *h, int n, int t, double out[3], int *top, int *dead)
{
    const hcSnap *sa, *sb;
    int gaps;
    if (n < 0 || n >= HC_PL) return HC_NEVER;
    int r = hc_bracket(h, t, &sa, &sb, &gaps);
    return r != HC_OK ? r : gaps ? HC_NEVER : hc_pos2(sa, sb, n, t, out, top, dead);
}

#define HC_FAR 64.0
static int hc_far(const hcShot *s, const hcSnap *sa, const hcSnap *sb, int n)
{
    unsigned long long b = 1ULL << n;
    int seen = 0;
    const hcSnap *two[2] = { sa, sb };
    for (int i = 0; i < 2; i++) {
        const hcSnap *x = two[i];
        if (i == 1 && sb == sa) break;
        if (!(x->have & b)) continue;
        if (x->unk & b) return 0;
        double c[3] = { x->pos[n][0], x->pos[n][1], x->pos[n][2] };
        if (hc_margin(s->o, s->u, s->range, c, (double)x->top[n], 0) < HC_FAR) return 0;
        seen = 1;
    }
    return seen;
}

static int hc_verdict_at(hcCore *h, const hcShot *s, int t, int wallTest, int *hit, float *margin, int *target, int *wall)
{
    double best = 1e9, firstEntry = 1e18;
    int bestN = -1, firstN = -1;
    const hcSnap *sa, *sb;
    *wall = 0;
    int gaps;
    int r0 = hc_bracket(h, t, &sa, &sb, &gaps);
    if (r0 != HC_OK || (gaps && !wallTest)) { h->why = 1; return r0 != HC_OK ? r0 : HC_NEVER; }
    unsigned long long cand = (sa->have | sb->have) & ~s->skip;
    for (int n = 0; n < HC_PL; n++) {
        if (!((cand >> n) & 1) || n == s->self) continue;
        double c[3]; int top = 32, dead = 0;
        int r = hc_pos2(sa, sb, n, t, c, &top, &dead);
        if (r == HC_ABSENT) continue;
        if (r != HC_OK) {
            if (hc_far(s, sa, sb, n)) continue;
            h->why = 2;
            return r;
        }
        if (dead) continue;
        double en = -1.0, m = hc_margin(s->o, s->u, s->range, c, (double)top, &en);
        if (m < best) { best = m; bestN = n; }
        if (m <= 0.0 && en >= 0.0 && en < firstEntry) { firstEntry = en; firstN = n; }
    }
    *margin = (float)best; *hit = 0; *target = bestN;
    if (gaps && best > -HC_WIDE * gaps && best < HC_WIDE * gaps) { h->why = 1; return HC_NEVER; }
    if (best > 0.0) return HC_OK;
    *hit = 1;
    if (firstN >= 0) *target = firstN;
    if (wallTest && firstN >= 0) {
        const hcSnap *two[2] = { sa, sb };
        for (int i = 0; i < 2; i++)
            for (int k = 0; k < two[i]->nbody; k++) {
                double c[3] = { two[i]->body[k][0], two[i]->body[k][1], two[i]->body[k][2] };
                double along = (c[0] - s->o[0]) * s->u[0] + (c[1] - s->o[1]) * s->u[1] + (c[2] - s->o[2]) * s->u[2];
                if (along < firstEntry + HC_FAR && hc_margin(s->o, s->u, s->range, c, HC_BODY_TOP, 0) < HC_WIDE) { h->why = 2; return HC_NEVER; }
            }
    }
    if (wallTest && h->wall && firstN >= 0) {
        double e = firstEntry - 1.0, to[3];
        for (int j = 0; j < 3; j++) to[j] = s->o[j] + s->u[j] * e;
        if (e > 0.0 && h->wall(h->wallCtx, s->o, to, s->self)) { *hit = 0; *wall = 1; }
    }
    return HC_OK;
}

static ID_INLINE int hc_wms(int w) { return w * HC_WSTEP; }

static int hc_times(const hcCore *h, int S, int t[3], int *wUsed)
{
    *wUsed = -1;
    t[0] = S;
    if (h->fState != HC_FIND_FOUND || h->fW < 0 || h->fW >= HC_WFULL || h->needN <= 0) return 1;
    int W = hc_wms(h->fW), f = hc_frame(h), n = h->needN;
    int lo = -1000000, hi = 1000000, mn = 1000000, mx = -1000000;
    for (int k = 0; k < n; k++) {
        int w = h->needV[k];
        if (w > lo) lo = w;
        if (w + f < hi) hi = w + f;
        if (w < mn) mn = w;
        if (w > mx) mx = w;
    }
    if (lo >= hi) { lo = mn; hi = mx + f; }
    int ph = ((h->snap[h->newest].t % f) + f) % f;
    int x0 = S + lo, x1 = S + hi - 1;
    int L0 = x0 - (((x0 - ph) % f) + f) % f, L1 = x1 - (((x1 - ph) % f) + f) % f;
    if ((L1 - L0) / f + 1 > 3) return 0;
    int nt = 0;
    for (int L = L0; L <= L1; L += f) {
        int tt = L - W < S ? S : L - W, dup = 0;
        for (int k = 0; k < nt; k++) dup |= t[k] == tt;
        if (!dup) t[nt++] = tt;
    }
    *wUsed = W;
    return nt;
}

static void hc_check_reset(hcCore *h) { h->chkN = h->chkAt = h->chkAgree = 0; h->gate = 0; h->chkOldN = h->chkOldAgree = h->chkOldExact = 0; h->gateWhy = 0; }

static void hc_find_update(hcCore *h)
{
    int bestW = -1;
    long long bm = 0, bn = 1;
    for (int w = 0; w < HC_NW; w++) {
        if (!h->fN[w]) continue;
        long long m = h->fMis[w], n = h->fN[w];
        if (bestW < 0 || m * bn < bm * n) { bestW = w; bm = m; bn = n; }
    }
    int old = h->fState, oldW = h->fW;
    if (bestW < 0) { h->fState = HC_FIND_NONE; h->fW = -1; return; }
    if (h->fN[HC_WFULL] && (long long)h->fMis[HC_WFULL] * bn == bm * h->fN[HC_WFULL]) { h->fState = HC_FIND_COVERED; h->fW = -1; }
    else {
        int ok = h->fDecOk[bestW], dec = h->fDec[bestW];
        h->fW = bestW;
        h->fState = ok >= HC_FIND_OK && (dec - ok) * 10 <= dec ? HC_FIND_FOUND : HC_FIND_CANDIDATE;
    }
    if ((h->fState == HC_FIND_FOUND) != (old == HC_FIND_FOUND) || (h->fState == HC_FIND_FOUND && oldW != h->fW)) {
        if (h->fState == HC_FIND_FOUND) { h->fFound++; h->fFoundAt = h->fSamples; }
        hc_check_reset(h);
    }
}

static void hc_find_sample(hcCore *h, const hcShot *s, int need)
{
    signed char v[HC_NW];
    int lastT = -2147483647, lastV = -1;
    for (int w = HC_NW - 1; w >= 0; w--) {
        int W = hc_wms(w), t = w == HC_WFULL || need <= W ? s->S : s->S + need - W;
        if (t != lastT) {
            int hit = 0, tg, wl; float m;
            lastV = hc_verdict_at(h, s, t, 0, &hit, &m, &tg, &wl) == HC_OK ? hit : -1;
            lastT = t;
        }
        v[w] = (signed char)lastV;
    }
    if (v[HC_WFULL] < 0) return;
    h->fSamples++;
    for (int w = 0; w < HC_NW; w++) {
        if (v[w] < 0) continue;
        h->fN[w]++;
        if (v[w] != s->conf) h->fMis[w]++;
        if (v[w] != v[HC_WFULL]) { h->fDec[w]++; if (v[w] == s->conf) h->fDecOk[w]++; }
    }
    hc_find_update(h);
}

static ID_INLINE hcShot *hc_find(hcCore *h, int id)
{
    hcShot *s = &h->shot[id % HC_SHOTS];
    return id >= 0 && s->used && s->id == id ? s : 0;
}

static void hc_push_ev(hcCore *h, const hcShot *s, int now)
{
    hcEvent *e;
    if (h->evN == HC_EVS) { h->evHead = (h->evHead + 1) % HC_EVS; h->evN--; }
    e = &h->ev[(h->evHead + h->evN++) % HC_EVS];
    e->id = s->id; e->S = s->S; e->weapon = s->weapon; e->pred = s->pred; e->target = s->target; e->wall = s->wall;
    e->wUsed = s->wUsed; e->st = s->st; e->margin = s->margin; e->waitMs = now - s->now;
}

static ID_INLINE int hc_event(hcCore *h, hcEvent *out)
{
    if (!h->evN) return 0;
    *out = h->ev[h->evHead];
    h->evHead = (h->evHead + 1) % HC_EVS; h->evN--;
    return 1;
}

static int hc_try(hcCore *h, hcShot *s)
{
    int hits[3] = {0}, tg[3] = {0}, wl[3] = {0}, i, k = 0;
    float m[3] = {0};
    h->why = 0;
    if (s->nt < 1 || s->nt > 3) return -1;
    for (i = 0; i < s->nt; i++) {
        int r = hc_verdict_at(h, s, s->t[i], 1, &hits[i], &m[i], &tg[i], &wl[i]);
        if (r == HC_NEVER) return -1;
        if (r == HC_NOTYET) return 0;
    }
    for (i = 1; i < s->nt; i++) if (hits[i] != hits[0]) { h->why = 3; return -1; }
    for (i = 1; i < s->nt; i++) if (m[i] < m[k]) k = i;
    s->pred = (signed char)hits[0]; s->margin = m[k]; s->target = tg[k]; s->wall = (signed char)wl[k];
    for (i = 0; i < s->nt; i++) if (wl[i]) s->wallAny = 1;
    return 1;
}

static void hc_settle(hcCore *h, hcShot *s, int r, int now, int held)
{
    char was = s->st;
    hcStats *a[2] = { &h->tot, &h->win10 };
    if (r > 0) s->st = held ? 'd' : 'i';
    else {
        s->st = 's'; s->pred = -1;
        for (int i = 0; i < 2; i++) { if (h->why == 1) a[i]->whyPair++; else if (h->why == 2) a[i]->whyPlayer++; else if (h->why == 3) a[i]->whyFrame++; }
    }
    h->why = 0;
    if (was == 'p') h->pending--;
    for (int i = 0; i < 2; i++) {
        if (s->st == 'i') a[i]->inst++;
        else if (s->st == 'd') { a[i]->late++; a[i]->waitMs += now - s->now; a[i]->waitN++; }
        else a[i]->srv++;
        if (s->pred == 1) a[i]->hits++;
    }
    if (held) hc_push_ev(h, s, now);
}

static char hc_shot(hcCore *h, int S, int weapon, const double o[3], const double u[3], double range, int self, unsigned long long skip, int now, int *id)
{
    int i = h->nextId++;
    hcShot *s = &h->shot[i % HC_SHOTS];
    if (s->used && s->st == 'p') h->pending--;
    hcShot z = { 0 };
    *s = z;
    s->used = 1; s->id = i; s->S = S; s->weapon = weapon; s->self = self; s->skip = skip; s->range = range; s->now = now;
    for (int k = 0; k < 3; k++) { s->o[k] = o[k]; s->u[k] = u[k]; }
    s->pred = s->conf = -1; s->target = -1; s->win = -1; s->margin = 1e9f; s->old = -1;
    h->tot.shots++; h->win10.shots++;
    if (h->nextId >= 1000000000) h->nextId = HC_SHOTS;
    *id = i;
    s->st = 'p';
    h->pending++;
    s->nt = hc_times(h, S, s->t, &s->wUsed);
    int r = s->nt > 0 ? hc_try(h, s) : -1;
    if (r == 0) return 'p';
    hc_settle(h, s, r, now, 0);
    return s->st;
}

static ID_INLINE void hc_beeped(hcCore *h, int id, int beeped)
{
    hcShot *s = hc_find(h, id);
    if (!s) return;
    if (beeped && !s->beep) { h->tot.beeps++; h->win10.beeps++; }
    s->beep = (signed char)(beeped != 0);
    s->owned = 1;
}

static hcWin *hc_win(hcCore *h, int idx) { return idx >= 0 && idx < h->nwin && idx >= h->nwin - HC_WINS ? &h->win[idx % HC_WINS] : 0; }

static ID_INLINE void hc_old(hcCore *h, int id, int verdict)
{
    hcShot *s = hc_find(h, id);
    if (s) s->old = (signed char)(verdict != 0);
}

static void hc_check_push2(hcCore *h, int agree, int old)
{
    unsigned char b = (unsigned char)((agree != 0) | (old > 0 ? 2 : 0) | (old >= 0 ? 4 : 0));
    if (h->chkN == HC_CHECK) {
        unsigned char x = h->chk[h->chkAt];
        h->chkAgree -= x & 1;
        if (x & 4) { h->chkOldN--; h->chkOldAgree -= (x >> 1) & 1; h->chkOldExact -= x & 1; }
    } else h->chkN++;
    h->chk[h->chkAt] = b;
    h->chkAgree += b & 1;
    if (b & 4) { h->chkOldN++; h->chkOldAgree += (b >> 1) & 1; h->chkOldExact += b & 1; }
    h->chkAt = (h->chkAt + 1) % HC_CHECK;
    int better = h->chkOldN >= HC_CHECKMIN ? h->chkOldExact - h->chkOldAgree : -HC_CHECK;
    if (h->chkN < HC_CHECKMIN) { h->gate = 0; h->gateWhy = 0; return; }
    int hi = h->chkAgree * 1000 >= (h->gate ? HC_CLOSE_PM : HC_OPEN_PM) * h->chkN;
    int bt = better >= (h->gate ? HC_BETTER_KEEP : HC_BETTER_OPEN);
    h->gate = hi || bt;
    h->gateWhy = !h->gate ? 3 : h->chkAgree * 1000 >= HC_OPEN_PM * h->chkN || (hi && !bt) ? 1 : 2;
}

static void hc_win_final(hcCore *h, hcWin *w, int now)
{
    int conf = w->rise == 0 ? 0 : w->rise == w->k ? 1 : -1, beeps = 0, f = hc_frame(h);
    w->done = 1;
    for (int i = 0; i < HC_SHOTS; i++) {
        hcShot *s = &h->shot[i];
        if (!s->used || s->win != w->idx) continue;
        if (s->st == 'p') hc_settle(h, s, -1, now, 1);
        s->conf = (signed char)conf;
        if (s->beep) beeps++;
        if (conf < 0) { h->tot.undecided++; h->win10.undecided++; }
        if (conf >= 0 && (s->st == 'i' || s->st == 'd')) {
            hc_check_push2(h, s->pred == conf, s->old < 0 ? -1 : s->old == conf);
            h->tot.checked++; h->win10.checked++;
            if (s->pred == conf) { h->tot.agree++; h->win10.agree++; }
        }
        if (conf >= 0 && w->dst == f && w->gap == 0 && !s->wallAny) hc_find_sample(h, s, w->t - f - s->S);
        s->used = 0;
    }
    if (beeps > w->matched) { h->tot.falseBeeps += beeps - w->matched; h->win10.falseBeeps += beeps - w->matched; }
}

static void hc_snap_end(hcCore *h, int gap, int now)
{
    const hcSnap *n = hc_newest(h);
    if (!n) return;
    if (!h->haveCt) { h->haveCt = 1; h->lastCt = n->ct; }
    else if (n->ct > h->lastCt) {
        hcWin *w = &h->win[h->nwin % HC_WINS];
        if (h->nwin >= HC_WINS && !w->done) hc_win_final(h, w, now);
        hcWin z = { 0 };
        *w = z;
        w->idx = h->nwin++; w->lo = h->lastCt; w->hi = n->ct; w->t = n->t; w->dst = n->dst; w->gap = gap;
        int clean = w->dst == hc_frame(h) && gap == 0;
        for (int i = 0; i < HC_SHOTS; i++) {
            hcShot *s = &h->shot[i];
            if (!s->used || s->win >= 0) continue;
            if (s->S <= w->lo) { if (s->st != 'p') s->used = 0; continue; }
            if (s->S > w->hi) continue;
            s->win = w->idx;
            w->k++;
            if (clean) {
                int need = w->t - hc_frame(h) - s->S;
                h->needV[h->needAt] = need;
                h->needAt = (h->needAt + 1) % HC_NEEDS;
                if (h->needN < HC_NEEDS) h->needN++;
                h->needLast = need;
            }
        }
        h->lastCt = n->ct;
    }
    if (h->pending > 0)
        for (int i = 0; i < HC_SHOTS; i++) {
            hcShot *s = &h->shot[i];
            if (!s->used || s->st != 'p') continue;
            int r = hc_try(h, s);
            if (r != 0) hc_settle(h, s, r, now, 1);
        }
    if (h->finalNext < h->nwin - HC_WINS) h->finalNext = h->nwin - HC_WINS;
    while (h->finalNext <= h->nwin - 1 - HC_FINAL) {
        hcWin *w = hc_win(h, h->finalNext++);
        if (w && !w->done) hc_win_final(h, w, now);
    }
}

static void hc_rise(hcCore *h, int baseCt, int d, int now, int *silent, int *heard, int *missed)
{
    *silent = *heard = *missed = 0;
    if (d <= 0) return;
    hcWin *w = 0;
    for (int idx = h->nwin - 1; idx >= 0 && idx >= h->nwin - HC_WINS; idx--) {
        hcWin *x = hc_win(h, idx);
        if (x && x->hi == baseCt) { w = x; break; }
        if (x && x->hi < baseCt) break;
    }
    if (!w || w->done) { *missed = d; h->tot.risesLost += d; h->win10.risesLost += d; h->tot.missed += d; h->win10.missed += d; return; }
    hcWin *to = w;
    if (!w->k) {
        hcWin *a = hc_win(h, w->idx - 1), *b = hc_win(h, w->idx - 2);
        if (a && !a->done && a->k) to = a;
        else if (a && !a->done && b && !b->done && b->k) to = b;
    }
    to->rise += d;
    int beeps = 0, srv = 0;
    for (int i = 0; i < HC_SHOTS; i++) {
        hcShot *s = &h->shot[i];
        if (!s->used || s->win != to->idx) continue;
        if (s->st == 'p') hc_settle(h, s, -1, now, 1);
        if (s->beep) beeps++;
        else if (s->st == 's' && !s->owned) srv++;
    }
    int m = beeps - to->matched;
    if (m > d) m = d;
    if (m < 0) m = 0;
    to->matched += m; *silent = m;
    int r = d - m, sv = srv - to->srvHeard;
    if (sv > r) sv = r;
    if (sv < 0) sv = 0;
    to->srvHeard += sv; *heard = sv;
    *missed = r - sv;
    h->tot.srvHeard += sv; h->win10.srvHeard += sv;
    h->tot.missed += r - sv; h->win10.missed += r - sv;
}

static ID_INLINE int hc_gate(const hcCore *h) { return h->gate; }
static ID_INLINE int hc_window_ms(const hcCore *h) { return h->fState == HC_FIND_FOUND && h->fW >= 0 ? hc_wms(h->fW) : -1; }
static ID_INLINE int hc_need_ms(const hcCore *h) { return h->needLast; }

static ID_INLINE int hc_put(char *b, int n, int size, const char *s) { while (*s && n < size - 1) b[n++] = *s++; b[n] = 0; return n; }
static ID_INLINE int hc_puti(char *b, int n, int size, long long v)
{
    char t[24]; int k = 0, neg = v < 0;
    unsigned long long u = neg ? (unsigned long long)(-v) : (unsigned long long)v;
    do { t[k++] = (char)('0' + (int)(u % 10)); u /= 10; } while (u && k < 22);
    if (neg && n < size - 1) b[n++] = '-';
    while (k && n < size - 1) b[n++] = t[--k];
    b[n] = 0;
    return n;
}
static ID_INLINE int hc_putpc(char *b, int n, int size, long long num, long long den)
{
    if (den <= 0) return hc_put(b, n, size, "-");
    long long p = (num * 1000 + den / 2) / den;
    n = hc_puti(b, n, size, p / 10);
    n = hc_put(b, n, size, ".");
    n = hc_puti(b, n, size, p % 10);
    return hc_put(b, n, size, " %");
}

static ID_INLINE int hc_status(const hcCore *h, const hcStats *s, char *b, int size)
{
    int n = 0;
    b[0] = 0;
    n = hc_put(b, n, size, "hit predictor: ");
    n = hc_puti(b, n, size, s->shots);
    n = hc_put(b, n, size, " shots: decided at the shot ");
    n = hc_puti(b, n, size, s->inst);
    n = hc_put(b, n, size, ", after waiting for a snapshot ");
    n = hc_puti(b, n, size, s->late);
    if (s->waitN) { n = hc_put(b, n, size, " (wait on average "); n = hc_puti(b, n, size, s->waitMs / s->waitN); n = hc_put(b, n, size, " ms)"); }
    n = hc_put(b, n, size, ", left to the server ");
    n = hc_puti(b, n, size, s->srv);
    if (s->srv) { n = hc_put(b, n, size, " (no clean snapshot pair "); n = hc_puti(b, n, size, s->whyPair); n = hc_put(b, n, size, ", a player's place not known "); n = hc_puti(b, n, size, s->whyPlayer); n = hc_put(b, n, size, ", the server frame "); n = hc_puti(b, n, size, s->whyFrame); n = hc_put(b, n, size, ")"); }
    n = hc_put(b, n, size, "; predicted hits ");
    n = hc_puti(b, n, size, s->hits);
    n = hc_put(b, n, size, ", beeped ");
    n = hc_puti(b, n, size, s->beeps);
    n = hc_put(b, n, size, "; self-check over the last ");
    n = hc_puti(b, n, size, h->chkN);
    n = hc_put(b, n, size, " decided shots ");
    n = hc_putpc(b, n, size, h->chkAgree, h->chkN);
    n = hc_put(b, n, size, " agree (today's test on ");
    n = hc_puti(b, n, size, h->chkOldN);
    n = hc_put(b, n, size, " of them ");
    n = hc_putpc(b, n, size, h->chkOldAgree, h->chkOldN);
    n = hc_put(b, n, size, ", the exact test ");
    n = hc_putpc(b, n, size, h->chkOldExact, h->chkOldN);
    n = hc_put(b, n, size, "), ");
    if (h->gate && h->gateWhy == 2) n = hc_put(b, n, size, "gate open: under 98 % but better than today's test");
    else if (h->gate) n = hc_put(b, n, size, "gate open");
    else if (h->chkN < HC_CHECKMIN) { n = hc_put(b, n, size, "gate closed: fewer than "); n = hc_puti(b, n, size, HC_CHECKMIN); n = hc_put(b, n, size, " shots checked"); }
    else n = hc_put(b, n, size, "gate closed: agreement under 98 % and not better than today's test");
    n = hc_put(b, n, size, "; checked here ");
    n = hc_puti(b, n, size, s->checked);
    n = hc_put(b, n, size, " (");
    n = hc_puti(b, n, size, s->checked - s->agree);
    n = hc_put(b, n, size, " disagree), not decided by the count ");
    n = hc_puti(b, n, size, s->undecided);
    n = hc_put(b, n, size, "; false beeps ");
    n = hc_puti(b, n, size, s->falseBeeps);
    n = hc_put(b, n, size, ", server hits called a miss ");
    n = hc_puti(b, n, size, s->missed);
    n = hc_put(b, n, size, ", server hits of shots left to it ");
    n = hc_puti(b, n, size, s->srvHeard);
    if (s->risesLost) { n = hc_put(b, n, size, ", rises in no known window "); n = hc_puti(b, n, size, s->risesLost); }
    n = hc_put(b, n, size, "; window finder: ");
    if (h->fState == HC_FIND_FOUND) { n = hc_put(b, n, size, "window "); n = hc_puti(b, n, size, hc_wms(h->fW)); n = hc_put(b, n, size, " ms found"); }
    else if (h->fState == HC_FIND_COVERED) n = hc_put(b, n, size, "covered so far (no deciding shot yet)");
    else if (h->fState == HC_FIND_CANDIDATE) { n = hc_put(b, n, size, "maybe "); n = hc_puti(b, n, size, hc_wms(h->fW)); n = hc_put(b, n, size, " ms, too few deciding shots"); }
    else n = hc_put(b, n, size, "no data yet");
    if (h->fW >= 0) {
        n = hc_put(b, n, size, " (deciding shots ");
        n = hc_puti(b, n, size, h->fDec[h->fW]);
        n = hc_put(b, n, size, ", agreeing ");
        n = hc_puti(b, n, size, h->fDecOk[h->fW]);
        n = hc_put(b, n, size, ")");
    }
    n = hc_put(b, n, size, ", ");
    n = hc_puti(b, n, size, h->fSamples);
    n = hc_put(b, n, size, " samples; latest exact wait ");
    n = hc_puti(b, n, size, h->needLast);
    n = hc_put(b, n, size, " ms; server frame ");
    n = hc_puti(b, n, size, hc_frame(h));
    n = hc_put(b, n, size, " ms");
    return n;
}

#endif
