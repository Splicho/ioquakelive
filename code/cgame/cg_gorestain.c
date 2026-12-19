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

/*
=============================================================================

BLOOD STAINS, RUNS AND BLOOD IN WATER (FX-16)

Built on cg_gore (cg_effects.c); nothing here runs without cg_gore >= 1 and
cg_blood. Every option is a cvar and the defaults keep the FX-07 marks.

cg_goreMask 1 (default)
    Blood never paints over the see-through part of a surface. Marks ask the
    renderer (MARKF_OPAQUE, when r_markCaps has it) to drop blended surfaces
    (glass, water, energy) and to keep only the opaque texels of alpha tested
    ones (grates, fences). A droplet that hits a grate asks the renderer what
    is under it (MARKF_PROBE): through a hole it flies on and stains what is
    behind; on glass it stops without a mark.

cg_goreMarkTime <ms>
    0 keeps the stock marks (cg_impactMarkTime). Otherwise blood marks live in
    their own pool for this long: splats spread out a little when they land
    and darken and brown as they dry.

cg_goreRun 1
    Walls: runs that crawl down for 1-3 s, longer the more blood arrives, wide
    at the top and thin below with a drop at the head; they stop at corners,
    ledges and edges (traced down the wall first). Floors: a pool that grows
    under chunks and bodies. Ceilings: drops fall from the stain for a few
    seconds. Uses the pool above (cg_impactMarkTime if cg_goreMarkTime is 0).
    The pool draws organic splats (gore/splat1-4, random shape, size and
    rotation) over the runs, beads and pools: those have lower shader sorts,
    so a splat always lies on top and runs start from under its edge.

cg_goreWater 1
    Blood that reaches water (drops, chunks, bodies blown up under water)
    becomes dark red clouds that spread, thin out and sink for 10-20 s, and a
    film on the surface that spreads and fades. Soft sprites, cheap.

Everything is a function of cg.time, so slow motion and demos replay it; time
going back (a seek) clears it.

=============================================================================
*/

#define STAIN_MAX 512
#define STAIN_VERTS 16
#define DRIP_MAX 32
#define DYE_MAX 512
#define FILM_MAX 32
#define WET_MAX 2048
#define WET_WORDS (WET_MAX / 32)
#define WET_QUEUE 4096  // the stains in the order they were made (CG_GoreOldestWet)

#define STAIN_FADE_TIME 1000
// liquid gore stains (the stain layer) leave slowly: they thin out, the
// thin edges first, and dry on the way
#define WET_FADE_TIME 5000
#define STAIN_DRY_DELAY 1500
#define STAIN_DRY_TAU 12000.0f
// the renderer keeps the stain layer (FX-25): a stain whose shape has
// settled is looked at again this often (its colour changes slowly), in a
// window of slots that sweeps the ring, so the rows it changes are together
#define WET_REFRESH 100

typedef enum {
    STAIN_SPLAT,
    STAIN_RUN,
    STAIN_BEAD  // the drop at the head of a run: same quad, a fixed size texture that follows the head
} stainKind_t;

typedef struct {
    int time;  // shows from here
    int life;
    stainKind_t kind;
    qhandle_t shader;
    float light;
    float grow0;   // splat: texture scale grows from grow0 to 1 ... (bead: its radius over the run's half width)
    int growTime;  // ... in this long
    float width;   // run: half width
    float len;     // run: full length ...
    int runTime;   // ... reached in this long
    int numVerts;
    vec3_t xyz[STAIN_VERTS];
    float lu[STAIN_VERTS], lv[STAIN_VERTS];  // splat: -1..1 both; run: across -1..1, along in units
} goreStain_t;

typedef struct {
    vec3_t origin, normal;
    float radius, light;
    int next, end;
} goreDrip_t;

typedef struct {
    vec3_t origin, vel;
    int time, life;
    float r0, r1, alpha, rotation, light;
    float top, floor;
} goreDye_t;

typedef struct {
    vec3_t origin;
    int time, life;
    float r0, r1, alpha, rotation, light;
} goreFilm_t;

/*
FX-17: the wet film over a stain (liquid gore, cg_goreQuality): one per
splat, run or bead, with what it takes to draw it where the stain is.
*/
typedef struct {
    stainKind_t kind;
    qhandle_t shader;
    int time, life;
    vec3_t origin, normal, u, v;  // u, v: unit axes of the stain's texture
    float radius;                 // splat: half size; run: half width
    float grow0;                  // splat: like the stain; bead: its size in half widths
    int growTime;
    float len, bead;              // run: length, and how far its quad reaches past it
    int runTime;
    float thickness;
    // run: what happens where it stops (RUN_END_*), and where
    int endAction;
    vec3_t endPos, endNormal;
    float light;
    int serial;  // the order it was made in
    int drainTime;  // a wall splat with runs: how long it drains into them (0: it does not)
    qboolean trail;  // left by a blob running down a wall: a stretch of it (CG_GoreTrail)
    vec3_t start;    // trail: where the stretch began (origin is its middle, v along it, len its length)
    vec3_t heading;  // trail: the way it set off (zero until it has one)
    int changed;     // trail: when it last grew (sent again then)
    // what the renderer keeps of it (FX-25): thickness, dryness, wetness and
    // drain as last sent, when (0: never), and the age from which only its
    // colour changes, slowly
    byte sent[5];
    int sentTime;
    int settle;
    // FX-42: its life as made (the budget may shorten life later), and
    // whether it lies in water (known once sent): no wet sheen there
    int wetLife;
    qboolean submergedKnown, submerged;
} goreWet_t;

enum { RUN_END_NONE, RUN_END_DRIP, RUN_END_POOL };

static struct {
    qhandle_t splat[4], streak[3], bead, puddle[2], dyeShader, film;
    goreStain_t stains[STAIN_MAX];
    int stainHead, stainCount;
    goreDrip_t drips[DRIP_MAX];
    goreDye_t dye[DYE_MAX];
    int dyeNext;
    goreFilm_t films[FILM_MAX];
    int filmNext;
    goreWet_t wets[WET_MAX];
    int wetNext;
    unsigned int wetUsed[WET_WORDS];  // a bit for each slot in use
    // the stains in the order they were made, oldest first (slot and serial:
    // one whose slot went to a newer stain is skipped)
    unsigned short wetQueueSlot[WET_QUEUE];
    int wetQueueSerial[WET_QUEUE];
    int wetQueueHead, wetQueueTail, wetSerial;
    int wetLive, wetMax;  // stains not fading yet, and cg_goreMaxStains (last frame)
    int wetTotal;         // all of them, fading too
    int lastTime;
    int capsTime, caps;
    // the renderer's copy of the stain layer is up to date (FX-25)
    qboolean wetSynced;
    int refreshPos, refreshTime;
} gs;

void CG_GoreStainRegister(void) {
    int i;

    for (i = 0; i < 4; i++) {
        gs.splat[i] = trap_R_RegisterShader(va("gore/splat%d", i + 1));
    }
    for (i = 0; i < 3; i++) {
        gs.streak[i] = trap_R_RegisterShader(va("gore/streak%d", i + 1));
    }
    gs.bead = trap_R_RegisterShader("gore/bead");
    for (i = 0; i < 2; i++) {
        gs.puddle[i] = trap_R_RegisterShader(va("gore/puddle%d", i + 1));
    }
    gs.dyeShader = trap_R_RegisterShader("gore/dye");
    gs.film = trap_R_RegisterShader("gore/film");
    gs.wetSynced = qfalse;  // a new renderer or cgame: the renderer starts over
}

void CG_GoreStainClear(void) {
    gs.stainHead = gs.stainCount = 0;
    memset(gs.drips, 0, sizeof(gs.drips));
    memset(gs.dye, 0, sizeof(gs.dye));
    memset(gs.films, 0, sizeof(gs.films));
    memset(gs.wets, 0, sizeof(gs.wets));
    memset(gs.wetUsed, 0, sizeof(gs.wetUsed));
    gs.wetQueueHead = gs.wetQueueTail = 0;
    gs.dyeNext = gs.filmNext = gs.wetNext = 0;
    gs.lastTime = 0;
    gs.wetSynced = qfalse;
    CG_GoreFluidClear();
}

