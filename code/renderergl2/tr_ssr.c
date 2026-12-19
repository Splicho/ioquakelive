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

// Screen space reflections, modulated by the material (r_ssr).
//
// The renderer is forward, so nothing on screen says what a pixel is made
// of.  Right after the depth prepass a material pass draws the opaque
// surfaces once more into a small G-buffer of its own (normal, roughness,
// F0, and the cube map reflection the main pass will add there).  F0 and
// roughness come from the surface's _s map when it has one, otherwise from
// a guess on the shader's name (metal, polished stone, or nothing).
//
// After the scene is drawn, before tone mapping:
//   1. the frame is copied to half resolution with a mip chain,
//   2. every reflective pixel marches its mirror ray across the screen at
//      half resolution and reads the frame where it lands, at the mip the
//      roughness cone has grown to by then: sharp on polished metal,
//      blurred on varnished stone,
//   3. the result is added at full resolution, weighted by lightall's
//      environment BRDF, and the cube map term the main pass already added
//      is taken out by the same confidence.  Where the ray leaves the screen
//      (or turns back towards the camera) the confidence fades to 0 and the
//      cube map reflection stays: that is the fallback.
// Players and everything else drawn before the post process show up in the
// reflections, lit as they are, dynamic lights included.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_ssr_vp;
extern const char* fallbackShader_ssr_fp;

cvar_t* r_ssr;
cvar_t* r_ssrIntensity;
cvar_t* r_ssrMinRoughness;
cvar_t* r_ssrMaxRoughness;
cvar_t* r_ssrDistance;
cvar_t* r_ssrSteps;
cvar_t* r_ssrThickness;
cvar_t* r_ssrHeuristic;
cvar_t* r_ssrRoughnessBias;
cvar_t* r_ssrRoughnessScale;
cvar_t* r_ssrF0Scale;
cvar_t* r_ssrCubeReplace;
cvar_t* r_ssrDebug;
cvar_t* r_ssrProfile;

typedef void(APIENTRY* ssrDrawBuffers_t)(GLsizei, const GLenum*);
typedef void(APIENTRY* ssrBindFragDataLocation_t)(GLuint, GLuint, const GLchar*);
typedef void(APIENTRY* ssrGetTextureImage_t)(GLuint, GLint, GLenum, GLenum, GLsizei, void*);
typedef void(APIENTRY* ssrGetTextureImageEXT_t)(GLuint, GLenum, GLint, GLenum, GLenum, void*);

enum {
    SSRU_NORMALMAP,
    SSRU_CUBETERM,
    SSRU_SCREENDEPTHMAP,
    SSRU_SCENEMAP,
    SSRU_CURRENT,
    SSRU_DEPTHRECT,
    SSRU_PROJ,
    SSRU_VIEWRIGHT,
    SSRU_VIEWUP,
    SSRU_VIEWFORWARD,
    SSRU_VIEWINFO,
    SSRU_PARAMS,
    SSRU_TEXSIZE,
    SSRU_COUNT
};

static const char* ssrUniformNames[SSRU_COUNT] = {
    "u_NormalMap", "u_CubeTerm", "u_ScreenDepthMap", "u_SceneMap", "u_Current",
    "u_DepthRect", "u_Proj", "u_ViewRight", "u_ViewUp", "u_ViewForward",
    "u_ViewInfo", "u_Params", "u_TexSize"};

// texture units: 7 and up are private to the effects that use them
enum {
    SSRTMU_DEPTH = 7,
    SSRTMU_NORMAL,
    SSRTMU_CUBE,
    SSRTMU_SCENE,
    SSRTMU_CURRENT
};

typedef struct {
    GLuint program;
    GLint loc[SSRU_COUNT];
} ssrProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} ssrTarget_t;

#define SSR_MAX_LOD 6
#define SSR_QUERIES 4
#define SSR_SAMPLES 256

static struct {
    qboolean procsTried, procsOk;
    ssrDrawBuffers_t drawBuffers;
    ssrBindFragDataLocation_t bindFragDataLocation;
    ssrGetTextureImage_t getTextureImage;
    ssrGetTextureImageEXT_t getTextureImageEXT;

    qboolean glTried, glFailed, targetsFailed;
    ssrProgram_t trace, composite;
    GLuint vao;

    // full resolution material targets, tested against the prepass depth
    GLuint normalTex, cubeTex;
    FBO_t gbufFbo;
    int width, height;

    // half resolution: the frame with mips, and the traced reflections
    ssrTarget_t scene, traced;
    int halfWidth, halfHeight, sceneLevels;

    qboolean gbufferValid;
    int frame;

