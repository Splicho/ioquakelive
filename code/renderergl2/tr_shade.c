/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#include "tr_local.h"

void R_DrawElements(int numIndexes, int firstIndex) {
    if (numIndexes > 0) {
        if (tess.useCacheVao) {
            VaoCache_DrawElements(numIndexes, firstIndex);
        } else {
            qglDrawElements(GL_TRIANGLES, numIndexes, GL_INDEX_TYPE, BUFFER_OFFSET(firstIndex * sizeof(glIndex_t)));
        }
    }

    // chipped world surfaces of this batch (r_edgeChip), from their static VAO
    if (RB_EdgeChipPending())
        RB_EdgeChipDraw();
}

shaderCommands_t tess;

static void R_BindAnimatedImageToTMU(textureBundle_t* bundle, int tmu) {
    int64_t index;

    if (bundle->isVideoMap) {
        ri.CIN_RunCinematic(bundle->videoMapHandle);
        ri.CIN_UploadCinematic(bundle->videoMapHandle);
        GL_BindToTMU(tr.scratchImage[bundle->videoMapHandle], tmu);
        return;
    }

    if (bundle->numImageAnimations <= 1) {
        GL_BindToTMU(bundle->image[0], tmu);
        return;
    }

    index = tess.shaderTime * bundle->imageAnimationSpeed * FUNCTABLE_SIZE;
    index >>= FUNCTABLE_SIZE2;

    if (index < 0) {
        index = 0;
    }

    while (index >= bundle->numImageAnimations) {
        index -= bundle->numImageAnimations;
    }

    GL_BindToTMU(bundle->image[index], tmu);
}

static void DrawTris(shaderCommands_t* input) {
    GL_BindToTMU(tr.whiteImage, TB_COLORMAP);

    GL_State(GLS_POLYMODE_LINE | GLS_DEPTHMASK_TRUE);
    qglDepthRange(0, 0);

    {
        shaderProgram_t* sp = &tr.textureColorShader;
        vec4_t color;

        GLSL_BindProgram(sp);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
        VectorSet4(color, 1, 1, 1, 1);
        GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

        R_DrawElements(input->numIndexes, input->firstIndex);
    }

    qglDepthRange(0, 1);
}

static void DrawNormals(shaderCommands_t* input) {
}

void RB_BeginSurface(shader_t* shader, int fogNum, int cubemapIndex) {
    shader_t* state = (shader->remappedShader) ? shader->remappedShader : shader;

    // a batch that restarts with its own shader (RB_CheckVao after a model
    // in its own vertex buffer, RB_CheckOverflow...) stays soft: the soft
    // sprite behind a passing player model was drawn hard.  A new batch of
    // the draw surface list sets it again.
    if (state != tess.shader)
        tess.softSize = 0.0f;

    tess.numIndexes = 0;
    tess.firstIndex = 0;
    tess.numVertexes = 0;
    tess.shader = state;
    tess.fogNum = fogNum;
    tess.cubemapIndex = cubemapIndex;
    tess.dlightBits = 0;
    tess.pshadowBits = 0;
    tess.xstages = state->stages;
    tess.numPasses = state->numUnfoggedPasses;
    tess.currentStageIteratorFunc = state->optimalStageIteratorFunc;
    tess.useInternalVao = qtrue;
    tess.useCacheVao = qfalse;
    RB_EdgeChipReset();

    tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
    if (tess.shader->clampTime && tess.shaderTime >= tess.shader->clampTime) {
        tess.shaderTime = tess.shader->clampTime;
    }

    if (backEnd.viewParms.flags & VPF_SHADOWMAP) {
        tess.currentStageIteratorFunc = RB_StageIteratorGeneric;
    }
}

extern float EvalWaveForm(const waveForm_t* wf);
extern float EvalWaveFormClamped(const waveForm_t* wf);

static void ComputeTexMods(shaderStage_t* pStage, int bundleNum, vec4_t outMatrix[8]) {
    int tm;
    float matrix[6];
    float tmpmatrix[6];
    float currentmatrix[6];
    float turb[2];
    textureBundle_t* bundle = &pStage->bundle[bundleNum];
    qboolean hasTurb = qfalse;

    currentmatrix[0] = 1.0f;
    currentmatrix[2] = 0.0f;
    currentmatrix[4] = 0.0f;
    currentmatrix[1] = 0.0f;
    currentmatrix[3] = 1.0f;
    currentmatrix[5] = 0.0f;

    for (tm = 0; tm < bundle->numTexMods; tm++) {
        switch (bundle->texMods[tm].type) {
            case TMOD_NONE:
                matrix[0] = 1.0f;
                matrix[2] = 0.0f;
                matrix[4] = 0.0f;
                matrix[1] = 0.0f;
                matrix[3] = 1.0f;
                matrix[5] = 0.0f;
                break;

            case TMOD_TURBULENT:
                RB_CalcTurbulentFactors(&bundle->texMods[tm].wave, &turb[0], &turb[1]);
                break;

            case TMOD_ENTITY_TRANSLATE:
                RB_CalcScrollTexMatrix(backEnd.currentEntity->e.shaderTexCoord, matrix);
                break;

            case TMOD_SCROLL:
                RB_CalcScrollTexMatrix(bundle->texMods[tm].scroll,
                                       matrix);
                break;

            case TMOD_SCALE:
                RB_CalcScaleTexMatrix(bundle->texMods[tm].scale,
                                      matrix);
                break;

            case TMOD_STRETCH:
                RB_CalcStretchTexMatrix(&bundle->texMods[tm].wave,
                                        matrix);
                break;

            case TMOD_TRANSFORM:
                RB_CalcTransformTexMatrix(&bundle->texMods[tm],
                                          matrix);
                break;

            case TMOD_ROTATE:
                RB_CalcRotateTexMatrix(bundle->texMods[tm].rotateSpeed,
                                       matrix);
                break;

            default:
                ri.Error(ERR_DROP, "ERROR: unknown texmod '%d' in shader '%s'", bundle->texMods[tm].type, tess.shader->name);
                break;
        }

        switch (bundle->texMods[tm].type) {
            case TMOD_TURBULENT:
                outMatrix[tm * 2 + 0][0] = 1;
                outMatrix[tm * 2 + 0][1] = 0;
                outMatrix[tm * 2 + 0][2] = 0;
                outMatrix[tm * 2 + 1][0] = 0;
                outMatrix[tm * 2 + 1][1] = 1;
                outMatrix[tm * 2 + 1][2] = 0;

                outMatrix[tm * 2 + 0][3] = turb[0];
                outMatrix[tm * 2 + 1][3] = turb[1];

                hasTurb = qtrue;
                break;

            case TMOD_NONE:
            case TMOD_ENTITY_TRANSLATE:
            case TMOD_SCROLL:
            case TMOD_SCALE:
            case TMOD_STRETCH:
            case TMOD_TRANSFORM:
            case TMOD_ROTATE:
            default:
                outMatrix[tm * 2 + 0][0] = matrix[0];
                outMatrix[tm * 2 + 0][1] = matrix[2];
                outMatrix[tm * 2 + 0][2] = matrix[4];
                outMatrix[tm * 2 + 1][0] = matrix[1];
                outMatrix[tm * 2 + 1][1] = matrix[3];
                outMatrix[tm * 2 + 1][2] = matrix[5];

                outMatrix[tm * 2 + 0][3] = 0;
                outMatrix[tm * 2 + 1][3] = 0;

                tmpmatrix[0] = matrix[0] * currentmatrix[0] + matrix[2] * currentmatrix[1];
                tmpmatrix[1] = matrix[1] * currentmatrix[0] + matrix[3] * currentmatrix[1];

                tmpmatrix[2] = matrix[0] * currentmatrix[2] + matrix[2] * currentmatrix[3];
                tmpmatrix[3] = matrix[1] * currentmatrix[2] + matrix[3] * currentmatrix[3];

                tmpmatrix[4] = matrix[0] * currentmatrix[4] + matrix[2] * currentmatrix[5] + matrix[4];
                tmpmatrix[5] = matrix[1] * currentmatrix[4] + matrix[3] * currentmatrix[5] + matrix[5];

                currentmatrix[0] = tmpmatrix[0];
                currentmatrix[1] = tmpmatrix[1];
                currentmatrix[2] = tmpmatrix[2];
                currentmatrix[3] = tmpmatrix[3];
                currentmatrix[4] = tmpmatrix[4];
                currentmatrix[5] = tmpmatrix[5];
                break;
        }
    }

    if (!hasTurb) {
        tm = 0;

        outMatrix[tm * 2 + 0][0] = currentmatrix[0];
        outMatrix[tm * 2 + 0][1] = currentmatrix[2];
        outMatrix[tm * 2 + 0][2] = currentmatrix[4];
        outMatrix[tm * 2 + 1][0] = currentmatrix[1];
        outMatrix[tm * 2 + 1][1] = currentmatrix[3];
        outMatrix[tm * 2 + 1][2] = currentmatrix[5];

        outMatrix[tm * 2 + 0][3] = 0;
        outMatrix[tm * 2 + 1][3] = 0;
        tm++;
    }

    for (; tm < TR_MAX_TEXMODS; tm++) {
        outMatrix[tm * 2 + 0][0] = 1;
        outMatrix[tm * 2 + 0][1] = 0;
        outMatrix[tm * 2 + 0][2] = 0;
        outMatrix[tm * 2 + 1][0] = 0;
        outMatrix[tm * 2 + 1][1] = 1;
        outMatrix[tm * 2 + 1][2] = 0;

        outMatrix[tm * 2 + 0][3] = 0;
        outMatrix[tm * 2 + 1][3] = 0;
    }
}

