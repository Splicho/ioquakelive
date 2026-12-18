// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef BG_HITBEEP_H
#define BG_HITBEEP_H

// Values 11..1034 are reserved for imported WAVs.
#define BG_PP_HIT_FIRST 1035
#define BG_PP_HIT_LAST 1054
#define BG_PP_HIT_FALLBACK 6

// A bank and a pitch within the bank. Keep UI preview and in-game playback
// on the same selection rules, including the single-pitch QC-2 variant.
typedef struct { int bank, pitch; } bgHitBeep_t;
static ID_INLINE bgHitBeep_t BG_HitBeep(int style, int tier, int damage) {
    bgHitBeep_t b = { -1, 0 };
    if (style >= 1 && style <= 3) {
        b.bank = 0;
        b.pitch = style == 1 ? 1 : style == 3 ? 3 - tier : tier;
    } else if (style >= 4 && style <= 9) {
        b.bank = 1 + (style - 4) / 2;
        b.pitch = (damage > 25) + (damage > 50) + (damage > 75);
        if (style & 1) b.pitch = 3 - b.pitch;
    } else if (style == 10) {
        b.bank = 3;
    }
    return b;
}

static ID_INLINE const char *BG_HitBeepFile(int bank, int pitch) {
    static const char *const sets[4][4] = {
        {"sound/feedback/hit0.ogg", "sound/feedback/hit1.ogg",
         "sound/feedback/hit2.ogg", "sound/feedback/hit3.ogg"},
        {"sound/feedback/hit25.wav", "sound/feedback/hit50.wav",
         "sound/feedback/hit75.wav", "sound/feedback/hit100.wav"},
        {"sound/feedback/hit25QC.wav", "sound/feedback/hit50QC.wav",
         "sound/feedback/hit75QC.wav", "sound/feedback/hit100QC.wav"},
        {"sound/feedback/damage_qc25.wav", "sound/feedback/damage_qc50.wav",
         "sound/feedback/damage_qc75.wav", "sound/feedback/damage_qc100.wav"}
    };
    return sets[bank][pitch];
}
#endif
