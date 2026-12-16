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

// Plasma styles 3 to 7 (FX-47): the plasma bolt as
//   3 goo     a shapeless gelatinous blob with a tiny black hole in it
//   4 star    a tiny plasma star with six spikes, corona and prominences
//   5 jelly   a jelly with lightning crawling inside it
//   6 mercury a liquid metal teardrop that pinches off chrome droplets
//   7 void    a black core with a violet horizon and an accretion disk
//
// The bolt itself goes to the renderer as an RT_PLASMA refEntity when it
// has the screen space plasma pass (r_plasmaCaps 1, renderergl2 with
// r_plasma); otherwise it is drawn here from sprites.  Its trail, its
// impact (splash, marks, light, arcs, beads) are drawn here in every
// renderer.
//
// Everything is cosmetic and deterministic: the shape and every particle
// are functions of game time and a seed taken from the entity number and
// launch time (or, for an impact, from where and when it happened), never
// of rand() or the frame rate, so a demo looks the same every time it is
// played, seeking included.

#include "cg_local.h"

#define PLASMA_STYLES 5
enum { PS_GOO, PS_STAR, PS_JELLY, PS_MERCURY, PS_VOID };

// Impact timeline, seconds; matches plasma_fp.glsl.
#define PLASMA_IMPLODE 0.10f
#define PLASMA_POP 0.24f

#define MAX_PLASMA_PARTS 768
#define MAX_PLASMA_IMPACTS 64
#define MAX_PLASMA_TEST 64

typedef struct {
    const char* name;
    float radius;      // world units
    float lens;        // in flight, 0..2
    float impactLens;  // at the implosion
    float stretch;     // how much it stretches at full speed
    byte color[3];     // tint (mercury: by team)
    float light;       // dlight radius in flight
    float lightColor[3];
    int dropStep;      // ms between trail particles, 0 none
} plasmaStyle_t;

static const plasmaStyle_t plasmaStyles[PLASMA_STYLES] = {
    // Goo and star (round 3): sized so their bright part matches the stock
    // plasma ball on screen within 10% (measured at 150 and 300 units; they
    // were 1.4 to 1.5 times it).
    {"goo", 5.0f, 0.32f, 1.1f, 0.35f, {40, 160, 255}, 110.0f, {0.35f, 0.55f, 1.0f}, 28},
    {"star", 5.6f, 0.0f, 0.5f, 0.0f, {90, 170, 255}, 130.0f, {0.55f, 0.7f, 1.0f}, 35},
    {"jelly", 7.5f, 0.12f, 0.6f, 0.25f, {110, 120, 255}, 100.0f, {0.5f, 0.45f, 1.0f}, 0},
    {"mercury", 6.5f, 0.0f, 0.0f, 0.7f, {225, 228, 240}, 80.0f, {0.75f, 0.85f, 1.0f}, 45},
    {"void", 8.0f, 0.75f, 1.6f, 0.0f, {120, 60, 255}, 110.0f, {0.65f, 0.3f, 1.0f}, 0},
};

typedef enum {
    PP_DROPLET, // goo: shed from the trail, shrinks away (evaporates)
    PP_SPARK,   // star: an ember
    PP_BEAD,    // mercury: a metal bead, falls, rolls, settles
    PP_SPLASH,  // goo: thrown by an impact, sticks where it lands
    PP_INFALL   // void: pulled into the implosion
} plasmaPartKind_t;

typedef struct {
    int kind;
    int start;   // game time
    int life;    // ms
    int seed;
    vec3_t org;
    vec3_t vel;
    vec3_t target; // PP_INFALL: where it falls to
    float gravity;
    float size;
    byte color[3];
    int stopTime; // ms after start when it lands (0 never)
    vec3_t stop;  // where
    vec3_t stopNormal;
} plasmaPart_t;

typedef struct {
    qboolean active;
    int style;
    int start;
    int seed;
    qboolean flesh;
    qboolean light;
    vec3_t origin;
    vec3_t normal;
    byte color[3];
} plasmaImpact_t;

typedef struct {
    int trTime;   // the launch this entity's trail belongs to
    int lastStep; // last trail step spawned
} plasmaTrail_t;

static plasmaPart_t plasmaParts[MAX_PLASMA_PARTS];
static int plasmaPartNext;
static plasmaImpact_t plasmaImpacts[MAX_PLASMA_IMPACTS];
static plasmaTrail_t plasmaTrails[MAX_GENTITIES];
static int plasmaLastTime;

// plasmatest: bolts in front of the view (stress and stills).
static struct {
    int count;
    int style;
    int start;
    int until;
    float dist;
    vec3_t origin;
    vec3_t axis[3];
} plasmaTest;

static vmCvar_t cg_plasmaTrail;
static vmCvar_t cg_plasmaLight;
static vmCvar_t cg_plasmaStats;
static qboolean plasmaRegistered;

static struct {
    qhandle_t glow, dark, bead, arc, gooMark, gooGlow, scorchGlow, drop, metal;
} plasmaMedia;

static struct {
    int bolts, impacts, parts, arcs;
    int frames;
    int lastPrint;
} plasmaStats;

static void CG_PlasmaRegister(void) {
    if (!plasmaRegistered) {
        trap_Cvar_Register(&cg_plasmaTrail, "cg_plasmaTrail", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_plasmaLight, "cg_plasmaLight", "1", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_plasmaStats, "cg_plasmaStats", "0", CVAR_TEMP);
        plasmaRegistered = qtrue;
    }
}

void CG_PlasmaRegisterMedia(void) {
    CG_PlasmaRegister();
    plasmaMedia.glow = trap_R_RegisterShader("plasmaFx/glow");
    plasmaMedia.dark = trap_R_RegisterShader("plasmaFx/dark");
    plasmaMedia.bead = trap_R_RegisterShader("plasmaFx/bead");
    plasmaMedia.arc = trap_R_RegisterShader("plasmaFx/arc");
    plasmaMedia.gooMark = trap_R_RegisterShader("plasmaFx/gooMark");
    plasmaMedia.gooGlow = trap_R_RegisterShader("plasmaFx/gooGlow");
    plasmaMedia.scorchGlow = trap_R_RegisterShader("plasmaFx/scorchGlow");
    plasmaMedia.drop = trap_R_RegisterShader("plasmaFx/drop");
    plasmaMedia.metal = trap_R_RegisterShader("plasmaFx/metal");
}

/* The style in use, 0..4, or -1 for the classic styles 1 and 2. */
int CG_PlasmaStyle(void) {
    int s = cg_plasmaStyle.integer - 3;

    return s >= 0 && s < PLASMA_STYLES ? s : -1;
}

