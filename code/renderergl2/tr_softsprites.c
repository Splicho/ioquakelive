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
// tr_softsprites.c -- soft particles for blended sprites
//
// An explosion is a camera facing quad at the impact point: the part of it
// that goes into the floor or the wall is cut by the depth test along a
// perfectly straight line.  Soft sprites fade such a quad out as it gets
// close to the scene behind it, the way the lit smoke particles of tr_smoke.c
// do: alpha *= saturate((sceneDistance - fragmentDistance) / fadeDistance),
// with the fade distance a fraction of the sprite's size.
//
// Which surfaces: blended shaders that write no depth and are no decal
// (shader_t.softSprite), drawn as RT_SPRITE entities or as polygons that face
// the camera (the cgame's particles and its batched effect sprites).  Marks,
// stains and films lie on a surface and do not face the camera, so they keep
// their hard edge (they have none to lose).
//
// The scene depth: after the opaque surfaces of the main view it is copied to
// tr.softDepthImage, because the depth attachment of the render target cannot
// be read while the blended surfaces depth test against it.  The generic
// GLSL program then reads it on SOFT_TMU when u_SoftParams.x is not 0.

#include "tr_local.h"

cvar_t* r_softSprites;
cvar_t* r_softSpritesScale;
cvar_t* r_softSpritesStats;

// r_softSpritesStats: GPU time of the depth copy and of the blended surfaces
#define SOFT_QUERIES 4
#define SOFT_SAMPLES 256
static struct {
    GLuint queries[SOFT_QUERIES][2];  // copy, blended surfaces
    qboolean pending[SOFT_QUERIES];
    qboolean copied[SOFT_QUERIES];
    int index;
    qboolean timing;  // this view's blended surfaces are being timed
    float copy[SOFT_SAMPLES], blended[SOFT_SAMPLES];
    int numCopy, numBlended;
    int hardSprites;  // stages of soft candidate sprites drawn without the fade: a bug when not 0
} softStats;

