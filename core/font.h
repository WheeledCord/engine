/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_FONT_H
#define CORE_FONT_H

#include "raylib.h"
#include <stdbool.h>
#include <stdint.h>

/* Compiled .font_c runtime font loader with O(log N) binary-search glyph lookup
 * and embedded white-texel single-atlas 2D batching (zero ASCII BDF parser,
 * zero forced widget chrome). */

typedef struct CoreFont
{
    Texture2D atlas;
    Rectangle whiteRec;
    int lineHeight;
    int baseSize;
    uint32_t glyphCount;
    uint32_t *codepoints;
    Rectangle *srcRects;
    Vector2 *offsets;
    float *advances;
    int32_t ascii_lut[128];
    int32_t fallback_index;
} CoreFont;

bool CoreFontLoad(CoreFont *font, const char *path);
bool CoreFontLoadDefault(CoreFont *font);
void CoreFontFree(CoreFont *font);

int CoreFontGlyphIndex(const CoreFont *font, uint32_t codepoint);
Vector2 CoreFontMeasure(const CoreFont *font, const char *utf8, float fontSize, float spacing);

void CoreFontDrawRect(const CoreFont *font, Rectangle rect, Color tint);
void CoreFontDrawNineSlice(const CoreFont *font, Texture2D tex, Rectangle src,
                           int left, int top, int right, int bottom,
                           Rectangle dst, Color tint);
void CoreFontDrawText(const CoreFont *font, const char *utf8, Vector2 pos,
                      float fontSize, float spacing, Color tint);

#endif
