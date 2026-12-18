// SPDX-License-Identifier: GPL-2.0-or-later
#include "../code/client/pp_hitgain.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    short pcm[4411] = {0}, copy[4411];
    PP_LevelHitBeep(pcm, 4411, 44100);
    for (int i = 0; i < 4411; ++i) assert(pcm[i] == 0);

    // Surround quiet alternating samples with silence. A whole-file average
    // would overamplify this short cue. Peak-limited content keeps its sign.
    for (int i = 1024; i < 3229; ++i) pcm[i] = i % 2 ? -2000 : 2000;
    PP_LevelHitBeep(pcm, 4411, 44100);
    for (int i = 0; i < 4411; ++i)
        assert(pcm[i] == ((i < 1024 || i >= 3229) ? 0 : (i % 2 ? -13045 : 13045)));

    // Two isolated full-scale peaks around a block boundary, plus a short
    // final block. Quiet parts should still rise, peaks must never wrap.
    for (int i = 0; i < 4411; ++i) pcm[i] = 1000;
    pcm[87] = -32768;
    pcm[88] = pcm[4410] = 32767;
    PP_LevelHitBeep(pcm, 4411, 44100);
    assert(pcm[87] <= -32760 && pcm[88] >= 32760 && pcm[4410] >= 32760);
    assert(pcm[2000] > 9000);
    for (int i = 0; i < 4411; ++i) assert(i == 87 || pcm[i] > 0);

    for (int i = 0; i < 4411; ++i) pcm[i] = i % 2 ? -32768 : 32767;
    memcpy(copy, pcm, sizeof(pcm));
    PP_LevelHitBeep(pcm, 4411, 48000);
    assert(!memcmp(copy, pcm, sizeof(pcm)));
    pcm[0] = -10;
    PP_LevelHitBeep(pcm, 1, 44100);
    assert(pcm[0] == -160 && pcm[1] == -32768);
    puts("PASS imported hitbeep gain, silence, transients, loud cues and 24 dB boost limit");
    return 0;
}
