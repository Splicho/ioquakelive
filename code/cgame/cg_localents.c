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
#include "cg_mem.h"

// Match Wolfcam: a long, densely sampled rail can emit over 10,000 rings.
#define MAX_LOCAL_ENTITIES (MAX_REFENTITIES - 3)
localEntity_t cg_localEntities[MAX_LOCAL_ENTITIES];
localEntity_t cg_activeLocalEntities;
localEntity_t* cg_freeLocalEntities;
localEntity_t* cg_fxUpdatingEntity; // the one CG_AddLocalEntities is updating
static localEntity_t* cg_nextLocalEntity;
unsigned int cg_localEntitySerial;

void CG_InitLocalEntities(void) {
    int i;

    memset(cg_localEntities, 0, sizeof(cg_localEntities));
    cg_activeLocalEntities.next = &cg_activeLocalEntities;
    cg_activeLocalEntities.prev = &cg_activeLocalEntities;
    cg_freeLocalEntities = cg_localEntities;
    for (i = 0; i < MAX_LOCAL_ENTITIES - 1; i++) {
        cg_localEntities[i].next = &cg_localEntities[i + 1];
    }
}

void CG_FreeLocalEntity(localEntity_t* le) {
    if (!le->prev) {
        CG_Error("CG_FreeLocalEntity: not active");
    }

    if (cg_nextLocalEntity == le) {
        cg_nextLocalEntity = le->prev;
    }
    le->prev->next = le->next;
    le->next->prev = le->prev;

    if (le->sv) {
        CG_FreeMem(le->sv);
        le->sv = NULL;
    }

    le->next = cg_freeLocalEntities;
    cg_freeLocalEntities = le;
}

localEntity_t* CG_AllocLocalEntity(void) {
    localEntity_t* le;

    if (!cg_freeLocalEntities) {
        localEntity_t *oldest = cg_activeLocalEntities.prev;
        if (oldest == cg_fxUpdatingEntity) {
            oldest = oldest->prev;
        }
        CG_FreeLocalEntity(oldest);
    }

    le = cg_freeLocalEntities;
    cg_freeLocalEntities = cg_freeLocalEntities->next;

    memset(le, 0, sizeof(*le));

    le->fxSpawnSerial = ++cg_localEntitySerial;
    le->next = cg_activeLocalEntities.next;
    le->prev = &cg_activeLocalEntities;
    cg_activeLocalEntities.next->prev = le;
    cg_activeLocalEntities.next = le;
    return le;
}

void CG_BloodTrail(localEntity_t* le) {
    int t;
    int t2;
    int step;
    vec3_t newOrigin;
    localEntity_t* blood;

    if (!CG_Q3BloodEnabled() || !cgs.media.bloodSprayShaders[0]) {
        return;
    }

    step = 50;
    t = step * ((cg.time - cg.frametime + step) / step);
    t2 = step * (cg.time / step);

    if (CG_GoreFluidOn()) {
        /* FX-17: liquid drops shed along the way instead of flat spray sprites */
        if (cg.time - le->startTime > 1500) {
            return;
        }
        for (; t <= t2; t += step) {
            vec3_t vel;

            BG_EvaluateTrajectory(&le->pos, t, newOrigin);
            BG_EvaluateTrajectoryDelta(&le->pos, t, vel);
            VectorScale(vel, 0.3f, vel);
            vel[0] += crandom() * 25.0f;
            vel[1] += crandom() * 25.0f;
            vel[2] += crandom() * 25.0f;
            CG_GoreFluidSpawn(newOrigin, vel, 0.7f + 0.6f * random(), FLUID_DROP, 1.0f,
                              (rand() & 3) == 0 ? GORE_STAIN_DROP : -1, t);
        }
        return;
    }

    for (; t <= t2; t += step) {
        BG_EvaluateTrajectory(&le->pos, t, newOrigin);

        blood = CG_SmokePuff(newOrigin, vec3_origin,
                             20,
                             1, 1, 1, 1,
                             500,
                             t,
                             0,
                             0,
                             cgs.media.bloodSprayShaders[rand() & 3]);
        blood->leType = LE_FALL_SCALE_FADE;
        blood->pos.trDelta[2] = 40;
    }
}

static void CG_ElectroGibTrail(localEntity_t* le) {
    int t;
    int t2;
    int step;
    int duration;
    vec3_t newOrigin;
    localEntity_t* spark;
    qhandle_t shader;
    vec4_t color;

    shader = CG_ElectroGibSparkShader(color);

    step = cg_gibStepTime.integer;
    if (step < 1) {
        step = 1;
    }
    duration = cg_gibTime.integer / 3;
    if (duration < 1) {
        duration = 1;
    }

    t = step * ((cg.time - cg.frametime + step) / step);
    t2 = step * (cg.time / step);

    for (; t <= t2; t += step) {
        BG_EvaluateTrajectory(&le->pos, t, newOrigin);

        spark = CG_SmokePuff_ql(newOrigin, vec3_origin,
                                cg_gibSparksSize.value,
                                color[0], color[1], color[2], color[3],
                                duration,
                                t,
                                0,
                                0,
                                shader);

        spark->leType = LE_MOVE_SCALE_FADE;
        spark->leFlags = LEF_PUFF_DONT_SCALE_NOT_KIDDING_MAN | LEF_PUFF_DONT_SCALE;
        spark->pos.trDelta[2] = 40;

        spark->refEntity.reType = RT_SPRITE;
        VectorCopy(newOrigin, spark->refEntity.origin);
        VectorCopy(newOrigin, spark->refEntity.oldorigin);
        AxisCopy(axisDefault, spark->refEntity.axis);
        spark->refEntity.rotation = 0;
    }
}

