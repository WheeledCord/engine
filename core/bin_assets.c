/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* Verified binary chunk container and the .rig_c / .spr_c / .map_c / .font_c codecs. Headless
 * C99: nothing here reaches raylib, GL or the platform, so it links into libtrench_sim.a. Every
 * slice a reader hands out has been through trench_check_aligned_slice, every image rect through
 * trench_check_image_subrect_rgba, and every bone hierarchy through trench_check_bone_parents_dag;
 * all size arithmetic that could overflow 32 bits is done in 64. See bin_assets.h for the layout. */
#include "core/bin_assets.h"

#include <stdlib.h>
#include <string.h>

#define BIN_ALIGN 16u
#define BIN_HEADER_SIZE 16u
#define BIN_SECTION_SIZE 16u

static uint64_t BinAlign16(uint64_t x)
{
    return (x + 15ULL) & ~15ULL;
}

/* ---- builder ---------------------------------------------------------------------------------- */

void TrenchBinBuilderInit(TrenchBinBuilder *b, uint32_t magic)
{
    if (!b)
        return;
    memset(b, 0, sizeof *b);
    b->magic = magic;
}

static bool BinGrowPayload(TrenchBinBuilder *b, uint32_t need)
{
    if (need <= b->payloadCapacity)
        return true;
    uint32_t next = b->payloadCapacity ? b->payloadCapacity : 256u;
    while (next < need)
    {
        if (next > UINT32_MAX / 2u)
        {
            next = need;
            break;
        }
        next *= 2u;
    }
    unsigned char *grown = realloc(b->payload, (size_t)next);
    if (!grown)
        return false;
    b->payload = grown;
    b->payloadCapacity = next;
    return true;
}

bool TrenchBinBuilderAddSection(TrenchBinBuilder *b, uint32_t tag, const void *data, uint32_t count,
                                uint32_t stride)
{
    if (!b)
        return false;
    if (b->failed)
        return false;
    uint64_t bytes = (uint64_t)count * (uint64_t)stride;
    if (stride == 0u || bytes > UINT32_MAX || (bytes && !data))
    {
        b->failed = true;
        return false;
    }
    for (uint32_t i = 0; i < b->sectionCount; i++)
        if (b->sections[i].tag == tag)
        {
            b->failed = true;
            return false;
        }
    uint64_t offset64 = BinAlign16(b->payloadSize);
    if (offset64 > UINT32_MAX || bytes > UINT32_MAX - (uint32_t)offset64)
    {
        b->failed = true;
        return false;
    }
    uint32_t offset = (uint32_t)offset64;
    uint64_t newSize = offset64 + bytes;
    if (!BinGrowPayload(b, (uint32_t)newSize))
    {
        b->failed = true;
        return false;
    }
    TrenchBinSection *grown =
        realloc(b->sections, ((size_t)b->sectionCount + 1u) * sizeof *grown);
    if (!grown)
    {
        b->failed = true;
        return false;
    }
    b->sections = grown;
    if (offset > b->payloadSize)
        memset(b->payload + b->payloadSize, 0, (size_t)(offset - b->payloadSize));
    if (bytes)
        memcpy(b->payload + offset, data, (size_t)bytes);
    b->sections[b->sectionCount] = (TrenchBinSection){tag, offset, count, stride};
    b->sectionCount++;
    b->payloadSize = (uint32_t)newSize;
    return true;
}

