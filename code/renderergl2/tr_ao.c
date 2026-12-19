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

// Ambient occlusion (r_ao): GTAO in screen space.
//
// The renderer is forward, so the occlusion has to exist before the scene is
// lit: it is worked out right after the depth prepass of the main view, from
// the depth alone, and the main pass then multiplies only the light that is
// ambient by it: the lightmap and the light grid (lightall and the lightmap
// stages of generic), never the sun of r_sunlightMode 2 or the dynamic
// lights, which are drawn as passes of their own.  Corners, joints, columns
// against floors and the floor under a player darken; a lit wall does not
// turn grey.
//
//   1. the depth, linear, at half resolution (r_ao 1) or full (r_ao 2), and
//      4 mips of it, for the far steps of the trace (XeGTAO),
//   2. GTAO: a few slices per pixel, horizon search within r_aoRadius world
//      units, cosine weighted visible arc against a normal rebuilt from the
//      depth; slice angles and steps jittered by a blue noise tile that
//      shifts every frame,
//   3. temporal accumulation: last frame's result, reprojected with the
//      camera motion, wherever its depth agrees, clamped to the neighbourhood,
//   4. a separable depth and normal aware blur,
//   5. a depth aware upsample to full resolution, the intensity and power
//      curve, and the contact occlusion of the models on screen (one sphere
//      each, analytic): the contact shadow under players, without noise.
//
// lightall adds the fine detail of the normal maps (r_aoDetail) and the
// multiple bounce approximation of GTAO, so corners never go black.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_ao_vp;
extern const char* fallbackShader_ao_fp;

cvar_t* r_ao;
cvar_t* r_aoIntensity;
cvar_t* r_aoRadius;
cvar_t* r_aoPower;
cvar_t* r_aoDetail;
cvar_t* r_aoContact;
cvar_t* r_aoMultiBounce;
cvar_t* r_aoTemporal;
cvar_t* r_aoDebug;
cvar_t* r_aoProfile;

typedef void(APIENTRY* aoUniform4fv_t)(GLint, GLsizei, const GLfloat*);

enum {
    AOU_DEPTH,
    AOU_INPUT,
    AOU_HISTORY,
    AOU_NOISE,
    AOU_PROJ,
    AOU_TEXSIZE,
    AOU_PARAMS,
    AOU_PARAMS2,
    AOU_PREVX,
    AOU_PREVY,
    AOU_PREVZ,
    AOU_SPHERES,
    AOU_COUNT
};

static const char* aoUniformNames[AOU_COUNT] = {
    "u_Depth", "u_Input", "u_History", "u_Noise", "u_Proj", "u_TexSize",
    "u_Params", "u_Params2", "u_PrevX", "u_PrevY", "u_PrevZ", "u_Spheres"};

// texture units: 7 and up are private to the effects that use them; the
// result is read by the main pass on AO_TMU, bound again before each draw
enum {
    AOTMU_DEPTH = AO_TMU + 1,
    AOTMU_INPUT,
    AOTMU_HISTORY,
    AOTMU_NOISE
};

enum {
    AOP_DEPTH,
    AOP_DEPTH_MIP,
    AOP_TRACE,
    AOP_TEMPORAL,
    AOP_BLUR,
    AOP_UPSAMPLE,
    AOP_SHOW,
    AOP_COUNT
};

static const char* aoPassDefines[AOP_COUNT] = {
    "#define PASS_DEPTH\n", "#define PASS_DEPTH_MIP\n", "#define PASS_TRACE\n", "#define PASS_TEMPORAL\n",
    "#define PASS_BLUR\n", "#define PASS_UPSAMPLE\n", "#define PASS_SHOW\n"};

typedef struct {
    GLuint program;
    GLint loc[AOU_COUNT];
} aoProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} aoTarget_t;

#define AO_NOISE_SIZE 64
#define AO_DEPTH_MIPS 5 // levels of the depth pyramid, the full trace resolution included
// the outer share of the radius over which an occluder fades out: the inner
// 40% count in full, so the gradient out of a corner reaches across most of
// the radius instead of thinning from the first unit (FX-19 faded over all of it)
#define AO_FALLOFF 0.6f
#define AO_MAX_SPHERES 16
#define AO_QUERIES 4
#define AO_SAMPLES 256

static struct {
    qboolean glTried, glFailed, targetsFailed;
    aoProgram_t programs[AOP_COUNT];
    GLuint vao, noiseTex;
    aoUniform4fv_t uniform4fv;

