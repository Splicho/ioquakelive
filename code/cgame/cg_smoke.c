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

// Missile smoke modes (cg_smoke).
//
// 0 keeps the classic flat sprites.  1 and 2 hand every trail puff to the
// renderer as an RT_SMOKE event and let it light, soften and (in 2) simulate
// the smoke; see code/renderergl2/tr_smoke.c.  The renderer says what it can
// do through r_smokeCaps, so with another renderer, or without compute
// shaders for mode 2, the mode drops to what works.
//
// In mode 2 the smoke is also told what moves through it, so it can react:
// players and missiles every frame (CG_SmokeAddInteractions), explosions and
// rail shots when they happen.  These ride the same RT_SMOKE entity with
// their own types; see tr_types.h.

#include "cg_local.h"

int CG_SmokeMode(void) {
    static int frame = -1;
    static int mode;
    int caps;

    if (frame == cg.clientFrame)
        return mode;
    frame = cg.clientFrame;

    mode = cg_smoke.integer;
    if (mode <= 0) {
        mode = 0;
        return mode;
    }

    caps = (int)trap_Cvar_VariableValue("r_smokeCaps");
    if (mode > caps)
        mode = caps;
    return mode;
}

void CG_SmokeTrailPuff(const vec3_t origin, const vec3_t velocity, int time, int life, float radius, int trail, smokeTrailType_t type) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SMOKE;
    VectorCopy(origin, re.origin);
    VectorCopy(velocity, re.oldorigin);
    re.radius = radius;
    re.frame = time;
    re.oldframe = life;
    re.skinNum = trail;
    re.hModel = type;
    trap_R_AddRefEntityToScene(&re);
}

// Players and missiles of this frame, for the volumetric smoke to push around.
static void CG_SmokeMover(int id, smokeTrailType_t type, const vec3_t origin, const vec3_t velocity,
                          const vec3_t mins, const vec3_t maxs, float radius, int weapon) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SMOKE;
    VectorCopy(origin, re.origin);
    VectorCopy(velocity, re.oldorigin);
    if (mins)
        VectorCopy(mins, re.axis[0]);
    if (maxs)
        VectorCopy(maxs, re.axis[1]);
    re.radius = radius;
    re.frame = cg.time;
    re.oldframe = weapon;
    re.skinNum = id;
    re.hModel = type;
    trap_R_AddRefEntityToScene(&re);
}

static void CG_SmokePlayerBox(const entityState_t* es, vec3_t mins, vec3_t maxs) {
    int x, zd, zu;

    if (es->solid && es->solid != SOLID_BMODEL) {
        x = es->solid & 255;
        zd = (es->solid >> 8) & 255;
        zu = ((es->solid >> 16) & 255) - 32;
    } else {
        x = 15;
        zd = 24;
        zu = (es->eFlags & EF_DEAD) ? -8 : 32;
    }
    VectorSet(mins, -x, -x, -zd);
    VectorSet(maxs, x, x, zu);
}

