// SPDX-License-Identifier: GPL-2.0-or-later
#include "../code/qcommon/pp_timing.h"
#include <assert.h>
#include <stdio.h>
static void lateStarts(void) {
    ppClock_t c = {0};
    int mode;
    int64_t due;
    for (mode = PP_GRID; mode <= PP_JIT; ++mode) {
        assert(PP_Begin(&c, 0, 2000, mode) == 0);
        if (mode == PP_JIT) {
            c.lead = 150;
            due = PP_Begin(&c, 999, 2000, mode);
            assert(due == 850 && c.deadline == 1000 && c.skipped == 1);
            due = PP_Begin(&c, 1500, 2000, mode);
            assert(due == 1850 && c.deadline == 2000 && c.skipped == 2);
        } else {
            int late = mode == PP_PACED ? 1499 : 999;
            assert(PP_Begin(&c, late, 2000, mode) == late);
            assert(PP_Begin(&c, late + 25, 2000, mode) == late + 500);
        }
    }
    // A stall at a fractional cap must keep handoffs on the original grid.
    PP_Begin(&c, 0, 720, PP_JIT);
    c.lead = 500;
    due = PP_Begin(&c, 50000, 720, PP_JIT);
    assert(c.skipped == 36 && c.deadline == 37000000 / 720);
    assert(due == c.deadline - c.lead);
}

static int learnedLead(int mode, int fps, int pct, int margin) {
    ppClock_t c = {0};
    int i;
    for (i = 0; i < 250; ++i) {
        PP_Begin(&c, i * 1000000LL / fps, fps, mode);
        assert(!c.deadline);
        PP_Learn(&c, i < 235 ? 100 : (i < 249 ? 200 : 300), 23, pct, margin);
    }
    PP_Begin(&c, 249000000LL / fps + 20, fps, mode);
    assert(c.reserve == 40 && c.deadline && c.lead <= 1000000 / fps - c.reserve);
    return c.lead;
}

static void modesAndBudgets(void) {
    ppClock_t c = {0}, d = {0};
    int i;
    for (i = -1; i <= 6; ++i) {
        int mode = i >= PP_STOCK && i <= PP_JIT ? i : PP_STOCK;
        assert(PP_ResolveMode(i, 720) == mode);
        assert(PP_ResolveMode(i, 1000) == mode);
        assert(PP_ResolveMode(i, 1001) == (mode ? mode : PP_GRID));
        assert(PP_ResolveMode(i, 8000) == (mode ? mode : PP_GRID));
    }
    assert(learnedLead(PP_JIT, 2000, 50, 0) == 104);
    assert(learnedLead(PP_JIT, 2000, 95, 32) == 236);
    assert(learnedLead(PP_JIT, 2000, 100, 10) == 314);
    assert(learnedLead(PP_JIT, 2000, 100, 500) == 460);
    // JIT knobs must not change the regular pacing policy.
    assert(learnedLead(PP_PACED, 1000, 100, 500) == 236);
    assert(learnedLead(PP_PACED, 2000, 50, 0) == 304);

    // At 8,000 fps the driver can eat the whole 125 us interval.
    PP_Begin(&c, 0, 8000, PP_PACED);
    for (i = 0; i < 1000; ++i) PP_Learn(&c, 100, 130, 95, 32);
    assert(c.reserve >= 125 && !c.lead);
    PP_Begin(&c, 125, 8000, PP_PACED);
    assert(!c.deadline);
    for (i = 0; i < 1000; ++i) PP_Learn(&c, 100, 23, 95, 32);
    PP_Begin(&c, 250, 8000, PP_PACED);
    assert(c.lead == 85 && c.deadline == 335);

    // At 720 fps the first two start times are 1388 and 2777 us.
    PP_Begin(&c, 0, 720, PP_PACED);
    d = c;
    assert(PP_Begin(&c, 2776, 720, PP_PACED) == 1388 && !c.skipped);
    assert(PP_Begin(&d, 2777, 720, PP_PACED) == 2777 && d.skipped == 1);
}

int main(void) {
    const int caps[] = { 60, 125, 240, 333, 720, 999, 1000, 1440, 2000, 4000, 8000 };
    ppClock_t c = {0};
    unsigned k;
    int i, j;
    int64_t now = 1234567890123LL, origin, due;
    lateStarts();
    modesAndBudgets();
    for (k = 0; k < sizeof(caps)/sizeof(*caps); ++k) {
        int cap = caps[k];
        origin = now;
        for (i = 0; i <= 10 * cap; ++i) {
            due = PP_Begin(&c, now, cap, PP_PACED);
            assert(due == origin + ((int64_t)i * 1000000) / cap);
            c.start = due;
            assert(!c.deadline || c.deadline < due + 1000000/cap);
            PP_Learn(&c, i % 97 ? 200 : 320, 25, 95, 32);
            now = due + 80;
        }
        assert(!c.skipped && c.lead > 0);
        now += 43021;
        due = PP_Begin(&c, now, cap, PP_PACED);
        assert(c.skipped && due <= now + 1 && now - due < 1000000/cap + 1);
        assert(PP_Begin(&c, now, 0, 0) == now && !c.deadline && !c.fps);
    }
    for (j = PP_GRID; j <= PP_JIT; ++j) {
        for (i = 0; i < 2000; ++i) {
            due = PP_Begin(&c, now, 2000, j);
            c.start = due;
            PP_Learn(&c, 230, 23, 95, 32);
            now = due + 280;
        }
        if (j == PP_PACED || j == PP_JIT) assert(c.deadline > due && c.deadline - due <= 460);
        else assert(!c.deadline);
    }
    assert(PP_Begin(&c, now - 10000, 2000, PP_JIT) == now - 10000);
    assert(PP_Begin(&c, now, 2000, 6) == now && !c.fps && !c.deadline);
    puts("PASS: fractional caps, deadlines, mode migration, JIT tuning, work and swap budgets, stalls, resets");
    return 0;
}
