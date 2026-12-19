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

// Liquid gore (FX-17): screen space fluid rendering for the blood of
// cg_gore, volumetric blood mist and wet stains.
//
// The cgame simulates the blood and sends what is on screen this frame as
// RT_FLUID ref entities (tr_types.h); only the wet films of the stains are
// kept here from frame to frame (the cgame sends the ones that changed, and
// only those rows are uploaded).  Between the opaque surfaces and the
// blended ones (like the missile smoke) the back end:
//
//   1. copies the scene colour and depth (refraction, reflections, and a
//      depth that is safe to read while drawing into the scene),
//   2. draws the wet films over the stains already on the walls and floors:
//      deferred decals that rebuild the surface from the depth, take the
//      stain's shape from its texture and add a liquid relief, gloss that
//      fades as it dries, reflections and highlights,
//   3. splats drops and lumps as noisy ellipsoids (stretched along their
//      velocity, squashed where they hit) into a depth target (nearest
//      surface) and a thickness target (summed chord lengths),
//   4. smooths that depth with a separable bilateral filter, which melts
//      neighbouring blobs into one surface and fills the gaps between them,
//   5. shades the surface: normals from the smoothed depth, the scene seen
//      through it with a Beer-Lambert absorption (thin edges clear light
//      red, thick parts dark), the light grid, dynamic lights, a fresnel
//      reflection of the cube map or (quality 2) of the screen, and writes
//      its depth so water and sprites behind it stay behind,
//   6. ray integrates the blood mist and the dye clouds in water: gaussian
//      volumes, integrated analytically up to the scene depth (quality 2
//      marches them through 3D noise), lit by the grid and dynamic lights.
//      The noise is a tileable 3D texture made here, three octaves in three
//      channels: one fetch where a hashed value noise took 24 hashes.
//
// cg_goreQuality (read here) 1: drops at half resolution, one smoothing
// iteration; 2: full resolution, two wider iterations, screen space
// reflections, noisy mist; 0 (FX-27): only the stains come (the cgame's
// cg_goreStainLayer), merged in the stain layer like the others and shaded
// matte: the scene is multiplied by what the blood lets through, so it is
// lit by the surface and overlaps do not darken twice.  r_fluidCaps (read
// only) tells the cgame this renderer takes RT_FLUID (1) and keeps the wet
// films (2); other renderers never set it.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_R32F
#define GL_R32F 0x822E
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP 0x8513
#endif
#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS 0x8B82
#endif

extern const char* fallbackShader_smoke_fullscreen_vp;
extern const char* fallbackShader_fluid_common_fp;
extern const char* fallbackShader_fluid_drop_vp;
extern const char* fallbackShader_fluid_drop_fp;
extern const char* fallbackShader_fluid_smooth_fp;
extern const char* fallbackShader_fluid_composite_fp;
extern const char* fallbackShader_fluid_mist_vp;
extern const char* fallbackShader_fluid_mist_fp;
extern const char* fallbackShader_fluid_wet_vp;
extern const char* fallbackShader_fluid_wet_fp;
extern const char* fallbackShader_fluid_stain_fp;

typedef void(APIENTRY* fluidUniform4fv_t)(GLint, GLsizei, const GLfloat*);
typedef void(APIENTRY* fluidBlendEquation_t)(GLenum);
typedef void(APIENTRY* fluidTexImage3D_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);

static fluidUniform4fv_t fUniform4fv;
static fluidBlendEquation_t fBlendEquation;
static fluidTexImage3D_t fTexImage3D;

#ifndef GL_FUNC_ADD
#define GL_FUNC_ADD 0x8006
#endif
#ifndef GL_MAX
#define GL_MAX 0x8008
#endif

cvar_t* r_fluidCaps;
cvar_t* r_fluidStats;
cvar_t* r_wetness;
cvar_t* r_wetnessStrength;
cvar_t* r_wetnessDebug;
cvar_t* r_fluidSkip;
static cvar_t* cg_goreQuality;

#define FLUID_MAX_DROPS 2048
#define FLUID_MAX_MIST 1024  // FX-32: 512 filled up with a body's dissolving drops and dye in water
#define FLUID_MAX_WET 2048
#define FLUID_WET_GROUPS 32     // stain shapes (mask textures) at once
#define FLUID_DROP_TEXELS 4
#define FLUID_MIST_TEXELS 3
#define FLUID_WET_TEXELS 6       // FX-42: the sixth is how wet it leaves the surface (r_wetness)
#define FLUID_MAX_WATER 64       // FX-42: wet patches of water splashes a scene
#define FLUID_MAX_DLIGHTS 16
#define FLUID_TIMERS 4
#define FLUID_PASSES 5  // copy, stain layer, stain shading, drops, mist
#define FLUID_NOISE_SIZE 64     // the mist's noise texture, texels a side

// texture units: 7 and up are private to the effects that use them
enum {
    FTMU_DATA = 7,
    FTMU_DEPTH,
    FTMU_SCENE,
    FTMU_FLUID,
    FTMU_THICK,
    FTMU_GRID_AMBIENT,
    FTMU_GRID_DIRECTED,
    FTMU_GRID_DIR,
    FTMU_CUBE,
    FTMU_MASK,
    FTMU_MIST,
    FTMU_NOISE,
    FTMU_ORDER
};

enum {
    FU_DATA,
    FU_SCENEDEPTH,
    FU_SCENECOLOR,
    FU_FLUID,
    FU_THICK,
    FU_GRIDAMBIENT,
    FU_GRIDDIRECTED,
    FU_GRIDDIR,
    FU_CUBE,
    FU_MASK,
    FU_MIST,
    FU_NOISE,
    FU_ORDER,
    FU_MVP,
    FU_VIEWORIGIN,
    FU_VIEWFORWARD,
    FU_VIEWRIGHT,
    FU_VIEWUP,
    FU_VIEWINFO,
    FU_TAN,
    FU_RECT,
    FU_SMALLRECT,
    FU_TEXSIZE,
    FU_DIR,
    FU_FIRST,
    FU_LIGHTPARAMS,
    FU_GRIDSCALE,
    FU_GRIDOFFSET,
    FU_NUMDLIGHTS,
    FU_DLIGHTS,
    FU_DLIGHTCOLORS,
    FU_CUBEPARAMS,
    FU_PARAMS,
    FU_CLAMP,
    FU_PATCHES,
    FU_COUNT
};

static const char* fluidUniformNames[FU_COUNT] = {
    "u_Data", "u_SceneDepth", "u_SceneColor", "u_Fluid", "u_Thick", "u_GridAmbient", "u_GridDirected", "u_GridDir",
    "u_Cube", "u_Mask", "u_Mist", "u_Noise", "u_Order", "u_MVP", "u_ViewOrigin", "u_ViewForward", "u_ViewRight", "u_ViewUp", "u_ViewInfo",
    "u_Tan", "u_Rect", "u_SmallRect", "u_TexSize", "u_Dir", "u_First", "u_LightParams", "u_GridScale", "u_GridOffset",
    "u_NumDlights", "u_Dlights", "u_DlightColors", "u_CubeParams", "u_Params", "u_Clamp", "u_Patches"};

typedef struct {
    GLuint program;
    GLint loc[FU_COUNT];
} fluidProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} fluidTarget_t;

typedef struct {
    image_t* mask;
    int first, count;
} fluidWetGroup_t;

enum {
    FP_DROP_DEPTH,
    FP_DROP_THICK,
    FP_SMOOTH_FIRST,
    FP_SMOOTH,
    FP_COMPOSITE1,
    FP_COMPOSITE2,
    FP_DEPTH_WRITE,
    FP_MIST1,
    FP_MIST2,
    FP_MIST_COMPOSITE,
    FP_WET,
    FP_STAIN,
    FP_STAIN_MATTE,
    FP_WETNESS,
    FP_WATER_WET,
    FP_WETNESS_DEBUG,
    FP_COUNT
};

static struct {
    // front end: what the cgame added for the scene being built
    int numDrops, numMist;
    float drops[FLUID_MAX_DROPS * FLUID_DROP_TEXELS * 4];
    float mist[FLUID_MAX_MIST * FLUID_MIST_TEXELS * 4];
    qboolean wetScene;  // the cgame asked for the wet films in this scene
    // FX-42: this scene's wet patches of water splashes: origin + radius,
    // normal + wetness
    int numWater;
    float water[FLUID_MAX_WATER * 2 * 4];

    // the wet films, kept from frame to frame in the cgame's slots: a row
    // of FLUID_WET_TEXELS texels each, its shape (NULL: free) and how far
    // its quad reaches from its centre
    float wetRows[FLUID_MAX_WET * FLUID_WET_TEXELS * 4];
    image_t* wetMask[FLUID_MAX_WET];
    // FX-42: the films that leave the surface under them wet, and how many
    byte wetSurf[FLUID_MAX_WET];
    int numWetSurf;
    float wetReach[FLUID_MAX_WET], wetBox[FLUID_MAX_WET];
    int numWetLive;
    // rows changed since the last upload (wetDirtyMax < wetDirtyMin: none),
    // and whether a film came, went or changed shape
    byte wetDirty[FLUID_MAX_WET];
    int wetDirtyMin, wetDirtyMax;
    qboolean wetOrderDirty, wetUploadAll;
    // the live films grouped by shape: one draw a shape
    float wetOrder[FLUID_MAX_WET];
    int wetOrderCount, numWetGroups;
    fluidWetGroup_t wetGroups[FLUID_WET_GROUPS];

    // back end: the last world scene's
    qboolean framePending;
    int frameQuality;
    int frameDrops, frameMist, frameWet;
    float frameDropData[FLUID_MAX_DROPS * FLUID_DROP_TEXELS * 4];
    float frameMistData[FLUID_MAX_MIST * FLUID_MIST_TEXELS * 4];
    vec3_t frameCenter;   // where the blood is, for the cube map
    // FX-42: the wetness mask of the main view (r_wetness)
    int frameWetSurf, frameWater;
    float frameWaterData[FLUID_MAX_WATER * 2 * 4];
    fluidTarget_t wetness;
    int wetnessWidth, wetnessHeight;
    qboolean wetnessActive;
    qboolean frameCenterWet;  // stains only: theirs, those in view

    qboolean glTried, glFailed;
    fluidProgram_t programs[FP_COUNT];
    GLuint vao;
    GLuint dropTex, mistTex, wetTex, wetOrderTex;
    GLuint noiseTex;

    // full resolution copies of the scene
    int copyWidth, copyHeight;
    GLuint copyColor, copyDepth;
    FBO_t copyFbo;

    // drop targets at 1/divisor resolution
    int divisor, smallWidth, smallHeight;
    GLuint zbuf;
    fluidTarget_t depth, thick, smooth[2];

    // mist at half resolution
    int mistWidth, mistHeight;
    fluidTarget_t mistTarget;