    // trace resolution: linear depth (with its mips), the trace, the history pair, blur scratch
    aoTarget_t depth, trace, history[2], blur;
    FBO_t depthMips[AO_DEPTH_MIPS]; // 1 and up: the mips of depth, each to draw into
    // full resolution: what the main pass reads
    aoTarget_t result;
    int width, height, traceWidth, traceHeight, scale;

    int current;           // the history written last frame
    qboolean historyValid; // it holds last frame
    int lastFrame;
    unsigned frame;
    vec3_t prevOrigin;
    vec3_t prevAxis[3];
    float prevTanX, prevTanY;

    qboolean active;       // this view has an occlusion for the main pass

    // GPU timer
    GLuint queries[AO_QUERIES];
    qboolean queryPending[AO_QUERIES];
    int queryIndex;
    float samples[AO_SAMPLES];
    int numSamples;
} ao;

void R_AoInit(void) {
    r_ao = ri.Cvar_Get("r_ao", "0", CVAR_ARCHIVE | CVAR_LATCH);
    ri.Cvar_SetDescription(r_ao, "Ambient occlusion (GTAO) for corners, edges and joints, on the ambient light only (lightmap, light grid).\n0 off, 1 game (half resolution), 2 capture (full resolution, more samples). Needs vid_restart.");

    r_aoIntensity = ri.Cvar_Get("r_aoIntensity", "1.7", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoIntensity, "Strength of the ambient occlusion, 0 to 2.");

    r_aoRadius = ri.Cvar_Get("r_aoRadius", "160", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoRadius, "Reach of the ambient occlusion, in world units (a player is 56 tall), 8 to 256.");

    r_aoPower = ri.Cvar_Get("r_aoPower", "1.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoPower, "Contrast of the ambient occlusion: it is raised to this power, 0.5 to 4.");

    r_aoDetail = ri.Cvar_Get("r_aoDetail", "0.6", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoDetail, "Occlusion from the normal and height maps (brick joints, rivets), 0 to 1. Needs r_normalMapping 1.");

    r_aoContact = ri.Cvar_Get("r_aoContact", "0.7", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoContact, "Contact shadow of players and models on what is around them, 0 to 1.");

    r_aoMultiBounce = ri.Cvar_Get("r_aoMultiBounce", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoMultiBounce, "Give back the light that bounces inside corners, by the colour of the surface, so they never go black. 0 off.");

    r_aoTemporal = ri.Cvar_Get("r_aoTemporal", "0.15", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_aoTemporal, "Weight of the current frame in the temporal accumulation, 0.05 to 1. 1 turns it off.");

    r_aoDebug = ri.Cvar_Get("r_aoDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_aoDebug, "1 shows the ambient occlusion alone.");

    r_aoProfile = ri.Cvar_Get("r_aoProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_aoProfile, "Measure the GPU time of the ambient occlusion and print it every N frames.");

    Com_Memset(&ao, 0, sizeof(ao));
}

/*
Blue noise, void and cluster (Ulichney 1993), toroidal, at start up: a few
milliseconds for 64x64.  The rank of every pixel, as a fraction.
*/
static void AO_BlueNoise(byte* out, int size, int seed) {
    const int n = size * size;
    const float sigma = 1.5f;
    const int mask = size - 1; // a power of two
    float* lut = ri.Malloc(sizeof(float) * n);
    float* energy = ri.Malloc(sizeof(float) * n);
    byte* bits = ri.Malloc(n);
    byte* proto = ri.Malloc(n);
    int* rank = ri.Malloc(sizeof(int) * n);
    int i, ones, r, x, y;
    unsigned state = 0x9e3779b9u ^ (unsigned)seed;

#define AO_RAND() (state = state * 1664525u + 1013904223u, state >> 8)

    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            int dx = MIN(x, size - x), dy = MIN(y, size - y);
            lut[y * size + x] = expf(-(dx * dx + dy * dy) / (2.0f * sigma * sigma));
        }
    }

    // energy of the ones of a pattern, kept up to date as single bits change
#define AO_SPLAT(px, py, sgn)                                                       \
    do {                                                                            \
        int ex, ey;                                                                 \
        for (ey = 0; ey < size; ey++)                                               \
            for (ex = 0; ex < size; ex++)                                           \
                energy[ey * size + ex] += (sgn) * lut[((ey - (py)) & mask) * size + ((ex - (px)) & mask)]; \
    } while (0)

#define AO_EXTREME(want, wantMax, idx)                                              \
    do {                                                                            \
        int k;                                                                      \
        float best = (wantMax) ? -1e30f : 1e30f;                                    \
        idx = -1;                                                                   \
        for (k = 0; k < n; k++) {                                                   \
            if (bits[k] != (want))                                                  \
                continue;                                                           \
            if ((wantMax) ? energy[k] > best : energy[k] < best) {                  \
                best = energy[k];                                                   \
                idx = k;                                                            \
            }                                                                       \
        }                                                                           \
    } while (0)

    // initial pattern: a tenth of the pixels, then spread out
    Com_Memset(bits, 0, n);
    Com_Memset(energy, 0, sizeof(float) * n);
    ones = n / 10;
    for (i = 0; i < ones;) {
        int k = AO_RAND() % n;
        if (bits[k])
            continue;
        bits[k] = 1;
        AO_SPLAT(k % size, k / size, 1.0f);
        i++;
    }
    for (i = 0; i < n; i++) {
        int cluster, voidIdx;
        AO_EXTREME(1, 1, cluster);
        bits[cluster] = 0;
        AO_SPLAT(cluster % size, cluster / size, -1.0f);
        AO_EXTREME(0, 0, voidIdx);
        if (voidIdx == cluster) {
            bits[cluster] = 1;
            AO_SPLAT(cluster % size, cluster / size, 1.0f);
            break;
        }
        bits[voidIdx] = 1;
        AO_SPLAT(voidIdx % size, voidIdx / size, 1.0f);
    }
    Com_Memcpy(proto, bits, n);

    // phase 1: take the tightest clusters out of the initial pattern
    {
        float* saved = ri.Malloc(sizeof(float) * n);
        Com_Memcpy(saved, energy, sizeof(float) * n);
        for (r = ones - 1; r >= 0; r--) {
            int cluster;
            AO_EXTREME(1, 1, cluster);
            bits[cluster] = 0;
            AO_SPLAT(cluster % size, cluster / size, -1.0f);
            rank[cluster] = r;
        }
        Com_Memcpy(bits, proto, n);
        Com_Memcpy(energy, saved, sizeof(float) * n);
        ri.Free(saved);
    }

    // phase 2 and 3: fill the largest voids
    for (r = ones; r < n; r++) {
        int voidIdx;
        AO_EXTREME(0, 0, voidIdx);
        bits[voidIdx] = 1;
        AO_SPLAT(voidIdx % size, voidIdx / size, 1.0f);
        rank[voidIdx] = r;
    }

    for (i = 0; i < n; i++)
        out[i] = (byte)((rank[i] * 256) / n);

#undef AO_RAND
#undef AO_SPLAT
#undef AO_EXTREME

    ri.Free(lut);
    ri.Free(energy);
    ri.Free(bits);
    ri.Free(proto);
    ri.Free(rank);
}

static GLuint AO_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "ao shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean AO_Link(aoProgram_t* p, int pass) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", aoPassDefines[pass]);

    vs = AO_Compile(GL_VERTEX_SHADER, header, fallbackShader_ao_vp, aoPassDefines[pass]);
    if (!vs)
        return qfalse;
    fs = AO_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_ao_fp, aoPassDefines[pass]);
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
        ri.Printf(PRINT_WARNING, "ao program %s failed to link:\n%s\n", aoPassDefines[pass], log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < AOU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, aoUniformNames[i]);
    if (p->loc[AOU_SPHERES] < 0)
        p->loc[AOU_SPHERES] = qglGetUniformLocation(p->program, "u_Spheres[0]");

    GL_UseProgram(p->program);
    if (p->loc[AOU_DEPTH] >= 0)
        qglUniform1i(p->loc[AOU_DEPTH], AOTMU_DEPTH);
    if (p->loc[AOU_INPUT] >= 0)
        qglUniform1i(p->loc[AOU_INPUT], AOTMU_INPUT);
    if (p->loc[AOU_HISTORY] >= 0)
        qglUniform1i(p->loc[AOU_HISTORY], AOTMU_HISTORY);
    if (p->loc[AOU_NOISE] >= 0)
        qglUniform1i(p->loc[AOU_NOISE], AOTMU_NOISE);

    return qtrue;
}

