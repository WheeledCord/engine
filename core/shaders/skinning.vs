#version 120
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
// CORE_BONE_CAPACITY is injected by CoreLoadShaders from core/config.h.
// SKINNING_BONES may be defined ahead of this file to shrink the bone array for GPUs with a
// small vertex-uniform budget (GLSL 1.20 guarantees 512 components).
#ifndef SKINNING_BONES
#define SKINNING_BONES CORE_BONE_CAPACITY
#endif
attribute vec3 vertexPosition;
attribute vec2 vertexTexCoord;
attribute vec3 vertexNormal;
attribute vec4 vertexColor;
attribute vec4 vertexBoneIds;
attribute vec4 vertexBoneWeights;
uniform mat4 mvp;
uniform mat4 matNormal;
uniform mat4 matModel;
uniform mat4 boneMatrices[SKINNING_BONES];
varying vec2 fragTexCoord;
varying vec4 fragColor;
varying vec3 fragNormal;
varying vec3 fragPosition;
void main()
{
    vec4 p = vec4(vertexPosition, 1.0);
    int b0 = int(clamp(vertexBoneIds.x, 0.0, float(SKINNING_BONES - 1)));
    int b1 = int(clamp(vertexBoneIds.y, 0.0, float(SKINNING_BONES - 1)));
    int b2 = int(clamp(vertexBoneIds.z, 0.0, float(SKINNING_BONES - 1)));
    int b3 = int(clamp(vertexBoneIds.w, 0.0, float(SKINNING_BONES - 1)));
    vec4 skinned = vertexBoneWeights.x * (boneMatrices[b0] * p)
                 + vertexBoneWeights.y * (boneMatrices[b1] * p)
                 + vertexBoneWeights.z * (boneMatrices[b2] * p)
                 + vertexBoneWeights.w * (boneMatrices[b3] * p);
    vec3 n = vertexBoneWeights.x * (mat3(boneMatrices[b0]) * vertexNormal)
           + vertexBoneWeights.y * (mat3(boneMatrices[b1]) * vertexNormal)
           + vertexBoneWeights.z * (mat3(boneMatrices[b2]) * vertexNormal)
           + vertexBoneWeights.w * (mat3(boneMatrices[b3]) * vertexNormal);
    vec4 worldPosition = matModel * skinned;
    fragTexCoord = vertexTexCoord;
    fragPosition = worldPosition.xyz;
    fragColor = vertexColor;
    fragNormal = normalize(mat3(matNormal) * n);
    gl_Position = mvp * skinned;
}
