/*
===========================================================================
Copyright (C) 2026 OpenQL contributors

This file is part of OpenQL source code.

OpenQL source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

OpenQL source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with OpenQL source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/*
Lens flares and lens dirt (FX-40): the light that bounces around inside the
camera when it faces something very bright, a rocket going off close by or
the sun.

Quake Live's bloom (tr_qlpost.c, r_enableBloom) cannot feed this.  It runs
after the whole post process chain, on the tone mapped and graded 8 bit
image: its half resolution bright pass has lost the HDR energy and comes too
late to be composited before the tone mapping (and it is off by default).
So this keeps its own small chain, built the same way (a bright pass, then
downsamples), all of it at a quarter of the resolution or less:

  bright     1/4    the brightest pixels: the scene times the exposure the
                    tone mapping is about to apply, through a soft threshold
                    (r_lensFlareThreshold); 16 pixels per texel.  Plus the
                    map's sun (r_lensFlareSun)
  down       1/8 .. 1/64, halved four times, a small tent blur each time
  energy     32x18  how much bright light reaches each part of the lens:
                    every 1/64 texel under a wide, heavy tailed kernel; its
                    alpha holds the mean brightness of the whole image
  ghosts     1/4    five ghosts, the bright image scaled through the centre
                    of the view (four mirrored to the other side, one between
                    the light and the centre), tinted like lens coatings and
                    split a little by colour, out of focus (the 1/16 image
                    through a small four tap kernel, wider for the large
                    ones); a halo ring from 1/32; a soft glare around each
                    light from 1/8.  A screen bright all over dims them, so a
                    blast that fills the view does not copy itself in slabs
  composite  full   ghosts * r_lensFlareStrength + dirt * light * r_lensDirt
                    (+ the sun's own glare), added to the scene before the
                    exposure and tone mapping

Most skies do not draw the sun: the light of q3map_sun comes from a
direction, not from a bright spot in the sky box (cliffside's sky peaks at
0.69).  So the bright pass adds the map's sun itself, a small disc six times
as bright as white, wherever the sky is visible in the sun's direction (the
sky is drawn at the far plane, so a wall or a player in front of the sun
hides it, pixel by pixel), and the composite draws its blown out core and
glow and lets it light the dirt around it.  Nothing is added with
r_fastsky, where no sky is drawn.

The dirt is a texture made here, at first use, from a fixed seed: dust
specks of many sizes (the larger ones out of focus, with a brighter rim),
greasy smudges and wipe marks, and a faint film.  The energy lights it, so it
only shows while something bright is in view, most around the bright thing
and in the colour of its light.

The lens is added after the temporal anti-aliasing has resolved the frame
(and kept its history), so it never enters that history.

Everything here is private: programs, targets and texture units 7 and up.
Nothing is made, and no pass runs, until r_lensFlare or r_lensDirt is set.
r_lensFlareProfile N times the passes with GPU timer queries.
*/

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif

extern const char* fallbackShader_lensflare_vp;
extern const char* fallbackShader_lensflare_fp;

cvar_t* r_lensFlare;
cvar_t* r_lensFlareStrength;
cvar_t* r_lensFlareThreshold;
cvar_t* r_lensFlareSun;
cvar_t* r_lensDirt;
cvar_t* r_lensFlareDebug;
cvar_t* r_lensFlareProfile;

enum {
    LFU_SOURCE,
    LFU_HALO,
    LFU_ENERGY,
    LFU_DIRT,
    LFU_DEPTH,
    LFU_BLUR,
    LFU_LEVELS,
    LFU_SOURCERECT,
    LFU_SOURCETEXEL,
    LFU_HALORECT,
    LFU_BLURRECT,
    LFU_DIRTSCALE,
    LFU_SUNCOLOR,
    LFU_SUNPARAMS,
    LFU_DEPTHRECT,
    LFU_PARAMS,
    LFU_PARAMS2,
    LFU_TONE,
    LFU_COUNT
};

static const char* lfUniformNames[LFU_COUNT] = {
    "u_Source",   "u_Halo",     "u_Energy",    "u_Dirt",     "u_Depth",     "u_Blur",      "u_Levels", "u_SourceRect",
    "u_SourceTexel", "u_HaloRect", "u_BlurRect", "u_DirtScale", "u_SunColor", "u_SunParams", "u_DepthRect", "u_Params",
    "u_Params2",  "u_Tone"};

// texture units: 7 and up are private to the effects that use them
enum {
    LFTMU_SOURCE = 7,
    LFTMU_HALO,
    LFTMU_ENERGY,
    LFTMU_DIRT,
    LFTMU_DEPTH,
    LFTMU_BLUR,
    // the tone mapping's levels (its exposure), read by the bright pass and
    // the composite, which do not read the halo image: they share its unit,
    // so the lens stays on 7 to 12 (13 is the dynamic light shadows')
    LFTMU_LEVELS = LFTMU_HALO
};

typedef struct {
    GLuint program;
    GLint loc[LFU_COUNT];
} lfProgram_t;

typedef struct {
    GLuint tex;
    FBO_t fbo;
} lfTarget_t;

enum {
    LFT_BRIGHT,
    LFT_DOWN8,
    LFT_DOWN16,
    LFT_DOWN32,
    LFT_DOWN64,
    LFT_ENERGY,
    LFT_GHOSTS,
    LFT_COUNT
};

// how much smaller than the screen each target is; the energy has a fixed size
static const int lfDivisors[LFT_COUNT] = {4, 8, 16, 32, 64, 0, 4};

#define LF_ENERGY_W 32
#define LF_ENERGY_H 18

