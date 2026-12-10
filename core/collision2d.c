/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "collision2d.h"

#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "raymath.h"

struct Collision2DProxy { Collision2DShape shape; Collision2DFilter filter; void *user; uint32_t generation, stamp; bool alive; };
struct Collision2DLink { int proxy, next; };

static bool Finite(Vector2 v) { return isfinite(v.x) && isfinite(v.y); }
static bool Valid(Collision2DShape s)
{
    return Finite(s.center) && ((s.kind == COLLISION2D_CIRCLE && isfinite(s.radius) && s.radius >= 0) ||
           (s.kind == COLLISION2D_AABB && Finite(s.half)));
}
Collision2DAabb Collision2DAabbMake(Vector2 c, Vector2 h)
{
    h.x = fmaxf(h.x, 0); h.y = fmaxf(h.y, 0);
    return (Collision2DAabb){{c.x - h.x, c.y - h.y}, {c.x + h.x, c.y + h.y}};
}
static Collision2DAabb Bounds(Collision2DShape s)
{
    return Collision2DAabbMake(s.center, s.kind == COLLISION2D_CIRCLE ? (Vector2){s.radius, s.radius} :
                                                          (Vector2){fabsf(s.half.x), fabsf(s.half.y)});
}
bool Collision2DAabbOverlaps(Collision2DAabb a, Collision2DAabb b)
{
    if (!Finite(a.min) || !Finite(a.max) || !Finite(b.min) || !Finite(b.max))
        return false;
    if (a.min.x > a.max.x || a.min.y > a.max.y || b.min.x > b.max.x || b.min.y > b.max.y)
        return false;
    return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y;
}
static bool CircleAabb(Vector2 c, float r, Collision2DAabb b)
{
    Vector2 p = {Clamp(c.x, b.min.x, b.max.x), Clamp(c.y, b.min.y, b.max.y)};
    return Vector2DistanceSqr(c, p) <= r * r;
}
bool Collision2DOverlaps(Collision2DShape a, Collision2DShape b)
{
    if (!Valid(a) || !Valid(b)) return false;
    if (a.kind == COLLISION2D_AABB && b.kind == COLLISION2D_AABB) return Collision2DAabbOverlaps(Bounds(a), Bounds(b));
    if (a.kind == COLLISION2D_CIRCLE && b.kind == COLLISION2D_CIRCLE)
    {
        float r = a.radius + b.radius;
        return Vector2DistanceSqr(a.center, b.center) <= r * r;
    }
    return a.kind == COLLISION2D_CIRCLE ? CircleAabb(a.center, a.radius, Bounds(b)) : CircleAabb(b.center, b.radius, Bounds(a));
}
bool Collision2DShouldCollide(Collision2DFilter a, Collision2DFilter b)
{
    return (a.layer & b.mask) != 0 && (b.layer & a.mask) != 0;
}
static bool Handle(const Collision2DWorld *w, Collision2DHandle h)
{
    return w && h.index < (uint32_t)w->capacity && w->proxies[h.index].alive && w->proxies[h.index].generation == h.generation;
}
static unsigned Hash(int x, int y, int mask)
{
    return ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u) & (unsigned)mask;
}
static int CellCoord(float x, float invCellSize)
{
    float c = floorf(x * invCellSize);
    if (!isfinite(c))
        return 0;
    if (c < -1e9f)
        return -1000000000;
    if (c > 1e9f)
        return 1000000000;
    return (int)c;
}
static bool EnsureLinks(Collision2DWorld *w, int needed)
{
    if (needed <= w->linkCapacity) return true;
    int capacity = w->linkCapacity ? w->linkCapacity : 16;
    while (capacity < needed)
    {
        if (capacity > INT_MAX / 2) return false;
        capacity *= 2;
    }
    Collision2DLink *links = realloc(w->links, (size_t)capacity * sizeof *links);
    if (!links) return false;
    w->links = links;
    w->linkCapacity = capacity;
    return true;
}
static bool Rebuild(Collision2DWorld *w)
{
    if (!w || !w->dirty) return w != NULL;
    memset(w->buckets, 0xff, (size_t)w->bucketCount * sizeof *w->buckets);
    w->linkCount = 0;
    int mask = w->bucketCount - 1;
    for (int p = 0; p < w->capacity; p++) if (w->proxies[p].alive)
    {
        Collision2DAabb b = Bounds(w->proxies[p].shape);
        int x0 = CellCoord(b.min.x, w->invCellSize), x1 = CellCoord(b.max.x, w->invCellSize);
        int y0 = CellCoord(b.min.y, w->invCellSize), y1 = CellCoord(b.max.y, w->invCellSize);
        int64_t span = (int64_t)(x1 - x0 + 1) * (int64_t)(y1 - y0 + 1);
        if (span > (int64_t)w->bucketCount && w->bucketCount <= 65536)
        {
            if (!EnsureLinks(w, w->linkCount + w->bucketCount)) return false;
            for (int bucket = 0; bucket < w->bucketCount; bucket++)
            {
                w->links[w->linkCount] = (Collision2DLink){p, w->buckets[bucket]};
                w->buckets[bucket] = w->linkCount++;
            }
            continue;
        }
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++)
        {
            if (!EnsureLinks(w, w->linkCount + 1)) return false;
            unsigned bucket = Hash(x, y, mask);
            w->links[w->linkCount] = (Collision2DLink){p, w->buckets[bucket]};
            w->buckets[bucket] = w->linkCount++;
        }
    }
    w->dirty = false;
    return true;
}
bool Collision2DWorldInit(Collision2DWorld *w, int capacity, float cellSize)
{
    if (!w) return false;
    *w = (Collision2DWorld){0};
    if (capacity <= 0 || capacity > INT_MAX / 4 || !isfinite(cellSize) || cellSize <= 0) return false;
    float invCellSize = 1.0f / cellSize;
    if (!isfinite(invCellSize) || invCellSize <= 0.0f) return false;
    int buckets = 16;
    while (buckets < capacity * 2)
    {
        if (buckets > INT_MAX / 2) return false;
        buckets *= 2;
    }
    w->capacity = capacity;
    w->cellSize = cellSize;
    w->invCellSize = invCellSize;
    w->bucketCount = buckets;
    w->linkCapacity = capacity;
    w->proxies = calloc((size_t)capacity, sizeof *w->proxies);
    w->buckets = malloc((size_t)w->bucketCount * sizeof *w->buckets);
    w->links = malloc((size_t)w->linkCapacity * sizeof *w->links);
    if (!w->proxies || !w->buckets || !w->links) { Collision2DWorldFree(w); return false; }
    for (int i = 0; i < capacity; i++) w->proxies[i].generation = 1;
    w->dirty = true;
    return true;
}
void Collision2DWorldFree(Collision2DWorld *w)
{
    if (!w) return;
    free(w->proxies); free(w->links); free(w->buckets); *w = (Collision2DWorld){0};
}
Collision2DHandle Collision2DWorldAdd(Collision2DWorld *w, Collision2DShape shape, Collision2DFilter filter, void *user)
{
    if (!w || !Valid(shape)) return COLLISION2D_NULL;
    for (int i = 0; i < w->capacity; i++) if (!w->proxies[i].alive)
    {
        w->proxies[i].shape = shape; w->proxies[i].filter = filter; w->proxies[i].user = user; w->proxies[i].alive = true; w->dirty = true;
        return (Collision2DHandle){(uint32_t)i, w->proxies[i].generation};
    }
    return COLLISION2D_NULL;
}
bool Collision2DWorldRemove(Collision2DWorld *w, Collision2DHandle h)
{
    if (!Handle(w, h)) return false;
    Collision2DProxy *p = w->proxies + h.index; p->alive = false; if (!++p->generation) p->generation = 1; w->dirty = true; return true;
}
bool Collision2DWorldSetShape(Collision2DWorld *w, Collision2DHandle h, Collision2DShape shape)
{
    if (!Handle(w, h) || !Valid(shape)) return false;
    w->proxies[h.index].shape = shape; w->dirty = true; return true;
}
static uint32_t NextStamp(Collision2DWorld *w)
{
    if (++w->queryStamp == 0)
    {
        for (int i = 0; i < w->capacity; i++) w->proxies[i].stamp = 0;
        ++w->queryStamp;
    }
    return w->queryStamp;
}
static int Query(Collision2DWorld *w, Collision2DAabb bounds, uint32_t mask, Collision2DShape exact, Collision2DHit *out, int cap)
{
    if (!w || cap < 0 || !Finite(bounds.min) || !Finite(bounds.max) ||
        bounds.min.x > bounds.max.x || bounds.min.y > bounds.max.y) return 0;
    if (!Rebuild(w)) return 0;
    uint32_t stamp = NextStamp(w);
    int n = 0;
    int x0 = CellCoord(bounds.min.x, w->invCellSize), x1 = CellCoord(bounds.max.x, w->invCellSize);
    int y0 = CellCoord(bounds.min.y, w->invCellSize), y1 = CellCoord(bounds.max.y, w->invCellSize);
    int64_t span = (int64_t)(x1 - x0 + 1) * (int64_t)(y1 - y0 + 1);
    if (span > (int64_t)w->capacity)
    {
        for (int i = 0; i < w->capacity; i++)
        {
            Collision2DProxy *p = w->proxies + i;
            if (!p->alive || (p->filter.layer & mask) == 0 || !Collision2DOverlaps(exact, p->shape)) continue;
            if (out && n < cap) out[n] = (Collision2DHit){{(uint32_t)i, p->generation}, p->user};
            if (++n == cap && out) return n;
        }
        return n;
    }
    int bmask = w->bucketCount - 1;
    for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++)
        for (int link = w->buckets[Hash(x, y, bmask)]; link >= 0; link = w->links[link].next)
        {
            Collision2DProxy *p = w->proxies + w->links[link].proxy;
            if (p->stamp == stamp) continue;
            p->stamp = stamp;
            if ((p->filter.layer & mask) == 0 || !Collision2DOverlaps(exact, p->shape)) continue;
            if (out && n < cap) out[n] = (Collision2DHit){{(uint32_t)w->links[link].proxy, p->generation}, p->user};
            if (++n == cap && out) return n;
        }
    return n;
}
int Collision2DQueryAabb(Collision2DWorld *w, Collision2DAabb b, uint32_t mask, Collision2DHit *out, int cap)
{
    if (!Finite(b.min) || !Finite(b.max) || b.min.x > b.max.x || b.min.y > b.max.y) return 0;
    Vector2 c = {(b.min.x + b.max.x) * .5f, (b.min.y + b.max.y) * .5f};
    return Query(w, b, mask, (Collision2DShape){COLLISION2D_AABB, c,
                 {(b.max.x-b.min.x)*.5f, (b.max.y-b.min.y)*.5f}, 0}, out, cap);
}
int Collision2DQueryCircle(Collision2DWorld *w, Vector2 c, float r, uint32_t mask, Collision2DHit *out, int cap)
{
    if (!Finite(c) || !isfinite(r) || r < 0) return 0;
    Collision2DShape s = {COLLISION2D_CIRCLE, c, {0, 0}, r};
    return Query(w, Bounds(s), mask, s, out, cap);
}
static bool SweepCircleCircle(Vector2 c, float r, Vector2 d, Collision2DShape target, float *fraction, Vector2 *normal)
{
    Vector2 offset = Vector2Subtract(c, target.center);
    float combined = r + target.radius;
    float cterm = Vector2DotProduct(offset, offset) - combined * combined;
    if (!isfinite(cterm)) return false;
    if (cterm <= 0)
    {
        *fraction = 0;
        *normal = Vector2LengthSqr(offset) > 0 ? Vector2Normalize(offset) : (Vector2){0, -1};
        return true;
    }
    float a = Vector2DotProduct(d, d);
    if (!isfinite(a) || a <= 0) return false;
    float b = 2 * Vector2DotProduct(offset, d);
    float discriminant = b * b - 4 * a * cterm;
    if (isnan(discriminant) || discriminant < 0) return false;
    float time = (-b - sqrtf(discriminant)) / (2 * a);
    if (isnan(time) || time < 0 || time > 1) return false;
    *fraction = time;
    Vector2 hitOffset = Vector2Add(offset, Vector2Scale(d, time));
    *normal = Vector2LengthSqr(hitOffset) > 0 ? Vector2Normalize(hitOffset) : (Vector2){0, -1};
    return true;
}
static bool SweepCircleAabb(Vector2 c, float r, Vector2 d, Collision2DShape target, float *fraction, Vector2 *normal)
{
    Collision2DAabb b = Bounds(target);
    if (CircleAabb(c, r, b))
    {
        *fraction = 0;
        /* Push-out normal, like the circle-circle overlap case: away from the closest point on
           the box, so resolving the overlap moves the circle out instead of along a zero vector. */
        Vector2 closest = {c.x < b.min.x ? b.min.x : (c.x > b.max.x ? b.max.x : c.x),
                           c.y < b.min.y ? b.min.y : (c.y > b.max.y ? b.max.y : c.y)};
        Vector2 offset = Vector2Subtract(c, closest);
        if (Vector2LengthSqr(offset) > 0)
        {
            *normal = Vector2Normalize(offset);
        }
        else
        {
            /* The centre is inside the box, so every closest-point offset is zero: push out
               along the face with the least penetration instead of an arbitrary fixed
               direction. Strict < keeps the first candidate on ties, so the answer is
               deterministic. */
            float best = c.x - b.min.x;
            Vector2 n = {-1, 0};
            if (b.max.x - c.x < best) { best = b.max.x - c.x; n = (Vector2){1, 0}; }
            if (c.y - b.min.y < best) { best = c.y - b.min.y; n = (Vector2){0, -1}; }
            if (b.max.y - c.y < best) { n = (Vector2){0, 1}; }
            *normal = n;
        }
        return true;
    }
    float best = FLT_MAX;
    Vector2 bestNormal = {0, 0};
#define SIDE_HIT(time, point, sideNormal) do { \
    float candidate = (time); \
    if (candidate >= 0 && candidate <= 1 && (point) >= b.min.y && (point) <= b.max.y && candidate < best) \
    { best = candidate; bestNormal = (sideNormal); } \
} while (0)
    if (d.x > 0) SIDE_HIT((b.min.x - r - c.x) / d.x, c.y + d.y * ((b.min.x - r - c.x) / d.x), ((Vector2){-1, 0}));
    if (d.x < 0) SIDE_HIT((b.max.x + r - c.x) / d.x, c.y + d.y * ((b.max.x + r - c.x) / d.x), ((Vector2){1, 0}));
