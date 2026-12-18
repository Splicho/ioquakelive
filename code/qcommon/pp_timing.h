// SPDX-License-Identifier: GPL-2.0-or-later
// Native adaptation of jcStani's PlusPlus frame grid and hand-off policy.
// No OS calls here. All timestamps are monotonic microseconds.
#ifndef PP_TIMING_H
#define PP_TIMING_H
#include <stdint.h>
#include <string.h>

enum { PP_STOCK, PP_GRID, PP_PACED, PP_JIT };
typedef struct {
    int fps, mode, remainder, lead, reserve;
    int64_t grid, start, deadline;
    unsigned work[512], tail[64], samples;
    unsigned skipped;
} ppClock_t;

static int PP_Percentile(const unsigned *bins, int count, unsigned n, unsigned pct) {
    int i;
    unsigned seen = 0;
    for (i = 0; i < count; ++i) {
        seen += bins[i];
        if (seen * 100 >= pct * n) return i + 1;
    }
    return count;
}

// The stock millisecond limiter cannot enforce a sub-millisecond cap.
static int PP_ResolveMode(int mode, int fps) {
    if (mode < PP_STOCK || mode > PP_JIT) mode = PP_STOCK;
    return mode == PP_STOCK && fps > 1000 ? PP_GRID : mode;
}

static int64_t PP_Begin(ppClock_t *c, int64_t now, int fps, int mode) {
    int interval, advance;
    if (fps <= 0 || fps > 8000 || mode <= PP_STOCK || mode > PP_JIT) {
        if (c->fps) memset(c, 0, sizeof(*c));
        return now;
    }
    interval = 1000000 / fps;
    if (fps != c->fps || mode != c->mode || now < c->start ||
        now - c->grid > 250000 + interval) {
        memset(c, 0, sizeof(*c));
        c->fps = fps;
        c->mode = mode;
        c->grid = now;
    } else {
        // Carry the fractional period. In particular, 720 and 1440 must not drift.
        advance = 1000000 + c->remainder;
        c->grid += advance / fps;
        c->remainder = advance % fps;
        if (mode == PP_JIT && c->lead && now >= c->grid) {
            // The grid denotes a handoff in late-input mode. Skip every
            // expired slot, retaining the fractional phase of the next one.
            int missed = (int)(((now - c->grid + 1) * fps - c->remainder + 999999) / 1000000);
            advance = missed * 1000000 + c->remainder;
            c->grid += advance / fps;
            c->remainder = advance % fps;
            c->skipped += missed;
        } else if (now > c->grid) {
            // Count complete periods from the current phase. A fractional
            // period can be one microsecond longer than the floor interval.
            unsigned missed = (unsigned)(((now - c->grid + 1) * fps - c->remainder - 1) / 1000000);
            if (mode != PP_PACED || missed) {
                c->skipped += missed;
                c->grid = now;
            }
        }
    }
    c->deadline = 0;
    if (mode == PP_JIT && c->lead) {
        c->deadline = c->grid;
        return c->grid - c->lead;
    }
    if (mode == PP_PACED && c->lead) c->deadline = c->grid + c->lead;
    return c->grid;
}

static void PP_Learn(ppClock_t *c, int work, int tail, unsigned percentile, int marginUs) {
    int target, wanted, limit;
    if (c->mode != PP_PACED && c->mode != PP_JIT) return;
    if (work < 0 || tail < 0) return;
    c->work[work >= 2048 ? 511 : work / 4]++;
    c->tail[tail >= 512 ? 63 : tail / 8]++;
    target = c->fps / 8;
    if (++c->samples < (unsigned)(target > 250 ? target : 250)) return;
    c->reserve = PP_Percentile(c->tail, 64, c->samples, 50) * 8 + 16;
    if (c->mode == PP_PACED) {
        percentile = c->fps > 1000 ? 99 : 95;
        marginUs = c->fps > 1000 ? 100 : 32;
    }
    wanted = PP_Percentile(c->work, 512, c->samples, percentile) * 4 + marginUs;
    // Rise immediately, fall gradually. Leave room for driver submission.
    if (wanted < c->lead) wanted += (c->lead - wanted) / 2;
    limit = 1000000 / c->fps - c->reserve;
    if (wanted > limit) wanted = limit;
    c->lead = wanted > 0 ? wanted : 0;
    memset(c->work, 0, sizeof(c->work));
    memset(c->tail, 0, sizeof(c->tail));
    c->samples = 0;
}
#endif
