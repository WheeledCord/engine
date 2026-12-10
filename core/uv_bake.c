/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "uv_bake.h"
#include "rlgl.h"
#include <config.h> /* raylib build configuration: material map array size */
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

bool CoreBakeMeshUV(Mesh mesh, Material material, RenderTexture target, Matrix transform)
{
    if (!mesh.vertexCount || !mesh.texcoords || !material.shader.id || !target.id)
        return false;
    BeginTextureMode(target);
    // The layout is flat and triangles overlap in UV only where the unwrap made them: a depth test
    // would drop the later one for reasons that have nothing to do with the surface. Culling has to
    // go for the same reason -- a bake has no camera, so whether a triangle winds toward one is not
    // a fact about the surface, and a back-facing patch of the layout would come out empty.
    rlDisableDepthTest();
    rlDisableBackfaceCulling();
    // Blending has to go too, and for a sharper reason than the other two: a bake stores what the
    // material computed, and the default blend multiplies colour by alpha on the way in. A surface
    // map that carries height in alpha would come out with its colour scaled by its own height.
    rlDisableColorBlend();
    DrawMesh(mesh, material, transform);
    rlEnableColorBlend();
    rlEnableBackfaceCulling();
    rlEnableDepthTest();
    EndTextureMode();
    return true;
}
/* One ring of growth, shared by the two dilation entry points. Returns how many texels it filled,
   so the caller that must not stop early can tell when there is nothing left to do. */
static int DilateRing(Color *pixels, Color *previous, int w, int h)
{
    int filled = 0;
    memcpy(previous, pixels, (size_t)w * (size_t)h * sizeof *previous);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            if (previous[y * w + x].a)
                continue; // already surface
            int r = 0, g = 0, b = 0, a = 0, found = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                {
                    int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                        continue;
                    Color n = previous[ny * w + nx];
                    if (!n.a)
                        continue;
                    r += n.r;
                    g += n.g;
                    b += n.b;
                    a += n.a;
                    found++;
                }
            if (!found)
                continue;
            pixels[y * w + x] = (Color){(unsigned char)(r / found), (unsigned char)(g / found),
                                        (unsigned char)(b / found), (unsigned char)(a / found)};
            filled++;
        }
    return filled;
}

bool CoreDilateUVSeams(Image *image, int rings)
{
    if (!image || !image->data || image->format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
        return false;
    int w = image->width, h = image->height;
    if (w <= 0 || h <= 0 || (size_t)w > (size_t)INT_MAX / (size_t)h ||
        (size_t)w > SIZE_MAX / (size_t)h / 4u)
        return false;
    if (rings <= 0)
        return true;
    Color *pixels = (Color *)image->data;
    Color *previous = malloc((size_t)w * (size_t)h * sizeof *previous);
    if (!previous)
        return false;
    for (int ring = 0; ring < rings; ring++)
        DilateRing(pixels, previous, w, h);
    free(previous);
    return true;
}

bool CoreFillUVBackground(Image *image)
{
    if (!image || !image->data || image->format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
        return false;
    int w = image->width, h = image->height;
    if (w <= 0 || h <= 0 || (size_t)w > (size_t)INT_MAX / (size_t)h ||
        (size_t)w > SIZE_MAX / (size_t)h / sizeof(Color))
        return false;
    size_t count = (size_t)w * (size_t)h;
    if (count > SIZE_MAX / sizeof(int))
        return false;
    Color *pixels = (Color *)image->data;
    int *queue = malloc(count * sizeof *queue);
    Color *ringColors = malloc(count * sizeof *ringColors);
    unsigned char *state = calloc(count, 1);
    if (!queue || !ringColors || !state)
    {
        free(queue);
        free(ringColors);
        free(state);
        return false;
    }
    for (size_t i = 0; i < count; i++)
        if (pixels[i].a)
            state[i] = 2u;
    size_t head = 0, tail = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            if (state[idx] != 2u)
                continue;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                {
                    int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                        continue;
                    size_t n = (size_t)ny * (size_t)w + (size_t)nx;
                    if (state[n] == 0u)
                    {
                        state[n] = 1u;
                        queue[tail++] = (int)n;
                    }
                }
        }
    size_t total = 0;
    while (head < tail)
    {
        size_t ringEnd = tail;
        for (size_t i = head; i < ringEnd; i++)
        {
            int p = queue[i];
            int x = p % w, y = p / w;
            int r = 0, g = 0, b = 0, a = 0, found = 0;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                {
                    int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                        continue;
                    size_t n = (size_t)ny * (size_t)w + (size_t)nx;
                    if (state[n] == 2u)
                    {
                        Color c = pixels[n];
                        r += c.r;
                        g += c.g;
                        b += c.b;
                        a += c.a;
                        found++;
                    }
                    else if (state[n] == 0u)
                    {
                        state[n] = 1u;
                        queue[tail++] = (int)n;
                    }
                }
            ringColors[i] = found > 0
                                ? (Color){(unsigned char)(r / found), (unsigned char)(g / found),
                                          (unsigned char)(b / found), (unsigned char)(a / found)}
                                : (Color){0};
        }
        for (size_t i = head; i < ringEnd; i++)
        {
            int p = queue[i];
            pixels[p] = ringColors[i];
            state[p] = 2u;
        }
        total += ringEnd - head;
        head = ringEnd;
    }
    free(queue);
    free(ringColors);
    free(state);
    return total > 0;
}