void CG_SmokeAddInteractions(void) {
    int i;
    vec3_t mins, maxs;

    if (CG_SmokeMode() < 2 || !cg.snap)
        return;

    for (i = 0; i < cg.snap->numEntities; i++) {
        centity_t* cent = &cg_entities[cg.snap->entities[i].number];
        const entityState_t* es = &cent->currentState;

        if (!cent->currentValid || (es->eFlags & EF_NODRAW))
            continue;

        if (es->eType == ET_PLAYER) {
            if (es->clientNum == cg.snap->ps.clientNum)
                continue;   // the predicted entity below stands for it
            CG_SmokePlayerBox(es, mins, maxs);
            CG_SmokeMover(es->number, SMOKE_MOVER_PLAYER, cent->lerpOrigin, es->pos.trDelta, mins, maxs, 0.0f, 0);
        } else if (es->eType == ET_MISSILE) {
            float radius;
            vec3_t velocity;

            switch (es->weapon) {
                case WP_ROCKET_LAUNCHER:
                    radius = 12.0f;
                    break;
                case WP_GRENADE_LAUNCHER:
                case WP_PROX_LAUNCHER:
                    radius = 10.0f;
                    break;
                case WP_PLASMAGUN:
                    radius = 9.0f;
                    break;
                case WP_BFG:
                    radius = 18.0f;
                    break;
                default:
                    radius = 6.0f;
                    break;
            }
            BG_EvaluateTrajectoryDelta(&es->pos, cg.time, velocity);
            CG_SmokeMover(0x20000 + es->number, SMOKE_MOVER_MISSILE, cent->lerpOrigin, velocity, NULL, NULL, radius, es->weapon);
        }
    }

    // the player the camera follows is not among the snapshot entities
    if (cg.snap->ps.pm_type != PM_SPECTATOR && cg.snap->ps.pm_type != PM_INTERMISSION) {
        const centity_t* cent = &cg.predictedPlayerEntity;
        CG_SmokePlayerBox(&cent->currentState, mins, maxs);
        if (cg.predictedPlayerState.pm_flags & PMF_DUCKED)
            maxs[2] = 16;
        CG_SmokeMover(cg.snap->ps.clientNum, SMOKE_MOVER_PLAYER, cg.predictedPlayerState.origin, cg.predictedPlayerState.velocity, mins, maxs, 0.0f, 0);
    }
}

// A missile went off: a pulse of expanding hot air through the smoke.
void CG_SmokeExplosion(int weapon, const vec3_t origin) {
    vec3_t zero = {0, 0, 0};
    float radius;

    if (CG_SmokeMode() < 2)
        return;

    switch (weapon) {
        case WP_ROCKET_LAUNCHER:
        case WP_GRENADE_LAUNCHER:
        case WP_PROX_LAUNCHER:
            radius = 120.0f;
            break;
        case WP_BFG:
            radius = 160.0f;
            break;
        case WP_PLASMAGUN:
            radius = 40.0f;
            break;
        default:
            return;
    }
    CG_SmokeMover(0, SMOKE_EVENT_EXPLOSION, origin, zero, NULL, NULL, radius, weapon);
}

// A rail slug cuts a thin line through the smoke.
void CG_SmokeRail(const vec3_t start, const vec3_t end) {
    if (CG_SmokeMode() < 2)
        return;
    CG_SmokeMover(0, SMOKE_EVENT_RAIL, start, end, NULL, NULL, 8.0f, WP_RAILGUN);
}

/*
=============================================================================

Muzzle smoke and shot trails (cg_muzzleSmoke, cg_shotSmoke)

Smoke out of the real openings of the guns: each weapon model has a small
table of where its openings are (in the model's own space, x forward) and
which way the gas leaves them.  Every frame a gun that fired lately reports
where each opening is now; the renderer blows a puff out of it at every shot
and lets a thin wisp seep out for a moment after it (tr_smoke.c).  Both the
carried weapon models of the players and the first person gun report, the
first person one with its density scaled by cg_muzzleSmokeView.

The openings were read off the MD3s (tag_flash, the barrel geometry) and
checked against the models with cg_muzzleSmokeDebug 1, which marks them.

Shot trails: every shotgun pellet and every machinegun, heavy machinegun or
chaingun bullet leaves a very thin line of smoke from the gun's opening to
where it hit.
=============================================================================
*/

typedef struct {
    float pos[3];   // model space of the weapon model, or of its barrel model
    float dir[3];
} muzzleOpening_t;

typedef struct {
    int kind;                        // the renderer's preset, see tr_smoke.c
    int numOpenings;
    muzzleOpening_t openings[4];
    qboolean onBarrel;               // openings are on the spinning barrel model
    int barrels;                     // a ring of barrels around the barrel axis: smoke from the top one
    float barrelRing;                // its radius
} muzzleWeapon_t;

enum {
    MUZZLE_KIND_SHOTGUN = 1,
    MUZZLE_KIND_MACHINEGUN,
    MUZZLE_KIND_HEAVY,
    MUZZLE_KIND_ROCKET,
    MUZZLE_KIND_GRENADE
};

