/*
===========================================================================
Copyright (C) 2026 OpenQL contributors

This file is part of OpenQL source code.

OpenQL source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenQL source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenQL source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// Shock waves: explosions and rail impacts bend the view for a moment.
//
// Each wave lives here, timed by cg.time so it follows timescale, pauses and
// slow motion in demos.  Every frame the ones still alive go to the renderer
// as RT_SHOCKWAVE refEntities carrying the ring's current radius, width and
// faded strength; the OpenGL2 renderer bends the image with them when
// r_shockwave is on, and the other renderers ignore them.

#include "cg_local.h"

#define MAX_CG_SHOCKWAVES 32

typedef struct {
    qboolean active;
    vec3_t origin;
    int startTime;
    int duration;
    int repeatUntil; // shockwavetest: start over until this time
    float pinned;    // shockwavetest: show at this point of its life, 0 to 1 (or < 0)
    float radius;    // final ring radius
    float width;
    float strength;
    int kind; // 0 ring, 1 heat shimmer
} cgShockwave_t;

static cgShockwave_t cg_waves[MAX_CG_SHOCKWAVES];

static vmCvar_t cg_shockwave;
static vmCvar_t cg_explosionShake;
static vmCvar_t cg_explosionShakeMode;
static qboolean cg_shockwaveRegistered;

// The camera shake of a close blast (cg_explosionShake).
static struct {
    int startTime;
    int duration;
    float amount; // degrees at the start
    float phase;
} cg_shake;

static void CG_ShockwaveRegister(void) {
    if (!cg_shockwaveRegistered) {
        trap_Cvar_Register(&cg_shockwave, "cg_shockwave", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_explosionShake, "cg_explosionShake", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_explosionShakeMode, "cg_explosionShakeMode", "2", CVAR_ARCHIVE);
        cg_shockwaveRegistered = qtrue;
    }
    trap_Cvar_Update(&cg_shockwave);
    trap_Cvar_Update(&cg_explosionShake);
    trap_Cvar_Update(&cg_explosionShakeMode);
}

/*
cg_explosionShake is the amount (degrees); cg_explosionShakeMode says where
it applies, like the other effects: 0 nowhere, 1 always, 2 only while a demo
plays.
*/
static qboolean CG_ExplosionShakeOn(void) {
    if (cg_explosionShake.value <= 0.0f) {
        return qfalse;
    }
    return (qboolean)(cg_explosionShakeMode.integer == 1 || (cg_explosionShakeMode.integer == 2 && cg.demoPlayback));
}

/*
A blast close to the view shakes it a little: up to cg_explosionShake
degrees right on top of it, nothing past 384 units, where
cg_explosionShakeMode allows it.  Independent of r_shockwave.
*/
static void CG_ShakeFromBlast(const vec3_t origin, float power) {
    float dist, f, amount;
    int age;

    if (!CG_ExplosionShakeOn()) {
        return;
    }
    dist = Distance(origin, cg.refdef.vieworg);
    if (dist >= 384.0f) {
        return;
    }
    f = 1.0f - dist / 384.0f;
    amount = cg_explosionShake.value * power * f * f;
    if (amount > 8.0f) {
        amount = 8.0f;
    }
    // A weaker blast does not cut a stronger shake short.
    age = cg.time - cg_shake.startTime;
    if (age >= 0 && age < cg_shake.duration &&
        cg_shake.amount * (1.0f - age / (float)cg_shake.duration) > amount) {
        return;
    }
    cg_shake.startTime = cg.time;
    cg_shake.duration = 280 + (int)(220.0f * f);
    cg_shake.amount = amount;
    cg_shake.phase = random() * 6.2832f;
}

/* Called while setting up the view, after every other camera offset. */
void CG_ShockwaveShakeView(vec3_t angles) {
    float t, a, w;
    int age;

    if (!cg_shake.duration || !CG_ExplosionShakeOn()) {
        return;
    }
    age = cg.time - cg_shake.startTime;
    if (age < 0 || age >= cg_shake.duration) {
        // Done, or a seek back in a demo.
        cg_shake.duration = 0;
        return;
    }
    t = age / (float)cg_shake.duration;
    a = cg_shake.amount * (1.0f - t) * (1.0f - t);
    w = age * 0.001f * 6.2832f; // radians per Hz
    angles[PITCH] += a * (float)sin(w * 23.0f + cg_shake.phase);
    angles[YAW] += a * 0.7f * (float)sin(w * 17.0f + cg_shake.phase * 1.7f);
    angles[ROLL] += a * 0.5f * (float)sin(w * 13.0f + cg_shake.phase * 2.3f);
}

