/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_RENDER_QUEUE_H
#define CORE_RENDER_QUEUE_H

#include "core/trench_verified.h"
#include "raylib.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum TrenchRenderPassId
{
    TRENCH_PASS_SHADOW = 0,
    TRENCH_PASS_WORLD_OPAQUE = 1,
    TRENCH_PASS_WORLD_TRANS = 2,
    TRENCH_PASS_ISO_25D = 3,
    TRENCH_PASS_VIEWMODEL = 4,
    TRENCH_PASS_UI = 5,
    TRENCH_PASS_POST = 6,
    TRENCH_PASS_COUNT = 16
} TrenchRenderPassId;

typedef struct TrenchRenderPassConfig
{
    bool enabled;
    float resolution_scale;
    bool clear_depth;
    bool depth_test;
    bool depth_write;
} TrenchRenderPassConfig;

typedef struct TrenchRenderPassTable
{
    TrenchRenderPassConfig passes[TRENCH_PASS_COUNT];
} TrenchRenderPassTable;

TrenchRenderPassTable TrenchRenderPassTableDefault(void);
void TrenchRenderPassSetEnabled(TrenchRenderPassTable *t, uint8_t pass, bool enabled);
void TrenchRenderPassSetScale(TrenchRenderPassTable *t, uint8_t pass, float scale);

typedef struct TrenchFrustum
{
    TRENCH_ALIGN16 float px[8], py[8], pz[8], pw[8];
} TrenchFrustum;

void TrenchFrustumFromMatrix(TrenchFrustum *f, Matrix viewProj);
bool TrenchFrustumSphereVisible(const TrenchFrustum *f, Vector3 center, float radius);

typedef struct TrenchDrawCmd
{
    uint64_t sort_key;
    const Mesh *mesh;
    Material material;
    Matrix transform;
    Color tint;
} TrenchDrawCmd;

typedef struct TrenchRenderQueueStats
{
    uint32_t submitted;
    uint32_t culled;
    uint32_t drawn;
    uint32_t shader_switches;
    uint32_t texture_switches;
    uint32_t state_changes;
} TrenchRenderQueueStats;

typedef struct TrenchSortEntry
{
    uint64_t key;
    uint32_t idx;
    uint32_t pad;
} TrenchSortEntry;

typedef struct TrenchRenderQueue
{
    TrenchDrawCmd *cmds;
    TrenchDrawCmd *scratch;
    TrenchSortEntry *sort_a;
    TrenchSortEntry *sort_b;
    size_t count;
    size_t capacity;
    bool sorted;
    TrenchRenderQueueStats stats;
} TrenchRenderQueue;

bool TrenchRenderQueueInit(TrenchRenderQueue *q, size_t initial_capacity);
void TrenchRenderQueueFree(TrenchRenderQueue *q);
void TrenchRenderQueueClear(TrenchRenderQueue *q);
bool TrenchRenderQueueSubmit(TrenchRenderQueue *q, uint8_t pass, uint8_t layer, const Mesh *mesh,
                             Material material, Matrix transform, Color tint, float camera_depth,
                             float max_depth);
void TrenchRenderQueueSort(TrenchRenderQueue *q);
void TrenchRenderQueueFlush(TrenchRenderQueue *q, const TrenchRenderPassTable *passes);

#endif