    // per shader: the mean roughness of its _s map, and the name heuristic
    const shader_t* cacheShader[MAX_SHADERS];
    float specRoughness[MAX_SHADERS];
    float guessF0[MAX_SHADERS], guessRoughness[MAX_SHADERS];

    // GPU timer
    GLuint queries[SSR_QUERIES][2];
    qboolean queryPending[SSR_QUERIES];
    qboolean timing;
    int queryIndex;
    float samples[SSR_SAMPLES], materialSamples[SSR_SAMPLES];
    int numSamples;
} ssr;

void R_SsrInit(void) {
    r_ssr = ri.Cvar_Get("r_ssr", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssr, "Screen space reflections, modulated by the material: polished metal sharp, varnished or wet stone blurred, matte nothing.\nPlayers and lights on screen reflect; off screen the cube map reflection (r_cubeMapping) stays.\nThe material comes from the _s maps (r_specularMapping 1), else from a guess on the shader name.");

    r_ssrIntensity = ri.Cvar_Get("r_ssrIntensity", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrIntensity, "Strength of the screen space reflections, 0 to 2. 1 is lightall's own environment BRDF.");

    r_ssrMinRoughness = ri.Cvar_Get("r_ssrMinRoughness", "0.15", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrMinRoughness, "Least roughness a reflection is blurred by, 0 to 1. Keeps glossy surfaces from turning into mirrors (the plastic look).");

    r_ssrMaxRoughness = ri.Cvar_Get("r_ssrMaxRoughness", "0.6", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrMaxRoughness, "Roughness where screen space reflections fade out, 0.1 to 1. Rougher surfaces keep only the cube map.");

    r_ssrDistance = ri.Cvar_Get("r_ssrDistance", "1536", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrDistance, "Longest reflected ray, in world units. Reflections fade out towards it.");

    r_ssrSteps = ri.Cvar_Get("r_ssrSteps", "24", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrSteps, "Steps along each reflected ray, 8 to 64, before 5 refining ones.");

    r_ssrThickness = ri.Cvar_Get("r_ssrThickness", "24", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrThickness, "How thick things on screen are taken to be, in world units, when a ray passes behind them.");

    r_ssrHeuristic = ri.Cvar_Get("r_ssrHeuristic", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrHeuristic, "Guess the material of world surfaces without an _s map from the shader name (metal, steel, grate, marble, tile...). 0 reflects only what has an _s map.");

    r_ssrRoughnessBias = ri.Cvar_Get("r_ssrRoughnessBias", "0.5", CVAR_ARCHIVE);
    r_ssrRoughnessScale = ri.Cvar_Get("r_ssrRoughnessScale", "2.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrRoughnessBias, "The reflections read the roughness of an _s map as (roughness - r_ssrRoughnessBias) * r_ssrRoughnessScale.\nThe HD _s maps are tuned for highlights: metal sits near 0.6, gothic stone near 0.8. 0 and 1 read them as they are.");
    ri.Cvar_SetDescription(r_ssrRoughnessScale, "See r_ssrRoughnessBias.");

    r_ssrF0Scale = ri.Cvar_Get("r_ssrF0Scale", "3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrF0Scale, "How strongly surfaces reflect head on, as a multiple of their F0 (the _s maps, or the name guess), 0 to 10.\nThe HD _s maps keep metal near 0.1 for the highlights; 3 lets an enemy show in a metal floor without a mirror.");

    r_ssrCubeReplace = ri.Cvar_Get("r_ssrCubeReplace", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_ssrCubeReplace, "Where a reflected ray finds something on screen, take out the cube map reflection the main pass put there, 0 to 1. 0 adds the two.");

    r_ssrDebug = ri.Cvar_Get("r_ssrDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_ssrDebug, "1 shows the reflections alone, 2 the material: red F0, green smoothness, blue where a ray hit.\n3 lists once the shaders the material pass draws, with their F0 and roughness.");

    r_ssrProfile = ri.Cvar_Get("r_ssrProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_ssrProfile, "Measure the GPU time of the screen space reflections (material pass included) and print it every N frames.");

    Com_Memset(&ssr, 0, sizeof(ssr));
}

static qboolean SSR_LoadProcs(void) {
    if (ssr.procsTried)
        return ssr.procsOk;
    ssr.procsTried = qtrue;

    ssr.drawBuffers = (ssrDrawBuffers_t)SDL_GL_GetProcAddress("glDrawBuffers");
    ssr.bindFragDataLocation = (ssrBindFragDataLocation_t)SDL_GL_GetProcAddress("glBindFragDataLocation");
    ssr.procsOk = ssr.drawBuffers && ssr.bindFragDataLocation;
    // optional: lets the material pass skip matte surfaces that have an _s map
    if (QGL_VERSION_ATLEAST(4, 5))
        ssr.getTextureImage = (ssrGetTextureImage_t)SDL_GL_GetProcAddress("glGetTextureImage");
    if (!ssr.getTextureImage && SDL_GL_ExtensionSupported("GL_EXT_direct_state_access"))
        ssr.getTextureImageEXT = (ssrGetTextureImageEXT_t)SDL_GL_GetProcAddress("glGetTextureImageEXT");
    return ssr.procsOk;
}

/*
Whether this GL can do it at all: GLSL 1.50, framebuffer objects and multiple
render targets.  The material programs are only built when it can.
*/
/* r_effectsStatus: why the reflections cannot run, NULL when they can (or have not been tried yet) */
const char* R_SsrFailure(void) {
    if (ssr.glFailed)
        return "its programs did not build (needs OpenGL 3.2, GLSL 1.50)";
    if (ssr.targetsFailed)
        return "its render targets could not be made";
    return NULL;
}

qboolean R_SsrSupported(void) {
    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2))
        return qfalse;
    if (glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 50))
        return qfalse;
    return SSR_LoadProcs();
}

/*
The material programs write two targets: pin each output to its buffer and
link again (the bindings only take effect at link time).
*/
qboolean R_SsrBindOutputs(GLuint program) {
    GLint status = 0;

    if (!SSR_LoadProcs())
        return qfalse;

    ssr.bindFragDataLocation(program, 0, "out_Color");
    ssr.bindFragDataLocation(program, 1, "out_Cube");
    qglLinkProgram(program);
    qglGetProgramiv(program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "ssr material program failed to link:\n%s\n", log);
        ssr.glFailed = qtrue;
        return qfalse;
    }
    return qtrue;
}

