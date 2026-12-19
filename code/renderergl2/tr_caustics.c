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

// Water caustics (r_caustics).
//
// The light a rippling water surface focuses onto what lies under it, and
// throws back onto the walls just above it.
//
// Where the water is: the water brushes of the map, read from the BSP when it
// loads.  Each is kept as its box, with the height of the water surface over
// it (a stack of brushes shares the top one's surface) and the colour of its
// shader.
//
// How it is drawn: a lit pass, not a screen space one.  Between the opaque
// surfaces and the blended ones, the opaque surfaces of the view that touch a
// water box near the camera are drawn once more with glsl/caustics_*.glsl,
// depth test against what is already there, blended as dst * (caustic + a),
// a = 1 - the mean of the caustic: the lines brighten, the gaps darken a
// little, and on average the surface keeps its brightness.
// So:
//   - the caustic is light: it scales the lit colour of the surface, which is
//     its texture times its light, and it never shows on what is not lit;
//   - only what is already visible gets it (the depth test), so it cannot
//     reveal anything, and a player under water gets it as light on the
//     pixels of the player that are on screen anyway;
//   - it goes under the water surface, the decals, smoke and sprites, which
//     are drawn after it, and it is resolved by MSAA like any surface;
//   - the world position and normal come from the vertices, exact, and the
//     lightmap of the surface is at hand for the shadow test.
// A screen space pass would have had none of the last three: it would have
// added light over sprites in front of the water, read a depth that is the
// water surface itself where the water writes depth, and had no lightmap.
// The cost is a second draw of the few surfaces near water, and nothing at all
// when no water box is in view.
//
// The pattern: a tileable caustic net made here once (CausticsMakeImage), two
// layers of it scrolling apart, combined with min(), sampled three times per
// layer with a small offset for a chromatic fringe.

#include "tr_local.h"

cvar_t* r_caustics;
cvar_t* r_causticsIntensity;
cvar_t* r_causticsScale;
cvar_t* r_causticsSpeed;
cvar_t* r_causticsDepth;
cvar_t* r_causticsAbove;
cvar_t* r_causticsDistance;
cvar_t* r_causticsShadow;
cvar_t* r_causticsDebug;
cvar_t* r_causticsProfile;

#ifndef GL_TIME_ELAPSED
#define GL_TIME_ELAPSED 0x88BF
#endif

#define MAX_CAUSTIC_VOLUMES 1024
#define MAX_CAUSTIC_VIEW 16  // the boxes one view passes to the shader (u_CausticVolumes[])
#define CAUSTIC_IMAGE_SIZE 256
#define CAUSTIC_CELLS 6  // cells across one tile of the net

typedef struct {
    vec3_t mins, maxs;
    float surface;     // height of the water surface over this box
    qboolean exposed;  // its top is that surface (not the bottom of another water brush)
    vec3_t tint;
} causticVolume_t;

static causticVolume_t volumes[MAX_CAUSTIC_VOLUMES];
static int numVolumes;

