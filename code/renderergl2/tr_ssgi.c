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

// Screen space indirect light (r_ssgi): one bounce of the light on screen.
//
// Lava lights the walls next to it orange, an explosion lights the wall it
// goes off against, a lit red wall tints the floor in front of it.
//
// The renderer is forward: nothing on screen knows the colour of the surface
// under a pixel, only the lit result.  So the light is gathered once the
// frame is lit, and added by the main pass of the next frame, where the
// surface's own colour is at hand, to its diffuse light only (the lightmap,
// the light grid, the vertex light): never to the specular, the cube map,
// the sky, glows, sprites or the view weapon.
//
// In the post process, after the reflections and before smoke, haze and
// tone mapping (scene referred, the lit surfaces only):
//   1. the frame at half resolution (a quarter at r_ssgiQuality 0) with a
//      few mips,
//   2. the depth at that resolution, with a normal rebuilt from it,
//   3. the gather at that resolution: horizon based, a few slices per pixel
//      within r_ssgiRadius world units; each step that raises the horizon
//      lights the arc it covers with the frame's colour there.  What hides
//      under the horizon (behind a nearer wall) gives nothing, so no light
//      goes through walls; what is off screen gives nothing either, and
//      near the edges the light fades so it does not pop,
//   4. temporal accumulation with last frame's result, reprojected with the
//      camera (or r_taa's motion buffer, which follows the players too),
//   5. a depth aware upsample to full resolution, times r_ssgiStrength.
// In the main pass of the next frame, lightall and generic find their pixel
// in that result through the camera motion of one frame (a matrix from the
// fragment's window position and depth) and add it, times the surface's
// colour.  The frame carries the bounce it got into the next gather, so
// further bounces fade in at the rate of the surfaces' colour.
//
// r_ssgi 0 builds nothing: no shader permutation, no target, no pass.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_ssgi_vp;
extern const char* fallbackShader_ssgi_fp;

cvar_t* r_ssgi;
cvar_t* r_ssgiStrength;
cvar_t* r_ssgiRadius;
cvar_t* r_ssgiQuality;
cvar_t* r_ssgiDebug;
cvar_t* r_ssgiProfile;

enum {
    SGU_DEPTH,
    SGU_GEO,
    SGU_LIGHT,
    SGU_INPUT,
    SGU_HISTORY,
    SGU_MOTION,
    SGU_PROJ,
    SGU_TEXSIZE,
    SGU_PARAMS,
    SGU_PARAMS2,
    SGU_PREVX,
    SGU_PREVY,
    SGU_PREVZ,
    SGU_LEVELS,
    SGU_TONE,
    SGU_COUNT
};

static const char* ssgiUniformNames[SGU_COUNT] = {
    "u_Depth", "u_Geo", "u_Light", "u_Input", "u_History", "u_Motion",
    "u_Proj", "u_TexSize", "u_Params", "u_Params2", "u_PrevX", "u_PrevY", "u_PrevZ",
    "u_Levels", "u_Tone"};

// texture units: 7 and up are private to the effects that use them, in the
// post process; the result is read by the main pass on SSGI_TMU (15), bound
// again before each draw, clear of the main pass's AO 7, WET 10, CS 11,
// SOFT 12 and DSHADOW 13 (a sampler2DShadow)
enum {
    SGTMU_DEPTH = 7,
    SGTMU_GEO,
    SGTMU_LIGHT,
    SGTMU_INPUT,
    SGTMU_HISTORY,
    SGTMU_MOTION,
    // the tone mapping's levels, read by the gather only, which reads no
    // history: it shares that unit
    SGTMU_LEVELS = SGTMU_HISTORY
};

enum {
    SGP_GEO,
    SGP_TRACE,
    SGP_TEMPORAL,
    SGP_UPSAMPLE,
    SGP_SHOW,
    SGP_COUNT
};

static const char* ssgiPassDefines[SGP_COUNT] = {
    "#define PASS_GEO\n", "#define PASS_TRACE\n", "#define PASS_TEMPORAL\n", "#define PASS_UPSAMPLE\n", "#define PASS_SHOW\n"};

typedef struct {
    GLuint program;
    GLint loc[SGU_COUNT];
} ssgiProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} ssgiTarget_t;

#define SSGI_LIGHT_MIPS 5 // levels of the low resolution frame, its base included
#define SSGI_QUERIES 4
#define SSGI_SAMPLES 256
// the weight of the new frame in the temporal accumulation
#define SSGI_TEMPORAL 0.12f
// a camera that moved farther than this in a frame cut: no reprojection
#define SSGI_CUT_DISTANCE 192.0f

