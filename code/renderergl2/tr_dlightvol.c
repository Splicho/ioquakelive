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
Volumetric light of the dynamic lights (FX-35): the glow of rockets, plasma,
the BFG and explosions in the air, what r_sunShafts does for the sun.

For the strongest few dynamic lights in view, each pixel adds the light the
air along its view ray scatters towards the eye: the single scattering
integral of a point light in a thin, even medium, from the eye to the first
opaque surface (the scene depth).  The light falls off like the renderer's
own dynamic lights, as 1 / d^2 less its value at the radius, so the glow
ends where the light's pool on the walls ends; a small soft core keeps it
finite at the centre.  For the part of the ray inside the light's sphere
and in front of the surface that integral has a closed form, one atan2 per
light and pixel:

    r^2 * (angle / H - length / (r^2 + core^2))

with H the ray's distance from the light (softened by the core), angle the
one the segment subtends at the light and length the segment's.  Nothing is
marched, so there is no noise to filter: the glow is worked out at half
resolution and a joint bilateral upsample against the full resolution
depth keeps it off the far side of silhouettes.

Without shadows the glow would leak: a light behind a wall lights the air
on this side of it.  So the vertex shader of the half resolution pass first
compares the scene depth on a small disc around each light's projected
centre with the light's own depth, and hands every pixel the fraction it
sees.  Lights whose centre leaves the screen fade out (it cannot be tested
there), and so do the viewer's own (a muzzle flash, a rocket just fired),
which would otherwise light all the air in front of the eye.

Real shafts come from the lights' shadow maps (FX-34, r_dlightShadows,
tr_dlightshadow.c).  A light that got a cube in FX-34's atlas this scene is
integrated by a short equi-angular march instead of the closed form
(DLIGHT_SHADOWS in dlightvol_fp.glsl), which looks each sample of air up
in its cube with FX-34's own DlightShadow() (dshadow_common.glsl): the air
behind a pillar or a player stays dark, and a light behind a wall shines
through the doorway only.  Its shadow map does the occlusion test's job,
so such a light skips that test, and the fade at the screen's edge too: a
light around a corner may light the air in view.  Lights without a cube
keep the closed form and the test.  r_dlightVolumetricDebug 2 runs every
light through that march with no shadows, which must look like the
closed form.

The composite adds the glow to the scene before tone mapping (with r_hdr),
or screens it in an 8 bit target so it never passes white, just after the
sun shafts and before the distance haze.  The air is thicker inside the
map's fog volumes and with the distance haze on.

Everything is private: programs, one half resolution target, texture units
7 and 8 (which the rest of the renderer does not track), made the first
time a light needs them.  The shadowed variant reads FX-34's atlas on its
own unit, DSHADOW_TMU.  With r_dlightVolumetric 0 the pass returns at once
and frees its target.
*/

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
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

extern const char* fallbackShader_dlightvol_vp;
extern const char* fallbackShader_dlightvol_fp;

cvar_t* r_dlightVolumetric;
cvar_t* r_dlightVolumetricStrength;
cvar_t* r_dlightVolumetricMax;
cvar_t* r_dlightVolumetricProfile;
cvar_t* r_dlightVolumetricDebug;
cvar_t* r_dlightVolumetricTest;

// at most this many lights glow; MAX_LIGHTS of the shaders
#define DV_MAX_LIGHTS 8

// extinction per unit of the clear air: a thin haze. Picked so that strength 1
// gives a rocket a clear but small halo in the 8-bit scene and a stronger one
// under r_hdr, whose exposure lifts it.  The default strength is 0.5 (see
// DV_KNEE_RADIUS).
#define DV_DENSITY 2.6e-4f
// the distance haze at its defaults (0.2 at 1600 units) has about this extinction
#define DV_HAZE_REF 1.4e-4f

// a light this close to the eye is the viewer's own (muzzle flash, a rocket
// just fired): it fades out between these distances
#define DV_OWN_NEAR 40.0f
#define DV_OWN_FAR 140.0f

/*
A light's brightness grows with its radius squared, as the renderer's own
dynamic lights do.  Up to a rocket's light (radius 200) the glow keeps that
law; past it, only with the square root of the radius (DV_Intensity).  Without
the knee an explosion (330 to 355, with a second light at its core) or a BFG
impact (450) glows three to five times as bright as a rocket, and under the
cinematic preset's auto exposure in a dark map every explosion within about
300 units turned into a white blob hiding the players and walls behind it
(Titan, FX-35).  With the knee and strength 0.5, rockets and plasma keep a
visible halo in the 8-bit live scene, and explosions glow like strength 0.2
did before.
*/
#define DV_KNEE_RADIUS 200.0f

