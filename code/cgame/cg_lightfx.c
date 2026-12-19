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

// Coloured, equalised dynamic light (cg_lightFx).
//
// Explosions: each weapon has its own light with a short, hot flash and a
// smooth fade that cools in colour (white-hot -> orange -> ember for rockets,
// cyan for plasma, the shooter's colour for rails, green for the BFG).  The
// stock explosion light (a flat colour held for half the explosion, then cut
// linearly) is switched off while this one runs, so they never stack.
//
// Players: a faint emissive light just above each visible player, in the
// colour the viewer sees them in (the forced enemy outline colour when
// cg_enemyOutline is on, otherwise their forced/team/rail colour).  It can
// stay on, or only pulse when they fire or take damage.
//
// Everything is timed by cg.time, so it follows timescale, pauses and slow
// motion in demos.  The light goes to the renderer as ordinary dynamic lights
// (trap_R_AddLightToScene): with r_hdr on the colour may go above 1, so the
// flash reads as a peak and the tone mapper rolls it off instead of clipping;
// without r_hdr each colour is scaled down to fit, keeping its hue.
//
// Rail beams (cg_lightFxRailBeam): a row of point lights along the beam in
// the shooter's rail colour, bright when it fires and fading with the beam
// over cg_railTrailTime, or with the spiral's rings (cg_railStyle 2), which
// last longer the farther they are from the muzzle.
//
// Lights in open space (cg_lightFxClamp, FX-34c, FX-41b): the light of an
// impact (14 units off the surface it hit), of a flying missile and of the
// embers of an impact's debris (FX-41, walked from the hottest ember) can end
// up inside a brush or behind a thin wall (a corner, a step against a pillar, a bolt
// interpolated across a bounce).  A light there lights the wrong side of the
// wall and, with the dynamic-light shadow maps, shadows from inside solid.
// Each is walked from a point known to be open to where it wants to be with
// one CG_Trace; if the path is clear it is not touched at all, otherwise it
// stops just short of what the path hit.  cg_lightFxClamp 1 (the default)
// moves only the lights that were inside a brush, 2 also those that were in
// open space but past a wall; cg_lightFxDebug counts them (1 per frame, 2 per
// light, 3 also lists every light sent to the renderer, 4 also draws a red dot
// where a light was and a green one where it went).
//
// cg_lightFx 0 (the default) leaves every light exactly as stock.

#include "cg_local.h"

#define LFX_MAX_LIGHTS 64

typedef struct {
    float radius;    // full radius of the body of the light
    float core;      // radius of the hot core light near the blast
    int life;        // ms, before cg_lightFxDuration
    float flashMs;   // decay constant of the hot flash
    float flash;     // flash level over the body
    float body;      // body level
    vec3_t hot;      // flash colour
    vec3_t mid;      // body colour at the start
    vec3_t cool;     // body colour at the end
} lfxProfile_t;

typedef struct {
    qboolean active;
    vec3_t origin;
    int startTime;
    float scale; // per-type cvar product, taken at spawn
    qboolean hold; // lightfxtest: loop forever
    int still;     // lightfxclamp place: held at this age (ms), 0 = not
    int age;       // this frame
    float life;    // this frame, after cg_lightFxDuration
    lfxProfile_t p;
} lfxLight_t;

typedef struct {
    vec3_t origin;
    vec3_t color;
    float level;
    float dist;
} lfxHalo_t;

// A light ready for the renderer, ranked against the others of the frame.
typedef struct {
    vec3_t origin;
    vec3_t color;
    float radius;
    float score;
} lfxOut_t;

/*
A rail beam's light.  Dynamic lights are points, so the beam is a row of them
at fixed places along it, close enough that their pools merge into an even
band on the walls and floor beside it.  The places are set when it fires and
never move, so nothing swims; the frame's ranking takes the ones nearest the
view first when the budget is short.
*/
#define LFX_MAX_BEAMS 16
#define LFX_BEAM_SAMPLES 8      // most lights for one beam
#define LFX_BEAM_SPACING 224.0f // target distance between them

typedef struct {
    qboolean active;
    qboolean hold; // lightfxtest: loop forever
    int startTime;
    float life;  // ms: the beam's visible life (its core)
    float ringNear, ringFar; // ms: life of the spiral's rings at the muzzle and at the end, 0 without them
    float scale; // lightfxtest level (live beams follow cg_lightFxRailBeam)
    vec3_t start, dir;
    float length;
    int numSamples;
    float radius;
    vec3_t color; // rail colour, brightest channel 1
    vec3_t hot;   // the colour of its first flash
} lfxBeam_t;

#define LFX_MAX_OUT (LFX_MAX_LIGHTS * 2 + MAX_CLIENTS + LFX_MAX_BEAMS * LFX_BEAM_SAMPLES + 64)

static lfxLight_t lfx_lights[LFX_MAX_LIGHTS];
static lfxBeam_t lfx_beams[LFX_MAX_BEAMS];
static float lfx_cut;      // score of the budget's edge, eased (CG_LightFxFlush)
static int lfx_cutTime;
static int lfx_cutReal;    // trap_Milliseconds of the last ease
static lfxHalo_t lfx_halos[MAX_CLIENTS];
static lfxOut_t lfx_out[LFX_MAX_OUT];
static int lfx_numOut;
static int lfx_numHalos;
static int lfx_haloFrame = -1;

static vmCvar_t cg_lightFx;
static vmCvar_t cg_lightFxIntensity;
static vmCvar_t cg_lightFxExplosion;
static vmCvar_t cg_lightFxRocket;
static vmCvar_t cg_lightFxGrenade;
static vmCvar_t cg_lightFxPlasma;
static vmCvar_t cg_lightFxRail;
static vmCvar_t cg_lightFxBFG;
static vmCvar_t cg_lightFxDuration;
static vmCvar_t cg_lightFxHdr;
static vmCvar_t cg_lightFxPlayer;
static vmCvar_t cg_lightFxPlayerMode;
static vmCvar_t cg_lightFxPlayerMax;
static vmCvar_t cg_lightFxPlayerRadius;
static vmCvar_t cg_lightFxMax;
static vmCvar_t cg_lightFxMuzzle;
static vmCvar_t cg_lightFxMissile;
static vmCvar_t cg_lightFxRailBeam;
static vmCvar_t cg_lightFxClamp;
static vmCvar_t cg_lightFxDebug;
static vmCvar_t cg_lightFxPeak;
static qboolean lfx_registered;
static int lfx_updateFrame = -1;
static qboolean lfx_hdr;

// Frame timing for lightfxstats.
static int lfx_lastMs;
static float lfx_frameMs;
static unsigned short lfx_frames[512]; // real frame times in 0.1 ms
static int lfx_numFrames;
static int lfx_lastCount;

/*
Profiles.  Colours of the body are around 1 so cg_lightFxIntensity 1 sits
near the stock brightness; the flash adds a short peak on top of it.
*/
static const lfxProfile_t lfx_rocket = {
    330.0f, 150.0f, 1000, 70.0f, 1.6f, 0.8f,
    {1.0f, 0.90f, 0.72f}, {1.0f, 0.50f, 0.17f}, {0.75f, 0.20f, 0.05f}};
static const lfxProfile_t lfx_grenade = {
    320.0f, 150.0f, 900, 70.0f, 1.5f, 0.8f,
    {1.0f, 0.92f, 0.70f}, {1.0f, 0.58f, 0.22f}, {0.75f, 0.24f, 0.06f}};
static const lfxProfile_t lfx_plasma = {
    150.0f, 70.0f, 320, 45.0f, 1.2f, 0.85f,
    {0.75f, 0.92f, 1.0f}, {0.24f, 0.62f, 1.0f}, {0.12f, 0.30f, 0.85f}};
static const lfxProfile_t lfx_rail = {
    180.0f, 80.0f, 420, 50.0f, 1.3f, 0.85f,
    {1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f}, {0.6f, 0.6f, 0.6f}};
static const lfxProfile_t lfx_bfg = {
    420.0f, 190.0f, 1000, 90.0f, 1.5f, 1.0f,
    {0.85f, 1.0f, 0.85f}, {0.30f, 1.0f, 0.36f}, {0.10f, 0.60f, 0.16f}};

static void CG_LightFxUpdateCvars(void) {
    if (lfx_updateFrame == cg.clientFrame && lfx_registered) {
        return;
    }
    if (!lfx_registered) {
        trap_Cvar_Register(&cg_lightFx, "cg_lightFx", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxIntensity, "cg_lightFxIntensity", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxExplosion, "cg_lightFxExplosion", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxRocket, "cg_lightFxRocket", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxGrenade, "cg_lightFxGrenade", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxPlasma, "cg_lightFxPlasma", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxRail, "cg_lightFxRail", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxBFG, "cg_lightFxBFG", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxDuration, "cg_lightFxDuration", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxHdr, "cg_lightFxHdr", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxPlayer, "cg_lightFxPlayer", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxPlayerMode, "cg_lightFxPlayerMode", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxPlayerMax, "cg_lightFxPlayerMax", "8", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxPlayerRadius, "cg_lightFxPlayerRadius", "120", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxMax, "cg_lightFxMax", "16", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxMuzzle, "cg_lightFxMuzzle", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxMissile, "cg_lightFxMissile", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxRailBeam, "cg_lightFxRailBeam", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxClamp, "cg_lightFxClamp", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_lightFxDebug, "cg_lightFxDebug", "0", 0);
        trap_Cvar_Register(&cg_lightFxPeak, "cg_lightFxPeak", "1.6", CVAR_ARCHIVE);
        lfx_registered = qtrue;
    }
    trap_Cvar_Update(&cg_lightFx);
    trap_Cvar_Update(&cg_lightFxIntensity);
    trap_Cvar_Update(&cg_lightFxExplosion);
    trap_Cvar_Update(&cg_lightFxRocket);
    trap_Cvar_Update(&cg_lightFxGrenade);
    trap_Cvar_Update(&cg_lightFxPlasma);
    trap_Cvar_Update(&cg_lightFxRail);
    trap_Cvar_Update(&cg_lightFxBFG);
    trap_Cvar_Update(&cg_lightFxDuration);
    trap_Cvar_Update(&cg_lightFxHdr);
    trap_Cvar_Update(&cg_lightFxPlayer);
    trap_Cvar_Update(&cg_lightFxPlayerMode);
    trap_Cvar_Update(&cg_lightFxPlayerMax);
    trap_Cvar_Update(&cg_lightFxPlayerRadius);
    trap_Cvar_Update(&cg_lightFxMax);
    trap_Cvar_Update(&cg_lightFxMuzzle);
    trap_Cvar_Update(&cg_lightFxMissile);
    trap_Cvar_Update(&cg_lightFxRailBeam);
    trap_Cvar_Update(&cg_lightFxClamp);
    trap_Cvar_Update(&cg_lightFxDebug);
    trap_Cvar_Update(&cg_lightFxPeak);
    // Peaks above 1 only make sense on a float framebuffer.
    lfx_hdr = cg_lightFxHdr.integer && trap_Cvar_VariableValue("r_hdr") != 0.0f;
    {
        char renderer[16];
        trap_Cvar_VariableStringBuffer("cl_renderer", renderer, sizeof(renderer));
        if (Q_stricmp(renderer, "opengl2")) {
            lfx_hdr = qfalse;
        }
    }
    lfx_updateFrame = cg.clientFrame;
}

