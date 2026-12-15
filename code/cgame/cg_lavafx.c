/*
===========================================================================
Copyright (C) 2026 ioquakelive contributors

This file is part of ioquakelive source code.

ioquakelive source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

ioquakelive source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with ioquakelive source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/*
Bubbling lava and slime (r_lava 2 and 3 of the OpenGL 2 renderer).

The renderer draws domes that swell on two grids of the pools (small quick
ones, big slow ones, grouped in clusters) and burst (renderergl2/glsl/
lava_common.glsl, LavaBubbleCell()).  This file replays the same schedule,
from the same integer hash and the same grids, so that at the moment a dome
bursts near the view:

  cg_lavaBubbles   it throws droplets on short arcs out of it (lava: glowing,
                   cooling to dark; slime: of its colour), lava also sparks
                   and a puff of smoke from the big ones, and a short flash
                   of light (1, default; 2 prints the cost every 2 s, 3 also
                   each burst near the view)
  cg_lavaLights    the lava lights what is round it: a few warm, slowly
                   flickering lights over the lava nearest to the view (1)

Both only act while r_lava is 2 or more.  Level of detail: a burst gets its
droplets in proportion to its size on screen (none under 3 pixels, all of
them over 10), sparks, smoke and light only close; bursts behind the view,
outside it or out of the PVS get nothing, and a frame spends at most
LFX_BUDGET particles, on the nearest bursts first.  The lava is found in the BSP by
the contents of its shaders, like cg_ambient.c does; only pools (surfaces
facing up) bubble.  Keep LFX_BUBBLE_*, LavaFx_Hash and the schedule in step
with lava_common.glsl.
*/

#include "cg_local.h"
#include "cg_mem.h"
#include "../qcommon/qfiles.h"
#include "cg_fx_scripts.h"
#include <time.h>

#define LFX_BUBBLE_SMALL 18.0f
#define LFX_BUBBLE_BIG 48.0f
#define LFX_BUBBLE_CLUSTER 160.0f
#define LFX_BUBBLE_BURST 0.86f
#define LFX_SLIME_SCALE 0.75f
#define LFX_BUDGET 90
#define LFX_MAX_BURSTS 64

#define LFX_MAX_CELLS 16384
#define LFX_MAX_ANCHORS 2048
#define LFX_ANCHOR_GRID 160.0f
#define LFX_MAX_PULSES 24
#define LFX_SPLASH_RANGE 1600.0f
#define LFX_LIGHT_RANGE 1500.0f
#define LFX_LIGHTS 3
#define LFX_MAX_PATCH 129  // control points on a side, as the collision code allows

typedef struct {
    float x, y, z;     // centre of the dome, on the surface
    float period, phase;
    float rmax;
    byte slime;
    byte tint;          // index into lfxTints
    byte big;
} lfxCell_t;

typedef struct {
    const lfxCell_t* cell;
    float dist, pixels;
} lfxBurst_t;

typedef struct {
    vec3_t org;
    byte slime;
    byte tint;
} lfxAnchor_t;

typedef struct {
    vec3_t org;
    float start, radius;
    byte tint;
    byte slime;
} lfxPulse_t;

static const float lfxTints[][3] = {
    {1.0f, 0.45f, 0.12f},  // lava
    {0.35f, 1.0f, 0.12f},  // slime
    {0.15f, 0.45f, 1.0f},  // blue
    {1.0f, 0.12f, 0.08f},  // red
    {0.1f, 1.0f, 0.8f},    // teal
    {0.6f, 0.15f, 1.0f},   // purple
    {1.0f, 0.85f, 0.1f},   // yellow
};

static lfxCell_t* cells;
static int numCells;
static lfxAnchor_t anchors[LFX_MAX_ANCHORS];
static int numAnchors;
static lfxPulse_t pulses[LFX_MAX_PULSES];
static double lastTime;
static qboolean scanned;
static char scannedMap[MAX_QPATH];

static vmCvar_t r_lavaVm;
static vmCvar_t r_lavaSlimeVm;
static vmCvar_t cg_lavaBubbles;
static vmCvar_t cg_lavaLights;

