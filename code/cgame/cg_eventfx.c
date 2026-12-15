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

/*
Effects on game events: teleports and respawns, impacts on metal and stone,
rail impacts, lightning hits and jump pads.  Purely cosmetic, client side,
and each one off by default:

  cg_eventFxTeleport   flash and sparks where a player leaves or arrives
                       through a teleporter, and when a player respawns
  cg_eventFxImpacts    sparks and chips that jump off metal and stone when
                       missiles and bullets hit them
  cg_eventFxRail       sparks in the shooter's rail colour at rail impacts
  cg_eventFxLightning  small arcs crawling over a player hit by the
                       lightning gun
  cg_eventFxJumpPad    a short burst when a jump pad throws a player

1 turns an effect on, 2 only during demo playback.

What they look like comes from .fx scripts (the WolfcamQL / q3mme language
of cg_fx_scripts.c), read from every .fx file in scripts/events in alphabetical
order; a block in a later file replaces the block of the same name, so a
copy in the home baseq3 can override the shipped one.  eventFxReload reads
them again, eventFxTest <hook> runs one in front of the view.  The hooks and
their inputs are documented in scripts/events/events.fx.

A main .fx file (cg_fxfile) with player/teleportIn, player/teleportOut or
player/jumpPad still takes over those events completely, as before.

The scripts are read and their shaders registered while the map loads, and
the sprites, sparks and arcs their emitters leave are drawn as batched
polygons (see Drawing below).  cg_eventFxProfile 1 measures what it all
costs; eventFxProfile prints it, as does the end of a demo.
*/

#include "cg_local.h"
#include "cg_fx_compat.h"

#if !defined(Q3_VM) && !defined(_WIN32)
#include <time.h>
#endif

#define EFX_SCRIPT_DIR "scripts/events"
#define EFX_SCRIPT_BUF (64 * 1024)
#define EFX_MAX_HOOKS 64
#define EFX_IMPACTS_PER_FRAME 8 // a shotgun blast is 20 pellets
#define EFX_LG_INTERVAL 45      // ms between arc bursts on one player
#define EFX_RAIL_MEMORY 8
#define EFX_PAIN_WINDOW 200 // ms from a rail or lightning hit to its pain event

typedef struct {
    char name[MAX_QPATH];
    char* script;
    qboolean empty;
    qboolean broken;
} efxHook_t;

static char efxScript[EFX_SCRIPT_BUF];
static int efxScriptUsed;
static efxHook_t efxHooks[EFX_MAX_HOOKS];
static int efxNumHooks;
static efxHook_t* efxPending;
static qboolean efxLoaded;
static int efxNumFiles;

static vmCvar_t cg_eventFxTeleport;
static vmCvar_t cg_eventFxImpacts;
static vmCvar_t cg_eventFxRail;
static vmCvar_t cg_eventFxLightning;
static vmCvar_t cg_eventFxJumpPad;
static vmCvar_t cg_eventFxDistance;
static vmCvar_t cg_eventFxDebug;
static vmCvar_t cg_eventFxProfile;
static qboolean efxRegistered;

// The last teleport out of each client, to tell a teleport from a respawn.
static int efxTeleportOutTime[MAX_CLIENTS];

// The last lightning hit on each client, and the last rails, so a pain event
// can splash where the shot went in.
static struct {
    int time;
    vec3_t point, dir;
} efxLgHit[MAX_CLIENTS];
static int efxLgArcTime[MAX_CLIENTS];

static struct {
    int time;
    vec3_t start, end;
} efxRails[EFX_RAIL_MEMORY];
static int efxNextRail;

static int efxFrameTime, efxFrameImpacts;

static void CG_EventFxRegister(void) {
    if (!efxRegistered) {
        trap_Cvar_Register(&cg_eventFxTeleport, "cg_eventFxTeleport", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxImpacts, "cg_eventFxImpacts", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxRail, "cg_eventFxRail", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxLightning, "cg_eventFxLightning", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxJumpPad, "cg_eventFxJumpPad", "0", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxDistance, "cg_eventFxDistance", "3000", CVAR_ARCHIVE);
        trap_Cvar_Register(&cg_eventFxDebug, "cg_eventFxDebug", "0", 0);
        trap_Cvar_Register(&cg_eventFxProfile, "cg_eventFxProfile", "0", 0);
        efxRegistered = qtrue;
    }
    // Updated on every call: a demo frozen at one cg.time still sees changes.
    trap_Cvar_Update(&cg_eventFxTeleport);
    trap_Cvar_Update(&cg_eventFxImpacts);
    trap_Cvar_Update(&cg_eventFxRail);
    trap_Cvar_Update(&cg_eventFxLightning);
    trap_Cvar_Update(&cg_eventFxJumpPad);
    trap_Cvar_Update(&cg_eventFxDistance);
    trap_Cvar_Update(&cg_eventFxDebug);
    trap_Cvar_Update(&cg_eventFxProfile);
    if (efxFrameTime != cg.time) {
        efxFrameTime = cg.time;
        efxFrameImpacts = 0;
    }
}

static qboolean CG_EventFxOn(const vmCvar_t* cv) {
    return (qboolean)(cv->integer == 1 || (cv->integer == 2 && cg.demoPlayback));
}