static qboolean CG_LightFxOn(void) {
    CG_LightFxUpdateCvars();
    return cg_lightFx.integer && cg_lightFxIntensity.value > 0.0f && r_dynamicLight.integer != 2;
}

/*
Whether a sphere can touch what this frame's view shows: the four side
planes of the view frustum (cg.refdef).  A map with portal or mirror
surfaces also draws other views, so there everything counts as seen.
Used by the lights (CG_LightFxEmit, the lava lights): a light that reaches
nothing on screen lights nothing and takes no place in the budget.
*/
qboolean CG_SphereInView(const vec3_t origin, float radius) {
    static int frame = -1, numPlanes;
    static vec3_t normal[4], org, axis0;
    static float dist[4], fovX, fovY;
    int i;

    if (frame != cg.clientFrame || !VectorCompare(org, cg.refdef.vieworg) ||
        !VectorCompare(axis0, cg.refdef.viewaxis[0]) || fovX != cg.refdef.fov_x || fovY != cg.refdef.fov_y) {
        float xs, xc, ys, yc;

        frame = cg.clientFrame;
        VectorCopy(cg.refdef.vieworg, org);
        VectorCopy(cg.refdef.viewaxis[0], axis0);
        fovX = cg.refdef.fov_x;
        fovY = cg.refdef.fov_y;
        numPlanes = 4;
        if (cg.snap) {
            for (i = 0; i < cg.snap->numEntities; i++) {
                if (cg.snap->entities[i].eType == ET_PORTAL) {
                    numPlanes = 0;
                    break;
                }
            }
        }
        if (fovX <= 0.0f || fovX >= 179.0f || fovY <= 0.0f || fovY >= 179.0f) {
            numPlanes = 0;
        }
        xs = (float)sin(DEG2RAD(fovX * 0.5f));
        xc = (float)cos(DEG2RAD(fovX * 0.5f));
        ys = (float)sin(DEG2RAD(fovY * 0.5f));
        yc = (float)cos(DEG2RAD(fovY * 0.5f));
        for (i = 0; i < 4; i++) {
            const float* side = cg.refdef.viewaxis[i < 2 ? 1 : 2];
            float s = i < 2 ? xs : ys, c = i < 2 ? xc : yc;

            VectorScale(cg.refdef.viewaxis[0], s, normal[i]);
            VectorMA(normal[i], (i & 1) ? -c : c, side, normal[i]);
            dist[i] = DotProduct(org, normal[i]);
        }
    }
    for (i = 0; i < numPlanes; i++) {
        if (DotProduct(origin, normal[i]) - dist[i] < -(radius + 8.0f)) {
            return qfalse;
        }
    }
    return qtrue;
}

/*
Queues one light for this frame.  rank weighs it against the others: the
renderer takes MAX_DLIGHTS in all (stock lights included), so the lights that
matter most to this view go first and the rest are left out.
*/
static void CG_LightFxEmit(const vec3_t origin, float radius, vec3_t color, float rank) {
    lfxOut_t* o;
    float m, d;

    if (radius <= 1.0f) {
        return;
    }
    m = color[0];
    if (color[1] > m) {
        m = color[1];
    }
    if (color[2] > m) {
        m = color[2];
    }
    if (m <= 0.002f) {
        return;
    }
    if (lfx_numOut >= LFX_MAX_OUT) {
        return;
    }
    if (!CG_SphereInView(origin, radius)) {
        return;  // lights nothing on screen: no budget place, no pass
    }
    if (!lfx_hdr && m > 1.0f) {
        VectorScale(color, 1.0f / m, color);
        m = 1.0f;
    } else if (m > 8.0f) {
        VectorScale(color, 8.0f / m, color);
        m = 8.0f;
    }
    o = &lfx_out[lfx_numOut++];
    VectorCopy(origin, o->origin);
    VectorCopy(color, o->color);
    o->radius = radius;
    // Full while the view is inside it, then falling off with distance.
    d = Distance(origin, cg.refdef.vieworg) - radius;
    o->score = rank * m * radius / (radius + (d > 0.0f ? d : 0.0f));
}

/*
A light of a shot, an impact or a beam: left out where cg_occludedFx culls
the lights of what the viewer cannot see (not the map's own: lava).
*/
static void CG_LightFxEmitSource(const vec3_t origin, float radius, vec3_t color, float rank) {
    if (!CG_SphereInView(origin, radius) || CG_LightOccluded(origin)) {
        return;
    }
    CG_LightFxEmit(origin, radius, color, rank);
}

