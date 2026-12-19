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

// Missile smoke: lit particles and a volumetric fluid grid.
//
// The cgame decides where smoke is born; this file owns it from there.  With
// cg_smoke 1 or 2 the rocket and grenade trails do not spawn their classic
// sprites.  Each puff becomes an RT_SMOKE ref entity instead, an event that
// says "trail N left smoke here at game time T".  The renderer keeps the
// smoke alive itself, so it can light it, soften it against the scene and,
// in mode 2, simulate it as a fluid.
//
//   cg_smoke 1  lit particles: six way lit flipbook sprites, light grid,
//               dynamic lights, sun shadow, soft depth fade, curl noise.
//   cg_smoke 2  volumetric: a density/temperature/velocity grid around the
//               camera, stepped on the GPU with compute shaders at a fixed
//               rate of game time, ray marched at reduced resolution and
//               composited over the scene before tone mapping.
//
// Everything is a function of game time, never of frame time: particles are
// closed form in their age and the grid takes fixed 16 ms steps, so demos,
// timescale and slow motion give the same smoke.  Time going backwards (a
// demo seek) or jumping far ahead clears it.
//
// r_smokeCaps (read only) tells the cgame what this renderer can do: 0
// nothing, 1 particles, 2 particles and volume.  Other renderers never set
// it, and it is cleared on shutdown, so the cgame falls back to classic
// smoke under them.

#include <SDL3/SDL.h>

#include "tr_local.h"
#include "tr_dsa.h"

#ifndef GL_TEXTURE_3D
#define GL_TEXTURE_3D 0x806F
#endif
#ifndef GL_TEXTURE_WRAP_R
#define GL_TEXTURE_WRAP_R 0x8072
#endif
#ifndef GL_CLAMP_TO_BORDER
#define GL_CLAMP_TO_BORDER 0x812D
#endif
#ifndef GL_RG
#define GL_RG 0x8227
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_R16F
#define GL_R16F 0x822D
#endif
#ifndef GL_RG16F
#define GL_RG16F 0x822F
#endif
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_RGBA32F
#define GL_RGBA32F 0x8814
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif
#ifndef GL_COMPUTE_SHADER
#define GL_COMPUTE_SHADER 0x91B9
#endif
#ifndef GL_READ_WRITE
#define GL_READ_WRITE 0x88BA
#endif
#ifndef GL_WRITE_ONLY
#define GL_WRITE_ONLY 0x88B9
#endif
#ifndef GL_SHADER_IMAGE_ACCESS_BARRIER_BIT
#define GL_SHADER_IMAGE_ACCESS_BARRIER_BIT 0x00000020
#endif
#ifndef GL_TEXTURE_FETCH_BARRIER_BIT
#define GL_TEXTURE_FETCH_BARRIER_BIT 0x00000008
#endif
#ifndef GL_TIMESTAMP
#define GL_TIMESTAMP 0x8E28
#endif
#ifndef GL_QUERY_RESULT
#define GL_QUERY_RESULT 0x8866
#endif
#ifndef GL_QUERY_COUNTER_BITS
#define GL_QUERY_COUNTER_BITS 0x8864
#endif
#ifndef GL_QUERY_RESULT_AVAILABLE
#define GL_QUERY_RESULT_AVAILABLE 0x8867
#endif
#ifndef GL_COMPILE_STATUS
#define GL_COMPILE_STATUS 0x8B81
#endif
#ifndef GL_LINK_STATUS
#define GL_LINK_STATUS 0x8B82
#endif

extern const char* fallbackShader_smoke_particle_vp;
extern const char* fallbackShader_smoke_particle_fp;
extern const char* fallbackShader_smoke_fullscreen_vp;
extern const char* fallbackShader_smoke_march_fp;
extern const char* fallbackShader_smoke_composite_fp;
extern const char* fallbackShader_smoke_sim_cp;

// GL entry points the shared loader does not fetch
typedef void(APIENTRY* smokeTexImage3D_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
typedef void(APIENTRY* smokeDispatchCompute_t)(GLuint, GLuint, GLuint);
typedef void(APIENTRY* smokeBindImageTexture_t)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLenum);
typedef void(APIENTRY* smokeMemoryBarrier_t)(GLbitfield);
typedef void(APIENTRY* smokeUniform4fv_t)(GLint, GLsizei, const GLfloat*);
typedef void(APIENTRY* smokeUniform3i_t)(GLint, GLint, GLint, GLint);
typedef void(APIENTRY* smokeDrawBuffers_t)(GLsizei, const GLenum*);
typedef void(APIENTRY* smokeTexSubImage3D_t)(GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void*);
typedef void(APIENTRY* smokeQueryCounter_t)(GLuint, GLenum);
typedef void(APIENTRY* smokeGetQueryObjectui64v_t)(GLuint, GLenum, GLuint64*);

static smokeTexImage3D_t sTexImage3D;
static smokeDispatchCompute_t sDispatchCompute;
static smokeBindImageTexture_t sBindImageTexture;
static smokeMemoryBarrier_t sMemoryBarrier;
static smokeUniform4fv_t sUniform4fv;
static smokeUniform3i_t sUniform3i;
static smokeTexSubImage3D_t sTexSubImage3D;
static smokeDrawBuffers_t sDrawBuffers;
static smokeQueryCounter_t sQueryCounter;
static smokeGetQueryObjectui64v_t sGetQueryObjectui64v;

cvar_t* r_smokeCaps;
cvar_t* r_smokeVolumeQuality;
cvar_t* r_smokeOpacity;
cvar_t* r_smokeStats;
cvar_t* r_smokeTestTrails;
cvar_t* r_smokeTestType;
cvar_t* r_smokeInteraction;
cvar_t* r_smokeTurbulence;
cvar_t* r_smokeSelfShadow;
cvar_t* r_smokeTemporal;
cvar_t* r_smokePrewarm;
cvar_t* r_smokePrewarmDrawn;
cvar_t* r_smokeDepth;
static cvar_t* cg_smoke;

extern cvar_t* r_ambientScale;
extern cvar_t* r_directedScale;

#define SMOKE_MAX_EVENTS 512
#define SMOKE_MAX_EMITTERS 64
#define SMOKE_HISTORY 16
#define SMOKE_MAX_PARTICLES 8192
#define SMOKE_PARTICLE_TEXELS 4
#define SMOKE_MAX_SOURCES 32
#define SMOKE_MAX_DLIGHTS 16
#define SMOKE_STEP_MSEC 16
#define SMOKE_MAX_STEPS 160   // 2.5 s: further behind than this, the smoke starts over
#define SMOKE_MAX_CATCHUP 4   // steps a frame runs at most; the rest of the time due folds into the last
#define SMOKE_FOLD_MSEC 48    // the most game time a folded step moves the smoke
#define SMOKE_SIM_LAG 30   // the volume runs this far behind so every trail event of a step has arrived
#define SMOKE_TRAIL_GAP 250
#define SMOKE_QUERY_FRAMES 4
#define SMOKE_MAX_MARKS 48         // GPU timestamps per frame
#define SMOKE_MAX_HEADS 16
#define SMOKE_HEAD_RADIUS 24.0f
#define SMOKE_MAX_MOVER_SLOTS 64   // players and missiles tracked
#define SMOKE_MAX_MOVERS 24        // of them, pushing the smoke in one step
#define SMOKE_MAX_IMPULSE_SLOTS 32
#define SMOKE_MAX_IMPULSES 8       // explosions and rails acting in one step
#define SMOKE_IMPULSE_LIFE 200     // ms an explosion or rail keeps acting
#define SMOKE_BRICK 8              // obstacle bricks and grid moves, in voxels
#define SMOKE_BRICKS_PER_FRAME 192 // obstacle bricks built per frame away from the smoke

// texture units: the renderer tracks units 0..6, so smoke keeps to 7 and up
#define SMOKE_TMU_BASE 7
enum {
    STMU_EDIT = SMOKE_TMU_BASE,
    STMU_DATA,
    STMU_GRID_AMBIENT,
    STMU_GRID_DIRECTED,
    STMU_GRID_DIR,
    STMU_SHADOW1,
    STMU_SHADOW2,
    STMU_SHADOW3,
    STMU_SHADOW4,
    STMU_MAP_A,
    STMU_MAP_B,
    STMU_DEPTH,
    STMU_SCALAR,
    STMU_VELOCITY,
    STMU_NOISE,
    STMU_OBSTACLE,
    STMU_COLOR,
    STMU_CURL,
    STMU_PRESSURE,
    STMU_LIGHTVOL,
    STMU_HISTORY,
    STMU_INFO,
    STMU_COARSE,
    STMU_OCCUPANCY
};

// RT_SMOKE event types, see tr_types.h
typedef enum {
    SMOKE_TYPE_ROCKET = 1,
    SMOKE_TYPE_GRENADE = 2,
    SMOKE_TYPE_PLAYER = 3,
    SMOKE_TYPE_MISSILE = 4,
    SMOKE_TYPE_EXPLOSION = 5,
    SMOKE_TYPE_RAIL = 6,
    SMOKE_TYPE_MUZZLE = 7,
    SMOKE_TYPE_SHOT = 8
} smokeType_t;

typedef struct {
    vec3_t origin;
    vec3_t velocity;   // the rail's end for SMOKE_TYPE_RAIL
    vec3_t mins, maxs; // player box
    float radius;
    int time;
    int life;
    int emitter;
    int type;
    int weapon;
} smokeEvent_t;

typedef struct {
    qboolean active;
    int id;
    int count;          // events in hist, oldest first
    smokeEvent_t hist[SMOKE_HISTORY];
    int path;           // 1 + the path segment this trail is drawing, or 0
} smokeEmitter_t;

// Where a missile flew, for the lit particles of cg_smoke 1 to be pushed
// aside when another missile goes through them: a rocket's flight is one
// straight segment, a grenade's arc a segment every 100 ms.
#define SMOKE_MAX_PATHS 128
#define SMOKE_PATH_LIFE 2600
typedef struct {
    int emitter;
    vec3_t a, b;
    int ta, tb;
    int type;
} smokePath_t;

typedef struct {
    vec3_t origin;
    vec3_t velocity;
    float radius;
    float seed;
    int spawnTime;
    int life;
    int type;
    int emitter;
    float strength;    // muzzle smoke: how dense, 0..1 and over for a build up
    int kind;          // muzzle smoke: SMOKE_MUZZLE_* | SMOKE_MUZZLE_VIEW
} smokeParticle_t;

/*
Muzzle smoke.  The cgame reports every frame where each opening of a gun that
fired lately is (one emitter per opening: both shotgun barrels, the rocket
launcher's two exhaust slits...), which way it points and how long ago the
gun fired.  From that history this file blows a puff out of the opening at
every shot and lets a thin wisp seep out for a moment after it, at fixed
ticks of game time, as lit particles that stay where they were released.  In
cg_smoke 2 the particles carry the fine wisps near the gun and hand their
smoke to the volume once it has spread to the size of a voxel.
*/
#define SMOKE_MAX_MUZZLES 64
#define SMOKE_MUZZLE_HISTORY 48
#define SMOKE_MUZZLE_GAP 12        // ms: closer reports replace the newest one
#define SMOKE_MUZZLE_TICK 25       // ms between the wisp's particles
#define SMOKE_MUZZLE_HANDOFF 450   // ms: age at which cg_smoke 2 moves a particle into the volume
#define SMOKE_MUZZLE_GRID_LIFE 700 // ms a particle lives in cg_smoke 2
#define SMOKE_MUZZLE_VIEW 0x100    // from the first person gun: kept off the crosshair
#define SMOKE_MUZZLE_GRID 0x200    // a particle of cg_smoke 2, which hands its smoke to the volume

enum {
    SMOKE_MUZZLE_NONE,
    SMOKE_MUZZLE_SHOTGUN,
    SMOKE_MUZZLE_MACHINEGUN,
    SMOKE_MUZZLE_HEAVY,        // heavy machinegun and chaingun
    SMOKE_MUZZLE_ROCKET,
    SMOKE_MUZZLE_GRENADE,
    SMOKE_MUZZLE_KINDS
};

typedef struct {
    float burst;        // density of the puff of a shot
    int burstCount;     // its particles
    float burstSpeed;   // how fast they leave the opening, units/s
    float wisp;         // density of the wisp right after the shot
    float wispTau;      // seconds: how fast the wisp dies down
    int window;         // ms after a shot the opening keeps smoking
    float buildUp;      // how much of the last shot's charge a shot keeps (sustained fire)
    float chargeMax;
    float radius;       // of a particle at birth
    float grow;         // radius gained over its life
    int life;           // ms, in cg_smoke 1
} smokeMuzzleKind_t;

static const smokeMuzzleKind_t smokeMuzzleKinds[SMOKE_MUZZLE_KINDS] = {
    {0},
    // shotgun: a heavy puff out of both barrels and long wisps
    {1.0f, 6, 230.0f, 0.55f, 0.55f, 1500, 0.35f, 1.6f, 3.0f, 22.0f, 4200},
    // machinegun: small puffs, the wisps build up while it fires
    {0.45f, 3, 170.0f, 0.22f, 0.40f, 1100, 0.85f, 3.0f, 2.2f, 16.0f, 3400},
    // heavy machinegun, chaingun
    {0.45f, 3, 190.0f, 0.20f, 0.35f, 1100, 0.88f, 3.2f, 2.2f, 17.0f, 3400},
    // rocket launcher: a short puff out of the exhaust slits
    {1.0f, 5, 90.0f, 0.35f, 0.3f, 900, 0.3f, 1.3f, 3.0f, 18.0f, 3400},
    // grenade launcher: a short puff out of the tube
    {0.80f, 4, 150.0f, 0.28f, 0.30f, 800, 0.3f, 1.3f, 3.0f, 18.0f, 3400},
};

typedef struct {
    int time;
    vec3_t origin;
    vec3_t dir;
} smokeMuzzleSample_t;

/*
Shot trails: every shotgun pellet and machinegun bullet leaves a very thin
line of smoke from the gun to where it hit.  A trail is kept as one record
and drawn as a row of lit particles stretched along it, all in closed form
from its age.  Densest at the gun, fading along the path.  A busy fight can
fire hundreds of them: the newest SMOKE_SHOT_BUDGET segments are drawn at
full strength and the older ones beyond fade out, oldest first.
*/
#define SMOKE_MAX_SHOTS 512
#define SMOKE_SHOT_LIFE 3200
#define SMOKE_SHOT_SEGMENT 18.0f
#define SMOKE_SHOT_MAX_SEGMENTS 40     // 720 units of trail at most
#define SMOKE_SHOT_BUDGET 1500
typedef struct {
    vec3_t a, b;
    int time;
    int kind;          // SMOKE_MUZZLE_* | SMOKE_MUZZLE_VIEW
    float strength;
} smokeShot_t;

typedef struct {
    qboolean active;
    int id;
    int kind;            // SMOKE_MUZZLE_* | SMOKE_MUZZLE_VIEW
    float scale;         // density scale from the cgame
    int count;
    smokeMuzzleSample_t hist[SMOKE_MUZZLE_HISTORY];
    int lastShot;        // game time of the newest shot, 0 none
    float charge;        // what the shots so far add up to at lastShot
    int spawned;         // wisp particles are out up to this time
} smokeMuzzle_t;

// explosions and rail shots
typedef struct {
    int type;
    int time;
    vec3_t a, b;
    float radius;
} smokeImpulse_t;

typedef struct {
    float dt;     // s the smoke moves in this step
    float span;   // s of game time it covers (more than dt in a folded catch-up step): what decays
    float time;   // s, its start, for the noise
    int numSources;
    vec4_t sources[SMOKE_MAX_SOURCES * 3];
    int numMovers;
    vec4_t movers[SMOKE_MAX_MOVERS * 3];
    int numImpulses;
    vec4_t impulses[SMOKE_MAX_IMPULSES * 3];
} smokeStep_t;

// the solid world, from the BSP brushes, for the obstacle volume
typedef struct {
    int firstSide, numSides;
    vec3_t mins, maxs;
    int stamp;
} smokeBrush_t;

typedef struct {
    const world_t* world;
    qboolean loaded;
    int numPlanes;
    vec4_t* planes;          // normal, dist
    int numNodes;
    int* nodes;              // plane, child 0, child 1
    int numLeafs;
    int* leafs;              // first leaf brush, count
    int numLeafBrushes;
    int* leafBrushes;
    int numBrushes;
    smokeBrush_t* brushes;   // solid ones keep numSides > 0
    int numSides;
    int* sides;              // plane of each side
    int stamp;
    int* candidates;
    int numCandidates;
} smokeBsp_t;

// an obstacle brick built on the CPU and waiting to be uploaded
#define SMOKE_MAX_PENDING_BRICKS 1024
typedef struct {
    int slot[3];
    byte data[SMOKE_BRICK * SMOKE_BRICK * SMOKE_BRICK];
} smokeBrickUpload_t;

// where smoke was injected lately, so the ray march only covers that
#define SMOKE_BOXES 64
#define SMOKE_BOX_MSEC 100
#define SMOKE_BOX_LIFE 4500
#define SMOKE_BOX_FADE 1500   // smoke that will be outside every box this soon fades out
typedef struct {
    int time;
    vec3_t mins, maxs;
} smokeBox_t;

// uniforms, looked up by name in every program
enum {
    SU_PARTICLEDATA,
    SU_MVP,
    SU_VIEWORIGIN,
    SU_VIEWFORWARD,
    SU_VIEWRIGHT,
    SU_VIEWUP,
    SU_VIEWLEFT,
    SU_GRIDAMBIENT,
    SU_GRIDDIRECTED,
    SU_GRIDDIR,
    SU_GRIDSCALE,
    SU_GRIDOFFSET,
    SU_LIGHTPARAMS,
    SU_SHADOWMAP,
    SU_SHADOWMAP2,
    SU_SHADOWMAP3,
    SU_SHADOWMAP4,
    SU_SHADOWMVP,
    SU_SHADOWMVP2,
    SU_SHADOWMVP3,
    SU_SHADOWMVP4,
    SU_SUNPARAMS,
    SU_SUNDIR,
    SU_SUNCOLOR,
    SU_NUMDLIGHTS,
    SU_DLIGHTS,
    SU_DLIGHTCOLORS,
    SU_SMOKEMAPA,
    SU_SMOKEMAPB,
    SU_SCREENDEPTHMAP,
    SU_VIEWINFO,
    SU_DEPTHRECT,
    SU_SMOKECOLOR,
    SU_SCALAR,
    SU_VELOCITY,
    SU_NOISE,
    SU_OBSTACLE,
    SU_GRIDSIZE,
    SU_GRIDMIN,
    SU_VOXELSIZE,
    SU_SHIFT,
    SU_STEP,
    SU_FORCES,
    SU_CLEAR,
    SU_NUMSOURCES,
    SU_SOURCES,
    SU_VOLUMEMIN,
    SU_VOLUMEINVSIZE,
    SU_MARCHPARAMS,
    SU_MARCHMIN,
    SU_MARCHMAX,
    SU_TEXTUREMAP,
    SU_EFFECTRECT,
    SU_NUMHEADS,
    SU_HEADS,
    SU_BOXMIN,
    SU_BOXMAX,
    SU_OBSTACLEORIGIN,
    SU_CURL,
    SU_PRESSURE,
    SU_INTERACT,
    SU_NUMMOVERS,
    SU_MOVERS,
    SU_NUMIMPULSES,
    SU_IMPULSES,
    SU_LIGHTVOLUME,
    SU_HISTORY,
    SU_INFO,
    SU_PREVVIEWPROJ,
    SU_BLEND,
    SU_ACTIVEMIN,
    SU_ACTIVEMAX,
    SU_COARSE,
    SU_PRESSUREMODE,
    SU_KEEPMIN,
    SU_KEEPMAX,
    SU_OCCUPANCY,
    SU_OCCUPANCYPARAMS,
    SU_TURBULENCE,
    SU_COUNT
};

static const char* smokeUniformNames[SU_COUNT] = {
    "u_ParticleData", "u_ModelViewProjection", "u_ViewOrigin", "u_ViewForward", "u_ViewRight", "u_ViewUp", "u_ViewLeft",
    "u_GridAmbient", "u_GridDirected", "u_GridDir", "u_GridScale", "u_GridOffset", "u_LightParams",
    "u_ShadowMap", "u_ShadowMap2", "u_ShadowMap3", "u_ShadowMap4",
    "u_ShadowMvp", "u_ShadowMvp2", "u_ShadowMvp3", "u_ShadowMvp4",
    "u_SunParams", "u_SunDir", "u_SunColor", "u_NumDlights", "u_Dlights", "u_DlightColors",
    "u_SmokeMapA", "u_SmokeMapB", "u_ScreenDepthMap", "u_ViewInfo", "u_DepthRect", "u_SmokeColor",
    "u_Scalar", "u_Velocity", "u_Noise", "u_Obstacle", "u_GridSize", "u_GridMin", "u_VoxelSize", "u_Shift",
    "u_Step", "u_Forces", "u_Clear", "u_NumSources", "u_Sources",
    "u_VolumeMin", "u_VolumeInvSize", "u_MarchParams", "u_MarchMin", "u_MarchMax", "u_TextureMap", "u_EffectRect", "u_NumHeads", "u_Heads",
    "u_BoxMin", "u_BoxMax", "u_ObstacleOrigin", "u_Curl", "u_Pressure", "u_Interact", "u_NumMovers", "u_Movers",
    "u_NumImpulses", "u_Impulses", "u_LightVolume", "u_History", "u_Info", "u_PrevViewProj", "u_Blend",
    "u_ActiveMin", "u_ActiveMax", "u_Coarse", "u_PressureMode", "u_KeepMin", "u_KeepMax", "u_Occupancy", "u_OccupancyParams", "u_Turbulence"};

typedef struct {
    GLuint program;
    GLint loc[SU_COUNT];
} smokeProgram_t;

// volume quality presets
typedef struct {
    int size[3];      // multiples of SMOKE_BRICK
    float voxel;
    int steps;        // ray march steps
    int stepsTemporal;// with temporal accumulation, which spreads the jitter over frames
    int divisor;      // ray march resolution divisor
    int jacobi;       // pressure iterations per step on the half resolution grid
    int fineJacobi;   // then at full resolution, to put back the small eddies; 0
                      // projects straight from the coarse pressure
    int lightDivisor; // resolution divisor of the light volume
    float history;    // weight of the history in temporal accumulation
} smokeQuality_t;

static const smokeQuality_t smokeQualities[3] = {
    {{96, 96, 48}, 16.0f, 40, 24, 2, 6, 0, 2, 0.85f},
    {{128, 128, 64}, 12.0f, 56, 24, 2, 8, 0, 2, 0.85f},
    {{160, 160, 80}, 10.0f, 80, 48, 1, 12, 3, 1, 0.8f},
};

// the compute passes, see smoke_sim_cp.glsl
enum {
    SP_CLEAR,
    SP_STEP,
    SP_DIVERGENCE,
    SP_JACOBI,
    SP_PROJECT,
    SP_LIGHT,
    SP_RESTRICT,
    SP_JACOBI_COARSE,
    SP_PROLONG,
    SP_OCCUPANCY,
    SP_COUNT
};
static const char* smokePassNames[SP_COUNT] = {"PASS_CLEAR", "PASS_STEP", "PASS_DIVERGENCE", "PASS_JACOBI", "PASS_PROJECT", "PASS_LIGHT",
                                               "PASS_RESTRICT", "PASS_JACOBI_COARSE", "PASS_PROLONG", "PASS_OCCUPANCY"};

// The occupancy volume: the most density a trilinear read can find anywhere
// in a cell of SMOKE_OCC_CELL^3 voxels, so the ray march can hop over the
// cells that hold none.  The grid sizes are multiples of it.
#define SMOKE_OCC_CELL 4

// what the GPU time of a frame is spent on, for r_smokeStats
enum {
    ST_STEP,       // advection and forces, and the occupancy
    ST_PRESSURE,   // divergence, pressure solve, projection
    ST_LIGHT,      // the light volume
    ST_MARCH,
    ST_TEMPORAL,
    ST_UPSAMPLE,   // and the plain composite of cg_smoke 1
    ST_PARTICLES,
    ST_DEPTH,
    ST_COUNT
};
static const char* smokeSectionNames[ST_COUNT] = {"step", "pressure", "light", "march", "temporal", "upsample", "particles", "depth"};

static struct {
    // capability
    int caps;
    qboolean warnedFallback;

    // events added this frame
    smokeEvent_t events[SMOKE_MAX_EVENTS];
    int numEvents;

    // simulation clock (game time, ms)
    int lastTime;
    qboolean timeValid;

    smokeEmitter_t emitters[SMOKE_MAX_EMITTERS];
    smokeEmitter_t movers[SMOKE_MAX_MOVER_SLOTS];      // players and missiles
    smokeImpulse_t impulses[SMOKE_MAX_IMPULSE_SLOTS];  // ring
    int impulseHead;
    smokePath_t paths[SMOKE_MAX_PATHS];                // ring
    int pathHead;
    smokeMuzzle_t muzzles[SMOKE_MAX_MUZZLES];
    smokeShot_t shots[SMOKE_MAX_SHOTS];                // ring
    int shotHead;

    // particles (mode 1)
    smokeParticle_t particles[SMOKE_MAX_PARTICLES];
    int particleHead;    // ring: next slot to write
    int numParticles;    // live ones are the last numParticles written

    // what the back end draws this frame
    int frameMode;
    int frameNumParticles;
    float frameTanX, frameTanY;
    int frameRingDrawn;   // of half the view's field, for culling the particles
    float particleData[SMOKE_MAX_PARTICLES * SMOKE_PARTICLE_TEXELS * 4];
    smokeStep_t steps[SMOKE_MAX_STEPS];
    int frameNumSteps;
    qboolean frameClear;
    int frameShift[3];
    vec3_t frameGridMin;
    float frameStepTime;   // seconds of the first step, wrapped
    qboolean framePending;
    qboolean midScene;     // drawing between the opaque and the blended surfaces
    vec4_t frameHeads[SMOKE_MAX_HEADS];   // missiles in flight: xyz, radius
    int frameNumHeads;
    int frameBoxMin[3], frameBoxMax[3];   // voxels that can hold smoke

