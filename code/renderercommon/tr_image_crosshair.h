#ifndef TR_IMAGE_CROSSHAIR_H
#define TR_IMAGE_CROSSHAIR_H

#include "../qcommon/q_shared.h"

// Linear filtering spreads the tinted center into the translucent black ring.
// Keep the original texels and use nearest sampling for this stock image only.
static qboolean R_IsStockCrosshair11(const char* name, const byte* rgba, int width, int height) {
    uint32_t hash = 2166136261u;
    int i;

    // The stock shader requests a .tga, which resolves to the .png on disk.
    if (width != 64 || height != 64 ||
        (Q_stricmp(name, "gfx/2d/crosshair11.tga") && Q_stricmp(name, "gfx/2d/crosshair11.png") &&
         Q_stricmp(name, "gfx/2d/crosshair11"))) {
        return qfalse;
    }

    // Match the original decoded RGBA (FNV-1a) to preserve custom replacements.
    for (i = 0; i < width * height * 4; i++) {
        hash = (hash ^ rgba[i]) * 16777619u;
    }
    return (qboolean)(hash == 0x1c892b9eu);
}

#endif
