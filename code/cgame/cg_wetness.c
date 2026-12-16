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
FX-42: wet surfaces (r_wetness in renderergl2).

The renderer keeps a wetness mask of the screen and lowers the roughness of
whatever is wet in it, so the cube maps and the screen space reflections
show a wet sheen.  Two things make surfaces wet:

  - the gore stain layer (cg_gorestain.c): every stain says how wet it
    leaves the surface under it, glossy for a fresh pool, less for a run
    down a wall, drying out over its life (cg_goreMarkTime);
  - water splashes, here: a player jumping into or out of the water, and a
    missile or bullet hitting the water, throw water at what is around the
    splash.  Where it lands (above the water) a wet patch stays a few
    seconds.  The patches are sent again every frame (RT_FLUID,
    FLUID_WATER_WET); there are at most WETP_MAX.

Nothing is sent unless the renderer takes the wet films (r_fluidCaps) and
r_wetness is on: 1 always, 2 only during demo playback.
*/

#include "cg_local.h"

#define WETP_MAX 64
#define WETP_SPLASHES_PER_FRAME 6
#define WETP_SURFACE_ABOVE 256.0f  // how far up from a hit in the water its surface is looked for
#define WETP_SURFACE_BELOW 64.0f   // and down from a hit or a player over it

typedef struct {
    vec3_t origin, normal;
    float radius, level;
    int time, life, seed;
} wetPatch_t;

static struct {
    wetPatch_t p[WETP_MAX];
    int next, count;
    int lastTime;
    int onTime;
    qboolean on;
    int splashTime, splashes;
} wp;

/* r_wetness, read once a frame: 1 always, 2 during demo playback. */
qboolean CG_WetnessOn(void) {
    if (wp.onTime != cg.time || !wp.onTime) {
        int v = (int)trap_Cvar_VariableValue("r_wetness");

        wp.onTime = cg.time;
        wp.on = (qboolean)((v == 1 || (v == 2 && cg.demoPlayback)) && ((int)trap_Cvar_VariableValue("r_fluidCaps") & 1));
    }
    return wp.on;
}

static qboolean CG_WetLiquid(const vec3_t p) {
    return (trap_CM_PointContents(p, 0) & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) != 0;
}

static qboolean CG_WetWater(const vec3_t p) {
    int c = trap_CM_PointContents(p, 0);
    return (c & CONTENTS_WATER) && !(c & (CONTENTS_SOLID | CONTENTS_SLIME | CONTENTS_LAVA));
}

/*
The water surface on the vertical line through p: from inside the water
up, or from above it down (WETP_SURFACE_BELOW).  qfalse when there is none.
*/
static qboolean CG_WetFindSurface(const vec3_t p, vec3_t surface) {
    vec3_t lo, hi, mid;
    float step;
    int i;

    VectorCopy(p, lo);
    VectorCopy(p, hi);
    if (CG_WetWater(p)) {
        // up out of it, 16 at a time
        for (step = 16.0f; step <= WETP_SURFACE_ABOVE; step += 16.0f) {
            hi[2] = p[2] + step;
            if (!CG_WetWater(hi)) {
                break;
            }
            lo[2] = hi[2];
        }
        if (step > WETP_SURFACE_ABOVE) {
            return qfalse;
        }
    } else {
        for (step = 8.0f; step <= WETP_SURFACE_BELOW; step += 8.0f) {
            lo[2] = p[2] - step;
            if (CG_WetWater(lo)) {
                break;
            }
            hi[2] = lo[2];
        }
        if (step > WETP_SURFACE_BELOW) {
            return qfalse;
        }
    }
    // lo is in the water, hi above it: halve it down to a unit
    for (i = 0; i < 5; i++) {
        VectorAdd(lo, hi, mid);
        VectorScale(mid, 0.5f, mid);
        if (CG_WetWater(mid)) {
            VectorCopy(mid, lo);
        } else {
            VectorCopy(mid, hi);
        }
    }
    VectorCopy(hi, surface);
    return qtrue;
}

static void CG_WetAddPatch(const vec3_t origin, const vec3_t normal, float radius, int life, float level) {
    wetPatch_t* w = &wp.p[wp.next];

    wp.next = (wp.next + 1) % WETP_MAX;
    if (wp.count < WETP_MAX) {
        wp.count++;
    }
    VectorMA(origin, 0.5f, normal, w->origin);
    VectorCopy(normal, w->normal);
    w->radius = radius;
    w->level = level;
    w->time = cg.time;
    w->life = life;
    w->seed = rand() & 1023;
}