/*
Whether a new wave would show at all: the game side switch, and the renderer
pass (r_shockwave 0 keeps the game from even tracking them).
*/
static qboolean CG_ShockwaveWanted(void) {
    int r;

    CG_ShockwaveRegister();
    if (!cg_shockwave.integer) {
        return qfalse;
    }
    r = (int)trap_Cvar_VariableValue("r_shockwave");
    return (qboolean)(r == 1 || (r == 2 && cg.demoPlayback));
}

/*
Whether a rail style should send its line of bent view (cg_railStyle 3 and
6): the same switches as the rail impact ring.
*/
qboolean CG_ShockwaveLineWanted(void) {
    return CG_ShockwaveWanted();
}

static cgShockwave_t* CG_AllocShockwave(void) {
    cgShockwave_t* oldest = &cg_waves[0];
    int i;

    for (i = 0; i < MAX_CG_SHOCKWAVES; i++) {
        if (!cg_waves[i].active) {
            return &cg_waves[i];
        }
        if (cg_waves[i].startTime < oldest->startTime) {
            oldest = &cg_waves[i];
        }
    }
    return oldest;
}

static void CG_SpawnShockwave(const vec3_t origin, float radius, float width, float strength, int duration, int kind) {
    cgShockwave_t* wave = CG_AllocShockwave();

    memset(wave, 0, sizeof(*wave));
    wave->active = qtrue;
    VectorCopy(origin, wave->origin);
    wave->startTime = cg.time;
    wave->duration = duration;
    wave->radius = radius;
    wave->width = width;
    wave->strength = strength;
    wave->kind = kind;
    wave->pinned = -1.0f;
}

/*
A weapon hit something at origin; dir is the surface normal (or zero).
Big rings for splash weapons, a small one for the rail, a faint shimmer for
plasma.  cg_shockwave 2 drops the shimmer and keeps the rings.
*/
void CG_ShockwaveImpact(int weapon, const vec3_t origin, const vec3_t dir) {
    vec3_t centre;

    CG_ShockwaveRegister();
    if (weapon == WP_ROCKET_LAUNCHER || weapon == WP_GRENADE_LAUNCHER || weapon == WP_PROX_LAUNCHER) {
        CG_ShakeFromBlast(origin, 1.0f);
    } else if (weapon == WP_BFG) {
        CG_ShakeFromBlast(origin, 1.2f);
    }

    if (!CG_ShockwaveWanted()) {
        return;
    }

    // The blast sits a little off the surface it hit.
    VectorMA(origin, 8.0f, dir, centre);

    switch (weapon) {
        case WP_ROCKET_LAUNCHER:
            CG_SpawnShockwave(centre, 150.0f, 26.0f, 1.0f, 330, 0);
            break;
        case WP_GRENADE_LAUNCHER:
        case WP_PROX_LAUNCHER:
            CG_SpawnShockwave(centre, 170.0f, 30.0f, 1.0f, 360, 0);
            break;
        case WP_BFG:
            CG_SpawnShockwave(centre, 200.0f, 34.0f, 1.0f, 400, 0);
            break;
        case WP_RAILGUN:
            CG_SpawnShockwave(centre, 44.0f, 10.0f, 0.7f, 220, 0);
            break;
        case WP_PLASMAGUN:
            // The plasma styles 3..7 pop with their own lens.
            if (cg_shockwave.integer != 2 && CG_PlasmaStyle() < 0) {
                CG_SpawnShockwave(centre, 30.0f, 10.0f, 0.6f, 280, 1);
            }
            break;
        default:
            break;
    }
}

static float CG_Smooth01(float x) {
    if (x <= 0.0f) {
        return 0.0f;
    }
    if (x >= 1.0f) {
        return 1.0f;
    }
    return x * x * (3.0f - 2.0f * x);
}