    // volume clock
    int simTime;
    qboolean simValid;
    int gridOrigin[3];   // voxel coordinates of the grid corner
    smokeBox_t boxes[SMOKE_BOXES];
    vec3_t frameVolMin, frameVolMax;
    qboolean frameVolEmpty;
    vec3_t frameParticleMin, frameParticleMax;   // the puffs drawn this frame
    qboolean frameParticleEmpty;
    int frameKeepMin[3], frameKeepMax[3];   // voxels still in a box SMOKE_BOX_FADE from now
    int quality;         // index into smokeQualities, -1 none

    // synthetic test trails
    vec3_t testAnchor;
    vec3_t testSide;       // the camera's left when the test trails were set
    int testCount;
    int testLastTime;

    // GL objects
    qboolean glTried;
    qboolean glFailed;
    qboolean volumeTried;
    qboolean volumeFailed;
    smokeProgram_t particleProgram;
    smokeProgram_t marchProgram;
    smokeProgram_t compositeProgram;
    smokeProgram_t simPrograms[SP_COUNT];
    smokeProgram_t temporalProgram;
    smokeProgram_t upsampleProgram;
    smokeProgram_t depthProgram;
    GLuint vao;
    GLuint dataTex;
    image_t* mapA;
    image_t* mapB;
    GLuint velTex[2];
    GLuint scalarTex[2];
    int current;          // which of the pair holds the latest step
    // the part of each of the pair that may hold anything but zeros (empty:
    // min = max), so a step only has to clear what the last one it wrote
    // there left outside the box that can hold smoke now
    int dirtyMin[2][3], dirtyMax[2][3];
    GLuint noiseTex;
    GLuint obstacleTex;    // toroidal, in world voxels; 1x1x1 free until the volume is built
    GLuint emptyTex;       // a free 1x1x1 volume for samplers with nothing to read
    GLuint curlTex;
    int curlShift[3];      // how far the grid moved since the curl was worked out
    GLuint pressureTex[2];
    GLuint lightTex;
    int pressureCurrent;
    GLuint coarsePressureTex[2];   // the pressure solve at half resolution
    GLuint coarseDivTex;           // r: divergence, g: how much of the cell is free
    int coarseCurrent;
    int coarseSize[3];
    GLuint occupancyTex;           // r: the most density in each cell of SMOKE_OCC_CELL voxels
    int occSize[3];

    // obstacle bricks: which world brick each slot of the texture holds
    smokeBsp_t bsp;
    int (*brickKeys)[4];   // x, y, z, valid
    int numBrickSlots;
    int brickDims[3];
    smokeBrickUpload_t* pending;
    int numPending;
    GLuint colorTex;
    FBO_t colorFbo;
    int colorWidth, colorHeight;
    FBO_t sceneColorFbo;           // the scene's colour without its depth, see Smoke_SceneColorOnly
    const image_t* sceneColorImage;

    // the volume's march (colour and depths), and two histories
    GLuint volTex[4];
    FBO_t volFbo[3];
    int volWidth, volHeight;
    int histCurrent;
    qboolean histValid;
    mat4_t prevViewProj;
    vec3_t prevViewOrg;
    int gridSize[3];

    // light grid as 3D textures
    const world_t* gridWorld;
    GLuint gridTex[3];
    vec3_t gridScale;
    vec3_t gridOffset;

    // timing: timestamps between the passes, read back SMOKE_QUERY_FRAMES later
    GLuint queries[SMOKE_QUERY_FRAMES][SMOKE_MAX_MARKS];
    int markSection[SMOKE_QUERY_FRAMES][SMOKE_MAX_MARKS];
    int numMarks[SMOKE_QUERY_FRAMES];
    qboolean timing;
    int queryFrame;
    double statSection[ST_COUNT];
    int statSteps;
    int statFrames;
    double statCpu;        // ms of the CPU in R_SmokeBeginScene
    int statLastPrint;
} smoke;

/*
=============================================================================

Set up

=============================================================================
*/

static void Smoke_DeleteVolumeTargets(void);
static void Smoke_Mark(int section);

static void* Smoke_GetProc(const char* name) {
    return (void*)SDL_GL_GetProcAddress(name);
}

void R_SmokeInit(void) {
    qboolean particles, volume;

    r_smokeCaps = ri.Cvar_Get("r_smokeCaps", "0", CVAR_ROM);
    ri.Cvar_SetDescription(r_smokeCaps, "What missile smoke this renderer can draw: 0 classic only, 1 lit particles, 2 lit particles and volumetric.\nRead only; cg_smoke is clamped to it.");

    r_smokeVolumeQuality = ri.Cvar_Get("r_smokeVolumeQuality", "2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeVolumeQuality, "Quality preset of volumetric smoke (cg_smoke 2), 1 to 3.\n1: 96x96x48 grid of 16 units, 6 pressure iterations, 24 march steps (40 without r_smokeTemporal), half resolution.\n2: 128x128x64 grid of 12 units, 8 pressure iterations, 24 steps (56), half resolution.\n3: 160x160x80 grid of 10 units, 12 pressure iterations, 48 steps (80), full resolution.\nThe pressure is solved and the smoke lit on grids of half the resolution (in 3 the light is full resolution and the pressure is refined at it).");
    ri.Cvar_CheckRange(r_smokeVolumeQuality, 1, 3, qtrue);

    r_smokeOpacity = ri.Cvar_Get("r_smokeOpacity", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeOpacity, "Opacity of lit and volumetric missile smoke (cg_smoke 1 and 2), 0 to 4.");

    r_smokeStats = ri.Cvar_Get("r_smokeStats", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_smokeStats, "1: print the GPU time of lit and volumetric smoke once a second.\n2: also print the smoke clock and trails every frame.\n3: print the GPU time of each pass once a second.");

    r_smokeTestTrails = ri.Cvar_Get("r_smokeTestTrails", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_smokeTestTrails, "Fly this many synthetic rocket trails in front of where the camera was when it was set, to test and time cg_smoke 1 and 2.");
    ri.Cvar_CheckRange(r_smokeTestTrails, 0, 32, qtrue);

    r_smokeTestType = ri.Cvar_Get("r_smokeTestType", "1", CVAR_TEMP);
    ri.Cvar_SetDescription(r_smokeTestType, "What r_smokeTestTrails fly: 1 rockets, 2 grenades, 3 rockets that push the volumetric smoke as missiles do, with a player running back and forth through their trails.");
    ri.Cvar_CheckRange(r_smokeTestType, 1, 3, qtrue);

    r_smokeInteraction = ri.Cvar_Get("r_smokeInteraction", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeInteraction, "How hard players, missiles, explosions and rail shots push volumetric smoke (cg_smoke 2), 0 to 2. 0: they pass through it.\nIn cg_smoke 1, above 0 missiles push the lit puffs aside.");

    r_smokeTurbulence = ri.Cvar_Get("r_smokeTurbulence", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeTurbulence, "Turbulence of volumetric smoke (cg_smoke 2), 0 to 2. 0: as before (default).\nAbove 0: a trail stays tight near the missile and breaks up into eddies as it ages, players leave a swirling wake and missiles a stronger one (both scaled by r_smokeInteraction), and the ray march adds detail finer than the voxels where the smoke swirls. 1 is the intended look, 2 is stormy.");
    ri.Cvar_CheckRange(r_smokeTurbulence, 0, 2, qfalse);

    r_smokeSelfShadow = ri.Cvar_Get("r_smokeSelfShadow", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeSelfShadow, "How much volumetric smoke (cg_smoke 2) shades itself from its light, 0 to 4. 0: lit through.");

    r_smokeTemporal = ri.Cvar_Get("r_smokeTemporal", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeTemporal, "Volumetric smoke (cg_smoke 2): 1 accumulates the ray march over frames, reprojected, and upsamples it to full resolution along depth edges (fewer steps, sharp and steady). 0: one frame, plain upsampling.");

    r_smokeDepth = ri.Cvar_Get("r_smokeDepth", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokeDepth, "Volumetric smoke (cg_smoke 2) writes the depth where it gets half opaque, so sprites, explosions and beams behind it are hidden as much as the smoke hides the scene instead of drawn over it; missile glows stay visible. 0: off (default).\nWith multisampling the depth goes to as many samples as the smoke covers; without, to pixels where it covers at least this much (0 to 1, try 0.8).\nOne depth per pixel: a large blended surface through the cloud (a light shaft) shows a hard line where it crosses it.");
    ri.Cvar_CheckRange(r_smokeDepth, 0, 1, qfalse);

    // read by the client when it seeks a demo
    r_smokePrewarm = ri.Cvar_Get("r_smokePrewarm", "3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokePrewarm, "Seconds of a demo played again before the target of a seek, in short steps, so lit and volumetric missile smoke (cg_smoke 1 and 2) is already there when it gets there, 0 to 5. 0: a seek starts without smoke.");
    ri.Cvar_CheckRange(r_smokePrewarm, 0, 5, qfalse);
    r_smokePrewarmDrawn = ri.Cvar_Get("r_smokePrewarmDrawn", "0.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_smokePrewarmDrawn, "Seconds at the end of the smoke prewarm (r_smokePrewarm) of a demo seek drawn in full, so what builds up over frames (exposure, reflections, the smoke's own history) is settled when the seek lands. The rest only runs the smoke, without drawing: much faster. 5: draw it all (the old, slow prewarm).");
    ri.Cvar_CheckRange(r_smokePrewarmDrawn, 0, 5, qfalse);

    cg_smoke = ri.Cvar_Get("cg_smoke", "0", CVAR_ARCHIVE);

    Com_Memset(&smoke, 0, sizeof(smoke));
    smoke.quality = -1;

    sTexImage3D = (smokeTexImage3D_t)Smoke_GetProc("glTexImage3D");
    sDispatchCompute = (smokeDispatchCompute_t)Smoke_GetProc("glDispatchCompute");
    sBindImageTexture = (smokeBindImageTexture_t)Smoke_GetProc("glBindImageTexture");
    sMemoryBarrier = (smokeMemoryBarrier_t)Smoke_GetProc("glMemoryBarrier");
    sUniform4fv = (smokeUniform4fv_t)Smoke_GetProc("glUniform4fv");
    sUniform3i = (smokeUniform3i_t)Smoke_GetProc("glUniform3i");
    sTexSubImage3D = (smokeTexSubImage3D_t)Smoke_GetProc("glTexSubImage3D");
    sDrawBuffers = (smokeDrawBuffers_t)Smoke_GetProc("glDrawBuffers");
    sQueryCounter = (smokeQueryCounter_t)Smoke_GetProc("glQueryCounter");
    sGetQueryObjectui64v = (smokeGetQueryObjectui64v_t)Smoke_GetProc("glGetQueryObjectui64v");

    particles = glRefConfig.framebufferObject && qglesMajorVersion == 0 && QGL_VERSION_ATLEAST(3, 2) &&
                r_postProcess->integer && sTexImage3D && sUniform4fv && sUniform3i;

    // Compute shaders and image stores: GL 4.3, or the two extensions on
    // older core contexts.  macOS stops at 4.1 and has neither.
    volume = particles && sDispatchCompute && sBindImageTexture && sMemoryBarrier && sTexSubImage3D && sDrawBuffers &&
             (QGL_VERSION_ATLEAST(4, 3) ||
              (SDL_GL_ExtensionSupported("GL_ARB_compute_shader") && SDL_GL_ExtensionSupported("GL_ARB_shader_image_load_store")));

    smoke.caps = volume ? 2 : (particles ? 1 : 0);
    ri.Cvar_Set("r_smokeCaps", va("%i", smoke.caps));
    ri.Printf(PRINT_ALL, "missile smoke: %s\n", volume ? "lit particles and volumetric" : (particles ? "lit particles (no compute shaders, no volumetric)" : "classic only"));
}

static void Smoke_DeleteProgram(smokeProgram_t* p) {
    if (p->program) {
        GL_UseProgram(0);
        qglDeleteProgram(p->program);
    }
    Com_Memset(p, 0, sizeof(*p));
}

static void Smoke_DeleteVolume(void) {
    int i;

    for (i = 0; i < 2; i++) {
        if (smoke.velTex[i])
            qglDeleteTextures(1, &smoke.velTex[i]);
        if (smoke.scalarTex[i])
            qglDeleteTextures(1, &smoke.scalarTex[i]);
        if (smoke.pressureTex[i])
            qglDeleteTextures(1, &smoke.pressureTex[i]);
        if (smoke.coarsePressureTex[i])
            qglDeleteTextures(1, &smoke.coarsePressureTex[i]);
        smoke.velTex[i] = smoke.scalarTex[i] = smoke.pressureTex[i] = smoke.coarsePressureTex[i] = 0;
    }
    if (smoke.coarseDivTex)
        qglDeleteTextures(1, &smoke.coarseDivTex);
    smoke.coarseDivTex = 0;
    if (smoke.occupancyTex)
        qglDeleteTextures(1, &smoke.occupancyTex);
    smoke.occupancyTex = 0;
    if (smoke.curlTex)
        qglDeleteTextures(1, &smoke.curlTex);
    if (smoke.lightTex)
        qglDeleteTextures(1, &smoke.lightTex);
    if (smoke.obstacleTex)
        qglDeleteTextures(1, &smoke.obstacleTex);
    smoke.curlTex = smoke.lightTex = smoke.obstacleTex = 0;
    if (smoke.brickKeys)
        ri.Free(smoke.brickKeys);
    smoke.brickKeys = NULL;
    smoke.numBrickSlots = 0;
    smoke.numPending = 0;
    smoke.quality = -1;
    smoke.simValid = qfalse;
}

static void Smoke_FreeBsp(void) {
    smokeBsp_t* b = &smoke.bsp;

    if (b->planes)
        ri.Free(b->planes);
    if (b->nodes)
        ri.Free(b->nodes);
    if (b->leafs)
        ri.Free(b->leafs);
    if (b->leafBrushes)
        ri.Free(b->leafBrushes);
    if (b->brushes)
        ri.Free(b->brushes);
    if (b->sides)
        ri.Free(b->sides);
    if (b->candidates)
        ri.Free(b->candidates);
    Com_Memset(b, 0, sizeof(*b));
}

void R_SmokeShutdown(void) {
    int i;

    if (glState.currentFBO == &smoke.colorFbo || glState.currentFBO == &smoke.volFbo[0] || glState.currentFBO == &smoke.sceneColorFbo ||
        glState.currentFBO == &smoke.volFbo[1] || glState.currentFBO == &smoke.volFbo[2])
        FBO_Bind(NULL);

    if (smoke.glTried) {
        Smoke_DeleteProgram(&smoke.particleProgram);
        Smoke_DeleteProgram(&smoke.marchProgram);
        Smoke_DeleteProgram(&smoke.compositeProgram);
        Smoke_DeleteProgram(&smoke.temporalProgram);
        Smoke_DeleteProgram(&smoke.upsampleProgram);
        Smoke_DeleteProgram(&smoke.depthProgram);
        for (i = 0; i < SP_COUNT; i++)
            Smoke_DeleteProgram(&smoke.simPrograms[i]);

        if (smoke.vao)
            qglDeleteVertexArrays(1, &smoke.vao);
        if (smoke.dataTex)
            qglDeleteTextures(1, &smoke.dataTex);
        if (smoke.noiseTex)
            qglDeleteTextures(1, &smoke.noiseTex);
        if (smoke.emptyTex)
            qglDeleteTextures(1, &smoke.emptyTex);
        if (smoke.colorTex)
            qglDeleteTextures(1, &smoke.colorTex);
        if (smoke.colorFbo.frameBuffer)
            qglDeleteFramebuffers(1, &smoke.colorFbo.frameBuffer);
        if (smoke.sceneColorFbo.frameBuffer)
            qglDeleteFramebuffers(1, &smoke.sceneColorFbo.frameBuffer);
        Smoke_DeleteVolumeTargets();
        for (i = 0; i < 3; i++) {
            if (smoke.gridTex[i])
                qglDeleteTextures(1, &smoke.gridTex[i]);
        }
        Smoke_DeleteVolume();

        for (i = 0; i < SMOKE_QUERY_FRAMES; i++) {
            if (smoke.queries[i][0])
                qglDeleteQueries(SMOKE_MAX_MARKS, smoke.queries[i]);
        }
    }

    Smoke_FreeBsp();
    if (smoke.pending)
        ri.Free(smoke.pending);
    if (smoke.brickKeys)
        ri.Free(smoke.brickKeys);

    // images belong to the image system and go with it
    Com_Memset(&smoke, 0, sizeof(smoke));
    smoke.quality = -1;

    if (r_smokeCaps)
        ri.Cvar_Set("r_smokeCaps", "0");
}

/*
=============================================================================

GL helpers

=============================================================================
*/

static float Smoke_Hash(int a, int b) {
    unsigned int h = (unsigned int)a * 0x9E3779B1u ^ ((unsigned int)b + 0x7F4A7C15u) * 0x85EBCA77u;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    return (h & 0xFFFFFF) / (float)0x1000000;
}

static void Smoke_BindTexture(int unit, GLenum target, GLuint tex) {
    // units 7 and up are never used by the rest of the renderer, so they
    // need no tracking; in emulated DSA this also keeps the active unit known
    qglBindMultiTextureEXT(GL_TEXTURE0 + unit, target, tex);
}

static GLuint Smoke_NewTexture(GLenum target, GLint filter, GLint wrap) {
    GLuint tex;

    qglGenTextures(1, &tex);
    Smoke_BindTexture(STMU_EDIT, target, tex);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_MIN_FILTER, filter);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_MAG_FILTER, filter);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_S, wrap);
    qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_T, wrap);
    if (target == GL_TEXTURE_3D)
        qglTextureParameteriEXT(tex, target, GL_TEXTURE_WRAP_R, wrap);
    return tex;
}

static void Smoke_Upload3D(GLuint tex, GLint internalFormat, int w, int h, int d, GLenum format, GLenum type, const void* data) {
    Smoke_BindTexture(STMU_EDIT, GL_TEXTURE_3D, tex);
    // glTexImage3D has no DSA form in the loader: point the active unit at
    // the texture for the call.  With real DSA the renderer leaves the
    // active unit at 0, so put it back.
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0 + STMU_EDIT);
    sTexImage3D(GL_TEXTURE_3D, 0, internalFormat, w, h, d, 0, format, type, data);
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0);
}

static GLuint Smoke_CompileShader(GLenum type, const char* header, const char* source, const char* name) {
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
        ri.Printf(PRINT_WARNING, "smoke shader %s failed to compile:\n%s\n", name, log);
        qglDeleteShader(shader);
        return 0;
    }
    return shader;
}

static qboolean Smoke_LinkProgram(smokeProgram_t* p, const char* name, const char* header, const char* vs, const char* fs, const char* cs) {
    GLuint shaders[2];
    int n = 0, i;
    GLint status = 0;

    Com_Memset(p, 0, sizeof(*p));

    if (cs) {
        shaders[n] = Smoke_CompileShader(GL_COMPUTE_SHADER, header, cs, name);
        if (!shaders[n])
            return qfalse;
        n++;
    } else {
        shaders[n] = Smoke_CompileShader(GL_VERTEX_SHADER, header, vs, name);
        if (!shaders[n])
            return qfalse;
        n++;
        shaders[n] = Smoke_CompileShader(GL_FRAGMENT_SHADER, header, fs, name);
        if (!shaders[n]) {
            qglDeleteShader(shaders[0]);
            return qfalse;
        }
        n++;
    }

    p->program = qglCreateProgram();
    for (i = 0; i < n; i++)
        qglAttachShader(p->program, shaders[i]);
    qglLinkProgram(p->program);
    for (i = 0; i < n; i++) {
        qglDetachShader(p->program, shaders[i]);
        qglDeleteShader(shaders[i]);
    }

    qglGetProgramiv(p->program, GL_LINK_STATUS, &status);
    if (!status) {
        char log[4096];
        qglGetProgramInfoLog(p->program, sizeof(log), NULL, log);
        ri.Printf(PRINT_WARNING, "smoke program %s failed to link:\n%s\n", name, log);
        qglDeleteProgram(p->program);
        p->program = 0;
        return qfalse;
    }

    for (i = 0; i < SU_COUNT; i++)
        p->loc[i] = qglGetUniformLocation(p->program, smokeUniformNames[i]);

    return qtrue;
}

static void Smoke_Use(const smokeProgram_t* p) {
    GL_UseProgram(p->program);
}

static void Smoke_SetInt(const smokeProgram_t* p, int u, int v) {
    if (p->loc[u] >= 0)
        qglUniform1i(p->loc[u], v);
}

static void Smoke_SetFloat(const smokeProgram_t* p, int u, float v) {
    if (p->loc[u] >= 0)
        qglUniform1f(p->loc[u], v);
}

static void Smoke_SetVec3(const smokeProgram_t* p, int u, const vec3_t v) {
    if (p->loc[u] >= 0)
        qglUniform3f(p->loc[u], v[0], v[1], v[2]);
}

static void Smoke_SetVec4(const smokeProgram_t* p, int u, float x, float y, float z, float w) {
    if (p->loc[u] >= 0)
        qglUniform4f(p->loc[u], x, y, z, w);
}

static void Smoke_SetVec4Array(const smokeProgram_t* p, int u, const vec4_t* v, int count) {
    if (p->loc[u] >= 0 && count > 0)
        sUniform4fv(p->loc[u], count, (const GLfloat*)v);
}

static void Smoke_SetMat4(const smokeProgram_t* p, int u, const float* m) {
    if (p->loc[u] >= 0)
        qglUniformMatrix4fv(p->loc[u], 1, GL_FALSE, m);
}

static void Smoke_SetIVec3(const smokeProgram_t* p, int u, const int* v) {
    if (p->loc[u] >= 0)
        sUniform3i(p->loc[u], v[0], v[1], v[2]);
}

// Samplers keep fixed units for the life of a program.
static void Smoke_BindSamplers(const smokeProgram_t* p) {
    Smoke_Use(p);
    Smoke_SetInt(p, SU_PARTICLEDATA, STMU_DATA);
    Smoke_SetInt(p, SU_GRIDAMBIENT, STMU_GRID_AMBIENT);
    Smoke_SetInt(p, SU_GRIDDIRECTED, STMU_GRID_DIRECTED);
    Smoke_SetInt(p, SU_GRIDDIR, STMU_GRID_DIR);
    Smoke_SetInt(p, SU_SHADOWMAP, STMU_SHADOW1);
    Smoke_SetInt(p, SU_SHADOWMAP2, STMU_SHADOW2);
    Smoke_SetInt(p, SU_SHADOWMAP3, STMU_SHADOW3);
    Smoke_SetInt(p, SU_SHADOWMAP4, STMU_SHADOW4);
    Smoke_SetInt(p, SU_SMOKEMAPA, STMU_MAP_A);
    Smoke_SetInt(p, SU_SMOKEMAPB, STMU_MAP_B);
    Smoke_SetInt(p, SU_SCREENDEPTHMAP, STMU_DEPTH);
    Smoke_SetInt(p, SU_SCALAR, STMU_SCALAR);
    Smoke_SetInt(p, SU_VELOCITY, STMU_VELOCITY);
    Smoke_SetInt(p, SU_NOISE, STMU_NOISE);
    Smoke_SetInt(p, SU_OBSTACLE, STMU_OBSTACLE);
    Smoke_SetInt(p, SU_TEXTUREMAP, STMU_COLOR);
    Smoke_SetInt(p, SU_CURL, STMU_CURL);
    Smoke_SetInt(p, SU_PRESSURE, STMU_PRESSURE);
    Smoke_SetInt(p, SU_LIGHTVOLUME, STMU_LIGHTVOL);
    Smoke_SetInt(p, SU_HISTORY, STMU_HISTORY);
    Smoke_SetInt(p, SU_INFO, STMU_INFO);
    Smoke_SetInt(p, SU_COARSE, STMU_COARSE);
    Smoke_SetInt(p, SU_OCCUPANCY, STMU_OCCUPANCY);
}

// A soft blob with neutral six way response, used when the flipbooks are
// missing from the game data.
static image_t* Smoke_FallbackMap(const char* name, qboolean isB) {
    byte* data = ri.Hunk_AllocateTempMemory(64 * 64 * 4);
    image_t* image;
    int x, y;

    for (y = 0; y < 64; y++) {
        for (x = 0; x < 64; x++) {
            float dx = (x + 0.5f) / 32.0f - 1.0f;
            float dy = (y + 0.5f) / 32.0f - 1.0f;
            float a = 1.0f - (dx * dx + dy * dy);
            byte* p = data + (y * 64 + x) * 4;

            a = a > 0.0f ? a * a : 0.0f;
            p[0] = p[1] = 160;
            p[2] = isB ? (byte)(a * 255.0f) : 160;
            p[3] = isB ? 255 : 160;
        }
    }
    image = R_CreateImage(name, data, 64, 64, IMGTYPE_COLORALPHA, IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE | IMGFLAG_NOLIGHTSCALE, 0);
    ri.Hunk_FreeTempMemory(data);
    return image;
}

