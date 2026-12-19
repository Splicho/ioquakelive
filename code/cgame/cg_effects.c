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
#include "cg_local.h"
#include "cg_fx_compat.h"

void CG_BubbleTrail(vec3_t start, vec3_t end, float spacing) {
    vec3_t move;
    vec3_t vec;
    float len;
    int i;

    if (!cg_bubbleTrail.integer) {
        return;
    }

    VectorCopy(start, move);
    VectorSubtract(end, start, vec);
    len = VectorNormalize(vec);

    if (CG_FX_RunScript(EffectScripts.bubbles, NULL, start, vec, NULL)) {
        return;
    }

    i = rand() % (int)spacing;
    VectorMA(move, i, vec, move);

    VectorScale(vec, spacing, vec);

    for (; i < len; i += spacing) {
        localEntity_t* le;
        refEntity_t* re;

        le = CG_AllocLocalEntity();
        le->leFlags = LEF_PUFF_DONT_SCALE;
        le->leType = LE_MOVE_SCALE_FADE;
        le->startTime = cg.time;
        le->endTime = cg.time + 1000 + random() * 250;
        le->lifeRate = 1.0 / (le->endTime - le->startTime);

        re = &le->refEntity;
        re->shaderTime = cg.time / 1000.0f;

        re->reType = RT_SPRITE;
        re->rotation = 0;
        re->radius = 3;
        re->customShader = cgs.media.waterBubbleShader;
        re->shaderRGBA[0] = 0xff;
        re->shaderRGBA[1] = 0xff;
        re->shaderRGBA[2] = 0xff;
        re->shaderRGBA[3] = 0xff;

        le->color[3] = 1.0;

        le->pos.trType = TR_LINEAR;
        le->pos.trTime = cg.time;
        VectorCopy(move, le->pos.trBase);
        le->pos.trDelta[0] = crandom() * 5;
        le->pos.trDelta[1] = crandom() * 5;
        le->pos.trDelta[2] = crandom() * 5 + 6;

        VectorAdd(move, vec, move);
    }
}

localEntity_t* CG_SmokePuff(const vec3_t p, const vec3_t vel, float radius, float r, float g, float b, float a, float duration, int startTime, int fadeInTime, int leFlags, qhandle_t hShader) {
    static int seed = 0x92;
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    le->leFlags = leFlags;
    le->radius = radius;

    re = &le->refEntity;
    re->rotation = Q_random(&seed) * 360;
    re->radius = radius;
    re->shaderTime = startTime / 1000.0f;

    le->leType = LE_MOVE_SCALE_FADE;
    le->startTime = startTime;
    le->fadeInTime = fadeInTime;
    le->endTime = startTime + duration;
    if (fadeInTime > startTime) {
        le->lifeRate = 1.0 / (le->endTime - le->fadeInTime);
    } else {
        le->lifeRate = 1.0 / (le->endTime - le->startTime);
    }
    le->color[0] = r;
    le->color[1] = g;
    le->color[2] = b;
    le->color[3] = a;

    le->pos.trType = TR_LINEAR;
    le->pos.trTime = startTime;
    VectorCopy(vel, le->pos.trDelta);
    VectorCopy(p, le->pos.trBase);

    VectorCopy(p, re->origin);
    re->customShader = hShader;

    if (cgs.glconfig.hardwareType == GLHW_RAGEPRO) {
        re->customShader = cgs.media.smokePuffRageProShader;
        re->shaderRGBA[0] = 0xff;
        re->shaderRGBA[1] = 0xff;
        re->shaderRGBA[2] = 0xff;
        re->shaderRGBA[3] = 0xff;
    } else {
        re->shaderRGBA[0] = le->color[0] * 0xff;
        re->shaderRGBA[1] = le->color[1] * 0xff;
        re->shaderRGBA[2] = le->color[2] * 0xff;
        re->shaderRGBA[3] = 0xff;
    }

    re->reType = RT_SPRITE;
    re->radius = le->radius;

    return le;
}

localEntity_t* CG_SmokePuff_ql(const vec3_t p, const vec3_t vel, float radius, float r, float g, float b, float a, float duration, int startTime, int fadeInTime, int leFlags, qhandle_t hShader) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    le->leFlags = leFlags;
    le->radius = radius;

    re = &le->refEntity;
    re->radius = radius;
    re->shaderTime = startTime / 1000.0f;

    le->leType = LE_MOVE_SCALE_FADE;
    le->startTime = startTime;
    le->fadeInTime = fadeInTime;
    le->endTime = startTime + duration;
    if (fadeInTime > startTime) {
        le->lifeRate = 1.0 / (le->endTime - le->fadeInTime);
    } else {
        le->lifeRate = 1.0 / (le->endTime - le->startTime);
    }
    le->color[0] = r;
    le->color[1] = g;
    le->color[2] = b;
    le->color[3] = a;

    le->pos.trType = TR_LINEAR;
    le->pos.trTime = startTime;
    VectorCopy(vel, le->pos.trDelta);
    VectorCopy(p, le->pos.trBase);

    VectorCopy(p, re->origin);
    re->customShader = hShader;

    if (cgs.glconfig.hardwareType == GLHW_RAGEPRO) {
        re->customShader = cgs.media.smokePuffRageProShader;
        re->shaderRGBA[0] = 0xff;
        re->shaderRGBA[1] = 0xff;
        re->shaderRGBA[2] = 0xff;
        re->shaderRGBA[3] = 0xff;
    } else {
        re->shaderRGBA[0] = le->color[0] * 0xff;
        re->shaderRGBA[1] = le->color[1] * 0xff;
        re->shaderRGBA[2] = le->color[2] * 0xff;
        re->shaderRGBA[3] = 0xff;
    }

    re->reType = RT_SPRITE;
    re->radius = le->radius;

    return le;
}

void CG_SpawnEffect(vec3_t org) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_FADE_RGB;
    le->startTime = cg.time;
    le->endTime = cg.time + 500;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;

    re = &le->refEntity;

    re->reType = RT_MODEL;
    re->shaderTime = cg.time / 1000.0f;

    re->hModel = cgs.media.teleportEffectModel;
    AxisClear(re->axis);

    VectorCopy(org, re->origin);
    re->origin[2] += 16;
}

void CG_SpawnIceShard(const vec3_t origin, const vec3_t velocity, qhandle_t hModel) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_FRAGMENT;
    le->startTime = cg.time;
    le->endTime = le->startTime + 5000 + random() * 3000;

    VectorCopy(origin, re->origin);
    AxisCopy(axisDefault, re->axis);
    re->hModel = hModel;

    le->pos.trType = TR_GRAVITY;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);
    le->pos.trTime = cg.time;

    le->bounceFactor = 0.6f;

    le->leBounceSoundType = 4;
    le->leMarkType = LEMT_ICE;
}

void CG_ThawPlayer(const vec3_t origin) {
    qhandle_t whiteIce = cgs.media.iceWhiteModel;
    qhandle_t blueIce = cgs.media.iceBlueModel;
    vec3_t vel;
    int i;
    qhandle_t model;

    for (i = 0; i < 7; i++) {
        vel[0] = crandom() * 250.0f;
        vel[1] = crandom() * 250.0f;
        vel[2] = crandom() * 250.0f;

        model = (i & 1) ? blueIce : whiteIce;
        CG_SpawnIceShard(origin, vel, model);
    }
}

#define ICE_TRAIL_STEP 150

void CG_IceTrail(localEntity_t* le) {
    int t;
    int last;

    t = ((cg.oldTime - le->startTime + ICE_TRAIL_STEP) / ICE_TRAIL_STEP) * ICE_TRAIL_STEP;
    last = ((cg.time - le->startTime) / ICE_TRAIL_STEP) * ICE_TRAIL_STEP;

    for (; t <= last; t += ICE_TRAIL_STEP) {
        localEntity_t* puff;
        vec3_t at;

        BG_EvaluateTrajectory(&le->pos, le->startTime + t, at);
        puff = CG_SmokePuff(at, vec3_origin, 20.0f, 1.0f, 1.0f, 1.0f, 1.0f, 2000.0f,
                            le->startTime + t, 0, 0, cgs.media.iceTrailShader);
        puff->leType = LE_FADE_RGB;
        puff->pos.trDelta[2] = 40.0f;
    }
}

void CG_LightningBoltBeam(vec3_t start, vec3_t end) {
    localEntity_t* le;
    refEntity_t* beam;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_SHOWREFENTITY;
    le->startTime = cg.time;
    le->endTime = cg.time + 50;

    beam = &le->refEntity;

    VectorCopy(start, beam->origin);
    VectorCopy(end, beam->oldorigin);

    beam->reType = RT_LIGHTNING;
    beam->customShader = cgs.media.lightningShader[0];
}

void CG_LightningDischargeEffect(int intensity) {
    qhandle_t shader;
    localEntity_t* le;
    float radius;
    float duration;

    shader = trap_R_RegisterShader("models/weaphits/electric.tga");

    radius = (float)((intensity * 10 + 0x30) >> 4);
    duration = (float)(intensity + 300);

    le = CG_SmokePuff(cg.refdef.vieworg, vec3_origin,
                      radius,
                      1.0f, 1.0f, 1.0f, 1.0f,
                      duration,
                      cg.time,
                      0,
                      0,
                      shader);

    le->leType = LE_SCALE_FADE;
}

void CG_KamikazeEffect(vec3_t org) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_KAMIKAZE;
    le->startTime = cg.time;
    le->endTime = cg.time + 3000;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;

    VectorClear(le->angles.trBase);

    re = &le->refEntity;

    re->reType = RT_MODEL;
    re->shaderTime = cg.time / 1000.0f;

    re->hModel = cgs.media.kamikazeEffectModel;

    VectorCopy(org, re->origin);
}

void CG_ObeliskExplode(vec3_t org, int entityNum) {
    localEntity_t* le;
    vec3_t origin;

    VectorCopy(org, origin);
    origin[2] += 64;
    le = CG_MakeExplosion(origin, vec3_origin,
                          cgs.media.dishFlashModel,
                          cgs.media.rocketExplosionShader,
                          600, qtrue);
    le->light = 300;
    le->lightColor[0] = 1;
    le->lightColor[1] = 0.75;
    le->lightColor[2] = 0.0;
}

void CG_ObeliskPain(vec3_t org) {
    float r;
    sfxHandle_t sfx;

    r = rand() & 3;
    if (r < 2) {
        sfx = cgs.media.obeliskHitSound1;
    } else if (r == 2) {
        sfx = cgs.media.obeliskHitSound2;
    } else {
        sfx = cgs.media.obeliskHitSound3;
    }
    trap_S_StartSound(org, ENTITYNUM_NONE, CHAN_BODY, sfx);
}

void CG_InvulnerabilityImpact(vec3_t org, vec3_t angles) {
    localEntity_t* le;
    refEntity_t* re;
    int r;
    sfxHandle_t sfx;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_INVULIMPACT;
    le->startTime = cg.time;
    le->endTime = cg.time + 1000;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;

    re = &le->refEntity;

    re->reType = RT_MODEL;
    re->shaderTime = cg.time / 1000.0f;

    re->hModel = cgs.media.invulnerabilityImpactModel;

    VectorCopy(org, re->origin);
    AnglesToAxis(angles, re->axis);

    r = rand() & 3;
    if (r < 2) {
        sfx = cgs.media.invulnerabilityImpactSound1;
    } else if (r == 2) {
        sfx = cgs.media.invulnerabilityImpactSound2;
    } else {
        sfx = cgs.media.invulnerabilityImpactSound3;
    }
    trap_S_StartSound(org, ENTITYNUM_NONE, CHAN_BODY, sfx);
}

void CG_InvulnerabilityJuiced(vec3_t org) {
    localEntity_t* le;
    refEntity_t* re;
    vec3_t angles;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_INVULJUICED;
    le->startTime = cg.time;
    le->endTime = cg.time + 10000;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;

    re = &le->refEntity;

    re->reType = RT_MODEL;
    re->shaderTime = cg.time / 1000.0f;

    re->hModel = cgs.media.invulnerabilityJuicedModel;

    VectorCopy(org, re->origin);
    VectorClear(angles);
    AnglesToAxis(angles, re->axis);

    trap_S_StartSound(org, ENTITYNUM_NONE, CHAN_BODY, cgs.media.invulnerabilityJuicedSound);
}