/*
=============================================================================
The schedule (lava_common.glsl)
=============================================================================
*/

static unsigned int LavaFx_Hash(unsigned int x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static unsigned int LavaFx_CellHash(int cx, int cy) {
    return LavaFx_Hash((unsigned int)(cx + 65536) ^ LavaFx_Hash((unsigned int)(cy + 65536) + 0x9e3779b9u));
}

static float LavaFx_Unit16(unsigned int h) {
    return (float)(h & 0xffffu) * (1.0f / 65535.0f);
}

// Fills in the bubble of a cell (LavaBubbleCell in lava_common.glsl), or
// returns qfalse when the cell does not bubble.
static qboolean LavaFx_Bubble(int cx, int cy, int layer, float cell, lfxCell_t* c) {
    unsigned int h = LavaFx_Hash(LavaFx_CellHash(cx, cy) ^ (0x68e31da4u * (unsigned int)(layer + 1)));
    unsigned int h2 = LavaFx_Hash(h);
    unsigned int h3 = LavaFx_Hash(h2);
    float cs, share;
    int clx, cly;

    clx = (int)floor((cx + 0.5f) * cell / LFX_BUBBLE_CLUSTER);
    cly = (int)floor((cy + 0.5f) * cell / LFX_BUBBLE_CLUSTER);
    cs = LavaFx_Unit16(LavaFx_CellHash(clx + 7919, cly + 104729));
    share = layer == 0 ? 0.03f + 0.32f * cs * cs : 0.02f + 0.14f * cs;
    if (LavaFx_Unit16(h) >= share) {
        return qfalse;
    }
    if (layer == 0) {
        c->period = 1.3f + 1.7f * LavaFx_Unit16(h2);
        c->rmax = cell * (0.16f + 0.2f * LavaFx_Unit16(h >> 16));
    } else {
        c->period = 3.5f + 5.5f * LavaFx_Unit16(h2);
        c->rmax = cell * (0.2f + 0.18f * LavaFx_Unit16(h >> 16));
    }
    c->phase = LavaFx_Unit16(h2 >> 16);
    c->x = (cx + 0.5f + (LavaFx_Unit16(h3) - 0.5f) * 0.2f) * cell;
    c->y = (cy + 0.5f + (LavaFx_Unit16(h3 >> 16) - 0.5f) * 0.2f) * cell;
    c->big = (byte)layer;
    return qtrue;
}

/*
=============================================================================
Map scan
=============================================================================
*/

static void* LavaFx_ReadLump(fileHandle_t f, int fileLen, const lump_t* l, int elemSize, int* count) {
    void* buf;

    *count = 0;
    if (l->fileofs < 0 || l->filelen <= 0 || l->fileofs + l->filelen > fileLen) {
        return NULL;
    }
    buf = CG_MallocMem(l->filelen);
    if (!buf) {
        return NULL;
    }
    trap_FS_Seek(f, l->fileofs, FS_SEEK_SET);
    trap_FS_Read(buf, l->filelen, f);
    *count = l->filelen / elemSize;
    return buf;
}

static int LavaFx_Tint(const char* shader, qboolean slime) {
    static const char* const words[] = {"blue", "red", "teal", "purple", "yellow"};
    char name[MAX_QPATH];
    int i;

    if (!slime) {
        return 0;
    }
    Q_strncpyz(name, shader, sizeof(name));
    Q_strlwr(name);
    for (i = 0; i < (int)ARRAY_LEN(words); i++) {
        if (strstr(name, words[i])) {
            return 2 + i;
        }
    }
    return 1;
}

static qboolean LavaFx_InTri(float x, float y, const float* a, const float* b, const float* c, float* z) {
    float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]);
    float l1, l2, l3;

    if (fabs(d) < 1e-6f) {
        return qfalse;
    }
    l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d;
    l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d;
    l3 = 1.0f - l1 - l2;
    if (l1 < -1e-4f || l2 < -1e-4f || l3 < -1e-4f) {
        return qfalse;
    }
    *z = l1 * a[2] + l2 * b[2] + l3 * c[2];
    return qtrue;
}