/*
=============================================================================
Scripts
=============================================================================
*/

static int CG_EventFxFindHook(const char* name) {
    int i;

    for (i = 0; i < efxNumHooks; i++) {
        if (!Q_stricmp(efxHooks[i].name, name)) {
            return i;
        }
    }
    return -1;
}

static void CG_EventFxFinishPending(void) {
    const char* p;

    if (!efxPending) {
        return;
    }
    efxScriptUsed += strlen(efxPending->script) + 1;
    efxPending->empty = qtrue;
    for (p = efxPending->script; *p; p++) {
        if (*p != '{' && *p != '}' && *p > ' ') {
            efxPending->empty = qfalse;
            break;
        }
    }
    efxPending = NULL;
}

static char* CG_EventFxHookDest(const char* name, int* size) {
    efxHook_t* h;
    int i, room;

    CG_EventFxFinishPending();
    i = CG_EventFxFindHook(name);
    if (i < 0) {
        if (efxNumHooks >= EFX_MAX_HOOKS) {
            CG_Printf("^3event fx: more than %i blocks, skipping '%s'\n", EFX_MAX_HOOKS, name);
            return NULL;
        }
        i = efxNumHooks++;
        memset(&efxHooks[i], 0, sizeof(efxHooks[i]));
        Q_strncpyz(efxHooks[i].name, name, sizeof(efxHooks[i].name));
    }
    room = EFX_SCRIPT_BUF - efxScriptUsed;
    if (room < 256) {
        CG_Printf("^3event fx: scripts too long, skipping '%s'\n", name);
        return NULL;
    }
    h = &efxHooks[i];
    // A later block replaces an earlier one; its old text is left unused.
    h->script = efxScript + efxScriptUsed;
    h->script[0] = '\0';
    h->broken = qfalse;
    efxPending = h;
    *size = room;
    return h->script;
}

static int QDECL CG_EventFxCompareNames(const void* a, const void* b) {
    return Q_stricmp(*(const char* const*)a, *(const char* const*)b);
}

static void CG_EventFxLoad(void) {
    static char list[4096];
    char* names[64];
    char path[MAX_QPATH];
    char* p;
    int i, n, count;

    efxNumHooks = 0;
    efxScriptUsed = 0;
    efxPending = NULL;
    efxNumFiles = 0;
    efxLoaded = qtrue;
    // The token cache is keyed by address and the text is about to change.
    CG_FreeFxJitTokens();
    CG_FX_SetExtraScriptRange(efxScript, efxScript + sizeof(efxScript));

    n = trap_FS_GetFileList(EFX_SCRIPT_DIR, ".fx", list, sizeof(list));
    count = 0;
    for (p = list, i = 0; i < n && count < ARRAY_LEN(names); i++) {
        names[count++] = p;
        p += strlen(p) + 1;
    }
    qsort(names, count, sizeof(names[0]), CG_EventFxCompareNames);
    for (i = 0; i < count; i++) {
        Com_sprintf(path, sizeof(path), "%s/%s", EFX_SCRIPT_DIR, names[i]);
        if (CG_FX_LoadBlockFile(path, CG_EventFxHookDest) >= 0) {
            efxNumFiles++;
        }
        CG_EventFxFinishPending();
    }
}

/*
Loads the scripts and registers the shaders they name while the map loads,
so that the first event does not stall the frame reading files and images.
*/
void CG_EventFxInit(void) {
    int i;

    CG_EventFxRegister();
    CG_EventFxLoad();
    for (i = 0; i < efxNumHooks; i++) {
        char* p = efxHooks[i].script;
        const char* tok;

        if (efxHooks[i].empty || !p) {
            continue;
        }
        while (p) {
            tok = COM_ParseExt(&p, qtrue);
            if (!tok[0]) {
                break;
            }
            if (!Q_stricmp(tok, "shader")) {
                tok = COM_ParseExt(&p, qfalse);
                if (tok[0]) {
                    trap_R_RegisterShader(tok);
                }
            }
        }
    }
}

static int CG_EventFxHook(const char* name) {
    if (!efxLoaded) {
        CG_EventFxLoad();
    }
    return CG_EventFxFindHook(name);
}

/*
Runs a hook with the usual script inputs: origin, dir, parentOrigin and
parentDir, plus whatever the caller put in the extras.  clientNum (or -1)
gives team, clientnum, enemy, teammate, color1 and color2.  Deliberately not
CG_CopyPlayerDataToScriptData: it ties the script to the player entity, and
for the followed player that hid the stock teleport flash spawned right
after the script.
*/
typedef struct {
    const float* end;
    const float* velocity;
    const float* color1;
    const float* color2;
    float width;
} efxExtra_t;

static double CG_EventFxMicroseconds(void) {
#if !defined(Q3_VM) && !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#else
    return trap_Milliseconds() * 1000.0;
#endif
}

/*
=============================================================================
Profile (cg_eventFxProfile 1)

What the event effects cost on the CPU, frame by frame: the scripts run at
each event (birth), the emitters they leave behind (updated every frame by
cg_localents.c) and the native particle pool (cg_ambient.c).  eventFxProfile
prints it, and so does the end of a demo when the cvar is on.
=============================================================================
*/

