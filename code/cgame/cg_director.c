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

// Tooling: a camera director for demo playback.
//
// A timeline of cameras, modifiers and effects keyed to timeline seconds,
// evaluated every frame so the result is smooth and repeatable when recorded
// with the video command. The timeline is the demo clock (the one seekdemo
// and cl_demoPos use) plus the length of every freeze before it.
//
// Cameras (where several cover a time, the one added last wins):
//   dc key    <t> <x> <y> <z> <pitch> <yaw> <roll> <fov>     travelling: spline through keys
//   dc fixed  <t0> <t1> <x> <y> <z> [fov] [pitch,yaw,roll]    still camera
//   dc move   <t0> <t1> <x,y,z> <x,y,z> [fov] [ease] [pitch,yaw,roll]   straight dolly / truck
//   dc orbit  <t0> <t1> <target> <radius> <height> <yaw0> <yaw1> [fov] [radius1] [height1] [ease]
//   dc spin   <t0> <t1> <target> <axis> <radius> <ang0> <ang1> [fov] [along] [bank] [ease]
//   dc chase  <t0> <t1> <target> <back> <up> <side> [fov] [stiffness]   damped follow behind
//   dc ride   <t0> <t1> <target> <back> <up> <side> [fov] [pitch,yaw,roll]  rigidly attached
//   dc follow <t0> <t1> <target> <dx,dy,dz> [dx,dy,dz] [fov] [ease]     world offset from target
//   dc eye    <t0> <t1> <target> [fov] [forward]               through a player's eyes / a missile's nose
//   dc vertigo <t0> <t1> <target> <dist0> <dist1> <fov0> <yaw> <pitch> [ease]   dolly zoom
//   dc fp     <t0> <t1>                                       first person view of the demo
// Modifiers:
//   dc look   <t0> <t1> <target|none> [blend]                 aim any camera at a target
//   dc focus  <t0> <t1> <target>                              depth of field focus on a target
//   dc rack   <t0> <t1> <targetA> <targetB> [ease]            focus pull from A to B
//   dc zoom   <t0> <t1> <fov0> <fov1> [ease]                  fov of any camera, fp included
//   dc roll   <t0> <t1> <roll0> <roll1> [ease]                dutch angle on any camera
//   dc shake  <t0> <t1> <amplitude> <frequency>               handheld camera
//   dc hide   <t0> <t1> <client>                              do not draw a player
// Time and effects:
//   dc ramp   <cvar> <t0> <t1> <v0> <v1> [linear|smooth|in|out]   any cvar; holds the end value
//   dc fade   <t0> <t1> <a0> <a1>                             black overlay opacity
//   dc freeze <t> <seconds>                                   stop the world, cameras keep moving
// Tools:
//   dc clear | dc list | dc at <t|off> | dc where <target> | dc trace <x,y,z> <x,y,z>
//
// Targets: a client number (chest), h<n> (eyes / head), f<n> (feet), o<n>
// (origin), pov (the demo player; also hpov, fpov, opov), e<n> (any entity,
// e.g. a missile number from the demo index), m<n> / mpov (the newest missile
// of a client), x,y,z (a point). A~B is the point halfway between two
// targets, A~B~w the point w of the way from A to B. Append @dx,dy,dz to
// offset any target. A target that disappears stays where it was last seen.
//
// Spin axes: x,y,z, up, vel (the target's motion) or line (from A to B of an
// A~B target). Eases: linear, smooth, in, out.

#include "cg_local.h"

#define DC_MAX_KEYS 128
#define VectorLerp(a, b, f, o) ((o)[0] = (a)[0] + ((b)[0] - (a)[0]) * (f), (o)[1] = (a)[1] + ((b)[1] - (a)[1]) * (f), \
                                (o)[2] = (a)[2] + ((b)[2] - (a)[2]) * (f))
#define DC_MAX_ITEMS 192
#define DC_MAX_FREEZES 8

typedef enum {
    DC_FIXED, DC_ORBIT, DC_CHASE, DC_FP, DC_LOOK, DC_FOCUS, DC_RAMP, DC_FADE, DC_SHAKE,
    DC_MOVE, DC_SPIN, DC_RIDE, DC_FOLLOW, DC_EYE, DC_VERTIGO, DC_RACK, DC_ZOOM, DC_ROLL, DC_HIDE
} dcType_t;
typedef enum { EASE_LINEAR, EASE_SMOOTH, EASE_IN, EASE_OUT } dcEase_t;
typedef enum { TB_POINT, TB_CLIENT, TB_POV, TB_ENTITY, TB_MISSILE, TB_MISSILE_POV } dcBaseKind_t;
typedef enum { PART_CHEST, PART_HEAD, PART_FEET, PART_ORIGIN } dcPart_t;
typedef enum { AXIS_VECTOR, AXIS_UP, AXIS_VEL, AXIS_LINE } dcAxis_t;

#define DC_CAMERAS ((1 << DC_FIXED) | (1 << DC_ORBIT) | (1 << DC_CHASE) | (1 << DC_FP) | (1 << DC_MOVE) | \
                    (1 << DC_SPIN) | (1 << DC_RIDE) | (1 << DC_FOLLOW) | (1 << DC_EYE) | (1 << DC_VERTIGO))

typedef struct {
    float t;
    vec3_t origin, angles;
    float fov;
} dcKey_t;

typedef struct {
    dcBaseKind_t kind;
    dcPart_t part;
    int num;
    vec3_t point;
    int ent;  // resolved missile entity
    qboolean known, lost;
    int eType, owner;  // what the entity was when first seen
    vec3_t last, lastAngles, lastVel;
} dcBase_t;

typedef struct {
    qboolean none;
    int count;
    dcBase_t base[2];
    float w;
    vec3_t offset;
} dcTarget_t;

typedef struct {
    dcType_t type;
    float t0, t1;
    vec3_t origin, origin1, angles;
    qboolean hasAngles;
    float fov;
    dcTarget_t target, target2;
    float a, b, c, d, e, f, g;  // type specific numbers
    vec3_t axis;
    dcAxis_t axisKind;
    char cvar[64];
    dcEase_t ease;
} dcItem_t;

typedef struct {
    float t, dur;
    qboolean active;
    float elapsed;
} dcFreeze_t;