void CG_ScorePlum(int client, vec3_t org, int score) {
    localEntity_t* le;
    refEntity_t* re;
    vec3_t angles;
    static vec3_t lastPos;

    if (client != cg.predictedPlayerState.clientNum || cg_scorePlum.integer == 0) {
        return;
    }

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_SCOREPLUM;
    le->startTime = cg.time;
    le->endTime = cg.time + 4000;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;
    le->radius = score;

    VectorCopy(org, le->pos.trBase);
    if (org[2] >= lastPos[2] - 20 && org[2] <= lastPos[2] + 20) {
        le->pos.trBase[2] -= 20;
    }

    VectorCopy(org, lastPos);

    re = &le->refEntity;

    re->reType = RT_SPRITE;
    re->radius = 16;

    VectorClear(angles);
    AnglesToAxis(angles, re->axis);
}

static floatingEffect_t cg_floatingEffects[MAX_FLOATING_EFFECTS];

floatingEffect_t* CG_AllocFloatingEffect(void) {
    int i;
    floatingEffect_t* fx;

    if (cgs.gametype == GT_RACE && (cg.snap->ps.eFlags & EF_SPECTATOR) && !(cg.snap->ps.pm_flags & PMF_FOLLOW)) {
        return NULL;
    }

    for (i = 0; i < MAX_FLOATING_EFFECTS; i++) {
        fx = &cg_floatingEffects[i];
        if (!fx->active) {
            memset(fx, 0, sizeof(*fx));
            fx->active = 1;
            fx->spawnTime = cg.time;
            fx->lifeRate = 1.0f;
            fx->color[0] = fx->color[1] = fx->color[2] = fx->color[3] = 1.0f;
            return fx;
        }
    }
    return NULL;
}

qboolean CG_ProjectFloatingEffect(const vec3_t point, float* x, float* y) {
    vec3_t trans;
    float xc, yc, px, py, z;

    VectorSubtract(point, cg.refdef.vieworg, trans);
    z = DotProduct(trans, cg.refdef.viewaxis[0]);
    if (z < 0.001f) {
        return qfalse;
    }
    px = tan(cg.refdef.fov_x * (M_PI / 360.0f));
    py = tan(cg.refdef.fov_y * (M_PI / 360.0f));
    xc = 640.0f * 0.5f;
    yc = 480.0f * 0.5f;
    *x = xc - xc * DotProduct(trans, cg.refdef.viewaxis[1]) / (z * px);
    *y = yc - yc * DotProduct(trans, cg.refdef.viewaxis[2]) / (z * py);
    return qtrue;
}

void CG_UpdateFloatingEffects(void) {
    int i;
    floatingEffect_t* fx;
    float fadeAt, a;

    for (i = 0; i < MAX_FLOATING_EFFECTS; i++) {
        fx = &cg_floatingEffects[i];
        if (!fx->active) {
            continue;
        }
        if (cg.time < fx->spawnTime || cg.time >= fx->spawnTime + fx->lifeRate) {
            fx->active = 0;
            continue;
        }
        if (fx->doFade && fx->lifeRate > 0.0f) {
            fadeAt = fx->spawnTime + fx->fadeStart;
            if (fadeAt <= cg.time) {
                a = 1.0f - (cg.time - fadeAt) / (fx->lifeRate - fx->fadeStart);
                if (a < 0.0f) {
                    a = 0.0f;
                } else if (a > 1.0f) {
                    a = 1.0f;
                }
                fx->color[3] = a;
            }
        }
    }
}

void CG_DrawFloatingEffects(void) {
    int i;
    floatingEffect_t* fx;
    vec3_t base, top, delta;
    float sx, sy, tx, ty;
    float size, life, arc, mx, my, scale;

    for (i = 0; i < MAX_FLOATING_EFFECTS; i++) {
        fx = &cg_floatingEffects[i];
        if (!fx->active) {
            continue;
        }
        if (fx->type == FE_SPRITE &&
            ((cgs.gametype >= GT_TEAM && fx->followNum == cg.snap->ps.persistant[PERS_TEAM]) ||
             ((cgs.customSettings & 0x40000) && fx->clientNum == cg.snap->ps.clientNum))) {
            continue;
        }

        VectorCopy(fx->origin, base);
        base[2] += fx->zOffset;
        VectorSubtract(base, cg.refdef.vieworg, delta);
        if (DotProduct(delta, cg.refdef.viewaxis[0]) <= 0) {
            continue;
        }
        if (!CG_ProjectFloatingEffect(base, &sx, &sy)) {
            continue;
        }

        trap_R_SetColor(fx->color);

        size = fx->minPixels;
        VectorMA(base, fx->worldSize * 0.5f, cg.refdef.viewaxis[2], top);
        if (CG_ProjectFloatingEffect(top, &tx, &ty) && size <= fabs(ty - sy) * 2.0f) {
            size = fabs(ty - sy) * 2.0f;
        }

        /* A player right in front of the camera projects their head size to
           thousands of pixels, which covers the whole screen.  There was a
           minimum size but no maximum. */
        if (cg_poiMaxPixels.value > 0.0f && size > cg_poiMaxPixels.value) {
            size = cg_poiMaxPixels.value;
        }

        life = (cg.time - fx->spawnTime) / fx->lifeRate;
        arc = life * life;
        mx = fx->velX * life + fx->accX * arc;
        my = fx->velY * life + fx->accY * arc;

        if (fx->text[0]) {
            CG_DrawText(sx - size * 0.5f + mx, sy - size + my, 0, 0.15f,
                        fx->color, fx->text, 0, 0, 0);
        }

        if (fx->shader) {
            scale = cgs.screenYScale;
            trap_R_DrawStretchPic(cgs.glconfig.vidWidth * sx / 640.0f - size * 0.5f * scale + mx * scale,
                                  cgs.glconfig.vidHeight * sy / 480.0f - size * scale + my * scale,
                                  size * scale, size * scale, 0, 0, 1, 1, fx->shader);
        }

        trap_R_SetColor(NULL);
    }
}

static const vec4_t cg_damagePlumWeaponColors[16] = {
    {0.0f, 0.0f, 0.0f, 1.0f},
    {0.0f, 0.847f, 1.0f, 1.0f},
    {1.0f, 1.0f, 0.0f, 1.0f},
    {1.0f, 0.49f, 0.0f, 1.0f},
    {0.007f, 0.564f, 0.07f, 1.0f},
    {1.0f, 0.003f, 0.003f, 1.0f},
    {1.0f, 1.0f, 0.729f, 1.0f},
    {0.0f, 1.0f, 0.0f, 1.0f},
    {0.772f, 0.0f, 1.0f, 1.0f},
    {0.003f, 0.352f, 1.0f, 1.0f},
    {0.317f, 0.666f, 0.862f, 1.0f},
    {0.0f, 1.0f, 0.701f, 1.0f},
    {1.0f, 0.0f, 0.486f, 1.0f},
    {0.721f, 0.721f, 0.721f, 1.0f},
    {0.807f, 0.647f, 0.0f, 1.0f},
    {0.0f, 0.0f, 0.0f, 0.0f},
};

void CG_DamagePlum(int damage, int weapon, vec3_t org) {
    floatingEffect_t* fx;
    int i, stackTime;
    qboolean multiHit;

    if (weapon < 0 || weapon >= 16 || !(BG_ParseWeaponStringtoFlag(cg_damagePlum.string) & (1 << weapon))) {
        return;
    }

    /*
        OSP style: add up the numbers of hits that land close together, so sustained
        fire shows one growing number. A shot that hit several players in the same
        frame keeps its separate numbers.
    */
    if (cg_damagePlumStack.integer) {
        stackTime = cg_damagePlumStackTime.integer;
        if (stackTime <= 0) {
            stackTime = 750;
        }

        multiHit = qfalse;
        for (i = 0; i < MAX_FLOATING_EFFECTS; i++) {
            fx = &cg_floatingEffects[i];
            if (fx->active && fx->type == FE_DAMAGE_NUMBER && fx->spawnTime == cg.time) {
                multiHit = qtrue;
                break;
            }
        }

        if (!multiHit) {
            for (i = 0; i < MAX_FLOATING_EFFECTS; i++) {
                fx = &cg_floatingEffects[i];
                if (!fx->active || fx->type != FE_DAMAGE_NUMBER) {
                    continue;
                }
                if (cg.time - fx->spawnTime > stackTime) {
                    continue;
                }
                damage += atoi(fx->text);
                fx->active = 0;
            }
        }
    }

    fx = CG_AllocFloatingEffect();
    if (!fx) {
        return;
    }

    fx->type = FE_DAMAGE_NUMBER;
    fx->lifeRate = 1000.0f;
    fx->fadeStart = 600.0f;
    fx->doFade = 1;

    switch (cg_damagePlumColorStyle.integer) {
    case 3:
        Vector4Copy(cg_damagePlumWeaponColors[weapon], fx->color);
        break;
    case 2:
        if (damage >= 76) {
            fx->color[0] = 1.0f; fx->color[1] = 0.0f; fx->color[2] = 0.0f;
        } else if (damage >= 51) {
            fx->color[0] = 1.0f; fx->color[1] = 0.5f; fx->color[2] = 0.0f;
        } else if (damage >= 26) {
            fx->color[0] = 1.0f; fx->color[1] = 1.0f; fx->color[2] = 0.0f;
        } else {
            fx->color[0] = 0.25f; fx->color[1] = 0.5f; fx->color[2] = 1.0f;
        }
        fx->color[3] = 1.0f;
        break;
    default: {
        float t = damage / 100.0f;
        float gb = 1.0f - t;

        if (gb < 0.0f) {
            gb = 0.0f;
        } else if (gb > 1.0f) {
            gb = 1.0f;
        }
        fx->color[0] = 1.0f;
        fx->color[1] = fx->color[2] = gb;
        fx->color[3] = 1.0f;
        break;
    }
    }

    VectorCopy(org, fx->origin);
    fx->origin[0] += crandom() * 10.0f;
    fx->origin[1] += crandom() * 10.0f;
    fx->origin[2] += crandom() * 10.0f;

    fx->velX = crandom() * 50.0f;
    fx->velY = -120.0f - random() * 20.0f;
    fx->accY = 150.0f;

    Com_sprintf(fx->text, sizeof(fx->text), "%i", damage);
}

localEntity_t* CG_MakeExplosion(vec3_t origin, vec3_t dir, qhandle_t hModel, qhandle_t shader, int msec, qboolean isSprite) {
    float ang;
    localEntity_t* ex;
    int offset;
    vec3_t tmpVec, newOrigin;

    if (msec <= 0) {
        CG_Error("CG_MakeExplosion: msec = %i", msec);
    }

    offset = rand() & 63;

    ex = CG_AllocLocalEntity();
    if (isSprite) {
        ex->leType = LE_SPRITE_EXPLOSION;

        ex->refEntity.rotation = rand() % 360;
        VectorScale(dir, 16, tmpVec);
        VectorAdd(tmpVec, origin, newOrigin);
    } else {
        ex->leType = LE_EXPLOSION;
        VectorCopy(origin, newOrigin);

        if (!dir) {
            AxisClear(ex->refEntity.axis);
        } else {
            ang = rand() % 360;
            VectorCopy(dir, ex->refEntity.axis[0]);
            RotateAroundDirection(ex->refEntity.axis, ang);
        }
    }

    ex->startTime = cg.time - offset;
    ex->endTime = ex->startTime + msec;

    ex->refEntity.shaderTime = ex->startTime / 1000.0f;

    ex->refEntity.hModel = hModel;
    ex->refEntity.customShader = shader;

    VectorCopy(newOrigin, ex->refEntity.origin);
    VectorCopy(newOrigin, ex->refEntity.oldorigin);

    ex->color[0] = ex->color[1] = ex->color[2] = 1.0;

    return ex;
}

qboolean CG_Q3GibsEnabled(void) {
    return (qboolean)(cg_useQ3gibs.integer && cgs.media.gibSkull);
}

qboolean CG_Q3BloodEnabled(void) {
    return (qboolean)(cg_useQ3gibs.integer && cgs.media.bloodSprayShaders[0]);
}

void CG_Bleed(vec3_t origin, int entityNum) {
    localEntity_t* blood;

    if (!cg_blood.integer || !CG_Q3BloodEnabled()) {
        return;
    }

    if (!cgs.media.bloodSprayShaders[0]) {
        return;
    }

    blood = CG_SmokePuff(origin, vec3_origin,
                         32,
                         1, 1, 1, 1,
                         500,
                         cg.time,
                         0,
                         0,
                         cgs.media.bloodSprayShaders[rand() & 3]);

    blood->leType = LE_FALL_SCALE_FADE;
    blood->pos.trDelta[2] = 40;

    if (entityNum == cg.snap->ps.clientNum) {
        blood->refEntity.renderfx |= RF_THIRD_PERSON;
    }
}

