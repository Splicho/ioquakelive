/*
===========================================================================
Ambient particles: dust motes that catch the light and embers that rise
from lava and flames. Purely cosmetic and client side.

Dust motes live in a box that follows the camera. Each one drifts slowly
and takes its brightness from the light grid at its position. A short
trace towards the dominant light of the grid tells whether the mote sees
that light (the sky for most outdoor light), which turns the coarse grid
into sharp light shafts behind windows and pillars. Light that reaches
the mote from behind it, towards the camera, is boosted the way dust is
when you look into a sunbeam. Where the map is dark they fade away.

Embers come from the map itself: at load the BSP is read for surfaces
whose shader is lava or a flame, and while playing the ones around the
camera emit small sparks that rise, wander and cool from yellow to red.

Everything is drawn with one additive shader in at most two batches.
===========================================================================
*/

#include "cg_local.h"
#include "cg_mem.h"
#include "../qcommon/qfiles.h"

#ifndef Q3_VM
#include <time.h>
#endif

#define AMB_MAX_MOTES 2400
#define AMB_BASE_MOTES 600
#define AMB_RANGE 224.0f  // half size of the box of motes around the camera

#define AMB_MAX_EMBERS 384
#define AMB_MAX_HOT 8192        // triangles of lava and flames kept from the map
#define AMB_EMBER_RANGE 1600.0f // emitters farther than this from the camera are idle
#define AMB_EMBER_MAX_RATE 90.0f

#define AMB_HOT_LAVA 1
#define AMB_HOT_FIRE 2

typedef struct {
    vec3_t org;
    float birth, life;      // seconds
    float size;             // world units
    float ph[4];            // drift and twinkle phases
    float fq;               // drift frequency
    float twFreq;
    vec3_t color;           // smoothed light colour, 0..1
    float light;            // smoothed brightness
    vec3_t targetColor;
    float target;
    vec3_t lightDir;        // towards the dominant light
    int nextLight;          // cg.time of the next light sample
    qboolean parked;        // no free spot found, waits until birth + life
} ambMote_t;

typedef struct {
    vec3_t org, vel;
    float birth, life;
    float size, ph, heat;
    qboolean active;
} ambEmber_t;

typedef struct {
    vec3_t v0, e1, e2, normal, center;
    float area;
    int type;
} ambHot_t;

static ambMote_t motes[AMB_MAX_MOTES];
static int numMotes;
static ambEmber_t embers[AMB_MAX_EMBERS];

static ambHot_t* hot;
static int numHot;
static int nearHot[AMB_MAX_HOT];
static float nearWeight[AMB_MAX_HOT];
static int numNearHot;
static float nearRate;
static int nextNearScan;
static vec3_t nearScanOrg;
static float emberAccum;

static polyVert_t moteVerts[AMB_MAX_MOTES * 4];
static polyVert_t emberVerts[AMB_MAX_EMBERS * 4];

static qhandle_t moteShader;
static int lastTime;
static qboolean needReset = qtrue;
static int lastMode;
static unsigned int rngState = 0x9e3779b9u;
static int spawnBudget; // spawn attempts left this frame
static vmCvar_t cg_ambientParticleDebug;
static int statMotes, statEmbers, statParked, statLit;

static float Amb_Rand(void) {
    rngState = rngState * 1664525u + 1013904223u;
    return (float)(rngState >> 8) * (1.0f / 16777216.0f);
}

static float Amb_CRand(void) {
    return Amb_Rand() * 2.0f - 1.0f;
}

// Smooth enough for drift and flicker, and far cheaper than the libm sine
// for a few thousand calls a frame.
static float Amb_Sin(float x) {
    float y;

    x *= 0.15915494f; // turns
    x -= (float)floor(x + 0.5f);
    // Parabola through 0, +-1/4, +-1/2 with the usual refinement.
    y = 8.0f * x - 16.0f * x * fabs(x);
    return 0.225f * (y * fabs(y) - y) + y;
}

static qboolean Amb_Active(void) {
    int v = cg_ambientParticles.integer;
    return v == 1 || (v == 2 && cg.demoPlayback);
}

/*
=============================================================================
Map scan for lava and flames
=============================================================================
*/

static int Amb_ClassifyShader(const dshader_t* s) {
    char name[MAX_QPATH];
    const char* base;

    if (s->surfaceFlags & (SURF_NODRAW | SURF_SKY)) {
        return 0;
    }
    Q_strncpyz(name, s->shader, sizeof(name));
    Q_strlwr(name);
    if (strstr(name, "caulk") || strstr(name, "clip")) {
        return 0;
    }
    base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (strstr(base, "flame")) {
        return AMB_HOT_FIRE;
    }
    if (s->contentFlags & CONTENTS_LAVA) {
        return AMB_HOT_LAVA;
    }
    if (!Q_strncmp(base, "lava", 4) || strstr(base, "_lava") || strstr(base, "protolava")) {
        return AMB_HOT_LAVA;
    }
    return 0;
}