static void ComputeDeformValues(int* deformGen, vec5_t deformParams) {
    *deformGen = DGEN_NONE;
    if (!ShaderRequiresCPUDeforms(tess.shader)) {
        deformStage_t* ds;

        ds = &tess.shader->deforms[0];

        switch (ds->deformation) {
            case DEFORM_WAVE:
                *deformGen = ds->deformationWave.func;

                deformParams[0] = ds->deformationWave.base;
                deformParams[1] = ds->deformationWave.amplitude;
                deformParams[2] = ds->deformationWave.phase;
                deformParams[3] = ds->deformationWave.frequency;
                deformParams[4] = ds->deformationSpread;
                break;

            case DEFORM_BULGE:
                *deformGen = DGEN_BULGE;

                deformParams[0] = 0;
                deformParams[1] = ds->bulgeHeight;
                deformParams[2] = ds->bulgeWidth;
                deformParams[3] = ds->bulgeSpeed;
                deformParams[4] = 0;
                break;

            default:
                break;
        }
    }
}

/*
=================
RB_DlightScissor

The pixels a dynamic light can reach: the screen rectangle of its sphere
(radius * scale), conservative (a box around the sphere in eye space, its
nearest and farthest depth).  Returns 0 when the light reaches no pixel of
the view, 1 when it set a scissor (RB_DlightScissorEnd restores the view's),
2 when the whole view may be lit (nothing to do).
=================
*/
static int RB_DlightScissor(const dlight_t* dl, float scale) {
    const float* m = backEnd.viewParms.world.modelMatrix;
    const float* p = backEnd.viewParms.projectionMatrix;
    const float* o = dl->origin;
    float r = dl->radius * scale, ex, ey, d, lo, hi, x0, x1, y0, y1;
    int vx = backEnd.viewParms.viewportX, vy = backEnd.viewParms.viewportY;
    int vw = backEnd.viewParms.viewportWidth, vh = backEnd.viewParms.viewportHeight;
    int box[4];

    // only the usual perspective projection (no stereo shift, no ortho)
    if (p[11] != -1.0f || p[15] != 0.0f || p[12] != 0.0f || p[13] != 0.0f || p[1] != 0.0f || p[4] != 0.0f ||
        p[0] <= 0.0f || p[5] <= 0.0f) {
        return 2;
    }
    ex = m[0] * o[0] + m[4] * o[1] + m[8] * o[2] + m[12];
    ey = m[1] * o[0] + m[5] * o[1] + m[9] * o[2] + m[13];
    d = -(m[2] * o[0] + m[6] * o[1] + m[10] * o[2] + m[14]);
    if (d + r <= 0.0f) {
        return 0;  // all behind the eye
    }
    if (d - r < 1.0f) {
        return 2;  // reaches the eye
    }

    // x/d over the box: the largest numerator over the smallest positive depth
    hi = ex + r;
    lo = ex - r;
    x1 = p[0] * (hi >= 0.0f ? hi / (d - r) : hi / (d + r)) - p[8];
    x0 = p[0] * (lo >= 0.0f ? lo / (d + r) : lo / (d - r)) - p[8];
    hi = ey + r;
    lo = ey - r;
    y1 = p[5] * (hi >= 0.0f ? hi / (d - r) : hi / (d + r)) - p[9];
    y0 = p[5] * (lo >= 0.0f ? lo / (d + r) : lo / (d - r)) - p[9];
    if (x1 <= -1.0f || x0 >= 1.0f || y1 <= -1.0f || y0 >= 1.0f) {
        return 0;
    }
    if (x0 <= -1.0f && x1 >= 1.0f && y0 <= -1.0f && y1 >= 1.0f) {
        return 2;
    }

    box[0] = vx + MAX(0, (int)floor((Com_Clamp(-1.0f, 1.0f, x0) * 0.5f + 0.5f) * vw) - 1);
    box[1] = vy + MAX(0, (int)floor((Com_Clamp(-1.0f, 1.0f, y0) * 0.5f + 0.5f) * vh) - 1);
    box[2] = vx + MIN(vw, (int)ceil((Com_Clamp(-1.0f, 1.0f, x1) * 0.5f + 0.5f) * vw) + 1) - box[0];
    box[3] = vy + MIN(vh, (int)ceil((Com_Clamp(-1.0f, 1.0f, y1) * 0.5f + 0.5f) * vh) + 1) - box[1];
    if (box[2] <= 0 || box[3] <= 0) {
        return 0;
    }
    qglScissor(box[0], box[1], box[2], box[3]);
    return 1;
}

static void RB_DlightScissorEnd(void) {
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, backEnd.viewParms.viewportWidth,
               backEnd.viewParms.viewportHeight);
}

static void ProjectDlightTexture(void) {
    int l;
    qboolean scissored = qfalse;
    vec3_t origin;
    float scale;
    float radius;
    int deformGen;
    vec5_t deformParams;

    if (!backEnd.refdef.num_dlights) {
        return;
    }

    ComputeDeformValues(&deformGen, deformParams);

    for (l = 0; l < backEnd.refdef.num_dlights; l++) {
        dlight_t* dl;
        shaderProgram_t* sp;
        vec4_t vector;
        int scissor;

        if (!(tess.dlightBits & (1 << l))) {
            continue;
        }

        dl = &backEnd.refdef.dlights[l];
        // the projected texture reaches |xy| <= r / 2 and |z| <= r around the
        // light: inside 1.25 r (a scaled model's local space: no scissor)
        scissor = backEnd.currentEntity && backEnd.currentEntity->e.nonNormalizedAxes ? 2 : RB_DlightScissor(dl, 1.25f);
        if (!scissor) {
            continue;
        }
        if (scissor == 1) {
            scissored = qtrue;
        } else if (scissored) {
            RB_DlightScissorEnd();  // this one may light all of the view
            scissored = qfalse;
        }
        VectorCopy(dl->transformed, origin);
        radius = dl->radius;
        scale = 1.0f / radius;

        sp = &tr.dlightShader[deformGen == DGEN_NONE ? 0 : 1];

        backEnd.pc.c_dlightDraws++;

        GLSL_BindProgram(sp);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

        GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

        GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
        if (deformGen != DGEN_NONE) {
            GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
            GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
        }

        vector[0] = dl->color[0];
        vector[1] = dl->color[1];
        vector[2] = dl->color[2];
        vector[3] = 1.0f;
        GLSL_SetUniformVec4(sp, UNIFORM_COLOR, vector);

        vector[0] = origin[0];
        vector[1] = origin[1];
        vector[2] = origin[2];
        vector[3] = scale;
        GLSL_SetUniformVec4(sp, UNIFORM_DLIGHTINFO, vector);

        GL_BindToTMU(tr.dlightImage, TB_COLORMAP);

        RB_DlightShadowUniforms(sp, dl);

        if (dl->additive) {
            GL_State(GLS_ATEST_GT_0 | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL);
        } else {
            GL_State(GLS_ATEST_GT_0 | GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL);
        }

        GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 1);

        R_DrawElements(tess.numIndexes, tess.firstIndex);

        backEnd.pc.c_totalIndexes += tess.numIndexes;
        backEnd.pc.c_dlightIndexes += tess.numIndexes;
        backEnd.pc.c_dlightVertexes += tess.numVertexes;
    }
    if (scissored) {
        RB_DlightScissorEnd();
    }
}