static void CG_GoreHitSplash(const vec3_t origin, const vec3_t dir, int entityNum);

void CG_BloodSplatEffect(vec3_t origin, int entityNum) {
    CG_BloodSplatEffectDir(origin, NULL, entityNum);
}

/* dir: where the shot was going, so the splash sprays out of the far side;
   NULL sprays upwards. */
void CG_BloodSplatEffectDir(vec3_t origin, const vec3_t dir, int entityNum) {
    if (CG_GoreActive()) {
        CG_GoreHitSplash(origin, dir, entityNum);
    }
    CG_Bleed(origin, entityNum);
}

/* Only the gore splash, for hits that have no stock blood (rail, lightning). */
void CG_GoreSplash(const vec3_t origin, const vec3_t dir, int entityNum) {
    if (CG_GoreActive()) {
        CG_GoreHitSplash(origin, dir, entityNum);
    }
}

void CG_SpawnParticleEffect(vec3_t origin, vec3_t vel, float size, float r, float g, float b, float a,
                            float lifetime, int startTime, int flags, qhandle_t shader) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leFlags = flags;
    le->leType = LE_MOVE_SCALE_FADE;
    le->startTime = startTime;
    le->endTime = (int)(startTime + lifetime);
    le->fadeInTime = 0;
    le->lifeRate = 1.0f / (le->endTime - le->startTime);

    le->color[0] = r;
    le->color[1] = g;
    le->color[2] = b;
    le->color[3] = a;
    le->radius = size;

    le->pos.trType = TR_LINEAR;
    le->pos.trTime = startTime;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(vel, le->pos.trDelta);

    re->reType = RT_SPRITE;
    re->radius = size;
    re->rotation = (rand() & 0xffff) / 65536.0f * 360.0f;
    re->customShader = shader;
    re->shaderTime = startTime / 1000.0f;
    VectorCopy(origin, re->origin);
    re->shaderRGBA[0] = (byte)(r * 255);
    re->shaderRGBA[1] = (byte)(g * 255);
    re->shaderRGBA[2] = (byte)(b * 255);
    re->shaderRGBA[3] = 255;
}

static int CG_ElectroGibColorValue(const vmCvar_t* cvar) {
    const char* s = cvar->string;
    int value;

    if (s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) {
        return cvar->integer;
    }

    value = 0;
    for (s += 2; *s; s++) {
        if (*s >= '0' && *s <= '9') {
            value = value * 16 + (*s - '0');
        } else if (*s >= 'a' && *s <= 'f') {
            value = value * 16 + (*s - 'a' + 10);
        } else if (*s >= 'A' && *s <= 'F') {
            value = value * 16 + (*s - 'A' + 10);
        } else {
            break;
        }
    }

    return value;
}

static qhandle_t CG_ElectroGibTracerShader(qboolean highlight) {
    qhandle_t shader;

    shader = trap_R_RegisterShader(highlight ? "wc/tracerHighlight" : "wc/tracer");
    if (!shader) {
        shader = cgs.media.gibSparkShader;
    }

    return shader;
}

qhandle_t CG_ElectroGibSparkShader(vec4_t color) {
    int packed;

    if (!*cg_gibSparksColor.string) {
        color[0] = color[1] = color[2] = color[3] = 1.0f;
        return cgs.media.gibSparkShader;
    }

    packed = CG_ElectroGibColorValue(&cg_gibSparksColor);
    color[0] = ((packed >> 16) & 0xff) / 255.0f;
    color[1] = ((packed >> 8) & 0xff) / 255.0f;
    color[2] = (packed & 0xff) / 255.0f;
    color[3] = 1.0f;

    return CG_ElectroGibTracerShader(cg_gibSparksHighlight.integer ? qtrue : qfalse);
}

static int CG_ElectroGibTime(void) {
    return cg_gibTime.integer < 1 ? 1 : cg_gibTime.integer;
}

static void CG_LaunchElectroGib(vec3_t origin, vec3_t velocity) {
    localEntity_t* le;
    refEntity_t* re;
    int packed;

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_FRAGMENT;
    le->startTime = cg.time;
    le->endTime = le->startTime + CG_ElectroGibTime();

    VectorCopy(origin, re->origin);
    AxisCopy(axisDefault, re->axis);
    re->hModel = cgs.media.gibSphere;

    if (*cg_gibColor.string) {
        packed = CG_ElectroGibColorValue(&cg_gibColor);
        re->customShader = CG_ElectroGibTracerShader(qfalse);
        re->shaderRGBA[0] = (packed >> 16) & 0xff;
        re->shaderRGBA[1] = (packed >> 8) & 0xff;
        re->shaderRGBA[2] = packed & 0xff;
        re->shaderRGBA[3] = 255;
    }

    if (!cg_gibGravity.integer) {
        le->pos.trType = TR_LINEAR;
    } else {
        le->pos.trType = TR_CUSTOM_GRAVITY;
    }
    le->pos.gravity = cg_gibGravity.integer;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);
    le->pos.trTime = cg.time;

    le->bounceFactor = cg_gibBounceFactor.value;

    le->leBounceSoundType = LEBS_ELECTROGIB;
    le->leMarkType = LEMT_ELECTROGIB;
}

static void CG_LaunchElectroGibSpark(vec3_t origin, vec3_t velocity) {
    localEntity_t* le;
    qhandle_t shader;
    vec4_t color;

    shader = CG_ElectroGibSparkShader(color);

    le = CG_SmokePuff_ql(origin, vec3_origin,
                         cg_gibSparksSize.value,
                         color[0], color[1], color[2], color[3],
                         CG_ElectroGibTime(),
                         cg.time,
                         0,
                         0,
                         shader);

    le->leType = LE_MOVE_SCALE_FADE;
    le->leFlags = LEF_PUFF_DONT_SCALE_NOT_KIDDING_MAN | LEF_PUFF_DONT_SCALE;
    VectorCopy(velocity, le->pos.trDelta);

    le->refEntity.reType = RT_SPRITE;
    VectorCopy(origin, le->refEntity.origin);
    VectorCopy(origin, le->refEntity.oldorigin);
    AxisCopy(axisDefault, le->refEntity.axis);
    le->refEntity.rotation = 0;
}

static void CG_DeathEffect(vec3_t org) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    le->leFlags = 0;
    le->leType = LE_SPRITE_EXPLOSION;
    le->startTime = cg.time;
    le->endTime = cg.time + 500;
    le->lifeRate = 1.0 / (le->endTime - le->startTime);

    le->color[0] = le->color[1] = le->color[2] = le->color[3] = 1.0;

    re = &le->refEntity;

    re->reType = RT_SPRITE;
    re->rotation = 0;
    re->radius = 100;
    re->shaderTime = cg.time / 1000.0f;
    re->customShader = cgs.media.deathEffectShader;

    AxisClear(re->axis);

    VectorCopy(org, re->origin);
    re->origin[2] += 16;
}

#define GIB_VELOCITY 250
#define GIB_JUMP 250

static void CG_LaunchGib(vec3_t origin, vec3_t velocity, qhandle_t hModel) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_FRAGMENT;
    le->startTime = cg.time;
    le->endTime = le->startTime + 5000 + random() * 3000;

    VectorCopy(origin, re->origin);
    AxisCopy(axisDefault, re->axis);
    re->hModel = hModel;

    le->pos.trType = TR_GRAVITY;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);
    le->pos.trTime = cg.time;

    le->bounceFactor = 0.6f;

    le->leBounceSoundType = LEBS_BLOOD;
    le->leMarkType = LEMT_BLOOD;
}

static void CG_GibPlayerBodyParts(vec3_t playerOrigin) {
    vec3_t origin, velocity;
    qhandle_t parts[10];
    int i;

    parts[0] = (rand() & 1) ? cgs.media.gibSkull : cgs.media.gibBrain;
    parts[1] = cgs.media.gibAbdomen;
    parts[2] = cgs.media.gibArm;
    parts[3] = cgs.media.gibChest;
    parts[4] = cgs.media.gibFist;
    parts[5] = cgs.media.gibFoot;
    parts[6] = cgs.media.gibForearm;
    parts[7] = cgs.media.gibIntestine;
    parts[8] = cgs.media.gibLeg;
    parts[9] = cgs.media.gibLeg;

    for (i = 0; i < 10; i++) {
        VectorCopy(playerOrigin, origin);
        velocity[0] = crandom() * GIB_VELOCITY;
        velocity[1] = crandom() * GIB_VELOCITY;
        velocity[2] = GIB_JUMP + crandom() * GIB_VELOCITY;

        CG_LaunchGib(origin, velocity, parts[i]);
    }
}

void CG_GibPlayer(vec3_t playerOrigin, vec3_t dir) {
    vec3_t gibDir, origin, velocity;
    vec3_t aimedVelocity, looseVelocity;
    float gibVelocity, gibJump, mix;
    int count, i;

    if (CG_Q3GibsEnabled()) {
        CG_GibPlayerBodyParts(playerOrigin);
        return;
    }

    count = cg_gibCount.integer;
    if (count < 1) {
        return;
    }
    if (count > MAX_ELECTROGIBS) {
        count = MAX_ELECTROGIBS;
    }

    if (dir && (dir[0] || dir[1] || dir[2])) {
        VectorCopy(dir, gibDir);
        VectorNormalize(gibDir);
    } else {
        VectorSet(gibDir, 0, 0, 1);
    }

    CG_DeathEffect(playerOrigin);

    gibVelocity = cg_gibVelocity.value;
    gibJump = cg_gibJump.value;

    mix = cg_gibDirScale.value;
    if (mix > 1.0) {
        mix = 1.0;
    }
    if (mix < 0.0) {
        mix = 0.0;
    }

    for (i = 0; i < count; i++) {
        VectorScale(gibDir,
                    gibVelocity + crandom() * cg_gibVelocityRandomness.value,
                    aimedVelocity);

        aimedVelocity[0] += crandom() * cg_gibRandomness.value;
        aimedVelocity[1] += crandom() * cg_gibRandomness.value;
        aimedVelocity[2] += crandom() * cg_gibRandomnessZ.value + gibJump;

        looseVelocity[0] = crandom() * gibVelocity;
        looseVelocity[1] = crandom() * gibVelocity;
        looseVelocity[2] = gibJump + crandom() * gibVelocity;

        velocity[0] = aimedVelocity[0] * mix + looseVelocity[0] * (1.0 - mix);
        velocity[1] = aimedVelocity[1] * mix + looseVelocity[1] * (1.0 - mix);
        velocity[2] = aimedVelocity[2] * mix + looseVelocity[2] * (1.0 - mix);

        VectorCopy(playerOrigin, origin);
        origin[0] += crandom() * cg_gibOriginOffset.value;
        origin[1] += crandom() * cg_gibOriginOffset.value;
        origin[2] += crandom() * cg_gibOriginOffsetZ.value;

        CG_LaunchElectroGib(origin, velocity);
    }

    for (i = 0; i < count; i++) {
        VectorCopy(playerOrigin, origin);
        origin[0] += crandom() * cg_gibFloatingOriginOffset.value;
        origin[1] += crandom() * cg_gibFloatingOriginOffset.value;
        origin[2] += crandom() * cg_gibFloatingOriginOffsetZ.value;

        velocity[0] = gibDir[0] * cg_gibFloatingVelocity.value * 1.5f * mix;
        velocity[1] = gibDir[1] * cg_gibFloatingVelocity.value * 1.5f * mix;
        velocity[2] = cg_gibFloatingVelocity.value +
                      crandom() * cg_gibFloatingRandomness.value;

        CG_LaunchElectroGibSpark(origin, velocity);
    }
}

void CG_LaunchExplode(vec3_t origin, vec3_t velocity, qhandle_t hModel) {
    localEntity_t* le;
    refEntity_t* re;

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_FRAGMENT;
    le->startTime = cg.time;
    le->endTime = le->startTime + 10000 + random() * 6000;

    VectorCopy(origin, re->origin);
    AxisCopy(axisDefault, re->axis);
    re->hModel = hModel;

    le->pos.trType = TR_GRAVITY;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);
    le->pos.trTime = cg.time;

    le->bounceFactor = 0.1f;

    le->leBounceSoundType = LEBS_BRASS;
    le->leMarkType = LEMT_NONE;
}

