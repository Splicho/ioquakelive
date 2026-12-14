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

// Missile smoke: lit particles and a volumetric fluid grid.
//
// The cgame decides where smoke is born; this file owns it from there.  With
// cg_smoke 1 or 2 the rocket and grenade trails do not spawn their classic
// sprites.  Each puff becomes an RT_SMOKE ref entity instead, an event that
// says "trail N left smoke here at game time T".  The renderer keeps the
// smoke alive itself, so it can light it, soften it against the scene and,
// in mode 2, simulate it as a fluid.
//
//   cg_smoke 1  lit particles: six way lit flipbook sprites, light grid,
//               dynamic lights, sun shadow, soft depth fade, curl noise.
//   cg_smoke 2  volumetric: a density/temperature/velocity grid around the
//               camera, stepped on the GPU with compute shaders at a fixed
//               rate of game time, ray marched at reduced resolution and
//               composited over the scene before tone mapping.
//
// Everything is a function of game time, never of frame time: particles are
// closed form in their age and the grid takes fixed 16 ms steps, so demos,
// timescale and slow motion give the same smoke.  Time going backwards (a
// demo seek) or jumping far ahead clears it.
//
// r_smokeCaps (read only) tells the cgame what this renderer can do: 0
// nothing, 1 particles, 2 particles and volume.  Other renderers never set
// it, and it is cleared on shutdown, so the cgame falls back to classic
// smoke under them.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_CLAMP_TO_BORDER
#define GL_CLAMP_TO_BORDER 0x812D
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RG16F
#define GL_RG16F 0x822F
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
#ifndef GL_COMPUTE_SHADER
#define GL_COMPUTE_SHADER 0x91B9
#endif
#ifndef GL_WRITE_ONLY
#define GL_WRITE_ONLY 0x88B9
#endif
#ifndef GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
#define GL_SHADER_IMAGE_ACCESS_BARRIER_BIT 0x00000020
#endif
#ifndef GL_TEXTURE_FETCH_BARRIER_BIT
#define GL_TEXTURE_FETCH_BARRIER_BIT 0x00000008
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

extern const char* fallbackShader_smoke_particle_vp;
extern const char* fallbackShader_smoke_particle_fp;
extern const char* fallbackShader_smoke_fullscreen_vp;
extern const char* fallbackShader_smoke_march_fp;
extern const char* fallbackShader_smoke_composite_fp;
extern const char* fallbackShader_smoke_sim_cp;