void CG_FragmentBounceMark(localEntity_t* le, trace_t* trace) {
    int radius;

    if (le->leMarkType == LEMT_BLOOD) {
        radius = 16 + (rand() & 31);
        if (CG_GoreActive()) {
            /* stock body parts thrown by cg_gore: the FX-16 stains (masks, runs) */
            CG_GoreStainMark(cgs.media.bloodSprayShaders[rand() & 3], trace->endpos, trace->plane.normal, radius, 1.0f,
                             GORE_STAIN_CHUNK);
        } else {
            CG_ImpactMark(cgs.media.bloodSprayShaders[rand() & 3], trace->endpos, trace->plane.normal, random() * 360,
                          1, 1, 1, 1, qtrue, radius, qfalse);
        }
    } else if (le->leMarkType == LEMT_ELECTROGIB) {
        CG_ImpactMark(cgs.media.burnMarkShader, trace->endpos, trace->plane.normal,
                      random() * 360, 1, 1, 1, 1, qtrue, 5, qfalse);
    } else if (le->leMarkType == LEMT_BURN) {
        radius = 8 + (rand() & 15);
        CG_ImpactMark(cgs.media.burnMarkShader, trace->endpos, trace->plane.normal, random() * 360,
                      1, 1, 1, 1, qtrue, radius, qfalse);
    }

    le->leMarkType = LEMT_NONE;
}

void CG_FragmentBounceSound(localEntity_t* le, trace_t* trace) {
    if (le->leBounceSoundType == LEBS_BLOOD) {
        if (CG_Q3GibsEnabled() && (rand() & 1)) {
            int r = rand() & 3;
            sfxHandle_t s;

            if (r == 0) {
                s = cgs.media.gibBounce1Sound;
            } else if (r == 1) {
                s = cgs.media.gibBounce2Sound;
            } else {
                s = cgs.media.gibBounce3Sound;
            }

            trap_S_StartSound(trace->endpos, ENTITYNUM_WORLD, CHAN_AUTO, s);
        }
    } else if (le->leBounceSoundType == LEBS_ELECTROGIB) {
        if (rand() & 1) {
            trap_S_StartSound(trace->endpos, ENTITYNUM_WORLD, CHAN_AUTO,
                              cgs.media.electroGibBounceSound[rand() % 4]);
        }
    } else if (le->leBounceSoundType == LEBS_BRASS) {
    }

    le->leBounceSoundType = LEBS_NONE;
}

void CG_ReflectVelocity(localEntity_t* le, trace_t* trace) {
    vec3_t velocity;
    float dot;
    int hitTime;

    hitTime = cg.time - cg.frametime + cg.frametime * trace->fraction;
    BG_EvaluateTrajectoryDelta(&le->pos, hitTime, velocity);
    dot = DotProduct(velocity, trace->plane.normal);
    VectorMA(velocity, -2 * dot, trace->plane.normal, le->pos.trDelta);

    VectorScale(le->pos.trDelta, le->bounceFactor, le->pos.trDelta);

    VectorCopy(trace->endpos, le->pos.trBase);
    le->pos.trTime = cg.time;

    if (trace->allsolid ||
        (trace->plane.normal[2] > 0 &&
         (le->pos.trDelta[2] < 40 || le->pos.trDelta[2] < -cg.frametime * le->pos.trDelta[2]))) {
        le->pos.trType = TR_STATIONARY;
    }
}

/*
A gib or a brass shell: one the viewer cannot see casts no shadow
(cg_occludedFx), or the gibs of a hidden kill would show through the walls.
*/
static void CG_AddFragmentEntity(localEntity_t* le) {
    le->refEntity.renderfx &= ~RF_OCCLUDED;
    if (CG_PointOccluded(le->refEntity.origin)) {
        le->refEntity.renderfx |= RF_OCCLUDED;
    }
    trap_R_AddRefEntityToScene(&le->refEntity);
}

void CG_AddFragment(localEntity_t* le) {
    vec3_t newOrigin;
    trace_t trace;

    if (le->pos.trType == TR_STATIONARY) {
        int t;
        float oldZ;

        t = le->endTime - cg.time;
        if (t < SINK_TIME) {
            VectorCopy(le->refEntity.origin, le->refEntity.lightingOrigin);
            le->refEntity.renderfx |= RF_LIGHTING_ORIGIN;
            oldZ = le->refEntity.origin[2];
            le->refEntity.origin[2] -= 16 * (1.0 - (float)t / SINK_TIME);
            CG_AddFragmentEntity(le);
            CG_WeaponFxFragment(le);
            le->refEntity.origin[2] = oldZ;
        } else {
            CG_AddFragmentEntity(le);
            CG_WeaponFxFragment(le);
        }

        return;
    }

    BG_EvaluateTrajectory(&le->pos, cg.time, newOrigin);

    CG_Trace(&trace, le->refEntity.origin, NULL, NULL, newOrigin, -1, CONTENTS_SOLID);
    if (trace.fraction == 1.0) {
        VectorCopy(newOrigin, le->refEntity.origin);

        if (le->leFlags & LEF_TUMBLE) {
            vec3_t angles;

            BG_EvaluateTrajectory(&le->angles, cg.time, angles);
            AnglesToAxis(angles, le->refEntity.axis);
        }

        CG_AddFragmentEntity(le);
        CG_WeaponFxFragment(le);

        if (le->leMarkType == LEMT_ELECTROGIB) {
            CG_ElectroGibTrail(le);
        } else if (le->leMarkType == LEMT_ICE) {
            CG_IceTrail(le);
        } else if (le->leBounceSoundType == LEBS_BLOOD) {
            CG_BloodTrail(le);
        }

        return;
    }

    if (CG_PointContents(trace.endpos, 0) & CONTENTS_NODROP) {
        CG_FreeLocalEntity(le);
        return;
    }

    CG_FragmentBounceMark(le, &trace);

    CG_FragmentBounceSound(le, &trace);

    CG_ReflectVelocity(le, &trace);

    CG_AddFragmentEntity(le);
    CG_WeaponFxFragment(le);
}