#define EXP_VELOCITY 100
#define EXP_JUMP 150
void CG_BigExplode(vec3_t playerOrigin) {
    vec3_t origin, velocity;

    if (!cg_blood.integer || !CG_Q3BloodEnabled()) {
        return;
    }

    VectorCopy(playerOrigin, origin);
    velocity[0] = crandom() * EXP_VELOCITY;
    velocity[1] = crandom() * EXP_VELOCITY;
    velocity[2] = EXP_JUMP + crandom() * EXP_VELOCITY;
    CG_LaunchExplode(origin, velocity, cgs.media.smoke2);

    VectorCopy(playerOrigin, origin);
    velocity[0] = crandom() * EXP_VELOCITY;
    velocity[1] = crandom() * EXP_VELOCITY;
    velocity[2] = EXP_JUMP + crandom() * EXP_VELOCITY;
    CG_LaunchExplode(origin, velocity, cgs.media.smoke2);

    VectorCopy(playerOrigin, origin);
    velocity[0] = crandom() * EXP_VELOCITY * 1.5;
    velocity[1] = crandom() * EXP_VELOCITY * 1.5;
    velocity[2] = EXP_JUMP + crandom() * EXP_VELOCITY;
    CG_LaunchExplode(origin, velocity, cgs.media.smoke2);

    VectorCopy(playerOrigin, origin);
    velocity[0] = crandom() * EXP_VELOCITY * 2.0;
    velocity[1] = crandom() * EXP_VELOCITY * 2.0;
    velocity[2] = EXP_JUMP + crandom() * EXP_VELOCITY;
    CG_LaunchExplode(origin, velocity, cgs.media.smoke2);

    VectorCopy(playerOrigin, origin);
    velocity[0] = crandom() * EXP_VELOCITY * 2.5;
    velocity[1] = crandom() * EXP_VELOCITY * 2.5;
    velocity[2] = EXP_JUMP + crandom() * EXP_VELOCITY;
    CG_LaunchExplode(origin, velocity, cgs.media.smoke2);
}

/*
=============================================================================

GORE (cg_gore)

A bloodier player gib explosion: a spray of blood along the damage direction,
red mist that spreads and dissipates, droplets with gravity that leave marks
where they land, tumbling chunks (flesh, or metal with sparks for robot
models) and an eye trailing its optic nerve. Intensity depends on the cause of
death when the obituary is in the same snapshot. With the Q3 gibs available the
stock body parts are thrown as well and all of this is added on top; otherwise
(QL electro gibs) it replaces them. Metal chunks never throw flesh.

cg_gore 0 keeps the stock gibs untouched; a loaded `gibbed` .fx script still
takes priority over all of this. The models and textures are generated by
code/tools/gen_gore_assets.py.

=============================================================================
*/

#define GORE_MIST_TAU 0.35f
#define GORE_TRAIL_STEP 40
#define GORE_SPARK_STEP 30
#define GORE_FADE_TIME 1000
#define GORE_MAX_SPLASH_PER_FRAME 2

typedef struct {
    qhandle_t mist;
    qhandle_t drop;
    qhandle_t marks[2];
    qhandle_t eye;
    qhandle_t flesh[2];
    qhandle_t shard;
    qhandle_t bolt;
    qhandle_t chunks[4];  // FX-17: broken pieces of the dark corpse
    qhandle_t corpse;
} goreMedia_t;

static goreMedia_t goreMedia;

void CG_RegisterGore(void) {
    int i;

    memset(&goreMedia, 0, sizeof(goreMedia));

    goreMedia.mist = trap_R_RegisterShader("gore/mist");
    goreMedia.drop = trap_R_RegisterShader("gore/drop");
    goreMedia.marks[0] = trap_R_RegisterShader("gore/mark1");
    goreMedia.marks[1] = trap_R_RegisterShader("gore/mark2");
    goreMedia.eye = trap_R_RegisterModel("models/gore/eye.md3");
    goreMedia.flesh[0] = trap_R_RegisterModel("models/gore/flesh1.md3");
    goreMedia.flesh[1] = trap_R_RegisterModel("models/gore/flesh2.md3");
    goreMedia.shard = trap_R_RegisterModel("models/gore/shard.md3");
    goreMedia.bolt = trap_R_RegisterModel("models/gore/bolt.md3");
    for (i = 0; i < 4; i++) {
        goreMedia.chunks[i] = trap_R_RegisterModel(va("models/gore/chunk%d.md3", i + 1));
    }
    goreMedia.corpse = trap_R_RegisterShader("models/gore/corpse");
    CG_GoreStainRegister();
}

qboolean CG_GoreActive(void) {
    return (qboolean)(cg_gore.integer > 0 && cg_blood.integer && goreMedia.mist && goreMedia.drop);
}

static float CG_GoreLevelScale(void) {
    return cg_gore.integer >= 2 ? 1.0f : 0.45f;
}

/*
Sprites are not lit: darken the blood in dark places once, at spawn.
FX-25: the sprites and marks of cg_goreQuality 0 (or a renderer without
liquid gore) take the light of the place as it is, down to near black in
the dark, like the liquid stains; the liquid gore (which lights itself and
only tints its mist with this) keeps a floor. FX-27: the flying drops and
the mist of cg_goreQuality 0 no longer use it for their colour (they
multiply what is behind them); it is still what they hand on to the blood
in water.
*/
static float CG_GoreLight(const vec3_t origin) {
    vec3_t ambient, directed, dir;
    float light;

    if (!trap_R_LightForPoint((float*)origin, ambient, directed, dir)) {
        return 1.0f;
    }
    light = (ambient[0] + ambient[1] + ambient[2] + 0.5f * (directed[0] + directed[1] + directed[2])) / (3.0f * 160.0f);
    if (!CG_GoreFluidOn()) {
        return light < 0.03f ? 0.03f : light > 1.0f ? 1.0f : light;
    }
    if (light < 0.65f) {
        light = 0.65f;
    } else if (light > 1.0f) {
        light = 1.0f;
    }
    return light;
}

static void CG_GoreRandomDir(vec3_t out) {
    do {
        out[0] = crandom();
        out[1] = crandom();
        out[2] = crandom();
    } while (VectorNormalize(out) < 0.1f);
}

/* Velocity around dir: speed +-30%, spread by cone (0 = straight, 1 = wide). */
static void CG_GoreConeVelocity(const vec3_t dir, float speed, float cone, vec3_t out) {
    vec3_t r;

    CG_GoreRandomDir(r);
    VectorMA(dir, cone, r, out);
    VectorNormalize(out);
    VectorScale(out, speed * (0.7f + 0.6f * random()), out);
}

static localEntity_t* CG_GoreBlood(const vec3_t origin, const vec3_t velocity, float radius, int life,
                                   float alpha, float light, qboolean mist, qboolean mark, int startTime) {
    localEntity_t* le;
    refEntity_t* re;

    if (!mist && CG_GoreFluidOn()) {
        /* FX-17: a liquid drop; the sprite radius is the drop's look, the liquid one its size */
        CG_GoreFluidSpawn(origin, velocity, radius * 0.38f, FLUID_DROP, light, mark ? GORE_STAIN_DROP : -1, startTime);
        return NULL;
    }
    if (mist && CG_GoreFluidOn() && !CG_GoreFluidMistAllowed(origin)) {
        return NULL;  // FX-17: far, unseen or over the mist budget
    }

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_GORE_BLOOD;
    le->leFlags = mist ? LEF_GORE_MIST : 0;
    le->startTime = startTime;
    le->endTime = startTime + life;
    le->lifeRate = 1.0f / life;
    le->radius = radius;
    le->color[0] = le->color[1] = le->color[2] = light;
    le->color[3] = alpha;
    le->leMarkType = mark ? LEMT_BLOOD : LEMT_NONE;

    le->pos.trType = mist ? TR_LINEAR : TR_GRAVITY;
    le->pos.trTime = startTime;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);

    re->reType = RT_SPRITE;
    re->customShader = mist ? goreMedia.mist : goreMedia.drop;
    re->radius = radius;
    re->rotation = random() * 360.0f;
    re->shaderTime = startTime / 1000.0f;
    VectorCopy(origin, re->origin);
    VectorCopy(origin, re->oldorigin);
    AxisClear(re->axis);
    // FX-27: the sprite multiplies what is behind it (gore.shader): the
    // colour is how much it takes away, faded with it (CG_AddGoreBlood)
    re->shaderRGBA[0] = re->shaderRGBA[1] = re->shaderRGBA[2] = re->shaderRGBA[3] = (byte)(255 * alpha);

    return le;
}

static void CG_GoreMark(const vec3_t origin, const vec3_t normal, float radius, int kind);

/* A stain where liquid blood (cg_gorefluid.c) lands. */
void CG_GoreFluidMark(const vec3_t origin, const vec3_t normal, float radius, int kind) {
    CG_GoreMark(origin, normal, radius, kind);
}

/* The same with a light already known (a drop's trail: no sample a mark). */
void CG_GoreFluidMarkLit(const vec3_t origin, const vec3_t normal, float radius, int kind, float light) {
    if (goreMedia.marks[0]) {
        CG_GoreStainMark(goreMedia.marks[rand() & 1], origin, normal, radius, light, kind);
    }
}

/* kind: GORE_STAIN_DROP, _CHUNK or _POOL; how it stains, runs and drips is in cg_gorestain.c */
static void CG_GoreMark(const vec3_t origin, const vec3_t normal, float radius, int kind) {
    vec3_t point;
    float light;

    if (!goreMedia.marks[0]) {
        return;
    }
    /* marks are not lit by the lightmap: sample the light just off the surface */
    VectorMA(origin, 4.0f, normal, point);
    light = CG_GoreLight(point);
    CG_GoreStainMark(goreMedia.marks[rand() & 1], origin, normal, radius, light, kind);
}

static void CG_GoreSpark(const vec3_t origin, const vec3_t velocity, int startTime) {
    localEntity_t* le;
    vec4_t color;
    qhandle_t shader;

    shader = CG_ElectroGibSparkShader(color);
    if (!shader) {
        return;
    }
    le = CG_SmokePuff_ql(origin, vec3_origin, 2.0f + random() * 2.0f, 1.0f, 0.8f, 0.45f, 1.0f,
                         250 + (rand() & 255), startTime, 0, 0, shader);
    le->leType = LE_MOVE_SCALE_FADE;
    le->leFlags = LEF_PUFF_DONT_SCALE_NOT_KIDDING_MAN | LEF_PUFF_DONT_SCALE;
    VectorCopy(velocity, le->pos.trDelta);
    le->refEntity.reType = RT_SPRITE;
    VectorCopy(origin, le->refEntity.origin);
    VectorCopy(origin, le->refEntity.oldorigin);
    AxisCopy(axisDefault, le->refEntity.axis);
    le->refEntity.rotation = 0;
}

static void CG_GoreSparkBurst(const vec3_t origin, const vec3_t normal, int count) {
    vec3_t vel;
    int i;

    for (i = 0; i < count; i++) {
        CG_GoreConeVelocity(normal, 220.0f, 0.9f, vel);
        CG_GoreSpark(origin, vel, cg.time);
    }
}

static void CG_GoreChunk(const vec3_t origin, const vec3_t velocity, qhandle_t model, float scale,
                         int life, int flags, float light) {
    localEntity_t* le;
    refEntity_t* re;

    if (!model) {
        return;
    }

    le = CG_AllocLocalEntity();
    re = &le->refEntity;

    le->leType = LE_GORE_CHUNK;
    le->leFlags = flags;
    le->startTime = cg.time;
    le->endTime = cg.time + life;
    le->radius = scale;
    le->color[0] = light;
    le->bounceFactor = (flags & LEF_GORE_METAL) ? 0.45f : 0.3f;
    le->leMarkType = (flags & LEF_GORE_METAL) ? LEMT_NONE : LEMT_BLOOD;
    le->leBounceSoundType = (flags & LEF_GORE_METAL) ? LEBS_BRASS : LEBS_BLOOD;

    le->pos.trType = TR_GRAVITY;
    le->pos.trTime = cg.time;
    VectorCopy(origin, le->pos.trBase);
    VectorCopy(velocity, le->pos.trDelta);

    le->angles.trType = TR_LINEAR;
    le->angles.trTime = cg.time;
    le->angles.trBase[0] = random() * 360.0f;
    le->angles.trBase[1] = random() * 360.0f;
    le->angles.trBase[2] = random() * 360.0f;
    le->angles.trDelta[0] = crandom() * ((flags & LEF_GORE_EYE) ? 540.0f : 720.0f);
    le->angles.trDelta[1] = crandom() * 360.0f;
    le->angles.trDelta[2] = crandom() * ((flags & LEF_GORE_EYE) ? 540.0f : 720.0f);

    re->hModel = model;
    re->nonNormalizedAxes = qtrue;
    VectorCopy(origin, re->origin);
    VectorCopy(origin, re->oldorigin);
    AnglesToAxis(le->angles.trBase, re->axis);
    VectorScale(re->axis[0], scale, re->axis[0]);
    VectorScale(re->axis[1], scale, re->axis[1]);
    VectorScale(re->axis[2], scale, re->axis[2]);
}