static void LavaFx_AddAnchor(const vec3_t org, qboolean slime, int tint) {
    int i;

    for (i = 0; i < numAnchors; i++) {
        if (fabs(anchors[i].org[0] - org[0]) < 1.0f && fabs(anchors[i].org[1] - org[1]) < 1.0f && fabs(anchors[i].org[2] - org[2]) < 8.0f) {
            return;
        }
    }
    if (numAnchors >= LFX_MAX_ANCHORS) {
        return;
    }
    VectorCopy(org, anchors[numAnchors].org);
    anchors[numAnchors].slime = (byte)slime;
    anchors[numAnchors].tint = (byte)tint;
    numAnchors++;
}

// The bubbling cells and light anchors of one triangle facing up.
static void LavaFx_AddTri(const float* a, const float* b, const float* c, qboolean slime, int tint) {
    float mins[2], maxs[2], z;
    int x0, x1, y0, y1, x, y, i, layer;

    for (i = 0; i < 2; i++) {
        mins[i] = MIN(a[i], MIN(b[i], c[i]));
        maxs[i] = MAX(a[i], MAX(b[i], c[i]));
    }

    for (layer = 0; layer < 2 && cells; layer++) {
        float cell = (layer ? LFX_BUBBLE_BIG : LFX_BUBBLE_SMALL) * (slime ? LFX_SLIME_SCALE : 1.0f);

        x0 = (int)floor(mins[0] / cell) - 1;
        x1 = (int)floor(maxs[0] / cell) + 1;
        y0 = (int)floor(mins[1] / cell) - 1;
        y1 = (int)floor(maxs[1] / cell) + 1;
        for (y = y0; y <= y1; y++) {
            for (x = x0; x <= x1; x++) {
                lfxCell_t d;
                if (numCells >= LFX_MAX_CELLS || !LavaFx_Bubble(x, y, layer, cell, &d)) {
                    continue;
                }
                // the bubble's centre on this triangle: a cell shared by two
                // triangles is taken by the one that holds the centre
                if (!LavaFx_InTri(d.x, d.y, a, b, c, &z)) {
                    continue;
                }
                d.z = z;
                d.slime = (byte)slime;
                d.tint = (byte)tint;
                cells[numCells++] = d;
            }
        }
    }

    x0 = (int)floor(mins[0] / LFX_ANCHOR_GRID);
    x1 = (int)floor(maxs[0] / LFX_ANCHOR_GRID);
    y0 = (int)floor(mins[1] / LFX_ANCHOR_GRID);
    y1 = (int)floor(maxs[1] / LFX_ANCHOR_GRID);
    for (y = y0; y <= y1; y++) {
        for (x = x0; x <= x1; x++) {
            vec3_t org;
            org[0] = (x + 0.5f) * LFX_ANCHOR_GRID;
            org[1] = (y + 0.5f) * LFX_ANCHOR_GRID;
            if (LavaFx_InTri(org[0], org[1], a, b, c, &z)) {
                org[2] = z;
                LavaFx_AddAnchor(org, slime, tint);
            }
        }
    }
    // small pools get a light too: the middle of the triangle
    if (numAnchors < LFX_MAX_ANCHORS && (maxs[0] - mins[0]) < LFX_ANCHOR_GRID && (maxs[1] - mins[1]) < LFX_ANCHOR_GRID) {
        vec3_t org;
        org[0] = (a[0] + b[0] + c[0]) / 3.0f;
        org[1] = (a[1] + b[1] + c[1]) / 3.0f;
        org[2] = (a[2] + b[2] + c[2]) / 3.0f;
        LavaFx_AddAnchor(org, slime, tint);
    }
}

