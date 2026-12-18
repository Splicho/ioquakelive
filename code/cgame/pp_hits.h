// SPDX-License-Identifier: GPL-2.0-or-later
// Native snapshot / predicted-event adapter for the PlusPlus hit estimator.
// Nothing in this file changes damage, aim, commands or server state.
#include "pp_hitcore.h"
#include "../game/bg_hitlibrary.h"
#include "../game/bg_ppmedia.h"

static hcCore ppCore;
static bgHitLibrary_t ppHitLibrary;
static struct {
    int shots, localHits, confirmed, lastShot, lastFire, mode;
    int lastSequence, haveSequence, client, spawn;
    int command[HC_SHOTS];
    int ended, endTime, finalClient, finalServer;
    int libraryLoaded, sampleId, sampleVersion;
    sfxHandle_t sample;
    unsigned int plumFrame, plumSeen[MAX_GENTITIES];
    struct { int time, damage; } plums[2];
} fight;

static int PP_Wall(void *unused, const double a[3], const double b[3], int self) {
    vec3_t from, to;
    trace_t tr;
    int i;
    (void)unused;
    for (i = 0; i < 3; i++) { from[i] = (float)a[i]; to[i] = (float)b[i]; }
    CG_Trace(&tr, from, vec3_origin, vec3_origin, to, self, MASK_SHOT & ~CONTENTS_BODY);
    return tr.startsolid || tr.fraction < 1.0f;
}

void CG_PPResetHits(void) {
    hc_init(&ppCore, PP_Wall, NULL);
    memset(&fight, 0, sizeof(fight));
    fight.mode = pp_hitMode.integer;
    fight.sampleVersion = -1;
    cg_ospKillHitTime = -1;
    cg_ospLastHitTime = cg_ospStackedDamage = 0;
}

static void PP_LoadSample(void) {
    const char *path;
    int index;
    if (fight.sampleVersion == cg_hitBeep.modificationCount && fight.sampleId == cg_hitBeep.integer) return;
    fight.sampleVersion = cg_hitBeep.modificationCount;
    fight.sampleId = cg_hitBeep.integer;
    fight.sample = 0;
    if (fight.sampleId < BG_HIT_FIRST) return;
    if (fight.sampleId > BG_PP_HIT_LAST) return;
    if (fight.sampleId >= BG_PP_HIT_FIRST) {
        path = bgPPTones[fight.sampleId - BG_PP_HIT_FIRST].path;
    } else {
        // Only inspect optional files when selected. A cgame restart
        // invalidates both the visible catalog and the cached handle.
        index = fight.sampleId - BG_HIT_FIRST;
        if (index >= BG_HIT_MAX_FILES) return;
        if (!fight.libraryLoaded) {
            BG_LoadHitLibrary(&ppHitLibrary);
            fight.libraryLoaded = 1;
        }
        if (index >= ppHitLibrary.count) return;
        path = ppHitLibrary.paths[index];
    }
    if (BG_PPFileSize(path) <= 44) return;
    fight.sample = trap_S_RegisterSound(path, qfalse);
}

static void PP_Beep(int tier, int damage) {
    sfxHandle_t sound;
    float volume = pp_hitVolume.value * 0.01f;
    if (volume <= 0) return;
    PP_LoadSample();
    // Use the selected gain for every hit, including rapid successive hits.
    // Keep the saved ID across server transitions. Never substitute a stale
    // handle. Style 0 and an intentionally silent valid WAV remain silent.
    if (cg_hitBeep.integer >= BG_HIT_FIRST)
        sound = fight.sample ? fight.sample : CG_BuiltinHitBeep(BG_PP_HIT_FALLBACK, tier, damage);
    else
        sound = CG_BuiltinHitBeep(cg_hitBeep.integer, tier, damage);
    if (sound) trap_S_StartLocalSoundVolume(sound, CHAN_LOCAL_SOUND, volume);
}

