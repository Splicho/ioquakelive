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

// r_effectsStatus: what each scene effect is really doing, and why not.
//
// Most effects of this renderer can be asked for by a cvar and still not run:
// a pass whose shader is only built when its cvar was on at renderer start, a
// latched cvar waiting for a vid_restart, programs that failed to build, a
// feature the GL lacks, a map without a sun.  The capture tools need to know
// before they record, so this prints one line per effect:
//
//   effect <name> <on|off|FAIL|n/a> <cvar>=<value> : <detail>
//
//   on    asked for and ready (it draws whenever the scene has something for it)
//   off   not asked for (cvar 0, or 2 = demos only with no demo playing)
//   FAIL  asked for but it cannot run; the detail says why
//   n/a   asked for, but the loaded map has nothing for it (no sun, no cube maps)
//
// and a closing "effects: N on, N off, N FAIL, N n/a" line.  It only reads
// state: nothing is built, loaded or changed.

#include "tr_local.h"

extern cvar_t* r_dofStrength;
extern cvar_t* r_sunShafts;
extern cvar_t* r_lava;
extern cvar_t* r_lavaLook;

typedef enum {
    EF_ON,
    EF_OFF,
    EF_FAIL,
    EF_NA,
    EF_COUNT
} efState_t;

static const char* efNames[EF_COUNT] = {"on", "off", "FAIL", "n/a"};
static int efCounts[EF_COUNT];

static void EF_Line(const char* name, efState_t state, const char* cvar, const char* value, const char* fmt, ...) __attribute__((format(printf, 5, 6)));

static void EF_Line(const char* name, efState_t state, const char* cvar, const char* value, const char* fmt, ...) {
    va_list ap;
    char detail[256];

    va_start(ap, fmt);
    Q_vsnprintf(detail, sizeof(detail), fmt, ap);
    va_end(ap);

    efCounts[state]++;
    ri.Printf(PRINT_ALL, "effect %s %s %s=%s : %s\n", name, efNames[state], cvar, value[0] ? value : "\"\"", detail);
}

static void EF_IntLine(const char* name, efState_t state, const char* cvar, int value, const char* detail) {
    EF_Line(name, state, cvar, va("%d", value), "%s", detail);
}

/*
A latched cvar whose new value only takes effect at the next vid_restart:
the renderer runs with the old one meanwhile.
*/
static qboolean EF_Latched(const char* name, const cvar_t* cv) {
    if (!cv->latchedString) {
        return qfalse;
    }
    EF_Line(name, EF_FAIL, cv->name, cv->string, "%s %s waits for a vid_restart: the renderer still runs with %s", cv->name, cv->latchedString,
            cv->string);
    return qtrue;
}

/*
The 0 / 1 always / 2 demos only cvars: reports "off" and returns qfalse when
the effect is not asked for right now.
*/
static qboolean EF_Wanted(const char* name, const cvar_t* cv) {
    if (R_EffectActive(cv)) {
        return qtrue;
    }
    if (cv->integer == 2) {
        EF_Line(name, EF_OFF, cv->name, cv->string, "2 = only while a demo plays, and none is playing");
    } else {
        EF_Line(name, EF_OFF, cv->name, cv->string, "off");
    }
    return qfalse;
}

static qboolean EF_SunInMap(void) {
    return !tr.world || VectorLength(tr.sunLight) > 0.0f || r_forceSun->integer;
}

/*
The passes over the finished scene (film, depth of field, refraction, shock
waves, heat haze) only get their shader when their cvar was on at renderer
start, and all of them need the off screen scene target and its scratch copy.
*/
static void EF_ScenePass(const char* name, const cvar_t* cv, qboolean scene, const shaderProgram_t* program, qboolean extra,
                         const char* extraWhy, const char* detail) {
    if (!EF_Wanted(name, cv)) {
        return;
    }
    if (!scene) {
        EF_Line(name, EF_FAIL, cv->name, cv->string, "no scene post process (r_postProcess 0 or no framebuffer objects)");
    } else if (!program->program) {
        EF_Line(name, EF_FAIL, cv->name, cv->string, "its shader was not built: %s was 0 when the renderer started (needs a vid_restart)", cv->name);
    } else if (!tr.screenScratchFbo || !tr.renderDepthImage) {
        EF_Line(name, EF_FAIL, cv->name, cv->string, "no scratch target or depth image: they are made at renderer start (needs a vid_restart)");
    } else if (!extra) {
        EF_Line(name, EF_FAIL, cv->name, cv->string, "%s", extraWhy);
    } else {
        EF_Line(name, EF_ON, cv->name, cv->string, "%s", detail);
    }
}