/*
Water thrown out of a splash on the surface: a fan of throws, each a
straight line out and up a little, then down to where it lands.  A wall in
the way is wet where the throw meets it.  Nothing lands in the water, on the
sky or on what takes no marks.
*/
static void CG_WetThrow(const vec3_t surface, float strength) {
    int n = 5 + (int)(11.0f * strength), i;
    float reach = 40.0f + 150.0f * strength;

    for (i = 0; i < n; i++) {
        trace_t tr;
        vec3_t start, end, down, probe;
        float yaw = (i + crandom() * 0.4f) * (2.0f * M_PI / n), len = reach * (0.35f + 0.65f * random());

        VectorCopy(surface, start);
        start[2] += 4.0f + 6.0f * strength;
        end[0] = start[0] + cos(yaw) * len;
        end[1] = start[1] + sin(yaw) * len;
        end[2] = start[2] + len * (0.05f + 0.25f * random()) * strength;
        CG_Trace(&tr, start, NULL, NULL, end, ENTITYNUM_NONE, MASK_SOLID);
        if (tr.startsolid) {
            continue;
        }
        if (tr.fraction >= 1.0f) {
            // it falls from there
            VectorCopy(tr.endpos, start);
            VectorCopy(start, down);
            down[2] -= 160.0f + 2.0f * len;
            CG_Trace(&tr, start, NULL, NULL, down, ENTITYNUM_NONE, MASK_SOLID);
            if (tr.fraction >= 1.0f || tr.startsolid) {
                continue;
            }
        }
        if (tr.surfaceFlags & (SURF_SKY | SURF_NOIMPACT | SURF_NOMARKS)) {
            continue;
        }
        VectorMA(tr.endpos, 2.0f, tr.plane.normal, probe);
        if (CG_WetLiquid(probe)) {
            continue;  // back in the water (or under it)
        }
        CG_WetAddPatch(tr.endpos, tr.plane.normal, (6.0f + 16.0f * strength) * (0.6f + 0.7f * random()),
                       (int)((2500.0f + 4500.0f * strength) * (0.6f + 0.4f * random())),
                       tr.plane.normal[2] > 0.7f ? 0.8f + 0.2f * random() : 0.55f + 0.2f * random());
    }
}

/*
A splash at or near p (in the water, or up to WETP_SURFACE_BELOW over it),
strength 0..1: a rocket 1, a player jumping in 0.6, a bullet 0.2.
*/
void CG_WetSplash(const vec3_t p, float strength) {
    vec3_t surface;

    if (!CG_WetnessOn()) {
        return;
    }
    if (wp.splashTime != cg.time) {
        wp.splashTime = cg.time;
        wp.splashes = 0;
    }
    if (wp.splashes >= WETP_SPLASHES_PER_FRAME) {
        return;  // a shotgun blast into a pool is one splash's worth
    }
    if (!CG_WetFindSurface(p, surface)) {
        return;
    }
    wp.splashes++;
    CG_WetThrow(surface, strength < 0.05f ? 0.05f : strength > 1.0f ? 1.0f : strength);
}

/* A missile or bullet event: a splash when it hit the water or right over it. */
void CG_WetImpact(const vec3_t origin, int weapon) {
    float strength;

    switch (weapon) {
        case WP_ROCKET_LAUNCHER:
        case WP_GRENADE_LAUNCHER:
        case WP_BFG:
            strength = 1.0f;
            break;
        case WP_PLASMAGUN:
            strength = 0.45f;
            break;
        case WP_PROX_LAUNCHER:
            strength = 0.6f;
            break;
        default:
            strength = 0.2f;
            break;
    }
    CG_WetSplash(origin, strength);
}

/*
wetsplash [strength]: a test splash where the view meets the water (or
over it), to check the patches without a shot.  Client side only.
*/
void CG_WetSplashTest_f(void) {
    vec3_t end;
    trace_t tr;
    float strength = trap_Argc() > 1 ? atof(CG_Argv(1)) : 1.0f;
    int before = wp.next;

    VectorMA(cg.refdef.vieworg, 4096.0f, cg.refdef.viewaxis[0], end);
    CG_Trace(&tr, cg.refdef.vieworg, NULL, NULL, end, cg.snap ? cg.snap->ps.clientNum : 0,
             MASK_SOLID | CONTENTS_WATER);
    if (tr.fraction >= 1.0f) {
        CG_Printf("wetsplash: nothing in view\n");
        return;
    }
    wp.splashTime = 0;  // a test is never capped
    CG_WetSplash(tr.endpos, strength);
    CG_Printf("wetsplash %.2f at %.0f %.0f %.0f: %d patches\n", strength, tr.endpos[0], tr.endpos[1], tr.endpos[2],
              (wp.next - before + WETP_MAX) % WETP_MAX);
}

/* Every frame: the live patches to the renderer, drying as they go. */
void CG_AddWetPatches(void) {
    int i;

    if (cg.time < wp.lastTime) {
        wp.count = 0;  // demo seek
        wp.next = 0;
    }
    wp.lastTime = cg.time;
    if (!wp.count || !CG_WetnessOn()) {
        return;
    }
    for (i = 0; i < WETP_MAX; i++) {
        wetPatch_t* w = &wp.p[i];
        refEntity_t re;
        float age, wet;

        if (!w->life) {
            continue;
        }
        age = (float)(cg.time - w->time) / w->life;
        if (age >= 1.0f || age < 0.0f) {
            w->life = 0;
            continue;
        }
        // soaked at once, then drying from the edge in
        wet = w->level * (1.0f - age * age * (3.0f - 2.0f * age));
        memset(&re, 0, sizeof(re));
        re.reType = RT_FLUID;
        re.frame = FLUID_WATER_WET;
        VectorCopy(w->origin, re.origin);
        VectorCopy(w->normal, re.axis[0]);
        // it shrinks a little as it dries
        re.radius = w->radius * (0.75f + 0.25f * (1.0f - age));
        re.shaderRGBA[3] = (byte)(255.0f * wet);
        re.skinNum = w->seed;
        trap_R_AddRefEntityToScene(&re);
    }
}