static void PP_Verdict(const hcShot *shot, int hit) {
    int heard = hit && (pp_hitMode.integer == 1 || pp_hitMode.integer == 2);
    // ++ starts a fight at the first hit. Approaching a fight while
    // holding fire should not dilute the accuracy of that fight.
    if (hit && (!fight.ended || shot->now - fight.endTime >= 300)) {
        if (!fight.shots) {
            fight.command[0] = shot->S;
            fight.shots = 1;
            fight.ended = 0;
        }
        ++fight.localHits;
    }
    if (heard) {
        // Estimate only the pitch. The server has not reported damage yet.
        int damage = shot->weapon == WP_RAILGUN ? 80 : 6;
        if (cg.predictedPlayerState.powerups[PW_QUAD] > cg.time &&
            cgs.quadDamageFactor > 1 && cgs.quadDamageFactor <= 100)
            damage *= cgs.quadDamageFactor;
        PP_Beep((damage >= 25) + (damage >= 50) + (damage >= 75), damage);
    }
    hc_beeped(&ppCore, shot->id, heard);
}

static void PP_Drain(void) {
    hcEvent event;
    while (hc_event(&ppCore, &event)) {
        hcShot *s = hc_find(&ppCore, event.id);
        if (s && !s->owned && event.st == 'd' && pp_hitMode.integer == 1)
            PP_Verdict(s, event.pred == 1);
    }
}

static qboolean PP_Tracking(void) {
    return pp_hitMode.integer == 1 || pp_hitMode.integer == 2 || pp_accuracy.integer;
}

// A temporary damage event can remain visible for several snapshots. Record
// only its first appearance, keyed by the current or interpolation snapshot.
// This lets an unpredicted hit use its actual damage before event playback.
static void PP_ReadDamage(const snapshot_t *snap) {
    unsigned int slot = ++fight.plumFrame & 1;
    int i;
    fight.plums[slot].time = snap->serverTime;
    fight.plums[slot].damage = 0;
    for (i = 0; i < snap->numEntities; ++i) {
        const entityState_t *e = &snap->entities[i];
        if (e->eType != ET_EVENTS + EV_DAMAGEPLUM || e->clientNum != snap->ps.clientNum ||
            e->time <= 0 || (unsigned)e->number >= MAX_GENTITIES) continue;
        if (!fight.plumSeen[e->number] || fight.plumSeen[e->number] + 1 != fight.plumFrame)
            fight.plums[slot].damage += MIN(76, e->time);
        fight.plumSeen[e->number] = fight.plumFrame;
    }
}

static int PP_ConfirmedDamage(const snapshot_t *snap, int tier) {
    static const int estimates[] = {6, 30, 55, 80};
    int i;
    for (i = 0; snap && i < 2; ++i)
        if (fight.plums[i].time == snap->serverTime && fight.plums[i].damage)
            return fight.plums[i].damage;
    // Servers can disable damage plums. Preserve the reported pitch tier.
    return estimates[tier];
}

void CG_PPSnapshot(const snapshot_t *snap) {
    hcSnap *frame;
    int i;
    if (fight.mode != pp_hitMode.integer ||
        (hc_newest(&ppCore) && (snap->serverTime < hc_newest(&ppCore)->t ||
         snap->ps.clientNum != fight.client || snap->ps.commandTime < ppCore.lastCt)))
        CG_PPResetHits();
    PP_LoadSample();
    if (cg.demoPlayback) return;
    if (pp_hitMode.integer && ((cg_hitBeep.integer >= 4 && cg_hitBeep.integer <= 9) ||
        (cg_hitBeep.integer >= BG_HIT_FIRST && !fight.sample)))
        PP_ReadDamage(snap);
    if (!PP_Tracking() || snap->ps.clientNum != cg.clientNum || (snap->ps.pm_flags & PMF_FOLLOW)) return;
    if (fight.spawn != snap->ps.persistant[PERS_SPAWN_COUNT]) fight.haveSequence = 0;
    fight.client = snap->ps.clientNum;
    fight.spawn = snap->ps.persistant[PERS_SPAWN_COUNT];
    frame = hc_snap_begin(&ppCore, snap->serverTime, snap->ps.commandTime);
    if (!frame) return;
    for (i = 0; i < snap->numEntities; ++i) {
        const entityState_t *e = &snap->entities[i];
        const float *p = e->pos.trBase;
        int body;
        if (e->eType != ET_PLAYER || e->number < 0 || e->number == snap->ps.clientNum ||
            e->solid == SOLID_BMODEL) continue;
        body = e->number >= HC_PL || (e->eFlags & EF_DEAD);
        if (!(fabs(p[0]) < 1e6 && fabs(p[1]) < 1e6 && fabs(p[2]) < 1e6)) {
            if (!body && e->solid) hc_snap_unknown(frame, e->number);
        } else if (body) {
            hc_snap_body(frame, p);
        } else if (e->solid) {
            hc_snap_player(frame, e->number, p, ((e->solid >> 16) & 255) - 32,
                           0, (e->eFlags & EF_TELEPORT_BIT) != 0);
        }
    }
    hc_snap_end(&ppCore, 0, cg.time);
    PP_Drain();
}

