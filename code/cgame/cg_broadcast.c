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

// Local program output. The primary view, listener and simulation are always
// the game's. The other view reuses this frame's split scene and area mask.
#include "cg_local.h"
#include "../../ui/menudef.h"

typedef enum { BC_MAIN, BC_SPLIT, BC_PIP, BC_AUX } bcLayout_t;
typedef enum { BC_IDLE, BC_CUT, BC_EXPAND, BC_COVER, BC_REVEAL, BC_MOVE } bcTransition_t;
typedef struct {
    bcLayout_t layout;
    int client;
    uint64_t steamId;
} bcShot_t;

#define BC_WIPE_HALF 224
#define BC_EXPAND_MS 320
#define BC_MOVE_MS 600

static struct {
    bcShot_t current, next;
    bcTransition_t transition;
    int start;
    vec3_t previous;
    qboolean moving;
    int mainClient, mainFlags, auxFlags;
    // Overlay geometry belongs to the last rendered frame only.
    int overlayFrame;
    refdef_t panel;
    float cover;
} bc;

static const char* const layouts[] = {"main", "split", "pip", "aux"};
static const char* const transitions[] = {"idle", "cut", "expand", "cover", "reveal", "move"};

static qboolean BC_Available(const bcShot_t* shot, vec3_t eye, vec3_t angles) {
    return shot->layout == BC_MAIN ||
           (CG_SplitPlayerView(shot->client, eye, angles) && cgs.clientinfo[shot->client].steamId == shot->steamId);
}

static void BC_Status(void) {
    vec3_t eye, angles;
    char candidates[MAX_CLIENTS * 4 + 1] = "";
    int i;

    for (i = 0; i < cgs.maxclients; i++) {
        if (CG_SplitPlayerView(i, eye, angles)) {
            Q_strcat(candidates, sizeof(candidates), va(" %d", i));
        }
    }
    CG_Printf("broadcast: time=%d main=%d layout=%s aux=%d transition=%s cover=%.2f available:%s\n",
              cg.time, cg.snap->ps.clientNum, layouts[bc.current.layout],
              bc.current.layout == BC_MAIN ? -1 : bc.current.client, transitions[bc.transition], bc.cover, candidates);
}

void CG_Broadcast_f(void) {
    char op[32];
    const char* arg;
    bcTransition_t transition = BC_CUT;
    bcShot_t shot = {BC_MAIN, -1, 0};

    trap_Argv(1, op, sizeof(op));
    if (!Q_stricmp(op, "off")) {
        memset(&bc, 0, sizeof(bc));
        return;
    }
    if (!CG_SplitLocalAllowed()) {
        CG_Printf("broadcast: requires a demo or spectator with legacy split off.\n");
        return;
    }
    if (!Q_stricmp(op, "status")) {
        BC_Status();
        return;
    }
    if (trap_Argc() != 3) {
        goto usage;
    }
    arg = CG_Argv(2);
    if (!Q_stricmp(op, "split")) {
        shot.layout = BC_SPLIT;
    } else if (!Q_stricmp(op, "pip")) {
        shot.layout = BC_PIP;
    } else {
        if (!Q_stricmp(op, "wipe")) {
            transition = BC_COVER;
        } else if (!Q_stricmp(op, "expand")) {
            transition = BC_EXPAND;
            if ((bc.current.layout != BC_SPLIT && bc.current.layout != BC_PIP) ||
                (Q_stricmp(arg, "main") && Q_stricmp(arg, "aux"))) {
                goto usage;
            }
        } else if (!Q_stricmp(op, "move")) {
            transition = BC_MOVE;
            if (!cg.demoPlayback || (bc.current.layout != BC_MAIN && bc.current.layout != BC_AUX)) {
                goto usage;
            }
        } else if (Q_stricmp(op, "cut")) {
            goto usage;
        }
        shot.layout = !Q_stricmp(arg, "main") ? BC_MAIN : BC_AUX;
    }
    if (shot.layout != BC_MAIN) {
        if (!Q_stricmp(arg, "aux") && bc.current.layout != BC_MAIN) {
            shot.client = bc.current.client;
            shot.steamId = bc.current.steamId;
        } else {
            if (!arg[0] || strlen(arg) > 2 || strspn(arg, "0123456789") != strlen(arg)) {
                goto usage;
            }
            shot.client = atoi(arg);
            if (shot.client >= MAX_CLIENTS || shot.client >= cgs.maxclients) {
                CG_Printf("broadcast: no coverage for client %d.\n", shot.client);
                return;
            }
            shot.steamId = cgs.clientinfo[shot.client].steamId;
        }
    }
    if (transition == BC_MOVE && shot.layout == bc.current.layout) {
        goto usage;
    }
    if (bc.transition != BC_IDLE && transition != BC_CUT) {
        CG_Printf("broadcast: transition in progress.\n");
        return;
    }
    if (transition == BC_MOVE) {
        int client = shot.layout == BC_MAIN ? bc.current.client : shot.client;
        bc.moving = qfalse;
        bc.mainClient = cg.snap->ps.clientNum;
        bc.mainFlags = cg.snap->ps.eFlags;
        bc.auxFlags = cg_entities[client].currentState.eFlags;
    }
    bc.next = shot;
    bc.transition = transition;
    bc.start = cg.time;
    return;

usage:
    CG_Printf("broadcast split|pip <client> | cut|wipe main|aux|<client> | expand main|aux | "
              "move main|<client> (demo, single view) | status | off\n");
}

