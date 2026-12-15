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

/*
Sun shafts: wide, soft beams of sunlight in the air.

With sun shadows on, this is single scattering in a thin haze.  Each pixel of
a reduced resolution target marches its view ray from the eye to the first
opaque surface and asks the sun shadow cascades, at every step, whether the
sun reaches that point of air.  Lit air glows, shaded air does not, so the
beams are the real volumes of light that fall through windows, gaps and
arches, from any view angle and with the sun on screen or not.  A slow,
large scale density noise makes them drift.

The march is jittered per pixel and per frame; a reprojected temporal blend
removes the jitter, a wide depth aware blur makes the beams soft, and a
joint bilateral upsample keeps them from bleeding over silhouettes.

Without sun shadow maps (r_sunShadows 0, or a map without a sun shadow
pass), or with r_sunShafts 2, the first pass is the classic screen space
version instead: the visible sky blurred radially towards the sun.  It only
works with the sun in front of the camera.

The composite is  scene * T + light,  before tone mapping like the smoke and
the haze (which is drawn after it and covers distant beams as it covers
everything).  T is the haze's transmittance to the surface: the light it
scatters away is what makes shaded air read darker than the beams, and it
keeps the sky behind lit air from simply getting brighter.  In an 8 bit
target the light is also screened, so it never pushes a pixel past white.
The sky adds less in-scattering than geometry, since the skybox already
shows the bright air around the sun.

The haze is denser where it should be: inside the map's fog volumes
(r_sunShaftsFog), and on dark maps, measured once per map from the
ambient light of the light grid (r_sunShaftsAmbient).  The nearest dynamic
lights can glow in the same march (r_sunShaftsDlights, off by default).

Motes of dust glint inside the beams (r_sunShaftsDust): a cloud of points
placed by the vertex shader alone, in a box that follows the camera, each
lit by the same sun shadow cascades, so they show in the shafts and
nowhere else.  They add to the ambient dust of the cgame (cg_ambient.c),
which lights its motes from the light grid and cannot see the cascades.

Alpha tested surfaces (grates, lattices) let the beams through: the sun
shadow depth pass already alpha tests them like the depth prepass does.

Everything here is private: its own programs, targets and texture units
(7 and up, which the rest of the renderer does not track), so it costs
nothing until r_sunShafts is set.
*/

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_RG8
#define GL_RG8 0x822B
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_PROGRAM_POINT_SIZE
#define GL_PROGRAM_POINT_SIZE 0x8642
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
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

extern const char* fallbackShader_sunshafts_vp;
extern const char* fallbackShader_sunshafts_march_fp;
extern const char* fallbackShader_sunshafts_post_fp;

cvar_t* r_sunShafts;
cvar_t* r_sunShaftsStrength;
cvar_t* r_sunShaftsQuality;
cvar_t* r_sunShaftsDensity;
cvar_t* r_sunShaftsDistance;
cvar_t* r_sunShaftsDrift;
cvar_t* r_sunShaftsFog;
cvar_t* r_sunShaftsAmbient;
cvar_t* r_sunShaftsDlights;
cvar_t* r_sunShaftsDust;
cvar_t* r_sunShaftsProfile;
cvar_t* r_sunShaftsDebug;

enum {
    SSU_SCREENDEPTHMAP,
    SSU_SHADOWMAP,
    SSU_SHADOWMAP2,
    SSU_SHADOWMAP3,
    SSU_SHADOWMAP4,
    SSU_SHADOWMVP,
    SSU_SHADOWMVP2,
    SSU_SHADOWMVP3,
    SSU_SHADOWMVP4,
    SSU_VIEWINFO,
    SSU_DEPTHRECT,
    SSU_MARCHPARAMS,
    SSU_SUNSCREEN,
    SSU_VIEWORIGIN,
    SSU_VIEWFORWARD,
    SSU_VIEWRIGHT,
    SSU_VIEWUP,
    SSU_CURRENT,
    SSU_HISTORY,
    SSU_EFFECTRECT,
    SSU_PREVORIGIN,
    SSU_PREVFORWARD,
    SSU_PREVRIGHT,
    SSU_PREVUP,
    SSU_BLEND,
    SSU_DIR,
    SSU_SUNDIR,
    SSU_COLOR,
    SSU_WORLDMIN,
    SSU_WORLDMAX,
    SSU_NOISEMAP,
    SSU_COUNTS,
    SSU_DLIGHTCOLOR,
    SSU_VIEWPROJ,
    SSU_DUSTPARAMS,
    SSU_COUNT
};

#define SS_MAX_FOGS 4
#define SS_MAX_DLIGHTS 8

static const char* ssUniformNames[SSU_COUNT] = {
    "u_ScreenDepthMap", "u_ShadowMap", "u_ShadowMap2", "u_ShadowMap3", "u_ShadowMap4",
    "u_ShadowMvp", "u_ShadowMvp2", "u_ShadowMvp3", "u_ShadowMvp4",
    "u_ViewInfo", "u_DepthRect", "u_MarchParams", "u_SunScreen",
    "u_ViewOrigin", "u_ViewForward", "u_ViewRight", "u_ViewUp",
    "u_Current", "u_History", "u_EffectRect",
    "u_PrevOrigin", "u_PrevForward", "u_PrevRight", "u_PrevUp",
    "u_Blend", "u_Dir", "u_SunDir", "u_Color", "u_WorldMin", "u_WorldMax",
    "u_NoiseMap", "u_Counts", "u_DlightColor", "u_ViewProj", "u_DustParams"};

// texture units: 7 and up are private to the effects that use them
enum {
    SSTMU_DEPTH = 7,
    SSTMU_SHADOW1,
    SSTMU_SHADOW2,
    SSTMU_SHADOW3,
    SSTMU_SHADOW4,
    SSTMU_CURRENT,
    SSTMU_HISTORY,
    SSTMU_NOISE
};

