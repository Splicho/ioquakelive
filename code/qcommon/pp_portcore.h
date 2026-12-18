// Copyright (c) 2026 jcStani. MIT, see COPYING.plusplus.txt.
#ifndef QLFIX_PORTCORE_H
#define QLFIX_PORTCORE_H

#include <stdint.h>
#include <string.h>

#include <math.h>

#define PC_MAX_CAND   12
#define PC_MAX_SNAP   8192
#define PC_MAX_REPLY  768
#define PC_MAX_WIN    512
#define PC_MAX_POST   256
#define PC_MAX_PER    64

#define PC_C_PICKED   1
#define PC_C_CURRENT  2

enum { PC_IDLE, PC_MEASURE, PC_SWITCH, PC_VERIFY, PC_REVERT, PC_DONE };

enum { PC_ACT_WAIT,
       PC_ACT_SEND,
       PC_ACT_SWITCH,
       PC_ACT_REVERT,
       PC_ACT_STOP };

enum { PC_OUT_NONE, PC_OUT_KEEP, PC_OUT_CANNOT, PC_OUT_TRY, PC_OUT_VERIFIED, PC_OUT_REVERTED, PC_OUT_ABORTED };

enum { PC_WHY_NONE, PC_WHY_GAP, PC_WHY_GAINCUR, PC_WHY_NODIFF, PC_WHY_ONEFAST, PC_WHY_CURFAST, PC_WHY_NOREPLY,
       PC_WHY_FEWCAND, PC_WHY_NOGRID, PC_WHY_SNAPS, PC_WHY_ADDR, PC_WHY_ABORT, PC_WHY_VERIFY_OK, PC_WHY_VERIFY_FAIL,
       PC_WHY_VERIFY_NOSNAP, PC_WHY_ONESLOW, PC_WHY_KEEPCLEAR, PC_WHY_NOTINGAME, PC_WHY_N };

typedef struct {
    int    query_ms;
    int    query_jitter_ms;
    int    target;
    int    max_sends;
    int    reply_max_ms;
    int    max_ms;
    int    quiet_sends;
    int    win_ms;
    int    min_win_snaps;
    int    min_replies;
    int    min_cands;
    double min_gap_ms;
    double min_z;
    int    min_best;
    int    min_worst;
    double link_ms;
    double link_z;
    double min_conc;
    double max_snap_sd;
    int    settle_ms;
    int    pre_ms;
    int    verify_snaps;
    int    verify_max_ms;
    int    nosnap_ms;
    double verify_gain_ms;
    int    allow_local;

    int    reply_grid;
    double max_drift_ppm;
    int    seq;
    double seq_z;
    int    first_n;
    double seq_conc;
    double seq_lcb_ms;
    int    enter_settle_ms;
    int    pre_min_ms;
    int    min_pre;
    int    wait_snaps_ms;
} pc_config;

typedef struct {
    uint16_t port;
    uint8_t  flags;
    uint8_t  counted;
    int      sent, got, used;
    int64_t  out_q;
    double   off, se;
    double   abs_ms;
    double   conc;
    int      group;
} pc_cand;

typedef struct { int64_t q; int32_t st; int32_t late; } pc_snap;
typedef struct { int64_t q, sq; int32_t cand; int32_t pad; } pc_reply;
typedef struct { int64_t q; int32_t cand; int32_t rep; } pc_send;
#define PC_MAX_SEND   400

typedef struct {
    int      outcome, why;
    uint16_t port_from, port_to;
    int      n_groups, n_best, n_worst;
    double   gap_ms, gap_z;
    double   period_ms, conc, snap_sd;
    int      n_snaps, n_replies, n_counted;
    int      cur_known;
    double   cur_off, cur_se;
    int      pre_n, post_n;
    double   verify_delta, verify_se;
    int      k_valid;
    double   k_ms, k_se;
    int      switched;

    int      early;
    double   drift_ppm;
    double   gabs[2];
    int      k0grp;
    int      n_pre_used;
} pc_result;

typedef struct {
    pc_config cfg;
    int      phase;
    int64_t  qpf, q0, wake_q;
    uint32_t rng;
    uint32_t srv_ip;
    uint16_t srv_port, cur_port;
    int      has_k;
    double   k_ms, k_se;
    pc_cand  cand[PC_MAX_CAND];
    int      ncand;
    int      order[PC_MAX_CAND], norder, opos;
    int64_t  next_q, end_q;
    int      quiet, total_sent, total_got;
    pc_snap  snap[PC_MAX_SNAP];
    int      nsnap;
    int32_t  last_st;
    int32_t  last_raw, st_corr;
    int64_t  last_q;
    int      have_last, g_step, n_jumps;
    pc_reply rep[PC_MAX_REPLY];
    int      nrep;
    double   rx[PC_MAX_REPLY];
    double   tmp[PC_MAX_WIN];
    double   fa, fb;
    int32_t  st0;
    double   P, mu, mean_abs;
    int      chosen;
    int64_t  sw_q;
    double   pre_med, pre_se;
    int      npre, npost;
    double   post[PC_MAX_POST];
    pc_result res;

    pc_send  sends[PC_MAX_SEND];
    int      nsend;
    int64_t  first_q;
    int      have_first;
    int64_t  gaps[64];
    int      ngap;
    int      eval_nrep, eval_ready;
    int64_t  done_q;
    double   d_cur;
    int      have_d;
    int      P_cache;
} pc_state;

