// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef BG_PPMEDIA_H
#define BG_PPMEDIA_H
#include "bg_hitbeep.h"

// First-party choices have fixed paths and IDs, independent of which imports
// the current game can read. Append new tones to retain archived selections.
typedef struct { const char *label, *path; } bgPPAsset_t;
#define PP_TONE(name, file) {"++ " name, "sound/feedback/pp/" file ".wav"}
static const bgPPAsset_t bgPPTones[] = {
    PP_TONE("Pulse", "pulse"),        PP_TONE("808 Perc", "perc808"),
    PP_TONE("Click", "click"),        PP_TONE("Tick", "tick"),
    PP_TONE("Snap", "snap"),          PP_TONE("Clave", "clave"),
    PP_TONE("Rim", "rim"),            PP_TONE("Woodblock", "wood"),
    PP_TONE("Pop", "pop"),            PP_TONE("Bubble", "bubble"),
    PP_TONE("Retro", "retro"),        PP_TONE("Coin", "coin"),
    PP_TONE("Zap", "zap"),            PP_TONE("Blip", "blip"),
    PP_TONE("Ping", "ping"),          PP_TONE("Bright Bell", "bell"),
    PP_TONE("Glass", "glass"),        PP_TONE("Chime", "chime"),
    PP_TONE("Metal", "metal"),        PP_TONE("Thud", "thud")
};
#undef PP_TONE
typedef char bgPPToneCountCheck[(BG_PP_HIT_LAST - BG_PP_HIT_FIRST + 1 == ARRAY_LEN(bgPPTones)) ? 1 : -1];

#define PP_RETICLE(name, file) {"++ " name, "gfx/pp/" file ".tga"}
static const bgPPAsset_t bgPPReticles[] = {
    PP_RETICLE("Dot", "dot"),               PP_RETICLE("Outlined Dot", "dotoutline"),
    PP_RETICLE("Square", "square"),         PP_RETICLE("Diamond", "diamond"),
    PP_RETICLE("Diamond Dot", "diamonddot"),PP_RETICLE("Ring", "ring"),
    PP_RETICLE("Open Circle", "circleopen"),PP_RETICLE("Bullseye", "bullseye"),
    PP_RETICLE("Box Dot", "boxdot"),        PP_RETICLE("Big Plus", "bigplus"),
    PP_RETICLE("Plus Dot", "plusdot"),      PP_RETICLE("Split Plus", "splitplus"),
    PP_RETICLE("Thin Plus", "thinplus"),    PP_RETICLE("Outlined Plus", "plusoutline"),
    PP_RETICLE("X", "x"),                   PP_RETICLE("X Dot", "xdot"),
    PP_RETICLE("Brackets", "brackets"),     PP_RETICLE("Corners", "corners"),
    PP_RETICLE("Corner Dot", "cornerdot"),  PP_RETICLE("Chevron", "chevron"),
    PP_RETICLE("Triangle", "triangle"),     PP_RETICLE("T", "tee"),
    PP_RETICLE("T Dot", "teedot"),          PP_RETICLE("Arc", "arc"),
    PP_RETICLE("Wings", "wings"),           PP_RETICLE("Compass", "compass"),
    PP_RETICLE("Petals", "petals"),         PP_RETICLE("Halo", "halo")
};
#undef PP_RETICLE

static const bgPPAsset_t bgPPFonts[] = {
    {"Barlow", "fonts/Barlow-Regular.ttf"},
    {"Barlow Bold", "fonts/Barlow-Bold.ttf"},
    {"Liberation Sans", "fonts/LiberationSans-Regular.ttf"}
};

// A metadata-only query can see files the active server doesn't allow.
// Open through the normal game filesystem before using any cached handle.
static ID_INLINE int BG_PPFileSize(const char *path) {
    fileHandle_t file = 0;
    int bytes = trap_FS_FOpenFile(path, &file, FS_READ);
    if (!file) return -1;
    trap_FS_FCloseFile(file);
    return bytes;
}

static ID_INLINE const bgPPAsset_t *BG_PPReticleFallback(const char *path) {
    int i;
    if (Q_stricmpn(path, "pp/cross/", 9)) return NULL;
    for (i = 0; i < ARRAY_LEN(bgPPReticles); i++)
        if (!Q_stricmp(path + 9, bgPPReticles[i].path + sizeof("gfx/pp/") - 1))
            return &bgPPReticles[i];
    return NULL;
}
#endif
