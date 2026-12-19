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
#ifndef TR_LOCAL_H
#define TR_LOCAL_H

#include "../qcommon/q_shared.h"
#include "../qcommon/qfiles.h"
#include "../qcommon/qcommon.h"
#include "../renderercommon/tr_public.h"
#include "../renderercommon/tr_common.h"
#include "tr_extratypes.h"
#include "tr_extramath.h"
#include "tr_fbo.h"
#include "tr_postprocess.h"
#include "../renderercommon/iqm.h"
#include "../renderercommon/qgl.h"

#define GLE(ret, name, ...) extern name##proc* qgl##name;
QGL_1_1_PROCS;
QGL_DESKTOP_1_1_PROCS;
QGL_1_3_PROCS;
QGL_1_5_PROCS;
QGL_2_0_PROCS;
QGL_3_0_PROCS;
QGL_ARB_sync_PROCS;
QGL_ARB_occlusion_query_PROCS;
QGL_ARB_framebuffer_object_PROCS;
QGL_ARB_vertex_array_object_PROCS;
QGL_EXT_direct_state_access_PROCS;
#undef GLE

#define GL_INDEX_TYPE GL_UNSIGNED_SHORT
typedef unsigned short glIndex_t;

typedef unsigned int vaoCacheGlIndex_t;

#define BUFFER_OFFSET(i) ((char*)NULL + (i))

#define SHADERNUM_BITS 14
#define MAX_SHADERS (1 << SHADERNUM_BITS)

#define MAX_FBOS 64
#define MAX_VISCOUNTS 5
#define MAX_VAOS 4096

#define MAX_CALC_PSHADOWS 64
#define MAX_DRAWN_PSHADOWS 16
#define PSHADOW_MAP_SIZE 512

typedef struct cubemap_s {
    char name[MAX_QPATH];
    vec3_t origin;
    float parallaxRadius;
    image_t* image;
} cubemap_t;

typedef struct dlight_s {
    vec3_t origin;
    vec3_t color;
    float radius;

    vec3_t transformed;
    int additive;

    // r_dlightShadows (tr_dlightshadow.c): the light's place in the shadow
    // atlas, -1 without a shadow, and which of its six faces were drawn
    int shadowSlot;
    int shadowFaces;
    float shadowNear, shadowFar;  // the depth range its faces were drawn with
} dlight_t;

// A shock wave the game wants bent into the view: see RT_SHOCKWAVE.
#define MAX_SHOCKWAVES 16

typedef struct {
    vec3_t origin;
    float radius;   // ring radius now, world units
    float width;    // ring thickness, world units
    float strength; // 0 to 1, already faded
    int kind;       // 0 ring, 1 heat shimmer, 2 rail shock cone, 3 rail tear
    // kinds 2 and 3 run along a line, origin to end (cg_railStyle 3 and 6)
    vec3_t end;
    float front;    // cone: where its tip is along the line, 0 to 1 and past;
                    // tear: how much of it is still open, 0 to 1 from the middle
    vec3_t tint;    // tear: the colour of its glowing edges
} shockwave_t;

// A plasma bolt the game wants drawn in screen space: see RT_PLASMA, tr_plasma.c.
#define MAX_PLASMABOLTS 64

typedef struct {
    vec3_t origin;
    vec3_t stretch;  // direction of flight times how much it stretches
    vec3_t normal;   // surface normal at an impact
    float radius;
    float age;       // seconds, game time (since the impact for an impact)
    float lens;      // 0 to 2, already faded
    float wobble;
    float seed;      // 0 to 1
    float color[3];
    int style;       // 0 goo, 1 star, 2 jelly, 3 mercury, 4 void
    int impact;
} plasmaBolt_t;

// A box of hot air over lava (RT_SHOCKWAVE, frame 2): see tr_heathaze.c.
#define MAX_HEATVOLUMES 16

typedef struct {
    vec3_t mins;    // z: the lava surface
    vec3_t maxs;    // z: as high as the heat reaches
    float haze;     // shimmer strength, 0 to 4
    float smoke;    // smoke density, 0 to 4
    vec3_t color;   // light of the lava on the smoke, 0 to 1
    float soft;     // fade at the sides, world units
} heatVolume_t;

typedef struct {
    refEntity_t e;

    float axisLength;

    qboolean needDlights;
    qboolean lightingCalculated;
    qboolean mirrored;
    vec3_t lightDir;
    vec3_t modelLightDir;
    vec3_t ambientLight;
    int ambientLightInt;
    vec3_t directedLight;

    // r_taa (tr_taa.c): the entity in the frame before, when it was found
    qboolean taaPrevValid;
    vec3_t taaPrevOrigin;
    vec3_t taaPrevAxis[3];
    float taaPrevLerp;    // its vertex blend between this frame's two frames, < 0: as now
} trRefEntity_t;

typedef struct {
    vec3_t origin;
    vec3_t axis[3];
    vec3_t viewOrigin;
    float modelMatrix[16];
    float transformMatrix[16];
} orientationr_t;

#define VAO_MAX_ATTRIBS 16

typedef enum {
    VAO_USAGE_STATIC,
    VAO_USAGE_DYNAMIC
} vaoUsage_t;

typedef struct vaoAttrib_s {
    uint32_t enabled;
    uint32_t count;
    uint32_t type;
    uint32_t normalized;
    uint32_t stride;
    uint32_t offset;
} vaoAttrib_t;

typedef struct vao_s {
    char name[MAX_QPATH];

    uint32_t vao;

    uint32_t vertexesVBO;
    int vertexesSize;
    vaoAttrib_t attribs[VAO_MAX_ATTRIBS];

    uint32_t frameSize;

    uint32_t indexesIBO;
    int indexesSize;
} vao_t;

typedef enum {
    SS_BAD,
    SS_PORTAL,
    SS_ENVIRONMENT,
    SS_OPAQUE,

    SS_DECAL,
    SS_SEE_THROUGH,
    SS_BANNER,

    SS_FOG,

    SS_UNDERWATER,

    SS_BLEND0,
    SS_BLEND1,
    SS_BLEND2,
    SS_BLEND3,

    SS_BLEND6,
    SS_STENCIL_SHADOW,
    SS_ALMOST_NEAREST,

    SS_NEAREST
} shaderSort_t;

#define MAX_SHADER_STAGES 8

typedef enum {
    GF_NONE,

    GF_SIN,
    GF_SQUARE,
    GF_TRIANGLE,
    GF_SAWTOOTH,
    GF_INVERSE_SAWTOOTH,

    GF_NOISE

} genFunc_t;

typedef enum {
    DEFORM_NONE,
    DEFORM_WAVE,
    DEFORM_NORMALS,
    DEFORM_BULGE,
    DEFORM_MOVE,
    DEFORM_PROJECTION_SHADOW,
    DEFORM_AUTOSPRITE,
    DEFORM_AUTOSPRITE2,
    DEFORM_TEXT0,
    DEFORM_TEXT1,
    DEFORM_TEXT2,
    DEFORM_TEXT3,
    DEFORM_TEXT4,
    DEFORM_TEXT5,
    DEFORM_TEXT6,
    DEFORM_TEXT7
} deform_t;

typedef enum {

    DGEN_NONE,
    DGEN_WAVE_SIN,
    DGEN_WAVE_SQUARE,
    DGEN_WAVE_TRIANGLE,
    DGEN_WAVE_SAWTOOTH,
    DGEN_WAVE_INVERSE_SAWTOOTH,
    DGEN_WAVE_NOISE,

    DGEN_BULGE,
    DGEN_MOVE
} deformGen_t;

typedef enum {
    AGEN_IDENTITY,
    AGEN_SKIP,
    AGEN_ENTITY,
    AGEN_ONE_MINUS_ENTITY,
    AGEN_VERTEX,
    AGEN_ONE_MINUS_VERTEX,
    AGEN_LIGHTING_SPECULAR,
    AGEN_WAVEFORM,
    AGEN_PORTAL,
    AGEN_CONST,
} alphaGen_t;

typedef enum {
    CGEN_BAD,
    CGEN_IDENTITY_LIGHTING,
    CGEN_IDENTITY,
    CGEN_ENTITY,
    CGEN_ONE_MINUS_ENTITY,
    CGEN_EXACT_VERTEX,
    CGEN_VERTEX,
    CGEN_EXACT_VERTEX_LIT,
    CGEN_VERTEX_LIT,
    CGEN_ONE_MINUS_VERTEX,
    CGEN_WAVEFORM,
    CGEN_LIGHTING_DIFFUSE,
    CGEN_FOG,
    CGEN_CONST
} colorGen_t;

typedef enum {
    TCGEN_BAD,
    TCGEN_IDENTITY,
    TCGEN_LIGHTMAP,
    TCGEN_TEXTURE,
    TCGEN_ENVIRONMENT_MAPPED,
    TCGEN_FOG,
    TCGEN_VECTOR
} texCoordGen_t;

typedef enum {
    ACFF_NONE,
    ACFF_MODULATE_RGB,
    ACFF_MODULATE_RGBA,
    ACFF_MODULATE_ALPHA
} acff_t;

typedef struct {
    genFunc_t func;

    float base;
    float amplitude;
    float phase;
    float frequency;
} waveForm_t;

#define TR_MAX_TEXMODS 4

typedef enum {
    TMOD_NONE,
    TMOD_TRANSFORM,
    TMOD_TURBULENT,
    TMOD_SCROLL,
    TMOD_SCALE,
    TMOD_STRETCH,
    TMOD_ROTATE,
    TMOD_ENTITY_TRANSLATE
} texMod_t;

#define MAX_SHADER_DEFORMS 3
typedef struct {
    deform_t deformation;

    vec3_t moveVector;
    waveForm_t deformationWave;
    float deformationSpread;

    float bulgeWidth;
    float bulgeHeight;
    float bulgeSpeed;
} deformStage_t;

typedef struct {
    texMod_t type;

    waveForm_t wave;

    float matrix[2][2];
    float translate[2];

    float scale[2];

    float scroll[2];

    float rotateSpeed;

} texModInfo_t;

#define MAX_IMAGE_ANIMATIONS 16

typedef struct {
    image_t* image[MAX_IMAGE_ANIMATIONS];
    int numImageAnimations;
    float imageAnimationSpeed;

    texCoordGen_t tcGen;
    vec3_t tcGenVectors[2];

    int numTexMods;
    texModInfo_t* texMods;

    int videoMapHandle;
    qboolean isLightmap;
    qboolean isVideoMap;
} textureBundle_t;

enum {
    TB_COLORMAP = 0,
    TB_DIFFUSEMAP = 0,
    TB_LIGHTMAP = 1,
    TB_LEVELSMAP = 1,
    TB_SHADOWMAP3 = 1,
    TB_NORMALMAP = 2,
    TB_DELUXEMAP = 3,
    TB_SHADOWMAP2 = 3,
    TB_SPECULARMAP = 4,
    TB_SHADOWMAP = 5,
    TB_CUBEMAP = 6,
    TB_SHADOWMAP4 = 6,
    NUM_TEXTURE_BUNDLES = 7
};

typedef enum {
    ST_COLORMAP = 0,
    ST_DIFFUSEMAP = 0,
    ST_NORMALMAP,
    ST_NORMALPARALLAXMAP,
    ST_SPECULARMAP,
    ST_GLSL
} stageType_t;

typedef struct {
    qboolean active;

    textureBundle_t bundle[NUM_TEXTURE_BUNDLES];

    waveForm_t rgbWave;
    colorGen_t rgbGen;

    waveForm_t alphaWave;
    alphaGen_t alphaGen;

    byte constantColor[4];

    unsigned stateBits;

    acff_t adjustColorsForFog;

    qboolean isDetail;

    stageType_t type;
    struct shaderProgram_s* glslShaderGroup;
    int glslShaderIndex;

    vec4_t normalScale;
    vec4_t specularScale;

} shaderStage_t;

struct shaderCommands_s;

typedef enum {
    CT_FRONT_SIDED,
    CT_BACK_SIDED,
    CT_TWO_SIDED
} cullType_t;

typedef enum {
    FP_NONE,
    FP_EQUAL,
    FP_LE
} fogPass_t;

typedef struct {
    float cloudHeight;
    image_t *outerbox[6], *innerbox[6];
} skyParms_t;