bool TrenchBinBuilderFinish(TrenchBinBuilder *b, unsigned char **outBytes, uint32_t *outSize)
{
    if (!outBytes || !outSize)
    {
        if (b)
            b->failed = true;
        return false;
    }
    *outBytes = NULL;
    *outSize = 0;
    if (!b || b->failed)
        return false;
    uint64_t tableBytes = (uint64_t)b->sectionCount * BIN_SECTION_SIZE;
    uint64_t total = BIN_HEADER_SIZE + tableBytes + (uint64_t)b->payloadSize;
    /* The container contract: the total is a multiple of 16, so concatenated assets and any
       following section start aligned. The pad bytes are zeroed, never left uninitialized. */
    uint64_t padded = (total + (BIN_ALIGN - 1u)) & ~UINT64_C(15);
    if (padded > UINT32_MAX)
    {
        b->failed = true;
        return false;
    }
    unsigned char *out = malloc((size_t)padded);
    if (!out)
    {
        b->failed = true;
        return false;
    }
    TrenchBinHeader header = {b->magic, TRENCH_BIN_VERSION, b->sectionCount, (uint32_t)padded};
    memcpy(out, &header, sizeof header);
    uint32_t base = BIN_HEADER_SIZE + (uint32_t)tableBytes;
    for (uint32_t i = 0; i < b->sectionCount; i++)
    {
        TrenchBinSection section = b->sections[i];
        section.offset += base; /* base and the relative offset are both multiples of 16 */
        memcpy(out + BIN_HEADER_SIZE + (size_t)i * BIN_SECTION_SIZE, &section, sizeof section);
    }
    if (b->payloadSize)
        memcpy(out + base, b->payload, (size_t)b->payloadSize);
    if (padded > total)
        memset(out + total, 0, (size_t)(padded - total));
    *outBytes = out;
    *outSize = (uint32_t)padded;
    TrenchBinBuilderFree(b);
    return true;
}

void TrenchBinBuilderFree(TrenchBinBuilder *b)
{
    if (!b)
        return;
    free(b->sections);
    free(b->payload);
    memset(b, 0, sizeof *b);
}

/* ---- view ------------------------------------------------------------------------------------- */

/* Scratch record for the disjointness/uniqueness pass: sorting keeps the check O(n log n) even
   for a hostile table claiming thousands of sections. */
typedef struct BinSectionRange {
    uint32_t offset;
    uint32_t end;
    uint32_t tag;
} BinSectionRange;

static int BinSectionRangeByTag(const void *a, const void *b)
{
    const BinSectionRange *ra = (const BinSectionRange *)a;
    const BinSectionRange *rb = (const BinSectionRange *)b;
    return (ra->tag > rb->tag) - (ra->tag < rb->tag);
}

static int BinSectionRangeByOffset(const void *a, const void *b)
{
    const BinSectionRange *ra = (const BinSectionRange *)a;
    const BinSectionRange *rb = (const BinSectionRange *)b;
    if (ra->offset != rb->offset)
        return (ra->offset > rb->offset) - (ra->offset < rb->offset);
    if (ra->end != rb->end)
        return (ra->end > rb->end) - (ra->end < rb->end);
    return (ra->tag > rb->tag) - (ra->tag < rb->tag);
}

bool TrenchBinViewOpen(TrenchBinView *view, const void *bytes, uint32_t size, uint32_t expectedMagic)
{
    if (!view)
        return false;
    memset(view, 0, sizeof *view);
    if (!bytes || (((uintptr_t)bytes) & 3u) != 0u || size < BIN_HEADER_SIZE)
        return false;
    TrenchBinHeader header;
    memcpy(&header, bytes, sizeof header);
    if (header.magic != expectedMagic || header.version != TRENCH_BIN_VERSION ||
        header.total_size != size)
        return false;
    /* The section table itself is a slice: offset 16, one 16-byte descriptor per section. */
    if (!trench_check_aligned_slice(size, BIN_HEADER_SIZE, header.section_count, BIN_SECTION_SIZE))
        return false;
    const unsigned char *table = (const unsigned char *)bytes + BIN_HEADER_SIZE;
    uint64_t tableEnd = BIN_HEADER_SIZE + (uint64_t)header.section_count * BIN_SECTION_SIZE;
    BinSectionRange *ranges = NULL;
    if (header.section_count)
    {
        ranges = (BinSectionRange *)malloc((size_t)header.section_count * sizeof *ranges);
        if (!ranges)
            return false;
    }
    for (uint32_t i = 0; i < header.section_count; i++)
    {
        TrenchBinSection section;
        memcpy(&section, table + (size_t)i * BIN_SECTION_SIZE, sizeof section);
        /* Offsets are 16-aligned (hence 4-aligned) via the slice check below; a section may
           not reach back into the header or the section table itself. */
        if (section.stride == 0u || (uint64_t)section.offset < tableEnd)
        {
            free(ranges);
            return false;
        }
        if (!trench_check_aligned_slice(size, section.offset, section.count, section.stride))
        {
            free(ranges);
            return false;
        }
        ranges[i].offset = section.offset;
        ranges[i].end = section.offset + section.count * section.stride;
        ranges[i].tag = section.tag;
    }
    /* Tags must be unique (lookup returns the first match) and ranges disjoint (overlapping
       sections would alias the same bytes). */
    if (header.section_count > 1u)
    {
        qsort(ranges, header.section_count, sizeof *ranges, BinSectionRangeByTag);
        for (uint32_t i = 1; i < header.section_count; i++)
            if (ranges[i].tag == ranges[i - 1u].tag)
            {
                free(ranges);
                return false;
            }
        qsort(ranges, header.section_count, sizeof *ranges, BinSectionRangeByOffset);
        for (uint32_t i = 1; i < header.section_count; i++)
            if (ranges[i].offset < ranges[i - 1u].end)
            {
                free(ranges);
                return false;
            }
    }
    free(ranges);
    view->bytes = (const unsigned char *)bytes;
    view->size = size;
    view->header = header;
    view->table = table;
    return true;
}

