/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/* .rig binary format, little-endian:
     magic "RIGB" (4 bytes)
     fps            float32
     nbones         u16
     nverts         u16
     nanims         u16
     bones[nbones]:   name[32], parent i16, rest 12 x half (top three rows of a row-major 4x4)
     verts[nverts]:   n u8, then n x { bone u8, weight half }         (at most CORE_RIG_WEIGHTS kept)
     anims[nanims]:   name[64], f0 i16, f1 i16,
                      then (f1-f0+1) frames x nbones x 12 half (one pose matrix per bone)
   Every matrix is armature (model) space; its fourth row is (0,0,0,1). A row-major float[16] with
   translation in elements 3, 7, 11 has the same memory layout as raylib's Matrix struct, so once the
   fourth row is filled in a plain memcpy produces the right Matrix.

   A "RIGC" magic loads the compiled .rig_c container (core/bin_assets.h) instead: the same rig in
   float32 with verified slices rather than halves, decoded through TrenchRigCRead. A ".rig" path
   with a sibling "<stem>.rig_c" on disk loads that compiled file transparently, falling back to
   this parser only when the sibling is missing or invalid. CoreRigFileSaveCompiled writes one. */
#include "rig_file.h"
#include "config.h"
#include "core/bin_assets.h"
#include "core/trench_verified.h"
#include "file.h"
#include "raymath.h"
#include <stdlib.h>
#include <string.h>

/* The compiled rig's wire weights and the runtime's must agree. */
typedef char RigWeightsMatchCheck[(TRENCH_RIG_WEIGHTS == CORE_RIG_WEIGHTS) ? 1 : -1];

typedef struct RigFileReader
{
    const unsigned char *p, *end;
    bool ok;
} RigFileReader;

static void RigFileRead(RigFileReader *rd, void *out, size_t n)
{
    if (!rd->ok || n > (size_t)(rd->end - rd->p))
    {
        rd->ok = false;
        memset(out, 0, n);
        return;
    }
    memcpy(out, rd->p, n);
    rd->p += n;
}

/* IEEE-754 binary16 -> binary32, matching the halves tools/export_rig.py (or equivalent) writes. */
static float RigFileHalfToFloat(unsigned short h)
{
    unsigned int sign = (unsigned int)(h >> 15) & 1u, exp = (unsigned int)(h >> 10) & 0x1Fu,
                 man = h & 0x3FFu, out;
    if (exp == 0)
    {
        if (man == 0)
            out = sign << 31;
        else
        {
            exp = 1;
            while (!(man & 0x400u))
            {
                man <<= 1;
                exp--;
            }
            man &= 0x3FFu;
            out = (sign << 31) | ((exp + (127 - 15)) << 23) | (man << 13);
        }
    }
    else if (exp == 0x1F)
        out = (sign << 31) | (0xFFu << 23) | (man << 13);
    else
        out = (sign << 31) | ((exp + (127 - 15)) << 23) | (man << 13);
    float f;
    memcpy(&f, &out, sizeof f);
    return f;
}

/* Builds a raylib Matrix from the top three rows of a row-major affine transform, synthesising the
   fourth row (0,0,0,1). */
static Matrix RigFileMatrixFromRows(const float *rows)
{
    float a[16];
    for (int i = 0; i < 12; i++)
        a[i] = rows[i];
    a[12] = a[13] = a[14] = 0.0f;
    a[15] = 1.0f;
    Matrix m;
    memcpy(&m, a, sizeof a);
    return m;
}

/* Reads 12 halves (top three rows) and synthesises the affine fourth row. */
static void RigFileReadMatrix(RigFileReader *rd, Matrix *out)
{
    unsigned short h[12];
    RigFileRead(rd, h, sizeof h);
    float a[12];
    for (int i = 0; i < 12; i++)
        a[i] = RigFileHalfToFloat(h[i]);
    *out = RigFileMatrixFromRows(a);
}

static Transform RigFileDecompose(Matrix m)
{
    Transform t;
    MatrixDecompose(m, &t.translation, &t.rotation, &t.scale);
    return t;
}

