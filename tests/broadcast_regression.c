/*
 * Link the release cgame objects, as in fx_regression.c. From the repository root on Linux:
 * b=build/release-linux-x86_64/baseq3
 * cc -DARCH_STRING='"x86_64"' -DCGAME tests/broadcast_regression.c "$b"/cgame/{bg,cg}_*.o "$b"/ui/ui_{huddoc,shared}.o \
 *    "$b"/qcommon/q_{math,shared}.o -lm -o build/broadcast-test && build/broadcast-test
 */
#include "../code/cgame/cg_local.h"
#include "../code/client/keycodes.h"
#include <assert.h>

void dllEntry(intptr_t (QDECL *fn)(intptr_t, ...));

static snapshot_t snap;
static const char* args[3] = {"broadcast"};
static int count, opaque, blocked, initialized;
static refdef_t views[2];
static float alpha;
static int clockDrawn, logos, icons;
static qboolean showCaption;

static intptr_t QDECL MockSyscall(intptr_t call, ...) {
    va_list ap;
    intptr_t result = 0;
    va_start(ap, call);
    switch (call) {
    case CG_CVAR_SET:
        // Exactly one initial empty legacy publication, before the first command.
        assert(!initialized);
        assert(!strcmp(va_arg(ap, const char*), "cg_splitClient"));
        assert(!strcmp(va_arg(ap, const char*), ""));
        initialized = 1;
        break;
    case CG_CVAR_VARIABLESTRINGBUFFER: {
        assert(!strcmp(va_arg(ap, const char*), "cg_broadcastCaption"));
        char* dest = va_arg(ap, char*);
        Q_strncpyz(dest, showCaption ? "REPLAY" : "", va_arg(ap, int));
        break;
    }
    case CG_REAL_TIME: {
        qtime_t* now = va_arg(ap, qtime_t*);
        *now = (qtime_t){.tm_year = 126, .tm_mon = 11, .tm_mday = 15,
                         .tm_hour = 1, .tm_min = 0, .tm_sec = 23};
        break;
    }
    case CG_ARGC:
        result = args[2] ? 3 : 2;
        break;
    case CG_ARGV: {
        int n = va_arg(ap, int);
        char* dest = va_arg(ap, char*);
        Q_strncpyz(dest, args[n], va_arg(ap, int));
        break;
    }
    case CG_R_RENDERSCENE:
        assert(count < 2);
        views[count++] = *va_arg(ap, const refdef_t*);
        break;
    case CG_CM_BOXTRACE: {
        trace_t* trace = va_arg(ap, trace_t*);
        memset(trace, 0, sizeof(*trace));
        trace->fraction = blocked ? 0.5f : 1;
        break;
    }
    case CG_R_REGISTERSHADERNOMIP: {
        const char* name = va_arg(ap, const char*);
        assert(!strcmp(name, "gfx/openql/overtake.png") || !strcmp(name, "gfx/openql/overtake-icon.png"));
        result = !strcmp(name, "gfx/openql/overtake.png") ? 9772 : 9773;
        break;
    }
    case CG_R_DRAWSTRETCHPIC: {
        floatint_t w, h;
        va_arg(ap, int);
        va_arg(ap, int);
        w.i = va_arg(ap, int);
        h.i = va_arg(ap, int);
        for (int i = 0; i < 4; i++) va_arg(ap, int);
        int shader = va_arg(ap, int);
        if (shader == 9773) {
            assert(w.f == h.f && w.f > 0);
            icons++;
        }
        if (shader == 9772) {
            assert(w.f > 0 && h.f == w.f * (320.0f / 1024.0f));
            logos++;
        }
        if (w.f == 1920 && h.f == 1080 && alpha == 1) opaque++;
        break;
    }
    case CG_R_FONT_TEXTEXTENTS:
        va_arg(ap, const char*);
        for (int i = 0; i < 4; i++) va_arg(ap, int);
        memset(va_arg(ap, float*), 0, 5 * sizeof(float));
        break;
    case CG_R_SETCOLOR: {
        const float* color = va_arg(ap, const float*);
        alpha = color ? color[3] : 1;
        break;
    }
    case CG_PRINT:
    case CG_KEY_GETCATCHER:
    case CG_CM_POINTCONTENTS:
    case CG_R_CLEARSCENE:
        break;
    case CG_R_FONT_DRAWSTRING:
        va_arg(ap, int);
        va_arg(ap, int);
        if (!strcmp(va_arg(ap, const char*), "2026-12-15 01:00:23")) clockDrawn++;
        break;
    default:
        // Includes all client commands and audio syscalls.
        fprintf(stderr, "Unexpected syscall %ld\n", (long)call);
        exit(1);
    }
    va_end(ap);
    return result;
}