typedef struct {
    vec3_t color;
    float depthForOpaque;
} fogParms_t;

typedef struct shader_s {
    char name[MAX_QPATH];
    int lightmapIndex;

    int index;
    int sortedIndex;

    float sort;

    qboolean defaultShader;

    qboolean explicitlyDefined;

    int surfaceFlags;
    int contentFlags;

    qboolean entityMergable;
    qboolean spriteMergable;  // sprites of different entities may share a draw (no per-entity stage input)
    qboolean shadowDecal;     // the blob shadow under players (markShadow): the contact shadows keep it from darkening twice

    qboolean isSky;
    skyParms_t sky;
    fogParms_t fogParms;

    float portalRange;
    qboolean isPortal;

    cullType_t cullType;
    qboolean polygonOffset;
    qboolean softSprite; /* blended, no depth writes, not a decal: may fade into the scene (tr_softsprites.c) */
    qboolean noMipMaps;
    qboolean noPicMip;

    fogPass_t fogPass;

    int vertexAttribs;

    int numDeforms;
    deformStage_t deforms[MAX_SHADER_DEFORMS];

    int numUnfoggedPasses;
    shaderStage_t* stages[MAX_SHADER_STAGES];

    void (*optimalStageIteratorFunc)(void);

    double clampTime;
    double timeOffset;

    struct shader_s* remappedShader;

    struct shader_s* next;
} shader_t;

enum {
    ATTR_INDEX_POSITION = 0,
    ATTR_INDEX_TEXCOORD = 1,
    ATTR_INDEX_LIGHTCOORD = 2,
    ATTR_INDEX_TANGENT = 3,
    ATTR_INDEX_NORMAL = 4,
    ATTR_INDEX_COLOR = 5,
    ATTR_INDEX_PAINTCOLOR = 6,
    ATTR_INDEX_LIGHTDIRECTION = 7,
    ATTR_INDEX_BONE_INDEXES = 8,
    ATTR_INDEX_BONE_WEIGHTS = 9,

    ATTR_INDEX_POSITION2 = 10,
    ATTR_INDEX_TANGENT2 = 11,
    ATTR_INDEX_NORMAL2 = 12,

    ATTR_INDEX_COUNT = 13
};

enum {
    ATTR_POSITION = 1 << ATTR_INDEX_POSITION,
    ATTR_TEXCOORD = 1 << ATTR_INDEX_TEXCOORD,
    ATTR_LIGHTCOORD = 1 << ATTR_INDEX_LIGHTCOORD,
    ATTR_TANGENT = 1 << ATTR_INDEX_TANGENT,
    ATTR_NORMAL = 1 << ATTR_INDEX_NORMAL,
    ATTR_COLOR = 1 << ATTR_INDEX_COLOR,
    ATTR_PAINTCOLOR = 1 << ATTR_INDEX_PAINTCOLOR,
    ATTR_LIGHTDIRECTION = 1 << ATTR_INDEX_LIGHTDIRECTION,
    ATTR_BONE_INDEXES = 1 << ATTR_INDEX_BONE_INDEXES,
    ATTR_BONE_WEIGHTS = 1 << ATTR_INDEX_BONE_WEIGHTS,

    ATTR_POSITION2 = 1 << ATTR_INDEX_POSITION2,
    ATTR_TANGENT2 = 1 << ATTR_INDEX_TANGENT2,
    ATTR_NORMAL2 = 1 << ATTR_INDEX_NORMAL2,

    ATTR_DEFAULT = ATTR_POSITION,
    ATTR_BITS = ATTR_POSITION |
                ATTR_TEXCOORD |
                ATTR_LIGHTCOORD |
                ATTR_TANGENT |
                ATTR_NORMAL |
                ATTR_COLOR |
                ATTR_PAINTCOLOR |
                ATTR_LIGHTDIRECTION |
                ATTR_BONE_INDEXES |
                ATTR_BONE_WEIGHTS |
                ATTR_POSITION2 |
                ATTR_TANGENT2 |
                ATTR_NORMAL2
};

enum {
    GENERICDEF_USE_DEFORM_VERTEXES = 0x0001,
    GENERICDEF_USE_TCGEN_AND_TCMOD = 0x0002,
    GENERICDEF_USE_VERTEX_ANIMATION = 0x0004,
    GENERICDEF_USE_FOG = 0x0008,
    GENERICDEF_USE_RGBAGEN = 0x0010,
    GENERICDEF_USE_BONE_ANIMATION = 0x0020,
    GENERICDEF_ALL = 0x003F,
    GENERICDEF_COUNT = 0x0040,
};

enum {
    FOGDEF_USE_DEFORM_VERTEXES = 0x0001,
    FOGDEF_USE_VERTEX_ANIMATION = 0x0002,
    FOGDEF_USE_BONE_ANIMATION = 0x0004,
    FOGDEF_ALL = 0x0007,
    FOGDEF_COUNT = 0x0008,
};

enum {
    DLIGHTDEF_USE_DEFORM_VERTEXES = 0x0001,
    DLIGHTDEF_ALL = 0x0001,
    DLIGHTDEF_COUNT = 0x0002,
};

enum {
    LIGHTDEF_USE_LIGHTMAP = 0x0001,
    LIGHTDEF_USE_LIGHT_VECTOR = 0x0002,
    LIGHTDEF_USE_LIGHT_VERTEX = 0x0003,
    LIGHTDEF_LIGHTTYPE_MASK = 0x0003,
    LIGHTDEF_ENTITY_VERTEX_ANIMATION = 0x0004,
    LIGHTDEF_USE_TCGEN_AND_TCMOD = 0x0008,
    LIGHTDEF_USE_PARALLAXMAP = 0x0010,
    LIGHTDEF_USE_SHADOWMAP = 0x0020,
    LIGHTDEF_ENTITY_BONE_ANIMATION = 0x0040,
    LIGHTDEF_ALL = 0x007F,
    LIGHTDEF_COUNT = 0x0080
};

enum {
    SHADOWMAPDEF_USE_VERTEX_ANIMATION = 0x0001,
    SHADOWMAPDEF_USE_BONE_ANIMATION = 0x0002,
    SHADOWMAPDEF_ALL = 0x0003,
    SHADOWMAPDEF_COUNT = 0x0004
};

/* the material pass of the screen space reflections (r_ssr) */
enum {
    SSRDEF_STATIC = 0,
    SSRDEF_VERTEX_ANIMATION,
    SSRDEF_BONE_ANIMATION,
    SSRDEF_COUNT
};

/* the water caustic pass (r_caustics) */
enum {
    CAUSTICSDEF_STATIC = 0,
    CAUSTICSDEF_VERTEX_ANIMATION,
    CAUSTICSDEF_BONE_ANIMATION,
    CAUSTICSDEF_COUNT
};

enum {
    GLSL_INT,
    GLSL_FLOAT,
    GLSL_FLOAT5,
    GLSL_VEC2,
    GLSL_VEC3,
    GLSL_VEC4,
    GLSL_MAT16,
    GLSL_MAT16_BONEMATRIX
};

typedef enum {
    UNIFORM_DIFFUSEMAP = 0,
    UNIFORM_LIGHTMAP,
    UNIFORM_NORMALMAP,
    UNIFORM_DELUXEMAP,
    UNIFORM_SPECULARMAP,

    UNIFORM_TEXTUREMAP,
    UNIFORM_LEVELSMAP,
    UNIFORM_CUBEMAP,

    UNIFORM_SCREENIMAGEMAP,
    UNIFORM_SCREENDEPTHMAP,

    UNIFORM_SHADOWMAP,
    UNIFORM_SHADOWMAP2,
    UNIFORM_SHADOWMAP3,
    UNIFORM_SHADOWMAP4,

    UNIFORM_SHADOWMVP,
    UNIFORM_SHADOWMVP2,
    UNIFORM_SHADOWMVP3,
    UNIFORM_SHADOWMVP4,

    UNIFORM_ENABLETEXTURES,

    UNIFORM_DIFFUSETEXMATRIX0,
    UNIFORM_DIFFUSETEXMATRIX1,
    UNIFORM_DIFFUSETEXMATRIX2,
    UNIFORM_DIFFUSETEXMATRIX3,
    UNIFORM_DIFFUSETEXMATRIX4,
    UNIFORM_DIFFUSETEXMATRIX5,
    UNIFORM_DIFFUSETEXMATRIX6,
    UNIFORM_DIFFUSETEXMATRIX7,

    UNIFORM_TCGEN0,
    UNIFORM_TCGEN0VECTOR0,
    UNIFORM_TCGEN0VECTOR1,

    UNIFORM_DEFORMGEN,
    UNIFORM_DEFORMPARAMS,

    UNIFORM_COLORGEN,
    UNIFORM_ALPHAGEN,
    UNIFORM_COLOR,
    UNIFORM_BASECOLOR,
    UNIFORM_VERTCOLOR,

    UNIFORM_DLIGHTINFO,
    UNIFORM_LIGHTFORWARD,
    UNIFORM_LIGHTUP,
    UNIFORM_LIGHTRIGHT,
    UNIFORM_LIGHTORIGIN,
    UNIFORM_MODELLIGHTDIR,
    UNIFORM_LIGHTRADIUS,
    UNIFORM_AMBIENTLIGHT,
    UNIFORM_DIRECTEDLIGHT,

    UNIFORM_PORTALRANGE,

    UNIFORM_FOGDISTANCE,
    UNIFORM_FOGDEPTH,
    UNIFORM_FOGEYET,
    UNIFORM_FOGCOLORMASK,

    UNIFORM_MODELMATRIX,
    UNIFORM_MODELVIEWPROJECTIONMATRIX,

    UNIFORM_TIME,
    UNIFORM_VERTEXLERP,
    UNIFORM_NORMALSCALE,
    UNIFORM_SPECULARSCALE,

    UNIFORM_VIEWINFO,
    UNIFORM_VIEWORIGIN,
    UNIFORM_LOCALVIEWORIGIN,
    UNIFORM_VIEWFORWARD,
    UNIFORM_VIEWLEFT,
    UNIFORM_VIEWUP,

    UNIFORM_INVTEXRES,
    UNIFORM_AUTOEXPOSUREMINMAX,
    UNIFORM_TONEMINAVGMAXLINEAR,

    UNIFORM_PRIMARYLIGHTORIGIN,
    UNIFORM_PRIMARYLIGHTCOLOR,
    UNIFORM_PRIMARYLIGHTAMBIENT,
    UNIFORM_PRIMARYLIGHTRADIUS,

    UNIFORM_CUBEMAPINFO,

    UNIFORM_ALPHATEST,

    UNIFORM_BONEMATRIX,

    UNIFORM_COLORBLIND0,
    UNIFORM_COLORBLIND1,
    UNIFORM_COLORBLIND2,

    UNIFORM_HAZEPARAMS,

    UNIFORM_FILMGRADE,
    UNIFORM_FILMLENS,
    UNIFORM_FILMLUT,
    UNIFORM_FILMDISPLAY,
    UNIFORM_LUTMAP,

    UNIFORM_WATERDEPTHMAP,
    UNIFORM_EFFECTRECT,
    UNIFORM_EFFECTPARAMS,

    UNIFORM_AOMAP,
    UNIFORM_AOPARAMS,

    UNIFORM_WETMAP,
    UNIFORM_WETPARAMS,
    UNIFORM_CONTACTSHADOWMAP,
    UNIFORM_CONTACTSHADOWPARAMS,

    UNIFORM_SOFTDEPTHMAP,
    UNIFORM_SOFTPARAMS,

    UNIFORM_DSHADOWMAP,
    UNIFORM_DSHADOWINFO0,
    UNIFORM_DSHADOWINFO1,
    UNIFORM_DSHADOWINFO2,

    UNIFORM_SSGIMAP,
    UNIFORM_SSGIPARAMS,
    UNIFORM_SSGIREPROJECT,

    UNIFORM_COUNT
} uniform_t;

typedef struct shaderProgram_s {
    char name[MAX_QPATH];

    GLuint program;
    GLuint vertexShader;
    GLuint fragmentShader;
    uint32_t attribs;

    GLint uniforms[UNIFORM_COUNT];
    short uniformBufferOffsets[UNIFORM_COUNT];
    char* uniformBuffer;
} shaderProgram_t;