qboolean CG_BroadcastBeginFrame(void) {
    if (bc.current.layout == BC_MAIN && bc.transition == BC_IDLE) {
        bc.overlayFrame = 0;
        return qfalse;
    }
    if (!CG_SplitLocalAllowed() || cg.seeking || cg.time < bc.start || cg.clientFrame <= bc.overlayFrame) {
        memset(&bc, 0, sizeof(bc));
        return qfalse;
    }
    return qtrue;
}

// Commit only on a rendered frame, after this frame's entities were
// evaluated. Even if a slow frame skips the midpoint, draw one opaque frame.
static void BC_Advance(int elapsed) {
    vec3_t eye, angles;

    bc.cover = 0;
    if (bc.transition == BC_IDLE) {
        return;
    }
    if (bc.transition == BC_REVEAL) {
        bc.cover = 1.0f - CG_DirectorSmooth((float)elapsed / BC_WIPE_HALF);
        if (elapsed >= BC_WIPE_HALF) {
            bc.transition = BC_IDLE;
        }
        return;
    }
    if (!BC_Available(&bc.next, eye, angles)) {
        CG_Printf("broadcast: no coverage for client %d, keeping current shot.\n", bc.next.client);
        bc.transition = BC_IDLE;
        return;
    }
    if (bc.transition == BC_COVER) {
        bc.cover = CG_DirectorSmooth((float)elapsed / BC_WIPE_HALF);
        if (elapsed < BC_WIPE_HALF) {
            return;
        }
        bc.start = cg.time;
        bc.transition = BC_REVEAL;
    } else if (bc.transition == BC_MOVE || (bc.transition == BC_EXPAND && elapsed < BC_EXPAND_MS)) {
        return;
    } else {
        bc.transition = BC_IDLE;
    }
    bc.current = bc.next;
}

static qboolean BC_Move(int elapsed) {
    refdef_t view = cg.refdef;
    vec3_t eye, angles;
    qboolean returning = bc.next.layout == BC_MAIN;
    const bcShot_t* aux = returning ? &bc.current : &bc.next;
    float f = (float)elapsed / BC_MOVE_MS;

    if (!BC_Available(aux, eye, angles)) {
        bc.transition = BC_IDLE;
        return qfalse;
    }
    if (!bc.moving) {
        bc.moving = qtrue;
        VectorCopy((returning ? eye : view.vieworg), bc.previous);
    }
    if (bc.mainClient != cg.snap->ps.clientNum || ((bc.mainFlags ^ cg.snap->ps.eFlags) & EF_TELEPORT_BIT) ||
        ((bc.auxFlags ^ cg_entities[aux->client].currentState.eFlags) & EF_TELEPORT_BIT) ||
        !CG_DirectorBlendView(&view, eye, angles, returning ? 1 - f : f, bc.previous)) {
        CG_Printf("broadcast: camera path blocked, keeping current shot.\n");
        bc.transition = BC_IDLE;
        return qfalse;
    }
    VectorCopy(view.vieworg, bc.previous);
    if (elapsed >= BC_MOVE_MS) {
        bc.current = bc.next;
        bc.transition = BC_IDLE;
        return qfalse;
    }
    CG_SplitReplay(aux->client);
    trap_R_RenderScene(&view);
    return qtrue;
}

