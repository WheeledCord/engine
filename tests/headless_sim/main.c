/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* The headless half of the engine, linked with libtrench_sim alone: no raylib, no GL, no X11, no
   window. Everything here runs on a server with no display at all. */
#include "core/file.h"
#include "core/iso_grid.h"
#include "core/net_clock.h"
#include "core/object.h"
#include "core/rig_file.h"
#include "core/transform.h"
#include "core/trench_schema_gen.h"
#include "core/trench_verified.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void Check(bool ok, const char *what)
{
    if (!ok)
    {
        failures++;
        printf("FAIL: %s\n", what);
    }
}
static void ObjectsChecks(void)
{
    EngineObjects objects;
    Check(EngineObjectsInit(&objects), "an object pool initialises headlessly");
    Check(!EngineObjectsInit(NULL), "a null pool is refused");
    EngineObjectsFree(&objects);
    EngineObjectsFree(NULL);
}
static void FileChecks(void)
{
    const char *path = "headless_sim_file.txt";
    CoreAtomicFile atomic;
    FILE *file = CoreAtomicBegin(&atomic, path);
    Check(file != NULL, "an atomic save opens its temporary");
    if (file)
        fputs("headless\n", file);
    Check(CoreAtomicCommit(&atomic, true), "a successful atomic save replaces the destination");
    char *text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the saved text reads back whole");
    CoreFreeFile(text);
    /* A failed save leaves the old file intact and takes the temporary with it. */
    file = CoreAtomicBegin(&atomic, path);
    if (file)
        fputs("interrupted", file);
    Check(!CoreAtomicCommit(&atomic, false), "a failed atomic save does not replace the destination");
    text = CoreReadFile(path);
    Check(text && strcmp(text, "headless\n") == 0, "the old file survives a failed save");
    CoreFreeFile(text);
    Check(CoreReadFile("headless_sim_no_such_file") == NULL, "a missing file reads as NULL");
    remove(path);
    remove("headless_sim_file.txt.tmp");
}
static void GridChecks(void)
{
    IsoHex origin = {0, 0};
    Check(IsoHexDistance(origin, origin) == 0, "a hex is no steps from itself");
    for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
    {
        IsoHex neighbour = IsoHexNeighbour(origin, (IsoDir)dir);
        Check(IsoHexDistance(origin, neighbour) == 1, "every neighbour is one step away");
        Check(IsoHexDistance(neighbour, origin) == 1, "hex distance is symmetric");
    }
}
static void TransformChecks(void)
{
    Matrix m = TransformMatrix(TransformIdentity());
    Check(fabsf(m.m0 - 1) < 1e-6f && fabsf(m.m5 - 1) < 1e-6f && fabsf(m.m10 - 1) < 1e-6f &&
              fabsf(m.m15 - 1) < 1e-6f && fabsf(m.m12) < 1e-6f && fabsf(m.m13) < 1e-6f &&
              fabsf(m.m14) < 1e-6f,
          "an identity transform makes an identity matrix");
    Transform t = TransformIdentity();
    t.translation = (Vector3){1, 2, 3};
    m = TransformMatrix(t);
    Check(fabsf(m.m12 - 1) < 1e-6f && fabsf(m.m13 - 2) < 1e-6f && fabsf(m.m14 - 3) < 1e-6f,
          "translation lands in the matrix's last column");
}
static void NetClockChecks(void)
{
    CoreNetClock clock;
    Check(CoreNetClockInit(&clock, 60, 20), "a server clock starts at 60 ticks and 20 snapshots");
    Check(!CoreNetClockInit(&clock, 0, 20), "a zero tick rate is refused");
    Check(CoreNetClockInit(&clock, 60, 20), "the clock restarts after a refusal");
    Check(CoreNetClockAdvance(&clock, 1.0 / 60.0, 10) == 1, "one sixtieth of a second is one tick");
    Check(CoreNetClockAdvance(&clock, 0.5, 4) == 4, "a stall is capped at the ceiling");
    Check(CoreNetClockNow() >= 0, "monotonic time needs no window");
}
static void RigChecks(void)
{
    /* A truncated .rig: the magic alone, then a header cut short. Both must be refused, leaving
       the rig zeroed, without touching anything a window would provide. */
    const char *path = "headless_sim_truncated.rig";
    FILE *file = fopen(path, "wb");
    Check(file != NULL, "the truncated rig fixture opens");
    if (file)
    {
        fwrite("RIGB", 1, 4, file);
        fclose(file);
    }
    CoreRigFile rig;
    Check(!CoreRigFileLoad(&rig, path), "a rig cut after its magic is refused");
    Check(!rig.bones && !rig.clips && rig.boneCount == 0, "a refused rig is left zeroed");
    CoreRigFileFree(&rig);
    file = fopen(path, "wb");
    if (file)
    {
        static const unsigned char partial[10] = {'R', 'I', 'G', 'B', 0, 0, 0, 0, 1, 0};
        fwrite(partial, 1, sizeof partial, file);
        fclose(file);
    }
    Check(!CoreRigFileLoad(&rig, path), "a rig with a truncated header is refused");
    CoreRigFileFree(&rig);
    Check(!CoreRigFileLoad(&rig, "headless_sim_no_such_rig"), "a missing rig is refused");
    remove(path);
}
/* ---- verified schema: the algebra proven in tools/trench-gen, exercised as C ------------------ */

