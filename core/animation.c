/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "animation.h"
#include "capabilities.h"
#include "core/trench_verified.h"
#include "external/glad.h"
#include "playback.h"
#include "raymath.h"
#include "rlgl.h"
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

enum
{
    CPU_DIRTIED_VBO_CAP = 64
};

static unsigned int s_cpuDirtiedVbos[CPU_DIRTIED_VBO_CAP];
static size_t s_cpuDirtiedVboNext;

static void MarkVboCpuDirtied(unsigned int vbo0)
{
    if (!vbo0)
        return;
    for (size_t i = 0; i < CPU_DIRTIED_VBO_CAP; i++)
    {
        if (s_cpuDirtiedVbos[i] == vbo0)
            return;
    }
    for (size_t i = 0; i < CPU_DIRTIED_VBO_CAP; i++)
    {
        if (s_cpuDirtiedVbos[i] == 0u)
        {
            s_cpuDirtiedVbos[i] = vbo0;
            return;
        }
    }
    s_cpuDirtiedVbos[s_cpuDirtiedVboNext] = vbo0;
    s_cpuDirtiedVboNext = (s_cpuDirtiedVboNext + 1u) % CPU_DIRTIED_VBO_CAP;
}

static bool IsVboCpuDirtied(unsigned int vbo0)
{
    if (!vbo0)
        return false;
    for (size_t i = 0; i < CPU_DIRTIED_VBO_CAP; i++)
    {
        if (s_cpuDirtiedVbos[i] == vbo0)
            return true;
    }
    return false;
}

static void ClearVboCpuDirtied(unsigned int vbo0)
{
    if (!vbo0)
        return;
    for (size_t i = 0; i < CPU_DIRTIED_VBO_CAP; i++)
    {
        if (s_cpuDirtiedVbos[i] == vbo0)
            s_cpuDirtiedVbos[i] = 0u;
    }
}