typedef struct {
    GLuint program;
    GLint loc[SSU_COUNT];
    // uniform arrays, one location per element
    GLint fogMin[SS_MAX_FOGS], fogMax[SS_MAX_FOGS];
    GLint dlightPos[SS_MAX_DLIGHTS];
} ssProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} ssTarget_t;

enum {
    SST_MARCH,
    SST_HISTORY0,
    SST_HISTORY1,
    SST_BLUR,
    SST_OUT,
    SST_COUNT
};

typedef struct {
    int divisor;
    int steps;          // physical march
    int screenSteps;    // screen space fallback
} ssQuality_t;

static const ssQuality_t ssQualities[3] = {
    {4, 12, 24},
    {3, 16, 32},
    {2, 32, 48},
};

#define SS_QUERIES 4
#define SS_SAMPLES 512

static struct {
    qboolean glTried, glFailed, targetsFailed;

    ssProgram_t march, marchDlights, screen, temporal, blur, composite, dust;
    GLuint vao;
    GLuint noise;

    // the map's ambient light, measured once per map
    char ambientMap[MAX_QPATH];
    float ambient;
    float lastHaze;
    int lastFogs, lastDlights;

    ssTarget_t targets[SST_COUNT];
    int width, height;

    // last frame, for the temporal reprojection
    qboolean historyValid;
    int historyIndex;
    int frame;
    int lastTime;
    int lastMode;
    ivec4_t lastSmall;
    vec3_t prevOrigin, prevAxis[3];
    float prevTanX, prevTanY;

    // GPU timer
    GLuint queries[SS_QUERIES];
    qboolean queryPending[SS_QUERIES];
    int queryIndex;
    float samples[SS_SAMPLES];
    int numSamples;
} ss;

