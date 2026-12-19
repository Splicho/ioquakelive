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

// Screen space contact shadows (r_contactShadows, FX-38).
//
// The small shadows the light maps cannot have: under a player's feet, a
// leg on the step it stands on, an arm on the body.  Right after the depth
// prepass of the main view (where the ambient occlusion runs too), each
// pixel marches a short way toward the main light through the depth buffer
// (glsl/contactshadow_fp.glsl; at half resolution by default), then a depth
// aware filter brings it to full resolution and smooths the step jitter.
// The prepass is split (world, then models) so the march knows what is a
// model: the world casts only on models, models on everything.  The result, a visibility per pixel, is read by the main pass
// on CS_TMU and scales only the direct share of the light:
//
//   - lightall: the directed light of the light grid (models), the directed
//     share of the lightmap, and the r_sunlightMode sun.  Where the sun's
//     shadow maps run (r_sunShadows), the contact shadow joins their screen
//     mask as min(): a pixel already in the sun's shadow gets nothing more.
//   - with r_ao, the direct share takes min(occlusion, contact), never the
//     product; the ambient share keeps the occlusion alone.
//   - generic (r_vertexLight, lightmap stages): the same split, the light
//     taken as 3/4 direct as lightall does.
//   - r_playerShadows: a projected shadow adds only the darkness the
//     contact shadow has not already given (max of the two, not product).
//
// The light: the map's sun where it has one and the viewer stands in it
// (the light grid at the eye points at the sun, the test tr_bsp.c uses for
// its sunlit grid); otherwise the dominant direction of the light grid at
// the eye.  The strength follows how directional the light there is (no
// contact shadow in flat ambient light).  Both are eased over about a fifth
// of a second, so walking between grid cells never makes the shadows jump,
// and reset on a cut.
//
// Fairness: only the depth buffer is read, so only what the viewer sees can
// cast (cg_occludedFx: nothing hidden throws a shadow).  It only darkens
// direct light where real light would be blocked: it never brightens.
//
// Temporal stability: the step jitter is interleaved gradient noise, fixed
// on screen without r_taa (no crawl, the filter averages it), and shifted
// by the golden ratio every frame with r_taa, which then converges it.

#include "tr_local.h"
#include "tr_dsa.h"

extern const char* fallbackShader_ao_vp;
extern const char* fallbackShader_contactshadow_fp;

cvar_t* r_contactShadows;
cvar_t* r_contactShadowStrength;
cvar_t* r_contactShadowLength;
cvar_t* r_contactShadowSteps;
cvar_t* r_contactShadowThickness;
cvar_t* r_contactShadowDistance;
cvar_t* r_contactShadowResolution;
cvar_t* r_contactShadowDebug;
cvar_t* r_contactShadowProfile;

enum { CSU_DEPTH, CSU_WORLDDEPTH, CSU_INPUT, CSU_PROJ, CSU_TEXSIZE, CSU_LIGHT, CSU_PARAMS, CSU_PARAMS2, CSU_PARAMS3, CSU_COUNT };

static const char* csUniformNames[CSU_COUNT] = {"u_Depth", "u_WorldDepth", "u_Input", "u_Proj", "u_TexSize", "u_Light", "u_Params", "u_Params2", "u_Params3"};

// private units while the pass runs; the main pass reads CS_TMU
// (never CS_TMU: the prepass depth left bound there would be read by the
// main pass that draws into it)
enum { CSTMU_INPUT = 12, CSTMU_DEPTH = 14, CSTMU_WORLDDEPTH = 15 };

enum { CSP_MARCH, CSP_BLUR, CSP_SHOW, CSP_COUNT };

static const char* csPassDefines[CSP_COUNT] = {"#define PASS_MARCH\n", "#define PASS_BLUR\n", "#define PASS_SHOW\n"};

typedef struct {
    GLuint program;
    GLint loc[CSU_COUNT];
} csProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} csTarget_t;

