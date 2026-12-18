// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Runs the native predicted-event, hit-sound and confirmation paths without
 * a game server, renderer, network, or audio device.
 *
 * cc -std=gnu11 -DARCH_STRING=\"test\" -DMISSIONPACK -ffunction-sections \
 *    -fdata-sections tests/pp_hits.c code/qcommon/q_math.c code/qcommon/q_shared.c \
 *    -Wl,--gc-sections -lm -o /tmp/pp_hits && /tmp/pp_hits
 */
#include "../code/cgame/cg_playerstate.c"
#include <assert.h>

cg_t cg;
cgs_t cgs;
centity_t cg_entities[MAX_GENTITIES];
vmCvar_t pp_hitMode, pp_hitVolume, pp_accuracy, pp_hideName;
vmCvar_t cg_killBeep, cg_hitBeep, cg_nopredict, s_killBeepVolume;
vmCvar_t cg_stackHitSounds, cg_stackHitSoundsTimeout;

static snapshot_t current, next;
static int target, blocked, lastSound, plays, loads, events, stale;
static int enumerations, catalog;
enum { NORMAL_PACK, NO_PACK, BIG_PACK };
static float gain;
static playerState_t *const player = &cg.predictedPlayerState;

void CG_Trace(trace_t *tr, const vec3_t start, const vec3_t mins, const vec3_t maxs,
              const vec3_t end, int self, int mask) {
    (void)start; (void)mins; (void)maxs; (void)end; (void)self;
    memset(tr, 0, sizeof(*tr));
    tr->entityNum = mask & CONTENTS_BODY ? target : ENTITYNUM_NONE;
    tr->fraction = blocked ? 0.5f : 1.0f;
}

void CG_CapsuleTrace(trace_t *tr, const vec3_t start, const vec3_t mins, const vec3_t maxs,
                     const vec3_t end, int self, int mask) {
    CG_Trace(tr, start, mins, maxs, end, self, mask);
}

int trap_FS_GetFileList(const char *path, const char *ext, char *buf, int size) {
    static const char files[] =
        "zed.wav\0Case-MIX_2.WAV\0beep.wav\0gone.wav\0invalid.wav\0ZED.wav\0"
        "../bad.wav\0sub/hidden.wav\0a\\xyz.wav\0dots..wav\0;cmd.wav\0.xyz.wav\0"
        "too_long_01234567890123456789012345678901234567890123456789.wav\0other.ogg\0.wav";
    int i, n = 0;
    assert(!strcmp(path, "pp/sounds") && !strcmp(ext, ".wav"));
    ++enumerations;
    if (catalog == NO_PACK) return 0;
    if (catalog == BIG_PACK) {
        for (i = BG_HIT_MAX_FILES + 5; i >= 0; --i) {
            int len = snprintf(buf, size, "s%04i.wav", i) + 1;
            assert(len > 0 && len < size);
            buf += len;
            size -= len;
            ++n;
        }
        return n;
    }
    assert((size_t)size >= sizeof(files));
    memcpy(buf, files, sizeof(files));
    for (i = 0; i < (int)sizeof(files); ++i)
        if (!files[i]) ++n;
    return n;
}

int trap_FS_FOpenFile(const char *name, fileHandle_t *f, fsMode_t mode) {
    assert(f && mode == FS_READ);
    *f = strcmp(name, "pp/sounds/gone.wav") ? 42 : 0;
    return *f ? 44144 : -1;
}
void trap_FS_FCloseFile(fileHandle_t f) { assert(f == 42); }

sfxHandle_t trap_S_RegisterSound(const char *path, qboolean compressed) {
    assert(!compressed);
    ++loads;
    for (int i = 0; i < ARRAY_LEN(bgPPTones); ++i)
        if (!strcmp(path, bgPPTones[i].path)) return 200 + i;
    if (!strcmp(path, "pp/sounds/beep.wav")) return 50;
    if (!strcmp(path, "pp/sounds/Case-MIX_2.WAV")) return 51;
    if (!strcmp(path, "pp/sounds/ZED.wav")) return 52;
    if (!strcmp(path, "pp/sounds/s1023.wav")) return 53;
    assert(!strcmp(path, "pp/sounds/invalid.wav"));
    return 0;
}

void trap_S_StartLocalSoundVolume(sfxHandle_t sound, int channel, float volume) {
    assert(channel == CHAN_LOCAL_SOUND && volume > 0.0f && volume <= 2.0f);
    lastSound = sound;
    gain = volume;
    ++plays;
}