void CG_AddGoreBlood(localEntity_t* le) {
    refEntity_t* re;
    float age, c, alpha;
    vec3_t newOrigin;
    trace_t trace;

    re = &le->refEntity;
    age = (cg.time - le->startTime) * 0.001f;
    if (age < 0.0f) {
        return;
    }
    c = (cg.time - le->startTime) * le->lifeRate;

    if (le->leFlags & LEF_GORE_MIST) {
        /* spreads fast, slows down, sags a little and thins out */
        float travel = GORE_MIST_TAU * (1.0f - (float)exp(-age / GORE_MIST_TAU));

        VectorMA(le->pos.trBase, travel, le->pos.trDelta, re->origin);
        re->origin[2] -= 12.0f * age * age;
        re->radius = le->radius * (1.0f + 1.6f * c);
        alpha = le->color[3] * (1.0f - c) * (1.0f - c);
        if (CG_GoreFluidOn()) {
            /* FX-17: a lit volume instead of a sprite */
            CG_GoreFluidMist(re->origin, re->radius, alpha * 0.2f * (1.0f - c), le->color[0], age,
                             le->startTime ^ (int)(le->radius * 97.0f), qfalse);
            return;
        }
    } else {
        vec3_t surface;
        int what = -1;

        BG_EvaluateTrajectory(&le->pos, cg.time, newOrigin);
        if (CG_GoreWaterOn()) {
            /* blood that reaches water dissolves in it */
            if (CG_GoreWaterEntry(re->origin, newOrigin, surface)) {
                vec3_t vel;

                BG_EvaluateTrajectoryDelta(&le->pos, cg.time, vel);
                CG_GoreWaterBurst(surface, vel, le->radius > 2.4f ? 1.0f : 0.5f, le->color[0]);
                CG_FreeLocalEntity(le);
                return;
            }
            if (CG_GoreUnderWater(re->origin)) {
                if (rand() & 1) {
                    CG_GoreWaterPuff(re->origin, le->pos.trDelta, 0.5f, le->color[0]);
                }
                CG_FreeLocalEntity(le);
                return;
            }
        }
        CG_Trace(&trace, re->origin, NULL, NULL, newOrigin, -1, CONTENTS_SOLID);
        if (trace.fraction < 1.0f && !trace.startsolid) {
            /* through the holes of a grate, but not through glass */
            what = CG_GoreSurfaceAt(trace.endpos, trace.plane.normal);
            if (what == MARKPROBE_HOLE && CG_GorePassThrough(le, &trace, re->origin, newOrigin)) {
                trace.fraction = 1.0f;
                VectorCopy(le->pos.trBase, newOrigin);
            }
        }
        if (trace.fraction < 1.0f) {
            if (le->leMarkType == LEMT_BLOOD && !trace.startsolid && what != MARKPROBE_BLENDED &&
                !(CG_PointContents(trace.endpos, 0) & CONTENTS_NODROP)) {
                CG_GoreMark(trace.endpos, trace.plane.normal, le->radius * (2.0f + 2.5f * random()), GORE_STAIN_DROP);
            }
            CG_FreeLocalEntity(le);
            return;
        }
        VectorCopy(newOrigin, re->origin);
        alpha = le->color[3] * (c < 0.7f ? 1.0f : (1.0f - c) / 0.3f);
    }

    re->shaderRGBA[3] = (byte)(255.0f * (alpha < 0.0f ? 0.0f : alpha > 1.0f ? 1.0f : alpha));
    re->shaderRGBA[0] = re->shaderRGBA[1] = re->shaderRGBA[2] = re->shaderRGBA[3];
    trap_R_AddRefEntityToScene(re);
}

static void CG_GoreChunkAxis(localEntity_t* le, const vec3_t angles, float scale) {
    refEntity_t* re = &le->refEntity;

    AnglesToAxis(angles, re->axis);
    VectorScale(re->axis[0], scale, re->axis[0]);
    VectorScale(re->axis[1], scale, re->axis[1]);
    VectorScale(re->axis[2], scale, re->axis[2]);
}

static void CG_GoreChunkTrail(localEntity_t* le) {
    int t, t2, step, age;
    vec3_t origin, vel;

    age = cg.time - le->startTime;
    if (le->leFlags & LEF_GORE_METAL) {
        if (age > 700) {
            return;
        }
        step = GORE_SPARK_STEP;
    } else {
        if (age > ((le->leFlags & LEF_GORE_EYE) ? 1500 : 1000)) {
            return;
        }
        step = (le->leFlags & LEF_GORE_EYE) ? 30 : GORE_TRAIL_STEP;
    }

    t = step * ((cg.time - cg.frametime + step) / step);
    t2 = step * (cg.time / step);
    for (; t <= t2; t += step) {
        BG_EvaluateTrajectory(&le->pos, t, origin);
        vel[0] = crandom() * 20.0f;
        vel[1] = crandom() * 20.0f;
        vel[2] = crandom() * 20.0f;
        if (le->leFlags & LEF_GORE_METAL) {
            CG_GoreSpark(origin, vel, t);
        } else {
            CG_GoreBlood(origin, vel, (le->leFlags & LEF_GORE_EYE) ? 1.4f : 2.2f, 600, 0.85f,
                         le->color[0], qfalse, qfalse, t);
        }
    }
}

/*
FX-17: a soft contact shadow under a chunk, fainter and wider with height.
None out of view. A chunk that lies still keeps its shadow: the trace and the
mark's polygons are made once (in a slot picked by the chunk's place in the
local entity pool, checked against the chunk and where it lies) and only the
fade changes the colour after that.
*/
#define GORE_SHADOW_CACHE 256  // a power of two
#define GORE_SHADOW_POLYS 8
#define GORE_SHADOW_VERTS 64

typedef struct {
    const localEntity_t* le;
    int startTime;
    vec3_t base;
    float strength;   // the shadow's colour before the fade; 0: none
    int numPolys, numVerts[GORE_SHADOW_POLYS];
    polyVert_t verts[GORE_SHADOW_VERTS];
} goreShadow_t;

static goreShadow_t goreShadows[GORE_SHADOW_CACHE];

/* The mark CG_ImpactMark makes for a shadow (orientation 0), kept in `sh`. */
static void CG_GoreShadowPolys(goreShadow_t* sh, const vec3_t origin, const vec3_t dir, float radius) {
    vec3_t axis[3], points[4], projection, markPoints[GORE_SHADOW_VERTS];
    markFragment_t frags[GORE_SHADOW_POLYS], *mf;
    float texCoordScale = 0.5f / radius;
    int i, j, n, total = 0;

    VectorNormalize2(dir, axis[0]);
    PerpendicularVector(axis[1], axis[0]);
    RotatePointAroundVector(axis[2], axis[0], axis[1], 0.0f);
    CrossProduct(axis[0], axis[2], axis[1]);
    for (i = 0; i < 3; i++) {
        points[0][i] = origin[i] - radius * axis[1][i] - radius * axis[2][i];
        points[1][i] = origin[i] + radius * axis[1][i] - radius * axis[2][i];
        points[2][i] = origin[i] + radius * axis[1][i] + radius * axis[2][i];
        points[3][i] = origin[i] - radius * axis[1][i] + radius * axis[2][i];
    }
    VectorScale(dir, -20.0f, projection);
    n = trap_CM_MarkFragments(4, (void*)points, projection, GORE_SHADOW_VERTS, markPoints[0], GORE_SHADOW_POLYS, frags);

    sh->numPolys = 0;
    for (i = 0, mf = frags; i < n; i++, mf++) {
        int count = mf->numPoints > MAX_VERTS_ON_POLY ? MAX_VERTS_ON_POLY : mf->numPoints;

        if (total + count > GORE_SHADOW_VERTS) {
            break;
        }
        for (j = 0; j < count; j++) {
            polyVert_t* v = &sh->verts[total + j];
            vec3_t delta;

            VectorCopy(markPoints[mf->firstPoint + j], v->xyz);
            VectorSubtract(v->xyz, origin, delta);
            v->st[0] = 0.5f + DotProduct(delta, axis[1]) * texCoordScale;
            v->st[1] = 0.5f + DotProduct(delta, axis[2]) * texCoordScale;
        }
        sh->numVerts[sh->numPolys++] = count;
        total += count;
    }
}

static void CG_GoreChunkShadow(const localEntity_t* le) {
    goreShadow_t* sh = NULL;
    vec3_t end, center;
    trace_t tr;
    float a;
    int i, j, total;
    qboolean still = (qboolean)(le->pos.trType == TR_STATIONARY && !(le->leFlags & LEF_GORE_ROLL));
    static goreShadow_t moving;
    byte c;

    if (!cgs.media.shadowMarkShader) {
        return;
    }
    // the shadow is within 96 units under the chunk, at most 12.2 radii wide
    VectorCopy(le->refEntity.origin, center);
    center[2] -= 48.0f;
    if (!CG_SphereInView(center, 48.0f + le->radius * 12.2f)) {
        return;
    }

    if (still) {
        // local entities are one array: neighbours get neighbouring slots
        sh = &goreShadows[((size_t)le / sizeof(*le)) & (GORE_SHADOW_CACHE - 1)];
        if (sh->le != le || sh->startTime != le->startTime || !VectorCompare(sh->base, le->pos.trBase)) {
            sh->le = NULL;
        }
    } else {
        sh = &moving;
        sh->le = NULL;
    }

    if (!sh->le) {
        sh->le = le;
        sh->startTime = le->startTime;
        VectorCopy(le->pos.trBase, sh->base);
        sh->strength = 0.0f;
        sh->numPolys = 0;
        VectorCopy(le->refEntity.origin, end);
        end[2] -= 96.0f;
        CG_Trace(&tr, le->refEntity.origin, NULL, NULL, end, -1, CONTENTS_SOLID);
        if (tr.fraction < 1.0f && !tr.startsolid && tr.plane.normal[2] >= 0.5f) {
            sh->strength = 0.55f * (float)pow(1.0f - tr.fraction, 1.5f);
            if (sh->strength >= 0.02f) {
                CG_GoreShadowPolys(sh, tr.endpos, tr.plane.normal, le->radius * (4.5f + tr.fraction * 96.0f * 0.08f));
            }
        }
    }

    a = sh->strength;
    if (le->endTime - cg.time < GORE_FADE_TIME) {
        a *= (float)(le->endTime - cg.time) / GORE_FADE_TIME;
    }
    if (a < 0.02f) {
        return;
    }
    c = (byte)(a * 255);
    for (i = total = 0; i < sh->numPolys; total += sh->numVerts[i++]) {
        for (j = 0; j < sh->numVerts[i]; j++) {
            polyVert_t* v = &sh->verts[total + j];

            v->modulate[0] = v->modulate[1] = v->modulate[2] = c;
            v->modulate[3] = 255;
        }
        trap_R_AddPolyToScene(cgs.media.shadowMarkShader, sh->numVerts[i], &sh->verts[total]);
    }
}