#define CS_QUERIES 4
#define CS_SAMPLES 256

static struct {
    qboolean glTried, glFailed, targetsFailed;
    csProgram_t programs[CSP_COUNT];
    GLuint vao;

    csTarget_t march, result;
    csTarget_t worldDepth; // the prepass depth of the world alone (GL_DEPTH_COMPONENT24, no colour)
    int width, height;
    int scale, marchWidth, marchHeight;
    qboolean split;        // this view's prepass was split

    // the light, eased
    qboolean lightValid;
    vec3_t lightDir;      // world space, toward the light
    float lightWeight;    // 0..1, how directional the light is
    vec3_t lastOrigin;
    int lastTime;
    const world_t* lastWorld;
    qboolean lastSun;     // for r_effectsStatus
    float gridAmbient, gridDirected;

    unsigned frame;
    int lastFrame;
    int drawnFrame;       // the frame the result was last drawn in
    qboolean active;

    GLuint queries[CS_QUERIES];
    qboolean queryPending[CS_QUERIES];
    int queryIndex;
    float samples[CS_SAMPLES];
    int numSamples;
} cs;

void R_ContactShadowInit(void) {
    r_contactShadows = ri.Cvar_Get("r_contactShadows", "0", CVAR_ARCHIVE | CVAR_LATCH);
    ri.Cvar_SetDescription(r_contactShadows,
                           "Screen space contact shadows toward the sun or the main light: players and small things look grounded.\n"
                           "0 off, 1 always, 2 only while a demo plays. Needs vid_restart. r_contactShadowStrength 0 turns them off live.");

    r_contactShadowStrength = ri.Cvar_Get("r_contactShadowStrength", "0.7", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowStrength, "How much direct light a contact shadow takes away, 0 to 1. 0 skips the pass.");

    r_contactShadowLength = ri.Cvar_Get("r_contactShadowLength", "28", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowLength, "Length of the march toward the light, in world units (a player is 56 tall), 4 to 96.");

    r_contactShadowSteps = ri.Cvar_Get("r_contactShadowSteps", "12", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowSteps, "Steps of the march, 4 to 32. Fewer is faster and noisier.");

    r_contactShadowThickness = ri.Cvar_Get("r_contactShadowThickness", "14", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowThickness,
                           "How thick what the screen shows is assumed to be, world units, 2 to 64. Larger finds more, and haloes round thin things.");

    r_contactShadowDistance = ri.Cvar_Get("r_contactShadowDistance", "1800", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowDistance, "Distance at which contact shadows have faded out, world units.");

    r_contactShadowResolution = ri.Cvar_Get("r_contactShadowResolution", "2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_contactShadowResolution, "1 marches every pixel (capture), 2 one pixel of each 2x2 and filters up to full resolution (game, about half the cost).");

    r_contactShadowDebug = ri.Cvar_Get("r_contactShadowDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_contactShadowDebug, "1 shows the contact shadows alone (white lit, black shadowed). 2 also prints the light they use.");

    r_contactShadowProfile = ri.Cvar_Get("r_contactShadowProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_contactShadowProfile, "Measure the GPU time of the contact shadows and print it every N frames.");

    Com_Memset(&cs, 0, sizeof(cs));
}

static GLuint CS_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "contact shadow shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean CS_Link(csProgram_t* p, int pass) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", csPassDefines[pass]);

    // the vertex shader is the ambient occlusion's: one triangle over the target
    vs = CS_Compile(GL_VERTEX_SHADER, header, fallbackShader_ao_vp, csPassDefines[pass]);
    if (!vs)
        return qfalse;
    fs = CS_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_contactshadow_fp, csPassDefines[pass]);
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
        ri.Printf(PRINT_WARNING, "contact shadow program %s failed to link:\n%s\n", csPassDefines[pass], log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < CSU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, csUniformNames[i]);

    GL_UseProgram(p->program);
    if (p->loc[CSU_DEPTH] >= 0)
        qglUniform1i(p->loc[CSU_DEPTH], CSTMU_DEPTH);
    if (p->loc[CSU_WORLDDEPTH] >= 0)
        qglUniform1i(p->loc[CSU_WORLDDEPTH], CSTMU_WORLDDEPTH);
    if (p->loc[CSU_INPUT] >= 0)
        qglUniform1i(p->loc[CSU_INPUT], CSTMU_INPUT);

    return qtrue;
}

