/*
===========================================================================
Copyright (C) 2026 ioquakelive contributors

This file is part of ioquakelive source code.

ioquakelive source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

ioquakelive source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with ioquakelive source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

/*
    Shared custom crosshair builder.

    A crosshair is described by a handful of numbers (shape, thickness, gap,
    length, colours...), turned into axis aligned rectangles here, and then
    drawn by whichever module needs it: the cgame paints it over the 3D view,
    the ui paints exactly the same geometry in the settings preview and in the
    HUD editor.  Keeping the geometry in one place is what makes the preview
    match what you get in game.

    Crosshair units are the same as screen pixels at CH_REFERENCE_WIDTH, so a
    thickness of 2 is two pixels on a 1920 wide screen, and scales up and down
    with the resolution.
*/

#ifndef __CROSSHAIR_H
#define __CROSSHAIR_H

#include "q_shared.h"

#define CH_REFERENCE_WIDTH 1920.0f

/* cg_crosshairStyle */
#define CH_STYLE_CLASSIC 0
#define CH_STYLE_CUSTOM 1

/* cg_crosshairShape */
typedef enum {
    CH_SHAPE_NONE,
    CH_SHAPE_CROSS,
    CH_SHAPE_DOT,
    CH_SHAPE_X,
    CH_SHAPE_CIRCLE,
    CH_SHAPE_SQUARE,
    CH_SHAPE_DIAMOND,
    CH_SHAPE_TRIANGLE,
    CH_SHAPE_CHEVRON,
    CH_SHAPE_ASTERISK,
    CH_SHAPE_BRACKET,
    CH_NUM_SHAPES
} chShape_t;

/* cg_crosshairSides */
#define CH_SIDE_TOP 0x1
#define CH_SIDE_RIGHT 0x2
#define CH_SIDE_BOTTOM 0x4
#define CH_SIDE_LEFT 0x8
#define CH_SIDES_ALL 0xF

/* cg_crosshairDynamic */
#define CH_DYNAMIC_MOVEMENT 0x1
#define CH_DYNAMIC_FIRING 0x2

/* draw passes; the outline is always drawn under everything else */
typedef enum {
    CH_PASS_OUTLINE,
    CH_PASS_INNER,
    CH_PASS_OUTER,
    CH_PASS_DOT,
    CH_NUM_PASSES
} chPass_t;

#define CH_MAX_RECTS 320

/* a crosshair, in crosshair units */
typedef struct {
    int shape;      /* chShape_t */
    int sides;      /* CH_SIDE_* bits */
    float thickness;
    float gap;
    float length;
    float alpha;
    int outer;      /* draw the outer lines/ring */
    float outerThickness;
    float outerGap;
    float outerLength;
    float outerAlpha;
    int dot;        /* draw a centre dot */
    float dotSize;
    float dotAlpha;
    int outline;    /* draw an outline under every element */
    float outlineThickness;
    float outlineAlpha;
    float color[3];        /* fill colour */
    float outlineColor[3]; /* outline colour */
    float extraGap;        /* dynamic crosshair gap, in crosshair units */
} chStyle_t;

/* rectangles to draw, per pass, in output units */
typedef struct {
    int count[CH_NUM_PASSES];
    float rect[CH_NUM_PASSES][CH_MAX_RECTS][4];
} chGeometry_t;

/* the cvar numbers, in the order CH_StyleFromValues expects them */
typedef enum {
    CHV_STYLE,
    CHV_SHAPE,
    CHV_SIDES,
    CHV_SCALE,
    CHV_THICKNESS,
    CHV_GAP,
    CHV_LENGTH,
    CHV_ALPHA,
    CHV_OUTER,
    CHV_OUTER_THICKNESS,
    CHV_OUTER_GAP,
    CHV_OUTER_LENGTH,
    CHV_OUTER_ALPHA,
    CHV_DOT,
    CHV_DOT_SIZE,
    CHV_DOT_ALPHA,
    CHV_OUTLINE,
    CHV_OUTLINE_THICKNESS,
    CHV_OUTLINE_ALPHA,
    CHV_USE_RGB,
    CHV_DYNAMIC,
    CHV_DYNAMIC_SIZE,
    CHV_COUNT
} chValue_t;