typedef struct {
    double us[EFXP_NUM];
    double frameUs, maxFrameUs;
    int frames, over1, over2, over5;
    int lastFrame;
    double hookUs[EFX_MAX_HOOKS];
    int hookRuns[EFX_MAX_HOOKS];
    double emitterFrames; // sum over frames of live emitters
    double particleFrames;
    int maxEmitters, maxParticles;
} efxProfile_t;

static efxProfile_t efxProf;
static const char* const efxProfNames[EFXP_NUM] = {"births", "emitters", "particles"};

double CG_EventFxClock(void) {
    return efxRegistered && cg_eventFxProfile.integer ? CG_EventFxMicroseconds() : 0;
}

void CG_EventFxProfileAdd(int what, double t0) {
    double us;

    if (t0 <= 0 || what < 0 || what >= EFXP_NUM) {
        return;
    }
    us = CG_EventFxMicroseconds() - t0;
    efxProf.us[what] += us;
    efxProf.frameUs += us;
}

// Either may be -1: not counted by this caller.
void CG_EventFxProfileCount(int emitters, int particles) {
    if (!efxRegistered || !cg_eventFxProfile.integer) {
        return;
    }
    if (emitters >= 0) {
        efxProf.emitterFrames += emitters;
        efxProf.maxEmitters = MAX(efxProf.maxEmitters, emitters);
    }
    if (particles >= 0) {
        efxProf.particleFrames += particles;
        efxProf.maxParticles = MAX(efxProf.maxParticles, particles);
    }
}

// Once a frame, after everything else.
void CG_EventFxProfileFrame(void) {
    if (!efxRegistered || !cg_eventFxProfile.integer || cg.clientFrame == efxProf.lastFrame) {
        return;
    }
    efxProf.lastFrame = cg.clientFrame;
    efxProf.frames++;
    if (efxProf.frameUs > efxProf.maxFrameUs) {
        efxProf.maxFrameUs = efxProf.frameUs;
    }
    efxProf.over1 += efxProf.frameUs > 1000.0;
    efxProf.over2 += efxProf.frameUs > 2000.0;
    efxProf.over5 += efxProf.frameUs > 5000.0;
    efxProf.frameUs = 0;
}

void CG_EventFxProfile_f(void) {
    int i, n = efxProf.frames ? efxProf.frames : 1;
    double total = 0;

    for (i = 0; i < EFXP_NUM; i++) {
        total += efxProf.us[i];
    }
    CG_Printf("event fx profile: %i frames, %.3f ms/frame mean, worst frame %.2f ms, %i over 1 ms, %i over 2 ms, %i over 5 ms\n",
              efxProf.frames, total / n / 1000.0, efxProf.maxFrameUs / 1000.0, efxProf.over1, efxProf.over2, efxProf.over5);
    for (i = 0; i < EFXP_NUM; i++) {
        CG_Printf("  %-10s %.3f ms/frame\n", efxProfNames[i], efxProf.us[i] / n / 1000.0);
    }
    CG_Printf("  live emitters %.1f mean, %i max; event particles %.1f mean, %i max\n", efxProf.emitterFrames / n,
              efxProf.maxEmitters, efxProf.particleFrames / n, efxProf.maxParticles);
    for (i = 0; i < efxNumHooks; i++) {
        if (efxProf.hookRuns[i]) {
            CG_Printf("  %-28s %5i runs, %6.1f us each\n", efxHooks[i].name, efxProf.hookRuns[i],
                      efxProf.hookUs[i] / efxProf.hookRuns[i]);
        }
    }
    if (trap_Argc() > 1 && !Q_stricmp(CG_Argv(1), "reset")) {
        memset(&efxProf, 0, sizeof(efxProf));
    }
}

void CG_EventFxShutdown(void) {
    if (efxRegistered && cg_eventFxProfile.integer && efxProf.frames) {
        CG_EventFxProfile_f();
    }
}