// GL entry points the shared loader does not fetch
typedef void(APIENTRY* smokeTexImage3D_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void(APIENTRY* smokeDispatchCompute_t)(GLuint, GLuint, GLuint);
typedef void(APIENTRY* smokeBindImageTexture_t)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
typedef void(APIENTRY* smokeMemoryBarrier_t)(GLbitfield);
typedef void(APIENTRY* smokeUniform4fv_t)(GLint, GLsizei, const GLfloat*);
typedef void(APIENTRY* smokeUniform3i_t)(GLint, GLint, GLint, GLint);

static smokeTexImage3D_t sTexImage3D;
static smokeDispatchCompute_t sDispatchCompute;
static smokeBindImageTexture_t sBindImageTexture;
static smokeMemoryBarrier_t sMemoryBarrier;
static smokeUniform4fv_t sUniform4fv;
static smokeUniform3i_t sUniform3i;

cvar_t* r_smokeCaps;
cvar_t* r_smokeVolumeQuality;
cvar_t* r_smokeOpacity;
cvar_t* r_smokeStats;
cvar_t* r_smokeTestTrails;
static cvar_t* cg_smoke;

extern cvar_t* r_ambientScale;
extern cvar_t* r_directedScale;

#define SMOKE_MAX_EVENTS 512
#define SMOKE_MAX_EMITTERS 64
#define SMOKE_HISTORY 8
#define SMOKE_MAX_PARTICLES 4096
#define SMOKE_PARTICLE_TEXELS 4
#define SMOKE_MAX_SOURCES 32
#define SMOKE_MAX_DLIGHTS 16
#define SMOKE_STEP_MSEC 16
#define SMOKE_MAX_STEPS 160   // 2.5 s: enough to catch up after a short demo seek
#define SMOKE_SIM_LAG 30   // the volume runs this far behind so every trail event of a step has arrived
#define SMOKE_TRAIL_GAP 250
#define SMOKE_QUERY_FRAMES 4
#define SMOKE_MAX_HEADS 16
#define SMOKE_HEAD_RADIUS 24.0f

// texture units: the renderer tracks units 0..6, so smoke keeps to 7 and up
#define SMOKE_TMU_BASE 7
enum {
    STMU_EDIT = SMOKE_TMU_BASE,
    STMU_DATA,
    STMU_GRID_AMBIENT,
    STMU_GRID_DIRECTED,
    STMU_GRID_DIR,
    STMU_SHADOW1,
    STMU_SHADOW2,
    STMU_SHADOW3,
    STMU_SHADOW4,
    STMU_MAP_A,
    STMU_MAP_B,
    STMU_DEPTH,
    STMU_SCALAR,
    STMU_VELOCITY,
    STMU_NOISE,
    STMU_OBSTACLE,
    STMU_COLOR
};

typedef enum {
    SMOKE_TYPE_ROCKET = 1,
    SMOKE_TYPE_GRENADE = 2
} smokeType_t;

typedef struct {
    vec3_t origin;
    vec3_t velocity;
    float radius;
    int time;
    int life;
    int emitter;
    int type;
} smokeEvent_t;

typedef struct {
    qboolean active;
    int id;
    int count;          // events in hist, oldest first
    smokeEvent_t hist[SMOKE_HISTORY];
} smokeEmitter_t;

typedef struct {
    vec3_t origin;
    vec3_t velocity;
    float radius;
    float seed;
    int spawnTime;
    int life;
    int type;
} smokeParticle_t;

typedef struct {
    int numSources;
    vec4_t sources[SMOKE_MAX_SOURCES * 3];
} smokeStep_t;

// where smoke was injected lately, so the ray march only covers that
#define SMOKE_BOXES 64
#define SMOKE_BOX_MSEC 100
#define SMOKE_BOX_LIFE 4000
typedef struct {
    int time;
    vec3_t mins, maxs;
} smokeBox_t;

// uniforms, looked up by name in every program
enum {
    SU_PARTICLEDATA,
    SU_MVP,
    SU_VIEWORIGIN,
    SU_VIEWFORWARD,
    SU_VIEWRIGHT,
    SU_VIEWUP,
    SU_VIEWLEFT,
    SU_GRIDAMBIENT,
    SU_GRIDDIRECTED,
    SU_GRIDDIR,
    SU_GRIDSCALE,
    SU_GRIDOFFSET,
    SU_LIGHTPARAMS,
    SU_SHADOWMAP,
    SU_SHADOWMAP2,
    SU_SHADOWMAP3,
    SU_SHADOWMAP4,
    SU_SHADOWMVP,
    SU_SHADOWMVP2,
    SU_SHADOWMVP3,
    SU_SHADOWMVP4,
    SU_SUNPARAMS,
    SU_SUNDIR,
    SU_SUNCOLOR,
    SU_NUMDLIGHTS,
    SU_DLIGHTS,
    SU_DLIGHTCOLORS,
    SU_SMOKEMAPA,
    SU_SMOKEMAPB,
    SU_SCREENDEPTHMAP,
    SU_VIEWINFO,
    SU_DEPTHRECT,
    SU_SMOKECOLOR,
    SU_SCALAR,
    SU_VELOCITY,
    SU_NOISE,
    SU_OBSTACLE,
    SU_GRIDSIZE,
    SU_GRIDMIN,
    SU_VOXELSIZE,
    SU_SHIFT,
    SU_STEP,
    SU_FORCES,
    SU_CLEAR,
    SU_NUMSOURCES,
    SU_SOURCES,
    SU_VOLUMEMIN,
    SU_VOLUMEINVSIZE,
    SU_MARCHPARAMS,
    SU_MARCHMIN,
    SU_MARCHMAX,
    SU_TEXTUREMAP,
    SU_EFFECTRECT,
    SU_NUMHEADS,
    SU_HEADS,
    SU_COUNT
};

static const char* smokeUniformNames[SU_COUNT] = {
    "u_ParticleData", "u_ModelViewProjection", "u_ViewOrigin", "u_ViewForward", "u_ViewRight", "u_ViewUp", "u_ViewLeft",
    "u_GridAmbient", "u_GridDirected", "u_GridDir", "u_GridScale", "u_GridOffset", "u_LightParams",
    "u_ShadowMap", "u_ShadowMap2", "u_ShadowMap3", "u_ShadowMap4",
    "u_ShadowMvp", "u_ShadowMvp2", "u_ShadowMvp3", "u_ShadowMvp4",
    "u_SunParams", "u_SunDir", "u_SunColor", "u_NumDlights", "u_Dlights", "u_DlightColors",
    "u_SmokeMapA", "u_SmokeMapB", "u_ScreenDepthMap", "u_ViewInfo", "u_DepthRect", "u_SmokeColor",
    "u_Scalar", "u_Velocity", "u_Noise", "u_Obstacle", "u_GridSize", "u_GridMin", "u_VoxelSize", "u_Shift",
    "u_Step", "u_Forces", "u_Clear", "u_NumSources", "u_Sources",
    "u_VolumeMin", "u_VolumeInvSize", "u_MarchParams", "u_MarchMin", "u_MarchMax", "u_TextureMap", "u_EffectRect", "u_NumHeads", "u_Heads"};

typedef struct {
    GLuint program;
    GLint loc[SU_COUNT];
} smokeProgram_t;

// volume quality presets
typedef struct {
    int size[3];
    float voxel;
    int steps;
    int divisor;   // ray march resolution divisor
} smokeQuality_t;

static const smokeQuality_t smokeQualities[3] = {
    {{96, 96, 48}, 16.0f, 40, 2},
    {{128, 128, 64}, 12.0f, 56, 2},
    {{160, 160, 80}, 10.0f, 80, 1},
};

static struct {
    // capability
    int caps;
    qboolean warnedFallback;

    // events added this frame
    smokeEvent_t events[SMOKE_MAX_EVENTS];
    int numEvents;

    // simulation clock (game time, ms)
    int lastTime;
    qboolean timeValid;

    smokeEmitter_t emitters[SMOKE_MAX_EMITTERS];

    // particles (mode 1)
    smokeParticle_t particles[SMOKE_MAX_PARTICLES];
    int particleHead;    // ring: next slot to write
    int numParticles;    // live ones are the last numParticles written

    // what the back end draws this frame
    int frameMode;
    int frameNumParticles;
    float particleData[SMOKE_MAX_PARTICLES * SMOKE_PARTICLE_TEXELS * 4];
    smokeStep_t steps[SMOKE_MAX_STEPS];
    int frameNumSteps;
    qboolean frameClear;
    int frameShift[3];
    vec3_t frameGridMin;
    float frameStepTime;   // seconds of the first step, wrapped
    qboolean framePending;
    vec4_t frameHeads[SMOKE_MAX_HEADS];   // missiles in flight: xyz, radius
    int frameNumHeads;

    // volume clock
    int simTime;
    qboolean simValid;
    int gridOrigin[3];   // voxel coordinates of the grid corner
    smokeBox_t boxes[SMOKE_BOXES];
    vec3_t frameVolMin, frameVolMax;
    qboolean frameVolEmpty;
    int quality;         // index into smokeQualities, -1 none

    // synthetic test trails
    vec3_t testAnchor;
    int testCount;
    int testLastTime;

    // GL objects
    qboolean glTried;
    qboolean glFailed;
    qboolean volumeTried;
    qboolean volumeFailed;
    smokeProgram_t particleProgram;
    smokeProgram_t marchProgram;
    smokeProgram_t compositeProgram;
    smokeProgram_t simProgram;
    GLuint vao;
    GLuint dataTex;
    image_t* mapA;
    image_t* mapB;
    GLuint velTex[2];
    GLuint scalarTex[2];
    int current;          // which of the pair holds the latest step
    GLuint noiseTex;
    GLuint obstacleTex;
    GLuint colorTex;
    FBO_t colorFbo;
    int colorWidth, colorHeight;
    int gridSize[3];

    // light grid as 3D textures
    const world_t* gridWorld;
    GLuint gridTex[3];
    vec3_t gridScale;
    vec3_t gridOffset;

    // timing
    GLuint queries[SMOKE_QUERY_FRAMES][2];
    qboolean queryIssued[SMOKE_QUERY_FRAMES][2];
    int queryFrame;
    double statSim, statDraw;
    int statFrames;
    int statLastPrint;
} smoke;

/*
=============================================================================

Set up

=============================================================================
*/

static void* Smoke_GetProc(const char* name) {
    return (void*)SDL_GL_GetProcAddress(name);
}

void R_SmokeInit(void) {
    qboolean particles, volume;

    r_smokeCaps = ri.Cvar_Get("r_smokeCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_smokeCaps, "What missile smoke this renderer can draw: 0 classic only, 1 lit particles, 2 lit particles and volumetric.\nRead only; cg_smoke is clamped to it.");

    r_smokeVolumeQuality = ri.Cvar_Get("r_smokeVolumeQuality", "2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeVolumeQuality, "Quality of volumetric smoke (cg_smoke 2), 1 to 3.\n1: 96x96x48 grid of 16 units, 40 steps, half resolution.\n2: 128x128x64 grid of 12 units, 56 steps, half resolution.\n3: 160x160x80 grid of 10 units, 80 steps, full resolution.");
    ri.Cvar_CheckRange(r_smokeVolumeQuality, 1, 3, qtrue);

    r_smokeOpacity = ri.Cvar_Get("r_smokeOpacity", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeOpacity, "Opacity of lit and volumetric missile smoke (cg_smoke 1 and 2), 0 to 4.");

    r_smokeStats = ri.Cvar_Get("r_smokeStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_smokeStats, "1: print the GPU time of lit and volumetric smoke once a second.\n2: also print the smoke clock and trails every frame.");

    r_smokeTestTrails = ri.Cvar_Get("r_smokeTestTrails", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_smokeTestTrails, "Fly this many synthetic rocket trails in front of where the camera was when it was set, to test and time cg_smoke 1 and 2.");
    ri.Cvar_CheckRange(r_smokeTestTrails, 0, 32, qtrue);

    cg_smoke = ri.Cvar_Get("cg_smoke", "0", CVAR_ARCHIVE);

    Com_Memset(&smoke, 0, sizeof(smoke));
    smoke.quality = -1;

    sTexImage3D = (smokeTexImage3D_t)Smoke_GetProc("glTexImage3D");
    sDispatchCompute = (smokeDispatchCompute_t)Smoke_GetProc("glDispatchCompute");
    sBindImageTexture = (smokeBindImageTexture_t)Smoke_GetProc("glBindImageTexture");
    sMemoryBarrier = (smokeMemoryBarrier_t)Smoke_GetProc("glMemoryBarrier");
    sUniform4fv = (smokeUniform4fv_t)Smoke_GetProc("glUniform4fv");
    sUniform3i = (smokeUniform3i_t)Smoke_GetProc("glUniform3i");

    particles = glRefConfig.framebufferObject && qglesMajorVersion == 0 && QGL_VERSION_ATLEAST(3, 2) &&
                r_postProcess->integer && sTexImage3D && sUniform4fv && sUniform3i;

    // Compute shaders and image stores: GL 4.3, or the two extensions on
    // older core contexts.  macOS stops at 4.1 and has neither.
    volume = particles && sDispatchCompute && sBindImageTexture && sMemoryBarrier &&
             (QGL_VERSION_ATLEAST(4, 3) ||
              (SDL_GL_ExtensionSupported("GL_ARB_compute_shader") && SDL_GL_ExtensionSupported("GL_ARB_shader_image_load_store")));

    smoke.caps = volume ? 2 : (particles ? 1 : 0);
    ri.Cvar_Set("r_smokeCaps", va("%i", smoke.caps));
    ri.Printf(PRINT_ALL, "missile smoke: %s\n", volume ? "lit particles and volumetric" : (particles ? "lit particles (no compute shaders, no volumetric)" : "classic only"));
}

static void Smoke_DeleteProgram(smokeProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void Smoke_DeleteVolume(void) {
    int i;

    for (i = 0; i < 2; i++) {
        if (smoke.velTex[i])
            qglDeleteTextures(1, &smoke.velTex[i]);
        if (smoke.scalarTex[i])
            qglDeleteTextures(1, &smoke.scalarTex[i]);
        smoke.velTex[i] = smoke.scalarTex[i] = 0;
    }
    smoke.quality = -1;
    smoke.simValid = qfalse;
}

void R_SmokeShutdown(void) {
    int i;

    if (glState.currentFBO == &smoke.colorFbo)
        FBO_Bind(NULL);

    if (smoke.glTried) {
        Smoke_DeleteProgram(&smoke.particleProgram);
        Smoke_DeleteProgram(&smoke.marchProgram);
        Smoke_DeleteProgram(&smoke.compositeProgram);
        Smoke_DeleteProgram(&smoke.simProgram);

        if (smoke.vao)
            qglDeleteVertexArrays(1, &smoke.vao);
        if (smoke.dataTex)
            qglDeleteTextures(1, &smoke.dataTex);
        if (smoke.noiseTex)
            qglDeleteTextures(1, &smoke.noiseTex);
        if (smoke.obstacleTex)
            qglDeleteTextures(1, &smoke.obstacleTex);
        if (smoke.colorTex)
            qglDeleteTextures(1, &smoke.colorTex);
        if (smoke.colorFbo.frameBuffer)
            qglDeleteFramebuffers(1, &smoke.colorFbo.frameBuffer);
        for (i = 0; i < 3; i++) {
            if (smoke.gridTex[i])
                qglDeleteTextures(1, &smoke.gridTex[i]);
        }
        Smoke_DeleteVolume();

        for (i = 0; i < SMOKE_QUERY_FRAMES; i++) {
            if (smoke.queries[i][0])
                qglDeleteQueries(2, smoke.queries[i]);
        }
    }

    // images belong to the image system and go with it
    Com_Memset(&smoke, 0, sizeof(smoke));
    smoke.quality = -1;

    if (r_smokeCaps)
        ri.Cvar_Set("r_smokeCaps", "0");
}

/*
=============================================================================

GL helpers

=============================================================================
*/

static void Smoke_BindTexture(int unit, GLenum target, GLuint tex) {
    // units 7 and up are never used by the rest of the renderer, so they
    // need no tracking; in emulated DSA this also keeps the active unit known
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, target, tex);
}

static GLuint Smoke_NewTexture(GLenum target, GLint filter, GLint wrap) {
    GLuint tex;

    qglGenTextures(1, &tex);
    Smoke_BindTexture(STMU_EDIT, target, tex);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_S, wrap);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_T, wrap);
    if (target == GL_TEXTURE_3D)
        qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_R, wrap);
    return tex;
}

static void Smoke_Upload3D(GLuint tex, GLint internalFormat, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    Smoke_BindTexture(STMU_EDIT, GL_TEXTURE_3D, tex);
    // glTexImage3D has no DSA form in the loader: point the active unit at
    // the texture for the call.  With real DSA the renderer leaves the
    // active unit at 0, so put it back.
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0 + STMU_EDIT);
    sTexImage3D(GL_TEXTURE_3D, 0, internalFormat, w, h, d, 0, format, type, data);
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0);
}

