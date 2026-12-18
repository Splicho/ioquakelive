// SPDX-License-Identifier: GPL-2.0-or-later
// cc -DARCH_STRING='"test"' -Icode/SDL3/include -O1 -ffunction-sections
//    -fdata-sections tests/pp_pause.c -Wl,--gc-sections -lm -o pp_pause
#include "../code/client/cl_main.c"
#include <assert.h>
#include <stdio.h>

static cvar_t server, serverPaused, clientPaused, timeout;
cvar_t *com_sv_running = &server, *sv_paused = &serverPaused, *cl_paused = &clientPaused;

static void expectTimeout(void) {
    cl.timeoutcount = 0;
    for (int i = 0; i < 5; ++i) assert(!CL_ConnectionTimedOut());
    assert(CL_ConnectionTimedOut());
}

int main(void) {
    cl_timeout = &timeout;
    timeout.value = 40;
    clc.state = CA_ACTIVE;
    clc.netchan.remoteAddress.type = NA_LOOPBACK;
    server.integer = serverPaused.integer = clientPaused.integer = 1;
    for (cls.realtime = 1; cls.realtime <= 41000; ++cls.realtime) {
        assert(!CL_ConnectionTimedOut());
        // The reconnect check runs before the next timeout check.
        assert(cls.realtime - clc.lastPacketTime < CL_RECONNECT_SILENCE);
    }
    clientPaused.integer = serverPaused.integer = 0;
    // At 2000 FPS the old six-check threshold elapsed in 3 ms. Wait 16 ms
    // without a snapshot, then inject one to reset the silence clock.
    for (int frame = 1; frame <= 32; ++frame) {
        cls.realtime = 41000 + frame / 2;
        assert(!CL_ConnectionTimedOut() && !cl.timeoutcount);
    }
    clc.lastPacketTime = cls.realtime;
    cls.realtime += 40000;
    assert(!CL_ConnectionTimedOut());
    ++cls.realtime;
    // sv_paused can remain set, and cl_paused.modified waits for a snapshot.
    serverPaused.integer = clientPaused.modified = 1;
    expectTimeout();
    clientPaused.integer = 1;
    serverPaused.integer = 0;
    expectTimeout();
    serverPaused.integer = 1;
    server.integer = 0;
    expectTimeout();
    server.integer = 1;
    clc.netchan.remoteAddress.type = NA_IP;
    expectTimeout();
    clc.lastPacketTime = cls.realtime;
    assert(!CL_ConnectionTimedOut() && !cl.timeoutcount);
    cls.realtime += 41000;
    clc.demoplaying = qtrue;
    assert(!CL_ConnectionTimedOut() && !cl.timeoutcount);
    puts("PASS local pause, 2000 FPS resume, reconnect clock, genuine stalls, remote timeout and demo");
}