typedef struct {
    int x, y, width, height;
    float fov_x, fov_y;
    vec3_t vieworg;
    vec3_t viewaxis[3];

    stereoFrame_t stereoFrame;

    int time;
    int rdflags;

    byte areamask[MAX_MAP_AREA_BYTES];
    qboolean areamaskModified;

    double floatTime;

    float blurFactor;

    char text[MAX_RENDER_STRINGS][MAX_RENDER_STRING_LENGTH];

    int num_entities;
    trRefEntity_t* entities;

    int num_dlights;
    struct dlight_s* dlights;

    int numPolys;
    struct srfPoly_s* polys;

    int numDrawSurfs;
    struct drawSurf_s* drawSurfs;

    unsigned int dlightMask;
    int num_pshadows;
    struct pshadow_s* pshadows;

    float sunShadowMvp[4][16];
    float sunDir[4];
    float sunCol[4];
    float sunAmbCol[4];

    float autoExposureMinMax[2];
    float toneMinAvgMaxLinear[3];

    int numShockwaves;
    shockwave_t shockwaves[MAX_SHOCKWAVES];
    int numPlasmaBolts;
    plasmaBolt_t plasmaBolts[MAX_PLASMABOLTS];

    int numHeatVolumes;
    heatVolume_t heatVolumes[MAX_HEATVOLUMES];

    // energy beam segments of this scene, in the tr_beamfx.c pool
    int firstBeamFx;
    int numBeamFx;
} trRefdef_t;

#define MAX_SKIN_SURFACES 256

typedef struct {
    char name[MAX_QPATH];
    shader_t* shader;
} skinSurface_t;

typedef struct skin_s {
    char name[MAX_QPATH];
    int numSurfaces;
    skinSurface_t* surfaces;
} skin_t;

typedef struct {
    int originalBrushNumber;
    vec3_t bounds[2];

    unsigned colorInt;
    float tcScale;
    fogParms_t parms;

    qboolean hasSurface;
    float surface[4];
} fog_t;

typedef enum {
    VPF_NONE = 0x00,
    VPF_NOVIEWMODEL = 0x01,
    VPF_SHADOWMAP = 0x02,
    VPF_DEPTHSHADOW = 0x04,
    VPF_DEPTHCLAMP = 0x08,
    VPF_ORTHOGRAPHIC = 0x10,
    VPF_USESUNLIGHT = 0x20,
    VPF_FARPLANEFRUSTUM = 0x40,
    VPF_NOCUBEMAPS = 0x80,
    VPF_DLIGHTSHADOW = 0x100  // a face of a dynamic light's shadow (r_dlightShadows)
} viewParmFlags_t;

typedef struct {
    orientationr_t or ;
    orientationr_t world;
    vec3_t pvsOrigin;
    qboolean isPortal;
    qboolean isMirror;
    viewParmFlags_t flags;
    int frameSceneNum;
    int frameCount;
    cplane_t portalPlane;
    int viewportX, viewportY, viewportWidth, viewportHeight;
    FBO_t* targetFbo;
    int targetFboLayer;
    int targetFboCubemapIndex;
    float fovX, fovY;
    float projectionMatrix[16];
    cplane_t frustum[5];
    vec3_t visBounds[2];
    float zFar;
    float zNear;  // > 0: the near plane of this view instead of r_znear
    stereoFrame_t stereoFrame;

    // r_dlightShadows: the light this view is a face of (an index in the
    // refdef's dlights), and 1 on the first and 2 on the last face of the
    // frame's shadow pass (its GPU timer)
    int dlightShadowLight;
    int dlightShadowMark;

    // r_taa (tr_taa.c): the anti-aliased view of the frame, its jitter
    // (added to projectionMatrix[8] and [9]) and the camera of the frame before
    qboolean taaView;
    qboolean taaReset;
    float taaJitter[2];
    float taaCameraMove;
    float taaPrevViewProj[16];
} viewParms_t;

typedef byte color4ub_t[4];

typedef enum {
    SF_BAD,
    SF_SKIP,
    SF_FACE,
    SF_GRID,
    SF_TRIANGLES,
    SF_POLY,
    SF_MDV,
    SF_MDR,
    SF_IQM,
    SF_FLARE,
    SF_ENTITY,
    SF_VAO_MDVMESH,
    SF_VAO_IQM,
    SF_EDGECHIP,  // r_edgeChip: a chipped world surface in the static VAO of tr_edgechip.c

    SF_NUM_SURFACE_TYPES,
    SF_MAX = 0x7fffffff
} surfaceType_t;

typedef struct drawSurf_s {
    uint64_t sort;
    int cubemapIndex;
    surfaceType_t* surface;
} drawSurf_t;

#define MAX_FACE_POINTS 64

#define MAX_PATCH_SIZE 32
#define MAX_GRID_SIZE 65

typedef struct srfPoly_s {
    surfaceType_t surfaceType;
    qhandle_t hShader;
    int fogIndex;
    int numVerts;
    polyVert_t* verts;
    float softSize; /* main view only: > 0 for a camera facing quad that fades into the scene, its half size */
} srfPoly_t;

typedef struct srfFlare_s {
    surfaceType_t surfaceType;
    vec3_t origin;
    vec3_t normal;
    vec3_t color;
} srfFlare_t;

typedef struct {
    vec3_t xyz;
    vec2_t st;
    vec2_t lightmap;
    int16_t normal[4];
    int16_t tangent[4];
    int16_t lightdir[4];
    uint16_t color[4];

#if DEBUG_OPTIMIZEVERTICES
    unsigned int id;
#endif
} srfVert_t;

#define srfVert_t_cleared(x) srfVert_t(x) = {{0, 0, 0}, {0, 0}, {0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}}

typedef struct srfBspSurface_s {
    surfaceType_t surfaceType;

    int dlightBits;
    int pshadowBits;

    vec3_t cullBounds[2];
    vec3_t cullOrigin;
    float cullRadius;
    cplane_t cullPlane;

    int numIndexes;
    glIndex_t* indexes;

    int numVerts;
    srfVert_t* verts;

    vec3_t lodOrigin;
    float lodRadius;
    int lodFixed;
    int lodStitched;

    int width, height;
    float* widthLodError;
    float* heightLodError;
} srfBspSurface_t;

// r_edgeChip: a chipped world surface, a range of the static edge chip VAO (tr_edgechip.c)
typedef struct srfEdgeChip_s {
    surfaceType_t surfaceType;
    int dlightBits;
    int pshadowBits;
    int firstIndex, numIndexes;  // GL_UNSIGNED_INT indexes
    int numVerts;
    // the chamfers alone (the end of the range above), drawn for a chipped
    // neighbour when this surface is not drawn chipped itself
    struct srfEdgeChip_s* chamfers;
    struct msurface_s** partners;  // surfaces sharing a chipped edge with this one
    int numPartners;
    int drawnView;  // tr.viewCount when drawn chipped
    vec3_t bounds[2];  // of the surface, with the chips (r_caustics picks surfaces by it)
} srfEdgeChip_t;

typedef struct {
    vec3_t translate;
    quat_t rotate;
    vec3_t scale;
} iqmTransform_t;

typedef struct {
    int num_vertexes;
    int num_triangles;
    int num_frames;
    int num_surfaces;
    int num_joints;
    int num_poses;
    struct srfIQModel_s* surfaces;

    int* triangles;

    float* positions;
    float* texcoords;
    float* normals;
    float* tangents;
    byte* colors;
    int* influences;

    byte* influenceBlendIndexes;
    union {
        float* f;
        byte* b;
    } influenceBlendWeights;

    int blendWeightsType;

    char* jointNames;
    int* jointParents;
    float* bindJoints;
    float* invBindJoints;
    iqmTransform_t* poses;
    float* bounds;

    int numVaoSurfaces;
    struct srfVaoIQModel_s* vaoSurfaces;
} iqmData_t;

typedef struct srfIQModel_s {
    surfaceType_t surfaceType;
    char name[MAX_QPATH];
    shader_t* shader;
    iqmData_t* data;
    int first_vertex, num_vertexes;
    int first_triangle, num_triangles;
    int first_influence, num_influences;
} srfIQModel_t;

typedef struct srfVaoIQModel_s {
    surfaceType_t surfaceType;

    iqmData_t* iqmData;
    struct srfIQModel_s* iqmSurface;

    int numIndexes;
    int numVerts;

    vao_t* vao;
} srfVaoIQModel_t;

typedef struct srfVaoMdvMesh_s {
    surfaceType_t surfaceType;

    struct mdvModel_s* mdvModel;
    struct mdvSurface_s* mdvSurface;

    int numIndexes;
    int numVerts;

    vao_t* vao;
} srfVaoMdvMesh_t;

extern void (*rb_surfaceTable[SF_NUM_SURFACE_TYPES])(void*);

typedef struct pshadow_s {
    float sort;

    int numEntities;
    int entityNums[8];
    vec3_t entityOrigins[8];
    float entityRadiuses[8];

    float viewRadius;
    vec3_t viewOrigin;

    vec3_t lightViewAxis[3];
    vec3_t lightOrigin;
    float lightRadius;
    cplane_t cullPlane;
} pshadow_t;

#define SIDE_FRONT 0
#define SIDE_BACK 1
#define SIDE_ON 2

#define CULLINFO_NONE 0
#define CULLINFO_BOX 1
#define CULLINFO_SPHERE 2
#define CULLINFO_PLANE 4

typedef struct cullinfo_s {
    int type;
    vec3_t bounds[2];
    vec3_t localOrigin;
    float radius;
    cplane_t plane;
} cullinfo_t;

typedef struct msurface_s {
    struct shader_s* shader;
    int fogIndex;
    int cubemapIndex;
    cullinfo_t cullinfo;

    surfaceType_t* data;
    surfaceType_t* chipData;  // r_edgeChip: the same surface with chipped edges (tr_edgechip.c), or NULL
} msurface_t;

#define CONTENTS_NODE -1
typedef struct mnode_s {
    int contents;
    int visCounts[MAX_VISCOUNTS];
    vec3_t mins, maxs;
    struct mnode_s* parent;

    cplane_t* plane;
    struct mnode_s* children[2];

    int cluster;
    int area;

    int firstmarksurface;
    int nummarksurfaces;
} mnode_t;

typedef struct {
    vec3_t bounds[2];
    int firstSurface;
    int numSurfaces;
} bmodel_t;

typedef struct {
    int cellId;
    bmodel_t* bmodel;
    vec3_t center;
    vec3_t normal;
    vec3_t rect[4];
} adSurface_t;

typedef struct {
    char name[MAX_QPATH];
    char baseName[MAX_QPATH];

    int dataSize;

    int numShaders;
    dshader_t* shaders;

    int numBModels;
    bmodel_t* bmodels;

    int numplanes;
    cplane_t* planes;

    int numnodes;
    int numDecisionNodes;
    mnode_t* nodes;

    int numWorldSurfaces;

    int numsurfaces;
    msurface_t* surfaces;
    int* surfacesViewCount;
    int* surfacesDlightBits;
    int* surfacesPshadowBits;

    int nummarksurfaces;
    int* marksurfaces;

    int numfogs;
    fog_t* fogs;

    vec3_t lightGridOrigin;
    vec3_t lightGridSize;
    vec3_t lightGridInverseSize;
    int lightGridBounds[3];
    byte* lightGridData;
    uint16_t* lightGrid16;

    int numClusters;
    int clusterBytes;
    const byte* vis;

    char* entityString;
    char* entityParsePoint;

    int numAds;
    dadvertisement_t ads[MAX_MAP_ADVERTISEMENTS];
    int adsLightmap[MAX_MAP_ADVERTISEMENTS];
    char adShaders[MAX_MAP_ADVERTISEMENTS][MAX_QPATH];

    int numAdSurfaces;
    adSurface_t adSurfaces[MAX_MAP_ADVERTISEMENTS];
} world_t;

typedef struct {
    float bounds[2][3];
    float localOrigin[3];
    float radius;
} mdvFrame_t;

typedef struct {
    float origin[3];
    float axis[3][3];
} mdvTag_t;