static bool BinSectionAt(const TrenchBinView *view, uint32_t index, TrenchBinSection *out)
{
    if (index >= view->header.section_count)
        return false;
    memcpy(out, view->table + (size_t)index * BIN_SECTION_SIZE, sizeof *out);
    return true;
}

bool TrenchBinViewFindSection(const TrenchBinView *view, uint32_t tag, uint32_t expectedStride,
                              const void **outPtr, uint32_t *outCount)
{
    if (outPtr)
        *outPtr = NULL;
    if (outCount)
        *outCount = 0;
    if (!view || !view->bytes)
        return false;
    for (uint32_t i = 0; i < view->header.section_count; i++)
    {
        TrenchBinSection section;
        if (!BinSectionAt(view, i, &section) || section.tag != tag)
            continue;
        if (section.stride != expectedStride)
            return false;
        if (outPtr)
            *outPtr = view->bytes + section.offset;
        if (outCount)
            *outCount = section.count;
        return true;
    }
    return false;
}

/* One section lookup with the count and stride a format requires. */
static bool BinRequire(const TrenchBinView *view, uint32_t tag, uint32_t count, uint32_t stride,
                       const void **outPtr)
{
    uint32_t found = 0;
    const void *ptr = NULL;
    if (!TrenchBinViewFindSection(view, tag, stride, &ptr, &found) || found != count)
        return false;
    if (outPtr)
        *outPtr = ptr;
    return true;
}

/* ---- .rig_c ------------------------------------------------------------------------------------ */

/* Explicit asset contract cap: a crafted .rig_c claiming hundreds of thousands of clips must be
   refused up front, not drive the overlap check (or any reader) for minutes. */
#define RIG_MAX_CLIPS 4096u

/* Scratch record for the clip disjointness pass: sorting by start and sweeping a running max end
   keeps the check O(n log n) even for a hostile clip table at the cap. */
typedef struct RigClipRange {
    uint32_t start;
    uint32_t end;
} RigClipRange;

static int RigClipRangeByStart(const void *a, const void *b)
{
    const RigClipRange *ra = (const RigClipRange *)a;
    const RigClipRange *rb = (const RigClipRange *)b;
    if (ra->start != rb->start)
        return (ra->start > rb->start) - (ra->start < rb->start);
    return (ra->end > rb->end) - (ra->end < rb->end);
}