static void StreamOrphanVbo(unsigned int vboId, const void *data, size_t bytes)
{
    if (!vboId || !data || bytes == 0u || bytes > (size_t)INT_MAX)
        return;
    if (glad_glBindBuffer && glad_glBufferData && glad_glBufferSubData)
    {
        glBindBuffer(GL_ARRAY_BUFFER, vboId);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, NULL, GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)bytes, data);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
    }
    else
    {
        rlUpdateVertexBuffer(vboId, data, (int)bytes, 0);
    }
}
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
    if (!a)
        return false;
    *a = (Actor){0};
    if (!model || !clips || count < 1 ||
        !RigInit(&a->skeleton, model->bones, model->bindPose, model->boneCount))
    {
        *a = (Actor){0};
        return false;
    }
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
            *a = (Actor){0};
            return false;
        }
        Transform local[CORE_BONE_CAPACITY];
        for (int f = 0; f < anim->frameCount; f++)
            if (!anim->framePoses[f] || !RigToLocal(&a->skeleton, anim->framePoses[f], local))
            {
                TraceLog(LOG_ERROR, "Animation %d frame %d has a singular parent scale", i, f);
                *a = (Actor){0};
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
            *a = (Actor){0};
            return false;
        }
        if (!has_gpu_skin)
            a->cpuSkinning = true;
        for (int v = 0; v < m.vertexCount; v++)
            for (int k = 0; k < 4; k++)
                if (m.boneIds[v * 4 + k] >= model->boneCount)
                {
                    TraceLog(LOG_ERROR, "Mesh %d has an out-of-range bone ID", i);
                    *a = (Actor){0};
                    return false;
                }
    }
    if (CorePreferCpuSkinning())
        a->cpuSkinning = true;
    a->aim = (ActorAim){NULL, 0, {0, 1, 0}, {1, 0, 0}, 75 * DEG2RAD, 45 * DEG2RAD, 7};
    if (!ActorPlay(a, 0, true))
    {
        *a = (Actor){0};
        return false;
    }
    return true;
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
            /* Restore bind-pose VBOs/animVertices if this Actor or any sibling CPU-skinned Actor
               previously streamed posed vertices into this shared mesh VBO. Never MemFree
               animVertices here because raylib's loaders pre-allocate it and UnloadMesh owns it. */
            unsigned int vbo0 = (mesh->vboId != NULL) ? mesh->vboId[0] : 0u;
            if ((a->cpuStreamed || IsVboCpuDirtied(vbo0)) && mesh->vertices &&
                mesh->vertexCount > 0 &&
                (size_t)mesh->vertexCount <= (size_t)INT_MAX / (3u * sizeof(float)))
            {
                size_t vbytes = (size_t)mesh->vertexCount * 3u * sizeof(float);
                if (mesh->animVertices)
                    memcpy(mesh->animVertices, mesh->vertices, vbytes);
                if (mesh->animNormals && mesh->normals)
                    memcpy(mesh->animNormals, mesh->normals, vbytes);
                if (vbo0)
                {
                    StreamOrphanVbo(vbo0, mesh->vertices, vbytes);
                    ClearVboCpuDirtied(vbo0);
                }
                if (mesh->vboId && mesh->vboId[2] && mesh->normals)
                    StreamOrphanVbo(mesh->vboId[2], mesh->normals, vbytes);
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

#if defined(__SSE2__)
static inline void StoreVec3Sse2(float *dst, __m128 vec, bool is_last)
{
    if (!is_last)
    {
        _mm_storeu_ps(dst, vec);
    }
    else
    {
        _mm_store_ss(dst + 0, vec);
        _mm_store_ss(dst + 1, _mm_shuffle_ps(vec, vec, _MM_SHUFFLE(1, 1, 1, 1)));
        _mm_store_ss(dst + 2, _mm_movehl_ps(vec, vec));
    }
}
#endif

void ActorSkinMeshCpu(const Mesh *m, const Matrix *boneMatrices, int boneCount)
{
    if (!m || !boneMatrices || boneCount <= 0 || m->vertexCount <= 0 || !m->vertices ||
        !m->boneIds || !m->boneWeights)
        return;

    if ((size_t)m->vertexCount > (size_t)INT_MAX / (3u * sizeof(float)))
        return;
    size_t vbytes = (size_t)m->vertexCount * 3u * sizeof(float);

    Mesh *mut = (Mesh *)(uintptr_t)m;
    if (!mut->animVertices)
    {
        mut->animVertices = (float *)MemAlloc((unsigned int)vbytes);
        if (!mut->animVertices)
            return;
    }
    if (mut->normals && !mut->animNormals)
    {
        mut->animNormals = (float *)MemAlloc((unsigned int)vbytes);
        if (!mut->animNormals)
            return;
    }

    TRENCH_ALIGN16 float stackCols[CORE_BONE_CAPACITY][16];
    void *rawHeapCols = NULL;
    float (*boneCols)[16] = stackCols;
    if (boneCount > CORE_BONE_CAPACITY)
    {
        if ((size_t)boneCount > (SIZE_MAX - 15u) / (16u * sizeof(float)))
            return;
        rawHeapCols = malloc((size_t)boneCount * 16u * sizeof(float) + 15u);
        if (!rawHeapCols)
            return;
        uintptr_t alignedAddr = ((uintptr_t)rawHeapCols + 15u) & ~(uintptr_t)15u;
        boneCols = (float (*)[16])alignedAddr;
    }

    for (int b = 0; b < boneCount; b++)
    {
        const Matrix *bm = &boneMatrices[b];
        float *bc = boneCols[b];
        bc[0] = bm->m0;
        bc[1] = bm->m1;
        bc[2] = bm->m2;
        bc[3] = 0.0f;
        bc[4] = bm->m4;
        bc[5] = bm->m5;
        bc[6] = bm->m6;
        bc[7] = 0.0f;
        bc[8] = bm->m8;
        bc[9] = bm->m9;
        bc[10] = bm->m10;
        bc[11] = 0.0f;
        bc[12] = bm->m12;
        bc[13] = bm->m13;
        bc[14] = bm->m14;
        bc[15] = 0.0f;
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
        bool is_last = (v + 1 == vcount);
        __m128 c0, c1, c2, c3;
        if (w1 == 0.0f && w2 == 0.0f && w3 == 0.0f)
        {
            const float *bc0 = boneCols[i0];
            if (w0 == 1.0f)
            {
                c0 = _mm_load_ps(bc0 + 0);
                c1 = _mm_load_ps(bc0 + 4);
                c2 = _mm_load_ps(bc0 + 8);
                c3 = _mm_load_ps(bc0 + 12);
            }
            else
            {
                __m128 w0v = _mm_set1_ps(w0);
                c0 = _mm_mul_ps(_mm_load_ps(bc0 + 0), w0v);
                c1 = _mm_mul_ps(_mm_load_ps(bc0 + 4), w0v);
                c2 = _mm_mul_ps(_mm_load_ps(bc0 + 8), w0v);
                c3 = _mm_mul_ps(_mm_load_ps(bc0 + 12), w0v);
            }
        }
        else
        {
            const float *bc0 = boneCols[i0];
            __m128 w0v = _mm_set1_ps(w0);
            c0 = _mm_mul_ps(_mm_load_ps(bc0 + 0), w0v);
            c1 = _mm_mul_ps(_mm_load_ps(bc0 + 4), w0v);
            c2 = _mm_mul_ps(_mm_load_ps(bc0 + 8), w0v);
            c3 = _mm_mul_ps(_mm_load_ps(bc0 + 12), w0v);
            if (w1 != 0.0f)
            {
                const float *bc1 = boneCols[i1];
                __m128 w1v = _mm_set1_ps(w1);
                c0 = _mm_add_ps(c0, _mm_mul_ps(_mm_load_ps(bc1 + 0), w1v));
                c1 = _mm_add_ps(c1, _mm_mul_ps(_mm_load_ps(bc1 + 4), w1v));
                c2 = _mm_add_ps(c2, _mm_mul_ps(_mm_load_ps(bc1 + 8), w1v));
                c3 = _mm_add_ps(c3, _mm_mul_ps(_mm_load_ps(bc1 + 12), w1v));
            }
            if (w2 != 0.0f)
            {
                const float *bc2 = boneCols[i2];
                __m128 w2v = _mm_set1_ps(w2);
                c0 = _mm_add_ps(c0, _mm_mul_ps(_mm_load_ps(bc2 + 0), w2v));
                c1 = _mm_add_ps(c1, _mm_mul_ps(_mm_load_ps(bc2 + 4), w2v));
                c2 = _mm_add_ps(c2, _mm_mul_ps(_mm_load_ps(bc2 + 8), w2v));
                c3 = _mm_add_ps(c3, _mm_mul_ps(_mm_load_ps(bc2 + 12), w2v));
            }
            if (w3 != 0.0f)
            {
                const float *bc3 = boneCols[i3];
                __m128 w3v = _mm_set1_ps(w3);
                c0 = _mm_add_ps(c0, _mm_mul_ps(_mm_load_ps(bc3 + 0), w3v));
                c1 = _mm_add_ps(c1, _mm_mul_ps(_mm_load_ps(bc3 + 4), w3v));
                c2 = _mm_add_ps(c2, _mm_mul_ps(_mm_load_ps(bc3 + 8), w3v));
                c3 = _mm_add_ps(c3, _mm_mul_ps(_mm_load_ps(bc3 + 12), w3v));
            }
        }

        __m128 px = _mm_set1_ps(vp[0]);
        __m128 py = _mm_set1_ps(vp[1]);
        __m128 pz = _mm_set1_ps(vp[2]);
        __m128 pos = _mm_add_ps(_mm_add_ps(_mm_mul_ps(c0, px), _mm_mul_ps(c1, py)),
                                _mm_add_ps(_mm_mul_ps(c2, pz), c3));
        StoreVec3Sse2(vo, pos, is_last);

        if (src_n && dst_n)
        {
            const float *np = src_n + (size_t)v * 3u;
            float *no = dst_n + (size_t)v * 3u;
            __m128 nx = _mm_set1_ps(np[0]);
            __m128 ny = _mm_set1_ps(np[1]);
            __m128 nz = _mm_set1_ps(np[2]);
            __m128 nrm = _mm_add_ps(_mm_mul_ps(c0, nx),
                                    _mm_add_ps(_mm_mul_ps(c1, ny), _mm_mul_ps(c2, nz)));
            StoreVec3Sse2(no, nrm, is_last);
        }
#else
        const float *bc0 = boneCols[i0];
        float b0, b1, b2, b4, b5, b6, b8, b9, b10, b12, b13, b14;
        if (w1 == 0.0f && w2 == 0.0f && w3 == 0.0f)
        {
            if (w0 == 1.0f)
            {
                b0 = bc0[0];  b1 = bc0[1];  b2 = bc0[2];
                b4 = bc0[4];  b5 = bc0[5];  b6 = bc0[6];
                b8 = bc0[8];  b9 = bc0[9];  b10 = bc0[10];
                b12 = bc0[12]; b13 = bc0[13]; b14 = bc0[14];
            }
            else
            {
                b0 = bc0[0] * w0;  b1 = bc0[1] * w0;  b2 = bc0[2] * w0;
                b4 = bc0[4] * w0;  b5 = bc0[5] * w0;  b6 = bc0[6] * w0;
                b8 = bc0[8] * w0;  b9 = bc0[9] * w0;  b10 = bc0[10] * w0;
                b12 = bc0[12] * w0; b13 = bc0[13] * w0; b14 = bc0[14] * w0;
            }
        }
        else
        {
            b0 = bc0[0] * w0;  b1 = bc0[1] * w0;  b2 = bc0[2] * w0;
            b4 = bc0[4] * w0;  b5 = bc0[5] * w0;  b6 = bc0[6] * w0;
            b8 = bc0[8] * w0;  b9 = bc0[9] * w0;  b10 = bc0[10] * w0;
            b12 = bc0[12] * w0; b13 = bc0[13] * w0; b14 = bc0[14] * w0;
            if (w1 != 0.0f)
            {
                const float *bc1 = boneCols[i1];
                b0 += bc1[0] * w1;  b1 += bc1[1] * w1;  b2 += bc1[2] * w1;
                b4 += bc1[4] * w1;  b5 += bc1[5] * w1;  b6 += bc1[6] * w1;
                b8 += bc1[8] * w1;  b9 += bc1[9] * w1;  b10 += bc1[10] * w1;
                b12 += bc1[12] * w1; b13 += bc1[13] * w1; b14 += bc1[14] * w1;
            }
            if (w2 != 0.0f)
            {
                const float *bc2 = boneCols[i2];
                b0 += bc2[0] * w2;  b1 += bc2[1] * w2;  b2 += bc2[2] * w2;
                b4 += bc2[4] * w2;  b5 += bc2[5] * w2;  b6 += bc2[6] * w2;
                b8 += bc2[8] * w2;  b9 += bc2[9] * w2;  b10 += bc2[10] * w2;
                b12 += bc2[12] * w2; b13 += bc2[13] * w2; b14 += bc2[14] * w2;
            }
            if (w3 != 0.0f)
            {
                const float *bc3 = boneCols[i3];
                b0 += bc3[0] * w3;  b1 += bc3[1] * w3;  b2 += bc3[2] * w3;
                b4 += bc3[4] * w3;  b5 += bc3[5] * w3;  b6 += bc3[6] * w3;
                b8 += bc3[8] * w3;  b9 += bc3[9] * w3;  b10 += bc3[10] * w3;
                b12 += bc3[12] * w3; b13 += bc3[13] * w3; b14 += bc3[14] * w3;
            }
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

    free(rawHeapCols);

    if (mut->vboId && mut->vboId[0])
    {
        StreamOrphanVbo(mut->vboId[0], mut->animVertices, vbytes);
        MarkVboCpuDirtied(mut->vboId[0]);
    }
    if (mut->vboId && mut->vboId[2] && mut->animNormals)
        StreamOrphanVbo(mut->vboId[2], mut->animNormals, vbytes);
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