static dcKey_t dcKeys[DC_MAX_KEYS];
static int dcNumKeys;
static dcItem_t dcItems[DC_MAX_ITEMS];
static int dcNumItems;
static dcFreeze_t dcFreezes[DC_MAX_FREEZES];
static int dcNumFreezes;
static float dcFade;
static vec3_t dcChaseSmooth;
static float dcChaseTime = -1;
static int dcHideClient = -1;
static qboolean dcMoved;  // the director placed the camera this frame

// Clock state.
static int dcClockFrame = -1;
static float dcNow;
static float dcPrevDemo = -1;
static float dcPin = -1;

static float CG_DirectorDemoTime(void) {
    return (trap_Cvar_VariableValue("cl_demoPos") + cg.timeFraction) * 0.001f;
}

qboolean CG_DirectorActive(void) {
    return cg.demoPlayback && (dcNumKeys || dcNumItems || dcNumFreezes);
}

static float CG_Ease(float f, dcEase_t ease) {
    f = Com_Clamp(0.0f, 1.0f, f);
    switch (ease) {
        case EASE_SMOOTH: return f * f * (3.0f - 2.0f * f);
        case EASE_IN: return f * f;
        case EASE_OUT: return 1.0f - (1.0f - f) * (1.0f - f);
        default: return f;
    }
}

float CG_DirectorSmooth(float f) {
    return CG_Ease(f, EASE_SMOOTH);
}

static float CG_ItemFrac(const dcItem_t* it, float t, dcEase_t ease) {
    return CG_Ease((t - it->t0) / MAX(it->t1 - it->t0, 0.001f), ease);
}

static void CG_ForgetTargets(void);

/*
The timeline clock: demo time plus every freeze before it. While a freeze
runs the demo is held with cl_freezeDemo and the clock advances by the game
time each frame stands for (cl_frameMsec, scaled by timescale).
*/
static void CG_DirectorClock(void) {
    float d, before = 0;
    int i;

    if (dcClockFrame == cg.clientFrame) {
        return;
    }
    dcClockFrame = cg.clientFrame;
    d = CG_DirectorDemoTime();

    if (dcPrevDemo >= 0 && (d < dcPrevDemo - 0.001f || d > dcPrevDemo + 0.5f)) {
        // a seek: start again from what is on screen; going back, targets are
        // forgotten (going forward they stay, so a lost missile stays lost)
        if (d < dcPrevDemo) {
            CG_ForgetTargets();
        }
        dcChaseTime = -1;
        for (i = 0; i < dcNumFreezes; i++) {
            dcFreezes[i].active = qfalse;
        }
    }

    if (dcPin >= 0) {
        dcNow = dcPin;
        dcPrevDemo = d;
        trap_Cvar_Set("dc_time", va("%.4f", dcNow));
        return;
    }

    dcNow = -1;
    for (i = 0; i < dcNumFreezes; i++) {
        dcFreeze_t* f = &dcFreezes[i];

        if (f->active) {
            f->elapsed += trap_Cvar_VariableValue("cl_frameMsec") * 0.001f;
            if (f->elapsed >= f->dur) {
                f->active = qfalse;
                trap_Cvar_Set("cl_freezeDemo", "0");
                dcNow = f->t + before + f->dur;
            } else {
                dcNow = f->t + before + f->elapsed;
            }
            break;
        }
        if (dcPrevDemo >= 0 && dcPrevDemo < f->t && d >= f->t && !trap_Cvar_VariableValue("cl_freezeDemo")) {
            f->active = qtrue;
            f->elapsed = 0;
            trap_Cvar_Set("cl_freezeDemo", "1");
            dcNow = f->t + before;
            break;
        }
        if (d >= f->t) {
            before += f->dur;
        }
    }
    if (dcNow < 0) {
        dcNow = d + before;
    }
    dcPrevDemo = d;
    trap_Cvar_Set("dc_time", va("%.4f", dcNow));
}

/* ---- targets ---------------------------------------------------------------------------------------- */

static void CG_ParseBase(const char* s, dcBase_t* b) {
    memset(b, 0, sizeof(*b));
    b->ent = -1;
    if (strchr(s, ',')) {
        b->kind = TB_POINT;
        sscanf(s, "%f,%f,%f", &b->point[0], &b->point[1], &b->point[2]);
        return;
    }
    switch (s[0] | 32) {
        case 'h': b->part = PART_HEAD; s++; break;
        case 'f': b->part = PART_FEET; s++; break;
        case 'o': b->part = PART_ORIGIN; s++; break;
        case 'e': b->kind = TB_ENTITY; b->num = atoi(s + 1); return;
        case 'm':
            b->kind = Q_stricmp(s + 1, "pov") ? TB_MISSILE : TB_MISSILE_POV;
            b->num = atoi(s + 1);
            return;
        default: break;
    }
    if (!Q_stricmp(s, "pov")) {
        b->kind = TB_POV;
    } else {
        b->kind = TB_CLIENT;
        b->num = atoi(s);
    }
}

static void CG_ParseTarget(const char* str, dcTarget_t* t) {
    char buf[128], *at, *mix, *w;

    memset(t, 0, sizeof(*t));
    t->w = 0.5f;
    Q_strncpyz(buf, str, sizeof(buf));
    if (!Q_stricmp(buf, "none") || !buf[0]) {
        t->none = qtrue;
        return;
    }
    at = strchr(buf, '@');
    if (at) {
        *at++ = 0;
        sscanf(at, "%f,%f,%f", &t->offset[0], &t->offset[1], &t->offset[2]);
    }
    mix = strchr(buf, '~');
    if (mix) {
        *mix++ = 0;
        w = strchr(mix, '~');
        if (w) {
            *w++ = 0;
            t->w = atof(w);
        }
        CG_ParseBase(mix, &t->base[1]);
        t->count = 2;
    } else {
        t->count = 1;
    }
    CG_ParseBase(buf, &t->base[0]);
}

static float CG_PartHeight(dcPart_t part, float viewheight) {
    switch (part) {
        case PART_HEAD: return viewheight;
        case PART_FEET: return -24;
        case PART_ORIGIN: return 0;
        default: return 16;
    }
}

static int CG_FindMissile(int owner) {
    int i, best = -1, bestTime = -1;

    for (i = 0; i < cg.snap->numEntities; i++) {
        entityState_t* s = &cg.snap->entities[i];

        if (s->eType == ET_MISSILE && s->otherEntityNum == owner && s->pos.trTime > bestTime) {
            best = s->number;
            bestTime = s->pos.trTime;
        }
    }
    return best;
}

