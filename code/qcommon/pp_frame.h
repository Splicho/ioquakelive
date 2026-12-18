// SPDX-License-Identifier: GPL-2.0-or-later
// Private to common.c. State belongs to the main thread, even with r_smp.
#include "pp_timing.h"
#include "pp_stats.h"
static ppHistory_t ppHistory;
static ppClock_t ppClock;
static cvar_t *ppPacing, *ppPercentile, *ppMargin, *ppProfile, *ppDefer;
static struct {
    int64_t start, ready, handoff, previous;
    int active, measured, frames, worst, slow, work, hold, tail;
    int cap, drawFPS, spikes[8], numSpikes;
    int64_t elapsed;
    char text[128];
} pp;

static void PP_Init(void) {
    int savedMode = Cvar_VariableIntegerValue("pp_pacing");
    Cvar_Get("pp_frameStats", "", CVAR_ROM);
    Cvar_Get("pp_map", "0", CVAR_ARCHIVE);
    Cvar_Get("pp_wallColor", "0x909090FF", CVAR_ARCHIVE);
    Cvar_Get("pp_fog", "0", CVAR_ARCHIVE);
    Cvar_Get("pp_fogColor", "0x8C96A0FF", CVAR_ARCHIVE);
    Cvar_GetRange("pp_fogDensity", "30", "0", "100", CVAR_ARCHIVE);
    Cvar_Get("pp_meshCache", "0", CVAR_ARCHIVE);
    Cvar_Get("pp_simd", "0", CVAR_ARCHIVE);
    // Migrate retired profile values to Stock before range registration
    // can silently map them to the highest available mode, Late input.
    if (savedMode < PP_STOCK || savedMode > PP_JIT) Cvar_Set("pp_pacing", "0");
    ppPacing = Cvar_GetRange("pp_pacing", "0", "0", "3", CVAR_ARCHIVE);
    ppPercentile = Cvar_GetRange("pp_percentile", "95", "50", "100", CVAR_ARCHIVE);
    ppMargin = Cvar_GetRange("pp_marginUs", "32", "0", "500", CVAR_ARCHIVE);
    ppProfile = Cvar_Get("pp_profiler", "0", CVAR_ARCHIVE);
    ppDefer = Cvar_Get("pp_deferSteam", "0", CVAR_ARCHIVE);
}

static int64_t PP_Wait(int64_t target, int pumpNetwork) {
    int64_t now = Sys_Microseconds();
    while (now < target) {
        int64_t remain = target - now;
        if (remain > 1000100) break;
        if (pumpNetwork && remain > 1200 && com_sv_running->integer) {
            int ms = SV_SendQueuedPackets();
            if (ms > 0 && ms * 1000LL < remain) remain = ms * 1000LL;
        }
        if (pumpNetwork && remain > 2200 && !com_busyWait->integer)
            NET_Sleep((int)((remain - 1200) / 1000));
        else if (!com_busyWait->integer && remain > 650)
            Sys_SleepMicroseconds(remain - 400);
        now = Sys_Microseconds();
    }
    // NET_Sleep also dispatches input packets. Poll even on an expired
    // deadline. Never enter CL_PacketEvent from inside renderer submission.
    if (pumpNetwork) NET_Sleep(0);
    return now;
}

// Called just before the API present, or before queueing an SMP frame.
// A nested screen refresh must never wait on the same deadline twice.
void Com_PresentGate(void) {
    if (pp.active && !pp.ready) {
        pp.ready = Sys_Microseconds();
        pp.handoff = ppClock.deadline > pp.ready ? PP_Wait(ppClock.deadline, 0) : pp.ready;
    }
}

qboolean Com_PacingActive(void) {
    return ppClock.fps != 0;
}

