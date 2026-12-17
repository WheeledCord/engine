/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "frame_uniforms.h"
#include "config.h"
#include "external/glad.h"
#include "rlgl.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
bool FrameUniformsInit(FrameUniforms *r, const FrameUniformDecl *d, int n)
{
    *r = (FrameUniforms){0};
    if (n <= 0 || !d)
        return false;
    r->decls = calloc((size_t)n, sizeof(*d));
    if (!r->decls)
        return false;
    r->count = n;
    int textures = 0;
    for (int i = 0; i < n; i++)
    {
        if (!d[i].name || d[i].count < 1 || d[i].type < FRAME_FLOAT || d[i].type > FRAME_TEXTURE ||
            (d[i].type == FRAME_TEXTURE && d[i].count != 1))
        {
            FrameUniformsFree(r);
            return false;
        }
        char *name = malloc(strlen(d[i].name) + 1);
        if (!name)
        {
            FrameUniformsFree(r);
            return false;
        }
        strcpy(name, d[i].name);
        r->decls[i] = d[i];
        r->decls[i].name = name;
        textures += d[i].type == FRAME_TEXTURE;
    }
    // Declared up front, so a card without the units says so now instead of sampling the wrong
    // texture later. Nothing here falls back to sharing raylib's units.
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    if (textures > 0 && units < CORE_FRAME_TEXTURE_FIRST_UNIT + textures)
    {
        TraceLog(LOG_ERROR, "Frame textures need %d texture units, this card has %d",
                 CORE_FRAME_TEXTURE_FIRST_UNIT + textures, units);
        FrameUniformsFree(r);
        return false;
    }
    return true;
}
bool FrameUniformsAdd(FrameUniforms *r, Shader shader)
{
    if (!r || !r->count || !shader.id)
        return false;
    for (int i = 0; i < r->shaderCount; i++)
        if (r->shaders[i].id == shader.id)
            return true;
    if (r->shaderCount >= INT_MAX)
        return false;
    int n = r->shaderCount + 1;
    if ((size_t)n > SIZE_MAX / sizeof(Shader) ||
        (size_t)n > (size_t)INT_MAX / (size_t)r->count ||
        (size_t)n * (size_t)r->count > SIZE_MAX / sizeof(int))
        return false;
    Shader *s = malloc(sizeof(*s) * (size_t)n);
    int *l = malloc(sizeof(*l) * (size_t)n * (size_t)r->count);
    if (!s || !l)
    {
        free(s);
        free(l);
        return false;
    }
    if (r->shaderCount)
    {
        memcpy(s, r->shaders, sizeof(*s) * (size_t)r->shaderCount);
        memcpy(l, r->locations, sizeof(*l) * (size_t)r->shaderCount * (size_t)r->count);
    }
    s[n - 1] = shader;
    for (int j = 0; j < r->count; j++)
        l[(n - 1) * r->count + j] = GetShaderLocation(shader, r->decls[j].name);
    free(r->shaders);
    free(r->locations);
    r->shaders = s;
    r->locations = l;
    r->shaderCount = n;
    return true;
}
void FrameUniformsBind(const FrameUniforms *r, const void *const *v)
{
    static const int types[] = {RL_SHADER_UNIFORM_FLOAT, RL_SHADER_UNIFORM_VEC2, RL_SHADER_UNIFORM_VEC3,
                                RL_SHADER_UNIFORM_VEC4,  RL_SHADER_UNIFORM_INT,  RL_SHADER_UNIFORM_IVEC2,
                                RL_SHADER_UNIFORM_IVEC3, RL_SHADER_UNIFORM_IVEC4};
    if (!r || !v)
        return;
    rlDrawRenderBatchActive();

    // Bind every frame texture once before the shader loop to its deterministic declaration-ordered
    // texture unit so skipped/missing sampler locations in one shader never shift or clobber units.
    int texIdx = 0;
    bool boundAnyTexture = false;
    for (int j = 0; j < r->count; j++)
    {
        if (r->decls[j].type == FRAME_TEXTURE)
        {
            int unit = CORE_FRAME_TEXTURE_FIRST_UNIT + texIdx;
            if (v[j])
            {
                rlActiveTextureSlot(unit);
                rlEnableTexture(((const Texture *)v[j])->id);
                boundAnyTexture = true;
            }
            texIdx++;
        }
    }
    if (boundAnyTexture)
        rlActiveTextureSlot(0);

    for (int i = 0; i < r->shaderCount; i++)
    {
        int textureSlot = 0;
        rlEnableShader(r->shaders[i].id);
        for (int j = 0; j < r->count; j++)
        {
            FrameUniformDecl d = r->decls[j];
            int unit = 0;
            if (d.type == FRAME_TEXTURE)
                unit = CORE_FRAME_TEXTURE_FIRST_UNIT + textureSlot++;
            int loc = r->locations[i * r->count + j];
            if (loc < 0 || !v[j])
                continue;
            if (d.type == FRAME_MATRIX)
            {
                rlSetUniformMatrices(loc, v[j], d.count);
            }
            else if (d.type == FRAME_TEXTURE)
            {
                // Not SetShaderValueTexture: that only registers the texture with raylib's batch,
                // which binds it when the batch flushes and forgets it again, while DrawMesh binds
                // material maps over the same units. A frame texture keeps a unit of its own for
                // the whole frame, so every world draw samples the texture that was bound.
                rlSetUniform(loc, &unit, RL_SHADER_UNIFORM_INT, 1);
            }
            else
            {
                rlSetUniform(loc, v[j], types[d.type], d.count);
            }
        }
        rlDisableShader();
    }
}
void FrameUniformsFree(FrameUniforms *r)
{
    for (int i = 0; i < r->count; i++)
        free((void *)r->decls[i].name);
    free(r->decls);
    free(r->shaders);
    free(r->locations);
    *r = (FrameUniforms){0};
}