void R_CausticsInit(void) {
    r_caustics = ri.Cvar_Get("r_caustics", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_caustics, "Water caustics: rippling light on what is under water, and on the walls just above it.\n0 off, 1 always, 2 only while a demo is playing.");

    r_causticsIntensity = ri.Cvar_Get("r_causticsIntensity", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsIntensity, "Brightness of the water caustics. 1 adds up to about 90% to the lit colour on the brightest lines.");

    r_causticsScale = ri.Cvar_Get("r_causticsScale", "160", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsScale, "Size of one tile of the caustic pattern, in world units. The cells are about a sixth of it.");

    r_causticsSpeed = ri.Cvar_Get("r_causticsSpeed", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsSpeed, "Speed of the caustics. 0 freezes them.");

    r_causticsDepth = ri.Cvar_Get("r_causticsDepth", "384", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsDepth, "How fast the caustics fade with depth under the water surface, in world units: they are at 37% this deep.");

    r_causticsAbove = ri.Cvar_Get("r_causticsAbove", "48", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsAbove, "How high above the water surface the caustics reflected onto walls reach, in world units. 0 turns them off.");

    r_causticsDistance = ri.Cvar_Get("r_causticsDistance", "1536", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsDistance, "View distance where the caustics have faded out, in world units. They start fading at half of it.");

    r_causticsShadow = ri.Cvar_Get("r_causticsShadow", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_causticsShadow, "How much the caustics keep out of shadow, 0 to 1: dark lightmap (or light grid on models) means no caustics.");

    r_causticsDebug = ri.Cvar_Get("r_causticsDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_causticsDebug, "1 prints the water boxes of the map and, once, what one frame draws.\n2 shows the caustic masks instead of the caustics: red under water, green above it, blue the shadow test.");

    r_causticsProfile = ri.Cvar_Get("r_causticsProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_causticsProfile, "Print the GPU time of the caustic pass, averaged over this many frames that drew it.");
}

/*
=============================================================================
The pattern
=============================================================================
*/

static unsigned CausticsHash(int i, int j, int k) {
    unsigned x = (unsigned)i * 73856093u ^ (unsigned)j * 19349663u ^ (unsigned)k * 83492791u;

    x ^= x >> 13;
    x *= 0x5bd1e995u;
    x ^= x >> 15;
    return x;
}

/*
A net of bright, wavy lines: the borders of a Voronoi diagram of one jittered
point per cell, on a torus so it tiles, its lookup position warped by a few
sines that also complete whole periods over the tile.  Brightness falls off
with F2 - F1, the distance to the nearest border.
*/
image_t* R_CreateCausticsImage(void) {
    const int size = CAUSTIC_IMAGE_SIZE, n = CAUSTIC_CELLS;
    float pts[CAUSTIC_CELLS * CAUSTIC_CELLS][2];
    float* value;
    byte* data;
    float top = 0.0f;
    image_t* image;
    int x, y, i, j;

    for (j = 0; j < n; j++) {
        for (i = 0; i < n; i++) {
            pts[j * n + i][0] = (i + 0.15f + 0.7f * (CausticsHash(i, j, 1) / 4294967296.0f)) / n;
            pts[j * n + i][1] = (j + 0.15f + 0.7f * (CausticsHash(i, j, 2) / 4294967296.0f)) / n;
        }
    }

    value = ri.Malloc(size * size * sizeof(*value));
    data = ri.Malloc(size * size * 4);

    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            const float u = x / (float)size, v = y / (float)size;
            const float wu = u + 0.035f * sin(2.0 * M_PI * (2.0 * v + 0.3)) + 0.02f * sin(2.0 * M_PI * (3.0 * u + 2.0 * v));
            const float wv = v + 0.035f * sin(2.0 * M_PI * (2.0 * u + 0.7)) + 0.02f * sin(2.0 * M_PI * (3.0 * v - 2.0 * u));
            float f1 = 9.0f, f2 = 9.0f, e;

            for (i = 0; i < n * n; i++) {
                float dx = wu - pts[i][0] + 0.5f, dy = wv - pts[i][1] + 0.5f, d;

                dx = dx - floor(dx) - 0.5f;
                dy = dy - floor(dy) - 0.5f;
                d = sqrt(dx * dx + dy * dy);
                if (d < f1) {
                    f2 = f1;
                    f1 = d;
                } else if (d < f2) {
                    f2 = d;
                }
            }
            e = exp(-(f2 - f1) * n / 0.16f);
            value[y * size + x] = e;
            top = MAX(top, e);
        }
    }

    for (i = 0; i < size * size; i++) {
        byte b = (byte)Com_Clamp(0.0f, 255.0f, value[i] / MAX(top, 1e-6f) * 255.0f + 0.5f);

        data[i * 4 + 0] = data[i * 4 + 1] = data[i * 4 + 2] = b;
        data[i * 4 + 3] = 255;
    }

    image = R_CreateImage("*caustics", data, size, size, IMGTYPE_COLORALPHA, IMGFLAG_MIPMAP | IMGFLAG_NO_COMPRESSION | IMGFLAG_NOLIGHTSCALE, GL_RGBA8);

    ri.Free(data);
    ri.Free(value);
    return image;
}

/*
=============================================================================
The water of the map
=============================================================================
*/

// The colour of a water shader: the most colourful of its textures, brought
// to full brightness, then halfway back to white (clear water barely tints).
static void CausticsShaderTint(const char* name, vec3_t tint) {
    shader_t* shader = R_FindShader(name, LIGHTMAP_NONE, qtrue);
    float best = -1.0f;
    int i;

    VectorSet(tint, 0.75f, 0.92f, 1.0f);
    if (!shader || shader->defaultShader)
        return;

    for (i = 0; i < MAX_SHADER_STAGES && shader->stages[i]; i++) {
        vec3_t c;
        float mx, mn, score;

        if (shader->stages[i]->bundle[0].isLightmap || !R_ImageMeanColor(shader->stages[i]->bundle[0].image[0], c))
            continue;
        mx = MAX(c[0], MAX(c[1], c[2]));
        mn = MIN(c[0], MIN(c[1], c[2]));
        if (mx <= 0.02f)
            continue;
        score = (mx - mn) / mx;
        if (score > best) {
            best = score;
            VectorScale(c, 1.0f / mx, tint);
        }
    }

    for (i = 0; i < 3; i++)
        tint[i] = 0.45f + 0.55f * tint[i];
}