static GLuint Smoke_CompileShader(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "smoke shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean Smoke_LinkProgram(smokeProgram_t* p, const char* name, const char* header, const char* vs, const char* fs, const char* cs) {
    GLuint shaders[2];
    int n = 0, i;
    GLint status = 0;

    Com_Memset(p, 0, sizeof(*p));

    if (cs) {
        shaders[n] = Smoke_CompileShader(GL_COMPUTE_SHADER, header, cs, name);
        if (!shaders[n])
            return qfalse;
        n++;
    } else {
        shaders[n] = Smoke_CompileShader(GL_VERTEX_SHADER, header, vs, name);
        if (!shaders[n])
            return qfalse;
        n++;
        shaders[n] = Smoke_CompileShader(GL_FRAGMENT_SHADER, header, fs, name);
        if (!shaders[n]) {
            qglDeleteShader(shaders[0]);
            return qfalse;
        }
        n++;
    }

    p->program = qglCreateProgram();
    for (i = 0; i < n; i++)
        qglAttachShader(p->program, shaders[i]);
    qglLinkProgram(p->program);
    for (i = 0; i < n; i++) {
        qglDetachShader(p->program, shaders[i]);
        qglDeleteShader(shaders[i]);
    }

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "smoke program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < SU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, smokeUniformNames[i]);

    return qtrue;
}

static void Smoke_Use(const smokeProgram_t* p) {
    GL_UseProgram(p->program);
}

static void Smoke_SetInt(const smokeProgram_t* p, int u, int v) {
    if (p->loc[u] >= 0)
        qglUniform1i(p->loc[u], v);
}

static void Smoke_SetFloat(const smokeProgram_t* p, int u, float v) {
    if (p->loc[u] >= 0)
        qglUniform1f(p->loc[u], v);
}

static void Smoke_SetVec3(const smokeProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void Smoke_SetVec4(const smokeProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void Smoke_SetVec4Array(const smokeProgram_t* p, int u, const vec4_t* v, int count) {
    if (p->loc[u] >= 0 && count > 0)
        sUniform4fv(p->loc[u], count, (const GLfloat*)v);
}

static void Smoke_SetMat4(const smokeProgram_t* p, int u, const float* m) {
    if (p->loc[u] >= 0)
        qglUniformMatrix4fv(p->loc[u], 1, GL_FALSE, m);
}

static void Smoke_SetIVec3(const smokeProgram_t* p, int u, const int* v) {
    if (p->loc[u] >= 0)
        sUniform3i(p->loc[u], v[0], v[1], v[2]);
}

// Samplers keep fixed units for the life of a program.
static void Smoke_BindSamplers(const smokeProgram_t* p) {
    Smoke_Use(p);
    Smoke_SetInt(p, SU_PARTICLEDATA, STMU_DATA);
    Smoke_SetInt(p, SU_GRIDAMBIENT, STMU_GRID_AMBIENT);
    Smoke_SetInt(p, SU_GRIDDIRECTED, STMU_GRID_DIRECTED);
    Smoke_SetInt(p, SU_GRIDDIR, STMU_GRID_DIR);
    Smoke_SetInt(p, SU_SHADOWMAP, STMU_SHADOW1);
    Smoke_SetInt(p, SU_SHADOWMAP2, STMU_SHADOW2);
    Smoke_SetInt(p, SU_SHADOWMAP3, STMU_SHADOW3);
    Smoke_SetInt(p, SU_SHADOWMAP4, STMU_SHADOW4);
    Smoke_SetInt(p, SU_SMOKEMAPA, STMU_MAP_A);
    Smoke_SetInt(p, SU_SMOKEMAPB, STMU_MAP_B);
    Smoke_SetInt(p, SU_SCREENDEPTHMAP, STMU_DEPTH);
    Smoke_SetInt(p, SU_SCALAR, STMU_SCALAR);
    Smoke_SetInt(p, SU_VELOCITY, STMU_VELOCITY);
    Smoke_SetInt(p, SU_NOISE, STMU_NOISE);
    Smoke_SetInt(p, SU_OBSTACLE, STMU_OBSTACLE);
    Smoke_SetInt(p, SU_TEXTUREMAP, STMU_COLOR);
}

// A soft blob with neutral six way response, used when the flipbooks are
// missing from the game data.
static image_t* Smoke_FallbackMap(const char* name, qboolean isB) {
    byte* data = ri.Hunk_AllocateTempMemory(64 * 64 * 4);
    image_t* image;
    int x, y;

    for (y = 0; y < 64; y++) {
        for (x = 0; x < 64; x++) {
            float dx = (x + 0.5f) / 32.0f - 1.0f;
            float dy = (y + 0.5f) / 32.0f - 1.0f;
            float a = 1.0f - (dx * dx + dy * dy);
            byte* p = data + (y * 64 + x) * 4;

            a = a > 0.0f ? a * a : 0.0f;
            p[0] = p[1] = 160;
            p[2] = isB ? (byte)(a * 255.0f) : 160;
            p[3] = isB ? 255 : 160;
        }
    }
    image = R_CreateImage(name, data, 64, 64, IMGTYPE_COLORALPHA, IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE | IMGFLAG_NOLIGHTSCALE, 0);
    ri.Hunk_FreeTempMemory(data);
    return image;
}

/*
Programs, the particle data texture and the flipbooks.  Built the first
time smoke is drawn, so cg_smoke 0 costs nothing.
*/
static qboolean Smoke_InitGL(void) {
    const char* header = "#version 150\n";
    imgFlags_t flags = IMGFLAG_MIPMAP | IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE | IMGFLAG_NOLIGHTSCALE;
    int i;

    if (smoke.glTried)
        return !smoke.glFailed;
    smoke.glTried = qtrue;

    if (!Smoke_LinkProgram(&smoke.particleProgram, "smoke_particle", header, fallbackShader_smoke_particle_vp, fallbackShader_smoke_particle_fp, NULL) ||
        !Smoke_LinkProgram(&smoke.compositeProgram, "smoke_composite", header, fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_composite_fp, NULL) ||
        !Smoke_LinkProgram(&smoke.marchProgram, "smoke_march", header, fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_march_fp, NULL)) {
        smoke.glFailed = qtrue;
        smoke.caps = 0;
        ri.Cvar_Set("r_smokeCaps", "0");
        ri.Printf(PRINT_WARNING, "missile smoke shaders failed: using classic smoke\n");
        return qfalse;
    }
    Smoke_BindSamplers(&smoke.particleProgram);
    Smoke_BindSamplers(&smoke.compositeProgram);
    Smoke_BindSamplers(&smoke.marchProgram);

    qglGenVertexArrays(1, &smoke.vao);

    smoke.dataTex = Smoke_NewTexture(GL_TEXTURE_2D, GL_NEAREST, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(smoke.dataTex, GL_TEXTURE_2D, 0, GL_RGBA32F, SMOKE_PARTICLE_TEXELS, SMOKE_MAX_PARTICLES, 0, GL_RGBA, GL_FLOAT, NULL);

    smoke.mapA = R_FindImageFile("gfx/smoke/smoke6a", IMGTYPE_COLORALPHA, flags);
    smoke.mapB = R_FindImageFile("gfx/smoke/smoke6b", IMGTYPE_COLORALPHA, flags);
    if (!smoke.mapA || !smoke.mapB) {
        ri.Printf(PRINT_WARNING, "gfx/smoke flipbooks missing: lit smoke uses plain blobs\n");
        smoke.mapA = Smoke_FallbackMap("*smoke6a", qfalse);
        smoke.mapB = Smoke_FallbackMap("*smoke6b", qtrue);
    }

    for (i = 0; i < SMOKE_QUERY_FRAMES; i++)
        qglGenQueries(2, smoke.queries[i]);

    return qtrue;
}

/*
The compute program, the tiling noise, the empty obstacle volume and the
grid textures.  Rebuilt when r_smokeVolumeQuality changes.
*/
static qboolean Smoke_InitVolume(void) {
    int q = r_smokeVolumeQuality->integer - 1;
    const smokeQuality_t* sq;
    int i;
    byte* noise;
    byte zero = 0;

    if (smoke.volumeFailed)
        return qfalse;

    if (!smoke.volumeTried) {
        smoke.volumeTried = qtrue;
        if (!Smoke_LinkProgram(&smoke.simProgram, "smoke_sim", "#version 430\n", NULL, NULL, fallbackShader_smoke_sim_cp)) {
            smoke.volumeFailed = qtrue;
            smoke.caps = 1;
            ri.Cvar_Set("r_smokeCaps", "1");
            ri.Printf(PRINT_WARNING, "volumetric smoke compute shader failed: cg_smoke 2 falls back to lit particles\n");
            return qfalse;
        }
        Smoke_BindSamplers(&smoke.simProgram);

        // value noise lattice: trilinear filtering of random texels
        noise = ri.Hunk_AllocateTempMemory(32 * 32 * 32 * 4);
        for (i = 0; i < 32 * 32 * 32 * 4; i++)
            noise[i] = (byte)(rand() & 0xff);
        smoke.noiseTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_REPEAT);
        Smoke_Upload3D(smoke.noiseTex, GL_RGBA8, 32, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, noise);
        ri.Hunk_FreeTempMemory(noise);

        // the world as an obstacle comes later; for now nothing is solid
        smoke.obstacleTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.obstacleTex, GL_R8, 1, 1, 1, GL_RED, GL_UNSIGNED_BYTE, &zero);
    }

    q = (int)Com_Clamp(0, 2, q);
    if (smoke.quality == q)
        return qtrue;

    Smoke_DeleteVolume();
    sq = &smokeQualities[q];

    for (i = 0; i < 2; i++) {
        smoke.velTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_BORDER);
        Smoke_Upload3D(smoke.velTex[i], GL_RGBA16F, sq->size[0], sq->size[1], sq->size[2], GL_RGBA, GL_HALF_FLOAT, NULL);
        smoke.scalarTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_BORDER);
        Smoke_Upload3D(smoke.scalarTex[i], GL_RG16F, sq->size[0], sq->size[1], sq->size[2], GL_RG, GL_HALF_FLOAT, NULL);
    }
    VectorCopy(sq->size, smoke.gridSize);
    smoke.quality = q;
    smoke.simValid = qfalse;
    return qtrue;
}