static struct {
    qboolean glTried, glFailed, targetsFailed;
    ssgiProgram_t programs[SGP_COUNT];
    GLuint vao;

    // low resolution (half, or a quarter): the frame with mips, the geometry,
    // the trace, the history pair
    ssgiTarget_t light, geo, trace, history[2];
    // full resolution: what the main pass of the next frame reads
    ssgiTarget_t result;
    int width, height, lowWidth, lowHeight;
    int scale;              // full resolution pixels per low resolution pixel: 2 or 4

    int current;            // the history written last
    qboolean historyValid;  // history[current] holds a previous frame
    int lastFrame;          // the frame the post process last ran for
    unsigned frame;

    // the camera of the last result (the view of the history and of result)
    vec3_t prevOrigin;
    vec3_t prevAxis[3];     // right, up, forward
    float prevTanX, prevTanY;
    qboolean resultValid;   // result holds the last post processed frame

    // the main pass: the view it lights, its reprojection into result
    int viewFrame;          // the frame of the view below
    qboolean viewActive;    // this frame's main view gets the light
    vec3_t viewOrigin;
    vec3_t viewForward;
    mat4_t reproject;

    // GPU timer
    GLuint queries[SSGI_QUERIES];
    qboolean queryPending[SSGI_QUERIES];
    int queryIndex;
    float samples[SSGI_SAMPLES];
    int numSamples;
} ssgi;

void R_SsgiInit(void) {
    r_ssgi = ri.Cvar_Get("r_ssgi", "0", CVAR_ARCHIVE | CVAR_LATCH);
    ri.Cvar_SetDescription(r_ssgi, "Screen space indirect light: one bounce of the light on screen onto the surfaces near it (lava on the walls, an explosion on the wall behind it, a lit coloured wall on the floor).\n0 off, 1 on, 2 only while a demo plays. Needs vid_restart.");

    r_ssgiStrength = ri.Cvar_Get("r_ssgiStrength", "2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssgiStrength, "Strength of the indirect light, 0 to 4. 1 is one physical bounce, 2 reads in play, 3 to 4 for captures; 0 skips the passes.");

    r_ssgiRadius = ri.Cvar_Get("r_ssgiRadius", "192", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssgiRadius, "How far the indirect light reaches, in world units (a player is 56 tall), 32 to 512.");

    r_ssgiQuality = ri.Cvar_Get("r_ssgiQuality", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssgiQuality, "Resolution and samples of the indirect light: 0 game (a quarter of the resolution), 1 normal (half resolution), 2 high (captures, more samples). Higher is sharper and less noisy, not brighter.");

    r_ssgiDebug = ri.Cvar_Get("r_ssgiDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_ssgiDebug, "1 shows the indirect light alone, as the main pass adds it before the surface's colour.");

    r_ssgiProfile = ri.Cvar_Get("r_ssgiProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_ssgiProfile, "Measure the GPU time of the indirect light passes and print it every N frames.");

    Com_Memset(&ssgi, 0, sizeof(ssgi));
}

/*
Whether this GL can do it at all: GLSL 1.50 and framebuffer objects, no ES.
The main pass only gets the permutation when it can.
*/
qboolean R_SsgiSupported(void) {
    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2))
        return qfalse;
    if (glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 50))
        return qfalse;
    return qtrue;
}

/* r_effectsStatus: why the indirect light cannot run, NULL when it can */
const char* R_SsgiFailure(void) {
    if (r_ssgi->integer && !R_SsgiSupported())
        return "needs OpenGL 3.2, GLSL 1.50 and framebuffer objects";
    if (ssgi.glFailed)
        return "its programs did not build (needs OpenGL 3.2)";
    if (ssgi.targetsFailed)
        return "its render targets could not be made";
    if (r_ssgi->integer && !ssgi.glTried)
        return "not set up: r_ssgi was 0 when the renderer started";
    return NULL;
}