// Where a target is drawn this frame, which way it faces and how it moves.
static qboolean CG_BaseState(dcBase_t* b, vec3_t org, vec3_t ang, vec3_t vel) {
    centity_t* cent;
    int n = b->num;

    VectorClear(ang);
    VectorClear(vel);
    switch (b->kind) {
        case TB_POINT:
            VectorCopy(b->point, org);
            return qtrue;
        case TB_POV:
        case TB_CLIENT:
            if (b->kind == TB_POV || n == cg.snap->ps.clientNum) {
                playerState_t* ps = &cg.predictedPlayerState;

                VectorCopy(ps->origin, org);
                org[2] += CG_PartHeight(b->part, ps->viewheight);
                VectorCopy(ps->viewangles, ang);
                VectorCopy(ps->velocity, vel);
                goto found;
            }
            if (n < 0 || n >= MAX_CLIENTS || !cg_entities[n].currentValid) {
                break;
            }
            cent = &cg_entities[n];
            CG_DirectorLerpEntity(cent);
            VectorCopy(cent->lerpOrigin, org);
            {
                int legs = cent->currentState.legsAnim & ~ANIM_TOGGLEBIT;
                float vh = (legs == LEGS_IDLECR || legs == LEGS_WALKCR) ? CROUCH_VIEWHEIGHT : DEFAULT_VIEWHEIGHT;

                org[2] += CG_PartHeight(b->part, vh);
            }
            VectorCopy(cent->lerpAngles, ang);
            VectorCopy(cent->currentState.pos.trDelta, vel);
            goto found;
        case TB_MISSILE:
        case TB_MISSILE_POV: {
            int owner = b->kind == TB_MISSILE_POV ? cg.snap->ps.clientNum : n;

            if (b->lost) {
                break;
            }
            if (b->ent >= 0) {
                cent = &cg_entities[b->ent];
                if (!cent->currentValid ||
                    (cent->currentState.eType == ET_MISSILE && cent->currentState.otherEntityNum != owner)) {
                    b->ent = -1;
                }
            }
            if (b->ent < 0) {
                if (b->known) {
                    b->lost = qtrue;
                    break;
                }
                b->ent = CG_FindMissile(owner);
            }
            n = b->ent;
        }
            // fall through
        case TB_ENTITY:
            if (b->lost || n < 0 || n >= MAX_GENTITIES || !cg_entities[n].currentValid) {
                // once an entity has gone its number may be reused: stay where it was
                b->lost = b->known;
                break;
            }
            cent = &cg_entities[n];
            if (b->known && (cent->currentState.eType != b->eType ||
                             (b->eType == ET_MISSILE && cent->currentState.otherEntityNum != b->owner))) {
                b->lost = qtrue;
                break;
            }
            if (!b->known) {
                b->eType = cent->currentState.eType;
                b->owner = cent->currentState.otherEntityNum;
            }
            CG_DirectorLerpEntity(cent);
            VectorCopy(cent->lerpOrigin, org);
            VectorCopy(cent->currentState.pos.trDelta, vel);
            if (cent->currentState.pos.trType != TR_STATIONARY && VectorLength(vel) > 1) {
                vectoangles(vel, ang);
            } else if (b->known) {
                VectorCopy(b->lastAngles, ang);
                VectorClear(vel);
            } else {
                VectorCopy(cent->lerpAngles, ang);
            }
            goto found;
    }
    if (b->known) {
        VectorCopy(b->last, org);
        VectorCopy(b->lastAngles, ang);
        return qtrue;
    }
    return qfalse;

found:
    b->known = qtrue;
    VectorCopy(org, b->last);
    VectorCopy(ang, b->lastAngles);
    VectorCopy(vel, b->lastVel);
    return qtrue;
}

static qboolean CG_TargetState(dcTarget_t* t, vec3_t org, vec3_t ang, vec3_t vel) {
    vec3_t o2, a2, v2;

    if (t->none || !t->count || !CG_BaseState(&t->base[0], org, ang, vel)) {
        return qfalse;
    }
    if (t->count == 2) {
        if (!CG_BaseState(&t->base[1], o2, a2, v2)) {
            return qfalse;
        }
        VectorLerp(org, o2, t->w, org);
    }
    VectorAdd(org, t->offset, org);
    return qtrue;
}

static qboolean CG_TargetOrigin(dcTarget_t* t, vec3_t out) {
    vec3_t ang, vel;

    return CG_TargetState(t, out, ang, vel);
}

static void CG_ForgetTarget(dcTarget_t* t) {
    int i;

    for (i = 0; i < 2; i++) {
        t->base[i].known = t->base[i].lost = qfalse;
        t->base[i].ent = -1;
    }
}

static void CG_ForgetTargets(void) {
    int i;

    for (i = 0; i < dcNumItems; i++) {
        CG_ForgetTarget(&dcItems[i].target);
        CG_ForgetTarget(&dcItems[i].target2);
    }
}

/* ---- maths ------------------------------------------------------------------------------------------ */

// Latest added item of a type that covers time t.
static dcItem_t* CG_ItemAt(float t, int typeMask) {
    int i;

    for (i = dcNumItems - 1; i >= 0; i--) {
        if ((typeMask & (1 << dcItems[i].type)) && t >= dcItems[i].t0 && t <= dcItems[i].t1) {
            return &dcItems[i];
        }
    }
    return NULL;
}

static void CG_CatmullRom(const vec3_t p0, const vec3_t p1, const vec3_t p2, const vec3_t p3, float f, vec3_t out) {
    float f2 = f * f, f3 = f2 * f;
    int i;

    for (i = 0; i < 3; i++) {
        out[i] = 0.5f * ((2 * p1[i]) + (-p0[i] + p2[i]) * f + (2 * p0[i] - 5 * p1[i] + 4 * p2[i] - p3[i]) * f2 +
                         (-p0[i] + 3 * p1[i] - 3 * p2[i] + p3[i]) * f3);
    }
}

static float CG_LerpAngleShort(float a, float b, float f) {
    return a + AngleDelta(b, a) * f;
}

static void CG_LerpAngles(const vec3_t a, const vec3_t b, float f, vec3_t out) {
    out[PITCH] = CG_LerpAngleShort(a[PITCH], b[PITCH], f);
    out[YAW] = CG_LerpAngleShort(a[YAW], b[YAW], f);
    out[ROLL] = CG_LerpAngleShort(a[ROLL], b[ROLL], f);
}

