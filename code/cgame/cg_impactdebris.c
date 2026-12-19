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

/*
Impact debris (FX-41): physical sparks, chips and embers thrown by rocket,
grenade, prox and rail impacts, and (cg_impactDebrisBullets) by bullets and
shotgun pellets.  Purely cosmetic and client side.

  cg_impactDebris         0 off (default), 1 on, 2 only during demo playback
  cg_impactDebrisBullets  1: machinegun, heavy machinegun, chaingun and
                          shotgun impacts throw a few too (when the above is on)
  cg_impactDebrisScale    1: how many particles, 0.25..2
  cg_impactDebrisProfile  1: CPU time and counts; impactDebrisProfile prints
                          2: also a line per impact (to find moments in demos)
                          3: also a line per frame that put a plan off
  cg_impactDebrisTraces   128: world traces a frame at most (8..4096)

What it looks like:

- The surface that was hit picks the material, from the trace's surfaceFlags
  (SURF_METALSTEPS or a metal impact event: metal; SURF_WOODSTEPS: wood;
  SURF_DUST: dirt; SURF_SNOWSTEPS: snow; anything else: stone).  The material
  gives the chips their colour, size, bounce, friction and how they break:
  stone throws grey chips and dust, metal mostly sparks and a few dark
  fragments, wood splinters, dirt and snow soft clods that hardly bounce.
- Chips are lit once, by the light grid where they are born, tumble in the
  air (their outline narrows and widens, metal glints), bounce off walls and
  floors, slide to a stop on the floor, rest for a second or two and fade.
- Sparks are short hot streaks that skip along the floor and cool white,
  yellow, orange, red.
- Embers (explosions, and rails on metal) are hot fragments that streak while
  fast, cool from yellow-orange through red to a dark speck, settle and fade.
  While they are hot they light their surroundings through cg_lightFx (one
  small warm light per impact, at the embers' hot centre).

Physics: no integration from frame to frame.  Each particle moves on a
closed-form path (gravity, linear drag) from the start of its current
segment.  A segment is checked against the world by one straight trace along
the chord of the next 0.22 s (the first) or 0.32 s of the path, planned when
the particle reaches it.  The curve sags below its chord, so on a hit the
time it really meets the plane that was hit is found on the curve itself
(bisection, no traces): nothing dips into the floor before it bounces.
On a hit the particle bounces (the normal speed scaled by the material's
restitution, the tangential speed by its grip); on a floor, once the bounce
is weak, it slides, slowed by friction, and stops (one more trace along the
slide).  At most a few traces per particle (3 to 5, by kind) and
cg_impactDebrisTraces (128) a frame; a particle out of traces fades out on
its free path.  Traces go
against the world's solid brushes only: never against players (a chip
stopping on an unseen player would show where he is) or movers.

Fairness: an impact the viewer cannot see throws nothing where cg_occludedFx
culls the lights of hidden impacts (the same test, CG_LightOccluded, as the
impact's own light), and the ember light goes through cg_lightFx, which culls
it the same way every frame.  Everything is drawn depth tested.

Determinism: every random choice is a hash of the impact's position, the
snapshot's server time and the weapon; particles are born at the snapshot's
server time, not at the frame's, and a segment is planned from its own start
only, so a demo replays the same on every playback and after a seek (a seek
back clears everything; frozen frames and timescale work).  Nothing lives
longer than 2.9 s, less than the 3 s a seek replays before its target
(r_smokePrewarm, with cg_smoke on), so a seek rebuilds exactly what
continuous playback shows at that frame.  The per-frame
trace budget can only delay the planning of a segment (the particle flies on
its free path until it is planned, then takes the bounce it was due), never
change it; impactDebrisProfile counts the frames that used it up, how long a
plan waited and how long a particle drew past its surface meanwhile.

Drawing: everything goes into the weapon effects' sprite batch
(cg_weaponfx.c, one draw call for all of it): additive streaks and glows,
and blended chips (four chip shapes and a splinter in the same atlas,
gfx/misc/wfx_atlas.png).  Sprites smaller than a pixel are drawn a pixel
wide with their coverage in the alpha, so far debris does not shimmer.

impactDebrisTest <rocket|grenade|rail|bullet|shotgun> [stone|metal|wood|dirt|
snow|auto] [count] [seconds] throws debris on what the view looks at (demos
or sv_cheats 1).
*/

#include "cg_local.h"

#include <time.h>

#define DBR_MAX_PARTS 1024       // live particles at most (the oldest go first)
#define DBR_MAX_BURSTS 64
#define DBR_LIGHT_STARTS 3      // hottest embers an ember light may be walked from (FX-41b)
#define DBR_TRACES_PER_FRAME 128 // cg_impactDebrisTraces: default (FX-41b: 48 ran out at every burst)
#define DBR_HORIZON 0.32f       // s of path one trace covers (the first: DBR_HORIZON0)
#define DBR_HORIZON0 0.22f
#define DBR_DISTANCE 3000.0f    // no debris from impacts farther away
#define DBR_CHIP_FADE 500       // ms
// Nothing lives longer: a demo seek replays the last r_smokePrewarm (3) s
// before its target, so whatever was born before that is gone anyway and
// every way of reaching a frame shows the same debris.
#define DBR_MAX_LIFE 2900
#define DBR_MIN_PIXELS 0.75f    // smaller sprites keep this size, fainter

typedef enum { DK_CHIP, DK_SPARK, DK_EMBER, DK_DUST } dbrKind_t;
typedef enum { DS_FLY, DS_SLIDE, DS_REST } dbrState_t;
typedef enum { DE_HORIZON, DE_HIT, DE_STOP, DE_DIE } dbrEnd_t;
typedef enum { DM_STONE, DM_METAL, DM_WOOD, DM_DIRT, DM_SNOW, DM_NUM } dbrMatId_t;
typedef enum { DW_EXPLOSIVE, DW_RAIL, DW_BULLET, DW_PELLET, DW_NUM } dbrWeapon_t;

typedef struct {
    const char* name;
    float albedo[3];
    float restitution; // normal speed kept on a bounce
    float grip;        // tangential speed kept on a bounce
    float mu;          // sliding friction
    float size;        // chip radius scale
    float bounceCut;   // a floor bounce weaker than this (u/s) ends in a slide
} dbrMat_t;

static const dbrMat_t dbrMats[DM_NUM] = {
    // albedos a little under the textures they break from: a chip lit as
    // its surface reads as part of it, a brighter one as a glowing speck
    {"stone", {0.36f, 0.34f, 0.31f}, 0.34f, 0.66f, 0.55f, 1.0f, 60.0f},
    {"metal", {0.26f, 0.27f, 0.29f}, 0.42f, 0.78f, 0.32f, 0.75f, 55.0f},
    {"wood", {0.42f, 0.29f, 0.16f}, 0.28f, 0.60f, 0.62f, 1.1f, 65.0f},
    {"dirt", {0.26f, 0.21f, 0.15f}, 0.12f, 0.40f, 0.95f, 1.2f, 90.0f},
    {"snow", {0.80f, 0.82f, 0.86f}, 0.08f, 0.35f, 1.0f, 1.2f, 90.0f},
};

/*
How much each kind of shot throws, per material: chips, sparks, embers, dust
puffs (fractions are a chance), and the speed and spread they leave with.
*/
typedef struct {
    float chips[DM_NUM], sparks[DM_NUM], embers[DM_NUM], dust[DM_NUM];
    float speed, spread, chipSize;
} dbrRecipe_t;

static const dbrRecipe_t dbrRecipes[DW_NUM] = {
    /* rocket, grenade, prox: stone metal wood dirt snow */
    {{16, 5, 12, 14, 12}, {4, 18, 0, 0, 0}, {10, 10, 9, 6, 4}, {3, 0, 3, 4, 4}, 480.0f, 0.85f, 1.0f},
    /* rail */
    {{7, 2, 6, 6, 5}, {3, 14, 0, 0, 0}, {2, 4, 1, 0, 0}, {1, 0, 1, 1, 1}, 360.0f, 0.6f, 0.75f},
    /* bullet */
    {{2, 0.3f, 2, 1, 1}, {0.3f, 3, 0, 0, 0}, {0, 0, 0, 0, 0}, {0.6f, 0, 0.5f, 1, 1}, 260.0f, 0.7f, 0.6f},
    /* shotgun pellet (twenty a shot) */
    {{0.7f, 0.15f, 0.6f, 0.4f, 0.4f}, {0.1f, 1.2f, 0, 0, 0}, {0, 0, 0, 0, 0}, {0.2f, 0, 0.15f, 0.35f, 0.35f}, 240.0f, 0.7f, 0.55f},
};