/*
What a world surface without an _s map is made of, from its shader name.
Only clear cases reflect; everything else is matte.  The roughness here is
the one the reflections use (no remap), F0 is in the range of the HD _s
maps, which keep metal near 0.1 so it never turns into chrome.
*/
typedef struct {
    const char* word;
    float f0, roughness;
} ssrGuess_t;

static const char* ssrNever[] = {
    "sky", "liquid", "water", "lava", "slime", "fog", "sfx/", "flare", "light", "skin",
    "models/", "gfx/", "rust", "dirt", "sand", "grass", "wood", "brick", "concrete"};

static const ssrGuess_t ssrGuesses[] = {
    {"chrome", 0.2f, 0.15f},
    {"steel", 0.15f, 0.25f},
    {"metal", 0.12f, 0.3f},
    {"pipe", 0.12f, 0.3f},
    {"plate", 0.12f, 0.3f},
    {"copper", 0.12f, 0.3f},
    {"pewter", 0.12f, 0.3f},
    {"diamond", 0.1f, 0.35f}, // diamond plate floors
    {"rivet", 0.1f, 0.35f},
    {"girder", 0.1f, 0.4f},
    {"base_trim", 0.1f, 0.35f},
    {"tech", 0.1f, 0.4f},
    {"grate", 0.08f, 0.45f},
    {"marble", 0.04f, 0.3f},
    {"polish", 0.04f, 0.3f},
    {"tile", 0.04f, 0.4f},
    {"wet", 0.04f, 0.3f}};

static void SSR_Guess(const shader_t* shader, float* f0, float* roughness) {
    char name[MAX_QPATH];
    int i;

    *f0 = 0.0f;
    *roughness = 1.0f;

    Q_strncpyz(name, shader->name, sizeof(name));
    Q_strlwr(name);

    for (i = 0; i < ARRAY_LEN(ssrNever); i++) {
        if (strstr(name, ssrNever[i]))
            return;
    }
    for (i = 0; i < ARRAY_LEN(ssrGuesses); i++) {
        if (strstr(name, ssrGuesses[i].word)) {
            *f0 = ssrGuesses[i].f0;
            *roughness = ssrGuesses[i].roughness;
            return;
        }
    }
}

static float SSR_GlossToRoughness(float gloss) {
    switch (r_glossType->integer) {
        case 0:
        default:
            return exp2f(-3.0f * gloss);
        case 1:
            return 1.0f - gloss;
        case 2:
            return gloss;
        case 3:
            return powf(2.0f / (8190.0f * gloss + 2.0f), 0.25f);
    }
}