static qboolean CG_PlasmaRendererBolts(void) {
    static int hinted;
    qboolean caps = (qboolean)(trap_Cvar_VariableValue("r_plasmaCaps") > 0.0f);

    // OpenGL2 with r_plasma on but started before a style 3..7 was picked
    // (with no other screen pass): it lacks the render target until a
    // vid_restart.  Say so once; sprites meanwhile.
    if (!caps && !hinted && trap_Cvar_VariableValue("r_plasma") > 0.0f) {
        char renderer[32];

        trap_Cvar_VariableStringBuffer("cl_renderer", renderer, sizeof(renderer));
        if (!Q_stricmp(renderer, "opengl2")) {
            CG_Printf("cg_plasmaStyle %d: the traced bolts need a vid_restart; drawing sprites until then\n", cg_plasmaStyle.integer);
        }
        hinted = 1;
    }
    return caps;
}

/* Integer hash: the only source of variation here. */
static unsigned int CG_PlasmaHash(unsigned int x) {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

/* A number in [0, 1) from a seed and an index. */
static float CG_PlasmaRand(int seed, int i) {
    return (CG_PlasmaHash((unsigned int)seed * 0x9e3779b9U + (unsigned int)i * 0x85ebca6bU + 0x27d4eb2fU) & 0xffffff) / 16777216.0f;
}

static float CG_PlasmaCRand(int seed, int i) {
    return CG_PlasmaRand(seed, i) * 2.0f - 1.0f;
}

static float CG_PlasmaSmooth(float x) {
    x = x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x);
    return x * x * (3.0f - 2.0f * x);
}

static int CG_PlasmaPosSeed(const vec3_t origin, int time) {
    return (int)(CG_PlasmaHash((unsigned int)(int)(origin[0] * 8.0f) * 73856093U ^
                               (unsigned int)(int)(origin[1] * 8.0f) * 19349663U ^
                               (unsigned int)(int)(origin[2] * 8.0f) * 83492791U ^ (unsigned int)time) &
                 0x7fffffff);
}

/* The mercury takes the shooter's team colour. */
static void CG_PlasmaTint(int style, int owner, byte* out) {
    const plasmaStyle_t* ps = &plasmaStyles[style];

    out[0] = ps->color[0];
    out[1] = ps->color[1];
    out[2] = ps->color[2];
    if (style == PS_MERCURY && owner >= 0 && owner < MAX_CLIENTS && cgs.gametype >= GT_TEAM) {
        if (cgs.clientinfo[owner].team == TEAM_RED) {
            out[0] = 255;
            out[1] = 170;
            out[2] = 160;
        } else if (cgs.clientinfo[owner].team == TEAM_BLUE) {
            out[0] = 165;
            out[1] = 190;
            out[2] = 255;
        }
    }
}

/* A camera-facing quad from a to b, width wide, s running 0 at a to 1 at b. */
static void CG_PlasmaQuad(const vec3_t a, const vec3_t b, float width, qhandle_t shader, const byte* rgba) {
    polyVert_t v[4];
    vec3_t dir, toEye, side;
    int i;

    VectorSubtract(b, a, dir);
    VectorSubtract(cg.refdef.vieworg, a, toEye);
    CrossProduct(dir, toEye, side);
    if (VectorNormalize(side) < 0.001f) {
        return;
    }
    VectorScale(side, width * 0.5f, side);

    VectorAdd(a, side, v[0].xyz);
    VectorSubtract(a, side, v[1].xyz);
    VectorSubtract(b, side, v[2].xyz);
    VectorAdd(b, side, v[3].xyz);
    v[0].st[0] = 0.0f;
    v[0].st[1] = 0.0f;
    v[1].st[0] = 0.0f;
    v[1].st[1] = 1.0f;
    v[2].st[0] = 1.0f;
    v[2].st[1] = 1.0f;
    v[3].st[0] = 1.0f;
    v[3].st[1] = 0.0f;
    for (i = 0; i < 4; i++) {
        v[i].modulate[0] = rgba[0];
        v[i].modulate[1] = rgba[1];
        v[i].modulate[2] = rgba[2];
        v[i].modulate[3] = rgba[3];
    }
    trap_R_AddPolyToScene(shader, 4, v);
}

/*
=====================================================================
Particles
=====================================================================
*/

static plasmaPart_t* CG_PlasmaAllocPart(void) {
    plasmaPart_t* p = &plasmaParts[plasmaPartNext];

    plasmaPartNext = (plasmaPartNext + 1) % MAX_PLASMA_PARTS;
    memset(p, 0, sizeof(*p));
    return p;
}

/*
Where a falling particle lands: the parabola in four straight pieces.
*/
static void CG_PlasmaLanding(plasmaPart_t* p) {
    vec3_t a, b;
    trace_t tr;
    int i;
    float t0, t1, life = p->life / 1000.0f;

    VectorCopy(p->org, a);
    for (i = 1; i <= 4; i++) {
        t0 = life * (i - 1) / 4.0f;
        t1 = life * i / 4.0f;
        VectorMA(p->org, t1, p->vel, b);
        b[2] -= 0.5f * p->gravity * t1 * t1;
        CG_Trace(&tr, a, NULL, NULL, b, ENTITYNUM_NONE, MASK_SOLID);
        if (tr.fraction < 1.0f) {
            p->stopTime = (int)(1000.0f * (t0 + (t1 - t0) * tr.fraction));
            if (p->stopTime < 1) {
                p->stopTime = 1;
            }
            VectorMA(tr.endpos, 0.6f, tr.plane.normal, p->stop);
            VectorCopy(tr.plane.normal, p->stopNormal);
            return;
        }
        VectorCopy(b, a);
    }
}

static void CG_PlasmaPartPos(const plasmaPart_t* p, float t, vec3_t out) {
    if (p->kind == PP_INFALL) {
        float k = CG_PlasmaSmooth(t * 1000.0f / p->life);

        k = k * k;
        VectorSubtract(p->org, p->target, out);
        // Spiral in.
        VectorScale(out, 1.0f - k, out);
        VectorMA(out, (1.0f - k) * k * 0.6f, p->vel, out);
        VectorAdd(out, p->target, out);
        return;
    }
    if (p->stopTime && t * 1000.0f >= p->stopTime) {
        VectorCopy(p->stop, out);
        if (p->kind == PP_BEAD) {
            // Rolls a little along the surface, then settles.
            float roll = (t * 1000.0f - p->stopTime) / 1000.0f;
            vec3_t slide;

            VectorMA(p->vel, -DotProduct(p->vel, p->stopNormal), p->stopNormal, slide);
            VectorScale(slide, 0.15f * (1.0f - (float)exp(-roll * 4.0f)) / 4.0f, slide);
            VectorAdd(out, slide, out);
        }
        return;
    }
    VectorMA(p->org, t, p->vel, out);
    out[2] -= 0.5f * p->gravity * t * t;
}