static void* Amb_ReadLump(fileHandle_t f, int fileLen, const lump_t* l, int elemSize, int* count) {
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

static void Amb_AddHotTri(const drawVert_t* a, const drawVert_t* b, const drawVert_t* c, int type) {
    vec3_t e1, e2, n, cr;
    float area;
    ambHot_t* h;
    int slot;

    VectorSubtract(b->xyz, a->xyz, e1);
    VectorSubtract(c->xyz, a->xyz, e2);
    CrossProduct(e1, e2, cr);
    area = 0.5f * VectorLength(cr);
    if (area < 1.0f) {
        return;
    }
    VectorAdd(a->normal, b->normal, n);
    VectorAdd(n, c->normal, n);
    if (VectorNormalize(n) < 0.1f) {
        VectorCopy(cr, n);
        VectorNormalize(n);
    }
    // Embers only rise from the top of lava, not from the sides or the bottom.
    if (type == AMB_HOT_LAVA && n[2] < 0.5f) {
        return;
    }

    if (numHot < AMB_MAX_HOT) {
        slot = numHot++;
    } else {
        // Keep a random sample of very large maps.
        slot = (int)(Amb_Rand() * AMB_MAX_HOT * 2);
        if (slot >= AMB_MAX_HOT) {
            return;
        }
    }
    h = &hot[slot];
    VectorCopy(a->xyz, h->v0);
    VectorCopy(e1, h->e1);
    VectorCopy(e2, h->e2);
    VectorCopy(n, h->normal);
    VectorAdd(a->xyz, b->xyz, h->center);
    VectorAdd(h->center, c->xyz, h->center);
    VectorScale(h->center, 1.0f / 3.0f, h->center);
    h->area = area;
    h->type = type;
}

static void Amb_LoadHotSurfaces(void) {
    fileHandle_t f;
    int len, i, j, numShaders, numSurfs, numVerts, numIndexes;
    dheader_t header;
    dshader_t* shaders = NULL;
    dsurface_t* surfs = NULL;
    drawVert_t* verts = NULL;
    int* indexes = NULL;
    byte* cls = NULL;
    int numLava = 0, numFire = 0;
    qboolean any = qfalse;

    numHot = 0;
    numNearHot = 0;
    nearRate = 0;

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

    shaders = Amb_ReadLump(f, len, &header.lumps[LUMP_SHADERS], sizeof(dshader_t), &numShaders);
    surfs = Amb_ReadLump(f, len, &header.lumps[LUMP_SURFACES], sizeof(dsurface_t), &numSurfs);
    if (!shaders || !surfs) {
        goto done;
    }

    cls = CG_CallocMem(numShaders + 1);
    for (i = 0; i < numShaders; i++) {
        cls[i] = Amb_ClassifyShader(&shaders[i]);
    }
    for (i = 0; i < numSurfs; i++) {
        int s = surfs[i].shaderNum;
        if (s >= 0 && s < numShaders && cls[s]) {
            any = qtrue;
            break;
        }
    }
    if (!any) {
        goto done;
    }

    verts = Amb_ReadLump(f, len, &header.lumps[LUMP_DRAWVERTS], sizeof(drawVert_t), &numVerts);
    indexes = Amb_ReadLump(f, len, &header.lumps[LUMP_DRAWINDEXES], sizeof(int), &numIndexes);
    if (!verts || !indexes) {
        goto done;
    }
    if (!hot) {
        hot = CG_MallocMem(sizeof(ambHot_t) * AMB_MAX_HOT);
        if (!hot) {
            goto done;
        }
    }

    for (i = 0; i < numSurfs; i++) {
        const dsurface_t* sf = &surfs[i];
        int type;

        if (sf->shaderNum < 0 || sf->shaderNum >= numShaders) {
            continue;
        }
        type = cls[sf->shaderNum];
        if (!type || sf->firstVert < 0 || sf->numVerts <= 0 || sf->firstVert + sf->numVerts > numVerts) {
            continue;
        }
        if (sf->surfaceType == MST_PLANAR || sf->surfaceType == MST_TRIANGLE_SOUP) {
            if (sf->firstIndex < 0 || sf->firstIndex + sf->numIndexes > numIndexes) {
                continue;
            }
            for (j = 0; j + 2 < sf->numIndexes; j += 3) {
                int a = indexes[sf->firstIndex + j], b = indexes[sf->firstIndex + j + 1], c = indexes[sf->firstIndex + j + 2];
                if (a < 0 || b < 0 || c < 0 || a >= sf->numVerts || b >= sf->numVerts || c >= sf->numVerts) {
                    continue;
                }
                Amb_AddHotTri(&verts[sf->firstVert + a], &verts[sf->firstVert + b], &verts[sf->firstVert + c], type);
            }
        } else if (sf->surfaceType == MST_PATCH) {
            // The control points are close enough to the curve for this.
            int w = sf->patchWidth, h = sf->patchHeight, x, y;
            if (w < 2 || h < 2 || w * h > sf->numVerts) {
                continue;
            }
            for (y = 0; y < h - 1; y++) {
                for (x = 0; x < w - 1; x++) {
                    const drawVert_t* v = &verts[sf->firstVert];
                    Amb_AddHotTri(&v[y * w + x], &v[(y + 1) * w + x], &v[y * w + x + 1], type);
                    Amb_AddHotTri(&v[(y + 1) * w + x], &v[(y + 1) * w + x + 1], &v[y * w + x + 1], type);
                }
            }
        }
    }

    for (i = 0; i < numHot; i++) {
        if (hot[i].type == AMB_HOT_LAVA) {
            numLava++;
        } else {
            numFire++;
        }
    }
    CG_Printf("Ambient particles: %i lava and %i flame triangles\n", numLava, numFire);

done:
    trap_FS_FCloseFile(f);
    if (shaders) CG_FreeMem(shaders);
    if (surfs) CG_FreeMem(surfs);
    if (verts) CG_FreeMem(verts);
    if (indexes) CG_FreeMem(indexes);
    if (cls) CG_FreeMem(cls);
}

/*
=============================================================================
Dust motes
=============================================================================
*/

static qboolean Amb_ValidSpot(const vec3_t p, qboolean underwater) {
    int c = trap_CM_PointContents(p, 0);

    if (c & (CONTENTS_SOLID | CONTENTS_LAVA | CONTENTS_SLIME)) {
        return qfalse;
    }
    if (!(c & CONTENTS_WATER) != !underwater) {
        return qfalse;
    }
    // Outside the map or in a part of it the camera cannot see.
    return trap_R_inPVS(cg.refdef.vieworg, p);
}

static void Amb_SpawnMote(ambMote_t* m, float now, qboolean scatter, qboolean underwater) {
    int tries;

    m->life = 6.0f + Amb_Rand() * 10.0f;
    m->birth = scatter ? now - Amb_Rand() * m->life : now;
    m->size = 0.45f + Amb_Rand() * Amb_Rand() * 0.9f;
    m->ph[0] = Amb_Rand() * 2.0f * M_PI;
    m->ph[1] = Amb_Rand() * 2.0f * M_PI;
    m->ph[2] = Amb_Rand() * 2.0f * M_PI;
    m->ph[3] = Amb_Rand() * 2.0f * M_PI;
    m->fq = 0.15f + Amb_Rand() * 0.35f;
    m->twFreq = 0.6f + Amb_Rand() * 2.2f;
    m->light = m->target = 0;
    VectorSet(m->color, 1, 1, 1);
    VectorSet(m->targetColor, 1, 1, 1);
    VectorSet(m->lightDir, 0, 0, 1);
    m->nextLight = 0;
    m->parked = qfalse;

    for (tries = 0; tries < 4 && spawnBudget > 0; tries++, spawnBudget--) {
        vec3_t p;
        p[0] = cg.refdef.vieworg[0] + Amb_CRand() * AMB_RANGE;
        p[1] = cg.refdef.vieworg[1] + Amb_CRand() * AMB_RANGE;
        p[2] = cg.refdef.vieworg[2] + Amb_CRand() * AMB_RANGE * 0.6f;
        if (Amb_ValidSpot(p, underwater)) {
            VectorCopy(p, m->org);
            return;
        }
    }
    // Try again a little later.
    m->life = 0.2f + Amb_Rand() * 0.4f;
    m->birth = now;
    m->parked = qtrue;
}

static void Amb_SampleLight(ambMote_t* m, qboolean underwater) {
    vec3_t amb, dir, dirLight, end;
    float a, d, occl, sum;
    trace_t tr;

    // The trace is the costly part: motes behind the camera wait longer.
    VectorSubtract(m->org, cg.refdef.vieworg, end);
    if (DotProduct(end, cg.refdef.viewaxis[0]) > -32.0f) {
        m->nextLight = cg.time + 300 + (int)(Amb_Rand() * 200);
    } else {
        m->nextLight = cg.time + 900 + (int)(Amb_Rand() * 600);
    }

    if (!trap_R_LightForPoint(m->org, amb, dirLight, dir)) {
        // No light grid: a faint, even glow.
        VectorSet(amb, 60, 60, 60);
        VectorClear(dirLight);
        VectorSet(dir, 0, 0, 1);
    }

    // Does the mote see the dominant light? Sky means sunlight, which is what
    // draws shafts through windows. A light inside the map that the trace
    // runs into (a lamp, a ceiling) only counts in part.
    VectorMA(m->org, 1024.0f, dir, end);
    trap_CM_BoxTrace(&tr, m->org, end, NULL, NULL, 0, CONTENTS_SOLID);
    if (tr.fraction >= 1.0f || (tr.surfaceFlags & SURF_SKY)) {
        occl = 1.0f;
    } else if (tr.fraction * 1024.0f > 160.0f) {
        occl = 0.45f;
    } else {
        occl = 0.25f;
    }
    if (tr.startsolid) {
        m->life = 0; // drifted into a wall
    }

    a = (amb[0] * 0.3f + amb[1] * 0.59f + amb[2] * 0.11f) / 255.0f;
    d = (dirLight[0] * 0.3f + dirLight[1] * 0.59f + dirLight[2] * 0.11f) / 255.0f * occl;

    // Mostly lit by what reaches it directly; ambient light alone makes
    // only a faint speck, so dark rooms keep a few barely visible motes.
    a = d * 1.1f + a * 0.22f;
    m->target = 2.5f * a * sqrt(a);
    if (m->target > 1.1f) {
        m->target = 1.1f;
    }

    VectorScale(dirLight, occl, end);
    VectorMA(end, 0.25f, amb, end);
    sum = MAX(end[0], MAX(end[1], end[2]));
    if (sum > 1.0f) {
        VectorScale(end, 1.0f / sum, m->targetColor);
    } else {
        VectorSet(m->targetColor, 1, 1, 1);
    }
    // Keep dust nearly white with a hint of the light's colour.
    m->targetColor[0] = 0.45f + 0.55f * m->targetColor[0];
    m->targetColor[1] = 0.45f + 0.55f * m->targetColor[1];
    m->targetColor[2] = 0.45f + 0.55f * m->targetColor[2];
    if (underwater) {
        m->targetColor[0] *= 0.6f;
        m->targetColor[1] *= 0.9f;
    }
    VectorCopy(dir, m->lightDir);
}

static void Amb_UpdateMotes(float now, float dt, qboolean underwater) {
    int i, j;
    float k = dt > 0 ? 1.0f - (float)exp(-dt * 5.0f) : 0;
    // A slow breeze shared by every mote, so they move as one body of air.
    float wx = 1.4f * sin(now * 0.05f) + 0.6f * sin(now * 0.13f + 1.0f);
    float wy = 1.4f * cos(now * 0.04f + 2.0f) + 0.6f * sin(now * 0.11f);

    for (i = 0; i < numMotes; i++) {
        ambMote_t* m = &motes[i];
        float t, s;
        qboolean moved = qfalse;

        if (now - m->birth > m->life || now < m->birth) {
            Amb_SpawnMote(m, now, qfalse, underwater);
            if (m->parked) {
                continue;
            }
        } else if (m->parked) {
            continue;
        }

        if (dt > 0) {
            t = now * m->fq;
            m->org[0] += (wx + 3.0f * Amb_Sin(t + m->ph[0]) + 1.5f * Amb_Sin(t * 2.7f + m->ph[1])) * dt;
            m->org[1] += (wy + 3.0f * Amb_Sin(t * 1.3f + m->ph[1]) + 1.5f * Amb_Sin(t * 2.3f + m->ph[2])) * dt;
            m->org[2] += (-0.5f + 2.0f * Amb_Sin(t * 0.9f + m->ph[2]) + 1.0f * Amb_Sin(t * 3.1f + m->ph[0])) * dt;
        }

        // Wrap around the box as the camera moves, so the density stays even.
        for (j = 0; j < 3; j++) {
            float r = j == 2 ? AMB_RANGE * 0.6f : AMB_RANGE;
            float d = m->org[j] - cg.refdef.vieworg[j];
            if (d > r || d < -r) {
                if (d > 3 * r || d < -3 * r) {
                    break; // far away, respawn below
                }
                m->org[j] += d > 0 ? -2 * r : 2 * r;
                moved = qtrue;
            }
        }
        if (j < 3) {
            Amb_SpawnMote(m, now, qfalse, underwater);
            if (m->parked) {
                continue;
            }
        } else if (moved) {
            // Wrapped to the other side of the box: fade in there afresh.
            if (spawnBudget <= 0 || !Amb_ValidSpot(m->org, underwater)) {
                m->parked = qtrue;
                m->birth = now;
                m->life = 0.1f + Amb_Rand() * 0.3f;
                continue;
            }
            spawnBudget--;
            m->birth = now;
            m->life = 6.0f + Amb_Rand() * 10.0f;
            m->nextLight = 0;
        }

        if (cg.time >= m->nextLight) {
            qboolean first = m->nextLight == 0;
            if (!trap_R_inPVS(cg.refdef.vieworg, m->org)) {
                m->parked = qtrue;
                m->life = 0;
                continue;
            }
            Amb_SampleLight(m, underwater);
            if (first) {
                m->light = m->target;
                VectorCopy(m->targetColor, m->color);
            }
        }
        s = k;
        m->light += (m->target - m->light) * s;
        m->color[0] += (m->targetColor[0] - m->color[0]) * s;
        m->color[1] += (m->targetColor[1] - m->color[1]) * s;
        m->color[2] += (m->targetColor[2] - m->color[2]) * s;
    }
}

/*
=============================================================================
Embers
=============================================================================
*/

static void Amb_ScanNearHot(void) {
    int i;
    float total = 0, fireArea = 0, lavaArea = 0;
    vec3_t p;

    numNearHot = 0;
    nearRate = 0;
    nextNearScan = cg.time + 400;
    VectorCopy(cg.refdef.vieworg, nearScanOrg);

    for (i = 0; i < numHot; i++) {
        const ambHot_t* h = &hot[i];
        float w;
        if (DistanceSquared(h->center, cg.refdef.vieworg) > AMB_EMBER_RANGE * AMB_EMBER_RANGE) {
            continue;
        }
        VectorMA(h->center, 8.0f, h->normal, p);
        if (!trap_R_inPVS(cg.refdef.vieworg, p)) {
            continue;
        }
        if (h->type == AMB_HOT_FIRE) {
            // Flames are small quads: weigh them up so each torch sheds a few sparks.
            w = MIN(h->area, 4096.0f) * 8.0f;
            fireArea += MIN(h->area, 4096.0f);
        } else {
            w = h->area;
            lavaArea += h->area;
        }
        total += w;
        nearHot[numNearHot] = i;
        nearWeight[numNearHot] = total;
        numNearHot++;
    }
    // About 6 sparks a second from 256x256 units of lava, 5 from a torch.
    nearRate = lavaArea * (6.0f / 65536.0f) + fireArea * (2.5f / 1024.0f);
    if (nearRate > AMB_EMBER_MAX_RATE) {
        nearRate = AMB_EMBER_MAX_RATE;
    }
}

static void Amb_SpawnEmber(float now) {
    int lo, hi, i, c;
    float r, u, v;
    const ambHot_t* h;
    ambEmber_t* e = NULL;
    vec3_t p;

    if (!numNearHot) {
        return;
    }
    for (i = 0; i < AMB_MAX_EMBERS; i++) {
        if (!embers[i].active) {
            e = &embers[i];
            break;
        }
    }
    if (!e) {
        return;
    }

    r = Amb_Rand() * nearWeight[numNearHot - 1];
    lo = 0;
    hi = numNearHot - 1;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (nearWeight[mid] < r) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    h = &hot[nearHot[lo]];

    u = Amb_Rand();
    v = Amb_Rand();
    if (u + v > 1.0f) {
        u = 1.0f - u;
        v = 1.0f - v;
    }
    VectorMA(h->v0, u, h->e1, p);
    VectorMA(p, v, h->e2, p);
    if (h->type == AMB_HOT_LAVA) {
        VectorMA(p, 3.0f, h->normal, p);
    }
    c = trap_CM_PointContents(p, 0);
    if (c & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME)) {
        return;
    }
    if (c & CONTENTS_LAVA) {
        p[2] += 8.0f;
        if (trap_CM_PointContents(p, 0) & (CONTENTS_SOLID | CONTENTS_LAVA)) {
            return;
        }
    }

    VectorCopy(p, e->org);
    if (h->type == AMB_HOT_FIRE) {
        VectorSet(e->vel, Amb_CRand() * 14.0f, Amb_CRand() * 14.0f, 30.0f + Amb_Rand() * 45.0f);
        e->life = 0.7f + Amb_Rand() * 1.4f;
    } else {
        VectorSet(e->vel, Amb_CRand() * 10.0f, Amb_CRand() * 10.0f, 35.0f + Amb_Rand() * 60.0f);
        e->life = 1.8f + Amb_Rand() * 3.0f;
    }
    e->birth = now;
    e->size = 0.9f + Amb_Rand() * 1.1f;
    e->ph = Amb_Rand() * 2.0f * M_PI;
    e->heat = 0.75f + Amb_Rand() * 0.25f;
    e->active = qtrue;
}