void CG_AddFadeRGB(localEntity_t* le) {
    refEntity_t* re;
    float c;

    re = &le->refEntity;

    c = (le->endTime - cg.time) * le->lifeRate;
    c *= 0xff;

    re->shaderRGBA[0] = le->color[0] * c;
    re->shaderRGBA[1] = le->color[1] * c;
    re->shaderRGBA[2] = le->color[2] * c;
    re->shaderRGBA[3] = le->color[3] * c;

    trap_R_AddRefEntityToScene(re);
}

static qboolean CG_SmokeNearView(refEntity_t* re) {
    vec3_t delta;
    float len, near;

    VectorSubtract(re->origin, cg.refdef.vieworg, delta);
    len = VectorLength(delta);
    if (len <= re->radius) {
        return qfalse;
    }
    if (len < 2.0f * re->radius) {
        near = (len - re->radius) / re->radius;
        re->shaderRGBA[3] = (byte)(re->shaderRGBA[3] * near);
    }
    return qtrue;
}

static void CG_AddMoveScaleFade(localEntity_t* le) {
    refEntity_t* re;
    float c;

    re = &le->refEntity;

    if (le->fadeInTime > le->startTime && cg.time < le->fadeInTime) {
        c = 1.0 - (float)(le->fadeInTime - cg.time) / (le->fadeInTime - le->startTime);
    } else {
        c = (le->endTime - cg.time) * le->lifeRate;
    }

    re->shaderRGBA[3] = 0xff * c * le->color[3];

    if (!(le->leFlags & LEF_PUFF_DONT_SCALE)) {
        re->radius = le->radius * (1.0 - c) + 8;
    }

    BG_EvaluateTrajectory(&le->pos, cg.time, re->origin);

    if (!CG_SmokeNearView(re)) {
        return;
    }

    trap_R_AddRefEntityToScene(re);
}

static void CG_AddScaleFade(localEntity_t* le) {
    refEntity_t* re;
    float c;

    re = &le->refEntity;

    c = (le->endTime - cg.time) * le->lifeRate;

    re->shaderRGBA[3] = 0xff * c * le->color[3];
    re->radius = le->radius * (1.0 - c) + 8;

    if (!CG_SmokeNearView(re)) {
        return;
    }

    trap_R_AddRefEntityToScene(re);
}

static void CG_AddFallScaleFade(localEntity_t* le) {
    refEntity_t* re;
    float c;

    re = &le->refEntity;

    c = (le->endTime - cg.time) * le->lifeRate;

    re->shaderRGBA[3] = 0xff * c * le->color[3];

    re->origin[2] = le->pos.trBase[2] - (1.0 - c) * le->pos.trDelta[2];

    if (le->leFlags & LEF_PUFF_DONT_SCALE_NOT_KIDDING_MAN) {
        re->radius = le->radius;
    } else {
        re->radius = le->radius * (1.0 - c) + 16;
    }

    if (!CG_SmokeNearView(re)) {
        return;
    }

    trap_R_AddRefEntityToScene(re);
}

static void CG_AddExplosion(localEntity_t* ex) {
    refEntity_t* ent;

    ent = &ex->refEntity;

    trap_R_AddRefEntityToScene(ent);

    if (ex->light) {
        float light;

        light = (float)(cg.time - ex->startTime) / (ex->endTime - ex->startTime);
        if (light < 0.5) {
            light = 1.0;
        } else {
            light = 1.0 - (light - 0.5) * 2;
        }
        light = ex->light * light;
        CG_AddEffectLight(ent->origin, light, ex->lightColor[0], ex->lightColor[1], ex->lightColor[2]);
    }
}

static void CG_AddSpriteExplosion(localEntity_t* le) {
    refEntity_t re;
    float c;

    re = le->refEntity;

    c = (le->endTime - cg.time) / (float)(le->endTime - le->startTime);
    if (c > 1) {
        c = 1.0;
    }

    re.shaderRGBA[0] = 0xff;
    re.shaderRGBA[1] = 0xff;
    re.shaderRGBA[2] = 0xff;
    re.shaderRGBA[3] = 0xff * c * 0.33;

    re.reType = RT_SPRITE;
    re.radius = 42 * (1.0 - c) + 30;

    trap_R_AddRefEntityToScene(&re);

    if (le->light) {
        float light;

        light = (float)(cg.time - le->startTime) / (le->endTime - le->startTime);
        if (light < 0.5) {
            light = 1.0;
        } else {
            light = 1.0 - (light - 0.5) * 2;
        }
        light = le->light * light;
        CG_AddEffectLight(re.origin, light, le->lightColor[0], le->lightColor[1], le->lightColor[2]);
    }
}

