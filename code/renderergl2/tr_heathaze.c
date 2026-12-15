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

// Heat over lava: the air shimmers, and a murky smoke hangs over it.
//
// The game finds the lava of the map and sends a box of hot air over each
// pool every frame, as an RT_SHOCKWAVE refEntity with frame 2 (see
// tr_types.h): the pool's footprint, the height of its surface, how high
// the heat reaches, and how strong the shimmer and how thick the smoke are.
// Nothing is drawn for it; the boxes travel to the back end with the scene
// and feed two screen passes:
//
//   smoke   before tone mapping, a short ray march through the boxes along
//           each pixel's view ray, up to the scene depth: smoke that is
//           thick and lit orange from below just over the lava, thinner and
//           darker up high.  Blended over the scene, nothing copied.
//   haze    after tone mapping, next to the shock waves and through the same
//           scratch copy: each pixel's ray is cut to the part inside the
//           hot air in front of what it sees, the heat along that part
//           (strong near the surface, none at the top) says how far the
//           image is pushed, and slow rising ripples anchored in the world
//           say which way.  Only the air between the camera and the scene
//           counts, so the view weapon (a few units away) never bends and
//           the HUD, drawn later, is never touched.
//
// Both passes cover only the part of the screen the boxes in view do.

#include <SDL3/SDL.h>

#include "tr_local.h"

cvar_t* r_heatHaze;
cvar_t* r_heatHazeStrength;
cvar_t* r_heatHazeProfile;

static heatVolume_t pendingVolumes[MAX_HEATVOLUMES];
static int numPendingVolumes;

#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif

// GPU timing of each pass, without waiting on the GPU.
#define HEAT_QUERIES 4
#define HEAT_SAMPLES 512

typedef struct {
    const char* name;
    GLuint queries[HEAT_QUERIES];
    qboolean pending[HEAT_QUERIES];
    int index;
    float samples[HEAT_SAMPLES];
    int frames;
} heatTimer_t;

static heatTimer_t smokeTimer = {"lava smoke"};

/*
The billows of the lava smoke: value noise (a random value at each point of
an integer lattice, blended with the smoothstep between them) that repeats
every LAVA_NOISE_PERIOD lattice cells, baked into a 3D texture with
LAVA_NOISE_RES texels across each cell.  One filtered read in place of the
eight hashes and seven blends of each march step.  The lattice is 96 units
wide, so the pattern repeats every 3072 units.
*/
#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#define LAVA_NOISE_PERIOD 32
#define LAVA_NOISE_RES 4
#define LAVA_NOISE_SIZE (LAVA_NOISE_PERIOD * LAVA_NOISE_RES)
#define LAVA_NOISE_TMU 1

typedef void(APIENTRY* heatTexImage3D_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);

static GLuint lavaNoiseTex;
static qboolean lavaNoiseFailed;
static heatTimer_t hazeTimer = {"heat haze"};

static int RB_HeatCompareFloats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;

    return x < y ? -1 : (x > y ? 1 : 0);
}

