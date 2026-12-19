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
#include "cg_local.h"

static void CG_ResetEntity(centity_t* cent) {
    if (cent->snapShotTime < cg.time - EVENT_VALID_MSEC) {
        cent->previousEvent = 0;
    }

    cent->trailTime = cg.snap->serverTime;
    cent->leadTrTime = cent->currentState.pos.trTime;

    VectorCopy(cent->currentState.origin, cent->lerpOrigin);
    VectorCopy(cent->currentState.angles, cent->lerpAngles);
    if (cent->currentState.eType == ET_PLAYER) {
        CG_ResetPlayerEntity(cent);
    }
}

static void CG_TransitionEntity(centity_t* cent) {
    int i;

    cent->stuckAxes = 0;
    if (cent->interpolate && cent->nextState.number < MAX_CLIENTS && cg.snap->serverTime > cent->snapShotTime) {
        float dt = (cg.snap->serverTime - cent->snapShotTime) * 0.001f;

        for (i = 0; i < 3; i++) {
            float expected = cent->currentState.pos.trDelta[i] * dt;
            float moved = cent->nextState.pos.trBase[i] - cent->currentState.pos.trBase[i];

            if (expected * expected > 4.0f && moved * expected < 0.25f * expected * expected) {
                cent->stuckAxes |= 1 << i;
            }
        }
    }

    cent->currentState = cent->nextState;
    cent->currentValid = qtrue;

    if (!cent->interpolate) {
        CG_ResetEntity(cent);
    }

    cent->interpolate = qfalse;

    CG_CheckEvents(cent);
}

void CG_DemoRewind(int snapshotNum, int serverCommandSequence) {
    int clientNum = cg.clientNum;
    qboolean showJoinMenu = cg.showJoinMenu;
    int i;

    memset(&cg, 0, sizeof(cg));
    memset(cg_entities, 0, sizeof(cg_entities));
    cg.clientNum = clientNum;
    cg.race.nextCheckpointEnt = -1;
    cg.race.nextNextCheckpointEnt = -1;
    cg.autoFollowClient = -1;
    CG_ClearChat();
    cg.speedBarColor1[0] = 0.0f; cg.speedBarColor1[1] = 1.0f;
    cg.speedBarColor1[2] = 0.0f; cg.speedBarColor1[3] = 1.0f;
    cg.speedBarColor2[0] = 1.0f; cg.speedBarColor2[1] = 1.0f;
    cg.speedBarColor2[2] = 0.0f; cg.speedBarColor2[3] = 1.0f;
    cg.weaponSelect = WP_MACHINEGUN;
    cg.showJoinMenu = showJoinMenu;

    CG_InitLocalEntities();
    CG_ClearRailStyles();
    CG_RailTrailTestClear();
    CG_InitMarkPolys();
    CG_PlasmaClear();
    CG_ClearParticles();
    CG_InitTeamChat();
    trap_S_ClearLoopingSounds(qtrue);

    trap_GetGameState(&cgs.gameState);
    CG_ParseServerinfo();
    CG_SetConfigValues();
    for (i = 0; i < MAX_CLIENTS; i++) {
        // what the scores commands set comes again with them (the client
        // hands them back after a rewind), not from where the demo was
        cgs.clientinfo[i].score = 0;
        cgs.clientinfo[i].powerups = 0;
        CG_NewClientInfo(i);
    }
    CG_BuildSpectatorString();
    CG_ShaderStateChanged();
    CG_StartMusic();

    cg.latestSnapshotNum = snapshotNum;
    cgs.processedSnapshotNum = snapshotNum - 1;
    cgs.serverCommandSequence = serverCommandSequence;
}

/*
A fast demo seek (cl_demoFastSeek) read the demo up to serverTime without
drawing a frame: take the snapshots and the server commands up to there, so
teams, scores and config strings stay current, with every event left out (no
sound, mark or effect from minutes ago) and no frame time piled up for the
effects that run per frame.
*/
void CG_DemoSeekStep(int serverTime) {
    cg.demoPlayback = qtrue;
    cg.seeking = qtrue;
    cg.seekStep = qtrue;
    cg.time = serverTime;
    CG_ProcessSnapshots();
    cg.oldTime = cg.time;
    cg.seekStep = qfalse;
}