qboolean CG_BroadcastRender(void) {
    const refdef_t* full = &cg.refdef;
    refdef_t primary = *full, aux = *full;
    vec3_t eye, angles;
    int elapsed = cg.time - bc.start;
    float f = 0;
    int x, y, w, h;

    bc.overlayFrame = cg.clientFrame;
    BC_Advance(elapsed);
    if (bc.transition == BC_MOVE && BC_Move(elapsed)) {
        return qtrue;
    }
    if (bc.current.layout == BC_MAIN) {
        return qfalse;
    }
    if (!BC_Available(&bc.current, eye, angles)) {
        CG_Printf("broadcast: lost client %d, returning to main.\n", bc.current.client);
        memset(&bc, 0, sizeof(bc));
        return qfalse;
    }
    VectorCopy(eye, aux.vieworg);
    AnglesToAxis(angles, aux.viewaxis);

    if (bc.transition == BC_EXPAND) {
        f = CG_DirectorSmooth((float)elapsed / BC_EXPAND_MS);
    }
    if (bc.current.layout == BC_SPLIT) {
        int half = full->width / 2;
        int edge = bc.next.layout == BC_MAIN ? full->width : 0;
        int split = half + (int)((edge - half) * f);
        CG_SplitViewport(&primary, full->x, full->y, split, full->height);
        CG_SplitViewport(&aux, full->x + split, full->y, full->width - split, full->height);
    } else if (bc.current.layout == BC_PIP) {
        int margin = full->height / 40;
        float scale = bc.next.layout == BC_MAIN ? (1 - f) / 3 : (1 + 2 * f) / 3;
        w = MAX(1, (int)(full->width * scale));
        h = MAX(1, (int)(full->height * scale));
        x = full->x + full->width - w - (int)(margin * (1 - f));
        y = full->y + (int)(margin * (1 - f));
        CG_SplitViewport(&aux, x, y, w, h);
    }
    if (bc.current.layout != BC_AUX) {
        trap_R_RenderScene(&primary);
    }
    bc.panel = aux;
    CG_SplitReplay(bc.current.client);
    trap_R_RenderScene(&aux);
    return qtrue;
}

static const vec4_t ink = {0.034f, 0.058f, 0.11f, 1};
static const vec4_t accent = {0.16f, 0.9f, 0.82f, 1};

static void BC_Rect(float x, float y, float w, float h, const vec4_t color) {
    trap_R_SetColor(color);
    trap_R_DrawStretchPic(x, y, w, h, 0, 0, 0, 0, cgs.media.whiteShader);
    trap_R_SetColor(NULL);
}

static void BC_Label(int client, int x, int bottom, int width) {
    char name[MAX_QPATH];
    float scale = 0.20f;
    float w;

    Q_strncpyz(name, cgs.clientinfo[client].name, sizeof(name));
    Q_CleanStr(name);
    w = CG_DrawTextWidth(name, scale, 0, 1);
    if (!w || (w + 20) * cgs.screenXScale > width) {
        return;
    }
    CG_FillRect(x / cgs.screenXScale + 5, bottom / cgs.screenYScale - 23, w + 10, 17, ink);
    CG_FillRect(x / cgs.screenXScale + 5, bottom / cgs.screenYScale - 23, 1.5f, 17, accent);
    CG_DrawText(x / cgs.screenXScale + 11, bottom / cgs.screenYScale - 10, 1, scale, colorWhite, name, 0, 0,
                ITEM_TEXTSTYLE_NORMAL);
}

static void BC_WallClock(void) {
    const float scale = 0.13f;
    vec4_t color = {1, 1, 1, 0.58f};
    qtime_t now;
    char text[32];

    trap_RealTime(&now);
    Com_sprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d", now.tm_year + 1900,
                now.tm_mon + 1, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec);
    CG_SetWidescreen(WIDESCREEN_RIGHT);
    CG_DrawText(634 - CG_DrawTextWidth(text, scale, 0, 0), 474, 0, scale, color,
                text, 0, 0, ITEM_TEXTSTYLE_SHADOWED);
}

