/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "particles.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stdlib.h>

// ---- curl noise: divergence-free turbulence, so particles swirl and fold instead of clumping at
// sinks or scattering from sources. Cheap 3D value noise (integer hash + trilinear smoothstep),
// then the curl of a vector potential built from three offset noise fields. ------------------------
static float CoreParticleNoiseHash(int x, int y, int z)
{
    unsigned n = ((unsigned)x * 73856093u) ^ ((unsigned)y * 19349663u) ^ ((unsigned)z * 83492791u);
    n = (n ^ (n >> 13)) * 1274126177u;
    return (n & 0x7FFFFF) * (1.0f / 8388607.0f);
}
/* (int)floorf is undefined beyond int range, so noise coordinates are clamped into a safe band
   first (NaN folds to the low edge). Turbulence at |coord| > 2^20 is far outside any playable
   world; freezing the noise cell there is harmless. */
static float CoreParticleNoiseCoord(float v)
{
    if (!(v > -1048576.0f))
        return -1048576.0f;
    if (!(v < 1048576.0f))
        return 1048576.0f;
    return v;
}
static float CoreParticleNoise3D(float x, float y, float z)
{
    x = CoreParticleNoiseCoord(x);
    y = CoreParticleNoiseCoord(y);
    z = CoreParticleNoiseCoord(z);
    int xi = (int)floorf(x), yi = (int)floorf(y), zi = (int)floorf(z);
    float u = x - xi, v = y - yi, w = z - zi;
    u = u * u * (3 - 2 * u);
    v = v * v * (3 - 2 * v);
    w = w * w * (3 - 2 * w);
    float c00 = Lerp(CoreParticleNoiseHash(xi, yi, zi), CoreParticleNoiseHash(xi + 1, yi, zi), u);
    float c10 = Lerp(CoreParticleNoiseHash(xi, yi + 1, zi), CoreParticleNoiseHash(xi + 1, yi + 1, zi), u);
    float c01 = Lerp(CoreParticleNoiseHash(xi, yi, zi + 1), CoreParticleNoiseHash(xi + 1, yi, zi + 1), u);
    float c11 = Lerp(CoreParticleNoiseHash(xi, yi + 1, zi + 1), CoreParticleNoiseHash(xi + 1, yi + 1, zi + 1), u);
    float c0 = Lerp(c00, c10, v);
    float c1 = Lerp(c01, c11, v);
    return Lerp(c0, c1, w);
}
// curl of psi = (N(x,y,z), N(x,y+31.4,z), N(x,y,z+57.1)) -- 12 noise samples.
static Vector3 CoreParticleCurlNoise(Vector3 p, float time)
{
    float e = 0.15f, s = 1.0f;
    float x = p.x * s, y = p.y * s, z = p.z * s + time * 0.3f;
    float inv = 1.0f / (2.0f * e);
    Vector3 v;
    v.x = (CoreParticleNoise3D(x, y + e, z + 57.1f) - CoreParticleNoise3D(x, y - e, z + 57.1f) -
           CoreParticleNoise3D(x, y + 31.4f, z + e) + CoreParticleNoise3D(x, y + 31.4f, z - e)) *
          inv;
    v.y = (CoreParticleNoise3D(x, y, z + e) - CoreParticleNoise3D(x, y, z - e) -
           CoreParticleNoise3D(x + e, y, z + 57.1f) + CoreParticleNoise3D(x - e, y, z + 57.1f)) *
          inv;
    v.z = (CoreParticleNoise3D(x + e, y + 31.4f, z) - CoreParticleNoise3D(x - e, y + 31.4f, z) -
           CoreParticleNoise3D(x, y + e, z) + CoreParticleNoise3D(x, y - e, z)) *
          inv;
    return v;
}

bool CoreParticlesInit(CoreParticles *pool, int capacity)
{
    if (!pool)
        return false;
    *pool = (CoreParticles){0};
    if (capacity <= 0)
        return false;
    CoreParticle *items = calloc((size_t)capacity, sizeof(CoreParticle));
    if (!items)
        return false;
    pool->items = items;
    pool->capacity = capacity;
    return true;
}

void CoreParticlesFree(CoreParticles *pool)
{
    if (!pool)
        return;
    free(pool->items);
    *pool = (CoreParticles){0};
}

