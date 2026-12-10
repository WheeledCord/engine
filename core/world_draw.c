/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "world_draw.h"
#include "core/mealy_tick.h"
#include "raymath.h"
#include "rlgl.h"
#include <config.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum
{
    WORLD_DRAW_STACK_CAP = 256,
    SPHERE_CACHE_SLOTS = 256
};

typedef struct CachedLocalSphere
{
    unsigned int vbo0;
    int vertexCount;
    uintptr_t verticesPtr;
    uint32_t coordHash;
    Vector3 center;
    float radius;
    bool valid;
} CachedLocalSphere;

static CachedLocalSphere s_sphereCache[SPHERE_CACHE_SLOTS];

/* FNV-1a over the first and last vertex positions: an in-place edit of the vertex buffer keeps
   the pointer/count/vbo identity but changes the bounds, so the coords must be part of the key. */
static uint32_t MeshCoordHash(const float *v, int vertexCount)
{
    uint32_t h = 2166136261u;
    const int bases[2] = {0, (vertexCount - 1) * 3};
    for (int k = 0; k < 2; k++)
        for (int c = 0; c < 3; c++)
        {
            float f = v[bases[k] + c];
            uint32_t bits;
            memcpy(&bits, &f, sizeof bits);
            h ^= bits;
            h *= 16777619u;
        }
    return h;
}

static bool MeshLocalSphere(const Mesh *mesh, Vector3 *center_out, float *radius_out)
{
    if (!mesh || !mesh->vertices || mesh->vertexCount <= 0)
        return false;

    unsigned int vbo0 = (mesh->vboId != NULL) ? mesh->vboId[0] : 0u;
    uintptr_t vptr = (uintptr_t)mesh->vertices;
    uint32_t coordHash = MeshCoordHash(mesh->vertices, mesh->vertexCount);
    uint32_t h = (uint32_t)(vbo0 * 2654435761u) ^ (uint32_t)mesh->vertexCount ^
                 (uint32_t)((vptr >> 4) * 2246822519u) ^ coordHash;
    CachedLocalSphere *slot = &s_sphereCache[h & (SPHERE_CACHE_SLOTS - 1u)];
    if (slot->valid && vbo0 != 0u && slot->vbo0 == vbo0 &&
        slot->vertexCount == mesh->vertexCount && slot->verticesPtr == vptr &&
        slot->coordHash == coordHash)
    {
        *center_out = slot->center;
        *radius_out = slot->radius;
        return true;
    }

    const float *v = mesh->vertices;
    float minx = v[0], miny = v[1], minz = v[2];
    float maxx = minx, maxy = miny, maxz = minz;
    for (int i = 1; i < mesh->vertexCount; i++)
    {
        float x = v[i * 3 + 0];
        float y = v[i * 3 + 1];
        float z = v[i * 3 + 2];
        if (x < minx) minx = x;
        if (y < miny) miny = y;
        if (z < minz) minz = z;
        if (x > maxx) maxx = x;
        if (y > maxy) maxy = y;
        if (z > maxz) maxz = z;
    }

    Vector3 local_center = {
        0.5f * (minx + maxx),
        0.5f * (miny + maxy),
        0.5f * (minz + maxz)
    };
    float dx = maxx - minx;
    float dy = maxy - miny;
    float dz = maxz - minz;
    float local_radius = 0.5f * sqrtf(dx * dx + dy * dy + dz * dz);
    if (!isfinite(local_center.x) || !isfinite(local_center.y) || !isfinite(local_center.z) ||
        !isfinite(local_radius))
        return false;

    if (vbo0 != 0u)
    {
        slot->vbo0 = vbo0;
        slot->vertexCount = mesh->vertexCount;
        slot->verticesPtr = vptr;
        slot->coordHash = coordHash;
        slot->center = local_center;
        slot->radius = local_radius;
        slot->valid = true;
    }
    *center_out = local_center;
    *radius_out = local_radius;
    return true;
}

static bool MeshWorldSphere(const Mesh *mesh, Matrix transform, Vector3 *center_out, float *radius_out)
{
    Vector3 local_center;
    float local_radius = 0.0f;
    if (!MeshLocalSphere(mesh, &local_center, &local_radius))
        return false;

    float sx2 = transform.m0 * transform.m0 + transform.m1 * transform.m1 + transform.m2 * transform.m2;
    float sy2 = transform.m4 * transform.m4 + transform.m5 * transform.m5 + transform.m6 * transform.m6;
    float sz2 = transform.m8 * transform.m8 + transform.m9 * transform.m9 + transform.m10 * transform.m10;
    float max_s2 = sx2 > sy2 ? sx2 : sy2;
    if (sz2 > max_s2)
        max_s2 = sz2;
    float max_scale = sqrtf(max_s2);

    *center_out = Vector3Transform(local_center, transform);
    *radius_out = local_radius * max_scale;
    return isfinite(center_out->x) && isfinite(center_out->y) && isfinite(center_out->z) &&
           isfinite(*radius_out);
}

