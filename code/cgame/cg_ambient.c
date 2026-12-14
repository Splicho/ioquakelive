/*
===========================================================================
Ambient particles: dust motes that catch the light, and embers and ash that
rise from flames and lava. Purely cosmetic and client side.

What the particles look like comes from .fx scripts (the WolfcamQL / q3mme
language of cg_fx_scripts.c), so they can be changed without rebuilding:

  every .fx file in scripts/particles, in alphabetical order
  then scripts/particles/maps/<map>.fx, the current map's overrides

A named block in a later file replaces the block of the same name. The
blocks this file runs are hooks, like the weapon and player hooks of the
main .fx file:

  ambient/dust               once for each dust mote that is born
  ambient/lava               once for each ember born on top of lava
  ambient/flame              once for each spark born on a flame
  ambient/surface/<shader>   instead of the above for surfaces of that
                             shader, or to make any shader emit; an empty
                             block switches a shader off

Each run gets origin (where the particle is born), dir (the surface normal,
straight up for dust) and the usual variables, and ends in the `particle`
command, which hands the result to the native pool below instead of
creating an interpreted local entity. The script only runs at birth: the
motion and fading every frame are native, so a few hundred particles cost
about what the hard-coded version did. `particlesReload` reads the scripts
again.

Dust motes live in a box that follows the camera. Each one drifts slowly
and takes its brightness from the light grid at its position. A short
trace towards the dominant light of the grid tells whether the mote sees
that light (the sky for most outdoor light), which turns the coarse grid
into sharp light shafts behind windows and pillars. Light that reaches
the mote from behind it, towards the camera, is boosted the way dust is
when you look into a sunbeam. Where the map is dark they fade away.

Embers come from the map itself: at load the BSP is read for surfaces
whose shader is lava or a flame, and while playing the ones around the
camera emit at the rate their script asks for.

The `particle` command also works in any other .fx script (an impact, a
teleport), where the particle is born at the script's origin.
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

#define AMB_MAX_PARTICLES 1024
#define AMB_MAX_HOT 8192        // triangles of lava and flames kept from the map
#define AMB_EMBER_RANGE 1600.0f // emitters farther than this from the camera are idle
#define AMB_EMBER_MAX_RATE 90.0f
#define AMB_RATE_AREA 4096.0f   // `rate` is per 64x64 units of surface

#define AMB_HOT_LAVA 1
#define AMB_HOT_FIRE 2

#define AMB_SCRIPT_DIR "scripts/particles"
#define AMB_SCRIPT_BUF (96 * 1024)
#define AMB_MAX_HOOKS 64
#define AMB_MAX_SHADERS 16
#define AMB_DEFAULT_SHADER "ioqlAmbientParticle"

// Dust scripts run at most this often a frame; past that a mote copies one
// of the recent results, which keeps a seek or a density change cheap.
#define AMB_DUST_RUNS_PER_FRAME 24
#define AMB_DUST_TEMPLATES 64
// Once a hook has this many recent results, only one birth in
// AMB_SCRIPT_SHARE runs its script; the others copy one of those results to
// their own spot. The look is the same and the scripts cost an eighth.
#define AMB_HOOK_VARIANTS 16
#define AMB_SCRIPT_SHARE 8

typedef struct {
    char name[MAX_QPATH];
    char* script;
    qboolean empty;  // no statements: emits nothing
    qboolean broken; // the script failed: off until reloaded
    float rate;      // particles/s per 64x64 units, from its last particle; < 0 until then
    fxParticleDef_t variants[AMB_HOOK_VARIANTS];
    int numVariants, nextVariant;
    unsigned int births;
} ambHook_t;

// What a dust mote keeps of its script.
typedef struct {
    float life, size, alpha;
    vec3_t tint, vel;
    float fadeIn, fadeOut;
    float drift, driftFreq, breeze;
    float twinkle, twinkleFreq;
    float minPx, minPxDim;
    int shader;
} ambMoteDef_t;

typedef struct {
    vec3_t org;
    float birth;            // seconds
    float ph[4];            // drift and twinkle phases
    ambMoteDef_t d;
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
    float birth, life, ph;
    vec4_t c0, c1;          // rgb and alpha at birth and at death
    float size0, size1, glow0, glow1;
    float fadeIn, fadeOut, alphaCurve;
    float gravity, drag;
    float turb, turbFreq, turbZ;
    float drift, driftFreq, breeze;
    float flicker, flickerFreq, twinkle, twinkleFreq;
    float stretch, minPx, minPxDim;
    byte shader, collide, ambient;
} ambParticle_t;

typedef struct {
    vec3_t v0, e1, e2, normal, center;
    float area;
    int type;
    int hook;
} ambHot_t;

static char ambScript[AMB_SCRIPT_BUF];
static int ambScriptUsed;
static ambHook_t hooks[AMB_MAX_HOOKS];
static int numHooks;
static ambHook_t* pendingHook;
static int hookDust = -1, hookLava = -1, hookFlame = -1;
static int numScriptFiles;
static qboolean haveMapScript;

static char shaderNames[AMB_MAX_SHADERS][MAX_QPATH];
static qhandle_t shaderHandles[AMB_MAX_SHADERS];
static int numShaders;

static ambMote_t motes[AMB_MAX_MOTES];
static int numMotes;
static ambMoteDef_t dustTemplates[AMB_DUST_TEMPLATES];
static int numDustTemplates, nextDustTemplate;
static int dustRuns; // script runs left this frame
static unsigned int dustBirths;

static ambParticle_t parts[AMB_MAX_PARTICLES];
static int numParts;

static ambHot_t* hot;
static int numHot;
static int nearHot[AMB_MAX_HOT];
static float nearWeight[AMB_MAX_HOT];
static int numNearHot;
static float nearRate;
static int nextNearScan;
static vec3_t nearScanOrg;
static float emberAccum;
static qboolean rateChanged; // a hook told its rate: weigh the surfaces again

static polyVert_t quadVerts[(AMB_MAX_MOTES > AMB_MAX_PARTICLES ? AMB_MAX_MOTES : AMB_MAX_PARTICLES) * 4];

// While a hook runs: where its particles go.
static int runHook = -1;
static float runBirth;
static ambMote_t* runMote;
static int runEmitted;
static vec3_t runOrigin;

static int lastTime;
static qboolean needReset = qtrue;
static int lastMode;
static unsigned int rngState = 0x9e3779b9u;
static int spawnBudget; // spawn attempts left this frame
static vmCvar_t cg_ambientParticleDebug;
static int statMotes, statParts, statRuns;
static double statRunUs; // time spent in scripts, while debugging
static double Amb_Microseconds(void);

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

static byte Amb_Byte(float f) {
    return f <= 0 ? 0 : f >= 1.0f ? 255 : (byte)(f * 255.0f);
}

/*
=============================================================================
Scripts
=============================================================================
*/

