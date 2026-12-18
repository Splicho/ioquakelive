// SPDX-License-Identifier: GPL-2.0-or-later
// Private to cg_players.c. The view builds ordinary depth-tested scene
// polygons. Nothing here changes collisions, damage, or server state.

static void PP_SetQuad(polyVert_t *v, const vec3_t a, const vec3_t b, const vec3_t c,
                       const vec3_t d, unsigned color, int alpha) {
    int i;
    VectorCopy(a, v[0].xyz);
    VectorCopy(b, v[1].xyz);
    VectorCopy(c, v[2].xyz);
    VectorCopy(d, v[3].xyz);
    for (i = 0; i < 4; ++i) {
        v[i].st[0] = i == 1 || i == 2;
        v[i].st[1] = i >= 2;
        v[i].modulate[0] = (byte)(color >> 24);
        v[i].modulate[1] = (byte)(color >> 16);
        v[i].modulate[2] = (byte)(color >> 8);
        v[i].modulate[3] = (byte)alpha;
    }
}

static void PP_Ribbon(polyVert_t *v, const vec3_t start, const vec3_t end,
                      float halfWidth, unsigned color, int alpha) {
    vec3_t dir, eye, side, a, b, c, d;
    VectorSubtract(end, start, dir);
    VectorSubtract(cg.refdef.vieworg, start, eye);
    CrossProduct(dir, eye, side);
    if (!VectorNormalize(side)) VectorCopy(cg.refdef.viewaxis[1], side);
    VectorMA(start, halfWidth, side, a);
    VectorMA(end, halfWidth, side, b);
    VectorMA(end, -halfWidth, side, c);
    VectorMA(start, -halfWidth, side, d);
    PP_SetQuad(v, a, b, c, d, color, alpha);
}

void CG_PPDrawBeam(const vec3_t start, const vec3_t end) {
    polyVert_t verts[4];
    int alpha = pp_beamOpacity.integer * 255 / 100;
    float halfWidth = pp_beamWidth.value * 0.5f;
    if (alpha <= 0) return;
    if (pp_beam.integer != 4 && ppVisual.glow) {
        float spread = pp_beam.integer == 2 ? 4.0f : 1.5f;
        PP_Ribbon(verts, start, end, halfWidth * spread, pp_beamColor.integer, alpha);
        trap_R_AddPolyToScene(ppVisual.glow, 4, verts);
        if (pp_beam.integer == 3) halfWidth *= 0.35f;
    }
    PP_Ribbon(verts, start, end, halfWidth, pp_beamColor.integer, alpha);
    trap_R_AddPolyToScene(ppVisual.edge, 4, verts);
}

// At most two 16-sided rings and four vertical edges in cylinder mode.
// One batch per player keeps the number of cgame renderer calls bounded.
typedef struct {
    polyVert_t verts[36 * 4];
    int count, alpha;
    float halfWidth;
} ppBox_t;

static void PP_Edge(ppBox_t *box, const vec3_t from, const vec3_t to) {
    vec3_t dir, a, b;
    if (pp_box.integer == 2) {
        VectorSubtract(to, from, dir);
        VectorMA(from, 0.25f, dir, a);
        VectorMA(to, -0.25f, dir, b);
        PP_Ribbon(box->verts + 4 * box->count++, from, a, box->halfWidth, pp_boxColor.integer, box->alpha);
        PP_Ribbon(box->verts + 4 * box->count++, b, to, box->halfWidth, pp_boxColor.integer, box->alpha);
    } else {
        PP_Ribbon(box->verts + 4 * box->count++, from, to, box->halfWidth, pp_boxColor.integer, box->alpha);
    }
}

static void PP_Face(ppBox_t *box, const vec3_t a, const vec3_t b, const vec3_t c, const vec3_t d) {
    PP_SetQuad(box->verts + 4 * box->count++, a, b, c, d, pp_boxColor.integer, box->alpha / 5);
}

