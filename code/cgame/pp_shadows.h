// SPDX-License-Identifier: GPL-2.0-or-later
// Private to cg_players.c. Never reuse polygons across level/video restarts.
typedef struct {
    ppDecal_t decal;
    int time;
    vec3_t origin;
    float plane, yaw;
} ppShadow_t;

static ppShadow_t ppShadows[MAX_CLIENTS];
static struct {
    qhandle_t shaded, flat, toon, edge, glow;
} ppVisual;

void CG_PPRegisterVisuals(void) {
    memset(ppShadows, 0, sizeof(ppShadows));
    ppVisual.flat = trap_R_RegisterShader("pp/flat");
    ppVisual.shaded = trap_R_RegisterShader("pp/shaded");
    ppVisual.toon = trap_R_RegisterShader("pp/twoTone");
    ppVisual.edge = trap_R_RegisterShader("pp/edge");
    ppVisual.glow = trap_R_RegisterShader("pp/glow");
}

static qboolean PP_ReplayShadow(const ppShadow_t *s, const centity_t *cent) {
    const polyVert_t *v = s->decal.verts;
    int i;
    if (s->decal.count <= 0 || cg.time < s->time || cg.time - s->time >= 16 ||
        DistanceSquared(s->origin, cent->lerpOrigin) > 2.25f ||
        fabs(AngleSubtract(cent->pe.legs.yawAngle, s->yaw)) > 3.0f) {
        return qfalse;
    }
    for (i = 0; i < s->decal.count; ++i) {
        trap_R_AddPolyToScene(cgs.media.shadowMarkShader, s->decal.sizes[i], v);
        v += s->decal.sizes[i];
    }
    return qtrue;
}

static void PP_ProjectShadow(ppShadow_t *s, const centity_t *cent, const trace_t *trace, float plane) {
    if (s) {
        s->time = cg.time;
        s->plane = plane;
        s->yaw = cent->pe.legs.yawAngle;
        VectorCopy(cent->lerpOrigin, s->origin);
    }
    CG_PPShadowMark(trace->endpos, trace->plane.normal, cent->pe.legs.yawAngle,
                    1.0f - trace->fraction, s ? &s->decal : NULL);
}