static void HandleChecks(void)
{
    Check(TRENCH_HANDLE_NIL == 0u, "the nil handle is zero");
    Check(trench_handle_pack(0u, 0u) == TRENCH_HANDLE_NIL, "generation zero packs to nil");
    static const uint16_t gens[] = {1u, 2u, 0x07FFu, 0x0FFFu};
    static const uint32_t slots[] = {0u, 1u, 63u, 64u, 1023u, 0x000FFFFFu};
    for (size_t g = 0; g < sizeof gens / sizeof gens[0]; g++)
    {
        for (size_t s = 0; s < sizeof slots / sizeof slots[0]; s++)
        {
            uint32_t h = trench_handle_pack(gens[g], slots[s]);
            Check(trench_handle_slot(h) == slots[s], "a packed handle keeps its slot");
            Check(trench_handle_gen(h) == gens[g], "a packed handle keeps its generation");
            Check(h != TRENCH_HANDLE_NIL, "a live generation never packs to nil");
        }
    }
    /* Out-of-range inputs are masked, not trusted. */
    Check(trench_handle_pack(0x1234u, 0x001ABCDEu) == 0x234ABCDEu, "pack masks to 12 and 20 bits");
    Check(trench_handle_slot(0xFFFFFFFFu) == 0x000FFFFFu, "slot extraction masks to 20 bits");
    Check(trench_handle_gen(0xFFFFFFFFu) == 0x0FFFu, "generation extraction masks to 12 bits");
    /* Bump wraps 0xFFF -> 1 and never produces zero. */
    Check(trench_handle_bump_gen(0u) == 1u, "bumping zero starts at one");
    Check(trench_handle_bump_gen(1u) == 2u, "bumping advances the generation");
    Check(trench_handle_bump_gen(0x0FFEu) == 0x0FFFu, "bumping reaches the maximum");
    Check(trench_handle_bump_gen(0x0FFFu) == 1u, "the generation wraps 0xFFF to 1, never to 0");
    for (uint32_t g = 0u; g <= 0x0FFFu; g++)
    {
        uint16_t next = trench_handle_bump_gen((uint16_t)g);
        Check(next != 0u, "no generation bumps to zero");
        Check(next == (g == 0x0FFFu ? 1u : g + 1u), "bumping is successor modulo the wrap");
    }
}