static int Amb_FindHook(const char* name) {
    int i;

    for (i = 0; i < numHooks; i++) {
        if (!Q_stricmp(hooks[i].name, name)) {
            return i;
        }
    }
    return -1;
}

static void Amb_FinishPendingHook(void) {
    const char* p;

    if (!pendingHook) {
        return;
    }
    ambScriptUsed += strlen(pendingHook->script) + 1;
    pendingHook->empty = qtrue;
    for (p = pendingHook->script; *p; p++) {
        if (*p != '{' && *p != '}' && *p > ' ') {
            pendingHook->empty = qfalse;
            break;
        }
    }
    pendingHook = NULL;
}

static char* Amb_HookDest(const char* name, int* size) {
    int i, room;
    ambHook_t* h;

    Amb_FinishPendingHook();
    i = Amb_FindHook(name);
    if (i < 0) {
        if (numHooks >= AMB_MAX_HOOKS) {
            CG_Printf("^3particles: more than %i blocks, skipping '%s'\n", AMB_MAX_HOOKS, name);
            return NULL;
        }
        i = numHooks++;
        memset(&hooks[i], 0, sizeof(hooks[i]));
        Q_strncpyz(hooks[i].name, name, sizeof(hooks[i].name));
    }
    room = AMB_SCRIPT_BUF - ambScriptUsed;
    if (room < 256) {
        CG_Printf("^3particles: scripts too long, skipping '%s'\n", name);
        return NULL;
    }
    h = &hooks[i];
    // A later block replaces an earlier one; its old text is left unused.
    h->script = ambScript + ambScriptUsed;
    h->script[0] = '\0';
    h->rate = -1;
    h->broken = qfalse;
    h->numVariants = 0;
    h->nextVariant = 0;
    pendingHook = h;
    *size = room;
    return h->script;
}

static int QDECL Amb_CompareNames(const void* a, const void* b) {
    return Q_stricmp(*(const char* const*)a, *(const char* const*)b);
}

static void Amb_LoadScripts(void) {
    static char list[8192];
    char* names[128];
    char path[MAX_QPATH], map[MAX_QPATH];
    char* p;
    int i, n, count;

    numHooks = 0;
    ambScriptUsed = 0;
    pendingHook = NULL;
    numScriptFiles = 0;
    haveMapScript = qfalse;
    // The token cache is keyed by address and the text is about to change.
    CG_FreeFxJitTokens();
    CG_FX_SetExtraScriptRange(ambScript, ambScript + sizeof(ambScript));

    n = trap_FS_GetFileList(AMB_SCRIPT_DIR, ".fx", list, sizeof(list));
    count = 0;
    for (p = list, i = 0; i < n && count < ARRAY_LEN(names); i++) {
        names[count++] = p;
        p += strlen(p) + 1;
    }
    qsort(names, count, sizeof(names[0]), Amb_CompareNames);
    for (i = 0; i < count; i++) {
        Com_sprintf(path, sizeof(path), "%s/%s", AMB_SCRIPT_DIR, names[i]);
        if (CG_FX_LoadBlockFile(path, Amb_HookDest) >= 0) {
            numScriptFiles++;
        }
        Amb_FinishPendingHook();
    }

    COM_StripExtension(COM_SkipPath(cgs.mapname), map, sizeof(map));
    Com_sprintf(path, sizeof(path), "%s/maps/%s.fx", AMB_SCRIPT_DIR, map);
    if (CG_FX_LoadBlockFile(path, Amb_HookDest) >= 0) {
        haveMapScript = qtrue;
    }
    Amb_FinishPendingHook();

    hookDust = Amb_FindHook("ambient/dust");
    hookLava = Amb_FindHook("ambient/lava");
    hookFlame = Amb_FindHook("ambient/flame");
}

static int Amb_ShaderIndex(const char* name) {
    int i;

    if (!name[0]) {
        name = AMB_DEFAULT_SHADER;
    }
    for (i = 0; i < numShaders; i++) {
        if (!Q_stricmp(shaderNames[i], name)) {
            return i;
        }
    }
    if (numShaders >= AMB_MAX_SHADERS) {
        return 0;
    }
    Q_strncpyz(shaderNames[numShaders], name, sizeof(shaderNames[0]));
    shaderHandles[numShaders] = trap_R_RegisterShader(name);
    return numShaders++;
}

