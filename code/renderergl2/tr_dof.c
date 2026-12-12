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

// Depth of field.
//
// Blurs the 3D view by how far each pixel is from a focus distance, which is
// either fixed or taken from whatever sits at the centre of the view.  Meant
// for demos and screenshots more than for playing.

#include "tr_local.h"

cvar_t* r_dof;
cvar_t* r_dofFocus;
cvar_t* r_dofRange;
cvar_t* r_dofStrength;

void R_DofInit(void) {
    r_dof = ri.Cvar_Get("r_dof", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dof, "Depth of field: blur what is nearer or farther than the focus distance.\n0 off, 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_dofFocus = ri.Cvar_Get("r_dofFocus", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dofFocus, "Depth of field focus distance, in world units. 0 focuses on whatever is at the centre of the view.");

    r_dofRange = ri.Cvar_Get("r_dofRange", "600", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dofRange, "Distance from the focus, in world units, at which the depth of field blur reaches full strength.");

    r_dofStrength = ri.Cvar_Get("r_dofStrength", "0.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dofStrength, "Depth of field blur size, 0 to 1.");
}

void RB_Dof(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    vec4_t viewInfo, rect, params;
    float strength;

    if (!R_EffectActive(r_dof)) {
        return;
    }

    if (!fbo || !tr.screenScratchFbo || !tr.dofShader.program || !tr.renderDepthImage) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_dof needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    strength = Com_Clamp(0.0f, 1.0f, r_dofStrength->value);
    if (strength <= 0.0f || box[2] <= 0 || box[3] <= 0) {
        return;
    }

    VectorSet4(viewInfo,
               backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
               MAX(r_dofFocus->value, 0.0f), 1.0f / MAX(r_dofRange->value, 1.0f));
    VectorSet4(params,
               strength * 0.012f * box[3], 0.0f,
               (box[0] + box[2] * 0.5f) / fbo->width, (box[1] + box[3] * 0.5f) / fbo->height);

    VectorSet4(rect,
               box[0] / (float)fbo->width, box[1] / (float)fbo->height,
               fbo->width / (float)box[2], fbo->height / (float)box[3]);

    GLSL_SetUniformVec4(&tr.dofShader, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(&tr.dofShader, UNIFORM_EFFECTRECT, rect);
    GLSL_SetUniformVec4(&tr.dofShader, UNIFORM_EFFECTPARAMS, params);
    GL_BindToTMU(tr.renderDepthImage, TB_LIGHTMAP);

    FBO_Blit(fbo, box, NULL, tr.screenScratchFbo, box, &tr.dofShader, NULL, 0);
    FBO_FastBlit(tr.screenScratchFbo, box, fbo, box, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}