static void ComputeShaderColors(shaderStage_t* pStage, vec4_t baseColor, vec4_t vertColor, int blend) {
    fog_t* fog;

    baseColor[0] =
        baseColor[1] =
            baseColor[2] =
                baseColor[3] = 1.0f;

    vertColor[0] =
        vertColor[1] =
            vertColor[2] =
                vertColor[3] = 0.0f;

    switch (pStage->rgbGen) {
        case CGEN_EXACT_VERTEX:
        case CGEN_EXACT_VERTEX_LIT:
            baseColor[0] =
                baseColor[1] =
                    baseColor[2] =
                        baseColor[3] = 0.0f;

            vertColor[0] =
                vertColor[1] =
                    vertColor[2] =
                        vertColor[3] = 1.0f;
            break;
        case CGEN_CONST:
            baseColor[0] = pStage->constantColor[0] / 255.0f;
            baseColor[1] = pStage->constantColor[1] / 255.0f;
            baseColor[2] = pStage->constantColor[2] / 255.0f;
            baseColor[3] = pStage->constantColor[3] / 255.0f;
            break;
        case CGEN_VERTEX:
        case CGEN_VERTEX_LIT:
            baseColor[0] =
                baseColor[1] =
                    baseColor[2] =
                        baseColor[3] = 0.0f;

            vertColor[0] =
                vertColor[1] =
                    vertColor[2] = tr.identityLight;
            vertColor[3] = 1.0f;
            break;
        case CGEN_ONE_MINUS_VERTEX:
            baseColor[0] =
                baseColor[1] =
                    baseColor[2] = tr.identityLight;

            vertColor[0] =
                vertColor[1] =
                    vertColor[2] = -tr.identityLight;
            break;
        case CGEN_FOG:
            fog = tr.world->fogs + tess.fogNum;

            baseColor[0] = ((unsigned char*)(&fog->colorInt))[0] / 255.0f;
            baseColor[1] = ((unsigned char*)(&fog->colorInt))[1] / 255.0f;
            baseColor[2] = ((unsigned char*)(&fog->colorInt))[2] / 255.0f;
            baseColor[3] = ((unsigned char*)(&fog->colorInt))[3] / 255.0f;
            break;
        case CGEN_WAVEFORM:
            baseColor[0] =
                baseColor[1] =
                    baseColor[2] = RB_CalcWaveColorSingle(&pStage->rgbWave);
            break;
        case CGEN_ENTITY:
            if (backEnd.currentEntity) {
                baseColor[0] = ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[0] / 255.0f;
                baseColor[1] = ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[1] / 255.0f;
                baseColor[2] = ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[2] / 255.0f;
                baseColor[3] = ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
            }
            break;
        case CGEN_ONE_MINUS_ENTITY:
            if (backEnd.currentEntity) {
                baseColor[0] = 1.0f - ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[0] / 255.0f;
                baseColor[1] = 1.0f - ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[1] / 255.0f;
                baseColor[2] = 1.0f - ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[2] / 255.0f;
                baseColor[3] = 1.0f - ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
            }
            break;
        case CGEN_IDENTITY:
        case CGEN_LIGHTING_DIFFUSE:
            break;
        case CGEN_IDENTITY_LIGHTING:
        case CGEN_BAD:
            baseColor[0] =
                baseColor[1] =
                    baseColor[2] = tr.identityLight;
            break;
    }

    switch (pStage->alphaGen) {
        case AGEN_SKIP:
            break;
        case AGEN_CONST:
            baseColor[3] = pStage->constantColor[3] / 255.0f;
            vertColor[3] = 0.0f;
            break;
        case AGEN_WAVEFORM:
            baseColor[3] = RB_CalcWaveAlphaSingle(&pStage->alphaWave);
            vertColor[3] = 0.0f;
            break;
        case AGEN_ENTITY:
            if (backEnd.currentEntity) {
                baseColor[3] = ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
            }
            vertColor[3] = 0.0f;
            break;
        case AGEN_ONE_MINUS_ENTITY:
            if (backEnd.currentEntity) {
                baseColor[3] = 1.0f - ((unsigned char*)backEnd.currentEntity->e.shaderRGBA)[3] / 255.0f;
            }
            vertColor[3] = 0.0f;
            break;
        case AGEN_VERTEX:
            baseColor[3] = 0.0f;
            vertColor[3] = 1.0f;
            break;
        case AGEN_ONE_MINUS_VERTEX:
            baseColor[3] = 1.0f;
            vertColor[3] = -1.0f;
            break;
        case AGEN_IDENTITY:
        case AGEN_LIGHTING_SPECULAR:
        case AGEN_PORTAL:
            baseColor[3] = 1.0f;
            vertColor[3] = 0.0f;
            break;
    }

#if 0
	if(r_greyscale->integer)
	{
		int scale;

		for(i = 0; i < tess.numVertexes; i++)
		{
			scale = (tess.svars.colors[i][0] + tess.svars.colors[i][1] + tess.svars.colors[i][2]) / 3;
			tess.svars.colors[i][0] = tess.svars.colors[i][1] = tess.svars.colors[i][2] = scale;
		}
	}
#endif
}

static void ComputeFogValues(vec4_t fogDistanceVector, vec4_t fogDepthVector, float* eyeT) {
    fog_t* fog;
    vec3_t local;

    if (!tess.fogNum)
        return;

    fog = tr.world->fogs + tess.fogNum;

    VectorSubtract(backEnd.or.origin, backEnd.viewParms.or.origin, local);
    fogDistanceVector[0] = -backEnd.or.modelMatrix[2];
    fogDistanceVector[1] = -backEnd.or.modelMatrix[6];
    fogDistanceVector[2] = -backEnd.or.modelMatrix[10];
    fogDistanceVector[3] = DotProduct(local, backEnd.viewParms.or.axis[0]);

    VectorScale4(fogDistanceVector, fog->tcScale, fogDistanceVector);

    if (fog->hasSurface) {
        fogDepthVector[0] = fog->surface[0] * backEnd.or.axis[0][0] +
                            fog->surface[1] * backEnd.or.axis[0][1] + fog->surface[2] * backEnd.or.axis[0][2];
        fogDepthVector[1] = fog->surface[0] * backEnd.or.axis[1][0] +
                            fog->surface[1] * backEnd.or.axis[1][1] + fog->surface[2] * backEnd.or.axis[1][2];
        fogDepthVector[2] = fog->surface[0] * backEnd.or.axis[2][0] +
                            fog->surface[1] * backEnd.or.axis[2][1] + fog->surface[2] * backEnd.or.axis[2][2];
        fogDepthVector[3] = -fog->surface[3] + DotProduct(backEnd.or.origin, fog->surface);

        *eyeT = DotProduct(backEnd.or.viewOrigin, fogDepthVector) + fogDepthVector[3];
    } else {
        *eyeT = 1;
    }
}

static void ComputeFogColorMask(shaderStage_t* pStage, vec4_t fogColorMask) {
    switch (pStage->adjustColorsForFog) {
        case ACFF_MODULATE_RGB:
            fogColorMask[0] =
                fogColorMask[1] =
                    fogColorMask[2] = 1.0f;
            fogColorMask[3] = 0.0f;
            break;
        case ACFF_MODULATE_ALPHA:
            fogColorMask[0] =
                fogColorMask[1] =
                    fogColorMask[2] = 0.0f;
            fogColorMask[3] = 1.0f;
            break;
        case ACFF_MODULATE_RGBA:
            fogColorMask[0] =
                fogColorMask[1] =
                    fogColorMask[2] =
                        fogColorMask[3] = 1.0f;
            break;
        default:
            fogColorMask[0] =
                fogColorMask[1] =
                    fogColorMask[2] =
                        fogColorMask[3] = 0.0f;
            break;
    }
}

static void RB_SetAoParams(shaderProgram_t* sp, qboolean on);
static void RB_SetWetParams(shaderProgram_t* sp, qboolean on);
static void RB_SetContactShadowParams(shaderProgram_t* sp, qboolean on);
static void RB_SetContactShadowParamsMode(shaderProgram_t* sp, qboolean on, qboolean decal);
static qboolean RB_ContactShadowDecalReceiver(const shaderCommands_t* input);
static qboolean RB_SunMaskView(void);

