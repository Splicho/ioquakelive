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
#include "tr_fbo.h"
#include "tr_dsa.h"

backEndData_t* backEndData;
backEndState_t backEnd;

static float s_flipMatrix[16] = {
    0, 0, -1, 0,
    -1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 0, 1};

void GL_BindToTMU(image_t* image, int tmu) {
    GLuint texture = (tmu == TB_COLORMAP) ? tr.defaultImage->texnum : 0;
    GLenum target = GL_TEXTURE_2D;

    if (image) {
        if (image->flags & IMGFLAG_CUBEMAP)
            target = GL_TEXTURE_CUBE_MAP;

        image->frameUsed = tr.frameCount;
        texture = image->texnum;
    } else {
        ri.Printf(PRINT_WARNING, "GL_BindToTMU: NULL image\n");
    }

    GL_BindMultiTexture(GL_TEXTURE0 + tmu, target, texture);
}

void GL_Cull(int cullType) {
    if (glState.faceCulling == cullType) {
        return;
    }

    if (cullType == CT_TWO_SIDED) {
        qglDisable(GL_CULL_FACE);
    } else {
        qboolean cullFront = (cullType == CT_FRONT_SIDED);

        if (glState.faceCulling == CT_TWO_SIDED)
            qglEnable(GL_CULL_FACE);

        if (glState.faceCullFront != cullFront)
            qglCullFace(cullFront ? GL_FRONT : GL_BACK);

        glState.faceCullFront = cullFront;
    }

    glState.faceCulling = cullType;
}

void GL_State(unsigned long stateBits) {
    unsigned long diff = stateBits ^ glState.glStateBits;

    if (!diff) {
        return;
    }

    if (diff & GLS_DEPTHFUNC_BITS) {
        if (stateBits & GLS_DEPTHFUNC_EQUAL) {
            qglDepthFunc(GL_EQUAL);
        } else if (stateBits & GLS_DEPTHFUNC_GREATER) {
            qglDepthFunc(GL_GREATER);
        } else {
            qglDepthFunc(GL_LEQUAL);
        }
    }

    if (diff & (GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS)) {
        uint32_t oldState = glState.glStateBits & (GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS);
        uint32_t newState = stateBits & (GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS);
        uint32_t storedState = glState.storedGlState & (GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS);

        if (oldState == 0) {
            qglEnable(GL_BLEND);
        } else if (newState == 0) {
            qglDisable(GL_BLEND);
        }

        if (newState != 0 && storedState != newState) {
            GLenum srcFactor = GL_ONE, dstFactor = GL_ONE;

            glState.storedGlState &= ~(GLS_SRCBLEND_BITS | GLS_DSTBLEND_BITS);
            glState.storedGlState |= newState;

            switch (stateBits & GLS_SRCBLEND_BITS) {
                case GLS_SRCBLEND_ZERO:
                    srcFactor = GL_ZERO;
                    break;
                case GLS_SRCBLEND_ONE:
                    srcFactor = GL_ONE;
                    break;
                case GLS_SRCBLEND_DST_COLOR:
                    srcFactor = GL_DST_COLOR;
                    break;
                case GLS_SRCBLEND_ONE_MINUS_DST_COLOR:
                    srcFactor = GL_ONE_MINUS_DST_COLOR;
                    break;
                case GLS_SRCBLEND_SRC_ALPHA:
                    srcFactor = GL_SRC_ALPHA;
                    break;
                case GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA:
                    srcFactor = GL_ONE_MINUS_SRC_ALPHA;
                    break;
                case GLS_SRCBLEND_DST_ALPHA:
                    srcFactor = GL_DST_ALPHA;
                    break;
                case GLS_SRCBLEND_ONE_MINUS_DST_ALPHA:
                    srcFactor = GL_ONE_MINUS_DST_ALPHA;
                    break;
                case GLS_SRCBLEND_ALPHA_SATURATE:
                    srcFactor = GL_SRC_ALPHA_SATURATE;
                    break;
                default:
                    ri.Error(ERR_DROP, "GL_State: invalid src blend state bits");
                    break;
            }

            switch (stateBits & GLS_DSTBLEND_BITS) {
                case GLS_DSTBLEND_ZERO:
                    dstFactor = GL_ZERO;
                    break;
                case GLS_DSTBLEND_ONE:
                    dstFactor = GL_ONE;
                    break;
                case GLS_DSTBLEND_SRC_COLOR:
                    dstFactor = GL_SRC_COLOR;
                    break;
                case GLS_DSTBLEND_ONE_MINUS_SRC_COLOR:
                    dstFactor = GL_ONE_MINUS_SRC_COLOR;
                    break;
                case GLS_DSTBLEND_SRC_ALPHA:
                    dstFactor = GL_SRC_ALPHA;
                    break;
                case GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA:
                    dstFactor = GL_ONE_MINUS_SRC_ALPHA;
                    break;
                case GLS_DSTBLEND_DST_ALPHA:
                    dstFactor = GL_DST_ALPHA;
                    break;
                case GLS_DSTBLEND_ONE_MINUS_DST_ALPHA:
                    dstFactor = GL_ONE_MINUS_DST_ALPHA;
                    break;
                default:
                    ri.Error(ERR_DROP, "GL_State: invalid dst blend state bits");
                    break;
            }

            qglBlendFunc(srcFactor, dstFactor);
        }
    }

    if (diff & GLS_DEPTHMASK_TRUE) {
        if (stateBits & GLS_DEPTHMASK_TRUE) {
            qglDepthMask(GL_TRUE);
        } else {
            qglDepthMask(GL_FALSE);
        }
    }

    if (diff & GLS_POLYMODE_LINE) {
        if (stateBits & GLS_POLYMODE_LINE) {
            qglPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
        } else {
            qglPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        }
    }

    if (diff & GLS_DEPTHTEST_DISABLE) {
        if (stateBits & GLS_DEPTHTEST_DISABLE) {
            qglDisable(GL_DEPTH_TEST);
        } else {
            qglEnable(GL_DEPTH_TEST);
        }
    }

    glState.glStateBits = stateBits;
}

void GL_SetProjectionMatrix(mat4_t matrix) {
    Mat4Copy(matrix, glState.projection);
    Mat4Multiply(glState.projection, glState.modelview, glState.modelviewProjection);
}

void GL_SetModelviewMatrix(mat4_t matrix) {
    Mat4Copy(matrix, glState.modelview);
    Mat4Multiply(glState.projection, glState.modelview, glState.modelviewProjection);
}

static void RB_Hyperspace(void) {
    float c;

    if (!backEnd.isHyperspace) {
    }

    c = r_teleporterFlash->integer ? (backEnd.refdef.time & 255) / 255.0f : 0.0f;
    qglClearColor(c, c, c, 1);
    qglClear(GL_COLOR_BUFFER_BIT);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    backEnd.isHyperspace = qtrue;
}

static void SetViewportAndScissor(void) {
    GL_SetProjectionMatrix(backEnd.viewParms.projectionMatrix);

    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
}

void RB_BeginDrawingView(void) {
    int clearBits = 0;

    if (r_finish->integer == 1 && !glState.finishCalled) {
        qglFinish();
        glState.finishCalled = qtrue;
    }
    if (r_finish->integer == 0) {
        glState.finishCalled = qtrue;
    }

    backEnd.projection2D = qfalse;

    if (glRefConfig.framebufferObject) {
        FBO_t* fbo = backEnd.viewParms.targetFbo;

        if (fbo == NULL)
            fbo = tr.renderFbo;

        if (tr.renderCubeFbo && fbo == tr.renderCubeFbo) {
            cubemap_t* cubemap = &tr.cubemaps[backEnd.viewParms.targetFboCubemapIndex];
            FBO_AttachImage(fbo, cubemap->image, GL_COLOR_ATTACHMENT0_EXT, backEnd.viewParms.targetFboLayer);
        }

        FBO_Bind(fbo);
    }

    SetViewportAndScissor();

    GL_State(GLS_DEFAULT);
    clearBits = GL_DEPTH_BUFFER_BIT;

    if (r_measureOverdraw->integer || r_shadows->integer == 2) {
        clearBits |= GL_STENCIL_BUFFER_BIT;
    }
    if (r_fastsky->integer && !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL)) {
        clearBits |= GL_COLOR_BUFFER_BIT;

        qglClearColor(((r_fastSkyColor->integer >> 16) & 0xff) / 255.0f, ((r_fastSkyColor->integer >> 8) & 0xff) / 255.0f,
                      (r_fastSkyColor->integer & 0xff) / 255.0f, 1.0f);
    }

    if (tr.renderCubeFbo && backEnd.viewParms.targetFbo == tr.renderCubeFbo) {
        clearBits |= GL_COLOR_BUFFER_BIT;
        qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    }

    qglClear(clearBits);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);

    if ((backEnd.refdef.rdflags & RDF_HYPERSPACE)) {
        RB_Hyperspace();
        return;
    } else {
        backEnd.isHyperspace = qfalse;
    }

    backEnd.skyRenderedThisView = qfalse;

    if (backEnd.viewParms.isPortal) {
#if 0
		float	plane[4];
		GLdouble	plane2[4];

		plane[0] = backEnd.viewParms.portalPlane.normal[0];
		plane[1] = backEnd.viewParms.portalPlane.normal[1];
		plane[2] = backEnd.viewParms.portalPlane.normal[2];
		plane[3] = backEnd.viewParms.portalPlane.dist;

		plane2[0] = DotProduct(backEnd.viewParms. or .axis[0], plane);
		plane2[1] = DotProduct(backEnd.viewParms. or .axis[1], plane);
		plane2[2] = DotProduct(backEnd.viewParms. or .axis[2], plane);
		plane2[3] = DotProduct(plane, backEnd.viewParms. or .origin) - plane[3];
#endif
        GL_SetModelviewMatrix(s_flipMatrix);
    }
}