/*
The light grid of the map as three 3D textures: ambient, directed colour and
direction.  Cells inside solids hold no light; they borrow from their lit
neighbours so filtering does not drag black into the smoke near walls.
*/
static void Smoke_BuildLightGrid(void) {
    const world_t* w = tr.world;
    int bx, by, bz, n, i, j, pass;
    float *amb, *dir, *col;
    byte* valid;
    byte* dirBytes;
    uint16_t* half;

    if (smoke.gridWorld == w)
        return;

    for (i = 0; i < 3; i++) {
        if (smoke.gridTex[i])
            qglDeleteTextures(1, &smoke.gridTex[i]);
        smoke.gridTex[i] = 0;
    }
    smoke.gridWorld = w;

    if (!w || !w->lightGridData)
        return;

    bx = w->lightGridBounds[0];
    by = w->lightGridBounds[1];
    bz = w->lightGridBounds[2];
    n = bx * by * bz;
    if (n <= 0)
        return;

    amb = ri.Malloc(sizeof(float) * 3 * n);
    col = ri.Malloc(sizeof(float) * 3 * n);
    dir = ri.Malloc(sizeof(float) * 3 * n);
    valid = ri.Malloc(n);

    for (i = 0; i < n; i++) {
        const byte* data = w->lightGridData + i * 8;
        int lat = data[7] * (FUNCTABLE_SIZE / 256);
        int lng = data[6] * (FUNCTABLE_SIZE / 256);
        float c[6];

        // an HDR grid when the map has one, else the bytes of the BSP
        for (j = 0; j < 6; j++)
            c[j] = w->lightGrid16 ? w->lightGrid16[i * 6 + j] / 257.0f : data[j];

        valid[i] = (c[0] + c[1] + c[2] + c[3] + c[4] + c[5]) > 0.0f;
        // the same scaling models get (R_SetupEntityLighting), so smoke
        // sits in the light like a player standing there
        for (j = 0; j < 3; j++) {
            float a = c[j] * r_ambientScale->value + tr.identityLight * 32.0f;
            amb[i * 3 + j] = MIN(a, tr.identityLightByte) / 255.0f;
            col[i * 3 + j] = c[3 + j] * r_directedScale->value / 255.0f;
        }
        dir[i * 3 + 0] = tr.sinTable[(lat + (FUNCTABLE_SIZE / 4)) & FUNCTABLE_MASK] * tr.sinTable[lng];
        dir[i * 3 + 1] = tr.sinTable[lat] * tr.sinTable[lng];
        dir[i * 3 + 2] = tr.sinTable[(lng + (FUNCTABLE_SIZE / 4)) & FUNCTABLE_MASK];
    }

    // grow lit cells into solid ones, a few cells deep
    for (pass = 0; pass < 3; pass++) {
        byte* next = ri.Malloc(n);
        Com_Memcpy(next, valid, n);
        for (i = 0; i < n; i++) {
            int x = i % bx, y = (i / bx) % by, z = i / (bx * by);
            int k, count = 0;
            static const int offs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            vec3_t a = {0, 0, 0}, c = {0, 0, 0}, d = {0, 0, 0};

            if (valid[i])
                continue;
            for (k = 0; k < 6; k++) {
                int nx = x + offs[k][0], ny = y + offs[k][1], nz = z + offs[k][2], ni;
                if (nx < 0 || ny < 0 || nz < 0 || nx >= bx || ny >= by || nz >= bz)
                    continue;
                ni = nx + ny * bx + nz * bx * by;
                if (!valid[ni])
                    continue;
                VectorAdd(a, &amb[ni * 3], a);
                VectorAdd(c, &col[ni * 3], c);
                VectorAdd(d, &dir[ni * 3], d);
                count++;
            }
            if (count) {
                VectorScale(a, 1.0f / count, &amb[i * 3]);
                VectorScale(c, 1.0f / count, &col[i * 3]);
                VectorNormalize2(d, &dir[i * 3]);
                next[i] = 1;
            }
        }
        Com_Memcpy(valid, next, n);
        ri.Free(next);
    }

    half = ri.Malloc(sizeof(uint16_t) * 4 * n);
    dirBytes = ri.Malloc(4 * n);

    for (pass = 0; pass < 2; pass++) {
        const float* src = pass ? col : amb;
        for (i = 0; i < n; i++) {
            for (j = 0; j < 3; j++)
                half[i * 4 + j] = FloatToHalf(src[i * 3 + j]);
            half[i * 4 + 3] = FloatToHalf(1.0f);
        }
        smoke.gridTex[pass] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.gridTex[pass], GL_RGBA16F, bx, by, bz, GL_RGBA, GL_HALF_FLOAT, half);
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < 3; j++)
            dirBytes[i * 4 + j] = (byte)Com_Clamp(0, 255, (dir[i * 3 + j] * 0.5f + 0.5f) * 255.0f + 0.5f);
        dirBytes[i * 4 + 3] = 255;
    }
    smoke.gridTex[2] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
    Smoke_Upload3D(smoke.gridTex[2], GL_RGBA8, bx, by, bz, GL_RGBA, GL_UNSIGNED_BYTE, dirBytes);

    // texture coordinate of a world point: cell centres sit on texel centres
    for (i = 0; i < 3; i++) {
        smoke.gridScale[i] = w->lightGridInverseSize[i] / w->lightGridBounds[i];
        smoke.gridOffset[i] = (0.5f - w->lightGridOrigin[i] * w->lightGridInverseSize[i]) / w->lightGridBounds[i];
    }

    ri.Free(amb);
    ri.Free(col);
    ri.Free(dir);
    ri.Free(valid);
    ri.Free(half);
    ri.Free(dirBytes);
}