static void ForwardDlight(void) {
    int l;
    qboolean scissored = qfalse;
    float radius;
    shaderProgram_t* shadowed = NULL;  // the program last given a light's shadow

    int deformGen;
    vec5_t deformParams;

    vec4_t fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
    float eyeT = 0;

    shaderCommands_t* input = &tess;
    shaderStage_t* pStage = tess.xstages[0];

    if (!backEnd.refdef.num_dlights) {
        return;
    }

    ComputeDeformValues(&deformGen, deformParams);

    ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);

    for (l = 0; l < backEnd.refdef.num_dlights; l++) {
        dlight_t* dl;
        shaderProgram_t* sp;
        vec4_t vector;
        vec4_t texMatrix[8];
        int scissor;

        if (!(tess.dlightBits & (1 << l))) {
            continue;
        }

        dl = &backEnd.refdef.dlights[l];
        radius = dl->radius;
        // no light past the radius (CalcLightAttenuation): only its pixels
        scissor = RB_DlightScissor(dl, 1.0f);
        if (!scissor) {
            continue;
        }
        if (scissor == 1) {
            scissored = qtrue;
        } else if (scissored) {
            RB_DlightScissorEnd();  // this one may light all of the view
            scissored = qfalse;
        }

        {
            int index = pStage->glslShaderIndex;

            index &= ~LIGHTDEF_LIGHTTYPE_MASK;
            index |= LIGHTDEF_USE_LIGHT_VECTOR;

            sp = &tr.lightallShader[index];
        }

        backEnd.pc.c_lightallDraws++;

        GLSL_BindProgram(sp);

        // a dynamic light is direct light: no ambient occlusion, and its own
        // direction, not the one the contact shadows were marched along
        RB_SetAoParams(sp, qfalse);
        RB_SetContactShadowParams(sp, qfalse);
        // FX-42: but its highlight is as sharp as the wet surface it lights
        RB_SetWetParams(sp, R_WetnessActive() && tess.shader->sort <= SS_OPAQUE &&
                                !(backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK)));
        // and no indirect light either: the base pass added it
        RB_SsgiSetParams(sp, NULL, NULL);

        // r_dlightShadows: its shadow, if it has one
        RB_DlightShadowUniforms(sp, dl);
        shadowed = sp;

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
        GLSL_SetUniformVec3(sp, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
        GLSL_SetUniformVec3(sp, UNIFORM_LOCALVIEWORIGIN, backEnd.or.viewOrigin);

        GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

        GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
        if (deformGen != DGEN_NONE) {
            GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
            GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
        }

        if (input->fogNum) {
            vec4_t fogColorMask;

            GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
            GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
            GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);

            ComputeFogColorMask(pStage, fogColorMask);

            GLSL_SetUniformVec4(sp, UNIFORM_FOGCOLORMASK, fogColorMask);
        }

        {
            vec4_t baseColor;
            vec4_t vertColor;

            ComputeShaderColors(pStage, baseColor, vertColor, GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE);

            GLSL_SetUniformVec4(sp, UNIFORM_BASECOLOR, baseColor);
            GLSL_SetUniformVec4(sp, UNIFORM_VERTCOLOR, vertColor);
        }

        if (pStage->alphaGen == AGEN_PORTAL) {
            GLSL_SetUniformFloat(sp, UNIFORM_PORTALRANGE, tess.shader->portalRange);
        }

        GLSL_SetUniformInt(sp, UNIFORM_COLORGEN, pStage->rgbGen);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHAGEN, pStage->alphaGen);

        GLSL_SetUniformVec3(sp, UNIFORM_DIRECTEDLIGHT, dl->color);

        VectorSet(vector, 0, 0, 0);
        GLSL_SetUniformVec3(sp, UNIFORM_AMBIENTLIGHT, vector);

        VectorCopy(dl->origin, vector);
        vector[3] = 1.0f;
        GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);

        GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, radius);

        GLSL_SetUniformVec4(sp, UNIFORM_NORMALSCALE, pStage->normalScale);
        GLSL_SetUniformVec4(sp, UNIFORM_SPECULARSCALE, pStage->specularScale);

        GL_State(GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE | GLS_DEPTHFUNC_EQUAL);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

        if (pStage->bundle[TB_DIFFUSEMAP].image[0])
            R_BindAnimatedImageToTMU(&pStage->bundle[TB_DIFFUSEMAP], TB_DIFFUSEMAP);

        if (pStage->bundle[TB_NORMALMAP].image[0]) {
            R_BindAnimatedImageToTMU(&pStage->bundle[TB_NORMALMAP], TB_NORMALMAP);
        } else if (r_normalMapping->integer)
            GL_BindToTMU(tr.whiteImage, TB_NORMALMAP);

        if (pStage->bundle[TB_SPECULARMAP].image[0]) {
            R_BindAnimatedImageToTMU(&pStage->bundle[TB_SPECULARMAP], TB_SPECULARMAP);
        } else if (r_specularMapping->integer)
            GL_BindToTMU(tr.whiteImage, TB_SPECULARMAP);

        {
            vec4_t enableTextures;

            VectorSet4(enableTextures, 0.0f, 0.0f, 0.0f, 0.0f);
            GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enableTextures);
        }

        if (r_dlightMode->integer >= 2)
            GL_BindToTMU(tr.shadowCubemaps[l], TB_SHADOWMAP);

        ComputeTexMods(pStage, TB_DIFFUSEMAP, texMatrix);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, texMatrix[0]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, texMatrix[1]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, texMatrix[2]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, texMatrix[3]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, texMatrix[4]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, texMatrix[5]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, texMatrix[6]);
        GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, texMatrix[7]);

        GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, pStage->bundle[0].tcGen);

        R_DrawElements(input->numIndexes, input->firstIndex);

        backEnd.pc.c_totalIndexes += tess.numIndexes;
        backEnd.pc.c_dlightIndexes += tess.numIndexes;
        backEnd.pc.c_dlightVertexes += tess.numVertexes;
    }
    if (scissored) {
        RB_DlightScissorEnd();
    }
    // the same program lights models with the light grid: no shadow lookup there
    if (shadowed) {
        RB_DlightShadowUniforms(shadowed, NULL);
    }
}

static void ProjectPshadowVBOGLSL(void) {
    int l;
    vec3_t origin;
    float radius;

    int deformGen;
    vec5_t deformParams;

    shaderCommands_t* input = &tess;

    if (!backEnd.refdef.num_pshadows) {
        return;
    }

    ComputeDeformValues(&deformGen, deformParams);

    for (l = 0; l < backEnd.refdef.num_pshadows; l++) {
        pshadow_t* ps;
        shaderProgram_t* sp;
        vec4_t vector;

        if (!(tess.pshadowBits & (1 << l))) {
            continue;
        }

        ps = &backEnd.refdef.pshadows[l];
        VectorCopy(ps->lightOrigin, origin);
        radius = ps->lightRadius;

        sp = &tr.pshadowShader;

        GLSL_BindProgram(sp);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

        VectorCopy(origin, vector);
        vector[3] = 1.0f;
        GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);

        VectorScale(ps->lightViewAxis[0], 1.0f / ps->viewRadius, vector);
        GLSL_SetUniformVec3(sp, UNIFORM_LIGHTFORWARD, vector);

        VectorScale(ps->lightViewAxis[1], 1.0f / ps->viewRadius, vector);
        GLSL_SetUniformVec3(sp, UNIFORM_LIGHTRIGHT, vector);

        VectorScale(ps->lightViewAxis[2], 1.0f / ps->viewRadius, vector);
        GLSL_SetUniformVec3(sp, UNIFORM_LIGHTUP, vector);

        GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, radius);

        VectorSet4(vector, Com_Clamp(0.0f, 1.0f, r_playerShadowSoftness->value) * 0.03f,
                   Com_Clamp(0.0f, 1.0f, r_playerShadowStrength->value), 0.0f, 0.0f);
        GLSL_SetUniformVec4(sp, UNIFORM_EFFECTPARAMS, vector);

        // where the contact shadows already darkened the surface, add only
        // the darkness that is missing (r_contactShadows)
        RB_SetContactShadowParamsMode(sp, R_ContactShadowActive() && !(backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK)) &&
                                              RB_ContactShadowDecalReceiver(input), qtrue);

        GL_State(GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

        GL_BindToTMU(tr.pshadowMaps[l], TB_DIFFUSEMAP);

        R_DrawElements(input->numIndexes, input->firstIndex);

        backEnd.pc.c_totalIndexes += tess.numIndexes;
    }
}