#define WET_FOR_USED(i) for (i = CG_GoreNextBit(gs.wetUsed, WET_WORDS, 0); i >= 0; i = CG_GoreNextBit(gs.wetUsed, WET_WORDS, i + 1))

static qboolean CG_GoreWetLive(const goreWet_t* w) {
    return (qboolean)(w->shader && w->life - (cg.time - w->time) > WET_FADE_TIME);
}

/* The queue has filled up with stains long gone: made again from those left. */
static void CG_GoreWetQueueRebuild(void) {
    int i, j, n = 0;

    WET_FOR_USED(i) {
        if (!CG_GoreWetLive(&gs.wets[i])) {
            continue;
        }
        // insertion by serial: rare, and a few hundred at most
        for (j = n; j > 0 && gs.wetQueueSerial[j - 1] > gs.wets[i].serial; j--) {
            gs.wetQueueSlot[j] = gs.wetQueueSlot[j - 1];
            gs.wetQueueSerial[j] = gs.wetQueueSerial[j - 1];
        }
        gs.wetQueueSlot[j] = (unsigned short)i;
        gs.wetQueueSerial[j] = gs.wets[i].serial;
        n++;
    }
    gs.wetQueueHead = 0;
    gs.wetQueueTail = n;
}

/* The oldest stain that is not fading yet (by the order they were made), -1 for none. */
static int CG_GoreOldestWet(void) {
    while (gs.wetQueueHead != gs.wetQueueTail) {
        int k = gs.wetQueueHead % WET_QUEUE;
        goreWet_t* w = &gs.wets[gs.wetQueueSlot[k]];

        if (w->serial == gs.wetQueueSerial[k] && CG_GoreWetLive(w)) {
            return gs.wetQueueSlot[k];
        }
        gs.wetQueueHead++;  // gone or fading: it never comes back
    }
    return -1;
}

/*
FX-25: the stain to fade early when over cg_goreMaxStains: the smallest of
the oldest few (a dot of a trail before the big splat it lies by), so the
big stains keep their whole life. -1 for none.
*/
#define WET_EVICT_LOOK 48
static int CG_GoreWetToFade(void) {
    int k, n = 0, best = -1;
    float area, bestArea = 0.0f;

    if (CG_GoreOldestWet() < 0) {
        return -1;
    }
    for (k = gs.wetQueueHead; k != gs.wetQueueTail && n < WET_EVICT_LOOK; k++) {
        int q = k % WET_QUEUE;
        goreWet_t* w = &gs.wets[gs.wetQueueSlot[q]];

        if (w->serial != gs.wetQueueSerial[q] || !CG_GoreWetLive(w)) {
            continue;
        }
        n++;
        area = w->kind == STAIN_SPLAT && !w->trail ? w->radius * w->radius : w->radius * (w->len + w->radius);
        if (best < 0 || area < bestArea) {
            best = gs.wetQueueSlot[q];
            bestArea = area;
        }
    }
    return best;
}

static goreWet_t* CG_GoreAllocWet(stainKind_t kind, qhandle_t shader, int time, int life, const vec3_t origin,
                                  const vec3_t normal, const vec3_t u, const vec3_t v) {
    goreWet_t* w;
    int i;

    if (!CG_GoreStainLayerOn()) {
        return NULL;
    }
    // far over cg_goreMaxStains (a huge burst in one frame): no new stain
    // rather than an old one gone at once
    if ((gs.wetMax && gs.wetLive >= gs.wetMax + gs.wetMax / 4) || gs.wetTotal >= WET_MAX - 64) {
        return NULL;
    }
    gs.wetLive++;
    gs.wetTotal++;
    // a free slot from the ring on; the oldest stains are faded out early
    // (CG_GoreDrawWets) long before the ring has to take a live one
    for (i = 0; i < WET_MAX; i++) {
        w = &gs.wets[(gs.wetNext + i) % WET_MAX];
        if (!w->shader) {
            break;
        }
    }
    if (i == WET_MAX) {
        i = 0;
    }
    w = &gs.wets[(gs.wetNext + i) % WET_MAX];
    gs.wetUsed[((gs.wetNext + i) % WET_MAX) >> 5] |= 1u << (((gs.wetNext + i) % WET_MAX) & 31);
    if (gs.wetQueueTail - gs.wetQueueHead >= WET_QUEUE) {
        CG_GoreWetQueueRebuild();
    }
    gs.wetQueueSlot[gs.wetQueueTail % WET_QUEUE] = (unsigned short)((gs.wetNext + i) % WET_MAX);
    gs.wetQueueSerial[gs.wetQueueTail % WET_QUEUE] = ++gs.wetSerial;
    gs.wetQueueTail++;
    gs.wetNext = (gs.wetNext + i + 1) % WET_MAX;
    memset(w, 0, sizeof(*w));
    w->serial = gs.wetSerial;
    w->kind = kind;
    w->shader = shader;
    w->time = time;
    // never so short that it cannot run, dry and thin out
    w->life = life < 3 * WET_FADE_TIME ? 3 * WET_FADE_TIME : life;
    w->wetLife = w->life;
    VectorCopy(origin, w->origin);
    VectorCopy(normal, w->normal);
    VectorCopy(u, w->u);
    VectorCopy(v, w->v);
    return w;
}

/* MARKF_OPAQUE when cg_goreMask is on and the renderer can do it.
   cg_goreMask: 0 off, 1 always, 2 only during demo playback (default). */
int CG_GoreMarkFlags(void) {
    if (!cg_goreMask.integer || (cg_goreMask.integer == 2 && !cg.demoPlayback)) {
        return 0;
    }
    if (gs.capsTime != cg.time || !gs.capsTime) {
        gs.capsTime = cg.time;
        gs.caps = (int)trap_Cvar_VariableValue("r_markCaps");
    }
    return (gs.caps & 1) ? MARKF_OPAQUE : 0;
}

static qboolean CG_GoreStainsOn(void) {
    return (qboolean)(cg_goreMarkTime.integer > 0 || cg_goreRun.integer);
}

static int CG_GoreStainLife(void) {
    return cg_goreMarkTime.integer > 0 ? cg_goreMarkTime.integer : cg_impactMarkTime.integer;
}

/* What stops a drop at a trace hit: MARKPROBE_*, or -1 when it is not asked. */
int CG_GoreSurfaceAt(const vec3_t point, const vec3_t normal) {
    vec3_t a1, a2, pts[4], proj, buf[16];
    markFragment_t frags[2];
    int i;

    if (!CG_GoreMarkFlags()) {
        return -1;
    }
    // the winding CG_ImpactMark uses: a1 = normal x a2
    PerpendicularVector(a1, normal);
    CrossProduct(a1, normal, a2);
    for (i = 0; i < 3; i++) {
        pts[0][i] = point[i] + normal[i] - 0.75f * a1[i] - 0.75f * a2[i];
        pts[1][i] = point[i] + normal[i] + 0.75f * a1[i] - 0.75f * a2[i];
        pts[2][i] = point[i] + normal[i] + 0.75f * a1[i] + 0.75f * a2[i];
        pts[3][i] = point[i] + normal[i] - 0.75f * a1[i] + 0.75f * a2[i];
    }
    VectorScale(normal, -5.0f, proj);
    return trap_CM_MarkFragments(4 | MARKF_PROBE, (void*)pts, proj, 16, buf[0], 2, frags);
}

/*
A droplet hit the hole of a grate: carry it on from the far side of the
brush with its velocity. qfalse when there is no way through.
*/
qboolean CG_GorePassThrough(localEntity_t* le, const trace_t* trace, const vec3_t from, const vec3_t to) {
    vec3_t dir, p, vel;
    int k;

    VectorSubtract(to, from, dir);
    if (VectorNormalize(dir) < 0.001f) {
        return qfalse;
    }
    for (k = 1; k <= 24; k++) {
        VectorMA(trace->endpos, (float)k, dir, p);
        if (!(CG_PointContents(p, 0) & CONTENTS_SOLID)) {
            BG_EvaluateTrajectoryDelta(&le->pos, cg.time, vel);
            VectorCopy(p, le->pos.trBase);
            VectorCopy(vel, le->pos.trDelta);
            le->pos.trTime = cg.time;
            VectorCopy(p, le->refEntity.origin);
            return qtrue;
        }
    }
    return qfalse;
}