static qboolean CG_EventFxRun(int hook, int clientNum, const vec3_t origin, const vec3_t dir, const efxExtra_t* x) {
    efxHook_t* h;
    double t0;
    qboolean failed;

    if (hook < 0) {
        return qfalse;
    }
    h = &efxHooks[hook];
    if (h->empty || h->broken) {
        return qfalse;
    }
    CG_ResetScriptVars();
    if (clientNum >= 0 && clientNum < MAX_CLIENTS) {
        clientInfo_t* ci = &cgs.clientinfo[clientNum];

        ScriptVars.clientNum = clientNum;
        ScriptVars.team = ci->team;
        ScriptVars.enemy = CG_IsEnemy(ci);
        ScriptVars.teamMate = CG_IsTeammate(ci);
        VectorCopy(ci->color1, ScriptVars.color1);
        VectorCopy(ci->color2, ScriptVars.color2);
    }
    VectorCopy(origin, ScriptVars.origin);
    VectorCopy(origin, ScriptVars.parentOrigin);
    VectorCopy(origin, ScriptVars.impactOrigin);
    VectorCopy(origin, ScriptVars.lastIntervalPosition);
    VectorCopy(origin, ScriptVars.lastDistancePosition);
    if (dir) {
        VectorCopy(dir, ScriptVars.dir);
        VectorCopy(dir, ScriptVars.parentDir);
        VectorCopy(dir, ScriptVars.impactDir);
    } else {
        VectorSet(ScriptVars.dir, 0, 0, 1);
        VectorSet(ScriptVars.parentDir, 0, 0, 1);
    }
    ScriptVars.lastIntervalTime = cg.time;
    ScriptVars.lastDistanceTime = cg.time;
    Vector4Set(ScriptVars.color, 1, 1, 1, 1);
    ScriptVars.size = 1;
    ScriptVars.width = 1;
    if (x) {
        if (x->end) {
            VectorCopy(x->end, ScriptVars.end);
            VectorCopy(x->end, ScriptVars.parentEnd);
        }
        if (x->velocity) {
            VectorCopy(x->velocity, ScriptVars.velocity);
            VectorCopy(x->velocity, ScriptVars.parentVelocity);
        }
        if (x->color1) {
            VectorCopy(x->color1, ScriptVars.color1);
        }
        if (x->color2) {
            VectorCopy(x->color2, ScriptVars.color2);
        }
        if (x->width > 0) {
            ScriptVars.width = x->width;
        }
    }

    t0 = cg_eventFxDebug.integer || cg_eventFxProfile.integer ? CG_EventFxMicroseconds() : 0;
    failed = CG_RunQ3mmeScript(h->script, NULL);
    if (cg_eventFxProfile.integer) {
        efxProf.hookUs[hook] += CG_EventFxMicroseconds() - t0;
        efxProf.hookRuns[hook]++;
    }
    if (cg_eventFxDebug.integer) {
        // cg_eventFxDebug 1: which hook ran, when (server time), where and its cost.
        CG_Printf("event fx: %s at %i (%.0f %.0f %.0f), %.0f from the view, %.0f us\n", h->name, cg.time,
                  origin[0], origin[1], origin[2], Distance(origin, cg.refdef.vieworg),
                  CG_EventFxMicroseconds() - t0);
    }
    if (failed) {
        h->broken = qtrue;
        CG_Printf("^3event fx: '%s' has an error, off until eventFxReload\n", h->name);
        return qfalse;
    }
    return qtrue;
}

static qboolean CG_EventFxNear(const vec3_t origin) {
    float d = cg_eventFxDistance.value;

    if (d <= 0) {
        return qtrue;
    }
    return (qboolean)(DistanceSquared(origin, cg.refdef.vieworg) < d * d);
}

/*
=============================================================================
Teleports, respawns, jump pads
=============================================================================
*/

/*
A player came out of a teleporter or respawned at origin.  The server sends
a teleport out at the old spot in the same frame as a teleport in, and a
respawn has no teleport out: that tells them apart.  Returns qtrue when a
script ran (the stock flash and sound still play).
*/
static qboolean CG_EventFxTeleport2(int clientNum, const vec3_t origin, qboolean out) {
    int hook;

    CG_EventFxRegister();
    if (clientNum < 0 || clientNum >= MAX_CLIENTS) {
        return qfalse;
    }
    if (out) {
        efxTeleportOutTime[clientNum] = cg.time;
    }
    if (!CG_EventFxOn(&cg_eventFxTeleport) || !CG_EventFxNear(origin)) {
        return qfalse;
    }
    if (out) {
        hook = CG_EventFxHook("event/teleport/out");
    } else {
        int dt = cg.time - efxTeleportOutTime[clientNum];
        qboolean teleported = (qboolean)(efxTeleportOutTime[clientNum] && dt >= 0 && dt < 250);
        hook = CG_EventFxHook(teleported ? "event/teleport/in" : "event/respawn");
    }
    return CG_EventFxRun(hook, clientNum, origin, NULL, NULL);
}

static qboolean CG_EventFxJumpPad2(centity_t* cent) {
    vec3_t up = {0, 0, 1};
    efxExtra_t x;

    CG_EventFxRegister();
    if (!CG_EventFxOn(&cg_eventFxJumpPad) || !CG_EventFxNear(cent->lerpOrigin)) {
        return qfalse;
    }
    memset(&x, 0, sizeof(x));
    x.velocity = cent->currentState.pos.trDelta;
    return CG_EventFxRun(CG_EventFxHook("event/jumppad"), cent->currentState.number, cent->lerpOrigin, up, &x);
}

/*
=============================================================================
Impacts
=============================================================================
*/

static const char* CG_EventFxWeaponName(int weapon) {
    switch (weapon) {
        case WP_MACHINEGUN: return "machinegun";
        case WP_SHOTGUN: return "shotgun";
        case WP_GRENADE_LAUNCHER: return "grenade";
        case WP_ROCKET_LAUNCHER: return "rocket";
        case WP_PLASMAGUN: return "plasma";
        case WP_BFG: return "bfg";
        case WP_NAILGUN: return "nailgun";
        case WP_PROX_LAUNCHER: return "proxmine";
        case WP_CHAINGUN: return "chaingun";
        case WP_HMG: return "hmg";
        default: return NULL;
    }
}

