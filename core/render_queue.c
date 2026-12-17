/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "core/render_queue.h"
#include "core/trench_verified.h"
#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"
#include "external/glad.h"
#include <config.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

TrenchRenderPassTable TrenchRenderPassTableDefault(void)
{
    TrenchRenderPassTable t;
    for (int i = 0; i < TRENCH_PASS_COUNT; i++)
    {
        t.passes[i] = (TrenchRenderPassConfig){
            .enabled = true,
            .resolution_scale = 1.0f,
            .clear_depth = false,
            .depth_test = true,
            .depth_write = true
        };
    }
    t.passes[TRENCH_PASS_SHADOW].clear_depth = true;
    t.passes[TRENCH_PASS_WORLD_TRANS].depth_write = false;
    t.passes[TRENCH_PASS_OVERLAY].clear_depth = true;
    t.passes[TRENCH_PASS_UI].depth_test = false;
    t.passes[TRENCH_PASS_UI].depth_write = false;
    t.passes[TRENCH_PASS_POST].depth_test = false;
    t.passes[TRENCH_PASS_POST].depth_write = false;
    return t;
}

void TrenchRenderPassSetEnabled(TrenchRenderPassTable *t, uint8_t pass, bool enabled)
{
    if (!t || pass >= TRENCH_PASS_COUNT)
        return;
    t->passes[pass].enabled = enabled;
}

void TrenchRenderPassSetScale(TrenchRenderPassTable *t, uint8_t pass, float scale)
{
    if (!t || pass >= TRENCH_PASS_COUNT || !isfinite(scale) || scale <= 0.0f)
        return;
    t->passes[pass].resolution_scale = scale;
}

static void SetNormalizedPlane(TrenchFrustum *f, int i, float a, float b, float c, float d)
{
    float len = sqrtf(a * a + b * b + c * c);
    if (len > 0.0f)
    {
        float inv = 1.0f / len;
        f->px[i] = a * inv;
        f->py[i] = b * inv;
        f->pz[i] = c * inv;
        f->pw[i] = d * inv;
    }
    else
    {
        f->px[i] = 0.0f;
        f->py[i] = 0.0f;
        f->pz[i] = 0.0f;
        f->pw[i] = 0.0f;
    }
}

void TrenchFrustumFromMatrix(TrenchFrustum *f, Matrix m)
{
    if (!f)
        return;
    /* Gribb-Hartmann extraction on raylib column-vector Matrix (rows: m0,m4,m8,m12 etc.) */
    SetNormalizedPlane(f, 0, m.m3 + m.m0, m.m7 + m.m4, m.m11 + m.m8, m.m15 + m.m12);  /* Left */
    SetNormalizedPlane(f, 1, m.m3 - m.m0, m.m7 - m.m4, m.m11 - m.m8, m.m15 - m.m12);  /* Right */
    SetNormalizedPlane(f, 2, m.m3 + m.m1, m.m7 + m.m5, m.m11 + m.m9, m.m15 + m.m13);  /* Bottom */
    SetNormalizedPlane(f, 3, m.m3 - m.m1, m.m7 - m.m5, m.m11 - m.m9, m.m15 - m.m13);  /* Top */
    SetNormalizedPlane(f, 4, m.m3 + m.m2, m.m7 + m.m6, m.m11 + m.m10, m.m15 + m.m14); /* Near */
    SetNormalizedPlane(f, 5, m.m3 - m.m2, m.m7 - m.m6, m.m11 - m.m10, m.m15 - m.m14); /* Far */
    /* Duplicate Near and Far into lanes 6..7 so 2x4-plane SIMD tests can load 8 lanes cleanly. */
    f->px[6] = f->px[4];
    f->py[6] = f->py[4];
    f->pz[6] = f->pz[4];
    f->pw[6] = f->pw[4];
    f->px[7] = f->px[5];
    f->py[7] = f->py[5];
    f->pz[7] = f->pz[5];
    f->pw[7] = f->pw[5];
}

