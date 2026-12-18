// SPDX-License-Identifier: GPL-2.0-or-later
#include "../game/bg_hitlibrary.h"
#include "../game/bg_ppmedia.h"
static const stOption_t ppPages[] = {
    {"Performance","0"}, {"Network","1"}, {"Players","2"}, {"Map & beam","3"}
};
static const stOption_t ppPacingOpts[] = {
    {"Stock","0"}, {"Grid only","1"}, {"Paced","2"}, {"Late input","3"}
};
static const stOption_t ppFPSDisplay[] = {
    {"Off","0"}, {"FPS","1"}, {"FPS + frame time","2"}, {"FPS + lows","3"}, {"Full statistics","4"}
};
static const stOption_t ppPorts[] = {{"Off","0"},{"Measure only","1"},{"Try and verify","2"}};
static const stOption_t ppHits[] = {{"Game","0"},{"Exact","1"},{"Client side","2"},{"Server","3"}};
static const stOption_t ppMaterials[] = {{"Game","0"},{"Shaded","1"},{"Flat","2"},{"Two-tone","3"}};
static const stOption_t ppBoxes[] = {{"Off","0"},{"Box","1"},{"Corners","2"},{"Cylinder","3"},{"Glass","4"},{"Floor","5"}};
static const stOption_t ppBeams[] = {{"Game","0"},{"Off","1"},{"Wide","2"},{"Thin","3"},{"Custom","4"}};
static const stOption_t ppAccuracyOpts[] = {{"Off","0"},{"Client","1"},{"Server","2"},{"Both","3"}};
static const stOption_t ppRefresh[] = {{"Select...","0"},{"Apply","1"}};
#define PP_MAX_FONTS 1024
#define PP_MAX_CROSSES 256
static stOption_t ppFonts[PP_MAX_FONTS + 1 + ARRAY_LEN(bgPPFonts)];
static stOption_t ppCrosses[PP_MAX_CROSSES + 1 + ARRAY_LEN(bgPPReticles)];
static stOption_t ppSounds[BG_HIT_FIRST + BG_HIT_MAX_FILES + ARRAY_LEN(bgPPTones)];