/*
Depth only passes draw a subset of the list: the opaque surfaces for the depth
prepass and the shadow maps, or just the water for the refraction mask.
*/
static qboolean RB_SkipInDepthFill(const shader_t* shader) {
    if (!backEnd.depthFill || !shader) {
        return qfalse;
    }

    if (backEnd.waterMask) {
        if (!(shader->contentFlags & CONTENTS_WATER)) {
            return qtrue;
        }
        backEnd.waterMaskDrawn = qtrue;
        return qfalse;
    }

    return shader->sort != SS_OPAQUE && shader->sort != SS_PORTAL;
}

/*
The depth prepass in two parts, for the contact shadows (tr_contactshadow.c):
first what the light map already knows (the world, brush models, and the view
weapon, which casts nothing), then the other models.  The depth in between is
the world's alone.
*/
static qboolean RB_SkipInPrepassPart(int entityNum) {
    qboolean world;

    if (!backEnd.prepassPart || !backEnd.depthFill)
        return qfalse;
    if (entityNum == REFENTITYNUM_WORLD) {
        world = qtrue;
    } else {
        const trRefEntity_t* ent = &backEnd.refdef.entities[entityNum];
        const model_t* model = ent->e.reType == RT_MODEL ? R_GetModelByHandle(ent->e.hModel) : NULL;

        world = (ent->e.renderfx & RF_DEPTHHACK) || (model && model->type == MOD_BRUSH);
    }
    return backEnd.prepassPart == 1 ? !world : world;
}

/*
RB_SameSpriteState

Two sprite entities that set up the same backend state: RT_SPRITE is built in
world space, so with the same shaderTime, depth hack and culling side and no
dlights the entity change only has to point backEnd.currentEntity at the new
one.
*/
static qboolean RB_SameSpriteState(int oldEntityNum, int entityNum) {
    const trRefEntity_t *a, *b;

    if (!r_mergeSprites->integer || oldEntityNum < 0 || oldEntityNum == REFENTITYNUM_WORLD ||
        entityNum == REFENTITYNUM_WORLD) {
        return qfalse;
    }
    a = &backEnd.refdef.entities[oldEntityNum];
    b = &backEnd.refdef.entities[entityNum];
    return (qboolean)(a->e.reType == RT_SPRITE && b->e.reType == RT_SPRITE && a->e.shaderTime == b->e.shaderTime &&
                      !((a->e.renderfx ^ b->e.renderfx) & (RF_DEPTHHACK | RF_CROSSHAIR)) &&
                      a->mirrored == b->mirrored && !a->needDlights && !b->needDlights);
}

/*
RB_SpritesMergeable

Sprites of two entities in a row with the same shader can share one draw when
the shader reads nothing from the entity (shader->spriteMergable: each sprite
carries its colour in its vertices) and the entities set up the same state.
The rail spiral (cg_railStyle 2) puts out hundreds of ring sprites per shot;
drawing each one on its own cost a draw call and a buffer upload apiece.
*/
static qboolean RB_SpritesMergeable(const shader_t* shader, int oldEntityNum, int entityNum) {
    return (qboolean)(shader->spriteMergable && RB_SameSpriteState(oldEntityNum, entityNum));
}

/*
Draws the list, with the water caustics (r_caustics) after its opaque
surfaces when the view has any.
*/
static void RB_RenderSurfsWithCaustics(drawSurf_t* drawSurfs, int numDrawSurfs) {
    int split = RB_CausticsSplit(drawSurfs, numDrawSurfs);

    if (split < 0) {
        RB_RenderDrawSurfList(drawSurfs, numDrawSurfs);
        return;
    }
    RB_RenderDrawSurfList(drawSurfs, split);
    RB_CausticsPass(drawSurfs, split);
    RB_RenderDrawSurfList(drawSurfs + split, numDrawSurfs - split);
}

