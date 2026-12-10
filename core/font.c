/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "font.h"

#include "bin_assets.h"
#include "file.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* Compiled .font_c runtime: the container is verified headlessly by TrenchFontCRead, the glyph
   arrays are copied out, and the RGBA8 atlas goes up as one point-filtered texture. A solid
   white texel inside that same atlas (whiteRec) is what solid rectangles and nine-slices
   stretch, so text and rects batch into a single rlgl draw call. Glyph lookup is a binary
   search: TrenchFontCValidate guarantees strictly ascending codepoints. */

static bool TexelCovered(const TrenchFontCData *c, uint32_t x, uint32_t y)
{
    for (uint32_t i = 0; i < c->glyphCount; i++)
    {
        const TrenchFontCGlyph *g = &c->glyphs[i];
        if (x >= g->x && x < (uint32_t)g->x + g->w && y >= g->y && y < (uint32_t)g->y + g->h)
            return true;
    }
    return false;
}

static bool TexelWhite(const unsigned char *pixels, uint32_t atlasWidth, uint32_t x, uint32_t y)
{
    const unsigned char *p = pixels + ((size_t)y * atlasWidth + x) * 4;
    return p[0] == 255 && p[1] == 255 && p[2] == 255 && p[3] == 255;
}

/* Finds the atlas's solid white texel without disturbing any glyph. The header's recorded white
   pixel is preferred when it really is opaque white; otherwise the atlas is scanned back from
   the bottom-right corner for an existing white texel outside every glyph rect, or for any
   unused texel to stamp white in a private copy of the pixels. */
