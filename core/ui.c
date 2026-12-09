/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "core/bin_assets.h"
#include "file.h"
#include "ui_internal.h"
#include "rlgl.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define UI_FRAME_ARENA_SIZE (64u * 1024u)

static int MinInt(int a, int b) { return a < b ? a : b; }
static int MaxInt(int a, int b) { return a > b ? a : b; }

static Color RecessedFace(const UiTheme *theme)
{
    return (Color){(unsigned char)(((int)theme->face.r + theme->darkGrey.r) / 2),
                   (unsigned char)(((int)theme->face.g + theme->darkGrey.g) / 2),
                   (unsigned char)(((int)theme->face.b + theme->darkGrey.b) / 2), theme->face.a};
}

static int BorderWidth(UiRect rect, int requested)
{
    int maximum = MinInt(rect.width, rect.height) / 2;
    return requested < maximum ? requested : maximum;
}

static void DrawEdges(UiContext *ui, UiRect rect, int width, Color topLeft, Color bottomRight)
{
    width = BorderWidth(rect, width);
    for (int i = 0; i < width; i++)
    {
        int w = rect.width - i * 2;
        int h = rect.height - i * 2;
        if (w <= 0 || h <= 0)
            break;
        UiFill(ui, (UiRect){rect.x + i, rect.y + i, w, 1}, topLeft);
        UiFill(ui, (UiRect){rect.x + i, rect.y + i, 1, h}, topLeft);
        UiFill(ui, (UiRect){rect.x + i, rect.y + rect.height - 1 - i, w, 1}, bottomRight);
        UiFill(ui, (UiRect){rect.x + rect.width - 1 - i, rect.y + i, 1, h}, bottomRight);
    }
}

// Printable ASCII is always baked in, so ordinary text never pays for an atlas rebuild mid-frame.
// The Latin-1 supplement comes with it because the cost is parsing the BDF, not the glyph count:
// 95 glyphs and 191 glyphs both take about 35 ms. Anything else is loaded when text first uses it.
static const int *DefaultCodepoints(int *count)
{
    static int codepoints[95 + 96];
    static int total = 0;
    if (!total)
    {
        for (int c = 32; c <= 126; c++)
            codepoints[total++] = c;
        for (int c = 0xa0; c <= 0xff; c++)
            codepoints[total++] = c;
    }
    *count = total;
    return codepoints;
}

UiTheme UiThemeDefault(void)
{
    UiTheme theme = {0};
    theme.face = (Color){174, 174, 174, 255};
    theme.white = (Color){255, 255, 255, 255};
    theme.darkGrey = (Color){85, 85, 85, 255};
    theme.black = (Color){0, 0, 0, 255};
    theme.fontPath = CORE_UI_DEFAULT_FONT_PATH;
    theme.fontCodepoints = DefaultCodepoints(&theme.fontGlyphCount);
    theme.fontSize = 16;
    theme.textSpacing = 1;
    theme.textOffsetY = -1;
    theme.textShadowOffset = 1;
    theme.frameWidth = 2;
    theme.indentWidth = 1;
    theme.outsetWidth = 1;
    theme.padding = 6;
    theme.containerGap = 3;
    theme.itemHeight = 24;
    theme.titleHeight = 24;
    theme.checkboxSize = 14;
    theme.sliderKnobWidth = 12;
    theme.editorHandleSize = 7;
    theme.menuSlideSpeed = 900.0f;
    return theme;
}

static bool ThemeValid(const UiTheme *theme)
{
    return theme && theme->fontSize > 0 && theme->textSpacing >= 0 && theme->textShadowOffset >= 0 &&
           theme->frameWidth > 0 && theme->indentWidth > 0 && theme->outsetWidth > 0 &&
           theme->padding >= 0 && theme->containerGap >= 0 && theme->itemHeight > 0 &&
           theme->checkboxSize > 0 && theme->sliderKnobWidth > 0 && theme->editorHandleSize > 0 &&
           isfinite(theme->menuSlideSpeed) && theme->menuSlideSpeed > 0;
}

static bool IsWhitePixel2x2(const unsigned char *rgba, int width, int height, int x, int y)
{
    if (!rgba || x < 0 || y < 0 || x + 1 >= width || y + 1 >= height)
        return false;
    for (int dy = 0; dy < 2; dy++)
    {
        for (int dx = 0; dx < 2; dx++)
        {
            size_t idx = ((size_t)(y + dy) * (size_t)width + (size_t)(x + dx)) * 4u;
            if (rgba[idx] != 255 || rgba[idx + 1] != 255 || rgba[idx + 2] != 255 ||
                rgba[idx + 3] != 255)
                return false;
        }
    }
    return true;
}

static void StampWhitePixel2x2(unsigned char *rgba, int width, int height, int x, int y)
{
    if (!rgba || x < 0 || y < 0 || x + 1 >= width || y + 1 >= height)
        return;
    for (int dy = 0; dy < 2; dy++)
    {
        for (int dx = 0; dx < 2; dx++)
        {
            size_t idx = ((size_t)(y + dy) * (size_t)width + (size_t)(x + dx)) * 4u;
            rgba[idx] = 255;
            rgba[idx + 1] = 255;
            rgba[idx + 2] = 255;
            rgba[idx + 3] = 255;
        }
    }
}

static bool RectOverlapsGlyph(const Font *font, int x, int y, int w, int h)
{
    if (!font || !font->recs)
        return false;
    int pad = font->glyphPadding > 0 ? font->glyphPadding : 0;
    for (int i = 0; i < font->glyphCount; i++)
    {
        int gx0 = (int)floorf(font->recs[i].x) - pad;
        int gy0 = (int)floorf(font->recs[i].y) - pad;
        int gx1 = (int)ceilf(font->recs[i].x + font->recs[i].width) + pad;
        int gy1 = (int)ceilf(font->recs[i].y + font->recs[i].height) + pad;
        if (x < gx1 && x + w > gx0 && y < gy1 && y + h > gy0)
            return true;
    }
    return false;
}

static bool FindWhite2x2InAtlas(const Font *font, const unsigned char *rgba, int width, int height,
                                bool allowGlyphOverlap, int *outX, int *outY)
{
    if (!rgba || width < 2 || height < 2)
        return false;
    const int candidates[2][2] = {{width - 2, height - 2}, {width - 3, height - 3}};
    for (int c = 0; c < 2; c++)
    {
        int cx = candidates[c][0];
        int cy = candidates[c][1];
        if (cx >= 0 && cy >= 0 && IsWhitePixel2x2(rgba, width, height, cx, cy) &&
            (allowGlyphOverlap || !RectOverlapsGlyph(font, cx, cy, 2, 2)))
        {
            *outX = cx;
            *outY = cy;
            return true;
        }
    }
    for (int y = height - 2; y >= 0; y--)
    {
        for (int x = width - 2; x >= 0; x--)
        {
            if (IsWhitePixel2x2(rgba, width, height, x, y) &&
                (allowGlyphOverlap || !RectOverlapsGlyph(font, x, y, 2, 2)))
            {
                *outX = x;
                *outY = y;
                return true;
            }
        }
    }
    return false;
}

static bool FindFree2x2InAtlas(const Font *font, int width, int height, int *outX, int *outY)
{
    if (width < 2 || height < 2)
        return false;
    for (int y = height - 2; y >= 0; y--)
    {
        for (int x = width - 2; x >= 0; x--)
        {
            if (!RectOverlapsGlyph(font, x, y, 2, 2))
            {
                *outX = x;
                *outY = y;
                return true;
            }
        }
    }
    return false;
}

