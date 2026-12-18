// SPDX-License-Identifier: GPL-2.0-or-later
// Native map styling for the ++ settings. Included by the three BSP loaders.
// The world, shaders and VBOs all have the same lifetime. Apply before batching.

static int R_PPFogDensity(void) {
    int density;
    if (!ri.Cvar_VariableIntegerValue("pp_fog")) return 0;
    density = ri.Cvar_VariableIntegerValue("pp_fogDensity");
    return density < 0 ? 0 : density > 100 ? 100 : density;
}

// Append a volume after the BSP volumes so local fog always takes priority.
// The loader reserves one slot. Keep the original count during BSP validation.
static int R_PPWorldFog(world_t *world) {
    int i, density = R_PPFogDensity();
    unsigned color;
    fog_t *fog;

    if (!density) return 0;
    // All three draw sort keys have a five bit fog index, including zero.
    if (world->numfogs >= 32) {
        ri.Printf(PRINT_WARNING, "++ fog disabled: no free fog index on this map\n");
        return 0;
    }
    fog = &world->fogs[world->numfogs];
    Com_Memset(fog, 0, sizeof(*fog));
    color = ri.Cvar_VariableIntegerValue("pp_fogColor");
    for (i = 0; i < 3; ++i) {
        fog->bounds[0][i] = -1048576;
        fog->bounds[1][i] = 1048576;
        fog->parms.color[i] = ((color >> (24 - 8*i)) & 255) / 255.0f;
    }
#ifdef PP_BSP_GL2
    fog->colorInt = ColorBytes4(fog->parms.color[0], fog->parms.color[1], fog->parms.color[2], 1);
#else
    for (i = 0; i < 3; ++i) {
        fog->colorInt.rgba[i] = (byte)(fog->parms.color[i] * tr.identityLight * 255.0f);
        fog->color[i] = fog->colorInt.rgba[i] / 255.0f;
    }
    fog->colorInt.rgba[3] = 255;
    fog->color[3] = 1.0f;
#endif
    // Match ++ at 90% opacity (90000 / density units). Native fog uses
    // sqrt(distance / depthForOpaque) instead of the old GL_EXP2 equation.
    fog->parms.depthForOpaque = 90000.0f / (0.81f * density);
    fog->tcScale = 1.0f / (8 * fog->parms.depthForOpaque);
    return world->numfogs++;
}

static image_t *R_PPWallImage(void) {
    unsigned color = ri.Cvar_VariableIntegerValue("pp_wallColor");
    byte pixels[8 * 8][4];
    int i;
    for (i = 0; i < 8 * 8; ++i) {
        pixels[i][0] = (byte)(color >> 24);
        pixels[i][1] = (byte)(color >> 16);
        pixels[i][2] = (byte)(color >> 8);
        pixels[i][3] = 255;
    }
#ifdef PP_BSP_GL2
    return R_CreateImage("*ppwall", (byte *)pixels, 8, 8, IMGTYPE_COLORALPHA,
                         IMGFLAG_NOLIGHTSCALE | IMGFLAG_NO_COMPRESSION, 0);
#else
    return R_CreateImage("*ppwall", NULL, (byte *)pixels, 8, 8,
                         IMGFLAG_NOLIGHTSCALE | IMGFLAG_NO_COMPRESSION);
#endif
}

static qboolean R_PPPlainSurface(const shader_t *sh) {
    int i;
    if (sh->defaultShader || sh->isSky || sh->sort != SS_OPAQUE || sh->numDeforms ||
        sh->cullType != CT_FRONT_SIDED || sh->polygonOffset || sh->numUnfoggedPasses <= 0)
        return qfalse;
    if (sh->lightmapIndex < 0 && sh->lightmapIndex != LIGHTMAP_BY_VERTEX &&
        sh->lightmapIndex != LIGHTMAP_WHITEIMAGE) return qfalse;
    if (sh->surfaceFlags & (SURF_SKY | SURF_NODRAW | SURF_ALPHASHADOW | SURF_SKIP)) return qfalse;
    if (sh->explicitlyDefined) {
        // Keep effects, lamps, moving surfaces and cutout grates intact.
        if (sh->surfaceFlags & (SURF_NODAMAGE | SURF_NOMARKS | SURF_NOLIGHTMAP | SURF_NONSOLID))
            return qfalse;
        if (!Q_stricmpn(sh->name, "textures/sfx/", 13) ||
            !Q_stricmpn(sh->name, "textures/common/", 16) ||
            !Q_stricmpn(sh->name, "models/", 7) || Q_stristr(sh->name, "light") ||
            Q_stristr(sh->name, "lamp")) return qfalse;
        for (i = 0; i < sh->numUnfoggedPasses; ++i) {
            if (!sh->stages[i] || (sh->stages[i]->stateBits & GLS_ATEST_BITS)) return qfalse;
        }
    }
    return qtrue;
}

static void R_PPStyleWorld(world_t *world) {
    int i, changed = 0, fog = R_PPWorldFog(world);
    image_t *wall = ri.Cvar_VariableIntegerValue("pp_map") ? R_PPWallImage() : NULL;
    if (!wall && !fog) return;
    for (i = 0; i < world->numsurfaces; ++i) {
        msurface_t *surface = &world->surfaces[i];
        shader_t *sh = surface->shader;
        if (!surface->data || !sh || sh->isSky) continue;
        if (*surface->data != SF_FACE && *surface->data != SF_GRID &&
            *surface->data != SF_TRIANGLES) continue;
        if (!surface->fogIndex) surface->fogIndex = fog;
        if (wall && R_PPPlainSurface(sh)) {
            // The shader registry keys by name and lightmap, so all surfaces
            // using a given lightmap share one new material.
            qhandle_t handle = RE_RegisterShaderFromImage("*ppwall", sh->lightmapIndex, wall, qfalse);
            if (handle) {
                surface->shader = R_GetShaderByHandle(handle);
                ++changed;
            }
        }
    }
    ri.Printf(PRINT_ALL, "++ world: %d plain surfaces, fog volume %d\n", changed, fog);
}