typedef struct {
    char name[MAX_QPATH];
} mdvTagName_t;

typedef struct {
    vec3_t xyz;
    int16_t normal[4];
    int16_t tangent[4];
} mdvVertex_t;

typedef struct {
    float st[2];
} mdvSt_t;

typedef struct mdvSurface_s {
    surfaceType_t surfaceType;

    char name[MAX_QPATH];

    int numShaderIndexes;
    int* shaderIndexes;

    int numVerts;
    mdvVertex_t* verts;
    mdvSt_t* st;

    int numIndexes;
    glIndex_t* indexes;

    struct mdvModel_s* model;
} mdvSurface_t;

typedef struct mdvModel_s {
    int numFrames;
    mdvFrame_t* frames;

    int numTags;
    mdvTag_t* tags;
    mdvTagName_t* tagNames;

    int numSurfaces;
    mdvSurface_t* surfaces;

    int numVaoSurfaces;
    srfVaoMdvMesh_t* vaoSurfaces;

    int numSkins;
} mdvModel_t;

typedef enum {
    MOD_BAD,
    MOD_BRUSH,
    MOD_MESH,
    MOD_MDR,
    MOD_IQM
} modtype_t;

typedef struct model_s {
    char name[MAX_QPATH];
    modtype_t type;
    int index;

    int dataSize;
    bmodel_t* bmodel;
    mdvModel_t* mdv[MD3_MAX_LODS];
    void* modelData;

    int numLods;
} model_t;

#define MAX_MOD_KNOWN 1024

void R_ModelInit(void);
model_t* R_GetModelByHandle(qhandle_t hModel);
int R_LerpTag(orientation_t* tag, qhandle_t handle, int startFrame, int endFrame, float frac, const char* tagName);
void R_ModelBounds(qhandle_t handle, vec3_t mins, vec3_t maxs);

void R_Modellist_f(void);

#define MAX_DRAWIMAGES 2048
#define MAX_SKINS 1024

#define MAX_DRAWSURFS 0x10000
#define DRAWSURF_MASK (MAX_DRAWSURFS - 1)

#define QSORT_FOGNUM_SHIFT 2
#define QSORT_REFENTITYNUM_SHIFT 7
#define QSORT_SHADERNUM_SHIFT (QSORT_REFENTITYNUM_SHIFT + REFENTITYNUM_BITS)
#if (QSORT_SHADERNUM_SHIFT + SHADERNUM_BITS) > 64
#error "Need to update sorting, too many bits."
#endif
#define QSORT_PSHADOW_SHIFT 1

extern int gl_filter_min, gl_filter_max;

typedef struct {
    int c_sphere_cull_patch_in, c_sphere_cull_patch_clip, c_sphere_cull_patch_out;
    int c_box_cull_patch_in, c_box_cull_patch_clip, c_box_cull_patch_out;
    int c_sphere_cull_md3_in, c_sphere_cull_md3_clip, c_sphere_cull_md3_out;
    int c_box_cull_md3_in, c_box_cull_md3_clip, c_box_cull_md3_out;

    int c_leafs;
    int c_dlightSurfaces;
    int c_dlightSurfacesCulled;
} frontEndCounters_t;

#define FOG_TABLE_SIZE 256
#define FUNCTABLE_SIZE 1024
#define FUNCTABLE_SIZE2 10
#define FUNCTABLE_MASK (FUNCTABLE_SIZE - 1)

typedef struct {
    qboolean finishCalled;
    int texEnv[2];
    int faceCulling;
    int faceCullFront;
    uint32_t glStateBits;
    uint32_t storedGlState;
    float vertexAttribsInterpolation;
    qboolean vertexAnimation;
    int boneAnimation;
    mat4_t boneMatrix[IQM_MAX_JOINTS];
    uint32_t vertexAttribsEnabled;
    FBO_t* currentFBO;
    vao_t* currentVao;
    mat4_t modelview;
    mat4_t projection;
    mat4_t modelviewProjection;
} glstate_t;

typedef enum {
    MI_NONE,
    MI_NVX,
    MI_ATI
} memInfo_t;

typedef enum {
    TCR_NONE = 0x0000,
    TCR_RGTC = 0x0001,
    TCR_BPTC = 0x0002,
} textureCompressionRef_t;

typedef struct {
    qboolean intelGraphics;

    qboolean occlusionQuery;
    GLenum occlusionQueryTarget;

    int glslMajorVersion;
    int glslMinorVersion;
    int glslMaxAnimatedBones;

    memInfo_t memInfo;

    qboolean framebufferObject;
    int maxRenderbufferSize;
    qboolean textureNonPowerOfTwo;
    int maxColorAttachments;

    qboolean textureFloat;
    textureCompressionRef_t textureCompression;
    qboolean swizzleNormalmap;

    qboolean framebufferMultisample;
    qboolean framebufferBlit;

    qboolean depthClamp;
    qboolean seamlessCubeMap;

    qboolean vertexArrayObject;
    qboolean directStateAccess;

    int maxVertexAttribs;
    qboolean gpuVertexAnimation;

    GLenum vaoCacheGlIndexType;
    size_t vaoCacheGlIndexSize;

    qboolean readDepth;
    qboolean readStencil;
    qboolean shadowSamplers;
    qboolean standardDerivatives;
} glRefConfig_t;

typedef struct {
    int c_surfaces, c_shaders, c_vertexes, c_indexes, c_totalIndexes;
    int c_surfBatches;
    float c_overDraw;

    int c_vaoBinds;
    int c_vaoVertexes;
    int c_vaoIndexes;

    int c_staticVaoDraws;
    int c_dynamicVaoDraws;

    int c_dlightVertexes;
    int c_dlightIndexes;

    int c_flareAdds;
    int c_flareTests;
    int c_flareRenders;

    int c_glslShaderBinds;
    int c_genericDraws;
    int c_lightallDraws;
    int c_fogDraws;
    int c_dlightDraws;

    int msec;
} backEndCounters_t;

#define MAX_FRAME_FENCES 4

typedef struct {
    trRefdef_t refdef;
    viewParms_t viewParms;
    orientationr_t or ;
    backEndCounters_t pc;
    qboolean isHyperspace;
    trRefEntity_t* currentEntity;
    qboolean skyRenderedThisView;

    qboolean projection2D;
    byte color2D[4];
    qboolean vertexes2D;
    trRefEntity_t entity2D;

    FBO_t* last2DFBO;
    qboolean colorMask[4];
    qboolean depthFill;
    int prepassPart; /* depth prepass split for the contact shadows: 1 the world, 2 the models, 0 all */
    qboolean waterMask;      /* the depth fill in progress draws water surfaces only */
    qboolean waterMaskDrawn; /* and it found some */
    qboolean ssrFill;        /* the depth fill in progress is the material pass of the screen space reflections */
    qboolean velocityFill;   /* the depth fill in progress is the entity motion of r_taa */
    qboolean causticFill;    /* the depth fill in progress is the water caustic pass (r_caustics) */
    qboolean softSprites;    /* tr.softDepthImage holds this view's opaque depth: sprites fade into it */

    GLsync frameFences[MAX_FRAME_FENCES];
    int fenceIndex;

    qboolean videoAccumReady; /* screenScratchFbo holds the motion blurred video frame to capture */
} backEndState_t;

typedef struct {
    qboolean registered;

    int visIndex;
    int visClusters[MAX_VISCOUNTS];
    int visCounts[MAX_VISCOUNTS];

    int frameCount;
    int sceneCount;
    int viewCount;

    int frameSceneNum;

    qboolean worldMapLoaded;
    qboolean worldDeluxeMapping;
    vec2_t autoExposureMinMax;
    vec3_t toneMinAvgMaxLevel;
    world_t* world;

    const byte* externalVisData;

    image_t* defaultImage;
    image_t* scratchImage[32];
    image_t* fogImage;
    image_t* dlightImage;
    image_t* flareImage;
    image_t* whiteImage;
    image_t* identityLightImage;

    image_t* shadowCubemaps[MAX_DLIGHTS];

    image_t* renderImage;
    image_t* sunRaysImage;
    image_t* renderDepthImage;
    image_t* waterDepthImage;
    image_t* causticsImage;  // the tileable caustic net of r_caustics
    image_t* softDepthImage;
    image_t* pshadowMaps[MAX_DRAWN_PSHADOWS];
    image_t* screenScratchImage;
    image_t* textureScratchImage[2];
    image_t* quarterImage[2];
    image_t* calcLevelsImage;
    image_t* targetLevelsImage;
    image_t* fixedLevelsImage;
    image_t* sunShadowDepthImage[4];
    image_t* dlightShadowImage;  // r_dlightShadows: the depth atlas of the lights' cube faces
    image_t* screenShadowImage;
    image_t* screenSsaoImage;
    image_t* hdrDepthImage;
    image_t* renderCubeImage;

    image_t* textureDepthImage;

    FBO_t* renderFbo;
    FBO_t* msaaResolveFbo;
    FBO_t* sunRaysFbo;
    FBO_t* depthFbo;
    FBO_t* pshadowFbos[MAX_DRAWN_PSHADOWS];
    FBO_t* dlightShadowFbo;
    FBO_t* screenScratchFbo;
    image_t* videoAccumImage; /* motion blur sum of video sub-frames, created on first use */
    FBO_t* videoAccumFbo;
    image_t* videoYuvImage; /* a video frame packed as I420 bytes, 4 per texel; created on first use */
    FBO_t* videoYuvFbo;
    shaderProgram_t videoYuvShader;
    qboolean videoYuvTried; /* the shader and target were made (or failed) once */
    FBO_t* waterDepthFbo;
    FBO_t* softDepthFbo;
    FBO_t* textureScratchFbo[2];
    FBO_t* quarterFbo[2];
    FBO_t* calcLevelsFbo;
    FBO_t* targetLevelsFbo;
    FBO_t* sunShadowFbo[4];
    FBO_t* screenShadowFbo;
    FBO_t* screenSsaoFbo;
    FBO_t* hdrDepthFbo;
    FBO_t* renderCubeFbo;

    shader_t* defaultShader;
    shader_t* shadowShader;
    shader_t* projectionShadowShader;

    shader_t* flareShader;
    shader_t* sunShader;
    shader_t* sunFlareShader;

    int numLightmaps;
    int lightmapSize;
    image_t** lightmaps;
    image_t** deluxemaps;

    int fatLightmapCols;
    int fatLightmapRows;

    int numCubemaps;
    cubemap_t* cubemaps;

    trRefEntity_t* currentEntity;
    trRefEntity_t worldEntity;
    int currentEntityNum;
    int shiftedEntityNum;
    model_t* currentModel;

    shaderProgram_t genericShader[GENERICDEF_COUNT];
    shaderProgram_t textureColorShader;
    shaderProgram_t fogShader[FOGDEF_COUNT];
    shaderProgram_t dlightShader[DLIGHTDEF_COUNT];
    shaderProgram_t lightallShader[LIGHTDEF_COUNT];
    shaderProgram_t shadowmapShader[SHADOWMAPDEF_COUNT];
    shaderProgram_t ssrGbufferShader[SSRDEF_COUNT];
    shaderProgram_t causticsShader[CAUSTICSDEF_COUNT];
    shaderProgram_t pshadowShader;
    shaderProgram_t down4xShader;
    shaderProgram_t bokehShader;
    shaderProgram_t tonemapShader;
    shaderProgram_t calclevels4xShader[2];
    shaderProgram_t shadowmaskShader;
    shaderProgram_t ssaoShader;
    shaderProgram_t depthHazeShader;
    shaderProgram_t filmShader;
    shaderProgram_t dofShader;
    shaderProgram_t refractShader;
    shaderProgram_t shockwaveShader;
    shaderProgram_t plasmaShader;
    shaderProgram_t heatHazeShader;
    shaderProgram_t lavaSmokeShader;
    shaderProgram_t depthBlurShader[4];
    shaderProgram_t testcubeShader;

    shaderProgram_t qlColorCorrectShader[4];
    shaderProgram_t qlBrightPassShader;
    shaderProgram_t qlBlurShader[2];
    shaderProgram_t qlCombineShader[2];
    image_t* qlBloomImage[8];
    FBO_t* qlBloomFbo[8];

    /* colour blind correction matrix rows, filled by RB_ColorCorrect */
    vec3_t colorBlindRows[3];

    viewParms_t viewParms;

    float identityLight;
    int identityLightByte;
    int overbrightBits;

    orientationr_t or ;

    trRefdef_t refdef;

    int viewCluster;

    float sunShadowScale;

    qboolean sunShadows;
    qboolean sunShadowsFromMapSun; /* the sun is a stock q3map_sun, so its light is already baked */
    vec3_t sunLight;
    vec3_t sunDirection;
    vec3_t lastCascadeSunDirection;
    float lastCascadeSunMvp[16];

    frontEndCounters_t pc;
    int frontEndMsec;

    // this frame so far: a scene that only simulated (RDF_SIMULATE), and
    // anything really drawn (a scene, 2D); a frame with the first and not
    // the second is not presented
    qboolean frameSimulated;
    qboolean frameDrawn;

    model_t* models[MAX_MOD_KNOWN];
    int numModels;

    int numImages;
    image_t* images[MAX_DRAWIMAGES];

    int numFBOs;
    FBO_t* fbos[MAX_FBOS];

    int numVaos;
    vao_t* vaos[MAX_VAOS];

    int numShaders;
    shader_t* shaders[MAX_SHADERS];
    shader_t* sortedShaders[MAX_SHADERS];

    int numSkins;
    skin_t* skins[MAX_SKINS];

    GLuint sunFlareQuery[2];
    int sunFlareQueryIndex;
    qboolean sunFlareQueryActive[2];

    float sinTable[FUNCTABLE_SIZE];
    float squareTable[FUNCTABLE_SIZE];
    float triangleTable[FUNCTABLE_SIZE];
    float sawToothTable[FUNCTABLE_SIZE];
    float inverseSawToothTable[FUNCTABLE_SIZE];
    float fogTable[FOG_TABLE_SIZE];
} trGlobals_t;