/*
The mercury style's drops (FX-47 round 3): chrome droplets drawn out along
their motion, coloured by the light where they are (a mirror of the room),
most of them splitting in two smaller drops on the way down; at rest, a
small metal bead.  Everything from the particle's seed and age.
*/
static void CG_PlasmaMercuryDrop(const plasmaPart_t* p, int age, float u) {
    float t = age / 1000.0f;
    int splitAt = (int)(p->life * (0.18f + 0.25f * CG_PlasmaRand(p->seed, 22)));
    qboolean split = (qboolean)(CG_PlasmaRand(p->seed, 21) < 0.65f && age > splitAt && (!p->stopTime || p->stopTime > splitAt));
    qboolean landed = (qboolean)(p->stopTime && age >= p->stopTime);
    vec3_t pos, amb, dirL, ldir, vel, sep;
    float env[3], m, lum, fade, shade;
    byte rgba[4];
    int i, n;

    CG_PlasmaPartPos(p, t, pos);

    // The chrome mirrors the light around it: its colour, and how much.
    trap_R_LightForPoint(pos, amb, dirL, ldir);
    VectorMA(amb, 0.6f, dirL, env);
    m = MAX(MAX(env[0], env[1]), MAX(env[2], 1.0f));
    lum = 0.45f + 0.55f * CG_PlasmaSmooth(m / 200.0f);
    shade = (0.8f + 0.2f * CG_PlasmaRand(p->seed, 20)) * lum;
    fade = u < 0.85f ? 1.0f : (1.0f - u) / 0.15f;
    for (i = 0; i < 3; i++) {
        float c = (0.45f + 0.55f * env[i] / m) * p->color[i] * shade;

        rgba[i] = (byte)MIN(255.0f, c);
    }
    rgba[3] = (byte)(255.0f * fade);

    // Where the two halves go apart: sideways to the fall.
    if (split) {
        float ts = splitAt / 1000.0f;
        float te = (landed ? p->stopTime / 1000.0f : t) - ts;
        vec3_t up = {0.0f, 0.0f, 1.0f};

        VectorCopy(p->vel, vel);
        vel[2] -= p->gravity * ts;
        CrossProduct(vel, up, sep);
        if (VectorNormalize(sep) < 0.001f) {
            VectorSet(sep, 1.0f, 0.0f, 0.0f);
        }
        sep[2] = 0.4f * CG_PlasmaCRand(p->seed, 23);
        VectorScale(sep, (30.0f + 30.0f * CG_PlasmaRand(p->seed, 24)) * te, sep);
    } else {
        VectorClear(sep);
    }

    // The velocity now, for the stretch.
    VectorCopy(p->vel, vel);
    vel[2] -= p->gravity * t;

    n = split ? 2 : 1;
    for (i = 0; i < n; i++) {
        float size = p->size * (split ? (i ? 0.55f : 0.78f) : 1.0f);
        vec3_t at, dir, a, b;
        float speed, len;

        VectorMA(pos, split ? (i ? -0.55f : 0.45f) : 0.0f, sep, at);
        if (landed) {
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SPRITE;
            VectorCopy(at, re.origin);
            VectorCopy(at, re.oldorigin);
            re.customShader = plasmaMedia.metal;
            re.radius = size * 1.1f;
            Byte4Copy(rgba, re.shaderRGBA);
            trap_R_AddRefEntityToScene(&re);
        } else {
            speed = VectorNormalize2(vel, dir);
            len = size * 2.1f * (1.0f + MIN(speed / 800.0f, 0.5f));
            VectorMA(at, -0.7f * len, dir, a);
            VectorMA(at, 0.3f * len, dir, b);
            CG_PlasmaQuad(a, b, size * 2.0f, plasmaMedia.drop, rgba);
        }
        plasmaStats.parts++;
    }
}

static void CG_AddPlasmaParts(void) {
    refEntity_t re;
    int i, age;

    for (i = 0; i < MAX_PLASMA_PARTS; i++) {
        plasmaPart_t* p = &plasmaParts[i];
        float t, u, size, fade;

        if (!p->life) {
            continue;
        }
        age = cg.time - p->start;
        if (age < 0 || age >= p->life) {
            // Gone, or not born yet after a seek back in a demo.
            p->life = 0;
            continue;
        }
        t = age / 1000.0f;
        u = age / (float)p->life;

        if (p->kind == PP_BEAD) {
            CG_PlasmaMercuryDrop(p, age, u);
            continue;
        }

        memset(&re, 0, sizeof(re));
        re.reType = RT_SPRITE;
        CG_PlasmaPartPos(p, t, re.origin);
        VectorCopy(re.origin, re.oldorigin);

        switch (p->kind) {
            case PP_DROPLET:
                // Evaporates: shrinks and dims.
                size = p->size * (1.0f - u) * (0.6f + 0.4f * (1.0f - u));
                fade = (1.0f - u) * 0.9f;
                re.customShader = plasmaMedia.glow;
                break;
            case PP_SPARK:
                size = p->size * (1.0f - 0.5f * u);
                fade = (1.0f - u) * (1.0f - u);
                re.customShader = plasmaMedia.glow;
                break;
            case PP_SPLASH:
                size = p->size * (p->stopTime && age >= p->stopTime ? 1.25f : 1.0f) * (1.0f - u * u);
                fade = 1.0f - u;
                // Sizzles once stuck.
                if (p->stopTime && age >= p->stopTime) {
                    fade *= 0.75f + 0.25f * (float)sin(age * 0.09f + p->seed);
                }
                re.customShader = plasmaMedia.glow;
                break;
            default: // PP_INFALL
                size = p->size * (1.0f - 0.6f * u);
                fade = 0.4f + 0.6f * u;
                re.customShader = plasmaMedia.glow;
                break;
        }
        if (size <= 0.05f) {
            continue;
        }
        re.radius = size;
        re.rotation = (float)(p->seed & 359);
        // Additive: the colour is the brightness.
        re.shaderRGBA[0] = (byte)(p->color[0] * fade);
        re.shaderRGBA[1] = (byte)(p->color[1] * fade);
        re.shaderRGBA[2] = (byte)(p->color[2] * fade);
        re.shaderRGBA[3] = 255;
        trap_R_AddRefEntityToScene(&re);
        plasmaStats.parts++;
    }
}