void trap_S_StartLocalSound(sfxHandle_t sound, int channel) {
    trap_S_StartLocalSoundVolume(sound, channel, 1.0f);
}

qboolean CG_EventIsStale(void) { return stale; }
void CG_EntityEvent(centity_t *cent, vec3_t position) {
    (void)position;
    assert(cent == &cg.predictedPlayerEntity);
    ++events;
}

static void selectSound(int id) {
    cg_hitBeep.integer = id;
    ++cg_hitBeep.modificationCount;
}

static void start(int mode) {
    int set, tier;
    memset(&cg, 0, sizeof(cg));
    memset(&cgs, 0, sizeof(cgs));
    memset(&current, 0, sizeof(current));
    memset(&next, 0, sizeof(next));
    memset(cg_entities, 0, sizeof(cg_entities));
    cg.snap = &current;
    cg.nextSnap = &next;
    cg.clientNum = player->clientNum = next.ps.clientNum = 2;
    player->viewheight = 26;
    player->weapon = WP_LIGHTNING;
    player->commandTime = cg.time = 1000;
    for (tier = 0; tier < 4; ++tier) {
        cgs.media.hitSounds[tier] = 10 + tier;
        for (set = 0; set < 3; ++set)
            cgs.media.ospHitSounds[set][tier] = 100 + set * 10 + tier;
    }
    cgs.media.killBeepSounds[0] = 80;
    cg_entities[1].currentState.eType = ET_PLAYER;
    next.numEntities = 1;
    next.entities[0].eType = ET_PLAYER;
    next.entities[0].solid = (64 << 16) | (24 << 8) | 16;
    next.entities[0].number = 1;
    next.entities[0].pos.trBase[0] = 100;
    cg_hitBeep.integer = cg_killBeep.integer = 1;
    cg_nopredict.integer = 0;
    cg_stackHitSounds.integer = 0;
    cg_stackHitSoundsTimeout.integer = 500;
    s_killBeepVolume.value = 1;
    pp_hitMode.integer = mode;
    pp_accuracy.integer = 3;
    pp_hitVolume.value = 100;
    pp_hideName.integer = 1;
    catalog = NORMAL_PACK;
    enumerations = 0;
    plays = loads = events = stale = blocked = lastSound = 0;
    target = 1;
    CG_PPResetHits();
}

// Simulate speculative rendering from the newest interpolation snapshot.
static void snapshot(int time, int command) {
    current = next;
    next.serverTime = cg.physicsTime = time;
    next.ps.commandTime = command;
    CG_PPSnapshot(&next);
}

static void fire(void) {
    playerState_t old = *player;
    player->events[player->eventSequence++ & (MAX_PS_EVENTS - 1)] = EV_FIRE_WEAPON;
    CG_CheckPlayerstateEvents(player, &old);
}

static void confirm(int amount, int kill) {
    playerState_t old = *player;
    player->persistant[PERS_HITS] += amount;
    player->persistant[PERS_ATTACKEE_ARMOR] += kill;
    CG_CheckHitSounds(player, &old);
}

static void client(void) {
    start(2);
    selectSound(BG_HIT_FIRST);
    pp_hitVolume.value = 150;
    snapshot(1000, 950);
    assert(loads == 1 && !plays);
    fire();
    assert(plays == 1 && events == 1 && lastSound == 50 && gain == 1.5f);
    assert(CG_PPHideName() && !strcmp(CG_PPAccuracy(), "Client 100%   Server --"));
    PP_Shot(player, 0);
    assert(plays == 1 && fight.shots == 1);
    snapshot(1025, 1000);
    confirm(1, 0);
    assert(plays == 1 && !strcmp(CG_PPAccuracy(), "Client 100%   Server 100%"));
    cg.time = player->commandTime = 1050;
    fire();
    assert(plays == 2 && loads == 1 && gain == 1.5f);
    snapshot(1050, 1050);
    confirm(1, 1);
    assert(plays == 3 && lastSound == 80);
    cg.time += 500;
    assert(!CG_PPHideName());
    cg.time += 2501;
    player->weapon = WP_MACHINEGUN;
    fire();
    assert(CG_PPHideName() && !CG_PPAccuracy());
    confirm(1, 0);
    assert(plays == 4 && lastSound == 50 && fight.confirmed == 2);
}