#define MUZZLE_VIEW 0x100
#define MUZZLE_WINDOW 1600   // ms after a shot an opening is reported

static const muzzleWeapon_t *CG_MuzzleWeapon(int weapon) {
    // the two barrels side by side, half a unit inside their muzzles
    static const muzzleWeapon_t shotgun = {MUZZLE_KIND_SHOTGUN, 2, {{{18.6f, -1.73f, 2.25f}, {1, 0, 0}}, {{18.6f, 1.06f, 2.25f}, {1, 0, 0}}}};
    // the bore on the spinning barrel's axis, recessed in its square muzzle
    static const muzzleWeapon_t machinegun = {MUZZLE_KIND_MACHINEGUN, 1, {{{24.9f, -0.31f, 0.17f}, {1, 0, 0}}}};
    // the thin barrel's tip
    static const muzzleWeapon_t hmg = {MUZZLE_KIND_HEAVY, 1, {{{20.4f, -0.03f, 0.73f}, {1, 0, 0}}}};
    // six barrels on the barrel model, 2 units around its axis
    static const muzzleWeapon_t chaingun = {MUZZLE_KIND_HEAVY, 1, {{{12.9f, 0.0f, 0.0f}, {1, 0, 0}}}, qtrue, 6, 2.0f};
    // the two exhaust slits cut through the top fin behind the muzzle
    static const muzzleWeapon_t rocket = {MUZZLE_KIND_ROCKET, 2, {{{24.15f, -0.28f, 2.6f}, {0.25f, 0, 1}}, {{25.7f, -0.28f, 2.6f}, {0.25f, 0, 1}}}};
    // the tube's bore
    static const muzzleWeapon_t grenade = {MUZZLE_KIND_GRENADE, 1, {{{11.2f, -0.35f, 3.1f}, {1, 0, 0}}}};

    switch (weapon) {
        case WP_SHOTGUN:
            return &shotgun;
        case WP_MACHINEGUN:
            return &machinegun;
        case WP_HMG:
            return &hmg;
        case WP_CHAINGUN:
            return &chaingun;
        case WP_ROCKET_LAUNCHER:
            return &rocket;
        case WP_GRENADE_LAUNCHER:
            return &grenade;
        default:
            return NULL;   // energy weapons, nailgun, gauntlet...
    }
}

// where each client's gun opening was last seen: 0 carried model, 1 first person
static struct {
    int time;
    vec3_t origin;
    vec3_t dir;
} cg_muzzleSeen[MAX_CLIENTS][2];

static void CG_MuzzleMarker(const vec3_t p, float radius, const byte color[4], int renderfx) {
    refEntity_t re;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SPRITE;
    VectorCopy(p, re.origin);
    re.radius = radius;
    re.customShader = cgs.media.whiteShader;
    re.shaderRGBA[0] = color[0];
    re.shaderRGBA[1] = color[1];
    re.shaderRGBA[2] = color[2];
    re.shaderRGBA[3] = color[3];
    re.renderfx = renderfx;
    trap_R_AddRefEntityToScene(&re);
}