static bool FindWhiteTexel(const TrenchFontCData *c, unsigned char **pixels, bool *copied,
                           uint32_t *outX, uint32_t *outY)
{
    uint32_t w = c->header.atlas_width, h = c->header.atlas_height;
    *copied = false;
    if (w == 0u || h == 0u || (size_t)w > SIZE_MAX / (size_t)h)
        return false;
    size_t total = (size_t)w * (size_t)h;
    if (total > SIZE_MAX / 4u)
        return false;
    if (c->header.white_x < w && c->header.white_y < h &&
        TexelWhite(c->pixels, w, c->header.white_x, c->header.white_y))
    {
        *pixels = (unsigned char *)c->pixels;
        *outX = c->header.white_x;
        *outY = c->header.white_y;
        return true;
    }

    uint8_t *cov = (uint8_t *)calloc((total + 7u) / 8u, 1u);
    if (cov)
    {
        for (uint32_t i = 0; i < c->glyphCount; i++)
        {
            const TrenchFontCGlyph *g = &c->glyphs[i];
            uint32_t x0 = g->x;
            uint32_t y0 = g->y;
            if (x0 >= w || y0 >= h)
                continue;
            uint32_t x1 = (g->w <= w - x0) ? (x0 + g->w) : w;
            uint32_t y1 = (g->h <= h - y0) ? (y0 + g->h) : h;
            for (uint32_t gy = y0; gy < y1; gy++)
            {
                size_t row = (size_t)gy * (size_t)w;
                for (uint32_t gx = x0; gx < x1; gx++)
                {
                    size_t bit = row + gx;
                    cov[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
                }
            }
        }
    }

    uint32_t stampX = 0, stampY = 0;
    bool haveStamp = false;
    for (size_t i = total; i > 0u; i--)
    {
        size_t idx = i - 1u;
        uint32_t x = (uint32_t)(idx % (size_t)w);
        uint32_t y = (uint32_t)(idx / (size_t)w);
        bool covered = cov ? (((cov[idx >> 3] >> (idx & 7u)) & 1u) != 0u) : TexelCovered(c, x, y);
        if (covered)
            continue;
        if (TexelWhite(c->pixels, w, x, y))
        {
            free(cov);
            *pixels = (unsigned char *)c->pixels;
            *outX = x;
            *outY = y;
            return true;
        }
        if (!haveStamp)
        {
            haveStamp = true;
            stampX = x;
            stampY = y;
        }
    }
    free(cov);
    if (!haveStamp)
        return false; /* every texel belongs to a glyph and none is white: no room for a quad */
    size_t bytes = total * 4u;
    unsigned char *copy = (unsigned char *)malloc(bytes);
    if (!copy)
        return false;
    memcpy(copy, c->pixels, bytes);
    unsigned char *p = copy + ((size_t)stampY * w + stampX) * 4;
    p[0] = p[1] = p[2] = p[3] = 255;
    *pixels = copy;
    *copied = true;
    *outX = stampX;
    *outY = stampY;
    return true;
}

static int FontBinarySearchGlyph(const CoreFont *font, uint32_t codepoint)
{
    if (!font || !font->codepoints || font->glyphCount == 0)
        return -1;
    uint32_t lo = 0, hi = font->glyphCount;
    while (lo < hi)
    {
        uint32_t mid = lo + (hi - lo) / 2;
        if (font->codepoints[mid] == codepoint)
            return (int)mid;
        if (font->codepoints[mid] < codepoint)
            lo = mid + 1;
        else
            hi = mid;
    }
    return -1;
}

static bool FontLoadBytes(CoreFont *font, const unsigned char *data, size_t size)
{
    *font = (CoreFont){0};
    if (!data || size > UINT32_MAX)
        return false;
    TrenchBinView view;
    TrenchFontCData c;
    if (!TrenchBinViewOpen(&view, data, (uint32_t)size, TRENCH_MAGIC_FNTC) ||
        !TrenchFontCRead(&view, &c))
        return false;
    if (c.header.atlas_width > INT_MAX || c.header.atlas_height > INT_MAX ||
        c.header.base_size == 0 || c.header.line_height == 0 ||
        c.header.base_size > (uint32_t)INT_MAX || c.header.line_height > (uint32_t)INT_MAX)
        return false;
    uint32_t n = c.glyphCount;
    if (n)
    {
        font->codepoints = (uint32_t *)malloc((size_t)n * sizeof *font->codepoints);
        font->srcRects = (Rectangle *)malloc((size_t)n * sizeof *font->srcRects);
        font->offsets = (Vector2 *)malloc((size_t)n * sizeof *font->offsets);
        font->advances = (float *)malloc((size_t)n * sizeof *font->advances);
        if (!font->codepoints || !font->srcRects || !font->offsets || !font->advances)
        {
            CoreFontFree(font);
            return false;
        }
        for (uint32_t i = 0; i < n; i++)
        {
            const TrenchFontCGlyph *g = &c.glyphs[i];
            font->codepoints[i] = g->codepoint;
            font->srcRects[i] = (Rectangle){(float)g->x, (float)g->y, (float)g->w, (float)g->h};
            font->offsets[i] = (Vector2){(float)g->xoff, (float)g->yoff};
            font->advances[i] = (float)g->xadvance;
        }
    }
    unsigned char *pixels = NULL;
    bool copied = false;
    uint32_t whiteX = 0, whiteY = 0;
    if (!FindWhiteTexel(&c, &pixels, &copied, &whiteX, &whiteY))
    {
        CoreFontFree(font);
        return false;
    }
    Image image = {pixels, (int)c.header.atlas_width, (int)c.header.atlas_height, 1,
                   PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    Texture2D atlas = LoadTextureFromImage(image);
    if (copied)
        free(pixels);
    if (!atlas.id)
    {
        CoreFontFree(font);
        return false;
    }
    SetTextureFilter(atlas, TEXTURE_FILTER_POINT);
    font->atlas = atlas;
    /* A degenerate source rect at the texel centre: every fragment of a stretched quad samples
       exactly this one pure-white texel, whatever the destination size. */
    font->whiteRec = (Rectangle){(float)whiteX + 0.5f, (float)whiteY + 0.5f, 0.0f, 0.0f};
    font->lineHeight = (int)c.header.line_height;
    font->baseSize = (int)c.header.base_size;
    font->glyphCount = n;
    for (uint32_t cp = 0u; cp < 128u; cp++)
        font->ascii_lut[cp] = (int32_t)FontBinarySearchGlyph(font, cp);
    font->fallback_index = font->ascii_lut[(uint32_t)'?'];
    return true;
}

bool CoreFontLoad(CoreFont *font, const char *path)
{
    if (!font)
        return false;
    *font = (CoreFont){0};
    if (!path)
        return false;
    size_t size = 0;
    unsigned char *data = CoreReadData(path, &size);
    if (!data)
        return false;
    bool ok = FontLoadBytes(font, data, size);
    CoreFreeData(data);
    return ok;
}

bool CoreFontLoadDefault(CoreFont *font)
{
    if (!font)
        return false;
    *font = (CoreFont){0};
    /* In-tree, beside a deployed binary, and inside an installed SDK share tree: CoreReadData
       resolves each through the data root, so the first one that exists wins. */
    static const char *const candidates[] = {
        "core/fonts/unifont-17.0.04.bdf.font_c",
        "fonts/unifont-17.0.04.bdf.font_c",
        "share/engine/fonts/unifont-17.0.04.bdf.font_c",
    };
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++)
    {
        size_t size = 0;
        unsigned char *data = CoreReadData(candidates[i], &size);
        if (!data)
            continue;
        bool ok = FontLoadBytes(font, data, size);
        CoreFreeData(data);
        if (ok)
            return true;
    }
    return false;
}

void CoreFontFree(CoreFont *font)
{
    if (!font)
        return;
    if (font->atlas.id)
        UnloadTexture(font->atlas);
    free(font->codepoints);
    free(font->srcRects);
    free(font->offsets);
    free(font->advances);
    *font = (CoreFont){0};
}

int CoreFontGlyphIndex(const CoreFont *font, uint32_t codepoint)
{
    if (!font || !font->codepoints || font->glyphCount == 0)
        return -1;
    if (codepoint < 128u)
        return (int)font->ascii_lut[codepoint];
    return FontBinarySearchGlyph(font, codepoint);
}

/* ---- UTF-8 ------------------------------------------------------------------------------------ */
/* One codepoint per call; invalid bytes (bad continuation, overlong, surrogate, out of range)
   decode as '?' and consume a single byte, so a damaged string never desynchronises the walk. */
static const char *DecodeUtf8(const char *s, uint32_t *codepoint)
{
    const unsigned char *p = (const unsigned char *)s;
    uint32_t c = p[0];
    int extra;
    uint32_t min;
    if (c < 0x80u)
    {
        *codepoint = c;
        return s + 1;
    }
    else if ((c & 0xE0u) == 0xC0u)
    {
        c &= 0x1Fu;
        extra = 1;
        min = 0x80u;
    }
    else if ((c & 0xF0u) == 0xE0u)
    {
        c &= 0x0Fu;
        extra = 2;
        min = 0x800u;
    }
    else if ((c & 0xF8u) == 0xF0u)
    {
        c &= 0x07u;
        extra = 3;
        min = 0x10000u;
    }
    else
    {
        *codepoint = '?';
        return s + 1;
    }
    for (int i = 1; i <= extra; i++)
    {
        if ((p[i] & 0xC0u) != 0x80u)
        {
            *codepoint = '?';
            return s + 1;
        }
        c = (c << 6) | (p[i] & 0x3Fu);
    }
    if (c < min || c > 0x10FFFFu || (c >= 0xD800u && c <= 0xDFFFu))
    {
        *codepoint = '?';
        return s + 1;
    }
    *codepoint = c;
    return s + (extra + 1);
}

static float FontScale(const CoreFont *font, float fontSize)
{
    return font->baseSize > 0 ? fontSize / (float)font->baseSize : 1.0f;
}

Vector2 CoreFontMeasure(const CoreFont *font, const char *utf8, float fontSize, float spacing)
{
    if (!font || !utf8)
        return (Vector2){0, 0};
    float scale = FontScale(font, fontSize);
    float line = 0, width = 0;
    int lines = 1;
    int fallback = (int)font->fallback_index;
    for (const char *s = utf8; *s;)
    {
        uint32_t cp;
        s = DecodeUtf8(s, &cp);
        if (cp == '\n')
        {
            width = line > width ? line : width;
            line = 0;
            lines++;
            continue;
        }
        int idx = CoreFontGlyphIndex(font, cp);
        if (idx < 0)
            idx = fallback;
        if (idx >= 0)
            line += font->advances[idx] * scale + spacing;
    }
    width = line > width ? line : width;
    return (Vector2){width, (float)lines * (float)font->lineHeight * scale};
}

void CoreFontDrawText(const CoreFont *font, const char *utf8, Vector2 pos, float fontSize,
                      float spacing, Color tint)
{
    if (!font || !utf8 || !font->atlas.id)
        return;
    float scale = FontScale(font, fontSize);
    float lineStep = (float)font->lineHeight * scale;
    Vector2 pen = pos;
    int fallback = (int)font->fallback_index;
    for (const char *s = utf8; *s;)
    {
        uint32_t cp;
        s = DecodeUtf8(s, &cp);
        if (cp == '\n')
        {
            pen.x = pos.x;
            pen.y += lineStep;
            continue;
        }
        int idx = CoreFontGlyphIndex(font, cp);
        if (idx < 0)
            idx = fallback;
        if (idx < 0)
            continue;
        Rectangle src = font->srcRects[idx];
        if (src.width > 0.0f && src.height > 0.0f)
        {
            Vector2 off = font->offsets[idx];
            Rectangle dst = {pen.x + off.x * scale, pen.y + off.y * scale, src.width * scale,
                             src.height * scale};
            DrawTexturePro(font->atlas, src, dst, (Vector2){0, 0}, 0.0f, tint);
        }
        pen.x += font->advances[idx] * scale + spacing;
    }
}

void CoreFontDrawRect(const CoreFont *font, Rectangle rect, Color tint)
{
    if (!font || !font->atlas.id)
        return;
    /* Staying on the font atlas is what lets rects and text share one rlgl draw call. */
    DrawTexturePro(font->atlas, font->whiteRec, rect, (Vector2){0, 0}, 0.0f, tint);
}

static void DrawPatch(Texture2D tex, float sx, float sy, float sw, float sh, float dx, float dy,
                      float dw, float dh, Color tint)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return;
    DrawTexturePro(tex, (Rectangle){sx, sy, sw, sh}, (Rectangle){dx, dy, dw, dh},
                   (Vector2){0, 0}, 0.0f, tint);
}