static void Amb_UpdateEmbers(float now, float dt) {
    int i, n;
    float drag;

    if (dt <= 0) {
        return;
    }
    if (numHot && (cg.time >= nextNearScan || Distance(nearScanOrg, cg.refdef.vieworg) > 192.0f)) {
        Amb_ScanNearHot();
    }

    if (numNearHot) {
        emberAccum += nearRate * dt;
        n = 0;
        while (emberAccum >= 1.0f && n < 16) {
            Amb_SpawnEmber(now);
            emberAccum -= 1.0f;
            n++;
        }
        if (emberAccum > 4.0f) {
            emberAccum = 0;
        }
    }

    drag = (float)exp(-dt * 0.8f);
    for (i = 0; i < AMB_MAX_EMBERS; i++) {
        ambEmber_t* e = &embers[i];
        float t;
        if (!e->active) {
            continue;
        }
        if (now - e->birth > e->life || now < e->birth) {
            e->active = qfalse;
            continue;
        }
        t = now * 2.3f + e->ph;
        // Rising hot air with some turbulence.
        e->vel[0] += (Amb_Sin(t) * 40.0f + Amb_Sin(t * 2.9f) * 20.0f) * dt;
        e->vel[1] += (Amb_Sin(t * 1.1f + 1.5708f) * 40.0f + Amb_Sin(t * 3.7f) * 20.0f) * dt;
        e->vel[2] += 16.0f * dt;
        VectorScale(e->vel, drag, e->vel);
        VectorMA(e->org, dt, e->vel, e->org);
        // A quarter of them each frame is plenty at these speeds.
        if (((i + cg.clientFrame) & 3) == 0 && (trap_CM_PointContents(e->org, 0) & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME))) {
            e->active = qfalse;
        }
    }
}

