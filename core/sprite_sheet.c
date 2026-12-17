/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "sprite_sheet.h"
#include "core/bin_assets.h"
#include "core/trench_verified.h"
#include "file.h"
#include <limits.h>
#include "texture.h"
#include "rlgl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A compiled .spr_c carries the META/FRAM/PIXL sections of core/bin_assets.h plus one SPRM record
   for the grid and playback fields TrenchSprCMeta has no room for. TrenchSprCValidate ignores the
   extra section, so the container stays a verified .spr_c for every other reader. */
#define SPR_C_GRID_TAG TRENCH_FOURCC('S', 'P', 'R', 'M')
typedef struct SpriteSheetCGrid
{
    uint32_t cellWidth, cellHeight, columns, rows, frameCount;
    float fps;
    uint32_t anchorX, anchorY;
    uint32_t flags; /* bit 0: loop */
} SpriteSheetCGrid;

/* The rules SpriteSheetWriteMeta and the text parser enforce, in one place so a compiled sheet
   cannot describe a grid the text path would refuse. */
static bool SpriteSheetMetaValid(const SpriteSheetMeta *m)
{
    return m->cellWidth >= 1 && m->cellHeight >= 1 && m->columns >= 1 && m->rows >= 1 &&
           m->frameCount >= 1 &&
           (uint64_t)m->frameCount <= (uint64_t)m->columns * (uint64_t)m->rows &&
           isfinite(m->fps) && m->fps > 0 && m->anchorX >= 0 && m->anchorY >= 0 &&
           m->anchorX <= m->cellWidth && m->anchorY <= m->cellHeight;
}
static bool ParseInt(const char *value, int *out)
{
    char *end;
    long n = strtol(value, &end, 10);
    if (end == value || *end || n < 1 || n > 100000)
        return false;
    *out = (int)n;
    return true;
}
static bool ParseOffset(const char *value, int *out)
{
    char *end;
    long n = strtol(value, &end, 10);
    if (end == value || *end || n < 0 || n > 100000)
        return false;
    *out = (int)n;
    return true;
}
static bool ParseFps(const char *value, float *out)
{
    char *end;
    float f = strtof(value, &end);
    if (end == value || *end || !isfinite(f) || f <= 0)
        return false;
    *out = f;
    return true;
}
static bool ParseBool(const char *value, bool *out)
{
    if (!strcmp(value, "true") || !strcmp(value, "1"))
    {
        *out = true;
        return true;
    }
    if (!strcmp(value, "false") || !strcmp(value, "0"))
    {
        *out = false;
        return true;
    }
    return false;
}
static bool ParseMeta(const char *text, SpriteSheetMeta *out)
{
    bool haveW = false, haveH = false, haveCols = false, haveRows = false, haveFrames = false,
         haveFps = false, haveLoop = false, haveAnchorX = false, haveAnchorY = false;
    *out = (SpriteSheetMeta){0};
    char line[256];
    const char *p = text;
    while (*p)
    {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof line)
            return false;
        memcpy(line, p, len);
        line[len] = 0;
        p += len + (nl ? 1 : 0);
        char *s = line;
        while (*s == ' ' || *s == '\t')
            s++;
        if (!*s || *s == '#' || (s[0] == '/' && s[1] == '/'))
            continue;
        char key[64], value[192], extra[8];
        /* Exactly a key and a value. Anything trailing is a typo worth refusing rather than a
           comment worth ignoring. */
        if (sscanf(s, "%63s %191s %7s", key, value, extra) != 2)
            return false;
        if (!strcmp(key, "cellwidth"))
            haveW = ParseInt(value, &out->cellWidth);
        else if (!strcmp(key, "cellheight"))
            haveH = ParseInt(value, &out->cellHeight);
        else if (!strcmp(key, "columns"))
            haveCols = ParseInt(value, &out->columns);
        else if (!strcmp(key, "rows"))
            haveRows = ParseInt(value, &out->rows);
        else if (!strcmp(key, "frames"))
            haveFrames = ParseInt(value, &out->frameCount);
        else if (!strcmp(key, "fps"))
            haveFps = ParseFps(value, &out->fps);
        else if (!strcmp(key, "loop"))
            haveLoop = ParseBool(value, &out->loop);
        else if (!strcmp(key, "anchorx"))
            haveAnchorX = ParseOffset(value, &out->anchorX);
        else if (!strcmp(key, "anchory"))
            haveAnchorY = ParseOffset(value, &out->anchorY);
        else
            return false;
    }
    if (!haveW || !haveH || !haveCols || !haveRows || !haveFrames || !haveFps || !haveLoop ||
        !haveAnchorX || !haveAnchorY)
        return false;
    if (out->anchorX > out->cellWidth || out->anchorY > out->cellHeight)
        return false;
    /* 64-bit: columns and rows each reach 100000, whose 32-bit product overflows. */
    return (uint64_t)out->frameCount <= (uint64_t)out->columns * (uint64_t)out->rows;
}
/* Each frame's bounding box of pixels with any alpha, in atlas coordinates. NULL (draw whole cells)
   when the image does not cover the grid, since a cell past its edge samples wrapped texels. The
   caller frees the array with free(). SpriteSheetLoad scans with this, and a producer compiling an
   atlas uses it too, so a .spr_c carries exactly the rects the text path would have found. */