bool TrenchFrustumSphereVisible(const TrenchFrustum *f, Vector3 center, float radius)
{
    if (!f)
        return true;
#if defined(__SSE2__)
    __m128 cx = _mm_set1_ps(center.x);
    __m128 cy = _mm_set1_ps(center.y);
    __m128 cz = _mm_set1_ps(center.z);
    __m128 nr = _mm_set1_ps(-radius);

    __m128 d0 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(&f->px[0]), cx),
                   _mm_mul_ps(_mm_loadu_ps(&f->py[0]), cy)),
        _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(&f->pz[0]), cz),
                   _mm_loadu_ps(&f->pw[0])));
    __m128 d1 = _mm_add_ps(
        _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(&f->px[4]), cx),
                   _mm_mul_ps(_mm_loadu_ps(&f->py[4]), cy)),
        _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(&f->pz[4]), cz),
                   _mm_loadu_ps(&f->pw[4])));

    __m128 fail = _mm_or_ps(_mm_cmplt_ps(d0, nr), _mm_cmplt_ps(d1, nr));
    return _mm_movemask_ps(fail) == 0;
#else
    for (int i = 0; i < 6; i++)
    {
        float dist = (f->px[i] * center.x + f->py[i] * center.y) +
                     (f->pz[i] * center.z + f->pw[i]);
        if (dist < -radius)
            return false;
    }
    return true;
#endif
}

static bool QueueGrow(TrenchRenderQueue *q, size_t min_capacity)
{
    if (min_capacity > (size_t)UINT32_MAX)
        return false;
    size_t cap = q->capacity ? q->capacity : 1024u;
    while (cap < min_capacity)
    {
        if (cap > (size_t)UINT32_MAX / 2u)
        {
            cap = (size_t)UINT32_MAX;
            break;
        }
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(TrenchDrawCmd))
        return false;
    if (cap > SIZE_MAX / sizeof(TrenchSortEntry))
        return false;

    TrenchDrawCmd *cmds = (TrenchDrawCmd *)realloc(q->cmds, cap * sizeof(TrenchDrawCmd));
    if (!cmds)
        return false;
    q->cmds = cmds;

    TrenchDrawCmd *scratch = (TrenchDrawCmd *)realloc(q->scratch, cap * sizeof(TrenchDrawCmd));
    if (!scratch)
        return false;
    q->scratch = scratch;

    TrenchSortEntry *sort_a = (TrenchSortEntry *)realloc(q->sort_a, cap * sizeof(TrenchSortEntry));
    if (!sort_a)
        return false;
    q->sort_a = sort_a;

    TrenchSortEntry *sort_b = (TrenchSortEntry *)realloc(q->sort_b, cap * sizeof(TrenchSortEntry));
    if (!sort_b)
        return false;
    q->sort_b = sort_b;

    q->capacity = cap;
    return true;
}

bool TrenchRenderQueueInit(TrenchRenderQueue *q, size_t initial_capacity)
{
    if (!q)
        return false;
    *q = (TrenchRenderQueue){0};
    q->sorted = false;
    size_t cap = initial_capacity ? initial_capacity : 1024u;
    if (!QueueGrow(q, cap))
    {
        TrenchRenderQueueFree(q);
        return false;
    }
    return true;
}

void TrenchRenderQueueFree(TrenchRenderQueue *q)
{
    if (!q)
        return;
    free(q->cmds);
    free(q->scratch);
    free(q->sort_a);
    free(q->sort_b);
    *q = (TrenchRenderQueue){0};
}

void TrenchRenderQueueClear(TrenchRenderQueue *q)
{
    if (!q)
        return;
    q->count = 0;
    q->sorted = false;
    q->stats = (TrenchRenderQueueStats){0};
}

