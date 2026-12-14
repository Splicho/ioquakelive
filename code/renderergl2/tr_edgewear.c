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

// Edge wear (r_edgeWear): the straight, perfect convex edges of the map,
// worn and irregular up close, without touching the geometry.
//
// Screen space, like the ambient occlusion and at the same point: right
// after the depth prepass of the main view, one full screen pass finds, for
// every pixel near the view, how far it is from a convex edge (the depth
// falls away behind its plane) and in which direction, and lays world space
// noise over that band: an irregular outline, chips, nicks, a little grime,
// and a rounded bevel.  The main pass reads the result (the light factor and
// the tilt of the normal) on the world's lit stages only: lightall and the
// lightmap / vertex light stages of generic, never models, decals or what is
// blended.  Concave corners are left alone; the silhouettes do not change.
//
// The ambient occlusion keeps its own depth at half resolution and rebuilds
// its normals inside the trace; the band needs the full resolution depth and
// a plane per pixel, so this pass reads the prepass depth directly and
// shares only the convention of the passes (and the vertex program).

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_ao_vp;
extern const char* fallbackShader_edgewear_fp;

cvar_t* r_edgeWear;
cvar_t* r_edgeWearStrength;
cvar_t* r_edgeWearWidth;
cvar_t* r_edgeWearDistance;
cvar_t* r_edgeWearDebug;
cvar_t* r_edgeWearProfile;

enum {
    EWU_DEPTH,
    EWU_INPUT,
    EWU_PROJ,
    EWU_TEXSIZE,
    EWU_PARAMS,
    EWU_PARAMS2,
    EWU_ORIGIN,
    EWU_AXISX,
    EWU_AXISY,
    EWU_AXISZ,
    EWU_COUNT
};

static const char* ewUniformNames[EWU_COUNT] = {
    "u_Depth", "u_Input", "u_Proj", "u_TexSize", "u_Params", "u_Params2", "u_Origin", "u_AxisX", "u_AxisY", "u_AxisZ"};

// private texture units, for the passes; the main pass reads the result on EDGEWEAR_TMU
#define EWTMU_DEPTH (EDGEWEAR_TMU + 1)
#define EWTMU_INPUT (EDGEWEAR_TMU + 2)

enum {
    EWP_WEAR,
    EWP_SHOW,
    EWP_COUNT
};

static const char* ewPassDefines[EWP_COUNT] = {"#define PASS_WEAR\n", "#define PASS_SHOW\n"};

typedef struct {
    GLuint program;
    GLint loc[EWU_COUNT];
} ewProgram_t;

#define EW_QUERIES 4
#define EW_SAMPLES 256
#define EW_MAX_PIXELS 96.0f // the longest march, in pixels: the band right in front of the view

static struct {
    qboolean compiled; // r_edgeWear was on when the shaders were built
    qboolean glTried, glFailed, targetFailed;
    ewProgram_t programs[EWP_COUNT];
    GLuint vao;

    GLuint tex;
    FBO_t fbo;
    int width, height;

    qboolean active; // this view has a result for the main pass
    int lastFrame;

    GLuint queries[EW_QUERIES];
    qboolean queryPending[EW_QUERIES];
    int queryIndex;
    float samples[EW_SAMPLES];
    int numSamples;
} ew;