/*
FX-17: a chunk that landed with speed rolls (and slides) on, slowing down,
leaving a smear of blood; past an edge it falls again.
*/
static void CG_GoreChunkRoll(localEntity_t* le) {
    refEntity_t* re = &le->refEntity;
    vec3_t vel, newOrigin, mins, maxs, a, b;
    trace_t tr;
    float dt, speed, box = 1.5f * le->radius, travel;

    dt = cg.frametime * 0.001f;
    VectorCopy(le->pos.trDelta, vel);
    vel[2] = 0.0f;
    speed = VectorNormalize(vel);
    speed -= (le->leFlags & LEF_GORE_METAL ? 260.0f : 160.0f) * dt;
    if (speed < 10.0f) {
        le->leFlags &= ~LEF_GORE_ROLL;
        le->pos.trType = TR_STATIONARY;
        le->angles.trType = TR_STATIONARY;
        VectorCopy(re->origin, le->pos.trBase);
        if (le->endTime - cg.time > 4000 + (rand() & 1023) && !(le->leFlags & LEF_GORE_EYE)) {
            le->endTime = cg.time + 4000 + (rand() & 1023);
        }
        CG_GoreChunkAxis(le, le->angles.trBase, le->radius);
        trap_R_AddRefEntityToScene(re);
        return;
    }
    VectorScale(vel, speed, vel);
    VectorMA(re->origin, dt, vel, newOrigin);

    VectorSet(mins, -box, -box, -box * 0.5f);
    VectorSet(maxs, box, box, box);
    CG_Trace(&tr, re->origin, mins, maxs, newOrigin, -1, CONTENTS_SOLID);
    if (tr.fraction < 1.0f && !tr.startsolid) {
        float d = DotProduct(vel, tr.plane.normal);

        VectorMA(vel, -2.0f * d, tr.plane.normal, vel);
        VectorScale(vel, 0.5f, vel);
        vel[2] = 0.0f;
        VectorCopy(tr.endpos, newOrigin);
    }

    // keep to the floor; past an edge it falls
    VectorCopy(newOrigin, a);
    a[2] += 4.0f;
    VectorCopy(newOrigin, b);
    b[2] -= 12.0f;
    CG_Trace(&tr, a, NULL, NULL, b, -1, CONTENTS_SOLID);
    if (tr.fraction == 1.0f || tr.startsolid) {
        le->leFlags &= ~LEF_GORE_ROLL;
        le->pos.trType = TR_GRAVITY;
        VectorCopy(newOrigin, le->pos.trBase);
        VectorCopy(vel, le->pos.trDelta);
        le->pos.trTime = cg.time;
        le->angles.trType = TR_LINEAR;
        le->angles.trTime = cg.time;
    } else {
        newOrigin[2] = tr.endpos[2] + 0.4f * box;
        // it rolls: pitch about the axis across the way it goes
        le->angles.trBase[YAW] = RAD2DEG((float)atan2(vel[1], vel[0]));
        le->angles.trBase[PITCH] = AngleNormalize360(le->angles.trBase[PITCH] + RAD2DEG(speed * dt / MAX(box, 1.0f)));
        travel = le->lightColor[2] + speed * dt;
        if (travel > 10.0f) {
            travel = 0.0f;
            if (le->leBounceSoundType != LEBS_BRASS && cg.time - le->startTime < 2500 && random() < 0.6f) {
                CG_GoreMark(tr.endpos, tr.plane.normal, 2.0f + 2.0f * random() * le->radius, GORE_STAIN_DROP);
            }
        }
        le->lightColor[2] = travel;
        VectorCopy(newOrigin, le->pos.trBase);
        VectorCopy(vel, le->pos.trDelta);
        le->pos.trTime = cg.time;
    }
    VectorCopy(newOrigin, re->origin);
    CG_GoreChunkAxis(le, le->angles.trBase, le->radius);
    trap_R_AddRefEntityToScene(re);
}

void CG_AddGoreChunk(localEntity_t* le) {
    refEntity_t* re;
    vec3_t newOrigin, angles, velocity, mins, maxs;
    trace_t trace;
    float scale, dot, box;
    int remaining;
    qboolean fluid = CG_GoreFluidOn();

    re = &le->refEntity;
    scale = le->radius;
    remaining = le->endTime - cg.time;

    if (fluid) {
        CG_GoreChunkShadow(le);
        if (le->leFlags & LEF_GORE_ROLL) {
            CG_GoreChunkRoll(le);
            return;
        }
        // under water: it sinks slowly, its spin dies down
        if (le->pos.trType != TR_STATIONARY && !(le->leFlags & LEF_GORE_METAL) && CG_GoreUnderWater(re->origin)) {
            float dt = cg.frametime * 0.001f;

            BG_EvaluateTrajectoryDelta(&le->pos, cg.time - cg.frametime, velocity);
            if (!(le->leFlags & LEF_GORE_WATER)) {
                le->leFlags |= LEF_GORE_WATER;
                VectorScale(velocity, 0.3f, velocity);
            }
            VectorScale(velocity, (float)exp(-2.5f * dt), velocity);
            velocity[2] -= 140.0f * dt;
            if (velocity[2] < -40.0f) {
                velocity[2] = -40.0f;
            }
            le->pos.trType = TR_LINEAR;
            VectorCopy(re->origin, le->pos.trBase);
            VectorCopy(velocity, le->pos.trDelta);
            le->pos.trTime = cg.time - cg.frametime;
            BG_EvaluateTrajectory(&le->angles, cg.time - cg.frametime, le->angles.trBase);
            VectorScale(le->angles.trDelta, (float)exp(-2.0f * dt), le->angles.trDelta);
            le->angles.trTime = cg.time - cg.frametime;
        } else if (le->leFlags & LEF_GORE_WATER) {
            le->leFlags &= ~LEF_GORE_WATER;
            if (le->pos.trType == TR_LINEAR) {
                BG_EvaluateTrajectory(&le->pos, cg.time - cg.frametime, le->pos.trBase);
                le->pos.trType = TR_GRAVITY;
                le->pos.trTime = cg.time - cg.frametime;
            }
        }
    }

    if (le->pos.trType == TR_STATIONARY) {
        float f = 1.0f;

        if (remaining < GORE_FADE_TIME) {
            /* shrink and sink into the floor instead of popping out */
            f = (float)remaining / GORE_FADE_TIME;
            VectorCopy(le->pos.trBase, re->origin);
            re->origin[2] -= 3.0f * (1.0f - f);
        }
        CG_GoreChunkAxis(le, le->angles.trBase, scale * f);
        trap_R_AddRefEntityToScene(re);
        return;
    }

    BG_EvaluateTrajectory(&le->pos, cg.time, newOrigin);
    if (CG_GoreWaterOn() && !(le->leFlags & LEF_GORE_METAL)) {
        /* lightColor: [0] when it went into the water, [1] its last cloud */
        vec3_t surface;

        if (CG_GoreWaterEntry(re->origin, newOrigin, surface)) {
            BG_EvaluateTrajectoryDelta(&le->pos, cg.time, velocity);
            CG_GoreWaterBurst(surface, velocity, (le->leFlags & LEF_GORE_EYE) ? 2.0f : 4.0f, le->color[0]);
            le->lightColor[0] = le->lightColor[1] = (float)cg.time;
        } else if (le->lightColor[0] > 0.0f && cg.time - (int)le->lightColor[0] < 3000 &&
                   cg.time - (int)le->lightColor[1] >= 200 && CG_GoreUnderWater(newOrigin)) {
            BG_EvaluateTrajectoryDelta(&le->pos, cg.time, velocity);
            CG_GoreWaterPuff(newOrigin, velocity, 1.5f, le->color[0]);
            le->lightColor[1] = (float)cg.time;
        }
    }
    box = 1.5f * scale;
    VectorSet(mins, -box, -box, -box);
    VectorSet(maxs, box, box, box);
    CG_Trace(&trace, re->origin, mins, maxs, newOrigin, -1, CONTENTS_SOLID);

    BG_EvaluateTrajectory(&le->angles, cg.time, angles);

    if (trace.fraction == 1.0f) {
        VectorCopy(newOrigin, re->origin);
        CG_GoreChunkAxis(le, angles, scale);
        trap_R_AddRefEntityToScene(re);
        CG_GoreChunkTrail(le);
        return;
    }

    if (trace.startsolid || (CG_PointContents(trace.endpos, 0) & CONTENTS_NODROP)) {
        CG_FreeLocalEntity(le);
        return;
    }

    if (le->leMarkType == LEMT_BLOOD) {
        CG_GoreMark(trace.endpos, trace.plane.normal, (le->leFlags & LEF_GORE_EYE) ? 6.0f : 10.0f + random() * 10.0f,
                    GORE_STAIN_CHUNK);
        /* a second, smaller smear on the next bounce */
        le->leMarkType = (le->leBounceSoundType == LEBS_BLOOD) ? LEMT_BURN : LEMT_NONE;
    } else if (le->leMarkType == LEMT_BURN) {
        CG_GoreMark(trace.endpos, trace.plane.normal, 5.0f + random() * 5.0f, GORE_STAIN_DROP);
        le->leMarkType = LEMT_NONE;
    }

    if (le->leFlags & LEF_GORE_METAL) {
        CG_GoreSparkBurst(trace.endpos, trace.plane.normal, 5);
    }

    if (le->leBounceSoundType == LEBS_BLOOD && cgs.media.gibBounce1Sound && (rand() & 1)) {
        int r = rand() % 3;
        trap_S_StartSound(trace.endpos, ENTITYNUM_WORLD, CHAN_AUTO,
                          r == 0 ? cgs.media.gibBounce1Sound : (r == 1 ? cgs.media.gibBounce2Sound : cgs.media.gibBounce3Sound));
        le->leBounceSoundType = LEBS_NONE;
    } else if (le->leBounceSoundType == LEBS_BRASS && cgs.media.sfx_ric1) {
        trap_S_StartSound(trace.endpos, ENTITYNUM_WORLD, CHAN_AUTO, cgs.media.sfx_ric1);
        le->leBounceSoundType = LEBS_NONE;
    }

    /* reflect, lose energy, and slow the spin */
    BG_EvaluateTrajectoryDelta(&le->pos, cg.time - cg.frametime + (int)(cg.frametime * trace.fraction), velocity);
    dot = DotProduct(velocity, trace.plane.normal);
    VectorMA(velocity, -2.0f * dot, trace.plane.normal, le->pos.trDelta);
    VectorScale(le->pos.trDelta, le->bounceFactor, le->pos.trDelta);
    VectorCopy(trace.endpos, le->pos.trBase);
    le->pos.trTime = cg.time;
    VectorCopy(trace.endpos, re->origin);

    VectorCopy(angles, le->angles.trBase);
    VectorScale(le->angles.trDelta, 0.5f, le->angles.trDelta);
    le->angles.trTime = cg.time;

    if (fluid && !trace.allsolid && trace.plane.normal[2] > 0.5f && le->pos.trDelta[2] < 60.0f &&
        le->pos.trDelta[0] * le->pos.trDelta[0] + le->pos.trDelta[1] * le->pos.trDelta[1] > 45.0f * 45.0f) {
        /* FX-17: still fast along the floor: it rolls on */
        le->leFlags |= LEF_GORE_ROLL;
        le->pos.trDelta[2] = 0.0f;
        le->lightColor[2] = 0.0f;
        VectorCopy(angles, le->angles.trBase);
    } else if (trace.allsolid || (trace.plane.normal[2] > 0.5f && le->pos.trDelta[2] < 60.0f)) {
        le->pos.trType = TR_STATIONARY;
        le->angles.trType = TR_STATIONARY;
        /* lie flat-ish: keep the yaw, drop most of the tilt */
        if (!(le->leFlags & LEF_GORE_EYE)) {
            le->angles.trBase[0] *= 0.25f;
            le->angles.trBase[2] *= 0.25f;
        }
        if (remaining > 4000 + (rand() & 1023) && !(le->leFlags & LEF_GORE_EYE)) {
            le->endTime = cg.time + 4000 + (rand() & 1023);
        }
    }

    CG_GoreChunkAxis(le, le->angles.trBase, scale);
    trap_R_AddRefEntityToScene(re);
}

typedef enum {
    GORE_CAUSE_UNKNOWN,
    GORE_CAUSE_DIRECT,
    GORE_CAUSE_SPLASH,
    GORE_CAUSE_RAIL
} goreCause_t;

/* The obituary of a gibbed player arrives as a temp entity in the same snapshot. */
static goreCause_t CG_GoreCause(int clientNum) {
    int i;

    if (!cg.snap || clientNum < 0 || clientNum >= MAX_CLIENTS) {
        return GORE_CAUSE_UNKNOWN;
    }
    for (i = 0; i < cg.snap->numEntities; i++) {
        const entityState_t* es = &cg.snap->entities[i];

        if (es->eType != ET_EVENTS + EV_OBITUARY || es->otherEntityNum != clientNum) {
            continue;
        }
        switch (es->eventParm) {
            case MOD_ROCKET:
            case MOD_GRENADE:
            case MOD_BFG:
            case MOD_PLASMA:
            case MOD_KAMIKAZE:
            case MOD_TELEFRAG:
            case MOD_CRUSH:
            case MOD_PROXIMITY_MINE:
                return GORE_CAUSE_DIRECT;
            case MOD_ROCKET_SPLASH:
            case MOD_GRENADE_SPLASH:
            case MOD_BFG_SPLASH:
            case MOD_PLASMA_SPLASH:
                return GORE_CAUSE_SPLASH;
            case MOD_RAILGUN:
            case MOD_RAILGUN_HEADSHOT:
                return GORE_CAUSE_RAIL;
            default:
                return GORE_CAUSE_UNKNOWN;
        }
    }
    return GORE_CAUSE_UNKNOWN;
}