/*
=============================================================================
Drawing
=============================================================================
*/

typedef struct {
    float tanX, tanY;
    float pxPerUnit; // pixels per world unit at distance 1
} ambView_t;

static void Amb_SetupView(ambView_t* v) {
    v->tanX = tan(DEG2RAD(cg.refdef.fov_x * 0.5f));
    v->tanY = tan(DEG2RAD(cg.refdef.fov_y * 0.5f));
    if (v->tanY < 0.01f) {
        v->tanY = 0.01f;
    }
    v->pxPerUnit = cg.refdef.height * 0.5f / v->tanY;
}

// Returns qfalse when the point is off screen. Fills distance and view space
// coordinates.
static qboolean Amb_InView(const ambView_t* v, const vec3_t p, float margin, float* dist, float* fwd) {
    vec3_t d;
    float f, r, u;

    VectorSubtract(p, cg.refdef.vieworg, d);
    f = DotProduct(d, cg.refdef.viewaxis[0]);
    if (f < 4.0f) {
        return qfalse;
    }
    r = DotProduct(d, cg.refdef.viewaxis[1]);
    u = DotProduct(d, cg.refdef.viewaxis[2]);
    if (fabs(r) > f * v->tanX + margin || fabs(u) > f * v->tanY + margin) {
        return qfalse;
    }
    *dist = VectorLength(d);
    *fwd = f;
    return qtrue;
}

