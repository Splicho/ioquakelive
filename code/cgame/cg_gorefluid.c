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
#include "cg_local.h"

#ifndef Q3_VM
#include <time.h>
#endif

/*
=============================================================================

LIQUID GORE (FX-17)

cg_goreQuality 1 (default) or 2, with cg_gore >= 1 and cg_blood, under a
renderer that says so through r_fluidCaps (renderergl2): the blood of
cg_gore is a liquid instead of sprites.

Drops and lumps live here as particles: gravity and air drag (small drops
slow down faster), streams that are spurts of drops close together (the
renderer melts neighbours into one surface), big fast drops that break up
in flight, drops that meet and merge, and impacts that flatten a drop,
throw a crown of smaller drops, stain (cg_gorestain.c) and leave the rest
stuck to the surface: on a floor it spreads and soaks in, on a wall it
slides down and falls off where the wall ends, from a ceiling it hangs and
drips. Lumps are gooey: bigger, slower, they wobble (a spring on how flat
they are, and noise the renderer animates), smear and split when they hit.
Blood falling into water slows down, sinks and dissolves into the dye
clouds of cg_goreWater, shrinking as it feeds them.

FX-32, cg_goreWaterLook 1 (the default; 0 is the look before it): blood
under water has no surface tension that would hold a glossy drop, so a
dissolving drop or lump is drawn as a small dense dye cloud instead of a
liquid surface (no specular, no refraction: under a powerup's light those
read as orange glass marbles), and blood that starts under water (a hit or
a gib in the pool) dissolves there at once instead of flying as in air.
The renderer gives the dye a floor of scattered light, so it still reads
red in dark water, and a soft knee on strong light (tr_fluid.c).

Each frame what is alive goes to the renderer as RT_FLUID ref entities; the
renderer does the rest (tr_fluid.c). The mist of cg_gore and the dye clouds
in water go the same way as gaussian volumes, and the stains get a wet film
that dries (cg_gorestain.c).

cg_goreQuality 0 keeps the FX-16 sprites (FX-27: and with cg_goreStainLayer 1,
the default, its stains go to the renderer's stain layer when it keeps one,
r_fluidCaps 3: there they merge, matte, where they overlap instead of
darkening the surface twice). 2 is for video capture: more,
finer drops and longer streams here, full resolution and screen space
reflections in the renderer.

Everything follows cg.time: slow motion and demos replay it; time going
back (a seek) clears it.

Cost control (all archived; 0 for a budget means "by cg_goreQuality"):
  cg_goreMaxDrops    drops and lumps simulated at once (0: 600 at quality 1,
                     1200 at 2). Over it, up to 32 a frame of the drops
                     farthest from the camera shrink away for nearer new
                     ones; any other new drop only leaves its stain.
  cg_goreMaxStains   stains in the stain layer (cg_gorestain.c; 0: 1024 at
                     quality 1, 1536 at 2); the oldest thin out early.
  cg_goreDropLife    scale of how long a stuck drop or lump stays (1).
  cg_goreAmount      how much blood: fewer, bigger drops below 1, bigger
                     ones above (0.25 .. 2, 1).
  cg_goreLodNear     up to here (units) every drop is simulated (600);
  cg_goreLodFar      from cg_goreLodNear to here, half the drops, each a bit
                     bigger (same blood); beyond it, out of the view or out
                     of the PVS no drop is simulated: it only leaves the
                     stain where it would land (1600).
  cg_goreStats       1: CPU time of the gore simulation and stains (and of
                     handing the stain layer to the renderer) once a
                     second, 2: every frame (r_fluidStats for the renderer).

=============================================================================
*/

#define GF_MAX 2048
#define GF_FLY 0
#define GF_STUCK 1
#define GF_WATER 2
#define GF_STEP 16          // ms, integration step
#define GF_STEP_TAIL 4      // ms, a remainder shorter than this joins the step before it
#define GF_STAIN_ONLY 24    // stain-only drops traced a frame; the rest leave no stain
#define GF_GRAVITY 800.0f
#define GF_CELL 10.0f       // merge grid
#define GF_HASH 1024
#define GF_WORDS (GF_MAX / 32)
#define GF_LAZY 64          // ms: a stuck drop far away and out of view moves this seldom
#define GF_LAZY_DIST 160.0f
#define GF_PROBE 2.0f       // a stuck drop looks for the edge every this many units it moves
#define GF_LOD_ORIGINS 8    // origins whose PVS test a frame keeps (a burst sends many drops from one)

typedef struct {
    qboolean active;
    int kind;           // FLUID_DROP or FLUID_LUMP
    int state;          // GF_*
    vec3_t pos, vel;
    vec3_t normal;      // stuck: the surface; flying lumps: the axis they wobble along
    float radius;
    float squash, squashVel;
    float light, dark, wobble;
    int born, stateTime, simTime, life, lastPuff;
    int seed;
    int markKind;       // GORE_STAIN_*, or -1: no stain
    qboolean dripped;
    qboolean soaked;    // stuck: it has left its blood as a stain (CG_GoreSoak)
    int fadeStart;      // budget: taken back, it shrinks away from here (0: no)
    float trail;        // stuck on a wall: how far it has run since its trail last grew
    int trailSlot, trailSerial;  // the stretch of its trail it is on (CG_GoreTrail)
    float probe;        // stuck: how far it has moved since it last looked for an edge
    int next;           // merge grid chain
} gfDrop_t;

static struct {
    double statUs, statMaxUs, burstUs, wetsUs, statWetsUs;
    // the budget: drops by distance, farthest first, made once a frame when needed
    int farList[GF_MAX], farCount, farPos, farTime, active;
    int mistFrame, mistLast, mistTime;
    int waterCloudTime, waterClouds;  // FX-32: dissolving drops drawn as clouds this frame
    int waterPuffTime, waterPuffs;    // FX-32: dye clouds of blood that started under water, this frame
    int statFrames, statLast, statActive;
    int stainOnlyTime, stainOnlyCount;
    gfDrop_t d[GF_MAX];
    int next;
    int lastTime;
    int capsTime, caps;
    int seed;
    int hash[GF_HASH];
    // the slots in use, a bit each: the loops visit them in slot order
    // without walking all GF_MAX when there is little or nothing
    unsigned int live[GF_WORDS];
    int numLive;
    // CG_GoreFluidLod for this frame's view
    int lodFrame, lodNum, lodNext;
    vec3_t lodView;
    float lodFov[2], lodCos;
    vec3_t lodOrigin[GF_LOD_ORIGINS];
    qboolean lodPVS[GF_LOD_ORIGINS];
} gf;

