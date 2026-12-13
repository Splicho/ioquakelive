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

// Film look.
//
// One full screen pass at the end of the scene post processing chain: colour
// grading, sharpening, vignette, grain and chromatic aberration.  It runs on
// the 3D view only, before the bloom and before the HUD is drawn, so text and
// icons stay untouched.

#include "tr_local.h"

cvar_t* r_film;
cvar_t* r_filmContrast;
cvar_t* r_filmSaturation;
cvar_t* r_filmTint;
cvar_t* r_filmSharpen;
cvar_t* r_filmVignette;
cvar_t* r_filmGrain;
cvar_t* r_filmAberration;
cvar_t* r_filmGrainSize;

void R_FilmInit(void) {
    r_film = ri.Cvar_Get("r_film", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_film, "Film look over the 3D view: grading, sharpening, vignette, grain and chromatic aberration.\n0 off, 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_filmContrast = ri.Cvar_Get("r_filmContrast", "0.25", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmContrast, "Film look contrast, 0 to 1. Deepens shadows and lifts highlights along an S curve.");

    r_filmSaturation = ri.Cvar_Get("r_filmSaturation", "1.0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmSaturation, "Film look saturation, 0 to 2. 1 leaves colours alone, 0 is black and white.");

    r_filmTint = ri.Cvar_Get("r_filmTint", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmTint, "Film look split toning, 0 to 1. Cools the shadows and warms the highlights.");

    r_filmSharpen = ri.Cvar_Get("r_filmSharpen", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmSharpen, "Film look sharpening, 0 to 1. Counters the softness of antialiasing and bloom.");

    r_filmVignette = ri.Cvar_Get("r_filmVignette", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmVignette, "Film look vignette, 0 to 1. Darkens the corners of the view.");

    r_filmGrain = ri.Cvar_Get("r_filmGrain", "0.2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmGrain, "Film look grain, 0 to 1.");

    r_filmGrainSize = ri.Cvar_Get("r_filmGrainSize", "1.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmGrainSize, "Film look grain size in pixels, 1 to 4. Larger values look like faster, coarser film stock.");

    r_filmAberration = ri.Cvar_Get("r_filmAberration", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmAberration, "Film look chromatic aberration, 0 to 1. Splits colours towards the corners of the view.");
}

void RB_Film(FBO_t* fbo, ivec4_t box) {
    static qboolean warned = qfalse;
    vec4_t grade, lens, viewInfo;

    if (!R_EffectActive(r_film)) {
        return;
    }

    // The shader and the scratch target only exist when the film look was
    // enabled while the renderer started.
    if (!fbo || !tr.screenScratchFbo || !tr.filmShader.program) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_film needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return;
    }

    if (box[2] <= 0 || box[3] <= 0) {
        return;
    }

    VectorSet4(grade,
               Com_Clamp(0.0f, 2.0f, r_filmSaturation->value),
               Com_Clamp(0.0f, 1.0f, r_filmContrast->value),
               Com_Clamp(0.0f, 1.0f, r_filmTint->value),
               Com_Clamp(0.0f, 1.0f, r_filmSharpen->value));
    VectorSet4(lens,
               Com_Clamp(0.0f, 1.0f, r_filmVignette->value),
               Com_Clamp(0.0f, 1.0f, r_filmGrain->value),
               Com_Clamp(0.0f, 1.0f, r_filmAberration->value),
               Com_Clamp(1.0f, 4.0f, r_filmGrainSize->value));

    if (grade[0] == 1.0f && grade[1] == 0.0f && grade[2] == 0.0f && grade[3] == 0.0f &&
        lens[0] == 0.0f && lens[1] == 0.0f && lens[2] == 0.0f) {
        return;
    }

    VectorSet4(viewInfo,
               box[0] / (float)fbo->width, box[1] / (float)fbo->height,
               fbo->width / (float)box[2], fbo->height / (float)box[3]);

    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMGRADE, grade);
    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMLENS, lens);
    GLSL_SetUniformFloat(&tr.filmShader, UNIFORM_TIME, (float)fmod(backEnd.refdef.floatTime, 16.0));

    // A texture cannot be read and written in one pass, so go through the
    // scratch target and copy the result back, as the tone mapper does.
    FBO_Blit(fbo, box, NULL, tr.screenScratchFbo, box, &tr.filmShader, NULL, 0);
    FBO_FastBlit(tr.screenScratchFbo, box, fbo, box, GL_COLOR_BUFFER_BIT, GL_NEAREST);
}