static qboolean CG_GoreIsRobot(int clientNum) {
    static const char* robots[] = { "keel", "orbb", "tankjr", "visor" };
    const char* model;
    int i;

    if (cg_goreMetal.integer == 1) {
        return qtrue;
    }
    if (cg_goreMetal.integer != 2 || clientNum < 0 || clientNum >= MAX_CLIENTS) {
        return qfalse;
    }
    model = cgs.clientinfo[clientNum].modelName;
    for (i = 0; i < (int)ARRAY_LEN(robots); i++) {
        if (!Q_stricmp(model, robots[i])) {
            return qtrue;
        }
    }
    return qfalse;
}

/*
FX-17: the liquid part of a gib. Streams: a few jets along the blast, each a
spurt of drops over some 150-250 ms, fast first and weaker after, so the
renderer sees a continuous stream that stretches, thins and breaks into
drops. Lumps: gooey blobs thrown like the chunks. A few more under the body
(floor: the end point of the trace down) to fill the pool.
*/
static void CG_GoreFluidBurst(const vec3_t origin, const vec3_t gibDir, float k, float level, float cone, float speed,
                              float light, qboolean metal, const vec3_t floor) {
    qboolean hq = (qboolean)(cg_goreQuality.integer >= 2);
    vec3_t jet, vel, p;
    int jets, drops, i, j, n;
    float js, r;

    jets = (int)((hq ? 5 : 3) * k * level * (metal ? 0.4f : 1.0f) + 1.0f);
    for (j = 0; j < jets; j++) {
        CG_GoreConeVelocity(gibDir, 1.0f, cone + 0.25f, jet);
        VectorNormalize(jet);
        js = speed * (0.75f + 0.5f * random());
        drops = hq ? 18 + (rand() & 7) : 10 + (rand() & 3);
        for (i = 0; i < drops; i++) {
            float f = (float)i / drops;
            int t = (int)(i * (hq ? 11.0f : 16.0f) * (0.8f + 0.4f * random()));

            VectorScale(jet, js * (1.0f - 0.55f * f), vel);
            vel[0] += crandom() * 18.0f;
            vel[1] += crandom() * 18.0f;
            vel[2] += crandom() * 18.0f + 60.0f * f;
            VectorMA(origin, 4.0f, jet, p);
            r = (hq ? 0.95f : 1.15f) + (1.0f - f) * 0.7f + random() * 0.4f;
            CG_GoreFluidSpawn(p, vel, r, FLUID_DROP, light, (i % 3) == 0 ? GORE_STAIN_DROP : -1, cg.time + t);
        }
    }

    if (metal) {
        return;
    }
    n = (int)((hq ? 4 : 2) * k * level + 1.0f);
    for (i = 0; i < n; i++) {
        CG_GoreConeVelocity(gibDir, speed * 0.85f, cone + 0.4f, vel);
        vel[2] += 140.0f;
        CG_GoreFluidSpawn(origin, vel, 2.8f + 2.4f * random() * k, FLUID_LUMP, light, GORE_STAIN_CHUNK, cg.time);
    }
    if (floor) {
        n = hq ? 4 : 2;
        for (i = 0; i < n; i++) {
            VectorCopy(floor, p);
            p[0] += crandom() * 10.0f;
            p[1] += crandom() * 10.0f;
            p[2] += 6.0f + 6.0f * random();
            VectorSet(vel, crandom() * 40.0f, crandom() * 40.0f, -60.0f);
            CG_GoreFluidSpawn(p, vel, 3.0f + 2.0f * random(), FLUID_LUMP, light, -1, cg.time + (rand() & 127));
        }
    }
}

static void CG_GoreExplodeParts(const vec3_t bodyOrigin, const vec3_t dir, goreCause_t cause, qboolean metal,
                                float death);

/* cg_goreStats counts the CPU time of a burst too. */
static void CG_GoreExplode(const vec3_t bodyOrigin, const vec3_t dir, goreCause_t cause, qboolean metal) {
    double t0 = cg_goreStats.integer ? CG_GoreMicroseconds() : 0.0;

    CG_GoreExplodeParts(bodyOrigin, dir, cause, metal, 0.0f);
    if (cg_goreStats.integer) {
        CG_GoreStatsBurst(CG_GoreMicroseconds() - t0);
    }
}

/* death > 0: a body that is not gibbed bleeds out (cg_goreDeath): that much
   of a gib's blood, no chunks */
static void CG_GoreExplodeParts(const vec3_t bodyOrigin, const vec3_t dir, goreCause_t cause, qboolean metal,
                                float death) {
    vec3_t origin, gibDir, vel, end;
    float k, cone, speed, light, level;
    qhandle_t parts[10];
    int numParts, i, n;
    trace_t trace;
    qboolean fluid;

    level = CG_GoreLevelScale();
    fluid = CG_GoreFluidOn();

    switch (cause) {
        case GORE_CAUSE_DIRECT: k = 1.0f; cone = 0.65f; speed = 420.0f; break;
        case GORE_CAUSE_SPLASH: k = 0.75f; cone = 0.9f; speed = 340.0f; break;
        case GORE_CAUSE_RAIL: k = 0.55f; cone = 0.3f; speed = 520.0f; break;
        default: k = 0.7f; cone = 0.8f; speed = 360.0f; break;
    }
    if (death > 0.0f) {
        k *= death;
        speed *= 0.7f;
    }

    VectorCopy(bodyOrigin, origin);
    origin[2] += 8.0f;
    VectorCopy(dir, gibDir);
    if (VectorNormalize(gibDir) < 0.1f) {
        VectorSet(gibDir, 0, 0, 1);
    }
    light = CG_GoreLight(origin);

    /* pool of blood right under the body */
    VectorCopy(origin, end);
    end[2] -= 96.0f;
    CG_Trace(&trace, origin, NULL, NULL, end, -1, CONTENTS_SOLID);
    if (trace.fraction < 1.0f && !trace.startsolid) {
        CG_GoreMark(trace.endpos, trace.plane.normal, (20.0f + 16.0f * k) * (0.6f + 0.4f * level), GORE_STAIN_POOL);
    }

    /* blown up under water: a big cloud of blood */
    if (CG_GoreUnderWater(origin)) {
        for (i = 0; i < 6; i++) {
            CG_GoreConeVelocity(gibDir, 60.0f, 1.2f, vel);
            CG_GoreWaterPuff(origin, vel, 3.0f * k * (0.6f + 0.4f * level), light);
        }
    }

    /* fast spray along the damage direction */
    n = (int)(40 * k * level * (metal ? 0.4f : 1.0f) * (fluid && cg_goreQuality.integer >= 2 ? 1.6f : 1.0f));
    for (i = 0; i < n; i++) {
        CG_GoreConeVelocity(gibDir, speed * 1.4f, cone * 0.6f, vel);
        CG_GoreBlood(origin, vel, 3.0f + random() * 3.0f, 500 + (rand() & 255), 0.9f, light, qfalse,
                     (qboolean)((rand() & 3) == 0), cg.time);
    }

    /* mist */
    n = (int)(14 * k * level + 2);
    for (i = 0; i < n; i++) {
        CG_GoreConeVelocity(gibDir, speed * 0.5f, cone + 0.4f, vel);
        CG_GoreBlood(origin, vel, 18.0f + random() * 16.0f * k, 1000 + (rand() & 511), 0.7f, light, qtrue, qfalse,
                     cg.time);
    }

    /* heavy droplets that rain down and stain */
    n = (int)(26 * k * level * (metal ? 0.4f : 1.0f));
    for (i = 0; i < n; i++) {
        CG_GoreConeVelocity(gibDir, speed * 0.8f, cone + 0.5f, vel);
        vel[2] += 120.0f;
        CG_GoreBlood(origin, vel, 2.5f + random() * 2.5f, 1600 + (rand() & 1023), 1.0f, light, qfalse,
                     (qboolean)(random() < 0.6f), cg.time);
    }

    /* FX-17 liquid: spurting streams and gooey lumps */
    if (fluid) {
        CG_GoreFluidBurst(origin, gibDir, k, level, cone, speed, light, metal, trace.fraction < 1.0f && !trace.startsolid ? trace.endpos : NULL);
    }

    if (death > 0.0f) {
        return;
    }

    /* chunks */
    numParts = 0;
    if (metal) {
        n = (int)(10 * level * (0.5f + 0.5f * k) + 0.5f);
        for (i = 0; i < n; i++) {
            parts[numParts++] = (i & 1) ? goreMedia.bolt : goreMedia.shard;
        }
        CG_GoreSparkBurst(origin, gibDir, (int)(30 * k * level) + 4);
    } else {
        /* the stock body parts (and their blood trails) when the gore pack is there */
        if (CG_Q3GibsEnabled()) {
            vec3_t stockOrigin, stockDir;

            VectorCopy(bodyOrigin, stockOrigin);
            VectorCopy(dir, stockDir);
            CG_GibPlayer(stockOrigin, stockDir);
        }
        n = (int)((level >= 1.0f ? 6 : 3) * (0.5f + 0.5f * k) + 0.5f);
        for (i = 0; i < n && numParts < (int)ARRAY_LEN(parts); i++) {
            /* FX-17: broken pieces of the dark corpse instead of pink flesh */
            parts[numParts++] = (fluid && goreMedia.chunks[i & 3]) ? goreMedia.chunks[(i + rand()) & 3] : goreMedia.flesh[i & 1];
        }
    }
    for (i = 0; i < numParts; i++) {
        CG_GoreConeVelocity(gibDir, speed, cone + 0.35f, vel);
        vel[2] += 150.0f;
        CG_GoreChunk(origin, vel, parts[i], 0.9f + random() * 0.5f,
                     6000 + (rand() & 2047), metal ? LEF_GORE_METAL : 0, light);
    }

    /* the eye with its nerve: always at full gore, sometimes at subtle */
    if (goreMedia.eye && !metal && (level >= 1.0f || random() < 0.4f)) {
        CG_GoreConeVelocity(gibDir, speed * 0.9f, cone, vel);
        vel[2] += 220.0f;
        CG_GoreChunk(origin, vel, goreMedia.eye, 1.25f, 8000 + (rand() & 2047), LEF_GORE_EYE, light);
    }
}

/* A falling drop that stains where it lands (blood dripping from a ceiling). */
void CG_GoreDrop(const vec3_t origin, const vec3_t velocity, float radius, float light, int startTime) {
    CG_GoreBlood(origin, velocity, radius, 1600, 1.0f, light, qfalse, qtrue, startTime);
}

qboolean CG_GoreGibPlayer(centity_t* cent, const vec3_t dir) {
    int clientNum;

    if (!CG_GoreActive()) {
        return qfalse;
    }
    clientNum = cent->currentState.clientNum;
    CG_GoreExplode(cent->lerpOrigin, dir, CG_GoreCause(clientNum), CG_GoreIsRobot(clientNum));
    return qtrue;
}

/*
cg_goreDeath <amount>: a player killed without being gibbed (EV_DEATH1-3)
bleeds out too: the spray, mist, staining drops, streams and pool of a gib,
`amount` of its blood (0.6 looks right; 1 is as much as a gib), thrown along
the blow (the body's knockback) a little slower, and no chunks. Most Quake
Live kills do not gib, so with this off (0, the default) a demo shows little
more than the hit splashes.
*/
void CG_GoreDeathBleed(centity_t* cent) {
    vec3_t dir;
    float amount = cg_goreDeath.value;
    int clientNum = cent->currentState.clientNum;

    if (amount <= 0.0f || !CG_GoreActive() || clientNum < 0 || clientNum >= MAX_CLIENTS) {
        return;
    }
    if (amount > 1.5f) {
        amount = 1.5f;
    }
    if (CG_GoreIsRobot(clientNum)) {
        return;
    }
    // the knockback of the killing blow, lifted a little; straight up when still
    VectorCopy(cent->currentState.pos.trDelta, dir);
    if (VectorNormalize(dir) < 60.0f) {
        VectorSet(dir, 0, 0, 1);
    } else {
        dir[2] += 0.5f;
    }
    CG_GoreExplodeParts(cent->lerpOrigin, dir, CG_GoreCause(clientNum), qfalse, amount);
}