void R_SunShaftsInit(void) {
    r_sunShafts = ri.Cvar_Get("r_sunShafts", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShafts,
                           "Wide, soft beams of sunlight in the air (god rays).\n"
                           "0 off, 1 ray marched through the sun shadow maps when r_sunShadows draws them, else screen space,\n"
                           "2 always the screen space version (sky blurred towards the sun).");

    r_sunShaftsStrength = ri.Cvar_Get("r_sunShaftsStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsStrength, "Brightness of the sun shafts, 0 to 4.");

    r_sunShaftsQuality = ri.Cvar_Get("r_sunShaftsQuality", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsQuality,
                           "Sun shaft quality. 0 quarter resolution, 12 steps; 1 a third of the resolution, 16 steps;\n"
                           "2 half resolution, 32 steps.");

    r_sunShaftsDensity = ri.Cvar_Get("r_sunShaftsDensity", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsDensity,
                           "How hazy the air is for the ray marched sun shafts, 0.1 to 8.\n"
                           "Higher makes near beams brighter and lets distance swallow far ones.");

    r_sunShaftsDistance = ri.Cvar_Get("r_sunShaftsDistance", "2500", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsDistance, "How far from the eye the ray marched sun shafts reach, in world units.");

    r_sunShaftsDrift = ri.Cvar_Get("r_sunShaftsDrift", "0.6", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsDrift, "How much slowly drifting clumps of haze break up the beams, 0 to 1. 0 is still air.");

    r_sunShaftsFog = ri.Cvar_Get("r_sunShaftsFog", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsFog,
                           "How much thicker the haze of the ray marched sun shafts is inside the map's fog volumes, 0 to 4.\n"
                           "0 treats them like open air.");

    r_sunShaftsAmbient = ri.Cvar_Get("r_sunShaftsAmbient", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsAmbient,
                           "How much the map's ambient light sets the haze of the sun shafts, 0 to 2.\n"
                           "Dark maps (dusk, night) get hazier, bright ones clearer. 0 is the same haze everywhere.");

    r_sunShaftsDlights = ri.Cvar_Get("r_sunShaftsDlights", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsDlights,
                           "Brightness of the glow of dynamic lights (rockets, plasma, explosions) in the sun shaft haze, 0 to 4.\n"
                           "0 off. No shadows: the glow reaches through thin walls.");

    r_sunShaftsDust = ri.Cvar_Get("r_sunShaftsDust", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_sunShaftsDust,
                           "Motes of dust that glint inside the ray marched sun shafts, 0 to 4.\n"
                           "0 off; higher is more motes.");

    r_sunShaftsDebug = ri.Cvar_Get("r_sunShaftsDebug", "0", CVAR_TEMP | CVAR_CHEAT);
    ri.Cvar_SetDescription(r_sunShaftsDebug, "Show only the sun shafts, in grey, instead of the scene.");

    r_sunShaftsProfile = ri.Cvar_Get("r_sunShaftsProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_sunShaftsProfile, "Measure the GPU time of the sun shafts and print it every N frames.");
}

static GLuint SS_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "sun shafts shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean SS_Link(ssProgram_t* p, const char* name, const char* defines, const char* fs) {
    char header[256];
    GLuint vs, fsh;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", defines);

    vs = SS_Compile(GL_VERTEX_SHADER, header, fallbackShader_sunshafts_vp, name);
    if (!vs)
        return qfalse;
    fsh = SS_Compile(GL_FRAGMENT_SHADER, header, fs, name);
    if (!fsh) {
        qglDeleteShader(vs);
        return qfalse;
    }

    p->program = qglCreateProgram();
    qglAttachShader(p->program, vs);
    qglAttachShader(p->program, fsh);
    qglLinkProgram(p->program);
    qglDetachShader(p->program, vs);
    qglDetachShader(p->program, fsh);
    qglDeleteShader(vs);
    qglDeleteShader(fsh);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "sun shafts program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < SSU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, ssUniformNames[i]);
    for (i = 0; i < SS_MAX_FOGS; i++) {
        p->fogMin[i] = qglGetUniformLocation(p->program, va("u_FogMin[%d]", i));
        p->fogMax[i] = qglGetUniformLocation(p->program, va("u_FogMax[%d]", i));
    }
    for (i = 0; i < SS_MAX_DLIGHTS; i++)
        p->dlightPos[i] = qglGetUniformLocation(p->program, va("u_DlightPos[%d]", i));

    // samplers keep fixed units for the life of the program
    GL_UseProgram(p->program);
    if (p->loc[SSU_SCREENDEPTHMAP] >= 0)
        qglUniform1i(p->loc[SSU_SCREENDEPTHMAP], SSTMU_DEPTH);
    if (p->loc[SSU_SHADOWMAP] >= 0)
        qglUniform1i(p->loc[SSU_SHADOWMAP], SSTMU_SHADOW1);
    if (p->loc[SSU_SHADOWMAP2] >= 0)
        qglUniform1i(p->loc[SSU_SHADOWMAP2], SSTMU_SHADOW2);
    if (p->loc[SSU_SHADOWMAP3] >= 0)
        qglUniform1i(p->loc[SSU_SHADOWMAP3], SSTMU_SHADOW3);
    if (p->loc[SSU_SHADOWMAP4] >= 0)
        qglUniform1i(p->loc[SSU_SHADOWMAP4], SSTMU_SHADOW4);
    if (p->loc[SSU_CURRENT] >= 0)
        qglUniform1i(p->loc[SSU_CURRENT], SSTMU_CURRENT);
    if (p->loc[SSU_HISTORY] >= 0)
        qglUniform1i(p->loc[SSU_HISTORY], SSTMU_HISTORY);
    if (p->loc[SSU_NOISEMAP] >= 0)
        qglUniform1i(p->loc[SSU_NOISEMAP], SSTMU_NOISE);

    return qtrue;
}

static void SS_DeleteProgram(ssProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void SS_SetVec4(const ssProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void SS_SetVec3(const ssProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void SS_SetLoc4(GLint loc, float x, float y, float z, float w) {
    if (loc >= 0)
        qglUniform4f(loc, x, y, z, w);
}

static void SS_SetMat4(const ssProgram_t* p, int u, const float* m) {
    if (p->loc[u] >= 0)
        qglUniformMatrix4fv(p->loc[u], 1, GL_FALSE, m);
}

static void SS_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static unsigned int SS_Random(unsigned int* seed) {
    *seed = *seed * 1664525u + 1013904223u;
    return *seed >> 24;
}

/*
256x256 value noise for the drifting haze.  g is r shifted by (37, 17), so
one bilinear fetch gives two neighbouring z slices of a 3D noise (the
shader steps 37 texels right and 17 up per slice).  r also carries a second
octave, four times larger, so the clumps come in two sizes for one fetch.
*/
static void SS_MakeNoise(void) {
    byte* data = ri.Hunk_AllocateTempMemory(256 * 256 * 2);
    byte coarse[64][64];
    unsigned int seed = 0x2545f491u;
    int x, y;

    for (y = 0; y < 64; y++) {
        for (x = 0; x < 64; x++)
            coarse[y][x] = (byte)SS_Random(&seed);
    }
    for (y = 0; y < 256; y++) {
        for (x = 0; x < 256; x++) {
            // the coarse grid, smoothly interpolated and tiling like the fine one
            float fx = (x & 3) / 4.0f, fy = (y & 3) / 4.0f;
            int cx = x >> 2, cy = y >> 2;
            float a, b, big;

            fx = fx * fx * (3.0f - 2.0f * fx);
            fy = fy * fy * (3.0f - 2.0f * fy);
            a = coarse[cy][cx] + (coarse[cy][(cx + 1) & 63] - coarse[cy][cx]) * fx;
            b = coarse[(cy + 1) & 63][cx] + (coarse[(cy + 1) & 63][(cx + 1) & 63] - coarse[(cy + 1) & 63][cx]) * fx;
            big = a + (b - a) * fy;
            data[(y * 256 + x) * 2] = (byte)(0.6f * SS_Random(&seed) + 0.4f * big);
        }
    }
    for (y = 0; y < 256; y++) {
        for (x = 0; x < 256; x++)
            data[(y * 256 + x) * 2 + 1] = data[(((y + 17) & 255) * 256 + ((x + 37) & 255)) * 2];
    }

    qglGenTextures(1, &ss.noise);
    SS_Bind(SSTMU_NOISE, ss.noise);
    qglTextureParameteriEXT(ss.noise, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(ss.noise, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(ss.noise, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    qglTextureParameteriEXT(ss.noise, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    qglTextureImage2DEXT(ss.noise, GL_TEXTURE_2D, 0, GL_RG8, 256, 256, 0, GL_RG, GL_UNSIGNED_BYTE, data);
    ri.Hunk_FreeTempMemory(data);
}

/* r_effectsStatus: why the sun shafts cannot run, NULL when they can (or have not been tried yet) */
const char* R_SunShaftsFailure(void) {
    if (ss.glFailed)
        return "their programs did not build (needs OpenGL 3.2 and framebuffer objects)";
    if (ss.targetsFailed)
        return "their render targets could not be made";
    return NULL;
}

static qboolean SS_InitGL(void) {
    if (ss.glTried)
        return !ss.glFailed;
    ss.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        !SS_Link(&ss.march, "sunshafts_march", "", fallbackShader_sunshafts_march_fp) ||
        !SS_Link(&ss.marchDlights, "sunshafts_march_dlights", "#define DLIGHTS\n", fallbackShader_sunshafts_march_fp) ||
        !SS_Link(&ss.screen, "sunshafts_screen", "#define SCREEN_SPACE\n", fallbackShader_sunshafts_march_fp) ||
        !SS_Link(&ss.temporal, "sunshafts_temporal", "#define PASS_TEMPORAL\n", fallbackShader_sunshafts_post_fp) ||
        !SS_Link(&ss.blur, "sunshafts_blur", "#define PASS_BLUR\n", fallbackShader_sunshafts_post_fp) ||
        !SS_Link(&ss.composite, "sunshafts_composite", "#define PASS_COMPOSITE\n", fallbackShader_sunshafts_post_fp) ||
        !SS_Link(&ss.dust, "sunshafts_dust", "#define PASS_DUST\n", fallbackShader_sunshafts_post_fp)) {
        ss.glFailed = qtrue;
        ri.Printf(PRINT_WARNING, "sun shafts unavailable: they need OpenGL 3.2 and framebuffer objects\n");
        return qfalse;
    }

    qglGenVertexArrays(1, &ss.vao);
    SS_MakeNoise();
    return qtrue;
}

static void SS_DeleteTargets(void) {
    int i;

    for (i = 0; i < SST_COUNT; i++) {
        ssTarget_t* t = &ss.targets[i];

        if (glState.currentFBO == &t->fbo)
            FBO_Bind(NULL);
        if (t->fbo.frameBuffer)
            qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
        if (t->tex)
            qglDeleteTextures(1, &t->tex);
        Com_Memset(t, 0, sizeof(*t));
    }
    ss.width = ss.height = 0;
    ss.historyValid = qfalse;
}

static qboolean SS_EnsureTargets(int divisor) {
    int w = MAX(1, glConfig.vidWidth / divisor);
    int h = MAX(1, glConfig.vidHeight / divisor);
    int i;

    if (ss.targets[0].tex && ss.width == w && ss.height == h)
        return qtrue;
    // once is enough to know, and to warn
    if (ss.targetsFailed)
        return qfalse;

    SS_DeleteTargets();

    for (i = 0; i < SST_COUNT; i++) {
        ssTarget_t* t = &ss.targets[i];
        GLenum status;

        qglGenTextures(1, &t->tex);
        SS_Bind(SSTMU_CURRENT, t->tex);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

        // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
        Q_strncpyz(t->fbo.name, "_sunshafts", sizeof(t->fbo.name));
        t->fbo.index = -1;
        t->fbo.width = w;
        t->fbo.height = h;
        qglGenFramebuffers(1, &t->fbo.frameBuffer);
        qglNamedFramebufferTexture2DEXT(t->fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
        status = qglCheckNamedFramebufferStatusEXT(t->fbo.frameBuffer, GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            ri.Printf(PRINT_WARNING, "sun shafts target incomplete (0x%x): sun shafts off\n", status);
            SS_DeleteTargets();
            ss.targetsFailed = qtrue;
            return qfalse;
        }
    }

    ss.width = w;
    ss.height = h;
    return qtrue;
}

void R_SunShaftsShutdown(void) {
    SS_DeleteTargets();

    if (ss.glTried) {
        SS_DeleteProgram(&ss.march);
        SS_DeleteProgram(&ss.marchDlights);
        SS_DeleteProgram(&ss.dust);
        SS_DeleteProgram(&ss.screen);
        SS_DeleteProgram(&ss.temporal);
        SS_DeleteProgram(&ss.blur);
        SS_DeleteProgram(&ss.composite);
        if (ss.vao)
            qglDeleteVertexArrays(1, &ss.vao);
        if (ss.noise)
            qglDeleteTextures(1, &ss.noise);
    }
    if (ss.queries[0])
        qglDeleteQueries(SS_QUERIES, ss.queries);

    Com_Memset(&ss, 0, sizeof(ss));
}

static int SS_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static void SS_TimerBegin(void) {
    int i;

    if (!r_sunShaftsProfile->integer) {
        ss.queryIndex = -1;
        return;
    }
    if (!ss.queries[0])
        qglGenQueries(SS_QUERIES, ss.queries);

    // collect whatever finished, without waiting on the GPU
    for (i = 0; i < SS_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!ss.queryPending[i])
            continue;
        qglGetQueryObjectiv(ss.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(ss.queries[i], GL_QUERY_RESULT, &elapsed);
        ss.queryPending[i] = qfalse;
        if (ss.numSamples < SS_SAMPLES)
            ss.samples[ss.numSamples++] = elapsed / 1.0e6f;
    }

    // other programs on the same GPU stretch some samples: the best and the
    // median say more than the average
    if (ss.numSamples >= MIN(r_sunShaftsProfile->integer, SS_SAMPLES)) {
        qsort(ss.samples, ss.numSamples, sizeof(ss.samples[0]), SS_CompareFloats);
        ri.Printf(PRINT_ALL, "sun shafts: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (%dx%d, %s, quality %d)\n",
                  ss.samples[0], ss.samples[ss.numSamples / 2], ss.samples[ss.numSamples - 1], ss.numSamples,
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight,
                  ss.lastMode == 1 ? "ray marched" : "screen space", r_sunShaftsQuality->integer);
        if (ss.lastMode == 1)
            ri.Printf(PRINT_ALL, "sun shafts: haze x%.2f (map ambient %.3f), %d fog volumes, %d dynamic lights\n", ss.lastHaze,
                      ss.ambient, ss.lastFogs, ss.lastDlights);
        ss.numSamples = 0;
    }

    if (ss.queryIndex < 0)
        ss.queryIndex = 0;
    if (ss.queryPending[ss.queryIndex]) {
        // every query still in flight: skip timing this frame
        ss.queryIndex = -1;
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, ss.queries[ss.queryIndex]);
}

static void SS_TimerEnd(void) {
    if (ss.queryIndex < 0) {
        ss.queryIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    ss.queryPending[ss.queryIndex] = qtrue;
    ss.queryIndex = (ss.queryIndex + 1) % SS_QUERIES;
}

static void SS_DrawArrays(FBO_t* fbo, const ivec4_t box, int state, GLenum prim, int count) {
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(state);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(ss.vao);
    qglDrawArrays(prim, 0, count);
    qglBindVertexArray(0);
}

static void SS_Draw(FBO_t* fbo, const ivec4_t box, int state) {
    SS_DrawArrays(fbo, box, state, GL_TRIANGLES, 3);
}

/*
How bright the map's ambient light is: the mean luminance of the ambient
part of the light grid, leaving out the points inside walls and undoing the
overbright shift the loader applied.  The median over the stock and
workshop maps is about 0.106; dusk and night maps are at 0.03 to 0.07.
*/
static float SS_MapAmbient(void) {
    const world_t* w = tr.world;
    double sum = 0.0;
    int i, n, count = 0;
    float bits;

    if (!Q_stricmp(ss.ambientMap, w->name))
        return ss.ambient;
    Q_strncpyz(ss.ambientMap, w->name, sizeof(ss.ambientMap));
    ss.ambient = 0.106f;
    if (!w->lightGridData)
        return ss.ambient;

    n = w->lightGridBounds[0] * w->lightGridBounds[1] * w->lightGridBounds[2];
    for (i = 0; i < n; i++) {
        const byte* c = w->lightGridData + i * 8;

        if (!c[0] && !c[1] && !c[2])
            continue;
        sum += 0.3 * c[0] + 0.59 * c[1] + 0.11 * c[2];
        count++;
    }
    bits = Com_Clamp(0.0f, 15.0f, r_mapOverBrightBits->value - tr.overbrightBits);
    if (count)
        ss.ambient = MAX(0.005f, (float)(sum / count / 255.0) / powf(2.0f, bits));
    return ss.ambient;
}

/*
The fog volumes the march may cross, nearest first, as boxes with the
extra density the haze gets inside them: more for thicker fog.
*/
static int SS_PickFogs(float reach, vec4_t mins[SS_MAX_FOGS], vec4_t maxs[SS_MAX_FOGS]) {
    const float* eye = backEnd.viewParms.or.origin;
    float dists[SS_MAX_FOGS];
    float amount = Com_Clamp(0.0f, 4.0f, r_sunShaftsFog->value);
    int i, j, k, n = 0;

    if (amount <= 0.0f)
        return 0;

    for (i = 1; i < tr.world->numfogs; i++) {
        const fog_t* f = &tr.world->fogs[i];
        float d2 = 0.0f, d, boost;

        for (k = 0; k < 3; k++) {
            float out = MAX(f->bounds[0][k] - eye[k], eye[k] - f->bounds[1][k]);
            if (out > 0.0f)
                d2 += out * out;
        }
        d = sqrtf(d2);
        if (d > reach || (n == SS_MAX_FOGS && d >= dists[n - 1]))
            continue;

        // fog that turns opaque in 1024 units: 4 times the haze, thicker fog more
        boost = 4.0f * amount * Com_Clamp(0.5f, 3.0f, 1024.0f / MAX(f->parms.depthForOpaque, 1.0f));

        j = n < SS_MAX_FOGS ? n++ : n - 1;
        for (; j > 0 && dists[j - 1] > d; j--) {
            dists[j] = dists[j - 1];
            Vector4Copy(mins[j - 1], mins[j]);
            Vector4Copy(maxs[j - 1], maxs[j]);
        }
        dists[j] = d;
        VectorCopy(f->bounds[0], mins[j]);
        VectorCopy(f->bounds[1], maxs[j]);
        mins[j][3] = maxs[j][3] = boost;
    }
    return n;
}

/*
The dynamic lights nearest the eye that can light the march's air, and
one colour for their glow, weighted towards the near and the large.  Only
lights whose sphere reaches into the view count: one behind the camera
lights no air the march sees, and would tint the glow of the others.
*/
static int SS_PickDlights(float reach, vec4_t pos[SS_MAX_DLIGHTS], vec3_t color) {
    const float* eye = backEnd.viewParms.or.origin;
    float dists[SS_MAX_DLIGHTS], wsum = 0.0f;
    int i, j, n = 0;

    VectorClear(color);
    for (i = 0; i < backEnd.refdef.num_dlights; i++) {
        const dlight_t* dl = &backEnd.refdef.dlights[i];
        float d, w;

        if (dl->radius <= 0.0f)
            continue;
        d = Distance(dl->origin, eye) - dl->radius;
        if (d > reach || (n == SS_MAX_DLIGHTS && d >= dists[n - 1]))
            continue;
        if (R_CullPointAndRadiusEx(dl->origin, dl->radius, backEnd.viewParms.frustum, 4) == CULL_OUT)
            continue;

        w = dl->radius / (dl->radius + MAX(d, 0.0f));
        VectorMA(color, w, dl->color, color);
        wsum += w;

        j = n < SS_MAX_DLIGHTS ? n++ : n - 1;
        for (; j > 0 && dists[j - 1] > d; j--) {
            dists[j] = dists[j - 1];
            Vector4Copy(pos[j - 1], pos[j]);
        }
        dists[j] = d;
        VectorCopy(dl->origin, pos[j]);
        pos[j][3] = 1.0f / (dl->radius * dl->radius);
    }
    if (wsum > 0.0f)
        VectorScale(color, 1.0f / wsum, color);
    // glowing air reads paler than the light's own colour
    wsum = MAX(color[0], MAX(color[1], color[2]));
    for (i = 0; i < 3; i++)
        color[i] = 0.25f * wsum + 0.75f * color[i];
    return n;
}

static void SS_SetFogs(const ssProgram_t* p, int n, vec4_t mins[SS_MAX_FOGS], vec4_t maxs[SS_MAX_FOGS]) {
    int i;

    for (i = 0; i < n; i++) {
        SS_SetLoc4(p->fogMin[i], mins[i][0], mins[i][1], mins[i][2], mins[i][3]);
        SS_SetLoc4(p->fogMax[i], maxs[i][0], maxs[i][1], maxs[i][2], maxs[i][3]);
    }
}

/*
Where the sun is in viewport uv, and how much the screen space version
should show: nothing once the sun is well behind the camera.
*/
static float SS_SunScreen(float tanX, float tanY, vec2_t out) {
    const float* f = backEnd.viewParms.or.axis[0];
    float d = DotProduct(backEnd.refdef.sunDir, f);
    float x, y, fade;

    if (d <= 0.05f)
        return 0.0f;

    x = -DotProduct(backEnd.refdef.sunDir, backEnd.viewParms.or.axis[1]) / (d * tanX);
    y = DotProduct(backEnd.refdef.sunDir, backEnd.viewParms.or.axis[2]) / (d * tanY);
    out[0] = 0.5f + 0.5f * x;
    out[1] = 0.5f + 0.5f * y;

    // fade in as the sun comes into view, and out as it leaves the screen
    fade = Com_Clamp(0.0f, 1.0f, (d - 0.05f) / 0.3f);
    fade *= Com_Clamp(0.0f, 1.0f, 1.5f - 0.5f * MAX(fabs(x), fabs(y)));
    return fade;
}

void RB_SunShafts(FBO_t* fbo, ivec4_t box) {
    const ssQuality_t* q;
    const ssProgram_t* p;
    ivec4_t small;
    vec3_t right, up, prevRight, prevUp, color;
    vec4_t depthRect;
    vec2_t sunScreen = {0.5f, 0.5f};
    vec4_t fogMins[SS_MAX_FOGS], fogMaxs[SS_MAX_FOGS], dlights[SS_MAX_DLIGHTS];
    vec3_t dlightColor, hue;
    float strength, tanX, tanY, fade = 1.0f, maxComp, historyWeight, zFar, distance, sigma, hazeScale = 1.0f;
    float dlightBright = 0.0f, dust;
    int mode, quality, cur, prev, i, numFogs = 0, numDlights = 0;
    ssTarget_t* march;

    if (!r_sunShafts->integer || !tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || !tr.renderDepthImage)
        return;
    if (box[2] <= 0 || box[3] <= 0)
        return;

    strength = Com_Clamp(0.0f, 4.0f, r_sunShaftsStrength->value);
    if (strength <= 0.0f)
        return;

    // no sun declared by the map, nothing to shine through
    if (VectorLength(tr.sunLight) <= 0.0f && !r_forceSun->integer)
        return;

    if (!SS_InitGL())
        return;

    // 1: through the sun shadow maps, 2: screen space
    mode = (r_sunShafts->integer != 2 && R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) &&
            tr.sunShadowDepthImage[0] && tr.sunShadowDepthImage[3])
               ? 1
               : 2;

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);

    if (mode == 2) {
        fade = SS_SunScreen(tanX, tanY, sunScreen);
        if (fade <= 0.0f) {
            ss.historyValid = qfalse;
            return;
        }
    }

    quality = (int)Com_Clamp(0, 2, r_sunShaftsQuality->integer);
    q = &ssQualities[quality];
    if (!SS_EnsureTargets(q->divisor))
        return;

    SS_TimerBegin();

    small[0] = box[0] / q->divisor;
    small[1] = box[1] / q->divisor;
    small[2] = MAX(1, box[2] / q->divisor);
    small[3] = MAX(1, box[3] / q->divisor);

    depthRect[0] = box[0] / (float)tr.renderDepthImage->width;
    depthRect[1] = box[1] / (float)tr.renderDepthImage->height;
    depthRect[2] = box[2] / (float)tr.renderDepthImage->width;
    depthRect[3] = box[3] / (float)tr.renderDepthImage->height;

    VectorScale(backEnd.viewParms.or.axis[1], -tanX, right);
    VectorScale(backEnd.viewParms.or.axis[2], tanY, up);
    zFar = backEnd.viewParms.zFar;
    distance = MAX(64.0f, r_sunShaftsDistance->value);
    // extinction per unit: a thin haze, about 22% of the light scattered
    // or lost over 2500 units at density 1
    sigma = 1.0e-4f * Com_Clamp(0.1f, 8.0f, r_sunShaftsDensity->value);
    VectorClear(dlightColor);
    if (mode == 1) {
        // darker maps are hazier: dusk air, and the beams read against the dark
        float amount = Com_Clamp(0.0f, 2.0f, r_sunShaftsAmbient->value);
        if (amount > 0.0f)
            hazeScale = Com_Clamp(0.6f, 2.5f, powf(0.106f / SS_MapAmbient(), 0.6f * amount));
        sigma *= hazeScale;

        numFogs = SS_PickFogs(distance, fogMins, fogMaxs);

        dlightBright = 8.0f * Com_Clamp(0.0f, 4.0f, r_sunShaftsDlights->value);
        if (dlightBright > 0.0f)
            numDlights = SS_PickDlights(distance, dlights, dlightColor);
    }

    SS_Bind(SSTMU_DEPTH, tr.renderDepthImage->texnum);

    /* 1: march (or radial blur) into the small target */
    march = &ss.targets[SST_MARCH];
    p = mode == 2 ? &ss.screen : numDlights ? &ss.marchDlights : &ss.march;
    GL_UseProgram(p->program);
    SS_SetVec4(p, SSU_VIEWINFO, zFar / r_znear->value, zFar, (backEnd.refdef.time % 1000000) * 0.001f, (float)(ss.frame & 1023));
    SS_SetVec4(p, SSU_DEPTHRECT, depthRect[0], depthRect[1], depthRect[2], depthRect[3]);
    if (mode == 1) {
        SS_SetVec4(p, SSU_MARCHPARAMS, distance, sigma, (float)q->steps,
                   Com_Clamp(0.0f, 1.0f, r_sunShaftsDrift->value));
        SS_SetVec3(p, SSU_VIEWORIGIN, backEnd.viewParms.or.origin);
        SS_SetVec3(p, SSU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
        SS_SetVec3(p, SSU_VIEWRIGHT, right);
        SS_SetVec3(p, SSU_VIEWUP, up);
        // the haze fills the map; past its bounds the sky stands for the air
        SS_SetVec3(p, SSU_WORLDMIN, tr.world->bmodels[0].bounds[0]);
        SS_SetVec3(p, SSU_WORLDMAX, tr.world->bmodels[0].bounds[1]);
        SS_SetMat4(p, SSU_SHADOWMVP, backEnd.refdef.sunShadowMvp[0]);
        SS_SetMat4(p, SSU_SHADOWMVP2, backEnd.refdef.sunShadowMvp[1]);
        SS_SetMat4(p, SSU_SHADOWMVP3, backEnd.refdef.sunShadowMvp[2]);
        SS_SetMat4(p, SSU_SHADOWMVP4, backEnd.refdef.sunShadowMvp[3]);
        for (i = 0; i < 4; i++)
            SS_Bind(SSTMU_SHADOW1 + i, tr.sunShadowDepthImage[i]->texnum);
        SS_Bind(SSTMU_NOISE, ss.noise);
        SS_SetFogs(p, numFogs, fogMins, fogMaxs);
        for (i = 0; i < numDlights; i++)
            SS_SetLoc4(p->dlightPos[i], dlights[i][0], dlights[i][1], dlights[i][2], dlights[i][3]);
        SS_SetVec4(p, SSU_COUNTS, (float)numFogs, (float)numDlights, dlightBright, 0.0f);
    } else {
        SS_SetVec4(p, SSU_MARCHPARAMS, 0.0f, 0.85f, (float)q->screenSteps, 0.0f);
        SS_SetVec4(p, SSU_SUNSCREEN, sunScreen[0], sunScreen[1], fade, box[2] / (float)box[3]);
    }
    SS_Draw(&march->fbo, small, GLS_DEPTHTEST_DISABLE);

    /* 2: temporal blend with last frame's result, reprojected */
    // a demo seek, a teleport, a new size or a new mode starts over
    historyWeight = 0.88f;
    if (!ss.historyValid || ss.lastMode != mode || backEnd.refdef.time < ss.lastTime ||
        backEnd.refdef.time > ss.lastTime + 500 || Distance(ss.prevOrigin, backEnd.viewParms.or.origin) > 192.0f ||
        memcmp(ss.lastSmall, small, sizeof(small)) != 0)
        historyWeight = 0.0f;

    cur = SST_HISTORY0 + ss.historyIndex;
    prev = SST_HISTORY0 + (ss.historyIndex ^ 1);

    p = &ss.temporal;
    GL_UseProgram(p->program);
    SS_SetVec4(p, SSU_EFFECTRECT, small[0], small[1], small[2], small[3]);
    SS_SetVec4(p, SSU_VIEWINFO, zFar / r_znear->value, zFar, 0.0f, 0.0f);
    SS_SetVec3(p, SSU_VIEWORIGIN, backEnd.viewParms.or.origin);
    SS_SetVec3(p, SSU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    SS_SetVec3(p, SSU_VIEWRIGHT, right);
    SS_SetVec3(p, SSU_VIEWUP, up);
    VectorScale(ss.prevAxis[1], -1.0f, prevRight);
    VectorCopy(ss.prevAxis[2], prevUp);
    SS_SetVec3(p, SSU_PREVORIGIN, ss.prevOrigin);
    SS_SetVec3(p, SSU_PREVFORWARD, ss.prevAxis[0]);
    SS_SetVec3(p, SSU_PREVRIGHT, prevRight);
    SS_SetVec3(p, SSU_PREVUP, prevUp);
    SS_SetVec4(p, SSU_BLEND, historyWeight, MAX(ss.prevTanX, 0.01f), MAX(ss.prevTanY, 0.01f),
               mode == 1 ? distance : zFar);
    SS_Bind(SSTMU_CURRENT, march->tex);
    SS_Bind(SSTMU_HISTORY, ss.targets[prev].tex);
    SS_Draw(&ss.targets[cur].fbo, small, GLS_DEPTHTEST_DISABLE);

    /* 3: wide, depth aware blur, horizontal then vertical */
    p = &ss.blur;
    GL_UseProgram(p->program);
    SS_SetVec4(p, SSU_EFFECTRECT, small[0], small[1], small[2], small[3]);
    // taps 6 screen pixels apart at any resolution
    SS_SetVec4(p, SSU_DIR, 6.0f / q->divisor, 0.0f, 0.0f, 0.0f);
    SS_Bind(SSTMU_CURRENT, ss.targets[cur].tex);
    SS_Draw(&ss.targets[SST_BLUR].fbo, small, GLS_DEPTHTEST_DISABLE);
    SS_SetVec4(p, SSU_DIR, 0.0f, 6.0f / q->divisor, 0.0f, 0.0f);
    SS_Bind(SSTMU_CURRENT, ss.targets[SST_BLUR].tex);
    SS_Draw(&ss.targets[SST_OUT].fbo, small, GLS_DEPTHTEST_DISABLE);

    /* 4: upsample, colour and add to the scene */
    // the sun's hue at full brightness; the strength sets how bright
    if (r_forceSun->integer)
        VectorCopy(backEnd.refdef.sunCol, color);
    else
        VectorCopy(tr.sunLight, color);
    maxComp = MAX(color[0], MAX(color[1], color[2]));
    if (maxComp > 0.0f)
        VectorScale(color, 1.0f / maxComp, color);
    else
        VectorSet(color, 1.0f, 1.0f, 1.0f);
    VectorCopy(color, hue);
    // lift the hue towards white a little: a saturated sun reads as tinted
    // fog, a paler one as light.  The screen space version has no shadowed
    // air to set it off, so it stays fainter.
    for (i = 0; i < 3; i++)
        color[i] = (0.15f + 0.85f * color[i]) * strength * (mode == 1 ? 1.4f : 0.25f);

    p = &ss.composite;
    GL_UseProgram(p->program);
    SS_SetVec4(p, SSU_EFFECTRECT, small[0], small[1], small[2], small[3]);
    SS_SetVec4(p, SSU_VIEWINFO, zFar / r_znear->value, zFar, 0.0f, 0.0f);
    SS_SetVec4(p, SSU_DEPTHRECT, depthRect[0], depthRect[1], depthRect[2], depthRect[3]);
    SS_SetVec3(p, SSU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    SS_SetVec3(p, SSU_VIEWRIGHT, right);
    SS_SetVec3(p, SSU_VIEWUP, up);
    SS_SetVec3(p, SSU_SUNDIR, backEnd.refdef.sunDir);
    SS_SetVec4(p, SSU_COLOR, color[0], color[1], color[2], mode == 1 ? 1.0f : 0.0f);
    SS_SetVec3(p, SSU_DLIGHTCOLOR, dlightColor);
    // HDR: added, the tone map compresses it.  8 bit: screened, never past white.
    SS_SetVec4(p, SSU_BLEND, 0.5f, r_hdr->integer ? 0.0f : 1.0f, r_sunShaftsDebug->integer ? 1.0f : 0.0f, 0.0f);
    SS_Bind(SSTMU_CURRENT, ss.targets[SST_OUT].tex);

    // scene * alpha + light
    SS_Draw(fbo, box, GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | (r_sunShaftsDebug->integer ? GLS_DSTBLEND_ZERO : GLS_DSTBLEND_SRC_ALPHA));

    /* 5: motes of dust glinting in the beams */
    dust = Com_Clamp(0.0f, 4.0f, r_sunShaftsDust->value);
    if (mode == 1 && dust > 0.0f && !r_sunShaftsDebug->integer) {
        mat4_t viewProj;

        Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, viewProj);
        p = &ss.dust;
        GL_UseProgram(p->program);
        SS_SetMat4(p, SSU_VIEWPROJ, viewProj);
        SS_SetMat4(p, SSU_SHADOWMVP, backEnd.refdef.sunShadowMvp[0]);
        SS_SetMat4(p, SSU_SHADOWMVP2, backEnd.refdef.sunShadowMvp[1]);
        SS_SetMat4(p, SSU_SHADOWMVP3, backEnd.refdef.sunShadowMvp[2]);
        SS_SetMat4(p, SSU_SHADOWMVP4, backEnd.refdef.sunShadowMvp[3]);
        SS_SetVec3(p, SSU_VIEWORIGIN, backEnd.viewParms.or.origin);
        SS_SetVec3(p, SSU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
        SS_SetVec3(p, SSU_SUNDIR, backEnd.refdef.sunDir);
        SS_SetVec4(p, SSU_VIEWINFO, zFar / r_znear->value, zFar, (backEnd.refdef.time % 1000000) * 0.001f,
                   box[3] / (2.0f * tanY));
        SS_SetVec4(p, SSU_DEPTHRECT, depthRect[0], depthRect[1], depthRect[2], depthRect[3]);
        SS_SetVec4(p, SSU_DUSTPARAMS, 384.0f, 0.4f, 0.35f * strength, 0.0f);
        SS_SetVec4(p, SSU_COLOR, hue[0], hue[1], hue[2], 1.0f);

        qglEnable(GL_PROGRAM_POINT_SIZE);
        // HDR: added.  8 bit: screened.
        SS_DrawArrays(fbo, box, GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | (r_hdr->integer ? GLS_DSTBLEND_ONE : GLS_DSTBLEND_ONE_MINUS_SRC_COLOR),
                      GL_POINTS, (int)(3000.0f * dust));
        qglDisable(GL_PROGRAM_POINT_SIZE);
    }

    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);

    SS_TimerEnd();

    // remember this view for next frame's reprojection
    ss.historyValid = qtrue;
    ss.historyIndex ^= 1;
    ss.frame++;
    ss.lastTime = backEnd.refdef.time;
    ss.lastMode = mode;
    ss.lastHaze = hazeScale;
    ss.lastFogs = numFogs;
    ss.lastDlights = numDlights;
    Com_Memcpy(ss.lastSmall, small, sizeof(small));
    VectorCopy(backEnd.viewParms.or.origin, ss.prevOrigin);
    for (i = 0; i < 3; i++)
        VectorCopy(backEnd.viewParms.or.axis[i], ss.prevAxis[i]);
    ss.prevTanX = tanX;
    ss.prevTanY = tanY;
}