static bool DrawKeySame(TrenchDrawKeyFields a, TrenchDrawKeyFields b)
{
    return a.pass == b.pass && a.layer == b.layer && a.translucent == b.translucent &&
           a.shader == b.shader && a.texture == b.texture && a.mesh == b.mesh && a.depth == b.depth;
}
static void DrawKeyRoundtrip(TrenchDrawKeyFields k, const char *what)
{
    Check(DrawKeySame(trench_draw_key_decode(trench_draw_key_encode(k)), k), what);
}
static void DrawKeyChecks(void)
{
    TrenchDrawKeyFields zero = {0, 0, false, 0, 0, 0, 0};
    DrawKeyRoundtrip(zero, "an all-zero opaque key roundtrips");
    zero.translucent = true;
    DrawKeyRoundtrip(zero, "an all-zero translucent key roundtrips");
    TrenchDrawKeyFields max_opaque = {15, 15, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    DrawKeyRoundtrip(max_opaque, "a maximal opaque key roundtrips");
    TrenchDrawKeyFields max_trans = {15, 15, true, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    DrawKeyRoundtrip(max_trans, "a maximal translucent key roundtrips");
    TrenchDrawKeyFields mixed = {3, 7, false, 123, 456, 789, 0x54321};
    DrawKeyRoundtrip(mixed, "a mixed opaque key roundtrips");
    mixed.translucent = true;
    DrawKeyRoundtrip(mixed, "a mixed translucent key roundtrips");
    /* Out-of-range fields are masked on encode; the masked key is the bijection's domain. */
    TrenchDrawKeyFields wild = {0xAB, 0xCD, false, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFFFFFFu};
    TrenchDrawKeyFields masked = {0x0B, 0x0D, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    Check(DrawKeySame(trench_draw_key_decode(trench_draw_key_encode(wild)), masked),
          "encode masks every field to its bit width");

    /* Ordering: pass, then layer, then opaque-before-translucent. */
    TrenchDrawKeyFields early_pass = {0, 15, true, 0x07FF, 0x0FFF, 0x0FFF, 0};
    TrenchDrawKeyFields late_pass = {1, 0, false, 0, 0, 0, 0x000FFFFF};
    Check(trench_draw_key_encode(early_pass) < trench_draw_key_encode(late_pass),
          "pass dominates every other field");
    TrenchDrawKeyFields layer0 = {2, 0, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields layer1 = {2, 1, false, 0, 0, 0, 0};
    Check(trench_draw_key_encode(layer0) < trench_draw_key_encode(layer1),
          "layer sorts after pass");
    TrenchDrawKeyFields opaque = {2, 3, false, 0x07FF, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields trans = {2, 3, true, 0, 0, 0, 0};
    Check(trench_draw_key_encode(opaque) < trench_draw_key_encode(trans),
          "opaque draws sort before translucent draws in the same pass and layer");

    /* Opaque: state-first (shader, texture, mesh), depth front-to-back last. */
    TrenchDrawKeyFields shader1 = {2, 3, false, 1, 0x0FFF, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields shader2 = {2, 3, false, 2, 0, 0, 0};
    Check(trench_draw_key_encode(shader1) < trench_draw_key_encode(shader2),
          "opaque keys group by shader before depth");
    TrenchDrawKeyFields tex1 = {2, 3, false, 5, 1, 0x0FFF, 0x000FFFFF};
    TrenchDrawKeyFields tex2 = {2, 3, false, 5, 2, 0, 0};
    Check(trench_draw_key_encode(tex1) < trench_draw_key_encode(tex2),
          "opaque keys group by texture within a shader");
    TrenchDrawKeyFields mesh1 = {2, 3, false, 5, 7, 1, 0x000FFFFF};
    TrenchDrawKeyFields mesh2 = {2, 3, false, 5, 7, 2, 0};
    Check(trench_draw_key_encode(mesh1) < trench_draw_key_encode(mesh2),
          "opaque keys group by mesh within a texture");
    TrenchDrawKeyFields near = {2, 3, false, 5, 7, 9, 10};
    TrenchDrawKeyFields far = {2, 3, false, 5, 7, 9, 20};
    Check(trench_draw_key_encode(near) < trench_draw_key_encode(far),
          "opaque depth sorts front-to-back within a state group");

    /* Translucent: back-to-front depth first, then state grouping. */
    TrenchDrawKeyFields trans_far = {2, 3, true, 0, 0, 0, 100};
    TrenchDrawKeyFields trans_near = {2, 3, true, 0x07FF, 0x0FFF, 0x0FFF, 50};
    Check(trench_draw_key_encode(trans_far) < trench_draw_key_encode(trans_near),
          "translucent depth sorts back-to-front ahead of state");
    TrenchDrawKeyFields trans_shader1 = {2, 3, true, 1, 0x0FFF, 0x0FFF, 100};
    TrenchDrawKeyFields trans_shader2 = {2, 3, true, 2, 0, 0, 100};
    Check(trench_draw_key_encode(trans_shader1) < trench_draw_key_encode(trans_shader2),
          "translucent keys group by shader at equal depth");
    TrenchDrawKeyFields trans_tex1 = {2, 3, true, 5, 1, 0x0FFF, 100};
    TrenchDrawKeyFields trans_tex2 = {2, 3, true, 5, 2, 0, 100};
    Check(trench_draw_key_encode(trans_tex1) < trench_draw_key_encode(trans_tex2),
          "translucent keys group by texture at equal depth and shader");
}

static void Q10Checks(void)
{
    static const int32_t values[] = {-99999999, INT32_MIN, -8388609, -8388608, -1, 0, 1,
                                     8388606, 8388607, 99999999, INT32_MAX};
    for (size_t i = 0; i < sizeof values / sizeof values[0]; i++)
    {
        int32_t x = values[i];
        int32_t expect = x < -8388608 ? -8388608 : (x > 8388607 ? 8388607 : x);
        int32_t c = trench_q10_clamp24(x);
        Check(c == expect, "q10 clamps to the signed 24-bit range");
        Check(trench_q10_clamp24(c) == c, "q10 clamping is idempotent");
        uint32_t w = trench_q10_encode24(x);
        Check(w <= 0x00FFFFFFu, "the q10 wire word fits in 24 bits");
        Check(trench_q10_decode24(w) == c, "decode(encode(x)) equals clamp(x)");
        Check(trench_q10_encode24(trench_q10_decode24(w)) == w, "encode(decode(w)) equals w");
    }
    Check(trench_q10_encode24(-1) == 0x00FFFFFFu, "-1 encodes to all 24 bits set");
    Check(trench_q10_encode24(-8388608) == 0x00800000u, "the minimum encodes to the sign bit alone");
    Check(trench_q10_encode24(8388607) == 0x007FFFFFu, "the maximum encodes to 23 bits set");
    Check(trench_q10_decode24(0xFFFFFFFFu) == -1, "decode masks away bits above 24");
    Check(trench_q10_decode24(0xFF800000u) == -8388608, "decode sign-extends the 24-bit minimum");
    Check(trench_q10_decode24(0x007FFFFFu) == 8388607, "decode keeps the 24-bit maximum");
    Check(trench_q10_decode24(0xFF000001u) == 1, "decode ignores the high byte");
}

static void DeltaAlgebraChecks(void)
{
    static const uint64_t masks[] = {UINT64_C(0), UINT64_MAX, UINT64_C(0xAAAAAAAAAAAAAAAA),
                                     UINT64_C(0x5555555555555555), UINT64_C(1),
                                     UINT64_C(0x8000000000000000), UINT64_C(0x00000000FFFFFFFF)};
    const size_t n = sizeof masks / sizeof masks[0];
    for (size_t i = 0; i < n; i++)
    {
        for (size_t j = 0; j < n; j++)
        {
            for (size_t k = 0; k < n; k++)
            {
                uint64_t live1 = masks[i], live2 = masks[j], sg = masks[k];
                uint64_t destroyed = trench_delta_destroyed(live1, live2, sg);
                uint64_t spawned = trench_delta_spawned(live1, live2, sg);
                uint64_t updated = trench_delta_updated(live1, live2, sg, UINT64_MAX);
                uint64_t unchanged = trench_delta_unchanged(live1, live2, sg, UINT64_MAX);
                Check(trench_delta_reconstruct_live(live1, destroyed, spawned) == live2,
                      "the delta masks reconstruct the new occupancy exactly");
                Check((spawned & updated) == UINT64_C(0), "spawned and updated never overlap");
                Check((destroyed & updated) == UINT64_C(0), "destroyed and updated never overlap");
                Check((spawned | updated | unchanged) == live2,
                      "spawned, updated and unchanged partition the new live set");
            }
        }
    }
}

static void BitstreamChecks(void)
{
    uint8_t buf[32];
    TrenchBitWriter bw;
    trench_bw_init(&bw, buf, sizeof buf);
    trench_bw_put_bits(&bw, UINT64_C(1), 1u);
    trench_bw_put_bits(&bw, UINT64_C(0xABCDEF), 24u);
    trench_bw_put_bits(&bw, UINT64_C(0xDEADBEEF), 32u);
    trench_bw_put_bits(&bw, UINT64_C(0x0123456789ABCDEF), 64u);
    Check(!bw.overflow, "121 bits fit a 32-byte buffer");
    Check(trench_bw_bytes_written(&bw) == 16u, "121 bits occupy 16 bytes");
    TrenchBitReader br;
    trench_br_init(&br, buf, 121u);
    Check(trench_br_get_bits(&br, 1u) == UINT64_C(1), "the 1-bit field reads back");
    Check(trench_br_get_bits(&br, 24u) == UINT64_C(0xABCDEF), "the 24-bit field reads back");
    Check(trench_br_get_bits(&br, 32u) == UINT64_C(0xDEADBEEF), "the 32-bit field reads back");
    Check(trench_br_get_bits(&br, 64u) == UINT64_C(0x0123456789ABCDEF), "the 64-bit field reads back");
    Check(!br.overflow, "reading exactly the written bits does not overflow");
    Check(trench_br_get_bits(&br, 1u) == UINT64_C(0) && br.overflow, "reading past the end overflows");
    /* Overflow is sticky and guarded. */
    uint8_t tiny[1];
    trench_bw_init(&bw, tiny, sizeof tiny);
    trench_bw_put_bits(&bw, UINT64_C(0), 9u);
    Check(bw.overflow, "nine bits do not fit one byte");
    trench_bw_put_bits(&bw, UINT64_C(0), 1u);
    Check(bw.overflow, "writer overflow is sticky");
    trench_bw_init(&bw, tiny, sizeof tiny);
    trench_bw_put_bits(&bw, UINT64_C(0), 65u);
    Check(bw.overflow, "a write wider than 64 bits is refused");
    trench_bw_init(&bw, NULL, 0u);
    trench_bw_put_bits(&bw, UINT64_C(0), 1u);
    Check(bw.overflow, "a null writer buffer overflows instead of crashing");
    trench_bw_init(NULL, tiny, sizeof tiny);
    trench_bw_put_bits(NULL, UINT64_C(0), 1u);
    Check(trench_bw_bytes_written(NULL) == 0u, "null writer guards are safe");
    trench_br_init(NULL, buf, 8u);
    Check(trench_br_get_bits(NULL, 1u) == UINT64_C(0), "null reader guards are safe");
}

static void ValidatorChecks(void)
{
    /* Aligned slices: 16-byte alignment, offset and count*stride inside the file, no 32-bit wrap. */
    Check(trench_check_aligned_slice(1024u, 0u, 64u, 16u), "an aligned slice inside the file passes");
    Check(trench_check_aligned_slice(1024u, 16u, 63u, 16u), "a slice ending exactly at EOF passes");
    Check(trench_check_aligned_slice(1024u, 1024u, 0u, 16u), "an empty slice at EOF passes");
    Check(!trench_check_aligned_slice(1024u, 8u, 1u, 16u), "an unaligned offset is refused");
    Check(!trench_check_aligned_slice(1024u, 1040u, 0u, 16u), "an offset past EOF is refused");
    Check(!trench_check_aligned_slice(1024u, 16u, 64u, 16u), "a slice running past EOF is refused");
    Check(!trench_check_aligned_slice(0xFFFFFFFFu, 0u, 0xFFFFFFFFu, 16u),
          "a count*stride product that wraps 32 bits is refused");
    Check(!trench_check_aligned_slice(0xFFFFFFFFu, 0u, 0x10000000u, 16u),
          "a slice of exactly 2^32 bytes is refused");
    Check(trench_check_aligned_slice(0xFFFFFFFFu, 0xFFFFFF00u, 15u, 16u),
          "a slice near the 4 GiB boundary passes");

    /* RGBA subrects: nonzero dimensions, pixels inside the buffer, edges inside the image. */
    Check(trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 64u, 64u),
          "a full-image rect passes");
    Check(trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 16u, 16u, 32u, 32u),
          "an interior subrect passes");
    Check(trench_check_image_subrect_rgba(4u, 1u, 1u, 0u, 0u, 1u, 1u), "a one-pixel image passes");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 65u, 64u),
          "a rect wider than the image is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 16u, 16u, 49u, 32u),
          "a rect running past the right edge is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0u, 64u, 65u),
          "a rect taller than the image is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u - 1u, 64u, 64u, 0u, 0u, 64u, 64u),
          "a buffer one byte short is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 0u, 64u, 0u, 0u, 0u, 0u),
          "a zero width is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 0u, 0u, 0u, 0u, 0u),
          "a zero height is refused");
    Check(!trench_check_image_subrect_rgba(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, 1u, 1u),
          "UINT32_MAX dimensions are refused");
    Check(!trench_check_image_subrect_rgba(0xFFFFFFFFu, 65536u, 65536u, 0u, 0u, 1u, 1u),
          "a pixel count that wraps 32 bits is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0xFFFFFFFFu, 0u, 2u, 1u),
          "an rx+rw sum that wraps 32 bits is refused");
    Check(!trench_check_image_subrect_rgba(4u * 64u * 64u, 64u, 64u, 0u, 0xFFFFFFFFu, 1u, 2u),
          "an ry+rh sum that wraps 32 bits is refused");

    /* Bone parents: every parent is -1 or an earlier bone, which makes cycles impossible. */
    static const int16_t good[] = {-1, 0, 0, 1, 2};
    Check(trench_check_bone_parents_dag(good, 5u), "a parent-before-child bone list is a DAG");
    static const int16_t roots[] = {-1, -1, -1};
    Check(trench_check_bone_parents_dag(roots, 3u), "disconnected roots form a DAG");
    Check(trench_check_bone_parents_dag(NULL, 0u), "an empty bone list is a DAG");
    Check(!trench_check_bone_parents_dag(NULL, 1u), "a null parent array with bones is refused");
    static const int16_t self_loop[] = {-1, 1};
    Check(!trench_check_bone_parents_dag(self_loop, 2u), "a self-loop is refused");
    static const int16_t cycle[] = {1, 0};
    Check(!trench_check_bone_parents_dag(cycle, 2u), "a two-bone cycle is refused");
    static const int16_t forward[] = {-1, 2, 1};
    Check(!trench_check_bone_parents_dag(forward, 3u), "a forward parent reference is refused");
    static const int16_t out_of_range[] = {-1, 5};
    Check(!trench_check_bone_parents_dag(out_of_range, 2u), "an out-of-range parent is refused");
    static const int16_t bad_neg[] = {-2};
    Check(!trench_check_bone_parents_dag(bad_neg, 1u), "a parent below -1 is refused");
}

static void SchemaMetaChecks(void)
{
    Check(TRENCH_BODY_KIND_ID == 1u && TRENCH_BODY_CAPACITY == 1024u, "body is kind 1 with 1024 slots");
    Check(TRENCH_RENDERABLE_KIND_ID == 2u && TRENCH_RENDERABLE_CAPACITY == 1024u,
          "renderable is kind 2 with 1024 slots");
    Check(TRENCH_ISO_ACTOR_KIND_ID == 3u && TRENCH_ISO_ACTOR_CAPACITY == 512u,
          "iso_actor is kind 3 with 512 slots");
    Check(TRENCH_TF_GAME_KIND_ID == 4u && TRENCH_TF_GAME_CAPACITY == 64u, "tf_game is kind 4 with 64 slots");
    Check(TRENCH_TF_SOLDIER_KIND_ID == 5u && TRENCH_TF_SOLDIER_CAPACITY == 64u,
          "tf_soldier is kind 5 with 64 slots");
    Check(TRENCH_TF_ENEMY_KIND_ID == 6u && TRENCH_TF_ENEMY_CAPACITY == 128u,
          "tf_enemy is kind 6 with 128 slots");
    Check(TRENCH_TF_SHELL_KIND_ID == 7u && TRENCH_TF_SHELL_CAPACITY == 128u,
          "tf_shell is kind 7 with 128 slots");
    Check(TRENCH_TF_PROP_KIND_ID == 8u && TRENCH_TF_PROP_CAPACITY == 256u, "tf_prop is kind 8 with 256 slots");
    Check(TRENCH_BODY_FIELD_COUNT == 13u && TRENCH_RENDERABLE_FIELD_COUNT == 6u &&
              TRENCH_ISO_ACTOR_FIELD_COUNT == 7u && TRENCH_TF_GAME_FIELD_COUNT == 9u &&
              TRENCH_TF_SOLDIER_FIELD_COUNT == 16u && TRENCH_TF_ENEMY_FIELD_COUNT == 7u &&
              TRENCH_TF_SHELL_FIELD_COUNT == 7u && TRENCH_TF_PROP_FIELD_COUNT == 7u,
          "every kind exports its field count");
    Check(strcmp(trench_body_fields[0].name, "parent") == 0 &&
              trench_body_fields[0].type == TRENCH_FIELD_HANDLE &&
              trench_body_fields[0].target_kind != NULL &&
              strcmp(trench_body_fields[0].target_kind, "body") == 0,
          "body parent handles target the body kind");
    Check(trench_iso_actor_fields[0].target_kind != NULL &&
              strcmp(trench_iso_actor_fields[0].target_kind, "body") == 0,
          "iso_actor parents target the body kind");
    Check(trench_tf_prop_fields[0].target_kind != NULL &&
              strcmp(trench_tf_prop_fields[0].target_kind, "tf_soldier") == 0,
          "tf_prop parents target the tf_soldier kind");
    Check(trench_body_fields[1].target_kind == NULL, "non-handle fields have no target kind");
    Check(trench_body_fields[1].type == TRENCH_FIELD_Q10_COORD &&
              trench_body_fields[1].offset == offsetof(TrenchBodyTable, col_pos_x) &&
              trench_body_fields[1].elem_size == sizeof(int32_t),
          "field meta locates the q10 position column");
    Check(trench_body_fields[10].type == TRENCH_FIELD_F32 &&
              trench_renderable_fields[4].type == TRENCH_FIELD_COLOR &&
              trench_renderable_fields[5].type == TRENCH_FIELD_BOOL &&
              trench_tf_shell_fields[6].type == TRENCH_FIELD_BOOL,
          "field meta carries the column types");
    for (uint32_t f = 0u; f < TRENCH_BODY_FIELD_COUNT; f++)
        Check(trench_body_fields[f].col_id == f, "field meta column ids are dense");
    Check(strcmp(trench_tf_soldier_fields[15].name, "walk_phase") == 0 &&
              !trench_tf_soldier_fields[15].networked,
          "walk_phase is the soldier's local-only column");
    for (uint32_t f = 0u; f < 15u; f++)
        Check(trench_tf_soldier_fields[f].networked, "the soldier's state columns are networked");
}

/* Every networked column of every live slot must reconstruct bit-exactly. */
static void CheckNetColumns(const void *cur, const void *target, const TrenchFieldMeta *fields,
                            uint32_t fieldCount, uint32_t capacity, const uint64_t *live, const char *what)
{
    for (uint32_t slot = 0u; slot < capacity; slot++)
    {
        if (((live[slot >> 6] >> (slot & 63u)) & UINT64_C(1)) == UINT64_C(0))
            continue;
        for (uint32_t f = 0u; f < fieldCount; f++)
        {
            const TrenchFieldMeta *m = &fields[f];
            if (!m->networked)
                continue;
            const uint8_t *a = (const uint8_t *)cur + m->offset + (size_t)slot * m->elem_size;
            const uint8_t *b = (const uint8_t *)target + m->offset + (size_t)slot * m->elem_size;
            Check(memcmp(a, b, m->elem_size) == 0, what);
        }
    }
}

static TrenchBodyTable body_base, body_cur, body_target, body_inplace, body_full;
static void BodyTableChecks(void)
{
    trench_body_init(&body_cur);
    Check(body_cur.count == 0u && body_cur.high_water == 0u && body_cur.free_count == 0u,
          "an initialised body table is empty");
    Check(body_cur.gen[0] == 1u && body_cur.gen[TRENCH_BODY_CAPACITY - 1u] == 1u,
          "generations start at one");
    Check(!trench_body_alive(&body_cur, TRENCH_HANDLE_NIL), "nil is never alive");
    uint32_t a = trench_body_spawn(&body_cur);
    Check(a == trench_handle_pack(1u, 0u), "the first spawn is slot 0 generation 1");
    Check(trench_body_alive(&body_cur, a), "a spawned body is alive");
    Check(body_cur.count == 1u, "spawn raises the count");
    Check(body_cur.col_pos_x[0] == 0 && body_cur.col_yaw[0] == 0.0f && body_cur.col_parent[0] == 0u,
          "spawned columns take their defaults");
    uint32_t b = trench_body_spawn(&body_cur);
    uint32_t c = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(b) == 1u && trench_handle_slot(c) == 2u, "spawns fill fresh slots in order");
    Check(trench_body_destroy(&body_cur, b), "destroying a live body succeeds");
    Check(!trench_body_alive(&body_cur, b), "a destroyed handle is dead");
    Check(!trench_body_destroy(&body_cur, b), "a second destroy is refused");
    Check(!trench_body_destroy(&body_cur, TRENCH_HANDLE_NIL), "destroying nil is refused");
    uint32_t b2 = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(b2) == trench_handle_slot(b), "a freed slot is reused");
    Check(trench_handle_gen(b2) == 2u, "the reused slot carries a new generation");
    Check(b2 != b && !trench_body_alive(&body_cur, b), "the stale handle stays dead");
    Check(trench_body_alive(&body_cur, b2), "the reused handle is alive");

    /* Networked q10 columns clamp on snap; local-only columns are untouched. */
    body_cur.col_pos_x[0] = 1234;
    body_cur.col_pos_y[0] = -5678;
    body_cur.col_pos_z[0] = 99999999;
    body_cur.col_prev_x[0] = 99999999;
    body_cur.col_vel_x[0] = -42;
    body_cur.col_yaw[0] = 1.5f;
    body_cur.col_flags[0] = 0xDEADBEEFu;
    body_cur.col_parent[0] = c;
    body_cur.col_next_think_tick[0] = 99u;
    trench_body_snap_networked(&body_cur);
    trench_body_snap_networked(NULL);
    Check(body_cur.col_pos_z[0] == 8388607, "snap clamps networked q10 coordinates");
    Check(body_cur.col_prev_x[0] == 99999999, "snap leaves local-only coordinates alone");

    /* Diverge from the baseline: update a and b2, destroy c, respawn its slot as d, spawn e. */
    memcpy(&body_base, &body_cur, sizeof body_base);
    body_cur.col_pos_x[0] += 1024;
    body_cur.col_yaw[1] = 3.25f;
    Check(trench_body_destroy(&body_cur, c), "the delta scenario destroys c");
    uint32_t d = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(d) == 2u && trench_handle_gen(d) == 2u,
          "the respawned slot reuses c's slot at generation 2");
    body_cur.col_pos_x[2] = -777;
    body_cur.col_vel_z[2] = 55;
    uint32_t e = trench_body_spawn(&body_cur);
    Check(trench_handle_slot(e) == 3u, "a further spawn takes the next fresh slot");
    body_cur.col_pos_y[3] = 4096;
    trench_body_snap_networked(&body_cur);

    uint8_t delta_buf[8192];
    TrenchBitWriter bw;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_cur, &bw), "the body delta writes without overflow");
    Check(!bw.overflow, "the body delta fits the buffer");
    TrenchBitReader br;
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    trench_body_init(&body_target);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "the body delta reads back");
    Check(!br.overflow, "the body delta consumes exactly its bits");
    Check(body_target.count == body_cur.count && body_target.high_water == body_cur.high_water,
          "count and high water reconstruct");
    Check(memcmp(body_target.live, body_cur.live, sizeof body_cur.live) == 0,
          "occupancy reconstructs exactly");
    Check(memcmp(body_target.gen, body_cur.gen, sizeof body_cur.gen) == 0,
          "generations reconstruct exactly");
    Check(trench_body_alive(&body_target, a) && trench_body_alive(&body_target, b2) &&
              trench_body_alive(&body_target, d) && trench_body_alive(&body_target, e),
          "every live handle is alive on the client");
    Check(!trench_body_alive(&body_target, c) && !trench_body_alive(&body_target, b),
          "destroyed and stale handles are dead on the client");
    Check(body_target.col_pos_x[0] == 1234 + 1024, "the updated position reconstructs");
    Check(body_target.col_yaw[1] == 3.25f, "the updated float reconstructs bit-exactly");
    Check(body_target.col_pos_x[2] == -777 && body_target.col_vel_z[2] == 55,
          "the respawned slot's fields reconstruct");
    Check(body_target.col_pos_y[3] == 4096, "the newly spawned slot's fields reconstruct");
    Check(body_target.col_prev_x[0] == 99999999 && body_target.col_next_think_tick[0] == 99u,
          "local-only columns survive from the baseline");
    CheckNetColumns(&body_cur, &body_target, trench_body_fields, TRENCH_BODY_FIELD_COUNT,
                    TRENCH_BODY_CAPACITY, body_cur.live, "every networked body column reconstructs bit-exact");

    /* The same delta applies in place, with baseline and target the same table. */
    memcpy(&body_inplace, &body_base, sizeof body_inplace);
    TrenchBitReader br2;
    trench_br_init(&br2, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_inplace, &body_inplace, &br2), "a delta applies in place");
    Check(body_inplace.count == body_cur.count &&
              memcmp(body_inplace.live, body_cur.live, sizeof body_cur.live) == 0 &&
              memcmp(body_inplace.gen, body_cur.gen, sizeof body_cur.gen) == 0,
          "the in-place application matches the copied one");
    CheckNetColumns(&body_cur, &body_inplace, trench_body_fields, TRENCH_BODY_FIELD_COUNT,
                    TRENCH_BODY_CAPACITY, body_cur.live, "in-place networked columns reconstruct bit-exact");

    /* A truncated stream is refused, and a too-small writer reports overflow. */
    trench_br_init(&br, delta_buf, 1u);
    Check(!trench_body_read_delta(&body_base, &body_target, &br), "a truncated delta is refused");
    uint8_t tiny[1];
    trench_bw_init(&bw, tiny, sizeof tiny);
    Check(!trench_body_write_delta(&body_base, &body_cur, &bw), "a delta that cannot fit fails");
    Check(bw.overflow, "the failed write flags overflow");

    /* An unchanged world costs one bit per occupancy word and reconstructs identically. */
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_base, &bw), "an empty delta writes");
    Check(trench_bw_bytes_written(&bw) == TRENCH_BODY_WORDS / 8u,
          "an unchanged world costs one bit per word");
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "an empty delta reads");
    Check(body_target.count == body_base.count &&
              memcmp(body_target.live, body_base.live, sizeof body_base.live) == 0,
          "an empty delta changes nothing");

    /* Coordinates that differ raw but quantize identically produce no delta and no drift. */
    trench_body_init(&body_base);
    trench_body_init(&body_cur);
    Check(trench_body_spawn(&body_base) != TRENCH_HANDLE_NIL &&
              trench_body_spawn(&body_cur) != TRENCH_HANDLE_NIL,
          "the quantizer scenario spawns one body per side");
    body_base.col_pos_z[0] = 99999999;
    body_cur.col_pos_z[0] = 123456789;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_body_write_delta(&body_base, &body_cur, &bw), "the quantizer delta writes");
    Check(trench_bw_bytes_written(&bw) == TRENCH_BODY_WORDS / 8u,
          "identically quantized coordinates produce no delta");
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    Check(trench_body_read_delta(&body_base, &body_target, &br), "the quantizer delta reads");
    Check(body_target.col_pos_z[0] == 99999999, "the client keeps the baseline value without drift");

    /* Capacity: exactly 1024 slots, then refusal, then reuse of a freed slot. */
    trench_body_init(&body_full);
    uint32_t h;
    uint32_t spawned = 0u;
    while ((h = trench_body_spawn(&body_full)) != TRENCH_HANDLE_NIL)
        spawned++;
    Check(spawned == TRENCH_BODY_CAPACITY, "the body table fills exactly to capacity");
    Check(body_full.count == TRENCH_BODY_CAPACITY, "the count matches the capacity");
    Check(trench_body_spawn(&body_full) == TRENCH_HANDLE_NIL, "a full table refuses to spawn");
    Check(trench_body_destroy(&body_full, trench_handle_pack(1u, 500u)), "a slot frees at capacity");
    h = trench_body_spawn(&body_full);
    Check(h != TRENCH_HANDLE_NIL && trench_handle_slot(h) == 500u && trench_handle_gen(h) == 2u,
          "a freed slot spawns again at capacity with a new generation");

    /* Null guards. */
    Check(trench_body_spawn(NULL) == TRENCH_HANDLE_NIL, "a null table spawns nil");
    Check(!trench_body_destroy(NULL, a), "a null table refuses destroy");
    Check(!trench_body_alive(NULL, a), "a null table has no live handles");
    Check(!trench_body_write_delta(NULL, &body_cur, &bw), "a null baseline refuses the write");
    Check(!trench_body_read_delta(NULL, &body_target, &br), "a null baseline refuses the read");
    trench_body_init(NULL);
}

