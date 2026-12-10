/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "core/animation.h"
#include "core/canvas.h"
#include "core/engine.h"
#include "core/file.h"
#include "core/font.h"
#include "core/frame_uniforms.h"
#include "core/math.h"
#include "core/mesh_builder.h"
#include "core/render_target.h"
#include "core/shader.h"
#include "core/world_draw.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    SKIN,
    TEXTURED,
    DEPTH,
    LITPROP,
    SHADER_COUNT
};
typedef struct Project
{
    Shader shaders[SHADER_COUNT];
    FrameUniforms uniforms;
    Model character, ground;
    ModelAnimation *animations;
    ActorClip *clips;
    int animationCount;
    Actor actor;
    ActorAimJoint aimJoint;
    Camera3D camera;
    Vector3 camTarget;
    float camYaw, camPitch, camDistance;
    RenderTexture scene, depthView;
    float nearPlane, farPlane;
    int width, height, draws, updates, failures, activeClip;
    bool smoke, showDepth, capture, look, hide, fix;
    unsigned char *firstImage;
    float *originalVertices;
    size_t vertexBytes;
    CoreFont font;
    TrenchCanvas *canvas;
    EngineInput uiInput;
    float uiSlider;
    bool uiPaused;
} Project;
static void Check(Project *p, bool ok, const char *message)
{
    TraceLog(ok ? LOG_INFO : LOG_ERROR, "CHECK %s: %s", message, ok ? "PASS" : "FAIL");
    if (!ok)
        p->failures++;
}

static void InputCheck(Project *p)
{
    EngineInput pending = {0}, frame = {0};
    frame.mouseDelta = (Vector2){3, 4};
    frame.pressed[KEY_SPACE] = true;
    frame.down[KEY_W] = true;
    EngineInputAccumulate(&pending, &frame);
    frame.mouseDelta = (Vector2){2, -1};
    frame.pressed[KEY_SPACE] = false;
    EngineInputAccumulate(&pending, &frame);
    Check(p, pending.mouseDelta.x == 5 && pending.mouseDelta.y == 3 && pending.pressed[KEY_SPACE],
          "input accumulated through zero-update frames");
    EngineInputDrain(&pending);
    Check(p,
          !pending.pressed[KEY_SPACE] && pending.mouseDelta.x == 0 && pending.mouseDelta.y == 0 &&
              pending.down[KEY_W],
          "later updates see held keys, no repeated edge or mouse delta");
}

/* ---- skinless HUD: TrenchCanvas computes the layout, CoreFont draws every pixel -------------- */
static Rectangle HudRect(CanvasRect r)
{
    return (Rectangle){r.x, r.y, r.width, r.height};
}

/* One full HUD frame: a padded column carries the control panel, a grow spacer pushes the dock
   row to the bottom, and a grow spacer inside that row right-aligns the two tiles. */
