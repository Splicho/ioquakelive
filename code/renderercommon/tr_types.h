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
#ifndef __TR_TYPES_H
#define __TR_TYPES_H

#define MAX_DLIGHTS 32

#define REFENTITYNUM_BITS 14
#define REFENTITYNUM_MASK ((1 << REFENTITYNUM_BITS) - 1)
#define MAX_REFENTITIES ((1 << REFENTITYNUM_BITS) - 1)
#define REFENTITYNUM_WORLD ((1 << REFENTITYNUM_BITS) - 1)

#define RF_MINLIGHT 0x0001
#define RF_THIRD_PERSON 0x0002
#define RF_FIRST_PERSON 0x0004
#define RF_DEPTHHACK 0x0008

#define RF_CROSSHAIR 0x0010
// The viewer cannot see this model (cgame's line-of-sight test, FX-54): it is
// still drawn, but casts no shadow of any kind (player shadows, sun and light
// shadow maps, stencil shadows, contact occlusion), so a hidden player cannot
// show through walls and floors.
#define RF_OCCLUDED 0x0020

#define RF_NOSHADOW 0x0040

#define RF_LIGHTING_ORIGIN 0x0080

#define RF_SHADOW_PLANE 0x0100
#define RF_WRAP_FRAMES 0x0200

#define RDF_NOWORLDMODEL 0x0001
#define RDF_HYPERSPACE 0x0004
// A world scene that only runs what simulates over time (the missile smoke
// volume) and draws nothing: the smoke prewarm of a demo seek.  A frame whose
// only scene is one of these, with no 2D drawn either, is not presented.
// Renderers that do not know it draw the scene as usual.
#define RDF_SIMULATE 0x0040

typedef struct {
    vec3_t xyz;
    float st[2];
    byte modulate[4];
} polyVert_t;

/*
Options a cgame may or into the numPoints of CM_MarkFragments, only when the
renderer sets bit 0 of the read only cvar r_markCaps (renderergl2 does; other
renderers never see them).

  MARKF_OPAQUE  no fragments on blended surfaces (glass, water, energy) nor on
                decals and sky; alpha tested surfaces (grates, fences) keep
                only the parts over their opaque texels.
  MARKF_PROBE   write nothing and return what stops a drop under the quad:
                one of MARKPROBE_*.
*/
#define MARKF_POINTS 0x0000ffff
#define MARKF_OPAQUE 0x00010000
#define MARKF_PROBE 0x00020000

#define MARKPROBE_NONE 0     // no drawn surface (nodraw, sky, nothing)
#define MARKPROBE_HOLE 1     // only the transparent texels of alpha tested surfaces
#define MARKPROBE_OPAQUE 2   // an opaque surface or opaque texels
#define MARKPROBE_BLENDED 3  // a blended surface

typedef struct poly_s {
    qhandle_t hShader;
    int numVerts;
    polyVert_t* verts;
} poly_t;

