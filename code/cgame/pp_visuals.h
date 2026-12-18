// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef CG_PP_VISUALS_H
#define CG_PP_VISUALS_H

// The normal decal clipper remains authoritative. If a projection exceeds
// these limits, draw it normally this frame and skip caching it.
typedef struct {
    int count;
    byte sizes[24];
    polyVert_t verts[96];
} ppDecal_t;

void CG_PPShadowMark(const vec3_t origin, const vec3_t normal, float yaw, float fade, ppDecal_t *cache);
void CG_PPDrawBeam(const vec3_t start, const vec3_t end);

#endif
