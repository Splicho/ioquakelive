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
Lava and slime surfaces (r_lava).

The liquids of Quake Live are plain Q3 shaders: a texture that wobbles with
tcMod turb.  With r_lava on, the main pass draws every surface whose shader
has lava contents (and slime, with r_lavaSlime) with one procedural program
instead of its stages (glsl/lava_fp.glsl): plates of cooled crust with
glowing cracks, coloured by the temperature through Planck's law, emission
far above 1 for the tonemapper and the bloom, flowing along the original
shader's tcMod scroll, down falls, and turning over slowly in pools.

  r_lava 1   crust, cracks and flow
  r_lava 2   plus bubbles that grow, burst and crust over again; cg_lavafx.c
             throws droplets where they burst and lights the surroundings
  r_lava 3   plus a 2D simulation of the crust of the pools: it forms as the
             melt cools, tears where the melt wells up, piles where flows meet,
             and is blown away by the bursts (fragment passes into a small
             texture, so it runs wherever the rest does)

Nothing else changes: the depth prepass, shadow maps, the fog pass and the
material pass of the reflections draw these surfaces as before.  The
programs are linked here, like tr_ssr.c does, so the renderer's shared
uniform list is left alone.
*/

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

void R_LoadImage(const char* name, byte** pic, int* width, int* height, GLenum* picFormat, int* numMips);

cvar_t* r_lava;
cvar_t* r_lavaSlime;
cvar_t* r_lavaGlow;
cvar_t* r_lavaScale;
cvar_t* r_lavaSpeed;
cvar_t* r_lavaStats;
cvar_t* r_lavaLook;

extern const char* fallbackShader_lava_common;
extern const char* fallbackShader_lava_vp;
extern const char* fallbackShader_lava_fp;
extern const char* fallbackShader_lava_sim_vp;
extern const char* fallbackShader_lava_sim_fp;

#ifndef GL_TIMESTAMP
#define GL_TIMESTAMP 0x8E28
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif

// texture unit of the simulation state: 7 and up are private to effects
#define LAVA_TMU_CRUST 12
#define LAVA_TMU_SIM 13
#define LAVA_TMU_DEPTH 14

#ifndef GL_R16F
#define GL_R16F 0x822D
#endif
#define LAVA_CRUST_SIZE 512 // texels across the crust field's tile: 4 units each
#define LAVA_SIM_SIZE 512
#define LAVA_SIM_TILE 2048.0f
#define LAVA_SIM_RATE 30.0f
#define LAVA_SIM_MAX_STEPS 4

#define LAVA_QUERY_FRAMES 4
#define LAVA_QUERY_DRAWS 48

enum {
    LU_MVP,
    LU_DEFORM,
    LU_DEFORMINFO,
    LU_TIME,
    LU_PARAMS,
    LU_FLOW,
    LU_TINT,
    LU_VIEWORIGIN,
    LU_SIMINFO,
    LU_SIMMAP,
    LU_STATE,
    LU_STEP,
    LU_TILE,
    LU_DIFFUSEMAP,
    LU_DEPTHMAP,
    LU_DEPTHINFO,
    LU_CRUSTMAP,
    LU_COUNT
};

static const char* lavaUniformNames[LU_COUNT] = {
    "u_ModelViewProjectionMatrix", "u_Deform", "u_DeformInfo", "u_Time", "u_Params", "u_Flow", "u_Tint",
    "u_ViewOrigin", "u_SimInfo", "u_SimMap", "u_State", "u_Step", "u_Tile", "u_DiffuseMap", "u_DepthMap", "u_DepthInfo", "u_CrustMap"};

typedef struct {
    GLuint program;
    GLint loc[LU_COUNT];
} lavaProgram_t;

typedef enum {
    LAVA_UNKNOWN,
    LAVA_NONE,
    LAVA_LAVA,
    LAVA_SLIME
} lavaKind_t;

typedef struct {
    const shader_t* shader;
    lavaKind_t kind;
    vec4_t tint;      // slime colour and opacity
    vec2_t scroll;    // tcMod scroll of the first stage, in its base texture coordinates
    int stateBits;
    image_t* image;   // the texture that shows the liquid's character
} lavaInfo_t;

typedef void(APIENTRY* lavaQueryCounter_t)(GLuint, GLenum);
typedef void(APIENTRY* lavaGetQueryObjectui64v_t)(GLuint, GLenum, GLuint64*);

static struct {
    qboolean glTried, glFailed;
    char failReason[96]; // why the last program failed to build (Lava_Compile, Lava_Link)
    lavaProgram_t surface;
    lavaProgram_t sim;

    lavaInfo_t info[MAX_SHADERS];

    // simulation (r_lava 3)
    qboolean crustTried;
    GLuint crustTex;     // the crust field over one tile, with mipmaps (0: worked out per pixel)

    qboolean simTried, simFailed, simValid;
    GLuint simTex[2];
    FBO_t simFbo[2];
    GLuint simVao;
    int simCurrent;
    int simFrame;
    double simTime;