// Draw after the HUD, including with cg_draw2D 0. The whole canvas, even
// outside a reduced viewsize, must be opaque while the camera changes.
void CG_BroadcastOverlay(void) {
    int saved = cg_currentWidescreen;
    const refdef_t* panel = &bc.panel;
    int width = cgs.glconfig.vidWidth, height = cgs.glconfig.vidHeight;

    char caption[128] = {0};
    qboolean active = bc.overlayFrame && bc.overlayFrame == cg.clientFrame;

    if (cg.demoPlayback) {
        trap_Cvar_VariableStringBuffer("cg_broadcastCaption", caption, sizeof(caption));
        if (caption[0]) {
            float textWidth;
            CG_SetWidescreen(WIDESCREEN_CENTER);
            textWidth = CG_DrawTextWidth(caption, 0.30f, 0, 0);
            CG_FillRect(312 - textWidth / 2, 12, textWidth + 16, 25, ink);
            CG_DrawText(320 - textWidth / 2, 30, 0, 0.30f, colorWhite, caption, 0, 0, ITEM_TEXTSTYLE_NORMAL);
            CG_SetWidescreen(saved);
        }
    }

    if (!active) {
        if (caption[0]) {
            BC_WallClock();
            CG_SetWidescreen(saved);
        }
        return;
    }
    CG_SetWidescreen(WIDESCREEN_STRETCH);
    if (bc.transition != BC_MOVE && bc.current.layout != BC_MAIN) {
        if (bc.current.layout == BC_SPLIT) {
            BC_Rect(panel->x - 1, panel->y, 2, panel->height, ink);
        } else if (bc.current.layout == BC_PIP && panel->width > 8 && panel->height > 8) {
            CG_DrawRect(panel->x / cgs.screenXScale, panel->y / cgs.screenYScale, panel->width / cgs.screenXScale,
                        panel->height / cgs.screenYScale, 1, ink);
        }
        if (cg_draw2D.integer && bc.transition != BC_EXPAND && !cg.scoreBoardShowing && !cg.showJoinMenu) {
            if (bc.current.layout != BC_AUX) {
                BC_Label(cg.snap->ps.clientNum, cg.refdef.x, cg.refdef.y + cg.refdef.height,
                         bc.current.layout == BC_SPLIT ? panel->x - cg.refdef.x : cg.refdef.width);
            }
            BC_Label(bc.current.client, panel->x, panel->y + panel->height, panel->width);
        }
    }
    if (bc.cover > 0) {
        float w = width * bc.cover;
        float x = bc.transition == BC_REVEAL ? width - w : 0;
        float edge = MIN(w, height * 0.014f);
        BC_Rect(x, 0, w, height, ink);
        BC_Rect(x + (bc.transition == BC_REVEAL ? 0 : w - edge), 0, edge, height, accent);
        if (w >= height * 0.5f || bc.cover == 1.0f) {
            float center = (x + w * 0.5f) / cgs.screenXScale;
            float title = CG_DrawTextWidth("OPENQL", 0.80f, 0, 0);
            float badge = CG_DrawTextWidth("TV", 0.46f, 0, 1) + 10;
            float left = center - (title + badge + 5) * 0.5f;
            CG_DrawText(left, 240 + CG_DrawTextCapHeight(0.80f, 0) * 0.5f, 0, 0.80f, colorWhite,
                        "OPENQL", 0, 0, ITEM_TEXTSTYLE_NORMAL);
            CG_FillRect(left + title + 5, 224, badge, 32, accent);
            CG_DrawText(left + title + 10, 240 + CG_DrawTextCapHeight(0.46f, 1) * 0.5f, 1, 0.46f,
                        (float*)ink, "TV", 0, 0, ITEM_TEXTSTYLE_NORMAL);
        }
    }
    if (caption[0] || bc.current.layout != BC_MAIN || bc.transition != BC_IDLE) {
        BC_WallClock();
    }
    CG_SetWidescreen(saved);
}