// How hard the impact is, for the scripts (the `width` input).
static float CG_EventFxStrength(int weapon) {
    switch (weapon) {
        case WP_GRENADE_LAUNCHER:
        case WP_ROCKET_LAUNCHER:
        case WP_PROX_LAUNCHER:
        case WP_BFG:
            return 3.0f;
        case WP_PLASMAGUN:
            return 0.8f;
        case WP_SHOTGUN:
            return 0.6f;
        case WP_HMG:
            return 1.3f;
        default:
            return 1.0f;
    }
}

// The map's light at a point, 0..1, for sprites that would otherwise glow
// in the dark (stone chips are not lit by the renderer).
static void CG_EventFxLight(const vec3_t origin, const vec3_t dir, vec3_t out) {
    vec3_t ambient, directed, ldir, p;
    int i;

    VectorMA(origin, 4.0f, dir, p);
    if (!trap_R_LightForPoint(p, ambient, directed, ldir)) {
        VectorSet(out, 0.7f, 0.7f, 0.7f);
        return;
    }
    for (i = 0; i < 3; i++) {
        out[i] = (ambient[i] + 0.6f * directed[i]) / 200.0f;
        if (out[i] < 0.08f) {
            out[i] = 0.08f;
        } else if (out[i] > 1.0f) {
            out[i] = 1.0f;
        }
    }
}

/*
A missile or bullet hit the world at origin, dir is the surface normal.
metal: the server said so (EV_MISSILE_MISS_METAL); otherwise the surface is
traced, since bullet impacts do not say.  Runs event/impact/<metal|stone>/
<weapon>, or event/impact/<metal|stone> when there is no weapon block.
Rail impacts go to event/rail/impact with the rail colour in color1.
*/
static void CG_EventFxImpact2(int weapon, int clientNum, const vec3_t origin, const vec3_t dir, qboolean metal,
                              const float* railColor) {
    efxExtra_t x;
    vec3_t light;
    char name[MAX_QPATH];
    const char* surface;
    const char* wname;
    int hook;

    CG_EventFxRegister();

    if (weapon == WP_RAILGUN) {
        if (!CG_EventFxOn(&cg_eventFxRail) || !CG_EventFxNear(origin)) {
            return;
        }
        memset(&x, 0, sizeof(x));
        CG_EventFxLight(origin, dir, light);
        x.color1 = railColor ? railColor : cgs.clientinfo[clientNum & (MAX_CLIENTS - 1)].color1;
        x.color2 = light;
        CG_EventFxRun(CG_EventFxHook("event/rail/impact"), clientNum, origin, dir, &x);
        return;
    }

    wname = CG_EventFxWeaponName(weapon);
    if (!wname || !CG_EventFxOn(&cg_eventFxImpacts) || !CG_EventFxNear(origin)) {
        return;
    }
    if (efxFrameImpacts >= EFX_IMPACTS_PER_FRAME) {
        return;
    }

    if (!metal) {
        trace_t tr;
        vec3_t start, end;

        VectorMA(origin, 2.0f, dir, start);
        VectorMA(origin, -8.0f, dir, end);
        trap_CM_BoxTrace(&tr, start, end, NULL, NULL, 0, CONTENTS_SOLID);
        if (tr.fraction < 1.0f) {
            if (tr.surfaceFlags & (SURF_SKY | SURF_NOIMPACT)) {
                return;
            }
            metal = (qboolean)((tr.surfaceFlags & SURF_METALSTEPS) != 0);
        }
    }
    surface = metal ? "metal" : "stone";

    Com_sprintf(name, sizeof(name), "event/impact/%s/%s", surface, wname);
    hook = CG_EventFxHook(name);
    if (hook < 0) {
        Com_sprintf(name, sizeof(name), "event/impact/%s", surface);
        hook = CG_EventFxHook(name);
    }
    if (hook < 0) {
        return;
    }

    memset(&x, 0, sizeof(x));
    CG_EventFxLight(origin, dir, light);
    x.color1 = light;
    x.width = CG_EventFxStrength(weapon);
    if (CG_EventFxRun(hook, -1, origin, dir, &x)) {
        efxFrameImpacts++;
    }
}

/*
=============================================================================
Lightning and rail hits on players
=============================================================================
*/

/*
The lightning beam of shooter is on target this frame, entering at point
along forward.  A few times a second arcs crawl over the target.
*/
static void CG_EventFxLightningHit2(int shooter, int target, const vec3_t point, const vec3_t forward) {
    centity_t* cent;
    efxExtra_t x;
    vec3_t centre;
    int last;

    if (target < 0 || target >= MAX_CLIENTS) {
        return;
    }
    efxLgHit[target].time = cg.time;
    VectorCopy(point, efxLgHit[target].point);
    VectorCopy(forward, efxLgHit[target].dir);

    CG_EventFxRegister();
    if (!CG_EventFxOn(&cg_eventFxLightning) || !CG_EventFxNear(point)) {
        return;
    }
    // Not on our own body in first person: it would fill the screen.
    if (cg.snap && target == cg.snap->ps.clientNum && !cg.renderingThirdPerson && !cgs.freecam) {
        return;
    }
    last = efxLgArcTime[target];
    if (last && cg.time >= last && cg.time - last < EFX_LG_INTERVAL) {
        return;
    }
    efxLgArcTime[target] = cg.time;

    cent = &cg_entities[target];
    VectorCopy(cent->lerpOrigin, centre);
    centre[2] += (cent->currentState.eFlags & EF_DEAD) ? -16.0f : 4.0f;
    memset(&x, 0, sizeof(x));
    x.end = centre;
    x.velocity = cent->currentState.pos.trDelta;
    CG_EventFxRun(CG_EventFxHook("event/lightning/hit"), target, point, forward, &x);
    (void)shooter;
}