static goreStain_t* CG_GoreAllocStain(void) {
    goreStain_t* s;

    if (gs.stainCount == STAIN_MAX) {
        s = &gs.stains[gs.stainHead];
        gs.stainHead = (gs.stainHead + 1) % STAIN_MAX;
    } else {
        s = &gs.stains[(gs.stainHead + gs.stainCount) % STAIN_MAX];
        gs.stainCount++;
    }
    memset(s, 0, sizeof(*s));
    return s;
}

/*
Project a quad (origin + u*[u0,u1] + v*[v0,v1]) onto the world like
CG_ImpactMark and keep each fragment as a stain like `tmpl`, with its local
coordinates (divided by uScale, vScale).
*/
static int CG_GoreProject(const goreStain_t* tmpl, const vec3_t origin, const vec3_t normal, const vec3_t u,
                          const vec3_t v, float u0, float u1, float v0, float v1, float uScale, float vScale,
                          float depth) {
    vec3_t pts[4], proj, markPoints[384];
    markFragment_t frags[128], *mf;
    goreStain_t* s;
    int i, j, n, life, made = 0;

    life = CG_GoreStainLife();
    if (!cg_addMarks.integer || life <= 0 || !tmpl->shader) {
        return 0;
    }
    for (i = 0; i < 3; i++) {
        pts[0][i] = origin[i] + u0 * u[i] + v0 * v[i];
        pts[1][i] = origin[i] + u1 * u[i] + v0 * v[i];
        pts[2][i] = origin[i] + u1 * u[i] + v1 * v[i];
        pts[3][i] = origin[i] + u0 * u[i] + v1 * v[i];
    }
    VectorScale(normal, -depth, proj);
    n = trap_CM_MarkFragments(4 | CG_GoreMarkFlags(), (void*)pts, proj, 384, markPoints[0], 128, frags);

    for (i = 0, mf = frags; i < n; i++, mf++) {
        if (mf->numPoints < 3 || mf->numPoints > STAIN_VERTS) {
            continue;
        }
        s = CG_GoreAllocStain();
        *s = *tmpl;
        s->life = life;
        made++;
        s->numVerts = mf->numPoints;
        for (j = 0; j < mf->numPoints; j++) {
            vec3_t d;

            VectorCopy(markPoints[mf->firstPoint + j], s->xyz[j]);
            VectorSubtract(s->xyz[j], origin, d);
            s->lu[j] = DotProduct(d, u) / uScale;
            s->lv[j] = DotProduct(d, v) / vScale;
        }
    }
    return made;
}

static goreWet_t* CG_GoreSplat(qhandle_t shader, const vec3_t origin, const vec3_t normal, float orientation, float radius,
                               float light, float grow0, int growTime, int delay) {
    vec3_t axis[3];
    goreStain_t tmpl;
    goreWet_t* w = NULL;

    VectorNormalize2(normal, axis[0]);
    PerpendicularVector(axis[1], axis[0]);
    RotatePointAroundVector(axis[2], axis[0], axis[1], orientation);
    CrossProduct(axis[0], axis[2], axis[1]);

    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.kind = STAIN_SPLAT;
    tmpl.shader = shader;
    tmpl.time = cg.time + delay;
    tmpl.light = light;
    tmpl.grow0 = grow0;
    tmpl.growTime = growTime;
    if (CG_GoreProject(&tmpl, origin, normal, axis[1], axis[2], -radius, radius, -radius, radius, radius, radius, 20.0f)) {
        w = CG_GoreAllocWet(STAIN_SPLAT, shader, tmpl.time, CG_GoreStainLife(), origin, axis[0], axis[1], axis[2]);

        if (w) {
            w->radius = radius;
            w->grow0 = grow0;
            w->growTime = growTime;
            w->thickness = (shader == gs.puddle[0] || shader == gs.puddle[1]) ? 1.5f : growTime >= 900 ? 1.25f : growTime >= 250 ? 1.0f : 0.8f;
            w->light = light;
        }
    }
    return w;
}

/*
FX-25: a blob of liquid blood stuck to a surface soaks in where it is: it
leaves its blood there as a thick stain the size of the blob, spreading a
little while the blob shrinks into it (growTime), so the stain keeps the
blob's amount of blood and its tone.
*/
void CG_GoreSoak(const vec3_t origin, const vec3_t normal, float radius, float light, int growTime) {
    qhandle_t shader = gs.puddle[rand() & 1];
    goreWet_t* w;

    if (!cg_addMarks.integer || !shader || CG_GoreUnderWater(origin)) {
        return;
    }
    if (CG_GoreStainsOn()) {
        w = CG_GoreSplat(shader, origin, normal, random() * 360.0f, radius, light, 0.6f, growTime, 0);
    } else if (cg_impactMarkTime.integer > 0) {
        // the stock marks' time, the stain layer only (as CG_GoreStainMark)
        vec3_t axis[3];

        VectorNormalize2(normal, axis[0]);
        PerpendicularVector(axis[1], axis[0]);
        RotatePointAroundVector(axis[2], axis[0], axis[1], random() * 360.0f);
        CrossProduct(axis[0], axis[2], axis[1]);
        w = CG_GoreAllocWet(STAIN_SPLAT, shader, cg.time, cg_impactMarkTime.integer, origin, axis[0], axis[1], axis[2]);
        if (w) {
            w->radius = radius;
            w->grow0 = 0.6f;
            w->growTime = growTime;
        }
    } else {
        return;
    }
    if (w) {
        w->thickness = 1.4f;
    }
}

/*
FX-27: what a blob of blood running down a wall leaves, one stain a
stretch: a band as wide as the blob from where the stretch began to the
blob, round at both ends (fluid_wet_fp), that grows as the blob runs on. A
new stretch begins when this one is long, bends away from the way it goes,
gets onto another wall or the blob has thinned. The blob keeps the stretch
it is on in slot and serial (0 0: none yet); it replaces the dozens of
overlapping marks a run used to leave, one every few units.
*/
#define TRAIL_STRETCH 40.0f  // longest stretch
#define TRAIL_BEND 0.97f     // cosine of the most a stretch bends
void CG_GoreTrail(int* slot, int* serial, const vec3_t pos, const vec3_t normal, float radius, float light) {
    goreWet_t* w = NULL;
    vec3_t along, axis[3], off, start;
    float len;
    int life;

    VectorCopy(pos, start);
    if (!cg_addMarks.integer || !CG_GoreFluidOn()) {
        return;
    }
    if (*slot >= 0 && *slot < WET_MAX && gs.wets[*slot].serial == *serial && CG_GoreWetLive(&gs.wets[*slot])) {
        w = &gs.wets[*slot];
        VectorSubtract(pos, w->start, along);
        len = VectorNormalize(along);
        if (len > TRAIL_STRETCH || DotProduct(normal, w->normal) < 0.98f || radius < 0.75f * w->radius ||
            (len > w->radius && DotProduct(along, w->heading) < TRAIL_BEND && VectorLengthSquared(w->heading) > 0.5f)) {
            // a new stretch from the end of this one (on the same wall)
            if (DotProduct(normal, w->normal) >= 0.98f) {
                VectorMA(w->start, w->len, w->v, start);
            }
            w = NULL;
        } else if (len > w->len) {
            // the stretch grows to the blob
            VectorMA(w->start, 0.5f * len, along, w->origin);
            if (len > 0.5f * w->radius) {
                VectorCopy(along, w->v);
                CrossProduct(w->normal, w->v, w->u);
            }
            if (len > 2.0f * w->radius && VectorLengthSquared(w->heading) < 0.5f) {
                VectorCopy(along, w->heading);
            }
            w->len = len;
            w->changed = cg.time;
            return;
        } else {
            return;
        }
    }

    VectorMA(pos, 2.0f, normal, off);
    if (CG_GoreUnderWater(off)) {
        return;
    }
    life = CG_GoreStainsOn() ? CG_GoreStainLife() : cg_impactMarkTime.integer;
    if (life <= 0) {
        return;
    }
    // down the wall until it has a way of its own
    VectorNormalize2(normal, axis[0]);
    VectorSet(axis[2], 0, 0, -1);
    VectorMA(axis[2], -DotProduct(axis[2], axis[0]), axis[0], axis[2]);
    if (VectorNormalize(axis[2]) < 0.1f) {
        PerpendicularVector(axis[2], axis[0]);
    }
    CrossProduct(axis[0], axis[2], axis[1]);
    VectorSubtract(pos, start, along);
    len = VectorNormalize(along);
    if (len > 0.5f * radius) {
        VectorCopy(along, axis[2]);
        CrossProduct(axis[0], axis[2], axis[1]);
    }
    VectorMA(start, 0.5f * len, along, off);
    w = CG_GoreAllocWet(STAIN_SPLAT, gs.puddle[rand() & 1], cg.time, life, off, axis[0], axis[1], axis[2]);
    if (!w) {
        *slot = -1;
        return;
    }
    w->trail = qtrue;
    VectorCopy(start, w->start);
    w->len = len;
    w->radius = radius;
    w->grow0 = 1.0f;
    w->thickness = 1.0f;  // the blob's own blood, not a thin spatter
    w->light = light;
    w->changed = cg.time;
    *slot = (int)(w - gs.wets);
    *serial = w->serial;
}

