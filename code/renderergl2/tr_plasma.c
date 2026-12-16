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

// Plasma bolts drawn in screen space (cg_plasmaStyle 3..7, FX-47).
//
// The game sends an RT_PLASMA refEntity for every bolt in flight and for
// every impact still popping (see tr_types.h).  They are not drawn with the
// scene: they are set aside here, travel to the back end with it, and after
// tone mapping (next to the shock waves) each one is drawn as a small quad
// over the part of the screen it can change.  For each, that part of the
// image is first copied to the scratch target; the plasma shader then traces
// the bolt's shape in it, shades it over the copy (refraction, reflection,
// glow) and bends the background around it like a tiny black hole.  The
// bolts are drawn far to near, each over a copy that already holds the ones
// behind it, so a near bolt bends and refracts a far one.
//
// The game owns the timing (age, impact time, faded lens strength), so the
// bolts follow game time and look the same every time a demo plays.
// r_plasmaCaps tells the game whether this pass is there; when it is not,
// the game draws its sprite fallback instead.

#include "tr_local.h"

#include <SDL3/SDL.h>

typedef void(APIENTRY* plasmaUniform4fv_t)(GLint, GLsizei, const GLfloat*);
static plasmaUniform4fv_t pUniform4fv;

cvar_t* r_plasma;
cvar_t* r_plasmaQuality;
cvar_t* r_plasmaLens;
cvar_t* r_plasmaProfile;
cvar_t* r_plasmaCaps;
cvar_t* r_frameStats;

static plasmaBolt_t pendingBolts[MAX_PLASMABOLTS];
static int numPendingBolts;

#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif

#define PLASMA_QUERIES 4
#define PLASMA_SAMPLES 512

static GLuint timerQueries[PLASMA_QUERIES];
static qboolean timerPending[PLASMA_QUERIES];
static int timerDrawn[PLASMA_QUERIES];
static int timerIndex;
static float timerSamples[PLASMA_SAMPLES];
static int timerFrames, timerBolts;
static int timerPixels;

static int RB_PlasmaCompareFloats(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;

    return x < y ? -1 : (x > y ? 1 : 0);
}