/* The first bit set in `bits` (`words` of 32) from bit `i` on, -1 when none. */
int CG_GoreNextBit(const unsigned int* bits, int words, int i) {
    static const int debruijn[32] = {0,  1,  28, 2,  29, 14, 24, 3, 30, 22, 20, 15, 25, 17, 4,  8,
                                     31, 27, 13, 23, 21, 19, 16, 7, 26, 12, 18, 6,  11, 5,  10, 9};
    unsigned int b;
    int w = i >> 5;

    if (w >= words) {
        return -1;
    }
    b = bits[w] & (0xFFFFFFFFu << (i & 31));
    while (!b) {
        if (++w >= words) {
            return -1;
        }
        b = bits[w];
    }
    return (w << 5) + debruijn[((b & (0u - b)) * 0x077CB531u) >> 27];
}

#define GF_FOR_LIVE(i) for (i = CG_GoreNextBit(gf.live, GF_WORDS, 0); i >= 0; i = CG_GoreNextBit(gf.live, GF_WORDS, i + 1))

/* r_fluidCaps, read once a frame. */
static int CG_GoreFluidCaps(void) {
    if (gf.capsTime != cg.time || !gf.capsTime) {
        gf.capsTime = cg.time;
        gf.caps = (int)trap_Cvar_VariableValue("r_fluidCaps");
    }
    return gf.caps;
}

/* Liquid gore on: cg_gore, cg_goreQuality and a renderer that draws it. */
qboolean CG_GoreFluidOn(void) {
    if (cg_goreQuality.integer < 1 || !CG_GoreActive()) {
        return qfalse;
    }
    return (qboolean)(CG_GoreFluidCaps() > 0);
}

/*
FX-27: the stains go to the renderer's stain layer (cg_gorestain.c): with
liquid gore, and at cg_goreQuality 0 with cg_goreStainLayer when the
renderer keeps one (r_fluidCaps 3), which merges overlapping stains (the
largest of them, not one darkening the other) and shades them matte.
*/
qboolean CG_GoreStainLayerOn(void) {
    if (CG_GoreFluidOn()) {
        return qtrue;
    }
    if (!cg_goreStainLayer.integer || !CG_GoreActive()) {
        return qfalse;
    }
    return (qboolean)((CG_GoreFluidCaps() & 2) != 0);
}

void CG_GoreFluidClear(void) {
    memset(gf.d, 0, sizeof(gf.d));
    memset(gf.live, 0, sizeof(gf.live));
    gf.numLive = 0;
    gf.next = 0;
    gf.lastTime = 0;
}

double CG_GoreMicroseconds(void) {
#ifndef Q3_VM
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#else
    return trap_Milliseconds() * 1000.0;
#endif
}

/* cg_goreStats: CPU time spent making a burst (CG_GoreExplode and friends). */
void CG_GoreStatsBurst(double us) {
    gf.burstUs += us;
}

/* cg_goreStats: of the frame's gore time, what handing the stains to the renderer took. */
void CG_GoreStatsWets(double us) {
    gf.wetsUs += us;
}

static int CG_GoreFluidBudget(void) {
    int n = cg_goreMaxDrops.integer;

    if (n <= 0) {
        n = cg_goreQuality.integer >= 2 ? 1200 : 600;
    }
    return n > GF_MAX ? GF_MAX : n < 16 ? 16 : n;
}

/*
How much of a drop at `p` is worth simulating: 0 near, 1 at mid distance,
2 not at all (far, out of the PVS, or out of view and not about to come in).
*/
static int CG_GoreFluidLod(const vec3_t p) {
    vec3_t dir;
    float dist, near = cg_goreLodNear.value, far = cg_goreLodFar.value;
    qboolean pvs;
    int i;

    // what holds for the whole frame's view, once: the cone, and the PVS
    // tests of the last few origins (a burst sends its drops from a few)
    if (gf.lodFrame != cg.clientFrame || !VectorCompare(gf.lodView, cg.refdef.vieworg) || gf.lodFov[0] != cg.refdef.fov_x ||
        gf.lodFov[1] != cg.refdef.fov_y) {
        gf.lodFrame = cg.clientFrame;
        VectorCopy(cg.refdef.vieworg, gf.lodView);
        gf.lodFov[0] = cg.refdef.fov_x;
        gf.lodFov[1] = cg.refdef.fov_y;
        gf.lodNum = gf.lodNext = 0;
        // outside the view cone, with a margin for what flies into it
        gf.lodCos =
            (float)cos(DEG2RAD(0.5f * (cg.refdef.fov_x > cg.refdef.fov_y ? cg.refdef.fov_x : cg.refdef.fov_y) + 25.0f));
    }

    VectorSubtract(p, cg.refdef.vieworg, dir);
    dist = VectorNormalize(dir);
    if (far < near) {
        far = near;
    }
    if (dist > far) {
        return 2;
    }
    for (i = 0; i < gf.lodNum && !VectorCompare(gf.lodOrigin[i], p); i++) {
    }
    if (i < gf.lodNum) {
        pvs = gf.lodPVS[i];
    } else {
        pvs = (qboolean)trap_R_inPVS(cg.refdef.vieworg, p);
        VectorCopy(p, gf.lodOrigin[gf.lodNext]);
        gf.lodPVS[gf.lodNext] = pvs;
        gf.lodNext = (gf.lodNext + 1) % GF_LOD_ORIGINS;
        if (gf.lodNum < GF_LOD_ORIGINS) {
            gf.lodNum++;
        }
    }
    if (!pvs) {
        return 2;
    }
    if (dist > 160.0f && DotProduct(dir, cg.refdef.viewaxis[0]) < gf.lodCos) {
        return 2;
    }
    return dist > near ? 1 : 0;
}