typedef struct {
    byte kind, mat, state, end;
    byte tile;
    byte traces, maxTraces;
    byte bounces;
    byte rgb[3];       // chips, dust: albedo times the light where born
    byte outOfTraces;  // fading out on its free path
    unsigned short burst;
    int t0;            // born (snapshot time)
    int deferT;        // cg.time + 1 when a plan was put off for want of traces, else 0
    int life;          // ms after t0; 0: free
    int span;          // the life it was born with: colour and size run on it
    int ts, te;        // ms after t0: start of the segment, its end (te 0: not planned yet)
    int restMs;        // chips: how long they lie still before fading
    vec3_t p, v;       // state at ts
    vec3_t n;          // at a hit: the plane; sliding or resting: the floor
    vec3_t hp;         // at a hit: where
    float hitE;        // at a hit: the restitution there
    float grav, drag;
    float size;
    float rot, spin;   // screen rotation and its rate (rad, rad/s)
    float tumble, tumbleRate, restSquash;
    float heat, tau;   // embers: start heat 0..1, cooling time (s)
    float size1;       // dust: final radius
} dbrPart_t;

typedef struct {
    int t0;
    int first, count;
    unsigned short serial;
    qboolean embers;
} dbrBurst_t;

static dbrPart_t dbrParts[DBR_MAX_PARTS];
static int dbrNextPart;
static dbrBurst_t dbrBursts[DBR_MAX_BURSTS];
static int dbrNextBurst;
static unsigned short dbrSerial;
static int dbrFrameTraces;
static int dbrLastTime, dbrLastServerTime;

static vmCvar_t cg_impactDebris;
static vmCvar_t cg_impactDebrisBullets;
static vmCvar_t cg_impactDebrisScale;
static vmCvar_t cg_impactDebrisProfile;
static vmCvar_t cg_impactDebrisTraces;
static qboolean dbrRegistered;
static int dbrUpdateTime = -1;

#define DBR_WAIT_BUCKETS 6 // ms a plan was put off: <=8, 16, 33, 66, 133, more
static struct {
    double cpuUs;
    int frames, parts, quads, traces, bursts, deferred;
    int maxParts, maxTraces;
    // trace budget (FX-41b): frames that used it all, frames that put a plan
    // off, the longest run of those in a row, and what the plans put off
    // cost: how long each waited and how long its particle drew past the
    // surface it was about to hit (it flies on its free path until planned)
    int capFrames, deferFrames, runFrames, maxRun;
    int traceHist[7]; // frames by traces used: 0, 1-8, 9-16, 17-32, 33-64, 65-128, more
    int waited, waitBucket[DBR_WAIT_BUCKETS], maxWait;
    int tunnelled, maxTunnel;
    double sumWait, sumTunnel;
    // what the traces and the ember lights cost (us), while cg_impactDebrisProfile is on
    double traceUs, lightUs, maxFrameUs;
    int lightFrames, timedTraces;
} dbrProf;
static int dbrFrameQuads, dbrFrameDeferred;

static struct {
    char what[16];
    int mat; // -1: from the surface
    int count;
    int until, next;
} dbrTest;

/* ----------------------------------------------------------------------- */

static void DBR_Register(void) {
    if (!dbrRegistered) {
        trap_Cvar_Register(&cg_impactDebris, "cg_impactDebris", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_impactDebrisBullets, "cg_impactDebrisBullets", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_impactDebrisScale, "cg_impactDebrisScale", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_impactDebrisProfile, "cg_impactDebrisProfile", "0", 0);
        trap_Cvar_Register(&cg_impactDebrisTraces, "cg_impactDebrisTraces", XSTRING(DBR_TRACES_PER_FRAME), 0);
        dbrRegistered = qtrue;
    }
    if (dbrUpdateTime == cg.time && cg.time) {
        return;
    }
    dbrUpdateTime = cg.time;
    trap_Cvar_Update(&cg_impactDebris);
    trap_Cvar_Update(&cg_impactDebrisBullets);
    trap_Cvar_Update(&cg_impactDebrisScale);
    trap_Cvar_Update(&cg_impactDebrisProfile);
    trap_Cvar_Update(&cg_impactDebrisTraces);
}

static qboolean DBR_On(void) {
    return (qboolean)(cg_impactDebris.integer == 1 || (cg_impactDebris.integer == 2 && cg.demoPlayback));
}

static double DBR_Clock(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
}

static float DBR_Rand(unsigned* s) {
    *s = *s * 1664525u + 1013904223u;
    return (float)((*s >> 8) & 0xFFFFFF) * (1.0f / 16777216.0f);
}

static float DBR_CRand(unsigned* s) {
    return DBR_Rand(s) * 2.0f - 1.0f;
}

/* n of a fractional count: the fraction is a chance. */
static int DBR_Count(float n, unsigned* s) {
    int whole;

    n *= cg_impactDebrisScale.value < 0.0f ? 0.0f : (cg_impactDebrisScale.value > 2.0f ? 2.0f : cg_impactDebrisScale.value);
    whole = (int)n;
    return whole + (DBR_Rand(s) < n - whole ? 1 : 0);
}

static byte DBR_Byte(float f) {
    return f <= 0.0f ? 0 : f >= 1.0f ? 255 : (byte)(f * 255.0f + 0.5f);
}

/* ----------------------------------------------------------------------- */
/* Paths                                                                    */

/* Where a particle is t seconds into its segment, and how fast it goes. */
static void DBR_Eval(const dbrPart_t* pt, float t, vec3_t pos, vec3_t vel) {
    if (pt->state == DS_REST) {
        VectorCopy(pt->p, pos);
        VectorClear(vel);
        return;
    }
    if (pt->state == DS_SLIDE) {
        vec3_t d;
        float s, a, tt;

        VectorCopy(pt->v, d);
        s = VectorNormalize(d);
        a = dbrMats[pt->mat].mu * pt->grav;
        tt = a > 0.0f && t > s / a ? s / a : t;
        VectorMA(pt->p, s * tt - 0.5f * a * tt * tt, d, pos);
        VectorScale(d, s - a * tt, vel);
        return;
    }
    if (pt->drag < 0.01f) {
        VectorMA(pt->p, t, pt->v, pos);
        pos[2] -= 0.5f * pt->grav * t * t;
        VectorCopy(pt->v, vel);
        vel[2] -= pt->grav * t;
    } else {
        float k = pt->drag, g = pt->grav;
        float e = (float)exp(-k * t);
        float f = (1.0f - e) / k;

        pos[0] = pt->p[0] + pt->v[0] * f;
        pos[1] = pt->p[1] + pt->v[1] * f;
        pos[2] = pt->p[2] - g * t / k + (pt->v[2] + g / k) * f;
        vel[0] = pt->v[0] * e;
        vel[1] = pt->v[1] * e;
        vel[2] = (pt->v[2] + g / k) * e - g / k;
    }
}

/* Traces a frame at most (cg_impactDebrisTraces). */
static int DBR_TraceCap(void) {
    int n = cg_impactDebrisTraces.integer;

    return n < 8 ? 8 : (n > 4096 ? 4096 : n);
}

static void DBR_Trace(trace_t* tr, const vec3_t a, const vec3_t b) {
    // the world's solid brushes only: no players, no movers
    if (cg_impactDebrisProfile.integer) {
        double c0 = DBR_Clock();

        trap_CM_BoxTrace(tr, a, b, NULL, NULL, 0, CONTENTS_SOLID);
        dbrProf.traceUs += DBR_Clock() - c0;
        dbrProf.timedTraces++;
    } else {
        trap_CM_BoxTrace(tr, a, b, NULL, NULL, 0, CONTENTS_SOLID);
    }
    dbrFrameTraces++;
}

