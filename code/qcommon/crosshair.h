/*
===========================================================================
Copyright (C) 2026 Quake Zero contributors

This file is part of Quake Zero source code.

Quake Zero source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake Zero source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake Zero source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/
#ifndef __CROSSHAIR_H
#define __CROSSHAIR_H

#include "q_shared.h"

#define CH_REFERENCE_WIDTH 1920.0f

#define CH_STYLE_CLASSIC 0
#define CH_STYLE_CUSTOM 1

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

#define CH_SIDE_TOP 0x1
#define CH_SIDE_RIGHT 0x2
#define CH_SIDE_BOTTOM 0x4
#define CH_SIDE_LEFT 0x8
#define CH_SIDES_ALL 0xF

#define CH_DYNAMIC_MOVEMENT 0x1
#define CH_DYNAMIC_FIRING 0x2

typedef enum {
    CH_PASS_OUTLINE,
    CH_PASS_INNER,
    CH_PASS_OUTER,
    CH_PASS_DOT,
    CH_NUM_PASSES
} chPass_t;

#define CH_MAX_RECTS 320

typedef struct {
    int shape;
    int sides;
    float thickness;
    float gap;
    float length;
    float lengthV;
    int inner;
    float alpha;
    int outer;
    float outerThickness;
    float outerGap;
    float outerLength;
    float outerLengthV;
    float outerAlpha;
    int dot;
    float dotSize;
    float dotAlpha;
    int outline;
    float outlineThickness;
    float outlineAlpha;
    float color[3];
    float outlineColor[3];
    float extraGap;
} chStyle_t;

typedef struct {
    int count[CH_NUM_PASSES];
    float rect[CH_NUM_PASSES][CH_MAX_RECTS][4];
} chGeometry_t;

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
    CHV_INNER,
    CHV_VERTICAL,
    CHV_VERTICAL_LENGTH,
    CHV_OUTER_VERTICAL,
    CHV_OUTER_VERTICAL_LENGTH,
    CHV_COUNT
} chValue_t;

typedef struct {
    chGeometry_t* g;
    float cx, cy;
    float k;
    float step;
    int snap;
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
    s->lengthV = v[CHV_VERTICAL] != 0.0f ? CH_Clamp(v[CHV_VERTICAL_LENGTH], 0.0f, 256.0f) : s->length;
    s->inner = v[CHV_INNER] != 0.0f;
    s->alpha = CH_Clamp(v[CHV_ALPHA], 0.0f, 1.0f);
    s->outer = v[CHV_OUTER] != 0.0f;
    s->outerThickness = CH_Clamp(v[CHV_OUTER_THICKNESS], 0.0f, 64.0f);
    s->outerGap = CH_Clamp(v[CHV_OUTER_GAP], 0.0f, 256.0f);
    s->outerLength = CH_Clamp(v[CHV_OUTER_LENGTH], 0.0f, 256.0f);
    s->outerLengthV = v[CHV_OUTER_VERTICAL] != 0.0f ? CH_Clamp(v[CHV_OUTER_VERTICAL_LENGTH], 0.0f, 256.0f) : s->outerLength;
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
    float x0, y0, x1, y1;

    if (w <= 0.0f || h <= 0.0f) {
        return;
    }
    x0 = b->cx + x * b->k;
    y0 = b->cy + y * b->k;
    x1 = x0 + w * b->k;
    y1 = y0 + h * b->k;
    if (b->snap) {
        x0 = (float)floor(x0 + 0.5f);
        y0 = (float)floor(y0 + 0.5f);
        x1 = (float)floor(x1 + 0.5f);
        y1 = (float)floor(y1 + 0.5f);
    }
    CH_Push(b->g, pass, x0, y0, x1 - x0, y1 - y0);
}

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

static ID_INLINE void CH_EmitShape(chBuild_t* b, int pass, int shape, int sides, float t, float g, float l, float lv,
                                   float dotSize, int drawDot, float pad) {
    float th, start, end, len, endV, lenV, h, arm;

    th = t + 2.0f * pad;
    if (th < 0.05f) {
        th = 0.05f;
    }
    start = g - pad;
    if (start < 0.0f && !b->snap) {
        start = 0.0f;
    }
    end = g + l + pad;
    len = end - start;
    endV = g + lv + pad;
    lenV = endV - start;
    h = g + l;
    arm = (l > t * 2.0f ? l : t * 2.0f) + pad;

    switch (shape) {
        case CH_SHAPE_CROSS:
        case CH_SHAPE_ASTERISK:
            if ((sides & CH_SIDE_TOP) && lv > 0.0f) {
                CH_UnitRect(b, pass, -th * 0.5f, -endV, th, lenV);
            }
            if ((sides & CH_SIDE_BOTTOM) && lv > 0.0f) {
                CH_UnitRect(b, pass, -th * 0.5f, start, th, lenV);
            }
            if ((sides & CH_SIDE_LEFT) && l > 0.0f) {
                CH_UnitRect(b, pass, -end, -th * 0.5f, len, th);
            }
            if ((sides & CH_SIDE_RIGHT) && l > 0.0f) {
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
            CH_UnitRect(b, pass == CH_PASS_INNER ? CH_PASS_DOT : pass, -d * 0.5f, -d * 0.5f, d, d);
        }
    }
}

static ID_INLINE void CH_BuildEx(const chStyle_t* s, float unitScale, float step, float cx, float cy, int snap,
                                 chGeometry_t* g) {
    chBuild_t b;
    float gap, outerGap, dotSize, o;
    int i, sides, drawDot, lineShape;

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
    b.snap = snap;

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

    lineShape = s->inner ? s->shape : CH_SHAPE_NONE;
    if (o > 0.0f) {
        CH_EmitShape(&b, CH_PASS_OUTLINE, lineShape, sides, s->thickness, gap, s->length, s->lengthV, dotSize, drawDot, o);
    }
    CH_EmitShape(&b, CH_PASS_INNER, lineShape, sides, s->thickness, gap, s->length, s->lengthV, dotSize, drawDot, 0.0f);

    if (s->outer && s->shape != CH_SHAPE_DOT && s->outerThickness > 0.0f &&
        (s->outerLength > 0.0f || s->outerLengthV > 0.0f)) {
        if (o > 0.0f) {
            CH_EmitShape(&b, CH_PASS_OUTLINE, s->shape, sides, s->outerThickness, outerGap, s->outerLength,
                         s->outerLengthV, dotSize, 0, o);
        }
        CH_EmitShape(&b, CH_PASS_OUTER, s->shape, sides, s->outerThickness, outerGap, s->outerLength, s->outerLengthV,
                     dotSize, 0, 0.0f);
    }
}

static ID_INLINE void CH_Build(const chStyle_t* s, float unitScale, float step, float cx, float cy, chGeometry_t* g) {
    CH_BuildEx(s, unitScale, step, cx, cy, 0, g);
}

static ID_INLINE float CH_Pixels(float v, float scale, float minimum) {
    float p = (float)floor(v * scale + 0.5f);

    if (v > 0.0f && p < minimum) {
        p = minimum;
    }
    return p > 0.0f ? p : 0.0f;
}

static ID_INLINE int CH_AxisShape(int shape) {
    return shape == CH_SHAPE_CROSS || shape == CH_SHAPE_DOT || shape == CH_SHAPE_SQUARE || shape == CH_SHAPE_BRACKET;
}

static ID_INLINE void CH_BuildPixels(const chStyle_t* s, float unitScale, float cx, float cy, chGeometry_t* g) {
    chStyle_t p;
    float center;

    if (!CH_AxisShape(s->shape)) {
        CH_BuildEx(s, unitScale, 1.0f, cx, cy, 0, g);
        return;
    }
    p = *s;
    p.thickness = CH_Pixels(s->thickness, unitScale, 1.0f);
    p.gap = CH_Pixels(s->gap + s->extraGap, unitScale, 0.0f);
    p.length = CH_Pixels(s->length, unitScale, 1.0f);
    p.lengthV = CH_Pixels(s->lengthV, unitScale, 1.0f);
    p.outerThickness = CH_Pixels(s->outerThickness, unitScale, 1.0f);
    p.outerGap = CH_Pixels(s->outerGap + s->extraGap, unitScale, 0.0f);
    p.outerLength = CH_Pixels(s->outerLength, unitScale, 1.0f);
    p.outerLengthV = CH_Pixels(s->outerLengthV, unitScale, 1.0f);
    p.dotSize = CH_Pixels(s->dotSize, unitScale, 1.0f);
    p.outlineThickness = CH_Pixels(s->outlineThickness, unitScale, 1.0f);
    p.extraGap = 0.0f;
    if (s->shape == CH_SHAPE_DOT && p.dotSize < 0.5f) {
        p.dotSize = p.thickness * 2.0f;
    }
    if (((int)p.dotSize & 1) != ((int)p.thickness & 1)) {
        p.dotSize += 1.0f;
    }
    if (((int)p.outerThickness & 1) != ((int)p.thickness & 1)) {
        p.outerThickness += 1.0f;
    }
    center = ((int)p.thickness & 1) ? 0.5f : 0.0f;
    if (s->shape == CH_SHAPE_CROSS && center > 0.0f) {
        p.gap = p.gap > 0.0f ? p.gap + 0.5f : -0.5f;
        p.outerGap = p.outerGap > 0.0f ? p.outerGap + 0.5f : -0.5f;
    }
    CH_BuildEx(&p, 1.0f, 1.0f, (float)floor(cx) + center, (float)floor(cy) + center, 1, g);
}

#endif
