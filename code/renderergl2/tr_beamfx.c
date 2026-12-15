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

// Energy beams (FX-45): the lightning gun styles past the Quake Live ones.
//
// The cgame sends every piece of such a beam (the core, each stretch of an
// arc, each spark) as an RT_BEAMFX refEntity: a segment, a radius, a look
// and an HDR colour.  They are not drawn as surfaces.  They are set aside
// here, and once the main view's surfaces are drawn they go in one draw
// call: a camera facing quad around each segment, whose fragment shader
// finds where the eye ray passes closest to the segment and shades by that
// distance (an analytic glow, so a thin arc stays a smooth line), or, for
// the plasma jet, ray marches the stretch of the ray inside the tube through
// flowing noise.  Additive, depth tested against the scene, no depth write,
// into the HDR target when there is one, so the bloom and the tone mapping
// see values over 1.
//
// The cgame owns all the timing (game time, seeded per entity) so demos
// replay the same beam; the renderer only draws what it is given this frame.
// r_beamFxCaps tells the cgame the pass exists; other renderers never get
// RT_BEAMFX and the cgame falls back to the classic shaft there.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_beamfx_vp;
extern const char* fallbackShader_beamfx_fp;

cvar_t* r_beamFx;
cvar_t* r_beamFxCaps;
cvar_t* r_beamFxProfile;

#define BEAMFX_MAX 2048   // segments a frame, all scenes together
#define BEAMFX_TEXELS 5   // texels a segment in the data texture
#define BEAMFX_TMU 7      // units 7 and up are left to passes like this one

typedef struct {
    float d[BEAMFX_TEXELS][4];
} beamFxSeg_t;

enum {
    BU_DATA,
    BU_MVP,
    BU_VIEWORIGIN,
    BU_VIEWRIGHT,
    BU_VIEWUP,
    BU_PIXEL,
    BU_CROSSHAIR,
    BU_COUNT
};

static const char* beamFxUniformNames[BU_COUNT] = {
    "u_Data", "u_MVP", "u_ViewOrigin", "u_ViewRight", "u_ViewUp", "u_Pixel", "u_Crosshair",
};

static struct {
    beamFxSeg_t segs[BEAMFX_MAX];
    int numSegs;     // added this frame
    int numTaken;    // handed to a scene already

    qboolean glTried, glFailed;
    GLuint program;
    GLint loc[BU_COUNT];
    GLuint vao;
    GLuint dataTex;

#define BEAMFX_SAMPLES 512
    float samples[BEAMFX_SAMPLES];
    int numSamples;
    int lastSegs;
} bfx;

static int R_BeamFxCompareFloats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;

    return x < y ? -1 : (x > y ? 1 : 0);
}