static void Amb_EmitQuad(polyVert_t* qv, const vec3_t c, const vec3_t ax, const vec3_t ay, const byte* rgba) {
    int k;

    for (k = 0; k < 3; k++) {
        qv[0].xyz[k] = c[k] - ax[k] + ay[k];
        qv[1].xyz[k] = c[k] - ax[k] - ay[k];
        qv[2].xyz[k] = c[k] + ax[k] - ay[k];
        qv[3].xyz[k] = c[k] + ax[k] + ay[k];
    }
    qv[0].st[0] = 0; qv[0].st[1] = 0;
    qv[1].st[0] = 0; qv[1].st[1] = 1;
    qv[2].st[0] = 1; qv[2].st[1] = 1;
    qv[3].st[0] = 1; qv[3].st[1] = 0;
    for (k = 0; k < 4; k++) {
        qv[k].modulate[0] = rgba[0];
        qv[k].modulate[1] = rgba[1];
        qv[k].modulate[2] = rgba[2];
        qv[k].modulate[3] = rgba[3];
    }
}

static byte Amb_Byte(float f) {
    return f <= 0 ? 0 : f >= 1.0f ? 255 : (byte)(f * 255.0f);
}

static void Amb_DrawMotes(const ambView_t* v, float now) {
    int i, n = 0;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value * 0.7f;
    const float minPx = 1.4f;
    const float g = 0.6f; // forward scattering of the dust

    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    for (i = 0; i < numMotes; i++) {
        const ambMote_t* m = &motes[i];
        float dist, fwd, size, px, a, age, cosT, phase, tw;
        vec3_t vd, ax, ay;
        byte rgba[4];

        if (m->parked || m->light < 0.01f) {
            continue;
        }
        size = m->size * sizeScale;
        if (!Amb_InView(v, m->org, size, &dist, &fwd)) {
            continue;
        }

        // Fade in and out over its life, and with distance.
        age = now - m->birth;
        a = m->light;
        a *= MIN(1.0f, age / 1.5f) * MIN(1.0f, (m->life - age) / 1.5f);
        if (dist > AMB_RANGE * 0.45f) {
            a *= 1.0f - MIN(1.0f, (dist - AMB_RANGE * 0.45f) / (AMB_RANGE * 0.5f));
        }
        if (dist < 40.0f) {
            a *= MAX(0.0f, (dist - 12.0f) / 28.0f);
        }
        if (a <= 0.002f) {
            continue;
        }

        // Henyey-Greenstein phase: brighter when looking into the light.
        VectorSubtract(m->org, cg.refdef.vieworg, vd);
        VectorScale(vd, 1.0f / dist, vd);
        cosT = DotProduct(vd, m->lightDir);
        phase = 1.0f + g * g - 2.0f * g * cosT;
        phase = (1.0f - g * g) / (phase * (float)sqrt(phase));
        phase = 0.35f + 0.65f * MIN(phase * 0.5f, 3.0f);
        a *= phase;

        // An occasional glint as a flake turns towards the light.
        tw = Amb_Sin(now * m->twFreq + m->ph[3]);
        tw = tw > 0 ? tw * tw * tw * tw * tw * tw : 0;
        a *= 0.75f + 1.1f * tw;

        // Keep far motes at least a pixel and a half wide, dimming them
        // instead, so they do not shimmer.
        px = size * v->pxPerUnit / dist;
        if (px < minPx) {
            float grow = minPx / px;
            size *= grow;
            a /= grow * grow;
        }
        a *= bright;
        if (a <= 0.002f) {
            continue;
        }

        VectorScale(cg.refdef.viewaxis[1], size, ax);
        VectorScale(cg.refdef.viewaxis[2], size, ay);
        rgba[0] = Amb_Byte(m->color[0] * a);
        rgba[1] = Amb_Byte(m->color[1] * a);
        rgba[2] = Amb_Byte(m->color[2] * a);
        rgba[3] = 255;
        if (!rgba[0] && !rgba[1] && !rgba[2]) {
            continue;
        }
        Amb_EmitQuad(&moteVerts[n * 4], m->org, ax, ay, rgba);
        n++;
    }
    statMotes = n;
    if (n) {
        trap_R_AddPolysToScene(moteShader, 4, moteVerts, n);
    }
}