static void RB_FogPass(void) {
    fog_t* fog;
    vec4_t color;
    vec4_t fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
    float eyeT = 0;
    shaderProgram_t* sp;

    int deformGen;
    vec5_t deformParams;

    ComputeDeformValues(&deformGen, deformParams);

    {
        int index = 0;

        if (deformGen != DGEN_NONE)
            index |= FOGDEF_USE_DEFORM_VERTEXES;

        if (glState.vertexAnimation)
            index |= FOGDEF_USE_VERTEX_ANIMATION;
        else if (glState.boneAnimation)
            index |= FOGDEF_USE_BONE_ANIMATION;

        sp = &tr.fogShader[index];
    }

    backEnd.pc.c_fogDraws++;

    GLSL_BindProgram(sp);

    fog = tr.world->fogs + tess.fogNum;

    GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

    GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

    if (glState.boneAnimation) {
        GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
    }

    GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
    if (deformGen != DGEN_NONE) {
        GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
        GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
    }

    color[0] = ((unsigned char*)(&fog->colorInt))[0] / 255.0f;
    color[1] = ((unsigned char*)(&fog->colorInt))[1] / 255.0f;
    color[2] = ((unsigned char*)(&fog->colorInt))[2] / 255.0f;
    color[3] = ((unsigned char*)(&fog->colorInt))[3] / 255.0f;
    GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);

    ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);

    GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
    GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
    GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);

    if (tess.shader->fogPass == FP_EQUAL) {
        GL_State(GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA | GLS_DEPTHFUNC_EQUAL);
    } else {
        GL_State(GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    }
    GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

    R_DrawElements(tess.numIndexes, tess.firstIndex);
}

static unsigned int RB_CalcShaderVertexAttribs(shaderCommands_t* input) {
    unsigned int vertexAttribs = input->shader->vertexAttribs;

    // the material pass of the screen space reflections needs the normals of every surface
    if (backEnd.ssrFill)
        vertexAttribs |= ATTR_NORMAL;

    // the caustic pass: normals, the lightmap coordinates and the vertex light
    if (backEnd.causticFill)
        vertexAttribs |= ATTR_NORMAL | ATTR_LIGHTCOORD | ATTR_COLOR;

    if (glState.vertexAnimation) {
        vertexAttribs |= ATTR_POSITION2;
        if (vertexAttribs & ATTR_NORMAL) {
            vertexAttribs |= ATTR_NORMAL2;
            vertexAttribs |= ATTR_TANGENT2;
        }
    }

    return vertexAttribs;
}

/*
Whether the ambient occlusion (tr_ao.c) and the contact shadows
(tr_contactshadow.c) darken this stage: only baked light, the lightmap and
the light grid, on opaque surfaces of the main view.  Dynamic lights, the sun of r_sunlightMode 2 and anything added on top
(glows, additive passes) keep their full strength.
*/
static qboolean RB_BakedLightStage(const shaderCommands_t* input, const shaderStage_t* pStage) {
    if (backEnd.depthFill || input->shader->sort > SS_OPAQUE || r_lightmap->integer)
        return qfalse;
    // the view weapon is drawn squashed into the near depth range
    if (backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK))
        return qfalse;
    if (pStage->glslShaderGroup == tr.lightallShader)
        return (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) != 0;
    if ((pStage->stateBits & GLS_DSTBLEND_BITS) == GLS_DSTBLEND_ONE)
        return qfalse;
    if (pStage->bundle[0].isLightmap)
        return qtrue;
    switch (pStage->rgbGen) {
        case CGEN_LIGHTING_DIFFUSE:
        case CGEN_EXACT_VERTEX:
        case CGEN_VERTEX:
        case CGEN_EXACT_VERTEX_LIT:
        case CGEN_VERTEX_LIT:
            return qtrue;
        default:
            return qfalse;
    }
}

/*
A lightall stage without light of its own whose colour is the light baked
into the vertices (r_vertexLight collapses the lightmap into them): the
contact shadows take their share of it.  The ambient occlusion keeps to
RB_BakedLightStage, as it always has.
*/
static qboolean RB_VertexLitStage(const shaderCommands_t* input, const shaderStage_t* pStage) {
    if (backEnd.depthFill || input->shader->sort > SS_OPAQUE || r_lightmap->integer)
        return qfalse;
    if (backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK))
        return qfalse;
    if (pStage->glslShaderGroup != tr.lightallShader || (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK))
        return qfalse;
    if ((pStage->stateBits & GLS_DSTBLEND_BITS) == GLS_DSTBLEND_ONE)
        return qfalse;
    switch (pStage->rgbGen) {
        case CGEN_LIGHTING_DIFFUSE:
        case CGEN_EXACT_VERTEX:
        case CGEN_VERTEX:
        case CGEN_EXACT_VERTEX_LIT:
        case CGEN_VERTEX_LIT:
            return qtrue;
        default:
            return qfalse;
    }
}

/*
The contact shadows: the visibility the main pass multiplies the direct share
of the light by.  y is the share of a light that is not split (generic, the
fast path of lightall) taken as direct, as lightall splits a lightmap.
*/
static void RB_SetContactShadowParams(shaderProgram_t* sp, qboolean on) {
    RB_SetContactShadowParamsMode(sp, on, qfalse);
}

/*
decal: the stage is a shadow multiplied over what is already drawn (the
blob shadow, r_playerShadows): it adds only the darkness the contact shadow
has not already given, the darker of the two, not both.  What the main pass
gave is mix(1, c, y) of the light; with r_ao the main pass took min(occlusion,
c), so beyond the occlusion only min(ao, c) / ao: w 1 has the decal read the
occlusion (2 with its multiple bounce), as the main pass did.
*/
static void RB_SetContactShadowParamsMode(shaderProgram_t* sp, qboolean on, qboolean decal) {
    vec4_t params;

    if (!r_contactShadows->integer)
        return;
    VectorSet4(params, 0.0f, 0.0f, 0.0f, 0.0f);
    if (on) {
        RB_ContactShadowBindResult();
        params[0] = 1.0f;
        params[1] = 0.75f;
        params[2] = decal ? 1.0f : 0.0f;
        if (decal && R_AoActive()) {
            RB_AoBindResult();
            params[3] = r_aoMultiBounce->integer ? 2.0f : 1.0f;
        } else if (!decal) {
            // lightall: marched toward the sun, they join its screen shadow mask
            params[3] = R_ContactShadowSunLit() ? 1.0f : 0.0f;
        }
    }
    GLSL_SetUniformVec4(sp, UNIFORM_CONTACTSHADOWPARAMS, params);
}

/*
Whether lightall stages take the contact shadow into the sun's screen shadow
mask in this view (r_sunShadows, r_sunlightMode 1, contact shadows marched
toward the sun): min(mask, c) on the sun's share where the sun reaches, the
direct share of the baked light where it does not; a shadow decal cannot tell
the two apart (it does not read the mask), so it does not take anything back.
*/
static qboolean RB_SunMaskView(void) {
    return R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && R_ContactShadowSunLit();
}

/*
A shadow decal over this receiver (r_playerShadows: the receiver is the
batch being drawn) may take back what the contact shadow gave: not over a
lightall stage that took it through the sun mask, where taking back
mix(1, c, y) would brighten the surface.  There the decal darkens as without
contact shadows: never lighter than with them off, at worst both shadows.
*/
static qboolean RB_ContactShadowDecalReceiver(const shaderCommands_t* input) {
    int stage;

    if (!RB_SunMaskView())
        return qtrue;
    for (stage = 0; stage < MAX_SHADER_STAGES; stage++) {
        const shaderStage_t* pStage = input->xstages[stage];

        if (!pStage)
            break;
        if (pStage->glslShaderGroup == tr.lightallShader && (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK))
            return qfalse;
    }
    return qtrue;
}

static void RB_SetAoParams(shaderProgram_t* sp, qboolean on) {
    vec4_t params;

    if (!r_ao->integer)
        return;
    VectorSet4(params, 0.0f, 0.0f, 0.0f, 0.0f);
    if (on) {
        RB_AoBindResult();
        params[0] = 1.0f;
        params[1] = Com_Clamp(0.0f, 1.0f, r_aoDetail->value);
        params[2] = r_aoMultiBounce->integer ? 1.0f : 0.0f;
    }
    GLSL_SetUniformVec4(sp, UNIFORM_AOPARAMS, params);
}