static bool RigDataCheck(const TrenchRigCData *d)
{
    if (!d || d->boneCount < 1u || d->boneCount > CORE_BONE_CAPACITY)
        return false;
    if (d->clipCount > RIG_MAX_CLIPS)
        return false;
    if (!d->bones || (d->vertexCount && !d->vertices) || (d->clipCount && !d->clips) ||
        (d->frameCount && !d->poses))
        return false;
    int16_t parents[CORE_BONE_CAPACITY];
    for (uint32_t i = 0; i < d->boneCount; i++)
        parents[i] = d->bones[i].parent;
    if (!trench_check_bone_parents_dag(parents, d->boneCount))
        return false;
    for (uint32_t v = 0; v < d->vertexCount; v++)
        for (uint32_t k = 0; k < TRENCH_RIG_WEIGHTS; k++)
            if ((uint32_t)d->vertices[v].bone[k] >= d->boneCount)
                return false;
    /* Clips tile the pose section: overlapping intervals would let two clips claim the same
       frames while the totals still add up. Collect (start, end) ranges -- small tables stay on
       the stack, larger ones up to the cap pay one malloc -- then sort and sweep once. */
    RigClipRange stackRanges[64];
    RigClipRange *ranges = stackRanges;
    if (d->clipCount > 64u)
    {
        ranges = (RigClipRange *)malloc((size_t)d->clipCount * sizeof *ranges);
        if (!ranges)
            return false;
    }
    uint64_t frames = 0;
    bool ok = true;
    for (uint32_t c = 0; c < d->clipCount; c++)
    {
        const TrenchRigCClip *clip = &d->clips[c];
        /* A zero-length clip claims no frames and is refused outright; firstFrame + frameCount
           must not wrap uint32 (the 64-bit bound check below would also catch it). */
        if (clip->frameCount == 0u || clip->frameCount > UINT32_MAX - clip->firstFrame ||
            (uint64_t)clip->firstFrame + (uint64_t)clip->frameCount > d->frameCount)
        {
            ok = false;
            break;
        }
        ranges[c].start = clip->firstFrame;
        ranges[c].end = clip->firstFrame + clip->frameCount;
        frames += clip->frameCount;
    }
    if (ok && d->clipCount > 1u)
    {
        qsort(ranges, d->clipCount, sizeof *ranges, RigClipRangeByStart);
        /* A clip overlaps some earlier clip iff its start is below the maximum end so far. */
        uint32_t maxEnd = 0;
        for (uint32_t c = 0; c < d->clipCount; c++)
        {
            if (ranges[c].start < maxEnd)
            {
                ok = false;
                break;
            }
            if (ranges[c].end > maxEnd)
                maxEnd = ranges[c].end;
        }
    }
    if (ranges != stackRanges)
        free(ranges);
    if (!ok || frames != d->frameCount)
        return false;
    /* The pose section's byte count must stay addressable by the 32-bit slice validators. */
    if ((uint64_t)d->frameCount * (uint64_t)d->boneCount * 48ULL > UINT32_MAX)
        return false;
    return true;
}

bool TrenchRigCValidate(const TrenchBinView *view)
{
    if (!view || !view->bytes || view->header.magic != TRENCH_MAGIC_RIGC)
        return false;
    const void *metaPtr = NULL, *bonePtr = NULL, *vertPtr = NULL, *clipPtr = NULL, *posePtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_META, 1u, (uint32_t)sizeof(TrenchRigCMeta), &metaPtr))
        return false;
    TrenchRigCMeta meta;
    memcpy(&meta, metaPtr, sizeof meta);
    if (!BinRequire(view, TRENCH_TAG_BONE, meta.boneCount, (uint32_t)sizeof(TrenchRigCBone),
                    &bonePtr) ||
        !BinRequire(view, TRENCH_TAG_VERT, meta.vertexCount, (uint32_t)sizeof(TrenchRigCVertex),
                    &vertPtr) ||
        !BinRequire(view, TRENCH_TAG_CLIP, meta.clipCount, (uint32_t)sizeof(TrenchRigCClip),
                    &clipPtr))
        return false;
    uint32_t poseStride = meta.boneCount * 12u * (uint32_t)sizeof(float);
    if (!BinRequire(view, TRENCH_TAG_POSE, meta.frameCount, poseStride, &posePtr))
        return false;
    TrenchRigCData data;
    data.fps = meta.fps;
    data.boneCount = meta.boneCount;
    data.vertexCount = meta.vertexCount;
    data.clipCount = meta.clipCount;
    data.frameCount = meta.frameCount;
    data.bones = bonePtr;
    data.vertices = vertPtr;
    data.clips = clipPtr;
    data.poses = posePtr;
    if (!RigDataCheck(&data))
        return false;
    /* The pose frames are one big slice of 12-float bone rows; verify it explicitly. */
    TrenchBinSection pose;
    for (uint32_t i = 0; i < view->header.section_count; i++)
        if (BinSectionAt(view, i, &pose) && pose.tag == TRENCH_TAG_POSE)
            return trench_check_aligned_slice(view->size, pose.offset, pose.count, pose.stride);
    return false;
}