// The openings of a placed gun in world space; returns how many.
static int CG_MuzzleOpenings(const muzzleWeapon_t *mw, const refEntity_t *gun, const refEntity_t *barrel, vec3_t pos[4], vec3_t dir[4]) {
    const refEntity_t *frame = gun;
    int i, k, best = 0;

    if (mw->onBarrel) {
        if (!barrel)
            return 0;
        frame = barrel;
        // the barrel of the ring that is on top now
        if (mw->barrels > 0) {
            float bestUp = -2.0f;
            for (k = 0; k < mw->barrels; k++) {
                float a = k * 2.0f * M_PI / mw->barrels;
                float up = sin(a) * DotProduct(barrel->axis[1], gun->axis[2]) + cos(a) * DotProduct(barrel->axis[2], gun->axis[2]);
                if (up > bestUp) {
                    bestUp = up;
                    best = k;
                }
            }
        }
    }

    for (i = 0; i < mw->numOpenings; i++) {
        const muzzleOpening_t *o = &mw->openings[i];
        vec3_t local;

        VectorCopy(o->pos, local);
        if (mw->barrels > 0) {
            float a = best * 2.0f * M_PI / mw->barrels;
            local[1] += sin(a) * mw->barrelRing;
            local[2] += cos(a) * mw->barrelRing;
        }
        VectorCopy(frame->origin, pos[i]);
        VectorMA(pos[i], local[0], frame->axis[0], pos[i]);
        VectorMA(pos[i], local[1], frame->axis[1], pos[i]);
        VectorMA(pos[i], local[2], frame->axis[2], pos[i]);
        VectorScale(frame->axis[0], o->dir[0], dir[i]);
        VectorMA(dir[i], o->dir[1], frame->axis[1], dir[i]);
        VectorMA(dir[i], o->dir[2], frame->axis[2], dir[i]);
        VectorNormalize(dir[i]);
    }
    return mw->numOpenings;
}

// cg_muzzleSmokeDebug: a dot on each opening and a row of dots along the way the smoke leaves it
static void CG_MuzzleMarkers(const refEntity_t *gun, int n, vec3_t pos[4], vec3_t dir[4], float size) {
    static const byte markColor[4] = {255, 0, 255, 255};
    static const byte axisColor[4] = {0, 255, 255, 255};
    int renderfx = gun->renderfx & (RF_DEPTHHACK | RF_FIRST_PERSON | RF_THIRD_PERSON);
    int i, k;

    for (i = 0; i < n; i++) {
        vec3_t p;
        CG_MuzzleMarker(pos[i], 0.35f * size, markColor, renderfx);
        for (k = 1; k <= 6; k++) {
            VectorMA(pos[i], k * 1.2f * size, dir[i], p);
            CG_MuzzleMarker(p, 0.18f * size, axisColor, renderfx);
        }
    }
}

/*
Called for every gun drawn this frame, once its model (and its spinning
barrel, if any) has been placed.  view: the first person gun.
*/
void CG_MuzzleSmoke(centity_t *cent, const refEntity_t *gun, const refEntity_t *barrel, int weapon, qboolean view) {
    const muzzleWeapon_t *mw = CG_MuzzleWeapon(weapon);
    int client = cent->currentState.clientNum;
    int age = cg.time - cent->muzzleFlashTime;
    float scale = view ? cg_muzzleSmokeView.value : 1.0f;
    vec3_t pos[4], dir[4], mean = {0, 0, 0}, meanDir = {0, 0, 0};
    int i, n;

    if (!mw || client < 0 || client >= MAX_CLIENTS)
        return;
    // the carried gun of the player seen from inside is not drawn
    if (!view && (gun->renderfx & RF_THIRD_PERSON))
        return;
    n = CG_MuzzleOpenings(mw, gun, barrel, pos, dir);
    if (!n)
        return;
    if (cg_muzzleSmokeDebug.integer == 1)
        CG_MuzzleMarkers(gun, n, pos, dir, 1.0f);

    for (i = 0; i < n; i++) {
        VectorAdd(mean, pos[i], mean);
        VectorAdd(meanDir, dir[i], meanDir);
    }
    VectorScale(mean, 1.0f / n, mean);
    VectorNormalize(meanDir);
    cg_muzzleSeen[client][view ? 1 : 0].time = cg.time;
    VectorCopy(mean, cg_muzzleSeen[client][view ? 1 : 0].origin);
    VectorCopy(meanDir, cg_muzzleSeen[client][view ? 1 : 0].dir);

    if (cg_muzzleSmoke.integer <= 0 || CG_SmokeMode() <= 0 || scale <= 0.0f || cent->muzzleFlashTime <= 0 || age < 0 ||
        age >= MUZZLE_WINDOW)
        return;

    for (i = 0; i < n; i++) {
        refEntity_t re;

        memset(&re, 0, sizeof(re));
        re.reType = RT_SMOKE;
        VectorCopy(pos[i], re.origin);
        VectorCopy(dir[i], re.oldorigin);
        re.radius = scale;
        re.frame = cg.time;
        re.oldframe = mw->kind | (view ? MUZZLE_VIEW : 0);
        re.skinNum = 0x30000 + (client * 2 + (view ? 1 : 0)) * 8 + i;
        re.hModel = SMOKE_MUZZLE;
        re.axis[0][0] = (float)age;
        trap_R_AddRefEntityToScene(&re);
    }
}