static GLuint SSGI_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "ssgi shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean SSGI_Link(ssgiProgram_t* p, int pass) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", ssgiPassDefines[pass]);

    vs = SSGI_Compile(GL_VERTEX_SHADER, header, fallbackShader_ssgi_vp, ssgiPassDefines[pass]);
    if (!vs)
        return qfalse;
    fs = SSGI_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_ssgi_fp, ssgiPassDefines[pass]);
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
        ri.Printf(PRINT_WARNING, "ssgi program %s failed to link:\n%s\n", ssgiPassDefines[pass], log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < SGU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, ssgiUniformNames[i]);

    // samplers keep fixed units for the life of the program
    GL_UseProgram(p->program);
    if (p->loc[SGU_DEPTH] >= 0)
        qglUniform1i(p->loc[SGU_DEPTH], SGTMU_DEPTH);
    if (p->loc[SGU_GEO] >= 0)
        qglUniform1i(p->loc[SGU_GEO], SGTMU_GEO);
    if (p->loc[SGU_LIGHT] >= 0)
        qglUniform1i(p->loc[SGU_LIGHT], SGTMU_LIGHT);
    if (p->loc[SGU_INPUT] >= 0)
        qglUniform1i(p->loc[SGU_INPUT], SGTMU_INPUT);
    if (p->loc[SGU_HISTORY] >= 0)
        qglUniform1i(p->loc[SGU_HISTORY], SGTMU_HISTORY);
    if (p->loc[SGU_MOTION] >= 0)
        qglUniform1i(p->loc[SGU_MOTION], SGTMU_MOTION);
    if (p->loc[SGU_LEVELS] >= 0)
        qglUniform1i(p->loc[SGU_LEVELS], SGTMU_LEVELS);

    return qtrue;
}

static void SSGI_SetVec4(const ssgiProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void SSGI_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static qboolean SSGI_InitGL(void) {
    int i;

    if (ssgi.glTried)
        return !ssgi.glFailed;
    ssgi.glTried = qtrue;

    if (!R_SsgiSupported()) {
        ri.Printf(PRINT_WARNING, "screen space indirect light unavailable: it needs OpenGL 3.2\n");
        ssgi.glFailed = qtrue;
        return qfalse;
    }

    for (i = 0; i < SGP_COUNT; i++) {
        if (!SSGI_Link(&ssgi.programs[i], i)) {
            ri.Printf(PRINT_WARNING, "screen space indirect light unavailable: its programs did not build\n");
            ssgi.glFailed = qtrue;
            return qfalse;
        }
    }

    qglGenVertexArrays(1, &ssgi.vao);
    return qtrue;
}

/*
At renderer start up, so that building the programs never stalls a frame in
game.
*/
void R_SsgiStartup(void) {
    if (r_ssgi->integer)
        SSGI_InitGL();
}

static void SSGI_DeleteTarget(ssgiTarget_t* t) {
    if (glState.currentFBO == &t->fbo)
        FBO_Bind(NULL);
    if (t->fbo.frameBuffer)
        qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
    if (t->tex)
        qglDeleteTextures(1, &t->tex);
    Com_Memset(t, 0, sizeof(*t));
}

static void SSGI_DeleteTargets(void) {
    SSGI_DeleteTarget(&ssgi.light);
    SSGI_DeleteTarget(&ssgi.geo);
    SSGI_DeleteTarget(&ssgi.trace);
    SSGI_DeleteTarget(&ssgi.history[0]);
    SSGI_DeleteTarget(&ssgi.history[1]);
    SSGI_DeleteTarget(&ssgi.result);
    ssgi.width = ssgi.height = ssgi.scale = 0;
    ssgi.historyValid = qfalse;
    ssgi.resultValid = qfalse;
}

static qboolean SSGI_NewTarget(ssgiTarget_t* t, const char* name, int w, int h, int levels, GLint internal, GLint filter) {
    GLenum status;
    int level;

    qglGenTextures(1, &t->tex);
    SSGI_Bind(SGTMU_INPUT, t->tex);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : filter);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    for (level = 0; level < levels; level++) {
        qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, level, internal, MAX(1, w >> level), MAX(1, h >> level), 0, GL_RGBA,
                             GL_HALF_FLOAT, NULL);
    }

    Q_strncpyz(t->fbo.name, name, sizeof(t->fbo.name));
    t->fbo.index = -1;
    t->fbo.width = w;
    t->fbo.height = h;
    qglGenFramebuffers(1, &t->fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(t->fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);

    status = qglCheckNamedFramebufferStatusEXT(t->fbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "ssgi target %s incomplete (0x%x): screen space indirect light off\n", name, status);
        return qfalse;
    }
    return qtrue;
}

