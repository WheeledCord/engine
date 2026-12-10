/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "canvas.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Skinless auto-layout and reverse-Z pointer hit-testing, 100% headless C99. One fixed arena is
 * allocated at create time and bump-reset every CanvasBegin: nothing between CanvasBegin and
 * CanvasEnd ever calls malloc. Boxes live in a preorder array inside the arena (submission order
 * = draw order), linked into their parent's child list. Layout is three passes over that array:
 * definite sizes top-down, fit-children sizes bottom-up, then final sizes, positions and clips
 * top-down again. The finished frame is indexed by an open-addressed hash table, also in the
 * arena, so rectangle and pointer-state queries are O(1). */

#define CANVAS_DEFAULT_ARENA ((size_t)65536)
#define CANVAS_NONE UINT32_MAX
/* Boxes are appended in small fixed chunks so even a tiny arena holds a root and a few boxes,
   and a growing frame never copies (or strands) a doubled array. Chunk pointers live on the
   canvas; the box bytes live in the arena. */
#define CANVAS_CHUNK_BOXES 8u
#define CANVAS_MAX_CHUNKS 512u

typedef struct CanvasBox
{
    CanvasId id;
    uint32_t parent;
    uint32_t firstChild, lastChild, nextSibling;
    uint32_t childCount;
    CanvasStyle style;
    CanvasRect rect; /* final position and size, written by CanvasEnd */
    CanvasRect clip; /* final scissor rectangle: the inherited clip intersected with this rect */
    CanvasRect passClip; /* what descendants inherit: this clip when clipping, else the parent's */
    bool defW, defH; /* pass 1: size is definite (fixed, or percentage of a definite parent) */
    float baseW, baseH; /* pass 1 definite value, else pass 2 fit-children value */
} CanvasBox;

typedef struct CanvasSlot
{
    CanvasId id; /* 0 = empty; CanvasHashStr never returns 0 */
    uint32_t box;
} CanvasSlot;

struct TrenchCanvas
{
    unsigned char *arena;
    size_t arenaBytes;
    size_t used;
    CanvasBox *chunks[CANVAS_MAX_CHUNKS]; /* preorder box storage, chunked in the arena */
    uint32_t chunkCount;
    uint32_t boxCount;
    uint32_t current; /* innermost open box */
    uint32_t failedDepth; /* overflowed CanvasBoxBegin calls awaiting their CanvasBoxEnd */
    bool begun;
    float screenW, screenH;
    CanvasInput input;
    CanvasSlot *index; /* open-addressed id -> box table in the arena; NULL = linear fallback */
    uint32_t indexMask;
    CanvasId hoveredId, activeId, clickedId; /* activeId persists across frames */
};

/* ---- arena ------------------------------------------------------------------------------------ */
static void *ArenaAlloc(TrenchCanvas *c, size_t bytes)
{
    size_t at = (c->used + 7u) & ~(size_t)7u;
    if (bytes > c->arenaBytes || at > c->arenaBytes - bytes)
        return NULL;
    c->used = at + bytes;
    return c->arena + at;
}

static CanvasBox *BoxAt(const TrenchCanvas *c, uint32_t index)
{
    return c->chunks[index / CANVAS_CHUNK_BOXES] + (index % CANVAS_CHUNK_BOXES);
}

static bool ReserveBoxes(TrenchCanvas *c)
{
    if (c->boxCount < c->chunkCount * CANVAS_CHUNK_BOXES)
        return true;
    if (c->chunkCount >= CANVAS_MAX_CHUNKS)
        return false;
    CanvasBox *chunk = (CanvasBox *)ArenaAlloc(c, (size_t)CANVAS_CHUNK_BOXES * sizeof(CanvasBox));
    if (!chunk)
        return false;
    c->chunks[c->chunkCount++] = chunk;
    return true;
}

/* ---- hashing ---------------------------------------------------------------------------------- */
CanvasId CanvasHashStr(const char *str)
{
    uint32_t h = 2166136261u;
    if (str)
        for (const unsigned char *p = (const unsigned char *)str; *p; p++)
        {
            h ^= *p;
            h *= 16777619u;
        }
    return h ? h : 1u;
}