static ID_INLINE void pc_default_config(pc_config *c)
{
    c->query_ms = 250; c->query_jitter_ms = 50; c->target = 15; c->max_sends = 30; c->reply_max_ms = 1000; c->max_ms = 60000;
    c->quiet_sends = 12; c->win_ms = 1000; c->min_win_snaps = 10; c->min_replies = 8; c->min_cands = 3;
    c->min_gap_ms = 1.5; c->min_z = 3.0; c->min_best = 2; c->min_worst = 2; c->link_ms = 0.75; c->link_z = 2.5;
    c->min_conc = 0.5; c->max_snap_sd = 5.0;
    c->settle_ms = 300; c->pre_ms = 2000; c->verify_snaps = 60; c->verify_max_ms = 10000; c->nosnap_ms = 2000; c->verify_gain_ms = 1.0;
    c->allow_local = 0;
    c->reply_grid = 1; c->max_drift_ppm = 500; c->seq = 1; c->seq_z = 4.0; c->seq_lcb_ms = 1.0; c->seq_conc = 0.65; c->first_n = 6;
    c->enter_settle_ms = 500; c->pre_min_ms = 1000; c->min_pre = 30; c->wait_snaps_ms = 120000;
}

static const char *pc_why_text(int why)
{
    static const char *const t[PC_WHY_N] = {
        "-",
        "the best group arrives earlier than the worst",
        "the best group arrives earlier than the current port",
        "no group arrives clearly earlier (needs 1.5 ms and 3 se)",
        "only one port in the earliest group",
        "the current port is already in the earliest group",
        "the server did not answer the query",
        "too few ports with enough replies",
        "the replies are not on a server frame grid",
        "too few snapshots, or snapshots not on a grid",
        "local or LAN address",
        "stopped (disconnect, map change or demo)",
        "snapshots arrive earlier on the new port",
        "snapshots did not arrive earlier on the new port",
        "too few snapshots before or after the switch",
        "only one port in the latest group",
        "no two groups can be 1.5 ms apart (clear before the last replies)",
        "the game was not entered in time (no snapshots)",
    };
    return why >= 0 && why < PC_WHY_N ? t[why] : "?";
}

static ID_INLINE int pc_addr_is_public(uint32_t ip)
{
    uint32_t a = ip >> 24, b = (ip >> 16) & 255;
    if (a == 0 || a == 10 || a == 127 || a >= 224) return 0;
    if (a == 100 && b >= 64 && b < 128) return 0;
    if (a == 169 && b == 254) return 0;
    if (a == 172 && b >= 16 && b < 32) return 0;
    if (a == 192 && b == 168) return 0;
    if (a == 192 && b == 0 && ((ip >> 8) & 255) == 0) return 0;
    if (a == 198 && (b == 18 || b == 19)) return 0;
    return 1;
}

static ID_INLINE int pc_parse_addr(const char *t, uint32_t *ip, uint16_t *port)
{
    uint32_t part[4] = { 0, 0, 0, 0 };
    int np = 0;
    if (!t) return 0;
    for (;;) {
        uint64_t v = 0; int d = 0;
        while (*t >= '0' && *t <= '9' && d < 11) { v = v * 10 + (uint64_t)(*t++ - '0'); d++; }
        if (!d || v > 0xFFFFFFFFu) return 0;
        part[np++] = (uint32_t)v;
        if (*t == '.' && np < 4) { t++; continue; }
        break;
    }
    if (*t++ != ':') return 0;
    uint32_t a;
    if (np == 1) a = part[0];
    else if (np == 4) {
        for (int i = 0; i < 4; i++) if (part[i] > 255) return 0;
        a = part[0] << 24 | part[1] << 16 | part[2] << 8 | part[3];
    } else return 0;
    uint32_t p = 0; int d = 0;
    while (*t >= '0' && *t <= '9' && d < 6) { p = p * 10 + (uint32_t)(*t++ - '0'); d++; }
    if (!d || !p || p > 65535 || (*t && *t != ' ')) return 0;
    *ip = a; *port = (uint16_t)p;
    return 1;
}

static ID_INLINE int pc_test_slow(unsigned port, int flip)
{
    return (int)((((uint32_t)port * 2654435761u) >> 16) & 1) ^ (flip ? 1 : 0);
}

static ID_INLINE uint32_t pc__rand(pc_state *s)
{
    uint32_t x = s->rng ? s->rng : 0x9E3779B9u;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    s->rng = x;
    return x;
}

static ID_INLINE double pc__ms(const pc_state *s, int64_t q) { return (double)(q - s->q0) * 1000.0 / (double)s->qpf; }

static ID_INLINE double pc__wrapc(double x, double P)
{
    x = fmod(x, P);
    if (x > P / 2) x -= P; else if (x <= -P / 2) x += P;
    return x;
}

static ID_INLINE double pc__kth(double *a, int n, int k)
{
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        double piv = a[(lo + hi) >> 1];
        int i = lo, j = hi;
        while (i <= j) {
            while (a[i] < piv) i++;
            while (a[j] > piv) j--;
            if (i <= j) { double t = a[i]; a[i] = a[j]; a[j] = t; i++; j--; }
        }
        if (k <= j) hi = j; else if (k >= i) lo = i; else return a[k];
    }
    return a[k];
}

static ID_INLINE double pc__median(double *a, int n)
{
    if (n <= 0) return 0;
    double m = pc__kth(a, n, n / 2);
    if (n & 1) return m;
    double lo = a[0];
    for (int i = 1; i < n / 2; i++) if (a[i] > lo) lo = a[i];
    return (lo + m) / 2;
}

static ID_INLINE double pc__med_sd(double *a, int n, double *sd)
{
    double m = pc__median(a, n);
    for (int i = 0; i < n; i++) a[i] = fabs(a[i] - m);
    *sd = 1.4826 * pc__median(a, n);
    return m;
}