/* the targets for the render size and a gather scale (2: half resolution, 4: a quarter) */
static qboolean SSGI_EnsureTargets(int scale) {
    int w, h, hw, hh, levels;

    if (!tr.renderDepthImage)
        return qfalse;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;

    if (ssgi.result.tex && ssgi.width == w && ssgi.height == h && ssgi.scale == scale)
        return qtrue;
    if (ssgi.targetsFailed)
        return qfalse;

    SSGI_DeleteTargets();

    hw = MAX(1, (w + scale - 1) / scale);
    hh = MAX(1, (h + scale - 1) / scale);
    levels = 1;
    while (levels < SSGI_LIGHT_MIPS && (hw >> levels) > 0 && (hh >> levels) > 0)
        levels++;

    if (!SSGI_NewTarget(&ssgi.light, "_ssgiLight", hw, hh, levels, GL_RGBA16F, GL_LINEAR) ||
        !SSGI_NewTarget(&ssgi.geo, "_ssgiGeo", hw, hh, 1, GL_RGBA16F, GL_NEAREST) ||
        !SSGI_NewTarget(&ssgi.trace, "_ssgiTrace", hw, hh, 1, GL_RGBA16F, GL_NEAREST) ||
        !SSGI_NewTarget(&ssgi.history[0], "_ssgiHistory0", hw, hh, 1, GL_RGBA16F, GL_NEAREST) ||
        !SSGI_NewTarget(&ssgi.history[1], "_ssgiHistory1", hw, hh, 1, GL_RGBA16F, GL_NEAREST) ||
        // light: no alpha, and filtered, read by the main pass where its pixel was
        !SSGI_NewTarget(&ssgi.result, "_ssgiResult", w, h, 1, GL_R11F_G11F_B10F, GL_LINEAR)) {
        SSGI_DeleteTargets();
        ssgi.targetsFailed = qtrue;
        return qfalse;
    }

    ssgi.width = w;
    ssgi.height = h;
    ssgi.lowWidth = hw;
    ssgi.lowHeight = hh;
    ssgi.scale = scale;
    return qtrue;
}

void R_SsgiShutdown(void) {
    int i;

    SSGI_DeleteTargets();

    if (ssgi.glTried && !ssgi.glFailed) {
        GL_UseProgram(0);
        for (i = 0; i < SGP_COUNT; i++) {
            if (ssgi.programs[i].program)
                qglDeleteProgram(ssgi.programs[i].program);
        }
        if (ssgi.vao)
            qglDeleteVertexArrays(1, &ssgi.vao);
    }
    if (ssgi.queries[0])
        qglDeleteQueries(SSGI_QUERIES, ssgi.queries);

    Com_Memset(&ssgi, 0, sizeof(ssgi));
}

static int SSGI_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static qboolean SSGI_TimerBegin(void) {
    int i;

    if (!r_ssgiProfile->integer)
        return qfalse;
    if (!ssgi.queries[0])
        qglGenQueries(SSGI_QUERIES, ssgi.queries);

    for (i = 0; i < SSGI_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!ssgi.queryPending[i])
            continue;
        qglGetQueryObjectiv(ssgi.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(ssgi.queries[i], GL_QUERY_RESULT, &elapsed);
        ssgi.queryPending[i] = qfalse;
        if (ssgi.numSamples < SSGI_SAMPLES)
            ssgi.samples[ssgi.numSamples++] = elapsed / 1.0e6f;
    }

    if (ssgi.numSamples >= MIN(r_ssgiProfile->integer, SSGI_SAMPLES)) {
        float sum = 0.0f;

        for (i = 0; i < ssgi.numSamples; i++)
            sum += ssgi.samples[i];
        qsort(ssgi.samples, ssgi.numSamples, sizeof(ssgi.samples[0]), SSGI_CompareFloats);
        ri.Printf(PRINT_ALL, "ssgi: %.3f ms mean, %.3f ms median, %.3f ms p99, %.3f ms worst over %d frames (quality %d, %dx%d, gather %dx%d)\n",
                  sum / ssgi.numSamples, ssgi.samples[ssgi.numSamples / 2],
                  ssgi.samples[MIN(ssgi.numSamples - 1, (ssgi.numSamples * 99) / 100)], ssgi.samples[ssgi.numSamples - 1],
                  ssgi.numSamples, r_ssgiQuality->integer, ssgi.width, ssgi.height, ssgi.lowWidth, ssgi.lowHeight);
        ssgi.numSamples = 0;
    }

    if (ssgi.queryPending[ssgi.queryIndex])
        return qfalse;
    qglBeginQuery(GL_TIME_ELAPSED, ssgi.queries[ssgi.queryIndex]);
    return qtrue;
}

static void SSGI_TimerEnd(void) {
    qglEndQuery(GL_TIME_ELAPSED);
    ssgi.queryPending[ssgi.queryIndex] = qtrue;
    ssgi.queryIndex = (ssgi.queryIndex + 1) % SSGI_QUERIES;
}