// Runs a hook for a particle born at org. Its `particle` commands land in
// runMote when set, else in the pool, born at runBirth.
static qboolean Amb_RunHook(int hook, const vec3_t org, const vec3_t dir, float birth, ambMote_t* mote) {
    ambHook_t* h;
    double t0;
    qboolean failed;

    if (hook < 0) {
        return qfalse;
    }
    h = &hooks[hook];
    if (h->empty || h->broken) {
        return qfalse;
    }
    CG_ResetScriptVars();
    VectorCopy(org, ScriptVars.origin);
    VectorCopy(org, ScriptVars.parentOrigin);
    VectorCopy(dir, ScriptVars.dir);
    VectorCopy(dir, ScriptVars.parentDir);
    VectorCopy(org, ScriptVars.lastDistancePosition);
    VectorCopy(org, ScriptVars.lastIntervalPosition);
    ScriptVars.lastDistanceTime = cg.time;
    ScriptVars.lastIntervalTime = cg.time;

    runHook = hook;
    runBirth = birth;
    VectorCopy(org, runOrigin);
    runMote = mote;
    runEmitted = 0;
    statRuns++;
    t0 = cg_ambientParticleDebug.integer ? Amb_Microseconds() : 0;
    failed = CG_RunQ3mmeScript(h->script, NULL);
    if (t0 > 0) {
        statRunUs += Amb_Microseconds() - t0;
    }
    if (failed) {
        h->broken = qtrue;
        CG_Printf("^3particles: '%s' has an error, off until particlesReload\n", h->name);
    }
    runHook = -1;
    runMote = NULL;
    return runEmitted > 0;
}

static void Amb_MoteDefFromParticle(ambMoteDef_t* d, const fxParticleDef_t* def) {
    d->life = MAX(def->life, 0.05f);
    d->size = def->size;
    d->alpha = def->color[3];
    VectorCopy(def->color, d->tint);
    VectorCopy(def->velocity, d->vel);
    d->fadeIn = def->fadeIn;
    d->fadeOut = def->fadeOut;
    d->drift = def->drift;
    d->driftFreq = def->driftFreq;
    d->breeze = def->breeze;
    d->twinkle = def->twinkle;
    d->twinkleFreq = def->twinkleFreq;
    d->minPx = def->minPixels;
    d->minPxDim = def->minPixelsDim;
    d->shader = Amb_ShaderIndex(def->shader);
}

static void Amb_KillParticle(int i) {
    parts[i] = parts[--numParts];
}

static void Amb_AddParticle(const fxParticleDef_t* def, float birth, qboolean ambient) {
    ambParticle_t* p;

    if (def->life <= 0 || numParts >= AMB_MAX_PARTICLES) {
        return;
    }

    p = &parts[numParts++];
    VectorCopy(def->origin, p->org);
    VectorCopy(def->velocity, p->vel);
    p->birth = birth;
    p->life = def->life;
    p->ph = Amb_Rand() * 2.0f * M_PI;
    Vector4Copy(def->color, p->c0);
    Vector4Copy(def->endColor, p->c1);
    p->size0 = def->size;
    p->size1 = def->endSize;
    p->glow0 = def->glow;
    p->glow1 = def->endGlow;
    p->fadeIn = def->fadeIn;
    p->fadeOut = def->fadeOut;
    p->alphaCurve = def->alphaCurve;
    p->gravity = def->gravity;
    p->drag = def->drag;
    p->turb = def->turbulence;
    p->turbFreq = def->turbulenceFreq;
    p->turbZ = def->turbulenceZ;
    p->drift = def->drift;
    p->driftFreq = def->driftFreq;
    p->breeze = def->breeze;
    p->flicker = def->flicker;
    p->flickerFreq = def->flickerFreq;
    p->twinkle = def->twinkle;
    p->twinkleFreq = def->twinkleFreq;
    p->stretch = def->stretch;
    p->minPx = def->minPixels;
    p->minPxDim = def->minPixelsDim;
    p->shader = (byte)Amb_ShaderIndex(def->shader);
    p->collide = def->collide != 0;
    p->ambient = ambient;
}

void CG_AmbientParticle(const fxParticleDef_t* def) {
    runEmitted++;
    if (runMote) {
        Amb_MoteDefFromParticle(&runMote->d, def);
        VectorCopy(def->origin, runMote->org);
        return;
    }
    if (runHook < 0) {
        // From another script (an impact, a teleport...).
        Amb_AddParticle(def, cg.time * 0.001f, qfalse);
        return;
    }
    {
        ambHook_t* h = &hooks[runHook];
        fxParticleDef_t* v = &h->variants[h->nextVariant];
        if (h->rate != def->rate) {
            h->rate = def->rate;
            rateChanged = qtrue;
        }
        *v = *def;
        VectorSubtract(def->origin, runOrigin, v->origin); // keep the offset from the birth spot
        h->nextVariant = (h->nextVariant + 1) % AMB_HOOK_VARIANTS;
        if (h->numVariants < AMB_HOOK_VARIANTS) {
            h->numVariants++;
        }
    }
    Amb_AddParticle(def, runBirth, qtrue);
}

/*
=============================================================================
Map scan for lava and flames
=============================================================================
*/

