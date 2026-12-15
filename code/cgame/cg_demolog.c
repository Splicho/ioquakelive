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

// Tooling: a machine readable log of what a demo contains.
//
// With cg_demoLog 1 during demo playback, every snapshot and every event of
// interest is printed to the console as one "DEMOLOG {json}" line, so a
// script can play a demo with timedemo and index it: player positions and
// view angles, shots, missiles from launch to impact, kills and medals.
// Times are demo positions in milliseconds, the same as seekdemo uses.

#include "cg_local.h"

static qboolean CG_DemoLogOn(void) {
    return cg.demoPlayback && trap_Cvar_VariableValue("cg_demoLog") != 0.0f;
}

static int CG_DemoLogPos(void) {
    return (int)trap_Cvar_VariableValue("cl_demoPos");
}

// Distance from a point down to the floor below it, capped at 4096.
static float CG_DemoLogHeight(const vec3_t origin) {
    vec3_t end, mins = {-15, -15, 0}, maxs = {15, 15, 2};
    trace_t tr;

    VectorCopy(origin, end);
    end[2] -= 4096;
    CG_Trace(&tr, origin, mins, maxs, end, -1, MASK_PLAYERSOLID);
    return origin[2] - tr.endpos[2];
}

void CG_DemoLogSnapshot(void) {
    playerState_t* ps;
    int i;

    static int lastClients = -100000;

    if (!CG_DemoLogOn() || !cg.snap) {
        return;
    }
    ps = &cg.snap->ps;

    if (cg.snap->serverTime < lastClients || cg.snap->serverTime - lastClients >= 5000) {
        lastClients = cg.snap->serverTime;
        CG_DemoLogClients();
    }

    CG_Printf("DEMOLOG {\"e\":\"snap\",\"t\":%d,\"st\":%d,\"pov\":%d,\"o\":[%.0f,%.0f,%.0f],\"v\":[%.0f,%.0f,%.0f],"
              "\"a\":[%.1f,%.1f],\"w\":%d,\"hp\":%d,\"ar\":%d,\"gnd\":%d,\"team\":%d,"
              "\"imp\":%d,\"exc\":%d,\"gau\":%d,\"score\":%d}\n",
              CG_DemoLogPos(), cg.snap->serverTime, ps->clientNum, ps->origin[0], ps->origin[1], ps->origin[2],
              ps->velocity[0], ps->velocity[1], ps->velocity[2], ps->viewangles[PITCH], ps->viewangles[YAW], ps->weapon,
              ps->stats[STAT_HEALTH], ps->stats[STAT_ARMOR], ps->groundEntityNum != ENTITYNUM_NONE,
              ps->persistant[PERS_TEAM], ps->persistant[PERS_IMPRESSIVE_COUNT], ps->persistant[PERS_EXCELLENT_COUNT],
              ps->persistant[PERS_GAUNTLET_FRAG_COUNT], ps->persistant[PERS_SCORE]);

    for (i = 0; i < cg.snap->numEntities; i++) {
        entityState_t* es = &cg.snap->entities[i];
        centity_t* cent = &cg_entities[es->number];

        if (es->eType == ET_PLAYER && es->number < MAX_CLIENTS) {
            CG_Printf("DEMOLOG {\"e\":\"pl\",\"t\":%d,\"c\":%d,\"o\":[%.0f,%.0f,%.0f],\"a\":[%.1f,%.1f],\"gnd\":%d,"
                      "\"dead\":%d,\"w\":%d}\n",
                      CG_DemoLogPos(), es->number, es->pos.trBase[0], es->pos.trBase[1], es->pos.trBase[2],
                      es->apos.trBase[PITCH], es->apos.trBase[YAW], es->groundEntityNum != ENTITYNUM_NONE,
                      (es->eFlags & EF_DEAD) != 0, es->weapon);
        } else if (es->eType == ET_MISSILE && !cent->demoLogged) {
            // First snapshot this missile is in: where and when it was launched.
            cent->demoLogged = qtrue;
            CG_Printf("DEMOLOG {\"e\":\"missile\",\"t\":%d,\"n\":%d,\"w\":%d,\"o\":[%.0f,%.0f,%.0f],"
                      "\"d\":[%.0f,%.0f,%.0f],\"tt\":%d}\n",
                      CG_DemoLogPos(), es->number, es->weapon, es->pos.trBase[0], es->pos.trBase[1], es->pos.trBase[2],
                      es->pos.trDelta[0], es->pos.trDelta[1], es->pos.trDelta[2], es->pos.trTime);
        }
    }

    // Entities that left the snapshot may be reused by a new missile later.
    for (i = 0; i < MAX_GENTITIES; i++) {
        if (cg_entities[i].demoLogged && !cg_entities[i].currentValid) {
            cg_entities[i].demoLogged = qfalse;
        }
    }
}