static qboolean CausticsVisibleWater(const dshader_t* s) {
    return (qboolean)((s->contentFlags & CONTENTS_WATER) && !(s->surfaceFlags & SURF_NODRAW) && Q_stricmpn(s->shader, "textures/common/", 16) &&
                      Q_stricmp(s->shader, "noshader"));
}

/*
Reads the water brushes of the map: called by RE_LoadWorldMap once the planes
and shaders are in.
*/
void R_CausticsWorld(world_t* w, const byte* fileBase, const dheader_t* header) {
    const lump_t* brushesLump = &header->lumps[LUMP_BRUSHES];
    const lump_t* sidesLump = &header->lumps[LUMP_BRUSHSIDES];
    const dbrush_t* brushes;
    const dbrushside_t* sides;
    int numBrushes, numSides, i, j, pass;
    int tintShader[MAX_CAUSTIC_VOLUMES];

    numVolumes = 0;
    if (brushesLump->filelen % sizeof(*brushes) || sidesLump->filelen % sizeof(*sides))
        return;

    // the pass finds surfaces by the box of their srfBspSurface_t, which only
    // patches fill in: give the faces and triangle soups theirs
    for (i = 0; i < w->numsurfaces; i++) {
        const msurface_t* surf = &w->surfaces[i];
        srfBspSurface_t* data = (srfBspSurface_t*)surf->data;

        if (!data || (*surf->data != SF_FACE && *surf->data != SF_TRIANGLES) || !(surf->cullinfo.type & CULLINFO_BOX))
            continue;
        VectorCopy(surf->cullinfo.bounds[0], data->cullBounds[0]);
        VectorCopy(surf->cullinfo.bounds[1], data->cullBounds[1]);
    }

    brushes = (const dbrush_t*)(fileBase + brushesLump->fileofs);
    sides = (const dbrushside_t*)(fileBase + sidesLump->fileofs);
    numBrushes = brushesLump->filelen / sizeof(*brushes);
    numSides = sidesLump->filelen / sizeof(*sides);

    for (i = 0; i < numBrushes && numVolumes < MAX_CAUSTIC_VOLUMES; i++) {
        const int shaderNum = LittleLong(brushes[i].shaderNum);
        const int firstSide = LittleLong(brushes[i].firstSide);
        const int count = LittleLong(brushes[i].numSides);
        causticVolume_t* v = &volumes[numVolumes];
        int k, best = -1;

        if ((unsigned)shaderNum >= (unsigned)w->numShaders)
            continue;
        // water only: not lava, slime or fog
        if (!(w->shaders[shaderNum].contentFlags & CONTENTS_WATER) || (w->shaders[shaderNum].contentFlags & (CONTENTS_LAVA | CONTENTS_SLIME)))
            continue;
        if (count < 6 || firstSide < 0 || firstSide + count > numSides)
            continue;

        // the first six sides of a brush are its axial planes (as R_LoadFogs reads them)
        for (k = 0; k < 6; k++) {
            const int planeNum = LittleLong(sides[firstSide + k].planeNum);
            float d;

            if ((unsigned)planeNum >= (unsigned)w->numplanes)
                break;
            d = w->planes[planeNum].dist;
            if (k & 1)
                v->maxs[k >> 1] = d;
            else
                v->mins[k >> 1] = -d;
        }
        if (k < 6 || v->mins[0] >= v->maxs[0] || v->mins[1] >= v->maxs[1] || v->mins[2] >= v->maxs[2])
            continue;

        // the shader that shows: the top if it is a visible water, else any side that is
        for (k = -1; k < count && best < 0; k++) {
            const int s = LittleLong(sides[firstSide + (k < 0 ? 5 : k)].shaderNum);

            if ((unsigned)s < (unsigned)w->numShaders && CausticsVisibleWater(&w->shaders[s]))
                best = s;
        }
        tintShader[numVolumes] = best;
        v->surface = v->maxs[2];
        v->exposed = qtrue;
        numVolumes++;
    }

    // a box whose top is the bottom of another water box is not at the surface:
    // it takes that one's surface (a few passes settle stacks of three or more)
    for (pass = 0; pass < 4; pass++) {
        qboolean changed = qfalse;

        for (i = 0; i < numVolumes; i++) {
            causticVolume_t* a = &volumes[i];

            for (j = 0; j < numVolumes; j++) {
                const causticVolume_t* b = &volumes[j];

                if (i == j || fabs(b->mins[2] - a->maxs[2]) > 2.0f)
                    continue;
                if (b->mins[0] >= a->maxs[0] - 1.0f || b->maxs[0] <= a->mins[0] + 1.0f || b->mins[1] >= a->maxs[1] - 1.0f ||
                    b->maxs[1] <= a->mins[1] + 1.0f)
                    continue;
                a->exposed = qfalse;
                if (b->surface > a->surface) {
                    a->surface = b->surface;
                    changed = qtrue;
                }
            }
        }
        if (!changed)
            break;
    }

    // tints, once per shader
    for (i = 0; i < numVolumes; i++) {
        for (j = 0; j < i; j++) {
            if (tintShader[j] == tintShader[i])
                break;
        }
        if (j < i)
            VectorCopy(volumes[j].tint, volumes[i].tint);
        else if (tintShader[i] >= 0)
            CausticsShaderTint(w->shaders[tintShader[i]].shader, volumes[i].tint);
        else
            VectorSet(volumes[i].tint, 0.75f, 0.92f, 1.0f);
    }

    if (r_causticsDebug && r_causticsDebug->integer) {
        ri.Printf(PRINT_ALL, "caustics: %d water boxes\n", numVolumes);
        for (i = 0; i < numVolumes; i++) {
            const causticVolume_t* v = &volumes[i];

            ri.Printf(PRINT_ALL, "  (%.0f %.0f %.0f) - (%.0f %.0f %.0f) surface %.0f%s tint %.2f %.2f %.2f %s\n", v->mins[0], v->mins[1], v->mins[2],
                      v->maxs[0], v->maxs[1], v->maxs[2], v->surface, v->exposed ? "" : " (under another box)", v->tint[0], v->tint[1],
                      v->tint[2], tintShader[i] >= 0 ? w->shaders[tintShader[i]].shader : "-");
        }
    }
}