/*
Programs, the particle data texture and the flipbooks.  Built the first
time smoke is drawn, so cg_smoke 0 costs nothing.
*/
static qboolean Smoke_InitGL(void) {
    const char* header = "#version 150\n";
    imgFlags_t flags = IMGFLAG_MIPMAP | IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE | IMGFLAG_NOLIGHTSCALE;
    int i;

    if (smoke.glTried)
        return !smoke.glFailed;
    smoke.glTried = qtrue;

    if (!Smoke_LinkProgram(&smoke.particleProgram, "smoke_particle", header, fallbackShader_smoke_particle_vp, fallbackShader_smoke_particle_fp, NULL) ||
        !Smoke_LinkProgram(&smoke.compositeProgram, "smoke_composite", header, fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_composite_fp, NULL)) {
        smoke.glFailed = qtrue;
        smoke.caps = 0;
        ri.Cvar_Set("r_smokeCaps", "0");
        ri.Printf(PRINT_WARNING, "missile smoke shaders failed: using classic smoke\n");
        return qfalse;
    }
    Smoke_BindSamplers(&smoke.particleProgram);
    Smoke_BindSamplers(&smoke.compositeProgram);

    qglGenVertexArrays(1, &smoke.vao);

    smoke.dataTex = Smoke_NewTexture(GL_TEXTURE_2D, GL_NEAREST, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(smoke.dataTex, GL_TEXTURE_2D, 0, GL_RGBA32F, SMOKE_PARTICLE_TEXELS, SMOKE_MAX_PARTICLES, 0, GL_RGBA, GL_FLOAT, NULL);

    smoke.mapA = R_FindImageFile("gfx/smoke/smoke6a", IMGTYPE_COLORALPHA, flags);
    smoke.mapB = R_FindImageFile("gfx/smoke/smoke6b", IMGTYPE_COLORALPHA, flags);
    if (!smoke.mapA || !smoke.mapB) {
        ri.Printf(PRINT_WARNING, "gfx/smoke flipbooks missing: lit smoke uses plain blobs\n");
        smoke.mapA = Smoke_FallbackMap("*smoke6a", qfalse);
        smoke.mapB = Smoke_FallbackMap("*smoke6b", qtrue);
    }

    if (sQueryCounter && sGetQueryObjectui64v) {
        // timestamps can exist as an entry point and still count nothing:
        // Apple's OpenGL reports 0 bits for GL_TIMESTAMP, and r_smokeStats
        // would then print 0 ms
        typedef void(APIENTRY * getQueryiv_t)(GLenum, GLenum, GLint*);
        getQueryiv_t getQueryiv = (getQueryiv_t)Smoke_GetProc("glGetQueryiv");
        GLint bits = 0;

        if (getQueryiv)
            getQueryiv(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
        if (bits > 0) {
            for (i = 0; i < SMOKE_QUERY_FRAMES; i++)
                qglGenQueries(SMOKE_MAX_MARKS, smoke.queries[i]);
        } else {
            ri.Printf(PRINT_DEVELOPER, "smoke: no GPU timestamps on this driver, r_smokeStats shows no GPU time\n");
        }
    }

    return qtrue;
}

/*
The compute programs, the tiling noise and the grid textures.  Rebuilt when
r_smokeVolumeQuality changes.
*/
static qboolean Smoke_InitVolume(void) {
    int q = r_smokeVolumeQuality->integer - 1;
    const smokeQuality_t* sq;
    int i, j, n;
    byte* noise;
    byte zero = 0;

    if (smoke.volumeFailed)
        return qfalse;

    if (!smoke.volumeTried) {
        smoke.volumeTried = qtrue;
        for (i = 0; i < SP_COUNT; i++) {
            char header[1024];
            int len = 0;

            len += Com_sprintf(header + len, sizeof(header) - len, "#version 430\n");
            for (j = 0; j < SP_COUNT; j++)
                len += Com_sprintf(header + len, sizeof(header) - len, "#define %s %i\n", smokePassNames[j], j);
            len += Com_sprintf(header + len, sizeof(header) - len, "#define SMOKE_OCC_CELL %i\n", SMOKE_OCC_CELL);
            Com_sprintf(header + len, sizeof(header) - len, "#define PASS %i\n", i);

            if (!Smoke_LinkProgram(&smoke.simPrograms[i], va("smoke_sim %s", smokePassNames[i]), header, NULL, NULL, fallbackShader_smoke_sim_cp)) {
                smoke.volumeFailed = qtrue;
                smoke.caps = 1;
                ri.Cvar_Set("r_smokeCaps", "1");
                ri.Printf(PRINT_WARNING, "volumetric smoke compute shader failed: cg_smoke 2 falls back to lit particles\n");
                return qfalse;
            }
            Smoke_BindSamplers(&smoke.simPrograms[i]);
        }

        {
            static const char* passHeader = "#version 430\n#define PASS_COMPOSITE 0\n#define PASS_TEMPORAL 1\n#define PASS_UPSAMPLE 2\n#define PASS_DEPTH 3\n";
            if (!Smoke_LinkProgram(&smoke.marchProgram, "smoke_march", "#version 430\n", fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_march_fp, NULL) ||
                !Smoke_LinkProgram(&smoke.temporalProgram, "smoke_temporal", va("%s#define PASS 1\n", passHeader), fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_composite_fp, NULL) ||
                !Smoke_LinkProgram(&smoke.upsampleProgram, "smoke_upsample", va("%s#define PASS 2\n", passHeader), fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_composite_fp, NULL) ||
                !Smoke_LinkProgram(&smoke.depthProgram, "smoke_depth", va("%s#define PASS 3\n", passHeader), fallbackShader_smoke_fullscreen_vp, fallbackShader_smoke_composite_fp, NULL)) {
                smoke.volumeFailed = qtrue;
                smoke.caps = 1;
                ri.Cvar_Set("r_smokeCaps", "1");
                ri.Printf(PRINT_WARNING, "volumetric smoke shaders failed: cg_smoke 2 falls back to lit particles\n");
                return qfalse;
            }
            Smoke_BindSamplers(&smoke.marchProgram);
            Smoke_BindSamplers(&smoke.temporalProgram);
            Smoke_BindSamplers(&smoke.upsampleProgram);
            Smoke_BindSamplers(&smoke.depthProgram);
        }

        // value noise lattice: trilinear filtering of random texels, from a
        // fixed seed so every run gets the same smoke
        noise = ri.Hunk_AllocateTempMemory(32 * 32 * 32 * 4);
        for (i = 0; i < 32 * 32 * 32 * 4; i++)
            noise[i] = (byte)(Smoke_Hash(i, 0x5EED) * 256.0f);
        smoke.noiseTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_REPEAT);
        Smoke_Upload3D(smoke.noiseTex, GL_RGBA8, 32, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, noise);
        ri.Hunk_FreeTempMemory(noise);

        smoke.emptyTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.emptyTex, GL_R8, 1, 1, 1, GL_RED, GL_UNSIGNED_BYTE, &zero);

        smoke.pending = ri.Malloc(sizeof(smokeBrickUpload_t) * SMOKE_MAX_PENDING_BRICKS);
    }

    q = (int)Com_Clamp(0, 2, q);
    if (smoke.quality == q)
        return qtrue;

    Smoke_DeleteVolume();
    sq = &smokeQualities[q];

    for (i = 0; i < 2; i++) {
        VectorClear(smoke.dirtyMin[i]);
        VectorCopy(sq->size, smoke.dirtyMax[i]);
        smoke.velTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_BORDER);
        Smoke_Upload3D(smoke.velTex[i], GL_RGBA16F, sq->size[0], sq->size[1], sq->size[2], GL_RGBA, GL_HALF_FLOAT, NULL);
        smoke.scalarTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_BORDER);
        Smoke_Upload3D(smoke.scalarTex[i], GL_RG16F, sq->size[0], sq->size[1], sq->size[2], GL_RG, GL_HALF_FLOAT, NULL);
        smoke.pressureTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.pressureTex[i], GL_R16F, sq->size[0], sq->size[1], sq->size[2], GL_RED, GL_HALF_FLOAT, NULL);
        // filtered: the full resolution grid reads it back trilinearly
    }
    // the coarse grid starts at rest: it is warm started from the last step
    n = (sq->size[0] / 2) * (sq->size[1] / 2) * (sq->size[2] / 2);
    noise = ri.Hunk_AllocateTempMemory(n * 4);
    Com_Memset(noise, 0, n * 4);
    for (i = 0; i < 2; i++) {
        smoke.coarsePressureTex[i] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.coarsePressureTex[i], GL_R16F, sq->size[0] / 2, sq->size[1] / 2, sq->size[2] / 2, GL_RED, GL_HALF_FLOAT, noise);
    }
    smoke.coarseDivTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_CLAMP_TO_EDGE);
    Smoke_Upload3D(smoke.coarseDivTex, GL_RG16F, sq->size[0] / 2, sq->size[1] / 2, sq->size[2] / 2, GL_RG, GL_HALF_FLOAT, noise);
    ri.Hunk_FreeTempMemory(noise);
    // empty until the first step writes the grid and its cells are rebuilt
    for (i = 0; i < 3; i++)
        smoke.occSize[i] = sq->size[i] / SMOKE_OCC_CELL;
    n = smoke.occSize[0] * smoke.occSize[1] * smoke.occSize[2];
    noise = ri.Hunk_AllocateTempMemory(n * 2);
    Com_Memset(noise, 0, n * 2);
    smoke.occupancyTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_CLAMP_TO_EDGE);
    Smoke_Upload3D(smoke.occupancyTex, GL_R16F, smoke.occSize[0], smoke.occSize[1], smoke.occSize[2], GL_RED, GL_HALF_FLOAT, noise);
    ri.Hunk_FreeTempMemory(noise);
    for (i = 0; i < 3; i++)
        smoke.coarseSize[i] = sq->size[i] / 2;
    smoke.curlTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);   // filtered for the light volume's swirl
    Smoke_Upload3D(smoke.curlTex, GL_RGBA16F, sq->size[0], sq->size[1], sq->size[2], GL_RGBA, GL_HALF_FLOAT, NULL);
    // light changes slowly across the cloud: it can be coarser than the grid
    smoke.lightTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
    Smoke_Upload3D(smoke.lightTex, GL_RGBA16F, sq->size[0] / sq->lightDivisor, sq->size[1] / sq->lightDivisor, sq->size[2] / sq->lightDivisor,
                   GL_RGBA, GL_HALF_FLOAT, NULL);

    // the solid world, filled in brick by brick as the grid moves
    n = sq->size[0] * sq->size[1] * sq->size[2];
    noise = ri.Hunk_AllocateTempMemory(n);
    Com_Memset(noise, 0, n);
    smoke.obstacleTex = Smoke_NewTexture(GL_TEXTURE_3D, GL_NEAREST, GL_REPEAT);
    Smoke_Upload3D(smoke.obstacleTex, GL_R8, sq->size[0], sq->size[1], sq->size[2], GL_RED, GL_UNSIGNED_BYTE, noise);
    ri.Hunk_FreeTempMemory(noise);

    for (i = 0; i < 3; i++)
        smoke.brickDims[i] = sq->size[i] / SMOKE_BRICK;
    smoke.numBrickSlots = smoke.brickDims[0] * smoke.brickDims[1] * smoke.brickDims[2];
    smoke.brickKeys = ri.Malloc(sizeof(smoke.brickKeys[0]) * smoke.numBrickSlots);
    Com_Memset(smoke.brickKeys, 0, sizeof(smoke.brickKeys[0]) * smoke.numBrickSlots);
    smoke.numPending = 0;

    VectorCopy(sq->size, smoke.gridSize);
    smoke.quality = q;
    smoke.simValid = qfalse;
    return qtrue;
}

/*
The light grid of the map as three 3D textures: ambient, directed colour and
direction.  Cells inside solids hold no light; they borrow from their lit
neighbours so filtering does not drag black into the smoke near walls.
*/
static void Smoke_BuildLightGrid(void) {
    const world_t* w = tr.world;
    int bx, by, bz, n, i, j, pass;
    float *amb, *dir, *col;
    byte* valid;
    byte* dirBytes;
    uint16_t* half;

    if (smoke.gridWorld == w)
        return;

    for (i = 0; i < 3; i++) {
        if (smoke.gridTex[i])
            qglDeleteTextures(1, &smoke.gridTex[i]);
        smoke.gridTex[i] = 0;
    }
    smoke.gridWorld = w;

    if (!w || !w->lightGridData)
        return;

    bx = w->lightGridBounds[0];
    by = w->lightGridBounds[1];
    bz = w->lightGridBounds[2];
    n = bx * by * bz;
    if (n <= 0)
        return;

    amb = ri.Malloc(sizeof(float) * 3 * n);
    col = ri.Malloc(sizeof(float) * 3 * n);
    dir = ri.Malloc(sizeof(float) * 3 * n);
    valid = ri.Malloc(n);

    for (i = 0; i < n; i++) {
        const byte* data = w->lightGridData + i * 8;
        int lat = data[7] * (FUNCTABLE_SIZE / 256);
        int lng = data[6] * (FUNCTABLE_SIZE / 256);
        float c[6];

        // an HDR grid when the map has one, else the bytes of the BSP
        for (j = 0; j < 6; j++)
            c[j] = w->lightGrid16 ? w->lightGrid16[i * 6 + j] / 257.0f : data[j];

        valid[i] = (c[0] + c[1] + c[2] + c[3] + c[4] + c[5]) > 0.0f;
        // the same scaling models get (R_SetupEntityLighting), so smoke
        // sits in the light like a player standing there
        for (j = 0; j < 3; j++) {
            float a = c[j] * r_ambientScale->value + tr.identityLight * 32.0f;
            amb[i * 3 + j] = MIN(a, tr.identityLightByte) / 255.0f;
            col[i * 3 + j] = c[3 + j] * r_directedScale->value / 255.0f;
        }
        dir[i * 3 + 0] = tr.sinTable[(lat + (FUNCTABLE_SIZE / 4)) & FUNCTABLE_MASK] * tr.sinTable[lng];
        dir[i * 3 + 1] = tr.sinTable[lat] * tr.sinTable[lng];
        dir[i * 3 + 2] = tr.sinTable[(lng + (FUNCTABLE_SIZE / 4)) & FUNCTABLE_MASK];
    }

    // grow lit cells into solid ones, a few cells deep
    for (pass = 0; pass < 3; pass++) {
        byte* next = ri.Malloc(n);
        Com_Memcpy(next, valid, n);
        for (i = 0; i < n; i++) {
            int x = i % bx, y = (i / bx) % by, z = i / (bx * by);
            int k, count = 0;
            static const int offs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            vec3_t a = {0, 0, 0}, c = {0, 0, 0}, d = {0, 0, 0};

            if (valid[i])
                continue;
            for (k = 0; k < 6; k++) {
                int nx = x + offs[k][0], ny = y + offs[k][1], nz = z + offs[k][2], ni;
                if (nx < 0 || ny < 0 || nz < 0 || nx >= bx || ny >= by || nz >= bz)
                    continue;
                ni = nx + ny * bx + nz * bx * by;
                if (!valid[ni])
                    continue;
                VectorAdd(a, &amb[ni * 3], a);
                VectorAdd(c, &col[ni * 3], c);
                VectorAdd(d, &dir[ni * 3], d);
                count++;
            }
            if (count) {
                VectorScale(a, 1.0f / count, &amb[i * 3]);
                VectorScale(c, 1.0f / count, &col[i * 3]);
                VectorNormalize2(d, &dir[i * 3]);
                next[i] = 1;
            }
        }
        Com_Memcpy(valid, next, n);
        ri.Free(next);
    }

    half = ri.Malloc(sizeof(uint16_t) * 4 * n);
    dirBytes = ri.Malloc(4 * n);

    for (pass = 0; pass < 2; pass++) {
        const float* src = pass ? col : amb;
        for (i = 0; i < n; i++) {
            for (j = 0; j < 3; j++)
                half[i * 4 + j] = FloatToHalf(src[i * 3 + j]);
            half[i * 4 + 3] = FloatToHalf(1.0f);
        }
        smoke.gridTex[pass] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
        Smoke_Upload3D(smoke.gridTex[pass], GL_RGBA16F, bx, by, bz, GL_RGBA, GL_HALF_FLOAT, half);
    }
    for (i = 0; i < n; i++) {
        for (j = 0; j < 3; j++)
            dirBytes[i * 4 + j] = (byte)Com_Clamp(0, 255, (dir[i * 3 + j] * 0.5f + 0.5f) * 255.0f + 0.5f);
        dirBytes[i * 4 + 3] = 255;
    }
    smoke.gridTex[2] = Smoke_NewTexture(GL_TEXTURE_3D, GL_LINEAR, GL_CLAMP_TO_EDGE);
    Smoke_Upload3D(smoke.gridTex[2], GL_RGBA8, bx, by, bz, GL_RGBA, GL_UNSIGNED_BYTE, dirBytes);

    // texture coordinate of a world point: cell centres sit on texel centres
    for (i = 0; i < 3; i++) {
        smoke.gridScale[i] = w->lightGridInverseSize[i] / w->lightGridBounds[i];
        smoke.gridOffset[i] = (0.5f - w->lightGridOrigin[i] * w->lightGridInverseSize[i]) / w->lightGridBounds[i];
    }

    ri.Free(amb);
    ri.Free(col);
    ri.Free(dir);
    ri.Free(valid);
    ri.Free(half);
    ri.Free(dirBytes);
}

static qboolean Smoke_EnsureColorTarget(int divisor) {
    int w = glConfig.vidWidth / divisor;
    int h = glConfig.vidHeight / divisor;
    GLenum status;

    if (smoke.colorTex && smoke.colorWidth == w && smoke.colorHeight == h)
        return qtrue;

    if (glState.currentFBO == &smoke.colorFbo)
        FBO_Bind(NULL);
    if (smoke.colorTex)
        qglDeleteTextures(1, &smoke.colorTex);
    if (smoke.colorFbo.frameBuffer)
        qglDeleteFramebuffers(1, &smoke.colorFbo.frameBuffer);
    Com_Memset(&smoke.colorFbo, 0, sizeof(smoke.colorFbo));

    smoke.colorTex = Smoke_NewTexture(GL_TEXTURE_2D, GL_LINEAR, GL_CLAMP_TO_EDGE);
    qglTextureImage2DEXT(smoke.colorTex, GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);

    // a private FBO_t, outside tr.fbos, so FBO_Bind keeps its bookkeeping
    Q_strncpyz(smoke.colorFbo.name, "_smoke", sizeof(smoke.colorFbo.name));
    smoke.colorFbo.index = -1;
    smoke.colorFbo.width = w;
    smoke.colorFbo.height = h;
    qglGenFramebuffers(1, &smoke.colorFbo.frameBuffer);
    qglNamedFramebufferTexture2DEXT(smoke.colorFbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, smoke.colorTex, 0);
    status = qglCheckNamedFramebufferStatusEXT(smoke.colorFbo.frameBuffer, GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        ri.Printf(PRINT_WARNING, "smoke target incomplete (0x%x)\n", status);
        return qfalse;
    }

    smoke.colorWidth = w;
    smoke.colorHeight = h;
    return qtrue;
}

static void Smoke_DeleteVolumeTargets(void) {
    int i;

    for (i = 0; i < 3; i++) {
        if (glState.currentFBO == &smoke.volFbo[i])
            FBO_Bind(NULL);
        if (smoke.volFbo[i].frameBuffer)
            qglDeleteFramebuffers(1, &smoke.volFbo[i].frameBuffer);
        Com_Memset(&smoke.volFbo[i], 0, sizeof(smoke.volFbo[i]));
    }
    for (i = 0; i < 4; i++) {
        if (smoke.volTex[i])
            qglDeleteTextures(1, &smoke.volTex[i]);
        smoke.volTex[i] = 0;
    }
    smoke.volWidth = smoke.volHeight = 0;
    smoke.histValid = qfalse;
}

/*
The ray march writes its colour and its depths (scene, smoke) to two
targets; temporal accumulation ping-pongs between two histories.
*/
static qboolean Smoke_EnsureVolumeTargets(int divisor) {
    static const GLenum two[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT0 + 1};
    int w = glConfig.vidWidth / divisor;
    int h = glConfig.vidHeight / divisor;
    int i;

    if (smoke.volTex[0] && smoke.volWidth == w && smoke.volHeight == h)
        return qtrue;

    Smoke_DeleteVolumeTargets();

    for (i = 0; i < 4; i++) {
        // 1 holds depths: scene, smoke, where the smoke gets half opaque
        smoke.volTex[i] = Smoke_NewTexture(GL_TEXTURE_2D, i == 1 ? GL_NEAREST : GL_LINEAR, GL_CLAMP_TO_EDGE);
        qglTextureImage2DEXT(smoke.volTex[i], GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    }

    for (i = 0; i < 3; i++) {
        FBO_t* f = &smoke.volFbo[i];
        GLenum status;

        Q_strncpyz(f->name, va("_smokeVol%i", i), sizeof(f->name));
        f->index = -1;
        f->width = w;
        f->height = h;
        qglGenFramebuffers(1, &f->frameBuffer);
        // 0: march colour + depths, 1 and 2: histories
        qglNamedFramebufferTexture2DEXT(f->frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, smoke.volTex[i == 0 ? 0 : i + 1], 0);
        if (i == 0) {
            qglNamedFramebufferTexture2DEXT(f->frameBuffer, GL_COLOR_ATTACHMENT0 + 1, GL_TEXTURE_2D, smoke.volTex[1], 0);
            FBO_Bind(f);
            sDrawBuffers(2, two);
        }
        status = qglCheckNamedFramebufferStatusEXT(f->frameBuffer, GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE) {
            ri.Printf(PRINT_WARNING, "smoke volume target incomplete (0x%x)\n", status);
            Smoke_DeleteVolumeTargets();
            return qfalse;
        }
    }

    smoke.volWidth = w;
    smoke.volHeight = h;
    smoke.histValid = qfalse;
    return qtrue;
}

/*
=============================================================================

The solid world as an obstacle volume

The brushes of the BSP, read back from the map file (the renderer keeps only
what it draws).  A voxel is solid when its centre lies inside a solid brush
grown by half a voxel, so walls thinner than a voxel still stop the smoke.
The volume is a toroidal 3D texture in world voxel coordinates: as the grid
follows the camera, only the bricks of 8x8x8 voxels that come into it are
built, those around the smoke at once and the rest a few per frame.

=============================================================================
*/

static const void* Smoke_Lump(const byte* data, int size, const dheader_t* h, int lump, int elemSize, int* count) {
    int ofs = LittleLong(h->lumps[lump].fileofs);
    int len = LittleLong(h->lumps[lump].filelen);

    *count = 0;
    if (ofs < 0 || len < 0 || ofs > size || len > size - ofs || len % elemSize)
        return NULL;
    *count = len / elemSize;
    return data + ofs;
}

static qboolean Smoke_LoadBsp(void) {
    smokeBsp_t* b = &smoke.bsp;
    const world_t* w = tr.world;
    const dheader_t* h;
    const dplane_t* planes;
    const dnode_t* nodes;
    const dleaf_t* leafs;
    const int* leafBrushes;
    const dbrush_t* brushes;
    const dbrushside_t* sides;
    const dshader_t* shaders;
    int numShaders, i, j;
    void* buf;
    long size;

    if (b->world == w)
        return b->loaded;
    Smoke_FreeBsp();
    b->world = w;
    if (!w)
        return qfalse;

    size = ri.FS_ReadFile(w->name, &buf);
    if (!buf || size < (long)sizeof(dheader_t)) {
        if (buf)
            ri.FS_FreeFile(buf);
        ri.Printf(PRINT_DEVELOPER, "smoke: no brushes from %s, smoke ignores walls\n", w->name);
        return qfalse;
    }
    h = buf;

    planes = Smoke_Lump(buf, size, h, LUMP_PLANES, sizeof(dplane_t), &b->numPlanes);
    nodes = Smoke_Lump(buf, size, h, LUMP_NODES, sizeof(dnode_t), &b->numNodes);
    leafs = Smoke_Lump(buf, size, h, LUMP_LEAFS, sizeof(dleaf_t), &b->numLeafs);
    leafBrushes = Smoke_Lump(buf, size, h, LUMP_LEAFBRUSHES, sizeof(int), &b->numLeafBrushes);
    brushes = Smoke_Lump(buf, size, h, LUMP_BRUSHES, sizeof(dbrush_t), &b->numBrushes);
    sides = Smoke_Lump(buf, size, h, LUMP_BRUSHSIDES, sizeof(dbrushside_t), &b->numSides);
    shaders = Smoke_Lump(buf, size, h, LUMP_SHADERS, sizeof(dshader_t), &numShaders);

    if (!planes || !nodes || !leafs || !leafBrushes || !brushes || !sides || !shaders || !b->numNodes || !b->numLeafs) {
        ri.FS_FreeFile(buf);
        b->numPlanes = b->numNodes = b->numLeafs = b->numLeafBrushes = b->numBrushes = b->numSides = 0;
        return qfalse;
    }

    b->planes = ri.Malloc(sizeof(vec4_t) * b->numPlanes);
    for (i = 0; i < b->numPlanes; i++) {
        for (j = 0; j < 3; j++)
            b->planes[i][j] = LittleFloat(planes[i].normal[j]);
        b->planes[i][3] = LittleFloat(planes[i].dist);
    }

    b->nodes = ri.Malloc(sizeof(int) * 3 * b->numNodes);
    for (i = 0; i < b->numNodes; i++) {
        b->nodes[i * 3 + 0] = LittleLong(nodes[i].planeNum);
        if ((unsigned)b->nodes[i * 3] >= (unsigned)b->numPlanes)
            b->nodes[i * 3] = 0;
        for (j = 1; j <= 2; j++) {
            int child = LittleLong(nodes[i].children[j - 1]);
            // a tree only points down: anything else (a damaged map) ends
            // in a leaf that does not exist, so walks always finish
            if (child >= 0 ? (child <= i || child >= b->numNodes) : (child < -b->numLeafs))
                child = -1 - b->numLeafs;
            b->nodes[i * 3 + j] = child;
        }
    }

    b->leafs = ri.Malloc(sizeof(int) * 2 * b->numLeafs);
    for (i = 0; i < b->numLeafs; i++) {
        int first = LittleLong(leafs[i].firstLeafBrush);
        int num = LittleLong(leafs[i].numLeafBrushes);
        if (first < 0 || num < 0 || first > b->numLeafBrushes || num > b->numLeafBrushes - first)
            first = num = 0;
        b->leafs[i * 2 + 0] = first;
        b->leafs[i * 2 + 1] = num;
    }

    b->leafBrushes = ri.Malloc(sizeof(int) * MAX(1, b->numLeafBrushes));
    for (i = 0; i < b->numLeafBrushes; i++)
        b->leafBrushes[i] = LittleLong(leafBrushes[i]);

    b->sides = ri.Malloc(sizeof(int) * MAX(1, b->numSides));
    for (i = 0; i < b->numSides; i++) {
        b->sides[i] = LittleLong(sides[i].planeNum);
        if ((unsigned)b->sides[i] >= (unsigned)b->numPlanes)
            b->sides[i] = 0;
    }

    b->brushes = ri.Malloc(sizeof(smokeBrush_t) * MAX(1, b->numBrushes));
    for (i = 0; i < b->numBrushes; i++) {
        smokeBrush_t* br = &b->brushes[i];
        int shader = LittleLong(brushes[i].shaderNum);
        int first = LittleLong(brushes[i].firstSide);
        int num = LittleLong(brushes[i].numSides);

        Com_Memset(br, 0, sizeof(*br));
        if (shader < 0 || shader >= numShaders || !(LittleLong(shaders[shader].contentFlags) & CONTENTS_SOLID))
            continue;
        // the first six sides of a brush are its axial bounds
        if (first < 0 || num < 6 || first > b->numSides || num > b->numSides - first)
            continue;
        br->firstSide = first;
        br->numSides = num;
        br->mins[0] = -b->planes[b->sides[first + 0]][3];
        br->maxs[0] = b->planes[b->sides[first + 1]][3];
        br->mins[1] = -b->planes[b->sides[first + 2]][3];
        br->maxs[1] = b->planes[b->sides[first + 3]][3];
        br->mins[2] = -b->planes[b->sides[first + 4]][3];
        br->maxs[2] = b->planes[b->sides[first + 5]][3];
    }

    b->candidates = ri.Malloc(sizeof(int) * MAX(1, b->numBrushes));
    ri.FS_FreeFile(buf);
    b->loaded = qtrue;
    return qtrue;
}

// the solid brushes in the leaves a box touches
static void Smoke_BoxBrushes(int node, const vec3_t mins, const vec3_t maxs) {
    smokeBsp_t* b = &smoke.bsp;

    while (node >= 0) {
        const int* n;
        const float* pl;
        float c, r;

        if (node >= b->numNodes)
            return;
        n = &b->nodes[node * 3];
        pl = b->planes[n[0]];
        c = (pl[0] * (mins[0] + maxs[0]) + pl[1] * (mins[1] + maxs[1]) + pl[2] * (mins[2] + maxs[2])) * 0.5f - pl[3];
        r = (fabs(pl[0]) * (maxs[0] - mins[0]) + fabs(pl[1]) * (maxs[1] - mins[1]) + fabs(pl[2]) * (maxs[2] - mins[2])) * 0.5f;
        if (c > r)
            node = n[1];
        else if (c < -r)
            node = n[2];
        else {
            Smoke_BoxBrushes(n[1], mins, maxs);
            node = n[2];
        }
    }

    {
        int leaf = -1 - node, i;
        if (leaf >= b->numLeafs)
            return;
        for (i = 0; i < b->leafs[leaf * 2 + 1]; i++) {
            int bi = b->leafBrushes[b->leafs[leaf * 2] + i];
            smokeBrush_t* br;
            if ((unsigned)bi >= (unsigned)b->numBrushes)
                continue;
            br = &b->brushes[bi];
            if (!br->numSides || br->stamp == b->stamp)
                continue;
            br->stamp = b->stamp;
            if (br->mins[0] > maxs[0] || br->mins[1] > maxs[1] || br->mins[2] > maxs[2] ||
                br->maxs[0] < mins[0] || br->maxs[1] < mins[1] || br->maxs[2] < mins[2])
                continue;
            b->candidates[b->numCandidates++] = bi;
        }
    }
}

// Fills one brick; returns qfalse when it holds nothing solid.
static qboolean Smoke_BuildBrick(const int wb[3], float voxel, byte* out) {
    smokeBsp_t* b = &smoke.bsp;
    float grow = voxel * 0.5f;
    vec3_t mins, maxs;
    int i, x, y, z;
    qboolean any = qfalse;

    for (i = 0; i < 3; i++) {
        mins[i] = wb[i] * SMOKE_BRICK * voxel - grow;
        maxs[i] = (wb[i] + 1) * SMOKE_BRICK * voxel + grow;
    }
    b->stamp++;
    b->numCandidates = 0;
    Smoke_BoxBrushes(0, mins, maxs);

    Com_Memset(out, 0, SMOKE_BRICK * SMOKE_BRICK * SMOKE_BRICK);
    if (!b->numCandidates)
        return qfalse;

    for (z = 0; z < SMOKE_BRICK; z++) {
        for (y = 0; y < SMOKE_BRICK; y++) {
            for (x = 0; x < SMOKE_BRICK; x++) {
                vec3_t p;
                int c;

                p[0] = (wb[0] * SMOKE_BRICK + x + 0.5f) * voxel;
                p[1] = (wb[1] * SMOKE_BRICK + y + 0.5f) * voxel;
                p[2] = (wb[2] * SMOKE_BRICK + z + 0.5f) * voxel;

                for (c = 0; c < b->numCandidates; c++) {
                    const smokeBrush_t* br = &b->brushes[b->candidates[c]];
                    int k;

                    if (p[0] < br->mins[0] - grow || p[1] < br->mins[1] - grow || p[2] < br->mins[2] - grow ||
                        p[0] > br->maxs[0] + grow || p[1] > br->maxs[1] + grow || p[2] > br->maxs[2] + grow)
                        continue;
                    for (k = 6; k < br->numSides; k++) {
                        const float* pl = b->planes[b->sides[br->firstSide + k]];
                        if (DotProduct(pl, p) - pl[3] > grow)
                            break;
                    }
                    if (k == br->numSides) {
                        out[(z * SMOKE_BRICK + y) * SMOKE_BRICK + x] = 255;
                        any = qtrue;
                        break;
                    }
                }
            }
        }
    }
    return any;
}

static int Smoke_Mod(int a, int n) {
    int m = a % n;
    return m < 0 ? m + n : m;
}

/*
Brings the obstacle bricks of the grid up to date.  Bricks that overlap where
smoke can be are built at once, so the smoke never flows through a wall that
was not there yet; the rest a few per frame.
*/
static void Smoke_UpdateObstacles(const int gridOrigin[3], float voxel, const vec3_t activeMin, const vec3_t activeMax, qboolean activeEmpty) {
    int base[3], pass, budget = SMOKE_BRICKS_PER_FRAME;
    int i, x, y, z;

    if (!smoke.brickKeys || !smoke.pending)
        return;
    if (smoke.bsp.world != tr.world) {
        Com_Memset(smoke.brickKeys, 0, sizeof(smoke.brickKeys[0]) * smoke.numBrickSlots);
        smoke.numPending = 0;
    }
    if (!Smoke_LoadBsp())
        return;

    for (i = 0; i < 3; i++)
        base[i] = gridOrigin[i] / SMOKE_BRICK;

    for (pass = 0; pass < 2; pass++) {
        for (z = 0; z < smoke.brickDims[2]; z++) {
            for (y = 0; y < smoke.brickDims[1]; y++) {
                for (x = 0; x < smoke.brickDims[0]; x++) {
                    int wb[3], slot[3], index;
                    int* key;
                    smokeBrickUpload_t* up;
                    qboolean near;

                    wb[0] = base[0] + x;
                    wb[1] = base[1] + y;
                    wb[2] = base[2] + z;
                    for (i = 0; i < 3; i++)
                        slot[i] = Smoke_Mod(wb[i], smoke.brickDims[i]);
                    index = (slot[2] * smoke.brickDims[1] + slot[1]) * smoke.brickDims[0] + slot[0];
                    key = smoke.brickKeys[index];
                    if (key[3] && key[0] == wb[0] && key[1] == wb[1] && key[2] == wb[2])
                        continue;

                    near = !activeEmpty;
                    for (i = 0; i < 3 && near; i++) {
                        float lo = wb[i] * SMOKE_BRICK * voxel, hi = lo + SMOKE_BRICK * voxel;
                        if (hi < activeMin[i] - 64.0f || lo > activeMax[i] + 64.0f)
                            near = qfalse;
                    }
                    if (pass == 0 ? !near : budget <= 0)
                        continue;
                    if (smoke.numPending >= SMOKE_MAX_PENDING_BRICKS)
                        return;
                    if (pass == 1)
                        budget--;

                    up = &smoke.pending[smoke.numPending];
                    // an empty brick over an empty slot needs no upload
                    if (!Smoke_BuildBrick(wb, voxel, up->data)) {
                        if (key[3] != 2)
                            smoke.numPending++;
                        key[3] = 2;
                    } else {
                        smoke.numPending++;
                        key[3] = 1;
                    }
                    VectorCopy(slot, up->slot);
                    key[0] = wb[0];
                    key[1] = wb[1];
                    key[2] = wb[2];
                }
            }
        }
    }
}

static void Smoke_UploadObstacles(void) {
    int i;

    if (!smoke.numPending || !smoke.obstacleTex)
        return;
    Smoke_BindTexture(STMU_EDIT, GL_TEXTURE_3D, smoke.obstacleTex);
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0 + STMU_EDIT);
    for (i = 0; i < smoke.numPending; i++) {
        const smokeBrickUpload_t* up = &smoke.pending[i];
        sTexSubImage3D(GL_TEXTURE_3D, 0, up->slot[0] * SMOKE_BRICK, up->slot[1] * SMOKE_BRICK, up->slot[2] * SMOKE_BRICK,
                       SMOKE_BRICK, SMOKE_BRICK, SMOKE_BRICK, GL_RED, GL_UNSIGNED_BYTE, up->data);
    }
    if (glRefConfig.directStateAccess)
        qglActiveTexture(GL_TEXTURE0);
    smoke.numPending = 0;
}