#define RUN_CHECK 14.0f  // how often a run looks for its wall
#define RUN_BISECT 4      // halvings of the last gap: the wall's end to within RUN_CHECK / 16

/* Is there wall (facing `normal`) under the run `s` units down from `start`? */
static qboolean CG_GoreRunWall(const vec3_t start, const vec3_t normal, const vec3_t down, float s) {
    vec3_t p, a, b;
    trace_t tr;

    VectorMA(start, s, down, p);
    VectorMA(p, 3.0f, normal, a);
    VectorMA(p, -3.0f, normal, b);
    CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID);
    return (qboolean)(tr.fraction < 1.0f && !tr.startsolid && DotProduct(tr.plane.normal, normal) >= 0.9f);
}

/*
How far blood can run from `start` down the wall: it stops where the wall
ends (an edge or an opening), turns (a corner) or something is in the way.
One trace along the wall finds what is in the way (a floor, a ledge, a
corner); the wall is looked for every RUN_CHECK units up to there, and where
it is gone the last gap is halved down to where it ends.
*/
static float CG_GoreRunLength(const vec3_t start, const vec3_t normal, const vec3_t down, float want) {
    vec3_t a, b;
    trace_t tr;
    float reach, good, bad, s;
    int i;

    VectorMA(start, 1.0f, normal, a);
    VectorMA(a, want, down, b);
    CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID);
    if (tr.startsolid) {
        return 0.0f;
    }
    reach = tr.fraction < 1.0f ? tr.fraction * want - 0.5f : want;  // floor, ledge or corner
    if (reach <= 0.0f) {
        return 0.0f;
    }

    for (good = 0.0f; good < reach; good = s) {
        s = good + RUN_CHECK < reach ? good + RUN_CHECK : reach;
        if (!CG_GoreRunWall(start, normal, down, s)) {
            // the wall ends or bends between good and s
            bad = s;
            for (i = 0; i < RUN_BISECT; i++) {
                s = 0.5f * (good + bad);
                if (CG_GoreRunWall(start, normal, down, s)) {
                    good = s;
                } else {
                    bad = s;
                }
            }
            return good;
        }
    }
    return reach;
}

/*
Where a liquid gore run stops: on a floor it spreads into a small pool, at
an edge or an overhang it keeps dripping; against a corner or an obstacle it
just stops.
*/
static void CG_GoreRunEnd(goreWet_t* w, const vec3_t start, const vec3_t normal, const vec3_t down, float len) {
    vec3_t end, a, b;
    trace_t tr;

    w->endAction = RUN_END_NONE;
    VectorMA(start, len, down, end);
    VectorMA(end, 1.5f, normal, a);
    VectorMA(a, 10.0f, down, b);
    b[2] -= 4.0f;
    CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID);
    if (tr.fraction < 1.0f && !tr.startsolid && tr.plane.normal[2] > 0.7f) {
        w->endAction = RUN_END_POOL;
        VectorCopy(tr.endpos, w->endPos);
        VectorCopy(tr.plane.normal, w->endNormal);
        return;
    }
    // does the wall go on below the end?
    VectorMA(end, 6.0f, down, a);
    VectorMA(a, 3.0f, normal, b);
    VectorMA(a, -3.0f, normal, a);
    CG_Trace(&tr, b, NULL, NULL, a, -1, CONTENTS_SOLID);
    if (tr.fraction == 1.0f && !tr.startsolid) {
        w->endAction = RUN_END_DRIP;
        VectorCopy(end, w->endPos);
        VectorCopy(normal, w->endNormal);
    }
}

static void CG_GoreAddDrip(const vec3_t origin, const vec3_t normal, float radius, float light);

/* Runs down a wall from a splat; returns how long the longest of them crawls (0: none). */
static int CG_GoreRuns(const vec3_t origin, const vec3_t normal, float radius, float light, int kind) {
    vec3_t down, across, start;
    float len, want, width, off, bead;
    int i, n, runTime, longest = 0;
    goreStain_t tmpl;

    // gravity along the wall
    VectorSet(down, 0, 0, -1);
    VectorMA(down, normal[2], normal, down);
    if (VectorNormalize(down) < 0.3f) {
        return 0;
    }
    CrossProduct(normal, down, across);

    if (kind == GORE_STAIN_DROP) {
        if (radius < 6.0f || random() > 0.25f) {
            return 0;
        }
        n = 1;
    } else {
        n = 1 + (int)(radius / 8.0f) + (rand() & 1);
        if (n > 4) {
            n = 4;
        }
    }

    for (i = 0; i < n; i++) {
        off = crandom() * radius * 0.55f;
        VectorMA(origin, off, across, start);
        VectorMA(start, radius * (0.1f + 0.25f * random()), down, start);
        want = (kind == GORE_STAIN_DROP ? 10.0f : 18.0f) + radius * (1.2f + 1.8f * random());
        if (want > 96.0f) {
            want = 96.0f;
        }
        if (CG_GoreFluidOn() && kind != GORE_STAIN_DROP) {
            // liquid gore: a thick run goes on down to the floor or a ledge
            want = 40.0f + radius * (5.0f + 4.0f * random());
            if (want > 256.0f) {
                want = 256.0f;
            }
        }
        len = CG_GoreRunLength(start, normal, down, want);
        if (len < 6.0f) {
            continue;
        }
        width = 1.0f + radius * (0.08f + 0.07f * random());
        if (width > 3.5f) {
            width = 3.5f;
        }
        // drips slow down: about 30 units a second at first
        runTime = (int)(len * 35.0f * (0.8f + 0.5f * random()));
        if (runTime < 1000) {
            runTime = 1000;
        } else if (runTime > 3000) {
            runTime = 3000;
        }
        if (CG_GoreFluidOn()) {
            // the more blood, the faster it runs (units a second)
            float speed = (12.0f + 5.0f * width * width) * (0.8f + 0.4f * random());

            runTime = (int)(len * 1000.0f / speed);
            if (runTime < 1200) {
                runTime = 1200;
            } else if (runTime > 9000) {
                runTime = 9000;
            }
        }
        memset(&tmpl, 0, sizeof(tmpl));
        tmpl.kind = STAIN_RUN;
        tmpl.shader = gs.streak[rand() % 3];
        tmpl.time = cg.time + 80 + (rand() & 255);
        tmpl.light = light;
        tmpl.len = len;
        tmpl.width = width;
        tmpl.runTime = runTime;
        // the quad reaches a bead past the end, the body texture is clear there
        bead = 1.5f + 0.4f * random();
        if (CG_GoreProject(&tmpl, start, normal, across, down, -width * bead, width * bead, 0.0f, len + width * bead,
                           width, 1.0f, 8.0f)) {
            goreWet_t* w = CG_GoreAllocWet(STAIN_RUN, tmpl.shader, tmpl.time, CG_GoreStainLife(), start, normal, across, down);

            if (w) {
                if (runTime > longest) {
                    longest = runTime;
                }
                w->radius = width;
                w->len = len;
                w->bead = bead;
                w->runTime = runTime;
                w->thickness = 0.6f;
                w->light = light;
                CG_GoreRunEnd(w, start, normal, down, len);
                if (gs.bead) {
                    goreWet_t* b = CG_GoreAllocWet(STAIN_BEAD, gs.bead, tmpl.time, CG_GoreStainLife(), start, normal, across, down);

                    if (b) {
                        *b = *w;
                        b->kind = STAIN_BEAD;
                        b->shader = gs.bead;
                        b->thickness = 0.9f;
                    }
                }
            }
        }
        if (gs.bead) {
            tmpl.kind = STAIN_BEAD;
            tmpl.shader = gs.bead;
            tmpl.grow0 = bead;
            CG_GoreProject(&tmpl, start, normal, across, down, -width * bead, width * bead, 0.0f, len + width * bead,
                           width, 1.0f, 8.0f);
        }
    }
    return longest;
}