static void AO_SetVec4(const aoProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void AO_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static GLuint AO_NewTexture(GLint filter, GLint wrap) {
    GLuint tex;

    qglGenTextures(1, &tex);
    AO_Bind(AOTMU_INPUT, tex);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    return tex;
}

static qboolean AO_InitGL(void) {
    int i;

    if (ao.glTried)
        return !ao.glFailed;
    ao.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 50)) {
        ri.Printf(PRINT_WARNING, "ambient occlusion unavailable: it needs OpenGL 3.2\n");
        ao.glFailed = qtrue;
        return qfalse;
    }

    ao.uniform4fv = (aoUniform4fv_t)SDL_GL_GetProcAddress("glUniform4fv");

    for (i = 0; i < AOP_COUNT; i++) {
        if (!AO_Link(&ao.programs[i], i)) {
            ri.Printf(PRINT_WARNING, "ambient occlusion unavailable: its programs did not build\n");
            ao.glFailed = qtrue;
            return qfalse;
        }
    }

    qglGenVertexArrays(1, &ao.vao);

    {
        byte* a = ri.Malloc(AO_NOISE_SIZE * AO_NOISE_SIZE);
        byte* b = ri.Malloc(AO_NOISE_SIZE * AO_NOISE_SIZE);
        byte* rg = ri.Malloc(AO_NOISE_SIZE * AO_NOISE_SIZE * 2);
        int start = ri.Milliseconds();

        AO_BlueNoise(a, AO_NOISE_SIZE, 1);
        AO_BlueNoise(b, AO_NOISE_SIZE, 2);
        for (i = 0; i < AO_NOISE_SIZE * AO_NOISE_SIZE; i++) {
            rg[i * 2 + 0] = a[i];
            rg[i * 2 + 1] = b[i];
        }
        ao.noiseTex = AO_NewTexture(GL_NEAREST, GL_REPEAT);
        qglTextureImage2DEXT(ao.noiseTex, GL_TEXTURE_2D, 0, GL_RG8, AO_NOISE_SIZE, AO_NOISE_SIZE, 0, GL_RG, GL_UNSIGNED_BYTE, rg);
        ri.Free(a);
        ri.Free(b);
        ri.Free(rg);
        ri.Printf(PRINT_ALL, "ambient occlusion: blue noise in %d msec\n", ri.Milliseconds() - start);
    }

    return qtrue;
}