typedef struct {
    chGeometry_t* g;
    float cx, cy; /* centre, in output units */
    float k;      /* output units per crosshair unit */
    float step;   /* raster row height, in output units */
} chBuild_t;

static ID_INLINE float CH_Clamp(float v, float lo, float hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static ID_INLINE int CH_Round(float v) {
    return (int)floor(v + 0.5f);
}

/* "0xRRGGBB" or "0xRRGGBBAA" to 0..1 floats */
static ID_INLINE void CH_ParseRGB(const char* text, float* rgb) {
    unsigned int value = 0;

    rgb[0] = rgb[1] = rgb[2] = 1.0f;
    if (!text || !text[0]) {
        return;
    }
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text += 2;
    }
    while (*text) {
        int digit;

        if (*text >= '0' && *text <= '9') {
            digit = *text - '0';
        } else if (*text >= 'a' && *text <= 'f') {
            digit = *text - 'a' + 10;
        } else if (*text >= 'A' && *text <= 'F') {
            digit = *text - 'A' + 10;
        } else {
            break;
        }
        value = value * 16 + digit;
        text++;
    }
    rgb[0] = (float)((value >> 24) & 0xff) / 255.0f;
    rgb[1] = (float)((value >> 16) & 0xff) / 255.0f;
    rgb[2] = (float)((value >> 8) & 0xff) / 255.0f;
}

static ID_INLINE void CH_StyleFromValues(const float* v, chStyle_t* s) {
    s->shape = CH_Round(v[CHV_SHAPE]);
    if (s->shape < 0) {
        s->shape = 0;
    }
    if (s->shape >= CH_NUM_SHAPES) {
        s->shape = CH_NUM_SHAPES - 1;
    }
    s->sides = CH_Round(v[CHV_SIDES]) & CH_SIDES_ALL;
    if (!s->sides) {
        s->sides = CH_SIDES_ALL;
    }
    s->thickness = CH_Clamp(v[CHV_THICKNESS], 0.0f, 64.0f);
    s->gap = CH_Clamp(v[CHV_GAP], 0.0f, 256.0f);
    s->length = CH_Clamp(v[CHV_LENGTH], 0.0f, 256.0f);
    s->alpha = CH_Clamp(v[CHV_ALPHA], 0.0f, 1.0f);
    s->outer = v[CHV_OUTER] != 0.0f;
    s->outerThickness = CH_Clamp(v[CHV_OUTER_THICKNESS], 0.0f, 64.0f);
    s->outerGap = CH_Clamp(v[CHV_OUTER_GAP], 0.0f, 256.0f);
    s->outerLength = CH_Clamp(v[CHV_OUTER_LENGTH], 0.0f, 256.0f);
    s->outerAlpha = CH_Clamp(v[CHV_OUTER_ALPHA], 0.0f, 1.0f);
    s->dot = v[CHV_DOT] != 0.0f;
    s->dotSize = CH_Clamp(v[CHV_DOT_SIZE], 0.0f, 64.0f);
    s->dotAlpha = CH_Clamp(v[CHV_DOT_ALPHA], 0.0f, 1.0f);
    s->outline = v[CHV_OUTLINE] != 0.0f;
    s->outlineThickness = CH_Clamp(v[CHV_OUTLINE_THICKNESS], 0.0f, 32.0f);
    s->outlineAlpha = CH_Clamp(v[CHV_OUTLINE_ALPHA], 0.0f, 1.0f);
    s->color[0] = s->color[1] = s->color[2] = 1.0f;
    s->outlineColor[0] = s->outlineColor[1] = s->outlineColor[2] = 0.0f;
    s->extraGap = 0.0f;
}

static ID_INLINE void CH_Push(chGeometry_t* g, int pass, float x, float y, float w, float h) {
    float* r;

    if (pass < 0 || pass >= CH_NUM_PASSES || g->count[pass] >= CH_MAX_RECTS || w <= 0.0f || h <= 0.0f) {
        return;
    }
    r = g->rect[pass][g->count[pass]++];
    r[0] = x;
    r[1] = y;
    r[2] = w;
    r[3] = h;
}