bool TrenchRigCWrite(const TrenchRigCData *rig, unsigned char **outBytes, uint32_t *outSize)
{
    if (outBytes)
        *outBytes = NULL;
    if (outSize)
        *outSize = 0;
    if (!outBytes || !outSize || !RigDataCheck(rig))
        return false;
    TrenchRigCMeta meta = {rig->fps, rig->boneCount, rig->vertexCount, rig->clipCount,
                           rig->frameCount};
    TrenchBinBuilder b;
    TrenchBinBuilderInit(&b, TRENCH_MAGIC_RIGC);
    uint32_t poseStride = rig->boneCount * 12u * (uint32_t)sizeof(float);
    bool ok = TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &meta, 1u,
                                         (uint32_t)sizeof meta) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_BONE, rig->bones, rig->boneCount,
                                         (uint32_t)sizeof(TrenchRigCBone)) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_VERT, rig->vertices, rig->vertexCount,
                                         (uint32_t)sizeof(TrenchRigCVertex)) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_CLIP, rig->clips, rig->clipCount,
                                         (uint32_t)sizeof(TrenchRigCClip)) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_POSE, rig->poses, rig->frameCount,
                                         poseStride) &&
              TrenchBinBuilderFinish(&b, outBytes, outSize);
    TrenchBinBuilderFree(&b);
    return ok;
}

bool TrenchRigCRead(const TrenchBinView *view, TrenchRigCData *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!TrenchRigCValidate(view))
        return false;
    const void *metaPtr = NULL, *bonePtr = NULL, *vertPtr = NULL, *clipPtr = NULL, *posePtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_META, 1u, (uint32_t)sizeof(TrenchRigCMeta), &metaPtr))
        return false;
    TrenchRigCMeta meta;
    memcpy(&meta, metaPtr, sizeof meta);
    if (!BinRequire(view, TRENCH_TAG_BONE, meta.boneCount, (uint32_t)sizeof(TrenchRigCBone),
                    &bonePtr) ||
        !BinRequire(view, TRENCH_TAG_VERT, meta.vertexCount, (uint32_t)sizeof(TrenchRigCVertex),
                    &vertPtr) ||
        !BinRequire(view, TRENCH_TAG_CLIP, meta.clipCount, (uint32_t)sizeof(TrenchRigCClip),
                    &clipPtr) ||
        !BinRequire(view, TRENCH_TAG_POSE, meta.frameCount,
                    meta.boneCount * 12u * (uint32_t)sizeof(float), &posePtr))
        return false;
    out->fps = meta.fps;
    out->boneCount = meta.boneCount;
    out->vertexCount = meta.vertexCount;
    out->clipCount = meta.clipCount;
    out->frameCount = meta.frameCount;
    out->bones = bonePtr;
    out->vertices = vertPtr;
    out->clips = clipPtr;
    out->poses = posePtr;
    return true;
}

/* ---- .spr_c ------------------------------------------------------------------------------------ */

static bool SprDataCheck(const TrenchSprCData *d)
{
    if (!d || d->meta.width == 0u || d->meta.height == 0u)
        return false;
    if (d->meta.frameCount && !d->frames)
        return false;
    uint64_t pixels = (uint64_t)d->meta.width * (uint64_t)d->meta.height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u) || !d->pixels)
        return false;
    uint32_t bufLen = (uint32_t)(pixels * 4ULL);
    for (uint32_t f = 0; f < d->meta.frameCount; f++)
    {
        const TrenchSprCFrame *r = &d->frames[f];
        if (!trench_check_image_subrect_rgba(bufLen, d->meta.width, d->meta.height, r->x, r->y,
                                             r->w, r->h) ||
            !trench_check_image_subrect_rgba(bufLen, d->meta.width, d->meta.height, r->ox, r->oy,
                                             r->ow, r->oh))
            return false;
        /* The opaque part belongs to its frame, not merely to the atlas. */
        if ((uint64_t)r->ox < r->x || (uint64_t)r->oy < r->y ||
            (uint64_t)r->ox + r->ow > (uint64_t)r->x + r->w ||
            (uint64_t)r->oy + r->oh > (uint64_t)r->y + r->h)
            return false;
    }
    return true;
}