static void LavaFx_Scan(void) {
    fileHandle_t f;
    dheader_t header;
    dshader_t* shaders = NULL;
    dsurface_t* surfs = NULL;
    drawVert_t* verts = NULL;
    int* indexes = NULL;
    int len, numShadersBsp, numSurfs, numVerts, numIndexes, i, j;

    scanned = qtrue;
    Q_strncpyz(scannedMap, cgs.mapname, sizeof(scannedMap));
    numCells = 0;
    numAnchors = 0;
    if (!cells) {
        cells = CG_MallocMem(LFX_MAX_CELLS * sizeof(lfxCell_t));
    }

    len = trap_FS_FOpenFile(cgs.mapname, &f, FS_READ);
    if (!f) {
        return;
    }
    if (len < (int)sizeof(header)) {
        trap_FS_FCloseFile(f);
        return;
    }
    trap_FS_Read(&header, sizeof(header), f);
    if (LittleLong(header.ident) != BSP_IDENT) {
        trap_FS_FCloseFile(f);
        return;
    }

    shaders = LavaFx_ReadLump(f, len, &header.lumps[LUMP_SHADERS], sizeof(dshader_t), &numShadersBsp);
    surfs = LavaFx_ReadLump(f, len, &header.lumps[LUMP_SURFACES], sizeof(dsurface_t), &numSurfs);
    verts = LavaFx_ReadLump(f, len, &header.lumps[LUMP_DRAWVERTS], sizeof(drawVert_t), &numVerts);
    indexes = LavaFx_ReadLump(f, len, &header.lumps[LUMP_DRAWINDEXES], sizeof(int), &numIndexes);
    trap_FS_FCloseFile(f);
    if (!shaders || !surfs || !verts || !indexes) {
        goto done;
    }

    for (i = 0; i < numSurfs; i++) {
        const dsurface_t* s = &surfs[i];
        int sh = LittleLong(s->shaderNum), type = LittleLong(s->surfaceType);
        int fv = LittleLong(s->firstVert), nv = LittleLong(s->numVerts);
        int fi = LittleLong(s->firstIndex), ni = LittleLong(s->numIndexes);
        int contents, tint;
        qboolean slime;
        char shaderName[MAX_QPATH];

        if (sh < 0 || sh >= numShadersBsp || fv < 0 || nv <= 0 || fv > numVerts || nv > numVerts - fv) {
            continue;
        }
        // the name in the file need not end in a NUL
        Q_strncpyz(shaderName, shaders[sh].shader, sizeof(shaderName));
        contents = LittleLong(shaders[sh].contentFlags);
        // slime drawn as water counts too, by its name (as tr_lava.c does)
        if ((contents & CONTENTS_WATER) && Q_stristr(shaderName, "slime")) {
            contents |= CONTENTS_SLIME;
        }
        if (!(contents & (CONTENTS_LAVA | CONTENTS_SLIME)) || (LittleLong(shaders[sh].surfaceFlags) & SURF_NODRAW) ||
            strstr(shaderName, "caulk")) {
            continue;
        }
        slime = !(contents & CONTENTS_LAVA);
        tint = LavaFx_Tint(shaderName, slime);

        if (type == MST_PLANAR || type == MST_TRIANGLE_SOUP) {
            if (fi < 0 || ni <= 0 || fi > numIndexes || ni > numIndexes - fi) {
                continue;
            }
            for (j = 0; j + 2 < ni; j += 3) {
                int ia = LittleLong(indexes[fi + j]), ib = LittleLong(indexes[fi + j + 1]), ic = LittleLong(indexes[fi + j + 2]);
                float *a, *b, *c;
                vec3_t e1, e2, n;
                if (ia < 0 || ib < 0 || ic < 0 || ia >= nv || ib >= nv || ic >= nv) {
                    continue;
                }
                a = verts[fv + ia].xyz;
                b = verts[fv + ib].xyz;
                c = verts[fv + ic].xyz;
                VectorSubtract(b, a, e1);
                VectorSubtract(c, a, e2);
                CrossProduct(e1, e2, n);
                if (VectorNormalize(n) < 1e-3f || fabs(n[2]) < 0.85f) {
                    continue;
                }
                LavaFx_AddTri(a, b, c, slime, tint);
            }
        } else if (type == MST_PATCH) {
            // liquid patches are flat: their control grid is good enough
            int w = LittleLong(s->patchWidth), h = LittleLong(s->patchHeight), x, y;
            if (w <= 0 || h <= 0 || w > LFX_MAX_PATCH || h > LFX_MAX_PATCH || w * h != nv) {
                continue;
            }
            for (y = 0; y + 1 < h; y++) {
                for (x = 0; x + 1 < w; x++) {
                    float* p00 = verts[fv + y * w + x].xyz;
                    float* p10 = verts[fv + y * w + x + 1].xyz;
                    float* p01 = verts[fv + (y + 1) * w + x].xyz;
                    float* p11 = verts[fv + (y + 1) * w + x + 1].xyz;
                    if (fabs(p00[2] - p11[2]) > 8.0f || fabs(p10[2] - p01[2]) > 8.0f) {
                        continue;
                    }
                    LavaFx_AddTri(p00, p10, p11, slime, tint);
                    LavaFx_AddTri(p00, p11, p01, slime, tint);
                }
            }
        }
    }

done:
    if (shaders) CG_FreeMem(shaders);
    if (surfs) CG_FreeMem(surfs);
    if (verts) CG_FreeMem(verts);
    if (indexes) CG_FreeMem(indexes);
    CG_Printf("Lava fx: %i bubbling cells, %i light spots\n", numCells, numAnchors);
}