    // GPU time of the lava draws (r_lavaStats)
    lavaQueryCounter_t queryCounter;
    lavaGetQueryObjectui64v_t getQueryObjectui64v;
    GLuint queries[LAVA_QUERY_FRAMES][LAVA_QUERY_DRAWS * 2];
    int queryCount[LAVA_QUERY_FRAMES];
    qboolean queryPending[LAVA_QUERY_FRAMES];
    int queryFrame;     // tr.frameCount of the slot being filled
    int querySlot;
    double statMs;
    int statFrames, statDraws, statLastPrint;
    int statMode;
    float simMs;
} lava;

/*
=============================================================================
Programs
=============================================================================
*/

/*
The driver's info log of a shader or program that failed, whole: ri.Printf
cuts a message at about 4 KB, so it goes out in pieces.
*/
static void Lava_PrintLog(GLuint object, qboolean program) {
    char part[1024];
    char* log;
    GLint length = 0;
    int i;

    if (program)
        qglGetProgramiv(object, GL_INFO_LOG_LENGTH, &length);
    else
        qglGetShaderiv(object, GL_INFO_LOG_LENGTH, &length);
    if (length <= 1) {
        ri.Printf(PRINT_WARNING, "(the driver gave no log)\n");
        return;
    }
    log = ri.Malloc(length + 1);
    if (program)
        qglGetProgramInfoLog(object, length, NULL, log);
    else
        qglGetShaderInfoLog(object, length, NULL, log);
    log[length] = '\0';
    for (i = 0; log[i]; i += sizeof(part) - 1) {
        Q_strncpyz(part, log + i, sizeof(part));
        ri.Printf(PRINT_WARNING, "%s", part);
    }
    ri.Printf(PRINT_WARNING, "\n");
    ri.Free(log);
}

static GLuint Lava_Compile(GLenum type, const char* header, const char* common, const char* source, const char* name) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[3];
    GLint status = 0;
    int n = 0;

    strings[n++] = header;
    if (common)
        strings[n++] = common;
    strings[n++] = source;
    qglShaderSource(shader, n, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        Com_sprintf(lava.failReason, sizeof(lava.failReason), "the %s %s shader did not compile", name,
                    type == GL_VERTEX_SHADER ? "vertex" : "fragment");
        ri.Printf(PRINT_WARNING, "lava: %s; the driver says:\n", lava.failReason);
        Lava_PrintLog(shader, qfalse);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean Lava_Link(lavaProgram_t* p, const char* name, const char* vp, const char* fp, qboolean attribs, const char* defines) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", defines ? defines : "");

    vs = Lava_Compile(GL_VERTEX_SHADER, header, NULL, vp, name);
    if (!vs)
        return qfalse;
    fs = Lava_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_lava_common, fp, name);
    if (!fs) {
        qglDeleteShader(vs);
        return qfalse;
    }

    p->program = qglCreateProgram();
    qglAttachShader(p->program, vs);
    qglAttachShader(p->program, fs);
    if (attribs) {
        // the world's vertex arrays use the renderer's attribute slots
        qglBindAttribLocation(p->program, ATTR_INDEX_POSITION, "attr_Position");
        qglBindAttribLocation(p->program, ATTR_INDEX_NORMAL, "attr_Normal");
        qglBindAttribLocation(p->program, ATTR_INDEX_TEXCOORD, "attr_TexCoord0");
    }
    qglLinkProgram(p->program);
    qglDetachShader(p->program, vs);
    qglDetachShader(p->program, fs);
    qglDeleteShader(vs);
    qglDeleteShader(fs);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        Com_sprintf(lava.failReason, sizeof(lava.failReason), "the %s program did not link", name);
        ri.Printf(PRINT_WARNING, "lava: %s; the driver says:\n", lava.failReason);
        Lava_PrintLog(p->program, qtrue);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < LU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, lavaUniformNames[i]);

    GL_UseProgram(p->program);
    if (p->loc[LU_SIMMAP] >= 0)
        qglUniform1i(p->loc[LU_SIMMAP], LAVA_TMU_SIM);
    if (p->loc[LU_STATE] >= 0)
        qglUniform1i(p->loc[LU_STATE], LAVA_TMU_SIM);
    if (p->loc[LU_DIFFUSEMAP] >= 0)
        qglUniform1i(p->loc[LU_DIFFUSEMAP], TB_DIFFUSEMAP);
    if (p->loc[LU_DEPTHMAP] >= 0)
        qglUniform1i(p->loc[LU_DEPTHMAP], LAVA_TMU_DEPTH);
    if (p->loc[LU_CRUSTMAP] >= 0)
        qglUniform1i(p->loc[LU_CRUSTMAP], LAVA_TMU_CRUST);
    return qtrue;
}

