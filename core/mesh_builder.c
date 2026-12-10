/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "mesh_builder.h"
#include "raymath.h"
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum
{
    MB_MAX_U16_VERTS = 65535,
    MB_MAX_CHUNK_TRIS = 21845 /* 21845 * 3 = 65535 raw vertices */
};

static bool Reserve(MB *m, size_t n)
{
    if (n <= m->capacity)
        return true;
    if (n > INT_MAX / 3 || n > UINT_MAX / (3 * sizeof(float)))
        return false;
    size_t cap = m->capacity ? m->capacity : 16;
    while (cap < n)
        cap *= 2;
    if (cap > UINT_MAX / (3 * sizeof(float)))
        cap = n;
    float *v = MemAlloc((unsigned int)(cap * 3 * sizeof(float))),
          *normal = MemAlloc((unsigned int)(cap * 3 * sizeof(float))),
          *uv = MemAlloc((unsigned int)(cap * 2 * sizeof(float)));
    if (!v || !normal || !uv)
    {
        MemFree(v);
        MemFree(normal);
        MemFree(uv);
        return false;
    }
    if (m->count)
    {
        memcpy(v, m->vertices, m->count * 3 * sizeof(float));
        memcpy(normal, m->normals, m->count * 3 * sizeof(float));
        memcpy(uv, m->uvs, m->count * 2 * sizeof(float));
    }
    MemFree(m->vertices);
    MemFree(m->normals);
    MemFree(m->uvs);
    m->vertices = v;
    m->normals = normal;
    m->uvs = uv;
    m->capacity = cap;
    return true;
}

bool MBInit(MB *m, size_t capacity)
{
    *m = (MB){0};
    return Reserve(m, capacity ? capacity : 16);
}

void MBFree(MB *m)
{
    MemFree(m->vertices);
    MemFree(m->normals);
    MemFree(m->uvs);
    *m = (MB){0};
}

bool MBVert(MB *m, Vector3 p, Vector3 n, Vector2 uv)
{
    if (!Reserve(m, m->count + 1))
        return false;
    size_t i = m->count++;
    m->vertices[i * 3] = p.x;
    m->vertices[i * 3 + 1] = p.y;
    m->vertices[i * 3 + 2] = p.z;
    m->normals[i * 3] = n.x;
    m->normals[i * 3 + 1] = n.y;
    m->normals[i * 3 + 2] = n.z;
    m->uvs[i * 2] = uv.x;
    m->uvs[i * 2 + 1] = uv.y;
    return true;
}

bool MBVertUV(MB *m, Vector3 p, Vector3 n, float u, float v)
{
    return MBVert(m, p, n, (Vector2){u, v});
}

bool EmitQuadV(MB *m, const Vector3 p[4], const Vector3 n[4], const Vector2 uv[4])
{
    if (!Reserve(m, m->count + 6))
        return false;
    const int ids[] = {0, 1, 2, 2, 1, 3};
    for (int i = 0; i < 6; i++)
        MBVert(m, p[ids[i]], n[ids[i]], uv[ids[i]]);
    return true;
}

bool EmitQuadN(MB *m, const Vector3 p[4], Vector3 n, const Vector2 uv[4])
{
    Vector3 ns[] = {n, n, n, n};
    return EmitQuadV(m, p, ns, uv);
}

static uint64_t HashVertex8(const uint32_t bits[8])
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (int i = 0; i < 8; i++)
    {
        h ^= bits[i];
        h *= UINT64_C(1099511628211);
    }
    h ^= h >> 33;
    h *= UINT64_C(0xff51afd7ed558ccd);
    h ^= h >> 33;
    return h;
}