static void Amb_DrawEmbers(const ambView_t* v, float now) {
    int i, n = 0;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value * 2.5f;
    const float minPx = 2.5f;

    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    for (i = 0; i < AMB_MAX_EMBERS; i++) {
        const ambEmber_t* e = &embers[i];
        float dist, fwd, size, px, a, f, len, vlen, fl;
        vec3_t vd, vp, ax, ay, c;
        byte rgba[4];

        if (!e->active) {
            continue;
        }
        size = e->size * sizeScale;
        if (!Amb_InView(v, e->org, size + 8.0f, &dist, &fwd)) {
            continue;
        }
        f = (now - e->birth) / e->life;
        a = MIN(1.0f, (now - e->birth) / 0.12f) * (float)pow(1.0f - f, 1.3f) * e->heat;
        fl = Amb_Sin(now * 23.0f + e->ph * 7.0f) * 0.5f + 0.5f;
        a *= 0.7f + 0.3f * fl;
        if (dist < 40.0f) {
            a *= MAX(0.0f, (dist - 12.0f) / 28.0f);
        }

        // Stretch along the motion as it would smear on film.
        VectorSubtract(e->org, cg.refdef.vieworg, vd);
        VectorScale(vd, 1.0f / dist, vd);
        VectorMA(e->vel, -DotProduct(e->vel, vd), vd, vp);
        vlen = VectorNormalize(vp);
        if (vlen < 0.01f) {
            VectorCopy(cg.refdef.viewaxis[2], vp);
        }
        px = size * v->pxPerUnit / dist;
        if (px < minPx) {
            float grow = minPx / px;
            // Sparks give off their own light: keep far ones visible.
            size *= grow;
            a /= sqrt(grow);
        }
        len = size + vlen * 0.03f;
        a *= bright * size / len;
        if (a <= 0.004f) {
            continue;
        }
        CrossProduct(vd, vp, ax);
        VectorNormalize(ax);
        VectorScale(ax, size, ax);
        VectorScale(vp, len, ay);
        VectorMA(e->org, -len * 0.5f, vp, c);

        // Cools from yellow to deep red.
        rgba[0] = Amb_Byte(a);
        rgba[1] = Amb_Byte(a * (0.85f - 0.6f * f));
        rgba[2] = Amb_Byte(a * (0.45f - 0.42f * f));
        rgba[3] = 255;
        Amb_EmitQuad(&emberVerts[n * 4], c, ax, ay, rgba);
        n++;
    }
    statEmbers = n;
    if (n) {
        trap_R_AddPolysToScene(moteShader, 4, emberVerts, n);
    }
}