static void CS_SetVec4(const csProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void CS_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static qboolean CS_InitGL(void) {
    int i;

    if (cs.glTried)
        return !cs.glFailed;
    cs.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 50)) {
        ri.Printf(PRINT_WARNING, "contact shadows unavailable: they need OpenGL 3.2\n");
        cs.glFailed = qtrue;
        return qfalse;
    }

    for (i = 0; i < CSP_COUNT; i++) {
        if (!CS_Link(&cs.programs[i], i)) {
            ri.Printf(PRINT_WARNING, "contact shadows unavailable: their programs did not build\n");
            cs.glFailed = qtrue;
            return qfalse;
        }
    }

    qglGenVertexArrays(1, &cs.vao);
    return qtrue;
}

static void CS_DeleteTarget(csTarget_t* t) {
    if (glState.currentFBO == &t->fbo)
        FBO_Bind(NULL);
    if (t->fbo.frameBuffer)
        qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
    if (t->tex)
        qglDeleteTextures(1, &t->tex);
    Com_Memset(t, 0, sizeof(*t));
}

static void CS_DeleteTargets(void) {
    CS_DeleteTarget(&cs.worldDepth);
    CS_DeleteTarget(&cs.march);
    CS_DeleteTarget(&cs.result);
    cs.width = cs.height = 0;
}

static qboolean CS_NewTarget(csTarget_t* t, const char* name, int w, int h, GLint internal, GLenum format, GLenum type) {
    GLenum status;
    qboolean depth = format == GL_DEPTH_COMPONENT;

    qglGenTextures(1, &t->tex);
    CS_Bind(CSTMU_INPUT, t->tex);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, 0, internal, w, h, 0, format, type, NULL);

    Q_strncpyz(t->fbo.name, name, sizeof(t->fbo.name));
    t->fbo.index = -1;
    t->fbo.width = w;
    t->fbo.height = h;
    qglGenFramebuffers(1, &t->fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(t->fbo.frameBuffer, depth ? GL_DEPTH_ATTACHMENT : GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    if (depth) {
        FBO_t* old = glState.currentFBO;

        GL_BindFramebuffer(GL_FRAMEBUFFER, t->fbo.frameBuffer);
        qglDrawBuffer(GL_NONE);
        FBO_Bind(old);
        if (!old)
            GL_BindFramebuffer(GL_FRAMEBUFFER, 0);
    }

    status = qglCheckNamedFramebufferStatusEXT(t->fbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "contact shadow target %s incomplete (0x%x): contact shadows off\n", name, status);
        return qfalse;
    }
    return qtrue;
}

static qboolean CS_EnsureTargets(void) {
    int w, h, scale, mw, mh;

    if (!tr.renderDepthImage)
        return qfalse;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;
    scale = r_contactShadowResolution->integer == 1 ? 1 : 2;
    if (cs.result.tex && cs.width == w && cs.height == h && cs.scale == scale)
        return qtrue;
    if (cs.targetsFailed)
        return qfalse;

    CS_DeleteTargets();
    if (!CS_NewTarget(&cs.worldDepth, "_csWorldDepth", w, h, GL_DEPTH_COMPONENT24, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT) ||
        !CS_NewTarget(&cs.march, "_csMarch", (mw = (w + scale - 1) / scale), (mh = (h + scale - 1) / scale), GL_RG16F, GL_RG, GL_HALF_FLOAT) ||
        !CS_NewTarget(&cs.result, "_csResult", w, h, GL_R8, GL_RED, GL_UNSIGNED_BYTE)) {
        CS_DeleteTargets();
        cs.targetsFailed = qtrue;
        return qfalse;
    }
    cs.width = w;
    cs.height = h;
    cs.scale = scale;
    cs.marchWidth = mw;
    cs.marchHeight = mh;
    return qtrue;
}