/*
=============================================================================
Per frame
=============================================================================
*/

static float LavaFx_Rand(void) {
    return (rand() & 0x7fff) / (float)0x7fff;
}

static int statBursts, statParticles, statCulled;

// n droplets on short arcs out of a burst: glowing lava cooling to dark, or
// slime of its colour
static void LavaFx_Droplets(const lfxCell_t* c, int n) {
    fxParticleDef_t def;
    const float* tint = lfxTints[c->tint];
    float strength = sqrt(c->rmax / 8.0f);
    int i;

    for (i = 0; i < n; i++) {
        float ang = LavaFx_Rand() * 2.0f * M_PI;
        float rad = c->rmax * 0.6f * sqrt(LavaFx_Rand());
        float out = (15.0f + 45.0f * LavaFx_Rand()) * strength;

        memset(&def, 0, sizeof(def));
        def.origin[0] = c->x + cos(ang) * rad;
        def.origin[1] = c->y + sin(ang) * rad;
        def.origin[2] = c->z + 3.0f;
        def.velocity[0] = cos(ang) * out;
        def.velocity[1] = sin(ang) * out;
        def.velocity[2] = (70.0f + 110.0f * LavaFx_Rand()) * strength * (c->slime ? 0.75f : 1.0f);
        if (c->slime) {
            VectorScale(tint, 0.8f, def.color);
            VectorScale(tint, 0.35f, def.endColor);
            def.glow = 0.5f;
            def.endGlow = 0.2f;
        } else {
            VectorSet(def.color, 1.0f, 0.55f + 0.25f * LavaFx_Rand(), 0.15f);
            VectorSet(def.endColor, 0.12f, 0.03f, 0.02f);
            def.glow = 1.0f;
            def.endGlow = 0.0f;
        }
        def.color[3] = 1.3f;
        def.endColor[3] = 1.0f;
        def.size = (0.5f + 0.9f * LavaFx_Rand()) * (c->big ? 1.4f : 1.0f);
        def.endSize = def.size * 0.7f;
        def.life = 0.4f + 0.5f * LavaFx_Rand();
        def.fadeOut = 0.1f;
        def.alphaCurve = 1.0f;
        def.gravity = 560.0f;
        def.drag = 0.3f;
        def.stretch = 0.02f;
        def.minPixels = 1.2f;
        def.minPixelsDim = 0.6f;
        def.collide = 1.0f;
        CG_AmbientParticle(&def);
    }
    statParticles += n;
}