static void exact(void) {
    int i;
    start(1);
    snapshot(975, 950);
    snapshot(1000, 975);
    // Generate clean observations and advance enough windows to calibrate.
    for (i = 0; i < 48; ++i) {
        cg.time = player->commandTime = 1000 + i * 50;
        fire();
        snapshot(cg.time + 25, cg.time);
        confirm(1, 0);
        snapshot(cg.time + 50, cg.time + 25);
    }
    assert(hc_gate(&ppCore) && plays == 48 && ppCore.tot.agree >= HC_CHECKMIN);
    target = ENTITYNUM_NONE;
    cg_hitBeep.integer = 7;
    // Visible trace misses but exact sees a player in the delayed pair.
    cg.time = player->commandTime = 3410;
    fire();
    assert(ppCore.pending == 1 && plays == 48);
    snapshot(3425, 3410);
    assert(ppCore.pending == 0 && plays == 49 && lastSound == 113);
    confirm(1, 0);
    assert(plays == 49);
    cg.time = player->commandTime = 3425;
    blocked = 1;
    target = 1;
    fire();
    assert(plays == 49);
    // A teleport makes interpolation ambiguous. Wait for the server.
    blocked = 0;
    cg.time = player->commandTime = 3430;
    fire();
    next.entities[0].eFlags = EF_TELEPORT_BIT;
    snapshot(3450, 3430);
    assert(plays == 49);
    confirm(1, 0);
    assert(plays == 50);
}

static void fallback(void) {
    start(2);
    snapshot(1000, 950);
    fire();
    snapshot(1025, 1000);
    // A false positive in one command window must not swallow the next
    // command's confirmation, even if only 50 ms have elapsed.
    cg.time = player->commandTime = 1050;
    target = ENTITYNUM_NONE;
    fire();
    snapshot(1050, 1050);
    confirm(1, 0);
    assert(plays == 2 && fight.confirmed == 1);
    confirm(1, 1);
    assert(plays == 3 && lastSound == 80);
    start(3);
    pp_accuracy.integer = 0;
    selectSound(1034);
    fire();
    assert(plays == 0 && loads == 0);
    confirm(1, 0);
    assert(plays == 1 && loads == 0 && lastSound == 110 && cg_hitBeep.integer == 1034);
    selectSound(1);
    confirm(1, 0);
    assert(plays == 2 && lastSound == 11);
    pp_hitVolume.value = 0;
    confirm(1, 0);
    assert(plays == 2);
    pp_hitMode.integer = 0;
    confirm(1, 0);
    assert(plays == 3 && lastSound == 11);
    start(1);
    cg.demoPlayback = qtrue;
    selectSound(BG_HIT_FIRST);
    fire();
    confirm(1, 0);
    assert(plays == 1 && lastSound == 50 && loads == 1);
}

static void filters(void) {
    start(2);
    player->persistant[PERS_TEAM] = TEAM_RED;
    cgs.clientinfo[2].team = cgs.clientinfo[1].team = TEAM_RED;
    fire();
    assert(!plays);
    cgs.clientinfo[1].team = TEAM_BLUE;
    cg_entities[1].currentState.eFlags = EF_DEAD;
    fire();
    assert(!plays);
    cg_entities[1].currentState.eFlags = 0;
    player->pm_flags = PMF_FOLLOW;
    fire();
    assert(!plays);
    player->pm_flags = 0;
    stale = 1;
    fire();
    assert(!plays);
    stale = 0;
    cg.realPredictedValid = qtrue;
    cg.realPredictedPlayerState = *player;
    cg.realPredictedPlayerState.eventSequence++;
    cg.realPredictedPlayerState.commandTime -= 2;
    player->weapon = WP_MACHINEGUN;
    fire();
    assert(plays == 1 && fight.command[fight.shots - 1] == 998);
}

