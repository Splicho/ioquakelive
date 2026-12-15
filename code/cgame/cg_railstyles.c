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

// Rail trail styles 3 to 6 (cg_railStyle, FX-46).
//
//   3 Hypersonic        a white-hot core, a cone of shocked air bending the
//                       view along the line (r_shockwave), then a lit
//                       condensation trail that drifts and curls
//   4 Quantum Spiral    a double helix of sparks that decay and drift like
//                       glowing ash, in thin-film colours over the team colour
//   5 Frozen Lightning  a branching bolt along the shot that freezes, then
//                       melts away from its tips inwards
//   6 Reality Tear      a thin slit where the view splits into its colour
//                       channels (r_shockwave), glowing edges, crystal shards
//                       at the impact
//
// A shot is kept here as its two ends, colours, birth time and a seed, and
// every frame it is drawn again from scratch out of its age: nothing moves by
// steps, so the trail is the same at the same game time however the frames
// fall, follows timescale, pauses and slow motion, and is the same every time
// a demo plays.  It lasts cg_railTrailTime like the stock trail.
//
// Everything is drawn as camera-facing polygons in a handful of batches (one
// per shader).  The line refraction of styles 3 and 6 rides the shock wave
// pass of the OpenGL2 renderer (RT_SHOCKWAVE, frames 3 and 4), under the same
// r_shockwave / cg_shockwave switches as the rail impact ring; without it the
// drawn part still reads on its own.

#include "cg_local.h"

#define RFX_MAX_SHOTS 24
#define RFX_LIGHT_SAMPLES 9
#define RFX_MAX_RIBBON 192
#define RFX_BOLT_POINTS 320
#define RFX_BOLT_LINES 24
#define RFX_MAX_VAPOR 1024

typedef enum {
    RFX_BEAM,  // additive glowing line
    RFX_GLOW,  // additive dot
    RFX_SHARD, // additive crystal
    RFX_VAPOR, // premultiplied puff
    RFX_VOID,  // darkening line
    RFX_NUM_BATCHES
} rfxBatchId_t;

static const int rfxBatchMax[RFX_NUM_BATCHES] = {2048, 2048, 256, RFX_MAX_VAPOR, 256};

typedef struct {
    qhandle_t shader;
    int count, max;
    polyVert_t* verts;
} rfxBatch_t;

static polyVert_t rfxBeamVerts[2048 * 4];
static polyVert_t rfxGlowVerts[2048 * 4];
static polyVert_t rfxShardVerts[256 * 4];
static polyVert_t rfxVaporVerts[RFX_MAX_VAPOR * 4];
static polyVert_t rfxVoidVerts[256 * 4];

static rfxBatch_t rfxBatches[RFX_NUM_BATCHES] = {
    {0, 0, 0, rfxBeamVerts}, {0, 0, 0, rfxGlowVerts}, {0, 0, 0, rfxShardVerts}, {0, 0, 0, rfxVaporVerts}, {0, 0, 0, rfxVoidVerts},
};

typedef struct {
    vec3_t xyz;
    float k; // 0 to 1: how soon it melts, the tips (1) first
    float width;
} rfxBoltPoint_t;

typedef struct {
    int first, count;
} rfxBoltLine_t;

typedef struct {
    qboolean active;
    int style;
    int startTime;
    float life; // ms
    unsigned seed;
    vec3_t start, end, dir, normal;
    vec3_t side, up; // unit, across the line
    float length;
    vec3_t color;  // core colour, 0 to 1
    vec3_t color2; // ring colour
    float light[RFX_LIGHT_SAMPLES]; // how lit the air is along the line, 0 to 1

    // Frozen Lightning: the bolt for the current flicker (variant).
    int boltVariant;
    int numBoltPoints, numBoltLines;
    rfxBoltPoint_t bolt[RFX_BOLT_POINTS];
    rfxBoltLine_t boltLines[RFX_BOLT_LINES];
} rfxShot_t;

static rfxShot_t rfxShots[RFX_MAX_SHOTS];
static qboolean rfxRegistered;

// per frame
static float rfxPixelScale; // pixels per world unit at distance 1
static int rfxQuadBudget;
static int rfxQuads;

// railstyletest: keep firing a test volley until then
static struct {
    int until, next, count, interval;
    vec3_t origin, forward, right, up;
} rfxTest;

typedef struct {
    vec3_t xyz;
    float halfWidth;
    vec4_t c; // additive: final colour (alpha unused); premultiplied: colour, cover
} rfxPt_t;

typedef struct {
    vec3_t xyz;
    float radius, angle, depth;
    vec4_t c;
} rfxPuff_t;

static rfxPuff_t rfxPuffs[RFX_MAX_VAPOR];
static int rfxNumPuffs;

/*
===============================================================================

Seeded randomness and small maths

===============================================================================
*/

