/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "core/render_queue.h"
#include "core/trench_verified.h"
#include "raylib.h"
#include "raymath.h"
#include "rlgl.h"
#include <GL/gl.h>
#include <config.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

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
    t.passes[TRENCH_PASS_VIEWMODEL].clear_depth = true;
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

static Vector4 NormalizePlane(float a, float b, float c, float d)
{
    float len = sqrtf(a * a + b * b + c * c);
    if (len > 0.0f)
    {
        float inv = 1.0f / len;
        return (Vector4){a * inv, b * inv, c * inv, d * inv};
    }
    return (Vector4){0.0f, 0.0f, 0.0f, 0.0f};
}

void TrenchFrustumFromMatrix(TrenchFrustum *f, Matrix m)
{
    if (!f)
        return;
    /* Gribb-Hartmann extraction on raylib column-vector Matrix (rows: m0,m4,m8,m12 etc.) */
    f->planes[0] = NormalizePlane(m.m3 + m.m0, m.m7 + m.m4, m.m11 + m.m8, m.m15 + m.m12);  /* Left */
    f->planes[1] = NormalizePlane(m.m3 - m.m0, m.m7 - m.m4, m.m11 - m.m8, m.m15 - m.m12);  /* Right */
    f->planes[2] = NormalizePlane(m.m3 + m.m1, m.m7 + m.m5, m.m11 + m.m9, m.m15 + m.m13);  /* Bottom */
    f->planes[3] = NormalizePlane(m.m3 - m.m1, m.m7 - m.m5, m.m11 - m.m9, m.m15 - m.m13);  /* Top */
    f->planes[4] = NormalizePlane(m.m3 + m.m2, m.m7 + m.m6, m.m11 + m.m10, m.m15 + m.m14); /* Near */
    f->planes[5] = NormalizePlane(m.m3 - m.m2, m.m7 - m.m6, m.m11 - m.m10, m.m15 - m.m14); /* Far */
}

bool TrenchFrustumSphereVisible(const TrenchFrustum *f, Vector3 center, float radius)
{
    if (!f)
        return true;
    for (int i = 0; i < 6; i++)
    {
        Vector4 p = f->planes[i];
        float dist = p.x * center.x + p.y * center.y + p.z * center.z + p.w;
        if (dist < -radius)
            return false;
    }
    return true;
}

static bool QueueGrow(TrenchRenderQueue *q, size_t min_capacity)
{
    size_t cap = q->capacity ? q->capacity : 1024u;
    while (cap < min_capacity)
    {
        if (cap > SIZE_MAX / 2u)
            return false;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / sizeof(TrenchDrawCmd))
        return false;
    TrenchDrawCmd *cmds = (TrenchDrawCmd *)realloc(q->cmds, cap * sizeof(TrenchDrawCmd));
    if (!cmds)
        return false;
    q->cmds = cmds;
    TrenchDrawCmd *scratch = (TrenchDrawCmd *)realloc(q->scratch, cap * sizeof(TrenchDrawCmd));
    if (!scratch)
        return false;
    q->scratch = scratch;
    q->capacity = cap;
    return true;
}

bool TrenchRenderQueueInit(TrenchRenderQueue *q, size_t initial_capacity)
{
    if (!q)
        return false;
    *q = (TrenchRenderQueue){0};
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
    *q = (TrenchRenderQueue){0};
}

void TrenchRenderQueueClear(TrenchRenderQueue *q)
{
    if (!q)
        return;
    q->count = 0;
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
    q->stats.submitted++;
    return true;
}

void TrenchRenderQueueSort(TrenchRenderQueue *q)
{
    if (!q || q->count <= 1u || !q->cmds || !q->scratch)
        return;

    size_t n = q->count;
    TrenchDrawCmd *src = q->cmds;
    TrenchDrawCmd *dst = q->scratch;

    for (unsigned pass = 0u; pass < 8u; pass++)
    {
        unsigned shift = pass * 8u;
        size_t counts[256] = {0};
        uint8_t first_b = (uint8_t)((src[0].sort_key >> shift) & 0xFFu);
        bool all_same = true;

        for (size_t i = 0; i < n; i++)
        {
            uint8_t b = (uint8_t)((src[i].sort_key >> shift) & 0xFFu);
            counts[b]++;
            if (b != first_b)
                all_same = false;
        }
        if (all_same)
            continue;

        size_t offsets[256];
        size_t total = 0;
        for (int b = 0; b < 256; b++)
        {
            offsets[b] = total;
            total += counts[b];
        }

        for (size_t i = 0; i < n; i++)
        {
            uint8_t b = (uint8_t)((src[i].sort_key >> shift) & 0xFFu);
            dst[offsets[b]++] = src[i];
        }

        TrenchDrawCmd *tmp = src;
        src = dst;
        dst = tmp;
    }

    if (src != q->cmds)
        memcpy(q->cmds, src, n * sizeof(TrenchDrawCmd));
}

void TrenchRenderQueueFlush(TrenchRenderQueue *q, const TrenchRenderPassTable *passes)
{
    if (!q)
        return;
    q->stats.drawn = 0;
    q->stats.shader_switches = 0;
    q->stats.texture_switches = 0;
    q->stats.state_changes = 0;

    if (q->count == 0u)
        return;

    TrenchRenderQueueSort(q);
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

    for (size_t i = 0; i < q->count; i++)
    {
        const TrenchDrawCmd *cmd = &q->cmds[i];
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

            if (key.translucent)
            {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            }

            last_pass = (int)key.pass;
            last_translucent = (int)key.translucent;
        }

        Material mat = cmd->material;
        MaterialMap maps[MAX_MATERIAL_MAPS];
        if (mat.maps)
        {
            for (int a = 0; a < MAX_MATERIAL_MAPS; a++)
                maps[a] = mat.maps[a];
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