void CG_SetInitialSnapshot(snapshot_t* snap) {
    int i;
    centity_t* cent;
    entityState_t* state;

    cg.snap = snap;

    BG_PlayerStateToEntityState(&snap->ps, &cg_entities[snap->ps.clientNum].currentState, qfalse);

    CG_BuildSolidList();

    CG_ExecuteNewServerCommands(snap->serverCommandSequence);

    CG_Respawn();

    for (i = 0; i < cg.snap->numEntities; i++) {
        state = &cg.snap->entities[i];
        cent = &cg_entities[state->number];

        memcpy(&cent->currentState, state, sizeof(entityState_t));
        cent->interpolate = qfalse;
        cent->currentValid = qtrue;

        CG_ResetEntity(cent);

        CG_CheckEvents(cent);
    }
}

static void CG_TransitionSnapshot(void) {
    centity_t* cent;
    snapshot_t* oldFrame;
    int i;

    if (!cg.snap) {
        CG_Error("CG_TransitionSnapshot: NULL cg.snap");
    }
    if (!cg.nextSnap) {
        CG_Error("CG_TransitionSnapshot: NULL cg.nextSnap");
    }

    CG_ExecuteNewServerCommands(cg.nextSnap->serverCommandSequence);

    if (cg.mapRestart) {
    }

    for (i = 0; i < cg.snap->numEntities; i++) {
        cent = &cg_entities[cg.snap->entities[i].number];
        cent->currentValid = qfalse;
    }

    oldFrame = cg.snap;
    cg.snap = cg.nextSnap;

    BG_PlayerStateToEntityState(&cg.snap->ps, &cg_entities[cg.snap->ps.clientNum].currentState, qfalse);
    cg_entities[cg.snap->ps.clientNum].interpolate = qfalse;

    for (i = 0; i < cg.snap->numEntities; i++) {
        cent = &cg_entities[cg.snap->entities[i].number];
        CG_TransitionEntity(cent);

        if ((cent->currentState.eType == ET_MISSILE || cent->currentState.eType == ET_GRAPPLE) &&
            cent->currentState.weapon == WP_GRAPPLING_HOOK &&
            cent->currentState.otherEntityNum >= 0 && cent->currentState.otherEntityNum < MAX_CLIENTS) {
            cg.hookEntities[cent->currentState.otherEntityNum] = cent;
        }

        cent->snapShotTime = cg.snap->serverTime;
    }

    cg.nextSnap = NULL;

    if (oldFrame) {
        playerState_t *ops, *ps;

        ops = &oldFrame->ps;
        ps = &cg.snap->ps;
        if ((ps->eFlags ^ ops->eFlags) & EF_TELEPORT_BIT) {
            cg.thisFrameTeleport = qtrue;
        }

        if (cg.demoPlayback || (cg.snap->ps.pm_flags & PMF_FOLLOW) || cg_nopredict.integer) {
            CG_TransitionPlayerState(ps, ops);
        }
    }

    if (cg.reloadOtherClients == qtrue) {
        cg.reloadOtherClients = qfalse;
        CG_ReloadOtherClients();
        CG_LoadDeferredPlayers();
    }

    CG_DemoLogSnapshot();
}

