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

// Temporal anti-aliasing (r_taa).
//
// Each frame the main view is drawn with its projection moved by a fraction
// of a pixel (a Halton 2,3 sequence of 8), so over a few frames every pixel
// is sampled at different places across its area.  The frames are blended
// into a history that follows the surfaces on screen:
//
// - front end (R_TaaBeginScene, R_TaaJitterView, R_TaaEndView): picks the view
//   (the first scene of the frame that has the world in it), jitters it,
//   keeps the camera of the frame before and finds every entity of the frame
//   before (same model and skin, nearest), to know its matrix and pose then.
//   It also decides when the history is worthless: a seek, a jump of the
//   camera (teleport, a new player followed), a new map, a long stall.
//
// - back end, at the end of the view (RB_TaaMotion): the motion buffer.  A
//   full screen pass gives the motion of the world from the depth and the two
//   cameras; then the opaque entities are drawn over it with their own
//   motion, tested against the depth of the scene (see taavelocity_vp.glsl).
//
// - back end, in the post process (RB_Taa): the resolve into the history and
//   the sharpening back into the scene, see taa_fp.glsl.  It runs after what
//   is scene-referred and lands under the haze (reflections, smoke, sun
//   shafts, lava smoke, haze), before the tone mapping, so the exposure,
//   bloom, depth of field, water refraction, shock waves, heat haze and the
//   film look all work on the anti-aliased image, and the film grain never
//   gets into the history.  2D, the HUD and the HUD's 3D models are drawn
//   later, unjittered.
//
// The motion buffer (taa.motionTex[taa.cur], RGBA16F, full size) is meant to
// serve a real time motion blur later: see R_TaaMotionTexture.

#include "tr_local.h"
#include "tr_dsa.h"

cvar_t* r_taa;
cvar_t* r_taaSharpen;
cvar_t* r_taaFeedback;
cvar_t* r_taaDebug;

extern const char* fallbackShader_taa_vp;
extern const char* fallbackShader_taa_fp;
extern const char* fallbackShader_taavelocity_vp;
extern const char* fallbackShader_taavelocity_fp;

enum {
    TU_RECT,
    TU_TEXEL,
    TU_PARAMS,
    TU_PARAMS2,
    TU_JITTER,
    TU_REPROJECT,
    TU_DEPTH,
    TU_CURRENT,
    TU_HISTORY,
    TU_VELOCITY,
    TU_PREVVELOCITY,
    TU_MVP,
    TU_CURRENTMVP,
    TU_PREVMVP,
    TU_VERTEXLERP,
    TU_PREVVERTEXLERP,
    TU_BONEMATRIX,
    TU_KIND,
    TU_COUNT
};

static const char* taaUniformNames[TU_COUNT] = {
    "u_Rect", "u_Texel", "u_Params", "u_Params2", "u_Jitter", "u_Reproject",
    "u_Depth", "u_Current", "u_History", "u_Velocity", "u_PrevVelocity",
    "u_ModelViewProjectionMatrix", "u_CurrentMvp", "u_PrevMvp", "u_VertexLerp", "u_PrevVertexLerp", "u_BoneMatrix", "u_Kind"};

// texture units of the full screen passes: private ones, past those the
// renderer caches (NUM_TEXTURE_BUNDLES), like the smoke and the reflections
enum { TT_DEPTH = 7, TT_CURRENT, TT_HISTORY, TT_VELOCITY, TT_PREVVELOCITY };

typedef struct {
    GLuint program;
    GLint loc[TU_COUNT];
} taaProgram_t;

enum { TE_STATIC, TE_VERTEX_ANIMATION, TE_BONE_ANIMATION, TE_COUNT };

// an entity of the frame before, to be found again
typedef struct {
    qhandle_t hModel;
    qhandle_t customSkin;
    qhandle_t customShader;
    int renderfx;
    int frame, oldframe;
    float backlerp;
    vec3_t origin;
    vec3_t axis[3];
    qboolean taken;
} taaEntity_t;

#define TAA_RENDERFX_KEY (RF_DEPTHHACK | RF_FIRST_PERSON | RF_THIRD_PERSON)
#define TAA_JITTER_PHASES 8

static struct {
    // GL
    qboolean glTried, glFailed, targetsFailed;
    taaProgram_t camera, resolve, sharpen, debug, entity[TE_COUNT];
    GLuint vao;
    int width, height;
    GLuint historyTex[2], motionTex[2];
    FBO_t historyFbo[2], motionFbo[2];
    int cur;
    qboolean historyValid;   // historyTex[cur ^ 1] holds the frame before
    qboolean motionValid;    // motionTex[cur ^ 1] too
    qboolean motionReady;    // RB_TaaMotion ran for this frame's view
    mat4_t projUnjittered;   // the view of this frame in the back end

