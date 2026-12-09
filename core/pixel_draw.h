/* SPDX-License-Identifier: MPL-2.0 */
#ifndef CORE_PIXEL_DRAW_H
#define CORE_PIXEL_DRAW_H
#include "raylib.h"
#include <stdbool.h>
#include <stddef.h>
/* Rasterize in world pixels BEFORE the current camera transform. Unlike GL_LINES, every
   pixel is a 1x1 quad, so its width and stair steps scale just like point-filtered sprites.
   Rounds endpoints to integer world coordinates. Invalid/nonfinite/excessive paths draw
   nothing and return false. Maximum 65536 raster steps per segment. */
bool CoreDrawPixelLine(Vector2 start, Vector2 end, Color colour);
/* Connected segments own their start but not end pixel; corners are not alpha-blended twice. */
bool CoreDrawPixelPath(const Vector2 *points, size_t count, bool closed, Color colour);
/* Pure-CPU Floyd-Steinberg over a density field (0 none .. 255 full, width*height bytes): ink[i]
   is 255 where it puts a black pixel, else 0; 0 and 255 stay exact. The density goes in as a normal
   tilted away from a light straight ahead, through the sprite bake's soft shadow band, so it
   dithers as `sprite-baker --dither-mask` always has. No window or GL needed. False on unusable
   arguments or out of memory. */
bool PixelDitherDensity(const unsigned char *density, unsigned char *ink, int width, int height);
#endif