// Travelling: a Catmull-Rom spline through the keys, angles taking the short way.
static qboolean CG_PathAt(float t, vec3_t origin, vec3_t angles, float* fov) {
    int i;
    float f;

    if (dcNumKeys < 2 || t < dcKeys[0].t || t > dcKeys[dcNumKeys - 1].t) {
        return qfalse;
    }
    for (i = 0; i < dcNumKeys - 2 && t > dcKeys[i + 1].t; i++) {
    }
    f = (t - dcKeys[i].t) / MAX(dcKeys[i + 1].t - dcKeys[i].t, 0.001f);
    CG_CatmullRom(dcKeys[MAX(i - 1, 0)].origin, dcKeys[i].origin, dcKeys[i + 1].origin,
                  dcKeys[MIN(i + 2, dcNumKeys - 1)].origin, f, origin);
    CG_LerpAngles(dcKeys[i].angles, dcKeys[i + 1].angles, CG_Ease(f, EASE_SMOOTH), angles);
    *fov = dcKeys[i].fov + (dcKeys[i + 1].fov - dcKeys[i].fov) * CG_Ease(f, EASE_SMOOTH);
    return qtrue;
}

static void CG_AimAt(const vec3_t from, const vec3_t at, vec3_t angles) {
    vec3_t dir;

    VectorSubtract(at, from, dir);
    vectoangles(dir, angles);
}

// Angles of a camera looking along forward with up as close to up as it can.
static void CG_AnglesFromForwardUp(const vec3_t forward, const vec3_t up, vec3_t angles) {
    vec3_t f, r0, u0;

    VectorNormalize2(forward, f);
    vectoangles(f, angles);
    angles[ROLL] = 0;
    AngleVectors(angles, NULL, r0, u0);
    angles[ROLL] = RAD2DEG(atan2(DotProduct(up, r0), DotProduct(up, u0)));
}

// Keeps the camera on the near side of any wall between it and what it frames.
static void CG_ClipCamera(const vec3_t anchor, vec3_t pos) {
    vec3_t mins = {-4, -4, -4}, maxs = {4, 4, 4};
    trace_t tr;

    CG_Trace(&tr, anchor, mins, maxs, pos, -1, MASK_SOLID);
    VectorCopy(tr.endpos, pos);
}

// A live pair of endpoints, using the same smooth dolly and short-angle
// interpolation as the timeline. Check the full path and the step since the
// last frame (a moving endpoint can sweep the camera through a corner).
qboolean CG_DirectorBlendView(refdef_t* view, const vec3_t eye, const vec3_t angles, float fraction,
                              const vec3_t previous) {
    vec3_t mins = {-4, -4, -4}, maxs = {4, 4, 4};
    vec3_t delta, aim;
    trace_t tr;
    float f = CG_DirectorSmooth(fraction);

    CG_Trace(&tr, view->vieworg, mins, maxs, eye, -1, MASK_SOLID);
    if (tr.startsolid || tr.allsolid || tr.fraction < 1.0f) {
        return qfalse;
    }
    VectorSubtract(eye, view->vieworg, delta);
    VectorMA(view->vieworg, f, delta, view->vieworg);
    CG_Trace(&tr, previous, mins, maxs, view->vieworg, -1, MASK_SOLID);
    if (tr.startsolid || tr.allsolid || tr.fraction < 1.0f) {
        return qfalse;
    }
    CG_LerpAngles(cg.refdefViewAngles, angles, f, aim);
    AnglesToAxis(aim, view->viewaxis);
    return qtrue;
}

static void CG_ParseVec(const char* s, vec3_t v) {
    VectorClear(v);
    sscanf(s, "%f,%f,%f", &v[0], &v[1], &v[2]);
}

/* ---- per frame -------------------------------------------------------------------------------------- */

// Ramps and effects that do not move the camera; run every frame.
static void CG_DirectorEffects(float t) {
    int i;

    dcFade = 0;
    for (i = 0; i < dcNumItems; i++) {
        dcItem_t* it = &dcItems[i];
        float f;

        if (it->type != DC_RAMP && it->type != DC_FADE) {
            continue;
        }
        // Ramps hold their end value after t1, so a slow motion stays slow
        // until another ramp changes it.
        if (t < it->t0) {
            continue;
        }
        f = CG_ItemFrac(it, t, it->ease);
        if (it->type == DC_RAMP) {
            trap_Cvar_Set(it->cvar, va("%f", it->a + (it->b - it->a) * f));
        } else if (t <= it->t1) {
            dcFade = it->a + (it->b - it->a) * f;
        }
    }
}

// Where an earlier look (or the camera itself) pointed, for blended looks.
static qboolean CG_LookAngles(float t, int below, const vec3_t origin, vec3_t angles) {
    int i;

    for (i = below - 1; i >= 0; i--) {
        dcItem_t* it = &dcItems[i];
        vec3_t aim, from;

        if (it->type != DC_LOOK || t < it->t0 || t > it->t1 + 0.0001f) {
            continue;
        }
        if (!CG_TargetOrigin(&it->target, aim)) {
            return qfalse;
        }
        CG_AimAt(origin, aim, angles);
        if (it->a > 0 && t < it->t0 + it->a) {
            VectorCopy(angles, from);
            if (CG_LookAngles(it->t0, i, origin, from)) {
                vec3_t to;
                VectorCopy(angles, to);
                CG_LerpAngles(from, to, CG_Ease((t - it->t0) / it->a, EASE_SMOOTH), angles);
            }
        }
        return qtrue;
    }
    return qfalse;
}

static void CG_SpinAxis(dcItem_t* shot, vec3_t aim, vec3_t vel, vec3_t axis) {
    switch (shot->axisKind) {
        case AXIS_UP: VectorSet(axis, 0, 0, 1); break;
        case AXIS_VEL: VectorCopy(vel, axis); break;
        case AXIS_LINE:
            if (shot->target.count == 2 && shot->target.base[0].known && shot->target.base[1].known) {
                VectorSubtract(shot->target.base[1].last, shot->target.base[0].last, axis);
            } else {
                VectorCopy(vel, axis);
            }
            break;
        default: VectorCopy(shot->axis, axis); break;
    }
    if (VectorNormalize(axis) < 0.001f) {
        VectorSet(axis, 0, 0, 1);
    }
}