static void PP_Shot(const playerState_t *ps, int sequence) {
    team_t team = (team_t)ps->persistant[PERS_TEAM];
    int self = ps->clientNum, weapon, id, i, hit;
    double o[3], dir[3], org[3], pitch, yaw, range;
    unsigned long long skip = 0;
    trace_t trace;
    vec3_t from, end, forward;
    hcShot *s;
    if (self != cg.clientNum || self < 0 || self >= MAX_CLIENTS || cg.demoPlayback ||
        ps->pm_flags & PMF_FOLLOW) return;
    if (fight.mode != pp_hitMode.integer || cg.time < fight.lastFire) CG_PPResetHits();
    // Movement can replay an already dispatched event after a correction.
    // The wire sequence is 16 bits and can wrap during a long match.
    if (fight.haveSequence && sequence <= fight.lastSequence && fight.lastSequence - sequence < 32768)
        return;
    fight.haveSequence = 1;
    fight.lastSequence = sequence;
    fight.lastFire = cg.time;
    if (!PP_Tracking() || cg_nopredict.integer) return;
    // Prediction may have advanced the camera with an unsent mouse sample.
    // The event belongs to the last committed command, never that sample.
    if (ps == &cg.predictedPlayerState && cg.realPredictedValid &&
        cg.realPredictedPlayerState.eventSequence == ps->eventSequence)
        ps = &cg.realPredictedPlayerState;
    weapon = ps->weapon;
    if (weapon != WP_LIGHTNING && weapon != WP_RAILGUN) return;
    if (cg.time - fight.lastShot > 3000) fight.shots = fight.localHits = fight.confirmed = 0;
    if (team == TEAM_RED || team == TEAM_BLUE) {
        if (cgs.clientinfo[self].team != team) return;
        for (i = 0; i < MAX_CLIENTS && i < HC_PL; ++i)
            if (cgs.clientinfo[i].team == team) skip |= 1ULL << i;
    }
    fight.lastShot = cg.time;
    if (fight.shots) fight.command[fight.shots++ % HC_SHOTS] = ps->commandTime;
    range = weapon == WP_LIGHTNING ? HC_LG_RANGE : HC_RG_RANGE;
    pitch = DEG2RAD(ps->viewangles[PITCH]);
    yaw = DEG2RAD(ps->viewangles[YAW]);
    VectorCopy(ps->origin, org);
    hc_muzzle(org, ps->viewheight, cos(pitch), sin(pitch), cos(yaw), sin(yaw), o, dir);
    hc_shot(&ppCore, ps->commandTime, weapon, o, dir, range, self, skip, cg.time, &id);
    s = hc_find(&ppCore, id);
    if (!s) return;
    VectorCopy(ps->origin, from);
    from[2] += ps->viewheight;
    AngleVectors(ps->viewangles, forward, NULL, NULL);
    VectorMA(from, (float)range + 14.0f, forward, end);
    if (cgs.playerCylinders) CG_CapsuleTrace(&trace, from, vec3_origin, vec3_origin, end, self, MASK_SHOT);
    else CG_Trace(&trace, from, vec3_origin, vec3_origin, end, self, MASK_SHOT);
    i = trace.entityNum;
    hit = i >= 0 && i < MAX_CLIENTS && i < HC_PL && i != self && !(skip & (1ULL << i)) &&
          cg_entities[i].currentState.eType == ET_PLAYER && !(cg_entities[i].currentState.eFlags & EF_DEAD);
    hc_old(&ppCore, id, hit);
    // Use the visible trace during calibration. After the self-check opens,
    // Exact can defer a decision until a clean snapshot pair is available.
    if (pp_hitMode.integer != 1 || !hc_gate(&ppCore)) PP_Verdict(s, hit);
    else if (s->st == 'i') PP_Verdict(s, s->pred == 1);
}