bool TrenchRenderQueueSubmit(TrenchRenderQueue *q, uint8_t pass, uint8_t layer, const Mesh *mesh,
                             Material material, Matrix transform, Color tint, float camera_depth,
                             float max_depth)
{
    if (!q || !mesh)
        return false;
    if (q->count >= q->capacity && !QueueGrow(q, q->count + 1u))
        return false;

    bool translucent = (tint.a < 255) || (material.maps && material.maps[MATERIAL_MAP_DIFFUSE].color.a < 255);
    float norm_depth = 0.0f;
    if (max_depth > 0.0f && isfinite(camera_depth) && isfinite(max_depth))
        norm_depth = camera_depth / max_depth;
    if (norm_depth < 0.0f)
        norm_depth = 0.0f;
    if (norm_depth > 1.0f)
        norm_depth = 1.0f;
    uint32_t depth20 = (uint32_t)(norm_depth * (float)0xFFFFFu + 0.5f);
    if (depth20 > 0xFFFFFu)
        depth20 = 0xFFFFFu;

    /* Fold the full 32-bit GL object ids before masking: raylib ids grow past the mask width,
       and truncation alone would alias distinct shaders/textures/meshes onto one sort bucket. */
    uint32_t shader_id = material.shader.id;
    uint32_t tex_id = material.maps ? material.maps[MATERIAL_MAP_DIFFUSE].texture.id : 0u;
    uint32_t mesh_id = (mesh && mesh->vboId) ? mesh->vboId[0] : 0u;
    uint64_t sort_key = trench_draw_key_encode((TrenchDrawKeyFields){
        .pass = pass,
        .layer = layer,
        .translucent = translucent,
        .shader = (uint16_t)((shader_id ^ (shader_id >> 12)) & 0x07FFu),
        .texture = (uint16_t)((tex_id ^ (tex_id >> 12)) & 0x0FFFu),
        .mesh = (uint16_t)((mesh_id ^ (mesh_id >> 12)) & 0x0FFFu),
        .depth = depth20
    });

    q->cmds[q->count++] = (TrenchDrawCmd){
        .sort_key = sort_key,
        .mesh = mesh,
        .material = material,
        .transform = transform,
        .tint = tint
    };
    q->sorted = false;
    q->stats.submitted++;
    return true;
}

static const TrenchSortEntry *SortEntriesIndirect(const TrenchDrawCmd *cmds, size_t n,
                                                  TrenchSortEntry *a, TrenchSortEntry *b,
                                                  bool *did_reorder)
{
    if (n <= 32u)
    {
        bool already_sorted = true;
        uint64_t prev_key = 0u;
        for (size_t i = 0u; i < n; i++)
        {
            uint64_t key = cmds[i].sort_key;
            a[i] = (TrenchSortEntry){key, (uint32_t)i, 0u};
            if (i > 0u && key < prev_key)
                already_sorted = false;
            prev_key = key;
        }
        if (already_sorted)
        {
            *did_reorder = false;
            return a;
        }
        for (size_t i = 1u; i < n; i++)
        {
            TrenchSortEntry key_entry = a[i];
            size_t j = i;
            while (j > 0u && a[j - 1u].key > key_entry.key)
            {
                a[j] = a[j - 1u];
                j--;
            }
            a[j] = key_entry;
        }
        *did_reorder = true;
        return a;
    }

    uint32_t hist[8][256];
    memset(hist, 0, sizeof hist);
    bool already_sorted = true;
    uint64_t prev_key = 0u;
    for (size_t i = 0u; i < n; i++)
    {
        uint64_t key = cmds[i].sort_key;
        a[i] = (TrenchSortEntry){key, (uint32_t)i, 0u};
        if (i > 0u && key < prev_key)
            already_sorted = false;
        prev_key = key;
        hist[0][(key >> 0u) & 0xFFu]++;
        hist[1][(key >> 8u) & 0xFFu]++;
        hist[2][(key >> 16u) & 0xFFu]++;
        hist[3][(key >> 24u) & 0xFFu]++;
        hist[4][(key >> 32u) & 0xFFu]++;
        hist[5][(key >> 40u) & 0xFFu]++;
        hist[6][(key >> 48u) & 0xFFu]++;
        hist[7][(key >> 56u) & 0xFFu]++;
    }
    if (already_sorted)
    {
        *did_reorder = false;
        return a;
    }

    uint64_t first = cmds[0].sort_key;
    TrenchSortEntry *src = a;
    TrenchSortEntry *dst = b;
    for (unsigned p = 0u; p < 8u; p++)
    {
        unsigned shift = p * 8u;
        if (hist[p][(first >> shift) & 0xFFu] == (uint32_t)n)
            continue;

        uint32_t offsets[256];
        uint32_t total = 0u;
        for (int c = 0; c < 256; c++)
        {
            offsets[c] = total;
            total += hist[p][c];
        }
        for (size_t i = 0u; i < n; i++)
        {
            uint8_t byte = (uint8_t)((src[i].key >> shift) & 0xFFu);
            dst[offsets[byte]++] = src[i];
        }
        TrenchSortEntry *tmp = src;
        src = dst;
        dst = tmp;
    }

    *did_reorder = true;
    return src;
}