void DrawWorldSurfacesCulled(const WorldSurf *s, int count, const Shader *override,
                             const TrenchFrustum *frustum)
{
    if (!s || count <= 0)
        return;

    size_t total_meshes = 0;
    for (int i = 0; i < count; i++)
    {
        const Model *m = s[i].model;
        if (m && m->meshes && m->meshCount > 0 && m->materials && m->meshMaterial)
            total_meshes += (size_t)m->meshCount;
    }
    if (total_meshes == 0)
        return;

    TrenchDrawCmd stack_cmds[WORLD_DRAW_STACK_CAP];
    TrenchRenderQueue q = {0};
    bool using_heap = false;

    if (total_meshes <= WORLD_DRAW_STACK_CAP)
    {
        q.cmds = stack_cmds;
        q.capacity = WORLD_DRAW_STACK_CAP;
    }
    else
    {
        if (!TrenchRenderQueueInit(&q, total_meshes))
            return;
        using_heap = true;
    }

    Matrix view = rlGetMatrixModelview();
    float max_depth = (float)rlGetCullDistanceFar();
    if (!isfinite(max_depth) || max_depth <= 0.0f)
        max_depth = 1000.0f;

    for (int i = 0; i < count; i++)
    {
        const Model *m = s[i].model;
        if (!m || !m->meshes || m->meshCount <= 0 || !m->materials || !m->meshMaterial)
            continue;
        for (int j = 0; j < m->meshCount; j++)
        {
            int k = m->meshMaterial[j];
            if (k < 0 || k >= m->materialCount)
                continue;

            const Mesh *mesh = &m->meshes[j];
            Vector3 ref_point = {s[i].transform.m12, s[i].transform.m13, s[i].transform.m14};

            if (frustum && mesh->boneCount == 0)
            {
                Vector3 center;
                float radius = 0.0f;
                if (MeshWorldSphere(mesh, s[i].transform, &center, &radius))
                {
                    if (!TrenchFrustumSphereVisible(frustum, center, radius))
                    {
                        q.stats.culled++;
                        continue;
                    }
                    ref_point = center;
                }
            }

            Material material = m->materials[k];
            if (override)
                material.shader = *override;

            bool translucent = (s[i].tint.a < 255) ||
                               (material.maps && material.maps[MATERIAL_MAP_DIFFUSE].color.a < 255);
            uint8_t pass = translucent ? TRENCH_PASS_WORLD_TRANS : TRENCH_PASS_WORLD_OPAQUE;

            float cam_depth = -(view.m2 * ref_point.x + view.m6 * ref_point.y +
                                view.m10 * ref_point.z + view.m14);
            if (!(cam_depth > 0.0f))
                cam_depth = 0.0f;

            TrenchRenderQueueSubmit(&q, pass, 0, mesh, material, s[i].transform, s[i].tint,
                                    cam_depth, max_depth);
        }
    }

    TrenchRenderQueueFlush(&q, NULL);

    if (using_heap)
        TrenchRenderQueueFree(&q);
}

void DrawWorldSurfaces(const WorldSurf *s, int count, const Shader *override)
{
    DrawWorldSurfacesCulled(s, count, override, NULL);
}

void WorldDrawInvalidateMeshCache(void)
{
    memset(s_sphereCache, 0, sizeof s_sphereCache);
}

/* ---- TrenchWorld bridge ------------------------------------------------------------------------
   The queue and the texture-override map store are reused across frames: they grow once to the
   high-water mark and stay, so a steady scene submits, sorts and flushes with zero heap churn. */
static TrenchRenderQueue s_worldQueue;
static MaterialMap *s_worldMaps; /* MAX_MATERIAL_MAPS per command slot, indexed by submission order */
static size_t s_worldMapCap;     /* capacity of s_worldMaps in command slots */

void WorldDrawShutdown(void)
{
    TrenchRenderQueueFree(&s_worldQueue);
    free(s_worldMaps);
    s_worldMaps = NULL;
    s_worldMapCap = 0u;
    WorldDrawInvalidateMeshCache();
}