void R_BeamFxInit(void) {
    qboolean ok;

    r_beamFx = ri.Cvar_Get("r_beamFx", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_beamFx, "Draw the HDR energy beams of the newer lightning gun styles (cg_lightningStyle 15 and up). 0: the cgame draws the classic shaft instead.");
    r_beamFxCaps = ri.Cvar_Get("r_beamFxCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_beamFxCaps, "1 when this renderer draws energy beams (RT_BEAMFX) for the newer lightning gun styles. Read only.");
    r_beamFxProfile = ri.Cvar_Get("r_beamFxProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_beamFxProfile, "Print the time the energy beam pass takes, best, median and worst over this many frames that drew beams. Waits for the GPU before and after the pass (no timer queries on every driver), so only for measuring.");

    Com_Memset(&bfx, 0, sizeof(bfx));

    ok = glRefConfig.framebufferObject && qglesMajorVersion == 0 && QGL_VERSION_ATLEAST(3, 2);
    ri.Cvar_Set("r_beamFxCaps", ok && r_beamFx->integer ? "1" : "0");
}

void R_BeamFxShutdown(void) {
    if (bfx.program) {
        qglDeleteProgram(bfx.program);
    }
    if (bfx.vao) {
        qglDeleteVertexArrays(1, &bfx.vao);
    }
    if (bfx.dataTex) {
        qglDeleteTextures(1, &bfx.dataTex);
    }
    Com_Memset(&bfx, 0, sizeof(bfx));
    if (r_beamFxCaps) {
        ri.Cvar_Set("r_beamFxCaps", "0");
    }
}

/*
Called for an RT_BEAMFX refEntity in place of adding it to the scene.
*/
void R_AddBeamFx(const refEntity_t* ent) {
    beamFxSeg_t* s;
    float r = ent->radius;

    if (!r_beamFx->integer || bfx.glFailed || bfx.numSegs >= BEAMFX_MAX) {
        return;
    }
    if (!(r > 0.0f) || !(ent->axis[2][0] > 0.0f) || r > 512.0f) {
        return;
    }
    if (Q_isnan(ent->origin[0]) || Q_isnan(ent->oldorigin[0]) || Q_isnan(ent->axis[0][0])) {
        return;
    }

    s = &bfx.segs[bfx.numSegs++];
    VectorCopy(ent->origin, s->d[0]);
    s->d[0][3] = r;
    VectorCopy(ent->oldorigin, s->d[1]);
    s->d[1][3] = (float)(ent->skinNum & 1023);
    s->d[2][0] = MIN(ent->axis[0][0], 64.0f);
    s->d[2][1] = MIN(ent->axis[0][1], 64.0f);
    s->d[2][2] = MIN(ent->axis[0][2], 64.0f);
    s->d[2][3] = MIN(ent->axis[2][0], 64.0f);
    s->d[3][0] = (float)ent->frame;
    s->d[3][1] = (float)fmod(ent->shaderTime, 1000.0);
    s->d[3][2] = ent->axis[2][1];
    s->d[3][3] = ent->axis[2][2];
    VectorCopy(ent->axis[1], s->d[4]);
    s->d[4][3] = 0.0f;
}

/*
Hands the segments added since the last scene to the scene being set up.
*/
void R_TakeBeamFx(trRefdef_t* refdef) {
    if (!(refdef->rdflags & RDF_NOWORLDMODEL) && r_beamFx->integer) {
        refdef->firstBeamFx = bfx.numTaken;
        refdef->numBeamFx = bfx.numSegs - bfx.numTaken;
    } else {
        refdef->firstBeamFx = 0;
        refdef->numBeamFx = 0;
    }
    bfx.numTaken = bfx.numSegs;
}

// a cleared scene drops what it had not taken
void R_ClearBeamFx(void) {
    bfx.numTaken = bfx.numSegs;
}

// the back end is done with last frame's segments
void R_BeamFxNextFrame(void) {
    bfx.numSegs = 0;
    bfx.numTaken = 0;
    if (r_beamFx && r_beamFx->modified) {
        r_beamFx->modified = qfalse;
        if (!bfx.glFailed) {
            qboolean ok = glRefConfig.framebufferObject && qglesMajorVersion == 0 && QGL_VERSION_ATLEAST(3, 2);
            ri.Cvar_Set("r_beamFxCaps", ok && r_beamFx->integer ? "1" : "0");
        }
    }
}

static GLuint R_BeamFxCompile(GLenum type, const char* source) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[2];
    GLint status = 0;

    strings[0] = "#version 150\n";
    strings[1] = source;
    qglShaderSource(shader, 2, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetShaderInfoLog(shader, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "beamfx %s shader failed to compile:\n%s\n", type == GL_VERTEX_SHADER ? "vertex" : "fragment", log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean R_BeamFxInitGL(void) {
    GLuint v, f;
    GLint status = 0;
    int i;

    if (bfx.glTried) {
        return !bfx.glFailed;
    }
    bfx.glTried = qtrue;
    bfx.glFailed = qtrue;

    v = R_BeamFxCompile(GL_VERTEX_SHADER, fallbackShader_beamfx_vp);
    f = v ? R_BeamFxCompile(GL_FRAGMENT_SHADER, fallbackShader_beamfx_fp) : 0;
    if (!v || !f) {
        if (v) {
            qglDeleteShader(v);
        }
        ri.Cvar_Set("r_beamFxCaps", "0");
        return qfalse;
    }
    bfx.program = qglCreateProgram();
    qglAttachShader(bfx.program, v);
    qglAttachShader(bfx.program, f);
    qglLinkProgram(bfx.program);
    qglDetachShader(bfx.program, v);
    qglDetachShader(bfx.program, f);
    qglDeleteShader(v);
    qglDeleteShader(f);
    qglGetProgramiv(bfx.program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(bfx.program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "beamfx program failed to link:\n%s\n", log);
        qglDeleteProgram(bfx.program);
        bfx.program = 0;
        ri.Cvar_Set("r_beamFxCaps", "0");
        return qfalse;
    }
    for (i = 0; i < BU_COUNT; i++) {
        bfx.loc[i] = qglGetUniformLocation(bfx.program, beamFxUniformNames[i]);
    }
    GL_UseProgram(bfx.program);
    if (bfx.loc[BU_DATA] >= 0) {
        qglUniform1i(bfx.loc[BU_DATA], BEAMFX_TMU);
    }
    GL_UseProgram(0);

    qglGenVertexArrays(1, &bfx.vao);

    qglGenTextures(1, &bfx.dataTex);
    qglBindMultiTextureEXT(GL_TEXTURE0 + BEAMFX_TMU, GL_TEXTURE_2D, bfx.dataTex);
    qglTextureParameteriEXT(bfx.dataTex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(bfx.dataTex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(bfx.dataTex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(bfx.dataTex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(bfx.dataTex, GL_TEXTURE_2D, 0, GL_RGBA32F, BEAMFX_TEXELS, BEAMFX_MAX, 0, GL_RGBA, GL_FLOAT, NULL);

    bfx.glFailed = qfalse;
    return qtrue;
}

static void R_BeamFxProfile(double ms, int segs) {
    int want = MIN(r_beamFxProfile->integer, BEAMFX_SAMPLES);

    if (bfx.numSamples < BEAMFX_SAMPLES) {
        bfx.samples[bfx.numSamples++] = (float)ms;
    }
    bfx.lastSegs = segs;
    if (bfx.numSamples >= want) {
        qsort(bfx.samples, bfx.numSamples, sizeof(bfx.samples[0]), R_BeamFxCompareFloats);
        ri.Printf(PRINT_ALL, "beamfx: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames, %d segments in the last (%dx%d)\n",
                  bfx.samples[0], bfx.samples[bfx.numSamples / 2], bfx.samples[bfx.numSamples - 1], bfx.numSamples,
                  bfx.lastSegs, backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        bfx.numSamples = 0;
    }
}

/*
Draws this view's segments over what is in the scene target now: called
right after the main view's surfaces, with its framebuffer still bound.
*/
void RB_BeamFx(void) {
    const trRefdef_t* rd = &backEnd.refdef;
    mat4_t mvp;
    vec3_t right;
    float tanY, h;
    int64_t start = 0;
    qboolean timing;

    if (!rd->numBeamFx || !r_beamFx->integer) {
        return;
    }
    if (backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo || (backEnd.viewParms.flags & VPF_DEPTHSHADOW) ||
        (rd->rdflags & RDF_NOWORLDMODEL)) {
        return;
    }
    if (rd->firstBeamFx < 0 || rd->firstBeamFx + rd->numBeamFx > bfx.numSegs) {
        return;
    }
    if (!R_BeamFxInitGL()) {
        return;
    }

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    timing = r_beamFxProfile->integer > 0;
    if (timing) {
        qglFinish();
        start = ri.Microseconds();
    }

    qglBindMultiTextureEXT(GL_TEXTURE0 + BEAMFX_TMU, GL_TEXTURE_2D, bfx.dataTex);
    qglTextureSubImage2DEXT(bfx.dataTex, GL_TEXTURE_2D, 0, 0, 0, BEAMFX_TEXELS, rd->numBeamFx, GL_RGBA, GL_FLOAT,
                            bfx.segs[rd->firstBeamFx].d);

    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, mvp);
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    tanY = 1.0f / backEnd.viewParms.projectionMatrix[5];
    h = (float)MAX(backEnd.viewParms.viewportHeight, 1);

    GL_UseProgram(bfx.program);
    if (bfx.loc[BU_MVP] >= 0) {
        qglUniformMatrix4fv(bfx.loc[BU_MVP], 1, GL_FALSE, mvp);
    }
    if (bfx.loc[BU_VIEWORIGIN] >= 0) {
        qglUniform4f(bfx.loc[BU_VIEWORIGIN], backEnd.viewParms.or.origin[0], backEnd.viewParms.or.origin[1],
                     backEnd.viewParms.or.origin[2], 0.0f);
    }
    if (bfx.loc[BU_VIEWRIGHT] >= 0) {
        qglUniform4f(bfx.loc[BU_VIEWRIGHT], right[0], right[1], right[2], 0.0f);
    }
    if (bfx.loc[BU_VIEWUP] >= 0) {
        qglUniform4f(bfx.loc[BU_VIEWUP], backEnd.viewParms.or.axis[2][0], backEnd.viewParms.or.axis[2][1],
                     backEnd.viewParms.or.axis[2][2], 0.0f);
    }
    if (bfx.loc[BU_PIXEL] >= 0) {
        // x: world size of a pixel one unit in front of the eye
        qglUniform4f(bfx.loc[BU_PIXEL], 2.0f * tanY / h, h, 0.0f, 0.0f);
    }
    if (bfx.loc[BU_CROSSHAIR] >= 0) {
        // the middle of the view in window pixels, the radius kept calm
        // around it, and how far the own beam dims there
        qglUniform4f(bfx.loc[BU_CROSSHAIR], backEnd.viewParms.viewportX + backEnd.viewParms.viewportWidth * 0.5f,
                     backEnd.viewParms.viewportY + backEnd.viewParms.viewportHeight * 0.5f, h * 0.07f, 0.3f);
    }

    GL_State(GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(bfx.vao);
    qglDrawArrays(GL_TRIANGLES, 0, rd->numBeamFx * 6);
    qglBindVertexArray(0);
    GL_UseProgram(0);

    if (timing) {
        qglFinish();
        R_BeamFxProfile((ri.Microseconds() - start) / 1000.0, rd->numBeamFx);
    }
}