static bool SelectSortBuffers(const TrenchRenderQueue *q, size_t n, TrenchSortEntry *stack_a,
                              TrenchSortEntry *stack_b, TrenchSortEntry **out_a,
                              TrenchSortEntry **out_b, TrenchSortEntry **out_heap)
{
    *out_heap = NULL;
    if (n <= 256u)
    {
        *out_a = stack_a;
        *out_b = stack_b;
        return true;
    }
    if (q->sort_a && q->sort_b && n <= q->capacity)
    {
        *out_a = q->sort_a;
        *out_b = q->sort_b;
        return true;
    }
    if (n > SIZE_MAX / (2u * sizeof(TrenchSortEntry)))
        return false;
    TrenchSortEntry *heap_ab = (TrenchSortEntry *)malloc(n * 2u * sizeof(TrenchSortEntry));
    if (!heap_ab)
        return false;
    *out_a = heap_ab;
    *out_b = heap_ab + n;
    *out_heap = heap_ab;
    return true;
}

void TrenchRenderQueueSort(TrenchRenderQueue *q)
{
    if (!q || !q->cmds)
        return;
    if (q->count <= 1u)
    {
        q->sorted = true;
        return;
    }
    if (q->sorted)
        return;

    size_t n = q->count;
    if (n > (size_t)UINT32_MAX)
        return;

    TrenchSortEntry stack_a[256];
    TrenchSortEntry stack_b[256];
    TrenchSortEntry *a = NULL;
    TrenchSortEntry *b = NULL;
    TrenchSortEntry *heap_ab = NULL;
    if (!SelectSortBuffers(q, n, stack_a, stack_b, &a, &b, &heap_ab))
        return;

    bool did_reorder = false;
    const TrenchSortEntry *sorted = SortEntriesIndirect(q->cmds, n, a, b, &did_reorder);
    if (did_reorder)
    {
        TrenchDrawCmd *scratch = (q->scratch && n <= q->capacity) ? q->scratch : NULL;
        TrenchDrawCmd *heap_scratch = NULL;
        if (!scratch)
        {
            if (n > SIZE_MAX / sizeof(TrenchDrawCmd))
            {
                free(heap_ab);
                return;
            }
            heap_scratch = (TrenchDrawCmd *)malloc(n * sizeof(TrenchDrawCmd));
            if (!heap_scratch)
            {
                free(heap_ab);
                return;
            }
            scratch = heap_scratch;
        }
        for (size_t i = 0u; i < n; i++)
            scratch[i] = q->cmds[sorted[i].idx];
        memcpy(q->cmds, scratch, n * sizeof(TrenchDrawCmd));
        free(heap_scratch);
    }
    free(heap_ab);
    q->sorted = true;
}