bool TrenchSprCValidate(const TrenchBinView *view)
{
    if (!view || !view->bytes || view->header.magic != TRENCH_MAGIC_SPRC)
        return false;
    const void *metaPtr = NULL, *framePtr = NULL, *pixelPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_META, 1u, (uint32_t)sizeof(TrenchSprCMeta), &metaPtr))
        return false;
    TrenchSprCMeta meta;
    memcpy(&meta, metaPtr, sizeof meta);
    uint64_t pixels = (uint64_t)meta.width * (uint64_t)meta.height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u))
        return false;
    if (!BinRequire(view, TRENCH_TAG_FRAM, meta.frameCount, (uint32_t)sizeof(TrenchSprCFrame),
                    &framePtr) ||
        !BinRequire(view, TRENCH_TAG_PIXL, (uint32_t)pixels, 4u, &pixelPtr))
        return false;
    TrenchSprCData data;
    data.meta = meta;
    data.frames = framePtr;
    data.pixels = pixelPtr;
    if (!SprDataCheck(&data))
        return false;
    TrenchBinSection pixel;
    for (uint32_t i = 0; i < view->header.section_count; i++)
        if (BinSectionAt(view, i, &pixel) && pixel.tag == TRENCH_TAG_PIXL)
            return trench_check_aligned_slice(view->size, pixel.offset, pixel.count, pixel.stride);
    return false;
}

bool TrenchSprCWrite(const TrenchSprCData *spr, unsigned char **outBytes, uint32_t *outSize)
{
    if (outBytes)
        *outBytes = NULL;
    if (outSize)
        *outSize = 0;
    if (!outBytes || !outSize || !SprDataCheck(spr))
        return false;
    uint32_t pixels = (uint32_t)((uint64_t)spr->meta.width * (uint64_t)spr->meta.height);
    TrenchBinBuilder b;
    TrenchBinBuilderInit(&b, TRENCH_MAGIC_SPRC);
    bool ok = TrenchBinBuilderAddSection(&b, TRENCH_TAG_META, &spr->meta, 1u,
                                         (uint32_t)sizeof spr->meta) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_FRAM, spr->frames, spr->meta.frameCount,
                                         (uint32_t)sizeof(TrenchSprCFrame)) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, spr->pixels, pixels, 4u) &&
              TrenchBinBuilderFinish(&b, outBytes, outSize);
    TrenchBinBuilderFree(&b);
    return ok;
}

bool TrenchSprCRead(const TrenchBinView *view, TrenchSprCData *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!TrenchSprCValidate(view))
        return false;
    const void *metaPtr = NULL, *framePtr = NULL, *pixelPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_META, 1u, (uint32_t)sizeof(TrenchSprCMeta), &metaPtr))
        return false;
    memcpy(&out->meta, metaPtr, sizeof out->meta);
    uint64_t pixels = (uint64_t)out->meta.width * (uint64_t)out->meta.height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u))
        return false;
    if (!BinRequire(view, TRENCH_TAG_FRAM, out->meta.frameCount,
                    (uint32_t)sizeof(TrenchSprCFrame), &framePtr) ||
        !BinRequire(view, TRENCH_TAG_PIXL, (uint32_t)pixels, 4u, &pixelPtr))
        return false;
    out->frames = framePtr;
    out->pixels = pixelPtr;
    return true;
}

/* ---- .map_c ------------------------------------------------------------------------------------ */

static bool MapCells(const TrenchMapCHeader *h, uint32_t *outCells)
{
    if (h->width == 0u || h->height == 0u || h->levels == 0u)
        return false;
    /* 64-bit: a corrupt width*height must fail here, not wrap into a small slice. */
    uint64_t cells = (uint64_t)h->width * (uint64_t)h->height;
    if (cells > UINT32_MAX || cells * (uint64_t)h->levels > UINT32_MAX)
        return false;
    cells *= (uint64_t)h->levels;
    if (cells * 4ULL > UINT32_MAX) /* the prop layer's byte count */
        return false;
    *outCells = (uint32_t)cells;
    return true;
}

static bool MapDataCheck(const TrenchMapCData *d)
{
    if (!d)
        return false;
    uint32_t cells = 0;
    if (!MapCells(&d->header, &cells))
        return false;
    return d->terrain && d->walls && d->props;
}