    // the stain layer, full resolution
    fluidTarget_t stain;

    // r_fluidStats: one query per pass (copy, stain layer, stain shading,
    // drops, mist) a frame
    GLuint timer[FLUID_TIMERS][FLUID_PASSES];
    int timerFrame;
    qboolean timerRunning, timing;
    double statSum, statMax, statPass[FLUID_PASSES];
    int statFrames, statLast, statDrops, statMist, statWet;
    // and the CPU time the stains take here a frame (front and back end),
    // the stain rows uploaded
    double statCpuUs, statCpuSum, statCpuMax;
    int statRows, statRowsSum, statFrames2, statLast2;
} fluid;

/* r_fluidStats: microseconds of CPU, for the stains' own time here */
static double Fluid_Us(void) {
    return r_fluidStats && r_fluidStats->integer ? (double)SDL_GetPerformanceCounter() * 1.0e6 / (double)SDL_GetPerformanceFrequency() : 0.0;
}

/*
=============================================================================

Setup

=============================================================================
*/

void R_FluidInit(void) {
    qboolean ok;

    r_fluidCaps = ri.Cvar_Get("r_fluidCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_fluidCaps, "Not 0 when this renderer draws liquid gore (cg_goreQuality 1 and 2): screen space fluid blood, volumetric blood mist and wet stains; 2 is set when it keeps the wet stains from frame to frame (the cgame sends what changed). Read only.");
    r_fluidStats = ri.Cvar_Get("r_fluidStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_fluidStats, "1: print the GPU time of the liquid gore passes (cg_goreQuality) and the CPU time the stains take in the renderer once a second, 2: also every frame.");
    r_fluidSkip = ri.Cvar_Get("r_fluidSkip", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_fluidSkip, "Debugging the liquid gore: leave out the stains (1), the drops (2), the mist (4), shade the stains' gloss to the last drop (8, as before FX-27), or a sum of them.");
    cg_goreQuality = ri.Cvar_Get("cg_goreQuality", "1", CVAR_ARCHIVE);

    Com_Memset(&fluid, 0, sizeof(fluid));

    fUniform4fv = (fluidUniform4fv_t)SDL_GL_GetProcAddress("glUniform4fv");
    fBlendEquation = (fluidBlendEquation_t)SDL_GL_GetProcAddress("glBlendEquation");
    fTexImage3D = (fluidTexImage3D_t)SDL_GL_GetProcAddress("glTexImage3D");

    ok = glRefConfig.framebufferObject && glRefConfig.framebufferBlit && qglesMajorVersion == 0 &&
         QGL_VERSION_ATLEAST(3, 2) && r_postProcess->integer && fUniform4fv && fBlendEquation && fTexImage3D;
    ri.Cvar_Set("r_fluidCaps", ok ? "3" : "0");
}

static void Fluid_DeleteTarget(fluidTarget_t* t) {
    if (glState.currentFBO == &t->fbo)
        FBO_Bind(NULL);
    if (t->tex)
        qglDeleteTextures(1, &t->tex);
    if (t->fbo.frameBuffer)
        qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
    Com_Memset(t, 0, sizeof(*t));
}

static void Fluid_DeleteTargets(void) {
    if (glState.currentFBO == &fluid.copyFbo)
        FBO_Bind(NULL);
    if (fluid.copyColor)
        qglDeleteTextures(1, &fluid.copyColor);
    if (fluid.copyDepth)
        qglDeleteTextures(1, &fluid.copyDepth);
    if (fluid.copyFbo.frameBuffer)
        qglDeleteFramebuffers(1, &fluid.copyFbo.frameBuffer);
    Com_Memset(&fluid.copyFbo, 0, sizeof(fluid.copyFbo));
    fluid.copyColor = fluid.copyDepth = 0;
    fluid.copyWidth = fluid.copyHeight = 0;

    Fluid_DeleteTarget(&fluid.depth);
    Fluid_DeleteTarget(&fluid.thick);
    Fluid_DeleteTarget(&fluid.smooth[0]);
    Fluid_DeleteTarget(&fluid.smooth[1]);
    if (fluid.zbuf)
        qglDeleteTextures(1, &fluid.zbuf);
    fluid.zbuf = 0;
    fluid.smallWidth = fluid.smallHeight = fluid.divisor = 0;

    Fluid_DeleteTarget(&fluid.mistTarget);
    fluid.mistWidth = fluid.mistHeight = 0;
    Fluid_DeleteTarget(&fluid.stain);
}

void R_FluidShutdown(void) {
    int i;

    if (fluid.glTried) {
        GL_UseProgram(0);
        for (i = 0; i < FP_COUNT; i++) {
            if (fluid.programs[i].program)
                qglDeleteProgram(fluid.programs[i].program);
        }
        if (fluid.vao)
            qglDeleteVertexArrays(1, &fluid.vao);
        if (fluid.dropTex)
            qglDeleteTextures(1, &fluid.dropTex);
        if (fluid.mistTex)
            qglDeleteTextures(1, &fluid.mistTex);
        if (fluid.wetTex)
            qglDeleteTextures(1, &fluid.wetTex);
        if (fluid.wetOrderTex)
            qglDeleteTextures(1, &fluid.wetOrderTex);
        if (fluid.noiseTex)
            qglDeleteTextures(1, &fluid.noiseTex);
        Fluid_DeleteTargets();
        Fluid_DeleteTarget(&fluid.wetness);
        if (fluid.timer[0][0])
            qglDeleteQueries(FLUID_TIMERS * FLUID_PASSES, &fluid.timer[0][0]);
    }
    Com_Memset(&fluid, 0, sizeof(fluid));
    if (r_fluidCaps)
        ri.Cvar_Set("r_fluidCaps", "0");
}

static void Fluid_Bind(int unit, GLenum target, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, target, tex);
}

static GLuint Fluid_NewTexture(GLint filter) {
    GLuint tex;

    qglGenTextures(1, &tex);
    Fluid_Bind(FTMU_DATA, GL_TEXTURE_2D, tex);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

static GLuint Fluid_Compile(GLenum type, const char* header, const char* common, const char* source, const char* name) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[3];
    GLint status = 0;

    strings[0] = header;
    strings[1] = common;
    strings[2] = source;
    qglShaderSource(shader, 3, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetShaderInfoLog(shader, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "fluid shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean Fluid_Link(fluidProgram_t* p, const char* name, const char* defines, const char* vs, const char* fs) {
    char header[512];
    GLuint v, f;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s\n", defines);

    v = Fluid_Compile(GL_VERTEX_SHADER, header, fallbackShader_fluid_common_fp, vs, name);
    if (!v)
        return qfalse;
    f = Fluid_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_fluid_common_fp, fs, name);
    if (!f) {
        qglDeleteShader(v);
        return qfalse;
    }
    p->program = qglCreateProgram();
    qglAttachShader(p->program, v);
    qglAttachShader(p->program, f);
    qglLinkProgram(p->program);
    qglDetachShader(p->program, v);
    qglDetachShader(p->program, f);
    qglDeleteShader(v);
    qglDeleteShader(f);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "fluid program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }
    for (i = 0; i < FU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, fluidUniformNames[i]);

    // samplers keep fixed units
    GL_UseProgram(p->program);
    if (p->loc[FU_DATA] >= 0) qglUniform1i(p->loc[FU_DATA], FTMU_DATA);
    if (p->loc[FU_SCENEDEPTH] >= 0) qglUniform1i(p->loc[FU_SCENEDEPTH], FTMU_DEPTH);
    if (p->loc[FU_SCENECOLOR] >= 0) qglUniform1i(p->loc[FU_SCENECOLOR], FTMU_SCENE);
    if (p->loc[FU_FLUID] >= 0) qglUniform1i(p->loc[FU_FLUID], FTMU_FLUID);
    if (p->loc[FU_THICK] >= 0) qglUniform1i(p->loc[FU_THICK], FTMU_THICK);
    if (p->loc[FU_GRIDAMBIENT] >= 0) qglUniform1i(p->loc[FU_GRIDAMBIENT], FTMU_GRID_AMBIENT);
    if (p->loc[FU_GRIDDIRECTED] >= 0) qglUniform1i(p->loc[FU_GRIDDIRECTED], FTMU_GRID_DIRECTED);
    if (p->loc[FU_GRIDDIR] >= 0) qglUniform1i(p->loc[FU_GRIDDIR], FTMU_GRID_DIR);
    if (p->loc[FU_CUBE] >= 0) qglUniform1i(p->loc[FU_CUBE], FTMU_CUBE);
    if (p->loc[FU_MASK] >= 0) qglUniform1i(p->loc[FU_MASK], FTMU_MASK);
    if (p->loc[FU_MIST] >= 0) qglUniform1i(p->loc[FU_MIST], FTMU_MIST);
    if (p->loc[FU_NOISE] >= 0) qglUniform1i(p->loc[FU_NOISE], FTMU_NOISE);
    if (p->loc[FU_ORDER] >= 0) qglUniform1i(p->loc[FU_ORDER], FTMU_ORDER);
    return qtrue;
}

static void Fluid_Vec4(const fluidProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void Fluid_Vec3(const fluidProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void Fluid_Int(const fluidProgram_t* p, int u, int v) {
    if (p->loc[u] >= 0)
        qglUniform1i(p->loc[u], v);
}

static unsigned int Fluid_Hash(int x, int y, int z, int c) {
    unsigned int h = (unsigned int)x * 0x8DA6B343u ^ (unsigned int)y * 0xD8163841u ^ (unsigned int)z * 0xCB1AB31Fu ^
                     (unsigned int)(c + 1) * 0x9E3779B1u;

    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

/*
The mist's noise: value noise like the hashed one it replaces (random values
on a lattice, smoothstep between them), tileable, an octave in each of r, g
and b with 16, 32 and 64 lattice cells across the tile (4, 2 and 1 texels a
cell; trilinear filtering does the rest). The shader reads all three at once.
*/
static GLuint Fluid_NoiseTexture(void) {
    const int n = FLUID_NOISE_SIZE;
    byte* data = ri.Hunk_AllocateTempMemory(n * n * n * 4);
    GLuint tex;
    int c, x, y, z;

    for (c = 0; c < 3; c++) {
        int cell = 4 >> c, period = n / cell;

        for (z = 0; z < n; z++) {
            for (y = 0; y < n; y++) {
                for (x = 0; x < n; x++) {
                    int p[3] = {x, y, z}, i0[3], i1[3], k;
                    float f[3], v = 0.0f;

                    for (k = 0; k < 3; k++) {
                        i0[k] = p[k] / cell;
                        i1[k] = (i0[k] + 1) % period;
                        f[k] = (float)(p[k] % cell) / cell;
                        f[k] = f[k] * f[k] * (3.0f - 2.0f * f[k]);
                    }
                    for (k = 0; k < 8; k++) {
                        float w = ((k & 1) ? f[0] : 1.0f - f[0]) * ((k & 2) ? f[1] : 1.0f - f[1]) *
                                  ((k & 4) ? f[2] : 1.0f - f[2]);

                        if (w > 0.0f)
                            v += w * (Fluid_Hash((k & 1) ? i1[0] : i0[0], (k & 2) ? i1[1] : i0[1], (k & 4) ? i1[2] : i0[2], c) & 0xFFFF) /
                                 65535.0f;
                    }
                    data[((z * n + y) * n + x) * 4 + c] = (byte)(v * 255.0f + 0.5f);
                }
            }
        }
    }
    for (x = 0; x < n * n * n; x++)
        data[x * 4 + 3] = 255;

    qglGenTextures(1, &tex);
    Fluid_Bind(FTMU_NOISE, GL_TEXTURE_3D, tex);
    qglTextureParameteriEXT(tex, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(tex, GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(tex, GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    qglTextureParameteriEXT(tex, GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    qglTextureParameteriEXT(tex, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
    // no DSA form of glTexImage3D in the loader: the unit's binding takes it
    // (as Smoke_Upload3D), and with real DSA the active unit goes back to 0
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0 + FTMU_NOISE);
    fTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, n, n, n, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0);
    ri.Hunk_FreeTempMemory(data);
    return tex;
}

static qboolean Fluid_InitGL(void) {
    static const struct {
        int index;
        const char* name;
        const char* defines;
        const char** vs;
        const char** fs;
    } list[] = {
        {FP_DROP_DEPTH, "fluid_drop_depth", "#define DEPTH_PASS", &fallbackShader_fluid_drop_vp, &fallbackShader_fluid_drop_fp},
        {FP_DROP_THICK, "fluid_drop_thick", "#define THICK_PASS", &fallbackShader_fluid_drop_vp, &fallbackShader_fluid_drop_fp},
        {FP_SMOOTH_FIRST, "fluid_smooth_first", "#define FIRST_PASS", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_smooth_fp},
        {FP_SMOOTH, "fluid_smooth", "", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_smooth_fp},
        {FP_COMPOSITE1, "fluid_composite", "", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_composite_fp},
        {FP_COMPOSITE2, "fluid_composite_hq", "#define HIGH_QUALITY", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_composite_fp},
        {FP_DEPTH_WRITE, "fluid_depth_write", "#define DEPTH_ONLY", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_composite_fp},
        {FP_MIST1, "fluid_mist", "", &fallbackShader_fluid_mist_vp, &fallbackShader_fluid_mist_fp},
        {FP_MIST2, "fluid_mist_hq", "#define HIGH_QUALITY", &fallbackShader_fluid_mist_vp, &fallbackShader_fluid_mist_fp},
        {FP_MIST_COMPOSITE, "fluid_mist_composite", "#define MIST_COMPOSITE", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_smooth_fp},
        {FP_WET, "fluid_wet", "", &fallbackShader_fluid_wet_vp, &fallbackShader_fluid_wet_fp},
        {FP_STAIN, "fluid_stain", "", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_stain_fp},
        {FP_STAIN_MATTE, "fluid_stain_matte", "#define FLUID_MATTE", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_stain_fp},
        {FP_WETNESS, "fluid_wetness", "#define WETNESS_MASK", &fallbackShader_fluid_wet_vp, &fallbackShader_fluid_wet_fp},
        {FP_WATER_WET, "fluid_water_wet", "#define WATER_PATCH", &fallbackShader_fluid_wet_vp, &fallbackShader_fluid_wet_fp},
        {FP_WETNESS_DEBUG, "fluid_wetness_debug", "#define WETNESS_DEBUG", &fallbackShader_smoke_fullscreen_vp, &fallbackShader_fluid_stain_fp},
    };
    int i;

    if (fluid.glTried)
        return !fluid.glFailed;
    fluid.glTried = qtrue;

    for (i = 0; i < (int)ARRAY_LEN(list); i++) {
        if (!Fluid_Link(&fluid.programs[list[i].index], list[i].name, list[i].defines, *list[i].vs, *list[i].fs)) {
            fluid.glFailed = qtrue;
            ri.Cvar_Set("r_fluidCaps", "0");
            ri.Printf(PRINT_WARNING, "liquid gore shaders failed: the cgame falls back to sprites\n");
            return qfalse;
        }
    }
    GL_UseProgram(0);

    qglGenVertexArrays(1, &fluid.vao);

    fluid.dropTex = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.dropTex, GL_TEXTURE_2D, 0, GL_RGBA32F, FLUID_DROP_TEXELS, FLUID_MAX_DROPS, 0, GL_RGBA, GL_FLOAT, NULL);
    fluid.mistTex = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.mistTex, GL_TEXTURE_2D, 0, GL_RGBA32F, FLUID_MIST_TEXELS, FLUID_MAX_MIST, 0, GL_RGBA, GL_FLOAT, NULL);
    fluid.wetTex = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.wetTex, GL_TEXTURE_2D, 0, GL_RGBA32F, FLUID_WET_TEXELS, FLUID_MAX_WET, 0, GL_RGBA, GL_FLOAT, NULL);
    fluid.wetOrderTex = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.wetOrderTex, GL_TEXTURE_2D, 0, GL_R32F, FLUID_MAX_WET, 1, 0, GL_RED, GL_FLOAT, NULL);
    // the films kept so far go up whole into the new texture
    fluid.wetUploadAll = fluid.wetOrderDirty = qtrue;
    fluid.noiseTex = Fluid_NoiseTexture();

    {
        // a driver can have the entry point and still count nothing (Apple's
        // OpenGL reports 0 bits): r_fluidStats then shows no GPU time
        typedef void(APIENTRY * getQueryiv_t)(GLenum, GLenum, GLint*);
        getQueryiv_t getQueryiv = (getQueryiv_t)SDL_GL_GetProcAddress("glGetQueryiv");
        GLint bits = 0;

        if (getQueryiv)
            getQueryiv(GL_TIME_ELAPSED, 0x8864 /* GL_QUERY_COUNTER_BITS */, &bits);
        if (bits > 0)
            qglGenQueries(FLUID_TIMERS * FLUID_PASSES, &fluid.timer[0][0]);
        else
            ri.Printf(PRINT_DEVELOPER, "fluid: no GPU timer queries on this driver, r_fluidStats shows no GPU time\n");
    }
    return qtrue;
}

static qboolean Fluid_InitFbo(FBO_t* fbo, const char* name, int w, int h, GLuint color, GLuint depth) {
    GLenum status;

    Com_Memset(fbo, 0, sizeof(*fbo));
    // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
    Q_strncpyz(fbo->name, name, sizeof(fbo->name));
    fbo->index = -1;
    fbo->width = w;
    fbo->height = h;
    qglGenFramebuffers(1, &fbo->frameBuffer);
    if (color)
        qglNamedFramebufferTexture2DEXT(fbo->frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (depth)
        qglNamedFramebufferTexture2DEXT(fbo->frameBuffer, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    status = qglCheckNamedFramebufferStatusEXT(fbo->frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "fluid target %s incomplete (0x%x)\n", name, status);
        return qfalse;
    }
    return qtrue;
}

static qboolean Fluid_InitTarget(fluidTarget_t* t, const char* name, int w, int h, GLint format, GLenum type, GLint filter, GLuint depth) {
    t->tex = Fluid_NewTexture(filter);
    qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, 0, format, w, h, 0, format == GL_R32F ? GL_RED : GL_RGBA, type, NULL);
    return Fluid_InitFbo(&t->fbo, name, w, h, t->tex, depth);
}

static qboolean Fluid_EnsureTargets(int divisor) {
    int w = glConfig.vidWidth, h = glConfig.vidHeight;
    int sw = w / divisor, sh = h / divisor;
    qboolean ok = qtrue;

    if (fluid.copyWidth == w && fluid.copyHeight == h && fluid.divisor == divisor && fluid.copyFbo.frameBuffer)
        return qtrue;

    Fluid_DeleteTargets();

    fluid.copyColor = Fluid_NewTexture(GL_LINEAR);
    qglTextureImage2DEXT(fluid.copyColor, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    fluid.copyDepth = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.copyDepth, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    ok &= Fluid_InitFbo(&fluid.copyFbo, "_fluidCopy", w, h, fluid.copyColor, fluid.copyDepth);

    fluid.zbuf = Fluid_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(fluid.zbuf, GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, sw, sh, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL);
    ok &= Fluid_InitTarget(&fluid.depth, "_fluidDepth", sw, sh, GL_R32F, GL_FLOAT, GL_NEAREST, fluid.zbuf);
    ok &= Fluid_InitTarget(&fluid.thick, "_fluidThick", sw, sh, GL_RGBA16F, GL_HALF_FLOAT, GL_NEAREST, 0);
    ok &= Fluid_InitTarget(&fluid.smooth[0], "_fluidSmooth0", sw, sh, GL_RGBA32F, GL_FLOAT, GL_NEAREST, 0);
    ok &= Fluid_InitTarget(&fluid.smooth[1], "_fluidSmooth1", sw, sh, GL_RGBA32F, GL_FLOAT, GL_NEAREST, 0);

    fluid.mistWidth = w / 2;
    fluid.mistHeight = h / 2;
    ok &= Fluid_InitTarget(&fluid.mistTarget, "_fluidMist", fluid.mistWidth, fluid.mistHeight, GL_RGBA16F, GL_HALF_FLOAT, GL_LINEAR, 0);
    ok &= Fluid_InitTarget(&fluid.stain, "_fluidStain", w, h, GL_RGBA16F, GL_HALF_FLOAT, GL_NEAREST, 0);

    if (!ok) {
        Fluid_DeleteTargets();
        return qfalse;
    }
    fluid.copyWidth = w;
    fluid.copyHeight = h;
    fluid.divisor = divisor;
    fluid.smallWidth = sw;
    fluid.smallHeight = sh;
    return qtrue;
}

/*
=============================================================================

Front end

=============================================================================
*/

static float Fluid_Byte(byte b) {
    return b * (1.0f / 255.0f);
}

void R_FluidAddEntity(const refEntity_t* ent) {
    float r = ent->radius;

    if (!r_fluidCaps || !r_fluidCaps->integer || r <= 0.0f)
        return;
    if (Q_isnan(ent->origin[0]) || Q_isnan(ent->origin[1]) || Q_isnan(ent->origin[2]))
        return;

    if (ent->frame == FLUID_DROP || ent->frame == FLUID_LUMP) {
        float* d;
        vec3_t vel, squash;
        float speed, elong, s;

        if (fluid.numDrops >= FLUID_MAX_DROPS)
            return;
        d = fluid.drops + fluid.numDrops * FLUID_DROP_TEXELS * 4;
        fluid.numDrops++;

        VectorCopy(ent->origin, d);
        d[3] = r;

        // stretched along the velocity, the volume kept (the shader thins
        // the other two axes)
        VectorCopy(ent->oldorigin, vel);
        speed = VectorNormalize(vel);
        if (speed < 0.001f)
            VectorSet(vel, 0, 0, 1);
        if (ent->frame == FLUID_LUMP)
            elong = 1.0f + MIN(speed * 0.0012f, 0.7f);
        else
            elong = 1.0f + MIN(speed * 0.004f, 2.6f);
        VectorCopy(vel, d + 4);
        d[7] = elong;

        // flattened along the squash direction
        VectorCopy(ent->axis[0], squash);
        s = VectorNormalize(squash);
        if (s < 0.001f)
            VectorSet(squash, 0, 0, 1);
        s = Com_Clamp(0.0f, 0.9f, s);
        VectorCopy(squash, d + 8);
        d[11] = 1.0f - s;

        d[12] = (float)(ent->skinNum & 1023) * 0.731f;
        d[13] = Fluid_Byte(ent->shaderRGBA[0]);
        d[14] = Fluid_Byte(ent->shaderRGBA[1]) + (ent->frame == FLUID_LUMP ? 1.0f : 0.0f);
        d[15] = ent->shaderTime;
        // amount scales the radius: a drop that is soaking in shrinks
        d[3] = r * (0.35f + 0.65f * Fluid_Byte(ent->shaderRGBA[3]));
    } else if (ent->frame == FLUID_MIST) {
        float* d;

        if (fluid.numMist >= FLUID_MAX_MIST)
            return;
        d = fluid.mist + fluid.numMist * FLUID_MIST_TEXELS * 4;
        fluid.numMist++;
        VectorCopy(ent->origin, d);
        d[3] = r;
        d[4] = Fluid_Byte(ent->shaderRGBA[0]);
        d[5] = Fluid_Byte(ent->shaderRGBA[1]);
        d[6] = Fluid_Byte(ent->shaderRGBA[2]);
        d[7] = Fluid_Byte(ent->shaderRGBA[3]);
        d[8] = (float)(ent->skinNum & 1023) * 0.913f;
        d[9] = ent->oldframe ? 1.0f : 0.0f;
        d[10] = ent->shaderTime;
        d[11] = ent->oldframe >= 2 ? 1.0f : 0.0f;  // FX-32: the dye look with a light floor and knee
    } else if (ent->frame == FLUID_WET) {
        double t0 = Fluid_Us();
        int slot = ent->skinNum;
        image_t* mask = NULL;
        float* d;

        if (slot < 0 || slot >= FLUID_MAX_WET)
            return;
        if (ent->customShader && ent->shaderRGBA[0]) {
            shader_t* sh = R_GetShaderByHandle(ent->customShader);

            if (sh && sh->stages[0] && sh->stages[0]->bundle[0].image[0])
                mask = sh->stages[0]->bundle[0].image[0];
        }
        if (!mask) {
            // thickness 0 (or no shape): the film is gone
            if (fluid.wetMask[slot]) {
                fluid.wetMask[slot] = NULL;
                fluid.numWetLive--;
                fluid.wetOrderDirty = qtrue;
            }
            if (fluid.wetSurf[slot]) {
                fluid.wetSurf[slot] = 0;
                fluid.numWetSurf--;
            }
            return;
        }
        if (!fluid.wetMask[slot])
            fluid.numWetLive++;
        if (fluid.wetMask[slot] != mask) {
            fluid.wetMask[slot] = mask;
            fluid.wetOrderDirty = qtrue;
        }
        d = fluid.wetRows + slot * FLUID_WET_TEXELS * 4;
        VectorCopy(ent->origin, d);
        d[3] = Fluid_Byte(ent->shaderRGBA[1]);
        VectorCopy(ent->axis[1], d + 4);
        d[7] = ent->oldorigin[0];
        VectorCopy(ent->axis[2], d + 8);
        d[11] = ent->oldorigin[1];
        VectorCopy(ent->axis[0], d + 12);
        d[15] = Fluid_Byte(ent->shaderRGBA[3]);
        d[16] = ent->shaderTexCoord[0];
        d[17] = ent->shaderTexCoord[1];
        // thickness, up to 2
        d[18] = Fluid_Byte(ent->shaderRGBA[0]) * 2.0f;
        // runs: 1 + how far they have drained (0..1), wall splats -(1 + it), else 0
        d[19] = ent->width;
        // FX-42: how wet it leaves the surface under it (r_wetness)
        d[20] = Fluid_Byte(ent->shaderRGBA[2]);
        d[21] = d[22] = d[23] = 0.0f;
        if (!fluid.wetSurf[slot] != !ent->shaderRGBA[2]) {
            fluid.wetSurf[slot] = ent->shaderRGBA[2] ? 1 : 0;
            fluid.numWetSurf += ent->shaderRGBA[2] ? 1 : -1;
        }
        // the quad on screen, and the box its shading points lie in (along
        // the projection axis too)
        fluid.wetReach[slot] = sqrtf(DotProduct(d + 4, d + 4) + DotProduct(d + 8, d + 8)) + 3.0f;
        fluid.wetBox[slot] = sqrtf(DotProduct(d + 4, d + 4) + DotProduct(d + 8, d + 8) + DotProduct(d + 12, d + 12));
        if (!fluid.wetDirty[slot]) {
            fluid.wetDirty[slot] = 1;
            if (fluid.wetDirtyMax < fluid.wetDirtyMin) {
                fluid.wetDirtyMin = fluid.wetDirtyMax = slot;
            } else {
                fluid.wetDirtyMin = MIN(fluid.wetDirtyMin, slot);
                fluid.wetDirtyMax = MAX(fluid.wetDirtyMax, slot);
            }
        }
        if (t0 > 0.0)
            fluid.statCpuUs += Fluid_Us() - t0;
    } else if (ent->frame == FLUID_WET_SCENE) {
        if (ent->oldframe) {
            // the cgame starts over (a seek, a new map, gore turned back on)
            Com_Memset(fluid.wetMask, 0, sizeof(fluid.wetMask));
            Com_Memset(fluid.wetDirty, 0, sizeof(fluid.wetDirty));
            Com_Memset(fluid.wetSurf, 0, sizeof(fluid.wetSurf));
            fluid.numWetSurf = 0;
            fluid.numWetLive = 0;
            fluid.wetDirtyMin = 1;
            fluid.wetDirtyMax = 0;
            fluid.wetOrderDirty = qtrue;
        }
        fluid.wetScene = qtrue;
    } else if (ent->frame == FLUID_WATER_WET) {
        float* d;

        // FX-42: a wet patch of a water splash, this scene only
        if (fluid.numWater >= FLUID_MAX_WATER || !ent->shaderRGBA[3])
            return;
        d = fluid.water + fluid.numWater * 8;
        fluid.numWater++;
        VectorCopy(ent->origin, d);
        d[3] = r;
        VectorCopy(ent->axis[0], d + 4);
        d[7] = Fluid_Byte(ent->shaderRGBA[3]) * 0.998f + (float)(ent->skinNum & 1023);  // the seed in the integer part (fract < 1)
    }
}

/* Hands this scene's blood to the back end (world views only). */
/* r_effectsStatus: why the liquid gore cannot run, NULL when it can (or has not been tried yet) */
const char* R_FluidFailure(void) {
    if (fluid.glFailed)
        return "its programs did not build";
    if (!r_fluidCaps || !r_fluidCaps->integer)
        return "this GL cannot draw it (r_fluidCaps 0)";
    return NULL;
}

void R_FluidBeginScene(const trRefdef_t* refdef) {
    int i, numWet;
    double t0 = Fluid_Us();

    fluid.framePending = qfalse;
    // the kept wet films, when the cgame asked for them in this scene
    numWet = fluid.wetScene ? fluid.numWetLive : 0;
    fluid.wetScene = qfalse;
    // FX-42: the wet patches of water splashes and the films that leave the
    // surface wet, for the wetness mask (r_wetness)
    fluid.frameWater = r_wetness && R_EffectActive(r_wetness) ? fluid.numWater : 0;
    fluid.frameWetSurf = numWet && r_wetness && R_EffectActive(r_wetness) ? fluid.numWetSurf : 0;
    if (fluid.frameWater)
        Com_Memcpy(fluid.frameWaterData, fluid.water, sizeof(float) * 8 * fluid.frameWater);
    fluid.numWater = 0;
    if (!r_fluidCaps || !r_fluidCaps->integer || (!fluid.numDrops && !fluid.numMist && !numWet && !fluid.frameWater)) {
        fluid.numDrops = fluid.numMist = 0;
        return;
    }

    // 0: the stains of cg_goreQuality 0 alone (the cgame's cg_goreStainLayer), matte
    fluid.frameQuality = cg_goreQuality ? (cg_goreQuality->integer >= 2 ? 2 : cg_goreQuality->integer < 1 ? 0 : 1) : 1;
    fluid.frameDrops = fluid.numDrops;
    fluid.frameMist = fluid.numMist;
    fluid.frameWet = numWet;
    Com_Memcpy(fluid.frameDropData, fluid.drops, sizeof(float) * FLUID_DROP_TEXELS * 4 * fluid.numDrops);
    Com_Memcpy(fluid.frameMistData, fluid.mist, sizeof(float) * FLUID_MIST_TEXELS * 4 * fluid.numMist);

    // the blood's centre picks the cube map it reflects
    VectorClear(fluid.frameCenter);
    if (fluid.numDrops) {
        for (i = 0; i < fluid.numDrops; i++)
            VectorAdd(fluid.frameCenter, fluid.drops + i * FLUID_DROP_TEXELS * 4, fluid.frameCenter);
        VectorScale(fluid.frameCenter, 1.0f / fluid.numDrops, fluid.frameCenter);
    } else {
        // stains only: the centre of those in view (Fluid_WetPass), when any
        VectorCopy(refdef->vieworg, fluid.frameCenter);
        VectorCopy(refdef->vieworg, fluid.frameCenter);
    }

    fluid.frameCenterWet = !fluid.numDrops && numWet;
    fluid.numDrops = fluid.numMist = 0;
    fluid.framePending = qtrue;
    if (t0 > 0.0)
        fluid.statCpuUs += Fluid_Us() - t0;
}

/*
=============================================================================

Back end

=============================================================================
*/

static qboolean Fluid_MainView(void) {
    return fluid.framePending && tr.world && !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL) &&
           !(backEnd.viewParms.flags & VPF_DEPTHSHADOW) && !backEnd.viewParms.isPortal && !backEnd.viewParms.targetFbo &&
           glState.currentFBO && tr.renderDepthImage;
}

/* Like RB_SmokeOpaqueSurfs: the surfaces drawn before the blood, -1 for none this view. */
int RB_FluidOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs) {
    int lo = 0, hi = numDrawSurfs;

    if (!Fluid_MainView())
        return -1;
    while (lo < hi) {
        int mid = (lo + hi) / 2, entityNum, fogNum, dlighted, pshadowed;
        shader_t* shader;

        R_DecomposeSort(drawSurfs[mid].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (shader->sort < SS_BLEND0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

// the screen rectangle (pixels of the viewport box) a set of spheres covers
typedef struct {
    float lo[2], hi[2];
    qboolean all;
} fluidRect_t;

static void Fluid_RectClear(fluidRect_t* r) {
    r->lo[0] = r->lo[1] = 1.0f;
    r->hi[0] = r->hi[1] = -1.0f;
    r->all = qfalse;
}

static void Fluid_RectAdd(fluidRect_t* rect, const mat4_t mvp, const vec3_t c, float r) {
    float x = mvp[0] * c[0] + mvp[4] * c[1] + mvp[8] * c[2] + mvp[12];
    float y = mvp[1] * c[0] + mvp[5] * c[1] + mvp[9] * c[2] + mvp[13];
    float w = mvp[3] * c[0] + mvp[7] * c[1] + mvp[11] * c[2] + mvp[15];
    float ex, ey;

    if (rect->all)
        return;
    if (w < r + 4.0f) {
        if (w > -r)
            rect->all = qtrue;
        return;
    }
    ex = r * fabs(backEnd.viewParms.projectionMatrix[0]) / (w - r);
    ey = r * fabs(backEnd.viewParms.projectionMatrix[5]) / (w - r);
    rect->lo[0] = MIN(rect->lo[0], x / w - ex);
    rect->lo[1] = MIN(rect->lo[1], y / w - ey);
    rect->hi[0] = MAX(rect->hi[0], x / w + ex);
    rect->hi[1] = MAX(rect->hi[1], y / w + ey);
}

// to pixels of box, grown by a margin; qfalse when nothing is on screen
static qboolean Fluid_RectBox(const fluidRect_t* r, const ivec4_t box, int margin, ivec4_t out) {
    float x0, x1, y0, y1;

    if (r->all) {
        Com_Memcpy(out, box, sizeof(ivec4_t));
        return qtrue;
    }
    x0 = Com_Clamp(-1.0f, 1.0f, r->lo[0]);
    x1 = Com_Clamp(-1.0f, 1.0f, r->hi[0]);
    y0 = Com_Clamp(-1.0f, 1.0f, r->lo[1]);
    y1 = Com_Clamp(-1.0f, 1.0f, r->hi[1]);
    if (x1 <= x0 || y1 <= y0)
        return qfalse;
    out[0] = box[0] + MAX(0, (int)floor((x0 * 0.5f + 0.5f) * box[2]) - margin);
    out[1] = box[1] + MAX(0, (int)floor((y0 * 0.5f + 0.5f) * box[3]) - margin);
    out[2] = MIN(box[0] + box[2], box[0] + (int)ceil((x1 * 0.5f + 0.5f) * box[2]) + margin) - out[0];
    out[3] = MIN(box[1] + box[3], box[1] + (int)ceil((y1 * 0.5f + 0.5f) * box[3]) + margin) - out[1];
    return out[2] > 0 && out[3] > 0;
}

/*
One of the three passes (stains, drops, mist) as it will draw this frame:
its pixels and the world box its shading points lie in (for the lights).
Worked out before anything is copied: nothing on screen, nothing to do.
*/
typedef struct {
    qboolean on;
    ivec4_t r;
    vec3_t mins, maxs;
} fluidPass_t;

static void Fluid_PassBounds(fluidPass_t* pass, const vec3_t c, float r, float pad) {
    int j;

    for (j = 0; j < 3; j++) {
        pass->mins[j] = MIN(pass->mins[j], c[j] - r - pad);
        pass->maxs[j] = MAX(pass->maxs[j], c[j] + r + pad);
    }
}

static void Fluid_PassClear(fluidPass_t* pass, fluidRect_t* rect) {
    Fluid_RectClear(rect);
    pass->on = qfalse;
    VectorSet(pass->mins, 1e30f, 1e30f, 1e30f);
    VectorSet(pass->maxs, -1e30f, -1e30f, -1e30f);
}

/*
The kept wet films before they draw: the live ones grouped by shape when
films came, went or changed shape, and the rows that changed uploaded (in
runs, small gaps between them sent along).
*/
static void Fluid_WetSync(void) {
    int i, j, n, run;
    double t0 = Fluid_Us();

    if (fluid.wetOrderDirty) {
        int count[FLUID_WET_GROUPS];

        // the shapes (a dozen or so), then a counting sort of the slots
        fluid.numWetGroups = 0;
        for (i = 0; i < FLUID_MAX_WET; i++) {
            image_t* mask = fluid.wetMask[i];

            if (!mask)
                continue;
            for (j = 0; j < fluid.numWetGroups && fluid.wetGroups[j].mask != mask; j++)
                ;
            if (j == fluid.numWetGroups) {
                if (j == FLUID_WET_GROUPS)
                    continue;  // never with the stain shapes there are
                fluid.wetGroups[j].mask = mask;
                fluid.wetGroups[j].count = 0;
                fluid.numWetGroups++;
            }
            fluid.wetGroups[j].count++;
        }
        for (j = 0, n = 0; j < fluid.numWetGroups; j++) {
            fluid.wetGroups[j].first = n;
            count[j] = 0;
            n += fluid.wetGroups[j].count;
        }
        for (i = 0; i < FLUID_MAX_WET; i++) {
            if (!fluid.wetMask[i])
                continue;
            for (j = 0; j < fluid.numWetGroups && fluid.wetGroups[j].mask != fluid.wetMask[i]; j++)
                ;
            if (j < fluid.numWetGroups)
                fluid.wetOrder[fluid.wetGroups[j].first + count[j]++] = (float)i;
        }
        fluid.wetOrderCount = n;
        if (n)
            qglTextureSubImage2DEXT(fluid.wetOrderTex, GL_TEXTURE_2D, 0, 0, 0, n, 1, GL_RED, GL_FLOAT, fluid.wetOrder);
        fluid.wetOrderDirty = qfalse;
    }

    if (fluid.wetUploadAll) {
        qglTextureSubImage2DEXT(fluid.wetTex, GL_TEXTURE_2D, 0, 0, 0, FLUID_WET_TEXELS, FLUID_MAX_WET, GL_RGBA, GL_FLOAT,
                                fluid.wetRows);
        if (r_fluidStats->integer)
            fluid.statRows += FLUID_MAX_WET;
        fluid.wetUploadAll = qfalse;
    } else {
        for (i = fluid.wetDirtyMin; i <= fluid.wetDirtyMax; i = j) {
            if (!fluid.wetDirty[i]) {
                j = i + 1;
                continue;
            }
            // a run of dirty rows, with clean gaps of up to 8 rows in it
            for (j = i + 1, run = i + 1; j <= fluid.wetDirtyMax && j - run <= 8; j++) {
                if (fluid.wetDirty[j])
                    run = j + 1;
            }
            j = run;
            qglTextureSubImage2DEXT(fluid.wetTex, GL_TEXTURE_2D, 0, 0, i, FLUID_WET_TEXELS, j - i, GL_RGBA, GL_FLOAT,
                                    fluid.wetRows + i * FLUID_WET_TEXELS * 4);
            if (r_fluidStats->integer)
                fluid.statRows += j - i;
        }
    }
    if (fluid.wetDirtyMax >= fluid.wetDirtyMin)
        Com_Memset(fluid.wetDirty + fluid.wetDirtyMin, 0, fluid.wetDirtyMax - fluid.wetDirtyMin + 1);
    fluid.wetDirtyMin = 1;
    fluid.wetDirtyMax = 0;
    if (t0 > 0.0)
        fluid.statCpuUs += Fluid_Us() - t0;
}

static void Fluid_WetPass(const ivec4_t box, const mat4_t mvp, fluidPass_t* pass) {
    fluidRect_t rect;
    vec3_t center;
    int i, j, k, inView = 0;

    Fluid_PassClear(pass, &rect);
    if (!fluid.frameWet || (r_fluidSkip->integer & 1))
        return;
    Fluid_WetSync();
    VectorClear(center);
    for (k = 0; k < fluid.wetOrderCount; k++) {
        const float* d;

        i = (int)fluid.wetOrder[k];
        d = fluid.wetRows + i * FLUID_WET_TEXELS * 4;
        // none out of the view (the cgame sends them all)
        for (j = 0; j < 4; j++) {
            const cplane_t* f = &backEnd.viewParms.frustum[j];

            if (DotProduct(d, f->normal) - f->dist < -fluid.wetReach[i])
                break;
        }
        if (j < 4)
            continue;
        Fluid_RectAdd(&rect, mvp, d, fluid.wetReach[i]);
        // the floor it lies on: also along its projection axis
        Fluid_PassBounds(pass, d, fluid.wetBox[i], 8.0f);
        VectorAdd(center, d, center);
        inView++;
    }
    if (fluid.frameCenterWet && inView)
        VectorScale(center, 1.0f / inView, fluid.frameCenter);
    pass->on = inView && Fluid_RectBox(&rect, box, 4, pass->r);
}

static void Fluid_DropsPass(const ivec4_t box, const mat4_t mvp, fluidPass_t* pass) {
    fluidRect_t rect;
    int i;

    Fluid_PassClear(pass, &rect);
    if (!fluid.frameDrops || (r_fluidSkip->integer & 2))
        return;
    for (i = 0; i < fluid.frameDrops; i++) {
        const float* v = fluid.frameDropData + i * FLUID_DROP_TEXELS * 4;
        float r = v[3] * v[7] * 1.6f / sqrtf(v[11]) + 4.0f;

        Fluid_RectAdd(&rect, mvp, v, r);
        Fluid_PassBounds(pass, v, r, 16.0f);
    }
    // the smoothing reaches some pixels around the drops
    pass->on = Fluid_RectBox(&rect, box, 24, pass->r);
}

static void Fluid_MistPass(const ivec4_t box, const mat4_t mvp, fluidPass_t* pass) {
    fluidRect_t rect;
    int i;

    Fluid_PassClear(pass, &rect);
    if (!fluid.frameMist || (r_fluidSkip->integer & 4))
        return;
    for (i = 0; i < fluid.frameMist; i++) {
        const float* v = fluid.frameMistData + i * FLUID_MIST_TEXELS * 4;
        Fluid_RectAdd(&rect, mvp, v, v[3]);
        Fluid_PassBounds(pass, v, v[3], 8.0f);
    }
    pass->on = Fluid_RectBox(&rect, box, 4, pass->r);
}

static void Fluid_Scissor(const ivec4_t r, int divisor) {
    qglScissor(r[0] / divisor, r[1] / divisor, r[2] / divisor + 2, r[3] / divisor + 2);
}

// what every program needs to know about the view
static void Fluid_View(const fluidProgram_t* p, const ivec4_t box, const mat4_t mvp) {
    vec3_t right;
    int d = fluid.divisor > 0 ? fluid.divisor : 1;  // FX-42: the wetness pass may come before any blood

    if (p->loc[FU_MVP] >= 0)
        qglUniformMatrix4fv(p->loc[FU_MVP], 1, GL_FALSE, mvp);
    Fluid_Vec3(p, FU_VIEWORIGIN, backEnd.viewParms.or.origin);
    Fluid_Vec3(p, FU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    Fluid_Vec3(p, FU_VIEWRIGHT, right);
    Fluid_Vec3(p, FU_VIEWUP, backEnd.viewParms.or.axis[2]);
    Fluid_Vec4(p, FU_VIEWINFO, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
               (backEnd.refdef.time % 100000) * 0.001f, (float)fluid.frameQuality);
    Fluid_Vec4(p, FU_TAN, 1.0f / backEnd.viewParms.projectionMatrix[0], 1.0f / backEnd.viewParms.projectionMatrix[5],
               backEnd.viewParms.projectionMatrix[8], backEnd.viewParms.projectionMatrix[9]);
    Fluid_Vec4(p, FU_RECT, box[0], box[1], box[2], box[3]);
    Fluid_Vec4(p, FU_SMALLRECT, box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
    Fluid_Vec4(p, FU_TEXSIZE, 1.0f / MAX(1, fluid.copyWidth), 1.0f / MAX(1, fluid.copyHeight), 1.0f / MAX(1, fluid.smallWidth),
               1.0f / MAX(1, fluid.smallHeight));
}

static void Fluid_Light(const fluidProgram_t* p, const fluidPass_t* pass) {
    GLuint grid[3];
    vec3_t scale, offset;
    vec4_t dl[FLUID_MAX_DLIGHTS], dc[FLUID_MAX_DLIGHTS];
    int i, n = 0, cube;

    if (R_SmokeLightGrid(grid, scale, offset)) {
        Fluid_Vec4(p, FU_LIGHTPARAMS, 1.0f, 1.0f, tr.identityLight * 32.0f / 255.0f, 0.0f);
        Fluid_Vec3(p, FU_GRIDSCALE, scale);
        Fluid_Vec3(p, FU_GRIDOFFSET, offset);
        Fluid_Bind(FTMU_GRID_AMBIENT, GL_TEXTURE_3D, grid[0]);
        Fluid_Bind(FTMU_GRID_DIRECTED, GL_TEXTURE_3D, grid[1]);
        Fluid_Bind(FTMU_GRID_DIR, GL_TEXTURE_3D, grid[2]);
    } else {
        Fluid_Vec4(p, FU_LIGHTPARAMS, 0.0f, 1.0f, 0.45f, 0.0f);
    }

    for (i = 0; i < backEnd.refdef.num_dlights && n < FLUID_MAX_DLIGHTS; i++) {
        const dlight_t* d = &backEnd.refdef.dlights[i];
        float dist2 = 0.0f, reach = d->radius * 1.1f + 1.0f;  // Dlights(): nothing past 1.1 r
        int j;

        // only the lights that reach this pass's blood (as Smoke_SetDlights)
        for (j = 0; j < 3; j++) {
            float e = d->origin[j] < pass->mins[j] ? pass->mins[j] - d->origin[j]
                      : d->origin[j] > pass->maxs[j] ? d->origin[j] - pass->maxs[j] : 0.0f;
            dist2 += e * e;
        }
        if (dist2 >= reach * reach)
            continue;
        VectorCopy(d->origin, dl[n]);
        dl[n][3] = d->radius;
        VectorCopy(d->color, dc[n]);
        dc[n][3] = 0.0f;
        n++;
    }
    Fluid_Int(p, FU_NUMDLIGHTS, n);
    if (n && p->loc[FU_DLIGHTS] >= 0)
        fUniform4fv(p->loc[FU_DLIGHTS], n, (const GLfloat*)dl);
    if (n && p->loc[FU_DLIGHTCOLORS] >= 0)
        fUniform4fv(p->loc[FU_DLIGHTCOLORS], n, (const GLfloat*)dc);

    cube = R_CubemapForPoint(fluid.frameCenter);
    if (cube > 0 && tr.cubemaps[cube - 1].image) {
        Fluid_Bind(FTMU_CUBE, GL_TEXTURE_CUBE_MAP, tr.cubemaps[cube - 1].image->texnum);
        Fluid_Vec4(p, FU_CUBEPARAMS, 1.0f, 7.0f, 1.0f, 0.0f);
    } else {
        Fluid_Vec4(p, FU_CUBEPARAMS, 0.0f, 0.0f, 0.0f, 0.0f);
    }
}

/* r_fluidStats: the GPU time from here on goes to `pass` (FLUID_PASSES). */
static void Fluid_Timer(int pass) {
    if (!fluid.timing)
        return;
    if (pass)
        qglEndQuery(GL_TIME_ELAPSED);
    if (pass < FLUID_PASSES)
        qglBeginQuery(GL_TIME_ELAPSED, fluid.timer[fluid.timerFrame % FLUID_TIMERS][pass]);
    else
        fluid.timerFrame++;
}

static void Fluid_Draw(int vertices) {
    R_BindNullVao();
    qglBindVertexArray(fluid.vao);
    qglDrawArrays(GL_TRIANGLES, 0, vertices);
    qglBindVertexArray(0);
}

/*
The stains: every stain writes its thickness, wetness and dryness into the
stain layer (deferred decals over the depth copy) keeping the largest of
each, so overlapping stains are one pool with one outline and no steps
where one lies over another; then one pass shades the layer over the scene.
*/
static void Fluid_DrawWet(FBO_t* fbo, const ivec4_t box, const mat4_t mvp, const fluidPass_t* pass) {
    const fluidProgram_t* p = &fluid.programs[FP_WET];
    const int* r = pass->r;
    int i;

    if (!pass->on) {
        Fluid_Timer(2);
        return;
    }

    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    Fluid_Bind(FTMU_DATA, GL_TEXTURE_2D, fluid.wetTex);
    Fluid_Bind(FTMU_ORDER, GL_TEXTURE_2D, fluid.wetOrderTex);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, fluid.copyDepth);

    FBO_Bind(&fluid.stain.fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(r[0], r[1], r[2], r[3]);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);
    GL_Cull(CT_TWO_SIDED);
    fBlendEquation(GL_MAX);

    R_BindNullVao();
    qglBindVertexArray(fluid.vao);
    // one draw a shape; the vertex shader finds each film's slot in the order
    for (i = 0; i < fluid.numWetGroups; i++) {
        Fluid_Bind(FTMU_MASK, GL_TEXTURE_2D, fluid.wetGroups[i].mask->texnum);
        Fluid_Int(p, FU_FIRST, fluid.wetGroups[i].first);
        qglDrawArrays(GL_TRIANGLES, 0, fluid.wetGroups[i].count * 6);
    }
    qglBindVertexArray(0);
    fBlendEquation(GL_FUNC_ADD);

    // shade the layer over the scene
    Fluid_Timer(2);
    if (!fluid.frameQuality) {
        // FX-27: cg_goreQuality 0, matte: it multiplies the scene, lit by it
        p = &fluid.programs[FP_STAIN_MATTE];
        GL_UseProgram(p->program);
        Fluid_View(p, box, mvp);
        Fluid_Bind(FTMU_THICK, GL_TEXTURE_2D, fluid.stain.tex);
        FBO_Bind(fbo);
        qglViewport(box[0], box[1], box[2], box[3]);
        qglScissor(r[0], r[1], r[2], r[3]);
        GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ZERO | GLS_DSTBLEND_SRC_COLOR);
        Fluid_Draw(3);
        return;
    }
    p = &fluid.programs[FP_STAIN];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    Fluid_Light(p, pass);
    Fluid_Bind(FTMU_THICK, GL_TEXTURE_2D, fluid.stain.tex);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, fluid.copyDepth);
    Fluid_Bind(FTMU_SCENE, GL_TEXTURE_2D, fluid.copyColor);
    // taps stay inside what was cleared this frame
    Fluid_Vec4(p, FU_CLAMP, r[0], r[1], r[0] + r[2] - 1, r[1] + r[3] - 1);
    // FX-27: the last few percent of the gloss show nothing; from there on
    // a stain is shaded matte, its colour only (r_fluidSkip 8: never)
    Fluid_Vec4(p, FU_PARAMS, (r_fluidSkip->integer & 8) ? 0.0f : 0.03f, 0.0f, 0.0f, 0.0f);
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(r[0], r[1], r[2], r[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    Fluid_Draw(3);
}

static void Fluid_DrawDrops(FBO_t* fbo, const ivec4_t box, const mat4_t mvp, const fluidPass_t* drops) {
    const fluidProgram_t* p;
    const int* r = drops->r;
    int d = fluid.divisor, src, iterations, pass;

    if (!drops->on)
        return;

    qglTextureSubImage2DEXT(fluid.dropTex, GL_TEXTURE_2D, 0, 0, 0, FLUID_DROP_TEXELS, fluid.frameDrops, GL_RGBA, GL_FLOAT,
                            fluid.frameDropData);

    // 1. nearest surface
    p = &fluid.programs[FP_DROP_DEPTH];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    Fluid_Bind(FTMU_DATA, GL_TEXTURE_2D, fluid.dropTex);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, fluid.copyDepth);
    FBO_Bind(&fluid.depth.fbo);
    qglViewport(box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
    Fluid_Scissor(r, d);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClearDepth(1.0f);
    GL_State(GLS_DEFAULT);
    qglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    GL_Cull(CT_TWO_SIDED);
    Fluid_Draw(fluid.frameDrops * 6);

    // 2. thickness, summed
    p = &fluid.programs[FP_DROP_THICK];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    FBO_Bind(&fluid.thick.fbo);
    qglClear(GL_COLOR_BUFFER_BIT);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);
    Fluid_Draw(fluid.frameDrops * 6);

    // 3. bilateral smoothing, separable, ping pong
    iterations = fluid.frameQuality >= 2 ? 2 : 1;
    src = -1;
    GL_State(GLS_DEPTHTEST_DISABLE);
    for (pass = 0; pass < iterations * 2; pass++) {
        int dst = (src + 1) & 1;

        p = &fluid.programs[pass == 0 ? FP_SMOOTH_FIRST : FP_SMOOTH];
        GL_UseProgram(p->program);
        Fluid_View(p, box, mvp);
        // xy: direction in texels, z: filter size in world units, w: depth range
        Fluid_Vec4(p, FU_DIR, (pass & 1) ? 0.0f : 1.0f, (pass & 1) ? 1.0f : 0.0f,
                   fluid.frameQuality >= 2 ? 2.6f : 1.8f, fluid.frameQuality >= 2 ? 3.0f : 2.5f);
        Fluid_Vec4(p, FU_PARAMS, fluid.frameQuality >= 2 ? 12.0f : 7.0f, (float)pass, 0.0f, 0.0f);
        // taps stay inside what was cleared and drawn this frame
        Fluid_Vec4(p, FU_CLAMP, r[0] / d, r[1] / d, MIN(fluid.smallWidth - 1, (r[0] + r[2]) / d + 1),
                   MIN(fluid.smallHeight - 1, (r[1] + r[3]) / d + 1));
        if (pass == 0) {
            Fluid_Bind(FTMU_FLUID, GL_TEXTURE_2D, fluid.depth.tex);
            Fluid_Bind(FTMU_THICK, GL_TEXTURE_2D, fluid.thick.tex);
        } else {
            Fluid_Bind(FTMU_FLUID, GL_TEXTURE_2D, fluid.smooth[src].tex);
        }
        FBO_Bind(&fluid.smooth[dst].fbo);
        qglViewport(box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
        Fluid_Scissor(r, d);
        Fluid_Draw(3);
        src = dst;
    }

    // 4. shade it over the scene
    p = &fluid.programs[fluid.frameQuality >= 2 ? FP_COMPOSITE2 : FP_COMPOSITE1];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    Fluid_Light(p, drops);
    Fluid_Bind(FTMU_FLUID, GL_TEXTURE_2D, fluid.smooth[src].tex);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, fluid.copyDepth);
    Fluid_Bind(FTMU_SCENE, GL_TEXTURE_2D, fluid.copyColor);
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(r[0], r[1], r[2], r[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    Fluid_Draw(3);

    // 5. and its depth, where it is mostly opaque, so what is blended later
    // (water, sprites, beams) behind the blood stays behind it
    p = &fluid.programs[FP_DEPTH_WRITE];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    qglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    GL_State(GLS_DEPTHMASK_TRUE);
    Fluid_Draw(3);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

static void Fluid_DrawMist(FBO_t* fbo, const ivec4_t box, const mat4_t mvp, const fluidPass_t* pass) {
    const fluidProgram_t* p;
    const int* r = pass->r;
    const int d = 2;

    if (!pass->on)
        return;

    qglTextureSubImage2DEXT(fluid.mistTex, GL_TEXTURE_2D, 0, 0, 0, FLUID_MIST_TEXELS, fluid.frameMist, GL_RGBA, GL_FLOAT,
                            fluid.frameMistData);

    p = &fluid.programs[fluid.frameQuality >= 2 ? FP_MIST2 : FP_MIST1];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    // the mist target is half resolution whatever the drops use
    Fluid_Vec4(p, FU_SMALLRECT, box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
    Fluid_Vec4(p, FU_TEXSIZE, 1.0f / fluid.copyWidth, 1.0f / fluid.copyHeight, 1.0f / fluid.mistWidth, 1.0f / fluid.mistHeight);
    Fluid_Light(p, pass);
    Fluid_Bind(FTMU_DATA, GL_TEXTURE_2D, fluid.mistTex);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, fluid.copyDepth);
    Fluid_Bind(FTMU_NOISE, GL_TEXTURE_3D, fluid.noiseTex);
    FBO_Bind(&fluid.mistTarget.fbo);
    qglViewport(box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
    Fluid_Scissor(r, d);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);
    Fluid_Draw(fluid.frameMist * 6);

    p = &fluid.programs[FP_MIST_COMPOSITE];
    GL_UseProgram(p->program);
    Fluid_View(p, box, mvp);
    Fluid_Vec4(p, FU_SMALLRECT, box[0] / d, box[1] / d, MAX(1, box[2] / d), MAX(1, box[3] / d));
    Fluid_Vec4(p, FU_TEXSIZE, 1.0f / fluid.copyWidth, 1.0f / fluid.copyHeight, 1.0f / fluid.mistWidth, 1.0f / fluid.mistHeight);
    Fluid_Bind(FTMU_MIST, GL_TEXTURE_2D, fluid.mistTarget.tex);
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(r[0], r[1], r[2], r[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    Fluid_Draw(3);
}

static void Fluid_Stats(void) {
    int now = ri.Milliseconds();
    int slot = fluid.timerFrame % FLUID_TIMERS, i;
    GLuint available = 0, ns = 0;
    double pass[FLUID_PASSES], total = 0.0;

    if (!fluid.timer[0][0]) {
        fluid.statFrames++;  // no GPU time: the counts only
    } else if (fluid.timerFrame >= FLUID_TIMERS) {
        // the queries of FLUID_TIMERS - 1 frames ago
        qglGetQueryObjectuiv(fluid.timer[slot][FLUID_PASSES - 1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            for (i = 0; i < FLUID_PASSES; i++) {
                qglGetQueryObjectuiv(fluid.timer[slot][i], GL_QUERY_RESULT, &ns);
                pass[i] = ns / 1.0e6;
                fluid.statPass[i] += pass[i];
                total += pass[i];
            }
            fluid.statSum += total;
            if (total > fluid.statMax)
                fluid.statMax = total;
            fluid.statFrames++;
            if (r_fluidStats->integer >= 2)
                ri.Printf(PRINT_ALL, "fluidf: %.3f ms GPU: copy %.3f stains %.3f (layer %.3f shade %.3f) drops %.3f mist %.3f\n",
                          total, pass[0], pass[1] + pass[2], pass[1], pass[2], pass[3], pass[4]);
        }
    }
    fluid.statDrops += fluid.frameDrops;
    fluid.statMist += fluid.frameMist;
    fluid.statWet += fluid.frameWet;
    // the stains' CPU time and uploads of the frame before (this frame's
    // are still to come)
    fluid.statCpuSum += fluid.statCpuUs;
    if (fluid.statCpuUs > fluid.statCpuMax)
        fluid.statCpuMax = fluid.statCpuUs;
    fluid.statRowsSum += fluid.statRows;
    fluid.statFrames2++;
    if (r_fluidStats->integer >= 2)
        ri.Printf(PRINT_ALL, "fluidcpu: %.3f ms stains CPU, %d rows uploaded\n", fluid.statCpuUs * 0.001, fluid.statRows);
    fluid.statCpuUs = 0.0;
    fluid.statRows = 0;
    if (now - fluid.statLast >= 1000 && fluid.statFrames && !fluid.timer[0][0]) {
        ri.Printf(PRINT_ALL, "fluid: GPU time n/a (no timer queries), quality %d, per frame %d drops %d mist %d wet\n",
                  fluid.frameQuality, fluid.statDrops / fluid.statFrames, fluid.statMist / fluid.statFrames,
                  fluid.statWet / fluid.statFrames);
        fluid.statFrames = fluid.statDrops = fluid.statMist = fluid.statWet = 0;
        fluid.statLast = now;
    } else if (now - fluid.statLast >= 1000 && fluid.statFrames) {
        ri.Printf(PRINT_ALL,
                  "fluid: %.3f ms GPU (max %.3f; copy %.3f stains %.3f (layer %.3f shade %.3f) drops %.3f mist %.3f), quality %d, "
                  "per frame %d drops %d mist %d wet (%d frames)\n",
                  fluid.statSum / fluid.statFrames, fluid.statMax, fluid.statPass[0] / fluid.statFrames,
                  (fluid.statPass[1] + fluid.statPass[2]) / fluid.statFrames, fluid.statPass[1] / fluid.statFrames,
                  fluid.statPass[2] / fluid.statFrames, fluid.statPass[3] / fluid.statFrames,
                  fluid.statPass[4] / fluid.statFrames, fluid.frameQuality, fluid.statDrops / fluid.statFrames,
                  fluid.statMist / fluid.statFrames, fluid.statWet / fluid.statFrames, fluid.statFrames);
        fluid.statSum = fluid.statMax = 0.0;
        Com_Memset(fluid.statPass, 0, sizeof(fluid.statPass));
        fluid.statFrames = fluid.statDrops = fluid.statMist = fluid.statWet = 0;
        fluid.statLast = now;
    }
    if (now - fluid.statLast2 >= 1000 && fluid.statFrames2) {
        ri.Printf(PRINT_ALL, "fluid: stains %.3f ms CPU (max %.3f), %d stain rows uploaded a frame\n",
                  fluid.statCpuSum * 0.001 / fluid.statFrames2, fluid.statCpuMax * 0.001, fluid.statRowsSum / fluid.statFrames2);
        fluid.statCpuSum = fluid.statCpuMax = 0.0;
        fluid.statRowsSum = fluid.statFrames2 = 0;
        fluid.statLast2 = now;
    }
}

void RB_FluidMidScene(void) {
    FBO_t* fbo = glState.currentFBO;
    ivec4_t box;
    mat4_t mvp;
    fluidPass_t wet, drops, mist;
    double t0;

    if (!Fluid_MainView())
        return;
    fluid.framePending = qfalse;
    if (!Fluid_InitGL())
        return;
    if (!Fluid_EnsureTargets(fluid.frameQuality >= 2 ? 1 : 2))
        return;

    if (r_fluidStats->integer)
        Fluid_Stats();
    fluid.timing = r_fluidStats->integer && fluid.timer[0][0];
    Fluid_Timer(0);

    box[0] = backEnd.viewParms.viewportX;
    box[1] = backEnd.viewParms.viewportY;
    box[2] = backEnd.viewParms.viewportWidth;
    box[3] = backEnd.viewParms.viewportHeight;
    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, mvp);

    t0 = Fluid_Us();
    Fluid_WetPass(box, mvp, &wet);
    if (t0 > 0.0)
        fluid.statCpuUs += Fluid_Us() - t0;
    Fluid_DropsPass(box, mvp, &drops);
    Fluid_MistPass(box, mvp, &mist);

    // 1. the scene so far: colour for refraction and reflections (stains
    // and drops), depth to read while drawing into the scene's own (all);
    // whole, as reflections march across the screen; none when no blood
    // is on screen
    if ((wet.on && fluid.frameQuality) || drops.on)
        FBO_FastBlit(fbo, NULL, &fluid.copyFbo, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (wet.on || drops.on || mist.on)
        FBO_FastBlit(fbo, NULL, &fluid.copyFbo, NULL, GL_DEPTH_BUFFER_BIT, GL_NEAREST);

    Fluid_Timer(1);
    Fluid_DrawWet(fbo, box, mvp, &wet);  // the timer goes to 2 inside
    Fluid_Timer(3);
    Fluid_DrawDrops(fbo, box, mvp, &drops);
    Fluid_Timer(4);
    Fluid_DrawMist(fbo, box, mvp, &mist);
    Fluid_Timer(FLUID_PASSES);

    // FX-42: r_wetnessDebug 1 (or 3) shows the wetness mask over the scene
    if ((r_wetnessDebug->integer & 1) && fluid.wetnessActive) {
        const fluidProgram_t* p = &fluid.programs[FP_WETNESS_DEBUG];

        GL_UseProgram(p->program);
        Fluid_View(p, box, mvp);
        Fluid_Bind(FTMU_THICK, GL_TEXTURE_2D, fluid.wetness.tex);
        FBO_Bind(fbo);
        qglViewport(box[0], box[1], box[2], box[3]);
        qglScissor(box[0], box[1], box[2], box[3]);
        GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
        GL_Cull(CT_TWO_SIDED);
        Fluid_Draw(3);
    }

    FBO_Bind(fbo);
    GL_UseProgram(0);
    GL_State(GLS_DEFAULT);
    GL_Cull(CT_FRONT_SIDED);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
                backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
               backEnd.viewParms.viewportHeight);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
}

/*
=============================================================================

FX-42: wet surfaces (r_wetness)

=============================================================================

Blood and water make the surfaces under them wet: smoother, a little more
reflective and darker where they are porous, so the cube maps and the
screen space reflections show a wet sheen.  The renderer is forward, so the
wetness has to be known before the surfaces are shaded.  It is a screen
space mask, worked out right after the depth prepass, before the main pass:

  - the kept stain table already holds every blood stain as a deferred
    decal (centre, extents, shape, how wet it leaves the surface: the sixth
    texel, sent by the cgame and drying with cg_goreMarkTime); the same
    draw as the stain layer projects them on the prepass depth, a halo a
    little past the blood's own edge;
  - the wet patches of water splashes (cg_wetness.c, at most 64, this scene
    only) are drawn as discs on their surface the same way.

Both keep the largest wetness (GL_MAX) in a full resolution RGBA8 target:
r how wet, g how much of it is blood that shades its own sheen in the stain
composite (fluid_stain_fp; the screen space reflection is left to it there).
lightall reads r at its pixel (gl_FragCoord, as the ambient occlusion), the
material pass of r_ssr reads both.

Why screen space and not per decal in lightall: a decal space lookup would
have every lit fragment walk the stains near it (hundreds of them, through
a grid or a cluster list built each frame), while the mask costs one
texture read per fragment and one projected quad per visible stain, the
same draw the stain layer already makes, and it follows every surface the
blood lies on (floors, walls, curves, brush models) for free.  What it
cannot do, being one layer: a surface in front of a wet one is never wet
by mistake (each decal tests the depth against its plane, 2.5 units), but
a translucent surface over a wet floor does not get wet either (only
opaque stages read the mask).

The mask needs the prepass depth: with r_wetness on and nothing else asking
for a prepass, it is drawn only in frames that have something wet in view
(R_WetnessWanted), so a map with no blood and no splashes costs nothing.
*/

/* r_wetness wants a mask in this view: on (1, or 2 in a demo), the main
   view, and something wet sent for this scene. */
static qboolean Wetness_Wanted(void) {
    if (!r_wetness || !R_EffectActive(r_wetness))
        return qfalse;
    if (!fluid.frameWetSurf && !fluid.frameWater)
        return qfalse;
    // Fluid_MainView, but the current target is not asked (the prepass's depth
    // copies leave none bound)
    return fluid.framePending && tr.world && tr.renderFbo && tr.renderDepthImage && !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL) &&
           !(backEnd.viewParms.flags & VPF_DEPTHSHADOW) && !backEnd.viewParms.isPortal && !backEnd.viewParms.targetFbo;
}

/* before the prepass: also drawn into the render target (inside the prepass
   the depth blits bind other targets, RB_WetnessPass is told the view's) */
qboolean R_WetnessWanted(void) {
    return Wetness_Wanted() && glState.currentFBO == tr.renderFbo;
}

qboolean R_WetnessActive(void) {
    return fluid.wetnessActive;
}

void RB_WetnessBind(int unit) {
    Fluid_Bind(unit, GL_TEXTURE_2D, fluid.wetness.tex);
}

void RB_WetnessEndView(void) {
    fluid.wetnessActive = qfalse;
}

static qboolean Fluid_EnsureWetness(void) {
    int w = glConfig.vidWidth, h = glConfig.vidHeight;

    if (fluid.wetness.fbo.frameBuffer && fluid.wetnessWidth == w && fluid.wetnessHeight == h)
        return qtrue;
    Fluid_DeleteTarget(&fluid.wetness);
    fluid.wetnessWidth = fluid.wetnessHeight = 0;
    if (!Fluid_InitTarget(&fluid.wetness, "_fluidWetness", w, h, GL_RGBA8, GL_UNSIGNED_BYTE, GL_NEAREST, 0)) {
        Fluid_DeleteTarget(&fluid.wetness);
        return qfalse;
    }
    fluid.wetnessWidth = w;
    fluid.wetnessHeight = h;
    return qtrue;
}

/*
Called inside the depth prepass of a view, with the prepass depth resolved
into tr.renderDepthImage (as RB_AoPass).  Leaves fluid.wetnessActive set
when the main pass should read the mask.
*/
void RB_WetnessPass(FBO_t* viewFbo) {
    fluidRect_t rect;
    ivec4_t box, r;
    mat4_t mvp;
    const fluidProgram_t* p;
    float texW, texH;
    int i, j, k, numStains = 0, numWater;

    fluid.wetnessActive = qfalse;
    if ((r_wetnessDebug->integer & 2) && viewFbo == tr.renderFbo) {
        static int lastPrint;

        // once a second: what the pass got
        if (backEnd.refdef.time - lastPrint >= 1000 || backEnd.refdef.time < lastPrint) {
            lastPrint = backEnd.refdef.time;
            ri.Printf(PRINT_ALL, "wetness: wanted %d, %d wet films of %d live (%d this scene), %d splash patches, pending %d\n",
                      Wetness_Wanted(), fluid.numWetSurf, fluid.numWetLive, fluid.frameWetSurf, fluid.frameWater, fluid.framePending);
            ri.Printf(PRINT_ALL, "wetness: active %d (r_wetness %d) main %d world %d noworld %d shadow %d portal %d target %d fbo %d depth %d renderFbo %d\n",
                      R_EffectActive(r_wetness), r_wetness->integer, Fluid_MainView(), tr.world != NULL, !!(backEnd.refdef.rdflags & RDF_NOWORLDMODEL),
                      !!(backEnd.viewParms.flags & VPF_DEPTHSHADOW), backEnd.viewParms.isPortal, backEnd.viewParms.targetFbo != NULL,
                      glState.currentFBO != NULL, tr.renderDepthImage != NULL, tr.renderFbo != NULL);
        }
    }
    if (!Wetness_Wanted() || viewFbo != tr.renderFbo || !tr.renderDepthImage)
        return;
    // the main pass finds its pixel in the mask by gl_FragCoord
    if (backEnd.viewParms.viewportX != 0 || backEnd.viewParms.viewportY != 0 ||
        backEnd.viewParms.viewportWidth != glConfig.vidWidth || backEnd.viewParms.viewportHeight != glConfig.vidHeight)
        return;
    if (!Fluid_InitGL() || !Fluid_EnsureWetness())
        return;

    box[0] = 0;
    box[1] = 0;
    box[2] = glConfig.vidWidth;
    box[3] = glConfig.vidHeight;
    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, mvp);

    // what is wet and in view
    Fluid_RectClear(&rect);
    if (fluid.frameWet && fluid.frameWetSurf && !(r_fluidSkip->integer & 1)) {
        Fluid_WetSync();
        for (k = 0; k < fluid.wetOrderCount; k++) {
            const float* d;

            i = (int)fluid.wetOrder[k];
            d = fluid.wetRows + i * FLUID_WET_TEXELS * 4;
            if (d[20] <= 0.0f)
                continue;
            for (j = 0; j < 4; j++) {
                const cplane_t* f = &backEnd.viewParms.frustum[j];

                if (DotProduct(d, f->normal) - f->dist < -fluid.wetReach[i] * 1.2f)
                    break;
            }
            if (j < 4)
                continue;
            Fluid_RectAdd(&rect, mvp, d, fluid.wetReach[i] * 1.2f);
            numStains++;
        }
    }
    numWater = 0;
    for (i = 0; i < fluid.frameWater; i++) {
        const float* d = fluid.frameWaterData + i * 8;

        for (j = 0; j < 4; j++) {
            const cplane_t* f = &backEnd.viewParms.frustum[j];

            if (DotProduct(d, f->normal) - f->dist < -(d[3] + 4.0f))
                break;
        }
        if (j < 4)
            continue;
        Fluid_RectAdd(&rect, mvp, d, d[3] + 4.0f);
        numWater++;
    }
    if ((!numStains && !numWater) || !Fluid_RectBox(&rect, box, 4, r))
        return;

    texW = 1.0f / tr.renderDepthImage->width;
    texH = 1.0f / tr.renderDepthImage->height;

    FBO_Bind(&fluid.wetness.fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    qglScissor(r[0], r[1], r[2], r[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);
    GL_Cull(CT_TWO_SIDED);
    fBlendEquation(GL_MAX);
    Fluid_Bind(FTMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    R_BindNullVao();
    qglBindVertexArray(fluid.vao);
    if (numStains) {
        p = &fluid.programs[FP_WETNESS];
        GL_UseProgram(p->program);
        Fluid_View(p, box, mvp);
        Fluid_Vec4(p, FU_TEXSIZE, texW, texH, texW, texH);
        Fluid_Bind(FTMU_DATA, GL_TEXTURE_2D, fluid.wetTex);
        Fluid_Bind(FTMU_ORDER, GL_TEXTURE_2D, fluid.wetOrderTex);
        // one draw a shape, as the stain layer; the dry ones go off screen
        for (i = 0; i < fluid.numWetGroups; i++) {
            Fluid_Bind(FTMU_MASK, GL_TEXTURE_2D, fluid.wetGroups[i].mask->texnum);
            Fluid_Int(p, FU_FIRST, fluid.wetGroups[i].first);
            qglDrawArrays(GL_TRIANGLES, 0, fluid.wetGroups[i].count * 6);
        }
    }
    if (numWater) {
        p = &fluid.programs[FP_WATER_WET];
        GL_UseProgram(p->program);
        Fluid_View(p, box, mvp);
        Fluid_Vec4(p, FU_TEXSIZE, texW, texH, texW, texH);
        if (p->loc[FU_PATCHES] >= 0)
            fUniform4fv(p->loc[FU_PATCHES], fluid.frameWater * 2, fluid.frameWaterData);
        qglDrawArrays(GL_TRIANGLES, 0, fluid.frameWater * 6);
    }
    qglBindVertexArray(0);
    fBlendEquation(GL_FUNC_ADD);

    GL_UseProgram(0);
    GL_State(GLS_DEFAULT);
    GL_Cull(CT_FRONT_SIDED);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    FBO_Bind(viewFbo);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
                backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
               backEnd.viewParms.viewportHeight);
    fluid.wetnessActive = qtrue;
}
