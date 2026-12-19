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
Weapon effects (FX-52): modern, optional looks for the weapons the other
style options do not cover.  Purely cosmetic and client side; nothing here
hides a player or changes what a weapon does.

  cg_gauntletStyle  0 the stock blade, 1 Plasma Saw (an energy disc with
                    motion blurred teeth and an afterimage trail), 2 Arc Disc
                    (an electric disc with arcs crawling round the rim and
                    crackling sparks), 3 Inferno (a burning disc shedding
                    embers)
  cg_gauntletFx     hot sparks when the blade grinds a wall or a player, the
                    blade glowing hotter while it attacks, a thin wisp of
                    smoke off it afterwards
  cg_bfgFx          lightning tendrils from the ball to nearby surfaces, an
                    ionised green vapour trail; on impact an expanding energy
                    dome, a glowing scorch that cools and crackling arcs
  cg_grenadeFx      a fuse light that blinks faster as the fuse runs down, a
                    warm casing, sparks at every bounce
  cg_bulletFx       machinegun, heavy machinegun and chaingun: the barrel
                    glows hotter the longer it fires (and the air above it
                    shimmers with r_shockwave and detail 2), every few rounds
                    a tracer that really flies, the chaingun's spinning
                    barrels glow as they spin up, hot brass
  cg_shotgunFx      a short cone of light through the dust in front of the
                    muzzle, sparks off metal and dust off stone where the
                    pellets land, hot shells
  cg_nailFx         glowing nails with short tracers, sparks where they land
                    and nails left sticking in the wall, cooling down
  cg_proxFx         armed mines pulse and a faint glint of their sensor
                    shimmers off their face

Each of the *Fx switches is 0 off, 1 on, 2 only during demo playback.
cg_weaponFxDetail 1 is meant for live play; 2 (video) spawns more particles
and adds the BFG impact light and the barrel heat shimmer.

Deterministic: everything moves on game time (cg.time), so it follows
timescale, pauses and frozen demo frames, and every random choice comes from
a hash of the entity, the snapshot time and the place, not from rand(), so a
demo looks the same on every playback.  Particles are not integrated frame
by frame: each one is a closed-form path from where and when it was born
(gravity, drag and at most one bounce worked out once when it is born), so a
seek back simply clears them.

Drawing: free particles, arcs, domes and scorches are camera facing quads
sent in one batch per shader (trap_R_AddPolysToScene) at the end of the
frame.  Whatever sits on a weapon (the gauntlet discs, barrel glow) goes as
refEntities with the weapon's own renderfx, so the first person weapon's
depth hack applies to them too.

cg_weaponFxProfile 1 measures the CPU time of it all and counts what it
drew; weaponFxProfile prints it.  weaponFxTest spawns effects in front of
the view (demos or sv_cheats 1).
*/

#include "cg_local.h"

#include <time.h>

#define WFX_MAX_PARTS 2048
#define WFX_MAX_ARCS 128
#define WFX_MAX_DOMES 8
#define WFX_MAX_SCORCHES 16
#define WFX_MAX_CONES 8
#define WFX_MAX_NAILS 48
#define WFX_MAX_QUADS 6144
#define WFX_TRACES_PER_FRAME 96

enum {
    WS_GLOW,
    WS_STREAK,
    WS_SAW,
    WS_RING,
    WS_FLAME,
    WS_CONE,
    WS_SCORCH,
    WS_ENERGY,
    WS_PUFF,
    WS_HEAT,
    WS_CHIP0, // FX-41 impact debris: blended, not additive
    WS_CHIP1,
    WS_CHIP2,
    WS_CHIP3,
    WS_SPLINTER,
    WS_NUM
};

static const char* const wfxShaderNames[WS_NUM] = {
    "wfxAtlas", "wfxAtlas", "wfxAtlas", "wfxAtlas", "wfxAtlas",
    "wfxAtlas", "wfxAtlas", "wfxEnergy", "wfxAtlas", "wfxHeat",
    "wfxAtlas", "wfxAtlas", "wfxAtlas", "wfxAtlas", "wfxAtlas",
};
static qhandle_t wfxShaders[WS_NUM];

/*
Where each sprite sits in gfx/misc/wfx_atlas.png (x, y, w, h in pixels of
the 512 x 256 texture; w 0: a shader of its own).  The same layout as ATLAS
in code/tools/gen_weaponfx_textures.py.  One texture and one premultiplied
shader for every sprite make the effects one batch: every batch is a draw
call, and on macOS (GL over Metal) a draw call of dynamic geometry costs
about 0.15 ms.  Only the BFG dome's energy texture, which wraps, is apart.
*/
#define WFX_ATLAS_W 512.0f
#define WFX_ATLAS_H 256.0f
static const short wfxAtlas[WS_NUM][4] = {
    {412, 4, 64, 64},   /* glow */
    {180, 140, 16, 64}, /* streak */
    {4, 4, 128, 128},   /* saw */
    {140, 4, 128, 128}, /* ring */
    {140, 140, 32, 64}, /* flame */
    {4, 140, 128, 32},  /* cone */
    {276, 4, 128, 128}, /* scorch */
    {0, 0, 0, 0},       /* energy */
    {412, 76, 64, 64},  /* puff */
    {0, 0, 0, 0},       /* heat */
    {204, 148, 32, 32}, /* chip0 */
    {240, 148, 32, 32}, /* chip1 */
    {276, 148, 32, 32}, /* chip2 */
    {312, 148, 32, 32}, /* chip3 */
    {348, 148, 16, 32}, /* splinter */
};

/* Tiles drawn blended (their coverage in the vertex alpha), not additive. */
static qboolean WFX_Blended(int shader) {
    return (qboolean)(shader == WS_PUFF || (shader >= WS_CHIP0 && shader <= WS_SPLINTER));
}

/* ----------------------------------------------------------------------- */
/* Cvars                                                                    */

static vmCvar_t cg_gauntletStyle;
static vmCvar_t cg_gauntletFx;
static vmCvar_t cg_bfgFx;
static vmCvar_t cg_grenadeFx;
static vmCvar_t cg_bulletFx;
static vmCvar_t cg_shotgunFx;
static vmCvar_t cg_nailFx;
static vmCvar_t cg_proxFx;
static vmCvar_t cg_weaponFxDetail;
static vmCvar_t cg_weaponFxProfile;
static vmCvar_t cg_gauntletDiscRadius;
static vmCvar_t cg_gauntletDiscOffset;
static vmCvar_t cg_gauntletWorldScale;
static qboolean wfxRegistered;
static int wfxUpdateTime = -1;