/*
cg_goreForceGib (demo playback only): 1 gibs every kill made by the demo
player, 2 every death. Most Quake Live kills do not gib (the server gibs
only a body under -40 health), so the death event (EV_DEATH1-3) gets the gib
burst at the body, thrown along the blow, and the body is hidden until the
player respawns: the client entity while it is dead, and the body queue copy
left where it lay. A death that the demo gibs itself never sends EV_DEATHx,
and an EV_GIB_PLAYER for a body already blown apart here is skipped, so
nothing bursts twice.
*/
#define FORCEGIB_TRAIL 4 /* where the last few forced corpses lay */

typedef struct {
    qboolean dead;                   /* the client entity is a hidden corpse */
    int numSpots;
    vec3_t spots[FORCEGIB_TRAIL];    /* newest last; the live one follows the corpse */
} forceGib_t;

static forceGib_t forceGib[MAX_CLIENTS];

void CG_GoreForceGibReset(void) {
    memset(forceGib, 0, sizeof(forceGib));
}

static qboolean CG_GoreForceGibOn(void) {
    return cg.demoPlayback && cg_goreForceGib.integer > 0;
}

/* The killer of `clientNum` from the obituary in this snapshot, or -1. */
static int CG_GoreKiller(int clientNum) {
    int i;

    for (i = 0; cg.snap && i < cg.snap->numEntities; i++) {
        const entityState_t* es = &cg.snap->entities[i];

        if (es->eType == ET_EVENTS + EV_OBITUARY && es->otherEntityNum == clientNum) {
            return es->otherEntityNum2;
        }
    }
    return -1;
}

/*
At a death event: gib the body when cg_goreForceGib wants it (and burst is
set: a death a seek ran past only hides the body). Returns whether it did.
*/
qboolean CG_GoreForceGib(centity_t* cent, qboolean burst) {
    int clientNum = cent->currentState.number;
    forceGib_t* fg;
    vec3_t dir;
    int killer;

    if (!CG_GoreForceGibOn() || clientNum < 0 || clientNum >= MAX_CLIENTS || !cg.snap) {
        return qfalse;
    }
    fg = &forceGib[clientNum];
    killer = CG_GoreKiller(clientNum);
    if (cg_goreForceGib.integer == 1 && (killer != cg.snap->ps.clientNum || killer == clientNum)) {
        fg->dead = qfalse;
        return qfalse;
    }

    if (fg->numSpots == FORCEGIB_TRAIL) {
        memmove(fg->spots[0], fg->spots[1], sizeof(fg->spots[0]) * (FORCEGIB_TRAIL - 1));
        fg->numSpots--;
    }
    VectorCopy(cent->lerpOrigin, fg->spots[fg->numSpots]);
    fg->numSpots++;
    fg->dead = qtrue;
    if (!burst) {
        return qtrue;
    }

    /* the knockback of the killing blow; else away from the killer; else up */
    VectorCopy(cent->currentState.pos.trDelta, dir);
    if (VectorNormalize(dir) < 60.0f) {
        if (killer >= 0 && killer < MAX_CLIENTS && killer != clientNum && cg_entities[killer].currentValid) {
            VectorSubtract(cent->lerpOrigin, cg_entities[killer].lerpOrigin, dir);
            dir[2] = 0.0f;
            VectorNormalize(dir);
        } else {
            VectorClear(dir);
        }
    }
    dir[2] += 0.6f;
    CG_GibBurst(cent, dir);
    return qtrue;
}

/* Whether this player body was blown apart by cg_goreForceGib (draw nothing). */
qboolean CG_GoreForceGibbed(const centity_t* cent) {
    const entityState_t* es = &cent->currentState;
    forceGib_t* fg;
    int i;

    if (!CG_GoreForceGibOn() || es->clientNum < 0 || es->clientNum >= MAX_CLIENTS) {
        return qfalse;
    }
    fg = &forceGib[es->clientNum];
    if (!fg->numSpots) {
        return qfalse;
    }
    if (es->number == es->clientNum) {
        /* the client entity: hidden until it is seen alive again */
        if (!(es->eFlags & EF_DEAD)) {
            fg->dead = qfalse;
            return qfalse;
        }
        if (!fg->dead) {
            return qfalse;
        }
        VectorCopy(cent->lerpOrigin, fg->spots[fg->numSpots - 1]);
        return qtrue;
    }
    /* a body queue copy: where one of the forced corpses came to rest */
    if (!(es->eFlags & EF_DEAD)) {
        return qfalse;
    }
    for (i = 0; i < fg->numSpots; i++) {
        if (Distance(cent->lerpOrigin, fg->spots[i]) < 64.0f) {
            return qtrue;
        }
    }
    return qfalse;
}

/*
goretest [cause] [count] [metal] [distance]

Cheat/demo tool: gib `count` bodies `distance` (200) units in front of the view, pushed
away from it. cause: 0 unknown, 1 direct rocket, 2 splash, 3 rail. With
cg_gore 0 it shows the stock gibs instead, for before/after comparisons.
*/
void CG_GoreTest_f(void) {
    vec3_t forward, right, origin, end, dir;
    trace_t trace;
    int cause, count, i;
    float dist;
    qboolean metal;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("goretest needs a demo or sv_cheats 1\n");
        return;
    }

    cause = trap_Argc() > 1 ? atoi(CG_Argv(1)) : GORE_CAUSE_DIRECT;
    count = trap_Argc() > 2 ? atoi(CG_Argv(2)) : 1;
    metal = (qboolean)(trap_Argc() > 3 && atoi(CG_Argv(3)));
    dist = trap_Argc() > 4 ? atof(CG_Argv(4)) : 200.0f;
    if (dist < 48.0f) {
        dist = 48.0f;
    }
    if (cause < GORE_CAUSE_UNKNOWN || cause > GORE_CAUSE_RAIL) {
        cause = GORE_CAUSE_DIRECT;
    }
    if (count < 1) {
        count = 1;
    } else if (count > 32) {
        count = 32;
    }

    AngleVectors(cg.refdefViewAngles, forward, right, NULL);
    forward[2] = 0.0f;
    if (VectorNormalize(forward) < 0.1f) {
        VectorSet(forward, 1, 0, 0);
    }
    VectorMA(cg.refdef.vieworg, dist, forward, end);
    CG_Trace(&trace, cg.refdef.vieworg, NULL, NULL, end, -1, CONTENTS_SOLID);
    VectorMA(trace.endpos, -24.0f * (1.0f - trace.fraction), forward, origin);
    VectorCopy(origin, end);
    end[2] -= 512.0f;
    CG_Trace(&trace, origin, NULL, NULL, end, -1, CONTENTS_SOLID);
    VectorCopy(trace.endpos, origin);
    origin[2] += 24.0f;

    VectorCopy(forward, dir);
    dir[2] += 0.6f;

    for (i = 0; i < count; i++) {
        vec3_t o;

        VectorMA(origin, (i - (count - 1) * 0.5f) * 40.0f, right, o);
        if (CG_GoreActive()) {
            if (cgs.media.gibSound) {
                trap_S_StartSound(o, ENTITYNUM_WORLD, CHAN_AUTO, cgs.media.gibSound);
            }
            CG_GoreExplode(o, dir, (goreCause_t)cause, metal);
        } else {
            trap_S_StartSound(o, ENTITYNUM_WORLD, CHAN_AUTO,
                              CG_Q3GibsEnabled() ? cgs.media.gibSound : cgs.media.electroGibSound[0]);
            CG_GibPlayer(o, dir);
        }
    }
}

/*
gorespray [drops] [chunks] [speed] [spread]

Cheat/demo tool for FX-16: throw blood straight from the view (16 drops, no
chunks, 600 u/s, spread 0.08), to see how it stains what is in front:
grates, glass, walls, water.
*/
void CG_GoreSpray_f(void) {
    vec3_t forward, origin, vel;
    int drops, chunks, i;
    float speed, spread, light;

    if (!cg.demoPlayback && !cgs.svCheats) {
        CG_Printf("gorespray needs a demo or sv_cheats 1\n");
        return;
    }
    if (!CG_GoreActive()) {
        CG_Printf("gorespray needs cg_gore 1 or 2\n");
        return;
    }
    drops = trap_Argc() > 1 ? atoi(CG_Argv(1)) : 16;
    chunks = trap_Argc() > 2 ? atoi(CG_Argv(2)) : 0;
    speed = trap_Argc() > 3 ? atof(CG_Argv(3)) : 600.0f;
    spread = trap_Argc() > 4 ? atof(CG_Argv(4)) : 0.08f;
    drops = drops < 0 ? 0 : drops > 200 ? 200 : drops;
    chunks = chunks < 0 ? 0 : chunks > 10 ? 10 : chunks;

    AngleVectors(cg.refdefViewAngles, forward, NULL, NULL);
    VectorMA(cg.refdef.vieworg, 8.0f, forward, origin);
    light = CG_GoreLight(origin);
    {
        trace_t tr;
        vec3_t end;

        VectorMA(origin, 8192.0f, forward, end);
        CG_Trace(&tr, origin, NULL, NULL, end, -1, CONTENTS_SOLID);
        CG_Printf("gorespray: from (%.0f %.0f %.0f) hits (%.0f %.0f %.0f) normal (%.2f %.2f %.2f) at %.0f, surface %d\n",
                  origin[0], origin[1], origin[2], tr.endpos[0], tr.endpos[1], tr.endpos[2], tr.plane.normal[0],
                  tr.plane.normal[1], tr.plane.normal[2], tr.fraction * 8192.0f,
                  tr.fraction < 1.0f ? CG_GoreSurfaceAt(tr.endpos, tr.plane.normal) : -2);
    }
    for (i = 0; i < drops; i++) {
        CG_GoreConeVelocity(forward, speed, spread, vel);
        CG_GoreBlood(origin, vel, 2.5f + random() * 2.5f, 3000, 1.0f, light, qfalse, qtrue, cg.time);
    }
    for (i = 0; i < chunks; i++) {
        CG_GoreConeVelocity(forward, speed, spread, vel);
        CG_GoreChunk(origin, vel, (CG_GoreFluidOn() && goreMedia.chunks[i & 3]) ? goreMedia.chunks[i & 3] : goreMedia.flesh[i & 1],
                     0.9f + random() * 0.5f, 6000 + (rand() & 2047), 0, light);
        /* FX-17: and as many gooey lumps */
        if (CG_GoreFluidOn()) {
            CG_GoreConeVelocity(forward, speed, spread, vel);
            CG_GoreFluidSpawn(origin, vel, 3.0f + 2.0f * random(), FLUID_LUMP, light, GORE_STAIN_CHUNK, cg.time);
        }
    }
}

/* Small splash on a non-lethal hit (missiles, bullets, pellets). */
static void CG_GoreHitSplash(const vec3_t origin, const vec3_t dir, int entityNum) {
    static int lastTime[MAX_GENTITIES];
    static int countThisFrame[MAX_GENTITIES];
    vec3_t vel, up, aim;
    float speed, cone;
    float light, level;
    int i, n;

    if (entityNum < 0 || entityNum >= MAX_GENTITIES) {
        return;
    }
    if (lastTime[entityNum] != cg.time) {
        lastTime[entityNum] = cg.time;
        countThisFrame[entityNum] = 0;
    }
    if (countThisFrame[entityNum]++ >= GORE_MAX_SPLASH_PER_FRAME) {
        return;
    }

    level = CG_GoreLevelScale();
    light = CG_GoreLight(origin);
    VectorSet(up, 0, 0, 1);
    // Along the shot with a little lift, tighter than the plain upward puff.
    VectorCopy(up, aim);
    speed = 160.0f;
    cone = 1.2f;
    if (dir && (dir[0] != 0 || dir[1] != 0 || dir[2] != 0)) {
        VectorNormalize2(dir, aim);
        VectorMA(aim, 0.35f, up, aim);
        VectorNormalize(aim);
        speed = 200.0f;
        cone = 0.7f;
    }

    n = (int)(8 * level) + 1;
    for (i = 0; i < n; i++) {
        CG_GoreConeVelocity(aim, speed, cone, vel);
        CG_GoreBlood(origin, vel, 1.5f + random() * 1.5f, 700 + (rand() & 511), 1.0f, light, qfalse,
                     (qboolean)(random() < 0.3f), cg.time);
    }
    CG_GoreBlood(origin, vec3_origin, 6.0f + 4.0f * level, 500, 0.45f, light, qtrue, qfalse, cg.time);
}