static void Lava_DeleteProgram(lavaProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void Lava_SetVec4(const lavaProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static qboolean Lava_Supported(void) {
    int glsl = glRefConfig.glslMajorVersion * 100 + glRefConfig.glslMinorVersion;

    return qglesMajorVersion == 0 && glsl >= 150 && glRefConfig.vertexArrayObject;
}

static qboolean Lava_InitGL(void) {
    if (lava.glTried)
        return !lava.glFailed;
    lava.glTried = qtrue;

    if (!Lava_Supported()) {
        lava.glFailed = qtrue;
        if (qglesMajorVersion)
            ri.Printf(PRINT_WARNING, "r_lava unavailable: not on OpenGL ES; the map's own lava is drawn\n");
        else if (glRefConfig.glslMajorVersion * 100 + glRefConfig.glslMinorVersion < 150)
            ri.Printf(PRINT_WARNING, "r_lava unavailable: it needs GLSL 1.50 and the driver has %d.%02d; the map's own lava is drawn\n",
                      glRefConfig.glslMajorVersion, glRefConfig.glslMinorVersion);
        else
            ri.Printf(PRINT_WARNING, "r_lava unavailable: the driver has no vertex array objects; the map's own lava is drawn\n");
        return qfalse;
    }
    lava.failReason[0] = '\0';
    if (!Lava_Link(&lava.surface, "lava", fallbackShader_lava_vp, fallbackShader_lava_fp, qtrue, NULL)) {
        lava.glFailed = qtrue;
        // The driver's log went out above; this line is the summary.
        ri.Printf(PRINT_WARNING, "r_lava unavailable: %s (GL %s, GLSL %d.%02d); the map's own lava is drawn\n",
                  lava.failReason[0] ? lava.failReason : "the lava shader did not build", glConfig.version_string,
                  glRefConfig.glslMajorVersion, glRefConfig.glslMinorVersion);
        return qfalse;
    }

    lava.queryCounter = (lavaQueryCounter_t)SDL_GL_GetProcAddress("glQueryCounter");
    lava.getQueryObjectui64v = (lavaGetQueryObjectui64v_t)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
    return qtrue;
}

/*
=============================================================================
What a shader is
=============================================================================
*/

// Colour of a texture: the mean of its texels, read from the file once.
static qboolean Lava_ImageColor(const image_t* image, vec3_t out) {
    byte* pic = NULL;
    int width = 0, height = 0, numMips = 0, i, n;
    GLenum format = GL_RGBA8;
    double sum[3] = {0, 0, 0};

    if (!image || image->imgName[0] == '*' || image->imgName[0] == '_')
        return qfalse;

    R_LoadImage(image->imgName, &pic, &width, &height, &format, &numMips);
    if (!pic)
        return qfalse;
    if (format != GL_RGBA8 || width <= 0 || height <= 0) {
        ri.Free(pic);
        return qfalse;
    }
    n = width * height;
    for (i = 0; i < n; i++) {
        sum[0] += pic[i * 4 + 0];
        sum[1] += pic[i * 4 + 1];
        sum[2] += pic[i * 4 + 2];
    }
    ri.Free(pic);
    out[0] = (float)(sum[0] / (n * 255.0));
    out[1] = (float)(sum[1] / (n * 255.0));
    out[2] = (float)(sum[2] / (n * 255.0));
    return qtrue;
}

/*
The colour of a slime: the most colourful of its textures (acid draws an
environment map first), saturated a little and brought to full brightness.
A name that says blue, red... wins over the textures.
*/
static int Lava_SlimeTint(const shader_t* shader, vec4_t tint) {
    static const struct {
        const char* word;
        float rgb[3];
    } named[] = {
        {"blue", {0.15f, 0.45f, 1.0f}}, {"red", {1.0f, 0.12f, 0.08f}}, {"teal", {0.1f, 1.0f, 0.8f}},
        {"purple", {0.6f, 0.15f, 1.0f}}, {"yellow", {1.0f, 0.85f, 0.1f}}, {"orange", {1.0f, 0.45f, 0.05f}},
    };
    float best = -1.0f;
    int i, bestStage = 0;
    qboolean byName = qfalse;

    VectorSet(tint, 0.35f, 1.0f, 0.12f);
    for (i = 0; i < (int)ARRAY_LEN(named); i++) {
        if (strstr(shader->name, named[i].word)) {
            VectorCopy(named[i].rgb, tint);
            byName = qtrue;
            break;
        }
    }

    for (i = 0; i < MAX_SHADER_STAGES && shader->stages[i]; i++) {
        vec3_t c;
        float mx, mn, score;

        if (!Lava_ImageColor(shader->stages[i]->bundle[0].image[0], c))
            continue;
        mx = MAX(c[0], MAX(c[1], c[2]));
        mn = MIN(c[0], MIN(c[1], c[2]));
        if (mx <= 0.01f)
            continue;
        score = (mx - mn) / mx * sqrt(mx);
        if (score > best) {
            best = score;
            bestStage = i;
            if (!byName)
                VectorScale(c, 1.0f / mx, tint);
        }
    }

    if (best >= 0.0f && !byName) {
        float grey = (tint[0] + tint[1] + tint[2]) / 3.0f;
        for (i = 0; i < 3; i++)
            tint[i] = Com_Clamp(0.0f, 1.0f, grey + (tint[i] - grey) * 1.4f);
    }
    return bestStage;
}

// The tcMod scroll of a stage in its unscaled texture coordinates.
static void Lava_StageScroll(const shaderStage_t* stage, vec2_t out) {
    const textureBundle_t* b = &stage->bundle[0];
    float sx = 1.0f, sy = 1.0f;
    int i;

    out[0] = out[1] = 0.0f;
    for (i = 0; i < b->numTexMods; i++) {
        const texModInfo_t* tm = &b->texMods[i];

        if (tm->type == TMOD_SCALE) {
            sx *= tm->scale[0];
            sy *= tm->scale[1];
        } else if (tm->type == TMOD_SCROLL) {
            if (sx != 0.0f)
                out[0] += tm->scroll[0] / sx;
            if (sy != 0.0f)
                out[1] += tm->scroll[1] / sy;
        }
    }
}

static lavaInfo_t* Lava_Info(const shader_t* shader) {
    lavaInfo_t* li;
    const shaderStage_t* stage;

    if (shader->index < 0 || shader->index >= MAX_SHADERS)
        return NULL;
    li = &lava.info[shader->index];
    if (li->shader == shader && li->kind != LAVA_UNKNOWN)
        return li;

    Com_Memset(li, 0, sizeof(*li));
    li->shader = shader;
    li->kind = LAVA_NONE;
    stage = shader->stages[0];

    if (!stage || shader->isSky || (shader->surfaceFlags & SURF_NODRAW) || strstr(shader->name, "caulk"))
        return li;
    if (shader->contentFlags & CONTENTS_LAVA)
        li->kind = LAVA_LAVA;
    else if (shader->contentFlags & CONTENTS_SLIME)
        li->kind = LAVA_SLIME;
    else if ((shader->contentFlags & CONTENTS_WATER) && Q_stristr(shader->name, "slime"))
        li->kind = LAVA_SLIME;  // slime drawn as water (leftbehind, overgrowth...), as cg_ambient.c sees it
    else
        return li;

    Lava_StageScroll(stage, li->scroll);
    li->tint[3] = 1.0f;
    li->image = stage->bundle[0].image[0];
    if (li->kind == LAVA_SLIME) {
        int best = Lava_SlimeTint(shader, li->tint);
        if (shader->stages[best] && shader->stages[best]->bundle[0].image[0])
            li->image = shader->stages[best]->bundle[0].image[0];
        // see through when the original was
        if (stage->stateBits & (GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS))
            li->tint[3] = 0.82f;
    }

    li->stateBits = stage->stateBits & ~(GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS | GLS_ATEST_BITS);
    if (li->tint[3] < 1.0f)
        li->stateBits |= GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA;
    else
        li->stateBits |= GLS_DEPTHMASK_TRUE;

    ri.Printf(PRINT_DEVELOPER, "lava: %s is %s, scroll %.3f %.3f, tint %.2f %.2f %.2f %.2f\n", shader->name,
              li->kind == LAVA_LAVA ? "lava" : "slime", li->scroll[0], li->scroll[1], li->tint[0], li->tint[1], li->tint[2], li->tint[3]);
    return li;
}

/*
=============================================================================
Simulation (r_lava 3)
=============================================================================
*/

static void Lava_DeleteSim(void) {
    int i;

    for (i = 0; i < 2; i++) {
        if (glState.currentFBO == &lava.simFbo[i])
            FBO_Bind(NULL);
        if (lava.simFbo[i].frameBuffer)
            qglDeleteFramebuffers(1, &lava.simFbo[i].frameBuffer);
        if (lava.simTex[i])
            qglDeleteTextures(1, &lava.simTex[i]);
        lava.simFbo[i].frameBuffer = 0;
        lava.simTex[i] = 0;
    }
    if (lava.simVao)
        qglDeleteVertexArrays(1, &lava.simVao);
    lava.simVao = 0;
    Lava_DeleteProgram(&lava.sim);
    lava.simValid = qfalse;
}

static qboolean Lava_InitSim(void) {
    int i;

    if (lava.simTried)
        return !lava.simFailed;
    lava.simTried = qtrue;
    lava.simFailed = qtrue;

    if (!glRefConfig.framebufferObject || !Lava_Link(&lava.sim, "lava_sim", fallbackShader_lava_sim_vp, fallbackShader_lava_sim_fp, qfalse, NULL))
        return qfalse;

    for (i = 0; i < 2; i++) {
        GLenum status;

        qglGenTextures(1, &lava.simTex[i]);
        GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_SIM, GL_TEXTURE_2D, lava.simTex[i]);
        qglTextureParameteriEXT(lava.simTex[i], GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(lava.simTex[i], GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(lava.simTex[i], GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
        qglTextureParameteriEXT(lava.simTex[i], GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
        qglTextureImage2DEXT(lava.simTex[i], GL_TEXTURE_2D, 0, GL_RGBA16F, LAVA_SIM_SIZE, LAVA_SIM_SIZE, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

        Q_strncpyz(lava.simFbo[i].name, i ? "_lavaSim1" : "_lavaSim0", sizeof(lava.simFbo[i].name));
        lava.simFbo[i].index = -1;
        lava.simFbo[i].width = LAVA_SIM_SIZE;
        lava.simFbo[i].height = LAVA_SIM_SIZE;
        qglGenFramebuffers(1, &lava.simFbo[i].frameBuffer);
        qglNamedFramebufferTexture2DEXT(lava.simFbo[i].frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lava.simTex[i], 0);
        status = qglCheckNamedFramebufferStatusEXT(lava.simFbo[i].frameBuffer, GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            ri.Printf(PRINT_WARNING, "lava simulation target incomplete (0x%x): r_lava 3 draws as 2\n", status);
            Lava_DeleteSim();
            return qfalse;
        }
    }
    qglGenVertexArrays(1, &lava.simVao);

    lava.simFailed = qfalse;
    return qtrue;
}

/*
The floating crust's field (CrustFieldTile in lava_common.glsl) baked once
into a texture with mipmaps: thirteen value noises a pixel become one read.
Called while the main pass is drawing; what it changes is put back.  Without
render targets the surface works the field out as before.
*/
static void Lava_BakeCrust(void) {
    FBO_t* oldFbo = glState.currentFBO;
    vao_t* oldVao = glState.currentVao;
    int oldCull = glState.faceCulling;
    lavaProgram_t bake;
    FBO_t fbo;
    GLuint vao = 0;
    GLenum status;

    if (lava.crustTried)
        return;
    lava.crustTried = qtrue;
    if (!glRefConfig.framebufferObject ||
        !Lava_Link(&bake, "lava_crust", fallbackShader_lava_sim_vp, fallbackShader_lava_sim_fp, qfalse, "#define LAVA_BAKE_CRUST\n"))
        return;

    qglGenTextures(1, &lava.crustTex);
    GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_CRUST, GL_TEXTURE_2D, lava.crustTex);
    qglTextureParameteriEXT(lava.crustTex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    qglTextureParameteriEXT(lava.crustTex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(lava.crustTex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    qglTextureParameteriEXT(lava.crustTex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    qglTextureImage2DEXT(lava.crustTex, GL_TEXTURE_2D, 0, GL_R16F, LAVA_CRUST_SIZE, LAVA_CRUST_SIZE, 0, GL_RED, GL_HALF_FLOAT, NULL);

    Com_Memset(&fbo, 0, sizeof(fbo));
    Q_strncpyz(fbo.name, "_lavaCrust", sizeof(fbo.name));
    fbo.index = -1;
    fbo.width = fbo.height = LAVA_CRUST_SIZE;
    qglGenFramebuffers(1, &fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lava.crustTex, 0);
    status = qglCheckNamedFramebufferStatusEXT(fbo.frameBuffer, GL_FRAMEBUFFER);
    if (status == GL_FRAMEBUFFER_COMPLETE) {
        R_BindNullVao();
        qglGenVertexArrays(1, &vao);
        qglBindVertexArray(vao);
        GL_UseProgram(bake.program);
        GL_State(GLS_DEPTHTEST_DISABLE);
        GL_Cull(CT_TWO_SIDED);
        FBO_Bind(&fbo);
        qglViewport(0, 0, LAVA_CRUST_SIZE, LAVA_CRUST_SIZE);
        qglScissor(0, 0, LAVA_CRUST_SIZE, LAVA_CRUST_SIZE);
        qglDrawArrays(GL_TRIANGLES, 0, 3);
        qglBindVertexArray(0);
        qglDeleteVertexArrays(1, &vao);
        FBO_Bind(oldFbo);
        qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        if (oldVao)
            R_BindVao(oldVao);
        GL_Cull(oldCull);
        qglGenerateTextureMipmapEXT(lava.crustTex, GL_TEXTURE_2D);
    } else {
        ri.Printf(PRINT_WARNING, "lava crust target incomplete (0x%x): the crust is worked out per pixel\n", status);
        qglDeleteTextures(1, &lava.crustTex);
        lava.crustTex = 0;
    }
    qglDeleteFramebuffers(1, &fbo.frameBuffer);
    Lava_DeleteProgram(&bake);
}

/*
Brings the state up to the time of the view in fixed steps.  Called while the
main pass is drawing: what it changes (target, viewport, vertex array, cull,
program) is put back.
*/
static void RB_LavaSimulate(void) {
    FBO_t* oldFbo = glState.currentFBO;
    vao_t* oldVao = glState.currentVao;
    int oldCull = glState.faceCulling;
    double now = backEnd.refdef.floatTime;
    float speed = r_lavaSpeed->value;
    int steps = 0;
    qboolean reset = qfalse;
    GLuint64 t0 = 0, t1 = 0;
    GLuint q[2] = {0, 0};

    if (lava.simFrame == tr.frameCount)
        return;
    lava.simFrame = tr.frameCount;

    // a new map, a seek in a demo, a long pause: start over
    if (!lava.simValid || now < lava.simTime - 0.001 || now - lava.simTime > 2.0) {
        reset = qtrue;
        lava.simTime = now;
    } else {
        steps = (int)((now - lava.simTime) * LAVA_SIM_RATE);
        if (steps > LAVA_SIM_MAX_STEPS) {
            lava.simTime = now - LAVA_SIM_MAX_STEPS / LAVA_SIM_RATE;
            steps = LAVA_SIM_MAX_STEPS;
        }
    }
    if (!reset && steps <= 0)
        return;

    if (r_lavaStats->integer && lava.queryCounter) {
        qglGenQueries(2, q);
        lava.queryCounter(q[0], GL_TIMESTAMP);
    }

    R_BindNullVao();
    qglBindVertexArray(lava.simVao);
    GL_UseProgram(lava.sim.program);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    Lava_SetVec4(&lava.sim, LU_TILE, LAVA_SIM_TILE, 1.0f / LAVA_SIM_SIZE, 0.0f, 0.0f);

    if (reset) {
        FBO_Bind(&lava.simFbo[lava.simCurrent]);
        qglViewport(0, 0, LAVA_SIM_SIZE, LAVA_SIM_SIZE);
        qglScissor(0, 0, LAVA_SIM_SIZE, LAVA_SIM_SIZE);
        Lava_SetVec4(&lava.sim, LU_STEP, 0.0f, (float)now, 1.0f, speed);
        qglDrawArrays(GL_TRIANGLES, 0, 3);
        lava.simValid = qtrue;
    }

    while (steps-- > 0) {
        int next = lava.simCurrent ^ 1;

        lava.simTime += 1.0 / LAVA_SIM_RATE;
        GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_SIM, GL_TEXTURE_2D, lava.simTex[lava.simCurrent]);
        FBO_Bind(&lava.simFbo[next]);
        qglViewport(0, 0, LAVA_SIM_SIZE, LAVA_SIM_SIZE);
        qglScissor(0, 0, LAVA_SIM_SIZE, LAVA_SIM_SIZE);
        Lava_SetVec4(&lava.sim, LU_STEP, 1.0f / LAVA_SIM_RATE, (float)lava.simTime, 0.0f, speed);
        qglDrawArrays(GL_TRIANGLES, 0, 3);
        lava.simCurrent = next;
    }

    qglBindVertexArray(0);
    FBO_Bind(oldFbo);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    if (oldVao)
        R_BindVao(oldVao);
    GL_Cull(oldCull);

    if (q[0]) {
        // the simulation is a handful of steps on a small target: wait for it
        lava.queryCounter(q[1], GL_TIMESTAMP);
        lava.getQueryObjectui64v(q[0], GL_QUERY_RESULT, &t0);
        lava.getQueryObjectui64v(q[1], GL_QUERY_RESULT, &t1);
        lava.simMs += (float)((t1 - t0) / 1.0e6);
        qglDeleteQueries(2, q);
    }
}

/*
=============================================================================
GPU time (r_lavaStats)
=============================================================================
*/

static void RB_LavaCollectStats(void) {
    int slot, i;

    if (!r_lavaStats->integer || !lava.queryCounter || !lava.getQueryObjectui64v) {
        return;
    }
    if (!lava.queries[0][0]) {
        qglGenQueries(LAVA_QUERY_FRAMES * LAVA_QUERY_DRAWS * 2, &lava.queries[0][0]);
        lava.statLastPrint = ri.Milliseconds();
    }

    // results of earlier frames that are ready
    for (slot = 0; slot < LAVA_QUERY_FRAMES; slot++) {
        GLint available = 0;
        double ms = 0;

        if (!lava.queryPending[slot] || slot == lava.querySlot)
            continue;
        qglGetQueryObjectiv(lava.queries[slot][lava.queryCount[slot] * 2 - 1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        for (i = 0; i < lava.queryCount[slot]; i++) {
            GLuint64 a = 0, b = 0;
            lava.getQueryObjectui64v(lava.queries[slot][i * 2], GL_QUERY_RESULT, &a);
            lava.getQueryObjectui64v(lava.queries[slot][i * 2 + 1], GL_QUERY_RESULT, &b);
            if (b > a)
                ms += (b - a) / 1.0e6;
        }
        lava.statMs += ms;
        lava.statDraws += lava.queryCount[slot];
        lava.statFrames++;
        lava.queryPending[slot] = qfalse;
        lava.queryCount[slot] = 0;
    }

    if (ri.Milliseconds() - lava.statLastPrint >= 1000) {
        if (lava.statFrames) {
            ri.Printf(PRINT_ALL, "lava: r_lava %d, %.3f ms/frame GPU in %.1f draws/frame (+%.3f ms simulation), %d frames, %dx%d\n",
                      lava.statMode, lava.statMs / lava.statFrames, (float)lava.statDraws / lava.statFrames, lava.simMs / lava.statFrames,
                      lava.statFrames, glConfig.vidWidth, glConfig.vidHeight);
        }
        lava.statMs = 0;
        lava.statDraws = 0;
        lava.statFrames = 0;
        lava.simMs = 0;
        lava.statLastPrint = ri.Milliseconds();
    }
}

static int RB_LavaTimerBegin(void) {
    int slot;

    if (!r_lavaStats->integer || !lava.queryCounter || !lava.getQueryObjectui64v)
        return -1;

    if (lava.queryFrame != tr.frameCount) {
        // a new frame: close the slot of the last one and take the next free one
        if (lava.queryCount[lava.querySlot])
            lava.queryPending[lava.querySlot] = qtrue;
        lava.querySlot = (lava.querySlot + 1) % LAVA_QUERY_FRAMES;
        lava.queryFrame = tr.frameCount;
        RB_LavaCollectStats();
        if (lava.queryPending[lava.querySlot]) {
            // still in flight: drop it
            lava.queryPending[lava.querySlot] = qfalse;
            lava.queryCount[lava.querySlot] = 0;
        }
    }
    slot = lava.querySlot;
    if (lava.queryCount[slot] >= LAVA_QUERY_DRAWS)
        return -1;
    lava.queryCounter(lava.queries[slot][lava.queryCount[slot] * 2], GL_TIMESTAMP);
    return slot;
}

static void RB_LavaTimerEnd(int slot) {
    if (slot < 0)
        return;
    lava.queryCounter(lava.queries[slot][lava.queryCount[slot] * 2 + 1], GL_TIMESTAMP);
    lava.queryCount[slot]++;
}

/*
=============================================================================
Drawing
=============================================================================
*/

/* r_effectsStatus: why the lava surfaces cannot run, NULL when they can (or have not been tried yet) */
const char* R_LavaFailure(void) {
    if (lava.glFailed)
        return lava.failReason[0] ? lava.failReason : "its programs did not build";
    return NULL;
}

int R_LavaMode(void) {
    int mode = r_lava ? r_lava->integer : 0;

    if (mode <= 0 || lava.glFailed)
        return 0;
    if (mode > 3)
        mode = 3;
    return mode;
}

/*
Draws the surface in tess when its shader is lava or slime and r_lava is on,
timing it (and the original stages, with r_lava 0) for r_lavaStats.  Returns
qfalse, having drawn nothing, for every other surface.
*/
qboolean RB_LavaSurface(shaderCommands_t* input, void (*original)(shaderCommands_t*)) {
    const shader_t* shader = input->shader;
    lavaInfo_t* li;
    lavaProgram_t* p;
    int mode, timer;
    float scale, hdr;
    vec4_t deform;
    vec2_t deformInfo;
    qboolean simOn = qfalse;

    if (!(shader->contentFlags & (CONTENTS_LAVA | CONTENTS_SLIME | CONTENTS_WATER)))
        return qfalse;
    if (!r_lava->integer && !r_lavaStats->integer)
        return qfalse;
    // reflections, portals and cube maps keep the original look
    if (tr.renderCubeFbo && glState.currentFBO == tr.renderCubeFbo)
        return qfalse;

    mode = R_LavaMode();
    li = Lava_Info(shader);
    if (!li || li->kind == LAVA_NONE || (li->kind == LAVA_SLIME && !r_lavaSlime->integer))
        mode = 0;
    if (mode && !Lava_InitGL())
        mode = 0;

    if (!mode) {
        if (!r_lavaStats->integer || !li || li->kind == LAVA_NONE || !Lava_InitGL())
            return qfalse;
        lava.statMode = 0;
        timer = RB_LavaTimerBegin();
        original(input);
        RB_LavaTimerEnd(timer);
        return qtrue;
    }
    lava.statMode = mode;

    if (mode >= 3 && li->kind == LAVA_LAVA && Lava_InitSim()) {
        RB_LavaSimulate();
        simOn = lava.simValid;
    }

    if (r_lavaLook->integer >= 2 && li->kind == LAVA_LAVA)
        Lava_BakeCrust();

    timer = RB_LavaTimerBegin();

    p = &lava.surface;
    GL_UseProgram(p->program);
    backEnd.pc.c_glslShaderBinds++;

    if (p->loc[LU_MVP] >= 0)
        qglUniformMatrix4fv(p->loc[LU_MVP], 1, GL_FALSE, glState.modelviewProjection);

    VectorSet4(deform, 0, 0, 0, 0);
    deformInfo[0] = deformInfo[1] = 0.0f;
    if (shader->numDeforms && !ShaderRequiresCPUDeforms(shader) && shader->deforms[0].deformation == DEFORM_WAVE) {
        const deformStage_t* ds = &shader->deforms[0];
        VectorSet4(deform, ds->deformationWave.base, ds->deformationWave.amplitude, ds->deformationWave.phase, ds->deformationWave.frequency);
        deformInfo[0] = ds->deformationSpread;
        deformInfo[1] = 1.0f;
    }
    Lava_SetVec4(p, LU_DEFORM, deform[0], deform[1], deform[2], deform[3]);
    if (p->loc[LU_DEFORMINFO] >= 0)
        qglUniform2f(p->loc[LU_DEFORMINFO], deformInfo[0], deformInfo[1]);
    if (p->loc[LU_TIME] >= 0)
        qglUniform1f(p->loc[LU_TIME], (float)tess.shaderTime);

    scale = r_lavaScale->value;
    if (scale < 8.0f)
        scale = 8.0f;
    hdr = (r_hdr->integer && glRefConfig.textureFloat && glRefConfig.framebufferObject) ? 1.0f : 0.0f;
    Lava_SetVec4(p, LU_PARAMS, (float)mode, li->kind == LAVA_SLIME ? 1.0f : 0.0f, scale, r_lavaGlow->value);
    Lava_SetVec4(p, LU_FLOW, li->scroll[0], li->scroll[1], r_lavaSpeed->value, hdr);
    Lava_SetVec4(p, LU_TINT, li->tint[0], li->tint[1], li->tint[2], li->tint[3]);
    if (p->loc[LU_VIEWORIGIN] >= 0)
        qglUniform3f(p->loc[LU_VIEWORIGIN], backEnd.or.viewOrigin[0], backEnd.or.viewOrigin[1], backEnd.or.viewOrigin[2]);
    Lava_SetVec4(p, LU_SIMINFO, 1.0f / LAVA_SIM_TILE, simOn ? 1.0f : 0.0f, (float)r_lavaLook->integer, lava.crustTex ? 1.0f : 0.0f);
    GL_BindToTMU(li->image ? li->image : tr.whiteImage, TB_DIFFUSEMAP);
    if (lava.crustTex)
        GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_CRUST, GL_TEXTURE_2D, lava.crustTex);
    if (simOn)
        GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_SIM, GL_TEXTURE_2D, lava.simTex[lava.simCurrent]);

    /*
    The depth of the opaque world from the prepass (a copy, so it can be read
    while drawing): how deep the liquid is under each pixel, for the foam and
    the cooler crust along the banks.
    */
    if (tr.hdrDepthImage && tr.hdrDepthFbo && R_DEPTH_PREPASS() && !backEnd.viewParms.isPortal &&
        !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL)) {
        GL_BindMultiTexture(GL_TEXTURE0 + LAVA_TMU_DEPTH, GL_TEXTURE_2D, tr.hdrDepthImage->texnum);
        Lava_SetVec4(p, LU_DEPTHINFO, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
                     1.0f / tr.hdrDepthImage->width, 1.0f / tr.hdrDepthImage->height);
    } else {
        Lava_SetVec4(p, LU_DEPTHINFO, 0.0f, 0.0f, 0.0f, 0.0f);
    }

    GL_State(li->stateBits);
    R_DrawElements(input->numIndexes, input->firstIndex);

    RB_LavaTimerEnd(timer);
    return qtrue;
}

/*
=============================================================================
Init and shutdown
=============================================================================
*/

void R_LavaInit(void) {
    r_lava = ri.Cvar_Get("r_lava", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lava, "Modern lava: 0 the original shaders, 1 crust plates with glowing cracks that flow, coloured by temperature,\n"
                                   "2 also bubbles that grow and burst (with droplets and light from the cgame), 3 also a simulation of the crust of the pools.");
    r_lavaSlime = ri.Cvar_Get("r_lavaSlime", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lavaSlime, "With r_lava on, draw slime and acid the same way, with their own look (glow of their colour, scum, bubbles). 0 keeps them original.");
    r_lavaGlow = ri.Cvar_Get("r_lavaGlow", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lavaGlow, "Brightness of the lava's own light, 0.2 to 4.");
    r_lavaScale = ri.Cvar_Get("r_lavaScale", "44", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lavaScale, "Size of the crust plates, in world units.");
    r_lavaSpeed = ri.Cvar_Get("r_lavaSpeed", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lavaSpeed, "How fast the lava flows and turns over, 0 to 4.");
    r_lavaLook = ri.Cvar_Get("r_lavaLook", "2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lavaLook, "Crust on the lava with r_lava on: 1 none (the original texture, hot and flowing), 2 floes of crust drifting on it, 3 a pool half crusted over.");
    r_lavaStats = ri.Cvar_Get("r_lavaStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_lavaStats, "1: print the GPU time of the lava and slime surfaces once a second (also with r_lava 0, for the original shaders).");

    // shader indices are handed out again by every renderer start
    Com_Memset(lava.info, 0, sizeof(lava.info));
}

void R_LavaShutdown(void) {
    Lava_DeleteSim();
    if (lava.crustTex)
        qglDeleteTextures(1, &lava.crustTex);
    if (lava.glTried)
        Lava_DeleteProgram(&lava.surface);
    if (lava.queries[0][0])
        qglDeleteQueries(LAVA_QUERY_FRAMES * LAVA_QUERY_DRAWS * 2, &lava.queries[0][0]);
    Com_Memset(&lava, 0, sizeof(lava));
}
