// SPDX-License-Identifier: GPL-2.0-or-later
// Twenty half-second windows as in jcStani's ++. Keep the actual duration
// in each bucket, so a stable cap and a single very long frame are exact.
#ifndef PP_STATS_H
#define PP_STATS_H
#include <stdint.h>
#include <string.h>
#define PP_WINDOWS 20
#define PP_BINS 3201
typedef struct {
    unsigned count[PP_BINS], us[PP_BINS], frames, worst, elapsed;
} ppWindow_t;
typedef struct {
    ppWindow_t pending, ring[PP_WINDOWS];
    unsigned count[PP_BINS], frames, head, filled;
    int64_t us[PP_BINS];
} ppHistory_t;

static void PP_AddSample(ppHistory_t *h, unsigned dt) {
    ppWindow_t *w = &h->pending;
    unsigned b = dt < 4000 ? dt / 2 : dt < 54000 ? 2000 + (dt - 4000) / 50 :
                 dt < 254000 ? 3000 + (dt - 54000) / 1000 : PP_BINS - 1;
    w->count[b]++;
    w->us[b] += dt;
    w->frames++;
    w->elapsed += dt;
    if (dt > w->worst) w->worst = dt;
}

static void PP_RollWindow(ppHistory_t *h) {
    ppWindow_t *out = &h->ring[h->head];
    unsigned i;
    for (i = 0; i < PP_BINS; i++) {
        h->count[i] += h->pending.count[i] - out->count[i];
        h->us[i] += (int64_t)h->pending.us[i] - out->us[i];
    }
    h->frames += h->pending.frames - out->frames;
    *out = h->pending;
    memset(&h->pending, 0, sizeof(h->pending));
    if (h->filled < PP_WINDOWS) h->filled++;
    h->head = (h->head + 1) % PP_WINDOWS;
}

static int PP_Low(const ppHistory_t *h, int permille) {
    unsigned want = (h->frames * permille + 500) / 1000, n;
    int i;
    int64_t sum = 0;
    if (!want) want = 1;
    n = want;
    for (i = PP_BINS - 1; i >= 0 && n; --i) {
        unsigned take = h->count[i];
        if (!take) continue;
        if (take > n) take = n;
        sum += (h->us[i] * take + h->count[i] / 2) / h->count[i];
        n -= take;
    }
    return !n && sum ? (int)((1000000LL * want + sum / 2) / sum) : 0;
}
#endif