void CoreFontDrawNineSlice(const CoreFont *font, Texture2D tex, Rectangle src, int left, int top,
                           int right, int bottom, Rectangle dst, Color tint)
{
    if (!font)
        return;
    if (tex.id == 0)
    {
        /* No texture of its own: one solid quad from the font atlas's white texel. The patch
           guards below require a nonzero source, which the degenerate white rect deliberately
           is not, so this path draws and returns before them. */
        if (font->atlas.id && dst.width > 0 && dst.height > 0)
            DrawTexturePro(font->atlas, font->whiteRec, dst, (Vector2){0, 0}, 0.0f, tint);
        return;
    }
    if (!tex.id || src.width <= 0 || src.height <= 0 || dst.width <= 0 || dst.height <= 0)
        return;
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right < 0)
        right = 0;
    if (bottom < 0)
        bottom = 0;
    /* Borders wider than the patch they come from shrink proportionally, on both axes. */
    float sl = (float)left, sr = (float)right, st = (float)top, sb = (float)bottom;
    if (sl + sr > src.width)
    {
        float k = src.width / (sl + sr);
        sl *= k;
        sr *= k;
    }
    if (st + sb > src.height)
    {
        float k = src.height / (st + sb);
        st *= k;
        sb *= k;
    }
    float dl = (float)left, dr = (float)right, dt = (float)top, db = (float)bottom;
    if (dl + dr > dst.width)
    {
        float k = dst.width / (dl + dr);
        dl *= k;
        dr *= k;
    }
    if (dt + db > dst.height)
    {
        float k = dst.height / (dt + db);
        dt *= k;
        db *= k;
    }
    float sx1 = src.x + sl, sx2 = src.x + src.width - sr;
    float sy1 = src.y + st, sy2 = src.y + src.height - sb;
    float dx1 = dst.x + dl, dx2 = dst.x + dst.width - dr;
    float dy1 = dst.y + dt, dy2 = dst.y + dst.height - db;
    float smw = sx2 - sx1, smh = sy2 - sy1, dmw = dx2 - dx1, dmh = dy2 - dy1;
    /* corners */
    DrawPatch(tex, src.x, src.y, sl, st, dst.x, dst.y, dl, dt, tint);
    DrawPatch(tex, sx2, src.y, sr, st, dx2, dst.y, dr, dt, tint);
    DrawPatch(tex, src.x, sy2, sl, sb, dst.x, dy2, dl, db, tint);
    DrawPatch(tex, sx2, sy2, sr, sb, dx2, dy2, dr, db, tint);
    /* edges */
    DrawPatch(tex, sx1, src.y, smw, st, dx1, dst.y, dmw, dt, tint);
    DrawPatch(tex, sx1, sy2, smw, sb, dx1, dy2, dmw, db, tint);
    DrawPatch(tex, src.x, sy1, sl, smh, dst.x, dy1, dl, dmh, tint);
    DrawPatch(tex, sx2, sy1, sr, smh, dx2, dy1, dr, dmh, tint);
    /* centre */
    DrawPatch(tex, sx1, sy1, smw, smh, dx1, dy1, dmw, dmh, tint);
}