/*
A drop that is not simulated still stains: where its arc meets something,
followed in a few straight steps.
*/
static void CG_GoreFluidStainOnly(const vec3_t origin, const vec3_t velocity, float radius, int kind, int markKind) {
    vec3_t a, b, v;
    trace_t tr;
    int i;

    if (markKind < 0) {
        return;
    }
    // far, unseen or over the budget: a few a frame are enough (a burst far
    // away sends hundreds, each a run of traces)
    if (gf.stainOnlyTime != cg.time) {
        gf.stainOnlyTime = cg.time;
        gf.stainOnlyCount = 0;
    }
    if (gf.stainOnlyCount >= GF_STAIN_ONLY) {
        return;
    }
    gf.stainOnlyCount++;
    VectorCopy(origin, a);
    VectorCopy(velocity, v);
    for (i = 0; i < 6; i++) {
        VectorMA(a, 0.15f, v, b);
        b[2] -= 0.5f * GF_GRAVITY * 0.15f * 0.15f;
        v[2] -= GF_GRAVITY * 0.15f;
        CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA);
        if (tr.fraction < 1.0f) {
            if (!tr.startsolid && !(tr.contents & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) &&
                !(CG_PointContents(tr.endpos, 0) & CONTENTS_NODROP)) {
                CG_GoreFluidMark(tr.endpos, tr.plane.normal, radius * (kind == FLUID_LUMP ? 2.5f : 2.6f),
                                 kind == FLUID_LUMP ? GORE_STAIN_CHUNK : markKind);
            }
            return;
        }
        VectorCopy(b, a);
    }
}

#define GF_FAR_TAKE 32      // drops taken back a frame for nearer ones, at most

/*
Once a frame, when over the budget: the GF_FAR_TAKE farthest live drops,
farthest first (only those are ever used).
*/
static void CG_GoreFluidSortFar(void) {
    float dist[GF_FAR_TAKE], d2;
    int i, j;

    gf.farTime = cg.time;
    gf.farCount = gf.farPos = gf.active = 0;
    GF_FOR_LIVE(i) {
        if (!gf.d[i].fadeStart) {
            gf.active++;
        }
    }
    if (gf.active < CG_GoreFluidBudget() - 64) {
        return;  // room enough: no list
    }
    GF_FOR_LIVE(i) {
        if (gf.d[i].fadeStart) {
            continue;
        }
        d2 = DistanceSquared(gf.d[i].pos, cg.refdef.vieworg);
        if (gf.farCount == GF_FAR_TAKE && d2 <= dist[GF_FAR_TAKE - 1]) {
            continue;
        }
        // insertion into the short list, kept farthest first
        j = gf.farCount < GF_FAR_TAKE ? gf.farCount++ : GF_FAR_TAKE - 1;
        for (; j > 0 && dist[j - 1] < d2; j--) {
            dist[j] = dist[j - 1];
            gf.farList[j] = gf.farList[j - 1];
        }
        dist[j] = d2;
        gf.farList[j] = i;
    }
}

/*
Mist of a burst (CG_GoreBlood): none far away or unseen, half at mid
distance, and no new puffs while last frame had its budget's worth (a puff
already out stays to the end of its short life: nothing pops).
*/
qboolean CG_GoreFluidMistAllowed(const vec3_t origin) {
    int lod = CG_GoreFluidLod(origin), budget = cg_goreQuality.integer >= 2 ? 96 : 48;

    if (lod == 2 || (lod == 1 && (rand() & 1))) {
        return qfalse;
    }
    if (gf.mistTime != cg.time) {
        gf.mistTime = cg.time;
        gf.mistLast = gf.mistFrame;
        gf.mistFrame = 0;
    }
    if (gf.mistLast >= budget) {
        return qfalse;
    }
    gf.mistFrame += 4;  // a burst sends several at once: count them ahead
    return qtrue;
}

static gfDrop_t* CG_GoreFluidAlloc(void) {
    gfDrop_t* d;
    int i;

    for (i = 0; i < GF_MAX; i++) {
        d = &gf.d[(gf.next + i) % GF_MAX];
        if (!d->active) {
            gf.next = (gf.next + i + 1) % GF_MAX;
            return d;
        }
    }
    // all in use: the next one in the ring, which is about the oldest
    d = &gf.d[gf.next];
    gf.next = (gf.next + 1) % GF_MAX;
    return d;
}