extern backEndState_t backEnd;
extern trGlobals_t tr;
extern glstate_t glState;
extern glRefConfig_t glRefConfig;

extern cvar_t* r_flareSize;
extern cvar_t* r_flareFade;
#define FLARE_STDCOEFF "150"
extern cvar_t* r_flareCoeff;

extern cvar_t* r_railWidth;
extern cvar_t* r_railCoreWidth;
extern cvar_t* r_railSegmentLength;
extern cvar_t* r_mergeSprites;

extern cvar_t* r_ignore;
extern cvar_t* r_verbose;

extern cvar_t* r_znear;
extern cvar_t* r_zproj;
extern cvar_t* r_stereoSeparation;

extern cvar_t* r_measureOverdraw;

extern cvar_t* r_lodbias;
extern cvar_t* r_lodscale;

extern cvar_t* r_inGameVideo;
extern cvar_t* r_fastsky;
extern cvar_t* r_fastSkyColor;
extern cvar_t* r_drawSkyFloor;
extern cvar_t* r_teleporterFlash;
extern cvar_t* r_drawSun;
extern cvar_t* r_dynamiclight;
extern cvar_t* r_dlightBacks;
extern cvar_t* r_dlightModelMax;  // ceiling of the dynamic light on models (FX-55)

extern cvar_t* r_norefresh;
extern cvar_t* r_drawentities;
extern cvar_t* r_drawworld;
extern cvar_t* r_speeds;
extern cvar_t* r_detailTextures;
extern cvar_t* r_novis;
extern cvar_t* r_nocull;
extern cvar_t* r_facePlaneCull;
extern cvar_t* r_nocurves;
extern cvar_t* r_showcluster;

extern cvar_t* r_gamma;
extern cvar_t* r_displayRefresh;

extern cvar_t* r_ext_framebuffer_object;
extern cvar_t* r_ext_texture_float;
extern cvar_t* r_ext_framebuffer_multisample;
extern cvar_t* r_arb_seamless_cube_map;
extern cvar_t* r_arb_vertex_array_object;
extern cvar_t* r_ext_direct_state_access;

extern cvar_t* r_nobind;
extern cvar_t* r_singleShader;
extern cvar_t* r_roundImagesDown;
extern cvar_t* r_colorMipLevels;
extern cvar_t* r_picmip;
extern cvar_t* r_picmipExplosions;
extern cvar_t* r_finish;
extern cvar_t* r_maxQueuedFrames;
extern cvar_t* r_videoReadbackBuffers;
extern cvar_t* r_textureMode;
extern cvar_t* r_offsetFactor;
extern cvar_t* r_offsetUnits;

extern cvar_t* r_fullbright;
extern cvar_t* r_lightmap;
extern cvar_t* r_vertexLight;
extern cvar_t* r_uiFullScreen;

extern cvar_t* r_logFile;
extern cvar_t* r_showtris;
extern cvar_t* r_showsky;
extern cvar_t* r_shownormals;
extern cvar_t* r_clear;

extern cvar_t* r_shadows;
extern cvar_t* r_flares;

extern cvar_t* r_intensity;

extern cvar_t* r_lockpvs;
extern cvar_t* r_noportals;
extern cvar_t* r_portalOnly;

extern cvar_t* r_subdivisions;
extern cvar_t* r_lodCurveError;
extern cvar_t* r_skipBackEnd;

extern cvar_t* r_anaglyphMode;

extern cvar_t* r_externalGLSL;

extern cvar_t* r_hdr;
extern cvar_t* r_floatLightmap;
extern cvar_t* r_postProcess;

extern cvar_t* r_toneMap;
extern cvar_t* r_forceToneMap;
extern cvar_t* r_forceToneMapMin;
extern cvar_t* r_forceToneMapAvg;
extern cvar_t* r_forceToneMapMax;

extern cvar_t* r_autoExposure;
extern cvar_t* r_forceAutoExposure;
extern cvar_t* r_forceAutoExposureMin;
extern cvar_t* r_forceAutoExposureMax;

extern cvar_t* r_cameraExposure;

extern cvar_t* r_depthPrepass;
extern cvar_t* r_ssao;

extern cvar_t* r_depthHaze;
extern cvar_t* r_ssr;
extern cvar_t* r_ao;
extern cvar_t* r_aoDetail;
extern cvar_t* r_aoMultiBounce;
extern cvar_t* r_depthHazeAmount;
extern cvar_t* r_depthHazeNear;
extern cvar_t* r_depthHazeFar;

extern cvar_t* r_film;
extern cvar_t* r_filmContrast;
extern cvar_t* r_filmSaturation;
extern cvar_t* r_filmTint;
extern cvar_t* r_filmSharpen;
extern cvar_t* r_filmVignette;
extern cvar_t* r_filmGrain;
extern cvar_t* r_filmAberration;
extern cvar_t* r_filmGrainSize;
extern cvar_t* r_filmLut;
extern cvar_t* r_filmLutStrength;
extern cvar_t* r_filmLutPerMap;

extern cvar_t* r_dof;
extern cvar_t* r_waterRefraction;

extern cvar_t* r_normalMapping;
extern cvar_t* r_specularMapping;
extern cvar_t* r_deluxeMapping;
extern cvar_t* r_parallaxMapping;
extern cvar_t* r_parallaxMapOffset;
extern cvar_t* r_parallaxMapShadows;
extern cvar_t* r_parallaxGrazing;
extern cvar_t* r_cubeMapping;
extern cvar_t* r_cubemapSize;
extern cvar_t* r_deluxeSpecular;
extern cvar_t* r_pbr;
extern cvar_t* r_baseNormalX;
extern cvar_t* r_baseNormalY;
extern cvar_t* r_baseParallax;
extern cvar_t* r_baseSpecular;
extern cvar_t* r_baseGloss;
extern cvar_t* r_glossType;
extern cvar_t* r_dlightMode;
extern cvar_t* r_pshadowDist;
extern cvar_t* r_playerShadowSoftness;
extern cvar_t* r_playerShadowStrength;
extern cvar_t* r_mergeLightmaps;
extern cvar_t* r_imageUpsample;
extern cvar_t* r_imageUpsampleMaxSize;
extern cvar_t* r_imageUpsampleType;
extern cvar_t* r_genNormalMaps;
extern cvar_t* r_forceSun;
extern cvar_t* r_forceSunLightScale;
extern cvar_t* r_forceSunAmbientScale;
extern cvar_t* r_sunlightMode;
extern cvar_t* r_drawSunRays;
extern cvar_t* r_sunShadows;
extern cvar_t* r_sunShadowScale;
extern cvar_t* r_playerShadows;

/*
Sun shadows are drawn through the sunlight path, and both they and the ambient
occlusion read the depth prepass.  Asking for either implies what it needs, so
each works from a single switch and switching it off leaves nothing behind.
*/
#define R_SUNLIGHT_MODE() (r_sunlightMode->integer ? r_sunlightMode->integer : (r_sunShadows->integer ? 1 : 0))
#define R_DEPTH_PREPASS() (r_depthPrepass->integer || r_ssao->integer || r_sunShadows->integer || r_ssr->integer || r_ao->integer || r_contactShadows->integer)
extern cvar_t* r_shadowFilter;
extern cvar_t* r_shadowBlur;
extern cvar_t* r_shadowMapSize;
extern cvar_t* r_shadowCascadeZNear;
extern cvar_t* r_shadowCascadeZFar;
extern cvar_t* r_shadowCascadeZBias;
extern cvar_t* r_ignoreDstAlpha;

extern cvar_t* r_greyscale;

extern cvar_t* r_ignoreGLErrors;

extern cvar_t* r_overBrightBits;
extern cvar_t* r_mapOverBrightBits;
extern cvar_t* r_mapOverBrightCap;

extern cvar_t* r_debugSurface;
extern cvar_t* r_simpleMipMaps;

extern cvar_t* r_showImages;
extern cvar_t* r_debugSort;

extern cvar_t* r_printShaders;

extern cvar_t* r_marksOnTriangleMeshes;

static ID_INLINE qboolean ShaderRequiresCPUDeforms(const shader_t* shader) {
    if (shader->numDeforms) {
        const deformStage_t* ds = &shader->deforms[0];

        if (shader->numDeforms > 1)
            return qtrue;

        switch (ds->deformation) {
            case DEFORM_WAVE:
            case DEFORM_BULGE:
                return (backEnd.refdef.floatTime != (float)backEnd.refdef.floatTime);

            default:
                return qtrue;
        }
    }

    return qfalse;
}

void R_SwapBuffers(int);

void R_RenderView(viewParms_t* parms);
void R_RenderDlightCubemaps(const refdef_t* fd);
void R_RenderPshadowMaps(const refdef_t* fd);
void R_RenderSunShadowMaps(const refdef_t* fd, int level);
void R_RenderCubemapSide(int cubemapIndex, int cubemapSide, qboolean subscene);

void R_AddMD3Surfaces(trRefEntity_t* e);
void R_AddNullModelSurfaces(trRefEntity_t* e);
void R_AddBeamSurfaces(trRefEntity_t* e);
void R_AddRailSurfaces(trRefEntity_t* e, qboolean isUnderwater);
void R_AddLightningBoltSurfaces(trRefEntity_t* e);

void R_AddPolygonSurfaces(void);

void R_DecomposeSort(uint64_t sort, int* entityNum, shader_t** shader, int* fogNum, int* dlightMap, int* pshadowMap);

void R_AddDrawSurf(surfaceType_t* surface, shader_t* shader, int fogIndex, int dlightMap, int pshadowMap, int cubemap);

void R_CalcTexDirs(vec3_t sdir, vec3_t tdir, const vec3_t v1, const vec3_t v2, const vec3_t v3, const vec2_t w1, const vec2_t w2, const vec2_t w3);
vec_t R_CalcTangentSpace(vec3_t tangent, vec3_t bitangent, const vec3_t normal, const vec3_t sdir, const vec3_t tdir);
qboolean R_CalcTangentVectors(srfVert_t* dv[3]);

#define CULL_IN 0
#define CULL_CLIP 1
#define CULL_OUT 2
void R_LocalNormalToWorld(const vec3_t local, vec3_t world);
void R_LocalPointToWorld(const vec3_t local, vec3_t world);
int R_CullBox(vec3_t bounds[2]);
int R_CullLocalBox(vec3_t bounds[2]);
int R_CullPointAndRadiusEx(const vec3_t origin, float radius, const cplane_t* frustum, int numPlanes);
int R_CullPointAndRadius(const vec3_t origin, float radius);
int R_CullLocalPointAndRadius(const vec3_t origin, float radius);