static void AO_DeleteTarget(aoTarget_t* t) {
    if (glState.currentFBO == &t->fbo)
        FBO_Bind(NULL);
    if (t->fbo.frameBuffer)
        qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
    if (t->tex)
        qglDeleteTextures(1, &t->tex);
    Com_Memset(t, 0, sizeof(*t));
}

static void AO_DeleteTargets(void) {
    int i;

    for (i = 1; i < AO_DEPTH_MIPS; i++) {
        if (glState.currentFBO == &ao.depthMips[i])
            FBO_Bind(NULL);
        if (ao.depthMips[i].frameBuffer)
            qglDeleteFramebuffers(1, &ao.depthMips[i].frameBuffer);
    }
    Com_Memset(ao.depthMips, 0, sizeof(ao.depthMips));
    AO_DeleteTarget(&ao.depth);
    AO_DeleteTarget(&ao.trace);
    AO_DeleteTarget(&ao.history[0]);
    AO_DeleteTarget(&ao.history[1]);
    AO_DeleteTarget(&ao.blur);
    AO_DeleteTarget(&ao.result);
    ao.width = ao.height = 0;
    ao.historyValid = qfalse;
}

static qboolean AO_NewTarget(aoTarget_t* t, const char* name, int w, int h, GLint internal, GLenum format, GLenum type) {
    GLenum status;

    t->tex = AO_NewTexture(GL_NEAREST, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, NULL);

    Q_strncpyz(t->fbo.name, name, sizeof(t->fbo.name));
    t->fbo.index = -1;
    t->fbo.width = w;
    t->fbo.height = h;
    qglGenFramebuffers(1, &t->fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(t->fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);

    status = qglCheckNamedFramebufferStatusEXT(t->fbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "ao target %s incomplete (0x%x): ambient occlusion off\n", name, status);
        return qfalse;
    }
    return qtrue;
}