// Every rail trail, predicted or not, so pain events can find where it went in.
void CG_EventFxRailLine(const vec3_t start, const vec3_t end) {
    efxRails[efxNextRail].time = cg.time;
    VectorCopy(start, efxRails[efxNextRail].start);
    VectorCopy(end, efxRails[efxNextRail].end);
    efxNextRail = (efxNextRail + 1) % EFX_RAIL_MEMORY;
}

/*
A player was hurt.  Bullets and missiles splash blood where they hit
already; the rail and the lightning gun do not, so when one of them just
went through this player splash where it went in, spraying along the shot.
Only with cg_gore (CG_GoreSplash does nothing without it).
*/
void CG_EventFxPain(centity_t* cent) {
    int clientNum = cent->currentState.number;
    vec3_t centre, d, p;
    float best = 1e9f;
    int i, bestRail = -1;

    if (clientNum < 0 || clientNum >= MAX_CLIENTS || !CG_GoreActive()) {
        return;
    }
    if (cg.snap && clientNum == cg.snap->ps.clientNum && !cg.renderingThirdPerson && !cgs.freecam) {
        return;
    }

    if (efxLgHit[clientNum].time && cg.time >= efxLgHit[clientNum].time &&
        cg.time - efxLgHit[clientNum].time < EFX_PAIN_WINDOW) {
        CG_GoreSplash(efxLgHit[clientNum].point, efxLgHit[clientNum].dir, clientNum);
        return;
    }

    VectorCopy(cent->lerpOrigin, centre);
    centre[2] += 8.0f;
    for (i = 0; i < EFX_RAIL_MEMORY; i++) {
        vec3_t seg, rel;
        float len, t, dist;

        if (!efxRails[i].time || cg.time < efxRails[i].time || cg.time - efxRails[i].time > EFX_PAIN_WINDOW) {
            continue;
        }
        VectorSubtract(efxRails[i].end, efxRails[i].start, seg);
        len = VectorNormalize(seg);
        VectorSubtract(centre, efxRails[i].start, rel);
        t = DotProduct(rel, seg);
        if (t < 0 || t > len) {
            continue;
        }
        VectorMA(efxRails[i].start, t, seg, p);
        dist = Distance(p, centre);
        if (dist < 40.0f && dist < best) {
            best = dist;
            bestRail = i;
        }
    }
    if (bestRail < 0) {
        return;
    }
    VectorSubtract(efxRails[bestRail].end, efxRails[bestRail].start, d);
    VectorNormalize(d);
    // Where the rail enters the body: back along the line from its closest point.
    VectorSubtract(centre, efxRails[bestRail].start, p);
    VectorMA(efxRails[bestRail].start, DotProduct(p, d) - 12.0f, d, p);
    CG_GoreSplash(p, d, clientNum);
}

/*
=============================================================================
Commands
=============================================================================
*/

void CG_EventFxReload_f(void) {
    // Live effects still point into the old text.
    CG_RemoveFXLocalEntities(qtrue, 0);
    CG_EventFxLoad();
    CG_Printf("event fx: %i blocks from %i files in %s\n", efxNumHooks, efxNumFiles, EFX_SCRIPT_DIR);
}

void CG_EventFxList_f(void) {
    int i;

    if (!efxLoaded) {
        CG_EventFxLoad();
    }
    for (i = 0; i < efxNumHooks; i++) {
        CG_Printf("  %-36s %s\n", efxHooks[i].name,
                  efxHooks[i].broken ? "^1error" : efxHooks[i].empty ? "^3empty" : "");
    }
    CG_Printf("%i blocks from %i files, %i of %i bytes\n", efxNumHooks, efxNumFiles, efxScriptUsed, EFX_SCRIPT_BUF);
}