/*
=====================================================================
Arcs (jelly)
=====================================================================
*/

/* A camera-facing strip from a to b (additive arc). */
static void CG_PlasmaStrip(const vec3_t a, const vec3_t b, float width, const byte* color) {
    byte rgba[4];

    rgba[0] = color[0];
    rgba[1] = color[1];
    rgba[2] = color[2];
    rgba[3] = 255;
    CG_PlasmaQuad(a, b, width, plasmaMedia.arc, rgba);
}

/* A jagged electric arc from a to b, its shape fixed by seed. */
static void CG_PlasmaArc(const vec3_t a, const vec3_t b, float jag, float width, int seed, const byte* color) {
    vec3_t dir, s1, s2, prev, next;
    float len;
    int i, segs = 6;

    VectorSubtract(b, a, dir);
    len = VectorNormalize(dir);
    if (len < 1.0f) {
        return;
    }
    PerpendicularVector(s1, dir);
    CrossProduct(dir, s1, s2);
    VectorCopy(a, prev);
    for (i = 1; i <= segs; i++) {
        float f = i / (float)segs;
        float env = (float)sin(f * M_PI);

        VectorMA(a, len * f, dir, next);
        if (i < segs) {
            VectorMA(next, CG_PlasmaCRand(seed, i * 2) * jag * env, s1, next);
            VectorMA(next, CG_PlasmaCRand(seed, i * 2 + 1) * jag * env, s2, next);
        }
        CG_PlasmaStrip(prev, next, width, color);
        VectorCopy(next, prev);
    }
    plasmaStats.arcs++;
}

/*
=====================================================================
Bolts in flight
=====================================================================
*/

typedef struct {
    int style;
    int seed;
    int owner;
    float age;     // seconds
    vec3_t origin;
    vec3_t velocity;
} plasmaBoltState_t;

/*
The sprite fallback for renderers without the plasma pass: a few soft lobes
moving like the traced shape, a dark core for the void.
*/
static void CG_PlasmaFallbackBolt(const plasmaBoltState_t* b, const byte* tint) {
    const plasmaStyle_t* ps = &plasmaStyles[b->style];
    refEntity_t re;
    int i, lobes = b->style == PS_GOO ? 4 : (b->style == PS_MERCURY ? 3 : 1);
    float r = ps->radius;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SPRITE;

    for (i = 0; i < lobes; i++) {
        vec3_t off;
        float t = b->age;

        off[0] = (float)sin(t * (5.1f + i * 1.3f) + i * 1.7f + b->seed) * r * 0.35f;
        off[1] = (float)sin(t * (6.3f + i * 0.9f) + i * 2.9f + b->seed) * r * 0.35f;
        off[2] = (float)sin(t * (4.7f + i * 1.7f) + i * 4.3f + b->seed) * r * 0.35f;
        if (b->style == PS_MERCURY && i > 0) {
            vec3_t back;

            VectorNormalize2(b->velocity, back);
            VectorScale(back, -r * (0.9f + 0.7f * i * (float)fabs(sin(t * 6.0f + i))), off);
        }
        VectorAdd(b->origin, off, re.origin);
        re.radius = r * (lobes > 1 ? 1.3f : 2.0f) * (i ? 0.7f : 1.0f);
        if (b->style == PS_MERCURY) {
            re.customShader = plasmaMedia.bead;
            re.radius *= 1.2f;  // the bead shader is half glow
            re.shaderRGBA[0] = tint[0];
            re.shaderRGBA[1] = tint[1];
            re.shaderRGBA[2] = tint[2];
            re.shaderRGBA[3] = 255;
        } else {
            re.customShader = plasmaMedia.glow;
            re.shaderRGBA[0] = tint[0];
            re.shaderRGBA[1] = tint[1];
            re.shaderRGBA[2] = tint[2];
            re.shaderRGBA[3] = 255;
        }
        trap_R_AddRefEntityToScene(&re);
    }

    if (b->style == PS_STAR || b->style == PS_JELLY || b->style == PS_GOO) {
        // A white-hot heart.
        VectorCopy(b->origin, re.origin);
        re.customShader = plasmaMedia.glow;
        re.radius = r * 0.9f;
        re.shaderRGBA[0] = re.shaderRGBA[1] = re.shaderRGBA[2] = 200;
        trap_R_AddRefEntityToScene(&re);
    }
    if (b->style == PS_VOID) {
        VectorCopy(b->origin, re.origin);
        re.customShader = plasmaMedia.dark;
        re.radius = r * 0.9f;
        re.shaderRGBA[3] = 255;
        trap_R_AddRefEntityToScene(&re);
    }
}

/* Electric jelly: now and then an arc jumps to a surface it passes close to. */
static void CG_PlasmaJellyJump(const plasmaBoltState_t* b, int entityNum, const byte* tint) {
    int slot = (int)(b->age * 1000.0f) / 70;
    int seed = b->seed * 131 + slot;
    float phase = (b->age * 1000.0f - slot * 70) / 70.0f;
    vec3_t dir, end;
    trace_t tr;
    byte col[3];

    if (phase > 0.55f || CG_PlasmaRand(seed, 0) < 0.35f) {
        return;
    }
    dir[0] = CG_PlasmaCRand(seed, 1);
    dir[1] = CG_PlasmaCRand(seed, 2);
    dir[2] = CG_PlasmaCRand(seed, 3) - 0.4f; // floors more often
    if (VectorNormalize(dir) < 0.01f) {
        return;
    }
    VectorMA(b->origin, 64.0f, dir, end);
    CG_Trace(&tr, b->origin, NULL, NULL, end, entityNum, MASK_SOLID);
    if (tr.fraction >= 1.0f || tr.startsolid) {
        return;
    }
    col[0] = (byte)(170 + tint[0] / 3);
    col[1] = (byte)(170 + tint[1] / 3);
    col[2] = 255;
    {
        float f = 1.0f - phase / 0.55f;

        col[0] = (byte)(col[0] * f);
        col[1] = (byte)(col[1] * f);
        col[2] = (byte)(col[2] * f);
    }
    CG_PlasmaArc(b->origin, tr.endpos, 64.0f * tr.fraction * 0.18f, 2.2f, seed + (int)(phase * 4.0f) * 7, col);
}

