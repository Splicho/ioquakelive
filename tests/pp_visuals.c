// SPDX-License-Identifier: GPL-2.0-or-later
// Native harness. Link only the functions exercised below, with a recording
// renderer in place of the engine. From the source tree on x86_64 Linux:
// cc -DCGAME -DARCH_STRING='"x86_64"' -O1 -ffunction-sections -fdata-sections
//    -Wl,--gc-sections tests/pp_visuals.c code/qcommon/q_math.c -lm -o pp_visuals
#include "../code/cgame/cg_players.c"
#include <assert.h>
#include <stdio.h>
cg_t cg;
cgs_t cgs;
#define PP_RANGE(name, value, low, high) vmCvar_t pp_##name = {.integer = (int)(value)};
#define PP_STRING(name, value) vmCvar_t pp_##name;
#include "../code/cgame/pp_cvars.h"
#undef PP_RANGE
#undef PP_STRING
static int quads, total;
void trap_R_AddPolysToScene(qhandle_t shader, int n, const polyVert_t *v, int count) {
    assert(shader && n == 4 && count <= 36);
    for (int i = 0; i < n * count; ++i) {
        assert(isfinite(v[i].xyz[0]) && isfinite(v[i].xyz[1]) && isfinite(v[i].xyz[2]));
        assert(v[i].modulate[0] == 0x88 && v[i].modulate[1] == 0x66 && v[i].modulate[2] == 0x44);
        assert(v[i].modulate[3] >= 1 && v[i].modulate[3] <= 255);
    }
    quads += count;
    total += count;
}
void trap_R_AddPolyToScene(qhandle_t shader, int n, const polyVert_t *v) {
    trap_R_AddPolysToScene(shader, n, v, 1);
}
int main(void) {
    static snapshot_t snap;
    centity_t cent = {0};
    refEntity_t legs = {0}, torso = {0}, head = {0};
    const int expected[] = {0, 12, 24, 36, 18, 9};
    cg.snap = &snap;
    cent.currentState.number = 1;
    cent.currentState.eType = ET_PLAYER;
    cent.currentState.solid = 15 | 24 << 8 | 64 << 16;
    ppVisual.flat = 1;
    ppVisual.toon = 2;
    ppVisual.shaded = 3;
    ppVisual.edge = 4;
    ppVisual.glow = 5;
    cgs.media.shadowMarkShader = 6;
    cg.refdef.viewaxis[0][0] = 1;
    cg.refdef.viewaxis[1][1] = 1;
    cg.refdef.height = 720;
    cg.refdef.fov_y = 90;
    pp_boxWidth.value = pp_boxHeight.value = 100;
    pp_boxLine.value = pp_beamWidth.value = 2;
    pp_boxColor.integer = pp_beamColor.integer = pp_modelColor.integer = 0x886644ff;
    pp_boxAlpha.integer = pp_beamOpacity.integer = 100;
    pp_boxTurn.integer = 1;
    cent.lerpOrigin[0] = 256;
    assert(pp_box.integer == 0);
    PP_StylePlayer(&cent, &legs, &torso, &head);
    assert(!quads);
    for (int style = 1; style <= 5; ++style) {
        pp_box.integer = style;
        // Once enabled the same guide is available remotely, in demos and locally.
        quads = 0;
        cgs.localServer = cg.demoPlayback = qfalse;
        PP_StylePlayer(&cent, &legs, &torso, &head);
        assert(quads == expected[style]);
        quads = 0;
        cg.demoPlayback = qtrue;
        PP_StylePlayer(&cent, &legs, &torso, &head);
        assert(quads == expected[style]);
        cg.demoPlayback = qfalse;
        cgs.localServer = qtrue;
        for (int yaw = 0; yaw < 360; ++yaw) {
            cent.lerpAngles[YAW] = yaw;
            quads = 0;
            PP_StylePlayer(&cent, &legs, &torso, &head);
            assert(quads == expected[style]);
        }
    }
    quads = 0;
    snap.ps.clientNum = 1;
    PP_StylePlayer(&cent, &legs, &torso, &head);
    snap.ps.clientNum = 0;
    cent.currentState.eFlags = EF_DEAD;
    PP_StylePlayer(&cent, &legs, &torso, &head);
    cent.currentState.eFlags = 0;
    cent.currentState.powerups = 1 << PW_INVIS;
    PP_StylePlayer(&cent, &legs, &torso, &head);
    cent.currentState.powerups = 0;
    assert(!quads);
    // Turning off the guide must preserve the selected material.
    pp_box.integer = 0;
    cgs.localServer = qfalse;
    for (int style = 1; style <= 3; ++style) {
        pp_material.integer = style;
        PP_StylePlayer(&cent, &legs, &torso, &head);
        assert(!quads);
        assert(legs.customShader && torso.customShader && head.customShader);
        assert(legs.shaderRGBA[0] == 0x88 && torso.shaderRGBA[1] == 0x66 && head.shaderRGBA[2] == 0x44);
    }
    for (int style = 2; style <= 4; ++style) {
        vec3_t a = {1, 0, 0}, b = {1, 100, 0};
        pp_beam.integer = style;
        quads = 0;
        CG_PPDrawBeam(a, b);
        assert(quads == (style == 4 ? 1 : 2));
    }
    ppShadow_t s = {0};
    s.decal.count = 1;
    s.decal.sizes[0] = 4;
    s.yaw = cent.pe.legs.yawAngle;
    VectorCopy(cent.lerpOrigin, s.origin);
    for (int i = 0; i < 4; i++) {
        s.decal.verts[i].modulate[0] = 0x88;
        s.decal.verts[i].modulate[1] = 0x66;
        s.decal.verts[i].modulate[2] = 0x44;
        s.decal.verts[i].modulate[3] = 0xff;
    }
    cg.time = 15;
    assert(PP_ReplayShadow(&s, &cent));
    cg.time = 16;
    assert(!PP_ReplayShadow(&s, &cent));
    cg.time = 5;
    cent.lerpOrigin[0] += 2;
    assert(!PP_ReplayShadow(&s, &cent));
    printf("PASS %d quads, guides off by default, 5 remote/local/demo styles, skipped self/dead/invisible, "
           "3 materials, 3 beam styles, shadow invalidation\n",
           total);
    return 0;
}