/*
FX-42: whether the wetness mask (r_wetness, tr_fluid.c) applies to this
stage: lightall's lit stages of opaque surfaces in the main view, the mask
being made from the prepass depth of what is opaque.  The view weapon is
never wet.
*/
static qboolean RB_WetStage(const shaderCommands_t* input, const shaderStage_t* pStage) {
    if (!R_WetnessActive() || backEnd.depthFill || input->shader->sort > SS_OPAQUE)
        return qfalse;
    if (backEnd.currentEntity && (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK))
        return qfalse;
    return pStage->glslShaderGroup == tr.lightallShader && (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) != 0;
}

static void RB_SetWetParams(shaderProgram_t* sp, qboolean on) {
    vec4_t params;

    if (!r_wetness->integer)
        return;
    VectorSet4(params, 0.0f, 0.0f, 0.0f, 0.0f);
    if (on) {
        RB_WetnessBind(WET_TMU);
        params[0] = 1.0f;
        params[1] = Com_Clamp(0.0f, 2.0f, r_wetnessStrength->value);
    }
    GLSL_SetUniformVec4(sp, UNIFORM_WETPARAMS, params);
}

static void RB_IterateStagesGeneric(shaderCommands_t* input) {
    int stage;

    vec4_t fogDistanceVector, fogDepthVector = {0, 0, 0, 0};
    float eyeT = 0;

    int deformGen;
    vec5_t deformParams;

    qboolean renderToCubemap = tr.renderCubeFbo && glState.currentFBO == tr.renderCubeFbo;

    ComputeDeformValues(&deformGen, deformParams);

    ComputeFogValues(fogDistanceVector, fogDepthVector, &eyeT);

    for (stage = 0; stage < MAX_SHADER_STAGES; stage++) {
        shaderStage_t* pStage = input->xstages[stage];
        shaderProgram_t* sp;
        vec4_t texMatrix[8];
        qboolean ssrWorld = qfalse, ssrLit = qfalse;
        vec4_t ssrParams;

        if (!pStage) {
            break;
        }

        if (backEnd.velocityFill) {
            // r_taa: the motion of the entity, once for the batch (tr_taa.c)
            RB_TaaMotionStage(input);
            break;
        }

        if (backEnd.causticFill) {
            // the water caustics (tr_caustics.c): one program for every surface
            sp = RB_CausticsProgram();
        } else if (backEnd.ssrFill) {
            // the material pass of the screen space reflections (tr_ssr.c) draws
            // only what may reflect; it tests against the prepass depth, so
            // whatever stands in front still hides it
            ssrWorld = !backEnd.currentEntity || backEnd.currentEntity == &tr.worldEntity;
            ssrLit = R_SsrStageLit(pStage);
            if (!R_SsrMaterialParams(input->shader, pStage, ssrWorld, ssrLit, ssrParams))
                break;
            sp = RB_SsrMaterialProgram();
        } else if (backEnd.depthFill) {
            if (pStage->glslShaderGroup == tr.lightallShader) {
                int index = 0;

                if (backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity) {
                    if (glState.boneAnimation) {
                        index |= LIGHTDEF_ENTITY_BONE_ANIMATION;
                    } else {
                        index |= LIGHTDEF_ENTITY_VERTEX_ANIMATION;
                    }
                }

                if (pStage->stateBits & GLS_ATEST_BITS) {
                    index |= LIGHTDEF_USE_TCGEN_AND_TCMOD;
                }

                sp = &pStage->glslShaderGroup[index];
            } else {
                int shaderAttribs = 0;

                if (tess.shader->numDeforms && !ShaderRequiresCPUDeforms(tess.shader)) {
                    shaderAttribs |= GENERICDEF_USE_DEFORM_VERTEXES;
                }

                if (glState.vertexAnimation) {
                    shaderAttribs |= GENERICDEF_USE_VERTEX_ANIMATION;
                } else if (glState.boneAnimation) {
                    shaderAttribs |= GENERICDEF_USE_BONE_ANIMATION;
                }

                if (pStage->stateBits & GLS_ATEST_BITS) {
                    shaderAttribs |= GENERICDEF_USE_TCGEN_AND_TCMOD;
                }

                sp = &tr.genericShader[shaderAttribs];
            }
        } else if (pStage->glslShaderGroup == tr.lightallShader) {
            int index = pStage->glslShaderIndex;

            if (backEnd.currentEntity && backEnd.currentEntity != &tr.worldEntity) {
                if (glState.boneAnimation) {
                    index |= LIGHTDEF_ENTITY_BONE_ANIMATION;
                } else {
                    index |= LIGHTDEF_ENTITY_VERTEX_ANIMATION;
                }
            }

            if (R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && (index & LIGHTDEF_LIGHTTYPE_MASK)) {
                index |= LIGHTDEF_USE_SHADOWMAP;
            }

            if (r_lightmap->integer && ((index & LIGHTDEF_LIGHTTYPE_MASK) == LIGHTDEF_USE_LIGHTMAP)) {
                index = LIGHTDEF_USE_TCGEN_AND_TCMOD;
            }

            sp = &pStage->glslShaderGroup[index];

            backEnd.pc.c_lightallDraws++;
        } else {
            sp = GLSL_GetGenericShaderProgram(stage);

            backEnd.pc.c_genericDraws++;
        }

        GLSL_BindProgram(sp);

        if (!backEnd.depthFill) {
            qboolean baked = RB_BakedLightStage(input, pStage);

            RB_SetAoParams(sp, baked && R_AoActive());
            if (input->shader->shadowDecal)
                // the blob does not know what it lies on: with the sun mask
                // running, the floor is most likely a lightall stage that took
                // the contact shadow into it (RB_ContactShadowDecalReceiver)
                RB_SetContactShadowParamsMode(sp, R_ContactShadowActive() && !RB_SunMaskView(), qtrue);
            else
                RB_SetContactShadowParams(sp, (baked || RB_VertexLitStage(input, pStage)) && R_ContactShadowActive());
            if (pStage->glslShaderGroup == tr.lightallShader)
                RB_SetWetParams(sp, RB_WetStage(input, pStage));
            RB_SsgiSetParams(sp, input, pStage);
        } else if (backEnd.ssrFill) {
            // the material pass reads the same mask: the reflection is as sharp
            // as lightall makes the surface
            RB_SetWetParams(sp, R_WetnessActive());
        }
        RB_SetSoftParams(sp, pStage);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);
        GLSL_SetUniformVec3(sp, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
        GLSL_SetUniformVec3(sp, UNIFORM_LOCALVIEWORIGIN, backEnd.or.viewOrigin);

        GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

        if (glState.boneAnimation) {
            GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
        }

        GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
        if (deformGen != DGEN_NONE) {
            GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
            GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
        }

        if (input->fogNum) {
            GLSL_SetUniformVec4(sp, UNIFORM_FOGDISTANCE, fogDistanceVector);
            GLSL_SetUniformVec4(sp, UNIFORM_FOGDEPTH, fogDepthVector);
            GLSL_SetUniformFloat(sp, UNIFORM_FOGEYET, eyeT);
        }

        if (backEnd.causticFill)
            // light: dst * (caustic + 1 - its mean), over the depth already there (r_causticsDebug 2 shows the masks)
            GL_State(r_causticsDebug->integer == 2 ? GLS_SRCBLEND_ONE | GLS_DSTBLEND_ZERO : GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_SRC_ALPHA);
        else
            GL_State(backEnd.ssrFill ? 0 : backEnd.waterMask ? GLS_DEPTHMASK_TRUE : pStage->stateBits);
        if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_GT_0) {
            GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 1);
        } else if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_LT_80) {
            GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 2);
        } else if ((pStage->stateBits & GLS_ATEST_BITS) == GLS_ATEST_GE_80) {
            GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 3);
        } else {
            GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);
        }

        {
            vec4_t baseColor;
            vec4_t vertColor;

            ComputeShaderColors(pStage, baseColor, vertColor, pStage->stateBits);

            GLSL_SetUniformVec4(sp, UNIFORM_BASECOLOR, baseColor);
            GLSL_SetUniformVec4(sp, UNIFORM_VERTCOLOR, vertColor);
        }

        if (pStage->rgbGen == CGEN_LIGHTING_DIFFUSE) {
            vec4_t vec;

            VectorScale(backEnd.currentEntity->ambientLight, 1.0f / 255.0f, vec);
            GLSL_SetUniformVec3(sp, UNIFORM_AMBIENTLIGHT, vec);

            VectorScale(backEnd.currentEntity->directedLight, 1.0f / 255.0f, vec);
            GLSL_SetUniformVec3(sp, UNIFORM_DIRECTEDLIGHT, vec);

            VectorCopy(backEnd.currentEntity->lightDir, vec);
            vec[3] = 0.0f;
            GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vec);
            GLSL_SetUniformVec3(sp, UNIFORM_MODELLIGHTDIR, backEnd.currentEntity->modelLightDir);

            GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, 0.0f);
        }

        if (pStage->alphaGen == AGEN_PORTAL) {
            GLSL_SetUniformFloat(sp, UNIFORM_PORTALRANGE, tess.shader->portalRange);
        }

        GLSL_SetUniformInt(sp, UNIFORM_COLORGEN, pStage->rgbGen);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHAGEN, pStage->alphaGen);

        if (input->fogNum) {
            vec4_t fogColorMask;

            ComputeFogColorMask(pStage, fogColorMask);

            GLSL_SetUniformVec4(sp, UNIFORM_FOGCOLORMASK, fogColorMask);
        }

        if (r_lightmap->integer) {
            vec4_t st[2];
            VectorSet4(st[0], 1.0f, 0.0f, 0.0f, 0.0f);
            VectorSet4(st[1], 0.0f, 1.0f, 0.0f, 0.0f);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, st[0]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, st[1]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, st[0]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, st[1]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, st[0]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, st[1]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, st[0]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, st[1]);

            GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, TCGEN_LIGHTMAP);
        } else {
            ComputeTexMods(pStage, TB_DIFFUSEMAP, texMatrix);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX0, texMatrix[0]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX1, texMatrix[1]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX2, texMatrix[2]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX3, texMatrix[3]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX4, texMatrix[4]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX5, texMatrix[5]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX6, texMatrix[6]);
            GLSL_SetUniformVec4(sp, UNIFORM_DIFFUSETEXMATRIX7, texMatrix[7]);

            GLSL_SetUniformInt(sp, UNIFORM_TCGEN0, pStage->bundle[0].tcGen);
            if (pStage->bundle[0].tcGen == TCGEN_VECTOR) {
                vec3_t vec;

                VectorCopy(pStage->bundle[0].tcGenVectors[0], vec);
                GLSL_SetUniformVec3(sp, UNIFORM_TCGEN0VECTOR0, vec);
                VectorCopy(pStage->bundle[0].tcGenVectors[1], vec);
                GLSL_SetUniformVec3(sp, UNIFORM_TCGEN0VECTOR1, vec);
            }
        }

        GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

        GLSL_SetUniformVec4(sp, UNIFORM_NORMALSCALE, pStage->normalScale);

        {
            vec4_t specularScale;
            Vector4Copy(pStage->specularScale, specularScale);

            if (renderToCubemap) {
                if (r_pbr->integer)
                    specularScale[1] = 0.0f;
            }

            GLSL_SetUniformVec4(sp, UNIFORM_SPECULARSCALE, specularScale);
        }

        if (backEnd.causticFill) {
            static const mat4_t identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            const qboolean world = !backEnd.currentEntity || backEnd.currentEntity == &tr.worldEntity;

            // the world is drawn untransformed, and its matrix is left unset
            if (world)
                GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, identity);
            RB_CausticsBatch(sp, input, world);

            // meet the depth of the main pass where the two programs round it apart
            qglEnable(GL_POLYGON_OFFSET_FILL);
        } else if (backEnd.ssrFill) {
            static const mat4_t identity = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
            vec4_t enableTextures;

            // the world is drawn untransformed, and its matrix is left unset
            if (ssrWorld)
                GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, identity);

            if (pStage->bundle[TB_DIFFUSEMAP].image[0])
                R_BindAnimatedImageToTMU(&pStage->bundle[TB_DIFFUSEMAP], TB_DIFFUSEMAP);
            else
                GL_BindToTMU(tr.whiteImage, TB_DIFFUSEMAP);

            VectorSet4(enableTextures, 0.0f, 0.0f, 0.0f, 0.0f);
            if (ssrParams[2] > 0.5f) {
                R_BindAnimatedImageToTMU(&pStage->bundle[TB_SPECULARMAP], TB_SPECULARMAP);
                enableTextures[2] = 1.0f;
            }
            // only where lightall adds a cube map reflection itself
            if (ssrLit && r_cubeMapping->integer && !r_pbr->integer && !(tr.viewParms.flags & VPF_NOCUBEMAPS) && input->cubemapIndex)
                enableTextures[3] = 1.0f;
            GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enableTextures);

            GLSL_SetUniformVec4(sp, UNIFORM_EFFECTPARAMS, ssrParams);

            // pass the prepass depth where the single sample raster and the
            // multisampled one disagree by a fraction of a pixel
            qglEnable(GL_POLYGON_OFFSET_FILL);
        } else if (backEnd.depthFill) {
            if (!(pStage->stateBits & GLS_ATEST_BITS))
                GL_BindToTMU(tr.whiteImage, TB_COLORMAP);
            else if (pStage->bundle[TB_COLORMAP].image[0] != 0)
                R_BindAnimatedImageToTMU(&pStage->bundle[TB_COLORMAP], TB_COLORMAP);
        } else if (pStage->glslShaderGroup == tr.lightallShader) {
            int i;
            vec4_t enableTextures;

            if (R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK)) {
                if (tr.screenShadowImage)
                    GL_BindToTMU(tr.screenShadowImage, TB_SHADOWMAP);
                GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTAMBIENT, backEnd.refdef.sunAmbCol);
                if (r_pbr->integer) {
                    vec3_t color;

                    color[0] = backEnd.refdef.sunCol[0] * backEnd.refdef.sunCol[0];
                    color[1] = backEnd.refdef.sunCol[1] * backEnd.refdef.sunCol[1];
                    color[2] = backEnd.refdef.sunCol[2] * backEnd.refdef.sunCol[2];
                    GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTCOLOR, color);
                } else {
                    GLSL_SetUniformVec3(sp, UNIFORM_PRIMARYLIGHTCOLOR, backEnd.refdef.sunCol);
                }
                GLSL_SetUniformVec4(sp, UNIFORM_PRIMARYLIGHTORIGIN, backEnd.refdef.sunDir);
            }

            VectorSet4(enableTextures, 0, 0, 0, 0);
            if ((r_lightmap->integer == 1 || r_lightmap->integer == 2) && pStage->bundle[TB_LIGHTMAP].image[0]) {
                for (i = 0; i < NUM_TEXTURE_BUNDLES; i++) {
                    if (i == TB_COLORMAP)
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_LIGHTMAP], i);
                    else
                        GL_BindToTMU(tr.whiteImage, i);
                }
            } else if (r_lightmap->integer == 3 && pStage->bundle[TB_DELUXEMAP].image[0]) {
                for (i = 0; i < NUM_TEXTURE_BUNDLES; i++) {
                    if (i == TB_COLORMAP)
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_DELUXEMAP], i);
                    else
                        GL_BindToTMU(tr.whiteImage, i);
                }
            } else {
                qboolean light = (pStage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) != 0;
                qboolean fastLight = !(r_normalMapping->integer || r_specularMapping->integer);

                if (pStage->bundle[TB_DIFFUSEMAP].image[0])
                    R_BindAnimatedImageToTMU(&pStage->bundle[TB_DIFFUSEMAP], TB_DIFFUSEMAP);

                if (pStage->bundle[TB_LIGHTMAP].image[0]) {
                    if (r_fullbright->integer)
                        GL_BindToTMU(tr.whiteImage, TB_LIGHTMAP);
                    else
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_LIGHTMAP], TB_LIGHTMAP);
                }

                if (light && !fastLight) {
                    if (pStage->bundle[TB_NORMALMAP].image[0]) {
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_NORMALMAP], TB_NORMALMAP);
                        enableTextures[0] = 1.0f;
                    } else if (r_normalMapping->integer)
                        GL_BindToTMU(tr.whiteImage, TB_NORMALMAP);

                    if (pStage->bundle[TB_DELUXEMAP].image[0]) {
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_DELUXEMAP], TB_DELUXEMAP);
                        enableTextures[1] = 1.0f;
                    } else if (r_deluxeMapping->integer)
                        GL_BindToTMU(tr.whiteImage, TB_DELUXEMAP);

                    if (pStage->bundle[TB_SPECULARMAP].image[0]) {
                        R_BindAnimatedImageToTMU(&pStage->bundle[TB_SPECULARMAP], TB_SPECULARMAP);
                        enableTextures[2] = 1.0f;
                    } else if (r_specularMapping->integer)
                        GL_BindToTMU(tr.whiteImage, TB_SPECULARMAP);
                }

                enableTextures[3] = (r_cubeMapping->integer && !(tr.viewParms.flags & VPF_NOCUBEMAPS) && input->cubemapIndex) ? 1.0f : 0.0f;
            }

            GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enableTextures);
        } else if (pStage->bundle[1].image[0] != 0) {
            R_BindAnimatedImageToTMU(&pStage->bundle[0], 0);
            R_BindAnimatedImageToTMU(&pStage->bundle[1], 1);
        } else {
            R_BindAnimatedImageToTMU(&pStage->bundle[0], 0);
        }

        if (!(tr.viewParms.flags & VPF_NOCUBEMAPS) && input->cubemapIndex && r_cubeMapping->integer) {
            vec4_t vec;
            cubemap_t* cubemap = &tr.cubemaps[input->cubemapIndex - 1];

            if (cubemap->image)
                GL_BindToTMU(cubemap->image, TB_CUBEMAP);

            VectorSubtract(cubemap->origin, backEnd.viewParms.or.origin, vec);
            vec[3] = 1.0f;

            VectorScale4(vec, 1.0f / cubemap->parallaxRadius, vec);

            GLSL_SetUniformVec4(sp, UNIFORM_CUBEMAPINFO, vec);
        }

        R_DrawElements(input->numIndexes, input->firstIndex);

        if (r_lightmap->integer && (pStage->bundle[0].isLightmap || pStage->bundle[1].isLightmap)) {
            break;
        }

        if (backEnd.depthFill)
            break;
    }
}