/*
The mips of the depth: levels 1 and up of its texture, each with a
framebuffer of its own.  A level is drawn from the one above it, with the
texture's base and max level narrowed to that one, so it is never read and
written at once.
*/
static qboolean AO_NewDepthMips(int w, int h) {
    int i;

    for (i = 1; i < AO_DEPTH_MIPS; i++) {
        qglTextureImage2DEXT(ao.depth.tex, GL_TEXTURE_2D, i, GL_R32F, MAX(1, w >> i), MAX(1, h >> i), 0, GL_RED, GL_FLOAT, NULL);
    }
    qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, AO_DEPTH_MIPS - 1);

    for (i = 1; i < AO_DEPTH_MIPS; i++) {
        FBO_t* f = &ao.depthMips[i];

        Com_sprintf(f->name, sizeof(f->name), "_aoDepthMip%d", i);
        f->index = -1;
        f->width = MAX(1, w >> i);
        f->height = MAX(1, h >> i);
        qglGenFramebuffers(1, &f->frameBuffer);
        qglNamedFramebufferTexture2DEXT(f->frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ao.depth.tex, i);
        if (qglCheckNamedFramebufferStatusEXT(f->frameBuffer, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            ri.Printf(PRINT_WARNING, "ao target %s incomplete: ambient occlusion off\n", f->name);
            return qfalse;
        }
    }
    return qtrue;
}

static qboolean AO_EnsureTargets(void) {
    int w, h, scale, tw, th;

    if (!tr.renderDepthImage)
        return qfalse;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;
    scale = r_ao->integer >= 2 ? 1 : 2;

    if (ao.result.tex && ao.width == w && ao.height == h && ao.scale == scale)
        return qtrue;
    if (ao.targetsFailed)
        return qfalse;

    AO_DeleteTargets();

    tw = MAX(1, (w + scale - 1) / scale);
    th = MAX(1, (h + scale - 1) / scale);

    if (!AO_NewTarget(&ao.depth, "_aoDepth", tw, th, GL_R32F, GL_RED, GL_FLOAT) || !AO_NewDepthMips(tw, th) ||
        !AO_NewTarget(&ao.trace, "_aoTrace", tw, th, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT) ||
        !AO_NewTarget(&ao.history[0], "_aoHistory0", tw, th, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT) ||
        !AO_NewTarget(&ao.history[1], "_aoHistory1", tw, th, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT) ||
        !AO_NewTarget(&ao.blur, "_aoBlur", tw, th, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT) ||
        !AO_NewTarget(&ao.result, "_aoResult", w, h, GL_R8, GL_RED, GL_UNSIGNED_BYTE)) {
        AO_DeleteTargets();
        ao.targetsFailed = qtrue;
        return qfalse;
    }

    ao.width = w;
    ao.height = h;
    ao.traceWidth = tw;
    ao.traceHeight = th;
    ao.scale = scale;
    ao.historyValid = qfalse;
    return qtrue;
}

void R_AoShutdown(void) {
    int i;

    AO_DeleteTargets();

    if (ao.glTried && !ao.glFailed) {
        GL_UseProgram(0);
        for (i = 0; i < AOP_COUNT; i++) {
            if (ao.programs[i].program)
                qglDeleteProgram(ao.programs[i].program);
        }
        if (ao.vao)
            qglDeleteVertexArrays(1, &ao.vao);
        if (ao.noiseTex)
            qglDeleteTextures(1, &ao.noiseTex);
    }
    if (ao.queries[0])
        qglDeleteQueries(AO_QUERIES, ao.queries);

    Com_Memset(&ao, 0, sizeof(ao));
}

static int AO_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static qboolean AO_TimerBegin(void) {
    int i;

    if (!r_aoProfile->integer)
        return qfalse;
    if (!ao.queries[0])
        qglGenQueries(AO_QUERIES, ao.queries);

    for (i = 0; i < AO_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!ao.queryPending[i])
            continue;
        qglGetQueryObjectiv(ao.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(ao.queries[i], GL_QUERY_RESULT, &elapsed);
        ao.queryPending[i] = qfalse;
        if (ao.numSamples < AO_SAMPLES)
            ao.samples[ao.numSamples++] = elapsed / 1.0e6f;
    }

    if (ao.numSamples >= MIN(r_aoProfile->integer, AO_SAMPLES)) {
        qsort(ao.samples, ao.numSamples, sizeof(ao.samples[0]), AO_CompareFloats);
        ri.Printf(PRINT_ALL, "ao: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (r_ao %d, %dx%d, trace %dx%d)\n",
                  ao.samples[0], ao.samples[ao.numSamples / 2], ao.samples[ao.numSamples - 1], ao.numSamples,
                  r_ao->integer, ao.width, ao.height, ao.traceWidth, ao.traceHeight);
        ao.numSamples = 0;
    }

    if (ao.queryPending[ao.queryIndex])
        return qfalse;
    qglBeginQuery(GL_TIME_ELAPSED, ao.queries[ao.queryIndex]);
    return qtrue;
}