static void PP_PlayerBox(const centity_t *cent) {
    int solid = cent->currentState.solid;
    int x = solid & 255, down = (solid >> 8) & 255, up = ((solid >> 16) & 255) - 32;
    int i, n = pp_box.integer == 3 ? 16 : 4;
    float angle, radius, height, depth;
    vec3_t view, low[16], high[16];
    ppBox_t box;

    if (!ppVisual.edge || !x || solid == SOLID_BMODEL || up + down <= 0 ||
        !pp_boxAlpha.integer || !cg.refdef.height) return;
    VectorSubtract(cent->lerpOrigin, cg.refdef.vieworg, view);
    depth = DotProduct(view, cg.refdef.viewaxis[0]);
    if (depth < -64) return;
    box.count = 0;
    box.alpha = pp_boxAlpha.integer * 255 / 100;
    box.halfWidth = pp_boxLine.value * MAX(1, depth) *
                    tan(DEG2RAD(cg.refdef.fov_y * 0.5f)) / cg.refdef.height;
    radius = x * pp_boxWidth.value * 0.01f;
    height = (down + up) * pp_boxHeight.value * 0.01f;
    angle = pp_boxTurn.integer ? DEG2RAD(cent->lerpAngles[YAW]) : 0;
    if (n == 4) {
        angle += M_PI * 0.25f;
        radius *= 1.41421356f;
    }
    for (i = 0; i < n; ++i) {
        float a = angle + (2 * M_PI / n) * i;
        low[i][0] = cent->lerpOrigin[0] + radius * cos(a);
        low[i][1] = cent->lerpOrigin[1] + radius * sin(a);
        low[i][2] = cent->lerpOrigin[2] - down;
        if (pp_box.integer == 5) low[i][2] += 0.25f;
        VectorCopy(low[i], high[i]);
        high[i][2] += height;
    }
    if (pp_box.integer == 4 || pp_box.integer == 5)
        PP_Face(&box, low[0], low[1], low[2], low[3]);
    if (pp_box.integer == 4) PP_Face(&box, high[0], high[1], high[2], high[3]);
    for (i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        PP_Edge(&box, low[i], low[j]);
        if (pp_box.integer == 5) {
            high[i][2] = low[i][2] + height * 0.12f;
            PP_Edge(&box, low[i], high[i]);
            continue;
        }
        if (pp_box.integer == 4) PP_Face(&box, low[i], low[j], high[j], high[i]);
        PP_Edge(&box, high[i], high[j]);
        if (n == 4 || !(i & 3)) PP_Edge(&box, low[i], high[i]);
    }
    trap_R_AddPolysToScene(ppVisual.edge, 4, box.verts, box.count);
}

static void PP_StylePlayer(const centity_t *cent, refEntity_t *legs, refEntity_t *torso, refEntity_t *head) {
    refEntity_t *parts[] = {legs, torso, head};
    int i;
    qhandle_t material;
    if (cent->currentState.number == cg.snap->ps.clientNum ||
        cent->currentState.eType != ET_PLAYER ||
        (cent->currentState.eFlags & EF_DEAD) ||
        (cent->currentState.powerups & (1 << PW_INVIS)) ||
        (cgs.customSettings & 0x2000000)) return;
    if (pp_box.integer) PP_PlayerBox(cent);
    switch (pp_material.integer) {
        case 1: material = ppVisual.shaded; break;
        case 2: material = ppVisual.flat; break;
        case 3: material = ppVisual.toon; break;
        default: return;
    }
    if (!material) return;
    for (i = 0; i < (int)ARRAY_LEN(parts); ++i) {
        refEntity_t *part = parts[i];
        if (!pp_parts.integer) Color_UnpackScale(part, pp_modelColor.integer, 1);
        part->customShader = material;
        part->shaderRGBA[3] = material == ppVisual.flat ? 255 : pp_shade.integer * 255 / 100;
    }
}
