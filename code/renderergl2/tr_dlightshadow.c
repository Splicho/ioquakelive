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
Shadows of the dynamic lights (r_dlightShadows, FX-34).

The strongest few dynamic lights of a scene (explosions, rockets, plasma,
rail beams, muzzle flashes: whatever cg_lightFx sends) get a cube shadow
map, and the light pass of the world (ForwardDlight with r_dlightMode 1,
the projected light with r_dlightMode 0) looks it up, so a rocket blast
next to a pillar leaves the far side of the pillar dark and a player
standing in it throws a shadow on the floor.  The design follows FnQL's
dynamic light shadow maps (an atlas, a small cap on the lights, per face
resolution, PCF, receiver, slope and normal biases); the code is new.

The atlas.  One depth texture, six faces in a row per light and one row per
light: 6 x 8 tiles of r_dlightShadowsSize texels.  Each face is an ordinary
depth-only view (VPF_DEPTHSHADOW, like a sun cascade) drawn with a frustum
a little wider than 90 degrees, so a guard band of DSHADOW_GUARD texels
around the face holds real depth: the filter taps near the edge of a face
never read the neighbouring tile.  The faces draw back faces, as the sun's
cascades do, which keeps lit faces of closed geometry clear of acne.

Which lights.  Each scene ranks its lights by brightness times radius,
weighed by how close they are to the view, as cg_lightFx ranks its budget,
and gives a shadow to the best r_dlightShadowsMax.  A light that had one in
the last scene is kept a little longer (hysteresis), so two lights of about
the same weight do not trade their shadows every frame.  A face whose
pyramid does not reach the view frustum lights nothing on screen: it is not
drawn, and its bit in the light's face mask tells the light pass to treat
it as lit.

What casts.  The world and opaque models.  Never the first person weapon,
nor a model the viewer cannot see (RF_OCCLUDED: cg_occludedFx), which the
shadow views already leave out for the sun: a shadow of a hidden player
would give them away.  And never a model the light sits in or right next to
(r_dlightShadowsCasterGap): the rocket that carries its light, the gun and
the shooter's arm at a muzzle flash.  Their shadow, from a light a few
units away, would cover everything behind them.

What receives.  The world (and brush models) through the per pixel light
pass.  Models take dynamic light through the light grid's direction
(R_SetupEntityLighting), with no pixel position to look up, so a model is
never shadowed by a dynamic light: the muzzle flash cannot turn the
shooter's own gun black.