/* fills any convex quad with horizontal spans; used for everything diagonal */
static ID_INLINE void CH_RasterQuad(chBuild_t* b, int pass, const float* qx, const float* qy) {
    float minY = qy[0], maxY = qy[0], step, row;
    int i, e;

    for (i = 1; i < 4; i++) {
        if (qy[i] < minY) {
            minY = qy[i];
        }
        if (qy[i] > maxY) {
            maxY = qy[i];
        }
    }
    if (maxY - minY < 0.01f) {
        return;
    }
    step = b->step;
    if (maxY - minY > step * 128.0f) {
        step = (maxY - minY) / 128.0f;
    }
    for (row = (float)floor(minY / step) * step; row < maxY; row += step) {
        float mid = row + step * 0.5f;
        float lo = 0.0f, hi = 0.0f;
        int found = 0;

        for (e = 0; e < 4; e++) {
            float x1 = qx[e], y1 = qy[e], x2 = qx[(e + 1) & 3], y2 = qy[(e + 1) & 3], x;

            if (!((y1 <= mid && mid < y2) || (y2 <= mid && mid < y1))) {
                continue;
            }
            x = x1 + (mid - y1) / (y2 - y1) * (x2 - x1);
            if (!found) {
                lo = hi = x;
                found = 1;
            } else if (x < lo) {
                lo = x;
            } else if (x > hi) {
                hi = x;
            }
        }
        if (found) {
            CH_Push(b->g, pass, lo, row, hi - lo, MIN(step, maxY - row));
        }
    }
}

/* a line of the given thickness between two points, both in crosshair units */
static ID_INLINE void CH_LineQuad(chBuild_t* b, int pass, float ax, float ay, float bx, float by, float thick) {
    float qx[4], qy[4], dx, dy, len, nx, ny;

    if (thick <= 0.0f) {
        return;
    }
    dx = bx - ax;
    dy = by - ay;
    len = sqrt(dx * dx + dy * dy);
    if (len < 0.0001f) {
        return;
    }
    nx = -dy / len * thick * 0.5f;
    ny = dx / len * thick * 0.5f;
    qx[0] = b->cx + (ax + nx) * b->k;
    qy[0] = b->cy + (ay + ny) * b->k;
    qx[1] = b->cx + (bx + nx) * b->k;
    qy[1] = b->cy + (by + ny) * b->k;
    qx[2] = b->cx + (bx - nx) * b->k;
    qy[2] = b->cy + (by - ny) * b->k;
    qx[3] = b->cx + (ax - nx) * b->k;
    qy[3] = b->cy + (ay - ny) * b->k;
    CH_RasterQuad(b, pass, qx, qy);
}

static ID_INLINE void CH_UnitRect(chBuild_t* b, int pass, float x, float y, float w, float h) {
    if (w <= 0.0f || h <= 0.0f) {
        return;
    }
    CH_Push(b->g, pass, b->cx + x * b->k, b->cy + y * b->k, w * b->k, h * b->k);
}

/* an annulus; radii in crosshair units, filled disc when rIn is 0 */
static ID_INLINE void CH_UnitRing(chBuild_t* b, int pass, float rIn, float rOut) {
    float step = b->step, row, minY, maxY, cx = b->cx, cy = b->cy;

    if (rOut <= 0.0f) {
        return;
    }
    if (rIn < 0.0f) {
        rIn = 0.0f;
    }
    rOut *= b->k;
    rIn *= b->k;
    minY = cy - rOut;
    maxY = cy + rOut;
    if (maxY - minY > step * 160.0f) {
        step = (maxY - minY) / 160.0f;
    }
    for (row = (float)floor(minY / step) * step; row < maxY; row += step) {
        float mid = row + step * 0.5f;
        float dy = mid - cy, hOut, hIn = 0.0f;

        if (dy <= -rOut || dy >= rOut) {
            continue;
        }
        hOut = sqrt(rOut * rOut - dy * dy);
        if (rIn > 0.0f && dy > -rIn && dy < rIn) {
            hIn = sqrt(rIn * rIn - dy * dy);
        }
        if (hIn <= 0.0f) {
            CH_Push(b->g, pass, cx - hOut, row, 2.0f * hOut, MIN(step, maxY - row));
        } else {
            CH_Push(b->g, pass, cx - hOut, row, hOut - hIn, MIN(step, maxY - row));
            CH_Push(b->g, pass, cx + hIn, row, hOut - hIn, MIN(step, maxY - row));
        }
    }
}