void R_ContactShadowStartup(void) {
    if (r_contactShadows->integer)
        CS_InitGL();
}

void R_ContactShadowShutdown(void) {
    int i;

    CS_DeleteTargets();
    if (cs.glTried && !cs.glFailed) {
        GL_UseProgram(0);
        for (i = 0; i < CSP_COUNT; i++) {
            if (cs.programs[i].program)
                qglDeleteProgram(cs.programs[i].program);
        }
        if (cs.vao)
            qglDeleteVertexArrays(1, &cs.vao);
    }
    if (cs.queries[0])
        qglDeleteQueries(CS_QUERIES, cs.queries);
    Com_Memset(&cs, 0, sizeof(cs));
}

/* r_effectsStatus: why the contact shadows cannot run, NULL when they can */
const char* R_ContactShadowFailure(void) {
    if (cs.glFailed)
        return "their programs did not build (needs OpenGL 3.2)";
    if (cs.targetsFailed)
        return "their render targets could not be made";
    if (r_contactShadows->integer && !cs.glTried)
        return "not set up: r_contactShadows was 0 when the renderer started";
    return NULL;
}

/* r_effectsStatus: what light the last view used */
void R_ContactShadowLight(vec3_t dir, float* weight, qboolean* sun) {
    VectorCopy(cs.lightDir, dir);
    *weight = cs.lightWeight;
    *sun = cs.lastSun;
}

qboolean R_ContactShadowActive(void) {
    return cs.active;
}

/* whether this view's contact shadows were marched toward the map's sun */
qboolean R_ContactShadowSunLit(void) {
    return cs.lastSun;
}

void RB_ContactShadowBindResult(void) {
    CS_Bind(CS_TMU, cs.result.tex);
}

void RB_ContactShadowEndView(void) {
    cs.active = qfalse;
}

static int CS_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static qboolean CS_TimerBegin(void) {
    int i;

    if (!r_contactShadowProfile->integer)
        return qfalse;
    if (!cs.queries[0])
        qglGenQueries(CS_QUERIES, cs.queries);

    for (i = 0; i < CS_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!cs.queryPending[i])
            continue;
        qglGetQueryObjectiv(cs.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(cs.queries[i], GL_QUERY_RESULT, &elapsed);
        cs.queryPending[i] = qfalse;
        if (cs.numSamples < CS_SAMPLES)
            cs.samples[cs.numSamples++] = elapsed / 1.0e6f;
    }

    if (cs.numSamples >= MIN(r_contactShadowProfile->integer, CS_SAMPLES)) {
        qsort(cs.samples, cs.numSamples, sizeof(cs.samples[0]), CS_CompareFloats);
        ri.Printf(PRINT_ALL, "contactshadows: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (%dx%d, %d steps)\n", cs.samples[0],
                  cs.samples[cs.numSamples / 2], cs.samples[cs.numSamples - 1], cs.numSamples, cs.width, cs.height,
                  r_contactShadowSteps->integer);
        cs.numSamples = 0;
    }

    if (cs.queryPending[cs.queryIndex])
        return qfalse;
    qglBeginQuery(GL_TIME_ELAPSED, cs.queries[cs.queryIndex]);
    return qtrue;
}

static void CS_TimerEnd(void) {
    qglEndQuery(GL_TIME_ELAPSED);
    cs.queryPending[cs.queryIndex] = qtrue;
    cs.queryIndex = (cs.queryIndex + 1) % CS_QUERIES;
}

