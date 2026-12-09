/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_ANIMATION_H
#define CORE_ANIMATION_H
#include "skeleton.h"
typedef struct ActorClip
{
    const ModelAnimation *animation;
    float fps;
} ActorClip;
typedef struct ActorAimJoint
{
    int bone;
    float weight;
} ActorAimJoint;
typedef struct ActorAim
{
    const ActorAimJoint *joints;
    int count;
    Vector3 up, side;
    float maxYaw, maxPitch, response;
} ActorAim;
/* One slot of the inline pose memo: the local-space conversion of one animation frame, keyed by
   (animation pointer, frame). Walk cycles re-sample the same two or three frames every tick, so
   caching them removes most RigToLocal work. Inline and heap-free on purpose: an Actor is copied
   by value, and the memo copies with it. Valid only while the borrowed clips stay immutable. */
typedef struct ActorPoseMemo
{
    const ModelAnimation *anim;
    int frame;
    Transform local[CORE_BONE_CAPACITY];
    bool valid;
} ActorPoseMemo;
typedef struct Actor
{
    Model *model;
    const ActorClip *clips;
    int clipCount, clip;
    CoreSkeleton skeleton;
    double time;
    bool loop, blending, holding;
    int blendClip, blendFrame;
    float blendTime, blendDuration;
    Transform previous[CORE_BONE_CAPACITY], current[CORE_BONE_CAPACITY], blendFrom[CORE_BONE_CAPACITY];
    Transform renderLocal[CORE_BONE_CAPACITY], renderGlobal[CORE_BONE_CAPACITY];
    Matrix matrices[CORE_BONE_CAPACITY];
    bool hidden[CORE_BONE_CAPACITY], corrected[CORE_BONE_CAPACITY];
    Quaternion corrections[CORE_BONE_CAPACITY];
    ActorAim aim;
    float lookYaw, lookPitch, targetYaw, targetPitch, previousYaw, previousPitch;
    bool cpuSkinning, cpuStreamed;
    ActorPoseMemo memo[2]; /* 2-slot LRU-ish memo for FrameLocal; evicted by frame parity */
} Actor;
/* Borrows model, clips and aim joint storage. Each Actor owns its playback/pose state. */
bool ActorInit(Actor *a, Model *model, const ActorClip *clips, int clipCount);
void ActorSetCpuSkinning(Actor *a, bool enabled);
void ActorSkinMeshCpu(const Mesh *m, const Matrix *boneMatrices, int boneCount);
int ActorBone(const Actor *a, const char *name);
bool ActorPlay(Actor *a, int clip, bool loop);
bool ActorAnimDone(const Actor *a);
bool ActorBlendToIdle(Actor *a, int destinationClip, int destinationFrame, float duration);
bool ActorPoseFrames(Actor *a, int clip, int frameA, int frameB, float alpha);
void ActorUpdate(Actor *a, float dt);
void ActorLookAt(Actor *a, Vector3 from, Vector3 target, float bodyYaw);
/* Evaluate then upload immediately before drawing this instance of a shared Model. */
void ActorUploadPose(Actor *a, float interpolationAlpha);
/* Explicit componentwise matrix interpolation; NOT rotation-preserving pose blending. */
Matrix ActorMatLerp(Matrix a, Matrix b, float alpha);
#endif
