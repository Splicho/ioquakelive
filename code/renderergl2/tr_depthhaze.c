/*
===========================================================================
Copyright (C) 2026 ioquakelive contributors

This file is part of ioquakelive source code.

ioquakelive source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

ioquakelive source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with ioquakelive source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

// Distance haze.
//
// A single full screen pass that reads the scene depth buffer, normalises view
// distance between two ranges and alpha blends a tint over the scene.  This is
// the engine side equivalent of exporting a depth layer and overlaying it at
// low opacity in an editor: cheap, no marching, no extra render targets.

#include "tr_local.h"

cvar_t* r_depthHaze;
cvar_t* r_depthHazeAmount;
cvar_t* r_depthHazeNear;
cvar_t* r_depthHazeFar;

#define DEPTHHAZE_TINT_R 0.62f
#define DEPTHHAZE_TINT_G 0.70f
#define DEPTHHAZE_TINT_B 0.82f

void R_DepthHazeInit(void) {
    r_depthHaze = ri.Cvar_Get("r_depthHaze", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_depthHaze, "Blend a distance tint driven by the scene depth buffer over the view.\nThe in-engine equivalent of overlaying an exported depth layer at low opacity.");

    r_depthHazeAmount = ri.Cvar_Get("r_depthHazeAmount", "0.2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_depthHazeAmount, "Opacity of the haze at maximum distance. 0.15 to 0.25 matches a depth layer overlay.");

    r_depthHazeNear = ri.Cvar_Get("r_depthHazeNear", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_depthHazeNear, "View distance where the haze starts, in world units.\n0 hazes from the camera outwards; raise it to keep nearby geometry clear.");

    r_depthHazeFar = ri.Cvar_Get("r_depthHazeFar", "1600", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_depthHazeFar, "View distance where the haze reaches full strength, in world units.\nSet this to roughly the depth of your map, or the haze never reaches r_depthHazeAmount.");
}

void RB_DepthHaze(FBO_t* dstFbo, ivec4_t dstBox) {
    static const mat4_t clipSpace = {
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1};
    vec4_t quadVerts[4];
    vec2_t texCoords[4];
    vec4_t hazeParams, viewInfo, color;
    float amount;

    if (!r_depthHaze->integer || !tr.depthHazeShader.program || !tr.renderDepthImage) {
        return;
    }

    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL)) {
        return;
    }

    if (dstBox[2] <= 0 || dstBox[3] <= 0) {
        return;
    }

    amount = Com_Clamp(0.0f, 1.0f, r_depthHazeAmount->value);
    if (amount <= 0.0f) {
        return;
    }

    VectorSet4(color, DEPTHHAZE_TINT_R, DEPTHHAZE_TINT_G, DEPTHHAZE_TINT_B, amount);
    VectorSet4(hazeParams, r_depthHazeNear->value,
               MAX(r_depthHazeFar->value, r_depthHazeNear->value + 1.0f),
               1.0f / glConfig.vidWidth, 1.0f / glConfig.vidHeight);
    VectorSet4(viewInfo, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar, 0.0f, 0.0f);

    FBO_Bind(dstFbo);
    qglViewport(dstBox[0], dstBox[1], dstBox[2], dstBox[3]);
    qglScissor(dstBox[0], dstBox[1], dstBox[2], dstBox[3]);

    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_SRC_ALPHA | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);

    // The blend weight rides in the fragment alpha, so writing it to the frame
    // buffer would leave the surface partly transparent.  Screen capture reads
    // that alpha and darkens the result, so keep the alpha channel untouched.
    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_FALSE);

    GLSL_BindProgram(&tr.depthHazeShader);
    GLSL_SetUniformMat4(&tr.depthHazeShader, UNIFORM_MODELVIEWPROJECTIONMATRIX, clipSpace);
    GLSL_SetUniformVec4(&tr.depthHazeShader, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(&tr.depthHazeShader, UNIFORM_HAZEPARAMS, hazeParams);
    GLSL_SetUniformVec4(&tr.depthHazeShader, UNIFORM_COLOR, color);
    GL_BindToTMU(tr.renderDepthImage, TB_COLORMAP);

    VectorSet4(quadVerts[0], -1.0f, -1.0f, 0.0f, 1.0f);
    VectorSet4(quadVerts[1], 1.0f, -1.0f, 0.0f, 1.0f);
    VectorSet4(quadVerts[2], 1.0f, 1.0f, 0.0f, 1.0f);
    VectorSet4(quadVerts[3], -1.0f, 1.0f, 0.0f, 1.0f);

    VectorSet2(texCoords[0], 0.0f, 0.0f);
    VectorSet2(texCoords[1], 1.0f, 0.0f);
    VectorSet2(texCoords[2], 1.0f, 1.0f);
    VectorSet2(texCoords[3], 0.0f, 1.0f);

    // RB_InstantQuad() binds textureColorShader itself and would overwrite the
    // uniforms above, so the raw quad helper is the only correct call here.
    RB_InstantQuad2(quadVerts, texCoords);

    qglColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    GL_State(GLS_DEFAULT);

    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
}