/*
=============================================================================

Front end: events, emitters, particles, simulation steps

=============================================================================
*/

/* r_effectsStatus: why the missile smoke cannot run as cg_smoke asks, NULL when it can */
const char* R_SmokeFailure(void) {
    if (smoke.glFailed)
        return "its shaders failed: classic smoke";
    if (cg_smoke && cg_smoke->integer >= 2 && smoke.volumeFailed)
        return "the volume's compute shaders failed: lit particles instead";
    if (cg_smoke && cg_smoke->integer > smoke.caps)
        return smoke.caps ? "volume smoke needs compute shaders (OpenGL 4.3): lit particles instead"
                          : "this GL cannot draw it (r_smokeCaps 0): classic smoke";
    return NULL;
}

int R_SmokeMode(void) {
    int mode;

    if (!cg_smoke)
        return 0;
    mode = cg_smoke->integer;
    if (mode > smoke.caps) {
        if (mode >= 2 && smoke.caps == 1 && !smoke.warnedFallback) {
            ri.Printf(PRINT_ALL, "cg_smoke 2 needs compute shaders (OpenGL 4.3): using lit particles instead\n");
            smoke.warnedFallback = qtrue;
        }
        mode = smoke.caps;
    }
    return mode < 0 ? 0 : mode;
}

void R_SmokeAddEvent(const refEntity_t* ent) {
    smokeEvent_t* ev;

    if (smoke.numEvents >= SMOKE_MAX_EVENTS)
        return;
    if (Q_isnan(ent->origin[0]) || Q_isnan(ent->origin[1]) || Q_isnan(ent->origin[2]))
        return;

    ev = &smoke.events[smoke.numEvents++];
    VectorCopy(ent->origin, ev->origin);
    VectorCopy(ent->oldorigin, ev->velocity);
    ev->radius = ent->radius;
    ev->time = ent->frame;
    ev->life = ent->oldframe > 0 ? ent->oldframe : 1000;
    ev->emitter = ent->skinNum;
    ev->type = ent->hModel;
    ev->weapon = ent->oldframe;
    VectorCopy(ent->axis[0], ev->mins);
    VectorCopy(ent->axis[1], ev->maxs);
}

static void Smoke_Clear(void) {
    smoke.histValid = qfalse;
    Com_Memset(smoke.emitters, 0, sizeof(smoke.emitters));
    Com_Memset(smoke.movers, 0, sizeof(smoke.movers));
    Com_Memset(smoke.impulses, 0, sizeof(smoke.impulses));
    Com_Memset(smoke.paths, 0, sizeof(smoke.paths));
    Com_Memset(smoke.muzzles, 0, sizeof(smoke.muzzles));
    Com_Memset(smoke.shots, 0, sizeof(smoke.shots));
    smoke.shotHead = 0;
    smoke.pathHead = 0;
    smoke.numParticles = 0;
    smoke.particleHead = 0;
    smoke.simValid = qfalse;
    smoke.testLastTime = 0;
}

static smokeEmitter_t* Smoke_FindEmitter(smokeEmitter_t* table, int count, int id, qboolean create) {
    smokeEmitter_t* free = NULL;
    smokeEmitter_t* oldest = NULL;
    int i;

    for (i = 0; i < count; i++) {
        smokeEmitter_t* e = &table[i];
        if (e->active && e->id == id)
            return e;
        if (!e->active && !free)
            free = e;
        if (e->active && (!oldest || e->hist[e->count - 1].time < oldest->hist[oldest->count - 1].time))
            oldest = e;
    }
    if (!create)
        return NULL;
    if (!free)
        free = oldest;
    Com_Memset(free, 0, sizeof(*free));
    free->active = qtrue;
    free->id = id;
    return free;
}

static void Smoke_SpawnParticle(const smokeEvent_t* ev) {
    smokeParticle_t* p = &smoke.particles[smoke.particleHead];

    VectorCopy(ev->origin, p->origin);
    VectorCopy(ev->velocity, p->velocity);
    p->radius = ev->radius;
    p->seed = Smoke_Hash(ev->emitter, ev->time);
    p->spawnTime = ev->time;
    p->life = ev->life;
    p->type = ev->type;
    p->emitter = ev->emitter;
    p->strength = 1.0f;
    p->kind = 0;

    smoke.particleHead = (smoke.particleHead + 1) % SMOKE_MAX_PARTICLES;
    if (smoke.numParticles < SMOKE_MAX_PARTICLES)
        smoke.numParticles++;
}

// an explosion or a rail shot; the cgame may report a rail twice
static void Smoke_AddImpulse(const smokeEvent_t* ev) {
    smokeImpulse_t* im;
    int i;

    if (ev->type == SMOKE_TYPE_RAIL) {
        for (i = 0; i < SMOKE_MAX_IMPULSE_SLOTS; i++) {
            im = &smoke.impulses[i];
            if (im->type == SMOKE_TYPE_RAIL && abs(im->time - ev->time) < 100 &&
                Distance(im->a, ev->origin) < 16.0f && Distance(im->b, ev->velocity) < 16.0f)
                return;
        }
    }

    im = &smoke.impulses[smoke.impulseHead];
    smoke.impulseHead = (smoke.impulseHead + 1) % SMOKE_MAX_IMPULSE_SLOTS;
    im->type = ev->type;
    im->time = ev->time;
    im->radius = ev->radius;
    VectorCopy(ev->origin, im->a);
    VectorCopy(ev->type == SMOKE_TYPE_RAIL ? ev->velocity : ev->origin, im->b);
}

static void Smoke_ExtendPath(smokeEmitter_t* e, const smokeEvent_t* prev, const smokeEvent_t* ev) {
    smokePath_t* pa = e->path ? &smoke.paths[e->path - 1] : NULL;

    // carry on the segment this trail is drawing: a rocket flies straight
    if (pa && pa->emitter == ev->emitter && pa->tb == prev->time &&
        (ev->type == SMOKE_TYPE_ROCKET || ev->time - pa->ta < 100)) {
        VectorCopy(ev->origin, pa->b);
        pa->tb = ev->time;
        return;
    }
    pa = &smoke.paths[smoke.pathHead];
    e->path = smoke.pathHead + 1;
    smoke.pathHead = (smoke.pathHead + 1) % SMOKE_MAX_PATHS;
    pa->emitter = ev->emitter;
    pa->type = ev->type;
    VectorCopy(prev->origin, pa->a);
    VectorCopy(ev->origin, pa->b);
    pa->ta = prev->time;
    pa->tb = ev->time;
}


/*
=============================================================================

Muzzle smoke

=============================================================================
*/

static smokeMuzzle_t* Smoke_FindMuzzle(int id) {
    smokeMuzzle_t* free = NULL;
    smokeMuzzle_t* oldest = NULL;
    int i;

    for (i = 0; i < SMOKE_MAX_MUZZLES; i++) {
        smokeMuzzle_t* m = &smoke.muzzles[i];
        if (m->active && m->id == id)
            return m;
        if (!m->active && !free)
            free = m;
        if (m->active && (!oldest || m->hist[m->count - 1].time < oldest->hist[oldest->count - 1].time))
            oldest = m;
    }
    if (!free)
        free = oldest;
    Com_Memset(free, 0, sizeof(*free));
    free->active = qtrue;
    free->id = id;
    return free;
}

// where an opening was at time t, and which way it pointed
static void Smoke_MuzzleAt(const smokeMuzzle_t* m, int t, vec3_t pos, vec3_t dir) {
    int i;

    for (i = 1; i < m->count; i++) {
        if (t <= m->hist[i].time) {
            const smokeMuzzleSample_t* a = &m->hist[i - 1];
            const smokeMuzzleSample_t* b = &m->hist[i];
            float f = b->time > a->time ? Com_Clamp(0.0f, 1.0f, (t - a->time) / (float)(b->time - a->time)) : 1.0f;
            int k;
            for (k = 0; k < 3; k++) {
                pos[k] = a->origin[k] + (b->origin[k] - a->origin[k]) * f;
                dir[k] = a->dir[k] + (b->dir[k] - a->dir[k]) * f;
            }
            VectorNormalize(dir);
            return;
        }
    }
    VectorCopy(m->hist[m->count - 1].origin, pos);
    VectorCopy(m->hist[m->count - 1].dir, dir);
}

// how much smoke seeps out of an opening at time t, after the last shot
static float Smoke_MuzzleWisp(const smokeMuzzle_t* m, int t) {
    const smokeMuzzleKind_t* k = &smokeMuzzleKinds[m->kind & 0xff];
    float age, w, f;

    if (!m->lastShot || t < m->lastShot || t - m->lastShot >= k->window)
        return 0.0f;
    age = (t - m->lastShot) * 0.001f;
    w = k->wisp * m->charge * exp(-age / k->wispTau);
    // and it dries up by the end of the window
    f = Com_Clamp(0.0f, 1.0f, (t - m->lastShot - 0.6f * k->window) / (0.4f * k->window));
    return w * (1.0f - f * f * (3.0f - 2.0f * f));
}

static void Smoke_MuzzleParticle(const smokeMuzzle_t* m, const vec3_t origin, const vec3_t dir, float speed, int time, float strength,
                                 int salt, int mode) {
    const smokeMuzzleKind_t* k = &smokeMuzzleKinds[m->kind & 0xff];
    smokeParticle_t* p = &smoke.particles[smoke.particleHead];

    VectorCopy(origin, p->origin);
    VectorScale(dir, speed, p->velocity);
    p->radius = k->radius;
    p->seed = Smoke_Hash(m->id * 7 + salt, time);
    p->spawnTime = time;
    p->type = SMOKE_TYPE_MUZZLE;
    p->emitter = m->id;
    p->strength = strength * m->scale;
    p->kind = m->kind;
    if (mode == 2) {
        p->kind |= SMOKE_MUZZLE_GRID;
        p->life = SMOKE_MUZZLE_GRID_LIFE;
    } else {
        p->life = k->life;
    }

    smoke.particleHead = (smoke.particleHead + 1) % SMOKE_MAX_PARTICLES;
    if (smoke.numParticles < SMOKE_MAX_PARTICLES)
        smoke.numParticles++;
}

/*
A report of an opening: origin, direction (velocity), density scale (radius),
kind and view flag (weapon), and in mins[0] how many ms ago the gun fired.
*/
static void Smoke_AcceptMuzzle(const smokeEvent_t* ev, int mode) {
    smokeMuzzle_t* m;
    const smokeMuzzleKind_t* k;
    smokeMuzzleSample_t* sm;
    int kind = ev->weapon & 0xff, shot, t, i;
    vec3_t dir;

    if (kind <= SMOKE_MUZZLE_NONE || kind >= SMOKE_MUZZLE_KINDS || ev->radius <= 0.0f)
        return;
    k = &smokeMuzzleKinds[kind];
    VectorCopy(ev->velocity, dir);
    if (VectorNormalize(dir) < 0.001f)
        return;

    m = Smoke_FindMuzzle(ev->emitter);
    if (m->count) {
        const smokeMuzzleSample_t* last = &m->hist[m->count - 1];
        // the same report from a second view of this frame
        if (ev->time <= last->time)
            return;
        // a gap, a teleport or another gun: start the path over
        if (ev->time - last->time > 300 || Distance(ev->origin, last->origin) > 64.0f || m->kind != (ev->weapon & 0x1ff)) {
            m->count = 0;
            m->spawned = ev->time;
        }
    } else {
        m->spawned = ev->time;
    }
    m->kind = ev->weapon & 0x1ff;
    m->scale = Com_Clamp(0.0f, 2.0f, ev->radius);

    // reports closer than SMOKE_MUZZLE_GAP replace the newest one, so the
    // history covers the same time at any frame rate
    if (m->count >= 2 && ev->time - m->hist[m->count - 2].time < SMOKE_MUZZLE_GAP) {
        m->count--;
    } else if (m->count == SMOKE_MUZZLE_HISTORY) {
        memmove(m->hist, m->hist + 1, sizeof(m->hist[0]) * (SMOKE_MUZZLE_HISTORY - 1));
        m->count--;
    }
    sm = &m->hist[m->count++];
    sm->time = ev->time;
    VectorCopy(ev->origin, sm->origin);
    VectorCopy(dir, sm->dir);

    // a new shot: a puff, and the wisp's charge builds up
    shot = ev->time - (int)ev->mins[0];
    if (ev->mins[0] >= 0.0f && shot > m->lastShot + 5) {
        float keep = m->lastShot ? k->buildUp * exp(-(shot - m->lastShot) * 0.001f / (2.0f * k->wispTau)) : 0.0f;
        m->charge = MIN(k->chargeMax, 1.0f + m->charge * keep);
        m->lastShot = shot;
        for (i = 0; i < k->burstCount; i++) {
            float h1 = Smoke_Hash(m->id + i * 131, shot) - 0.5f, h2 = Smoke_Hash(m->id + i * 137, shot + 1) - 0.5f;
            float h3 = Smoke_Hash(m->id + i * 139, shot + 2);
            vec3_t d, side, up;

            // a little spread around the opening's axis
            PerpendicularVector(side, dir);
            CrossProduct(dir, side, up);
            VectorMA(dir, h1 * 0.35f, side, d);
            VectorMA(d, h2 * 0.35f, up, d);
            VectorNormalize(d);
            Smoke_MuzzleParticle(m, sm->origin, d, k->burstSpeed * (0.45f + 0.55f * h3), shot + i, k->burst, i + 1, mode);
        }
    }

    // the wisp, at fixed ticks of game time
    for (t = m->spawned - m->spawned % SMOKE_MUZZLE_TICK + SMOKE_MUZZLE_TICK; t <= ev->time; t += SMOKE_MUZZLE_TICK) {
        float w = Smoke_MuzzleWisp(m, t);
        vec3_t pos, d;

        if (w < 0.02f)
            continue;
        Smoke_MuzzleAt(m, t, pos, d);
        Smoke_MuzzleParticle(m, pos, d, k->burstSpeed * 0.1f, t, w, 0, mode);
    }
    m->spawned = ev->time;
}

// a shot's trail: origin the gun, velocity where it hit
static void Smoke_AcceptShot(const smokeEvent_t* ev) {
    smokeShot_t* sh;
    int i, kind = ev->weapon & 0xff;

    if (kind <= SMOKE_MUZZLE_NONE || kind >= SMOKE_MUZZLE_KINDS || ev->radius <= 0.0f)
        return;
    // the same shot from a second view of this frame
    for (i = 1; i <= SMOKE_MAX_SHOTS; i++) {
        sh = &smoke.shots[(smoke.shotHead - i + SMOKE_MAX_SHOTS) % SMOKE_MAX_SHOTS];
        if (sh->time != ev->time)
            break;
        if (VectorCompare(sh->a, ev->origin) && VectorCompare(sh->b, ev->velocity))
            return;
    }
    sh = &smoke.shots[smoke.shotHead];
    smoke.shotHead = (smoke.shotHead + 1) % SMOKE_MAX_SHOTS;
    VectorCopy(ev->origin, sh->a);
    VectorCopy(ev->velocity, sh->b);
    sh->time = ev->time;
    sh->kind = ev->weapon & 0x1ff;
    sh->strength = Com_Clamp(0.0f, 2.0f, ev->radius);
}

static void Smoke_AcceptEvent(const smokeEvent_t* ev, int mode) {
    smokeEmitter_t* e;

    if (ev->type == SMOKE_TYPE_SHOT) {
        Smoke_AcceptShot(ev);
        return;
    }
    if (ev->type == SMOKE_TYPE_MUZZLE) {
        Smoke_AcceptMuzzle(ev, mode);
        return;
    }

    if (ev->type == SMOKE_TYPE_EXPLOSION || ev->type == SMOKE_TYPE_RAIL) {
        if (mode == 2)
            Smoke_AddImpulse(ev);
        return;
    }
    if (ev->type == SMOKE_TYPE_PLAYER || ev->type == SMOKE_TYPE_MISSILE) {
        if (mode != 2)
            return;
        e = Smoke_FindEmitter(smoke.movers, SMOKE_MAX_MOVER_SLOTS, ev->emitter, qtrue);
    } else if (ev->type == SMOKE_TYPE_ROCKET || ev->type == SMOKE_TYPE_GRENADE) {
        e = Smoke_FindEmitter(smoke.emitters, SMOKE_MAX_EMITTERS, ev->emitter, qtrue);
    } else {
        return;
    }

    if (e->count) {
        const smokeEvent_t* last = &e->hist[e->count - 1];
        // the same puff from a second view of this frame
        if (ev->time <= last->time)
            return;
        // the entity number was reused for a new missile
        if (ev->time - last->time > SMOKE_TRAIL_GAP || ev->type != last->type) {
            e->count = 0;
            e->path = 0;
        }
        // a player or missile seen at a high frame rate: keep the history
        // long enough to cover the lag of the volume
        else if (ev->type >= SMOKE_TYPE_PLAYER && ev->time - last->time < 6)
            return;
    }
    if (e->count == SMOKE_HISTORY) {
        memmove(e->hist, e->hist + 1, sizeof(e->hist[0]) * (SMOKE_HISTORY - 1));
        e->count--;
    }
    e->hist[e->count++] = *ev;

    if (mode == 1 && (ev->type == SMOKE_TYPE_ROCKET || ev->type == SMOKE_TYPE_GRENADE)) {
        Smoke_SpawnParticle(ev);
        if (e->count >= 2)
            Smoke_ExtendPath(e, &e->hist[e->count - 2], ev);
    }
}