CoreParticle *CoreParticleEmit(CoreParticles *pool, const CoreParticle *particle)
{
    if (!pool || !particle || pool->count >= pool->capacity)
        return NULL;
    CoreParticle *slot = &pool->items[pool->count++];
    *slot = *particle;
    return slot;
}

void CoreParticlesUpdate(CoreParticles *pool, float dt, CoreParticleStepFn step, void *user)
{
    /* A non-finite or negative dt would poison the clock and every age/position; refuse it
       without touching the pool. */
    if (!pool || !isfinite(dt) || dt < 0.0f)
        return;
    pool->clock += dt;
    for (int i = 0; i < pool->count;)
    {
        CoreParticle *p = &pool->items[i];
        p->age += dt;
        if (!(p->age < p->life))
        {
            pool->items[i] = pool->items[--pool->count];
            continue;
        }
        p->velocity.y -= p->gravity * dt;
        if (p->drag > 0.0f)
            p->velocity = Vector3Scale(p->velocity, 1.0f / (1.0f + p->drag * dt));
        if (p->turbulenceStrength.x != 0.0f || p->turbulenceStrength.y != 0.0f ||
            p->turbulenceStrength.z != 0.0f)
        {
            Vector3 curl = CoreParticleCurlNoise(Vector3Scale(p->position, p->turbulenceScale), pool->clock);
            p->velocity.x += curl.x * p->turbulenceStrength.x * dt;
            p->velocity.y += curl.y * p->turbulenceStrength.y * dt;
            p->velocity.z += curl.z * p->turbulenceStrength.z * dt;
        }
        p->velocity.x += (p->anchor.x - p->position.x) * p->pull.x * dt;
        p->velocity.y += (p->anchor.y - p->position.y) * p->pull.y * dt;
        p->velocity.z += (p->anchor.z - p->position.z) * p->pull.z * dt;
        p->rotation += p->rotationSpeed * (1.0f + p->spinUp * (p->life > 0.0f ? p->age / p->life : 1.0f)) * dt;
        Vector3 previous = p->position;
        p->position = Vector3Add(p->position, Vector3Scale(p->velocity, dt));
        if (step && !step(p, previous, dt, user))
        {
            pool->items[i] = pool->items[--pool->count];
            continue;
        }
        i++;
    }
}

static void CoreParticleDrawOne(const CoreParticle *p, Camera camera, CoreParticleLookFn look,
                                void *user, CoreParticleBlend pass)
{
    if (p->blend != pass)
        return;
    float t = p->life > 0.0f ? p->age / p->life : 1.0f;
    float sz = Lerp(p->size0, p->size1, t);
    float aspect = p->texture.height ? fabsf((float)p->texture.width / (float)p->texture.height) : 1.0f;
    CoreParticleLook out;
    out.size = (Vector2){sz * aspect, sz};
    out.color = ColorLerp(p->color0, p->color1, t);
    out.up = (Vector3){0, 1, 0};
    out.rotation = p->rotation;
    if (look && !look(p, t, &out, user))
        return;
    Rectangle source = {0, 0, (float)p->texture.width, (float)p->texture.height};
    DrawBillboardPro(camera, p->texture, source, p->position, out.up, out.size,
                     Vector2Scale(out.size, 0.5f), out.rotation, out.color);
}

void CoreParticlesDraw(const CoreParticles *pool, Camera camera, CoreParticleLookFn look, void *user)
{
    if (!pool || pool->count <= 0 || !pool->items)
        return;
    rlDrawRenderBatchActive(); // flush prior geometry under the old depth state before masking writes
    rlDisableDepthMask(); // depth-test, don't depth-write: particles don't occlude each other
    bool hasAdditive = false;
    BeginBlendMode(BLEND_ALPHA);
    for (int i = 0; i < pool->count; i++)
    {
        const CoreParticle *p = &pool->items[i];
        if (p->blend == CORE_PARTICLE_ADDITIVE)
        {
            hasAdditive = true;
            continue;
        }
        CoreParticleDrawOne(p, camera, look, user, CORE_PARTICLE_ALPHA);
    }
    EndBlendMode();
    if (hasAdditive)
    {
        BeginBlendMode(BLEND_ADDITIVE);
        for (int i = 0; i < pool->count; i++)
            CoreParticleDrawOne(&pool->items[i], camera, look, user, CORE_PARTICLE_ADDITIVE);
        EndBlendMode();
    }
    rlEnableDepthMask();
}