static int Amb_ClassifyShader(const dshader_t* s, int* hook) {
    char name[MAX_QPATH], hookName[MAX_QPATH + 32];
    const char* base;
    int type = 0, custom;

    *hook = -1;
    Q_strncpyz(name, s->shader, sizeof(name));
    Q_strlwr(name);
    base = strrchr(name, '/');
    base = base ? base + 1 : name;

    if (!(s->surfaceFlags & (SURF_NODRAW | SURF_SKY)) && !strstr(name, "caulk") && !strstr(name, "clip")) {
        if (strstr(base, "flame")) {
            type = AMB_HOT_FIRE;
        } else if (s->contentFlags & CONTENTS_LAVA) {
            type = AMB_HOT_LAVA;
        } else if (!Q_strncmp(base, "lava", 4) || strstr(base, "_lava") || strstr(base, "protolava")) {
            type = AMB_HOT_LAVA;
        }
    }

    // A map script can name a shader to change or switch off what it emits,
    // or to make a shader the names above miss emit at all.
    Com_sprintf(hookName, sizeof(hookName), "ambient/surface/%s", name);
    custom = Amb_FindHook(hookName);
    if (custom >= 0) {
        *hook = custom;
        if (!type) {
            type = (s->contentFlags & CONTENTS_LAVA) ? AMB_HOT_LAVA : AMB_HOT_FIRE;
        }
    } else if (type == AMB_HOT_LAVA) {
        *hook = hookLava;
    } else if (type == AMB_HOT_FIRE) {
        *hook = hookFlame;
    }
    if (*hook < 0 || hooks[*hook].empty) {
        return 0;
    }
    return type;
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

static void Amb_AddHotTri(const drawVert_t* a, const drawVert_t* b, const drawVert_t* c, int type, int hook) {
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
    h->hook = hook;
}

static void Amb_LoadHotSurfaces(void) {
    fileHandle_t f;
    int len, i, j, numShadersBsp, numSurfs, numVerts, numIndexes;
    dheader_t header;
    dshader_t* shaders = NULL;
    dsurface_t* surfs = NULL;
    drawVert_t* verts = NULL;
    int* indexes = NULL;
    byte* cls = NULL;
    int* clsHook = NULL;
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

    shaders = Amb_ReadLump(f, len, &header.lumps[LUMP_SHADERS], sizeof(dshader_t), &numShadersBsp);
    surfs = Amb_ReadLump(f, len, &header.lumps[LUMP_SURFACES], sizeof(dsurface_t), &numSurfs);
    if (!shaders || !surfs) {
        goto done;
    }

    cls = CG_CallocMem(numShadersBsp + 1);
    clsHook = CG_CallocMem((numShadersBsp + 1) * sizeof(int));
    if (!cls || !clsHook) {
        goto done;
    }
    for (i = 0; i < numShadersBsp; i++) {
        cls[i] = Amb_ClassifyShader(&shaders[i], &clsHook[i]);
    }
    for (i = 0; i < numSurfs; i++) {
        int s = surfs[i].shaderNum;
        if (s >= 0 && s < numShadersBsp && cls[s]) {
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
        int type, hook;

        if (sf->shaderNum < 0 || sf->shaderNum >= numShadersBsp) {
            continue;
        }
        type = cls[sf->shaderNum];
        hook = clsHook[sf->shaderNum];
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
                Amb_AddHotTri(&verts[sf->firstVert + a], &verts[sf->firstVert + b], &verts[sf->firstVert + c], type, hook);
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
                    Amb_AddHotTri(&v[y * w + x], &v[(y + 1) * w + x], &v[y * w + x + 1], type, hook);
                    Amb_AddHotTri(&v[(y + 1) * w + x], &v[(y + 1) * w + x + 1], &v[y * w + x + 1], type, hook);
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
    if (clsHook) CG_FreeMem(clsHook);
}

/*
=============================================================================
Motion shared by motes and particles
=============================================================================
*/

// A slow breeze shared by everything, so it moves as one body of air.
static vec3_t breeze;

static void Amb_SetBreeze(float now) {
    breeze[0] = 1.4f * sin(now * 0.05f) + 0.6f * sin(now * 0.13f + 1.0f);
    breeze[1] = 1.4f * cos(now * 0.04f + 2.0f) + 0.6f * sin(now * 0.11f);
    breeze[2] = 0;
}

// Wobble of the position (not the velocity): units/s.
static void Amb_Drift(vec3_t out, float now, float freq, float amp, const float* ph) {
    float t = now * freq;

    out[0] = amp * (Amb_Sin(t + ph[0]) + 0.5f * Amb_Sin(t * 2.7f + ph[1]));
    out[1] = amp * (Amb_Sin(t * 1.3f + ph[1]) + 0.5f * Amb_Sin(t * 2.3f + ph[2]));
    out[2] = amp * (0.6667f * Amb_Sin(t * 0.9f + ph[2]) + 0.3333f * Amb_Sin(t * 3.1f + ph[0]));
}

// An occasional glint as a flake turns towards the light: between glints
// the particle is a quarter dimmer, at a glint up to 1 + twinkle brighter.
static float Amb_Twinkle(float now, float amount, float freq, float ph) {
    float tw = Amb_Sin(now * freq + ph);

    tw = tw > 0 ? tw * tw * tw * tw * tw * tw : 0;
    return 1.0f - 0.25f * MIN(amount, 1.0f) + amount * tw;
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

static void Amb_Park(ambMote_t* m, float now, float life) {
    m->d.life = life;
    m->birth = now;
    m->parked = qtrue;
}

static void Amb_SpawnMote(ambMote_t* m, float now, qboolean scatter, qboolean underwater) {
    static const vec3_t up = {0, 0, 1};
    int tries;
    vec3_t p;
    qboolean found = qfalse;

    for (tries = 0; tries < 4 && spawnBudget > 0; tries++, spawnBudget--) {
        p[0] = cg.refdef.vieworg[0] + Amb_CRand() * AMB_RANGE;
        p[1] = cg.refdef.vieworg[1] + Amb_CRand() * AMB_RANGE;
        p[2] = cg.refdef.vieworg[2] + Amb_CRand() * AMB_RANGE * 0.6f;
        if (Amb_ValidSpot(p, underwater)) {
            found = qtrue;
            break;
        }
    }
    if (!found) {
        // Try again a little later.
        Amb_Park(m, now, 0.2f + Amb_Rand() * 0.4f);
        return;
    }

    VectorCopy(p, m->org);
    if (!numDustTemplates || (dustRuns > 0 && (numDustTemplates < AMB_DUST_TEMPLATES || (dustBirths++ % AMB_SCRIPT_SHARE) == 0))) {
        dustRuns--;
        if (!Amb_RunHook(hookDust, p, up, now, m)) {
            Amb_Park(m, now, 1.0f + Amb_Rand());
            return;
        }
        dustTemplates[nextDustTemplate] = m->d;
        nextDustTemplate = (nextDustTemplate + 1) % AMB_DUST_TEMPLATES;
        if (numDustTemplates < AMB_DUST_TEMPLATES) {
            numDustTemplates++;
        }
    } else {
        m->d = dustTemplates[(int)(Amb_Rand() * numDustTemplates) % numDustTemplates];
    }

    m->birth = scatter ? now - Amb_Rand() * m->d.life : now;
    m->ph[0] = Amb_Rand() * 2.0f * M_PI;
    m->ph[1] = Amb_Rand() * 2.0f * M_PI;
    m->ph[2] = Amb_Rand() * 2.0f * M_PI;
    m->ph[3] = Amb_Rand() * 2.0f * M_PI;
    m->light = m->target = 0;
    VectorSet(m->color, 1, 1, 1);
    VectorSet(m->targetColor, 1, 1, 1);
    VectorSet(m->lightDir, 0, 0, 1);
    m->nextLight = 0;
    m->parked = qfalse;
}

static void Amb_SampleLight(ambMote_t* m) {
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
        m->d.life = 0; // drifted into a wall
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
    // Keep dust nearly white with a hint of the light's colour; the
    // script's colour tints it on top.
    m->targetColor[0] = 0.45f + 0.55f * m->targetColor[0];
    m->targetColor[1] = 0.45f + 0.55f * m->targetColor[1];
    m->targetColor[2] = 0.45f + 0.55f * m->targetColor[2];
    VectorCopy(dir, m->lightDir);
}

static void Amb_UpdateMotes(float now, float dt, qboolean underwater) {
    int i, j;
    float k = dt > 0 ? 1.0f - (float)exp(-dt * 5.0f) : 0;

    for (i = 0; i < numMotes; i++) {
        ambMote_t* m = &motes[i];
        float s;
        qboolean moved = qfalse;

        if (now - m->birth > m->d.life || now < m->birth) {
            Amb_SpawnMote(m, now, qfalse, underwater);
            if (m->parked) {
                continue;
            }
        } else if (m->parked) {
            continue;
        }

        if (dt > 0) {
            vec3_t dr;
            Amb_Drift(dr, now, m->d.driftFreq, m->d.drift, m->ph);
            VectorAdd(dr, m->d.vel, dr);
            VectorMA(dr, m->d.breeze, breeze, dr);
            VectorMA(m->org, dt, dr, m->org);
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
                Amb_Park(m, now, 0.1f + Amb_Rand() * 0.3f);
                continue;
            }
            spawnBudget--;
            m->birth = now;
            m->nextLight = 0;
        }

        if (cg.time >= m->nextLight) {
            qboolean first = m->nextLight == 0;
            if (!trap_R_inPVS(cg.refdef.vieworg, m->org)) {
                Amb_Park(m, now, 0);
                continue;
            }
            Amb_SampleLight(m);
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
Embers: emitted by the hot surfaces around the camera
=============================================================================
*/

static float Amb_HookRate(int hook) {
    // Until a hook's first particle tells its rate, guess one.
    return hooks[hook].rate < 0 ? 1.0f : hooks[hook].rate;
}

static void Amb_ScanNearHot(void) {
    int i;
    float total = 0;
    vec3_t p;

    numNearHot = 0;
    nearRate = 0;
    nextNearScan = cg.time + 400;
    VectorCopy(cg.refdef.vieworg, nearScanOrg);

    for (i = 0; i < numHot; i++) {
        const ambHot_t* h = &hot[i];
        float w;
        if (h->hook < 0 || hooks[h->hook].broken || hooks[h->hook].empty) {
            continue;
        }
        if (DistanceSquared(h->center, cg.refdef.vieworg) > AMB_EMBER_RANGE * AMB_EMBER_RANGE) {
            continue;
        }
        VectorMA(h->center, 8.0f, h->normal, p);
        if (!trap_R_inPVS(cg.refdef.vieworg, p)) {
            continue;
        }
        // Flames are small quads: big ones (whole walls) count as one torch.
        w = h->type == AMB_HOT_FIRE ? MIN(h->area, AMB_RATE_AREA) : h->area;
        w *= Amb_HookRate(h->hook);
        if (w <= 0) {
            continue;
        }
        total += w;
        nearHot[numNearHot] = i;
        nearWeight[numNearHot] = total;
        numNearHot++;
    }
    nearRate = total / AMB_RATE_AREA * cg_ambientParticleDensity.value;
    if (nearRate > AMB_EMBER_MAX_RATE) {
        nearRate = AMB_EMBER_MAX_RATE;
    }
}

static void Amb_SpawnEmber(float now) {
    int lo, hi, c;
    float r, u, v;
    const ambHot_t* h;
    ambHook_t* hk;
    vec3_t p;

    if (!numNearHot || numParts >= AMB_MAX_PARTICLES) {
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
    hk = &hooks[h->hook];
    if (hk->numVariants >= AMB_HOOK_VARIANTS && (hk->births++ % AMB_SCRIPT_SHARE) != 0) {
        fxParticleDef_t def = hk->variants[(int)(Amb_Rand() * hk->numVariants) % hk->numVariants];
        VectorAdd(def.origin, p, def.origin);
        Amb_AddParticle(&def, now, qtrue);
        return;
    }
    Amb_RunHook(h->hook, p, h->normal, now, NULL);
}

static void Amb_EmitEmbers(float now, float dt) {
    int n, rescan;

    if (dt <= 0 || !numHot) {
        return;
    }
    rescan = rateChanged || cg.time >= nextNearScan || Distance(nearScanOrg, cg.refdef.vieworg) > 192.0f;
    rateChanged = qfalse;
    if (rescan) {
        Amb_ScanNearHot();
    }
    if (!numNearHot) {
        return;
    }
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

/*
=============================================================================
The particle pool
=============================================================================
*/

static void Amb_UpdateParticles(float now, float dt, qboolean keepAmbient) {
    int i;
    float lastDrag = -1, dragScale = 1; // particles mostly share their drag

    if (dt <= 0) {
        return;
    }
    for (i = 0; i < numParts; i++) {
        ambParticle_t* p = &parts[i];
        float age = now - p->birth;

        if (age > p->life || age < 0 || (p->ambient && !keepAmbient)) {
            Amb_KillParticle(i--);
            continue;
        }
        if (p->turb != 0) {
            float t = now * p->turbFreq + p->ph;
            // Rising hot air with some turbulence.
            p->vel[0] += (Amb_Sin(t) + 0.5f * Amb_Sin(t * 2.9f)) * p->turb * dt;
            p->vel[1] += (Amb_Sin(t * 1.1f + 1.5708f) + 0.5f * Amb_Sin(t * 3.7f)) * p->turb * dt;
            if (p->turbZ != 0) {
                p->vel[2] += (Amb_Sin(t * 1.3f + 0.7f) + 0.5f * Amb_Sin(t * 3.3f + 2.1f)) * p->turb * p->turbZ * dt;
            }
        }
        p->vel[2] -= p->gravity * dt;
        if (p->drag > 0) {
            if (p->drag != lastDrag) {
                lastDrag = p->drag;
                dragScale = (float)exp(-dt * p->drag);
            }
            VectorScale(p->vel, dragScale, p->vel);
        }
        VectorMA(p->org, dt, p->vel, p->org);
        if (p->drift != 0 || p->breeze != 0) {
            vec3_t dr;
            float ph[3];
            ph[0] = p->ph;
            ph[1] = p->ph * 1.7f + 1.0f;
            ph[2] = p->ph * 2.3f + 2.0f;
            Amb_Drift(dr, now, p->driftFreq, p->drift, ph);
            VectorMA(dr, p->breeze, breeze, dr);
            VectorMA(p->org, dt, dr, p->org);
        }
        // A quarter of them each frame is plenty at these speeds.
        if (p->collide && ((i + cg.clientFrame) & 3) == 0 &&
            (trap_CM_PointContents(p->org, 0) & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME))) {
            Amb_KillParticle(i--);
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

// Returns qfalse when the point is off screen. Fills the distance.
static qboolean Amb_InView(const ambView_t* v, const vec3_t p, float margin, float* dist) {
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

// Far particles stay at least minPx wide, dimmed by grow^dim instead: 2 keeps
// the light they add (dust), less keeps them visible (sparks).
static void Amb_MinPixels(const ambView_t* v, float dist, float minPx, float dim, float* size, float* a) {
    float px = *size * v->pxPerUnit / dist;
    float grow;

    if (px >= minPx || px <= 0) {
        return;
    }
    grow = minPx / px;
    *size *= grow;
    if (dim == 2.0f) {
        *a /= grow * grow;
    } else if (dim == 0.5f) {
        *a /= (float)sqrt(grow);
    } else {
        *a /= (float)pow(grow, dim);
    }
}

static void Amb_DrawMotes(const ambView_t* v, float now) {
    int i, s, n;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value;
    const float g = 0.6f; // forward scattering of the dust

    statMotes = 0;
    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    for (s = 0; s < numShaders; s++) {
        if (!shaderHandles[s]) {
            continue;
        }
        n = 0;
        for (i = 0; i < numMotes; i++) {
            const ambMote_t* m = &motes[i];
            float dist, size, a, age, cosT, phase;
            vec3_t vd, ax, ay;
            byte rgba[4];

            if (m->parked || m->d.shader != s || m->light < 0.01f) {
                continue;
            }
            size = m->d.size * sizeScale;
            if (!Amb_InView(v, m->org, size, &dist)) {
                continue;
            }

            // Fade in and out over its life, and with distance.
            age = now - m->birth;
            a = m->light;
            if (m->d.fadeIn > 0) {
                a *= MIN(1.0f, age / m->d.fadeIn);
            }
            if (m->d.fadeOut > 0) {
                a *= MIN(1.0f, (m->d.life - age) / m->d.fadeOut);
            }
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

            if (m->d.twinkle > 0) {
                a *= Amb_Twinkle(now, m->d.twinkle, m->d.twinkleFreq, m->ph[3]);
            }
            Amb_MinPixels(v, dist, m->d.minPx, m->d.minPxDim, &size, &a);
            a *= bright * m->d.alpha;
            if (a <= 0.002f) {
                continue;
            }

            VectorScale(cg.refdef.viewaxis[1], size, ax);
            VectorScale(cg.refdef.viewaxis[2], size, ay);
            rgba[0] = Amb_Byte(m->color[0] * m->d.tint[0] * a);
            rgba[1] = Amb_Byte(m->color[1] * m->d.tint[1] * a);
            rgba[2] = Amb_Byte(m->color[2] * m->d.tint[2] * a);
            rgba[3] = 0; // dust only adds light
            if (!rgba[0] && !rgba[1] && !rgba[2]) {
                continue;
            }
            Amb_EmitQuad(&quadVerts[n * 4], m->org, ax, ay, rgba);
            n++;
        }
        statMotes += n;
        if (n) {
            trap_R_AddPolysToScene(shaderHandles[s], 4, quadVerts, n);
        }
    }
}

static void Amb_DrawParticles(const ambView_t* v, float now) {
    int i, s, n;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value;

    statParts = 0;
    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    for (s = 0; s < numShaders; s++) {
        if (!shaderHandles[s]) {
            continue;
        }
        n = 0;
        for (i = 0; i < numParts; i++) {
            const ambParticle_t* p = &parts[i];
            float dist, size, a, f, len, vlen, glow;
            vec3_t vd, vp, ax, ay, c, col;
            byte rgba[4];
            float age;

            if (p->shader != s) {
                continue;
            }
            age = now - p->birth;
            f = age / p->life;
            if (f < 0 || f > 1) {
                continue;
            }
            size = (p->size0 + (p->size1 - p->size0) * f) * sizeScale;
            if (size <= 0 || !Amb_InView(v, p->org, size + (p->stretch > 0 ? 8.0f : 0), &dist)) {
                continue;
            }

            if (p->alphaCurve == 1.0f) {
                a = p->c1[3] + (p->c0[3] - p->c1[3]) * (1.0f - f);
            } else {
                a = p->c1[3] + (p->c0[3] - p->c1[3]) * (float)pow(1.0f - f, p->alphaCurve);
            }
            if (p->fadeIn > 0) {
                a *= MIN(1.0f, age / p->fadeIn);
            }
            if (p->fadeOut > 0) {
                a *= MIN(1.0f, (p->life - age) / p->fadeOut);
            }
            if (p->flicker != 0) {
                a *= 1.0f - p->flicker + p->flicker * (Amb_Sin(now * p->flickerFreq + p->ph * 7.0f) * 0.5f + 0.5f);
            }
            if (p->twinkle > 0) {
                a *= Amb_Twinkle(now, p->twinkle, p->twinkleFreq, p->ph * 3.0f);
            }
            if (dist < 40.0f) {
                a *= MAX(0.0f, (dist - 12.0f) / 28.0f);
            }

            VectorSubtract(p->org, cg.refdef.vieworg, vd);
            VectorScale(vd, 1.0f / dist, vd);
            Amb_MinPixels(v, dist, p->minPx, p->minPxDim, &size, &a);
            if (p->stretch > 0) {
                // Stretch along the motion as it would smear on film.
                VectorMA(p->vel, -DotProduct(p->vel, vd), vd, vp);
                vlen = VectorNormalize(vp);
                if (vlen < 0.01f) {
                    VectorCopy(cg.refdef.viewaxis[2], vp);
                }
                len = size + vlen * p->stretch;
                a *= size / len;
            } else {
                len = size;
            }
            a *= bright;
            if (a <= 0.004f) {
                continue;
            }

            if (p->stretch > 0) {
                CrossProduct(vd, vp, ax);
                VectorNormalize(ax);
                VectorScale(ax, size, ax);
                VectorScale(vp, len, ay);
                VectorMA(p->org, -len * 0.5f, vp, c);
            } else {
                VectorScale(cg.refdef.viewaxis[1], size, ax);
                VectorScale(cg.refdef.viewaxis[2], size, ay);
                VectorCopy(p->org, c);
            }

            // Premultiplied: the colour is the light the particle adds, the
            // alpha how much of what is behind it it covers.
            col[0] = p->c0[0] + (p->c1[0] - p->c0[0]) * f;
            col[1] = p->c0[1] + (p->c1[1] - p->c0[1]) * f;
            col[2] = p->c0[2] + (p->c1[2] - p->c0[2]) * f;
            glow = p->glow0 + (p->glow1 - p->glow0) * f;
            rgba[0] = Amb_Byte(col[0] * a);
            rgba[1] = Amb_Byte(col[1] * a);
            rgba[2] = Amb_Byte(col[2] * a);
            rgba[3] = Amb_Byte(a * (1.0f - glow));
            if (!rgba[0] && !rgba[1] && !rgba[2] && !rgba[3]) {
                continue;
            }
            Amb_EmitQuad(&quadVerts[n * 4], c, ax, ay, rgba);
            n++;
        }
        statParts += n;
        if (n) {
            trap_R_AddPolysToScene(shaderHandles[s], 4, quadVerts, n);
        }
    }
}

/*
=============================================================================
Entry points
=============================================================================
*/

static void Amb_ClearState(void) {
    numParts = 0;
    numDustTemplates = 0;
    nextDustTemplate = 0;
    emberAccum = 0;
    nextNearScan = 0;
    needReset = qtrue;
}

void CG_AmbientInit(void) {
    trap_Cvar_Register(&cg_ambientParticleDebug, "cg_ambientParticleDebug", "0", 0);
    rngState ^= (unsigned int)trap_Milliseconds();
    numShaders = 0;
    Amb_ShaderIndex(AMB_DEFAULT_SHADER);
    Amb_LoadScripts();
    Amb_LoadHotSurfaces();
    Amb_ClearState();
}

void CG_AmbientReset(void) {
    needReset = qtrue;
}

void CG_AmbientReload(void) {
    int i, n = 0;

    Amb_LoadScripts();
    Amb_LoadHotSurfaces();
    Amb_ClearState();
    for (i = 0; i < numHooks; i++) {
        n += !hooks[i].empty;
    }
    CG_Printf("particles: %i blocks (%i emit) from %i file(s) in %s%s\n", numHooks, n, numScriptFiles, AMB_SCRIPT_DIR,
              haveMapScript ? " and a map override" : "");
}

void CG_AmbientList(void) {
    int i;

    for (i = 0; i < numHooks; i++) {
        const ambHook_t* h = &hooks[i];
        CG_Printf("%-40s %-6s rate %s\n", h->name, h->empty ? "empty" : h->broken ? "^1error^7" : "ok",
                  h->rate < 0 ? "-" : va("%.3g", h->rate));
    }
    CG_Printf("%i particles alive, %i motes, %i shaders\n", numParts, numMotes, numShaders);
}

static void Amb_Reset(float now, qboolean underwater) {
    int i;
    float density = cg_ambientParticleDensity.value;

    if (density < 0) density = 0;
    if (density > 4) density = 4;
    numMotes = hookDust >= 0 ? (int)(AMB_BASE_MOTES * density) : 0;
    if (numMotes > AMB_MAX_MOTES) {
        numMotes = AMB_MAX_MOTES;
    }
    // Each mote needs its own script run or a copy of a recent one.
    numDustTemplates = 0;
    nextDustTemplate = 0;
    dustRuns = AMB_DUST_TEMPLATES;
    for (i = 0; i < numMotes; i++) {
        spawnBudget = 4;
        Amb_SpawnMote(&motes[i], now, qtrue, underwater);
    }
    for (i = 0; i < numParts; i++) {
        if (parts[i].ambient) {
            Amb_KillParticle(i--);
        }
    }
    emberAccum = 0;
    nextNearScan = 0;

    // Run the embers for a while so a seek or a screenshot finds them in
    // flight, not just being born.
    if (numHot && cg_ambientEmbers.integer) {
        Amb_ScanNearHot();
        for (i = 0; i < 60; i++) {
            float t = now - 3.0f + i * 0.05f;
            Amb_EmitEmbers(t, 0.05f);
            Amb_UpdateParticles(t, 0.05f, qtrue);
        }
    }
}

static void Amb_Frame(void) {
    static float lastDensity;
    static qboolean wasUnderwater;
    float now, dt;
    qboolean underwater, embers;
    ambView_t view;
    int mode = Amb_Active() ? 1 : 0;

    if (cg.seeking) {
        needReset = qtrue;
        return;
    }
    if (cg.refdef.rdflags & RDF_NOWORLDMODEL) {
        return;
    }

    now = cg.time * 0.001f;
    dt = (cg.time - lastTime) * 0.001f;
    lastTime = cg.time;
    Amb_SetBreeze(now);
    statRuns = 0;

    if (!mode) {
        // Only particles from other scripts are left.
        lastMode = 0;
        Amb_UpdateParticles(now, dt < 0 || dt > 0.5f ? 0 : dt, qfalse);
        Amb_SetupView(&view);
        Amb_DrawParticles(&view, now);
        statMotes = 0;
        return;
    }

    underwater = (trap_CM_PointContents(cg.refdef.vieworg, 0) & CONTENTS_WATER) != 0;
    if (!lastMode || dt < 0 || dt > 0.5f || lastDensity != cg_ambientParticleDensity.value) {
        needReset = qtrue;
    }
    if (underwater != wasUnderwater) {
        needReset = qtrue;
        wasUnderwater = underwater;
    }
    lastMode = mode;
    lastDensity = cg_ambientParticleDensity.value;

    if (needReset) {
        needReset = qfalse;
        Amb_Reset(now, underwater);
        dt = 0;
    }

    spawnBudget = 256;
    dustRuns = AMB_DUST_RUNS_PER_FRAME;
    Amb_UpdateMotes(now, dt, underwater);
    embers = cg_ambientEmbers.integer && numHot;
    if (embers) {
        Amb_EmitEmbers(now, dt);
    }
    Amb_UpdateParticles(now, dt, embers);

    Amb_SetupView(&view);
    Amb_DrawMotes(&view, now);
    Amb_DrawParticles(&view, now);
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
    static int frames, sumRuns;
    double t0;

    if (!Amb_Active()) {
        lastMode = 0;
        if (!numParts) {
            return;
        }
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
    sumRuns += statRuns;
    if (++frames >= 120) {
        avgUs = sumUs / frames;
        sumUs = 0;
        frames = 0;
    } else if (cg_ambientParticleDebug.integer == 2) {
        return;
    }
    {
        int i, parked = 0, lit = 0, embers = 0;
        float sum = 0;
        for (i = 0; i < numParts; i++) {
            embers += parts[i].ambient;
        }
        for (i = 0; i < numMotes; i++) {
            if (motes[i].parked) {
                parked++;
            } else {
                sum += motes[i].target;
                if (motes[i].target > 0.05f) {
                    lit++;
                }
            }
        }
        CG_Printf("ambient: %.0f us/frame, %i motes (%i parked, %i lit, mean light %.3f), drawn %i motes %i/%i particles (%i embers), "
                  "%i hot tris near, rate %.1f/s, %i script runs (%.1f us each)\n",
                  avgUs, numMotes, parked, lit, numMotes > parked ? sum / (numMotes - parked) : 0, statMotes, statParts, numParts, embers,
                  numNearHot, nearRate, sumRuns, sumRuns ? statRunUs / sumRuns : 0.0);
        sumRuns = 0;
        statRunUs = 0;
        if (cg_ambientParticleDebug.integer != 2) {
            trap_Cvar_Set("cg_ambientParticleDebug", "0");
        }
    }
}