/*
    One element of the crosshair, in crosshair units.

    pad is how far an outline sticks out of the shape: it thickens strokes by
    2*pad and extends their free ends by pad, but leaves the radius of closed
    shapes alone so the outline covers the fill exactly.
*/
static ID_INLINE void CH_EmitShape(chBuild_t* b, int pass, int shape, int sides, float t, float g, float l,
                                   float dotSize, int drawDot, float pad) {
    float th, start, end, len, h, arm;

    th = t + 2.0f * pad;
    if (th < 0.05f) {
        th = 0.05f;
    }
    start = g - pad;
    if (start < 0.0f) {
        start = 0.0f;
    }
    end = g + l + pad;
    len = end - start;
    h = g + l;
    arm = (l > t * 2.0f ? l : t * 2.0f) + pad;

    switch (shape) {
        case CH_SHAPE_CROSS:
        case CH_SHAPE_ASTERISK:
            if (sides & CH_SIDE_TOP) {
                CH_UnitRect(b, pass, -th * 0.5f, -end, th, len);
            }
            if (sides & CH_SIDE_BOTTOM) {
                CH_UnitRect(b, pass, -th * 0.5f, start, th, len);
            }
            if (sides & CH_SIDE_LEFT) {
                CH_UnitRect(b, pass, -end, -th * 0.5f, len, th);
            }
            if (sides & CH_SIDE_RIGHT) {
                CH_UnitRect(b, pass, start, -th * 0.5f, len, th);
            }
            if (shape == CH_SHAPE_ASTERISK) {
                float a = start * 0.70710678f, z = end * 0.70710678f;

                CH_LineQuad(b, pass, a, a, z, z, th);
                CH_LineQuad(b, pass, -a, a, -z, z, th);
                CH_LineQuad(b, pass, a, -a, z, -z, th);
                CH_LineQuad(b, pass, -a, -a, -z, -z, th);
            }
            break;
        case CH_SHAPE_X: {
            float a = start * 0.70710678f, z = end * 0.70710678f;

            CH_LineQuad(b, pass, a, a, z, z, th);
            CH_LineQuad(b, pass, -a, a, -z, z, th);
            CH_LineQuad(b, pass, a, -a, z, -z, th);
            CH_LineQuad(b, pass, -a, -a, -z, -z, th);
            break;
        }
        case CH_SHAPE_CIRCLE:
            CH_UnitRing(b, pass, h - th * 0.5f, h + th * 0.5f);
            break;
        case CH_SHAPE_SQUARE: {
            int top = sides & CH_SIDE_TOP, bottom = sides & CH_SIDE_BOTTOM;
            float y0 = top ? -h - th * 0.5f : -h + th * 0.5f;
            float y1 = bottom ? h + th * 0.5f : h - th * 0.5f;

            if (top) {
                CH_UnitRect(b, pass, -h - th * 0.5f, -h - th * 0.5f, 2.0f * h + th, th);
            }
            if (bottom) {
                CH_UnitRect(b, pass, -h - th * 0.5f, h - th * 0.5f, 2.0f * h + th, th);
            }
            if (sides & CH_SIDE_LEFT) {
                CH_UnitRect(b, pass, -h - th * 0.5f, y0, th, y1 - y0);
            }
            if (sides & CH_SIDE_RIGHT) {
                CH_UnitRect(b, pass, h - th * 0.5f, y0, th, y1 - y0);
            }
            break;
        }
        case CH_SHAPE_DIAMOND:
            CH_LineQuad(b, pass, 0.0f, -h, h, 0.0f, th);
            CH_LineQuad(b, pass, h, 0.0f, 0.0f, h, th);
            CH_LineQuad(b, pass, 0.0f, h, -h, 0.0f, th);
            CH_LineQuad(b, pass, -h, 0.0f, 0.0f, -h, th);
            break;
        case CH_SHAPE_TRIANGLE: {
            float bx = h * 0.8660254f, by = h * 0.5f;

            CH_LineQuad(b, pass, 0.0f, -h, bx, by, th);
            CH_LineQuad(b, pass, bx, by, -bx, by, th);
            CH_LineQuad(b, pass, -bx, by, 0.0f, -h, th);
            break;
        }
        case CH_SHAPE_CHEVRON:
            CH_LineQuad(b, pass, -h, h * 0.55f, 0.0f, -h, th);
            CH_LineQuad(b, pass, 0.0f, -h, h, h * 0.55f, th);
            break;
        case CH_SHAPE_BRACKET:
            CH_UnitRect(b, pass, -h - th * 0.5f, -h - th * 0.5f, arm, th);
            CH_UnitRect(b, pass, -h - th * 0.5f, -h - th * 0.5f, th, arm);
            CH_UnitRect(b, pass, h + th * 0.5f - arm, -h - th * 0.5f, arm, th);
            CH_UnitRect(b, pass, h - th * 0.5f, -h - th * 0.5f, th, arm);
            CH_UnitRect(b, pass, -h - th * 0.5f, h - th * 0.5f, arm, th);
            CH_UnitRect(b, pass, -h - th * 0.5f, h + th * 0.5f - arm, th, arm);
            CH_UnitRect(b, pass, h + th * 0.5f - arm, h - th * 0.5f, arm, th);
            CH_UnitRect(b, pass, h - th * 0.5f, h + th * 0.5f - arm, th, arm);
            break;
        default:
            break;
    }

    if (drawDot) {
        float d = dotSize + 2.0f * pad;

        if (d > 0.0f) {
            CH_UnitRect(b, pass, -d * 0.5f, -d * 0.5f, d, d);
        }
    }
}