void R_EdgeWearInit(void) {
    r_edgeWear = ri.Cvar_Get("r_edgeWear", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_edgeWear, "Worn convex edges on the map up close: an irregular outline, chips, nicks, grime and a rounded bevel, without changing the geometry.\n0 off, 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_edgeWearStrength = ri.Cvar_Get("r_edgeWearStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_edgeWearStrength, "Strength of the edge wear, 0 to 2.");

    r_edgeWearWidth = ri.Cvar_Get("r_edgeWearWidth", "4", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_edgeWearWidth, "Width of the worn band along an edge, in world units (a player is 56 tall), 1 to 12.");

    r_edgeWearDistance = ri.Cvar_Get("r_edgeWearDistance", "900", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_edgeWearDistance, "Distance, in world units, at which the edge wear has faded out; it starts fading at a third of it. 128 to 4096.");

    r_edgeWearDebug = ri.Cvar_Get("r_edgeWearDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_edgeWearDebug, "1 shows the edge wear over black: red where it darkens, green where it brightens, blue the tilt of the normal. 2 the tilt as a direction. 3 the detection: red how sharp the edge, green how near, blue how squarely the surface faces the view (black: skipped).");

    r_edgeWearProfile = ri.Cvar_Get("r_edgeWearProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_edgeWearProfile, "Measure the GPU time of the edge wear and print it every N frames.");

    Com_Memset(&ew, 0, sizeof(ew));
}

static GLuint EW_Compile(GLenum type, const char* header, const char* source, const char* name) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[2];
    GLint status = 0;

    strings[0] = header;
    strings[1] = source;
    qglShaderSource(shader, 2, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetShaderInfoLog(shader, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "edge wear shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean EW_Link(ewProgram_t* p, int pass) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", ewPassDefines[pass]);

    vs = EW_Compile(GL_VERTEX_SHADER, header, fallbackShader_ao_vp, ewPassDefines[pass]);
    if (!vs)
        return qfalse;
    fs = EW_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_edgewear_fp, ewPassDefines[pass]);
    if (!fs) {
        qglDeleteShader(vs);
        return qfalse;
    }

    p->program = qglCreateProgram();
    qglAttachShader(p->program, vs);
    qglAttachShader(p->program, fs);
    qglLinkProgram(p->program);
    qglDetachShader(p->program, vs);
    qglDetachShader(p->program, fs);
    qglDeleteShader(vs);
    qglDeleteShader(fs);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "edge wear program %s failed to link:\n%s\n", ewPassDefines[pass], log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < EWU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, ewUniformNames[i]);

    GL_UseProgram(p->program);
    if (p->loc[EWU_DEPTH] >= 0)
        qglUniform1i(p->loc[EWU_DEPTH], EWTMU_DEPTH);
    if (p->loc[EWU_INPUT] >= 0)
        qglUniform1i(p->loc[EWU_INPUT], EWTMU_INPUT);

    return qtrue;
}

static void EW_SetVec4(const ewProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void EW_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static qboolean EW_InitGL(void) {
    int i;

    if (ew.glTried)
        return !ew.glFailed;
    ew.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 50)) {
        ri.Printf(PRINT_WARNING, "edge wear unavailable: it needs OpenGL 3.2\n");
        ew.glFailed = qtrue;
        return qfalse;
    }

    for (i = 0; i < EWP_COUNT; i++) {
        if (!EW_Link(&ew.programs[i], i)) {
            ri.Printf(PRINT_WARNING, "edge wear unavailable: its programs did not build\n");
            ew.glFailed = qtrue;
            return qfalse;
        }
    }

    qglGenVertexArrays(1, &ew.vao);
    return qtrue;
}

static void EW_DeleteTarget(void) {
    if (glState.currentFBO == &ew.fbo)
        FBO_Bind(NULL);
    if (ew.fbo.frameBuffer)
        qglDeleteFramebuffers(1, &ew.fbo.frameBuffer);
    if (ew.tex)
        qglDeleteTextures(1, &ew.tex);
    Com_Memset(&ew.fbo, 0, sizeof(ew.fbo));
    ew.tex = 0;
    ew.width = ew.height = 0;
}