enum {
    DVU_SCREENDEPTHMAP,
    DVU_SCATTERMAP,
    DVU_VIEWINFO,
    DVU_FULLRECT,
    DVU_SMALLRECT,
    DVU_VIEWORIGIN,
    DVU_VIEWFORWARD,
    DVU_VIEWRIGHT,
    DVU_VIEWUP,
    DVU_COUNTS,
    DVU_BLEND,
    DVU_COUNT
};

static const char* dvUniformNames[DVU_COUNT] = {
    "u_ScreenDepthMap", "u_ScatterMap", "u_ViewInfo", "u_FullRect", "u_SmallRect",
    "u_ViewOrigin", "u_ViewForward", "u_ViewRight", "u_ViewUp", "u_Counts", "u_Blend"};

// texture units: 7 and up are private to the effects that use them
enum {
    DVTMU_DEPTH = 7,
    DVTMU_SCATTER
};

typedef struct {
    GLuint program;
    GLint loc[DVU_COUNT];
    // uniform arrays, one location per element
    GLint lightPos[DV_MAX_LIGHTS], lightColor[DV_MAX_LIGHTS], lightProj[DV_MAX_LIGHTS], lightShadow[DV_MAX_LIGHTS];
    // FX-34's lookup (the shadowed variant): the atlas's layout and the filter
    GLint shadowInfo1, shadowInfo2;
} dvProgram_t;

typedef struct {
    vec3_t origin;
    float radius;
    float core;      // radius of the soft core
    vec3_t color;    // the glow's colour times the air's density and every fade
    float fade;      // off the screen and the viewer's own: how much may show
    float score;     // how much it shows: the strongest go first
    vec4_t proj;     // the occlusion test: centre in viewport uv, view depth, disc radius in uv (<= 0: none)
    int dlight;      // index in the refdef's dynamic lights, -1 for a test light
    int shadowSlot;  // FX-34: its row in the shadow atlas, -1 none
    qboolean march;  // integrated by the shadow march: a shadow map, or r_dlightVolumetricDebug 2
} dvLight_t;

#define DV_QUERIES 4
#define DV_SAMPLES 512

static struct {
    qboolean glTried, glFailed, targetsFailed, shadowsTried, shadowsFailed;

    dvProgram_t scatter, scatterShadows, composite;
    GLuint vao;

    // the half resolution glow: rgb, and the linear depth it was worked out for
    GLuint tex;
    FBO_t fbo;
    int width, height;

    int frame;

    // GPU timer
    GLuint queries[DV_QUERIES];
    qboolean queryPending[DV_QUERIES];
    int queryLights[DV_QUERIES];
    int queryIndex;
    float samples[DV_SAMPLES];
    int numSamples;
    int sampleLights;
} dv;

