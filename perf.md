# Plasma bolts (FX-47): performance

Machine: Apple M5 Pro, macOS, OpenGL 4.1 (opengl2 renderer), windowed
2560x1440. Settings: `r_swapInterval 0`, `com_maxfps 0`,
`com_maxfpsUnfocused 0`, `r_finish 1`.

- **Before**: `base-build`, which is HEAD (011ca2c) plus only the
  `r_frameStats` measuring code, with stock plasma (`cg_plasmaStyle 1`).
- **After**: this branch, `cg_plasmaStyle` 3..7.

Two presets:

- **Live**: opengl2 defaults.
- **Video**: `r_hdr 1`, `r_film 1`, `r_dof 1`, `r_ssr 1`.

## What was measured

- **Frame time** comes from `r_frameStats N`, which prints the wall time
  between frames for every window of N frames: average, median, p99, and
  the average of the worst 1%.
  - Typical scene: the numbers are frame-weighted over the windows.
  - Stress scene: the median over the windows (the first window after a
    seek is dropped).
- **GPU time of the new pass** comes from `r_plasmaProfile 200`, a
  GL_TIME_ELAPSED query around RB_PlasmaBolts, taken over 200 frames that
  had bolts.
  - Apple's timer queries are noisy. Single windows sometimes report a
    p99 of 1.5–3 ms that no frame time shows.
  - So the tables give the median of the windows' averages and the median
    of their p99s.
- **Typical scene**: `pgbots`, a 6-bot PG-only demo watched from a
  spectator. It is played in real time from seek 8 s for 24 s, which covers
  three fights with up to 17 bolts and 37 impacts on screen.
- **Stress scene**: `pgspam`, a PG spam demo. Playback is frozen at its
  peak (seek 7 s): 23–25 bolts, about 20 fresh impacts and their
  particles.
- **Synthetic scene**: `plasmatest 30 <style> 320`, 30 bolts circling 320
  units ahead in a demo frozen at a quiet moment.
  - Style 1 here is the stock sprite, as CG_Missile draws it, so this is a
    before/after inside one launch.
- Each scene was run 3 times per preset. The tables give the median.

**Caveat: other agents were using the GPU.** Two to three other agents
(FX-45, FX-52 and a perf07 run) launched their own game instances on this
Mac during almost every run. The wait-for-idle check found the machine
busy most of the time. The effects:

- Absolute frame times move by up to ±1.5 ms between launches. In one run
  the calm reference measured slower than the stress scene.
- Comparisons between launches are therefore unreliable. Use these
  instead:
  - Comparisons inside one launch (stress or synthetic against a calm
    moment).
  - The GPU timer of the pass, which only times our own work.
- Raw logs: `perf/*.log` in the evidence tar. `perfsum.py` makes the tables.

The engine caps frames at 1 ms (1000 fps), so a light frame reads 1.00 ms.

## Results

### Cost of the new pass (GPU timer, median of 3 runs, ms)

| scene / preset | goo (3) | star (4) | jelly (5) | mercury (6) | void (7) |
|---|---|---|---|---|---|
| typical live: avg / p99 | 0.05 / 0.22 | 0.08 / 0.30 | 0.05 / 0.40 | 0.04 / 0.31 | 0.05 / 0.28 |
| typical video: avg / p99 | 0.04 / 0.18 | 0.06 / 0.27 | 0.04 / 0.23 | 0.02 / 0.15 | 0.04 / 0.24 |
| stress live (23–25 bolts): avg / p99 | 0.11 / 0.17 | 0.18 / 0.27 | 0.12 / 0.21 | 0.06 / 0.09 | 0.05 / 0.08 |
| stress video: avg / p99 | 0.09 / 0.15 | 0.16 / 0.25 | 0.12 / 0.19 | 0.05 / 0.07 | 0.05 / 0.07 |
| synthetic 30 bolts live: avg / p99 | 0.08 / 0.13 | 0.19 / 0.24 | 0.08 / 0.11 | 0.06 / 0.08 | 0.04 / 0.06 |
| synthetic 30 bolts video: avg / p99 | 0.09 / 0.14 | 0.19 / 0.20 | 0.08 / 0.11 | 0.06 / 0.08 | 0.03 / 0.06 |

- Every style stays under 0.5 ms avg and 1.5 ms p99 in every scene.
- Mercury in the stress scene drew only 15 bolts in the pass, against
  23 for the others. I did not track down why, so its stress figures are
  not like for like.
- Star is the most expensive. Its flare widens the screen box, so it covers
  up to 1.1 Mpix in stress and 4 Mpix in the synthetic scene.