The biases, all in texels of the face at the receiver's distance, so they
hold from 10 to 1000 units: the receiver moves along its geometric normal
(r_dlightShadowsNormalBias), then its depth moves towards the light by a
constant (r_dlightShadowsBias) plus a slope term that grows with the angle
between the surface and the light (r_dlightShadowsSlopeBias).  Back face
drawing does most of the work; the biases are small, which keeps contact
shadows (a player's feet) attached.

The cache (r_dlightShadowsCache, FX-34b).  Most of the cost is CPU: each face
is a scene view of its own, walked in the front end (BSP, models, sort) and
drawn in the back end, ~50 us of CPU a face.  But an impact or an explosion
stays where it is for its whole life, and only its radius shrinks; most of
its faces see nothing move.  So the atlas rows belong to lights for as long
as they last: a light whose lifted origin is the one a row was drawn from
takes that row again, and a face whose tile already holds what it would
draw is not drawn at all.  A face is drawn again when the light moved, when
its radius grew past the far plane the row was drawn with (or fell below
half of it), when the models in its pyramid changed (one came in or left,
moved, turned, animated, changed skin or flags: a hash of each model's pose,
summed over the face), or when a surface it drew changes with time (a
deform, an alpha tested scroll or animation).  A kept face reads its depth
with the far plane it was drawn with; a light that shrank lights nothing
beyond its radius, so the casters drawn past it change nothing.  Map and
renderer restarts, the latched size and the cvars that change what a face
draws throw everything away.  r_dlightShadowsCache 2 checks the cache: the
faces it would keep are drawn anyway and their tiles read back and compared
with what was there (slow; r_dlightShadowsProfile prints the counts).
*/

#include <SDL3/SDL.h>

#include "tr_local.h"

#ifndef GL_TIMESTAMP
#define GL_TIMESTAMP 0x8E28
#endif

#define DSHADOW_GUARD 3        // texels of guard band around each face
#define DSHADOW_SAME 4.0f      // lights closer than this share one shadow (an explosion's body and core)
#define DSHADOW_MIN_RADIUS 48.0f
#define DSHADOW_KEEP 1.35f     // weight bonus of a light that had a shadow
#define DSHADOW_KEEP_DIST 32.0f
#define DSHADOW_QUERIES 4
#define DSHADOW_LIFT_ON 2.0f      // a light this close in front of a surface is on it, and lifted
#define DSHADOW_LIFT_BEHIND 2.0f  // a light this far behind a surface (in it) is lifted too
#define DSHADOW_LIFT_REACH 4.0f   // the box around a light its surfaces are looked for in
#define DSHADOW_LIFT_SURFS 96     // faces looked at around one light
#define DSHADOW_LIFT_CLIP_SURFS 256  // faces looked at along a lift's path
#define DSHADOW_LIFT_CLIP_GAP 2.0f   // a lift stopped by a face ends this far short of it
#define DSHADOW_SAMPLES 300
#define DSHADOW_CASTERS 256       // models the cache follows in one frame; more: it keeps nothing that frame
#define DSHADOW_REFIT 0.5f        // a kept row is drawn again when its light shrank below this share of its far plane

cvar_t* r_dlightShadows;
cvar_t* r_dlightShadowsMax;
cvar_t* r_dlightShadowsSize;
cvar_t* r_dlightShadowsPCF;
cvar_t* r_dlightShadowsBias;
cvar_t* r_dlightShadowsSlopeBias;
cvar_t* r_dlightShadowsNormalBias;
cvar_t* r_dlightShadowsCasterGap;
cvar_t* r_dlightShadowsNear;
cvar_t* r_dlightShadowsLift;
cvar_t* r_dlightShadowsDebug;
cvar_t* r_dlightShadowsProfile;
cvar_t* r_dlightShadowsCache;

static int dsTileSize;  // texels of a face, as the atlas was made

/*
The cache: a row of the atlas and the light it holds.  Faces of a row stay
valid while what they would draw does not change; the casters of a face are
a sum of the pose hashes of the models in its pyramid, when it was drawn.
*/
typedef struct {
    qboolean used;
    vec3_t origin;        // the lifted origin its faces were drawn from
    float far;            // and their far plane
    int valid;            // faces whose tile holds that light's depth
    int vol;              // faces that drew a surface changing with time: drawn every frame
    uint64_t casters[6];  // the models in each valid face when it was drawn
    int lastFrame;        // tr.frameCount when a light last took it
} dsRow_t;

// a model that may cast into a shadowed light this frame
typedef struct {
    const trRefEntity_t* ent;
    vec3_t mins, maxs;  // its box, in its own axes
    vec3_t center;
    float radius, scale;
    uint64_t hash;      // its pose
} dsCaster_t;

// what every face of the cache depends on besides its light and models
typedef struct {
    const void* world;
    int tile, drawEntities, drawWorld, noCull, facePlaneCull, noCurves, lodBias;
    float near, gap, lodScale;
} dsCacheKey_t;

static dsRow_t dsRows[DSHADOW_MAX_LIGHTS];
static dsCaster_t dsCasters[DSHADOW_CASTERS];
static int dsNumCasters;
static qboolean dsCastersFull;
static dsCacheKey_t dsCacheKey;

// r_dlightShadowsProfile, CPU: front and back end time of the pass, faces drawn and kept
static uint64_t dsCpuFrame, dsCpuFront, dsCpuBack, dsBackStart;
static int dsCpuFrameCount = -1, dsCpuFrames, dsCpuWanted, dsCpuDrawn, dsCpuKept;
static int dsMissNew, dsMissFace, dsMissModels, dsMissTime, dsMissFull;  // why a wanted face was drawn
static float dsCpuSamples[DSHADOW_SAMPLES];
static int dsNumCpuSamples;

// r_dlightShadowsCache 2: tiles read back before and after a face the cache would have kept is drawn again
static float* dsCheckBefore;
static float* dsCheckAfter;
static int dsCheckFaces, dsCheckBad, dsCheckTexels;

// the lights that had a shadow in the last scene (hysteresis)
static vec3_t dsPrevOrigins[DSHADOW_MAX_LIGHTS];
static int dsNumPrev;

// the light being drawn into the atlas, for the caster test
static const float* dsCurrentOrigin;
static float dsCurrentRadius;

// GPU timer (r_dlightShadowsProfile): timestamps around the shadow pass
typedef void(APIENTRY* dsQueryCounter_t)(GLuint, GLenum);
typedef void(APIENTRY* dsGetQueryObjectui64v_t)(GLuint, GLenum, GLuint64*);
static dsQueryCounter_t dsQueryCounter;
static dsGetQueryObjectui64v_t dsGetQueryObjectui64v;
static GLuint dsQueries[DSHADOW_QUERIES][2];
static qboolean dsQueryPending[DSHADOW_QUERIES];
static int dsQueryIndex;
static qboolean dsQueryOpen;
static float dsSamples[DSHADOW_SAMPLES];
static int dsNumSamples;
static int dsLastLights, dsLastFaces;

/*
Six faces, each a view looking down one axis.  Forward, left, up: a right
handed frame like every Quake view, so no mirroring.  dshadow_common.glsl
picks the face and its coordinates with the same table.
*/
static const float dsFaceAxes[6][3][3] = {
    {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
    {{-1, 0, 0}, {0, -1, 0}, {0, 0, 1}},
    {{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}},
    {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
    {{0, 0, 1}, {0, 1, 0}, {-1, 0, 0}},
    {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}},
};

void R_DlightShadowsRegister(void) {
    r_dlightShadows = ri.Cvar_Get("r_dlightShadows", "0", CVAR_ARCHIVE | CVAR_LATCH);
    ri.Cvar_SetDescription(r_dlightShadows,
                           "Shadows of the strongest dynamic lights (explosions, rockets, plasma, rails, muzzle flashes) cast by the world and players: 0 off, "
                           "1 always, 2 only while a demo plays. Needs r_dlightMode 0 or 1. Takes effect at the next renderer start.");
    r_dlightShadowsMax = ri.Cvar_Get("r_dlightShadowsMax", "4", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightShadowsMax, 0, DSHADOW_MAX_LIGHTS, qtrue);
    ri.Cvar_SetDescription(r_dlightShadowsMax, "Most dynamic lights that cast shadows at once (each draws up to six shadow views).");
    r_dlightShadowsSize = ri.Cvar_Get("r_dlightShadowsSize", "256", CVAR_ARCHIVE | CVAR_LATCH);
    ri.Cvar_CheckRange(r_dlightShadowsSize, 64, 1024, qtrue);
    ri.Cvar_SetDescription(r_dlightShadowsSize, "Texels of each face of a dynamic light's shadow cube, 64 to 1024 (the atlas holds 6 x 8 of them).");
    r_dlightShadowsPCF = ri.Cvar_Get("r_dlightShadowsPCF", "1", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightShadowsPCF, 0, 2, qtrue);
    ri.Cvar_SetDescription(r_dlightShadowsPCF, "Edge filter of the dynamic light shadows: 0 one bilinear tap, 1 four taps, 2 nine taps (softest).");
    r_dlightShadowsBias = ri.Cvar_Get("r_dlightShadowsBias", "1.0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightShadowsBias, "Receiver depth bias of the dynamic light shadows, in shadow map texels.");
    r_dlightShadowsSlopeBias = ri.Cvar_Get("r_dlightShadowsSlopeBias", "1.0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightShadowsSlopeBias, "Depth bias of the dynamic light shadows that grows as the light grazes the surface, in texels.");
    r_dlightShadowsNormalBias = ri.Cvar_Get("r_dlightShadowsNormalBias", "1.0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightShadowsNormalBias, "Offset of the dynamic light shadow lookup along the surface normal, in texels.");
    r_dlightShadowsCasterGap = ri.Cvar_Get("r_dlightShadowsCasterGap", "8", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_dlightShadowsCasterGap,
                           "A model whose box comes this close (world units) to a dynamic light casts no shadow from it: the rocket carrying the light, the gun at its muzzle flash.");
    r_dlightShadowsNear = ri.Cvar_Get("r_dlightShadowsNear", "4", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightShadowsNear, 1, 64, qfalse);
    ri.Cvar_SetDescription(r_dlightShadowsNear, "Near plane of the dynamic light shadow faces, world units: nothing this close to a light along an axis casts.");
    r_dlightShadowsLift = ri.Cvar_Get("r_dlightShadowsLift", "14", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightShadowsLift, 0, 32, qfalse);
    ri.Cvar_SetDescription(r_dlightShadowsLift,
                           "A dynamic light with a shadow that sits on a wall, floor or step, or just inside it (an impact in a corner: 14 units off the wall it hit "
                           "can be on the step below), moves this many world units out of it, so that surface does not hide everything behind its plane. 0: never.");
    r_dlightShadowsDebug = ri.Cvar_Get("r_dlightShadowsDebug", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_dlightShadowsDebug, "1: show the dynamic light shadow atlas (6 faces a row, a light a row) and print the shadowed lights; 2: also write it once to dlightshadows.pgm.");
    r_dlightShadowsProfile = ri.Cvar_Get("r_dlightShadowsProfile", "0", CVAR_TEMP);
    ri.Cvar_SetDescription(r_dlightShadowsProfile,
                           "Print the GPU time of the dynamic light shadow pass over this many frames that drew one, and its CPU time (front and back end) "
                           "and the faces drawn and kept by the cache over this many frames.");
    r_dlightShadowsCache = ri.Cvar_Get("r_dlightShadowsCache", "1", CVAR_ARCHIVE);
    ri.Cvar_CheckRange(r_dlightShadowsCache, 0, 2, qtrue);
    ri.Cvar_SetDescription(r_dlightShadowsCache,
                           "Keep the shadow faces of dynamic lights that do not move (impacts, explosions) while nothing in them moves, instead of drawing them "
                           "every frame: 0 off, 1 on, 2 check (draw the kept faces anyway and compare them, slow; r_dlightShadowsProfile prints the result).");
}

/*
The cache forgets everything: a new atlas, a new map, or a cvar that changes
what a face draws.
*/
static void R_DlightShadowCacheReset(void) {
    Com_Memset(dsRows, 0, sizeof(dsRows));
    Com_Memset(&dsCacheKey, 0, sizeof(dsCacheKey));
}

/*
The atlas is made at renderer start when r_dlightShadows is on then (1, or
2 for the demos), like the other scene passes: the cvar is latched.
*/
qboolean R_DlightShadowsWanted(void) {
    if (!r_dlightShadows || !r_dlightShadows->integer || !glRefConfig.framebufferObject) {
        return qfalse;
    }
    // sampler2DShadow with texture(): GLSL 1.30 and up
    if (glRefConfig.glslMajorVersion < 1 || (glRefConfig.glslMajorVersion == 1 && glRefConfig.glslMinorVersion < 30)) {
        return qfalse;
    }
    return qtrue;
}

void R_DlightShadowsCreateImages(void) {
    int t;

    tr.dlightShadowImage = NULL;
    dsTileSize = 0;
    dsNumPrev = 0;
    R_DlightShadowCacheReset();
    // a new renderer may have a new context: new queries
    dsQueryCounter = NULL;
    Com_Memset(dsQueryPending, 0, sizeof(dsQueryPending));
    dsQueryOpen = qfalse;
    dsNumSamples = 0;
    if (!R_DlightShadowsWanted()) {
        return;
    }
    t = r_dlightShadowsSize->integer;
    if (t * 6 > glConfig.maxTextureSize || t * DSHADOW_MAX_LIGHTS > glConfig.maxTextureSize) {
        t = glConfig.maxTextureSize / 8;
    }
    tr.dlightShadowImage = R_CreateImage("*dlightshadowatlas", NULL, t * 6, t * DSHADOW_MAX_LIGHTS, IMGTYPE_COLORALPHA, IMGFLAG_NO_COMPRESSION | IMGFLAG_CLAMPTOEDGE, GL_DEPTH_COMPONENT24);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    dsTileSize = t;
    ri.Printf(PRINT_ALL, "dlight shadows: %dx%d depth atlas, %d texel faces, %.1f MB\n", t * 6, t * DSHADOW_MAX_LIGHTS, t,
              t * 6.0f * t * DSHADOW_MAX_LIGHTS * 4.0f / (1024.0f * 1024.0f));
}

void R_DlightShadowsCreateFbo(void) {
    tr.dlightShadowFbo = NULL;
    if (!tr.dlightShadowImage) {
        return;
    }
    tr.dlightShadowFbo = FBO_Create("_dlightshadow", tr.dlightShadowImage->width, tr.dlightShadowImage->height);
    FBO_AttachImage(tr.dlightShadowFbo, tr.dlightShadowImage, GL_DEPTH_ATTACHMENT, 0);
    // depth only: no colour buffer to draw into
    FBO_Bind(tr.dlightShadowFbo);
    qglDrawBuffer(GL_NONE);
    FBO_Bind(NULL);
    if (!R_CheckFBO(tr.dlightShadowFbo)) {
        ri.Printf(PRINT_WARNING, "dlight shadows: atlas framebuffer incomplete, shadows off\n");
        tr.dlightShadowFbo = NULL;
    }
}

static qboolean R_DlightShadowsActive(const refdef_t* fd) {
    if (!tr.dlightShadowFbo || !R_EffectActive(r_dlightShadows) || r_dlightShadowsMax->integer <= 0) {
        return qfalse;
    }
    if ((fd->rdflags & (RDF_NOWORLDMODEL | RDF_HYPERSPACE)) || !tr.world) {
        return qfalse;
    }
    // r_dlightMode 2 is the old cube map experiment of ioq3: not with it
    return r_dlightMode->integer <= 1;
}

/*
The box of a model in its own axes (both frames of an animated one), the
sphere around it and its scale, for the caster tests; qfalse for what casts
nothing.
*/
static qboolean R_DlightShadowCasterBox(const trRefEntity_t* ent, vec3_t mins, vec3_t maxs, vec3_t center, float* radius, float* scale) {
    model_t* model;
    vec3_t local;
    int i;

    if (ent->e.reType != RT_MODEL) {
        return qfalse;  // sprites, beams, rails: nothing opaque
    }
    if (ent->e.renderfx & (RF_FIRST_PERSON | RF_DEPTHHACK | RF_OCCLUDED)) {
        return qfalse;
    }
    model = R_GetModelByHandle(ent->e.hModel);
    if (!model || model->type == MOD_BAD) {
        return qfalse;
    }
    if (model->type == MOD_MESH && model->mdv[0] && model->mdv[0]->numFrames > 0) {
        const mdvModel_t* mdv = model->mdv[0];
        int f = ent->e.frame, of = ent->e.oldframe;

        if (f < 0 || f >= mdv->numFrames) {
            f = 0;
        }
        if (of < 0 || of >= mdv->numFrames) {
            of = f;
        }
        for (i = 0; i < 3; i++) {
            mins[i] = MIN(mdv->frames[f].bounds[0][i], mdv->frames[of].bounds[0][i]);
            maxs[i] = MAX(mdv->frames[f].bounds[1][i], mdv->frames[of].bounds[1][i]);
        }
    } else {
        R_ModelBounds(ent->e.hModel, mins, maxs);
    }

    *scale = 1.0f;
    if (ent->e.nonNormalizedAxes) {
        *scale = VectorLength(ent->e.axis[0]);
        if (*scale <= 0.0001f) {
            return qfalse;
        }
    }
    for (i = 0; i < 3; i++) {
        local[i] = 0.5f * (mins[i] + maxs[i]);
    }
    VectorCopy(ent->e.origin, center);
    for (i = 0; i < 3; i++) {
        VectorMA(center, local[i], ent->e.axis[i], center);
    }
    *radius = 0.5f * Distance(mins, maxs) * *scale;
    return qtrue;
}

// the light in the model's box, grown by the gap
static qboolean R_DlightShadowInGap(const refEntity_t* e, const vec3_t mins, const vec3_t maxs, float scale, const vec3_t lightOrigin) {
    vec3_t delta, local;
    float gap;
    int i;

    VectorSubtract(lightOrigin, e->origin, delta);
    for (i = 0; i < 3; i++) {
        local[i] = DotProduct(delta, e->axis[i]) / (scale * scale);
    }
    gap = MAX(r_dlightShadowsCasterGap->value, 0.0f) / scale;
    for (i = 0; i < 3; i++) {
        if (local[i] < mins[i] - gap || local[i] > maxs[i] + gap) {
            return qfalse;
        }
    }
    return qtrue;
}

/*
A model the light sits in or right next to casts nothing from it.  The
test is on the model's box (in its own axes) grown by the gap.  Models out
of the light's reach are left out here too, before their surfaces are
culled six times over.
*/
qboolean R_DlightShadowSkipEntity(const trRefEntity_t* ent) {
    vec3_t mins, maxs, center;
    float r, scale;

    if (!dsCurrentOrigin) {
        return qfalse;
    }
    if (!R_DlightShadowCasterBox(ent, mins, maxs, center, &r, &scale)) {
        return qtrue;
    }
    // out of the light's reach
    if (Distance(center, dsCurrentOrigin) > dsCurrentRadius + r) {
        return qtrue;
    }
    return R_DlightShadowInGap(&ent->e, mins, maxs, scale, dsCurrentOrigin);
}

static float R_DlightShadowWeight(const dlight_t* dl, const refdef_t* fd) {
    float m = MAX(dl->color[0], MAX(dl->color[1], dl->color[2]));
    float d = Distance(dl->origin, fd->vieworg) - dl->radius;
    float w = m * dl->radius * dl->radius / (dl->radius + MAX(d, 0.0f));
    int i;

    for (i = 0; i < dsNumPrev; i++) {
        if (DistanceSquared(dsPrevOrigins[i], dl->origin) < DSHADOW_KEEP_DIST * DSHADOW_KEEP_DIST) {
            return w * DSHADOW_KEEP;
        }
    }
    return w;
}

/*
Whether any of the pyramid of a face, out to the light's radius, is in the
view frustum.  Its five corners against each plane: all of them out of one
plane is out.
*/
static qboolean R_DlightFaceInView(const viewParms_t* view, const vec3_t origin, float radius, int face) {
    vec3_t pts[5];
    float half = radius * dsTileSize / (float)(dsTileSize - 2 * DSHADOW_GUARD);
    int i, j, k;

    VectorCopy(origin, pts[0]);
    for (k = 0; k < 4; k++) {
        float s = (k & 1) ? half : -half;
        float t = (k & 2) ? half : -half;

        for (i = 0; i < 3; i++) {
            pts[k + 1][i] = origin[i] + dsFaceAxes[face][0][i] * radius + dsFaceAxes[face][1][i] * s + dsFaceAxes[face][2][i] * t;
        }
    }
    for (j = 0; j < 4; j++) {
        const cplane_t* p = &view->frustum[j];

        for (k = 0; k < 5; k++) {
            if (DotProduct(pts[k], p->normal) - p->dist > 0.0f) {
                break;
            }
        }
        if (k == 5) {
            return qfalse;
        }
    }
    return qtrue;
}

/*
The surfaces of the world in the leaves a box touches whose bounds reach
into it, at most max of them.
*/
static void R_DlightLiftFaces(mnode_t* node, vec3_t mins, vec3_t maxs, int* faces, int* num, int max) {
    int i, j;

    while (node->contents == CONTENTS_NODE) {
        int side = BoxOnPlaneSide(mins, maxs, node->plane);

        if (side == 3) {
            R_DlightLiftFaces(node->children[0], mins, maxs, faces, num, max);
            side = 2;
        }
        node = node->children[side - 1];
    }
    for (i = 0; i < node->nummarksurfaces; i++) {
        int s = tr.world->marksurfaces[node->firstmarksurface + i];
        const msurface_t* surf;

        if (s < 0 || s >= tr.world->numWorldSurfaces) {
            continue;
        }
        surf = &tr.world->surfaces[s];
        if (surf->cullinfo.type & CULLINFO_BOX) {
            for (j = 0; j < 3; j++) {
                if (surf->cullinfo.bounds[0][j] > maxs[j] || surf->cullinfo.bounds[1][j] < mins[j]) {
                    break;
                }
            }
            if (j < 3) {
                continue;
            }
        }
        for (j = 0; j < *num && faces[j] != s; j++) {
        }
        if (j == *num) {
            if (*num == max) {
                return;
            }
            faces[(*num)++] = s;
        }
    }
}

/*
A light on a surface lights only the side of its plane it is on.  An
impact light sits 14 units off the wall it hit, but an impact in a corner
(a pillar meeting a step) puts it on the step's plane or just inside the
step, and from there the step hides everything below that plane: the next
step down and the foot of the facing wall go dark, which no one sees in the
flash of a real impact (FX-34, moment pg_b; the rocket of rl_d too).  So a
light that has a shadow and sits on an opaque surface of the world, or
just in it, moves out of it to r_dlightShadowsLift in front of it.  A
triangle counts when the light is less than DSHADOW_LIFT_ON in front of
its plane or DSHADOW_LIFT_BEHIND behind it, and the light's foot on that
plane is on the triangle: planar faces, patches and the triangle soups of
map models (the stairs of pg_b are one) alike.  The front of a triangle is
the side its vertex normal points to.  A light in the open, even close to
a wall, stays where it is: its shadow is right, and a rocket flying low
over steps does not jump up and down at their edges.  The light moves for
its lighting too, so the shadow and the light agree; a light that is not
shadowed is never moved.  Moving brushes are left out.
*/
static qboolean R_DlightLiftTriangle(vec3_t origin, float lift, const srfVert_t* va, const srfVert_t* vb, const srfVert_t* vc, qboolean twoSided) {
    vec3_t e1, e2, n, w, vn, foot, rel, c;
    float d, len;
    const float* p[3];
    int k;

    p[0] = va->xyz;
    p[1] = vb->xyz;
    p[2] = vc->xyz;
    for (k = 0; k < 3; k++) {
        float lo = MIN(p[0][k], MIN(p[1][k], p[2][k])), hi = MAX(p[0][k], MAX(p[1][k], p[2][k]));

        if (origin[k] < lo - DSHADOW_LIFT_REACH || origin[k] > hi + DSHADOW_LIFT_REACH) {
            return qfalse;
        }
    }
    VectorSubtract(p[1], p[0], e1);
    VectorSubtract(p[2], p[0], e2);
    CrossProduct(e1, e2, n);
    len = VectorLength(n);
    if (len < 0.01f) {
        return qfalse;
    }
    VectorScale(n, 1.0f / len, n);
    VectorCopy(n, w);  // the winding's normal, for the foot test (Q3 winds the other way round)
    R_VaoUnpackNormal(vn, (int16_t*)va->normal);
    if (DotProduct(n, vn) < 0.0f) {
        VectorNegate(n, n);
    }
    VectorSubtract(origin, p[0], rel);
    d = DotProduct(rel, n);
    // a two sided surface (a grate) has no inside: out of the side it is on
    if (d < 0.0f && twoSided) {
        VectorNegate(n, n);
        d = -d;
    }
    if (d >= MIN(lift, DSHADOW_LIFT_ON) || d <= -DSHADOW_LIFT_BEHIND) {
        return qfalse;
    }
    // the foot in the triangle, a unit of slack: on the inner side of each edge, whichever the winding
    VectorMA(origin, -d, n, foot);
    for (k = 0; k < 3; k++) {
        const float* q0 = p[k];
        const float* q1 = p[(k + 1) % 3];
        vec3_t edge, toFoot;
        float el;

        VectorSubtract(q1, q0, edge);
        VectorSubtract(foot, q0, toFoot);
        CrossProduct(edge, toFoot, c);
        el = VectorLength(edge);
        if (el > 0.0f && DotProduct(c, w) / el < -1.0f) {
            return qfalse;
        }
    }
    VectorMA(origin, lift - d, n, origin);
    return qtrue;
}

/*
A lift must not take the light into a brush (FX-34b): in a corner, lifted
off one face, it could go through the face of the brush across the corner
(a rocket light cg_lightFxClamp had left 0.5 units off a wall on bloodrun
went 13.4 units into the next brush, and lit nothing).  The light starts in
open space (cg_lightFx keeps its lights there), so going into solid means
crossing an opaque face from its front to its back: the first such face on
the way stops the lift DSHADOW_LIFT_CLIP_GAP short of it, or the light does
not move at all.  Lifts that cross nothing are left exactly as they were.
*/
static void R_DlightLiftClip(const vec3_t start, vec3_t end) {
    int faces[DSHADOW_LIFT_CLIP_SURFS];
    vec3_t mins, maxs, dir;
    float len, best = 1.0f, keep;
    int i, k, num = 0;

    VectorSubtract(end, start, dir);
    len = VectorLength(dir);
    if (len < 0.001f) {
        return;
    }
    for (i = 0; i < 3; i++) {
        mins[i] = MIN(start[i], end[i]) - 1.0f;
        maxs[i] = MAX(start[i], end[i]) + 1.0f;
    }
    R_DlightLiftFaces(tr.world->nodes, mins, maxs, faces, &num, DSHADOW_LIFT_CLIP_SURFS);
    for (i = 0; i < num; i++) {
        const msurface_t* s = &tr.world->surfaces[faces[i]];
        const srfBspSurface_t* bsp;

        // a two sided surface (a grate) has no inside to go into
        if (!s->shader || s->shader->isSky || s->shader->sort > SS_OPAQUE || s->shader->cullType == CT_TWO_SIDED || !s->data) {
            continue;
        }
        if (*s->data != SF_FACE && *s->data != SF_TRIANGLES && *s->data != SF_GRID) {
            continue;
        }
        bsp = (const srfBspSurface_t*)s->data;
        if (!bsp->verts || !bsp->indexes) {
            continue;
        }
        for (k = 0; k + 2 < bsp->numIndexes; k += 3) {
            int i0 = bsp->indexes[k], i1 = bsp->indexes[k + 1], i2 = bsp->indexes[k + 2];
            const float *p0, *p1, *p2;
            vec3_t e1, e2, n, w, vn, hit;
            float ds, de, t, nl;
            int e;

            if (i0 >= bsp->numVerts || i1 >= bsp->numVerts || i2 >= bsp->numVerts) {
                continue;
            }
            p0 = bsp->verts[i0].xyz;
            p1 = bsp->verts[i1].xyz;
            p2 = bsp->verts[i2].xyz;
            VectorSubtract(p1, p0, e1);
            VectorSubtract(p2, p0, e2);
            CrossProduct(e1, e2, n);
            nl = VectorLength(n);
            if (nl < 0.01f) {
                continue;
            }
            VectorScale(n, 1.0f / nl, n);
            VectorCopy(n, w);  // the winding's normal, for the inside test
            // its front: the side its vertex normal points to, as in R_DlightLiftTriangle
            R_VaoUnpackNormal(vn, (int16_t*)bsp->verts[i0].normal);
            if (DotProduct(n, vn) < 0.0f) {
                VectorNegate(n, n);
            }
            VectorSubtract(start, p0, e1);
            ds = DotProduct(e1, n);
            VectorSubtract(end, p0, e2);
            de = DotProduct(e2, n);
            if (ds <= 0.0f || de >= 0.0f) {
                continue;  // not from its front to its back
            }
            t = ds / (ds - de);
            if (t >= best) {
                continue;
            }
            VectorMA(start, t, dir, hit);
            // the crossing on the triangle, a twentieth of a unit of slack so no crack between two lets it through
            for (e = 0; e < 3; e++) {
                const float* q0 = e == 0 ? p0 : e == 1 ? p1 : p2;
                const float* q1 = e == 0 ? p1 : e == 1 ? p2 : p0;
                vec3_t edge, toHit, c;
                float el;

                VectorSubtract(q1, q0, edge);
                VectorSubtract(hit, q0, toHit);
                CrossProduct(edge, toHit, c);
                el = VectorLength(edge);
                if (el > 0.0f && DotProduct(c, w) / el < -0.05f) {
                    break;
                }
            }
            if (e == 3) {
                best = t;
            }
        }
    }
    if (best >= 1.0f) {
        return;
    }
    keep = best * len - DSHADOW_LIFT_CLIP_GAP;
    if (keep <= 0.0f) {
        VectorCopy(start, end);
    } else {
        VectorMA(start, keep / len, dir, end);
    }
}

static void R_DlightShadowLift(vec3_t origin) {
    float lift = r_dlightShadowsLift->value;
    int faces[DSHADOW_LIFT_SURFS];
    vec3_t start, mins, maxs, moved;
    int pass, i, k, num;
    float len;

    if (lift <= 0.0f || !tr.world || !tr.world->nodes) {
        return;
    }
    VectorCopy(origin, start);
    // twice: off the floor may bring it near the wall of a corner
    for (pass = 0; pass < 2; pass++) {
        qboolean any = qfalse;

        for (i = 0; i < 3; i++) {
            mins[i] = origin[i] - DSHADOW_LIFT_REACH;
            maxs[i] = origin[i] + DSHADOW_LIFT_REACH;
        }
        num = 0;
        R_DlightLiftFaces(tr.world->nodes, mins, maxs, faces, &num, DSHADOW_LIFT_SURFS);
        for (i = 0; i < num; i++) {
            const msurface_t* s = &tr.world->surfaces[faces[i]];
            const srfBspSurface_t* bsp;
            qboolean twoSided;

            if (!s->shader || s->shader->isSky || s->shader->sort > SS_OPAQUE || !s->data) {
                continue;
            }
            if (*s->data != SF_FACE && *s->data != SF_TRIANGLES && *s->data != SF_GRID) {
                continue;
            }
            bsp = (const srfBspSurface_t*)s->data;
            if (!bsp->verts || !bsp->indexes) {
                continue;
            }
            twoSided = s->shader->cullType == CT_TWO_SIDED;
            for (k = 0; k + 2 < bsp->numIndexes; k += 3) {
                int i0 = bsp->indexes[k], i1 = bsp->indexes[k + 1], i2 = bsp->indexes[k + 2];

                if (i0 >= bsp->numVerts || i1 >= bsp->numVerts || i2 >= bsp->numVerts) {
                    continue;
                }
                if (R_DlightLiftTriangle(origin, lift, &bsp->verts[i0], &bsp->verts[i1], &bsp->verts[i2], twoSided)) {
                    any = qtrue;
                }
            }
        }
        if (!any) {
            break;
        }
    }
    // a corner of three faces moves it by lift along each; a tight spot (a
    // ceiling just above the step) could push it back and forth: no further
    VectorSubtract(origin, start, moved);
    len = VectorLength(moved);
    if (len > 2.0f * lift) {
        VectorMA(start, 2.0f * lift / len, moved, origin);
    }
    // and never into a brush
    if (len > 0.0f) {
        R_DlightLiftClip(start, origin);
    }
}

/* ---------------------------------------------------------------- the cache */

static int QDECL RB_DsCompareFloats(const void* a, const void* b);

/*
What a face of a model's shadow depends on: which model, where, turned how,
which frames and how far between them, its skin, shader, flags, colour and
shader time.  FNV-1a over those fields.
*/
static uint64_t R_DlightShadowPoseHash(const refEntity_t* e) {
    uint64_t h = 14695981039346656037ULL;

#define DS_HASH(field)                                       \
    {                                                        \
        const byte* p = (const byte*)&(field);               \
        size_t k;                                            \
        for (k = 0; k < sizeof(field); k++) {                \
            h = (h ^ p[k]) * 1099511628211ULL;               \
        }                                                    \
    }
    DS_HASH(e->reType);
    DS_HASH(e->renderfx);
    DS_HASH(e->hModel);
    DS_HASH(e->axis);
    DS_HASH(e->nonNormalizedAxes);
    DS_HASH(e->origin);
    DS_HASH(e->frame);
    DS_HASH(e->oldframe);
    DS_HASH(e->backlerp);
    DS_HASH(e->skinNum);
    DS_HASH(e->customSkin);
    DS_HASH(e->customShader);
    DS_HASH(e->shaderRGBA);
    DS_HASH(e->shaderTime);
#undef DS_HASH
    return h;
}

/*
A shader whose depth changes with time while nothing moves: a deform that
moves vertexes with time (wave, move, bulge, the projected shadow), or an
alpha tested stage whose mask scrolls, turns, wobbles, animates or fades
with a wave.  Normals, autosprites (the face's axes do not change), text
deforms and static texture transforms do not.  Only what the depth pass
draws counts (opaque and portal sorts, as RB_SkipInDepthFill).
*/
static qboolean R_DlightShadowTimeShader(const shader_t* sh) {
    int i, b, m;

    if (!sh || (sh->sort != SS_OPAQUE && sh->sort != SS_PORTAL)) {
        return qfalse;
    }
    for (i = 0; i < sh->numDeforms; i++) {
        const deformStage_t* d = &sh->deforms[i];

        switch (d->deformation) {
            case DEFORM_WAVE:
            case DEFORM_MOVE:
                if (d->deformationWave.frequency != 0.0f) {
                    return qtrue;
                }
                break;
            case DEFORM_BULGE:
                if (d->bulgeSpeed != 0.0f) {
                    return qtrue;
                }
                break;
            case DEFORM_PROJECTION_SHADOW:
                return qtrue;
            default:
                break;
        }
    }
    for (i = 0; i < MAX_SHADER_STAGES; i++) {
        const shaderStage_t* st = sh->stages[i];

        if (!st || !st->active) {
            break;
        }
        if (!(st->stateBits & GLS_ATEST_BITS)) {
            continue;
        }
        if (st->alphaGen == AGEN_WAVEFORM) {
            return qtrue;
        }
        for (b = 0; b < NUM_TEXTURE_BUNDLES; b++) {
            const textureBundle_t* tb = &st->bundle[b];

            if ((tb->numImageAnimations > 1 && tb->imageAnimationSpeed != 0.0f) || tb->isVideoMap) {
                return qtrue;
            }
            for (m = 0; m < tb->numTexMods; m++) {
                if (tb->texMods[m].type != TMOD_TRANSFORM && tb->texMods[m].type != TMOD_SCALE && tb->texMods[m].type != TMOD_NONE) {
                    return qtrue;
                }
            }
        }
    }
    return qfalse;
}

// whether a face just drawn (its surfaces from first on) drew such a shader
static qboolean R_DlightShadowFaceChanges(int first) {
    int i;

    for (i = first; i < tr.refdef.numDrawSurfs; i++) {
        int entityNum, fogNum, dlighted, pshadowed;
        shader_t* sh;

        R_DecomposeSort(tr.refdef.drawSurfs[i & DRAWSURF_MASK].sort, &entityNum, &sh, &fogNum, &dlighted, &pshadowed);
        if (R_DlightShadowTimeShader(sh)) {
            return qtrue;
        }
    }
    return qfalse;
}

/*
The cvars and the world a face's depth depends on: when one of them changes,
the cache starts over.
*/
static void R_DlightShadowCacheCheckKey(void) {
    dsCacheKey_t k;

    Com_Memset(&k, 0, sizeof(k));
    k.world = tr.world;
    k.tile = dsTileSize;
    k.drawEntities = r_drawentities->integer;
    k.drawWorld = r_drawworld->integer;
    k.noCull = r_nocull->integer;
    k.facePlaneCull = r_facePlaneCull->integer;
    k.noCurves = r_nocurves->integer;
    k.lodBias = r_lodbias->integer;
    k.lodScale = r_lodscale->value;
    k.near = r_dlightShadowsNear->value;
    k.gap = r_dlightShadowsCasterGap->value;
    if (memcmp(&k, &dsCacheKey, sizeof(k))) {
        R_DlightShadowCacheReset();
        dsCacheKey = k;
    }
}

/*
The models that may cast into one of this frame's lights, out to the far
plane each light's faces are drawn or read with.
*/
static void R_DlightShadowCollectCasters(vec3_t* origins, const float* fars, int num) {
    int i, j;

    dsNumCasters = 0;
    dsCastersFull = qfalse;
    if (!r_drawentities->integer) {
        return;
    }
    for (i = 0; i < tr.refdef.num_entities; i++) {
        const trRefEntity_t* ent = &tr.refdef.entities[i];
        dsCaster_t* c = &dsCasters[dsNumCasters];

        if (!R_DlightShadowCasterBox(ent, c->mins, c->maxs, c->center, &c->radius, &c->scale)) {
            continue;
        }
        for (j = 0; j < num; j++) {
            if (Distance(c->center, origins[j]) <= fars[j] + c->radius + 1.0f) {
                break;
            }
        }
        if (j == num) {
            continue;
        }
        if (dsNumCasters == DSHADOW_CASTERS - 1) {
            dsCastersFull = qtrue;
            return;
        }
        c->ent = ent;
        c->hash = R_DlightShadowPoseHash(&ent->e);
        dsNumCasters++;
    }
}

/*
The models that can draw into one face of a light: those R_DlightShadowSkipEntity
lets through (in reach, the light not in their box grown by the gap) whose
sphere reaches into the face's pyramid (a unit wider than the face's
frustum, so this set holds every model the face can draw).  Their pose
hashes, summed so the order of the scene's models does not matter.
*/
static uint64_t R_DlightShadowFaceCasters(const vec3_t origin, float far, int face) {
    const float t = (float)dsTileSize / (float)(dsTileSize - 2 * DSHADOW_GUARD);
    const float k = sqrtf(1.0f + t * t);
    uint64_t sum = 0;
    int i, n = 0;

    for (i = 0; i < dsNumCasters; i++) {
        const dsCaster_t* c = &dsCasters[i];
        vec3_t p;
        float f, l, u, m;

        if (Distance(c->center, origin) > far + c->radius) {
            continue;
        }
        if (R_DlightShadowInGap(&c->ent->e, c->mins, c->maxs, c->scale, origin)) {
            continue;
        }
        VectorSubtract(c->center, origin, p);
        f = DotProduct(p, dsFaceAxes[face][0]);
        l = DotProduct(p, dsFaceAxes[face][1]);
        u = DotProduct(p, dsFaceAxes[face][2]);
        m = -(c->radius + 1.0f) * k;
        if (t * f - l < m || t * f + l < m || t * f - u < m || t * f + u < m) {
            continue;
        }
        sum += c->hash * 0x9E3779B97F4A7C15ULL + 1;
        n++;
    }
    return sum ^ ((uint64_t)n << 48);
}

/*
The row of the atlas for a light: the one its faces were drawn in, if its
lifted origin is the same, else the row no light took for longest.
*/
static int R_DlightShadowTakeRow(const vec3_t origin, float radius, int taken, qboolean* same) {
    int r, best = -1;
    dsRow_t* row;

    *same = qtrue;

    for (r = 0; r < DSHADOW_MAX_LIGHTS; r++) {
        if (!(taken & (1 << r)) && dsRows[r].used && VectorCompare(dsRows[r].origin, origin)) {
            row = &dsRows[r];
            // grown past its far plane, or shrunk well inside it: drawn again
            if (radius > row->far || radius < row->far * DSHADOW_REFIT) {
                row->far = radius;
                row->valid = 0;
                row->vol = 0;
            }
            row->lastFrame = tr.frameCount;
            return r;
        }
    }
    for (r = 0; r < DSHADOW_MAX_LIGHTS; r++) {
        if (taken & (1 << r)) {
            continue;
        }
        if (best < 0 || !dsRows[r].used || (dsRows[best].used && dsRows[r].lastFrame < dsRows[best].lastFrame)) {
            best = r;
        }
        if (!dsRows[r].used) {
            break;
        }
    }
    *same = qfalse;
    row = &dsRows[best];
    row->used = qtrue;
    VectorCopy(origin, row->origin);
    row->far = radius;
    row->valid = 0;
    row->vol = 0;
    row->lastFrame = tr.frameCount;
    return best;
}

/*
r_dlightShadowsProfile, CPU: a frame's sample is its front end time (this
file's part of the scene, the face views included) plus its back end time
(the face views drawn), closed when the next frame's scene comes.
*/
static void R_DlightShadowCpuFrame(void) {
    double hz, n;

    if (tr.frameCount == dsCpuFrameCount) {
        return;
    }
    if (dsCpuFrameCount < 0) {
        // profiling starts: nothing counted before it
        dsNumCpuSamples = dsCpuFrames = 0;
        dsCpuFront = dsCpuBack = dsCpuFrame = 0;
        dsCpuWanted = dsCpuDrawn = dsCpuKept = 0;
        dsMissNew = dsMissFace = dsMissModels = dsMissTime = dsMissFull = 0;
        dsCheckFaces = dsCheckBad = dsCheckTexels = 0;
    }
    hz = (double)SDL_GetPerformanceFrequency();
    if (dsCpuFrameCount >= 0 && dsNumCpuSamples < DSHADOW_SAMPLES) {
        dsCpuSamples[dsNumCpuSamples++] = (float)(dsCpuFrame * 1000.0 / hz);
        dsCpuFrames++;
    }
    dsCpuFrame = 0;
    dsCpuFrameCount = tr.frameCount;
    if (dsNumCpuSamples < MIN(r_dlightShadowsProfile->integer, DSHADOW_SAMPLES)) {
        return;
    }
    n = MAX(dsCpuFrames, 1);
    qsort(dsCpuSamples, dsNumCpuSamples, sizeof(dsCpuSamples[0]), RB_DsCompareFloats);
    ri.Printf(PRINT_ALL,
              "dlight shadows cpu: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames; per frame %.3f ms front end, %.3f ms back end, "
              "%.2f faces wanted, %.2f drawn, %.2f kept (cache %d)\n",
              dsCpuSamples[0], dsCpuSamples[dsNumCpuSamples / 2], dsCpuSamples[dsNumCpuSamples - 1], dsNumCpuSamples, dsCpuFront * 1000.0 / hz / n,
              dsCpuBack * 1000.0 / hz / n, dsCpuWanted / n, dsCpuDrawn / n, dsCpuKept / n, r_dlightShadowsCache->integer);
    if (r_dlightShadowsCache->integer) {
        ri.Printf(PRINT_ALL, "dlight shadows cache: faces drawn per frame because the light is new or moved %.2f, the face is new or the far plane changed %.2f, "
                  "models changed %.2f, a surface changes with time %.2f, too many models %.2f\n",
                  dsMissNew / n, dsMissFace / n, dsMissModels / n, dsMissTime / n, dsMissFull / n);
        dsMissNew = dsMissFace = dsMissModels = dsMissTime = dsMissFull = 0;
    }
    if (r_dlightShadowsCache->integer == 2) {
        ri.Printf(PRINT_ALL, "dlight shadows cache check: %d kept faces drawn again, %d differ (%d texels)\n", dsCheckFaces, dsCheckBad, dsCheckTexels);
        dsCheckFaces = dsCheckBad = dsCheckTexels = 0;
    }
    dsNumCpuSamples = 0;
    dsCpuFrames = 0;
    dsCpuFront = dsCpuBack = 0;
    dsCpuWanted = dsCpuDrawn = dsCpuKept = 0;
}

static void R_DlightShadowScene(const refdef_t* fd) {
    int order[MAX_DLIGHTS];
    float weight[MAX_DLIGHTS];
    int i, j, n, max, numSlots, numFaces, lastView, numWanted, numKept, cache;
    vec3_t slotOrigin[DSHADOW_MAX_LIGHTS];
    vec3_t slotBase[DSHADOW_MAX_LIGHTS];  // where the scene put it, before R_DlightShadowLift
    float slotRadius[DSHADOW_MAX_LIGHTS];
    int slotFaces[DSHADOW_MAX_LIGHTS] = {0};
    int slotRow[DSHADOW_MAX_LIGHTS];      // its row of the atlas
    qboolean slotSame[DSHADOW_MAX_LIGHTS];  // the light has not moved since its row was drawn
    float drawFar[DSHADOW_MAX_LIGHTS];    // the far plane its faces are drawn and read with
    uint64_t faceCasters[DSHADOW_MAX_LIGHTS * 6];
    float near;
    viewParms_t view;
    viewParms_t faceViews[DSHADOW_MAX_LIGHTS * 6];
    float fov;

    for (i = 0; i < tr.refdef.num_dlights; i++) {
        tr.refdef.dlights[i].shadowSlot = -1;
        tr.refdef.dlights[i].shadowFaces = 0;
    }
    if (!R_DlightShadowsActive(fd)) {
        dsNumPrev = 0;
        return;
    }

    // the main view's frustum, for the faces
    Com_Memset(&view, 0, sizeof(view));
    VectorCopy(fd->vieworg, view.or.origin);
    VectorCopy(fd->viewaxis[0], view.or.axis[0]);
    VectorCopy(fd->viewaxis[1], view.or.axis[1]);
    VectorCopy(fd->viewaxis[2], view.or.axis[2]);
    view.fovX = fd->fov_x;
    view.fovY = fd->fov_y;
    R_SetupProjection(&view, r_zproj->value, 0.0f, qtrue);

    // the best lights, by weight
    n = 0;
    for (i = 0; i < tr.refdef.num_dlights; i++) {
        const dlight_t* dl = &tr.refdef.dlights[i];

        if (dl->radius < DSHADOW_MIN_RADIUS || MAX(dl->color[0], MAX(dl->color[1], dl->color[2])) <= 0.01f) {
            continue;
        }
        if (R_CullPointAndRadiusEx(dl->origin, dl->radius, view.frustum, 4) == CULL_OUT) {
            continue;
        }
        weight[i] = R_DlightShadowWeight(dl, fd);
        for (j = n; j > 0 && weight[order[j - 1]] < weight[i]; j--) {
            order[j] = order[j - 1];
        }
        order[j] = i;
        n++;
    }
    max = MIN(r_dlightShadowsMax->integer, DSHADOW_MAX_LIGHTS);

    /*
    Slots, by weight.  A light at the place of one that has a slot shares it
    (an explosion's body and its hot core are two lights at one point): the
    slot reaches as far as the widest of them.
    */
    numSlots = 0;
    for (i = 0; i < n && numSlots < max; i++) {
        const dlight_t* dl = &tr.refdef.dlights[order[i]];

        for (j = 0; j < numSlots; j++) {
            if (DistanceSquared(slotOrigin[j], dl->origin) < DSHADOW_SAME * DSHADOW_SAME) {
                break;
            }
        }
        if (j == numSlots) {
            VectorCopy(dl->origin, slotOrigin[j]);
            slotRadius[j] = 0.0f;
            numSlots++;
        }
    }
    // every light at a slot's place takes it, the small ones too (the core)
    for (i = 0; i < tr.refdef.num_dlights; i++) {
        dlight_t* dl = &tr.refdef.dlights[i];

        for (j = 0; j < numSlots; j++) {
            if (DistanceSquared(slotOrigin[j], dl->origin) < DSHADOW_SAME * DSHADOW_SAME) {
                slotRadius[j] = MAX(slotRadius[j], dl->radius);
                dl->shadowSlot = j;
                break;
            }
        }
    }
    // off the surfaces they sit on (the lights follow at the end, if shadowed)
    for (j = 0; j < numSlots; j++) {
        VectorCopy(slotOrigin[j], slotBase[j]);
        R_DlightShadowLift(slotOrigin[j]);
    }

    near = r_dlightShadowsNear->value;
    fov = 2.0f * RAD2DEG(atan((float)dsTileSize / (float)(dsTileSize - 2 * DSHADOW_GUARD)));

    /*
    The cache: each light takes its row (the one it had, if it has not
    moved), and the models near the lights are hashed once for all faces.
    Without it, the slot is the row and every face is drawn.
    */
    cache = r_dlightShadowsCache->integer;
    if (cache) {
        int taken = 0;

        R_DlightShadowCacheCheckKey();
        for (j = 0; j < numSlots; j++) {
            slotRow[j] = R_DlightShadowTakeRow(slotOrigin[j], slotRadius[j], taken, &slotSame[j]);
            taken |= 1 << slotRow[j];
            drawFar[j] = dsRows[slotRow[j]].far;
        }
        R_DlightShadowCollectCasters(slotOrigin, drawFar, numSlots);
    } else {
        // the faces drawn without the cache go to the slots' rows: what it held is gone
        if (dsCacheKey.tile) {
            R_DlightShadowCacheReset();
        }
        for (j = 0; j < numSlots; j++) {
            slotRow[j] = j;
            slotSame[j] = qfalse;
            drawFar[j] = slotRadius[j];
        }
    }

    numFaces = 0;
    numWanted = 0;
    numKept = 0;
    dsNumPrev = 0;
    for (j = 0; j < numSlots; j++) {
        const dsRow_t* row = &dsRows[slotRow[j]];
        int face;

        for (face = 0; face < 6; face++) {
            viewParms_t* p;
            int check = 0;

            if (!R_DlightFaceInView(&view, slotOrigin[j], slotRadius[j], face)) {
                continue;
            }
            numWanted++;
            if (cache) {
                faceCasters[numFaces] = R_DlightShadowFaceCasters(slotOrigin[j], drawFar[j], face);
                if ((row->valid & (1 << face)) && !(row->vol & (1 << face)) && !dsCastersFull && row->casters[face] == faceCasters[numFaces]) {
                    // its tile already holds what it would draw
                    numKept++;
                    if (cache == 1) {
                        slotFaces[j] |= 1 << face;
                        continue;
                    }
                    check = 8;  // drawn again and compared (r_dlightShadowsCache 2)
                } else if (r_dlightShadowsProfile->integer <= 0) {
                } else if (!slotSame[j]) {
                    dsMissNew++;
                } else if (!(row->valid & (1 << face))) {
                    dsMissFace++;
                } else if (row->vol & (1 << face)) {
                    dsMissTime++;
                } else if (dsCastersFull) {
                    dsMissFull++;
                } else {
                    dsMissModels++;
                }
            }
            p = &faceViews[numFaces++];
            Com_Memset(p, 0, sizeof(*p));
            p->viewportX = face * dsTileSize;
            p->viewportY = slotRow[j] * dsTileSize;
            p->viewportWidth = dsTileSize;
            p->viewportHeight = dsTileSize;
            p->targetFbo = tr.dlightShadowFbo;
            p->fovX = p->fovY = fov;
            p->zFar = drawFar[j];
            p->zNear = near;
            p->flags = VPF_DEPTHSHADOW | VPF_NOVIEWMODEL | VPF_FARPLANEFRUSTUM | VPF_NOCUBEMAPS | VPF_DLIGHTSHADOW;
            p->dlightShadowLight = j;  // for now: the slot
            VectorCopy(slotOrigin[j], p->or.origin);
            VectorCopy(slotOrigin[j], p->pvsOrigin);
            VectorCopy(dsFaceAxes[face][0], p->or.axis[0]);
            VectorCopy(dsFaceAxes[face][1], p->or.axis[1]);
            VectorCopy(dsFaceAxes[face][2], p->or.axis[2]);
            p->dlightShadowMark = face | check;  // for now: which face it is
        }
        VectorCopy(slotBase[j], dsPrevOrigins[dsNumPrev]);  // a macro: no ++ inside
        dsNumPrev++;
    }
    if (r_dlightShadowsProfile->integer > 0) {
        dsCpuWanted += numWanted;
        dsCpuKept += cache == 1 ? numKept : 0;
    }
    if (!numFaces && (cache != 1 || !numKept)) {
        return;
    }

    lastView = numFaces - 1;
    for (i = 0; i < numFaces; i++) {
        int slot = faceViews[i].dlightShadowLight;
        int face = faceViews[i].dlightShadowMark & 7;
        int check = faceViews[i].dlightShadowMark & 8;
        int first;

        /*
        Every view of the scene takes its surfaces from one list of
        MAX_DRAWSURFS: the faces stop at half of it, whatever is left
        is the main view's.  A face not drawn reads as lit.
        */
        if (tr.refdef.numDrawSurfs >= MAX_DRAWSURFS / 2) {
            break;
        }
        faceViews[i].dlightShadowMark = (i == 0 ? 1 : 0) | (i == lastView ? 2 : 0) | (check ? 4 : 0);
        dsCurrentOrigin = slotOrigin[slot];
        dsCurrentRadius = drawFar[slot];
        first = tr.refdef.numDrawSurfs;
        R_RenderView(&faceViews[i]);
        slotFaces[slot] |= 1 << face;
        if (cache) {
            dsRow_t* row = &dsRows[slotRow[slot]];

            // the tile now holds this light's face with these casters
            row->casters[face] = faceCasters[i];
            row->valid |= 1 << face;
            if (dsCastersFull) {
                row->valid &= ~(1 << face);  // not every model near it was followed
            }
            if (R_DlightShadowFaceChanges(first)) {
                row->vol |= 1 << face;
            } else {
                row->vol &= ~(1 << face);
            }
        }
    }
    dsCurrentOrigin = NULL;
    dsLastLights = numSlots;
    if (r_dlightShadowsProfile->integer > 0) {
        dsCpuDrawn += i;
    }
    if (r_dlightShadowsDebug->integer) {
        for (j = 0; j < numSlots; j++) {
            ri.Printf(PRINT_ALL, "dlight shadow %d: (%.2f %.2f %.2f) lifted (%.1f %.1f %.1f) radius %.0f faces 0x%02x row %d far %.0f valid 0x%02x\n", j,
                      slotBase[j][0], slotBase[j][1], slotBase[j][2], slotOrigin[j][0] - slotBase[j][0], slotOrigin[j][1] - slotBase[j][1],
                      slotOrigin[j][2] - slotBase[j][2], slotRadius[j], slotFaces[j], slotRow[j], drawFar[j], cache ? dsRows[slotRow[j]].valid : 0);
        }
    }
    dsLastFaces = i;

    // every light of a slot reads its faces from its row, with their depth range
    for (i = 0; i < tr.refdef.num_dlights; i++) {
        dlight_t* dl = &tr.refdef.dlights[i];
        int slot = dl->shadowSlot;

        if (slot < 0) {
            continue;
        }
        dl->shadowFaces = slotFaces[slot];
        dl->shadowNear = near;
        dl->shadowFar = drawFar[slot];
        if (!dl->shadowFaces) {
            dl->shadowSlot = -1;
            continue;
        }
        dl->shadowSlot = slotRow[slot];
        // lifted with its slot: the light and its shadow from one point
        for (j = 0; j < 3; j++) {
            dl->origin[j] += slotOrigin[slot][j] - slotBase[slot][j];
        }
    }
}

void R_RenderDlightShadowMaps(const refdef_t* fd) {
    uint64_t t;

    if (r_dlightShadowsProfile->integer <= 0) {
        dsCpuFrameCount = -1;  // the next profile starts clean
        R_DlightShadowScene(fd);
        return;
    }
    R_DlightShadowCpuFrame();
    t = SDL_GetPerformanceCounter();
    R_DlightShadowScene(fd);
    t = SDL_GetPerformanceCounter() - t;
    dsCpuFront += t;
    dsCpuFrame += t;
}

/*
The light pass's uniforms for one light: its row and drawn faces, the
depth of the faces' projection, and the filter and biases.  NULL, or a
light without a shadow, turns the lookup off.
*/
void RB_DlightShadowUniforms(shaderProgram_t* sp, const dlight_t* dl) {
    vec4_t v;
    float t, f, n;

    if (!tr.dlightShadowImage) {
        return;
    }
    if (!dl || dl->shadowSlot < 0 || !dl->shadowFaces) {
        VectorSet4(v, 0.0f, 0.0f, 0.0f, 1.0f);
        GLSL_SetUniformVec4(sp, UNIFORM_DSHADOWINFO0, v);
        return;
    }
    qglBindMultiTextureEXT(GL_TEXTURE0 + DSHADOW_TMU, GL_TEXTURE_2D, tr.dlightShadowImage->texnum);

    t = (float)dsTileSize;
    f = dl->shadowFar;
    n = dl->shadowNear;
    // depth of a point at distance z down a face: A - B / z
    VectorSet4(v, (float)dl->shadowSlot, (float)dl->shadowFaces, 0.5f * (f + n) / (f - n) + 0.5f, f * n / (f - n));
    GLSL_SetUniformVec4(sp, UNIFORM_DSHADOWINFO0, v);
    VectorSet4(v, 2.0f / (t - 2.0f * DSHADOW_GUARD), (t - 2.0f * DSHADOW_GUARD) / t, 1.0f / tr.dlightShadowImage->width,
               1.0f / tr.dlightShadowImage->height);
    GLSL_SetUniformVec4(sp, UNIFORM_DSHADOWINFO1, v);
    VectorSet4(v, MAX(r_dlightShadowsNormalBias->value, 0.0f), MAX(r_dlightShadowsSlopeBias->value, 0.0f), r_dlightShadowsBias->value,
               (float)r_dlightShadowsPCF->integer);
    GLSL_SetUniformVec4(sp, UNIFORM_DSHADOWINFO2, v);
}

/* ---------------------------------------------------------------- GPU timer */

static int QDECL RB_DsCompareFloats(const void* a, const void* b) {
    float d = *(const float*)a - *(const float*)b;
    return d < 0 ? -1 : d > 0 ? 1 : 0;
}

/*
r_dlightShadowsCache 2: the depth of the tile a face is drawn into, as it is
in the GL command stream now (before this face, or after it).
*/
static void RB_DlightShadowReadTile(float* out) {
    FBO_t* old = glState.currentFBO;

    FBO_Bind(tr.dlightShadowFbo);
    qglPixelStorei(GL_PACK_ALIGNMENT, 4);
    qglReadPixels(backEnd.viewParms.viewportX, backEnd.viewParms.viewportY, dsTileSize, dsTileSize, GL_DEPTH_COMPONENT, GL_FLOAT, out);
    FBO_Bind(old);
}

static qboolean RB_DlightShadowCheckBuffers(void) {
    static int size;

    if (!dsCheckBefore || size != dsTileSize) {
        if (dsCheckBefore) {
            ri.Free(dsCheckBefore);
            ri.Free(dsCheckAfter);
        }
        size = dsTileSize;
        dsCheckBefore = ri.Malloc(size * size * sizeof(float));
        dsCheckAfter = ri.Malloc(size * size * sizeof(float));
    }
    return dsCheckBefore && dsCheckAfter;
}

void RB_DlightShadowViewBegin(void) {
    int i;

    if (r_dlightShadowsProfile->integer > 0) {
        dsBackStart = SDL_GetPerformanceCounter();
    }
    if ((backEnd.viewParms.dlightShadowMark & 4) && RB_DlightShadowCheckBuffers()) {
        RB_DlightShadowReadTile(dsCheckBefore);
    }
    if (!(backEnd.viewParms.dlightShadowMark & 1) || r_dlightShadowsProfile->integer <= 0) {
        return;
    }
    if (!dsQueryCounter) {
        dsQueryCounter = (dsQueryCounter_t)SDL_GL_GetProcAddress("glQueryCounter");
        dsGetQueryObjectui64v = (dsGetQueryObjectui64v_t)SDL_GL_GetProcAddress("glGetQueryObjectui64v");
        if (!dsQueryCounter || !dsGetQueryObjectui64v) {
            ri.Printf(PRINT_WARNING, "dlight shadows: no timer queries, r_dlightShadowsProfile off\n");
            ri.Cvar_Set("r_dlightShadowsProfile", "0");
            return;
        }
        for (i = 0; i < DSHADOW_QUERIES; i++) {
            qglGenQueries(2, dsQueries[i]);
        }
    }

    // collect what finished, without waiting on the GPU
    for (i = 0; i < DSHADOW_QUERIES; i++) {
        GLint available = 0;
        GLuint64 t0, t1;

        if (!dsQueryPending[i]) {
            continue;
        }
        qglGetQueryObjectiv(dsQueries[i][1], GL_QUERY_RESULT_AVAILABLE, &available);
        if (!available) {
            continue;
        }
        dsGetQueryObjectui64v(dsQueries[i][0], GL_QUERY_RESULT, &t0);
        dsGetQueryObjectui64v(dsQueries[i][1], GL_QUERY_RESULT, &t1);
        dsQueryPending[i] = qfalse;
        if (dsNumSamples < DSHADOW_SAMPLES) {
            dsSamples[dsNumSamples++] = (t1 - t0) / 1.0e6f;
        }
    }
    if (dsNumSamples >= MIN(r_dlightShadowsProfile->integer, DSHADOW_SAMPLES)) {
        qsort(dsSamples, dsNumSamples, sizeof(dsSamples[0]), RB_DsCompareFloats);
        ri.Printf(PRINT_ALL, "dlight shadows: %.3f ms best, %.3f ms median, %.3f ms worst over %d frames, %d lights %d faces in the last (%d texel faces)\n",
                  dsSamples[0], dsSamples[dsNumSamples / 2], dsSamples[dsNumSamples - 1], dsNumSamples, dsLastLights, dsLastFaces, dsTileSize);
        dsNumSamples = 0;
    }

    dsQueryOpen = qfalse;  // a pass cut short (the surface budget) never closed its timer
    if (dsQueryPending[dsQueryIndex]) {
        return;  // every query still in flight: skip this frame
    }
    dsQueryCounter(dsQueries[dsQueryIndex][0], GL_TIMESTAMP);
    dsQueryOpen = qtrue;
}

void RB_DlightShadowViewEnd(void) {
    if ((backEnd.viewParms.dlightShadowMark & 4) && dsCheckBefore && dsCheckAfter) {
        int i, n = dsTileSize * dsTileSize, bad = 0;

        RB_DlightShadowReadTile(dsCheckAfter);
        for (i = 0; i < n; i++) {
            if (dsCheckBefore[i] != dsCheckAfter[i]) {
                bad++;
            }
        }
        dsCheckFaces++;
        dsCheckBad += bad > 0;
        dsCheckTexels += bad;
    }
    if (r_dlightShadowsProfile->integer > 0) {
        uint64_t t = SDL_GetPerformanceCounter() - dsBackStart;

        dsCpuBack += t;
        dsCpuFrame += t;
    }
    if (!(backEnd.viewParms.dlightShadowMark & 2) || !dsQueryOpen) {
        return;
    }
    dsQueryCounter(dsQueries[dsQueryIndex][1], GL_TIMESTAMP);
    dsQueryPending[dsQueryIndex] = qtrue;
    dsQueryIndex = (dsQueryIndex + 1) % DSHADOW_QUERIES;
    dsQueryOpen = qfalse;
}

/*
r_dlightShadowsDebug 2: the atlas as it is now, raw depth in a 16 bit PGM
(dlightshadows.pgm in the home path, top row first), once; then the cvar
goes back to 1.  Depth d of a slot with near n and far f is at distance
f n / (f - d (f - n)) down its face.
*/
static void RB_DlightShadowDump(void) {
    FBO_t* old = glState.currentFBO;
    int w = tr.dlightShadowImage->width, h = tr.dlightShadowImage->height;
    int i, x, y, header;
    float* depth;
    byte* out;
    char head[64];

    depth = ri.Hunk_AllocateTempMemory(w * h * sizeof(float));
    FBO_Bind(tr.dlightShadowFbo);
    qglPixelStorei(GL_PACK_ALIGNMENT, 4);
    qglReadPixels(0, 0, w, h, GL_DEPTH_COMPONENT, GL_FLOAT, depth);
    FBO_Bind(old);
    header = Com_sprintf(head, sizeof(head), "P5\n%d %d\n65535\n", w, h);
    out = ri.Hunk_AllocateTempMemory(header + w * h * 2);
    Com_Memcpy(out, head, header);
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int v = (int)(depth[(h - 1 - y) * w + x] * 65535.0f + 0.5f);

            v = MAX(0, MIN(v, 65535));
            i = header + (y * w + x) * 2;
            out[i] = (byte)(v >> 8);
            out[i + 1] = (byte)(v & 255);
        }
    }
    ri.FS_WriteFile("dlightshadows.pgm", out, header + w * h * 2);
    ri.Hunk_FreeTempMemory(out);
    ri.Hunk_FreeTempMemory(depth);
    ri.Printf(PRINT_ALL, "dlight shadows: atlas written to dlightshadows.pgm (%dx%d, %d texel faces)\n", w, h, dsTileSize);
    ri.Cvar_Set("r_dlightShadowsDebug", "1");
}

/*
r_dlightShadowsDebug: the atlas, raw depth (near black, far white), in the
top left corner of the screen.  The comparison is turned off for the blit.
*/
void RB_DlightShadowDebug(FBO_t* dstFbo) {
    ivec4_t box;
    int h;

    if (!r_dlightShadowsDebug || !r_dlightShadowsDebug->integer || !tr.dlightShadowImage) {
        return;
    }
    if (r_dlightShadowsDebug->integer == 2 && tr.dlightShadowFbo) {
        RB_DlightShadowDump();
    }
    h = glConfig.vidHeight * 3 / 4;
    VectorSet4(box, 0, glConfig.vidHeight - h, h * 6 / 8, h);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
    FBO_BlitFromTexture(tr.dlightShadowImage, NULL, NULL, dstFbo, box, NULL, NULL, 0);
    qglTextureParameterfEXT(tr.dlightShadowImage->texnum, GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
}