Rectangle *SpriteSheetOpaqueRects(Image image, const SpriteSheetMeta *m)
{
    if (!m || !SpriteSheetMetaValid(m) || image.width <= 0 || image.height <= 0)
        return NULL;
    /* The grid must fit the decoded buffer, checked in 64-bit: columns*cellWidth and rows*cellHeight
       each reach 10^10, and a wrapped 32-bit product would let the scan below read past the pixels. */
    uint64_t gridW = (uint64_t)m->columns * (uint64_t)m->cellWidth;
    uint64_t gridH = (uint64_t)m->rows * (uint64_t)m->cellHeight;
    uint64_t bufLen = (uint64_t)image.width * (uint64_t)image.height * 4ULL;
    if (gridW > UINT32_MAX || gridH > UINT32_MAX || bufLen > UINT32_MAX)
        return NULL;
    if (!trench_check_image_subrect_rgba((uint32_t)bufLen, (uint32_t)image.width,
                                         (uint32_t)image.height, 0u, 0u, (uint32_t)gridW,
                                         (uint32_t)gridH))
        return NULL;
    Color *pixels = LoadImageColors(image);
    Rectangle *rects = calloc((size_t)m->frameCount, sizeof *rects);
    if (!pixels || !rects)
    {
        UnloadImageColors(pixels);
        free(rects);
        return NULL;
    }
    for (int f = 0; f < m->frameCount; f++)
    {
        int cx = f % m->columns * m->cellWidth, cy = f / m->columns * m->cellHeight;
        int x0 = INT_MAX, y0 = INT_MAX, x1 = -1, y1 = -1;
        for (int y = 0; y < m->cellHeight; y++)
            for (int x = 0; x < m->cellWidth; x++)
                if (pixels[(cy + y) * image.width + cx + x].a)
                {
                    x0 = x < x0 ? x : x0;
                    x1 = x > x1 ? x : x1;
                    y0 = y < y0 ? y : y0;
                    y1 = y;
                }
        rects[f] = x1 < 0 ? (Rectangle){(float)cx, (float)cy, 0, 0}
                          : (Rectangle){(float)(cx + x0), (float)(cy + y0), (float)(x1 - x0 + 1), (float)(y1 - y0 + 1)};
    }
    UnloadImageColors(pixels);
    return rects;
}
/* Loads a compiled .spr_c: TrenchSprCRead has verified the container, the pixel buffer and every
   frame rect; this checks the grid record against them, then uploads the embedded RGBA8 pixels
   exactly as the text path uploads a decoded image. The pixels are borrowed from the viewed bytes:
   LoadTextureFromImage only reads them, so nothing here is freed on their account. */