/* Trail particles, one every dropStep ms of the bolt's life. */
static void CG_PlasmaTrailParts(const plasmaBoltState_t* b, int entityNum, int trTime, const trajectory_t* pos, const byte* tint) {
    const plasmaStyle_t* ps = &plasmaStyles[b->style];
    plasmaTrail_t* tr = &plasmaTrails[entityNum];
    int step = ps->dropStep;
    int now, k;

    if (!step || !cg_plasmaTrail.integer) {
        return;
    }
    now = (cg.time - trTime) / step;
    if (tr->trTime != trTime || tr->lastStep > now) {
        tr->trTime = trTime;
        tr->lastStep = now - 1;
    }
    // Never a burst after a hitch.
    if (now - tr->lastStep > 8) {
        tr->lastStep = now - 8;
    }
    for (k = tr->lastStep + 1; k <= now; k++) {
        int t = trTime + k * step;
        int seed = b->seed * 977 + k;
        plasmaPart_t* p;
        vec3_t at;

        if (k < 1) {
            continue;
        }
        BG_EvaluateTrajectory(pos, t, at);
        p = CG_PlasmaAllocPart();
        p->start = t;
        p->seed = seed;
        VectorCopy(at, p->org);
        p->org[0] += CG_PlasmaCRand(seed, 1) * ps->radius * 0.5f;
        p->org[1] += CG_PlasmaCRand(seed, 2) * ps->radius * 0.5f;
        p->org[2] += CG_PlasmaCRand(seed, 3) * ps->radius * 0.5f;
        p->vel[0] = CG_PlasmaCRand(seed, 4) * 30.0f;
        p->vel[1] = CG_PlasmaCRand(seed, 5) * 30.0f;
        p->vel[2] = CG_PlasmaCRand(seed, 6) * 30.0f;
        p->color[0] = tint[0];
        p->color[1] = tint[1];
        p->color[2] = tint[2];
        switch (b->style) {
            case PS_STAR:
                p->kind = PP_SPARK;
                p->life = 220 + (int)(CG_PlasmaRand(seed, 7) * 160.0f);
                p->size = 1.2f + CG_PlasmaRand(seed, 8) * 1.2f;
                p->gravity = -40.0f; // rises
                p->color[0] = (byte)MIN(255, tint[0] + 120);
                p->color[1] = (byte)MIN(255, tint[1] + 60);
                break;
            case PS_MERCURY:
                p->kind = PP_BEAD;
                p->life = 600 + (int)(CG_PlasmaRand(seed, 7) * 300.0f);
                p->size = 0.9f + CG_PlasmaRand(seed, 8) * 0.8f;
                p->gravity = 500.0f;
                VectorScale(p->vel, 2.0f, p->vel);
                CG_PlasmaLanding(p);
                break;
            default:
                p->kind = PP_DROPLET;
                p->life = 260 + (int)(CG_PlasmaRand(seed, 7) * 200.0f);
                p->size = 1.6f + CG_PlasmaRand(seed, 8) * 1.6f;
                p->gravity = 120.0f;
                break;
        }
    }
    tr->lastStep = now;
}

static void CG_PlasmaDrawBolt(const plasmaBoltState_t* b, qboolean renderer) {
    const plasmaStyle_t* ps = &plasmaStyles[b->style];
    byte tint[3];
    float speed, dist, lensFade;
    vec3_t dir;

    CG_PlasmaTint(b->style, b->owner, tint);
    speed = VectorNormalize2(b->velocity, dir);
    dist = Distance(b->origin, cg.refdef.vieworg);

    if (renderer) {
        refEntity_t re;
        float spring = 0.35f * (float)exp(-b->age * 7.0f) * (float)cos(b->age * 32.0f + (b->seed & 7));
        float stretch = ps->stretch * MIN(speed / 2000.0f, 1.0f) + (ps->stretch > 0.0f ? spring : 0.0f);

        // Your own shots: no bend until they are out of the way.
        lensFade = CG_PlasmaSmooth((dist - 48.0f) / 140.0f) * CG_PlasmaSmooth(b->age / 0.06f);

        memset(&re, 0, sizeof(re));
        re.reType = RT_PLASMA;
        VectorCopy(b->origin, re.origin);
        // Never quite zero: the void tilts its disk to the flight direction it
        // carries.
        VectorScale(dir, MAX(stretch, 0.002f), re.oldorigin);
        re.radius = ps->radius;
        re.frame = b->style;
        re.oldframe = 0;
        re.shaderTime = b->age;
        re.skinNum = b->seed & 1023;
        re.shaderRGBA[0] = tint[0];
        re.shaderRGBA[1] = tint[1];
        re.shaderRGBA[2] = tint[2];
        re.shaderRGBA[3] = 255;
        re.shaderTexCoord[0] = ps->lens * lensFade;
        re.shaderTexCoord[1] = 0.5f + 0.9f * (float)exp(-b->age * 5.0f);
        trap_R_AddRefEntityToScene(&re);
    } else {
        CG_PlasmaFallbackBolt(b, tint);
    }

    if (ps->light > 0.0f && cg_plasmaLight.integer) {
        CG_AddEffectLight(b->origin, ps->light, ps->lightColor[0], ps->lightColor[1], ps->lightColor[2]);
    }
    plasmaStats.bolts++;
}

/*
Called by CG_Missile for a plasma bolt when cg_plasmaStyle is 3 to 7, in
place of the plasma sprite.  origin is where it is drawn (the lead offset
already added).
*/
void CG_PlasmaBolt(centity_t* cent, const vec3_t origin) {
    const entityState_t* s1 = &cent->currentState;
    plasmaBoltState_t b;
    byte tint[3];
    int launch;

    CG_PlasmaRegister();
    b.style = CG_PlasmaStyle();
    if (b.style < 0) {
        return;
    }
    launch = s1->pos.trTime;
    b.age = MAX(0, cg.time - launch) / 1000.0f;
    b.seed = (int)(CG_PlasmaHash((unsigned int)s1->number * 2654435761U ^ (unsigned int)launch) & 0x7fffffff);
    b.owner = s1->clientNum;
    VectorCopy(origin, b.origin);
    BG_EvaluateTrajectoryDelta(&s1->pos, cg.time, b.velocity);

    CG_PlasmaDrawBolt(&b, CG_PlasmaRendererBolts());

    CG_PlasmaTint(b.style, b.owner, tint);
    if (s1->pos.trType != TR_STATIONARY) {
        CG_PlasmaTrailParts(&b, s1->number, launch, &s1->pos, tint);
    }
    if (b.style == PS_JELLY) {
        CG_PlasmaJellyJump(&b, s1->number, tint);
    }
}

/*
=====================================================================
Impacts
=====================================================================
*/