static void AO_TimerEnd(void) {
    qglEndQuery(GL_TIME_ELAPSED);
    ao.queryPending[ao.queryIndex] = qtrue;
    ao.queryIndex = (ao.queryIndex + 1) % AO_QUERIES;
}

static void AO_DrawFbo(FBO_t* fbo) {
    FBO_Bind(fbo);
    qglViewport(0, 0, fbo->width, fbo->height);
    qglScissor(0, 0, fbo->width, fbo->height);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
}

static void AO_Draw(aoTarget_t* t) {
    AO_DrawFbo(&t->fbo);
}

/*
The models on screen as spheres, in view space, for the contact occlusion:
the nearest ones that stand in the world, not the view weapon, not the
player's own body in first person, not a model the viewer cannot see
(RF_OCCLUDED: its contact shadow would show through a thin wall).
*/
static int AO_GatherSpheres(float* out, const vec3_t right, const vec3_t up, const vec3_t forward) {
    float dist[AO_MAX_SPHERES];
    int i, count = 0;

    for (i = 0; i < backEnd.refdef.num_entities; i++) {
        const trRefEntity_t* ent = &backEnd.refdef.entities[i];
        const refEntity_t* e = &ent->e;
        model_t* model;
        vec3_t mins, maxs, center, local, d;
        float radius, z, worst;
        int slot, k;

        if (e->reType != RT_MODEL || (e->renderfx & (RF_DEPTHHACK | RF_FIRST_PERSON | RF_THIRD_PERSON | RF_OCCLUDED)))
            continue;
        model = R_GetModelByHandle(e->hModel);
        if (!model || model->type == MOD_BAD || model->type == MOD_BRUSH)
            continue;

        R_ModelBounds(e->hModel, mins, maxs);
        VectorAdd(mins, maxs, local);
        VectorScale(local, 0.5f, local);
        // the sphere fits the narrow sides: a body is taller than it is wide
        radius = 0.5f * MIN(maxs[0] - mins[0], maxs[1] - mins[1]);
        radius = MIN(radius, 0.5f * (maxs[2] - mins[2]));
        if (e->nonNormalizedAxes) {
            radius *= VectorLength(e->axis[0]);
        }
        if (radius < 2.0f || radius > 64.0f)
            continue;

        VectorCopy(e->origin, center);
        VectorMA(center, local[0], e->axis[0], center);
        VectorMA(center, local[1], e->axis[1], center);
        VectorMA(center, local[2], e->axis[2], center);

        VectorSubtract(center, backEnd.viewParms.or.origin, d);
        z = DotProduct(d, forward);
        if (z < -4.0f * radius || z > 3000.0f)
            continue;

        // keep the nearest
        if (count < AO_MAX_SPHERES) {
            slot = count++;
        } else {
            slot = 0;
            worst = dist[0];
            for (k = 1; k < count; k++) {
                if (dist[k] > worst) {
                    worst = dist[k];
                    slot = k;
                }
            }
            if (z >= worst)
                continue;
        }
        dist[slot] = z;
        out[slot * 4 + 0] = DotProduct(d, right);
        out[slot * 4 + 1] = DotProduct(d, up);
        out[slot * 4 + 2] = z;
        out[slot * 4 + 3] = radius;
    }
    return count;
}

/*
At renderer start up, so that building the programs and the blue noise never
stalls a frame in game.
*/
void R_AoStartup(void) {
    if (r_ao->integer)
        AO_InitGL();
}

/* r_effectsStatus: why the occlusion cannot run, NULL when it can */
const char* R_AoFailure(void) {
    if (ao.glFailed)
        return "its programs did not build (needs OpenGL 3.2)";
    if (ao.targetsFailed)
        return "its render targets could not be made";
    if (r_ao->integer && !ao.glTried)
        return "not set up: r_ao was 0 when the renderer started";
    return NULL;
}

qboolean R_AoActive(void) {
    return ao.active;
}

void RB_AoBindResult(void) {
    AO_Bind(AO_TMU, ao.result.tex);
}

void RB_AoEndView(void) {
    ao.active = qfalse;
}