// the dirt texture: 16:9, mapped to cover the view without stretching
#define LF_DIRT_W 768
#define LF_DIRT_H 432

// the bright pass starts to count a pixel this far below the threshold
#define LF_KNEE 0.15f
// the automatic threshold (r_lensFlareThreshold 0), in units of white on
// screen after the exposure: an 8 bit scene holds nothing brighter than
// white.  In HDR without tone mapping the plain exposure (r_cameraExposure
// 1, a stop over) pushes bright skies past white (cliffside's to about
// 1.2) and blasts further (1.5 to 2).  With r_toneMap the filmic curve
// reaches white at 1 and the exposure follows the scene, so the same
// things sit lower: under the cine preset cliffside's sky about 0.45 (0.6
// at the darkest auto exposure), the floor lit by a blast 0.5 to 0.6, blast
// cores 0.6 to 0.8 and more (measured on Titan, FX-40)
#define LF_THRESHOLD_LDR 0.9f
#define LF_THRESHOLD_HDR 1.5f
#define LF_THRESHOLD_TONEMAP 0.7f
// the map's sun as a flare source: its radius in view heights (a little
// over a degree) and its brightness, in units of white on screen
#define LF_SUN_RADIUS 0.02f
#define LF_SUN_BRIGHTNESS 6.0f
// how strongly the sun lights the dirt around it, falling off over about a
// third of the view height
#define LF_SUN_DIRT 1.8f
// the halo ring, in view heights, and how far its colours (and those of the ghosts) part
#define LF_HALO_RADIUS 0.42f
#define LF_HALO_WEIGHT 0.2f
// the soft glare around each light, part of the flares
#define LF_GLARE 0.12f
// how much a screen that is bright all over (mean brightness of the bright
// pass) dims the ghosts and the dirt: 1 / (1 + norm * mean)
#define LF_GHOST_NORM 20.0f
#define LF_DIRT_NORM 3.0f
#define LF_CHROMA 0.03f
// lens scatter for the dirt: the kernel radius in view heights, and how
// quickly bright light saturates the dirt (1 - exp(-gain * energy))
#define LF_ENERGY_RADIUS 0.18f
#define LF_DIRT_GAIN 24.0f

#define LF_QUERIES 4
#define LF_SAMPLES 512

static struct {
    qboolean glTried, glFailed, targetsFailed, warnedTarget;

    lfProgram_t bright, down, energy, ghosts, composite;
    GLuint vao;
    GLuint dirt;

    lfTarget_t targets[LFT_COUNT];
    int width, height;

    // GPU timer
    GLuint queries[LF_QUERIES];
    qboolean queryPending[LF_QUERIES];
    int queryIndex;
    float samples[LF_SAMPLES];
    int numSamples;
    qboolean lastFlares;
    float lastDirt;
} lf;

