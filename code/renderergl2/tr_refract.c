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

// Water refraction.
//
// Two steps.  After the view is drawn, its water surfaces are drawn once more
// into a depth buffer of their own, which marks the pixels that look through
// water and how far away the surface is.  Then a full screen pass fetches the
// scene from a rippling, displaced position wherever that mark is set.

#include "tr_local.h"

cvar_t* r_waterRefraction;
cvar_t* r_waterRefractionStrength;
cvar_t* r_waterRefractionScale;
cvar_t* r_waterRefractionSpeed;

void R_WaterRefractionInit(void) {
    r_waterRefraction = ri.Cvar_Get("r_waterRefraction", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_waterRefraction, "Ripple what is seen through water surfaces.\n0 off, 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_waterRefractionStrength = ri.Cvar_Get("r_waterRefractionStrength", "0.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_waterRefractionStrength, "How far water refraction displaces the view, 0 to 1.");

    r_waterRefractionScale = ri.Cvar_Get("r_waterRefractionScale", "48", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_waterRefractionScale, "Size of the water refraction ripples, in world units.");

    r_waterRefractionSpeed = ri.Cvar_Get("r_waterRefractionSpeed", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_waterRefractionSpeed, "Speed of the water refraction ripples. 0 freezes them.");
}

/*
Draws the water surfaces of the main view, depth only, into tr.waterDepthFbo.
*/
void RB_WaterMask(drawSurf_t* drawSurfs, int numDrawSurfs) {
    FBO_t* oldFbo;

    if (!tr.waterDepthFbo || !R_EffectActive(r_waterRefraction)) {
        return;
    }

    // Only the view that ends up on screen: not portals, not cubemap sides.
    if ((backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo) {
        return;
    }

    oldFbo = glState.currentFBO;

    // The viewport and scissor of the view carry over, so this clears and
    // fills just its part of the buffer.
    FBO_Bind(tr.waterDepthFbo);
    GL_State(GLS_DEFAULT);
    qglClear(GL_DEPTH_BUFFER_BIT);

    backEnd.waterMaskDrawn = qfalse;
    backEnd.depthFill = qtrue;
    backEnd.waterMask = qtrue;
    qglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    RB_RenderDrawSurfList(drawSurfs, numDrawSurfs);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);
    backEnd.waterMask = qfalse;
    backEnd.depthFill = qfalse;

    FBO_Bind(oldFbo);
}

void RB_WaterRefraction(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    vec4_t viewInfo, rect, params;
    vec3_t left, up;
    float strength;

    if (!R_EffectActive(r_waterRefraction)) {
        return;
    }

    if (!fbo || !tr.screenScratchFbo || !tr.waterDepthFbo || !tr.refractShader.program || !tr.renderDepthImage) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_waterRefraction needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    // No water in view this frame: nothing to do.
    if (!backEnd.waterMaskDrawn) {
        return;
    }
    backEnd.waterMaskDrawn = qfalse;

    strength = Com_Clamp(0.0f, 1.0f, r_waterRefractionStrength->value);
    if (strength <= 0.0f || box[2] <= 0 || box[3] <= 0) {
        return;
    }

    // The ripple terms all complete whole cycles in 20 pi, so wrapping there is seamless.
    VectorSet4(viewInfo,
               backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
               (float)fmod(backEnd.refdef.floatTime * MAX(r_waterRefractionSpeed->value, 0.0f), 20.0 * M_PI),
               1.0f / MAX(r_waterRefractionScale->value, 1.0f));
    VectorSet4(rect,
               box[0] / (float)fbo->width, box[1] / (float)fbo->height,
               fbo->width / (float)box[2], fbo->height / (float)box[3]);
    VectorSet4(params, strength * 0.02f * box[3], 0.0f, 0.0f, 0.0f);

    VectorScale(backEnd.viewParms.or.axis[1], tan(backEnd.viewParms.fovX * M_PI / 360.0f), left);
    VectorScale(backEnd.viewParms.or.axis[2], tan(backEnd.viewParms.fovY * M_PI / 360.0f), up);

    GLSL_SetUniformVec4(&tr.refractShader, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(&tr.refractShader, UNIFORM_EFFECTRECT, rect);
    GLSL_SetUniformVec4(&tr.refractShader, UNIFORM_EFFECTPARAMS, params);
    GLSL_SetUniformVec3(&tr.refractShader, UNIFORM_VIEWORIGIN, backEnd.viewParms.or.origin);
    GLSL_SetUniformVec3(&tr.refractShader, UNIFORM_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
    GLSL_SetUniformVec3(&tr.refractShader, UNIFORM_VIEWLEFT, left);
    GLSL_SetUniformVec3(&tr.refractShader, UNIFORM_VIEWUP, up);
    GL_BindToTMU(tr.renderDepthImage, TB_LIGHTMAP);
    GL_BindToTMU(tr.waterDepthImage, TB_NORMALMAP);

    FBO_Blit(fbo, box, NULL, tr.screenScratchFbo, box, &tr.refractShader, NULL, 0);
    FBO_FastBlit(tr.screenScratchFbo, box, fbo, box, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}
