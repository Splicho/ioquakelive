// SPDX-License-Identifier: GPL-2.0-or-later
// Private to cg_draw.c. All handles are local to the active renderer.
#include "../game/bg_ppmedia.h"
static int ppFontMod, ppCrossMod, ppFontId;
static qhandle_t ppCrossShader;

void CG_PPResetMedia(void) {
    ppFontMod = ppCrossMod = ppFontId = -1;
    ppCrossShader = 0;
}

static qboolean PP_MediaAvailable(const char *path, const char *dir, const char *ext,
                                 const bgPPAsset_t *assets, int count) {
    int i;
    size_t n = strlen(dir);
    for (i = 0; i < count; i++)
        if (!Q_stricmp(path, assets[i].path)) return BG_PPFileSize(assets[i].path) > 0;
    return !Q_stricmpn(path, dir, n) && strlen(path) < MAX_QPATH &&
        !strpbrk(path + n, "/\\") && !strstr(path + n, "..") &&
        !Q_stricmp(COM_GetExtension(path), ext) && BG_PPFileSize(path) > 0;
}

static int PP_Font(void) {
    if (ppFontMod != pp_font.modificationCount) {
        ppFontMod = pp_font.modificationCount;
        // A server change can temporarily hide an otherwise valid font.
        // Use the game font this session without modifying the saved choice.
        ppFontId = PP_MediaAvailable(pp_font.string, "pp/fonts/", "ttf", bgPPFonts, ARRAY_LEN(bgPPFonts))
            ? trap_R_Font_Register(pp_font.string) : -1;
    }
    return ppFontId;
}

static qhandle_t PP_Crosshair(void) {
    if (ppCrossMod != pp_cross.modificationCount) {
        const char *path = pp_cross.string;
        ppCrossMod = pp_cross.modificationCount;
        if (!PP_MediaAvailable(path, "pp/cross/", "tga", bgPPReticles, ARRAY_LEN(bgPPReticles))) {
            const bgPPAsset_t *fallback = BG_PPReticleFallback(path);
            path = fallback && BG_PPFileSize(fallback->path) > 0 ? fallback->path : NULL;
        }
        ppCrossShader = path ? trap_R_RegisterShaderNoMip(path) : 0;
    }
    return ppCrossShader;
}
