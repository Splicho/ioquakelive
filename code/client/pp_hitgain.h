// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef PP_HITGAIN_H
#define PP_HITGAIN_H

#include <math.h>
#include <stdint.h>

// Gain for one short interval, limited so the original peaks fit in 16 bits.
static float PP_BlockGain(const short *pcm, int count, float gain) {
    int peak = 0;
    for (int i = 0; i < count; ++i) {
        int v = pcm[i];
        if (v < 0) v = -v;
        if (v > peak) peak = v;
    }
    return peak * gain > 32766 ? 32766.0f / peak : gain;
}

// Called once at sample load for imported mono WAVs. Aim for the loudest
// 50 ms of a stock beep (~ -8 dBFS RMS), ignoring silence around the cue.
// Keep loud files unchanged and limit the boost to 24 dB for very quiet cues.
static void PP_LevelHitBeep(short *pcm, int count, int rate) {
    int window = rate / 20, block = rate / 1000;
    uint64_t energy = 0, loudest = 0;
    float gain, current, previous;
    if (count <= 0 || block <= 0) return;
    if (window > count) window = count;
    for (int i = 0; i < count; ++i) {
        energy += pcm[i] * pcm[i];
        if (i >= window) energy -= pcm[i-window] * pcm[i-window];
        if (energy > loudest) loudest = energy;
    }
    if (!loudest) return;
    gain = 13045.0 / sqrt((double)loudest / window);
    if (gain <= 1) return;
    if (gain > 16) gain = 16;

    // Ramp the gain down before a transient and back up after it. Both
    // endpoints of each ramp respect that block's peak. No clipped peaks,
    // added lookahead delay, or per-frame work in the mixer.
    previous = current = PP_BlockGain(pcm, count < block ? count : block, gain);
    while (count > 0) {
        int n = count < block ? count : block;
        int remaining = count - n;
        float next = PP_BlockGain(pcm + n, remaining < block ? remaining : block, gain);
        float start = previous < current ? previous : current;
        float end = next < current ? next : current;
        for (int i = 0; i < n; ++i)
            pcm[i] = (short)(pcm[i] * (start + (end - start) * i / n));
        previous = current;
        current = next;
        pcm += n;
        count = remaining;
    }
}

#endif