/*
cg_muzzleSmokeDebug 2: every gun with openings, in two columns in front of
the camera, with their markers, to check the table against the models.
3 to 8: one of them alone, large (shotgun, rocket launcher, machinegun,
grenade launcher, heavy machinegun, chaingun).
cg_muzzleSmokeDebugYaw turns them: 0 points them to the right, 90 at the
camera, 180 to the left; above 360 they are seen from above.
*/
void CG_MuzzleSmokeShowcase(void) {
    static const int weapons[6] = {WP_SHOTGUN, WP_ROCKET_LAUNCHER, WP_MACHINEGUN, WP_GRENADE_LAUNCHER, WP_HMG, WP_CHAINGUN};
    float yaw = cg_muzzleSmokeDebugYaw.value;
    qboolean top = yaw >= 360.0f;
    vec3_t fwd, up;
    float dist;
    int i;

    if (cg_muzzleSmokeDebug.integer < 2 || cg_muzzleSmokeDebug.integer > 8)
        return;
    if (cg_muzzleSmokeDebug.integer > 2) {
        // one gun: a narrow view, like a long lens, so it is not distorted
        float aspect = tan(DEG2RAD(cg.refdef.fov_y * 0.5f)) / tan(DEG2RAD(cg.refdef.fov_x * 0.5f));
        cg.refdef.fov_x = 30.0f;
        cg.refdef.fov_y = RAD2DEG(2.0f * atan(tan(DEG2RAD(15.0f)) * aspect));
    }
    // near enough for the two columns (or the one gun) to fill the width of the view
    dist = (cg_muzzleSmokeDebug.integer == 2 ? 48.0f : 24.0f) / tan(DEG2RAD(cg.refdef.fov_x * 0.5f));
    yaw = DEG2RAD(fmod(yaw, 360.0f));
    // the gun's forward and up in the camera's frame
    VectorScale(cg.refdef.viewaxis[1], -cos(yaw), fwd);
    VectorMA(fwd, -sin(yaw), cg.refdef.viewaxis[0], fwd);
    VectorCopy(top ? cg.refdef.viewaxis[0] : cg.refdef.viewaxis[2], up);
    if (top)
        VectorNegate(up, up);

    for (i = 0; i < 6; i++) {
        const muzzleWeapon_t *mw = CG_MuzzleWeapon(weapons[i]);
        weaponInfo_t *wi;
        refEntity_t gun, barrel;
        vec3_t pos[4], dir[4];
        int n;

        if (cg_muzzleSmokeDebug.integer > 2 && i != cg_muzzleSmokeDebug.integer - 3)
            continue;
        CG_RegisterWeapon(weapons[i]);
        wi = &cg_weapons[weapons[i]];
        if (!wi->weaponModel || !mw)
            continue;
        memset(&gun, 0, sizeof(gun));
        gun.hModel = wi->weaponModel;
        // drawn over the world, which is not there for this
        gun.renderfx = RF_MINLIGHT | RF_NOSHADOW | RF_DEPTHHACK;
        VectorMA(cg.refdef.vieworg, dist, cg.refdef.viewaxis[0], gun.origin);
        if (cg_muzzleSmokeDebug.integer == 2) {
            VectorMA(gun.origin, (i & 1) ? -22.0f : 22.0f, cg.refdef.viewaxis[1], gun.origin);
            VectorMA(gun.origin, 15.0f - (i / 2) * 15.0f, cg.refdef.viewaxis[2], gun.origin);
        }
        VectorCopy(fwd, gun.axis[0]);
        VectorCopy(up, gun.axis[2]);
        CrossProduct(gun.axis[2], gun.axis[0], gun.axis[1]);
        // centred on the middle of the model
        VectorMA(gun.origin, -wi->weaponMidpoint[0], gun.axis[0], gun.origin);
        VectorMA(gun.origin, -wi->weaponMidpoint[1], gun.axis[1], gun.origin);
        VectorMA(gun.origin, -wi->weaponMidpoint[2], gun.axis[2], gun.origin);
        VectorCopy(gun.origin, gun.lightingOrigin);
        trap_R_AddRefEntityToScene(&gun);

        memset(&barrel, 0, sizeof(barrel));
        if (wi->barrelModel) {
            barrel.hModel = wi->barrelModel;
            barrel.renderfx = gun.renderfx;
            AxisClear(barrel.axis);
            CG_PositionRotatedEntityOnTag(&barrel, &gun, wi->weaponModel, "tag_barrel");
            VectorCopy(gun.origin, barrel.lightingOrigin);
            trap_R_AddRefEntityToScene(&barrel);
        }
        n = CG_MuzzleOpenings(mw, &gun, wi->barrelModel ? &barrel : NULL, pos, dir);
        CG_MuzzleMarkers(&gun, n, pos, dir, 0.6f);
    }
}