void CG_AddKamikaze(localEntity_t* le) {
    refEntity_t* re;
    refEntity_t shockwave;
    float c;
    vec3_t test, axis[3];
    int t;

    re = &le->refEntity;

    t = cg.time - le->startTime;
    VectorClear(test);
    AnglesToAxis(test, axis);

    if (t > KAMI_SHOCKWAVE_STARTTIME && t < KAMI_SHOCKWAVE_ENDTIME) {
        if (!(le->leFlags & LEF_SOUND1)) {
            trap_S_StartLocalSound(cgs.media.kamikazeExplodeSound, CHAN_AUTO);
            le->leFlags |= LEF_SOUND1;
        }
        memset(&shockwave, 0, sizeof(shockwave));
        shockwave.hModel = cgs.media.kamikazeShockWave;
        shockwave.reType = RT_MODEL;
        shockwave.shaderTime = re->shaderTime;
        VectorCopy(re->origin, shockwave.origin);

        c = (float)(t - KAMI_SHOCKWAVE_STARTTIME) / (float)(KAMI_SHOCKWAVE_ENDTIME - KAMI_SHOCKWAVE_STARTTIME);
        VectorScale(axis[0], c * KAMI_SHOCKWAVE_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[0]);
        VectorScale(axis[1], c * KAMI_SHOCKWAVE_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[1]);
        VectorScale(axis[2], c * KAMI_SHOCKWAVE_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[2]);
        shockwave.nonNormalizedAxes = qtrue;

        if (t > KAMI_SHOCKWAVEFADE_STARTTIME) {
            c = (float)(t - KAMI_SHOCKWAVEFADE_STARTTIME) / (float)(KAMI_SHOCKWAVE_ENDTIME - KAMI_SHOCKWAVEFADE_STARTTIME);
        } else {
            c = 0;
        }
        c *= 0xff;
        shockwave.shaderRGBA[0] = 0xff - c;
        shockwave.shaderRGBA[1] = 0xff - c;
        shockwave.shaderRGBA[2] = 0xff - c;
        shockwave.shaderRGBA[3] = 0xff - c;

        trap_R_AddRefEntityToScene(&shockwave);
    }

    if (t > KAMI_EXPLODE_STARTTIME && t < KAMI_IMPLODE_ENDTIME) {
        c = (le->endTime - cg.time) * le->lifeRate;
        c *= 0xff;
        re->shaderRGBA[0] = le->color[0] * c;
        re->shaderRGBA[1] = le->color[1] * c;
        re->shaderRGBA[2] = le->color[2] * c;
        re->shaderRGBA[3] = le->color[3] * c;

        if (t < KAMI_IMPLODE_STARTTIME) {
            c = (float)(t - KAMI_EXPLODE_STARTTIME) / (float)(KAMI_IMPLODE_STARTTIME - KAMI_EXPLODE_STARTTIME);
        } else {
            if (!(le->leFlags & LEF_SOUND2)) {
                trap_S_StartLocalSound(cgs.media.kamikazeImplodeSound, CHAN_AUTO);
                le->leFlags |= LEF_SOUND2;
            }
            c = (float)(KAMI_IMPLODE_ENDTIME - t) / (float)(KAMI_IMPLODE_ENDTIME - KAMI_IMPLODE_STARTTIME);
        }
        VectorScale(axis[0], c * KAMI_BOOMSPHERE_MAXRADIUS / KAMI_BOOMSPHEREMODEL_RADIUS, re->axis[0]);
        VectorScale(axis[1], c * KAMI_BOOMSPHERE_MAXRADIUS / KAMI_BOOMSPHEREMODEL_RADIUS, re->axis[1]);
        VectorScale(axis[2], c * KAMI_BOOMSPHERE_MAXRADIUS / KAMI_BOOMSPHEREMODEL_RADIUS, re->axis[2]);
        re->nonNormalizedAxes = qtrue;

        trap_R_AddRefEntityToScene(re);
        CG_AddEffectLight(re->origin, c * 1000.0, 1.0, 1.0, c);
    }

    if (t > KAMI_SHOCKWAVE2_STARTTIME && t < KAMI_SHOCKWAVE2_ENDTIME) {
        if (le->angles.trBase[0] == 0 &&
            le->angles.trBase[1] == 0 &&
            le->angles.trBase[2] == 0) {
            le->angles.trBase[0] = random() * 360;
            le->angles.trBase[1] = random() * 360;
            le->angles.trBase[2] = random() * 360;
        }
        memset(&shockwave, 0, sizeof(shockwave));
        shockwave.hModel = cgs.media.kamikazeShockWave;
        shockwave.reType = RT_MODEL;
        shockwave.shaderTime = re->shaderTime;
        VectorCopy(re->origin, shockwave.origin);

        test[0] = le->angles.trBase[0];
        test[1] = le->angles.trBase[1];
        test[2] = le->angles.trBase[2];
        AnglesToAxis(test, axis);

        c = (float)(t - KAMI_SHOCKWAVE2_STARTTIME) / (float)(KAMI_SHOCKWAVE2_ENDTIME - KAMI_SHOCKWAVE2_STARTTIME);
        VectorScale(axis[0], c * KAMI_SHOCKWAVE2_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[0]);
        VectorScale(axis[1], c * KAMI_SHOCKWAVE2_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[1]);
        VectorScale(axis[2], c * KAMI_SHOCKWAVE2_MAXRADIUS / KAMI_SHOCKWAVEMODEL_RADIUS, shockwave.axis[2]);
        shockwave.nonNormalizedAxes = qtrue;

        if (t > KAMI_SHOCKWAVE2FADE_STARTTIME) {
            c = (float)(t - KAMI_SHOCKWAVE2FADE_STARTTIME) / (float)(KAMI_SHOCKWAVE2_ENDTIME - KAMI_SHOCKWAVE2FADE_STARTTIME);
        } else {
            c = 0;
        }
        c *= 0xff;
        shockwave.shaderRGBA[0] = 0xff - c;
        shockwave.shaderRGBA[1] = 0xff - c;
        shockwave.shaderRGBA[2] = 0xff - c;
        shockwave.shaderRGBA[3] = 0xff - c;

        trap_R_AddRefEntityToScene(&shockwave);
    }
}

