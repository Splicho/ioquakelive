// SPDX-License-Identifier: GPL-2.0-or-later
// Cache freshly interpolated local-space vertices only. Shading, transforms,
// indices and deformations still run for every instance. Only the back end
// accesses these slots, and registration resets them before model memory reuse.
#define PP_POSE_SLOTS 256
#define PP_POSE_VERTS 512
#ifdef PP_POSE_GL2
typedef mdvSurface_t ppSurface_t;
#else
typedef md3Surface_t ppSurface_t;
#endif

typedef struct {
    const ppSurface_t *surface;
    int frame, oldFrame, count;
    uint32_t lerp;
} ppPoseKey_t;

typedef struct {
    vec4_t xyz[PP_POSE_VERTS];
#ifdef PP_POSE_GL2
    int16_t normal[PP_POSE_VERTS][4];
    int16_t tangent[PP_POSE_VERTS][4];
#else
    vec4_t normal[PP_POSE_VERTS];
#endif
} ppPose_t;

static cvar_t *ppMeshCache;
static ppPoseKey_t ppKeys[PP_POSE_SLOTS];
// Separate keys keep these pages untouched when the cache is disabled.
static ppPose_t ppPoses[PP_POSE_SLOTS];

void R_PPResetPoses(void) {
    ppMeshCache = ri.Cvar_Get("pp_meshCache", "0", CVAR_ARCHIVE);
    Com_Memset(ppKeys, 0, sizeof(ppKeys));
}

static void RB_PPLerpMesh(ppSurface_t *surface, float backlerp) {
    int n = surface->numVerts;
    int first = tess.numVertexes;
    int frame, oldFrame;
    uint32_t lerp, hash;
    ppPoseKey_t *key;
    ppPose_t *pose;

    if (!ppMeshCache->integer || n < 1 || n > PP_POSE_VERTS) {
        LerpMeshVertexes(surface, backlerp);
        return;
    }
    frame = backEnd.currentEntity->e.frame;
    oldFrame = backEnd.currentEntity->e.oldframe;
    Com_Memcpy(&lerp, &backlerp, sizeof(lerp));
    hash = (uint32_t)((uintptr_t)surface >> 4) * 2654435761u;
    hash ^= (uint32_t)frame * 40503u ^ (uint32_t)oldFrame * 9973u ^ lerp;
    hash = (hash ^ (hash >> 16)) % PP_POSE_SLOTS;
    key = &ppKeys[hash];
    pose = &ppPoses[hash];

    if (key->surface == surface && key->frame == frame && key->oldFrame == oldFrame &&
        key->count == n && key->lerp == lerp) {
        Com_Memcpy(tess.xyz[first], pose->xyz, sizeof(pose->xyz[0]) * n);
        Com_Memcpy(tess.normal[first], pose->normal, sizeof(pose->normal[0]) * n);
#ifdef PP_POSE_GL2
        Com_Memcpy(tess.tangent[first], pose->tangent, sizeof(pose->tangent[0]) * n);
#endif
        return;
    }

    LerpMeshVertexes(surface, backlerp);
    Com_Memcpy(pose->xyz, tess.xyz[first], sizeof(pose->xyz[0]) * n);
    Com_Memcpy(pose->normal, tess.normal[first], sizeof(pose->normal[0]) * n);
#ifdef PP_POSE_GL2
    Com_Memcpy(pose->tangent, tess.tangent[first], sizeof(pose->tangent[0]) * n);
#endif
    key->surface = surface;
    key->frame = frame;
    key->oldFrame = oldFrame;
    key->count = n;
    key->lerp = lerp;
}