/*
=============================================================================
The pass
=============================================================================
*/

// The boxes go to the shader as mat4s (the uniform table has no vec4
// arrays): column 0 the mins and the surface height, 1 the maxs and whether
// the top is the surface, 2 the tint.
static struct {
    int count;
    float boxes[MAX_CAUSTIC_VIEW][16];
    vec3_t reach[2];  // all of them, grown by what the caustics reach around them
} view;

#define VMIN(i) (&view.boxes[i][0])
#define VMAX(i) (&view.boxes[i][4])
#define VTINT(i) (&view.boxes[i][8])

// raw uniform locations of the boxes and the pass constants, per program
enum { CU_VOLUMES, CU_CONSTS, CU_COUNT };
static const char* causticUniformNames[CU_COUNT] = {"u_CausticVolumes", "u_CausticConsts"};
static GLuint causticProgram[CAUSTICSDEF_COUNT];
static GLint causticLoc[CAUSTICSDEF_COUNT][CU_COUNT];

static GLuint timerQueries[4];
static qboolean timerPending[4];
static int timerIndex, timerFrames, timerSurfs;
static float timerSamples[256];

static int CausticsCompareFloats(const void* a, const void* b) {
    float fa = *(const float*)a, fb = *(const float*)b;

    return fa < fb ? -1 : fa > fb;
}