/*
Plans the end of the current segment.  Returns qfalse when this frame has
no traces left (it is planned on a later frame, the same way).
*/
static qboolean DBR_Plan(dbrPart_t* pt) {
    trace_t tr;
    vec3_t end, vel;

    if (pt->state == DS_FLY) {
        float h = (pt->life - pt->ts) * 0.001f;

        if (h <= 0.001f) {
            pt->end = DE_DIE;
            pt->te = pt->life;
            return qtrue;
        }
        if (pt->traces >= pt->maxTraces) {
            // no more collision: fade out on the free path
            pt->outOfTraces = 1;
            pt->span = pt->life;
            pt->end = DE_DIE;
            pt->te = pt->ts + 250 < pt->life ? pt->ts + 250 : pt->life;
            pt->life = pt->te;
            return qtrue;
        }
        if (dbrFrameTraces >= DBR_TraceCap()) {
            dbrProf.deferred++;
            dbrFrameDeferred++;
            if (!pt->deferT) {
                pt->deferT = cg.time + 1;
            }
            return qfalse;
        }
        if (h > (pt->traces ? DBR_HORIZON : DBR_HORIZON0)) {
            h = pt->traces ? DBR_HORIZON : DBR_HORIZON0;
        }
        DBR_Eval(pt, h, end, vel);
        DBR_Trace(&tr, pt->p, end);
        pt->traces++;
        if (tr.startsolid) {
            pt->end = DE_DIE;
            pt->te = pt->ts + 1;
            pt->life = pt->te;
            return qtrue;
        }
        if (tr.fraction < 1.0f) {
            float th = h * tr.fraction, plane = DotProduct(tr.endpos, tr.plane.normal) + 0.25f;
            vec3_t q;
            int dt;

            // The curve sags below the chord the trace followed: find where
            // it really meets the plane that was hit.
            DBR_Eval(pt, th, q, vel);
            if (DotProduct(q, tr.plane.normal) < plane && DotProduct(pt->p, tr.plane.normal) > plane) {
                float lo = 0.0f, hi = th;
                int k;

                for (k = 0; k < 10; k++) {
                    float mid = 0.5f * (lo + hi);

                    DBR_Eval(pt, mid, q, vel);
                    if (DotProduct(q, tr.plane.normal) < plane) {
                        hi = mid;
                    } else {
                        lo = mid;
                    }
                }
                th = hi;
            }
            dt = (int)(th * 1000.0f);
            pt->te = pt->ts + (dt < 1 ? 1 : dt);
            DBR_Eval(pt, (pt->te - pt->ts) * 0.001f, q, vel);
            // on the plane, where the curve is
            VectorMA(q, plane - DotProduct(q, tr.plane.normal), tr.plane.normal, q);
            if (tr.surfaceFlags & (SURF_SKY | SURF_NOIMPACT)) {
                pt->end = DE_DIE; // out of the map
                pt->life = pt->te;
                return qtrue;
            }
            pt->end = DE_HIT;
            VectorCopy(tr.plane.normal, pt->n);
            VectorCopy(q, pt->hp);
            pt->hitE = dbrMats[pt->mat].restitution;
            if (tr.surfaceFlags & (SURF_DUST | SURF_SNOWSTEPS)) {
                pt->hitE *= 0.4f; // soft ground swallows the bounce
            }
            return qtrue;
        }
        pt->end = DE_HORIZON;
        pt->te = pt->ts + (int)(h * 1000.0f);
        if (pt->te <= pt->ts) {
            pt->te = pt->ts + 1;
        }
        return qtrue;
    }

    if (pt->state == DS_SLIDE) {
        vec3_t d, start;
        float s, a, len, t;

        VectorCopy(pt->v, d);
        s = VectorNormalize(d);
        a = dbrMats[pt->mat].mu * pt->grav;
        if (s < 1.0f || a <= 0.0f) {
            pt->end = DE_STOP;
            pt->te = pt->ts + 1;
            return qtrue;
        }
        t = s / a;
        len = s * s / (2.0f * a);
        if (pt->traces < pt->maxTraces) {
            if (dbrFrameTraces >= DBR_TraceCap()) {
                dbrProf.deferred++;
                dbrFrameDeferred++;
                if (!pt->deferT) {
                    pt->deferT = cg.time + 1;
                }
                return qfalse;
            }
            VectorMA(pt->p, 1.0f, pt->n, start);
            VectorMA(start, len, d, end);
            DBR_Trace(&tr, start, end);
            pt->traces++;
            if (tr.fraction < 1.0f) {
                // stops against a wall
                float l = len * tr.fraction - 0.5f;
                float disc;

                if (l < 0.0f) {
                    l = 0.0f;
                }
                disc = s * s - 2.0f * a * l;
                t = (s - (float)sqrt(disc > 0.0f ? disc : 0.0f)) / a;
            }
        }
        pt->end = DE_STOP;
        pt->te = pt->ts + (int)(t * 1000.0f) + 1;
        return qtrue;
    }
    return qtrue;
}

/* The particle hits pt->n at pt->hp: bounce, or slide on a floor. */
static void DBR_Bounce(dbrPart_t* pt, const vec3_t vel, unsigned seed) {
    const dbrMat_t* m = &dbrMats[pt->mat];
    vec3_t vt;
    float vn = DotProduct(vel, pt->n);
    float out = -vn * pt->hitE;

    float t = pt->ts * 0.001f, spin, rate;

    VectorMA(vel, -vn, pt->n, vt);
    VectorScale(vt, m->grip, vt);
    pt->bounces++;
    // new turning rates, the angles carried on without a jump
    spin = pt->spin * -0.5f + DBR_CRand(&seed) * 9.0f;
    rate = pt->tumbleRate * 0.55f;
    pt->rot += (pt->spin - spin) * t;
    pt->tumble += (pt->tumbleRate - rate) * t;
    pt->spin = spin;
    pt->tumbleRate = rate;
    if (pt->n[2] > 0.7f && (out < m->bounceCut || pt->bounces >= 5)) {
        // settles on the floor and slides, lying as it landed
        float sq = 0.28f + 0.72f * (float)fabs(cos(pt->tumble + pt->tumbleRate * t));

        pt->rot += pt->spin * t;
        pt->restSquash = sq > pt->restSquash ? sq : pt->restSquash;
        pt->state = DS_SLIDE;
        VectorMA(pt->hp, 0.25f, pt->n, pt->p);
        VectorCopy(vt, pt->v);
        return;
    }
    pt->state = DS_FLY;
    VectorMA(pt->hp, 0.3f, pt->n, pt->p);
    VectorMA(vt, out, pt->n, pt->v);
}

/*
A plan that was put off for want of traces has been made: counts how long it
waited, and how long the particle has been past the end of its segment (drawn
on the free path, through the surface it hits, until the plan existed).
*/
static void DBR_NoteWait(dbrPart_t* pt, int age) {
    static const int limit[DBR_WAIT_BUCKETS - 1] = {8, 16, 33, 66, 133};
    int wait = cg.time + 1 - pt->deferT, tunnel = age - pt->te, b = 0;

    pt->deferT = 0;
    dbrProf.waited++;
    dbrProf.sumWait += wait;
    if (wait > dbrProf.maxWait) {
        dbrProf.maxWait = wait;
    }
    while (b < DBR_WAIT_BUCKETS - 1 && wait > limit[b]) {
        b++;
    }
    dbrProf.waitBucket[b]++;
    if (tunnel > 0) {
        dbrProf.tunnelled++;
        dbrProf.sumTunnel += tunnel;
        if (tunnel > dbrProf.maxTunnel) {
            dbrProf.maxTunnel = tunnel;
        }
    }
}