static ID_INLINE double pc__trim_mean(double *a, int n, double *se, int *kept)
{
    double b[PC_MAX_WIN];
    int nb = n < PC_MAX_WIN ? n : PC_MAX_WIN;
    memcpy(b, a, sizeof(double) * (size_t)nb);
    double sd, med = pc__med_sd(b, nb, &sd);
    double lim = 4 * sd > 2.0 ? 4 * sd : 2.0, s1 = 0, s2 = 0;
    int m = 0;
    for (int i = 0; i < n; i++) if (fabs(a[i] - med) <= lim) { s1 += a[i]; s2 += a[i] * a[i]; m++; }
    if (!m) { *se = 1e9; *kept = 0; return med; }
    double mean = s1 / m, var = m > 1 ? (s2 - s1 * s1 / m) / (m - 1) : 0;
    *se = sqrt(var > 0 ? var : 0) / sqrt((double)m);
    *kept = m;
    return mean;
}

static ID_INLINE int pc__gcd(int a, int b) { while (b) { int t = a % b; a = b; b = t; } return a; }

static ID_INLINE double pc__resid(const pc_state *s, int i)
{
    return pc__ms(s, s->snap[i].q) - s->fa - s->fb * (double)(s->snap[i].st - s->st0);
}

static ID_INLINE void pc_init(pc_state *s, const pc_config *cfg, int64_t qpf, uint32_t seed)
{
    memset(s, 0, sizeof *s);
    if (cfg) s->cfg = *cfg; else pc_default_config(&s->cfg);
    s->qpf = qpf > 0 ? qpf : 10000000;
    s->rng = seed ? seed : 1;
    s->phase = PC_IDLE;
    s->chosen = -1;
}

static ID_INLINE int pc_begin(pc_state *s, uint32_t ip, uint16_t port, uint16_t cur_port, int64_t now)
{
    s->srv_ip = ip; s->srv_port = port; s->cur_port = cur_port;
    s->q0 = now; s->next_q = now; s->wake_q = now; s->end_q = 0;
    s->res.port_from = cur_port;
    if ((!s->cfg.allow_local && !pc_addr_is_public(ip)) || !port) {
        s->phase = PC_DONE; s->res.outcome = PC_OUT_CANNOT; s->res.why = PC_WHY_ADDR;
        return 0;
    }
    s->phase = PC_MEASURE;
    return 1;
}

static ID_INLINE void pc_set_known_k(pc_state *s, double k_ms, double k_se)
{
    s->has_k = 1; s->k_ms = k_ms; s->k_se = k_se > 0.05 ? k_se : 0.05;
}

static ID_INLINE int pc_add_candidate(pc_state *s, uint16_t port, int flags)
{
    if (s->phase != PC_MEASURE || s->ncand >= PC_MAX_CAND || !port) return -1;
    if (!(flags & PC_C_CURRENT) && port == s->cur_port) return -1;
    for (int i = 0; i < s->ncand; i++) if (s->cand[i].port == port && ((s->cand[i].flags ^ flags) & PC_C_CURRENT) == 0) return -1;
    pc_cand *c = &s->cand[s->ncand];
    memset(c, 0, sizeof *c);
    c->port = port; c->flags = (uint8_t)flags; c->group = -1;
    return s->ncand++;
}

static ID_INLINE void pc_on_snapshot2(pc_state *s, int64_t q, int32_t st, int64_t gapq);
static ID_INLINE void pc_on_snapshot(pc_state *s, int64_t q, int32_t st) { pc_on_snapshot2(s, q, st, 0); }

static ID_INLINE void pc_on_snapshot2(pc_state *s, int64_t q, int32_t st, int64_t gapq)
{
    if (s->phase == PC_IDLE || s->phase == PC_DONE) return;
    int late = 0;
    if (gapq > 0) {
        double g[64], typ = 0;
        int n = s->ngap < 64 ? s->ngap : 64;
        for (int i = 0; i < n; i++) g[i] = (double)s->gaps[i];
        if (n >= 8) typ = pc__median(g, n);
        late = n >= 8 ? (double)gapq > 2 * typ + (double)s->qpf / 1000 : (double)gapq > (double)s->qpf * 3 / 1000;
        s->gaps[s->ngap % 64] = gapq; s->ngap++;
    }
    if (!s->have_first) { s->have_first = 1; s->first_q = q; }

    if (s->have_last) {
        if (st == s->last_raw) return;
        double dt = (double)(q - s->last_q) * 1000.0 / (double)s->qpf;
        int32_t dst = st - s->last_raw;
        double mism = (double)dst - dt;
        if (dst < 0 || mism > 150 || mism < -150) {
            int g = s->g_step > 0 ? s->g_step : 25;
            int32_t k = (int32_t)(dt / g + 0.5);
            if (k < 1) k = 1;
            s->st_corr += dst - k * g;
            s->n_jumps++;
        } else if (dst > 0 && mism < 20 && mism > -20) s->g_step = pc__gcd(dst, s->g_step);
    }
    s->have_last = 1; s->last_raw = st; s->last_q = q;
    st -= s->st_corr;
    if (s->nsnap && st <= s->last_st) return;
    s->last_st = st;
    if (s->phase == PC_VERIFY) {
        if (!late && q - s->sw_q >= (int64_t)s->cfg.settle_ms * s->qpf / 1000 && s->npost < PC_MAX_POST) {
            double t = pc__ms(s, q);
            s->post[s->npost++] = t - s->fa - s->fb * (double)(st - s->st0);
        }
        return;
    }
    if (s->phase == PC_REVERT) return;
    if (s->nsnap < PC_MAX_SNAP) { s->snap[s->nsnap].q = q; s->snap[s->nsnap].st = st; s->snap[s->nsnap].late = late; s->nsnap++; }
}

static ID_INLINE void pc_on_send(pc_state *s, int idx, int64_t q)
{
    if (s->phase != PC_MEASURE || idx < 0 || idx >= s->ncand) return;
    s->cand[idx].sent++;
    s->cand[idx].out_q = q;
    if (s->nsend < PC_MAX_SEND) { s->sends[s->nsend].q = q; s->sends[s->nsend].cand = idx; s->sends[s->nsend].rep = -1; s->nsend++; }
    s->total_sent++;
    s->quiet++;
    int gap_us = s->cfg.query_ms * 1000 + (s->cfg.query_jitter_ms > 0 ? (int)(pc__rand(s) % (uint32_t)(s->cfg.query_jitter_ms * 1000 + 1)) : 0);
    s->next_q = q + (int64_t)gap_us * s->qpf / 1000000;
}