CanvasId CanvasHashU32(CanvasId seed, uint32_t value)
{
    uint32_t h = seed ? seed : 2166136261u;
    for (int i = 0; i < 4; i++)
    {
        h ^= (value >> (i * 8)) & 0xFFu;
        h *= 16777619u;
    }
    return h ? h : 1u;
}

/* ---- lifecycle -------------------------------------------------------------------------------- */
TrenchCanvas *CanvasCreate(size_t arenaBytes)
{
    TrenchCanvas *c = (TrenchCanvas *)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->arenaBytes = arenaBytes ? arenaBytes : CANVAS_DEFAULT_ARENA;
    c->arena = (unsigned char *)malloc(c->arenaBytes);
    if (!c->arena)
    {
        free(c);
        return NULL;
    }
    return c;
}

void CanvasDestroy(TrenchCanvas *c)
{
    if (!c)
        return;
    free(c->arena);
    free(c);
}

void CanvasBegin(TrenchCanvas *c, float screenWidth, float screenHeight, CanvasInput input)
{
    if (!c)
        return;
    c->used = 0;
    c->chunkCount = 0;
    c->boxCount = 0;
    c->current = CANVAS_NONE;
    c->failedDepth = 0;
    c->index = NULL;
    c->indexMask = 0;
    c->hoveredId = c->clickedId = 0;
    c->screenW = (isfinite(screenWidth) && screenWidth > 0.0f) ? screenWidth : 0.0f;
    c->screenH = (isfinite(screenHeight) && screenHeight > 0.0f) ? screenHeight : 0.0f;
    c->input = input;
    c->begun = false;
    /* The implicit root viewport box: everything top-level lays out inside it. */
    if (!ReserveBoxes(c))
        return;
    CanvasBox *root = BoxAt(c, 0);
    memset(root, 0, sizeof *root);
    root->parent = root->firstChild = root->lastChild = root->nextSibling = CANVAS_NONE;
    root->rect = (CanvasRect){0, 0, c->screenW, c->screenH};
    root->clip = root->rect;
    root->passClip = root->rect;
    root->defW = root->defH = true;
    root->baseW = c->screenW;
    root->baseH = c->screenH;
    c->boxCount = 1;
    c->current = 0;
    c->begun = true;
}

/* A NaN or Inf anywhere in a style poisons layout arithmetic and every rect downstream of it;
   refuse the box outright rather than letting it spread. */
static bool StyleFinite(CanvasStyle s)
{
    return isfinite(s.width) && isfinite(s.height) && isfinite(s.grow) &&
           isfinite(s.padLeft) && isfinite(s.padTop) && isfinite(s.padRight) && isfinite(s.padBottom) &&
           isfinite(s.gap) && isfinite(s.scrollX) && isfinite(s.scrollY);
}

bool CanvasBoxBegin(TrenchCanvas *c, CanvasId id, CanvasStyle style)
{
    if (!c || !c->begun)
        return false;
    /* Once a subtree has overflowed, skip the rest of it: every matching CanvasBoxEnd unwinds
       failedDepth instead of touching the tree, so the parent is never corrupted. A rejected
       style takes the same path so the caller's paired CanvasBoxEnd stays balanced. */
    if (!StyleFinite(style) || c->failedDepth > 0 || !ReserveBoxes(c))
    {
        c->failedDepth++;
        return false;
    }
    uint32_t idx = c->boxCount++;
    CanvasBox *b = BoxAt(c, idx);
    memset(b, 0, sizeof *b);
    b->id = id;
    b->style = style;
    b->parent = c->current;
    b->firstChild = b->lastChild = b->nextSibling = CANVAS_NONE;
    CanvasBox *p = BoxAt(c, c->current);
    if (p->lastChild == CANVAS_NONE)
        p->firstChild = idx;
    else
        BoxAt(c, p->lastChild)->nextSibling = idx;
    p->lastChild = idx;
    p->childCount++;
    c->current = idx;
    return true;
}