void CG_AddInvulnerabilityImpact(localEntity_t* le) {
    trap_R_AddRefEntityToScene(&le->refEntity);
}

void CG_AddInvulnerabilityJuiced(localEntity_t* le) {
    int t;

    t = cg.time - le->startTime;
    if (t > 3000) {
        le->refEntity.axis[0][0] = (float)1.0 + 0.3 * (t - 3000) / 2000;
        le->refEntity.axis[1][1] = (float)1.0 + 0.3 * (t - 3000) / 2000;
        le->refEntity.axis[2][2] = (float)0.7 + 0.3 * (2000 - (t - 3000)) / 2000;
    }
    if (t > 5000) {
        le->endTime = 0;
        CG_GibPlayer(le->refEntity.origin, NULL);
    } else {
        trap_R_AddRefEntityToScene(&le->refEntity);
    }
}

void CG_AddRefEntity(localEntity_t* le) {
    if (le->endTime < cg.time) {
        CG_FreeLocalEntity(le);
        return;
    }
    trap_R_AddRefEntityToScene(&le->refEntity);
}

#define NUMBER_SIZE 8

void CG_AddScorePlum(localEntity_t* le) {
    refEntity_t* re;
    vec3_t origin, delta, dir, vec, up = {0, 0, 1};
    float c, len;
    int i, score, digits[10], numdigits, negative;

    re = &le->refEntity;

    c = (le->endTime - cg.time) * le->lifeRate;

    score = le->radius;
    if (score < 0) {
        re->shaderRGBA[0] = 0xff;
        re->shaderRGBA[1] = 0x11;
        re->shaderRGBA[2] = 0x11;
    } else {
        re->shaderRGBA[0] = 0xff;
        re->shaderRGBA[1] = 0xff;
        re->shaderRGBA[2] = 0xff;
        if (score >= 50) {
            re->shaderRGBA[1] = 0;
        } else if (score >= 20) {
            re->shaderRGBA[0] = re->shaderRGBA[1] = 0;
        } else if (score >= 10) {
            re->shaderRGBA[2] = 0;
        } else if (score >= 2) {
            re->shaderRGBA[0] = re->shaderRGBA[2] = 0;
        }
    }
    if (c < 0.25)
        re->shaderRGBA[3] = 0xff * 4 * c;
    else
        re->shaderRGBA[3] = 0xff;

    re->radius = NUMBER_SIZE / 2;

    VectorCopy(le->pos.trBase, origin);
    origin[2] += 110 - c * 100;

    VectorSubtract(cg.refdef.vieworg, origin, dir);
    CrossProduct(dir, up, vec);
    VectorNormalize(vec);

    VectorMA(origin, -10 + 20 * sin(c * 2 * M_PI), vec, origin);

    VectorSubtract(origin, cg.refdef.vieworg, delta);
    len = VectorLength(delta);
    if (len < 20) {
        CG_FreeLocalEntity(le);
        return;
    }

    negative = qfalse;
    if (score < 0) {
        negative = qtrue;
        score = -score;
    }

    for (numdigits = 0; !(numdigits && !score); numdigits++) {
        digits[numdigits] = score % 10;
        score = score / 10;
    }

    if (negative) {
        digits[numdigits] = 10;
        numdigits++;
    }

    for (i = 0; i < numdigits; i++) {
        VectorMA(origin, (float)(((float)numdigits / 2) - i) * NUMBER_SIZE, vec, re->origin);
        re->customShader = cgs.media.numberShaders[digits[numdigits - 1 - i]];
        trap_R_AddRefEntityToScene(re);
    }
}

/* WolfcamQL emitted-entity lifecycle (GPL v2), adapted to native cgame.
 * le->sv is the creation snapshot. Only movement/event cursors persist;
 * lerp expressions and fades must be evaluated afresh, never accumulated.
 */