static void RB_RenderShadowmap(shaderCommands_t* input) {
    int deformGen;
    vec5_t deformParams;

    ComputeDeformValues(&deformGen, deformParams);

    {
        shaderProgram_t* sp = &tr.shadowmapShader[0];

        if (glState.vertexAnimation) {
            sp = &tr.shadowmapShader[SHADOWMAPDEF_USE_VERTEX_ANIMATION];
        } else if (glState.boneAnimation) {
            sp = &tr.shadowmapShader[SHADOWMAPDEF_USE_BONE_ANIMATION];
        }

        vec4_t vector;

        GLSL_BindProgram(sp);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

        GLSL_SetUniformMat4(sp, UNIFORM_MODELMATRIX, backEnd.or.transformMatrix);

        GLSL_SetUniformFloat(sp, UNIFORM_VERTEXLERP, glState.vertexAttribsInterpolation);

        if (glState.boneAnimation) {
            GLSL_SetUniformMat4BoneMatrix(sp, UNIFORM_BONEMATRIX, glState.boneMatrix, glState.boneAnimation);
        }

        GLSL_SetUniformInt(sp, UNIFORM_DEFORMGEN, deformGen);
        if (deformGen != DGEN_NONE) {
            GLSL_SetUniformFloat5(sp, UNIFORM_DEFORMPARAMS, deformParams);
            GLSL_SetUniformFloat(sp, UNIFORM_TIME, tess.shaderTime);
        }

        VectorCopy(backEnd.viewParms.or.origin, vector);
        vector[3] = 1.0f;
        GLSL_SetUniformVec4(sp, UNIFORM_LIGHTORIGIN, vector);
        GLSL_SetUniformFloat(sp, UNIFORM_LIGHTRADIUS, backEnd.viewParms.zFar);

        GL_State(0);
        GLSL_SetUniformInt(sp, UNIFORM_ALPHATEST, 0);

        {

            R_DrawElements(input->numIndexes, input->firstIndex);
        }
    }
}

