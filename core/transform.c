/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
#include "transform.h"
#include <math.h>

static bool Vec2Finite(Vector2 v)
{
    return isfinite(v.x) && isfinite(v.y);
}

static bool Vec3Finite(Vector3 v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool QuatFinite(Quaternion q)
{
    return isfinite(q.x) && isfinite(q.y) && isfinite(q.z) && isfinite(q.w);
}

Transform TransformIdentity(void)
{
    return (Transform){.rotation = {0, 0, 0, 1}, .scale = {1, 1, 1}};
}

Vector3 TransformDirection(Transform t, Vector3 direction)
{
    return Vector3RotateByQuaternion(direction, t.rotation);
}

Vector3 TransformInverseDirection(Transform t, Vector3 direction)
{
    return Vector3RotateByQuaternion(direction, QuaternionInvert(t.rotation));
}

void TransformMoveLocal(Transform *t, Vector3 displacement)
{
    if (!t || !Vec3Finite(displacement) || !Vec3Finite(t->translation) || !QuatFinite(t->rotation))
        return;
    t->translation = Vector3Add(t->translation, TransformDirection(*t, displacement));
}

void TransformMoveWorld(Transform *t, Vector3 displacement)
{
    if (!t || !Vec3Finite(displacement) || !Vec3Finite(t->translation))
        return;
    t->translation = Vector3Add(t->translation, displacement);
}

void TransformRotateLocal(Transform *t, Vector3 axis, float radians)
{
    if (!t || !Vec3Finite(axis) || !isfinite(radians) || !QuatFinite(t->rotation) ||
        Vector3LengthSqr(axis) == 0)
        return;
    Quaternion turn = QuaternionFromAxisAngle(axis, radians);
    t->rotation = QuaternionNormalize(QuaternionMultiply(t->rotation, turn));
}

void TransformRotateWorld(Transform *t, Vector3 axis, float radians)
{
    if (!t || !Vec3Finite(axis) || !isfinite(radians) || !QuatFinite(t->rotation) ||
        Vector3LengthSqr(axis) == 0)
        return;
    Quaternion turn = QuaternionFromAxisAngle(axis, radians);
    t->rotation = QuaternionNormalize(QuaternionMultiply(turn, t->rotation));
}

Vector3 TransformForward(Transform t) { return TransformDirection(t, (Vector3){0, 0, 1}); }
// Right-handed with +Z forward and +Y up puts the object's right on -X, which is also the way
// FpsCamera strafes at yaw zero.
Vector3 TransformRight(Transform t) { return TransformDirection(t, (Vector3){-1, 0, 0}); }
Vector3 TransformUp(Transform t) { return TransformDirection(t, (Vector3){0, 1, 0}); }

Vector3 TransformPoint(Transform t, Vector3 point)
{
    return Vector3Add(t.translation, TransformDirection(t, Vector3Multiply(point, t.scale)));
}

bool TransformInversePoint(Transform t, Vector3 point, Vector3 *localPoint)
{
    if (!localPoint || !Vec3Finite(point) || !Vec3Finite(t.translation) ||
        !Vec3Finite(t.scale) || !QuatFinite(t.rotation) ||
        t.scale.x == 0 || t.scale.y == 0 || t.scale.z == 0)
        return false;
    *localPoint =
        Vector3Divide(TransformInverseDirection(t, Vector3Subtract(point, t.translation)), t.scale);
    return true;
}

Matrix TransformMatrix(Transform t)
{
    if (!Vec3Finite(t.translation) || !Vec3Finite(t.scale) || !QuatFinite(t.rotation))
        return MatrixIdentity();

    float qx = t.rotation.x;
    float qy = t.rotation.y;
    float qz = t.rotation.z;
    float qw = t.rotation.w;
    float len2 = qx * qx + qy * qy + qz * qz + qw * qw;
    if (len2 > 0.0f)
    {
        float inv = 1.0f / sqrtf(len2);
        qx *= inv;
        qy *= inv;
        qz *= inv;
        qw *= inv;
    }
    else
    {
        qx = 0.0f;
        qy = 0.0f;
        qz = 0.0f;
        qw = 1.0f;
    }

    float x2 = qx + qx;
    float y2 = qy + qy;
    float z2 = qz + qz;
    float xx = qx * x2;
    float yy = qy * y2;
    float zz = qz * z2;
    float xy = qx * y2;
    float xz = qx * z2;
    float yz = qy * z2;
    float wx = qw * x2;
    float wy = qw * y2;
    float wz = qw * z2;

    float sx = t.scale.x;
    float sy = t.scale.y;
    float sz = t.scale.z;

    return (Matrix){
        (1.0f - (yy + zz)) * sx, (xy - wz) * sy,          (xz + wy) * sz,          t.translation.x,
        (xy + wz) * sx,          (1.0f - (xx + zz)) * sy, (yz - wx) * sz,          t.translation.y,
        (xz - wy) * sx,          (yz + wx) * sy,          (1.0f - (xx + yy)) * sz, t.translation.z,
        0.0f,                    0.0f,                    0.0f,                    1.0f
    };
}

bool TransformLookAt(Transform *t, Vector3 target, Vector3 up)
{
    if (!t || !Vec3Finite(target) || !Vec3Finite(up) || !Vec3Finite(t->translation))
        return false;
    Vector3 direction = Vector3Subtract(target, t->translation);
    if (Vector3LengthSqr(direction) == 0 || Vector3LengthSqr(up) == 0)
        return false;
    direction = Vector3Normalize(direction);
    up = Vector3Normalize(up);
    if (Vector3LengthSqr(Vector3CrossProduct(direction, up)) < 1e-12f)
        return false;
    // Columns are where the local axes end up: local +Z on the target, local +Y as close to the
    // given up as the direction allows.
    Vector3 x = Vector3Normalize(Vector3CrossProduct(up, direction));
    Vector3 y = Vector3CrossProduct(direction, x);
    Matrix basis = {x.x, y.x, direction.x, 0, x.y, y.y, direction.y, 0,
                    x.z, y.z, direction.z, 0, 0,   0,   0,           1};
    t->rotation = QuaternionNormalize(QuaternionFromMatrix(basis));
    return true;
}

Transform2D Transform2DIdentity(void) { return (Transform2D){.scale = {1, 1}}; }

Vector2 Transform2DDirection(Transform2D t, Vector2 direction)
{
    return Vector2Rotate(direction, t.rotation);
}

Vector2 Transform2DInverseDirection(Transform2D t, Vector2 direction)
{
    return Vector2Rotate(direction, -t.rotation);
}

void Transform2DMoveLocal(Transform2D *t, Vector2 displacement)
{
    if (!t || !Vec2Finite(displacement) || !Vec2Finite(t->translation) || !isfinite(t->rotation))
        return;
    t->translation = Vector2Add(t->translation, Transform2DDirection(*t, displacement));
}

void Transform2DMoveWorld(Transform2D *t, Vector2 displacement)
{
    if (!t || !Vec2Finite(displacement) || !Vec2Finite(t->translation))
        return;
    t->translation = Vector2Add(t->translation, displacement);
}

void Transform2DRotate(Transform2D *t, float radians)
{
    if (!t || !isfinite(radians) || !isfinite(t->rotation))
        return;
    t->rotation = Wrap(t->rotation + radians, -PI, PI);
}

Vector2 Transform2DPoint(Transform2D t, Vector2 point)
{
    return Vector2Add(t.translation, Transform2DDirection(t, Vector2Multiply(point, t.scale)));
}

bool Transform2DInversePoint(Transform2D t, Vector2 point, Vector2 *localPoint)
{
    if (!localPoint || !Vec2Finite(point) || !Vec2Finite(t.translation) ||
        !Vec2Finite(t.scale) || !isfinite(t.rotation) ||
        t.scale.x == 0 || t.scale.y == 0)
        return false;
    *localPoint = Vector2Divide(
        Transform2DInverseDirection(t, Vector2Subtract(point, t.translation)), t.scale);
    return true;
}

Matrix Transform2DMatrix(Transform2D t)
{
    if (!Vec2Finite(t.translation) || !Vec2Finite(t.scale) || !isfinite(t.rotation))
        return MatrixIdentity();
    return MatrixMultiply(
        MatrixMultiply(MatrixScale(t.scale.x, t.scale.y, 1), MatrixRotateZ(t.rotation)),
        MatrixTranslate(t.translation.x, t.translation.y, 0));
}

bool Transform2DLookAt(Transform2D *t, Vector2 target)
{
    if (!t || !Vec2Finite(target) || !Vec2Finite(t->translation))
        return false;
    Vector2 direction = Vector2Subtract(target, t->translation);
    if (Vector2LengthSqr(direction) == 0)
        return false;
    t->rotation = atan2f(direction.y, direction.x);
    return true;
}

float MoveTowards(float current, float target, float maxDistance)
{
    if (!isfinite(current) || !isfinite(target) || !isfinite(maxDistance) || maxDistance <= 0)
        return current;
    float delta = target - current;
    if (fabsf(delta) <= maxDistance)
        return target;
    return current + copysignf(maxDistance, delta);
}

float AngleDelta(float from, float to)
{
    if (!isfinite(from) || !isfinite(to))
        return 0.0f;
    return Wrap(to - from, -PI, PI);
}

float AngleMoveTowards(float current, float target, float maxRadians)
{
    if (!isfinite(current) || !isfinite(target) || !isfinite(maxRadians) || maxRadians <= 0)
        return current;
    float delta = AngleDelta(current, target);
    return current + MoveTowards(0, delta, maxRadians);
}

Quaternion QuaternionRotateTowards(Quaternion current, Quaternion target, float maxRadians)
{
    if (!QuatFinite(current) || !QuatFinite(target) || !isfinite(maxRadians) || maxRadians <= 0)
        return current;
    current = QuaternionNormalize(current);
    target = QuaternionNormalize(target);
    float dot = fabsf(current.x * target.x + current.y * target.y + current.z * target.z +
                      current.w * target.w);
    float angle = 2 * acosf(Clamp(dot, 0, 1));
    if (angle <= maxRadians)
        return target;
    return QuaternionNormalize(QuaternionSlerp(current, target, maxRadians / angle));
}
