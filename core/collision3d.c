/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "collision3d.h"

#include "raymath.h"
#include <math.h>
#include <stdint.h>
#include <string.h>

/* ---- cached local AABB broadphase -------------------------------------------------------------
   GetMeshBoundingBox scans every vertex, so calling it per mesh per ray costs O(V) -- the same
   order as the triangle walk it is meant to pre-filter. This 256-slot direct-mapped cache keeps
   the mesh-local box keyed by the mesh's identity (VBO 0, vertex count, vertex pointer) plus an
   FNV-1a hash of the first/last vertex bits, so an in-place edit of the vertex buffer invalidates
   its slot: the same invalidation-resilient pattern as world_draw.c's MeshLocalSphere. Only
   uploaded meshes (vboId[0] != 0) are cached; CoreCollision3DInvalidateCache drops everything
   after bulk mesh changes. */

enum { BOX_CACHE_SLOTS = 256 };

typedef struct CachedLocalBox
{
    unsigned int vbo0;
    int vertexCount;
    uintptr_t verticesPtr;
    uint32_t coordHash;
    BoundingBox box;
    bool valid;
} CachedLocalBox;

static CachedLocalBox s_boxCache[BOX_CACHE_SLOTS];

void CoreCollision3DInvalidateCache(void)
{
    memset(s_boxCache, 0, sizeof s_boxCache);
}

/* FNV-1a over the first and last vertex positions: an in-place edit of the vertex buffer keeps
   the pointer/count/vbo identity but changes the bounds, so the coords must be part of the key. */
static uint32_t MeshCoordHash(const float *v, int vertexCount)
{
    uint32_t h = 2166136261u;
    const size_t bases[2] = {0, (size_t)(vertexCount - 1) * 3u};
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

/* The mesh-local AABB, cached. False for an empty mesh: nothing to scan, and vertices[0..2] must
   never be read when there are no vertices. */
static bool MeshLocalBox(const Mesh *mesh, BoundingBox *out)
{
    if (!mesh || !mesh->vertices || mesh->vertexCount <= 0)
        return false;

    unsigned int vbo0 = (mesh->vboId != NULL) ? mesh->vboId[0] : 0u;
    uintptr_t vptr = (uintptr_t)mesh->vertices;
    uint32_t coordHash = MeshCoordHash(mesh->vertices, mesh->vertexCount);
    uint32_t h = (uint32_t)(vbo0 * 2654435761u) ^ (uint32_t)mesh->vertexCount ^
                 (uint32_t)((vptr >> 4) * 2246822519u) ^ coordHash;
    CachedLocalBox *slot = &s_boxCache[h & (BOX_CACHE_SLOTS - 1u)];
    if (slot->valid && vbo0 != 0u && slot->vbo0 == vbo0 &&
        slot->vertexCount == mesh->vertexCount && slot->verticesPtr == vptr &&
        slot->coordHash == coordHash)
    {
        *out = slot->box;
        return true;
    }

    const float *v = mesh->vertices;
    Vector3 mn = {v[0], v[1], v[2]}, mx = mn;
    for (int i = 1; i < mesh->vertexCount; i++)
    {
        const float *p = v + (size_t)i * 3;
        if (p[0] < mn.x) mn.x = p[0];
        if (p[1] < mn.y) mn.y = p[1];
        if (p[2] < mn.z) mn.z = p[2];
        if (p[0] > mx.x) mx.x = p[0];
        if (p[1] > mx.y) mx.y = p[1];
        if (p[2] > mx.z) mx.z = p[2];
    }
    BoundingBox box = {mn, mx};
    if (vbo0 != 0u)
    {
        slot->vbo0 = vbo0;
        slot->vertexCount = mesh->vertexCount;
        slot->verticesPtr = vptr;
        slot->coordHash = coordHash;
        slot->box = box;
        slot->valid = true;
    }
    *out = box;
    return true;
}

void CoreCollision3DClear(CoreCollision3D *collision)
{
    if (!collision)
        return;
    collision->count = 0;
}

bool CoreCollision3DAdd(CoreCollision3D *collision, const Model *model, unsigned layers, int tag)
{
    if (!collision || !model || collision->count >= CORE_COLLISION3D_MAX)
        return false;
    collision->entries[collision->count++] = (CoreCollision3DEntry){model, layers, tag};
    return true;
}

CoreRayHit CoreCollision3DRay(const CoreCollision3D *collision, Ray ray, float maxDistance, unsigned mask)
{
    CoreRayHit best = {0};
    best.distance = maxDistance;
    if (!collision)
        return (CoreRayHit){0};
    for (int i = 0; i < collision->count; i++)
    {
        const CoreCollision3DEntry *entry = &collision->entries[i];
        if ((entry->layers & mask) == 0 || !entry->model)
            continue;
        for (int mi = 0; mi < entry->model->meshCount; mi++)
        {
            const Mesh *mesh = &entry->model->meshes[mi];
            /* Broadphase: the cached mesh-local box (O(1) per ray after the first scan) is
               transformed by its eight corners into world space before testing the ray against
               it. GetRayCollisionMesh walks every triangle; a box the ray cannot reach saves
               that walk. An empty mesh has nothing to hit and is skipped without a scan. */
            BoundingBox local;
            if (!MeshLocalBox(mesh, &local))
                continue;
            Matrix M = entry->model->transform;
            Vector3 center = {
                (local.min.x + local.max.x) * 0.5f,
                (local.min.y + local.max.y) * 0.5f,
                (local.min.z + local.max.z) * 0.5f
            };
            Vector3 ext = {
                (local.max.x - local.min.x) * 0.5f,
                (local.max.y - local.min.y) * 0.5f,
                (local.max.z - local.min.z) * 0.5f
            };
            Vector3 worldCenter = Vector3Transform(center, M);
            Vector3 worldExt = {
                fabsf(M.m0) * ext.x + fabsf(M.m4) * ext.y + fabsf(M.m8) * ext.z,
                fabsf(M.m1) * ext.x + fabsf(M.m5) * ext.y + fabsf(M.m9) * ext.z,
                fabsf(M.m2) * ext.x + fabsf(M.m6) * ext.y + fabsf(M.m10) * ext.z
            };
            BoundingBox world = {
                Vector3Subtract(worldCenter, worldExt),
                Vector3Add(worldCenter, worldExt)
            };
            /* GetRayCollisionBox reports a negative distance when the origin is inside the box;
               that ray can still hit the mesh, so accept it separately. The box distance is a
               lower bound on any mesh hit, so a box farther than the best hit so far is skipped. */
            bool inside = ray.position.x > world.min.x && ray.position.x < world.max.x &&
                          ray.position.y > world.min.y && ray.position.y < world.max.y &&
                          ray.position.z > world.min.z && ray.position.z < world.max.z;
            if (!inside)
            {
                RayCollision boxHit = GetRayCollisionBox(ray, world);
                if (!boxHit.hit || boxHit.distance > best.distance)
                    continue;
            }
            RayCollision hit = GetRayCollisionMesh(ray, *mesh, entry->model->transform);
            if (hit.hit && hit.distance > 0 && hit.distance < best.distance)
            {
                best.hit = true;
                best.distance = hit.distance;
                best.point = hit.point;
                best.normal = hit.normal;
                best.tag = entry->tag;
            }
        }
    }
    if (best.hit)
    {
        best.normal = Vector3Normalize(best.normal);
        if (Vector3DotProduct(best.normal, ray.direction) > 0)
            best.normal = Vector3Negate(best.normal);
    }
    return best;
}
