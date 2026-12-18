// SPDX-License-Identifier: GPL-2.0-or-later
// Private to cg_syscalls.c. Retain only the flat part of the gameplay HUD.
// Render calls always go through on the recording frame, even on overflow.
typedef struct {
    int kind;
    union {
        struct { vec4_t value; int reset; } color;
        struct { float x, y, w, h, s1, t1, s2, t2; qhandle_t shader; } pic;
        struct { int x, y, font, limit, flags; float scale, clip; int clipped; char text[160]; } label;
    } data;
} ppDraw_t;
typedef struct {
    int snapshot, player, weapon, ammo, health, armor, flags, scoreA, scoreB;
    int font, width, height, load;
} ppHudKey_t;
static struct {
    ppHudKey_t key;
    int recording, count, stamp;
    ppDraw_t ops[768];
} ppHud;

void CG_PPResetHud(void) {
    ppHud.count = ppHud.recording = 0;
}

static ppDraw_t *PP_DrawOp(int kind) {
    ppDraw_t *op;
    if (ppHud.count >= ARRAY_LEN(ppHud.ops)) {
        CG_PPResetHud();
        return NULL;
    }
    op = &ppHud.ops[ppHud.count++];
    op->kind = kind;
    return op;
}

static void PP_Replay(const ppDraw_t *op) {
    float clip;
    switch (op->kind) {
    case CG_R_SETCOLOR:
        trap_R_SetColor(op->data.color.reset ? NULL : op->data.color.value);
        break;
    case CG_R_DRAWSTRETCHPIC:
        trap_R_DrawStretchPic(op->data.pic.x, op->data.pic.y, op->data.pic.w, op->data.pic.h,
            op->data.pic.s1, op->data.pic.t1, op->data.pic.s2, op->data.pic.t2, op->data.pic.shader);
        break;
    case CG_R_FONT_DRAWSTRING:
        clip = op->data.label.clip;
        trap_R_Font_DrawString(op->data.label.x, op->data.label.y, op->data.label.text, op->data.label.font,
            op->data.label.scale, op->data.label.limit, op->data.label.clipped ? &clip : NULL, op->data.label.flags);
        break;
    }
}

qboolean CG_PPReplayHud(void) {
    const playerState_t *ps = &cg.predictedPlayerState;
    ppHudKey_t key;
    int i;
    if (!pp_hudCache.integer || !cg.snap || cg.showScores || cg.scoreBoardShowing || cg.seeking ||
        CG_HudEdit_Active() || CG_SplitActive() || trap_Key_GetCatcher() || cg.demoPlayback ||
        ps->pm_type != PM_NORMAL || ps->weapon < 0 || ps->weapon >= MAX_WEAPONS) {
        CG_PPResetHud();
        return qfalse;
    }
    memset(&key, 0, sizeof(key));
    key.snapshot = cg.snap->serverTime;
    key.player = ps->clientNum;
    key.weapon = ps->weapon;
    key.ammo = ps->ammo[ps->weapon];
    key.health = ps->stats[STAT_HEALTH];
    key.armor = ps->stats[STAT_ARMOR];
    key.flags = ps->eFlags;
    key.scoreA = cgs.scores1;
    key.scoreB = cgs.scores2;
    key.font = pp_font.modificationCount;
    key.width = cgs.glconfig.vidWidth;
    key.height = cgs.glconfig.vidHeight;
    key.load = cg_hudLoadCount;
    if (ppHud.count && !ppHud.recording && (unsigned)cg.time - (unsigned)ppHud.stamp < 4 &&
        !memcmp(&ppHud.key, &key, sizeof(key))) {
        for (i = 0; i < ppHud.count; ++i) PP_Replay(&ppHud.ops[i]);
        return qtrue;
    }
    ppHud.key = key;
    ppHud.stamp = cg.time;
    ppHud.count = 0;
    ppHud.recording = 1;
    return qfalse;
}

void CG_PPFinishHud(void) {
    ppHud.recording = 0;
}