static void Command(const char* op, const char* target) {
    args[1] = op;
    args[2] = target;
    CG_Broadcast_f();
}

static void Frame(int ms) {
    count = opaque = clockDrawn = logos = icons = 0;
    cg.clientFrame++;
    cg.time += ms;
    cg.refdef.time = snap.serverTime = cg.time;
    CG_SplitBeginFrame();
    if (!CG_SplitRender()) trap_R_RenderScene(&cg.refdef);
    CG_BroadcastOverlay();
    for (int i = 0; i < count; i++) {
        assert(views[i].time == cg.time && views[i].areamask[0] == 7);
        assert(views[i].width > 0 && views[i].height > 0);
        assert(views[i].x >= 0 && views[i].x + views[i].width <= 1920);
        assert(views[i].y >= 0 && views[i].y + views[i].height <= 1080);
    }
}

static void Single(int x) {
    assert(count == 1 && views[0].width == 1920 && views[0].vieworg[0] == x);
}

int main(void) {
    centity_t* aux = &cg_entities[1];
    dllEntry(MockSyscall);
    cg.snap = &snap;
    cg.refdef.width = cgs.glconfig.vidWidth = 1920;
    cg.refdef.height = cgs.glconfig.vidHeight = 1080;
    cg.refdef.fov_y = 75;
    cg.refdef.areamask[0] = 7;
    cgs.screenXScale = 3;
    cgs.screenYScale = 2.25f;
    cgs.maxclients = 3;
    cgs.clientinfo[0].infoValid = cgs.clientinfo[1].infoValid = qtrue;
    cgs.clientinfo[0].team = TEAM_RED;
    aux->currentState.number = aux->currentState.clientNum = 1;
    aux->currentState.eType = ET_PLAYER;
    aux->currentValid = qtrue;
    aux->lerpOrigin[0] = 100;

    // Exercise the real split hooks, including HUD-independent wipe drawing.
    cg.demoPlayback = qtrue;
    Frame(16);
    Single(0);
    assert(initialized && clockDrawn == 0);
    showCaption = qtrue;
    Frame(16);
    assert(clockDrawn > 0);
    showCaption = qfalse;
    Command("split", "1");
    Frame(16);
    assert(count == 2 && views[0].width == 960 && views[1].x == 960);
    assert(clockDrawn > 0 && icons == 0);
    cg_draw2D.integer = 1;
    Frame(16);
    assert(icons == 1);
    cg.levelShot = qtrue;
    Frame(16);
    assert(icons == 0);
    cg.levelShot = qfalse;
    cg_draw2D.integer = 0;
    Command("pip", "aux");
    Frame(16);
    assert(count == 2 && views[0].width == 1920 && views[1].width == 640 && views[1].height == 360);
    Command("expand", "aux");
    Frame(160);
    assert(count == 2 && views[1].width == 1280);
    Frame(160);
    Single(100);
    Command("wipe", "2");
    Frame(300);
    Single(100);
    assert(!opaque);
    Command("wipe", "main");
    Frame(100);
    Single(100);
    Frame(500);
    Single(0);
    assert(opaque == 1 && logos == 1);
    Frame(225);
    assert(!opaque);

    Command("wipe", "1");
    Frame(120);
    aux->currentValid = qfalse;
    Frame(120);
    Single(0);
    assert(!opaque);
    aux->currentValid = qtrue;
    Command("move", "1");
    Frame(300);
    Single(50);
    blocked = 1;
    Frame(300);
    Single(0);
    Command("cut", "1");
    Frame(1);
    Single(100);
    cgs.clientinfo[1].steamId++;
    Frame(1);
    Single(0);

    // No interpolation without matching samples on both sides.
    {
        static snapshot_t next;
        vec3_t eye, angles;
        cg.time++;
        assert(!CG_SplitPlayerView(1, eye, angles));
        cg.nextSnap = &next;
        next.serverTime = cg.time + 10;
        aux->interpolate = qtrue;
        aux->nextState = aux->currentState;
        assert(CG_SplitPlayerView(1, eye, angles));
        next.snapFlags = SNAPFLAG_SERVERCOUNT;
        assert(!CG_SplitPlayerView(1, eye, angles));
        cg.nextSnap = NULL;
    }
    cg.demoPlayback = qfalse;
    Command("split", "1");
    assert(!CG_BroadcastBeginFrame());
    snap.ps.pm_type = PM_SPECTATOR;
    snap.ps.pm_flags = PMF_FOLLOW;
    Command("pip", "1"); // eliminated, still on TEAM_RED
    assert(!CG_BroadcastBeginFrame());
    cgs.clientinfo[0].team = TEAM_SPECTATOR;
    snap.ps.eFlags = EF_SPECTATOR;
    Command("split", "1");
    Frame(16);
    assert(count == 2);
    Command("expand", "main");
    Frame(160);
    assert(count == 2 && views[0].width == 1440 && views[1].width == 480);
    Frame(160);
    Single(0);
    Command("cut", "1");
    Frame(16);
    Single(100);
    cgs.clientinfo[0].team = TEAM_BLUE;
    cg.clientFrame++;
    assert(!CG_BroadcastBeginFrame());
    Frame(16);
    Single(0);
    cg.demoPlayback = qtrue;
    Command("pip", "1");
    Frame(16);
    assert(count == 2);
    Command("off", NULL);
    Frame(16);
    Single(0);
    Command("split", "1");
    Frame(16);
    assert(count == 2);
    cg.seeking = qtrue;
    Frame(16);
    Single(0);
    cg.seeking = qfalse;
    Frame(16);
    Single(0);
    // A round preview uses the received leader cameras and expires at the start tick.
    cg.demoPlayback = qtrue;
    cgs.gametype = GT_CA;
    cg.showJoinMenu = qtrue;  // Demos may carry the startup menu state.
    cg.warmupRound = 2;
    cg.warmup = cg.time + 80;
    cg.numScores = 2;
    cgs.clientinfo[0].team = TEAM_RED;
    cgs.clientinfo[1].team = TEAM_BLUE;
    cg.scores[0].client = 0;
    cg.scores[0].score = 7;
    cg.scores[1].client = 1;
    cg.scores[1].score = 12;
    aux->currentValid = qtrue;
    aux->currentState.eType = ET_PLAYER;
    aux->currentState.eFlags = 0;
    cg.nextSnap = NULL;
    snap.ps.clientNum = 0;
    Command("off", NULL);
    Command("rounds", "on");
    Frame(16);
    assert(CG_BroadcastRoundPreviewActive() && count == 2);
    assert(views[0].height == 765 && views[1].height == 765 && clockDrawn > 0);
    // Render order preserves the original scene but the leading blue camera is on the left.
    assert(views[0].x == 960 && views[1].x == 0 && views[1].vieworg[0] == 100);
    aux->currentValid = qfalse;
    Frame(16);
    assert(CG_BroadcastRoundPreviewActive() && count == 1 && views[0].width == 1920);
    Frame(48);
    assert(!CG_BroadcastRoundPreviewActive());
    Single(0);
    Command("off", NULL);

    // The demo controls must leave clicks outside the toolbar to the menu.
    cg_demoCursor = qtrue;
    cgs.cursorX = cgs.cursorY = 0;
    assert(!CG_DemoHUDKey(K_MOUSE1, qtrue));
    assert(!CG_DemoHUDKey(K_MOUSE1, qfalse));
    cg_demoCursor = qfalse;

    puts("broadcast regression passed");
    return 0;
}