/*
Synthetic trails for testing and timing: straight 900 u/s rocket flights
(or 700 u/s grenade lobs, r_smokeTestType 2) through a point in front of
where the camera was, one new missile every 1.6 s per trail.  Type 3 flies
the rockets as missiles that push the volumetric smoke too, and runs a
player at 420 u/s back and forth across the camera through their trails.
*/
static void Smoke_TestTrails(const trRefdef_t* refdef, int mode) {
    int n = r_smokeTestTrails->integer;
    int t, k;

    if (n != smoke.testCount) {
        smoke.testCount = n;
        VectorMA(refdef->vieworg, 700.0f, refdef->viewaxis[0], smoke.testAnchor);
        VectorCopy(refdef->viewaxis[1], smoke.testSide);
        smoke.testSide[2] = 0.0f;
        VectorNormalize(smoke.testSide);
        smoke.testLastTime = refdef->time;
    }
    if (n <= 0)
        return;

    if (smoke.testLastTime > refdef->time || refdef->time - smoke.testLastTime > 1000)
        smoke.testLastTime = refdef->time;

    for (t = smoke.testLastTime - smoke.testLastTime % 25 + 25; t <= refdef->time; t += 25) {
        for (k = 0; k < n; k++) {
            int phase = t + k * 1600 / n;
            int cycle = phase / 1600;
            float u = (phase % 1600) / 1000.0f;   // seconds into this flight
            float ang = (k * 2.399963f) + cycle * 0.7f;
            vec3_t dir, side, pos;
            smokeEvent_t ev;

            if (u > 1.3f)
                continue;   // the rocket has hit something; let the trail rest

            VectorSet(dir, cos(ang), sin(ang), 0.15f * sin(ang * 3.0f));
            VectorNormalize(dir);
            VectorSet(side, -dir[1], dir[0], 0.0f);
            VectorMA(smoke.testAnchor, (k - n * 0.5f) * 24.0f, side, pos);
            pos[2] += ((k * 37) % 120) - 60.0f;
            Com_Memset(&ev, 0, sizeof(ev));
            if (r_smokeTestType->integer == 2) {
                // a lobbed grenade: 700 u/s up and over, falling at 800 u/s/s
                VectorMA(pos, -455.0f + 700.0f * u, dir, pos);
                pos[2] += 300.0f * u - 400.0f * u * u - 60.0f;
                VectorScale(dir, 700.0f, ev.velocity);
                ev.velocity[2] += 300.0f - 800.0f * u;
                ev.radius = 64.0f;
                ev.life = 700;
                ev.type = SMOKE_TYPE_GRENADE;
            } else {
                VectorMA(pos, -585.0f + 900.0f * u, dir, pos);
                VectorScale(dir, 900.0f, ev.velocity);
                ev.radius = 32.0f;
                ev.life = 2000;
                ev.type = SMOKE_TYPE_ROCKET;
            }
            VectorCopy(pos, ev.origin);
            ev.time = t;
            ev.emitter = 0x10000 + k * 4096 + (cycle & 4095);
            Smoke_AcceptEvent(&ev, mode);

            if (r_smokeTestType->integer == 3) {
                ev.type = SMOKE_TYPE_MISSILE;
                ev.radius = 12.0f;
                ev.emitter += 0x40000;
                Smoke_AcceptEvent(&ev, mode);
            }
        }

        if (r_smokeTestType->integer == 3) {
            // the runner: 1000 units each way, 420 u/s, through the middle
            // of the trails
            float u = (t % 4762) / 4762.0f;
            float along = (u < 0.5f ? u * 4.0f - 1.0f : 3.0f - u * 4.0f) * 500.0f;
            smokeEvent_t ev;

            Com_Memset(&ev, 0, sizeof(ev));
            VectorMA(smoke.testAnchor, along, smoke.testSide, ev.origin);
            ev.origin[2] -= 20.0f;
            VectorScale(smoke.testSide, u < 0.5f ? 420.0f : -420.0f, ev.velocity);
            VectorSet(ev.mins, -15.0f, -15.0f, -24.0f);
            VectorSet(ev.maxs, 15.0f, 15.0f, 32.0f);
            ev.time = t;
            ev.type = SMOKE_TYPE_PLAYER;
            ev.emitter = 0x7FFF0;
            Smoke_AcceptEvent(&ev, mode);
        }
    }
    smoke.testLastTime = refdef->time;
}

/*
Where a particle is at a given age.  Closed form, so any frame rate and any
seek give the same answer.  The curl noise swirl is added on the GPU.
*/
static void Smoke_ParticleState(const smokeParticle_t* p, float age, vec3_t pos, float* radius, float* alpha, float* rotation, float* heat, float* swirl) {
    float life = p->life * 0.001f;
    float x = Com_Clamp(0.0f, 1.0f, age / life);
    float tau = 0.45f;
    float drag = tau * (1.0f - exp(-age / tau));
    vec3_t v;
    float s1 = p->seed, s2 = Smoke_Hash((int)(p->seed * 65536.0f), 7), s3 = Smoke_Hash((int)(p->seed * 65536.0f), 13);
    qboolean grenade = p->type == SMOKE_TYPE_GRENADE;

    if (p->type == SMOKE_TYPE_MUZZLE) {
        const smokeMuzzleKind_t* k = &smokeMuzzleKinds[p->kind & 0xff];
        float fade;

        // out of the opening fast and stopped by the air within a few units,
        // then a slow random drift; warm, so it rises, slowly at first
        VectorMA(p->origin, 0.09f * (1.0f - exp(-age / 0.09f)), p->velocity, pos);
        drag = 0.8f * (1.0f - exp(-age / 0.8f));
        pos[0] += (s1 - 0.5f) * 10.0f * drag;
        pos[1] += (s2 - 0.5f) * 10.0f * drag;
        pos[2] += (s3 - 0.5f) * 4.0f * drag + 2.5f * age + 1.8f * age * age;

        // thin, and wider as it spreads; growth by age, the same in both modes
        *radius = p->radius + k->grow * (1.0f - exp(-age / 0.9f));
        if (p->kind & SMOKE_MUZZLE_GRID) {
            // the volume takes over around SMOKE_MUZZLE_HANDOFF
            fade = Com_Clamp(0.0f, 1.0f, (age - 0.3f) / 0.3f);
            fade = 1.0f - fade * fade * (3.0f - 2.0f * fade);
        } else {
            fade = pow(1.0f - x, 1.3f);
        }
        *alpha = MIN(1.0f, Com_Clamp(0.0f, 1.0f, age / 0.03f) * fade * Com_Clamp(0.0f, 2.0f, p->strength) * 3.0f);
        *rotation = s1 * 6.2831853f + (s2 - 0.5f) * 1.2f * age;
        *heat = -1.0f;   // soft, no glow
        // curls more the higher it gets
        *swirl = 14.0f * (1.0f - exp(-age / 1.4f));
        return;
    }

    // a little of the missile's speed plus a random push
    VectorScale(p->velocity, 0.035f, v);
    v[0] += (s1 - 0.5f) * 40.0f;
    v[1] += (s2 - 0.5f) * 40.0f;
    v[2] += (s3 - 0.5f) * 30.0f;

    VectorMA(p->origin, drag, v, pos);
    pos[2] += (grenade ? 8.0f : 16.0f) * age;   // warm smoke rises

    // the trail widens as it ages, from a tight wake to a broad cloud; the
    // puffs start wide enough to overlap (one every 25 ms) or the young
    // trail reads as a string of beads, and a slow grenade's overlap more
    if (grenade) {
        *radius = 8.0f + p->radius * (0.3f + 0.7f * pow(x, 0.5f));
        *alpha = Com_Clamp(0.0f, 1.0f, age / 0.12f) * pow(1.0f - x, 1.5f) * 0.3f;
    } else {
        *radius = 8.0f + p->radius * (0.15f + 1.4f * pow(x, 0.5f));
        *alpha = Com_Clamp(0.0f, 1.0f, age / 0.12f) * pow(1.0f - x, 1.5f) * 0.5f;
    }
    *rotation = s1 * 6.2831853f + (s2 - 0.5f) * 1.4f * age;
    *heat = grenade ? 0.0f : exp(-age / 0.05f);
    *swirl = 26.0f * (1.0f - exp(-age / 0.8f));
}

/*
Missiles that went through a puff after it was made push it aside, in closed
form: the push only depends on how far the puff is from the missile's path
and how long ago the missile passed, so any frame and any seek agree.
*/
static void Smoke_ParticlePush(const smokeParticle_t* p, int emitter, int now, const int* paths, int numPaths, vec3_t pos) {
    vec3_t push = {0, 0, 0};
    int i;

    for (i = 0; i < numPaths; i++) {
        const smokePath_t* pa = &smoke.paths[paths[i]];
        vec3_t ab, ap, q, off;
        float len2, u, tc, d, w, R = pa->type == SMOKE_TYPE_GRENADE ? 36.0f : 44.0f;

        // its own trail, or a path flown before the puff was there
        if (pa->emitter == emitter || pa->tb < p->spawnTime + 40)
            continue;
        VectorSubtract(pa->b, pa->a, ab);
        VectorSubtract(pos, pa->a, ap);
        len2 = DotProduct(ab, ab);
        u = len2 > 0.001f ? Com_Clamp(0.0f, 1.0f, DotProduct(ap, ab) / len2) : 0.0f;
        tc = pa->ta + u * (pa->tb - pa->ta);
        if (tc < p->spawnTime + 40 || tc > now)
            continue;
        VectorMA(pa->a, u, ab, q);
        VectorSubtract(pos, q, off);
        d = VectorLength(off);
        if (d > R * 2.5f)
            continue;
        // out of the tunnel, quickly once the missile is by, and dragged a
        // little after it
        w = exp(-(d * d) / (R * R)) * (1.0f - exp(-(now - tc) / 120.0f));
        if (d > 0.01f)
            VectorMA(push, w * R * 0.6f / d, off, push);
        if (len2 > 0.001f)
            VectorMA(push, w * 14.0f / sqrt(len2), ab, push);
    }
    // two missiles through the same spot do not throw it twice as far
    if (VectorLength(push) > 32.0f)
        VectorScale(push, 32.0f / VectorLength(push), push);
    VectorAdd(pos, push, pos);
}

typedef struct {
    float depth;
    vec3_t pos;
    float radius, alpha, rotation, heat, swirl;
    vec3_t noise;     // where the swirl's noise is read
    float lifeFrac, age;
    vec3_t stretch;   // half length along a shot trail, 0 for round puffs
} smokeDrawn_t;

/*
Back to front, by buckets of depth: linear in the count, and the order
inside a bucket (a thousandth of the depth range) does not show in smoke.
A busy fight's shot trails are thousands of particles, where a sort by
comparisons cost a tenth of a millisecond.
*/
#define SMOKE_SORT_BUCKETS 1024
static void Smoke_SortDrawn(smokeDrawn_t* drawn, int n) {
    static smokeDrawn_t sorted[SMOKE_MAX_PARTICLES];
    static unsigned short key[SMOKE_MAX_PARTICLES];
    int count[SMOKE_SORT_BUCKETS + 1];
    float lo, hi, scale;
    int i;

    if (n < 2)
        return;
    lo = hi = drawn[0].depth;
    for (i = 1; i < n; i++) {
        lo = MIN(lo, drawn[i].depth);
        hi = MAX(hi, drawn[i].depth);
    }
    scale = hi > lo ? (SMOKE_SORT_BUCKETS - 1) / (hi - lo) : 0.0f;
    Com_Memset(count, 0, sizeof(count));
    for (i = 0; i < n; i++) {
        // the farthest first; clamped as an int, so a bad depth (-ffast-math
        // cannot test for NaN) never reaches past the buckets
        int k = (int)((hi - drawn[i].depth) * scale);
        key[i] = (unsigned short)(k < 0 ? 0 : k >= SMOKE_SORT_BUCKETS ? SMOKE_SORT_BUCKETS - 1 : k);
        count[key[i] + 1]++;
    }
    for (i = 0; i < SMOKE_SORT_BUCKETS; i++)
        count[i + 1] += count[i];
    for (i = 0; i < n; i++)
        sorted[count[key[i]]++] = drawn[i];
    Com_Memcpy(drawn, sorted, n * sizeof(drawn[0]));
}

/*
The smoke of the first person gun, its puffs and its shots' trails, stays
off the crosshair: it thins out near the camera and in the middle of the
view.  nearKeep: what is left right at the camera; cone: 1 - cos of the
angle around the crosshair where it is gone.  Returns the alpha's factor.
*/
static float Smoke_ViewFade(const trRefdef_t* refdef, const vec3_t pos, float nearDist, float nearKeep, float cone) {
    vec3_t delta;
    float d, f, off, c;

    VectorSubtract(pos, refdef->vieworg, delta);
    d = VectorLength(delta);
    f = Com_Clamp(0.0f, 1.0f, (d - nearDist) / (4.0f * nearDist));
    off = d > 0.001f ? 1.0f - DotProduct(delta, refdef->viewaxis[0]) / d : 1.0f;
    c = Com_Clamp(0.0f, 1.0f, off / cone);
    f = f * f * (3.0f - 2.0f * f);
    return (nearKeep + (1.0f - nearKeep) * f) * c * c * (3.0f - 2.0f * c);
}

// keeps a particle worked out in drawn[n]: qfalse when it is not seen
static qboolean Smoke_KeepDrawn(const trRefdef_t* refdef, smokeDrawn_t* dr) {
    vec3_t delta, lo, hi;
    float r;

    VectorSubtract(dr->pos, refdef->vieworg, delta);
    dr->depth = DotProduct(delta, refdef->viewaxis[0]);
    r = dr->radius + VectorLength(dr->stretch) + dr->swirl * 1.8f;
    if (dr->depth < -r * 2.0f)
        return qfalse;   // behind the camera
    // out of the sides of the view
    if (fabs(DotProduct(delta, refdef->viewaxis[1])) > dr->depth * smoke.frameTanX + r * 1.5f ||
        fabs(DotProduct(delta, refdef->viewaxis[2])) > dr->depth * smoke.frameTanY + r * 1.5f)
        return qfalse;
    VectorSet(lo, dr->pos[0] - r, dr->pos[1] - r, dr->pos[2] - r);
    VectorSet(hi, dr->pos[0] + r, dr->pos[1] + r, dr->pos[2] + r);
    AddPointToBounds(lo, smoke.frameParticleMin, smoke.frameParticleMax);
    AddPointToBounds(hi, smoke.frameParticleMin, smoke.frameParticleMax);
    return qtrue;
}

/*
The segments of the shot trails, newest trail first.  Each is a particle
stretched along the trail, drifting and swirling more as it ages, so the
line breaks up.
*/
static int Smoke_BuildShots(const trRefdef_t* refdef, smokeDrawn_t* drawn, int n) {
    int i, j, used = 0;

    for (i = 1; i <= SMOKE_MAX_SHOTS && n < SMOKE_MAX_PARTICLES; i++) {
        int slot = (smoke.shotHead - i + SMOKE_MAX_SHOTS) % SMOKE_MAX_SHOTS;
        const smokeShot_t* sh = &smoke.shots[slot];
        float age = (refdef->time - sh->time) * 0.001f;
        float x = age * 1000.0f / SMOKE_SHOT_LIFE;
        float len, budget, base, drift, rise, swirl, radius, thin, thinStep;
        int segs;
        vec3_t dir;

        if (sh->strength <= 0.0f || age < 0.0f || x >= 1.0f)
            continue;
        VectorSubtract(sh->b, sh->a, dir);
        len = VectorNormalize(dir);
        segs = MIN(SMOKE_SHOT_MAX_SEGMENTS, (int)ceil(len / SMOKE_SHOT_SEGMENT));
        if (segs <= 0)
            continue;

        // past the budget the older trails fade out
        budget = 1.0f - Com_Clamp(0.0f, 1.0f, (used - SMOKE_SHOT_BUDGET) / (0.5f * SMOKE_SHOT_BUDGET));
        used += segs;
        if (budget <= 0.0f)
            break;

        base = Com_Clamp(0.0f, 1.0f, age / 0.02f) * pow(1.0f - x, 1.5f) * sh->strength * budget *
               ((sh->kind & 0xff) == SMOKE_MUZZLE_SHOTGUN ? 0.6f : 0.7f);
        drift = 1.0f - exp(-age / 1.0f);
        rise = 2.0f * age + 1.2f * age * age;
        swirl = 10.0f * (1.0f - exp(-age / 1.2f));
        radius = 0.7f + 7.0f * (1.0f - exp(-age / 1.6f));
        // densest at the gun, thinner along the way: exp(-along / 350)
        thin = exp(-0.5f * SMOKE_SHOT_SEGMENT / 350.0f);
        thinStep = exp(-SMOKE_SHOT_SEGMENT / 350.0f);

        for (j = 0; j < segs && n < SMOKE_MAX_PARTICLES; j++, thin *= thinStep) {
            smokeDrawn_t* dr = &drawn[n];
            float along = (j + 0.5f) * SMOKE_SHOT_SEGMENT;
            // three random numbers from one hash
            unsigned int h = (unsigned int)(Smoke_Hash(sh->time * 7 + slot, j) * 16777216.0f);
            float h1 = (h & 255) / 255.0f - 0.5f;
            float h2 = ((h >> 8) & 255) / 255.0f - 0.5f;
            float h3 = ((h >> 16) & 255) / 255.0f;
            float last = MIN(1.0f, (len - j * SMOKE_SHOT_SEGMENT) / SMOKE_SHOT_SEGMENT);

            dr->alpha = base * thin * (0.7f + 0.6f * h3);
            if (dr->alpha < 0.003f)
                break;
            VectorMA(sh->a, MIN(along, len - 0.5f * SMOKE_SHOT_SEGMENT * last), dir, dr->pos);
            VectorCopy(dr->pos, dr->noise);
            VectorScale(dr->noise, 1.0f / 48.0f, dr->noise);
            dr->pos[0] += h1 * 9.0f * drift;
            dr->pos[1] += h2 * 9.0f * drift;
            dr->pos[2] += (h3 - 0.5f) * 5.0f * drift + rise;
            // the segments shrink apart as the line breaks up
            VectorScale(dir, 0.5f * SMOKE_SHOT_SEGMENT * last * (1.0f - 0.45f * drift), dr->stretch);
            dr->radius = radius;
            dr->rotation = 0.0f;
            dr->heat = -1.0f;   // soft, no glow
            dr->swirl = swirl;
            dr->lifeFrac = x;
            dr->age = age;
            if (sh->kind & SMOKE_MUZZLE_VIEW) {
                // the trail runs along the line of sight: about 5 degrees
                // around the crosshair it is gone
                dr->alpha *= Smoke_ViewFade(refdef, dr->pos, 40.0f, 0.0f, 0.004f);
                if (dr->alpha < 0.003f)
                    continue;
            }
            if (Smoke_KeepDrawn(refdef, dr))
                n++;
        }
    }
    return n;
}

static void Smoke_BuildParticles(const trRefdef_t* refdef) {
    static smokeDrawn_t drawn[SMOKE_MAX_PARTICLES];
    int paths[SMOKE_MAX_PATHS], numPaths = 0;
    int i, n = 0, first;
    float* out;

    // retire the oldest from the tail while they are dead
    first = (smoke.particleHead - smoke.numParticles + SMOKE_MAX_PARTICLES) % SMOKE_MAX_PARTICLES;
    while (smoke.numParticles > 0) {
        const smokeParticle_t* p = &smoke.particles[first];
        if (refdef->time - p->spawnTime < p->life)
            break;
        first = (first + 1) % SMOKE_MAX_PARTICLES;
        smoke.numParticles--;
    }

    // the missile paths that can still push a living puff
    if (r_smokeInteraction->value > 0.0f) {
        for (i = 0; i < SMOKE_MAX_PATHS; i++) {
            const smokePath_t* pa = &smoke.paths[i];
            if (pa->tb > 0 && pa->ta <= refdef->time && refdef->time - pa->tb < SMOKE_PATH_LIFE)
                paths[numPaths++] = i;
        }
    }

    smoke.frameTanX = tan(DEG2RAD(MIN(refdef->fov_x, 170.0f) * 0.5f));
    smoke.frameTanY = tan(DEG2RAD(MIN(refdef->fov_y, 170.0f) * 0.5f));
    ClearBounds(smoke.frameParticleMin, smoke.frameParticleMax);
    for (i = 0; i < smoke.numParticles; i++) {
        int idx = (first + i) % SMOKE_MAX_PARTICLES;
        const smokeParticle_t* p = &smoke.particles[idx];
        float age = (refdef->time - p->spawnTime) * 0.001f;
        smokeDrawn_t* dr = &drawn[n];
        float x;

        if (age < 0.0f || age * 1000.0f >= p->life)
            continue;
        Smoke_ParticleState(p, age, dr->pos, &dr->radius, &dr->alpha, &dr->rotation, &dr->heat, &dr->swirl);

        // Old puffs are big and overlap four or five deep along the trail,
        // which is most of the fill: as they age every other one fades out
        // and its neighbour takes on the opacity of both.
        x = age * 1000.0f / p->life;
        if (x > 0.3f && p->type != SMOKE_TYPE_MUZZLE) {
            float f = Com_Clamp(0.0f, 1.0f, (x - 0.3f) / 0.15f);
            f = f * f * (3.0f - 2.0f * f);
            if ((p->spawnTime / 25) & 1)
                dr->alpha *= 1.0f - f;
            else
                dr->alpha += f * dr->alpha * (1.0f - dr->alpha);
        }

        // at the end of its life a puff is at its largest and nearly
        // invisible: the most fill for the least smoke
        if (dr->alpha < (p->type == SMOKE_TYPE_MUZZLE ? 0.004f : 0.015f))
            continue;
        if (numPaths)
            Smoke_ParticlePush(p, p->emitter, refdef->time, paths, numPaths, dr->pos);
        if (p->type == SMOKE_TYPE_MUZZLE && (p->kind & SMOKE_MUZZLE_VIEW)) {
            // half of it right at the gun, none within about 8 degrees of
            // the crosshair
            dr->alpha *= Smoke_ViewFade(refdef, dr->pos, 20.0f, 0.5f, 0.01f);
            if (dr->alpha < 0.004f)
                continue;
        }
        if (p->type == SMOKE_TYPE_MUZZLE) {
            // the swirl of a wisp's particles is one field, so the wisp
            // curls as a whole instead of scattering
            VectorScale(p->origin, 1.0f / 48.0f, dr->noise);
            dr->noise[2] += p->seed * 0.2f;
        } else {
            dr->noise[0] = p->origin[0] / 140.0f + p->seed * 17.0f;
            dr->noise[1] = p->origin[1] / 140.0f + p->seed * 5.0f;
            dr->noise[2] = p->origin[2] / 140.0f;
        }
        dr->lifeFrac = x;
        dr->age = age;
        VectorClear(dr->stretch);
        if (Smoke_KeepDrawn(refdef, dr))
            n++;
    }
    smoke.frameRingDrawn = n;
    n = Smoke_BuildShots(refdef, drawn, n);
    smoke.frameParticleEmpty = n == 0;

    // back to front
    Smoke_SortDrawn(drawn, n);

    out = smoke.particleData;
    for (i = 0; i < n; i++) {
        const smokeDrawn_t* dr = &drawn[i];

        out[0] = dr->pos[0];
        out[1] = dr->pos[1];
        out[2] = dr->pos[2];
        out[3] = dr->radius;
        out[4] = dr->noise[0];
        out[5] = dr->noise[1];
        out[6] = dr->noise[2];
        out[7] = dr->swirl;
        out[8] = dr->lifeFrac;
        out[9] = dr->alpha;
        out[10] = dr->rotation;
        out[11] = dr->heat;
        out[12] = dr->age;
        out[13] = dr->stretch[0];
        out[14] = dr->stretch[1];
        out[15] = dr->stretch[2];
        out += SMOKE_PARTICLE_TEXELS * 4;
    }
    smoke.frameNumParticles = n;
}

// position of an emitter at time t, from its event history
static qboolean Smoke_EmitterPos(const smokeEmitter_t* e, int t, vec3_t out) {
    int i;

    if (!e->count || t < e->hist[0].time || t > e->hist[e->count - 1].time)
        return qfalse;
    for (i = 1; i < e->count; i++) {
        if (t <= e->hist[i].time) {
            const smokeEvent_t* a = &e->hist[i - 1];
            const smokeEvent_t* b = &e->hist[i];
            float f = (b->time > a->time) ? (t - a->time) / (float)(b->time - a->time) : 1.0f;
            out[0] = a->origin[0] + (b->origin[0] - a->origin[0]) * f;
            out[1] = a->origin[1] + (b->origin[1] - a->origin[1]) * f;
            out[2] = a->origin[2] + (b->origin[2] - a->origin[2]) * f;
            return qtrue;
        }
    }
    VectorCopy(e->hist[e->count - 1].origin, out);
    return qtrue;
}

// where a player or missile is at time t, and how fast it goes; a little
// past its last report it carries on at its last speed
static qboolean Smoke_MoverPos(const smokeEmitter_t* e, int t, vec3_t pos, vec3_t vel) {
    const smokeEvent_t* last;
    int i;

    if (!e->count || t < e->hist[0].time)
        return qfalse;
    last = &e->hist[e->count - 1];
    if (t >= last->time) {
        if (t - last->time > 100)
            return qfalse;
        VectorMA(last->origin, (t - last->time) * 0.001f, last->velocity, pos);
        VectorCopy(last->velocity, vel);
        return qtrue;
    }
    for (i = 1; i < e->count; i++) {
        if (t <= e->hist[i].time) {
            const smokeEvent_t* a = &e->hist[i - 1];
            const smokeEvent_t* b = &e->hist[i];
            float f = (b->time > a->time) ? (t - a->time) / (float)(b->time - a->time) : 1.0f;
            int k;
            for (k = 0; k < 3; k++) {
                pos[k] = a->origin[k] + (b->origin[k] - a->origin[k]) * f;
                vel[k] = a->velocity[k] + (b->velocity[k] - a->velocity[k]) * f;
            }
            return qtrue;
        }
    }
    VectorCopy(last->origin, pos);
    VectorCopy(last->velocity, vel);
    return qtrue;
}

// one box per 100 ms of injection
static void Smoke_AddBox(int time, const vec3_t p) {
    smokeBox_t* b = &smoke.boxes[(time / SMOKE_BOX_MSEC) % SMOKE_BOXES];

    if (b->time / SMOKE_BOX_MSEC != time / SMOKE_BOX_MSEC) {
        b->time = time;
        VectorCopy(p, b->mins);
        VectorCopy(p, b->maxs);
        return;
    }
    AddPointToBounds(p, b->mins, b->maxs);
}

// the bounds of the boxes injected in the last 'life' ms, grown by the room
// smoke has to spread and rise after it was injected
static qboolean Smoke_BoxBounds(int now, int life, vec3_t mins, vec3_t maxs) {
    qboolean empty = qtrue;
    int i;

    ClearBounds(mins, maxs);
    for (i = 0; i < SMOKE_BOXES; i++) {
        const smokeBox_t* b = &smoke.boxes[i];
        if (b->time <= 0 || now - b->time > life || b->time > now)
            continue;
        AddPointToBounds(b->mins, mins, maxs);
        AddPointToBounds(b->maxs, mins, maxs);
        empty = qfalse;
    }
    if (empty)
        return qfalse;
    for (i = 0; i < 3; i++) {
        mins[i] -= 150.0f;
        maxs[i] += i == 2 ? 300.0f : 150.0f;
    }
    return qtrue;
}