// Cgame draws its own FPS counter. Only publish the extra fields requested.
static void PP_FormatStats(double ms, unsigned worst, int low1, int low01) {
    char lows[64] = "";
    if (pp.drawFPS >= 3 && ppHistory.filled >= 2)
        Com_sprintf(lows, sizeof(lows), "1%% low %i  0.1%% low %i", low1, low01);
    switch (pp.drawFPS) {
    case 2:
        Com_sprintf(pp.text, sizeof(pp.text), "%.3f ms", ms);
        break;
    case 3:
        Com_sprintf(pp.text, sizeof(pp.text), "%s", lows);
        break;
    case 4:
        Com_sprintf(pp.text, sizeof(pp.text), "%.3f ms  max %.3f ms%s%s",
                    ms, worst / 1000.0, lows[0] ? "  " : "", lows);
        break;
    default:
        pp.text[0] = 0;
    }
}

static void PP_Report(void) {
    int low1, low01;
    double ms = ppHistory.pending.elapsed / (1000.0 * ppHistory.pending.frames);
    unsigned worst = ppHistory.ring[(ppHistory.head + PP_WINDOWS - 1) % PP_WINDOWS].worst;
    if (ppHistory.pending.worst > worst) worst = ppHistory.pending.worst;
    PP_RollWindow(&ppHistory);
    low1 = PP_Low(&ppHistory, 10);
    low01 = PP_Low(&ppHistory, 1);
    if (pp.drawFPS >= 2) {
        PP_FormatStats(ms, worst, low1, low01);
        Cvar_Set("pp_frameStats", pp.text);
    }
    if (pp.elapsed < 1000000) return;
    if (ppProfile->integer) {
        fileHandle_t f = FS_FOpenFileAppendQuiet("plusplus.log");
        if (f) {
            FS_Printf(f, "t_ms=%d cap=%d mode=%d frames=%i avg_us=%i max_us=%d low1=%d low01=%d "
                      "work_us=%i wait_us=%i tail_us=%i lead_us=%i skipped=%u slow=%i\n",
                      com_frameTime, com_maxfps->integer, ppClock.mode, pp.frames, (int)(pp.elapsed / pp.frames),
                      pp.worst, low1, low01, pp.work / pp.frames, pp.hold / pp.frames, pp.tail / pp.frames,
                      ppClock.lead, ppClock.skipped, pp.slow);
            if (pp.numSpikes) {
                int i;
                FS_Printf(f, "slow_frames_us");
                for (i = 0; i < pp.numSpikes; ++i) FS_Printf(f, " %d", pp.spikes[i]);
                FS_Printf(f, "\n");
            }
            FS_FCloseFile(f);
        }
    }
    ppClock.skipped = 0;
    pp.work = pp.hold = pp.tail = pp.slow = pp.worst = pp.frames = 0;
    pp.elapsed = 0;
    pp.numSpikes = 0;
}

static void PP_End(void) {
    int work, tail, dt;
    int64_t gap;
    if (!pp.active || !pp.ready) return;
    pp.active = 0;
    work = (int)(pp.ready - pp.start);
    tail = (int)(Sys_Microseconds() - pp.handoff);
    PP_Learn(&ppClock, work, tail, ppPercentile->integer, ppMargin->integer);
    if (!pp.measured) return;
    gap = pp.previous ? pp.handoff - pp.previous : 0;
    pp.previous = pp.handoff;
    if (gap <= 0 || gap > 5000000) return;
    dt = (int)gap;
    PP_AddSample(&ppHistory, dt);
    pp.frames++;
    pp.elapsed += dt;
    pp.work += work;
    pp.tail += tail;
    pp.hold += (int)(pp.handoff - pp.ready);
    if (dt > pp.worst) pp.worst = dt;
    if (dt > (com_maxfps->integer ? 1500000 / com_maxfps->integer : 2000)) {
        pp.slow++;
        if (ppProfile->integer && pp.numSpikes < 8) pp.spikes[pp.numSpikes++] = dt;
    }
    if (ppHistory.pending.elapsed >= 500000) PP_Report();
}