/*
A drop or lump of blood at `origin`, flying from `startTime` (which can be
a little in the future: the spurts of a stream). markKind: GORE_STAIN_* it
leaves where it lands, -1 for none.
*/
void CG_GoreFluidSpawn(const vec3_t origin, const vec3_t velocity, float radius, int kind, float light, int markKind,
                       int startTime) {
    gfDrop_t* d;
    vec3_t axis;
    float amount = cg_goreAmount.value, dist;
    int lod, far;

    // how much blood: fewer drops, each bigger, below 1
    if (amount < 0.25f) {
        amount = 0.25f;
    } else if (amount > 2.0f) {
        amount = 2.0f;
    }
    if (amount < 1.0f) {
        if (random() > amount) {
            return;
        }
        radius *= (float)pow(1.0f / amount, 1.0f / 3.0f);
    } else {
        radius *= (float)pow(amount, 1.0f / 3.0f);
    }

    lod = CG_GoreFluidLod(origin);
    if (lod == 2) {
        CG_GoreFluidStainOnly(origin, velocity, radius, kind, markKind);
        return;
    }
    if (lod == 1 && kind == FLUID_DROP) {
        // half of them, each with the blood of two
        if (rand() & 1) {
            return;
        }
        radius *= 1.26f;
    }

    // the budget goes to the drops nearest the camera
    dist = Distance(origin, cg.refdef.vieworg);
    if (gf.farTime != cg.time) {
        CG_GoreFluidSortFar();
    }
    if (gf.active >= CG_GoreFluidBudget()) {
        far = -1;
        while (gf.farPos < gf.farCount) {
            far = gf.farList[gf.farPos];
            if (gf.d[far].active && !gf.d[far].fadeStart) {
                break;
            }
            far = -1;
            gf.farPos++;
        }
        // a few a frame are taken back for nearer ones; past that a new drop
        // only stains (a burst does not double what is simulated)
        if (far < 0 || gf.farPos >= GF_FAR_TAKE || Distance(gf.d[far].pos, cg.refdef.vieworg) <= dist + 64.0f) {
            CG_GoreFluidStainOnly(origin, velocity, radius, kind, markKind);
            return;
        }
        gf.d[far].fadeStart = cg.time;  // it shrinks away (CG_AddGoreFluid)
        gf.farPos++;
    } else {
        gf.active++;
    }

    d = CG_GoreFluidAlloc();

    if (!d->active) {
        gf.live[(d - gf.d) >> 5] |= 1u << ((d - gf.d) & 31);
        gf.numLive++;
    }
    memset(d, 0, sizeof(*d));
    d->active = qtrue;
    d->kind = kind;
    d->state = GF_FLY;
    VectorCopy(origin, d->pos);
    VectorCopy(velocity, d->vel);
    d->radius = radius;
    d->light = light;
    d->dark = kind == FLUID_LUMP ? 0.55f + 0.3f * random() : 0.1f + 0.25f * random();
    d->wobble = kind == FLUID_LUMP ? 0.6f + 0.35f * random() : 0.15f * random();
    d->born = d->simTime = d->stateTime = startTime;
    d->life = 4000;
    d->seed = gf.seed++;
    d->markKind = markKind;
    // a lump is torn off with a jolt: it wobbles along some axis
    axis[0] = crandom();
    axis[1] = crandom();
    axis[2] = crandom();
    if (VectorNormalize(axis) < 0.1f) {
        VectorSet(axis, 0, 0, 1);
    }
    VectorCopy(axis, d->normal);
    if (kind == FLUID_LUMP) {
        d->squashVel = 3.0f + 3.0f * random();
    }
    // FX-32: blood that starts under water does not fly as in air
    if (cg_goreWaterLook.integer && CG_GoreUnderWater(origin)) {
        d->state = GF_WATER;
        d->lastPuff = startTime;
        VectorScale(d->vel, 0.3f, d->vel);
        // it comes out as a cloud; a few dozen a frame (each looks for a free dye slot)
        if (gf.waterPuffTime != cg.time) {
            gf.waterPuffTime = cg.time;
            gf.waterPuffs = 0;
        }
        if (kind == FLUID_LUMP || ++gf.waterPuffs <= 64) {
            CG_GoreWaterPuff(origin, velocity, kind == FLUID_LUMP ? 2.0f : 0.6f + 0.5f * radius, light);
        }
    }
}

static void CG_GoreFluidKill(gfDrop_t* d) {
    if (d->active) {
        gf.live[(d - gf.d) >> 5] &= ~(1u << ((d - gf.d) & 31));
        gf.numLive--;
    }
    d->active = qfalse;
}

static float CG_GoreFluidVolume(float r) {
    return r * r * r;
}

static float CG_GoreFluidRadius(float volume) {
    return volume > 0.0f ? (float)pow(volume, 1.0f / 3.0f) : 0.0f;
}

/* The drop, flying, hit a surface: stain, crown splash, stick. */
static void CG_GoreFluidImpact(gfDrop_t* d, const trace_t* tr, int what) {
    float speedN, childR, light = d->light;
    vec3_t n, tang, a1, a2, v, p;
    int i, k;

    VectorCopy(tr->plane.normal, n);
    speedN = -DotProduct(d->vel, n);
    if (speedN < 0.0f) {
        speedN = 0.0f;
    }

    if (d->markKind >= 0 && what != MARKPROBE_BLENDED && !(CG_PointContents(tr->endpos, 0) & CONTENTS_NODROP)) {
        float r = d->radius * (d->kind == FLUID_LUMP ? 2.0f + random() : 1.8f + 1.6f * random());

        CG_GoreFluidMark(tr->endpos, n, r, d->kind == FLUID_LUMP ? GORE_STAIN_CHUNK : d->markKind);
    }

    // the tangential part of the velocity carries on, smeared
    VectorMA(d->vel, speedN, n, tang);

    // a crown of smaller drops
    if (speedN > 110.0f && d->radius > 0.8f) {
        if (d->kind == FLUID_LUMP) {
            k = 2 + (rand() % 3);
            childR = d->radius * 0.4f;
        } else {
            k = d->radius > 1.5f ? 2 + (rand() % 3) : 1 + (rand() & 1);
            childR = d->radius * 0.48f;
        }
        if (cg_goreQuality.integer >= 2) {
            k++;
        }
        PerpendicularVector(a1, n);
        CrossProduct(n, a1, a2);
        for (i = 0; i < k; i++) {
            float ang = (i + random() * 0.7f) * (2.0f * M_PI / k);
            float out = speedN * (0.22f + 0.35f * random());

            VectorScale(a1, (float)cos(ang) * out, v);
            VectorMA(v, (float)sin(ang) * out, a2, v);
            VectorMA(v, speedN * (0.12f + 0.25f * random()), n, v);
            VectorMA(v, 0.35f, tang, v);
            VectorMA(tr->endpos, childR + 0.5f, n, p);
            CG_GoreFluidSpawn(p, v, childR * (0.75f + 0.5f * random()),
                              (d->kind == FLUID_LUMP && i == 0) ? FLUID_LUMP : FLUID_DROP, light,
                              random() < 0.5f ? GORE_STAIN_DROP : -1, cg.time);
        }
        d->radius = CG_GoreFluidRadius(CG_GoreFluidVolume(d->radius) - k * CG_GoreFluidVolume(childR) * 0.7f);
        if (d->radius < 0.5f) {
            CG_GoreFluidKill(d);
            return;
        }
    }

    d->state = GF_STUCK;
    d->stateTime = cg.time;
    VectorCopy(n, d->normal);
    VectorMA(tr->endpos, d->radius * 0.3f, n, d->pos);
    VectorScale(tang, 0.25f, d->vel);
    // flattened at once, and still going: the spring overshoots, it wobbles
    d->squash = d->kind == FLUID_LUMP ? 0.45f : 0.55f;
    d->squashVel = 4.0f + speedN * 0.01f;
    if (d->kind == FLUID_LUMP) {
        d->life = 1400 + (rand() & 1023);
    } else {
        // a drop soon becomes part of its stain (the renderer's stain layer)
        d->life = 900 + (rand() & 511) + (int)(d->radius * 300.0f);
    }
    if (n[2] < -0.7f) {
        d->life += 600;  // hangs from a ceiling before it lets go
    } else if (n[2] < 0.7f) {
        d->life += (int)(d->radius * 900.0f);  // on a wall it runs down a while
    }
    if (cg_goreDropLife.value > 0.0f) {
        d->life = (int)(d->life * (cg_goreDropLife.value < 4.0f ? cg_goreDropLife.value : 4.0f));
    }
}