void R_DlightVolumetricInit(void) {
    r_dlightVolumetric = ri.Cvar_Get("r_dlightVolumetric", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightVolumetric,
                           "Glow of the dynamic lights (rockets, plasma, BFG, explosions) in the air around them.\n"
                           "0 off, 1 on, 2 only while a demo plays. Needs a scene render target: a vid_restart if nothing else made one.");

    r_dlightVolumetricStrength = ri.Cvar_Get("r_dlightVolumetricStrength", "0.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightVolumetricStrength, "Brightness of the glow of the dynamic lights in the air, 0 to 4 (0.5: rockets keep a halo, explosions do not white out).");

    r_dlightVolumetricMax = ri.Cvar_Get("r_dlightVolumetricMax", "4", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightVolumetricMax, 1, DV_MAX_LIGHTS, qtrue);
    ri.Cvar_SetDescription(r_dlightVolumetricMax,
                           "How many dynamic lights glow in the air at once, the strongest in view first, 1 to 8.\n"
                           "Each one costs about the same.");

    r_dlightVolumetricDebug = ri.Cvar_Get("r_dlightVolumetricDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_dlightVolumetricDebug,
                           "1: show only the glow of the dynamic lights, instead of the scene.\n"
                           "2: integrate every light through the shadow map march (FX-34 hook) with no shadows and so no\n"
                           "   occlusion test: must look like 0 where the light is in view, and shows what the test hides.\n"
                           "3: list the lights that glow in the next frame.");

    r_dlightVolumetricProfile = ri.Cvar_Get("r_dlightVolumetricProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_dlightVolumetricProfile, "Measure the GPU time of the glow of the dynamic lights and print it every N frames.");

    r_dlightVolumetricTest = ri.Cvar_Get("r_dlightVolumetricTest", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_dlightVolumetricTest,
                           "Measuring aid: N synthetic lights in front of the camera glow instead of the scene's (they light nothing else), 0 off.");
}

static GLuint DV_Compile(GLenum type, const char* header, const char* extra, const char* source, const char* name) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[3];
    GLint status = 0;

    strings[0] = header;
    strings[1] = extra ? extra : "";
    strings[2] = source;
    qglShaderSource(shader, 3, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetShaderInfoLog(shader, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "dynamic light glow shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

/* fsExtra: more source between the header and the fragment shader's own (FX-34's lookup) */
static qboolean DV_Link(dvProgram_t* p, const char* name, const char* defines, const char* fsExtra) {
    char header[256];
    GLuint vs, fsh;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n#define MAX_LIGHTS %d\n%s", DV_MAX_LIGHTS, defines);

    vs = DV_Compile(GL_VERTEX_SHADER, header, NULL, fallbackShader_dlightvol_vp, name);
    if (!vs)
        return qfalse;
    fsh = DV_Compile(GL_FRAGMENT_SHADER, header, fsExtra, fallbackShader_dlightvol_fp, name);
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
        ri.Printf(PRINT_WARNING, "dynamic light glow program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < DVU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, dvUniformNames[i]);
    for (i = 0; i < DV_MAX_LIGHTS; i++) {
        p->lightPos[i] = qglGetUniformLocation(p->program, va("u_DlightPos[%d]", i));
        p->lightColor[i] = qglGetUniformLocation(p->program, va("u_DlightColor[%d]", i));
        p->lightProj[i] = qglGetUniformLocation(p->program, va("u_DlightProj[%d]", i));
        p->lightShadow[i] = qglGetUniformLocation(p->program, va("u_DlightShadow[%d]", i));
    }
    p->shadowInfo1 = qglGetUniformLocation(p->program, "u_DShadowInfo1");
    p->shadowInfo2 = qglGetUniformLocation(p->program, "u_DShadowInfo2");

    // samplers keep fixed units for the life of the program
    GL_UseProgram(p->program);
    if (p->loc[DVU_SCREENDEPTHMAP] >= 0)
        qglUniform1i(p->loc[DVU_SCREENDEPTHMAP], DVTMU_DEPTH);
    if (p->loc[DVU_SCATTERMAP] >= 0)
        qglUniform1i(p->loc[DVU_SCATTERMAP], DVTMU_SCATTER);
    i = qglGetUniformLocation(p->program, "u_DShadowMap");
    if (i >= 0)
        qglUniform1i(i, DSHADOW_TMU);

    return qtrue;
}

static void DV_DeleteProgram(dvProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void DV_SetVec4(const dvProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void DV_SetVec3(const dvProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void DV_SetLoc4(GLint loc, float x, float y, float z, float w) {
    if (loc >= 0)
        qglUniform4f(loc, x, y, z, w);
}

static void DV_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

/* r_effectsStatus: why the glow cannot run, NULL when it can (or has not been tried yet) */
const char* R_DlightVolumetricFailure(void) {
    if (dv.glFailed)
        return "its programs did not build (needs OpenGL 3.2 and framebuffer objects)";
    if (dv.targetsFailed)
        return "its render target could not be made";
    return NULL;
}

static qboolean DV_InitGL(void) {
    if (dv.glTried)
        return !dv.glFailed;
    dv.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        !DV_Link(&dv.scatter, "dlightvol_scatter", "#define PASS_SCATTER\n", NULL) ||
        !DV_Link(&dv.composite, "dlightvol_composite", "#define PASS_COMPOSITE\n", NULL)) {
        dv.glFailed = qtrue;
        ri.Printf(PRINT_WARNING, "dynamic light glow unavailable: it needs OpenGL 3.2 and framebuffer objects\n");
        return qfalse;
    }

    qglGenVertexArrays(1, &dv.vao);
    return qtrue;
}

/*
The program with the shadow map march, built the first time a light has a
shadow map (or r_dlightVolumetricDebug 2 asks for it).  Without it the
lights keep the closed form.

With FX-34's atlas made (r_dlightShadows on at renderer start) its fragment
shader gets FX-34's lookup, USE_DSHADOW and dshadow_common.glsl, as FX-34's
own light passes get it.  That lookup reads one light from the uniform
u_DShadowInfo0, set per draw; this pass draws up to eight lights at once, so
here u_DShadowInfo0 becomes a plain global, which DlightShadowPoint() fills
from the light's element of u_DlightShadow[] before each lookup.  Without
the atlas DlightShadowPoint() is 1: the march alone (r_dlightVolumetricDebug 2).
*/
static const dvProgram_t* DV_ShadowProgram(void) {
    static char lookup[8192];
    static const char decl[] = "uniform vec4 u_DShadowInfo0;";

    if (!dv.shadowsTried) {
        dv.shadowsTried = qtrue;
        Q_strncpyz(lookup, GLSL_DlightShadowDefines("", qtrue), sizeof(lookup));
        if (lookup[0]) {
            char* d = strstr(lookup, decl);

            if (!d) {
                ri.Printf(PRINT_WARNING, "dynamic light glow: FX-34's shadow lookup has no \"%s\", lights glow unshadowed\n", decl);
                dv.shadowsFailed = qtrue;
                return NULL;
            }
            Com_Memset(d, ' ', strlen("uniform"));
        }
        if (!DV_Link(&dv.scatterShadows, "dlightvol_scatter_shadows", "#define PASS_SCATTER\n#define DLIGHT_SHADOWS\n", lookup)) {
            dv.shadowsFailed = qtrue;
            ri.Printf(PRINT_WARNING, "dynamic light glow: the shadowed variant did not build, lights glow unshadowed\n");
        }
    }
    return dv.shadowsFailed ? NULL : &dv.scatterShadows;
}

static void DV_DeleteTarget(void) {
    if (glState.currentFBO == &dv.fbo)
        FBO_Bind(NULL);
    if (dv.fbo.frameBuffer)
        qglDeleteFramebuffers(1, &dv.fbo.frameBuffer);
    if (dv.tex)
        qglDeleteTextures(1, &dv.tex);
    Com_Memset(&dv.fbo, 0, sizeof(dv.fbo));
    dv.tex = 0;
    dv.width = dv.height = 0;
}

static qboolean DV_EnsureTarget(void) {
    int w = MAX(1, (glConfig.vidWidth + 1) / 2);
    int h = MAX(1, (glConfig.vidHeight + 1) / 2);
    GLenum status;

    if (dv.tex && dv.width == w && dv.height == h)
        return qtrue;
    // once is enough to know, and to warn
    if (dv.targetsFailed)
        return qfalse;

    DV_DeleteTarget();

    qglGenTextures(1, &dv.tex);
    DV_Bind(DVTMU_SCATTER, dv.tex);
    qglTextureParameteriEXT(dv.tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(dv.tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    qglTextureParameteriEXT(dv.tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(dv.tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(dv.tex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

    // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
    Q_strncpyz(dv.fbo.name, "_dlightvol", sizeof(dv.fbo.name));
    dv.fbo.index = -1;
    dv.fbo.width = w;
    dv.fbo.height = h;
    qglGenFramebuffers(1, &dv.fbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(dv.fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dv.tex, 0);
    status = qglCheckNamedFramebufferStatusEXT(dv.fbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "dynamic light glow target incomplete (0x%x): glow off\n", status);
        DV_DeleteTarget();
        dv.targetsFailed = qtrue;
        return qfalse;
    }

    dv.width = w;
    dv.height = h;
    return qtrue;
}

void R_DlightVolumetricShutdown(void) {
    DV_DeleteTarget();

    if (dv.glTried) {
        DV_DeleteProgram(&dv.scatter);
        DV_DeleteProgram(&dv.scatterShadows);
        DV_DeleteProgram(&dv.composite);
        if (dv.vao)
            qglDeleteVertexArrays(1, &dv.vao);
    }
    if (dv.queries[0])
        qglDeleteQueries(DV_QUERIES, dv.queries);

    Com_Memset(&dv, 0, sizeof(dv));
}

static int DV_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static void DV_TimerBegin(int numLights) {
    int i;

    if (!r_dlightVolumetricProfile->integer) {
        dv.queryIndex = -1;
        return;
    }
    if (!dv.queries[0])
        qglGenQueries(DV_QUERIES, dv.queries);

    // collect whatever finished, without waiting on the GPU
    for (i = 0; i < DV_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!dv.queryPending[i])
            continue;
        qglGetQueryObjectiv(dv.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(dv.queries[i], GL_QUERY_RESULT, &elapsed);
        dv.queryPending[i] = qfalse;
        if (dv.numSamples < DV_SAMPLES) {
            dv.samples[dv.numSamples++] = elapsed / 1.0e6f;
            dv.sampleLights += dv.queryLights[i];
        }
    }

    if (dv.numSamples >= MIN(r_dlightVolumetricProfile->integer, DV_SAMPLES)) {
        float sum = 0.0f;
        int n = dv.numSamples;

        for (i = 0; i < n; i++)
            sum += dv.samples[i];
        qsort(dv.samples, n, sizeof(dv.samples[0]), DV_CompareFloats);
        ri.Printf(PRINT_ALL, "dlightvol: %.3f ms mean, %.3f ms median, %.3f ms p99 over %d frames (%dx%d, %.1f lights)\n", sum / n,
                  dv.samples[n / 2], dv.samples[MIN(n - 1, (int)(n * 0.99f))], n, backEnd.viewParms.viewportWidth,
                  backEnd.viewParms.viewportHeight, dv.sampleLights / (float)n);
        dv.numSamples = 0;
        dv.sampleLights = 0;
    }

    if (dv.queryIndex < 0)
        dv.queryIndex = 0;
    if (dv.queryPending[dv.queryIndex]) {
        // every query still in flight: skip timing this frame
        dv.queryIndex = -1;
        return;
    }
    dv.queryLights[dv.queryIndex] = numLights;
    qglBeginQuery(GL_TIME_ELAPSED, dv.queries[dv.queryIndex]);
}

static void DV_TimerEnd(void) {
    if (dv.queryIndex < 0) {
        dv.queryIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    dv.queryPending[dv.queryIndex] = qtrue;
    dv.queryIndex = (dv.queryIndex + 1) % DV_QUERIES;
}

static void DV_Draw(FBO_t* fbo, const ivec4_t box, int state) {
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(state);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(dv.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

/* r^2 up to the knee, then r^2 * (knee / r)^1.5: the glow's scale for a light of radius r */
static float DV_Intensity(float r) {
    if (r <= DV_KNEE_RADIUS)
        return r * r;
    return DV_KNEE_RADIUS * sqrtf(DV_KNEE_RADIUS * r);
}

static float DV_Smooth(float e0, float e1, float x) {
    float t = Com_Clamp(0.0f, 1.0f, (x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

/*
FX-34: the row of the shadow atlas this refdef light reads, -1 when it has
none (it then glows by the closed form, faded by the occlusion test).
R_RenderDlightShadowMaps() filled it in before the scene was drawn, and
moved the light off the surface it sat on, so its glow and its shadows
start from the same point.  r_dlightVolumetricDebug 2 tests the march with
no shadows: none.
*/
static int DV_ShadowSlot(int dlight) {
    const dlight_t* dl = &backEnd.refdef.dlights[dlight];

    if (!tr.dlightShadowImage || r_dlightVolumetricDebug->integer == 2 || dl->shadowSlot < 0 || !dl->shadowFaces)
        return -1;
    return dl->shadowSlot;
}

/*
FX-34 sets a light pass's shadow uniforms with RB_DlightShadowUniforms(),
on a shaderProgram_t and for one light.  This pass draws its lights from a
program of its own, all at once, so a stand-in shaderProgram_t aims FX-34's
u_DShadowInfo0 (the light's row, drawn faces and depth range) at light i's
element of u_DlightShadow[], and u_DShadowInfo1 (the atlas's layout) at
the program's own.  It also binds the atlas to DSHADOW_TMU.
*/
static void DV_ShadowUniforms(const dvProgram_t* p, int i, const dlight_t* dl) {
    static shaderProgram_t sp;
    static vec4_t cache[2];
    int u;

    Com_Memset(&sp, 0, sizeof(sp));
    Q_strncpyz(sp.name, "dlightvol_scatter_shadows", sizeof(sp.name));
    sp.program = p->program;
    for (u = 0; u < UNIFORM_COUNT; u++)
        sp.uniforms[u] = -1;
    sp.uniforms[UNIFORM_DSHADOWINFO0] = p->lightShadow[i];
    sp.uniforms[UNIFORM_DSHADOWINFO1] = p->shadowInfo1;
    sp.uniformBufferOffsets[UNIFORM_DSHADOWINFO0] = 0;
    sp.uniformBufferOffsets[UNIFORM_DSHADOWINFO1] = sizeof(vec4_t);
    sp.uniformBuffer = (char*)cache;
    // a value it never sends, so nothing is skipped as unchanged: each light
    // has an element of its own
    for (u = 0; u < 4; u++)
        cache[0][u] = cache[1][u] = -1.0e30f;
    RB_DlightShadowUniforms(&sp, dl);
}

/*
The shadowed variant's per light data: FX-34's u_DShadowInfo0 for a light
with a shadow map; x = 0 with no faces (the march, lit everywhere) for
r_dlightVolumetricDebug 2; x = -1 (the closed form) for the others.  The
filter is one bilinear tap with FX-34's depth bias: a point of air has no
normal or slope to bias for, and the march's jitter already blurs the
shafts' edges.
*/
static void DV_BindShadowMaps(const dvProgram_t* p, const dvLight_t* lights, int n) {
    int i;

    for (i = 0; i < n; i++) {
        const dvLight_t* l = &lights[i];

        if (l->shadowSlot >= 0)
            DV_ShadowUniforms(p, i, &backEnd.refdef.dlights[l->dlight]);
        else
            DV_SetLoc4(p->lightShadow[i], l->march ? 0.0f : -1.0f, 0.0f, 0.0f, 1.0f);
    }
    if (p->shadowInfo2 >= 0)
        qglUniform4f(p->shadowInfo2, 0.0f, 0.0f, r_dlightShadowsBias->value, 0.0f);
    // bound by DV_ShadowUniforms when a light has a map; always, so the
    // sampler never reads another kind of texture
    if (tr.dlightShadowImage)
        qglBindMultiTextureEXT(GL_TEXTURE0 + DSHADOW_TMU, GL_TEXTURE_2D, tr.dlightShadowImage->texnum);
}

/*
How thick the air is, per unit: a thin haze, thicker with the distance
haze on (its own extinction, from how much of the scene it covers at its
far distance).
*/
static float DV_Density(void) {
    float sigma = DV_DENSITY;

    if (r_depthHaze->integer) {
        float amount = Com_Clamp(0.0f, 0.95f, r_depthHazeAmount->value);
        float range = MAX(r_depthHazeFar->value - r_depthHazeNear->value, 64.0f);
        float haze = -logf(1.0f - amount) / range;

        sigma *= Com_Clamp(1.0f, 4.0f, 1.0f + haze / DV_HAZE_REF);
    }
    return sigma;
}

/*
More glow from a light inside one of the map's fog volumes: up to four
times, thicker fog more (a fog that turns opaque in 1024 units: three).
*/
static float DV_FogBoost(const vec3_t p) {
    int i;

    for (i = 1; i < tr.world->numfogs; i++) {
        const fog_t* f = &tr.world->fogs[i];

        if (p[0] < f->bounds[0][0] || p[0] > f->bounds[1][0] || p[1] < f->bounds[0][1] || p[1] > f->bounds[1][1] ||
            p[2] < f->bounds[0][2] || p[2] > f->bounds[1][2])
            continue;
        return 1.0f + Com_Clamp(1.0f, 3.0f, 2.0f * 1024.0f / MAX(f->parms.depthForOpaque, 1.0f));
    }
    return 1.0f;
}

/*
Where a light is on the screen and how much of it may show: its centre in
viewport uv (held on the screen, where the depth can be tested), its view
depth and the disc its occlusion test samples.  0 when it cannot show: its
centre behind the eye, off the screen, or the viewer's own light.

A light with a shadow map is not tested (its shadows keep the glow where it
can reach), so it may glow from off the screen or behind the eye as long as
its sphere reaches the view (the frustum cull): only the viewer's own fades.
*/
static float DV_Place(dvLight_t* l, const ivec4_t box, float tanX, float tanY) {
    const float* eye = backEnd.viewParms.or.origin;
    const vec3_t* axis = backEnd.viewParms.or.axis;
    vec3_t v;
    float z, x, y, dist, out, size, disc, fade;

    VectorSubtract(l->origin, eye, v);
    if (l->shadowSlot >= 0) {
        l->proj[3] = -1.0f;
        return DV_Smooth(DV_OWN_NEAR, DV_OWN_FAR, VectorLength(v));
    }
    z = DotProduct(v, axis[0]);
    if (z < 8.0f)
        return 0.0f;
    x = -DotProduct(v, axis[1]) / (z * tanX);
    y = DotProduct(v, axis[2]) / (z * tanY);

    // off the screen its centre cannot be tested: fade it out, over a margin
    // as wide as the light looks, so a big one near the edge keeps some glow
    size = l->radius / (z * tanX);
    out = MAX(fabsf(x), fabsf(y)) - 1.0f;
    fade = 1.0f - DV_Smooth(0.0f, Com_Clamp(0.25f, 1.0f, 0.5f * size), out);

    // the viewer's own light lights all the air in front of the eye
    dist = VectorLength(v);
    fade *= DV_Smooth(DV_OWN_NEAR, DV_OWN_FAR, dist);
    if (fade <= 0.0f)
        return 0.0f;

    l->proj[0] = Com_Clamp(0.0f, 1.0f, 0.5f + 0.5f * x);
    l->proj[1] = Com_Clamp(0.0f, 1.0f, 0.5f + 0.5f * y);
    l->proj[2] = z;
    // a disc about a quarter of the light's radius, 1.5 pixels to 5% of the screen
    disc = Com_Clamp(8.0f, 48.0f, 0.25f * l->radius) / (2.0f * z * tanX);
    l->proj[3] = Com_Clamp(1.5f / box[2], 0.05f, disc);
    return fade;
}

/*
The lights that glow this frame, strongest first: bright, large and near
lights in view.  The weakest picked ones fade as the first one left out
comes close to them, so lights trade places without popping.
*/
static int DV_PickLights(dvLight_t* out, int max, const ivec4_t box, float tanX, float tanY) {
    dvLight_t cand[MAX_DLIGHTS + DV_MAX_LIGHTS];
    const float* eye = backEnd.viewParms.or.origin;
    float sigma = DV_Density() * Com_Clamp(0.0f, 4.0f, r_dlightVolumetricStrength->value);
    float next;
    int i, j, n = 0, test = (int)Com_Clamp(0, DV_MAX_LIGHTS, r_dlightVolumetricTest->integer);

    if (test) {
        // a measuring aid: lights spread over the view, in the air ahead
        for (i = 0; i < test; i++) {
            dvLight_t* l = &cand[n++];
            float a = i * (2.0f * M_PI / MAX(test - 1, 1)), r = i ? 0.45f : 0.0f;

            Com_Memset(l, 0, sizeof(*l));
            VectorMA(eye, 320.0f, backEnd.viewParms.or.axis[0], l->origin);
            VectorMA(l->origin, -320.0f * r * tanX * cosf(a), backEnd.viewParms.or.axis[1], l->origin);
            VectorMA(l->origin, 320.0f * r * tanY * sinf(a), backEnd.viewParms.or.axis[2], l->origin);
            l->radius = 300.0f;
            VectorSet(l->color, 1.0f, 0.7f, 0.3f);
            l->dlight = -1;
            l->shadowSlot = -1;
            l->march = qfalse;
            l->fade = l->score = DV_Place(l, box, tanX, tanY);
            l->proj[3] = -1.0f; // no occlusion test: the cost must not hang on the walls
            if (l->fade <= 0.0f)
                n--;
        }
    } else {
        for (i = 0; i < backEnd.refdef.num_dlights; i++) {
            const dlight_t* dl = &backEnd.refdef.dlights[i];
            dvLight_t* l = &cand[n];
            float lum = 0.3f * dl->color[0] + 0.59f * dl->color[1] + 0.11f * dl->color[2];

            if (dl->radius < 16.0f || lum <= 0.01f)
                continue;
            if (R_CullPointAndRadiusEx(dl->origin, dl->radius, backEnd.viewParms.frustum, 4) == CULL_OUT)
                continue;

            Com_Memset(l, 0, sizeof(*l));
            VectorCopy(dl->origin, l->origin);
            VectorCopy(dl->color, l->color);
            l->radius = dl->radius;
            l->dlight = i;
            l->shadowSlot = DV_ShadowSlot(i);
            l->march = l->shadowSlot >= 0 || r_dlightVolumetricDebug->integer == 2;
            l->fade = DV_Place(l, box, tanX, tanY);
            if (l->fade <= 0.0f)
                continue;
            // a shadowed light needs no occlusion test: its shadow map is one
            // (debug 2: the march with no shadows, and so no test either)
            if (l->march)
                l->proj[3] = -1.0f;

            l->score = l->fade * lum * dl->radius * dl->radius / (dl->radius + Distance(dl->origin, eye));
            n++;
        }
    }

    // strongest first (a handful: insertion sort)
    for (i = 1; i < n; i++) {
        dvLight_t t = cand[i];

        for (j = i; j > 0 && cand[j - 1].score < t.score; j--)
            cand[j] = cand[j - 1];
        cand[j] = t;
    }

    next = n > max ? cand[max].score : 0.0f;
    n = MIN(n, max);
    for (i = 0; i < n; i++) {
        dvLight_t* l = &cand[i];
        float m = MAX(l->color[0], MAX(l->color[1], l->color[2]));
        // fade by how much of its score is left over the first one left out
        float rank = Com_Clamp(0.0f, 1.0f, (l->score - next) / (0.3f * l->score));
        float level = l->fade * rank * sigma * DV_FogBoost(l->origin) * DV_Intensity(l->radius);

        // glowing air reads paler than the light's own colour; an HDR flash
        // may go past 1, within reason
        for (j = 0; j < 3; j++)
            l->color[j] = Com_Clamp(0.0f, 4.0f, 0.2f * m + 0.8f * l->color[j]) * level;
        l->core = Com_Clamp(6.0f, 48.0f, 0.12f * l->radius);
        out[i] = *l;
    }
    return n;
}

void RB_DlightVolumetric(FBO_t* fbo, ivec4_t box) {
    dvLight_t lights[DV_MAX_LIGHTS];
    const dvProgram_t* p;
    ivec4_t small;
    vec3_t right, up;
    float tanX, tanY, zFar;
    int i, n, max, state;
    qboolean shadows = qfalse;

    // off: nothing runs and nothing stays allocated
    if (!r_dlightVolumetric->integer) {
        if (dv.tex)
            DV_DeleteTarget();
        return;
    }
    if (!R_EffectActive(r_dlightVolumetric) || !fbo || !tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) ||
        !tr.renderDepthImage)
        return;
    if (box[2] <= 0 || box[3] <= 0 || r_dlightVolumetricStrength->value <= 0.0f)
        return;

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    max = (int)Com_Clamp(1, DV_MAX_LIGHTS, r_dlightVolumetricMax->integer);

    n = DV_PickLights(lights, max, box, tanX, tanY);

    // 3: list this frame's lights once, then back to 0
    if (r_dlightVolumetricDebug->integer == 3) {
        ri.Printf(PRINT_ALL, "dlightvol: %d of %d dynamic lights glow\n", n, backEnd.refdef.num_dlights);
        for (i = 0; i < n; i++) {
            const dvLight_t* l = &lights[i];
            const dlight_t* dl = l->dlight >= 0 ? &backEnd.refdef.dlights[l->dlight] : NULL;

            ri.Printf(PRINT_ALL, "  %d: light %d at %.0f %.0f %.0f radius %.0f colour %.2f %.2f %.2f, fade %.2f score %.1f, %.0f units away\n", i,
                      l->dlight, l->origin[0], l->origin[1], l->origin[2], l->radius, dl ? dl->color[0] : 0.0f, dl ? dl->color[1] : 0.0f,
                      dl ? dl->color[2] : 0.0f, l->fade, l->score, Distance(l->origin, backEnd.viewParms.or.origin));
        }
        ri.Cvar_Set("r_dlightVolumetricDebug", "0");
    }
    if (!n)
        return;

    if (!DV_InitGL() || !DV_EnsureTarget())
        return;

    for (i = 0; i < n; i++)
        shadows |= lights[i].march;
    p = shadows ? DV_ShadowProgram() : NULL;
    if (!p) {
        p = &dv.scatter;
        shadows = qfalse;
    }

    DV_TimerBegin(n);

    small[0] = box[0] / 2;
    small[1] = box[1] / 2;
    small[2] = MAX(1, MIN((box[2] + 1) / 2, dv.width - small[0]));
    small[3] = MAX(1, MIN((box[3] + 1) / 2, dv.height - small[1]));

    VectorScale(backEnd.viewParms.or.axis[1], -tanX, right);
    VectorScale(backEnd.viewParms.or.axis[2], tanY, up);
    zFar = backEnd.viewParms.zFar;

    DV_Bind(DVTMU_DEPTH, tr.renderDepthImage->texnum);

    /* 1: the glow of each light along the view rays, at half resolution */
    GL_UseProgram(p->program);
    DV_SetVec4(p, DVU_VIEWINFO, zFar / r_znear->value, zFar, (float)(dv.frame & 1023), 0.0f);
    DV_SetVec4(p, DVU_FULLRECT, box[0], box[1], box[2], box[3]);
    DV_SetVec4(p, DVU_SMALLRECT, small[0], small[1], small[2], small[3]);
    DV_SetVec3(p, DVU_VIEWORIGIN, backEnd.viewParms.or.origin);
    DV_SetVec3(p, DVU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    DV_SetVec3(p, DVU_VIEWRIGHT, right);
    DV_SetVec3(p, DVU_VIEWUP, up);
    DV_SetVec4(p, DVU_COUNTS, (float)n, box[2] / (float)box[3], 0.0f, 0.0f);
    for (i = 0; i < n; i++) {
        const dvLight_t* l = &lights[i];

        DV_SetLoc4(p->lightPos[i], l->origin[0], l->origin[1], l->origin[2], l->radius * l->radius);
        DV_SetLoc4(p->lightColor[i], l->color[0], l->color[1], l->color[2], l->core * l->core);
        DV_SetLoc4(p->lightProj[i], l->proj[0], l->proj[1], l->proj[2], l->proj[3]);
    }
    if (shadows)
        DV_BindShadowMaps(p, lights, n);
    DV_Draw(&dv.fbo, small, GLS_DEPTHTEST_DISABLE);

    /* 2: upsample against the full resolution depth and add to the scene */
    p = &dv.composite;
    GL_UseProgram(p->program);
    DV_SetVec4(p, DVU_VIEWINFO, zFar / r_znear->value, zFar, 0.0f, 0.0f);
    DV_SetVec4(p, DVU_FULLRECT, box[0], box[1], box[2], box[3]);
    DV_SetVec4(p, DVU_SMALLRECT, small[0], small[1], small[2], small[3]);
    // HDR: added, the tone map compresses it.  8 bit: screened, never past white.
    DV_SetVec4(p, DVU_BLEND, r_hdr->integer ? 0.0f : 1.0f, r_dlightVolumetricDebug->integer == 1 ? 1.0f : 0.0f, 0.0f, 0.0f);
    DV_Bind(DVTMU_SCATTER, dv.tex);

    state = GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE;
    if (r_dlightVolumetricDebug->integer == 1)
        state |= GLS_DSTBLEND_ZERO;
    else if (r_hdr->integer)
        state |= GLS_DSTBLEND_ONE;
    else
        state |= GLS_DSTBLEND_ONE_MINUS_SRC_COLOR;
    DV_Draw(fbo, box, state);

    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);

    DV_TimerEnd();
    dv.frame++;
}