/*
    Turns a style into rectangles.

    unitScale is output units per crosshair unit (screen pixels per unit for
    the cgame), step is the raster row height in output units, and cx/cy is
    where the centre of the crosshair goes, also in output units.
*/
static ID_INLINE void CH_Build(const chStyle_t* s, float unitScale, float step, float cx, float cy, chGeometry_t* g) {
    chBuild_t b;
    float gap, outerGap, dotSize, o;
    int i, sides, drawDot;

    for (i = 0; i < CH_NUM_PASSES; i++) {
        g->count[i] = 0;
    }
    if (s->shape <= CH_SHAPE_NONE || s->shape >= CH_NUM_SHAPES || unitScale <= 0.0f) {
        return;
    }

    b.g = g;
    b.cx = cx;
    b.cy = cy;
    b.k = unitScale;
    b.step = step > 0.0f ? step : 1.0f;

    sides = s->sides & CH_SIDES_ALL;
    if (!sides) {
        sides = CH_SIDES_ALL;
    }
    gap = s->gap + s->extraGap;
    outerGap = s->outerGap + s->extraGap;
    dotSize = s->dotSize;
    if (s->shape == CH_SHAPE_DOT && dotSize < 0.5f) {
        dotSize = s->thickness * 2.0f;
    }
    drawDot = (s->dot || s->shape == CH_SHAPE_DOT) ? 1 : 0;
    o = (s->outline && s->outlineThickness > 0.0f) ? s->outlineThickness : 0.0f;

    if (o > 0.0f) {
        CH_EmitShape(&b, CH_PASS_OUTLINE, s->shape, sides, s->thickness, gap, s->length, dotSize, drawDot, o);
    }
    CH_EmitShape(&b, CH_PASS_INNER, s->shape, sides, s->thickness, gap, s->length, dotSize, drawDot, 0.0f);

    if (s->outer && s->shape != CH_SHAPE_DOT && s->outerThickness > 0.0f && s->outerLength > 0.0f) {
        CH_EmitShape(&b, CH_PASS_OUTER, s->shape, sides, s->outerThickness, outerGap, s->outerLength, dotSize, 0, o);
    }
}

#endif /* __CROSSHAIR_H */