void CanvasBoxEnd(TrenchCanvas *c)
{
    if (!c || !c->begun)
        return;
    if (c->failedDepth > 0)
    {
        c->failedDepth--;
        return;
    }
    if (c->current != CANVAS_NONE && BoxAt(c, c->current)->parent != CANVAS_NONE)
        c->current = BoxAt(c, c->current)->parent;
}

/* ---- layout ----------------------------------------------------------------------------------- */
static float MaxF(float a, float b) { return a > b ? a : b; }
static float MinF(float a, float b) { return a < b ? a : b; }

static CanvasRect Intersect(CanvasRect a, CanvasRect b)
{
    float x = MaxF(a.x, b.x), y = MaxF(a.y, b.y);
    float right = MinF(a.x + a.width, b.x + b.width);
    float bottom = MinF(a.y + a.height, b.y + b.height);
    return (CanvasRect){x, y, MaxF(0, right - x), MaxF(0, bottom - y)};
}

static bool Contains(CanvasRect r, float x, float y)
{
    return isfinite(r.width) && isfinite(r.height) && r.width > 0.0f && r.height > 0.0f &&
           x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

/* Pass 1, top-down: fixed sizes are definite; percentages are definite only against a definite
   parent inner size. Everything else waits for the fit pass. */
static void ResolveDefinite(TrenchCanvas *c)
{
    for (uint32_t i = 1; i < c->boxCount; i++)
    {
        CanvasBox *b = BoxAt(c, i);
        const CanvasBox *p = BoxAt(c, b->parent);
        float innerW = p->baseW - p->style.padLeft - p->style.padRight;
        float innerH = p->baseH - p->style.padTop - p->style.padBottom;
        if (b->style.width > 0)
        {
            b->defW = true;
            b->baseW = b->style.width;
        }
        else if (b->style.width < 0 && p->defW)
        {
            b->defW = true;
            b->baseW = MaxF(0, -b->style.width * innerW);
        }
        if (b->style.height > 0)
        {
            b->defH = true;
            b->baseH = b->style.height;
        }
        else if (b->style.height < 0 && p->defH)
        {
            b->defH = true;
            b->baseH = MaxF(0, -b->style.height * innerH);
        }
    }
}

/* Pass 2, bottom-up: fit-children sizes. Along the box's own axis in-flow children sum with gaps;
   across it the largest wins; pads add on both. Overlays (nonzero zLayer) size nothing. A leaf
   fits to zero. */
static void ResolveFit(TrenchCanvas *c)
{
    for (uint32_t i = c->boxCount; i > 1; i--)
    {
        CanvasBox *b = BoxAt(c, i - 1);
        float padW = b->style.padLeft + b->style.padRight;
        float padH = b->style.padTop + b->style.padBottom;
        float sumW = 0, sumH = 0, maxW = 0, maxH = 0;
        uint32_t flow = 0;
        for (uint32_t ch = b->firstChild; ch != CANVAS_NONE; ch = BoxAt(c, ch)->nextSibling)
        {
            const CanvasBox *k = BoxAt(c, ch);
            if (k->style.zLayer != 0)
                continue;
            flow++;
            sumW += k->baseW;
            sumH += k->baseH;
            maxW = MaxF(maxW, k->baseW);
            maxH = MaxF(maxH, k->baseH);
        }
        float gaps = flow > 1 ? b->style.gap * (float)(flow - 1) : 0;
        float fitW, fitH;
        if (flow == 0)
        {
            fitW = fitH = 0;
        }
        else if (b->style.axis == CANVAS_AXIS_ROW)
        {
            fitW = sumW + gaps + padW;
            fitH = maxH + padH;
        }
        else
        {
            fitW = maxW + padW;
            fitH = sumH + gaps + padH;
        }
        if (!b->defW)
            b->baseW = fitW;
        if (!b->defH)
            b->baseH = fitH;
    }
}

/* Pass 3, top-down: final sizes, sequential positions and clips. Grow shares the parent's
   remaining inner main space; a zero cross size stretches a leaf and fits a parent. A nonzero
   zLayer lifts a box out of the flow: it sits at the parent's padded origin as an overlay,
   consuming no space. Every box's scissor is the inherited clip intersected with its own rect;
   a clipping box passes that scissor down, a non-clipping one passes its parent's. */
static void ResolveFinal(TrenchCanvas *c)
{
    for (uint32_t i = 0; i < c->boxCount; i++)
    {
        CanvasBox *b = BoxAt(c, i);
        float innerW = MaxF(0, b->rect.width - b->style.padLeft - b->style.padRight);
        float innerH = MaxF(0, b->rect.height - b->style.padTop - b->style.padBottom);
        bool row = b->style.axis == CANVAS_AXIS_ROW;
        float innerMain = row ? innerW : innerH;
        float innerCross = row ? innerH : innerW;
        float fixedAndFitSum = 0, totalGrow = 0;
        uint32_t flow = 0;
        for (uint32_t ch = b->firstChild; ch != CANVAS_NONE; ch = BoxAt(c, ch)->nextSibling)
        {
            const CanvasBox *k = BoxAt(c, ch);
            if (k->style.zLayer != 0)
                continue;
            flow++;
            float styleMain = row ? k->style.width : k->style.height;
            float baseMain = row ? k->baseW : k->baseH;
            if (styleMain < 0)
                baseMain = MaxF(0, -styleMain * innerMain);
            if (styleMain == 0 && k->style.grow > 0)
                totalGrow += k->style.grow;
            else
                fixedAndFitSum += baseMain;
        }
        float gaps = flow > 1 ? b->style.gap * (float)(flow - 1) : 0;
        float remaining = innerMain - fixedAndFitSum - gaps;
        float originX = b->rect.x + b->style.padLeft - b->style.scrollX;
        float originY = b->rect.y + b->style.padTop - b->style.scrollY;
        float cursor = row ? originX : originY;
        for (uint32_t ch = b->firstChild; ch != CANVAS_NONE; ch = BoxAt(c, ch)->nextSibling)
        {
            CanvasBox *k = BoxAt(c, ch);
            float styleMain = row ? k->style.width : k->style.height;
            float styleCross = row ? k->style.height : k->style.width;
            float baseMain = row ? k->baseW : k->baseH;
            float baseCross = row ? k->baseH : k->baseW;
            float main, cross;
            if (styleMain == 0 && k->style.grow > 0)
                main = k->style.zLayer == 0 && remaining > 0 && totalGrow > 0
                           ? remaining * (k->style.grow / totalGrow) : 0;
            else if (styleMain < 0)
                main = MaxF(0, -styleMain * innerMain);
            else
                main = baseMain;
            if (styleCross > 0)
                cross = baseCross;
            else if (styleCross < 0)
                cross = MaxF(0, -styleCross * innerCross);
            else
                cross = k->childCount == 0 ? innerCross : baseCross;
            if (k->style.zLayer != 0)
            {
                k->rect = (CanvasRect){originX, originY, row ? main : cross, row ? cross : main};
            }
            else if (row)
            {
                k->rect.width = main;
                k->rect.height = cross;
                k->rect.x = cursor;
                k->rect.y = originY;
                cursor += main + b->style.gap;
            }
            else
            {
                k->rect.width = cross;
                k->rect.height = main;
                k->rect.x = originX;
                k->rect.y = cursor;
                cursor += main + b->style.gap;
            }
            k->clip = Intersect(b->passClip, k->rect);
            k->passClip = k->style.clip ? k->clip : b->passClip;
        }
    }
}

/* ---- finished-frame index --------------------------------------------------------------------- */
static void BuildIndex(TrenchCanvas *c)
{
    uint32_t capacity = 16;
    while (capacity < c->boxCount * 2u)
        capacity *= 2u;
    CanvasSlot *table = (CanvasSlot *)ArenaAlloc(c, (size_t)capacity * sizeof(CanvasSlot));
    if (!table)
        return; /* queries fall back to a linear scan */
    memset(table, 0, (size_t)capacity * sizeof(CanvasSlot));
    c->index = table;
    c->indexMask = capacity - 1u;
    for (uint32_t i = 1; i < c->boxCount; i++)
    {
        CanvasId id = BoxAt(c, i)->id;
        if (id == 0)
            continue;
        uint32_t slot = (id * 2654435761u) & c->indexMask;
        while (table[slot].id != 0 && table[slot].id != id)
            slot = (slot + 1u) & c->indexMask;
        table[slot].id = id; /* a repeated id: the latest submission wins */
        table[slot].box = i;
    }
}

static const CanvasBox *FindBox(const TrenchCanvas *c, CanvasId id)
{
    if (!c || id == 0 || c->boxCount == 0)
        return NULL;
    if (c->index)
    {
        uint32_t slot = (id * 2654435761u) & c->indexMask;
        while (c->index[slot].id != 0)
        {
            if (c->index[slot].id == id)
                return BoxAt(c, c->index[slot].box);
            slot = (slot + 1u) & c->indexMask;
        }
        return NULL;
    }
    for (uint32_t i = c->boxCount; i > 1; i--)
        if (BoxAt(c, i - 1)->id == id)
            return BoxAt(c, i - 1);
    return NULL;
}

/* ---- end of frame: layout, reverse-Z hit-test, pointer state ---------------------------------- */
void CanvasEnd(TrenchCanvas *c)
{
    if (!c || !c->begun)
        return;
    c->begun = false;
    c->failedDepth = 0;
    ResolveDefinite(c);
    ResolveFit(c);
    ResolveFinal(c);
    /* Reverse-Z: the highest zLayer wins; equal zLayers go to the latest submission, which is
       the box drawn last and therefore visually on top. Both rect and clip must contain the
       pointer, so a scrolled-away or clipped-out box never captures it. */
    CanvasId hovered = 0;
    int bestZ = 0;
    bool found = false;
    for (uint32_t i = 1; i < c->boxCount; i++)
    {
        const CanvasBox *b = BoxAt(c, i);
        if (!b->style.interactive || b->id == 0)
            continue;
        if (!Contains(b->rect, c->input.mouseX, c->input.mouseY) ||
            !Contains(b->clip, c->input.mouseX, c->input.mouseY))
            continue;
        if (!found || b->style.zLayer >= bestZ)
        {
            found = true;
            bestZ = b->style.zLayer;
            hovered = b->id;
        }
    }
    c->hoveredId = hovered;
    if (c->input.mousePressed)
        c->activeId = hovered;
    c->clickedId = 0;
    if (c->input.mouseReleased && c->activeId != 0 && c->activeId == hovered)
        c->clickedId = c->activeId;
    if (!c->input.mouseDown)
        c->activeId = 0;
    BuildIndex(c);
}

/* ---- queries ---------------------------------------------------------------------------------- */
CanvasRect CanvasGetRect(const TrenchCanvas *c, CanvasId id)
{
    const CanvasBox *b = FindBox(c, id);
    return b ? b->rect : (CanvasRect){0, 0, 0, 0};
}

CanvasRect CanvasGetClip(const TrenchCanvas *c, CanvasId id)
{
    const CanvasBox *b = FindBox(c, id);
    return b ? b->clip : (CanvasRect){0, 0, 0, 0};
}

bool CanvasHovered(const TrenchCanvas *c, CanvasId id)
{
    return c && id != 0 && id == c->hoveredId;
}

bool CanvasActive(const TrenchCanvas *c, CanvasId id)
{
    return c && id != 0 && id == c->activeId;
}

bool CanvasClicked(const TrenchCanvas *c, CanvasId id)
{
    return c && id != 0 && id == c->clickedId;
}

bool CanvasCapturesMouse(const TrenchCanvas *c)
{
    return c && (c->hoveredId != 0 || c->activeId != 0);
}