void R_SetupProjection(viewParms_t* dest, float zProj, float zFar, qboolean computeFrustum);
void R_RotateForEntity(const trRefEntity_t* ent, const viewParms_t* viewParms, orientationr_t* or);

void GL_BindToTMU(image_t* image, int tmu);
void GL_SetDefaultState(void);
void GL_TextureMode(const char* string);
void GL_CheckErrs(char* file, int line);
#define GL_CheckErrors(...) GL_CheckErrs(__FILE__, __LINE__)
void GL_State(unsigned long stateVector);
void GL_SetProjectionMatrix(mat4_t matrix);
void GL_SetModelviewMatrix(mat4_t matrix);
void GL_Cull(int cullType);

#define GLS_SRCBLEND_ZERO 0x00000001
#define GLS_SRCBLEND_ONE 0x00000002
#define GLS_SRCBLEND_DST_COLOR 0x00000003
#define GLS_SRCBLEND_ONE_MINUS_DST_COLOR 0x00000004
#define GLS_SRCBLEND_SRC_ALPHA 0x00000005
#define GLS_SRCBLEND_ONE_MINUS_SRC_ALPHA 0x00000006
#define GLS_SRCBLEND_DST_ALPHA 0x00000007
#define GLS_SRCBLEND_ONE_MINUS_DST_ALPHA 0x00000008
#define GLS_SRCBLEND_ALPHA_SATURATE 0x00000009
#define GLS_SRCBLEND_BITS 0x0000000f

#define GLS_DSTBLEND_ZERO 0x00000010
#define GLS_DSTBLEND_ONE 0x00000020
#define GLS_DSTBLEND_SRC_COLOR 0x00000030
#define GLS_DSTBLEND_ONE_MINUS_SRC_COLOR 0x00000040
#define GLS_DSTBLEND_SRC_ALPHA 0x00000050
#define GLS_DSTBLEND_ONE_MINUS_SRC_ALPHA 0x00000060
#define GLS_DSTBLEND_DST_ALPHA 0x00000070
#define GLS_DSTBLEND_ONE_MINUS_DST_ALPHA 0x00000080
#define GLS_DSTBLEND_BITS 0x000000f0

#define GLS_DEPTHMASK_TRUE 0x00000100

#define GLS_POLYMODE_LINE 0x00001000

#define GLS_DEPTHTEST_DISABLE 0x00010000
#define GLS_DEPTHFUNC_EQUAL 0x00020000
#define GLS_DEPTHFUNC_GREATER 0x00040000
#define GLS_DEPTHFUNC_BITS 0x00060000

#define GLS_ATEST_GT_0 0x10000000
#define GLS_ATEST_LT_80 0x20000000
#define GLS_ATEST_GE_80 0x40000000
#define GLS_ATEST_BITS 0x70000000

#define GLS_DEFAULT GLS_DEPTHMASK_TRUE

void RE_StretchRaw(int x, int y, int w, int h, int cols, int rows, const byte* data, int client, qboolean dirty);
void RE_UploadCinematic(int w, int h, int cols, int rows, const byte* data, int client, qboolean dirty);

void RE_BeginFrame(stereoFrame_t stereoFrame);
void RE_BeginRegistration(glconfig_t* glconfig);
void RE_LoadWorldMap(const char* mapname);
void RE_SetWorldVisData(const byte* vis);
qhandle_t RE_RegisterModel(const char* name);
qhandle_t RE_RegisterSkin(const char* name);
void RE_Shutdown(qboolean destroyWindow);

qboolean R_GetEntityToken(char* buffer, int size);

model_t* R_AllocModel(void);

void R_Init(void);
qboolean R_EffectActive(const cvar_t* cv);
qboolean R_ScenePassWanted(void);
void R_UpdateSubImage(image_t* image, byte* pic, int x, int y, int width, int height, GLenum picFormat);

void R_SetColorMappings(void);
void R_GammaCorrect(byte* buffer, int bufSize);

void R_ImageList_f(void);
void R_SkinList_f(void);
const void* RB_TakeScreenshotCmd(const void* data);
void R_ScreenShot_f(void);

void R_InitFogTable(void);
float R_FogFactor(float s, float t);
void R_InitImages(void);
void R_DeleteTextures(void);
int R_SumOfUsedImages(void);
void R_InitSkins(void);
skin_t* R_GetSkinByHandle(qhandle_t hSkin);

int R_ComputeLOD(trRefEntity_t* ent);

const void* RB_TakeVideoFrameCmd(const void* data);
const void* RB_AccumulateVideoFrameCmd(const void* data);
qboolean RE_AccumulateVideoFrame(int subFrame, int numSubFrames, float weight);
void RE_CaptureVideoFrame(int width, int height, byte* captureBuffer, byte* encodeBuffer, int format);
void RE_FlushVideoFrames(void);
void R_VideoReadbackShutdown(void);
qboolean RB_VideoYuvConvert(int width, int height);

/*
bt709 limited range RGB -> Y'CbCr in 1/32768 units: the integer arithmetic of
ffmpeg's swscale for bgr24 -> yuv420p (scale=out_color_matrix=bt709:
out_range=tv), checked byte for byte against ffmpeg 9. Y = (KY . rgb >> 15) + 16;
U and V use the floored 2x2 average of each channel: (K . rgb >> 15) + 128.
*/
#define VIDEO_KY_R 5983
#define VIDEO_KY_G 20127
#define VIDEO_KY_B 2032
#define VIDEO_KU_R (-3298)
#define VIDEO_KU_G (-11094)
#define VIDEO_KU_B 14392
#define VIDEO_KV_R 14392
#define VIDEO_KV_G (-13073)
#define VIDEO_KV_B (-1320)
qboolean GLSL_InitVideoYuvShader(void);

shader_t* R_FindShader(const char* name, int lightmapIndex, qboolean mipRawImage);
shader_t* R_FindShaderEx(const char* name, int lightmapIndex, qboolean mipRawImage, int realLightmapIndex);
shader_t* R_GetShaderByHandle(qhandle_t hShader);
shader_t* R_GetShaderByState(int index, long* cycleTime);
shader_t* R_FindShaderByName(const char* name);
void R_InitShaders(void);
void R_ShaderList_f(void);
void R_RemapShader(const char* oldShader, const char* newShader, const char* timeOffset);

void GLimp_InitExtraExtensions(void);

typedef struct stageVars {
    color4ub_t colors[SHADER_MAX_VERTEXES];
    vec2_t texcoords[NUM_TEXTURE_BUNDLES][SHADER_MAX_VERTEXES];
} stageVars_t;

typedef struct shaderCommands_s {
    glIndex_t indexes[SHADER_MAX_INDEXES] QALIGN(16);
    vec4_t xyz[SHADER_MAX_VERTEXES] QALIGN(16);
    int16_t normal[SHADER_MAX_VERTEXES][4] QALIGN(16);
    int16_t tangent[SHADER_MAX_VERTEXES][4] QALIGN(16);
    vec2_t texCoords[SHADER_MAX_VERTEXES] QALIGN(16);
    vec2_t lightCoords[SHADER_MAX_VERTEXES] QALIGN(16);
    uint16_t color[SHADER_MAX_VERTEXES][4] QALIGN(16);
    int16_t lightdir[SHADER_MAX_VERTEXES][4] QALIGN(16);

    void* attribPointers[ATTR_INDEX_COUNT];
    vao_t* vao;
    qboolean useInternalVao;
    qboolean useCacheVao;

    stageVars_t svars QALIGN(16);

    shader_t* shader;
    double shaderTime;
    int fogNum;
    int cubemapIndex;

    int dlightBits;
    int pshadowBits;

    int firstIndex;
    int numIndexes;
    int numVertexes;

    int numPasses;
    void (*currentStageIteratorFunc)(void);
    shaderStage_t** xstages;

    float softSize; /* > 0: the batch is soft sprites of about this half size (tr_softsprites.c) */
} shaderCommands_t;

extern shaderCommands_t tess;

void RB_BeginSurface(shader_t* shader, int fogNum, int cubemapIndex);
void RB_EndSurface(void);
void RB_CheckOverflow(int verts, int indexes);
#define RB_CHECKOVERFLOW(v, i)                                                                          \
    if (tess.numVertexes + (v) >= SHADER_MAX_VERTEXES || tess.numIndexes + (i) >= SHADER_MAX_INDEXES) { \
        RB_CheckOverflow(v, i);                                                                         \
    }

void R_DrawElements(int numIndexes, int firstIndex);
void RB_StageIteratorGeneric(void);
void RB_StageIteratorSky(void);
void RB_StageIteratorVertexLitTexture(void);
void RB_StageIteratorLightmappedMultitexture(void);

void RB_AddQuadStamp(vec3_t origin, vec3_t left, vec3_t up, float color[4]);
void RB_AddQuadStampExt(vec3_t origin, vec3_t left, vec3_t up, float color[4], float s1, float t1, float s2, float t2);
void RB_InstantQuad(vec4_t quadVerts[4]);
void RB_InstantQuad2(vec4_t quadVerts[4], vec2_t texCoords[4]);

void RB_ShowImages(void);

void R_AddBrushModelSurfaces(trRefEntity_t* e);
void R_AddWorldSurfaces(void);
qboolean R_inPVS(const vec3_t p1, const vec3_t p2);

void R_ClearFlares(void);

void RB_AddFlare(void* surface, int fogNum, vec3_t point, vec3_t color, vec3_t normal);
void RB_AddDlightFlares(void);
void RB_RenderFlares(void);

void R_DlightBmodel(bmodel_t* bmodel);
void R_SetupEntityLighting(const trRefdef_t* refdef, trRefEntity_t* ent);
void R_TransformDlights(int count, dlight_t* dl, orientationr_t* or);
int R_LightForPoint(vec3_t point, vec3_t ambientLight, vec3_t directedLight, vec3_t lightDir);
int R_LightDirForPoint(vec3_t point, vec3_t lightDir, vec3_t normal, world_t* world);
int R_CubemapForPoint(vec3_t point);

void RB_ShadowTessEnd(void);
void RB_ShadowFinish(void);
void RB_ProjectionShadowDeform(void);

void R_BuildCloudData(shaderCommands_t* shader);
void R_InitSkyTexCoords(float cloudLayerHeight);
void R_DrawSkyBox(shaderCommands_t* shader);
void RB_DrawSun(float scale, shader_t* shader);
void RB_ClipSkyPolygons(shaderCommands_t* shader);

#define PATCH_STITCHING

void R_SubdividePatchToGrid(srfBspSurface_t* grid, int width, int height, srfVert_t points[MAX_PATCH_SIZE * MAX_PATCH_SIZE]);
void R_GridInsertColumn(srfBspSurface_t* grid, int column, int row, vec3_t point, float loderror);
void R_GridInsertRow(srfBspSurface_t* grid, int row, int column, vec3_t point, float loderror);

int R_MarkFragments(int numPoints, const vec3_t* points, const vec3_t projection, int maxPoints, vec3_t pointBuffer, int maxFragments, markFragment_t* fragmentBuffer);
void R_MarkInit(void);
void R_MarkShutdown(void);

void R_VaoPackTangent(int16_t* out, vec4_t v);
void R_VaoPackNormal(int16_t* out, vec3_t v);
void R_VaoPackColor(uint16_t* out, vec4_t c);
void R_VaoUnpackTangent(vec4_t v, int16_t* pack);
void R_VaoUnpackNormal(vec3_t v, int16_t* pack);

vao_t* R_CreateVao(const char* name, byte* vertexes, int vertexesSize, byte* indexes, int indexesSize, vaoUsage_t usage);
vao_t* R_CreateVao2(const char* name, int numVertexes, srfVert_t* verts, int numIndexes, glIndex_t* inIndexes);

void R_BindVao(vao_t* vao);
void R_BindNullVao(void);

void Vao_SetVertexPointers(vao_t* vao);

void R_InitVaos(void);
void R_ShutdownVaos(void);
void R_VaoList_f(void);

void RB_UpdateTessVao(unsigned int attribBits);