static void Smoke_ActiveBounds(int now) {
    smoke.frameVolEmpty = !Smoke_BoxBounds(now, SMOKE_BOX_LIFE, smoke.frameVolMin, smoke.frameVolMax);
}

/*
cg_smoke 2: the muzzle particles that reach SMOKE_MUZZLE_HANDOFF in this
step give their smoke to the volume, where they are as they fade out.  One
capsule per opening, from the first of them to the last.
*/
static void Smoke_MuzzleSources(smokeStep_t* step, int t0, int t1) {
    struct {
        int emitter;
        vec3_t a, b;
        int ta, tb;
        float strength, radius;
        vec3_t dir;
    } acc[SMOKE_MAX_SOURCES];
    int numAcc = 0, i, j, first;

    if (smoke.frameMode != 2 || !smoke.numParticles)
        return;

    first = (smoke.particleHead - smoke.numParticles + SMOKE_MAX_PARTICLES) % SMOKE_MAX_PARTICLES;
    for (i = 0; i < smoke.numParticles; i++) {
        const smokeParticle_t* p = &smoke.particles[(first + i) % SMOKE_MAX_PARTICLES];
        int th = p->spawnTime + SMOKE_MUZZLE_HANDOFF;
        vec3_t pos;
        float radius, alpha, rotation, heat, swirl;

        if (p->type != SMOKE_TYPE_MUZZLE || !(p->kind & SMOKE_MUZZLE_GRID) || th <= t0 || th > t1)
            continue;
        Smoke_ParticleState(p, SMOKE_MUZZLE_HANDOFF * 0.001f, pos, &radius, &alpha, &rotation, &heat, &swirl);

        for (j = 0; j < numAcc && acc[j].emitter != p->emitter; j++)
            ;
        if (j == numAcc) {
            if (numAcc == SMOKE_MAX_SOURCES)
                continue;
            numAcc++;
            acc[j].emitter = p->emitter;
            VectorCopy(pos, acc[j].a);
            VectorCopy(pos, acc[j].b);
            acc[j].ta = acc[j].tb = th;
            acc[j].strength = 0.0f;
            acc[j].radius = 0.0f;
            VectorClear(acc[j].dir);
        }
        if (th < acc[j].ta) {
            acc[j].ta = th;
            VectorCopy(pos, acc[j].a);
        }
        if (th >= acc[j].tb) {
            acc[j].tb = th;
            VectorCopy(pos, acc[j].b);
        }
        acc[j].strength += Com_Clamp(0.0f, 2.0f, p->strength);
        acc[j].radius = MAX(acc[j].radius, radius);
        VectorAdd(acc[j].dir, p->velocity, acc[j].dir);
    }

    for (j = 0; j < numAcc && step->numSources < SMOKE_MAX_SOURCES; j++) {
        float* s = step->sources[step->numSources * 3];
        float n = VectorLength(acc[j].dir);

        VectorCopy(acc[j].a, s);
        s[3] = MAX(acc[j].radius, 6.0f);
        VectorCopy(acc[j].b, s + 4);
        s[7] = 0.5f * MIN(acc[j].strength, 3.0f);            // density
        // what is left of the blast's push, and the warm air rising
        if (n > 0.001f)
            VectorScale(acc[j].dir, 6.0f / n, s + 8);
        else
            VectorClear(s + 8);
        s[10] += 10.0f;
        s[11] = 0.12f * MIN(acc[j].strength, 3.0f);          // heat
        step->numSources++;
        Smoke_AddBox(t1, acc[j].a);
        Smoke_AddBox(t1, acc[j].b);
    }
}

static void Smoke_BuildStep(smokeStep_t* step, int t0, int t1) {
    int i;

    step->numSources = 0;
    for (i = 0; i < SMOKE_MAX_EMITTERS && step->numSources < SMOKE_MAX_SOURCES; i++) {
        const smokeEmitter_t* e = &smoke.emitters[i];
        const smokeEvent_t* last;
        vec3_t a, b;
        int ta, tb;
        float* s;
        qboolean grenade;

        if (!e->active || !e->count)
            continue;
        last = &e->hist[e->count - 1];
        ta = MAX(t0, e->hist[0].time);
        tb = MIN(t1, last->time);
        if (tb <= ta && !(e->count == 1 && last->time > t0 && last->time <= t1))
            continue;
        if (!Smoke_EmitterPos(e, ta, a) || !Smoke_EmitterPos(e, MAX(ta, tb), b))
            continue;

        grenade = last->type == SMOKE_TYPE_GRENADE;
        s = step->sources[step->numSources * 3];
        s[0] = a[0];
        s[1] = a[1];
        s[2] = a[2];
        s[3] = grenade ? 20.0f : 16.0f;           // radius
        s[4] = b[0];
        s[5] = b[1];
        s[6] = b[2];
        s[7] = grenade ? 0.4f : 0.9f;             // density
        s[8] = last->velocity[0] * 0.06f;
        s[9] = last->velocity[1] * 0.06f;
        s[10] = last->velocity[2] * 0.06f;
        s[11] = grenade ? 0.1f : 0.6f;            // heat: the rocket motor
        step->numSources++;

        Smoke_AddBox(t1, a);
        Smoke_AddBox(t1, b);
    }

    Smoke_MuzzleSources(step, t0, t1);

    // players and missiles near the smoke push it
    step->numMovers = 0;
    for (i = 0; i < SMOKE_MAX_MOVER_SLOTS && step->numMovers < SMOKE_MAX_MOVERS; i++) {
        const smokeEmitter_t* e = &smoke.movers[i];
        const smokeEvent_t* last;
        vec3_t pos, vel, a, b, pa, va;
        float r;
        float* m;

        if (!e->active || !e->count || !Smoke_MoverPos(e, t1, pos, vel))
            continue;
        last = &e->hist[e->count - 1];

        if (last->type == SMOKE_TYPE_PLAYER) {
            r = MAX(last->maxs[0], 8.0f) + 2.0f;
            VectorCopy(pos, a);
            VectorCopy(pos, b);
            a[2] += last->mins[2] + r;
            b[2] += last->maxs[2] - r;
            if (b[2] < a[2])
                b[2] = a[2];
        } else {
            // the sweep of this step is the tunnel
            r = last->radius;
            if (!Smoke_MoverPos(e, t0, pa, va))
                VectorCopy(pos, pa);
            VectorCopy(pa, a);
            VectorCopy(pos, b);
        }

        if (smoke.frameVolEmpty || b[0] + r < smoke.frameVolMin[0] - 64.0f || b[1] + r < smoke.frameVolMin[1] - 64.0f ||
            b[2] + r < smoke.frameVolMin[2] - 64.0f || b[0] - r > smoke.frameVolMax[0] + 64.0f ||
            b[1] - r > smoke.frameVolMax[1] + 64.0f || b[2] - r > smoke.frameVolMax[2] + 64.0f)
            continue;

        m = step->movers[step->numMovers * 3];
        VectorCopy(a, m);
        m[3] = r;
        VectorCopy(b, m + 4);
        m[7] = last->type == SMOKE_TYPE_PLAYER ? 1.0f : 2.0f;
        VectorCopy(vel, m + 8);
        m[11] = 0.0f;
        step->numMovers++;
    }

    // explosions and rails of the last moments
    step->numImpulses = 0;
    for (i = 0; i < SMOKE_MAX_IMPULSE_SLOTS && step->numImpulses < SMOKE_MAX_IMPULSES; i++) {
        const smokeImpulse_t* im = &smoke.impulses[i];
        float* m;

        if (!im->type || im->time > t1 || t1 - im->time >= SMOKE_IMPULSE_LIFE)
            continue;
        m = step->impulses[step->numImpulses * 3];
        VectorCopy(im->a, m);
        m[3] = im->radius;
        VectorCopy(im->b, m + 4);
        m[7] = im->type == SMOKE_TYPE_RAIL ? 2.0f : 1.0f;
        m[8] = 1.0f;
        m[9] = (t1 - im->time) * 0.001f;
        m[10] = m[11] = 0.0f;
        step->numImpulses++;
    }
}

static void Smoke_PlanVolume(const trRefdef_t* refdef) {
    const smokeQuality_t* sq = &smokeQualities[(int)Com_Clamp(0, 2, r_smokeVolumeQuality->integer - 1)];
    int target = refdef->time - SMOKE_SIM_LAG;
    int origin[3], i, n = 0;
    vec3_t center;

    smoke.frameNumSteps = 0;
    smoke.frameClear = qfalse;

    if (!smoke.simValid || target < smoke.simTime || target - smoke.simTime > SMOKE_MAX_STEPS * SMOKE_STEP_MSEC) {
        // start over: a new map, a seek or a long stall
        smoke.simTime = target - (target % SMOKE_STEP_MSEC);
        smoke.simValid = qtrue;
        smoke.frameClear = qtrue;
        Com_Memset(smoke.boxes, 0, sizeof(smoke.boxes));
    }

    // the grid sits around the camera, pushed forward a little since smoke
    // behind it is not seen; it moves in whole bricks, so the obstacle
    // bricks line up with it
    VectorMA(refdef->vieworg, sq->size[0] * sq->voxel * 0.25f, refdef->viewaxis[0], center);
    for (i = 0; i < 3; i++)
        origin[i] = ((int)floor(center[i] / (sq->voxel * SMOKE_BRICK) + 0.5f) - sq->size[i] / (2 * SMOKE_BRICK)) * SMOKE_BRICK;

    if (smoke.frameClear) {
        VectorClear(smoke.frameShift);
    } else {
        for (i = 0; i < 3; i++)
            smoke.frameShift[i] = origin[i] - smoke.gridOrigin[i];
    }
    for (i = 0; i < 3; i++) {
        smoke.gridOrigin[i] = origin[i];
        smoke.frameGridMin[i] = origin[i] * sq->voxel;
    }

    /*
    A frame runs the steps that came due, SMOKE_MAX_CATCHUP at most.  Behind
    by more (a slow frame, a stall), the last one takes the rest of the way:
    the trails of all that time go in, what fades fades for all of it, and
    the smoke moves no more than SMOKE_FOLD_MSEC.  Without the cap a stall
    meant as many steps the next frame, a longer frame and more steps
    (PERF-08).  Captures and smooth play run one or two steps a frame.
    */
    smoke.frameStepTime = (smoke.simTime % 1000000) * 0.001f;
    {
        int start = smoke.simTime;
        int end = target - (target % SMOKE_STEP_MSEC);

        while (smoke.simTime < end) {
            smokeStep_t* st = &smoke.steps[n];
            int t1 = n == SMOKE_MAX_CATCHUP - 1 ? end : smoke.simTime + SMOKE_STEP_MSEC;

            Smoke_BuildStep(st, smoke.simTime, t1);
            st->span = (t1 - smoke.simTime) * 0.001f;
            st->dt = MIN(t1 - smoke.simTime, SMOKE_FOLD_MSEC) * 0.001f;
            st->time = smoke.frameStepTime + (smoke.simTime - start) * 0.001f;
            smoke.simTime = t1;
            n++;
        }
    }
    smoke.frameNumSteps = n;
    Smoke_ActiveBounds(smoke.simTime);

    // the voxels the pressure solve and the lighting cover
    for (i = 0; i < 3; i++) {
        if (smoke.frameVolEmpty) {
            smoke.frameBoxMin[i] = smoke.frameBoxMax[i] = 0;
            continue;
        }
        smoke.frameBoxMin[i] = (int)Com_Clamp(1, sq->size[i] - 1, floor((smoke.frameVolMin[i] - smoke.frameGridMin[i]) / sq->voxel));
        smoke.frameBoxMax[i] = (int)Com_Clamp(1, sq->size[i] - 1, ceil((smoke.frameVolMax[i] - smoke.frameGridMin[i]) / sq->voxel) + 1);
        if (smoke.frameBoxMax[i] <= smoke.frameBoxMin[i])
            smoke.frameBoxMin[i] = smoke.frameBoxMax[i] = 0;
    }

    // Smoke outside the boxes that will still be alive SMOKE_BOX_FADE from
    // now is about to be cut away with its box: it fades out on the way
    // instead of vanishing at once.
    {
        vec3_t kmin, kmax;
        qboolean keep = !smoke.frameVolEmpty && Smoke_BoxBounds(smoke.simTime, SMOKE_BOX_LIFE - SMOKE_BOX_FADE, kmin, kmax);

        for (i = 0; i < 3; i++) {
            if (!keep) {
                smoke.frameKeepMin[i] = smoke.frameKeepMax[i] = 0;
                continue;
            }
            smoke.frameKeepMin[i] = (int)floor((kmin[i] - smoke.frameGridMin[i]) / sq->voxel);
            smoke.frameKeepMax[i] = (int)ceil((kmax[i] - smoke.frameGridMin[i]) / sq->voxel) + 1;
        }
    }

    if (smoke.quality == (int)(sq - smokeQualities))
        Smoke_UpdateObstacles(smoke.gridOrigin, sq->voxel, smoke.frameVolMin, smoke.frameVolMax, smoke.frameVolEmpty);
}

/*
Called once per world scene, after the cgame has added its entities.
*/
static void Smoke_BeginScene(const trRefdef_t* refdef);