static ID_INLINE void pc_on_reply(pc_state *s, int idx, int64_t q)
{
    if (s->phase != PC_MEASURE || idx < 0 || idx >= s->ncand) return;
    pc_cand *c = &s->cand[idx];
    if (!c->out_q || q < c->out_q || q - c->out_q > (int64_t)s->cfg.reply_max_ms * s->qpf / 1000) return;
    int64_t sq = c->out_q;
    c->out_q = 0;
    if (s->nrep >= PC_MAX_REPLY) return;
    for (int i = s->nsend - 1; i >= 0 && i >= s->nsend - 32; i--) if (s->sends[i].cand == idx && s->sends[i].q == sq) { s->sends[i].rep = s->nrep; break; }
    s->rep[s->nrep].q = q; s->rep[s->nrep].sq = sq; s->rep[s->nrep].cand = idx; s->nrep++;
    c->got++;
    s->total_got++;
    s->quiet = 0;
}

static ID_INLINE void pc_abort(pc_state *s, int why)
{
    if (s->phase == PC_DONE) return;
    s->phase = PC_DONE;
    s->res.outcome = PC_OUT_ABORTED;
    s->res.why = why ? why : PC_WHY_ABORT;
}

static ID_INLINE int pc__local(pc_state *s, double t, double *med)
{
    double lo = t - s->cfg.win_ms, hi = t + s->cfg.win_ms;
    int a = 0, b = s->nsnap;
    while (a < b) { int m = (a + b) >> 1; if (pc__ms(s, s->snap[m].q) < lo) a = m + 1; else b = m; }
    int first = a, cnt = 0;
    while (first + cnt < s->nsnap && pc__ms(s, s->snap[first + cnt].q) <= hi) cnt++;
    if (cnt < s->cfg.min_win_snaps) return 0;
    int stride = cnt / PC_MAX_WIN + 1, m = 0;
    for (int i = first; i < first + cnt && m < PC_MAX_WIN; i += stride) s->tmp[m++] = pc__resid(s, i);
    *med = pc__median(s->tmp, m);
    return 1;
}

static ID_INLINE int pc__fit(pc_state *s, int n, double *sd_out)
{
    if (n < 20) return 0;
    s->st0 = s->snap[0].st;
    int span = n >= 200 ? 40 : n / 5, m = 0, stride = (n - span) / PC_MAX_WIN + 1;
    for (int i = 0; i + span < n && m < PC_MAX_WIN; i += stride) {
        double dx = (double)(s->snap[i + span].st - s->snap[i].st);
        if (dx > 0) s->tmp[m++] = (pc__ms(s, s->snap[i + span].q) - pc__ms(s, s->snap[i].q)) / dx;
    }
    if (m < 5) return 0;
    s->fb = pc__median(s->tmp, m);
    s->fa = 0;
    stride = n / PC_MAX_WIN + 1; m = 0;
    for (int i = 0; i < n && m < PC_MAX_WIN; i += stride) s->tmp[m++] = pc__resid(s, i);
    s->fa = pc__median(s->tmp, m);
    double d[200], loc, sd;
    stride = n / 200 + 1; m = 0;
    for (int i = 0; i < n && m < 200; i += stride)
        if (pc__local(s, pc__ms(s, s->snap[i].q), &loc)) d[m++] = pc__resid(s, i) - loc;
    if (m < 10) return 0;
    pc__med_sd(d, m, &sd);
    *sd_out = sd;
    return s->fb > 0.9 && s->fb < 1.1;
}

static ID_INLINE double pc__conc(pc_state *s, double P)
{
    double w = 2 * 3.14159265358979323846 / P, num = 0;
    int den = 0;
    for (int c = 0; c < s->ncand; c++) {
        double sc = 0, ss = 0; int n = 0;
        for (int i = 0; i < s->nrep; i++) {
            if (s->rep[i].cand != c || s->rx[i] < -1e8) continue;
            sc += cos(w * s->rx[i]); ss += sin(w * s->rx[i]); n++;
        }
        if (!n) { s->cand[c].conc = 0; continue; }
        s->cand[c].conc = sqrt(sc * sc + ss * ss) / n;
        num += sqrt(sc * sc + ss * ss); den += n;
    }
    return den ? num / den : 0;
}

static ID_INLINE int pc__snap_ok(const pc_state *s, int i)
{
    return !s->snap[i].late && s->snap[i].q - s->first_q >= (int64_t)s->cfg.enter_settle_ms * s->qpf / 1000;
}

static ID_INLINE int pc__gstep(const pc_state *s)
{
    int G = 0;
    for (int i = 1; i < s->nsnap && i < 4000; i++) { int d = s->snap[i].st - s->snap[i - 1].st; if (d > 0) G = pc__gcd(d, G); }
    return G;
}

static ID_INLINE int pc__ready(const pc_state *s, int64_t now)
{
    const pc_config *cf = &s->cfg;
    if (!s->have_first || now - s->first_q < (int64_t)(cf->enter_settle_ms + cf->pre_min_ms) * s->qpf / 1000) return 0;
    int n = 0;
    int64_t from = now - (int64_t)cf->pre_ms * s->qpf / 1000;
    for (int i = s->nsnap - 1; i >= 0 && s->snap[i].q >= from; i--) if (pc__snap_ok(s, i)) n++;
    return n >= cf->min_pre;
}

