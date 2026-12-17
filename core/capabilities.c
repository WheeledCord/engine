/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "capabilities.h"
#include "config.h"
#include "raylib.h"
#include "render_target.h"
#include "rlgl.h"
#include "shader.h"
#include "external/glad.h"
#include <stdlib.h>
#include <string.h>
static bool Has(const char *s, const char *name)
{
    if (!s)
        return false;
    size_t n = strlen(name);
    const char *p = s;
    while ((p = strstr(p, name)))
    {
        if ((p == s || p[-1] == ' ') && (!p[n] || p[n] == ' '))
            return true;
        p += n;
    }
    return false;
}

static bool MeetsLimit(GLenum key, const char *name, int need)
{
    if (need <= 0)
        return true;
    GLint value = 0;
    glGetIntegerv(key, &value);
    TraceLog(LOG_INFO, "%s=%d required=%d", name, value, need);
    if (value >= need)
        return true;
    TraceLog(LOG_ERROR, "Insufficient %s: required %d, available %d", name, need, value);
    return false;
}

static bool HasExtension(const char *ext, const char *name, const char *reason)
{
    if (Has(ext, name))
        return true;
    TraceLog(LOG_ERROR, "%s unavailable, required for %s", name, reason);
    return false;
}

bool CoreCheckCapabilities(CoreRequirements r)
{
    TraceLog(LOG_INFO, "GPU: %s / %s / %s / GLSL %s", glGetString(GL_VENDOR), glGetString(GL_RENDERER),
             glGetString(GL_VERSION), glGetString(GL_SHADING_LANGUAGE_VERSION));
    /* Mesa's forced GL21 override exposes raylib's cosmetic GL_NUM_EXTENSIONS query error. */
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR)
        TraceLog(LOG_WARNING, "raylib initialization GL error 0x%x (recorded before capability checks)",
                 error);
    /* Core's own build contract, not a project's declaration. */
    if (rlGetVersion() != RL_OPENGL_21)
    {
        TraceLog(LOG_ERROR, "Core requires a raylib GRAPHICS_API_OPENGL_21 build");
        return false;
    }

    /* GPU skinning is core's own path, so core knows what it costs to run. Budget every mat4
       skinning.vs declares -- mvp, matNormal, matModel, clipTransform -- not just one: the
       declared total (1088 floats at the default capacity) is what the worst pair needs, even
       though a cheaper fragment shader lets the compiler strip some of it. */
    if (r.gpuSkinning)
    {
        int bones = CORE_BONE_CAPACITY * 16 + 4 * 16;
        if (r.vertexUniformComponents < bones)
            r.vertexUniformComponents = bones;
        /* skinning.vs uses 6 attributes (position, texcoord, normal, color, boneIds,
           boneWeights); GL2.1 guarantees at least 8, so a floor of 9 would reject a
           spec-compliant GPU for no reason. */
        if (r.vertexAttributes < 6)
            r.vertexAttributes = 6;
    }

    bool ok = MeetsLimit(GL_MAX_VERTEX_UNIFORM_COMPONENTS, "GL_MAX_VERTEX_UNIFORM_COMPONENTS",
                         r.vertexUniformComponents);
    ok &= MeetsLimit(GL_MAX_FRAGMENT_UNIFORM_COMPONENTS, "GL_MAX_FRAGMENT_UNIFORM_COMPONENTS",
                     r.fragmentUniformComponents);
    ok &= MeetsLimit(GL_MAX_TEXTURE_IMAGE_UNITS, "GL_MAX_TEXTURE_IMAGE_UNITS", r.textureUnits);
    ok &= MeetsLimit(GL_MAX_VARYING_FLOATS, "GL_MAX_VARYING_FLOATS", r.varyingFloats);
    ok &= MeetsLimit(GL_MAX_VERTEX_ATTRIBS, "GL_MAX_VERTEX_ATTRIBS", r.vertexAttributes);

    if (r.renderTargets || r.sampleableDepth)
    {
        const char *ext = (const char *)glGetString(GL_EXTENSIONS);
        ok &= HasExtension(ext, "GL_ARB_framebuffer_object", "render targets");
        if (r.sampleableDepth)
            ok &= HasExtension(ext, "GL_ARB_depth_texture", "sampleable depth");
    }
    if (!ok)
        return false;

    if (r.renderTargets || r.sampleableDepth)
    {
        RenderTexture probe;
        if (!MakeRT(&probe, 16, 16, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, r.sampleableDepth))
            return false;
        CoreUnloadRT(&probe);
    }

    if (r.gpuSkinning)
    {
        /* Probe the engine's standard GPU skinning shader pair. */
        const ShaderFile requiredShader = {"core/shaders/skinning.vs", "core/shaders/textured.fs"};
        Shader skin = {0};
        if (!CoreLoadShaders(&requiredShader, 1, &skin))
            return false;
        bool gpu = skin.locs[SHADER_LOC_BONE_MATRICES] >= 0 &&
                   skin.locs[SHADER_LOC_VERTEX_BONEIDS] >= 0 &&
                   skin.locs[SHADER_LOC_VERTEX_BONEWEIGHTS] >= 0;
        CoreUnloadShaders(&skin, 1);
        if (!gpu)
        {
            TraceLog(LOG_ERROR, "Required GPU skinning shader interface unavailable");
            return false;
        }
    }

    error = glGetError();
    if (error)
    {
        TraceLog(LOG_ERROR, "Capability probe GL error: 0x%x", error);
        return false;
    }
    return true;
}

int CoreMaxTextureSize(void)
{
    if (!glad_glGetIntegerv)
        return 0;
    GLint size = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
    return size;
}

bool CoreCheckGraphicsErrors(const char *where)
{
    if (!glad_glGetError)
        return true;
    bool ok = true;
    GLenum e;
    while ((e = glGetError()) != GL_NO_ERROR)
    {
        TraceLog(LOG_ERROR, "GL error at %s: 0x%x", where, e);
        ok = false;
    }
    return ok;
}

bool CorePreferCpuSkinning(void)
{
    const char *env = getenv("TRENCH_CPU_SKINNING");
    if (env && env[0])
        return env[0] != '0';
    if (rlGetShaderIdDefault() == 0 || !glad_glGetString)
        return false;
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    if (!renderer)
        return false;
    /* Intel Gen4 / Gen4.5 (965GM GMA X3100, GMA 4500, Ironlake) incurs severe pull-constant stalls
       on dynamic mat4 uniform indexing in skinning.vs; CPU SSE2 skinning + streaming VBO avoids it. */
    return strstr(renderer, "965") != NULL || strstr(renderer, "X3100") != NULL ||
           strstr(renderer, "GMA") != NULL || strstr(renderer, "Gen4") != NULL ||
           strstr(renderer, "Eaglelake") != NULL || strstr(renderer, "Cantiga") != NULL;
}