void CG_DirectorView(void) {
    float t, fov = 0;
    vec3_t origin, angles, aim, tang, tvel;
    dcItem_t* shot;
    dcItem_t* look;
    dcItem_t* fx;
    qboolean moved = qfalse;
    int i;

    dcHideClient = -1;
    dcMoved = qfalse;
    if (!CG_DirectorActive()) {
        return;
    }
    CG_DirectorClock();
    t = dcNow;
    CG_DirectorEffects(t);

    VectorCopy(cg.refdef.vieworg, origin);
    VectorCopy(cg.refdefViewAngles, angles);

    shot = CG_ItemAt(t, DC_CAMERAS);
    if (shot) {
        float f = CG_ItemFrac(shot, t, shot->ease);

        fov = shot->fov;
        switch (shot->type) {
            case DC_FIXED:
                VectorCopy(shot->origin, origin);
                if (shot->hasAngles) {
                    VectorCopy(shot->angles, angles);
                }
                moved = qtrue;
                break;
            case DC_MOVE:
                VectorLerp(shot->origin, shot->origin1, f, origin);
                if (shot->hasAngles) {
                    VectorCopy(shot->angles, angles);
                }
                moved = qtrue;
                break;
            case DC_ORBIT:
                if (CG_TargetOrigin(&shot->target, aim)) {
                    float yaw = DEG2RAD(shot->c + (shot->d - shot->c) * f);
                    float r = shot->a + (shot->e - shot->a) * f;
                    float h = shot->b + (shot->f - shot->b) * f;

                    origin[0] = aim[0] + cos(yaw) * r;
                    origin[1] = aim[1] + sin(yaw) * r;
                    origin[2] = aim[2] + h;
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
                    moved = qtrue;
                }
                break;
            case DC_SPIN:
                if (CG_TargetState(&shot->target, aim, tang, tvel)) {
                    vec3_t axis, p0, p1, radial, fwd, up, wup = {0, 0, 1};
                    float a = DEG2RAD(shot->c + (shot->d - shot->c) * f);

                    CG_SpinAxis(shot, aim, tvel, axis);
                    CrossProduct(axis, wup, p0);
                    if (VectorNormalize(p0) < 0.01f) {
                        VectorSet(p0, 1, 0, 0);
                    }
                    CrossProduct(axis, p0, p1);
                    // angle 0 is the side of the axis' right, 90 is above it
                    for (i = 0; i < 3; i++) {
                        radial[i] = cos(a) * p0[i] - sin(a) * p1[i];
                    }
                    VectorMA(aim, shot->a, radial, origin);
                    VectorMA(origin, shot->e, axis, origin);
                    CG_ClipCamera(aim, origin);
                    VectorSubtract(aim, origin, fwd);
                    if (shot->g > 0) {
                        // barrel roll: the camera's up turns with it round the axis,
                        // starting as upright as it can
                        vec3_t r0, up0;
                        float a0 = DEG2RAD(shot->c);

                        for (i = 0; i < 3; i++) {
                            r0[i] = cos(a0) * p0[i] - sin(a0) * p1[i];
                        }
                        CrossProduct(axis, r0, up0);
                        CrossProduct(axis, radial, up);
                        if (DotProduct(up0, wup) < 0) {
                            VectorNegate(up, up);
                        }
                        CG_AnglesFromForwardUp(fwd, up, angles);
                    } else {
                        vectoangles(fwd, angles);
                    }
                    moved = qtrue;
                }
                break;
            case DC_CHASE:
                if (CG_TargetState(&shot->target, aim, tang, tvel)) {
                    vec3_t fwd, right, want, yawOnly = {0, 0, 0};
                    float k, stiff = shot->d > 0 ? shot->d : 6.0f;

                    yawOnly[YAW] = tang[YAW];
                    AngleVectors(yawOnly, fwd, right, NULL);
                    VectorMA(aim, -shot->a, fwd, want);
                    VectorMA(want, shot->c, right, want);
                    want[2] += shot->b;
                    // Critically damped follow, so the camera trails smoothly.
                    k = (dcChaseTime < 0 || t < dcChaseTime || t - dcChaseTime > 0.5f)
                            ? 1.0f
                            : 1.0f - exp(-(t - dcChaseTime) * stiff);
                    for (i = 0; i < 3; i++) {
                        dcChaseSmooth[i] = k >= 1.0f ? want[i] : dcChaseSmooth[i] + (want[i] - dcChaseSmooth[i]) * k;
                    }
                    dcChaseTime = t;
                    VectorCopy(dcChaseSmooth, origin);
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
                    moved = qtrue;
                }
                break;
            case DC_RIDE:
                if (CG_TargetState(&shot->target, aim, tang, tvel)) {
                    vec3_t fwd, right, up;

                    AngleVectors(tang, fwd, right, up);
                    VectorMA(aim, -shot->a, fwd, origin);
                    VectorMA(origin, shot->b, up, origin);
                    VectorMA(origin, shot->c, right, origin);
                    CG_ClipCamera(aim, origin);
                    VectorAdd(tang, shot->angles, angles);
                    moved = qtrue;
                }
                break;
            case DC_FOLLOW:
                if (CG_TargetOrigin(&shot->target, aim)) {
                    vec3_t off;

                    VectorLerp(shot->origin, shot->origin1, f, off);
                    VectorAdd(aim, off, origin);
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
                    moved = qtrue;
                }
                break;
            case DC_EYE:
                if (CG_TargetState(&shot->target, aim, tang, tvel)) {
                    vec3_t fwd;
                    dcBase_t* b = &shot->target.base[0];

                    AngleVectors(tang, fwd, NULL, NULL);
                    VectorMA(aim, shot->a, fwd, origin);
                    VectorCopy(tang, angles);
                    if (b->kind == TB_POV) {
                        dcHideClient = cg.snap->ps.clientNum;
                    } else if (b->kind == TB_CLIENT) {
                        dcHideClient = b->num;
                    }
                    moved = qtrue;
                }
                break;
            case DC_VERTIGO:
                if (CG_TargetOrigin(&shot->target, aim)) {
                    vec3_t dir, va = {0, 0, 0};
                    float dist = shot->a + (shot->b - shot->a) * f;

                    va[PITCH] = shot->e;
                    va[YAW] = shot->d;
                    AngleVectors(va, dir, NULL, NULL);
                    VectorMA(aim, -dist, dir, origin);
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
                    // the same width of the world stays in frame at the target
                    fov = RAD2DEG(2.0f * atan(shot->a * tan(DEG2RAD(shot->c) * 0.5f) / MAX(Distance(origin, aim), 1.0f)));
                    moved = qtrue;
                }
                break;
            default:
                break;
        }
    } else if (CG_PathAt(t, origin, angles, &fov)) {
        moved = qtrue;
    }

    look = CG_ItemAt(t, 1 << DC_LOOK);
    if (look && moved && CG_TargetOrigin(&look->target, aim)) {
        vec3_t to;

        // a travelling path is kept in front of walls between it and what it
        // looks at; fixed and move cameras stay where they were put
        if (!shot) {
            CG_ClipCamera(aim, origin);
        }
        CG_AimAt(origin, aim, to);
        if (look->a > 0 && t < look->t0 + look->a) {
            vec3_t from;

            VectorCopy(angles, from);
            CG_LookAngles(look->t0, look - dcItems, origin, from);
            CG_LerpAngles(from, to, CG_Ease((t - look->t0) / look->a, EASE_SMOOTH), angles);
        } else {
            VectorCopy(to, angles);
        }
    }

    fx = CG_ItemAt(t, 1 << DC_HIDE);
    if (fx && dcHideClient < 0) {
        dcHideClient = (int)fx->a;
    }

    fx = CG_ItemAt(t, 1 << DC_ROLL);
    if (fx) {
        angles[ROLL] += fx->a + (fx->b - fx->a) * CG_ItemFrac(fx, t, fx->ease);
    }

    fx = CG_ItemAt(t, 1 << DC_SHAKE);
    if (fx) {
        float a = fx->a, w = fx->b * 2.0f * M_PI;

        angles[PITCH] += a * (0.6f * sin(t * w * 1.0f) + 0.4f * sin(t * w * 2.3f + 1.3f));
        angles[YAW] += a * (0.6f * sin(t * w * 0.8f + 0.7f) + 0.4f * sin(t * w * 1.9f + 2.1f));
        angles[ROLL] += a * 0.3f * sin(t * w * 0.6f + 0.4f);
    }

    fx = CG_ItemAt(t, 1 << DC_ZOOM);
    if (fx) {
        fov = fx->a + (fx->b - fx->a) * CG_ItemFrac(fx, t, fx->ease);
    }

    fx = CG_ItemAt(t, 1 << DC_RACK);
    if (fx) {
        vec3_t a2;

        if (CG_TargetOrigin(&fx->target, aim) && CG_TargetOrigin(&fx->target2, a2)) {
            float f = CG_ItemFrac(fx, t, fx->ease);
            trap_Cvar_Set("r_dofFocus", va("%f", Distance(origin, aim) * (1 - f) + Distance(origin, a2) * f));
        }
    } else {
        fx = CG_ItemAt(t, 1 << DC_FOCUS);
        if (fx && CG_TargetOrigin(&fx->target, aim)) {
            trap_Cvar_Set("r_dofFocus", va("%f", MAX(Distance(origin, aim), 8.0f)));
        }
    }

    if (shot && shot->type == DC_FP) {
        if (fov > 1.0f || CG_ItemAt(t, (1 << DC_ROLL) | (1 << DC_SHAKE))) {
            moved = qtrue;
        } else {
            return;
        }
    }
    if (moved && !(shot && shot->type == DC_FP)) {
        // the demo player standing in a teleporter blanks the world; not our camera
        cg.hyperspace = qfalse;
        cg.refdef.rdflags &= ~(RDF_NOWORLDMODEL | RDF_HYPERSPACE);
    }
    dcMoved = moved && !(shot && shot->type == DC_FP);
    if (moved || CG_ItemAt(t, 1 << DC_SHAKE)) {
        VectorCopy(origin, cg.refdef.vieworg);
        VectorCopy(angles, cg.refdefViewAngles);
        AnglesToAxis(cg.refdefViewAngles, cg.refdef.viewaxis);
    }
    if (moved && fov > 1.0f) {
        float x = cg.refdef.width / tan(DEG2RAD(fov) * 0.5f);

        cg.refdef.fov_x = fov;
        cg.refdef.fov_y = RAD2DEG(atan2(cg.refdef.height, x)) * 2.0f;
    }
}