static ID_INLINE double pc__dconc(const pc_state *s, double P, double d, int nmin)
{
    double w = 2 * 3.14159265358979323846 / P, k = 1.0 / (1.0 + d), num = 0;
    int den = 0;
    for (int c = 0; c < s->ncand; c++) {
        double sc = 0, ss = 0;
        int n = 0;
        for (int i = 0; i < s->nrep; i++) {
            if (s->rep[i].cand != c) continue;
            double u = pc__ms(s, s->rep[i].q) * k;
            sc += cos(w * u); ss += sin(w * u); n++;
        }
        if (n < nmin) continue;
        num += sqrt(sc * sc + ss * ss); den += n;
    }
    return den ? num / den : 0;
}

static ID_INLINE double pc__drift(pc_state *s, double P, int warm)
{
    double tm = 1;
    for (int i = 0; i < s->nrep; i++) { double t = pc__ms(s, s->rep[i].q); if (t > tm) tm = t; if (-t > tm) tm = -t; }
    double lim = s->cfg.max_drift_ppm * 1e-6, step = P / (8 * tm), lo = -lim, hi = lim, bd = 0, bc = -1;
    if (step > 10e-6) step = 10e-6;
    if (warm) { lo = s->d_cur - 4 * step; hi = s->d_cur + 4 * step; if (lo < -lim) lo = -lim; if (hi > lim) hi = lim; }
    for (double d = lo; d <= hi + step * 0.5; d += step) { double c = pc__dconc(s, P, d, 4); if (c > bc) { bc = c; bd = d; } }
    double f0 = bd - step, f1 = bd + step;
    for (double d = f0; d <= f1 + step * 0.01; d += step / 8) { if (d < -lim || d > lim) continue; double c = pc__dconc(s, P, d, 4); if (c > bc) { bc = c; bd = d; } }
    return bd;
}

static ID_INLINE int pc__place_rg(pc_state *s, int full)
{
    pc_result *r = &s->res;
    const pc_config *cf = &s->cfg;
    int G = pc__gstep(s), nu = 0;
    if (G < 4 || G > 200) return PC_WHY_SNAPS;
    for (int i = 0; i < s->nsnap; i++) nu += pc__snap_ok(s, i);
    if (nu < 20) return PC_WHY_SNAPS;
    if (full) { s->have_d = 0; s->P_cache = 0; }
    double best_c = 0, d = 0;
    int P = 0;
    for (int p = G; p >= 4; p--) {
        if (G % p || (s->P_cache && p != s->P_cache)) continue;
        double dd = pc__drift(s, (double)p, s->have_d && p == s->P_cache);
        double cc = pc__dconc(s, (double)p, dd, cf->min_replies);
        if (cc > best_c) best_c = cc;
        if (cc >= cf->min_conc) { P = p; d = dd; best_c = cc; break; }
    }
    r->conc = best_c;
    if (!P) { s->P_cache = 0; s->have_d = 0; r->period_ms = G; return PC_WHY_NOGRID; }
    s->P_cache = P; s->d_cur = d; s->have_d = 1;
    s->P = P; s->fb = 1 + d; r->drift_ppm = d * 1e6; r->period_ms = P * s->fb;

    s->st0 = s->snap[0].st; s->fa = 0;
    int m = 0, stride = nu / PC_MAX_WIN + 1, k = 0;
    for (int i = 0; i < s->nsnap && m < PC_MAX_WIN; i++) if (pc__snap_ok(s, i) && k++ % stride == 0) s->tmp[m++] = pc__resid(s, i);
    s->fa = pc__median(s->tmp, m);
    m = 0; k = 0;
    for (int i = 0; i < s->nsnap && m < PC_MAX_WIN; i++) if (pc__snap_ok(s, i) && k++ % stride == 0) s->tmp[m++] = pc__resid(s, i);
    double sd;
    pc__med_sd(s->tmp, m, &sd);
    r->snap_sd = sd;
    if (sd > cf->max_snap_sd) return PC_WHY_SNAPS;
    for (int i = 0; i < s->nrep; i++) s->rx[i] = (pc__ms(s, s->rep[i].q) - s->fa) / s->fb;
    return 0;
}

static ID_INLINE int pc__place_old(pc_state *s)
{
    pc_result *r = &s->res;
    const pc_config *cf = &s->cfg;
    double sd;
    if (s->nsnap < 100 || !pc__fit(s, s->nsnap, &sd)) return PC_WHY_SNAPS;
    r->snap_sd = sd;
    if (sd > cf->max_snap_sd) return PC_WHY_SNAPS;
    int G = 0;
    for (int i = 1; i < s->nsnap && i < 2000; i++) { int d = s->snap[i].st - s->snap[i - 1].st; if (d > 0) G = pc__gcd(d, G); }
    if (G < 4 || G > 200) return PC_WHY_SNAPS;
    for (int i = 0; i < s->nrep; i++) {
        double t = pc__ms(s, s->rep[i].q), loc;
        s->rx[i] = pc__local(s, t, &loc) ? (t - s->fa - loc) / s->fb : -1e9;
    }
    double best_c = 0; int P = 0;
    for (int d = G; d >= 4; d--) {
        if (G % d) continue;
        double c = pc__conc(s, (double)d);
        if (c > best_c) best_c = c;
        if (c >= cf->min_conc) { P = d; best_c = c; break; }
    }
    r->conc = best_c;
    if (!P) { r->period_ms = G; return PC_WHY_NOGRID; }
    s->P = P; r->period_ms = P * s->fb;
    return 0;
}