static void CG_GoreAddDrip(const vec3_t origin, const vec3_t normal, float radius, float light) {
    int i, oldest;

    oldest = 0;
    for (i = 0; i < DRIP_MAX; i++) {
        if (gs.drips[i].end <= cg.time) {
            break;
        }
        if (gs.drips[i].end < gs.drips[oldest].end) {
            oldest = i;
        }
    }
    if (i == DRIP_MAX) {
        i = oldest;
    }
    VectorCopy(origin, gs.drips[i].origin);
    VectorCopy(normal, gs.drips[i].normal);
    gs.drips[i].radius = radius;
    gs.drips[i].light = light;
    gs.drips[i].next = cg.time + 300 + (rand() & 511);
    gs.drips[i].end = cg.time + 2000 + (int)(radius * 150.0f) + (rand() & 1023);
}

/*
A blood mark from cg_gore: a drop (kind GORE_STAIN_DROP), a chunk or the
pool under a body. With the FX-16 cvars at their defaults this is the FX-07
mark through CG_ImpactMark, only kept off see-through surfaces (cg_goreMask).
*/
void CG_GoreStainMark(qhandle_t shader, const vec3_t origin, const vec3_t normal, float radius, float light, int kind) {
    float orientation = random() * 360.0f;
    goreWet_t* splat = NULL;
    qboolean trail = (qboolean)(kind == GORE_STAIN_TRAIL);
    vec3_t off;

    if (trail) {
        kind = GORE_STAIN_DROP;
    }

    // under water blood does not stain: it dissolves
    VectorMA(origin, 2.0f, normal, off);
    if (CG_GoreUnderWater(off)) {
        CG_GoreWaterPuff(off, normal, kind == GORE_STAIN_DROP ? 0.6f : 2.0f, light);
        return;
    }

    if (!CG_GoreStainsOn()) {
        // with liquid gore (or cg_goreStainLayer) the stain layer draws it
        // (lit, merged with the others)
        if (!CG_GoreStainLayerOn()) {
            // FX-25: it multiplies the surface (lit by it, gore.shader): the
            // colour is how much it takes away, and fades out (not the alpha)
            CG_ImpactMarkEx(shader, origin, normal, orientation, 0.9f, 0.97f, 0.97f, 1, qfalse, radius, qfalse,
                            CG_GoreMarkFlags());
        } else if (cg_addMarks.integer && cg_impactMarkTime.integer > 0) {
            vec3_t axis[3];
            goreWet_t* w;

            // the axes CG_ImpactMark gives its texture
            VectorNormalize2(normal, axis[0]);
            PerpendicularVector(axis[1], axis[0]);
            RotatePointAroundVector(axis[2], axis[0], axis[1], orientation);
            CrossProduct(axis[0], axis[2], axis[1]);
            w = CG_GoreAllocWet(STAIN_SPLAT, shader, cg.time, cg_impactMarkTime.integer, origin, axis[0], axis[1], axis[2]);
            if (w) {
                w->radius = radius;
                w->grow0 = 0.6f;
                w->growTime = 200;
                w->thickness = trail ? 1.2f : kind == GORE_STAIN_DROP ? 0.8f : 1.1f;
            }
        }
        return;
    }
    if (!cg_addMarks.integer) {
        return;
    }

    // organic splats in several shapes and sizes
    if (gs.splat[0]) {
        shader = gs.splat[rand() & 3];
        radius *= 1.1f + 0.5f * random();  // their body is smaller than the stock marks'
    }
    switch (kind) {
        case GORE_STAIN_DROP: splat = CG_GoreSplat(shader, origin, normal, orientation, radius, light, 0.7f, 120, 0); break;
        case GORE_STAIN_CHUNK: splat = CG_GoreSplat(shader, origin, normal, orientation, radius, light, 0.55f, 250, 0); break;
        default: splat = CG_GoreSplat(shader, origin, normal, orientation, radius, light, 0.3f, 900, 0); break;
    }
    if (trail) {
        // FX-25: the blob's own blood, not a thin spatter
        if (splat) {
            splat->thickness = 1.2f;
        }
        return;
    }

    if (!cg_goreRun.integer) {
        return;
    }
    if (normal[2] > 0.7f) {
        if (kind != GORE_STAIN_DROP && gs.puddle[0]) {
            float r = radius * (kind == GORE_STAIN_POOL ? 1.1f : 0.75f);

            CG_GoreSplat(gs.puddle[rand() & 1], origin, normal, random() * 360.0f, r, light, 0.15f,
                         kind == GORE_STAIN_POOL ? 4500 : 2500, 150);
        }
    } else if (normal[2] > -0.7f) {
        if (gs.streak[0]) {
            // FX-25: a wall splat drains top down into its runs
            int runTime = CG_GoreRuns(origin, normal, radius, light, kind);

            if (splat && runTime) {
                splat->drainTime = runTime;
            }
        }
    } else if (kind != GORE_STAIN_DROP || random() < 0.3f) {
        CG_GoreAddDrip(origin, normal, radius, light);
    }
}

/*
=============================================================================

BLOOD IN WATER

=============================================================================
*/

qboolean CG_GoreWaterOn(void) {
    return (qboolean)(cg_goreWater.integer && gs.dyeShader && CG_GoreActive());
}

static qboolean CG_GoreInWater(const vec3_t p) {
    int c = CG_PointContents(p, 0);

    return (qboolean)((c & CONTENTS_WATER) && !(c & CONTENTS_SOLID));
}

