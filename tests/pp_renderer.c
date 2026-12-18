// SPDX-License-Identifier: GPL-2.0-or-later
// Link just the actual CPU vertex routines. No graphics device required.
// From the repository root on x86-64 Linux, run each variant with
// cc -DARCH_STRING='"x86_64"' -O3 -ffunction-sections -fdata-sections
//    -Wl,--gc-sections tests/pp_renderer.c code/qcommon/q_math.c -lm -o pp_renderer
// Add -DPP_BENCH for CPU kernel timings with SSE2. These are not game FPS.
// Default is Vulkan. Add -DTEST_GL1 for the legacy OpenGL renderer.
// For GL2 add -DTEST_GL2 -Icode/SDL3/include code/renderergl2/tr_extramath.c.
#define USE_RENDERER_DLOPEN
#if defined(TEST_GL2)
#include "../code/renderergl2/tr_surface.c"
#elif defined(TEST_GL1)
#include "../code/renderergl1/tr_surface.c"
#include "../code/renderergl1/tr_shade_calc.c"
#else
#define USE_VULKAN_API
#define GLIMP_EXTERNAL_QGL
#include "../code/renderervk/tr_surface.c"
#include "../code/renderervk/tr_shade_calc.c"
#endif

#include <assert.h>
#include <stdio.h>

refimport_t ri;
trGlobals_t tr;
backEndState_t backEnd;
shaderCommands_t tess;
static trRefEntity_t entity;
static cvar_t setting;

static cvar_t *GetSetting(const char *name, const char *value, int flags) {
    (void)name;
    (void)value;
    (void)flags;
    return &setting;
}

enum { VERTS = PP_POSE_VERTS + 1 };
static struct {
    ppSurface_t surface;
#ifdef TEST_GL2
    mdvVertex_t verts[2 * VERTS];
#else
    short verts[2 * VERTS][4];
#endif
} mesh;

static void PreparePose(int n, int offset) {
    int i;
    mesh.surface.numVerts = n;
#ifdef TEST_GL2
    mesh.surface.verts = mesh.verts;
    for (i = 0; i < 2 * n; ++i) {
        mesh.verts[i].xyz[0] = i + offset;
        mesh.verts[i].normal[2] = 1024 + i;
        mesh.verts[i].tangent[2] = 2048 + i;
        mesh.verts[i].tangent[3] = 1;
    }
#else
    mesh.surface.ofsXyzNormals = (byte *)mesh.verts - (byte *)&mesh.surface;
    for (i = 0; i < 2 * n; ++i) {
        mesh.verts[i][0] = i + offset;
        mesh.verts[i][3] = i;
    }
#endif
}

// Use different output offsets to exercise appending to an existing batch.
static void ComparePose(int n, int offset, float lerp) {
    int i;
    PreparePose(n, offset);
    tess.numVertexes = 0;
    LerpMeshVertexes(&mesh.surface, lerp);
    tess.numVertexes = n;
    RB_PPLerpMesh(&mesh.surface, lerp);
    for (i = 0; i < n; ++i) {
        assert(!memcmp(tess.xyz[i], tess.xyz[i+n], 3 * sizeof(float)));
        assert(!memcmp(tess.normal[i], tess.normal[i+n], sizeof(tess.normal[i])));
#ifdef TEST_GL2
        assert(!memcmp(tess.tangent[i], tess.tangent[i+n], sizeof(tess.tangent[i])));
#endif
    }
}