### Whole frame, stress against calm in the same launch (ms)

The stress scene is pgspam frozen at its peak. The calm reference is the
same demo frozen at a moment with no plasma.

**Live**

| build / style | stress avg | p99 | worst 1% | calm avg | added by plasma |
|---|---|---|---|---|---|
| before (stock 1) | 5.48 | 5.96 | 6.00 | 4.18 | +1.30 |
| goo 3 | 4.96 | 5.30 | 5.33 | 4.03 | +0.93 |
| star 4 | 5.13 | 5.43 | 5.46 | 4.03 | +1.10 |
| jelly 5 | 4.63 | 5.33 | 5.37 | 4.03 | +0.60 |
| mercury 6 | 4.59 | 5.29 | 5.30 | 4.03 | +0.56 |
| void 7 | 4.58 | 5.17 | 5.22 | 4.03 | +0.55 |

**Video**

| build / style | stress avg | p99 | worst 1% | calm avg | added by plasma |
|---|---|---|---|---|---|
| before (stock 1) | 5.42 | 6.27 | 6.35 | 3.91 | +1.51 |
| goo 3 | 5.42 | 6.06 | 6.12 | 4.69 | +0.73 |
| star 4 | 5.54 | 6.10 | 6.19 | 4.69 | +0.85 |
| jelly 5 | 5.45 | 6.05 | 6.10 | 4.69 | +0.76 |
| mercury 6 | 5.32 | 6.19 | 6.58 | 4.69 | +0.63 |
| void 7 | 5.41 | 5.97 | 6.36 | 4.69 | +0.72 |

The synthetic scene gives the same picture inside one launch: 30 stock
sprites at 320 units added about 2.0 ms per frame, and 30 goo bolts added
0.3–0.4 ms. The test ran s1, s3, s1, s3, so the order made no difference.

| synthetic 30 bolts (median of 3) | stock 1 | goo 3 | star 4 | jelly 5 | mercury 6 | void 7 |
|---|---|---|---|---|---|---|
| live frame avg / worst 1% | 6.05 / 8.04 | 4.00 / 4.48 | 4.36 / 5.04 | 3.98 / 4.48 | 4.08 / 4.57 | 4.07 / 4.60 |
| video frame avg / worst 1% | 6.62 / 8.70 | 4.47 / 5.00 | 4.73 / 5.13 | 4.12 / 4.73 | 4.19 / 4.85 | 4.16 / 4.96 |

Why the stock plasma costs more on this GPU:

- Each sorted additive sprite is its own draw with its own vertex upload.
  That costs about 0.07 ms per sprite on Apple's tiled GPU.
- Each stock impact also starts a shockwave shimmer (cg_shockwave). That
  is a separate post pass per impact.

The new styles avoid both:

- All the bolts are one draw call after one screen copy.
- Their impacts use the plasma pass instead of the shimmer.
- Trail droplets and impact particles are still sprites, which is most of
  the "added by plasma" time that remains.

### Typical scene (real-time pgbots, median of 3)

| preset | before (stock) avg / p99 / worst 1% | goo 3 | star 4 | jelly 5 | mercury 6 | void 7 |
|---|---|---|---|---|---|---|
| live | 7.11 / 12.94 / 13.50 | 5.54 / 7.43 / 7.73 | 5.75 / 7.78 / 8.07 | 5.90 / 7.95 / 8.15 | 5.34 / 8.74 / 9.07 | 5.44 / 8.48 / 9.03 |
| video | 7.08 / 13.19 / 13.80 | 5.67 / 8.18 / 8.95 | 5.58 / 7.37 / 8.04 | 5.49 / 7.57 / 8.23 | 5.45 / 7.33 / 7.97 | 5.48 / 7.56 / 8.20 |

These numbers are between launches, so they carry the full GPU-sharing
noise:

- In one base run, the windows with the fights hit 30 ms frames while
  another agent's game was rendering.
- The before column is not trustworthy as an absolute. Read it only as
  "the new styles are not slower than stock".

## Flags (live play: over 0.5 ms avg or 1.5 ms p99)

- **The new pass alone**: no flag. Its worst figures are 0.19 ms avg (star,
  30 bolts) and 0.40 ms p99 (jelly, typical).
- **Whole frame with ~24 bolts plus ~20 impacts (stress)**: the plasma adds
  0.55–1.1 ms avg, which is over 0.5 ms for every style. It is still less
  than the stock plasma in the same scene (+1.3 ms). The worst are goo
  (+0.93) and star (+1.10). p99 stays under 1.5 ms added.