void R_SoftSpritesInit(void) {
    r_softSprites = ri.Cvar_Get("r_softSprites", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_softSprites, "Soft particles: explosions, impact flashes and other blended sprites fade where they meet walls and floors instead of showing a hard cut. 0 off, 1 on, 2 debug: soft sprites drawn opaque, green where they keep their alpha, red where they fade. Switching it on when it was off at start needs a vid_restart.");
    ri.Cvar_CheckRange(r_softSprites, 0, 2, qtrue);

    r_softSpritesScale = ri.Cvar_Get("r_softSpritesScale", "0.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_softSpritesScale, "Soft particles: the depth over which a sprite fades into the scene, as a fraction of its size, 0.05 to 2.");
    ri.Cvar_CheckRange(r_softSpritesScale, 0.05f, 2.0f, qfalse);

    r_softSpritesStats = ri.Cvar_Get("r_softSpritesStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_softSpritesStats, "Soft particles: print the GPU time of the depth copy and of all the blended surfaces of the main view (soft or not, also with r_softSprites 0) every N frames.");
}

void R_SoftSpritesShutdown(void) {
    if (softStats.queries[0][0])
        qglDeleteQueries(SOFT_QUERIES * 2, &softStats.queries[0][0]);
    Com_Memset(&softStats, 0, sizeof(softStats));
}

static int Soft_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static float Soft_Median(float* v, int n) {
    if (!n)
        return 0.0f;
    qsort(v, n, sizeof(v[0]), Soft_CompareFloats);
    return v[n / 2];
}

// collects the finished queries, prints, and tells whether a new one can start
static qboolean Soft_StatsBegin(void) {
    int i;

    if (!r_softSpritesStats->integer || !glRefConfig.framebufferObject)
        return qfalse;
    if (!softStats.queries[0][0])
        qglGenQueries(SOFT_QUERIES * 2, &softStats.queries[0][0]);

    for (i = 0; i < SOFT_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!softStats.pending[i])
            continue;
        qglGetQueryObjectiv(softStats.queries[i][1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        softStats.pending[i] = qfalse;
        if (softStats.copied[i] && softStats.numCopy < SOFT_SAMPLES) {
            qglGetQueryObjectuiv(softStats.queries[i][0], GL_QUERY_RESULT, &elapsed);
            softStats.copy[softStats.numCopy++] = elapsed / 1.0e6f;
        }
        qglGetQueryObjectuiv(softStats.queries[i][1], GL_QUERY_RESULT, &elapsed);
        if (softStats.numBlended < SOFT_SAMPLES)
            softStats.blended[softStats.numBlended++] = elapsed / 1.0e6f;
    }

    if (softStats.numBlended >= MIN(r_softSpritesStats->integer, SOFT_SAMPLES)) {
        int frames = softStats.numBlended, copies = softStats.numCopy;
        float copy = Soft_Median(softStats.copy, softStats.numCopy);
        float blended = Soft_Median(softStats.blended, softStats.numBlended);

        // sorted by Soft_Median: the best is the first, the least disturbed by other GPU work
        ri.Printf(PRINT_ALL, "softsprites: copy %.3f ms (best %.3f, %d of %d frames), blended surfaces %.3f ms (best %.3f), median gpu, hard sprites %d (r_softSprites %d)\n",
                  copy, copies ? softStats.copy[0] : 0.0f, copies, frames, blended, softStats.blended[0], softStats.hardSprites,
                  r_softSprites->integer);
        softStats.numCopy = softStats.numBlended = softStats.hardSprites = 0;
    }
    return !softStats.pending[softStats.index];
}

/*
The front end side of the main view: which polygons are soft.  The polygons
of a scene are shared by its views; only the main view marks them, so a
portal or shadow view drawn later leaves the marks alone.
*/
void R_SoftSpritesPolys(void) {
    const float* forward = tr.viewParms.or.axis[0];
    srfPoly_t* poly;
    int i;

    if (!r_softSprites->integer || !tr.softDepthFbo || !tr.world || (tr.refdef.rdflags & RDF_NOWORLDMODEL) ||
        tr.viewParms.isPortal || tr.viewParms.targetFbo ||
        (tr.viewParms.flags & (VPF_SHADOWMAP | VPF_DEPTHSHADOW | VPF_ORTHOGRAPHIC))) {
        return;
    }

    for (i = 0, poly = tr.refdef.polys; i < tr.refdef.numPolys; i++, poly++) {
        vec3_t e1, e2, n;
        float l1, l2, ln;

        poly->softSize = 0.0f;
        if (poly->numVerts != 4 || !R_GetShaderByHandle(poly->hShader)->softSprite)
            continue;

        VectorSubtract(poly->verts[1].xyz, poly->verts[0].xyz, e1);
        VectorSubtract(poly->verts[3].xyz, poly->verts[0].xyz, e2);
        CrossProduct(e1, e2, n);
        l1 = VectorLength(e1);
        l2 = VectorLength(e2);
        ln = VectorLength(n);
        // camera facing: the cgame builds its sprites on the view axes
        if (ln < 0.01f || fabsf(DotProduct(n, forward)) < 0.98f * ln)
            continue;
        poly->softSize = 0.5f * MAX(l1, l2);
    }
}

static qboolean RB_SoftSpritesView(void) {
    static qboolean warned = qfalse;

    if (!(r_softSprites->integer || r_softSpritesStats->integer) || !tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) ||
        backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo ||
        (backEnd.viewParms.flags & (VPF_SHADOWMAP | VPF_DEPTHSHADOW | VPF_ORTHOGRAPHIC))) {
        return qfalse;
    }
    if (!tr.softDepthFbo && r_softSprites->integer) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_softSprites needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return qfalse;
    }
    // the scene is drawn into the render target, whose depth can be copied
    return tr.renderFbo && glState.currentFBO == tr.renderFbo;
}

/*
Any surface among these that will be drawn soft: as RB_SoftSpriteSize decides
it, a polygon facing the camera (softSize) or a sprite entity outside the depth
hack.  Polygons of a soft shader that do not face the camera (streaks, chips
lying on the floor, FX-41) are drawn hard anyway: on their own they must not
cost the depth copy (about 0.5 ms at 1600x900 on Apple GPUs).
*/
static qboolean RB_SoftSpritesAny(const drawSurf_t* drawSurfs, int numDrawSurfs) {
    uint64_t oldSort = ~(uint64_t)0;
    qboolean soft = qfalse;
    int i, entityNum = 0;

    for (i = 0; i < numDrawSurfs; i++) {
        int fogNum, dlighted, pshadowed;
        shader_t* shader;
        const trRefEntity_t* ent;

        if (drawSurfs[i].sort != oldSort) {
            oldSort = drawSurfs[i].sort;
            R_DecomposeSort(oldSort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
            soft = shader->softSprite;
        }
        if (!soft)
            continue;
        switch (*drawSurfs[i].surface) {
            case SF_POLY:
                if (((const srfPoly_t*)drawSurfs[i].surface)->softSize > 0.0f)
                    return qtrue;
                break;
            case SF_ENTITY:
                if (entityNum == REFENTITYNUM_WORLD)
                    break;
                ent = &backEnd.refdef.entities[entityNum];
                if (ent->e.reType == RT_SPRITE && !(ent->e.renderfx & (RF_DEPTHHACK | RF_FIRST_PERSON)))
                    return qtrue;
                break;
            default:
                break;
        }
    }
    return qfalse;
}

/*
Like RB_SmokeOpaqueSurfs: how many of this view's surfaces come before the
first blended one, or -1 when no soft sprite is drawn in this view.
*/
int RB_SoftSpritesOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs) {
    int lo = 0, hi = numDrawSurfs;

    if (!RB_SoftSpritesView())
        return -1;

    while (lo < hi) {
        int mid = (lo + hi) / 2, entityNum, fogNum, dlighted, pshadowed;
        shader_t* shader;

        R_DecomposeSort(drawSurfs[mid].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (shader->sort < SS_BLEND0)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (r_softSpritesStats->integer)
        return lo;
    return RB_SoftSpritesAny(drawSurfs + lo, numDrawSurfs - lo) ? lo : -1;
}

/*
Between the opaque and the blended surfaces of the main view: copies the
depth so far for the soft sprites to read.  Nothing to do when none of the
blended surfaces can be soft.
*/
void RB_SoftSpritesMidScene(const drawSurf_t* blended, int numBlended) {
    FBO_t* fbo = glState.currentFBO;
    ivec4_t box;

    qboolean copy;

    backEnd.softSprites = qfalse;
    softStats.timing = qfalse;
    if (!RB_SoftSpritesView())
        return;
    copy = r_softSprites->integer && tr.softDepthFbo && RB_SoftSpritesAny(blended, numBlended);
    softStats.timing = Soft_StatsBegin();
    if (softStats.timing)
        qglBeginQuery(GL_TIME_ELAPSED, softStats.queries[softStats.index][0]);

    if (copy) {
        box[0] = backEnd.viewParms.viewportX;
        box[1] = backEnd.viewParms.viewportY;
        box[2] = backEnd.viewParms.viewportWidth;
        box[3] = backEnd.viewParms.viewportHeight;
        FBO_FastBlit(fbo, box, tr.softDepthFbo, box, GL_DEPTH_BUFFER_BIT, GL_NEAREST);

        FBO_Bind(fbo);
        qglViewport(box[0], box[1], box[2], box[3]);
        qglScissor(box[0], box[1], box[2], box[3]);
        backEnd.softSprites = qtrue;
    }

    if (softStats.timing) {
        qglEndQuery(GL_TIME_ELAPSED);
        softStats.copied[softStats.index] = copy;
        qglBeginQuery(GL_TIME_ELAPSED, softStats.queries[softStats.index][1]);
    }
}

void RB_SoftSpritesEndView(void) {
    backEnd.softSprites = qfalse;
    if (softStats.timing) {
        qglEndQuery(GL_TIME_ELAPSED);
        softStats.pending[softStats.index] = qtrue;
        softStats.index = (softStats.index + 1) % SOFT_QUERIES;
        softStats.timing = qfalse;
    }
}

/*
The half size of a surface that is drawn soft in the main view, 0 for one
that is not.
*/
float RB_SoftSpriteSize(const drawSurf_t* drawSurf, int entityNum, const shader_t* shader) {
    const trRefEntity_t* ent;

    if (!backEnd.softSprites || !shader || !shader->softSprite || backEnd.depthFill)
        return 0.0f;

    switch (*drawSurf->surface) {
        case SF_POLY:
            return ((const srfPoly_t*)drawSurf->surface)->softSize;
        case SF_ENTITY:
            if (entityNum == REFENTITYNUM_WORLD)
                return 0.0f;
            ent = &backEnd.refdef.entities[entityNum];
            // the depth hack range has other depths than the scene
            if (ent->e.reType != RT_SPRITE || (ent->e.renderfx & (RF_DEPTHHACK | RF_FIRST_PERSON)))
                return 0.0f;
            return ent->e.radius;
        default:
            return 0.0f;
    }
}

/*
How a stage fades: 0 its alpha, 1 its colour and alpha (additive, premultiplied
and subtractive blends), 2 its colour towards white (a filter).  -1 for a
stage that cannot fade: alpha tested, writing depth, or another blend.
*/
static int RB_SoftBlendMode(unsigned int stateBits) {
    unsigned int src = stateBits & GLS_SRCBLEND_BITS;
    unsigned int dst = stateBits & GLS_DSTBLEND_BITS;

    if (stateBits & (GLS_DEPTHMASK_TRUE | GLS_ATEST_BITS))
        return -1;
    if (src == GLS_SRCBLEND_SRC_ALPHA && (dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA || dst == GLS_DSTBLEND_ONE))
        return 0;
    if (src == GLS_SRCBLEND_ONE &&
        (dst == GLS_DSTBLEND_ONE || dst == GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA || dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR))
        return 1;
    if ((src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_ONE_MINUS_SRC_COLOR) ||
        (src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ONE))
        return 1;
    if ((src == GLS_SRCBLEND_DST_COLOR && dst == GLS_DSTBLEND_ZERO) ||
        (src == GLS_SRCBLEND_ZERO && dst == GLS_DSTBLEND_SRC_COLOR))
        return 2;
    return -1;
}

/*
Before a stage of the generic program is drawn: the soft fade for it, or
none.  Always sets the uniform, the program is shared with every other
generic draw.
*/
void RB_SetSoftParams(shaderProgram_t* sp, const shaderStage_t* pStage) {
    vec4_t params = {0.0f, 0.0f, 0.0f, 0.0f};
    int mode;

    if (sp->uniforms[UNIFORM_SOFTPARAMS] == -1)
        return;

    mode = RB_SoftBlendMode(pStage->stateBits);
    if (tess.softSize <= 0.0f && backEnd.softSprites && mode >= 0 && r_softSpritesStats->integer && tess.shader->softSprite &&
        backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity && backEnd.currentEntity->e.reType == RT_SPRITE &&
        !(backEnd.currentEntity->e.renderfx & (RF_DEPTHHACK | RF_FIRST_PERSON))) {
        softStats.hardSprites++;
    }
    if (tess.softSize > 0.0f && backEnd.softSprites && mode >= 0) {
        vec4_t viewInfo;
        float fade = MAX(tess.softSize * r_softSpritesScale->value, 2.0f);

        params[0] = 1.0f / fade;
        params[1] = r_softSprites->integer == 2 ? 3.0f : (float)mode;
        VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
                   1.0f / tr.softDepthImage->width, 1.0f / tr.softDepthImage->height);
        GLSL_SetUniformVec4(sp, UNIFORM_VIEWINFO, viewInfo);
        GL_BindToTMU(tr.softDepthImage, SOFT_TMU);
    }
    GLSL_SetUniformVec4(sp, UNIFORM_SOFTPARAMS, params);
}
