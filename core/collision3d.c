/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "collision3d.h"

#include "raymath.h"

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
            /* Broadphase: GetMeshBoundingBox is mesh-local, so transform its eight corners into
               world space before testing the ray against it. GetRayCollisionMesh walks every
               triangle; a box the ray cannot reach saves that walk. */
            BoundingBox local = GetMeshBoundingBox(entry->model->meshes[mi]);
            const Vector3 corner[8] = {
                {local.min.x, local.min.y, local.min.z}, {local.max.x, local.min.y, local.min.z},
                {local.min.x, local.max.y, local.min.z}, {local.max.x, local.max.y, local.min.z},
                {local.min.x, local.min.y, local.max.z}, {local.max.x, local.min.y, local.max.z},
                {local.min.x, local.max.y, local.max.z}, {local.max.x, local.max.y, local.max.z}};
            BoundingBox world = {Vector3Transform(corner[0], entry->model->transform),
                                 Vector3Transform(corner[0], entry->model->transform)};
            for (int ci = 1; ci < 8; ci++)
            {
                Vector3 p = Vector3Transform(corner[ci], entry->model->transform);
                world.min = Vector3Min(world.min, p);
                world.max = Vector3Max(world.max, p);
            }
            /* GetRayCollisionBox reports a negative distance when the origin is inside the box;
               that ray can still hit the mesh, so accept it separately. The box distance is a
               lower bound on any mesh hit, so a box farther than the best hit so far is skipped. */
            bool inside = ray.position.x > world.min.x && ray.position.x < world.max.x &&
                          ray.position.y > world.min.y && ray.position.y < world.max.y &&
                          ray.position.z > world.min.z && ray.position.z < world.max.z;
            RayCollision boxHit = GetRayCollisionBox(ray, world);
            if (!inside && (!boxHit.hit || boxHit.distance > best.distance))
                continue;
            RayCollision hit = GetRayCollisionMesh(ray, entry->model->meshes[mi], entry->model->transform);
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