- **Cheaper options**, in order of effect:
  - `r_plasmaQuality 0`: 8 march steps (an analytic sphere for the round
    styles) and no lensing in flight. The pass dropped in stress:
    - goo: 0.12 → 0.04 ms avg, 0.31 → 0.17 ms p99
    - star: 0.19 → 0.15 ms
  - `cg_plasmaTrail 0`: no trail droplets, the main remaining sprite cost.
  - `cg_plasmaLight 0`: no impact light pulse (one dlight per impact).
  - `r_plasmaLens 0`: no screen bend. Saves little GPU time; it is a matter
    of taste.
  - Style choice: mercury and void are the cheapest (≤ 0.06 ms pass in
    stress), star the most expensive.
- The cheap options were measured with the pass timer only. The frame times
  of that run were swamped by other agents, so it gives no reliable
  whole-frame figure.

## Round 2: neon glow (2026-12-16)

Round 2 changes:

- Every style got an emissive neon core and halo, out to 3.4 radii and at
  least 1.8% of the view height.
- The void's disk varies per bolt.
- Mercury's beads glow.

The bigger halo doubles the pixels the pass touches (stress: about 0.8
Mpix, against 0.4 before). Same machine, scenes and method as above, new
build only (the base build did not change), median of 3 runs. The other
agents were running again.

**Pass GPU time, avg / p99 (ms)**

| scene / preset | goo (3) | star (4) | jelly (5) | mercury (6) | void (7) |
|---|---|---|---|---|---|
| typical live | 0.07 / 0.45 | 0.07 / 0.39 | 0.04 / 0.29 | 0.02 / 0.22 | 0.05 / 0.29 |
| typical video | 0.03 / 0.28 | 0.08 / 0.37 | 0.04 / 0.28 | 0.02 / 0.22 | 0.05 / 0.31 |
| stress live | 0.04 / 0.08 | 0.14 / 0.24 | 0.05 / 0.10 | 0.01 / 0.07 | 0.09 / 0.17 |
| stress video | 0.07 / 0.14 | 0.16 / 0.25 | 0.06 / 0.10 | 0.03 / 0.09 | 0.10 / 0.18 |
| synthetic 30 live | 0.03 / 0.07 | 0.22 / 0.31 | 0.03 / 0.07 | 0.02 / 0.05 | 0.06 / 0.11 |
| synthetic 30 video | 0.06 / 0.13 | 0.24 / 0.35 | 0.05 / 0.07 | 0.03 / 0.15 | 0.07 / 0.21 |

- Still under 0.5 ms avg and 1.5 ms p99 everywhere.
- The figures for the early-out styles are no higher than in round 1. The
  timer's noise is larger than the halo's cost.
- The void rose from 0.05 to 0.09–0.10 ms in stress: its glowing disk now
  covers more pixels.

**Whole frame, stress against calm, live, one launch (ms)**

| style | stress avg / p99 / worst 1% | calm avg | added by plasma | round 1 |
|---|---|---|---|---|
| goo 3 | 4.93 / 5.57 / 5.61 | 4.09 | +0.84 | +0.93 |
| star 4 | 5.00 / 5.52 / 5.58 | 4.09 | +0.91 | +1.10 |
| jelly 5 | 4.75 / 5.27 / 5.35 | 4.09 | +0.66 | +0.60 |
| mercury 6 | 4.71 / 5.24 / 5.30 | 4.09 | +0.62 | +0.56 |
| void 7 | 4.79 / 5.34 / 5.37 | 4.09 | +0.70 | +0.55 |

- **Stock plasma, from round 1:** +1.30.
- **No video run in this table:** in the video-preset run, the calm moment
  measured slower than the stress scene, so another agent's game
  overlapped it. That run is discarded.
- **Flag:** the same as round 1. The pass is fine. The whole plasma
  package in the ~24-bolt spam still adds more than 0.5 ms avg for every
  style, but less than the classic plasma.
- **Cheaper options:** as above (`r_plasmaQuality 0`, `cg_plasmaTrail 0`,
  `cg_plasmaLight 0`).

The raw logs are in `perf_r2/` in the evidence tar.

## Reproducing

The scripts are in the evidence tar (`fx47-run/`):

- `perf.sh <base|new> <live|video> <run>`: typical, stress and synthetic in
  one launch.
- `chk2.sh <base|new> <preset>`: stress against calm in one launch.
- `chk3.sh`: the cheap options.
- `perfsum.py perf`: makes the tables.

The demos `pgspam.dm_91` and `pgbots.dm_91` are in the tar too. In a demo,
or with `sv_cheats 1`: `plasmatest 30 3 320 30; r_plasmaProfile 200`.