void RB_RenderDrawSurfList(drawSurf_t* drawSurfs, int numDrawSurfs) {
    shader_t *shader = NULL, *oldShader;
    int fogNum, oldFogNum;
    int entityNum, oldEntityNum;
    int dlighted, oldDlighted;
    int pshadowed, oldPshadowed;
    int cubemapIndex, oldCubemapIndex;
    qboolean depthRange, oldDepthRange, isCrosshair, wasCrosshair;
    int i;
    drawSurf_t* drawSurf;
    uint64_t oldSort;
    double originalTime;
    FBO_t* fbo = NULL;

    originalTime = backEnd.refdef.floatTime;

    fbo = glState.currentFBO;

    oldEntityNum = -1;
    backEnd.currentEntity = &tr.worldEntity;
    oldShader = NULL;
    oldFogNum = -1;
    oldDepthRange = qfalse;
    wasCrosshair = qfalse;
    oldDlighted = qfalse;
    oldPshadowed = qfalse;
    oldCubemapIndex = -1;
    oldSort = ~(uint64_t)0;

    backEnd.pc.c_surfaces += numDrawSurfs;

    for (i = 0, drawSurf = drawSurfs; i < numDrawSurfs; i++, drawSurf++) {
        float softSize;

        if (drawSurf->sort == oldSort && drawSurf->cubemapIndex == oldCubemapIndex) {
            if (RB_SkipInDepthFill(shader) || RB_SkipInPrepassPart(entityNum))
                continue;

            // a soft and a hard polygon of one shader do not share a batch
            if (!backEnd.softSprites || (RB_SoftSpriteSize(drawSurf, entityNum, shader) > 0.0f) == (tess.softSize > 0.0f)) {
                rb_surfaceTable[*drawSurf->surface](drawSurf->surface);
                continue;
            }
        }
        oldSort = drawSurf->sort;
        R_DecomposeSort(drawSurf->sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        cubemapIndex = drawSurf->cubemapIndex;
        softSize = RB_SoftSpriteSize(drawSurf, entityNum, shader);

        if (shader != NULL && (shader != oldShader || fogNum != oldFogNum || dlighted != oldDlighted || pshadowed != oldPshadowed || cubemapIndex != oldCubemapIndex || (entityNum != oldEntityNum && !shader->entityMergable && !RB_SpritesMergeable(shader, oldEntityNum, entityNum)) || (softSize > 0.0f) != (tess.softSize > 0.0f))) {
            if (oldShader != NULL) {
                RB_EndSurface();
            }
            RB_BeginSurface(shader, fogNum, cubemapIndex);
            tess.softSize = softSize;
            backEnd.pc.c_surfBatches++;
            oldShader = shader;
            oldFogNum = fogNum;
            oldDlighted = dlighted;
            oldPshadowed = pshadowed;
            oldCubemapIndex = cubemapIndex;
        }

        if (RB_SkipInDepthFill(shader) || RB_SkipInPrepassPart(entityNum))
            continue;

        if (entityNum != oldEntityNum && RB_SameSpriteState(oldEntityNum, entityNum)) {
            // same time, matrices and depth range as the sprite before
            backEnd.currentEntity = &backEnd.refdef.entities[entityNum];
            tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
            oldEntityNum = entityNum;
        }

        if (entityNum != oldEntityNum) {
            depthRange = isCrosshair = qfalse;

            if (entityNum != REFENTITYNUM_WORLD) {
                backEnd.currentEntity = &backEnd.refdef.entities[entityNum];

                backEnd.refdef.floatTime = originalTime - (double)backEnd.currentEntity->e.shaderTime;

                tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;

                R_RotateForEntity(backEnd.currentEntity, &backEnd.viewParms, &backEnd.or);

                if (backEnd.currentEntity->needDlights) {
                    R_TransformDlights(backEnd.refdef.num_dlights, backEnd.refdef.dlights, &backEnd.or);
                }

                if (backEnd.currentEntity->e.renderfx & RF_DEPTHHACK) {
                    depthRange = qtrue;

                    if (backEnd.currentEntity->e.renderfx & RF_CROSSHAIR)
                        isCrosshair = qtrue;
                }
            } else {
                backEnd.currentEntity = &tr.worldEntity;
                backEnd.refdef.floatTime = originalTime;
                backEnd.or = backEnd.viewParms.world;
                tess.shaderTime = backEnd.refdef.floatTime - tess.shader->timeOffset;
                R_TransformDlights(backEnd.refdef.num_dlights, backEnd.refdef.dlights, &backEnd.or);
            }

            GL_SetModelviewMatrix(backEnd.or.modelMatrix);

            if (oldDepthRange != depthRange || wasCrosshair != isCrosshair) {
                if (depthRange) {
                    if (backEnd.viewParms.stereoFrame != STEREO_CENTER) {
                        if (isCrosshair) {
                            if (oldDepthRange) {
                                GL_SetProjectionMatrix(backEnd.viewParms.projectionMatrix);
                            }
                        } else {
                            viewParms_t temp = backEnd.viewParms;

                            R_SetupProjection(&temp, r_znear->value, 0, qfalse);

                            GL_SetProjectionMatrix(temp.projectionMatrix);
                        }
                    }

                    if (!oldDepthRange)
                        qglDepthRange(0, 0.3);
                } else {
                    if (!wasCrosshair && backEnd.viewParms.stereoFrame != STEREO_CENTER) {
                        GL_SetProjectionMatrix(backEnd.viewParms.projectionMatrix);
                    }

                    qglDepthRange(0, 1);
                }

                oldDepthRange = depthRange;
                wasCrosshair = isCrosshair;
            }

            oldEntityNum = entityNum;
        }

        rb_surfaceTable[*drawSurf->surface](drawSurf->surface);
    }

    backEnd.refdef.floatTime = originalTime;

    if (oldShader != NULL) {
        RB_EndSurface();
    }

    if (glRefConfig.framebufferObject)
        FBO_Bind(fbo);

    GL_SetModelviewMatrix(backEnd.viewParms.world.modelMatrix);

    qglDepthRange(0, 1);
}

void RB_SetGL2D(void) {
    mat4_t matrix;
    int width, height;

    if (backEnd.projection2D && backEnd.last2DFBO == glState.currentFBO)
        return;

    backEnd.projection2D = qtrue;
    backEnd.last2DFBO = glState.currentFBO;

    if (glState.currentFBO) {
        width = glState.currentFBO->width;
        height = glState.currentFBO->height;
    } else {
        width = glConfig.vidWidth;
        height = glConfig.vidHeight;
    }

    qglViewport(0, 0, width, height);
    qglScissor(0, 0, width, height);

    Mat4Ortho(0, width, height, 0, 0, 1, matrix);
    GL_SetProjectionMatrix(matrix);
    Mat4Identity(matrix);
    GL_SetModelviewMatrix(matrix);

    GL_State(GLS_DEPTHTEST_DISABLE |
             GLS_SRCBLEND_SRC_ALPHA |
             GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);

    GL_Cull(CT_TWO_SIDED);

    backEnd.refdef.time = ri.Milliseconds();
    backEnd.refdef.floatTime = backEnd.refdef.time * 0.001;
}

void RE_StretchRaw(int x, int y, int w, int h, int cols, int rows, const byte* data, int client, qboolean dirty) {
    int start, end;
    vec4_t quadVerts[4];
    vec2_t texCoords[4];

    if (!tr.registered) {
        return;
    }
    tr.frameDrawn = qtrue;
    R_IssuePendingRenderCommands();

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    qglFinish();

    start = 0;
    if (r_speeds->integer) {
        start = ri.Milliseconds();
    }

RE_UploadCinematic(w, h, cols, rows, data, client, dirty);
    GL_BindToTMU(tr.scratchImage[client], TB_COLORMAP);

    if (r_speeds->integer) {
        end = ri.Milliseconds();
        ri.Printf(PRINT_ALL, "qglTexSubImage2D %i, %i: %i msec\n", cols, rows, end - start);
    }

    if (glRefConfig.framebufferObject) {
        FBO_Bind(tr.renderFbo);
    }

    RB_SetGL2D();

    VectorSet4(quadVerts[0], x, y, 0.0f, 1.0f);
    VectorSet4(quadVerts[1], x + w, y, 0.0f, 1.0f);
    VectorSet4(quadVerts[2], x + w, y + h, 0.0f, 1.0f);
    VectorSet4(quadVerts[3], x, y + h, 0.0f, 1.0f);

    VectorSet2(texCoords[0], 0.5f / cols, 0.5f / rows);
    VectorSet2(texCoords[1], (cols - 0.5f) / cols, 0.5f / rows);
    VectorSet2(texCoords[2], (cols - 0.5f) / cols, (rows - 0.5f) / rows);
    VectorSet2(texCoords[3], 0.5f / cols, (rows - 0.5f) / rows);

    GLSL_BindProgram(&tr.textureColorShader);

    GLSL_SetUniformMat4(&tr.textureColorShader, UNIFORM_MODELVIEWPROJECTIONMATRIX, glState.modelviewProjection);

    {
        vec4_t color;

        VectorSet4(color, tr.identityLight, tr.identityLight, tr.identityLight, 1.0f);
        GLSL_SetUniformVec4(&tr.textureColorShader, UNIFORM_COLOR, color);
    }

    RB_InstantQuad2(quadVerts, texCoords);
}

void RE_UploadCinematic(int w, int h, int cols, int rows, const byte* data, int client, qboolean dirty) {
    byte* buffer;
    GLuint texture;

    if (!tr.scratchImage[client]) {
        ri.Printf(PRINT_WARNING, "RE_UploadCinematic: scratch images not initialized\n");
        return;
    }

    texture = tr.scratchImage[client]->texnum;

    if (cols != tr.scratchImage[client]->width || rows != tr.scratchImage[client]->height) {
        tr.scratchImage[client]->width = tr.scratchImage[client]->uploadWidth = cols;
        tr.scratchImage[client]->height = tr.scratchImage[client]->uploadHeight = rows;

        if (qglesMajorVersion >= 1) {
            buffer = ri.Hunk_AllocateTempMemory(3 * cols * rows);

            R_ConvertTextureFormat(data, cols, rows, GL_RGB, GL_UNSIGNED_BYTE, buffer);
            qglTextureImage2DEXT(texture, GL_TEXTURE_2D, 0, GL_RGB, cols, rows, 0, GL_RGB, GL_UNSIGNED_BYTE, buffer);

            ri.Hunk_FreeTempMemory(buffer);
        } else {
            qglTextureImage2DEXT(texture, GL_TEXTURE_2D, 0, GL_RGB8, cols, rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
        }

        qglTextureParameterfEXT(texture, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        qglTextureParameterfEXT(texture, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qglTextureParameterfEXT(texture, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        qglTextureParameterfEXT(texture, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
        if (dirty) {
            if (qglesMajorVersion >= 1) {
                buffer = ri.Hunk_AllocateTempMemory(3 * cols * rows);

                R_ConvertTextureFormat(data, cols, rows, GL_RGB, GL_UNSIGNED_BYTE, buffer);
                qglTextureSubImage2DEXT(texture, GL_TEXTURE_2D, 0, 0, 0, cols, rows, GL_RGB, GL_UNSIGNED_BYTE, buffer);

                ri.Hunk_FreeTempMemory(buffer);
            } else {
                qglTextureSubImage2DEXT(texture, GL_TEXTURE_2D, 0, 0, 0, cols, rows, GL_RGBA, GL_UNSIGNED_BYTE, data);
            }
        }
    }
}

const void* RB_SetColor(const void* data) {
    const setColorCommand_t* cmd;

    cmd = (const setColorCommand_t*)data;

    backEnd.color2D[0] = cmd->color[0] * 255;
    backEnd.color2D[1] = cmd->color[1] * 255;
    backEnd.color2D[2] = cmd->color[2] * 255;
    backEnd.color2D[3] = cmd->color[3] * 255;

    return (const void*)(cmd + 1);
}

const void* RB_StretchPic(const void* data) {
    const stretchPicCommand_t* cmd;
    shader_t* shader;
    int numVerts, numIndexes;

    cmd = (const stretchPicCommand_t*)data;

    if (glRefConfig.framebufferObject)
        FBO_Bind(tr.renderFbo);

    RB_SetGL2D();

    shader = cmd->shader;
    if (shader != tess.shader) {
        if (tess.numIndexes) {
            RB_EndSurface();
        }
        backEnd.currentEntity = &backEnd.entity2D;
        RB_BeginSurface(shader, 0, 0);
    }

    RB_CHECKOVERFLOW(4, 6);
    numVerts = tess.numVertexes;
    numIndexes = tess.numIndexes;

    tess.numVertexes += 4;
    tess.numIndexes += 6;

    tess.indexes[numIndexes] = numVerts + 3;
    tess.indexes[numIndexes + 1] = numVerts + 0;
    tess.indexes[numIndexes + 2] = numVerts + 2;
    tess.indexes[numIndexes + 3] = numVerts + 2;
    tess.indexes[numIndexes + 4] = numVerts + 0;
    tess.indexes[numIndexes + 5] = numVerts + 1;

    {
        uint16_t color[4];

        VectorScale4(backEnd.color2D, 257, color);

        VectorCopy4(color, tess.color[numVerts]);
        VectorCopy4(color, tess.color[numVerts + 1]);
        VectorCopy4(color, tess.color[numVerts + 2]);
        VectorCopy4(color, tess.color[numVerts + 3]);
    }

    tess.xyz[numVerts][0] = cmd->x;
    tess.xyz[numVerts][1] = cmd->y;
    tess.xyz[numVerts][2] = 0;

    tess.texCoords[numVerts][0] = cmd->s1;
    tess.texCoords[numVerts][1] = cmd->t1;

    tess.xyz[numVerts + 1][0] = cmd->x + cmd->w;
    tess.xyz[numVerts + 1][1] = cmd->y;
    tess.xyz[numVerts + 1][2] = 0;

    tess.texCoords[numVerts + 1][0] = cmd->s2;
    tess.texCoords[numVerts + 1][1] = cmd->t1;

    tess.xyz[numVerts + 2][0] = cmd->x + cmd->w;
    tess.xyz[numVerts + 2][1] = cmd->y + cmd->h;
    tess.xyz[numVerts + 2][2] = 0;

    tess.texCoords[numVerts + 2][0] = cmd->s2;
    tess.texCoords[numVerts + 2][1] = cmd->t2;

    tess.xyz[numVerts + 3][0] = cmd->x;
    tess.xyz[numVerts + 3][1] = cmd->y + cmd->h;
    tess.xyz[numVerts + 3][2] = 0;

    tess.texCoords[numVerts + 3][0] = cmd->s1;
    tess.texCoords[numVerts + 3][1] = cmd->t2;

    return (const void*)(cmd + 1);
}

const void* RB_DrawSurfs(const void* data) {
    const drawSurfsCommand_t* cmd;
    qboolean isShadowView;

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    cmd = (const drawSurfsCommand_t*)data;

    backEnd.refdef = cmd->refdef;
    backEnd.viewParms = cmd->viewParms;

    isShadowView = !!(backEnd.viewParms.flags & VPF_DEPTHSHADOW);

    // r_dlightShadowsProfile: the GPU timer opens on the first face
    if (backEnd.viewParms.flags & VPF_DLIGHTSHADOW)
        RB_DlightShadowViewBegin();

    RB_BeginDrawingView();

    if (glRefConfig.framebufferObject && (backEnd.viewParms.flags & VPF_DEPTHCLAMP) && glRefConfig.depthClamp) {
        qglEnable(GL_DEPTH_CLAMP);
    }

    // FX-42: wet surfaces on screen need the prepass depth too (only then)
    if (glRefConfig.framebufferObject && !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL) &&
        (R_DEPTH_PREPASS() || isShadowView || R_WetnessWanted())) {
        FBO_t* oldFbo = glState.currentFBO;
        vec4_t viewInfo;

        VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar, 0.0, 0.0);

        backEnd.depthFill = qtrue;
        qglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        if (!isShadowView && RB_ContactShadowSplitPrepass(oldFbo)) {
            // the contact shadows need the world's depth alone: models cast
            // on the world, the world only on models (its shadows on itself
            // are in the light map already)
            backEnd.prepassPart = 1;
            RB_RenderDrawSurfList(cmd->drawSurfs, cmd->numDrawSurfs);
            RB_ContactShadowCaptureWorldDepth(oldFbo);
            SetViewportAndScissor();
            backEnd.prepassPart = 2;
            RB_RenderDrawSurfList(cmd->drawSurfs, cmd->numDrawSurfs);
            backEnd.prepassPart = 0;
        } else {
            RB_RenderDrawSurfList(cmd->drawSurfs, cmd->numDrawSurfs);
        }
        qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);
        backEnd.depthFill = qfalse;

        if (!isShadowView) {
            if (tr.msaaResolveFbo) {
                FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
            } else if (tr.renderFbo == NULL && tr.renderDepthImage) {
                if (!glRefConfig.intelGraphics)
                    qglCopyTextureSubImage2DEXT(tr.renderDepthImage->texnum, GL_TEXTURE_2D, 0, 0, 0, 0, 0, glConfig.vidWidth, glConfig.vidHeight);
            }

            if (tr.hdrDepthFbo) {
                vec4_t srcTexCoords;

                VectorSet4(srcTexCoords, 0.0f, 0.0f, 1.0f, 1.0f);

                FBO_BlitFromTexture(tr.renderDepthImage, srcTexCoords, NULL, tr.hdrDepthFbo, NULL, NULL, NULL, 0);
            }

            if (R_SUNLIGHT_MODE() && backEnd.viewParms.flags & VPF_USESUNLIGHT) {
                vec4_t quadVerts[4];
                vec2_t texCoords[4];
                vec4_t box;

                FBO_Bind(tr.screenShadowFbo);

                box[0] = backEnd.viewParms.viewportX * tr.screenShadowFbo->width / (float)glConfig.vidWidth;
                box[1] = backEnd.viewParms.viewportY * tr.screenShadowFbo->height / (float)glConfig.vidHeight;
                box[2] = backEnd.viewParms.viewportWidth * tr.screenShadowFbo->width / (float)glConfig.vidWidth;
                box[3] = backEnd.viewParms.viewportHeight * tr.screenShadowFbo->height / (float)glConfig.vidHeight;

                qglViewport(box[0], box[1], box[2], box[3]);
                qglScissor(box[0], box[1], box[2], box[3]);

                box[0] = backEnd.viewParms.viewportX / (float)glConfig.vidWidth;
                box[1] = backEnd.viewParms.viewportY / (float)glConfig.vidHeight;
                box[2] = box[0] + backEnd.viewParms.viewportWidth / (float)glConfig.vidWidth;
                box[3] = box[1] + backEnd.viewParms.viewportHeight / (float)glConfig.vidHeight;

                texCoords[0][0] = box[0];
                texCoords[0][1] = box[3];
                texCoords[1][0] = box[2];
                texCoords[1][1] = box[3];
                texCoords[2][0] = box[2];
                texCoords[2][1] = box[1];
                texCoords[3][0] = box[0];
                texCoords[3][1] = box[1];

                box[0] = -1.0f;
                box[1] = -1.0f;
                box[2] = 1.0f;
                box[3] = 1.0f;

                VectorSet4(quadVerts[0], box[0], box[3], 0, 1);
                VectorSet4(quadVerts[1], box[2], box[3], 0, 1);
                VectorSet4(quadVerts[2], box[2], box[1], 0, 1);
                VectorSet4(quadVerts[3], box[0], box[1], 0, 1);

                GL_State(GLS_DEPTHTEST_DISABLE);

                GLSL_BindProgram(&tr.shadowmaskShader);

                GL_BindToTMU(tr.renderDepthImage, TB_COLORMAP);

                if (r_shadowCascadeZFar->integer != 0) {
                    GL_BindToTMU(tr.sunShadowDepthImage[0], TB_SHADOWMAP);
                    GL_BindToTMU(tr.sunShadowDepthImage[1], TB_SHADOWMAP2);
                    GL_BindToTMU(tr.sunShadowDepthImage[2], TB_SHADOWMAP3);
                    GL_BindToTMU(tr.sunShadowDepthImage[3], TB_SHADOWMAP4);

                    GLSL_SetUniformMat4(&tr.shadowmaskShader, UNIFORM_SHADOWMVP, backEnd.refdef.sunShadowMvp[0]);
                    GLSL_SetUniformMat4(&tr.shadowmaskShader, UNIFORM_SHADOWMVP2, backEnd.refdef.sunShadowMvp[1]);
                    GLSL_SetUniformMat4(&tr.shadowmaskShader, UNIFORM_SHADOWMVP3, backEnd.refdef.sunShadowMvp[2]);
                    GLSL_SetUniformMat4(&tr.shadowmaskShader, UNIFORM_SHADOWMVP4, backEnd.refdef.sunShadowMvp[3]);
                } else {
                    GL_BindToTMU(tr.sunShadowDepthImage[3], TB_SHADOWMAP);
                    GLSL_SetUniformMat4(&tr.shadowmaskShader, UNIFORM_SHADOWMVP, backEnd.refdef.sunShadowMvp[3]);
                }

                GLSL_SetUniformVec3(&tr.shadowmaskShader, UNIFORM_VIEWORIGIN, backEnd.refdef.vieworg);
                {
                    vec3_t viewVector;

                    float zmax = backEnd.viewParms.zFar;
                    float ymax = zmax * tan(backEnd.viewParms.fovY * M_PI / 360.0f);
                    float xmax = zmax * tan(backEnd.viewParms.fovX * M_PI / 360.0f);

                    VectorScale(backEnd.refdef.viewaxis[0], zmax, viewVector);
                    GLSL_SetUniformVec3(&tr.shadowmaskShader, UNIFORM_VIEWFORWARD, viewVector);
                    VectorScale(backEnd.refdef.viewaxis[1], xmax, viewVector);
                    GLSL_SetUniformVec3(&tr.shadowmaskShader, UNIFORM_VIEWLEFT, viewVector);
                    VectorScale(backEnd.refdef.viewaxis[2], ymax, viewVector);
                    GLSL_SetUniformVec3(&tr.shadowmaskShader, UNIFORM_VIEWUP, viewVector);

                    GLSL_SetUniformVec4(&tr.shadowmaskShader, UNIFORM_VIEWINFO, viewInfo);
                }

                RB_InstantQuad2(quadVerts, texCoords);

                if (r_shadowBlur->integer) {
                    viewInfo[2] = 1.0f / (float)(tr.screenScratchFbo->width);
                    viewInfo[3] = 1.0f / (float)(tr.screenScratchFbo->height);

                    FBO_Bind(tr.screenScratchFbo);

                    GLSL_BindProgram(&tr.depthBlurShader[0]);

                    GL_BindToTMU(tr.screenShadowImage, TB_COLORMAP);
                    GL_BindToTMU(tr.hdrDepthImage, TB_LIGHTMAP);

                    GLSL_SetUniformVec4(&tr.depthBlurShader[0], UNIFORM_VIEWINFO, viewInfo);

                    RB_InstantQuad2(quadVerts, texCoords);

                    FBO_Bind(tr.screenShadowFbo);

                    GLSL_BindProgram(&tr.depthBlurShader[1]);

                    GL_BindToTMU(tr.screenScratchImage, TB_COLORMAP);
                    GL_BindToTMU(tr.hdrDepthImage, TB_LIGHTMAP);

                    GLSL_SetUniformVec4(&tr.depthBlurShader[1], UNIFORM_VIEWINFO, viewInfo);

                    RB_InstantQuad2(quadVerts, texCoords);
                }
            }

            if (r_ssao->integer) {
                vec4_t quadVerts[4];
                vec2_t texCoords[4];

                viewInfo[2] = 1.0f / ((float)(tr.quarterImage[0]->width) * tan(backEnd.viewParms.fovX * M_PI / 360.0f) * 2.0f);
                viewInfo[3] = 1.0f / ((float)(tr.quarterImage[0]->height) * tan(backEnd.viewParms.fovY * M_PI / 360.0f) * 2.0f);
                viewInfo[3] *= (float)backEnd.viewParms.viewportHeight / (float)backEnd.viewParms.viewportWidth;

                FBO_Bind(tr.quarterFbo[0]);

                qglViewport(0, 0, tr.quarterFbo[0]->width, tr.quarterFbo[0]->height);
                qglScissor(0, 0, tr.quarterFbo[0]->width, tr.quarterFbo[0]->height);

                VectorSet4(quadVerts[0], -1, 1, 0, 1);
                VectorSet4(quadVerts[1], 1, 1, 0, 1);
                VectorSet4(quadVerts[2], 1, -1, 0, 1);
                VectorSet4(quadVerts[3], -1, -1, 0, 1);

                texCoords[0][0] = 0;
                texCoords[0][1] = 1;
                texCoords[1][0] = 1;
                texCoords[1][1] = 1;
                texCoords[2][0] = 1;
                texCoords[2][1] = 0;
                texCoords[3][0] = 0;
                texCoords[3][1] = 0;

                GL_State(GLS_DEPTHTEST_DISABLE);

                GLSL_BindProgram(&tr.ssaoShader);

                GL_BindToTMU(tr.hdrDepthImage, TB_COLORMAP);

                GLSL_SetUniformVec4(&tr.ssaoShader, UNIFORM_VIEWINFO, viewInfo);

                RB_InstantQuad2(quadVerts, texCoords);

                viewInfo[2] = 1.0f / (float)(tr.quarterImage[0]->width);
                viewInfo[3] = 1.0f / (float)(tr.quarterImage[0]->height);

                FBO_Bind(tr.quarterFbo[1]);

                qglViewport(0, 0, tr.quarterFbo[1]->width, tr.quarterFbo[1]->height);
                qglScissor(0, 0, tr.quarterFbo[1]->width, tr.quarterFbo[1]->height);

                GLSL_BindProgram(&tr.depthBlurShader[0]);

                GL_BindToTMU(tr.quarterImage[0], TB_COLORMAP);
                GL_BindToTMU(tr.hdrDepthImage, TB_LIGHTMAP);

                GLSL_SetUniformVec4(&tr.depthBlurShader[0], UNIFORM_VIEWINFO, viewInfo);

                RB_InstantQuad2(quadVerts, texCoords);

                FBO_Bind(tr.screenSsaoFbo);

                qglViewport(0, 0, tr.screenSsaoFbo->width, tr.screenSsaoFbo->height);
                qglScissor(0, 0, tr.screenSsaoFbo->width, tr.screenSsaoFbo->height);

                GLSL_BindProgram(&tr.depthBlurShader[1]);

                GL_BindToTMU(tr.quarterImage[1], TB_COLORMAP);
                GL_BindToTMU(tr.hdrDepthImage, TB_LIGHTMAP);

                GLSL_SetUniformVec4(&tr.depthBlurShader[1], UNIFORM_VIEWINFO, viewInfo);

                RB_InstantQuad2(quadVerts, texCoords);
            }

            // FX-42: the wetness mask, which the main pass and the material
            // pass of the screen space reflections read, main view only
            RB_WetnessPass(oldFbo);

            // ambient occlusion for the main pass, main view only
            RB_AoPass(oldFbo);

            // contact shadows for the main pass, main view only
            RB_ContactShadowPass(oldFbo);

            // the material pass of the screen space reflections, main view only
            RB_SsrMaterialPass(cmd->drawSurfs, cmd->numDrawSurfs, oldFbo);
        }

        FBO_Bind(oldFbo);
        SetViewportAndScissor();
    }

    if (glRefConfig.framebufferObject && (backEnd.viewParms.flags & VPF_DEPTHCLAMP) && glRefConfig.depthClamp) {
        qglDisable(GL_DEPTH_CLAMP);
    }

    if (!isShadowView) {
        // missile smoke and liquid gore go over the opaque world and under
        // what is blended, the blood first so the smoke covers it
        // and soft sprites read the depth of all that
        int opaque = RB_SmokeOpaqueSurfs(cmd->drawSurfs, cmd->numDrawSurfs);

        if (opaque < 0)
            opaque = RB_FluidOpaqueSurfs(cmd->drawSurfs, cmd->numDrawSurfs);
        if (opaque < 0)
            opaque = RB_SoftSpritesOpaqueSurfs(cmd->drawSurfs, cmd->numDrawSurfs);
        if (opaque < 0) {
            RB_RenderSurfsWithCaustics(cmd->drawSurfs, cmd->numDrawSurfs);
        } else {
            RB_RenderSurfsWithCaustics(cmd->drawSurfs, opaque);
            RB_FluidMidScene();
            RB_SmokeMidScene();
            RB_SoftSpritesMidScene(cmd->drawSurfs + opaque, cmd->numDrawSurfs - opaque);
            RB_RenderDrawSurfList(cmd->drawSurfs + opaque, cmd->numDrawSurfs - opaque);
            RB_SoftSpritesEndView();
        }

        // energy beams: additive, over everything drawn so far
        RB_BeamFx();

        // the water mask for r_waterRefraction: once, it clears its own
        // depth buffer and draws the water of this view into it
        RB_WaterMask(cmd->drawSurfs, cmd->numDrawSurfs);

        if (r_drawSun->integer) {
            RB_DrawSun(0.1, tr.sunShader);
        }

        if (glRefConfig.framebufferObject && r_drawSunRays->integer) {
            FBO_t* oldFbo = glState.currentFBO;
            FBO_Bind(tr.sunRaysFbo);

            qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
            qglClear(GL_COLOR_BUFFER_BIT);

            if (glRefConfig.occlusionQuery) {
                tr.sunFlareQueryActive[tr.sunFlareQueryIndex] = qtrue;
                qglBeginQuery(glRefConfig.occlusionQueryTarget, tr.sunFlareQuery[tr.sunFlareQueryIndex]);
            }

            RB_DrawSun(0.3, tr.sunFlareShader);

            if (glRefConfig.occlusionQuery) {
                qglEndQuery(glRefConfig.occlusionQueryTarget);
            }

            FBO_Bind(oldFbo);
        }

        RB_ShadowFinish();

        RB_RenderFlares();

        // r_edgeChip see-through check (edgechip_sweep)
        if (r_edgeChip->integer) {
            RB_EdgeChipCapture();
            SetViewportAndScissor();
        }
    }

    // r_taa: the motion buffer of the view, now that its depth is complete
    if (!isShadowView)
        RB_TaaMotion(cmd->drawSurfs, cmd->numDrawSurfs);

    if (glRefConfig.framebufferObject && tr.renderCubeFbo && backEnd.viewParms.targetFbo == tr.renderCubeFbo) {
        cubemap_t* cubemap = &tr.cubemaps[backEnd.viewParms.targetFboCubemapIndex];

        FBO_Bind(NULL);
        if (cubemap && cubemap->image)
            qglGenerateTextureMipmapEXT(cubemap->image->texnum, GL_TEXTURE_CUBE_MAP);
    }

    RB_AoEndView();
    RB_WetnessEndView();
    RB_ContactShadowEndView();

    if (backEnd.viewParms.flags & VPF_DLIGHTSHADOW)
        RB_DlightShadowViewEnd();

    backEnd.viewParms.isMirror = qfalse;
    backEnd.viewParms.flags = 0;

    return (const void*)(cmd + 1);
}

const void* RB_DrawBuffer(const void* data) {
    const drawBufferCommand_t* cmd;

    cmd = (const drawBufferCommand_t*)data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (glRefConfig.framebufferObject)
        FBO_Bind(NULL);

    qglDrawBuffer(cmd->buffer);

    if (r_clear->integer) {
        if (glRefConfig.framebufferObject && tr.renderFbo) {
            FBO_Bind(tr.renderFbo);
        }

        qglClearColor(1, 0, 0.5, 1);
        qglClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }

    return (const void*)(cmd + 1);
}

void RB_ShowImages(void) {
    int i;
    image_t* image;
    float x, y, w, h;
    int start, end;

    RB_SetGL2D();

    qglClear(GL_COLOR_BUFFER_BIT);

    qglFinish();

    start = ri.Milliseconds();

    for (i = 0; i < tr.numImages; i++) {
        image = tr.images[i];

        w = glConfig.vidWidth / 20;
        h = glConfig.vidHeight / 15;
        x = i % 20 * w;
        y = i / 20 * h;

        if (r_showImages->integer == 2) {
            w *= image->uploadWidth / 512.0f;
            h *= image->uploadHeight / 512.0f;
        }

        {
            vec4_t quadVerts[4];

            GL_BindToTMU(image, TB_COLORMAP);

            VectorSet4(quadVerts[0], x, y, 0, 1);
            VectorSet4(quadVerts[1], x + w, y, 0, 1);
            VectorSet4(quadVerts[2], x + w, y + h, 0, 1);
            VectorSet4(quadVerts[3], x, y + h, 0, 1);

            RB_InstantQuad(quadVerts);
        }
    }

    qglFinish();

    end = ri.Milliseconds();
    ri.Printf(PRINT_ALL, "%i msec to draw all images\n", end - start);
}

const void* RB_ColorMask(const void* data) {
    const colorMaskCommand_t* cmd = data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (glRefConfig.framebufferObject) {
        backEnd.colorMask[0] = !cmd->rgba[0];
        backEnd.colorMask[1] = !cmd->rgba[1];
        backEnd.colorMask[2] = !cmd->rgba[2];
        backEnd.colorMask[3] = !cmd->rgba[3];
    }

    qglColorMask(cmd->rgba[0], cmd->rgba[1], cmd->rgba[2], cmd->rgba[3]);

    return (const void*)(cmd + 1);
}

const void* RB_ClearDepth(const void* data) {
    const clearDepthCommand_t* cmd = data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (r_showImages->integer)
        RB_ShowImages();

    if (glRefConfig.framebufferObject) {
        FBO_Bind(tr.renderFbo);
    }

    qglClear(GL_DEPTH_BUFFER_BIT);

    if (tr.msaaResolveFbo) {
        FBO_Bind(tr.msaaResolveFbo);
        qglClear(GL_DEPTH_BUFFER_BIT);
    }

    return (const void*)(cmd + 1);
}

const void* RB_SwapBuffers(const void* data) {
    const swapBuffersCommand_t* cmd;

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    cmd = (const swapBuffersCommand_t*)data;

    RB_TaaEndFrame();

    // A frame that only simulated (the smoke prewarm of a demo seek) and drew
    // nothing has nothing to show: no blit, no swap.  The fence ring below
    // still keeps the CPU from running far ahead of the card.
    if (!cmd->present) {
        goto queued;
    }

    if (r_showImages->integer) {
        RB_ShowImages();
    }

    if (r_measureOverdraw->integer) {
        int i;
        long sum = 0;
        unsigned char* stencilReadback;

        stencilReadback = ri.Hunk_AllocateTempMemory(glConfig.vidWidth * glConfig.vidHeight);
        qglReadPixels(0, 0, glConfig.vidWidth, glConfig.vidHeight, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, stencilReadback);

        for (i = 0; i < glConfig.vidWidth * glConfig.vidHeight; i++) {
            sum += stencilReadback[i];
        }

        backEnd.pc.c_overDraw += sum;
        ri.Hunk_FreeTempMemory(stencilReadback);
    }

    if (glRefConfig.framebufferObject) {
        if (RB_ColorCorrect(NULL)) {
        } else if (tr.msaaResolveFbo && r_hdr->integer) {
            FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
            FBO_FastBlit(tr.msaaResolveFbo, NULL, NULL, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        } else if (tr.renderFbo) {
            FBO_FastBlit(tr.renderFbo, NULL, NULL, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }

    /*
    Screen capture reads the alpha of the presented surface, and everything
    that blends into the frame can leave it below one: post process passes
    blend with the blend weight in the fragment alpha, and the 2D layer blends
    over whatever the scene left behind.  Capture tools then treat the frame
    as partly transparent and composite it against black, which darkens the
    whole image, HUD included.

    The colour channels are already correct at this point, so force the alpha
    of the whole back buffer to one with a masked clear and touch nothing else.
    */
    if (glRefConfig.framebufferObject) {
        qglDisable(GL_SCISSOR_TEST);
        qglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
        qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        qglClear(GL_COLOR_BUFFER_BIT);
        qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        qglEnable(GL_SCISSOR_TEST);
    }

    /*
    How many frames the card may have queued.  In a window the swap holds the
    CPU back on its own (the driver lets only a couple of frames queue), so 0
    leaves it to the driver.  Headless (com_headless 1) the swap is a no-op on
    a pbuffer: nothing holds the CPU back until the driver's command buffers
    are full, and then it stalls for up to a second and a half at once.  Every
    pass that runs on time (the smoke solver steps per 16 ms of game time)
    then takes a big step after each stall, which makes the next stall longer:
    clusters of 50-250 ms frames at the busy moments of a demo (PERF-08).  So
    headless, 0 means as many frames as the video readback ring holds (3 by
    default, at most MAX_FRAME_FENCES), which waits no longer than a capture
    waits for its own readback.
    */
queued:
    if ((r_maxQueuedFrames->integer > 0 || GLimp_IsHeadless() || !cmd->present) && qglFenceSync) {
        int depth = r_maxQueuedFrames->integer > 0 ? r_maxQueuedFrames->integer
                                                   : (int)Com_Clamp(3, MAX_FRAME_FENCES, r_videoReadbackBuffers->integer);
        int slot;

        if (depth > MAX_FRAME_FENCES) {
            depth = MAX_FRAME_FENCES;
        }
        slot = backEnd.fenceIndex % depth;
        if (backEnd.frameFences[slot]) {
            qglClientWaitSync(backEnd.frameFences[slot], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000);
            qglDeleteSync(backEnd.frameFences[slot]);
        }
        backEnd.frameFences[slot] = qglFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        backEnd.fenceIndex++;
    } else if (!glState.finishCalled) {
        qglFinish();
    }

    GLimp_LogComment("***************** RB_SwapBuffers *****************\n\n\n");

    if (cmd->present) {
        GLimp_EndFrame();
    }

    backEnd.projection2D = qfalse;

    return (const void*)(cmd + 1);
}

const void* RB_CapShadowMap(const void* data) {
    const capShadowmapCommand_t* cmd = data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (cmd->map != -1) {
        if (cmd->cubeSide != -1) {
            if (tr.shadowCubemaps[cmd->map]) {
                qglCopyTextureSubImage2DEXT(tr.shadowCubemaps[cmd->map]->texnum, GL_TEXTURE_CUBE_MAP_POSITIVE_X + cmd->cubeSide, 0, 0, 0, backEnd.refdef.x, glConfig.vidHeight - (backEnd.refdef.y + PSHADOW_MAP_SIZE), PSHADOW_MAP_SIZE, PSHADOW_MAP_SIZE);
            }
        } else {
            if (tr.pshadowMaps[cmd->map]) {
                qglCopyTextureSubImage2DEXT(tr.pshadowMaps[cmd->map]->texnum, GL_TEXTURE_2D, 0, 0, 0, backEnd.refdef.x, glConfig.vidHeight - (backEnd.refdef.y + PSHADOW_MAP_SIZE), PSHADOW_MAP_SIZE, PSHADOW_MAP_SIZE);
            }
        }
    }

    return (const void*)(cmd + 1);
}

const void* RB_PostProcess(const void* data) {
    const postProcessCommand_t* cmd = data;
    FBO_t *srcFbo, *dstFbo;
    ivec4_t srcBox, dstBox;
    qboolean autoExposure;

    if (tess.numIndexes)
        RB_EndSurface();

    if (!glRefConfig.framebufferObject || !r_postProcess->integer) {
        return (const void*)(cmd + 1);
    }

    if (cmd) {
        backEnd.refdef = cmd->refdef;
        backEnd.viewParms = cmd->viewParms;
    }

    srcFbo = tr.renderFbo;
    dstFbo = tr.renderFbo;

    if (tr.msaaResolveFbo) {
        FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        srcFbo = tr.msaaResolveFbo;
    }

    dstBox[0] = backEnd.viewParms.viewportX;
    dstBox[1] = backEnd.viewParms.viewportY;
    dstBox[2] = backEnd.viewParms.viewportWidth;
    dstBox[3] = backEnd.viewParms.viewportHeight;

    if (r_ssao->integer) {
        srcBox[0] = backEnd.viewParms.viewportX * tr.screenSsaoImage->width / (float)glConfig.vidWidth;
        srcBox[1] = backEnd.viewParms.viewportY * tr.screenSsaoImage->height / (float)glConfig.vidHeight;
        srcBox[2] = backEnd.viewParms.viewportWidth * tr.screenSsaoImage->width / (float)glConfig.vidWidth;
        srcBox[3] = backEnd.viewParms.viewportHeight * tr.screenSsaoImage->height / (float)glConfig.vidHeight;

        FBO_Blit(tr.screenSsaoFbo, srcBox, NULL, srcFbo, dstBox, NULL, NULL, GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO);
    }

    srcBox[0] = backEnd.viewParms.viewportX;
    srcBox[1] = backEnd.viewParms.viewportY;
    srcBox[2] = backEnd.viewParms.viewportWidth;
    srcBox[3] = backEnd.viewParms.viewportHeight;

    // Reflections, missile smoke, sun shafts and distance haze are
    // scene-referred, so they land before tone mapping: the reflections first,
    // under the smoke, the haze last so it covers the others.
    if (cmd) {
        RB_Ssr(srcFbo, srcBox);
        // the indirect light of the next frame, from the lit surfaces alone
        RB_SsgiPost(srcFbo, srcBox);
        RB_Smoke(srcFbo, srcBox);
    }
    RB_SunShafts(srcFbo, srcBox);
    // The glow of the dynamic lights in the same air, under the haze.
    RB_DlightVolumetric(srcFbo, srcBox);
    // Smoke over lava sits in the air like the sun shafts, under the haze.
    RB_LavaSmoke(srcFbo, srcBox);
    RB_DepthHaze(srcFbo, srcBox);

    // Temporal anti-aliasing: last of the scene-referred passes, so the
    // exposure, bloom, refraction, blur, depth of field and film all work on
    // the resolved image and the grain never gets into its history.
    if (cmd)
        RB_Taa(srcFbo, srcBox);

    // Lens flares and lens dirt: light scattered inside the camera, added to
    // the resolved scene (after the TAA history is kept) before the exposure
    // and tone mapping.
    RB_LensFlare(srcFbo, srcBox);

    if (srcFbo) {
        if (r_hdr->integer && (r_toneMap->integer || r_forceToneMap->integer)) {
            autoExposure = r_autoExposure->integer || r_forceAutoExposure->integer;

            RB_ToneMap(srcFbo, srcBox, tr.screenScratchFbo, srcBox, autoExposure);
            FBO_FastBlit(tr.screenScratchFbo, srcBox, srcFbo, srcBox, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        } else if (r_hdr->integer && r_cameraExposure->value != 0.0f) {
            vec4_t color;

            color[0] =
                color[1] =
                    color[2] = pow(2, r_cameraExposure->value);
            color[3] = 1.0f;

            FBO_BlitFromTexture(tr.whiteImage, NULL, NULL, srcFbo, srcBox, NULL, color, GLS_SRCBLEND_DST_COLOR | GLS_DSTBLEND_ZERO);
        }
    }

    // r_aoDebug: the occlusion as it is, past the exposure and tone mapping
    RB_AoDebug(srcFbo);
    RB_ContactShadowDebug(srcFbo);

    // From here on the image is display-referred, which is what the passes
    // below expect: they go through an 8 bit scratch target.
    RB_WaterRefraction(srcFbo, srcBox);

    // Shock waves bend what was just refracted, and before the blur and
    // depth of field so those soften their edges too.
    RB_Shockwaves(srcFbo, srcBox);
    RB_HeatHaze(srcFbo, srcBox);

    // Plasma bolts (FX-47) over the bent image, under the blur, depth of
    // field and film look like the rest of the scene.
    RB_PlasmaBolts(srcFbo, srcBox);

    if (r_drawSunRays->integer)
        RB_SunRays(srcFbo, srcBox, srcFbo, srcBox);

    if (1)
        RB_BokehBlur(srcFbo, srcBox, srcFbo, srcBox, backEnd.refdef.blurFactor);
    else
        RB_GaussianBlur(srcFbo, srcFbo, backEnd.refdef.blurFactor);

    RB_Dof(srcFbo, srcBox);

    // The film look grades the finished, display-referred image, so it goes last.
    if (!RB_Film(srcFbo, srcBox, dstFbo, dstBox) && srcFbo != dstFbo)
        FBO_FastBlit(srcFbo, srcBox, dstFbo, dstBox, GL_COLOR_BUFFER_BIT, GL_NEAREST);

#if 0
	if (0)
	{
		vec4_t quadVerts[4];
		vec2_t texCoords[4];
		ivec4_t iQtrBox;
		vec4_t box;
		vec4_t viewInfo;
		static float scale = 5.0f;

		scale -= 0.005f;
		if (scale < 0.01f)
			scale = 5.0f;

		FBO_FastBlit(dstFbo, NULL, tr.quarterFbo[0], NULL, GL_COLOR_BUFFER_BIT, GL_LINEAR);

		iQtrBox[0] = backEnd.viewParms.viewportX * tr.quarterImage[0]->width / (float)glConfig.vidWidth;
		iQtrBox[1] = backEnd.viewParms.viewportY * tr.quarterImage[0]->height / (float)glConfig.vidHeight;
		iQtrBox[2] = backEnd.viewParms.viewportWidth * tr.quarterImage[0]->width / (float)glConfig.vidWidth;
		iQtrBox[3] = backEnd.viewParms.viewportHeight * tr.quarterImage[0]->height / (float)glConfig.vidHeight;

		qglViewport(iQtrBox[0], iQtrBox[1], iQtrBox[2], iQtrBox[3]);
		qglScissor(iQtrBox[0], iQtrBox[1], iQtrBox[2], iQtrBox[3]);

		VectorSet4(box, 0.0f, 0.0f, 1.0f, 1.0f);

		texCoords[0][0] = box[0]; texCoords[0][1] = box[3];
		texCoords[1][0] = box[2]; texCoords[1][1] = box[3];
		texCoords[2][0] = box[2]; texCoords[2][1] = box[1];
		texCoords[3][0] = box[0]; texCoords[3][1] = box[1];

		VectorSet4(box, -1.0f, -1.0f, 1.0f, 1.0f);

		VectorSet4(quadVerts[0], box[0], box[3], 0, 1);
		VectorSet4(quadVerts[1], box[2], box[3], 0, 1);
		VectorSet4(quadVerts[2], box[2], box[1], 0, 1);
		VectorSet4(quadVerts[3], box[0], box[1], 0, 1);

		GL_State(GLS_DEPTHTEST_DISABLE);

		VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar, 0.0, 0.0);

		viewInfo[2] = scale / (float)(tr.quarterImage[0]->width);
		viewInfo[3] = scale / (float)(tr.quarterImage[0]->height);

		FBO_Bind(tr.quarterFbo[1]);
		GLSL_BindProgram(&tr.depthBlurShader[2]);
		GL_BindToTMU(tr.quarterImage[0], TB_COLORMAP);
		GLSL_SetUniformVec4(&tr.depthBlurShader[2], UNIFORM_VIEWINFO, viewInfo);
		RB_InstantQuad2(quadVerts, texCoords);

		FBO_Bind(tr.quarterFbo[0]);
		GLSL_BindProgram(&tr.depthBlurShader[3]);
		GL_BindToTMU(tr.quarterImage[1], TB_COLORMAP);
		GLSL_SetUniformVec4(&tr.depthBlurShader[3], UNIFORM_VIEWINFO, viewInfo);
		RB_InstantQuad2(quadVerts, texCoords);

		SetViewportAndScissor();

		FBO_FastBlit(tr.quarterFbo[1], NULL, dstFbo, NULL, GL_COLOR_BUFFER_BIT, GL_LINEAR);
		FBO_Bind(NULL);
	}
#endif

    // r_dlightShadowsDebug: the dynamic light shadow atlas in a corner
    RB_DlightShadowDebug(dstFbo);

    if (0 && R_SUNLIGHT_MODE()) {
        ivec4_t dstBox;
        VectorSet4(dstBox, 0, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.sunShadowDepthImage[0], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 128, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.sunShadowDepthImage[1], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 256, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.sunShadowDepthImage[2], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 384, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.sunShadowDepthImage[3], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
    }

    if (0 && r_shadows->integer == 4) {
        ivec4_t dstBox;
        VectorSet4(dstBox, 512 + 0, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.pshadowMaps[0], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 512 + 128, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.pshadowMaps[1], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 512 + 256, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.pshadowMaps[2], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 512 + 384, glConfig.vidHeight - 128, 128, 128);
        FBO_BlitFromTexture(tr.pshadowMaps[3], NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
    }

    if (0) {
        ivec4_t dstBox;
        VectorSet4(dstBox, 256, glConfig.vidHeight - 256, 256, 256);
        FBO_BlitFromTexture(tr.renderDepthImage, NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
        VectorSet4(dstBox, 512, glConfig.vidHeight - 256, 256, 256);
        FBO_BlitFromTexture(tr.screenShadowImage, NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
    }

    if (0) {
        ivec4_t dstBox;
        VectorSet4(dstBox, 256, glConfig.vidHeight - 256, 256, 256);
        FBO_BlitFromTexture(tr.sunRaysImage, NULL, NULL, dstFbo, dstBox, NULL, NULL, 0);
    }

#if 0
	if (r_cubeMapping->integer && tr.numCubemaps)
	{
		ivec4_t dstBox;
		int cubemapIndex = R_CubemapForPoint(backEnd.viewParms. or .origin);

		if (cubemapIndex)
		{
			VectorSet4(dstBox, 0, glConfig.vidHeight - 256, 256, 256);
			FBO_BlitFromTexture(tr.cubemaps[cubemapIndex - 1].image, NULL, NULL, dstFbo, dstBox, &tr.testcubeShader, NULL, 0);
		}
	}
#endif

    return (const void*)(cmd + 1);
}

void R_SaveDDS(const char* filename, byte* pic, int width, int height, int depth);

const void* RB_ExportCubemaps(const void* data) {
    const exportCubemapsCommand_t* cmd = data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (!glRefConfig.framebufferObject || !tr.world || tr.numCubemaps == 0) {
        ri.Printf(PRINT_ALL, "Nothing to export!\n");
        return (const void*)(cmd + 1);
    }

    if (cmd) {
        FBO_t* oldFbo = glState.currentFBO;
        int sideSize = r_cubemapSize->integer * r_cubemapSize->integer * 4;
        byte* cubemapPixels = ri.Malloc(sideSize * 6);
        int i, j;

        FBO_Bind(tr.renderCubeFbo);

        for (i = 0; i < tr.numCubemaps; i++) {
            char filename[MAX_QPATH];
            cubemap_t* cubemap = &tr.cubemaps[i];
            byte* p = cubemapPixels;

            for (j = 0; j < 6; j++) {
                FBO_AttachImage(tr.renderCubeFbo, cubemap->image, GL_COLOR_ATTACHMENT0_EXT, j);
                qglReadPixels(0, 0, r_cubemapSize->integer, r_cubemapSize->integer, GL_RGBA, GL_UNSIGNED_BYTE, p);
                p += sideSize;
            }

            if (cubemap->name[0]) {
                COM_StripExtension(cubemap->name, filename, MAX_QPATH);
                Q_strcat(filename, MAX_QPATH, ".dds");
            } else {
                Com_sprintf(filename, MAX_QPATH, "cubemaps/%s/%03d.dds", tr.world->baseName, i);
            }

            R_SaveDDS(filename, cubemapPixels, r_cubemapSize->integer, r_cubemapSize->integer, 6);
            ri.Printf(PRINT_ALL, "Saved cubemap %d as %s\n", i, filename);
        }

        FBO_Bind(oldFbo);

        ri.Free(cubemapPixels);
    }

    return (const void*)(cmd + 1);
}

void RB_ExecuteRenderCommands(const void* data) {
    int t1, t2;

    t1 = ri.Milliseconds();
    RB_EdgeChipProfileBegin();

    while (1) {
        data = PADP(data, sizeof(void*));

        switch (*(const int*)data) {
            case RC_SET_COLOR:
                data = RB_SetColor(data);
                break;
            case RC_STRETCH_PIC:
                data = RB_StretchPic(data);
                break;
            case RC_DRAW_SURFS:
                data = RB_DrawSurfs(data);
                break;
            case RC_DRAW_BUFFER:
                data = RB_DrawBuffer(data);
                break;
            case RC_SWAP_BUFFERS:
                data = RB_SwapBuffers(data);
                break;
            case RC_SCREENSHOT:
                data = RB_TakeScreenshotCmd(data);
                break;
            case RC_VIDEOFRAME:
                data = RB_TakeVideoFrameCmd(data);
                break;
            case RC_VIDEOACCUM:
                data = RB_AccumulateVideoFrameCmd(data);
                break;
            case RC_COLORMASK:
                data = RB_ColorMask(data);
                break;
            case RC_CLEARDEPTH:
                data = RB_ClearDepth(data);
                break;
            case RC_CAPSHADOWMAP:
                data = RB_CapShadowMap(data);
                break;
            case RC_POSTPROCESS:
                data = RB_PostProcess(data);
                break;
            case RC_SMOKE_SIMULATE:
                data = RB_SmokeSimulate(data);
                break;
            case RC_EXPORT_CUBEMAPS:
                data = RB_ExportCubemaps(data);
                break;
            case RC_BLOOM_SCENE:
                data = RB_BloomScene(data);
                break;
            case RC_BLOOM:
                data = RB_Bloom(data);
                break;
            case RC_END_OF_LIST:
            default:
                if (tess.numIndexes)
                    RB_EndSurface();

                RB_EdgeChipProfileEnd();
                t2 = ri.Milliseconds();
                backEnd.pc.msec = t2 - t1;
                return;
        }
    }
}