/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
/*
Shadows and lights of what the viewer cannot see (FX-54).

The server sends every player in the viewer's PVS, which is coarse: players
behind a thin wall, under a floor or round a corner are in the snapshot.  The
renderer then projects their shadows and lights with no occlusion between the
source and the surface it lands on, so a hidden player can show through
geometry: a player shadow (r_playerShadows) on the floor on this side of a
wall or under a bridge, the sun shadow round a corner, a muzzle flash, rocket
or rail light through a wall, the lightFx halo, the flag carrier's glow.

cg_occludedFx says where those effects of hidden sources are drawn, like the
other effects: 0 never, 1 always (as before), 2 only while a demo plays (the
default: live play is fair, demos and videos keep the full look).

"Hidden" is a line of sight from the view origin through the world's solid
brushes (not players, not patches' clip, not glass): a cheap, conservative
test.  A player is seen when any of seven points of its box is; a light when
its origin is (or lies within a few units of the first solid in the way, so
an impact light on a wall the viewer faces still counts as seen).
*/
#include "cg_local.h"

static vmCvar_t cg_occludedFx;
static qboolean cg_occludedFxRegistered;

// a light whose origin lies this close behind the first solid still counts
// as seen: impact lights sit on the wall they hit
#define OCC_LIGHT_SLACK 6.0f
// a light this close to the eye is the viewer's own (muzzle flash)
#define OCC_LIGHT_NEAR 40.0f

static struct {
    int frame;
    qboolean hidden;
} occPlayers[MAX_GENTITIES];

static int occFrame = -1;
static qboolean occActive;
static vec3_t occEye;

static void CG_OccludedFxRegister(void) {
    if (!cg_occludedFxRegistered) {
        trap_Cvar_Register(&cg_occludedFx, "cg_occludedFx", "2", CVAR_ARCHIVE);
        cg_occludedFxRegistered = qtrue;
    }
    trap_Cvar_Update(&cg_occludedFx);
}

/*
Once a frame: whether hidden sources lose their shadows and lights now, and
from where the viewer looks.
*/
static void CG_OccludedFxFrame(void) {
    int mode;

    if (occFrame == cg.clientFrame) {
        return;
    }
    occFrame = cg.clientFrame;
    CG_OccludedFxRegister();
    mode = cg_occludedFx.integer;
    occActive = (qboolean)(mode == 0 || (mode == 2 && !cg.demoPlayback));
    VectorCopy(cg.refdef.vieworg, occEye);
    if (occActive && (CG_PointContents(occEye, -1) & CONTENTS_SOLID)) {
        occActive = qfalse; // a view inside a wall (noclip) sees nothing: cull nothing
    }
}

static qboolean CG_OccludedLineClear(const vec3_t end, float slack) {
    trace_t tr;
    vec3_t d;

    trap_CM_BoxTrace(&tr, occEye, end, NULL, NULL, 0, CONTENTS_SOLID);
    if (tr.fraction >= 1.0f || tr.allsolid) {
        return qtrue;
    }
    if (slack > 0.0f) {
        VectorSubtract(tr.endpos, end, d);
        return (qboolean)(DotProduct(d, d) <= slack * slack);
    }
    return qfalse;
}

/*
Whether the shadows and lights of this player are left out: cg_occludedFx
culls here and none of its box is in the viewer's line of sight.
*/
qboolean CG_PlayerOccluded(const centity_t* cent) {
    int num = cent->currentState.number;
    vec3_t mins, maxs, base, pt, side, dir;
    float half, zmid;
    int i;

    CG_OccludedFxFrame();
    if (!occActive || num < 0 || num >= MAX_GENTITIES) {
        return qfalse;
    }
    if (num == cg.snap->ps.clientNum) {
        return qfalse; // the viewer's own body
    }
    if (occPlayers[num].frame == cg.clientFrame + 1) {
        return occPlayers[num].hidden;
    }

    // the box the server gave it (crouched players are lower)
    VectorSet(mins, -15, -15, -24);
    VectorSet(maxs, 15, 15, 32);
    if (cent->currentState.solid && cent->currentState.solid != SOLID_BMODEL) {
        int s = cent->currentState.solid;
        int x = s & 255, zd = (s >> 8) & 255, zu = ((s >> 16) & 255) - 32;

        mins[0] = mins[1] = -x;
        maxs[0] = maxs[1] = x;
        mins[2] = -zd;
        maxs[2] = zu;
    }
    VectorCopy(cent->lerpOrigin, base);
    half = maxs[0] + 2.0f; // a little outside: on the edge, call it seen
    zmid = 0.5f * (mins[2] + maxs[2]);

    // across the line of sight, level
    VectorSubtract(base, occEye, dir);
    dir[2] = 0.0f;
    if (VectorNormalize(dir) < 1.0f) {
        VectorSet(dir, 1, 0, 0);
    }
    VectorSet(side, -dir[1], dir[0], 0.0f);

    for (i = 0; i < 7; i++) {
        VectorCopy(base, pt);
        switch (i) {
            case 0: pt[2] += maxs[2] - 2.0f; break;                          // head
            case 1: pt[2] += zmid; break;                                     // middle
            case 2: pt[2] += mins[2] + 2.0f; break;                           // feet
            case 3: VectorMA(pt, half, side, pt); pt[2] += zmid; break;       // sides
            case 4: VectorMA(pt, -half, side, pt); pt[2] += zmid; break;
            case 5: VectorMA(pt, half, side, pt); pt[2] += maxs[2] - 2.0f; break;
            default: VectorMA(pt, -half, side, pt); pt[2] += maxs[2] - 2.0f; break;
        }
        if (CG_OccludedLineClear(pt, 0.0f)) {
            break;
        }
    }
    occPlayers[num].frame = cg.clientFrame + 1; // + 1: 0 is never tested
    occPlayers[num].hidden = (qboolean)(i == 7);
    return (qboolean)(i == 7);
}

/*
Whether a dynamic light at this origin is left out: cg_occludedFx culls here
and the viewer has no line of sight to it.  For lights of shots, explosions,
beams and players, not for the map's own (lava).
*/
qboolean CG_LightOccluded(const vec3_t origin) {
    CG_OccludedFxFrame();
    if (!occActive) {
        return qfalse;
    }
    if (DistanceSquared(origin, occEye) < OCC_LIGHT_NEAR * OCC_LIGHT_NEAR) {
        return qfalse; // the viewer's own gun, even pressed into a wall
    }
    return (qboolean)!CG_OccludedLineClear(origin, OCC_LIGHT_SLACK);
}

/*
Whether any model at this point is left without shadows (a missile): as a
light, but with no slack.
*/
qboolean CG_PointOccluded(const vec3_t origin) {
    CG_OccludedFxFrame();
    if (!occActive) {
        return qfalse;
    }
    return (qboolean)!CG_OccludedLineClear(origin, 0.0f);
}