typedef enum {
    RT_MODEL,
    RT_POLY,
    RT_SPRITE,
    RT_BEAM,
    RT_RAIL_CORE,
    RT_RAIL_RINGS,
    RT_LIGHTNING,
    RT_PORTALSURFACE,

    RT_SPRITE_FIXED,
    RT_SPARK,
    RT_BEAM_Q3MME,
    RT_RAIL_RINGS_Q3MME,

    // Missile smoke event for cg_smoke 1 and 2, consumed by renderergl2 (only
    // sent when r_smokeCaps says the renderer takes it).  origin: puff
    // position, oldorigin: missile velocity, radius: trail radius, frame:
    // game time of the puff in ms, oldframe: lifetime in ms, skinNum: trail
    // id (entity number), hModel: 1 rocket, 2 grenade.
    // With cg_smoke 2 it also tells the volume what moves through it
    // (frame: game time, skinNum: id): hModel 3 a player (origin,
    // oldorigin: velocity, axis[0]/axis[1]: box), 4 a missile (origin,
    // oldorigin: velocity, radius, oldframe: weapon), 5 an explosion
    // (origin, radius, oldframe: weapon), 6 a rail shot (origin to
    // oldorigin, radius).
    RT_SMOKE,

    // Not drawn: tells renderers with a screen space distortion pass that a
    // shock wave is at origin.  radius is the ring radius now, width its
    // thickness, both in world units; shaderTexCoord[0] is the strength,
    // 0 to 1, already faded; frame is 0 for a ring, 1 for a heat shimmer.
    // Frame 2 is a box of hot air over lava instead: origin its mins (z the
    // lava surface), oldorigin its maxs (z as high as the heat reaches),
    // shaderTexCoord[0] the shimmer strength and [1] the smoke density,
    // shaderRGBA the lava's light on the smoke, radius the soft edge.
    // Frames 3 and 4 run along a rail shot, origin to oldorigin (cg_railStyle
    // 3 and 6): 3 is a cone of shocked air whose tip sweeps along the line
    // (radius the widest the cone gets now, width its shell, shaderTexCoord[1]
    // where the tip is, 0 to 1 and past), 4 a thin tear in the view (radius
    // its half width, width how far the world beside it is pushed aside,
    // shaderTexCoord[1] how much of its length is still open, shaderRGBA the
    // colour of its edges).
    // Renderers without that pass ignore it.
    RT_SHOCKWAVE,

    // Liquid gore for the screen space fluid pass of renderergl2 (only sent
    // when r_fluidCaps is set; other renderers never see it).  frame is the
    // kind, FLUID_*.  Drops and lumps: origin, radius, oldorigin: velocity
    // (stretches it), axis[0]: squash direction scaled by how flat it is
    // (0..0.9), shaderRGBA[0]: darkness, [1]: wobble, [3]: amount,
    // skinNum: noise seed, shaderTime: age in seconds.  Mist: origin,
    // radius, shaderRGBA rgb: light, [3]: density, skinNum: seed,
    // oldframe: 1 under water (dye).  Wet film: a deferred decal over what
    // is already on the opaque scene, origin: centre, axis[0]: surface
    // normal, axis[1]/axis[2]: half extents along the surface, customShader:
    // the stain whose first stage alpha is its shape, shaderTexCoord: uv
    // scale and oldorigin xy: uv offset (uv = offset + scale * [-1..1]),
    // shaderRGBA[3]: wetness, [0]: thickness (0..2), [1]: dryness, width:
    // runs down a wall 1 + how far they have drained from the top (0..1),
    // wall splats -(1 + the same), else 0.  The renderer keeps the wet films
    // from frame to frame (r_fluidCaps & 2): skinNum is the film's slot
    // (0..2047) and only what changed is sent, thickness 0 frees the slot.
    // FLUID_WET_SCENE (radius 1): draw the kept films in this scene;
    // oldframe 1: forget them all first.  FX-42: a wet film's shaderRGBA[2]
    // is how wet it leaves the surface under it (r_wetness, 0..1, the gloss
    // level times how far it has dried).  FLUID_WATER_WET: a short-lived wet
    // patch left by a water splash, for this scene only: origin, axis[0]
    // the surface normal, radius, shaderRGBA[3] how wet, skinNum a seed.
    RT_FLUID,

    // An energy beam segment for the beam pass of renderergl2 (only sent
    // when r_beamFxCaps is set; other renderers never see it).  Drawn
    // additively, in HDR, with depth test, by a shader that works out the
    // eye ray's distance to the segment per pixel.  origin to oldorigin:
    // the segment (the same point: a glowing dot), radius: its radius in
    // world units, frame: the look, BEAMFX_*, axis[0]: colour (may go
    // over 1), axis[1]: look parameters, axis[2]: x intensity, y distance
    // along the beam where the segment starts (noise continuity), z flags
    // BEAMFXF_*, shaderTime: game time in seconds, skinNum: seed.
    RT_BEAMFX,
    // A plasma bolt for the screen space plasma pass of renderergl2 (FX-47;
    // only sent when r_plasmaCaps is 1, other renderers never see it).
    // origin: centre, radius: size, oldorigin: direction of flight scaled by
    // how much the bolt stretches (0..1), axis[0]: the surface normal at an
    // impact, frame: style (0 goo, 1 star, 2 jelly, 3 mercury, 4 void),
    // oldframe: 1 for an impact (shaderTime is then the time since it),
    // shaderTime: age in seconds (game time), skinNum: seed (0..1023),
    // shaderRGBA: tint, shaderTexCoord[0]: lens strength (0..2, faded),
    // shaderTexCoord[1]: wobble (0..1.5).
    RT_PLASMA,

    RT_MAX_REF_ENTITY_TYPE
} refEntityType_t;