void CoreRigFileFree(CoreRigFile *rig)
{
    if (!rig)
        return;
    /* Counts are published before their allocations on the load paths, so a failed calloc leaves
       a nonzero count with a NULL array: guard both before walking. */
    for (int c = 0; rig->clips && c < rig->clipCount; c++)
    {
        ModelAnimation *anim = &rig->clips[c].animation;
        if (anim->framePoses)
            for (int f = 0; f < anim->frameCount; f++)
                free(anim->framePoses[f]);
        free(anim->framePoses);
        free(anim->bones);
    }
    free(rig->clips);
    free(rig->boneWeights);
    free(rig->boneIds);
    free(rig->bindPose);
    free(rig->bones);
    *rig = (CoreRigFile){0};
}

/* Loads a compiled .rig_c: TrenchRigCRead has already verified every slice, the bone DAG and the
   bone indices, so this only converts the borrowed float rows into raylib storage. */
static bool RigFileLoadCompiled(CoreRigFile *rig, const unsigned char *data, size_t dataSize)
{
    if (dataSize > UINT32_MAX)
        return false;
    TrenchBinView view;
    TrenchRigCData c;
    if (!TrenchBinViewOpen(&view, data, (uint32_t)dataSize, TRENCH_MAGIC_RIGC) ||
        !TrenchRigCRead(&view, &c))
        return false;
    int nb = (int)c.boneCount, nv = (int)c.vertexCount, na = (int)c.clipCount;
    rig->fps = c.fps;
    rig->boneCount = nb;
    rig->bones = calloc((size_t)nb, sizeof(BoneInfo));
    rig->bindPose = calloc((size_t)nb, sizeof(Transform));
    if (!rig->bones || !rig->bindPose)
        return false;
    for (int i = 0; i < nb; i++)
    {
        memcpy(rig->bones[i].name, c.bones[i].name, sizeof rig->bones[i].name);
        rig->bones[i].name[sizeof rig->bones[i].name - 1] = 0;
        rig->bones[i].parent = c.bones[i].parent;
        rig->bindPose[i] = RigFileDecompose(RigFileMatrixFromRows(c.bones[i].rest));
    }
    rig->vertexCount = nv;
    rig->boneIds = calloc((size_t)(nv ? nv : 1) * CORE_RIG_WEIGHTS, sizeof(unsigned char));
    rig->boneWeights = calloc((size_t)(nv ? nv : 1) * CORE_RIG_WEIGHTS, sizeof(float));
    if (!rig->boneIds || !rig->boneWeights)
        return false;
    for (int v = 0; v < nv; v++)
        for (int k = 0; k < CORE_RIG_WEIGHTS; k++)
        {
            rig->boneIds[v * CORE_RIG_WEIGHTS + k] = c.vertices[v].bone[k];
            rig->boneWeights[v * CORE_RIG_WEIGHTS + k] = c.vertices[v].weight[k];
        }
    rig->clipCount = na;
    rig->clips = calloc((size_t)(na ? na : 1), sizeof(CoreRigClip));
    if (!rig->clips)
        return false;
    for (int ci = 0; ci < na; ci++)
    {
        const TrenchRigCClip *src = &c.clips[ci];
        CoreRigClip *clip = &rig->clips[ci];
        memcpy(clip->name, src->name, sizeof clip->name);
        clip->name[sizeof clip->name - 1] = 0;
        int frames = (int)src->frameCount;
        clip->animation.boneCount = nb;
        clip->animation.frameCount = frames;
        clip->animation.bones = calloc((size_t)nb, sizeof(BoneInfo));
        clip->animation.framePoses = calloc((size_t)(frames ? frames : 1), sizeof(Transform *));
        if (!clip->animation.bones || !clip->animation.framePoses)
            return false;
        memcpy(clip->animation.bones, rig->bones, (size_t)nb * sizeof(BoneInfo));
        for (int f = 0; f < frames; f++)
        {
            clip->animation.framePoses[f] = calloc((size_t)nb, sizeof(Transform));
            if (!clip->animation.framePoses[f])
                return false;
            const float *pose =
                c.poses + ((size_t)src->firstFrame + (size_t)f) * (size_t)nb * 12;
            for (int b = 0; b < nb; b++)
                clip->animation.framePoses[f][b] =
                    RigFileDecompose(RigFileMatrixFromRows(pose + (size_t)b * 12));
        }
    }
    return true;
}