static ID_INLINE void pc__judge(pc_state *s, double zmin)
{
    pc_result *r = &s->res;
    const pc_config *cf = &s->cfg;
    int P = (int)s->P;
    s->chosen = -1;
    r->outcome = PC_OUT_CANNOT; r->n_groups = 0; r->cur_known = 0; r->k0grp = 0;
    pc__conc(s, (double)P);

    double w = 2 * 3.14159265358979323846 / P, sc = 0, ss = 0;
    for (int i = 0; i < s->nrep; i++) if (s->rx[i] > -1e8) { sc += cos(w * s->rx[i]); ss += sin(w * s->rx[i]); }
    s->mu = atan2(ss, sc) / w;

    int ncount = 0; double sum_abs = 0;
    for (int c = 0; c < s->ncand; c++) {
        pc_cand *k = &s->cand[c];
        double v[PC_MAX_PER], a[PC_MAX_PER];
        int n = 0;
        for (int i = 0; i < s->nrep && n < PC_MAX_PER; i++)
            if (s->rep[i].cand == c && s->rx[i] > -1e8) v[n++] = pc__wrapc(s->rx[i] - s->mu, (double)P);
        k->counted = 0; k->used = 0; k->group = -1;
        if (n < cf->min_replies) continue;
        memcpy(a, v, sizeof(double) * (size_t)n);

        double msd, med = pc__med_sd(a, n, &msd);
        double lim = 4 * msd > 2.0 ? 4 * msd : 2.0, s1 = 0, s2 = 0;
        int m = 0;
        for (int i = 0; i < n; i++) if (fabs(v[i] - med) <= lim) { s1 += v[i]; s2 += v[i] * v[i]; m++; }
        if (m < cf->min_replies) continue;
        double mean = s1 / m, var = m > 1 ? (s2 - s1 * s1 / m) / (m - 1) : 0;
        k->used = m;
        k->abs_ms = (s->mu + mean) * s->fb;
        k->se = sqrt(var > 0 ? var : 0) * s->fb / sqrt((double)m);
        if (k->se < 0.02) k->se = 0.02;
        k->counted = 1;
        if (!(k->flags & PC_C_CURRENT)) { ncount++; sum_abs += k->abs_ms; }
    }
    r->n_counted = ncount;
    if (ncount < cf->min_cands) { r->why = PC_WHY_FEWCAND; return; }
    s->mean_abs = sum_abs / ncount;
    for (int c = 0; c < s->ncand; c++) if (s->cand[c].counted) s->cand[c].off = s->cand[c].abs_ms - s->mean_abs;

    int ord[PC_MAX_CAND], no = 0;
    for (int c = 0; c < s->ncand; c++) if (s->cand[c].counted && !(s->cand[c].flags & PC_C_CURRENT)) ord[no++] = c;
    for (int i = 1; i < no; i++) { int x = ord[i], j = i; while (j > 0 && s->cand[ord[j - 1]].off > s->cand[x].off) { ord[j] = ord[j - 1]; j--; } ord[j] = x; }
    double gm[2], gse[2]; int gk[2], ng = 1, cut = no;
    {
        double best_ss = -1;
        for (int i = 1; i < no; i++) {
            double l = 0, rr = 0;
            for (int j = 0; j < no; j++) { if (j < i) l += s->cand[ord[j]].off; else rr += s->cand[ord[j]].off; }
            double d = rr / (no - i) - l / i, ss2 = (double)i * (no - i) / no * d * d;
            if (ss2 > best_ss) { best_ss = ss2; cut = i; }
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        int lo = pass ? cut : 0, hi = pass ? no : cut;
        if (lo >= hi) { gk[pass] = 0; continue; }
        double sw = 0, swx = 0, s1 = 0, s2 = 0; int k = 0;
        for (int i = lo; i < hi; i++) {
            pc_cand *c = &s->cand[ord[i]];
            double wt = 1 / (c->se * c->se);
            sw += wt; swx += wt * c->off; s1 += c->off; s2 += c->off * c->off; k++;
        }
        gm[pass] = swx / sw; gk[pass] = k;
        double se = 1 / sqrt(sw);
        if (k >= 2) { double var = (s2 - s1 * s1 / k) / (k - 1); double sb = sqrt(var > 0 ? var : 0) / sqrt((double)k); if (sb > se) se = sb; }
        gse[pass] = se;
    }
    double cut_d = 0, cut_z = 0;
    if (cut < no) {
        cut_d = gm[1] - gm[0]; cut_z = cut_d / sqrt(gse[0] * gse[0] + gse[1] * gse[1]);
        if (cut_d >= cf->link_ms && cut_z > cf->link_z) ng = 2;
    }
    if (ng == 1) {
        double sw = 0, swx = 0;
        for (int i = 0; i < no; i++) { double wt = 1 / (s->cand[ord[i]].se * s->cand[ord[i]].se); sw += wt; swx += wt * s->cand[ord[i]].off; }
        gm[0] = gm[1] = swx / sw; gse[0] = gse[1] = 1 / sqrt(sw); gk[0] = gk[1] = no; cut = no;
    }
    for (int i = 0; i < no; i++) s->cand[ord[i]].group = i < cut ? 0 : 1;
    r->n_groups = ng; r->n_best = gk[0]; r->n_worst = gk[ng - 1];

    {
        double Pm = P * s->fb;
        r->gabs[0] = pc__wrapc(s->mean_abs + gm[0], Pm); r->gabs[1] = pc__wrapc(s->mean_abs + gm[ng - 1], Pm);
        r->k0grp = ng < 2 ? 0 : fabs(r->gabs[0]) < fabs(r->gabs[1]) ? 1 : 2;
    }

    int cur = -1;
    for (int c = 0; c < s->ncand; c++) if ((s->cand[c].flags & PC_C_CURRENT) && s->cand[c].counted) cur = c;
    if (cur >= 0) { r->cur_known = 1; r->cur_off = s->cand[cur].off; r->cur_se = s->cand[cur].se; }
    else if (s->has_k) {
        double kabs = s->mu * s->fb + pc__wrapc(s->k_ms - s->mu * s->fb, P * s->fb);
        r->cur_known = 2; r->cur_off = kabs - s->mean_abs; r->cur_se = s->k_se;
    }

    int pick = -1;
    for (int i = 0; i < no; i++) {
        pc_cand *c = &s->cand[ord[i]];
        if (c->group != 0) continue;
        int fixed = !(c->flags & PC_C_PICKED), pfixed = pick >= 0 && !(s->cand[pick].flags & PC_C_PICKED);
        if (pick < 0 || (fixed && !pfixed) || (fixed == pfixed && c->se < s->cand[pick].se)) pick = ord[i];
    }
    r->outcome = PC_OUT_KEEP;
    if (r->cur_known) {
        double gain = r->cur_off - gm[0], gse2 = sqrt(r->cur_se * r->cur_se + gse[0] * gse[0]);
        r->gap_ms = gain; r->gap_z = gain / gse2;
        if (gain < cf->min_gap_ms || r->gap_z <= zmin) { r->why = gain < cf->min_gap_ms / 2 ? PC_WHY_CURFAST : PC_WHY_NODIFF; return; }
        if (gk[0] < cf->min_best) { r->why = PC_WHY_ONEFAST; return; }
        r->why = PC_WHY_GAINCUR;
    } else {
        if (ng < 2) { r->gap_ms = cut_d; r->gap_z = cut_z; r->why = PC_WHY_NODIFF; return; }
        double gap = gm[ng - 1] - gm[0], gse2 = sqrt(gse[0] * gse[0] + gse[ng - 1] * gse[ng - 1]);
        r->gap_ms = gap; r->gap_z = gap / gse2;
        if (gap < cf->min_gap_ms || r->gap_z <= zmin) { r->why = PC_WHY_NODIFF; return; }
        if (gk[0] < cf->min_best) { r->why = PC_WHY_ONEFAST; return; }
        if (gk[1] < cf->min_worst) { r->why = PC_WHY_ONESLOW; return; }
        r->why = PC_WHY_GAP;
    }
    r->outcome = PC_OUT_TRY;
    r->port_to = s->cand[pick].port;
    s->chosen = pick;
}

static ID_INLINE void pc_decide(pc_state *s)
{
    pc_result *r = &s->res;
    r->n_snaps = s->nsnap; r->n_replies = s->nrep;
    r->port_from = s->cur_port;
    s->phase = PC_DONE; r->outcome = PC_OUT_CANNOT;
    if (!s->total_got) { r->why = PC_WHY_NOREPLY; return; }
    int why = s->cfg.reply_grid ? pc__place_rg(s, 1) : pc__place_old(s);
    if (why) { r->why = why; return; }
    pc__judge(s, s->cfg.min_z);
    if (r->outcome == PC_OUT_TRY) s->phase = PC_SWITCH;
}

static ID_INLINE int pc__seq_look(pc_state *s)
{
    pc_result *r = &s->res;
    const pc_config *cf = &s->cfg;
    int nf = cf->first_n > 0 && cf->first_n < s->ncand ? cf->first_n : s->ncand, all = 1;
    for (int c = 0; c < s->ncand; c++) {
        int fin = s->cand[c].got >= cf->min_replies || s->cand[c].sent >= cf->max_sends;
        if (!fin && (c < nf || (s->cand[c].flags & PC_C_CURRENT))) return 0;
        if (!fin) all = 0;
    }
    r->n_snaps = s->nsnap; r->n_replies = s->nrep; r->port_from = s->cur_port;
    if (!s->total_got) return 0;
    if (cf->reply_grid ? pc__place_rg(s, 0) : pc__place_old(s)) return 0;
    if (r->conc < cf->seq_conc) return 0;
    pc__judge(s, cf->seq_z);
    if (r->outcome == PC_OUT_TRY && r->gap_ms - 3 * r->gap_ms / r->gap_z >= cf->seq_lcb_ms) { r->early = 1; s->phase = PC_SWITCH; return 1; }
    if (all && r->outcome == PC_OUT_KEEP && !r->cur_known) {

        double o[PC_MAX_CAND], e[PC_MAX_CAND];
        int n = 0;
        for (int c = 0; c < s->ncand; c++) if (s->cand[c].counted && !(s->cand[c].flags & PC_C_CURRENT)) { o[n] = s->cand[c].off; e[n] = s->cand[c].se; n++; }
        for (int i = 1; i < n; i++) for (int j = i; j > 0 && o[j - 1] > o[j]; j--) { double t = o[j]; o[j] = o[j - 1]; o[j - 1] = t; t = e[j]; e[j] = e[j - 1]; e[j - 1] = t; }
        if (n >= 4) {
            double d2 = (o[n - 1] + o[n - 2]) / 2 - (o[0] + o[1]) / 2;
            double se2 = sqrt(e[n - 1] * e[n - 1] + e[n - 2] * e[n - 2] + e[0] * e[0] + e[1] * e[1]) / 2;
            if (d2 + 3 * se2 < cf->min_gap_ms) { r->why = PC_WHY_KEEPCLEAR; r->early = 1; s->phase = PC_DONE; return 1; }
        }
    }
    r->outcome = PC_OUT_NONE; s->chosen = -1;
    return 0;
}

static ID_INLINE void pc_switched(pc_state *s, int64_t q)
{
    if (s->phase != PC_SWITCH) return;
    s->sw_q = q;
    s->res.switched = 1;
    s->phase = PC_VERIFY;
    s->npost = 0; s->npre = 0;
    double sd;

    if (!s->cfg.reply_grid && !pc__fit(s, s->nsnap, &sd)) return;
    double tsw = pc__ms(s, q);
    int n = 0;
    for (int i = s->nsnap - 1; i >= 0 && n < PC_MAX_WIN; i--) {
        double t = pc__ms(s, s->snap[i].q);
        if (t >= tsw) continue;
        if (t < tsw - s->cfg.pre_ms) break;
        if (s->cfg.reply_grid && !pc__snap_ok(s, i)) continue;
        s->tmp[n++] = pc__resid(s, i);
    }
    int kept;
    if (n >= 20) { s->pre_med = pc__trim_mean(s->tmp, n, &s->pre_se, &kept); s->npre = kept; s->res.n_pre_used = kept; }
}

static ID_INLINE void pc__verify(pc_state *s, int64_t now)
{
    pc_result *r = &s->res;
    int enough = s->npost >= s->cfg.verify_snaps;
    int64_t since = now - s->sw_q;
    int dead = !s->npost && since >= (int64_t)(s->cfg.settle_ms + s->cfg.nosnap_ms) * s->qpf / 1000;
    if (!enough && !dead && since < (int64_t)s->cfg.verify_max_ms * s->qpf / 1000) return;
    r->pre_n = s->npre; r->post_n = s->npost;
    if (s->npre < 20 || s->npost < s->cfg.verify_snaps / 2) { r->why = PC_WHY_VERIFY_NOSNAP; s->phase = PC_REVERT; return; }
    double a[PC_MAX_POST], se;
    int kept;
    memcpy(a, s->post, sizeof(double) * (size_t)s->npost);
    double mean = pc__trim_mean(a, s->npost, &se, &kept);
    r->verify_delta = mean - s->pre_med;
    r->verify_se = sqrt(se * se + s->pre_se * s->pre_se);

    double P = s->P * s->fb;
    r->k_ms = pc__wrapc(s->cand[s->chosen].abs_ms - r->verify_delta, P);
    r->k_se = sqrt(s->cand[s->chosen].se * s->cand[s->chosen].se + r->verify_se * r->verify_se);
    r->k_valid = 1;
    if (r->verify_delta <= -s->cfg.verify_gain_ms) { r->outcome = PC_OUT_VERIFIED; r->why = PC_WHY_VERIFY_OK; s->phase = PC_DONE; }
    else { r->why = PC_WHY_VERIFY_FAIL; s->phase = PC_REVERT; }
}

static ID_INLINE void pc_reverted(pc_state *s, int64_t q)
{
    (void)q;
    if (s->phase != PC_REVERT) return;
    s->res.switched = 0;
    s->res.outcome = PC_OUT_REVERTED;
    s->phase = PC_DONE;
}

static ID_INLINE int pc_poll(pc_state *s, int64_t now, int *idx)
{
    *idx = -1;
    switch (s->phase) {
    case PC_MEASURE: {
        const pc_config *cf = &s->cfg;
        int64_t ms = s->qpf / 1000;

        if (cf->seq && pc__ready(s, now) && (s->nrep != s->eval_nrep || !s->eval_ready)) {
            s->eval_nrep = s->nrep; s->eval_ready = 1;
            if (pc__seq_look(s)) return pc_poll(s, now, idx);
        }
        int stop_sending = s->quiet >= cf->quiet_sends || now - s->q0 >= (int64_t)cf->max_ms * ms || s->ncand == 0;
        if (!stop_sending) {

            int need = 0, nf = cf->first_n > 0 && cf->first_n < s->ncand ? cf->first_n : s->ncand;
            for (int c = 0; c < nf; c++) if (s->cand[c].got < cf->min_replies && s->cand[c].sent < cf->max_sends) { nf = -nf; break; }
            int lim = nf < 0 ? -nf : s->ncand;
            for (int c = 0; c < s->ncand; c++)
                if ((c < lim || (s->cand[c].flags & PC_C_CURRENT)) && s->cand[c].got < cf->target && s->cand[c].sent < cf->max_sends) need++;
            if (!need) stop_sending = 1;
            else if (now >= s->next_q) {
                for (int tries = 0; tries < 2; tries++) {
                    while (s->opos < s->norder) {
                        int c = s->order[s->opos++];
                        if ((c < lim || (s->cand[c].flags & PC_C_CURRENT)) && s->cand[c].got < cf->target && s->cand[c].sent < cf->max_sends) { *idx = c; s->end_q = 0; return PC_ACT_SEND; }
                    }
                    s->norder = 0; s->opos = 0;
                    for (int c = 0; c < s->ncand; c++) if (c < lim || (s->cand[c].flags & PC_C_CURRENT)) s->order[s->norder++] = c;
                    for (int i = s->norder - 1; i > 0; i--) { int j = (int)(pc__rand(s) % (uint32_t)(i + 1)), t = s->order[i]; s->order[i] = s->order[j]; s->order[j] = t; }
                }
            }
        }
        if (stop_sending) {

            if (!s->done_q) s->done_q = now;
            if (!s->end_q) s->end_q = now + (int64_t)(cf->reply_max_ms > cf->win_ms ? cf->reply_max_ms : cf->win_ms) * ms;
            if (now >= s->end_q) {
                if (cf->reply_grid && !pc__ready(s, now)) {
                    if (now - s->done_q < (int64_t)cf->wait_snaps_ms * ms) { s->wake_q = now + 50 * ms; return PC_ACT_WAIT; }
                    s->res.n_snaps = s->nsnap; s->res.n_replies = s->nrep;
                    s->res.outcome = PC_OUT_CANNOT; s->res.why = PC_WHY_NOTINGAME; s->phase = PC_DONE;
                    return PC_ACT_STOP;
                }
                pc_decide(s); return pc_poll(s, now, idx);
            }
            s->wake_q = s->end_q;
            return PC_ACT_WAIT;
        }
        s->wake_q = s->next_q;
        return PC_ACT_WAIT;
    }
    case PC_SWITCH: return PC_ACT_SWITCH;
    case PC_VERIFY:
        pc__verify(s, now);
        if (s->phase == PC_VERIFY) { s->wake_q = now + s->qpf / 20; return PC_ACT_WAIT; }
        return pc_poll(s, now, idx);
    case PC_REVERT: return PC_ACT_REVERT;
    case PC_DONE: return PC_ACT_STOP;
    default: return PC_ACT_STOP;
    }
}


#endif