/*
eventFxTest <hook> [distance]

Runs a hook against the wall or floor in front of the view (on the spot
for the player hooks), whatever the cvars say.  Demo or sv_cheats only.
*/
void CG_EventFxTest_f(void) {
    trace_t tr;
    vec3_t forward, end, pos, dir;
    efxExtra_t x;
    vec3_t light, centre;
    char name[MAX_QPATH];
    int hook;
    float dist;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("eventFxTest needs a demo or sv_cheats 1\n");
        return;
    }
    if (trap_Argc() < 2) {
        CG_Printf("usage: eventFxTest <hook> [distance], see eventFxList\n");
        return;
    }
    CG_EventFxRegister();
    Q_strncpyz(name, CG_Argv(1), sizeof(name));
    if (Q_stricmpn(name, "event/", 6)) {
        Com_sprintf(name, sizeof(name), "event/%s", CG_Argv(1));
    }
    hook = CG_EventFxHook(name);
    if (hook < 0) {
        CG_Printf("eventFxTest: no block '%s'\n", name);
        return;
    }
    dist = trap_Argc() > 2 ? atof(CG_Argv(2)) : 2048.0f;

    AngleVectors(cg.refdefViewAngles, forward, NULL, NULL);
    VectorMA(cg.refdef.vieworg, dist, forward, end);
    trap_CM_BoxTrace(&tr, cg.refdef.vieworg, end, NULL, NULL, 0, CONTENTS_SOLID);
    VectorCopy(tr.endpos, pos);
    if (tr.fraction < 1.0f) {
        VectorCopy(tr.plane.normal, dir);
    } else {
        VectorNegate(forward, dir);
    }

    memset(&x, 0, sizeof(x));
    CG_EventFxLight(pos, dir, light);
    x.color1 = light;
    x.color2 = light;
    x.width = 3.0f;
    if (!Q_stricmp(name, "event/lightning/hit")) {
        // A pretend body standing where the view looks.
        VectorMA(pos, 24.0f, dir, centre);
        VectorMA(centre, 18.0f, dir, pos);
        x.end = centre;
        VectorCopy(forward, dir);
    } else if (!Q_stricmp(name, "event/rail/impact")) {
        x.color1 = cgs.clientinfo[cg.snap ? cg.snap->ps.clientNum : 0].color1;
    } else if (!Q_stricmpn(name, "event/impact/", 13)) {
        x.width = trap_Argc() > 3 ? atof(CG_Argv(3)) : 1.0f;
    }
    CG_EventFxRun(hook, -1, pos, dir, &x);
}

qboolean CG_EventFxTeleport(int clientNum, const vec3_t origin, qboolean out) {
    double t0 = CG_EventFxClock();
    qboolean ran = CG_EventFxTeleport2(clientNum, origin, out);
    CG_EventFxProfileAdd(EFXP_BIRTH, t0);
    return ran;
}

qboolean CG_EventFxJumpPad(centity_t* cent) {
    double t0 = CG_EventFxClock();
    qboolean ran = CG_EventFxJumpPad2(cent);
    CG_EventFxProfileAdd(EFXP_BIRTH, t0);
    return ran;
}

void CG_EventFxImpact(int weapon, int clientNum, const vec3_t origin, const vec3_t dir, qboolean metal,
                      const float* railColor) {
    double t0 = CG_EventFxClock();
    CG_EventFxImpact2(weapon, clientNum, origin, dir, metal, railColor);
    CG_EventFxProfileAdd(EFXP_BIRTH, t0);
}

void CG_EventFxLightningHit(int shooter, int target, const vec3_t point, const vec3_t forward) {
    double t0 = CG_EventFxClock();
    CG_EventFxLightningHit2(shooter, target, point, forward);
    CG_EventFxProfileAdd(EFXP_BIRTH, t0);
}

// Whether an emitter's script is one of ours, for the profile.
qboolean CG_EventFxOwnsScript(const char* script) {
    return (qboolean)(script >= efxScript && script < efxScript + sizeof(efxScript));
}

/*
=============================================================================
Drawing

The emitters the scripts leave behind (sprites, sparks, arcs) would each be
an entity of their own, a draw call each in the renderer and, in OpenGL 2,
a stall on the vertex buffer each: a few hundred sparks cost milliseconds.
They are drawn here instead as polygons, all of one shader in one batch,
with the very quads the renderer builds for those entity types
(RB_SurfaceSprite, RB_SurfaceSpark, RB_SurfaceSpriteFixed,
RB_SurfaceBeamQ3mme), so they look the same.
=============================================================================
*/

#define EFX_MAX_QUADS 4096

typedef struct {
    qhandle_t shader;
    polyVert_t v[4];
} efxQuad_t;

static efxQuad_t efxQuads[EFX_MAX_QUADS];
static int efxNumQuads;
static polyVert_t efxBatch[EFX_MAX_QUADS * 4];

// Diagnostics: cg_eventFxProfile 3 drops the lights, 5 the sprites, 9 draws
// them as entities as before.
qboolean CG_EventFxSkipLight(void) {
    return (qboolean)(efxRegistered && (cg_eventFxProfile.integer & 2));
}

// RB_AddQuadStampExt: origin +-left +-up, st 0..1.
static void CG_EventFxStamp(qhandle_t shader, const vec3_t o, const vec3_t left, const vec3_t up, const byte* rgba) {
    efxQuad_t* q = &efxQuads[efxNumQuads++];
    int k;

    q->shader = shader;
    for (k = 0; k < 3; k++) {
        q->v[0].xyz[k] = o[k] + left[k] + up[k];
        q->v[1].xyz[k] = o[k] - left[k] + up[k];
        q->v[2].xyz[k] = o[k] - left[k] - up[k];
        q->v[3].xyz[k] = o[k] + left[k] - up[k];
    }
    q->v[0].st[0] = 0; q->v[0].st[1] = 0;
    q->v[1].st[0] = 1; q->v[1].st[1] = 0;
    q->v[2].st[0] = 1; q->v[2].st[1] = 1;
    q->v[3].st[0] = 0; q->v[3].st[1] = 1;
    for (k = 0; k < 4; k++) {
        q->v[k].modulate[0] = rgba[0];
        q->v[k].modulate[1] = rgba[1];
        q->v[k].modulate[2] = rgba[2];
        q->v[k].modulate[3] = rgba[3];
    }
}