static void CG_Add_FX_Emitted (localEntity_t *le)
{
	refEntity_t *re;
	float totalFade;
	float lf;
	double deltaTime;
	vec3_t newOrigin;
	float gravityValue;
	trace_t trace;
	vec3_t delta;
	float len;
	vec3_t lastOrigin;
	float dot;
	if (!le->sv) {
		return;
	}
	CG_GetStoredScriptVarsFromLE(le);
	if (cg.renderingThirdPerson  ||  cgs.freecam) {
		ScriptVars.inEyes = qfalse;
	} else {
		ScriptVars.inEyes = ScriptVars.clientNum >= 0 && ScriptVars.clientNum < MAX_CLIENTS &&
            CG_IsUs(&cgs.clientinfo[ScriptVars.clientNum]);
	}
	ScriptVars.lerp = (float)(cg.time - le->startTime) / (float)(le->endTime - le->startTime);
	if (ScriptVars.lerp >= 1.0) {
		ScriptVars.lerp = 1.01f;
	}
	re = &le->refEntity;
    VectorCopy(re->origin, newOrigin);
	if (re->reType == RT_MODEL) {
		re->skinNum = cg.clientFrame & 1;
	}
	if (ScriptVars.hasSink  &&  le->pos.trType == TR_STATIONARY) {
		double tf;
		float oldZ;
		float newZ;
		float sinkTime;
		vec3_t mins, maxs;
		sinkTime = (1.0 - ScriptVars.sink1) * (le->endTime - le->startTime);
		tf = le->endTime - cg.time;
		if (tf < sinkTime  &&  sinkTime != 0.0) {
			VectorCopy(re->origin, re->lightingOrigin);
			re->renderfx |= RF_LIGHTING_ORIGIN;
			oldZ = re->origin[2];
			re->origin[2] -= ScriptVars.sink2 * (1.0 - (float)tf / sinkTime);
			newZ = re->origin[2];
			CG_AddRefEntityFX(re);
			re->origin[2] = oldZ;
		} else {
			oldZ = re->origin[2];
			newZ = re->origin[2];
			CG_AddRefEntityFX(re);
		}
		switch (re->reType) {
		case RT_SPARK:
		case RT_SPRITE:
		case RT_SPRITE_FIXED:
			if (fabs(newZ - oldZ) > re->radius) {
				le->endTime = 0;
				le->fxType = 0;
			}
			break;
		case RT_MODEL:
			trap_R_ModelBounds(re->hModel, mins, maxs);
			if (fabs(newZ - oldZ) > ((float)maxs[2] * re->radius)) {
				le->endTime = 0;
				le->fxType = 0;
			}
			break;
		default:
			break;
		}
		return;
	} else if (le->pos.trType != TR_STATIONARY &&
               (ScriptVars.hasMoveBounce || ScriptVars.hasMoveGravity)) {
		deltaTime = (cg.time - le->trTimef) * 0.001;
		VectorMA(le->pos.trBase, deltaTime, ScriptVars.velocity, newOrigin);
		VectorCopy(re->origin, lastOrigin);
		gravityValue = 0;
		if (ScriptVars.hasMoveGravity) {
			gravityValue = ScriptVars.moveGravity;
		} else if (ScriptVars.hasMoveBounce) {
			gravityValue = ScriptVars.moveBounce1;
		}
		if (gravityValue  &&  Q_fabs(deltaTime) > 0.0f) {
			newOrigin[2] -= gravityValue * deltaTime * deltaTime;
            // The trajectory uses p = p0 + v0*t - g*t*t. Its current
            // velocity is v0 - 2*g*t, not the original launch velocity.
            ScriptVars.velocity[2] -= 2.0f * gravityValue * deltaTime;
		}
		CG_Trace(&trace, re->origin, NULL, NULL, newOrigin, -1, CONTENTS_SOLID);
		if (trace.fraction != 1.0) {
			if (CG_PointContents(trace.endpos, 0) & CONTENTS_NODROP) {
				CG_FreeLocalEntity(le);
				return;
			}
			if (trace.surfaceFlags & SURF_NOIMPACT) {
				CG_FreeLocalEntity(le);
				return;
			}
			VectorCopy(trace.endpos, newOrigin);
			if (ScriptVars.hasMoveBounce) {

				dot = DotProduct(ScriptVars.velocity, trace.plane.normal);
				VectorMA(ScriptVars.velocity, -2 * dot, trace.plane.normal, ScriptVars.velocity);
				VectorScale(ScriptVars.velocity, ScriptVars.moveBounce2, ScriptVars.velocity);
				VectorCopy(ScriptVars.velocity, le->sv->velocity);
				VectorCopy(trace.endpos, le->pos.trBase);
				le->trTimef = cg.time;
				VectorCopy(trace.endpos, ScriptVars.impactOrigin);
				VectorCopy(trace.endpos, le->sv->impactOrigin);
				VectorCopy(trace.plane.normal, ScriptVars.impactDir);
				VectorCopy(trace.plane.normal, le->sv->impactDir);
				ScriptVars.impacted = qtrue;
				le->sv->impacted = qtrue;
				if (VectorLength(ScriptVars.velocity) < 20) {
					le->pos.trType = TR_STATIONARY;
				}
			} else {
				CG_FreeLocalEntity(le);
				return;
			}
		}
		le->sv->distance += Distance(lastOrigin, newOrigin);
		ScriptVars.distance = le->sv->distance;
		VectorCopy(newOrigin, ScriptVars.origin);
	}
	if (le->lastRunTime != cg.time &&
        (cg.time - le->lastRunTime >= cg_fxinterval.value || ScriptVars.lerp >= 1.0f)) {
		DistanceScript = qfalse;
		EmitterScript = qtrue;
		CG_RunQ3mmeScript(le->emitterScript, NULL);
		EmitterScript = qfalse;
		DistanceScript = qfalse;
		le->lastRunTime = cg.time;
		if (ScriptVars.hasMoveBounce  ||  ScriptVars.hasMoveGravity) {
			VectorCopy(newOrigin, re->origin);
		} else {
			VectorCopy(ScriptVars.origin, re->origin);
		}
	} else {
		if (ScriptVars.hasMoveBounce  ||  ScriptVars.hasMoveGravity) {
			VectorCopy(newOrigin, re->origin);
		}
		if (ScriptVars.cullNear  ||  ScriptVars.cullRadius) {
			if (re->reType == RT_SPRITE  ||  re->reType == RT_SPRITE_FIXED  ||  re->reType == RT_SPARK) {
				VectorSubtract(re->origin, cg.refdef.vieworg, delta);
				len = VectorLength(delta);
				if (len < ScriptVars.size) {
					return;
				}
			}
		}
		if (ScriptVars.cullDistance) {
			if (re->reType == RT_SPRITE  ||  re->reType == RT_SPRITE_FIXED  ||  re->reType == RT_SPARK) {
				VectorSubtract(re->origin, cg.refdef.vieworg, delta);
				len = VectorLength(delta);
				if (len >= ScriptVars.cullDistanceValue) {
					return;
				}
			}
		}
		CG_AddRefEntityFX(re);
		return;
	}
	le->sv->distance = ScriptVars.distance;
	le->sv->impacted = ScriptVars.impacted;
	VectorCopy(ScriptVars.lastIntervalPosition, le->sv->lastIntervalPosition);
	le->sv->lastIntervalTime = ScriptVars.lastIntervalTime;
	VectorCopy(ScriptVars.lastDistancePosition, le->sv->lastDistancePosition);
	le->sv->lastDistanceTime = ScriptVars.lastDistanceTime;
	if (ScriptVars.hasShaderTime) {
		re->shaderTime = ScriptVars.shaderTime;
	}
	if (re->reType == RT_SPRITE  ||  re->reType == RT_SPRITE_FIXED  ||  re->reType == RT_SPARK) {
		VectorSubtract(re->origin, cg.refdef.vieworg, delta);
		len = VectorLength(delta);
		if (len < ScriptVars.size) {
			if (ScriptVars.cullNear  ||  ScriptVars.cullRadius) {
				return;
			}
		}
		if (ScriptVars.cullDistance) {
			if (len >= ScriptVars.cullDistanceValue) {
				return;
			}
		}
	}
	if (ScriptVars.hasAlphaFade) {
		totalFade = 1.0 - ScriptVars.alphaFade;
		lf = 1 - totalFade * ScriptVars.lerp;
		ScriptVars.color[3] *= lf;
	}
	if (ScriptVars.hasColorFade) {
		totalFade = 1.0 - ScriptVars.colorFade;
		lf = 1.0 - totalFade * ScriptVars.lerp;
		ScriptVars.color[0] *= lf;
		ScriptVars.color[1] *= lf;
		ScriptVars.color[2] *= lf;
	}
	re->shaderRGBA[0] = 255 * Com_Clamp(0, 1, ScriptVars.color[0]);
	re->shaderRGBA[1] = 255 * Com_Clamp(0, 1, ScriptVars.color[1]);
	re->shaderRGBA[2] = 255 * Com_Clamp(0, 1, ScriptVars.color[2]);
	re->shaderRGBA[3] = 255 * Com_Clamp(0, 1, ScriptVars.color[3]);
	if (re->reType == RT_SPRITE  ||  re->reType == RT_SPRITE_FIXED  ||  re->reType == RT_SPARK) {
		if (re->reType == RT_SPARK) {
			VectorCopy(ScriptVars.velocity, re->oldorigin);
			re->width = ScriptVars.width;
		} else if (re->reType == RT_SPRITE_FIXED) {
			VectorCopy(ScriptVars.dir, re->oldorigin);
			re->width = 0;
		}
	} else if (re->reType == RT_BEAM_Q3MME) {
		VectorCopy(ScriptVars.dir, re->oldorigin);
	} else if (re->reType == RT_RAIL_RINGS_Q3MME) {
		VectorCopy(ScriptVars.dir, re->oldorigin);
	}
	if (re->reType == RT_MODEL) {
        CG_FX_ModelAxis(re, le->fxModelType);
    }
	re->radius = ScriptVars.size;
	if (re->reType == RT_RAIL_RINGS_Q3MME) {
		re->rotation = ScriptVars.width;
	} else {
		re->rotation = ScriptVars.rotate;
	}
	CG_AddRefEntityFX(re);
}
static void CG_Run_FX_Emitted_Script (localEntity_t *le)
{
	CG_GetStoredScriptVarsFromLE(le);
	ScriptVars.lerp = (float)(cg.time - le->startTime) / (float)(le->endTime - le->startTime);
	if (ScriptVars.lerp >= 1.0) {
		ScriptVars.lerp = 1.01f;
	}
	if (cg.time != le->lastRunTime) {
		EmitterScript = qtrue;
		PlainScript = qtrue;
		CG_RunQ3mmeScript(le->emitterScript, NULL);
		EmitterScript = qfalse;
		PlainScript = qfalse;
		le->lastRunTime = cg.time;
	}
}
static void CG_Add_FX_Emitted_Light (localEntity_t *le)
{
	CG_GetStoredScriptVarsFromLE(le);
	ScriptVars.lerp = (float)(cg.time - le->startTime) / (float)(le->endTime - le->startTime);
	if (ScriptVars.lerp >= 1.0) {
		ScriptVars.lerp = 1.01f;
	}
	if (cg.time != le->lastRunTime) {
		EmitterScript = qtrue;
		CG_RunQ3mmeScript(le->emitterScript, NULL);
		EmitterScript = qfalse;
		le->lastRunTime = cg.time;
	}
	if (CG_EventFxOwnsScript(le->emitterScript) && CG_EventFxSkipLight()) {
		return;
	}
	if (CG_LightOccluded(ScriptVars.origin)) {
		return; // cg_occludedFx
	}
	trap_R_AddLightToScene(ScriptVars.origin, ScriptVars.size, ScriptVars.color[0], ScriptVars.color[1], ScriptVars.color[2]);
}
static void CG_Add_FX_Emitted_Sound (localEntity_t *le)
{
	sfxHandle_t sfx;
	CG_GetStoredScriptVarsFromLE(le);
	ScriptVars.lerp = (float)(cg.time - le->startTime) / (float)(le->endTime - le->startTime);
	if (ScriptVars.lerp >= 1.0) {
		ScriptVars.lerp = 1.01f;
	}
	if (cg.time != le->lastRunTime) {
		EmitterScript = qtrue;
		CG_RunQ3mmeScript(le->emitterScript, NULL);
		EmitterScript = qfalse;
		le->lastRunTime = cg.time;
	}
	if (*ScriptVars.sound) {
		sfx = trap_S_RegisterSound(ScriptVars.sound, qfalse);
		CG_StartSound(ScriptVars.origin, ENTITYNUM_WORLD, CHAN_AUTO, sfx);
	}
}
static void CG_Add_FX_Emitted_LoopSound (localEntity_t *le)
{
	qhandle_t lsound;
	CG_GetStoredScriptVarsFromLE(le);
	ScriptVars.lerp = (float)(cg.time - le->startTime) / (float)(le->endTime - le->startTime);
	if (ScriptVars.lerp >= 1.0) {
		ScriptVars.lerp = 1.01f;
	}
	if (cg.time != le->lastRunTime) {
		EmitterScript = qtrue;
		CG_RunQ3mmeScript(le->emitterScript, NULL);
		EmitterScript = qfalse;
		le->lastRunTime = cg.time;
	}
	lsound = trap_S_RegisterSound(ScriptVars.loopSound, qfalse);
	if (lsound) {
		{
			if (FxLoopSounds >= MAX_LOOP_SOUNDS) {
				CG_Printf("^3fx:  (emitted) max loop sounds added\n");
			} else {
				CG_AddLoopingSound(FxLoopSounds, ScriptVars.origin, ScriptVars.velocity, lsound);
				FxLoopSounds++;
			}
		}
	}
}