/*
Moves the particle's segments on to age (ms): bounces, slides and stops it
has reached.  Only planned segments: a segment not planned yet stays where it
is until it is.
*/
static void DBR_Advance(dbrPart_t* pt, int age) {
    vec3_t pos, vel;
    int i;

    for (i = 0; i < 8 && pt->state != DS_REST; i++) {
        if (!pt->te) {
            if (!DBR_Plan(pt)) {
                return;
            }
            if (pt->deferT) {
                DBR_NoteWait(pt, age);
            }
        }
        if (age < pt->te) {
            return;
        }
        DBR_Eval(pt, (pt->te - pt->ts) * 0.001f, pos, vel);
        switch (pt->end) {
            case DE_HORIZON:
                VectorCopy(pos, pt->p);
                VectorCopy(vel, pt->v);
                pt->ts = pt->te;
                pt->te = 0;
                break;
            case DE_HIT:
                pt->ts = pt->te;
                pt->te = 0;
                DBR_Bounce(pt, vel, CG_WfxHash((unsigned)pt->t0, (unsigned)pt->ts, pt->bounces));
                if (pt->kind == DK_CHIP && pt->state == DS_SLIDE && VectorLength(pt->v) < 4.0f) {
                    pt->state = DS_REST;
                    pt->life = pt->ts + pt->restMs + DBR_CHIP_FADE;
                    if (pt->life > DBR_MAX_LIFE) {
                        pt->life = DBR_MAX_LIFE;
                    }
                }
                break;
            case DE_STOP:
                VectorCopy(pos, pt->p);
                VectorClear(pt->v);
                pt->state = DS_REST;
                pt->ts = pt->te;
                if (pt->kind == DK_CHIP) {
                    pt->life = pt->ts + pt->restMs + DBR_CHIP_FADE;
                    if (pt->life > DBR_MAX_LIFE) {
                        pt->life = DBR_MAX_LIFE;
                    }
                }
                return;
            case DE_DIE:
            default:
                return;
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Birth                                                                    */

static dbrPart_t* DBR_NewPart(int kind, int mat, int t0, unsigned short burst) {
    dbrPart_t* pt = &dbrParts[dbrNextPart];

    dbrNextPart = (dbrNextPart + 1) % DBR_MAX_PARTS;
    memset(pt, 0, sizeof(*pt));
    pt->kind = (byte)kind;
    pt->mat = (byte)mat;
    pt->t0 = t0;
    pt->burst = burst;
    pt->state = DS_FLY;
    return pt;
}

/* A direction round n, spread 0 (n) to 1 (a hemisphere), never into the wall. */
static void DBR_Dir(const vec3_t n, float spread, unsigned* s, vec3_t out) {
    vec3_t r;

    r[0] = DBR_CRand(s);
    r[1] = DBR_CRand(s);
    r[2] = DBR_CRand(s);
    VectorMA(n, spread * 1.5f, r, out);
    if (DotProduct(out, n) < 0.08f) {
        VectorMA(out, 0.12f - DotProduct(out, n), n, out);
    }
    VectorNormalize(out);
}

/* The light where the debris is born, 0.06..1.3 per channel. */
static void DBR_Light(const vec3_t p, vec3_t out) {
    vec3_t amb, dirLight, dir;
    int k;

    if (!trap_R_LightForPoint((float*)p, amb, dirLight, dir)) {
        VectorSet(out, 0.6f, 0.6f, 0.6f);
        return;
    }
    // A chip is no brighter than the surface it came off: the grid
    // saturates next to lava and lights, so it is scaled and capped.
    for (k = 0; k < 3; k++) {
        float l = (amb[k] + 0.6f * dirLight[k]) * (1.0f / 230.0f);
        out[k] = l < 0.06f ? 0.06f : (l > 1.3f ? 1.3f : l);
    }
}

static void DBR_Spawn(int wclass, int mat, const vec3_t origin, const vec3_t normal, int t0, unsigned seed) {
    const dbrRecipe_t* r = &dbrRecipes[wclass];
    const dbrMat_t* m = &dbrMats[mat];
    dbrBurst_t* b;
    vec3_t org, light, d, rgb;
    int i, n, first = dbrNextPart, total = 0;
    unsigned short serial = ++dbrSerial;
    qboolean embers = qfalse;
    dbrPart_t* pt;

    VectorMA(origin, 1.5f, normal, org);
    {
        vec3_t lp;

        VectorMA(origin, 8.0f, normal, lp);
        DBR_Light(lp, light);
    }

    // chips (splinters off wood)
    n = DBR_Count(r->chips[mat], &seed);
    for (i = 0; i < n; i++) {
        float u = DBR_Rand(&seed), shade = 0.8f + 0.4f * DBR_Rand(&seed);

        pt = DBR_NewPart(DK_CHIP, mat, t0, serial);
        DBR_Dir(normal, r->spread * (0.6f + 0.5f * DBR_Rand(&seed)), &seed, d);
        VectorScale(d, r->speed * (0.3f + 0.7f * DBR_Rand(&seed)) * (1.15f - 0.5f * u), pt->v);
        VectorCopy(org, pt->p);
        pt->grav = 760.0f;
        pt->drag = 0.35f + 0.4f * u; // big ones keep their speed
        pt->life = DBR_MAX_LIFE;
        pt->restMs = 700 + (int)(900 * DBR_Rand(&seed));
        // many small ones, a few big
        pt->size = (0.45f + 1.4f * u * u * u) * m->size * r->chipSize;
        pt->tile = (byte)(mat == DM_WOOD ? WFXT_SPLINTER : WFXT_CHIP0 + (int)(DBR_Rand(&seed) * 3.99f));
        pt->rot = DBR_Rand(&seed) * 6.2832f;
        pt->spin = DBR_CRand(&seed) * 14.0f;
        pt->tumble = DBR_Rand(&seed) * 6.2832f;
        pt->tumbleRate = (6.0f + 18.0f * DBR_Rand(&seed)) * (DBR_Rand(&seed) < 0.5f ? -1.0f : 1.0f);
        pt->restSquash = 0.55f + 0.4f * DBR_Rand(&seed);
        pt->maxTraces = 5;
        rgb[0] = m->albedo[0] * light[0] * shade;
        rgb[1] = m->albedo[1] * light[1] * shade;
        rgb[2] = m->albedo[2] * light[2] * shade;
        if (mat == DM_WOOD && DBR_Rand(&seed) < 0.5f) {
            VectorScale(rgb, 1.35f, rgb); // fresh, pale wood from inside
        }
        pt->rgb[0] = DBR_Byte(rgb[0]);
        pt->rgb[1] = DBR_Byte(rgb[1]);
        pt->rgb[2] = DBR_Byte(rgb[2]);
        total++;
    }

    // sparks
    n = DBR_Count(r->sparks[mat], &seed);
    for (i = 0; i < n; i++) {
        pt = DBR_NewPart(DK_SPARK, mat, t0, serial);
        DBR_Dir(normal, r->spread * 0.9f, &seed, d);
        VectorScale(d, r->speed * 1.25f * (0.45f + 0.75f * DBR_Rand(&seed)), pt->v);
        VectorCopy(org, pt->p);
        pt->grav = 520.0f;
        pt->drag = 1.5f;
        pt->life = 380 + (int)(520 * DBR_Rand(&seed));
        pt->size = 0.45f + 0.35f * DBR_Rand(&seed);
        pt->maxTraces = 3;
        total++;
    }

    // embers
    n = DBR_Count(r->embers[mat], &seed);
    for (i = 0; i < n; i++) {
        pt = DBR_NewPart(DK_EMBER, mat, t0, serial);
        DBR_Dir(normal, r->spread, &seed, d);
        VectorScale(d, r->speed * 0.8f * (0.35f + 0.65f * DBR_Rand(&seed)), pt->v);
        VectorCopy(org, pt->p);
        pt->grav = 450.0f;
        pt->drag = 1.1f;
        pt->life = 1500 + (int)(1300 * DBR_Rand(&seed));
        pt->size = 0.55f + 0.5f * DBR_Rand(&seed);
        pt->heat = 0.85f + 0.15f * DBR_Rand(&seed);
        pt->tau = 0.45f + 0.5f * DBR_Rand(&seed);
        pt->rot = DBR_Rand(&seed) * 6.2832f;
        pt->tile = (byte)(WFXT_CHIP0 + (int)(DBR_Rand(&seed) * 3.99f));
        pt->maxTraces = 4;
        VectorScale(light, 0.06f, rgb); // the cold slag: nearly black
        pt->rgb[0] = DBR_Byte(rgb[0]);
        pt->rgb[1] = DBR_Byte(rgb[1]);
        pt->rgb[2] = DBR_Byte(rgb[2]);
        embers = qtrue;
        total++;
    }

    // dust (no collision: it drifts and thins out)
    n = DBR_Count(r->dust[mat], &seed);
    for (i = 0; i < n; i++) {
        float big = wclass == DW_EXPLOSIVE ? 1.7f : 1.0f;

        pt = DBR_NewPart(DK_DUST, mat, t0, serial);
        // rolls out low along the surface, a little off it
        DBR_Dir(normal, 1.0f, &seed, d);
        VectorMA(d, 0.35f, normal, d);
        VectorNormalize(d);
        VectorScale(d, (40.0f + 50.0f * DBR_Rand(&seed)) * big, pt->v);
        VectorMA(org, 2.0f, normal, pt->p);
        VectorCopy(normal, pt->n);
        pt->grav = 6.0f;
        pt->drag = 2.2f;
        pt->life = 1000 + (int)(900 * DBR_Rand(&seed) * big);
        if (pt->life > DBR_MAX_LIFE) {
            pt->life = DBR_MAX_LIFE;
        }
        pt->size = 3.0f * big;
        pt->size1 = (11.0f + 7.0f * DBR_Rand(&seed)) * big;
        pt->rot = DBR_Rand(&seed) * 6.2832f;
        pt->spin = DBR_CRand(&seed) * 0.8f;
        pt->state = DS_FLY;
        pt->end = DE_DIE;
        pt->te = pt->life; // never traced
        rgb[0] = m->albedo[0] * light[0];
        rgb[1] = m->albedo[1] * light[1];
        rgb[2] = m->albedo[2] * light[2];
        pt->rgb[0] = DBR_Byte(rgb[0]);
        pt->rgb[1] = DBR_Byte(rgb[1]);
        pt->rgb[2] = DBR_Byte(rgb[2]);
        total++;
    }

    if (!total || !embers) {
        return; // bursts only light their embers
    }
    b = &dbrBursts[dbrNextBurst];
    dbrNextBurst = (dbrNextBurst + 1) % DBR_MAX_BURSTS;
    b->t0 = t0;
    b->first = first;
    b->count = total < DBR_MAX_PARTS ? total : DBR_MAX_PARTS;
    b->serial = serial;
    b->embers = embers;
    dbrProf.bursts++;
}

/* The material of the surface at origin; -1: none (sky, no impact). */
static int DBR_Material(const vec3_t origin, const vec3_t n, int soundType) {
    trace_t tr;
    vec3_t a, b;
    int f = 0;

    VectorMA(origin, 2.0f, n, a);
    VectorMA(origin, -8.0f, n, b);
    trap_CM_BoxTrace(&tr, a, b, NULL, NULL, 0, CONTENTS_SOLID);
    if (tr.fraction < 1.0f) {
        f = tr.surfaceFlags;
        if (f & (SURF_SKY | SURF_NOIMPACT)) {
            return -1;
        }
    }
    if (soundType == IMPACTSOUND_METAL || (f & SURF_METALSTEPS)) {
        return DM_METAL;
    }
    if (f & SURF_WOODSTEPS) {
        return DM_WOOD;
    }
    if (f & SURF_SNOWSTEPS) {
        return DM_SNOW;
    }
    if (f & SURF_DUST) {
        return DM_DIRT;
    }
    return DM_STONE;
}

static int DBR_WeaponClass(int weapon) {
    switch (weapon) {
        case WP_ROCKET_LAUNCHER:
        case WP_GRENADE_LAUNCHER:
        case WP_PROX_LAUNCHER:
            return DW_EXPLOSIVE;
        case WP_RAILGUN:
            return DW_RAIL;
        case WP_MACHINEGUN:
        case WP_HMG:
        case WP_CHAINGUN:
            return cg_impactDebrisBullets.integer ? DW_BULLET : -1;
        case WP_SHOTGUN:
            return cg_impactDebrisBullets.integer ? DW_PELLET : -1;
        default:
            return -1;
    }
}

/* The time impacts are keyed on: the snapshot's, the same on every playback. */
static int DBR_EventTime(void) {
    if (!cg.demoPlayback) {
        return cg.time; // live: now (a predicted rail is ahead of the snapshot)
    }
    if (cg.snap && cg.snap->serverTime <= cg.time && cg.time - cg.snap->serverTime < 250) {
        return cg.snap->serverTime;
    }
    return cg.time;
}

static void DBR_CheckRewind(void);

/*
From CG_MissileHitWall: weapon hit origin, dir the surface normal.
soundType tells metal impacts and flesh.
*/
void CG_ImpactDebris(int weapon, const vec3_t origin, const vec3_t dir, int soundType) {
    vec3_t n;
    int wclass, mat, t0;
    double c0 = 0.0;

    DBR_Register();
    DBR_CheckRewind(); // a seek back clears what came before, not this
    if (!DBR_On() || soundType == IMPACTSOUND_FLESH) {
        return;
    }
    wclass = DBR_WeaponClass(weapon);
    if (wclass < 0) {
        return;
    }
    // Not in demos: events run before this frame's view is set, and a seek
    // (prewarm steps) would see them from other places than playback.
    if (!cg.demoPlayback && DistanceSquared(origin, cg.refdef.vieworg) > DBR_DISTANCE * DBR_DISTANCE) {
        return;
    }
    if (CG_LightOccluded(origin)) {
        return; // cg_occludedFx: an impact the viewer cannot see throws nothing
    }
    if (cg_impactDebrisProfile.integer) {
        c0 = DBR_Clock();
    }
    VectorCopy(dir, n);
    if (VectorNormalize(n) < 0.5f) {
        VectorSet(n, 0, 0, 1);
    }
    mat = DBR_Material(origin, n, soundType);
    if (mat >= 0) {
        t0 = DBR_EventTime();
        DBR_Spawn(wclass, mat, origin, n, t0,
                  CG_WfxHash(CG_WfxHash((unsigned)(int)(origin[0] * 4.0f), (unsigned)(int)(origin[1] * 4.0f),
                                        (unsigned)(int)(origin[2] * 4.0f)),
                             (unsigned)t0, (unsigned)weapon));
        if (cg_impactDebrisProfile.integer > 1) {
            Com_Printf("impactdebris: impact at %d, weapon %d, %s, %.0f units away, at %.0f %.0f %.0f\n", t0,
                       weapon, dbrMats[mat].name, Distance(origin, cg.refdef.vieworg), origin[0], origin[1],
                       origin[2]);
        }
    }
    if (cg_impactDebrisProfile.integer) {
        dbrProf.cpuUs += DBR_Clock() - c0;
    }
}

/* ----------------------------------------------------------------------- */
/* Drawing                                                                  */

/* Hot metal and embers: yellow white, orange, red, dark, by heat 1..0. */
static void DBR_HeatColor(float h, vec3_t out) {
    static const float stops[5][3] = {
        {0.0f, 0.0f, 0.0f}, {0.42f, 0.07f, 0.01f}, {0.90f, 0.30f, 0.05f}, {1.0f, 0.62f, 0.22f}, {1.0f, 0.92f, 0.72f}};
    float f;
    int i;

    if (h <= 0.0f) {
        VectorClear(out);
        return;
    }
    if (h >= 1.0f) {
        VectorCopy(stops[4], out);
        return;
    }
    f = h * 4.0f;
    i = (int)f;
    f -= i;
    out[0] = stops[i][0] + (stops[i + 1][0] - stops[i][0]) * f;
    out[1] = stops[i][1] + (stops[i + 1][1] - stops[i][1]) * f;
    out[2] = stops[i][2] + (stops[i + 1][2] - stops[i][2]) * f;
}

static float dbrPxPerUnit; // pixels per world unit at distance 1

/*
A sprite smaller than DBR_MIN_PIXELS on screen is drawn that big with its
coverage in the alpha: far debris fades instead of flickering.  Returns the
radius to draw and scales *alpha.  0: behind the view.
*/
static float DBR_ScreenSize(const vec3_t p, float radius, float* alpha) {
    vec3_t d;
    float z, px;

    VectorSubtract(p, cg.refdef.vieworg, d);
    z = DotProduct(d, cg.refdef.viewaxis[0]);
    if (z < 2.0f) {
        return 0.0f;
    }
    px = radius * dbrPxPerUnit / z;
    if (px < DBR_MIN_PIXELS) {
        float k = px / DBR_MIN_PIXELS;

        *alpha *= k * k;
        return radius / k;
    }
    return radius;
}

static float DBR_Fade(const dbrPart_t* pt, int age, int span) {
    int left = pt->life - age;

    return left >= span ? 1.0f : (left <= 0 ? 0.0f : (float)left / span);
}

/*
None of these quads faces the camera squarely, so none is a soft sprite
(tr_softsprites.c): debris is too small to need the soft fade, a chip lying
on the floor would fade into it, and a soft quad in the frame costs a copy of
the depth buffer (about 0.5 ms at 1600x900 on Apple GPUs).  Chips are flat
fragments turning in 3D, or lying flat on the floor (tilted a little when
seen square on, see DBR_RestTilt); streaks and glows lean
15 degrees off the view, which nobody can see on something this small.
*/
#define DBR_LEAN_COS 0.966f
#define DBR_LEAN_SIN 0.259f

static void DBR_Glow(int tile, const vec3_t p, float r, float rot, const vec3_t rgb, float alpha);

/*
A ribbon from a to b, width wide, turned round its own axis to the view
direction (not to the eye: the renderer tests the view direction) and leaning
off it, so its normal is never within 15 degrees of it.
*/
static void DBR_Line(int tile, const vec3_t a, const vec3_t b, float width, const vec3_t rgb) {
    vec3_t d, mid, fwd, side, ax, ay;
    float len;

    VectorSubtract(b, a, d);
    len = VectorNormalize(d);
    VectorAdd(a, b, mid);
    VectorScale(mid, 0.5f, mid);
    CrossProduct(d, cg.refdef.viewaxis[0], side);
    if (len < 0.01f || VectorNormalize(side) < 0.01f) {
        // end on: a small glow
        DBR_Glow(WFXT_GLOW, b, width, 0.0f, rgb, 1.0f);
        return;
    }
    // the view direction square to the streak
    CrossProduct(side, d, fwd);
    VectorScale(side, 0.5f * width * DBR_LEAN_COS, ax);
    VectorMA(ax, -0.5f * width * DBR_LEAN_SIN, fwd, ax);
    VectorScale(d, 0.5f * len, ay);
    CG_WfxQuadAxes(tile, mid, ax, ay, rgb, 1.0f);
}

/* A glow of radius r round p, turned by rot in the view, leaning off it. */
static void DBR_Glow(int tile, const vec3_t p, float r, float rot, const vec3_t rgb, float alpha) {
    vec3_t ax, ay;
    float cs = (float)cos(rot) * r, sn = (float)sin(rot) * r;

    VectorScale(cg.refdef.viewaxis[1], cs, ax);
    VectorMA(ax, sn, cg.refdef.viewaxis[2], ax);
    VectorScale(cg.refdef.viewaxis[2], cs * DBR_LEAN_COS, ay);
    VectorMA(ay, -sn * DBR_LEAN_COS, cg.refdef.viewaxis[1], ay);
    VectorMA(ay, r * DBR_LEAN_SIN, cg.refdef.viewaxis[0], ay);
    CG_WfxQuadAxes(tile, p, ax, ay, rgb, alpha);
}

/*
A chip: a flat fragment.  In the air it spins and tumbles (its outline
narrows as it turns edge on, and a metal flake flashes as it turns to the
light); on the floor it lies flat in the floor's plane.
*/
/*
Seen from straight above (or below), a chip lying flat would face the view:
turn it up to 18 degrees off the view, about a line in the floor square to
the view, and lift it so its low edge stays out of the floor.
*/
static void DBR_RestTilt(const vec3_t n, vec3_t ax, vec3_t ay, const vec3_t pos, vec3_t out) {
    const float* f = cg.refdef.viewaxis[0];
    float nf = DotProduct(n, f), af = (float)fabs(nf), ang, cs, sn, au, bu, lift;
    vec3_t u, nn;

    VectorCopy(pos, out);
    if (af < 0.951f) {
        return; // already 18 degrees or more off the view
    }
    VectorMA(f, -nf, n, u); // the view in the floor plane
    if (VectorNormalize(u) < 0.001f) {
        PerpendicularVector(u, n);
    }
    VectorScale(n, nf < 0.0f ? -1.0f : 1.0f, nn); // the side the view looks from
    ang = 0.3142f - (float)acos(af > 1.0f ? 1.0f : af);
    cs = (float)cos(ang);
    sn = (float)sin(ang);
    au = DotProduct(ax, u);
    bu = DotProduct(ay, u);
    // u turns along the view (u -> cos u + sin nn), so the normal turns off it
    VectorMA(ax, au * (cs - 1.0f), u, ax);
    VectorMA(ax, au * sn, nn, ax);
    VectorMA(ay, bu * (cs - 1.0f), u, ay);
    VectorMA(ay, bu * sn, nn, ay);
    // the corner that went down the most, back out of the floor
    lift = ((float)fabs(au) + (float)fabs(bu)) * sn;
    VectorMA(out, lift, n, out);
}

static void DBR_DrawChip(const dbrPart_t* pt, const float* pos, float t, float alpha) {
    vec3_t ax, ay, rgb, c, e0, e1, lifted;
    float rot, squash, shade, r, cs, sn, glint = 0.0f, len = 1.0f, wid = 1.0f;

    r = DBR_ScreenSize(pos, pt->size, &alpha);
    if (r <= 0.0f || alpha < 0.004f) {
        return;
    }
    if (pt->tile == WFXT_SPLINTER) {
        len = 1.4f; // long and thin
        wid = 0.45f;
    }
    if (pt->state != DS_FLY) {
        // lying on the floor, as it landed
        MakeNormalVectors(pt->n, e0, e1);
        cs = (float)cos(pt->rot);
        sn = (float)sin(pt->rot);
        VectorScale(e0, cs * r * wid, ax);
        VectorMA(ax, sn * r * wid, e1, ax);
        VectorScale(e1, cs * r * len * pt->restSquash, ay);
        VectorMA(ay, -sn * r * len * pt->restSquash, e0, ay);
        DBR_RestTilt(pt->n, ax, ay, pos, lifted);
        pos = lifted;
        shade = 0.85f;
    } else {
        float ph = pt->tumble + pt->tumbleRate * t, lean;

        rot = pt->rot + pt->spin * t;
        cs = (float)cos(ph);
        squash = 0.28f + 0.68f * (float)fabs(cs); // at most 0.96: never square to the view
        shade = 0.72f + 0.38f * (float)fabs(cs);
        if (pt->mat == DM_METAL) {
            // a flat steel flake flashes as it turns its face to the light
            float g = (float)fabs((float)sin(ph * 0.5f + pt->rot));

            glint = g * g * g * g * g * g * g * g * 0.9f;
        }
        lean = (float)sqrt(1.0f - squash * squash) * (cs < 0.0f ? -1.0f : 1.0f);
        cs = (float)cos(rot);
        sn = (float)sin(rot);
        VectorScale(cg.refdef.viewaxis[1], cs * r * wid, ax);
        VectorMA(ax, sn * r * wid, cg.refdef.viewaxis[2], ax);
        // the other half axis turned out of the view plane by the tumble
        VectorScale(cg.refdef.viewaxis[2], cs * r * len * squash, ay);
        VectorMA(ay, -sn * r * len * squash, cg.refdef.viewaxis[1], ay);
        VectorMA(ay, r * len * lean, cg.refdef.viewaxis[0], ay);
    }
    c[0] = pt->rgb[0] / 255.0f * shade + glint;
    c[1] = pt->rgb[1] / 255.0f * shade + glint;
    c[2] = pt->rgb[2] / 255.0f * shade + glint;
    VectorScale(c, alpha, rgb); // premultiplied
    CG_WfxQuadAxes(pt->tile, pos, ax, ay, rgb, alpha);
    dbrFrameQuads++;
}

static void DBR_DrawSpark(const dbrPart_t* pt, const vec3_t pos, const vec3_t vel, int age) {
    vec3_t rgb, d, tail;
    float f = (float)age / (pt->span ? pt->span : pt->life), speed, len, w, a = 1.0f;

    DBR_HeatColor(1.0f - 0.85f * f, rgb);
    VectorScale(rgb, (1.0f - f * f * f) * 1.1f, rgb);
    VectorCopy(vel, d);
    speed = VectorNormalize(d);
    len = speed * 0.016f; // the streak a 1/60 s shutter would leave
    if (len < pt->size * 1.2f) {
        len = pt->size * 1.2f;
    }
    if (len > 10.0f) {
        len = 10.0f;
    }
    w = DBR_ScreenSize(pos, pt->size, &a);
    if (w <= 0.0f) {
        return;
    }
    VectorScale(rgb, a, rgb);
    VectorMA(pos, -len, d, tail);
    DBR_Line(WFXT_STREAK, tail, pos, w * 1.6f, rgb);
    dbrFrameQuads++;
}

static float DBR_EmberHeat(const dbrPart_t* pt, int age) {
    return pt->heat * (float)exp(-age * 0.001f / pt->tau);
}

static void DBR_DrawEmber(const dbrPart_t* pt, const vec3_t pos, const vec3_t vel, int age) {
    vec3_t rgb, d, tail;
    float h = DBR_EmberHeat(pt, age), fade = DBR_Fade(pt, age, pt->outOfTraces ? 250 : 500), a, r, speed, dark;

    // the cold slag: a dark speck once the glow has gone
    dark = (0.55f - h) / 0.45f;
    if (dark > 0.0f) {
        float da = (dark > 1.0f ? 1.0f : dark) * fade;
        float rr = DBR_ScreenSize(pos, pt->size * 0.6f, &da);

        if (rr > 0.0f && da > 0.004f) {
            VectorSet(rgb, pt->rgb[0] / 255.0f * da, pt->rgb[1] / 255.0f * da, pt->rgb[2] / 255.0f * da);
            DBR_Glow(pt->tile, pos, rr, pt->rot, rgb, da);
            dbrFrameQuads++;
        }
    }
    if (h < 0.04f) {
        return;
    }
    DBR_HeatColor(h, rgb);
    // a faint flicker, as a burning fragment has
    a = fade * (0.88f + 0.12f * (float)sin(age * 0.021f + pt->rot * 7.0f));
    r = DBR_ScreenSize(pos, pt->size * (0.9f + 0.9f * h), &a);
    if (r <= 0.0f) {
        return;
    }
    VectorScale(rgb, a, rgb);
    VectorCopy(vel, d);
    speed = VectorNormalize(d);
    if (speed > 120.0f) {
        float len = speed * 0.02f;

        if (len > 12.0f) {
            len = 12.0f;
        }
        VectorMA(pos, -len, d, tail);
        DBR_Line(WFXT_STREAK, tail, pos, r * 0.9f, rgb);
    } else {
        DBR_Glow(WFXT_GLOW, pos, r * 1.3f, 0.0f, rgb, 1.0f);
    }
    dbrFrameQuads++;
}

static void DBR_DrawDust(const dbrPart_t* pt, const vec3_t pos, int age) {
    vec3_t rgb;
    float f = (float)age / pt->life, a, size;

    a = 0.17f * (1.0f - f) * (1.0f - f) * (f < 0.1f ? f / 0.1f : 1.0f);
    size = pt->size + (pt->size1 - pt->size) * (1.0f - (1.0f - f) * (1.0f - f));
    VectorSet(rgb, pt->rgb[0] / 255.0f * a, pt->rgb[1] / 255.0f * a, pt->rgb[2] / 255.0f * a);
    {
        // Lifted off the surface by half its size: drawn hard (see above),
        // a puff cutting into the floor would show a straight edge; its
        // outer half is thin enough that the cut does not show.
        vec3_t p;

        VectorMA(pos, size * 0.5f, pt->n, p);
        DBR_Glow(WFXT_PUFF, p, size, pt->rot + pt->spin * f, rgb, a);
    }
    dbrFrameQuads++;
}

/* Where a particle is now; qfalse when it is not alive. */
static qboolean DBR_Now(dbrPart_t* pt, int* ageOut, vec3_t pos, vec3_t vel) {
    int age;

    if (!pt->life) {
        return qfalse;
    }
    age = cg.time - pt->t0;
    if (age < 0) {
        return qfalse;
    }
    if (age >= pt->life) {
        pt->life = 0;
        return qfalse;
    }
    DBR_Advance(pt, age);
    if (age >= pt->life) {
        pt->life = 0;
        return qfalse;
    }
    DBR_Eval(pt, (age - pt->ts) * 0.001f, pos, vel);
    if (pt->state != DS_FLY) {
        // lying on the floor: a chip flat just above it, a glow lifted so it
        // does not sink in
        VectorMA(pos, pt->kind == DK_CHIP ? 0.35f : pt->size * 0.55f, pt->n, pos);
    }
    *ageOut = age;
    return qtrue;
}

static void DBR_ResetAll(void) {
    memset(dbrParts, 0, sizeof(dbrParts));
    memset(dbrBursts, 0, sizeof(dbrBursts));
    dbrNextPart = 0;
    dbrNextBurst = 0;
}

static void DBR_CheckRewind(void) {
    if (cg.time < dbrLastTime - 1 || (cg.snap && cg.snap->serverTime < dbrLastServerTime - 1000)) {
        // a seek back in a demo, or a restart: nothing born later may stay
        DBR_ResetAll();
    }
    dbrLastTime = cg.time;
    dbrLastServerTime = cg.snap ? cg.snap->serverTime : 0;
}

/*
Before the lights are ranked (CG_AddLightFx): the hot embers of each impact
light their surroundings, one small warm light at their hot centre.
*/
void CG_ImpactDebrisLights(void) {
    double c0 = 0.0;
    int i, j;

    DBR_Register();
    if (cg_impactDebrisProfile.integer) {
        c0 = DBR_Clock();
    }
    DBR_CheckRewind();
    if (CG_WfxHiddenFrame()) {
        return;
    }
    for (i = 0; i < DBR_MAX_BURSTS; i++) {
        dbrBurst_t* b = &dbrBursts[i];
        vec3_t sum, pos, vel, c, hot[DBR_LIGHT_STARTS];
        float w = 0.0f, hsum = 0.0f, level, hotH[DBR_LIGHT_STARTS];
        int numHot = 0;

        if (!b->embers || !b->count) {
            continue;
        }
        if (cg.time - b->t0 > DBR_MAX_LIFE || cg.time < b->t0) {
            b->embers = qfalse;
            continue;
        }
        VectorClear(sum);
        for (j = 0; j < b->count; j++) {
            dbrPart_t* pt = &dbrParts[(b->first + j) % DBR_MAX_PARTS];
            int age;
            float h;

            if (pt->burst != b->serial || pt->kind != DK_EMBER || !DBR_Now(pt, &age, pos, vel)) {
                continue;
            }
            h = DBR_EmberHeat(pt, age) * DBR_Fade(pt, age, pt->outOfTraces ? 250 : 500);
            if (h < 0.12f) {
                continue;
            }
            VectorMA(sum, h * h, pos, sum);
            w += h * h;
            hsum += h;
            if (!pt->outOfTraces) {
                // The light is walked from the hottest embers (CG_LightFxDebris): they are in open space,
                // unless they are flying on a free path past their last trace.
                int k = numHot < DBR_LIGHT_STARTS ? numHot : DBR_LIGHT_STARTS - 1;

                if (numHot < DBR_LIGHT_STARTS || h > hotH[k]) {
                    while (k > 0 && hotH[k - 1] < h) {
                        hotH[k] = hotH[k - 1];
                        VectorCopy(hot[k - 1], hot[k]);
                        k--;
                    }
                    hotH[k] = h;
                    VectorCopy(pos, hot[k]);
                    if (numHot < DBR_LIGHT_STARTS) {
                        numHot++;
                    }
                }
            }
        }
        if (w <= 0.0f) {
            continue;
        }
        VectorScale(sum, 1.0f / w, pos);
        pos[2] += 6.0f;
        DBR_HeatColor(w / hsum, c);
        level = 0.45f * (float)sqrt(w);
        if (level > 1.2f) {
            level = 1.2f;
        }
        VectorScale(c, level, c);
        CG_LightFxDebris(pos, (const vec3_t*)hot, numHot, 45.0f + 30.0f * (float)sqrt(hsum), c);
    }
    if (cg_impactDebrisProfile.integer) {
        dbrProf.lightUs += DBR_Clock() - c0;
        dbrProf.lightFrames++;
    }
}

static void DBR_RunTest(void);

/*
Once a frame from CG_WeaponFxFrame, before its batch is sent: draws every
particle into it.
*/
void CG_ImpactDebrisDraw(void) {
    double c0 = 0.0;
    int i, n = 0;
    vec3_t pos, vel;

    DBR_Register();
    DBR_CheckRewind();
    if (cg_impactDebrisProfile.integer) {
        c0 = DBR_Clock();
    }
    if (dbrTest.until > cg.time) {
        DBR_RunTest();
    }
    dbrPxPerUnit = cg.refdef.width * 0.5f / (float)tan(DEG2RAD(cg.refdef.fov_x * 0.5f));
    dbrFrameQuads = 0;
    for (i = 0; i < DBR_MAX_PARTS; i++) {
        dbrPart_t* pt = &dbrParts[i];
        int age;

        if (!DBR_Now(pt, &age, pos, vel)) {
            continue;
        }
        n++;
        switch (pt->kind) {
            case DK_CHIP:
                DBR_DrawChip(pt, pos, age * 0.001f,
                             pt->outOfTraces ? DBR_Fade(pt, age, 250) : DBR_Fade(pt, age, DBR_CHIP_FADE));
                break;
            case DK_SPARK:
                DBR_DrawSpark(pt, pos, vel, age);
                break;
            case DK_EMBER:
                DBR_DrawEmber(pt, pos, vel, age);
                break;
            case DK_DUST:
                DBR_DrawDust(pt, pos, age);
                break;
            default:
                break;
        }
    }
    if (cg_impactDebrisProfile.integer) {
        static const int edge[6] = {0, 8, 16, 32, 64, 128};
        int hb = 0;

        {
            double us = DBR_Clock() - c0;

            dbrProf.cpuUs += us;
            if (us > dbrProf.maxFrameUs) {
                dbrProf.maxFrameUs = us;
            }
        }
        dbrProf.frames++;
        while (hb < 6 && dbrFrameTraces > edge[hb]) {
            hb++;
        }
        dbrProf.traceHist[hb]++;
        if (dbrFrameTraces >= DBR_TraceCap()) {
            dbrProf.capFrames++;
        }
        if (dbrFrameDeferred) {
            dbrProf.deferFrames++;
            if (++dbrProf.runFrames > dbrProf.maxRun) {
                dbrProf.maxRun = dbrProf.runFrames;
            }
            if (cg_impactDebrisProfile.integer > 2) {
                CG_Printf("impactdebris frame %d: %d traces, %d plans put off, %d alive\n", cg.time, dbrFrameTraces,
                          dbrFrameDeferred, n);
            }
        } else {
            dbrProf.runFrames = 0;
        }
        dbrProf.parts += n;
        dbrProf.quads += dbrFrameQuads;
        dbrProf.traces += dbrFrameTraces;
        if (n > dbrProf.maxParts) {
            dbrProf.maxParts = n;
        }
        if (dbrFrameTraces > dbrProf.maxTraces) {
            dbrProf.maxTraces = dbrFrameTraces;
        }
    }
    dbrFrameTraces = 0;
    dbrFrameDeferred = 0;
}

/* ----------------------------------------------------------------------- */
/* Commands                                                                 */

void CG_ImpactDebrisProfile_f(void) {
    int f = dbrProf.frames ? dbrProf.frames : 1;
    unsigned h = 0;
    int i, live = 0;

    // A checksum of what is alive now (where each particle is, to 1/16
    // unit): the same demo frame reached by different seeks must match.
    for (i = 0; i < DBR_MAX_PARTS; i++) {
        vec3_t pos, vel;
        int age;

        if (DBR_Now(&dbrParts[i], &age, pos, vel)) {
            // summed, so the slots they happen to sit in do not matter
            h += CG_WfxHash((unsigned)(int)floor(pos[0] * 16.0f), (unsigned)(int)floor(pos[1] * 16.0f),
                            (unsigned)(int)floor(pos[2] * 16.0f) + dbrParts[i].kind * 7919u);
            live++;
        }
    }
    CG_Printf("impactdebris state at %d: %d alive, checksum %08x\n", cg.time, live, h);

    CG_Printf("impactdebris: %d frames, cpu %.3f ms/frame, %.1f particles (max %d), %.1f quads, %.1f traces/frame "
              "(max %d), %d impacts, %d plans put off\n",
              dbrProf.frames, dbrProf.cpuUs / 1000.0 / f, (float)dbrProf.parts / f, dbrProf.maxParts,
              (float)dbrProf.quads / f, (float)dbrProf.traces / f, dbrProf.maxTraces, dbrProf.bursts, dbrProf.deferred);
    CG_Printf("impactdebris traces (cap %d): %d frames used it all, %d put a plan off (longest run %d frames); frames by "
              "traces 0:%d 1-8:%d 9-16:%d 17-32:%d 33-64:%d 65-128:%d more:%d\n",
              DBR_TraceCap(), dbrProf.capFrames, dbrProf.deferFrames, dbrProf.maxRun, dbrProf.traceHist[0],
              dbrProf.traceHist[1], dbrProf.traceHist[2], dbrProf.traceHist[3], dbrProf.traceHist[4],
              dbrProf.traceHist[5], dbrProf.traceHist[6]);
    CG_Printf("impactdebris cost: %.3f us a trace (%d timed), lights (the ember walk included) %.3f ms/frame, worst frame "
              "of the draw %.3f ms\n",
              dbrProf.timedTraces ? dbrProf.traceUs / dbrProf.timedTraces : 0.0, dbrProf.timedTraces,
              dbrProf.lightFrames ? dbrProf.lightUs / 1000.0 / dbrProf.lightFrames : 0.0, dbrProf.maxFrameUs / 1000.0);
    CG_Printf("impactdebris waits: %d plans waited (avg %.1f ms, max %d; <=8 ms %d, <=16 %d, <=33 %d, <=66 %d, <=133 %d, "
              "more %d), %d drew past their surface (avg %.1f ms, max %d)\n",
              dbrProf.waited, dbrProf.waited ? dbrProf.sumWait / dbrProf.waited : 0.0, dbrProf.maxWait,
              dbrProf.waitBucket[0], dbrProf.waitBucket[1], dbrProf.waitBucket[2], dbrProf.waitBucket[3],
              dbrProf.waitBucket[4], dbrProf.waitBucket[5], dbrProf.tunnelled,
              dbrProf.tunnelled ? dbrProf.sumTunnel / dbrProf.tunnelled : 0.0, dbrProf.maxTunnel);
    if (trap_Argc() > 1 && !Q_stricmp(CG_Argv(1), "reset")) {
        memset(&dbrProf, 0, sizeof(dbrProf));
    }
}

/*
impactDebrisTest <rocket|grenade|rail|bullet|shotgun> [stone|metal|wood|dirt|
snow|auto] [count] [seconds]: debris on what the view looks at (count impacts
spread round it), again every 400 ms until seconds have passed.  Demos or
sv_cheats 1.  Ignores cg_impactDebris and cg_occludedFx.
*/
void CG_ImpactDebrisTest_f(void) {
    const char* m;
    int i;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("impactDebrisTest needs a demo or sv_cheats 1\n");
        return;
    }
    if (trap_Argc() < 2) {
        CG_Printf("usage: impactDebrisTest <rocket|grenade|rail|bullet|shotgun> [stone|metal|wood|dirt|snow|auto] "
                  "[count] [seconds]\n");
        return;
    }
    Q_strncpyz(dbrTest.what, CG_Argv(1), sizeof(dbrTest.what));
    dbrTest.mat = -1;
    m = trap_Argc() > 2 ? CG_Argv(2) : "auto";
    for (i = 0; i < DM_NUM; i++) {
        if (!Q_stricmp(m, dbrMats[i].name)) {
            dbrTest.mat = i;
        }
    }
    dbrTest.count = trap_Argc() > 3 ? atoi(CG_Argv(3)) : 1;
    if (dbrTest.count < 1) {
        dbrTest.count = 1;
    }
    if (dbrTest.count > 32) {
        dbrTest.count = 32;
    }
    dbrTest.until = cg.time + 300 + (trap_Argc() > 4 ? (int)(atof(CG_Argv(4)) * 1000.0f) : 0);
    dbrTest.next = cg.time;
    {
        // where it lands, for framing stills
        trace_t tr;
        vec3_t end;

        VectorMA(cg.refdef.vieworg, 4000.0f, cg.refdef.viewaxis[0], end);
        trap_CM_BoxTrace(&tr, cg.refdef.vieworg, end, NULL, NULL, 0, CONTENTS_SOLID);
        if (tr.fraction < 1.0f) {
            i = DBR_Material(tr.endpos, tr.plane.normal, IMPACTSOUND_DEFAULT);
            vec3_t lp, l;

            VectorMA(tr.endpos, 8.0f, tr.plane.normal, lp);
            DBR_Light(lp, l);
            CG_Printf("impactDebrisTest: %.0f units ahead, at %.0f %.0f %.0f, normal %.2f %.2f %.2f, surface %s, "
                      "light %.2f %.2f %.2f\n",
                      4000.0f * tr.fraction, tr.endpos[0], tr.endpos[1], tr.endpos[2], tr.plane.normal[0],
                      tr.plane.normal[1], tr.plane.normal[2], i >= 0 ? dbrMats[i].name : "none", l[0], l[1], l[2]);
        }
    }
}

static void DBR_RunTest(void) {
    vec3_t fwd, end;
    trace_t tr;
    unsigned seed;
    int i, wclass, weapon, mat;

    if (cg.time < dbrTest.next) {
        return;
    }
    dbrTest.next = cg.time + 400;
    if (!Q_stricmp(dbrTest.what, "grenade")) {
        weapon = WP_GRENADE_LAUNCHER;
    } else if (!Q_stricmp(dbrTest.what, "rail")) {
        weapon = WP_RAILGUN;
    } else if (!Q_stricmp(dbrTest.what, "bullet")) {
        weapon = WP_MACHINEGUN;
    } else if (!Q_stricmp(dbrTest.what, "shotgun")) {
        weapon = WP_SHOTGUN;
    } else {
        weapon = WP_ROCKET_LAUNCHER;
    }
    wclass = weapon == WP_RAILGUN ? DW_RAIL
             : weapon == WP_MACHINEGUN ? DW_BULLET
             : weapon == WP_SHOTGUN ? DW_PELLET
                                     : DW_EXPLOSIVE;
    seed = CG_WfxHash((unsigned)cg.time, 0xDEB5u, 0);
    for (i = 0; i < dbrTest.count; i++) {
        VectorCopy(cg.refdef.viewaxis[0], fwd);
        if (i > 0) {
            VectorMA(fwd, DBR_CRand(&seed) * 0.35f, cg.refdef.viewaxis[1], fwd);
            VectorMA(fwd, DBR_CRand(&seed) * 0.2f, cg.refdef.viewaxis[2], fwd);
            VectorNormalize(fwd);
        }
        VectorMA(cg.refdef.vieworg, 4000.0f, fwd, end);
        trap_CM_BoxTrace(&tr, cg.refdef.vieworg, end, NULL, NULL, 0, CONTENTS_SOLID);
        if (tr.fraction >= 1.0f || tr.startsolid) {
            continue;
        }
        mat = dbrTest.mat >= 0 ? dbrTest.mat : DBR_Material(tr.endpos, tr.plane.normal, IMPACTSOUND_DEFAULT);
        if (mat < 0) {
            continue;
        }
        DBR_Spawn(wclass, mat, tr.endpos, tr.plane.normal, cg.time, seed + (unsigned)i * 7919u);
    }
}

void CG_ImpactDebrisInit(void) {
    DBR_Register();
    DBR_ResetAll();
    memset(&dbrProf, 0, sizeof(dbrProf));
    memset(&dbrTest, 0, sizeof(dbrTest));
    dbrLastTime = 0;
    dbrLastServerTime = 0;
}

void CG_ImpactDebrisShutdown(void) {
    if (dbrRegistered && cg_impactDebrisProfile.integer && dbrProf.frames) {
        CG_ImpactDebrisProfile_f();
    }
}