// lava: fine sparks that shoot higher, and a puff of dark smoke from the big ones
static void LavaFx_SparksSmoke(const lfxCell_t* c, int sparks, qboolean smoke) {
    fxParticleDef_t def;
    int i;

    for (i = 0; i < sparks; i++) {
        float ang = LavaFx_Rand() * 2.0f * M_PI;
        memset(&def, 0, sizeof(def));
        VectorSet(def.origin, c->x, c->y, c->z + 4.0f);
        def.velocity[0] = cos(ang) * (20.0f + 60.0f * LavaFx_Rand());
        def.velocity[1] = sin(ang) * (20.0f + 60.0f * LavaFx_Rand());
        def.velocity[2] = 140.0f + 160.0f * LavaFx_Rand();
        VectorSet(def.color, 1.0f, 0.8f, 0.4f);
        VectorSet(def.endColor, 1.0f, 0.25f, 0.02f);
        def.color[3] = 1.6f;
        def.endColor[3] = 0.0f;
        def.size = 0.35f + 0.3f * LavaFx_Rand();
        def.endSize = def.size * 0.5f;
        def.glow = def.endGlow = 1.0f;
        def.life = 0.5f + 0.6f * LavaFx_Rand();
        def.alphaCurve = 1.0f;
        def.gravity = 260.0f;
        def.drag = 0.8f;
        def.stretch = 0.035f;
        def.flicker = 0.4f;
        def.flickerFreq = 23.0f;
        def.minPixels = 1.0f;
        def.minPixelsDim = 0.5f;
        CG_AmbientParticle(&def);
    }
    statParticles += sparks;

    if (smoke) {
        memset(&def, 0, sizeof(def));
        VectorSet(def.origin, c->x, c->y, c->z + 6.0f);
        VectorSet(def.velocity, 0.0f, 0.0f, 18.0f + 10.0f * LavaFx_Rand());
        VectorSet(def.color, 0.16f, 0.13f, 0.12f);
        VectorSet(def.endColor, 0.1f, 0.09f, 0.09f);
        def.color[3] = 0.45f;
        def.endColor[3] = 0.0f;
        def.size = c->rmax * 0.8f;
        def.endSize = c->rmax * 2.6f;
        def.life = 1.6f + 0.8f * LavaFx_Rand();
        def.fadeIn = 0.15f;
        def.alphaCurve = 1.5f;
        def.gravity = -12.0f;
        def.drag = 0.6f;
        def.turbulence = 10.0f;
        def.turbulenceFreq = 0.7f;
        def.lit = 0.6f;
        CG_AmbientParticle(&def);
        statParticles++;
    }
}