// RT_FLUID kinds (frame)
#define FLUID_DROP 0
#define FLUID_LUMP 1
#define FLUID_MIST 2
#define FLUID_WET 3
#define FLUID_WET_SCENE 4
#define FLUID_WATER_WET 5  // FX-42

// RT_BEAMFX looks (frame)
#define BEAMFX_LINE 0    // a soft line, no end caps (arcs, sparks, rings): axis[1] x 1 keeps white out of its middle
#define BEAMFX_CORE 1    // a white hot core with a coloured halo, capped: axis[1] x 1 tints the core
#define BEAMFX_PLASMA 2  // a ray marched liquid plasma tube: axis[1] x flow speed, y wobble
#define BEAMFX_ION 3     // a hard core with packets: axis[1] x speed, y spacing, z packet length
#define BEAMFX_SCATTER 4 // light scattered by the air around the beam, a wide soft 1/distance glow

// RT_BEAMFX flags (axis[2][2])
#define BEAMFXF_OWN 1    // the viewer's own beam: dimmed around the crosshair
#define BEAMFXF_TAPER 2  // fades towards both ends
#define BEAMFXF_CHEAP 4  // fewer ray march steps

typedef struct {
    refEntityType_t reType;
    int renderfx;

    qhandle_t hModel;

    vec3_t lightingOrigin;
    float shadowPlane;

    vec3_t axis[3];
    qboolean nonNormalizedAxes;
    float origin[3];
    int frame;

    float oldorigin[3];
    int oldframe;
    float backlerp;

    int skinNum;
    qhandle_t customSkin;
    qhandle_t customShader;

    byte shaderRGBA[4];
    float shaderTexCoord[2];
    float shaderTime;

    float radius;
    float rotation;
    float width;
} refEntity_t;

#define MAX_RENDER_STRINGS 8
#define MAX_RENDER_STRING_LENGTH 32

typedef struct {
    int x, y, width, height;
    float fov_x, fov_y;
    vec3_t vieworg;
    vec3_t viewaxis[3];

    int time;

    int rdflags;

    byte areamask[MAX_MAP_AREA_BYTES];

    char text[MAX_RENDER_STRINGS][MAX_RENDER_STRING_LENGTH];
} refdef_t;

typedef enum {
    STEREO_CENTER,
    STEREO_LEFT,
    STEREO_RIGHT
} stereoFrame_t;

typedef enum {
    TC_NONE,
    TC_S3TC,
    TC_S3TC_ARB
} textureCompression_t;

typedef enum {
    GLDRV_ICD,
    GLDRV_STANDALONE,
    GLDRV_VOODOO
} glDriverType_t;

typedef enum {
    GLHW_GENERIC,
    GLHW_3DFX_2D3D,
    GLHW_RIVA128,
    GLHW_RAGEPRO,
    GLHW_PERMEDIA2
} glHardwareType_t;

typedef struct {
    char renderer_string[MAX_STRING_CHARS];
    char vendor_string[MAX_STRING_CHARS];
    char version_string[MAX_STRING_CHARS];
    char extensions_string[BIG_INFO_STRING];

    int maxTextureSize;
    int numTextureUnits;

    int colorBits, depthBits, stencilBits;

    glDriverType_t driverType;
    glHardwareType_t hardwareType;

    qboolean deviceSupportsGamma;
    textureCompression_t textureCompression;
    qboolean textureEnvAddAvailable;

    int vidWidth, vidHeight;
    float windowAspect;

    int displayFrequency;

    qboolean isFullscreen;
    qboolean stereoEnabled;
    qboolean smpActive;
} glconfig_t;

#endif
