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

// Tooling: a camera director for demo playback.
//
// A timeline of shots, ramps and effects, all keyed to demo time in seconds
// (the same clock as seekdemo), evaluated every frame so the result is smooth
// and repeatable when recorded with the video command.
//
//   dc clear | dc list
//   dc key   <t> <x> <y> <z> <pitch> <yaw> <roll> <fov>   travelling path: spline through keys
//   dc fixed <t0> <t1> <x> <y> <z> [fov]                  still camera (aim it with dc look)
//   dc orbit <t0> <t1> <target> <radius> <height> <yaw0> <yaw1> [fov]
//   dc chase <t0> <t1> <client> <back> <up> <side> [fov]  follows a player, smoothed
//   dc fp    <t0> <t1>                                    first person view of the demo
//   dc look  <t0> <t1> <target|none>                      aims any shot at a target
//   dc focus <t0> <t1> <target>                           depth of field focus follows a target
//   dc ramp  <cvar> <t0> <t1> <v0> <v1> [linear|smooth|in|out]
//   dc fade  <t0> <t1> <a0> <a1>                          black overlay opacity
//   dc shake <t0> <t1> <amplitude> <frequency>            handheld camera
//
// A target is a client number, "pov" for the demo player, or "x,y,z".
// When several shots cover the same time, the one added last wins.

#include "cg_local.h"

#define DC_MAX_KEYS 128
#define DC_MAX_ITEMS 128

typedef enum { DC_FIXED, DC_ORBIT, DC_CHASE, DC_FP, DC_LOOK, DC_FOCUS, DC_RAMP, DC_FADE, DC_SHAKE } dcType_t;
typedef enum { EASE_LINEAR, EASE_SMOOTH, EASE_IN, EASE_OUT } dcEase_t;

typedef struct {
    float t;
    vec3_t origin, angles;
    float fov;
} dcKey_t;

typedef struct {
    int client;     // -1 for a point
    vec3_t point;
    qboolean pov;
    qboolean none;
} dcTarget_t;

typedef struct {
    dcType_t type;
    float t0, t1;
    vec3_t origin;
    float fov;
    dcTarget_t target;
    float a, b, c, d;  // type specific numbers
    char cvar[64];
    dcEase_t ease;
} dcItem_t;

static dcKey_t dcKeys[DC_MAX_KEYS];
static int dcNumKeys;
static dcItem_t dcItems[DC_MAX_ITEMS];
static int dcNumItems;
static float dcFade;
static vec3_t dcChaseSmooth;
static float dcChaseTime = -1;

static float CG_DirectorTime(void) {
    return trap_Cvar_VariableValue("cl_demoPos") * 0.001f;
}

qboolean CG_DirectorActive(void) {
    return cg.demoPlayback && (dcNumKeys || dcNumItems);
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

static void CG_ParseTarget(const char* s, dcTarget_t* t) {
    memset(t, 0, sizeof(*t));
    t->client = -1;
    if (!Q_stricmp(s, "none")) {
        t->none = qtrue;
    } else if (!Q_stricmp(s, "pov")) {
        t->pov = qtrue;
    } else if (strchr(s, ',')) {
        sscanf(s, "%f,%f,%f", &t->point[0], &t->point[1], &t->point[2]);
    } else {
        t->client = atoi(s);
    }
}

// Where a target is now; players are aimed at chest height.
static qboolean CG_TargetOrigin(const dcTarget_t* t, vec3_t out) {
    if (t->none) {
        return qfalse;
    }
    if (t->pov || (t->client >= 0 && t->client == cg.snap->ps.clientNum)) {
        VectorCopy(cg.predictedPlayerState.origin, out);
        out[2] += 16;
        return qtrue;
    }
    if (t->client >= 0) {
        if (t->client >= MAX_CLIENTS || !cg_entities[t->client].currentValid) {
            return qfalse;
        }
        VectorCopy(cg_entities[t->client].lerpOrigin, out);
        out[2] += 16;
        return qtrue;
    }
    VectorCopy(t->point, out);
    return qtrue;
}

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
    angles[PITCH] = CG_LerpAngleShort(dcKeys[i].angles[PITCH], dcKeys[i + 1].angles[PITCH], CG_Ease(f, EASE_SMOOTH));
    angles[YAW] = CG_LerpAngleShort(dcKeys[i].angles[YAW], dcKeys[i + 1].angles[YAW], CG_Ease(f, EASE_SMOOTH));
    angles[ROLL] = CG_LerpAngleShort(dcKeys[i].angles[ROLL], dcKeys[i + 1].angles[ROLL], CG_Ease(f, EASE_SMOOTH));
    *fov = dcKeys[i].fov + (dcKeys[i + 1].fov - dcKeys[i].fov) * CG_Ease(f, EASE_SMOOTH);
    return qtrue;
}