void R_HeatHazeInit(void) {
    r_heatHaze = ri.Cvar_Get("r_heatHaze", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_heatHaze, "Shimmer of the hot air over lava: strong just above the surface, gone a couple of hundred units up.\n0 off, 1 always, 2 only while a demo is playing.\nSwitches on at any time with r_hdr 1; without it, a vid_restart if no other scene pass was on when the renderer started.\nThe smoke over lava is cg_lavaSmoke.");

    r_heatHazeStrength = ri.Cvar_Get("r_heatHazeStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_heatHazeStrength, "How far the hot air over lava bends the view, 0 to 4.");

    r_heatHazeProfile = ri.Cvar_Get("r_heatHazeProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_heatHazeProfile, "Print the GPU time of the heat haze and lava smoke passes, over this many frames that drew them.");

    numPendingVolumes = 0;
}

static void RB_HeatTimerFree(heatTimer_t* t) {
    if (t->queries[0]) {
        qglDeleteQueries(HEAT_QUERIES, t->queries);
    }
    Com_Memset(t->queries, 0, sizeof(t->queries));
    Com_Memset(t->pending, 0, sizeof(t->pending));
    t->index = 0;
    t->frames = 0;
}

void R_HeatHazeShutdown(void) {
    RB_HeatTimerFree(&smokeTimer);
    RB_HeatTimerFree(&hazeTimer);
    if (lavaNoiseTex) {
        qglDeleteTextures(1, &lavaNoiseTex);
    }
    lavaNoiseTex = 0;
    lavaNoiseFailed = qfalse;
}

// The value of the shader's old hash at a lattice point, so the noise keeps
// the spread of values it had.
static float RB_LavaNoiseHash(int x, int y, int z) {
    float p[3], a, b, c;
    int i;

    p[0] = x;
    p[1] = y;
    p[2] = z;
    for (i = 0; i < 3; i++) {
        p[i] = p[i] * 0.3183099f + 0.1f;
        p[i] = (p[i] - (float)floor(p[i])) * 17.0f;
    }
    a = p[0] * p[1] * p[2] * (p[0] + p[1] + p[2]);
    b = a - (float)floor(a);
    c = b < 0.0f ? 0.0f : b;
    return c;
}

static qboolean RB_LavaNoiseTexture(void) {
    heatTexImage3D_t texImage3D;
    float* lattice;
    byte* texels;
    float w[LAVA_NOISE_RES];
    int x, y, z, i, j, k;

    if (lavaNoiseTex) {
        return qtrue;
    }
    if (lavaNoiseFailed) {
        return qfalse;
    }
    lavaNoiseFailed = qtrue;
    texImage3D = (heatTexImage3D_t)SDL_GL_GetProcAddress("glTexImage3D");
    if (!texImage3D) {
        return qfalse;
    }

    lattice = ri.Hunk_AllocateTempMemory(sizeof(float) * LAVA_NOISE_PERIOD * LAVA_NOISE_PERIOD * LAVA_NOISE_PERIOD);
    texels = ri.Hunk_AllocateTempMemory(LAVA_NOISE_SIZE * LAVA_NOISE_SIZE * LAVA_NOISE_SIZE);
    for (z = 0; z < LAVA_NOISE_PERIOD; z++)
        for (y = 0; y < LAVA_NOISE_PERIOD; y++)
            for (x = 0; x < LAVA_NOISE_PERIOD; x++)
                lattice[(z * LAVA_NOISE_PERIOD + y) * LAVA_NOISE_PERIOD + x] = RB_LavaNoiseHash(x, y, z);
    // texel centres sit at (i + 0.5) / LAVA_NOISE_RES into a cell
    for (i = 0; i < LAVA_NOISE_RES; i++) {
        float f = (i + 0.5f) / LAVA_NOISE_RES;
        w[i] = f * f * (3.0f - 2.0f * f);
    }
    for (z = 0; z < LAVA_NOISE_PERIOD; z++) {
        int z1 = (z + 1) % LAVA_NOISE_PERIOD;
        for (y = 0; y < LAVA_NOISE_PERIOD; y++) {
            int y1 = (y + 1) % LAVA_NOISE_PERIOD;
            for (x = 0; x < LAVA_NOISE_PERIOD; x++) {
                int x1 = (x + 1) % LAVA_NOISE_PERIOD;
#define L(a, b, c) lattice[((c) * LAVA_NOISE_PERIOD + (b)) * LAVA_NOISE_PERIOD + (a)]
                float c000 = L(x, y, z), c100 = L(x1, y, z), c010 = L(x, y1, z), c110 = L(x1, y1, z);
                float c001 = L(x, y, z1), c101 = L(x1, y, z1), c011 = L(x, y1, z1), c111 = L(x1, y1, z1);
#undef L
                for (k = 0; k < LAVA_NOISE_RES; k++) {
                    for (j = 0; j < LAVA_NOISE_RES; j++) {
                        for (i = 0; i < LAVA_NOISE_RES; i++) {
                            float a0 = c000 + (c100 - c000) * w[i], a1 = c010 + (c110 - c010) * w[i];
                            float b0 = c001 + (c101 - c001) * w[i], b1 = c011 + (c111 - c011) * w[i];
                            float a = a0 + (a1 - a0) * w[j], b = b0 + (b1 - b0) * w[j];
                            float v = a + (b - a) * w[k];
                            int tx = x * LAVA_NOISE_RES + i, ty = y * LAVA_NOISE_RES + j, tz = z * LAVA_NOISE_RES + k;
                            texels[(tz * LAVA_NOISE_SIZE + ty) * LAVA_NOISE_SIZE + tx] = (byte)(v * 255.0f + 0.5f);
                        }
                    }
                }
            }
        }
    }

    qglGenTextures(1, &lavaNoiseTex);
    qglBindMultiTextureEXT(GL_TEXTURE0 + LAVA_NOISE_TMU, GL_TEXTURE_3D, lavaNoiseTex);
    // glTexImage3D has no DSA form in the loader: point the active unit at
    // the texture for the calls.  With real DSA the renderer leaves the
    // active unit at 0, so put it back (as tr_smoke.c does).
    if (glRefConfig.directStateAccess) {
        qglActiveTexture(GL_TEXTURE0 + LAVA_NOISE_TMU);
    }
    qglTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    qglTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    qglTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_REPEAT);
    texImage3D(GL_TEXTURE_3D, 0, GL_R8, LAVA_NOISE_SIZE, LAVA_NOISE_SIZE, LAVA_NOISE_SIZE, 0, GL_RED, GL_UNSIGNED_BYTE, texels);
    qglBindTexture(GL_TEXTURE_3D, 0);
    if (glRefConfig.directStateAccess) {
        qglActiveTexture(GL_TEXTURE0);
    }
    ri.Hunk_FreeTempMemory(texels);
    ri.Hunk_FreeTempMemory(lattice);
    lavaNoiseFailed = qfalse;
    return qtrue;
}

/*
Called for an RT_SHOCKWAVE refEntity with frame 2 in place of adding it to
the scene.
*/
void R_AddHeatVolume(const refEntity_t* ent) {
    heatVolume_t* v;
    int k;

    if (numPendingVolumes >= MAX_HEATVOLUMES) {
        return;
    }
    if (!(ent->oldorigin[0] > ent->origin[0]) || !(ent->oldorigin[1] > ent->origin[1]) || !(ent->oldorigin[2] > ent->origin[2])) {
        return;
    }
    if (!(ent->shaderTexCoord[0] > 0.0f) && !(ent->shaderTexCoord[1] > 0.0f)) {
        return;
    }

    v = &pendingVolumes[numPendingVolumes++];
    VectorCopy(ent->origin, v->mins);
    VectorCopy(ent->oldorigin, v->maxs);
    v->haze = Com_Clamp(0.0f, 4.0f, ent->shaderTexCoord[0]);
    v->smoke = Com_Clamp(0.0f, 4.0f, ent->shaderTexCoord[1]);
    for (k = 0; k < 3; k++) {
        v->color[k] = ent->shaderRGBA[k] / 255.0f;
    }
    v->soft = ent->radius > 0.0f ? ent->radius : 32.0f;
}

void R_TakeHeatVolumes(trRefdef_t* refdef) {
    if (!(refdef->rdflags & RDF_NOWORLDMODEL)) {
        refdef->numHeatVolumes = numPendingVolumes;
        Com_Memcpy(refdef->heatVolumes, pendingVolumes, numPendingVolumes * sizeof(pendingVolumes[0]));
    } else {
        refdef->numHeatVolumes = 0;
    }
    numPendingVolumes = 0;
}

void R_ClearHeatVolumes(void) {
    numPendingVolumes = 0;
}

static qboolean RB_HeatTimerBegin(heatTimer_t* t) {
    GLuint elapsed;
    int i;

    if (r_heatHazeProfile->integer <= 0 || !glRefConfig.occlusionQuery) {
        return qfalse;
    }
    if (!t->queries[0]) {
        qglGenQueries(HEAT_QUERIES, t->queries);
    }

    for (i = 0; i < HEAT_QUERIES; i++) {
        GLint available = 0;

        if (!t->pending[i]) {
            continue;
        }
        qglGetQueryObjectiv(t->queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) {
            continue;
        }
        qglGetQueryObjectuiv(t->queries[i], GL_QUERY_RESULT, &elapsed);
        t->pending[i] = qfalse;
        if (t->frames < HEAT_SAMPLES) {
            t->samples[t->frames++] = elapsed / 1.0e6f;
        }
    }

    if (t->frames >= MIN(r_heatHazeProfile->integer, HEAT_SAMPLES)) {
        qsort(t->samples, t->frames, sizeof(t->samples[0]), RB_HeatCompareFloats);
        ri.Printf(PRINT_ALL, "%s: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames (%dx%d)\n", t->name,
                  t->samples[0], t->samples[t->frames / 2], t->samples[t->frames - 1], t->frames,
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        t->frames = 0;
    }

    if (t->pending[t->index]) {
        return qfalse;
    }
    qglBeginQuery(GL_TIME_ELAPSED, t->queries[t->index]);
    return qtrue;
}

static void RB_HeatTimerEnd(heatTimer_t* t) {
    qglEndQuery(GL_TIME_ELAPSED);
    t->pending[t->index] = qtrue;
    t->index = (t->index + 1) % HEAT_QUERIES;
}

/*
The part of the view, in pixels, a box can cover: its corners projected,
or all of it when the camera is in or next to the box.  Returns qfalse when
it is behind the camera or off screen.
*/
static qboolean RB_HeatVolumeBox(const vec3_t mins, const vec3_t maxs, float tanX, float tanY, ivec4_t view, ivec4_t out) {
    float x0 = 1.0e9f, y0 = 1.0e9f, x1 = -1.0e9f, y1 = -1.0e9f;
    int i, behind = 0;

    for (i = 0; i < 8; i++) {
        vec3_t p, rel;
        float depth, cx, cy;

        p[0] = (i & 1) ? maxs[0] : mins[0];
        p[1] = (i & 2) ? maxs[1] : mins[1];
        p[2] = (i & 4) ? maxs[2] : mins[2];
        VectorSubtract(p, backEnd.viewParms.or.origin, rel);
        depth = DotProduct(rel, backEnd.viewParms.or.axis[0]);
        if (depth < 4.0f) {
            // A corner behind the camera: the box may cover anything.
            behind++;
            continue;
        }
        cx = -DotProduct(rel, backEnd.viewParms.or.axis[1]) / (depth * tanX);
        cy = DotProduct(rel, backEnd.viewParms.or.axis[2]) / (depth * tanY);
        x0 = MIN(x0, cx);
        x1 = MAX(x1, cx);
        y0 = MIN(y0, cy);
        y1 = MAX(y1, cy);
    }

    if (behind == 8) {
        return qfalse;
    }
    if (behind) {
        x0 = y0 = -1.0f;
        x1 = y1 = 1.0f;
    }
    if (x1 < -1.0f || x0 > 1.0f || y1 < -1.0f || y0 > 1.0f) {
        return qfalse;
    }
    x0 = MAX(x0, -1.0f);
    y0 = MAX(y0, -1.0f);
    x1 = MIN(x1, 1.0f);
    y1 = MIN(y1, 1.0f);

    out[0] = view[0] + (int)floor((x0 + 1.0f) * 0.5f * view[2]) - 2;
    out[1] = view[1] + (int)floor((y0 + 1.0f) * 0.5f * view[3]) - 2;
    out[2] = view[0] + (int)ceil((x1 + 1.0f) * 0.5f * view[2]) + 2;
    out[3] = view[1] + (int)ceil((y1 + 1.0f) * 0.5f * view[3]) + 2;
    out[0] = MAX(out[0], view[0]);
    out[1] = MAX(out[1], view[1]);
    out[2] = MIN(out[2], view[0] + view[2]);
    out[3] = MIN(out[3], view[1] + view[3]);
    return out[2] > out[0] && out[3] > out[1];
}

/*
Packs the boxes in view that the pass wants (smoke or haze) and the screen
area they cover together.  Returns how many.
*/
static int RB_GatherHeatVolumes(qboolean smoke, float tanX, float tanY, ivec4_t view, mat4_t* out, ivec4_t area) {
    int i, n = 0;

    for (i = 0; i < backEnd.refdef.numHeatVolumes && n < MAX_HEATVOLUMES; i++) {
        const heatVolume_t* v = &backEnd.refdef.heatVolumes[i];
        ivec4_t one;

        if (smoke ? v->smoke <= 0.0f : v->haze <= 0.0f) {
            continue;
        }
        if (!RB_HeatVolumeBox(v->mins, v->maxs, tanX, tanY, view, one)) {
            continue;
        }
        if (!n) {
            area[0] = one[0];
            area[1] = one[1];
            area[2] = one[2];
            area[3] = one[3];
        } else {
            area[0] = MIN(area[0], one[0]);
            area[1] = MIN(area[1], one[1]);
            area[2] = MAX(area[2], one[2]);
            area[3] = MAX(area[3], one[3]);
        }

        // column 0: mins, the height the heat reaches above the surface;
        // column 1: maxs, strength; column 2: colour, soft edge.
        VectorSet4(&out[n][0], v->mins[0], v->mins[1], v->mins[2], v->maxs[2] - v->mins[2]);
        VectorSet4(&out[n][4], v->maxs[0], v->maxs[1], v->maxs[2], smoke ? v->smoke : v->haze);
        VectorSet4(&out[n][8], v->color[0], v->color[1], v->color[2], v->soft);
        VectorSet4(&out[n][12], 0.0f, 0.0f, 0.0f, 0.0f);
        n++;
    }
    if (n) {
        area[2] -= area[0];
        area[3] -= area[1];
    }
    return n;
}

static void RB_HeatSetCommonUniforms(shaderProgram_t* sp, FBO_t* fbo, ivec4_t box, float tanX, float tanY, int count, float param) {
    vec4_t viewInfo, rect, params;
    vec3_t left, up;

    VectorScale(backEnd.viewParms.or.axis[1], tanX, left);
    VectorScale(backEnd.viewParms.or.axis[2], tanY, up);

    VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
               (float)fmod(backEnd.refdef.floatTime, 1000.0), 0.0f);
    VectorSet4(rect, box[0] / (float)fbo->width, box[1] / (float)fbo->height,
               fbo->width / (float)box[2], fbo->height / (float)box[3]);
    VectorSet4(params, (float)count, param, (float)box[3], 0.0f);

    GLSL_SetUniformVec4(sp, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(sp, UNIFORM_EFFECTRECT, rect);
    GLSL_SetUniformVec4(sp, UNIFORM_EFFECTPARAMS, params);
    GLSL_SetUniformVec3(sp, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
    GLSL_SetUniformVec3(sp, UNIFORM_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    GLSL_SetUniformVec3(sp, UNIFORM_VIEWLEFT, left);
    GLSL_SetUniformVec3(sp, UNIFORM_VIEWUP, up);
}

// The volume list is an array, which the uniform table does not cover: set
// it by hand on the bound program.
static void RB_HeatSetVolumes(shaderProgram_t* sp, GLuint* program, GLint* location, const mat4_t* volumes, int count) {
    GLSL_BindProgram(sp);
    if (*program != sp->program) {
        *program = sp->program;
        *location = qglGetUniformLocation(*program, "u_Volumes");
    }
    if (*location >= 0) {
        qglUniformMatrix4fv(*location, count, GL_FALSE, &volumes[0][0]);
    }
}

static qboolean RB_HeatViewUsable(FBO_t* fbo, ivec4_t box) {
    if (!fbo || !backEnd.refdef.numHeatVolumes || !tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL)) {
        return qfalse;
    }
    // Only the view that ends up on screen.
    if (backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo || box[2] <= 0 || box[3] <= 0) {
        return qfalse;
    }
    return qtrue;
}

/*
Smoke over lava, in the scene-referred image: before tone mapping.
*/
void RB_LavaSmoke(FBO_t* fbo, ivec4_t box) {
    static GLuint volumesProgram, noiseProgram;
    static GLint volumesLocation = -1;
    qboolean noise;
    mat4_t volumes[MAX_HEATVOLUMES];
    vec4_t corners;
    ivec4_t area;
    float tanX, tanY;
    qboolean timing;
    int count;

    if (!RB_HeatViewUsable(fbo, box) || !tr.lavaSmokeShader.program || !tr.renderDepthImage) {
        return;
    }

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    count = RB_GatherHeatVolumes(qtrue, tanX, tanY, box, volumes, area);
    if (!count) {
        return;
    }

    noise = RB_LavaNoiseTexture();
    timing = RB_HeatTimerBegin(&smokeTimer);

    // y: 1 when the noise comes from the texture
    RB_HeatSetCommonUniforms(&tr.lavaSmokeShader, fbo, box, tanX, tanY, count, noise ? 1.0f : 0.0f);
    RB_HeatSetVolumes(&tr.lavaSmokeShader, &volumesProgram, &volumesLocation, volumes, count);
    if (noise) {
        if (noiseProgram != tr.lavaSmokeShader.program) {
            GLint location = qglGetUniformLocation(tr.lavaSmokeShader.program, "u_NoiseMap");
            noiseProgram = tr.lavaSmokeShader.program;
            if (location >= 0) {
                qglUniform1i(location, LAVA_NOISE_TMU);
            }
        }
        qglBindMultiTextureEXT(GL_TEXTURE0 + LAVA_NOISE_TMU, GL_TEXTURE_3D, lavaNoiseTex);
    }

    // Read the depth, add the smoke's light and cover the scene by its
    // opacity; the alpha channel stays as it is (screen capture reads it).
    corners[0] = area[0] / (float)fbo->width;
    corners[1] = (area[1] + area[3]) / (float)fbo->height;
    corners[2] = (area[0] + area[2]) / (float)fbo->width;
    corners[3] = area[1] / (float)fbo->height;
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);
    FBO_BlitFromTexture(tr.renderDepthImage, corners, NULL, fbo, area, &tr.lavaSmokeShader, NULL,
                        GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    GL_State(GLS_DEFAULT);
    if (noise) {
        qglBindMultiTextureEXT(GL_TEXTURE0 + LAVA_NOISE_TMU, GL_TEXTURE_3D, 0);
    }

    if (timing) {
        RB_HeatTimerEnd(&smokeTimer);
    }
}

/*
The shimmer, in the display-referred image: after tone mapping, through the
scratch copy, like the shock waves.
*/
void RB_HeatHaze(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    static GLuint volumesProgram;
    static GLint volumesLocation = -1;
    mat4_t volumes[MAX_HEATVOLUMES];
    ivec4_t area;
    float tanX, tanY, strength, maxPixels;
    qboolean timing;
    int count;

    if (!R_EffectActive(r_heatHaze) || !RB_HeatViewUsable(fbo, box)) {
        return;
    }
    if (!tr.screenScratchFbo || !tr.heatHazeShader.program || !tr.renderDepthImage) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_heatHaze needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    strength = Com_Clamp(0.0f, 4.0f, r_heatHazeStrength->value);
    if (strength <= 0.0f) {
        return;
    }

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    count = RB_GatherHeatVolumes(qfalse, tanX, tanY, box, volumes, area);
    if (!count) {
        return;
    }

    timing = RB_HeatTimerBegin(&hazeTimer);

    // The largest push, in pixels: about 3 at 1440 lines, at strength 1.
    maxPixels = 0.0022f * box[3] * strength;

    RB_HeatSetCommonUniforms(&tr.heatHazeShader, fbo, box, tanX, tanY, count, maxPixels);
    RB_HeatSetVolumes(&tr.heatHazeShader, &volumesProgram, &volumesLocation, volumes, count);
    GL_BindToTMU(tr.renderDepthImage, TB_LIGHTMAP);

    FBO_Blit(fbo, area, NULL, tr.screenScratchFbo, area, &tr.heatHazeShader, NULL, 0);
    FBO_FastBlit(tr.screenScratchFbo, area, fbo, area, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    if (timing) {
        RB_HeatTimerEnd(&hazeTimer);
    }
}