/* Through the hole of a grate: on from the far side of the brush. */
static qboolean CG_GoreFluidPassThrough(gfDrop_t* d, const trace_t* tr) {
    vec3_t dir, p;
    int k;

    VectorCopy(d->vel, dir);
    if (VectorNormalize(dir) < 0.001f) {
        return qfalse;
    }
    for (k = 1; k <= 24; k++) {
        VectorMA(tr->endpos, (float)k, dir, p);
        if (!(CG_PointContents(p, 0) & CONTENTS_SOLID)) {
            VectorCopy(p, d->pos);
            return qtrue;
        }
    }
    return qfalse;
}

static void CG_GoreFluidFly(gfDrop_t* d, float dt) {
    vec3_t newPos, surface;
    trace_t tr;
    float drag, speed;
    int what;

    drag = d->kind == FLUID_LUMP ? 0.35f : 0.25f + 1.4f / (d->radius > 0.4f ? d->radius : 0.4f);
    VectorScale(d->vel, (float)exp(-drag * dt), d->vel);
    d->vel[2] -= GF_GRAVITY * dt;
    VectorMA(d->pos, dt, d->vel, newPos);

    if (CG_GoreWaterEntry(d->pos, newPos, surface)) {
        CG_GoreWaterBurst(surface, d->vel, d->kind == FLUID_LUMP ? 0.4f + 0.15f * d->radius : 0.3f, d->light);
        d->state = GF_WATER;
        d->stateTime = d->lastPuff = cg.time;
        VectorCopy(surface, d->pos);
        d->pos[2] -= d->radius;
        VectorScale(d->vel, 0.2f, d->vel);
        return;
    }

    CG_Trace(&tr, d->pos, NULL, NULL, newPos, -1, CONTENTS_SOLID);
    if (tr.startsolid) {
        CG_GoreFluidKill(d);
        return;
    }
    if (tr.fraction < 1.0f) {
        what = CG_GoreSurfaceAt(tr.endpos, tr.plane.normal);
        if (what == MARKPROBE_HOLE && CG_GoreFluidPassThrough(d, &tr)) {
            return;
        }
        CG_GoreFluidImpact(d, &tr, what);
        return;
    }
    VectorCopy(newPos, d->pos);

    // a big fast drop tears in two (a stream breaking into drops)
    speed = VectorLength(d->vel);
    if (d->kind == FLUID_DROP && d->radius > 1.7f && speed > 300.0f && random() < dt * 3.0f) {
        vec3_t side, v;
        float r = d->radius * 0.7937f;  // half the volume each

        PerpendicularVector(side, d->vel);
        VectorScale(d->vel, 0.93f, v);
        VectorMA(v, 25.0f + 20.0f * random(), side, v);
        CG_GoreFluidSpawn(d->pos, v, r, FLUID_DROP, d->light, d->markKind, cg.time);
        VectorMA(d->vel, -0.04f, d->vel, d->vel);
        VectorMA(d->vel, -20.0f, side, d->vel);
        d->radius = r;
    } else if (d->kind == FLUID_LUMP && d->radius > 3.5f && speed > 320.0f && random() < dt * 0.8f) {
        vec3_t v;
        float r = d->radius * 0.45f;

        VectorScale(d->vel, 0.85f, v);
        v[0] += crandom() * 30.0f;
        v[1] += crandom() * 30.0f;
        CG_GoreFluidSpawn(d->pos, v, r, FLUID_DROP, d->light, GORE_STAIN_DROP, cg.time);
        d->radius = CG_GoreFluidRadius(CG_GoreFluidVolume(d->radius) - CG_GoreFluidVolume(r));
    }
}

// a trail's half width over the blob's radius, through the round shape it is drawn with
#define TRAIL_WIDTH 1.0f

