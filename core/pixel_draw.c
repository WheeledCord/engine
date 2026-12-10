/* SPDX-License-Identifier: MPL-2.0 */
#include "pixel_draw.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool Valid(Vector2 a, Vector2 b)
{
    return isfinite(a.x) && isfinite(a.y) && isfinite(b.x) && isfinite(b.y) &&
           fabsf(a.x)<8388608 && fabsf(a.y)<8388608 && fabsf(b.x)<8388608 && fabsf(b.y)<8388608 &&
           fabsf(a.x-b.x)<65536 && fabsf(a.y-b.y)<65536;
}
static void Segment(Vector2 a, Vector2 b, bool end, Color colour)
{
    int x=(int)roundf(a.x),y=(int)roundf(a.y),tx=(int)roundf(b.x),ty=(int)roundf(b.y);
    int dx=abs(tx-x),dy=-abs(ty-y),sx=x<tx?1:-1,sy=y<ty?1:-1,error=dx+dy;
    /* Horizontal run merging: consecutive emitted pixels on one row become a single
       DrawRectangle. Runs are maximal in emission order and cover exactly the same pixel
       centres as the per-pixel quads they replace (axis-aligned integer geometry), so coverage,
       draw order and cross-segment double-draws are pixel-identical. The terminal pixel is
       still owned only when end is set: segments own their start, not their end, and only the
       last segment of an open path gets end. */
    int runX=x,runY=y,runW=0;
    for (;;)
    {
        bool last=(x==tx && y==ty);
        if (last && !end) break;
        if (runW && (y!=runY || x!=runX+runW*sx))
        {
            DrawRectangle(sx>0?runX:runX-runW+1,runY,runW,1,colour);
            runW=0;
        }
        if (!runW) { runX=x; runY=y; }
        runW++;
        if (last) break;
        int twice=2*error;
        if (twice>=dy) { error+=dy; x+=sx; }
        if (twice<=dx) { error+=dx; y+=sy; }
    }
    if (runW) DrawRectangle(sx>0?runX:runX-runW+1,runY,runW,1,colour);
}
bool CoreDrawPixelLine(Vector2 a, Vector2 b, Color colour)
{
    if (!Valid(a,b)) return false;
    Segment(a,b,true,colour);
    return true;
}
bool CoreDrawPixelPath(const Vector2 *points, size_t count, bool closed, Color colour)
{
    if (!points || count<2 || count>65536) return false;
    size_t segments=closed?count:count-1;
    for (size_t i=0;i<segments;i++) if (!Valid(points[i],points[(i+1)%count])) return false;
    for (size_t i=0;i<segments;i++) Segment(points[i],points[(i+1)%count],!closed && i==segments-1,colour);
    return true;
}
/* The density dither the sprite bake and the iso fog share, on plain bytes and with no raylib or
   GL call: the same Floyd-Steinberg the bake's DitherFrame runs, specialised to a light straight
   ahead (0,0,1) and the soft shadow band .25 .. .75 (the highlight band 2 .. 3 can never fire on a
   unit normal). The density becomes a normal exactly as the bake quantises it into its byte
   buffer, so the band thresholds land on the same pixels. */
bool PixelDitherDensity(const unsigned char *density, unsigned char *ink, int width, int height)
{
    if (!density || !ink || width < 1 || height < 1)
        return false;
    /* Widen before adding the halo: width+2 in int would overflow for width > INT_MAX-2. */
    if ((size_t)width > SIZE_MAX / (size_t)height ||
        (size_t)width > SIZE_MAX / 2u / sizeof(float) - 2u)
        return false;
    float density_lut[256];
    unsigned char mode_lut[256];
    float ny = 128.0f / 255.0f * 2.0f - 1.0f;
    for (int d = 0; d < 256; d++)
    {
        float z = d == 0 ? 0.0f : d == 255 ? -1.0f : -(.25f + .5f * (float)d / 255.0f);
        float nx = (unsigned char)roundf((sqrtf(fmaxf(0.0f, 1.0f - z * z)) * .5f + .5f) * 255.0f) / 255.0f * 2.0f - 1.0f;
        float nz = (unsigned char)roundf((z * .5f + .5f) * 255.0f) / 255.0f * 2.0f - 1.0f;
        float length = sqrtf(nx * nx + ny * ny + nz * nz);
        float dotL = length != 0.0f ? nz * (1.0f / length) : nz;
        if (-dotL >= .75f)
        {
            mode_lut[d] = d > 0 ? 2u : 0u;
            density_lut[d] = 0.0f;
        }
        else if (-dotL >= .25f)
        {
            float v = (-dotL - .25f) / (.75f - .25f);
            density_lut[d] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
            mode_lut[d] = d > 0 ? 1u : 0u;
        }
        else
        {
            mode_lut[d] = d == 255 ? 2u : 0u;
            density_lut[d] = 0.0f;
        }
    }
    size_t stride = (size_t)width + 2u;
    float *rows = calloc(2u * stride, sizeof *rows);
    if (!rows)
        return false;
    float *cur = rows;
    float *nxt = rows + stride;
    for (int y = 0; y < height; y++)
    {
        size_t rowBase = (size_t)y * (size_t)width;
        for (int x = 0; x < width; x++)
        {
            size_t i = rowBase + (size_t)x;
            unsigned char d = density[i];
            unsigned char mode = mode_lut[d];
            if (mode == 1u)
            {
                float old = density_lut[d] + cur[x + 1];
                int q = old >= .5f ? 1 : 0;
                float e = old - (float)q;
                cur[x + 2] += e * (7.0f / 16.0f);
                nxt[x] += e * (3.0f / 16.0f);
                nxt[x + 1] += e * (5.0f / 16.0f);
                nxt[x + 2] += e * (1.0f / 16.0f);
                ink[i] = q ? 255u : 0u;
            }
            else
                ink[i] = mode == 2u ? 255u : 0u;
        }
        float *tmp = cur;
        cur = nxt;
        nxt = tmp;
        memset(nxt, 0, stride * sizeof *nxt);
    }
    free(rows);
    return true;
}