void CG_DemoLogEvent(centity_t* cent, int event, const vec3_t position) {
    entityState_t* es = &cent->currentState;

    if (!CG_DemoLogOn()) {
        return;
    }

    switch (event) {
        case EV_FIRE_WEAPON:
            CG_Printf("DEMOLOG {\"e\":\"fire\",\"t\":%d,\"c\":%d,\"w\":%d,\"o\":[%.0f,%.0f,%.0f]}\n", CG_DemoLogPos(),
                      es->number < MAX_CLIENTS ? es->number : es->clientNum, es->weapon, cent->lerpOrigin[0],
                      cent->lerpOrigin[1], cent->lerpOrigin[2]);
            break;

        case EV_MISSILE_HIT: {
            int target = es->otherEntityNum;
            float height = -1, air = -1;

            if (target >= 0 && target < MAX_CLIENTS) {
                vec3_t org;

                if (target == cg.snap->ps.clientNum) {
                    VectorCopy(cg.snap->ps.origin, org);
                    air = cg.snap->ps.groundEntityNum == ENTITYNUM_NONE;
                } else {
                    VectorCopy(cg_entities[target].lerpOrigin, org);
                    air = cg_entities[target].currentState.groundEntityNum == ENTITYNUM_NONE;
                }
                height = CG_DemoLogHeight(org);
            }
            CG_Printf("DEMOLOG {\"e\":\"hit\",\"t\":%d,\"n\":%d,\"w\":%d,\"target\":%d,\"o\":[%.0f,%.0f,%.0f],"
                      "\"air\":%.0f,\"height\":%.0f}\n",
                      CG_DemoLogPos(), es->number, es->weapon, target, position[0], position[1], position[2], air,
                      height);
        } break;

        case EV_MISSILE_MISS:
        case EV_MISSILE_MISS_METAL:
        case EV_MISSILE_MISS_DMGTHROUGH:
            CG_Printf("DEMOLOG {\"e\":\"miss\",\"t\":%d,\"n\":%d,\"w\":%d,\"o\":[%.0f,%.0f,%.0f]}\n", CG_DemoLogPos(),
                      es->number, es->weapon, position[0], position[1], position[2]);
            break;

        case EV_RAILTRAIL:
            CG_Printf("DEMOLOG {\"e\":\"rail\",\"t\":%d,\"c\":%d,\"from\":[%.0f,%.0f,%.0f],\"to\":[%.0f,%.0f,%.0f]}\n",
                      CG_DemoLogPos(), es->clientNum, es->origin2[0], es->origin2[1], es->origin2[2], es->pos.trBase[0],
                      es->pos.trBase[1], es->pos.trBase[2]);
            break;

        case EV_AWARD:
            CG_Printf("DEMOLOG {\"e\":\"award\",\"t\":%d,\"c\":%d,\"type\":%d,\"count\":%d}\n", CG_DemoLogPos(),
                      es->clientNum, es->generic1, es->modelindex2);
            break;

        case EV_OBITUARY: {
            int target = es->otherEntityNum, attacker = es->otherEntityNum2;
            vec3_t org;
            float air;

            if (target < 0 || target >= MAX_CLIENTS) {
                break;
            }
            if (target == cg.snap->ps.clientNum) {
                VectorCopy(cg.snap->ps.origin, org);
                air = cg.snap->ps.groundEntityNum == ENTITYNUM_NONE;
            } else {
                VectorCopy(cg_entities[target].lerpOrigin, org);
                air = cg_entities[target].currentState.groundEntityNum == ENTITYNUM_NONE;
            }
            CG_Printf("DEMOLOG {\"e\":\"kill\",\"t\":%d,\"target\":%d,\"attacker\":%d,\"mod\":%d,\"pov\":%d,"
                      "\"o\":[%.0f,%.0f,%.0f],\"air\":%.0f,\"height\":%.0f}\n",
                      CG_DemoLogPos(), target, attacker, es->eventParm, cg.snap->ps.clientNum, org[0], org[1], org[2],
                      air, CG_DemoLogHeight(org));
        } break;

        default:
            break;
    }
}

// Names and teams, so the index can show who is who.
void CG_DemoLogClients(void) {
    int i;

    if (!CG_DemoLogOn()) {
        return;
    }
    for (i = 0; i < MAX_CLIENTS; i++) {
        clientInfo_t* ci = &cgs.clientinfo[i];
        char name[64];
        int j, k = 0;

        if (!ci->infoValid) {
            continue;
        }
        // Keep the name JSON safe: drop colour codes, quotes and backslashes.
        for (j = 0; ci->name[j] && k < (int)sizeof(name) - 1; j++) {
            if (ci->name[j] == '^' && ci->name[j + 1]) {
                j++;
                continue;
            }
            if (ci->name[j] == '"' || ci->name[j] == '\\' || (unsigned char)ci->name[j] < 32) {
                continue;
            }
            name[k++] = ci->name[j];
        }
        name[k] = '\0';
        CG_Printf("DEMOLOG {\"e\":\"client\",\"t\":%d,\"c\":%d,\"name\":\"%s\",\"team\":%d}\n", CG_DemoLogPos(), i,
                  name, ci->team);
    }
}