static void CG_SetNextSnap(snapshot_t* snap) {
    int num;
    entityState_t* es;
    centity_t* cent;

    cg.nextSnap = snap;

    BG_PlayerStateToEntityState(&snap->ps, &cg_entities[snap->ps.clientNum].nextState, qfalse);
    cg_entities[cg.snap->ps.clientNum].interpolate = qtrue;

    for (num = 0; num < snap->numEntities; num++) {
        es = &snap->entities[num];
        cent = &cg_entities[es->number];

        memcpy(&cent->nextState, es, sizeof(entityState_t));

        if (!cent->currentValid || ((cent->currentState.eFlags ^ es->eFlags) & EF_TELEPORT_BIT)) {
            cent->interpolate = qfalse;
        } else {
            cent->interpolate = qtrue;
        }
    }

    if (cg.snap && ((snap->ps.eFlags ^ cg.snap->ps.eFlags) & EF_TELEPORT_BIT)) {
        cg.nextFrameTeleport = qtrue;
    } else {
        cg.nextFrameTeleport = qfalse;
    }

    if (cg.nextSnap->ps.clientNum != cg.snap->ps.clientNum) {
        cg.nextFrameTeleport = qtrue;
    }

    if ((cg.nextSnap->snapFlags ^ cg.snap->snapFlags) & SNAPFLAG_SERVERCOUNT) {
        cg.nextFrameTeleport = qtrue;
    }

    CG_BuildSolidList();
}

static snapshot_t* CG_ReadNextSnapshot(void) {
    qboolean r;
    snapshot_t* dest;

    if (cg.latestSnapshotNum > cgs.processedSnapshotNum + 1000 && !cg.demoPlayback) {
        CG_Printf("WARNING: CG_ReadNextSnapshot: way out of range, %i > %i\n",
                  cg.latestSnapshotNum, cgs.processedSnapshotNum);
    }

    while (cgs.processedSnapshotNum < cg.latestSnapshotNum) {
        if (cg.snap == &cg.activeSnapshots[0]) {
            dest = &cg.activeSnapshots[1];
        } else {
            dest = &cg.activeSnapshots[0];
        }

        cgs.processedSnapshotNum++;
        r = trap_GetSnapshot(cgs.processedSnapshotNum, dest);

        if (cg.snap && r && dest->serverTime == cg.snap->serverTime) {
        }

        if (r) {
            CG_AddLagometerSnapshotInfo(dest);
            return dest;
        }

        CG_AddLagometerSnapshotInfo(NULL);

    }

    return NULL;
}

void CG_ProcessSnapshots(void) {
    snapshot_t* snap;
    int n;

    trap_GetCurrentSnapshotNumber(&n, &cg.latestSnapshotTime);
    if (n != cg.latestSnapshotNum) {
        if (n < cg.latestSnapshotNum) {
            CG_Error("CG_ProcessSnapshots: n < cg.latestSnapshotNum");
        }
        cg.latestSnapshotNum = n;
    }

    while (!cg.snap) {
        snap = CG_ReadNextSnapshot();
        if (!snap) {
            return;
        }

        if (!(snap->snapFlags & SNAPFLAG_NOT_ACTIVE)) {
            CG_SetInitialSnapshot(snap);
        }
    }

    do {
        if (!cg.nextSnap) {
            snap = CG_ReadNextSnapshot();

            if (!snap) {
                break;
            }

            CG_SetNextSnap(snap);

            if (cg.nextSnap->serverTime < cg.snap->serverTime) {
                CG_Error("CG_ProcessSnapshots: Server time went backwards");
            }
        }

        if (cg.time >= cg.snap->serverTime && cg.time < cg.nextSnap->serverTime) {
            break;
        }

        CG_TransitionSnapshot();
    } while (1);

    if (cg.snap == NULL) {
        CG_Error("CG_ProcessSnapshots: cg.snap == NULL");
    }
    if (cg.time < cg.snap->serverTime) {
        cg.time = cg.snap->serverTime;
    }
    if (cg.nextSnap != NULL && cg.nextSnap->serverTime <= cg.time) {
        CG_Error("CG_ProcessSnapshots: cg.nextSnap->serverTime <= cg.time");
    }
}