bool MBDeduplicateChunk(const float *verts, const float *norms, const float *uvs, size_t tri_start,
                        size_t tri_count, Mesh *out)
{
    if (!out)
        return false;
    *out = (Mesh){0};
    if (!verts || !norms || !uvs || tri_count == 0 || tri_count > (size_t)INT_MAX / 3u ||
        tri_start > (size_t)UINT32_MAX / 3u)
        return false;

    size_t raw_count = tri_count * 3u;
    if (raw_count > (size_t)UINT_MAX / (3u * sizeof(float)))
        return false;

    size_t ht_cap = 16u;
    while (ht_cap < raw_count * 2u)
    {
        if (ht_cap > SIZE_MAX / 2u)
            return false;
        ht_cap *= 2u;
    }

    uint32_t *ht_slots = (uint32_t *)calloc(ht_cap, sizeof(uint32_t));
    uint32_t *indices32 = (uint32_t *)malloc(raw_count * sizeof(uint32_t));
    float *u_verts = (float *)malloc(raw_count * 3u * sizeof(float));
    float *u_norms = (float *)malloc(raw_count * 3u * sizeof(float));
    float *u_uvs = (float *)malloc(raw_count * 2u * sizeof(float));
    if (!ht_slots || !indices32 || !u_verts || !u_norms || !u_uvs)
    {
        free(ht_slots);
        free(indices32);
        free(u_verts);
        free(u_norms);
        free(u_uvs);
        return false;
    }

    size_t unique_count = 0;
    size_t base_v = tri_start * 3u;
    size_t mask = ht_cap - 1u;

    for (size_t i = 0; i < raw_count; i++)
    {
        size_t src = base_v + i;
        uint32_t bits[8];
        memcpy(&bits[0], verts + src * 3u, 3u * sizeof(float));
        memcpy(&bits[3], norms + src * 3u, 3u * sizeof(float));
        memcpy(&bits[6], uvs + src * 2u, 2u * sizeof(float));

        size_t slot = (size_t)(HashVertex8(bits) & mask);
        uint32_t found_id = UINT32_MAX;
        while (ht_slots[slot] != 0u)
        {
            uint32_t uid = ht_slots[slot] - 1u;
            if (memcmp(u_verts + (size_t)uid * 3u, verts + src * 3u, 3u * sizeof(float)) == 0 &&
                memcmp(u_norms + (size_t)uid * 3u, norms + src * 3u, 3u * sizeof(float)) == 0 &&
                memcmp(u_uvs + (size_t)uid * 2u, uvs + src * 2u, 2u * sizeof(float)) == 0)
            {
                found_id = uid;
                break;
            }
            slot = (slot + 1u) & mask;
        }

        if (found_id == UINT32_MAX)
        {
            if (unique_count >= MB_MAX_U16_VERTS)
            {
                unique_count = MB_MAX_U16_VERTS + 1u;
                break;
            }
            uint32_t uid = (uint32_t)unique_count++;
            memcpy(u_verts + (size_t)uid * 3u, verts + src * 3u, 3u * sizeof(float));
            memcpy(u_norms + (size_t)uid * 3u, norms + src * 3u, 3u * sizeof(float));
            memcpy(u_uvs + (size_t)uid * 2u, uvs + src * 2u, 2u * sizeof(float));
            ht_slots[slot] = uid + 1u;
            indices32[i] = uid;
        }
        else
        {
            indices32[i] = found_id;
        }
    }

    bool ok = true;
    if (unique_count <= MB_MAX_U16_VERTS)
    {
        float *mv = (float *)MemAlloc((unsigned int)(unique_count * 3u * sizeof(float)));
        float *mn = (float *)MemAlloc((unsigned int)(unique_count * 3u * sizeof(float)));
        float *mu = (float *)MemAlloc((unsigned int)(unique_count * 2u * sizeof(float)));
        unsigned short *mi = (unsigned short *)MemAlloc((unsigned int)(raw_count * sizeof(unsigned short)));
        if (!mv || !mn || !mu || !mi)
        {
            MemFree(mv);
            MemFree(mn);
            MemFree(mu);
            MemFree(mi);
            ok = false;
        }
        else
        {
            memcpy(mv, u_verts, unique_count * 3u * sizeof(float));
            memcpy(mn, u_norms, unique_count * 3u * sizeof(float));
            memcpy(mu, u_uvs, unique_count * 2u * sizeof(float));
            for (size_t i = 0; i < raw_count; i++)
                mi[i] = (unsigned short)indices32[i];
            out->vertexCount = (int)unique_count;
            out->triangleCount = (int)tri_count;
            out->vertices = mv;
            out->normals = mn;
            out->texcoords = mu;
            out->indices = mi;
        }
    }
    else
    {
        float *mv = (float *)MemAlloc((unsigned int)(raw_count * 3u * sizeof(float)));
        float *mn = (float *)MemAlloc((unsigned int)(raw_count * 3u * sizeof(float)));
        float *mu = (float *)MemAlloc((unsigned int)(raw_count * 2u * sizeof(float)));
        if (!mv || !mn || !mu)
        {
            MemFree(mv);
            MemFree(mn);
            MemFree(mu);
            ok = false;
        }
        else
        {
            memcpy(mv, verts + base_v * 3u, raw_count * 3u * sizeof(float));
            memcpy(mn, norms + base_v * 3u, raw_count * 3u * sizeof(float));
            memcpy(mu, uvs + base_v * 2u, raw_count * 2u * sizeof(float));
            out->vertexCount = (int)raw_count;
            out->triangleCount = (int)tri_count;
            out->vertices = mv;
            out->normals = mn;
            out->texcoords = mu;
            out->indices = NULL;
        }
    }

    free(ht_slots);
    free(indices32);
    free(u_verts);
    free(u_norms);
    free(u_uvs);
    return ok;
}