/*
Who hears: the demo player's own sounds are played unspatialised. When the
director moves the camera, the player whose eyes it uses hears (eye), or
nobody, so every sound, the demo player's too, comes from where it happens.
*/
int CG_DirectorListener(int fallback) {
    if (!cg.demoPlayback || !dcMoved) {
        return fallback;
    }
    return dcHideClient >= 0 ? dcHideClient : ENTITYNUM_NONE;
}

qboolean CG_DirectorHidesClient(int clientNum) {
    return cg.demoPlayback && dcHideClient >= 0 && dcHideClient == clientNum;
}

// Third person while the director moves the camera, so the demo player shows.
qboolean CG_DirectorThirdPerson(void) {
    float t;
    dcItem_t* shot;

    if (!CG_DirectorActive()) {
        return qfalse;
    }
    CG_DirectorClock();
    t = dcNow;
    shot = CG_ItemAt(t, DC_CAMERAS);
    if (shot) {
        return shot->type != DC_FP;
    }
    return dcNumKeys >= 2 && t >= dcKeys[0].t && t <= dcKeys[dcNumKeys - 1].t;
}

void CG_DirectorDraw2D(void) {
    vec4_t black = {0, 0, 0, 0};

    if (!CG_DirectorActive() || dcFade <= 0.0f) {
        return;
    }
    black[3] = Com_Clamp(0.0f, 1.0f, dcFade);
    trap_R_SetColor(black);
    trap_R_DrawStretchPic(0, 0, cgs.glconfig.vidWidth, cgs.glconfig.vidHeight, 0, 0, 1, 1, cgs.media.whiteShader);
    trap_R_SetColor(NULL);
}

/* ---- commands --------------------------------------------------------------------------------------- */

static float CG_ArgF(int n) {
    char buf[64];

    trap_Argv(n, buf, sizeof(buf));
    return atof(buf);
}

static dcEase_t CG_ParseEase(const char* s) {
    if (!Q_stricmp(s, "smooth")) return EASE_SMOOTH;
    if (!Q_stricmp(s, "in")) return EASE_IN;
    if (!Q_stricmp(s, "out")) return EASE_OUT;
    return EASE_LINEAR;
}