    // front end
    int jitterIndex;
    int lastFrameCount;
    qboolean frontValid;
    world_t* world;
    int lastTime;
    vec3_t lastOrigin;
    int lastWidth, lastHeight;
    mat4_t lastViewProj;     // the frame before, unjittered
    int numEntities;
    taaEntity_t entities[MAX_REFENTITIES];
    int resets;
    qboolean taaResetPending;
    float cameraMove;        // how far the camera went since the frame before, world units
    qboolean resolvePending; // RB_TaaMotion ran and RB_Taa has not yet
} taa;

void R_TaaInit(void) {
    r_taa = ri.Cvar_Get("r_taa", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_taa, "Temporal anti-aliasing: the view is drawn a fraction of a pixel off each frame and the frames are blended along the motion of what is on screen.\n0 off, 1 always, 2 only while a demo is playing.\nIf no render target was made when the renderer started (r_hdr 0 and no other effect), enabling it needs one vid_restart.");

    r_taaSharpen = ri.Cvar_Get("r_taaSharpen", "0.25", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_taaSharpen, "Sharpening after the temporal anti-aliasing, 0 to 1, to make up for the softening of the history.");

    r_taaFeedback = ri.Cvar_Get("r_taaFeedback", "0.9", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_taaFeedback, "How much of the history the temporal anti-aliasing keeps each frame, 0.5 to 0.98. Higher: smoother edges and less shimmer, more trailing on what moves.");

    r_taaDebug = ri.Cvar_Get("r_taaDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_taaDebug, "1: show the motion buffer of the temporal anti-aliasing (red/green: motion, blue: speed). 2: what each pixel is (red: view weapon, green: entity, blue: distance). 3: print each history reset.");
}

/*
==============================================================================

FRONT END

==============================================================================
*/

static float Taa_Halton(int index, int base) {
    float f = 1.0f, r = 0.0f;

    while (index > 0) {
        f /= base;
        r += f * (index % base);
        index /= base;
    }
    return r;
}

static void Taa_Reset(const char* why) {
    taa.frontValid = qfalse;
    taa.resets++;
    if (r_taaDebug->integer == 3)
        ri.Printf(PRINT_ALL, "taa: history reset (%s)\n", why);
}

/*
Called by RE_RenderScene with the scene begun, before its view is set up.
Says whether this scene is the anti-aliased view of the frame, and if so finds
its entities in the frame before.
*/
qboolean R_TaaBeginScene(const refdef_t* fd) {
    int i, j, dt;
    float maxMove, cameraMove;
    qboolean reset = qfalse;

    // the HUD's 3D models and the like: not the view, and no reason to drop the history
    if ((fd->rdflags & RDF_NOWORLDMODEL) || !tr.world)
        return qfalse;

    if (!r_taa || !R_EffectActive(r_taa) || !glRefConfig.framebufferObject || !tr.renderFbo || !tr.renderDepthImage ||
        taa.glFailed || taa.targetsFailed) {
        if (taa.frontValid)
            Taa_Reset("off");
        return qfalse;
    }

    // one view a frame: the first one with the world
    if (taa.lastFrameCount == tr.frameCount)
        return qfalse;
    taa.lastFrameCount = tr.frameCount;

    dt = fd->time - taa.lastTime;
    cameraMove = Distance(fd->vieworg, taa.lastOrigin);

    if (!taa.frontValid) {
        reset = qtrue;
    } else if (tr.world != taa.world) {
        Taa_Reset("new map");
        reset = qtrue;
    } else if (dt < 0 || dt > 1000) {
        Taa_Reset("seek or stall");
        reset = qtrue;
    } else if (cameraMove > 64.0f && cameraMove > 4.0f * MAX(dt, 1)) {
        // faster than 4000 units a second: a teleport, a respawn, another player followed
        Taa_Reset("camera jump");
        reset = qtrue;
    } else if (fd->width != taa.lastWidth || fd->height != taa.lastHeight) {
        Taa_Reset("view size");
        reset = qtrue;
    }

    // match the entities: same model, skin and kind, the nearest one that
    // could have got here in the time
    maxMove = 64.0f + 3.0f * MAX(dt, 0) + cameraMove;
    for (i = 0; i < taa.numEntities; i++)
        taa.entities[i].taken = qfalse;

    for (i = 0; i < tr.refdef.num_entities; i++) {
        trRefEntity_t* ent = &tr.refdef.entities[i];
        taaEntity_t* best = NULL;
        float bestDist = maxMove;

        ent->taaPrevValid = qfalse;
        if (reset || ent->e.reType != RT_MODEL)
            continue;

        for (j = 0; j < taa.numEntities; j++) {
            taaEntity_t* p = &taa.entities[j];
            float d;

            if (p->taken || p->hModel != ent->e.hModel || p->customSkin != ent->e.customSkin ||
                p->customShader != ent->e.customShader || p->renderfx != (ent->e.renderfx & TAA_RENDERFX_KEY))
                continue;
            d = Distance(p->origin, ent->e.origin);
            if (d < bestDist) {
                bestDist = d;
                best = p;
            }
        }
        if (!best)
            continue;
        best->taken = qtrue;

        ent->taaPrevValid = qtrue;
        VectorCopy(best->origin, ent->taaPrevOrigin);
        VectorCopy(best->axis[0], ent->taaPrevAxis[0]);
        VectorCopy(best->axis[1], ent->taaPrevAxis[1]);
        VectorCopy(best->axis[2], ent->taaPrevAxis[2]);

        // the pose of the frame before, from the two frames this one blends
        // (tr_surface.c: the position is mix(frame, oldframe, lerp))
        if (best->frame == ent->e.frame && best->oldframe == ent->e.oldframe)
            ent->taaPrevLerp = (best->oldframe == best->frame) ? 0.0f : best->backlerp;
        else if (best->frame == ent->e.oldframe && ent->e.oldframe != ent->e.frame)
            ent->taaPrevLerp = 1.0f;    // a frame on: it was close to the old frame
        else
            ent->taaPrevLerp = -1.0f;   // another animation: only the matrix moved
    }

    // keep this frame's for the next
    taa.numEntities = 0;
    for (i = 0; i < tr.refdef.num_entities && taa.numEntities < MAX_REFENTITIES; i++) {
        const refEntity_t* e = &tr.refdef.entities[i].e;
        taaEntity_t* p;

        if (e->reType != RT_MODEL)
            continue;
        p = &taa.entities[taa.numEntities++];
        p->hModel = e->hModel;
        p->customSkin = e->customSkin;
        p->customShader = e->customShader;
        p->renderfx = e->renderfx & TAA_RENDERFX_KEY;
        p->frame = e->frame;
        p->oldframe = e->oldframe;
        p->backlerp = e->backlerp;
        VectorCopy(e->origin, p->origin);
        VectorCopy(e->axis[0], p->axis[0]);
        VectorCopy(e->axis[1], p->axis[1]);
        VectorCopy(e->axis[2], p->axis[2]);
    }

    taa.taaResetPending = reset;
    taa.world = tr.world;
    taa.lastTime = fd->time;
    taa.lastWidth = fd->width;
    taa.lastHeight = fd->height;
    taa.cameraMove = reset ? 0.0f : cameraMove;
    VectorCopy(fd->vieworg, taa.lastOrigin);
    return qtrue;
}

/*
R_RenderView, right after the projection of the view is made.
*/
void R_TaaJitterView(viewParms_t* parms) {
    float jx, jy;
    int phase;

    if (!parms->taaView || parms->isPortal || parms->targetFbo || parms->viewportWidth <= 0 || parms->viewportHeight <= 0) {
        parms->taaView = qfalse;
        return;
    }

    phase = taa.jitterIndex++ % TAA_JITTER_PHASES + 1;
    jx = Taa_Halton(phase, 2) - 0.5f;
    jy = Taa_Halton(phase, 3) - 0.5f;

    // [8] and [9] multiply the view z, which is -w: adding a moves ndc by -a
    parms->taaJitter[0] = -2.0f * jx / parms->viewportWidth;
    parms->taaJitter[1] = -2.0f * jy / parms->viewportHeight;
    parms->projectionMatrix[8] += parms->taaJitter[0];
    parms->projectionMatrix[9] += parms->taaJitter[1];

    parms->taaReset = taa.taaResetPending || !taa.frontValid;
    parms->taaCameraMove = taa.cameraMove;
    Mat4Copy(taa.lastViewProj, parms->taaPrevViewProj);
}

/*
R_RenderView, once the far plane is known: keep this view's camera for the next frame.
*/
void R_TaaEndView(viewParms_t* parms) {
    mat4_t proj;

    if (!parms->taaView)
        return;

    Mat4Copy(parms->projectionMatrix, proj);
    proj[8] -= parms->taaJitter[0];
    proj[9] -= parms->taaJitter[1];
    Mat4Multiply(proj, parms->world.modelMatrix, taa.lastViewProj);

    // a reset frame has nothing to look back at, the next one has
    if (parms->taaReset) {
        Mat4Copy(taa.lastViewProj, parms->taaPrevViewProj);
    }
    taa.frontValid = qtrue;
    taa.taaResetPending = qfalse;
}

/*
==============================================================================

GL

==============================================================================
*/

static GLuint Taa_Compile(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "taa shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean Taa_Link(taaProgram_t* p, const char* name, const char* defines, const char* vpSource, const char* fpSource, qboolean attribs) {
    char header[512];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", defines);

    vs = Taa_Compile(GL_VERTEX_SHADER, header, vpSource, name);
    if (!vs)
        return qfalse;
    fs = Taa_Compile(GL_FRAGMENT_SHADER, header, fpSource, name);
    if (!fs) {
        qglDeleteShader(vs);
        return qfalse;
    }

    p->program = qglCreateProgram();
    qglAttachShader(p->program, vs);
    qglAttachShader(p->program, fs);
    if (attribs) {
        qglBindAttribLocation(p->program, ATTR_INDEX_POSITION, "attr_Position");
        qglBindAttribLocation(p->program, ATTR_INDEX_POSITION2, "attr_Position2");
        qglBindAttribLocation(p->program, ATTR_INDEX_BONE_INDEXES, "attr_BoneIndexes");
        qglBindAttribLocation(p->program, ATTR_INDEX_BONE_WEIGHTS, "attr_BoneWeights");
    }
    qglLinkProgram(p->program);
    qglDetachShader(p->program, vs);
    qglDetachShader(p->program, fs);
    qglDeleteShader(vs);
    qglDeleteShader(fs);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "taa program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < TU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, taaUniformNames[i]);

    GL_UseProgram(p->program);
    if (p->loc[TU_DEPTH] >= 0)
        qglUniform1i(p->loc[TU_DEPTH], TT_DEPTH);
    if (p->loc[TU_CURRENT] >= 0)
        qglUniform1i(p->loc[TU_CURRENT], TT_CURRENT);
    if (p->loc[TU_HISTORY] >= 0)
        qglUniform1i(p->loc[TU_HISTORY], TT_HISTORY);
    if (p->loc[TU_VELOCITY] >= 0)
        qglUniform1i(p->loc[TU_VELOCITY], TT_VELOCITY);
    if (p->loc[TU_PREVVELOCITY] >= 0)
        qglUniform1i(p->loc[TU_PREVVELOCITY], TT_PREVVELOCITY);
    return qtrue;
}

static void Taa_DeleteProgram(taaProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static qboolean Taa_InitGL(void) {
    char defines[256];

    if (taa.glTried)
        return !taa.glFailed;
    taa.glTried = qtrue;

    if (!Taa_Link(&taa.camera, "taa_camera", "#define PASS_CAMERA\n", fallbackShader_taa_vp, fallbackShader_taa_fp, qfalse) ||
        !Taa_Link(&taa.resolve, "taa_resolve", "#define PASS_RESOLVE\n", fallbackShader_taa_vp, fallbackShader_taa_fp, qfalse) ||
        !Taa_Link(&taa.sharpen, "taa_sharpen", "#define PASS_SHARPEN\n", fallbackShader_taa_vp, fallbackShader_taa_fp, qfalse) ||
        !Taa_Link(&taa.debug, "taa_debug", "#define PASS_DEBUG\n", fallbackShader_taa_vp, fallbackShader_taa_fp, qfalse) ||
        !Taa_Link(&taa.entity[TE_STATIC], "taa_entity", "", fallbackShader_taavelocity_vp, fallbackShader_taavelocity_fp, qtrue)) {
        taa.glFailed = qtrue;
        ri.Printf(PRINT_WARNING, "temporal anti-aliasing unavailable: its programs did not build (needs OpenGL 3.2, GLSL 1.50)\n");
        return qfalse;
    }

    // the animated ones are optional: without them an animated model moves rigidly
    if (glRefConfig.gpuVertexAnimation)
        Taa_Link(&taa.entity[TE_VERTEX_ANIMATION], "taa_entity_va", "#define USE_VERTEX_ANIMATION\n", fallbackShader_taavelocity_vp, fallbackShader_taavelocity_fp, qtrue);
    if (glRefConfig.glslMaxAnimatedBones) {
        Com_sprintf(defines, sizeof(defines), "#define USE_BONE_ANIMATION\n#define MAX_GLSL_BONES %d\n", glRefConfig.glslMaxAnimatedBones);
        Taa_Link(&taa.entity[TE_BONE_ANIMATION], "taa_entity_ba", defines, fallbackShader_taavelocity_vp, fallbackShader_taavelocity_fp, qtrue);
    }

    qglGenVertexArrays(1, &taa.vao);
    return qtrue;
}

static GLuint Taa_NewTexture(GLint filter, int w, int h) {
    GLuint tex;

    qglGenTextures(1, &tex);
    GL_BindMultiTexture(GL_TEXTURE0 + TT_CURRENT, GL_TEXTURE_2D, tex);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(tex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    return tex;
}

static qboolean Taa_InitFbo(FBO_t* fbo, const char* name, int w, int h, GLuint color, qboolean depth) {
    GLenum status;

    Q_strncpyz(fbo->name, name, sizeof(fbo->name));
    fbo->index = -1;
    fbo->width = w;
    fbo->height = h;
    qglGenFramebuffers(1, &fbo->frameBuffer);
    qglNamedFramebufferTexture2DEXT(fbo->frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    // the scene's depth (resolved, with multisampling): only tested, never written
    if (depth)
        qglNamedFramebufferTexture2DEXT(fbo->frameBuffer, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tr.renderDepthImage->texnum, 0);
    status = qglCheckNamedFramebufferStatusEXT(fbo->frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "taa target %s incomplete (0x%x): temporal anti-aliasing off\n", name, status);
        return qfalse;
    }
    return qtrue;
}

static void Taa_DeleteTargets(void) {
    int i;

    for (i = 0; i < 2; i++) {
        if (glState.currentFBO == &taa.historyFbo[i] || glState.currentFBO == &taa.motionFbo[i])
            FBO_Bind(NULL);
        if (taa.historyFbo[i].frameBuffer)
            qglDeleteFramebuffers(1, &taa.historyFbo[i].frameBuffer);
        if (taa.motionFbo[i].frameBuffer)
            qglDeleteFramebuffers(1, &taa.motionFbo[i].frameBuffer);
        if (taa.historyTex[i])
            qglDeleteTextures(1, &taa.historyTex[i]);
        if (taa.motionTex[i])
            qglDeleteTextures(1, &taa.motionTex[i]);
        Com_Memset(&taa.historyFbo[i], 0, sizeof(taa.historyFbo[i]));
        Com_Memset(&taa.motionFbo[i], 0, sizeof(taa.motionFbo[i]));
        taa.historyTex[i] = taa.motionTex[i] = 0;
    }
    taa.width = taa.height = 0;
    taa.historyValid = taa.motionValid = taa.motionReady = qfalse;
}

static qboolean Taa_EnsureTargets(void) {
    int w, h, i;

    w = tr.renderDepthImage->width;
    h = tr.renderDepthImage->height;
    if (taa.historyTex[0] && taa.width == w && taa.height == h)
        return qtrue;
    if (taa.targetsFailed)
        return qfalse;

    Taa_DeleteTargets();
    for (i = 0; i < 2; i++) {
        taa.historyTex[i] = Taa_NewTexture(GL_LINEAR, w, h);
        taa.motionTex[i] = Taa_NewTexture(GL_NEAREST, w, h);
        if (!Taa_InitFbo(&taa.historyFbo[i], va("_taaHistory%d", i), w, h, taa.historyTex[i], qfalse) ||
            !Taa_InitFbo(&taa.motionFbo[i], va("_taaMotion%d", i), w, h, taa.motionTex[i], qtrue)) {
            Taa_DeleteTargets();
            taa.targetsFailed = qtrue;
            return qfalse;
        }
    }
    taa.width = w;
    taa.height = h;
    return qtrue;
}

void R_TaaShutdown(void) {
    int i;

    Taa_DeleteTargets();
    Taa_DeleteProgram(&taa.camera);
    Taa_DeleteProgram(&taa.resolve);
    Taa_DeleteProgram(&taa.sharpen);
    Taa_DeleteProgram(&taa.debug);
    for (i = 0; i < TE_COUNT; i++)
        Taa_DeleteProgram(&taa.entity[i]);
    if (taa.vao)
        qglDeleteVertexArrays(1, &taa.vao);
    taa.vao = 0;
    taa.glTried = taa.glFailed = taa.targetsFailed = qfalse;
    // a vid_restart starts over
    taa.frontValid = qfalse;
    taa.numEntities = 0;
    taa.lastFrameCount = -1;
}

const char* R_TaaFailure(void) {
    if (taa.glFailed)
        return "its programs did not build (needs OpenGL 3.2, GLSL 1.50)";
    if (taa.targetsFailed)
        return "its render targets could not be made";
    if (!tr.renderFbo)
        return "no render target: needs a vid_restart";
    return NULL;
}

/*
The motion buffer of the last anti-aliased view, for whoever wants it later
in the frame (a motion blur): rg the motion in viewport uv, current minus
previous position; b what it is (0 world, 0.5 entity, 1 view weapon); a the
view distance.  0 when there is none this frame.
*/
GLuint R_TaaMotionTexture(void) {
    return taa.motionReady ? taa.motionTex[taa.cur] : 0;
}

/*
==============================================================================

BACK END

==============================================================================
*/

static void Taa_SetVec4(const taaProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void Taa_SetMat4(const taaProgram_t* p, int u, const mat4_t m) {
    if (p->loc[u] >= 0)
        qglUniformMatrix4fv(p->loc[u], 1, GL_FALSE, m);
}

static void Taa_Bind(int unit, GLuint tex) {
    GL_BindMultiTexture(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

static void Taa_Draw(FBO_t* fbo, const ivec4_t box, int state) {
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(state);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(taa.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

// general 4x4 inverse, column major
static qboolean Taa_Invert(const mat4_t m, mat4_t out) {
    float inv[16], det;
    int i;

    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];

    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0f)
        return qfalse;
    det = 1.0f / det;
    for (i = 0; i < 16; i++)
        out[i] = inv[i] * det;
    return qtrue;
}

static qboolean Taa_ViewWanted(void) {
    const viewParms_t* vp = &backEnd.viewParms;

    return vp->taaView && !vp->isPortal && !vp->targetFbo && !(vp->flags & (VPF_DEPTHSHADOW | VPF_SHADOWMAP)) &&
           !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL) && glState.currentFBO == tr.renderFbo;
}

/*
The motion of one batch of an entity, drawn instead of its stages by
RB_IterateStagesGeneric while backEnd.velocityFill is set.
*/
void RB_TaaMotionStage(const shaderCommands_t* input) {
    const trRefEntity_t* ent = backEnd.currentEntity;
    taaProgram_t* p = &taa.entity[TE_STATIC];
    mat4_t current, prevModel, prev;
    float lerp = 0.0f, prevLerp = 0.0f;

    if (!ent || ent == &tr.worldEntity)
        return;

    if (glState.vertexAnimation && taa.entity[TE_VERTEX_ANIMATION].program) {
        p = &taa.entity[TE_VERTEX_ANIMATION];
        lerp = prevLerp = glState.vertexAttribsInterpolation;
        if (ent->taaPrevValid && ent->taaPrevLerp >= 0.0f)
            prevLerp = ent->taaPrevLerp;
    } else if (glState.boneAnimation && taa.entity[TE_BONE_ANIMATION].program) {
        p = &taa.entity[TE_BONE_ANIMATION];
    }

    // where it was: the camera of the frame before times its matrix then,
    // or now when it was not found (it moved only with the world)
    if (ent->taaPrevValid && ent->e.reType == RT_MODEL) {
        prevModel[0] = ent->taaPrevAxis[0][0];
        prevModel[1] = ent->taaPrevAxis[0][1];
        prevModel[2] = ent->taaPrevAxis[0][2];
        prevModel[3] = 0.0f;
        prevModel[4] = ent->taaPrevAxis[1][0];
        prevModel[5] = ent->taaPrevAxis[1][1];
        prevModel[6] = ent->taaPrevAxis[1][2];
        prevModel[7] = 0.0f;
        prevModel[8] = ent->taaPrevAxis[2][0];
        prevModel[9] = ent->taaPrevAxis[2][1];
        prevModel[10] = ent->taaPrevAxis[2][2];
        prevModel[11] = 0.0f;
        prevModel[12] = ent->taaPrevOrigin[0];
        prevModel[13] = ent->taaPrevOrigin[1];
        prevModel[14] = ent->taaPrevOrigin[2];
        prevModel[15] = 1.0f;
    } else {
        Mat4Copy(backEnd.or.transformMatrix, prevModel);
    }
    Mat4Multiply(backEnd.viewParms.taaPrevViewProj, prevModel, prev);

    // where it is, without the jitter
    Mat4Multiply(taa.projUnjittered, glState.modelview, current);

    GL_UseProgram(p->program);
    Taa_SetMat4(p, TU_MVP, glState.modelviewProjection);
    Taa_SetMat4(p, TU_CURRENTMVP, current);
    Taa_SetMat4(p, TU_PREVMVP, prev);
    if (p->loc[TU_VERTEXLERP] >= 0)
        qglUniform1f(p->loc[TU_VERTEXLERP], lerp);
    if (p->loc[TU_PREVVERTEXLERP] >= 0)
        qglUniform1f(p->loc[TU_PREVVERTEXLERP], prevLerp);
    if (glState.boneAnimation && p->loc[TU_BONEMATRIX] >= 0)
        qglUniformMatrix4fv(p->loc[TU_BONEMATRIX], glState.boneAnimation, GL_FALSE, &glState.boneMatrix[0][0]);
    Taa_SetVec4(p, TU_KIND, (ent->e.renderfx & RF_DEPTHHACK) ? 1.0f : 0.5f, 0.0f, 0.0f, 0.0f);

    // tested against the scene's depth, a hair nearer so it is not lost to precision
    GL_State(0);
    qglEnable(GL_POLYGON_OFFSET_FILL);
    qglPolygonOffset(-1.0f, -2.0f);
    R_DrawElements(input->numIndexes, input->firstIndex);
    qglPolygonOffset(r_offsetFactor->value, r_offsetUnits->value);
    if (!input->shader->polygonOffset)
        qglDisable(GL_POLYGON_OFFSET_FILL);
}

/*
End of the main view in RB_DrawSurfs: the motion buffer.
*/
void RB_TaaMotion(drawSurf_t* drawSurfs, int numDrawSurfs) {
    static drawSurf_t moving[MAX_DRAWSURFS];
    FBO_t* oldFbo = glState.currentFBO;
    const viewParms_t* vp = &backEnd.viewParms;
    mat4_t viewProj, inverse, reproject;
    ivec4_t box;
    int i, n = 0;

    taa.motionReady = taa.resolvePending = qfalse;
    if (!Taa_ViewWanted())
        return;
    if (!Taa_InitGL() || !Taa_EnsureTargets())
        return;

    if (tess.numIndexes)
        RB_EndSurface();

    taa.cur ^= 1;
    if (vp->taaReset) {
        taa.historyValid = qfalse;
        taa.motionValid = qfalse;
    }

    // the depth of the scene, resolved when multisampled
    if (tr.msaaResolveFbo)
        FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_DEPTH_BUFFER_BIT, GL_NEAREST);

    Mat4Copy(vp->projectionMatrix, taa.projUnjittered);
    taa.projUnjittered[8] -= vp->taaJitter[0];
    taa.projUnjittered[9] -= vp->taaJitter[1];

    // the world: from this frame's jittered ndc to the clip space of the frame before
    Mat4Multiply(vp->projectionMatrix, vp->world.modelMatrix, viewProj);
    if (!Taa_Invert(viewProj, inverse))
        return;
    Mat4Multiply(vp->taaPrevViewProj, inverse, reproject);

    box[0] = vp->viewportX;
    box[1] = vp->viewportY;
    box[2] = vp->viewportWidth;
    box[3] = vp->viewportHeight;

    GL_UseProgram(taa.camera.program);
    Taa_SetVec4(&taa.camera, TU_RECT, box[0] / (float)taa.width, box[1] / (float)taa.height, box[2] / (float)taa.width, box[3] / (float)taa.height);
    // the jitter in viewport uv: half its ndc shift, which is minus what was added
    Taa_SetVec4(&taa.camera, TU_JITTER, -0.5f * vp->taaJitter[0], -0.5f * vp->taaJitter[1], vp->projectionMatrix[10], vp->projectionMatrix[14]);
    Taa_SetMat4(&taa.camera, TU_REPROJECT, reproject);
    Taa_Bind(TT_DEPTH, tr.renderDepthImage->texnum);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    Taa_Draw(&taa.motionFbo[taa.cur], box, GLS_DEPTHTEST_DISABLE);

    // the opaque entities over it
    for (i = 0; i < numDrawSurfs && n < MAX_DRAWSURFS; i++) {
        shader_t* shader;
        int entityNum, fogNum, dlighted, pshadowed;

        R_DecomposeSort(drawSurfs[i].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (entityNum == REFENTITYNUM_WORLD || !shader || shader->sort != SS_OPAQUE)
            continue;
        if (backEnd.refdef.entities[entityNum].e.reType != RT_MODEL)
            continue;
        moving[n++] = drawSurfs[i];
    }

    if (n) {
        GL_Cull(CT_FRONT_SIDED);
        backEnd.depthFill = qtrue;
        backEnd.velocityFill = qtrue;
        RB_RenderDrawSurfList(moving, n);
        backEnd.velocityFill = qfalse;
        backEnd.depthFill = qfalse;
    }

    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);
    FBO_Bind(oldFbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);

    taa.cameraMove = vp->taaCameraMove;
    taa.motionReady = qtrue;
    taa.resolvePending = qtrue;
}

/*
RB_PostProcess, before the tone mapping: the resolve and the sharpening.
*/
void RB_Taa(FBO_t* fbo, ivec4_t box) {
    float feedback, sharpen;
    vec4_t rect;
    int debug = r_taaDebug->integer;

    if (!taa.resolvePending)
        return;
    taa.resolvePending = qfalse;
    if (!fbo || (fbo != tr.renderFbo && fbo != tr.msaaResolveFbo) || !tr.renderImage)
        return;
    if (box[2] <= 0 || box[3] <= 0)
        return;

    VectorSet4(rect, box[0] / (float)taa.width, box[1] / (float)taa.height, box[2] / (float)taa.width, box[3] / (float)taa.height);
    feedback = Com_Clamp(0.5f, 0.98f, r_taaFeedback->value);
    sharpen = Com_Clamp(0.0f, 1.0f, r_taaSharpen->value);

    /* 1: the new frame into the history */
    GL_UseProgram(taa.resolve.program);
    Taa_SetVec4(&taa.resolve, TU_RECT, rect[0], rect[1], rect[2], rect[3]);
    Taa_SetVec4(&taa.resolve, TU_TEXEL, 1.0f / taa.width, 1.0f / taa.height, box[2], box[3]);
    Taa_SetVec4(&taa.resolve, TU_PARAMS, feedback, taa.historyValid ? 1.0f : 0.0f, taa.motionValid ? 1.0f : 0.0f, taa.cameraMove);
    // the view weapon follows the camera with its own sway: keep less of it
    Taa_SetVec4(&taa.resolve, TU_PARAMS2, MIN(feedback, 0.75f), 0.25f, 0.0f, 0.0f);
    Taa_Bind(TT_CURRENT, tr.renderImage->texnum);
    Taa_Bind(TT_HISTORY, taa.historyTex[taa.cur ^ 1]);
    Taa_Bind(TT_VELOCITY, taa.motionTex[taa.cur]);
    Taa_Bind(TT_PREVVELOCITY, taa.motionTex[taa.cur ^ 1]);
    Taa_Draw(&taa.historyFbo[taa.cur], box, GLS_DEPTHTEST_DISABLE);

    /* 2: back into the scene, sharpened */
    if (debug == 1 || debug == 2) {
        GL_UseProgram(taa.debug.program);
        Taa_SetVec4(&taa.debug, TU_RECT, rect[0], rect[1], rect[2], rect[3]);
        Taa_SetVec4(&taa.debug, TU_TEXEL, 1.0f / taa.width, 1.0f / taa.height, box[2], box[3]);
        Taa_SetVec4(&taa.debug, TU_PARAMS, debug, 0.0f, 0.0f, 0.0f);
        Taa_Bind(TT_VELOCITY, taa.motionTex[taa.cur]);
        Taa_Draw(fbo, box, GLS_DEPTHTEST_DISABLE);
    } else {
        GL_UseProgram(taa.sharpen.program);
        Taa_SetVec4(&taa.sharpen, TU_RECT, rect[0], rect[1], rect[2], rect[3]);
        Taa_SetVec4(&taa.sharpen, TU_TEXEL, 1.0f / taa.width, 1.0f / taa.height, box[2], box[3]);
        Taa_SetVec4(&taa.sharpen, TU_PARAMS, sharpen, 0.0f, 0.0f, 0.0f);
        Taa_Bind(TT_CURRENT, taa.historyTex[taa.cur]);
        Taa_Draw(fbo, box, GLS_DEPTHTEST_DISABLE);
    }

    taa.historyValid = qtrue;
    taa.motionValid = qtrue;
    // the motion buffer stays readable (R_TaaMotionTexture) until the next view
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
}

/*
RB_SwapBuffers: the frame is over.
*/
void RB_TaaEndFrame(void) {
    taa.motionReady = qfalse;
    taa.resolvePending = qfalse;
}
