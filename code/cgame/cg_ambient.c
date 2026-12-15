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

Zones (FX-02) come from the map too, each family with its own cvar:

  water and slime surfaces    ambient/water/steam, ambient/water/drip (born
                              on the ceiling above the water, falls into it),
                              ambient/water/insect, ambient/water/ripple,
                              ambient/slime; ambient/slime/<colour> instead
                              for blue, red, yellow, purple or orange slime
                              (by the shader's name) (cg_ambientWater)
  inside water                ambient/underwater/bubble and .../speck, born
                              anywhere in the water around the camera
                              (cg_ambientUnderwater)
  trigger_push                ambient/jumppad: dir is the push direction,
                              parentVelocity the launch velocity and end
                              where it lands (cg_ambientJumppads)
  trigger_teleport            ambient/teleporter around the trigger and
                              ambient/teleporter/exit at its destination;
                              `swirl` turns them around its vertical axis
                              (cg_ambientTeleporters)
  trigger_hurt                ambient/hurt, born in the top of the volume:
                              flies over pits and spikes (cg_ambientHurt)
  under the sky               ambient/outdoor/dust, .../leaf, .../smoke, born
                              in the open air around the camera where the
                              sky is straight above (cg_ambientOutdoor);
                              under a hell or fire sky (by its shader name)
                              ambient/outdoor/hell/ember, .../ash and
                              .../smoke take their place when they exist
  fish                        ambient/underwater/fish: a school born
                              together in the water around the camera, that
                              wanders, keeps to the water and flees from
                              players and the camera (cg_ambientFish)

A trigger_hurt whose top is in a fog volume runs ambient/hurt/fog instead
of ambient/hurt, if it exists: dark flies cannot be seen in thick fog; its
particles are born up to the top of the fog, most of them around the
camera. One whose top is dark (light grid) runs ambient/hurt/dark instead.
Fish also flee from missiles in the water and from explosions and bullet
hits in or on it, where ambient/underwater/blast runs too (bubbles).
A particle of hook X that dies crossing a water surface (a drip falling in,
a bubble coming out) runs X/splash there, with dir straight up.

For all of these parentOrigin is the centre of the zone. Surface and
trigger zones near the camera share one budget of births a second; the
volume ones (underwater, outdoor) have their own, with `rate` counted per
64x64x64 cell of qualifying space around the camera. For jump pads and
teleporters `rate` is per trigger, for trigger_hurt per 64x64 of its
footprint from 64x64 up to 256x256.

The `particle` command also works in any other .fx script (an impact, a
teleport), where the particle is born at the script's origin.
===========================================================================
*/

#include "cg_local.h"
#include "cg_mem.h"
#include "../qcommon/qfiles.h"

#if !defined(Q3_VM) && !defined(_WIN32)
#include <time.h>
#endif

#define AMB_MAX_MOTES 2400
#define AMB_BASE_MOTES 600
#define AMB_RANGE 224.0f  // half size of the box of motes around the camera

#define AMB_MAX_PARTICLES 3072
#define AMB_MAX_HOT 8192        // triangles of lava, flames and water kept from the map
#define AMB_MAX_BOXES 512       // jump pads, teleporters and hurt zones
#define AMB_MAX_NEAR 8192       // (source, hook) pairs emitting around the camera
#define AMB_EMBER_RANGE 1600.0f // emitters farther than this from the camera are idle
#define AMB_HURT_RANGE 640.0f   // hurt zones (often whole pits) are clipped to this
#define AMB_EMBER_MAX_RATE 300.0f // a lava pit with its ash flakes (FX-18) wants more than 150
#define AMB_RATE_AREA 4096.0f   // `rate` is per 64x64 units of surface
#define AMB_RATE_CELL 262144.0f // and per 64x64x64 units of volume
#define AMB_VOL_MAX_RATE 120.0f // spawn attempts/s of one volume hook
#define AMB_PUSH_GRAVITY 800.0f

// Kinds of source: surfaces from the BSP, then trigger boxes.
enum {
    AMB_HOT_NONE,
    AMB_HOT_LAVA,
    AMB_HOT_FIRE,
    AMB_HOT_WATER,
    AMB_HOT_SLIME,
    AMB_HOT_PUSH,
    AMB_HOT_TELE,
    AMB_HOT_TELEEXIT,
    AMB_HOT_HURT,
    // volumes around the camera
    AMB_VOL_UNDERWATER,
    AMB_VOL_OUTDOOR,
    AMB_VOL_FISH,
    AMB_NUM_KINDS
};

// What switches a kind off: cg_ambientEmbers, or one of the zone cvars.
enum {
    AMB_FAM_EMBERS,
    AMB_FAM_WATER,
    AMB_FAM_UNDERWATER,
    AMB_FAM_JUMPPADS,
    AMB_FAM_TELEPORTERS,
    AMB_FAM_HURT,
    AMB_FAM_OUTDOOR,
    AMB_FAM_FISH,
    AMB_NUM_FAMS
};

// Where a hook's particle is born.
enum {
    AMB_PLACE_SURFACE, // on the surface, a little above it
    AMB_PLACE_CEILING, // on the ceiling above the surface (drips)
    AMB_PLACE_BOTTOM,  // the bottom of a trigger (jump pads)
    AMB_PLACE_BOX,     // anywhere in a trigger
    AMB_PLACE_TOP,     // the top of a trigger (hurt)
    AMB_PLACE_VOLUME   // the camera's volume
};

typedef struct {
    int kind, place;
    const char* name;
    const char* hellName; // used instead under a hell sky, when it exists
} ambHookSpec_t;

static const ambHookSpec_t hookSpecs[] = {
    {AMB_HOT_LAVA, AMB_PLACE_SURFACE, "ambient/lava"},
    {AMB_HOT_FIRE, AMB_PLACE_SURFACE, "ambient/flame"},
    {AMB_HOT_WATER, AMB_PLACE_SURFACE, "ambient/water/steam"},
    {AMB_HOT_WATER, AMB_PLACE_CEILING, "ambient/water/drip"},
    {AMB_HOT_WATER, AMB_PLACE_SURFACE, "ambient/water/insect"},
    {AMB_HOT_WATER, AMB_PLACE_SURFACE, "ambient/water/ripple"},
    {AMB_HOT_SLIME, AMB_PLACE_SURFACE, "ambient/slime"},
    {AMB_HOT_PUSH, AMB_PLACE_BOTTOM, "ambient/jumppad"},
    {AMB_HOT_TELE, AMB_PLACE_BOX, "ambient/teleporter"},
    {AMB_HOT_TELEEXIT, AMB_PLACE_BOX, "ambient/teleporter/exit"},
    {AMB_HOT_HURT, AMB_PLACE_TOP, "ambient/hurt"},
    {AMB_VOL_UNDERWATER, AMB_PLACE_VOLUME, "ambient/underwater/bubble"},
    {AMB_VOL_UNDERWATER, AMB_PLACE_VOLUME, "ambient/underwater/speck"},
    {AMB_VOL_OUTDOOR, AMB_PLACE_VOLUME, "ambient/outdoor/dust", "ambient/outdoor/hell/ember"},
    {AMB_VOL_OUTDOOR, AMB_PLACE_VOLUME, "ambient/outdoor/leaf", "ambient/outdoor/hell/ash"},
    {AMB_VOL_OUTDOOR, AMB_PLACE_VOLUME, "ambient/outdoor/smoke", "ambient/outdoor/hell/smoke"},
    {AMB_VOL_FISH, AMB_PLACE_VOLUME, "ambient/underwater/fish"},
};
#define AMB_NUM_SPECS ARRAY_LEN(hookSpecs)

static const int kindFamily[AMB_NUM_KINDS] = {
    AMB_FAM_EMBERS, AMB_FAM_EMBERS, AMB_FAM_EMBERS, AMB_FAM_WATER, AMB_FAM_WATER, AMB_FAM_JUMPPADS,
    AMB_FAM_TELEPORTERS, AMB_FAM_TELEPORTERS, AMB_FAM_HURT, AMB_FAM_UNDERWATER, AMB_FAM_OUTDOOR, AMB_FAM_FISH,
};

static const char* const famCvarNames[AMB_NUM_FAMS] = {
    "cg_ambientEmbers", "cg_ambientWater", "cg_ambientUnderwater", "cg_ambientJumppads",
    "cg_ambientTeleporters", "cg_ambientHurt", "cg_ambientOutdoor", "cg_ambientFish",
};

// The camera's box for volume hooks: half sizes (underwater, outdoor, fish).
static const vec3_t volRange[3] = {{320, 320, 200}, {768, 768, 384}, {480, 480, 240}};

#define AMB_SCRIPT_DIR "scripts/particles"
#define AMB_SCRIPT_BUF (96 * 1024)
#define AMB_MAX_HOOKS 64
#define AMB_MAX_SHADERS 24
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
    const void* variantSrc[AMB_HOOK_VARIANTS]; // the trigger it came from
    int numVariants, nextVariant;
    unsigned int births;
    unsigned int spawned; // particles born since the scripts were loaded
    int splash;           // <name>/splash, run where its particles cross a water surface; -1 if none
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
    float swirl, spin;
    vec2_t center;          // of the swirl
    short splash;           // hook to run where it dies crossing a water surface, -1 if none
    byte shader, collide, ambient, flat;
    // Flakes (FX-18): a flat or curled piece turning in 3D.
    byte flake, flakeShapes; // its shape (1 based, 0: not a flake) of how many in the image
    float tumble, curl;     // radians/s it turns; how far each half bends
    float cool;             // seconds the colour and glow take to reach their end, 0: the whole life
    vec3_t axis, normal, side; // turning axis at birth; the flake's normal and width at birth
} ambParticle_t;

#define AMB_COLLIDE_SOLID 1 // dies in solids and liquids
#define AMB_COLLIDE_WATER 2 // dies in solids and out of water

#define AMB_MAX_SPLASHES 8 // splash scripts run at most this often a frame

/*
Fish swim in schools: each school has a spot it heads for, and every fish
steers towards it, keeps with the others (cohesion, alignment), out of their
way (separation), away from players and the camera, and inside the water. A
probe ahead of each fish turns it before it leaves the water; one that ends
up out of it anyway goes back to its last spot in the water.
*/
#define AMB_MAX_FISH 96
#define AMB_MAX_SCHOOLS 16
#define AMB_FISH_FRAMES 4 // swim cycle in the sprite, stacked top to bottom

typedef struct {
    vec3_t org, vel;
    vec3_t lastGood;        // last spot known to be in water
    float birth, life, ph;
    float size, speed;      // half length; cruise speed in units/s
    float panic;            // 0..1, decays
    float beat;             // swim cycle, in frames
    float outTime;          // seconds out of the water
    float fadeIn, fadeOut, minPx, minPxDim, glow, lit;
    vec4_t color;
    vec3_t light;           // light grid colour where it swims, smoothed
    int nextLight;
    int school;
    byte shader;
    signed char side;       // which way it faces on screen when it swims at the camera
    // The water is probed every other frame (tick): what the last probes
    // found stands in between.
    byte tick, dryAhead, dryAbove, out;
} ambFish_t;

typedef struct {
    vec3_t target;          // where it swims to
    float nextTarget;       // seconds
    vec3_t center, vel;     // means of its fish, from the last frame
    int count;
    float flee;             // how near a threat scares them
    float scaredUntil;      // seconds; it fled to a new spot and keeps to it until then
} ambSchool_t;

static ambFish_t fish[AMB_MAX_FISH];
static int numFish;
static ambSchool_t schools[AMB_MAX_SCHOOLS];
static int statFish, statFishProbes, statBlasts, statSplashes;
static int blastHook = -1;                // ambient/underwater/blast, bubbles where something explodes in water
static int blastKey[MAX_GENTITIES];       // the last event of each entity a blast was taken from
static int blastSnapTime;

// A surface triangle (v0, e1, e2) or a trigger box (mins, maxs).
typedef struct {
    vec3_t v0, e1, e2, normal, center;
    float area;
    int type;
    int hook;               // its shader's own hook, or -1 for those of its type
    vec3_t mins, maxs;
    vec3_t end, vel;        // jump pads: landing spot and launch velocity
    qboolean fogged;        // hurt zones: the top is in a fog volume...
    float fogTop;           // ...that reaches up to here
    float light;            // hurt zones: how lit the top is (see Amb_ZoneLight)
} ambHot_t;

// A source near the camera and one of its hooks.
typedef struct {
    const ambHot_t* h;
    int hook, place;
    float weight;           // running total
    vec2_t mins, maxs;      // boxes: the part near the camera
} ambNear_t;

static char ambScript[AMB_SCRIPT_BUF];
static int ambScriptUsed;
static ambHook_t hooks[AMB_MAX_HOOKS];
static int numHooks;
static ambHook_t* pendingHook;
static int hookDust = -1;
static int specHook[AMB_NUM_SPECS]; // hook of each spec, -1 if not loaded
static vmCvar_t famCvars[AMB_NUM_FAMS];
static int famCvarCount;            // sum of modification counts
static qboolean mapHasWater, mapHasSky, mapSkyIsSpace, mapSkyIsHell;
static float volAccum[AMB_NUM_SPECS];
static int statVolTries, statVolBirths;

// Is the sky straight above? Cached per 64 unit cell.
#define AMB_SKY_CACHE 8192
static unsigned int skyCache[AMB_SKY_CACHE];
// How much a mote sees of the dominant light (Amb_SampleLight), cached the
// same way: the long trace is most of the cost of lighting a mote. The world
// does not move, so an entry lasts as long as the map.
#define AMB_OCCL_CACHE 8192
static unsigned int occlCache[AMB_OCCL_CACHE];
static byte occlLevel[AMB_OCCL_CACHE];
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
static ambHot_t boxes[AMB_MAX_BOXES];
static int numBoxes;
static ambNear_t* nearSrc;
static int numNearHot;
// The hot triangles by columns of AMB_HOT_COLUMN units (x, y), built at load,
// so the scan for the ones near the camera only looks at nearby columns.
#define AMB_HOT_COLUMN 256.0f
#define AMB_HOT_COLUMNS (AMB_MAX_HOT * 2) // hash slots, a power of two
typedef struct {
    int key, first, count; // count 0: a free slot
    int filled;            // while building
} ambColumn_t;
static ambColumn_t* hotColumns;
static int* hotColumnTris;
static unsigned int hotMark[AMB_MAX_HOT / 32];
static float nearRate;
static int nextNearScan;
static vec3_t nearScanOrg;
static float emberAccum;
static qboolean rateChanged; // a hook told its rate: weigh the surfaces again

// A flake takes two quads (its two halves can bend).
static polyVert_t quadVerts[(AMB_MAX_MOTES > AMB_MAX_PARTICLES * 2 ? AMB_MAX_MOTES : AMB_MAX_PARTICLES * 2) * 4];

// While a hook runs: where its particles go.
static int runHook = -1;
static float runBirth;
static ambMote_t* runMote;
static int runEmitted;
static vec3_t runOrigin;
static const void* runSrc;   // the trigger box a hook runs for, if any
static fxParticleDef_t* runCapture; // when set the particle lands here (fish)
static int splashRuns;       // splash scripts left this frame
static vec3_t runCenter;     // its centre, for swirl

static int lastTime;
static qboolean needReset = qtrue;
static int lastMode;
static unsigned int rngState = 0x9e3779b9u;
static int spawnBudget; // spawn attempts left this frame
static vmCvar_t cg_ambientParticleDebug;
static int statMotes, statParts, statRuns;
static double statRunUs; // time spent in scripts, while debugging
// cg_ambientParticleDebug: microseconds of each part of a frame, and the light
// samples and near source scans done
enum { AMB_SEC_MOTES, AMB_SEC_EMBERS, AMB_SEC_VOLUMES, AMB_SEC_PARTICLES, AMB_SEC_FISH, AMB_SEC_DRAWMOTES, AMB_SEC_DRAWPARTS, AMB_SEC_DRAWFISH, AMB_NUM_SECS };
static const char* ambSecNames[AMB_NUM_SECS] = {"motes", "embers", "volumes", "particles", "fish", "draw motes", "draw particles", "draw fish"};
static double statSecUs[AMB_NUM_SECS];
static int statLightSamples, statScans;
static double statScanUs;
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
}