static dcEase_t CG_ArgEase(int n, int argc, dcEase_t fallback) {
    char buf[32];

    if (n >= argc) {
        return fallback;
    }
    trap_Argv(n, buf, sizeof(buf));
    return CG_ParseEase(buf);
}

static void CG_ArgTarget(int n, dcTarget_t* t) {
    char buf[128];

    trap_Argv(n, buf, sizeof(buf));
    CG_ParseTarget(buf, t);
}

static void CG_ArgVec(int n, vec3_t v) {
    char buf[128];

    trap_Argv(n, buf, sizeof(buf));
    CG_ParseVec(buf, v);
}

static int CG_KeyCompare(const void* a, const void* b) {
    float d = ((const dcKey_t*)a)->t - ((const dcKey_t*)b)->t;
    return d < 0 ? -1 : d > 0;
}

static int CG_FreezeCompare(const void* a, const void* b) {
    float d = ((const dcFreeze_t*)a)->t - ((const dcFreeze_t*)b)->t;
    return d < 0 ? -1 : d > 0;
}

static const char* dcTypeNames[] = {"fixed", "orbit", "chase", "fp",   "look",   "focus", "ramp",
                                    "fade",  "shake", "move",  "spin", "ride",   "follow", "eye",
                                    "vertigo", "rack", "zoom", "roll", "hide"};