static float CS_Luma(const vec3_t c) {
    return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

static float CS_Smoothstep(float a, float b, float x) {
    float t = Com_Clamp(0.0f, 1.0f, (x - a) / (b - a));
    return t * t * (3.0f - 2.0f * t);
}

/*
The light of this view, world space, eased.  The sun when the map has one
and the eye stands in it, else the light grid's dominant direction at the
eye; the weight is how much of the light there is directed.  Only the
viewer's own position is looked at, never another player's.
*/
static void CS_UpdateLight(void) {
    vec3_t ambient, directed, gridDir, target, d;
    float weight = 0.0f, k, dt;
    qboolean grid, sun;

    grid = tr.world && tr.world->lightGridData && R_LightForPoint(backEnd.refdef.vieworg, ambient, directed, gridDir);
    sun = VectorLength(tr.sunLight) > 0.0f;

    if (grid) {
        float a, b;
        int i;

        // as the models see it (R_SetupEntityLighting): the ambient raised
        // by r_ambientScale and clamped to a byte
        for (i = 0; i < 3; i++)
            ambient[i] = MIN(ambient[i] + tr.identityLight * 32.0f, tr.identityLightByte);
        a = CS_Luma(ambient);
        b = CS_Luma(directed);

        VectorNormalize(gridDir);
        VectorCopy(gridDir, target);
        weight = CS_Smoothstep(0.1f, 0.4f, b / MAX(a + b, 1.0f));
        cs.gridAmbient = a;
        cs.gridDirected = b;
        if (sun) {
            // in the sun where the grid points at it (tr_bsp.c's sunlit test)
            float s = CS_Smoothstep(0.6f, 0.85f, DotProduct(gridDir, tr.sunDirection));

            VectorScale(target, 1.0f - s, target);
            VectorMA(target, s, tr.sunDirection, target);
            if (VectorNormalize(target) < 0.001f)
                VectorCopy(tr.sunDirection, target);
        }
    } else {
        // no grid (a box map): the sun, or the renderer's default sun direction
        VectorCopy(tr.sunDirection, target);
        VectorNormalize(target);
        weight = sun ? 1.0f : 0.5f;
    }

    // from above: a light at the horizon or below would draw long streaks
    // across the floor instead of a contact shadow
    if (target[2] < 0.35f) {
        float h = sqrtf(target[0] * target[0] + target[1] * target[1]);

        if (h < 0.001f) {
            VectorSet(target, 0.0f, 0.0f, 1.0f);
        } else {
            float s = sqrtf(1.0f - 0.35f * 0.35f) / h;

            target[0] *= s;
            target[1] *= s;
            target[2] = 0.35f;
        }
    }

    VectorSubtract(backEnd.refdef.vieworg, cs.lastOrigin, d);
    dt = (backEnd.refdef.time - cs.lastTime) * 0.001f;
    if (!cs.lightValid || cs.lastWorld != tr.world || DotProduct(d, d) > 192.0f * 192.0f || dt < 0.0f || dt > 1.0f) {
        // a cut, a teleport, a seek, a new map
        VectorCopy(target, cs.lightDir);
        cs.lightWeight = weight;
        cs.lightValid = qtrue;
    } else {
        // about a fifth of a second
        k = 1.0f - expf(-dt / 0.2f);
        VectorScale(cs.lightDir, 1.0f - k, cs.lightDir);
        VectorMA(cs.lightDir, k, target, cs.lightDir);
        if (VectorNormalize(cs.lightDir) < 0.001f)
            VectorCopy(target, cs.lightDir);
        cs.lightWeight += (weight - cs.lightWeight) * k;
    }
    VectorCopy(backEnd.refdef.vieworg, cs.lastOrigin);
    cs.lastTime = backEnd.refdef.time;
    cs.lastWorld = tr.world;
    cs.lastSun = sun && grid ? DotProduct(cs.lightDir, tr.sunDirection) > 0.95f : sun;

    if (r_contactShadowDebug->integer >= 2 && cs.lastFrame != tr.frameCount) {
        ri.Printf(PRINT_ALL, "contactshadows: light (%.2f %.2f %.2f) weight %.2f%s, grid ambient %.1f directed %.1f\n", cs.lightDir[0],
                  cs.lightDir[1], cs.lightDir[2], cs.lightWeight, cs.lastSun ? " sun" : " grid", cs.gridAmbient, cs.gridDirected);
    }
}

/* the conditions of RB_ContactShadowPass that do not need the depth */
static qboolean CS_ViewWanted(FBO_t* viewFbo) {
    if (!r_contactShadows->integer || !R_EffectActive(r_contactShadows) || viewFbo != tr.renderFbo || !tr.renderFbo ||
        backEnd.viewParms.isPortal)
        return qfalse;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL))
        return qfalse;
    if (r_contactShadowStrength->value <= 0.0f)
        return qfalse;
    if (!CS_InitGL() || !CS_EnsureTargets())
        return qfalse;
    // the main pass finds its pixel in the result by gl_FragCoord
    if (backEnd.viewParms.viewportX != 0 || backEnd.viewParms.viewportY != 0 || backEnd.viewParms.viewportWidth != cs.width ||
        backEnd.viewParms.viewportHeight != cs.height)
        return qfalse;
    return qtrue;
}