void R_LensFlareInit(void) {
    r_lensFlare = ri.Cvar_Get("r_lensFlare", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lensFlare,
                           "Lens flares: ghosts of the brightest things on screen (explosions, the sun) mirrored through the centre\n"
                           "of the view, with a halo ring.  0 off, 1 always, 2 only while a demo is playing (the lens dirt too).\n"
                           "Needs the scene render target, made at renderer start: set it (or r_lensDirt), then vid_restart.");

    r_lensFlareStrength = ri.Cvar_Get("r_lensFlareStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lensFlareStrength, "Brightness of the lens flare ghosts and halo, 0 to 4.");

    r_lensFlareThreshold = ri.Cvar_Get("r_lensFlareThreshold", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lensFlareThreshold,
                           "How bright a pixel must be, after the exposure, to make flares and light the lens dirt, 0.1 to 8;\n"
                           "1 is white on screen.  0: automatic, 0.9 without r_hdr (nothing is brighter than white), 0.7 with\n"
                           "r_hdr and r_toneMap (1 is the tone curve's white, which a blast core nears and a bright sky does\n"
                           "not), 1.5 with r_hdr alone (a sky pushed past white by the exposure stays out, blasts stay in).");

    r_lensFlareSun = ri.Cvar_Get("r_lensFlareSun", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lensFlareSun,
                           "Brightness of the map's sun (q3map_sun) as a source of lens flares and dirt light, 0 to 4.\n"
                           "Most skies do not draw the sun, so it is added where the sky is visible in its direction.\n"
                           "0: only what is on screen.");

    r_lensDirt = ri.Cvar_Get("r_lensDirt", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_lensDirt,
                           "Lens dirt: dust and smudges on the lens that light up when something bright is in view, 0 to 4.\n"
                           "0 off.  Works without r_lensFlare; with r_lensFlare 2 it shows only while a demo is playing.\n"
                           "Like r_lensFlare, it needs a vid_restart after it is first set.");

    r_lensFlareDebug = ri.Cvar_Get("r_lensFlareDebug", "0", CVAR_TEMP | CVAR_CHEAT);
    ri.Cvar_SetDescription(r_lensFlareDebug, "1: show only the lens flares and dirt, over black.  2: show the bright pass that makes them.");

    r_lensFlareProfile = ri.Cvar_Get("r_lensFlareProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_lensFlareProfile, "Measure the GPU time of the lens flare and dirt passes and print it every N frames.");
}

/*
Whether the lens wants the scene render target made at renderer start.
*/
qboolean R_LensFlareWanted(void) {
    return (r_lensFlare && r_lensFlare->integer) || (r_lensDirt && r_lensDirt->value > 0.0f);
}

static GLuint LF_Compile(GLenum type, const char* header, const char* source, const char* name) {
    GLuint shader = qglCreateShader(type);
    const GLchar* strings[2];
    GLint status = 0;

    strings[0] = header;
    strings[1] = source;
    qglShaderSource(shader, 2, strings, NULL);
    qglCompileShader(shader);
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetShaderInfoLog(shader, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "lens flare shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean LF_Link(lfProgram_t* p, const char* name, const char* defines) {
    char header[256];
    GLuint vs, fs;
    GLint status = 0;
    int i;

    Com_Memset(p, 0, sizeof(*p));
    Com_sprintf(header, sizeof(header), "#version 150\n%s", defines);

    vs = LF_Compile(GL_VERTEX_SHADER, header, fallbackShader_lensflare_vp, name);
    if (!vs)
        return qfalse;
    fs = LF_Compile(GL_FRAGMENT_SHADER, header, fallbackShader_lensflare_fp, name);
    if (!fs) {
        qglDeleteShader(vs);
        return qfalse;
    }

    p->program = qglCreateProgram();
    qglAttachShader(p->program, vs);
    qglAttachShader(p->program, fs);
    qglLinkProgram(p->program);
    qglDetachShader(p->program, vs);
    qglDetachShader(p->program, fs);
    qglDeleteShader(vs);
    qglDeleteShader(fs);

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "lens flare program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < LFU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, lfUniformNames[i]);

    // samplers keep fixed units for the life of the program
    GL_UseProgram(p->program);
    if (p->loc[LFU_SOURCE] >= 0)
        qglUniform1i(p->loc[LFU_SOURCE], LFTMU_SOURCE);
    if (p->loc[LFU_HALO] >= 0)
        qglUniform1i(p->loc[LFU_HALO], LFTMU_HALO);
    if (p->loc[LFU_ENERGY] >= 0)
        qglUniform1i(p->loc[LFU_ENERGY], LFTMU_ENERGY);
    if (p->loc[LFU_DIRT] >= 0)
        qglUniform1i(p->loc[LFU_DIRT], LFTMU_DIRT);
    if (p->loc[LFU_DEPTH] >= 0)
        qglUniform1i(p->loc[LFU_DEPTH], LFTMU_DEPTH);
    if (p->loc[LFU_BLUR] >= 0)
        qglUniform1i(p->loc[LFU_BLUR], LFTMU_BLUR);
    if (p->loc[LFU_LEVELS] >= 0)
        qglUniform1i(p->loc[LFU_LEVELS], LFTMU_LEVELS);

    return qtrue;
}

static void LF_DeleteProgram(lfProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void LF_SetVec4(const lfProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void LF_Bind(int unit, GLuint tex) {
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, tex);
}

/*
The lens dirt, made on the CPU from a fixed seed: the same lens every run.
*/
static unsigned int LF_Random(unsigned int* seed) {
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static float LF_Frand(unsigned int* seed) {
    return (LF_Random(seed) & 0xffffff) / 16777216.0f;
}

#define LF_LATTICE 64

static float lfLattice[LF_LATTICE][LF_LATTICE];

// smooth value noise that repeats every LF_LATTICE units
static float LF_Noise(float x, float y) {
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float fx = x - xi, fy = y - yi, a, b;
    int x0 = xi & (LF_LATTICE - 1), y0 = yi & (LF_LATTICE - 1);
    int x1 = (x0 + 1) & (LF_LATTICE - 1), y1 = (y0 + 1) & (LF_LATTICE - 1);

    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    a = lfLattice[y0][x0] + (lfLattice[y0][x1] - lfLattice[y0][x0]) * fx;
    b = lfLattice[y1][x0] + (lfLattice[y1][x1] - lfLattice[y1][x0]) * fx;
    return a + (b - a) * fy;
}

static float LF_Fbm(float x, float y) {
    return 0.5f * LF_Noise(x, y) + 0.25f * LF_Noise(x * 2.03f + 17.0f, y * 2.03f + 5.0f) +
           0.125f * LF_Noise(x * 4.11f + 3.0f, y * 4.11f + 29.0f) + 0.125f * LF_Noise(x * 8.27f + 41.0f, y * 8.27f + 11.0f);
}

static float LF_Smoothstep(float e0, float e1, float x) {
    float t = Com_Clamp(0.0f, 1.0f, (x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}

static void LF_Tint(unsigned int* seed, vec3_t tint) {
    // most dust is grey; some warm (grease, pollen), some cool
    float r = LF_Frand(seed);

    if (r < 0.25f)
        VectorSet(tint, 1.0f, 0.93f, 0.80f);
    else if (r < 0.4f)
        VectorSet(tint, 0.86f, 0.94f, 1.0f);
    else
        VectorSet(tint, 1.0f, 1.0f, 1.0f);
}

/*
A round speck of dust, out of focus: a soft disc, its edge softer the
smaller it is, and for the larger ones a brighter rim (rim 0..1).
*/
static void LF_Speck(float* img, float cx, float cy, float r, float amount, float rim, const vec3_t tint) {
    int x0 = MAX(0, (int)(cx - r - 2.0f)), x1 = MIN(LF_DIRT_W - 1, (int)(cx + r + 2.0f));
    int y0 = MAX(0, (int)(cy - r - 2.0f)), y1 = MIN(LF_DIRT_H - 1, (int)(cy + r + 2.0f));
    float soft = MIN(0.6f, 0.12f + 1.2f / r);
    int x, y;

    for (y = y0; y <= y1; y++) {
        for (x = x0; x <= x1; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            float d = sqrtf(dx * dx + dy * dy) / r;
            float v;
            float* px;

            if (d >= 1.0f)
                continue;
            v = 1.0f - LF_Smoothstep(1.0f - soft, 1.0f, d);
            v *= 1.0f - rim + rim * (0.55f + 0.45f * LF_Smoothstep(0.45f, 0.92f, d));
            v *= amount;
            px = img + (y * LF_DIRT_W + x) * 3;
            px[0] += v * tint[0];
            px[1] += v * tint[1];
            px[2] += v * tint[2];
        }
    }
}

/*
A greasy smudge or a wipe mark: a soft ellipse, streaked along its long axis
by stretched noise.
*/
static void LF_Smudge(float* img, float cx, float cy, float rx, float ry, float angle, float amount, float streak, float seedX) {
    float c = cosf(angle), s = sinf(angle), rmax = MAX(rx, ry);
    int x0 = MAX(0, (int)(cx - rmax)), x1 = MIN(LF_DIRT_W - 1, (int)(cx + rmax));
    int y0 = MAX(0, (int)(cy - rmax)), y1 = MIN(LF_DIRT_H - 1, (int)(cy + rmax));
    int x, y;

    for (y = y0; y <= y1; y++) {
        for (x = x0; x <= x1; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
            float u = (dx * c + dy * s) / rx, v = (-dx * s + dy * c) / ry;
            float e = u * u + v * v, n, val;
            float* px;

            if (e >= 1.0f)
                continue;
            n = LF_Fbm(u * 2.0f + seedX, v * streak + seedX * 0.7f);
            val = amount * (1.0f - e) * (1.0f - e) * LF_Smoothstep(0.38f, 0.72f, n);
            px = img + (y * LF_DIRT_W + x) * 3;
            px[0] += val;
            px[1] += val * 0.97f;
            px[2] += val * 0.92f;
        }
    }
}

static void LF_MakeDirt(void) {
    float* img = ri.Hunk_AllocateTempMemory(LF_DIRT_W * LF_DIRT_H * 3 * sizeof(float));
    byte* data = ri.Hunk_AllocateTempMemory(LF_DIRT_W * LF_DIRT_H * 4);
    unsigned int seed = 0x6c3a91d5u;
    vec3_t tint;
    int i, x, y;

    for (y = 0; y < LF_LATTICE; y++) {
        for (x = 0; x < LF_LATTICE; x++)
            lfLattice[y][x] = LF_Frand(&seed);
    }

    // a faint film over the whole lens
    for (y = 0; y < LF_DIRT_H; y++) {
        for (x = 0; x < LF_DIRT_W; x++) {
            float v = 0.015f + 0.035f * LF_Smoothstep(0.3f, 0.8f, LF_Fbm(x / 110.0f, y / 110.0f));
            float* px = img + (y * LF_DIRT_W + x) * 3;

            px[0] = px[1] = px[2] = v;
        }
    }

    // greasy smudges, a few wipe marks
    for (i = 0; i < 14; i++) {
        float rx = 50.0f + 130.0f * LF_Frand(&seed);
        float ry = rx * (0.25f + 0.55f * LF_Frand(&seed));
        float cx = LF_Frand(&seed) * LF_DIRT_W, cy = LF_Frand(&seed) * LF_DIRT_H;
        float angle = LF_Frand(&seed) * M_PI;
        float amount = 0.05f + 0.08f * LF_Frand(&seed);

        LF_Smudge(img, cx, cy, rx, ry, angle, amount, i < 4 ? 9.0f : 3.0f, 7.0f * i + 3.0f);
    }

    // large out of focus discs
    for (i = 0; i < 18; i++) {
        float cx = LF_Frand(&seed) * LF_DIRT_W, cy = LF_Frand(&seed) * LF_DIRT_H;

        LF_Tint(&seed, tint);
        LF_Speck(img, cx, cy, 14.0f + 22.0f * LF_Frand(&seed), 0.04f + 0.06f * LF_Frand(&seed), 0.7f, tint);
    }
    // medium specks with a rim
    for (i = 0; i < 110; i++) {
        float cx = LF_Frand(&seed) * LF_DIRT_W, cy = LF_Frand(&seed) * LF_DIRT_H;

        LF_Tint(&seed, tint);
        LF_Speck(img, cx, cy, 5.0f + 9.0f * LF_Frand(&seed), 0.06f + 0.14f * LF_Frand(&seed), 0.5f, tint);
    }
    // fine dust, more of it than anything else
    for (i = 0; i < 700; i++) {
        float cx = LF_Frand(&seed) * LF_DIRT_W, cy = LF_Frand(&seed) * LF_DIRT_H;
        float r = 1.2f + 3.8f * LF_Frand(&seed) * LF_Frand(&seed);

        LF_Tint(&seed, tint);
        LF_Speck(img, cx, cy, r, 0.10f + 0.28f * LF_Frand(&seed), 0.0f, tint);
    }

    for (i = 0; i < LF_DIRT_W * LF_DIRT_H; i++) {
        data[i * 4 + 0] = (byte)(255.0f * Com_Clamp(0.0f, 1.0f, img[i * 3 + 0]) + 0.5f);
        data[i * 4 + 1] = (byte)(255.0f * Com_Clamp(0.0f, 1.0f, img[i * 3 + 1]) + 0.5f);
        data[i * 4 + 2] = (byte)(255.0f * Com_Clamp(0.0f, 1.0f, img[i * 3 + 2]) + 0.5f);
        data[i * 4 + 3] = 255;
    }

    qglGenTextures(1, &lf.dirt);
    LF_Bind(LFTMU_DIRT, lf.dirt);
    qglTextureParameteriEXT(lf.dirt, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(lf.dirt, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    qglTextureParameteriEXT(lf.dirt, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    qglTextureParameteriEXT(lf.dirt, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(lf.dirt, GL_TEXTURE_2D, 0, GL_RGBA8, LF_DIRT_W, LF_DIRT_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);

    ri.Hunk_FreeTempMemory(data);
    ri.Hunk_FreeTempMemory(img);
}

/* r_effectsStatus: why the lens flares cannot run, NULL when they can (or have not been tried yet) */
const char* R_LensFlareFailure(void) {
    if (lf.glFailed)
        return "their programs did not build (needs OpenGL 3.2 and framebuffer objects)";
    if (lf.targetsFailed)
        return "their render targets could not be made";
    return NULL;
}

static qboolean LF_InitGL(void) {
    if (lf.glTried)
        return !lf.glFailed;
    lf.glTried = qtrue;

    if (!glRefConfig.framebufferObject || qglesMajorVersion != 0 || !QGL_VERSION_ATLEAST(3, 2) ||
        !LF_Link(&lf.bright, "lensflare_bright", "#define PASS_BRIGHT\n") ||
        !LF_Link(&lf.down, "lensflare_down", "#define PASS_DOWN\n") ||
        !LF_Link(&lf.energy, "lensflare_energy", "#define PASS_ENERGY\n") ||
        !LF_Link(&lf.ghosts, "lensflare_ghosts", "#define PASS_GHOSTS\n") ||
        !LF_Link(&lf.composite, "lensflare_composite", "#define PASS_COMPOSITE\n")) {
        lf.glFailed = qtrue;
        ri.Printf(PRINT_WARNING, "lens flares unavailable: they need OpenGL 3.2 and framebuffer objects\n");
        return qfalse;
    }

    qglGenVertexArrays(1, &lf.vao);
    LF_MakeDirt();
    return qtrue;
}

static void LF_DeleteTargets(void) {
    int i;

    for (i = 0; i < LFT_COUNT; i++) {
        lfTarget_t* t = &lf.targets[i];

        if (glState.currentFBO == &t->fbo)
            FBO_Bind(NULL);
        if (t->fbo.frameBuffer)
            qglDeleteFramebuffers(1, &t->fbo.frameBuffer);
        if (t->tex)
            qglDeleteTextures(1, &t->tex);
        Com_Memset(t, 0, sizeof(*t));
    }
    lf.width = lf.height = 0;
}

static qboolean LF_EnsureTargets(void) {
    int i;

    if (lf.targets[0].tex && lf.width == glConfig.vidWidth && lf.height == glConfig.vidHeight)
        return qtrue;
    // once is enough to know, and to warn
    if (lf.targetsFailed)
        return qfalse;

    LF_DeleteTargets();

    for (i = 0; i < LFT_COUNT; i++) {
        lfTarget_t* t = &lf.targets[i];
        int w = lfDivisors[i] ? MAX(1, glConfig.vidWidth / lfDivisors[i]) : LF_ENERGY_W;
        int h = lfDivisors[i] ? MAX(1, glConfig.vidHeight / lfDivisors[i]) : LF_ENERGY_H;
        GLenum status;

        qglGenTextures(1, &t->tex);
        LF_Bind(LFTMU_SOURCE, t->tex);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        qglTextureParameteriEXT(t->tex, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        qglTextureImage2DEXT(t->tex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

        // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
        Q_strncpyz(t->fbo.name, "_lensflare", sizeof(t->fbo.name));
        t->fbo.index = -1;
        t->fbo.width = w;
        t->fbo.height = h;
        qglGenFramebuffers(1, &t->fbo.frameBuffer);
        qglNamedFramebufferTexture2DEXT(t->fbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
        status = qglCheckNamedFramebufferStatusEXT(t->fbo.frameBuffer, GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            ri.Printf(PRINT_WARNING, "lens flare target incomplete (0x%x): lens flares off\n", status);
            LF_DeleteTargets();
            lf.targetsFailed = qtrue;
            return qfalse;
        }
    }

    lf.width = glConfig.vidWidth;
    lf.height = glConfig.vidHeight;
    return qtrue;
}

void R_LensFlareShutdown(void) {
    LF_DeleteTargets();

    if (lf.glTried) {
        LF_DeleteProgram(&lf.bright);
        LF_DeleteProgram(&lf.down);
        LF_DeleteProgram(&lf.energy);
        LF_DeleteProgram(&lf.ghosts);
        LF_DeleteProgram(&lf.composite);
        if (lf.vao)
            qglDeleteVertexArrays(1, &lf.vao);
        if (lf.dirt)
            qglDeleteTextures(1, &lf.dirt);
    }
    if (lf.queries[0])
        qglDeleteQueries(LF_QUERIES, lf.queries);

    Com_Memset(&lf, 0, sizeof(lf));
}

static int LF_CompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;
    return (fa > fb) - (fa < fb);
}

static void LF_TimerBegin(void) {
    int i;

    if (!r_lensFlareProfile->integer) {
        lf.queryIndex = -1;
        return;
    }
    if (!lf.queries[0])
        qglGenQueries(LF_QUERIES, lf.queries);

    // collect whatever finished, without waiting on the GPU
    for (i = 0; i < LF_QUERIES; i++) {
        GLint available = 0;
        GLuint elapsed;

        if (!lf.queryPending[i])
            continue;
        qglGetQueryObjectiv(lf.queries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(lf.queries[i], GL_QUERY_RESULT, &elapsed);
        lf.queryPending[i] = qfalse;
        if (lf.numSamples < LF_SAMPLES)
            lf.samples[lf.numSamples++] = elapsed / 1.0e6f;
    }

    // other programs on the same GPU stretch some samples: the best and the
    // median say more than the average
    if (lf.numSamples >= MIN(r_lensFlareProfile->integer, LF_SAMPLES)) {
        float sum = 0.0f;

        for (i = 0; i < lf.numSamples; i++)
            sum += lf.samples[i];
        qsort(lf.samples, lf.numSamples, sizeof(lf.samples[0]), LF_CompareFloats);
        ri.Printf(PRINT_ALL, "lens flare: %.3f ms best, %.3f ms median, %.3f ms mean, %.3f ms p99, %.3f ms worst over %d frames (%dx%d, %s%s)\n",
                  lf.samples[0], lf.samples[lf.numSamples / 2], sum / lf.numSamples,
                  lf.samples[MIN(lf.numSamples - 1, (lf.numSamples * 99) / 100)], lf.samples[lf.numSamples - 1], lf.numSamples,
                  backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight, lf.lastFlares ? "flares" : "no flares",
                  lf.lastDirt > 0.0f ? ", dirt" : "");
        lf.numSamples = 0;
    }

    if (lf.queryIndex < 0)
        lf.queryIndex = 0;
    if (lf.queryPending[lf.queryIndex]) {
        // every query still in flight: skip timing this frame
        lf.queryIndex = -1;
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, lf.queries[lf.queryIndex]);
}

static void LF_TimerEnd(void) {
    if (lf.queryIndex < 0) {
        lf.queryIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    lf.queryPending[lf.queryIndex] = qtrue;
    lf.queryIndex = (lf.queryIndex + 1) % LF_QUERIES;
}

static void LF_Draw(FBO_t* fbo, const ivec4_t box, int state) {
    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(state);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(lf.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

// the view's rectangle inside an image of width x height: uv origin and size, and 1 / size
static void LF_SetRect(const lfProgram_t* p, int rectUniform, const ivec4_t box, int width, int height) {
    LF_SetVec4(p, rectUniform, box[0] / (float)width, box[1] / (float)height, box[2] / (float)width, box[3] / (float)height);
}

/*
The exposure the tone mapping (or the plain exposure scale) applies right
after this, so that 1 is white on screen: the bright pass thresholds what
will be on screen, and the composite divides it back out.  The part known
here is returned; with r_toneMap the shaders multiply in the rest the way
tonemap_fp.glsl does, from the levels image it reads (r_autoExposure: the
scene's average, which adapts over time; else a fixed level, which halves
the exposure).  tone gets u_Tone: x the average level's linear value over
the white point's, y and z the auto exposure range, w 1 when the levels
image is read (its texture goes in *levelsTex, to bind on LFTMU_LEVELS
before each pass that reads it), 0 when the fixed part is all of it.
*/
static float LF_Exposure(vec4_t tone, GLuint* levelsTex) {
    VectorSet4(tone, 1.0f, 0.0f, 0.0f, 0.0f);
    *levelsTex = 0;
    if (!r_hdr->integer)
        return 1.0f;
    if (r_toneMap->integer || r_forceToneMap->integer) {
        qboolean autoExposure = r_autoExposure->integer || r_forceAutoExposure->integer;
        image_t* levels = autoExposure ? tr.calcLevelsImage : tr.fixedLevelsImage;
        // white on screen: the exposed scene at the top level (tonemap_vp.glsl)
        float white = backEnd.refdef.toneMinAvgMaxLinear[2];

        if (levels && white > 0.0f) {
            VectorSet4(tone, backEnd.refdef.toneMinAvgMaxLinear[1] / white, backEnd.refdef.autoExposureMinMax[0],
                       backEnd.refdef.autoExposureMinMax[1], 1.0f);
            *levelsTex = levels->texnum;
        }
        return powf(2.0f, r_cameraExposure->value - (autoExposure ? 1.0f : 0.0f));
    }
    if (r_cameraExposure->value != 0.0f)
        return powf(2.0f, r_cameraExposure->value);
    return 1.0f;
}

/*
The map's sun as a flare source: where it is in the view (xy, 0..1), and
how bright (0 when it is not in front of the camera, the map has none, or no
sky was drawn this view, as with r_fastsky).  Fades in from just off screen
so the flares do not pop.
*/
static float LF_SunScreen(vec2_t out) {
    const float* f = backEnd.viewParms.or.axis[0];
    float tanX, tanY, d, x, y, fade;

    if (r_lensFlareSun->value <= 0.0f || !backEnd.skyRenderedThisView)
        return 0.0f;
    if (VectorLength(tr.sunLight) <= 0.0f && !r_forceSun->integer)
        return 0.0f;

    d = DotProduct(backEnd.refdef.sunDir, f);
    if (d <= 0.1f)
        return 0.0f;

    tanX = tan(backEnd.viewParms.fovX * M_PI / 360.0f);
    tanY = tan(backEnd.viewParms.fovY * M_PI / 360.0f);
    x = -DotProduct(backEnd.refdef.sunDir, backEnd.viewParms.or.axis[1]) / (d * tanX);
    y = DotProduct(backEnd.refdef.sunDir, backEnd.viewParms.or.axis[2]) / (d * tanY);
    if (fabs(x) > 1.2f || fabs(y) > 1.2f)
        return 0.0f;
    out[0] = 0.5f + 0.5f * x;
    out[1] = 0.5f + 0.5f * y;

    fade = Com_Clamp(0.0f, 1.0f, (d - 0.1f) / 0.2f);
    return fade * Com_Clamp(0.0f, 4.0f, r_lensFlareSun->value) * LF_SUN_BRIGHTNESS;
}

/*
The sun's colour: the map's sun light at full brightness, lifted towards white.
*/
static void LF_SunColor(vec3_t color) {
    float maxComp;
    int i;

    if (r_forceSun->integer)
        VectorCopy(backEnd.refdef.sunCol, color);
    else
        VectorCopy(tr.sunLight, color);
    maxComp = MAX(color[0], MAX(color[1], color[2]));
    if (maxComp <= 0.0f) {
        VectorSet(color, 1.0f, 1.0f, 1.0f);
        return;
    }
    for (i = 0; i < 3; i++)
        color[i] = 0.4f + 0.6f * color[i] / maxComp;
}

void RB_LensFlare(FBO_t* fbo, ivec4_t box) {
    ivec4_t small[LFT_COUNT];
    const lfProgram_t* p;
    qboolean flares;
    float strength, dirt, exposure, threshold, aspect, dirtAspect, sun;
    vec2_t sunPos = {0.5f, 0.5f};
    vec3_t sunColor;
    vec4_t tone;
    GLuint levelsTex;
    int debug, i, state;

    if (!r_lensFlare->integer && r_lensDirt->value <= 0.0f)
        return;

    // r_lensFlare 2: the whole lens, flares and dirt, only while a demo plays
    if (r_lensFlare->integer && !R_EffectActive(r_lensFlare))
        return;
    flares = r_lensFlare->integer != 0;
    strength = flares ? Com_Clamp(0.0f, 4.0f, r_lensFlareStrength->value) : 0.0f;
    dirt = Com_Clamp(0.0f, 4.0f, r_lensDirt->value);
    debug = r_lensFlareDebug->integer;
    if (strength <= 0.0f && dirt <= 0.0f && debug != 2)
        return;

    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL))
        return;
    if (box[2] <= 0 || box[3] <= 0)
        return;
    if (!fbo || (fbo != tr.renderFbo && fbo != tr.msaaResolveFbo) || !tr.renderImage) {
        if (!lf.warnedTarget) {
            ri.Printf(PRINT_WARNING, "r_lensFlare / r_lensDirt need the scene render target: set them, then vid_restart\n");
            lf.warnedTarget = qtrue;
        }
        return;
    }

    if (!LF_InitGL() || !LF_EnsureTargets())
        return;

    LF_TimerBegin();
    lf.lastFlares = strength > 0.0f;
    lf.lastDirt = dirt;

    for (i = 0; i < LFT_COUNT; i++) {
        int d = lfDivisors[i];

        if (!d) {
            VectorSet4(small[i], 0, 0, LF_ENERGY_W, LF_ENERGY_H);
            continue;
        }
        small[i][0] = box[0] / d;
        small[i][1] = box[1] / d;
        small[i][2] = MAX(1, box[2] / d);
        small[i][3] = MAX(1, box[3] / d);
    }

    exposure = LF_Exposure(tone, &levelsTex);
    aspect = box[2] / (float)box[3];

    /* 1: the bright pass, a quarter of the resolution */
    p = &lf.bright;
    GL_UseProgram(p->program);
    LF_SetRect(p, LFU_SOURCERECT, box, tr.renderImage->width, tr.renderImage->height);
    LF_SetVec4(p, LFU_SOURCETEXEL, 1.0f / tr.renderImage->width, 1.0f / tr.renderImage->height, 0.0f, 0.0f);
    if (r_lensFlareThreshold->value > 0.0f)
        threshold = Com_Clamp(0.1f, 8.0f, r_lensFlareThreshold->value);
    else if (!r_hdr->integer)
        threshold = LF_THRESHOLD_LDR;
    else if (r_toneMap->integer || r_forceToneMap->integer)
        threshold = LF_THRESHOLD_TONEMAP;
    else
        threshold = LF_THRESHOLD_HDR;
    LF_SetVec4(p, LFU_PARAMS, threshold, LF_KNEE, exposure, 0.0f);
    LF_SetVec4(p, LFU_TONE, tone[0], tone[1], tone[2], tone[3]);
    if (levelsTex)
        LF_Bind(LFTMU_LEVELS, levelsTex);
    sun = tr.renderDepthImage ? LF_SunScreen(sunPos) : 0.0f;
    LF_SetVec4(p, LFU_PARAMS2, sunPos[0], sunPos[1], LF_SUN_RADIUS, sun);
    if (sun > 0.0f) {
        LF_SunColor(sunColor);
        LF_SetVec4(p, LFU_SUNCOLOR, sunColor[0], sunColor[1], sunColor[2], aspect);
        LF_Bind(LFTMU_DEPTH, tr.renderDepthImage->texnum);
    }
    LF_Bind(LFTMU_SOURCE, tr.renderImage->texnum);
    LF_Draw(&lf.targets[LFT_BRIGHT].fbo, small[LFT_BRIGHT], GLS_DEPTHTEST_DISABLE);

    /* 2: halved down to 1/64 */
    p = &lf.down;
    GL_UseProgram(p->program);
    for (i = LFT_DOWN8; i <= LFT_DOWN64; i++) {
        const lfTarget_t* src = &lf.targets[i - 1];

        LF_SetRect(p, LFU_SOURCERECT, small[i - 1], src->fbo.width, src->fbo.height);
        LF_SetVec4(p, LFU_SOURCETEXEL, 1.0f / src->fbo.width, 1.0f / src->fbo.height, 0.0f, 0.0f);
        LF_Bind(LFTMU_SOURCE, src->tex);
        LF_Draw(&lf.targets[i].fbo, small[i], GLS_DEPTHTEST_DISABLE);
    }

    /* 3: the light that reaches the lens, for the dirt; and how bright the screen is overall */
    {
        p = &lf.energy;
        GL_UseProgram(p->program);
        LF_SetVec4(p, LFU_SOURCERECT, small[LFT_DOWN64][0], small[LFT_DOWN64][1], small[LFT_DOWN64][2], small[LFT_DOWN64][3]);
        LF_SetVec4(p, LFU_PARAMS, LF_ENERGY_RADIUS, aspect, 0.0f, 0.0f);
        LF_Bind(LFTMU_SOURCE, lf.targets[LFT_DOWN64].tex);
        LF_Draw(&lf.targets[LFT_ENERGY].fbo, small[LFT_ENERGY], GLS_DEPTHTEST_DISABLE);
    }

    /* 4: ghosts and halo, a quarter of the resolution */
    if (strength > 0.0f) {
        const lfTarget_t* src = &lf.targets[LFT_DOWN8];
        const lfTarget_t* halo = &lf.targets[LFT_DOWN32];

        p = &lf.ghosts;
        GL_UseProgram(p->program);
        LF_SetRect(p, LFU_SOURCERECT, small[LFT_DOWN8], src->fbo.width, src->fbo.height);
        LF_SetVec4(p, LFU_SOURCETEXEL, 1.0f / src->fbo.width, 1.0f / src->fbo.height, 0.0f, 0.0f);
        LF_SetRect(p, LFU_HALORECT, small[LFT_DOWN32], halo->fbo.width, halo->fbo.height);
        LF_SetRect(p, LFU_BLURRECT, small[LFT_DOWN16], lf.targets[LFT_DOWN16].fbo.width, lf.targets[LFT_DOWN16].fbo.height);
        LF_SetVec4(p, LFU_PARAMS, aspect, LF_HALO_RADIUS, LF_CHROMA, LF_HALO_WEIGHT);
        LF_SetVec4(p, LFU_PARAMS2, 1.0f / halo->fbo.width, 1.0f / halo->fbo.height, LF_GHOST_NORM, LF_GLARE);
        LF_Bind(LFTMU_SOURCE, src->tex);
        LF_Bind(LFTMU_HALO, halo->tex);
        LF_Bind(LFTMU_BLUR, lf.targets[LFT_DOWN16].tex);
        LF_Bind(LFTMU_ENERGY, lf.targets[LFT_ENERGY].tex);
        LF_Draw(&lf.targets[LFT_GHOSTS].fbo, small[LFT_GHOSTS], GLS_DEPTHTEST_DISABLE);
    }

    /* 5: onto the scene, before the exposure and tone mapping */
    {
        int src = debug == 2 ? LFT_BRIGHT : LFT_GHOSTS;
        const lfTarget_t* t = &lf.targets[src];

        // the dirt texture covers the view and keeps its specks round
        dirtAspect = LF_DIRT_W / (float)LF_DIRT_H;

        p = &lf.composite;
        GL_UseProgram(p->program);
        LF_SetRect(p, LFU_SOURCERECT, small[src], t->fbo.width, t->fbo.height);
        LF_SetVec4(p, LFU_SOURCETEXEL, 1.0f / t->fbo.width, 1.0f / t->fbo.height, 0.0f, 0.0f);
        if (aspect > dirtAspect)
            LF_SetVec4(p, LFU_DIRTSCALE, 1.0f, dirtAspect / aspect, 0.0f, 0.0f);
        else
            LF_SetVec4(p, LFU_DIRTSCALE, aspect / dirtAspect, 1.0f, 0.0f, 0.0f);
        LF_SetVec4(p, LFU_PARAMS, debug == 2 ? 1.0f : strength, debug == 2 ? 0.0f : dirt, LF_DIRT_GAIN, exposure);
        LF_SetVec4(p, LFU_TONE, tone[0], tone[1], tone[2], tone[3]);
        if (levelsTex)
            LF_Bind(LFTMU_LEVELS, levelsTex);  // the ghosts pass had the halo on this unit
        // the sun's glare goes with the flares; it lights the dirt either way
        if (sun > 0.0f && debug != 2) {
            LF_SetVec4(p, LFU_PARAMS2, debug ? 1.0f : 0.0f, LF_DIRT_NORM, sun / LF_SUN_BRIGHTNESS * LF_SUN_DIRT, 0.0f);
            LF_SetVec4(p, LFU_SUNPARAMS, sunPos[0], sunPos[1], LF_SUN_RADIUS, sun * strength / LF_SUN_BRIGHTNESS);
            LF_SetVec4(p, LFU_SUNCOLOR, sunColor[0], sunColor[1], sunColor[2], aspect);
            LF_SetRect(p, LFU_DEPTHRECT, box, tr.renderDepthImage->width, tr.renderDepthImage->height);
            LF_Bind(LFTMU_DEPTH, tr.renderDepthImage->texnum);
        } else {
            LF_SetVec4(p, LFU_PARAMS2, debug ? 1.0f : 0.0f, LF_DIRT_NORM, 0.0f, 0.0f);
            LF_SetVec4(p, LFU_SUNPARAMS, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        LF_Bind(LFTMU_SOURCE, t->tex);
        LF_Bind(LFTMU_ENERGY, lf.targets[LFT_ENERGY].tex);
        LF_Bind(LFTMU_DIRT, lf.dirt);

        // added to the scene; the alpha is left alone (capture reads it).
        // r_lensFlareDebug: the lens alone, over black.
        state = GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | (debug ? GLS_DSTBLEND_ZERO : GLS_DSTBLEND_ONE);
        LF_Draw(fbo, box, state);
    }

    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);

    LF_TimerEnd();
}