/* The height of the water surface above p (p under water). */
static float CG_GoreWaterTop(const vec3_t p) {
    vec3_t q;
    float lo, hi, mid;
    int i;

    VectorCopy(p, q);
    lo = p[2];
    for (hi = p[2] + 8.0f; hi < p[2] + 512.0f; hi += 8.0f) {
        q[2] = hi;
        if (!CG_GoreInWater(q)) {
            break;
        }
        lo = hi;
    }
    for (i = 0; i < 4; i++) {
        mid = 0.5f * (lo + hi);
        q[2] = mid;
        if (CG_GoreInWater(q)) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static void CG_GoreAddDye(const vec3_t origin, const vec3_t vel, float r0, float r1, float alpha, float light, float top) {
    goreDye_t* d;
    int i;
    vec3_t end;
    trace_t tr;

    for (i = 0; i < DYE_MAX; i++) {
        d = &gs.dye[(gs.dyeNext + i) % DYE_MAX];
        if (!d->time || cg.time >= d->time + d->life) {
            break;
        }
    }
    if (i == DYE_MAX) {
        i = 0;
    }
    d = &gs.dye[(gs.dyeNext + i) % DYE_MAX];
    gs.dyeNext = (gs.dyeNext + i + 1) % DYE_MAX;
    VectorCopy(origin, d->origin);
    VectorCopy(vel, d->vel);
    d->time = cg.time;
    d->life = 10000 + (rand() % 10000);
    d->r0 = r0;
    d->r1 = r1;
    d->alpha = alpha;
    d->rotation = random() * 360.0f;
    d->light = light;
    d->top = top;
    VectorCopy(origin, end);
    end[2] -= 512.0f;
    CG_Trace(&tr, origin, NULL, NULL, end, -1, CONTENTS_SOLID);
    d->floor = tr.endpos[2];
}

static void CG_GoreAddFilm(const vec3_t origin, float r0, float r1, float alpha, float light) {
    goreFilm_t* f = &gs.films[gs.filmNext];

    gs.filmNext = (gs.filmNext + 1) % FILM_MAX;
    VectorCopy(origin, f->origin);
    f->time = cg.time;
    f->life = 12000 + (rand() % 6000);
    f->r0 = r0;
    f->r1 = r1;
    f->alpha = alpha;
    f->rotation = random() * 360.0f;
    f->light = light;
}

/*
Blood reaching the water at `surface` with velocity `vel`: a film on top and
`amount` (about 1 for a drop, 4 for a chunk, 10 for a body) of clouds below.
*/
void CG_GoreWaterBurst(const vec3_t surface, const vec3_t vel, float amount, float light) {
    vec3_t p, v;
    float top;
    int i, n;

    if (!CG_GoreWaterOn()) {
        return;
    }
    top = surface[2];
    light *= 0.8f;
    if (amount >= 2.0f || random() < 0.35f) {
        CG_GoreAddFilm(surface, 4.0f + 3.0f * amount, 14.0f + 9.0f * amount, amount >= 2.0f ? 0.8f : 0.5f, light);
    }
    n = (int)(1.5f * amount + random());
    for (i = 0; i < n; i++) {
        VectorCopy(surface, p);
        p[0] += crandom() * 2.0f * amount;
        p[1] += crandom() * 2.0f * amount;
        p[2] -= 3.0f + random() * 4.0f * amount;
        VectorScale(vel, 0.04f, v);
        v[0] += crandom() * 6.0f;
        v[1] += crandom() * 6.0f;
        v[2] = v[2] * 0.5f - 4.0f * random();
        CG_GoreAddDye(p, v, 3.0f + amount, 10.0f + 6.0f * amount, 0.7f, light, top);
    }
}

/* One cloud left by blood already under water at p (a sinking chunk, a drop). */
void CG_GoreWaterPuff(const vec3_t p, const vec3_t vel, float amount, float light) {
    vec3_t v;

    if (!CG_GoreWaterOn() || !CG_GoreInWater(p)) {
        return;
    }
    VectorScale(vel, 0.05f, v);
    v[0] += crandom() * 5.0f;
    v[1] += crandom() * 5.0f;
    v[2] += crandom() * 3.0f;
    CG_GoreAddDye(p, v, 2.0f + 2.0f * amount, 8.0f + 7.0f * amount, 0.6f + 0.05f * amount, light * 0.8f,
                  CG_GoreWaterTop(p));
}

/* Did blood moving from `from` to `to` cross into water? Returns the entry point. */
qboolean CG_GoreWaterEntry(const vec3_t from, const vec3_t to, vec3_t surface) {
    trace_t tr;

    if (!CG_GoreWaterOn() || CG_GoreInWater(from) || !CG_GoreInWater(to)) {
        return qfalse;
    }
    CG_Trace(&tr, from, NULL, NULL, to, -1, CONTENTS_WATER);
    VectorCopy(tr.fraction < 1.0f ? tr.endpos : to, surface);
    return qtrue;
}

qboolean CG_GoreUnderWater(const vec3_t p) {
    return (qboolean)(CG_GoreWaterOn() && CG_GoreInWater(p));
}

/*
=============================================================================

PER FRAME

=============================================================================
*/

static void CG_GoreDrawStains(void) {
    polyVert_t verts[STAIN_VERTS];
    int i, j, age, fade;
    float dry, k, g, h, x, rgb[3];

    // expired stains leave from the oldest end
    while (gs.stainCount) {
        goreStain_t* s = &gs.stains[gs.stainHead];

        if (cg.time < s->time + s->life) {
            break;
        }
        gs.stainHead = (gs.stainHead + 1) % STAIN_MAX;
        gs.stainCount--;
    }

    for (i = 0; i < gs.stainCount; i++) {
        goreStain_t* s = &gs.stains[(gs.stainHead + i) % STAIN_MAX];

        age = cg.time - s->time;
        if (age < 0 || age >= s->life) {
            continue;
        }
        // FX-25: the stain multiplies the surface under it (gore.shader), so
        // it is lit by it; the vertex colour is how much it takes away: fresh
        // red, drying darker and browner. It fades out by taking less away
        dry = age < STAIN_DRY_DELAY ? 0.0f : 1.0f - (float)exp(-(age - STAIN_DRY_DELAY) / STAIN_DRY_TAU);
        fade = 255;
        if (s->life - age < STAIN_FADE_TIME) {
            fade = 255 * (s->life - age) / STAIN_FADE_TIME;
        }
        rgb[0] = (0.9f + 0.1f * dry) * fade / 255.0f;
        rgb[1] = (0.97f + 0.03f * dry) * fade / 255.0f;
        rgb[2] = (0.97f + 0.03f * dry) * fade / 255.0f;

        if (s->kind != STAIN_SPLAT) {
            x = (float)age / s->runTime;
            if (x > 1.0f) {
                x = 1.0f;
            }
            // it crawls, pausing now and then (still monotonic), and slows down
            x += 0.045f * (float)sin(6.0f * M_PI * x + (s->time & 255) * 0.0245f) * (1.0f - x);
            h = s->len * (1.0f - (float)pow(1.0f - x, 2.2f));
            if (h < 0.75f) {
                h = 0.75f;
            }
            g = 1.0f;
        } else {
            h = 1.0f;
            g = 1.0f;
            if (age < s->growTime) {
                k = (float)age / s->growTime;
                g = s->grow0 + (1.0f - s->grow0) * (1.0f - (1.0f - k) * (1.0f - k));
            }
        }

        for (j = 0; j < s->numVerts; j++) {
            VectorCopy(s->xyz[j], verts[j].xyz);
            if (s->kind == STAIN_RUN) {
                verts[j].st[0] = 0.5f + 0.5f * s->lu[j];
                verts[j].st[1] = s->lv[j] / h;
            } else if (s->kind == STAIN_BEAD) {
                // lu is in half widths, lv in units; the bead is grow0 half widths across, centred a bit above the head
                float r = s->grow0, ru = s->grow0 * s->width;

                verts[j].st[0] = 0.5f + 0.5f * s->lu[j] / r;
                verts[j].st[1] = 0.5f + (s->lv[j] - (h - 0.35f * ru)) * 0.5f / ru;
            } else {
                verts[j].st[0] = 0.5f + 0.5f * s->lu[j] / g;
                verts[j].st[1] = 0.5f + 0.5f * s->lv[j] / g;
            }
            verts[j].modulate[0] = (byte)(255.0f * rgb[0]);
            verts[j].modulate[1] = (byte)(255.0f * rgb[1]);
            verts[j].modulate[2] = (byte)(255.0f * rgb[2]);
            verts[j].modulate[3] = 255;
        }
        trap_R_AddPolyToScene(s->shader, s->numVerts, verts);
    }
}

static void CG_GoreRunDrips(void) {
    vec3_t a1, a2, p, vel;
    int i;

    for (i = 0; i < DRIP_MAX; i++) {
        goreDrip_t* d = &gs.drips[i];

        if (d->end <= cg.time) {
            continue;
        }
        while (d->next <= cg.time && d->next < d->end) {
            PerpendicularVector(a1, d->normal);
            CrossProduct(d->normal, a1, a2);
            VectorMA(d->origin, 1.5f, d->normal, p);
            VectorMA(p, crandom() * d->radius * 0.45f, a1, p);
            VectorMA(p, crandom() * d->radius * 0.45f, a2, p);
            VectorSet(vel, 0, 0, -10.0f);
            CG_GoreDrop(p, vel, 1.0f + random() * 0.8f, d->light, d->next);
            d->next += 250 + (rand() & 511);
        }
    }
}

static void CG_GoreDrawDye(void) {
    refEntity_t re;
    float t, tau, r, a, life, f;
    int i;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SPRITE;
    re.customShader = gs.dyeShader;
    AxisClear(re.axis);

    for (i = 0; i < DYE_MAX; i++) {
        goreDye_t* d = &gs.dye[i];

        if (!d->time || cg.time >= d->time + d->life || cg.time < d->time) {
            continue;
        }
        t = (cg.time - d->time) * 0.001f;
        life = d->life * 0.001f;
        tau = 1.2f;
        f = tau * (1.0f - (float)exp(-t / tau));
        r = d->r0 + (d->r1 - d->r0) * (1.0f - (float)exp(-t / 3.0f));
        VectorMA(d->origin, f, d->vel, re.origin);
        re.origin[2] -= 4.0f * t;  // sinks, slowly
        if (re.origin[2] > d->top - 0.4f * r) {
            re.origin[2] = d->top - 0.4f * r;
        }
        if (re.origin[2] < d->floor + 0.5f * r) {
            re.origin[2] = d->floor + 0.5f * r;
        }
        // thins out as it spreads, then dissolves
        a = d->alpha * (t < 0.3f ? t / 0.3f : 1.0f) * (float)pow(1.0f - t / life, 1.1f) * (float)pow(d->r0 / r, 0.35f);
        if (CG_GoreFluidOn()) {
            /* FX-17: a lit volume, clipped by the floor and the walls around it */
            CG_GoreFluidMist(re.origin, r * 1.3f, (a < 0.0f ? 0.0f : a) * 1.6f, d->light, t, i * 37, qtrue);
            continue;
        }
        re.radius = r;
        re.rotation = d->rotation + 6.0f * t;
        re.shaderRGBA[0] = re.shaderRGBA[1] = re.shaderRGBA[2] = (byte)(255.0f * d->light);
        re.shaderRGBA[3] = (byte)(255.0f * (a < 0.0f ? 0.0f : a > 1.0f ? 1.0f : a));
        VectorCopy(re.origin, re.oldorigin);
        trap_R_AddRefEntityToScene(&re);
    }
}

static void CG_GoreDrawFilms(void) {
    polyVert_t v[4];
    float t, life, r, a, s, c, ang;
    byte rgb;
    int i, j;

    for (i = 0; i < FILM_MAX; i++) {
        goreFilm_t* f = &gs.films[i];

        if (!f->time || cg.time >= f->time + f->life || cg.time < f->time) {
            continue;
        }
        t = (cg.time - f->time) * 0.001f;
        life = f->life * 0.001f;
        r = f->r0 + (f->r1 - f->r0) * (1.0f - (float)exp(-t / 4.0f));
        a = f->alpha * (t < 0.2f ? t / 0.2f : 1.0f) * (float)pow(1.0f - t / life, 1.2f);
        ang = DEG2RAD(f->rotation + 2.0f * t);
        s = (float)sin(ang) * r;
        c = (float)cos(ang) * r;
        rgb = (byte)(255.0f * f->light);
        for (j = 0; j < 4; j++) {
            float cx = (j == 0 || j == 3) ? -1.0f : 1.0f;
            float cy = (j < 2) ? -1.0f : 1.0f;

            v[j].xyz[0] = f->origin[0] + cx * c - cy * s;
            v[j].xyz[1] = f->origin[1] + cx * s + cy * c;
            v[j].xyz[2] = f->origin[2] + 0.4f;
            v[j].st[0] = 0.5f + 0.5f * cx;
            v[j].st[1] = 0.5f + 0.5f * cy;
            v[j].modulate[0] = v[j].modulate[1] = v[j].modulate[2] = rgb;
            v[j].modulate[3] = (byte)(255.0f * (a < 0.0f ? 0.0f : a));
        }
        trap_R_AddPolyToScene(gs.film, 4, v);
    }
}

/* How far a run has crawled down its length (0..len), as CG_GoreDrawStains has it. */
static float CG_GoreRunHead(int age, int runTime, int time, float len) {
    float x = (float)age / runTime, h;

    if (x > 1.0f) {
        x = 1.0f;
    }
    // it crawls, pausing now and then (still monotonic), and slows down
    x += 0.045f * (float)sin(6.0f * M_PI * x + (time & 255) * 0.0245f) * (1.0f - x);
    h = len * (1.0f - (float)pow(1.0f - x, 2.2f));
    return h < 0.75f ? 0.75f : h;
}

/* The age from which a wet film only changes colour, slowly (it has grown, crawled and drained). */
static int CG_GoreWetSettle(const goreWet_t* w) {
    int t = STAIN_DRY_DELAY + 4000;

    if (w->kind == STAIN_SPLAT) {
        t = MAX(t, w->growTime);
        if (w->drainTime) {
            t = MAX(t, w->drainTime / 4 + (int)(0.7f * (0.75f * w->drainTime + 4000.0f)));
        }
    } else {
        t = MAX(t, (int)(0.7f * w->runTime) + 4500);
        t = MAX(t, w->runTime);
    }
    return t;
}

/*
FX-17: the wet films of the stains, drying with them. FX-25: the renderer
keeps them (a slot each, the slot here); one is sent when it is new, while
it grows, crawls, drains or fades (every frame), and once settled when the
refresh window passes its slot and its colour has changed; one that is gone
is sent as freed.
*/

/*
FX-42: how wet a stain leaves the surface under it, for r_wetness (the
renderer lowers its roughness by it): the gloss level of the kind of stain
(a fresh pool on a floor glossy, a splat on a wall less, a run down it
medium) times how far it has dried.  It dries over the stain's life, in
step with cg_goreMarkTime: soaked for the first tenth, dry at 70% of it,
and the final fade takes the rest.  In 64 steps, so a settled stain is
sent again only now and then (the refresh sweep sends what changed).
*/
static byte CG_GoreSurfaceWetness(goreWet_t* w, int age, float fade) {
    float level, x, k;

    if (!w->submergedKnown) {
        vec3_t p;

        VectorMA(w->origin, 2.0f, w->normal, p);
        w->submerged = (qboolean)((trap_CM_PointContents(p, 0) & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) != 0);
        w->submergedKnown = qtrue;
    }
    if (w->submerged) {
        return 0;  // under water it is all wet already (and FX-32's look is in charge)
    }
    if (w->trail || w->kind == STAIN_RUN) {
        level = 0.6f;
    } else if (w->kind == STAIN_BEAD) {
        level = 0.8f;
    } else if (w->normal[2] > 0.7f) {
        level = 1.0f;  // a pool
    } else {
        level = 0.75f;
    }
    x = (float)age / (float)(w->wetLife > 0 ? w->wetLife : w->life);
    k = (x - 0.1f) / 0.6f;
    k = k < 0.0f ? 0.0f : k > 1.0f ? 1.0f : k;
    k = 1.0f - k * k * (3.0f - 2.0f * k);
    k *= level * fade;
    return (byte)(4 * (int)(63.0f * k + 0.5f));
}

static void CG_GoreDrawWets(void) {
    int i, n, age, live = 0, total = 0, oldest, max, window, dt;
    float wet, dry, fade, drain, k, g, h, L, code;
    vec3_t origin, u, v;
    float off[2], scale[2];
    byte bytes[5];
    qboolean resend, grown, wetSurfaces = CG_WetnessOn();

    // nearly full (cg_goreMaxStains): stains that are not fading yet
    // start to, a few a frame (the smallest of the oldest, CG_GoreWetToFade)
    WET_FOR_USED(i) {
        total++;
        live += CG_GoreWetLive(&gs.wets[i]);
    }
    if (cg_goreStats.integer >= 3) {
        int kinds[4] = {0, 0, 0, 0}, sizes[4] = {0, 0, 0, 0};

        WET_FOR_USED(i) {
            const goreWet_t* w = &gs.wets[i];

            kinds[w->trail ? 3 : w->kind]++;
            if (w->kind == STAIN_SPLAT) {
                sizes[w->radius < 2.0f ? 0 : w->radius < 4.0f ? 1 : w->radius < 8.0f ? 2 : 3]++;
            }
        }
        CG_Printf("gorewets: %d splats %d trail %d runs %d beads, splats by half size <2 %d <4 %d <8 %d more %d\n",
                  kinds[STAIN_SPLAT], kinds[3], kinds[STAIN_RUN], kinds[STAIN_BEAD], sizes[0], sizes[1], sizes[2],
                  sizes[3]);
    }
    max = cg_goreMaxStains.integer > 0 ? cg_goreMaxStains.integer : cg_goreQuality.integer >= 2 ? 1536 : 1024;
    if (max > WET_MAX * 4 / 5) {
        max = WET_MAX * 4 / 5;  // with what is fading, within the renderer's 2048
    } else if (max < 64) {
        max = 64;
    }
    gs.wetMax = max;
    gs.wetLive = live;
    gs.wetTotal = total;
    for (n = 0; n < 8 && live > max * 3 / 4; n++, live--) {
        oldest = CG_GoreWetToFade();
        if (oldest < 0) {
            break;
        }
        gs.wets[oldest].life = cg.time - gs.wets[oldest].time + WET_FADE_TIME;
    }

    // the renderer draws what it keeps; out of step (a seek, a new
    // renderer, stains back on): it forgets it all and gets it all again
    resend = (qboolean)!gs.wetSynced;
    CG_GoreFluidWetScene(resend);
    gs.wetSynced = qtrue;

    // the settled stains in this frame's part of the refresh sweep
    dt = cg.time - gs.refreshTime;
    gs.refreshTime = cg.time;
    dt = dt < 0 ? 0 : dt > WET_REFRESH ? WET_REFRESH : dt;
    window = (WET_MAX * dt + WET_REFRESH - 1) / WET_REFRESH;
    gs.refreshPos = (gs.refreshPos + window) % WET_MAX;

    WET_FOR_USED(i) {
        goreWet_t* w = &gs.wets[i];

        if (resend) {
            w->sentTime = 0;
        }
        age = cg.time - w->time;
        if (age < 0) {
            continue;
        }
        if (age >= w->life) {
            if (w->sentTime) {
                CG_GoreFluidWet(i, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0.0f);
            }
            w->shader = 0;
            gs.wetUsed[i >> 5] &= ~(1u << (i & 31));
            continue;
        }
        if (w->kind == STAIN_RUN && w->endAction != RUN_END_NONE && age >= w->runTime) {
            // the run has got to where it stops
            if (w->endAction == RUN_END_POOL) {
                CG_GoreSplat(gs.puddle[rand() & 1], w->endPos, w->endNormal, random() * 360.0f,
                             3.0f + w->radius * (2.0f + random()), w->light, 0.15f, 1500, 0);
            } else {
                CG_GoreAddDrip(w->endPos, w->endNormal, w->radius * 1.5f, w->light);
            }
            w->endAction = RUN_END_NONE;
        }
        if (w->sentTime == cg.time) {
            continue;  // time stands still (a paused demo): nothing changed
        }
        if (!w->settle) {
            w->settle = CG_GoreWetSettle(w);
        }
        grown = (qboolean)(w->trail && w->changed > w->sentTime);
        // settled and not fading yet: only in the sweep (or if never sent)
        if (w->sentTime && !grown && age >= w->settle && w->life - age >= WET_FADE_TIME &&
            (i - gs.refreshPos + WET_MAX) % WET_MAX >= window) {
            continue;
        }

        // glossy for a while, then the gloss goes faster than the colour
        wet = age < STAIN_DRY_DELAY ? 1.0f : (float)exp(-(age - STAIN_DRY_DELAY) / (STAIN_DRY_TAU * 0.5f));
        dry = age < STAIN_DRY_DELAY ? 0.0f : 1.0f - (float)exp(-(age - STAIN_DRY_DELAY) / STAIN_DRY_TAU);
        fade = 1.0f;
        if (w->life - age < WET_FADE_TIME) {
            // thinner and thinner (the edges go first, a pool shrinks),
            // drying darker and duller as it goes
            fade = (float)(w->life - age) / WET_FADE_TIME;
            fade = fade * fade * (3.0f - 2.0f * fade);
            wet *= fade;
            if (dry < 1.0f - fade) {
                dry = 1.0f - fade;
            }
        }

        if (w->trail) {
            // a band from start to the blob, round at the ends: the shape's
            // texture across, its middle stretched along (fluid_wet_fp)
            VectorCopy(w->origin, origin);
            VectorScale(w->u, w->radius, u);
            VectorScale(w->v, 0.5f * w->len + w->radius, v);
            off[0] = off[1] = 0.5f;
            scale[0] = scale[1] = 0.5f;
        } else if (w->kind == STAIN_SPLAT) {
            g = 1.0f;
            if (age < w->growTime) {
                k = (float)age / w->growTime;
                g = w->grow0 + (1.0f - w->grow0) * (1.0f - (1.0f - k) * (1.0f - k));
            }
            VectorCopy(w->origin, origin);
            VectorScale(w->u, w->radius, u);
            VectorScale(w->v, w->radius, v);
            off[0] = off[1] = 0.5f;
            scale[0] = scale[1] = 0.5f / g;
        } else {
            h = CG_GoreRunHead(age, w->runTime, w->time, w->len);
            L = w->len + w->radius * w->bead;
            VectorMA(w->origin, 0.5f * L, w->v, origin);
            VectorScale(w->u, w->radius * w->bead, u);
            VectorScale(w->v, 0.5f * L, v);
            if (w->kind == STAIN_RUN) {
                off[0] = 0.5f;
                scale[0] = 0.5f * w->bead;
                off[1] = scale[1] = 0.5f * L / h;
            } else {
                float ru = w->bead * w->radius;

                off[0] = scale[0] = 0.5f;
                off[1] = 0.5f + (0.5f * L - h + 0.35f * ru) * 0.5f / ru;
                scale[1] = 0.5f * L * 0.5f / ru;
            }
        }
        // a run drains from the top once it has stopped crawling; its bead
        // and the lower part hold the blood longest. FX-25: a wall splat
        // with runs drains top down into them, from when they start
        drain = -1.0f;
        if (w->kind == STAIN_RUN) {
            drain = (age - 0.7f * w->runTime) / 5000.0f;
            drain = drain < 0.0f ? 0.0f : drain > 0.9f ? 0.9f : drain;
        } else if (w->kind == STAIN_SPLAT && w->drainTime) {
            drain = (age - 0.25f * w->drainTime) / (0.75f * w->drainTime + 4000.0f);
            drain = drain < 0.0f ? 0.0f : drain > 0.7f ? 0.7f : drain;
        }
        code = drain < 0.0f ? 0.0f : w->kind == STAIN_RUN ? 1.0f + drain : -(1.0f + drain);
        if (w->trail) {
            code = 0.5f;  // a band (fluid_wet_fp)
        }

        // FX-25: the blood stays (it does not thin as it dries; it darkens,
        // fluid_stain_fp): only the final fade takes it away
        k = w->thickness * fade;
        bytes[0] = (byte)(127.5f * (k > 2.0f ? 2.0f : k));
        bytes[1] = (byte)(255.0f * (dry > 1.0f ? 1.0f : dry));
        bytes[2] = (byte)(255.0f * (wet > 1.0f ? 1.0f : wet < 0.0f ? 0.0f : wet));
        bytes[3] = (byte)(drain < 0.0f ? 0 : 1 + (int)(250.0f * drain));
        bytes[4] = wetSurfaces ? CG_GoreSurfaceWetness(w, age, fade) : 0;
        // its shape done growing or crawling: only when the rest has changed
        if (w->sentTime && !grown && age >= (w->kind == STAIN_SPLAT ? w->growTime : w->runTime) &&
            !memcmp(bytes, w->sent, sizeof(bytes))) {
            continue;
        }
        if (!bytes[0]) {
            // faded out to nothing before the end
            if (w->sentTime) {
                CG_GoreFluidWet(i, 0, NULL, NULL, NULL, NULL, NULL, NULL, NULL, 0.0f);
            }
            w->sentTime = 0;
            continue;
        }
        CG_GoreFluidWet(i, w->shader, origin, w->normal, u, v, off, scale, bytes, code);
        memcpy(w->sent, bytes, sizeof(bytes));
        w->sentTime = cg.time;
    }
}

void CG_AddGoreStains(void) {
    double t0 = cg_goreStats.integer ? CG_GoreMicroseconds() : 0.0;

    if (cg.time < gs.lastTime) {
        CG_GoreStainClear();  // demo seek
    }
    gs.lastTime = cg.time;

    if (gs.stainCount) {
        // with liquid gore (or cg_goreStainLayer) the stain layer of the
        // renderer draws them
        if (cg_addMarks.integer && !CG_GoreStainLayerOn()) {
            CG_GoreDrawStains();
        }
    }
    CG_GoreRunDrips();
    CG_AddGoreFluid();
    if (cg_addMarks.integer && CG_GoreStainLayerOn()) {
        double w0 = cg_goreStats.integer ? CG_GoreMicroseconds() : 0.0;

        CG_GoreDrawWets();
        if (cg_goreStats.integer) {
            CG_GoreStatsWets(CG_GoreMicroseconds() - w0);
        }
    } else {
        gs.wetSynced = qfalse;  // the renderer keeps what it had: start over when back
    }
    if (gs.dyeShader) {
        CG_GoreDrawDye();
        CG_GoreDrawFilms();
    }
    CG_GoreStatsFrame(cg_goreStats.integer ? CG_GoreMicroseconds() - t0 : 0.0);
}