#undef SIDE_HIT
#define SIDE_HIT(time, point, sideNormal) do { \
    float candidate = (time); \
    if (candidate >= 0 && candidate <= 1 && (point) >= b.min.x && (point) <= b.max.x && candidate < best) \
    { best = candidate; bestNormal = (sideNormal); } \
} while (0)
    if (d.y > 0) SIDE_HIT((b.min.y - r - c.y) / d.y, c.x + d.x * ((b.min.y - r - c.y) / d.y), ((Vector2){0, -1}));
    if (d.y < 0) SIDE_HIT((b.max.y + r - c.y) / d.y, c.x + d.x * ((b.max.y + r - c.y) / d.y), ((Vector2){0, 1}));
#undef SIDE_HIT
    const Vector2 corners[] = {{b.min.x, b.min.y}, {b.max.x, b.min.y}, {b.min.x, b.max.y}, {b.max.x, b.max.y}};
    for (int i = 0; i < 4; i++)
    {
        float candidate;
        Vector2 candidateNormal;
        if (!SweepCircleCircle(c, r, d, (Collision2DShape){COLLISION2D_CIRCLE, corners[i], {0, 0}, 0}, &candidate, &candidateNormal)) continue;
        Vector2 point = Vector2Add(c, Vector2Scale(d, candidate));
        bool outsideX = i % 2 == 0 ? point.x <= b.min.x : point.x >= b.max.x;
        bool outsideY = i < 2 ? point.y <= b.min.y : point.y >= b.max.y;
        if (outsideX && outsideY && candidate < best) { best = candidate; bestNormal = candidateNormal; }
    }
    if (best == FLT_MAX) return false;
    *fraction = best;
    *normal = bestNormal;
    return true;
}
bool Collision2DSweepCircle(Collision2DWorld *w, Vector2 c, float r, Vector2 d, uint32_t mask, Collision2DSweep *out)
{
    if (!w || !Finite(c) || !Finite(d) || !isfinite(r) || r < 0) return false;
    Collision2DAabb swept = {
        {fminf(c.x, c.x + d.x) - r, fminf(c.y, c.y + d.y) - r},
        {fmaxf(c.x, c.x + d.x) + r, fmaxf(c.y, c.y + d.y) + r}
    };
    if (!Finite(swept.min) || !Finite(swept.max) || !Rebuild(w)) return false;
    uint32_t stamp = NextStamp(w);
    int x0 = CellCoord(swept.min.x, w->invCellSize), x1 = CellCoord(swept.max.x, w->invCellSize);
    int y0 = CellCoord(swept.min.y, w->invCellSize), y1 = CellCoord(swept.max.y, w->invCellSize);
    float best = FLT_MAX;
    Collision2DSweep result = {0};
    int64_t span = (int64_t)(x1 - x0 + 1) * (int64_t)(y1 - y0 + 1);
    if (span > (int64_t)w->capacity)
    {
        for (int i = 0; i < w->capacity; i++)
        {
            Collision2DProxy *p = w->proxies + i;
            if (!p->alive || (p->filter.layer & mask) == 0 ||
                !Collision2DAabbOverlaps(swept, Bounds(p->shape))) continue;
            float fraction;
            Vector2 normal;
            bool hit = p->shape.kind == COLLISION2D_CIRCLE ?
                SweepCircleCircle(c, r, d, p->shape, &fraction, &normal) :
                SweepCircleAabb(c, r, d, p->shape, &fraction, &normal);
            if (hit && fraction < best)
            {
                best = fraction;
                result.hit = (Collision2DHit){{(uint32_t)i, p->generation}, p->user};
                result.normal = normal;
            }
        }
    }
    else
    {
        int bmask = w->bucketCount - 1;
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++)
            for (int link = w->buckets[Hash(x, y, bmask)]; link >= 0; link = w->links[link].next)
            {
                int idx = w->links[link].proxy;
                Collision2DProxy *p = w->proxies + idx;
                if (p->stamp == stamp) continue;
                p->stamp = stamp;
                if ((p->filter.layer & mask) == 0 ||
                    !Collision2DAabbOverlaps(swept, Bounds(p->shape))) continue;
                float fraction;
                Vector2 normal;
                bool hit = p->shape.kind == COLLISION2D_CIRCLE ?
                    SweepCircleCircle(c, r, d, p->shape, &fraction, &normal) :
                    SweepCircleAabb(c, r, d, p->shape, &fraction, &normal);
                if (hit && fraction < best)
                {
                    best = fraction;
                    result.hit = (Collision2DHit){{(uint32_t)idx, p->generation}, p->user};
                    result.normal = normal;
                }
            }
    }
    if (best == FLT_MAX) return false;
    result.fraction = best;
    result.point = Vector2Add(c, Vector2Scale(d, best));
    if (out) *out = result;
    return true;
}