bool TrenchMapCValidate(const TrenchBinView *view)
{
    if (!view || !view->bytes || view->header.magic != TRENCH_MAGIC_MAPC)
        return false;
    const void *headPtr = NULL, *terrPtr = NULL, *wallPtr = NULL, *propPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_HEAD, 1u, (uint32_t)sizeof(TrenchMapCHeader), &headPtr))
        return false;
    TrenchMapCHeader header;
    memcpy(&header, headPtr, sizeof header);
    uint32_t cells = 0;
    if (!MapCells(&header, &cells))
        return false;
    if (!BinRequire(view, TRENCH_TAG_TERR, cells, 1u, &terrPtr) ||
        !BinRequire(view, TRENCH_TAG_WALL, cells, 1u, &wallPtr) ||
        !BinRequire(view, TRENCH_TAG_PROP, cells, 4u, &propPtr))
        return false;
    /* Every layer is an aligned slice of exactly width*height*levels cells. */
    const uint32_t tags[3] = {TRENCH_TAG_TERR, TRENCH_TAG_WALL, TRENCH_TAG_PROP};
    const uint32_t strides[3] = {1u, 1u, 4u};
    for (int l = 0; l < 3; l++)
    {
        TrenchBinSection layer;
        bool found = false;
        for (uint32_t i = 0; i < view->header.section_count; i++)
            if (BinSectionAt(view, i, &layer) && layer.tag == tags[l])
            {
                found = true;
                break;
            }
        if (!found ||
            !trench_check_aligned_slice(view->size, layer.offset, layer.count, layer.stride) ||
            layer.count != cells || layer.stride != strides[l])
            return false;
    }
    return true;
}

bool TrenchMapCWrite(const TrenchMapCData *map, unsigned char **outBytes, uint32_t *outSize)
{
    if (outBytes)
        *outBytes = NULL;
    if (outSize)
        *outSize = 0;
    if (!outBytes || !outSize || !MapDataCheck(map))
        return false;
    uint32_t cells = 0;
    if (!MapCells(&map->header, &cells))
        return false;
    TrenchBinBuilder b;
    TrenchBinBuilderInit(&b, TRENCH_MAGIC_MAPC);
    bool ok = TrenchBinBuilderAddSection(&b, TRENCH_TAG_HEAD, &map->header, 1u,
                                         (uint32_t)sizeof map->header) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_TERR, map->terrain, cells, 1u) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_WALL, map->walls, cells, 1u) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_PROP, map->props, cells, 4u) &&
              TrenchBinBuilderFinish(&b, outBytes, outSize);
    TrenchBinBuilderFree(&b);
    return ok;
}

bool TrenchMapCRead(const TrenchBinView *view, TrenchMapCData *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!TrenchMapCValidate(view))
        return false;
    const void *headPtr = NULL, *terrPtr = NULL, *wallPtr = NULL, *propPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_HEAD, 1u, (uint32_t)sizeof(TrenchMapCHeader), &headPtr))
        return false;
    memcpy(&out->header, headPtr, sizeof out->header);
    uint32_t cells = 0;
    if (!MapCells(&out->header, &cells) ||
        !BinRequire(view, TRENCH_TAG_TERR, cells, 1u, &terrPtr) ||
        !BinRequire(view, TRENCH_TAG_WALL, cells, 1u, &wallPtr) ||
        !BinRequire(view, TRENCH_TAG_PROP, cells, 4u, &propPtr))
        return false;
    out->terrain = terrPtr;
    out->walls = wallPtr;
    out->props = propPtr;
    return true;
}

/* ---- .font_c ----------------------------------------------------------------------------------- */

static bool FontDataCheck(const TrenchFontCData *d)
{
    if (!d || d->header.atlas_width == 0u || d->header.atlas_height == 0u)
        return false;
    if (d->glyphCount && !d->glyphs)
        return false;
    uint64_t pixels = (uint64_t)d->header.atlas_width * (uint64_t)d->header.atlas_height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u) || !d->pixels)
        return false;
    uint32_t bufLen = (uint32_t)(pixels * 4ULL);
    /* The white pixel is what a drawer stretches for solid quads; it must exist. */
    if (!trench_check_image_subrect_rgba(bufLen, d->header.atlas_width, d->header.atlas_height,
                                         d->header.white_x, d->header.white_y, 1u, 1u))
        return false;
    for (uint32_t i = 0; i < d->glyphCount; i++)
    {
        const TrenchFontCGlyph *g = &d->glyphs[i];
        /* Codepoints strictly ascending: readers may binary-search, and duplicates are ambiguous. */
        if (i > 0u && g->codepoint <= d->glyphs[i - 1u].codepoint)
            return false;
        if (!trench_check_image_subrect_rgba(bufLen, d->header.atlas_width, d->header.atlas_height,
                                             g->x, g->y, g->w, g->h))
            return false;
    }
    return true;
}