bool CoreRigFileLoad(CoreRigFile *rig, const char *path)
{
    *rig = (CoreRigFile){0};
    if (!path)
        return false;
    /* Transparent fast path: a ".rig" beside a baked "<stem>.rig_c" loads the compiled container
       (".rig" + "_c" is exactly ".rig_c") and only falls back to the half-float parser when the
       sibling is missing or fails validation. CoreReadData answers NULL for a missing file, so
       this stays disk-only and headless. */
    size_t pathLen = strlen(path);
    if (pathLen >= 4 && !strcmp(path + pathLen - 4, ".rig") && pathLen + 3 <= 1024)
    {
        char sibling[1024];
        memcpy(sibling, path, pathLen);
        memcpy(sibling + pathLen, "_c", 3);
        size_t compiledSize = 0;
        unsigned char *compiled = CoreReadData(sibling, &compiledSize);
        if (compiled)
        {
            bool ok = RigFileLoadCompiled(rig, compiled, compiledSize);
            CoreFreeData(compiled);
            if (ok)
                return true;
            CoreRigFileFree(rig); /* a failed attempt may have allocated; fall back pristine */
        }
    }
    size_t dataSize = 0;
    unsigned char *data = CoreReadData(path, &dataSize);
    if (!data)
        return false;
    RigFileReader rd = {data, data + dataSize, true};

    char magic[4];
    RigFileRead(&rd, magic, sizeof magic);
    if (!rd.ok)
    {
        CoreFreeData(data);
        return false;
    }
    if (!memcmp(magic, "RIGC", 4))
    {
        bool ok = RigFileLoadCompiled(rig, data, dataSize);
        CoreFreeData(data);
        if (!ok)
            CoreRigFileFree(rig);
        return ok;
    }
    if (memcmp(magic, "RIGB", 4))
    {
        CoreFreeData(data);
        return false;
    }
    float fps = 0;
    unsigned short nb = 0, nv = 0, na = 0;
    RigFileRead(&rd, &fps, sizeof fps);
    RigFileRead(&rd, &nb, sizeof nb);
    RigFileRead(&rd, &nv, sizeof nv);
    RigFileRead(&rd, &na, sizeof na);
    if (!rd.ok || nb < 1 || nb > CORE_BONE_CAPACITY)
    {
        CoreFreeData(data);
        return false;
    }
    rig->fps = fps;
    rig->boneCount = nb;
    rig->bones = calloc((size_t)nb, sizeof(BoneInfo));
    rig->bindPose = calloc((size_t)nb, sizeof(Transform));
    if (!rig->bones || !rig->bindPose)
    {
        CoreFreeData(data);
        CoreRigFileFree(rig);
        return false;
    }
    for (int i = 0; i < nb; i++)
    {
        char name[32];
        short parent = 0;
        Matrix rest;
        RigFileRead(&rd, name, sizeof name);
        RigFileRead(&rd, &parent, sizeof parent);
        RigFileReadMatrix(&rd, &rest);
        memcpy(rig->bones[i].name, name, sizeof name);
        rig->bones[i].name[sizeof rig->bones[i].name - 1] = 0;
        rig->bones[i].parent = parent;
        rig->bindPose[i] = RigFileDecompose(rest);
    }
    /* A corrupt hierarchy (a parent at or above its own index, or a cycle) would send RigInit and
       every pose walk into an infinite loop; refuse the file instead. */
    int16_t parents[CORE_BONE_CAPACITY];
    for (int i = 0; i < nb; i++)
        parents[i] = rig->bones[i].parent;
    if (!rd.ok || !trench_check_bone_parents_dag(parents, (uint32_t)nb))
    {
        CoreFreeData(data);
        CoreRigFileFree(rig);
        return false;
    }

    rig->vertexCount = nv;
    rig->boneIds = calloc((size_t)(nv ? nv : 1) * CORE_RIG_WEIGHTS, sizeof(unsigned char));
    rig->boneWeights = calloc((size_t)(nv ? nv : 1) * CORE_RIG_WEIGHTS, sizeof(float));
    if (!rig->boneIds || !rig->boneWeights)
    {
        CoreFreeData(data);
        CoreRigFileFree(rig);
        return false;
    }
    for (int v = 0; v < nv && rd.ok; v++)
    {
        unsigned char n = 0;
        RigFileRead(&rd, &n, sizeof n);
        if (n == 0)
        {
            rig->boneIds[v * CORE_RIG_WEIGHTS] = 0;
            rig->boneWeights[v * CORE_RIG_WEIGHTS] = 1.0f;
        }
        for (int k = 0; k < n; k++)
        {
            unsigned char bone = 0;
            unsigned short w = 0;
            RigFileRead(&rd, &bone, sizeof bone);
            RigFileRead(&rd, &w, sizeof w);
            /* An out-of-bounds bone index would skin vertices off the end of the pose arrays. */
            if (bone >= nb)
            {
                rd.ok = false;
                break;
            }
            if (k < CORE_RIG_WEIGHTS)
            {
                rig->boneIds[v * CORE_RIG_WEIGHTS + k] = bone;
                rig->boneWeights[v * CORE_RIG_WEIGHTS + k] = RigFileHalfToFloat(w);
            }
        }
    }

    rig->clipCount = na;
    rig->clips = calloc((size_t)(na ? na : 1), sizeof(CoreRigClip));
    if (!rig->clips)
    {
        CoreFreeData(data);
        CoreRigFileFree(rig);
        return false;
    }
    for (int c = 0; c < na && rd.ok; c++)
    {
        char name[64];
        short f0 = 0, f1 = 0;
        RigFileRead(&rd, name, sizeof name);
        RigFileRead(&rd, &f0, sizeof f0);
        RigFileRead(&rd, &f1, sizeof f1);
        if (f1 < f0)
        {
            rd.ok = false;
            break;
        }
        int frames = f1 - f0 + 1;
        /* Each frame costs nbones x 12 halves = nbones x 24 bytes. A corrupt f1-f0 on a tiny file
           must fail here, in 64-bit, before calloc tries to allocate gigabytes. */
        if ((uint64_t)frames * (uint64_t)nb * 24ULL > (uint64_t)(rd.end - rd.p))
        {
            rd.ok = false;
            break;
        }
        CoreRigClip *clip = &rig->clips[c];
        memcpy(clip->name, name, sizeof name);
        clip->name[sizeof clip->name - 1] = 0;
        clip->animation.boneCount = nb;
        clip->animation.frameCount = frames;
        clip->animation.bones = calloc((size_t)nb, sizeof(BoneInfo));
        clip->animation.framePoses = calloc((size_t)frames, sizeof(Transform *));
        if (!clip->animation.bones || !clip->animation.framePoses)
        {
            rd.ok = false;
            break;
        }
        memcpy(clip->animation.bones, rig->bones, (size_t)nb * sizeof(BoneInfo));
        for (int f = 0; f < frames; f++)
        {
            clip->animation.framePoses[f] = calloc((size_t)nb, sizeof(Transform));
            if (!clip->animation.framePoses[f])
            {
                rd.ok = false;
                break;
            }
            for (int b = 0; b < nb; b++)
            {
                Matrix pose;
                RigFileReadMatrix(&rd, &pose);
                clip->animation.framePoses[f][b] = RigFileDecompose(pose);
            }
        }
    }

    CoreFreeData(data);
    if (!rd.ok)
    {
        CoreRigFileFree(rig);
        return false;
    }
    return true;
}