static void CG_PlasmaImpactParts(const plasmaImpact_t* im) {
    int i, n;
    vec3_t s1, s2;

    PerpendicularVector(s1, im->normal);
    CrossProduct(im->normal, s1, s2);

    switch (im->style) {
        case PS_GOO:
            n = im->flesh ? 4 : 7;
            break;
        case PS_STAR:
            n = 12;
            break;
        case PS_MERCURY:
            n = im->flesh ? 4 : 9;
            break;
        case PS_VOID:
            n = 16;
            break;
        default:
            n = 0;
            break;
    }

    for (i = 0; i < n; i++) {
        plasmaPart_t* p = CG_PlasmaAllocPart();
        int seed = im->seed * 31 + i;
        float a = (i + CG_PlasmaRand(seed, 0) * 0.8f) * 6.2832f / n;
        float out = 0.35f + 0.65f * CG_PlasmaRand(seed, 1);
        vec3_t radial;

        VectorScale(s1, (float)cos(a), radial);
        VectorMA(radial, (float)sin(a), s2, radial);

        p->start = im->start;
        p->seed = seed;
        p->color[0] = im->color[0];
        p->color[1] = im->color[1];
        p->color[2] = im->color[2];
        VectorMA(im->origin, 1.5f, im->normal, p->org);

        switch (im->style) {
            case PS_GOO:
                p->kind = PP_SPLASH;
                p->life = 700 + (int)(CG_PlasmaRand(seed, 2) * 500.0f);
                p->size = 1.8f + CG_PlasmaRand(seed, 3) * 1.8f;
                p->gravity = 600.0f;
                VectorScale(radial, 120.0f * out, p->vel);
                VectorMA(p->vel, 90.0f + 110.0f * CG_PlasmaRand(seed, 4), im->normal, p->vel);
                CG_PlasmaLanding(p);
                break;
            case PS_STAR:
                p->kind = PP_SPARK;
                p->life = 250 + (int)(CG_PlasmaRand(seed, 2) * 300.0f);
                p->size = 1.0f + CG_PlasmaRand(seed, 3) * 1.4f;
                p->gravity = 200.0f;
                VectorScale(radial, 220.0f * out, p->vel);
                VectorMA(p->vel, 160.0f * CG_PlasmaRand(seed, 4), im->normal, p->vel);
                p->color[0] = (byte)MIN(255, im->color[0] + 140);
                p->color[1] = (byte)MIN(255, im->color[1] + 70);
                break;
            case PS_MERCURY:
                p->kind = PP_BEAD;
                p->life = 1400 + (int)(CG_PlasmaRand(seed, 2) * 900.0f);
                p->size = 0.9f + CG_PlasmaRand(seed, 3) * 1.4f;
                p->gravity = 650.0f;
                VectorScale(radial, 140.0f * out, p->vel);
                VectorMA(p->vel, 70.0f + 120.0f * CG_PlasmaRand(seed, 4), im->normal, p->vel);
                CG_PlasmaLanding(p);
                break;
            default: { // PS_VOID: pulled in from a shell, spiralling
                vec3_t up;
                float r = 22.0f + 18.0f * CG_PlasmaRand(seed, 2);

                p->kind = PP_INFALL;
                p->life = (int)(PLASMA_IMPLODE * 1000.0f) + 30 + (int)(CG_PlasmaRand(seed, 3) * 40.0f);
                p->size = 1.0f + CG_PlasmaRand(seed, 4) * 1.2f;
                VectorMA(im->origin, 8.0f, im->normal, p->target);
                VectorMA(radial, 0.3f + 0.7f * CG_PlasmaRand(seed, 5), im->normal, up);
                VectorNormalize(up);
                VectorMA(p->target, r, up, p->org);
                CrossProduct(up, im->normal, p->vel);
                VectorScale(p->vel, r, p->vel);
                p->color[0] = (byte)MIN(255, im->color[0] + 60);
                p->color[1] = (byte)MIN(255, im->color[1] + 60);
                break;
            }
        }
    }
}

/*
Called by CG_MissileHitWall (flesh qfalse) and CG_MissileHitPlayer (qtrue)
for a plasma bolt when cg_plasmaStyle is 3 to 7.  light: add the impact's
light pulse (qfalse when cg_lightFx already gave it one).  Returns qfalse
for the classic styles, which keep the stock impact.
*/
qboolean CG_PlasmaImpact(const vec3_t origin, const vec3_t dir, qboolean flesh, qboolean light) {
    plasmaImpact_t* im = NULL;
    int i, style, oldest = 0;
    vec3_t n;

    CG_PlasmaRegister();
    style = CG_PlasmaStyle();
    if (style < 0) {
        return qfalse;
    }

    for (i = 0; i < MAX_PLASMA_IMPACTS; i++) {
        if (!plasmaImpacts[i].active) {
            im = &plasmaImpacts[i];
            break;
        }
        if (plasmaImpacts[i].start < plasmaImpacts[oldest].start) {
            oldest = i;
        }
    }
    if (!im) {
        im = &plasmaImpacts[oldest];
    }

    if (VectorNormalize2(dir, n) < 0.01f) {
        VectorSet(n, 0, 0, 1);
    }

    memset(im, 0, sizeof(*im));
    im->active = qtrue;
    im->style = style;
    im->start = cg.time;
    im->seed = CG_PlasmaPosSeed(origin, cg.time);
    im->flesh = flesh;
    im->light = light;
    VectorCopy(origin, im->origin);
    VectorCopy(n, im->normal);
    CG_PlasmaTint(style, -1, im->color);

    // What stays on the wall.
    if (!flesh) {
        float rot = CG_PlasmaRand(im->seed, 99) * 360.0f;

        switch (style) {
            case PS_GOO:
                CG_ImpactMark(plasmaMedia.gooMark, origin, n, rot, 0.12f, 0.3f, 0.75f, 0.85f, qtrue, 13.0f, qfalse);
                break;
            case PS_STAR:
                CG_ImpactMark(cgs.media.burnMarkShader, origin, n, rot, 1, 1, 1, 1, qfalse, 11.0f, qfalse);
                break;
            case PS_JELLY:
                CG_ImpactMark(cgs.media.energyMarkShader, origin, n, rot, 0.7f, 0.6f, 1.0f, 1, qtrue, 14.0f, qfalse);
                break;
            case PS_VOID:
                CG_ImpactMark(cgs.media.burnMarkShader, origin, n, rot, 0.8f, 0.6f, 1.0f, 1, qfalse, 9.0f, qfalse);
                break;
            default:
                break;
        }
    }

    CG_PlasmaImpactParts(im);
    return qtrue;
}

