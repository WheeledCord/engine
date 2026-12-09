/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "world_draw.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stddef.h>
#include <stdint.h>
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

    float sx = sqrtf(transform.m0 * transform.m0 + transform.m1 * transform.m1 + transform.m2 * transform.m2);
    float sy = sqrtf(transform.m4 * transform.m4 + transform.m5 * transform.m5 + transform.m6 * transform.m6);
    float sz = sqrtf(transform.m8 * transform.m8 + transform.m9 * transform.m9 + transform.m10 * transform.m10);
    float max_scale = sx > sy ? sx : sy;
    if (sz > max_scale)
        max_scale = sz;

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
        if (s[i].model && s[i].model->meshCount > 0)
            total_meshes += (size_t)s[i].model->meshCount;
    }
    if (total_meshes == 0)
        return;

    TrenchDrawCmd stack_cmds[WORLD_DRAW_STACK_CAP];
    TrenchDrawCmd stack_scratch[WORLD_DRAW_STACK_CAP];
    TrenchRenderQueue q = {0};
    bool using_heap = false;

    if (total_meshes <= WORLD_DRAW_STACK_CAP)
    {
        q.cmds = stack_cmds;
        q.scratch = stack_scratch;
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
        if (!m)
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

            Vector3 view_pos = Vector3Transform(ref_point, view);
            float cam_depth = -view_pos.z;
            if (cam_depth < 0.0f)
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