/*
Before the depth prepass: whether to draw it in two parts, the world first,
so that its depth can be kept apart (RB_ContactShadowCaptureWorldDepth).
*/
qboolean RB_ContactShadowSplitPrepass(FBO_t* viewFbo) {
    cs.split = CS_ViewWanted(viewFbo) && glRefConfig.framebufferBlit;
    return cs.split;
}

/* Between the two parts of the prepass: keep the world's depth. */
void RB_ContactShadowCaptureWorldDepth(FBO_t* viewFbo) {
    FBO_FastBlit(viewFbo, NULL, &cs.worldDepth.fbo, NULL, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    FBO_Bind(viewFbo);
}

/*
Called inside the depth prepass of a view, with the prepass depth resolved
into tr.renderDepthImage.  Main view only, as the ambient occlusion: the one
drawn into the render FBO, not a portal, a mirror or a cube map face.
*/
void RB_ContactShadowPass(FBO_t* viewFbo) {
    vec3_t right, up, forward, l;
    float tanX, tanY, zFar, zNear, strength, dist, length;
    int steps, sx, sy;
    qboolean timing;
    csProgram_t* p;

    cs.active = qfalse;

    // the prepass was split for this view, or there is no world depth
    if (!cs.split)
        return;
    cs.split = qfalse;
    if (!CS_ViewWanted(viewFbo))
        return;
    // r_contactShadowProfile: the march and the filter (the world depth copy
    // measured under 0.01 ms)
    timing = CS_TimerBegin();
    strength = Com_Clamp(0.0f, 1.0f, r_contactShadowStrength->value);

    CS_UpdateLight();
    strength *= cs.lightWeight;
    if (strength <= 0.01f) {
        cs.lastFrame = tr.frameCount;
        if (timing)
            CS_TimerEnd();
        return;
    }

    // a second main view in the same frame keeps the same jitter
    if (cs.lastFrame != tr.frameCount)
        cs.frame++;
    cs.lastFrame = tr.frameCount;

    tanX = tan(DEG2RAD(backEnd.viewParms.fovX) * 0.5f);
    tanY = tan(DEG2RAD(backEnd.viewParms.fovY) * 0.5f);
    zNear = r_znear->value;
    zFar = backEnd.viewParms.zFar;
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    VectorCopy(backEnd.viewParms.or.axis[2], up);
    VectorCopy(backEnd.viewParms.or.axis[0], forward);
    l[0] = DotProduct(cs.lightDir, right);
    l[1] = DotProduct(cs.lightDir, up);
    l[2] = DotProduct(cs.lightDir, forward);

    length = Com_Clamp(4.0f, 96.0f, r_contactShadowLength->value);
    steps = (int)Com_Clamp(4.0f, 32.0f, (float)r_contactShadowSteps->integer);
    dist = MAX(64.0f, r_contactShadowDistance->value);

    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(cs.vao);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    CS_Bind(CSTMU_DEPTH, tr.renderDepthImage->texnum);
    CS_Bind(CSTMU_WORLDDEPTH, cs.worldDepth.tex);

#define CS_COMMON(prog)                                                                              \
    do {                                                                                             \
        GL_UseProgram((prog)->program);                                                              \
        CS_SetVec4((prog), CSU_PROJ, tanX, tanY, zFar / zNear, zFar);                                \
        CS_SetVec4((prog), CSU_TEXSIZE, (float)cs.width, (float)cs.height, 1.0f / cs.width, 1.0f / cs.height); \
        CS_SetVec4((prog), CSU_LIGHT, l[0], l[1], l[2], strength);                                   \
        CS_SetVec4((prog), CSU_PARAMS3, (float)cs.scale, (float)sx, (float)sy, 0.0f);                \
    } while (0)

    // which pixel of each 2x2 the half resolution march takes: fixed without
    // r_taa, all four in turn with it
    if (cs.scale == 2 && backEnd.viewParms.taaView) {
        static const int order[4][2] = {{0, 0}, {1, 1}, {1, 0}, {0, 1}};

        sx = order[cs.frame & 3][0];
        sy = order[cs.frame & 3][1];
    } else {
        sx = sy = 0;
    }

    /* 1: the march */
    p = &cs.programs[CSP_MARCH];
    CS_COMMON(p);
    // with r_taa the jitter moves every frame (golden ratio) and the history
    // averages it; without, it stays put on screen and the filter does
    CS_SetVec4(p, CSU_PARAMS, length, (float)steps, Com_Clamp(2.0f, 64.0f, r_contactShadowThickness->value),
               backEnd.viewParms.taaView ? fmodf(cs.frame * 0.6180339887f, 1.0f) : 0.0f);
    CS_SetVec4(p, CSU_PARAMS2, 0.6f * dist, dist, 3.0f, 0.0f);
    FBO_Bind(&cs.march.fbo);
    qglViewport(0, 0, cs.marchWidth, cs.marchHeight);
    qglScissor(0, 0, cs.marchWidth, cs.marchHeight);
    qglDrawArrays(GL_TRIANGLES, 0, 3);

    /* 2: filter, strength */
    p = &cs.programs[CSP_BLUR];
    CS_COMMON(p);
    CS_Bind(CSTMU_INPUT, cs.march.tex);
    FBO_Bind(&cs.result.fbo);
    qglViewport(0, 0, cs.width, cs.height);
    qglScissor(0, 0, cs.width, cs.height);
    qglDrawArrays(GL_TRIANGLES, 0, 3);

#undef CS_COMMON

    qglBindVertexArray(0);

    if (timing)
        CS_TimerEnd();

    GL_State(GLS_DEFAULT);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);

    cs.active = qtrue;
    cs.drawnFrame = tr.frameCount;
}

/*
r_contactShadowDebug 1: the visibility alone, over the frame.
*/
void RB_ContactShadowDebug(FBO_t* fbo) {
    if (!r_contactShadows->integer || !r_contactShadowDebug->integer || !fbo || cs.glFailed || !cs.result.tex ||
        cs.drawnFrame != tr.frameCount)
        return;

    FBO_Bind(fbo);
    qglViewport(0, 0, cs.width, cs.height);
    qglScissor(0, 0, cs.width, cs.height);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    R_BindNullVao();
    qglBindVertexArray(cs.vao);
    CS_Bind(CSTMU_INPUT, cs.result.tex);
    GL_UseProgram(cs.programs[CSP_SHOW].program);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    qglBindVertexArray(0);
    GL_State(GLS_DEFAULT);
}
