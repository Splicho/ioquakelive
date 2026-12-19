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

// Shock waves.
//
// The game adds an RT_SHOCKWAVE refEntity for every explosion that is still
// rippling.  Such entities are not drawn: they are set aside here, travel to
// the back end with the scene, and after tone mapping they bend the finished
// image in a thin ring around each blast (or, for a heat shimmer, in a small
// disc).  All the waves in view go in one pass over the part of the screen
// they cover together, through the same scratch copy water refraction uses,
// and the scene depth keeps whatever stands in front of a blast (the view
// weapon, a pillar) out of it.
//
// A rail shot can bend the view along its whole line instead (cg_railStyle 3
// and 6): a cone of shocked air, or a thin tear (RT_SHOCKWAVE frames 3 and 4).
// They go in the same pass and the same list as the rings.
//
// The game owns the timing: it sends the ring's current radius and an already
// faded strength, so the waves follow game time, timescale and demo playback
// without the renderer knowing about any of them.

#include "tr_local.h"

cvar_t* r_shockwave;
cvar_t* r_shockwaveStrength;
cvar_t* r_shockwaveProfile;

static shockwave_t pendingWaves[MAX_SHOCKWAVES];
static int numPendingWaves;

#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif

#define SHOCKWAVE_QUERIES 4

static GLuint timerQueries[SHOCKWAVE_QUERIES];
static qboolean timerPending[SHOCKWAVE_QUERIES];
static int timerDrawn[SHOCKWAVE_QUERIES];
static int timerIndex;
#define SHOCKWAVE_SAMPLES 512

static float timerSamples[SHOCKWAVE_SAMPLES];
static int timerFrames, timerWaves;

static int RB_CompareFloats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;

    return x < y ? -1 : (x > y ? 1 : 0);
}