void R_SmokeBeginScene(const trRefdef_t* refdef) {
    Uint64 t0 = r_smokeStats->integer ? SDL_GetPerformanceCounter() : 0;

    Smoke_BeginScene(refdef);
    if (t0)
        smoke.statCpu += (SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency();
}

static void Smoke_BeginScene(const trRefdef_t* refdef) {
    int mode = R_SmokeMode();
    int i;

    smoke.framePending = qfalse;

    if (mode <= 0) {
        smoke.numEvents = 0;
        if (smoke.numParticles || smoke.simValid)
            Smoke_Clear();
        smoke.frameMode = 0;
        return;
    }

    // a seek back, or a jump ahead longer than any smoke lives
    if (smoke.timeValid && (refdef->time < smoke.lastTime || refdef->time - smoke.lastTime > 4000))
        Smoke_Clear();
    smoke.lastTime = refdef->time;
    smoke.timeValid = qtrue;

    if (mode != smoke.frameMode) {
        Smoke_Clear();
        smoke.frameMode = mode;
    }

    for (i = 0; i < smoke.numEvents; i++)
        Smoke_AcceptEvent(&smoke.events[i], mode);
    smoke.numEvents = 0;

    Smoke_TestTrails(refdef, mode);

    // forget trails that ended long ago, and players and missiles gone
    for (i = 0; i < SMOKE_MAX_EMITTERS; i++) {
        smokeEmitter_t* e = &smoke.emitters[i];
        if (e->active && e->count && refdef->time - e->hist[e->count - 1].time > 1000)
            e->active = qfalse;
    }
    for (i = 0; i < SMOKE_MAX_MOVER_SLOTS; i++) {
        smokeEmitter_t* e = &smoke.movers[i];
        if (e->active && e->count && refdef->time - e->hist[e->count - 1].time > 1000)
            e->active = qfalse;
    }
    for (i = 0; i < SMOKE_MAX_MUZZLES; i++) {
        smokeMuzzle_t* m = &smoke.muzzles[i];
        if (m->active && m->count && refdef->time - m->hist[m->count - 1].time > 1000)
            m->active = qfalse;
    }

    // The missiles themselves: their glow sprites write no depth, so the
    // smoke passes are told where they are and keep the smoke behind them
    // from covering them.
    smoke.frameNumHeads = 0;
    for (i = 0; i < SMOKE_MAX_EMITTERS && smoke.frameNumHeads < SMOKE_MAX_HEADS; i++) {
        const smokeEmitter_t* e = &smoke.emitters[i];
        const smokeEvent_t* last;
        float* h;
        float dt;

        if (!e->active || !e->count)
            continue;
        last = &e->hist[e->count - 1];
        // a grenade has no motor to glow
        if (refdef->time - last->time > 60 || last->type != SMOKE_TYPE_ROCKET)
            continue;
        dt = (refdef->time - last->time) * 0.001f;
        h = smoke.frameHeads[smoke.frameNumHeads++];
        VectorMA(last->origin, dt, last->velocity, h);
        h[3] = SMOKE_HEAD_RADIUS;
    }

    if (r_smokeStats->integer >= 2) {
        int active = 0, newest = -1;
        for (i = 0; i < SMOKE_MAX_EMITTERS; i++) {
            if (smoke.emitters[i].active && smoke.emitters[i].count) {
                active++;
                newest = MAX(newest, smoke.emitters[i].hist[smoke.emitters[i].count - 1].time);
            }
        }
        int movers = 0, solid = 0, built = 0;
        for (i = 0; i < SMOKE_MAX_MOVER_SLOTS; i++)
            movers += smoke.movers[i].active;
        for (i = 0; i < smoke.numBrickSlots; i++) {
            built += smoke.brickKeys[i][3] != 0;
            solid += smoke.brickKeys[i][3] == 1;
        }
        int muzzles = 0, shots = 0;
        for (i = 0; i < SMOKE_MAX_MUZZLES; i++)
            muzzles += smoke.muzzles[i].active;
        int muzzleParticles = 0;
        for (i = 0; i < smoke.numParticles; i++)
            muzzleParticles += smoke.particles[(smoke.particleHead - 1 - i + SMOKE_MAX_PARTICLES) % SMOKE_MAX_PARTICLES].type == SMOKE_TYPE_MUZZLE;
        for (i = 0; i < SMOKE_MAX_SHOTS; i++)
            shots += smoke.shots[i].strength > 0.0f && refdef->time - smoke.shots[i].time < SMOKE_SHOT_LIFE && smoke.shots[i].time <= refdef->time;
        ri.Printf(PRINT_ALL, "smoke debug: time %i  emitters %i  newest event %i  heads %i  movers %i  muzzles %i (%i particles, ring drawn %i)  shot trails %i  particles %i drawn %i  obstacle bricks %i/%i built, %i solid  brushes %i\n",
                  refdef->time, active, newest, smoke.frameNumHeads, movers, muzzles, muzzleParticles, smoke.frameRingDrawn, shots, smoke.numParticles, smoke.frameNumParticles, built, smoke.numBrickSlots, solid, smoke.bsp.numBrushes);
    }

    if (mode == 1) {
        Smoke_BuildParticles(refdef);
    } else {
        // the volume first: its steps read the muzzle particles that hand
        // their smoke over, before the dead ones are retired
        Smoke_PlanVolume(refdef);
        Smoke_BuildParticles(refdef);
    }

    smoke.framePending = qtrue;
}

/*
=============================================================================

Back end

=============================================================================
*/

typedef struct {
    vec4_t lightParams;
    vec4_t sunParams;
    vec3_t sunDir;
    vec3_t sunColor;
    qboolean shadows;
} smokeLight_t;

static void Smoke_SetupLight(smokeLight_t* l) {
    Com_Memset(l, 0, sizeof(*l));

    Smoke_BuildLightGrid();

    l->lightParams[0] = smoke.gridTex[0] ? 1.0f : 0.0f;
    l->lightParams[1] = 1.0f;
    l->lightParams[2] = tr.identityLight * 32.0f / 255.0f;
    l->lightParams[3] = 0.3f;

    l->shadows = R_SUNLIGHT_MODE() && (backEnd.viewParms.flags & VPF_USESUNLIGHT) && tr.sunShadowDepthImage[0] && tr.sunShadowDepthImage[3];
    l->sunParams[0] = l->shadows ? 1.0f : 0.0f;
    // how much the volume shades itself towards its light
    l->sunParams[2] = Com_Clamp(0.0f, 4.0f, r_smokeSelfShadow->value);

    // A map sun is already in the light grid.  A forced sun is not.
    if (r_forceSun->integer && VectorLength(backEnd.refdef.sunCol) > 0.0f) {
        l->sunParams[1] = 1.0f;
        VectorCopy(backEnd.refdef.sunDir, l->sunDir);
        VectorScale(backEnd.refdef.sunCol, 0.5f, l->sunColor);
    }
}

static void Smoke_ApplyLight(const smokeProgram_t* p, const smokeLight_t* l) {
    Smoke_SetVec4(p, SU_LIGHTPARAMS, l->lightParams[0], l->lightParams[1], l->lightParams[2], l->lightParams[3]);
    Smoke_SetVec3(p, SU_GRIDSCALE, smoke.gridScale);
    Smoke_SetVec3(p, SU_GRIDOFFSET, smoke.gridOffset);
    Smoke_SetVec4(p, SU_SUNPARAMS, l->sunParams[0], l->sunParams[1], l->sunParams[2], 0.0f);
    Smoke_SetVec3(p, SU_SUNDIR, l->sunDir);
    Smoke_SetVec3(p, SU_SUNCOLOR, l->sunColor);

    if (smoke.gridTex[0]) {
        Smoke_BindTexture(STMU_GRID_AMBIENT, GL_TEXTURE_3D, smoke.gridTex[0]);
        Smoke_BindTexture(STMU_GRID_DIRECTED, GL_TEXTURE_3D, smoke.gridTex[1]);
        Smoke_BindTexture(STMU_GRID_DIR, GL_TEXTURE_3D, smoke.gridTex[2]);
    } else {
        // the samplers must still see a 3D texture
        GLuint t = smoke.emptyTex;
        Smoke_BindTexture(STMU_GRID_AMBIENT, GL_TEXTURE_3D, t);
        Smoke_BindTexture(STMU_GRID_DIRECTED, GL_TEXTURE_3D, t);
        Smoke_BindTexture(STMU_GRID_DIR, GL_TEXTURE_3D, t);
    }

    if (l->shadows) {
        Smoke_SetMat4(p, SU_SHADOWMVP, backEnd.refdef.sunShadowMvp[0]);
        Smoke_SetMat4(p, SU_SHADOWMVP2, backEnd.refdef.sunShadowMvp[1]);
        Smoke_SetMat4(p, SU_SHADOWMVP3, backEnd.refdef.sunShadowMvp[2]);
        Smoke_SetMat4(p, SU_SHADOWMVP4, backEnd.refdef.sunShadowMvp[3]);
        Smoke_BindTexture(STMU_SHADOW1, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW2, GL_TEXTURE_2D, tr.sunShadowDepthImage[1]->texnum);
        Smoke_BindTexture(STMU_SHADOW3, GL_TEXTURE_2D, tr.sunShadowDepthImage[2]->texnum);
        Smoke_BindTexture(STMU_SHADOW4, GL_TEXTURE_2D, tr.sunShadowDepthImage[3]->texnum);
    } else if (tr.sunShadowDepthImage[0]) {
        // shadow samplers need depth textures bound even when unused
        Smoke_BindTexture(STMU_SHADOW1, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW2, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW3, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
        Smoke_BindTexture(STMU_SHADOW4, GL_TEXTURE_2D, tr.sunShadowDepthImage[0]->texnum);
    }
}

static void Smoke_ViewInfo(const smokeProgram_t* p) {
    // z: game time in seconds, wrapped, for noise that drifts
    Smoke_SetVec4(p, SU_VIEWINFO, backEnd.viewParms.zFar / r_znear->value, backEnd.viewParms.zFar,
                  (backEnd.refdef.time % 100000) * 0.001f, 0.0f);
    Smoke_SetVec3(p, SU_VIEWORIGIN, backEnd.viewParms.or.origin);
    Smoke_SetVec3(p, SU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
}

// the part of the reduced resolution target that matches the viewport
static void Smoke_SmallBox(ivec4_t box, int divisor, ivec4_t small) {
    small[0] = box[0] / divisor;
    small[1] = box[1] / divisor;
    small[2] = MAX(1, box[2] / divisor);
    small[3] = MAX(1, box[3] / divisor);
}

#define SMOKE_SPAN_ROW 32
#define SMOKE_MAX_SPANS 160
typedef struct smokeSpans_s {
    int numRows;
    int x0[SMOKE_MAX_SPANS], x1[SMOKE_MAX_SPANS];   // pixels, x1 > x0 when the row has smoke
} smokeSpans_t;

// premultiplied smoke from the reduced resolution target over the scene
static void Smoke_Composite(FBO_t* fbo, ivec4_t box, ivec4_t small, const smokeSpans_t* spans) {
    const smokeProgram_t* p = &smoke.compositeProgram;

    Smoke_Use(p);
    Smoke_SetVec4(p, SU_EFFECTRECT, small[0] / (float)smoke.colorWidth, small[1] / (float)smoke.colorHeight,
                  small[2] / (float)smoke.colorWidth, small[3] / (float)smoke.colorHeight);
    Smoke_BindTexture(STMU_COLOR, GL_TEXTURE_2D, smoke.colorTex);

    FBO_Bind(fbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    {
        int r = 0;

        // one draw per run of rows with about the same span
        while (r < spans->numRows) {
            int r1 = r + 1, x0 = spans->x0[r], x1 = spans->x1[r];

            if (x1 <= x0) {
                r++;
                continue;
            }
            while (r1 < spans->numRows && spans->x1[r1] > spans->x0[r1] &&
                   abs(spans->x0[r1] - x0) < 64 && abs(spans->x1[r1] - x1) < 64) {
                x0 = MIN(x0, spans->x0[r1]);
                x1 = MAX(x1, spans->x1[r1]);
                r1++;
            }
            x0 = MAX(0, x0);
            x1 = MIN(box[2], x1);
            if (x1 > x0) {
                int y0 = r * SMOKE_SPAN_ROW, y1 = MIN(box[3], r1 * SMOKE_SPAN_ROW);
                qglScissor(box[0] + x0, box[1] + y0, x1 - x0, y1 - y0);
                qglDrawArrays(GL_TRIANGLES, 0, 3);
            }
            r = r1;
        }
    }
    qglBindVertexArray(0);
    Smoke_Mark(ST_UPSAMPLE);
}

/*
The dynamic lights the smoke takes, SMOKE_MAX_DLIGHTS at most.  The scene can
hold more (a rail beam alone is a row of up to eight), so they are ranked by
what they give the smoke: brightness, and how far their sphere reaches into
the box that holds it (mins/maxs; empty: any box).  The ones that cannot reach
it are left out, which also spares the shaders' loop.  Near the cap the last
ones fade with their score's margin over the first one left out (at most the
last four places), the same soft knee as cg_lightFx, so a light crossing the
cap does not pop in the smoke.
*/
static void Smoke_SetDlights(const smokeProgram_t* p, const vec3_t mins, const vec3_t maxs, qboolean bounded) {
    vec4_t dl[SMOKE_MAX_DLIGHTS], dc[SMOKE_MAX_DLIGHTS];
    float score[MAX_DLIGHTS];
    int order[MAX_DLIGHTS];
    int i, j, n = 0, numDl = 0;
    float cut, knee;

    for (i = 0; i < backEnd.refdef.num_dlights && i < MAX_DLIGHTS; i++) {
        const dlight_t* d = &backEnd.refdef.dlights[i];
        float lum = MAX(d->color[0], MAX(d->color[1], d->color[2]));
        float dist2 = 0.0f, r = d->radius * 1.2f;   // the shaders fade out by 1.1-1.2 r
        float s;

        if (lum <= 0.0f || d->radius <= 0.0f)
            continue;
        if (bounded) {
            for (j = 0; j < 3; j++) {
                float e = d->origin[j] < mins[j] ? mins[j] - d->origin[j] : d->origin[j] > maxs[j] ? d->origin[j] - maxs[j] : 0.0f;
                dist2 += e * e;
            }
            if (dist2 >= r * r)
                continue;
        }
        // light at the nearest smoke, as the shaders fall off (r^2 / d^2,
        // flat inside 64 units), and how much of its sphere is left there
        s = lum * d->radius * d->radius / MAX(dist2, 64.0f * 64.0f) * (1.0f - sqrt(dist2) / r);
        // insertion by score, highest first
        for (j = n; j > 0 && score[j - 1] < s; j--) {
            score[j] = score[j - 1];
            order[j] = order[j - 1];
        }
        score[j] = s;
        order[j] = i;
        n++;
    }

    // the knee: 0.6 times the cut wide, but never above the light four
    // places over it, so many lights of about the same weight do not all dim
    cut = n > SMOKE_MAX_DLIGHTS ? score[SMOKE_MAX_DLIGHTS] : 0.0f;
    knee = cut > 0.0f ? MIN(0.6f * cut, score[SMOKE_MAX_DLIGHTS - 4] - cut) : 0.0f;
    for (i = 0; i < n && numDl < SMOKE_MAX_DLIGHTS; i++) {
        const dlight_t* d = &backEnd.refdef.dlights[order[i]];
        float f = 1.0f;

        if (cut > 0.0f) {
            f = score[i] - cut;
            if (f <= 0.0f)
                continue;
            if (f < knee) {
                f /= knee;
                f = f * f * (3.0f - 2.0f * f);
            } else {
                f = 1.0f;
            }
        }
        VectorCopy(d->origin, dl[numDl]);
        dl[numDl][3] = d->radius;
        VectorScale(d->color, f, dc[numDl]);
        dc[numDl][3] = 0.0f;
        numDl++;
    }
    Smoke_SetInt(p, SU_NUMDLIGHTS, numDl);
    Smoke_SetVec4Array(p, SU_DLIGHTS, dl, numDl);
    Smoke_SetVec4Array(p, SU_DLIGHTCOLORS, dc, numDl);
}

/*
The pixels of the viewport a set of spheres can cover, from their clip space
centres: lo/hi in normalised device coordinates.  Returns qfalse when one
reaches the camera, and then all of the viewport may be covered.
*/
static void Smoke_RectClear(vec2_t lo, vec2_t hi) {
    lo[0] = lo[1] = 1.0f;
    hi[0] = hi[1] = -1.0f;
}

static qboolean Smoke_RectAddSphere(const mat4_t mvp, const vec3_t c, float r, vec2_t lo, vec2_t hi) {
    float x = mvp[0] * c[0] + mvp[4] * c[1] + mvp[8] * c[2] + mvp[12];
    float y = mvp[1] * c[0] + mvp[5] * c[1] + mvp[9] * c[2] + mvp[13];
    float w = mvp[3] * c[0] + mvp[7] * c[1] + mvp[11] * c[2] + mvp[15];
    float ex, ey;

    if (w < r + 8.0f)
        return w > -r ? qfalse : qtrue;   // behind the camera it covers nothing
    ex = r * fabs(backEnd.viewParms.projectionMatrix[0]) / (w - r);
    ey = r * fabs(backEnd.viewParms.projectionMatrix[5]) / (w - r);
    lo[0] = MIN(lo[0], x / w - ex);
    lo[1] = MIN(lo[1], y / w - ey);
    hi[0] = MAX(hi[0], x / w + ex);
    hi[1] = MAX(hi[1], y / w + ey);
    return qtrue;
}

// the part of box (pixels) inside the rectangle lo..hi, grown by a margin
// for filtering; qfalse when nothing is left
static qboolean Smoke_RectToBox(const vec2_t lo, const vec2_t hi, const ivec4_t box, ivec4_t out) {
    float x0 = Com_Clamp(-1.0f, 1.0f, lo[0]), x1 = Com_Clamp(-1.0f, 1.0f, hi[0]);
    float y0 = Com_Clamp(-1.0f, 1.0f, lo[1]), y1 = Com_Clamp(-1.0f, 1.0f, hi[1]);

    if (x1 <= x0 || y1 <= y0)
        return qfalse;
    out[0] = box[0] + MAX(0, (int)floor((x0 * 0.5f + 0.5f) * box[2]) - 4);
    out[1] = box[1] + MAX(0, (int)floor((y0 * 0.5f + 0.5f) * box[3]) - 4);
    out[2] = MIN(box[0] + box[2], box[0] + (int)ceil((x1 * 0.5f + 0.5f) * box[2]) + 4) - out[0];
    out[3] = MIN(box[1] + box[3], box[1] + (int)ceil((y1 * 0.5f + 0.5f) * box[3]) + 4) - out[1];
    return out[2] > 0 && out[3] > 0;
}

/*
What the composite of cg_smoke 1 covers: a span of pixels per row of
SMOKE_SPAN_ROW pixels, the union of the puffs' screen rectangles.  A trail
across the screen is a thin diagonal band; one rectangle around it would be
most of the screen.
*/

static void Smoke_SpansAdd(smokeSpans_t* sp, const ivec4_t box, const vec2_t lo, const vec2_t hi) {
    int x0 = (int)floor((Com_Clamp(-1.0f, 1.0f, lo[0]) * 0.5f + 0.5f) * box[2]) - 2;
    int x1 = (int)ceil((Com_Clamp(-1.0f, 1.0f, hi[0]) * 0.5f + 0.5f) * box[2]) + 2;
    int y0 = (int)floor((Com_Clamp(-1.0f, 1.0f, lo[1]) * 0.5f + 0.5f) * box[3]) - 2;
    int y1 = (int)ceil((Com_Clamp(-1.0f, 1.0f, hi[1]) * 0.5f + 0.5f) * box[3]) + 2;
    int r;

    if (x1 <= x0 || y1 <= y0)
        return;
    for (r = MAX(0, y0 / SMOKE_SPAN_ROW); r <= y1 / SMOKE_SPAN_ROW && r < sp->numRows; r++) {
        if (sp->x1[r] <= sp->x0[r]) {
            sp->x0[r] = x0;
            sp->x1[r] = x1;
        } else {
            sp->x0[r] = MIN(sp->x0[r], x0);
            sp->x1[r] = MAX(sp->x1[r], x1);
        }
    }
}

/*
Particles go to a half resolution target first: smoke is soft, and the
overlapping puffs of a busy fight would otherwise cost a lot of fill rate.
*/
static void Smoke_DrawParticles(FBO_t* fbo, ivec4_t box) {
    const smokeProgram_t* p = &smoke.particleProgram;
    smokeLight_t light;
    mat4_t mvp;
    vec3_t right;
    ivec4_t small, rect;
    static smokeSpans_t spans;
    const int divisor = 2;

    if (!smoke.frameNumParticles || !Smoke_EnsureColorTarget(divisor))
        return;
    Smoke_SmallBox(box, divisor, small);

    qglTextureSubImage2DEXT(smoke.dataTex, GL_TEXTURE_2D, 0, 0, 0, SMOKE_PARTICLE_TEXELS, smoke.frameNumParticles, GL_RGBA, GL_FLOAT, smoke.particleData);

    Smoke_Use(p);
    Smoke_SetupLight(&light);
    Smoke_ApplyLight(p, &light);

    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, mvp);
    Smoke_SetMat4(p, SU_MVP, mvp);

    // Only the part of the screen the puffs can reach is drawn and put
    // over the scene: on a multisampled HDR target even a full screen pass
    // that leaves most pixels alone costs a tenth of a millisecond.
    {
        vec2_t lo, hi;
        qboolean partial = qtrue;
        int i;

        Smoke_RectClear(lo, hi);
        Com_Memset(&spans, 0, sizeof(spans));
        spans.numRows = MIN(SMOKE_MAX_SPANS, (box[3] + SMOKE_SPAN_ROW - 1) / SMOKE_SPAN_ROW);
        for (i = 0; i < smoke.frameNumParticles && partial; i++) {
            const float* d = smoke.particleData + i * SMOKE_PARTICLE_TEXELS * 4;
            vec2_t plo, phi;

            // the corner of the quad (0.96 radius, turned), plus how far
            // the curl noise can swirl it
            Smoke_RectClear(plo, phi);
            partial = Smoke_RectAddSphere(mvp, d, d[3] * 1.36f + d[7] * 1.8f + VectorLength(d + 13), plo, phi);
            if (!partial || phi[0] <= plo[0])
                continue;
            Smoke_SpansAdd(&spans, box, plo, phi);
            lo[0] = MIN(lo[0], plo[0]);
            lo[1] = MIN(lo[1], plo[1]);
            hi[0] = MAX(hi[0], phi[0]);
            hi[1] = MAX(hi[1], phi[1]);
        }
        if (partial && !Smoke_RectToBox(lo, hi, box, rect))
            return;
        if (!partial) {
            // a puff around the camera: all of it
            Com_Memcpy(rect, box, sizeof(ivec4_t));
            for (i = 0; i < spans.numRows; i++) {
                spans.x0[i] = 0;
                spans.x1[i] = box[2];
            }
        }
    }
    Smoke_ViewInfo(p);
    VectorScale(backEnd.viewParms.or.axis[1], -1.0f, right);
    Smoke_SetVec3(p, SU_VIEWRIGHT, right);
    Smoke_SetVec3(p, SU_VIEWUP, backEnd.viewParms.or.axis[2]);
    Smoke_SetVec4(p, SU_DEPTHRECT, (float)divisor / glConfig.vidWidth, (float)divisor / glConfig.vidHeight, 0.0f, 0.0f);
    Smoke_SetVec4(p, SU_SMOKECOLOR, 0.78f, 0.77f, 0.75f, Com_Clamp(0.0f, 4.0f, r_smokeOpacity->value));

    Smoke_SetDlights(p, smoke.frameParticleMin, smoke.frameParticleMax, !smoke.frameParticleEmpty);
    Smoke_SetInt(p, SU_NUMHEADS, smoke.midScene ? 0 : smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);

    Smoke_BindTexture(STMU_DATA, GL_TEXTURE_2D, smoke.dataTex);
    Smoke_BindTexture(STMU_MAP_A, GL_TEXTURE_2D, smoke.mapA->texnum);
    Smoke_BindTexture(STMU_MAP_B, GL_TEXTURE_2D, smoke.mapB->texnum);
    Smoke_BindTexture(STMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    FBO_Bind(&smoke.colorFbo);
    qglViewport(small[0], small[1], small[2], small[3]);
    // the rectangle at this resolution, one texel more around it for the
    // bilinear read back
    qglScissor(MAX(small[0], rect[0] / divisor - 1), MAX(small[1], rect[1] / divisor - 1),
               MIN(small[2], rect[2] / divisor + 3), MIN(small[3], rect[3] / divisor + 3));
    qglClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    qglClear(GL_COLOR_BUFFER_BIT);
    qglClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);

    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    qglDrawArrays(GL_TRIANGLES, 0, smoke.frameNumParticles * 6);
    qglBindVertexArray(0);
    Smoke_Mark(ST_PARTICLES);

    Smoke_Composite(fbo, box, small, &spans);
}

// what every compute pass needs to know about the grid
static void Smoke_SimCommon(const smokeProgram_t* p) {
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    int obstacleOrigin[3], i;

    for (i = 0; i < 3; i++)
        obstacleOrigin[i] = Smoke_Mod(smoke.gridOrigin[i], smoke.gridSize[i]);
    Smoke_Use(p);
    Smoke_SetIVec3(p, SU_GRIDSIZE, smoke.gridSize);
    Smoke_SetFloat(p, SU_VOXELSIZE, sq->voxel);
    Smoke_SetVec3(p, SU_GRIDMIN, smoke.frameGridMin);
    Smoke_SetIVec3(p, SU_OBSTACLEORIGIN, obstacleOrigin);
}

static void Smoke_Dispatch(const smokeProgram_t* p, const int* boxMin, const int* boxMax, int local) {
    int groups[3], i;

    for (i = 0; i < 3; i++) {
        int n = boxMax[i] - boxMin[i];
        if (n <= 0)
            return;
        groups[i] = (n + (i == 2 && local == 8 ? 3 : local - 1)) / (i == 2 && local == 8 ? 4 : local);
    }
    Smoke_SetIVec3(p, SU_BOXMIN, boxMin);
    Smoke_SetIVec3(p, SU_BOXMAX, boxMax);
    sDispatchCompute(groups[0], groups[1], groups[2]);
}

static void Smoke_Barrier(void) {
    sMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
}

// the box around two boxes, either of which may be empty (min = max)
static void Smoke_UnionBox(const int* aMin, const int* aMax, const int* bMin, const int* bMax, int* outMin, int* outMax) {
    qboolean aEmpty = aMax[0] <= aMin[0] || aMax[1] <= aMin[1] || aMax[2] <= aMin[2];
    qboolean bEmpty = bMax[0] <= bMin[0] || bMax[1] <= bMin[1] || bMax[2] <= bMin[2];
    int i;

    for (i = 0; i < 3; i++) {
        if (aEmpty && bEmpty) {
            outMin[i] = outMax[i] = 0;
        } else if (aEmpty) {
            outMin[i] = bMin[i];
            outMax[i] = bMax[i];
        } else if (bEmpty) {
            outMin[i] = aMin[i];
            outMax[i] = aMax[i];
        } else {
            outMin[i] = MIN(aMin[i], bMin[i]);
            outMax[i] = MAX(aMax[i], bMax[i]);
        }
    }
}

/*
Rebuilds the occupancy cells that can see a change in the voxels from
changedMin to changedMax: a cell reaches one voxel past its sides, as far as
a trilinear read inside it does.
*/
static void Smoke_BuildOccupancy(const int* changedMin, const int* changedMax) {
    const smokeProgram_t* p = &smoke.simPrograms[SP_OCCUPANCY];
    int cmin[3], cmax[3], i;

    for (i = 0; i < 3; i++) {
        if (changedMax[i] <= changedMin[i])
            return;
        cmin[i] = MAX(0, changedMin[i] / SMOKE_OCC_CELL - 1);
        cmax[i] = MIN(smoke.occSize[i], (changedMax[i] + SMOKE_OCC_CELL) / SMOKE_OCC_CELL);
    }

    Smoke_SimCommon(p);
    Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[smoke.current]);
    sBindImageTexture(6, smoke.occupancyTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
    Smoke_Dispatch(p, cmin, cmax, 4);
    Smoke_Barrier();
}

/*
The fixed steps of game time that came due this frame.  Each is an advection
and forces pass over the part of the grid that can hold smoke (all of it when
the grid moved), then a pressure projection over that part.  Last, the
occupancy of the part of the grid the steps wrote.
*/
static void Smoke_RunSteps(void) {
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    const smokeProgram_t* p;
    static const int noShift[3] = {0, 0, 0};
    static const int zero[3] = {0, 0, 0};
    qboolean project = smoke.frameBoxMax[0] > smoke.frameBoxMin[0] && sq->jacobi + sq->fineJacobi > 0;
    float interact = Com_Clamp(0.0f, 2.0f, r_smokeInteraction->value);
    float turbulence = Com_Clamp(0.0f, 2.0f, r_smokeTurbulence->value);
    int coarseMin[3], coarseMax[3];
    int changedMin[3] = {0, 0, 0}, changedMax[3] = {0, 0, 0};
    int i, k, j;

    // the coarse cells over the box, and one more around it, so the
    // trilinear read back never reaches a cell the solve did not touch
    for (i = 0; i < 3; i++) {
        coarseMin[i] = MAX(0, smoke.frameBoxMin[i] / 2 - 1);
        coarseMax[i] = MIN(smoke.coarseSize[i], (smoke.frameBoxMax[i] + 1) / 2 + 1);
    }

    Smoke_UploadObstacles();
    Smoke_BindTexture(STMU_NOISE, GL_TEXTURE_3D, smoke.noiseTex);
    Smoke_BindTexture(STMU_OBSTACLE, GL_TEXTURE_3D, smoke.obstacleTex);

    if (smoke.frameClear) {
        p = &smoke.simPrograms[SP_CLEAR];
        Smoke_SimCommon(p);
        for (k = 0; k < 2; k++) {
            sBindImageTexture(0, smoke.velTex[k], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
            sBindImageTexture(1, smoke.scalarTex[k], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
            Smoke_Dispatch(p, zero, smoke.gridSize, 8);
            VectorClear(smoke.dirtyMin[k]);
            VectorClear(smoke.dirtyMax[k]);
        }
        // the curl of the last step too, through the velocity slot
        sBindImageTexture(0, smoke.curlTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        Smoke_Dispatch(p, zero, smoke.gridSize, 8);
        VectorClear(smoke.curlShift);
        Smoke_Barrier();
        Smoke_Mark(ST_STEP);
        VectorCopy(smoke.gridSize, changedMax);
    }

    for (i = 0; i < smoke.frameNumSteps || (i == 0 && (smoke.frameShift[0] || smoke.frameShift[1] || smoke.frameShift[2])); i++) {
        const smokeStep_t* st = &smoke.steps[i];
        int src = smoke.current, dst = smoke.current ^ 1;
        qboolean moveOnly = i >= smoke.frameNumSteps;   // a grid that moved without a step
        qboolean shift = i == 0 && (smoke.frameShift[0] || smoke.frameShift[1] || smoke.frameShift[2]);
        int stepMin[3], stepMax[3];

        p = &smoke.simPrograms[SP_STEP];
        Smoke_SimCommon(p);
        Smoke_SetIVec3(p, SU_SHIFT, i == 0 ? smoke.frameShift : noShift);
        // outside the box that can hold smoke there is none: just clear it
        Smoke_SetIVec3(p, SU_ACTIVEMIN, smoke.frameBoxMin);
        Smoke_SetIVec3(p, SU_ACTIVEMAX, smoke.frameBoxMax);
        Smoke_SetIVec3(p, SU_KEEPMIN, smoke.frameKeepMin);
        Smoke_SetIVec3(p, SU_KEEPMAX, smoke.frameKeepMax);
        if (shift)
            VectorAdd(smoke.curlShift, smoke.frameShift, smoke.curlShift);
        if (moveOnly) {
            // the age of the smoke (velocity w) is carried over unchanged
            Smoke_SetVec4(p, SU_TURBULENCE, 0.0f, turbulence > 0.0f ? 1.0f : 0.0f, 0.0f, 0.0f);
            Smoke_SetVec4(p, SU_STEP, 0.0f, smoke.frameStepTime, 1.0f, 1.0f);
            Smoke_SetVec4(p, SU_FORCES, 0.0f, 0.0f, 0.0f, 1.0f);
            Smoke_SetVec4(p, SU_INTERACT, 0.0f, 0.0f, 1.0f, 0.0f);
            Smoke_SetInt(p, SU_NUMSOURCES, 0);
            Smoke_SetInt(p, SU_NUMMOVERS, 0);
            Smoke_SetInt(p, SU_NUMIMPULSES, 0);
        } else {
            // what fades, fades over the whole span of the step
            float span = st->span;

            Smoke_SetVec4(p, SU_STEP, st->dt, st->time, exp(-1.0f * span), exp(-11.0f * span));
            // keep per step: density lasts about 2.5 s, heat about a fifth of a second
            Smoke_SetVec4(p, SU_FORCES, 160.0f, 6.0f, 90.0f, exp(-1.2f * span));
            // z: what is left per step of smoke on its way out, ~2% after the fade
            Smoke_SetVec4(p, SU_INTERACT, project ? 0.35f : 0.0f, interact, exp(-4.0f * span * 1000.0f / (float)SMOKE_BOX_FADE), 0.0f);
            // x: turbulence, y: what is left per step of the youth of new
            // smoke (velocity w), which fades over about half a second
            Smoke_SetVec4(p, SU_TURBULENCE, turbulence, turbulence > 0.0f ? exp(-span / 0.5f) : 0.0f, 0.0f, 0.0f);
            Smoke_SetInt(p, SU_NUMSOURCES, st->numSources);
            Smoke_SetVec4Array(p, SU_SOURCES, st->sources, st->numSources * 3);
            Smoke_SetInt(p, SU_NUMMOVERS, interact > 0.0f ? st->numMovers : 0);
            Smoke_SetVec4Array(p, SU_MOVERS, st->movers, st->numMovers * 3);
            Smoke_SetInt(p, SU_NUMIMPULSES, interact > 0.0f ? st->numImpulses : 0);
            Smoke_SetVec4Array(p, SU_IMPULSES, st->impulses, st->numImpulses * 3);
        }

        Smoke_BindTexture(STMU_VELOCITY, GL_TEXTURE_3D, smoke.velTex[src]);
        Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[src]);
        Smoke_BindTexture(STMU_CURL, GL_TEXTURE_3D, smoke.curlTex);
        sBindImageTexture(0, smoke.velTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        sBindImageTexture(1, smoke.scalarTex[dst], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
        // A grid that moved carries everything over, so all of it is written.
        // Otherwise the box that can hold smoke, and what the last write of
        // this texture left outside it, which the step clears.
        if (shift) {
            VectorCopy(zero, stepMin);
            VectorCopy(smoke.gridSize, stepMax);
            VectorCopy(zero, smoke.dirtyMin[dst]);
            VectorCopy(smoke.gridSize, smoke.dirtyMax[dst]);
        } else {
            Smoke_UnionBox(smoke.frameBoxMin, smoke.frameBoxMax, smoke.dirtyMin[dst], smoke.dirtyMax[dst], stepMin, stepMax);
            VectorCopy(smoke.frameBoxMin, smoke.dirtyMin[dst]);
            VectorCopy(smoke.frameBoxMax, smoke.dirtyMax[dst]);
        }
        Smoke_Dispatch(p, stepMin, stepMax, 8);
        Smoke_Barrier();
        smoke.current = dst;
        Smoke_Mark(ST_STEP);
        Smoke_UnionBox(changedMin, changedMax, stepMin, stepMax, changedMin, changedMax);

        if (moveOnly || !project)
            continue;

        // divergence (with the explosions' sources) and curl
        p = &smoke.simPrograms[SP_DIVERGENCE];
        Smoke_SimCommon(p);
        Smoke_SetVec4(p, SU_INTERACT, 0.0f, interact, 0.0f, 0.0f);
        Smoke_SetInt(p, SU_NUMIMPULSES, interact > 0.0f ? st->numImpulses : 0);
        Smoke_SetVec4Array(p, SU_IMPULSES, st->impulses, st->numImpulses * 3);
        Smoke_BindTexture(STMU_VELOCITY, GL_TEXTURE_3D, smoke.velTex[dst]);
        sBindImageTexture(2, smoke.curlTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        Smoke_Dispatch(p, smoke.frameBoxMin, smoke.frameBoxMax, 8);
        Smoke_Barrier();
        VectorClear(smoke.curlShift);

        // Pressure: most of the solve on a grid of half the resolution (an
        // eighth of the voxels), warm started from the last step, then a
        // few iterations at full resolution from its trilinear answer for
        // what the coarse grid cannot hold.
        p = &smoke.simPrograms[SP_RESTRICT];
        Smoke_SimCommon(p);
        Smoke_SetIVec3(p, SU_ACTIVEMIN, smoke.frameBoxMin);
        Smoke_SetIVec3(p, SU_ACTIVEMAX, smoke.frameBoxMax);
        Smoke_BindTexture(STMU_CURL, GL_TEXTURE_3D, smoke.curlTex);
        sBindImageTexture(5, smoke.coarseDivTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RG16F);
        Smoke_Dispatch(p, coarseMin, coarseMax, 4);
        Smoke_Barrier();

        p = &smoke.simPrograms[SP_JACOBI_COARSE];
        Smoke_SimCommon(p);
        Smoke_BindTexture(STMU_COARSE, GL_TEXTURE_3D, smoke.coarseDivTex);
        for (j = 0; j < sq->jacobi; j++) {
            Smoke_BindTexture(STMU_PRESSURE, GL_TEXTURE_3D, smoke.coarsePressureTex[smoke.coarseCurrent]);
            sBindImageTexture(3, smoke.coarsePressureTex[smoke.coarseCurrent ^ 1], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
            Smoke_Dispatch(p, coarseMin, coarseMax, 4);
            Smoke_Barrier();
            smoke.coarseCurrent ^= 1;
        }

        if (sq->fineJacobi > 0) {
            p = &smoke.simPrograms[SP_PROLONG];
            Smoke_SimCommon(p);
            Smoke_BindTexture(STMU_PRESSURE, GL_TEXTURE_3D, smoke.coarsePressureTex[smoke.coarseCurrent]);
            sBindImageTexture(3, smoke.pressureTex[smoke.pressureCurrent], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
            Smoke_Dispatch(p, smoke.frameBoxMin, smoke.frameBoxMax, 8);
            Smoke_Barrier();

            p = &smoke.simPrograms[SP_JACOBI];
            Smoke_SimCommon(p);
            Smoke_BindTexture(STMU_CURL, GL_TEXTURE_3D, smoke.curlTex);
            for (j = 0; j < sq->fineJacobi; j++) {
                Smoke_BindTexture(STMU_PRESSURE, GL_TEXTURE_3D, smoke.pressureTex[smoke.pressureCurrent]);
                sBindImageTexture(3, smoke.pressureTex[smoke.pressureCurrent ^ 1], 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_R16F);
                Smoke_Dispatch(p, smoke.frameBoxMin, smoke.frameBoxMax, 8);
                Smoke_Barrier();
                smoke.pressureCurrent ^= 1;
            }
        }

        // subtract the gradient, of the fine pressure or of the coarse one
        // read back trilinearly
        p = &smoke.simPrograms[SP_PROJECT];
        Smoke_SimCommon(p);
        Smoke_SetInt(p, SU_PRESSUREMODE, sq->fineJacobi > 0 ? 0 : 1);
        if (sq->fineJacobi > 0)
            Smoke_BindTexture(STMU_PRESSURE, GL_TEXTURE_3D, smoke.pressureTex[smoke.pressureCurrent]);
        else
            Smoke_BindTexture(STMU_PRESSURE, GL_TEXTURE_3D, smoke.coarsePressureTex[smoke.coarseCurrent]);
        sBindImageTexture(0, smoke.velTex[dst], 0, GL_TRUE, 0, GL_READ_WRITE, GL_RGBA16F);
        Smoke_Dispatch(p, smoke.frameBoxMin, smoke.frameBoxMax, 8);
        Smoke_Barrier();
        Smoke_Mark(ST_PRESSURE);
    }

    Smoke_BuildOccupancy(changedMin, changedMax);
    Smoke_Mark(ST_STEP);
}

/*
Once a frame: the light that reaches every voxel that can hold smoke, so the
ray march reads it instead of working it out at every sample.
*/
static void Smoke_LightVolume(const smokeLight_t* light) {
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    const smokeProgram_t* p = &smoke.simPrograms[SP_LIGHT];
    int lmin[3], lmax[3], i, d = sq->lightDivisor;

    if (smoke.frameBoxMax[0] <= smoke.frameBoxMin[0])
        return;

    // the cells of the light volume over the box, with one more around it
    // for the trilinear reads at its edge
    for (i = 0; i < 3; i++) {
        lmin[i] = MAX(0, smoke.frameBoxMin[i] / d - 1);
        lmax[i] = MIN(smoke.gridSize[i] / d, (smoke.frameBoxMax[i] + d - 1) / d + 1);
    }

    Smoke_SimCommon(p);
    Smoke_ApplyLight(p, light);
    Smoke_SetVec3(p, SU_VIEWORIGIN, backEnd.viewParms.or.origin);
    Smoke_SetVec4(p, SU_MARCHPARAMS, (float)sq->steps, 0.032f * Com_Clamp(0.0f, 4.0f, r_smokeOpacity->value), 0.0f, 0.0f);
    Smoke_SetDlights(p, smoke.frameVolMin, smoke.frameVolMax, !smoke.frameVolEmpty);
    Smoke_SetInt(p, SU_NUMHEADS, smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);
    Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[smoke.current]);
    Smoke_BindTexture(STMU_OBSTACLE, GL_TEXTURE_3D, smoke.obstacleTex);
    Smoke_BindTexture(STMU_OCCUPANCY, GL_TEXTURE_3D, smoke.occupancyTex);
    // with turbulence, how hard the smoke swirls goes in the alpha, from the
    // curl of the last step, which is still where the grid was then
    Smoke_SetVec4(p, SU_TURBULENCE, Com_Clamp(0.0f, 2.0f, r_smokeTurbulence->value), 0.0f, 0.0f, 0.0f);
    Smoke_SetIVec3(p, SU_SHIFT, smoke.curlShift);
    Smoke_BindTexture(STMU_CURL, GL_TEXTURE_3D, smoke.curlTex);
    sBindImageTexture(4, smoke.lightTex, 0, GL_TRUE, 0, GL_WRITE_ONLY, GL_RGBA16F);
    Smoke_Dispatch(p, lmin, lmax, 4);
    Smoke_Barrier();
    Smoke_Mark(ST_LIGHT);
}

static void Smoke_FullscreenTriangle(void) {
    R_BindNullVao();
    qglBindVertexArray(smoke.vao);
    qglDrawArrays(GL_TRIANGLES, 0, 3);
    qglBindVertexArray(0);
}

/*
The upsample weighs the smoke by the scene depth, which it reads from
tr.renderDepthImage.  Without multisampling that is the depth attachment of
the target itself, and a texture cannot be read while it is attached.  The
upsample writes no depth, so it can draw through a framebuffer that holds
only the target's colour.  Returns the framebuffer to draw the upsample
into, or NULL when the scene depth cannot be read there.
*/
static FBO_t* Smoke_SceneColorOnly(FBO_t* fbo) {
    image_t* color;

    // multisampled: the depth was resolved into tr.renderDepthImage apart
    if (fbo == tr.renderFbo && tr.msaaResolveFbo)
        return fbo;
    if (fbo != tr.msaaResolveFbo && fbo != tr.renderFbo)
        return NULL;
    color = fbo->colorImage[0];
    if (!color)
        return NULL;

    if (smoke.sceneColorImage != color || !smoke.sceneColorFbo.frameBuffer) {
        if (glState.currentFBO == &smoke.sceneColorFbo)
            FBO_Bind(NULL);
        if (smoke.sceneColorFbo.frameBuffer)
            qglDeleteFramebuffers(1, &smoke.sceneColorFbo.frameBuffer);
        Com_Memset(&smoke.sceneColorFbo, 0, sizeof(smoke.sceneColorFbo));
        smoke.sceneColorImage = NULL;

        Q_strncpyz(smoke.sceneColorFbo.name, "_smokeSceneColor", sizeof(smoke.sceneColorFbo.name));
        smoke.sceneColorFbo.index = -1;
        smoke.sceneColorFbo.width = fbo->width;
        smoke.sceneColorFbo.height = fbo->height;
        qglGenFramebuffers(1, &smoke.sceneColorFbo.frameBuffer);
        qglNamedFramebufferTexture2DEXT(smoke.sceneColorFbo.frameBuffer, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color->texnum, 0);
        if (qglCheckNamedFramebufferStatusEXT(smoke.sceneColorFbo.frameBuffer, GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            qglDeleteFramebuffers(1, &smoke.sceneColorFbo.frameBuffer);
            Com_Memset(&smoke.sceneColorFbo, 0, sizeof(smoke.sceneColorFbo));
            return NULL;
        }
        smoke.sceneColorFbo.colorImage[0] = color;
        smoke.sceneColorImage = color;
    }
    return &smoke.sceneColorFbo;
}

/*
Lights the volume, ray marches it at reduced resolution, folds the result
into the history (reprojected) and puts it over the scene at full
resolution along the depth edges.
*/
static void Smoke_DrawVolume(FBO_t* fbo, ivec4_t box) {
    const smokeQuality_t* sq = &smokeQualities[smoke.quality];
    const smokeProgram_t* p;
    smokeLight_t light;
    vec3_t left, up, extent, inv, bmin, bmax;
    ivec4_t small;
    mat4_t viewProj;
    qboolean temporal = r_smokeTemporal->integer != 0;
    qboolean depthEdges;
    FBO_t* upsampleFbo;
    GLuint result;
    int i, next;

    if (smoke.frameVolEmpty || !Smoke_EnsureVolumeTargets(sq->divisor)) {
        smoke.histValid = qfalse;
        return;
    }

    // march only the part of the grid that can hold smoke
    for (i = 0; i < 3; i++) {
        float gmin = smoke.frameGridMin[i] + sq->voxel;
        float gmax = smoke.frameGridMin[i] + (smoke.gridSize[i] - 1) * sq->voxel;
        bmin[i] = MAX(gmin, smoke.frameVolMin[i]);
        bmax[i] = MIN(gmax, smoke.frameVolMax[i]);
        if (bmax[i] <= bmin[i]) {
            smoke.histValid = qfalse;
            return;
        }
        extent[i] = smoke.gridSize[i] * sq->voxel;
        inv[i] = 1.0f / extent[i];
    }

    Smoke_SmallBox(box, sq->divisor, small);

    // the light of every voxel, then the march
    Smoke_SetupLight(&light);
    Smoke_LightVolume(&light);

    p = &smoke.marchProgram;
    Smoke_Use(p);
    Smoke_ViewInfo(p);
    VectorScale(backEnd.viewParms.or.axis[1], tan(backEnd.viewParms.fovX * M_PI / 360.0f), left);
    VectorScale(backEnd.viewParms.or.axis[2], tan(backEnd.viewParms.fovY * M_PI / 360.0f), up);
    Smoke_SetVec3(p, SU_VIEWLEFT, left);
    Smoke_SetVec3(p, SU_VIEWUP, up);
    Smoke_SetVec4(p, SU_DEPTHRECT, box[0] / (float)glConfig.vidWidth, box[1] / (float)glConfig.vidHeight,
                  box[2] / (float)glConfig.vidWidth, box[3] / (float)glConfig.vidHeight);
    Smoke_SetVec3(p, SU_VOLUMEMIN, smoke.frameGridMin);
    Smoke_SetVec3(p, SU_VOLUMEINVSIZE, inv);
    Smoke_SetVec3(p, SU_MARCHMIN, bmin);
    Smoke_SetVec3(p, SU_MARCHMAX, bmax);
    // the jitter moves with game time, so a still frame stays still and the
    // same frame of a demo always gets the same pattern
    Smoke_SetVec4(p, SU_MARCHPARAMS, (float)(temporal ? sq->stepsTemporal : sq->steps), 0.032f * Com_Clamp(0.0f, 4.0f, r_smokeOpacity->value),
                  (float)(backEnd.refdef.time % 997), 0.6f);
    Smoke_SetVec4(p, SU_SMOKECOLOR, 0.72f, 0.71f, 0.69f, 0.75f);
    Smoke_SetVec4(p, SU_OCCUPANCYPARAMS, sq->voxel * SMOKE_OCC_CELL, 1.0f / (sq->voxel * SMOKE_OCC_CELL), 0.0f, 0.0f);
    // detail finer than the voxels where the smoke swirls (the light
    // volume's alpha says where)
    Smoke_SetVec4(p, SU_TURBULENCE, Com_Clamp(0.0f, 2.0f, r_smokeTurbulence->value), 0.0f, 0.0f, 0.0f);
    Smoke_SetInt(p, SU_NUMHEADS, smoke.midScene ? 0 : smoke.frameNumHeads);
    Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);

    Smoke_BindTexture(STMU_SCALAR, GL_TEXTURE_3D, smoke.scalarTex[smoke.current]);
    Smoke_BindTexture(STMU_LIGHTVOL, GL_TEXTURE_3D, smoke.lightTex);
    Smoke_BindTexture(STMU_NOISE, GL_TEXTURE_3D, smoke.noiseTex);
    Smoke_BindTexture(STMU_OCCUPANCY, GL_TEXTURE_3D, smoke.occupancyTex);
    Smoke_BindTexture(STMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    FBO_Bind(&smoke.volFbo[0]);
    qglViewport(small[0], small[1], small[2], small[3]);
    qglScissor(small[0], small[1], small[2], small[3]);
    GL_State(GLS_DEPTHTEST_DISABLE);
    GL_Cull(CT_TWO_SIDED);
    Smoke_FullscreenTriangle();
    Smoke_Mark(ST_MARCH);

    Mat4Multiply(backEnd.viewParms.projectionMatrix, backEnd.viewParms.world.modelMatrix, viewProj);
    result = smoke.volTex[0];

    if (temporal) {
        // a cut or a teleport: the last frame says nothing about this one
        if (Distance(smoke.prevViewOrg, backEnd.viewParms.or.origin) > 160.0f)
            smoke.histValid = qfalse;

        next = smoke.histCurrent ^ 1;
        p = &smoke.temporalProgram;
        Smoke_Use(p);
        Smoke_SetVec3(p, SU_VIEWORIGIN, backEnd.viewParms.or.origin);
        Smoke_SetVec3(p, SU_VIEWFORWARD, backEnd.viewParms.or.axis[0]);
        Smoke_SetVec3(p, SU_VIEWLEFT, left);
        Smoke_SetVec3(p, SU_VIEWUP, up);
        Smoke_SetMat4(p, SU_PREVVIEWPROJ, smoke.prevViewProj);
        Smoke_SetVec4(p, SU_BLEND, sq->history, smoke.histValid ? 1.0f : 0.0f, 0.0f, 0.0f);
        Smoke_SetVec4(p, SU_EFFECTRECT, small[0] / (float)smoke.volWidth, small[1] / (float)smoke.volHeight,
                      small[2] / (float)smoke.volWidth, small[3] / (float)smoke.volHeight);
        Smoke_BindTexture(STMU_COLOR, GL_TEXTURE_2D, smoke.volTex[0]);
        Smoke_BindTexture(STMU_INFO, GL_TEXTURE_2D, smoke.volTex[1]);
        Smoke_BindTexture(STMU_HISTORY, GL_TEXTURE_2D, smoke.volTex[2 + smoke.histCurrent]);

        FBO_Bind(&smoke.volFbo[1 + next]);
        qglViewport(small[0], small[1], small[2], small[3]);
        qglScissor(small[0], small[1], small[2], small[3]);
        GL_State(GLS_DEPTHTEST_DISABLE);
        Smoke_FullscreenTriangle();
        Smoke_Mark(ST_TEMPORAL);

        smoke.histCurrent = next;
        smoke.histValid = qtrue;
        result = smoke.volTex[2 + next];
    }
    Com_Memcpy(smoke.prevViewProj, viewProj, sizeof(viewProj));
    VectorCopy(backEnd.viewParms.or.origin, smoke.prevViewOrg);

    // over the scene; the depth aware weights read the scene depth, which
    // must not be the depth of the target being drawn
    upsampleFbo = temporal && sq->divisor > 1 ? Smoke_SceneColorOnly(fbo) : NULL;
    depthEdges = upsampleFbo != NULL;
    if (!upsampleFbo)
        upsampleFbo = fbo;

    p = &smoke.upsampleProgram;
    Smoke_Use(p);
    Smoke_ViewInfo(p);
    Smoke_SetVec4(p, SU_EFFECTRECT, small[0] / (float)smoke.volWidth, small[1] / (float)smoke.volHeight,
                  small[2] / (float)smoke.volWidth, small[3] / (float)smoke.volHeight);
    Smoke_SetVec4(p, SU_DEPTHRECT, box[0] / (float)glConfig.vidWidth, box[1] / (float)glConfig.vidHeight,
                  box[2] / (float)glConfig.vidWidth, box[3] / (float)glConfig.vidHeight);
    Smoke_SetVec4(p, SU_BLEND, 0.0f, 0.0f, depthEdges ? 1.0f : 0.0f, 0.0f);
    Smoke_BindTexture(STMU_COLOR, GL_TEXTURE_2D, result);
    Smoke_BindTexture(STMU_INFO, GL_TEXTURE_2D, smoke.volTex[1]);
    Smoke_BindTexture(STMU_DEPTH, GL_TEXTURE_2D, tr.renderDepthImage->texnum);

    FBO_Bind(upsampleFbo);
    qglViewport(box[0], box[1], box[2], box[3]);
    qglScissor(box[0], box[1], box[2], box[3]);
    GL_State(GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ONE | GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA);
    GL_Cull(CT_TWO_SIDED);
    Smoke_FullscreenTriangle();
    Smoke_Mark(ST_UPSAMPLE);

    // Where the smoke is nearly opaque, its depth: the blended surfaces
    // still to come behind it are hidden.  Only between the opaque and the
    // blended surfaces, into the target's own depth.
    if (smoke.midScene && r_smokeDepth->value > 0.0f) {
        GLboolean colorMask[4];

        p = &smoke.depthProgram;
        Smoke_Use(p);
        Smoke_ViewInfo(p);
        Smoke_SetVec3(p, SU_VIEWLEFT, left);
        Smoke_SetVec3(p, SU_VIEWUP, up);
        Smoke_SetVec4(p, SU_EFFECTRECT, small[0] / (float)smoke.volWidth, small[1] / (float)smoke.volHeight,
                      small[2] / (float)smoke.volWidth, small[3] / (float)smoke.volHeight);
        Smoke_SetVec4(p, SU_BLEND, Com_Clamp(0.05f, 1.0f, r_smokeDepth->value), 0.0f, 0.0f, 0.0f);
        Smoke_SetInt(p, SU_NUMHEADS, smoke.frameNumHeads);
        Smoke_SetVec4Array(p, SU_HEADS, smoke.frameHeads, smoke.frameNumHeads);
        Smoke_BindTexture(STMU_COLOR, GL_TEXTURE_2D, result);
        Smoke_BindTexture(STMU_INFO, GL_TEXTURE_2D, smoke.volTex[1]);

        FBO_Bind(fbo);
        qglViewport(box[0], box[1], box[2], box[3]);
        qglScissor(box[0], box[1], box[2], box[3]);
        qglGetBooleanv(GL_COLOR_WRITEMASK, colorMask);
        qglColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
        GL_State(GLS_DEPTHMASK_TRUE);
        Smoke_FullscreenTriangle();
        qglColorMask(colorMask[0], colorMask[1], colorMask[2], colorMask[3]);
        Smoke_Mark(ST_DEPTH);
    }
}

/*
GPU timing.  A timestamp goes down before the first pass and after each
section; the time between two marks belongs to the section of the later one.
They are read back SMOKE_QUERY_FRAMES frames later, so nothing waits.
*/
static void Smoke_Mark(int section) {
    int slot = smoke.queryFrame % SMOKE_QUERY_FRAMES;
    int n = smoke.numMarks[slot];

    if (!smoke.timing || n >= SMOKE_MAX_MARKS)
        return;
    // a long catch up runs out of marks: fold the rest into the last one
    if (n == SMOKE_MAX_MARKS - 1 && section >= 0) {
        smoke.markSection[slot][n - 1] = section;
        sQueryCounter(smoke.queries[slot][n - 1], GL_TIMESTAMP);
        return;
    }
    sQueryCounter(smoke.queries[slot][n], GL_TIMESTAMP);
    smoke.markSection[slot][n] = section;
    smoke.numMarks[slot] = n + 1;
}

static void Smoke_ReadQueries(void) {
    int slot = smoke.queryFrame % SMOKE_QUERY_FRAMES;
    int n = smoke.numMarks[slot], k;
    GLuint64 stamps[SMOKE_MAX_MARKS];

    // the marks of this slot were put down SMOKE_QUERY_FRAMES frames ago
    smoke.numMarks[slot] = 0;
    if (n < 2)
        return;
    for (k = 0; k < n; k++) {
        GLuint available = 0;
        qglGetQueryObjectuiv(smoke.queries[slot][k], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available)
            return;
        sGetQueryObjectui64v(smoke.queries[slot][k], GL_QUERY_RESULT, &stamps[k]);
    }
    for (k = 1; k < n; k++) {
        int section = smoke.markSection[slot][k];
        if (section >= 0 && section < ST_COUNT && stamps[k] >= stamps[k - 1])
            smoke.statSection[section] += (stamps[k] - stamps[k - 1]) * 1e-6;
    }
}

static void Smoke_PrintStats(int mode) {
    int now = ri.Milliseconds();
    int i;

    smoke.statFrames++;
    if (now - smoke.statLastPrint < 1000)
        return;

    if (smoke.statFrames > 0) {
        double sim = (smoke.statSection[ST_STEP] + smoke.statSection[ST_PRESSURE]) / smoke.statFrames;
        double draw = 0.0;

        for (i = ST_LIGHT; i < ST_COUNT; i++)
            draw += smoke.statSection[i];
        draw /= smoke.statFrames;
        if (smoke.queries[0][0])
            ri.Printf(PRINT_ALL, "smoke: mode %i  %ix%i  %i particles  %i missiles  %i test trails  gpu %.3f ms (sim %.3f, draw %.3f)  cpu %.3f ms\n",
                      mode, glConfig.vidWidth, glConfig.vidHeight, smoke.frameNumParticles, smoke.frameNumHeads,
                      r_smokeTestTrails->integer, sim + draw, sim, draw, smoke.statCpu / smoke.statFrames);
        else
            ri.Printf(PRINT_ALL, "smoke: mode %i  %ix%i  %i particles  %i missiles  %i test trails  gpu time n/a (no GPU timestamps)\n",
                      mode, glConfig.vidWidth, glConfig.vidHeight, smoke.frameNumParticles, smoke.frameNumHeads,
                      r_smokeTestTrails->integer);
        if (r_smokeStats->integer >= 3) {
            char line[512];
            int len = 0;

            for (i = 0; i < ST_COUNT; i++) {
                if (smoke.statSection[i] > 0.0)
                    len += Com_sprintf(line + len, sizeof(line) - len, "  %s %.3f", smokeSectionNames[i], smoke.statSection[i] / smoke.statFrames);
            }
            ri.Printf(PRINT_ALL, "smoke passes:%s  (%.2f steps a frame, %i frames, box %ix%ix%i)\n", len ? line : " none",
                      smoke.statSteps / (float)smoke.statFrames, smoke.statFrames,
                      smoke.frameBoxMax[0] - smoke.frameBoxMin[0], smoke.frameBoxMax[1] - smoke.frameBoxMin[1], smoke.frameBoxMax[2] - smoke.frameBoxMin[2]);
        }
    }
    Com_Memset(smoke.statSection, 0, sizeof(smoke.statSection));
    smoke.statCpu = 0.0;
    smoke.statSteps = 0;
    smoke.statFrames = 0;
    smoke.statLastPrint = now;
}

/*
Draws this frame's smoke into the scene.  Normally called from RB_DrawSurfs
between the opaque surfaces and the blended ones (explosions, sprites,
missile glows, rails), so those stay in front of it; when that did not
happen, from RB_PostProcess with the HDR scene still bound, before haze,
tone mapping and the film passes.
*/
static qboolean Smoke_MainView(void) {
    return smoke.framePending && smoke.frameMode > 0 && tr.world && !(backEnd.refdef.rdflags & RDF_NOWORLDMODEL) &&
           !(backEnd.viewParms.flags & VPF_DEPTHSHADOW) && !backEnd.viewParms.isPortal && !backEnd.viewParms.targetFbo &&
           glState.currentFBO && tr.renderDepthImage;
}

/*
How many of this view's surfaces come before the smoke: everything up to the
first blended sort.  Decals, see through and water surfaces stay under it.
-1 when this view gets no smoke.
*/
int RB_SmokeOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs) {
    int lo = 0, hi = numDrawSurfs;

    if (!Smoke_MainView())
        return -1;

    // sorted by shader sort first: find the first blended one
    while (lo < hi) {
        int mid = (lo + hi) / 2, entityNum, fogNum, dlighted, pshadowed;
        shader_t* shader;

        R_DecomposeSort(drawSurfs[mid].sort, &entityNum, &shader, &fogNum, &dlighted, &pshadowed);
        if (shader->sort < SS_BLEND0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

void RB_SmokeMidScene(void) {
    FBO_t* fbo = glState.currentFBO;
    ivec4_t box;

    if (!Smoke_MainView())
        return;

    // the opaque depth the smoke stops at: with multisampling and no depth
    // prepass it has not been resolved yet
    if (tr.msaaResolveFbo && !R_DEPTH_PREPASS())
        FBO_FastBlit(fbo, NULL, tr.msaaResolveFbo, NULL, GL_DEPTH_BUFFER_BIT, GL_NEAREST);

    box[0] = backEnd.viewParms.viewportX;
    box[1] = backEnd.viewParms.viewportY;
    box[2] = backEnd.viewParms.viewportWidth;
    box[3] = backEnd.viewParms.viewportHeight;

    smoke.midScene = qtrue;
    RB_Smoke(fbo, box);
    smoke.midScene = qfalse;
    smoke.framePending = qfalse;

    FBO_Bind(fbo);
    GL_State(GLS_DEFAULT);
}

/*
A scene that only simulates (RDF_SIMULATE, the smoke prewarm of a demo seek):
the steps that came due, and nothing drawn.  The smoke's history was drawn
from another place and time: the next drawn frame starts it over.
*/
const void* RB_SmokeSimulate(const void* data) {
    const smokeSimulateCommand_t* cmd = data;

    if (tess.numIndexes)
        RB_EndSurface();

    if (smoke.framePending && smoke.frameMode == 2 && tr.world && Smoke_InitGL() && Smoke_InitVolume()) {
        smoke.statSteps += smoke.frameNumSteps;
        Smoke_RunSteps();
        smoke.histValid = qfalse;
    }
    smoke.framePending = qfalse;
    smoke.frameNumSteps = 0;
    smoke.frameClear = qfalse;
    VectorClear(smoke.frameShift);
    return (const void*)(cmd + 1);
}

void RB_Smoke(FBO_t* fbo, ivec4_t box) {
    int mode = smoke.frameMode;
    qboolean timing;

    if (!smoke.framePending || mode <= 0 || !fbo || !tr.renderDepthImage)
        return;
    if (!tr.world || (backEnd.refdef.rdflags & RDF_NOWORLDMODEL) || box[2] <= 0 || box[3] <= 0)
        return;

    if (!Smoke_InitGL())
        return;

    if (mode == 2 && !Smoke_InitVolume()) {
        // compute failed: nothing to show this frame, particles from the next
        smoke.framePending = qfalse;
        return;
    }

    timing = r_smokeStats->integer != 0 && smoke.queries[0][0];
    if (timing)
        Smoke_ReadQueries();
    smoke.timing = timing;
    Smoke_Mark(-1);

    if (mode == 2) {
        smoke.statSteps += smoke.frameNumSteps;
        Smoke_RunSteps();
    }

    if (mode == 1) {
        Smoke_DrawParticles(fbo, box);
    } else {
        // the fine wisps at the guns, before the volume takes them over
        Smoke_DrawParticles(fbo, box);
        Smoke_DrawVolume(fbo, box);
    }

    if (timing)
        smoke.queryFrame++;
    if (r_smokeStats->integer)
        Smoke_PrintStats(mode);
    smoke.timing = qfalse;

    // the steps ran; a second post process pass this frame must not rerun them
    smoke.frameNumSteps = 0;
    smoke.frameClear = qfalse;
    VectorClear(smoke.frameShift);

    // the upsample may have drawn through a framebuffer of its own
    FBO_Bind(fbo);
    GL_State(GLS_DEFAULT);
    qglViewport(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
                backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
    qglScissor(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY,
               backEnd.viewParms.viewportWidth, backEnd.viewParms.viewportHeight);
}

/*
The light grid as 3D textures (ambient, directed, direction), built the
first time anything asks; for other passes that light what floats in the
air (the liquid gore of tr_fluid.c).  qfalse when the map has no grid.
*/
qboolean R_SmokeLightGrid(GLuint tex[3], vec3_t scale, vec3_t offset) {
    if (!sTexImage3D)
        return qfalse;
    Smoke_BuildLightGrid();
    if (!smoke.gridTex[0])
        return qfalse;
    tex[0] = smoke.gridTex[0];
    tex[1] = smoke.gridTex[1];
    tex[2] = smoke.gridTex[2];
    VectorCopy(smoke.gridScale, scale);
    VectorCopy(smoke.gridOffset, offset);
    return qtrue;
}