/* Recomposes a Transform into the top three rows of its affine matrix, row-major: the exact layout
   RigFileMatrixFromRows reads back, and what TrenchRigCBone.rest and the POSE section store. */
static void RigFileRowsFromTransform(Transform t, float *rows)
{
    /* Same composition as TransformMatrix (core/transform.c), inlined so this file stays on
       raymath alone: scale, then rotation, then translation. */
    Matrix m = MatrixMultiply(
        MatrixMultiply(MatrixScale(t.scale.x, t.scale.y, t.scale.z), QuaternionToMatrix(t.rotation)),
        MatrixTranslate(t.translation.x, t.translation.y, t.translation.z));
    float a[16];
    memcpy(a, &m, sizeof a);
    memcpy(rows, a, 12 * sizeof(float));
}

bool CoreRigFileSaveCompiled(const char *path, const CoreRigFile *rig)
{
    if (!path || !rig || rig->boneCount < 1 || rig->boneCount > CORE_BONE_CAPACITY ||
        rig->vertexCount < 0 || rig->clipCount < 0 || !rig->bones || !rig->bindPose)
        return false;
    uint32_t nb = (uint32_t)rig->boneCount, nv = (uint32_t)rig->vertexCount,
             na = (uint32_t)rig->clipCount;
    if ((nv && (!rig->boneIds || !rig->boneWeights)) || (na && !rig->clips))
        return false;
    for (uint32_t i = 0; i < nb; i++)
        if (rig->bones[i].parent < -1 || rig->bones[i].parent > INT16_MAX)
            return false;
    uint64_t frameCount = 0;
    for (uint32_t c = 0; c < na; c++)
    {
        const ModelAnimation *anim = &rig->clips[c].animation;
        if (anim->boneCount != rig->boneCount || anim->frameCount < 0 || !anim->framePoses)
            return false;
        for (int f = 0; f < anim->frameCount; f++)
            if (!anim->framePoses[f])
                return false;
        frameCount += (uint64_t)anim->frameCount;
    }
    /* The pose section must stay addressable by the 32-bit slice validators (RigDataCheck). */
    if (frameCount * nb * 48ULL > UINT32_MAX)
        return false;
    for (uint32_t v = 0; v < nv; v++)
        for (int k = 0; k < CORE_RIG_WEIGHTS; k++)
            if (rig->boneIds[v * CORE_RIG_WEIGHTS + k] >= nb)
                return false;

    TrenchRigCBone *bones = calloc(nb, sizeof *bones);
    TrenchRigCVertex *vertices = nv ? calloc(nv, sizeof *vertices) : NULL;
    TrenchRigCClip *clips = na ? calloc(na, sizeof *clips) : NULL;
    float *poses = frameCount ? malloc((size_t)(frameCount * nb * 12ULL) * sizeof(float)) : NULL;
    unsigned char *bytes = NULL;
    uint32_t size = 0;
    bool ok = bones && (!nv || vertices) && (!na || clips) && (!frameCount || poses);
    if (ok)
    {
        for (uint32_t i = 0; i < nb; i++)
        {
            memcpy(bones[i].name, rig->bones[i].name, sizeof bones[i].name);
            bones[i].parent = (int16_t)rig->bones[i].parent;
            bones[i].pad = 0;
            RigFileRowsFromTransform(rig->bindPose[i], bones[i].rest);
        }
        for (uint32_t v = 0; v < nv; v++)
            for (int k = 0; k < CORE_RIG_WEIGHTS; k++)
            {
                vertices[v].bone[k] = rig->boneIds[v * CORE_RIG_WEIGHTS + k];
                vertices[v].weight[k] = rig->boneWeights[v * CORE_RIG_WEIGHTS + k];
            }
        uint32_t first = 0;
        for (uint32_t c = 0; c < na; c++)
        {
            const ModelAnimation *anim = &rig->clips[c].animation;
            memcpy(clips[c].name, rig->clips[c].name, sizeof clips[c].name);
            clips[c].firstFrame = first;
            clips[c].frameCount = (uint32_t)anim->frameCount;
            for (int f = 0; f < anim->frameCount; f++)
                for (uint32_t b = 0; b < nb; b++)
                    RigFileRowsFromTransform(
                        anim->framePoses[f][b],
                        poses + ((uint64_t)first + (uint64_t)f) * nb * 12 + (uint64_t)b * 12);
            first += (uint32_t)anim->frameCount;
        }
        TrenchRigCData data = {rig->fps, nb, nv, na, (uint32_t)frameCount,
                               bones,    vertices, clips, poses};
        ok = TrenchRigCWrite(&data, &bytes, &size);
    }
    if (ok)
    {
        CoreAtomicFile atomic;
        FILE *f = CoreAtomicBegin(&atomic, path);
        ok = f != NULL && fwrite(bytes, 1, size, f) == size;
        ok = CoreAtomicCommit(&atomic, ok);
    }
    free(bytes);
    free(poses);
    free(clips);
    free(vertices);
    free(bones);
    return ok;
}
