/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#include "tr_local.h"

#define MAX_VERTS_ON_POLY 64

#define MARKER_OFFSET 0

#define SIDE_FRONT 0
#define SIDE_BACK 1
#define SIDE_ON 2
static void R_ChopPolyBehindPlane(int numInPoints, vec3_t inPoints[MAX_VERTS_ON_POLY], int* numOutPoints, vec3_t outPoints[MAX_VERTS_ON_POLY], vec3_t normal, vec_t dist, vec_t epsilon) {
    float dists[MAX_VERTS_ON_POLY + 4] = {0};
    int sides[MAX_VERTS_ON_POLY + 4] = {0};
    int counts[3];
    float dot;
    int i, j;
    float *p1, *p2, *clip;
    float d;

    if (numInPoints >= MAX_VERTS_ON_POLY - 2) {
        *numOutPoints = 0;
        return;
    }

    counts[0] = counts[1] = counts[2] = 0;

    for (i = 0; i < numInPoints; i++) {
        dot = DotProduct(inPoints[i], normal);
        dot -= dist;
        dists[i] = dot;
        if (dot > epsilon) {
            sides[i] = SIDE_FRONT;
        } else if (dot < -epsilon) {
            sides[i] = SIDE_BACK;
        } else {
            sides[i] = SIDE_ON;
        }
        counts[sides[i]]++;
    }
    sides[i] = sides[0];
    dists[i] = dists[0];

    *numOutPoints = 0;

    if (!counts[0]) {
        return;
    }
    if (!counts[1]) {
        *numOutPoints = numInPoints;
        Com_Memcpy(outPoints, inPoints, numInPoints * sizeof(vec3_t));
        return;
    }

    for (i = 0; i < numInPoints; i++) {
        p1 = inPoints[i];
        clip = outPoints[*numOutPoints];

        if (sides[i] == SIDE_ON) {
            VectorCopy(p1, clip);
            (*numOutPoints)++;
            continue;
        }

        if (sides[i] == SIDE_FRONT) {
            VectorCopy(p1, clip);
            (*numOutPoints)++;
            clip = outPoints[*numOutPoints];
        }

        if (sides[i + 1] == SIDE_ON || sides[i + 1] == sides[i]) {
            continue;
        }

        p2 = inPoints[(i + 1) % numInPoints];

        d = dists[i] - dists[i + 1];
        if (d == 0) {
            dot = 0;
        } else {
            dot = dists[i] / d;
        }

        for (j = 0; j < 3; j++) {
            clip[j] = p1[j] + dot * (p2[j] - p1[j]);
        }

        (*numOutPoints)++;
    }
}

/*
=============================================================================

SURFACE AWARE MARKS (MARKF_OPAQUE / MARKF_PROBE, FX-16)

Stock marks are clipped to the triangles of every markable surface in the
projection box and drawn with the mark's own shader. Nothing looks at how the
surface itself is drawn, so a mark on a grate covers its holes and a mark on a
window paints opaque colour on the glass.

With MARKF_OPAQUE the surface's shader is classified first. Blended surfaces,
decals and sky get no fragments. On an alpha tested surface the stage that
does the alpha test is found, its image is read back from disk once into a
coverage mask, the fragment is mapped to texels through the triangle's own
texture coordinates (and static tcMods), and only the parts over opaque texels
are kept: the texel grid is merged into rectangles and the fragment is
clipped to each one. What lies behind the holes is in the projection box too,
so it gets its own fragments and shows through.

r_markCaps (read only) bit 0 says the options are there.

=============================================================================
*/

#define MARKMASK_MAX 64
#define MARKMASK_DIM 256
#define MARKMASK_GRID 64
#define MARKMASK_RECTS 48

enum {
    MARKKIND_SKIP,
    MARKKIND_OPAQUE,
    MARKKIND_ALPHA,
    MARKKIND_BLENDED
};

typedef struct {
    char name[MAX_QPATH];
    const image_t* image;
    unsigned atest;
    int w, h;  // 0: unreadable, treat every texel as a hole
    byte* opaque;
} markMask_t;

typedef struct {
    vec3_t gu, gv;  // texel coordinates of a point X on the triangle: u = gu.X + cu
    float cu, cv;
} markTexMap_t;