static void CausticsTimerBegin(void) {
    int i;

    if (!timerQueries[0])
        qglGenQueries(4, timerQueries);

    for (i = 0; i < 4; i++) {
        GLint available = 0;
        GLuint elapsed = 0;

        if (!timerPending[i])
            continue;
        qglGetQueryObjectiv(timerQueries[i], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            continue;
        qglGetQueryObjectuiv(timerQueries[i], GL_QUERY_RESULT, &elapsed);
        timerPending[i] = qfalse;
        if (timerFrames < (int)ARRAY_LEN(timerSamples))
            timerSamples[timerFrames++] = elapsed / 1.0e6f;
    }

    if (timerFrames >= MIN(r_causticsProfile->integer, (int)ARRAY_LEN(timerSamples))) {
        float sum = 0.0f;

        for (i = 0; i < timerFrames; i++)
            sum += timerSamples[i];
        qsort(timerSamples, timerFrames, sizeof(timerSamples[0]), CausticsCompareFloats);
        ri.Printf(PRINT_ALL, "caustics: %.3f ms avg, %.3f ms median, %.3f ms p99, %.3f ms worst over %d frames, %d surfaces in the last\n",
                  sum / timerFrames, timerSamples[timerFrames / 2], timerSamples[(timerFrames * 99) / 100], timerSamples[timerFrames - 1],
                  timerFrames, timerSurfs);
        timerFrames = 0;
    }

    if (timerPending[timerIndex]) {
        timerIndex = -1;
        return;
    }
    qglBeginQuery(GL_TIME_ELAPSED, timerQueries[timerIndex]);
}

static void CausticsTimerEnd(int numSurfs) {
    if (timerIndex < 0) {
        timerIndex = 0;
        return;
    }
    qglEndQuery(GL_TIME_ELAPSED);
    timerPending[timerIndex] = qtrue;
    timerIndex = (timerIndex + 1) % 4;
    timerSurfs = numSurfs;
}

static qboolean CausticsMainView(void) {
    if (!R_EffectActive(r_caustics) || !numVolumes || !tr.world || !tr.causticsImage)
        return qfalse;
    if ((backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || backEnd.viewParms.isPortal || backEnd.viewParms.targetFbo)
        return qfalse;
    if (backEnd.viewParms.flags & (VPF_SHADOWMAP | VPF_DEPTHSHADOW))
        return qfalse;
    return (qboolean)(tr.causticsShader[CAUSTICSDEF_STATIC].program != 0);
}

// The water boxes in front of the camera and near it, nearest first.
static void CausticsPickVolumes(void) {
    const float above = MAX(r_causticsAbove->value, 0.0f);
    const float far = MAX(r_causticsDistance->value, 64.0f);
    float dist[MAX_CAUSTIC_VIEW];
    int i, j, k;

    view.count = 0;
    ClearBounds(view.reach[0], view.reach[1]);

    for (i = 0; i < numVolumes; i++) {
        const causticVolume_t* v = &volumes[i];
        vec3_t mins, maxs, d;
        float dd;

        // what the caustics of this box can reach: the walls around it above the surface
        VectorCopy(v->mins, mins);
        VectorCopy(v->maxs, maxs);
        if (v->exposed && above > 0.0f) {
            mins[0] -= above;
            mins[1] -= above;
            maxs[0] += above;
            maxs[1] += above;
            maxs[2] += above;
        }

        for (k = 0; k < 3; k++)
            d[k] = MAX(MAX(mins[k] - backEnd.viewParms.or.origin[k], backEnd.viewParms.or.origin[k] - maxs[k]), 0.0f);
        dd = VectorLength(d);
        if (dd > far)
            continue;

        for (k = 0; k < 4; k++) {
            if (BoxOnPlaneSide(mins, maxs, &backEnd.viewParms.frustum[k]) == 2)
                break;
        }
        if (k < 4)
            continue;

        // insert, nearest first; past the limit the farthest goes
        for (j = view.count; j > 0 && dist[j - 1] > dd; j--) {
            if (j < MAX_CAUSTIC_VIEW) {
                dist[j] = dist[j - 1];
                Com_Memcpy(view.boxes[j], view.boxes[j - 1], sizeof(view.boxes[0]));
            }
        }
        if (j >= MAX_CAUSTIC_VIEW)
            continue;
        dist[j] = dd;
        Com_Memset(view.boxes[j], 0, sizeof(view.boxes[0]));
        VectorCopy(v->mins, VMIN(j));
        VMIN(j)[3] = v->surface;
        VectorCopy(v->maxs, VMAX(j));
        VMAX(j)[3] = v->exposed ? 1.0f : 0.0f;
        VectorCopy(v->tint, VTINT(j));
        if (view.count < MAX_CAUSTIC_VIEW)
            view.count++;
    }

    for (i = 0; i < view.count; i++) {
        vec3_t mins, maxs;

        VectorCopy(VMIN(i), mins);
        VectorCopy(VMAX(i), maxs);
        if (VMAX(i)[3] > 0.5f && above > 0.0f) {
            mins[0] -= above;
            mins[1] -= above;
            maxs[0] += above;
            maxs[1] += above;
            maxs[2] += above;
        }
        AddPointToBounds(mins, view.reach[0], view.reach[1]);
        AddPointToBounds(maxs, view.reach[0], view.reach[1]);
    }
}

/*
Whether a box may get caustics from the water boxes of the view: inside one,
or for the top of one that is the surface, in the band around and above it.
A flat face (normal not NULL) in that band only counts if it can catch light
thrown back off the water, as the shader decides: not a floor, and turned to
the water or hanging over it.  That keeps the floors and the backs of walls
around a pool out of the pass.
*/
static qboolean CausticsBoxReached(const vec3_t mins, const vec3_t maxs, const float* normal) {
    const float above = MAX(r_causticsAbove->value, 0.0f);
    int i;

    if (mins[0] > view.reach[1][0] || maxs[0] < view.reach[0][0] || mins[1] > view.reach[1][1] || maxs[1] < view.reach[0][1] ||
        mins[2] > view.reach[1][2] || maxs[2] < view.reach[0][2])
        return qfalse;

    for (i = 0; i < view.count; i++) {
        const float* vmin = VMIN(i);
        const float* vmax = VMAX(i);
        const float grow = vmax[3] > 0.5f ? above : 0.0f;

        if (mins[0] > vmax[0] + grow || maxs[0] < vmin[0] - grow || mins[1] > vmax[1] + grow || maxs[1] < vmin[1] - grow ||
            mins[2] > vmax[2] + grow || maxs[2] < vmin[2])
            continue;
        // under water, or no face to test: in
        if (!normal || (mins[0] <= vmax[0] + 1.0f && maxs[0] >= vmin[0] - 1.0f && mins[1] <= vmax[1] + 1.0f && maxs[1] >= vmin[1] - 1.0f &&
                        mins[2] <= vmax[2] + 1.0f))
            return qtrue;
        // only in the band above the water
        if (normal[2] > 0.7f)
            continue;
        if (normal[2] < -0.3f)
            return qtrue;
        {
            const float dx = (vmin[0] + vmax[0]) * 0.5f - (mins[0] + maxs[0]) * 0.5f;
            const float dy = (vmin[1] + vmax[1]) * 0.5f - (mins[1] + maxs[1]) * 0.5f;

            if (normal[0] * dx + normal[1] * dy > 0.0f)
                return qtrue;
        }
    }
    return qfalse;
}

// Whether a surface of the list may get caustics: its box against the water boxes of the view.
static qboolean CausticsSurfaceReached(const drawSurf_t* drawSurf, int entityNum) {
    const surfaceType_t type = *drawSurf->surface;
    vec3_t mins, maxs;

    if (type == SF_FACE || type == SF_GRID || type == SF_TRIANGLES) {
        const srfBspSurface_t* surf = (const srfBspSurface_t*)drawSurf->surface;

        VectorCopy(surf->cullBounds[0], mins);
        VectorCopy(surf->cullBounds[1], maxs);
    } else if (type == SF_EDGECHIP) {
        const srfEdgeChip_t* chip = (const srfEdgeChip_t*)drawSurf->surface;

        VectorCopy(chip->bounds[0], mins);
        VectorCopy(chip->bounds[1], maxs);
    } else if (entityNum != REFENTITYNUM_WORLD && (type == SF_VAO_MDVMESH || type == SF_MDV || type == SF_MDR || type == SF_IQM || type == SF_VAO_IQM)) {
        float radius = 64.0f;

        if (type == SF_VAO_MDVMESH) {
            const srfVaoMdvMesh_t* mesh = (const srfVaoMdvMesh_t*)drawSurf->surface;
            const trRefEntity_t* ent = &backEnd.refdef.entities[entityNum];

            if (mesh->mdvModel && mesh->mdvModel->numFrames > 0) {
                int frame = ent->e.frame;

                if (frame < 0 || frame >= mesh->mdvModel->numFrames)
                    frame = 0;
                radius = mesh->mdvModel->frames[frame].radius + VectorLength(mesh->mdvModel->frames[frame].localOrigin);
            }
        }
        VectorSet(mins, -radius, -radius, -radius);
        VectorSet(maxs, radius, radius, radius);
    } else {
        return qfalse;
    }

    if (entityNum != REFENTITYNUM_WORLD) {
        const trRefEntity_t* ent = &backEnd.refdef.entities[entityNum];
        float slack = 0.0f;

        if (ent->e.reType != RT_MODEL)
            return qfalse;
        // a brush model's surfaces are in its own space, which may also be turned
        if (type == SF_FACE || type == SF_GRID || type == SF_TRIANGLES || type == SF_EDGECHIP)
            slack = MAX(MAX(maxs[0] - mins[0], maxs[1] - mins[1]), maxs[2] - mins[2]) * 0.5f;
        VectorAdd(mins, ent->e.origin, mins);
        VectorAdd(maxs, ent->e.origin, maxs);
        mins[0] -= slack, mins[1] -= slack, mins[2] -= slack;
        maxs[0] += slack, maxs[1] += slack, maxs[2] += slack;
    }

    // flat world faces bring their plane
    return CausticsBoxReached(mins, maxs, entityNum == REFENTITYNUM_WORLD && type == SF_FACE ? ((const srfBspSurface_t*)drawSurf->surface)->cullPlane.normal : NULL);
}

/*
Where the caustic pass goes in the list of the view: after the last opaque
surface.  -1 when there is no pass this view.
*/
int RB_CausticsSplit(const drawSurf_t* drawSurfs, int numDrawSurfs) {
    int lo = 0, hi = numDrawSurfs;

    if (!CausticsMainView())
        return -1;

    // sorted by shader sort first: find the first one past the opaque
    while (lo < hi) {
        int mid = (lo + hi) / 2, entityNum, fogNum, dlighted, pshadowed;
        shader_t* shader;

        R_DecomposeSort(drawSurfs[mid].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (shader->sort <= SS_OPAQUE)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

shaderProgram_t* RB_CausticsProgram(void) {
    if (glState.vertexAnimation && tr.causticsShader[CAUSTICSDEF_VERTEX_ANIMATION].program)
        return &tr.causticsShader[CAUSTICSDEF_VERTEX_ANIMATION];
    if (glState.boneAnimation && tr.causticsShader[CAUSTICSDEF_BONE_ANIMATION].program)
        return &tr.causticsShader[CAUSTICSDEF_BONE_ANIMATION];
    return &tr.causticsShader[CAUSTICSDEF_STATIC];
}

// The pass constants, on each of the programs.
static void CausticsSetConstants(void) {
    const double t = backEnd.refdef.floatTime * MAX(r_causticsSpeed->value, 0.0f);
    const float far = MAX(r_causticsDistance->value, 64.0f);
    float consts[16];
    float *scroll = &consts[0], *params = &consts[4], *fade = &consts[8], *info = &consts[12];
    int i, k;

    // the layers drift apart; each offset is wrapped here in double, so the
    // pattern never jumps however long the map runs
    VectorSet4(scroll, (float)fmod(t * 0.031, 1.0), (float)fmod(t * 0.017, 1.0), (float)fmod(t * -0.022, 1.0), (float)fmod(t * 0.027, 1.0));
    VectorSet4(params, 1.0f / MAX(r_causticsScale->value, 8.0f), MAX(r_causticsIntensity->value, 0.0f), MAX(r_causticsAbove->value, 0.0f),
               (float)fmod(t * 0.9, 2.0 * M_PI));
    VectorSet4(fade, 1.0f / MAX(r_causticsDepth->value, 1.0f), far * 0.5f, 2.0f / far, Com_Clamp(0.0f, 1.0f, r_causticsShadow->value));
    VectorSet4(info, (float)view.count, (float)r_causticsDebug->integer, 0.0f, 0.0f);

    for (i = 0; i < CAUSTICSDEF_COUNT; i++) {
        shaderProgram_t* sp = &tr.causticsShader[i];

        if (!sp->program)
            continue;
        GLSL_BindProgram(sp);
        if (causticProgram[i] != sp->program) {
            causticProgram[i] = sp->program;
            for (k = 0; k < CU_COUNT; k++)
                causticLoc[i][k] = qglGetUniformLocation(sp->program, causticUniformNames[k]);
        }
        if (causticLoc[i][CU_VOLUMES] >= 0)
            qglUniformMatrix4fv(causticLoc[i][CU_VOLUMES], MAX(view.count, 1), GL_FALSE, &view.boxes[0][0]);
        if (causticLoc[i][CU_CONSTS] >= 0)
            qglUniformMatrix4fv(causticLoc[i][CU_CONSTS], 1, GL_FALSE, consts);
    }
}

/*
The batch state of one shader in the pass: where the light of the surface
comes from (for the shadow test), and the fog it is under.  Called by
RB_IterateStagesGeneric with the caustic program bound.
*/
void RB_CausticsBatch(shaderProgram_t* sp, const shaderCommands_t* input, qboolean world) {
    const shader_t* shader = input->shader;
    const image_t* lightmap = NULL;
    vec4_t enable;
    int i;

    for (i = 0; i < MAX_SHADER_STAGES && shader->stages[i] && !lightmap; i++) {
        const shaderStage_t* stage = shader->stages[i];

        if (stage->bundle[TB_LIGHTMAP].image[0] && stage->glslShaderGroup == tr.lightallShader && (stage->glslShaderIndex & LIGHTDEF_LIGHTTYPE_MASK) == LIGHTDEF_USE_LIGHTMAP)
            lightmap = stage->bundle[TB_LIGHTMAP].image[0];
        else if (stage->bundle[0].isLightmap)
            lightmap = stage->bundle[0].image[0];
        else if (stage->bundle[1].isLightmap)
            lightmap = stage->bundle[1].image[0];
    }

    // x: 0 vertex colour, 1 lightmap, 2 the entity's light grid sample; y: fogged
    VectorSet4(enable, 0.0f, input->fogNum && shader->fogPass ? 1.0f : 0.0f, 0.0f, 0.0f);
    if (lightmap && !r_fullbright->integer) {
        GL_BindToTMU((image_t*)lightmap, TB_LIGHTMAP);
        enable[0] = 1.0f;
    } else if (!world && backEnd.currentEntity) {
        vec3_t v;

        enable[0] = 2.0f;
        VectorScale(backEnd.currentEntity->ambientLight, 1.0f / 255.0f, v);
        GLSL_SetUniformVec3(sp, UNIFORM_AMBIENTLIGHT, v);
        VectorScale(backEnd.currentEntity->directedLight, 1.0f / 255.0f, v);
        GLSL_SetUniformVec3(sp, UNIFORM_DIRECTEDLIGHT, v);
    }
    if (enable[1] > 0.0f) {
        const fog_t* fog = tr.world->fogs + input->fogNum;
        vec4_t color;

        VectorSet4(color, 0.0f, 0.0f, 0.0f, ((const unsigned char*)(&fog->colorInt))[3] / 255.0f);
        GLSL_SetUniformVec4(sp, UNIFORM_COLOR, color);
    }
    GLSL_SetUniformVec4(sp, UNIFORM_ENABLETEXTURES, enable);
    GL_BindToTMU(tr.causticsImage, TB_DIFFUSEMAP);
}

/*
The caustic pass of a view: the opaque surfaces drawSurfs[0 .. numOpaque)
are drawn, and their depth is in the buffer.
*/
void RB_CausticsPass(drawSurf_t* drawSurfs, int numOpaque) {
    static drawSurf_t list[MAX_DRAWSURFS];
    int i, num = 0;
    qboolean timing;

    if (!CausticsMainView() || numOpaque <= 0)
        return;

    CausticsPickVolumes();
    if (!view.count)
        return;

    for (i = 0; i < numOpaque && num < MAX_DRAWSURFS; i++) {
        shader_t* shader;
        int entityNum, fogNum, dlighted, pshadowed;

        R_DecomposeSort(drawSurfs[i].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        // 3: every surface the boxes reach, and whether it is drawn
        if (r_causticsDebug->integer == 3 && shader && CausticsSurfaceReached(&drawSurfs[i], entityNum))
            ri.Printf(PRINT_ALL, "caustics: %s sort %.0f stages %d atest %d flags %x contents %x type %d entity %d\n", shader->name, shader->sort,
                      shader->numUnfoggedPasses, shader->stages[0] ? (int)(shader->stages[0]->stateBits & GLS_ATEST_BITS) : -1, shader->surfaceFlags,
                      shader->contentFlags, (int)*drawSurfs[i].surface, entityNum);
        if (!shader || shader->sort != SS_OPAQUE || !shader->stages[0])
            continue;
        // alpha tested: the pass has no alpha test, it would light the holes
        if (shader->stages[0]->stateBits & GLS_ATEST_BITS)
            continue;
        if ((shader->surfaceFlags & (SURF_SKY | SURF_NODRAW)) || (shader->contentFlags & (CONTENTS_WATER | CONTENTS_LAVA | CONTENTS_SLIME | CONTENTS_FOG)))
            continue;
        if (!CausticsSurfaceReached(&drawSurfs[i], entityNum))
            continue;
        list[num++] = drawSurfs[i];
    }

    if (r_causticsDebug->integer == 1 || r_causticsDebug->integer == 3) {
        ri.Printf(PRINT_ALL, "caustics: %d water boxes in view, %d of %d opaque surfaces drawn\n", view.count, num, numOpaque);
        ri.Cvar_Set("r_causticsDebug", "0");
    }
    if (!num)
        return;

    timing = r_causticsProfile->integer > 0 && glRefConfig.occlusionQuery;
    if (timing)
        CausticsTimerBegin();

    CausticsSetConstants();

    // colour only: the alpha of the target is left as the main pass wrote it
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], GL_FALSE);
    backEnd.depthFill = qtrue;
    backEnd.causticFill = qtrue;
    RB_RenderDrawSurfList(list, num);
    backEnd.causticFill = qfalse;
    backEnd.depthFill = qfalse;
    qglDisable(GL_POLYGON_OFFSET_FILL);
    qglColorMask(!backEnd.colorMask[0], !backEnd.colorMask[1], !backEnd.colorMask[2], !backEnd.colorMask[3]);

    if (timing)
        CausticsTimerEnd(num);
}

const char* R_CausticsStatus(void) {
    static char buf[64];

    if (!tr.causticsShader[CAUSTICSDEF_STATIC].program || !tr.causticsImage)
        return NULL;
    Com_sprintf(buf, sizeof(buf), "%d water boxes in this map", numVolumes);
    return buf;
}
