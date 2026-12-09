#version 120
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */
// CORE_BONE_CAPACITY is injected by CoreLoadShaders from core/config.h.
// SKINNING_BONES may be defined ahead of this file (by a project loader) to shrink the bone
// array for GPUs with a small vertex-uniform budget -- GLSL 1.20 guarantees only 512 components,
// so 24 bones + 4 matrices fits where the full 64-bone capacity (1088 floats) does not. A rig
// with more bones than SKINNING_BONES must then be skinned on the CPU.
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
uniform mat4 clipTransform;
varying float fragClipHeight;
uniform mat4 boneMatrices[SKINNING_BONES];
varying vec2 fragTexCoord;
varying vec4 fragColor;
varying vec3 fragNormal;
varying vec3 fragPosition; // world position, for world-space lighting fragment shaders
varying float fragHeight; // world height, for sprite_bake's height pass
void main()
{
    vec4 p=vec4(vertexPosition,1.0);
    // Bone ids are clamped into the declared array so a SKINNING_BONES override smaller than the
    // rig (or a hostile id) can never index out of bounds; with the default capacity every valid
    // id is already in range and the clamp is a no-op. The clamp runs in float space: GLSL 1.20
    // has no integer clamp overload, and bone ids are exact small integers in float.
    int b0=int(clamp(vertexBoneIds.x,0.0,float(SKINNING_BONES-1)));
    int b1=int(clamp(vertexBoneIds.y,0.0,float(SKINNING_BONES-1)));
    int b2=int(clamp(vertexBoneIds.z,0.0,float(SKINNING_BONES-1)));
    int b3=int(clamp(vertexBoneIds.w,0.0,float(SKINNING_BONES-1)));
    vec4 skinned=vertexBoneWeights.x*(boneMatrices[b0]*p)
               +vertexBoneWeights.y*(boneMatrices[b1]*p)
               +vertexBoneWeights.z*(boneMatrices[b2]*p)
               +vertexBoneWeights.w*(boneMatrices[b3]*p);
    // Bones assumed rigid/uniform-scale: the 3x3 part of each bone matrix skins the normal
    // the same way it skins the position, with no per-bone inverse-transpose.
    vec3 n=vertexBoneWeights.x*(mat3(boneMatrices[b0])*vertexNormal)
          +vertexBoneWeights.y*(mat3(boneMatrices[b1])*vertexNormal)
          +vertexBoneWeights.z*(mat3(boneMatrices[b2])*vertexNormal)
          +vertexBoneWeights.w*(mat3(boneMatrices[b3])*vertexNormal);
    vec4 worldPosition=matModel*skinned;
    fragClipHeight=(clipTransform*skinned).y;
    fragTexCoord=vertexTexCoord;
    fragPosition=worldPosition.xyz;
    fragHeight=worldPosition.y;
    fragColor=vertexColor;
    fragNormal=normalize(mat3(matNormal)*n);
    gl_Position=mvp*skinned;
}