/*
The mean roughness of an _s map, from its smallest mip (read back once per
shader).  0 when it cannot be read: then the surface is drawn anyway.
*/
static float SSR_SpecularRoughness(const shaderStage_t* stage) {
    const image_t* image = stage->bundle[TB_SPECULARMAP].image[0];
    byte texel[4 * 4];
    int level = 0, w, h;

    if (!ssr.getTextureImage && !ssr.getTextureImageEXT)
        return 0.0f;

    w = image->uploadWidth;
    h = image->uploadHeight;
    if (image->flags & IMGFLAG_MIPMAP) {
        while (w > 1 || h > 1) {
            w = MAX(1, w >> 1);
            h = MAX(1, h >> 1);
            level++;
        }
    }
    if (w * h > 4)
        return 0.0f;

    if (ssr.getTextureImage)
        ssr.getTextureImage(image->texnum, level, GL_RGBA, GL_UNSIGNED_BYTE, sizeof(texel), texel);
    else
        ssr.getTextureImageEXT(image->texnum, GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, texel);

    return SSR_GlossToRoughness(texel[3] / 255.0f * stage->specularScale[3]);
}

/*
Whether lightall lights this stage with its full path, the one that reads
_s maps and adds the cube map reflection.
*/
qboolean R_SsrStageLit(const shaderStage_t* stage) {
    return stage->glslShaderGroup == tr.lightallShader && (stage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) &&
           (r_normalMapping->integer || r_specularMapping->integer);
}

/*
For the material pass: whether this stage may reflect at all (if not, it is
not drawn), and its parameters.  z 0: x F0 and y roughness guessed from the
shader name.  z 1: the _s map decides, x and y remap its roughness as
(r - x) * y.  w scales F0.
*/
qboolean R_SsrMaterialParams(const shader_t* shader, const shaderStage_t* stage, qboolean world, qboolean lit, vec4_t out) {
    float bias = r_ssrRoughnessBias->value;
    float scale = MAX(0.0f, r_ssrRoughnessScale->value);
    float maxRoughness = Com_Clamp(0.1f, 1.0f, r_ssrMaxRoughness->value);
    float f0Scale = Com_Clamp(0.0f, 10.0f, r_ssrF0Scale->value);
    int index;

    VectorSet4(out, 0.0f, 1.0f, 0.0f, 0.0f);

    // players, weapons and items have no say: they are reflected, they do not reflect
    if (!world || !shader)
        return qfalse;

    index = shader->index;
    if (index < 0 || index >= MAX_SHADERS)
        return qfalse;

    if (ssr.cacheShader[index] != shader) {
        ssr.cacheShader[index] = shader;
        ssr.specRoughness[index] = (lit && stage->bundle[TB_SPECULARMAP].image[0]) ? SSR_SpecularRoughness(stage) : 1.0f;
        SSR_Guess(shader, &ssr.guessF0[index], &ssr.guessRoughness[index]);
    }

    if (lit && stage->bundle[TB_SPECULARMAP].image[0]) {
        VectorSet4(out, bias, scale, 1.0f, f0Scale);
        // its texels spread around the mean: keep a margin
        if ((ssr.specRoughness[index] - bias) * scale < maxRoughness + 0.1f)
            return qtrue;
    } else if (r_ssrHeuristic->integer && ssr.guessF0[index] > 0.0f) {
        out[0] = ssr.guessF0[index];
        out[1] = ssr.guessRoughness[index];
        out[3] = f0Scale;
        if (ssr.guessRoughness[index] < maxRoughness)
            return qtrue;
    }

    // FX-42: with wet surfaces on screen (r_wetness) any opaque surface of
    // the world may reflect where it is wet.  x -1 marks it: no reflection
    // of its own, only where the wetness mask says (ssrgbuffer_fp discards
    // the rest); its _s map still gives the cube map term lightall adds.
    if (R_WetnessActive() && shader->sort == SS_OPAQUE) {
        VectorSet4(out, -1.0f, 1.0f, (lit && stage->bundle[TB_SPECULARMAP].image[0]) ? 1.0f : 0.0f, f0Scale);
        return qtrue;
    }
    return qfalse;
}

shaderProgram_t* RB_SsrMaterialProgram(void) {
    shaderProgram_t* sp = &tr.ssrGbufferShader[SSRDEF_STATIC];

    if (glState.vertexAnimation && tr.ssrGbufferShader[SSRDEF_VERTEX_ANIMATION].program)
        sp = &tr.ssrGbufferShader[SSRDEF_VERTEX_ANIMATION];
    else if (glState.boneAnimation && tr.ssrGbufferShader[SSRDEF_BONE_ANIMATION].program)
        sp = &tr.ssrGbufferShader[SSRDEF_BONE_ANIMATION];

    return sp;
}