bool MBMesh(MB *m, Mesh *out)
{
    if (!out)
        return false;
    *out = (Mesh){0};
    if (!m || !m->count || m->count % 3 || m->count > INT_MAX)
        return false;

    if (!MBDeduplicateChunk(m->vertices, m->normals, m->uvs, 0, m->count / 3u, out))
        return false;

    UploadMesh(out, false);
    if (!out->vboId || !out->vboId[0])
    {
        UnloadMesh(*out);
        *out = (Mesh){0};
        return false;
    }

    MBFree(m);
    return true;
}

bool MBModel(MB *m, Model *out)
{
    if (!out)
        return false;
    *out = (Model){0};
    if (!m || !m->count || m->count % 3 || m->count > INT_MAX)
        return false;

    if (m->count <= MB_MAX_U16_VERTS)
    {
        Mesh mesh;
        if (!MBMesh(m, &mesh))
            return false;
        *out = LoadModelFromMesh(mesh);
        if (out->meshCount <= 0)
        {
            UnloadMesh(mesh);
            *out = (Model){0};
            return false;
        }
        return true;
    }

    size_t total_tris = m->count / 3u;
    size_t chunk_count = (total_tris + MB_MAX_CHUNK_TRIS - 1u) / MB_MAX_CHUNK_TRIS;
    if (chunk_count > (size_t)INT_MAX || chunk_count > (size_t)UINT_MAX / sizeof(Mesh) ||
        chunk_count > (size_t)UINT_MAX / sizeof(int))
        return false;

    Mesh *meshes = (Mesh *)MemAlloc((unsigned int)(chunk_count * sizeof(Mesh)));
    Material *materials = (Material *)MemAlloc((unsigned int)sizeof(Material));
    int *mesh_mat = (int *)MemAlloc((unsigned int)(chunk_count * sizeof(int)));
    if (!meshes || !materials || !mesh_mat)
    {
        MemFree(meshes);
        MemFree(materials);
        MemFree(mesh_mat);
        return false;
    }

    out->transform = MatrixIdentity();
    out->meshes = meshes;
    out->materials = materials;
    out->meshMaterial = mesh_mat;
    out->materialCount = 1;
    out->materials[0] = LoadMaterialDefault();
    out->meshCount = 0;

    for (size_t c = 0; c < chunk_count; c++)
    {
        size_t tri_start = c * MB_MAX_CHUNK_TRIS;
        size_t rem = total_tris - tri_start;
        size_t tri_cnt = rem < MB_MAX_CHUNK_TRIS ? rem : MB_MAX_CHUNK_TRIS;

        Mesh chunk = {0};
        if (!MBDeduplicateChunk(m->vertices, m->normals, m->uvs, tri_start, tri_cnt, &chunk))
        {
            UnloadModel(*out);
            *out = (Model){0};
            return false;
        }
        UploadMesh(&chunk, false);
        if (!chunk.vboId || !chunk.vboId[0])
        {
            UnloadMesh(chunk);
            UnloadModel(*out);
            *out = (Model){0};
            return false;
        }
        out->meshes[c] = chunk;
        out->meshMaterial[c] = 0;
        out->meshCount = (int)(c + 1u);
    }

    MBFree(m);
    return true;
}

DirectionalFrame MeshDirectionalFrame(Vector3 direction, Vector3 normal)
{
    Vector3 n = Vector3Normalize(normal), d = Vector3Normalize(direction);
    if (Vector3LengthSqr(d) < 0.000001f)
        d = (Vector3){0, 1, 0};
    if (Vector3LengthSqr(n) < 0.000001f)
        n = (Vector3){0, 1, 0};
    Vector3 across = Vector3CrossProduct(n, d);
    if (Vector3Length(across) < 0.2f)
    {
        Vector3 up = fabsf(n.y) > 0.9f ? (Vector3){1, 0, 0} : (Vector3){0, 1, 0};
        across = Vector3Normalize(Vector3CrossProduct(up, n));
        d = Vector3CrossProduct(n, across);
    }
    else
        across = Vector3Normalize(across);
    return (DirectionalFrame){d, across};
}

Vector2 MeshDirectionalUV(DirectionalFrame f, Vector3 p, Vector2 s)
{
    return (Vector2){Vector3DotProduct(f.across, p) * s.x, Vector3DotProduct(f.along, p) * s.y};
}