static void HudLayout(Project *p, CanvasInput input)
{
    TrenchCanvas *c = p->canvas;
    CanvasBegin(c, (float)GetScreenWidth(), (float)GetScreenHeight(), input);
    CanvasBoxBegin(c, CanvasHashStr("hud"),
                   (CanvasStyle){.axis = CANVAS_AXIS_COLUMN, .width = (float)GetScreenWidth(),
                                 .height = (float)GetScreenHeight(), .padLeft = 24, .padTop = 64,
                                 .padRight = 24, .padBottom = 24, .gap = 12});
    CanvasBoxBegin(c, CanvasHashStr("panel"),
                   (CanvasStyle){.axis = CANVAS_AXIS_COLUMN, .width = 260, .height = 116, .padLeft = 10,
                                 .padTop = 10, .padRight = 10, .padBottom = 10, .gap = 8, .clip = true});
    CanvasBoxBegin(c, CanvasHashStr("title"), (CanvasStyle){.width = -1, .height = 20});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("controls"),
                   (CanvasStyle){.axis = CANVAS_AXIS_ROW, .width = -1, .height = 32, .gap = 8});
    CanvasBoxBegin(c, CanvasHashStr("play"),
                   (CanvasStyle){.width = 0, .height = 32, .grow = 1, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("pause"),
                   (CanvasStyle){.width = 0, .height = 32, .grow = 1, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("depth"),
                   (CanvasStyle){.width = -1, .height = 28, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("spacer"), (CanvasStyle){.width = 0, .height = 0, .grow = 1});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("dockrow"),
                   (CanvasStyle){.axis = CANVAS_AXIS_ROW, .width = -1, .height = 72, .gap = 8});
    CanvasBoxBegin(c, CanvasHashStr("dockspacer"),
                   (CanvasStyle){.width = 0, .height = 72, .grow = 1});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("status"), (CanvasStyle){.width = 110, .height = 72});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("transport"),
                   (CanvasStyle){.axis = CANVAS_AXIS_ROW, .width = 150, .height = 72, .padLeft = 6,
                                 .padTop = 6, .padRight = 6, .padBottom = 6, .gap = 6});
    CanvasBoxBegin(c, CanvasHashStr("prev"),
                   (CanvasStyle){.width = 0, .height = 60, .grow = 1, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("pause2"),
                   (CanvasStyle){.width = 0, .height = 60, .grow = 1, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxBegin(c, CanvasHashStr("next"),
                   (CanvasStyle){.width = 0, .height = 60, .grow = 1, .interactive = true});
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasBoxEnd(c);
    CanvasEnd(c);
}

static void HudAct(Project *p)
{
    TrenchCanvas *c = p->canvas;
    if (CanvasClicked(c, CanvasHashStr("play")))
    {
        p->activeClip = 2;
        p->uiPaused = false;
        ActorPlay(&p->actor, 2, true);
    }
    if (CanvasClicked(c, CanvasHashStr("pause")) || CanvasClicked(c, CanvasHashStr("pause2")))
        p->uiPaused = !p->uiPaused;
    if (CanvasClicked(c, CanvasHashStr("depth")))
        p->showDepth = !p->showDepth;
    if (CanvasClicked(c, CanvasHashStr("prev")))
    {
        p->activeClip = (p->activeClip + p->animationCount - 1) % p->animationCount;
        p->uiPaused = false;
        ActorPlay(&p->actor, p->activeClip, true);
    }
    if (CanvasClicked(c, CanvasHashStr("next")))
    {
        p->activeClip = (p->activeClip + 1) % p->animationCount;
        p->uiPaused = false;
        ActorPlay(&p->actor, p->activeClip, true);
    }
}

static void HudButton(Project *p, const char *id, const char *label)
{
    CanvasId box = CanvasHashStr(id);
    CanvasRect r = CanvasGetRect(p->canvas, box);
    Color fill = {52, 62, 84, 255};
    if (CanvasActive(p->canvas, box))
        fill = (Color){30, 36, 50, 255};
    else if (CanvasHovered(p->canvas, box))
        fill = (Color){74, 88, 118, 255};
    CoreFontDrawRect(&p->font, HudRect(r), fill);
    Vector2 size = CoreFontMeasure(&p->font, label, 16, 1);
    CoreFontDrawText(&p->font, label,
                     (Vector2){r.x + (r.width - size.x) * 0.5f, r.y + (r.height - size.y) * 0.5f}, 16, 1,
                     WHITE);
}

/* The border stretches one atlas glyph cell as a nine-slice: the compiled font owns no chrome. */
static void HudBorder(Project *p, CanvasRect r, Color tint)
{
    int glyph = CoreFontGlyphIndex(&p->font, 'A');
    if (glyph >= 0)
        CoreFontDrawNineSlice(&p->font, p->font.atlas, p->font.srcRects[glyph], 1, 1, 1, 1, HudRect(r),
                              tint);
}

static void HudDraw(Project *p)
{
    TrenchCanvas *c = p->canvas;
    CanvasRect panel = CanvasGetRect(c, CanvasHashStr("panel"));
    CoreFontDrawRect(&p->font, HudRect(panel), (Color){32, 38, 52, 235});
    HudBorder(p, panel, (Color){120, 140, 170, 255});
    CanvasRect title = CanvasGetRect(c, CanvasHashStr("title"));
    CoreFontDrawText(&p->font, "Core UI \xE2\x80\x94 GL 2.1", (Vector2){title.x, title.y}, 16, 1, WHITE);
    HudButton(p, "play", "Play move");
    HudButton(p, "pause", p->uiPaused ? "Resume" : "Pause");
    HudButton(p, "depth", p->showDepth ? "Depth: on" : "Depth: off");
    CanvasRect status = CanvasGetRect(c, CanvasHashStr("status"));
    CoreFontDrawRect(&p->font, HudRect(status), (Color){32, 38, 52, 235});
    HudBorder(p, status, (Color){120, 140, 170, 255});
    CoreFontDrawText(&p->font, "GL 2.1", (Vector2){status.x + 6, status.y + 4}, 14, 1, WHITE);
    Rectangle bar = {status.x + 6, status.y + status.height - 15, status.width - 12, 9};
    CoreFontDrawRect(&p->font, bar, (Color){20, 24, 32, 255});
    CoreFontDrawRect(&p->font, (Rectangle){bar.x, bar.y, bar.width * p->uiSlider, bar.height},
                     (Color){90, 160, 220, 255});
    CanvasRect transport = CanvasGetRect(c, CanvasHashStr("transport"));
    CoreFontDrawRect(&p->font, HudRect(transport), (Color){32, 38, 52, 235});
    HudBorder(p, transport, (Color){120, 140, 170, 255});
    HudButton(p, "prev", "<");
    HudButton(p, "pause2", "||");
    HudButton(p, "next", ">");
}

static bool Resize(Project *p)
{
    int w = GetRenderWidth(), h = GetRenderHeight();
    if (w < 1 || h < 1)
        return true;
    if (w == p->width && h == p->height)
        return true;
    RenderTexture scene = {0}, depth = {0};
    if (!MakeRT(&scene, w, h, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, true))
        return false;
    if (!MakeRT(&depth, w, h, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, false))
    {
        CoreUnloadRT(&scene);
        return false;
    }
    CoreUnloadRT(&p->scene);
    CoreUnloadRT(&p->depthView);
    p->scene = scene;
    p->depthView = depth;
    p->width = w;
    p->height = h;
    free(p->firstImage);
    p->firstImage = NULL;
    return true;
}
static void PoseCheck(Project *p)
{
    Actor *a = &p->actor;
    ActorPoseFrames(a, 2, 0, 0, 0);
    ActorUploadPose(a, 1);
    Matrix own[CORE_BONE_CAPACITY];
    memcpy(own, a->matrices, sizeof own);
    UpdateModelAnimationBones(p->character, p->animations[2], 0);
    float maximum = 0;
    for (int b = 0; b < a->skeleton.count; b++)
    {
        float16 x = MatrixToFloatV(own[b]), y = MatrixToFloatV(p->character.meshes[0].boneMatrices[b]);
        for (int k = 0; k < 16; k++)
            maximum = fmaxf(maximum, fabsf(x.v[k] - y.v[k]));
    }
    Check(p, maximum < 0.001f, "raymath pose matrices match raylib reference");
    ActorPlay(a, 2, true);
    ActorUpdate(a, 0.2f);
    ActorBlendToIdle(a, 0, 0, 0.1f);
    ActorUpdate(a, 0.2f);
    Transform held = a->current[0];
    ActorUpdate(a, 0.5f);
    Check(p, ActorAnimDone(a) && !memcmp(&held, &a->current[0], sizeof held),
          "blend holds explicitly selected destination frame");
    ActorPlay(a, 3, false);
    ActorUpdate(a, 20);
    Check(p, ActorAnimDone(a), "one-shot clip completion");
    ActorPlay(a, 2, true);
    Transform globals[CORE_BONE_CAPACITY];
    RigToGlobal(&a->skeleton, a->current, globals);
    int bone = ActorBone(a, "body_up");
    Vector3 pivot = globals[bone].translation;
    RigBoneLook(&a->skeleton, globals, bone, 0.5f, 0.2f, (Vector3){0, 1, 0}, (Vector3){1, 0, 0});
    Check(p, Vector3Distance(pivot, globals[bone].translation) < 0.0001f,
          "look rotation preserves posed pivot");
    RigBoneHide(&a->skeleton, globals, bone);
    bool collapsed = true;
    for (int b = 0; b < a->skeleton.count; b++)
        if (RigIsDescendant(&a->skeleton, b, bone))
            collapsed &= Vector3Distance(globals[b].translation, pivot) < 0.0001f &&
                         Vector3LengthSqr(globals[b].scale) == 0;
    Check(p, collapsed, "hide collapses selected bone chain");
}
static void UpdateOrbitCamera(Project *p)
{
    float cp = cosf(p->camPitch);
    Vector3 offset = {
        p->camDistance * cp * sinf(p->camYaw),
        p->camDistance * sinf(p->camPitch),
        p->camDistance * cp * cosf(p->camYaw),
    };
    p->camera.position = Vector3Add(p->camTarget, offset);
    p->camera.target = p->camTarget;
    p->camera.up = (Vector3){0.0f, 1.0f, 0.0f};
    p->camera.fovy = 60.0f;
    p->camera.projection = CAMERA_PERSPECTIVE;
}

static bool Init(void *context)
{
    Project *p = context;
    const ShaderFile shaders[] = {{"core/shaders/skinning.vs", "core/shaders/textured.fs"},
                                  {NULL, "core/shaders/textured.fs"},
                                  {NULL, "tests/integration/core/shaders/depth_preview.fs"},
                                  {"core/shaders/lit.vs", "tests/integration/core/shaders/lit_probe.fs"}};
    if (!CoreLoadShaders(shaders, SHADER_COUNT, p->shaders))
        return false;
    if (p->shaders[SKIN].locs[SHADER_LOC_BONE_MATRICES] < 0 ||
        p->shaders[SKIN].locs[SHADER_LOC_VERTEX_BONEIDS] < 0 ||
        p->shaders[SKIN].locs[SHADER_LOC_VERTEX_BONEWEIGHTS] < 0)
    {
        TraceLog(LOG_ERROR, "Required GPU skinning interface absent");
        return false;
    }
    /* Static-mesh counterpart of skinning.vs must expose the vertex shader's normal interface
       while asking for no bone matrices. */
    Check(p,
          p->shaders[LITPROP].locs[SHADER_LOC_VERTEX_NORMAL] >= 0 &&
              p->shaders[LITPROP].locs[SHADER_LOC_MATRIX_NORMAL] >= 0,
          "unskinned lit shader carries world-space normals");
    Check(p, p->shaders[LITPROP].locs[SHADER_LOC_BONE_MATRICES] < 0,
          "unskinned lit shader asks for no bone matrices");
    FrameUniformDecl uniforms[] = {{"nearPlane", FRAME_FLOAT, 1},
                                   {"farPlane", FRAME_FLOAT, 1},
                                   {"unusedDeclaredUniform", FRAME_VEC3, 1}};
    if (!FrameUniformsInit(&p->uniforms, uniforms, 3))
        return false;
    for (int i = 0; i < SHADER_COUNT; i++)
        if (!FrameUniformsAdd(&p->uniforms, p->shaders[i]))
            return false;
    CoreDepthRange(&p->nearPlane, &p->farPlane);
    char asset[1024];
    const char *model = CoreResolvePath("tests/integration/core/assets/greenman.glb", asset, sizeof asset);
    p->character = model ? LoadModel(model) : (Model){0};
    p->animations = model ? LoadModelAnimations(model, &p->animationCount) : NULL;
    if (p->character.meshCount < 1 || p->animationCount < 4)
        return false;
    p->clips = calloc((size_t)p->animationCount, sizeof(*p->clips));
    if (!p->clips)
        return false;
    /* Explicit rate: this raylib glTF loader samples clips every 17 milliseconds. No core format policy. */
    for (int i = 0; i < p->animationCount; i++)
        p->clips[i] = (ActorClip){&p->animations[i], 1000.0f / 17.0f};
    if (!ActorInit(&p->actor, &p->character, p->clips, p->animationCount))
        return false;
    for (int i = 0; i < p->character.materialCount; i++)
        p->character.materials[i].shader = p->shaders[SKIN];
    bool textured = false;
    for (int i = 0; i < p->character.materialCount; i++)
    {
        Texture t = p->character.materials[i].maps[MATERIAL_MAP_DIFFUSE].texture;
        if (t.width > 1 && t.height > 1)
            textured = true;
    }
    Check(p, textured, "native model contains an actual diffuse texture");
    p->aimJoint = (ActorAimJoint){ActorBone(&p->actor, "body_up"), 1};
    if (p->aimJoint.bone < 0)
        return false;
    p->actor.aim.joints = &p->aimJoint;
    p->actor.aim.count = 1;
    p->actor.corrections[p->aimJoint.bone] = QuaternionFromAxisAngle((Vector3){0, 0, 1}, 0.25f);
    MB mb;
    if (!MBInit(&mb, 0))
        return false;
    Vector3 positions[] = {{-12, -0.005f, -12}, {-12, -0.005f, 12}, {12, -0.005f, -12}, {12, -0.005f, 12}};
    Vector2 uv[] = {{0, 0}, {0, 12}, {12, 0}, {12, 12}};
    bool built = EmitQuadN(&mb, positions, (Vector3){0, 1, 0}, uv) && MBModel(&mb, &p->ground);
    MBFree(&mb);
    if (!built)
        return false;
    p->ground.materials[0].shader = p->shaders[TEXTURED];
    p->camTarget = (Vector3){0.0f, 1.0f, 0.0f};
    p->camYaw = 0.6747f;
    p->camPitch = 0.28f;
    p->camDistance = 6.6f;
    UpdateOrbitCamera(p);
    p->showDepth = true;
    p->capture = !p->smoke;
    if (p->capture)
        DisableCursor();
    if (!Resize(p))
        return false;
    RenderTexture onlyDepth = {0};
    Check(p, MakeRT(&onlyDepth, 32, 32, 0, true), "depth-only target completeness");
    CoreUnloadRT(&onlyDepth);
    {   // GLSL has no #include; CoreLoadShaders expands one. The probe calls a function defined
        // only in the included file, so it links only if the paste happened.
        Shader included = {0};
        ShaderFile probe[] = {{NULL, "tests/integration/core/shaders/include_probe.fs"}};
        Check(p, CoreLoadShaders(probe, 1, &included), "shader include is expanded before compiling");
        CoreUnloadShaders(&included, 1);
        Shader missing = {0};
        ShaderFile absent[] = {{NULL, "tests/integration/core/shaders/include_missing.fs"}};
        Check(p, !CoreLoadShaders(absent, 1, &missing), "shader include of a missing file fails");
    }
    p->activeClip = 2;
    ActorPlay(&p->actor, 2, true);
    p->uiSlider = 0.65f;
    if (!CoreFontLoadDefault(&p->font))
        return false;
    p->canvas = CanvasCreate(64 * 1024);
    if (!p->canvas)
        return false;
    p->vertexBytes = (size_t)p->character.meshes[0].vertexCount * 3 * sizeof(float);
    p->originalVertices = malloc(p->vertexBytes);
    if (!p->originalVertices)
        return false;
    memcpy(p->originalVertices, p->character.meshes[0].animVertices, p->vertexBytes);
    if (p->smoke)
    {
        InputCheck(p);
        PoseCheck(p);
    }
    return p->failures == 0 && CoreCheckGraphicsErrors("project initialization");
}
static void FrameInput(void *context, const EngineInput *frame)
{
    Project *p = context;
    p->uiInput = *frame;
    if (frame->pressed[KEY_TAB])
    {
        p->capture = !p->capture;
        if (p->capture)
            DisableCursor();
        else
            EnableCursor();
    }
}
static bool Update(void *context, double dt, const EngineInput *in)
{
    Project *p = context;
    p->updates++;
    if (p->failures || in->pressed[KEY_ESCAPE] || (p->smoke && p->draws >= 100))
        return false;
    if (in->pressed[KEY_F1])
        p->showDepth = !p->showDepth;
    if (in->pressed[KEY_L])
        p->look = !p->look;
    if (in->pressed[KEY_H])
        p->hide = !p->hide;
    if (in->pressed[KEY_F])
        p->fix = !p->fix;
    if (in->pressed[KEY_ONE])
    {
        p->activeClip = (p->activeClip + 1) % p->animationCount;
        ActorPlay(&p->actor, p->activeClip, true);
    }
    if (in->pressed[KEY_TWO])
        ActorPlay(&p->actor, 3, false);
    if (in->pressed[KEY_THREE])
        ActorBlendToIdle(&p->actor, 0, 0, 0.3f);
    if (p->smoke)
    {
        p->camYaw += 0.35f * (float)dt;
    }
    else
    {
        if (p->capture)
        {
            p->camYaw -= in->mouseDelta.x * 0.003f;
            p->camPitch += in->mouseDelta.y * 0.003f;
            if (p->camPitch > 1.3f)
                p->camPitch = 1.3f;
            if (p->camPitch < -0.4f)
                p->camPitch = -0.4f;
        }
        float speed = (in->down[KEY_LEFT_SHIFT] ? 8.0f : 3.5f) * (float)dt;
        Vector3 fwd = {sinf(p->camYaw), 0.0f, cosf(p->camYaw)};
        Vector3 right = {cosf(p->camYaw), 0.0f, -sinf(p->camYaw)};
        float moveFwd = (float)(in->down[KEY_S] - in->down[KEY_W]);
        float moveRight = (float)(in->down[KEY_D] - in->down[KEY_A]);
        float moveUp = (float)(in->down[KEY_SPACE] - in->down[KEY_LEFT_CONTROL]);
        p->camTarget = Vector3Add(p->camTarget, Vector3Scale(fwd, moveFwd * speed));
        p->camTarget = Vector3Add(p->camTarget, Vector3Scale(right, moveRight * speed));
        p->camTarget.y += moveUp * speed;
    }
    UpdateOrbitCamera(p);
    if (p->look)
        ActorLookAt(&p->actor, (Vector3){0, 1.2f, 0}, p->camera.position, 0);
    else
        p->actor.targetYaw = p->actor.targetPitch = 0;
    p->actor.hidden[p->aimJoint.bone] = p->hide;
    p->actor.corrected[p->aimJoint.bone] = p->fix;
    if (!p->uiPaused)
        ActorUpdate(&p->actor, (float)dt);
    return true;
}
static void Readback(Project *p)
{
    Image color = LoadImageFromTexture(p->scene.texture);
    ImageFlipVertical(&color);
    Color *pixels = LoadImageColors(color);
    size_t n = (size_t)color.width * (size_t)color.height;
    if (!p->firstImage)
    {
        p->firstImage = malloc(n * sizeof(Color));
        if (p->firstImage)
            memcpy(p->firstImage, pixels, n * sizeof(Color));
        ExportImage(color, "build/core/scene0.png");
    }
    else
    {
        int changed = 0;
        for (size_t i = 0; i < n; i++)
            if (p->firstImage && memcmp(p->firstImage + i * sizeof(Color), pixels + i, 3))
                changed++;
        TraceLog(LOG_INFO, "Animated scene changed pixels: %d", changed);
        Check(p, changed > 100, "textured animation changes rendered pixels");
        ExportImage(color, "build/core/scene1.png");
        Check(p, !memcmp(p->originalVertices, p->character.meshes[0].animVertices, p->vertexBytes),
              "GPU animation leaves CPU animated vertices unchanged");
        Image depth = LoadImageFromTexture(p->depthView.texture);
        ImageFlipVertical(&depth);
        Color *d = LoadImageColors(depth);
        int low = 255, high = 0;
        for (size_t i = 0; i < n; i++)
        {
            if (d[i].r < low)
                low = d[i].r;
            if (d[i].r > high)
                high = d[i].r;
        }
        Check(p, high - low > 50, "sampled scene depth has foreground and background");
        ExportImage(depth, "build/core/depth.png");
        UnloadImageColors(d);
        UnloadImage(depth);
    }
    UnloadImageColors(pixels);
    UnloadImage(color);
}
static void Draw(void *context, float alpha)
{
    Project *p = context;
    if (!Resize(p))
    {
        p->failures++;
        return;
    }
    Vector3 unused = {1, 2, 3};
    const void *values[] = {&p->nearPlane, &p->farPlane, &unused};
    FrameUniformsBind(&p->uniforms, values);
    ActorUploadPose(&p->actor, alpha);
    BeginTextureMode(p->scene);
    ClearBackground((Color){24, 31, 45, 255});
    BeginMode3D(p->camera);
    WorldSurf surfaces[] = {{&p->ground, MatrixIdentity(), (Color){105, 122, 140, 255}},
                            {&p->character, MatrixIdentity(), WHITE}};
    DrawWorldSurfaces(surfaces, 2, NULL);
    DrawGrid(24, 1);
    EndMode3D();
    EndTextureMode();
    BeginTextureMode(p->depthView);
    ClearBackground(BLACK);
    BeginShaderMode(p->shaders[DEPTH]);
    DrawTexturePro(p->scene.depth, (Rectangle){0, 0, (float)p->width, -(float)p->height},
                   (Rectangle){0, 0, (float)p->width, (float)p->height}, (Vector2){0}, 0, WHITE);
    EndShaderMode();
    EndTextureMode();
    ClearBackground(BLACK);
    DrawTexturePro(p->scene.texture, (Rectangle){0, 0, (float)p->width, -(float)p->height},
                   (Rectangle){0, 0, (float)GetScreenWidth(), (float)GetScreenHeight()}, (Vector2){0}, 0,
                   WHITE);
    if (p->showDepth)
    {
        DrawTexturePro(p->depthView.texture, (Rectangle){0, 0, (float)p->width, -(float)p->height},
                       (Rectangle){GetScreenWidth() - 270, 60, 250, 150}, (Vector2){0}, 0, WHITE);
        DrawText("Sampled depth", GetScreenWidth() - 270, 38, 18, WHITE);
    }
    DrawText("CORE TEST | Textured GPU skinning / sampleable depth", 16, 12, 20, WHITE);
    DrawText("WASD move | Space/Ctrl up/down | Shift fast | Tab mouse | Esc exit", 16, GetScreenHeight() - 76,
             16, WHITE);
    DrawText("1 clip | 2 one-shot | 3 blend to frame 0 | L aim | H hide | F fix", 16, GetScreenHeight() - 54,
             16, WHITE);
    DrawText("F1 depth", 16, GetScreenHeight() - 32, 16, WHITE);
    CanvasInput canvasInput = {0};
    canvasInput.mouseX = p->uiInput.mousePosition.x;
    canvasInput.mouseY = p->uiInput.mousePosition.y;
    canvasInput.wheelY = p->uiInput.wheel;
    canvasInput.mouseDown = p->uiInput.mouseDown[MOUSE_BUTTON_LEFT];
    canvasInput.mousePressed = p->uiInput.mousePressed[MOUSE_BUTTON_LEFT];
    canvasInput.mouseReleased = p->uiInput.mouseReleased[MOUSE_BUTTON_LEFT];
    if (p->smoke)
    {
        /* Deterministic pointer choreography over the laid-out HUD: press and release the play
           button, then the depth toggle, so the screenshots catch hover, active and clicked. */
        if (p->draws == 4)
        {
            canvasInput.mouseX = 92;
            canvasInput.mouseY = 118;
            canvasInput.mouseDown = canvasInput.mousePressed = true;
        }
        else if (p->draws == 5)
        {
            canvasInput.mouseX = 92;
            canvasInput.mouseY = 118;
            canvasInput.mouseReleased = true;
        }
        else if (p->draws == 20)
        {
            canvasInput.mouseX = 154;
            canvasInput.mouseY = 156;
            canvasInput.mouseDown = canvasInput.mousePressed = true;
        }
        else if (p->draws == 21)
        {
            canvasInput.mouseX = 154;
            canvasInput.mouseY = 156;
            canvasInput.mouseReleased = true;
        }
    }
    HudLayout(p, canvasInput);
    HudAct(p);
    HudDraw(p);
    if (p->smoke && (p->draws == 3 || p->draws == 6 || p->draws == 35))
    {
        Image uiCapture = LoadImageFromScreen();
        const char *path = p->draws == 3   ? "build/core/ui.png"
                           : p->draws == 6 ? "build/core/ui-menu-moving.png"
                                           : "build/core/ui-menu.png";
        ExportImage(uiCapture, path);
        UnloadImage(uiCapture);
    }
    if (p->smoke && (!p->firstImage || p->draws == 90))
        Readback(p);
    if (!CoreCheckGraphicsErrors("frame"))
        p->failures++;
    p->draws++;
}
static void Shutdown(void *context)
{
    Project *p = context;
    if (p->smoke)
    {
        Check(p, p->draws >= 100 && p->updates > 0, "engine loop completed smoke run");
        TraceLog(LOG_INFO, "CORE TEST failures=%d updates=%d draws=%d", p->failures, p->updates, p->draws);
    }
    free(p->firstImage);
    free(p->originalVertices);
    free(p->clips);
    CanvasDestroy(p->canvas);
    CoreFontFree(&p->font);
    FrameUniformsFree(&p->uniforms);
    CoreUnloadRT(&p->scene);
    CoreUnloadRT(&p->depthView);
    /* raylib Model unload doesn't own textures. Release unique asset textures separately. */
    for (int i = 0; i < p->character.materialCount; i++)
    {
        Texture t = p->character.materials[i].maps[MATERIAL_MAP_DIFFUSE].texture;
        bool seen = false;
        for (int j = 0; j < i; j++)
            if (p->character.materials[j].maps[MATERIAL_MAP_DIFFUSE].texture.id == t.id)
                seen = true;
        if (!seen && t.width > 1)
            UnloadTexture(t);
    }
    if (p->character.meshCount)
        UnloadModel(p->character);
    if (p->ground.meshCount)
        UnloadModel(p->ground);
    if (p->animations)
        UnloadModelAnimations(p->animations, p->animationCount);
    CoreUnloadShaders(p->shaders, SHADER_COUNT);
}
int main(int argc, char **argv)
{
    Project project = {0};
    double fixed = 1.0 / 60.0;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "--smoke"))
            project.smoke = true;
        else if (!strcmp(argv[i], "--variable"))
            fixed = 0;
        else if (!strcmp(argv[i], "--slow-fixed"))
            fixed = 1.0 / 20.0;
        else
        {
            fprintf(stderr, "Usage: %s [--smoke] [--variable | --slow-fixed]\n", argv[0]);
            return 1;
        }
    }
    EngineConfig config = {.title = "Core test",
                           .width = 1100,
                           .height = 700,
                           .targetFps = 60,
                           .fixed_dt = fixed,
                           .max_frame_dt = 0.25,
                           /* A smoke run checks itself; nobody needs to see it. */
                           .windowFlags = FLAG_WINDOW_RESIZABLE | (project.smoke ? FLAG_WINDOW_HIDDEN : 0),
                           /* A skinned character drawn into a target whose depth it samples back. */
                           .requirements = {.gpuSkinning = true, .sampleableDepth = true}};
    EngineProject hooks = {Init, FrameInput, Update, Draw, Shutdown};
    int result = EngineRun(&config, &hooks, &project);
    return result || project.failures ? 1 : 0;
}