static void EnsureFontWhitePixel(Font *font, bool owned, bool *hasWhitePixel, Rectangle *whiteTexRect)
{
    *hasWhitePixel = false;
    *whiteTexRect = (Rectangle){0};
    if (!font || font->texture.id == 0 || font->texture.width < 2 || font->texture.height < 2)
        return;

    Image atlas = LoadImageFromTexture(font->texture);
    if (!atlas.data)
        return;
    ImageFormat(&atlas, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    if (atlas.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 || !atlas.data ||
        atlas.width < 2 || atlas.height < 2)
    {
        UnloadImage(atlas);
        return;
    }

    int wx = 0;
    int wy = 0;
    if (FindWhite2x2InAtlas(font, (const unsigned char *)atlas.data, atlas.width, atlas.height,
                            false, &wx, &wy))
    {
        *hasWhitePixel = true;
        *whiteTexRect = (Rectangle){(float)wx, (float)wy, 1.0f, 1.0f};
        UnloadImage(atlas);
        return;
    }

    if (!owned)
    {
        if (FindWhite2x2InAtlas(font, (const unsigned char *)atlas.data, atlas.width, atlas.height,
                                true, &wx, &wy))
        {
            *hasWhitePixel = true;
            *whiteTexRect = (Rectangle){(float)wx, (float)wy, 1.0f, 1.0f};
        }
        UnloadImage(atlas);
        return;
    }

    if (!FindFree2x2InAtlas(font, atlas.width, atlas.height, &wx, &wy))
    {
        int oldHeight = atlas.height;
        ImageResizeCanvas(&atlas, atlas.width, oldHeight + 2, 0, 0, BLANK);
        if (!atlas.data || atlas.height < oldHeight + 2)
        {
            UnloadImage(atlas);
            return;
        }
        wx = 0;
        wy = oldHeight;
    }
    StampWhitePixel2x2((unsigned char *)atlas.data, atlas.width, atlas.height, wx, wy);
    Texture2D updated = LoadTextureFromImage(atlas);
    if (updated.id != 0)
    {
        UnloadTexture(font->texture);
        SetTextureFilter(updated, TEXTURE_FILTER_POINT);
        font->texture = updated;
        *hasWhitePixel = true;
        *whiteTexRect = (Rectangle){(float)wx, (float)wy, 1.0f, 1.0f};
    }
    UnloadImage(atlas);
}

static bool FontHasCodepoint(const Font *font, int codepoint)
{
    for (int i = 0; i < font->glyphCount; i++)
        if (font->glyphs[i].value == codepoint)
            return true;
    return false;
}

static bool FontCoversCodepoints(const Font *font, const int *codepoints, int count)
{
    if (!codepoints || count <= 0)
        return true;
    for (int i = 0; i < count; i++)
    {
        int cp = codepoints[i];
        if (cp < 32 || (cp >= 127 && cp < 160))
            continue;
        if (!FontHasCodepoint(font, cp))
            return false;
    }
    return true;
}

static bool LoadFontCFile(const char *path, Font *outFont, bool *hasWhitePixel,
                          Rectangle *whiteTexRect)
{
    *outFont = (Font){0};
    *hasWhitePixel = false;
    *whiteTexRect = (Rectangle){0};

    size_t fileSize = 0;
    unsigned char *fileData = CoreReadData(path, &fileSize);
    if (!fileData || fileSize == 0 || fileSize > UINT32_MAX)
    {
        CoreFreeData(fileData);
        return false;
    }

    TrenchBinView view;
    TrenchFontCData fc = {0};
    if (!TrenchBinViewOpen(&view, fileData, (uint32_t)fileSize, TRENCH_MAGIC_FNTC) ||
        !TrenchFontCRead(&view, &fc))
    {
        CoreFreeData(fileData);
        return false;
    }
    if (fc.header.base_size == 0 || fc.glyphCount == 0 || fc.glyphCount > (uint32_t)INT_MAX ||
        (uint64_t)fc.glyphCount * sizeof(*outFont->glyphs) > UINT32_MAX)
    {
        CoreFreeData(fileData);
        return false;
    }

    Image img = {0};
    img.data = (void *)(uintptr_t)fc.pixels;
    img.width = (int)fc.header.atlas_width;
    img.height = (int)fc.header.atlas_height;
    img.mipmaps = 1;
    img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;

    Texture2D tex = LoadTextureFromImage(img);
    if (tex.id == 0)
    {
        CoreFreeData(fileData);
        return false;
    }
    SetTextureFilter(tex, TEXTURE_FILTER_POINT);

    Font font = {0};
    font.baseSize = (int)fc.header.base_size;
    font.glyphCount = (int)fc.glyphCount;
    font.glyphPadding = 0;
    font.texture = tex;
    font.recs = MemAlloc((unsigned int)(fc.glyphCount * sizeof(*font.recs)));
    font.glyphs = MemAlloc((unsigned int)(fc.glyphCount * sizeof(*font.glyphs)));
    if (!font.recs || !font.glyphs)
    {
        MemFree(font.recs);
        MemFree(font.glyphs);
        UnloadTexture(tex);
        CoreFreeData(fileData);
        return false;
    }

    for (uint32_t i = 0; i < fc.glyphCount; i++)
    {
        const TrenchFontCGlyph *g = &fc.glyphs[i];
        font.recs[i] = (Rectangle){(float)g->x, (float)g->y, (float)g->w, (float)g->h};
        font.glyphs[i].value = (int)g->codepoint;
        font.glyphs[i].offsetX = g->xoff;
        font.glyphs[i].offsetY = g->yoff;
        font.glyphs[i].advanceX = g->xadvance;
        font.glyphs[i].image = (Image){0};
    }

    *outFont = font;
    *hasWhitePixel = true;
    *whiteTexRect = (Rectangle){(float)fc.header.white_x, (float)fc.header.white_y, 1.0f, 1.0f};
    CoreFreeData(fileData);
    return true;
}

static bool ResolveThemeFont(UiTheme *theme, bool *owned, bool *hasWhitePixel,
                             Rectangle *whiteTexRect)
{
    *owned = false;
    *hasWhitePixel = false;
    *whiteTexRect = (Rectangle){0};
    if (theme->font.texture.id)
    {
        SetTextureFilter(theme->font.texture, TEXTURE_FILTER_POINT);
        EnsureFontWhitePixel(&theme->font, false, hasWhitePixel, whiteTexRect);
        return true;
    }
    char fontbuf[1024];
    const char *resolvedFont = theme->fontPath ? CoreResolvePath(theme->fontPath, fontbuf, sizeof fontbuf) : NULL;
    if (resolvedFont && IsFileExtension(resolvedFont, ".font_c"))
    {
        if (!FileExists(resolvedFont))
        {
            TraceLog(LOG_ERROR, "UI: Bitmap font file not found: %s (looked for %s)",
                     theme->fontPath ? theme->fontPath : "(null)", resolvedFont);
            return false;
        }
        if (!LoadFontCFile(resolvedFont, &theme->font, hasWhitePixel, whiteTexRect))
        {
            TraceLog(LOG_ERROR, "UI: Failed to load .font_c font: %s", resolvedFont);
            return false;
        }
        *owned = true;
        return true;
    }

    char compRaw[1024];
    char compBuf[1024];
    const char *companion = NULL;
    if (theme->fontPath &&
        (size_t)snprintf(compRaw, sizeof compRaw, "%s.font_c", theme->fontPath) < sizeof compRaw)
    {
        const char *c = CoreResolvePath(compRaw, compBuf, sizeof compBuf);
        if (c && FileExists(c))
            companion = c;
    }
    if (!companion && resolvedFont &&
        (size_t)snprintf(compBuf, sizeof compBuf, "%s.font_c", resolvedFont) < sizeof compBuf &&
        FileExists(compBuf))
    {
        companion = compBuf;
    }
    if (companion)
    {
        Font fontC = {0};
        bool whiteOk = false;
        Rectangle whiteRect = {0};
        if (LoadFontCFile(companion, &fontC, &whiteOk, &whiteRect))
        {
            bool hasSource = resolvedFont && FileExists(resolvedFont);
            if (!hasSource || FontCoversCodepoints(&fontC, theme->fontCodepoints, theme->fontGlyphCount))
            {
                theme->font = fontC;
                *owned = true;
                *hasWhitePixel = whiteOk;
                *whiteTexRect = whiteRect;
                return true;
            }
            UnloadFont(fontC);
        }
    }

    if (!resolvedFont || !FileExists(resolvedFont))
    {
        // Report where it actually looked, which is rarely the path that was asked for.
        TraceLog(LOG_ERROR, "UI: Bitmap font file not found: %s (looked for %s)",
                 theme->fontPath ? theme->fontPath : "(null)",
                 resolvedFont ? resolvedFont : "(path too long)");
        return false;
    }

    // A caller's own list is honoured, but printable ASCII is added to it: a rebuild triggered by
    // ordinary text would be a visible hitch in a game loop.
    int *requested = NULL;
    int requestedCount = theme->fontGlyphCount;
    if (theme->fontCodepoints && requestedCount > 0)
    {
        requested = malloc((size_t)(requestedCount + 95) * sizeof(*requested));
        if (!requested)
            return false;
        memcpy(requested, theme->fontCodepoints, (size_t)requestedCount * sizeof(*requested));
        for (int c = 32; c <= 126; c++)
        {
            bool present = false;
            for (int i = 0; i < requestedCount && !present; i++)
                present = requested[i] == c;
            if (!present)
                requested[requestedCount++] = c;
        }
    }
    Font font = LoadFontEx(resolvedFont, theme->fontSize,
                           requested ? requested : (int *)theme->fontCodepoints, requestedCount);
    free(requested);
    Font fallback = GetFontDefault();
    if (!IsFontValid(font) || font.texture.id == fallback.texture.id)
    {
        TraceLog(LOG_ERROR, "UI: Failed to load bitmap font: %s", theme->fontPath);
        return false;
    }

    // A fixed-cell BDF is baseline-positioned. UI rectangles use the cell's top-left.
    int reference = -1;
    bool fixedCell = true;
    for (int i = 0; fixedCell && i < font.glyphCount; i++)
    {
        const GlyphInfo *glyph = &font.glyphs[i];
        // raylib rebuilds even missing glyph images with calloc(0), which may return non-null.
        // Empty rectangles have no bearing on the font's cell alignment.
        if (glyph->image.width <= 0 || glyph->image.height <= 0)
            continue;
        if (reference < 0)
            reference = i;
        fixedCell = glyph->image.height == font.baseSize &&
                    glyph->offsetX == font.glyphs[reference].offsetX &&
                    glyph->offsetY == font.glyphs[reference].offsetY;
    }
    if (fixedCell && reference >= 0)
        for (int i = 0; i < font.glyphCount; i++)
        {
            font.glyphs[i].offsetX = 0;
            font.glyphs[i].offsetY = 0;
        }

    SetTextureFilter(font.texture, TEXTURE_FILTER_POINT);
    EnsureFontWhitePixel(&font, true, hasWhitePixel, whiteTexRect);
    theme->font = font;
    *owned = true;
    return true;
}

static void EnsureTextGlyphs(UiContext *ui, const char *text)
{
    UiState *state = ui->state;
    if (!state->ownsFont)
        return; // A borrowed atlas remains the project's responsibility.
    int previousCount = state->fontGlyphCount;
    for (const char *c = text; *c;)
    {
        int bytes = 0;
        int codepoint = GetCodepointNext(c, &bytes);
        c += bytes;
        Font font = ui->theme.font;
        if (codepoint < 32 || (codepoint >= 127 && codepoint < 160) ||
            font.glyphs[GetGlyphIndex(font, codepoint)].value == codepoint)
            continue;
        bool requested = false;
        for (int i = 0; i < state->fontGlyphCount; i++)
            if (state->fontCodepoints[i] == codepoint)
                requested = true;
        if (requested)
            continue;
        int count = state->fontCodepoints ? state->fontGlyphCount : font.glyphCount;
        int *grown = realloc(state->fontCodepoints, (size_t)(count + 1) * sizeof(*grown));
        if (!grown)
            break;
        if (!state->fontCodepoints)
            for (int i = 0; i < count; i++)
                grown[i] = font.glyphs[i].value;
        state->fontCodepoints = grown;
        state->fontCodepoints[count] = codepoint;
        state->fontGlyphCount = count + 1;
    }
    if (state->fontGlyphCount == previousCount)
        return;
    UiTheme expanded = ui->theme;
    expanded.font = (Font){0};
    expanded.fontCodepoints = state->fontCodepoints;
    expanded.fontGlyphCount = state->fontGlyphCount;
    bool owned = false;
    bool hasWhitePixel = false;
    Rectangle whiteTexRect = {0};
    if (!ResolveThemeFont(&expanded, &owned, &hasWhitePixel, &whiteTexRect))
        return;
    // Earlier widgets in this frame may still reference the old atlas in raylib's draw batch.
    rlDrawRenderBatchActive();
    UnloadFont(ui->theme.font);
    ui->theme.font = expanded.font;
    state->hasWhitePixel = hasWhitePixel;
    state->whiteTexRect = whiteTexRect;
}

bool UiInit(UiContext *ui, UiTheme theme)
{
    if (!ui || !ThemeValid(&theme))
        return false;
    *ui = (UiContext){0};
    bool ownsFont = false;
    bool hasWhitePixel = false;
    Rectangle whiteTexRect = {0};
    if (!ResolveThemeFont(&theme, &ownsFont, &hasWhitePixel, &whiteTexRect))
        return false;
    ui->state = calloc(1, sizeof(*ui->state));
    if (!ui->state)
    {
        if (ownsFont)
            UnloadFont(theme.font);
        return false;
    }
    ui->state->arena.data = malloc(UI_FRAME_ARENA_SIZE);
    ui->state->prevArena.data = malloc(UI_FRAME_ARENA_SIZE);
    if (!ui->state->arena.data || !ui->state->prevArena.data)
    {
        free(ui->state->arena.data);
        free(ui->state->prevArena.data);
        free(ui->state);
        ui->state = NULL;
        if (ownsFont)
            UnloadFont(theme.font);
        return false;
    }
    ui->state->arena.capacity = UI_FRAME_ARENA_SIZE;
    ui->state->prevArena.capacity = UI_FRAME_ARENA_SIZE;
    ui->theme = theme;
    ui->state->ownsFont = ownsFont;
    ui->state->hasWhitePixel = hasWhitePixel;
    ui->state->whiteTexRect = whiteTexRect;
    return true;
}

void UiFree(UiContext *ui)
{
    if (!ui)
        return;
    if (ui->state)
    {
        if (ui->state->ownsFont)
            UnloadFont(ui->theme.font);
        free(ui->state->arena.data);
        free(ui->state->prevArena.data);
        free(ui->state->fontCodepoints);
        free(ui->state->menuPath);
        free(ui->state->menuRects);
        free(ui->state->menuDrawRects);
        free(ui->state->menuSelections);
        free(ui->state->commands);
        free(ui->state->commandText);
        free(ui->state);
    }
    *ui = (UiContext){0};
}

bool UiSetTheme(UiContext *ui, UiTheme theme)
{
    if (!ui || !ui->state || !ThemeValid(&theme))
        return false;

    bool ownsFont = false;
    bool hasWhitePixel = false;
    Rectangle whiteTexRect = {0};
    if (theme.font.texture.id == ui->theme.font.texture.id)
    {
        ownsFont = ui->state->ownsFont;
        hasWhitePixel = ui->state->hasWhitePixel;
        whiteTexRect = ui->state->whiteTexRect;
    }
    else if (!ResolveThemeFont(&theme, &ownsFont, &hasWhitePixel, &whiteTexRect))
        return false;

    if (ui->theme.font.texture.id != theme.font.texture.id)
    {
        if (ui->state->ownsFont)
        {
            rlDrawRenderBatchActive();
            UnloadFont(ui->theme.font);
        }
        free(ui->state->fontCodepoints);
        ui->state->fontCodepoints = NULL;
        ui->state->fontGlyphCount = 0;
    }
    ui->theme = theme;
    ui->state->ownsFont = ownsFont;
    ui->state->hasWhitePixel = hasWhitePixel;
    ui->state->whiteTexRect = whiteTexRect;
    return true;
}

bool UiSaveFontC(const UiContext *ui, const char *outPath)
{
    if (!ui || !ui->state || !outPath || !outPath[0] || !IsFontValid(ui->theme.font) ||
        ui->theme.font.texture.id == 0)
        return false;

    const Font font = ui->theme.font;
    Image atlas = LoadImageFromTexture(font.texture);
    if (!atlas.data)
        return false;
    ImageFormat(&atlas, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    if (atlas.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8 || !atlas.data ||
        atlas.width <= 0 || atlas.height <= 0)
    {
        UnloadImage(atlas);
        return false;
    }

    uint32_t whiteX = 0;
    uint32_t whiteY = 0;
    bool haveWhite = false;
    if (ui->state->hasWhitePixel)
    {
        int wx = (int)ui->state->whiteTexRect.x;
        int wy = (int)ui->state->whiteTexRect.y;
        if (wx >= 0 && wy >= 0 && wx < atlas.width && wy < atlas.height)
        {
            whiteX = (uint32_t)wx;
            whiteY = (uint32_t)wy;
            haveWhite = true;
        }
    }
    if (!haveWhite)
    {
        int wx = 0;
        int wy = 0;
        if (FindWhite2x2InAtlas(&font, (const unsigned char *)atlas.data, atlas.width, atlas.height,
                                false, &wx, &wy))
        {
            whiteX = (uint32_t)wx;
            whiteY = (uint32_t)wy;
            haveWhite = true;
        }
        else if (FindFree2x2InAtlas(&font, atlas.width, atlas.height, &wx, &wy))
        {
            StampWhitePixel2x2((unsigned char *)atlas.data, atlas.width, atlas.height, wx, wy);
            whiteX = (uint32_t)wx;
            whiteY = (uint32_t)wy;
            haveWhite = true;
        }
        else
        {
            int oldHeight = atlas.height;
            ImageResizeCanvas(&atlas, atlas.width, oldHeight + 2, 0, 0, BLANK);
            if (atlas.data && atlas.height >= oldHeight + 2)
            {
                StampWhitePixel2x2((unsigned char *)atlas.data, atlas.width, atlas.height, 0,
                                   oldHeight);
                whiteX = 0u;
                whiteY = (uint32_t)oldHeight;
                haveWhite = true;
            }
        }
    }
    if (!haveWhite)
    {
        UnloadImage(atlas);
        return false;
    }

    TrenchFontCGlyph *glyphs = calloc((size_t)font.glyphCount, sizeof(*glyphs));
    if (!glyphs)
    {
        UnloadImage(atlas);
        return false;
    }
    for (int i = 0; i < font.glyphCount; i++)
    {
        Rectangle r = font.recs[i];
        const GlyphInfo *g = &font.glyphs[i];
        int rx = (int)r.x;
        int ry = (int)r.y;
        int rw = (int)r.width;
        int rh = (int)r.height;
        if (rx < 0)
            rx = 0;
        if (ry < 0)
            ry = 0;
        if (rw < 0)
            rw = 0;
        if (rh < 0)
            rh = 0;
        glyphs[i].codepoint = (uint32_t)g->value;
        glyphs[i].x = (uint16_t)rx;
        glyphs[i].y = (uint16_t)ry;
        glyphs[i].w = (uint16_t)rw;
        glyphs[i].h = (uint16_t)rh;
        glyphs[i].xoff = (int16_t)g->offsetX;
        glyphs[i].yoff = (int16_t)g->offsetY;
        glyphs[i].xadvance = (int16_t)g->advanceX;
        glyphs[i].pad = (int16_t)font.glyphPadding;
    }

    TrenchFontCData data = {0};
    data.header.atlas_width = (uint32_t)atlas.width;
    data.header.atlas_height = (uint32_t)atlas.height;
    data.header.line_height = (uint32_t)font.baseSize;
    data.header.base_size = (uint32_t)font.baseSize;
    data.header.white_x = whiteX;
    data.header.white_y = whiteY;
    data.glyphCount = (uint32_t)font.glyphCount;
    data.glyphs = glyphs;
    data.pixels = (const unsigned char *)atlas.data;

    unsigned char *bytes = NULL;
    uint32_t size = 0;
    bool ok = TrenchFontCWrite(&data, &bytes, &size);
    if (ok)
    {
        CoreAtomicFile atomic;
        FILE *f = CoreAtomicBegin(&atomic, outPath);
        ok = f != NULL && fwrite(bytes, 1, size, f) == size;
        ok = CoreAtomicCommit(&atomic, ok);
    }

    free(bytes);
    free(glyphs);
    UnloadImage(atlas);
    return ok;
}

void *UiArenaAlloc(UiContext *ui, size_t size, size_t align)
{
    if (!ui || !ui->state || !ui->state->arena.data || size == 0)
        return NULL;
    size_t a = align ? align : sizeof(void *);
    UiArena *arena = &ui->state->arena;
    size_t rem = arena->offset % a;
    size_t pad = rem ? (a - rem) : 0;
    if (pad > arena->capacity - arena->offset)
        return NULL;
    size_t start = arena->offset + pad;
    if (size > arena->capacity - start)
        return NULL;
    arena->offset = start + size;
    void *ptr = arena->data + start;
    memset(ptr, 0, size);
    return ptr;
}

void UiBeginFrame(UiContext *ui, const EngineInput *input, UiRect screen)
{
    if (!ui || !ui->state || !input)
        return;
    UiArena tmp = ui->state->prevArena;
    ui->state->prevArena = ui->state->arena;
    ui->state->arena = tmp;
    ui->state->arena.offset = 0;
    ui->state->prevBoxRoot = ui->state->boxRootFirst;
    ui->state->boxRootFirst = NULL;
    ui->state->boxRootLast = NULL;
    ui->state->boxCurrent = NULL;
    ui->state->boxCount = 0;
    ui->state->boxFrameEnded = false;
    ui->state->deferred = false;
    ui->state->keyboardConsumed = ui->state->focusedId != 0 || ui->state->menuRoot != NULL;
    ui->state->input = *input;
    ui->state->screen = screen;
    ui->state->frameDt = GetFrameTime();
    ui->state->clip = (UiClipState){0};
    ui->state->mouseConsumed = ui->state->menuRoot != NULL || ui->state->activeId != 0;
    ui->state->focusClaimed = false;
    ui->state->focusSeen = false;
    ui->state->nextId = 0;
    ui->state->seenCount = 0;
}

void UiEndFrame(UiContext *ui)
{
    if (!ui || !ui->state)
        return;
    ui->state->boxCurrent = NULL;
    ui->state->boxFrameEnded = true;
    if (ui->state->clip.active)
    {
        if (!ui->state->deferred) EndScissorMode();
        ui->state->clip = (UiClipState){0};
    }
    if (!ui->state->input.mouseDown[MOUSE_BUTTON_LEFT])
        ui->state->activeId = 0;
    // Focus is dropped only once every field has had its say, so the last one drawn cannot steal it.
    if (ui->state->input.mousePressed[MOUSE_BUTTON_LEFT] && !ui->state->focusClaimed)
        ui->state->focusedId = 0;
    // A field the project stopped drawing cannot keep the keyboard.
    if (!ui->state->focusSeen)
        ui->state->focusedId = 0;
}

bool UiConsumesMouse(const UiContext *ui)
{
    return ui && ui->state && ui->state->mouseConsumed;
}

UiRect UiRectInset(UiRect rect, int amount)
{
    if (amount < 0)
        amount = 0;
    rect.x += amount;
    rect.y += amount;
    rect.width = MaxInt(0, rect.width - amount * 2);
    rect.height = MaxInt(0, rect.height - amount * 2);
    return rect;
}

void UiDrawFrame(UiContext *ui, UiRect rect)
{
    if (!ui || !ui->state)
        return;
    UiFill(ui, rect, ui->theme.face);
    int width = BorderWidth(rect, ui->theme.frameWidth);
    if (width <= 0)
        return;
    UiFill(ui, (UiRect){rect.x, rect.y, rect.width, width}, ui->theme.white);
    UiFill(ui, (UiRect){rect.x, rect.y, width, rect.height}, ui->theme.white);
    UiFill(ui, (UiRect){rect.x, rect.y + rect.height - 1, rect.width, 1}, ui->theme.black);
    UiFill(ui, (UiRect){rect.x + rect.width - 1, rect.y, 1, rect.height}, ui->theme.black);
    if (width > 1)
    {
        UiFill(ui, (UiRect){rect.x + 1, rect.y + rect.height - width, rect.width - 2, width - 1},
             ui->theme.darkGrey);
        UiFill(ui, (UiRect){rect.x + rect.width - width, rect.y + 1, width - 1, rect.height - 2},
             ui->theme.darkGrey);
    }
}

void UiDrawIndent(UiContext *ui, UiRect rect)
{
    if (!ui || !ui->state)
        return;
    UiFill(ui, rect, ui->theme.face);
    DrawEdges(ui, rect, ui->theme.indentWidth, ui->theme.black, ui->theme.white);
}

void UiDrawOutset(UiContext *ui, UiRect rect)
{
    if (!ui || !ui->state)
        return;
    UiFill(ui, rect, ui->theme.face);
    DrawEdges(ui, rect, ui->theme.outsetWidth, ui->theme.white, ui->theme.black);
}

void UiDrawTextRaw(UiContext *ui, int x, int y, const char *text, Color color)
{
    if (!ui || !ui->state || !text)
        return;
    EnsureTextGlyphs(ui, text);
    if (ui->state->deferred)
    {
        UiQueueText(ui, x, y + ui->theme.textOffsetY, text, color);
        return;
    }
    DrawTextEx(ui->theme.font, text, (Vector2){(float)x, (float)(y + ui->theme.textOffsetY)},
               (float)ui->theme.fontSize,
               (float)ui->theme.textSpacing, color);
}

void UiDrawShadowText(UiContext *ui, int x, int y, const char *text, Color color)
{
    if (!ui || !ui->state || !text)
        return;
    int offset = ui->theme.textShadowOffset;
    if (offset)
        UiDrawTextRaw(ui, x + offset, y + offset, text, ui->theme.black);
    UiDrawTextRaw(ui, x, y, text, color);
}

int UiTextWidth(UiContext *ui, const char *text)
{
    if (!ui || !ui->state || !text)
        return 0;
    EnsureTextGlyphs(ui, text);
    return (int)ceilf(MeasureTextEx(ui->theme.font, text, (float)ui->theme.fontSize,
                                   (float)ui->theme.textSpacing)
                          .x);
}

bool UiPointInRect(Vector2 point, UiRect rect)
{
    return rect.width > 0 && rect.height > 0 && point.x >= rect.x && point.y >= rect.y &&
           point.x < rect.x + rect.width && point.y < rect.y + rect.height;
}

UiRect UiIntersectRect(UiRect a, UiRect b)
{
    int left = MaxInt(a.x, b.x);
    int top = MaxInt(a.y, b.y);
    int right = MinInt(a.x + a.width, b.x + b.width);
    int bottom = MinInt(a.y + a.height, b.y + b.height);
    return (UiRect){left, top, MaxInt(0, right - left), MaxInt(0, bottom - top)};
}

uint64_t UiPointerId(const void *pointer, uint64_t salt)
{
    uintptr_t value = (uintptr_t)pointer;
    uint64_t hash = 1469598103934665603ULL ^ salt;
    for (size_t i = 0; i < sizeof(value); i++)
    {
        hash ^= (value >> (i * 8)) & 0xffU;
        hash *= 1099511628211ULL;
    }
    return hash ? hash : 1;
}

uint64_t UiWidgetId(const char *label, UiRect rect, uint64_t salt)
{
    uint64_t hash = 1469598103934665603ULL ^ salt;
    const unsigned char *byte = (const unsigned char *)(label ? label : "");
    while (*byte)
    {
        hash ^= *byte++;
        hash *= 1099511628211ULL;
    }
    const int values[] = {rect.x, rect.y, rect.width, rect.height};
    for (size_t i = 0; i < sizeof(values); i++)
    {
        hash ^= ((const unsigned char *)values)[i];
        hash *= 1099511628211ULL;
    }
    return hash ? hash : 1;
}

bool UiInputAllowed(const UiContext *ui)
{
    return ui && ui->state && !ui->state->menuRoot;
}

void UiMarkMouse(UiContext *ui)
{
    if (ui && ui->state)
        ui->state->mouseConsumed = true;
}

bool UiHit(const UiContext *ui, UiRect rect)
{
    if (!ui || !ui->state || !UiPointInRect(ui->state->input.mousePosition, rect))
        return false;
    return !ui->state->clip.active || UiPointInRect(ui->state->input.mousePosition, ui->state->clip.rect);
}

void UiNextId(UiContext *ui, uint64_t id)
{
    if (ui && ui->state)
        ui->state->nextId = id;
}

uint64_t UiTakeId(UiContext *ui, uint64_t derived, uint64_t salt)
{
    uint64_t id = ui->state->nextId;
    ui->state->nextId = 0;
    if (!id)
        return derived;
    id = (id ^ salt) * 1099511628211ULL;
    return id ? id : 1;
}

uint64_t UiLabelId(UiContext *ui, const char *label, uint64_t salt)
{
    uint64_t base = UiWidgetId(label, (UiRect){0}, salt);
    UiState *s = ui->state;
    uint64_t repeat = 0;
    for (int i = 0; i < s->seenCount; i++)
        repeat += s->seenIds[i] == base;
    if (s->seenCount < (int)(sizeof s->seenIds / sizeof s->seenIds[0]))
        s->seenIds[s->seenCount++] = base;
    uint64_t id = (base ^ (repeat * 0x9e3779b97f4a7c15ULL)) * 1099511628211ULL;
    return id ? id : 1;
}

UiClipState UiPushClip(UiContext *ui, UiRect rect)
{
    UiClipState previous = {0};
    if (!ui || !ui->state)
        return previous;
    previous = ui->state->clip;
    if (previous.active)
        rect = UiIntersectRect(previous.rect, rect);
    ui->state->clip = (UiClipState){true, rect};
    if (!ui->state->deferred) BeginScissorMode(rect.x, rect.y, rect.width, rect.height);
    return previous;
}

void UiRestoreClip(UiContext *ui, UiClipState previous)
{
    if (!ui || !ui->state)
        return;
    if (!ui->state->deferred) EndScissorMode();
    ui->state->clip = previous;
    if (previous.active && !ui->state->deferred)
        BeginScissorMode(previous.rect.x, previous.rect.y, previous.rect.width, previous.rect.height);
}

static int AlignOffset(int available, int size, UiAlign alignment)
{
    if (alignment == UI_ALIGN_END)
        return available - size;
    return alignment == UI_ALIGN_CENTER ? (available - size) / 2 : 0;
}

static void AlignedText(UiContext *ui, UiRect rect, const char *text, int offset, Color color,
                        UiTextAlignment alignment)
{
    int width = UiTextWidth(ui, text);
    int x = rect.x + AlignOffset(rect.width, width, alignment.horizontal) + offset;
    int y = rect.y + AlignOffset(rect.height, ui->theme.fontSize, alignment.vertical) + offset;
    UiDrawTextRaw(ui, x, y, text, color);
}

bool UiButtonControl(UiContext *ui, UiRect rect, const char *label, uint64_t id,
                     bool enabled, bool interactive, bool forcedDown, bool allowWhileMenuOpen,
                     bool toggleVisual, UiTextAlignment alignment)
{
    if (!ui || !ui->state || !label)
        return false;
    UiState *state = ui->state;
    bool hot = enabled && UiHit(ui, rect);
    if (hot && interactive)
        UiMarkMouse(ui);
    bool inputAllowed = allowWhileMenuOpen || UiInputAllowed(ui);
    if (interactive && inputAllowed && hot && state->input.mousePressed[MOUSE_BUTTON_LEFT] &&
        !state->activeId)
        state->activeId = id;
    // A button that stops taking input mid-press neither shows the press nor reports the click.
    bool held = interactive && state->activeId == id && state->input.mouseDown[MOUSE_BUTTON_LEFT];
    bool clicked = interactive && state->activeId == id && hot &&
                   state->input.mouseReleased[MOUSE_BUTTON_LEFT];
    Color text = enabled ? ui->theme.black : ui->theme.darkGrey;
    bool down = (toggleVisual && clicked) ? !forcedDown : (held || forcedDown);
    // The control's own 1 px bevel: lit top-left at rest, inverted while held, face grey either way.
    if (down)
        UiDrawIndent(ui, rect);
    else
        UiDrawOutset(ui, rect);
    UiRect inside = UiRectInset(rect, down ? ui->theme.indentWidth : ui->theme.outsetWidth);
    UiRect textRect = inside;
    textRect.x += ui->theme.padding;
    textRect.width = MaxInt(0, textRect.width - ui->theme.padding * 2);
    UiClipState previous = UiPushClip(ui, inside);
    AlignedText(ui, textRect, label, down ? 1 : 0, text, alignment);
    UiRestoreClip(ui, previous);
    return clicked;
}

bool UiButton(UiContext *ui, UiRect rect, const char *label)
{
    return UiButtonEx(ui, rect, label, UI_BUTTON_DEFAULT);
}

bool UiButtonEx(UiContext *ui, UiRect rect, const char *label, UiButtonFlags flags)
{
    return UiButtonAligned(ui, rect, label, flags,
                           (UiTextAlignment){UI_ALIGN_CENTER, UI_ALIGN_CENTER});
}

bool UiButtonAligned(UiContext *ui, UiRect rect, const char *label, UiButtonFlags flags,
                     UiTextAlignment alignment)
{
    if (!ui || !ui->state || !label)
        return false;
    // A control belongs in an indent, so a plain button brings its own tight one. UI_BUTTON_BARE is
    // the explicit override for a button already sharing a group's indent.
    UiRect button = rect;
    if (!(flags & UI_BUTTON_BARE))
    {
        UiDrawIndent(ui, rect);
        button = UiRectInset(rect, ui->theme.indentWidth);
    }
    return UiButtonControl(ui, button, label,
                           UiTakeId(ui, UiLabelId(ui, label, 0x425554544f4eULL), 0x425554544f4eULL),
                           !(flags & UI_BUTTON_DISABLED),
                           !(flags & (UI_BUTTON_DISABLED | UI_BUTTON_NO_INPUT)),
                           flags & UI_BUTTON_DOWN, false,
                           flags & UI_BUTTON_TOGGLE_VISUAL, alignment);
}

bool UiButtonBare(UiContext *ui, UiRect rect, const char *label)
{
    return UiButtonEx(ui, rect, label, UI_BUTTON_BARE);
}

bool UiToggleButton(UiContext *ui, UiRect rect, const char *label, bool *value)
{
    if (!value)
        return false;
    UiButtonFlags flags = UI_BUTTON_TOGGLE_VISUAL;
    if (*value)
        flags = (UiButtonFlags)(flags | UI_BUTTON_DOWN);
    bool changed = UiButtonEx(ui, rect, label, flags);
    if (changed)
        *value = !*value;
    return changed;
}

void UiDrawTitleBar(UiContext *ui, UiRect rect, const char *title)
{
    if (!ui || !ui->state || rect.width <= 0 || rect.height <= 0)
        return;
    UiFill(ui, (UiRect){rect.x, rect.y, rect.width, rect.height}, ui->theme.darkGrey);
    UiFill(ui, (UiRect){rect.x, rect.y + rect.height - 1, rect.width, 1}, ui->theme.black);
    if (title)
        UiDrawShadowText(ui, rect.x + ui->theme.padding,
                         rect.y + (rect.height - ui->theme.fontSize) / 2,
                         title, ui->theme.white);
}

bool UiSlider(UiContext *ui, UiRect rect, float *value, float minimum, float maximum)
{
    return UiSliderEx(ui, rect, value, minimum, maximum, true);
}

bool UiSliderEx(UiContext *ui, UiRect rect, float *value, float minimum, float maximum,
                bool interactive)
{
    if (!ui || !ui->state || !value || !isfinite(minimum) || !isfinite(maximum) || maximum <= minimum)
        return false;
    UiState *state = ui->state;
    uint64_t id = UiTakeId(ui, UiPointerId(value, 0x534c49444552ULL), 0x534c49444552ULL);
    bool hot = interactive && UiHit(ui, rect);
    if (hot || (interactive && state->activeId == id))
        UiMarkMouse(ui);
    if (interactive && UiInputAllowed(ui) && hot && state->input.mousePressed[MOUSE_BUTTON_LEFT] &&
        !state->activeId)
        state->activeId = id;
    UiRect well = UiRectInset(rect, ui->theme.indentWidth);
    bool changed = false;
    if (interactive && state->activeId == id && state->input.mouseDown[MOUSE_BUTTON_LEFT])
    {
        int span = MaxInt(1, well.width - ui->theme.sliderKnobWidth);
        float fraction =
            (state->input.mousePosition.x - well.x - ui->theme.sliderKnobWidth * 0.5f) / span;
        if (fraction < 0)
            fraction = 0;
        if (fraction > 1)
            fraction = 1;
        float next = minimum + fraction * (maximum - minimum);
        changed = next != *value;
        *value = next;
    }
    UiDrawIndent(ui, rect);
    if (well.width > 0 && well.height > 0)
        UiFill(ui, (UiRect){well.x, well.y, well.width, well.height}, RecessedFace(&ui->theme));
    float fraction = (*value - minimum) / (maximum - minimum);
    if (fraction < 0)
        fraction = 0;
    if (fraction > 1)
        fraction = 1;
    int knobX = well.x + (int)lroundf(fraction * (well.width - ui->theme.sliderKnobWidth));
    UiDrawOutset(ui, (UiRect){knobX, well.y, ui->theme.sliderKnobWidth, well.height});
    return changed;
}

bool UiCheckbox(UiContext *ui, UiRect rect, const char *label, bool *value)
{
    return UiCheckboxEx(ui, rect, label, value, true);
}

bool UiCheckboxEx(UiContext *ui, UiRect rect, const char *label, bool *value, bool interactive)
{
    if (!ui || !ui->state || !label || !value)
        return false;
    UiState *state = ui->state;
    uint64_t id = UiTakeId(ui, UiPointerId(value, 0x434845434bULL), 0x434845434bULL);
    bool hot = interactive && UiHit(ui, rect);
    if (hot)
        UiMarkMouse(ui);
    if (interactive && UiInputAllowed(ui) && hot && state->input.mousePressed[MOUSE_BUTTON_LEFT] &&
        !state->activeId)
        state->activeId = id;
    bool changed = interactive && state->activeId == id && hot &&
                   state->input.mouseReleased[MOUSE_BUTTON_LEFT];
    if (changed)
        *value = !*value;
    int size = MinInt(ui->theme.checkboxSize, rect.height);
    UiRect box = {rect.x, rect.y + (rect.height - size) / 2, size, size};
    UiDrawIndent(ui, box);
    if (*value)
    {
        int inset = ui->theme.indentWidth + 3;
        UiFill(ui, UiRectInset(box, inset), ui->theme.black);
    }
    UiDrawTextRaw(ui, box.x + box.width + ui->theme.padding,
                  rect.y + (rect.height - ui->theme.fontSize) / 2, label, ui->theme.black);
    return changed;
}

// Single-line editing over a caller-owned buffer: caret, selection, clipboard, mouse. Offsets are
// byte offsets that always land on a codepoint boundary.
static int FieldStepBack(const char *text, int index)
{
    if (index <= 0)
        return 0;
    index--;
    while (index > 0 && ((unsigned char)text[index] & 0xc0U) == 0x80U)
        index--;
    return index;
}

static int FieldStepForward(const char *text, int index)
{
    int length = (int)strlen(text);
    if (index >= length)
        return length;
    index++;
    while (index < length && ((unsigned char)text[index] & 0xc0U) == 0x80U)
        index++;
    return index;
}

// Measuring a prefix without a copy: the terminator is put back immediately.
static int FieldPrefixWidth(UiContext *ui, char *text, int index)
{
    char held = text[index];
    text[index] = '\0';
    int width = UiTextWidth(ui, text);
    text[index] = held;
    return width;
}

static int FieldIndexAt(UiContext *ui, char *text, int x)
{
    int length = (int)strlen(text);
    int best = 0;
    int bestDistance = -1;
    for (int index = 0; index <= length; index = FieldStepForward(text, index))
    {
        int distance = FieldPrefixWidth(ui, text, index) - x;
        if (distance < 0)
            distance = -distance;
        if (bestDistance < 0 || distance < bestDistance)
        {
            bestDistance = distance;
            best = index;
        }
        if (index == length)
            break;
    }
    return best;
}

static void FieldRemove(char *text, int from, int to)
{
    int length = (int)strlen(text);
    if (from >= to || from < 0 || to > length)
        return;
    memmove(text + from, text + to, (size_t)(length - to) + 1);
}

static bool FieldInsert(char *text, size_t capacity, int at, const char *insert, int bytes)
{
    int length = (int)strlen(text);
    if (bytes <= 0 || (size_t)(length + bytes) >= capacity)
        return false;
    memmove(text + at + bytes, text + at, (size_t)(length - at) + 1);
    memcpy(text + at, insert, (size_t)bytes);
    return true;
}

bool UiTextField(UiContext *ui, UiRect rect, char *text, size_t capacity)
{
    if (!ui || !ui->state || !text || capacity == 0)
        return false;
    EnsureTextGlyphs(ui, text);
    UiState *state = ui->state;
    uint64_t id = UiPointerId(text, 0x544558544649454cULL);
    bool hot = UiHit(ui, rect);
    if (hot)
        UiMarkMouse(ui);
    // Padding is horizontal breathing room only: insetting the height as well would clip the tops
    // of the glyphs, which costs an accent even where it leaves ASCII looking fine.
    UiRect content = {rect.x + ui->theme.indentWidth + ui->theme.padding,
                      rect.y + ui->theme.indentWidth,
                      MaxInt(0, rect.width - (ui->theme.indentWidth + ui->theme.padding) * 2),
                      MaxInt(0, rect.height - ui->theme.indentWidth * 2)};
    int length = (int)strlen(text);

    if (UiInputAllowed(ui) && hot && state->input.mousePressed[MOUSE_BUTTON_LEFT])
    {
        if (state->focusedId != id)
            state->scroll = 0;
        state->focusedId = id;
        state->focusClaimed = true;
        state->caret = FieldIndexAt(ui, text,
                                   (int)state->input.mousePosition.x - content.x + state->scroll);
        state->selection = state->caret;
        state->selecting = true;
    }
    if (!state->input.mouseDown[MOUSE_BUTTON_LEFT])
        state->selecting = false;
    bool focused = state->focusedId == id;
    state->keyboardConsumed |= focused;
    state->focusSeen |= focused;
    if (focused && state->selecting && state->input.mouseDown[MOUSE_BUTTON_LEFT])
        state->caret = FieldIndexAt(ui, text,
                                   (int)state->input.mousePosition.x - content.x + state->scroll);

    bool changed = false;
    if (focused)
    {
        bool control = state->input.down[KEY_LEFT_CONTROL] || state->input.down[KEY_RIGHT_CONTROL];
        bool shift = state->input.down[KEY_LEFT_SHIFT] || state->input.down[KEY_RIGHT_SHIFT];
        state->caret = state->caret < 0 ? 0 : (state->caret > length ? length : state->caret);
        state->selection =
            state->selection < 0 ? 0 : (state->selection > length ? length : state->selection);
        int from = state->caret < state->selection ? state->caret : state->selection;
        int to = state->caret < state->selection ? state->selection : state->caret;

        if (control && state->input.pressed[KEY_A])
        {
            state->selection = 0;
            state->caret = length;
        }
        else if (control && (state->input.pressed[KEY_C] || state->input.pressed[KEY_X]) && to > from)
        {
            char held = text[to];
            text[to] = '\0';
            SetClipboardText(text + from);
            text[to] = held;
            if (state->input.pressed[KEY_X])
            {
                FieldRemove(text, from, to);
                state->caret = state->selection = from;
                changed = true;
            }
        }
        else if (control && state->input.pressed[KEY_V])
        {
            const char *paste = GetClipboardText();
            if (paste)
            {
                changed = to > from;
                FieldRemove(text, from, to);
                state->caret = state->selection = from;
                for (const char *c = paste; *c;)
                {
                    int bytes = 0;
                    int codepoint = GetCodepointNext(c, &bytes);
                    const char *character = c;
                    c += bytes;
                    if (codepoint < 32 || (codepoint >= 127 && codepoint < 160))
                        continue;
                    // Insert whole characters, never a partial UTF-8 sequence at the buffer limit.
                    if (!FieldInsert(text, capacity, state->caret, character, bytes))
                        break;
                    state->caret += bytes;
                    changed = true;
                }
                state->selection = state->caret;
                EnsureTextGlyphs(ui, text);
            }
        }
        else if (state->input.pressed[KEY_LEFT] || state->input.pressed[KEY_RIGHT])
        {
            bool forward = state->input.pressed[KEY_RIGHT];
            if (!shift && to > from)
                state->caret = forward ? to : from;
            else
                state->caret = forward ? FieldStepForward(text, state->caret)
                                       : FieldStepBack(text, state->caret);
            if (!shift)
                state->selection = state->caret;
        }
        else if (state->input.pressed[KEY_HOME] || state->input.pressed[KEY_END])
        {
            state->caret = state->input.pressed[KEY_END] ? length : 0;
            if (!shift)
                state->selection = state->caret;
        }
        else if (state->input.pressed[KEY_BACKSPACE] || state->input.pressed[KEY_DELETE])
        {
            if (to > from)
                FieldRemove(text, from, to);
            else if (state->input.pressed[KEY_BACKSPACE] && state->caret > 0)
            {
                from = FieldStepBack(text, state->caret);
                FieldRemove(text, from, state->caret);
            }
            else if (state->input.pressed[KEY_DELETE] && state->caret < length)
                FieldRemove(text, state->caret, FieldStepForward(text, state->caret));
            state->caret = state->selection = from;
            changed = true;
        }

        for (int i = 0; i < state->input.textCount; i++)
        {
            int codepoint = state->input.text[i];
            if (codepoint < 32 || codepoint == 127 || control)
                continue;
            int bytes = 0;
            const char *encoded = CodepointToUTF8(codepoint, &bytes);
            from = state->caret < state->selection ? state->caret : state->selection;
            to = state->caret < state->selection ? state->selection : state->caret;
            if (to > from)
            {
                FieldRemove(text, from, to);
                state->caret = state->selection = from;
            }
            if (FieldInsert(text, capacity, state->caret, encoded, bytes))
            {
                state->caret += bytes;
                state->selection = state->caret;
                changed = true;
            }
        }
        if (state->input.pressed[KEY_ENTER] || state->input.pressed[KEY_ESCAPE])
        {
            state->focusedId = 0;
            focused = false;
        }
    }

    UiDrawIndent(ui, rect);
    UiClipState previous = UiPushClip(ui, content);
    int y = rect.y + (rect.height - ui->theme.fontSize) / 2;
    if (focused)
    {
        // Keep the caret inside the visible run of the field.
        int caretX = FieldPrefixWidth(ui, text, state->caret);
        if (caretX - state->scroll > content.width - 1)
            state->scroll = caretX - content.width + 1;
        if (caretX - state->scroll < 0)
            state->scroll = caretX;
        int total = UiTextWidth(ui, text);
        if (state->scroll > total - content.width)
            state->scroll = total - content.width;
        if (state->scroll < 0)
            state->scroll = 0;

        int from = state->caret < state->selection ? state->caret : state->selection;
        int to = state->caret < state->selection ? state->selection : state->caret;
        if (to > from)
        {
            int left = content.x + FieldPrefixWidth(ui, text, from) - state->scroll;
            int right = content.x + FieldPrefixWidth(ui, text, to) - state->scroll;
            UiFill(ui, (UiRect){left, y + ui->theme.textOffsetY, right - left, ui->theme.fontSize}, ui->theme.darkGrey);
        }
        UiDrawTextRaw(ui, content.x - state->scroll, y, text, ui->theme.black);
        if (((int)(GetTime() * 2.0) & 1) == 0)
            UiFill(ui, (UiRect){content.x + caretX - state->scroll, y + ui->theme.textOffsetY, 1, ui->theme.fontSize}, ui->theme.black);
    }
    else
        UiDrawTextRaw(ui, content.x, y, text, ui->theme.black);
    UiRestoreClip(ui, previous);
    return changed;
}

bool UiTextFieldActive(const UiContext *ui)
{
    return ui && ui->state && ui->state->focusedId != 0;
}

bool UiTextFieldFocused(const UiContext *ui, const char *text)
{
    return ui && ui->state && text &&
           ui->state->focusedId == UiPointerId(text, 0x544558544649454cULL);
}

void UiLabel(UiContext *ui, UiRect rect, const char *text)
{
    UiLabelAligned(ui, rect, text, (UiTextAlignment){UI_ALIGN_START, UI_ALIGN_CENTER});
}

void UiLabelAligned(UiContext *ui, UiRect rect, const char *text, UiTextAlignment alignment)
{
    if (!ui || !ui->state || !text)
        return;
    UiClipState previous = UiPushClip(ui, rect);
    AlignedText(ui, rect, text, 0, ui->theme.black, alignment);
    UiRestoreClip(ui, previous);
}

int UiLabelWrapped(UiContext *ui, UiRect rect, const char *text)
{
    if (!ui || !ui->state || !text)
        return 0;
    int pitch = ui->theme.itemHeight, lines = 0;
    char line[256];
    while (*text && (lines + 1) * pitch <= rect.height)
    {
        // The longest prefix that fits, remembering the last end that falls before a space or break.
        int length = 0, fit = 0;
        while (text[length] && text[length] != '\n' && length < (int)sizeof line - 1)
        {
            memcpy(line, text, (size_t)length + 1);
            line[length + 1] = 0;
            if (UiTextWidth(ui, line) > rect.width)
                break;
            length++;
            if (text[length] == ' ' || text[length] == '\n' || !text[length])
                fit = length;
        }
        if (!fit && *text != '\n')
            fit = length ? length : 1;
        memcpy(line, text, (size_t)fit);
        line[fit] = 0;
        UiLabel(ui, (UiRect){rect.x, rect.y + lines * pitch, rect.width, pitch}, line);
        lines++;
        text += fit;
        while (*text == ' ')
            text++;
        if (*text == '\n')
            text++;
    }
    return lines;
}

void UiIndent(UiContext *ui, UiRect rect, UiContentFn draw, void *user)
{
    if (!ui || !ui->state)
        return;
    UiDrawIndent(ui, rect);
    if (UiHit(ui, rect))
        UiMarkMouse(ui);
    UiRect content = UiRectInset(rect, ui->theme.indentWidth);
    UiClipState previous = UiPushClip(ui, content);
    if (draw && content.width > 0 && content.height > 0)
        draw(ui, content, user);
    UiRestoreClip(ui, previous);
}