static qboolean PP_Confirmed(const playerState_t *ps, int count, qboolean kill) {
    int silent = 0, heard, missed;
    const snapshot_t *base = cg.snap;
    if (cg.demoPlayback || (!pp_hitMode.integer && !pp_accuracy.integer)) return qfalse;
    if (fight.mode != pp_hitMode.integer) CG_PPResetHits();
    if (cg.nextSnap && cg.physicsTime == cg.nextSnap->serverTime && !cg_nopredict.integer)
        base = cg.nextSnap;
    if (PP_Tracking() && ps->clientNum == cg.clientNum && !(ps->pm_flags & PMF_FOLLOW)) {
        // Use the snapshot that actually supplied the prediction, including
        // the future interpolation snapshot. A timestamp-only FIFO can
        // accidentally silence a different shot or the next weapon.
        hc_rise(&ppCore, base ? base->ps.commandTime : ps->commandTime, count,
                cg.time, &silent, &heard, &missed);
        PP_Drain();
        if (fight.shots && cg.time - fight.lastShot <= 3000 &&
            (silent || heard || ps->weapon == WP_LIGHTNING || ps->weapon == WP_RAILGUN)) {
            fight.confirmed = MIN(fight.shots, fight.confirmed + count);
            if (heard && pp_hitMode.integer == 1)
                fight.localHits = MIN(fight.shots, fight.localHits + heard);
        }
    }
    if (!pp_hitMode.integer) return qfalse;
    if (!kill && silent < count) {
        int tier = (ps->generic1 >> 6) & 3;
        PP_Beep(tier, PP_ConfirmedDamage(base, tier));
    }
    return qtrue;
}

qboolean CG_PPHideName(void) {
    return pp_hideName.integer && fight.haveSequence && cg.time >= fight.lastFire && cg.time - fight.lastFire < 500;
}

static int PP_Percent(int hits, int shots) {
    return shots ? (int)((100LL * MIN(hits, shots) + shots / 2) / shots) : -1;
}

static int PP_ServerPercent(void) {
    int ack, sent;
    // Exclude commands still in flight from the server-side denominator.
    ack = ppCore.lastCt;
    sent = fight.shots;
    while (sent > 0 && fight.shots - sent < HC_SHOTS && fight.command[(sent - 1) % HC_SHOTS] > ack)
        --sent;
    sent = MAX(sent, fight.confirmed);
    return PP_Percent(fight.confirmed, sent);
}

static void PP_EndFight(void) {
    if (fight.shots && cg.time >= fight.lastShot && cg.time - fight.lastShot <= 3000) {
        fight.finalClient = PP_Percent(fight.localHits, fight.shots);
        fight.finalServer = PP_ServerPercent();
        fight.ended = 1;
        fight.endTime = cg.time;
    }
    fight.shots = fight.localHits = fight.confirmed = 0;
}

const char *CG_PPAccuracy(void) {
    int client, server;
    if (!pp_accuracy.integer) return NULL;
    if (fight.shots && cg.time >= fight.lastShot && cg.time - fight.lastShot <= 3000) {
        client = PP_Percent(fight.localHits, fight.shots);
        server = PP_ServerPercent();
    } else if (fight.ended && cg.time >= fight.endTime && cg.time - fight.endTime <= 3000) {
        client = fight.finalClient;
        server = fight.finalServer;
    } else {
        return NULL;
    }
    if (pp_accuracy.integer == 1) return va("Client %i%%", client);
    if (server < 0) return pp_accuracy.integer == 2 ? "Server --" : va("Client %i%%   Server --", client);
    if (pp_accuracy.integer == 2) return va("Server %i%%", server);
    return va("Client %i%%   Server %i%%", client, server);
}
