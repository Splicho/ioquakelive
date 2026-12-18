#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate the original ++ feedback tones from oscillators, without sample files."""

from math import exp, pi, sin, tanh
from pathlib import Path
from struct import pack
import wave


RATE = 44100
OUT = Path(__file__).resolve().parents[2] / "content/pak01/sound/feedback/pp"


def tone(hz, decay, gain=1, *, start=None, slide=5, delay=0):
    """A decaying partial, optionally gliding from a different pitch. Times in ms."""
    offset = (start - hz) * slide if start is not None else 0

    def sample(ms):
        t = ms - delay
        if t <= 0:
            return 0
        # Integrate the exponential pitch glide so there are no phase jumps.
        cycles = (hz * t + offset * (1 - exp(-t / slide))) / 1000
        return gain * sin(2 * pi * cycles) * exp(-t / decay) * min(1, t / 0.25)

    return sample


def chip(hz, decay, delay=0):
    # Band-limited odd harmonics for a short arcade blip.
    return [tone(hz * n, decay, 1 / n, delay=delay) for n in (1, 3, 5, 7)]


def write(name, duration, *partials, db=-8.5):
    count = round(RATE * duration / 1000)
    samples = [sum(part(i * 1000 / RATE) for part in partials) for i in range(count)]
    # Match the mixer's 50 ms reference window. Soft saturation preserves the
    # short attacks of multi-partial tones while reserving 1 dB of peak room.
    fade = min(count // 5, round(RATE * 0.006))
    for i in range(fade):
        samples[-1 - i] *= sin(pi * i / (2 * fade)) ** 2
    window = samples[:RATE // 20]
    target = len(window) * 10 ** (db / 10)
    lo, hi = 0, 16
    for _ in range(18):
        drive = (lo + hi) / 2
        if sum((0.89 * tanh(drive * x)) ** 2 for x in window) < target:
            lo = drive
        else:
            hi = drive
    # Remove DC without introducing a step at either end of the sound.
    output = [0.89 * tanh(drive * x) for x in samples]
    offset = 2 * sum(output) / (count - 1)
    pcm = [round(32767 * (x - offset * sin(pi * i / (count - 1)) ** 2))
           for i, x in enumerate(output)]
    with wave.open(str(OUT / (name + ".wav")), "wb") as out:
        out.setparams((1, 2, RATE, 0, "NONE", ""))
        out.writeframes(pack(f"<{count}h", *pcm))


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    write("pulse", 62, tone(960, 34), tone(1920, 9, 0.35), tone(480, 24, 0.25))
    write("perc808", 99, tone(176, 31, start=680, slide=6), tone(340, 22, 0.45, start=980),
          tone(2260, 2, 0.6), db=-7.5)
    write("click", 18, tone(1820, 4), tone(3190, 3, 0.65), tone(1060, 3, 0.44, delay=5))
    write("tick", 13, tone(3220, 4), tone(5190, 2, 0.7), db=-9.5)
    write("snap", 37, tone(650, 8), tone(950, 10, 0.8, delay=3),
          *(tone(1397 + i * i * 13, 7, 0.36, delay=(i % 5) * 0.7) for i in range(20)))
    write("clave", 54, tone(1430, 17, start=1490), tone(2240, 9, 0.37), tone(4170, 4, 0.6))
    write("rim", 49, tone(472, 11), tone(791, 15, 0.75), tone(1460, 7, 0.68),
          tone(3240, 4, 0.8, delay=1.1))
    write("wood", 84, tone(518, 24), tone(1510, 15, 0.56), tone(2880, 6, 0.37))
    write("pop", 41, tone(418, 13, start=1840, slide=3), tone(824, 7, 0.43, start=3220))
    write("bubble", 62, tone(1540, 18, start=330, slide=20), tone(3080, 9, 0.32, start=660, slide=20))
    write("retro", 79, *chip(784, 11), *chip(523, 16, 24))
    write("coin", 101, *chip(988, 10), tone(1480, 25, delay=22), tone(2960, 13, 0.34, delay=22))
    write("zap", 66, tone(150, 17, start=2480, slide=13), tone(300, 12, 0.5, start=4960, slide=13))
    write("blip", 34, tone(1110, 12, start=714, slide=3))
    write("ping", 101, tone(1320, 28), tone(1980, 12, 0.26), tone(2640, 13, 0.31))
    write("bell", 128, tone(1110, 40), tone(2259, 31, 0.51), tone(2890, 19, 0.4), tone(4540, 8, 0.3))
    write("glass", 93, tone(1880, 27), tone(2798, 24, 0.48), tone(4135, 11, 0.55), db=-9.5)
    write("chime", 145, tone(880, 33), tone(1320, 37, 0.7, delay=7), tone(1760, 34, 0.6, delay=14))
    write("metal", 73, tone(689, 17), tone(1173, 12, 0.82), tone(2815, 21, 0.54),
          tone(3634, 15, 0.69), tone(5438, 6, 0.45))
    write("thud", 71, tone(112, 18, start=335, slide=8), tone(355, 15, 0.65),
          tone(1050, 5, 0.45, start=1780), db=-7.5)


if __name__ == "__main__":
    main()