void CG_AddLocalEntities(void) {
    localEntity_t *le;
    qboolean profiling = CG_EventFxClock() > 0;
    int efxEmitters = 0;

    le = cg_activeLocalEntities.prev;
    for (; le != &cg_activeLocalEntities; le = cg_nextLocalEntity) {
        cg_nextLocalEntity = le->prev;
        cg_fxUpdatingEntity = le;

        if (cg.time >= le->endTime) {
            if (le->fxType && le->sv && le->sv->emitterFullLerp && !le->sv->emitterKill) {
                le->sv->emitterKill = qtrue;
            } else {
                CG_FreeLocalEntity(le);
                continue;
            }
        }

        if (le->fxType >= LEFX_EMIT && le->fxType <= LEFX_EMIT_LOOPSOUND) {
            double t0 = 0;
            if (profiling && CG_EventFxOwnsScript(le->emitterScript)) {
                t0 = CG_EventFxClock();
                efxEmitters++;
            }
            switch (le->fxType) {
                case LEFX_EMIT: CG_Add_FX_Emitted(le); break;
                case LEFX_SCRIPT: CG_Run_FX_Emitted_Script(le); break;
                case LEFX_EMIT_LIGHT: CG_Add_FX_Emitted_Light(le); break;
                case LEFX_EMIT_SOUND: CG_Add_FX_Emitted_Sound(le); break;
                case LEFX_EMIT_LOOPSOUND: CG_Add_FX_Emitted_LoopSound(le); break;
                default: break;
            }
            CG_EventFxProfileAdd(EFXP_EMITTERS, t0);
            continue;
        }
        switch (le->leType) {
            default:
                CG_Error("Bad leType: %i", le->leType);
                break;

            case LE_MARK:
                break;

            case LE_SPRITE_EXPLOSION:
                CG_AddSpriteExplosion(le);
                break;

            case LE_EXPLOSION:
                CG_AddExplosion(le);
                break;

            case LE_FRAGMENT:
                CG_AddFragment(le);
                break;

            case LE_MOVE_SCALE_FADE:
                CG_AddMoveScaleFade(le);
                break;

            case LE_FADE_RGB:
                CG_AddFadeRGB(le);
                break;

            case LE_FALL_SCALE_FADE:
                CG_AddFallScaleFade(le);
                break;

            case LE_SCALE_FADE:
                CG_AddScaleFade(le);
                break;

            case LE_SCOREPLUM:
                CG_AddScorePlum(le);
                break;

            case LE_KAMIKAZE:
                CG_AddKamikaze(le);
                break;

            case LE_INVULIMPACT:
                CG_AddInvulnerabilityImpact(le);
                break;

            case LE_INVULJUICED:
                CG_AddInvulnerabilityJuiced(le);
                break;

            case LE_SHOWREFENTITY:
                CG_AddRefEntity(le);
                break;

            case LE_GORE_BLOOD:
                CG_AddGoreBlood(le);
                break;

            case LE_GORE_CHUNK:
                CG_AddGoreChunk(le);
                break;
        }
    }
    cg_fxUpdatingEntity = NULL;
    cg_nextLocalEntity = NULL;
    CG_EventFxFlush();
    if (profiling) {
        CG_EventFxProfileCount(efxEmitters, -1);
    }
}
