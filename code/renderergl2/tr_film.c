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

// Film look.
//
// One full screen pass at the end of the scene post processing chain: colour
// grading, a 3D LUT, sharpening, vignette, grain and chromatic aberration.  It
// runs on the 3D view only, before the bloom and before the HUD is drawn, so
// text and icons stay untouched.

#include "tr_local.h"


// True unless v is NaN or infinite. Tested on the bits: the engine builds with
// -ffast-math, which lets the compiler drop isfinite() and NaN comparisons.
static qboolean LutFinite(float v) {
    unsigned int u;

    Com_Memcpy(&u, &v, sizeof(u));
    return ((u >> 23) & 0xff) != 0xff;
}

// A LUT position in 0..1; NaN and infinities become 0.
static float LutUnit(float v) {
    if (!LutFinite(v))
        return 0.0f;
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

// Lattice cell for a position in 0..1, always within 0 .. size - 2.
static int LutCell(float pos, int size) {
    int i = (int)pos;

    return i < 0 ? 0 : (i > size - 2 ? size - 2 : i);
}

void R_LoadImage(const char* name, byte** pic, int* width, int* height, GLenum* picFormat, int* numMips);
image_t* R_CreateImage2(const char* name, byte* pic, int width, int height, GLenum picFormat, int numMips, imgType_t type, imgFlags_t flags, int internalFormat);

cvar_t* r_film;
cvar_t* r_filmContrast;
cvar_t* r_filmSaturation;
cvar_t* r_filmTint;
cvar_t* r_filmSharpen;
cvar_t* r_filmVignette;
cvar_t* r_filmGrain;
cvar_t* r_filmAberration;
cvar_t* r_filmGrainSize;
cvar_t* r_filmLut;
cvar_t* r_filmLutStrength;
cvar_t* r_filmLutPerMap;

static void R_FilmLutReload_f(void);

/*
===============================================================================

3D colour lookup tables

A LUT maps every input colour to an output colour through an N x N x N lattice
of samples.  The GL path here is OpenGL 2 class (and GLES), where 3D textures
are not loaded, so the lattice goes into an ordinary 2D texture: one N x N
tile per blue slice, red across and green down, the tiles laid out in a near
square grid.  The shader filters bilinearly inside two neighbouring slices and
blends them by hand, which is plain trilinear interpolation.

===============================================================================
*/

#define LUT_MIN_SIZE 2
#define LUT_MAX_SIZE 65  // Resolve exports up to 65, a level 8 HALD is 64
#define LUT_CACHE 8

typedef struct {
    int size;  // lattice points per axis
    image_t* image;
} filmLutTex_t;

static struct {
    filmLutTex_t cache[LUT_CACHE];  // one texture per lattice size, reused
    int numCache;

    image_t* image;  // the LUT in use, NULL for none
    int size;
    int cols;  // tiles per row in the texture

    char loaded[MAX_QPATH];  // file in use (or that failed), "" for none
    int lutMod, perMapMod, filmMod;
    char map[MAX_QPATH];  // map the choice was made for, "" for none
    qboolean forceReload;
    } lut;

void R_FilmLutReset(void) {
    Com_Memset(&lut, 0, sizeof(lut));
    lut.lutMod = lut.perMapMod = lut.filmMod = -1;
}

static void R_FilmLutReload_f(void) {
    lut.forceReload = qtrue;
}

static int LutCols(int size) {
    int cols = (int)ceil(sqrt((double)size));

    return cols < 1 ? 1 : cols;
}

// Uploads a size^3 lattice of RGB floats (red fastest, then green, then blue)
// and makes it the LUT in use.
static qboolean LutUpload(const float* rgb, int size, const char* name) {
    int cols = LutCols(size);
    int rows = (size + cols - 1) / cols;
    int width = cols * size, height = rows * size;
    qboolean wide = !qglesMajorVersion;  // 16 bit texels where the API has them
    int texel = wide ? 8 : 4;
    byte* pic;
    image_t* image = NULL;
    int i, r, g, b;

    if (width > glConfig.maxTextureSize || height > glConfig.maxTextureSize) {
        ri.Printf(PRINT_WARNING, "LUT %s: %i points per axis needs a %ix%i texture, more than this GPU allows\n", name, size, width, height);
        return qfalse;
    }

    pic = ri.Hunk_AllocateTempMemory(width * height * texel);
    Com_Memset(pic, 0, width * height * texel);

    for (b = 0; b < size; b++) {
        int ox = (b % cols) * size, oy = (b / cols) * size;

        for (g = 0; g < size; g++) {
            for (r = 0; r < size; r++) {
                const float* in = rgb + 3 * (r + size * (g + size * b));
                int p = (ox + r) + (oy + g) * width;

                for (i = 0; i < 3; i++) {
                    float v = LutUnit(in[i]);

                    if (wide)
                        ((unsigned short*)pic)[p * 4 + i] = (unsigned short)(v * 65535.0f + 0.5f);
                    else
                        pic[p * 4 + i] = (byte)(v * 255.0f + 0.5f);
                }
                if (wide)
                    ((unsigned short*)pic)[p * 4 + 3] = 65535;
                else
                    pic[p * 4 + 3] = 255;
            }
        }
    }

    // Textures cannot be freed one by one, so keep one per lattice size and
    // overwrite it when another LUT of that size comes along.
    for (i = 0; i < lut.numCache; i++) {
        if (lut.cache[i].size == size) {
            image = lut.cache[i].image;
            R_UpdateSubImage(image, pic, 0, 0, width, height, wide ? GL_RGBA16 : GL_RGBA8);
            break;
        }
    }

    if (!image) {
        if (lut.numCache == LUT_CACHE) {
            ri.Printf(PRINT_WARNING, "LUT %s: too many LUT sizes in use, vid_restart to free them\n", name);
            ri.Hunk_FreeTempMemory(pic);
            return qfalse;
        }

        image = R_CreateImage2(va("*filmLut%i", size), pic, width, height, wide ? GL_RGBA16 : GL_RGBA8, 0, IMGTYPE_COLORALPHA,
                               IMGFLAG_CLAMPTOEDGE | IMGFLAG_NO_COMPRESSION | IMGFLAG_NOLIGHTSCALE, wide ? GL_RGBA16 : GL_RGBA8);
        lut.cache[lut.numCache].size = size;
        lut.cache[lut.numCache].image = image;
        lut.numCache++;
    }

    ri.Hunk_FreeTempMemory(pic);

    lut.image = image;
    lut.size = size;
    lut.cols = cols;

    return qtrue;
}

// Trilinear lookup into a lattice, for resampling on load.
static void LutSample(const float* rgb, int size, const vec3_t in, vec3_t out) {
    float p[3], f[3];
    int i0[3], i1[3], c, k;

    for (k = 0; k < 3; k++) {
        p[k] = LutUnit(in[k]) * (size - 1);
        i0[k] = LutCell(p[k], size);
        f[k] = p[k] - i0[k];
        i1[k] = i0[k] + 1;
    }

    for (c = 0; c < 3; c++) {
#define L(r, g, b) rgb[3 * ((r) + size * ((g) + size * (b))) + c]
        float c00 = L(i0[0], i0[1], i0[2]) * (1 - f[0]) + L(i1[0], i0[1], i0[2]) * f[0];
        float c10 = L(i0[0], i1[1], i0[2]) * (1 - f[0]) + L(i1[0], i1[1], i0[2]) * f[0];
        float c01 = L(i0[0], i0[1], i1[2]) * (1 - f[0]) + L(i1[0], i0[1], i1[2]) * f[0];
        float c11 = L(i0[0], i1[1], i1[2]) * (1 - f[0]) + L(i1[0], i1[1], i1[2]) * f[0];
#undef L
        out[c] = (c00 * (1 - f[1]) + c10 * f[1]) * (1 - f[2]) + (c01 * (1 - f[1]) + c11 * f[1]) * f[2];
    }
}

// Reads an Adobe / DaVinci Resolve .cube file: a 3D LUT, or a 1D LUT that is
// turned into a 3D one.  Returns a size^3 lattice from ri.Malloc.
static float* LutParseCube(const char* name, const char* text, int* outSize) {
    int size3 = 0, size1 = 0, count = 0, expected = 0;
    vec3_t dmin = {0, 0, 0}, dmax = {1, 1, 1};
    float* data = NULL;
    const char* p = text;
    int line = 0;

    while (*p) {
        char buf[256];
        const char* end = p;
        int len;

        while (*end && *end != '\n' && *end != '\r')
            end++;
        len = end - p;
        if (len > (int)sizeof(buf) - 1)
            len = sizeof(buf) - 1;
        Com_Memcpy(buf, p, len);
        buf[len] = '\0';
        p = end;
        while (*p == '\n' || *p == '\r')
            p++;
        line++;

        {
            char* s = buf;

            while (*s == ' ' || *s == '\t')
                s++;
            if (!*s || *s == '#')
                continue;

            if ((*s >= '0' && *s <= '9') || *s == '-' || *s == '+' || *s == '.') {
                float v[3];

                if (!expected) {
                    ri.Printf(PRINT_WARNING, "LUT %s: data before LUT_3D_SIZE or LUT_1D_SIZE\n", name);
                    goto fail;
                }
                if (sscanf(s, "%f %f %f", &v[0], &v[1], &v[2]) != 3 || !LutFinite(v[0]) || !LutFinite(v[1]) || !LutFinite(v[2])) {
                    ri.Printf(PRINT_WARNING, "LUT %s: bad line %i\n", name, line);
                    goto fail;
                }
                if (count >= expected) {
                    ri.Printf(PRINT_WARNING, "LUT %s: more entries than its size says\n", name);
                    goto fail;
                }
                VectorCopy(v, data + 3 * count);
                count++;
            } else if (!Q_stricmpn(s, "LUT_3D_SIZE", 11) || !Q_stricmpn(s, "LUT_1D_SIZE", 11)) {
                int n = atoi(s + 11);
                qboolean is3d = s[4] == '3';

                if (data || n < LUT_MIN_SIZE || n > (is3d ? LUT_MAX_SIZE : 65536)) {
                    ri.Printf(PRINT_WARNING, "LUT %s: bad or repeated size on line %i\n", name, line);
                    goto fail;
                }
                if (is3d)
                    size3 = n, expected = n * n * n;
                else
                    size1 = n, expected = n;
                data = malloc(expected * 3 * sizeof(float));
            } else if (!Q_stricmpn(s, "DOMAIN_MIN", 10)) {
                sscanf(s + 10, "%f %f %f", &dmin[0], &dmin[1], &dmin[2]);
            } else if (!Q_stricmpn(s, "DOMAIN_MAX", 10)) {
                sscanf(s + 10, "%f %f %f", &dmax[0], &dmax[1], &dmax[2]);
            } else if (!Q_stricmpn(s, "LUT_3D_INPUT_RANGE", 18) || !Q_stricmpn(s, "LUT_1D_INPUT_RANGE", 18)) {
                float lo = 0, hi = 1;

                sscanf(s + 18, "%f %f", &lo, &hi);
                VectorSet(dmin, lo, lo, lo);
                VectorSet(dmax, hi, hi, hi);
            }
            // TITLE and anything unknown is ignored, as the format asks.
        }
    }

    if (!data || count != expected) {
        ri.Printf(PRINT_WARNING, "LUT %s: has %i entries, expected %i\n", name, count, expected);
        goto fail;
    }

    {
        qboolean domain = dmin[0] != 0 || dmin[1] != 0 || dmin[2] != 0 || dmax[0] != 1 || dmax[1] != 1 || dmax[2] != 1;
        int k;

        for (k = 0; k < 3; k++) {
            // files can come from any pk3, servers' included: reject NaN, infinities and empty ranges
            if (!LutFinite(dmin[k]) || !LutFinite(dmax[k]) || !LutFinite(dmax[k] - dmin[k]) || !(dmax[k] > dmin[k])) {
                ri.Printf(PRINT_WARNING, "LUT %s: bad DOMAIN_MIN/DOMAIN_MAX\n", name);
                goto fail;
            }
        }

        if (size1) {
            // Expand a 1D LUT (one curve per channel) into a 33 point lattice.
            int n = 33, r, g, b;
            float* cube = malloc(n * n * n * 3 * sizeof(float));

            for (b = 0; b < n; b++)
                for (g = 0; g < n; g++)
                    for (r = 0; r < n; r++) {
                        int idx[3] = {r, g, b};

                        for (k = 0; k < 3; k++) {
                            float x = (idx[k] / (float)(n - 1) - dmin[k]) / (dmax[k] - dmin[k]);
                            float pos = LutUnit(x) * (size1 - 1);
                            int i0 = LutCell(pos, size1);
                            float f = pos - i0;

                            cube[3 * (r + n * (g + n * b)) + k] = data[3 * i0 + k] * (1 - f) + data[3 * (i0 + 1) + k] * f;
                        }
                    }
            free(data);
            *outSize = n;
            return cube;
        }

        if (domain) {
            // The lattice spans another input range; resample it onto 0..1.
            int n = size3, r, g, b;
            float* cube = malloc(n * n * n * 3 * sizeof(float));

            for (b = 0; b < n; b++)
                for (g = 0; g < n; g++)
                    for (r = 0; r < n; r++) {
                        vec3_t in;
                        int idx[3] = {r, g, b};

                        for (k = 0; k < 3; k++)
                            in[k] = (idx[k] / (float)(n - 1) - dmin[k]) / (dmax[k] - dmin[k]);
                        LutSample(data, n, in, cube + 3 * (r + n * (g + n * b)));
                    }
            free(data);
            data = cube;
        }
    }

    *outSize = size3;
    return data;

fail:
    if (data)
        free(data);
    return NULL;
}

// Reads a LUT stored as an image: a HALD image (level L: L^3 x L^3 pixels,
// an L^2 lattice in raster order) or a horizontal strip of N x N tiles
// (N*N x N pixels, blue slices left to right, green down), as Unreal uses.
static float* LutParseImage(const char* name, int* outSize) {
    byte* pic;
    int width, height, numMips, size = 0, cols = 0, level, r, g, b;
    GLenum picFormat;
    float* data;

    R_LoadImage(name, &pic, &width, &height, &picFormat, &numMips);
    if (!pic) {
        return NULL;
    }
    if (picFormat != GL_RGBA8) {
        ri.Printf(PRINT_WARNING, "LUT %s: compressed images cannot be LUTs\n", name);
        ri.Free(pic);
        return NULL;
    }

    for (level = 2; level <= 8; level++) {
        if (width == height && width == level * level * level) {
            size = level * level;
            break;
        }
    }

    if (!size) {
        if (width == height * height) {
            // Horizontal strip: blue slices left to right.
            size = height;
            cols = size;
        } else {
            ri.Printf(PRINT_WARNING, "LUT %s: %ix%i is neither a HALD image nor an N*N x N strip\n", name, width, height);
            ri.Free(pic);
            return NULL;
        }
    }

    if (size < LUT_MIN_SIZE || size > LUT_MAX_SIZE) {
        ri.Printf(PRINT_WARNING, "LUT %s: unsupported size %i\n", name, size);
        ri.Free(pic);
        return NULL;
    }

    data = malloc(size * size * size * 3 * sizeof(float));
    for (b = 0; b < size; b++)
        for (g = 0; g < size; g++)
            for (r = 0; r < size; r++) {
                int idx = r + size * (g + size * b);
                int px = cols ? (b % cols) * size + r + ((b / cols) * size + g) * width : idx;
                const byte* in = pic + px * 4;
                float* out = data + 3 * idx;

                out[0] = in[0] / 255.0f;
                out[1] = in[1] / 255.0f;
                out[2] = in[2] / 255.0f;
            }

    ri.Free(pic);
    *outSize = size;
    return data;
}

// True if a game file exists anywhere in the search path, pk3s included
// (ri.FS_FileExists only looks in the home directory).
static qboolean LutExists(const char* name) {
    return ri.FS_ReadFile(name, NULL) > 0;
}

static qboolean LutLoad(const char* name) {
    float* data = NULL;
    int size = 0;
    qboolean ok;

    if (!Q_stricmp(COM_GetExtension(name), "cube")) {
        void* text;
        long len = ri.FS_ReadFile(name, &text);

        if (len <= 0 || !text) {
            ri.Printf(PRINT_WARNING, "LUT %s: file not found\n", name);
            return qfalse;
        }
        data = LutParseCube(name, (const char*)text, &size);
        ri.FS_FreeFile(text);
    } else {
        data = LutParseImage(name, &size);
        if (!data && !LutExists(name))
            ri.Printf(PRINT_WARNING, "LUT %s: file not found\n", name);
    }

    if (!data) {
        return qfalse;
    }

    ok = LutUpload(data, size, name);
    free(data);

    if (ok) {
        ri.Printf(PRINT_DEVELOPER, "LUT %s: %i points per axis\n", name, size);
    }
    return ok;
}

// Turns a LUT name into a game file: "filmic" -> luts/filmic.cube (or .png,
// .tga), "my/look.cube" stays as it is.  Returns qfalse if nothing exists.
static qboolean LutFind(const char* value, char* out, int outSize) {
    static const char* exts[] = {"cube", "png", "tga"};
    char base[MAX_QPATH];
    int i;

    if (!value[0]) {
        return qfalse;
    }

    if (strchr(value, '/') || strchr(value, '\\'))
        Q_strncpyz(base, value, sizeof(base));
    else
        Com_sprintf(base, sizeof(base), "luts/%s", value);

    if (COM_GetExtension(base)[0]) {
        Q_strncpyz(out, base, outSize);
        return LutExists(out);
    }

    for (i = 0; i < ARRAY_LEN(exts); i++) {
        Com_sprintf(out, outSize, "%s.%s", base, exts[i]);
        if (LutExists(out))
            return qtrue;
    }

    // Report the .cube name if nothing is there.
    Com_sprintf(out, outSize, "%s.cube", base);
    return qfalse;
}

/* r_effectsStatus: the LUT file in use, NULL for none */
const char* R_FilmLutInUse(void) {
    return lut.image ? lut.loaded : NULL;
}

/*
Called once a frame from the front end.  Works out which LUT should be in use
(the per map one if allowed and present, else r_filmLut) and loads it when
that changes.  The file system is only searched when a cvar or the map
changes, so this is free in the steady state.
*/
void R_FilmUpdateLut(void) {
    char wanted[MAX_QPATH];
    const char* map = tr.world ? tr.world->baseName : "";
    qboolean found = qfalse;

    if (!r_film->integer || !tr.filmShader.program) {
        return;
    }

    if (r_filmLut->modificationCount == lut.lutMod && r_filmLutPerMap->modificationCount == lut.perMapMod &&
        r_film->modificationCount == lut.filmMod && !Q_stricmp(map, lut.map) && !lut.forceReload) {
        return;
    }
    lut.lutMod = r_filmLut->modificationCount;
    lut.perMapMod = r_filmLutPerMap->modificationCount;
    lut.filmMod = r_film->modificationCount;
    Q_strncpyz(lut.map, map, sizeof(lut.map));

    wanted[0] = '\0';
    if (r_filmLutPerMap->integer && tr.world) {
        found = LutFind(va("luts/maps/%s", tr.world->baseName), wanted, sizeof(wanted));
    }
    if (!found) {
        found = LutFind(r_filmLut->string, wanted, sizeof(wanted));
        if (!found && r_filmLut->string[0]) {
            ri.Printf(PRINT_WARNING, "LUT %s: file not found\n", wanted);
        }
    }
    if (!found) {
        wanted[0] = '\0';
    }

    if (!lut.forceReload && !Q_stricmp(wanted, lut.loaded)) {
        return;
    }
    lut.forceReload = qfalse;

    Q_strncpyz(lut.loaded, wanted, sizeof(lut.loaded));
    lut.image = NULL;
    lut.size = 0;

    if (wanted[0] && LutLoad(wanted)) {
        ri.Printf(PRINT_ALL, "Film look LUT: %s\n", wanted);
    }
}

void R_FilmInit(void) {
    r_film = ri.Cvar_Get("r_film", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_film, "Film look over the 3D view: grading, sharpening, vignette, grain and chromatic aberration.\n0 off, 1 always, 2 only while a demo is playing.\nIf it was 0 when the renderer started, enabling it needs one vid_restart.");

    r_filmContrast = ri.Cvar_Get("r_filmContrast", "0.25", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmContrast, "Film look contrast, 0 to 1. Deepens shadows and lifts highlights along an S curve.");

    r_filmSaturation = ri.Cvar_Get("r_filmSaturation", "1.0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmSaturation, "Film look saturation, 0 to 2. 1 leaves colours alone, 0 is black and white.");

    r_filmTint = ri.Cvar_Get("r_filmTint", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmTint, "Film look split toning, 0 to 1. Cools the shadows and warms the highlights.");

    r_filmSharpen = ri.Cvar_Get("r_filmSharpen", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmSharpen, "Film look sharpening, 0 to 1. Counters the softness of antialiasing and bloom.");

    r_filmVignette = ri.Cvar_Get("r_filmVignette", "0.3", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmVignette, "Film look vignette, 0 to 1. Darkens the corners of the view.");

    r_filmGrain = ri.Cvar_Get("r_filmGrain", "0.2", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmGrain, "Film look grain, 0 to 1.");

    r_filmGrainSize = ri.Cvar_Get("r_filmGrainSize", "1.5", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmGrainSize, "Film look grain size in pixels, 1 to 4. Larger values look like faster, coarser film stock.");

    r_filmAberration = ri.Cvar_Get("r_filmAberration", "0", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmAberration, "Film look chromatic aberration, 0 to 1. Splits colours towards the corners of the view.");

    r_filmLut = ri.Cvar_Get("r_filmLut", "", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmLut, "Film look colour lookup table (3D LUT). Empty for none.\n"
                                      "A bare name such as \"filmic\" loads luts/filmic.cube (or .png); a path loads that file.\n"
                                      "Reads Adobe/Resolve .cube files and PNG/TGA HALD or strip images. Takes effect at once.");

    r_filmLutStrength = ri.Cvar_Get("r_filmLutStrength", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmLutStrength, "Film look LUT strength, 0 to 1. Blends between the image without and with the LUT.");

    r_filmLutPerMap = ri.Cvar_Get("r_filmLutPerMap", "1", CVAR_ARCHIVE);
    ri.Cvar_SetDescription(r_filmLutPerMap, "Film look per map LUT. When 1 and luts/maps/<mapname>.cube (or .png) exists, it replaces r_filmLut on that map.");

    ri.Cmd_AddCommand("filmLutReload", R_FilmLutReload_f);

    // A renderer restart deletes every texture, so forget the old ones.
    R_FilmLutReset();
}

/*
The film pass sees the image before the last colour step: the overbright
multiply (x2 by default), r_gamma and r_contrast, done either by the colour
correction pass or by the hardware gamma ramp.  A LUT is made against what
reaches the screen (a screenshot, a recorded video), so the shader takes the
image to that space, applies the LUT there and comes back.  These are the
parameters of that last step: x gamma exponent, y scale, z contrast.
*/
static void FilmDisplayTransform(vec4_t out) {
    float gamma = 1.0f, scale = 1.0f, contrast = 1.0f;

    if (r_colorCorrectActive->integer && tr.renderFbo) {
        gamma = r_gamma->value > 0.0f && !web_browserActive->integer ? 1.0f / r_gamma->value : 1.0f;
        scale = MAX(2.0f * r_overBrightBits->integer, 1.0f);
        contrast = web_browserActive->integer ? 1.0f : r_contrast->value;
    } else if (glConfig.deviceSupportsGamma) {
        gamma = r_gamma->value > 0.0f ? 1.0f / r_gamma->value : 1.0f;
        scale = (float)(1 << tr.overbrightBits);
    }

    VectorSet4(out, gamma, scale, MAX(contrast, 0.01f), 0.0f);
}

/*
The film look over fbo's box.  With a destination other than fbo (dst, its
dstBox) the result is drawn straight there, saving the copy back and the
copy to it; returns qtrue then, else the caller still copies fbo to dst.
*/
qboolean RB_Film(FBO_t* fbo, ivec4_t box, FBO_t* dst, ivec4_t dstBox) {
    static qboolean warned = qfalse;
    vec4_t grade, lens, viewInfo, lutInfo, display;

    if (!R_EffectActive(r_film)) {
        return qfalse;
    }

    // The shader and the scratch target only exist when the film look was
    // enabled while the renderer started.
    if (!fbo || !tr.screenScratchFbo || !tr.filmShader.program) {
        if (!warned) {
            ri.Printf(PRINT_WARNING, "r_film needs a vid_restart to take effect\n");
            warned = qtrue;
        }
        return qfalse;
    }

    if (box[2] <= 0 || box[3] <= 0) {
        return qfalse;
    }

    VectorSet4(grade,
               Com_Clamp(0.0f, 2.0f, r_filmSaturation->value),
               Com_Clamp(0.0f, 1.0f, r_filmContrast->value),
               Com_Clamp(0.0f, 1.0f, r_filmTint->value),
               Com_Clamp(0.0f, 1.0f, r_filmSharpen->value));
    VectorSet4(lens,
               Com_Clamp(0.0f, 1.0f, r_filmVignette->value),
               Com_Clamp(0.0f, 1.0f, r_filmGrain->value),
               Com_Clamp(0.0f, 1.0f, r_filmAberration->value),
               Com_Clamp(1.0f, 4.0f, r_filmGrainSize->value));

    VectorSet4(lutInfo, lut.size, lut.cols, lut.image ? Com_Clamp(0.0f, 1.0f, r_filmLutStrength->value) : 0.0f, 0.0f);

    if (grade[0] == 1.0f && grade[1] == 0.0f && grade[2] == 0.0f && grade[3] == 0.0f &&
        lens[0] == 0.0f && lens[1] == 0.0f && lens[2] == 0.0f && lutInfo[2] == 0.0f) {
        return qfalse;
    }

    if (lutInfo[2] > 0.0f) {
        GL_BindToTMU(lut.image, TB_LEVELSMAP);
        FilmDisplayTransform(display);
        GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMDISPLAY, display);
    }

    VectorSet4(viewInfo,
               box[0] / (float)fbo->width, box[1] / (float)fbo->height,
               fbo->width / (float)box[2], fbo->height / (float)box[3]);

    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_VIEWINFO, viewInfo);
    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMGRADE, grade);
    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMLENS, lens);
    GLSL_SetUniformVec4(&tr.filmShader, UNIFORM_FILMLUT, lutInfo);
    GLSL_SetUniformFloat(&tr.filmShader, UNIFORM_TIME, (float)fmod(backEnd.refdef.floatTime, 16.0));

    if (dst && dst != fbo && dstBox && dstBox[2] > 0 && dstBox[3] > 0) {
        // the image goes on to another target anyway: draw it there
        FBO_Blit(fbo, box, NULL, dst, dstBox, &tr.filmShader, NULL, 0);
        return qtrue;
    }

    // A texture cannot be read and written in one pass, so go through the
    // scratch target and copy the result back, as the tone mapper does.
    FBO_Blit(fbo, box, NULL, tr.screenScratchFbo, box, &tr.filmShader, NULL, 0);
    FBO_FastBlit(tr.screenScratchFbo, box, fbo, box, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    return qfalse;
}