static unsigned RFX_Hash(unsigned x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

// 0 to 1, the same for the same seed, index and channel
static float RFX_Rand(unsigned seed, int i, int k) {
    return (RFX_Hash(seed ^ RFX_Hash((unsigned)i * 0x9E3779B9U + (unsigned)k * 0x85EBCA6BU)) & 0xFFFFFF) / 16777216.0f;
}

// -1 to 1
static float RFX_SRand(unsigned seed, int i, int k) {
    return RFX_Rand(seed, i, k) * 2.0f - 1.0f;
}

static float RFX_Clamp01(float x) {
    return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
}

static float RFX_Smooth(float e0, float e1, float x) {
    float t = RFX_Clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

static void RFX_Mix3(const vec3_t a, const vec3_t b, float t, vec3_t out) {
    out[0] = a[0] + (b[0] - a[0]) * t;
    out[1] = a[1] + (b[1] - a[1]) * t;
    out[2] = a[2] + (b[2] - a[2]) * t;
}

// A smooth wobble along the line: the same at the same place, so
// neighbouring puffs and sparks move together and the trail curls as one.
static float RFX_Wave(unsigned seed, float x, int k) {
    float a = RFX_Rand(seed, 101, k) * 6.2832f;
    float b = RFX_Rand(seed, 102, k) * 6.2832f;
    return 0.6f * (float)sin(x + a) + 0.4f * (float)sin(x * 2.17f + b);
}

static float RFX_ViewDepth(const vec3_t p) {
    vec3_t rel;

    VectorSubtract(p, cg.refdef.vieworg, rel);
    return DotProduct(rel, cg.refdef.viewaxis[0]);
}

// Anything right in front of the camera fades out, so a trail never fills
// the view of the player who shot it.
static float RFX_NearFade(const vec3_t p, float nearDist, float farDist) {
    return RFX_Smooth(nearDist, farDist, Distance(p, cg.refdef.vieworg));
}

/*
===============================================================================

Polygon batches

===============================================================================
*/

void CG_RailStylesRegister(void) {
    rfxBatches[RFX_BEAM].shader = trap_R_RegisterShader("ioqlRailBeam");
    rfxBatches[RFX_GLOW].shader = trap_R_RegisterShader("ioqlRailGlow");
    rfxBatches[RFX_SHARD].shader = trap_R_RegisterShader("ioqlRailShard");
    rfxBatches[RFX_VAPOR].shader = trap_R_RegisterShader("ioqlRailVapor");
    rfxBatches[RFX_VOID].shader = trap_R_RegisterShader("ioqlRailVoid");
    rfxRegistered = qtrue;
}

static void RFX_SetColor(polyVert_t* v, const vec4_t c, qboolean premultiplied) {
    int i;

    for (i = 0; i < 3; i++) {
        float x = c[i] * 255.0f;
        v->modulate[i] = (byte)(x <= 0.0f ? 0 : (x >= 255.0f ? 255 : (int)x));
    }
    if (premultiplied) {
        float a = c[3] * 255.0f;
        v->modulate[3] = (byte)(a <= 0.0f ? 0 : (a >= 255.0f ? 255 : (int)a));
    } else {
        v->modulate[3] = 255;
    }
}

static polyVert_t* RFX_NewQuad(rfxBatchId_t id) {
    rfxBatch_t* b = &rfxBatches[id];
    polyVert_t* v;

    if (b->count >= b->max || rfxQuads >= rfxQuadBudget) {
        return NULL;
    }
    v = &b->verts[b->count * 4];
    b->count++;
    rfxQuads++;
    return v;
}

static void RFX_Flush(void) {
    int i;

    for (i = 0; i < RFX_NUM_BATCHES; i++) {
        rfxBatch_t* b = &rfxBatches[i];

        if (b->count && b->shader) {
            trap_R_AddPolysToScene(b->shader, 4, b->verts, b->count);
        }
        b->count = 0;
    }
}

/*
Keeps a line or dot at least minPixels wide on screen: a far trail would
otherwise break up into flickering dots.  It gets as much dimmer as it got
wider, so it does not get brighter with distance either.
*/
static float RFX_MinWidth(const vec3_t p, float* halfWidth, float minPixels) {
    float depth = RFX_ViewDepth(p);
    float pixels;

    if (depth < 1.0f) {
        depth = 1.0f;
    }
    pixels = *halfWidth * 2.0f * rfxPixelScale / depth;
    if (pixels >= minPixels || pixels <= 0.0f) {
        return 1.0f;
    }
    *halfWidth *= minPixels / pixels;
    return pixels / minPixels;
}

/*
A camera-facing strip through the points, each with its own half width and
colour.
*/
static void RFX_Ribbon(rfxBatchId_t id, rfxPt_t* p, int n) {
    vec3_t side[RFX_MAX_RIBBON];
    vec4_t col[RFX_MAX_RIBBON];
    float hw[RFX_MAX_RIBBON];
    qboolean premult = (qboolean)(id == RFX_VAPOR);
    int i;

    if (n < 2) {
        return;
    }
    if (n > RFX_MAX_RIBBON) {
        n = RFX_MAX_RIBBON;
    }

    for (i = 0; i < n; i++) {
        vec3_t tangent, toCam;
        float dim;

        VectorSubtract(p[i < n - 1 ? i + 1 : i].xyz, p[i > 0 ? i - 1 : i].xyz, tangent);
        VectorSubtract(p[i].xyz, cg.refdef.vieworg, toCam);
        CrossProduct(tangent, toCam, side[i]);
        if (VectorNormalize(side[i]) < 1.0e-4f) {
            VectorCopy(cg.refdef.viewaxis[1], side[i]);
        }
        hw[i] = p[i].halfWidth;
        dim = RFX_MinWidth(p[i].xyz, &hw[i], 1.6f);
        Vector4Copy(p[i].c, col[i]);
        if (premult) {
            col[i][3] *= dim;
        }
        col[i][0] *= dim;
        col[i][1] *= dim;
        col[i][2] *= dim;
    }

    for (i = 0; i < n - 1; i++) {
        polyVert_t* v;

        if (col[i][0] + col[i][1] + col[i][2] + col[i + 1][0] + col[i + 1][1] + col[i + 1][2] < 0.004f) {
            continue; // both ends faded out
        }
        v = RFX_NewQuad(id);
        if (!v) {
            return;
        }
        VectorMA(p[i].xyz, -hw[i], side[i], v[0].xyz);
        VectorMA(p[i].xyz, hw[i], side[i], v[1].xyz);
        VectorMA(p[i + 1].xyz, hw[i + 1], side[i + 1], v[2].xyz);
        VectorMA(p[i + 1].xyz, -hw[i + 1], side[i + 1], v[3].xyz);
        v[0].st[0] = 0.0f;
        v[0].st[1] = 0.0f;
        v[1].st[0] = 0.0f;
        v[1].st[1] = 1.0f;
        v[2].st[0] = 1.0f;
        v[2].st[1] = 1.0f;
        v[3].st[0] = 1.0f;
        v[3].st[1] = 0.0f;
        RFX_SetColor(&v[0], col[i], premult);
        RFX_SetColor(&v[1], col[i], premult);
        RFX_SetColor(&v[2], col[i + 1], premult);
        RFX_SetColor(&v[3], col[i + 1], premult);
    }
}

static void RFX_Sprite(rfxBatchId_t id, const vec3_t org, float radius, float angle, const vec4_t color) {
    polyVert_t* v;
    vec3_t right, up;
    vec4_t c;
    float s, co, dim;
    qboolean premult = (qboolean)(id == RFX_VAPOR);

    dim = RFX_MinWidth(org, &radius, 1.5f);
    Vector4Copy(color, c);
    c[0] *= dim;
    c[1] *= dim;
    c[2] *= dim;
    if (premult) {
        c[3] *= dim;
    }
    if (c[0] + c[1] + c[2] < 0.004f && (!premult || c[3] < 0.004f)) {
        return;
    }

    v = RFX_NewQuad(id);
    if (!v) {
        return;
    }
    s = (float)sin(angle);
    co = (float)cos(angle);
    VectorScale(cg.refdef.viewaxis[1], co * radius, right);
    VectorMA(right, s * radius, cg.refdef.viewaxis[2], right);
    VectorScale(cg.refdef.viewaxis[2], co * radius, up);
    VectorMA(up, -s * radius, cg.refdef.viewaxis[1], up);

    VectorAdd(org, right, v[0].xyz);
    VectorAdd(v[0].xyz, up, v[0].xyz);
    VectorSubtract(org, right, v[1].xyz);
    VectorAdd(v[1].xyz, up, v[1].xyz);
    VectorSubtract(org, right, v[2].xyz);
    VectorSubtract(v[2].xyz, up, v[2].xyz);
    VectorAdd(org, right, v[3].xyz);
    VectorSubtract(v[3].xyz, up, v[3].xyz);
    v[0].st[0] = 1.0f;
    v[0].st[1] = 0.0f;
    v[1].st[0] = 0.0f;
    v[1].st[1] = 0.0f;
    v[2].st[0] = 0.0f;
    v[2].st[1] = 1.0f;
    v[3].st[0] = 1.0f;
    v[3].st[1] = 1.0f;
    RFX_SetColor(&v[0], c, premult);
    RFX_SetColor(&v[1], c, premult);
    RFX_SetColor(&v[2], c, premult);
    RFX_SetColor(&v[3], c, premult);
}

// Vapour is blended over the world, so it is drawn back to front.
static void RFX_AddPuff(const vec3_t xyz, float radius, float angle, const vec4_t c) {
    rfxPuff_t* p;

    if (rfxNumPuffs >= RFX_MAX_VAPOR || c[3] < 0.004f) {
        return;
    }
    p = &rfxPuffs[rfxNumPuffs++];
    VectorCopy(xyz, p->xyz);
    p->radius = radius;
    p->angle = angle;
    p->depth = RFX_ViewDepth(xyz);
    Vector4Copy(c, p->c);
}

static int RFX_ComparePuffs(const void* a, const void* b) {
    float da = ((const rfxPuff_t*)a)->depth, db = ((const rfxPuff_t*)b)->depth;

    return da > db ? -1 : (da < db ? 1 : 0);
}

static void RFX_DrawPuffs(void) {
    int i;

    if (!rfxNumPuffs) {
        return;
    }
    qsort(rfxPuffs, rfxNumPuffs, sizeof(rfxPuffs[0]), RFX_ComparePuffs);
    for (i = 0; i < rfxNumPuffs; i++) {
        if (rfxPuffs[i].depth > 1.0f) {
            RFX_Sprite(RFX_VAPOR, rfxPuffs[i].xyz, rfxPuffs[i].radius, rfxPuffs[i].angle, rfxPuffs[i].c);
        }
    }
    rfxNumPuffs = 0;
}

// A straight glowing line from a to b, cut in pieces so its width can follow
// the distance.
static void RFX_Line(rfxBatchId_t id, const vec3_t a, const vec3_t b, float halfWidth, const vec3_t color, float fadeIn) {
    rfxPt_t pts[17];
    float len = Distance(a, b);
    int i, n;

    n = (int)(len / 96.0f) + 2;
    if (n > 17) {
        n = 17;
    }
    for (i = 0; i < n; i++) {
        float t = i / (float)(n - 1);
        float f = fadeIn > 0.0f ? RFX_Smooth(0.0f, fadeIn, t * len) : 1.0f;

        pts[i].xyz[0] = a[0] + (b[0] - a[0]) * t;
        pts[i].xyz[1] = a[1] + (b[1] - a[1]) * t;
        pts[i].xyz[2] = a[2] + (b[2] - a[2]) * t;
        pts[i].halfWidth = halfWidth;
        VectorScale(color, f, pts[i].c);
        pts[i].c[3] = 1.0f;
    }
    RFX_Ribbon(id, pts, n);
}

/*
===============================================================================

Shots

===============================================================================
*/

static void RFX_PointOnLine(const rfxShot_t* shot, float u, vec3_t out) {
    VectorMA(shot->start, u * shot->length, shot->dir, out);
}

static float RFX_LightAt(const rfxShot_t* shot, float u) {
    float x = RFX_Clamp01(u) * (RFX_LIGHT_SAMPLES - 1);
    int i = (int)x;

    if (i >= RFX_LIGHT_SAMPLES - 1) {
        return shot->light[RFX_LIGHT_SAMPLES - 1];
    }
    x -= i;
    return shot->light[i] * (1.0f - x) + shot->light[i + 1] * x;
}

static rfxShot_t* RFX_AllocShot(void) {
    rfxShot_t* oldest = &rfxShots[0];
    int i;

    for (i = 0; i < RFX_MAX_SHOTS; i++) {
        if (!rfxShots[i].active) {
            return &rfxShots[i];
        }
        if (rfxShots[i].startTime < oldest->startTime) {
            oldest = &rfxShots[i];
        }
    }
    return oldest;
}

/*
Midpoint displacement between two points: a jagged line of 2^levels
segments.  The offsets lie across dir, smaller near the ends (taper).
*/
static int RFX_Jag(const rfxShot_t* shot, unsigned seed, const vec3_t a, const vec3_t b, int levels, float rough,
                   qboolean taperStart, vec3_t* out) {
    int n = 1 << levels;
    int step, i, k = 0;
    vec3_t d, s, u;
    float len;

    VectorCopy(a, out[0]);
    VectorCopy(b, out[n]);
    VectorSubtract(b, a, d);
    len = VectorNormalize(d);
    PerpendicularVector(s, d);
    CrossProduct(d, s, u);

    for (step = n; step > 1; step >>= 1) {
        // jagged, but never swinging far off the line: the shot stays readable
        float amp = MIN(len * rough, 56.0f) * step / (float)n;

        for (i = step / 2; i < n; i += step) {
            vec3_t mid;
            float t = i / (float)n;
            float taper = taperStart ? RFX_Smooth(0.0f, 0.15f, t) : 1.0f;

            taper *= RFX_Smooth(0.0f, 0.06f, 1.0f - t) * 0.6f + 0.4f;
            mid[0] = 0.5f * (out[i - step / 2][0] + out[i + step / 2][0]);
            mid[1] = 0.5f * (out[i - step / 2][1] + out[i + step / 2][1]);
            mid[2] = 0.5f * (out[i - step / 2][2] + out[i + step / 2][2]);
            VectorMA(mid, amp * taper * RFX_SRand(seed, i + step * 977, 1), s, mid);
            VectorMA(mid, amp * taper * RFX_SRand(seed, i + step * 977, 2), u, out[i]);
            k++;
        }
    }
    (void)shot;
    return n + 1;
}

/*
The bolt of a Frozen Lightning shot: a trunk from the muzzle to the impact,
a few branches off it and a twig or two off those.  k says how soon each
point melts: the trunk's middle last (0), its ends at 0.5, every branch from
0.5 at its root to 1 at its tip.
*/
static void RFX_BuildBolt(rfxShot_t* shot, int variant) {
    vec3_t pts[65];
    unsigned seed = RFX_Hash(shot->seed + 0x51ED * (unsigned)(variant + 1));
    int levels, n, i, b, numBranches;
    float len = shot->length;

    shot->numBoltPoints = 0;
    shot->numBoltLines = 0;
    shot->boltVariant = variant;

    levels = len > 1500.0f ? 6 : (len > 400.0f ? 5 : 4);
    n = RFX_Jag(shot, seed, shot->start, shot->end, levels, 0.05f, qtrue, pts);
    shot->boltLines[0].first = 0;
    shot->boltLines[0].count = n;
    for (i = 0; i < n; i++) {
        rfxBoltPoint_t* p = &shot->bolt[i];
        float u = i / (float)(n - 1);

        VectorCopy(pts[i], p->xyz);
        p->k = 0.5f * (float)fabs(2.0f * u - 1.0f);
        p->width = 1.0f;
    }
    shot->numBoltPoints = n;
    shot->numBoltLines = 1;

    numBranches = 3 + (int)(len / 260.0f);
    if (numBranches > 9) {
        numBranches = 9;
    }
    for (b = 0; b < numBranches && shot->numBoltLines < RFX_BOLT_LINES; b++) {
        float u = 0.08f + 0.84f * RFX_Rand(seed, b, 10);
        int root = (int)(u * (n - 1) + 0.5f);
        float blen = len * (0.04f + 0.05f * RFX_Rand(seed, b, 11));
        float rootK = shot->bolt[root].k;
        vec3_t bdir, tip;
        int first, bn, twig;

        if (blen > 150.0f) {
            blen = 150.0f;
        }
        if (blen < 24.0f) {
            blen = 24.0f;
        }
        // forward and out, 25 to 55 degrees off the trunk
        VectorScale(shot->dir, 1.0f, bdir);
        {
            float ang = (20.0f + 25.0f * RFX_Rand(seed, b, 12)) * (float)M_PI / 180.0f;
            float rot = RFX_Rand(seed, b, 13) * 6.2832f;
            vec3_t across;

            VectorScale(shot->side, (float)cos(rot), across);
            VectorMA(across, (float)sin(rot), shot->up, across);
            VectorScale(shot->dir, (float)cos(ang), bdir);
            VectorMA(bdir, (float)sin(ang), across, bdir);
        }
        VectorMA(shot->bolt[root].xyz, blen, bdir, tip);

        if (shot->numBoltPoints + 17 > RFX_BOLT_POINTS) {
            break;
        }
        bn = RFX_Jag(shot, seed + 31 * b, shot->bolt[root].xyz, tip, 3, 0.16f, qfalse, pts);
        first = shot->numBoltPoints;
        for (i = 0; i < bn; i++) {
            rfxBoltPoint_t* p = &shot->bolt[first + i];
            float t = i / (float)(bn - 1);

            VectorCopy(pts[i], p->xyz);
            p->k = MAX(rootK, 0.5f) + (1.0f - MAX(rootK, 0.5f)) * t;
            p->width = 0.6f * (1.0f - 0.5f * t);
        }
        shot->boltLines[shot->numBoltLines].first = first;
        shot->boltLines[shot->numBoltLines].count = bn;
        shot->numBoltLines++;
        shot->numBoltPoints += bn;

        // twigs
        for (twig = 0; twig < 2 && shot->numBoltLines < RFX_BOLT_LINES; twig++) {
            int at;
            vec3_t tdir, ttip;
            float tlen;
            int tfirst, tn;

            if (RFX_Rand(seed, b * 7 + twig, 20) < 0.35f || shot->numBoltPoints + 9 > RFX_BOLT_POINTS) {
                continue;
            }
            at = first + 2 + (int)(RFX_Rand(seed, b * 7 + twig, 21) * (bn - 4));
            tlen = blen * (0.3f + 0.25f * RFX_Rand(seed, b * 7 + twig, 22));
            tdir[0] = bdir[0] + 0.9f * RFX_SRand(seed, b * 7 + twig, 23);
            tdir[1] = bdir[1] + 0.9f * RFX_SRand(seed, b * 7 + twig, 24);
            tdir[2] = bdir[2] + 0.9f * RFX_SRand(seed, b * 7 + twig, 25);
            VectorNormalize(tdir);
            VectorMA(shot->bolt[at].xyz, tlen, tdir, ttip);
            tn = RFX_Jag(shot, seed + 977 * (b + 1) + twig, shot->bolt[at].xyz, ttip, 3, 0.18f, qfalse, pts);
            tfirst = shot->numBoltPoints;
            for (i = 0; i < tn; i++) {
                rfxBoltPoint_t* p = &shot->bolt[tfirst + i];
                float t = i / (float)(tn - 1);
                float k0 = shot->bolt[at].k;

                VectorCopy(pts[i], p->xyz);
                p->k = k0 + (1.0f - k0) * t;
                p->width = 0.35f * (1.0f - 0.5f * t);
            }
            shot->boltLines[shot->numBoltLines].first = tfirst;
            shot->boltLines[shot->numBoltLines].count = tn;
            shot->numBoltLines++;
            shot->numBoltPoints += tn;
        }
    }
}

/*
Called from CG_RailTrail for cg_railStyle 3 and up.  start is the drawn
muzzle (already moved to the gun), end the impact.  color is the core colour,
color2 the ring colour, both 0 to 1.  Returns qfalse if the shot is not drawn
here (the caller then draws the stock trail).
*/
qboolean CG_RailStyleShot(int style, const vec3_t start, const vec3_t end, const vec3_t color, const vec3_t color2) {
    rfxShot_t* shot;
    trace_t tr;
    vec3_t a, b;
    int i;

    if (style < 3 || style > 6 || cg_railTrailTime.value <= 0.0f) {
        return qfalse;
    }
    if (!rfxRegistered) {
        CG_RailStylesRegister();
    }

    shot = RFX_AllocShot();
    memset(shot, 0, sizeof(*shot));
    shot->active = qtrue;
    shot->style = style;
    shot->startTime = cg.time;
    shot->life = cg_railTrailTime.value > 50.0f ? cg_railTrailTime.value : 50.0f;
    VectorCopy(start, shot->start);
    VectorCopy(end, shot->end);
    VectorSubtract(end, start, shot->dir);
    shot->length = VectorNormalize(shot->dir);
    if (shot->length < 1.0f) {
        shot->active = qfalse;
        return qtrue;
    }
    PerpendicularVector(shot->side, shot->dir);
    CrossProduct(shot->dir, shot->side, shot->up);
    VectorCopy(color, shot->color);
    VectorCopy(color2, shot->color2);
    // the same shot gives the same seed: a demo plays it the same every time
    shot->seed = RFX_Hash((unsigned)cg.time * 2654435761U ^ RFX_Hash((unsigned)(int)end[0] * 73856093U ^
                                                                   (unsigned)(int)end[1] * 19349663U ^
                                                                   (unsigned)(int)end[2] * 83492791U));
    shot->boltVariant = -1;

    // the surface it hit, for the shards
    VectorMA(end, -8.0f, shot->dir, a);
    VectorMA(end, 8.0f, shot->dir, b);
    CG_Trace(&tr, a, NULL, NULL, b, -1, MASK_SOLID);
    if (tr.fraction < 1.0f) {
        VectorCopy(tr.plane.normal, shot->normal);
    } else {
        VectorNegate(shot->dir, shot->normal);
    }

    // how lit the air is along the line, for the vapour
    for (i = 0; i < RFX_LIGHT_SAMPLES; i++) {
        vec3_t p, ambient, directed, lightDir;
        float l;

        RFX_PointOnLine(shot, i / (float)(RFX_LIGHT_SAMPLES - 1), p);
        if (trap_R_LightForPoint(p, ambient, directed, lightDir)) {
            l = (VectorLength(ambient) + 0.6f * VectorLength(directed)) / (255.0f * 1.7320508f);
            shot->light[i] = 0.45f + 0.55f * RFX_Clamp01(l * 1.6f);
        } else {
            shot->light[i] = 0.75f;
        }
    }
    return qtrue;
}

/*
===============================================================================

3: Hypersonic

===============================================================================
*/

#define HYPER_SHOCK_MS 460.0f
#define HYPER_SWEEP_MS 70.0f

static void RFX_DrawHypersonic(rfxShot_t* shot, float age) {
    const float L = shot->life;
    float f = age / L;
    float fade = (1.0f - f) * (1.0f - f);
    vec3_t white = {1.0f, 1.0f, 1.0f}, c;
    int i, n;

    // the white-hot core, then a fading thread
    VectorScale(white, (0.35f + 0.9f * (float)exp(-age / 90.0f)) * fade, c);
    RFX_Line(RFX_BEAM, shot->start, shot->end, 2.0f + 2.5f * (float)exp(-age / 80.0f), c, 24.0f);
    // its glow in the team colour, a trace of which stays with the trail
    VectorScale(shot->color, 1.0f * (float)exp(-age / 220.0f) + 0.22f * fade, c);
    RFX_Line(RFX_BEAM, shot->start, shot->end, 7.0f + 10.0f * RFX_Clamp01(age / 250.0f), c, 32.0f);

    // the shock: bends the view (r_shockwave), and a faint sheath of hot air
    if (age < HYPER_SHOCK_MS) {
        float t = age / HYPER_SHOCK_MS;
        float radius = 8.0f + 40.0f * (float)sqrt(t);
        float strength = (1.0f - t) * (float)sqrt(1.0f - t) * RFX_Smooth(0.0f, 0.04f, t);

        if (CG_ShockwaveLineWanted()) {
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SHOCKWAVE;
            re.frame = 3;
            VectorCopy(shot->start, re.origin);
            VectorCopy(shot->end, re.oldorigin);
            re.radius = radius;
            re.width = 9.0f + 7.0f * t;
            re.shaderTexCoord[0] = strength;
            re.shaderTexCoord[1] = age / HYPER_SWEEP_MS;
            trap_R_AddRefEntityToScene(&re);
        }
        VectorScale(shot->color, 0.07f * strength, c);
        RFX_Line(RFX_BEAM, shot->start, shot->end, radius, c, 48.0f);
    }

    // condensation: lit puffs born just behind the shock, drifting and curling
    n = (int)(shot->length / 9.0f);
    n = n < 8 ? 8 : (n > 220 ? 220 : n);
    for (i = 0; i < n; i++) {
        float u = (i + 0.5f + 0.4f * RFX_SRand(shot->seed, i, 1)) / n;
        float along = u * shot->length;
        float birth = 25.0f + u * HYPER_SWEEP_MS + 30.0f * RFX_Rand(shot->seed, i, 2);
        float plife = L * (0.8f + 0.2f * RFX_Rand(shot->seed, i, 3)) - birth;
        float a = age - birth;
        float pf, s, theta, rho, radius, cover, lit;
        vec3_t p, wind;
        vec4_t col;

        if (a < 0.0f || plife <= 0.0f || a >= plife) {
            continue;
        }
        pf = a / plife;
        s = a / 1000.0f;

        // curls: neighbours share their phase, so the trail turns as one
        theta = 3.1416f * RFX_Wave(shot->seed, along / 140.0f, 1) +
                (1.4f + 0.8f * RFX_Rand(shot->seed, i, 4)) * s * (RFX_Wave(shot->seed, along / 300.0f, 2) > 0.0f ? 1.0f : -1.0f);
        rho = (2.0f + 11.0f * (1.0f - (float)exp(-a / 380.0f))) * (0.65f + 0.35f * RFX_Wave(shot->seed, along / 90.0f, 3));
        RFX_PointOnLine(shot, u, p);
        VectorMA(p, rho * (float)cos(theta), shot->side, p);
        VectorMA(p, rho * (float)sin(theta), shot->up, p);
        // a slow wind and a little rise, the same for the whole shot
        wind[0] = 7.0f * RFX_SRand(shot->seed, 0, 5);
        wind[1] = 7.0f * RFX_SRand(shot->seed, 0, 6);
        wind[2] = 5.0f + 3.0f * RFX_Rand(shot->seed, 0, 7);
        VectorMA(p, s, wind, p);
        p[2] += 3.0f * RFX_Wave(shot->seed, along / 60.0f + s * 1.3f, 4) * s;

        radius = (7.0f + 5.0f * RFX_Rand(shot->seed, i, 8)) * (0.35f + 0.65f * (1.0f - (float)exp(-a / 260.0f))) + 10.0f * s;
        cover = 0.62f * RFX_Smooth(0.0f, 0.08f, pf) * (float)pow(1.0f - pf, 0.8f);
        cover *= RFX_Smooth(16.0f, 64.0f, along) * RFX_NearFade(p, 32.0f, 140.0f);
        if (cover < 0.004f) {
            continue;
        }
        lit = RFX_LightAt(shot, u) * (0.88f + 0.12f * RFX_Rand(shot->seed, i, 9));
        // a cool white, a touch of the team colour while it is fresh
        col[0] = lit * (0.92f + 0.08f * shot->color[0] * (1.0f - pf)) * cover;
        col[1] = lit * (0.95f + 0.05f * shot->color[1] * (1.0f - pf)) * cover;
        col[2] = lit * 1.0f * cover;
        col[3] = cover;
        RFX_AddPuff(p, radius, RFX_Rand(shot->seed, i, 10) * 6.2832f + s * RFX_SRand(shot->seed, i, 11), col);
    }
}

/*
===============================================================================

4: Quantum Spiral

===============================================================================
*/

#define SPIRAL_PITCH 84.0f
#define SPIRAL_SWEEP_MS 45.0f

// Thin-film interference: a soap-bubble colour for a film this thick (in
// waves of red); red, green and blue go round at their own rates.
static void RFX_ThinFilm(float thickness, vec3_t out) {
    out[0] = 0.5f + 0.5f * (float)cos(6.2832f * thickness * 1.00f);
    out[1] = 0.5f + 0.5f * (float)cos(6.2832f * thickness * 1.22f + 0.6f);
    out[2] = 0.5f + 0.5f * (float)cos(6.2832f * thickness * 1.45f + 1.2f);
}

static void RFX_SpiralPoint(const rfxShot_t* shot, float along, float theta, float rho, vec3_t out) {
    VectorMA(shot->start, along, shot->dir, out);
    VectorMA(out, rho * (float)cos(theta), shot->side, out);
    VectorMA(out, rho * (float)sin(theta), shot->up, out);
}

static void RFX_DrawSpiral(rfxShot_t* shot, float age) {
    const float L = shot->life;
    float f = age / L;
    float spin = RFX_Rand(shot->seed, 0, 30) < 0.5f ? -1.0f : 1.0f;
    float phase = RFX_Rand(shot->seed, 0, 31) * 6.2832f;
    float ds, s = age / 1000.0f;
    vec3_t c;
    int strand, i, n;

    // a thin core in the team colour
    VectorScale(shot->color, 0.15f + 0.85f * (float)exp(-age / 140.0f), c);
    VectorScale(c, RFX_Clamp01(1.0f - f / 0.45f), c);
    RFX_Line(RFX_BEAM, shot->start, shot->end, 1.8f, c, 24.0f);

    // the helix itself while it is fresh
    if (age < 0.6f * L) {
        float g = (float)exp(-age / 300.0f) * (1.0f - age / (0.6f * L));

        for (strand = 0; strand < 2; strand++) {
            rfxPt_t pts[RFX_MAX_RIBBON];
            int np = (int)(shot->length / 10.0f) + 2;
            float rho = 6.0f + 6.0f * (1.0f - (float)exp(-age / 500.0f));

            if (np > RFX_MAX_RIBBON) {
                np = RFX_MAX_RIBBON;
            }
            for (i = 0; i < np; i++) {
                float along = shot->length * i / (float)(np - 1);
                float theta = along / SPIRAL_PITCH * 6.2832f + strand * 3.1416f + phase + spin * 0.9f * s;
                vec3_t film;
                float reveal = RFX_Smooth(0.0f, 1.0f, (age - along / shot->length * SPIRAL_SWEEP_MS) / 20.0f);

                RFX_SpiralPoint(shot, along, theta, rho, pts[i].xyz);
                RFX_ThinFilm(1.3f + along / 400.0f + 0.4f * strand, film);
                pts[i].halfWidth = 1.7f;
                pts[i].c[0] = (0.5f * shot->color[0] + 0.7f * film[0]) * g * reveal * RFX_Smooth(16.0f, 48.0f, along);
                pts[i].c[1] = (0.5f * shot->color[1] + 0.7f * film[1]) * g * reveal * RFX_Smooth(16.0f, 48.0f, along);
                pts[i].c[2] = (0.5f * shot->color[2] + 0.7f * film[2]) * g * reveal * RFX_Smooth(16.0f, 48.0f, along);
                pts[i].c[3] = 1.0f;
            }
            RFX_Ribbon(RFX_BEAM, pts, np);
        }
    }

    // the ash: sparks on two strands that drift off, cool and shift colour
    ds = shot->length * 2.0f / 320.0f;
    if (ds < 4.0f) {
        ds = 4.0f;
    }
    n = (int)(shot->length / ds);
    for (strand = 0; strand < 2; strand++) {
        for (i = 0; i < n; i++) {
            int id = strand * 4096 + i;
            float along = (i + 0.5f + 0.3f * RFX_SRand(shot->seed, id, 1)) * ds;
            float birth = along / shot->length * SPIRAL_SWEEP_MS;
            float plife = L * (0.7f + 0.3f * RFX_Rand(shot->seed, id, 2)) - birth;
            float a = age - birth;
            float pf, ps, theta, rho, size, bright, flicker;
            vec3_t p, film, col3;
            vec4_t col;

            if (a < 0.0f || plife <= 0.0f || a >= plife) {
                continue;
            }
            pf = a / plife;
            ps = a / 1000.0f;

            theta = along / SPIRAL_PITCH * 6.2832f + strand * 3.1416f + phase + spin * 0.9f * ps +
                    0.35f * RFX_SRand(shot->seed, id, 3) * ps;
            rho = 6.0f + 10.0f * (1.0f - (float)exp(-a / 600.0f)) + 6.0f * RFX_Rand(shot->seed, id, 4) * pf;
            RFX_SpiralPoint(shot, along, theta, rho, p);
            // ash rises and wanders
            p[2] += (6.0f + 10.0f * RFX_Rand(shot->seed, id, 5)) * ps * ps + 2.5f * RFX_Wave(shot->seed, along / 50.0f + ps * 2.0f, 6) * ps;
            VectorMA(p, 4.0f * RFX_Wave(shot->seed, along / 70.0f + ps * 1.7f, 7) * ps, shot->side, p);

            flicker = 0.7f + 0.3f * (float)sin(a * (0.018f + 0.02f * RFX_Rand(shot->seed, id, 8)) + 6.2832f * RFX_Rand(shot->seed, id, 9));
            bright = 2.2f * flicker * (float)pow(1.0f - pf, 0.6f) * (1.0f + 1.2f * (float)exp(-a / 90.0f));
            bright *= RFX_Smooth(12.0f, 40.0f, along) * RFX_NearFade(p, 24.0f, 90.0f);
            if (bright < 0.01f) {
                continue;
            }

            // the film thins as it cools: the colour runs through the bands
            RFX_ThinFilm(0.6f + 1.4f * (1.0f - pf) + 0.5f * RFX_Rand(shot->seed, id, 10) + 0.15f * (float)sin(theta), film);
            col3[0] = 0.45f * shot->color[0] + 0.75f * film[0];
            col3[1] = 0.45f * shot->color[1] + 0.75f * film[1];
            col3[2] = 0.45f * shot->color[2] + 0.75f * film[2];
            size = (4.0f + 2.5f * RFX_Rand(shot->seed, id, 11)) * (1.0f - 0.45f * pf);
            col[0] = col3[0] * bright;
            col[1] = col3[1] * bright;
            col[2] = col3[2] * bright;
            col[3] = 1.0f;
            RFX_Sprite(RFX_GLOW, p, size, 0.0f, col);
        }
    }
}

/*
===============================================================================

5: Frozen Lightning

===============================================================================
*/

#define BOLT_FLICKER_MS 35
#define BOLT_FLICKERS 3

/*
Draws the parts of a polyline whose points have not melted yet (k below
threshold), cutting the segment where it crosses.  A melting end gets a small
sparkle.
*/
static void RFX_BoltLine(const rfxShot_t* shot, const rfxBoltLine_t* line, float threshold, float glow, float core,
                         const vec3_t ice) {
    rfxPt_t halo[RFX_MAX_RIBBON], hot[RFX_MAX_RIBBON];
    int i, n = 0;

#define BOLT_EMIT(p, w)                                                         \
    do {                                                                        \
        if (n < RFX_MAX_RIBBON) {                                               \
            VectorCopy(p, halo[n].xyz);                                         \
            VectorCopy(p, hot[n].xyz);                                          \
            halo[n].halfWidth = 6.0f * (w);                                     \
            hot[n].halfWidth = 1.5f * (w) + 0.5f;                               \
            VectorScale(ice, glow * RFX_NearFade(p, 24.0f, 160.0f), halo[n].c); \
            hot[n].c[0] = (0.55f + 0.45f * ice[0]) * core;                      \
            hot[n].c[1] = (0.55f + 0.45f * ice[1]) * core;                      \
            hot[n].c[2] = (0.55f + 0.45f * ice[2]) * core;                      \
            halo[n].c[3] = hot[n].c[3] = 1.0f;                                  \
            n++;                                                                \
        }                                                                       \
    } while (0)

#define BOLT_FLUSH()                         \
    do {                                     \
        RFX_Ribbon(RFX_BEAM, halo, n);       \
        RFX_Ribbon(RFX_BEAM, hot, n);        \
        n = 0;                               \
    } while (0)

    for (i = 0; i < line->count - 1; i++) {
        const rfxBoltPoint_t* a = &shot->bolt[line->first + i];
        const rfxBoltPoint_t* b = &shot->bolt[line->first + i + 1];
        qboolean inA = (qboolean)(a->k < threshold), inB = (qboolean)(b->k < threshold);

        if (inA && inB) {
            if (!n) {
                BOLT_EMIT(a->xyz, a->width);
            }
            BOLT_EMIT(b->xyz, b->width);
        } else if (inA || inB) {
            float t = (threshold - a->k) / (b->k - a->k);
            vec3_t cut;
            vec4_t spark;

            cut[0] = a->xyz[0] + (b->xyz[0] - a->xyz[0]) * t;
            cut[1] = a->xyz[1] + (b->xyz[1] - a->xyz[1]) * t;
            cut[2] = a->xyz[2] + (b->xyz[2] - a->xyz[2]) * t;
            if (inA) {
                if (!n) {
                    BOLT_EMIT(a->xyz, a->width);
                }
                BOLT_EMIT(cut, a->width);
                BOLT_FLUSH();
            } else {
                BOLT_EMIT(cut, b->width);
                BOLT_EMIT(b->xyz, b->width);
            }
            // the melting tip glints
            spark[0] = (0.6f + 0.4f * ice[0]) * core * 1.2f;
            spark[1] = (0.6f + 0.4f * ice[1]) * core * 1.2f;
            spark[2] = (0.6f + 0.4f * ice[2]) * core * 1.2f;
            spark[3] = 1.0f;
            RFX_Sprite(RFX_GLOW, cut, 3.0f + 2.0f * a->width, 0.0f, spark);
        } else if (n) {
            BOLT_FLUSH();
        }
    }
    if (n) {
        BOLT_FLUSH();
    }
#undef BOLT_EMIT
#undef BOLT_FLUSH
}

static void RFX_DrawFrozen(rfxShot_t* shot, float age) {
    const float L = shot->life;
    int variant = (int)(age / BOLT_FLICKER_MS);
    float hold = MIN(0.25f * L, 220.0f);
    float p, threshold, flash, glow, core;
    vec3_t ice, iceWhite = {0.72f, 0.9f, 1.0f};
    int i;

    if (variant > BOLT_FLICKERS) {
        variant = BOLT_FLICKERS; // frozen from here on
    }
    if (shot->boltVariant != variant) {
        RFX_BuildBolt(shot, variant);
    }

    p = age <= hold ? 0.0f : RFX_Clamp01((age - hold) / (L - hold));
    threshold = 1.0f - p * 1.02f;
    flash = (float)exp(-age / 60.0f);
    RFX_Mix3(shot->color, iceWhite, 0.55f, ice);
    glow = 0.45f * (1.0f - 0.5f * p) + 0.5f * flash;
    core = 0.75f * (1.0f - 0.35f * p) + 0.6f * flash;

    for (i = 0; i < shot->numBoltLines; i++) {
        RFX_BoltLine(shot, &shot->boltLines[i], threshold, glow, core, ice);
    }

    // frost twinkling on the trunk while it holds
    for (i = 2; i < shot->boltLines[0].count - 2; i += 3) {
        const rfxBoltPoint_t* bp = &shot->bolt[i];
        float tw;
        vec4_t c;

        if (bp->k >= threshold) {
            continue;
        }
        tw = (float)sin(age * 0.02f * (1.0f + RFX_Rand(shot->seed, i, 40)) + 6.2832f * RFX_Rand(shot->seed, i, 41));
        tw = tw > 0.0f ? tw * tw * tw : 0.0f;
        c[0] = (0.5f + 0.5f * ice[0]) * tw * 0.8f;
        c[1] = (0.5f + 0.5f * ice[1]) * tw * 0.8f;
        c[2] = (0.5f + 0.5f * ice[2]) * tw * 0.8f;
        c[3] = 1.0f;
        RFX_Sprite(RFX_GLOW, bp->xyz, 2.5f, 0.0f, c);
    }
}

/*
===============================================================================

6: Reality Tear

===============================================================================
*/

#define TEAR_HALF_WIDTH 4.5f

// how wide the tear is at u (0 to 1 along it), as the shader works it out
// (shockwave_fp.glsl); depth is the view distance there
static float RFX_TearHalfWidth(const rfxShot_t* shot, float u, float open, float zip, float depth) {
    float m = (float)fabs(2.0f * u - 1.0f);
    float along = u * shot->length;
    float ends = RFX_Smooth(0.0f, 40.0f, along) * RFX_Smooth(0.0f, 24.0f, shot->length - along);

    return TEAR_HALF_WIDTH * open * ends * RFX_Smooth(0.0f, 0.12f, zip - m) *
           (0.35f + 0.65f * (float)sqrt(MAX(1.0f - m * m, 0.0f))) * Com_Clamp(1.0f, 4.0f, depth / 400.0f) *
           RFX_Smooth(24.0f, 120.0f, depth);
}

static void RFX_DrawTear(rfxShot_t* shot, float age) {
    const float L = shot->life;
    float total = Com_Clamp(200.0f, 650.0f, 0.6f * L);
    float open = RFX_Smooth(0.0f, 60.0f, age);
    float zip = age < 0.45f * total ? 1.12f : 1.12f * (1.0f - (age - 0.45f * total) / (0.55f * total));
    float f = age / L;
    vec3_t edge, c, toCam, across;
    int i, np;
    qboolean refract = CG_ShockwaveLineWanted();

    edge[0] = 0.45f * shot->color[0] + 0.55f;
    edge[1] = 0.45f * shot->color[1] + 0.55f;
    edge[2] = 0.45f * shot->color[2] + 0.55f;

    // the direction across the line on screen, for the edges
    VectorSubtract(shot->start, cg.refdef.vieworg, toCam);
    VectorMA(toCam, shot->length * 0.5f, shot->dir, toCam);
    CrossProduct(shot->dir, toCam, across);
    if (VectorNormalize(across) < 1.0e-4f) {
        VectorCopy(shot->side, across);
    }

    if (zip > 0.0f) {
        rfxPt_t e1[RFX_MAX_RIBBON], e2[RFX_MAX_RIBBON], fill[RFX_MAX_RIBBON], halo[RFX_MAX_RIBBON];

        if (refract) {
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SHOCKWAVE;
            re.frame = 4;
            VectorCopy(shot->start, re.origin);
            VectorCopy(shot->end, re.oldorigin);
            re.radius = TEAR_HALF_WIDTH * open;
            re.width = 10.0f;
            re.shaderTexCoord[0] = 1.0f;
            re.shaderTexCoord[1] = zip;
            re.shaderRGBA[0] = (byte)(255.0f * RFX_Clamp01(0.6f * shot->color[0] + 0.25f));
            re.shaderRGBA[1] = (byte)(255.0f * RFX_Clamp01(0.6f * shot->color[1] + 0.25f));
            re.shaderRGBA[2] = (byte)(255.0f * RFX_Clamp01(0.6f * shot->color[2] + 0.25f));
            trap_R_AddRefEntityToScene(&re);
        }

        np = (int)(shot->length / 24.0f) + 2;
        if (np > RFX_MAX_RIBBON) {
            np = RFX_MAX_RIBBON;
        }
        for (i = 0; i < np; i++) {
            float u = i / (float)(np - 1);
            float flick = 0.85f + 0.15f * (float)sin(u * shot->length * 0.15f + age * 0.05f + RFX_Rand(shot->seed, 0, 50) * 6.2832f);
            float h, vis, hot = 0.9f + 0.8f * (float)exp(-age / 80.0f);
            vec3_t mid;

            RFX_PointOnLine(shot, u, mid);
            h = RFX_TearHalfWidth(shot, u, open, zip, RFX_ViewDepth(mid));
            vis = RFX_Smooth(0.0f, 0.4f, h);
            VectorMA(mid, h, across, e1[i].xyz);
            VectorMA(mid, -h, across, e2[i].xyz);
            e1[i].halfWidth = e2[i].halfWidth = 0.9f + 0.12f * h;
            VectorScale(edge, flick * vis * hot, e1[i].c);
            VectorCopy(e1[i].c, e2[i].c);
            e1[i].c[3] = e2[i].c[3] = 1.0f;

            // a glow round the whole slit in the team colour
            VectorCopy(mid, halo[i].xyz);
            halo[i].halfWidth = 2.5f * h + 4.0f;
            VectorScale(shot->color, 0.35f * vis * hot, halo[i].c);
            halo[i].c[3] = 1.0f;

            VectorCopy(mid, fill[i].xyz);
            fill[i].halfWidth = h * 1.1f;
            VectorSet(fill[i].c, 0.7f * vis, 0.75f * vis, 0.7f * vis);
            fill[i].c[3] = 1.0f;
        }
        if (!refract) {
            RFX_Ribbon(RFX_VOID, fill, np);
        }
        RFX_Ribbon(RFX_BEAM, halo, np);
        RFX_Ribbon(RFX_BEAM, e1, np);
        RFX_Ribbon(RFX_BEAM, e2, np);
    }

    // the scar it leaves, fading with the trail
    VectorScale(shot->color, 0.85f * (1.0f - f) * RFX_Smooth(0.2f * total, 0.6f * total, age), c);
    RFX_Line(RFX_BEAM, shot->start, shot->end, 1.3f, c, 40.0f);

    // a flash and crystal shards at the impact
    {
        vec4_t flash;
        float fr = (float)exp(-age / 70.0f);

        flash[0] = edge[0] * fr;
        flash[1] = edge[1] * fr;
        flash[2] = edge[2] * fr;
        flash[3] = 1.0f;
        RFX_Sprite(RFX_GLOW, shot->end, 10.0f + 14.0f * RFX_Clamp01(age / 120.0f), 0.0f, flash);
    }
    for (i = 0; i < 14; i++) {
        float life = MIN(L, 330.0f + 330.0f * RFX_Rand(shot->seed, i, 60));
        float a = age - 15.0f * RFX_Rand(shot->seed, i, 61);
        float s, sf, speed, len, wid, spin, glint, b;
        vec3_t v0, pos, vel, n1, n2, wide, plane, toEye;
        polyVert_t* v;
        vec4_t col;

        if (a < 0.0f || a >= life) {
            continue;
        }
        s = a / 1000.0f;
        sf = a / life;

        v0[0] = shot->normal[0] * 0.9f + 0.75f * RFX_SRand(shot->seed, i, 62) - 0.2f * shot->dir[0];
        v0[1] = shot->normal[1] * 0.9f + 0.75f * RFX_SRand(shot->seed, i, 63) - 0.2f * shot->dir[1];
        v0[2] = shot->normal[2] * 0.9f + 0.75f * RFX_SRand(shot->seed, i, 64) - 0.2f * shot->dir[2];
        VectorNormalize(v0);
        speed = 140.0f + 220.0f * RFX_Rand(shot->seed, i, 65);
        // slowed by the air
        VectorScale(v0, speed, vel);
        VectorMA(shot->end, 2.0f, shot->normal, pos);
        VectorMA(pos, speed * 0.25f * (1.0f - (float)exp(-s * 4.0f)), v0, pos);
        pos[2] -= 150.0f * s * s;
        vel[2] -= 300.0f * s;
        if (VectorNormalize(vel) < 1.0e-3f) {
            VectorCopy(v0, vel);
        }

        len = 4.0f + 5.0f * RFX_Rand(shot->seed, i, 66);
        wid = 1.3f + 1.0f * RFX_Rand(shot->seed, i, 67);
        spin = RFX_Rand(shot->seed, i, 68) * 6.2832f + (10.0f + 15.0f * RFX_Rand(shot->seed, i, 69)) * s;
        PerpendicularVector(n1, vel);
        CrossProduct(vel, n1, n2);
        VectorScale(n1, (float)cos(spin), wide);
        VectorMA(wide, (float)sin(spin), n2, wide);
        CrossProduct(vel, wide, plane);
        VectorSubtract(cg.refdef.vieworg, pos, toEye);
        VectorNormalize(toEye);
        glint = (float)fabs(DotProduct(plane, toEye));
        glint = glint * glint * glint * glint;
        b = (0.45f + 1.3f * glint) * (float)pow(1.0f - sf, 1.2f) * RFX_NearFade(pos, 16.0f, 64.0f);
        if (b < 0.01f) {
            continue;
        }
        v = RFX_NewQuad(RFX_SHARD);
        if (!v) {
            break;
        }
        VectorMA(pos, len, vel, v[0].xyz);
        VectorMA(pos, wid, wide, v[1].xyz);
        VectorMA(pos, -len, vel, v[2].xyz);
        VectorMA(pos, -wid, wide, v[3].xyz);
        // the texture is a diamond along t: tip, side, tip, side
        v[0].st[0] = 0.5f;
        v[0].st[1] = 0.0f;
        v[1].st[0] = 1.0f;
        v[1].st[1] = 0.5f;
        v[2].st[0] = 0.5f;
        v[2].st[1] = 1.0f;
        v[3].st[0] = 0.0f;
        v[3].st[1] = 0.5f;
        col[0] = edge[0] * b;
        col[1] = edge[1] * b;
        col[2] = edge[2] * b;
        col[3] = 1.0f;
        RFX_SetColor(&v[0], col, qfalse);
        RFX_SetColor(&v[1], col, qfalse);
        RFX_SetColor(&v[2], col, qfalse);
        RFX_SetColor(&v[3], col, qfalse);
    }
}

/*
===============================================================================

Frame

===============================================================================
*/

static void RFX_TestVolley(void);

void CG_AddRailStyles(void) {
    int i, active = 0;
    int maxPolys;

    for (i = 0; i < RFX_MAX_SHOTS; i++) {
        if (rfxShots[i].active) {
            active++;
        }
    }
    if (rfxTest.until && cg.time >= rfxTest.next && cg.time < rfxTest.until) {
        RFX_TestVolley();
        active++;
    }
    if (!active) {
        return;
    }

    rfxPixelScale = cg.refdef.height * 0.5f / (float)tan(cg.refdef.fov_y * M_PI / 360.0f);
    // leave most of the renderer's polygons to everything else
    maxPolys = (int)trap_Cvar_VariableValue("r_maxpolys");
    rfxQuadBudget = maxPolys > 0 ? maxPolys / 3 : 512;
    rfxQuads = 0;
    for (i = 0; i < RFX_NUM_BATCHES; i++) {
        rfxBatches[i].max = rfxBatchMax[i];
        rfxBatches[i].count = 0;
    }

    for (i = 0; i < RFX_MAX_SHOTS; i++) {
        rfxShot_t* shot = &rfxShots[i];
        float age;

        if (!shot->active) {
            continue;
        }
        age = (float)(cg.time - shot->startTime);
        // gone, or not fired yet after a seek back in a demo
        if (age < 0.0f || age >= shot->life) {
            shot->active = qfalse;
            continue;
        }
        switch (shot->style) {
            case 3:
                RFX_DrawHypersonic(shot, age);
                break;
            case 4:
                RFX_DrawSpiral(shot, age);
                break;
            case 5:
                RFX_DrawFrozen(shot, age);
                break;
            case 6:
                RFX_DrawTear(shot, age);
                break;
            default:
                shot->active = qfalse;
                break;
        }
    }
    RFX_DrawPuffs();
    RFX_Flush();
}

/*
railstyletest [count] [seconds] [interval ms]

Fires count rails from just in front of the view, fanned out and slightly
crossing, through the normal rail trail (whatever cg_railStyle is), again
every interval ms until seconds have passed.  With the demo frozen
(cl_freezeDemo 1) one volley stays as it is: a still for tuning and the
stress case of the performance runs.  Needs a demo or sv_cheats 1.
*/
static void RFX_TestVolley(void) {
    int i;
    clientInfo_t* ci = &cgs.clientinfo[cg.snap ? cg.snap->ps.clientNum : 0];

    for (i = 0; i < rfxTest.count; i++) {
        vec3_t start, end;
        float x = rfxTest.count > 1 ? i / (float)(rfxTest.count - 1) * 2.0f - 1.0f : 0.0f;

        VectorMA(rfxTest.origin, 40.0f, rfxTest.forward, start);
        VectorMA(start, 30.0f * x, rfxTest.right, start);
        VectorMA(start, -14.0f + 6.0f * (i & 1), rfxTest.up, start);
        VectorMA(rfxTest.origin, 900.0f, rfxTest.forward, end);
        VectorMA(end, -260.0f * x, rfxTest.right, end);
        VectorMA(end, 60.0f * ((i % 3) - 1), rfxTest.up, end);
        CG_RailTrail(ci, start, end);
    }
    rfxTest.next = cg.time + rfxTest.interval;
}

void CG_RailStyleTest_f(void) {
    int seconds;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("railstyletest needs a demo or sv_cheats 1\n");
        return;
    }
    rfxTest.count = trap_Argc() > 1 ? atoi(CG_Argv(1)) : 6;
    seconds = trap_Argc() > 2 ? atoi(CG_Argv(2)) : 0;
    rfxTest.interval = trap_Argc() > 3 ? atoi(CG_Argv(3)) : 300;
    rfxTest.count = rfxTest.count < 1 ? 1 : (rfxTest.count > 16 ? 16 : rfxTest.count);
    rfxTest.interval = rfxTest.interval < 50 ? 50 : rfxTest.interval;

    VectorCopy(cg.refdef.vieworg, rfxTest.origin);
    VectorCopy(cg.refdef.viewaxis[0], rfxTest.forward);
    VectorScale(cg.refdef.viewaxis[1], -1.0f, rfxTest.right);
    VectorCopy(cg.refdef.viewaxis[2], rfxTest.up);
    rfxTest.until = 0;
    RFX_TestVolley();
    if (seconds > 0) {
        rfxTest.until = cg.time + seconds * 1000;
    }
}

/* A new level or a restart: nothing in the air. */
void CG_ClearRailStyles(void) {
    memset(rfxShots, 0, sizeof(rfxShots));
    memset(&rfxTest, 0, sizeof(rfxTest));
    rfxRegistered = qfalse;
}