void R_EffectsStatus_f(void) {
    const char* why;
    const char* lutFile;
    qboolean scene, sun;
    int value;

    Com_Memset(efCounts, 0, sizeof(efCounts));
    scene = glRefConfig.framebufferObject && r_postProcess->integer && tr.renderFbo;
    sun = EF_SunInMap();

    ri.Printf(PRINT_ALL, "effects status: map %s, demo %s\n", tr.world ? tr.world->baseName : "(none)",
              ri.Cvar_VariableIntegerValue("cl_demoPlaying") ? "playing" : "not playing");

    /* the frame */
    if (!r_postProcess->integer) {
        EF_Line("postprocess", EF_OFF, "r_postProcess", r_postProcess->string, "off: every scene pass below is skipped");
    } else if (!scene) {
        EF_Line("postprocess", EF_FAIL, "r_postProcess", r_postProcess->string, "no off screen scene target (framebuffer objects missing)");
    } else {
        EF_Line("postprocess", EF_ON, "r_postProcess", r_postProcess->string, "scene target %dx%d", tr.renderFbo->width, tr.renderFbo->height);
    }

    if (!EF_Latched("hdr", r_hdr)) {
        if (!r_hdr->integer) {
            EF_Line("hdr", EF_OFF, "r_hdr", r_hdr->string, "off");
        } else if (!glRefConfig.textureFloat) {
            EF_Line("hdr", EF_FAIL, "r_hdr", r_hdr->string, "no float textures (r_ext_texture_float or the GL): 8 bit scene");
        } else {
            EF_Line("hdr", EF_ON, "r_hdr", r_hdr->string, "float scene target");
        }
    }

    if (!EF_Latched("msaa", r_ext_framebuffer_multisample)) {
        if (!r_ext_framebuffer_multisample->integer) {
            EF_Line("msaa", EF_OFF, r_ext_framebuffer_multisample->name, r_ext_framebuffer_multisample->string, "off");
        } else if (!tr.msaaResolveFbo) {
            EF_Line("msaa", EF_FAIL, r_ext_framebuffer_multisample->name, r_ext_framebuffer_multisample->string,
                    "no multisampled scene target (framebuffer multisample missing)");
        } else {
            EF_Line("msaa", EF_ON, r_ext_framebuffer_multisample->name, r_ext_framebuffer_multisample->string, "%d samples",
                    r_ext_framebuffer_multisample->integer);
        }
    }

    if (!r_toneMap->integer) {
        EF_Line("tonemap", EF_OFF, "r_toneMap", r_toneMap->string, "off");
    } else if (!r_hdr->integer || !scene) {
        EF_Line("tonemap", EF_FAIL, "r_toneMap", r_toneMap->string, "needs r_hdr 1 and the scene post process");
    } else {
        EF_Line("tonemap", EF_ON, "r_toneMap", r_toneMap->string, "on");
    }

    if (!r_autoExposure->integer) {
        EF_Line("autoexposure", EF_OFF, "r_autoExposure", r_autoExposure->string, "off");
    } else if (!r_hdr->integer || !r_toneMap->integer || !scene) {
        EF_Line("autoexposure", EF_FAIL, "r_autoExposure", r_autoExposure->string, "needs r_hdr 1, r_toneMap 1 and the scene post process");
    } else {
        EF_Line("autoexposure", EF_ON, "r_autoExposure", r_autoExposure->string, "on");
    }

    /* lighting */
    if (!EF_Latched("ao", r_ao)) {
        if (!r_ao->integer) {
            EF_Line("ao", EF_OFF, "r_ao", r_ao->string, "off");
        } else if ((why = R_AoFailure()) != NULL) {
            EF_Line("ao", EF_FAIL, "r_ao", r_ao->string, "%s", why);
        } else {
            EF_Line("ao", EF_ON, "r_ao", r_ao->string, "%s", r_ao->integer >= 2 ? "capture quality (full resolution)" : "game quality (half resolution)");
        }
    }

    if (!EF_Latched("contactshadows", r_contactShadows) && EF_Wanted("contactshadows", r_contactShadows)) {
        vec3_t dir;
        float weight;
        qboolean sunLit;

        R_ContactShadowLight(dir, &weight, &sunLit);
        if ((why = R_ContactShadowFailure()) != NULL) {
            EF_Line("contactshadows", EF_FAIL, "r_contactShadows", r_contactShadows->string, "%s", why);
        } else if (!tr.renderFbo) {
            EF_Line("contactshadows", EF_FAIL, "r_contactShadows", r_contactShadows->string, "no render target (needs framebuffer objects)");
        } else if (r_contactShadowStrength->value <= 0.0f) {
            EF_Line("contactshadows", EF_OFF, "r_contactShadows", r_contactShadows->string, "r_contactShadowStrength is 0");
        } else {
            EF_Line("contactshadows", EF_ON, "r_contactShadows", r_contactShadows->string, "toward the %s (%.2f %.2f %.2f), weight %.2f",
                    sunLit ? "sun" : "light grid", dir[0], dir[1], dir[2], weight);
        }
    }

    if (!EF_Latched("ssgi", r_ssgi) && EF_Wanted("ssgi", r_ssgi)) {
        if ((why = R_SsgiFailure()) != NULL) {
            EF_Line("ssgi", EF_FAIL, "r_ssgi", r_ssgi->string, "%s", why);
        } else if (!scene) {
            EF_Line("ssgi", EF_FAIL, "r_ssgi", r_ssgi->string, "no scene post process (r_postProcess 0 or no framebuffer objects)");
        } else if (r_ssgiStrength->value <= 0.0f) {
            EF_Line("ssgi", EF_OFF, "r_ssgi", r_ssgi->string, "r_ssgiStrength is 0: no pass runs");
        } else {
            EF_Line("ssgi", EF_ON, "r_ssgi", r_ssgi->string, "quality %d, radius %d, strength %.2f%s", r_ssgiQuality->integer,
                    r_ssgiRadius->integer, r_ssgiStrength->value, r_ssgi->integer == 2 ? " (demos only)" : "");
        }
    }

    if (!EF_Latched("ssao", r_ssao)) {
        if (!r_ssao->integer) {
            EF_Line("ssao", EF_OFF, "r_ssao", r_ssao->string, "off");
        } else if (!tr.screenSsaoFbo || !tr.ssaoShader.program) {
            EF_Line("ssao", EF_FAIL, "r_ssao", r_ssao->string, "no ssao target or shader (needs a vid_restart)");
        } else {
            EF_Line("ssao", EF_ON, "r_ssao", r_ssao->string, "on");
        }
    }

    if (!EF_Latched("sunshadows", r_sunShadows)) {
        if (!R_SUNLIGHT_MODE()) {
            EF_Line("sunshadows", EF_OFF, "r_sunShadows", r_sunShadows->string, "off");
        } else if (!tr.sunShadowDepthImage[0]) {
            EF_Line("sunshadows", EF_FAIL, "r_sunShadows", r_sunShadows->string, "no sun shadow maps: they are made at renderer start (needs a vid_restart)");
        } else if (!sun) {
            EF_Line("sunshadows", EF_NA, "r_sunShadows", r_sunShadows->string, "this map declares no sun");
        } else {
            EF_Line("sunshadows", EF_ON, "r_sunShadows", r_sunShadows->string, "%dx%d cascades", r_shadowMapSize->integer, r_shadowMapSize->integer);
        }
    }

    if (EF_Wanted("playershadows", r_playerShadows)) {
        if (!glRefConfig.framebufferObject || !tr.pshadowMaps[0]) {
            EF_Line("playershadows", EF_FAIL, "r_playerShadows", r_playerShadows->string, "no shadow maps (framebuffer objects missing)");
        } else {
            EF_Line("playershadows", EF_ON, "r_playerShadows", r_playerShadows->string, "on");
        }
    }

    if (!EF_Latched("cubemaps", r_cubeMapping)) {
        if (!r_cubeMapping->integer) {
            EF_Line("cubemaps", EF_OFF, "r_cubeMapping", r_cubeMapping->string, "off");
        } else if (tr.world && !tr.numCubemaps) {
            EF_Line("cubemaps", EF_NA, "r_cubeMapping", r_cubeMapping->string, "this map has no cube maps");
        } else {
            EF_Line("cubemaps", EF_ON, "r_cubeMapping", r_cubeMapping->string, "%d cube maps", tr.numCubemaps);
        }
    }

    if (r_ssr->integer && !R_SsrSupported()) {
        EF_Line("ssr", EF_FAIL, "r_ssr", r_ssr->string, "needs OpenGL 3.2, GLSL 1.50 and framebuffer objects");
    } else if (!r_ssr->integer) {
        EF_Line("ssr", EF_OFF, "r_ssr", r_ssr->string, "off");
    } else if ((why = R_SsrFailure()) != NULL) {
        EF_Line("ssr", EF_FAIL, "r_ssr", r_ssr->string, "%s", why);
    } else if (!scene) {
        EF_Line("ssr", EF_FAIL, "r_ssr", r_ssr->string, "no scene post process (r_postProcess 0 or no framebuffer objects)");
    } else {
        EF_Line("ssr", EF_ON, "r_ssr", r_ssr->string, "on");
    }

    if (!r_taa->integer) {
        EF_Line("taa", EF_OFF, "r_taa", r_taa->string, "off");
    } else if ((why = R_TaaFailure()) != NULL) {
        EF_Line("taa", EF_FAIL, "r_taa", r_taa->string, "%s", why);
    } else if (!scene) {
        EF_Line("taa", EF_FAIL, "r_taa", r_taa->string, "no scene post process (r_postProcess 0 or no framebuffer objects)");
    } else {
        EF_Line("taa", EF_ON, "r_taa", r_taa->string, "%s, feedback %.2f, sharpen %.2f%s", r_taa->integer == 2 ? "demos only" : "on",
                r_taaFeedback->value, r_taaSharpen->value, r_ext_framebuffer_multisample->integer ? ", with MSAA" : "");
    }

    /* the air */
    if (!r_sunShafts->integer) {
        EF_Line("sunshafts", EF_OFF, "r_sunShafts", r_sunShafts->string, "off");
    } else if ((why = R_SunShaftsFailure()) != NULL) {
        EF_Line("sunshafts", EF_FAIL, "r_sunShafts", r_sunShafts->string, "%s", why);
    } else if (!scene || !tr.renderDepthImage) {
        EF_Line("sunshafts", EF_FAIL, "r_sunShafts", r_sunShafts->string, "no scene post process or depth image (needs a vid_restart)");
    } else if (!sun) {
        EF_Line("sunshafts", EF_NA, "r_sunShafts", r_sunShafts->string, "this map declares no sun");
    } else {
        EF_Line("sunshafts", EF_ON, "r_sunShafts", r_sunShafts->string, "%s",
                r_sunShafts->integer != 2 && R_SUNLIGHT_MODE() && tr.sunShadowDepthImage[0] ? "through the sun shadow maps" : "screen space");
    }

    if (EF_Wanted("dlightvolumetric", r_dlightVolumetric)) {
        if ((why = R_DlightVolumetricFailure()) != NULL) {
            EF_Line("dlightvolumetric", EF_FAIL, "r_dlightVolumetric", r_dlightVolumetric->string, "%s", why);
        } else if (!scene || !tr.renderDepthImage) {
            EF_Line("dlightvolumetric", EF_FAIL, "r_dlightVolumetric", r_dlightVolumetric->string,
                    "no scene post process or depth image (needs a vid_restart)");
        } else {
            EF_Line("dlightvolumetric", EF_ON, "r_dlightVolumetric", r_dlightVolumetric->string, "%s, up to %d lights, strength %.2f",
                    r_dlightVolumetric->integer == 2 ? "demos only" : "on", r_dlightVolumetricMax->integer, r_dlightVolumetricStrength->value);
        }
    }

    if (!r_depthHaze->integer) {
        EF_Line("depthhaze", EF_OFF, "r_depthHaze", r_depthHaze->string, "off");
    } else if (!scene || !tr.depthHazeShader.program || !tr.renderDepthImage) {
        EF_Line("depthhaze", EF_FAIL, "r_depthHaze", r_depthHaze->string, "no shader, depth image or scene post process");
    } else {
        EF_Line("depthhaze", EF_ON, "r_depthHaze", r_depthHaze->string, "amount %.2f", r_depthHazeAmount->value);
    }

    value = ri.Cvar_VariableIntegerValue("cg_smoke");
    if (!value) {
        EF_IntLine("smoke", EF_OFF, "cg_smoke", value, "classic sprite smoke");
    } else if ((why = R_SmokeFailure()) != NULL) {
        EF_IntLine("smoke", EF_FAIL, "cg_smoke", value, why);
    } else if (!scene || !tr.renderDepthImage) {
        EF_IntLine("smoke", EF_FAIL, "cg_smoke", value, "no scene post process or depth image");
    } else {
        EF_IntLine("smoke", EF_ON, "cg_smoke", value, R_SmokeMode() >= 2 ? "volume" : "lit particles");
    }

    value = ri.Cvar_VariableIntegerValue("cg_lavaSmoke");
    if (!value) {
        EF_IntLine("lavasmoke", EF_OFF, "cg_lavaSmoke", value, "off");
    } else if (!scene || !tr.lavaSmokeShader.program || !tr.renderDepthImage) {
        EF_IntLine("lavasmoke", EF_FAIL, "cg_lavaSmoke", value, "no shader, depth image or scene post process");
    } else {
        EF_IntLine("lavasmoke", EF_ON, "cg_lavaSmoke", value, "on");
    }

    /* surfaces */
    if (!r_lava->integer) {
        EF_Line("lava", EF_OFF, "r_lava", r_lava->string, "stock lava and slime");
    } else if ((why = R_LavaFailure()) != NULL) {
        EF_Line("lava", EF_FAIL, "r_lava", r_lava->string, "%s", why);
    } else {
        EF_Line("lava", EF_ON, "r_lava", r_lava->string, "mode %d, look %d", R_LavaMode(), r_lavaLook->integer);
    }

    if (!EF_Latched("edgechips", r_edgeChip)) {
        if (!r_edgeChip->integer) {
            EF_Line("edgechips", EF_OFF, "r_edgeChip", r_edgeChip->string, "off");
        } else if (!tr.world) {
            EF_Line("edgechips", EF_NA, "r_edgeChip", r_edgeChip->string, "no map loaded");
        } else if (!R_EdgeChipSurfaces()) {
            EF_Line("edgechips", EF_FAIL, "r_edgeChip", r_edgeChip->string, "no surface of this map got chips (see the r_edgeChip line of the map load)");
        } else {
            EF_Line("edgechips", EF_ON, "r_edgeChip", r_edgeChip->string, "%d surfaces chipped", R_EdgeChipSurfaces());
        }
    }

    value = ri.Cvar_VariableIntegerValue("cg_goreQuality");
    if (!ri.Cvar_VariableIntegerValue("cg_gore") || value <= 0) {
        EF_IntLine("gore", EF_OFF, "cg_goreQuality", value, "no liquid gore (cg_gore 0 or cg_goreQuality 0)");
    } else if ((why = R_FluidFailure()) != NULL) {
        EF_IntLine("gore", EF_FAIL, "cg_goreQuality", value, why);
    } else {
        EF_IntLine("gore", EF_ON, "cg_goreQuality", value, "liquid gore");
    }

    if (!r_caustics->integer) {
        EF_Line("caustics", EF_OFF, "r_caustics", r_caustics->string, "off");
    } else if ((why = R_CausticsStatus()) == NULL) {
        EF_Line("caustics", EF_FAIL, "r_caustics", r_caustics->string, "no caustics program or image");
    } else {
        EF_Line("caustics", R_EffectActive(r_caustics) ? EF_ON : EF_OFF, "r_caustics", r_caustics->string, "%s", why);
    }

    /* over the finished scene, in drawing order */
    EF_ScenePass("refraction", r_waterRefraction, scene, &tr.refractShader, tr.waterDepthFbo != NULL, "no water depth target (needs a vid_restart)",
                 "on");
    EF_ScenePass("shockwave", r_shockwave, scene, &tr.shockwaveShader, qtrue, "", "on");
    EF_ScenePass("heathaze", r_heatHaze, scene, &tr.heatHazeShader, qtrue, "", "on");

    if (!EF_Latched("sunrays", r_drawSunRays)) {
        if (!r_drawSunRays->integer) {
            EF_Line("sunrays", EF_OFF, "r_drawSunRays", r_drawSunRays->string, "off");
        } else if (!tr.sunRaysFbo) {
            EF_Line("sunrays", EF_FAIL, "r_drawSunRays", r_drawSunRays->string, "no sun rays target (needs a vid_restart)");
        } else if (!sun) {
            EF_Line("sunrays", EF_NA, "r_drawSunRays", r_drawSunRays->string, "this map declares no sun");
        } else {
            EF_Line("sunrays", EF_ON, "r_drawSunRays", r_drawSunRays->string, "on");
        }
    }

    EF_ScenePass("dof", r_dof, scene, &tr.dofShader, r_dofStrength->value > 0.0f, "r_dofStrength is 0", va("strength %.2f", r_dofStrength->value));
    EF_ScenePass("film", r_film, scene, &tr.filmShader, qtrue, "",
                 va("contrast %.2f, tint %.2f, saturation %.2f", r_filmContrast->value, r_filmTint->value, r_filmSaturation->value));

    lutFile = R_FilmLutInUse();
    if (!r_filmLut->string[0] || r_filmLutStrength->value <= 0.0f) {
        EF_Line("lut", EF_OFF, "r_filmLut", r_filmLut->string, "no LUT (r_filmLut empty or r_filmLutStrength 0)");
    } else if (!R_EffectActive(r_film) || !tr.filmShader.program) {
        EF_Line("lut", EF_FAIL, "r_filmLut", r_filmLut->string, "the LUT is applied by the film look, which is not running (see film)");
    } else if (!lutFile) {
        EF_Line("lut", EF_FAIL, "r_filmLut", r_filmLut->string, "not loaded: file not found or unreadable (see the LUT warning)");
    } else {
        EF_Line("lut", EF_ON, "r_filmLut", r_filmLut->string, "%s, strength %.2f%s", lutFile, r_filmLutStrength->value,
                r_filmLutPerMap->integer ? ", per map" : "");
    }

    /* the lens */
    if (!r_lensFlare->integer && r_lensDirt->value <= 0.0f) {
        EF_Line("lensflare", EF_OFF, "r_lensFlare", r_lensFlare->string, "off, and r_lensDirt is 0");
    } else if ((why = R_LensFlareFailure()) != NULL) {
        EF_Line("lensflare", EF_FAIL, "r_lensFlare", r_lensFlare->string, "%s", why);
    } else if (!scene) {
        EF_Line("lensflare", EF_FAIL, "r_lensFlare", r_lensFlare->string, "no scene post process (set it, then vid_restart)");
    } else if (r_lensFlare->integer && !R_EffectActive(r_lensFlare)) {
        EF_Line("lensflare", EF_NA, "r_lensFlare", r_lensFlare->string, "demos only (flares and dirt), no demo playing");
    } else {
        EF_Line("lensflare", EF_ON, "r_lensFlare", r_lensFlare->string, "%s, dirt %.2f", r_lensFlare->integer ? va("flares, strength %.2f", r_lensFlareStrength->value) : "no flares",
                r_lensDirt->value);
    }

    ri.Printf(PRINT_ALL, "effects: %d on, %d off, %d FAIL, %d n/a\n", efCounts[EF_ON], efCounts[EF_OFF], efCounts[EF_FAIL], efCounts[EF_NA]);
}