void R_ShockwaveInit(void) {
    r_shockwave = ri.Cvar_Get("r_shockwave", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_shockwave, "Bend the view in an expanding ring around explosions and rail impacts.\n0 off, 1 always, 2 only while a demo is playing.\nSwitches on at any time with r_hdr 1; without it, a vid_restart if no other scene pass was on when the renderer started.");

    r_shockwaveStrength = ri.Cvar_Get("r_shockwaveStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_shockwaveStrength, "How far shock waves bend the view, 0 to 3. 1 is a clear but not cartoonish ripple.");

    r_shockwaveProfile = ri.Cvar_Get("r_shockwaveProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_shockwaveProfile, "Print the GPU time the shock wave passes take, averaged over this many frames that had waves.");

    numPendingWaves = 0;
    Com_Memset(timerPending, 0, sizeof(timerPending));
    timerQueries[0] = 0;
}

void R_ShockwaveShutdown(void) {
    if (timerQueries[0]) {
        qglDeleteQueries(SHOCKWAVE_QUERIES, timerQueries);
        timerQueries[0] = 0;
    }
}

/*
Called for an RT_SHOCKWAVE refEntity in place of adding it to the scene.
*/
void R_AddShockwave(const refEntity_t* ent) {
    shockwave_t* wave;

    if (numPendingWaves >= MAX_SHOCKWAVES) {
        return;
    }
    if (!(ent->radius > 0.0f) || !(ent->width > 0.0f) || !(ent->shaderTexCoord[0] > 0.0f)) {
        return;
    }

    wave = &pendingWaves[numPendingWaves++];
    VectorCopy(ent->origin, wave->origin);
    wave->radius = ent->radius;
    wave->width = ent->width;
    wave->strength = MIN(ent->shaderTexCoord[0], 1.0f);
    switch (ent->frame) {
        case 1:
            wave->kind = 1;
            break;
        case 3:
            wave->kind = 2;
            break;
        case 4:
            wave->kind = 3;
            break;
        default:
            wave->kind = 0;
            break;
    }
    VectorCopy(ent->oldorigin, wave->end);
    wave->front = ent->shaderTexCoord[1];
    VectorSet(wave->tint, ent->shaderRGBA[0] / 255.0f, ent->shaderRGBA[1] / 255.0f, ent->shaderRGBA[2] / 255.0f);
}

/*
Hands the waves added since the last scene to the scene being set up.
*/
void R_TakeShockwaves(trRefdef_t* refdef) {
    if (R_EffectActive(r_shockwave) && !(refdef->rdflags & RDF_NOWORLDMODEL)) {
        refdef->numShockwaves = numPendingWaves;
        Com_Memcpy(refdef->shockwaves, pendingWaves, numPendingWaves * sizeof(pendingWaves[0]));
    } else {
        refdef->numShockwaves = 0;
    }
    numPendingWaves = 0;
}

void R_ClearShockwaves(void) {
    numPendingWaves = 0;
}

static void RB_ShockwaveTimerBegin(void) {
    GLuint elapsed;
    int i;

    if (!timerQueries[0]) {
        qglGenQueries(SHOCKWAVE_QUERIES, timerQueries);
    }

    // Collect whatever finished, without waiting on the GPU.
    for (i = 0; i < SHOCKWAVE_QUERIES; i++) {
        GLint available = 0;

        if (!timerPending[i]) {
            continue;
        }
        qglGetQueryObjectiv(timerQueries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) {
            continue;
        }
        qglGetQueryObjectuiv(timerQueries[i], GL_QUERY_RESULT, &elapsed);
        timerPending[i] = qfalse;

        // Waves all off screen: nothing was drawn, nothing to learn.
        if (timerDrawn[i] && timerFrames < SHOCKWAVE_SAMPLES) {
            timerSamples[timerFrames++] = elapsed / 1.0e6f;
        }
    }

    // Other programs on the same GPU stretch some samples: the best and the
    // median say more than the average.
    if (timerFrames >= MIN(r_shockwaveProfile->integer, SHOCKWAVE_SAMPLES)) {
        qsort(timerSamples, timerFrames, sizeof(timerSamples[0]), RB_CompareFloats);
        ri.Printf(PRINT_ALL, "shockwave: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames, %d waves in the last (%dx%d)\n",
                  timerSamples[0], timerSamples[timerFrames / 2], timerSamples[timerFrames - 1], timerFrames, timerWaves,
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        timerFrames = 0;
    }

    if (timerPending[timerIndex]) {
        // Every query still in flight: skip timing this frame.
        timerIndex = -1;
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, timerQueries[timerIndex]);
}

static void RB_ShockwaveTimerEnd(int numWaves) {
    if (timerIndex < 0) {
        timerIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    timerPending[timerIndex] = qtrue;
    timerDrawn[timerIndex] = numWaves;
    timerIndex = (timerIndex + 1) % SHOCKWAVE_QUERIES;
    timerWaves = numWaves;
}

/*
The part of the view, in pixels, that a wave can change.  Returns qfalse when
it is off screen or behind the camera.
*/
static qboolean RB_ShockwaveBox(const vec3_t origin, float depth, float extent, float tanX, float tanY, ivec4_t view, ivec4_t out) {
    vec3_t rel;
    float cx, cy, ex, ey;
    int x0, y0, x1, y1;

    VectorSubtract(origin, backEnd.viewParms.or.origin, rel);

    // A blast this close covers the whole view anyway.
    if (depth < extent) {
        out[0] = view[0];
        out[1] = view[1];
        out[2] = view[2];
        out[3] = view[3];
        return depth > 0.0f;
    }

    cx = -DotProduct(rel, backEnd.viewParms.or.axis[1]) / (depth * tanX);
    cy = DotProduct(rel, backEnd.viewParms.or.axis[2]) / (depth * tanY);
    ex = extent / (depth * tanX);
    ey = extent / (depth * tanY);

    x0 = view[0] + (int)floor((cx - ex + 1.0f) * 0.5f * view[2]) - 2;
    x1 = view[0] + (int)ceil((cx + ex + 1.0f) * 0.5f * view[2]) + 2;
    y0 = view[1] + (int)floor((cy - ey + 1.0f) * 0.5f * view[3]) - 2;
    y1 = view[1] + (int)ceil((cy + ey + 1.0f) * 0.5f * view[3]) + 2;

    x0 = MAX(x0, view[0]);
    y0 = MAX(y0, view[1]);
    x1 = MIN(x1, view[0] + view[2]);
    y1 = MIN(y1, view[1] + view[3]);

    if (x1 <= x0 || y1 <= y0) {
        return qfalse;
    }

    out[0] = x0;
    out[1] = y0;
    out[2] = x1 - x0;
    out[3] = y1 - y0;
    return qtrue;
}

/*
The same for a wave along a line: the part of the view between its two ends,
the end behind the camera (if any) brought forward along the line.  depth
is set to that of its nearest point in view.
*/
static qboolean RB_ShockwaveLineBox(const shockwave_t* wave, float tanX, float tanY, ivec4_t view, ivec4_t out, float* depth) {
    const float nearDepth = 8.0f;
    vec3_t ends[2], rel;
    float d[2], extent, f, minX, maxX, minY, maxY;
    int i, x0, y0, x1, y1;

    VectorCopy(wave->origin, ends[0]);
    VectorCopy(wave->end, ends[1]);
    for (i = 0; i < 2; i++) {
        VectorSubtract(ends[i], backEnd.viewParms.or.origin, rel);
        d[i] = DotProduct(rel, backEnd.viewParms.or.axis[0]);
    }
    if (d[0] < nearDepth && d[1] < nearDepth) {
        return qfalse;
    }
    for (i = 0; i < 2; i++) {
        if (d[i] < nearDepth) {
            // slide this end along the line until it is in front
            f = (nearDepth - d[i]) / (d[!i] - d[i]);
            ends[i][0] += (ends[!i][0] - ends[i][0]) * f;
            ends[i][1] += (ends[!i][1] - ends[i][1]) * f;
            ends[i][2] += (ends[!i][2] - ends[i][2]) * f;
            d[i] = nearDepth;
        }
    }
    *depth = MIN(d[0], d[1]);

    extent = wave->radius + 3.0f * wave->width;
    if (*depth < extent) {
        // right next to the camera: it can reach anywhere
        Com_Memcpy(out, view, sizeof(ivec4_t));
        return qtrue;
    }

    minX = minY = 1.0e9f;
    maxX = maxY = -1.0e9f;
    for (i = 0; i < 2; i++) {
        float cx, cy, ex, ey;

        VectorSubtract(ends[i], backEnd.viewParms.or.origin, rel);
        cx = -DotProduct(rel, backEnd.viewParms.or.axis[1]) / (d[i] * tanX);
        cy = DotProduct(rel, backEnd.viewParms.or.axis[2]) / (d[i] * tanY);
        ex = extent / (d[i] * tanX);
        ey = extent / (d[i] * tanY);
        minX = MIN(minX, cx - ex);
        maxX = MAX(maxX, cx + ex);
        minY = MIN(minY, cy - ey);
        maxY = MAX(maxY, cy + ey);
    }
    minX = MAX(minX, -1.0f);
    minY = MAX(minY, -1.0f);
    maxX = MIN(maxX, 1.0f);
    maxY = MIN(maxY, 1.0f);
    if (maxX <= minX || maxY <= minY) {
        return qfalse;
    }

    x0 = MAX(view[0] + (int)floor((minX + 1.0f) * 0.5f * view[2]) - 2, view[0]);
    x1 = MIN(view[0] + (int)ceil((maxX + 1.0f) * 0.5f * view[2]) + 2, view[0] + view[2]);
    y0 = MAX(view[1] + (int)floor((minY + 1.0f) * 0.5f * view[3]) - 2, view[1]);
    y1 = MIN(view[1] + (int)ceil((maxY + 1.0f) * 0.5f * view[3]) + 2, view[1] + view[3]);
    if (x1 <= x0 || y1 <= y0) {
        return qfalse;
    }
    out[0] = x0;
    out[1] = y0;
    out[2] = x1 - x0;
    out[3] = y1 - y0;
    return qtrue;
}

void RB_Shockwaves(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    static GLuint wavesProgram;
    static GLint wavesLocation = -1;
    mat4_t waves[MAX_SHOCKWAVES];
    vec4_t viewInfo, rect, params;
    vec3_t left, up;
    ivec4_t area;
    float tanX, tanY, strength, maxPixels;
    qboolean timing;
    int i, drawn;

    if (!backEnd.refdef.numShockwaves || !R_EffectActive(r_shockwave)) {
        return;
    }

    if (!fbo || !tr.screenScratchFbo || !tr.shockwaveShader.program || !tr.renderDepthImage) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_shockwave needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    // Only the view that ends up on screen.
    if (backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo || box[2] <= 0 || box[3] <= 0) {
        return;
    }

    strength = Com_Clamp(0.0f, 3.0f, r_shockwaveStrength->value);
    if (strength <= 0.0f) {
        return;
    }

    timing = r_shockwaveProfile->integer > 0 && glRefConfig.occlusionQuery;
    if (timing) {
        RB_ShockwaveTimerBegin();
    }

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    VectorScale(backEnd.viewParms.or.axis[1], tanX, left);
    VectorScale(backEnd.viewParms.or.axis[2], tanY, up);

    // Never move a pixel further than this: a blast in your face should
    // shake the view, not tear it.
    maxPixels = 0.06f * box[3];

    // Gather the waves in view, and the part of the screen they cover
    // together: one pass over that, however many there are.
    drawn = 0;
    for (i = 0; i < backEnd.refdef.numShockwaves; i++) {
        const shockwave_t* wave = &backEnd.refdef.shockwaves[i];
        ivec4_t one;
        vec3_t rel;
        float depth, extent, pixelsPerUnit, pixels;

        if (wave->kind >= 2) {
            if (!RB_ShockwaveLineBox(wave, tanX, tanY, box, one, &depth)) {
                continue;
            }
            // How far the nearest part of it pushes: only to skip a line too
            // far away or too faint to show.
            pixelsPerUnit = box[3] * 0.5f / (tanY * depth);
            pixels = wave->strength * strength * (wave->kind == 2 ? wave->width : wave->radius) * 0.9f * pixelsPerUnit;
            if (pixels < 0.25f) {
                continue;
            }
        } else {
            VectorSubtract(wave->origin, backEnd.viewParms.or.origin, rel);
            depth = DotProduct(rel, backEnd.viewParms.or.axis[0]);
            if (depth < 8.0f) {
                continue;
            }

            extent = wave->kind ? wave->radius : wave->radius + 2.5f * wave->width;
            if (!RB_ShockwaveBox(wave->origin, depth, extent, tanX, tanY, box, one)) {
                continue;
            }

            // A ring pushes the image by most of its thickness at full
            // strength, a shimmer by much less.
            pixelsPerUnit = box[3] * 0.5f / (tanY * depth);
            pixels = wave->strength * strength * wave->width * (wave->kind ? 0.15f : 0.9f) * pixelsPerUnit;
            pixels = MIN(pixels, maxPixels);
            if (pixels < 0.25f) {
                continue;
            }
        }

        if (!drawn) {
            area[0] = one[0];
            area[1] = one[1];
            area[2] = one[0] + one[2];
            area[3] = one[1] + one[3];
        } else {
            area[0] = MIN(area[0], one[0]);
            area[1] = MIN(area[1], one[1]);
            area[2] = MAX(area[2], one[0] + one[2]);
            area[3] = MAX(area[3], one[1] + one[3]);
        }

        Com_Memset(waves[drawn], 0, sizeof(waves[drawn]));
        VectorSet4(&waves[drawn][0], wave->origin[0], wave->origin[1], wave->origin[2], depth);
        if (wave->kind >= 2) {
            // the shader works the push out along the line itself
            VectorSet4(&waves[drawn][4], wave->radius, wave->width, wave->strength * strength, (float)wave->kind);
            VectorSet4(&waves[drawn][8], wave->end[0], wave->end[1], wave->end[2], wave->front);
            VectorSet4(&waves[drawn][12], wave->tint[0], wave->tint[1], wave->tint[2], 0.0f);
        } else {
            VectorSet4(&waves[drawn][4], wave->radius, wave->width, pixels, (float)wave->kind);
        }
        drawn++;
    }

    if (drawn) {
        area[2] -= area[0];
        area[3] -= area[1];

        VectorSet4(viewInfo,
                   backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
                   (float)fmod(backEnd.refdef.floatTime, 20.0 * M_PI), 0.0f);
        VectorSet4(rect,
                   box[0] / (float)fbo->width, box[1] / (float)fbo->height,
                   fbo->width / (float)box[2], fbo->height / (float)box[3]);
        VectorSet4(params, (float)drawn, maxPixels, box[3] * 0.5f / tanY, 0.0f);

        GLSL_SetUniformVec4(&tr.shockwaveShader, UNIFORM_VIEWINFO, viewInfo);
        GLSL_SetUniformVec4(&tr.shockwaveShader, UNIFORM_EFFECTRECT, rect);
        GLSL_SetUniformVec4(&tr.shockwaveShader, UNIFORM_EFFECTPARAMS, params);
        GLSL_SetUniformVec3(&tr.shockwaveShader, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
        GLSL_SetUniformVec3(&tr.shockwaveShader, UNIFORM_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
        GLSL_SetUniformVec3(&tr.shockwaveShader, UNIFORM_VIEWLEFT, left);
        GLSL_SetUniformVec3(&tr.shockwaveShader, UNIFORM_VIEWUP, up);

        // The wave list is an array, which the uniform table does not
        // cover: set it by hand on the bound program.
        GLSL_BindProgram(&tr.shockwaveShader);
        if (wavesProgram != tr.shockwaveShader.program) {
            wavesProgram = tr.shockwaveShader.program;
            wavesLocation = qglGetUniformLocation(wavesProgram, "u_Waves");
        }
        if (wavesLocation >= 0) {
            qglUniformMatrix4fv(wavesLocation, drawn, GL_FALSE, &waves[0][0]);
        }

        GL_BindToTMU(tr.renderDepthImage, TB_LIGHTMAP);

        FBO_Blit(fbo, area, NULL, tr.screenScratchFbo, area, &tr.shockwaveShader, NULL, 0);
        FBO_FastBlit(tr.screenScratchFbo, area, fbo, area, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    if (timing) {
        RB_ShockwaveTimerEnd(drawn);
    }
}