static int QDECL LavaFx_CompareBursts(const void* a, const void* b) {
    float d = ((const lfxBurst_t*)a)->dist - ((const lfxBurst_t*)b)->dist;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static void LavaFx_AddPulse(const lfxCell_t* c) {
    int i, oldest = 0;

    for (i = 0; i < LFX_MAX_PULSES; i++) {
        if (pulses[i].start < pulses[oldest].start) {
            oldest = i;
        }
    }
    VectorSet(pulses[oldest].org, c->x, c->y, c->z + 12.0f);
    pulses[oldest].start = cg.time * 0.001f;
    pulses[oldest].radius = 40.0f + c->rmax * 5.0f;
    pulses[oldest].tint = c->tint;
    pulses[oldest].slime = c->slime;
}

static void LavaFx_Bursts(double t) {
    lfxBurst_t bursts[LFX_MAX_BURSTS];
    int numBursts = 0, budget = LFX_BUDGET, i;
    float tanX = tan(DEG2RAD(cg.refdef.fov_x * 0.5f));
    float cosView = cos(DEG2RAD(MIN(cg.refdef.fov_x * 0.5f + 12.0f, 89.0f)));
    float pxPerUnit = cg.refdef.width * 0.5f / MAX(tanX, 0.01f);

    if (t <= lastTime || t - lastTime > 0.5) {
        return;
    }
    for (i = 0; i < numCells; i++) {
        const lfxCell_t* c = &cells[i];
        vec3_t d, org;
        float dist, pixels;
        double k0, k1;

        if (c->slime && !r_lavaSlimeVm.integer) {
            continue;
        }
        k0 = floor(lastTime / c->period + c->phase - LFX_BUBBLE_BURST);
        k1 = floor(t / c->period + c->phase - LFX_BUBBLE_BURST);
        if (k1 <= k0) {
            continue;
        }
        statBursts++;

        // level of detail from its size on screen; nothing behind, outside
        // the view or out of sight
        VectorSet(org, c->x, c->y, c->z + 4.0f);
        VectorSubtract(org, cg.refdef.vieworg, d);
        dist = VectorLength(d);
        pixels = dist > 1.0f ? c->rmax * pxPerUnit / dist : 1e6f;
        if (dist > LFX_SPLASH_RANGE || pixels < 3.0f || DotProduct(d, cg.refdef.viewaxis[0]) < dist * cosView ||
            !trap_R_inPVS(cg.refdef.vieworg, org)) {
            statCulled++;
            continue;
        }
        if (numBursts < LFX_MAX_BURSTS) {
            bursts[numBursts].cell = c;
            bursts[numBursts].dist = dist;
            bursts[numBursts].pixels = pixels;
            numBursts++;
        }
    }

    // the nearest first, while the budget lasts; fewer droplets the smaller
    // the burst is on screen, so nothing pops between the levels
    qsort(bursts, numBursts, sizeof(bursts[0]), LavaFx_CompareBursts);
    for (i = 0; i < numBursts && budget > 0; i++) {
        const lfxCell_t* c = bursts[i].cell;
        float near = Com_Clamp(0.0f, 1.0f, (bursts[i].pixels - 3.0f) / 7.0f);
        int n = (int)((3.0f + c->rmax * (c->slime ? 0.35f : 0.5f)) * near + 0.5f);

        n = MIN(MAX(n, 1), budget);
        LavaFx_Droplets(c, n);
        budget -= n;
        if (!c->slime && near >= 1.0f && budget > 0) {
            int sparks = MIN(c->big ? 5 : 2, budget);
            qboolean smoke = c->big && budget > sparks;
            LavaFx_SparksSmoke(c, sparks, smoke);
            budget -= sparks + (smoke ? 1 : 0);
        }
        if (near >= 1.0f) {
            LavaFx_AddPulse(c);
        }
        if (cg_lavaBubbles.integer >= 3) {
            CG_Printf("lava burst %s at %.0f %.0f %.0f, t %.3f, r %.1f, %.0f u, %.1f px\n", c->big ? "big" : "small", c->x, c->y, c->z, t,
                      c->rmax, bursts[i].dist, bursts[i].pixels);
        }
    }
}

#define LFX_LIGHT_RADIUS 230.0f

/*
With cg_lightFx on, through its budget (low rank: explosions and beams come
first), so the renderer's MAX_DLIGHTS is not overrun; else straight to the scene.
*/
static void LavaFx_AddLight(const vec3_t org, float radius, float r, float g, float b) {
    if (!CG_LightFxAmbient(org, radius, r, g, b)) {
        trap_R_AddLightToScene(org, radius, r, g, b);
    }
}

static void LavaFx_Lights(double t) {
    int best[LFX_LIGHTS], n = 0, i, j;
    float bestD[LFX_LIGHTS];

    for (i = 0; i < numAnchors; i++) {
        vec3_t d;
        float dist;

        if (anchors[i].slime && !r_lavaSlimeVm.integer) {
            continue;
        }
        VectorSubtract(anchors[i].org, cg.refdef.vieworg, d);
        dist = VectorLength(d);
        if (dist > LFX_LIGHT_RANGE) {
            continue;
        }
        {
            // a light that reaches nothing on screen takes no place
            vec3_t org;

            VectorCopy(anchors[i].org, org);
            org[2] += 40.0f;
            if (!CG_SphereInView(org, LFX_LIGHT_RADIUS) || !trap_R_inPVS(cg.refdef.vieworg, anchors[i].org)) {
                continue;
            }
        }
        if (n < LFX_LIGHTS) {
            best[n] = i;
            bestD[n++] = dist;
            continue;
        }
        for (j = 0; j < LFX_LIGHTS; j++) {
            if (dist < bestD[j]) {
                int k, worst = 0;
                for (k = 1; k < LFX_LIGHTS; k++) {
                    if (bestD[k] > bestD[worst]) {
                        worst = k;
                    }
                }
                best[worst] = i;
                bestD[worst] = dist;
                break;
            }
        }
    }

    for (i = 0; i < n; i++) {
        const lfxAnchor_t* a = &anchors[best[i]];
        const float* tint = lfxTints[a->tint];
        float ph = a->org[0] * 0.013f + a->org[1] * 0.017f;
        float flicker = 0.82f + 0.1f * sin(t * 1.7 + ph) + 0.06f * sin(t * 4.3 + ph * 2.1) + 0.03f * sin(t * 11.0 + ph * 3.7);
        // fade with distance so lights coming and going are not seen
        float fade = 1.0f - Com_Clamp(0.0f, 1.0f, (bestD[i] - LFX_LIGHT_RANGE * 0.7f) / (LFX_LIGHT_RANGE * 0.3f));
        float k = flicker * fade * (a->slime ? 0.3f : 1.0f);
        vec3_t org;

        VectorCopy(a->org, org);
        org[2] += 40.0f;
        if (k > 0.02f) {
            LavaFx_AddLight(org, LFX_LIGHT_RADIUS, tint[0] * k * 0.22f, tint[1] * k * 0.22f, tint[2] * k * 0.22f);
        }
    }

    for (i = 0; i < LFX_MAX_PULSES; i++) {
        float age = cg.time * 0.001f - pulses[i].start;
        const float* tint = lfxTints[pulses[i].tint];
        float k;

        if (pulses[i].radius <= 0 || age < 0 || age > 0.35f) {
            continue;
        }
        if (!CG_SphereInView(pulses[i].org, pulses[i].radius)) {
            continue;
        }
        k = 1.0f - age / 0.35f;
        k *= k;
        LavaFx_AddLight(pulses[i].org, pulses[i].radius, tint[0] * k * 0.6f, tint[1] * k * 0.6f, tint[2] * k * 0.6f);
    }
}

static double LavaFx_Microseconds(void) {
#if !defined(Q3_VM) && !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#else
    return trap_Milliseconds() * 1000.0;
#endif
}

// cg_lavaBubbles 2: what this file costs, every two seconds
static void LavaFx_Stats(double us) {
    static double sumUs;
    static int frames, lastPrint;

    sumUs += us;
    frames++;
    if (cg.time - lastPrint < 2000 && cg.time >= lastPrint) {
        return;
    }
    if (frames > 0 && lastPrint) {
        CG_Printf("lava fx: %.1f us/frame CPU, %i cells, %i bursts (%i culled), %i particles in %i frames\n", sumUs / frames, numCells,
                  statBursts, statCulled, statParticles, frames);
    }
    sumUs = 0;
    frames = 0;
    statBursts = statCulled = statParticles = 0;
    lastPrint = cg.time;
}

void CG_AddLavaFx(void) {
    double t = cg.time * 0.001, t0;

    trap_Cvar_Update(&r_lavaVm);
    trap_Cvar_Update(&r_lavaSlimeVm);
    trap_Cvar_Update(&cg_lavaBubbles);
    trap_Cvar_Update(&cg_lavaLights);

    if (r_lavaVm.integer < 2 || (!cg_lavaBubbles.integer && !cg_lavaLights.integer)) {
        lastTime = t;
        return;
    }
    if (!scanned || Q_stricmp(scannedMap, cgs.mapname)) {
        LavaFx_Scan();
    }
    if (!numCells && !numAnchors) {
        lastTime = t;
        return;
    }

    t0 = LavaFx_Microseconds();
    if (cg_lavaBubbles.integer) {
        LavaFx_Bursts(t);
    }
    if (cg_lavaLights.integer) {
        LavaFx_Lights(t);
    }
    lastTime = t;
    if (cg_lavaBubbles.integer >= 2) {
        LavaFx_Stats(LavaFx_Microseconds() - t0);
    }
}

void CG_LavaFxInit(void) {
    trap_Cvar_Register(&r_lavaVm, "r_lava", "0", CVAR_ARCHIVE);
    trap_Cvar_Register(&r_lavaSlimeVm, "r_lavaSlime", "1", CVAR_ARCHIVE);
    trap_Cvar_Register(&cg_lavaBubbles, "cg_lavaBubbles", "1", CVAR_ARCHIVE);
    trap_Cvar_Register(&cg_lavaLights, "cg_lavaLights", "1", CVAR_ARCHIVE);
    scanned = qfalse;
    numCells = 0;
    numAnchors = 0;
    memset(pulses, 0, sizeof(pulses));
    lastTime = 0;
}