static void SSGI_Draw(ssgiTarget_t* t) {
    FBO_Bind(&t->fbo);
    qglViewport(0, 0, t->fbo.width, t->fbo.height);
    qglScissor(0, 0, t->fbo.width, t->fbo.height);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
}

/* the axes of the view as the shaders take them: x right, y up, z forward */
static void SSGI_ViewAxes(vec3_t right, vec3_t up, vec3_t forward) {
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    VectorCopy(backEnd.viewParms.or.axis[2], up);
    VectorCopy(backEnd.viewParms.or.axis[0], forward);
}

/*
Whether this frame wants the indirect light at all: r_ssgi latched on (the
main pass has its permutation), r_ssgi 2 in a demo, and a strength.
*/
static qboolean SSGI_Wanted(void) {
    return r_ssgi->integer && R_EffectActive(r_ssgi) && r_ssgiStrength->value > 0.0f && !ssgi.glFailed && !ssgi.targetsFailed;
}

/*
The view the post process ran for and the result belongs to: the main view,
drawn into the render FBO over the whole of it, with the world in it.
*/
static qboolean SSGI_MainView(void) {
    if (backEnd.viewParms.isPortal || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || !tr.world)
        return qfalse;
    return backEnd.viewParms.viewportX == 0 && backEnd.viewParms.viewportY == 0 &&
           backEnd.viewParms.viewportWidth == glConfig.vidWidth && backEnd.viewParms.viewportHeight == glConfig.vidHeight;
}

/*
The exposure the frame is about to be shown with, so the gather knows what
looks bright on screen: the frame times it is 1 where the screen is white.
The same as tonemap_fp.glsl applies (and FX-40's LF_Exposure in
tr_lensflare.c), split in two: the part known here is returned; with
r_toneMap the rest is the average level the tone mapper reads from its
levels image (the scene's, last frame's, with r_autoExposure; fixed without
it), which only the GPU has.  tone gets x the average level's linear value
over the white point's, yz the auto exposure range, w 1 when the levels
image is to be read (its texture in *levelsTex).

Under the canonical cine preset (r_hdr, r_toneMap, r_autoExposure,
r_cameraExposure 1) the whole exposure is 0.06 to 1 depending on the scene;
taking 2^r_cameraExposure alone (2) called mid tones near white there.
*/
static float SSGI_Exposure(vec4_t tone, GLuint* levelsTex) {
    VectorSet4(tone, 1.0f, 0.0f, 0.0f, 0.0f);
    *levelsTex = 0;
    if (!r_hdr->integer)
        return 1.0f;
    if (r_toneMap->integer || r_forceToneMap->integer) {
        qboolean autoExposure = r_autoExposure->integer || r_forceAutoExposure->integer;
        image_t* levels = autoExposure ? tr.calcLevelsImage : tr.fixedLevelsImage;
        // white on screen: the exposed scene at the top level (tonemap_vp.glsl)
        float white = backEnd.refdef.toneMinAvgMaxLinear[2];

        if (levels && white > 0.0f) {
            VectorSet4(tone, backEnd.refdef.toneMinAvgMaxLinear[1] / white, backEnd.refdef.autoExposureMinMax[0],
                       backEnd.refdef.autoExposureMinMax[1], 1.0f);
            *levelsTex = levels->texnum;
        }
        return powf(2.0f, r_cameraExposure->value - (autoExposure ? 1.0f : 0.0f));
    }
    if (r_cameraExposure->value != 0.0f)
        return powf(2.0f, r_cameraExposure->value);
    return 1.0f;
}