bool TrenchFontCValidate(const TrenchBinView *view)
{
    if (!view || !view->bytes || view->header.magic != TRENCH_MAGIC_FNTC)
        return false;
    const void *headPtr = NULL, *glyphPtr = NULL, *pixelPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_HEAD, 1u, (uint32_t)sizeof(TrenchFontCHeader), &headPtr))
        return false;
    TrenchFontCHeader header;
    memcpy(&header, headPtr, sizeof header);
    uint64_t pixels = (uint64_t)header.atlas_width * (uint64_t)header.atlas_height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u))
        return false;
    uint32_t glyphCount = 0;
    if (!TrenchBinViewFindSection(view, TRENCH_TAG_GLYP, (uint32_t)sizeof(TrenchFontCGlyph),
                                  &glyphPtr, &glyphCount) ||
        !BinRequire(view, TRENCH_TAG_PIXL, (uint32_t)pixels, 4u, &pixelPtr))
        return false;
    TrenchFontCData data;
    data.header = header;
    data.glyphCount = glyphCount;
    data.glyphs = glyphPtr;
    data.pixels = pixelPtr;
    if (!FontDataCheck(&data))
        return false;
    TrenchBinSection pixel;
    for (uint32_t i = 0; i < view->header.section_count; i++)
        if (BinSectionAt(view, i, &pixel) && pixel.tag == TRENCH_TAG_PIXL)
            return trench_check_aligned_slice(view->size, pixel.offset, pixel.count, pixel.stride);
    return false;
}

bool TrenchFontCWrite(const TrenchFontCData *font, unsigned char **outBytes, uint32_t *outSize)
{
    if (outBytes)
        *outBytes = NULL;
    if (outSize)
        *outSize = 0;
    if (!outBytes || !outSize || !FontDataCheck(font))
        return false;
    uint32_t pixels =
        (uint32_t)((uint64_t)font->header.atlas_width * (uint64_t)font->header.atlas_height);
    TrenchBinBuilder b;
    TrenchBinBuilderInit(&b, TRENCH_MAGIC_FNTC);
    bool ok = TrenchBinBuilderAddSection(&b, TRENCH_TAG_HEAD, &font->header, 1u,
                                         (uint32_t)sizeof font->header) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_GLYP, font->glyphs, font->glyphCount,
                                         (uint32_t)sizeof(TrenchFontCGlyph)) &&
              TrenchBinBuilderAddSection(&b, TRENCH_TAG_PIXL, font->pixels, pixels, 4u) &&
              TrenchBinBuilderFinish(&b, outBytes, outSize);
    TrenchBinBuilderFree(&b);
    return ok;
}

bool TrenchFontCRead(const TrenchBinView *view, TrenchFontCData *out)
{
    if (!out)
        return false;
    memset(out, 0, sizeof *out);
    if (!TrenchFontCValidate(view))
        return false;
    const void *headPtr = NULL, *glyphPtr = NULL, *pixelPtr = NULL;
    if (!BinRequire(view, TRENCH_TAG_HEAD, 1u, (uint32_t)sizeof(TrenchFontCHeader), &headPtr))
        return false;
    memcpy(&out->header, headPtr, sizeof out->header);
    uint64_t pixels = (uint64_t)out->header.atlas_width * (uint64_t)out->header.atlas_height;
    if (pixels == 0u || pixels > (UINT32_MAX / 4u))
        return false;
    if (!TrenchBinViewFindSection(view, TRENCH_TAG_GLYP, (uint32_t)sizeof(TrenchFontCGlyph),
                                  &glyphPtr, &out->glyphCount) ||
        !BinRequire(view, TRENCH_TAG_PIXL, (uint32_t)pixels, 4u, &pixelPtr))
        return false;
    out->glyphs = glyphPtr;
    out->pixels = pixelPtr;
    return true;
}