// Once the map is read: the hook of each spec (a hell sky has its own) and
// the splash of each hook.
static void Amb_ResolveHooks(void) {
    char name[MAX_QPATH + 8];
    int i;

    for (i = 0; i < (int)AMB_NUM_SPECS; i++) {
        specHook[i] = -1;
        if (mapSkyIsHell && hookSpecs[i].hellName) {
            specHook[i] = Amb_FindHook(hookSpecs[i].hellName);
        }
        if (specHook[i] < 0) {
            specHook[i] = Amb_FindHook(hookSpecs[i].name);
        }
    }
    for (i = 0; i < numHooks; i++) {
        Com_sprintf(name, sizeof(name), "%s/splash", hooks[i].name);
        hooks[i].splash = Amb_FindHook(name);
    }
    blastHook = Amb_FindHook("ambient/underwater/blast");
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
// runMote when set, else in the pool, born at runBirth. src is the zone it
// is born in, if any: parentOrigin is its centre, and for jump pads
// parentVelocity the launch velocity and end the landing spot.
static qboolean Amb_RunHook(int hook, const vec3_t org, const vec3_t dir, float birth, ambMote_t* mote, const ambHot_t* src) {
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
    VectorCopy(src ? src->center : org, ScriptVars.parentOrigin);
    if (src) {
        VectorCopy(src->vel, ScriptVars.parentVelocity);
        VectorCopy(src->end, ScriptVars.end);
        VectorCopy(src->end, ScriptVars.parentEnd);
    }
    VectorCopy(dir, ScriptVars.dir);
    VectorCopy(dir, ScriptVars.parentDir);
    VectorCopy(org, ScriptVars.lastDistancePosition);
    VectorCopy(org, ScriptVars.lastIntervalPosition);
    ScriptVars.lastDistanceTime = cg.time;
    ScriptVars.lastIntervalTime = cg.time;

    runHook = hook;
    runBirth = birth;
    runSrc = src;
    VectorCopy(src ? src->center : org, runCenter);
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

static qboolean Amb_HookLiveSplash(int hook) {
    int s = hooks[hook].splash;
    return s >= 0 && !hooks[s].empty && !hooks[s].broken;
}

static void Amb_KillParticle(int i) {
    parts[i] = parts[--numParts];
}

static void Amb_AddParticle(const fxParticleDef_t* def, float birth, qboolean ambient, const vec3_t center, int hook) {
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
    p->collide = def->collide >= 1.5f ? AMB_COLLIDE_WATER : def->collide != 0 ? AMB_COLLIDE_SOLID : 0;
    p->ambient = ambient;
    p->swirl = def->swirl;
    p->spin = def->spin;
    p->center[0] = center[0];
    p->center[1] = center[1];
    p->flat = def->flat > 0;
    p->splash = (short)(hook >= 0 && Amb_HookLiveSplash(hook) ? hooks[hook].splash : -1);
    p->cool = def->cool;
    p->flake = 0;
    if (def->flake >= 1.0f) {
        vec3_t r;
        // Its own shape, way of lying and axis to turn about; all random.
        p->flakeShapes = (byte)MIN(def->flake, 16.0f);
        p->flake = (byte)(1 + MIN((int)(Amb_Rand() * p->flakeShapes), p->flakeShapes - 1));
        p->tumble = def->tumble * (0.6f + 0.8f * Amb_Rand()) * (Amb_Rand() < 0.5f ? -1.0f : 1.0f);
        p->curl = def->curl * Amb_CRand();
        do {
            VectorSet(p->normal, Amb_CRand(), Amb_CRand(), Amb_CRand());
        } while (VectorNormalize(p->normal) < 0.1f);
        do {
            VectorSet(p->axis, Amb_CRand(), Amb_CRand(), Amb_CRand());
        } while (VectorNormalize(p->axis) < 0.1f);
        do {
            VectorSet(r, Amb_CRand(), Amb_CRand(), Amb_CRand());
            CrossProduct(p->normal, r, p->side);
        } while (VectorNormalize(p->side) < 0.1f);
    }

    // Take the colour of the light where it is born: leaves, smoke and
    // flies that are not lights of their own.
    if (def->lit > 0) {
        vec3_t amb, dirLight, dir;
        int k;
        float lit = MIN(def->lit, 1.0f);
        if (!trap_R_LightForPoint(p->org, amb, dirLight, dir)) {
            VectorSet(amb, 96, 96, 96);
            VectorClear(dirLight);
        }
        for (k = 0; k < 3; k++) {
            float l = (amb[k] + 0.6f * dirLight[k]) * (1.0f / 160.0f);
            l = 1.0f - lit + lit * MIN(l, 2.0f);
            p->c0[k] *= l;
            p->c1[k] *= l;
        }
    }
}

void CG_AmbientParticle(const fxParticleDef_t* def) {
    runEmitted++;
    if (runCapture) {
        // A fish: the native school code takes it from here.
        ambHook_t* h = &hooks[runHook];
        if (h->rate != def->rate) {
            h->rate = def->rate;
            rateChanged = qtrue;
        }
        h->spawned++;
        *runCapture = *def;
        return;
    }
    if (runMote) {
        Amb_MoteDefFromParticle(&runMote->d, def);
        VectorCopy(def->origin, runMote->org);
        return;
    }
    if (runHook < 0) {
        // From another script (an impact, a teleport...).
        Amb_AddParticle(def, cg.time * 0.001f, qfalse, ScriptVars.parentOrigin, -1);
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
        h->variantSrc[h->nextVariant] = runSrc;
        h->spawned++;
        h->nextVariant = (h->nextVariant + 1) % AMB_HOOK_VARIANTS;
        if (h->numVariants < AMB_HOOK_VARIANTS) {
            h->numVariants++;
        }
    }
    Amb_AddParticle(def, runBirth, qtrue, runCenter, runHook);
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
        } else if ((s->contentFlags & CONTENTS_SLIME) || ((s->contentFlags & CONTENTS_WATER) && strstr(base, "slime"))) {
            type = AMB_HOT_SLIME;
        } else if (s->contentFlags & CONTENTS_WATER) {
            type = AMB_HOT_WATER;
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
        if (hooks[custom].empty) {
            return 0;
        }
    } else if (type == AMB_HOT_SLIME) {
        // Slime of another colour (troubledwaters' blue and red channels
        // look like glowing water) gets fumes of its colour, not green ones.
        static const char* const tints[] = {"blue", "red", "yellow", "purple", "orange"};
        int k;
        for (k = 0; k < (int)ARRAY_LEN(tints); k++) {
            if (strstr(base, tints[k])) {
                Com_sprintf(hookName, sizeof(hookName), "ambient/slime/%s", tints[k]);
                custom = Amb_FindHook(hookName);
                if (custom >= 0) {
                    *hook = custom;
                    return hooks[custom].empty ? 0 : type;
                }
                break;
            }
        }
    }
    // Otherwise the hooks of its type, chosen while playing.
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
    // Embers and steam only rise from the top of a liquid, not from the
    // sides or the bottom.
    if (type != AMB_HOT_FIRE && n[2] < 0.5f) {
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


/*
=============================================================================
Heat over lava (FX-18)

The lava triangles of the map become boxes of hot air: the triangles are
grouped by the height of their surface, each group is drawn onto a grid of
cells over its footprint, and the covered cells are cut into as few
rectangles as a greedy scan finds. Each rectangle rises from the lava up to
cg_lavaHeatHeight, or to the ceiling above it. Every frame the boxes nearest
the camera go to the renderer as RT_SHOCKWAVE refEntities with frame 2: it
bends the view through them (r_heatHaze) and fills them with smoke lit from
below (cg_lavaSmoke).
=============================================================================
*/

#define AMB_MAX_HEAT 64
#define AMB_HEAT_SEND 16        // boxes sent a frame, the renderer's limit
#define AMB_HEAT_RANGE 3072.0f  // farther boxes are left out
#define AMB_HEAT_GRID 128       // cells across a footprint, at most
#define AMB_HEAT_MAX_LAYERS 32

typedef struct {
    vec3_t mins, maxs; // mins[2]: the surface; maxs[2]: the top of the hot air
} ambHeat_t;

static ambHeat_t heatVols[AMB_MAX_HEAT];
static int numHeatVols;
static vmCvar_t cg_lavaSmoke;
static vmCvar_t cg_lavaSmokeDensity;
static vmCvar_t cg_lavaHeatHeight;
static int heatBuiltHeight; // cg_lavaHeatHeight the boxes were built with

static float Amb_TriTop(const ambHot_t* h) {
    return MAX(h->v0[2], MAX(h->v0[2] + h->e1[2], h->v0[2] + h->e2[2]));
}

// Is the point (x, y) over the triangle, seen from above?
static qboolean Amb_OverTri(const ambHot_t* h, float x, float y) {
    float ax = h->e1[0], ay = h->e1[1], bx = h->e2[0], by = h->e2[1];
    float px = x - h->v0[0], py = y - h->v0[1];
    float d = ax * by - ay * bx, u, v;

    if (fabs(d) < 1e-6f) {
        return qfalse;
    }
    u = (px * by - py * bx) / d;
    v = (ax * py - ay * px) / d;
    return u >= -0.01f && v >= -0.01f && u + v <= 1.01f;
}

static void Amb_AddHeatBox(float x0, float y0, float x1, float y1, float z, float height) {
    ambHeat_t* v;
    trace_t tr;
    vec3_t start, end;
    float top = height, cx, cy;
    int k;

    if (numHeatVols >= AMB_MAX_HEAT) {
        return;
    }
    // Up to the ceiling, if there is one lower: the middle and four points
    // halfway to the corners, keeping the highest (the most open).
    cx = 0.5f * (x0 + x1);
    cy = 0.5f * (y0 + y1);
    top = 0;
    for (k = 0; k < 5; k++) {
        float fx = k == 0 ? 0 : (k & 1 ? -0.25f : 0.25f), fy = k == 0 ? 0 : (k & 2 ? -0.25f : 0.25f);
        VectorSet(start, cx + fx * (x1 - x0), cy + fy * (y1 - y0), z + 4.0f);
        VectorSet(end, start[0], start[1], z + height);
        trap_CM_BoxTrace(&tr, start, end, NULL, NULL, 0, CONTENTS_SOLID);
        top = MAX(top, tr.startsolid ? 0 : tr.fraction * (height - 4.0f) + 4.0f);
    }
    if (top < 32.0f) {
        return;
    }
    v = &heatVols[numHeatVols++];
    VectorSet(v->mins, x0, y0, z - 2.0f);
    VectorSet(v->maxs, x1, y1, z + top);
}

static void Amb_BuildHeatVolumes(void) {
    float layerZ[AMB_HEAT_MAX_LAYERS];
    int numLayers = 0, i, l;
    float height = cg_lavaHeatHeight.value;
    static byte grid[AMB_HEAT_GRID * AMB_HEAT_GRID];

    numHeatVols = 0;
    heatBuiltHeight = cg_lavaHeatHeight.integer;
    if (height < 32.0f) {
        return;
    }
    height = MIN(height, 1024.0f);

    // The heights of the lava surfaces, within 24 units (a pool can be
    // drawn twice, a layer of glow over the lava).
    for (i = 0; i < numHot; i++) {
        float z;
        if (hot[i].type != AMB_HOT_LAVA) {
            continue;
        }
        z = Amb_TriTop(&hot[i]);
        for (l = 0; l < numLayers; l++) {
            if (fabs(layerZ[l] - z) < 24.0f) {
                break;
            }
        }
        if (l == numLayers && numLayers < AMB_HEAT_MAX_LAYERS) {
            layerZ[numLayers++] = z;
        }
    }

    for (l = 0; l < numLayers; l++) {
        vec2_t lo = {1e9f, 1e9f}, hi = {-1e9f, -1e9f};
        float cell, top = -1e9f;
        int w, h, x, y;

        for (i = 0; i < numHot; i++) {
            const ambHot_t* t = &hot[i];
            int k;
            if (t->type != AMB_HOT_LAVA || fabs(Amb_TriTop(t) - layerZ[l]) >= 24.0f) {
                continue;
            }
            top = MAX(top, Amb_TriTop(t));
            for (k = 0; k < 2; k++) {
                lo[k] = MIN(lo[k], MIN(t->v0[k], MIN(t->v0[k] + t->e1[k], t->v0[k] + t->e2[k])));
                hi[k] = MAX(hi[k], MAX(t->v0[k], MAX(t->v0[k] + t->e1[k], t->v0[k] + t->e2[k])));
            }
        }
        if (hi[0] <= lo[0] || hi[1] <= lo[1]) {
            continue;
        }
        // Cells of 32 units, larger on a footprint too big for the grid.
        cell = MAX(32.0f, MAX(hi[0] - lo[0], hi[1] - lo[1]) / AMB_HEAT_GRID);
        w = MIN((int)ceil((hi[0] - lo[0]) / cell), AMB_HEAT_GRID);
        h = MIN((int)ceil((hi[1] - lo[1]) / cell), AMB_HEAT_GRID);
        w = MAX(w, 1);
        h = MAX(h, 1);
        memset(grid, 0, sizeof(grid));

        for (i = 0; i < numHot; i++) {
            const ambHot_t* t = &hot[i];
            float tlo[2], thi[2];
            int k, gx0, gx1, gy0, gy1, cx, cy;
            if (t->type != AMB_HOT_LAVA || fabs(Amb_TriTop(t) - layerZ[l]) >= 24.0f) {
                continue;
            }
            for (k = 0; k < 2; k++) {
                tlo[k] = MIN(t->v0[k], MIN(t->v0[k] + t->e1[k], t->v0[k] + t->e2[k]));
                thi[k] = MAX(t->v0[k], MAX(t->v0[k] + t->e1[k], t->v0[k] + t->e2[k]));
            }
            gx0 = Com_Clamp(0, w - 1, (int)floor((tlo[0] - lo[0]) / cell));
            gx1 = Com_Clamp(0, w - 1, (int)floor((thi[0] - lo[0]) / cell));
            gy0 = Com_Clamp(0, h - 1, (int)floor((tlo[1] - lo[1]) / cell));
            gy1 = Com_Clamp(0, h - 1, (int)floor((thi[1] - lo[1]) / cell));
            for (y = gy0; y <= gy1; y++) {
                for (x = gx0; x <= gx1; x++) {
                    if (Amb_OverTri(t, lo[0] + (x + 0.5f) * cell, lo[1] + (y + 0.5f) * cell)) {
                        grid[y * AMB_HEAT_GRID + x] = 1;
                    }
                }
            }
            // A sliver that covers no cell centre still counts where it is.
            cx = Com_Clamp(0, w - 1, (int)((t->center[0] - lo[0]) / cell));
            cy = Com_Clamp(0, h - 1, (int)((t->center[1] - lo[1]) / cell));
            grid[cy * AMB_HEAT_GRID + cx] = 1;
        }

        // Greedy rectangles: the widest run from each free covered cell,
        // grown down while whole rows below it are covered.
        for (y = 0; y < h; y++) {
            for (x = 0; x < w; x++) {
                int x1, y1, xx;
                if (grid[y * AMB_HEAT_GRID + x] != 1) {
                    continue;
                }
                for (x1 = x; x1 + 1 < w && grid[y * AMB_HEAT_GRID + x1 + 1] == 1; x1++) {
                }
                for (y1 = y; y1 + 1 < h; y1++) {
                    for (xx = x; xx <= x1 && grid[(y1 + 1) * AMB_HEAT_GRID + xx] == 1; xx++) {
                    }
                    if (xx <= x1) {
                        break;
                    }
                }
                for (i = y; i <= y1; i++) {
                    for (xx = x; xx <= x1; xx++) {
                        grid[i * AMB_HEAT_GRID + xx] = 2;
                    }
                }
                Amb_AddHeatBox(lo[0] + x * cell, lo[1] + y * cell, lo[0] + (x1 + 1) * cell, lo[1] + (y1 + 1) * cell, top, height);
            }
        }
    }
}

static qboolean Amb_HeatFlag(const vmCvar_t* cv) {
    return cv->integer == 1 || (cv->integer == 2 && cg.demoPlayback);
}

/*
The boxes nearest the camera, to the renderer. Runs whether or not the
ambient particles are on.
*/
static void Amb_AddHeatVolumes(void) {
    static int order[AMB_MAX_HEAT];
    static float dist[AMB_MAX_HEAT];
    char buf[16];
    int i, j, n = 0, haze;
    float smoke;

    trap_Cvar_Update(&cg_lavaSmoke);
    trap_Cvar_Update(&cg_lavaSmokeDensity);
    trap_Cvar_Update(&cg_lavaHeatHeight);
    trap_Cvar_VariableStringBuffer("r_heatHaze", buf, sizeof(buf));
    haze = atoi(buf);
    haze = haze == 1 || (haze == 2 && cg.demoPlayback);
    smoke = Amb_HeatFlag(&cg_lavaSmoke) ? Com_Clamp(0.0f, 4.0f, cg_lavaSmokeDensity.value) : 0.0f;
    if (!haze && smoke <= 0.0f) {
        return;
    }
    if (cg_lavaHeatHeight.integer != heatBuiltHeight && hot) {
        Amb_BuildHeatVolumes();
    }

    for (i = 0; i < numHeatVols; i++) {
        const ambHeat_t* v = &heatVols[i];
        float d = 0, e;
        int k;
        for (k = 0; k < 3; k++) {
            e = MAX(v->mins[k] - cg.refdef.vieworg[k], cg.refdef.vieworg[k] - v->maxs[k]);
            if (e > 0) {
                d += e * e;
            }
        }
        if (d > AMB_HEAT_RANGE * AMB_HEAT_RANGE) {
            continue;
        }
        // Insertion sort, nearest first.
        for (j = n; j > 0 && dist[j - 1] > d; j--) {
            dist[j] = dist[j - 1];
            order[j] = order[j - 1];
        }
        dist[j] = d;
        order[j] = i;
        n++;
    }

    for (i = 0; i < n && i < AMB_HEAT_SEND; i++) {
        const ambHeat_t* v = &heatVols[order[i]];
        refEntity_t re;

        memset(&re, 0, sizeof(re));
        re.reType = RT_SHOCKWAVE;
        re.frame = 2;
        VectorCopy(v->mins, re.origin);
        VectorCopy(v->maxs, re.oldorigin);
        re.shaderTexCoord[0] = haze ? 1.0f : 0.0f;
        re.shaderTexCoord[1] = smoke;
        re.shaderRGBA[0] = 255;
        re.shaderRGBA[1] = 92;
        re.shaderRGBA[2] = 24;
        re.shaderRGBA[3] = 255;
        re.radius = 40.0f;
        trap_R_AddRefEntityToScene(&re);
    }
}

/*
=============================================================================
Trigger zones from the entity lump: jump pads, teleporters, hurt
=============================================================================
*/

#define AMB_MAX_ENTS 2048

typedef struct {
    char classname[32];
    char targetname[64];
    char target[64];
    vec3_t origin;
    int model;      // inline model, -1 if none
    int spawnflags;
} ambEnt_t;

static const ambEnt_t* Amb_FindTarget(const ambEnt_t* ents, int numEnts, const char* name) {
    int i;

    if (!name[0]) {
        return NULL;
    }
    for (i = 0; i < numEnts; i++) {
        if (!Q_stricmp(ents[i].targetname, name)) {
            return &ents[i];
        }
    }
    return NULL;
}

static ambHot_t* Amb_AddBox(int type, const vec3_t mins, const vec3_t maxs) {
    ambHot_t* b;

    if (numBoxes >= AMB_MAX_BOXES) {
        return NULL;
    }
    b = &boxes[numBoxes++];
    memset(b, 0, sizeof(*b));
    b->type = type;
    b->hook = -1;
    VectorCopy(mins, b->mins);
    VectorCopy(maxs, b->maxs);
    VectorAdd(mins, maxs, b->center);
    VectorScale(b->center, 0.5f, b->center);
    VectorSet(b->normal, 0, 0, 1);
    b->area = (maxs[0] - mins[0]) * (maxs[1] - mins[1]);
    return b;
}

// The launch velocity of a jump pad, as the game works it out (AimAtTarget).
static qboolean Amb_PushVelocity(const vec3_t from, const vec3_t to, vec3_t vel) {
    float height = to[2] - from[2], time, dist;

    if (height <= 0) {
        return qfalse;
    }
    time = sqrt(height / (0.5f * AMB_PUSH_GRAVITY));
    VectorSubtract(to, from, vel);
    vel[2] = 0;
    dist = VectorNormalize(vel);
    VectorScale(vel, dist / time, vel);
    vel[2] = time * AMB_PUSH_GRAVITY;
    return qtrue;
}

#define AMB_MAX_FOGS 64
#define AMB_DARK_LIGHT 64.0f // a hurt zone whose top is darker than this is a dark pit
static int numFoggedHurt, numDarkHurt, numTorchHurt;

// How lit the top of a hurt zone is, where its flies buzz: the mean of a
// few light grid samples (the brightest channel of the ambient light plus
// 0.6 of the directed light; a lit room is a few hundred).
static float Amb_ZoneLight(const vec3_t mins, const vec3_t maxs) {
    static const float spots[5][2] = {{0.5f, 0.5f}, {0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}};
    float sum = 0;
    int k, n = 0;

    for (k = 0; k < 5; k++) {
        vec3_t p, amb, dirLight, dir;
        p[0] = mins[0] + spots[k][0] * (maxs[0] - mins[0]);
        p[1] = mins[1] + spots[k][1] * (maxs[1] - mins[1]);
        p[2] = maxs[2] + 16.0f;
        if (trap_CM_PointContents(p, 0) & CONTENTS_SOLID) {
            continue;
        }
        if (!trap_R_LightForPoint(p, amb, dirLight, dir)) {
            return 255.0f; // no light grid: assume it is lit
        }
        sum += MAX(amb[0] + 0.6f * dirLight[0], MAX(amb[1] + 0.6f * dirLight[1], amb[2] + 0.6f * dirLight[2]));
        n++;
    }
    return n ? sum / n : 255.0f;
}

// The bounds of the map's fog volumes: the axial sides of each fog brush.
static int Amb_LoadFogBounds(fileHandle_t f, int fileLen, const dheader_t* header, vec3_t mins[], vec3_t maxs[]) {
    dfog_t* fogs;
    dbrush_t* brushes;
    dbrushside_t* sides;
    dplane_t* planes;
    int numFogs, numBrushes, numSides, numPlanes, i, j, n = 0;

    fogs = Amb_ReadLump(f, fileLen, &header->lumps[LUMP_FOGS], sizeof(dfog_t), &numFogs);
    if (!fogs) {
        return 0;
    }
    brushes = Amb_ReadLump(f, fileLen, &header->lumps[LUMP_BRUSHES], sizeof(dbrush_t), &numBrushes);
    sides = Amb_ReadLump(f, fileLen, &header->lumps[LUMP_BRUSHSIDES], sizeof(dbrushside_t), &numSides);
    planes = Amb_ReadLump(f, fileLen, &header->lumps[LUMP_PLANES], sizeof(dplane_t), &numPlanes);
    for (i = 0; brushes && sides && planes && i < numFogs && n < AMB_MAX_FOGS; i++) {
        const dbrush_t* b;
        int axes = 0;
        if (fogs[i].brushNum < 0 || fogs[i].brushNum >= numBrushes) {
            continue;
        }
        b = &brushes[fogs[i].brushNum];
        VectorSet(mins[n], -MAX_WORLD_COORD, -MAX_WORLD_COORD, -MAX_WORLD_COORD);
        VectorSet(maxs[n], MAX_WORLD_COORD, MAX_WORLD_COORD, MAX_WORLD_COORD);
        for (j = 0; j < b->numSides; j++) {
            int sn = b->firstSide + j, k;
            const dplane_t* pl;
            if (sn < 0 || sn >= numSides || sides[sn].planeNum < 0 || sides[sn].planeNum >= numPlanes) {
                continue;
            }
            pl = &planes[sides[sn].planeNum];
            for (k = 0; k < 3; k++) {
                if (pl->normal[k] > 0.999f) {
                    maxs[n][k] = pl->dist;
                    axes |= 1 << (k * 2);
                } else if (pl->normal[k] < -0.999f) {
                    mins[n][k] = -pl->dist;
                    axes |= 2 << (k * 2);
                }
            }
        }
        if (axes == 63) {
            n++;
        }
    }
    CG_FreeMem(fogs);
    if (brushes) CG_FreeMem(brushes);
    if (sides) CG_FreeMem(sides);
    if (planes) CG_FreeMem(planes);
    return n;
}

static void Amb_LoadBoxes(fileHandle_t f, int fileLen, const dheader_t* header) {
    char* text = NULL;
    dmodel_t* models = NULL;
    ambEnt_t* ents = NULL;
    int numModels, numEnts = 0, i, n, numFogs;
    const char* p;
    vec3_t fogMins[AMB_MAX_FOGS], fogMaxs[AMB_MAX_FOGS];
    int hurtFogHook = Amb_FindHook("ambient/hurt/fog");
    int hurtDarkHook = Amb_FindHook("ambient/hurt/dark");

    numFoggedHurt = numDarkHurt = numTorchHurt = 0;
    numFogs = Amb_LoadFogBounds(f, fileLen, header, fogMins, fogMaxs);

    models = Amb_ReadLump(f, fileLen, &header->lumps[LUMP_MODELS], sizeof(dmodel_t), &numModels);
    n = header->lumps[LUMP_ENTITIES].filelen;
    if (!models || n <= 0 || header->lumps[LUMP_ENTITIES].fileofs < 0 || header->lumps[LUMP_ENTITIES].fileofs + n > fileLen) {
        goto done;
    }
    text = CG_MallocMem(n + 1);
    ents = CG_MallocMem(sizeof(ambEnt_t) * AMB_MAX_ENTS);
    if (!text || !ents) {
        goto done;
    }
    trap_FS_Seek(f, header->lumps[LUMP_ENTITIES].fileofs, FS_SEEK_SET);
    trap_FS_Read(text, n, f);
    text[n] = '\0';

    // Only what is needed to find the triggers and their targets.
    p = text;
    while (numEnts < AMB_MAX_ENTS) {
        char* tok = COM_Parse((char**)&p);
        ambEnt_t* e;
        if (!p || tok[0] != '{') {
            break;
        }
        e = &ents[numEnts];
        memset(e, 0, sizeof(*e));
        e->model = -1;
        while (1) {
            char key[64];
            tok = COM_Parse((char**)&p);
            if (!p || !tok[0] || tok[0] == '}') {
                break;
            }
            Q_strncpyz(key, tok, sizeof(key));
            tok = COM_Parse((char**)&p);
            if (!p) {
                break;
            }
            if (!Q_stricmp(key, "classname")) {
                Q_strncpyz(e->classname, tok, sizeof(e->classname));
            } else if (!Q_stricmp(key, "targetname")) {
                Q_strncpyz(e->targetname, tok, sizeof(e->targetname));
            } else if (!Q_stricmp(key, "target")) {
                Q_strncpyz(e->target, tok, sizeof(e->target));
            } else if (!Q_stricmp(key, "origin")) {
                char buf[64];
                char* v = buf;
                int k;
                Q_strncpyz(buf, tok, sizeof(buf));
                for (k = 0; k < 3; k++) {
                    e->origin[k] = atof(COM_Parse(&v));
                }
            } else if (!Q_stricmp(key, "model") && tok[0] == '*') {
                e->model = atoi(tok + 1);
            } else if (!Q_stricmp(key, "spawnflags")) {
                e->spawnflags = atoi(tok);
            }
        }
        if (!p) {
            break;
        }
        numEnts++;
    }

    for (i = 0; i < numEnts; i++) {
        const ambEnt_t* e = &ents[i];
        const ambEnt_t* t;
        const dmodel_t* m;
        ambHot_t* b;
        vec3_t mins, maxs;

        if (e->model <= 0 || e->model >= numModels) {
            continue;
        }
        m = &models[e->model];
        VectorCopy(m->mins, mins);
        VectorCopy(m->maxs, maxs);
        if (maxs[0] - mins[0] < 1 || maxs[1] - mins[1] < 1 || maxs[2] - mins[2] < 1) {
            continue;
        }

        if (!Q_stricmp(e->classname, "trigger_push")) {
            vec3_t c, vel;
            t = Amb_FindTarget(ents, numEnts, e->target);
            VectorAdd(mins, maxs, c);
            VectorScale(c, 0.5f, c);
            if (!t || !Amb_PushVelocity(c, t->origin, vel)) {
                continue;
            }
            b = Amb_AddBox(AMB_HOT_PUSH, mins, maxs);
            if (b) {
                VectorCopy(vel, b->vel);
                VectorCopy(t->origin, b->end);
                VectorNormalize2(vel, b->normal);
            }
        } else if (!Q_stricmp(e->classname, "trigger_teleport")) {
            if (e->spawnflags & 1) {
                continue; // spectators only
            }
            t = Amb_FindTarget(ents, numEnts, e->target);
            b = Amb_AddBox(AMB_HOT_TELE, mins, maxs);
            if (b && t) {
                VectorCopy(t->origin, b->end);
            }
            if (t) {
                // Where players come out: about a player's size. Several
                // teleporters may share one exit.
                int k;
                for (k = 0; k < numBoxes; k++) {
                    if (boxes[k].type == AMB_HOT_TELEEXIT && VectorCompare(boxes[k].end, t->origin)) {
                        break;
                    }
                }
                if (k == numBoxes) {
                    vec3_t emins = {-24, -24, -24}, emaxs = {24, 24, 48};
                    VectorAdd(emins, t->origin, emins);
                    VectorAdd(emaxs, t->origin, emaxs);
                    b = Amb_AddBox(AMB_HOT_TELEEXIT, emins, emaxs);
                    if (b) {
                        VectorCopy(t->origin, b->end);
                    }
                }
            }
        } else if (!Q_stricmp(e->classname, "trigger_hurt")) {
            vec3_t top;
            if (e->spawnflags & 1) {
                continue; // starts off
            }
            // Over lava or slime the liquid has its own particles.
            VectorSet(top, (mins[0] + maxs[0]) * 0.5f, (mins[1] + maxs[1]) * 0.5f, maxs[2] - 4);
            if (trap_CM_PointContents(top, 0) & (CONTENTS_LAVA | CONTENTS_SLIME)) {
                continue;
            }
            b = Amb_AddBox(AMB_HOT_HURT, mins, maxs);
            // In thick fog dark flies are lost: is the top of the zone, where
            // they fly, inside a fog volume? And in a dark pit they are just
            // as lost: there they need something that catches the eye.
            if (b) {
                int k;
                for (k = 0; k < numFogs; k++) {
                    if (fogMins[k][0] < maxs[0] && fogMaxs[k][0] > mins[0] && fogMins[k][1] < maxs[1] &&
                        fogMaxs[k][1] > mins[1] && fogMins[k][2] < maxs[2] + 64.0f && fogMaxs[k][2] > maxs[2] - 16.0f) {
                        if (!b->fogged || fogMaxs[k][2] > b->fogTop) {
                            b->fogTop = fogMaxs[k][2];
                        }
                        b->fogged = qtrue;
                    }
                }
                b->light = Amb_ZoneLight(mins, maxs);
                if (b->fogged) {
                    numFoggedHurt++;
                    if (hurtFogHook >= 0) {
                        b->hook = hurtFogHook;
                    }
                } else if (b->light < AMB_DARK_LIGHT) {
                    numDarkHurt++;
                    if (hurtDarkHook >= 0) {
                        b->hook = hurtDarkHook;
                    }
                }
            }
        }
    }

done:
    if (text) CG_FreeMem(text);
    if (models) CG_FreeMem(models);
    if (ents) CG_FreeMem(ents);
}

static int Amb_ColumnKey(int cx, int cy) {
    return (cx & 0xffff) | ((cy & 0xffff) << 16);
}

static ambColumn_t* Amb_FindColumn(int key, qboolean add) {
    unsigned int slot = ((unsigned int)key * 2654435761u) & (AMB_HOT_COLUMNS - 1);

    for (;;) {
        ambColumn_t* c = &hotColumns[slot];
        if (!c->count) {
            if (!add) {
                return NULL;
            }
            c->key = key;
            return c;
        }
        if (c->key == key) {
            return c;
        }
        slot = (slot + 1) & (AMB_HOT_COLUMNS - 1);
    }
}

static int Amb_HotColumn(float x) {
    return (int)floor(x * (1.0f / AMB_HOT_COLUMN));
}

// Sorts the hot triangles into their columns (see Amb_ScanNearHot).
static void Amb_BuildHotColumns(void) {
    int i, n = 0;

    if (!hotColumns) {
        hotColumns = CG_MallocMem(sizeof(ambColumn_t) * AMB_HOT_COLUMNS);
        hotColumnTris = CG_MallocMem(sizeof(int) * AMB_MAX_HOT);
        if (!hotColumns || !hotColumnTris) {
            if (hotColumns) CG_FreeMem(hotColumns);
            if (hotColumnTris) CG_FreeMem(hotColumnTris);
            hotColumns = NULL;
            hotColumnTris = NULL;
            return;
        }
    }
    memset(hotColumns, 0, sizeof(ambColumn_t) * AMB_HOT_COLUMNS);
    // Count the triangles of each column, give each column its run of the
    // list, then fill the runs in the order of the triangles.
    for (i = 0; i < numHot; i++) {
        Amb_FindColumn(Amb_ColumnKey(Amb_HotColumn(hot[i].center[0]), Amb_HotColumn(hot[i].center[1])), qtrue)->count++;
    }
    for (i = 0; i < AMB_HOT_COLUMNS; i++) {
        if (hotColumns[i].count) {
            hotColumns[i].first = n;
            n += hotColumns[i].count;
        }
    }
    for (i = 0; i < numHot; i++) {
        ambColumn_t* c = Amb_FindColumn(Amb_ColumnKey(Amb_HotColumn(hot[i].center[0]), Amb_HotColumn(hot[i].center[1])), qfalse);
        hotColumnTris[c->first + c->filled++] = i;
    }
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
    int count[AMB_NUM_KINDS];
    qboolean any = qfalse;

    numHot = 0;
    if (hotColumns) {
        memset(hotColumns, 0, sizeof(ambColumn_t) * AMB_HOT_COLUMNS);
    }
    numBoxes = 0;
    numHeatVols = 0;
    numFoggedHurt = numDarkHurt = numTorchHurt = 0;
    numNearHot = 0;
    nearRate = 0;
    mapHasWater = mapHasSky = mapSkyIsSpace = mapSkyIsHell = qfalse;
    memset(count, 0, sizeof(count));
    memset(skyCache, 0, sizeof(skyCache));
    memset(occlCache, 0, sizeof(occlCache));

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
        if (shaders[i].contentFlags & CONTENTS_WATER) {
            mapHasWater = qtrue;
        }
        if (shaders[i].surfaceFlags & SURF_SKY) {
            char sky[MAX_QPATH];
            Q_strncpyz(sky, shaders[i].shader, sizeof(sky));
            Q_strlwr(sky);
            // Leaves and smoke make no sense under the stars of a space map.
            if (strstr(sky, "space") || strstr(sky, "star") || strstr(sky, "nebula") || strstr(sky, "galax") ||
                strstr(sky, "cosmic") || strstr(sky, "void")) {
                mapSkyIsSpace = qtrue;
            } else {
                mapHasSky = qtrue;
                // Ash and embers fall from a burning sky, not leaves.
                if (strstr(sky, "hell") || strstr(sky, "fire") || strstr(sky, "inferno") || strstr(sky, "lava") ||
                    strstr(sky, "magma") || strstr(sky, "volcan") || strstr(sky, "brimstone")) {
                    mapSkyIsHell = qtrue;
                }
            }
        }
    }
    Amb_LoadBoxes(f, len, &header);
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
        count[hot[i].type]++;
    }
    Amb_BuildHotColumns();
    Amb_BuildHeatVolumes();

    // A small trigger_hurt around a flame is a torch that burns (ra3map1),
    // not a pit: no flies on it, the flame has its sparks.
    for (i = 0, j = 0; i < numBoxes; i++) {
        const ambHot_t* b = &boxes[i];
        int k;
        if (b->type == AMB_HOT_HURT && b->maxs[0] - b->mins[0] <= 128.0f && b->maxs[1] - b->mins[1] <= 128.0f) {
            for (k = 0; k < numHot; k++) {
                const float* c = hot[k].center;
                if (hot[k].type == AMB_HOT_FIRE && c[0] > b->mins[0] - 16.0f && c[0] < b->maxs[0] + 16.0f &&
                    c[1] > b->mins[1] - 16.0f && c[1] < b->maxs[1] + 16.0f && c[2] > b->mins[2] - 16.0f &&
                    c[2] < b->maxs[2] + 64.0f) {
                    break;
                }
            }
            if (k < numHot) {
                numTorchHurt++;
                numFoggedHurt -= b->fogged;
                numDarkHurt -= !b->fogged && b->light < AMB_DARK_LIGHT;
                continue;
            }
        }
        boxes[j++] = *b;
    }
    numBoxes = j;

done:
    for (i = 0; i < numBoxes; i++) {
        count[boxes[i].type]++;
    }
    CG_Printf("Ambient particles: %i lava, %i flame, %i water, %i slime triangles (%i boxes of hot air); %i jump pads, %i teleporters (%i exits), "
              "%i hurt zones (%i in fog, %i dark; %i on torches left out);%s%s\n",
              count[AMB_HOT_LAVA], count[AMB_HOT_FIRE], count[AMB_HOT_WATER], count[AMB_HOT_SLIME], numHeatVols, count[AMB_HOT_PUSH],
              count[AMB_HOT_TELE], count[AMB_HOT_TELEEXIT], count[AMB_HOT_HURT], numFoggedHurt, numDarkHurt, numTorchHurt, mapHasWater ? " water" : "",
              mapHasSky ? (mapSkyIsHell ? " hell sky" : " sky") : mapSkyIsSpace ? " space sky" : "");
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
        if (!Amb_RunHook(hookDust, p, up, now, m, NULL)) {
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

// The 64 unit cell of a point, as a 30 bit key and a slot of a 8192 entry
// cache (Amb_SkyAbove, Amb_Occlusion).
static unsigned int Amb_CellSlot(const vec3_t p, unsigned int* key) {
    int cx = (int)floor(p[0] * (1.0f / 64.0f)), cy = (int)floor(p[1] * (1.0f / 64.0f)), cz = (int)floor(p[2] * (1.0f / 64.0f));

    *key = ((unsigned int)cx & 0x3ff) | (((unsigned int)cy & 0x3ff) << 10) | (((unsigned int)cz & 0x3ff) << 20);
    return (*key * 2654435761u) >> 19; // 13 bits
}

// Does a point see the dominant light, which comes from dir? Sky means
// sunlight, which is what draws shafts through windows. A light inside the
// map that the trace runs into (a lamp, a ceiling) only counts in part.
// The answer of the first point of a 64 unit cell stands for the whole cell.
// *solid: the point is inside a wall.
static float Amb_Occlusion(const vec3_t p, const vec3_t dir, qboolean* solid) {
    static const float levels[3] = {1.0f, 0.45f, 0.25f};
    unsigned int key, slot = Amb_CellSlot(p, &key);
    vec3_t end;
    trace_t tr;
    int level;

    if ((occlCache[slot] & 0x3fffffffu) == key && (occlCache[slot] & 0x80000000u)) {
        *solid = (trap_CM_PointContents(p, 0) & CONTENTS_SOLID) != 0;
        return levels[occlLevel[slot]];
    }
    VectorMA(p, 1024.0f, dir, end);
    trap_CM_BoxTrace(&tr, p, end, NULL, NULL, 0, CONTENTS_SOLID);
    if (tr.fraction >= 1.0f || (tr.surfaceFlags & SURF_SKY)) {
        level = 0;
    } else if (tr.fraction * 1024.0f > 160.0f) {
        level = 1;
    } else {
        level = 2;
    }
    *solid = tr.startsolid;
    // From inside a wall the trace tells nothing about the rest of the cell.
    if (!tr.startsolid) {
        occlCache[slot] = key | 0x80000000u;
        occlLevel[slot] = (byte)level;
    }
    return levels[level];
}

static void Amb_SampleLight(ambMote_t* m) {
    vec3_t amb, dir, dirLight, end;
    float a, d, occl, sum;
    qboolean solid;

    // The trace is the costly part: motes behind the camera wait longer.
    VectorSubtract(m->org, cg.refdef.vieworg, end);
    if (DotProduct(end, cg.refdef.viewaxis[0]) > -32.0f) {
        m->nextLight = cg.time + 300 + (int)(Amb_Rand() * 200);
    } else {
        m->nextLight = cg.time + 900 + (int)(Amb_Rand() * 600);
    }

    statLightSamples++;
    if (!trap_R_LightForPoint(m->org, amb, dirLight, dir)) {
        // No light grid: a faint, even glow.
        VectorSet(amb, 60, 60, 60);
        VectorClear(dirLight);
        VectorSet(dir, 0, 0, 1);
    }

    // Does the mote see the dominant light?
    occl = Amb_Occlusion(m->org, dir, &solid);
    if (solid) {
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

static qboolean Amb_FamilyOn(int kind) {
    return famCvars[kindFamily[kind]].integer != 0;
}

static qboolean Amb_HookLive(int hook) {
    return hook >= 0 && !hooks[hook].broken && !hooks[hook].empty;
}

static void Amb_AddNear(const ambHot_t* h, int hook, int place, float w, float* total, const vec2_t mins, const vec2_t maxs) {
    ambNear_t* n;

    if (numNearHot >= AMB_MAX_NEAR || !Amb_HookLive(hook)) {
        return;
    }
    w *= Amb_HookRate(hook);
    if (w <= 0) {
        return;
    }
    *total += w;
    n = &nearSrc[numNearHot++];
    n->h = h;
    n->hook = hook;
    n->place = place;
    n->weight = *total;
    if (mins) {
        n->mins[0] = mins[0];
        n->mins[1] = mins[1];
        n->maxs[0] = maxs[0];
        n->maxs[1] = maxs[1];
    }
}

// The hooks of a source: its shader's own, or those of its type.
static void Amb_AddSourceHooks(const ambHot_t* h, float area, float* total, const vec2_t mins, const vec2_t maxs) {
    int k;

    if (h->hook >= 0) {
        // Born where its type's are (hurt/fog at the top of the zone).
        int place = AMB_PLACE_SURFACE;
        for (k = 0; k < (int)AMB_NUM_SPECS; k++) {
            if (hookSpecs[k].kind == h->type) {
                place = hookSpecs[k].place;
                break;
            }
        }
        Amb_AddNear(h, h->hook, place, area, total, mins, maxs);
        return;
    }
    for (k = 0; k < (int)AMB_NUM_SPECS; k++) {
        if (hookSpecs[k].kind == h->type) {
            Amb_AddNear(h, specHook[k], hookSpecs[k].place, area, total, mins, maxs);
        }
    }
}

// A hot triangle, if it is near enough to the camera and seen from it.
static void Amb_ScanHotTri(const ambHot_t* h, float* total) {
    vec3_t p;
    float w;

    if (!Amb_FamilyOn(h->type)) {
        return;
    }
    if (DistanceSquared(h->center, cg.refdef.vieworg) > AMB_EMBER_RANGE * AMB_EMBER_RANGE) {
        return;
    }
    VectorMA(h->center, 8.0f, h->normal, p);
    if (!trap_R_inPVS(cg.refdef.vieworg, p)) {
        return;
    }
    // Flames are small quads: big ones (whole walls) count as one torch.
    w = h->type == AMB_HOT_FIRE ? MIN(h->area, AMB_RATE_AREA) : h->area;
    Amb_AddSourceHooks(h, w, total, NULL, NULL);
}

static void Amb_ScanNearHot(void) {
    int i;
    float total = 0;
    vec3_t p;
    double t0 = cg_ambientParticleDebug.integer ? Amb_Microseconds() : 0;

    numNearHot = 0;
    nearRate = 0;
    nextNearScan = cg.time + 400;
    VectorCopy(cg.refdef.vieworg, nearScanOrg);
    if (!nearSrc) {
        nearSrc = CG_MallocMem(sizeof(ambNear_t) * AMB_MAX_NEAR);
        if (!nearSrc) {
            return;
        }
    }

    if (hotColumns) {
        // The columns that reach into range mark their triangles, which are
        // then taken in their own order, the order the weights add up in.
        const float* v = cg.refdef.vieworg;
        const float r = AMB_EMBER_RANGE;
        int x0 = Amb_HotColumn(v[0] - r), x1 = Amb_HotColumn(v[0] + r);
        int y0 = Amb_HotColumn(v[1] - r), y1 = Amb_HotColumn(v[1] + r);
        int cx, cy, k, b;

        for (cy = y0; cy <= y1; cy++) {
            float dy = MAX(0.0f, MAX(cy * AMB_HOT_COLUMN - v[1], v[1] - (cy + 1) * AMB_HOT_COLUMN));
            for (cx = x0; cx <= x1; cx++) {
                float dx = MAX(0.0f, MAX(cx * AMB_HOT_COLUMN - v[0], v[0] - (cx + 1) * AMB_HOT_COLUMN));
                const ambColumn_t* c;
                if (dx * dx + dy * dy > r * r) {
                    continue;
                }
                c = Amb_FindColumn(Amb_ColumnKey(cx, cy), qfalse);
                if (!c) {
                    continue;
                }
                for (k = 0; k < c->count; k++) {
                    int t = hotColumnTris[c->first + k];
                    hotMark[t >> 5] |= 1u << (t & 31);
                }
            }
        }
        for (k = 0; k < (numHot + 31) >> 5; k++) {
            unsigned int bits = hotMark[k];
            hotMark[k] = 0;
            for (b = 0; bits; b++, bits >>= 1) {
                if (bits & 1) {
                    Amb_ScanHotTri(&hot[(k << 5) + b], &total);
                }
            }
        }
    } else {
        for (i = 0; i < numHot; i++) {
            Amb_ScanHotTri(&hot[i], &total);
        }
    }

    for (i = 0; i < numBoxes; i++) {
        const ambHot_t* b = &boxes[i];
        float range = b->type == AMB_HOT_HURT ? AMB_HURT_RANGE : AMB_EMBER_RANGE;
        vec2_t mins, maxs;
        float w;
        int j;

        if (!Amb_FamilyOn(b->type)) {
            continue;
        }
        // Only the part of the box near the camera, which matters for
        // pits as wide as the map.
        for (j = 0; j < 2; j++) {
            mins[j] = MAX(b->mins[j], cg.refdef.vieworg[j] - range);
            maxs[j] = MIN(b->maxs[j], cg.refdef.vieworg[j] + range);
        }
        if (mins[0] >= maxs[0] || mins[1] >= maxs[1]) {
            continue;
        }
        p[0] = (mins[0] + maxs[0]) * 0.5f;
        p[1] = (mins[1] + maxs[1]) * 0.5f;
        p[2] = b->type == AMB_HOT_HURT ? b->maxs[2] - 8.0f : b->center[2];
        if (fabs(p[2] - cg.refdef.vieworg[2]) > AMB_EMBER_RANGE || !trap_R_inPVS(cg.refdef.vieworg, p)) {
            continue;
        }
        // Pads and teleporters emit per trigger, hurt zones per area from
        // 64x64 (spikes) up to 256x256: a pit as wide as the map is not a
        // cloud of flies.
        w = b->type == AMB_HOT_HURT ? Com_Clamp(AMB_RATE_AREA, 16.0f * AMB_RATE_AREA, (maxs[0] - mins[0]) * (maxs[1] - mins[1]))
                                    : AMB_RATE_AREA;
        Amb_AddSourceHooks(b, w, &total, mins, maxs);
    }

    nearRate = total / AMB_RATE_AREA * cg_ambientParticleDensity.value;
    // More density raises the cap too, or it would do nothing over a big
    // lava pit.
    if (nearRate > AMB_EMBER_MAX_RATE * MAX(cg_ambientParticleDensity.value, 1.0f)) {
        nearRate = AMB_EMBER_MAX_RATE * MAX(cg_ambientParticleDensity.value, 1.0f);
    }
    if (cg_ambientParticleDebug.integer) {
        double us = Amb_Microseconds() - t0;
        statScans++;
        statScanUs = MAX(statScanUs, us);
    }
}

// Births a particle of a hook at p: a copy of a recent result of its script
// when there are enough of them, else a script run.
static void Amb_Birth(int hook, const vec3_t p, const vec3_t dir, float now, const ambHot_t* src) {
    ambHook_t* hk = &hooks[hook];

    if (hk->numVariants >= AMB_HOOK_VARIANTS && (hk->births++ % AMB_SCRIPT_SHARE) != 0) {
        int v = (int)(Amb_Rand() * hk->numVariants) % hk->numVariants;
        // A trigger's particles fly its own way: only its own results do.
        if (!src || hk->variantSrc[v] == src) {
            fxParticleDef_t def = hk->variants[v];
            hk->spawned++;
            VectorAdd(def.origin, p, def.origin);
            Amb_AddParticle(&def, now, qtrue, src ? src->center : p, hook);
            return;
        }
    }
    Amb_RunHook(hook, p, dir, now, NULL, src);
}

static qboolean Amb_SkyAbove(const vec3_t p) {
    unsigned int key, slot = Amb_CellSlot(p, &key);
    vec3_t start, end;
    trace_t tr;
    qboolean sky;

    if ((skyCache[slot] & 0x3fffffffu) == key && (skyCache[slot] & 0x80000000u)) {
        return (skyCache[slot] & 0x40000000u) != 0;
    }
    // From the point itself (the middle of the cell may be in the ground);
    // the answer then stands for the whole cell.
    VectorCopy(p, start);
    VectorSet(end, start[0], start[1], start[2] + 8192.0f);
    trap_CM_BoxTrace(&tr, start, end, NULL, NULL, 0, CONTENTS_SOLID);
    sky = !tr.startsolid && tr.fraction < 1.0f && (tr.surfaceFlags & SURF_SKY);
    skyCache[slot] = key | 0x80000000u | (sky ? 0x40000000u : 0);
    return sky;
}

// Picks a spot for a source's particle; qfalse when there is none.
static qboolean Amb_PlaceInSource(const ambNear_t* n, vec3_t p, vec3_t dir) {
    const ambHot_t* h = n->h;
    int c;

    if (h->type >= AMB_HOT_PUSH) {
        // A trigger box.
        float zlo = h->mins[2], zhi = h->maxs[2];
        p[0] = n->mins[0] + Amb_Rand() * (n->maxs[0] - n->mins[0]);
        p[1] = n->mins[1] + Amb_Rand() * (n->maxs[1] - n->mins[1]);
        if (n->place == AMB_PLACE_BOTTOM) {
            zhi = MIN(zhi, zlo + 20.0f);
            zlo += 2.0f;
        } else if (n->place == AMB_PLACE_TOP) {
            // Just above the deadly part, where it can be seen.
            zlo = zhi - 16.0f;
            zhi += 64.0f;
            if (h->fogged) {
                // In fog only what is near the camera can be seen: up
                // through the fog, and most of them around the camera.
                const float* eye = cg.refdef.vieworg;
                zhi = MAX(zhi, MIN(h->fogTop, h->maxs[2] + 384.0f));
                if (Amb_Rand() < 0.75f) {
                    p[0] = Com_Clamp(n->mins[0], n->maxs[0], eye[0] + Amb_CRand() * 200.0f);
                    p[1] = Com_Clamp(n->mins[1], n->maxs[1], eye[1] + Amb_CRand() * 200.0f);
                    if (eye[2] > zlo - 64.0f && eye[2] < zhi + 128.0f) {
                        float z = eye[2] + Amb_CRand() * 120.0f;
                        zlo = zhi = Com_Clamp(zlo, zhi, z);
                    }
                }
            }
        }
        p[2] = zlo + Amb_Rand() * (zhi - zlo);
        VectorCopy(h->normal, dir);
        c = trap_CM_PointContents(p, 0);
        if (c & CONTENTS_SOLID) {
            // A pad's trigger often reaches into the pad itself.
            p[2] += 12.0f;
            c = trap_CM_PointContents(p, 0);
        }
        return !(c & (CONTENTS_SOLID | CONTENTS_LAVA | CONTENTS_SLIME));
    } else {
        float u = Amb_Rand(), v = Amb_Rand();
        if (u + v > 1.0f) {
            u = 1.0f - u;
            v = 1.0f - v;
        }
        VectorMA(h->v0, u, h->e1, p);
        VectorMA(p, v, h->e2, p);
        VectorCopy(h->normal, dir);
        if (h->type != AMB_HOT_FIRE) {
            VectorMA(p, 3.0f, h->normal, p);
        }
        c = trap_CM_PointContents(p, 0);
        if (h->type == AMB_HOT_LAVA && (c & CONTENTS_LAVA)) {
            p[2] += 8.0f;
            c = trap_CM_PointContents(p, 0) & ~CONTENTS_WATER;
        } else if (h->type == AMB_HOT_WATER || h->type == AMB_HOT_SLIME) {
            // Water surfaces sit a little above or below their brush.
            if (c & (CONTENTS_WATER | CONTENTS_SLIME)) {
                p[2] += 6.0f;
                c = trap_CM_PointContents(p, 0);
            }
        }
        if (c & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) {
            return qfalse;
        }
        if (n->place == AMB_PLACE_CEILING) {
            // Drips fall from whatever is above the water, if it is a roof
            // close enough and not the sky.
            vec3_t end;
            trace_t tr;
            VectorSet(end, p[0], p[1], p[2] + 640.0f);
            trap_CM_BoxTrace(&tr, p, end, NULL, NULL, 0, CONTENTS_SOLID);
            if (tr.startsolid || tr.fraction >= 1.0f || (tr.surfaceFlags & (SURF_SKY | SURF_NODRAW)) || tr.fraction * 640.0f < 40.0f) {
                return qfalse;
            }
            VectorCopy(tr.endpos, p);
            p[2] -= 2.0f;
            VectorSet(dir, 0, 0, -1);
        }
        return qtrue;
    }
}

static void Amb_SpawnEmber(float now) {
    int lo, hi;
    float r;
    const ambNear_t* n;
    vec3_t p, dir;

    if (!numNearHot || numParts >= AMB_MAX_PARTICLES) {
        return;
    }

    r = Amb_Rand() * nearSrc[numNearHot - 1].weight;
    lo = 0;
    hi = numNearHot - 1;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (nearSrc[mid].weight < r) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    n = &nearSrc[lo];
    if (!Amb_PlaceInSource(n, p, dir)) {
        return;
    }
    Amb_Birth(n->hook, p, dir, now, n->h->type >= AMB_HOT_PUSH ? n->h : NULL);
}

static int Amb_FamCount(void) {
    int i, n = 0;

    for (i = 0; i < AMB_NUM_FAMS; i++) {
        trap_Cvar_Update(&famCvars[i]);
        n += famCvars[i].modificationCount;
    }
    return n;
}

static void Amb_EmitEmbers(float now, float dt) {
    int n, rescan, fc;

    if (dt <= 0 || (!numHot && !numBoxes)) {
        return;
    }
    fc = Amb_FamCount();
    rescan = rateChanged || fc != famCvarCount || cg.time >= nextNearScan || Distance(nearScanOrg, cg.refdef.vieworg) > 192.0f;
    rateChanged = qfalse;
    famCvarCount = fc;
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
Fish: schools in the water around the camera
=============================================================================
*/

static float fishLife = 40.0f; // of the last school, to fill the water at a reset

static qboolean Amb_InWater(const vec3_t p) {
    int c = trap_CM_PointContents(p, 0);
    return (c & CONTENTS_WATER) && !(c & (CONTENTS_SOLID | CONTENTS_LAVA | CONTENTS_SLIME));
}

// The same for a fish, counted for cg_ambientParticleDebug.
static qboolean Amb_FishWater(const vec3_t p) {
    statFishProbes++;
    return Amb_InWater(p);
}

static void Amb_KillFish(int i) {
    schools[fish[i].school].count--;
    fish[i] = fish[--numFish];
}

static void Amb_ClearFish(void) {
    numFish = 0;
    memset(schools, 0, sizeof(schools));
}

// A new spot for a school to swim to, in the water it can reach in a line;
// away from `from` when it is set.
static void Amb_SchoolTarget(ambSchool_t* sc, float now, const float* from) {
    vec3_t away;
    int k;

    sc->nextTarget = now + 3.0f + Amb_Rand() * 5.0f;
    if (from) {
        VectorSubtract(sc->center, from, away);
        away[2] *= 0.3f;
        VectorNormalize(away);
    }
    for (k = 0; k < 6; k++) {
        vec3_t q;
        trace_t tr;
        if (from) {
            // Straight away first, then more and more to the side.
            float spread = 0.25f + 0.25f * k;
            q[0] = sc->center[0] + (away[0] + Amb_CRand() * spread) * 200.0f;
            q[1] = sc->center[1] + (away[1] + Amb_CRand() * spread) * 200.0f;
            q[2] = sc->center[2] + Amb_CRand() * 30.0f;
        } else {
            q[0] = sc->center[0] + Amb_CRand() * 160.0f;
            q[1] = sc->center[1] + Amb_CRand() * 160.0f;
            q[2] = sc->center[2] + Amb_CRand() * 40.0f;
        }
        if (!Amb_InWater(q)) {
            continue;
        }
        trap_CM_BoxTrace(&tr, sc->center, q, NULL, NULL, 0, CONTENTS_SOLID);
        if (tr.fraction < 1.0f) {
            continue;
        }
        VectorCopy(q, sc->target);
        return;
    }
}

static void Amb_FishLight(ambFish_t* f) {
    vec3_t amb, dirLight, dir;
    int k;

    f->nextLight = cg.time + 300 + (int)(Amb_Rand() * 300);
    if (!trap_R_LightForPoint(f->org, amb, dirLight, dir)) {
        VectorSet(amb, 96, 96, 96);
        VectorClear(dirLight);
    }
    for (k = 0; k < 3; k++) {
        float l = MIN((amb[k] + 0.6f * dirLight[k]) * (1.0f / 200.0f), 1.0f);
        f->light[k] = f->light[k] < 0 ? l : f->light[k] + (l - f->light[k]) * 0.5f;
    }
}

// Runs the fish hook at p once and lets a school of what it describes loose.
static void Amb_SpawnSchool(int hook, const vec3_t p, float now, qboolean scatter) {
    static const vec3_t up = {0, 0, 1};
    fxParticleDef_t def;
    ambSchool_t* sc;
    int s, n, i, maxFish, shader;
    float speed, birth, yaw;

    maxFish = (int)(AMB_MAX_FISH / 3 * Com_Clamp(0, 3, cg_ambientParticleDensity.value));
    if (numFish >= maxFish) {
        return;
    }
    for (s = 0; s < AMB_MAX_SCHOOLS && schools[s].count > 0; s++) {
    }
    // Not right in front of the camera either: they would pop up in its face.
    if (s == AMB_MAX_SCHOOLS || DistanceSquared(p, cg.refdef.vieworg) < 160.0f * 160.0f) {
        return;
    }
    memset(&def, 0, sizeof(def));
    runCapture = &def;
    Amb_RunHook(hook, p, up, now, NULL, NULL);
    runCapture = NULL;
    if (def.life <= 0 || def.size <= 0) {
        return;
    }
    fishLife = def.life;
    n = (int)Com_Clamp(1, 12, def.school);
    n = MIN(n, maxFish - numFish);
    shader = Amb_ShaderIndex(def.shader);
    speed = VectorLength(def.velocity);
    if (speed < 1.0f) {
        speed = 20.0f;
    }

    sc = &schools[s];
    memset(sc, 0, sizeof(*sc));
    sc->flee = def.flee > 0 ? def.flee : 100.0f;
    VectorCopy(p, sc->center);
    VectorCopy(p, sc->target);
    Amb_SchoolTarget(sc, now, NULL);
    birth = scatter ? now - Amb_Rand() * def.life * 0.6f : now;
    yaw = Amb_Rand() * 2.0f * M_PI;

    for (i = 0; i < n; i++) {
        ambFish_t* f = &fish[numFish];
        vec3_t q;
        int k;
        float y = yaw + Amb_CRand() * 0.3f;

        VectorCopy(p, q);
        for (k = 0; k < 4; k++) {
            vec3_t t;
            t[0] = p[0] + Amb_CRand() * (10.0f + 3.0f * n);
            t[1] = p[1] + Amb_CRand() * (10.0f + 3.0f * n);
            t[2] = p[2] + Amb_CRand() * 6.0f;
            if (Amb_InWater(t)) {
                VectorCopy(t, q);
                break;
            }
        }
        memset(f, 0, sizeof(*f));
        VectorCopy(q, f->org);
        VectorCopy(q, f->lastGood);
        f->speed = speed * (0.9f + 0.2f * Amb_Rand());
        VectorSet(f->vel, cos(y) * f->speed, sin(y) * f->speed, 0);
        f->birth = birth;
        f->life = def.life * (0.85f + 0.3f * Amb_Rand());
        f->ph = Amb_Rand() * 2.0f * M_PI;
        f->beat = Amb_Rand() * AMB_FISH_FRAMES;
        f->size = def.size * (0.8f + 0.4f * Amb_Rand());
        f->fadeIn = def.fadeIn;
        f->fadeOut = def.fadeOut;
        f->minPx = def.minPixels;
        f->minPxDim = def.minPixelsDim;
        f->glow = def.glow;
        f->lit = MIN(def.lit, 1.0f);
        Vector4Copy(def.color, f->color);
        VectorSet(f->light, -1, -1, -1);
        Amb_FishLight(f);
        f->school = s;
        f->shader = (byte)shader;
        f->tick = (byte)(i & 1);
        numFish++;
        sc->count++;
    }
}

// Something exploded at org: the fish around it dash away and their
// schools make off. In the water it also runs ambient/underwater/blast
// there (a burst of bubbles).
static void Amb_FishBlast(const vec3_t org, float radius, float now, qboolean wet, qboolean bubbles) {
    static const vec3_t up = {0, 0, 1};
    int i;

    statBlasts++;
    if (wet && bubbles && Amb_HookLive(blastHook) && Amb_FamilyOn(AMB_VOL_UNDERWATER)) {
        Amb_RunHook(blastHook, org, up, now, NULL, NULL);
    }
    for (i = 0; i < numFish; i++) {
        ambFish_t* f = &fish[i];
        ambSchool_t* sc = &schools[f->school];
        vec3_t d;
        float dist, p;

        VectorSubtract(f->org, org, d);
        dist = VectorNormalize(d);
        if (dist >= radius) {
            continue;
        }
        if (dist < 0.01f) {
            VectorSet(d, Amb_CRand(), Amb_CRand(), 0);
            VectorNormalize(d);
        }
        // Nearer, harder; out of the water the shock is weaker.
        p = (1.0f - dist / radius) * (wet ? 1.0f : 0.5f);
        f->panic = MAX(f->panic, 0.4f + 0.6f * p);
        VectorMA(f->vel, f->speed * (3.0f + 9.0f * p), d, f->vel);
        if (now >= sc->scaredUntil - 2.0f) {
            Amb_SchoolTarget(sc, now, org);
            sc->scaredUntil = now + 3.0f + 2.0f * p;
        }
    }
}

// Explosions and gunfire in this snapshot, each once: missiles that hit
// (the event is on the missile) and bullets (a temporary entity). Only
// rockets, grenades and the BFG explode with bubbles: the lightning gun's
// hits come as missile events too (weapon 0), twenty a second, and those,
// plasma and bullets only startle the fish near them.
static void Amb_FindBlasts(float now) {
    int i;

    if (!cg.snap || cg.snap->serverTime == blastSnapTime) {
        return;
    }
    blastSnapTime = cg.snap->serverTime;
    for (i = 0; i < cg.snap->numEntities; i++) {
        const entityState_t* es = &cg.snap->entities[i];
        int ev, key, c;
        float radius;
        qboolean bubbles = qfalse;
        vec3_t org, below;

        if (es->eType > ET_EVENTS) {
            ev = es->eType - ET_EVENTS;
        } else {
            ev = es->event & ~EV_EVENT_BITS;
        }
        switch (ev) {
        case EV_MISSILE_HIT:
        case EV_MISSILE_MISS:
        case EV_MISSILE_MISS_METAL:
        case EV_MISSILE_MISS_DMGTHROUGH:
            if (es->weapon == WP_ROCKET_LAUNCHER || es->weapon == WP_GRENADE_LAUNCHER || es->weapon == WP_BFG) {
                radius = es->weapon == WP_BFG ? 400.0f : 320.0f;
                bubbles = qtrue;
            } else {
                radius = es->weapon == WP_PLASMAGUN ? 120.0f : 80.0f;
            }
            break;
        case EV_BULLET_HIT_WALL:
            radius = 80.0f;
            break;
        default:
            continue;
        }
        VectorCopy(es->pos.trBase, org);
        // The same event stays in the snapshots for a while: take it once.
        key = (es->eType > ET_EVENTS ? es->eType << 8 : es->event) ^ ((int)org[0] * 73856093) ^ ((int)org[1] * 19349663) ^
              ((int)org[2] * 83492791);
        if (key == 0) {
            key = 1;
        }
        if (blastKey[es->number] == key) {
            continue;
        }
        blastKey[es->number] = key;
        if (!numFish && !Amb_HookLive(blastHook) && cg_ambientParticleDebug.integer != 3) {
            continue;
        }
        // In the water, or right on it.
        c = trap_CM_PointContents(org, 0);
        VectorSet(below, org[0], org[1], org[2] - 24.0f);
        if (cg_ambientParticleDebug.integer == 3) {
            CG_Printf("ambient: event %i (weapon %i) at %.0f %.0f %.0f%s\n", ev, es->weapon, org[0], org[1], org[2],
                      (c & CONTENTS_WATER) ? " in water" : "");
        }
        if (!(c & CONTENTS_WATER) && !Amb_InWater(below)) {
            continue;
        }
        Amb_FishBlast(org, radius, now, (c & CONTENTS_WATER) != 0, bubbles);
    }
}

static void Amb_UpdateFish(float now, float dt) {
    vec3_t threats[12], sumOrg[AMB_MAX_SCHOOLS], sumVel[AMB_MAX_SCHOOLS];
    float threatScale[12];
    int numThreats = 0, i, j, s;
    float maxDist = 2.0f * volRange[AMB_VOL_FISH - AMB_VOL_UNDERWATER][0];
    int schoolFirst[AMB_MAX_SCHOOLS], schoolNext[AMB_MAX_FISH];
    qboolean dead[AMB_MAX_FISH];

    if (!numFish) {
        return;
    }
    if (!Amb_FamilyOn(AMB_VOL_FISH)) {
        Amb_ClearFish();
        return;
    }
    if (dt <= 0) {
        return;
    }

    // What scares them: the camera, the players and missiles through the
    // water, which scare them from twice as far.
    // (VectorCopy is a macro: no ++ inside it.)
    VectorCopy(cg.refdef.vieworg, threats[numThreats]);
    threatScale[numThreats++] = 1.0f;
    if (cg.snap) {
        if (cg.snap->ps.pm_type != PM_SPECTATOR && cg.snap->ps.pm_type != PM_INTERMISSION) {
            VectorCopy(cg.predictedPlayerState.origin, threats[numThreats]);
            threatScale[numThreats++] = 1.0f;
        }
        for (i = 0; i < cg.snap->numEntities && numThreats < (int)ARRAY_LEN(threats); i++) {
            const entityState_t* es = &cg.snap->entities[i];
            const float* o = cg_entities[es->number].lerpOrigin;
            if (es->eType == ET_PLAYER) {
                VectorCopy(o, threats[numThreats]);
                threatScale[numThreats++] = 1.0f;
            } else if (es->eType == ET_MISSILE && DistanceSquared(o, cg.refdef.vieworg) < maxDist * maxDist && Amb_FishWater(o)) {
                VectorCopy(o, threats[numThreats]);
                threatScale[numThreats++] = 2.0f;
            }
        }
    }

    // Where each school is and where it goes.
    memset(sumOrg, 0, sizeof(sumOrg));
    memset(sumVel, 0, sizeof(sumVel));
    for (i = 0; i < numFish; i++) {
        VectorAdd(sumOrg[fish[i].school], fish[i].org, sumOrg[fish[i].school]);
        VectorAdd(sumVel[fish[i].school], fish[i].vel, sumVel[fish[i].school]);
    }
    for (s = 0; s < AMB_MAX_SCHOOLS; s++) {
        ambSchool_t* sc = &schools[s];
        if (sc->count <= 0) {
            continue;
        }
        VectorScale(sumOrg[s], 1.0f / sc->count, sc->center);
        VectorScale(sumVel[s], 1.0f / sc->count, sc->vel);
        if (now >= sc->scaredUntil &&
            (now >= sc->nextTarget || DistanceSquared(sc->center, sc->target) < 24.0f * 24.0f)) {
            Amb_SchoolTarget(sc, now, NULL);
        }
    }

    for (i = 0; i < numFish; i++) {
        const ambFish_t* f = &fish[i];
        if (now - f->birth > f->life || now < f->birth || DistanceSquared(f->org, cg.refdef.vieworg) > maxDist * maxDist) {
            Amb_KillFish(i--);
        }
    }
    // Each school's fish, in the order of the array, so a fish only keeps
    // out of the way of its own school's.
    for (s = 0; s < AMB_MAX_SCHOOLS; s++) {
        schoolFirst[s] = -1;
    }
    for (i = numFish - 1; i >= 0; i--) {
        schoolNext[i] = schoolFirst[fish[i].school];
        schoolFirst[fish[i].school] = i;
        dead[i] = qfalse;
    }

    for (i = 0; i < numFish; i++) {
        ambFish_t* f = &fish[i];
        ambSchool_t* sc = &schools[f->school];
        vec3_t acc, d, q;
        float l, sep, maxSpeed, horiz;

        // Towards the school's goal, with the others, at its own pace.
        VectorSubtract(sc->target, f->org, d);
        VectorNormalize(d);
        VectorScale(d, f->speed, d);
        VectorSubtract(d, f->vel, acc);
        VectorSubtract(sc->center, f->org, d);
        VectorMA(acc, 0.6f, d, acc);
        VectorSubtract(sc->vel, f->vel, d);
        VectorMA(acc, 0.8f, d, acc);

        // Out of each other's way.
        sep = f->size * 3.0f + 4.0f;
        for (j = schoolFirst[f->school]; j >= 0; j = schoolNext[j]) {
            float dd;
            if (j == i) {
                continue;
            }
            VectorSubtract(f->org, fish[j].org, d);
            dd = VectorLengthSquared(d);
            if (dd < sep * sep && dd > 0.0001f) {
                dd = (float)sqrt(dd);
                VectorMA(acc, (1.0f - dd / sep) * f->speed * 6.0f / dd, d, acc);
            }
        }

        // Away from whoever comes near, fast.
        VectorClear(q);
        for (j = 0; j < numThreats; j++) {
            float dist, flee = sc->flee * threatScale[j];
            VectorSubtract(f->org, threats[j], d);
            dist = VectorLength(d);
            if (dist < flee && dist > 0.01f) {
                float p = 1.0f - dist / flee;
                VectorMA(q, p * 900.0f / dist, d, q);
                f->panic = MAX(f->panic, p);
                // The whole school makes off somewhere else.
                if (p > 0.2f && now >= sc->scaredUntil) {
                    Amb_SchoolTarget(sc, now, threats[j]);
                    sc->scaredUntil = now + 2.5f;
                }
            }
        }
        if (q[0] != 0 || q[1] != 0 || q[2] != 0) {
            // Cornered: if the way out leads out of the water, slip along
            // the wall instead, to one side or the other.
            vec3_t probe, side;
            float push = VectorLength(q);
            int turn;
            VectorScale(q, (12.0f + f->size * 2.0f) / push, d);
            VectorAdd(f->org, d, probe);
            for (turn = 0; turn < 2 && !Amb_FishWater(probe); turn++) {
                float sgn = ((f->ph > (float)M_PI) != (turn == 1)) ? 1.0f : -1.0f;
                VectorSet(side, -q[1] * sgn, q[0] * sgn, 0);
                if (VectorNormalize(side) < 0.001f) {
                    break;
                }
                VectorScale(side, push, q);
                VectorMA(f->org, 12.0f + f->size * 2.0f, side, probe);
            }
            VectorAdd(acc, q, acc);
        }
        f->panic = MAX(0.0f, f->panic - dt * 0.5f);

        // A little wandering of its own.
        acc[0] += Amb_Sin(now * 1.3f + f->ph) * f->speed * 0.8f;
        acc[1] += Amb_Sin(now * 1.1f + f->ph * 2.0f) * f->speed * 0.8f;
        acc[2] += Amb_Sin(now * 0.7f + f->ph * 3.0f) * f->speed * 0.2f;

        // Keep to the water: turn before what is ahead leaves it, and stay
        // under the surface. The water is probed every other frame; at
        // these speeds a fish moves well under a unit in between.
        f->tick ^= 1;
        l = VectorLength(f->vel);
        if (f->tick) {
            f->dryAhead = 0;
            if (l > 0.1f) {
                VectorMA(f->org, (6.0f + f->size * 3.0f) / l, f->vel, q);
                f->dryAhead = !Amb_FishWater(q);
            }
            VectorSet(q, f->org[0], f->org[1], f->org[2] + 4.0f + f->size);
            f->dryAbove = !Amb_FishWater(q);
        }
        if (f->dryAhead && l > 0.1f) {
            VectorMA(acc, -3.0f, f->vel, acc);
            VectorSubtract(sc->center, f->org, d);
            VectorNormalize(d);
            VectorMA(acc, f->speed * 3.0f, d, acc);
            sc->nextTarget = MIN(sc->nextTarget, now + 0.5f);
        }
        if (f->dryAbove) {
            acc[2] -= f->speed * 4.0f;
        }

        VectorMA(f->vel, dt, acc, f->vel);
        // Mostly level, between a slow cruise and a dash when scared.
        horiz = (float)sqrt(f->vel[0] * f->vel[0] + f->vel[1] * f->vel[1]);
        if (fabs(f->vel[2]) > horiz * 0.4f + 2.0f) {
            f->vel[2] = f->vel[2] > 0 ? horiz * 0.4f + 2.0f : -(horiz * 0.4f + 2.0f);
        }
        maxSpeed = f->speed * (1.0f + 3.0f * f->panic);
        l = VectorLength(f->vel);
        if (l > maxSpeed) {
            VectorScale(f->vel, maxSpeed / l, f->vel);
        } else if (l < f->speed * 0.35f) {
            if (l < 0.01f) {
                VectorSet(f->vel, 1, 0, 0);
                l = 1.0f;
            }
            VectorScale(f->vel, f->speed * 0.35f / l, f->vel);
        }
        VectorMA(f->org, dt, f->vel, f->org);

        // Out of the water anyway: back to where it was, turned round.
        if (f->tick) {
            f->out = !Amb_FishWater(f->org);
            if (f->out) {
                VectorCopy(f->lastGood, f->org);
                VectorScale(f->vel, -0.5f, f->vel);
            } else {
                VectorCopy(f->org, f->lastGood);
                f->outTime = 0;
            }
        }
        if (f->out) {
            f->outTime += dt;
            if (f->outTime > 1.5f) {
                // Gone once all have moved: the lists of the schools
                // hold their places until then.
                dead[i] = qtrue;
                continue;
            }
        }

        // The tail beats faster the faster it swims.
        f->beat += dt * (1.2f + VectorLength(f->vel) * 0.05f) * AMB_FISH_FRAMES;
        if (f->beat >= AMB_FISH_FRAMES) {
            f->beat -= AMB_FISH_FRAMES * (float)floor(f->beat / AMB_FISH_FRAMES);
        }
        if (cg.time >= f->nextLight) {
            Amb_FishLight(f);
        }
    }
    for (i = 0; i < numFish; i++) {
        if (dead[i]) {
            dead[i] = dead[numFish - 1];
            Amb_KillFish(i--);
        }
    }
}

/*
=============================================================================
Volumes around the camera: water and open air
=============================================================================
*/

static void Amb_EmitVolumes(float now, float dt) {
    static const vec3_t up = {0, 0, 1};
    int i, tries;

    if (dt <= 0) {
        return;
    }
    for (i = 0; i < (int)AMB_NUM_SPECS; i++) {
        int kind = hookSpecs[i].kind, hook = specHook[i];
        const float* range;
        float cells, rate;

        if (hookSpecs[i].place != AMB_PLACE_VOLUME || !Amb_HookLive(hook) || !Amb_FamilyOn(kind)) {
            volAccum[i] = 0;
            continue;
        }
        if ((kind != AMB_VOL_OUTDOOR && !mapHasWater) || (kind == AMB_VOL_OUTDOOR && !mapHasSky)) {
            continue;
        }
        range = volRange[kind - AMB_VOL_UNDERWATER];
        cells = 8.0f * range[0] * range[1] * range[2] / AMB_RATE_CELL;
        rate = MIN(Amb_HookRate(hook) * cells * cg_ambientParticleDensity.value, AMB_VOL_MAX_RATE);
        volAccum[i] += rate * dt;
        for (tries = 0; volAccum[i] >= 1.0f && tries < 8; tries++) {
            vec3_t p;
            int c;

            volAccum[i] -= 1.0f;
            if (kind != AMB_VOL_FISH && numParts >= AMB_MAX_PARTICLES) {
                break;
            }
            statVolTries++;
            p[0] = cg.refdef.vieworg[0] + Amb_CRand() * range[0];
            p[1] = cg.refdef.vieworg[1] + Amb_CRand() * range[1];
            p[2] = cg.refdef.vieworg[2] + Amb_CRand() * range[2];
            c = trap_CM_PointContents(p, 0);
            if (kind != AMB_VOL_OUTDOOR) {
                if ((c & (CONTENTS_SOLID | CONTENTS_LAVA | CONTENTS_SLIME)) || !(c & CONTENTS_WATER)) {
                    continue;
                }
            } else if (c & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_LAVA | CONTENTS_SLIME)) {
                continue;
            }
            if (!trap_R_inPVS(cg.refdef.vieworg, p)) {
                continue;
            }
            if (kind == AMB_VOL_OUTDOOR && !Amb_SkyAbove(p)) {
                continue;
            }
            statVolBirths++;
            if (kind == AMB_VOL_FISH) {
                Amb_SpawnSchool(hook, p, now, qfalse);
            } else {
                Amb_Birth(hook, p, up, now, NULL);
            }
        }
        if (volAccum[i] > 4.0f) {
            volAccum[i] = 0;
        }
    }
}

// After a reset the water should already have its fish, of all ages: as
// many schools as a life of births would leave.
static void Amb_WarmFish(float now) {
    int i, k, tries = 192;

    for (i = 0; i < (int)AMB_NUM_SPECS; i++) {
        int hook = specHook[i];
        const float* range;
        float chance;

        if (hookSpecs[i].kind != AMB_VOL_FISH || !mapHasWater || !Amb_HookLive(hook) || !Amb_FamilyOn(AMB_VOL_FISH)) {
            continue;
        }
        range = volRange[AMB_VOL_FISH - AMB_VOL_UNDERWATER];
        for (k = 0; k < tries; k++) {
            vec3_t p;
            // The rate and life are known once the script has run.
            chance = hooks[hook].rate < 0 ? 1.0f
                                          : hooks[hook].rate * 8.0f * range[0] * range[1] * range[2] / AMB_RATE_CELL *
                                                cg_ambientParticleDensity.value * fishLife / tries;
            p[0] = cg.refdef.vieworg[0] + Amb_CRand() * range[0];
            p[1] = cg.refdef.vieworg[1] + Amb_CRand() * range[1];
            p[2] = cg.refdef.vieworg[2] + Amb_CRand() * range[2];
            if (Amb_Rand() < chance && Amb_InWater(p) && trap_R_inPVS(cg.refdef.vieworg, p)) {
                Amb_SpawnSchool(hook, p, now, qtrue);
            }
        }
    }
}

/*
=============================================================================
The particle pool
=============================================================================
*/

#define AMB_IN_LIQUID(c) (((c) & (CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) != 0)

// A particle of a hook with a splash died crossing a water surface: find
// the surface between where it was a moment ago and where it is, and run the
// splash just above it.
static void Amb_Splash(const ambParticle_t* p, float back, float now) {
    static const vec3_t up = {0, 0, 1};
    vec3_t a, b, m;
    qboolean wetA, wetB;
    int k;

    VectorCopy(p->org, b);
    wetB = AMB_IN_LIQUID(trap_CM_PointContents(b, 0));
    for (k = 0; k < 2; k++, back *= 3.0f) {
        VectorMA(p->org, -back, p->vel, a);
        wetA = AMB_IN_LIQUID(trap_CM_PointContents(a, 0));
        if (wetA != wetB) {
            break;
        }
    }
    if (k == 2) {
        return; // not a surface it crossed (a wall, say)
    }
    for (k = 0; k < 6; k++) {
        VectorAdd(a, b, m);
        VectorScale(m, 0.5f, m);
        if (AMB_IN_LIQUID(trap_CM_PointContents(m, 0)) == wetA) {
            VectorCopy(m, a);
        } else {
            VectorCopy(m, b);
        }
    }
    VectorCopy(wetA ? b : a, m);
    m[2] += 1.0f;
    splashRuns--;
    statSplashes++;
    Amb_RunHook(p->splash, m, up, now, NULL, NULL);
}

static void Amb_UpdateParticles(float now, float dt, qboolean keepAmbient) {
    int i;
    float lastDrag = -1, dragScale = 1; // particles mostly share their drag
    float lastSwirl = 0, swirlCos = 1, swirlSin = 0;

    if (dt <= 0) {
        return;
    }
    splashRuns = AMB_MAX_SPLASHES;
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
        if (p->swirl != 0) {
            // Turn around the vertical axis through the emitter, velocity too.
            float x, y;
            if (p->swirl != lastSwirl) {
                lastSwirl = p->swirl;
                swirlCos = (float)cos(p->swirl * dt);
                swirlSin = (float)sin(p->swirl * dt);
            }
            x = p->org[0] - p->center[0];
            y = p->org[1] - p->center[1];
            p->org[0] = p->center[0] + x * swirlCos - y * swirlSin;
            p->org[1] = p->center[1] + x * swirlSin + y * swirlCos;
            x = p->vel[0];
            y = p->vel[1];
            p->vel[0] = x * swirlCos - y * swirlSin;
            p->vel[1] = x * swirlSin + y * swirlCos;
        }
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
        if (p->collide && ((i + cg.clientFrame) & 3) == 0) {
            int c = trap_CM_PointContents(p->org, 0);
            if (p->collide == AMB_COLLIDE_WATER ? (c & CONTENTS_SOLID) || !(c & CONTENTS_WATER)
                                                : (c & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME)) != 0) {
                if (p->splash >= 0 && splashRuns > 0 && !(c & CONTENTS_SOLID)) {
                    // Checked every fourth frame: it crossed within 4 dt.
                    Amb_Splash(p, dt * 4.0f, now);
                }
                Amb_KillParticle(i--);
            }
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

/*
A flake: two quads hinged along its middle, side the half width and up the
half length, each half bent towards normal by curl radians, so one can be
flat, folded or curled like a shaving. The image holds `shapes` flakes side
by side; this one is number `shape` (0 based).
*/
static void Amb_EmitFlake(polyVert_t* qv, const vec3_t c, const vec3_t side, const vec3_t up, const vec3_t normal, float curl,
                          int shape, int shapes, const byte* rgba) {
    vec3_t l, r;
    float s0 = (float)shape / shapes, s1 = (float)(shape + 1) / shapes, sm = 0.5f * (s0 + s1);
    float cs = Amb_Sin(curl + 1.5707963f), sn = Amb_Sin(curl) * VectorLength(side);
    int k;

    for (k = 0; k < 3; k++) {
        l[k] = c[k] - side[k] * cs + normal[k] * sn;
        r[k] = c[k] + side[k] * cs + normal[k] * sn;
        qv[0].xyz[k] = l[k] + up[k];
        qv[1].xyz[k] = l[k] - up[k];
        qv[2].xyz[k] = c[k] - up[k];
        qv[3].xyz[k] = c[k] + up[k];
        qv[4].xyz[k] = c[k] + up[k];
        qv[5].xyz[k] = c[k] - up[k];
        qv[6].xyz[k] = r[k] - up[k];
        qv[7].xyz[k] = r[k] + up[k];
    }
    qv[0].st[0] = s0; qv[0].st[1] = 0;
    qv[1].st[0] = s0; qv[1].st[1] = 1;
    qv[2].st[0] = sm; qv[2].st[1] = 1;
    qv[3].st[0] = sm; qv[3].st[1] = 0;
    qv[4].st[0] = sm; qv[4].st[1] = 0;
    qv[5].st[0] = sm; qv[5].st[1] = 1;
    qv[6].st[0] = s1; qv[6].st[1] = 1;
    qv[7].st[0] = s1; qv[7].st[1] = 0;
    for (k = 0; k < 8; k++) {
        qv[k].modulate[0] = rgba[0];
        qv[k].modulate[1] = rgba[1];
        qv[k].modulate[2] = rgba[2];
        qv[k].modulate[3] = rgba[3];
    }
}

// Rotates v about the unit axis a by the angle whose sine and cosine are given.
static void Amb_Rotate(const vec3_t v, const vec3_t a, float sn, float cs, vec3_t out) {
    vec3_t x;
    float d = DotProduct(a, v);

    CrossProduct(a, v, x);
    out[0] = v[0] * cs + x[0] * sn + a[0] * d * (1.0f - cs);
    out[1] = v[1] * cs + x[1] * sn + a[1] * d * (1.0f - cs);
    out[2] = v[2] * cs + x[2] * sn + a[2] * d * (1.0f - cs);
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
    int i, s, n, k;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value;
    const float g = 0.6f; // forward scattering of the dust
    static short order[AMB_MAX_MOTES];
    int start[AMB_MAX_SHADERS + 1];

    statMotes = 0;
    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    // Group the lit motes by shader once (counting sort, as the particles).
    memset(start, 0, sizeof(start));
    for (i = 0; i < numMotes; i++) {
        if (!motes[i].parked && motes[i].light >= 0.01f && motes[i].d.shader < numShaders) {
            start[motes[i].d.shader + 1]++;
        }
    }
    for (s = 0; s < numShaders; s++) {
        start[s + 1] += start[s];
    }
    for (i = 0; i < numMotes; i++) {
        if (!motes[i].parked && motes[i].light >= 0.01f && motes[i].d.shader < numShaders) {
            order[start[motes[i].d.shader]++] = (short)i;
        }
    }
    // start[s] is now the end of shader s; rebuild the beginnings.
    for (s = numShaders; s > 0; s--) {
        start[s] = start[s - 1];
    }
    start[0] = 0;
    for (s = 0; s < numShaders; s++) {
        if (!shaderHandles[s]) {
            continue;
        }
        n = 0;
        for (k = start[s]; k < start[s + 1]; k++) {
            const ambMote_t* m = &motes[order[k]];
            float dist, size, a, age, cosT, phase;
            vec3_t vd, ax, ay;
            byte rgba[4];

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

    static short order[AMB_MAX_PARTICLES];
    int start[AMB_MAX_SHADERS + 1], k;

    statParts = 0;
    if (sizeScale <= 0 || bright <= 0) {
        return;
    }
    // Group the particles by shader once (counting sort), instead of
    // walking all of them for every shader.
    memset(start, 0, sizeof(start));
    for (i = 0; i < numParts; i++) {
        start[parts[i].shader + 1]++;
    }
    for (s = 0; s < numShaders; s++) {
        start[s + 1] += start[s];
    }
    for (i = 0; i < numParts; i++) {
        order[start[parts[i].shader]++] = (short)i;
    }
    // start[s] is now the end of shader s; rebuild the beginnings.
    for (s = numShaders; s > 0; s--) {
        start[s] = start[s - 1];
    }
    start[0] = 0;
    for (s = 0; s < numShaders; s++) {
        if (!shaderHandles[s]) {
            continue;
        }
        n = 0;
        for (k = start[s]; k < start[s + 1]; k++) {
            const ambParticle_t* p = &parts[order[k]];
            float dist, size, a, f, fc, len, vlen, glow;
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

            // The colour and glow can cool faster than the particle lives.
            fc = p->cool > 0 ? MIN(age / p->cool, 1.0f) : f;
            if (p->flake) {
                // Tumbling in 3D: it turns about an axis that wanders, at a
                // rate that keeps changing; all from its age, so seeking and
                // slow motion show the same flake.
                vec3_t wa, fn, sd, up;
                float ang = p->ph + p->tumble * age + 1.1f * Amb_Sin(age * 1.7f + p->ph * 3.0f);
                float sn = Amb_Sin(ang), cs = Amb_Sin(ang + 1.5707963f);
                float curl = p->curl * (0.8f + 0.2f * Amb_Sin(age * 2.3f + p->ph));
                wa[0] = p->axis[0] + 0.8f * Amb_Sin(age * 0.9f + p->ph);
                wa[1] = p->axis[1] + 0.8f * Amb_Sin(age * 1.3f + p->ph * 2.0f);
                wa[2] = p->axis[2] + 0.8f * Amb_Sin(age * 0.7f + p->ph * 5.0f);
                if (VectorNormalize(wa) < 0.01f) {
                    VectorCopy(p->axis, wa);
                }
                Amb_Rotate(p->normal, wa, sn, cs, fn);
                Amb_Rotate(p->side, wa, sn, cs, sd);
                CrossProduct(fn, sd, up);
                VectorScale(sd, size, sd);
                VectorScale(up, size, up);

                col[0] = p->c0[0] + (p->c1[0] - p->c0[0]) * fc;
                col[1] = p->c0[1] + (p->c1[1] - p->c0[1]) * fc;
                col[2] = p->c0[2] + (p->c1[2] - p->c0[2]) * fc;
                glow = p->glow0 + (p->glow1 - p->glow0) * fc;
                rgba[0] = Amb_Byte(col[0] * a);
                rgba[1] = Amb_Byte(col[1] * a);
                rgba[2] = Amb_Byte(col[2] * a);
                rgba[3] = Amb_Byte(a * (1.0f - glow));
                if (!rgba[0] && !rgba[1] && !rgba[2] && !rgba[3]) {
                    continue;
                }
                Amb_EmitFlake(&quadVerts[n * 4], p->org, sd, up, fn, curl, p->flake - 1, p->flakeShapes, rgba);
                n += 2;
                continue;
            }
            if (p->stretch > 0) {
                CrossProduct(vd, vp, ax);
                VectorNormalize(ax);
                VectorScale(ax, size, ax);
                VectorScale(vp, len, ay);
                VectorMA(p->org, -len * 0.5f, vp, c);
            } else if (p->flat) {
                // Lying on the water: ripples.
                VectorSet(ax, size, 0, 0);
                VectorSet(ay, 0, size, 0);
                VectorCopy(p->org, c);
            } else if (p->spin != 0) {
                // Turned on screen: leaves, flies.
                float ang = p->ph + p->spin * age, sa = Amb_Sin(ang), ca = Amb_Sin(ang + 1.5707963f);
                VectorScale(cg.refdef.viewaxis[1], ca * size, ax);
                VectorMA(ax, sa * size, cg.refdef.viewaxis[2], ax);
                VectorScale(cg.refdef.viewaxis[2], ca * size, ay);
                VectorMA(ay, -sa * size, cg.refdef.viewaxis[1], ay);
                VectorCopy(p->org, c);
            } else {
                VectorScale(cg.refdef.viewaxis[1], size, ax);
                VectorScale(cg.refdef.viewaxis[2], size, ay);
                VectorCopy(p->org, c);
            }

            // Premultiplied: the colour is the light the particle adds, the
            // alpha how much of what is behind it it covers.
            col[0] = p->c0[0] + (p->c1[0] - p->c0[0]) * fc;
            col[1] = p->c0[1] + (p->c1[1] - p->c0[1]) * fc;
            col[2] = p->c0[2] + (p->c1[2] - p->c0[2]) * fc;
            glow = p->glow0 + (p->glow1 - p->glow0) * fc;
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

// Fish face the way they swim: the sprite's head (right of the image) along
// the motion on screen, its back up, shorter when it swims towards or away
// from the camera; each frame of the swim cycle is a strip of the image.
static void Amb_DrawFish(const ambView_t* v, float now) {
    int i, s, n;
    float sizeScale = cg_ambientParticleSize.value;
    float bright = cg_ambientParticleBrightness.value;

    statFish = 0;
    if (!numFish || sizeScale <= 0 || bright <= 0) {
        return;
    }
    for (s = 0; s < numShaders; s++) {
        if (!shaderHandles[s]) {
            continue;
        }
        n = 0;
        for (i = 0; i < numFish; i++) {
            ambFish_t* f = &fish[i];
            float dist, size, len, hgt, a, age, speed, fore, lit, t0, r, u;
            vec3_t vd, vp, ax, ay, col;
            byte rgba[4];
            polyVert_t* qv;
            int k, frame;

            if (f->shader != s) {
                continue;
            }
            size = f->size * sizeScale;
            if (!Amb_InView(v, f->org, size * 2.0f, &dist)) {
                continue;
            }
            age = now - f->birth;
            a = f->color[3];
            if (f->fadeIn > 0) {
                a *= MIN(1.0f, age / f->fadeIn);
            }
            if (f->fadeOut > 0) {
                a *= MIN(1.0f, (f->life - age) / f->fadeOut);
            }
            if (dist < 24.0f) {
                a *= MAX(0.0f, (dist - 8.0f) / 16.0f);
            }

            VectorSubtract(f->org, cg.refdef.vieworg, vd);
            VectorScale(vd, 1.0f / dist, vd);
            speed = MAX(VectorLength(f->vel), 0.01f);
            // Its motion across the screen. A fish keeps level on screen
            // (it swims level), and one that swims at the camera or away
            // keeps facing the side it faced: no spinning on the spot.
            r = -DotProduct(f->vel, cg.refdef.viewaxis[1]);
            u = DotProduct(f->vel, cg.refdef.viewaxis[2]);
            fore = MIN((float)sqrt(r * r + u * u) / speed, 1.0f);
            if (fabs(r) > 0.3f * speed) {
                f->side = r > 0 ? 1 : -1;
            } else if (!f->side) {
                f->side = r >= 0 ? 1 : -1;
            }
            if (fabs(r) < 0.3f * speed || (r > 0) != (f->side > 0)) {
                r = f->side * 0.3f * speed;
            }
            u = Com_Clamp(-0.7f * fabs(r), 0.7f * fabs(r), u);
            VectorScale(cg.refdef.viewaxis[1], -r, vp);
            VectorMA(vp, u, cg.refdef.viewaxis[2], vp);
            VectorNormalize(vp);
            len = size * (0.3f + 0.7f * fore);
            hgt = size * 0.5f;
            {
                float l0 = len;
                Amb_MinPixels(v, dist, f->minPx, f->minPxDim, &len, &a);
                hgt *= len / l0;
            }
            a *= bright;
            if (a <= 0.004f) {
                continue;
            }
            CrossProduct(vd, vp, ay);
            VectorNormalize(ay);
            if (DotProduct(ay, cg.refdef.viewaxis[2]) < 0) {
                VectorNegate(ay, ay);
            }
            VectorScale(vp, len, ax);
            VectorScale(ay, hgt, ay);

            lit = f->lit;
            for (k = 0; k < 3; k++) {
                col[k] = f->color[k] * (1.0f - lit + lit * f->light[k]);
            }
            rgba[0] = Amb_Byte(col[0] * a);
            rgba[1] = Amb_Byte(col[1] * a);
            rgba[2] = Amb_Byte(col[2] * a);
            rgba[3] = Amb_Byte(a * (1.0f - f->glow));

            qv = &quadVerts[n * 4];
            Amb_EmitQuad(qv, f->org, ax, ay, rgba);
            frame = (int)f->beat % AMB_FISH_FRAMES;
            t0 = (float)frame / AMB_FISH_FRAMES;
            qv[0].st[1] = t0;
            qv[1].st[1] = t0 + 1.0f / AMB_FISH_FRAMES;
            qv[2].st[1] = t0 + 1.0f / AMB_FISH_FRAMES;
            qv[3].st[1] = t0;
            n++;
        }
        statFish += n;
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
    Amb_ClearFish();
    numDustTemplates = 0;
    nextDustTemplate = 0;
    emberAccum = 0;
    nextNearScan = 0;
    memset(volAccum, 0, sizeof(volAccum));
    needReset = qtrue;
}

void CG_AmbientInit(void) {
    int i;

    trap_Cvar_Register(&cg_ambientParticleDebug, "cg_ambientParticleDebug", "0", 0);
    trap_Cvar_Register(&cg_lavaSmoke, "cg_lavaSmoke", "0", CVAR_ARCHIVE);
    trap_Cvar_Register(&cg_lavaSmokeDensity, "cg_lavaSmokeDensity", "1", CVAR_ARCHIVE);
    trap_Cvar_Register(&cg_lavaHeatHeight, "cg_lavaHeatHeight", "224", CVAR_ARCHIVE);
    for (i = 0; i < AMB_NUM_FAMS; i++) {
        trap_Cvar_Register(&famCvars[i], famCvarNames[i], "1", CVAR_ARCHIVE);
    }
    famCvarCount = -1;
    rngState ^= (unsigned int)trap_Milliseconds();
    numShaders = 0;
    Amb_ShaderIndex(AMB_DEFAULT_SHADER);
    Amb_LoadScripts();
    Amb_LoadHotSurfaces();
    Amb_ResolveHooks();
    Amb_ClearState();
}

void CG_AmbientReset(void) {
    needReset = qtrue;
}

void CG_AmbientReload(void) {
    int i, n = 0;

    Amb_LoadScripts();
    Amb_LoadHotSurfaces();
    Amb_ResolveHooks();
    Amb_ClearState();
    for (i = 0; i < numHooks; i++) {
        n += !hooks[i].empty;
    }
    CG_Printf("particles: %i blocks (%i emit) from %i file(s) in %s%s\n", numHooks, n, numScriptFiles, AMB_SCRIPT_DIR,
              haveMapScript ? " and a map override" : "");
}

// In the water at p: how far the water goes down to the floor and up to
// the surface (up to 512 units each way). qfalse when p is not in water.
static qboolean Amb_WaterColumn(const vec3_t p, float* floorZ, float* surfZ) {
    vec3_t end, q;
    trace_t tr;
    float lo, hi;
    int k;

    if (!Amb_InWater(p)) {
        return qfalse;
    }
    VectorSet(end, p[0], p[1], p[2] - 512.0f);
    trap_CM_BoxTrace(&tr, p, end, NULL, NULL, 0, CONTENTS_SOLID);
    *floorZ = tr.endpos[2];
    // Up in steps to the first spot out of the water, then halve the step.
    VectorCopy(p, q);
    lo = p[2];
    hi = p[2] + 512.0f;
    for (k = 1; k <= 32; k++) {
        q[2] = p[2] + k * 16.0f;
        if (!Amb_InWater(q)) {
            hi = q[2];
            break;
        }
        lo = q[2];
    }
    for (k = 0; k < 4; k++) {
        q[2] = (lo + hi) * 0.5f;
        if (Amb_InWater(q)) {
            lo = q[2];
        } else {
            hi = q[2];
        }
    }
    *surfZ = lo;
    return qtrue;
}

// Somewhere to look at a zone from: a clear spot 120 to 320 units away
// that sees the target, printed as a setviewpos command and the pitch to
// look at it with (positive is down). For fish the spot is in the water,
// 50 to 120 units away and up off the floor: a little above the school,
// a good way under the surface, so the fish are seen against the water
// and not lost against the floor.
static void Amb_PrintViewpoint(const char* label, const vec3_t target, qboolean inWater) {
    static const float dists[] = {320, 240, 160, 120}, waterDists[] = {90, 70, 120, 50};
    int d, k;

    for (d = 0; d < (int)ARRAY_LEN(dists); d++) {
        for (k = 0; k < 16; k++) {
            float yaw = k * (float)M_PI / 8.0f;
            float dist = inWater ? waterDists[d] : dists[d];
            vec3_t eye;
            trace_t tr;
            eye[0] = target[0] - cos(yaw) * dist;
            eye[1] = target[1] - sin(yaw) * dist;
            eye[2] = target[2] + (inWater ? 0.0f : 40.0f);
            if (inWater) {
                float floorZ, surfZ;
                if (!Amb_WaterColumn(eye, &floorZ, &surfZ)) {
                    continue;
                }
                if (surfZ - floorZ < 72.0f) {
                    eye[2] = (floorZ + surfZ) * 0.5f;
                } else {
                    eye[2] = Com_Clamp(floorZ + 48.0f, surfZ - 20.0f, target[2] + 28.0f);
                }
                if (!Amb_InWater(eye)) {
                    continue;
                }
            } else if (trap_CM_PointContents(eye, 0) & (CONTENTS_SOLID | CONTENTS_WATER | CONTENTS_SLIME | CONTENTS_LAVA)) {
                continue;
            }
            trap_CM_BoxTrace(&tr, eye, target, NULL, NULL, 0, CONTENTS_SOLID);
            if (tr.fraction < 0.98f || !trap_R_inPVS(eye, target)) {
                continue;
            }
            CG_Printf("%-12s %6.0f %6.0f %6.0f   pitch %3.0f   setviewpos %.0f %.0f %.0f %.0f\n", label, target[0], target[1],
                      target[2], RAD2DEG(atan2(eye[2] - target[2], dist)), eye[0], eye[1], eye[2] - DEFAULT_VIEWHEIGHT, RAD2DEG(yaw));
            return;
        }
    }
    CG_Printf("%-12s %6.0f %6.0f %6.0f   (no clear view)\n", label, target[0], target[1], target[2]);
}

// particlesList zones: every zone of the map and a spot to look at it from.
static void Amb_ListZones(void) {
    static const char* const names[] = {"", "lava", "flame", "water", "slime", "jumppad", "teleporter", "tele exit", "hurt"};
    int i, j, shown = 0;
    vec3_t t, seen[16];
    int numSeen = 0;

    for (i = 0; i < numBoxes; i++) {
        const ambHot_t* b = &boxes[i];
        VectorCopy(b->center, t);
        if (b->type == AMB_HOT_PUSH) {
            t[2] = b->mins[2] + 24.0f;
        } else if (b->type == AMB_HOT_HURT) {
            t[2] = b->maxs[2] - 24.0f;
            // Fog or how dark it is, which picks its hook.
            Amb_PrintViewpoint(b->fogged ? "hurt fog" : va("hurt L%.0f", b->light), t, qfalse);
            continue;
        }
        Amb_PrintViewpoint(names[b->type], t, qfalse);
    }
    // Liquids: one line per 512 unit cell.
    for (i = 0; i < numHot && shown < 16; i++) {
        const ambHot_t* h = &hot[i];
        if (h->type != AMB_HOT_WATER && h->type != AMB_HOT_SLIME && h->type != AMB_HOT_LAVA) {
            continue;
        }
        for (j = 0; j < numSeen; j++) {
            if (Distance(seen[j], h->center) < 512.0f) {
                break;
            }
        }
        if (j < numSeen || numSeen >= (int)ARRAY_LEN(seen)) {
            continue;
        }
        // (VectorCopy is a macro: no ++ inside it.)
        VectorCopy(h->center, seen[numSeen]);
        numSeen++;
        VectorMA(h->center, 16.0f, h->normal, t);
        Amb_PrintViewpoint(names[h->type], t, qfalse);
        shown++;
    }
}

void CG_AmbientList(void) {
    int i;

    if (trap_Argc() > 1) {
        char arg[16];
        trap_Argv(1, arg, sizeof(arg));
        if (!Q_stricmp(arg, "zones")) {
            Amb_ListZones();
            return;
        }
        if (!Q_stricmp(arg, "fish")) {
            // Each school and a spot in the water to watch it from.
            // How far from the camera and how fast they swim shows them flee.
            for (i = 0; i < AMB_MAX_SCHOOLS; i++) {
                float dist = 0, speed = 0, panic = 0;
                int j;
                if (schools[i].count <= 0) {
                    continue;
                }
                for (j = 0; j < numFish; j++) {
                    if (fish[j].school == i) {
                        dist += Distance(fish[j].org, cg.refdef.vieworg);
                        speed += VectorLength(fish[j].vel);
                        panic += fish[j].panic;
                    }
                }
                CG_Printf("school %i: %i fish, %.0f from the camera, %.0f u/s, panic %.2f (flees at %.0f)\n", i, schools[i].count,
                          dist / schools[i].count, speed / schools[i].count, panic / schools[i].count, schools[i].flee);
                Amb_PrintViewpoint(va("%i fish", schools[i].count), schools[i].center, qtrue);
            }
            return;
        }
    }

    for (i = 0; i < numHooks; i++) {
        const ambHook_t* h = &hooks[i];
        CG_Printf("%-40s %-6s rate %-8s %u born\n", h->name, h->empty ? "empty" : h->broken ? "^1error^7" : "ok",
                  h->rate < 0 ? "-" : va("%.3g", h->rate), h->spawned);
    }
    CG_Printf("%i particles alive, %i motes, %i fish, %i shaders\n", numParts, numMotes, numFish, numShaders);
}

static void Amb_Reset(float now, qboolean underwater, qboolean keepFish) {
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

    memset(volAccum, 0, sizeof(volAccum));
    if (!keepFish) {
        Amb_ClearFish();
        Amb_WarmFish(now);
    }

    // Run the embers and zones for a while so a seek or a screenshot finds
    // them in flight, not just being born.
    if (numHot || numBoxes || mapHasWater || mapHasSky) {
        Amb_FamCount();
        Amb_ScanNearHot();
        for (i = 0; i < 60; i++) {
            float t = now - 3.0f + i * 0.05f;
            Amb_EmitEmbers(t, 0.05f);
            Amb_EmitVolumes(t, 0.05f);
            Amb_UpdateParticles(t, 0.05f, qtrue);
        }
    }
}

static double secStamp;

static void Amb_SecStart(void) {
    if (cg_ambientParticleDebug.integer) {
        secStamp = Amb_Microseconds();
    }
}

static void Amb_SecEnd(int sec) {
    if (cg_ambientParticleDebug.integer) {
        double t = Amb_Microseconds();
        statSecUs[sec] += t - secStamp;
        secStamp = t;
    }
}

static void Amb_Frame(void) {
    static float lastDensity;
    static qboolean wasUnderwater;
    float now, dt;
    qboolean underwater, keepFish;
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
    statVolTries = statVolBirths = 0;
    statFishProbes = statSplashes = 0;

    if (!mode) {
        // Only particles from other scripts are left.
        double t0 = CG_EventFxClock();
        lastMode = 0;
        Amb_UpdateParticles(now, dt < 0 || dt > 0.5f ? 0 : dt, qfalse);
        Amb_SetupView(&view);
        Amb_DrawParticles(&view, now);
        statMotes = 0;
        CG_EventFxProfileAdd(EFXP_PARTICLES, t0);
        CG_EventFxProfileCount(-1, numParts);
        return;
    }

    underwater = (trap_CM_PointContents(cg.refdef.vieworg, 0) & CONTENTS_WATER) != 0;
    // Diving in or coming out starts the motes afresh, but the fish stay.
    keepFish = !needReset;
    if (!lastMode || dt < 0 || dt > 0.5f || lastDensity != cg_ambientParticleDensity.value) {
        needReset = qtrue;
        keepFish = qfalse;
    }
    if (underwater != wasUnderwater) {
        needReset = qtrue;
        wasUnderwater = underwater;
    }
    lastMode = mode;
    lastDensity = cg_ambientParticleDensity.value;

    if (needReset) {
        needReset = qfalse;
        Amb_Reset(now, underwater, keepFish);
        dt = 0;
    }

    spawnBudget = 256;
    dustRuns = AMB_DUST_RUNS_PER_FRAME;
    Amb_SecStart();
    Amb_UpdateMotes(now, dt, underwater);
    Amb_SecEnd(AMB_SEC_MOTES);
    Amb_EmitEmbers(now, dt);
    Amb_SecEnd(AMB_SEC_EMBERS);
    Amb_EmitVolumes(now, dt);
    Amb_SecEnd(AMB_SEC_VOLUMES);
    Amb_UpdateParticles(now, dt, qtrue);
    Amb_SecEnd(AMB_SEC_PARTICLES);
    if (mapHasWater) {
        Amb_FindBlasts(now);
    }
    Amb_UpdateFish(now, dt);
    Amb_SecEnd(AMB_SEC_FISH);

    Amb_SetupView(&view);
    Amb_DrawMotes(&view, now);
    Amb_SecEnd(AMB_SEC_DRAWMOTES);
    Amb_DrawParticles(&view, now);
    Amb_SecEnd(AMB_SEC_DRAWPARTS);
    Amb_DrawFish(&view, now);
    Amb_SecEnd(AMB_SEC_DRAWFISH);
}

static double Amb_Microseconds(void) {
#if !defined(Q3_VM) && !defined(_WIN32)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec * 1e-3;
#else
    return trap_Milliseconds() * 1000.0;
#endif
}

void CG_AddAmbientParticles(void) {
    static double sumUs, avgUs, maxUs;
    static float avgProbes;
    static int frames, sumRuns, sumVolTries, sumVolBirths, sumFishProbes, sumSplashes;
    double t0, us;

    Amb_AddHeatVolumes();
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

    // cg_ambientParticleDebug 1 prints the state once, 2 every two seconds,
    // 3 also each explosion or bullet hit the fish could react to.
    t0 = Amb_Microseconds();
    Amb_Frame();
    us = Amb_Microseconds() - t0;
    sumUs += us;
    maxUs = MAX(maxUs, us);
    sumRuns += statRuns;
    sumVolTries += statVolTries;
    sumVolBirths += statVolBirths;
    sumFishProbes += statFishProbes;
    sumSplashes += statSplashes;
    if (++frames >= 120) {
        int k, len = 0;
        char line[320];
        avgUs = sumUs / frames;
        avgProbes = (float)sumFishProbes / frames;
        line[0] = 0;
        for (k = 0; k < AMB_NUM_SECS; k++) {
            len += Com_sprintf(line + len, sizeof(line) - len, " %s %.0f", ambSecNames[k], statSecUs[k] / frames);
            statSecUs[k] = 0;
        }
        CG_Printf("ambient parts (us/frame):%s; worst frame %.0f us; %.1f light samples/frame; %i near scans, worst %.0f us\n", line,
                  maxUs, (float)statLightSamples / frames, statScans, statScanUs);
        statLightSamples = statScans = 0;
        statScanUs = 0;
        maxUs = 0;
        sumUs = 0;
        sumFishProbes = 0;
        frames = 0;
    } else if (cg_ambientParticleDebug.integer >= 2) {
        return;
    }
    {
        int i, parked = 0, lit = 0, embers = 0, flakes = 0;
        float sum = 0;
        for (i = 0; i < numParts; i++) {
            embers += parts[i].ambient;
            flakes += parts[i].flake != 0;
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
        CG_Printf("ambient: %.0f us/frame, %i motes (%i parked, %i lit, mean light %.3f), drawn %i motes %i/%i particles (%i ambient, %i flakes), "
                  "%i sources near, rate %.1f/s, volumes %i births of %i tries, %i/%i fish (%.1f water probes/frame), %i splashes, "
                  "%i blasts, %i script runs (%.1f us each)\n",
                  avgUs, numMotes, parked, lit, numMotes > parked ? sum / (numMotes - parked) : 0, statMotes, statParts, numParts, embers, flakes,
                  numNearHot, nearRate, sumVolBirths, sumVolTries, statFish, numFish, avgProbes, sumSplashes, statBlasts, sumRuns,
                  sumRuns ? statRunUs / sumRuns : 0.0);
        sumRuns = 0;
        sumSplashes = 0;
        statBlasts = 0;
        sumVolTries = sumVolBirths = 0;
        statRunUs = 0;
        if (cg_ambientParticleDebug.integer < 2) {
            trap_Cvar_Set("cg_ambientParticleDebug", "0");
        }
    }
}