static GLuint SSR_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "ssr shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean SSR_Link(ssrProgram_t* p, const char* name, const char* defines) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", defines);

    vs = SSR_Compile(GL_VERTEX_SHADER, header, fallbackShader_ssr_vp, name);
    if (!vs)
        return qfalse;
    fs = SSR_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_ssr_fp, name);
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
        ri.Printf(PRINT_WARNING, "ssr program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < SSRU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, ssrUniformNames[i]);

    // samplers keep fixed units for the life of the program
    GL_UseProgram(p->program);
    if (p->loc[SSRU_NORMALMAP] >= 0)
        qglUniform1i(p->loc[SSRU_NORMALMAP], SSRTMU_NORMAL);
    if (p->loc[SSRU_CUBETERM] >= 0)
        qglUniform1i(p->loc[SSRU_CUBETERM], SSRTMU_CUBE);
    if (p->loc[SSRU_SCREENDEPTHMAP] >= 0)
        qglUniform1i(p->loc[SSRU_SCREENDEPTHMAP], SSRTMU_DEPTH);
    if (p->loc[SSRU_SCENEMAP] >= 0)
        qglUniform1i(p->loc[SSRU_SCENEMAP], SSRTMU_SCENE);
    if (p->loc[SSRU_CURRENT] >= 0)
        qglUniform1i(p->loc[SSRU_CURRENT], SSRTMU_CURRENT);

    return qtrue;
}

static void SSR_DeleteProgram(ssrProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void SSR_SetVec4(const ssrProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void SSR_SetVec3(const ssrProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void SSR_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static qboolean SSR_InitGL(void) {
    if (ssr.glTried)
        return !ssr.glFailed;
    ssr.glTried = qtrue;

    if (ssr.glFailed || !R_SsrSupported() || !tr.ssrGbufferShader[SSRDEF_STATIC].program ||
        !SSR_Link(&ssr.trace, "ssr_trace", "#define PASS_TRACE\n") ||
        !SSR_Link(&ssr.composite, "ssr_composite", "#define PASS_COMPOSITE\n")) {
        ssr.glFailed = qtrue;
        ri.Printf(PRINT_WARNING, "screen space reflections unavailable: they need OpenGL 3.2 and multiple render targets\n");
        return qfalse;
    }

    qglGenVertexArrays(1, &ssr.vao);
    return qtrue;
}

static GLuint SSR_NewTexture(GLint filter) {
    GLuint tex;

    qglGenTextures(1, &tex);
    SSR_Bind(SSRTMU_CURRENT, tex);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter == GL_NEAREST ? GL_NEAREST : GL_LINEAR);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return tex;
}

static void SSR_DeleteTarget(ssrTarget_t* t) {
    if (glState.currentFBO == &t->fbo)
        FBO_Bind(NULL);
    if (t->fbo.frameBuffer)
        qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
    if (t->tex)
        qglDeleteTextures(1, &t->tex);
    Com_Memset(t, 0, sizeof(*t));
}

static void SSR_DeleteTargets(void) {
    if (glState.currentFBO == &ssr.gbufFbo)
        FBO_Bind(NULL);
    if (ssr.gbufFbo.frameBuffer)
        qglDeleteFramebuffers(1, &ssr.gbufFbo.frameBuffer);
    if (ssr.normalTex)
        qglDeleteTextures(1, &ssr.normalTex);
    if (ssr.cubeTex)
        qglDeleteTextures(1, &ssr.cubeTex);
    Com_Memset(&ssr.gbufFbo, 0, sizeof(ssr.gbufFbo));
    ssr.normalTex = ssr.cubeTex = 0;

    SSR_DeleteTarget(&ssr.scene);
    SSR_DeleteTarget(&ssr.traced);

    ssr.width = ssr.height = 0;
    ssr.gbufferValid = qfalse;
}

static qboolean SSR_InitFbo(FBO_t* fbo, const char* name, int w, int h) {
    Q_strncpyz(fbo->name, name, sizeof(fbo->name));
    fbo->index = -1;
    fbo->width = w;
    fbo->height = h;
    qglGenFramebuffers(1, &fbo->frameBuffer);
    return fbo->frameBuffer != 0;
}

static qboolean SSR_Complete(const FBO_t* fbo) {
    GLenum status = qglCheckNamedFramebufferStatusEXT(fbo->frameBuffer, GL_FRAMEBUFFER);

    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "ssr target %s incomplete (0x%x): screen space reflections off\n", fbo->name, status);
        return qfalse;
    }
    return qtrue;
}