static void CG_GoreFluidStuck(gfDrop_t* d, float dt) {
    vec3_t down, a, b;
    trace_t tr;
    float target, age, k, c;

    age = (cg.time - d->stateTime) * 0.001f;
    if (cg.time - d->stateTime >= d->life) {
        CG_GoreFluidKill(d);
        return;
    }
    // FX-25: from 30% of its life it soaks into the surface (it shrinks,
    // CG_GoreFluidDraw): on a floor or a ceiling its blood stays there as a
    // stain as thick and as big as the blob, which spreads while the blob
    // goes (on a wall it runs on, leaving its blood in its trail)
    if (!d->soaked && (d->normal[2] > 0.7f || d->normal[2] < -0.7f) && cg.time - d->stateTime >= d->life * 3 / 10 &&
        !d->fadeStart) {
        d->soaked = qtrue;
        if (d->radius >= 0.9f) {
            VectorMA(d->pos, -0.3f * d->radius, d->normal, a);
            CG_GoreSoak(a, d->normal, d->radius * (d->kind == FLUID_LUMP ? 1.25f : 1.45f), d->light, d->life * 7 / 10);
        }
    }

    // how flat it ends up: a puddle on a floor, a bead on a wall, hanging
    // from a ceiling; a spring gets it there, so it wobbles
    if (d->normal[2] > 0.7f) {
        target = d->kind == FLUID_LUMP ? 0.5f : 0.6f;
    } else if (d->normal[2] > -0.7f) {
        target = 0.5f;
    } else {
        target = 0.15f;
    }
    k = d->kind == FLUID_LUMP ? 120.0f : 260.0f;
    c = d->kind == FLUID_LUMP ? 5.0f : 12.0f;
    d->squashVel += ((target - d->squash) * k - d->squashVel * c) * dt;
    d->squash += d->squashVel * dt;
    if (d->squash < 0.0f) {
        d->squash = 0.0f;
    } else if (d->squash > 0.88f) {
        d->squash = 0.88f;
        d->squashVel = 0.0f;
    }

    // gravity along the surface
    VectorSet(down, 0, 0, -1);
    VectorMA(down, d->normal[2], d->normal, down);

    if (d->normal[2] > 0.7f) {
        // a floor: what is left of the push smears out
        VectorScale(d->vel, (float)exp(-6.0f * dt), d->vel);
    } else if (d->normal[2] > -0.7f) {
        // a wall: it slides down, slower and slower
        if (VectorNormalize(down) > 0.1f) {
            // a big blob runs on and fast, a small one barely creeps
            float s = (4.0f + 14.0f * d->radius * d->radius) * (float)exp(-age * 0.5f);

            if (s > 70.0f) {
                s = 70.0f;
            }
            // a slight meander
            CrossProduct(d->normal, down, a);
            VectorMA(d->vel, 3.0f * (float)sin(age * 5.0f + (d->seed & 63)) * dt * 8.0f, a, d->vel);

            VectorScale(d->vel, (float)exp(-8.0f * dt), d->vel);
            VectorMA(d->vel, s * dt * 8.0f, down, d->vel);
        }
    } else if (!d->dripped && age > 0.35f + 0.002f * (d->seed & 255)) {
        // a ceiling: it lets go
        vec3_t v;

        d->dripped = qtrue;
        VectorSet(v, 0, 0, -15.0f);
        CG_GoreFluidSpawn(d->pos, v, d->radius * 0.8f, FLUID_DROP, d->light, GORE_STAIN_DROP, cg.time);
        d->radius *= 0.6f;
    }

    if (VectorLengthSquared(d->vel) > 1.0f) {
        vec3_t newPos;
        float move;

        VectorMA(d->pos, dt, d->vel, newPos);
        move = Distance(d->pos, newPos);
        // still on the surface? past an edge it falls (looked for every
        // GF_PROBE units, so it is never further than that past the edge)
        d->probe += move;
        if (d->probe >= GF_PROBE) {
            d->probe = 0.0f;
            VectorMA(newPos, 1.0f, d->normal, a);
            VectorMA(newPos, -(d->radius + 3.0f), d->normal, b);
            CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID);
            if (tr.fraction == 1.0f && !tr.startsolid) {
                d->state = GF_FLY;
                d->stateTime = cg.time;
                d->squash *= 0.5f;
                VectorCopy(newPos, d->pos);
                return;
            }
        }
        CG_Trace(&tr, d->pos, NULL, NULL, newPos, -1, CONTENTS_SOLID);
        if (tr.fraction == 1.0f) {
            if (d->normal[2] <= 0.7f && d->normal[2] > -0.7f && d->markKind >= 0) {
                // running down a wall: it leaves a thinning trail behind
                // (FX-27: one stain a stretch, CG_GoreTrail), that grows
                // every 1 + radius units near, as far apart on screen past
                // cg_goreLodNear (the drop thins as much)
                float near = cg_goreLodNear.value, dist = Distance(d->pos, cg.refdef.vieworg), apart = 1.0f;

                if (near > 0.0f && dist > near) {
                    apart = dist / near;
                }
                d->trail += move;
                if (d->trail > (1.0f + d->radius) * apart) {
                    d->trail = 0.0f;
                    // the light it had when it was thrown: no new sample
                    CG_GoreTrail(&d->trailSlot, &d->trailSerial, d->pos, d->normal, d->radius * TRAIL_WIDTH, d->light);
                    d->radius *= apart > 1.0f ? (float)pow(0.985f, apart) : 0.985f;
                }
            }
            VectorCopy(newPos, d->pos);
        } else {
            if (d->normal[2] <= 0.7f && tr.plane.normal[2] > 0.7f && d->markKind >= 0 && !d->dripped) {
                // down on the floor: what is left spreads into a small pool
                d->dripped = qtrue;
                CG_GoreFluidMark(tr.endpos, tr.plane.normal, 2.0f + d->radius * 2.5f, GORE_STAIN_CHUNK);
            }
            VectorClear(d->vel);
        }
    }
}

static void CG_GoreFluidWater(gfDrop_t* d, float dt) {
    vec3_t newPos;
    trace_t tr;
    float rate;

    VectorScale(d->vel, (float)exp(-3.5f * dt), d->vel);
    d->vel[2] -= (d->kind == FLUID_LUMP ? 30.0f : 14.0f) * dt;
    VectorMA(d->pos, dt, d->vel, newPos);
    CG_Trace(&tr, d->pos, NULL, NULL, newPos, -1, CONTENTS_SOLID);
    if (tr.fraction < 1.0f) {
        VectorClear(d->vel);
    }
    VectorCopy(tr.endpos, d->pos);

    // it dissolves, feeding the dye clouds as it shrinks
    rate = d->kind == FLUID_LUMP ? 1.1f + 0.15f * d->radius : 2.2f;
    d->radius -= rate * dt;
    d->squash = 0.15f + 0.1f * (float)sin((cg.time - d->stateTime) * 0.004f + d->seed);
    if (cg.time - d->lastPuff >= 140 || d->radius < 0.1f) {
        d->lastPuff = cg.time;
        CG_GoreWaterPuff(d->pos, d->vel, 0.25f + 0.3f * d->radius, d->light);
    }
    // shrinks away to nothing in the cloud
    if (d->radius < 0.1f || !CG_GoreUnderWater(d->pos)) {
        CG_GoreFluidKill(d);
    }
}