qboolean CG_MuzzleSmokeActive(void) {
    return cg_muzzleSmoke.integer > 0 && CG_SmokeMode() > 0;
}

/*
Where a shot of this entity left its gun: the opening of the gun as it is
drawn (the first person one when the camera is in that player), else the
point the game fires from.
*/
static void CG_ShotStart(int entityNum, const vec3_t fallback, vec3_t start, qboolean *view) {
    int slot;

    *view = qfalse;
    VectorCopy(fallback, start);
    if (entityNum < 0 || entityNum >= MAX_CLIENTS)
        return;
    *view = entityNum == cg.snap->ps.clientNum && !cg.renderingThirdPerson;
    slot = *view ? 1 : 0;
    if (cg_muzzleSeen[entityNum][slot].time && cg.time - cg_muzzleSeen[entityNum][slot].time >= 0 &&
        cg.time - cg_muzzleSeen[entityNum][slot].time < 250)
        VectorCopy(cg_muzzleSeen[entityNum][slot].origin, start);
}

/*
A shot's smoke trail: from the gun of entityNum (or from 'from' when its gun
is not known) to where it hit.
*/
void CG_ShotSmoke(int entityNum, int weapon, const vec3_t from, const vec3_t end) {
    refEntity_t re;
    vec3_t start;
    qboolean view;
    int kind;
    static int serial;

    if (cg_shotSmoke.value <= 0.0f || CG_SmokeMode() <= 0)
        return;
    switch (weapon) {
        case WP_SHOTGUN:
            kind = MUZZLE_KIND_SHOTGUN;
            break;
        case WP_MACHINEGUN:
            kind = MUZZLE_KIND_MACHINEGUN;
            break;
        case WP_HMG:
        case WP_CHAINGUN:
            kind = MUZZLE_KIND_HEAVY;
            break;
        default:
            return;
    }
    CG_ShotStart(entityNum, from, start, &view);
    if (Distance(start, end) < 8.0f)
        return;

    memset(&re, 0, sizeof(re));
    re.reType = RT_SMOKE;
    VectorCopy(start, re.origin);
    VectorCopy(end, re.oldorigin);
    re.radius = Com_Clamp(0.0f, 2.0f, cg_shotSmoke.value);
    re.frame = cg.time;
    re.oldframe = kind | (view ? MUZZLE_VIEW : 0);
    re.skinNum = (++serial) & 0xFFFF;
    re.hModel = SMOKE_SHOT;
    trap_R_AddRefEntityToScene(&re);
}