static qboolean EW_EnsureTarget(void) {
    int w, h;

    if (!tr.renderDepthImage)
        return qfalse;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;
    if (ew.tex && ew.width == w && ew.height == h)
        return qtrue;
    if (ew.targetFailed)
        return qfalse;

    EW_DeleteTarget();

    qglGenTextures(1, &ew.tex);
    EW_Bind(EWTMU_INPUT, ew.tex);
    qglTextureParameteriEXT(ew.tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(ew.tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(ew.tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(ew.tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(ew.tex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

    Q_strncpyz(ew.fbo.name, "_edgeWear", sizeof(ew.fbo.name));
    ew.fbo.index = -1;
    ew.fbo.width = w;
    ew.fbo.height = h;
    qglGenFramebuffers(1, &ew.fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(ew.fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ew.tex, 0);
    if (qglCheckNamedFramebufferStatusEXT(ew.fbo.frameBuffer, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "edge wear target incomplete: edge wear off\n");
        EW_DeleteTarget();
        ew.targetFailed = qtrue;
        return qfalse;
    }

    ew.width = w;
    ew.height = h;
    return qtrue;
}

/*
At renderer start up, right after the GLSL programs: whether they were built
with the edge wear (USE_EDGEWEAR), and its own programs, so that no frame in
game stalls on them.
*/
void R_EdgeWearStartup(void) {
    ew.compiled = r_edgeWear->integer != 0;
    if (ew.compiled)
        EW_InitGL();
}

void R_EdgeWearShutdown(void) {
    int i;

    EW_DeleteTarget();

    if (ew.glTried && !ew.glFailed) {
        GL_UseProgram(0);
        for (i = 0; i < EWP_COUNT; i++) {
            if (ew.programs[i].program)
                qglDeleteProgram(ew.programs[i].program);
        }
        if (ew.vao)
            qglDeleteVertexArrays(1, &ew.vao);
    }
    if (ew.queries[0])
        qglDeleteQueries(EW_QUERIES, ew.queries);

    Com_Memset(&ew, 0, sizeof(ew));
}

qboolean R_EdgeWearCompiled(void) {
    return ew.compiled;
}

/*
Whether this frame wants the pass: on, by the demo convention of 2, and the
main programs built to read it.  It also asks for the depth prepass.
*/
qboolean R_EdgeWearWanted(void) {
    return ew.compiled && r_edgeWear && R_EffectActive(r_edgeWear);
}

qboolean R_EdgeWearActive(void) {
    return ew.active;
}

void RB_EdgeWearBindResult(void) {
    EW_Bind(EDGEWEAR_TMU, ew.tex);
}

void RB_EdgeWearEndView(void) {
    ew.active = qfalse;
}

static int EW_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static qboolean EW_TimerBegin(void) {
    int i;

    if (!r_edgeWearProfile->integer)
        return qfalse;
    if (!ew.queries[0])
        qglGenQueries(EW_QUERIES, ew.queries);

    for (i = 0; i < EW_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!ew.queryPending[i])
            continue;
        qglGetQueryObjectiv(ew.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(ew.queries[i], GL_QUERY_RESULT, &elapsed);
        ew.queryPending[i] = qfalse;
        if (ew.numSamples < EW_SAMPLES)
            ew.samples[ew.numSamples++] = elapsed / 1.0e6f;
    }

    if (ew.numSamples >= MIN(r_edgeWearProfile->integer, EW_SAMPLES)) {
        qsort(ew.samples, ew.numSamples, sizeof(ew.samples[0]), EW_CompareFloats);
        ri.Printf(PRINT_ALL, "edgewear: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (%dx%d)\n",
                  ew.samples[0], ew.samples[ew.numSamples / 2], ew.samples[ew.numSamples - 1], ew.numSamples, ew.width, ew.height);
        ew.numSamples = 0;
    }

    if (ew.queryPending[ew.queryIndex])
        return qfalse;
    qglBeginQuery(GL_TIME_ELAPSED, ew.queries[ew.queryIndex]);
    return qtrue;
}

static void EW_TimerEnd(void) {
    qglEndQuery(GL_TIME_ELAPSED);
    ew.queryPending[ew.queryIndex] = qtrue;
    ew.queryIndex = (ew.queryIndex + 1) % EW_QUERIES;
}

/*
Called inside the depth prepass of a view, with the prepass depth resolved
into tr.renderDepthImage.  Only the main view of the frame: the one drawn
into the render FBO, not a portal, a mirror or a cube map face.
*/
void RB_EdgeWearPass(FBO_t* viewFbo) {
    vec3_t right;
    float tanX, tanY, zFar, zNear, width, fadeEnd;
    qboolean timing;
    ewProgram_t* p;

    ew.active = qfalse;

    if (!R_EdgeWearWanted() || viewFbo != tr.renderFbo || !tr.renderFbo || backEnd.viewParms.isPortal)
        return;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL))
        return;
    if (!EW_InitGL() || !EW_EnsureTarget())
        return;
    // the main pass finds its pixel in the result by gl_FragCoord
    if (backEnd.viewParms.viewportX != 0 || backEnd.viewParms.viewportY != 0 ||
        backEnd.viewParms.viewportWidth != ew.width || backEnd.viewParms.viewportHeight != ew.height)
        return;

    timing = EW_TimerBegin();

    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    zNear = r_znear->value;
    zFar = backEnd.viewParms.zFar;
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    width = Com_Clamp(1.0f, 12.0f, r_edgeWearWidth->value);
    fadeEnd = Com_Clamp(128.0f, 4096.0f, r_edgeWearDistance->value);

    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(ew.vao);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    EW_Bind(EWTMU_DEPTH, tr.renderDepthImage->texnum);

    p = &ew.programs[EWP_WEAR];
    GL_UseProgram(p->program);
    EW_SetVec4(p, EWU_PROJ, tanX, tanY, zFar / zNear, zFar);
    EW_SetVec4(p, EWU_TEXSIZE, (float)ew.width, (float)ew.height, 0.5f * ew.height / tanY, EW_MAX_PIXELS);
    EW_SetVec4(p, EWU_PARAMS, width, Com_Clamp(0.0f, 2.0f, r_edgeWearStrength->value), fadeEnd / 3.0f, fadeEnd);
    EW_SetVec4(p, EWU_PARAMS2, 0, r_edgeWearDebug->integer >= 3 ? 1.0f : 0.0f, 0, 0);
    EW_SetVec4(p, EWU_ORIGIN, backEnd.viewParms.or.origin[0], backEnd.viewParms.or.origin[1], backEnd.viewParms.or.origin[2], 0);
    EW_SetVec4(p, EWU_AXISX, right[0], right[1], right[2], 0);
    EW_SetVec4(p, EWU_AXISY, backEnd.viewParms.or.axis[2][0], backEnd.viewParms.or.axis[2][1], backEnd.viewParms.or.axis[2][2], 0);
    EW_SetVec4(p, EWU_AXISZ, backEnd.viewParms.or.axis[0][0], backEnd.viewParms.or.axis[0][1], backEnd.viewParms.or.axis[0][2], 0);

    FBO_Bind(&ew.fbo);
    qglViewport(0, 0, ew.width, ew.height);
    qglScissor(0, 0, ew.width, ew.height);
    qglDrawArrays(GL_TRIANGLES, 0, 3);

    qglBindVertexArray(0);

    if (timing)
        EW_TimerEnd();

    GL_State(GLS_DEFAULT);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);

    ew.lastFrame = tr.frameCount;
    ew.active = qtrue;
}

/*
r_edgeWearDebug: the result alone, over the frame.
*/
void RB_EdgeWearDebug(FBO_t* fbo) {
    ewProgram_t* p;

    if (!r_edgeWear || !r_edgeWearDebug->integer || !fbo || ew.glFailed || !ew.tex || ew.lastFrame != tr.frameCount)
        return;

    FBO_Bind(fbo);
    qglViewport(0, 0, ew.width, ew.height);
    qglScissor(0, 0, ew.width, ew.height);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(ew.vao);
    EW_Bind(EWTMU_INPUT, ew.tex);
    p = &ew.programs[EWP_SHOW];
    GL_UseProgram(p->program);
    EW_SetVec4(p, EWU_PARAMS2, (float)r_edgeWearDebug->integer, 0, 0, 0);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglBindVertexArray(0);
    GL_State(GLS_DEFAULT);
}