void RB_StageIteratorGeneric(void) {
    shaderCommands_t* input;
    unsigned int vertexAttribs = 0;

    input = &tess;

    if ((!input->numVertexes || !input->numIndexes) && !RB_EdgeChipPending()) {
        return;
    }

    if (tess.useInternalVao) {
        RB_DeformTessGeometry();
    }

    vertexAttribs = RB_CalcShaderVertexAttribs(input);

    if (tess.useInternalVao) {
        RB_UpdateTessVao(vertexAttribs);
    } else {
        backEnd.pc.c_staticVaoDraws++;
    }

    if (r_logFile->integer) {
        GLimp_LogComment(va("--- RB_StageIteratorGeneric( %s ) ---\n", tess.shader->name));
    }

    if (input->shader->cullType == CT_TWO_SIDED) {
        GL_Cull(CT_TWO_SIDED);
    } else {
        qboolean cullFront = (input->shader->cullType == CT_FRONT_SIDED);

        if (backEnd.viewParms.flags & VPF_DEPTHSHADOW)
            cullFront = !cullFront;

        if (backEnd.viewParms.isMirror)
            cullFront = !cullFront;

        if (backEnd.currentEntity && backEnd.currentEntity->mirrored)
            cullFront = !cullFront;

        if (cullFront)
            GL_Cull(CT_FRONT_SIDED);
        else
            GL_Cull(CT_BACK_SIDED);
    }

    if (input->shader->polygonOffset) {
        qglEnable(GL_POLYGON_OFFSET_FILL);
    }

    if (backEnd.depthFill) {
        RB_IterateStagesGeneric(input);

        if (input->shader->polygonOffset) {
            qglDisable(GL_POLYGON_OFFSET_FILL);
        }

        return;
    }

    if (backEnd.viewParms.flags & VPF_SHADOWMAP) {
        if (input->shader->sort == SS_OPAQUE) {
            RB_RenderShadowmap(input);
        }
        if (input->shader->polygonOffset) {
            qglDisable(GL_POLYGON_OFFSET_FILL);
        }

        return;
    }

    // lava and slime: one procedural program instead of the stages (tr_lava.c)
    if (!RB_LavaSurface(input, RB_IterateStagesGeneric))
        RB_IterateStagesGeneric(input);

    if (glRefConfig.framebufferObject && (r_shadows->integer == 4 || R_EffectActive(r_playerShadows)) && tess.pshadowBits && tess.shader->sort <= SS_OPAQUE && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY))) {
        ProjectPshadowVBOGLSL();
    }

    if (tess.dlightBits && tess.shader->sort <= SS_OPAQUE && r_lightmap->integer == 0 && !(tess.shader->surfaceFlags & (SURF_NODLIGHT | SURF_SKY))) {
        if (tess.shader->numUnfoggedPasses == 1 && tess.xstages[0]->glslShaderGroup == tr.lightallShader && (tess.xstages[0]->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) && r_dlightMode->integer) {
            ForwardDlight();
        } else {
            ProjectDlightTexture();
        }
    }

    if (tess.fogNum && tess.shader->fogPass) {
        RB_FogPass();
    }

    if (input->shader->polygonOffset) {
        qglDisable(GL_POLYGON_OFFSET_FILL);
    }
}

void RB_EndSurface(void) {
    shaderCommands_t* input;

    input = &tess;

    if ((input->numIndexes == 0 || input->numVertexes == 0) && !RB_EdgeChipPending()) {
        return;
    }

    if (input->indexes[SHADER_MAX_INDEXES - 1] != 0) {
        ri.Error(ERR_DROP, "RB_EndSurface() - SHADER_MAX_INDEXES hit");
    }
    if (input->xyz[SHADER_MAX_VERTEXES - 1][0] != 0) {
        ri.Error(ERR_DROP, "RB_EndSurface() - SHADER_MAX_VERTEXES hit");
    }

    if (tess.shader == tr.shadowShader) {
        RB_ShadowTessEnd();
        return;
    }

    if (r_debugSort->integer && r_debugSort->integer < tess.shader->sort) {
        return;
    }

    if (tess.useCacheVao) {
        VaoCache_Commit();
    }

    backEnd.pc.c_shaders++;
    backEnd.pc.c_vertexes += tess.numVertexes + RB_EdgeChipPendingVerts();
    backEnd.pc.c_indexes += tess.numIndexes + RB_EdgeChipPendingIndexes();
    backEnd.pc.c_totalIndexes += (tess.numIndexes + RB_EdgeChipPendingIndexes()) * tess.numPasses;

    tess.currentStageIteratorFunc();

    if (r_showtris->integer) {
        DrawTris(input);
    }
    if (r_shownormals->integer) {
        DrawNormals(input);
    }
    tess.numIndexes = 0;
    tess.numVertexes = 0;
    tess.firstIndex = 0;
    tess.useCacheVao = qfalse;
    tess.useInternalVao = qfalse;
    RB_EdgeChipReset();

    GLimp_LogComment("----------\n");
}
