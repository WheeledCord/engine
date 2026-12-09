/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "animation.h"
#include "capabilities.h"
#include "playback.h"
#include "raymath.h"
#include "rlgl.h"
#include <math.h>
#include <stdint.h>
#include <string.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
static bool ClipValid(const Actor *a, int i)
{
    return i >= 0 && i < a->clipCount;
}
static bool FrameLocal(Actor *a, int clip, int frame, Transform *out)
{
    const ModelAnimation *anim = a->clips[clip].animation;
    if (frame < 0 || frame >= anim->frameCount)
        return false;
    /* Sample's first/second frames, the blend target and ActorPoseFrames revisit the same few
       frames constantly; a hit skips the whole RigToLocal conversion. The key borrows the
       immutable clip's animation pointer, so a value-copied Actor's memo stays correct. */
    for (int s = 0; s < 2; s++)
        if (a->memo[s].valid && a->memo[s].anim == anim && a->memo[s].frame == frame)
        {
            memcpy(out, a->memo[s].local, sizeof a->memo[s].local);
            return true;
        }
    if (!RigToLocal(&a->skeleton, anim->framePoses[frame], out))
        return false;
    /* Frame parity evicts: adjacent frames (the usual sample pair) land in different slots. */
    ActorPoseMemo *slot = &a->memo[frame & 1];
    slot->anim = anim;
    slot->frame = frame;
    memcpy(slot->local, out, sizeof slot->local);
    slot->valid = true;
    return true;
}
static void Sample(Actor *a, Transform *out)
{
    const ModelAnimation *anim = a->clips[a->clip].animation;
    int first, second;
    float between;
    CoreClipBlend((CoreClip){anim->frameCount, a->clips[a->clip].fps, a->loop}, a->time, &first,
                  &second, &between);
    Transform x[CORE_BONE_CAPACITY], y[CORE_BONE_CAPACITY];
    /* A failed conversion leaves its stack Transforms uninitialized: keep the previous pose
       rather than blending garbage into it. */
    if (!FrameLocal(a, a->clip, first, x) || !FrameLocal(a, a->clip, second, y))
        return;
    for (int b = 0; b < a->skeleton.count; b++)
        out[b] = RigTransformBlend(x[b], y[b], between);
}
bool ActorInit(Actor *a, Model *model, const ActorClip *clips, int count)
{
    *a = (Actor){0};
    if (!model || !clips || count < 1 ||
        !RigInit(&a->skeleton, model->bones, model->bindPose, model->boneCount))
        return false;
    a->model = model;
    a->clips = clips;
    a->clipCount = count;
    for (int i = 0; i < count; i++)
    {
        const ModelAnimation *anim = clips[i].animation;
        if (!anim || !isfinite(clips[i].fps) || clips[i].fps <= 0 || anim->frameCount < 1 ||
            !anim->framePoses || !IsModelAnimationValid(*model, *anim))
        {
            TraceLog(LOG_ERROR, "Animation %d requires a matching skeleton and explicit positive FPS", i);
            return false;
        }
        Transform local[CORE_BONE_CAPACITY];
        for (int f = 0; f < anim->frameCount; f++)
            if (!anim->framePoses[f] || !RigToLocal(&a->skeleton, anim->framePoses[f], local))
            {
                TraceLog(LOG_ERROR, "Animation %d frame %d has a singular parent scale", i, f);
                return false;
            }
    }
    for (int i = 0; i < model->meshCount; i++)
    {
        Mesh m = model->meshes[i];
        if (m.boneCount == 0)
            continue;
        bool has_cpu_skin = (m.boneIds != NULL && m.boneWeights != NULL);
        bool has_gpu_skin = (m.boneMatrices != NULL && m.vboId != NULL && m.vboId[7] != 0 && m.vboId[8] != 0);
        if (m.boneCount != model->boneCount || !has_cpu_skin)
        {
            TraceLog(LOG_ERROR, "Mesh %d lacks required skinning buffers", i);
            return false;
        }
        if (!has_gpu_skin)
            a->cpuSkinning = true;
        for (int v = 0; v < m.vertexCount; v++)
            for (int k = 0; k < 4; k++)
                if (m.boneIds[v * 4 + k] >= model->boneCount)
                {
                    TraceLog(LOG_ERROR, "Mesh %d has an out-of-range bone ID", i);
                    return false;
                }
    }
    if (CorePreferCpuSkinning())
        a->cpuSkinning = true;
    a->aim = (ActorAim){NULL, 0, {0, 1, 0}, {1, 0, 0}, 75 * DEG2RAD, 45 * DEG2RAD, 7};
    return ActorPlay(a, 0, true);
}
int ActorBone(const Actor *a, const char *name)
{
    if (!name)
        return -1;
    for (int i = 0; i < a->skeleton.count; i++)
        if (!strncmp(a->skeleton.bones[i].name, name, sizeof a->skeleton.bones[i].name))
            return i;
    return -1;
}
bool ActorPlay(Actor *a, int clip, bool loop)
{
    if (!ClipValid(a, clip))
        return false;
    a->clip = clip;
    a->loop = loop;
    a->time = 0;
    a->blending = false;
    a->holding = false;
    Sample(a, a->current);
    memcpy(a->previous, a->current, sizeof a->current);
    return true;
}
bool ActorAnimDone(const Actor *a)
{
    return a->clipCount == 0 ||
           (!a->loop && !a->blending &&
            (a->holding || a->time * a->clips[a->clip].fps >= a->clips[a->clip].animation->frameCount - 1));
}
bool ActorBlendToIdle(Actor *a, int clip, int frame, float duration)
{
    if (!ClipValid(a, clip) || frame < 0 || frame >= a->clips[clip].animation->frameCount ||
        !isfinite(duration) || duration < 0)
        return false;
    memcpy(a->blendFrom, a->current, sizeof a->current);
    a->blendClip = clip;
    a->blendFrame = frame;
    a->blendTime = 0;
    a->blendDuration = duration;
    a->blending = true;
    a->holding = false;
    return true;
}
bool ActorPoseFrames(Actor *a, int clip, int fA, int fB, float u)
{
    Transform x[CORE_BONE_CAPACITY], y[CORE_BONE_CAPACITY];
    if (!ClipValid(a, clip) || !FrameLocal(a, clip, fA, x) || !FrameLocal(a, clip, fB, y))
        return false;
    memcpy(a->previous, a->current, sizeof a->current);
    for (int b = 0; b < a->skeleton.count; b++)
        a->current[b] = RigTransformBlend(x[b], y[b], u);
    return true;
}
void ActorUpdate(Actor *a, float dt)
{
    if (dt < 0 || !isfinite(dt))
        return;
    memcpy(a->previous, a->current, sizeof a->current);
    a->previousYaw = a->lookYaw;
    a->previousPitch = a->lookPitch;
    float response = a->aim.response > 0 ? 1 - expf(-a->aim.response * dt) : 1;
    a->lookYaw += (a->targetYaw - a->lookYaw) * response;
    a->lookPitch += (a->targetPitch - a->lookPitch) * response;
    if (a->blending)
    {
        a->blendTime += dt;
        float u = a->blendDuration > 0 ? Clamp(a->blendTime / a->blendDuration, 0, 1) : 1;
        Transform target[CORE_BONE_CAPACITY];
        /* A failed conversion would blend uninitialized stack into the pose: abort the blend
           and hold the current pose instead. */
        if (!FrameLocal(a, a->blendClip, a->blendFrame, target))
        {
            a->blending = false;
            return;
        }
        for (int b = 0; b < a->skeleton.count; b++)
            a->current[b] = RigTransformBlend(a->blendFrom[b], target[b], u);
        if (u >= 1)
        {
            a->blending = false;
            a->clip = a->blendClip;
            a->time = (double)a->blendFrame / a->clips[a->clip].fps;
            a->loop = false;
            a->holding = true;
        }
    }
    else if (!a->holding)
    {
        a->time += dt;
        Sample(a, a->current);
    }
}
void ActorLookAt(Actor *a, Vector3 from, Vector3 target, float yaw)
{
    Vector3 d = Vector3Subtract(target, from);
    float wanted = atan2f(d.x, d.z) - yaw;
    wanted = atan2f(sinf(wanted), cosf(wanted));
    a->targetYaw = Clamp(wanted, -a->aim.maxYaw, a->aim.maxYaw);
    a->targetPitch = Clamp(-atan2f(d.y, sqrtf(d.x * d.x + d.z * d.z)), -a->aim.maxPitch, a->aim.maxPitch);
    if (a->aim.response <= 0)
    {
        // No response means no ActorUpdate ever runs between poses of a shared actor, so a look
        // set for this draw must take effect immediately rather than waiting for a lerp that
        // never happens.
        a->lookYaw = a->previousYaw = a->targetYaw;
        a->lookPitch = a->previousPitch = a->targetPitch;
    }
}
void ActorUploadPose(Actor *a, float alpha)
{
    alpha = Clamp(alpha, 0, 1);
    for (int b = 0; b < a->skeleton.count; b++)
        a->renderLocal[b] = RigTransformBlend(a->previous[b], a->current[b], alpha);
    RigToGlobal(&a->skeleton, a->renderLocal, a->renderGlobal);
    for (int b = 0; b < a->skeleton.count; b++)
        if (a->corrected[b])
            RigBoneFix(&a->skeleton, a->renderGlobal, b, a->corrections[b]);
    float yaw = Lerp(a->previousYaw, a->lookYaw, alpha), pitch = Lerp(a->previousPitch, a->lookPitch, alpha);
    for (int j = 0; j < a->aim.count; j++)
    {
        ActorAimJoint joint = a->aim.joints[j];
        RigBoneLook(&a->skeleton, a->renderGlobal, joint.bone, yaw * joint.weight, pitch * joint.weight,
                    a->aim.up, a->aim.side);
    }
    /* Collapse after rotations, so later aim layers cannot separate a collapsed chain. */
    for (int b = 0; b < a->skeleton.count; b++)
        if (a->hidden[b])
            RigBoneHide(&a->skeleton, a->renderGlobal, b);
    RigSkinMatrices(&a->skeleton, a->renderGlobal, a->matrices);
    for (int i = 0; i < a->model->meshCount; i++)
    {
        Mesh *mesh = &a->model->meshes[i];
        if (a->cpuSkinning && mesh->boneCount > 0 && mesh->boneIds && mesh->boneWeights)
        {
            /* Set boneMatrices to identity so even if a GPU skinning.vs shader remains bound on the
               material, DrawMesh will never double-skin the already-CPU-skinned VBO positions. */
            if (mesh->boneMatrices)
            {
                Matrix ident = MatrixIdentity();
                for (int b = 0; b < a->skeleton.count; b++)
                    mesh->boneMatrices[b] = ident;
            }
            ActorSkinMeshCpu(mesh, a->matrices, a->skeleton.count);
            a->cpuStreamed = true;
        }
        else
        {
            /* Only restore bind-pose VBOs/animVertices if this Actor previously ran CPU skinning;
               never MemFree animVertices here because raylib's loaders pre-allocate it and
               UnloadMesh owns its lifetime. */
            if (a->cpuStreamed && mesh->vertices)
            {
                size_t vbytes = (size_t)mesh->vertexCount * 3u * sizeof(float);
                if (mesh->animVertices)
                    memcpy(mesh->animVertices, mesh->vertices, vbytes);
                if (mesh->animNormals && mesh->normals)
                    memcpy(mesh->animNormals, mesh->normals, vbytes);
                if (mesh->vboId && mesh->vboId[0])
                    rlUpdateVertexBuffer(mesh->vboId[0], mesh->vertices, (int)vbytes, 0);
                if (mesh->vboId && mesh->vboId[2] && mesh->normals)
                    rlUpdateVertexBuffer(mesh->vboId[2], mesh->normals, (int)vbytes, 0);
            }
            if (mesh->boneMatrices)
                memcpy(mesh->boneMatrices, a->matrices, sizeof(Matrix) * (size_t)a->skeleton.count);
        }
    }
    if (!a->cpuSkinning)
        a->cpuStreamed = false;
}

