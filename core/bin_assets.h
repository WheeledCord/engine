/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_BIN_ASSETS_H
#define CORE_BIN_ASSETS_H

#include "core/config.h"
#include "core/trench_verified.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Compiled binary assets (.rig_c, .spr_c, .map_c, .font_c): one 16-byte-aligned chunk container
 * with verified headers, 100% headless C99 for libtrench_sim.a. Every section payload offset is
 * 16-byte aligned and every slice is bounds-checked with the overflow-safe validators from
 * core/trench_verified.h before a single byte of payload is handed to a caller.
 *
 * Container layout (all integers little-endian, the byte order of the struct memcpy):
 *   [0]                 TrenchBinHeader (16 bytes)
 *   [16]                section_count x TrenchBinSection (16 bytes each)
 *   [16 + count*16]     section payloads, each starting at a 16-byte aligned offset, each padded
 *                       to a multiple of 16 bytes; total_size covers the whole file.
 *
 * The Read calls return borrowed pointers into the viewed bytes: nothing is copied or allocated,
 * and the pointers stay valid only as long as the bytes do. Because payloads are 16-byte aligned
 * within the buffer, the buffer itself must be at least 4-byte aligned (malloc'd storage, such as
 * CoreReadData's, always is) for the typed section pointers to be dereferenceable. */

#define TRENCH_MAGIC_RIGC 0x43474952u /* "RIGC" */
#define TRENCH_MAGIC_SPRC 0x43525053u /* "SPRC" */
#define TRENCH_MAGIC_MAPC 0x4350414Du /* "MAPC" */
#define TRENCH_MAGIC_FNTC 0x43544E46u /* "FNTC" */
#define TRENCH_BIN_VERSION 1u

/* Fourcc tag helper: 'A','B','C','D' stored little-endian, matching the magic values above. */
#define TRENCH_FOURCC(a, b, c, d)                                                                  \
    ((uint32_t)(uint8_t)(a) | ((uint32_t)(uint8_t)(b) << 8) | ((uint32_t)(uint8_t)(c) << 16) |    \
     ((uint32_t)(uint8_t)(d) << 24))

/* Section tags. A tag is unique within one file; the magic says which format defines its meaning. */
#define TRENCH_TAG_META TRENCH_FOURCC('M', 'E', 'T', 'A') /* rig/spr metadata record */
#define TRENCH_TAG_BONE TRENCH_FOURCC('B', 'O', 'N', 'E') /* rig bones */
#define TRENCH_TAG_VERT TRENCH_FOURCC('V', 'E', 'R', 'T') /* rig vertex weights */
#define TRENCH_TAG_CLIP TRENCH_FOURCC('C', 'L', 'I', 'P') /* rig animation clips */
#define TRENCH_TAG_POSE TRENCH_FOURCC('P', 'O', 'S', 'E') /* rig pose frames, 12 floats per bone */
#define TRENCH_TAG_FRAM TRENCH_FOURCC('F', 'R', 'A', 'M') /* spr frame rects */
#define TRENCH_TAG_PIXL TRENCH_FOURCC('P', 'I', 'X', 'L') /* spr/font RGBA8 pixels, stride 4 */
#define TRENCH_TAG_HEAD TRENCH_FOURCC('H', 'E', 'A', 'D') /* map/font header record */
#define TRENCH_TAG_GLYP TRENCH_FOURCC('G', 'L', 'Y', 'P') /* font glyph table */
#define TRENCH_TAG_TERR TRENCH_FOURCC('T', 'E', 'R', 'R') /* map terrain layer, stride 1 */
#define TRENCH_TAG_WALL TRENCH_FOURCC('W', 'A', 'L', 'L') /* map wall layer, stride 1 */
#define TRENCH_TAG_PROP TRENCH_FOURCC('P', 'R', 'O', 'P') /* map prop layer, stride 4 */

typedef struct TrenchBinHeader
{
    uint32_t magic;
    uint32_t version;
    uint32_t section_count;
    uint32_t total_size;
} TrenchBinHeader;

typedef struct TrenchBinSection
{
    uint32_t tag;
    uint32_t offset; /* absolute byte offset in the file, 16-byte aligned */
    uint32_t count;  /* element count */
    uint32_t stride; /* bytes per element, never zero */
} TrenchBinSection;

/* The wire layout is fixed: these fail the build if a compiler ever pads them differently. */
typedef char TrenchBinHeaderSizeCheck[(sizeof(TrenchBinHeader) == 16) ? 1 : -1];
typedef char TrenchBinSectionSizeCheck[(sizeof(TrenchBinSection) == 16) ? 1 : -1];

/* ---- builder ---------------------------------------------------------------------------------- */

typedef struct TrenchBinBuilder
{
    uint32_t magic;
    TrenchBinSection *sections; /* offsets relative to the payload area until Finish */
    uint32_t sectionCount, sectionCapacity;
    unsigned char *payload;
    uint32_t payloadSize, payloadCapacity;
    bool failed;
} TrenchBinBuilder;

/** @brief Starts building a container with the given format magic.
 * @param b Builder storage, overwritten; NULL is ignored.
 * @return Nothing. Release with TrenchBinBuilderFree when done or failed. */
void TrenchBinBuilderInit(TrenchBinBuilder *b, uint32_t magic);

/** @brief Appends one section, padding the payload area so the section starts 16-byte aligned.
 * @param b An initialized builder that has not failed.
 * @param tag Section tag; must not already be present in this builder.
 * @param data Element bytes; may be NULL only when count is zero.
 * @param count Element count.
 * @param stride Bytes per element; must be positive, and count*stride must fit in uint32_t.
 * @return True on success; false marks the builder failed and adds nothing. */
bool TrenchBinBuilderAddSection(TrenchBinBuilder *b, uint32_t tag, const void *data, uint32_t count,
                                uint32_t stride);

/** @brief Writes the header and section table and hands over the finished file bytes.
 * @param b Builder to finish; consumed on success (safe to Free afterwards, reuse needs Init).
 * @param outBytes Receives malloc'd file bytes owned by the caller; NULL on failure.
 * @param outSize Receives the byte count, a multiple of 16; zero on failure.
 * @return True on success; false leaves the builder failed and outputs NULL/zero. */
bool TrenchBinBuilderFinish(TrenchBinBuilder *b, unsigned char **outBytes, uint32_t *outSize);

/** @brief Releases a builder's internal storage and zeroes it.
 * @param b Builder to release; NULL and an already-freed builder are accepted.
 * @return Nothing. Does not touch bytes a successful Finish handed over. */
void TrenchBinBuilderFree(TrenchBinBuilder *b);

/* ---- view ------------------------------------------------------------------------------------- */

typedef struct TrenchBinView
{
    const unsigned char *bytes;
    uint32_t size;
    TrenchBinHeader header;      /* copied by value: the bytes need no struct alignment */
    const unsigned char *table;  /* section_count descriptors, read with memcpy */
} TrenchBinView;

/** @brief Verifies a container header and every section descriptor against the buffer size.
 * @param view View storage, overwritten; NULL answers false.
 * @param bytes File bytes, borrowed; must outlive the view.
 * @param size Byte count; must be at least 16 and equal the header's total_size.
 * @param expectedMagic The format magic this file must carry.
 * @return True when the magic, version, total_size, the section table slice, and every section
 * descriptor pass trench_check_aligned_slice; false leaves the view zeroed. */
bool TrenchBinViewOpen(TrenchBinView *view, const void *bytes, uint32_t size, uint32_t expectedMagic);

/** @brief Finds one section by tag and checks its stride.
 * @param view An opened view.
 * @param tag Section tag to find.
 * @param expectedStride The stride the caller will read the section with; must match exactly.
 * @param outPtr Receives a borrowed pointer to the section payload; may be NULL.
 * @param outCount Receives the element count; may be NULL.
 * @return True when found with the expected stride; false clears the outputs. */
bool TrenchBinViewFindSection(const TrenchBinView *view, uint32_t tag, uint32_t expectedStride,
                              const void **outPtr, uint32_t *outCount);

/* ---- .rig_c: skeletal rig --------------------------------------------------------------------- */

/* Weights kept per vertex on the wire; matches CORE_RIG_WEIGHTS in core/rig_file.h, which checks
 * the two agree at compile time. Kept here so this header never reaches raylib. */
#define TRENCH_RIG_WEIGHTS 4

typedef struct TrenchRigCMeta
{
    float fps;
    uint32_t boneCount;
    uint32_t vertexCount;
    uint32_t clipCount;
    uint32_t frameCount; /* total pose frames across all clips */
} TrenchRigCMeta;

typedef struct TrenchRigCBone
{
    char name[32];
    int16_t parent; /* -1 for a root, otherwise strictly below the bone's own index (DAG order) */
    uint16_t pad;
    float rest[12]; /* top three rows of a row-major 4x4 model-space rest matrix */
} TrenchRigCBone;

typedef struct TrenchRigCVertex
{
    uint8_t bone[TRENCH_RIG_WEIGHTS];
    float weight[TRENCH_RIG_WEIGHTS];
} TrenchRigCVertex;

typedef struct TrenchRigCClip
{
    char name[64];
    uint32_t firstFrame; /* index into the POSE section */
    uint32_t frameCount;
} TrenchRigCClip;

typedef struct TrenchRigCData
{
    float fps;
    uint32_t boneCount, vertexCount, clipCount, frameCount;
    const TrenchRigCBone *bones;
    const TrenchRigCVertex *vertices;
    const TrenchRigCClip *clips;
    const float *poses; /* frameCount * boneCount * 12 floats, top three rows per bone */
} TrenchRigCData;

typedef char TrenchRigCMetaSizeCheck[(sizeof(TrenchRigCMeta) == 20) ? 1 : -1];
typedef char TrenchRigCBoneSizeCheck[(sizeof(TrenchRigCBone) == 84) ? 1 : -1];
typedef char TrenchRigCVertexSizeCheck[(sizeof(TrenchRigCVertex) == 20) ? 1 : -1];
typedef char TrenchRigCClipSizeCheck[(sizeof(TrenchRigCClip) == 72) ? 1 : -1];

/** @brief Validates a RIGC container's rig semantics on top of the verified slices.
 * @param view A view opened with TRENCH_MAGIC_RIGC.
 * @return True when counts and strides agree, bone parents form a DAG
 * (trench_check_bone_parents_dag), every vertex bone index is below boneCount, clip frame ranges
 * tile the pose section, and the pose frame slice passes trench_check_aligned_slice. */
bool TrenchRigCValidate(const TrenchBinView *view);

/** @brief Writes a verified .rig_c file.
 * @param rig Data to write; arrays borrowed, counts must match the arrays' lengths.
 * @param outBytes Receives malloc'd file bytes owned by the caller.
 * @param outSize Receives the byte count.
 * @return True on success; false on invalid data (same checks as TrenchRigCValidate) or allocation
 * failure, with outputs NULL/zero. */
bool TrenchRigCWrite(const TrenchRigCData *rig, unsigned char **outBytes, uint32_t *outSize);

/** @brief Reads a validated .rig_c into borrowed pointers.
 * @param view A view opened with TRENCH_MAGIC_RIGC.
 * @param out Receives counts and pointers into the view's bytes; zeroed on failure.
 * @return True when TrenchRigCValidate passes; false otherwise. */
bool TrenchRigCRead(const TrenchBinView *view, TrenchRigCData *out);

/* ---- .spr_c: sprite atlas --------------------------------------------------------------------- */

typedef struct TrenchSprCMeta
{
    uint32_t width, height; /* atlas dimensions in pixels */
    uint32_t frameCount;
    uint32_t flags;
} TrenchSprCMeta;

typedef struct TrenchSprCFrame
{
    uint32_t x, y, w, h;     /* frame rect within the atlas */
    uint32_t ox, oy, ow, oh; /* opaque subrect, within the frame rect */
} TrenchSprCFrame;

typedef struct TrenchSprCData
{
    TrenchSprCMeta meta;
    const TrenchSprCFrame *frames;
    const unsigned char *pixels; /* width * height * 4 bytes, RGBA8 */
} TrenchSprCData;

typedef char TrenchSprCMetaSizeCheck[(sizeof(TrenchSprCMeta) == 16) ? 1 : -1];
typedef char TrenchSprCFrameSizeCheck[(sizeof(TrenchSprCFrame) == 32) ? 1 : -1];

/** @brief Validates a SPRC container's atlas semantics on top of the verified slices.
 * @param view A view opened with TRENCH_MAGIC_SPRC.
 * @return True when counts and strides agree, width*height*4 fits the pixel buffer, and every
 * frame rect and opaque subrect passes trench_check_image_subrect_rgba against the RGBA buffer. */
bool TrenchSprCValidate(const TrenchBinView *view);

/** @brief Writes a verified .spr_c file.
 * @param spr Data to write; arrays borrowed.
 * @param outBytes Receives malloc'd file bytes owned by the caller.
 * @param outSize Receives the byte count.
 * @return True on success; false on invalid data or allocation failure, outputs NULL/zero. */
bool TrenchSprCWrite(const TrenchSprCData *spr, unsigned char **outBytes, uint32_t *outSize);

/** @brief Reads a validated .spr_c into borrowed pointers.
 * @param view A view opened with TRENCH_MAGIC_SPRC.
 * @param out Receives the meta by value and pointers into the view's bytes; zeroed on failure.
 * @return True when TrenchSprCValidate passes; false otherwise. */
bool TrenchSprCRead(const TrenchBinView *view, TrenchSprCData *out);

/* ---- .map_c: layered map ---------------------------------------------------------------------- */

typedef struct TrenchMapCHeader
{
    uint32_t width, height, levels, flags;
} TrenchMapCHeader;

typedef struct TrenchMapCData
{
    TrenchMapCHeader header;
    const uint8_t *terrain;  /* width * height * levels cells, one byte each */
    const uint8_t *walls;    /* width * height * levels cells, one byte each */
    const uint32_t *props;   /* width * height * levels cells, one id each */
} TrenchMapCData;

typedef char TrenchMapCHeaderSizeCheck[(sizeof(TrenchMapCHeader) == 16) ? 1 : -1];

/** @brief Validates a MAPC container's layer semantics on top of the verified slices.
 * @param view A view opened with TRENCH_MAGIC_MAPC.
 * @return True when width, height and levels are positive, width*height (64-bit) and the prop
 * byte count fit uint32_t, each layer holds exactly width*height*levels cells, and every layer
 * slice passes trench_check_aligned_slice. */
bool TrenchMapCValidate(const TrenchBinView *view);

/** @brief Writes a verified .map_c file.
 * @param map Data to write; layer arrays borrowed.
 * @param outBytes Receives malloc'd file bytes owned by the caller.
 * @param outSize Receives the byte count.
 * @return True on success; false on invalid data or allocation failure, outputs NULL/zero. */
bool TrenchMapCWrite(const TrenchMapCData *map, unsigned char **outBytes, uint32_t *outSize);

/** @brief Reads a validated .map_c into borrowed pointers.
 * @param view A view opened with TRENCH_MAGIC_MAPC.
 * @param out Receives the header by value and pointers into the view's bytes; zeroed on failure.
 * @return True when TrenchMapCValidate passes; false otherwise. */
bool TrenchMapCRead(const TrenchBinView *view, TrenchMapCData *out);

/* ---- .font_c: bitmap font --------------------------------------------------------------------- */

typedef struct TrenchFontCHeader
{
    uint32_t atlas_width, atlas_height, line_height, base_size, white_x, white_y;
} TrenchFontCHeader;

typedef struct TrenchFontCGlyph
{
    uint32_t codepoint;
    uint16_t x, y, w, h;
    int16_t xoff, yoff, xadvance, pad;
} TrenchFontCGlyph;

typedef struct TrenchFontCData
{
    TrenchFontCHeader header;
    uint32_t glyphCount;
    const TrenchFontCGlyph *glyphs;
    const unsigned char *pixels; /* atlas_width * atlas_height * 4 bytes, RGBA8 */
} TrenchFontCData;

typedef char TrenchFontCHeaderSizeCheck[(sizeof(TrenchFontCHeader) == 24) ? 1 : -1];
typedef char TrenchFontCGlyphSizeCheck[(sizeof(TrenchFontCGlyph) == 20) ? 1 : -1];

/** @brief Validates a FNTC container's font semantics on top of the verified slices.
 * @param view A view opened with TRENCH_MAGIC_FNTC.
 * @return True when the atlas dimensions and pixel buffer agree, the white pixel rect
 * (white_x, white_y, 1, 1) and every glyph subrect (g.x, g.y, g.w, g.h) pass
 * trench_check_image_subrect_rgba against the RGBA atlas. */
bool TrenchFontCValidate(const TrenchBinView *view);

/** @brief Writes a verified .font_c file.
 * @param font Data to write; arrays borrowed.
 * @param outBytes Receives malloc'd file bytes owned by the caller.
 * @param outSize Receives the byte count.
 * @return True on success; false on invalid data or allocation failure, outputs NULL/zero. */
bool TrenchFontCWrite(const TrenchFontCData *font, unsigned char **outBytes, uint32_t *outSize);

/** @brief Reads a validated .font_c into borrowed pointers.
 * @param view A view opened with TRENCH_MAGIC_FNTC.
 * @param out Receives the header by value and pointers into the view's bytes; zeroed on failure.
 * @return True when TrenchFontCValidate passes; false otherwise. */
bool TrenchFontCRead(const TrenchBinView *view, TrenchFontCData *out);

#endif