void CG_Director_f(void) {
    char sub[32], buf[128];
    dcItem_t* it;
    int argc = trap_Argc();

    trap_Argv(1, sub, sizeof(sub));

    if (!Q_stricmp(sub, "clear")) {
        if (dcNumFreezes) {
            trap_Cvar_Set("cl_freezeDemo", "1");
        }
        dcNumKeys = dcNumItems = dcNumFreezes = 0;
        dcFade = 0;
        dcChaseTime = -1;
        dcPin = -1;
        dcPrevDemo = -1;
        dcHideClient = -1;
        return;
    }
    if (!Q_stricmp(sub, "list")) {
        int i;
        for (i = 0; i < dcNumKeys; i++) {
            CG_Printf("key %.2f  %.0f %.0f %.0f  %.1f %.1f %.1f  fov %.0f\n", dcKeys[i].t, dcKeys[i].origin[0],
                      dcKeys[i].origin[1], dcKeys[i].origin[2], dcKeys[i].angles[0], dcKeys[i].angles[1],
                      dcKeys[i].angles[2], dcKeys[i].fov);
        }
        for (i = 0; i < dcNumItems; i++) {
            CG_Printf("item %d %s  %.3f-%.3f  %s\n", i, dcTypeNames[dcItems[i].type], dcItems[i].t0, dcItems[i].t1,
                      dcItems[i].cvar);
        }
        for (i = 0; i < dcNumFreezes; i++) {
            CG_Printf("freeze %.3f for %.3f\n", dcFreezes[i].t, dcFreezes[i].dur);
        }
        return;
    }
    if (!Q_stricmp(sub, "at")) {
        // pin the timeline clock, for previews of frozen moments
        trap_Argv(2, buf, sizeof(buf));
        dcPin = (!buf[0] || !Q_stricmp(buf, "off")) ? -1 : atof(buf);
        dcClockFrame = -1;
        return;
    }
    if (!Q_stricmp(sub, "where")) {
        dcTarget_t tg;
        vec3_t o, a, v;

        CG_ArgTarget(2, &tg);
        if (CG_TargetState(&tg, o, a, v)) {
            CG_Printf("dc where %.1f %.1f %.1f  angles %.1f %.1f  vel %.0f %.0f %.0f\n", o[0], o[1], o[2], a[0], a[1],
                      v[0], v[1], v[2]);
        } else {
            CG_Printf("dc where none\n");
        }
        return;
    }
    if (!Q_stricmp(sub, "trace")) {
        // line of sight between two points: fraction of the way that is clear
        vec3_t a, b;
        trace_t tr;

        CG_ArgVec(2, a);
        CG_ArgVec(3, b);
        CG_Trace(&tr, a, NULL, NULL, b, -1, MASK_SOLID);
        CG_Printf("dc trace %.4f %.1f %.1f %.1f %d\n", tr.fraction, tr.endpos[0], tr.endpos[1], tr.endpos[2],
                  tr.startsolid);
        return;
    }
    if (!Q_stricmp(sub, "key")) {
        dcKey_t* k;
        if (argc < 10 || dcNumKeys >= DC_MAX_KEYS) {
            CG_Printf("usage: dc key <t> <x> <y> <z> <pitch> <yaw> <roll> <fov>\n");
            return;
        }
        k = &dcKeys[dcNumKeys++];
        k->t = CG_ArgF(2);
        VectorSet(k->origin, CG_ArgF(3), CG_ArgF(4), CG_ArgF(5));
        VectorSet(k->angles, CG_ArgF(6), CG_ArgF(7), CG_ArgF(8));
        k->fov = CG_ArgF(9);
        qsort(dcKeys, dcNumKeys, sizeof(dcKey_t), CG_KeyCompare);
        return;
    }
    if (!Q_stricmp(sub, "freeze")) {
        dcFreeze_t* fr;
        if (argc < 4 || dcNumFreezes >= DC_MAX_FREEZES) {
            CG_Printf("usage: dc freeze <t> <seconds>\n");
            return;
        }
        fr = &dcFreezes[dcNumFreezes++];
        memset(fr, 0, sizeof(*fr));
        fr->t = CG_ArgF(2);
        fr->dur = CG_ArgF(3);
        qsort(dcFreezes, dcNumFreezes, sizeof(dcFreeze_t), CG_FreezeCompare);
        return;
    }

    if (dcNumItems >= DC_MAX_ITEMS) {
        CG_Printf("dc: too many items\n");
        return;
    }
    it = &dcItems[dcNumItems];
    memset(it, 0, sizeof(*it));
    it->t0 = CG_ArgF(2);
    it->t1 = CG_ArgF(3);
    it->ease = EASE_SMOOTH;

    if (!Q_stricmp(sub, "fixed") && argc >= 7) {
        it->type = DC_FIXED;
        VectorSet(it->origin, CG_ArgF(4), CG_ArgF(5), CG_ArgF(6));
        it->fov = argc > 7 ? CG_ArgF(7) : 0;
        if (argc > 8) {
            CG_ArgVec(8, it->angles);
            it->hasAngles = qtrue;
        }
    } else if (!Q_stricmp(sub, "move") && argc >= 6) {
        it->type = DC_MOVE;
        CG_ArgVec(4, it->origin);
        CG_ArgVec(5, it->origin1);
        it->fov = argc > 6 ? CG_ArgF(6) : 0;
        it->ease = CG_ArgEase(7, argc, EASE_SMOOTH);
        if (argc > 8) {
            CG_ArgVec(8, it->angles);
            it->hasAngles = qtrue;
        }
    } else if (!Q_stricmp(sub, "orbit") && argc >= 9) {
        it->type = DC_ORBIT;
        CG_ArgTarget(4, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->d = CG_ArgF(8);
        it->fov = argc > 9 ? CG_ArgF(9) : 0;
        it->e = argc > 10 ? CG_ArgF(10) : it->a;
        it->f = argc > 11 ? CG_ArgF(11) : it->b;
        it->ease = CG_ArgEase(12, argc, EASE_SMOOTH);
    } else if (!Q_stricmp(sub, "spin") && argc >= 9) {
        // dc spin <t0> <t1> <target> <axis> <radius> <ang0> <ang1> [fov] [along] [bank] [ease]
        it->type = DC_SPIN;
        CG_ArgTarget(4, &it->target);
        trap_Argv(5, buf, sizeof(buf));
        if (!Q_stricmp(buf, "up")) {
            it->axisKind = AXIS_UP;
        } else if (!Q_stricmp(buf, "vel")) {
            it->axisKind = AXIS_VEL;
        } else if (!Q_stricmp(buf, "line")) {
            it->axisKind = AXIS_LINE;
        } else {
            it->axisKind = AXIS_VECTOR;
            CG_ParseVec(buf, it->axis);
        }
        it->a = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->d = CG_ArgF(8);
        it->fov = argc > 9 ? CG_ArgF(9) : 0;
        it->e = argc > 10 ? CG_ArgF(10) : 0;
        it->g = argc > 11 ? CG_ArgF(11) : 0;
        it->ease = CG_ArgEase(12, argc, EASE_SMOOTH);
    } else if (!Q_stricmp(sub, "chase") && argc >= 8) {
        it->type = DC_CHASE;
        CG_ArgTarget(4, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->fov = argc > 8 ? CG_ArgF(8) : 0;
        it->d = argc > 9 ? CG_ArgF(9) : 0;
    } else if (!Q_stricmp(sub, "ride") && argc >= 8) {
        it->type = DC_RIDE;
        CG_ArgTarget(4, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->fov = argc > 8 ? CG_ArgF(8) : 0;
        if (argc > 9) {
            CG_ArgVec(9, it->angles);
        }
    } else if (!Q_stricmp(sub, "follow") && argc >= 6) {
        it->type = DC_FOLLOW;
        CG_ArgTarget(4, &it->target);
        CG_ArgVec(5, it->origin);
        if (argc > 6) {
            CG_ArgVec(6, it->origin1);
        } else {
            VectorCopy(it->origin, it->origin1);
        }
        it->fov = argc > 7 ? CG_ArgF(7) : 0;
        it->ease = CG_ArgEase(8, argc, EASE_SMOOTH);
    } else if (!Q_stricmp(sub, "eye") && argc >= 5) {
        it->type = DC_EYE;
        CG_ArgTarget(4, &it->target);
        it->fov = argc > 5 ? CG_ArgF(5) : 0;
        it->a = argc > 6 ? CG_ArgF(6) : 0;
    } else if (!Q_stricmp(sub, "vertigo") && argc >= 11) {
        it->type = DC_VERTIGO;
        CG_ArgTarget(4, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->d = CG_ArgF(8);
        it->e = CG_ArgF(9);
        it->ease = CG_ArgEase(10, argc, EASE_SMOOTH);
    } else if (!Q_stricmp(sub, "fp") && argc >= 4) {
        it->type = DC_FP;
    } else if (!Q_stricmp(sub, "look") && argc >= 5) {
        it->type = DC_LOOK;
        CG_ArgTarget(4, &it->target);
        it->a = argc > 5 ? CG_ArgF(5) : 0;
    } else if (!Q_stricmp(sub, "focus") && argc >= 5) {
        it->type = DC_FOCUS;
        CG_ArgTarget(4, &it->target);
    } else if (!Q_stricmp(sub, "rack") && argc >= 6) {
        it->type = DC_RACK;
        CG_ArgTarget(4, &it->target);
        CG_ArgTarget(5, &it->target2);
        it->ease = CG_ArgEase(6, argc, EASE_SMOOTH);
    } else if ((!Q_stricmp(sub, "zoom") || !Q_stricmp(sub, "roll")) && argc >= 6) {
        it->type = !Q_stricmp(sub, "zoom") ? DC_ZOOM : DC_ROLL;
        it->a = CG_ArgF(4);
        it->b = CG_ArgF(5);
        it->ease = CG_ArgEase(6, argc, EASE_SMOOTH);
    } else if (!Q_stricmp(sub, "hide") && argc >= 5) {
        it->type = DC_HIDE;
        it->a = CG_ArgF(4);
    } else if (!Q_stricmp(sub, "ramp") && argc >= 7) {
        // dc ramp <cvar> <t0> <t1> <v0> <v1> [ease]
        it->type = DC_RAMP;
        trap_Argv(2, it->cvar, sizeof(it->cvar));
        it->t0 = CG_ArgF(3);
        it->t1 = CG_ArgF(4);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->ease = CG_ArgEase(7, argc, EASE_LINEAR);
    } else if (!Q_stricmp(sub, "fade") && argc >= 6) {
        it->type = DC_FADE;
        it->a = CG_ArgF(4);
        it->b = CG_ArgF(5);
    } else if (!Q_stricmp(sub, "shake") && argc >= 6) {
        it->type = DC_SHAKE;
        it->a = CG_ArgF(4);
        it->b = CG_ArgF(5);
    } else {
        CG_Printf("usage: dc clear|list|at|where|trace|key|fixed|move|orbit|spin|chase|ride|follow|eye|vertigo|fp|"
                  "look|focus|rack|zoom|roll|shake|hide|ramp|fade|freeze ... (see cg_director.c)\n");
        return;
    }
    dcNumItems++;
}