static qboolean Smoke_EnsureColorTarget(int divisor) {
    int w = glConfig.vidWidth / divisor;
    int h = glConfig.vidHeight / divisor;
    GLenum status;

    if (smoke.colorTex && smoke.colorWidth == w && smoke.colorHeight == h)
        return qtrue;

    if (glState.currentFBO == &smoke.colorFbo)
        FBO_Bind(NULL);
    if (smoke.colorTex)
        qglDeleteTextures(1, &smoke.colorTex);
    if (smoke.colorFbo.frameBuffer)
        qglDeleteFramebuffers(1, &smoke.colorFbo.frameBuffer);
    Com_Memset(&smoke.colorFbo, 0, sizeof(smoke.colorFbo));

    smoke.colorTex = Smoke_NewTexture(GL_TEXTURE_2D, GL_LINEAR, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(smoke.colorTex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

    // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
    Q_strncpyz(smoke.colorFbo.name, "_smoke", sizeof(smoke.colorFbo.name));
    smoke.colorFbo.index = -1;
    smoke.colorFbo.width = w;
    smoke.colorFbo.height = h;
    qglGenFramebuffers(1, &smoke.colorFbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(smoke.colorFbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, smoke.colorTex, 0);
    status = qglCheckNamedFramebufferStatusEXT(smoke.colorFbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "smoke target incomplete (0x%x)\n", status);
        return qfalse;
    }

    smoke.colorWidth = w;
    smoke.colorHeight = h;
    return qtrue;
}

/*
=============================================================================

Front end: events, emitters, particles, simulation steps

=============================================================================
*/

int R_SmokeMode(void) {
    int mode;

    if (!cg_smoke)
        return 0;
    mode = cg_smoke->integer;
    if (mode > smoke.caps) {
        if (mode >= 2 && smoke.caps == 1 && !smoke.warnedFallback) {
            ri.Printf(PRINT_ALL, "cg_smoke 2 needs compute shaders (OpenGL 4.3): using lit particles instead\n");
            smoke.warnedFallback = qtrue;
        }
        mode = smoke.caps;
    }
    return mode < 0 ? 0 : mode;
}

void R_SmokeAddEvent(const refEntity_t* ent) {
    smokeEvent_t* ev;

    if (smoke.numEvents >= SMOKE_MAX_EVENTS)
        return;
    if (Q_isnan(ent->origin[0]) || Q_isnan(ent->origin[1]) || Q_isnan(ent->origin[2]))
        return;

    ev = &smoke.events[smoke.numEvents++];
    VectorCopy(ent->origin, ev->origin);
    VectorCopy(ent->oldorigin, ev->velocity);
    ev->radius = ent->radius;
    ev->time = ent->frame;
    ev->life = ent->oldframe > 0 ? ent->oldframe : 1000;
    ev->emitter = ent->skinNum;
    ev->type = ent->hModel;
}

static void Smoke_Clear(void) {
    Com_Memset(smoke.emitters, 0, sizeof(smoke.emitters));
    smoke.numParticles = 0;
    smoke.particleHead = 0;
    smoke.simValid = qfalse;
    smoke.testLastTime = 0;
}

static float Smoke_Hash(int a, int b) {
    unsigned int h = (unsigned int)a * 0x9E3779B1u ^ ((unsigned int)b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return (h & 0xFFFFFF) / (float)0x1000000;
}

static smokeEmitter_t* Smoke_FindEmitter(int id, qboolean create) {
    smokeEmitter_t* free = NULL;
    smokeEmitter_t* oldest = NULL;
    int i;

    for (i = 0; i < SMOKE_MAX_EMITTERS; i++) {
        smokeEmitter_t* e = &smoke.emitters[i];
        if (e->active && e->id == id)
            return e;
        if (!e->active && !free)
            free = e;
        if (e->active && (!oldest || e->hist[e->count - 1].time < oldest->hist[oldest->count - 1].time))
            oldest = e;
    }
    if (!create)
        return NULL;
    if (!free)
        free = oldest;
    Com_Memset(free, 0, sizeof(*free));
    free->active = qtrue;
    free->id = id;
    return free;
}

static void Smoke_SpawnParticle(const smokeEvent_t* ev) {
    smokeParticle_t* p = &smoke.particles[smoke.particleHead];

    VectorCopy(ev->origin, p->origin);
    VectorCopy(ev->velocity, p->velocity);
    p->radius = ev->radius;
    p->seed = Smoke_Hash(ev->emitter, ev->time);
    p->spawnTime = ev->time;
    p->life = ev->life;
    p->type = ev->type;

    smoke.particleHead = (smoke.particleHead + 1) % SMOKE_MAX_PARTICLES;
    if (smoke.numParticles < SMOKE_MAX_PARTICLES)
        smoke.numParticles++;
}

static void Smoke_AcceptEvent(const smokeEvent_t* ev, int mode) {
    smokeEmitter_t* e = Smoke_FindEmitter(ev->emitter, qtrue);

    if (e->count) {
        const smokeEvent_t* last = &e->hist[e->count - 1];
        // the same puff from a second view of this frame
        if (ev->time <= last->time)
            return;
        // the entity number was reused for a new missile
        if (ev->time - last->time > SMOKE_TRAIL_GAP || ev->type != last->type)
            e->count = 0;
    }
    if (e->count == SMOKE_HISTORY) {
        memmove(e->hist, e->hist + 1, sizeof(e->hist[0]) * (SMOKE_HISTORY - 1));
        e->count--;
    }
    e->hist[e->count++] = *ev;

    if (mode == 1)
        Smoke_SpawnParticle(ev);
}

/*
Synthetic rocket trails for testing and timing: straight 900 u/s flights
through a point in front of where the camera was, one new rocket every
1.6 s per trail.
*/
static void Smoke_TestTrails(const trRefdef_t* refdef, int mode) {
    int n = r_smokeTestTrails->integer;
    int t, k;

    if (n != smoke.testCount) {
        smoke.testCount = n;
        VectorMA(refdef->vieworg, 700.0f, refdef->viewaxis[0], smoke.testAnchor);
        smoke.testLastTime = refdef->time;
    }
    if (n <= 0)
        return;

    if (smoke.testLastTime > refdef->time || refdef->time - smoke.testLastTime > 1000)
        smoke.testLastTime = refdef->time;

    for (t = smoke.testLastTime - smoke.testLastTime % 25 + 25; t <= refdef->time; t += 25) {
        for (k = 0; k < n; k++) {
            int phase = t + k * 1600 / n;
            int cycle = phase / 1600;
            float u = (phase % 1600) / 1000.0f;   // seconds into this flight
            float ang = (k * 2.399963f) + cycle * 0.7f;
            vec3_t dir, side, pos;
            smokeEvent_t ev;

            if (u > 1.3f)
                continue;   // the rocket has hit something; let the trail rest

            VectorSet(dir, cos(ang), sin(ang), 0.15f * sin(ang * 3.0f));
            VectorNormalize(dir);
            VectorSet(side, -dir[1], dir[0], 0.0f);
            VectorMA(smoke.testAnchor, (k - n * 0.5f) * 24.0f, side, pos);
            pos[2] += ((k * 37) % 120) - 60.0f;
            VectorMA(pos, -585.0f + 900.0f * u, dir, pos);

            Com_Memset(&ev, 0, sizeof(ev));
            VectorCopy(pos, ev.origin);
            VectorScale(dir, 900.0f, ev.velocity);
            ev.radius = 32.0f;
            ev.time = t;
            ev.life = 2000;
            ev.emitter = 0x10000 + k * 4096 + (cycle & 4095);
            ev.type = SMOKE_TYPE_ROCKET;
            Smoke_AcceptEvent(&ev, mode);
        }
    }
    smoke.testLastTime = refdef->time;
}

static int Smoke_SortDepth(const void* a, const void* b) {
    float da = ((const float*)a)[0];
    float db = ((const float*)b)[0];
    return (da < db) - (da > db);
}

/*
Where a particle is at a given age.  Closed form, so any frame rate and any
seek give the same answer.  The curl noise swirl is added on the GPU.
*/
static void Smoke_ParticleState(const smokeParticle_t* p, float age, vec3_t pos, float* radius, float* alpha, float* rotation, float* heat, float* swirl) {
    float life = p->life * 0.001f;
    float x = Com_Clamp(0.0f, 1.0f, age / life);
    float tau = 0.45f;
    float drag = tau * (1.0f - exp(-age / tau));
    vec3_t v;
    float s1 = p->seed, s2 = Smoke_Hash((int)(p->seed * 65536.0f), 7), s3 = Smoke_Hash((int)(p->seed * 65536.0f), 13);
    qboolean grenade = p->type == SMOKE_TYPE_GRENADE;

    // a little of the missile's speed plus a random push
    VectorScale(p->velocity, 0.035f, v);
    v[0] += (s1 - 0.5f) * 40.0f;
    v[1] += (s2 - 0.5f) * 40.0f;
    v[2] += (s3 - 0.5f) * 30.0f;

    VectorMA(p->origin, drag, v, pos);
    pos[2] += (grenade ? 8.0f : 16.0f) * age;   // warm smoke rises

    // the trail widens as it ages, from a tight wake to a broad cloud
    *radius = 6.0f + p->radius * (grenade ? 1.0f : 1.5f) * pow(x, 0.5f);
    *alpha = Com_Clamp(0.0f, 1.0f, age / 0.12f) * pow(1.0f - x, 1.5f) * (grenade ? 0.45f : 0.5f);
    *rotation = s1 * 6.2831853f + (s2 - 0.5f) * 1.4f * age;
    *heat = grenade ? 0.0f : exp(-age / 0.05f);
    *swirl = 26.0f * (1.0f - exp(-age / 0.8f));
}

static void Smoke_BuildParticles(const trRefdef_t* refdef) {
    static float order[SMOKE_MAX_PARTICLES][2];
    int i, n = 0, first;
    float* out;

    // retire the oldest from the tail while they are dead
    first = (smoke.particleHead - smoke.numParticles + SMOKE_MAX_PARTICLES) % SMOKE_MAX_PARTICLES;
    while (smoke.numParticles > 0) {
        const smokeParticle_t* p = &smoke.particles[first];
        if (refdef->time - p->spawnTime < p->life)
            break;
        first = (first + 1) % SMOKE_MAX_PARTICLES;
        smoke.numParticles--;
    }

    for (i = 0; i < smoke.numParticles; i++) {
        int idx = (first + i) % SMOKE_MAX_PARTICLES;
        const smokeParticle_t* p = &smoke.particles[idx];
        float age = (refdef->time - p->spawnTime) * 0.001f;
        vec3_t pos, delta;
        float radius, alpha, rotation, heat, swirl;

        if (age < 0.0f || age * 1000.0f >= p->life)
            continue;
        Smoke_ParticleState(p, age, pos, &radius, &alpha, &rotation, &heat, &swirl);
        VectorSubtract(pos, refdef->vieworg, delta);
        order[n][0] = DotProduct(delta, refdef->viewaxis[0]);
        if (order[n][0] < -radius * 2.0f)
            continue;   // behind the camera
        order[n][1] = (float)idx;
        n++;
    }

    // back to front
    qsort(order, n, sizeof(order[0]), Smoke_SortDepth);

    out = smoke.particleData;
    for (i = 0; i < n; i++) {
        const smokeParticle_t* p = &smoke.particles[(int)order[i][1]];
        float age = (refdef->time - p->spawnTime) * 0.001f;
        vec3_t pos;
        float radius, alpha, rotation, heat, swirl;

        Smoke_ParticleState(p, age, pos, &radius, &alpha, &rotation, &heat, &swirl);

        out[0] = pos[0];
        out[1] = pos[1];
        out[2] = pos[2];
        out[3] = radius;
        out[4] = p->origin[0] / 140.0f + p->seed * 17.0f;
        out[5] = p->origin[1] / 140.0f + p->seed * 5.0f;
        out[6] = p->origin[2] / 140.0f;
        out[7] = swirl;
        out[8] = age / (p->life * 0.001f);
        out[9] = alpha;
        out[10] = rotation;
        out[11] = heat;
        out[12] = age;
        out[13] = out[14] = out[15] = 0.0f;
        out += SMOKE_PARTICLE_TEXELS * 4;
    }
    smoke.frameNumParticles = n;
}

// position of an emitter at time t, from its event history
static qboolean Smoke_EmitterPos(const smokeEmitter_t* e, int t, vec3_t out) {
    int i;

    if (!e->count || t < e->hist[0].time || t > e->hist[e->count - 1].time)
        return qfalse;
    for (i = 1; i < e->count; i++) {
        if (t <= e->hist[i].time) {
            const smokeEvent_t* a = &e->hist[i - 1];
            const smokeEvent_t* b = &e->hist[i];
            float f = (b->time > a->time) ? (t - a->time) / (float)(b->time - a->time) : 1.0f;
            out[0] = a->origin[0] + (b->origin[0] - a->origin[0]) * f;
            out[1] = a->origin[1] + (b->origin[1] - a->origin[1]) * f;
            out[2] = a->origin[2] + (b->origin[2] - a->origin[2]) * f;
            return qtrue;
        }
    }
    VectorCopy(e->hist[e->count - 1].origin, out);
    return qtrue;
}

// one box per 100 ms of injection
static void Smoke_AddBox(int time, const vec3_t p) {
    smokeBox_t* b = &smoke.boxes[(time / SMOKE_BOX_MSEC) % SMOKE_BOXES];

    if (b->time / SMOKE_BOX_MSEC != time / SMOKE_BOX_MSEC) {
        b->time = time;
        VectorCopy(p, b->mins);
        VectorCopy(p, b->maxs);
        return;
    }
    AddPointToBounds(p, b->mins, b->maxs);
}

static void Smoke_ActiveBounds(int now) {
    int i;

    ClearBounds(smoke.frameVolMin, smoke.frameVolMax);
    smoke.frameVolEmpty = qtrue;
    for (i = 0; i < SMOKE_BOXES; i++) {
        const smokeBox_t* b = &smoke.boxes[i];
        if (b->time <= 0 || now - b->time > SMOKE_BOX_LIFE || b->time > now)
            continue;
        AddPointToBounds(b->mins, smoke.frameVolMin, smoke.frameVolMax);
        AddPointToBounds(b->maxs, smoke.frameVolMin, smoke.frameVolMax);
        smoke.frameVolEmpty = qfalse;
    }
    if (smoke.frameVolEmpty)
        return;
    // room for the smoke to spread and rise after it was injected
    for (i = 0; i < 3; i++) {
        smoke.frameVolMin[i] -= 150.0f;
        smoke.frameVolMax[i] += i == 2 ? 300.0f : 150.0f;
    }
}

static void Smoke_BuildStep(smokeStep_t* step, int t0, int t1) {
    int i;

    step->numSources = 0;
    for (i = 0; i < SMOKE_MAX_EMITTERS && step->numSources < SMOKE_MAX_SOURCES; i++) {
        const smokeEmitter_t* e = &smoke.emitters[i];
        const smokeEvent_t* last;
        vec3_t a, b;
        int ta, tb;
        float* s;
        qboolean grenade;

        if (!e->active || !e->count)
            continue;
        last = &e->hist[e->count - 1];
        ta = MAX(t0, e->hist[0].time);
        tb = MIN(t1, last->time);
        if (tb <= ta && !(e->count == 1 && last->time > t0 && last->time <= t1))
            continue;
        if (!Smoke_EmitterPos(e, ta, a) || !Smoke_EmitterPos(e, MAX(ta, tb), b))
            continue;

        grenade = last->type == SMOKE_TYPE_GRENADE;
        s = step->sources[step->numSources * 3];
        s[0] = a[0];
        s[1] = a[1];
        s[2] = a[2];
        s[3] = grenade ? 20.0f : 16.0f;           // radius
        s[4] = b[0];
        s[5] = b[1];
        s[6] = b[2];
        s[7] = grenade ? 0.4f : 0.9f;             // density
        s[8] = last->velocity[0] * 0.06f;
        s[9] = last->velocity[1] * 0.06f;
        s[10] = last->velocity[2] * 0.06f;
        s[11] = grenade ? 0.1f : 0.6f;            // heat: the rocket motor
        step->numSources++;

        Smoke_AddBox(t1, a);
        Smoke_AddBox(t1, b);
    }
}

static void Smoke_PlanVolume(const trRefdef_t* refdef) {
    const smokeQuality_t* sq = &smokeQualities[(int)Com_Clamp(0, 2, r_smokeVolumeQuality->integer - 1)];
    int target = refdef->time - SMOKE_SIM_LAG;
    int origin[3], i, n = 0;
    vec3_t center;

    smoke.frameNumSteps = 0;
    smoke.frameClear = qfalse;

    if (!smoke.simValid || target < smoke.simTime || target - smoke.simTime > SMOKE_MAX_STEPS * SMOKE_STEP_MSEC) {
        // start over: a new map, a seek or a long stall
        smoke.simTime = target - (target % SMOKE_STEP_MSEC);
        smoke.simValid = qtrue;
        smoke.frameClear = qtrue;
        Com_Memset(smoke.boxes, 0, sizeof(smoke.boxes));
    }

    // the grid sits around the camera, pushed forward a little since smoke
    // behind it is not seen
    VectorMA(refdef->vieworg, sq->size[0] * sq->voxel * 0.25f, refdef->viewaxis[0], center);
    for (i = 0; i < 3; i++)
        origin[i] = (int)floor(center[i] / sq->voxel) - sq->size[i] / 2;

    if (smoke.frameClear) {
        VectorClear(smoke.frameShift);
    } else {
        for (i = 0; i < 3; i++)
            smoke.frameShift[i] = origin[i] - smoke.gridOrigin[i];
    }
    for (i = 0; i < 3; i++) {
        smoke.gridOrigin[i] = origin[i];
        smoke.frameGridMin[i] = origin[i] * sq->voxel;
    }

    smoke.frameStepTime = (smoke.simTime % 1000000) * 0.001f;
    while (smoke.simTime + SMOKE_STEP_MSEC <= target) {
        if (n == SMOKE_MAX_STEPS) {
            // too far behind (a slow frame): skip ahead rather than stall
            smoke.simTime = target - (target % SMOKE_STEP_MSEC);
            break;
        }
        Smoke_BuildStep(&smoke.steps[n], smoke.simTime, smoke.simTime + SMOKE_STEP_MSEC);
        smoke.simTime += SMOKE_STEP_MSEC;
        n++;
    }
    smoke.frameNumSteps = n;
    Smoke_ActiveBounds(smoke.simTime);
}

/*
Called once per world scene, after the cgame has added its entities.
*/
void R_SmokeBeginScene(const trRefdef_t* refdef) {
    int mode = R_SmokeMode();
    int i;

    smoke.framePending = qfalse;

    if (mode <= 0) {
        smoke.numEvents = 0;
        if (smoke.numParticles || smoke.simValid)
            Smoke_Clear();
        smoke.frameMode = 0;
        return;
    }

    // a seek back, or a jump ahead longer than any smoke lives
    if (smoke.timeValid && (refdef->time < smoke.lastTime || refdef->time - smoke.lastTime > 4000))
        Smoke_Clear();
    smoke.lastTime = refdef->time;
    smoke.timeValid = qtrue;

    if (mode != smoke.frameMode) {
        Smoke_Clear();
        smoke.frameMode = mode;
    }

    for (i = 0; i < smoke.numEvents; i++)
        Smoke_AcceptEvent(&smoke.events[i], mode);
    smoke.numEvents = 0;

    Smoke_TestTrails(refdef, mode);

    // forget trails that ended long ago
    for (i = 0; i < SMOKE_MAX_EMITTERS; i++) {
        smokeEmitter_t* e = &smoke.emitters[i];
        if (e->active && e->count && refdef->time - e->hist[e->count - 1].time > 1000)
            e->active = qfalse;
    }

    // The missiles themselves: their glow sprites write no depth, so the
    // smoke passes are told where they are and keep the smoke behind them
    // from covering them.
    smoke.frameNumHeads = 0;
    for (i = 0; i < SMOKE_MAX_EMITTERS && smoke.frameNumHeads < SMOKE_MAX_HEADS; i++) {
        const smokeEmitter_t* e = &smoke.emitters[i];
        const smokeEvent_t* last;
        float* h;
        float dt;

        if (!e->active || !e->count)
            continue;
        last = &e->hist[e->count - 1];
        if (refdef->time - last->time > 60)
            continue;
        dt = (refdef->time - last->time) * 0.001f;
        h = smoke.frameHeads[smoke.frameNumHeads++];
        VectorMA(last->origin, dt, last->velocity, h);
        h[3] = SMOKE_HEAD_RADIUS;
    }

    if (r_smokeStats->integer >= 2) {
        int active = 0, newest = -1;
        for (i = 0; i < SMOKE_MAX_EMITTERS; i++) {
            if (smoke.emitters[i].active && smoke.emitters[i].count) {
                active++;
                newest = MAX(newest, smoke.emitters[i].hist[smoke.emitters[i].count - 1].time);
            }
        }
        ri.Printf(PRINT_ALL, "smoke debug: time %i  emitters %i  newest event %i  heads %i\n", refdef->time, active, newest, smoke.frameNumHeads);
    }

    if (mode == 1) {
        Smoke_BuildParticles(refdef);
    } else {
        smoke.frameNumParticles = 0;
        Smoke_PlanVolume(refdef);
    }

    smoke.framePending = qtrue;
}

/*
=============================================================================

Back end

=============================================================================
*/

typedef struct {
    vec4_t lightParams;
    vec4_t sunParams;
    vec3_t sunDir;
    vec3_t sunColor;
    qboolean shadows;
} smokeLight_t;

static void Smoke_SetupLight(smokeLight_t* l) {
    Com_Memset(l, 0, sizeof(*l));

    Smoke_BuildLightGrid();

    l->lightParams[0] = smoke.gridTex[0] ? 1.0f : 0.0f;
    l->lightParams[1] = 1.0f;
    l->lightParams[2] = tr.identityLight * 32.0f / 255.0f;
    l->lightParams[3] = 0.3f;

    l->shadows = R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && tr.sunShadowDepthImage[0] && tr.sunShadowDepthImage[3];
    l->sunParams[0] = l->shadows ? 1.0f : 0.0f;

    // A map sun is already in the light grid.  A forced sun is not.
    if (r_forceSun->integer && VectorLength(backEnd.refdef.sunCol) > 0.0f) {
        l->sunParams[1] = 1.0f;
        VectorCopy(backEnd.refdef.sunDir, l->sunDir);
        VectorScale(backEnd.refdef.sunCol, 0.5f, l->sunColor);
    }
}

static void Smoke_ApplyLight(const smokeProgram_t* p, const smokeLight_t* l) {
    Smoke_SetVec4(p, SU_LIGHTPARAMS, l->lightParams[0], l->lightParams[1], l->lightParams[2], l->lightParams[3]);
    Smoke_SetVec3(p, SU_GRIDSCALE, smoke.gridScale);
    Smoke_SetVec3(p, SU_GRIDOFFSET, smoke.gridOffset);
    Smoke_SetVec4(p, SU_SUNPARAMS, l->sunParams[0], l->sunParams[1], 0.0f, 0.0f);
    Smoke_SetVec3(p, SU_SUNDIR, l->sunDir);
    Smoke_SetVec3(p, SU_SUNCOLOR, l->sunColor);

    if (smoke.gridTex[0]) {
        Smoke_BindTexture(STMU_GRID_AMBIENT, GL_TEXTURE_3D, smoke.gridTex[0]);
        Smoke_BindTexture(STMU_GRID_DIRECTED, GL_TEXTURE_3D, smoke.gridTex[1]);
        Smoke_BindTexture(STMU_GRID_DIR, GL_TEXTURE_3D, smoke.gridTex[2]);
    } else {
        // the samplers must still see a 3D texture
        GLuint t = smoke.obstacleTex ? smoke.obstacleTex : 0;
        Smoke_BindTexture(STMU_GRID_AMBIENT, GL_TEXTURE_3D, t);
        Smoke_BindTexture(STMU_GRID_DIRECTED, GL_TEXTURE_3D, t);
        Smoke_BindTexture(STMU_GRID_DIR, GL_TEXTURE_3D, t);
    }

    if (l->shadows) {
        Smoke_SetMat4(p, SU_SHADOWMVP, backEnd.refdef.sunShadowMvp[0]);
        Smoke_SetMat4(p, SU_SHADOWMVP2, backEnd.refdef.sunShadowMvp[1]);
        Smoke_SetMat4(p, SU_SHADOWMVP3, backEnd.refdef.sunShadowMvp[2]);
        Smoke_SetMat4(p, SU_SHADOWMVP4, backEnd.refdef.sunShadowMvp[3]);
        Smoke_BindTexture(STMU_SHADOW1, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW2, GL_TEXTURE_2D, tr.sunShadowDepthImage[1]->texnum);
        Smoke_BindTexture(STMU_SHADOW3, GL_TEXTURE_2D, tr.sunShadowDepthImage[2]->texnum);
        Smoke_BindTexture(STMU_SHADOW4, GL_TEXTURE_2D, tr.sunShadowDepthImage[3]->texnum);
    } else if (tr.sunShadowDepthImage[0]) {
        // shadow samplers need depth textures bound even when unused
        Smoke_BindTexture(STMU_SHADOW1, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW2, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW3, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW4, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
    }
}

static void Smoke_ViewInfo(const smokeProgram_t* p) {
    Smoke_SetVec4(p, SU_VIEWINFO, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar, 0.0f, 0.0f);
    Smoke_SetVec3(p, SU_VIEWORIGIN, backEnd.viewParms.or.origin);
    Smoke_SetVec3(p, SU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
}

// the part of the reduced resolution target that matches the viewport
static void Smoke_SmallBox(ivec4_t box, int divisor, ivec4_t small) {
    small[0] = box[0] / divisor;
    small[1] = box[1] / divisor;
    small[2] = MAX(1, box[2] / divisor);
    small[3] = MAX(1, box[3] / divisor);
}

// premultiplied smoke from the reduced resolution target over the scene
static void Smoke_Composite(FBO_t* fbo, ivec4_t box, ivec4_t small) {
    const smokeProgram_t* p = &smoke.compositeProgram;

    Smoke_Use(p);
    Smoke_SetVec4(p, SU_EFFECTRECT, small[0] / (float)smoke.colorWidth, small[1] / (float)smoke.colorHeight,
                  small[2] / (float)smoke.colorWidth, small[3] / (float)smoke.colorHeight);
    Smoke_BindTexture(STMU_COLOR, GL_TEXTURE_2D, smoke.colorTex);

    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

/*
Particles go to a half resolution target first: smoke is soft, and the
overlapping puffs of a busy fight would otherwise cost a lot of fill rate.
*/
static void Smoke_DrawParticles(FBO_t* fbo, ivec4_t box) {
    const smokeProgram_t* p = &smoke.particleProgram;
    smokeLight_t light;
    mat4_t mvp;
    vec3_t right;
    vec4_t dl[SMOKE_MAX_DLIGHTS], dc[SMOKE_MAX_DLIGHTS];
    ivec4_t small;
    int i, numDl = 0;
    const int divisor = 2;

    if (!smoke.frameNumParticles || !Smoke_EnsureColorTarget(divisor))
        return;
    Smoke_SmallBox(box, divisor, small);

    qglTextureSubImage2DEXT(smoke.dataTex, GL_TEXTURE_2D, 0, 0, 0, SMOKE_PARTICLE_TEXELS, smoke.frameNumParticles, GL_RGBA, GL_FLOAT, smoke.particleData);

    Smoke_Use(p);
    Smoke_SetupLight(&light);
    Smoke_ApplyLight(p, &light);

    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, mvp);
    Smoke_SetMat4(p, SU_MVP, mvp);
    Smoke_ViewInfo(p);
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    Smoke_SetVec3(p, SU_VIEWRIGHT, right);
    Smoke_SetVec3(p, SU_VIEWUP, backEnd.viewParms.or.axis[2]);
    Smoke_SetVec4(p, SU_DEPTHRECT, (float)divisor / glConfig.vidWidth, (float)divisor / glConfig.vidHeight, 0.0f, 0.0f);
    Smoke_SetVec4(p, SU_SMOKECOLOR, 0.78f, 0.77f, 0.75f, Com_Clamp(0.0f, 4.0f, r_smokeOpacity->value));

    for (i = 0; i < backEnd.refdef.num_dlights && numDl < SMOKE_MAX_DLIGHTS; i++) {
        const dlight_t* d = &backEnd.refdef.dlights[i];
        VectorCopy(d->origin, dl[numDl]);
        dl[numDl][3] = d->radius;
        VectorCopy(d->color, dc[numDl]);
        dc[numDl][3] = 0.0f;
        numDl++;
    }
    Smoke_SetInt(p, SU_NUMDLIGHTS, numDl);
    Smoke_SetInt(p, SU_NUMHEADS, smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_DLIGHTS, dl, numDl);
    Smoke_SetVec4Array(p, SU_DLIGHTCOLORS, dc, numDl);

    Smoke_BindTexture(STMU_DATA, GL_TEXTURE_2D, smoke.dataTex);
    Smoke_BindTexture(STMU_MAP_A, GL_TEXTURE_2D, smoke.mapA->texnum);
    Smoke_BindTexture(STMU_MAP_B, GL_TEXTURE_2D, smoke.mapB->texnum);
    Smoke_BindTexture(STMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    FBO_Bind(&smoke.colorFbo);
    qglViewport(small[0], small[1], small[2], small[3]);
    qglScissor(small[0], small[1], small[2], small[3]);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    qglDrawArrays(GL_TRIANGLES, 0, smoke.frameNumParticles * 6);
    qglBindVertexArray(0);

    Smoke_Composite(fbo, box, small);
}

static void Smoke_RunSteps(void) {
    const smokeProgram_t* p = &smoke.simProgram;
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    int groups[3], i, k;
    float dt = SMOKE_STEP_MSEC * 0.001f;
    static const int noShift[3] = {0, 0, 0};

    groups[0] = (smoke.gridSize[0] + 7) / 8;
    groups[1] = (smoke.gridSize[1] + 7) / 8;
    groups[2] = (smoke.gridSize[2] + 3) / 4;

    Smoke_Use(p);
    Smoke_SetIVec3(p, SU_GRIDSIZE, smoke.gridSize);
    Smoke_SetFloat(p, SU_VOXELSIZE, sq->voxel);
    Smoke_SetVec3(p, SU_GRIDMIN, smoke.frameGridMin);
    // keep per step: density lasts about 2.5 s, heat about a fifth of a second
    Smoke_SetVec4(p, SU_FORCES, 160.0f, 6.0f, 90.0f, exp(-1.2f * dt));
    Smoke_BindTexture(STMU_NOISE, GL_TEXTURE_3D, smoke.noiseTex);
    Smoke_BindTexture(STMU_OBSTACLE, GL_TEXTURE_3D, smoke.obstacleTex);

    if (smoke.frameClear) {
        Smoke_SetInt(p, SU_CLEAR, 1);
        for (k = 0; k < 2; k++) {
            sBindImageTexture(0, smoke.velTex[k], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
            sBindImageTexture(1, smoke.scalarTex[k], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
            sDispatchCompute(groups[0], groups[1], groups[2]);
        }
        sMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        Smoke_SetInt(p, SU_CLEAR, 0);
    }

    for (i = 0; i < smoke.frameNumSteps; i++) {
        const smokeStep_t* st = &smoke.steps[i];
        int src = smoke.current, dst = smoke.current ^ 1;

        Smoke_SetIVec3(p, SU_SHIFT, i == 0 ? smoke.frameShift : noShift);
        Smoke_SetVec4(p, SU_STEP, dt, smoke.frameStepTime + i * dt, exp(-1.0f * dt), exp(-11.0f * dt));
        Smoke_SetInt(p, SU_NUMSOURCES, st->numSources);
        Smoke_SetVec4Array(p, SU_SOURCES, st->sources, st->numSources * 3);

        Smoke_BindTexture(STMU_VELOCITY, GL_TEXTURE_3D, smoke.velTex[src]);
        Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[src]);
        sBindImageTexture(0, smoke.velTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        sBindImageTexture(1, smoke.scalarTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
        sDispatchCompute(groups[0], groups[1], groups[2]);
        sMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        smoke.current = dst;
    }

    // a grid that moved without a step still has to read from the new place
    if (smoke.frameNumSteps == 0 && (smoke.frameShift[0] || smoke.frameShift[1] || smoke.frameShift[2])) {
        int src = smoke.current, dst = smoke.current ^ 1;
        Smoke_SetIVec3(p, SU_SHIFT, smoke.frameShift);
        Smoke_SetVec4(p, SU_STEP, 0.0f, smoke.frameStepTime, 1.0f, 1.0f);
        Smoke_SetVec4(p, SU_FORCES, 0.0f, 0.0f, 0.0f, 1.0f);
        Smoke_SetInt(p, SU_NUMSOURCES, 0);
        Smoke_BindTexture(STMU_VELOCITY, GL_TEXTURE_3D, smoke.velTex[src]);
        Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[src]);
        sBindImageTexture(0, smoke.velTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        sBindImageTexture(1, smoke.scalarTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
        sDispatchCompute(groups[0], groups[1], groups[2]);
        sMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        smoke.current = dst;
    }
}

static void Smoke_DrawVolume(FBO_t* fbo, ivec4_t box) {
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    const smokeProgram_t* p;
    smokeLight_t light;
    vec3_t left, up, extent, inv, bmin, bmax;
    ivec4_t small;
    int i;

    if (smoke.frameVolEmpty || !Smoke_EnsureColorTarget(sq->divisor))
        return;

    Smoke_SmallBox(box, sq->divisor, small);

    // march
    p = &smoke.marchProgram;
    Smoke_Use(p);
    Smoke_SetupLight(&light);
    Smoke_ApplyLight(p, &light);
    Smoke_ViewInfo(p);
    VectorScale(backEnd.viewParms.or.axis[1], tan(backEnd.viewParms.fovX * M_PI / 360.0f), left);
    VectorScale(backEnd.viewParms.or.axis[2], tan(backEnd.viewParms.fovY * M_PI / 360.0f), up);
    Smoke_SetVec3(p, SU_VIEWLEFT, left);
    Smoke_SetVec3(p, SU_VIEWUP, up);
    Smoke_SetVec4(p, SU_DEPTHRECT, box[0] / (float)glConfig.vidWidth, box[1] / (float)glConfig.vidHeight,
                  box[2] / (float)glConfig.vidWidth, box[3] / (float)glConfig.vidHeight);

    // march only the part of the grid that can hold smoke
    for (i = 0; i < 3; i++) {
        float gmin = smoke.frameGridMin[i] + sq->voxel;
        float gmax = smoke.frameGridMin[i] + (smoke.gridSize[i] - 1) * sq->voxel;
        bmin[i] = MAX(gmin, smoke.frameVolMin[i]);
        bmax[i] = MIN(gmax, smoke.frameVolMax[i]);
        if (bmax[i] <= bmin[i])
            return;
        extent[i] = smoke.gridSize[i] * sq->voxel;
        inv[i] = 1.0f / extent[i];
    }
    Smoke_SetVec3(p, SU_VOLUMEMIN, smoke.frameGridMin);
    Smoke_SetVec3(p, SU_VOLUMEINVSIZE, inv);
    Smoke_SetVec3(p, SU_MARCHMIN, bmin);
    Smoke_SetVec3(p, SU_MARCHMAX, bmax);
    Smoke_SetVec4(p, SU_MARCHPARAMS, (float)sq->steps, 0.032f * Com_Clamp(0.0f, 4.0f, r_smokeOpacity->value),
                  (float)(backEnd.refdef.time % 997), 0.6f);
    Smoke_SetVec4(p, SU_SMOKECOLOR, 0.72f, 0.71f, 0.69f, 0.6f);
    Smoke_SetInt(p, SU_NUMHEADS, smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);

    Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[smoke.current]);
    Smoke_BindTexture(STMU_NOISE, GL_TEXTURE_3D, smoke.noiseTex);
    Smoke_BindTexture(STMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    FBO_Bind(&smoke.colorFbo);
    qglViewport(small[0], small[1], small[2], small[3]);
    qglScissor(small[0], small[1], small[2], small[3]);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);

    Smoke_Composite(fbo, box, small);
}

static void Smoke_ReadQueries(void) {
    int slot = smoke.queryFrame % SMOKE_QUERY_FRAMES;
    int k;

    // the queries of this slot were issued SMOKE_QUERY_FRAMES frames ago
    for (k = 0; k < 2; k++) {
        GLuint available = 0, ns = 0;
        if (!smoke.queryIssued[slot][k])
            continue;
        qglGetQueryObjectuiv(smoke.queries[slot][k], GL_QUERY_RESULT_AVAILABLE, &available);
        if (available) {
            qglGetQueryObjectuiv(smoke.queries[slot][k], GL_QUERY_RESULT, &ns);
            if (k == 0)
                smoke.statSim += ns * 1e-6;
            else
                smoke.statDraw += ns * 1e-6;
        }
        smoke.queryIssued[slot][k] = qfalse;
    }
}

static void Smoke_PrintStats(int mode) {
    int now = ri.Milliseconds();

    smoke.statFrames++;
    if (now - smoke.statLastPrint < 1000)
        return;

    if (smoke.statFrames > 0) {
        double sim = smoke.statSim / smoke.statFrames;
        double draw = smoke.statDraw / smoke.statFrames;
        ri.Printf(PRINT_ALL, "smoke: mode %i  %ix%i  %i particles  %i missiles  %i test trails  gpu %.3f ms (sim %.3f, draw %.3f)\n",
                  mode, glConfig.vidWidth, glConfig.vidHeight, smoke.frameNumParticles, smoke.frameNumHeads,
                  r_smokeTestTrails->integer, sim + draw, sim, draw);
    }
    smoke.statSim = smoke.statDraw = 0.0;
    smoke.statFrames = 0;
    smoke.statLastPrint = now;
}

/*
Draws this frame's smoke into the scene.  Called from RB_PostProcess with the
HDR scene still bound, before haze, tone mapping and the film passes.
*/
void RB_Smoke(FBO_t* fbo, ivec4_t box) {
    int mode = smoke.frameMode;
    qboolean timing;
    int slot;

    if (!smoke.framePending || mode <= 0 || !fbo || !tr.renderDepthImage)
        return;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || box[2] <= 0 || box[3] <= 0)
        return;

    if (!Smoke_InitGL())
        return;

    if (mode == 2 && !Smoke_InitVolume()) {
        // compute failed: nothing to show this frame, particles from the next
        smoke.framePending = qfalse;
        return;
    }

    timing = r_smokeStats->integer != 0;
    slot = smoke.queryFrame % SMOKE_QUERY_FRAMES;
    if (timing)
        Smoke_ReadQueries();

    if (mode == 2) {
        if (timing) {
            qglBeginQuery(GL_TIME_ELAPSED, smoke.queries[slot][0]);
            smoke.queryIssued[slot][0] = qtrue;
        }
        Smoke_RunSteps();
        if (timing)
            qglEndQuery(GL_TIME_ELAPSED);
    }

    if (timing) {
        qglBeginQuery(GL_TIME_ELAPSED, smoke.queries[slot][1]);
        smoke.queryIssued[slot][1] = qtrue;
    }

    if (mode == 1)
        Smoke_DrawParticles(fbo, box);
    else
        Smoke_DrawVolume(fbo, box);

    if (timing) {
        qglEndQuery(GL_TIME_ELAPSED);
        smoke.queryFrame++;
        Smoke_PrintStats(mode);
    }

    // the steps ran; a second post process pass this frame must not rerun them
    smoke.frameNumSteps = 0;
    smoke.frameClear = qfalse;
    VectorClear(smoke.frameShift);

    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
}