static bool WorldMapStoreReserve(size_t slots)
{
    if (slots <= s_worldMapCap)
        return true;
    size_t cap = s_worldMapCap ? s_worldMapCap : 256u;
    while (cap < slots)
    {
        if (cap > SIZE_MAX / 2u)
            return false;
        cap *= 2u;
    }
    if (cap > SIZE_MAX / (sizeof(MaterialMap) * MAX_MATERIAL_MAPS))
        return false;
    MaterialMap *maps = (MaterialMap *)realloc(s_worldMaps, cap * sizeof(MaterialMap) * MAX_MATERIAL_MAPS);
    if (!maps)
        return false;
    s_worldMaps = maps;
    s_worldMapCap = cap;
    return true;
}

void DrawTrenchWorld(const struct TrenchWorld *world, const TrenchAssetSet *assets,
                     float alpha, const TrenchFrustum *frustum, const Shader *override)
{
    if (!world || !assets || !assets->models || assets->modelCount == 0u)
        return;

    /* Clamp into [0, 1]; the !(a > 0) form also folds NaN to the start of the step. */
    float a = alpha;
    if (!(a > 0.0f))
        a = 0.0f;
    else if (a > 1.0f)
        a = 1.0f;

    const TrenchBodyTable *bodies = &world->bodies;
    const TrenchRenderableTable *rend = &world->renderables;
    TrenchRenderQueue *q = &s_worldQueue;
    TrenchRenderQueueClear(q);

    Matrix view = rlGetMatrixModelview();
    float max_depth = (float)rlGetCullDistanceFar();
    if (!isfinite(max_depth) || max_depth <= 0.0f)
        max_depth = 1000.0f;

    uint32_t count = rend->high_water;
    if (count > TRENCH_RENDERABLE_CAPACITY)
        count = TRENCH_RENDERABLE_CAPACITY;

    /* Reserve the full texture-override map store up front so realloc never moves s_worldMaps
       while earlier queued commands still hold pointers into it. */
    size_t tex_map_need = 0u;
    if (assets->textures && assets->textureCount > 0u)
    {
        for (uint32_t slot = 0u; slot < count; slot++)
        {
            if (((rend->live[slot >> 6] >> (slot & 63u)) & UINT64_C(1)) == UINT64_C(0))
                continue;
            if (!rend->col_visible[slot] || !trench_body_alive(bodies, rend->col_body[slot]))
                continue;
            uint32_t mesh_id = rend->col_mesh_id[slot];
            uint32_t tex_id = rend->col_texture_id[slot];
            if (mesh_id == 0u || mesh_id > assets->modelCount ||
                tex_id == 0u || tex_id > assets->textureCount)
                continue;
            const Model *m = &assets->models[mesh_id - 1u];
            if (m->meshes && m->meshCount > 0 && m->materials && m->meshMaterial)
                tex_map_need += (size_t)m->meshCount;
        }
    }
    bool have_map_store = (tex_map_need == 0u) ? true : WorldMapStoreReserve(tex_map_need);
    size_t tex_map_used = 0u;

    for (uint32_t slot = 0u; slot < count; slot++)
    {
        if (((rend->live[slot >> 6] >> (slot & 63u)) & UINT64_C(1)) == UINT64_C(0))
            continue;
        if (!rend->col_visible[slot])
            continue;
        uint32_t body = rend->col_body[slot];
        if (!trench_body_alive(bodies, body))
            continue;
        uint32_t mesh_id = rend->col_mesh_id[slot];
        if (mesh_id == 0u || mesh_id > assets->modelCount)
            continue;
        const Model *m = &assets->models[mesh_id - 1u];
        if (!m->meshes || m->meshCount <= 0 || !m->materials || !m->meshMaterial)
            continue;

        uint32_t bslot = trench_handle_slot(body);
        /* Interpolate local Q10 step along the parent chain (<= TRENCH_MAX_HIERARCHY_DEPTH)
           so children of moving parents glide smoothly without a 1-tick step jitter. */
        float qx = 0.0f, qy = 0.0f, qz = 0.0f;
        uint32_t cur_slot = bslot;
        for (uint32_t depth = 0u; depth <= TRENCH_MAX_HIERARCHY_DEPTH; ++depth)
        {
            float px = (float)bodies->col_prev_x[cur_slot];
            float py = (float)bodies->col_prev_y[cur_slot];
            float pz = (float)bodies->col_prev_z[cur_slot];
            float cx = (float)bodies->col_pos_x[cur_slot];
            float cy = (float)bodies->col_pos_y[cur_slot];
            float cz = (float)bodies->col_pos_z[cur_slot];
            qx += px + (cx - px) * a;
            qy += py + (cy - py) * a;
            qz += pz + (cz - pz) * a;
            uint32_t p = bodies->col_parent[cur_slot];
            if (p == TRENCH_HANDLE_NIL || !trench_body_alive(bodies, p))
                break;
            uint32_t pslot = trench_handle_slot(p);
            if (pslot == cur_slot || pslot == bslot)
                break;
            cur_slot = pslot;
        }
        float wx = qx * (1.0f / 1024.0f);
        float wy = qy * (1.0f / 1024.0f);
        float wz = qz * (1.0f / 1024.0f);

        TrenchQuat rq = bodies->col_rot[bslot];
        TrenchVec3 rs = bodies->col_scale[bslot];
        float len2 = rq.x * rq.x + rq.y * rq.y + rq.z * rq.z + rq.w * rq.w;
        Quaternion rot;
        if (isfinite(len2) && len2 > 1e-12f)
        {
            float inv_len = 1.0f / sqrtf(len2);
            rot = (Quaternion){rq.x * inv_len, rq.y * inv_len, rq.z * inv_len, rq.w * inv_len};
        }
        else
        {
            rot = QuaternionIdentity();
        }
        float sx = isfinite(rs.x) ? rs.x : 1.0f;
        float sy = isfinite(rs.y) ? rs.y : 1.0f;
        float sz = isfinite(rs.z) ? rs.z : 1.0f;

        /* raylib matrices act on row vectors: compose m->transform * scale * rotate * translate,
           matching DrawModelEx and DrawWorldSurfaces. */
        Matrix scaleMat = MatrixScale(sx, sy, sz);
        Matrix rotMat = QuaternionToMatrix(rot);
        Matrix sr = MatrixMultiply(scaleMat, rotMat);
        Matrix bodyTransform = MatrixMultiply(sr, MatrixTranslate(wx, wy, wz));
        Matrix transform = MatrixMultiply(m->transform, bodyTransform);

        TrenchColor tc = rend->col_tint[slot];
        Color tint = {tc.r, tc.g, tc.b, tc.a};
        uint32_t tex_id = rend->col_texture_id[slot];
        uint32_t shader_id = rend->col_shader_id[slot];

        for (int j = 0; j < m->meshCount; j++)
        {
            int k = m->meshMaterial[j];
            if (k < 0 || k >= m->materialCount)
                continue;

            const Mesh *mesh = &m->meshes[j];
            Vector3 ref_point = {transform.m12, transform.m13, transform.m14};

            if (frustum && mesh->boneCount == 0)
            {
                Vector3 center;
                float radius = 0.0f;
                if (MeshWorldSphere(mesh, transform, &center, &radius))
                {
                    if (!TrenchFrustumSphereVisible(frustum, center, radius))
                    {
                        q->stats.culled++;
                        continue;
                    }
                    ref_point = center;
                }
            }

            Material material = m->materials[k];
            if (override)
                material.shader = *override;
            else if (shader_id >= 1u && shader_id <= assets->shaderCount && assets->shaders)
                material.shader = assets->shaders[shader_id - 1u];

            if (tex_id >= 1u && tex_id <= assets->textureCount && assets->textures &&
                have_map_store && tex_map_used < s_worldMapCap)
            {
                /* The queue copies Material by value but keeps maps by pointer, so an overridden
                   map set must live until the flush: it goes in the pre-reserved store so realloc
                   never invalidates earlier queued commands before TrenchRenderQueueFlush runs. */
                MaterialMap *maps = &s_worldMaps[tex_map_used * MAX_MATERIAL_MAPS];
                tex_map_used++;
                if (material.maps)
                    memcpy(maps, material.maps, sizeof(MaterialMap) * MAX_MATERIAL_MAPS);
                else
                {
                    memset(maps, 0, sizeof(MaterialMap) * MAX_MATERIAL_MAPS);
                    maps[MATERIAL_MAP_DIFFUSE].color = (Color){255, 255, 255, 255};
                }
                maps[MATERIAL_MAP_DIFFUSE].texture = assets->textures[tex_id - 1u];
                material.maps = maps;
            }

            bool translucent = (tint.a < 255) ||
                               (material.maps && material.maps[MATERIAL_MAP_DIFFUSE].color.a < 255);
            uint8_t pass = translucent ? TRENCH_PASS_WORLD_TRANS : TRENCH_PASS_WORLD_OPAQUE;

            float cam_depth = -(view.m2 * ref_point.x + view.m6 * ref_point.y +
                                view.m10 * ref_point.z + view.m14);
            if (!(cam_depth > 0.0f))
                cam_depth = 0.0f;

            TrenchRenderQueueSubmit(q, pass, 0, mesh, material, transform, tint,
                                    cam_depth, max_depth);
        }
    }

    TrenchRenderQueueFlush(q, NULL);
}