void ActorSetCpuSkinning(Actor *a, bool enabled)
{
    if (a)
        a->cpuSkinning = enabled;
}

void ActorSkinMeshCpu(const Mesh *m, const Matrix *boneMatrices, int boneCount)
{
    if (!m || !boneMatrices || boneCount <= 0 || m->vertexCount <= 0 || !m->vertices ||
        !m->boneIds || !m->boneWeights)
        return;

    Mesh *mut = (Mesh *)(uintptr_t)m;
    if (!mut->animVertices)
    {
        mut->animVertices = (float *)MemAlloc((unsigned int)((size_t)mut->vertexCount * 3u * sizeof(float)));
        if (!mut->animVertices)
            return;
    }
    if (mut->normals && !mut->animNormals)
    {
        mut->animNormals = (float *)MemAlloc((unsigned int)((size_t)mut->vertexCount * 3u * sizeof(float)));
        if (!mut->animNormals)
            return;
    }

    const float *src_v = mut->vertices;
    const float *src_n = mut->normals;
    float *dst_v = mut->animVertices;
    float *dst_n = mut->animNormals;
    const unsigned char *ids = mut->boneIds;
    const float *weights = mut->boneWeights;
    int vcount = mut->vertexCount;

    for (int v = 0; v < vcount; v++)
    {
        int i0 = ids[v * 4 + 0];
        int i1 = ids[v * 4 + 1];
        int i2 = ids[v * 4 + 2];
        int i3 = ids[v * 4 + 3];
        float w0 = weights[v * 4 + 0];
        float w1 = weights[v * 4 + 1];
        float w2 = weights[v * 4 + 2];
        float w3 = weights[v * 4 + 3];

        if (i0 >= boneCount) { i0 = 0; w0 = 0.0f; }
        if (i1 >= boneCount) { i1 = 0; w1 = 0.0f; }
        if (i2 >= boneCount) { i2 = 0; w2 = 0.0f; }
        if (i3 >= boneCount) { i3 = 0; w3 = 0.0f; }

        const float *vp = src_v + (size_t)v * 3u;
        float *vo = dst_v + (size_t)v * 3u;

#if defined(__SSE2__)
        const Matrix *m0 = &boneMatrices[i0];
        __m128 w0v = _mm_set1_ps(w0);
        __m128 r0 = _mm_mul_ps(_mm_loadu_ps(&m0->m0), w0v);
        __m128 r1 = _mm_mul_ps(_mm_loadu_ps(&m0->m1), w0v);
        __m128 r2 = _mm_mul_ps(_mm_loadu_ps(&m0->m2), w0v);
        if (w1 != 0.0f)
        {
            const Matrix *m1 = &boneMatrices[i1];
            __m128 w1v = _mm_set1_ps(w1);
            r0 = _mm_add_ps(r0, _mm_mul_ps(_mm_loadu_ps(&m1->m0), w1v));
            r1 = _mm_add_ps(r1, _mm_mul_ps(_mm_loadu_ps(&m1->m1), w1v));
            r2 = _mm_add_ps(r2, _mm_mul_ps(_mm_loadu_ps(&m1->m2), w1v));
        }
        if (w2 != 0.0f)
        {
            const Matrix *m2 = &boneMatrices[i2];
            __m128 w2v = _mm_set1_ps(w2);
            r0 = _mm_add_ps(r0, _mm_mul_ps(_mm_loadu_ps(&m2->m0), w2v));
            r1 = _mm_add_ps(r1, _mm_mul_ps(_mm_loadu_ps(&m2->m1), w2v));
            r2 = _mm_add_ps(r2, _mm_mul_ps(_mm_loadu_ps(&m2->m2), w2v));
        }
        if (w3 != 0.0f)
        {
            const Matrix *m3 = &boneMatrices[i3];
            __m128 w3v = _mm_set1_ps(w3);
            r0 = _mm_add_ps(r0, _mm_mul_ps(_mm_loadu_ps(&m3->m0), w3v));
            r1 = _mm_add_ps(r1, _mm_mul_ps(_mm_loadu_ps(&m3->m1), w3v));
            r2 = _mm_add_ps(r2, _mm_mul_ps(_mm_loadu_ps(&m3->m2), w3v));
        }
        __m128 r3 = _mm_setzero_ps();
        _MM_TRANSPOSE4_PS(r0, r1, r2, r3);

        __m128 px = _mm_set1_ps(vp[0]);
        __m128 py = _mm_set1_ps(vp[1]);
        __m128 pz = _mm_set1_ps(vp[2]);
        __m128 pos = _mm_add_ps(_mm_add_ps(_mm_mul_ps(r0, px), _mm_mul_ps(r1, py)),
                                _mm_add_ps(_mm_mul_ps(r2, pz), r3));
        float ptmp[4];
        _mm_storeu_ps(ptmp, pos);
        vo[0] = ptmp[0];
        vo[1] = ptmp[1];
        vo[2] = ptmp[2];

        if (src_n && dst_n)
        {
            const float *np = src_n + (size_t)v * 3u;
            float *no = dst_n + (size_t)v * 3u;
            __m128 nx = _mm_set1_ps(np[0]);
            __m128 ny = _mm_set1_ps(np[1]);
            __m128 nz = _mm_set1_ps(np[2]);
            __m128 nrm = _mm_add_ps(_mm_mul_ps(r0, nx),
                                    _mm_add_ps(_mm_mul_ps(r1, ny), _mm_mul_ps(r2, nz)));
            float ntmp[4];
            _mm_storeu_ps(ntmp, nrm);
            no[0] = ntmp[0];
            no[1] = ntmp[1];
            no[2] = ntmp[2];
        }
#else
        const Matrix *m0 = &boneMatrices[i0];
        float b0 = m0->m0 * w0, b4 = m0->m4 * w0, b8 = m0->m8 * w0, b12 = m0->m12 * w0;
        float b1 = m0->m1 * w0, b5 = m0->m5 * w0, b9 = m0->m9 * w0, b13 = m0->m13 * w0;
        float b2 = m0->m2 * w0, b6 = m0->m6 * w0, b10 = m0->m10 * w0, b14 = m0->m14 * w0;
        if (w1 != 0.0f)
        {
            const Matrix *m1 = &boneMatrices[i1];
            b0 += m1->m0 * w1; b4 += m1->m4 * w1; b8 += m1->m8 * w1; b12 += m1->m12 * w1;
            b1 += m1->m1 * w1; b5 += m1->m5 * w1; b9 += m1->m9 * w1; b13 += m1->m13 * w1;
            b2 += m1->m2 * w1; b6 += m1->m6 * w1; b10 += m1->m10 * w1; b14 += m1->m14 * w1;
        }
        if (w2 != 0.0f)
        {
            const Matrix *m2 = &boneMatrices[i2];
            b0 += m2->m0 * w2; b4 += m2->m4 * w2; b8 += m2->m8 * w2; b12 += m2->m12 * w2;
            b1 += m2->m1 * w2; b5 += m2->m5 * w2; b9 += m2->m9 * w2; b13 += m2->m13 * w2;
            b2 += m2->m2 * w2; b6 += m2->m6 * w2; b10 += m2->m10 * w2; b14 += m2->m14 * w2;
        }
        if (w3 != 0.0f)
        {
            const Matrix *m3 = &boneMatrices[i3];
            b0 += m3->m0 * w3; b4 += m3->m4 * w3; b8 += m3->m8 * w3; b12 += m3->m12 * w3;
            b1 += m3->m1 * w3; b5 += m3->m5 * w3; b9 += m3->m9 * w3; b13 += m3->m13 * w3;
            b2 += m3->m2 * w3; b6 += m3->m6 * w3; b10 += m3->m10 * w3; b14 += m3->m14 * w3;
        }
        vo[0] = b0 * vp[0] + b4 * vp[1] + b8 * vp[2] + b12;
        vo[1] = b1 * vp[0] + b5 * vp[1] + b9 * vp[2] + b13;
        vo[2] = b2 * vp[0] + b6 * vp[1] + b10 * vp[2] + b14;

        if (src_n && dst_n)
        {
            const float *np = src_n + (size_t)v * 3u;
            float *no = dst_n + (size_t)v * 3u;
            no[0] = b0 * np[0] + b4 * np[1] + b8 * np[2];
            no[1] = b1 * np[0] + b5 * np[1] + b9 * np[2];
            no[2] = b2 * np[0] + b6 * np[1] + b10 * np[2];
        }
#endif
    }

    if (mut->vboId && mut->vboId[0])
        rlUpdateVertexBuffer(mut->vboId[0], mut->animVertices, mut->vertexCount * 3 * (int)sizeof(float), 0);
    if (mut->vboId && mut->vboId[2] && mut->animNormals)
        rlUpdateVertexBuffer(mut->vboId[2], mut->animNormals, mut->vertexCount * 3 * (int)sizeof(float), 0);
}
Matrix ActorMatLerp(Matrix a, Matrix b, float u)
{
    Matrix r;
#define COMPONENT(n) r.m##n = a.m##n + (b.m##n - a.m##n) * u
    COMPONENT(0);
    COMPONENT(1);
    COMPONENT(2);
    COMPONENT(3);
    COMPONENT(4);
    COMPONENT(5);
    COMPONENT(6);
    COMPONENT(7);
    COMPONENT(8);
    COMPONENT(9);
    COMPONENT(10);
    COMPONENT(11);
    COMPONENT(12);
    COMPONENT(13);
    COMPONENT(14);
    COMPONENT(15);
#undef COMPONENT
    return r;
}