static void accuracy(void) {
    start(2);
    snapshot(1000, 950);
    target = ENTITYNUM_NONE;
    fire();
    assert(!CG_PPAccuracy());
    target = 1;
    cg.time = player->commandTime = 1050;
    fire();
    snapshot(1075, 1050);
    confirm(1, 0);
    assert(!strcmp(CG_PPAccuracy(), "Client 100%   Server 100%"));
    target = ENTITYNUM_NONE;
    cg.time = player->commandTime = 1100;
    fire();
    assert(!strcmp(CG_PPAccuracy(), "Client 50%   Server 100%"));
    snapshot(1125, 1100);
    PP_EndFight();
    assert(!strcmp(CG_PPAccuracy(), "Client 50%   Server 50%"));
    target = 1;
    cg.time = player->commandTime = 1150;
    fire();
    assert(!strcmp(CG_PPAccuracy(), "Client 50%   Server 50%"));
    cg.time = player->commandTime = 1500;
    fire();
    assert(!strcmp(CG_PPAccuracy(), "Client 100%   Server --"));
    PP_EndFight();
    cg.time += 3001;
    assert(!CG_PPAccuracy());
}

// A predicted hit can be followed by both a playerstate increment and a
// damage event. They must not play the same hit again or stack it twice.
static void damageEvent(int damage) {
    entityState_t *e = &next.entities[1];
    next.numEntities = 2;
    e->number = 120;
    e->eType = ET_EVENTS + EV_DAMAGEPLUM;
    e->clientNum = 2;
    e->time = damage;
    e->generic1 = player->weapon;
}

static void builtInStyles(void) {
    // Index is cg_hitBeep. Zero means silence, 10..13 are the QL set,
    // 100..103 OSP, 110..113 QC and 120..123 QC-2.
    static const int lg[] = {0, 11, 10, 13, 100, 103, 110, 113, 120, 123, 120};
    static const int rg[] = {0, 11, 13, 10, 103, 100, 113, 110, 123, 120, 120};
    int mode, style, rail;
    for (mode = 1; mode <= 2; ++mode) {
        for (style = 0; style <= 10; ++style) {
            for (rail = 0; rail <= 1; ++rail) {
                int expected = rail ? rg[style] : lg[style];
                start(mode);
                cg_hitBeep.integer = style;
                player->weapon = rail ? WP_RAILGUN : WP_LIGHTNING;
                snapshot(1000, 950);
                fire();
                assert(plays == (expected != 0) && lastSound == expected);
                damageEvent(rail ? 80 : 6);
                snapshot(1025, 1000);
                confirm(1, 0);
                CG_OSP_HitBeepDamage(rail ? 80 : 6);
                assert(plays == (expected != 0) && lastSound == expected);
            }
        }
    }
}

static void stackedStyles(void) {
    int i;
    // At six damage per predicted hit the fifth, ninth and thirteenth
    // hits cross the three QC pitch boundaries.
    static const int expected[] = {110,110,110,110, 111,111,111,111, 112,112,112,112, 113};
    start(2);
    cg_hitBeep.integer = 6;
    cg_stackHitSounds.integer = 1;
    snapshot(1000, 950);
    for (i = 0; i < 13; ++i) {
        cg.time = player->commandTime = 1000 + i * 50;
        fire();
        assert(plays == i + 1 && lastSound == expected[i]);
        damageEvent(6);
        snapshot(cg.time + 25, cg.time);
        confirm(1, 0);
        CG_OSP_HitBeepDamage(6);
        assert(plays == i + 1);
    }
    cg.time = player->commandTime += cg_stackHitSoundsTimeout.integer;
    fire();
    assert(plays == 14 && lastSound == 110);
}

static void serverStyles(void) {
    int i;
    static const int boundary[] = {25, 26, 50, 51, 75, 76};
    static const int expected[] = {110, 111, 111, 112, 112, 113};
    start(3);
    pp_accuracy.integer = 0;
    cg_hitBeep.integer = 6;
    snapshot(1000, 950);
    fire();
    assert(!plays);
    // The actual server damage overrides the estimate and generic tier.
    damageEvent(52);
    snapshot(1025, 1000);
    confirm(1, 0);
    CG_OSP_HitBeepDamage(52);
    assert(plays == 1 && lastSound == 112);
    for (i = 0; i < 6; ++i) {
        start(3);
        cg_hitBeep.integer = 6;
        snapshot(1000, 950);
        damageEvent(boundary[i]);
        snapshot(1025, 1000);
        confirm(1, 0);
        assert(plays == 1 && lastSound == expected[i]);
    }
    // Some servers don't transmit damage plums. Use only the upper two
    // bits of generic1 and keep the chosen QC-2 pitch direction.
    for (i = 0; i < 4; ++i) {
        start(3);
        cg_hitBeep.integer = 9;
        snapshot(1000, 950);
        snapshot(1025, 1000);
        player->generic1 = (i << 6) | 63;
        confirm(1, 0);
        assert(plays == 1 && lastSound == 123 - i);
    }
}

