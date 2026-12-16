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

// Lightning gun beam styles past the Quake Live ones (FX-45).
//
//   cg_lightningStyle 15  Arc Storm    white hot core, fractal arcs that fork
//                                      and jump to nearby walls, sparks
//   cg_lightningStyle 16  Plasma Jet   a ray marched liquid stream, heat haze,
//                                      glowing droplets splashing at the hit
//   cg_lightningStyle 17  Tesla Helix  two arcs twisting round the core, the
//                                      air keeps glowing where the beam swept
//   cg_lightningStyle 18  Ion Beam     hard core, energy packets running to
//                                      the target, muzzle rings, streaks
//   cg_lightningStyle 19  Stepped Leader  a hair thin channel: a stepped
//                                      leader crawls down it, then a return
//                                      stroke flashes it, ~11 times a second
//   cg_lightningStyle 20  Lumen Beam   a thin beam whose pulses light the
//                                      walls, floor and players along it, with
//                                      the light it scatters in the air
//   cg_lightningStyle 21  Neon Filament  a neon filament with pulses running
//                                      down it and faint chromatic fringes
//
// Everything is drawn by the renderer's energy beam pass (RT_BEAMFX,
// tr_beamfx.c in renderergl2) when r_beamFxCaps says it is there; anywhere
// else these styles draw the classic Quake Live shaft.
//
// Demos replay the same beam: every random choice is a hash of the entity
// and the game time cut in LFX_TICK ms steps, never rand().  Arcs are
// re-seeded every step, sparks are spawned per step.  Sparks move with the
// frame time once spawned (they bounce off the world), so they match a
// replay closely but not to the bit.
//
// The beam must never hide what it hits: the cores stay thin, the shooter's
// own beam calms down around the crosshair (in the renderer) and its arcs
// close in on it towards the target, and the hit feedback is the usual one.

#include "cg_local.h"

#define LFX_FIRST_STYLE 15
#define LFX_TICK 30        // ms between re-seeds
#define LFX_MAX_SPARKS 384
#define LFX_ARC_LEVELS 5   // 32 stretches a full length arc
#define LFX_HISTORY 8      // Tesla afterimage: beam positions kept
#define LFX_GLOW_TIME 200  // ms the swept air keeps glowing

enum {
    LFX_ARCSTORM,
    LFX_PLASMAJET,
    LFX_TESLA,
    LFX_ION,
    LFX_LEADER,
    LFX_LUMEN,
    LFX_NEON,
    LFX_NUM_STYLES
};

#define SPARK_BOUNCE 1   // bounces off the world
#define SPARK_STICK 2    // sticks where it lands and fades there (splatter)
#define SPARK_FLOAT 4    // no gravity, no traces (crackle in the air)

typedef struct {
    int start, life;
    int stuck;           // game time it landed (SPARK_STICK), 0 in flight
    int flags;
    vec3_t pos, vel;
    vec3_t hot, cold;    // colour when born, when dying
    float radius, intensity, gravity;
} lfxSpark_t;

typedef struct {
    int tick;            // the step the jumps below were traced for
    int spawnTick;       // the last step sparks were spawned for
    int numJumps;
    float jumpT[2];
    vec3_t jumpEnd[2];
    // Tesla: where the beam was, one entry a step
    int histTick[LFX_HISTORY];
    vec3_t histStart[LFX_HISTORY];
    vec3_t histEnd[LFX_HISTORY];
} lfxClient_t;

static lfxSpark_t lfxSparks[LFX_MAX_SPARKS];
static lfxClient_t lfxClients[MAX_GENTITIES > 1024 ? 1024 : MAX_GENTITIES];
static int lfxSimTime;
static int lfxCapsFrame = -1;
static qboolean lfxCaps;
static int lfxStatSegs, lfxStatBeams;

/* ---- random numbers from game time --------------------------------------------------------------- */