static qboolean SSR_EnsureTargets(void) {
    static const GLenum two[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1};
    int w, h, hw, hh, level;

    if (!tr.renderDepthImage)
        return qfalse;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;

    if (ssr.normalTex && ssr.width == w && ssr.height == h)
        return qtrue;
    if (ssr.targetsFailed)
        return qfalse;

    SSR_DeleteTargets();

    hw = MAX(1, (w + 1) / 2);
    hh = MAX(1, (h + 1) / 2);

    // material targets
    ssr.normalTex = SSR_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(ssr.normalTex, GL_TEXTURE_2D, 0, GL_RGB10_A2, w, h, 0, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, NULL);
    ssr.cubeTex = SSR_NewTexture(GL_NEAREST);
    qglTextureImage2DEXT(ssr.cubeTex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

    SSR_InitFbo(&ssr.gbufFbo, "_ssrMaterial", w, h);
    qglNamedFramebufferTexture2DEXT(ssr.gbufFbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ssr.normalTex, 0);
    qglNamedFramebufferTexture2DEXT(ssr.gbufFbo.frameBuffer, GL_COLOR_ATTACHMENT0 + 1, GL_TEXTURE_2D, ssr.cubeTex, 0);
    // the resolved prepass depth (with multisampling), else the scene's own:
    // only tested, never written
    qglNamedFramebufferTexture2DEXT(ssr.gbufFbo.frameBuffer, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tr.renderDepthImage->texnum, 0);
    FBO_Bind(&ssr.gbufFbo);
    ssr.drawBuffers(2, two);
    if (!SSR_Complete(&ssr.gbufFbo))
        goto fail;

    // the frame at half resolution, with a few mips for the rough reflections
    ssr.sceneLevels = 1;
    while (ssr.sceneLevels <= SSR_MAX_LOD && (hw >> ssr.sceneLevels) > 0 && (hh >> ssr.sceneLevels) > 0)
        ssr.sceneLevels++;
    ssr.scene.tex = SSR_NewTexture(GL_LINEAR_MIPMAP_LINEAR);
    qglTextureParameteriEXT(ssr.scene.tex, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, ssr.sceneLevels - 1);
    for (level = 0; level < ssr.sceneLevels; level++)
        qglTextureImage2DEXT(ssr.scene.tex, GL_TEXTURE_2D, level, GL_RGBA16F, MAX(1, hw >> level), MAX(1, hh >> level), 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    SSR_InitFbo(&ssr.scene.fbo, "_ssrScene", hw, hh);
    qglNamedFramebufferTexture2DEXT(ssr.scene.fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ssr.scene.tex, 0);
    if (!SSR_Complete(&ssr.scene.fbo))
        goto fail;

    ssr.traced.tex = SSR_NewTexture(GL_LINEAR);
    qglTextureImage2DEXT(ssr.traced.tex, GL_TEXTURE_2D, 0, GL_RGBA16F, hw, hh, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    SSR_InitFbo(&ssr.traced.fbo, "_ssrTraced", hw, hh);
    qglNamedFramebufferTexture2DEXT(ssr.traced.fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, ssr.traced.tex, 0);
    if (!SSR_Complete(&ssr.traced.fbo))
        goto fail;

    ssr.width = w;
    ssr.height = h;
    ssr.halfWidth = hw;
    ssr.halfHeight = hh;
    return qtrue;

fail:
    SSR_DeleteTargets();
    ssr.targetsFailed = qtrue;
    return qfalse;
}

void R_SsrShutdown(void) {
    SSR_DeleteTargets();

    if (ssr.glTried) {
        SSR_DeleteProgram(&ssr.trace);
        SSR_DeleteProgram(&ssr.composite);
        if (ssr.vao)
            qglDeleteVertexArrays(1, &ssr.vao);
    }
    if (ssr.queries[0][0])
        qglDeleteQueries(SSR_QUERIES * 2, &ssr.queries[0][0]);

    Com_Memset(&ssr, 0, sizeof(ssr));
}

static int SSR_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

/*
GPU time of a frame: one query around the material pass and one around the
post process, summed (the main pass runs between the two).
*/
static void SSR_TimerCollect(void) {
    int i;

    for (i = 0; i < SSR_QUERIES; i++) {
        GLint available0 = 0, available1 = 0;
        GLuint elapsed0, elapsed1;

        if (!ssr.queryPending[i])
            continue;
        qglGetQueryObjectiv(ssr.queries[i][0], GL_QUERY_RESULT_AVAILABLE, &available0);
        qglGetQueryObjectiv(ssr.queries[i][1], GL_QUERY_RESULT_AVAILABLE, &available1);
        if (!available0 || !available1)
            continue;
        qglGetQueryObjectuiv(ssr.queries[i][0], GL_QUERY_RESULT, &elapsed0);
        qglGetQueryObjectuiv(ssr.queries[i][1], GL_QUERY_RESULT, &elapsed1);
        ssr.queryPending[i] = qfalse;
        if (ssr.numSamples < SSR_SAMPLES) {
            ssr.samples[ssr.numSamples] = (elapsed0 + elapsed1) / 1.0e6f;
            ssr.materialSamples[ssr.numSamples] = elapsed0 / 1.0e6f;
            ssr.numSamples++;
        }
    }

    if (ssr.numSamples >= MIN(r_ssrProfile->integer, SSR_SAMPLES)) {
        qsort(ssr.samples, ssr.numSamples, sizeof(ssr.samples[0]), SSR_CompareFloats);
        qsort(ssr.materialSamples, ssr.numSamples, sizeof(ssr.materialSamples[0]), SSR_CompareFloats);
        ri.Printf(PRINT_ALL, "ssr: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (material pass %.3f ms median; %dx%d, %d steps)\n",
                  ssr.samples[0], ssr.samples[ssr.numSamples / 2], ssr.samples[ssr.numSamples - 1], ssr.numSamples,
                  ssr.materialSamples[ssr.numSamples / 2],
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight, r_ssrSteps->integer);
        ssr.numSamples = 0;
    }
}

static void SSR_TimerBegin(int phase) {
    if (phase == 0) {
        ssr.timing = qfalse;
        if (!r_ssrProfile->integer)
            return;
        if (!ssr.queries[0][0])
            qglGenQueries(SSR_QUERIES * 2, &ssr.queries[0][0]);
        SSR_TimerCollect();
        if (ssr.queryPending[ssr.queryIndex])
            return; // every query still in flight: skip timing this frame
        ssr.timing = qtrue;
    } else if (!ssr.timing) {
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, ssr.queries[ssr.queryIndex][phase]);
}

static void SSR_TimerEnd(int phase) {
    if (!ssr.timing)
        return;
    qglEndQuery(GL_TIME_ELAPSED);
    if (phase == 1) {
        ssr.queryPending[ssr.queryIndex] = qtrue;
        ssr.queryIndex = (ssr.queryIndex + 1) % SSR_QUERIES;
        ssr.timing = qfalse;
    }
}

/*
Called inside the depth prepass of a view, with the depth prepass done and
resolved into tr.renderDepthImage.
Only the main view of the frame gets a material pass: the one drawn into
the render FBO, not a portal, a mirror or a cube map face.
*/
void RB_SsrMaterialPass(drawSurf_t* drawSurfs, int numDrawSurfs, FBO_t* viewFbo) {
    static drawSurf_t reflective[MAX_DRAWSURFS];
    const shader_t* lastListed = NULL;
    int i, numReflective = 0;

    if (!r_ssr->integer || viewFbo != tr.renderFbo || !tr.renderFbo || backEnd.viewParms.isPortal)
        return;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL))
        return;
    if (!SSR_InitGL() || !SSR_EnsureTargets())
        return;

    // only the opaque world surfaces that may reflect: walking the whole list
    // again costs about as much as the depth prepass itself
    for (i = 0; i < numDrawSurfs && numReflective < MAX_DRAWSURFS; i++) {
        shader_t* shader;
        int entityNum, fogNum, dlighted, pshadowed;
        vec4_t params;

        R_DecomposeSort(drawSurfs[i].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (entityNum != REFENTITYNUM_WORLD || !shader || shader->sort != SS_OPAQUE || !shader->stages[0])
            continue;
        if (!R_SsrMaterialParams(shader, shader->stages[0], qtrue, R_SsrStageLit(shader->stages[0]), params))
            continue;
        reflective[numReflective++] = drawSurfs[i];

        // the list is sorted by shader: one line per run
        if (r_ssrDebug->integer == 3 && shader != lastListed) {
            const shaderStage_t* stage = shader->stages[0];
            lastListed = shader;
            if (params[2] > 0.5f)
                ri.Printf(PRINT_ALL, "ssr: %s  _s map, mean roughness %.2f -> %.2f\n", shader->name, ssr.specRoughness[shader->index],
                          (ssr.specRoughness[shader->index] - params[0]) * params[1]);
            else
                ri.Printf(PRINT_ALL, "ssr: %s  guessed F0 %.2f roughness %.2f%s\n", shader->name, params[0], params[1],
                          stage->bundle[TB_SPECULARMAP].image[0] ? "" : " (no _s map)");
        }
    }
    if (r_ssrDebug->integer == 3) {
        ri.Printf(PRINT_ALL, "ssr: %d of %d surfaces in the material pass\n", numReflective, numDrawSurfs);
        ri.Cvar_Set("r_ssrDebug", "0");
    }

    // nothing on screen can reflect: no reflection pass this frame either
    if (!numReflective)
        return;

    SSR_TimerBegin(0);

    FBO_Bind(&ssr.gbufFbo);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);

    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    backEnd.depthFill = qtrue;
    backEnd.ssrFill = qtrue;
    RB_RenderDrawSurfList(reflective, numReflective);
    backEnd.ssrFill = qfalse;
    backEnd.depthFill = qfalse;
    qglDisable(GL_POLYGON_OFFSET_FILL);

    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);

    SSR_TimerEnd(0);
    ssr.gbufferValid = qtrue;
}

