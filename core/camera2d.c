/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "camera2d.h"

#include <math.h>
#include "raymath.h"

static Vector2 ClampPosition(const CoreCamera2D *camera, Vector2 position)
{
    if (!camera->clampBounds || !isfinite(camera->zoom) || camera->zoom <= 0.0f)
        return position;
    if (isfinite(camera->viewport.x) && camera->viewport.x > 0.0f)
    {
        float halfX = camera->viewport.x / (2.0f * camera->zoom);
        if (camera->bounds.width <= 2.0f * halfX)
            position.x = camera->bounds.x + camera->bounds.width * 0.5f;
        else
            position.x = Clamp(position.x, camera->bounds.x + halfX,
                               camera->bounds.x + camera->bounds.width - halfX);
    }
    if (isfinite(camera->viewport.y) && camera->viewport.y > 0.0f)
    {
        float halfY = camera->viewport.y / (2.0f * camera->zoom);
        if (camera->bounds.height <= 2.0f * halfY)
            position.y = camera->bounds.y + camera->bounds.height * 0.5f;
        else
            position.y = Clamp(position.y, camera->bounds.y + halfY,
                               camera->bounds.y + camera->bounds.height - halfY);
    }
    return position;
}

CoreCamera2D CoreCamera2DDefault(void)
{
    return (CoreCamera2D){.viewport = {960, 540}, .zoom = 1};
}
void CoreCamera2DSetViewport(CoreCamera2D *camera, Vector2 viewport)
{
    if (!camera || !isfinite(viewport.x) || !isfinite(viewport.y))
        return;
    camera->viewport = viewport;
    camera->position = ClampPosition(camera, camera->position);
    camera->previous = camera->position;
}
void CoreCamera2DFollow(CoreCamera2D *camera, Vector2 target, float dt)
{
    if (!camera || !isfinite(target.x) || !isfinite(target.y) || !isfinite(dt))
        return;
    camera->previous = camera->position;
    float t = (isfinite(camera->followRate) && camera->followRate > 0.0f && dt > 0.0f)
                  ? 1.0f - expf(-camera->followRate * dt)
                  : 1.0f;
    camera->position = Vector2Lerp(camera->position, target, t);
    camera->position = ClampPosition(camera, camera->position);
}
Vector2 CoreCamera2DInterpolated(const CoreCamera2D *camera, float alpha)
{
    if (!camera)
        return (Vector2){0};
    float t = isfinite(alpha) ? Clamp(alpha, 0.0f, 1.0f) : 1.0f;
    return Vector2Lerp(camera->previous, camera->position, t);
}
Vector2 CoreCamera2DWorldToScreen(const CoreCamera2D *camera, float alpha, Vector2 world)
{
    if (!camera || !isfinite(camera->zoom) || camera->zoom <= 0.0f)
        return world;
    Vector2 position = CoreCamera2DInterpolated(camera, alpha);
    return (Vector2){camera->viewport.x * .5f + (world.x - position.x) * camera->zoom,
                     camera->viewport.y * .5f + (world.y - position.y) * camera->zoom};
}
Vector2 CoreCamera2DScreenToWorld(const CoreCamera2D *camera, float alpha, Vector2 screen)
{
    if (!camera || !isfinite(camera->zoom) || camera->zoom <= 0.0f)
        return screen;
    Vector2 position = CoreCamera2DInterpolated(camera, alpha);
    return (Vector2){position.x + (screen.x - camera->viewport.x * .5f) / camera->zoom,
                     position.y + (screen.y - camera->viewport.y * .5f) / camera->zoom};
}