static TrenchTfSoldierTable sol_base, sol_cur, sol_target;
static void TfSoldierTableChecks(void)
{
    trench_tf_soldier_init(&sol_cur);
    uint32_t s1 = trench_tf_soldier_spawn(&sol_cur);
    uint32_t s2 = trench_tf_soldier_spawn(&sol_cur);
    Check(s1 == trench_handle_pack(1u, 0u) && trench_handle_slot(s2) == 1u,
          "soldiers spawn into fresh slots");
    sol_cur.col_pos_x[0] = 1024;
    sol_cur.col_pos_y[0] = -2048;
    sol_cur.col_yaw[0] = 0.5f;
    sol_cur.col_dead[0] = 1;
    sol_cur.col_walk_phase[0] = 12.5f;
    sol_cur.col_pos_x[1] = 99999999;
    trench_tf_soldier_snap_networked(&sol_cur);
    Check(sol_cur.col_pos_x[1] == 8388607, "soldier coordinates clamp on snap");
    Check(sol_cur.col_walk_phase[0] == 12.5f, "snap leaves the local-only walk phase alone");

    /* Diverge: move s1, change its local-only walk phase, kill s2 and respawn its slot. */
    memcpy(&sol_base, &sol_cur, sizeof sol_base);
    sol_cur.col_pos_x[0] += 512;
    sol_cur.col_walk_phase[0] = 99.0f;
    sol_cur.col_crouched[0] = 1;
    Check(trench_tf_soldier_destroy(&sol_cur, s2), "the soldier scenario destroys s2");
    uint32_t s3 = trench_tf_soldier_spawn(&sol_cur);
    Check(trench_handle_slot(s3) == 1u && trench_handle_gen(s3) == 2u && s3 != s2,
          "the soldier slot is reused at a new generation");
    Check(!trench_tf_soldier_alive(&sol_cur, s2), "the stale soldier handle stays dead");
    sol_cur.col_pos_z[1] = 777;
    sol_cur.col_speed[1] = 2.5f;
    trench_tf_soldier_snap_networked(&sol_cur);

    uint8_t delta_buf[4096];
    TrenchBitWriter bw;
    trench_bw_init(&bw, delta_buf, sizeof delta_buf);
    Check(trench_tf_soldier_write_delta(&sol_base, &sol_cur, &bw), "the soldier delta writes");
    TrenchBitReader br;
    trench_br_init(&br, delta_buf, trench_bw_bytes_written(&bw) * 8u);
    trench_tf_soldier_init(&sol_target);
    Check(trench_tf_soldier_read_delta(&sol_base, &sol_target, &br), "the soldier delta reads");
    Check(!br.overflow, "the soldier delta consumes exactly its bits");
    Check(sol_target.count == sol_cur.count &&
              memcmp(sol_target.live, sol_cur.live, sizeof sol_cur.live) == 0 &&
              memcmp(sol_target.gen, sol_cur.gen, sizeof sol_cur.gen) == 0,
          "soldier occupancy and generations reconstruct exactly");
    Check(trench_tf_soldier_alive(&sol_target, s1) && trench_tf_soldier_alive(&sol_target, s3) &&
              !trench_tf_soldier_alive(&sol_target, s2),
          "soldier handles reconstruct with the right generations");
    Check(sol_target.col_pos_x[0] == 1536 && sol_target.col_crouched[0] == 1 &&
              sol_target.col_dead[0] == 1,
          "the updated soldier state reconstructs");
    Check(sol_target.col_walk_phase[0] == 12.5f, "the local-only walk phase does not travel");
    Check(sol_target.col_pos_z[1] == 777 && sol_target.col_speed[1] == 2.5f,
          "the respawned soldier's networked fields reconstruct");
    Check(sol_target.col_walk_phase[1] == 0.0f, "a respawned slot resets local-only columns");
    CheckNetColumns(&sol_cur, &sol_target, trench_tf_soldier_fields, TRENCH_TF_SOLDIER_FIELD_COUNT,
                    TRENCH_TF_SOLDIER_CAPACITY, sol_cur.live,
                    "every networked soldier column reconstructs bit-exact");

    /* Capacity: exactly 64 soldiers. */
    trench_tf_soldier_init(&sol_cur);
    uint32_t h;
    uint32_t spawned = 0u;
    while ((h = trench_tf_soldier_spawn(&sol_cur)) != TRENCH_HANDLE_NIL)
        spawned++;
    Check(spawned == TRENCH_TF_SOLDIER_CAPACITY, "the soldier table fills exactly to capacity");
    Check(trench_tf_soldier_spawn(&sol_cur) == TRENCH_HANDLE_NIL, "a full soldier table refuses to spawn");
}

