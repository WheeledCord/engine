/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef TRENCH_CANVAS_H
#define TRENCH_CANVAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Skinless, headless-clean 2D auto-layout and reverse-Z pointer hit-testing.
 * Zero visual look opinions, zero raylib/GL dependencies: computes exact
 * rectangles, scissor clips, and pointer states in a fixed arena so games
 * (in C99 or s7 Scheme) can render any custom art, textures, shaders, or 9-slices. */

typedef struct CanvasRect
{
    float x;
    float y;
    float width;
    float height;
} CanvasRect;

typedef enum CanvasAxis
{
    CANVAS_AXIS_COLUMN = 0,
    CANVAS_AXIS_ROW = 1
} CanvasAxis;

typedef struct CanvasStyle
{
    CanvasAxis axis;
    float width;  /* >0 fixed px; 0 = fit children / grow; <0 = fraction of parent inner (-0.5f = 50%) */
    float height; /* >0 fixed px; 0 = fit children / grow; <0 = fraction of parent inner */
    float grow;   /* flex grow weight along parent axis (0 = fixed/fit) */
    float padLeft;
    float padTop;
    float padRight;
    float padBottom;
    float gap;
    float scrollX;
    float scrollY;
    int16_t zLayer;
    bool clip;
    bool interactive;
} CanvasStyle;

typedef struct CanvasInput
{
    float mouseX;
    float mouseY;
    float wheelX;
    float wheelY;
    bool mouseDown;
    bool mousePressed;
    bool mouseReleased;
} CanvasInput;

typedef uint32_t CanvasId;
typedef struct TrenchCanvas TrenchCanvas;

TrenchCanvas *CanvasCreate(size_t arenaBytes);
void CanvasDestroy(TrenchCanvas *c);

CanvasId CanvasHashStr(const char *str);
CanvasId CanvasHashU32(CanvasId seed, uint32_t value);

void CanvasBegin(TrenchCanvas *c, float screenWidth, float screenHeight, CanvasInput input);
bool CanvasBoxBegin(TrenchCanvas *c, CanvasId id, CanvasStyle style);
void CanvasBoxEnd(TrenchCanvas *c);
void CanvasEnd(TrenchCanvas *c);

CanvasRect CanvasGetRect(const TrenchCanvas *c, CanvasId id);
CanvasRect CanvasGetClip(const TrenchCanvas *c, CanvasId id);
bool CanvasHovered(const TrenchCanvas *c, CanvasId id);
bool CanvasActive(const TrenchCanvas *c, CanvasId id);
bool CanvasClicked(const TrenchCanvas *c, CanvasId id);
bool CanvasCapturesMouse(const TrenchCanvas *c);

#endif
