/*
===========================================================================
Copyright (C) 2026 ioquakelive contributors

This file is part of ioquakelive source code.

ioquakelive source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

ioquakelive source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with ioquakelive source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#include "cg_local.h"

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

Each frame what is alive goes to the renderer as RT_FLUID ref entities; the
renderer does the rest (tr_fluid.c). The mist of cg_gore and the dye clouds
in water go the same way as gaussian volumes, and the stains get a wet film
that dries (cg_gorestain.c).

cg_goreQuality 0 keeps the FX-16 sprites. 2 is for video capture: more,
finer drops and longer streams here, full resolution and screen space
reflections in the renderer.

Everything follows cg.time: slow motion and demos replay it; time going
back (a seek) clears it.

=============================================================================
*/

#define GF_MAX 2048
#define GF_FLY 0
#define GF_STUCK 1
#define GF_WATER 2
#define GF_STEP 16          // ms, longest integration step
#define GF_GRAVITY 800.0f
#define GF_CELL 10.0f       // merge grid
#define GF_HASH 1024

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
    float trail;        // stuck on a wall: how far it has run since its last trail mark
    int next;           // merge grid chain
} gfDrop_t;

static struct {
    gfDrop_t d[GF_MAX];
    int next;
    int lastTime;
    int capsTime, caps;
    int seed;
    int hash[GF_HASH];
} gf;

/* Liquid gore on: cg_gore, cg_goreQuality and a renderer that draws it. */
qboolean CG_GoreFluidOn(void) {
    if (cg_goreQuality.integer < 1 || !CG_GoreActive()) {
        return qfalse;
    }
    if (gf.capsTime != cg.time || !gf.capsTime) {
        gf.capsTime = cg.time;
        gf.caps = (int)trap_Cvar_VariableValue("r_fluidCaps");
    }
    return (qboolean)(gf.caps > 0);
}

void CG_GoreFluidClear(void) {
    memset(gf.d, 0, sizeof(gf.d));
    gf.next = 0;
    gf.lastTime = 0;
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
    gfDrop_t* d = CG_GoreFluidAlloc();
    vec3_t axis;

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
}

static void CG_GoreFluidKill(gfDrop_t* d) {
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

static void CG_GoreFluidStuck(gfDrop_t* d, float dt) {
    vec3_t down, a, b;
    trace_t tr;
    float target, age, k, c;

    age = (cg.time - d->stateTime) * 0.001f;
    if (cg.time - d->stateTime >= d->life) {
        CG_GoreFluidKill(d);
        return;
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

        VectorMA(d->pos, dt, d->vel, newPos);
        // still on the surface? past an edge it falls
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
        CG_Trace(&tr, d->pos, NULL, NULL, newPos, -1, CONTENTS_SOLID);
        if (tr.fraction == 1.0f) {
            if (d->normal[2] <= 0.7f && d->normal[2] > -0.7f && d->markKind >= 0) {
                // running down a wall: it leaves a thinning trail behind
                d->trail += Distance(d->pos, newPos);
                if (d->trail > 1.0f + d->radius) {
                    d->trail = 0.0f;
                    CG_GoreFluidMark(d->pos, d->normal, d->radius * (0.9f + 0.3f * random()), GORE_STAIN_DROP);
                    d->radius *= 0.985f;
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

    for (i = 0; i < GF_HASH; i++) {
        gf.hash[i] = -1;
    }
    for (i = 0; i < GF_MAX; i++) {
        gfDrop_t* d = &gf.d[i];

        if (!d->active || d->state != GF_FLY || cg.time < d->born) {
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
    re.radius = r;
    age = (cg.time - d->born) * 0.001f;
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

    for (i = 0; i < GF_MAX; i++) {
        gfDrop_t* d = &gf.d[i];

        if (!d->active || cg.time < d->born) {
            continue;
        }
        // fixed steps of game time (a spurt born mid frame starts there)
        for (t = d->simTime; t < cg.time && d->active; t += step) {
            step = cg.time - t;
            if (step > GF_STEP) {
                step = GF_STEP;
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

    for (i = 0; i < GF_MAX; i++) {
        if (gf.d[i].active && cg.time >= gf.d[i].born) {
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
    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = FLUID_MIST;
    VectorCopy(origin, re.origin);
    re.radius = radius;
    re.shaderRGBA[0] = re.shaderRGBA[1] = re.shaderRGBA[2] = (byte)(255.0f * l);
    re.shaderRGBA[3] = (byte)(255.0f * (density > 1.0f ? 1.0f : density));
    re.skinNum = seed;
    re.shaderTime = age;
    re.oldframe = water ? 1 : 0;
    trap_R_AddRefEntityToScene(&re);
}

/*
A stain for the renderer's stain layer: the surface at `origin` with
`normal`, half extents `u`, `v` along it, the stain's texture coordinates
uv = offset + scale * (-1..1) over them, its shape `shader`, wetness (gloss)
0..1, thickness 0..2 and dryness (colour) 0..1; drain: for a run down a
wall how far it has drained from the top (0..1), -1 for anything else.
*/
void CG_GoreFluidWet(qhandle_t shader, const vec3_t origin, const vec3_t normal, const vec3_t u, const vec3_t v,
                     const float* uvOffset, const float* uvScale, float wetness, float thickness, float dryness,
                     float drain) {
    refEntity_t re;

    if (thickness <= 0.01f || !shader) {
        return;
    }
    memset(&re, 0, sizeof(re));
    re.reType = RT_FLUID;
    re.frame = FLUID_WET;
    re.customShader = shader;
    VectorCopy(origin, re.origin);
    VectorCopy(normal, re.axis[0]);
    VectorCopy(u, re.axis[1]);
    VectorCopy(v, re.axis[2]);
    re.oldorigin[0] = uvOffset[0];
    re.oldorigin[1] = uvOffset[1];
    re.shaderTexCoord[0] = uvScale[0];
    re.shaderTexCoord[1] = uvScale[1];
    re.shaderRGBA[3] = (byte)(255.0f * (wetness > 1.0f ? 1.0f : wetness < 0.0f ? 0.0f : wetness));
    re.shaderRGBA[0] = (byte)(127.5f * (thickness > 2.0f ? 2.0f : thickness));
    re.shaderRGBA[1] = (byte)(255.0f * (dryness > 1.0f ? 1.0f : dryness < 0.0f ? 0.0f : dryness));
    re.radius = (float)sqrt(VectorLengthSquared(u) + VectorLengthSquared(v));
    re.width = drain >= 0.0f ? 1.0f + drain : 0.0f;
    trap_R_AddRefEntityToScene(&re);
}