static unsigned int LFX_Hash(unsigned int a, unsigned int b, unsigned int c) {
    unsigned int h = a * 0x8DA6B343u ^ b * 0xD8163841u ^ (c + 1) * 0xCB1AB31Fu;

    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

typedef struct {
    unsigned int s;
} lfxRng_t;

static void LFX_Seed(lfxRng_t* r, int ent, int tick, int salt) {
    r->s = LFX_Hash((unsigned int)ent, (unsigned int)tick, (unsigned int)salt) | 1u;
}

static float LFX_Rand(lfxRng_t* r) {
    r->s ^= r->s << 13;
    r->s ^= r->s >> 17;
    r->s ^= r->s << 5;
    return (r->s & 0xFFFFFF) / 16777216.0f;
}

static float LFX_Crand(lfxRng_t* r) {
    return LFX_Rand(r) * 2.0f - 1.0f;
}

static void LFX_RandDir(lfxRng_t* r, vec3_t out) {
    do {
        out[0] = LFX_Crand(r);
        out[1] = LFX_Crand(r);
        out[2] = LFX_Crand(r);
    } while (DotProduct(out, out) > 1.0f || DotProduct(out, out) < 0.01f);
    VectorNormalize(out);
}

/* ---- what the renderer gets --------------------------------------------------------------------- */

static qboolean LFX_RendererHasIt(void) {
    if (lfxCapsFrame != cg.clientFrame) {
        lfxCapsFrame = cg.clientFrame;
        lfxCaps = trap_Cvar_VariableValue("r_beamFxCaps") > 0.0f;
    }
    return lfxCaps;
}

/*
Which of the new styles cg_lightningStyle asks for, or -1 for a classic one
(and for the new ones when the renderer cannot draw them: they fall back to
the Quake Live shaft).
*/
int CG_LightningFxStyle(void) {
    int s = cg_lightningStyle.integer - LFX_FIRST_STYLE;

    if (s < 0 || s >= LFX_NUM_STYLES || !LFX_RendererHasIt()) {
        return -1;
    }
    return s;
}

static void LFX_Seg(const vec3_t a, const vec3_t b, float radius, int kind, const vec3_t color, float intensity,
                    float along, int flags, float p0, float p1, float p2, int seed) {
    refEntity_t re;

    if (intensity <= 0.002f) {
        return;
    }
    memset(&re, 0, sizeof(re));
    re.reType = RT_BEAMFX;
    VectorCopy(a, re.origin);
    VectorCopy(b, re.oldorigin);
    re.radius = radius;
    re.frame = kind;
    VectorCopy(color, re.axis[0]);
    re.axis[1][0] = p0;
    re.axis[1][1] = p1;
    re.axis[1][2] = p2;
    re.axis[2][0] = intensity;
    re.axis[2][1] = along;
    re.axis[2][2] = (float)flags;
    re.shaderTime = cg.time * 0.001f;
    re.skinNum = seed;
    trap_R_AddRefEntityToScene(&re);
    lfxStatSegs++;
}

static void LFX_Dot(const vec3_t p, float radius, const vec3_t color, float intensity, int flags) {
    LFX_Seg(p, p, radius, BEAMFX_LINE, color, intensity, 0.0f, flags, 0, 0, 0, 0);
}

static void LFX_Polyline(vec3_t* pts, int n, float radius, const vec3_t color, float intensity, int flags,
                         qboolean taperEnds, float soft) {
    float along = 0.0f;
    int i;

    for (i = 0; i < n - 1; i++) {
        float k = 1.0f;

        if (taperEnds) {
            float f = (i + 0.5f) / (n - 1);
            k = sin(M_PI * f);
            k = 0.25f + 0.75f * k;
        }
        LFX_Seg(pts[i], pts[i + 1], radius, BEAMFX_LINE, color, intensity * k, along, flags, soft, 0, 0, i);
        along += Distance(pts[i], pts[i + 1]);
    }
}

/* ---- arcs ---------------------------------------------------------------------------------------- */

/*
A jagged arc from a to b by midpoint displacement: 2^levels stretches.
amp is how far the first midpoint may stray; each level halves and a bit.
closeIn > 0 pulls the arc back onto the line near b (towards the target of
the shooter's own beam).
*/
static int LFX_Arc(vec3_t* out, const vec3_t a, const vec3_t b, int levels, float amp, float closeIn, float ramp,
                   lfxRng_t* r) {
    int n = 1 << levels;
    int step, i;
    vec3_t d, rnd;
    float len = Distance(a, b);

    VectorCopy(a, out[0]);
    VectorCopy(b, out[n]);
    for (step = n / 2; step >= 1; step /= 2) {
        for (i = step; i < n; i += 2 * step) {
            float k = amp;

            VectorAdd(out[i - step], out[i + step], out[i]);
            VectorScale(out[i], 0.5f, out[i]);
            VectorSubtract(out[i + step], out[i - step], d);
            VectorNormalize(d);
            LFX_RandDir(r, rnd);
            // keep only the part across the stretch
            VectorMA(rnd, -DotProduct(rnd, d), d, rnd);
            if (closeIn > 0.0f) {
                float t = (float)i / n;
                float c = t < 0.65f ? 1.0f : 1.0f - closeIn * (t - 0.65f) / 0.35f;
                k *= MAX(c, 0.08f);
            }
            if (ramp > 0.0f) {
                // out of the muzzle the arcs grow from nothing
                k *= MIN((float)i / n * len / ramp, 1.0f);
            }
            VectorMA(out[i], k * (0.35f + 0.65f * LFX_Rand(r)), rnd, out[i]);
        }
        amp *= 0.55f;
    }
    return n + 1;
}

/* ---- sparks -------------------------------------------------------------------------------------- */

static lfxSpark_t* LFX_NewSpark(void) {
    lfxSpark_t* oldest = &lfxSparks[0];
    int i;

    for (i = 0; i < LFX_MAX_SPARKS; i++) {
        lfxSpark_t* s = &lfxSparks[i];

        if (!s->life || cg.time - s->start >= s->life) {
            return s;
        }
        if (s->start < oldest->start) {
            oldest = s;
        }
    }
    return oldest;
}

static void LFX_Spark(const vec3_t pos, const vec3_t vel, int life, int flags, const vec3_t hot, const vec3_t cold,
                      float radius, float intensity, float gravity, int start) {
    lfxSpark_t* s = LFX_NewSpark();

    memset(s, 0, sizeof(*s));
    s->start = start;
    s->life = MAX(life, 1);
    s->flags = flags;
    VectorCopy(pos, s->pos);
    VectorCopy(vel, s->vel);
    VectorCopy(hot, s->hot);
    VectorCopy(cold, s->cold);
    s->radius = radius;
    s->intensity = intensity;
    s->gravity = gravity;
}

/*
Moves and draws the sparks; once a frame, after the entities.
*/
void CG_LightningFxFrame(void) {
    float dt;
    int i, live = 0;

    if (cg.time < lfxSimTime) {
        // the demo went back: what flew then is gone
        memset(lfxSparks, 0, sizeof(lfxSparks));
        for (i = 0; i < (int)ARRAY_LEN(lfxClients); i++) {
            lfxClients[i].tick = lfxClients[i].spawnTick = 0;
            memset(lfxClients[i].histTick, 0, sizeof(lfxClients[i].histTick));
        }
    }
    dt = (cg.time - lfxSimTime) * 0.001f;
    if (dt < 0.0f || dt > 0.1f) {
        dt = dt < 0.0f ? 0.0f : 0.1f;
    }
    lfxSimTime = cg.time;

    for (i = 0; i < LFX_MAX_SPARKS; i++) {
        lfxSpark_t* s = &lfxSparks[i];
        float age, f, k;
        vec3_t color, tail;
        int flags = 0;

        if (!s->life) {
            continue;
        }
        age = (float)(cg.time - s->start);
        if (age >= s->life || age < 0.0f) {
            if (age >= s->life) {
                s->life = 0;
            }
            continue;
        }
        live++;
        f = age / s->life;

        if (s->stuck) {
            // splatter: a glowing stain that cools and fades
            float sa = (cg.time - s->stuck) / (float)MAX(s->start + s->life - s->stuck, 1);

            VectorScale(s->cold, 1.0f - sa, color);
            LFX_Dot(s->pos, s->radius * 1.8f, color, s->intensity * (1.0f - sa) * 0.8f, flags);
            continue;
        }

        if (dt > 0.0f) {
            vec3_t next;

            if (!(s->flags & SPARK_FLOAT)) {
                s->vel[2] -= s->gravity * dt;
            }
            VectorMA(s->pos, dt, s->vel, next);
            if (!(s->flags & SPARK_FLOAT)) {
                trace_t tr;

                trap_CM_BoxTrace(&tr, s->pos, next, NULL, NULL, 0, MASK_SOLID);
                if (tr.fraction < 1.0f && !tr.startsolid) {
                    if (s->flags & SPARK_STICK) {
                        VectorMA(tr.endpos, 0.6f, tr.plane.normal, s->pos);
                        VectorClear(s->vel);
                        s->stuck = cg.time;
                        continue;
                    }
                    if (s->flags & SPARK_BOUNCE) {
                        float d = DotProduct(s->vel, tr.plane.normal);

                        VectorMA(s->vel, -2.0f * d, tr.plane.normal, s->vel);
                        VectorScale(s->vel, 0.45f, s->vel);
                        VectorMA(tr.endpos, 0.3f, tr.plane.normal, next);
                    } else {
                        s->life = 0;
                        continue;
                    }
                }
            }
            VectorCopy(next, s->pos);
        }

        // cools from its hot colour to its cold one, a streak for its speed
        k = 1.0f - f;
        // sparks flying at the lens would be bars across the view
        k *= Com_Clamp(0.0f, 1.0f, (Distance(s->pos, cg.refdef.vieworg) - 24.0f) / 96.0f);
        color[0] = s->hot[0] + (s->cold[0] - s->hot[0]) * f;
        color[1] = s->hot[1] + (s->cold[1] - s->hot[1]) * f;
        color[2] = s->hot[2] + (s->cold[2] - s->hot[2]) * f;
        VectorMA(s->pos, -0.014f, s->vel, tail);
        if (Distance(tail, s->pos) < 0.5f) {
            LFX_Dot(s->pos, s->radius, color, s->intensity * k, flags);
        } else {
            LFX_Seg(tail, s->pos, s->radius, BEAMFX_LINE, color, s->intensity * sqrt(k), 0.0f, flags, 0, 0, 0, i);
        }
    }

    if (cg_lightningFxStats.integer && lfxStatBeams) {
        CG_Printf("lightningfx: demo %.0f t %d, %d beams, %d segments, %d sparks\n", trap_Cvar_VariableValue("cl_demoPos"), cg.time, lfxStatBeams, lfxStatSegs, live);
    }
    lfxStatSegs = lfxStatBeams = 0;
}

/* ---- the styles ---------------------------------------------------------------------------------- */

typedef struct {
    int ent, tick, style;
    qboolean own, hit, cheap;
    float opacity, len;
    vec3_t start, end, dir, right, up, normal;
    lfxClient_t* cl;
} lfxBeam_t;

static int LFX_OwnFlags(const lfxBeam_t* b) {
    return (b->own ? BEAMFXF_OWN : 0) | (b->cheap ? BEAMFXF_CHEAP : 0);
}

/*
Ticks between the last spawn and now (at most a few: a long hitch or a
jump in the demo must not spray a burst).
*/
static int LFX_SpawnTicks(lfxBeam_t* b, int* first) {
    int from = b->cl->spawnTick;

    if (from <= 0 || from > b->tick || b->tick - from > 4) {
        from = b->tick - 1;
    }
    *first = from + 1;
    b->cl->spawnTick = b->tick;
    return b->tick - from;
}

static void LFX_ImpactSparks(lfxBeam_t* b, int perTick, const vec3_t hot, const vec3_t cold, float speed, int life,
                             int flags, float radius, float gravity, int salt) {
    int first, n, t, i;

    if (!b->hit) {
        return;
    }
    n = LFX_SpawnTicks(b, &first);
    for (t = first; t < first + n; t++) {
        lfxRng_t r;

        LFX_Seed(&r, b->ent, t, salt);
        for (i = 0; i < perTick; i++) {
            vec3_t vel, rnd;
            float v = speed * (0.5f + LFX_Rand(&r));

            // off the surface, mostly away from the shooter
            LFX_RandDir(&r, rnd);
            VectorMA(rnd, 1.2f, b->normal, vel);
            VectorMA(vel, -0.6f, b->dir, vel);
            VectorNormalize(vel);
            VectorScale(vel, v, vel);
            LFX_Spark(b->end, vel, (int)(life * (0.6f + 0.8f * LFX_Rand(&r))), flags, hot, cold,
                      radius * (0.7f + 0.6f * LFX_Rand(&r)), 1.0f, gravity, t * LFX_TICK);
        }
    }
}

static void LFX_ArcStorm(lfxBeam_t* b) {
    static const vec3_t coreColor = {0.2f, 0.6f, 1.6f};
    static const vec3_t arcColor = {0.12f, 0.55f, 1.6f};
    static const vec3_t forkColor = {0.1f, 0.45f, 1.4f};
    static const vec3_t sparkHot = {2.0f, 2.0f, 2.2f};
    static const vec3_t sparkCold = {1.4f, 0.45f, 0.08f};
    vec3_t pts[(1 << LFX_ARC_LEVELS) + 1];
    lfxRng_t r;
    int flags = LFX_OwnFlags(b);
    int i, n, arcs;
    float amp = MIN(b->len * 0.035f, 7.0f), flick;

    // the core
    // a thin core: near white only in its very middle
    LFX_Seg(b->start, b->end, 0.6f, BEAMFX_CORE, coreColor, 0.9f * b->opacity, 0.0f, flags, 0.75f, 0, 0, b->ent);

    // arcs along the whole beam, new ones every step
    arcs = b->cheap ? 2 : 3;
    for (i = 0; i < arcs; i++) {
        float k;

        LFX_Seed(&r, b->ent, b->tick, 10 + i);
        k = 0.5f + 0.7f * LFX_Rand(&r);
        n = LFX_Arc(pts, b->start, b->end, LFX_ARC_LEVELS, amp, b->own ? 0.9f : 0.0f, 60.0f, &r);
        LFX_Polyline(pts, n, 0.28f, arcColor, k * b->opacity, flags, qfalse, 0.8f);

        // a fork leaving the arc for a short way
        if (!b->cheap && LFX_Rand(&r) < 0.7f) {
            vec3_t fork[(1 << 3) + 1], end, out;
            int at = 4 + (int)(LFX_Rand(&r) * (n - 12));
            float flen = 6.0f + 10.0f * LFX_Rand(&r);

            LFX_RandDir(&r, out);
            VectorMA(out, 1.6f, b->dir, out);   // forks lean forward, close to the path
            VectorNormalize(out);
            VectorMA(pts[at], flen, out, end);
            LFX_Polyline(fork, LFX_Arc(fork, pts[at], end, 3, flen * 0.25f, 0.0f, 0.0f, &r), 0.22f, forkColor,
                         0.6f * k * b->opacity, flags | BEAMFXF_TAPER, qtrue, 0.9f);
        }
    }

    // arcs jumping from the beam to walls close by: traced once a step
    if (!b->cheap) {
        if (b->cl->tick != b->tick) {
            b->cl->tick = b->tick;
            b->cl->numJumps = 0;
            LFX_Seed(&r, b->ent, b->tick, 40);
            for (i = 0; i < 2; i++) {
                trace_t tr;
                vec3_t from, dirv, to;
                float t = b->own ? 0.1f + 0.45f * LFX_Rand(&r) : 0.15f + 0.7f * LFX_Rand(&r);

                VectorMA(b->start, t * b->len, b->dir, from);
                LFX_RandDir(&r, dirv);
                VectorMA(dirv, -DotProduct(dirv, b->dir) * 0.7f, b->dir, dirv);
                VectorNormalize(dirv);
                VectorMA(from, 56.0f, dirv, to);
                trap_CM_BoxTrace(&tr, from, to, NULL, NULL, 0, MASK_SOLID);
                if (tr.fraction < 1.0f && tr.fraction > 0.05f && !tr.startsolid) {
                    b->cl->jumpT[b->cl->numJumps] = t;
                    VectorCopy(tr.endpos, b->cl->jumpEnd[b->cl->numJumps]);
                    b->cl->numJumps++;
                }
            }
        }
        for (i = 0; i < b->cl->numJumps; i++) {
            vec3_t from;
            float d;

            LFX_Seed(&r, b->ent, b->tick, 50 + i);
            VectorMA(b->start, b->cl->jumpT[i] * b->len, b->dir, from);
            d = Distance(from, b->cl->jumpEnd[i]);
            n = LFX_Arc(pts, from, b->cl->jumpEnd[i], 4, d * 0.22f, 0.0f, 0.0f, &r);
            LFX_Polyline(pts, n, 0.22f, arcColor, (0.4f + 0.4f * LFX_Rand(&r)) * b->opacity, flags, qfalse, 0.8f);
            LFX_Dot(b->cl->jumpEnd[i], 1.5f, arcColor, 0.6f * b->opacity, flags);
        }
    }

    // the hit: a hot spot, sparks that bounce and cool, a flickering light
    LFX_Seed(&r, b->ent, b->tick, 60);
    flick = 0.6f + 0.4f * LFX_Rand(&r);
    if (b->hit) {
        LFX_Dot(b->end, 2.2f, arcColor, 0.9f * flick * b->opacity, flags);
    }
    LFX_ImpactSparks(b, b->cheap ? 1 : 2, sparkHot, sparkCold, 240.0f, 480, SPARK_BOUNCE, 0.3f, 700.0f, 61);
    trap_R_AddLightToScene(b->end, 110.0f + 90.0f * flick, 0.25f, 0.6f, 1.0f);
}

static void LFX_PlasmaJet(lfxBeam_t* b) {
    static const vec3_t jetColor = {0.08f, 0.7f, 1.35f};
    static const vec3_t dropHot = {0.9f, 1.8f, 2.0f};
    static const vec3_t dropCold = {0.05f, 0.45f, 1.1f};
    int flags = LFX_OwnFlags(b);
    lfxRng_t r;
    float radius = b->own ? 2.0f : 2.3f;
    int i;

    LFX_Seg(b->start, b->end, radius, BEAMFX_PLASMA, jetColor, 0.6f * b->opacity, 0.0f, flags, 650.0f, 0.55f, 0.0f,
            b->ent & 1023);

    // heat haze around the stream (renderers with the distortion pass)
    if (!b->cheap) {
        for (i = 0; i < 3; i++) {
            refEntity_t re;
            float t = 0.3f + 0.25f * i;

            if (b->own && t > 0.6f) {
                break;   // nothing bends the view where the shooter aims
            }
            memset(&re, 0, sizeof(re));
            re.reType = RT_SHOCKWAVE;
            VectorMA(b->start, t * b->len, b->dir, re.origin);
            VectorCopy(re.origin, re.oldorigin);
            re.radius = 22.0f;
            re.width = 22.0f;
            re.shaderTexCoord[0] = 0.55f;
            re.frame = 1;
            trap_R_AddRefEntityToScene(&re);
        }
    }

    if (b->hit) {
        LFX_Seed(&r, b->ent, b->tick, 70);
        LFX_Dot(b->end, 3.2f, jetColor, (0.5f + 0.25f * LFX_Rand(&r)) * b->opacity, flags);
    }
    // droplets that splash off and stick where they land
    LFX_ImpactSparks(b, b->cheap ? 1 : 3, dropHot, dropCold, 220.0f, 700, SPARK_STICK, 0.9f, 650.0f, 71);
    trap_R_AddLightToScene(b->end, 160.0f, 0.2f, 0.75f, 1.0f);
}

static void LFX_Tesla(lfxBeam_t* b) {
    static const vec3_t coreColor = {0.7f, 0.45f, 1.5f};
    static const vec3_t helixColor = {1.1f, 0.35f, 1.7f};
    static const vec3_t ghostColor = {0.55f, 0.22f, 1.0f};
    static const vec3_t crackleHot = {1.8f, 1.6f, 2.2f};
    static const vec3_t crackleCold = {0.6f, 0.15f, 1.2f};
    vec3_t pts[97];
    lfxRng_t r;
    lfxClient_t* cl = b->cl;
    int flags = LFX_OwnFlags(b);
    float t0 = cg.time * 0.001f;
    int i, k, n, slot;

    LFX_Seg(b->start, b->end, 0.5f, BEAMFX_CORE, coreColor, 0.5f * b->opacity, 0.0f, flags, 0.5f, 0, 0, b->ent);

    // two arcs twisting round the core: one turn every 64 units, spinning,
    // jittered every step
    n = (int)(b->len / 6.0f) + 2;
    n = MIN(n, (int)ARRAY_LEN(pts));
    for (k = 0; k < 2; k++) {
        LFX_Seed(&r, b->ent, b->tick, 80 + k);
        for (i = 0; i < n; i++) {
            float t = (float)i / (n - 1);
            float along = t * b->len;
            float phi = along * (2.0f * M_PI / 64.0f) + t0 * 14.0f + k * M_PI;
            float rad = 2.6f;
            vec3_t p;

            if (b->own) {
                rad *= 1.0f - 0.8f * MAX(t - 0.6f, 0.0f) / 0.4f;   // close in on the target
            }
            rad *= MIN(along / 70.0f, 1.0f);   // it winds up out of the muzzle
            if (i == n - 1) {
                rad *= 0.3f;
            }
            VectorMA(b->start, along, b->dir, p);
            VectorMA(p, rad * cos(phi) + LFX_Crand(&r) * 0.6f, b->right, p);
            VectorMA(p, rad * sin(phi) + LFX_Crand(&r) * 0.6f, b->up, p);
            VectorCopy(p, pts[i]);
        }
        LFX_Polyline(pts, n, 0.26f, helixColor, (0.5f + 0.25f * LFX_Rand(&r)) * b->opacity, flags, qfalse, 0.5f);
    }

    // the air the beam swept keeps glowing: remember the beam every step
    slot = b->tick % LFX_HISTORY;
    if (cl->histTick[slot] != b->tick) {
        cl->histTick[slot] = b->tick;
        VectorCopy(b->start, cl->histStart[slot]);
        VectorCopy(b->end, cl->histEnd[slot]);
    }
    for (i = 0; i < LFX_HISTORY; i++) {
        int age = (b->tick - cl->histTick[i]) * LFX_TICK;
        float f;

        if (!cl->histTick[i] || age <= 0 || age >= LFX_GLOW_TIME) {
            continue;
        }
        f = 1.0f - (float)age / LFX_GLOW_TIME;
        LFX_Seg(cl->histStart[i], cl->histEnd[i], b->own ? 0.7f : 1.1f, BEAMFX_LINE, ghostColor,
                (b->own ? 0.08f : 0.18f) * f * f * b->opacity, 0.0f, flags | BEAMFXF_TAPER, 1.0f, 0, 0, i);
    }

    // crackle: short sparks hanging in the air along the beam
    if (!b->cheap) {
        int first, nt, t;

        nt = LFX_SpawnTicks(b, &first);
        for (t = first; t < first + nt; t++) {
            vec3_t p, vel;

            LFX_Seed(&r, b->ent, t, 90);
            VectorMA(b->start, (0.1f + 0.75f * LFX_Rand(&r)) * b->len, b->dir, p);
            LFX_RandDir(&r, vel);
            VectorScale(vel, 60.0f + 80.0f * LFX_Rand(&r), vel);
            LFX_Spark(p, vel, 160, SPARK_FLOAT, crackleHot, crackleCold, 0.35f, 1.0f, 0.0f, t * LFX_TICK);
            if (b->hit) {
                LFX_RandDir(&r, vel);
                VectorMA(vel, 1.5f, b->normal, vel);
                VectorScale(vel, 140.0f, vel);
                LFX_Spark(b->end, vel, 300, SPARK_BOUNCE, crackleHot, crackleCold, 0.4f, 1.0f, 500.0f, t * LFX_TICK);
            }
        }
    }

    if (b->hit) {
        LFX_Dot(b->end, 3.0f, helixColor, 0.9f * b->opacity, flags);
    }
    trap_R_AddLightToScene(b->end, 150.0f, 0.7f, 0.35f, 1.0f);
}

static void LFX_Ring(const vec3_t center, const vec3_t right, const vec3_t up, float radius, float width,
                     const vec3_t color, float intensity, int flags) {
    vec3_t pts[17];
    int i;

    for (i = 0; i <= 16; i++) {
        float a = i * (2.0f * M_PI / 16.0f);

        VectorMA(center, radius * cos(a), right, pts[i]);
        VectorMA(pts[i], radius * sin(a), up, pts[i]);
    }
    LFX_Polyline(pts, 17, width, color, intensity, flags, qfalse, 0.0f);
}

static void LFX_Ion(lfxBeam_t* b) {
    static const vec3_t ionColor = {1.6f, 0.85f, 0.22f};
    static const vec3_t sparkHot = {2.2f, 1.9f, 1.2f};
    static const vec3_t sparkCold = {1.2f, 0.3f, 0.05f};
    int flags = LFX_OwnFlags(b);
    vec3_t c, a, z;
    int i, ring;

    LFX_Seg(b->start, b->end, 1.15f, BEAMFX_ION, ionColor, 1.0f * b->opacity, 0.0f, flags, 1500.0f, 96.0f, 14.0f,
            b->ent);

    // rings leaving the muzzle every 120 ms of game time
    ring = cg.time / 120;
    for (i = 0; i < 3; i++) {
        int born = (ring - i) * 120;
        float age = (cg.time - born) / 360.0f;

        if (age < 0.0f || age >= 1.0f || b->own) {
            continue;   // the shooter's own gun sends no rings: they would cross the aim
        }
        VectorMA(b->start, 6.0f + 60.0f * age, b->dir, c);
        LFX_Ring(c, b->right, b->up, 2.0f + 12.0f * age, 0.45f, ionColor, (1.0f - age) * (1.0f - age) * 0.9f * b->opacity,
                 flags);
        if (i == 0 && !b->cheap) {
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SHOCKWAVE;
            VectorCopy(c, re.origin);
            VectorCopy(c, re.oldorigin);
            re.radius = 2.0f + 12.0f * age;
            re.width = 4.0f;
            re.shaderTexCoord[0] = 0.5f * (1.0f - age);
            trap_R_AddRefEntityToScene(&re);
        }
    }

    // anamorphic streaks: flat across the view, at the hit and the muzzle
    if (b->hit) {
        float w = b->own ? 28.0f : 70.0f;

        VectorMA(b->end, -w, cg.refdef.viewaxis[1], a);
        VectorMA(b->end, w, cg.refdef.viewaxis[1], z);
        LFX_Seg(a, z, 0.5f, BEAMFX_LINE, ionColor, 0.9f * b->opacity, 0.0f, flags | BEAMFXF_TAPER, 0, 0, 0, 0);
        LFX_Dot(b->end, 3.0f, ionColor, 1.0f * b->opacity, flags);
    }
    if (!b->own) {
        VectorMA(b->start, -40.0f, cg.refdef.viewaxis[1], a);
        VectorMA(b->start, 40.0f, cg.refdef.viewaxis[1], z);
        LFX_Seg(a, z, 0.4f, BEAMFX_LINE, ionColor, 0.6f * b->opacity, 0.0f, flags | BEAMFXF_TAPER, 0, 0, 0, 1);
    }

    LFX_ImpactSparks(b, b->cheap ? 1 : 2, sparkHot, sparkCold, 300.0f, 450, SPARK_BOUNCE, 0.4f, 750.0f, 101);
    trap_R_AddLightToScene(b->end, 170.0f, 1.0f, 0.6f, 0.2f);
}

/*
A lightning channel as it really forms, sped up: a stepped leader leaves the
gun in jumps of a few milliseconds, branching at its tip, and once it reaches
the target a return stroke lights the whole channel, which then glows down
until the next leader.  A 90 ms cycle (phase offset per entity), all of it
from game time.  A hair thin core stays on all the time so the beam reads
like any lightning gun.
*/
#define LEADER_CYCLE 90
#define LEADER_STEPS 6
#define LEADER_STEP_MS 6
static void LFX_Leader(lfxBeam_t* b) {
    static const vec3_t coreColor = {0.15f, 0.65f, 1.7f};
    static const vec3_t channelColor = {0.1f, 0.5f, 1.6f};
    static const vec3_t tipColor = {0.5f, 0.9f, 1.8f};
    vec3_t pts[(1 << 4) + 1], front, a, z;
    lfxRng_t r;
    int flags = LFX_OwnFlags(b);
    int phase = (cg.time + b->ent * 37) % LEADER_CYCLE;
    int cycle = (cg.time + b->ent * 37) / LEADER_CYCLE;
    int leaderEnd = LEADER_STEPS * LEADER_STEP_MS;
    float stroke = 0.0f, closeIn = b->own ? 0.9f : 0.0f;
    int n, k;

    if (phase >= leaderEnd) {
        stroke = (float)exp(-(phase - leaderEnd) / 12.0f);
    }

    // the channel: always there, thin; brightest right after the stroke
    LFX_Seg(b->start, b->end, 0.35f, BEAMFX_CORE, coreColor, (0.5f + 1.2f * stroke) * b->opacity, 0.0f, flags, 0.6f,
            0, 0, b->ent);

    if (phase < leaderEnd) {
        // the leader: a jagged channel from the gun to its front, which moves
        // on a step at a time; a forked tip at the front
        int step = phase / LEADER_STEP_MS + 1;
        float reach = b->len * step / LEADER_STEPS;

        VectorMA(b->start, reach, b->dir, front);
        LFX_Seed(&r, b->ent, cycle * LEADER_STEPS + step, 120);
        n = LFX_Arc(pts, b->start, front, 4, MIN(reach * 0.02f, 3.0f), closeIn, 40.0f, &r);
        LFX_Polyline(pts, n, 0.22f, channelColor, 0.55f * b->opacity, flags, qfalse, 0.8f);
        for (k = 0; k < (b->cheap ? 1 : 3); k++) {
            vec3_t tip[(1 << 2) + 1], out, end;
            float tlen = 4.0f + 8.0f * LFX_Rand(&r);

            LFX_RandDir(&r, out);
            VectorMA(out, 2.0f, b->dir, out);
            VectorNormalize(out);
            VectorMA(front, tlen, out, end);
            LFX_Polyline(tip, LFX_Arc(tip, front, end, 2, tlen * 0.3f, 0.0f, 0.0f, &r), 0.2f, tipColor,
                         0.8f * b->opacity, flags | BEAMFXF_TAPER, qtrue, 0.6f);
        }
        LFX_Dot(front, 0.9f, tipColor, 0.9f * b->opacity, flags);
    } else if (stroke > 0.02f) {
        // the return stroke: the whole jagged channel lit at once, fading
        LFX_Seed(&r, b->ent, cycle, 121);
        n = LFX_Arc(pts, b->start, b->end, 4, MIN(b->len * 0.02f, 3.0f), closeIn, 40.0f, &r);
        LFX_Polyline(pts, n, 0.26f, channelColor, 1.1f * stroke * b->opacity, flags, qfalse, 0.6f);
    }

    // micro-arcs crawling down the channel, new ones every step
    for (k = 0; k < (b->cheap ? 2 : 5); k++) {
        vec3_t mp[(1 << 2) + 1];
        float along = (float)fmod(cg.time * 0.7f + k * b->len / 5.0f, b->len);
        float mlen = 8.0f + 6.0f * ((k * 7 + b->tick) % 5) / 4.0f;

        if (along + mlen > b->len) {
            continue;
        }
        VectorMA(b->start, along, b->dir, a);
        VectorMA(a, mlen, b->dir, z);
        LFX_Seed(&r, b->ent, b->tick, 130 + k);
        n = LFX_Arc(mp, a, z, 2, 1.6f, 0.0f, 0.0f, &r);
        LFX_Polyline(mp, n, 0.2f, tipColor, 0.5f * b->opacity, flags | BEAMFXF_TAPER, qtrue, 0.6f);
    }

    if (b->hit) {
        LFX_Dot(b->end, 1.6f, tipColor, (0.5f + 0.8f * stroke) * b->opacity, flags);
    }
    trap_R_AddLightToScene(b->end, 90.0f + 150.0f * stroke, 0.25f, 0.65f, 1.0f);
}

/*
A beam that lights what is around it: pulses run down it from the gun, each
one a dynamic light, so walls, floor and players get a cyan light moving
along the beam (the way cg_lightFxRailBeam lights a rail), and the air
around the beam glows with the light it scatters.
*/
static void LFX_Lumen(lfxBeam_t* b) {
    static const vec3_t coreColor = {0.15f, 0.7f, 1.6f};
    static const vec3_t airColor = {0.03f, 0.25f, 0.6f};
    static const vec3_t pulseColor = {0.35f, 0.9f, 1.8f};
    int flags = LFX_OwnFlags(b);
    int pulses = b->cheap ? 2 : 4;
    float t0 = cg.time * 0.001f;
    vec3_t p, a, z;
    int k;

    LFX_Seg(b->start, b->end, 0.4f, BEAMFX_CORE, coreColor, 0.7f * b->opacity, 0.0f, flags, 0.6f, 0, 0, b->ent);
    LFX_Seg(b->start, b->end, b->own ? 2.0f : 3.2f, BEAMFX_SCATTER, airColor, 0.9f * b->opacity, 0.0f, flags, 0, 0, 0,
            b->ent);

    for (k = 0; k < pulses; k++) {
        float along = (float)fmod(t0 * 560.0f + (float)k * b->len / pulses + (b->ent & 7) * 13.0f, b->len);
        float fade = MIN(along / 40.0f, 1.0f);   // born at the muzzle

        VectorMA(b->start, along, b->dir, p);
        VectorMA(p, -10.0f, b->dir, a);
        VectorMA(p, 2.0f, b->dir, z);
        LFX_Seg(a, z, 0.45f, BEAMFX_LINE, pulseColor, 0.9f * fade * b->opacity, 0.0f, flags | BEAMFXF_TAPER, 0.5f, 0, 0,
                k);
        // The light the pulse throws on the world.  On our own beam it grows
        // in over the first 200 units (its colour too, not only its reach):
        // at full strength just past the muzzle the pulses burned the floor
        // under the gun to white in first person (FX-55).
        {
            float lf = b->own ? MIN(along / 200.0f, 1.0f) : fade;

            lf *= lf;
            trap_R_AddLightToScene(p, 240.0f * fade, 0.1f * lf, 0.65f * lf, 1.0f * lf);
        }
    }

    if (b->hit) {
        LFX_Dot(b->end, 1.8f, pulseColor, 0.7f * b->opacity, flags);
    }
    trap_R_AddLightToScene(b->end, 130.0f, 0.15f, 0.6f, 1.0f);
}

/*
A neon filament: a hair thin core with pulses running down it, and faint
red and blue fringes either side of it on screen, as a lens that does not
bring all colours to one point would draw a very bright thin line.
*/
static void LFX_Neon(lfxBeam_t* b) {
    static const vec3_t filamentColor = {0.12f, 0.75f, 1.6f};
    static const vec3_t redFringe = {0.55f, 0.04f, 0.3f};
    static const vec3_t blueFringe = {0.04f, 0.2f, 1.1f};
    int flags = LFX_OwnFlags(b);
    lfxRng_t r;
    float hum, off = b->own ? 0.45f : 0.9f;
    vec3_t a, z;

    LFX_Seed(&r, b->ent, b->tick, 140);
    hum = 0.9f + 0.1f * LFX_Rand(&r);
    LFX_Seg(b->start, b->end, 0.35f, BEAMFX_ION, filamentColor, 0.85f * hum * b->opacity, 0.0f, flags, 900.0f, 140.0f,
            10.0f, b->ent);

    if (!b->cheap) {
        // the fringes sit across the view, as chromatic aberration does
        VectorMA(b->start, off, cg.refdef.viewaxis[1], a);
        VectorMA(b->end, off, cg.refdef.viewaxis[1], z);
        LFX_Seg(a, z, 0.35f, BEAMFX_LINE, redFringe, 0.3f * b->opacity, 0.0f, flags, 1.0f, 0, 0, 0);
        VectorMA(b->start, -off, cg.refdef.viewaxis[1], a);
        VectorMA(b->end, -off, cg.refdef.viewaxis[1], z);
        LFX_Seg(a, z, 0.35f, BEAMFX_LINE, blueFringe, 0.3f * b->opacity, 0.0f, flags, 1.0f, 0, 0, 1);
    }

    if (b->hit) {
        LFX_Dot(b->end, 1.6f, filamentColor, 0.8f * b->opacity, flags);
    }
    trap_R_AddLightToScene(b->end, 120.0f, 0.15f, 0.65f, 1.0f);
}

/*
Draws the beam of entity ent from start to end in the style
CG_LightningFxStyle returned.  tr is the beam's trace.
*/
void CG_LightningFx(int style, int ent, const vec3_t start, const vec3_t forward, const trace_t* tr, float opacity,
                    qboolean own) {
    lfxBeam_t b;

    if (style < 0 || style >= LFX_NUM_STYLES || opacity <= 0.0f || ent < 0 || ent >= (int)ARRAY_LEN(lfxClients)) {
        return;
    }
    memset(&b, 0, sizeof(b));
    b.ent = ent;
    b.style = style;
    b.tick = cg.time / LFX_TICK;
    b.own = own;
    b.cheap = cg_lightningFxQuality.integer <= 0;
    b.opacity = opacity;
    b.cl = &lfxClients[ent];
    b.hit = tr->fraction < 1.0f && !(tr->surfaceFlags & SURF_NOIMPACT);
    VectorCopy(start, b.start);
    VectorCopy(tr->endpos, b.end);
    VectorCopy(tr->plane.normal, b.normal);
    VectorSubtract(b.end, b.start, b.dir);
    b.len = VectorNormalize(b.dir);
    if (b.len < 1.0f) {
        VectorCopy(forward, b.dir);
        b.len = 1.0f;
    }
    if (VectorLength(b.normal) < 0.5f) {
        VectorNegate(b.dir, b.normal);
    }
    // a frame fixed to the beam, so arcs and the helix are the same from
    // any viewpoint
    PerpendicularVector(b.right, b.dir);
    CrossProduct(b.dir, b.right, b.up);

    lfxStatBeams++;
    switch (style) {
        case LFX_ARCSTORM:
            LFX_ArcStorm(&b);
            break;
        case LFX_PLASMAJET:
            LFX_PlasmaJet(&b);
            break;
        case LFX_TESLA:
            LFX_Tesla(&b);
            break;
        case LFX_ION:
            LFX_Ion(&b);
            break;
        case LFX_LEADER:
            LFX_Leader(&b);
            break;
        case LFX_LUMEN:
            LFX_Lumen(&b);
            break;
        default:
            LFX_Neon(&b);
            break;
    }
}