/* Drops that meet in the air merge (only those in the same small cell). */
static void CG_GoreFluidMerge(void) {
    int i, j, h;

    if (!gf.numLive) {
        return;
    }
    for (i = 0; i < GF_HASH; i++) {
        gf.hash[i] = -1;
    }
    GF_FOR_LIVE(i) {
        gfDrop_t* d = &gf.d[i];

        if (d->state != GF_FLY || cg.time < d->born) {
            continue;
        }
        h = ((int)floor(d->pos[0] / GF_CELL) * 73856093 ^ (int)floor(d->pos[1] / GF_CELL) * 19349663 ^
             (int)floor(d->pos[2] / GF_CELL) * 83492791) &
            (GF_HASH - 1);
        for (j = gf.hash[h]; j >= 0; j = gf.d[j].next) {
            gfDrop_t* o = &gf.d[j];
            vec3_t dv, dp;
            float va, vb;

            if (!o->active) {
                continue;
            }
            VectorSubtract(d->pos, o->pos, dp);
            VectorSubtract(d->vel, o->vel, dv);
            if (VectorLengthSquared(dp) > Square(0.6f * (d->radius + o->radius)) || VectorLengthSquared(dv) > 150.0f * 150.0f) {
                continue;
            }
            // into the bigger one, or into the lump
            if (d->kind == FLUID_LUMP && o->kind != FLUID_LUMP) {
                gfDrop_t* t = d;
                d = o;
                o = t;
            } else if (d->kind == o->kind && d->radius > o->radius) {
                gfDrop_t* t = d;
                d = o;
                o = t;
            }
            va = CG_GoreFluidVolume(d->radius);
            vb = CG_GoreFluidVolume(o->radius);
            VectorScale(o->vel, vb / (va + vb), o->vel);
            VectorMA(o->vel, va / (va + vb), d->vel, o->vel);
            VectorScale(o->pos, vb / (va + vb), o->pos);
            VectorMA(o->pos, va / (va + vb), d->pos, o->pos);
            o->radius = CG_GoreFluidRadius(va + vb);
            o->squashVel += 2.0f;
            if (o->markKind < 0) {
                o->markKind = d->markKind;
            }
            CG_GoreFluidKill(d);
            break;
        }
        if (gf.d[i].active) {
            gf.d[i].next = gf.hash[h];
            gf.hash[h] = i;
        }
    }
}

static void CG_GoreFluidDraw(const gfDrop_t* d) {
    refEntity_t re;
    float r = d->radius, age;

    if (d->fadeStart) {
        r *= 1.0f - (cg.time - d->fadeStart) / 500.0f;
    }
    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = d->kind;
    VectorCopy(d->pos, re.origin);
    VectorCopy(d->vel, re.oldorigin);
    if (d->state == GF_STUCK) {
        // soaks into the stain at the end
        float k = (float)(cg.time - d->stateTime) / d->life;

        if (k > 0.3f) {
            r *= 1.0f - (k - 0.3f) / 0.7f;
        }
        VectorScale(d->normal, d->squash, re.axis[0]);
    } else {
        VectorScale(d->normal, d->squash, re.axis[0]);
    }
    if (r < 0.05f) {
        return;
    }
    age = (cg.time - d->born) * 0.001f;
    if (d->state == GF_WATER && cg_goreWaterLook.integer) {
        // FX-32: under water, a dense cloud where the drop dissolves, not a glossy drop;
        // a budget a frame, so a body torn apart in a pool leaves room for its dye clouds
        // in the renderer's volumes
        if (gf.waterCloudTime != cg.time) {
            gf.waterCloudTime = cg.time;
            gf.waterClouds = 0;
        }
        if (++gf.waterClouds > (cg_goreQuality.integer >= 2 ? 320 : 160)) {
            return;
        }
        CG_GoreFluidMist(d->pos, r * (d->kind == FLUID_LUMP ? 3.4f : 3.0f), d->kind == FLUID_LUMP ? 1.0f : 0.8f, d->light,
                         age, d->seed * 7 + 3, qtrue);
        return;
    }
    re.radius = r;
    re.shaderTime = age;
    re.shaderRGBA[0] = (byte)(255.0f * d->dark);
    re.shaderRGBA[1] = (byte)(250.0f * d->wobble);
    re.shaderRGBA[3] = 255;
    re.skinNum = d->seed;
    trap_R_AddRefEntityToScene(&re);
}

void CG_AddGoreFluid(void) {
    int i, t, step;
    float dt;

    if (cg.time < gf.lastTime) {
        CG_GoreFluidClear();
    }
    gf.lastTime = cg.time;
    if (!CG_GoreFluidOn()) {
        return;
    }

    GF_FOR_LIVE(i) {
        gfDrop_t* d = &gf.d[i];
        int stride = GF_STEP;

        if (cg.time < d->born) {
            continue;
        }
        if (d->fadeStart && cg.time - d->fadeStart >= 500) {
            // taken back by the budget: gone after half a second of shrinking
            CG_GoreFluidKill(d);
            continue;
        }
        if (d->state == GF_STUCK && DistanceSquared(d->pos, cg.refdef.vieworg) > GF_LAZY_DIST * GF_LAZY_DIST &&
            !CG_SphereInView(d->pos, d->radius + 8.0f)) {
            // stuck, far enough and out of view: it moves in GF_LAZY steps
            // of game time, waiting for one's worth
            if (cg.time - d->simTime < GF_LAZY) {
                continue;
            }
            stride = GF_LAZY;
        }
        // fixed steps of game time (a spurt born mid frame starts there)
        for (t = d->simTime; t < cg.time && d->active; t += step) {
            step = cg.time - t;
            if (step > stride) {
                // 17 ms at 60 fps is one step, not 16 + 1
                step = step - stride < GF_STEP_TAIL ? step : stride;
            }
            dt = step * 0.001f;
            if (d->state == GF_FLY && d->kind == FLUID_LUMP) {
                // the jolt fades out, the wobble with it
                d->squashVel += (-d->squash * 90.0f - d->squashVel * 3.0f) * dt;
                d->squash += d->squashVel * dt;
                if (d->squash < -0.4f) {
                    d->squash = -0.4f;
                }
            }
            switch (d->state) {
                case GF_FLY:
                    CG_GoreFluidFly(d, dt);
                    if (cg.time - d->stateTime > d->life) {
                        d->radius -= dt * 6.0f;
                        if (d->radius < 0.1f) {
                            CG_GoreFluidKill(d);
                        }
                    }
                    break;
                case GF_STUCK: CG_GoreFluidStuck(d, dt); break;
                default: CG_GoreFluidWater(d, dt); break;
            }
        }
        d->simTime = cg.time;
    }

    CG_GoreFluidMerge();

    GF_FOR_LIVE(i) {
        if (cg.time >= gf.d[i].born) {
            CG_GoreFluidDraw(&gf.d[i]);
        }
    }
}

