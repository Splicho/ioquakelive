// SPDX-License-Identifier: GPL-2.0-or-later
// Unit-test both callers of the frame wait without a real clock or socket.
// cc -DARCH_STRING='"test"' -O2 -ffunction-sections -fdata-sections
//    tests/pp_wait.c -Wl,--gc-sections -o pp_wait
#include "../code/qcommon/q_shared.h"
#include "../code/qcommon/qcommon.h"
#include <assert.h>
#include <stdio.h>
static cvar_t server, busy;
cvar_t *com_sv_running = &server, *com_busyWait = &busy, *com_maxfps;
static int64_t us;
static int received, sleeps, queued;
int64_t Sys_Microseconds(void) { return us++; }
qboolean Sys_SleepMicroseconds(int64_t dt) { us += dt; return qtrue; }
void NET_Sleep(int ms) {
    assert(ms >= 0);
    if (ms == 0) ++received;
    else ++sleeps;
    us += ms * 1000;
}
int SV_SendQueuedPackets(void) { ++queued; return 2; }
#define Com_sprintf snprintf
#include "../code/qcommon/pp_frame.h"
#undef Com_sprintf

static void checkDisplayModes(void) {
    static const char *expected[] = {
        "", "", "0.500 ms", "1% low 1710  0.1% low 1310",
        "0.500 ms  max 1.200 ms  1% low 1710  0.1% low 1310"
    };
    ppHistory.filled = 1;
    pp.drawFPS = 3;
    PP_FormatStats(0.5, 1200, 1710, 1310);
    assert(!pp.text[0]);
    ppHistory.filled = 2;
    for (pp.drawFPS = 0; pp.drawFPS < 5; pp.drawFPS++) {
        PP_FormatStats(0.5, 1200, 1710, 1310);
        assert(!strcmp(pp.text, expected[pp.drawFPS]));
    }
}

int main(void) {
    int n;
    checkDisplayModes();
    for (n = 0; n < 2; ++n) {
        busy.integer = n;
        received = sleeps = queued = 0;
        us = 10;
        PP_Wait(8, 1);
        assert(received == 1);
        PP_Wait(500, 1);
        assert(received == 2 && us >= 500);
        PP_Wait(12000, 1);
        assert(received == 3 && us >= 12000 && (!!sleeps == !n));
        server.integer = 1;
        pp.ready = 0;
        pp.active = 1;
        ppClock.deadline = us + 9000;
        queued = sleeps = 0;
        Com_PresentGate();
        assert(pp.handoff >= ppClock.deadline && !queued && !sleeps && received == 3);
        Com_PresentGate();
        assert(us == pp.handoff + 1);
        // The learned hold starts at the scheduled tick.
        pp.ready = 0;
        PP_Begin(&ppClock, 250, 2000, PP_ResolveMode(PP_PACED, 2000));
        for (int i = 0; i < 250; ++i) PP_Learn(&ppClock, 96, 23, 95, 32);
        us = PP_Begin(&ppClock, 750, 2000, PP_PACED) + 50;
        Com_PresentGate();
        assert(pp.handoff == 950 && !queued && received == 3);
        pp.ready = 0;
        us = 1600;
        Com_PresentGate();
        assert(pp.handoff == us - 1 && !queued && received == 3);
        memset(&ppClock, 0, sizeof(ppClock));
        server.integer = 0;
    }
    puts("PASS: cg_drawFPS modes, packet poll before input, none during present, late deadlines, busy and sleep");
    return 0;
}