static float CG_PlasmaImpactLife(const plasmaImpact_t* im) {
    switch (im->style) {
        case PS_GOO: return im->flesh ? 0.4f : 1.6f;
        case PS_STAR: return im->flesh ? 0.4f : 2.2f;
        case PS_JELLY: return 0.4f;
        case PS_MERCURY: return 0.3f;
        default: return 0.45f;
    }
}

static void CG_AddPlasmaImpact(plasmaImpact_t* im, qboolean renderer) {
    const plasmaStyle_t* ps = &plasmaStyles[im->style];
    float e = (cg.time - im->start) / 1000.0f;
    float rot = CG_PlasmaRand(im->seed, 99) * 360.0f;

    if (e < 0.0f || e >= CG_PlasmaImpactLife(im) || CG_PlasmaStyle() < 0) {
        im->active = qfalse;
        return;
    }
    plasmaStats.impacts++;

    // The implosion and the pop (not for the mercury: it only splashes).
    if (im->style != PS_MERCURY && e < PLASMA_IMPLODE + PLASMA_POP) {
        vec3_t at;

        VectorMA(im->origin, ps->radius * 0.9f, im->normal, at);
        if (renderer) {
            refEntity_t re;
            float k = CG_PlasmaSmooth(e / PLASMA_IMPLODE);

            memset(&re, 0, sizeof(re));
            re.reType = RT_PLASMA;
            VectorCopy(at, re.origin);
            VectorCopy(im->normal, re.axis[0]);
            re.radius = ps->radius * (im->style == PS_STAR ? 1.4f : 1.0f);
            re.frame = im->style;
            re.oldframe = 1;
            re.shaderTime = e;
            re.skinNum = im->seed & 1023;
            re.shaderRGBA[0] = im->color[0];
            re.shaderRGBA[1] = im->color[1];
            re.shaderRGBA[2] = im->color[2];
            re.shaderRGBA[3] = 255;
            // Pulled in harder and harder, then let go.
            re.shaderTexCoord[0] = ps->impactLens * (0.3f + 0.7f * k);
            re.shaderTexCoord[1] = 1.2f;
            trap_R_AddRefEntityToScene(&re);
        } else {
            // Sprites: a contracting glow, then an expanding ring of light.
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SPRITE;
            VectorCopy(at, re.origin);
            re.customShader = plasmaMedia.glow;
            if (e < PLASMA_IMPLODE) {
                re.radius = ps->radius * 2.0f * (1.0f - 0.7f * e / PLASMA_IMPLODE);
            } else {
                re.radius = ps->radius * (1.5f + 5.0f * (e - PLASMA_IMPLODE) / PLASMA_POP);
            }
            {
                float f = e < PLASMA_IMPLODE ? 1.0f : 1.0f - (e - PLASMA_IMPLODE) / PLASMA_POP;

                re.shaderRGBA[0] = (byte)(im->color[0] * f);
                re.shaderRGBA[1] = (byte)(im->color[1] * f);
                re.shaderRGBA[2] = (byte)(im->color[2] * f);
            }
            re.shaderRGBA[3] = 255;
            trap_R_AddRefEntityToScene(&re);
        }
    }

    // A light pulse: dim while it falls in, bright at the pop, then gone.
    if (im->light && cg_plasmaLight.integer && e < 0.5f) {
        float pulse = e < PLASMA_IMPLODE ? 0.35f * e / PLASMA_IMPLODE : (float)exp(-(e - PLASMA_IMPLODE) / 0.09f);
        float radius = (im->style == PS_STAR ? 260.0f : 180.0f) * pulse;
        vec3_t at;

        if (radius > 8.0f) {
            VectorMA(im->origin, 10.0f, im->normal, at);
            CG_AddEffectLight(at, radius, ps->lightColor[0], ps->lightColor[1], ps->lightColor[2]);
        }
    }

    if (im->flesh) {
        return;
    }

    switch (im->style) {
        case PS_GOO: {
            // The splash glows and sizzles while it cools.
            float life = 1.6f;
            float f = 1.0f - e / life;
            float sizzle = 0.8f + 0.2f * (float)sin(e * 95.0f + (im->seed & 63)) * (float)sin(e * 37.0f);

            f = f * f * sizzle * (e < 0.08f ? e / 0.08f : 1.0f);
            CG_ImpactMark(plasmaMedia.gooGlow, im->origin, im->normal, rot,
                          im->color[0] / 255.0f * f, im->color[1] / 255.0f * f, im->color[2] / 255.0f * f, 1,
                          qfalse, 13.0f, qtrue);
            break;
        }
        case PS_STAR: {
            // A scorch that cools: white, then the tint, then a dull red.
            float life = 2.2f;
            float f = 1.0f - e / life;
            float r, g, b;

            f = f * f;
            r = 1.0f * f;
            g = (0.4f + 0.6f * CG_PlasmaSmooth(1.0f - e / 0.6f)) * f * f;
            b = (0.2f + 0.8f * CG_PlasmaSmooth(1.0f - e / 0.35f)) * f * f * f;
            CG_ImpactMark(plasmaMedia.scorchGlow, im->origin, im->normal, rot, r, g, b, 1, qfalse, 10.0f, qtrue);
            break;
        }
        case PS_JELLY: {
            // Arcs crawl over the surface for ~300 ms, re-forking every 40 ms.
            int i, slot = (int)(e * 1000.0f) / 40;
            float f = 1.0f - e / 0.4f;
            vec3_t s1, s2;
            byte col[3];

            if (f <= 0.0f) {
                break;
            }
            PerpendicularVector(s1, im->normal);
            CrossProduct(im->normal, s1, s2);
            col[0] = (byte)(200 * f);
            col[1] = (byte)(210 * f);
            col[2] = (byte)(255 * f);
            for (i = 0; i < 4; i++) {
                int seed = im->seed * 17 + slot * 5 + i;
                float a = (i + CG_PlasmaRand(seed, 0) * 0.6f) * 6.2832f / 4.0f + e * 3.0f;
                float len = 10.0f + 26.0f * CG_PlasmaRand(seed, 1) * (0.4f + e * 2.0f);
                vec3_t a0, a1, dir;

                VectorScale(s1, (float)cos(a), dir);
                VectorMA(dir, (float)sin(a), s2, dir);
                VectorMA(im->origin, 1.0f, im->normal, a0);
                VectorMA(a0, len, dir, a1);
                CG_PlasmaArc(a0, a1, len * 0.22f, 1.6f, seed, col);
            }
            break;
        }
        default:
            break;
    }
}

/*
=====================================================================
plasmatest
=====================================================================
*/