static void OtherKindChecks(void)
{
    /* Renderable: defaults and a spawn/destroy roundtrip. */
    TrenchRenderableTable render;
    trench_renderable_init(&render);
    uint32_t rh = trench_renderable_spawn(&render);
    Check(rh != TRENCH_HANDLE_NIL && trench_renderable_alive(&render, rh), "a renderable spawns");
    Check(render.col_tint[0].r == 255 && render.col_tint[0].g == 255 &&
              render.col_tint[0].b == 255 && render.col_tint[0].a == 255,
          "renderable tint defaults to opaque white");
    Check(render.col_visible[0], "renderables default to visible");
    Check(trench_renderable_destroy(&render, rh) && !trench_renderable_alive(&render, rh),
          "a renderable destroys");

    /* Iso actor: q10 elevation clamps on snap. */
    TrenchIsoActorTable actors;
    trench_iso_actor_init(&actors);
    uint32_t ah = trench_iso_actor_spawn(&actors);
    Check(ah != TRENCH_HANDLE_NIL, "an iso actor spawns");
    actors.col_hex_q[0] = -3;
    actors.col_hex_r[0] = 5;
    actors.col_elevation[0] = 99999999;
    trench_iso_actor_snap_networked(&actors);
    Check(actors.col_elevation[0] == 8388607, "iso actor elevation clamps on snap");
    Check(trench_iso_actor_destroy(&actors, ah), "an iso actor destroys");

    /* Trenchfoot kinds: spawn/destroy roundtrips and bool defaults. */
    TrenchTfEnemyTable enemies;
    trench_tf_enemy_init(&enemies);
    uint32_t eh = trench_tf_enemy_spawn(&enemies);
    Check(eh != TRENCH_HANDLE_NIL && trench_tf_enemy_alive(&enemies, eh), "an enemy spawns");
    Check(trench_tf_enemy_destroy(&enemies, eh) && !trench_tf_enemy_alive(&enemies, eh),
          "an enemy destroys");
    TrenchTfShellTable shells;
    trench_tf_shell_init(&shells);
    uint32_t sh = trench_tf_shell_spawn(&shells);
    Check(sh != TRENCH_HANDLE_NIL && !shells.col_active[0], "a shell spawns inactive");
    Check(trench_tf_shell_destroy(&shells, sh), "a shell destroys");
    TrenchTfPropTable props;
    trench_tf_prop_init(&props);
    uint32_t ph = trench_tf_prop_spawn(&props);
    Check(ph != TRENCH_HANDLE_NIL && !props.col_carried[0] && props.col_parent[0] == 0u,
          "a prop spawns uncarried and unparented");
    Check(trench_tf_prop_destroy(&props, ph), "a prop destroys");

    /* Tf game: an i32/f32-only kind deltas without any q10 snapping. */
    TrenchTfGameTable game_base, game_cur, game_target;
    trench_tf_game_init(&game_cur);
    uint32_t gh = trench_tf_game_spawn(&game_cur);
    Check(gh != TRENCH_HANDLE_NIL, "a game state spawns");
    game_cur.col_seed[0] = 12345;
    game_cur.col_phase_t[0] = 1.25f;
    game_cur.col_battery_fuse[0] = 0.5f;
    trench_tf_game_snap_networked(&game_cur);
    memcpy(&game_base, &game_cur, sizeof game_base);
    game_cur.col_phase[0] = 2;
    game_cur.col_battery_fuse[0] = 0.75f;
    uint8_t buf[512];
    TrenchBitWriter bw;
    trench_bw_init(&bw, buf, sizeof buf);
    Check(trench_tf_game_write_delta(&game_base, &game_cur, &bw), "the game delta writes");
    TrenchBitReader br;
    trench_br_init(&br, buf, trench_bw_bytes_written(&bw) * 8u);
    trench_tf_game_init(&game_target);
    Check(trench_tf_game_read_delta(&game_base, &game_target, &br), "the game delta reads");
    Check(game_target.col_phase[0] == 2 && game_target.col_seed[0] == 12345,
          "the game's integer state reconstructs");
    Check(memcmp(&game_target.col_battery_fuse[0], &game_cur.col_battery_fuse[0], sizeof(float)) == 0 &&
              memcmp(&game_target.col_phase_t[0], &game_cur.col_phase_t[0], sizeof(float)) == 0,
          "the game's floats reconstruct bit-exactly");
}

int main(void)
{
    ObjectsChecks();
    FileChecks();
    GridChecks();
    TransformChecks();
    NetClockChecks();
    RigChecks();
    HandleChecks();
    DrawKeyChecks();
    Q10Checks();
    DeltaAlgebraChecks();
    BitstreamChecks();
    ValidatorChecks();
    SchemaMetaChecks();
    BodyTableChecks();
    TfSoldierTableChecks();
    OtherKindChecks();
    if (failures)
    {
        printf("headless sim: %d FAILURES\n", failures);
        return 1;
    }
    printf("headless sim: PASS\n");
    return 0;
}