static void SSR_Draw(FBO_t* fbo, const ivec4_t box, int state) {
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(state);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(ssr.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

void RB_Ssr(FBO_t* fbo, ivec4_t box) {
    ivec4_t small;
    vec4_t depthRect;
    vec3_t right, up;
    float tanX, tanY, zFar;
    int debug;
    ssrProgram_t* p;

    if (!ssr.gbufferValid)
        return;
    ssr.gbufferValid = qfalse;

    if (!r_ssr->integer || !fbo || ssr.glFailed || !ssr.normalTex || box[2] <= 0 || box[3] <= 0) {
        ssr.timing = qfalse;
        return;
    }

    SSR_TimerBegin(1);

    ssr.frame++;
    debug = r_ssrDebug->integer == 1 || r_ssrDebug->integer == 2 ? r_ssrDebug->integer : 0;

    small[0] = box[0] / 2;
    small[1] = box[1] / 2;
    small[2] = MAX(1, box[2] / 2);
    small[3] = MAX(1, box[3] / 2);

    depthRect[0] = box[0] / (float)ssr.width;
    depthRect[1] = box[1] / (float)ssr.height;
    depthRect[2] = box[2] / (float)ssr.width;
    depthRect[3] = box[3] / (float)ssr.height;

    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    VectorCopy(backEnd.viewParms.or.axis[2], up);
    zFar = backEnd.viewParms.zFar;

    /* 1: the frame at half resolution, and its mips */
    FBO_FastBlit(fbo, NULL, &ssr.scene.fbo, NULL, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    qglGenerateTextureMipmapEXT(ssr.scene.tex, GL_TEXTURE_2D);

    SSR_Bind(SSRTMU_DEPTH, tr.renderDepthImage->texnum);
    SSR_Bind(SSRTMU_NORMAL, ssr.normalTex);
    SSR_Bind(SSRTMU_CUBE, ssr.cubeTex);
    SSR_Bind(SSRTMU_SCENE, ssr.scene.tex);

    /* 2: march the mirror rays at half resolution */
    p = &ssr.trace;
    GL_UseProgram(p->program);
    SSR_SetVec4(p, SSRU_DEPTHRECT, depthRect[0], depthRect[1], depthRect[2], depthRect[3]);
    SSR_SetVec4(p, SSRU_PROJ, tanX, tanY, r_znear->value, MAX(64.0f, r_ssrDistance->value));
    SSR_SetVec3(p, SSRU_VIEWRIGHT, right);
    SSR_SetVec3(p, SSRU_VIEWUP, up);
    SSR_SetVec3(p, SSRU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    SSR_SetVec4(p, SSRU_VIEWINFO, zFar / r_znear->value, zFar, (float)(ssr.frame & 63), (float)(ssr.sceneLevels - 1));
    SSR_SetVec4(p, SSRU_PARAMS, Com_Clamp(8, 64, r_ssrSteps->integer), MAX(1.0f, r_ssrThickness->value),
                Com_Clamp(0.1f, 1.0f, r_ssrMaxRoughness->value), Com_Clamp(0.0f, 1.0f, r_ssrMinRoughness->value));
    SSR_SetVec4(p, SSRU_TEXSIZE, (float)ssr.halfWidth, (float)ssr.halfHeight, 0.0f, 0.0f);
    SSR_Draw(&ssr.traced.fbo, small, GLS_DEPTHTEST_DISABLE);

    /* 3: add them to the scene, swapping out the cube map term */
    SSR_Bind(SSRTMU_CURRENT, ssr.traced.tex);
    p = &ssr.composite;
    GL_UseProgram(p->program);
    SSR_SetVec4(p, SSRU_DEPTHRECT, depthRect[0], depthRect[1], depthRect[2], depthRect[3]);
    SSR_SetVec4(p, SSRU_PROJ, tanX, tanY, r_znear->value, 0.0f);
    SSR_SetVec3(p, SSRU_VIEWRIGHT, right);
    SSR_SetVec3(p, SSRU_VIEWUP, up);
    SSR_SetVec3(p, SSRU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    SSR_SetVec4(p, SSRU_PARAMS, Com_Clamp(0.0f, 2.0f, r_ssrIntensity->value), Com_Clamp(0.0f, 1.0f, r_ssrCubeReplace->value),
                Com_Clamp(0.0f, 1.0f, r_ssrMinRoughness->value), (float)debug);

    // the scene's alpha is what screen capture reads: leave it alone
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    SSR_Draw(fbo, box, debug ? GLS_DEPTHTEST_DISABLE : (GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE));
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    SSR_TimerEnd(1);

    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
}