static void CG_EventFxSprite(const refEntity_t* re) {
    vec3_t left, up;
    float radius = re->radius;

    if (re->rotation == 0) {
        VectorScale(cg.refdef.viewaxis[1], radius, left);
        VectorScale(cg.refdef.viewaxis[2], radius, up);
    } else {
        float ang = M_PI * re->rotation / 180;
        float s = sin(ang), c = cos(ang);

        VectorScale(cg.refdef.viewaxis[1], c * radius, left);
        VectorMA(left, -s * radius, cg.refdef.viewaxis[2], left);
        VectorScale(cg.refdef.viewaxis[2], c * radius, up);
        VectorMA(up, s * radius, cg.refdef.viewaxis[1], up);
    }
    CG_EventFxStamp(re->customShader, re->origin, left, up, re->shaderRGBA);
}

static void CG_EventFxSpriteFixed(const refEntity_t* re) {
    vec3_t angles, axis[3];

    vectoangles(re->oldorigin, angles);
    AngleVectors(angles, axis[0], axis[1], axis[2]);
    VectorSubtract(vec3_origin, axis[1], axis[1]);
    RotateAroundDirection(axis, re->rotation);
    VectorScale(axis[1], re->radius, axis[1]);
    VectorScale(axis[2], re->radius, axis[2]);
    CG_EventFxStamp(re->customShader, re->origin, axis[2], axis[1], re->shaderRGBA);
}

static void CG_EventFxSpark(const refEntity_t* re) {
    vec3_t left, up, v, newForward;

    VectorCopy(re->oldorigin, up);
    VectorNormalize(up);
    PointToPlane(v, cg.refdef.vieworg, re->origin, up);
    VectorSubtract(v, re->origin, newForward);
    VectorNormalize(newForward);
    CrossProduct(up, newForward, left);
    VectorNormalize(left);
    VectorScale(left, -re->width * 0.5f, left);
    VectorScale(up, -re->radius * 0.5f, up);
    CG_EventFxStamp(re->customShader, re->origin, up, left, re->shaderRGBA);
}

static void CG_EventFxBeam(const refEntity_t* re) {
    vec3_t angles, forward, left, up, v, newForward, origin;
    int i, repetitions = re->rotation ? (int)(180.0f / re->rotation) : 1;
    float radius = re->radius * 0.5f;
    float width = VectorLength(re->oldorigin) * 0.5f;

    vectoangles(re->oldorigin, angles);
    for (i = 0; i < repetitions; i++) {
        angles[ROLL] = i ? angles[ROLL] + re->rotation : angles[ROLL];
        AngleVectors(angles, forward, left, up);
        PointToPlane(v, cg.refdef.vieworg, re->origin, forward);
        VectorSubtract(v, re->origin, newForward);
        VectorNormalize(newForward);
        CrossProduct(forward, newForward, left);
        VectorScale(left, -radius, up);
        VectorScale(forward, -width, left);
        VectorMA(re->origin, width, forward, origin);
        CG_EventFxStamp(re->customShader, origin, left, up, re->shaderRGBA);
    }
}

// Takes an emitter's entity; qfalse leaves it to the renderer.
qboolean CG_EventFxDrawRef(const refEntity_t* re) {
    int quads;

    if (efxRegistered && (cg_eventFxProfile.integer & 4)) {
        return qtrue;
    }
    if (efxRegistered && (cg_eventFxProfile.integer & 8)) {
        return qfalse;
    }
    if (!re->customShader || re->renderfx) {
        return qfalse;
    }
    switch (re->reType) {
        case RT_SPRITE:
        case RT_SPRITE_FIXED:
        case RT_SPARK:
            quads = 1;
            break;
        case RT_BEAM_Q3MME:
            quads = re->rotation ? (int)(180.0f / re->rotation) : 1;
            break;
        default:
            return qfalse;
    }
    if (quads < 1 || efxNumQuads + quads > EFX_MAX_QUADS) {
        return qfalse;
    }
    switch (re->reType) {
        case RT_SPRITE: CG_EventFxSprite(re); break;
        case RT_SPRITE_FIXED: CG_EventFxSpriteFixed(re); break;
        case RT_SPARK: CG_EventFxSpark(re); break;
        default: CG_EventFxBeam(re); break;
    }
    return qtrue;
}

// After the local entities: hands the quads to the renderer, a batch a shader.
void CG_EventFxFlush(void) {
    int i, j, n;
    qhandle_t shader;

    if (efxRegistered) {
        trap_Cvar_Update(&cg_eventFxProfile);
    }

    for (i = 0; i < efxNumQuads; i++) {
        shader = efxQuads[i].shader;
        if (!shader) {
            continue;
        }
        n = 0;
        for (j = i; j < efxNumQuads; j++) {
            if (efxQuads[j].shader == shader) {
                memcpy(&efxBatch[n * 4], efxQuads[j].v, sizeof(efxQuads[j].v));
                efxQuads[j].shader = 0;
                n++;
            }
        }
        trap_R_AddPolysToScene(shader, 4, efxBatch, n);
    }
    efxNumQuads = 0;
}