void R_LoadImage(const char* name, byte** pic, int* width, int* height, GLenum* picFormat, int* numMips);

static cvar_t* r_markCaps;
static markMask_t markMasks[MARKMASK_MAX];
static int numMarkMasks;

// per call state of R_MarkFragments, read by R_AddMarkFragments
static struct {
    int flags;
    int kind;
    const shaderStage_t* stage;
    markMask_t* mask;
    qboolean mapValid;
    markTexMap_t map;
    int probe;
} markCtx;

static shader_t* markBoxShaders[64];

static int R_MarkResult(int returnedFragments) {
    return (markCtx.flags & MARKF_PROBE) ? markCtx.probe : returnedFragments;
}
static shader_t** markBoxShaderList;

void R_MarkInit(void) {
    r_markCaps = ri.Cvar_Get("r_markCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_markCaps, "Mark options this renderer has: bit 0 marks that skip blended surfaces and the holes of alpha tested ones.\nRead only.");
    ri.Cvar_Set("r_markCaps", "1");
}

void R_MarkShutdown(void) {
    int i;

    for (i = 0; i < numMarkMasks; i++) {
        if (markMasks[i].opaque) {
            ri.Free(markMasks[i].opaque);
        }
    }
    Com_Memset(markMasks, 0, sizeof(markMasks));
    numMarkMasks = 0;
    if (r_markCaps) {
        ri.Cvar_Set("r_markCaps", "0");
    }
}

static int R_MarkSurfaceKind(const shader_t* sh, const shaderStage_t** alphaStage) {
    int i;

    *alphaStage = NULL;
    if (sh->isSky || sh->sort < SS_OPAQUE || sh->sort == SS_DECAL) {
        return MARKKIND_SKIP;
    }
    for (i = 0; i < MAX_SHADER_STAGES && sh->stages[i] && sh->stages[i]->active; i++) {
        if (sh->stages[i]->stateBits & GLS_ATEST_BITS) {
            *alphaStage = sh->stages[i];
            return MARKKIND_ALPHA;
        }
    }
    return sh->sort > SS_OPAQUE ? MARKKIND_BLENDED : MARKKIND_OPAQUE;
}

static qboolean R_MarkTexelOpaque(unsigned atest, int a) {
    switch (atest) {
        case GLS_ATEST_GT_0: return (qboolean)(a > 0);
        case GLS_ATEST_LT_80: return (qboolean)(a < 128);
        default: return (qboolean)(a >= 128);
    }
}

/* The coverage of an alpha tested stage, read back from its image file once. */
static markMask_t* R_MarkGetMask(const shaderStage_t* stage) {
    const image_t* image = stage->bundle[0].image[0];
    unsigned atest = stage->stateBits & GLS_ATEST_BITS;
    markMask_t* m;
    byte* pic;
    int i, x, y, w, h, numMips;
    GLenum format;

    if (!image) {
        return NULL;
    }
    for (i = 0; i < numMarkMasks; i++) {
        m = &markMasks[i];
        if (m->image == image && m->atest == atest && !Q_stricmp(m->name, image->imgName)) {
            return m;
        }
    }
    if (numMarkMasks == MARKMASK_MAX) {
        return NULL;
    }

    m = &markMasks[numMarkMasks++];
    Q_strncpyz(m->name, image->imgName, sizeof(m->name));
    m->image = image;
    m->atest = atest;

    R_LoadImage(image->imgName, &pic, &w, &h, &format, &numMips);
    if (!pic || format != GL_RGBA8 || w <= 0 || h <= 0) {
        if (pic) {
            ri.Free(pic);
        }
        ri.Printf(PRINT_DEVELOPER, "marks: no coverage for %s, no marks on it\n", image->imgName);
        return m;
    }
    m->w = w < MARKMASK_DIM ? w : MARKMASK_DIM;
    m->h = h < MARKMASK_DIM ? h : MARKMASK_DIM;
    m->opaque = ri.Malloc(m->w * m->h);
    for (y = 0; y < m->h; y++) {
        const byte* row = pic + (size_t)(y * h / m->h) * w * 4;

        for (x = 0; x < m->w; x++) {
            m->opaque[y * m->w + x] = (byte)R_MarkTexelOpaque(atest, row[(x * w / m->w) * 4 + 3]);
        }
    }
    ri.Free(pic);
    return m;
}

/* Texel coordinates over one triangle, through its texture coordinates and the stage's static tcMods. */
static qboolean R_MarkTexMap(const vec3_t xyz[3], const vec2_t st[3], const shaderStage_t* stage, int w, int h, markTexMap_t* map) {
    const textureBundle_t* b = &stage->bundle[0];
    vec3_t e1, e2, ga, gb, gs, gt;
    float d11, d12, d22, det, cs, ct;
    int i;

    if (b->tcGen != TCGEN_TEXTURE || b->numImageAnimations > 1) {
        return qfalse;
    }
    VectorSubtract(xyz[1], xyz[0], e1);
    VectorSubtract(xyz[2], xyz[0], e2);
    d11 = DotProduct(e1, e1);
    d12 = DotProduct(e1, e2);
    d22 = DotProduct(e2, e2);
    det = d11 * d22 - d12 * d12;
    if (det < 1e-6f) {
        return qfalse;
    }
    // barycentric gradients: alpha = ga.(X - A), beta = gb.(X - A)
    for (i = 0; i < 3; i++) {
        ga[i] = (d22 * e1[i] - d12 * e2[i]) / det;
        gb[i] = (d11 * e2[i] - d12 * e1[i]) / det;
    }
    for (i = 0; i < 3; i++) {
        gs[i] = (st[1][0] - st[0][0]) * ga[i] + (st[2][0] - st[0][0]) * gb[i];
        gt[i] = (st[1][1] - st[0][1]) * ga[i] + (st[2][1] - st[0][1]) * gb[i];
    }
    cs = st[0][0] - DotProduct(gs, xyz[0]);
    ct = st[0][1] - DotProduct(gt, xyz[0]);

    for (i = 0; i < b->numTexMods; i++) {
        const texModInfo_t* tm = &b->texMods[i];
        vec3_t ns, nt;
        float ncs, nct;

        if (tm->type == TMOD_SCALE) {
            VectorScale(gs, tm->scale[0], gs);
            VectorScale(gt, tm->scale[1], gt);
            cs *= tm->scale[0];
            ct *= tm->scale[1];
        } else if (tm->type == TMOD_TRANSFORM) {
            VectorScale(gs, tm->matrix[0][0], ns);
            VectorMA(ns, tm->matrix[1][0], gt, ns);
            VectorScale(gs, tm->matrix[0][1], nt);
            VectorMA(nt, tm->matrix[1][1], gt, nt);
            ncs = cs * tm->matrix[0][0] + ct * tm->matrix[1][0] + tm->translate[0];
            nct = cs * tm->matrix[0][1] + ct * tm->matrix[1][1] + tm->translate[1];
            VectorCopy(ns, gs);
            VectorCopy(nt, gt);
            cs = ncs;
            ct = nct;
        } else if (tm->type != TMOD_NONE) {
            return qfalse;  // moving texture: no fixed coverage
        }
    }

    VectorScale(gs, w, map->gu);
    VectorScale(gt, h, map->gv);
    map->cu = cs * w;
    map->cv = ct * h;
    return qtrue;
}

static void R_MarkSetTriangle(const srfVert_t* a, const srfVert_t* b, const srfVert_t* c) {
    vec3_t xyz[3];
    vec2_t st[3];

    markCtx.mapValid = qfalse;
    if (markCtx.kind != MARKKIND_ALPHA || !markCtx.mask || !markCtx.mask->w) {
        return;
    }
    VectorCopy(a->xyz, xyz[0]);
    VectorCopy(b->xyz, xyz[1]);
    VectorCopy(c->xyz, xyz[2]);
    st[0][0] = a->st[0];
    st[0][1] = a->st[1];
    st[1][0] = b->st[0];
    st[1][1] = b->st[1];
    st[2][0] = c->st[0];
    st[2][1] = c->st[1];
    markCtx.mapValid = R_MarkTexMap(xyz, st, markCtx.stage, markCtx.mask->w, markCtx.mask->h, &markCtx.map);
}

static int R_MarkCellOpaque(const markMask_t* m, int cx, int cy, int k) {
    int i, j, n, hits, step, x, y;

    n = k <= 4 ? k : 4;
    step = k / n;
    hits = 0;
    for (j = 0; j < n; j++) {
        y = cy * k + j * step + step / 2;
        y %= m->h;
        if (y < 0) {
            y += m->h;
        }
        for (i = 0; i < n; i++) {
            x = cx * k + i * step + step / 2;
            x %= m->w;
            if (x < 0) {
                x += m->w;
            }
            hits += m->opaque[y * m->w + x];
        }
    }
    return hits * 2 >= n * n;
}

static void R_MarkAddFragment(int numPoints, vec3_t points[MAX_VERTS_ON_POLY], int maxPoints, float* pointBuffer,
                              int maxFragments, markFragment_t* fragmentBuffer, int* returnedPoints, int* returnedFragments) {
    markFragment_t* mf;

    if (numPoints + (*returnedPoints) > maxPoints || *returnedFragments >= maxFragments) {
        return;
    }
    mf = fragmentBuffer + (*returnedFragments);
    mf->firstPoint = (*returnedPoints);
    mf->numPoints = numPoints;
    Com_Memcpy(pointBuffer + (*returnedPoints) * 3, points, numPoints * sizeof(vec3_t));
    (*returnedPoints) += numPoints;
    (*returnedFragments)++;
}

/*
Keep the parts of a clipped fragment that lie over opaque texels. Returns how
many pieces it has (0: all holes); with probeOnly nothing is written.
*/
static int R_MarkEmitMasked(int numPoints, vec3_t points[MAX_VERTS_ON_POLY], qboolean probeOnly, int maxPoints, float* pointBuffer,
                            int maxFragments, markFragment_t* fragmentBuffer, int* returnedPoints, int* returnedFragments) {
    static byte grid[MARKMASK_GRID * MARKMASK_GRID];
    int rects[MARKMASK_RECTS][4];  // x0 x1 y0 y1, in cells, inclusive
    qboolean open[MARKMASK_RECTS];
    const markMask_t* m = markCtx.mask;
    const markTexMap_t* map = &markCtx.map;
    float umin, umax, vmin, vmax, u, v, lu, lv;
    int i, j, k, x0, y0, nx, ny, count, numRects, budget;
    vec3_t nu, nv;

    if (!m || !m->w || !markCtx.mapValid) {
        return 0;  // never paint over what may be a hole
    }

    umin = vmin = 1e30f;
    umax = vmax = -1e30f;
    for (i = 0; i < numPoints; i++) {
        u = DotProduct(map->gu, points[i]) + map->cu;
        v = DotProduct(map->gv, points[i]) + map->cv;
        umin = MIN(umin, u);
        umax = MAX(umax, u);
        vmin = MIN(vmin, v);
        vmax = MAX(vmax, v);
    }
    lu = VectorLength(map->gu);
    lv = VectorLength(map->gv);
    if (lu < 1e-6f || lv < 1e-6f) {
        return 0;
    }
    VectorScale(map->gu, 1.0f / lu, nu);
    VectorScale(map->gv, 1.0f / lv, nv);

    budget = probeOnly ? MARKMASK_RECTS : MIN(MARKMASK_RECTS, maxFragments - *returnedFragments);
    if (budget <= 0) {
        return 0;
    }

    for (k = 1; k <= 65536; k *= 2) {
        x0 = (int)floor(umin / k);
        y0 = (int)floor(vmin / k);
        nx = (int)floor(umax / k) - x0 + 1;
        ny = (int)floor(vmax / k) - y0 + 1;
        if (nx > MARKMASK_GRID || ny > MARKMASK_GRID) {
            continue;
        }

        count = 0;
        for (j = 0; j < ny; j++) {
            for (i = 0; i < nx; i++) {
                grid[j * nx + i] = (byte)R_MarkCellOpaque(m, x0 + i, y0 + j, k);
                count += grid[j * nx + i];
            }
        }
        if (!count) {
            return 0;
        }
        if (count == nx * ny) {
            if (!probeOnly) {
                R_MarkAddFragment(numPoints, points, maxPoints, pointBuffer, maxFragments, fragmentBuffer, returnedPoints, returnedFragments);
            }
            return 1;
        }
        if (probeOnly) {
            return count;
        }

        // merge the runs of each row with identical runs of the row above
        numRects = 0;
        for (j = 0; j < ny && numRects <= budget; j++) {
            for (i = 0; i < numRects; i++) {
                open[i] = (qboolean)(rects[i][3] == j - 1);
            }
            for (i = 0; i < nx && numRects <= budget;) {
                int a, r;

                if (!grid[j * nx + i]) {
                    i++;
                    continue;
                }
                a = i;
                while (i < nx && grid[j * nx + i]) {
                    i++;
                }
                for (r = 0; r < numRects; r++) {
                    if (open[r] && rects[r][0] == a && rects[r][1] == i - 1) {
                        rects[r][3] = j;
                        open[r] = qfalse;
                        break;
                    }
                }
                if (r == numRects) {
                    if (numRects == budget) {
                        numRects++;  // over budget: coarser cells
                        break;
                    }
                    rects[numRects][0] = a;
                    rects[numRects][1] = i - 1;
                    rects[numRects][2] = j;
                    rects[numRects][3] = j;
                    open[numRects] = qfalse;
                    numRects++;
                }
            }
        }
        if (numRects > budget) {
            if (nx == 1 && ny == 1) {
                return 0;
            }
            continue;
        }

        count = 0;
        for (i = 0; i < numRects; i++) {
            vec3_t buf[2][MAX_VERTS_ON_POLY], neg;
            float lo, hi;
            int n, pp;

            Com_Memcpy(buf[0], points, numPoints * sizeof(vec3_t));
            n = numPoints;
            pp = 0;

            lo = (float)((x0 + rects[i][0]) * k);
            hi = (float)((x0 + rects[i][1] + 1) * k);
            R_ChopPolyBehindPlane(n, buf[pp], &n, buf[!pp], nu, (lo - map->cu) / lu, 0);
            pp ^= 1;
            VectorNegate(nu, neg);
            if (n) {
                R_ChopPolyBehindPlane(n, buf[pp], &n, buf[!pp], neg, (map->cu - hi) / lu, 0);
                pp ^= 1;
            }
            lo = (float)((y0 + rects[i][2]) * k);
            hi = (float)((y0 + rects[i][3] + 1) * k);
            if (n) {
                R_ChopPolyBehindPlane(n, buf[pp], &n, buf[!pp], nv, (lo - map->cv) / lv, 0);
                pp ^= 1;
            }
            VectorNegate(nv, neg);
            if (n) {
                R_ChopPolyBehindPlane(n, buf[pp], &n, buf[!pp], neg, (map->cv - hi) / lv, 0);
                pp ^= 1;
            }
            if (n >= 3) {
                R_MarkAddFragment(n, buf[pp], maxPoints, pointBuffer, maxFragments, fragmentBuffer, returnedPoints, returnedFragments);
                count++;
            }
        }
        return count;
    }
    return 0;
}

void R_BoxSurfaces_r(mnode_t* node, vec3_t mins, vec3_t maxs, surfaceType_t** list, int listsize, int* listlength, vec3_t dir) {
    int s, c;
    msurface_t* surf;
    int* mark;

    while (node->contents == -1) {
        s = BoxOnPlaneSide(mins, maxs, node->plane);
        if (s == 1) {
            node = node->children[0];
        } else if (s == 2) {
            node = node->children[1];
        } else {
            R_BoxSurfaces_r(node->children[0], mins, maxs, list, listsize, listlength, dir);
            node = node->children[1];
        }
    }

    mark = tr.world->marksurfaces + node->firstmarksurface;
    c = node->nummarksurfaces;
    while (c--) {
        int* surfViewCount;
        if (*listlength >= listsize)
            break;
        surfViewCount = &tr.world->surfacesViewCount[*mark];
        surf = tr.world->surfaces + *mark;
        if ((surf->shader->surfaceFlags & (SURF_NOIMPACT | SURF_NOMARKS)) || (surf->shader->contentFlags & CONTENTS_FOG)) {
            *surfViewCount = tr.viewCount;
        }
        else if (*(surf->data) == SF_FACE) {
            s = BoxOnPlaneSide(mins, maxs, &surf->cullinfo.plane);
            if (s == 1 || s == 2) {
                *surfViewCount = tr.viewCount;
            } else if (DotProduct(surf->cullinfo.plane.normal, dir) > -0.5) {
                *surfViewCount = tr.viewCount;
            }
        } else if (*(surf->data) != SF_GRID &&
                   *(surf->data) != SF_TRIANGLES)
            *surfViewCount = tr.viewCount;
        if (*surfViewCount != tr.viewCount) {
            *surfViewCount = tr.viewCount;
            if (markBoxShaderList) {
                markBoxShaderList[*listlength] = surf->shader;
            }
            list[*listlength] = surf->data;
            (*listlength)++;
        }
        mark++;
    }
}

void R_AddMarkFragments(int numClipPoints, vec3_t clipPoints[2][MAX_VERTS_ON_POLY], int numPlanes, vec3_t* normals, float* dists, int maxPoints, vec3_t pointBuffer, int maxFragments, markFragment_t* fragmentBuffer, int* returnedPoints, int* returnedFragments, vec3_t mins, vec3_t maxs) {
    int pingPong, i;
    markFragment_t* mf;

    pingPong = 0;

    for (i = 0; i < numPlanes; i++) {
        R_ChopPolyBehindPlane(numClipPoints, clipPoints[pingPong],
                              &numClipPoints, clipPoints[!pingPong],
                              normals[i], dists[i], 0.5);
        pingPong ^= 1;
        if (numClipPoints == 0) {
            break;
        }
    }
    if (numClipPoints == 0) {
        return;
    }

    if (markCtx.flags) {
        // MARKF_OPAQUE / MARKF_PROBE: only the parts that stop blood
        if (markCtx.flags & MARKF_PROBE) {
            int hit;

            if (markCtx.kind == MARKKIND_BLENDED) {
                hit = MARKPROBE_BLENDED;
            } else if (markCtx.kind == MARKKIND_ALPHA && markCtx.mask && markCtx.mask->w && markCtx.mapValid) {
                hit = R_MarkEmitMasked(numClipPoints, clipPoints[pingPong], qtrue, 0, NULL, 0, NULL, NULL, NULL) ? MARKPROBE_OPAQUE : MARKPROBE_HOLE;
            } else {
                hit = MARKPROBE_OPAQUE;
            }
            markCtx.probe = MAX(markCtx.probe, hit);
            return;
        }
        if (markCtx.kind == MARKKIND_ALPHA) {
            R_MarkEmitMasked(numClipPoints, clipPoints[pingPong], qfalse, maxPoints, pointBuffer, maxFragments, fragmentBuffer,
                             returnedPoints, returnedFragments);
            return;
        }
    }

    if (numClipPoints + (*returnedPoints) > maxPoints) {
        return;
    }

    mf = fragmentBuffer + (*returnedFragments);
    mf->firstPoint = (*returnedPoints);
    mf->numPoints = numClipPoints;
    Com_Memcpy(pointBuffer + (*returnedPoints) * 3, clipPoints[pingPong], numClipPoints * sizeof(vec3_t));

    (*returnedPoints) += numClipPoints;
    (*returnedFragments)++;
}

int R_MarkFragments(int numPoints, const vec3_t* points, const vec3_t projection, int maxPoints, vec3_t pointBuffer, int maxFragments, markFragment_t* fragmentBuffer) {
    int numsurfaces, numPlanes;
    int i, j, k, m, n;
    surfaceType_t* surfaces[64];
    vec3_t mins, maxs;
    int returnedFragments;
    int returnedPoints;
    vec3_t normals[MAX_VERTS_ON_POLY + 2];
    float dists[MAX_VERTS_ON_POLY + 2];
    vec3_t clipPoints[2][MAX_VERTS_ON_POLY];
    int numClipPoints;
    float* v;
    srfBspSurface_t* cv;
    glIndex_t* tri;
    srfVert_t* dv;
    vec3_t normal;
    vec3_t projectionDir;
    vec3_t v1, v2;

    markCtx.flags = numPoints & (MARKF_OPAQUE | MARKF_PROBE);
    markCtx.kind = MARKKIND_OPAQUE;
    markCtx.mapValid = qfalse;
    markCtx.probe = MARKPROBE_NONE;
    numPoints &= MARKF_POINTS;

    if (numPoints <= 0) {
        return 0;
    }

    tr.viewCount++;

    VectorNormalize2(projection, projectionDir);
    ClearBounds(mins, maxs);
    for (i = 0; i < numPoints; i++) {
        vec3_t temp;

        AddPointToBounds(points[i], mins, maxs);
        VectorAdd(points[i], projection, temp);
        AddPointToBounds(temp, mins, maxs);
        VectorMA(points[i], -20, projectionDir, temp);
        AddPointToBounds(temp, mins, maxs);
    }

    if (numPoints > MAX_VERTS_ON_POLY)
        numPoints = MAX_VERTS_ON_POLY;
    for (i = 0; i < numPoints; i++) {
        VectorSubtract(points[(i + 1) % numPoints], points[i], v1);
        VectorAdd(points[i], projection, v2);
        VectorSubtract(points[i], v2, v2);
        CrossProduct(v1, v2, normals[i]);
        VectorNormalizeFast(normals[i]);
        dists[i] = DotProduct(normals[i], points[i]);
    }
    VectorCopy(projectionDir, normals[numPoints]);
    dists[numPoints] = DotProduct(normals[numPoints], points[0]) - 32;
    VectorCopy(projectionDir, normals[numPoints + 1]);
    VectorInverse(normals[numPoints + 1]);
    dists[numPoints + 1] = DotProduct(normals[numPoints + 1], points[0]) - 20;
    numPlanes = numPoints + 2;

    numsurfaces = 0;
    markBoxShaderList = markCtx.flags ? markBoxShaders : NULL;
    R_BoxSurfaces_r(tr.world->nodes, mins, maxs, surfaces, 64, &numsurfaces, projectionDir);
    markBoxShaderList = NULL;

    returnedPoints = 0;
    returnedFragments = 0;

    for (i = 0; i < numsurfaces; i++) {
        if (markCtx.flags) {
            markCtx.kind = R_MarkSurfaceKind(markBoxShaders[i], &markCtx.stage);
            markCtx.mask = NULL;
            if (markCtx.kind == MARKKIND_SKIP || (markCtx.kind == MARKKIND_BLENDED && !(markCtx.flags & MARKF_PROBE))) {
                continue;
            }
            if (markCtx.kind == MARKKIND_ALPHA) {
                markCtx.mask = R_MarkGetMask(markCtx.stage);
            }
        }
        if (*surfaces[i] == SF_GRID) {
            cv = (srfBspSurface_t*)surfaces[i];
            for (m = 0; m < cv->height - 1; m++) {
                for (n = 0; n < cv->width - 1; n++) {
                    vec3_t fNormal;

                    numClipPoints = 3;

                    dv = cv->verts + m * cv->width + n;
                    R_MarkSetTriangle(&dv[0], &dv[cv->width], &dv[1]);

                    VectorCopy(dv[0].xyz, clipPoints[0][0]);
                    R_VaoUnpackNormal(fNormal, dv[0].normal);
                    VectorMA(clipPoints[0][0], MARKER_OFFSET, fNormal, clipPoints[0][0]);
                    VectorCopy(dv[cv->width].xyz, clipPoints[0][1]);
                    R_VaoUnpackNormal(fNormal, dv[cv->width].normal);
                    VectorMA(clipPoints[0][1], MARKER_OFFSET, fNormal, clipPoints[0][1]);
                    VectorCopy(dv[1].xyz, clipPoints[0][2]);
                    R_VaoUnpackNormal(fNormal, dv[1].normal);
                    VectorMA(clipPoints[0][2], MARKER_OFFSET, fNormal, clipPoints[0][2]);
                    VectorSubtract(clipPoints[0][0], clipPoints[0][1], v1);
                    VectorSubtract(clipPoints[0][2], clipPoints[0][1], v2);
                    CrossProduct(v1, v2, normal);
                    VectorNormalizeFast(normal);
                    if (DotProduct(normal, projectionDir) < -0.1) {
                        R_AddMarkFragments(numClipPoints, clipPoints,
                                           numPlanes, normals, dists,
                                           maxPoints, pointBuffer,
                                           maxFragments, fragmentBuffer,
                                           &returnedPoints, &returnedFragments, mins, maxs);

                        if (returnedFragments == maxFragments) {
                            return R_MarkResult(returnedFragments);
                        }
                    }

                    R_MarkSetTriangle(&dv[1], &dv[cv->width], &dv[cv->width + 1]);
                    VectorCopy(dv[1].xyz, clipPoints[0][0]);
                    R_VaoUnpackNormal(fNormal, dv[1].normal);
                    VectorMA(clipPoints[0][0], MARKER_OFFSET, fNormal, clipPoints[0][0]);
                    VectorCopy(dv[cv->width].xyz, clipPoints[0][1]);
                    R_VaoUnpackNormal(fNormal, dv[cv->width].normal);
                    VectorMA(clipPoints[0][1], MARKER_OFFSET, fNormal, clipPoints[0][1]);
                    VectorCopy(dv[cv->width + 1].xyz, clipPoints[0][2]);
                    R_VaoUnpackNormal(fNormal, dv[cv->width + 1].normal);
                    VectorMA(clipPoints[0][2], MARKER_OFFSET, fNormal, clipPoints[0][2]);
                    VectorSubtract(clipPoints[0][0], clipPoints[0][1], v1);
                    VectorSubtract(clipPoints[0][2], clipPoints[0][1], v2);
                    CrossProduct(v1, v2, normal);
                    VectorNormalizeFast(normal);
                    if (DotProduct(normal, projectionDir) < -0.05) {
                        R_AddMarkFragments(numClipPoints, clipPoints,
                                           numPlanes, normals, dists,
                                           maxPoints, pointBuffer,
                                           maxFragments, fragmentBuffer,
                                           &returnedPoints, &returnedFragments, mins, maxs);

                        if (returnedFragments == maxFragments) {
                            return R_MarkResult(returnedFragments);
                        }
                    }
                }
            }
        } else if (*surfaces[i] == SF_FACE) {
            srfBspSurface_t* surf = (srfBspSurface_t*)surfaces[i];

            if (DotProduct(surf->cullPlane.normal, projectionDir) > -0.5) {
                continue;
            }

            for (k = 0, tri = surf->indexes; k < surf->numIndexes; k += 3, tri += 3) {
                for (j = 0; j < 3; j++) {
                    v = surf->verts[tri[j]].xyz;
                    VectorMA(v, MARKER_OFFSET, surf->cullPlane.normal, clipPoints[0][j]);
                }
                R_MarkSetTriangle(&surf->verts[tri[0]], &surf->verts[tri[1]], &surf->verts[tri[2]]);

                R_AddMarkFragments(3, clipPoints,
                                   numPlanes, normals, dists,
                                   maxPoints, pointBuffer,
                                   maxFragments, fragmentBuffer,
                                   &returnedPoints, &returnedFragments, mins, maxs);
                if (returnedFragments == maxFragments) {
                    return R_MarkResult(returnedFragments);
                }
            }
        } else if (*surfaces[i] == SF_TRIANGLES && r_marksOnTriangleMeshes->integer) {
            srfBspSurface_t* surf = (srfBspSurface_t*)surfaces[i];

            for (k = 0, tri = surf->indexes; k < surf->numIndexes; k += 3, tri += 3) {
                for (j = 0; j < 3; j++) {
                    vec3_t fNormal;
                    v = surf->verts[tri[j]].xyz;
                    R_VaoUnpackNormal(fNormal, surf->verts[tri[j]].normal);
                    VectorMA(v, MARKER_OFFSET, fNormal, clipPoints[0][j]);
                }
                R_MarkSetTriangle(&surf->verts[tri[0]], &surf->verts[tri[1]], &surf->verts[tri[2]]);

                R_AddMarkFragments(3, clipPoints,
                                   numPlanes, normals, dists,
                                   maxPoints, pointBuffer,
                                   maxFragments, fragmentBuffer, &returnedPoints, &returnedFragments, mins, maxs);
                if (returnedFragments == maxFragments) {
                    return R_MarkResult(returnedFragments);
                }
            }
        }
    }
    return R_MarkResult(returnedFragments);
}
