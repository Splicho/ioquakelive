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
#define DSHADOW_SAMPLES 300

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

static int dsTileSize;  // texels of a face, as the atlas was made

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
    ri.Cvar_SetDescription(r_dlightShadowsProfile, "Print the GPU time of the dynamic light shadow pass over this many frames that drew one.");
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
A model the light sits in or right next to casts nothing from it.  The
test is on the model's box (in its own axes) grown by the gap.  Models out
of the light's reach are left out here too, before their surfaces are
culled six times over.
*/
qboolean R_DlightShadowSkipEntity(const trRefEntity_t* ent) {
    const float* lightOrigin = dsCurrentOrigin;
    model_t* model;
    vec3_t mins, maxs, delta, local, center;
    float gap, scale, r;
    int i;

    if (!lightOrigin) {
        return qfalse;
    }
    if (ent->e.reType != RT_MODEL) {
        return qtrue;  // sprites, beams, rails: nothing opaque
    }
    if (ent->e.renderfx & (RF_FIRST_PERSON | RF_DEPTHHACK | RF_OCCLUDED)) {
        return qtrue;
    }
    model = R_GetModelByHandle(ent->e.hModel);
    if (!model || model->type == MOD_BAD) {
        return qtrue;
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

    scale = 1.0f;
    if (ent->e.nonNormalizedAxes) {
        scale = VectorLength(ent->e.axis[0]);
        if (scale <= 0.0001f) {
            return qtrue;
        }
    }

    // out of the light's reach
    for (i = 0; i < 3; i++) {
        local[i] = 0.5f * (mins[i] + maxs[i]);
    }
    VectorCopy(ent->e.origin, center);
    for (i = 0; i < 3; i++) {
        VectorMA(center, local[i], ent->e.axis[i], center);
    }
    r = 0.5f * Distance(mins, maxs) * scale;
    if (Distance(center, lightOrigin) > dsCurrentRadius + r) {
        return qtrue;
    }

    // the light in the model's box, grown by the gap
    VectorSubtract(lightOrigin, ent->e.origin, delta);
    for (i = 0; i < 3; i++) {
        local[i] = DotProduct(delta, ent->e.axis[i]) / (scale * scale);
    }
    gap = MAX(r_dlightShadowsCasterGap->value, 0.0f) / scale;
    for (i = 0; i < 3; i++) {
        if (local[i] < mins[i] - gap || local[i] > maxs[i] + gap) {
            return qfalse;
        }
    }
    return qtrue;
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
}

void R_RenderDlightShadowMaps(const refdef_t* fd) {
    int order[MAX_DLIGHTS];
    float weight[MAX_DLIGHTS];
    int i, j, n, max, numSlots, numFaces, lastView;
    vec3_t slotOrigin[DSHADOW_MAX_LIGHTS];
    vec3_t slotBase[DSHADOW_MAX_LIGHTS];  // where the scene put it, before R_DlightShadowLift
    float slotRadius[DSHADOW_MAX_LIGHTS];
    int slotFaces[DSHADOW_MAX_LIGHTS] = {0};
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
    numFaces = 0;
    dsNumPrev = 0;
    for (j = 0; j < numSlots; j++) {
        int face;

        for (face = 0; face < 6; face++) {
            viewParms_t* p;

            if (!R_DlightFaceInView(&view, slotOrigin[j], slotRadius[j], face)) {
                continue;
            }
            p = &faceViews[numFaces++];
            Com_Memset(p, 0, sizeof(*p));
            p->viewportX = face * dsTileSize;
            p->viewportY = j * dsTileSize;
            p->viewportWidth = dsTileSize;
            p->viewportHeight = dsTileSize;
            p->targetFbo = tr.dlightShadowFbo;
            p->fovX = p->fovY = fov;
            p->zFar = slotRadius[j];
            p->zNear = near;
            p->flags = VPF_DEPTHSHADOW | VPF_NOVIEWMODEL | VPF_FARPLANEFRUSTUM | VPF_NOCUBEMAPS | VPF_DLIGHTSHADOW;
            p->dlightShadowLight = j;  // for now: the slot
            VectorCopy(slotOrigin[j], p->or.origin);
            VectorCopy(slotOrigin[j], p->pvsOrigin);
            VectorCopy(dsFaceAxes[face][0], p->or.axis[0]);
            VectorCopy(dsFaceAxes[face][1], p->or.axis[1]);
            VectorCopy(dsFaceAxes[face][2], p->or.axis[2]);
            p->dlightShadowMark = face;  // for now: which face it is
        }
        VectorCopy(slotBase[j], dsPrevOrigins[dsNumPrev]);  // a macro: no ++ inside
        dsNumPrev++;
    }
    if (!numFaces) {
        return;
    }

    lastView = numFaces - 1;
    for (i = 0; i < numFaces; i++) {
        int slot = faceViews[i].dlightShadowLight;
        int face = faceViews[i].dlightShadowMark;

        /*
        Every view of the scene takes its surfaces from one list of
        MAX_DRAWSURFS: the faces stop at half of it, whatever is left
        is the main view's.  A face not drawn reads as lit.
        */
        if (tr.refdef.numDrawSurfs >= MAX_DRAWSURFS / 2) {
            break;
        }
        faceViews[i].dlightShadowMark = (i == 0 ? 1 : 0) | (i == lastView ? 2 : 0);
        dsCurrentOrigin = slotOrigin[slot];
        dsCurrentRadius = slotRadius[slot];
        R_RenderView(&faceViews[i]);
        slotFaces[slot] |= 1 << face;
    }
    dsCurrentOrigin = NULL;
    dsLastLights = numSlots;
    if (r_dlightShadowsDebug->integer) {
        for (j = 0; j < numSlots; j++) {
            ri.Printf(PRINT_ALL, "dlight shadow %d: (%.2f %.2f %.2f) lifted (%.1f %.1f %.1f) radius %.0f faces 0x%02x\n", j, slotBase[j][0], slotBase[j][1],
                      slotBase[j][2], slotOrigin[j][0] - slotBase[j][0], slotOrigin[j][1] - slotBase[j][1], slotOrigin[j][2] - slotBase[j][2], slotRadius[j],
                      slotFaces[j]);
        }
    }
    dsLastFaces = i;

    // every light of a slot reads its faces, with its depth range
    for (i = 0; i < tr.refdef.num_dlights; i++) {
        dlight_t* dl = &tr.refdef.dlights[i];

        if (dl->shadowSlot < 0) {
            continue;
        }
        dl->shadowFaces = slotFaces[dl->shadowSlot];
        dl->shadowNear = near;
        dl->shadowFar = slotRadius[dl->shadowSlot];
        if (!dl->shadowFaces) {
            dl->shadowSlot = -1;
            continue;
        }
        // lifted with its slot: the light and its shadow from one point
        for (j = 0; j < 3; j++) {
            dl->origin[j] += slotOrigin[dl->shadowSlot][j] - slotBase[dl->shadowSlot][j];
        }
    }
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

void RB_DlightShadowViewBegin(void) {
    int i;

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