static void damageSources(void) {
    int demo;
    // A repeated temporary entity is one event. An unrelated client's
    // damage is never a substitute for the local player's generic tier.
    start(3);
    cg_hitBeep.integer = 6;
    snapshot(1000, 950);
    damageEvent(52);
    snapshot(1025, 1000);
    confirm(1, 0);
    assert(plays == 1 && lastSound == 112);
    player->generic1 = 1 << 6;
    snapshot(1050, 1025);
    confirm(1, 0);
    assert(plays == 2 && lastSound == 111);
    damageEvent(80);
    next.entities[1].clientNum = 7;
    snapshot(1075, 1050);
    confirm(1, 0);
    assert(plays == 3 && lastSound == 111);
    // Reusing the same entity number after a gap is a new event.
    damageEvent(80);
    snapshot(1100, 1075);
    confirm(1, 0);
    assert(plays == 4 && lastSound == 113);
    // An unpredicted kill should play only the kill beep.
    snapshot(1125, 1100);
    confirm(1, 1);
    CG_OSP_HitBeepDamage(80);
    assert(plays == 5 && lastSound == 80);
    // Game and demo playback retain the original event-driven behavior.
    for (demo = 0; demo <= 1; ++demo) {
        start(demo ? 2 : 0);
        cg.demoPlayback = demo;
        cg.time = 2000;
        cg_hitBeep.integer = 6;
        snapshot(2000, 1950);
        fire();
        snapshot(2025, 2000);
        confirm(1, 0);
        assert(!plays);
        CG_OSP_HitBeepDamage(51);
        assert(plays == 1 && lastSound == 112);
        cg.time += 50;
        confirm(1, 1);
        CG_OSP_HitBeepDamage(51);
        assert(plays == 2 && lastSound == 80);
    }
}

static void library(void) {
    static bgHitLibrary_t lib;
    start(0);
    BG_LoadHitLibrary(&lib);
    assert(BG_HIT_FIRST == 11 && BG_HIT_MAX_FILES == 1024);
    assert(lib.count == 5);
    assert(!strcmp(lib.paths[0], "pp/sounds/beep.wav"));
    assert(!strcmp(lib.paths[1], "pp/sounds/Case-MIX_2.WAV"));
    assert(!strcmp(lib.paths[2], "pp/sounds/gone.wav"));
    assert(!strcmp(lib.paths[3], "pp/sounds/invalid.wav"));
    assert(!strcmp(lib.paths[4], "pp/sounds/ZED.wav"));
    catalog = BIG_PACK;
    BG_LoadHitLibrary(&lib);
    assert(lib.count == BG_HIT_MAX_FILES);
    assert(!strcmp(lib.paths[0], "pp/sounds/s0000.wav"));
    assert(!strcmp(lib.paths[1023], "pp/sounds/s1023.wav"));
    selectSound(1034);
    confirm(1, 0);
    assert(plays == 1 && lastSound == 53);
    // Initialization can run before the filesystem is ready. Only the
    // first real snapshot or hit should enumerate the pack.
    start(0);
    selectSound(11);
    catalog = NO_PACK;
    CG_PPResetHits();
    assert(!enumerations);
    catalog = NORMAL_PACK;
    snapshot(1000, 950);
    assert(enumerations == 1 && loads == 1 && !plays);
    confirm(1, 0);
    assert(plays == 1 && lastSound == 50);
    // Reloading a game with no pack must invalidate all previous handles.
    catalog = NO_PACK;
    CG_PPResetHits();
    snapshot(1025, 1000);
    confirm(1, 0);
    assert(plays == 2 && loads == 1 && enumerations == 2 && lastSound == 110);
    assert(cg_hitBeep.integer == 11);
    catalog = NORMAL_PACK;
    CG_PPResetHits();
    confirm(1, 0);
    assert(plays == 3 && lastSound == 50);
}