void VaoCache_Commit(void);
void VaoCache_DrawElements(int numIndexes, int firstIndex);
void VaoCache_Init(void);
void VaoCache_BindVao(void);
void VaoCache_CheckAdd(qboolean* endSurface, qboolean* recycleVertexBuffer, qboolean* recycleIndexBuffer, int numVerts, int numIndexes);
void VaoCache_RecycleVertexBuffer(void);
void VaoCache_RecycleIndexBuffer(void);
void VaoCache_InitQueue(void);
void VaoCache_AddSurface(srfVert_t* verts, int numVerts, glIndex_t* indexes, int numIndexes);

void GLSL_InitGPUShaders(void);
void GLSL_ShutdownGPUShaders(void);
void GLSL_VertexAttribPointers(uint32_t attribBits);
void GLSL_BindProgram(shaderProgram_t* program);

void GLSL_SetUniformInt(shaderProgram_t* program, int uniformNum, GLint value);
void GLSL_SetUniformFloat(shaderProgram_t* program, int uniformNum, GLfloat value);
void GLSL_SetUniformFloat5(shaderProgram_t* program, int uniformNum, const vec5_t v);
void GLSL_SetUniformVec2(shaderProgram_t* program, int uniformNum, const vec2_t v);
void GLSL_SetUniformVec3(shaderProgram_t* program, int uniformNum, const vec3_t v);
void GLSL_SetUniformVec4(shaderProgram_t* program, int uniformNum, const vec4_t v);
void GLSL_SetUniformMat4(shaderProgram_t* program, int uniformNum, const mat4_t matrix);
void GLSL_SetUniformMat4BoneMatrix(shaderProgram_t* program, int uniformNum,  mat4_t* matrix, int numMatricies);

shaderProgram_t* GLSL_GetGenericShaderProgram(int stage);

void R_InitNextFrame(void);

void RE_ClearScene(void);
void RE_AddRefEntityToScene(const refEntity_t* ent);
void RE_AddPolyToScene(qhandle_t hShader, int numVerts, const polyVert_t* verts, int num);
void RE_AddLightToScene(const vec3_t org, float intensity, float r, float g, float b);
void RE_AddAdditiveLightToScene(const vec3_t org, float intensity, float r, float g, float b);
void RE_BeginScene(const refdef_t* fd);
void RE_RenderScene(const refdef_t* fd);
void RE_EndScene(void);

#define MC_BITS_X (16)
#define MC_BITS_Y (16)
#define MC_BITS_Z (16)
#define MC_BITS_VECT (16)

#define MC_SCALE_X (1.0f / 64)
#define MC_SCALE_Y (1.0f / 64)
#define MC_SCALE_Z (1.0f / 64)

void MC_UnCompress(float mat[3][4], const unsigned char* comp);

void R_MDRAddAnimSurfaces(trRefEntity_t* ent);
void RB_MDRSurfaceAnim(mdrSurface_t* surface);
qboolean R_LoadIQM(model_t* mod, void* buffer, int filesize, const char* name);
void R_AddIQMSurfaces(trRefEntity_t* ent);
void RB_IQMSurfaceAnim(surfaceType_t* surface);
void RB_IQMSurfaceAnimVao(srfVaoIQModel_t* surface);
int R_IQMLerpTag(orientation_t* tag, iqmData_t* data, int startFrame, int endFrame, float frac, const char* tagName);

void R_TransformModelToClip(const vec3_t src, const float* modelMatrix, const float* projectionMatrix, vec4_t eye, vec4_t dst);
void R_TransformClipToWindow(const vec4_t clip, const viewParms_t* view, vec4_t normalized, vec4_t window);

void RB_DeformTessGeometry(void);

void RB_CalcFogTexCoords(float* dstTexCoords);

void RB_CalcScaleTexMatrix(const float scale[2], float* matrix);
void RB_CalcScrollTexMatrix(const float scrollSpeed[2], float* matrix);
void RB_CalcRotateTexMatrix(float degsPerSecond, float* matrix);
void RB_CalcTurbulentFactors(const waveForm_t* wf, float* amplitude, float* now);
void RB_CalcTransformTexMatrix(const texModInfo_t* tmi, float* matrix);
void RB_CalcStretchTexMatrix(const waveForm_t* wf, float* matrix);

void RB_CalcModulateColorsByFog(unsigned char* dstColors);
float RB_CalcWaveAlphaSingle(const waveForm_t* wf);
float RB_CalcWaveColorSingle(const waveForm_t* wf);

void RB_ExecuteRenderCommands(const void* data);

#define MAX_RENDER_COMMANDS 0x100000

typedef struct {
    byte cmds[MAX_RENDER_COMMANDS];
    int used;
} renderCommandList_t;

typedef struct {
    int commandId;
    float color[4];
} setColorCommand_t;

typedef struct {
    int commandId;
    int buffer;
} drawBufferCommand_t;

typedef struct {
    int commandId;
    image_t* image;
    int width;
    int height;
    void* data;
} subImageCommand_t;

typedef struct {
    int commandId;
    qboolean present;   // qfalse: a frame that only simulated (RDF_SIMULATE) and drew nothing
} swapBuffersCommand_t;

typedef struct {
    int commandId;
    int buffer;
} endFrameCommand_t;

typedef struct {
    int commandId;
    shader_t* shader;
    float x, y;
    float w, h;
    float s1, t1;
    float s2, t2;
} stretchPicCommand_t;

typedef struct {
    int commandId;
    trRefdef_t refdef;
    viewParms_t viewParms;
    drawSurf_t* drawSurfs;
    int numDrawSurfs;
} drawSurfsCommand_t;

typedef struct {
    int commandId;
    int x;
    int y;
    int width;
    int height;
    char* fileName;
    qboolean jpeg;
    qboolean png;
} screenshotCommand_t;

typedef struct {
    int commandId;
    int width;
    int height;
    byte* captureBuffer;
    byte* encodeBuffer;
    qboolean motionJpeg;
    int format;     /* VIDEOFRAME_BGR or VIDEOFRAME_I420 */
    qboolean async; /* through the pixel buffer ring: handed over a few frames later */
} videoFrameCommand_t;

typedef struct {
    int commandId;
    int subFrame;
    int numSubFrames;
    float weight;
} videoAccumCommand_t;

typedef struct {
    int commandId;

    GLboolean rgba[4];
} colorMaskCommand_t;

typedef struct {
    int commandId;
} clearDepthCommand_t;

typedef struct {
    int commandId;
    int map;
    int cubeSide;
} capShadowmapCommand_t;

typedef struct {
    int commandId;
    trRefdef_t refdef;
    viewParms_t viewParms;
} postProcessCommand_t;

typedef struct {
    int commandId;
} exportCubemapsCommand_t;

typedef struct {
    int commandId;
} smokeSimulateCommand_t;

typedef enum {
    RC_END_OF_LIST,
    RC_SET_COLOR,
    RC_STRETCH_PIC,
    RC_DRAW_SURFS,
    RC_DRAW_BUFFER,
    RC_SWAP_BUFFERS,
    RC_SCREENSHOT,
    RC_VIDEOFRAME,
    RC_COLORMASK,
    RC_CLEARDEPTH,
    RC_CAPSHADOWMAP,
    RC_POSTPROCESS,
    RC_SMOKE_SIMULATE,
    RC_EXPORT_CUBEMAPS,
    RC_BLOOM_SCENE,
    RC_BLOOM,
    RC_VIDEOACCUM
} renderCommand_t;

typedef struct {
    int commandId;
} bloomCommand_t;

extern cvar_t* r_bloomActive;
extern cvar_t* r_bloomBlurFalloff;
extern cvar_t* r_bloomBlurRadius;
extern cvar_t* r_bloomBlurScale;
extern cvar_t* r_bloomBrightThreshold;
extern cvar_t* r_bloomIntensity;
extern cvar_t* r_bloomPasses;
extern cvar_t* r_bloomSaturation;
extern cvar_t* r_bloomSceneIntensity;
extern cvar_t* r_bloomSceneSaturation;
extern cvar_t* r_colorCorrectActive;
extern cvar_t* r_contrast;
extern cvar_t* web_browserActive;
extern cvar_t* r_enableBloom;
extern cvar_t* r_enableColorCorrect;
extern cvar_t* r_enablePostProcess;
extern cvar_t* r_floatingPointFBOs;
extern cvar_t* r_postProcessActive;

void R_QLPostRegister(void);
void R_QLPostInit(void);
void R_QLPostCreateImages(int width, int height, int format);
void R_QLPostCreateFBOs(void);
void RE_BeginBloomScene(void);
void RE_ApplyBloom(void);
const void* RB_BloomScene(const void* data);
const void* RB_Bloom(const void* data);
qboolean RB_ColorCorrect(FBO_t* dst);
FBO_t* RB_BindCaptureFbo(qboolean* bound);
qboolean R_CaptureGammaCorrect(void);

/* distance haze */
void R_DepthHazeInit(void);

/* missile smoke (tr_smoke.c) */
void R_SmokeInit(void);
void R_SmokeShutdown(void);
int R_SmokeMode(void);
void R_SmokeAddEvent(const refEntity_t* ent);
void R_SmokeBeginScene(const trRefdef_t* refdef);
void RB_Smoke(FBO_t* fbo, ivec4_t box);
int RB_SmokeOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_SmokeMidScene(void);
void R_AddSmokeSimulateCmd(void);
const void* RB_SmokeSimulate(const void* data);
qboolean R_SmokeLightGrid(GLuint tex[3], vec3_t scale, vec3_t offset);

// tr_fluid.c
void R_FluidInit(void);
void R_FluidShutdown(void);
void R_FluidAddEntity(const refEntity_t* ent);
void R_FluidBeginScene(const trRefdef_t* refdef);
int RB_FluidOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_FluidMidScene(void);
void RB_DepthHaze(FBO_t* dstFbo, ivec4_t dstBox);

/* film look */
void R_FilmInit(void);
qboolean RB_Film(FBO_t* fbo, ivec4_t box, FBO_t* dst, ivec4_t dstBox);
void R_FilmLutReset(void);
void R_FilmUpdateLut(void);

/* depth of field */
void R_DofInit(void);
void RB_Dof(FBO_t* fbo, ivec4_t box);

/* water refraction */
void R_WaterRefractionInit(void);