/*
In the post process of the main view, after the reflections, before smoke,
haze and tone mapping: the scene is lit, its depth is resolved into
tr.renderDepthImage.  Gathers this frame's indirect light into ssgi.result
for the main pass of the next frame.
*/
void RB_SsgiPost(FBO_t* fbo, ivec4_t box) {
    vec3_t right, up, forward, delta;
    vec4_t tone;
    float tanX, tanY, zNear, zFar, radius, exposure, m[3][4];
    int quality, slices, steps, cur, prev, i;
    qboolean timing, temporal, motion;
    GLuint motionTex, levelsTex;
    ssgiProgram_t* p;

    if (!r_ssgi->integer)
        return;
    if (!SSGI_Wanted()) {
        ssgi.resultValid = qfalse;
        ssgi.historyValid = qfalse;
        return;
    }
    // a smaller world view (a picture in picture) leaves the result alone
    if (!fbo || !SSGI_MainView() || box[2] <= 0 || box[3] <= 0)
        return;
    // one main view a frame: a second one has no history of its own
    if (ssgi.lastFrame == tr.frameCount)
        return;
    // quality 0 gathers at a quarter of the resolution, the others at half
    quality = (int)Com_Clamp(0, 2, r_ssgiQuality->integer);
    if (!SSGI_InitGL() || !SSGI_EnsureTargets(quality == 0 ? 4 : 2))
        return;
    if (box[2] != ssgi.width || box[3] != ssgi.height)
        return;

    timing = SSGI_TimerBegin();

    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    zNear = r_znear->value;
    zFar = backEnd.viewParms.zFar;
    SSGI_ViewAxes(right, up, forward);

    // a cut (seek, teleport, a new player followed) has no history
    VectorSubtract(backEnd.viewParms.or.origin, ssgi.prevOrigin, delta);
    temporal = ssgi.historyValid && ssgi.lastFrame == tr.frameCount - 1 && VectorLength(delta) < SSGI_CUT_DISTANCE &&
               DotProduct(forward, ssgi.prevAxis[2]) > 0.5f;
    ssgi.lastFrame = tr.frameCount;
    ssgi.frame++;

    /* 1: the lit frame at low resolution, and its mips */
    FBO_FastBlit(fbo, box, &ssgi.light.fbo, NULL, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    qglGenerateTextureMipmapEXT(ssgi.light.tex, GL_TEXTURE_2D);

    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(ssgi.vao);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    SSGI_Bind(SGTMU_DEPTH, tr.renderDepthImage->texnum);

#define SSGI_COMMON(prog)                                                                       \
    do {                                                                                        \
        GL_UseProgram((prog)->program);                                                         \
        SSGI_SetVec4((prog), SGU_PROJ, tanX, tanY, zFar / zNear, zFar);                         \
        SSGI_SetVec4((prog), SGU_TEXSIZE, ssgi.lowWidth, ssgi.lowHeight, ssgi.width, ssgi.height); \
    } while (0)

    /* 2: distance and normal at low resolution */
    p = &ssgi.programs[SGP_GEO];
    SSGI_COMMON(p);
    SSGI_SetVec4(p, SGU_PARAMS, (float)ssgi.scale, 0.0f, 0.0f, 0.0f);
    SSGI_Draw(&ssgi.geo);

    /* 3: the gather */
    switch (quality) {
        case 0:
            // a quarter of the pixels: affords the samples of quality 1
            slices = 2;
            steps = 8;
            break;
        case 2:
            slices = 3;
            steps = 10;
            break;
        default:
            slices = 2;
            steps = 8;
            break;
    }
    radius = Com_Clamp(32.0f, 512.0f, r_ssgiRadius->value);
    SSGI_Bind(SGTMU_GEO, ssgi.geo.tex);
    SSGI_Bind(SGTMU_LIGHT, ssgi.light.tex);
    p = &ssgi.programs[SGP_TRACE];
    SSGI_COMMON(p);
    SSGI_SetVec4(p, SGU_PARAMS, radius, (float)slices, (float)steps, 0.6f * ssgi.lowHeight);
    // R2 sequence: every frame a new, evenly spread shift of the noise; the
    // exposure the frame gets after this (SSGI_Exposure, with the tone
    // mapper's auto exposure) so the shader knows what looks bright on screen
    exposure = SSGI_Exposure(tone, &levelsTex);
    SSGI_SetVec4(p, SGU_PARAMS2, fmodf(ssgi.frame * 0.7548776662f, 1.0f), fmodf(ssgi.frame * 0.5698402910f, 1.0f), 0.0f,
                 exposure);
    SSGI_SetVec4(p, SGU_TONE, tone[0], tone[1], tone[2], tone[3]);
    if (levelsTex)
        SSGI_Bind(SGTMU_LEVELS, levelsTex);
    SSGI_Draw(&ssgi.trace);

    /* 4: temporal accumulation */
    prev = ssgi.current;
    cur = ssgi.current ^ 1;
    VectorSubtract(backEnd.viewParms.or.origin, ssgi.prevOrigin, delta);
    for (i = 0; i < 3; i++) {
        // the axes of last frame's view, x right, y up, z forward
        const float* a = ssgi.prevAxis[i];
        m[i][0] = DotProduct(a, right);
        m[i][1] = DotProduct(a, up);
        m[i][2] = DotProduct(a, forward);
        m[i][3] = DotProduct(a, delta);
    }
    motionTex = R_TaaMotionTexture();
    motion = motionTex != 0;
    SSGI_Bind(SGTMU_INPUT, ssgi.trace.tex);
    SSGI_Bind(SGTMU_HISTORY, ssgi.history[prev].tex);
    SSGI_Bind(SGTMU_MOTION, motionTex);
    p = &ssgi.programs[SGP_TEMPORAL];
    SSGI_COMMON(p);
    SSGI_SetVec4(p, SGU_PARAMS, temporal ? 1.0f : 0.0f, SSGI_TEMPORAL, motion ? 1.0f : 0.0f, (float)ssgi.scale);
    SSGI_SetVec4(p, SGU_PARAMS2, ssgi.prevTanX, ssgi.prevTanY, 0.0f, 0.0f);
    SSGI_SetVec4(p, SGU_PREVX, m[0][0], m[0][1], m[0][2], m[0][3]);
    SSGI_SetVec4(p, SGU_PREVY, m[1][0], m[1][1], m[1][2], m[1][3]);
    SSGI_SetVec4(p, SGU_PREVZ, m[2][0], m[2][1], m[2][2], m[2][3]);
    SSGI_Draw(&ssgi.history[cur]);
    ssgi.current = cur;
    ssgi.historyValid = qtrue;

    /* 5: upsample to full resolution, with the strength */
    SSGI_Bind(SGTMU_INPUT, ssgi.history[cur].tex);
    p = &ssgi.programs[SGP_UPSAMPLE];
    SSGI_COMMON(p);
    SSGI_SetVec4(p, SGU_PARAMS, Com_Clamp(0.0f, 4.0f, r_ssgiStrength->value), (float)ssgi.scale, 0.0f, 0.0f);
    SSGI_Draw(&ssgi.result);

    // the camera of this result, for the next frame's reprojection
    VectorCopy(backEnd.viewParms.or.origin, ssgi.prevOrigin);
    VectorCopy(right, ssgi.prevAxis[0]);
    VectorCopy(up, ssgi.prevAxis[1]);
    VectorCopy(forward, ssgi.prevAxis[2]);
    ssgi.prevTanX = tanX;
    ssgi.prevTanY = tanY;
    ssgi.resultValid = qtrue;

    /* r_ssgiDebug 1: the indirect light alone, in place of the scene */
    if (r_ssgiDebug->integer == 1) {
        FBO_Bind(fbo);
        qglViewport(box[0], box[1], box[2], box[3]);
        qglScissor(box[0], box[1], box[2], box[3]);
        SSGI_Bind(SGTMU_INPUT, ssgi.result.tex);
        GL_UseProgram(ssgi.programs[SGP_SHOW].program);
        // the scene's alpha is what screen capture reads: leave it alone
        qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
        qglDrawArrays(GL_TRIANGLES, 0, 3);
        qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    }

#undef SSGI_COMMON

    qglBindVertexArray(0);

    if (timing)
        SSGI_TimerEnd();

    FBO_Bind(fbo);
    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
                backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
               backEnd.viewParms.viewportHeight);
}

