// SPDX-License-Identifier: GPL-2.0-or-later
// Native adaptation of jcStani's ++ four-vertex shading (COPYING.plusplus.txt).
// Retain ioQuakeLive's Q_rsqrt approximation and truncation of light channels.
// GL2 computes these attributes on the GPU. Other architectures keep scalar C.
#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#define PP_SHADING_SSE2
#include <emmintrin.h>

static ID_INLINE void PP_LoadXYZ(const vec4_t *v, __m128 *x, __m128 *y, __m128 *z) {
    __m128 w = _mm_loadu_ps(v[3]);
    *x = _mm_loadu_ps(v[0]);
    *y = _mm_loadu_ps(v[1]);
    *z = _mm_loadu_ps(v[2]);
    _MM_TRANSPOSE4_PS(*x, *y, *z, w);
}

static ID_INLINE __m128 PP_Dot(__m128 x, __m128 y, __m128 z, __m128 a, __m128 b, __m128 c) {
    return _mm_add_ps(_mm_add_ps(_mm_mul_ps(x, a), _mm_mul_ps(y, b)), _mm_mul_ps(z, c));
}

static int RB_PPEnvironment(float *st) {
    const __m128 eyeX = _mm_set1_ps(backEnd.or.viewOrigin[0]);
    const __m128 eyeY = _mm_set1_ps(backEnd.or.viewOrigin[1]);
    const __m128 eyeZ = _mm_set1_ps(backEnd.or.viewOrigin[2]);
    const __m128 half = _mm_set1_ps(0.5f);
    int i;
    for (i = 0; i + 4 <= tess.numVertexes; i += 4) {
        __m128 x, y, z, nx, ny, nz, length2, r, d, s, t;
        PP_LoadXYZ(tess.xyz + i, &x, &y, &z);
        x = _mm_sub_ps(eyeX, x);
        y = _mm_sub_ps(eyeY, y);
        z = _mm_sub_ps(eyeZ, z);
        length2 = PP_Dot(x, y, z, x, y, z);
        r = _mm_castsi128_ps(_mm_sub_epi32(_mm_set1_epi32(0x5f3759df),
                                           _mm_srli_epi32(_mm_castps_si128(length2), 1)));
        r = _mm_mul_ps(r, _mm_sub_ps(_mm_set1_ps(1.5f),
                           _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(half, length2), r), r)));
        x = _mm_mul_ps(x, r);
        y = _mm_mul_ps(y, r);
        z = _mm_mul_ps(z, r);
        PP_LoadXYZ(tess.normal + i, &nx, &ny, &nz);
        d = PP_Dot(nx, ny, nz, x, y, z);
        d = _mm_add_ps(d, d);
        s = _mm_add_ps(half, _mm_mul_ps(half, _mm_sub_ps(_mm_mul_ps(ny, d), y)));
        t = _mm_sub_ps(half, _mm_mul_ps(half, _mm_sub_ps(_mm_mul_ps(nz, d), z)));
        _mm_storeu_ps(st + 2*i, _mm_unpacklo_ps(s, t));
        _mm_storeu_ps(st + 2*i + 4, _mm_unpackhi_ps(s, t));
    }
    return i;
}

static ID_INLINE __m128i PP_Channel(__m128 incoming, float ambient, float directed) {
    __m128 value = _mm_add_ps(_mm_set1_ps(ambient), _mm_mul_ps(incoming, _mm_set1_ps(directed)));
    return _mm_and_si128(_mm_cvttps_epi32(_mm_min_ps(value, _mm_set1_ps(255))), _mm_set1_epi32(255));
}

static int RB_PPDiffuse(unsigned char *colors) {
    const trRefEntity_t *ent = backEnd.currentEntity;
    const __m128 lx = _mm_set1_ps(ent->lightDir[0]);
    const __m128 ly = _mm_set1_ps(ent->lightDir[1]);
    const __m128 lz = _mm_set1_ps(ent->lightDir[2]);
    const __m128i ambient = _mm_set1_epi32(ent->ambientLightInt);
    int i;
    for (i = 0; i + 4 <= tess.numVertexes; i += 4) {
        __m128 x, y, z, incoming;
        __m128i red, green, blue, rgba, lit;
        PP_LoadXYZ(tess.normal + i, &x, &y, &z);
        incoming = PP_Dot(x, y, z, lx, ly, lz);
        red = PP_Channel(incoming, ent->ambientLight[0], ent->directedLight[0]);
        green = PP_Channel(incoming, ent->ambientLight[1], ent->directedLight[1]);
        blue = PP_Channel(incoming, ent->ambientLight[2], ent->directedLight[2]);
        rgba = _mm_or_si128(_mm_or_si128(red, _mm_slli_epi32(green, 8)),
                            _mm_or_si128(_mm_slli_epi32(blue, 16), _mm_set1_epi32(-16777216)));
        lit = _mm_castps_si128(_mm_cmpgt_ps(incoming, _mm_setzero_ps()));
        rgba = _mm_or_si128(_mm_and_si128(lit, rgba), _mm_andnot_si128(lit, ambient));
        _mm_storeu_si128((__m128i *)(colors + 4*i), rgba);
    }
    return i;
}
#endif