static bool SpriteSheetLoadCompiled(SpriteSheet *out, const unsigned char *data, size_t dataSize)
{
    if (dataSize > UINT32_MAX)
        return false;
    TrenchBinView view;
    TrenchSprCData c;
    if (!TrenchBinViewOpen(&view, data, (uint32_t)dataSize, TRENCH_MAGIC_SPRC) ||
        !TrenchSprCRead(&view, &c))
        return false;
    const void *gridPtr = NULL;
    uint32_t gridCount = 0;
    if (!TrenchBinViewFindSection(&view, SPR_C_GRID_TAG, (uint32_t)sizeof(SpriteSheetCGrid),
                                  &gridPtr, &gridCount) ||
        gridCount != 1u)
        return false;
    SpriteSheetCGrid grid;
    memcpy(&grid, gridPtr, sizeof grid);
    SpriteSheetMeta meta = {(int)grid.cellWidth, (int)grid.cellHeight, (int)grid.columns,
                            (int)grid.rows,      (int)grid.frameCount, grid.fps,
                            (grid.flags & 1u) != 0u, (int)grid.anchorX, (int)grid.anchorY};
    if (!SpriteSheetMetaValid(&meta) || grid.frameCount != c.meta.frameCount ||
        c.meta.width > INT_MAX || c.meta.height > INT_MAX)
        return false;
    uint64_t gridW = (uint64_t)grid.columns * (uint64_t)grid.cellWidth;
    uint64_t gridH = (uint64_t)grid.rows * (uint64_t)grid.cellHeight;
    if (gridW > c.meta.width || gridH > c.meta.height)
        return false;
    /* The frames must be exactly this grid's cells in raster order, or SpriteSheetFrameRect would
       disagree with what the file describes. */
    for (uint32_t f = 0; f < c.meta.frameCount; f++)
    {
        const TrenchSprCFrame *r = &c.frames[f];
        uint32_t cx = (f % grid.columns) * grid.cellWidth;
        uint32_t cy = (f / grid.columns) * grid.cellHeight;
        if (r->x != cx || r->y != cy || r->w != grid.cellWidth || r->h != grid.cellHeight)
            return false;
    }
    Rectangle *opaque = calloc(c.meta.frameCount, sizeof *opaque);
    if (!opaque)
        return false;
    for (uint32_t f = 0; f < c.meta.frameCount; f++)
    {
        const TrenchSprCFrame *r = &c.frames[f];
        opaque[f] = (Rectangle){(float)r->ox, (float)r->oy, (float)r->ow, (float)r->oh};
    }
    Image image = {(void *)c.pixels, (int)c.meta.width, (int)c.meta.height, 1,
                   PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
    Texture2D atlas = LoadTextureFromImage(image);
    if (!atlas.id)
    {
        free(opaque);
        return false;
    }
    CoreTextureOptions options = CoreTextureOptionsDefault();
    SetTextureFilter(atlas, options.filter);
    SetTextureWrap(atlas, options.wrap);
    out->atlas = atlas;
    out->meta = meta;
    out->opaque = opaque;
    return true;
}
bool SpriteSheetLoad(SpriteSheet *out, const char *imagePath, const char *sheetPath)
{
    *out = (SpriteSheet){0};
    if (!sheetPath)
        return false;
    /* Transparent fast path: a named ".spr_c", or a ".sheet"/".sprite" sidecar whose sibling
       "<stem>.spr_c" exists, loads the compiled atlas with no text parsing and no image decode.
       A missing or invalid sibling falls back to the sidecar + image below. */
    size_t len = strlen(sheetPath);
    char sibling[1024];
    const char *compiledPath = NULL;
    bool explicitCompiled = false;
    if (len >= 6 && !strcmp(sheetPath + len - 6, ".spr_c"))
    {
        compiledPath = sheetPath;
        explicitCompiled = true;
    }
    else
    {
        size_t ext = 0;
        if (len >= 6 && !strcmp(sheetPath + len - 6, ".sheet"))
            ext = 6;
        else if (len >= 7 && !strcmp(sheetPath + len - 7, ".sprite"))
            ext = 7;
        if (ext && len - ext + 7 <= sizeof sibling)
        {
            memcpy(sibling, sheetPath, len - ext);
            memcpy(sibling + len - ext, ".spr_c", 7);
            compiledPath = sibling;
        }
    }
    if (compiledPath)
    {
        size_t dataSize = 0;
        unsigned char *data = CoreReadData(compiledPath, &dataSize);
        if (data)
        {
            bool ok = SpriteSheetLoadCompiled(out, data, dataSize);
            CoreFreeData(data);
            if (ok)
                return true;
            *out = (SpriteSheet){0};
        }
        if (explicitCompiled)
            return false; /* a named .spr_c has no text sidecar to fall back to */
    }
    char *text = CoreReadFile(sheetPath);
    if (!text)
        return false;
    SpriteSheetMeta meta;
    bool ok = ParseMeta(text, &meta);
    CoreFreeFile(text);
    if (!ok)
        return false;
    /* Read image bytes via CoreReadData so UTF-8 paths work identically on Windows and Linux. */
    const char *ext = GetFileExtension(imagePath);
    size_t imageBytes = 0;
    unsigned char *imageData = (ext && *ext) ? CoreReadData(imagePath, &imageBytes) : NULL;
    Image image = {0};
    if (imageData && imageBytes > 0 && imageBytes <= (size_t)INT_MAX)
        image = LoadImageFromMemory(ext, imageData, (int)imageBytes);
    CoreFreeData(imageData);
    if (!image.data)
        return false;
    Texture2D atlas = LoadTextureFromImage(image);
    if (atlas.id)
    {
        CoreTextureOptions options = CoreTextureOptionsDefault();
        SetTextureFilter(atlas, options.filter);
        SetTextureWrap(atlas, options.wrap);
        out->opaque = SpriteSheetOpaqueRects(image, &meta);
    }
    UnloadImage(image);
    if (!atlas.id)
        return false;
    out->atlas = atlas;
    out->meta = meta;
    return true;
}
void SpriteSheetUnload(SpriteSheet *sheet)
{
    CoreUnloadTexture(&sheet->atlas);
    free(sheet->opaque);
    *sheet = (SpriteSheet){0};
}
bool SpriteSheetSaveCompiled(const char *path, const SpriteSheet *sheet, Image atlasImage)
{
    if (!path || !sheet || !SpriteSheetMetaValid(&sheet->meta))
        return false;
    const SpriteSheetMeta *m = &sheet->meta;
    if (!atlasImage.data || atlasImage.width <= 0 || atlasImage.height <= 0 ||
        atlasImage.format <= 0 || atlasImage.format >= PIXELFORMAT_COMPRESSED_DXT1_RGB)
        return false; /* ImageFormat cannot decompress; refuse instead of writing wrong bytes */
    /* Every frame rect is validated against the pixel buffer, so the grid must fit the atlas. */
    uint64_t gridW = (uint64_t)m->columns * (uint64_t)m->cellWidth;
    uint64_t gridH = (uint64_t)m->rows * (uint64_t)m->cellHeight;
    if (gridW > (uint64_t)atlasImage.width || gridH > (uint64_t)atlasImage.height)
        return false;
    Image rgba = atlasImage;
    bool converted = false;
    if (atlasImage.format != PIXELFORMAT_UNCOMPRESSED_R8G8B8A8)
    {
        /* ImageFormat frees the buffer it converts, so convert a deep copy: atlasImage stays
           intact for its owner and the temporary is released with UnloadImage below. */
        int rawBytes = GetPixelDataSize(atlasImage.width, atlasImage.height, atlasImage.format);
        if (rawBytes <= 0)
            return false;
        size_t bytes = (size_t)rawBytes;
        rgba.data = malloc(bytes);
        if (!rgba.data)
            return false;
        memcpy(rgba.data, atlasImage.data, bytes);
        rgba.mipmaps = 1;
        ImageFormat(&rgba, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        converted = true;
        if (!rgba.data)
            return false;
    }
    bool ok = (uint64_t)rgba.width * (uint64_t)rgba.height <= UINT32_MAX;
    uint32_t frameCount = (uint32_t)m->frameCount;
    TrenchSprCFrame *frames = ok ? calloc(frameCount, sizeof *frames) : NULL;
    ok = ok && frames != NULL;
    SpriteSheetCGrid grid = {(uint32_t)m->cellWidth, (uint32_t)m->cellHeight, (uint32_t)m->columns,
                             (uint32_t)m->rows,      frameCount,           m->fps,
                             (uint32_t)m->anchorX,   (uint32_t)m->anchorY, m->loop ? 1u : 0u};
    TrenchSprCMeta meta = {(uint32_t)rgba.width, (uint32_t)rgba.height, frameCount, grid.flags};
    for (uint32_t f = 0; ok && f < frameCount; f++)
    {
        uint32_t cx = (f % grid.columns) * grid.cellWidth;
        uint32_t cy = (f / grid.columns) * grid.cellHeight;
        Rectangle opaque = sheet->opaque
                               ? sheet->opaque[f]
                               : (Rectangle){(float)cx, (float)cy, (float)grid.cellWidth,
                                             (float)grid.cellHeight};
        /* Whole pixels inside the cell, or the rect cannot be encoded. Doubles: atlas coordinates
           can pass 2^24, where float no longer holds every integer. */
        double ox = opaque.x, oy = opaque.y, ow = opaque.width, oh = opaque.height;
        if (!(ox >= 0 && oy >= 0 && ow >= 0 && oh >= 0 && ox == floor(ox) && oy == floor(oy) &&
              ow == floor(ow) && oh == floor(oh) && ox >= cx && oy >= cy &&
              ox + ow <= (double)cx + grid.cellWidth && oy + oh <= (double)cy + grid.cellHeight))
        {
            ok = false;
            break;
        }
        frames[f] = (TrenchSprCFrame){cx, cy, grid.cellWidth, grid.cellHeight, (uint32_t)ox,
                                      (uint32_t)oy, (uint32_t)ow, (uint32_t)oh};
    }
    unsigned char *bytes = NULL;
    uint32_t size = 0;
    if (ok)
    {
        /* TrenchSprCWrite emits only META/FRAM/PIXL; the grid record needs a fourth section, so
           build the container here and run the finished bytes through the same TrenchSprCValidate
           the writer's readers use before anything reaches disk. */
        TrenchBinBuilder b;
        TrenchBinBuilderInit(&b, TRENCH_MAGIC_SPRC);
        ok = TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &meta, 1u, (uint32_t)sizeof meta) &&
             TrenchBinBuilderAddSection(&b, TRENCH_TAG_FRAM, frames, frameCount,
                                        (uint32_t)sizeof(TrenchSprCFrame)) &&
             TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, rgba.data,
                                        (uint32_t)((uint64_t)rgba.width * (uint64_t)rgba.height),
                                        4u) &&
             TrenchBinBuilderAddSection(&b, SPR_C_GRID_TAG, &grid, 1u, (uint32_t)sizeof grid) &&
             TrenchBinBuilderFinish(&b, &bytes, &size);
        TrenchBinBuilderFree(&b);
    }
    if (ok)
    {
        TrenchBinView view;
        ok = TrenchBinViewOpen(&view, bytes, size, TRENCH_MAGIC_SPRC) && TrenchSprCValidate(&view);
    }
    if (ok)
    {
        CoreAtomicFile atomic;
        FILE *f = CoreAtomicBegin(&atomic, path);
        ok = f != NULL && fwrite(bytes, 1, size, f) == size;
        ok = CoreAtomicCommit(&atomic, ok);
    }
    free(bytes);
    free(frames);
    if (converted)
        UnloadImage(rgba);
    return ok;
}
static int ClampFrame(const SpriteSheet *sheet, int frame)
{
    if (frame >= sheet->meta.frameCount)
        frame = sheet->meta.frameCount - 1;
    return frame < 0 ? 0 : frame;
}
Rectangle SpriteSheetFrameRect(const SpriteSheet *sheet, int frame)
{
    frame = ClampFrame(sheet, frame);
    int column = frame % sheet->meta.columns, row = frame / sheet->meta.columns;
    return (Rectangle){(float)(column * sheet->meta.cellWidth), (float)(row * sheet->meta.cellHeight),
                       (float)sheet->meta.cellWidth, (float)sheet->meta.cellHeight};
}
Rectangle SpriteSheetFrameOpaqueRect(const SpriteSheet *sheet, int frame)
{
    return sheet->opaque ? sheet->opaque[ClampFrame(sheet, frame)] : SpriteSheetFrameRect(sheet, frame);
}
bool SpriteSheetCanTrim(Vector2 corner, float scale)
{
    /* rlgl applies its push/pop transform to vertices first, then the modelview (the 2D camera). */
    Matrix t = rlGetMatrixTransform(), m = rlGetMatrixModelview();
    if (t.m1 != 0 || t.m4 != 0 || m.m1 != 0 || m.m4 != 0)
        return false;
    float sx = m.m0 * t.m0 * scale, sy = m.m5 * t.m5 * scale;
    float x = m.m0 * (t.m0 * corner.x + t.m12) + m.m12, y = m.m5 * (t.m5 * corner.y + t.m13) + m.m13;
    return sx >= 1 && sy >= 1 && sx == floorf(sx) && sy == floorf(sy) && x == floorf(x) && y == floorf(y);
}
CoreClip SpriteSheetClip(const SpriteSheet *sheet)
{
    return (CoreClip){sheet->meta.frameCount, sheet->meta.fps, sheet->meta.loop};
}
int SpriteSheetFrameAt(const SpriteSheet *sheet, double elapsed)
{
    return CoreClipFrame(SpriteSheetClip(sheet), elapsed);
}
void SpriteAnimPlay(SpriteAnim *anim, const SpriteSheet *sheet)
{
    anim->sheet = sheet;
    anim->time = 0;
}
void SpriteAnimView(SpriteAnim *anim, const SpriteSheet *sheet)
{
    anim->sheet = sheet;
}
void SpriteAnimUpdate(SpriteAnim *anim, double dt)
{
    if (dt > 0)
        anim->time += dt;
}
int SpriteAnimFrame(const SpriteAnim *anim)
{
    return anim->sheet ? SpriteSheetFrameAt(anim->sheet, anim->time) : 0;
}
Rectangle SpriteAnimRect(const SpriteAnim *anim)
{
    return anim->sheet ? SpriteSheetFrameRect(anim->sheet, SpriteAnimFrame(anim))
                       : (Rectangle){0, 0, 0, 0};
}
Rectangle SpriteSheetGroundRect(const SpriteSheet *sheet, Vector2 ground)
{
    return (Rectangle){ground.x - (float)sheet->meta.anchorX, ground.y - (float)sheet->meta.anchorY,
                       (float)sheet->meta.cellWidth, (float)sheet->meta.cellHeight};
}
SpritePresentation SpritePresentationDefault(void) { return (SpritePresentation){.scale = 1, .tint = WHITE}; }
void SpriteSheetDraw(const SpriteSheet *sheet, int frame, SpritePresentation p)
{
    if (!sheet || !sheet->atlas.id || p.scale < 0) return;
    Rectangle source = SpriteSheetFrameRect(sheet, frame);
    Vector2 corner = {p.ground.x - sheet->meta.anchorX * p.scale, p.ground.y - sheet->meta.anchorY * p.scale};
    if (!p.flipX && !p.flipY && p.rotation == 0 && SpriteSheetCanTrim(corner, p.scale))
    {
        /* Only the opaque part, offset from the cell's corner: the rest would blend nothing. */
        Rectangle part = SpriteSheetFrameOpaqueRect(sheet, frame);
        if (part.width <= 0 || part.height <= 0) return;
        DrawTexturePro(sheet->atlas, part, (Rectangle){corner.x + (part.x - source.x) * p.scale,
                       corner.y + (part.y - source.y) * p.scale, part.width * p.scale, part.height * p.scale},
                       (Vector2){0}, 0, p.tint);
        return;
    }
    /* Flipped or rotated frames draw whole cells. DrawTexturePro already mirrors texcoords within
       [source.x, source.x + fabs(source.width)] for a negative source size, so a flip is only a
       sign change; shifting source.x by the width would sample the neighbouring cell instead. */
    float width = source.width * p.scale, height = source.height * p.scale;
    float anchorX = p.flipX ? source.width - sheet->meta.anchorX : sheet->meta.anchorX;
    float anchorY = p.flipY ? source.height - sheet->meta.anchorY : sheet->meta.anchorY;
    if (p.flipX) source.width = -source.width;
    if (p.flipY) source.height = -source.height;
    /* dest is the rotation pivot and origin the anchor offset from it, so a rotation turns around
       p.ground. At rotation zero DrawTexturePro draws at dest - origin: the same top-left corner
       as an unrotated draw, pixel for pixel. */
    DrawTexturePro(sheet->atlas, source, (Rectangle){p.ground.x, p.ground.y, width, height},
                   (Vector2){anchorX * p.scale, anchorY * p.scale}, p.rotation, p.tint);
}
void SpriteAnimDraw(const SpriteAnim *anim, SpritePresentation p) { if(anim && anim->sheet) SpriteSheetDraw(anim->sheet, SpriteAnimFrame(anim), p); }
int SpriteDrawItemCompare(const void *left, const void *right)
{
    const SpriteDrawItem *a = left, *b = right;
    if (a->presentation.layer != b->presentation.layer)
        return a->presentation.layer < b->presentation.layer ? -1 : 1;
    bool aNan = isnan(a->presentation.order);
    bool bNan = isnan(b->presentation.order);
    if (aNan != bNan)
        return aNan ? 1 : -1;
    if (!aNan && a->presentation.order != b->presentation.order)
        return a->presentation.order < b->presentation.order ? -1 : 1;
    return a->sequence == b->sequence ? 0 : (a->sequence < b->sequence ? -1 : 1);
}
bool SpriteSheetWriteMeta(const char *sheetPath, const SpriteSheetMeta *meta)
{
    if (!SpriteSheetMetaValid(meta))
        return false;
    CoreAtomicFile atomic;
    FILE *f = CoreAtomicBegin(&atomic, sheetPath);
    if (!f)
        return false;
    bool ok = fprintf(f,
                      "cellwidth %d\ncellheight %d\ncolumns %d\nrows %d\nframes %d\nfps %g\n"
                      "loop %s\nanchorx %d\nanchory %d\n",
                      meta->cellWidth, meta->cellHeight, meta->columns, meta->rows, meta->frameCount,
                      (double)meta->fps, meta->loop ? "true" : "false", meta->anchorX,
                      meta->anchorY) > 0;
    return CoreAtomicCommit(&atomic, ok);
}