/*
The main pass, first lit draw of a view: whether this view gets the light of
the last result, and the matrix that finds a fragment in it.  From the
fragment's window position (0..1 over the render target) and depth to the
result's uv, through the camera motion since:

    view   (x, y, 1, 1/z) = C (s, t, depth, 1), with 1/z linear in the depth,
    last   (x', y', z', w) = [R | T] (view),
    result (u w, v w, 0, w) = U (last).
*/
static void SSGI_BeginView(void) {
    vec3_t right, up, forward, delta;
    float tanX, tanY, zNear, zFar, rt[4][4], c[4][4], u[4][4], ur[4][4];
    int i, j, k;

    ssgi.viewFrame = tr.frameCount;
    ssgi.viewActive = qfalse;
    VectorCopy(backEnd.viewParms.or.origin, ssgi.viewOrigin);
    VectorCopy(backEnd.viewParms.or.axis[0], ssgi.viewForward);

    if (!ssgi.resultValid || !SSGI_Wanted() || !SSGI_MainView() || glState.currentFBO != tr.renderFbo)
        return;
    // the result is of the frame before, or there is nothing to follow
    if (ssgi.lastFrame != tr.frameCount - 1)
        return;
    VectorSubtract(backEnd.viewParms.or.origin, ssgi.prevOrigin, delta);
    SSGI_ViewAxes(right, up, forward);
    if (VectorLength(delta) >= SSGI_CUT_DISTANCE || DotProduct(forward, ssgi.prevAxis[2]) <= 0.5f)
        return;

    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    zNear = r_znear->value;
    zFar = backEnd.viewParms.zFar;

    Com_Memset(c, 0, sizeof(c));
    c[0][0] = 2.0f * tanX;
    c[0][3] = -tanX;
    c[1][1] = 2.0f * tanY;
    c[1][3] = -tanY;
    c[2][3] = 1.0f;
    c[3][2] = 1.0f / zFar - 1.0f / zNear;
    c[3][3] = 1.0f / zNear;

    Com_Memset(rt, 0, sizeof(rt));
    for (i = 0; i < 3; i++) {
        const float* a = ssgi.prevAxis[i];
        rt[i][0] = DotProduct(a, right);
        rt[i][1] = DotProduct(a, up);
        rt[i][2] = DotProduct(a, forward);
        rt[i][3] = DotProduct(a, delta);
    }
    rt[3][3] = 1.0f;

    Com_Memset(u, 0, sizeof(u));
    u[0][0] = 0.5f / ssgi.prevTanX;
    u[0][2] = 0.5f;
    u[1][1] = 0.5f / ssgi.prevTanY;
    u[1][2] = 0.5f;
    u[3][2] = 1.0f;

    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            ur[i][j] = 0.0f;
            for (k = 0; k < 4; k++)
                ur[i][j] += u[i][k] * rt[k][j];
        }
    }
    // column major, as GL takes it
    for (i = 0; i < 4; i++) {
        for (j = 0; j < 4; j++) {
            float sum = 0.0f;
            for (k = 0; k < 4; k++)
                sum += ur[i][k] * c[k][j];
            ssgi.reproject[j * 4 + i] = sum;
        }
    }

    ssgi.viewActive = qtrue;
}