static int QDECL CG_LightFxOutCmp(const void* a, const void* b) {
    float d = ((const lfxOut_t*)b)->score - ((const lfxOut_t*)a)->score;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

/*
Sends the best cg_lightFxMax lights of the frame.  A hard cut would pop: a
light that slips under the edge goes from full to nothing in one frame, and
two of about the same weight can swap every frame.  So the lights near the
edge fade with how far they are above it (a soft knee), which reaches zero
just where a light leaves, and the edge itself rises at once but falls back
slowly when lights go, so the ones that were held down brighten smoothly.
It falls back in game time, or in real time while the game time stands
still (a paused or frozen demo), so a still settles instead of keeping the
fade of the moment it stopped.

The knee is LFX_KNEE times the edge wide, but never reaches above the light
LFX_KNEE_SLOTS places over the edge: when many lights weigh about the same
(two rail beams side by side, rocket spam) a knee by ratio alone would dim
nearly all of them; this way the top of the budget always stays full and
only its last few places fade.
*/
#define LFX_KNEE 0.6f       // lights 1.6 times the edge and above are full
#define LFX_KNEE_SLOTS 4    // at most the last 4 places of the budget fade
#define LFX_CUT_EASE 150.0f // ms

static void CG_LightFxFlush(void) {
    int i, n, max, dt, slots, real;
    float target, knee;

    n = lfx_numOut;
    max = cg_lightFxMax.integer > 0 ? cg_lightFxMax.integer : 0;
    if (n > 1) {
        qsort(lfx_out, n, sizeof(lfx_out[0]), CG_LightFxOutCmp);
    }
    target = n > max ? lfx_out[max].score : 0.0f;
    dt = cg.time - lfx_cutTime;
    lfx_cutTime = cg.time;
    real = trap_Milliseconds();
    if (dt == 0) {
        dt = MIN(real - lfx_cutReal, 1000);
    }
    lfx_cutReal = real;
    if (target >= lfx_cut || dt < 0 || dt > 1000) {
        lfx_cut = target;
    } else if (dt > 0) {
        lfx_cut = target + (lfx_cut - target) * (float)exp(-dt / LFX_CUT_EASE);
    }
    if (n > max) {
        n = max;
    }
    knee = LFX_KNEE * lfx_cut;
    slots = max / 4 < LFX_KNEE_SLOTS ? max / 4 : LFX_KNEE_SLOTS;
    if (slots < 1) {
        slots = 1;
    }
    if (lfx_cut > 0.0f && n > slots) {
        // the light `slots` places above the edge is full
        float top = lfx_out[n - slots].score - lfx_cut;

        if (top < knee) {
            knee = top;
        }
    }
    for (i = 0; i < n; i++) {
        lfxOut_t* o = &lfx_out[i];
        float f;

        if (lfx_cut > 0.0f) {
            f = o->score - lfx_cut;
            if (f <= 0.0f) {
                continue;
            }
            if (f < knee) {
                f /= knee;
                f = f * f * (3.0f - 2.0f * f);
                VectorScale(o->color, f, o->color);
            }
        }
        if (cg_lightFxDebug.integer > 2) {
            CG_Printf("lightfx light %i: %.5f %.5f %.5f radius %.1f color %.3f %.3f %.3f\n", cg.time, o->origin[0],
                      o->origin[1], o->origin[2], o->radius, o->color[0], o->color[1], o->color[2]);
        }
        trap_R_AddLightToScene(o->origin, o->radius, o->color[0], o->color[1], o->color[2]);
    }
    lfx_lastCount = n;
    lfx_numOut = 0;
}

/*
Stock weapon colours are pure primaries (yellow 1 1 0, orange 1 0.75 0): a
quarter of white takes the synthetic edge off and keeps the hue.
*/
static void CG_LightFxSoften(const float* in, vec3_t out) {
    float m = in[0];
    int i;

    if (in[1] > m) {
        m = in[1];
    }
    if (in[2] > m) {
        m = in[2];
    }
    for (i = 0; i < 3; i++) {
        out[i] = m > 0.0f ? 0.75f * in[i] / m + 0.25f : 0.0f;
    }
}

/*
The light of a muzzle flash (stock: 300 units of the weapon's flash colour,
added from CG_AddPlayerWeapon for the MUZZLE_FLASH_TIME the flash model
shows, so it pops on and off; a red spike of a frame or two at full
strength in slow motion).  Here it rises over a few ms, holds while the
flash shows and then falls smoothly over LFX_MUZZLE_FALL, one per client.
The flash's light goes out at once instead of through the frame's ranking:
the view weapon is added after CG_AddLightFx.
*/
#define LFX_MUZZLE_RISE 16.0f // ms from 30% to full
#define LFX_MUZZLE_FALL 90.0f // ms from where the flash ends to nothing
#define LFX_MUZZLE_GAP 100    // ms without a call: the state is stale (not drawn, a seek)

typedef struct {
    qboolean active; // lit, or fading
    qboolean on;     // the flash showed at the last call
    int lastCall;    // cg.time of the last call
    int onSince;     // cg.time the flash began
    int offTime;     // cg.time of the last frame it showed
    float floor;     // a new flash over a fading one starts from its level
    float level;     // at the last call
    float radius;    // taken while it shows
    vec3_t color;    // the weapon's flash colour, taken while it shows
} lfxMuzzle_t;

static lfxMuzzle_t lfx_muzzles[MAX_CLIENTS];

/*
Whether a client's muzzle light is still fading after its flash: the
weapon code keeps calling CG_LightFxMuzzle while it does.
*/
qboolean CG_LightFxMuzzleLive(int clientNum) {
    const lfxMuzzle_t* m;
    int age;

    if (clientNum < 0 || clientNum >= MAX_CLIENTS || !CG_LightFxOn()) {
        return qfalse;
    }
    m = &lfx_muzzles[clientNum];
    if (!m->active || cg.time < m->lastCall || cg.time - m->lastCall > LFX_MUZZLE_GAP) {
        return qfalse;
    }
    if (m->on) {
        return qtrue;
    }
    age = cg.time - m->offTime;
    return (qboolean)(age >= 0 && age < LFX_MUZZLE_FALL);
}

/*
on: the flash shows this frame (stock adds its light only then); off, the
light fades, with the colour and radius it had then.  Returns qtrue when
the stock light is not wanted.
*/
qboolean CG_LightFxMuzzle(int clientNum, const vec3_t origin, float radius, const float* color, qboolean on) {
    lfxMuzzle_t* m;
    float level, u;
    vec3_t c;

    if (!CG_LightFxOn()) {
        return qfalse;
    }
    if (clientNum < 0 || clientNum >= MAX_CLIENTS) {
        return qfalse;
    }
    m = &lfx_muzzles[clientNum];
    if (cg_lightFxMuzzle.value <= 0.0f) {
        m->active = qfalse;
        return qtrue;
    }
    if (m->active && (cg.time < m->lastCall || cg.time - m->lastCall > LFX_MUZZLE_GAP)) {
        // a seek in a demo, or the weapon was not drawn for a while: a
        // flash that ended unseen must not leave the next one already lit
        m->active = qfalse;
    }
    if (on) {
        if (!m->active || !m->on) {
            m->floor = m->active ? m->level : 0.0f;
            m->onSince = cg.time;
        }
        m->active = qtrue;
        m->on = qtrue;
        VectorCopy(color, m->color);
        m->radius = radius;
        u = (cg.time - m->onSince) / LFX_MUZZLE_RISE;
        level = u >= 1.0f ? 1.0f : 0.3f + 0.7f * u;
        if (level < m->floor) {
            level = m->floor;
        }
    } else {
        if (!m->active) {
            return qtrue;
        }
        if (m->on) {
            m->on = qfalse;
            m->offTime = m->lastCall;
        }
        u = (cg.time - m->offTime) / LFX_MUZZLE_FALL;
        if (u >= 1.0f) {
            m->active = qfalse;
            return qtrue;
        }
        // m->level is still the level of the last frame it showed
        level = m->level * (1.0f - u) * (1.0f - u) * (1.0f + 2.0f * u);
    }
    m->lastCall = cg.time;
    if (on) {
        m->level = level;
    }
    if (level <= 0.0f) {
        return qtrue;
    }
    CG_LightFxSoften(m->color, c);
    // A short, hot flash: smaller and dimmer than stock, which floods a
    // wall next to the shooter with flat colour.
    VectorScale(c, 0.6f * cg_lightFxMuzzle.value * cg_lightFxIntensity.value * level, c);
    if (!lfx_hdr) {
        float mx = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : (c[1] > c[2] ? c[1] : c[2]);
        if (mx > 1.0f) {
            VectorScale(c, 1.0f / mx, c);
        }
    }
    if (CG_LightOccluded(origin)) {
        return qtrue; // cg_occludedFx: the flash of a hidden gun
    }
    trap_R_AddLightToScene(origin, m->radius * 0.8f * (0.7f + 0.3f * level), c[0], c[1], c[2]);
    return qtrue;
}

/*
FX-34c: keeping the lights of impacts and missiles in open space.

CG_LightFxClampPath walks `to` from `from`, a point known to be open, with one
point trace against MASK_SOLID.  A clear path leaves `to` exactly as it was
(bit for bit).  A path that hits something sets it LFX_CLAMP_MARGIN units short
of the hit, along the path, so it is a point the path reached through open
space.  The result tells which light that was:
 LFX_CLAMP_INSIDE  the light itself was inside a brush;
 LFX_CLAMP_BEHIND  the light was in open space, but past a wall the path hit
                   (a thin wall, a floor, a step against a pillar);
 LFX_CLAMP_STUCK   `from` itself is in solid: nothing is known and `to` is
                   left alone.
cg_lightFxClamp 1 applies the move to the first kind only, 2 to both.
*/
#define LFX_CLAMP_CLEAR 0
#define LFX_CLAMP_INSIDE 1
#define LFX_CLAMP_BEHIND 2
#define LFX_CLAMP_STUCK 3
#define LFX_CLAMP_MARGIN 2.0f // units short of the surface a path hit
#define LFX_CLAMP_SLACK 0.5f  // a path that ends this close behind its hit, in open space, is clear (grazing)

enum { LFX_KIND_IMPACT, LFX_KIND_MISSILE, LFX_KIND_DEBRIS, LFX_KINDS };
static const char* const lfx_kindName[LFX_KINDS] = {"impact", "missile", "ember"};

typedef struct {
    int checked;  // lights tested
    int inside;   // lights inside a brush
    int behind;   // lights in open space past a wall
    int stuck;    // lights whose starting point was in solid too: left as they were
    int applied;  // lights moved (cg_lightFxClamp: inside; 2: behind as well)
    int traces;
    int peakTraces; // most traces of one frame, both kinds together (kept in the impact totals)
    float disp;   // sum of the displacements of the lights moved
    float maxDisp;
} lfxClampStats_t;

static lfxClampStats_t lfx_clampFrame[LFX_KINDS]; // since the last CG_AddLightFx
static lfxClampStats_t lfx_clampTotal[LFX_KINDS]; // since lightfxstats reset

// cg_lightFxDebug 4: a dot where a light was (red) and where it went or would
// go (green), kept for LFX_MARK_MS, so a clamped light can be found on screen
#define LFX_MARKS 64
#define LFX_MARK_MS 1500
typedef struct {
    vec3_t origin;
    byte rgb[3];
    int time;
} lfxMark_t;
static lfxMark_t lfx_marks[LFX_MARKS];
static int lfx_numMarks;

static void CG_LightFxClampMark(const vec3_t origin, byte r, byte g, byte b) {
    lfxMark_t* m = &lfx_marks[lfx_numMarks++ % LFX_MARKS];

    VectorCopy(origin, m->origin);
    m->rgb[0] = r;
    m->rgb[1] = g;
    m->rgb[2] = b;
    m->time = cg.time;
}

/*
0: off.  1, 2: lights are moved as cg_lightFxClamp says.  3: cg_lightFxClamp is
0 but cg_lightFxDebug is on: lights are tested and counted and left where they
are (to see how often they would have moved).
*/
static int CG_LightFxClampMode(void) {
    if (cg_lightFxClamp.integer > 0) {
        return cg_lightFxClamp.integer > 1 ? 2 : 1;
    }
    return cg_lightFxDebug.integer > 0 ? 3 : 0;
}

static int CG_LightFxClampPath(const vec3_t from, vec3_t to, lfxClampStats_t* st) {
    trace_t tr;
    vec3_t dir;
    float len, hit;
    qboolean inSolid;

    CG_Trace(&tr, from, NULL, NULL, to, ENTITYNUM_NONE, MASK_SOLID);
    st->traces++;
    if (tr.startsolid || tr.allsolid) {
        return LFX_CLAMP_STUCK;
    }
    if (tr.fraction >= 1.0f) {
        return LFX_CLAMP_CLEAR;
    }
    VectorSubtract(to, from, dir);
    len = VectorNormalize(dir);
    inSolid = (CG_PointContents(to, ENTITYNUM_NONE) & CONTENTS_SOLID) != 0;
    // The end of the path sits right behind the surface the trace stopped at
    // (a missile's origin is a hair off the wall it exploded on): in open
    // space, so it stays.
    if (len * (1.0f - tr.fraction) <= LFX_CLAMP_SLACK && !inSolid) {
        return LFX_CLAMP_CLEAR;
    }
    hit = len * tr.fraction - LFX_CLAMP_MARGIN;
    VectorMA(from, hit > 0.0f ? hit : 0.0f, dir, to);
    return inSolid ? LFX_CLAMP_INSIDE : LFX_CLAMP_BEHIND;
}

/*
Counts one light and says whether `to` (the clamped place) is to be used.
*/
static qboolean CG_LightFxClampNote(int kind, int result, int mode, const vec3_t before, const vec3_t after) {
    lfxClampStats_t* st = &lfx_clampFrame[kind];
    qboolean apply;

    st->checked++;
    if (result == LFX_CLAMP_STUCK) {
        st->stuck++;
        return qfalse;
    }
    if (result == LFX_CLAMP_CLEAR) {
        return qfalse;
    }
    if (result == LFX_CLAMP_INSIDE) {
        st->inside++;
    } else {
        st->behind++;
    }
    apply = (qboolean)(mode == 2 || (mode == 1 && result == LFX_CLAMP_INSIDE));
    if (apply) {
        float d = Distance(before, after);

        st->applied++;
        st->disp += d;
        if (d > st->maxDisp) {
            st->maxDisp = d;
        }
    }
    if (cg_lightFxDebug.integer > 3) {
        CG_LightFxClampMark(before, 255, 40, 40);
        CG_LightFxClampMark(after, 40, 255, 40);
    }
    if (cg_lightFxDebug.integer > 1) {
        CG_Printf("lightfx clamp %s: time %i (%.1f %.1f %.1f) -> (%.1f %.1f %.1f), %.1f units, %s%s\n",
                  lfx_kindName[kind], cg.time, before[0], before[1], before[2],
                  after[0], after[1], after[2], Distance(before, after),
                  result == LFX_CLAMP_INSIDE ? "inside a brush" : "behind a wall", apply ? ", moved" : ", left");
    }
    return apply;
}

/*
Where the light of an impact wants to be, 14 units off the surface as before,
walked from a point a unit or two off the surface (known open).  At a corner
that point can be in solid too, so it tries closer ones, down to the impact
point itself.  `want` is the place after the walk when it moved; returns the
result of the walk (LFX_CLAMP_...).
*/
static int CG_LightFxImpactWalk(const vec3_t origin, const vec3_t dir, vec3_t want, lfxClampStats_t* st) {
    static const float starts[3] = {1.5f, 0.5f, 0.0f};
    vec3_t from, wanted;
    int i, r = LFX_CLAMP_STUCK;

    VectorMA(origin, 14.0f, dir, wanted);
    for (i = 0; i < 3; i++) {
        VectorMA(origin, starts[i], dir, from);
        VectorCopy(wanted, want);
        r = CG_LightFxClampPath(from, want, st);
        if (r != LFX_CLAMP_STUCK) {
            break;
        }
    }
    return r;
}

static void CG_LightFxImpactOrigin(const vec3_t origin, const vec3_t dir, vec3_t org) {
    vec3_t want;
    int mode, r;

    VectorMA(origin, 14.0f, dir, org); // lifted off the wall so the light falls on it instead of grazing
    mode = CG_LightFxClampMode();
    if (!mode) {
        return;
    }
    r = CG_LightFxImpactWalk(origin, dir, want, &lfx_clampFrame[LFX_KIND_IMPACT]);
    if (r != LFX_CLAMP_CLEAR && cg_lightFxDebug.integer > 1) {
        CG_Printf("lightfx clamp impact at (%.1f %.1f %.1f), normal (%.2f %.2f %.2f)%s\n", origin[0], origin[1],
                  origin[2], dir[0], dir[1], dir[2], r == LFX_CLAMP_STUCK ? ", no open start point" : "");
    }
    if (CG_LightFxClampNote(LFX_KIND_IMPACT, r, mode, org, want)) {
        VectorCopy(want, org);
    }
}

/*
The light of a flying missile: its origin, walked from where the missile was a
moment ago along its own trajectory (a point it reached through open space,
and no further back than where the trajectory began, so a shooter with a wall
behind them is never traced into).  A missile that exploded on a wall is drawn
for a frame or two more, extrapolated into the brush before the snapshot that
removes it arrives; a grenade can do the same across a bounce, or an
interpolated bolt across a corner.  This pulls the light back to the surface.
*/
#define LFX_CLAMP_BACK_MS 100 // how far back along the trajectory the path starts

static void CG_LightFxMissileOrigin(const trajectory_t* pos, vec3_t org) {
    static const float shrink[2] = {1.0f, 0.25f};
    vec3_t now, before, back, from, want;
    lfxClampStats_t* st;
    int mode, i, dt, r = LFX_CLAMP_STUCK;

    mode = CG_LightFxClampMode();
    if (!mode) {
        return;
    }
    dt = cg.time - pos->trTime;
    dt = dt < 0 ? 0 : (dt > LFX_CLAMP_BACK_MS ? LFX_CLAMP_BACK_MS : dt);
    BG_EvaluateTrajectory(pos, cg.time, now);
    BG_EvaluateTrajectory(pos, cg.time - dt, before);
    VectorSubtract(before, now, back); // where it was, relative to where it is
    if (VectorLengthSquared(back) < 1.0f) {
        VectorSet(back, 0.0f, 0.0f, 8.0f); // at rest, or just launched: from above
    }
    st = &lfx_clampFrame[LFX_KIND_MISSILE];
    for (i = 0; i < 2; i++) {
        VectorMA(org, shrink[i], back, from);
        VectorCopy(org, want);
        r = CG_LightFxClampPath(from, want, st);
        if (r != LFX_CLAMP_STUCK) {
            break;
        }
    }
    if (r == LFX_CLAMP_STUCK && cg_lightFxDebug.integer > 1) {
        CG_Printf("lightfx clamp missile at (%.1f %.1f %.1f), no open start point\n", org[0], org[1], org[2]);
    }
    if (CG_LightFxClampNote(LFX_KIND_MISSILE, r, mode, org, want)) {
        VectorCopy(want, org);
    }
}

/*
Called once a frame (CG_AddLightFx): adds the frame's counts to the totals
and, with cg_lightFxDebug, prints a line when a light was inside a brush,
behind a wall or stuck (2 adds a line per light).
*/
static void CG_LightFxClampFrame(void) {
    int k;
    qboolean any = qfalse;

    for (k = 0; k < LFX_KINDS; k++) {
        const lfxClampStats_t* f = &lfx_clampFrame[k];
        lfxClampStats_t* t = &lfx_clampTotal[k];

        if (f->inside || f->behind || f->stuck) {
            any = qtrue;
        }
        t->checked += f->checked;
        t->inside += f->inside;
        t->behind += f->behind;
        t->stuck += f->stuck;
        t->applied += f->applied;
        t->traces += f->traces;
        t->disp += f->disp;
        if (f->maxDisp > t->maxDisp) {
            t->maxDisp = f->maxDisp;
        }
    }
    if (cg_lightFxDebug.integer > 3) {
        int i;

        for (i = 0; i < LFX_MARKS && i < lfx_numMarks; i++) {
            const lfxMark_t* m = &lfx_marks[i];
            refEntity_t ent;

            if (cg.time < m->time || cg.time - m->time > LFX_MARK_MS) {
                continue;
            }
            memset(&ent, 0, sizeof(ent));
            ent.reType = RT_SPRITE;
            ent.customShader = cgs.media.whiteShader;
            ent.radius = 2.5f;
            VectorCopy(m->origin, ent.origin);
            ent.shaderRGBA[0] = m->rgb[0];
            ent.shaderRGBA[1] = m->rgb[1];
            ent.shaderRGBA[2] = m->rgb[2];
            ent.shaderRGBA[3] = 255;
            trap_R_AddRefEntityToScene(&ent);
        }
    }
    {
        int n = lfx_clampFrame[LFX_KIND_IMPACT].traces + lfx_clampFrame[LFX_KIND_MISSILE].traces +
                lfx_clampFrame[LFX_KIND_DEBRIS].traces;

        if (n > lfx_clampTotal[LFX_KIND_IMPACT].peakTraces) {
            lfx_clampTotal[LFX_KIND_IMPACT].peakTraces = n;
        }
    }
    if (any && cg_lightFxDebug.integer > 0) {
        const lfxClampStats_t* i = &lfx_clampFrame[LFX_KIND_IMPACT];
        const lfxClampStats_t* m = &lfx_clampFrame[LFX_KIND_MISSILE];
        const lfxClampStats_t* e = &lfx_clampFrame[LFX_KIND_DEBRIS];
        float maxd = i->maxDisp > m->maxDisp ? i->maxDisp : m->maxDisp;

        CG_Printf("lightfx clamp (%i) time %i: impact %i of %i inside a brush, %i behind a wall, %i stuck; "
                  "missile %i of %i, %i, %i; ember %i of %i, %i, %i; %i moved by %.1f units (max %.1f), %i traces\n",
                  cg_lightFxClamp.integer, cg.time, i->inside, i->checked, i->behind, i->stuck, m->inside,
                  m->checked, m->behind, m->stuck, e->inside, e->checked, e->behind, e->stuck,
                  i->applied + m->applied + e->applied, i->disp + m->disp + e->disp,
                  e->maxDisp > maxd ? e->maxDisp : maxd, i->traces + m->traces + e->traces);
    }
    memset(lfx_clampFrame, 0, sizeof(lfx_clampFrame));
}

/*
The light a flying missile carries (stock: rockets, 200 units).  Queued with
the frame's other lights.  Returns qtrue when it took it.
*/
qboolean CG_LightFxMissile(const vec3_t origin, float radius, const float* color, const trajectory_t* pos) {
    vec3_t c, org;

    if (!CG_LightFxOn()) {
        return qfalse;
    }
    if (cg_lightFxMissile.value <= 0.0f) {
        return qtrue;
    }
    VectorCopy(origin, org);
    if (pos && CG_SphereInView(org, radius)) { // a light nobody sees needs no trace
        CG_LightFxMissileOrigin(pos, org);
    }
    CG_LightFxSoften(color, c);
    VectorScale(c, 0.7f * cg_lightFxMissile.value * cg_lightFxIntensity.value, c);
    CG_LightFxEmitSource(org, radius, c, 1.5f);
    return qtrue;
}

/*
A steady light of the map (lava, cg_lavafx.c) through the budget, ranked
below everything else.  Returns qfalse when lightFx is off (the caller adds
it itself).
*/
qboolean CG_LightFxAmbient(const vec3_t origin, float radius, float r, float g, float b) {
    vec3_t c;

    if (!CG_LightFxOn()) {
        return qfalse;
    }
    VectorSet(c, r, g, b);
    CG_LightFxEmit(origin, radius, c, 0.5f);
    return qtrue;
}

/*
The glow of hot embers lying about after an impact (cg_impactdebris.c,
FX-41): small, warm, ranked below the blasts.  Culled like the impact's own
light where the viewer cannot see it.  Returns qfalse when lightFx is off.

FX-41b: the light is the embers' hot centre plus a lift, which is not always
in open space (embers rest under a ledge, on a step beside a pillar, in a
corner of a stair).  from[0..numFrom-1] are places the embers got to through
open space (the hottest of them, hottest first): the light is walked from the
first that is not itself in solid, like any other (cg_lightFxClamp), so with
the dynamic-light shadow maps it never lights or shadows from inside solid.  A
light in the open keeps its exact origin.  numFrom 0: no walk.
*/
qboolean CG_LightFxDebris(const vec3_t origin, const vec3_t* from, int numFrom, float radius, const vec3_t color) {
    vec3_t c, org, want;
    int mode, r = LFX_CLAMP_STUCK, i;

    if (!CG_LightFxOn()) {
        return qfalse;
    }
    VectorCopy(origin, org);
    mode = CG_LightFxClampMode();
    if (numFrom > 0 && mode && CG_SphereInView(org, radius)) { // a light nobody sees needs no trace
        for (i = 0; i < numFrom; i++) {
            VectorCopy(org, want);
            r = CG_LightFxClampPath(from[i], want, &lfx_clampFrame[LFX_KIND_DEBRIS]);
            if (r != LFX_CLAMP_STUCK) {
                break;
            }
        }
        if (r != LFX_CLAMP_CLEAR && cg_lightFxDebug.integer > 1) {
            CG_Printf("lightfx clamp ember at (%.1f %.1f %.1f), walked from the ember at (%.1f %.1f %.1f)%s\n", org[0], org[1],
                      org[2], from[i < numFrom ? i : numFrom - 1][0], from[i < numFrom ? i : numFrom - 1][1],
                      from[i < numFrom ? i : numFrom - 1][2], r == LFX_CLAMP_STUCK ? ", no open start point" : "");
        }
        if (CG_LightFxClampNote(LFX_KIND_DEBRIS, r, mode, org, want)) {
            VectorCopy(want, org);
        }
    }
    VectorScale(color, cg_lightFxIntensity.value, c);
    CG_LightFxEmitSource(org, radius, c, 0.8f);
    return qtrue;
}

static lfxLight_t* CG_LightFxAlloc(void) {
    int i, oldest = 0;

    for (i = 0; i < LFX_MAX_LIGHTS; i++) {
        if (!lfx_lights[i].active) {
            return &lfx_lights[i];
        }
        if (lfx_lights[i].startTime < lfx_lights[oldest].startTime) {
            oldest = i;
        }
    }
    return &lfx_lights[oldest];
}

static lfxLight_t* lfx_lastSpawn;

static void CG_LightFxSpawn(const lfxProfile_t* p, const vec3_t origin, float scale) {
    lfxLight_t* l;

    if (scale <= 0.0f) {
        return;
    }
    l = CG_LightFxAlloc();
    memset(l, 0, sizeof(*l));
    l->active = qtrue;
    l->p = *p;
    l->scale = scale;
    l->startTime = cg.time;
    VectorCopy(origin, l->origin);
    lfx_lastSpawn = l;
}

/*
Called from CG_MissileHitWall (and for plasma on players).  Returns qtrue
when it made the light, so the caller leaves the stock one out.
railColor: the colour of the shooter's rail, or NULL.
*/
qboolean CG_LightFxImpact(int weapon, const vec3_t origin, const vec3_t dir, const float* railColor) {
    const lfxProfile_t* p;
    lfxProfile_t custom;
    float typeScale;
    vec3_t org;

    if (!CG_LightFxOn()) {
        return qfalse;
    }
    switch (weapon) {
        case WP_ROCKET_LAUNCHER:
            p = &lfx_rocket;
            typeScale = cg_lightFxRocket.value;
            break;
        case WP_GRENADE_LAUNCHER:
        case WP_PROX_LAUNCHER:
            p = &lfx_grenade;
            typeScale = cg_lightFxGrenade.value;
            break;
        case WP_PLASMAGUN:
            p = &lfx_plasma;
            typeScale = cg_lightFxPlasma.value;
            break;
        case WP_RAILGUN:
            custom = lfx_rail;
            if (railColor) {
                float m = railColor[0];
                int i;
                if (railColor[1] > m) {
                    m = railColor[1];
                }
                if (railColor[2] > m) {
                    m = railColor[2];
                }
                if (m > 0.01f) {
                    for (i = 0; i < 3; i++) {
                        float c = railColor[i] / m;
                        custom.mid[i] = c;
                        custom.hot[i] = 0.45f * c + 0.55f;
                        custom.cool[i] = 0.6f * c;
                    }
                }
            }
            p = &custom;
            typeScale = cg_lightFxRail.value;
            break;
        case WP_BFG:
            p = &lfx_bfg;
            typeScale = cg_lightFxBFG.value;
            break;
        default:
            return qfalse;
    }
    CG_LightFxImpactOrigin(origin, dir, org);
    CG_LightFxSpawn(p, org, typeScale * cg_lightFxExplosion.value);
    return qtrue;
}

static lfxBeam_t* CG_LightFxBeamAlloc(void) {
    int i, oldest = 0;

    for (i = 0; i < LFX_MAX_BEAMS; i++) {
        if (!lfx_beams[i].active) {
            return &lfx_beams[i];
        }
        if (lfx_beams[i].startTime < lfx_beams[oldest].startTime) {
            oldest = i;
        }
    }
    return &lfx_beams[oldest];
}

static void CG_LightFxBeamSet(lfxBeam_t* b, const vec3_t start, const vec3_t end, const float* railColor) {
    float m, spacing;
    int i;

    VectorCopy(start, b->start);
    VectorSubtract(end, start, b->dir);
    b->length = VectorNormalize(b->dir);
    b->numSamples = (int)ceil(b->length / LFX_BEAM_SPACING);
    if (b->numSamples < 1) {
        b->numSamples = 1;
    } else if (b->numSamples > LFX_BEAM_SAMPLES) {
        b->numSamples = LFX_BEAM_SAMPLES;
    }
    spacing = b->length / b->numSamples;
    // Wide enough for the pools to overlap into one band, no wider: each
    // dynamic light costs a pass over every surface it reaches.
    b->radius = spacing * 1.3f;
    if (b->radius < 150.0f) {
        b->radius = 150.0f;
    } else if (b->radius > 400.0f) {
        b->radius = 400.0f;
    }

    VectorSet(b->color, 1.0f, 1.0f, 1.0f);
    if (railColor) {
        m = railColor[0];
        if (railColor[1] > m) {
            m = railColor[1];
        }
        if (railColor[2] > m) {
            m = railColor[2];
        }
        if (m > 0.01f) {
            VectorScale(railColor, 1.0f / m, b->color);
        }
    }
    for (i = 0; i < 3; i++) {
        b->hot[i] = 0.45f * b->color[i] + 0.55f;
    }
}

/*
How long the beam shows at frac (0 at the muzzle, 1 at the end): its core,
or the spiral's rings there when they outlast it.  frac 1 is the longest.
*/
static float CG_LightFxBeamLife(const lfxBeam_t* b, float frac) {
    float r = b->ringNear + (b->ringFar - b->ringNear) * frac;

    return r > b->life ? r : b->life;
}

/*
Called from CG_RailTrail when a beam is drawn: start at the muzzle, end at
the impact.  The impact keeps its own flash (CG_LightFxImpact).  spiral:
the trail also draws cg_railStyle 2 rings, which the light follows.
*/
void CG_LightFxRailBeam(const vec3_t start, const vec3_t end, const float* railColor, qboolean spiral) {
    lfxBeam_t* b;

    // kept even while cg_lightFxRailBeam is 0, so turning it on lights the
    // beams already in the air (and stills can compare the same frame)
    if (!CG_LightFxOn()) {
        return;
    }
    // a black rail gives no light
    if (railColor && railColor[0] < 0.01f && railColor[1] < 0.01f && railColor[2] < 0.01f) {
        return;
    }
    b = CG_LightFxBeamAlloc();
    memset(b, 0, sizeof(*b));
    b->active = qtrue;
    b->startTime = cg.time;
    // The beam's own life: LE_FADE_RGB over cg_railTrailTime.
    b->life = cg_railTrailTime.value > 50.0f ? cg_railTrailTime.value : 50.0f;
    b->scale = 1.0f;
    CG_LightFxBeamSet(b, start, end, railColor);
    if (spiral) {
        // CG_RailTrail's rings: (i >> 1) + 600 ms, i counted from 20 units
        // past the muzzle; they fade linearly, so the light's smooth fall
        // over the same time ends with them.
        b->ringNear = 600.0f;
        b->ringFar = 600.0f + (b->length > 20.0f ? (b->length - 20.0f) * 0.5f : 0.0f);
    }
}

// distance from p to the segment of beam b
static float CG_LightFxBeamDist(const lfxBeam_t* b, const vec3_t p) {
    vec3_t d, q;
    float t;

    VectorSubtract(p, b->start, d);
    t = DotProduct(d, b->dir);
    if (t < 0.0f) {
        t = 0.0f;
    } else if (t > b->length) {
        t = b->length;
    }
    VectorMA(b->start, t, b->dir, q);
    return Distance(p, q);
}

/*
A beam at its age: a hot flash as it fires that settles in a few frames to
the body, which falls smoothly to nothing as the beam fades out (flat at the
end, so the light goes with the beam instead of before or after it).
*/
static void CG_LightFxBeamShade(int index, float scale) {
    const lfxBeam_t* b = &lfx_beams[index];
    float u, body, flash, attack, level, radius, frac;
    vec3_t c, org;
    int age, i, j, k, total;

    age = cg.time - b->startTime;
    if (b->hold) {
        total = (int)CG_LightFxBeamLife(b, 1.0f);
        age = (int)(age % total);
        if (age < 0) {
            age += total;
        }
    }
    flash = (float)exp(-age / 45.0f);
    attack = age < 16 ? 0.6f + 0.4f * (age / 16.0f) : 1.0f;
    level = 0.55f * scale * (b->hold ? b->scale : cg_lightFxRailBeam.value) * attack;

    for (k = 0; k < b->numSamples; k++) {
        vec3_t sc;
        float crowd = 1.0f;

        frac = (k + 0.5f) / b->numSamples;
        // Each light fades with the part of the beam it sits on.
        u = age / CG_LightFxBeamLife(b, frac);
        if (u > 1.0f) {
            u = 1.0f;
        }
        body = (1.0f - u) * (1.0f - u) * (1.0f + 2.0f * u);
        if (body <= 0.0f && flash < 0.01f) {
            continue;
        }
        for (i = 0; i < 3; i++) {
            c[i] = (b->color[i] * body * (1.0f - 0.5f * flash) + b->hot[i] * flash) * level;
        }
        // A touch wider while it flashes.
        radius = b->radius * (0.8f + 0.2f * body + 0.15f * flash);

        VectorMA(b->start, b->length * frac, b->dir, org);
        // Equaliser: beams fired along the same path in quick succession
        // share their light instead of stacking.
        for (j = 0; !b->hold && j < LFX_MAX_BEAMS; j++) {
            const lfxBeam_t* o = &lfx_beams[j];
            float d, w, ou;

            if (j == index || !o->active) {
                continue;
            }
            d = CG_LightFxBeamDist(o, org);
            if (d >= b->radius) {
                continue;
            }
            ou = (cg.time - o->startTime) / CG_LightFxBeamLife(o, 1.0f);
            w = (1.0f - d / b->radius) * (1.0f - (ou < 1.0f ? ou : 1.0f));
            crowd += w > 0.0f ? w : 0.0f;
        }
        VectorScale(c, 1.0f / (float)sqrt(crowd), sc);
        CG_LightFxEmitSource(org, radius, sc, 1.8f);
    }
}

/*
What a wall next to a blast receives is the body and the core together, both
at full strength inside 0.58 of their radius (lightall's attenuation is flat
there): with the flash on top that summed to 2.5 to 3 times a fully lit
texture in every channel for the BFG and the grenade, and the tone mapper,
which maps each channel on its own, burned the wall to flat white (FX-55).
Up to 1 the sum is untouched; above it, it rolls off smoothly towards
cg_lightFxPeak (both lights scaled alike, so the hue and the body / core
balance stay), so the flash still reads as a peak but keeps its colour and
the texture under it.  0: no budget.
*/
static void CG_LightFxPeakBudget(vec3_t bodyC, vec3_t coreC) {
    float m, top, over, c;
    vec3_t sum;

    if (cg_lightFxPeak.value <= 0.0f || !lfx_hdr) {
        return;
    }
    VectorCopy(bodyC, sum);
    if (coreC) {
        VectorAdd(sum, coreC, sum);
    }
    m = MAX(sum[0], MAX(sum[1], sum[2]));
    if (m <= 1.0f) {
        return;
    }
    top = MAX(cg_lightFxPeak.value, 1.0f) - 1.0f;
    over = m - 1.0f;
    c = 1.0f + (top > 0.0f ? over * top / (over + top) : 0.0f);
    VectorScale(bodyC, c / m, bodyC);
    if (coreC) {
        VectorScale(coreC, c / m, coreC);
    }
}

/*
Whether cg_lightFx lights the explosions of this weapon: the effects that
would add a light of their own for it (the FX-52 BFG dome) leave it out, so
the two do not stack.
*/
qboolean CG_LightFxLightsImpact(int weapon) {
    if (!CG_LightFxOn() || cg_lightFxExplosion.value <= 0.0f) {
        return qfalse;
    }
    switch (weapon) {
        case WP_BFG:
            return (qboolean)(cg_lightFxBFG.value > 0.0f);
        case WP_GRENADE_LAUNCHER:
        case WP_PROX_LAUNCHER:
            return (qboolean)(cg_lightFxGrenade.value > 0.0f);
        default:
            return qfalse;
    }
}

/*
The light of one explosion at its age: a wide body that fades and cools, and
a small hot core near the blast for the flash (two lights, so it pools close
to the blast instead of lighting the room evenly).
*/
static void CG_LightFxShade(const lfxLight_t* l, int age, float life, float scale) {
    const lfxProfile_t* p = &l->p;
    float u, body, flash, attack, nb, nf, k;
    vec3_t c, bodyC, coreC;
    qboolean withCore;
    int i;

    u = age / life;
    if (u > 1.0f) {
        u = 1.0f;
    }
    // Smooth fall from 1 to 0, flat at both ends.
    body = (1.0f - u) * (1.0f - u) * (1.0f + 2.0f * u) * p->body;
    flash = (float)exp(-age / p->flashMs) * p->flash;
    // An explosion is bright at once, but not in a single frame.
    attack = age < 24 ? 0.55f + 0.45f * (age / 24.0f) : 1.0f;
    nb = p->body > 0.0f ? body / p->body : 0.0f;
    nf = p->flash > 0.0f ? flash / p->flash : 0.0f;

    // The core is a second dynamic light, and each one costs a pass over
    // every surface it reaches: keep it only while the flash lasts.
    // Its share of the body hands over to the body light in the last
    // flash period, so nothing pops when it goes.
    withCore = p->core > 0.0f && age < 4.0f * p->flashMs;
    k = withCore ? (4.0f * p->flashMs - age) / p->flashMs : 0.0f;
    if (k > 1.0f) {
        k = 1.0f;
    }
    for (i = 0; i < 3; i++) {
        c[i] = p->mid[i] + (p->cool[i] - p->mid[i]) * u;
        bodyC[i] = (c[i] * body * (1.0f + 0.3f * (1.0f - k)) + p->hot[i] * flash * 0.3f) * attack;
        coreC[i] = (p->hot[i] * flash + c[i] * body * 0.3f * k) * attack;
    }
    CG_LightFxPeakBudget(bodyC, withCore ? coreC : NULL);
    VectorScale(bodyC, scale, bodyC);
    VectorScale(coreC, scale, coreC);
    // The body is wide while it burns and shrinks as it dies.
    CG_LightFxEmitSource(l->origin, p->radius * (0.62f + 0.38f * (float)sqrt(nb)) * (1.0f + 0.1f * nf), bodyC, 2.0f);
    if (withCore) {
        CG_LightFxEmitSource(l->origin, p->core * (0.7f + 0.3f * nf + 0.2f * nb), coreC, 2.5f);
    }
}

/*
Called from CG_Player for every drawn player.  `enemy` is what
CG_PlayerTeamSkins decided, `tint` the torso's colour after it.
*/
void CG_LightFxPlayer(centity_t* cent, qboolean enemy, const byte* tint) {
    clientInfo_t* ci;
    lfxHalo_t* h;
    vec3_t color;
    float base, pulse, level, m;
    int age, mode;

    if (!CG_LightFxOn() || cg_lightFxPlayer.value <= 0.0f) {
        return;
    }
    if (lfx_haloFrame != cg.clientFrame) {
        lfx_haloFrame = cg.clientFrame;
        lfx_numHalos = 0;
    }
    if (lfx_numHalos >= MAX_CLIENTS) {
        return;
    }
    if ((cent->currentState.eFlags & EF_DEAD) || (cent->currentState.powerups & (1 << PW_INVIS))) {
        return;
    }
    if (CG_PlayerOccluded(cent)) {
        return; // cg_occludedFx: no halo of a player the viewer cannot see
    }
    ci = &cgs.clientinfo[cent->currentState.clientNum];

    // The colour the viewer sees this player in.
    if (enemy && cg_enemyOutline.integer) {
        int packed = cg_enemyOutlineColor.integer;
        color[0] = ((packed >> 24) & 0xff) / 255.0f;
        color[1] = ((packed >> 16) & 0xff) / 255.0f;
        color[2] = ((packed >> 8) & 0xff) / 255.0f;
    } else if (tint && !(tint[0] == 255 && tint[1] == 255 && tint[2] == 255)) {
        color[0] = tint[0] / 255.0f;
        color[1] = tint[1] / 255.0f;
        color[2] = tint[2] / 255.0f;
    } else if (ci->team == TEAM_RED) {
        VectorSet(color, 1.0f, 0.25f, 0.2f);
    } else if (ci->team == TEAM_BLUE) {
        VectorSet(color, 0.25f, 0.4f, 1.0f);
    } else {
        VectorCopy(ci->color1, color);
    }
    m = color[0];
    if (color[1] > m) {
        m = color[1];
    }
    if (color[2] > m) {
        m = color[2];
    }
    if (m < 0.05f) {
        return;
    }
    VectorScale(color, 1.0f / m, color);

    // Fire and pain pulses.
    pulse = 0.0f;
    age = cg.time - cent->muzzleFlashTime;
    if (cent->muzzleFlashTime && age >= 0 && age < 400) {
        pulse = (float)exp(-age / 90.0f);
    }
    age = cg.time - cent->pe.painTime;
    if (cent->pe.painTime && age >= 0 && age < 500) {
        float p = 0.8f * (float)exp(-age / 140.0f);
        if (p > pulse) {
            pulse = p;
        }
    }

    base = 0.3f * cg_lightFxPlayer.value;
    mode = cg_lightFxPlayerMode.integer;
    if (mode == 1) {
        level = base * 4.0f * pulse;
    } else if (mode == 2) {
        level = base * (1.0f + 3.0f * pulse);
    } else {
        level = base;
    }
    if (level <= 0.002f) {
        return;
    }

    h = &lfx_halos[lfx_numHalos++];
    // Just above the head: it lights the floor and walls around the player
    // without flooding the player's own model (the renderer adds every
    // dynamic light to a model's lighting by 1 / distance squared).
    VectorCopy(cent->lerpOrigin, h->origin);
    h->origin[2] += 40.0f;
    VectorCopy(color, h->color);
    h->level = level;
    h->dist = Distance(h->origin, cg.refdef.vieworg);
}

static int QDECL CG_LightFxHaloCmp(const void* a, const void* b) {
    float d = ((const lfxHalo_t*)a)->dist - ((const lfxHalo_t*)b)->dist;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

/*
lightfxclamp missile: a missile light that stays where the command put it, as
a missile 100 ms into its flight would be, through the same CG_LightFxMissile
a real one takes.
*/
static struct {
    qboolean on;
    trajectory_t pos;
    vec3_t base; // where it is now
    float radius;
    vec3_t color;
} lfx_testMissile;

static void CG_LightFxTestMissile(void) {
    vec3_t now;

    if (!lfx_testMissile.on) {
        return;
    }
    lfx_testMissile.pos.trTime = cg.time - 100;
    BG_EvaluateTrajectory(&lfx_testMissile.pos, cg.time, now);
    CG_LightFxMissile(now, lfx_testMissile.radius, lfx_testMissile.color, &lfx_testMissile.pos);
}

/* Every frame after the local entities: explosions first, then halos. */
void CG_AddLightFx(void) {
    int i, n, now;
    float life, scale;
    vec3_t color;

    now = trap_Milliseconds();
    if (lfx_lastMs) {
        int d = now - lfx_lastMs;
        if (d >= 0 && d < 1000) {
            lfx_frameMs = lfx_frameMs ? lfx_frameMs * 0.97f + d * 0.03f : (float)d;
            lfx_frames[lfx_numFrames++ & 511] = (unsigned short)d;
        }
    }
    lfx_lastMs = now;
    lfx_lastCount = 0;
    CG_LightFxClampFrame();

    if (!CG_LightFxOn()) {
        lfx_numHalos = 0;
        return;
    }
    scale = cg_lightFxIntensity.value;

    for (i = 0; i < LFX_MAX_LIGHTS; i++) {
        lfxLight_t* l = &lfx_lights[i];
        int age;

        if (!l->active) {
            continue;
        }
        life = l->p.life * (cg_lightFxDuration.value > 0.05f ? cg_lightFxDuration.value : 0.05f);
        age = cg.time - l->startTime;
        if (l->still > 0) {
            age = l->still; // lightfxclamp place: one frame of the light, held
        } else if (l->hold) {
            // lightfxtest: loop through the bright first third of the life
            age = (int)(age % (int)(life * 0.33f));
            if (age < 0) {
                age += (int)(life * 0.33f);
            }
        } else if (age < 0 || age >= life) {
            // Done, or a seek back in a demo.
            l->active = qfalse;
            continue;
        }
        l->age = age;
        l->life = life;
    }

    for (i = 0; i < LFX_MAX_LIGHTS; i++) {
        lfxLight_t* l = &lfx_lights[i];
        float crowd;
        int j;

        if (!l->active) {
            continue;
        }
        /*
        Equaliser: blasts on top of each other (rocket spam) share their
        light instead of stacking into a flat, clipped wall of colour.  Each
        neighbour counts by how close it is and how much life it has left.
        */
        crowd = 1.0f;
        for (j = 0; !l->hold && j < LFX_MAX_LIGHTS; j++) {
            lfxLight_t* o = &lfx_lights[j];
            float d, w;

            if (j == i || !o->active) {
                continue;
            }
            d = Distance(l->origin, o->origin);
            if (d >= l->p.radius) {
                continue;
            }
            w = (1.0f - d / l->p.radius) * (1.0f - o->age / o->life);
            crowd += w > 0.0f ? w : 0.0f;
        }
        CG_LightFxShade(l, l->age, l->life, scale * l->scale / (float)sqrt(crowd));
    }

    for (i = 0; i < LFX_MAX_BEAMS; i++) {
        lfxBeam_t* b = &lfx_beams[i];
        int age;

        if (!b->active) {
            continue;
        }
        age = cg.time - b->startTime;
        if (!b->hold && (age < 0 || age >= CG_LightFxBeamLife(b, 1.0f))) {
            // Done, or a seek back in a demo.
            b->active = qfalse;
        }
    }
    for (i = 0; i < LFX_MAX_BEAMS; i++) {
        // the cvar works live: 0 puts out the beams already in the air
        if (lfx_beams[i].active && (lfx_beams[i].hold || cg_lightFxRailBeam.value > 0.0f)) {
            CG_LightFxBeamShade(i, scale);
        }
    }

    CG_LightFxTestMissile();

    if (lfx_haloFrame == cg.clientFrame && lfx_numHalos > 0) {
        n = lfx_numHalos;
        qsort(lfx_halos, n, sizeof(lfx_halos[0]), CG_LightFxHaloCmp);
        if (n > cg_lightFxPlayerMax.integer) {
            n = cg_lightFxPlayerMax.integer;
        }
        for (i = 0; i < n; i++) {
            lfxHalo_t* h = &lfx_halos[i];
            if (h->dist > 3000.0f) {
                break;
            }
            VectorScale(h->color, h->level * scale, color);
            CG_LightFxEmit(h->origin, cg_lightFxPlayerRadius.value, color, 1.0f);
        }
    }
    lfx_numHalos = 0;
    CG_LightFxFlush();
}

/*
lightfxtest [count] [weapon]: puts count looping explosion lights in a ring
where the view looks, to judge them and measure their cost (0 clears).
weapon: rocket (default), grenade, plasma, rail, bfg, or beam: count rail
beams side by side from the view to where it looks, looping through their
life with staggered phases (cg_lightFxRailBeam sets their level).
*/
void CG_LightFxTest_f(void) {
    int i, n;
    const lfxProfile_t* p = &lfx_rocket;
    char arg[32];
    trace_t tr;
    vec3_t end, center, org;

    trap_Argv(1, arg, sizeof(arg));
    n = arg[0] ? atoi(arg) : 1;
    trap_Argv(2, arg, sizeof(arg));
    if (!Q_stricmp(arg, "grenade")) {
        p = &lfx_grenade;
    } else if (!Q_stricmp(arg, "plasma")) {
        p = &lfx_plasma;
    } else if (!Q_stricmp(arg, "rail")) {
        p = &lfx_rail;
    } else if (!Q_stricmp(arg, "bfg")) {
        p = &lfx_bfg;
    } else if (!Q_stricmp(arg, "beam")) {
        p = NULL;
    }
    for (i = 0; i < LFX_MAX_LIGHTS; i++) {
        if (lfx_lights[i].hold) {
            lfx_lights[i].active = qfalse;
            lfx_lights[i].hold = qfalse;
        }
    }
    for (i = 0; i < LFX_MAX_BEAMS; i++) {
        if (lfx_beams[i].hold) {
            lfx_beams[i].active = qfalse;
            lfx_beams[i].hold = qfalse;
        }
    }
    if (n <= 0) {
        CG_Printf("lightfxtest: cleared\n");
        return;
    }
    if (!p) {
        static const float white[3] = {1.0f, 1.0f, 1.0f};
        float life = cg_railTrailTime.value > 50.0f ? cg_railTrailTime.value : 50.0f;
        const float* color = cg.snap ? cgs.clientinfo[cg.snap->ps.clientNum].color1 : white;

        if (n > LFX_MAX_BEAMS) {
            n = LFX_MAX_BEAMS;
        }
        for (i = 0; i < n; i++) {
            lfxBeam_t* b = &lfx_beams[i];
            vec3_t s;
            float off = (i - (n - 1) * 0.5f) * 48.0f;

            VectorMA(cg.refdef.vieworg, off, cg.refdef.viewaxis[1], s);
            VectorMA(s, -8.0f, cg.refdef.viewaxis[2], s);
            VectorMA(s, 4096.0f, cg.refdef.viewaxis[0], end);
            CG_Trace(&tr, s, NULL, NULL, end, cg.snap ? cg.snap->ps.clientNum : -1, MASK_SOLID);
            memset(b, 0, sizeof(*b));
            b->active = qtrue;
            b->hold = qtrue;
            b->life = life;
            b->scale = cg_lightFxRailBeam.value > 0.0f ? cg_lightFxRailBeam.value : 1.0f;
            b->startTime = cg.time - (int)(i * life / n);
            CG_LightFxBeamSet(b, s, tr.endpos, color);
        }
        CG_Printf("lightfxtest: %i rail beams (cg_lightFx %i)\n", n, cg_lightFx.integer);
        return;
    }
    if (n > LFX_MAX_LIGHTS) {
        n = LFX_MAX_LIGHTS;
    }
    VectorMA(cg.refdef.vieworg, 4096.0f, cg.refdef.viewaxis[0], end);
    CG_Trace(&tr, cg.refdef.vieworg, NULL, NULL, end, cg.snap ? cg.snap->ps.clientNum : -1, MASK_SOLID);
    VectorMA(tr.endpos, 24.0f, tr.plane.normal, center);
    for (i = 0; i < n; i++) {
        float a = (float)i / n * 2.0f * M_PI;
        float r = n > 1 ? 200.0f : 0.0f; // same spread for any count: cost per light
        lfxLight_t* l;

        VectorMA(center, r * (float)cos(a), cg.refdef.viewaxis[1], org);
        VectorMA(org, r * (float)sin(a) * 0.5f, cg.refdef.viewaxis[2], org);
        l = CG_LightFxAlloc();
        memset(l, 0, sizeof(*l));
        l->active = qtrue;
        l->hold = qtrue;
        l->p = *p;
        l->scale = 1.0f;
        l->startTime = cg.time - (int)(i * 61 % (p->life / 3));
        VectorCopy(org, l->origin);
    }
    CG_Printf("lightfxtest: %i lights (cg_lightFx %i)\n", n, cg_lightFx.integer);
}

static int QDECL CG_LightFxShortCmp(const void* a, const void* b) {
    return *(const unsigned short*)a - *(const unsigned short*)b;
}

/*
lightfxstats [reset]: real frame time (running average; and the mean of the
fastest half and the median of the last 512 frames since a reset, which see
less of whatever else the machine is doing) and the lights sent last frame.
*/
void CG_LightFxStats_f(void) {
    static unsigned short sorted[512];
    char arg[16];
    float fast = 0.0f;
    int i, n;

    trap_Argv(1, arg, sizeof(arg));
    if (!Q_stricmp(arg, "reset")) {
        lfx_numFrames = 0;
        memset(lfx_clampTotal, 0, sizeof(lfx_clampTotal));
        return;
    }
    n = lfx_numFrames < 512 ? lfx_numFrames : 512;
    memcpy(sorted, lfx_frames, n * sizeof(sorted[0]));
    qsort(sorted, n, sizeof(sorted[0]), CG_LightFxShortCmp);
    for (i = 0; i < n / 2; i++) {
        fast += sorted[i];
    }
    CG_Printf("lightfx: frame %.2f ms (%.0f fps), fastest half %.2f ms, median %i ms over %i frames, "
              "%i lights sent, hdr peaks %s\n",
              lfx_frameMs, lfx_frameMs > 0 ? 1000.0f / lfx_frameMs : 0.0f, n > 1 ? fast / (n / 2) : 0.0f,
              n ? sorted[n / 2] : 0, n, lfx_lastCount, lfx_hdr ? "on" : "off");
    {
        const lfxClampStats_t* ti = &lfx_clampTotal[LFX_KIND_IMPACT];
        const lfxClampStats_t* tm = &lfx_clampTotal[LFX_KIND_MISSILE];
        const lfxClampStats_t* te = &lfx_clampTotal[LFX_KIND_DEBRIS];
        float maxd = ti->maxDisp > tm->maxDisp ? ti->maxDisp : tm->maxDisp;

        CG_Printf("lightfx clamp (cg_lightFxClamp %i, cg_lightFxDebug %i; counted while either is on): "
                  "impact %i lights, %i inside a brush, %i behind a wall, %i stuck; "
                  "missile %i lights, %i inside a brush, %i behind a wall, %i stuck; "
                  "ember %i lights, %i inside a brush, %i behind a wall, %i stuck; "
                  "%i moved by %.1f units (max %.1f), %i traces (at most %i in a frame)\n",
                  cg_lightFxClamp.integer, cg_lightFxDebug.integer, ti->checked, ti->inside, ti->behind, ti->stuck,
                  tm->checked, tm->inside, tm->behind, tm->stuck, te->checked, te->inside, te->behind, te->stuck,
                  ti->applied + tm->applied + te->applied, ti->disp + tm->disp + te->disp,
                  te->maxDisp > maxd ? te->maxDisp : maxd, ti->traces + tm->traces + te->traces, ti->peakTraces);
    }
}

/*
lightfxclamp bench [n]: what one clamp costs here.  Walks n paths of 14 and 48
units from the view in a fixed spread of directions (the lengths of an impact
and of a missile's step), through CG_LightFxClampPath, and times them
together, so the cost of a trace shows over the millisecond clock.
*/
static void CG_LightFxClampBench(int n) {
    lfxClampStats_t st;
    int i, t0, t1, hits = 0;

    n = n < 100 ? 100 : (n > 2000000 ? 2000000 : n);
    memset(&st, 0, sizeof(st));
    t0 = trap_Milliseconds();
    for (i = 0; i < n; i++) {
        // a spread over the sphere (golden angle), no randomness
        float z = 1.0f - 2.0f * ((i % 997) + 0.5f) / 997.0f;
        float r = (float)sqrt(1.0f - z * z);
        float a = (float)i * 2.399963f;
        vec3_t dir, from, to;

        VectorSet(dir, r * (float)cos(a), r * (float)sin(a), z);
        VectorMA(cg.refdef.vieworg, 1.5f, dir, from);
        VectorMA(cg.refdef.vieworg, (i & 1) ? 14.0f : 48.0f, dir, to);
        if (CG_LightFxClampPath(from, to, &st) != LFX_CLAMP_CLEAR) {
            hits++;
        }
    }
    t1 = trap_Milliseconds();
    CG_Printf("lightfxclamp bench: %i paths in %i ms, %.2f us each, %i of them hit or started in solid\n", n, t1 - t0,
              n > 0 ? (t1 - t0) * 1000.0f / n : 0.0f, hits);
}

/*
lightfxclamp scan [n]: n rays in a fixed spread from the view, each to the
first surface it meets (sky left out): what the impact light of a shot at that
point would do, so a map's corners can be found.  Counts how many pushes (14
units off the surface) end in a brush or behind a wall, and lists the five
that move farthest, ready for `lightfxclamp place`.  Nothing is changed.
*/
static void CG_LightFxClampScan(int n) {
    enum { BEST = 5 };
    struct {
        vec3_t origin, normal, from, to;
        float d;
        int kind;
    } best[BEST];
    lfxClampStats_t st;
    int i, j, hits = 0, inside = 0, behind = 0, stuck = 0;

    n = n < 100 ? 100 : (n > 200000 ? 200000 : n);
    memset(&st, 0, sizeof(st));
    memset(best, 0, sizeof(best));
    for (i = 0; i < n; i++) {
        float z = 1.0f - 2.0f * ((i % 1009) + 0.5f) / 1009.0f;
        float r = (float)sqrt(1.0f - z * z);
        float a = (float)i * 2.399963f;
        vec3_t dir, end, want, wanted;
        trace_t tr;
        int res;
        float d;

        VectorSet(dir, r * (float)cos(a), r * (float)sin(a), z);
        VectorMA(cg.refdef.vieworg, 3000.0f, dir, end);
        CG_Trace(&tr, cg.refdef.vieworg, NULL, NULL, end, ENTITYNUM_NONE, MASK_SOLID);
        if (tr.fraction >= 1.0f || tr.startsolid || (tr.surfaceFlags & SURF_SKY)) {
            continue;
        }
        hits++;
        res = CG_LightFxImpactWalk(tr.endpos, tr.plane.normal, want, &st);
        if (res == LFX_CLAMP_STUCK) {
            stuck++;
            continue;
        }
        if (res == LFX_CLAMP_CLEAR) {
            continue;
        }
        res == LFX_CLAMP_INSIDE ? inside++ : behind++;
        VectorMA(tr.endpos, 14.0f, tr.plane.normal, wanted);
        d = Distance(wanted, want);
        for (j = 0; j < BEST; j++) {
            if (d > best[j].d) {
                memmove(&best[j + 1], &best[j], (BEST - 1 - j) * sizeof(best[0]));
                VectorCopy(tr.endpos, best[j].origin);
                VectorCopy(tr.plane.normal, best[j].normal);
                VectorCopy(wanted, best[j].from);
                VectorCopy(want, best[j].to);
                best[j].d = d;
                best[j].kind = res;
                break;
            }
        }
    }
    CG_Printf("lightfxclamp scan: %i rays, %i surfaces, %i pushes end inside a brush, %i behind a wall, %i with no open start\n",
              n, hits, inside, behind, stuck);
    for (j = 0; j < BEST && best[j].d > 0.0f; j++) {
        // a place to look at it from: on the ray the view saw it by, 160 units off at most
        vec3_t back, cam;
        float dist = Distance(cg.refdef.vieworg, best[j].origin);

        VectorSubtract(cg.refdef.vieworg, best[j].origin, back);
        VectorNormalize(back);
        VectorMA(best[j].origin, dist < 160.0f ? dist : 160.0f, back, cam);
        CG_Printf("  %s, %.1f units: lightfxclamp place rocket %.2f %.2f %.2f %.3f %.3f %.3f\n"
                  "    seen from cg_demoCam \"%.1f %.1f %.1f %.1f %.1f %.1f\"\n",
                  best[j].kind == LFX_CLAMP_INSIDE ? "inside" : "behind", best[j].d, best[j].origin[0],
                  best[j].origin[1], best[j].origin[2], best[j].normal[0], best[j].normal[1], best[j].normal[2],
                  cam[0], cam[1], cam[2], best[j].origin[0], best[j].origin[1], best[j].origin[2]);
    }
}

/*
lightfxclamp place <weapon> <x y z> <nx ny nz> [age]: the explosion light of
a shot that hit that point (a surface with that normal), through the same
CG_LightFxImpact a real one takes (so cg_lightFxClamp counts), held still at
age ms (default 60, the hot flash) until `lightfxclamp clear`.
lightfxclamp missile <x y z> <vx vy vz>: a rocket's light where a missile
travelling with that velocity would be 100 ms into its flight, held there.
*/
void CG_LightFxClamp_f(void) {
    char arg[64];
    vec3_t a, b;
    int i, weapon = WP_ROCKET_LAUNCHER;

    trap_Argv(1, arg, sizeof(arg));
    if (!Q_stricmp(arg, "bench")) {
        trap_Argv(2, arg, sizeof(arg));
        CG_LightFxClampBench(arg[0] ? atoi(arg) : 20000);
        return;
    }
    if (!Q_stricmp(arg, "scan")) {
        trap_Argv(2, arg, sizeof(arg));
        CG_LightFxClampScan(arg[0] ? atoi(arg) : 20000);
        return;
    }
    if (!Q_stricmp(arg, "clear")) {
        for (i = 0; i < LFX_MAX_LIGHTS; i++) {
            if (lfx_lights[i].still) {
                lfx_lights[i].active = qfalse;
                lfx_lights[i].still = 0;
                lfx_lights[i].hold = qfalse;
            }
        }
        lfx_testMissile.on = qfalse;
        return;
    }
    if (!Q_stricmp(arg, "place") && trap_Argc() >= 9) {
        char w[16];
        int age;

        trap_Argv(2, w, sizeof(w));
        if (!Q_stricmp(w, "grenade")) {
            weapon = WP_GRENADE_LAUNCHER;
        } else if (!Q_stricmp(w, "plasma")) {
            weapon = WP_PLASMAGUN;
        } else if (!Q_stricmp(w, "rail")) {
            weapon = WP_RAILGUN;
        } else if (!Q_stricmp(w, "bfg")) {
            weapon = WP_BFG;
        }
        for (i = 0; i < 3; i++) {
            trap_Argv(3 + i, arg, sizeof(arg));
            a[i] = (float)atof(arg);
            trap_Argv(6 + i, arg, sizeof(arg));
            b[i] = (float)atof(arg);
        }
        trap_Argv(9, arg, sizeof(arg));
        age = arg[0] ? atoi(arg) : 60;
        lfx_lastSpawn = NULL;
        if (CG_LightFxImpact(weapon, a, b, NULL) && lfx_lastSpawn) {
            lfx_lastSpawn->hold = qtrue;
            lfx_lastSpawn->still = age > 0 ? age : 60;
            CG_Printf("lightfxclamp place: light at (%.1f %.1f %.1f), cg_lightFxClamp %i\n", lfx_lastSpawn->origin[0],
                      lfx_lastSpawn->origin[1], lfx_lastSpawn->origin[2], cg_lightFxClamp.integer);
        } else {
            CG_Printf("lightfxclamp place: no light (cg_lightFx %i)\n", cg_lightFx.integer);
        }
        return;
    }
    if (!Q_stricmp(arg, "missile") && trap_Argc() >= 8) {
        for (i = 0; i < 3; i++) {
            trap_Argv(2 + i, arg, sizeof(arg));
            a[i] = (float)atof(arg);
            trap_Argv(5 + i, arg, sizeof(arg));
            b[i] = (float)atof(arg);
        }
        memset(&lfx_testMissile, 0, sizeof(lfx_testMissile));
        lfx_testMissile.on = qtrue;
        lfx_testMissile.pos.trType = TR_LINEAR;
        VectorMA(a, -0.1f, b, lfx_testMissile.pos.trBase); // it was 100 ms ago where it is now minus 0.1 s of velocity
        VectorCopy(b, lfx_testMissile.pos.trDelta);
        lfx_testMissile.radius = 200.0f;
        VectorSet(lfx_testMissile.color, 1.0f, 0.75f, 0.0f);
        CG_Printf("lightfxclamp missile: held at (%.1f %.1f %.1f), cg_lightFxClamp %i\n", a[0], a[1], a[2],
                  cg_lightFxClamp.integer);
        return;
    }
    CG_Printf("usage: lightfxclamp bench [n] | scan [n] | place <rocket|grenade|plasma|rail|bfg> <x y z> <nx ny nz> [age ms] | "
              "missile <x y z> <vx vy vz> | clear\n");
}
