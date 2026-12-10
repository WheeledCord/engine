/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "skeleton.h"
#include "core/trench_verified.h"
#include "raymath.h"
#include "transform.h" // TransformMatrix: one scale-rotation-translation order for the whole engine
#include <math.h>
#include <string.h>
static bool InvertibleScale(Vector3 s)
{
    return isfinite(s.x) && isfinite(s.y) && isfinite(s.z) &&
           fabsf(s.x) > 0.000001f && fabsf(s.y) > 0.000001f && fabsf(s.z) > 0.000001f;
}

static int SkeletonCtz64(uint64_t x)
{
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_ctzll(x);
#else
    int n = 0;
    if ((x & UINT64_C(0xFFFFFFFF)) == 0u) { n += 32; x >>= 32; }
    if ((x & UINT64_C(0xFFFF)) == 0u)     { n += 16; x >>= 16; }
    if ((x & UINT64_C(0xFF)) == 0u)       { n += 8;  x >>= 8;  }
    if ((x & UINT64_C(0xF)) == 0u)        { n += 4;  x >>= 4;  }
    if ((x & UINT64_C(0x3)) == 0u)        { n += 2;  x >>= 2;  }
    if ((x & UINT64_C(0x1)) == 0u)        { n += 1; }
    return n;
#endif
}
bool RigInit(CoreSkeleton *r, const BoneInfo *b, const Transform *bind, int n)
{
    *r = (CoreSkeleton){0};
    if (!b || !bind || n < 1 || n > CORE_BONE_CAPACITY)
    {
        TraceLog(LOG_ERROR, "Skeleton bone count %d, required range 1..%d", n, CORE_BONE_CAPACITY);
        return false;
    }
    for (int i = 0; i < n; i++)
        if (b[i].parent < -1 || b[i].parent >= n || !InvertibleScale(bind[i].scale))
            return false;
    for (int i = 0; i < n; i++)
    {
        int p = i, steps = 0;
        while (p >= 0 && steps++ <= n)
            p = b[p].parent;
        if (p >= 0)
        {
            TraceLog(LOG_ERROR, "Skeleton hierarchy cycle at bone %d", i);
            return false;
        }
    }
    r->bones = b;
    r->count = n;
    bool used[CORE_BONE_CAPACITY] = {0};
    int count = 0;
    while (count < n)
        for (int i = 0; i < n; i++)
            if (!used[i] && (b[i].parent < 0 || used[b[i].parent]))
            {
                used[i] = true;
                r->order[count++] = i;
            }
    for (int i = 0; i < n; i++)
        r->inverseBind[i] = MatrixInvert(TransformMatrix(bind[i]));
    /* Descendant bitmasks: walk each bone's ancestor chain once here (the hierarchy is already
       proven acyclic and n <= 64), so RigBoneFix/RigBoneHide membership tests are O(1) bits
       instead of O(depth) parent steps per bone. A bone is its own descendant, matching the
       chain walk RigIsDescendant used to do. */
    for (int i = 0; i < n; i++)
        for (int p = i; p >= 0; p = b[p].parent)
            r->descendants[p] |= UINT64_C(1) << i;
    return true;
}
bool RigIsDescendant(const CoreSkeleton *r, int bone, int ancestor)
{
    if (bone < 0 || bone >= r->count || ancestor < 0 || ancestor >= r->count)
        return false;
    return (r->descendants[ancestor] & (UINT64_C(1) << bone)) != 0;
}
bool RigToLocal(const CoreSkeleton *r, const Transform *g, Transform *l)
{
    for (int i = 0; i < r->count; i++)
    {
        int p = r->bones[i].parent;
        l[i] = g[i];
        if (p < 0)
            continue;
        if (!InvertibleScale(g[p].scale))
            return false;
        Quaternion inv = QuaternionInvert(g[p].rotation);
        l[i].translation = Vector3Divide(
            Vector3RotateByQuaternion(Vector3Subtract(g[i].translation, g[p].translation), inv), g[p].scale);
        l[i].rotation = QuaternionNormalize(QuaternionMultiply(inv, g[i].rotation));
        l[i].scale = Vector3Divide(g[i].scale, g[p].scale);
    }
    return true;
}
void RigToGlobal(const CoreSkeleton *r, const Transform *l, Transform *g)
{
    for (int k = 0; k < r->count; k++)
    {
        int i = r->order[k], p = r->bones[i].parent;
        g[i] = l[i];
        if (p < 0)
            continue;
        g[i].translation = Vector3Add(
            g[p].translation,
            Vector3RotateByQuaternion(Vector3Multiply(l[i].translation, g[p].scale), g[p].rotation));
        g[i].rotation = QuaternionNormalize(QuaternionMultiply(g[p].rotation, l[i].rotation));
        g[i].scale = Vector3Multiply(g[p].scale, l[i].scale);
    }
}
Transform RigTransformBlend(Transform a, Transform b, float u)
{
    if (!(u > 0.0f))
        u = 0.0f;
    else if (u > 1.0f)
        u = 1.0f;
    return (Transform){Vector3Lerp(a.translation, b.translation, u),
                       QuaternionSlerp(a.rotation, b.rotation, u), Vector3Lerp(a.scale, b.scale, u)};
}
void RigSkinMatrices(const CoreSkeleton *r, const Transform *g, Matrix *out)
{
    for (int i = 0; i < r->count; i++)
        out[i] = MatrixMultiply(r->inverseBind[i], TransformMatrix(g[i]));
}
void RigBoneFix(const CoreSkeleton *r, Transform *g, int bone, Quaternion correction)
{
    if (!r || !g || bone < 0 || bone >= r->count)
        return;
    Vector3 pivot = g[bone].translation;
    correction = QuaternionNormalize(correction);
    uint64_t mask = r->descendants[bone];
    while (mask != UINT64_C(0))
    {
        int i = SkeletonCtz64(mask);
        mask &= mask - UINT64_C(1);
        if (i >= r->count)
            break;
        g[i].translation = Vector3Add(
            pivot, Vector3RotateByQuaternion(Vector3Subtract(g[i].translation, pivot), correction));
        g[i].rotation = QuaternionNormalize(QuaternionMultiply(correction, g[i].rotation));
    }
}
void RigBoneLook(const CoreSkeleton *r, Transform *g, int bone, float yaw, float pitch, Vector3 up,
                 Vector3 side)
{
    RigBoneFix(r, g, bone,
               QuaternionMultiply(QuaternionFromAxisAngle(up, yaw), QuaternionFromAxisAngle(side, pitch)));
}
void RigBoneHide(const CoreSkeleton *r, Transform *g, int bone)
{
    if (!r || !g || bone < 0 || bone >= r->count)
        return;
    Vector3 pivot = g[bone].translation;
    uint64_t mask = r->descendants[bone];
    while (mask != UINT64_C(0))
    {
        int i = SkeletonCtz64(mask);
        mask &= mask - UINT64_C(1);
        if (i >= r->count)
            break;
        g[i].translation = pivot;
        g[i].scale = (Vector3){0};
    }
}