/*
=============================================================================
Entry points
=============================================================================
*/

void CG_AmbientInit(void) {
    moteShader = trap_R_RegisterShader("ioqlAmbientMote");
    trap_Cvar_Register(&cg_ambientParticleDebug, "cg_ambientParticleDebug", "0", 0);
    rngState ^= (unsigned int)trap_Milliseconds();
    Amb_LoadHotSurfaces();
    needReset = qtrue;
}

void CG_AmbientReset(void) {
    needReset = qtrue;
}

static void Amb_Reset(float now, qboolean underwater) {
    int i;
    float density = cg_ambientParticleDensity.value;

    if (density < 0) density = 0;
    if (density > 4) density = 4;
    numMotes = (int)(AMB_BASE_MOTES * density);
    if (numMotes > AMB_MAX_MOTES) {
        numMotes = AMB_MAX_MOTES;
    }
    for (i = 0; i < numMotes; i++) {
        spawnBudget = 4;
        Amb_SpawnMote(&motes[i], now, qtrue, underwater);
    }
    memset(embers, 0, sizeof(embers));
    emberAccum = 0;
    nextNearScan = 0;

    // Run the embers for a while so a seek or a screenshot finds them in
    // flight, not just being born.
    if (numHot && cg_ambientEmbers.integer) {
        Amb_ScanNearHot();
        for (i = 0; i < 60; i++) {
            Amb_UpdateEmbers(now - 3.0f + i * 0.05f, 0.05f);
        }
    }
}