/*
Called inside the depth prepass of a view, with the prepass depth resolved
into tr.renderDepthImage.  Only the main view of the frame gets an
occlusion: the one drawn into the render FBO, not a portal, a mirror or a
cube map face.
*/
void RB_AoPass(FBO_t* viewFbo) {
    vec3_t right, up, forward;
    float tanX, tanY, zFar, zNear, maxPixels, radius;
    float spheres[AO_MAX_SPHERES * 4];
    int numSpheres, slices, steps, cur, prev, quality, i;
    qboolean timing, temporal;
    aoProgram_t* p;

    ao.active = qfalse;

    if (!r_ao->integer || viewFbo != tr.renderFbo || !tr.renderFbo || backEnd.viewParms.isPortal)
        return;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL))
        return;
    if (!AO_InitGL() || !AO_EnsureTargets())
        return;
    // the main pass finds its pixel in the result by gl_FragCoord
    if (backEnd.viewParms.viewportX != 0 || backEnd.viewParms.viewportY != 0 ||
        backEnd.viewParms.viewportWidth != ao.width || backEnd.viewParms.viewportHeight != ao.height)
        return;

    timing = AO_TimerBegin();

    quality = r_ao->integer >= 2 ? 2 : 1;
    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    zNear = r_znear->value;
    zFar = backEnd.viewParms.zFar;
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    VectorCopy(backEnd.viewParms.or.axis[2], up);
    VectorCopy(backEnd.viewParms.or.axis[0], forward);

    // a second main view in the same frame has no history of its own
    temporal = ao.historyValid && ao.lastFrame != tr.frameCount && r_aoTemporal->value < 0.999f;
    ao.lastFrame = tr.frameCount;
    ao.frame++;

    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(ao.vao);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    AO_Bind(AOTMU_DEPTH, tr.renderDepthImage->texnum);
    AO_Bind(AOTMU_NOISE, ao.noiseTex);