static void nativeStyles(void) {
    assert(BG_PP_HIT_FIRST == BG_HIT_FIRST + BG_HIT_MAX_FILES);
    for (int mode = 0; mode <= 3; ++mode) {
        start(mode);
        catalog = NO_PACK;
        pp_accuracy.integer = 0;
        pp_hitVolume.value = 125;
        for (int i = 0; i < ARRAY_LEN(bgPPTones); ++i) {
            int before = plays;
            cg.time = player->commandTime = 1000 + 50*i;
            selectSound(BG_PP_HIT_FIRST + i);
            snapshot(cg.time, cg.time - 25);
            fire();
            assert(plays == before + (mode == 1 || mode == 2));
            snapshot(cg.time + 25, cg.time);
            confirm(1, 0);
            assert(plays == before + 1 && lastSound == 200 + i && gain == 1.25f);
            assert(loads == i + 1 && !enumerations);
        }
        // Imported styles unavailable mid-game must sound once, including
        // when a predicted hit is confirmed by a later snapshot.
        selectSound(18);
        cg.time = player->commandTime += 50;
        int before = plays;
        fire();
        snapshot(cg.time + 25, cg.time);
        confirm(1, 0);
        assert(plays == before + 1 && lastSound == 110 && cg_hitBeep.integer == 18);
    }
}

static void continuousVolume(void) {
    // Long samples overlap at 50 ms intervals. Every dispatch must use
    // the full slider value, and live slider changes must take effect.
    static const int percent[] = {100, 100, 100, 100, 50, 50, 200, 200, 0, 100};
    int mode, i;
    for (mode = 0; mode <= 3; ++mode) {
        int expected = 0;
        start(mode);
        selectSound(BG_HIT_FIRST);
        snapshot(1000, 950);
        for (i = 0; i < (int)ARRAY_LEN(percent); ++i) {
            cg.time = player->commandTime = 1000 + i * 50;
            pp_hitVolume.value = percent[i];
            fire();
            snapshot(cg.time + 25, cg.time);
            confirm(1, 0);
            if (percent[i]) {
                ++expected;
                assert(lastSound == 50 && gain == percent[i] / 100.0f);
            }
            assert(plays == expected && loads == 1);
        }
    }
}

static void importedStyles(void) {
    int mode, i;
    for (mode = 0; mode <= 3; ++mode) {
        int early = mode == 1 || mode == 2;
        start(mode);
        pp_accuracy.integer = 0;
        pp_hitVolume.value = 150;
        selectSound(11);
        snapshot(1000, 950);
        assert(loads == 1 && !plays);
        fire();
        assert(plays == early);
        damageEvent(6);
        snapshot(1025, 1000);
        confirm(1, 0);
        CG_OSP_HitBeepDamage(6);
        assert(plays == 1 && lastSound == 50 && gain == 1.5f);
        assert(loads == 1 && enumerations == 1);
        cg.time = player->commandTime = 1050;
        // Simulate console changes in between snapshot refreshes.
        selectSound(12);
        fire();
        assert(plays == 1 + early);
        snapshot(1075, 1050);
        confirm(1, 0);
        assert(plays == 2 && lastSound == 51 && gain == 1.5f);
        assert(loads == 2 && enumerations == 1);
        selectSound(15);
        confirm(1, 0);
        assert(plays == 3 && lastSound == 52);
        confirm(1, 1);
        assert(plays == 4 && lastSound == 80);
        pp_hitVolume.value = 0;
        confirm(1, 0);
        assert(plays == 4);
        pp_hitVolume.value = 100;
        // Missing, unregistrable and out-of-range IDs use QC once each.
        for (i = 13; i <= 16; ++i) {
            if (i == 15) continue;
            selectSound(i);
            confirm(1, 0);
            CG_OSP_HitBeepDamage(55);
            assert(lastSound == 110 && cg_hitBeep.integer == i);
        }
        assert(plays == 7);
        selectSound(0);
        confirm(1, 0);
        assert(plays == 7);
        selectSound(6);
        cg.time = player->commandTime = 1100;
        fire();
        snapshot(1125, 1100);
        confirm(1, 0);
        CG_OSP_HitBeepDamage(6);
        assert(plays == 8 && lastSound == 110);
        selectSound(11);
        confirm(1, 0);
        assert(plays == 9 && lastSound == 50 && gain == 1.0f);
    }
}

int main(void) {
    client();
    exact();
    fallback();
    filters();
    accuracy();
    builtInStyles();
    stackedStyles();
    serverStyles();
    damageSources();
    library();
    nativeStyles();
    importedStyles();
    continuousVolume();
    puts("++ hit feedback: prediction, confirmations, filters, accuracy, stock, native and imported styles, ID switching, volume and stacking passed");
    return 0;
}