void R_PlasmaInit(void) {
    r_plasma = ri.Cvar_Get("r_plasma", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_plasma, "Draw the plasma bolts of cg_plasmaStyle 3 to 7 (goo, star, jelly, mercury, void) as traced shapes with refraction and a small gravitational lens.\n0 off (the game falls back to sprites), 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_plasmaQuality = ri.Cvar_Get("r_plasmaQuality", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_plasmaQuality, "Plasma bolt shading (r_plasma): 1 full (traced shape, 20 steps, refraction, inner arcs), 0 cheap (a squashed sphere for goo, jelly and mercury, 8 steps for the others, and no lens in flight).");

    r_plasmaLens = ri.Cvar_Get("r_plasmaLens", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_plasmaLens, "How strongly plasma bolts (r_plasma) bend the view around them like a tiny black hole, 0 to 2. 0 keeps only the bolt and its impact.");

    r_plasmaProfile = ri.Cvar_Get("r_plasmaProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_plasmaProfile, "Print the GPU time the plasma bolt pass (r_plasma) takes, averaged over this many frames that had bolts.");

    r_plasmaCaps = ri.Cvar_Get("r_plasmaCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_plasmaCaps, "1 when this renderer draws the screen space plasma bolts of cg_plasmaStyle 3 to 7 (r_plasma); 0 makes the game draw them as sprites. Read only.");

    r_frameStats = ri.Cvar_Get("r_frameStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_frameStats, "Measuring tool (FX-47 perf runs): every this many frames, print the wall time between frames in microsecond precision: average, median, 99th percentile, the average of the worst 1% and the worst. Use with r_swapInterval 0 and com_maxfps 0 to time the work, r_finish 1 to include the GPU.");

    pUniform4fv = (plasmaUniform4fv_t)SDL_GL_GetProcAddress("glUniform4fv");

    numPendingBolts = 0;
    Com_Memset(timerPending, 0, sizeof(timerPending));
    timerQueries[0] = 0;
}

/*
Called once the shaders and render targets exist: tells the game whether
this pass can draw.
*/
void R_PlasmaSetCaps(void) {
    qboolean ok = r_plasma->integer && pUniform4fv && tr.plasmaShader.program && tr.renderFbo && tr.screenScratchFbo &&
                  tr.renderDepthImage && r_postProcess->integer && glRefConfig.framebufferBlit;

    ri.Cvar_Set("r_plasmaCaps", ok ? "1" : "0");
}

void R_PlasmaShutdown(void) {
    if (timerQueries[0]) {
        qglDeleteQueries(PLASMA_QUERIES, timerQueries);
        timerQueries[0] = 0;
    }
    if (r_plasmaCaps) {
        ri.Cvar_Set("r_plasmaCaps", "0");
    }
}

/*
r_frameStats: wall time between the ends of successive frames, in
microseconds, summarised every r_frameStats frames.  A measuring tool for
the FX-47 before/after runs: com_speeds only has whole milliseconds.
*/
#define FRAMESTATS_MAX 4096

void R_PlasmaFrameStats(void) {
    static int64_t last;
    static float samples[FRAMESTATS_MAX];
    static int count;
    int64_t now = ri.Microseconds();
    int want = r_frameStats ? r_frameStats->integer : 0;

    if (want <= 0) {
        last = 0;
        count = 0;
        return;
    }
    want = MIN(want, FRAMESTATS_MAX);
    if (last && now > last) {
        samples[count++] = (now - last) / 1000.0f;
    }
    last = now;

    if (count >= want) {
        float sum = 0.0f, worst = 0.0f;
        int i, n1 = MAX(1, count / 100);

        for (i = 0; i < count; i++) {
            sum += samples[i];
        }
        qsort(samples, count, sizeof(samples[0]), RB_PlasmaCompareFloats);
        for (i = count - n1; i < count; i++) {
            worst += samples[i];
        }
        ri.Printf(PRINT_ALL, "framestats: %d frames avg %.3f ms median %.3f ms p99 %.3f ms worst1%% %.3f ms max %.3f ms\n",
                  count, sum / count, samples[count / 2], samples[(count * 99) / 100], worst / n1, samples[count - 1]);
        count = 0;
    }
}

/*
Called for an RT_PLASMA refEntity in place of adding it to the scene.
*/
void R_AddPlasmaBolt(const refEntity_t* ent) {
    plasmaBolt_t* bolt;

    if (numPendingBolts >= MAX_PLASMABOLTS) {
        return;
    }
    if (!(ent->radius > 0.0f) || ent->radius > 256.0f) {
        return;
    }

    bolt = &pendingBolts[numPendingBolts++];
    VectorCopy(ent->origin, bolt->origin);
    VectorCopy(ent->oldorigin, bolt->stretch);
    VectorCopy(ent->axis[0], bolt->normal);
    bolt->radius = ent->radius;
    bolt->age = ent->shaderTime;
    bolt->lens = Com_Clamp(0.0f, 2.0f, ent->shaderTexCoord[0]);
    bolt->wobble = Com_Clamp(0.0f, 1.5f, ent->shaderTexCoord[1]);
    bolt->style = ent->frame;
    bolt->impact = ent->oldframe ? 1 : 0;
    bolt->seed = (ent->skinNum & 1023) / 1024.0f;
    bolt->color[0] = ent->shaderRGBA[0] / 255.0f;
    bolt->color[1] = ent->shaderRGBA[1] / 255.0f;
    bolt->color[2] = ent->shaderRGBA[2] / 255.0f;
}

void R_TakePlasmaBolts(trRefdef_t* refdef) {
    if (R_EffectActive(r_plasma) && !(refdef->rdflags & RDF_NOWORLDMODEL)) {
        refdef->numPlasmaBolts = numPendingBolts;
        Com_Memcpy(refdef->plasmaBolts, pendingBolts, numPendingBolts * sizeof(pendingBolts[0]));
    } else {
        refdef->numPlasmaBolts = 0;
    }
    numPendingBolts = 0;
}

void R_ClearPlasmaBolts(void) {
    numPendingBolts = 0;
}

static void RB_PlasmaTimerBegin(void) {
    GLuint elapsed;
    int i;

    if (!timerQueries[0]) {
        qglGenQueries(PLASMA_QUERIES, timerQueries);
    }

    for (i = 0; i < PLASMA_QUERIES; i++) {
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

        if (timerDrawn[i] && timerFrames < PLASMA_SAMPLES) {
            timerSamples[timerFrames++] = elapsed / 1.0e6f;
        }
    }

    if (timerFrames >= MIN(r_plasmaProfile->integer, PLASMA_SAMPLES)) {
        float sum = 0.0f;

        for (i = 0; i < timerFrames; i++) {
            sum += timerSamples[i];
        }
        qsort(timerSamples, timerFrames, sizeof(timerSamples[0]), RB_PlasmaCompareFloats);
        ri.Printf(PRINT_ALL, "plasma: %.3f ms avg, %.3f ms median, %.3f ms p99, %.3f ms worst over %d frames, %d bolts %d kpix in the last (%dx%d)\n",
                  sum / timerFrames, timerSamples[timerFrames / 2], timerSamples[(timerFrames * 99) / 100],
                  timerSamples[timerFrames - 1], timerFrames, timerBolts, timerPixels / 1000,
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
        timerFrames = 0;
    }

    if (timerPending[timerIndex]) {
        timerIndex = -1;
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, timerQueries[timerIndex]);
}

static void RB_PlasmaTimerEnd(int numBolts, int pixels) {
    if (timerIndex < 0) {
        timerIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    timerPending[timerIndex] = qtrue;
    timerDrawn[timerIndex] = numBolts;
    timerIndex = (timerIndex + 1) % PLASMA_QUERIES;
    timerBolts = numBolts;
    timerPixels = pixels;
}

/*
How far around its centre a bolt can change the image, in world units: its
shape, its lens, and for some styles a corona or a flare.
*/
static float RB_PlasmaExtent(const plasmaBolt_t* bolt, float lensScale) {
    float r = bolt->radius;
    float extent = r * 1.5f * (1.0f + VectorLength(bolt->stretch));
    float lens = bolt->lens * lensScale;

    if (bolt->style == 3) {
        extent = MAX(extent, r * 2.3f * (1.0f + VectorLength(bolt->stretch)));
    }
    if (bolt->style == 0) {
        // The goo's glow hugs its lumpy outline (Rb in plasma_fp.glsl).
        extent = MAX(extent, r * 1.9f * (1.0f + VectorLength(bolt->stretch)));
    }
    if (bolt->style == 1) {
        // Its longest spikes.
        extent = MAX(extent, r * 3.3f);
    }
    if (bolt->style == 4) {
        extent = MAX(extent, r * 1.8f);
    }
    if (bolt->impact) {
        extent = MAX(extent, r * 6.5f);
    }
    // The neon glow (GLOW_K in plasma_fp.glsl).
    extent = MAX(extent, r * 3.4f);
    if (lens > 0.0f) {
        extent = MAX(extent, 5.0f * lens * r);
    }
    return extent;
}

/*
The part of the view, in pixels, that a bolt can change.  Returns qfalse
when it is off screen.
*/
static qboolean RB_PlasmaBox(const plasmaBolt_t* bolt, float depth, float extent, float tanX, float tanY, ivec4_t view, ivec4_t out) {
    vec3_t rel;
    float cx, cy, ex, ey;
    int x0, y0, x1, y1;

    VectorSubtract(bolt->origin, backEnd.viewParms.or.origin, rel);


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

typedef struct {
    const plasmaBolt_t* bolt;
    float depth;
    ivec4_t box;
} plasmaDraw_t;

static int RB_PlasmaFarFirst(const void* a, const void* b) {
    float x = ((const plasmaDraw_t*)a)->depth, y = ((const plasmaDraw_t*)b)->depth;

    return x > y ? -1 : (x < y ? 1 : 0);
}

void RB_PlasmaBolts(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    static GLuint program;
    static GLint blobLocation = -1, infoLocation = -1;
    plasmaDraw_t draws[MAX_PLASMABOLTS];
    mat4_t mats[MAX_PLASMABOLTS];
    vec4_t infos[MAX_PLASMABOLTS];
    vec4_t viewInfo, rect, params;
    vec3_t left, up;
    float tanX, tanY, lensScale, maxPixels, glowPixels;
    qboolean timing, full;
    int i, drawn, pixels;

    if (!backEnd.refdef.numPlasmaBolts || !R_EffectActive(r_plasma)) {
        return;
    }

    if (!fbo || !tr.screenScratchFbo || !tr.plasmaShader.program || !tr.renderDepthImage) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_plasma needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    if (backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo || box[2] <= 0 || box[3] <= 0) {
        return;
    }

    timing = r_plasmaProfile->integer > 0 && glRefConfig.occlusionQuery;
    if (timing) {
        RB_PlasmaTimerBegin();
    }

    full = r_plasmaQuality->integer > 0;
    lensScale = Com_Clamp(0.0f, 2.0f, r_plasmaLens->value);
    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    VectorScale(backEnd.viewParms.or.axis[1], tanX, left);
    VectorScale(backEnd.viewParms.or.axis[2], tanY, up);

    // A bend never moves a pixel further than this.
    maxPixels = 0.025f * box[3];
    // Far bolts keep a glow at least this big (radius), so they stay readable.
    glowPixels = MAX(8.0f, 0.018f * box[3]);

    drawn = 0;
    pixels = 0;
    for (i = 0; i < backEnd.refdef.numPlasmaBolts; i++) {
        const plasmaBolt_t* bolt = &backEnd.refdef.plasmaBolts[i];
        vec3_t rel;
        float depth, extent;

        VectorSubtract(bolt->origin, backEnd.viewParms.or.origin, rel);
        depth = DotProduct(rel, backEnd.viewParms.or.axis[0]);
        if (depth < bolt->radius * 0.5f + 2.0f) {
            continue;
        }
        extent = RB_PlasmaExtent(bolt, full || bolt->impact ? lensScale : 0.0f);
        // The glow never shrinks below glowPixels on screen.
        extent = MAX(extent, glowPixels * 2.0f * tanY * depth / box[3]);
        if (!RB_PlasmaBox(bolt, depth, extent, tanX, tanY, box, draws[drawn].box)) {
            continue;
        }
        draws[drawn].bolt = bolt;
        draws[drawn].depth = depth;
        pixels += draws[drawn].box[2] * draws[drawn].box[3];
        drawn++;
    }

    if (drawn) {
        ivec4_t area;
        mat4_t projection;
        vec2_t invTexRes;
        FBO_t* oldFbo = glState.currentFBO;
        image_t* scratch = tr.screenScratchFbo->colorImage[0];

        qsort(draws, drawn, sizeof(draws[0]), RB_PlasmaFarFirst);

        // One copy of everything the bolts can change, then every bolt in
        // one pass over the image: switching render targets per bolt costs
        // far more than the bolts on tiled GPUs.  A near bolt is blended
        // over a far one; where their bends overlap, the near one bends the
        // image without the far bolt in it.
        area[0] = draws[0].box[0];
        area[1] = draws[0].box[1];
        area[2] = draws[0].box[0] + draws[0].box[2];
        area[3] = draws[0].box[1] + draws[0].box[3];
        for (i = 1; i < drawn; i++) {
            area[0] = MIN(area[0], draws[i].box[0]);
            area[1] = MIN(area[1], draws[i].box[1]);
            area[2] = MAX(area[2], draws[i].box[0] + draws[i].box[2]);
            area[3] = MAX(area[3], draws[i].box[1] + draws[i].box[3]);
        }
        area[2] -= area[0];
        area[3] -= area[1];
        FBO_FastBlit(fbo, area, tr.screenScratchFbo, area, GL_COLOR_BUFFER_BIT, GL_NEAREST);

        VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar, 0.0f, 0.0f);
        VectorSet4(rect,
                   box[0] / (float)fbo->width, box[1] / (float)fbo->height,
                   fbo->width / (float)box[2], fbo->height / (float)box[3]);
        VectorSet4(params, full ? 1.0f : 0.0f, maxPixels, (float)box[3], glowPixels);

        FBO_Bind(fbo);
        qglViewport(0, 0, fbo->width, fbo->height);
        qglScissor(0, 0, fbo->width, fbo->height);
        Mat4Ortho(0, fbo->width, fbo->height, 0, 0, 1, projection);
        GL_Cull(CT_TWO_SIDED);
        GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
        GL_BindToTMU(scratch, TB_COLORMAP);
        GL_BindToTMU(tr.renderDepthImage, TB_LIGHTMAP);

        GLSL_BindProgram(&tr.plasmaShader);
        invTexRes[0] = 1.0f / scratch->width;
        invTexRes[1] = 1.0f / scratch->height;
        GLSL_SetUniformMat4(&tr.plasmaShader, UNIFORM_MODELVIEWPROJECTIONMATRIX, projection);
        GLSL_SetUniformVec2(&tr.plasmaShader, UNIFORM_INVTEXRES, invTexRes);
        GLSL_SetUniformVec4(&tr.plasmaShader, UNIFORM_VIEWINFO, viewInfo);
        GLSL_SetUniformVec4(&tr.plasmaShader, UNIFORM_EFFECTRECT, rect);
        GLSL_SetUniformVec4(&tr.plasmaShader, UNIFORM_EFFECTPARAMS, params);
        GLSL_SetUniformVec3(&tr.plasmaShader, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
        GLSL_SetUniformVec3(&tr.plasmaShader, UNIFORM_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
        GLSL_SetUniformVec3(&tr.plasmaShader, UNIFORM_VIEWLEFT, left);
        GLSL_SetUniformVec3(&tr.plasmaShader, UNIFORM_VIEWUP, up);

        if (program != tr.plasmaShader.program) {
            program = tr.plasmaShader.program;
            blobLocation = qglGetUniformLocation(program, "u_Blobs");
            infoLocation = qglGetUniformLocation(program, "u_BlobInfos");
        }

        // Every bolt's quad in one draw: a draw per bolt stalls on the
        // vertex upload, which cost about 0.1 ms a bolt.  The quad's z is
        // the bolt's index into the arrays.
        tess.numVertexes = 0;
        tess.numIndexes = 0;
        tess.firstIndex = 0;
        for (i = 0; i < drawn; i++) {
            const plasmaBolt_t* bolt = draws[i].bolt;
            const int* b = draws[i].box;
            float* m = mats[i];
            float lens = bolt->lens * lensScale;
            float x0, x1, y0, y1, s0, s1, t0, t1;
            int v = tess.numVertexes;

            // The cheap setting keeps the lens for impacts only.
            if (!full && !bolt->impact) {
                lens = 0.0f;
            }

            VectorSet4(&m[0], bolt->origin[0], bolt->origin[1], bolt->origin[2], bolt->radius);
            VectorSet4(&m[4], bolt->stretch[0], bolt->stretch[1], bolt->stretch[2], bolt->age);
            VectorSet4(&m[8], bolt->color[0], bolt->color[1], bolt->color[2], lens);
            VectorSet4(&m[12], bolt->normal[0], bolt->normal[1], bolt->normal[2], draws[i].depth);
            VectorSet4(infos[i], (float)bolt->style, (float)bolt->impact, bolt->seed, bolt->wobble);

            // The box in window space (y up) to the top-down ortho projection.
            x0 = (float)b[0];
            x1 = (float)(b[0] + b[2]);
            y0 = (float)(fbo->height - b[1] - b[3]);
            y1 = (float)(fbo->height - b[1]);
            s0 = b[0] / (float)scratch->width;
            s1 = (b[0] + b[2]) / (float)scratch->width;
            t0 = (b[1] + b[3]) / (float)scratch->height;
            t1 = b[1] / (float)scratch->height;

            VectorSet4(tess.xyz[v + 0], x0, y0, (float)i, 1.0f);
            VectorSet4(tess.xyz[v + 1], x1, y0, (float)i, 1.0f);
            VectorSet4(tess.xyz[v + 2], x1, y1, (float)i, 1.0f);
            VectorSet4(tess.xyz[v + 3], x0, y1, (float)i, 1.0f);
            VectorSet2(tess.texCoords[v + 0], s0, t0);
            VectorSet2(tess.texCoords[v + 1], s1, t0);
            VectorSet2(tess.texCoords[v + 2], s1, t1);
            VectorSet2(tess.texCoords[v + 3], s0, t1);
            tess.indexes[tess.numIndexes++] = v + 0;
            tess.indexes[tess.numIndexes++] = v + 1;
            tess.indexes[tess.numIndexes++] = v + 2;
            tess.indexes[tess.numIndexes++] = v + 0;
            tess.indexes[tess.numIndexes++] = v + 2;
            tess.indexes[tess.numIndexes++] = v + 3;
            tess.numVertexes += 4;
        }

        if (blobLocation >= 0) {
            qglUniformMatrix4fv(blobLocation, drawn, GL_FALSE, &mats[0][0]);
        }
        if (infoLocation >= 0) {
            pUniform4fv(infoLocation, drawn, &infos[0][0]);
        }

        RB_UpdateTessVao(ATTR_POSITION | ATTR_TEXCOORD);
        R_DrawElements(tess.numIndexes, tess.firstIndex);
        tess.numIndexes = 0;
        tess.numVertexes = 0;
        tess.firstIndex = 0;

        FBO_Bind(oldFbo);
    }

    if (timing) {
        RB_PlasmaTimerEnd(drawn, pixels);
    }
}
