/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_CAPABILITIES_H
#define CORE_CAPABILITIES_H
#include <stdbool.h>
/* What a project needs of the GPU. Core enforces exactly this and nothing else: a project that
   declares nothing boots with no probe, no shader compiled and no limit demanded beyond core's own
   OpenGL 2.1 build contract. Anything declared and unavailable is fatal; there are no fallbacks. */
typedef struct CoreRequirements
{
    int vertexUniformComponents, fragmentUniformComponents, textureUnits, varyingFloats;
    int vertexAttributes;
    bool gpuSkinning;     /* core's skinning shader interface, and the bone matrix budget it costs */
    bool renderTargets;   /* framebuffer objects */
    bool sampleableDepth; /* depth attached as a texture rather than a renderbuffer */
} CoreRequirements;
bool CoreCheckCapabilities(CoreRequirements requirements);
bool CoreCheckGraphicsErrors(const char *where);
/* GL_MAX_TEXTURE_SIZE of the current context: the widest texture it accepts, in texels. */
int CoreMaxTextureSize(void);
/* True when the active GPU prefers CPU SSE2 skinning over dynamic vertex uniform arrays (e.g. Intel
   965GM / GMA X3100 Gen4 where dynamic uniform pull-constants stall vertex threads, or when forced
   via TRENCH_CPU_SKINNING=1). Safe to call without an active GL context (returns env override/false). */
bool CorePreferCpuSkinning(void);
#endif