/* water caustics (tr_caustics.c) */
extern cvar_t* r_caustics;
extern cvar_t* r_causticsDebug;
void R_CausticsInit(void);
image_t* R_CreateCausticsImage(void);
void R_CausticsWorld(world_t* w, const byte* fileBase, const dheader_t* header);
int RB_CausticsSplit(const drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_CausticsPass(drawSurf_t* drawSurfs, int numOpaque);
shaderProgram_t* RB_CausticsProgram(void);
void RB_CausticsBatch(shaderProgram_t* sp, const shaderCommands_t* input, qboolean world);
const char* R_CausticsStatus(void);
qboolean R_ImageMeanColor(const image_t* image, vec3_t out);
void RB_RenderDrawSurfList(drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_WaterMask(drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_WaterRefraction(FBO_t* fbo, ivec4_t box);

/* shock waves */
extern cvar_t* r_shockwave;
void R_ShockwaveInit(void);
void R_ShockwaveShutdown(void);
void R_AddShockwave(const refEntity_t* ent);
void R_TakeShockwaves(trRefdef_t* refdef);
void R_ClearShockwaves(void);
void RB_Shockwaves(FBO_t* fbo, ivec4_t box);

/* energy beams, the newer lightning gun styles (tr_beamfx.c) */
extern cvar_t* r_beamFx;
void R_BeamFxInit(void);
void R_BeamFxShutdown(void);
void R_AddBeamFx(const refEntity_t* ent);
void R_TakeBeamFx(trRefdef_t* refdef);
void R_ClearBeamFx(void);
void R_BeamFxNextFrame(void);
void RB_BeamFx(void);
extern cvar_t* r_plasma;
void R_PlasmaInit(void);
void R_PlasmaFrameStats(void);
void R_PlasmaSetCaps(void);
void R_PlasmaShutdown(void);
void R_AddPlasmaBolt(const refEntity_t* ent);
void R_TakePlasmaBolts(trRefdef_t* refdef);
void R_ClearPlasmaBolts(void);
void RB_PlasmaBolts(FBO_t* fbo, ivec4_t box);

/* heat haze and smoke over lava (tr_heathaze.c) */
extern cvar_t* r_heatHaze;
void R_HeatHazeInit(void);
void R_HeatHazeShutdown(void);
void R_AddHeatVolume(const refEntity_t* ent);
void R_TakeHeatVolumes(trRefdef_t* refdef);
void R_ClearHeatVolumes(void);
void RB_LavaSmoke(FBO_t* fbo, ivec4_t box);
void RB_HeatHaze(FBO_t* fbo, ivec4_t box);

/* sun shafts (tr_sunshafts.c) */
void R_SunShaftsInit(void);
void R_SunShaftsShutdown(void);
void RB_SunShafts(FBO_t* fbo, ivec4_t box);

/* glow of the dynamic lights in the air (tr_dlightvol.c) */
extern cvar_t* r_dlightVolumetric;
extern cvar_t* r_dlightVolumetricStrength;
extern cvar_t* r_dlightVolumetricMax;
void R_DlightVolumetricInit(void);
void R_DlightVolumetricShutdown(void);
void RB_DlightVolumetric(FBO_t* fbo, ivec4_t box);
const char* R_DlightVolumetricFailure(void);

/* lens flares and lens dirt (tr_lensflare.c) */
extern cvar_t* r_lensFlare;
extern cvar_t* r_lensFlareStrength;
extern cvar_t* r_lensDirt;
void R_LensFlareInit(void);
void R_LensFlareShutdown(void);
qboolean R_LensFlareWanted(void);
const char* R_LensFlareFailure(void);
void RB_LensFlare(FBO_t* fbo, ivec4_t box);

/* edge chips: broken convex brush edges made at map load (tr_edgechip.c) */
extern cvar_t* r_edgeChip;
extern cvar_t* r_edgeChipDistance;
extern cvar_t* r_edgeChipDepth;
extern cvar_t* r_edgeChipProfile;
void R_EdgeChipInit(void);
void RB_EdgeChipProfileBegin(void);
void RB_EdgeChipProfileEnd(void);
void RB_EdgeChipReset(void);
qboolean RB_EdgeChipPending(void);
int RB_EdgeChipPendingIndexes(void);
int RB_EdgeChipPendingVerts(void);
void RB_SurfaceEdgeChip(srfEdgeChip_t* surf);
void RB_EdgeChipDraw(void);
void R_EdgeChipWorld(world_t* w, const byte* fileBase, int fileLen, const dheader_t* header);
qboolean R_EdgeChipNear(const msurface_t* surf);
void R_EdgeChipDrawn(msurface_t* surf);
void R_EdgeChipBeginView(void);
void R_EdgeChipEndView(void);
extern cvar_t* r_edgeChipDebug;
qboolean R_EdgeChipSweepView(const refdef_t* fd, refdef_t* out, qboolean* worldOnly);
void RB_EdgeChipCapture(void);

/* soft sprites (tr_softsprites.c) */
#define SOFT_TMU 12 /* the opaque depth soft sprites read, bound again before each soft draw */
extern cvar_t* r_softSprites;
extern cvar_t* r_softSpritesScale;
extern cvar_t* r_softSpritesStats;
void R_SoftSpritesInit(void);
void R_SoftSpritesShutdown(void);
void R_SoftSpritesPolys(void);
int RB_SoftSpritesOpaqueSurfs(const drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_SoftSpritesMidScene(const drawSurf_t* blended, int numBlended);
void RB_SoftSpritesEndView(void);
float RB_SoftSpriteSize(const drawSurf_t* drawSurf, int entityNum, const shader_t* shader);
void RB_SetSoftParams(shaderProgram_t* sp, const shaderStage_t* pStage);

/* wet surfaces, FX-42 (tr_fluid.c) */
#define WET_TMU 10 /* the main pass and the ssr material pass read the wetness mask here (13 is the dlight shadow atlas, a sampler2DShadow in lightall) */
extern cvar_t* r_wetness;
extern cvar_t* r_wetnessStrength;
extern cvar_t* r_wetnessDebug;
qboolean R_WetnessWanted(void);
qboolean R_WetnessActive(void);
void RB_WetnessBind(int unit);
void RB_WetnessPass(FBO_t* viewFbo);
void RB_WetnessEndView(void);

/* shadows of the dynamic lights (tr_dlightshadow.c) */
#define DSHADOW_TMU 13 /* the light pass reads the shadow atlas here */
#define DSHADOW_MAX_LIGHTS 8 /* rows of the atlas */
extern cvar_t* r_dlightShadows;
extern cvar_t* r_dlightShadowsMax;
extern cvar_t* r_dlightShadowsSize;
extern cvar_t* r_dlightShadowsPCF;
extern cvar_t* r_dlightShadowsBias;
extern cvar_t* r_dlightShadowsSlopeBias;
extern cvar_t* r_dlightShadowsNormalBias;
extern cvar_t* r_dlightShadowsCasterGap;
extern cvar_t* r_dlightShadowsNear;
extern cvar_t* r_dlightShadowsLift;
extern cvar_t* r_dlightShadowsProfile;
extern cvar_t* r_dlightShadowsCache;
void R_DlightShadowsRegister(void);
qboolean R_DlightShadowsWanted(void);
void R_DlightShadowsCreateImages(void);
void R_DlightShadowsCreateFbo(void);
void R_RenderDlightShadowMaps(const refdef_t* fd);
qboolean R_DlightShadowSkipEntity(const trRefEntity_t* ent);
void RB_DlightShadowUniforms(shaderProgram_t* sp, const dlight_t* dl);
const char* GLSL_DlightShadowDefines(const char* extradefines, qboolean wanted);
void RB_DlightShadowViewBegin(void);
void RB_DlightShadowViewEnd(void);
void RB_DlightShadowDebug(FBO_t* dstFbo);
extern cvar_t* r_dlightShadowsDebug;
extern const char* fallbackShader_dshadow_common;

/* ambient occlusion (tr_ao.c) */
#define AO_TMU 7 /* the main pass reads the occlusion here; bound again before each draw */
void R_AoInit(void);
void R_AoShutdown(void);
void R_AoStartup(void);
qboolean R_AoActive(void);
void RB_AoBindResult(void);
void RB_AoEndView(void);
void RB_AoPass(FBO_t* viewFbo);
void RB_AoDebug(FBO_t* fbo);

/* screen space contact shadows (tr_contactshadow.c) */
#define CS_TMU 11 /* the main pass reads the visibility here; bound again before each draw (13 is DSHADOW_TMU, a sampler2DShadow in lightall; 10 is FX-42's WET_TMU) */
extern cvar_t* r_contactShadows;
extern cvar_t* r_contactShadowStrength;
void R_ContactShadowInit(void);
void R_ContactShadowShutdown(void);
void R_ContactShadowStartup(void);
qboolean R_ContactShadowActive(void);
qboolean R_ContactShadowSunLit(void);
const char* R_ContactShadowFailure(void);
void R_ContactShadowLight(vec3_t dir, float* weight, qboolean* sun);
void RB_ContactShadowBindResult(void);
void RB_ContactShadowEndView(void);
void RB_ContactShadowPass(FBO_t* viewFbo);
qboolean RB_ContactShadowSplitPrepass(FBO_t* viewFbo);
void RB_ContactShadowCaptureWorldDepth(FBO_t* viewFbo);
void RB_ContactShadowDebug(FBO_t* fbo);

/* screen space indirect light (tr_ssgi.c) */
#define SSGI_TMU 15 /* the main pass reads the indirect light here; bound again before each draw */
extern cvar_t* r_ssgi;
extern cvar_t* r_ssgiStrength;
extern cvar_t* r_ssgiRadius;
extern cvar_t* r_ssgiQuality;
void R_SsgiInit(void);
void R_SsgiShutdown(void);
void R_SsgiStartup(void);
qboolean R_SsgiSupported(void);
const char* R_SsgiFailure(void);
void RB_SsgiPost(FBO_t* fbo, ivec4_t box);
void RB_SsgiSetParams(shaderProgram_t* sp, const shaderCommands_t* input, const shaderStage_t* pStage);

/* temporal anti-aliasing (tr_taa.c) */
extern cvar_t* r_taa;
extern cvar_t* r_taaSharpen;
extern cvar_t* r_taaFeedback;
extern cvar_t* r_taaDebug;
void R_TaaInit(void);
void R_TaaShutdown(void);
const char* R_TaaFailure(void);
qboolean R_TaaBeginScene(const refdef_t* fd);
void R_TaaJitterView(viewParms_t* parms);
void R_TaaEndView(viewParms_t* parms);
GLuint R_TaaMotionTexture(void);
void RB_TaaMotionStage(const shaderCommands_t* input);
void RB_TaaMotion(drawSurf_t* drawSurfs, int numDrawSurfs);
void RB_Taa(FBO_t* fbo, ivec4_t box);
void RB_TaaEndFrame(void);

/* screen space reflections (tr_ssr.c) */
void R_SsrInit(void);
void R_SsrShutdown(void);
qboolean R_SsrSupported(void);
qboolean R_SsrBindOutputs(GLuint program);
qboolean R_SsrStageLit(const shaderStage_t* stage);
qboolean R_SsrMaterialParams(const shader_t* shader, const shaderStage_t* stage, qboolean world, qboolean lit, vec4_t out);
shaderProgram_t* RB_SsrMaterialProgram(void);
void RB_SsrMaterialPass(drawSurf_t* drawSurfs, int numDrawSurfs, FBO_t* viewFbo);
void RB_Ssr(FBO_t* fbo, ivec4_t box);

/* r_effectsStatus (tr_effects.c): what each scene effect is doing and why not; the modules
   answer why theirs cannot run, NULL when it can */
void R_EffectsStatus_f(void);
const char* R_AoFailure(void);
const char* R_SsrFailure(void);
const char* R_SmokeFailure(void);
const char* R_SunShaftsFailure(void);
const char* R_LavaFailure(void);
const char* R_FluidFailure(void);
const char* R_FilmLutInUse(void);
int R_EdgeChipSurfaces(void);

/* lava and slime surfaces (tr_lava.c) */
void R_LavaInit(void);
void R_LavaShutdown(void);
int R_LavaMode(void);
qboolean RB_LavaSurface(shaderCommands_t* input, void (*original)(shaderCommands_t*));

#define MAX_POLYS 8192
#define MAX_POLYVERTS 32768

typedef struct {
    drawSurf_t drawSurfs[MAX_DRAWSURFS];
    dlight_t dlights[MAX_DLIGHTS];
    trRefEntity_t entities[MAX_REFENTITIES];
    srfPoly_t* polys;
    polyVert_t* polyVerts;
    pshadow_t pshadows[MAX_CALC_PSHADOWS];
    renderCommandList_t commands;
} backEndData_t;

extern int max_polys;
extern int max_polyverts;

extern backEndData_t* backEndData;

void* R_GetCommandBuffer(int bytes);
void RB_ExecuteRenderCommands(const void* data);

void R_IssuePendingRenderCommands(void);

void R_AddDrawSurfCmd(drawSurf_t* drawSurfs, int numDrawSurfs);
void R_AddCapShadowmapCmd(int dlight, int cubeSide);
void R_AddPostProcessCmd(void);

void RE_SetColor(const float* rgba);
void RE_StretchPic(float x, float y, float w, float h, float s1, float t1, float s2, float t2, qhandle_t hShader);
void RE_BeginFrame(stereoFrame_t stereoFrame);
void RE_EndFrame(int* frontEndMsec, int* backEndMsec);
void RE_SaveJPG(char* filename, int quality, int image_width, int image_height, unsigned char* image_buffer, int padding);
size_t RE_SaveJPGToBuffer(byte* buffer, size_t bufSize, int quality, int image_width, int image_height, byte* image_buffer, int padding);
void RE_TakeVideoFrame(int width, int height, byte* captureBuffer, byte* encodeBuffer, qboolean motionJpeg);

void RE_Get_Advertisements(int* num, float* verts, char shaders[][MAX_QPATH]);

void R_ConvertTextureFormat(const byte* in, int width, int height, GLenum format, GLenum type, byte* out);

#endif