void TrenchRenderQueueFlush(TrenchRenderQueue *q, const TrenchRenderPassTable *passes)
{
    if (!q)
        return;
    q->stats.drawn = 0;
    q->stats.shader_switches = 0;
    q->stats.texture_switches = 0;
    q->stats.state_changes = 0;

    if (q->count == 0u || !q->cmds)
        return;

    TrenchSortEntry stack_a[256];
    TrenchSortEntry stack_b[256];
    TrenchSortEntry *heap_ab = NULL;
    const TrenchSortEntry *sorted = NULL;

    if (!q->sorted && q->count > 1u && q->count <= (size_t)UINT32_MAX)
    {
        TrenchSortEntry *a = NULL;
        TrenchSortEntry *b = NULL;
        if (SelectSortBuffers(q, q->count, stack_a, stack_b, &a, &b, &heap_ab))
        {
            bool did_reorder = false;
            sorted = SortEntriesIndirect(q->cmds, q->count, a, b, &did_reorder);
        }
    }

    rlDrawRenderBatchActive();

    /* The flush borrows GL state; snapshot it so the caller's depth/blend setup survives. */
    GLboolean prev_depth_test = GL_FALSE;
    GLboolean prev_depth_write = GL_FALSE;
    GLboolean prev_blend = GL_FALSE;
    glGetBooleanv(GL_DEPTH_TEST, &prev_depth_test);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_write);
    glGetBooleanv(GL_BLEND, &prev_blend);

    int last_pass = -1;
    int last_translucent = -1;
    unsigned int last_shader_id = 0u;
    unsigned int last_tex_id = 0u;

    for (size_t i = 0u; i < q->count; i++)
    {
        const TrenchDrawCmd *cmd = sorted ? &q->cmds[sorted[i].idx] : &q->cmds[i];
        if (!cmd->mesh)
            continue;

        TrenchDrawKeyFields key = trench_draw_key_decode(cmd->sort_key);
        if (passes && key.pass < TRENCH_PASS_COUNT && !passes->passes[key.pass].enabled)
            continue;

        unsigned int cur_shader_id = cmd->material.shader.id;
        unsigned int cur_tex_id = cmd->material.maps ? cmd->material.maps[MATERIAL_MAP_DIFFUSE].texture.id : 0u;

        if (cur_shader_id != last_shader_id)
        {
            q->stats.shader_switches++;
            last_shader_id = cur_shader_id;
        }
        if (cur_tex_id != last_tex_id)
        {
            q->stats.texture_switches++;
            last_tex_id = cur_tex_id;
        }

        if ((int)key.pass != last_pass || (int)key.translucent != last_translucent)
        {
            q->stats.state_changes++;
            if ((int)key.pass != last_pass && passes && key.pass < TRENCH_PASS_COUNT)
            {
                if (passes->passes[key.pass].clear_depth)
                    glClear(GL_DEPTH_BUFFER_BIT);
                if (passes->passes[key.pass].depth_test)
                    glEnable(GL_DEPTH_TEST);
                else
                    glDisable(GL_DEPTH_TEST);
            }

            bool want_depth_write = (!key.translucent) &&
                (!passes || key.pass >= TRENCH_PASS_COUNT || passes->passes[key.pass].depth_write);
            glDepthMask(want_depth_write ? GL_TRUE : GL_FALSE);

            if ((int)key.translucent != last_translucent)
            {
                if (key.translucent)
                {
                    glEnable(GL_BLEND);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                }
                else
                {
                    glDisable(GL_BLEND);
                }
            }

            last_pass = (int)key.pass;
            last_translucent = (int)key.translucent;
        }

        Material mat = cmd->material;
        MaterialMap maps[MAX_MATERIAL_MAPS];
        if (mat.maps &&
            (cmd->tint.r != 255 || cmd->tint.g != 255 || cmd->tint.b != 255 || cmd->tint.a != 255))
        {
            memcpy(maps, mat.maps, sizeof(maps));
            mat.maps = maps;
            Color c = maps[MATERIAL_MAP_DIFFUSE].color;
            Color t = cmd->tint;
            maps[MATERIAL_MAP_DIFFUSE].color = (Color){
                (unsigned char)(c.r * t.r / 255),
                (unsigned char)(c.g * t.g / 255),
                (unsigned char)(c.b * t.b / 255),
                (unsigned char)(c.a * t.a / 255)
            };
        }

        DrawMesh(*cmd->mesh, mat, cmd->transform);
        q->stats.drawn++;
    }

    free(heap_ab);

    if (prev_depth_test)
        glEnable(GL_DEPTH_TEST);
    else
        glDisable(GL_DEPTH_TEST);
    glDepthMask(prev_depth_write);
    if (prev_blend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);
    /* Leave raylib's own blend bookkeeping consistent with the restored GL state. */
    rlSetBlendMode(RL_BLEND_ALPHA);
}