/*
plasmatest [count] [style] [distance] [seconds]

Spawns count bolts (default 30) of a style (1..7, default cg_plasmaStyle;
1 and 2 draw the stock plasma sprite, the reference for timing)
circling in front of the view at distance (default 320) for seconds
(default 10, 0 stops), each one also popping every 0.6 s at a point on the
floor-facing plane in front.  For stills and for timing the renderer pass
(r_plasmaProfile) with a fixed load.  Needs a demo or sv_cheats 1.
*/
void CG_PlasmaTest_f(void) {
    int style;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("plasmatest needs a demo or sv_cheats 1\n");
        return;
    }
    CG_PlasmaRegister();
    plasmaTest.count = trap_Argc() > 1 ? atoi(CG_Argv(1)) : 30;
    style = trap_Argc() > 2 ? atoi(CG_Argv(2)) : cg_plasmaStyle.integer;
    plasmaTest.dist = trap_Argc() > 3 ? atof(CG_Argv(3)) : 320.0f;
    plasmaTest.start = cg.time;
    plasmaTest.until = cg.time + (trap_Argc() > 4 ? atoi(CG_Argv(4)) : 10) * 1000;
    plasmaTest.count = plasmaTest.count < 0 ? 0 : (plasmaTest.count > MAX_PLASMA_TEST ? MAX_PLASMA_TEST : plasmaTest.count);
    plasmaTest.style = style - 3;
    if (plasmaTest.style >= PLASMA_STYLES) {
        plasmaTest.style = 0;
    }
    if (plasmaTest.style < 0) {
        plasmaTest.style = -1;
    }
    if (plasmaTest.dist < 32.0f) {
        plasmaTest.dist = 32.0f;
    }
    VectorCopy(cg.refdef.vieworg, plasmaTest.origin);
    AxisCopy(cg.refdef.viewaxis, plasmaTest.axis);
    CG_Printf("plasmatest: %d %s bolts at %.0f units\n", plasmaTest.count, plasmaTest.style < 0 ? "stock" : plasmaStyles[plasmaTest.style].name, plasmaTest.dist);
}

static void CG_AddPlasmaTest(qboolean renderer) {
    int i, age;

    if (!plasmaTest.count) {
        return;
    }
    age = cg.time - plasmaTest.start;
    if (age < 0 || cg.time >= plasmaTest.until) {
        plasmaTest.count = 0;
        return;
    }
    for (i = 0; i < plasmaTest.count; i++) {
        plasmaBoltState_t b;
        float t = age / 1000.0f;
        float a = i * 6.2832f / plasmaTest.count + t * 0.6f;
        float ring = plasmaTest.dist * 0.45f * (0.55f + 0.45f * (i & 1));
        vec3_t fwd;

        memset(&b, 0, sizeof(b));
        b.style = plasmaTest.style;
        b.seed = (int)(CG_PlasmaHash((unsigned int)i * 7919U) & 0x7fffffff);
        b.owner = -1;
        // Ages loop so the spring and shape keep moving.
        b.age = fmodf(t + i * 0.137f, 1.2f);
        VectorMA(plasmaTest.origin, plasmaTest.dist * (0.8f + 0.4f * ((i * 7) % 5) / 4.0f), plasmaTest.axis[0], b.origin);
        VectorMA(b.origin, ring * (float)cos(a), plasmaTest.axis[1], b.origin);
        VectorMA(b.origin, ring * 0.6f * (float)sin(a), plasmaTest.axis[2], b.origin);
        // Moving sideways round the ring, fast.
        VectorScale(plasmaTest.axis[1], -(float)sin(a), fwd);
        VectorMA(fwd, 0.6f * (float)cos(a), plasmaTest.axis[2], fwd);
        VectorMA(fwd, 0.5f, plasmaTest.axis[0], fwd);
        VectorScale(fwd, 1800.0f, b.velocity);
        if (b.style < 0) {
            // The stock bolt, as CG_Missile draws it.
            refEntity_t re;

            memset(&re, 0, sizeof(re));
            re.reType = RT_SPRITE;
            VectorCopy(b.origin, re.origin);
            VectorCopy(b.origin, re.oldorigin);
            re.radius = 16;
            re.customShader = cgs.media.plasmaBallShader;
            trap_R_AddRefEntityToScene(&re);
            continue;
        }
        CG_PlasmaDrawBolt(&b, renderer);
    }
}

/*
=====================================================================
Per frame
=====================================================================
*/

void CG_AddPlasmaFx(void) {
    qboolean renderer;
    int i;

    CG_PlasmaRegister();

    // A seek back in a demo: what has not happened yet goes.
    if (cg.time < plasmaLastTime) {
        for (i = 0; i < MAX_PLASMA_IMPACTS; i++) {
            if (plasmaImpacts[i].start > cg.time) {
                plasmaImpacts[i].active = qfalse;
            }
        }
        memset(plasmaTrails, 0, sizeof(plasmaTrails));
    }
    plasmaLastTime = cg.time;

    renderer = CG_PlasmaRendererBolts();

    CG_AddPlasmaTest(renderer);
    for (i = 0; i < MAX_PLASMA_IMPACTS; i++) {
        if (plasmaImpacts[i].active) {
            CG_AddPlasmaImpact(&plasmaImpacts[i], renderer);
        }
    }
    CG_AddPlasmaParts();

    if (cg_plasmaStats.integer) {
        plasmaStats.frames++;
        if (cg_plasmaStats.integer >= 2 || cg.time - plasmaStats.lastPrint >= 1000 || cg.time < plasmaStats.lastPrint) {
            CG_Printf("plasma: t=%d style=%d %s, per frame: %.1f bolts %.1f impacts %.1f particles %.1f arcs\n", cg.time,
                      cg_plasmaStyle.integer, renderer ? "pass" : "sprites",
                      plasmaStats.bolts / (float)plasmaStats.frames, plasmaStats.impacts / (float)plasmaStats.frames,
                      plasmaStats.parts / (float)plasmaStats.frames, plasmaStats.arcs / (float)plasmaStats.frames);
            memset(&plasmaStats, 0, sizeof(plasmaStats));
            plasmaStats.lastPrint = cg.time;
        }
    }
}

/* Cleared on a new level. */
void CG_PlasmaClear(void) {
    memset(plasmaParts, 0, sizeof(plasmaParts));
    memset(plasmaImpacts, 0, sizeof(plasmaImpacts));
    memset(plasmaTrails, 0, sizeof(plasmaTrails));
    memset(&plasmaTest, 0, sizeof(plasmaTest));
    plasmaPartNext = 0;
    plasmaLastTime = 0;
}