static void QDECL CG_StateWrite(fileHandle_t f, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

static void QDECL CG_StateWrite(fileHandle_t f, const char* fmt, ...) {
    va_list argptr;
    char text[2048];

    va_start(argptr, fmt);
    Q_vsnprintf(text, sizeof(text), fmt, argptr);
    va_end(argptr);
    trap_FS_Write(text, strlen(text), f);
}

// a struct of ints and floats as hex words, exact to the bit
static void CG_StateWords(fileHandle_t f, const char* label, const void* data, int size) {
    const int* w = (const int*)data;
    int i;

    CG_StateWrite(f, "%s", label);
    for (i = 0; i < size / (int)sizeof(int); i++) {
        CG_StateWrite(f, " %x", (unsigned)w[i]);
    }
    CG_StateWrite(f, "\n");
}

/*
demostate <file>: the game state the cgame shows now, as text, to prove that a
seek lands on the same state as playing the demo straight to the same time
(config strings, players and their teams, models and colours, scores, the
player state and every entity of the snapshot).
*/
void CG_DemoState_f(void) {
    fileHandle_t f;
    clientInfo_t* ci;
    entityState_t* es;
    int i;

    if (trap_Argc() < 2 || !cg.snap) {
        CG_Printf("usage: demostate <file> (with a snapshot)\n");
        return;
    }
    trap_FS_FOpenFile(CG_Argv(1), &f, FS_WRITE);
    if (!f) {
        CG_Printf("demostate: cannot write %s\n", CG_Argv(1));
        return;
    }
    CG_StateWrite(f, "time %d snap %d flags %d entities %d commands %d\n", cg.time, cg.snap->serverTime,
                  cg.snap->snapFlags, cg.snap->numEntities, cgs.serverCommandSequence);
    for (i = 0; i < MAX_CONFIGSTRINGS; i++) {
        if (CG_ConfigString(i)[0]) {
            CG_StateWrite(f, "cs %d %s\n", i, CG_ConfigString(i));
        }
    }
    CG_StateWrite(f, "game type %d scores %d %d start %d warmup %d round %d intermission %d\n", cgs.gametype,
                  cgs.scores1, cgs.scores2, cgs.levelStartTime, cg.warmup, cgs.roundStarted, cg.intermissionStarted);
    for (i = 0; i < MAX_CLIENTS; i++) {
        ci = &cgs.clientinfo[i];
        if (!ci->infoValid) {
            continue;
        }
        CG_StateWrite(f, "client %d \"%s\" team %d model %s/%s head %s/%s colors %d %d handicap %d wl %d %d ready %d "
                      "enemy colors %d teammate %d score %d location %d health %d armor %d weapon %d powerups %d\n",
                      i, ci->name, ci->team, ci->modelName, ci->skinName, ci->headModelName, ci->headSkinName,
                      ci->color1Index, ci->color2Index, ci->handicap, ci->wins, ci->losses, ci->ready,
                      CG_PlayerUsesEnemyColors(i),
                      CG_ShouldForceTeamSkin(cgs.clientinfo[cg.predictedPlayerState.clientNum].team, ci->team),
                      ci->score, ci->location, ci->health, ci->armor, ci->curWeapon, ci->powerups);
    }
    CG_StateWrite(f, "scores %d team %d %d\n", cg.numScores, cg.teamScores[0], cg.teamScores[1]);
    for (i = 0; i < cg.numScores && i < MAX_CLIENTS; i++) {
        CG_StateWords(f, va("score %d", i), &cg.scores[i], sizeof(cg.scores[i]));
    }
    CG_StateWords(f, "ps", &cg.snap->ps, sizeof(cg.snap->ps));
    CG_StateWords(f, "predicted", &cg.predictedPlayerState, sizeof(cg.predictedPlayerState));
    for (i = 0; i < cg.snap->numEntities; i++) {
        es = &cg.snap->entities[i];
        // an event entity's centity is rewritten when its event plays
        CG_StateWords(f, va("entity %d", es->number),
                      es->eType >= ET_EVENTS ? es : &cg_entities[es->number].currentState, sizeof(*es));
    }
    trap_FS_FCloseFile(f);
    CG_Printf("demostate: wrote %s\n", CG_Argv(1));
}
