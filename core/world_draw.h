/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_WORLD_DRAW_H
#define CORE_WORLD_DRAW_H
#include "core/render_queue.h"
#include "raylib.h"
typedef struct WorldSurf
{
    const Model *model;
    Matrix transform;
    Color tint;
} WorldSurf;
/* transform is the complete model-to-world transform; models/materials are not mutated. */
void DrawWorldSurfaces(const WorldSurf *surfaces, int count, const Shader *override);
void DrawWorldSurfacesCulled(const WorldSurf *surfaces, int count, const Shader *override,
                             const TrenchFrustum *frustum);
/* Drop every cached local bounding sphere; call after unloading or rebuilding mesh vertex data. */
void WorldDrawInvalidateMeshCache(void);
/* Free internal render queue and map caches held across frames; safe to call at any time. */
void WorldDrawShutdown(void);

struct TrenchWorld;

/* Asset table indexed by 1-based IDs stored in TrenchRenderableTable
   (mesh_id: 1..modelCount selects models[mesh_id - 1];
    texture_id: 0 = model's own material diffuse texture, 1..textureCount overrides diffuse texture with textures[texture_id - 1];
    shader_id: 0 = model's own material shader (or override if non-NULL), 1..shaderCount selects shaders[shader_id - 1]). */
typedef struct TrenchAssetSet
{
    const Model *models;
    uint32_t modelCount;
    const Texture2D *textures;
    uint32_t textureCount;
    const Shader *shaders;
    uint32_t shaderCount;
} TrenchAssetSet;

/* Renders all live, visible rows in world->renderables whose attached body is alive,
   interpolating Q10 coordinates along the parent chain (<= TRENCH_MAX_HIERARCHY_DEPTH) between
   col_prev_{x,y,z} and col_pos_{x,y,z} by clamped alpha in [0, 1], applying 3D scale from
   col_scale and quaternion rotation from col_rot and composing model->transform, frustum-culling
   via cached local bounding spheres when frustum != NULL, sorting via the 64-bit radix
   TrenchRenderQueue, and flushing under GL 2.1. */
void DrawTrenchWorld(const struct TrenchWorld *world, const TrenchAssetSet *assets,
                     float alpha, const TrenchFrustum *frustum, const Shader *override);
#endif