#define AO_COMMON(prog, inW, inH, outW, outH)                                       \
    do {                                                                            \
        GL_UseProgram((prog)->program);                                             \
        AO_SetVec4((prog), AOU_PROJ, tanX, tanY, zFar / zNear, zFar);               \
        AO_SetVec4((prog), AOU_TEXSIZE, (inW), (inH), (outW), (outH));              \
    } while (0)

    /* 1: linear depth at the trace resolution, and its mips */
    radius = Com_Clamp(8.0f, 256.0f, r_aoRadius->value);
    p = &ao.programs[AOP_DEPTH];
    AO_COMMON(p, ao.width, ao.height, ao.traceWidth, ao.traceHeight);
    AO_SetVec4(p, AOU_PARAMS, ao.scale == 2 ? 1.0f : 0.0f, 0, 0, 0);
    AO_Draw(&ao.depth);

    p = &ao.programs[AOP_DEPTH_MIP];
    GL_UseProgram(p->program);
    AO_SetVec4(p, AOU_PARAMS, radius, 0, 0, 0);
    AO_Bind(AOTMU_INPUT, ao.depth.tex);
    for (i = 1; i < AO_DEPTH_MIPS; i++) {
        qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, i - 1);
        qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, i - 1);
        AO_DrawFbo(&ao.depthMips[i]);
    }
    qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    qglTextureParameteriEXT(ao.depth.tex, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, AO_DEPTH_MIPS - 1);

    /* 2: GTAO */
    slices = quality == 2 ? 3 : 2;
    steps = quality == 2 ? 10 : 8;
    // the radius on screen is bounded only near the camera: at a fifth of the
    // height (FX-19) every corner closer than ~700 units had its world radius
    // cut down, to a few units right in front of the player.  The mips keep
    // the long steps cheap.
    maxPixels = 0.5f * ao.traceHeight;
    p = &ao.programs[AOP_TRACE];
    AO_COMMON(p, ao.traceWidth, ao.traceHeight, ao.traceWidth, ao.traceHeight);
    AO_SetVec4(p, AOU_PARAMS, radius, (float)slices, (float)steps, maxPixels);
    // R2 sequence: every frame a new, evenly spread shift of the noise
    AO_SetVec4(p, AOU_PARAMS2, fmodf(ao.frame * 0.7548776662f, 1.0f), fmodf(ao.frame * 0.5698402910f, 1.0f),
               AO_FALLOFF, ao.scale == 2 ? 2.3f : 3.3f);
    AO_Draw(&ao.trace);

    /* 3: temporal accumulation */
    prev = ao.current;
    cur = ao.current ^ 1;
    {
        vec3_t delta;
        float m[3][4];

        VectorSubtract(backEnd.viewParms.or.origin, ao.prevOrigin, delta);
        for (i = 0; i < 3; i++) {
            // the axes of last frame's view, x right, y up, z forward
            const float* a = ao.prevAxis[i];
            m[i][0] = DotProduct(a, right);
            m[i][1] = DotProduct(a, up);
            m[i][2] = DotProduct(a, forward);
            m[i][3] = DotProduct(a, delta);
        }

        AO_Bind(AOTMU_INPUT, ao.trace.tex);
        AO_Bind(AOTMU_HISTORY, ao.history[prev].tex);
        p = &ao.programs[AOP_TEMPORAL];
        AO_COMMON(p, ao.traceWidth, ao.traceHeight, ao.traceWidth, ao.traceHeight);
        AO_SetVec4(p, AOU_PARAMS, temporal ? 1.0f : 0.0f, Com_Clamp(0.05f, 1.0f, r_aoTemporal->value), ao.prevTanX, ao.prevTanY);
        AO_SetVec4(p, AOU_PREVX, m[0][0], m[0][1], m[0][2], m[0][3]);
        AO_SetVec4(p, AOU_PREVY, m[1][0], m[1][1], m[1][2], m[1][3]);
        AO_SetVec4(p, AOU_PREVZ, m[2][0], m[2][1], m[2][2], m[2][3]);
        AO_Draw(&ao.history[cur]);

        ao.current = cur;
        ao.historyValid = qtrue;
        VectorCopy(backEnd.viewParms.or.origin, ao.prevOrigin);
        VectorCopy(right, ao.prevAxis[0]);
        VectorCopy(up, ao.prevAxis[1]);
        VectorCopy(forward, ao.prevAxis[2]);
        ao.prevTanX = tanX;
        ao.prevTanY = tanY;
    }

    /* 4: bilateral blur, horizontal then vertical */
    p = &ao.programs[AOP_BLUR];
    AO_Bind(AOTMU_INPUT, ao.history[cur].tex);
    AO_COMMON(p, ao.traceWidth, ao.traceHeight, ao.traceWidth, ao.traceHeight);
    AO_SetVec4(p, AOU_PARAMS, 1, 0, quality == 2 ? 6 : 5, 0);
    AO_Draw(&ao.blur);
    AO_Bind(AOTMU_INPUT, ao.blur.tex);
    AO_SetVec4(p, AOU_PARAMS, 0, 1, quality == 2 ? 6 : 5, 0);
    AO_Draw(&ao.trace);

    /* 5: upsample, curve, contact occlusion */
    numSpheres = r_aoContact->value > 0.0f && ao.uniform4fv ? AO_GatherSpheres(spheres, right, up, forward) : 0;
    AO_Bind(AOTMU_INPUT, ao.trace.tex);
    p = &ao.programs[AOP_UPSAMPLE];
    AO_COMMON(p, ao.traceWidth, ao.traceHeight, ao.width, ao.height);
    AO_SetVec4(p, AOU_PARAMS, Com_Clamp(0.0f, 2.0f, r_aoIntensity->value), Com_Clamp(0.5f, 4.0f, r_aoPower->value),
               (float)numSpheres, Com_Clamp(0.0f, 1.0f, r_aoContact->value));
    AO_SetVec4(p, AOU_PARAMS2, (float)ao.scale, 0, 0, 0);
    if (numSpheres && p->loc[AOU_SPHERES] >= 0)
        ao.uniform4fv(p->loc[AOU_SPHERES], numSpheres, spheres);
    AO_Draw(&ao.result);

#undef AO_COMMON

    qglBindVertexArray(0);

    if (timing)
        AO_TimerEnd();

    GL_State(GLS_DEFAULT);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);

    ao.active = qtrue;
}

/*
r_aoDebug 1: the occlusion alone, over the frame.
*/
void RB_AoDebug(FBO_t* fbo) {
    if (!r_ao->integer || !r_aoDebug->integer || !fbo || ao.glFailed || !ao.result.tex || ao.lastFrame != tr.frameCount)
        return;

    FBO_Bind(fbo);
    qglViewport(0, 0, ao.width, ao.height);
    qglScissor(0, 0, ao.width, ao.height);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(ao.vao);
    AO_Bind(AOTMU_INPUT, ao.result.tex);
    GL_UseProgram(ao.programs[AOP_SHOW].program);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglBindVertexArray(0);
    GL_State(GLS_DEFAULT);
}