static void WFX_Register(void) {
    if (!wfxRegistered) {
        trap_Cvar_Register(&cg_gauntletStyle, "cg_gauntletStyle", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_gauntletFx, "cg_gauntletFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_bfgFx, "cg_bfgFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_grenadeFx, "cg_grenadeFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_bulletFx, "cg_bulletFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_shotgunFx, "cg_shotgunFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_nailFx, "cg_nailFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_proxFx, "cg_proxFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_weaponFxDetail, "cg_weaponFxDetail", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_weaponFxProfile, "cg_weaponFxProfile", "0", 0);
        trap_Cvar_Register(&cg_gauntletDiscRadius, "cg_gauntletDiscRadius", "5", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_gauntletDiscOffset, "cg_gauntletDiscOffset", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_gauntletWorldScale, "cg_gauntletWorldScale", "1.8", CVAR_ARCHIVE);
        wfxRegistered = qtrue;
    }
    // Once per frame time; a demo frozen at one cg.time still sees changes,
    // as the frame time check lets a changed frame through.
    if (wfxUpdateTime == cg.time && cg.time) {
        return;
    }
    wfxUpdateTime = cg.time;
    trap_Cvar_Update(&cg_gauntletStyle);
    trap_Cvar_Update(&cg_gauntletFx);
    trap_Cvar_Update(&cg_bfgFx);
    trap_Cvar_Update(&cg_grenadeFx);
    trap_Cvar_Update(&cg_bulletFx);
    trap_Cvar_Update(&cg_shotgunFx);
    trap_Cvar_Update(&cg_nailFx);
    trap_Cvar_Update(&cg_proxFx);
    trap_Cvar_Update(&cg_weaponFxDetail);
    trap_Cvar_Update(&cg_weaponFxProfile);
    trap_Cvar_Update(&cg_gauntletDiscRadius);
    trap_Cvar_Update(&cg_gauntletDiscOffset);
    trap_Cvar_Update(&cg_gauntletWorldScale);
}

static qboolean WFX_On(const vmCvar_t* cv) {
    return (qboolean)(cv->integer == 1 || (cv->integer == 2 && cg.demoPlayback));
}

static qboolean WFX_High(void) {
    return (qboolean)(cg_weaponFxDetail.integer >= 2);
}

/* Detail 0: the cheap option, for slow machines (see perf.md). */
static qboolean WFX_Lite(void) {
    return (qboolean)(cg_weaponFxDetail.integer <= 0);
}

/* Particle counts: detail 2 spawns half as many again, detail 0 half. */
static int WFX_Count(int n) {
    return WFX_High() ? n + n / 2 : (WFX_Lite() ? (n + 1) / 2 : n);
}

/* ----------------------------------------------------------------------- */
/* Deterministic randomness                                                 */

static unsigned WFX_Hash(unsigned a, unsigned b, unsigned c) {
    unsigned h = a * 0x9E3779B1u ^ (b + 0x7F4A7C15u) * 0x85EBCA77u ^ (c + 0x165667B1u) * 0xC2B2AE3Du;

    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

static unsigned WFX_HashPos(const vec3_t p) {
    return WFX_Hash((unsigned)(int)(p[0] * 4.0f), (unsigned)(int)(p[1] * 4.0f), (unsigned)(int)(p[2] * 4.0f));
}

static float WFX_Rand(unsigned* s) {
    *s = *s * 1664525u + 1013904223u;
    return (float)((*s >> 8) & 0xFFFFFF) * (1.0f / 16777216.0f);
}

static float WFX_CRand(unsigned* s) {
    return WFX_Rand(s) * 2.0f - 1.0f;
}

/* The time events are keyed on: the snapshot's, the same on every playback. */
static int WFX_EventTime(void) {
    return cg.snap ? cg.snap->serverTime : cg.time;
}

/* A direction around dir, spread 0 (exactly dir) to 1 (a hemisphere). */
static void WFX_RandomDir(const vec3_t dir, float spread, unsigned* s, vec3_t out) {
    vec3_t r;

    r[0] = WFX_CRand(s);
    r[1] = WFX_CRand(s);
    r[2] = WFX_CRand(s);
    VectorMA(dir, spread * 1.4f, r, out);
    if (DotProduct(out, dir) < 0.05f) {
        VectorMA(out, 0.1f - DotProduct(out, dir), dir, out);
    }
    VectorNormalize(out);
}

/* ----------------------------------------------------------------------- */
/* Quad batches                                                             */

typedef struct {
    polyVert_t v[4];
} wfxQuad_t;

static wfxQuad_t wfxQuads[WFX_MAX_QUADS];
static byte wfxQuadShader[WFX_MAX_QUADS];
static wfxQuad_t wfxSorted[WFX_MAX_QUADS];
static int wfxNumQuads;

static struct {
    double cpuUs;
    int frames;
    int parts, quads, ents, traces;
    int maxParts, maxQuads, maxEnts;
} wfxProf;

static int wfxFrameTraces;

/*
Frame times for the perf runs: the wall clock between two calls of
CG_WeaponFxFrame (once per drawn frame, whether the effects are on or not),
kept while cg_weaponFxProfile is on.  With r_finish 1 that is the whole
frame, CPU and GPU.
*/
#define WFX_FRAME_SAMPLES 32768
static float wfxFrameMs[WFX_FRAME_SAMPLES];
static int wfxNumFrameMs;
static double wfxLastClock;

/*
cg_weaponFxProfile 2 is an A/B inside one run: the effects are simulated
every frame but drawn only in every other block of 8 frames, and the frame
times go into two bins.  Another program loading the GPU hits both bins
alike, so the difference is what drawing the effects costs even on a busy
machine.  The frame time measured at the end of a frame is mostly the
rendering of the frame before it, so it goes into that frame's bin.
*/
#define WFX_AB_BLOCK 8
static float wfxABMs[2][WFX_FRAME_SAMPLES / 2];
static int wfxABNum[2];
static int wfxABFrame;
static qboolean wfxABHide, wfxABPrevHide;

/* Microseconds, for cg_weaponFxProfile. */
static double WFX_Clock(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
}
static int wfxFrameEnts;

static byte WFX_Byte(float f) {
    if (f <= 0.0f) {
        return 0;
    }
    if (f >= 1.0f) {
        return 255;
    }
    return (byte)(f * 255.0f + 0.5f);
}

static wfxQuad_t* WFX_Quad(int shader, const vec3_t rgb, float alpha) {
    wfxQuad_t* q;
    byte c[4];
    int i;

    if (wfxNumQuads >= WFX_MAX_QUADS || !wfxShaders[shader]) {
        return NULL;
    }
    q = &wfxQuads[wfxNumQuads];
    wfxQuadShader[wfxNumQuads] = (byte)shader;
    wfxNumQuads++;
    c[0] = WFX_Byte(rgb[0]);
    c[1] = WFX_Byte(rgb[1]);
    c[2] = WFX_Byte(rgb[2]);
    c[3] = WFX_Byte(alpha);
    for (i = 0; i < 4; i++) {
        q->v[i].modulate[0] = c[0];
        q->v[i].modulate[1] = c[1];
        q->v[i].modulate[2] = c[2];
        q->v[i].modulate[3] = c[3];
    }
    q->v[0].st[0] = 0;
    q->v[0].st[1] = 0;
    q->v[1].st[0] = 1;
    q->v[1].st[1] = 0;
    q->v[2].st[0] = 1;
    q->v[2].st[1] = 1;
    q->v[3].st[0] = 0;
    q->v[3].st[1] = 1;
    return q;
}

/* A camera facing square, rotated by rot radians. */
static void WFX_Sprite(int shader, const vec3_t p, float radius, float rot, const vec3_t rgb, float alpha) {
    wfxQuad_t* q;
    vec3_t left, up;
    float c, s;

    if (radius <= 0.0f) {
        return;
    }
    q = WFX_Quad(shader, rgb, alpha);
    if (!q) {
        return;
    }
    c = cos(rot) * radius;
    s = sin(rot) * radius;
    VectorScale(cg.refdef.viewaxis[1], c, left);
    VectorMA(left, -s, cg.refdef.viewaxis[2], left);
    VectorScale(cg.refdef.viewaxis[2], c, up);
    VectorMA(up, s, cg.refdef.viewaxis[1], up);

    VectorAdd(p, left, q->v[0].xyz);
    VectorAdd(q->v[0].xyz, up, q->v[0].xyz);
    VectorSubtract(p, left, q->v[1].xyz);
    VectorAdd(q->v[1].xyz, up, q->v[1].xyz);
    VectorSubtract(p, left, q->v[2].xyz);
    VectorSubtract(q->v[2].xyz, up, q->v[2].xyz);
    VectorAdd(p, left, q->v[3].xyz);
    VectorSubtract(q->v[3].xyz, up, q->v[3].xyz);
}

/*
A line from a to b, width wide, turned to face the view round its own axis:
sparks, tracers and arc segments.  The texture runs along t.
*/
static void WFX_Line(int shader, const vec3_t a, const vec3_t b, float width, const vec3_t rgb, float alpha) {
    wfxQuad_t* q;
    vec3_t d, toEye, side, mid;
    float len;

    VectorSubtract(b, a, d);
    len = VectorNormalize(d);
    if (len < 0.01f) {
        WFX_Sprite(shader == WS_STREAK ? WS_GLOW : shader, a, width, 0, rgb, alpha);
        return;
    }
    VectorAdd(a, b, mid);
    VectorScale(mid, 0.5f, mid);
    VectorSubtract(mid, cg.refdef.vieworg, toEye);
    CrossProduct(d, toEye, side);
    if (VectorNormalize(side) < 0.001f) {
        WFX_Sprite(WS_GLOW, b, width, 0, rgb, alpha);
        return;
    }
    VectorScale(side, width * 0.5f, side);
    q = WFX_Quad(shader, rgb, alpha);
    if (!q) {
        return;
    }
    VectorAdd(a, side, q->v[0].xyz);
    VectorSubtract(a, side, q->v[1].xyz);
    VectorSubtract(b, side, q->v[2].xyz);
    VectorAdd(b, side, q->v[3].xyz);
}

/* A flat square lying in the plane of normal n (scorches). */
static void WFX_Flat(int shader, const vec3_t p, const vec3_t n, float radius, float rot, const vec3_t rgb, float alpha) {
    wfxQuad_t* q;
    vec3_t r0, u0, r, u;
    float c, s;

    q = WFX_Quad(shader, rgb, alpha);
    if (!q) {
        return;
    }
    MakeNormalVectors(n, r0, u0);
    c = cos(rot) * radius;
    s = sin(rot) * radius;
    VectorScale(r0, c, r);
    VectorMA(r, s, u0, r);
    VectorScale(u0, c, u);
    VectorMA(u, -s, r0, u);
    VectorAdd(p, r, q->v[0].xyz);
    VectorAdd(q->v[0].xyz, u, q->v[0].xyz);
    VectorSubtract(p, r, q->v[1].xyz);
    VectorAdd(q->v[1].xyz, u, q->v[1].xyz);
    VectorSubtract(p, r, q->v[2].xyz);
    VectorSubtract(q->v[2].xyz, u, q->v[2].xyz);
    VectorAdd(p, r, q->v[3].xyz);
    VectorSubtract(q->v[3].xyz, u, q->v[3].xyz);
}

static void WFX_FlushQuads(void) {
    int counts[WS_NUM], start[WS_NUM];
    int i, s, n;

    if (!wfxNumQuads) {
        return;
    }
    if (wfxABHide) {
        wfxNumQuads = 0;
        return;
    }
    // Sorted by batch: every atlas sprite goes into the batch of WS_GLOW,
    // in the order it was made, its texture coordinates moved into its tile
    // (half a texel in, so the gutter never shows).
    memset(counts, 0, sizeof(counts));
    for (i = 0; i < wfxNumQuads; i++) {
        counts[wfxAtlas[wfxQuadShader[i]][2] ? WS_GLOW : wfxQuadShader[i]]++;
    }
    n = 0;
    for (s = 0; s < WS_NUM; s++) {
        start[s] = n;
        n += counts[s];
    }
    for (i = 0; i < wfxNumQuads; i++) {
        const short* t = wfxAtlas[wfxQuadShader[i]];
        wfxQuad_t* q;
        int k;

        if (!t[2]) {
            wfxSorted[start[wfxQuadShader[i]]++] = wfxQuads[i];
            continue;
        }
        q = &wfxSorted[start[WS_GLOW]++];
        *q = wfxQuads[i];
        for (k = 0; k < 4; k++) {
            q->v[k].st[0] = (t[0] + 0.5f + q->v[k].st[0] * (t[2] - 1.0f)) / WFX_ATLAS_W;
            q->v[k].st[1] = (t[1] + 0.5f + q->v[k].st[1] * (t[3] - 1.0f)) / WFX_ATLAS_H;
            // Premultiplied blending: alpha 0 adds, smoke and chips keep
            // their cover.
            if (!WFX_Blended(wfxQuadShader[i])) {
                q->v[k].modulate[3] = 0;
            }
        }
    }
    n = 0;
    for (s = 0; s < WS_NUM; s++) {
        if (counts[s]) {
            trap_R_AddPolysToScene(wfxShaders[s], 4, wfxSorted[n].v, counts[s]);
            n += counts[s];
        }
    }
    if (cg_weaponFxProfile.integer) {
        wfxProf.quads += wfxNumQuads;
        if (wfxNumQuads > wfxProf.maxQuads) {
            wfxProf.maxQuads = wfxNumQuads;
        }
    }
    wfxNumQuads = 0;
}

/*
Sprites on a weapon (discs, glows, arcs) go into the poly batch, never in
refEntities of their own: opengl2 turns every sprite refEntity into a draw
call, and on macOS (GL over Metal) that measured 0.15 to 0.25 ms each, so a
few players with gauntlet discs cost tens of ms.

The view weapon is drawn with a depth hack that keeps it in front of a wall
it is pressed against (grinding with the gauntlet); world polys there would
sink into the wall.  So its sprites are pulled towards the eye by
wfxViewScale, which CG_WeaponFxPlayerWeapon sets from one trace per frame.
Scaling about the eye leaves the picture unchanged (same projection) and
only moves the depth in front of the wall.

A body weapon marked RF_THIRD_PERSON (our own body in first person) is
skipped, as the renderer skips it in the main view.
*/
static float wfxViewScale = 1.0f;

static qboolean WFX_ViewPt(int renderfx, const vec3_t in, vec3_t out) {
    vec3_t d;

    if (renderfx & RF_THIRD_PERSON) {
        return qfalse;
    }
    if ((renderfx & RF_DEPTHHACK) && wfxViewScale < 1.0f) {
        VectorSubtract(in, cg.refdef.vieworg, d);
        VectorMA(cg.refdef.vieworg, wfxViewScale, d, out);
    } else {
        VectorCopy(in, out);
    }
    return qtrue;
}

static float WFX_ViewLen(int renderfx, float len) {
    return (renderfx & RF_DEPTHHACK) ? len * wfxViewScale : len;
}

static void WFX_EntSprite(int renderfx, int shader, const vec3_t p, float radius, float rotDeg, const vec3_t rgb) {
    vec3_t q;

    if (WFX_ViewPt(renderfx, p, q)) {
        WFX_Sprite(shader, q, WFX_ViewLen(renderfx, radius), DEG2RAD(rotDeg), rgb, 1.0f);
    }
}

/* A square in the plane of normal n, turned by rotDeg (the gauntlet discs). */
static void WFX_EntDisc(int renderfx, int shader, const vec3_t p, const vec3_t n, float radius, float rotDeg, const vec3_t rgb) {
    vec3_t q;

    if (WFX_ViewPt(renderfx, p, q)) {
        WFX_Flat(shader, q, n, WFX_ViewLen(renderfx, radius), DEG2RAD(rotDeg), rgb, 1.0f);
    }
}

/* A line segment from a to b facing the view (arcs on a weapon). */
static void WFX_EntLine(int renderfx, int shader, const vec3_t a, const vec3_t b, float width, const vec3_t rgb) {
    vec3_t qa, qb;

    if (WFX_ViewPt(renderfx, a, qa) && WFX_ViewPt(renderfx, b, qb)) {
        WFX_Line(shader, qa, qb, WFX_ViewLen(renderfx, width), rgb, 1.0f);
    }
}

/* A refEntity on a weapon: same renderfx (depth hack) as the weapon. */
static void WFX_AddEnt(refEntity_t* re) {
    if (wfxABHide) {
        return;
    }
    trap_R_AddRefEntityToScene(re);
    wfxFrameEnts++;
}

/*
A model drawn again with the additive heat shader in colour rgb.

That is a refEntity, so a draw call of its own (see above): 0.15 ms each on
macOS.  In live play (detail 1) only the view weapon gets it; anything else
gets a glow sprite of radius fallback instead (0: the caller draws its own).
*/
static void WFX_EntGlowModel(const refEntity_t* model, const vec3_t rgb, float fallback) {
    refEntity_t re;

    if (!model->hModel || (rgb[0] + rgb[1] + rgb[2]) < 0.01f) {
        return;
    }
    if (!WFX_High() && !(model->renderfx & RF_DEPTHHACK)) {
        if (fallback > 0.0f && !(model->renderfx & RF_THIRD_PERSON)) {
            WFX_Sprite(WS_GLOW, model->origin, fallback, 0, rgb, 1.0f);
        }
        return;
    }
    re = *model;
    re.customShader = wfxShaders[WS_HEAT];
    re.customSkin = 0;
    re.renderfx |= RF_NOSHADOW;
    re.shaderRGBA[0] = WFX_Byte(rgb[0]);
    re.shaderRGBA[1] = WFX_Byte(rgb[1]);
    re.shaderRGBA[2] = WFX_Byte(rgb[2]);
    re.shaderRGBA[3] = 255;
    WFX_AddEnt(&re);
}

/* Glowing metal: dull red, orange, then yellow white, by heat 0..1. */
static void WFX_HeatColor(float h, vec3_t out) {
    if (h <= 0.0f) {
        VectorClear(out);
        return;
    }
    if (h > 1.0f) {
        h = 1.0f;
    }
    out[0] = 0.25f + 0.75f * sqrt(h);
    out[1] = 0.03f + 0.62f * h * h;
    out[2] = 0.30f * h * h * h;
    VectorScale(out, h, out);
}

/* ----------------------------------------------------------------------- */
/* Particles                                                                */

typedef enum {
    PK_SPARK,       // hot metal: white, yellow, orange, red; a streak
    PK_SPARK_BLUE,  // electric crackle
    PK_SPARK_GREEN, // BFG crackle
    PK_EMBER,       // a flickering ember
    PK_WISP,        // thin smoke off a hot blade
    PK_DUST,        // dust off stone
    PK_VAPOUR,      // the BFG's ionised trail
    PK_FLASH,       // a short glow of colour rgb
    PK_TRACER,      // a bullet tracer: straight, fast, len long
    PK_MOTE         // dust lit in the shotgun's light cone
} wfxKind_t;

typedef struct {
    byte kind;
    byte rgb[3];
    int t0;   // born, game time
    int life; // ms
    int tb;   // bounce, ms after t0 (0: none)
    vec3_t p0, v0;
    vec3_t pb, vb;
    float grav, drag;
    float size0, size1;
    float alpha;
    float rot;
    float len;
} wfxPart_t;

static wfxPart_t wfxParts[WFX_MAX_PARTS];
static int wfxNextPart;

static void WFX_Eval(const vec3_t p0, const vec3_t v0, float g, float k, float t, vec3_t pos, vec3_t vel) {
    if (k < 0.01f) {
        VectorMA(p0, t, v0, pos);
        pos[2] -= 0.5f * g * t * t;
        if (vel) {
            VectorCopy(v0, vel);
            vel[2] -= g * t;
        }
    } else {
        float e = exp(-k * t);
        float f = (1.0f - e) / k;

        pos[0] = p0[0] + v0[0] * f;
        pos[1] = p0[1] + v0[1] * f;
        pos[2] = p0[2] - g * t / k + (v0[2] + g / k) * f;
        if (vel) {
            vel[0] = v0[0] * e;
            vel[1] = v0[1] * e;
            vel[2] = (v0[2] + g / k) * e - g / k;
        }
    }
}

static wfxPart_t* WFX_Part(int kind, const vec3_t p, const vec3_t v, int life) {
    wfxPart_t* pt = &wfxParts[wfxNextPart];

    wfxNextPart = (wfxNextPart + 1) % WFX_MAX_PARTS;
    memset(pt, 0, sizeof(*pt));
    pt->kind = (byte)kind;
    pt->t0 = cg.time;
    pt->life = life > 1 ? life : 1;
    VectorCopy(p, pt->p0);
    VectorCopy(v, pt->v0);
    pt->alpha = 1.0f;
    return pt;
}

/*
Works out the first bounce off the world along the particle's path, once,
when it is born: a few traces along the curve.  After the bounce it lives
on for a short while, slower, off the reflected velocity.
*/
static void WFX_PlanBounce(wfxPart_t* pt, float bounce) {
    vec3_t prev, cur, vel;
    trace_t tr;
    float dt, t;
    int i, steps = 3;

    if (wfxFrameTraces + steps > WFX_TRACES_PER_FRAME) {
        return;
    }
    dt = pt->life * 0.001f / steps;
    VectorCopy(pt->p0, prev);
    for (i = 1; i <= steps; i++) {
        t = i * dt;
        WFX_Eval(pt->p0, pt->v0, pt->grav, pt->drag, t, cur, NULL);
        CG_Trace(&tr, prev, NULL, NULL, cur, ENTITYNUM_NONE, MASK_SOLID);
        wfxFrameTraces++;
        if (tr.startsolid) {
            pt->life = (int)((i - 1) * dt * 1000.0f) + 1;
            return;
        }
        if (tr.fraction < 1.0f) {
            float tb = (i - 1) * dt + tr.fraction * dt;
            float vn;

            WFX_Eval(pt->p0, pt->v0, pt->grav, pt->drag, tb, cur, vel);
            vn = DotProduct(vel, tr.plane.normal);
            VectorMA(vel, -2.0f * vn, tr.plane.normal, pt->vb);
            VectorScale(pt->vb, bounce, pt->vb);
            VectorMA(tr.endpos, 0.5f, tr.plane.normal, pt->pb);
            pt->tb = (int)(tb * 1000.0f);
            if (pt->tb < 1) {
                pt->tb = 1;
            }
            if (pt->life > pt->tb + 380) {
                pt->life = pt->tb + 380;
            }
            return;
        }
        VectorCopy(cur, prev);
    }
}

/*
A burst of count sparks of the given kind from org round dir.
*/
static void WFX_Sparks(int kind, const vec3_t org, const vec3_t dir, int count, float speed, float spread,
                       int life, unsigned seed, qboolean bounce) {
    vec3_t d, v;
    int i;
    wfxPart_t* pt;

    for (i = 0; i < count; i++) {
        WFX_RandomDir(dir, spread, &seed, d);
        VectorScale(d, speed * (0.45f + 0.75f * WFX_Rand(&seed)), v);
        pt = WFX_Part(kind, org, v, (int)(life * (0.55f + 0.7f * WFX_Rand(&seed))));
        pt->grav = kind == PK_SPARK ? 520.0f : 260.0f;
        pt->drag = 1.4f;
        pt->size0 = 0.55f + 0.35f * WFX_Rand(&seed);
        pt->size1 = pt->size0 * 0.6f;
        pt->rot = WFX_Rand(&seed) * 6.28f;
        if (bounce) {
            WFX_PlanBounce(pt, 0.38f);
        }
    }
}

static void WFX_Flash(const vec3_t p, float size, const vec3_t rgb, int life) {
    wfxPart_t* pt = WFX_Part(PK_FLASH, p, vec3_origin, life);

    pt->size0 = size;
    pt->size1 = size * 1.3f;
    pt->rgb[0] = WFX_Byte(rgb[0]);
    pt->rgb[1] = WFX_Byte(rgb[1]);
    pt->rgb[2] = WFX_Byte(rgb[2]);
}

static void WFX_Ramp4(const float stops[4][3], float f, vec3_t out) {
    static const float at[4] = { 0.0f, 0.18f, 0.5f, 1.0f };
    int i;
    float t;

    if (f <= 0.0f) {
        VectorCopy(stops[0], out);
        return;
    }
    for (i = 0; i < 3; i++) {
        if (f <= at[i + 1]) {
            t = (f - at[i]) / (at[i + 1] - at[i]);
            out[0] = stops[i][0] + (stops[i + 1][0] - stops[i][0]) * t;
            out[1] = stops[i][1] + (stops[i + 1][1] - stops[i][1]) * t;
            out[2] = stops[i][2] + (stops[i + 1][2] - stops[i][2]) * t;
            return;
        }
    }
    VectorCopy(stops[3], out);
}

static const float wfxRampSpark[4][3] = { { 1, 1, 0.9f }, { 1, 0.82f, 0.38f }, { 1, 0.42f, 0.07f }, { 0.55f, 0.07f, 0 } };
static const float wfxRampBlue[4][3] = { { 1, 1, 1 }, { 0.6f, 0.85f, 1 }, { 0.25f, 0.45f, 1 }, { 0.02f, 0.06f, 0.35f } };
static const float wfxRampGreen[4][3] = { { 1, 1, 1 }, { 0.6f, 1, 0.5f }, { 0.15f, 0.9f, 0.2f }, { 0.0f, 0.25f, 0.02f } };
static const float wfxRampEmber[4][3] = { { 1, 0.85f, 0.45f }, { 1, 0.55f, 0.12f }, { 0.9f, 0.25f, 0.03f }, { 0.25f, 0.03f, 0 } };

static void WFX_DrawParts(void) {
    wfxPart_t* pt;
    vec3_t pos, vel, rgb, d, tail, toView;
    float age, f, t, size, a, speed, len, fade;
    int i, n = 0;

    for (i = 0, pt = wfxParts; i < WFX_MAX_PARTS; i++, pt++) {
        if (!pt->life) {
            continue;
        }
        age = (float)(cg.time - pt->t0);
        if (age < 0.0f || age >= pt->life) {
            if (age >= pt->life) {
                pt->life = 0;
            }
            continue;
        }
        n++;
        f = age / pt->life;
        if (pt->tb && age >= pt->tb) {
            t = (age - pt->tb) * 0.001f;
            WFX_Eval(pt->pb, pt->vb, pt->grav, pt->drag, t, pos, vel);
        } else {
            t = age * 0.001f;
            WFX_Eval(pt->p0, pt->v0, pt->grav, pt->drag, t, pos, vel);
        }
        VectorSubtract(pos, cg.refdef.vieworg, toView);
        if (DotProduct(toView, cg.refdef.viewaxis[0]) < -16.0f) {
            continue;
        }
        size = pt->size0 + (pt->size1 - pt->size0) * f;

        switch (pt->kind) {
            case PK_SPARK:
            case PK_SPARK_BLUE:
            case PK_SPARK_GREEN:
                WFX_Ramp4(pt->kind == PK_SPARK ? wfxRampSpark : pt->kind == PK_SPARK_BLUE ? wfxRampBlue : wfxRampGreen, f, rgb);
                fade = 1.0f - f * f * f;
                VectorScale(rgb, fade * pt->alpha, rgb);
                VectorCopy(vel, d);
                speed = VectorNormalize(d);
                len = speed * 0.022f;
                if (len < size * 1.5f) {
                    len = size * 1.5f;
                }
                if (len > 14.0f) {
                    len = 14.0f;
                }
                VectorMA(pos, -len, d, tail);
                WFX_Line(WS_STREAK, tail, pos, size * 1.6f, rgb, 1.0f);
                break;
            case PK_EMBER:
                WFX_Ramp4(wfxRampEmber, f, rgb);
                a = (0.7f + 0.3f * sin(age * 0.03f + pt->rot * 5.0f)) * (1.0f - f * f) * pt->alpha;
                VectorScale(rgb, a, rgb);
                WFX_Sprite(WS_GLOW, pos, size, 0, rgb, 1.0f);
                break;
            case PK_WISP:
                a = pt->alpha * sin(f * M_PI) * (1.0f - f);
                VectorSet(rgb, 0.32f * a, 0.32f * a, 0.34f * a);
                WFX_Sprite(WS_PUFF, pos, size, pt->rot + f * 1.5f, rgb, a);
                break;
            case PK_DUST:
                a = pt->alpha * (1.0f - f) * (1.0f - f) * (f < 0.08f ? f / 0.08f : 1.0f);
                VectorSet(rgb, 0.36f * a, 0.32f * a, 0.27f * a);
                WFX_Sprite(WS_PUFF, pos, size, pt->rot, rgb, a);
                break;
            case PK_VAPOUR:
                a = pt->alpha * (1.0f - f);
                VectorSet(rgb, 0.10f * a, 0.55f * a * (1.0f - 0.4f * f), 0.16f * a);
                WFX_Sprite(WS_PUFF, pos, size, pt->rot + f, rgb, a * 0.12f);
                break;
            case PK_FLASH:
                a = pt->alpha * (1.0f - f) * (1.0f - f);
                VectorSet(rgb, pt->rgb[0] / 255.0f * a, pt->rgb[1] / 255.0f * a, pt->rgb[2] / 255.0f * a);
                WFX_Sprite(WS_GLOW, pos, size, 0, rgb, 1.0f);
                break;
            case PK_TRACER:
                VectorCopy(pt->v0, d);
                speed = VectorNormalize(d);
                len = pt->len;
                if (len > age * 0.001f * speed) {
                    len = age * 0.001f * speed;
                }
                VectorMA(pos, -len, d, tail);
                VectorSet(rgb, 1.0f * pt->alpha, 0.78f * pt->alpha, 0.45f * pt->alpha);
                WFX_Line(WS_STREAK, tail, pos, pt->size0, rgb, 1.0f);
                break;
            case PK_MOTE:
                a = pt->alpha * sin(f * M_PI);
                VectorSet(rgb, 1.0f * a, 0.85f * a, 0.6f * a);
                WFX_Sprite(WS_GLOW, pos, size, 0, rgb, 1.0f);
                break;
            default:
                break;
        }
    }
    if (!cg_weaponFxProfile.integer) {
        return;
    }
    wfxProf.parts += n;
    if (n > wfxProf.maxParts) {
        wfxProf.maxParts = n;
    }
}

/* ----------------------------------------------------------------------- */
/* Arcs                                                                     */

typedef struct {
    int t0, life;
    vec3_t a, b;
    float width;
    float jag; // how far the bends wander, world units
    unsigned seed;
    byte segs;
    byte rgb[3];
} wfxArc_t;

static wfxArc_t wfxArcs[WFX_MAX_ARCS];
static int wfxNextArc;

static void WFX_Arc(const vec3_t a, const vec3_t b, float width, float jag, int segs, int life, const vec3_t rgb, unsigned seed) {
    wfxArc_t* arc = &wfxArcs[wfxNextArc];

    wfxNextArc = (wfxNextArc + 1) % WFX_MAX_ARCS;
    arc->t0 = cg.time;
    arc->life = life;
    VectorCopy(a, arc->a);
    VectorCopy(b, arc->b);
    arc->width = width;
    arc->jag = jag;
    arc->segs = (byte)(segs < 2 ? 2 : segs > 12 ? 12 : segs);
    arc->seed = seed;
    arc->rgb[0] = WFX_Byte(rgb[0]);
    arc->rgb[1] = WFX_Byte(rgb[1]);
    arc->rgb[2] = WFX_Byte(rgb[2]);
}

/*
The points of a jagged line from a to b that changes shape every 35 ms of
game time (it crawls), from seed.
*/
static int WFX_ArcPoints(const vec3_t a, const vec3_t b, int segs, float jag, unsigned seed, vec3_t* pts) {
    vec3_t d, r, u;
    unsigned s = WFX_Hash(seed, (unsigned)(cg.time / 35), 7u);
    float len, t, env;
    int i;

    VectorSubtract(b, a, d);
    len = VectorNormalize(d);
    if (len < 0.01f) {
        return 0;
    }
    MakeNormalVectors(d, r, u);
    for (i = 0; i <= segs; i++) {
        t = (float)i / segs;
        VectorMA(a, len * t, d, pts[i]);
        if (i > 0 && i < segs) {
            env = sin(t * M_PI);
            VectorMA(pts[i], WFX_CRand(&s) * jag * env, r, pts[i]);
            VectorMA(pts[i], WFX_CRand(&s) * jag * env, u, pts[i]);
        }
    }
    return segs + 1;
}

static void WFX_DrawArcs(void) {
    vec3_t pts[13], rgb, glow;
    wfxArc_t* arc;
    float f, flick;
    int i, j, n;

    for (i = 0, arc = wfxArcs; i < WFX_MAX_ARCS; i++, arc++) {
        if (!arc->life) {
            continue;
        }
        if (cg.time < arc->t0 || cg.time - arc->t0 >= arc->life) {
            if (cg.time - arc->t0 >= arc->life) {
                arc->life = 0;
            }
            continue;
        }
        f = (cg.time - arc->t0) / (float)arc->life;
        n = WFX_ArcPoints(arc->a, arc->b, arc->segs, arc->jag, arc->seed, pts);
        flick = 0.65f + 0.35f * ((WFX_Hash(arc->seed, (unsigned)(cg.time / 35), 3u) & 255) / 255.0f);
        flick *= 1.0f - f * f;
        VectorSet(rgb, arc->rgb[0] / 255.0f * flick, arc->rgb[1] / 255.0f * flick, arc->rgb[2] / 255.0f * flick);
        VectorScale(rgb, 0.28f, glow);
        for (j = 0; j + 1 < n; j++) {
            WFX_Line(WS_STREAK, pts[j], pts[j + 1], arc->width, rgb, 1.0f);
            if (!WFX_Lite()) {
                WFX_Line(WS_STREAK, pts[j], pts[j + 1], arc->width * 4.0f, glow, 1.0f);
            }
        }
    }
}

/* ----------------------------------------------------------------------- */
/* BFG domes and scorches, shotgun cones, stuck nails                       */

typedef struct {
    int t0;
    vec3_t origin, normal;
    qboolean full; // a sphere (hit in the air or on a player), else a dome
    unsigned seed;
} wfxDome_t;

typedef struct {
    int t0, life;
    vec3_t origin, normal;
    float rot, size;
} wfxScorch_t;

typedef struct {
    int t0, life;
    vec3_t origin, dir;
    float len, radius, strength;
} wfxCone_t;

typedef struct {
    int t0;
    vec3_t origin;
    vec3_t axis[3];
} wfxNail_t;

static wfxDome_t wfxDomes[WFX_MAX_DOMES];
static wfxScorch_t wfxScorches[WFX_MAX_SCORCHES];
static wfxCone_t wfxCones[WFX_MAX_CONES];
static wfxNail_t wfxNails[WFX_MAX_NAILS];
static int wfxNextDome, wfxNextScorch, wfxNextCone, wfxNextNail;

#define WFX_DOME_TIME 520
#define WFX_DOME_RADIUS 110.0f
#define WFX_CRACKLE_TIME 1600
#define WFX_NAIL_TIME 9000
#define WFX_NAIL_TIME_LIVE 3000

static void WFX_DrawDome(const wfxDome_t* dm) {
    vec3_t n, r, u, p[2][13], nv[2][13], rgb, toEye;
    wfxQuad_t* q;
    float f, radius, fade, lat0, lat1, lon, cl, sl, fres, inten[2][13];
    int age, lats, lons, i, j, k, row;

    age = cg.time - dm->t0;
    if (age < 0 || age >= WFX_DOME_TIME) {
        return;
    }
    f = age / (float)WFX_DOME_TIME;
    radius = WFX_DOME_RADIUS * (1.0f - (1.0f - f) * (1.0f - f) * (1.0f - f));
    fade = (1.0f - f) * (1.0f - f) * (f < 0.06f ? f / 0.06f : 1.0f);
    if (radius < 1.0f) {
        return;
    }
    if (WFX_Lite()) {
        // No shell: it covers a lot of the screen.  The core flash stays.
        VectorSet(rgb, 0.5f * fade, 1.0f * fade, 0.55f * fade);
        WFX_Sprite(WS_GLOW, dm->origin, 30.0f + 30.0f * f, 0, rgb, 1.0f);
        return;
    }
    lons = WFX_High() ? 12 : 10;
    lats = dm->full ? (WFX_High() ? 8 : 6) : (WFX_High() ? 5 : 4);
    VectorCopy(dm->normal, n);
    MakeNormalVectors(n, r, u);

    for (i = 0; i < lats; i++) {
        // Latitude from the top of the dome (0) to its base (pi/2), or round
        // the whole sphere.
        lat0 = dm->full ? (-M_PI * 0.5f + M_PI * i / lats) : (M_PI * 0.5f * i / lats);
        lat1 = dm->full ? (-M_PI * 0.5f + M_PI * (i + 1) / lats) : (M_PI * 0.5f * (i + 1) / lats);
        for (row = 0; row < 2; row++) {
            float lat = row ? lat1 : lat0;
            float h = dm->full ? sin(lat) : cos(lat);
            float w = dm->full ? cos(lat) : sin(lat);

            for (j = 0; j <= lons; j++) {
                lon = 2.0f * M_PI * j / lons;
                cl = cos(lon);
                sl = sin(lon);
                for (k = 0; k < 3; k++) {
                    nv[row][j][k] = n[k] * h + (r[k] * cl + u[k] * sl) * w;
                }
                VectorMA(dm->origin, radius, nv[row][j], p[row][j]);
                VectorSubtract(p[row][j], cg.refdef.vieworg, toEye);
                VectorNormalize(toEye);
                fres = 1.0f - fabs(DotProduct(toEye, nv[row][j]));
                inten[row][j] = (0.12f + 1.1f * fres * fres) * fade;
            }
        }
        for (j = 0; j < lons; j++) {
            VectorSet(rgb, 0.25f, 1.0f, 0.38f);
            q = WFX_Quad(WS_ENERGY, rgb, 1.0f);
            if (!q) {
                return;
            }
            VectorCopy(p[0][j], q->v[0].xyz);
            VectorCopy(p[0][j + 1], q->v[1].xyz);
            VectorCopy(p[1][j + 1], q->v[2].xyz);
            VectorCopy(p[1][j], q->v[3].xyz);
            q->v[0].st[0] = (float)j / lons * 3.0f;
            q->v[1].st[0] = (float)(j + 1) / lons * 3.0f;
            q->v[2].st[0] = q->v[1].st[0];
            q->v[3].st[0] = q->v[0].st[0];
            q->v[0].st[1] = q->v[1].st[1] = (float)i / lats * 1.5f;
            q->v[2].st[1] = q->v[3].st[1] = (float)(i + 1) / lats * 1.5f;
            for (k = 0; k < 4; k++) {
                float in = k == 0 ? inten[0][j] : k == 1 ? inten[0][j + 1] : k == 2 ? inten[1][j + 1] : inten[1][j];

                q->v[k].modulate[0] = WFX_Byte(0.22f * in);
                q->v[k].modulate[1] = WFX_Byte(1.0f * in);
                q->v[k].modulate[2] = WFX_Byte(0.36f * in);
            }
        }
    }
    // The bright core of the blast.
    VectorSet(rgb, 0.5f * fade, 1.0f * fade, 0.55f * fade);
    WFX_Sprite(WS_GLOW, dm->origin, 40.0f + 50.0f * f, 0, rgb, 1.0f);
}

static void WFX_DrawScorches(void) {
    wfxScorch_t* sc;
    vec3_t rgb, p;
    float f, h;
    int i, age;

    for (i = 0, sc = wfxScorches; i < WFX_MAX_SCORCHES; i++, sc++) {
        if (!sc->life) {
            continue;
        }
        age = cg.time - sc->t0;
        if (age < 0 || age >= sc->life) {
            if (age >= sc->life) {
                sc->life = 0;
            }
            continue;
        }
        f = age / (float)sc->life;
        // White hot green at first, cooling through green to a dull glow.
        h = exp(-f * 4.0f) * (f < 0.03f ? f / 0.03f : 1.0f);
        VectorSet(rgb, 0.2f * h + 0.5f * h * h * h, 0.9f * h, 0.25f * h + 0.4f * h * h * h);
        VectorMA(sc->origin, 0.7f, sc->normal, p);
        WFX_Flat(WS_SCORCH, p, sc->normal, sc->size, sc->rot, rgb, 1.0f);
    }
}

static void WFX_DrawCones(void) {
    wfxCone_t* cn;
    wfxQuad_t* q;
    vec3_t r, u, side, end, rgb;
    float f, a, ang;
    int i, k, age;

    for (i = 0, cn = wfxCones; i < WFX_MAX_CONES; i++, cn++) {
        if (!cn->life) {
            continue;
        }
        age = cg.time - cn->t0;
        if (age < 0 || age >= cn->life) {
            if (age >= cn->life) {
                cn->life = 0;
            }
            continue;
        }
        f = age / (float)cn->life;
        a = cn->strength * (1.0f - f) * (1.0f - f);
        VectorSet(rgb, 1.0f * a, 0.82f * a, 0.55f * a);
        MakeNormalVectors(cn->dir, r, u);
        VectorMA(cn->origin, cn->len * (0.85f + 0.3f * f), cn->dir, end);
        for (k = 0; k < 3; k++) {
            ang = k * (M_PI / 3.0f);
            VectorScale(r, cos(ang), side);
            VectorMA(side, sin(ang), u, side);
            q = WFX_Quad(WS_CONE, rgb, 1.0f);
            if (!q) {
                return;
            }
            VectorMA(cn->origin, 2.0f, side, q->v[0].xyz);
            VectorMA(cn->origin, -2.0f, side, q->v[1].xyz);
            VectorMA(end, -cn->radius, side, q->v[2].xyz);
            VectorMA(end, cn->radius, side, q->v[3].xyz);
            q->v[0].st[0] = 0;
            q->v[0].st[1] = 0;
            q->v[1].st[0] = 0;
            q->v[1].st[1] = 1;
            q->v[2].st[0] = 1;
            q->v[2].st[1] = 1;
            q->v[3].st[0] = 1;
            q->v[3].st[1] = 0;
        }
    }
}

static int WFX_NailSlots(void) {
    return WFX_High() ? WFX_MAX_NAILS : 16;
}

static void WFX_DrawNails(void) {
    wfxNail_t* nl;
    refEntity_t re;
    vec3_t rgb, back;
    float h;
    int i, age;
    qhandle_t model = cg_weapons[WP_NAILGUN].missileModel;

    if (!model) {
        return;
    }
    for (i = 0, nl = wfxNails; i < WFX_MAX_NAILS; i++, nl++) {
        if (!nl->t0) {
            continue;
        }
        age = cg.time - nl->t0;
        if (age < 0 || age >= WFX_NAIL_TIME) {
            if (age >= WFX_NAIL_TIME) {
                nl->t0 = 0;
            }
            continue;
        }
        if (!WFX_High() && (i >= 16 || age >= WFX_NAIL_TIME_LIVE)) {
            continue;
        }
        memset(&re, 0, sizeof(re));
        re.reType = RT_MODEL;
        re.hModel = model;
        re.renderfx = RF_NOSHADOW;
        VectorCopy(nl->origin, re.origin);
        VectorCopy(nl->origin, re.oldorigin);
        // The flying nail model, smaller: most of it is in the wall.
        VectorScale(nl->axis[0], 0.6f, re.axis[0]);
        VectorScale(nl->axis[1], 0.6f, re.axis[1]);
        VectorScale(nl->axis[2], 0.6f, re.axis[2]);
        re.nonNormalizedAxes = qtrue;
        WFX_AddEnt(&re);

        // Hot from the barrel and the hit, it cools in a couple of seconds.
        h = exp(-age / 900.0f);
        if (h > 0.03f) {
            WFX_HeatColor(h * 0.8f, rgb);
            VectorScale(rgb, 0.45f, rgb);
            WFX_EntGlowModel(&re, rgb, 0.0f);
            VectorMA(nl->origin, -2.0f, nl->axis[0], back);
            WFX_HeatColor(h, rgb);
            VectorScale(rgb, 0.7f, rgb);
            WFX_Sprite(WS_GLOW, back, 2.0f + 2.5f * h, 0, rgb, 1.0f);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Per entity state                                                         */

typedef struct {
    // Heat of a weapon: rises while it fires, falls when it stops.
    qboolean firing;
    int tChange;
    float hChange;
    int weapon;
    int heatFrame;

    // Where the weapon was last drawn (the view weapon wins for the player
    // we look through).
    vec3_t muzzle, muzzleDir;
    int muzzleTime;
    vec3_t blade, bladeAxis;
    int bladeTime;

    int nextEmit, nextSmoke, nextCrackle;

    // The Plasma Saw's afterimages.
    vec3_t trail[4];
    vec3_t trailAxis[4];
    int trailTime;

    // Missiles.
    int firstSeen, lastSeen, missileWeapon;
    int nextTrail, nextTendril;
} wfxEnt_t;

static wfxEnt_t wfxEnts[MAX_GENTITIES];
static int wfxLastTime;
static int wfxLastServerTime;

static void WFX_ResetAll(void) {
    memset(wfxParts, 0, sizeof(wfxParts));
    memset(wfxArcs, 0, sizeof(wfxArcs));
    memset(wfxDomes, 0, sizeof(wfxDomes));
    memset(wfxScorches, 0, sizeof(wfxScorches));
    memset(wfxCones, 0, sizeof(wfxCones));
    memset(wfxNails, 0, sizeof(wfxNails));
    memset(wfxEnts, 0, sizeof(wfxEnts));
    wfxNumQuads = 0;
}

static float WFX_HeatUp(int weapon) {
    switch (weapon) {
        case WP_GAUNTLET:
            return 1400.0f;
        case WP_CHAINGUN:
            return 6000.0f;
        case WP_HMG:
            return 7500.0f;
        default:
            return 9000.0f;
    }
}

/* How long the stored heat takes to bleed off when the weapon stops: metal
   that took long to heat cools slowly too. */
static float WFX_HeatDown(int weapon) {
    return weapon == WP_GAUNTLET ? 2600.0f : 5000.0f;
}

/* The visible glow of a hot barrel for a stored heat 0..1. The stored heat
   rises fastest right after the trigger is pulled; the glow must not: a short
   burst leaves the barrel dark, a long one brings up a dull red that deepens
   slowly and only a sustained stream reaches orange (an S curve: nothing
   below 0.15, smooth step to 1, eased in once more). */
static float WFX_BarrelGlow(float h) {
    float t = (h - 0.15f) / 0.85f;

    if (t <= 0.0f) {
        return 0.0f;
    }
    if (t > 1.0f) {
        t = 1.0f;
    }
    t = t * t * (3.0f - 2.0f * t);
    return t * sqrt(t);
}

static float WFX_HeatAt(const wfxEnt_t* e, int t) {
    float dt = (float)(t - e->tChange);

    if (dt < 0.0f) {
        dt = 0.0f;
    }
    if (e->firing) {
        return 1.0f - (1.0f - e->hChange) * exp(-dt / WFX_HeatUp(e->weapon));
    }
    return e->hChange * exp(-dt / WFX_HeatDown(e->weapon));
}

/* Follows the weapon's firing state; returns the heat now, 0..1. */
static float WFX_UpdateHeat(wfxEnt_t* e, int weapon, qboolean firing) {
    if (e->weapon != weapon || cg.time < e->tChange) {
        e->weapon = weapon;
        e->firing = firing;
        e->tChange = cg.time;
        e->hChange = 0.0f;
    } else if (e->firing != firing && e->heatFrame != cg.time) {
        e->hChange = WFX_HeatAt(e, cg.time);
        e->tChange = cg.time;
        e->firing = firing;
    }
    e->heatFrame = cg.time;
    return WFX_HeatAt(e, cg.time);
}

/* ----------------------------------------------------------------------- */
/* Gauntlet                                                                 */

/*
Whether this draw of a player's weapon is the one that is seen: the view
weapon for the player we look through in first person, the body's weapon
for everybody else.
*/
static qboolean WFX_Visible(const centity_t* cent, qboolean view) {
    if (view) {
        return qtrue;
    }
    return (qboolean)(cent->currentState.number != cg.snap->ps.clientNum || cg.renderingThirdPerson);
}

static void WFX_EyeOf(centity_t* cent, vec3_t eye, vec3_t forward) {
    if (cent->currentState.number == cg.predictedPlayerState.clientNum) {
        VectorCopy(cg.predictedPlayerState.origin, eye);
        eye[2] += cg.predictedPlayerState.viewheight;
        AngleVectors(cg.predictedPlayerState.viewangles, forward, NULL, NULL);
    } else {
        VectorCopy(cent->lerpOrigin, eye);
        eye[2] += DEFAULT_VIEWHEIGHT;
        AngleVectors(cent->lerpAngles, forward, NULL, NULL);
    }
}

/*
While the gauntlet attacks, every 55 ms of game time a short trace from the
eye tells whether the blade is on something; if so hot sparks shower off it.
*/
/* The colour of a gauntlet style's energy: its sparks' flash and its light. */
static void WFX_GauntletColor(int style, vec3_t rgb) {
    switch (style) {
        case 1:
            VectorSet(rgb, 0.35f, 0.8f, 1.0f);
            break;
        case 2:
            VectorSet(rgb, 0.5f, 0.45f, 1.0f);
            break;
        default:
            VectorSet(rgb, 1.0f, 0.55f, 0.2f);
            break;
    }
}

static void WFX_GauntletGrind(centity_t* cent, wfxEnt_t* e, float heat, qboolean view) {
    vec3_t eye, fwd, end, dir;
    trace_t tr;
    unsigned seed;
    int kind;

    if (cg.time < e->nextEmit || wfxFrameTraces >= WFX_TRACES_PER_FRAME) {
        return;
    }
    e->nextEmit = (cg.time / 55 + 1) * 55;
    WFX_EyeOf(cent, eye, fwd);
    VectorMA(eye, 46.0f, fwd, end);
    CG_Trace(&tr, eye, NULL, NULL, end, cent->currentState.number, MASK_SHOT);
    wfxFrameTraces++;
    if (tr.fraction >= 1.0f || (tr.surfaceFlags & SURF_NOIMPACT)) {
        return;
    }
    seed = WFX_Hash(cent->currentState.number, (unsigned)e->nextEmit, 0x6A11u);
    // Sparks fly off along the surface, the way the blade drags them.
    VectorMA(tr.plane.normal, -0.6f, fwd, dir);
    dir[2] += 0.25f;
    VectorNormalize(dir);
    // The styles grind in their own colour (Plasma Saw and Arc Disc throw
    // electric sparks, Inferno hot metal and embers), and seen from outside
    // (a body, not the view weapon) the shower and its flash are bigger, or
    // at a few hundred units they drown in the hit flash (FX-55).
    kind = (cg_gauntletStyle.integer == 1 || cg_gauntletStyle.integer == 2) ? PK_SPARK_BLUE : PK_SPARK;
    WFX_Sparks(kind, tr.endpos, dir, WFX_Count(view ? 7 : 11), 340.0f + 120.0f * heat, 0.75f, 520, seed, qtrue);
    {
        vec3_t rgb;
        float size = (5.0f + 3.0f * WFX_Rand(&seed)) * (view ? 1.0f : 1.6f);

        WFX_GauntletColor(cg_gauntletStyle.integer, rgb);
        WFX_Flash(tr.endpos, size, rgb, view ? 90 : 120);
    }
    if (cg_gauntletStyle.integer == 3) {
        WFX_Sparks(PK_EMBER, tr.endpos, tr.plane.normal, view ? 2 : 4, 90.0f, 0.9f, 900, seed ^ 0x55u, qfalse);
    }
}

/* Thin smoke off a hot blade after it stops. */
static void WFX_GauntletSmoke(wfxEnt_t* e, float heat) {
    wfxPart_t* pt;
    vec3_t v;
    unsigned seed;

    if (heat < 0.18f || cg.time < e->nextSmoke || cg.time - e->bladeTime > 100) {
        return;
    }
    e->nextSmoke = (cg.time / 70 + 1) * 70;
    seed = WFX_Hash((unsigned)(e - wfxEnts), (unsigned)e->nextSmoke, 0x5E0Bu);
    if (WFX_Rand(&seed) > heat * 1.4f) {
        return;
    }
    v[0] = WFX_CRand(&seed) * 4.0f;
    v[1] = WFX_CRand(&seed) * 4.0f;
    v[2] = 14.0f + 10.0f * WFX_Rand(&seed);
    pt = WFX_Part(PK_WISP, e->blade, v, 1300 + (int)(500 * WFX_Rand(&seed)));
    pt->grav = -6.0f;
    pt->drag = 0.6f;
    pt->size0 = 1.2f;
    pt->size1 = 6.5f + 3.0f * WFX_Rand(&seed);
    pt->alpha = 0.45f * heat + 0.15f;
    pt->rot = WFX_Rand(&seed) * 6.28f;
}

/*
The three discs.  centre and axis: the blade's centre and its spin axis;
spin: its angle (degrees); speed 0..1: how fast it spins (attacking: 1).
*/
static void WFX_GauntletDisc(centity_t* cent, wfxEnt_t* e, const refEntity_t* barrel, int renderfx,
                             const vec3_t centre, const vec3_t axis, float spin, float speed, float heat, qboolean view) {
    vec3_t rgb, p, a, b, r, u, pts[13];
    float R = cg_gauntletDiscRadius.value, W = 1.0f, ang, k, flick;
    unsigned seed;
    int i, j, n, style = cg_gauntletStyle.integer;

    MakeNormalVectors(axis, r, u);

    if (!view) {
        // Seen on a body, a few hundred units away, a disc the size of the
        // blade is a few pixels: it is drawn larger (cg_gauntletWorldScale)
        // and wears a wide soft halo in its colour, brighter while it
        // attacks, so each style reads from the side (FX-55).
        float ws = cg_gauntletWorldScale.value;

        W = ws < 1.0f ? 1.0f : (ws > 4.0f ? 4.0f : ws);
        R *= W;
        WFX_GauntletColor(style, rgb);
        VectorScale(rgb, 0.18f + 0.22f * speed, rgb);
        WFX_EntSprite(renderfx, WS_GLOW, centre, R * (2.6f + 1.2f * speed), 0, rgb);
    }

    if (style == 1) {
        // Plasma Saw: the steel blade tinted by the field, an energy disc
        // with hooked teeth, blurred copies behind it while it spins fast,
        // and afterimages where it was.
        VectorSet(rgb, 0.05f, 0.25f + 0.25f * speed, 0.45f + 0.25f * speed);
        WFX_EntGlowModel(barrel, rgb, 0.0f);
        for (j = 0; j < (speed > 0.3f && !WFX_Lite() ? 3 : 1); j++) {
            k = j == 0 ? 1.0f : (j == 1 ? 0.45f : 0.22f);
            VectorSet(rgb, 0.35f * k, 0.85f * k, 1.0f * k);
            WFX_EntDisc(renderfx, WS_SAW, centre, axis, R * 1.25f, spin - j * 11.0f * speed, rgb);
        }
        VectorSet(rgb, 0.12f + 0.15f * speed, 0.35f + 0.25f * speed, 0.55f + 0.2f * speed);
        WFX_EntSprite(renderfx, WS_GLOW, centre, R * 1.6f, 0, rgb);
        if (!view && !WFX_Lite()) {
            // Afterimages every 24 ms of game time, for bodies only: the view
            // weapon moves with the eye.
            if (cg.time - e->trailTime >= 24 || cg.time < e->trailTime) {
                for (i = 3; i > 0; i--) {
                    VectorCopy(e->trail[i - 1], e->trail[i]);
                    VectorCopy(e->trailAxis[i - 1], e->trailAxis[i]);
                }
                if (cg.time < e->trailTime || cg.time - e->trailTime > 200) {
                    for (i = 1; i < 4; i++) {
                        VectorCopy(centre, e->trail[i]);
                        VectorCopy(axis, e->trailAxis[i]);
                    }
                }
                VectorCopy(centre, e->trail[0]);
                VectorCopy(axis, e->trailAxis[0]);
                e->trailTime = cg.time;
            }
            for (i = 1; i < 4; i++) {
                if (Distance(e->trail[i], centre) < 1.5f) {
                    continue;
                }
                k = 0.35f / i;
                VectorSet(rgb, 0.2f * k, 0.6f * k, 1.0f * k);
                WFX_EntDisc(renderfx, WS_SAW, e->trail[i], e->trailAxis[i], R * 1.25f, spin - 30.0f * i, rgb);
            }
        }
    } else if (style == 2) {
        // Arc Disc: a dark blue charge on the blade, three arcs crawling
        // round the rim (they change every 35 ms of game time), a blue
        // halo, and crackles that jump off.
        VectorSet(rgb, 0.04f, 0.10f + 0.1f * speed, 0.35f + 0.2f * speed);
        WFX_EntGlowModel(barrel, rgb, 0.0f);
        VectorSet(rgb, 0.10f + 0.1f * speed, 0.22f + 0.15f * speed, 0.6f + 0.2f * speed);
        WFX_EntSprite(renderfx, WS_GLOW, centre, R * 1.7f, 0, rgb);
        VectorSet(rgb, 0.25f, 0.45f, 1.0f);
        WFX_EntDisc(renderfx, WS_RING, centre, axis, R * 1.18f, spin, rgb);
        seed = WFX_Hash(cent->currentState.number, (unsigned)(cg.time / 35), 0xA7Cu);
        for (j = 0; j < 3 + (speed > 0.5f ? 1 : 0); j++) {
            float a0 = WFX_Rand(&seed) * 2.0f * M_PI;
            float span = 0.7f + 0.8f * WFX_Rand(&seed);

            n = 5;
            for (i = 0; i <= n; i++) {
                ang = a0 + span * i / n;
                k = R * (1.05f + 0.22f * WFX_CRand(&seed));
                VectorScale(r, cos(ang) * k, pts[i]);
                VectorMA(pts[i], sin(ang) * k, u, pts[i]);
                VectorAdd(pts[i], centre, pts[i]);
                VectorMA(pts[i], WFX_CRand(&seed) * 1.2f, axis, pts[i]);
            }
            flick = 0.7f + 0.3f * WFX_Rand(&seed);
            VectorSet(rgb, 0.65f * flick, 0.85f * flick, 1.0f * flick);
            for (i = 0; i < n; i++) {
                WFX_EntLine(renderfx, WS_STREAK, pts[i], pts[i + 1], 0.7f * W, rgb);
            }
        }
        // A jump off the rim now and then: faster while attacking.
        if (WFX_Visible(cent, view)) {
            int period = speed > 0.5f ? 110 : 420;

            if (cg.time >= e->nextCrackle) {
                e->nextCrackle = (cg.time / period + 1) * period;
                seed = WFX_Hash(cent->currentState.number, (unsigned)e->nextCrackle, 0xC4Au);
                ang = WFX_Rand(&seed) * 2.0f * M_PI;
                VectorScale(r, cos(ang), a);
                VectorMA(a, sin(ang), u, a);
                VectorMA(centre, R * 1.1f, a, p);
                WFX_Sparks(PK_SPARK_BLUE, p, a, WFX_Count(3), 150.0f, 0.8f, 260, seed, qfalse);
            }
        }
    } else if (style == 3) {
        // Inferno: the blade glows like a coal, flames lick round the rim
        // and embers fall off it.
        flick = 0.8f + 0.2f * sin(cg.time * 0.021f + cent->currentState.number);
        VectorSet(rgb, (0.45f + 0.35f * speed) * flick, (0.12f + 0.12f * speed) * flick, 0.01f);
        WFX_EntGlowModel(barrel, rgb, 0.0f);
        VectorSet(rgb, 0.35f * flick, 0.12f * flick, 0.02f);
        WFX_EntSprite(renderfx, WS_GLOW, centre, R * 1.9f, 0, rgb);
        n = 7;
        for (i = 0; i < n; i++) {
            ang = DEG2RAD(spin) + 2.0f * M_PI * i / n;
            VectorScale(r, cos(ang), a);
            VectorMA(a, sin(ang), u, a);
            VectorMA(centre, R * 0.95f, a, p);
            // Flames rise: the sprite sits above the rim point.
            p[2] += 1.5f * W;
            k = 0.75f + 0.25f * sin(cg.time * 0.017f + i * 2.1f);
            VectorSet(rgb, 0.9f * k, 0.42f * k, 0.08f * k);
            WFX_EntSprite(renderfx, WS_FLAME, p, (2.4f + 1.2f * speed) * k * W, 0, rgb);
        }
        if (WFX_Visible(cent, view)) {
            int period = speed > 0.5f ? 45 : 140;

            if (cg.time >= e->nextCrackle) {
                wfxPart_t* pt;
                vec3_t v;

                e->nextCrackle = (cg.time / period + 1) * period;
                seed = WFX_Hash(cent->currentState.number, (unsigned)e->nextCrackle, 0x1F3u);
                ang = WFX_Rand(&seed) * 2.0f * M_PI;
                VectorScale(r, cos(ang), a);
                VectorMA(a, sin(ang), u, a);
                VectorMA(centre, R, a, p);
                VectorScale(a, 30.0f + 40.0f * speed, v);
                v[2] += 20.0f + 30.0f * WFX_Rand(&seed);
                pt = WFX_Part(PK_EMBER, p, v, 700 + (int)(700 * WFX_Rand(&seed)));
                pt->grav = 60.0f;
                pt->drag = 1.2f;
                pt->size0 = 0.9f + 0.5f * WFX_Rand(&seed);
                pt->size1 = 0.3f;
                pt->rot = WFX_Rand(&seed) * 6.28f;
            }
        }
    }
    (void)b;
    (void)heat;
}

static void WFX_Gauntlet(centity_t* cent, playerState_t* ps, const refEntity_t* gun, const refEntity_t* barrel, float spin) {
    wfxEnt_t* e = &wfxEnts[cent->currentState.number];
    qboolean firing = (qboolean)((cent->currentState.eFlags & EF_FIRING) != 0);
    qboolean fx = WFX_On(&cg_gauntletFx);
    qboolean view = (qboolean)(ps != NULL);
    vec3_t centre, axis, rgb;
    float heat, speed;

    if (!barrel || (cent->currentState.powerups & (1 << PW_INVIS))) {
        return;
    }
    if (view) {
        firing = (qboolean)((cg.predictedPlayerState.eFlags & EF_FIRING) != 0);
    }
    heat = WFX_UpdateHeat(e, WP_GAUNTLET, firing);
    VectorCopy(barrel->axis[0], axis);
    VectorNormalize(axis);
    VectorMA(barrel->origin, cg_gauntletDiscOffset.value, axis, centre);

    // The view weapon wins: it is the one that is seen.
    if (view || e->bladeTime != cg.time) {
        VectorCopy(centre, e->blade);
        VectorCopy(axis, e->bladeAxis);
        e->bladeTime = cg.time;
    }

    speed = firing ? 1.0f : 0.25f;

    if (fx) {
        // Emit from the weapon that is seen: through our own eyes that is
        // the view weapon, not the body's (drawn first, unseen).
        if (firing && WFX_Visible(cent, view)) {
            WFX_GauntletGrind(cent, e, heat, view);
        }
        if (!firing) {
            WFX_GauntletSmoke(e, heat);
        }
        // The blade itself glows with heat (the styles tint it their own way).
        if (cg_gauntletStyle.integer <= 0 && heat > 0.04f) {
            WFX_HeatColor(heat * 0.85f, rgb);
            WFX_EntGlowModel(barrel, rgb, 7.0f);
        }
    }
    if (cg_gauntletStyle.integer > 0) {
        WFX_GauntletDisc(cent, e, barrel, gun->renderfx, centre, axis, spin, speed, heat, view);
        // A body attacking with a styled blade lights its surroundings
        // (and its victim) in the style's colour: from the side that is what
        // tells the four apart (FX-55).  The view weapon has the stock flash.
        if (!view && firing && !wfxABHide && WFX_Visible(cent, view) && !(gun->renderfx & RF_THIRD_PERSON)) {
            float flick = 0.85f + 0.15f * (float)sin(cg.time * 0.031f + cent->currentState.number);

            WFX_GauntletColor(cg_gauntletStyle.integer, rgb);
            VectorScale(rgb, 0.7f * flick, rgb);
            if (!CG_LightFxAmbient(centre, 120.0f, rgb[0], rgb[1], rgb[2])) {
                trap_R_AddLightToScene(centre, 120.0f, rgb[0], rgb[1], rgb[2]);
            }
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Machineguns                                                              */

static void WFX_Bullets(centity_t* cent, playerState_t* ps, int weapon, const refEntity_t* gun, const refEntity_t* barrel,
                        const vec3_t muzzle, const vec3_t dir, float spin) {
    wfxEnt_t* e = &wfxEnts[cent->currentState.number];
    qboolean firing = (qboolean)((cent->currentState.eFlags & EF_FIRING) != 0);
    vec3_t rgb, p;
    float heat, s;
    int i;

    if (ps) {
        firing = (qboolean)((cg.predictedPlayerState.eFlags & EF_FIRING) != 0);
    }
    heat = WFX_BarrelGlow(WFX_UpdateHeat(e, weapon, firing));

    // Barrel glow: the barrel model drawn hot, and a few soft glows along
    // the last inches of the barrel.
    if (heat > 0.05f) {
        WFX_HeatColor(heat, rgb);
        if (barrel) {
            vec3_t dim;

            VectorScale(rgb, 0.55f, dim);
            WFX_EntGlowModel(barrel, dim, 0.0f);
        }
        for (i = 0; i < 3; i++) {
            VectorMA(muzzle, -2.5f - 3.5f * i, dir, p);
            VectorScale(rgb, (0.55f - 0.12f * i) * heat, rgb);
            WFX_EntSprite(gun->renderfx, WS_GLOW, p, 2.2f + 2.0f * heat, 0, rgb);
            WFX_HeatColor(heat, rgb);
        }
        // The air over a hot barrel shimmers (video detail, with the
        // renderer's shock wave pass; not on the view weapon, whose air is
        // right in front of the eye).
        if (WFX_High() && !ps && heat > 0.3f) {
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SHOCKWAVE;
            VectorCopy(muzzle, re.origin);
            re.origin[2] += 7.0f;
            VectorCopy(re.origin, re.oldorigin);
            re.radius = 7.0f + 4.0f * heat;
            re.width = 6.0f;
            re.shaderTexCoord[0] = 0.45f * heat;
            re.frame = 1;
            WFX_AddEnt(&re);
        }
    }

    // Chaingun: the barrel cluster glows as it spins up and fades as it
    // coasts down.
    if (weapon == WP_CHAINGUN) {
        float dt = (float)(cg.time - e->tChange);

        if (e->firing) {
            s = dt / 450.0f;
        } else {
            s = 1.0f - dt / 1000.0f;
            if (e->tChange == 0) {
                s = 0.0f;
            }
        }
        if (s > 1.0f) {
            s = 1.0f;
        }
        if (s > 0.02f) {
            VectorSet(rgb, 1.0f * s, 0.55f * s, 0.18f * s);
            VectorScale(rgb, 0.7f, rgb);
            VectorMA(muzzle, -1.5f, dir, p);
            WFX_EntDisc(gun->renderfx, WS_RING, p, dir, 4.2f, spin, rgb);
            VectorScale(rgb, 0.4f, rgb);
            WFX_EntSprite(gun->renderfx, WS_GLOW, p, 5.5f, 0, rgb);
        }
    }
}

/* ----------------------------------------------------------------------- */
/* Hooks                                                                    */

static qboolean WFX_TagPos(const refEntity_t* gun, const char* tag, vec3_t pos, vec3_t dir) {
    orientation_t o;
    int i;

    if (!trap_R_LerpTag(&o, gun->hModel, gun->oldframe, gun->frame, 1.0f - gun->backlerp, tag)) {
        return qfalse;
    }
    VectorCopy(gun->origin, pos);
    for (i = 0; i < 3; i++) {
        VectorMA(pos, o.origin[i], gun->axis[i], pos);
    }
    if (dir) {
        VectorClear(dir);
        for (i = 0; i < 3; i++) {
            VectorMA(dir, o.axis[0][i], gun->axis[i], dir);
        }
        VectorNormalize(dir);
    }
    return qtrue;
}

/*
From CG_AddPlayerWeapon, after the gun and its barrel are in the scene:
gun is the weapon model, barrel the spinning part or NULL, spin its angle.
ps is set for the first person view weapon.
*/
void CG_WeaponFxPlayerWeapon(centity_t* cent, playerState_t* ps, int weapon, const refEntity_t* gun,
                             const refEntity_t* barrel, float spin) {
    double t0 = 0;
    vec3_t muzzle, dir;
    wfxEnt_t* e;
    int n = cent->currentState.number;

    WFX_Register();
    if (n < 0 || n >= MAX_GENTITIES || !gun->hModel) {
        return;
    }
    if (cg_weaponFxProfile.integer) {
        t0 = WFX_Clock();
    }
    e = &wfxEnts[n];

    if (WFX_TagPos(gun, "tag_flash", muzzle, dir)) {
        if (ps || e->muzzleTime != cg.time) {
            VectorCopy(muzzle, e->muzzle);
            VectorCopy(dir, e->muzzleDir);
            e->muzzleTime = cg.time;
        }
    } else {
        VectorCopy(gun->origin, muzzle);
        VectorCopy(gun->axis[0], dir);
    }

    wfxViewScale = 1.0f;
    if (gun->renderfx & RF_DEPTHHACK) {
        trace_t tr;
        vec3_t end;
        float dist;

        /* the effects reach a little past the muzzle (disc, glow sprites) */
        VectorMA(muzzle, 10.0f, dir, end);
        dist = Distance(cg.refdef.vieworg, end);
        CG_Trace(&tr, cg.refdef.vieworg, NULL, NULL, end, cg.predictedPlayerState.clientNum, MASK_SOLID);
        wfxFrameTraces++;
        if (tr.fraction < 1.0f && dist > 1.0f) {
            wfxViewScale = (tr.fraction * dist - 2.0f) / dist;
            if (wfxViewScale < 0.3f) {
                wfxViewScale = 0.3f;
            }
        }
    }

    switch (weapon) {
        case WP_GAUNTLET:
            if (WFX_On(&cg_gauntletFx) || cg_gauntletStyle.integer > 0) {
                WFX_Gauntlet(cent, ps, gun, barrel, spin);
            }
            break;
        case WP_MACHINEGUN:
        case WP_HMG:
        case WP_CHAINGUN:
            if (WFX_On(&cg_bulletFx) && !(cent->currentState.powerups & (1 << PW_INVIS))) {
                WFX_Bullets(cent, ps, weapon, gun, barrel, muzzle, dir, spin);
            }
            break;
        default:
            break;
    }
    wfxViewScale = 1.0f;
    if (cg_weaponFxProfile.integer) {
        wfxProf.cpuUs += WFX_Clock() - t0;
    }
}

/*
From CG_Missile, with the refEntity the missile was drawn with.
*/
void CG_WeaponFxMissile(centity_t* cent, const refEntity_t* ent) {
    entityState_t* s1 = &cent->currentState;
    wfxEnt_t* e;
    vec3_t rgb, p, d, v;
    unsigned seed;
    double t0 = 0;
    int n = s1->number, i, tick, age, w = s1->weapon;

    WFX_Register();
    if (n < 0 || n >= MAX_GENTITIES) {
        return;
    }
    if (!((w == WP_BFG && WFX_On(&cg_bfgFx)) || (w == WP_GRENADE_LAUNCHER && WFX_On(&cg_grenadeFx)) ||
          (w == WP_NAILGUN && WFX_On(&cg_nailFx)) || (w == WP_PROX_LAUNCHER && WFX_On(&cg_proxFx)))) {
        return;
    }
    if (cg_weaponFxProfile.integer) {
        t0 = WFX_Clock();
    }
    e = &wfxEnts[n];
    // A new missile in this slot: not seen last frame, or another weapon.
    if (e->missileWeapon != w || cg.time < e->lastSeen || cg.time - e->lastSeen > 250 || !e->firstSeen) {
        e->firstSeen = cg.time;
        e->missileWeapon = w;
        e->nextTrail = cg.time;
        e->nextTendril = cg.time;
    }
    e->lastSeen = cg.time;
    age = cg.time - e->firstSeen;

    switch (w) {
        case WP_BFG:
            // Ionised vapour, puffed from the exact path every 16 ms of game
            // time, so the trail does not depend on the frame rate.
            for (i = 0; i < 6 && e->nextTrail <= cg.time; i++) {
                wfxPart_t* pt;

                tick = e->nextTrail;
                e->nextTrail = (tick / 16 + 1) * 16;
                BG_EvaluateTrajectory(&s1->pos, tick, p);
                seed = WFX_Hash(n, (unsigned)tick, 0xBF6u);
                v[0] = WFX_CRand(&seed) * 12.0f;
                v[1] = WFX_CRand(&seed) * 12.0f;
                v[2] = WFX_CRand(&seed) * 12.0f + 6.0f;
                pt = WFX_Part(PK_VAPOUR, p, v, 650 + (int)(250 * WFX_Rand(&seed)));
                pt->t0 = tick;
                pt->drag = 1.0f;
                pt->size0 = 7.0f;
                pt->size1 = 20.0f + 8.0f * WFX_Rand(&seed);
                pt->rot = WFX_Rand(&seed) * 6.28f;
                pt->alpha = 0.9f;
            }
            if (e->nextTrail <= cg.time) {
                e->nextTrail = (cg.time / 16 + 1) * 16;
            }
            // Tendrils: every 70 ms, a few tries at nearby surfaces.
            if (cg.time >= e->nextTendril && wfxFrameTraces + 3 <= WFX_TRACES_PER_FRAME) {
                trace_t tr;

                tick = (cg.time / 70) * 70;
                e->nextTendril = tick + 70;
                seed = WFX_Hash(n, (unsigned)tick, 0x7E9u);
                for (i = 0; i < (WFX_High() ? 4 : 3); i++) {
                    d[0] = WFX_CRand(&seed);
                    d[1] = WFX_CRand(&seed);
                    d[2] = WFX_CRand(&seed) * 0.7f - 0.2f;
                    VectorNormalize(d);
                    VectorMA(ent->origin, 170.0f, d, p);
                    CG_Trace(&tr, ent->origin, NULL, NULL, p, n, MASK_SOLID);
                    wfxFrameTraces++;
                    VectorSet(rgb, 0.45f, 1.0f, 0.5f);
                    if (tr.fraction < 1.0f && !tr.startsolid) {
                        WFX_Arc(ent->origin, tr.endpos, 1.3f, 5.0f + 10.0f * tr.fraction, 7, 95, rgb, seed + i);
                        VectorSet(rgb, 0.3f, 0.9f, 0.35f);
                        WFX_Flash(tr.endpos, 6.0f, rgb, 120);
                    } else {
                        // Into thin air: a short whip.
                        VectorMA(ent->origin, 26.0f + 20.0f * WFX_Rand(&seed), d, p);
                        VectorScale(rgb, 0.7f, rgb);
                        WFX_Arc(ent->origin, p, 1.0f, 4.0f, 4, 70, rgb, seed + i);
                    }
                }
            }
            VectorSet(rgb, 0.12f, 0.45f, 0.16f);
            WFX_Sprite(WS_GLOW, ent->origin, 34.0f, 0, rgb, 1.0f);
            break;

        case WP_GRENADE_LAUNCHER: {
            // Fuse light: blinks faster as the 2.5 s fuse runs down.
            float f = age / 2500.0f, period, phase, k;
            refEntity_t hot;

            if (f > 1.0f) {
                f = 1.0f;
            }
            period = 420.0f - 330.0f * f;
            phase = fmod((float)age, period) / period;
            k = phase < 0.35f ? 1.0f - phase / 0.35f : 0.0f;
            if (k > 0.0f) {
                VectorSet(rgb, 1.0f * k, 0.18f * k, 0.08f * k);
                WFX_Sprite(WS_GLOW, ent->origin, 7.0f + 3.0f * f, 0, rgb, 1.0f);
                VectorSet(rgb, 0.9f * k, 0.8f * k, 0.7f * k);
                WFX_Sprite(WS_GLOW, ent->origin, 2.0f, 0, rgb, 1.0f);
            }
            // A warm casing.
            hot = *ent;
            VectorSet(rgb, 0.16f + 0.06f * sin(cg.time * 0.012f), 0.05f, 0.0f);
            WFX_EntGlowModel(&hot, rgb, 5.0f);
            break;
        }

        case WP_NAILGUN: {
            // A hot nail and a short tracer behind it.
            VectorCopy(s1->pos.trDelta, d);
            if (VectorNormalize(d) > 0.0f) {
                float len = age * 0.001f * 1000.0f;

                if (len > 34.0f) {
                    len = 34.0f;
                }
                VectorMA(ent->origin, -len, d, p);
                VectorSet(rgb, 1.0f, 0.55f, 0.18f);
                WFX_Line(WS_STREAK, p, ent->origin, 1.8f, rgb, 1.0f);
            }
            VectorSet(rgb, 0.7f, 0.32f, 0.08f);
            WFX_Sprite(WS_GLOW, ent->origin, 4.5f, 0, rgb, 1.0f);
            break;
        }

        case WP_PROX_LAUNCHER:
            if (s1->pos.trType == TR_STATIONARY) {
                // Armed: a slow pulse, and the faint glint of its sensor.
                float pulse = 0.5f + 0.5f * sin((cg.time - e->firstSeen) * 0.0055f);
                qboolean blue = (qboolean)(s1->generic1 == TEAM_BLUE);
                vec3_t n0, tip;
                float g;

                pulse = pulse * pulse;
                if (blue) {
                    VectorSet(rgb, 0.1f * pulse, 0.3f * pulse, 1.0f * pulse);
                } else {
                    VectorSet(rgb, 1.0f * pulse, 0.12f * pulse, 0.06f * pulse);
                }
                VectorMA(ent->origin, 2.0f, ent->axis[0], p);
                WFX_Sprite(WS_GLOW, p, 5.0f + 3.0f * pulse, 0, rgb, 1.0f);
                VectorCopy(ent->axis[0], n0);
                seed = WFX_Hash(n, (unsigned)(cg.time / 60), 0x9B0u);
                g = 0.10f + 0.10f * WFX_Rand(&seed);
                VectorMA(p, 56.0f, n0, tip);
                if (blue) {
                    VectorSet(rgb, 0.1f * g, 0.25f * g, 1.0f * g);
                } else {
                    VectorSet(rgb, 1.0f * g, 0.1f * g, 0.05f * g);
                }
                WFX_Line(WS_STREAK, p, tip, 0.8f, rgb, 1.0f);
                // A glint that runs up the beam.
                VectorMA(p, 56.0f * fmod((cg.time - e->firstSeen) * 0.0012f, 1.0f), n0, tip);
                VectorScale(rgb, 3.0f, rgb);
                WFX_Sprite(WS_GLOW, tip, 1.6f, 0, rgb, 1.0f);
            }
            break;

        default:
            break;
    }
    if (cg_weaponFxProfile.integer) {
        wfxProf.cpuUs += WFX_Clock() - t0;
    }
}

static void WFX_Dome(const vec3_t origin, const vec3_t normal, qboolean full) {
    wfxDome_t* dm = &wfxDomes[wfxNextDome];

    wfxNextDome = (wfxNextDome + 1) % WFX_MAX_DOMES;
    dm->t0 = cg.time;
    VectorCopy(origin, dm->origin);
    VectorCopy(normal, dm->normal);
    dm->full = full;
}

static void WFX_Scorch(const vec3_t origin, const vec3_t normal, float size, int life, unsigned seed) {
    wfxScorch_t* sc = &wfxScorches[wfxNextScorch];

    wfxNextScorch = (wfxNextScorch + 1) % WFX_MAX_SCORCHES;
    sc->t0 = cg.time;
    sc->life = life;
    VectorCopy(origin, sc->origin);
    VectorCopy(normal, sc->normal);
    sc->size = size;
    sc->rot = WFX_Rand(&seed) * 6.28f;
}

/* Small arcs that crackle over the ground round a BFG impact. */
typedef struct {
    int t0, next;
    vec3_t origin, normal;
} wfxCrackle_t;

#define WFX_MAX_CRACKLES 8
static wfxCrackle_t wfxCrackles[WFX_MAX_CRACKLES];
static int wfxNextCrackle;

static void WFX_UpdateCrackles(void) {
    wfxCrackle_t* c;
    vec3_t r, u, a, b, rgb;
    unsigned seed;
    float ang, rad, f;
    int i;

    for (i = 0, c = wfxCrackles; i < WFX_MAX_CRACKLES; i++, c++) {
        if (!c->t0) {
            continue;
        }
        if (cg.time < c->t0 || cg.time - c->t0 >= WFX_CRACKLE_TIME) {
            c->t0 = 0;
            continue;
        }
        if (cg.time < c->next) {
            continue;
        }
        f = (cg.time - c->t0) / (float)WFX_CRACKLE_TIME;
        c->next = (cg.time / 75 + 1) * 75;
        seed = WFX_Hash(WFX_HashPos(c->origin), (unsigned)c->next, 0xC2Au);
        if (WFX_Rand(&seed) < f * 0.8f) {
            continue;
        }
        MakeNormalVectors(c->normal, r, u);
        ang = WFX_Rand(&seed) * 2.0f * M_PI;
        rad = 8.0f + 36.0f * WFX_Rand(&seed);
        VectorMA(c->origin, cos(ang) * rad, r, a);
        VectorMA(a, sin(ang) * rad, u, a);
        VectorMA(a, 1.5f, c->normal, a);
        ang += (WFX_CRand(&seed)) * 1.2f;
        rad = 10.0f + 18.0f * WFX_Rand(&seed);
        VectorMA(a, cos(ang) * rad, r, b);
        VectorMA(b, sin(ang) * rad, u, b);
        VectorMA(b, 2.0f + 6.0f * WFX_Rand(&seed), c->normal, b);
        VectorSet(rgb, 0.5f, 1.0f, 0.55f);
        WFX_Arc(a, b, 0.9f, 3.5f, 5, 80, rgb, seed);
        if (WFX_Rand(&seed) < 0.5f) {
            WFX_Sparks(PK_SPARK_GREEN, b, c->normal, 2, 110.0f, 0.9f, 300, seed, qfalse);
        }
    }
}

/*
From CG_MissileHitWall: weapon hit origin, dir the surface normal (or
the way out of a player).  soundType tells metal (IMPACTSOUND_METAL) and
flesh apart.
*/
void CG_WeaponFxImpact(int weapon, const vec3_t origin, const vec3_t dir, int soundType) {
    vec3_t rgb, n, p;
    unsigned seed;
    double t0 = 0;

    WFX_Register();
    if (cg_weaponFxProfile.integer) {
        t0 = WFX_Clock();
    }
    VectorCopy(dir, n);
    if (VectorNormalize(n) < 0.5f) {
        VectorSet(n, 0, 0, 1);
    }
    seed = WFX_Hash(WFX_HashPos(origin), (unsigned)WFX_EventTime(), (unsigned)weapon);

    switch (weapon) {
        case WP_BFG:
            if (!WFX_On(&cg_bfgFx)) {
                break;
            }
            {
                qboolean flesh = (qboolean)(soundType == IMPACTSOUND_FLESH);
                wfxCrackle_t* c;

                VectorMA(origin, 2.0f, n, p);
                WFX_Dome(p, n, flesh);
                if (!flesh) {
                    WFX_Scorch(origin, n, 36.0f + 8.0f * WFX_Rand(&seed), 5200, seed);
                    c = &wfxCrackles[wfxNextCrackle];
                    wfxNextCrackle = (wfxNextCrackle + 1) % WFX_MAX_CRACKLES;
                    c->t0 = cg.time;
                    c->next = cg.time;
                    VectorCopy(origin, c->origin);
                    VectorCopy(n, c->normal);
                }
                WFX_Sparks(PK_SPARK_GREEN, p, n, WFX_Count(16), 420.0f, 0.9f, 700, seed, qtrue);
                VectorSet(rgb, 0.5f, 1.0f, 0.55f);
                WFX_Flash(p, 30.0f, rgb, 160);
            }
            break;

        case WP_SHOTGUN:
            if (!WFX_On(&cg_shotgunFx)) {
                break;
            }
            VectorMA(origin, 1.0f, n, p);
            if (soundType == IMPACTSOUND_METAL) {
                WFX_Sparks(PK_SPARK, p, n, WFX_Count(4), 300.0f, 0.8f, 420, seed, qtrue);
                VectorSet(rgb, 1.0f, 0.7f, 0.35f);
                WFX_Flash(p, 3.5f, rgb, 70);
            } else if (soundType != IMPACTSOUND_FLESH) {
                wfxPart_t* pt;
                vec3_t v;

                VectorScale(n, 22.0f + 14.0f * WFX_Rand(&seed), v);
                v[2] += 4.0f;
                pt = WFX_Part(PK_DUST, p, v, 750 + (int)(350 * WFX_Rand(&seed)));
                pt->drag = 2.2f;
                pt->grav = 8.0f;
                pt->size0 = 2.5f;
                pt->size1 = 11.0f + 5.0f * WFX_Rand(&seed);
                pt->alpha = 0.55f;
                pt->rot = WFX_Rand(&seed) * 6.28f;
                if (WFX_Rand(&seed) < 0.5f) {
                    WFX_Sparks(PK_SPARK, p, n, 1, 220.0f, 0.7f, 220, seed, qfalse);
                }
            }
            break;

        case WP_NAILGUN:
            if (!WFX_On(&cg_nailFx)) {
                break;
            }
            VectorMA(origin, 1.0f, n, p);
            WFX_Sparks(PK_SPARK, p, n, WFX_Count(5), 280.0f, 0.75f, 450, seed, qtrue);
            if (soundType != IMPACTSOUND_FLESH) {
                wfxNail_t* nl;
                vec3_t tilt;

                // Every stuck nail is a model, so a draw call (0.15 ms on
                // macOS): live play keeps the newest 16, for 3 s.
                if (wfxNextNail >= WFX_NailSlots()) {
                    wfxNextNail = 0;
                }
                nl = &wfxNails[wfxNextNail];
                wfxNextNail = (wfxNextNail + 1) % WFX_NailSlots();
                nl->t0 = cg.time;
                // Driven into the wall, a little crooked; most of it sunk.
                tilt[0] = WFX_CRand(&seed) * 0.25f;
                tilt[1] = WFX_CRand(&seed) * 0.25f;
                tilt[2] = WFX_CRand(&seed) * 0.25f;
                VectorScale(n, -1.0f, nl->axis[0]);
                VectorAdd(nl->axis[0], tilt, nl->axis[0]);
                VectorNormalize(nl->axis[0]);
                MakeNormalVectors(nl->axis[0], nl->axis[1], nl->axis[2]);
                VectorMA(origin, 3.5f, n, nl->origin);
            }
            break;

        default:
            break;
    }
    if (cg_weaponFxProfile.integer) {
        wfxProf.cpuUs += WFX_Clock() - t0;
    }
}

/* EV_GRENADE_BOUNCE: sparks off the casing. */
void CG_WeaponFxGrenadeBounce(const entityState_t* es) {
    vec3_t p, d;
    unsigned seed;

    WFX_Register();
    if (!WFX_On(&cg_grenadeFx)) {
        return;
    }
    BG_EvaluateTrajectory(&es->pos, cg.time, p);
    VectorCopy(es->pos.trDelta, d);
    if (VectorNormalize(d) < 1.0f) {
        VectorSet(d, 0, 0, 1);
    }
    d[2] += 0.5f;
    VectorNormalize(d);
    seed = WFX_Hash(es->number, (unsigned)WFX_EventTime(), 0x6BEu);
    WFX_Sparks(PK_SPARK, p, d, WFX_Count(8), 260.0f, 0.85f, 480, seed, qtrue);
}

/*
EV_SHOTGUN: a cone of light through the dust in front of the shooter's
muzzle, with a few motes caught in it.
*/
void CG_WeaponFxShotgun(const entityState_t* es) {
    wfxCone_t* cn;
    vec3_t dir, start, v;
    unsigned seed;
    wfxEnt_t* e;
    int i, shooter = es->otherEntityNum;
    qboolean own;

    WFX_Register();
    if (!WFX_On(&cg_shotgunFx)) {
        return;
    }
    VectorSubtract(es->origin2, es->pos.trBase, dir);
    if (VectorNormalize(dir) < 1.0f) {
        return;
    }
    own = (qboolean)(shooter == cg.snap->ps.clientNum && !cg.renderingThirdPerson);
    // From the muzzle the weapon was last drawn with, if it is fresh.
    VectorMA(es->pos.trBase, 14.0f, dir, start);
    if (shooter >= 0 && shooter < MAX_GENTITIES) {
        e = &wfxEnts[shooter];
        if (e->muzzleTime && cg.time - e->muzzleTime < 120 && cg.time >= e->muzzleTime &&
            Distance(e->muzzle, es->pos.trBase) < 64.0f) {
            VectorCopy(e->muzzle, start);
        }
    }
    cn = &wfxCones[wfxNextCone];
    wfxNextCone = (wfxNextCone + 1) % WFX_MAX_CONES;
    cn->t0 = cg.time;
    cn->life = 85;
    VectorCopy(start, cn->origin);
    VectorCopy(dir, cn->dir);
    cn->len = 150.0f;
    cn->radius = 30.0f;
    // Through our own eyes the cone points straight away and fills the
    // view: keep it faint.
    cn->strength = own ? 0.32f : 0.55f;

    seed = WFX_Hash(shooter, (unsigned)WFX_EventTime(), 0x5C0u);
    for (i = 0; i < WFX_Count(8); i++) {
        wfxPart_t* pt;
        vec3_t p;

        VectorMA(start, 20.0f + 110.0f * WFX_Rand(&seed), dir, p);
        p[0] += WFX_CRand(&seed) * 12.0f;
        p[1] += WFX_CRand(&seed) * 12.0f;
        p[2] += WFX_CRand(&seed) * 12.0f;
        VectorScale(dir, 30.0f + 30.0f * WFX_Rand(&seed), v);
        v[2] += WFX_CRand(&seed) * 6.0f;
        pt = WFX_Part(PK_MOTE, p, v, 260 + (int)(200 * WFX_Rand(&seed)));
        pt->drag = 2.5f;
        pt->size0 = 0.6f + 0.6f * WFX_Rand(&seed);
        pt->size1 = pt->size0;
        pt->alpha = own ? 0.35f : 0.7f;
    }
}

/*
From CG_Bullet: every few rounds of the machineguns a tracer flies from the
muzzle to where the bullet hit.  Which rounds is a hash of the shooter, the
snapshot and the hit point: the same on every playback.
*/
void CG_WeaponFxBullet(int source, const vec3_t end) {
    centity_t* cent;
    wfxEnt_t* e;
    wfxPart_t* pt;
    vec3_t start, dir;
    unsigned seed;
    float dist, chance;
    int weapon;

    WFX_Register();
    if (!WFX_On(&cg_bulletFx) || source < 0 || source >= MAX_CLIENTS) {
        return;
    }
    if (source == cg.predictedPlayerState.clientNum) {
        weapon = cg.predictedPlayerState.weapon;
    } else {
        cent = &cg_entities[source];
        weapon = cent->currentState.weapon;
    }
    chance = weapon == WP_HMG ? 0.34f : weapon == WP_CHAINGUN ? 0.22f : weapon == WP_MACHINEGUN ? 0.25f : 0.0f;
    seed = WFX_Hash(source, (unsigned)WFX_EventTime(), WFX_HashPos(end));
    if (WFX_Rand(&seed) >= chance) {
        return;
    }
    e = &wfxEnts[source];
    if (e->muzzleTime && cg.time - e->muzzleTime < 120 && cg.time >= e->muzzleTime) {
        VectorCopy(e->muzzle, start);
    } else {
        cent = &cg_entities[source];
        VectorCopy(cent->lerpOrigin, start);
        start[2] += DEFAULT_VIEWHEIGHT - 6.0f;
    }
    VectorSubtract(end, start, dir);
    dist = VectorNormalize(dir);
    if (dist < 64.0f) {
        return;
    }
    VectorScale(dir, 7000.0f, dir);
    pt = WFX_Part(PK_TRACER, start, dir, (int)(dist / 7.0f));
    pt->len = 70.0f + 40.0f * WFX_Rand(&seed);
    pt->size0 = weapon == WP_HMG ? 1.9f : 1.4f;
    pt->alpha = 0.9f;
}

/* From CG_AddFragment: hot brass and shells glow and cool. */
void CG_WeaponFxFragment(const localEntity_t* le) {
    vec3_t rgb;
    float h, k;
    int age;
    qboolean shell;

    if (le->leBounceSoundType != LEBS_BRASS) {
        return;
    }
    shell = (qboolean)(le->refEntity.hModel == cgs.media.shotgunBrassModel);
    WFX_Register();
    if (shell ? !WFX_On(&cg_shotgunFx) : !WFX_On(&cg_bulletFx)) {
        return;
    }
    age = cg.time - le->startTime;
    if (age < 0) {
        return;
    }
    h = exp(-age / (shell ? 1500.0f : 900.0f));
    if (h < 0.04f) {
        return;
    }
    k = shell ? 0.9f : 0.6f;
    WFX_HeatColor(h * k, rgb);
    WFX_EntGlowModel(&le->refEntity, rgb, 0.0f);
    VectorScale(rgb, 0.6f, rgb);
    WFX_Sprite(WS_GLOW, le->refEntity.origin, 2.0f + 2.5f * h, 0, rgb, 1.0f);
}

/* ----------------------------------------------------------------------- */
/* Frame                                                                    */

static struct {
    char what[16];
    int count;
    int until;
    int next;
} wfxTest;

static void WFX_RunTest(void);
static int QDECL WFX_CompareFloats(const void* a, const void* b);

/*
Once per frame, after the view weapon: draws what is in flight and sends
the batches.
*/
void CG_WeaponFxFrame(void) {
    double t0 = 0;
    int i;

    WFX_Register();
    if (cg.time < wfxLastTime - 1 || (cg.snap && cg.snap->serverTime < wfxLastServerTime - 1000)) {
        // A seek back in a demo, or a restart: nothing that was born later
        // may stay.
        WFX_ResetAll();
    }
    wfxLastTime = cg.time;
    wfxLastServerTime = cg.snap ? cg.snap->serverTime : 0;

    if (cg_weaponFxProfile.integer) {
        t0 = WFX_Clock();
    }
    if (wfxTest.until > cg.time) {
        WFX_RunTest();
    }
    WFX_UpdateCrackles();
    WFX_DrawParts();
    WFX_DrawArcs();
    for (i = 0; i < WFX_MAX_DOMES; i++) {
        if (wfxDomes[i].t0) {
            if (cg.time < wfxDomes[i].t0 || cg.time - wfxDomes[i].t0 >= WFX_DOME_TIME) {
                if (cg.time - wfxDomes[i].t0 >= WFX_DOME_TIME) {
                    wfxDomes[i].t0 = 0;
                }
                continue;
            }
            WFX_DrawDome(&wfxDomes[i]);
            // cg_lightFx has its own BFG light: one is enough (FX-55)
            if (WFX_High() && !wfxABHide && !CG_LightFxLightsImpact(WP_BFG)) {
                float f = (cg.time - wfxDomes[i].t0) / (float)WFX_DOME_TIME;

                trap_R_AddLightToScene(wfxDomes[i].origin, 260.0f * (1.0f - f), 0.3f * (1.0f - f), 1.0f * (1.0f - f),
                                       0.4f * (1.0f - f));
            }
        }
    }
    WFX_DrawScorches();
    WFX_DrawCones();
    WFX_DrawNails();
    CG_ImpactDebrisDraw(); // FX-41: in the same batch
    WFX_FlushQuads();

    if (cg_weaponFxProfile.integer) {
        double now = WFX_Clock();

        if (wfxLastClock > 0.0 && wfxNumFrameMs < WFX_FRAME_SAMPLES) {
            wfxFrameMs[wfxNumFrameMs++] = (float)((now - wfxLastClock) / 1000.0);
        }
        if (wfxLastClock > 0.0 && cg_weaponFxProfile.integer == 2) {
            int b = wfxABPrevHide ? 1 : 0;

            if (wfxABNum[b] < WFX_FRAME_SAMPLES / 2) {
                wfxABMs[b][wfxABNum[b]++] = (float)((now - wfxLastClock) / 1000.0);
            }
        }
        wfxLastClock = now;
        wfxProf.cpuUs += now - t0;
        wfxProf.frames++;
        wfxProf.traces += wfxFrameTraces;
        wfxProf.ents += wfxFrameEnts;
        if (wfxFrameEnts > wfxProf.maxEnts) {
            wfxProf.maxEnts = wfxFrameEnts;
        }
    }
    wfxFrameTraces = 0;
    wfxFrameEnts = 0;
    // The A/B state of the next frame (its weapon hooks run before this).
    wfxABPrevHide = wfxABHide;
    wfxABFrame++;
    wfxABHide = (qboolean)(cg_weaponFxProfile.integer == 2 && ((wfxABFrame / WFX_AB_BLOCK) & 1));
}

/* Average, 99th percentile and worst 1 % average of n frame times. */
static void WFX_FrameStats(const float* ms, int n, float* avg, float* p99, float* worst) {
    static float sorted[WFX_FRAME_SAMPLES];
    double sum = 0.0, w = 0.0;
    int i, nw = n / 100 > 0 ? n / 100 : 1;

    memcpy(sorted, ms, n * sizeof(float));
    qsort(sorted, n, sizeof(float), WFX_CompareFloats);
    for (i = 0; i < n; i++) {
        sum += sorted[i];
    }
    for (i = n - nw; i < n; i++) {
        w += sorted[i];
    }
    *avg = (float)(sum / n);
    *p99 = sorted[(int)(n * 0.99f)];
    *worst = (float)(w / nw);
}

static int QDECL WFX_CompareFloats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;

    return x < y ? -1 : (x > y ? 1 : 0);
}

/*
weaponFxProfile [reset]: what the effects cost on the CPU and drew, and the
frame times seen meanwhile (average, median, 99th percentile and the
average of the worst 1 %).  reset starts over.
*/
void CG_WeaponFxProfile_f(void) {
    int f = wfxProf.frames ? wfxProf.frames : 1;

    if (wfxNumFrameMs > 10) {
        static float sorted[WFX_FRAME_SAMPLES];
        double sum = 0.0, worst = 0.0;
        int i, n = wfxNumFrameMs, nw = n / 100 > 0 ? n / 100 : 1;

        memcpy(sorted, wfxFrameMs, n * sizeof(float));
        qsort(sorted, n, sizeof(float), WFX_CompareFloats);
        for (i = 0; i < n; i++) {
            sum += sorted[i];
        }
        for (i = n - nw; i < n; i++) {
            worst += sorted[i];
        }
        CG_Printf("weaponfx frames: %d, avg %.3f ms, median %.3f ms, p99 %.3f ms, worst 1%% avg %.3f ms\n", n, sum / n,
                  sorted[n / 2], sorted[(int)(n * 0.99f)], worst / nw);
    }

    CG_Printf("weaponfx: %d frames, cpu %.3f ms/frame, %.1f particles (max %d), %.1f quads (max %d), "
              "%.1f refents (max %d), %.1f traces/frame\n",
              wfxProf.frames, wfxProf.cpuUs / 1000.0 / f, (float)wfxProf.parts / f, wfxProf.maxParts,
              (float)wfxProf.quads / f, wfxProf.maxQuads, (float)wfxProf.ents / f, wfxProf.maxEnts,
              (float)wfxProf.traces / f);
    if (wfxABNum[0] > 10 && wfxABNum[1] > 10) {
        float a[3], b[3];

        WFX_FrameStats(wfxABMs[0], wfxABNum[0], &a[0], &a[1], &a[2]);
        WFX_FrameStats(wfxABMs[1], wfxABNum[1], &b[0], &b[1], &b[2]);
        CG_Printf("weaponfx A/B: drawn %d frames avg %.3f p99 %.3f worst 1%% %.3f ms; hidden %d frames avg %.3f p99 %.3f "
                  "worst 1%% %.3f ms; cost avg %.3f p99 %.3f ms\n",
                  wfxABNum[0], a[0], a[1], a[2], wfxABNum[1], b[0], b[1], b[2], a[0] - b[0], a[1] - b[1]);
    }
    if (trap_Argc() > 1 && !Q_stricmp(CG_Argv(1), "reset")) {
        memset(&wfxProf, 0, sizeof(wfxProf));
        wfxABNum[0] = wfxABNum[1] = 0;
        wfxNumFrameMs = 0;
        wfxLastClock = 0.0;
    }
}

/*
weaponFxTest <bfg|grind|nail|grenade|shotgun|tracer> [count] [seconds]

Spawns count of the effect on what the view looks at (spread round it), and
again every 400 ms until seconds have passed: for stills and for stress
measurements.  Needs a demo or sv_cheats 1.
*/
void CG_WeaponFxTest_f(void) {
    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("weaponFxTest needs a demo or sv_cheats 1\n");
        return;
    }
    if (trap_Argc() < 2) {
        CG_Printf("usage: weaponFxTest <bfg|grind|nail|grenade|shotgun|tracer> [count] [seconds]\n");
        return;
    }
    Q_strncpyz(wfxTest.what, CG_Argv(1), sizeof(wfxTest.what));
    wfxTest.count = trap_Argc() > 2 ? atoi(CG_Argv(2)) : 1;
    if (wfxTest.count < 1) {
        wfxTest.count = 1;
    }
    if (wfxTest.count > 32) {
        wfxTest.count = 32;
    }
    wfxTest.until = cg.time + 1 + (trap_Argc() > 3 ? (int)(atof(CG_Argv(3)) * 1000.0f) : 0);
    wfxTest.next = cg.time;
}

static void WFX_RunTest(void) {
    vec3_t fwd, end, d;
    trace_t tr;
    unsigned seed;
    int i;

    if (cg.time < wfxTest.next) {
        return;
    }
    wfxTest.next = cg.time + 400;
    seed = WFX_Hash((unsigned)cg.time, 0x7E57u, 0);
    for (i = 0; i < wfxTest.count; i++) {
        VectorCopy(cg.refdef.viewaxis[0], fwd);
        if (i > 0) {
            VectorMA(fwd, WFX_CRand(&seed) * 0.35f, cg.refdef.viewaxis[1], fwd);
            VectorMA(fwd, WFX_CRand(&seed) * 0.2f, cg.refdef.viewaxis[2], fwd);
            VectorNormalize(fwd);
        }
        VectorMA(cg.refdef.vieworg, 2000.0f, fwd, end);
        CG_Trace(&tr, cg.refdef.vieworg, NULL, NULL, end, cg.predictedPlayerState.clientNum, MASK_SOLID);
        if (!Q_stricmp(wfxTest.what, "bfg")) {
            int old = cg_bfgFx.integer;

            cg_bfgFx.integer = 1;
            CG_WeaponFxImpact(WP_BFG, tr.endpos, tr.plane.normal, IMPACTSOUND_DEFAULT);
            cg_bfgFx.integer = old;
        } else if (!Q_stricmp(wfxTest.what, "grind")) {
            VectorMA(tr.plane.normal, -0.6f, fwd, d);
            d[2] += 0.25f;
            VectorNormalize(d);
            WFX_Sparks(cg_gauntletStyle.integer == 2 ? PK_SPARK_BLUE : PK_SPARK, tr.endpos, d, WFX_Count(7), 400.0f,
                       0.75f, 520, seed + i, qtrue);
        } else if (!Q_stricmp(wfxTest.what, "nail")) {
            int old = cg_nailFx.integer;

            cg_nailFx.integer = 1;
            CG_WeaponFxImpact(WP_NAILGUN, tr.endpos, tr.plane.normal, IMPACTSOUND_DEFAULT);
            cg_nailFx.integer = old;
        } else if (!Q_stricmp(wfxTest.what, "grenade")) {
            VectorMA(tr.endpos, 4.0f, tr.plane.normal, end);
            WFX_Sparks(PK_SPARK, end, tr.plane.normal, WFX_Count(8), 260.0f, 0.85f, 480, seed + i, qtrue);
        } else if (!Q_stricmp(wfxTest.what, "shotgun")) {
            int old = cg_shotgunFx.integer;

            cg_shotgunFx.integer = 1;
            CG_WeaponFxImpact(WP_SHOTGUN, tr.endpos, tr.plane.normal, (i & 1) ? IMPACTSOUND_METAL : IMPACTSOUND_DEFAULT);
            cg_shotgunFx.integer = old;
        } else if (!Q_stricmp(wfxTest.what, "tracer")) {
            wfxPart_t* pt;

            VectorMA(cg.refdef.vieworg, 24.0f, cg.refdef.viewaxis[0], end);
            VectorMA(end, -8.0f, cg.refdef.viewaxis[2], end);
            VectorSubtract(tr.endpos, end, d);
            VectorNormalize(d);
            VectorScale(d, 7000.0f, d);
            pt = WFX_Part(PK_TRACER, end, d, (int)(Distance(end, tr.endpos) / 7.0f));
            pt->len = 90.0f;
            pt->size0 = 1.5f;
            pt->alpha = 0.9f;
        }
    }
}

/* ----------------------------------------------------------------------- */
/* The batch, for the impact debris (cg_impactdebris.c, FX-41)              */

static const byte wfxTileShader[WFXT_NUM] = {
    WS_GLOW, WS_STREAK, WS_PUFF, WS_CHIP0, WS_CHIP1, WS_CHIP2, WS_CHIP3, WS_SPLINTER,
};

/* A camera facing square of tile; blended tiles take rgb premultiplied by alpha. */
void CG_WfxSprite(int tile, const vec3_t p, float radius, float rot, const vec3_t rgb, float alpha) {
    if (tile >= 0 && tile < WFXT_NUM) {
        WFX_Sprite(wfxTileShader[tile], p, radius, rot, rgb, alpha);
    }
}

/* A line from a to b facing the view (the streak runs along it). */
void CG_WfxLine(int tile, const vec3_t a, const vec3_t b, float width, const vec3_t rgb, float alpha) {
    if (tile >= 0 && tile < WFXT_NUM) {
        WFX_Line(wfxTileShader[tile], a, b, width, rgb, alpha);
    }
}

/* A quad centred on p with half axes ax (along s) and ay (along t). */
void CG_WfxQuadAxes(int tile, const vec3_t p, const vec3_t ax, const vec3_t ay, const vec3_t rgb, float alpha) {
    wfxQuad_t* q;

    if (tile < 0 || tile >= WFXT_NUM) {
        return;
    }
    q = WFX_Quad(wfxTileShader[tile], rgb, alpha);
    if (!q) {
        return;
    }
    VectorAdd(p, ax, q->v[0].xyz);
    VectorSubtract(q->v[0].xyz, ay, q->v[0].xyz);
    VectorSubtract(p, ax, q->v[1].xyz);
    VectorSubtract(q->v[1].xyz, ay, q->v[1].xyz);
    VectorSubtract(p, ax, q->v[2].xyz);
    VectorAdd(q->v[2].xyz, ay, q->v[2].xyz);
    VectorAdd(p, ax, q->v[3].xyz);
    VectorAdd(q->v[3].xyz, ay, q->v[3].xyz);
}

unsigned CG_WfxHash(unsigned a, unsigned b, unsigned c) {
    return WFX_Hash(a, b, c);
}

/* cg_weaponFxProfile 2: this frame's batch is measured hidden (A/B). */
qboolean CG_WfxHiddenFrame(void) {
    return wfxABHide;
}

void CG_WeaponFxInit(void) {
    int i;

    WFX_Register();
    for (i = 0; i < WS_NUM; i++) {
        wfxShaders[i] = trap_R_RegisterShader(wfxShaderNames[i]);
    }
    WFX_ResetAll();
    memset(&wfxProf, 0, sizeof(wfxProf));
    wfxLastTime = 0;
    wfxLastServerTime = 0;
}

/* At the end of a demo (or any shutdown) the profile, if it was on. */
void CG_WeaponFxShutdown(void) {
    if (wfxRegistered && cg_weaponFxProfile.integer && wfxProf.frames) {
        CG_WeaponFxProfile_f();
    }
}