/*
Whether a stage of the main pass takes the indirect light, and how: 0 not,
1 its texture is the light (a lightmap stage: the light is added to it, the
diffuse texture multiplies it after), 2 its texture is the surface's colour
(vertex or grid lit, and lightall: colour times the light).  Only light that
lights the surface's diffuse colour, on opaque surfaces of the main view;
dynamic lights, glows, blended and additive stages and the view weapon keep
theirs.
*/
static int SSGI_Stage(const shaderCommands_t* input, const shaderStage_t* pStage) {
    if (!input || !pStage || backEnd.depthFill || input->shader->sort > SS_OPAQUE || r_lightmap->integer)
        return 0;
    if (backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK))
        return 0;
    if (pStage->glslShaderGroup == tr.lightallShader)
        return (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) ? 2 : 0;
    if ((pStage->stateBits & GLS_DSTBLEND_BITS) == GLS_DSTBLEND_ONE)
        return 0;
    if (pStage->bundle[0].isLightmap)
        return 1;
    switch (pStage->rgbGen) {
        case CGEN_LIGHTING_DIFFUSE:
        case CGEN_EXACT_VERTEX:
        case CGEN_VERTEX:
        case CGEN_EXACT_VERTEX_LIT:
        case CGEN_VERTEX_LIT:
            return 2;
        default:
            return 0;
    }
}

/*
Before each draw of the main pass with generic or lightall: sets whether it
gets the indirect light.  The uniforms stay with the program, so every draw
says so, also those that get none (input NULL: a dynamic light pass).
*/
void RB_SsgiSetParams(shaderProgram_t* sp, const shaderCommands_t* input, const shaderStage_t* pStage) {
    vec4_t params;
    int kind;

    if (!r_ssgi->integer || backEnd.depthFill)
        return;

    kind = input ? SSGI_Stage(input, pStage) : 0;
    if (kind && (ssgi.viewFrame != tr.frameCount || !VectorCompare(ssgi.viewOrigin, backEnd.viewParms.or.origin) ||
                 !VectorCompare(ssgi.viewForward, backEnd.viewParms.or.axis[0]))) {
        SSGI_BeginView();
    }
    if (!ssgi.viewActive || glState.currentFBO != tr.renderFbo)
        kind = 0;

    VectorSet4(params, kind ? 1.0f : 0.0f, kind == 1 ? 1.0f : 0.0f, 0.0f, 0.0f);
    if (kind) {
        qglBindMultiTextureEXT(GL_TEXTURE0 + SSGI_TMU, GL_TEXTURE_2D, ssgi.result.tex);
        GLSL_SetUniformMat4(sp, UNIFORM_SSGIREPROJECT, ssgi.reproject);
    }
    GLSL_SetUniformVec4(sp, UNIFORM_SSGIPARAMS, params);
}