static void Amb_Frame(void) {
    static float lastDensity;
    float now, dt;
    qboolean underwater;
    ambView_t view;
    int mode = Amb_Active() ? 1 : 0;

    if (!mode || !moteShader) {
        lastMode = 0;
        return;
    }
    if (cg.seeking) {
        needReset = qtrue;
        return;
    }
    if (cg.refdef.rdflags & RDF_NOWORLDMODEL) {
        return;
    }

    now = cg.time * 0.001f;
    dt = (cg.time - lastTime) * 0.001f;
    underwater = (trap_CM_PointContents(cg.refdef.vieworg, 0) & CONTENTS_WATER) != 0;

    if (!lastMode || dt < 0 || dt > 0.5f || lastDensity != cg_ambientParticleDensity.value) {
        needReset = qtrue;
    }
    {
        static qboolean wasUnderwater;
        if (underwater != wasUnderwater) {
            needReset = qtrue;
            wasUnderwater = underwater;
        }
    }
    lastMode = mode;
    lastTime = cg.time;
    lastDensity = cg_ambientParticleDensity.value;

    if (needReset) {
        needReset = qfalse;
        Amb_Reset(now, underwater);
        dt = 0;
    }

    spawnBudget = 256;
    Amb_UpdateMotes(now, dt, underwater);
    if (cg_ambientEmbers.integer && numHot) {
        Amb_UpdateEmbers(now, dt);
    }

    Amb_SetupView(&view);
    statMotes = statEmbers = 0;
    Amb_DrawMotes(&view, now);
    if (cg_ambientEmbers.integer && numHot) {
        Amb_DrawEmbers(&view, now);
    }
}

static double Amb_Microseconds(void) {
#ifndef Q3_VM
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#else
    return trap_Milliseconds() * 1000.0;
#endif
}

void CG_AddAmbientParticles(void) {
    static double sumUs, avgUs;
    static int frames;
    double t0;

    if (!Amb_Active()) {
        lastMode = 0;
        return;
    }
    trap_Cvar_Update(&cg_ambientParticleDebug);
    if (!cg_ambientParticleDebug.integer) {
        Amb_Frame();
        return;
    }

    // cg_ambientParticleDebug 1 prints the state once, 2 every two seconds.
    t0 = Amb_Microseconds();
    Amb_Frame();
    sumUs += Amb_Microseconds() - t0;
    if (++frames >= 120) {
        avgUs = sumUs / frames;
        sumUs = 0;
        frames = 0;
    } else if (cg_ambientParticleDebug.integer == 2) {
        return;
    }
    {
        int i, active = 0;
        float sum = 0;
        statParked = statLit = 0;
        for (i = 0; i < AMB_MAX_EMBERS; i++) {
            active += embers[i].active;
        }
        for (i = 0; i < numMotes; i++) {
            if (motes[i].parked) {
                statParked++;
            } else {
                sum += motes[i].target;
                if (motes[i].target > 0.05f) {
                    statLit++;
                }
            }
        }
        CG_Printf("ambient: %.0f us/frame, %i motes (%i parked, %i lit, mean light %.3f), drawn %i motes %i/%i embers, %i hot tris near, rate %.1f/s\n",
                  avgUs, numMotes, statParked, statLit, numMotes > statParked ? sum / (numMotes - statParked) : 0, statMotes, statEmbers, active,
                  numNearHot, nearRate);
        if (cg_ambientParticleDebug.integer != 2) {
            trap_Cvar_Set("cg_ambientParticleDebug", "0");
        }
    }
}