/*
=============================================================================

Mist, dye and wet films for the renderer

=============================================================================
*/

/* A gaussian volume of blood mist (water: a dye cloud in water). */
void CG_GoreFluidMist(const vec3_t origin, float radius, float density, float light, float age, int seed, qboolean water) {
    refEntity_t re;
    float l = light < 0.0f ? 0.0f : light > 1.0f ? 1.0f : light;

    if (density <= 0.0f || radius <= 0.0f) {
        return;
    }
    if (!water) {
        if (gf.mistTime != cg.time) {
            gf.mistTime = cg.time;
            gf.mistLast = gf.mistFrame;
            gf.mistFrame = 0;
        }
        gf.mistFrame++;
    }
    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = FLUID_MIST;
    VectorCopy(origin, re.origin);
    re.radius = radius;
    re.shaderRGBA[0] = re.shaderRGBA[1] = re.shaderRGBA[2] = (byte)(255.0f * l);
    re.shaderRGBA[3] = (byte)(255.0f * (density > 1.0f ? 1.0f : density));
    re.skinNum = seed;
    re.shaderTime = age;
    // the renderer's flag for a dye cloud in water: 2 with the look of FX-32 (cg_goreWaterLook)
    re.oldframe = water ? (cg_goreWaterLook.integer ? 2 : 1) : 0;
    trap_R_AddRefEntityToScene(&re);
}

/*
A stain for the renderer's stain layer, kept there in `slot` (0..2047) from
frame to frame until it changes: the surface at `origin` with `normal`,
half extents `u`, `v` along it, the stain's texture coordinates
uv = offset + scale * (-1..1) over them, its shape `shader`, wetness (gloss)
0..1, thickness 0..2 and dryness (colour) 0..1; drain: for a run down a
wall 1 + how far it has drained from the top (0..1), for a wall splat that
drains into its runs -(1 + the same), else 0. Thickness 0 frees the slot.
bytes: thickness * 127.5, dryness, wetness, drain (as sent), and FX-42's
surface wetness (r_wetness).
*/
void CG_GoreFluidWet(int slot, qhandle_t shader, const vec3_t origin, const vec3_t normal, const vec3_t u, const vec3_t v,
                     const float* uvOffset, const float* uvScale, const byte* bytes, float drain) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = FLUID_WET;
    re.skinNum = slot;
    re.radius = 1.0f;
    if (bytes && bytes[0] && shader) {
        re.customShader = shader;
        VectorCopy(origin, re.origin);
        VectorCopy(normal, re.axis[0]);
        VectorCopy(u, re.axis[1]);
        VectorCopy(v, re.axis[2]);
        re.oldorigin[0] = uvOffset[0];
        re.oldorigin[1] = uvOffset[1];
        re.shaderTexCoord[0] = uvScale[0];
        re.shaderTexCoord[1] = uvScale[1];
        re.shaderRGBA[0] = bytes[0];  // thickness * 127.5
        re.shaderRGBA[1] = bytes[1];  // dryness
        re.shaderRGBA[3] = bytes[2];  // wetness
        re.shaderRGBA[2] = bytes[4];  // FX-42: how wet the surface under it is (r_wetness)
        re.radius = (float)sqrt(VectorLengthSquared(u) + VectorLengthSquared(v));
        re.width = drain;
    }
    trap_R_AddRefEntityToScene(&re);
}

/* The renderer draws the stain layer it keeps in this scene; clear: forget it all first. */
void CG_GoreFluidWetScene(qboolean clear) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = FLUID_WET_SCENE;
    re.radius = 1.0f;
    re.oldframe = clear ? 1 : 0;
    trap_R_AddRefEntityToScene(&re);
}

/*
cg_goreStats: the CPU time of the gore simulation and stains (called around
CG_AddGoreStains), and of the bursts that spawn it.
*/
void CG_GoreStatsFrame(double us) {
    int active = gf.numLive;

    if (!cg_goreStats.integer) {
        gf.statFrames = 0;
        gf.burstUs = gf.wetsUs = gf.statWetsUs = 0.0;
        return;
    }
    if (cg_goreStats.integer >= 2) {
        CG_Printf("gorecpu: %.3f ms sim+stains %.3f ms bursts, %d drops, stain layer %.3f ms\n", us * 0.001,
                  gf.burstUs * 0.001, active, gf.wetsUs * 0.001);
    }
    gf.statWetsUs += gf.wetsUs;
    gf.wetsUs = 0.0;
    us += gf.burstUs;
    gf.burstUs = 0.0;
    gf.statUs += us;
    if (us > gf.statMaxUs) {
        gf.statMaxUs = us;
    }
    gf.statActive += active;
    gf.statFrames++;
    if (cg.time - gf.statLast >= 1000 || cg.time < gf.statLast) {
        CG_Printf("gore: %.3f ms CPU (max %.3f; stain layer %.3f), %d drops, quality %d (%d frames)\n",
                  gf.statUs * 0.001 / gf.statFrames, gf.statMaxUs * 0.001, gf.statWetsUs * 0.001 / gf.statFrames,
                  gf.statActive / gf.statFrames, cg_goreQuality.integer, gf.statFrames);
        gf.statUs = gf.statMaxUs = gf.statWetsUs = 0.0;
        gf.statActive = gf.statFrames = 0;
        gf.statLast = cg.time;
    }
}