void CG_AddShockwaves(void) {
    refEntity_t re;
    cgShockwave_t* wave;
    int i, age;
    float t, radius, width, strength;

    CG_ShockwaveRegister();

    for (i = 0, wave = cg_waves; i < MAX_CG_SHOCKWAVES; i++, wave++) {
        if (!wave->active) {
            continue;
        }

        age = cg.time - wave->startTime;
        if (wave->pinned >= 0.0f) {
            // A still for tuning: lives until the next shockwavetest.
            age = (int)(wave->pinned * (wave->duration - 1));
        } else if (age >= wave->duration && wave->repeatUntil > cg.time) {
            wave->startTime += wave->duration * (age / wave->duration);
            age = cg.time - wave->startTime;
        }
        // Gone, or not born yet after a seek back in a demo.
        if (age < 0 || age >= wave->duration || !cg_shockwave.integer) {
            wave->active = qfalse;
            continue;
        }

        t = age / (float)wave->duration;

        if (wave->kind == 0) {
            // Born round the fireball, fast at first, then coasting; thicker
            // and weaker as it spreads.
            radius = wave->radius * (0.3f + 0.7f * (1.0f - (1.0f - t) * (1.0f - t)));
            width = wave->width * (0.6f + 0.6f * t);
            strength = wave->strength * (1.0f - t) * sqrt(1.0f - t) * CG_Smooth01(t * 12.0f);
        } else {
            radius = wave->radius * (0.7f + 0.3f * t);
            width = wave->width;
            strength = wave->strength * (1.0f - t) * CG_Smooth01(t * 6.0f);
        }

        if (strength <= 0.0f) {
            continue;
        }

        memset(&re, 0, sizeof(re));
        re.reType = RT_SHOCKWAVE;
        VectorCopy(wave->origin, re.origin);
        VectorCopy(wave->origin, re.oldorigin);
        re.radius = radius;
        re.width = width;
        re.shaderTexCoord[0] = strength;
        re.frame = wave->kind;
        trap_R_AddRefEntityToScene(&re);
    }
}

/*
shockwavetest [count] [seconds] [distance] [kind] [phase]

Spawns count waves in a row in front of the view, each a rocket blast
(kind 0, or 1 for the plasma shimmer, 2 for the rail ring) that starts over
until seconds have passed.  A rocket blast (not pinned) also shakes the view
once, as cg_explosionShake and cg_explosionShakeMode allow.  With phase (0 to 1) they hold still at that
point of their life instead, even in a frozen demo, until the next
shockwavetest.  For tuning and for timing the renderer pass with
r_shockwaveProfile.  Needs a demo or sv_cheats 1.
*/
void CG_ShockwaveTest_f(void) {
    vec3_t forward, right, origin;
    int count, i, seconds, kind;
    float dist, spread, phase;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("shockwavetest needs a demo or sv_cheats 1\n");
        return;
    }
    count = trap_Argc() > 1 ? atoi(CG_Argv(1)) : 1;
    seconds = trap_Argc() > 2 ? atoi(CG_Argv(2)) : 0;
    dist = trap_Argc() > 3 ? atof(CG_Argv(3)) : 400.0f;
    kind = trap_Argc() > 4 ? atoi(CG_Argv(4)) : 0;
    phase = trap_Argc() > 5 ? atof(CG_Argv(5)) : -1.0f;

    // A blast shakes the view as a real one would (cg_explosionShake and
    // its mode), once, even without the renderer's waves.
    if (kind == 0 && phase < 0.0f) {
        CG_ShockwaveRegister();
        AngleVectors(cg.refdefViewAngles, forward, NULL, NULL);
        VectorMA(cg.refdef.vieworg, dist < 64.0f ? 64.0f : dist, forward, origin);
        CG_ShakeFromBlast(origin, 1.0f);
    }
    if (!CG_ShockwaveWanted()) {
        CG_Printf("shockwavetest: set r_shockwave 1 (and cg_shockwave 1) first\n");
        return;
    }

    for (i = 0; i < MAX_CG_SHOCKWAVES; i++) {
        if (cg_waves[i].pinned >= 0.0f) {
            cg_waves[i].active = qfalse;
        }
    }
    count = count < 1 ? 1 : (count > MAX_CG_SHOCKWAVES ? MAX_CG_SHOCKWAVES : count);
    if (dist < 64.0f) {
        dist = 64.0f;
    }

    AngleVectors(cg.refdefViewAngles, forward, right, NULL);
    spread = count > 1 ? dist * 0.9f / (count - 1) : 0.0f;

    for (i = 0; i < count; i++) {
        VectorMA(cg.refdef.vieworg, dist, forward, origin);
        VectorMA(origin, (i - (count - 1) * 0.5f) * spread, right, origin);

        if (kind == 1) {
            CG_SpawnShockwave(origin, 30.0f, 10.0f, 0.6f, 280, 1);
        } else if (kind == 2) {
            CG_SpawnShockwave(origin, 44.0f, 10.0f, 0.7f, 220, 0);
        } else {
            CG_SpawnShockwave(origin, 150.0f, 26.0f, 1.0f, 330, 0);
        }
    }

    // Mark the waves just spawned to start over until the time is up, or
    // to hold still.
    for (i = 0; i < MAX_CG_SHOCKWAVES; i++) {
        if (cg_waves[i].active && cg_waves[i].startTime == cg.time) {
            if (phase >= 0.0f) {
                cg_waves[i].pinned = phase > 1.0f ? 1.0f : phase;
            } else if (seconds > 0) {
                cg_waves[i].repeatUntil = cg.time + seconds * 1000;
            }
        }
    }
}