static void CG_AimAt(const vec3_t from, const vec3_t at, vec3_t angles) {
    vec3_t dir;

    VectorSubtract(at, from, dir);
    vectoangles(dir, angles);
}

// Keeps the camera on the near side of any wall between it and what it frames.
static void CG_ClipCamera(const vec3_t anchor, vec3_t pos) {
    vec3_t mins = {-4, -4, -4}, maxs = {4, 4, 4};
    trace_t tr;

    CG_Trace(&tr, anchor, mins, maxs, pos, -1, MASK_SOLID);
    VectorCopy(tr.endpos, pos);
}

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
        f = CG_Ease((t - it->t0) / MAX(it->t1 - it->t0, 0.001f), it->ease);
        if (it->type == DC_RAMP) {
            trap_Cvar_Set(it->cvar, va("%f", it->a + (it->b - it->a) * f));
        } else if (t <= it->t1) {
            dcFade = it->a + (it->b - it->a) * f;
        }
    }
}

void CG_DirectorView(void) {
    float t = CG_DirectorTime(), fov = 0;
    vec3_t origin, angles, aim;
    dcItem_t* shot;
    dcItem_t* look;
    dcItem_t* fx;
    qboolean moved = qfalse;

    if (!CG_DirectorActive()) {
        return;
    }
    CG_DirectorEffects(t);

    VectorCopy(cg.refdef.vieworg, origin);
    VectorCopy(cg.refdefViewAngles, angles);

    shot = CG_ItemAt(t, (1 << DC_FIXED) | (1 << DC_ORBIT) | (1 << DC_CHASE) | (1 << DC_FP));
    if (shot) {
        float f = CG_Ease((t - shot->t0) / MAX(shot->t1 - shot->t0, 0.001f), EASE_SMOOTH);

        fov = shot->fov;
        switch (shot->type) {
            case DC_FIXED:
                VectorCopy(shot->origin, origin);
                moved = qtrue;
                break;
            case DC_ORBIT:
                if (CG_TargetOrigin(&shot->target, aim)) {
                    float yaw = DEG2RAD(shot->c + (shot->d - shot->c) * f);

                    origin[0] = aim[0] + cos(yaw) * shot->a;
                    origin[1] = aim[1] + sin(yaw) * shot->a;
                    origin[2] = aim[2] + shot->b;
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
                    moved = qtrue;
                }
                break;
            case DC_CHASE:
                if (CG_TargetOrigin(&shot->target, aim)) {
                    vec3_t fwd, right, want, yawOnly = {0, 0, 0};
                    float k;

                    yawOnly[YAW] = shot->target.client == cg.snap->ps.clientNum || shot->target.pov
                                       ? cg.predictedPlayerState.viewangles[YAW]
                                       : cg_entities[shot->target.client].lerpAngles[YAW];
                    AngleVectors(yawOnly, fwd, right, NULL);
                    VectorMA(aim, -shot->a, fwd, want);
                    VectorMA(want, shot->c, right, want);
                    want[2] += shot->b;
                    // Critically damped follow, so the camera trails smoothly.
                    k = (dcChaseTime < 0 || t < dcChaseTime || t - dcChaseTime > 0.5f) ? 1.0f
                        : 1.0f - exp(-(t - dcChaseTime) * 6.0f);
                    if (k >= 1.0f) {
                        VectorCopy(want, dcChaseSmooth);
                    } else {
                        int j;
                        for (j = 0; j < 3; j++) {
                            dcChaseSmooth[j] += (want[j] - dcChaseSmooth[j]) * k;
                        }
                    }
                    dcChaseTime = t;
                    VectorCopy(dcChaseSmooth, origin);
                    CG_ClipCamera(aim, origin);
                    CG_AimAt(origin, aim, angles);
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
        CG_ClipCamera(aim, origin);
        CG_AimAt(origin, aim, angles);
    }

    fx = CG_ItemAt(t, 1 << DC_SHAKE);
    if (fx) {
        float a = fx->a, w = fx->b * 2.0f * M_PI;

        angles[PITCH] += a * (0.6f * sin(t * w * 1.0f) + 0.4f * sin(t * w * 2.3f + 1.3f));
        angles[YAW] += a * (0.6f * sin(t * w * 0.8f + 0.7f) + 0.4f * sin(t * w * 1.9f + 2.1f));
        angles[ROLL] += a * 0.3f * sin(t * w * 0.6f + 0.4f);
    }

    fx = CG_ItemAt(t, 1 << DC_FOCUS);
    if (fx && CG_TargetOrigin(&fx->target, aim)) {
        trap_Cvar_Set("r_dofFocus", va("%f", Distance(origin, aim)));
    }

    if (shot && shot->type == DC_FP) {
        return;
    }
    if (moved || fx) {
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

// Third person while the director moves the camera, so the demo player shows.
qboolean CG_DirectorThirdPerson(void) {
    float t;
    dcItem_t* shot;

    if (!CG_DirectorActive()) {
        return qfalse;
    }
    t = CG_DirectorTime();
    shot = CG_ItemAt(t, (1 << DC_FIXED) | (1 << DC_ORBIT) | (1 << DC_CHASE) | (1 << DC_FP));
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

static int CG_KeyCompare(const void* a, const void* b) {
    float d = ((const dcKey_t*)a)->t - ((const dcKey_t*)b)->t;
    return d < 0 ? -1 : d > 0;
}

void CG_Director_f(void) {
    char sub[32], buf[64];
    dcItem_t* it;
    int argc = trap_Argc();

    trap_Argv(1, sub, sizeof(sub));

    if (!Q_stricmp(sub, "clear")) {
        dcNumKeys = dcNumItems = 0;
        dcFade = 0;
        dcChaseTime = -1;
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
            CG_Printf("item %d type %d  %.2f-%.2f  %s\n", i, dcItems[i].type, dcItems[i].t0, dcItems[i].t1,
                      dcItems[i].cvar);
        }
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

    if (dcNumItems >= DC_MAX_ITEMS) {
        CG_Printf("dc: too many items\n");
        return;
    }
    it = &dcItems[dcNumItems];
    memset(it, 0, sizeof(*it));
    it->t0 = CG_ArgF(2);
    it->t1 = CG_ArgF(3);

    if (!Q_stricmp(sub, "fixed") && argc >= 7) {
        it->type = DC_FIXED;
        VectorSet(it->origin, CG_ArgF(4), CG_ArgF(5), CG_ArgF(6));
        it->fov = argc > 7 ? CG_ArgF(7) : 0;
    } else if (!Q_stricmp(sub, "orbit") && argc >= 9) {
        it->type = DC_ORBIT;
        trap_Argv(4, buf, sizeof(buf));
        CG_ParseTarget(buf, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->d = CG_ArgF(8);
        it->fov = argc > 9 ? CG_ArgF(9) : 0;
    } else if (!Q_stricmp(sub, "chase") && argc >= 8) {
        it->type = DC_CHASE;
        trap_Argv(4, buf, sizeof(buf));
        CG_ParseTarget(buf, &it->target);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        it->c = CG_ArgF(7);
        it->fov = argc > 8 ? CG_ArgF(8) : 0;
    } else if (!Q_stricmp(sub, "fp") && argc >= 4) {
        it->type = DC_FP;
    } else if ((!Q_stricmp(sub, "look") || !Q_stricmp(sub, "focus")) && argc >= 5) {
        it->type = !Q_stricmp(sub, "look") ? DC_LOOK : DC_FOCUS;
        trap_Argv(4, buf, sizeof(buf));
        CG_ParseTarget(buf, &it->target);
    } else if (!Q_stricmp(sub, "ramp") && argc >= 7) {
        // dc ramp <cvar> <t0> <t1> <v0> <v1> [ease]
        it->type = DC_RAMP;
        trap_Argv(2, it->cvar, sizeof(it->cvar));
        it->t0 = CG_ArgF(3);
        it->t1 = CG_ArgF(4);
        it->a = CG_ArgF(5);
        it->b = CG_ArgF(6);
        trap_Argv(7, buf, sizeof(buf));
        it->ease = CG_ParseEase(buf);
    } else if (!Q_stricmp(sub, "fade") && argc >= 6) {
        it->type = DC_FADE;
        it->a = CG_ArgF(4);
        it->b = CG_ArgF(5);
        it->ease = EASE_SMOOTH;
    } else if (!Q_stricmp(sub, "shake") && argc >= 6) {
        it->type = DC_SHAKE;
        it->a = CG_ArgF(4);
        it->b = CG_ArgF(5);
    } else {
        CG_Printf("usage: dc clear|list|key|fixed|orbit|chase|fp|look|focus|ramp|fade|shake ... (see cg_director.c)\n");
        return;
    }
    dcNumItems++;
}