#ifdef PP_SHADING_SSE2
cvar_t *ppSimd = &setting;
static void CompareShading(void) {
    float coords[2][2 * VERTS];
    byte colors[2][4 * VERTS];
    int i, n, mode;

    VectorSet(entity.lightDir, 0.36f, -0.48f, 0.8f);
    VectorSet(entity.ambientLight, 12, 42, 24);
    entity.ambientLightInt = 0xff182a0c;
    VectorSet(entity.directedLight, 310, 260, 117);
    for (i = 0; i < VERTS; ++i) {
        VectorSet(tess.xyz[i], i * 0.3f, i * i * 0.001f, i % 13);
        VectorSet(tess.normal[i], 0.6f * cosf(i), 0.6f * sinf(i), (i & 1) ? -0.8f : 0.8f);
    }
    // Zero length eye vector at vertex zero. Check all four scalar tail sizes.
    for (n = 0; n <= VERTS; ++n) {
        tess.numVertexes = n;
        for (mode = 0; mode < 2; ++mode) {
            setting.integer = mode;
            memset(colors[mode], 0x5a, sizeof(colors[mode]));
            memset(coords[mode], 0x5a, sizeof(coords[mode]));
            RB_CalcEnvironmentTexCoords(coords[mode]);
            RB_CalcDiffuseColor(colors[mode]);
        }
        for (i = 0; i < n * 2; ++i)
            assert(fabsf(coords[0][i] - coords[1][i]) < 0.00001f);
        // Fused multiply-adds can move the truncated result by one level.
        for (i = 0; i < n * 4; ++i)
            assert(abs(colors[0][i] - colors[1][i]) <= 1);
        for (i = n * 4; i < sizeof(colors[1]); ++i) assert(colors[1][i] == 0x5a);
        for (i = n * 2 * sizeof(float); i < sizeof(coords[1]); ++i)
            assert(((byte *)coords[1])[i] == 0x5a);
    }
    puts("++ SSE2 lighting and environment coordinates passed");
}
#endif

#if defined(PP_BENCH) && defined(PP_SHADING_SSE2)
#include <time.h>

// Compare identical input across both modes. The pose loop deliberately
// repeats an identical key, giving the best case for mesh reuse.
static void Benchmark(void) {
    static void (*volatile env)(float *) = RB_CalcEnvironmentTexCoords;
    static void (*volatile diff)(byte *) = RB_CalcDiffuseColor;
    static void (*volatile pose)(ppSurface_t *, float) = RB_PPLerpMesh;
    float coords[2 * VERTS];
    byte colors[4 * VERTS];
    int i, run, count = 120000;
    double ms = 1000.0 / CLOCKS_PER_SEC;
    clock_t start, a, b, end;

    puts("120000 batches of 403 vertices, CPU milliseconds");
    for (run = 0; run < 6; ++run) {
        setting.integer = run & 1;
        tess.numVertexes = 403;
        start = clock();
        for (i = 0; i < count; ++i) env(coords);
        a = clock();
        for (i = 0; i < count; ++i) diff(colors);
        b = clock();
        entity.e.frame = 0;
        PreparePose(403, 57);
        for (i = 0; i < count; ++i) pose(&mesh.surface, 0.5f);
        end = clock();
        printf("++ %s   environment %.2f   diffuse %.2f   repeated pose %.2f\n",
               setting.integer ? "on " : "off", ms * (a-start), ms * (b-a), ms * (end-b));
    }
}
#endif

int main(void) {
    int i;
    for (i = 0; i < FUNCTABLE_SIZE; ++i) tr.sinTable[i] = sin(i * 6.283185307 / FUNCTABLE_SIZE);
    backEnd.currentEntity = &entity;
    entity.e.oldframe = 1;
    ri.Cvar_Get = GetSetting;
    R_PPResetPoses();
    setting.integer = 1;
    ComparePose(90, 1, 0);
    // Same key and address, different data. A real hit must return the old pose.
    PreparePose(90, 56);
    RB_PPLerpMesh(&mesh.surface, 0);
    assert(tess.xyz[90][0] == tess.xyz[0][0]);
    R_PPResetPoses();
    ComparePose(90, 56, 0);
    ComparePose(90, 56, 0.5f);
    ComparePose(90, 56, 0.5f);
    ComparePose(90, 56, 0.75f);
    entity.e.frame = 1;
    ComparePose(90, 56, 0);
    ComparePose(PP_POSE_VERTS, 24, 0.5f);
    ComparePose(PP_POSE_VERTS, 24, 0.5f);
    ComparePose(VERTS, 85, 0.5f);
    ComparePose(VERTS, 102, 0.5f);
    setting.integer = 0;
    ComparePose(PP_POSE_VERTS, 19, 0.5f);
    puts("++ CPU mesh pose reuse, invalidation and bypass passed");
#ifdef PP_SHADING_SSE2
    CompareShading();
#ifdef PP_BENCH
    Benchmark();
#endif
#endif
    return 0;
}
