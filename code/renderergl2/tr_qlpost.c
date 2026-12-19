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

cvar_t* r_bloomActive;
cvar_t* r_bloomBlurFalloff;
cvar_t* r_bloomBlurRadius;
cvar_t* r_bloomBlurScale;
cvar_t* r_bloomBrightThreshold;
cvar_t* r_bloomIntensity;
cvar_t* r_bloomPasses;
cvar_t* r_bloomSaturation;
cvar_t* r_bloomSceneIntensity;
cvar_t* r_bloomSceneSaturation;
cvar_t* r_colorCorrectActive;
cvar_t* r_contrast;
cvar_t* r_colorBlind;
cvar_t* r_colorBlindStrength;
cvar_t* r_enableBloom;
cvar_t* r_enableColorCorrect;
cvar_t* r_enablePostProcess;
cvar_t* r_floatingPointFBOs;
cvar_t* r_postProcessActive;
cvar_t* web_browserActive;

void R_QLPostRegister(void) {
    r_bloomActive = ri.Cvar_Get("r_bloomActive", "0", CVAR_ROM | CVAR_TEMP | CVAR_USERSAVE);
    r_bloomBlurFalloff = ri.Cvar_GetRange("r_bloomBlurFalloff", "0.0", "0.75", "1.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomBlurRadius = ri.Cvar_GetRange("r_bloomBlurRadius", "5", "1", "12", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomBlurScale = ri.Cvar_GetRange("r_bloomBlurScale", "0.0", "1.0", "2.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomBrightThreshold = ri.Cvar_GetRange("r_bloomBrightThreshold", "0.25", "0.0", "1.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomIntensity = ri.Cvar_GetRange("r_bloomIntensity", "0.5", "0.0", "10.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomPasses = ri.Cvar_GetRange("r_bloomPasses", "1", "1", "2", CVAR_ARCHIVE | CVAR_LATCH | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomSaturation = ri.Cvar_GetRange("r_bloomSaturation", "0.8", "0.0", "10.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomSceneIntensity = ri.Cvar_GetRange("r_bloomSceneIntensity", "1.0", "0.0", "10.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_bloomSceneSaturation = ri.Cvar_GetRange("r_bloomSceneSaturation", "1.0", "0.0", "10.0", CVAR_ARCHIVE | CVAR_REPLICATE | CVAR_USERSAVE);
    r_colorCorrectActive = ri.Cvar_Get("r_colorCorrectActive", "0", CVAR_ROM | CVAR_TEMP);
    r_contrast = ri.Cvar_Get("r_contrast", "1.0", CVAR_ARCHIVE | CVAR_USERSAVE);
    r_colorBlind = ri.Cvar_GetRange("r_colorBlind", "0", "0", "3", CVAR_ARCHIVE | CVAR_USERSAVE);
    r_colorBlindStrength =
        ri.Cvar_GetRange("r_colorBlindStrength", "100", "0", "100", CVAR_ARCHIVE | CVAR_USERSAVE);
    r_enableBloom = ri.Cvar_Get("r_enableBloom", "1", CVAR_ARCHIVE | CVAR_LATCH | CVAR_USERSAVE);
    r_enableColorCorrect = ri.Cvar_Get("r_enableColorCorrect", "1", CVAR_ARCHIVE | CVAR_LATCH | CVAR_USERSAVE);
    r_enablePostProcess = ri.Cvar_Get("r_enablePostProcess", "1", CVAR_ARCHIVE | CVAR_LATCH | CVAR_USERSAVE);
    r_floatingPointFBOs = ri.Cvar_Get("r_floatingPointFBOs", "0", CVAR_ARCHIVE | CVAR_LATCH);
    r_postProcessActive = ri.Cvar_Get("r_postProcessActive", "0", CVAR_ROM | CVAR_TEMP);
    web_browserActive = ri.Cvar_Get("web_browserActive", "0", CVAR_ROM);
}

static int R_BloomPasses(void) {
    return r_bloomPasses->value > 1.0f ? 2 : 1;
}

void R_QLPostInit(void) {
    ri.Cvar_Set("r_postProcessActive", "0");
    ri.Cvar_Set("r_colorCorrectActive", "0");
    ri.Cvar_Set("r_bloomActive", "0");

    if (!r_enablePostProcess->integer || !glRefConfig.framebufferObject || !glRefConfig.framebufferBlit) {
        return;
    }

    ri.Cvar_Set("r_postProcessActive", "1");

    if (r_enableColorCorrect->integer) {
        ri.Cvar_Set("r_colorCorrectActive", "1");
    }

    if (r_enableBloom->integer) {
        ri.Cvar_Set("r_bloomActive", "1");
    }
}

void R_QLPostCreateImages(int width, int height, int format) {
    int i, w, h;

    if (!r_bloomActive->integer) {
        return;
    }

    for (i = 1; i < 8; i++) {
        if (i < 5) {
            w = width / 2;
            h = height / 2;
        } else if (R_BloomPasses() == 2) {
            w = width / 4;
            h = height / 4;
        } else {
            break;
        }

        tr.qlBloomImage[i] = R_CreateImage(va("*qlBloom%d", i), NULL, w, h, IMGTYPE_COLORALPHA, IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE, format);
    }
}

void R_QLPostCreateFBOs(void) {
    int i;

    if (!r_postProcessActive->integer) {
        return;
    }

    if (!tr.renderFbo || !tr.screenScratchFbo) {
        if (r_colorCorrectActive->integer) {
            ri.Printf(PRINT_ALL, "Color Correct Failure - unable to create backbuffer texture. Color Correct effect disabled\n");
            ri.Cvar_Set("r_colorCorrectActive", "0");
        }

        if (r_bloomActive->integer) {
            ri.Printf(PRINT_ALL, "Bloom Failure - unable to create backbuffer texture. Bloom effect disabled\n");
            ri.Cvar_Set("r_bloomActive", "0");
        }

        R_SetColorMappings();
        return;
    }

    if (!r_bloomActive->integer) {
        return;
    }

    for (i = 1; i < 8 && tr.qlBloomImage[i]; i++) {
        tr.qlBloomFbo[i] = FBO_Create(va("_qlBloom%d", i), tr.qlBloomImage[i]->width, tr.qlBloomImage[i]->height);
        FBO_AttachImage(tr.qlBloomFbo[i], tr.qlBloomImage[i], GL_COLOR_ATTACHMENT0, 0);

        if (!R_CheckFBO(tr.qlBloomFbo[i])) {
            ri.Printf(PRINT_ALL, "Bloom Failure - unable to create FBO. Bloom effect disabled\n");
            ri.Cvar_Set("r_bloomActive", "0");
            return;
        }
    }
}

void RE_BeginBloomScene(void) {
    bloomCommand_t* cmd;

    if (!tr.registered) {
        return;
    }

    cmd = R_GetCommandBuffer(sizeof(*cmd));
    if (!cmd) {
        return;
    }
    cmd->commandId = RC_BLOOM_SCENE;
}

void RE_ApplyBloom(void) {
    bloomCommand_t* cmd;

    if (!tr.registered || !r_bloomActive->integer) {
        return;
    }

    cmd = R_GetCommandBuffer(sizeof(*cmd));
    if (!cmd) {
        return;
    }
    cmd->commandId = RC_BLOOM;
}

const void* RB_BloomScene(const void* data) {
    const bloomCommand_t* cmd = data;

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    if (r_bloomActive->integer && tr.renderFbo) {
        FBO_Bind(tr.renderFbo);
    }

    return (const void*)(cmd + 1);
}

const void* RB_Bloom(const void* data) {
    const bloomCommand_t* cmd = data;
    FBO_t *sceneFbo, *bloomFbo;
    vec4_t color;

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    if (!r_bloomActive->integer || !tr.renderFbo || !tr.qlBloomFbo[4]) {
        return (const void*)(cmd + 1);
    }

    sceneFbo = tr.renderFbo;
    if (tr.msaaResolveFbo) {
        FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        sceneFbo = tr.msaaResolveFbo;
    }

    FBO_FastBlit(sceneFbo, NULL, tr.qlBloomFbo[1], NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);

    VectorSet4(color, MAX(r_bloomBrightThreshold->value, 0.0f), 0.0f, 0.0f, 0.0f);
    FBO_Blit(tr.qlBloomFbo[1], NULL, NULL, tr.qlBloomFbo[2], NULL, &tr.qlBrightPassShader, color, 0);
    FBO_Blit(tr.qlBloomFbo[2], NULL, NULL, tr.qlBloomFbo[3], NULL, &tr.qlBlurShader[1], NULL, 0);
    FBO_Blit(tr.qlBloomFbo[3], NULL, NULL, tr.qlBloomFbo[4], NULL, &tr.qlBlurShader[0], NULL, 0);
    bloomFbo = tr.qlBloomFbo[4];

    if (tr.qlBloomFbo[7]) {
        FBO_FastBlit(tr.qlBloomFbo[4], NULL, tr.qlBloomFbo[5], NULL, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        FBO_Blit(tr.qlBloomFbo[5], NULL, NULL, tr.qlBloomFbo[6], NULL, &tr.qlBlurShader[1], NULL, 0);
        FBO_Blit(tr.qlBloomFbo[6], NULL, NULL, tr.qlBloomFbo[7], NULL, &tr.qlBlurShader[0], NULL, 0);
        bloomFbo = tr.qlBloomFbo[7];
    }

    color[0] = MAX(r_bloomSaturation->value, 0.0f);
    color[1] = MAX(r_bloomSceneSaturation->value, 0.0f);
    color[2] = MAX(r_bloomIntensity->value, 0.0f);
    color[3] = MAX(r_bloomSceneIntensity->value, 0.0f);

    if (color[1] == 1.0f && color[3] == 1.0f) {
        FBO_Blit(bloomFbo, NULL, NULL, tr.renderFbo, NULL, &tr.qlCombineShader[1], color, GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_COLOR);
    } else {
        GL_BindToTMU(bloomFbo->colorImage[0], TB_LEVELSMAP);
        FBO_Blit(sceneFbo, NULL, NULL, tr.screenScratchFbo, NULL, &tr.qlCombineShader[0], color, 0);
        FBO_FastBlit(tr.screenScratchFbo, NULL, tr.renderFbo, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    backEnd.projection2D = qfalse;

    return (const void*)(cmd + 1);
}

/*
    Daltonisation matrices (LMS based, error shifted to the channels the eye can
    still tell apart) for protanopia, deuteranopia and tritanopia. The strength
    cvar blends between the identity and the full correction.
*/
static const float colorBlindMatrices[3][3][3] = {
    {{1.00000f, 0.00000f, 0.00000f}, {0.50895f, 0.49105f, 0.00000f}, {0.61733f, -0.61732f, 1.00000f}},
    {{1.00000f, 0.00000f, 0.00000f}, {0.20232f, 0.79767f, 0.00000f}, {0.51741f, -0.51741f, 1.00000f}},
    {{3.61435f, -2.61438f, 0.00000f}, {-0.49326f, 1.49326f, 0.00000f}, {3.01087f, -3.01091f, 1.00000f}},
};

static void R_ColorBlindRows(vec3_t rows[3]) {
    float strength;
    int mode, i, j;

    mode = r_colorBlind->integer;
    strength = r_colorBlindStrength->value / 100.0f;

    if (mode < 1 || mode > 3) {
        mode = 0;
        strength = 0.0f;
    } else if (strength < 0.0f) {
        strength = 0.0f;
    } else if (strength > 1.0f) {
        strength = 1.0f;
    }

    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) {
            rows[i][j] = (i == j ? 1.0f : 0.0f) + strength * (colorBlindMatrices[mode - 1][i][j] - (i == j ? 1.0f : 0.0f));
        }
    }
}

qboolean RB_ColorCorrect(FBO_t* dst) {
    FBO_t* srcFbo;
    vec4_t color;

    if (!r_colorCorrectActive->integer || !tr.renderFbo) {
        return qfalse;
    }

    srcFbo = tr.renderFbo;
    if (tr.msaaResolveFbo) {
        FBO_FastBlit(tr.renderFbo, NULL, tr.msaaResolveFbo, NULL, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        srcFbo = tr.msaaResolveFbo;
    }

    color[0] = r_gamma->value > 0.0f && !web_browserActive->integer ? 1.0f / r_gamma->value : 1.0f;
    color[1] = MAX(2.0f * r_overBrightBits->integer, 1.0f);
    color[2] = web_browserActive->integer ? 1.0f : r_contrast->value;
    color[3] = 1.0f;

    R_ColorBlindRows(tr.colorBlindRows);

    FBO_Blit(srcFbo, NULL, NULL, dst, NULL, &tr.qlColorCorrectShader[(color[0] != 1.0f) | ((color[2] != 1.0f) << 1)], color, 0);

    backEnd.projection2D = qfalse;

    return qtrue;
}

FBO_t* RB_BindCaptureFbo(qboolean* bound) {
    FBO_t* oldFbo = glState.currentFBO;

    *bound = qfalse;

    if (!tr.screenScratchFbo || !RB_ColorCorrect(tr.screenScratchFbo)) {
        return oldFbo;
    }

    FBO_Bind(tr.screenScratchFbo);
    *bound = qtrue;

    return oldFbo;
}

/*
Motion blur for video capture. While recording, the client draws numSubFrames
frames per video frame and queues one of these before each of them, so the
frame drawn last (colour corrected, as TakeVideoFrame reads it) is added to a
half float sum with the weight the client gives it (the weights of a video
frame add up to 1: a box, smooth or trail shutter window). After the last sub-frame the sum
goes back into screenScratchFbo and the next video frame command reads it from
there. The sum is made on first use, so nothing is allocated outside capture.
*/
qboolean RE_AccumulateVideoFrame(int subFrame, int numSubFrames, float weight) {
    videoAccumCommand_t* cmd;

    if (!tr.registered || numSubFrames < 2 || subFrame < 0 || subFrame >= numSubFrames) {
        return qfalse;
    }
    if (!r_colorCorrectActive->integer || !tr.renderFbo || !tr.screenScratchFbo || !tr.screenScratchImage) {
        return qfalse;
    }

    if (!tr.videoAccumImage) {
        int w = tr.screenScratchImage->width;
        int h = tr.screenScratchImage->height;

        tr.videoAccumImage = R_CreateImage("*videoAccum", NULL, w, h, IMGTYPE_COLORALPHA,
                                           IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE, GL_RGBA16F);
        tr.videoAccumFbo = FBO_Create("_videoAccum", w, h);
        FBO_AttachImage(tr.videoAccumFbo, tr.videoAccumImage, GL_COLOR_ATTACHMENT0, 0);
        if (!R_CheckFBO(tr.videoAccumFbo)) {
            ri.Printf(PRINT_WARNING, "video motion blur: no float render target, recording without it\n");
            tr.videoAccumFbo = NULL;
        }
    }
    if (!tr.videoAccumFbo) {
        return qfalse;
    }

    cmd = R_GetCommandBuffer(sizeof(*cmd));
    if (!cmd) {
        return qfalse;
    }
    cmd->commandId = RC_VIDEOACCUM;
    cmd->subFrame = subFrame;
    cmd->numSubFrames = numSubFrames;
    cmd->weight = weight;

    return qtrue;
}

const void* RB_AccumulateVideoFrameCmd(const void* data) {
    const videoAccumCommand_t* cmd = (const videoAccumCommand_t*)data;
    vec4_t color;

    if (tess.numIndexes) {
        RB_EndSurface();
    }

    if (tr.videoAccumFbo && RB_ColorCorrect(tr.screenScratchFbo)) {
        VectorSet4(color, cmd->weight, cmd->weight, cmd->weight, 1.0f);
        FBO_Blit(tr.screenScratchFbo, NULL, NULL, tr.videoAccumFbo, NULL, NULL, color,
                 cmd->subFrame ? GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE : 0);

        if (cmd->subFrame == cmd->numSubFrames - 1) {
            FBO_Blit(tr.videoAccumFbo, NULL, NULL, tr.screenScratchFbo, NULL, NULL, NULL, 0);
            backEnd.videoAccumReady = qtrue;
        }
    }

    return (const void*)(cmd + 1);
}

/*
Video capture in I420: the colour corrected frame in screenScratchFbo becomes
the bytes of a top-down planar 4:2:0 frame (Y, then U, then V), four per texel
of tr.videoYuvFbo, so one glReadPixels of width / 4 x height * 3 / 2 RGBA
texels returns the frame as the encoder takes it. Leaves tr.videoYuvFbo bound.
qfalse (nothing drawn) when the size does not fit or the GPU cannot: the
caller converts on the CPU instead. Made on first use, kept until vid_restart.
*/
qboolean RB_VideoYuvConvert(int width, int height) {
    if ((width & 3) || (height & 1) || !tr.screenScratchImage || tr.screenScratchImage->width != width ||
        tr.screenScratchImage->height != height) {
        return qfalse;
    }

    if (!tr.videoYuvTried) {
        tr.videoYuvTried = qtrue;
        if (GLSL_InitVideoYuvShader()) {
            tr.videoYuvImage = R_CreateImage("*videoYuv", NULL, width / 4, height * 3 / 2, IMGTYPE_COLORALPHA,
                                             IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE, GL_RGBA8);
            tr.videoYuvFbo = FBO_Create("_videoYuv", width / 4, height * 3 / 2);
            FBO_AttachImage(tr.videoYuvFbo, tr.videoYuvImage, GL_COLOR_ATTACHMENT0, 0);
            if (!R_CheckFBO(tr.videoYuvFbo)) {
                tr.videoYuvFbo = NULL;
            }
        }
        if (!tr.videoYuvFbo) {
            ri.Printf(PRINT_WARNING, "video capture: no GPU colour conversion, converting on the CPU\n");
        }
    }
    if (!tr.videoYuvFbo || tr.videoYuvFbo->width != width / 4 || tr.videoYuvFbo->height != height * 3 / 2) {
        return qfalse;
    }

    FBO_BlitFromTexture(tr.screenScratchImage, NULL, NULL, tr.videoYuvFbo, NULL, &tr.videoYuvShader, NULL, 0);
    backEnd.projection2D = qfalse;
    FBO_Bind(tr.videoYuvFbo);

    return qtrue;
}

qboolean R_CaptureGammaCorrect(void) {
    return !r_colorCorrectActive->integer && tr.overbrightBits > 0 && glConfig.deviceSupportsGamma;
}
