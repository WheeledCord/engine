/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

// One check per bug that has been fixed here, so none of them can come back unnoticed. Each one
// asserts on a value read back: a pixel, a rectangle, a return code. Run with no arguments for the
// checks that share one window, and with --runner for the ones that need the engine's own loop.
#define _DEFAULT_SOURCE
#include "core/bin_assets.h"
#include "core/capabilities.h"
#include "core/collision3d.h"
#include "core/engine.h"
#include "core/frame_uniforms.h"
#include "core/mesh_builder.h"
#include "core/render_queue.h"
#include "core/render_target.h"
#include "core/mealy_tick.h"
#include "core/world_draw.h"
#include "core/network.h"
#include "core/net_clock.h"
#include "core/audio.h"
#include "core/particles.h"
#include "core/sprite_sheet.h"
#include "core/texture.h"
#include "core/playback.h"
#include "core/skeleton.h"
#include "core/animation.h"
#include "core/rig_file.h"
#include "core/file.h"
#include "core/font.h"
#include "core/shader.h"
#include "core/waypoints.h"
#include "core/transform.h"
#include "rlgl.h"
#include "external/glad.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

static int failures, checks;
static RenderTexture2D scratch;

static void Check(bool ok, const char *what)
{
    checks++;
    if (!ok)
        printf("FAIL: %s\n", what);
    failures += !ok;
}

// Output lands beside the build when it is there, and in the working directory otherwise.
static const char *Scratch(const char *name)
{
    static char path[256];
    snprintf(path, sizeof path, DirectoryExists("build/core") ? "build/core/%s" : "%s", name);
    return path;
}

static Color Pixel(RenderTexture2D target, int x, int y)
{
    Image image = LoadImageFromTexture(target.texture);
    Color c = GetImageColor(image, x, target.texture.height - 1 - y);
    UnloadImage(image);
    return c;
}

static bool Same(Color a, Color b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

// ---- frame textures keep a texture unit of their own --------------------------------------------
static const char *vertexSource =
    "#version 120\n"
    "attribute vec3 vertexPosition; attribute vec2 vertexTexCoord;\n"
    "uniform mat4 mvp; varying vec2 uv;\n"
    "void main(){ uv = vertexTexCoord; gl_Position = mvp*vec4(vertexPosition,1.0); }\n";
static const char *fragmentSource = "#version 120\n"
                                    "uniform sampler2D frameTex;\n"
                                    "void main(){ gl_FragColor = texture2D(frameTex, vec2(0.5)); }\n";

static void FrameTextureChecks(void)
{
    Shader shader = LoadShaderFromMemory(vertexSource, fragmentSource);
    FrameUniforms uniforms = {0};
    FrameUniformDecl decl = {"frameTex", FRAME_TEXTURE, 1};
    if (!FrameUniformsInit(&uniforms, &decl, 1) || !FrameUniformsAdd(&uniforms, shader))
    {
        Check(false, "frame uniform registry accepts a texture declaration");
        UnloadShader(shader);
        return;
    }
    RenderTexture2D red = LoadRenderTexture(4, 4);
    BeginTextureMode(red);
    ClearBackground(RED);
    EndTextureMode();
    Image greenImage = GenImageColor(4, 4, GREEN);
    Texture2D green = LoadTextureFromImage(greenImage);
    UnloadImage(greenImage);
    Image blueImage = GenImageColor(4, 4, BLUE);
    Texture2D blue = LoadTextureFromImage(blueImage);
    UnloadImage(blueImage);
    const void *values[] = {&red.texture};
    RenderTexture2D target = LoadRenderTexture(64, 64);
    Camera camera = {{0, 0, 5}, {0, 0, 0}, {0, 1, 0}, 45, CAMERA_PERSPECTIVE};
    Model model = LoadModelFromMesh(GenMeshCube(2, 2, 2));
    model.materials[0].shader = shader;

    // Another texture left on a low unit, which is what a previous draw would do.
    rlActiveTextureSlot(1);
    rlEnableTexture(green.id);
    rlActiveTextureSlot(0);
    BeginTextureMode(target);
    ClearBackground(BLACK);
    BeginMode3D(camera);
    FrameUniformsBind(&uniforms, values);
    DrawModel(model, (Vector3){0}, 1, WHITE);
    EndMode3D();
    EndTextureMode();
    Check(Same(Pixel(target, 32, 32), RED), "a model samples the frame texture that was bound");

    // A material map of its own on the unit raylib would have used for the frame texture.
    model.materials[0].maps[MATERIAL_MAP_METALNESS].texture = blue;
    BeginTextureMode(target);
    ClearBackground(BLACK);
    BeginMode3D(camera);
    FrameUniformsBind(&uniforms, values);
    DrawModel(model, (Vector3){0}, 1, WHITE);
    DrawModel(model, (Vector3){0}, 1, WHITE); // and again, in the same batch
    EndMode3D();
    EndTextureMode();
    Check(Same(Pixel(target, 32, 32), RED),
          "the model's own material maps cannot shadow the frame texture");
    model.materials[0].maps[MATERIAL_MAP_METALNESS].texture = (Texture2D){0};

    UnloadModel(model);
    FrameUniformsFree(&uniforms);
    UnloadRenderTexture(target);
    UnloadRenderTexture(red);
    UnloadTexture(green);
    UnloadTexture(blue);
    UnloadShader(shader); // UnloadModel frees material maps only; the shader is the caller's
}

// ---- shader #include expansion is anchored to its own line ---------------------------------------
static void ShaderIncludeChecks(void)
{
    /* A blank line before an #include must not borrow the directive: matching across the newline
       pasted the include twice, and anything it declares is then redefined and fails to compile. */
    /* Scratch returns one static buffer: keep the include path in a local copy of its own. */
    char incPathBuf[256];
    snprintf(incPathBuf, sizeof incPathBuf, "%s", Scratch("regression_include.glsl"));
    const char *incPath = incPathBuf;
    const char *fragPath = Scratch("regression_blank_line.frag");
    FILE *f = fopen(incPath, "w");
    Check(f != NULL, "the include fixture opens");
    if (f)
    {
        fputs("float includedHelper(){ return 1.0; }\n", f);
        fclose(f);
    }
    char frag[600];
    snprintf(frag, sizeof frag,
             "#version 120\n\n#include \"%s\"\nvoid main(){ gl_FragColor = vec4(includedHelper()); }\n",
             incPath);
    f = fopen(fragPath, "w");
    Check(f != NULL, "the blank-line shader fixture opens");
    if (f)
    {
        fputs(frag, f);
        fclose(f);
    }
    ShaderFile files[1] = {{NULL, fragPath}};
    Shader shader = {0};
    Check(CoreLoadShaders(files, 1, &shader), "a blank line before #include expands it exactly once");
    CoreUnloadShaders(&shader, 1);
    remove(incPath);
    remove(fragPath);
}

static void InputChecks(void)
{
    // Captured input must not reach the game, and must not fire later either.
    EngineInput frame = {0}, pending = {0};
    frame.down[KEY_W] = frame.pressed[KEY_W] = true;
    frame.mouseDelta = (Vector2){2, 3};
    EngineInputRoute(&pending, &frame, (EngineInputCapture){.keyboard = true});
    bool blocked = !pending.pressed[KEY_W] && !pending.down[KEY_W] && pending.mouseDelta.y == 3;
    EngineInputDrain(&pending);
    EngineInput release = {0};
    release.down[KEY_W] = true;
    EngineInputRoute(&pending, &release, (EngineInputCapture){0});
    Check(blocked && pending.down[KEY_W] && !pending.pressed[KEY_W],
          "captured keys never reach the game, and do not fire once capture ends");

    CoreMouseCapture mouseCapture = {0};
    Vector2 firstLook = CoreMouseCaptureUpdate(&mouseCapture, true);
    Check(firstLook.x == 0 && firstLook.y == 0,
          "entering relative pointer mode discards its cursor rebase");
    CoreMouseCaptureRelease(&mouseCapture);
    Check(!mouseCapture.active && mouseCapture.width == 0 && mouseCapture.height == 0 &&
              !IsCursorHidden(),
          "releasing relative pointer mode restores the cursor and clears transition state");
    Vector2 absentLook = CoreMouseCaptureUpdate(NULL, true);
    Check(absentLook.x == 0 && absentLook.y == 0,
          "a missing relative pointer owner fails without camera motion");
}

// ---- files ----------------------------------------------------------------------------------------
static void FileChecks(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s", Scratch("regression_binary.dat"));
    FILE *f = fopen(path, "wb");
    const unsigned char expected[] = {0x00, 0x7f, 0xff, 0x31};
    fwrite(expected, 1, sizeof expected, f);
    fclose(f);
    size_t binarySize = 99;
    unsigned char *binary = CoreReadData(path, &binarySize);
    Check(binary && binarySize == sizeof expected && !memcmp(binary, expected, sizeof expected),
          "a binary file keeps embedded zeroes and reports its exact size");
    CoreFreeData(binary);
    binarySize = 99;
    binary = CoreReadData(Scratch("missing_binary.dat"), &binarySize);
    Check(!binary && binarySize == 0, "a missing binary file fails with an empty result");
}

static void TextureChecks(void)
{
    const char *path = Scratch("regression_texture.png");
    Image image = GenImageColor(4, 2, WHITE);
    Check(ExportImage(image, path), "texture fixture exports");
    UnloadImage(image);
    CoreTextureOptions options = CoreTextureOptionsDefault();
    options.mipmaps = true;
    options.filter = TEXTURE_FILTER_TRILINEAR;
    options.wrap = TEXTURE_WRAP_CLAMP;
    Texture2D texture = {0};
    Check(CoreLoadTexture(&texture, path, options) && texture.width == 4 && texture.height == 2 &&
              texture.mipmaps > 1,
          "texture loads with requested mipmaps through the data path");
    CoreUnloadTexture(&texture);
    Check(!texture.id, "texture unload clears its owning handle");
    Check(!CoreLoadTexture(&texture, Scratch("missing_texture.png"), options) && !texture.id,
          "missing texture is rejected and leaves an empty handle");
    Check(!CoreLoadTexture(NULL, path, options), "texture load rejects a NULL destination");
    remove(path);
}

static void ConventionChecks(void)
{
    Transform t = TransformIdentity();
    Check(Vector3Distance(TransformForward(t), (Vector3){0, 0, 1}) < 1e-5f &&
              Vector3Distance(TransformRight(t), (Vector3){-1, 0, 0}) < 1e-5f,
          "an identity transform faces +Z with right along -X");
    TransformLookAt(&t, (Vector3){3, 0, 4}, (Vector3){0, 1, 0});
    Check(Vector3Distance(TransformForward(t), Vector3Normalize((Vector3){3, 0, 4})) < 1e-5f &&
              Vector3Distance(TransformRight(t), (Vector3){-0.8f, 0, 0.6f}) < 1e-5f,
          "look-at faces the target, with right where the camera would strafe");
}

// ---- the runner: its own window, so it runs as a second pass -------------------------------------
typedef struct PacingProbe
{
    double start, idleTime, activeTime;
    int idleFrames, activeFrames;
    bool continuous;
} PacingProbe;
static bool PacingInit(void *context)
{
    ((PacingProbe *)context)->start = GetTime();
    return true;
}
static bool PacingContinuous(void *context) { return ((PacingProbe *)context)->continuous; }
static bool PacingUpdate(void *context, double dt, const EngineInput *input)
{
    (void)input;
    PacingProbe *probe = context;
    double elapsed = GetTime() - probe->start;
    if (elapsed > .5 && elapsed < .95) { probe->idleTime += dt; probe->idleFrames++; }
    probe->continuous = elapsed >= 1;
    if (elapsed > 1.2) { probe->activeTime += dt; probe->activeFrames++; }
    return elapsed < 1.6;
}
static int RunnerChecks(void)
{
    PacingProbe probe = {0};
    EngineApplication app = EngineApplicationDefault();
    app.config.windowFlags = FLAG_WINDOW_HIDDEN;
    app.config.fixed_dt = 0;
    app.config.idleFps = 15;
    app.callbacks.Init = PacingInit;
    app.callbacks.Update = PacingUpdate;
    app.NeedsContinuousFrames = PacingContinuous;
    app.context = &probe;
    Check(EngineRunApplication(&app) == 0 && probe.idleFrames > 2 && probe.activeFrames > 5 &&
              probe.idleTime / probe.idleFrames > .045 && probe.activeTime / probe.activeFrames < .035,
          "idle frame pacing lowers work and continuous activity restores the normal rate");
    app.config.idleFps = -1;
    Check(EngineRunApplication(&app) != 0, "negative idle FPS is rejected before creating a window");
    app.config.idleFps = 0;
    app.config.backgroundFps = -1;
    Check(EngineRunApplication(&app) != 0, "negative background FPS is rejected before creating a window");
    printf("REGRESSION TEST (runner) failures=%d checks=%d\n", failures, checks);
    return failures ? 1 : 0;
}

static void PlaybackChecks(void)
{
    // One rule for where a clip has got to, so skeletal animation and sprite sheets cannot drift
    // apart on it. Four frames at four a second: a second is exactly one time round.
    CoreClip looping = {4, 4.0f, true}, once = {4, 4.0f, false};
    Check(CoreClipFrame(looping, 0.0) == 0 && CoreClipFrame(looping, 0.30) == 1 &&
              CoreClipFrame(looping, 0.80) == 3,
          "a clip runs through its frames at the rate it declares");
    Check(CoreClipFrame(looping, 1.0) == 0 && CoreClipFrame(looping, 1.30) == 1,
          "a looping clip starts over rather than running off the end");
    Check(CoreClipFrame(once, 1.0) == 3 && CoreClipFrame(once, 50.0) == 3,
          "a clip that does not loop holds its last frame");
    Check(CoreClipFrame(looping, -5.0) == 0, "time before the start reads as the first frame");
    Check(CoreClipFrame(looping, INFINITY) == 0 && CoreClipFrame(once, INFINITY) == 3,
          "an infinite elapsed time restarts a loop and holds a once clip, never undefined");
    int from = -1, to = -1;
    float between = -1;
    CoreClipBlend(looping, 0.625, &from, &to, &between);
    Check(from == 2 && to == 3 && between > 0.49f && between < 0.51f,
          "blending reports the frames either side and how far between them");
    CoreClipBlend(looping, 0.875, &from, &to, &between);
    Check(from == 3 && to == 0, "a looping clip blends its last frame back into its first");
    CoreClipBlend(once, 0.875, &from, &to, &between);
    Check(from == 3 && to == 3, "a clip that does not loop has nothing ahead to blend into");
}
static void SpriteSheetChecks(void)
{
    // A cell is taller than what it holds, so drawing it by its bottom edge leaves the subject
    // floating above whatever it is standing on. The anchor is what stops that being guesswork.
    SpriteSheet sheet = {0};
    sheet.meta = (SpriteSheetMeta){96, 112, 4, 3, 10, 10.0f, true, 48, 65};
    Rectangle at = SpriteSheetGroundRect(&sheet, (Vector2){500, 300});
    Check(at.x == 500 - 48 && at.y == 300 - 65,
          "a frame is placed so its ground anchor lands on the point it stands on");
    Check(at.width == 96 && at.height == 112, "a placed frame keeps its own size");
    Check(at.y + sheet.meta.anchorY == 300, "the anchor, not the cell edge, meets the ground");
    // The format carries the anchor through a write and a read.
    const char *path = Scratch("regression_sheet.txt");
    Check(SpriteSheetWriteMeta(path, &sheet.meta), "a sheet writes its metadata");
    char *text = CoreReadFile(path);
    Check(text && strstr(text, "anchorx 48") && strstr(text, "anchory 65"),
          "a written sheet records where its subject meets the ground");
    if (text)
        CoreFreeFile(text);
    // The sheet must answer with the shared rule, not one of its own.
    bool agrees = true;
    for (int i = 0; i < 40; i++)
    {
        double at = i * 0.037;
        agrees &= SpriteSheetFrameAt(&sheet, at) == CoreClipFrame(SpriteSheetClip(&sheet), at);
    }
    Check(agrees, "a sheet reports the same frame the shared clip rule does");
    // A sheet carries its own clock, the way Actor does, so a caller never holds one itself.
    SpriteAnim anim = {0};
    SpriteAnimPlay(&anim, &sheet);
    SpriteAnimUpdate(&anim, 0.25);
    int mid = SpriteAnimFrame(&anim);
    SpriteSheet other = sheet;
    SpriteAnimView(&anim, &other);
    Check(SpriteAnimFrame(&anim) == mid && anim.sheet == &other,
          "changing which view is showing does not restart the motion");
    SpriteAnimPlay(&anim, &sheet);
    Check(SpriteAnimFrame(&anim) == 0, "playing a sheet starts it at its first frame");
    SpriteSheetMeta bad = sheet.meta;
    bad.anchorY = bad.cellHeight + 1;
    Check(!SpriteSheetWriteMeta(path, &bad), "an anchor outside its own cell is refused");
}
/* Draws `draw` into scratch under `camera` over a fixed backdrop and returns the picture. */
static Image TrimShot(Camera2D camera, bool overwrite, void (*draw)(const SpriteSheet *, int), const SpriteSheet *sheet, int which)
{
    BeginTextureMode(scratch);
    ClearBackground(overwrite ? RED : (Color){40, 80, 120, 255});
    BeginMode2D(camera);
    if (overwrite)
    {
        /* Writes every fragment as it is, so a quad's transparent margin shows instead of blending away. */
        rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
        BeginBlendMode(BLEND_CUSTOM);
    }
    draw(sheet, which);
    if (overwrite)
        EndBlendMode();
    EndMode2D();
    EndTextureMode();
    return LoadImageFromTexture(scratch.texture);
}
static void TrimWholeCell(const SpriteSheet *sheet, int which)
{
    Rectangle cell = SpriteSheetFrameRect(sheet, which % 2);
    Rectangle at = SpriteSheetGroundRect(sheet, (Vector2){100, 100});
    if (which < 2)
        DrawTexturePro(sheet->atlas, cell, at, (Vector2){0}, 0, WHITE);
    else /* scaled 3x and turned 30 degrees about the ground anchor, as SpriteSheetDraw places it */
        DrawTexturePro(sheet->atlas, cell, (Rectangle){100, 100, 8 * 3, 8 * 3}, (Vector2){4 * 3, 8 * 3}, 30, WHITE);
}
static void TrimSprite(const SpriteSheet *sheet, int which)
{
    SpritePresentation p = SpritePresentationDefault();
    p.ground = (Vector2){100, 100};
    if (which >= 2) { p.scale = 3; p.rotation = 30; }
    SpriteSheetDraw(sheet, which % 2, p);
}
static void SpriteTrimChecks(void)
{
    // Two 8x8 cells: frame 0 holds a block at (2..4, 3..5) and one pixel of alpha 1 at (5, 6), frame 1
    // nothing. Odd offsets would put a trimmed quad's edges through pixel centres at zoom 0.5.
    Image atlas = GenImageColor(16, 8, BLANK);
    for (int y = 3; y <= 5; y++)
        for (int x = 2; x <= 4; x++)
            ImageDrawPixel(&atlas, x, y, (Color){(unsigned char)(60 * x), (unsigned char)(40 * y), 200, (unsigned char)(x == 3 ? 128 : 255)});
    ImageDrawPixel(&atlas, 5, 6, (Color){255, 255, 255, 1});
    char png[256], meta[256];
    snprintf(png, sizeof png, "%s", Scratch("regression_trim.png"));
    snprintf(meta, sizeof meta, "%s", Scratch("regression_trim.sheet"));
    bool written = ExportImage(atlas, png);
    UnloadImage(atlas);
    SpriteSheetMeta m = {8, 8, 2, 1, 2, 1.0f, true, 4, 8};
    SpriteSheet sheet;
    if (!written || !SpriteSheetWriteMeta(meta, &m) || !SpriteSheetLoad(&sheet, png, meta))
    {
        Check(false, "the trim test sheet loads");
        return;
    }
    Rectangle o = SpriteSheetFrameOpaqueRect(&sheet, 0), none = SpriteSheetFrameOpaqueRect(&sheet, 1);
    Check(o.x == 2 && o.y == 3 && o.width == 4 && o.height == 4,
          "a frame's opaque rectangle bounds every pixel with any alpha, even alpha 1");
    Check(none.width == 0 && none.height == 0 && none.x == 8 && none.y == 0,
          "a frame with no opaque pixel has an empty opaque rectangle at its cell");
    SpriteSheet byHand = {.atlas = sheet.atlas, .meta = m};
    Rectangle whole = SpriteSheetFrameOpaqueRect(&byHand, 1);
    Check(whole.x == 8 && whole.width == 8 && whole.height == 8, "a sheet built by hand draws whole cells");

    // Drawing only the opaque part changes no pixel, at every zoom the games use and turned.
    const float zooms[] = {.5f, 1, 2};
    bool same = true;
    for (int z = 0; z < 3; z++)
        for (int which = 0; which < 4; which++) /* frames 0 and 1: sprite, sprite turned */
        {
            Camera2D camera = {.offset = {3, 5}, .zoom = zooms[z]};
            Image expected = TrimShot(camera, false, TrimWholeCell, &sheet, which);
            Image actual = TrimShot(camera, false, TrimSprite, &sheet, which);
            Color *e = LoadImageColors(expected), *a = LoadImageColors(actual);
            int differ = 0;
            for (int i = 0; i < expected.width * expected.height; i++)
                differ += !Same(e[i], a[i]);
            if (differ)
                printf("trim: zoom %g case %d differs in %d pixels\n", zooms[z], which, differ);
            same &= !differ;
            UnloadImageColors(e); UnloadImageColors(a);
            UnloadImage(expected); UnloadImage(actual);
        }
    Check(same, "a trimmed sprite draws the same pixels as its whole cell");

    // The quad itself covers only the opaque part: under a blend that writes every fragment, the
    // cell's transparent margin and an empty frame leave the backdrop alone. Cell corner (96, 92).
    Camera2D flat = {.zoom = 1};
    {
        Image shot = TrimShot(flat, true, TrimSprite, &sheet, 0);
        ImageFlipVertical(&shot);
        bool margin = Same(GetImageColor(shot, 96, 92), RED) && Same(GetImageColor(shot, 103, 99), RED) &&
                      !Same(GetImageColor(shot, 98, 95), RED);
        UnloadImage(shot);
        shot = TrimShot(flat, true, TrimSprite, &sheet, 1);
        ImageFlipVertical(&shot);
        bool empty = true;
        for (int y = 92; y < 100; y++)
            for (int x = 96; x < 104; x++)
                empty &= Same(GetImageColor(shot, x, y), RED);
        UnloadImage(shot);
        Check(margin, "a sprite's quad stops at its frame's opaque rectangle");
        Check(empty, "an empty sprite frame draws nothing");
    }
    // Where texels do not land on whole pixels, the whole cell is drawn so nothing can change.
    Check(SpriteSheetCanTrim((Vector2){96, 92}, 1) && SpriteSheetCanTrim((Vector2){96, 92}, 2) &&
              !SpriteSheetCanTrim((Vector2){96.5f, 92}, 1) && !SpriteSheetCanTrim((Vector2){96, 92}, 0.5f),
          "trimming is exact only at a whole-pixel corner and a whole-number scale");
    Image half = TrimShot((Camera2D){.zoom = 0.5f}, true, TrimSprite, &sheet, 0);
    ImageFlipVertical(&half);
    Check(!Same(GetImageColor(half, 48, 46), RED), "at zoom 0.5 a sprite still draws its whole cell");
    UnloadImage(half);
    SpriteSheetUnload(&sheet);
}
static void SpritePresentationChecks(void)
{
    SpritePresentation present = SpritePresentationDefault();
    Check(present.scale == 1 && present.tint.r == 255 && !present.flipX && !present.flipY,
          "a sprite presentation defaults to an unflipped white unit-scale sprite");
    SpriteDrawItem items[] = {
        {.presentation = {.layer = 1, .order = 5}, .sequence = 4},
        {.presentation = {.layer = 0, .order = 99}, .sequence = 8},
        {.presentation = {.layer = 1, .order = 5}, .sequence = 2},
        {.presentation = {.layer = 1, .order = 2}, .sequence = 9},
    };
    qsort(items, sizeof items / sizeof *items, sizeof *items, SpriteDrawItemCompare);
    Check(items[0].presentation.layer == 0 && items[1].presentation.order == 2 &&
              items[2].sequence == 2 && items[3].sequence == 4,
          "sprite draw order is layer, then order, then explicit stable sequence");
}
// ---- transport connects two clients and preserves message boundaries ---------------------------
static void NetworkChecks(void)
{
    unsigned char encoded[9];
    CoreNetWriter writer = CoreNetWriterBegin(encoded, sizeof encoded);
    Check(CoreNetWriteU8(&writer, 0x7a) && CoreNetWriteU32(&writer, 0x12345678u) &&
              CoreNetWriteF32(&writer, -3.25f) && writer.size == sizeof encoded,
          "network writer encodes fixed-width values within capacity");
    Check(!CoreNetWriteU8(&writer, 1) && writer.failed,
          "network writer fails without overflowing its destination");
    CoreNetReader reader = CoreNetReaderBegin(encoded, sizeof encoded);
    uint8_t byte = 0;
    uint32_t integer = 0;
    float number = 0.0f;
    Check(CoreNetReadU8(&reader, &byte) && CoreNetReadU32(&reader, &integer) &&
              CoreNetReadF32(&reader, &number) && byte == 0x7a && integer == 0x12345678u &&
              number == -3.25f,
          "network reader reverses the fixed-width wire encoding");
    Check(!CoreNetReadU8(&reader, &byte) && reader.failed,
          "network reader fails safely at the end of a message");

    CoreNetEndpoint server = {0}, clients[2] = {{0}};
    Check(!CoreNetOpenServer(NULL, 0, 2, 2), "network rejects missing endpoint storage");
    Check(!CoreNetOpenServer(&server, 0, 0, 2), "network rejects a server with no peer capacity");
    if (!CoreNetOpenServer(&server, 0, 2, 2))
    {
        Check(false, "network opens a server on an available port");
        return;
    }
    Check(CoreNetPort(&server) != 0, "network reports the operating system assigned port");
    Check(!CoreNetOpenServer(&server, 0, 2, 2), "network cannot overwrite an open endpoint");
    bool opened = CoreNetOpenClient(&clients[0], 2) && CoreNetOpenClient(&clients[1], 2);
    Check(opened, "network opens two clients in one process");
    if (!opened)
    {
        CoreNetClose(&clients[0]);
        CoreNetClose(&clients[1]);
        CoreNetClose(&server);
        return;
    }
    CoreNetPeer clientPeers[2] = {
        CoreNetConnect(&clients[0], "127.0.0.1", CoreNetPort(&server)),
        CoreNetConnect(&clients[1], "127.0.0.1", CoreNetPort(&server)),
    };
    Check(clientPeers[0] != CORE_NET_PEER_NONE && clientPeers[1] != CORE_NET_PEER_NONE,
          "network begins both loopback connections");
    Check(CoreNetConnect(&clients[0], "127.0.0.1", 0) == CORE_NET_PEER_NONE,
          "network rejects a zero destination port");

    bool clientConnected[2] = {false, false};
    int serverConnections = 0;
    for (int attempt = 0; attempt < 1000 &&
                          (serverConnections < 2 || !clientConnected[0] || !clientConnected[1]);
         attempt++)
    {
        CoreNetEvent event;
        if (CoreNetPoll(&server, 1, &event))
        {
            serverConnections += event.type == CORE_NET_EVENT_CONNECTED;
            CoreNetEventFree(&event);
        }
        for (int i = 0; i < 2; i++)
            if (CoreNetPoll(&clients[i], 0, &event))
            {
                clientConnected[i] |= event.type == CORE_NET_EVENT_CONNECTED;
                CoreNetEventFree(&event);
            }
    }
    Check(serverConnections == 2 && clientConnected[0] && clientConnected[1],
          "server and both clients receive connection events");

    const unsigned char identities[2] = {11, 22};
    for (int i = 0; i < 2; i++)
        Check(CoreNetSend(&clients[i], clientPeers[i], 0, &identities[i], 1, true),
              "client queues a reliable identified message");
    Check(!CoreNetSend(&clients[0], clientPeers[0], 2, identities, 1, true),
          "network rejects a channel outside the endpoint contract");
    CoreNetFlush(&clients[0]);
    CoreNetFlush(&clients[1]);

    bool serverSaw[2] = {false, false};
    for (int attempt = 0; attempt < 1000 && (!serverSaw[0] || !serverSaw[1]); attempt++)
    {
        CoreNetEvent event;
        if (!CoreNetPoll(&server, 1, &event))
            continue;
        if (event.type == CORE_NET_EVENT_RECEIVED && event.channel == 0 && event.size == 1)
        {
            serverSaw[0] |= event.data[0] == identities[0];
            serverSaw[1] |= event.data[0] == identities[1];
        }
        CoreNetEventFree(&event);
    }
    Check(serverSaw[0] && serverSaw[1], "reliable messages arrive intact from both clients");

    const unsigned char snapshot[] = {0x54, 0x4e, 0x01, 0x02};
    Check(CoreNetBroadcast(&server, 1, snapshot, sizeof snapshot, false),
          "server queues an unreliable sequenced snapshot");
    CoreNetFlush(&server);
    bool gotSnapshot[2] = {false, false};
    for (int attempt = 0; attempt < 1000 && (!gotSnapshot[0] || !gotSnapshot[1]); attempt++)
        for (int i = 0; i < 2; i++)
        {
            CoreNetEvent event;
            if (!CoreNetPoll(&clients[i], i == 0 ? 1 : 0, &event))
                continue;
            gotSnapshot[i] |= event.type == CORE_NET_EVENT_RECEIVED && event.channel == 1 &&
                              event.size == sizeof snapshot &&
                              !memcmp(event.data, snapshot, sizeof snapshot);
            CoreNetEventFree(&event);
        }
    Check(gotSnapshot[0] && gotSnapshot[1], "one snapshot broadcast reaches both clients");

    CoreNetClose(&clients[0]);
    CoreNetClose(&clients[1]);
    CoreNetClose(&server);
    CoreNetClose(&server);
}

static void NetClockChecks(void)
{
    /* A server simulates at a fixed rate and sends snapshots at its own, lower one -- Source runs
       66 ticks and about 20 snapshots a second and never sends more snapshots than ticks. */
    CoreNetClock clock;
    Check(!CoreNetClockInit(&clock, 0, 20), "clock rejects a zero tick rate");
    Check(!CoreNetClockInit(&clock, 60, 0), "clock rejects a zero send rate");
    Check(CoreNetClockInit(&clock, 60, 20), "clock starts");
    Check(clock.sendInterval > clock.tickInterval, "snapshots are rarer than ticks");

    CoreNetClock capped;
    Check(CoreNetClockInit(&capped, 30, 60), "clock accepts a send rate above the tick rate");
    Check(capped.sendInterval >= capped.tickInterval,
          "a send rate above the tick rate is clamped to it");

    /* Time is banked, not rounded: a frame worth three steps runs three, a frame worth none runs
       none, and the simulation keeps its rate whatever the frame rate does. */
    Check(CoreNetClockAdvance(&clock, 1.0 / 240.0, 8) == 0, "a short frame runs no tick");
    int ran = CoreNetClockAdvance(&clock, 3.0 / 60.0, 8);
    Check(ran == 3, "a long frame runs every step it owes");
    Check(CoreNetClockTicked(&clock) == 1, "ticks are counted");

    /* A stall must not demand an unbounded catch up on the next frame. */
    CoreNetClock stalled;
    CoreNetClockInit(&stalled, 60, 20);
    Check(CoreNetClockAdvance(&stalled, 10.0, 5) == 5, "a stall is capped at the ceiling");
    Check(CoreNetClockAdvance(&stalled, 1.0 / 60.0, 5) <= 1,
          "the unrun backlog is discarded, not banked into a spiral");

    CoreNetClock sender;
    CoreNetClockInit(&sender, 60, 20);
    Check(!CoreNetClockShouldSend(&sender), "nothing is due before any time passes");
    CoreNetClockAdvance(&sender, 1.0 / 60.0, 8);
    Check(!CoreNetClockShouldSend(&sender), "one tick is not yet a snapshot");
    CoreNetClockAdvance(&sender, 1.0 / 20.0, 8);
    Check(CoreNetClockShouldSend(&sender), "a snapshot falls due at the send rate");
    Check(!CoreNetClockShouldSend(&sender), "the due snapshot is consumed, not repeated");

    /* The client draws in the past, far enough back that both snapshots bracketing the moment it
       is drawing have arrived. */
    CoreNetInterpolator interp;
    Check(!CoreNetInterpolatorInit(&interp, 60, 0), "interpolator rejects a zero send rate");
    Check(CoreNetInterpolatorInit(&interp, 60, 20), "interpolator starts");
    Check(CoreNetInterpolatorRenderTick(&interp) == 0.0, "nothing is drawn before a snapshot");
    CoreNetInterpolatorSnapshot(&interp, 600);
    double render = CoreNetInterpolatorRenderTick(&interp);
    Check(render < 600.0, "the client draws behind the newest snapshot");
    Check(fabs((600.0 - render) - 6.0) < 0.001,
          "the delay is two snapshot intervals of ticks");
    CoreNetInterpolatorSnapshot(&interp, 500);
    Check(CoreNetInterpolatorRenderTick(&interp) == render,
          "a snapshot that overtook an older one cannot drag the clock backwards");
    CoreNetInterpolatorAdvance(&interp, 1.0 / 60.0);
    Check(CoreNetInterpolatorRenderTick(&interp) > render, "the drawn moment runs forward");

    /* Drift is closed by retiming playback, not by moving the drawn moment: a correction applied to
       the position makes the whole world jump by exactly that much. So a step must never advance by
       more than a little over one tick, however far behind it is. */
    CoreNetInterpolator drifting;
    CoreNetInterpolatorInit(&drifting, 60, 20);
    CoreNetInterpolatorSnapshot(&drifting, 1000);
    CoreNetInterpolatorSnapshot(&drifting, 1012);      /* suddenly twelve ticks further on */
    double before = CoreNetInterpolatorRenderTick(&drifting);
    CoreNetInterpolatorAdvance(&drifting, 1.0 / 60.0);
    double step = CoreNetInterpolatorRenderTick(&drifting) - before;
    Check(step > 0.0 && step < 1.0 + CORE_NET_RETIME_LIMIT + 0.001,
          "catching up never advances the world by more than a fraction over one tick");

    CoreNetInterpolator jumped;
    CoreNetInterpolatorInit(&jumped, 60, 20);
    CoreNetInterpolatorSnapshot(&jumped, 1000);
    CoreNetInterpolatorSnapshot(&jumped, 9000);        /* a join, a stall, or a restart */
    CoreNetInterpolatorAdvance(&jumped, 1.0 / 60.0);
    Check(CoreNetInterpolatorRenderTick(&jumped) > 8000.0,
          "a gap too large to retime across is snapped instead");
}

// ---- positional audio: distance, pan, voices -------------------------------------------------
static void AudioChecks(void)
{
    // Distance: full at the source, gone at the edge, linear between -- Godot's max_distance falloff.
    Check(CoreAudioFalloff(0, 10) == 1.0f && fabsf(CoreAudioFalloff(5, 10) - 0.5f) < 1e-6f &&
              CoreAudioFalloff(10, 10) == 0.0f && CoreAudioFalloff(25, 10) == 0.0f &&
              CoreAudioFalloff(3, 0) == 1.0f,
          "a sound falls off linearly to silence at its range, and a zero range never falls off");

    CoreAudio audio;
    CoreAudioInit(&audio);
    CoreAudioSetListener(&audio, (Vector3){0, 0, 0}, (Vector3){0, 0, 1}, (Vector3){0, 1, 0});
    // The engine's convention: facing +Z with +Y up, the listener's right is -X (core/README.md).
    float right = CoreAudioPanAt(&audio, (Vector3){-5, 0, 0});
    float left = CoreAudioPanAt(&audio, (Vector3){5, 0, 0});
    float ahead = CoreAudioPanAt(&audio, (Vector3){0, 0, 5});
    float above = CoreAudioPanAt(&audio, (Vector3){0, 5, 0});
    Check(right < 0.5f && left > 0.5f && fabsf(ahead - 0.5f) < 1e-6f && fabsf(above - 0.5f) < 1e-6f &&
              fabsf((right - 0.5f) + (left - 0.5f)) < 1e-6f,
          "a sound to the listener's right pans right, left pans left, and ahead or overhead stays centred");
    CoreAudioSetListener(&audio, (Vector3){0, 0, 0}, (Vector3){1, 0, 0}, (Vector3){0, 1, 0});
    Check(CoreAudioPanAt(&audio, (Vector3){0, 0, 5}) < 0.5f && CoreAudioPanAt(&audio, (Vector3){0, 0, -5}) > 0.5f,
          "panning follows the way the listener faces, not the world axes");
    Check(fabsf(CoreAudioGainAt(&audio, (Vector3){3, 0, 4}, 10, 0.8f) - 0.4f) < 1e-6f,
          "a placed sound's gain is its own gain times the falloff at its distance from the listener");

    // Everything past here needs a real device and a real sound.
    Wave wave = {.frameCount = 4410, .sampleRate = 44100, .sampleSize = 16, .channels = 1};
    short *samples = calloc(wave.frameCount, sizeof *samples);
    for (unsigned int i = 0; samples && i < wave.frameCount; i++)
        samples[i] = (short)(8000 * sinf((float)i * 0.05f));
    wave.data = samples;
    char path[512];
    snprintf(path, sizeof path, "%s", Scratch("regression_tone.wav"));
    bool exported = samples && ExportWave(wave, path);
    free(samples);
    if (!exported || !CoreAudioLoadSound(&audio, path, "sfx"))
    {
        printf("  audio device unavailable: voice checks skipped\n");
        CoreAudioFree(&audio);
        return;
    }
    Check(CoreAudioPlaySoundGain(&audio, path, "sfx", 0.5f) &&
              CoreAudioPlaySoundGain(&audio, path, "sfx", 0.5f) && CoreAudioSoundPlaying(&audio, path) &&
              !CoreAudioPlaySoundGain(&audio, path, "no-such-bus", 1.0f),
          "one sound plays over itself on separate voices, and an unknown bus is refused");
    Check(!CoreAudioPlaySoundAt(&audio, path, "sfx", (Vector3){100, 0, 0}, 10, 1.0f) &&
              CoreAudioPlaySoundAt(&audio, path, "sfx", (Vector3){2, 0, 0}, 10, 1.0f),
          "a placed sound out of range is not started, and one in range is");
    CoreAudioStopSound(&audio, path);
    Check(!CoreAudioSoundPlaying(&audio, path), "stopping a sound stops every voice of it");

    CoreAudioVoice voice = CoreAudioVoiceCreate(&audio, path, "sfx");
    Check(CoreAudioVoiceValid(&audio, voice) && CoreAudioVoicePlayAt(&audio, voice, (Vector3){0, 0, 2}, 10, 1.0f) &&
              CoreAudioVoicePlaying(&audio, voice),
          "a held voice starts at a place");
    Check(CoreAudioVoiceMove(&audio, voice, (Vector3){0, 0, 50}) && CoreAudioVoiceGain(&audio, voice) == 0.0f,
          "moving a held voice out of range silences it");
    CoreAudioVoiceSetLoop(&audio, voice, true);
    CoreAudioVoiceStop(&audio, voice);
    CoreAudioUpdate(&audio);
    Check(!CoreAudioVoicePlaying(&audio, voice), "a stopped looping voice is not restarted by the update");
    CoreAudioVoiceFree(&audio, voice);
    Check(!CoreAudioVoiceValid(&audio, voice) && !CoreAudioVoicePlay(&audio, voice, 1.0f),
          "a freed voice's handle is refused");
    CoreAudioFree(&audio);
}

// ---- .rig binary loader ----------------------------------------------------------------------
static unsigned short RigTestFloatToHalf(float f)
{
    unsigned int x;
    memcpy(&x, &f, sizeof x);
    unsigned int sign = (x >> 16) & 0x8000u;
    int exp = (int)((x >> 23) & 0xFFu) - 127 + 15;
    unsigned int man = x & 0x7FFFFFu;
    if (exp <= 0)
        return (unsigned short)sign; // flush tiny magnitudes to zero; unused by this test's values
    if (exp >= 0x1F)
        return (unsigned short)(sign | 0x7C00u); // inf; unused by this test's values
    return (unsigned short)(sign | ((unsigned int)exp << 10) | (man >> 13));
}
// Matrix and a row-major float[16] share memory layout (see core/rig_file.c), so a plain memcpy
// gets at the top three rows -- the 12 values the binary format stores per matrix.
static void RigTestWriteMatrix(FILE *f, Matrix m)
{
    float a[16];
    memcpy(a, &m, sizeof a);
    for (int i = 0; i < 12; i++)
    {
        unsigned short h = RigTestFloatToHalf(a[i]);
        fwrite(&h, sizeof h, 1, f);
    }
}
static bool RigTestClose(float a, float b, float eps) { return fabsf(a - b) < eps; }
static bool RigTestMatrixClose(Matrix a, Matrix b, float eps)
{
    const float *pa = (const float *)&a, *pb = (const float *)&b;
    for (int i = 0; i < 16; i++)
        if (!RigTestClose(pa[i], pb[i], eps))
            return false;
    return true;
}

static void RigFileChecks(void)
{
    // Three bones (root, child, grandchild), non-trivial rotation and translation, scale 1.
    Matrix rest[3] = {
        MatrixMultiply(MatrixRotateXYZ((Vector3){0.30f, 0.15f, -0.20f}), MatrixTranslate(0.50f, 1.00f, -0.30f)),
        MatrixMultiply(MatrixRotateXYZ((Vector3){-0.40f, 0.25f, 0.10f}), MatrixTranslate(0.05f, 0.60f, 0.02f)),
        MatrixMultiply(MatrixRotateXYZ((Vector3){0.20f, -0.30f, 0.35f}), MatrixTranslate(-0.10f, 0.50f, 0.08f)),
    };
    Matrix frame0[3] = {rest[0], rest[1], rest[2]};
    Matrix frame1[3] = {
        MatrixMultiply(MatrixRotateXYZ((Vector3){0.50f, -0.10f, 0.40f}), MatrixTranslate(0.60f, 1.10f, -0.25f)),
        MatrixMultiply(MatrixRotateXYZ((Vector3){-0.20f, 0.40f, -0.15f}), MatrixTranslate(0.10f, 0.65f, 0.00f)),
        MatrixMultiply(MatrixRotateXYZ((Vector3){0.30f, -0.20f, 0.50f}), MatrixTranslate(-0.05f, 0.55f, 0.12f)),
    };
    const char *names[3] = {"root", "child", "grandchild"};
    short parents[3] = {-1, 0, 1};

    const char *path = Scratch("regression_test.rig");
    FILE *f = fopen(path, "wb");
    fwrite("RIGB", 1, 4, f);
    float fps = 30.0f;
    fwrite(&fps, sizeof fps, 1, f);
    unsigned short nb = 3, nv = 5, na = 1;
    fwrite(&nb, sizeof nb, 1, f);
    fwrite(&nv, sizeof nv, 1, f);
    fwrite(&na, sizeof na, 1, f);
    for (int i = 0; i < 3; i++)
    {
        char name[32] = {0};
        strncpy(name, names[i], sizeof name - 1);
        fwrite(name, 1, sizeof name, f);
        fwrite(&parents[i], sizeof parents[i], 1, f);
        RigTestWriteMatrix(f, rest[i]);
    }
    // Vertices: no weights, one, two, three (ordinary cases), then five (must truncate to four).
    int vertN[5] = {0, 1, 2, 3, 5};
    unsigned char vertBones[5][5] = {{0}, {1}, {0, 2}, {0, 1, 2}, {0, 1, 2, 0, 1}};
    float vertWeights[5][5] = {
        {0}, {1.0f}, {0.25f, 0.75f}, {0.20f, 0.30f, 0.50f}, {0.10f, 0.10f, 0.10f, 0.35f, 0.35f}};
    for (int v = 0; v < 5; v++)
    {
        unsigned char n = (unsigned char)vertN[v];
        fwrite(&n, 1, 1, f);
        for (int k = 0; k < vertN[v]; k++)
        {
            unsigned char bone = vertBones[v][k];
            unsigned short w = RigTestFloatToHalf(vertWeights[v][k]);
            fwrite(&bone, 1, 1, f);
            fwrite(&w, sizeof w, 1, f);
        }
    }
    char clipName[64] = {0};
    strncpy(clipName, "clip0", sizeof clipName - 1);
    fwrite(clipName, 1, sizeof clipName, f);
    short clipF0 = 10, clipF1 = 11;
    fwrite(&clipF0, sizeof clipF0, 1, f);
    fwrite(&clipF1, sizeof clipF1, 1, f);
    Matrix *frames[2] = {frame0, frame1};
    for (int fr = 0; fr < 2; fr++)
        for (int b = 0; b < 3; b++)
            RigTestWriteMatrix(f, frames[fr][b]);
    fclose(f);

    CoreRigFile rig = {0};
    Check(CoreRigFileLoad(&rig, path), "a well-formed .rig file loads");
    Check(rig.boneCount == 3 && !strcmp(rig.bones[0].name, "root") && !strcmp(rig.bones[1].name, "child") &&
              !strcmp(rig.bones[2].name, "grandchild") && rig.bones[0].parent == -1 &&
              rig.bones[1].parent == 0 && rig.bones[2].parent == 1 && RigTestClose(rig.fps, 30.0f, 1e-4f),
          "bone names, parents and fps read back");

    Check(rig.boneIds[0 * 4 + 0] == 0 && RigTestClose(rig.boneWeights[0 * 4 + 0], 1.0f, 1e-3f),
          "a vertex with no weights gets bone 0 weight 1");
    Check(rig.boneIds[1 * 4 + 0] == 1 && RigTestClose(rig.boneWeights[1 * 4 + 0], 1.0f, 1e-3f),
          "a single-weight vertex reads back");
    Check(rig.boneIds[2 * 4 + 0] == 0 && RigTestClose(rig.boneWeights[2 * 4 + 0], 0.25f, 1e-3f) &&
              rig.boneIds[2 * 4 + 1] == 2 && RigTestClose(rig.boneWeights[2 * 4 + 1], 0.75f, 1e-3f),
          "a two-weight vertex reads back at half-float precision");
    Check(rig.boneIds[3 * 4 + 0] == 0 && rig.boneIds[3 * 4 + 1] == 1 && rig.boneIds[3 * 4 + 2] == 2 &&
              RigTestClose(rig.boneWeights[3 * 4 + 0], 0.20f, 1e-3f) &&
              RigTestClose(rig.boneWeights[3 * 4 + 1], 0.30f, 1e-3f) &&
              RigTestClose(rig.boneWeights[3 * 4 + 2], 0.50f, 1e-3f),
          "a three-weight vertex reads back");
    Check(rig.boneIds[4 * 4 + 0] == 0 && rig.boneIds[4 * 4 + 1] == 1 && rig.boneIds[4 * 4 + 2] == 2 &&
              rig.boneIds[4 * 4 + 3] == 0 && RigTestClose(rig.boneWeights[4 * 4 + 3], 0.35f, 1e-3f),
          "a vertex with more than four weights keeps only the first four");

    bool bindOk = true;
    for (int i = 0; i < 3; i++)
        if (!RigTestMatrixClose(TransformMatrix(rig.bindPose[i]), rest[i], 5e-3f))
            bindOk = false;
    Check(bindOk, "TransformMatrix(bindPose[i]) recomposes to the rest matrix it was decomposed from");

    Check(rig.clipCount == 1 && !strcmp(rig.clips[0].name, "clip0") &&
              rig.clips[0].animation.boneCount == 3 && rig.clips[0].animation.frameCount == 2 &&
              rig.clips[0].animation.bones != NULL && rig.clips[0].animation.framePoses != NULL,
          "one clip with two frames reads back, with animation.bones/boneCount set");

    CoreSkeleton skel;
    Check(RigInit(&skel, rig.bones, rig.bindPose, rig.boneCount),
          "a CoreSkeleton initializes from the rig's bones and bind pose");
    Matrix skin[3];
    RigSkinMatrices(&skel, rig.clips[0].animation.framePoses[1], skin);
    // Which order matches raylib's convention is exactly what this checks, two ways: matrix
    // equality against both candidate products, and a rest-space vertex moved by the skin matrix
    // versus moved by the two matrices applied in sequence, each in both orders.
    bool matchesInvBindThenPose = true, matchesPoseThenInvBind = true;
    bool vertexMatchesInvBindThenPose = true, vertexMatchesPoseThenInvBind = true;
    Vector3 sample = {0.2f, 0.4f, -0.1f};
    for (int i = 0; i < 3; i++)
    {
        Matrix invBind = MatrixInvert(rest[i]);
        Matrix invBindThenPose = MatrixMultiply(invBind, frame1[i]);
        Matrix poseThenInvBind = MatrixMultiply(frame1[i], invBind);
        if (!RigTestMatrixClose(skin[i], invBindThenPose, 5e-3f))
            matchesInvBindThenPose = false;
        if (!RigTestMatrixClose(skin[i], poseThenInvBind, 5e-3f))
            matchesPoseThenInvBind = false;
        Vector3 viaSkin = Vector3Transform(sample, skin[i]);
        Vector3 viaInvBindThenPose = Vector3Transform(Vector3Transform(sample, invBind), frame1[i]);
        Vector3 viaPoseThenInvBind = Vector3Transform(Vector3Transform(sample, frame1[i]), invBind);
        if (Vector3Distance(viaSkin, viaInvBindThenPose) > 5e-3f)
            vertexMatchesInvBindThenPose = false;
        if (Vector3Distance(viaSkin, viaPoseThenInvBind) > 5e-3f)
            vertexMatchesPoseThenInvBind = false;
    }
    // Report: MatrixMultiply(MatrixInvert(rest), pose) -- invBind applied first, pose applied
    // second -- is the order that matches RigSkinMatrices, both as a matrix and as a vertex moved
    // through the two steps in that sequence.
    Check(matchesInvBindThenPose && vertexMatchesInvBindThenPose && !matchesPoseThenInvBind &&
              !vertexMatchesPoseThenInvBind,
          "RigSkinMatrices matches MatrixMultiply(MatrixInvert(rest), pose): invBind applied first, "
          "pose applied second, not the reverse order");

    CoreRigFile truncated = {0};
    const char *truncatedPath = Scratch("regression_test_truncated.rig");
    FILE *tf = fopen(truncatedPath, "wb");
    fwrite("RIGB", 1, 4, tf);
    fwrite(&fps, sizeof fps, 1, tf);
    fwrite(&nb, sizeof nb, 1, tf);
    fwrite(&nv, sizeof nv, 1, tf);
    fwrite(&na, sizeof na, 1, tf);
    char rootName[32] = {0};
    strncpy(rootName, names[0], sizeof rootName - 1);
    fwrite(rootName, 1, sizeof rootName, tf); // only the first bone's name -- the file ends here
    fclose(tf);
    Check(!CoreRigFileLoad(&truncated, truncatedPath) && truncated.boneCount == 0 && truncated.bones == NULL &&
              truncated.clips == NULL,
          "a truncated .rig file fails to load and leaves the struct zeroed");

    CoreRigFileFree(&rig);

    // ActorLookAt only reads/writes the aim/look fields, so the snap can be checked on a bare
    // Actor{0} without ActorInit, a Model, or a GPU -- no heavy Actor construction needed.
    Actor snap = {0};
    snap.aim.maxYaw = 75 * DEG2RAD;
    snap.aim.maxPitch = 45 * DEG2RAD;
    snap.aim.response = 0; // no response: ActorUpdate would never move lookYaw toward targetYaw
    snap.lookYaw = 0.1f;
    snap.lookPitch = -0.2f;
    snap.previousYaw = -0.3f;
    snap.previousPitch = 0.4f;
    ActorLookAt(&snap, (Vector3){0, 0, 0}, (Vector3){1, 0, 1}, 0.0f);
    Check((snap.targetYaw != 0.1f) && RigTestClose(snap.lookYaw, snap.targetYaw, 1e-6f) &&
              RigTestClose(snap.previousYaw, snap.targetYaw, 1e-6f) &&
              RigTestClose(snap.lookPitch, snap.targetPitch, 1e-6f) &&
              RigTestClose(snap.previousPitch, snap.targetPitch, 1e-6f),
          "ActorLookAt snaps look/previous yaw and pitch to target immediately when aim.response is zero");
}

// ---- compiled assets: .rig_c / .spr_c round-trips and transparent sibling fast paths ------------
static Image CompiledAtlasShot(Texture2D atlas)
{
    BeginTextureMode(scratch);
    ClearBackground(BLANK);
    DrawTexturePro(atlas, (Rectangle){0, 0, (float)atlas.width, (float)atlas.height},
                   (Rectangle){0, 0, (float)atlas.width, (float)atlas.height}, (Vector2){0}, 0, WHITE);
    EndTextureMode();
    return LoadImageFromTexture(scratch.texture);
}
static bool CompiledShotsMatch(Image a, Image b)
{
    if (a.width != b.width || a.height != b.height)
        return false;
    Color *pa = LoadImageColors(a), *pb = LoadImageColors(b);
    bool same = pa && pb;
    for (int i = 0; same && i < a.width * a.height; i++)
        same = pa[i].r == pb[i].r && pa[i].g == pb[i].g && pa[i].b == pb[i].b && pa[i].a == pb[i].a;
    UnloadImageColors(pa);
    UnloadImageColors(pb);
    return same;
}
static void CompiledAssetChecks(void)
{
    /* A rig built in memory with exact float values: compiling and loading it must round-trip
       bones, weights and every pose without the half-float .rig format's precision loss. */
    BoneInfo bones[2] = {{.name = "root", .parent = -1}, {.name = "child", .parent = 0}};
    Transform bind[2] = {
        {.translation = {0.25f, 1.0f, -0.5f},
         .rotation = QuaternionFromEuler(0.3f, -0.2f, 0.1f),
         .scale = {1, 1, 1}},
        {.translation = {-0.125f, 0.625f, 0.375f},
         .rotation = QuaternionFromEuler(-0.4f, 0.25f, 0.15f),
         .scale = {1, 1, 1}},
    };
    unsigned char ids[2 * CORE_RIG_WEIGHTS] = {0, 0, 0, 0, 1, 0, 0, 0};
    float weights[2 * CORE_RIG_WEIGHTS] = {1, 0, 0, 0, 1, 0, 0, 0};
    Transform frameA[2] = {bind[0], bind[1]};
    Transform frameB[2] = {
        {.translation = {0.3f, 1.1f, -0.4f},
         .rotation = QuaternionFromEuler(0.5f, -0.1f, 0.4f),
         .scale = {1, 1, 1}},
        {.translation = {0.0f, 0.7f, 0.3f},
         .rotation = QuaternionFromEuler(-0.2f, 0.4f, -0.15f),
         .scale = {1, 1, 1}},
    };
    Transform *poses[2] = {frameA, frameB};
    CoreRigClip clips[1] = {
        {.name = "walk",
         .animation = {.boneCount = 2, .frameCount = 2, .bones = bones, .framePoses = poses}}};
    CoreRigFile rig = {.fps = 24.0f,
                       .boneCount = 2,
                       .bones = bones,
                       .bindPose = bind,
                       .vertexCount = 2,
                       .boneIds = ids,
                       .boneWeights = weights,
                       .clipCount = 1,
                       .clips = clips};
    char rigcPath[300];
    snprintf(rigcPath, sizeof rigcPath, "%s", Scratch("regression_compiled.rig_c"));
    Check(CoreRigFileSaveCompiled(rigcPath, &rig), "a rig compiles to a .rig_c container");
    CoreRigFile bad = rig;
    bad.boneCount = 0;
    Check(!CoreRigFileSaveCompiled(Scratch("regression_bad.rig_c"), &bad),
          "compiling refuses a rig with no bones");
    CoreRigFile back = {0};
    Check(CoreRigFileLoad(&back, rigcPath), "a compiled .rig_c loads directly");
    bool rigOk = back.boneCount == 2 && back.vertexCount == 2 && back.clipCount == 1 &&
                 RigTestClose(back.fps, 24.0f, 1e-6f) && !strcmp(back.bones[1].name, "child") &&
                 back.bones[1].parent == 0 && !strcmp(back.clips[0].name, "walk") &&
                 back.clips[0].animation.frameCount == 2;
    for (int i = 0; i < 2 && rigOk; i++)
        rigOk = RigTestMatrixClose(TransformMatrix(back.bindPose[i]), TransformMatrix(bind[i]), 1e-5f);
    for (int f = 0; f < 2 && rigOk; f++)
        for (int b = 0; b < 2 && rigOk; b++)
            rigOk = RigTestMatrixClose(TransformMatrix(back.clips[0].animation.framePoses[f][b]),
                                       TransformMatrix(poses[f][b]), 1e-5f);
    for (int k = 0; k < 2 * CORE_RIG_WEIGHTS && rigOk; k++)
        rigOk = back.boneIds[k] == ids[k] && RigTestClose(back.boneWeights[k], weights[k], 1e-6f);
    Check(rigOk, "a compiled rig round-trips bones, weights and poses at float precision");
    CoreRigFileFree(&back);

    /* Sibling auto-selection: the .rig_c must win even when the .rig beside it is a dummy, or not
       there at all; an invalid .rig_c must fall back to the .rig parser. */
    char sibPath[300];
    snprintf(sibPath, sizeof sibPath, "%s", Scratch("regression_sibling.rig"));
    char sibCompiled[320];
    snprintf(sibCompiled, sizeof sibCompiled, "%s_c", sibPath);
    FILE *sf = fopen(sibPath, "wb");
    fwrite("not a rig at all", 1, 16, sf);
    fclose(sf);
    Check(CoreRigFileSaveCompiled(sibCompiled, &rig), "the sibling .rig_c is written");
    CoreRigFile sib = {0};
    Check(CoreRigFileLoad(&sib, sibPath) && sib.boneCount == 2 && !strcmp(sib.bones[0].name, "root"),
          "a .rig path loads its .rig_c sibling even when the .rig itself is a dummy");
    CoreRigFileFree(&sib);
    remove(sibPath);
    Check(CoreRigFileLoad(&sib, sibPath) && sib.boneCount == 2,
          "a .rig path loads its .rig_c sibling even when the .rig is absent");
    CoreRigFileFree(&sib);
    sf = fopen(sibCompiled, "wb");
    fwrite("garbage", 1, 7, sf);
    fclose(sf);
    sf = fopen(sibPath, "wb");
    fwrite("RIGB", 1, 4, sf);
    float fps = 12.0f;
    fwrite(&fps, sizeof fps, 1, sf);
    unsigned short one = 1, zero = 0;
    fwrite(&one, sizeof one, 1, sf);
    fwrite(&zero, sizeof zero, 1, sf);
    fwrite(&zero, sizeof zero, 1, sf);
    char soloName[32] = "solo";
    fwrite(soloName, 1, sizeof soloName, sf);
    short soloParent = -1;
    fwrite(&soloParent, sizeof soloParent, 1, sf);
    RigTestWriteMatrix(sf, MatrixIdentity());
    fclose(sf);
    Check(CoreRigFileLoad(&sib, sibPath) && sib.boneCount == 1 && !strcmp(sib.bones[0].name, "solo") &&
              RigTestClose(sib.fps, 12.0f, 1e-4f),
          "an invalid .rig_c sibling falls back to the .rig parser");
    CoreRigFileFree(&sib);
    remove(sibPath);
    remove(sibCompiled);
    remove(rigcPath);

    /* A two-cell atlas with a semi-transparent block, one alpha-1 pixel and an empty frame: the
       compiled file must carry the same pixels, grid and opaque rects as the text path. */
    Image atlas = GenImageColor(16, 8, BLANK);
    for (int y = 3; y <= 5; y++)
        for (int x = 2; x <= 4; x++)
            ImageDrawPixel(&atlas, x, y,
                           (Color){(unsigned char)(60 * x), (unsigned char)(40 * y), 200,
                                   (unsigned char)(x == 3 ? 128 : 255)});
    ImageDrawPixel(&atlas, 5, 6, (Color){255, 255, 255, 1});
    char png[300], sheetPath[300], sprc[300];
    snprintf(png, sizeof png, "%s", Scratch("regression_compiled.png"));
    snprintf(sheetPath, sizeof sheetPath, "%s", Scratch("regression_compiled.sheet"));
    snprintf(sprc, sizeof sprc, "%s", Scratch("regression_compiled.spr_c"));
    SpriteSheetMeta m = {8, 8, 2, 1, 2, 12.0f, false, 4, 8};
    Check(ExportImage(atlas, png) && SpriteSheetWriteMeta(sheetPath, &m),
          "the sprite test atlas and sidecar are written");
    SpriteSheet text = {0};
    Check(SpriteSheetLoad(&text, png, sheetPath), "the text sheet loads for reference");
    SpriteSheet hand = {.meta = m, .opaque = SpriteSheetOpaqueRects(atlas, &m)};
    Check(hand.opaque != NULL, "the opaque scan finds the frames' rectangles");
    Check(SpriteSheetSaveCompiled(sprc, &hand, atlas), "a sheet compiles to a .spr_c container");
    Check(atlas.data != NULL && atlas.format == PIXELFORMAT_UNCOMPRESSED_R8G8B8A8,
          "compiling leaves the caller's atlas image untouched");
    free(hand.opaque);
    SpriteSheet compiled = {0};
    Check(SpriteSheetLoad(&compiled, NULL, sprc), "a compiled .spr_c loads with no image path");
    Check(compiled.meta.cellWidth == m.cellWidth && compiled.meta.cellHeight == m.cellHeight &&
              compiled.meta.columns == m.columns && compiled.meta.rows == m.rows &&
              compiled.meta.frameCount == m.frameCount && compiled.meta.fps == m.fps &&
              compiled.meta.loop == m.loop && compiled.meta.anchorX == m.anchorX &&
              compiled.meta.anchorY == m.anchorY,
          "the compiled sheet round-trips grid, fps, loop and anchor");
    bool opaqueOk = compiled.opaque && text.opaque;
    for (int f = 0; f < m.frameCount && opaqueOk; f++)
        opaqueOk = compiled.opaque[f].x == text.opaque[f].x &&
                   compiled.opaque[f].y == text.opaque[f].y &&
                   compiled.opaque[f].width == text.opaque[f].width &&
                   compiled.opaque[f].height == text.opaque[f].height;
    Check(opaqueOk, "the compiled sheet carries the same opaque rectangles as the text scan");
    Image textShot = CompiledAtlasShot(text.atlas), compiledShot = CompiledAtlasShot(compiled.atlas);
    Check(CompiledShotsMatch(textShot, compiledShot),
          "the compiled atlas uploads pixel-identical to the decoded PNG under GL 2.1");
    UnloadImage(textShot);
    UnloadImage(compiledShot);

    /* The sibling fast path: move the compiled file beside a fresh sidecar, then delete the PNG --
       only the compiled path can still load. A corrupted sibling must fall back to text + image. */
    char sibSheet[300], sibSprc[300];
    snprintf(sibSheet, sizeof sibSheet, "%s", Scratch("regression_compiled_sibling.sheet"));
    snprintf(sibSprc, sizeof sibSprc, "%s", Scratch("regression_compiled_sibling.spr_c"));
    Check(SpriteSheetWriteMeta(sibSheet, &m) && rename(sprc, sibSprc) == 0,
          "the sibling .spr_c is moved beside its sidecar");
    remove(png);
    SpriteSheet sibSheetLoaded = {0};
    Check(SpriteSheetLoad(&sibSheetLoaded, png, sibSheet) && sibSheetLoaded.atlas.id != 0 &&
              sibSheetLoaded.meta.frameCount == 2,
          "a .sheet path loads its .spr_c sibling even when the PNG is absent");
    SpriteSheetUnload(&sibSheetLoaded);
    FILE *bf = fopen(sibSprc, "wb");
    fwrite("garbage", 1, 7, bf);
    fclose(bf);
    Check(ExportImage(atlas, png), "the PNG is written again for the fallback");
    SpriteSheet fall = {0};
    Check(SpriteSheetLoad(&fall, png, sibSheet) && fall.atlas.id != 0,
          "an invalid .spr_c sibling falls back to the sidecar and image");
    SpriteSheetUnload(&fall);
    SpriteSheet missing = {0};
    Check(!SpriteSheetLoad(&missing, NULL, Scratch("no_such.spr_c")) && missing.atlas.id == 0,
          "a named .spr_c that is absent fails without a fallback");
    remove(sibSheet);
    remove(sibSprc);
    remove(png);
    remove(sheetPath);
    SpriteSheetUnload(&text);
    SpriteSheetUnload(&compiled);

    /* A non-RGBA8 atlas compiles through a converted temporary copy: the caller's image must stay
       in its own format, and the pixels must still match after the round-trip. */
    Image gray = GenImageColor(16, 8, WHITE);
    ImageDrawRectangle(&gray, 2, 3, 3, 3, BLACK);
    size_t grayBytes = (size_t)GetPixelDataSize(gray.width, gray.height, gray.format);
    Image conv = gray;
    conv.data = malloc(grayBytes);
    memcpy(conv.data, gray.data, grayBytes);
    ImageFormat(&conv, PIXELFORMAT_UNCOMPRESSED_GRAYSCALE);
    SpriteSheet graySheet = {.meta = m};
    char grayPath[300];
    snprintf(grayPath, sizeof grayPath, "%s", Scratch("regression_gray.spr_c"));
    Check(SpriteSheetSaveCompiled(grayPath, &graySheet, conv),
          "a non-RGBA8 atlas compiles through a converted copy");
    Check(conv.format == PIXELFORMAT_UNCOMPRESSED_GRAYSCALE && conv.data != NULL,
          "the format conversion does not touch the caller's image");
    SpriteSheet grayBack = {0};
    Check(SpriteSheetLoad(&grayBack, NULL, grayPath), "the converted .spr_c loads");
    /* Compare through the GPU: upload the original RGBA8 image the same way the sheet loader does. */
    Texture2D grayTex = LoadTextureFromImage(gray);
    Image grayRef = CompiledAtlasShot(grayTex), grayGot = CompiledAtlasShot(grayBack.atlas);
    Check(CompiledShotsMatch(grayRef, grayGot),
          "a grayscale source atlas round-trips to identical RGBA8 pixels");
    UnloadImage(grayRef);
    UnloadImage(grayGot);
    UnloadTexture(grayTex);
    SpriteSheetUnload(&grayBack);
    UnloadImage(conv);
    UnloadImage(gray);
    UnloadImage(atlas);
    remove(grayPath);
}

// ---- a ray query over a fixed set of Models ------------------------------------------------------
static void Collision3DChecks(void)
{
    // A unit cube at the origin (faces at +-1) and a second one translated to +-1 around z=3, both
    // in front of a ray fired from (0,0,5) toward -Z -- the same setup Trenchfoot's PropWorldRay
    // family raycasts against, just with two boxes standing in for its four models.
    Model nearModel = LoadModelFromMesh(GenMeshCube(2, 2, 2));
    Model farModel = LoadModelFromMesh(GenMeshCube(2, 2, 2));
    farModel.transform = MatrixTranslate(0, 0, 3);
    Ray ray = {{0, 0, 5}, {0, 0, -1}};

    CoreCollision3D world = {0};
    Check(CoreCollision3DAdd(&world, &nearModel, 1, 11) && CoreCollision3DAdd(&world, &farModel, 2, 22),
          "two models register with distinct layers and tags");
    Check(!CoreCollision3DAdd(&world, NULL, 1, 0), "adding a NULL model is rejected");

    CoreRayHit hit = CoreCollision3DRay(&world, ray, 100.0f, 1 | 2);
    Check(hit.hit && fabsf(hit.distance - 1.0f) < 1e-4f && Vector3Distance(hit.point, (Vector3){0, 0, 4}) < 1e-4f,
          "the closer of two entries wins, at the near face of the translated cube");
    Check(Vector3Distance(hit.normal, (Vector3){0, 0, 1}) < 1e-4f && Vector3DotProduct(hit.normal, ray.direction) < 0,
          "the hit normal is unit length and faces back against the ray");
    Check(hit.tag == 22, "the hit reports the winning entry's tag");

    Check(!CoreCollision3DRay(&world, ray, 100.0f, 4).hit, "a mask that meets no entry's layers hits nothing");
    CoreRayHit onlyNear = CoreCollision3DRay(&world, ray, 100.0f, 1);
    Check(onlyNear.hit && onlyNear.tag == 11 && fabsf(onlyNear.distance - 4.0f) < 1e-4f,
          "excluding the closer entry's layer from the mask lets the farther one be found instead");
    Check(!CoreCollision3DRay(&world, ray, 0.5f, 1 | 2).hit, "maxDistance shorter than every hit finds nothing");
    Check(!CoreCollision3DRay(&world, ray, 2.0f, 1).hit,
          "maxDistance between the two distances cuts off an entry that would otherwise be hit");

    farModel.transform = MatrixTranslate(0, 0, -3);
    CoreRayHit moved = CoreCollision3DRay(&world, ray, 100.0f, 2);
    Check(moved.hit && fabsf(moved.distance - 7.0f) < 1e-4f && Vector3Distance(moved.point, (Vector3){0, 0, -2}) < 1e-4f,
          "changing a model's transform in place moves where its entry hits");
    farModel.transform = MatrixTranslate(0, 0, 3);

    /* Broadphase edges: a ray born inside a model's box still hits its far face (the box test
       reports a negative distance there), and a ray outside every box is refused outright. */
    Ray inside = {{0, 0, 0}, {0, 0, -1}};
    CoreRayHit fromInside = CoreCollision3DRay(&world, inside, 100.0f, 1);
    Check(fromInside.hit && fabsf(fromInside.distance - 1.0f) < 1e-4f,
          "a ray starting inside a box still hits the mesh's far face");
    Ray miss = {{5, 0, 5}, {0, 0, -1}};
    Check(!CoreCollision3DRay(&world, miss, 100.0f, 1 | 2).hit,
          "a ray that misses every transformed box hits nothing");

    CoreCollision3D full = {0};
    Model fill = LoadModelFromMesh(GenMeshCube(1, 1, 1));
    bool filled = true;
    for (int i = 0; i < CORE_COLLISION3D_MAX; i++)
        filled = filled && CoreCollision3DAdd(&full, &fill, 1, i);
    Check(filled, "the set accepts exactly its capacity");
    Check(!CoreCollision3DAdd(&full, &fill, 1, 99), "adding past capacity is rejected");

    CoreCollision3DClear(&world);
    Check(!CoreCollision3DRay(&world, ray, 100.0f, 1 | 2).hit, "a cleared set has nothing left to hit");

    UnloadModel(nearModel);
    UnloadModel(farModel);
    UnloadModel(fill);
}

// Keeps every particle whose kind is not 99, so the removed one exercises the same swap-with-last
// path as expiry.
static bool ParticlesStepKeepExceptKind99(CoreParticle *p, Vector3 previous, float dt, void *user)
{
    (void)previous;
    (void)dt;
    (*(int *)user)++;
    return p->kind != 99;
}

static void ParticlesChecks(void)
{
    CoreParticles pool;
    Check(CoreParticlesInit(&pool, 3), "a particle pool allocates its storage");
    CoreParticle base = {0};
    base.life = 10.0f;
    bool filled = true;
    for (int i = 0; i < 3; i++)
        filled = filled && CoreParticleEmit(&pool, &base) != NULL;
    Check(filled && CoreParticleEmit(&pool, &base) == NULL && pool.count == 3,
          "emitting up to capacity succeeds, and one more returns NULL and leaves the pool as it was");
    CoreParticlesFree(&pool);

    Check(CoreParticlesInit(&pool, 4), "a second particle pool allocates for the expiry check");
    CoreParticle soon = {0}, later = {0};
    soon.life = 0.5f;
    later.life = 5.0f;
    CoreParticleEmit(&pool, &soon);
    CoreParticleEmit(&pool, &later);
    CoreParticlesUpdate(&pool, 0.6f, NULL, NULL);
    Check(pool.count == 1 && pool.items[0].life == 5.0f,
          "an expired particle is removed, swapping the last live particle into its place");
    CoreParticlesFree(&pool);

    Check(CoreParticlesInit(&pool, 1), "a third particle pool allocates for the gravity/drag check");
    CoreParticle falling = {0};
    falling.life = 100.0f;
    falling.gravity = 10.0f;
    falling.drag = 0.5f;
    CoreParticleEmit(&pool, &falling);
    for (int i = 0; i < 3; i++)
        CoreParticlesUpdate(&pool, 0.1f, NULL, NULL);
    // vel.y -= grav*dt; vel *= 1/(1+drag*dt); pos.y += vel.y*dt, three times over: worked out in
    // float32 ahead of time so this check catches a changed formula, not just a changed rounding.
    Check(fabsf(pool.items[0].velocity.y - (-2.7232485f)) < 0.001f &&
              fabsf(pool.items[0].position.y - (-0.55350405f)) < 0.001f,
          "gravity and drag integrate exactly as specified over a few fixed steps");
    CoreParticlesFree(&pool);

    Check(CoreParticlesInit(&pool, 3), "a fourth particle pool allocates for the step-hook check");
    CoreParticle keep = {0}, drop = {0};
    keep.life = 10.0f;
    keep.kind = 1;
    drop.life = 10.0f;
    drop.kind = 99;
    CoreParticleEmit(&pool, &keep);
    CoreParticleEmit(&pool, &drop);
    CoreParticleEmit(&pool, &keep);
    int stepCalls = 0;
    CoreParticlesUpdate(&pool, 0.01f, ParticlesStepKeepExceptKind99, &stepCalls);
    bool anyDropped = false;
    for (int i = 0; i < pool.count; i++)
        anyDropped = anyDropped || pool.items[i].kind == 99;
    Check(stepCalls == 3 && pool.count == 2 && !anyDropped,
          "the step hook's false removes a particle the same way expiry does");
    CoreParticlesFree(&pool);
}

static void WaypointsChecks(void)
{
    CoreWaypoints w = {0};

    /* Distance decides the route, not hop count. a-b-c is the fewest-hops way from a to c (2 hops)
       but b is a long way out to the side; a-d-e-c threads the short leg in three hops and is far
       shorter overall -- the route CoreWaypointsNextHop/Path must actually take. */
    int a = CoreWaypointsAdd(&w, (Vector3){0, 0, 0});
    int b = CoreWaypointsAdd(&w, (Vector3){0, 50, 1.5f});
    int c = CoreWaypointsAdd(&w, (Vector3){0, 0, 3});
    int d = CoreWaypointsAdd(&w, (Vector3){0, 0, 1});
    int e = CoreWaypointsAdd(&w, (Vector3){0, 0, 2});
    Check(a == 0 && b == 1 && c == 2 && d == 3 && e == 4, "points are added in order, indexed from zero");
    Check(CoreWaypointsLink(&w, a, b) && CoreWaypointsLink(&w, b, c) && CoreWaypointsLink(&w, a, d) &&
              CoreWaypointsLink(&w, d, e) && CoreWaypointsLink(&w, e, c),
          "points link both ways");
    Check(CoreWaypointsLink(&w, a, b), "linking an already-linked pair again still answers true");

    Check(CoreWaypointsNextHop(&w, a, c) == d,
          "the shortest route by distance is taken even though it costs more hops than the way via b");
    int path[8];
    int n = CoreWaypointsPath(&w, a, c, path, 8);
    Check(n == 4 && path[0] == a && path[1] == d && path[2] == e && path[3] == c,
          "the path follows that same distance-shortest route, from..to inclusive");
    Check(CoreWaypointsNextHop(&w, a, a) == a, "from == to answers from without searching");

    int far = CoreWaypointsAdd(&w, (Vector3){100, 100, 100}); /* linked to nothing */
    Check(CoreWaypointsNextHop(&w, a, far) == -1, "an unreachable point answers -1");
    Check(CoreWaypointsPath(&w, a, far, path, 8) == 0, "a path to an unreachable point writes nothing");

    Check(CoreWaypointsNextHop(&w, a, 99) == -1 && CoreWaypointsNextHop(&w, -1, a) == -1,
          "a bad index answers -1, not a wild read");
    Check(!CoreWaypointsLink(&w, a, 99) && !CoreWaypointsLink(&w, -1, a),
          "linking a bad index answers false");
    Check(!CoreWaypointsLink(&w, a, a), "a point cannot link to itself");
    Check(CoreWaypointsPath(&w, a, 99, path, 8) == 0 && CoreWaypointsPath(&w, a, c, path, 0) == 0,
          "a bad index or too small a capacity writes nothing");

    Check(CoreWaypointsNearest(&w, (Vector3){0, 0, 0.9f}) == d,
          "the nearest point is found by straight-line distance");
    CoreWaypoints empty = {0};
    Check(CoreWaypointsNearest(&empty, (Vector3){0, 0, 0}) == -1, "an empty graph has no nearest point");

    CoreWaypoints full = {0};
    int last = -1;
    for (int i = 0; i < CORE_WAYPOINTS_MAX; i++)
        last = CoreWaypointsAdd(&full, (Vector3){(float)i, 0, 0});
    Check(last == CORE_WAYPOINTS_MAX - 1, "the graph fills to its capacity");
    Check(CoreWaypointsAdd(&full, (Vector3){0, 0, 0}) == -1, "a full graph refuses another point");

    CoreWaypoints hub = {0};
    int center = CoreWaypointsAdd(&hub, (Vector3){0, 0, 0});
    int spokes[CORE_WAYPOINT_LINKS + 1];
    for (int i = 0; i < CORE_WAYPOINT_LINKS + 1; i++)
        spokes[i] = CoreWaypointsAdd(&hub, (Vector3){(float)(i + 1), 0, 0});
    bool allLinked = true;
    for (int i = 0; i < CORE_WAYPOINT_LINKS; i++)
        allLinked = allLinked && CoreWaypointsLink(&hub, center, spokes[i]);
    Check(allLinked, "a point links up to its capacity");
    Check(!CoreWaypointsLink(&hub, center, spokes[CORE_WAYPOINT_LINKS]),
          "a full link list refuses one more");
}

// ---- DrawTrenchWorld: Q10 interpolation bridge into the radix-sorted queue ---------------------
static const char *trenchSolidVS =
    "#version 120\n"
    "attribute vec3 vertexPosition;\n"
    "uniform mat4 mvp;\n"
    "void main(){ gl_Position = mvp*vec4(vertexPosition,1.0); }\n";
static const char *trenchSolidBlueFS =
    "#version 120\nvoid main(){ gl_FragColor = vec4(0.0, 0.0, 1.0, 1.0); }\n";
static const char *trenchSolidMagentaFS =
    "#version 120\nvoid main(){ gl_FragColor = vec4(1.0, 0.0, 1.0, 1.0); }\n";

/* Spawn a body and mirror mealy_tick's world propagation: roots sit at their local Q10 position,
   children at parent_world + local. prev starts equal to pos (a pop-free spawn). */
static uint32_t TrenchTestBody(TrenchWorld *w, uint32_t parent, int32_t x, int32_t y, int32_t z)
{
    uint32_t h = trench_body_spawn(&w->bodies);
    uint32_t s = trench_handle_slot(h);
    w->bodies.col_parent[s] = parent;
    w->bodies.col_pos_x[s] = w->bodies.col_prev_x[s] = x;
    w->bodies.col_pos_y[s] = w->bodies.col_prev_y[s] = y;
    w->bodies.col_pos_z[s] = w->bodies.col_prev_z[s] = z;
    uint32_t ps = trench_handle_slot(parent);
    int32_t ox = parent ? w->world_x[ps] : 0;
    int32_t oy = parent ? w->world_y[ps] : 0;
    int32_t oz = parent ? w->world_z[ps] : 0;
    w->world_x[s] = ox + x;
    w->world_y[s] = oy + y;
    w->world_z[s] = oz + z;
    return h;
}

static uint32_t TrenchTestRenderable(TrenchWorld *w, uint32_t body, uint32_t mesh_id,
                                     uint32_t texture_id, uint32_t shader_id, TrenchColor tint)
{
    uint32_t h = trench_renderable_spawn(&w->renderables);
    uint32_t s = trench_handle_slot(h);
    w->renderables.col_body[s] = body;
    w->renderables.col_mesh_id[s] = mesh_id;
    w->renderables.col_texture_id[s] = texture_id;
    w->renderables.col_shader_id[s] = shader_id;
    w->renderables.col_tint[s] = tint;
    w->renderables.col_visible[s] = true;
    return h;
}

/* Orthographic 320x240 view: 8 world units tall, so exactly 30 pixels per world unit and the
   world origin lands on pixel (160, 120). Keeps every pixel expectation below exact arithmetic. */
static Camera3D TrenchTestCamera(void)
{
    Camera3D cam = {0};
    cam.position = (Vector3){0.0f, 0.0f, 10.0f};
    cam.target = (Vector3){0.0f, 0.0f, 0.0f};
    cam.up = (Vector3){0.0f, 1.0f, 0.0f};
    cam.fovy = 8.0f;
    cam.projection = CAMERA_ORTHOGRAPHIC;
    return cam;
}

static void TrenchTestDraw(RenderTexture2D rt, Camera3D cam, const TrenchWorld *w,
                           const TrenchAssetSet *assets, float alpha,
                           const TrenchFrustum *frustum, const Shader *override)
{
    BeginTextureMode(rt);
    ClearBackground(BLACK);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    BeginMode3D(cam);
    DrawTrenchWorld(w, assets, alpha, frustum, override);
    EndMode3D();
    EndTextureMode();
}

/* First and last x on row y whose pixel matches fg; -1/-1 when the row holds none. */
static void TrenchTestExtent(RenderTexture2D rt, int y, Color fg, int *lo, int *hi)
{
    Image img = LoadImageFromTexture(rt.texture);
    *lo = *hi = -1;
    for (int x = 0; x < img.width; x++)
    {
        Color c = GetImageColor(img, x, img.height - 1 - y);
        if (c.r == fg.r && c.g == fg.g && c.b == fg.b)
        {
            if (*lo < 0)
                *lo = x;
            *hi = x;
        }
    }
    UnloadImage(img);
}

static void DrawTrenchWorldChecks(void)
{
    static TrenchWorld world; /* several hundred KB: keep it off the stack */

    RenderTexture2D rt = {0};
    Check(MakeRT(&rt, 320, 240, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, true),
          "DrawTrenchWorld gets a depth-attached render target");
    if (!rt.id)
        return;

    Image redImg = GenImageColor(2, 2, RED);
    Image greenImg = GenImageColor(2, 2, GREEN);
    Image whiteImg = GenImageColor(2, 2, WHITE);
    Texture2D redTex = LoadTextureFromImage(redImg);
    Texture2D greenTex = LoadTextureFromImage(greenImg);
    Texture2D whiteTex = LoadTextureFromImage(whiteImg);
    UnloadImage(redImg);
    UnloadImage(greenImg);
    UnloadImage(whiteImg);

    Shader blueShader = LoadShaderFromMemory(trenchSolidVS, trenchSolidBlueFS);
    Shader magentaShader = LoadShaderFromMemory(trenchSolidVS, trenchSolidMagentaFS);
    Check(blueShader.id != 0 && magentaShader.id != 0, "solid-colour override shaders compile");

    Mesh cube = GenMeshCube(1.0f, 1.0f, 1.0f);
    Material mat = LoadMaterialDefault();
    mat.maps[MATERIAL_MAP_DIFFUSE].texture = redTex; /* the model's own diffuse */
    int meshMaterial = 0;
    Model model = {0};
    model.transform = MatrixIdentity();
    model.meshCount = 1;
    model.meshes = &cube;
    model.materialCount = 1;
    model.materials = &mat;
    model.meshMaterial = &meshMaterial;
    Texture2D textures[2] = {greenTex, whiteTex}; /* texture_id 1 and 2 */
    Shader shaders[1] = {blueShader};             /* shader_id 1 */
    TrenchAssetSet assets = {
        .models = &model, .modelCount = 1,
        .textures = textures, .textureCount = 2,
        .shaders = shaders, .shaderCount = 1,
    };
    Camera3D cam = TrenchTestCamera();
    const TrenchColor white = {255, 255, 255, 255};

    /* 1. Hierarchy offsets, 1-based asset IDs, tint, visibility and dead-body filtering. */
    trench_world_init(&world);
    uint32_t parent = TrenchTestBody(&world, 0, -3072, 0, 0);      /* root at x = -3 -> px 70 */
    uint32_t child = TrenchTestBody(&world, parent, 1024, 0, 0);   /* world x = -2 -> px 100 */
    uint32_t hidden = TrenchTestBody(&world, 0, 0, 0, 0);          /* centre, invisible */
    uint32_t dead = TrenchTestBody(&world, 0, 3072, 0, 0);         /* x = +3 -> px 250, killed */
    uint32_t tinted = TrenchTestBody(&world, 0, 0, 2048, 0);       /* y = +2 -> (160, 60) */
    uint32_t shaded = TrenchTestBody(&world, 0, 3072, 2048, 0);    /* (250, 60) */
    uint32_t ghost = TrenchTestBody(&world, 0, -3072, -2048, 0);   /* (70, 180), bad mesh_id */
    TrenchTestRenderable(&world, parent, 1, 0, 0, white);          /* own red diffuse */
    TrenchTestRenderable(&world, child, 1, 1, 0, white);           /* green override */
    uint32_t hiddenR = TrenchTestRenderable(&world, hidden, 1, 2, 0, (TrenchColor){0, 0, 255, 255});
    TrenchTestRenderable(&world, dead, 1, 2, 0, (TrenchColor){255, 255, 0, 255});
    TrenchTestRenderable(&world, tinted, 1, 2, 0, (TrenchColor){0, 255, 0, 255});
    TrenchTestRenderable(&world, shaded, 1, 0, 1, white);          /* shader_id 1 -> solid blue */
    TrenchTestRenderable(&world, ghost, 99, 0, 0, white);          /* out of range: skipped */
    world.renderables.col_visible[trench_handle_slot(hiddenR)] = false;
    Check(trench_body_destroy(&world.bodies, dead), "dead-body fixture body destroys");

    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 70, 120), RED),
          "texture_id 0 keeps the model's own diffuse texture");
    Check(Same(Pixel(rt, 100, 120), GREEN),
          "child body renders at parent world offset + local Q10 position, texture_id 1 overrides diffuse");
    Check(Same(Pixel(rt, 160, 120), BLACK),
          "invisible renderable draws zero pixels");
    Check(Same(Pixel(rt, 250, 120), BLACK),
          "renderable whose body died draws zero pixels");
    Check(Same(Pixel(rt, 160, 60), (Color){0, 255, 0, 255}),
          "opaque tint multiplies the white texture pixel-accurately");
    Check(Same(Pixel(rt, 250, 60), (Color){0, 0, 255, 255}),
          "shader_id 1 selects assets.shaders[0]");
    Check(Same(Pixel(rt, 70, 180), BLACK),
          "mesh_id outside 1..modelCount is skipped");

    /* The override shader beats both the material shader and shader_id, on every row. */
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, &magentaShader);
    Check(Same(Pixel(rt, 250, 60), MAGENTA) && Same(Pixel(rt, 70, 120), MAGENTA),
          "non-NULL override shader wins over shader_id and material shaders");

    /* 2. Translucency: tint.a routes through the blend pass; a=128 lands halfway between the
          a=0 (background) and a=255 (opaque) pixels. */
    trench_world_init(&world);
    uint32_t glass = TrenchTestBody(&world, 0, 0, 0, 0);
    uint32_t glassR = TrenchTestRenderable(&world, glass, 1, 2, 0, white);
    uint32_t glassSlot = trench_handle_slot(glassR);
    Color blendPx[3];
    const unsigned char alphas[3] = {0, 128, 255};
    for (int i = 0; i < 3; i++)
    {
        world.renderables.col_tint[glassSlot] = (TrenchColor){255, 255, 255, alphas[i]};
        TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
        blendPx[i] = Pixel(rt, 160, 120);
    }
    Check(blendPx[0].r == 0 && blendPx[2].r == 255 && blendPx[2].g == 255 && blendPx[2].b == 255,
          "tint.a 0 leaves the background and tint.a 255 is fully opaque");
    Check(abs(2 * blendPx[1].r - (blendPx[0].r + blendPx[2].r)) <= 1 &&
              blendPx[1].r == blendPx[1].g && blendPx[1].g == blendPx[1].b,
          "tint.a 128 blends strictly halfway between the a=0 and a=255 pixels");

    /* 3. Q10 interpolation: a moving root and a moving child on a static parent. Coverage
          extents at alpha 0.5 must sit exactly midway between the alpha 0 and alpha 1 extents. */
    trench_world_init(&world);
    uint32_t anchor = TrenchTestBody(&world, 0, -3072, 2048, 0);   /* static parent at (-3, +2) */
    uint32_t mover = TrenchTestBody(&world, anchor, 0, -2048, 0);  /* child local y = -2 -> row 120 */
    uint32_t root = TrenchTestBody(&world, 0, 0, -2048, 0);        /* root row 180 */
    uint32_t moverSlot = trench_handle_slot(mover);
    uint32_t rootSlot = trench_handle_slot(root);
    /* Step the local x from 0 to +2 (child) and -2 to +2 (root); refresh world_x the way
       trench_world_step's propagation would after integration. */
    world.bodies.col_prev_x[moverSlot] = 0;
    world.bodies.col_pos_x[moverSlot] = 2048;
    world.world_x[moverSlot] = world.world_x[trench_handle_slot(anchor)] + 2048;
    world.bodies.col_prev_x[rootSlot] = -2048;
    world.bodies.col_pos_x[rootSlot] = 2048;
    world.world_x[rootSlot] = 2048;
    TrenchTestRenderable(&world, anchor, 1, 2, 0, white);
    TrenchTestRenderable(&world, mover, 1, 0, 0, white);   /* red child */
    TrenchTestRenderable(&world, root, 1, 1, 0, white);    /* green root */

    int childLo[3], childHi[3], rootLo[3], rootHi[3];
    const float stepAlpha[3] = {0.0f, 0.5f, 1.0f};
    for (int i = 0; i < 3; i++)
    {
        TrenchTestDraw(rt, cam, &world, &assets, stepAlpha[i], NULL, NULL);
        TrenchTestExtent(rt, 120, RED, &childLo[i], &childHi[i]);
        TrenchTestExtent(rt, 180, GREEN, &rootLo[i], &rootHi[i]);
    }
    Check(childLo[0] >= 0 && childLo[1] >= 0 && childLo[2] >= 0 &&
              rootLo[0] >= 0 && rootLo[1] >= 0 && rootLo[2] >= 0,
          "moving bodies rasterize at every interpolation alpha");
    Check(abs(2 * (childLo[1] + childHi[1]) - (childLo[0] + childHi[0] + childLo[2] + childHi[2])) <= 1,
          "child coverage at alpha 0.5 sits strictly halfway between alpha 0 and 1 (parent offset + Q10 lerp)");
    Check(abs(2 * (rootLo[1] + rootHi[1]) - (rootLo[0] + rootHi[0] + rootLo[2] + rootHi[2])) <= 1,
          "root coverage at alpha 0.5 sits strictly halfway between alpha 0 and 1");
    Check(Same(Pixel(rt, 160, 120), BLACK),
          "alpha 1 coverage has moved past the screen centre");
    TrenchTestDraw(rt, cam, &world, &assets, 0.5f, NULL, NULL);
    Check(Same(Pixel(rt, 100, 120), RED) && Same(Pixel(rt, 160, 180), GREEN),
          "alpha 0.5 places child at parent_offset + midpoint and root at its midpoint");
    Check(Same(Pixel(rt, 70, 120), BLACK) && Same(Pixel(rt, 130, 120), BLACK) &&
              Same(Pixel(rt, 100, 180), BLACK) && Same(Pixel(rt, 220, 180), BLACK),
          "alpha 0.5 covers neither endpoint position");

    /* Out-of-range alphas clamp to the ends of the step. */
    int lo, hi, lo2, hi2;
    TrenchTestDraw(rt, cam, &world, &assets, -0.25f, NULL, NULL);
    TrenchTestExtent(rt, 180, GREEN, &lo, &hi);
    TrenchTestDraw(rt, cam, &world, &assets, 0.0f, NULL, NULL);
    TrenchTestExtent(rt, 180, GREEN, &lo2, &hi2);
    Check(lo == lo2 && hi == hi2, "alpha below 0 clamps to the alpha 0 image");
    TrenchTestDraw(rt, cam, &world, &assets, 1.25f, NULL, NULL);
    TrenchTestExtent(rt, 180, GREEN, &lo, &hi);
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    TrenchTestExtent(rt, 180, GREEN, &lo2, &hi2);
    Check(lo == lo2 && hi == hi2, "alpha above 1 clamps to the alpha 1 image");

    /* 4. col_rot rotates in local space before the world translation: a cube at x = +2 turned 45
          degrees about Y keeps its centre on px 220 and widens to sqrt(2) units (~42 px). */
    trench_world_init(&world);
    uint32_t spun = TrenchTestBody(&world, 0, 2048, 0, 0);
    world.bodies.col_rot[trench_handle_slot(spun)] =
        (TrenchQuat){0.0f, sinf(PI / 8.0f), 0.0f, cosf(PI / 8.0f)};
    TrenchTestRenderable(&world, spun, 1, 0, 0, white);
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 220, 120), RED) && Same(Pixel(rt, 238, 120), RED) &&
              Same(Pixel(rt, 245, 120), BLACK),
          "col_rot rotates the mesh about its own centre, then translates (rotation-before-translation order)");

    /* 4b. col_scale scales in local space before col_rot and translation:
           (a) body at (-2, 0, 0) scaled (3, 2, 1) stretches to 90x60 px centred at (100, 120);
           (b) body at (+2, 0, 0) scaled (2, 0.5, 1) and rotated 90 deg about Z maps the 2x axis
               onto Y (60 px tall) and the 0.5x axis onto X (15 px wide) at (220, 120). */
    trench_world_init(&world);
    uint32_t scaled = TrenchTestBody(&world, 0, -2048, 0, 0);
    world.bodies.col_scale[trench_handle_slot(scaled)] = (TrenchVec3){3.0f, 2.0f, 1.0f};
    TrenchTestRenderable(&world, scaled, 1, 0, 0, white);
    uint32_t scaledRot = TrenchTestBody(&world, 0, 2048, 0, 0);
    uint32_t scaledRotSlot = trench_handle_slot(scaledRot);
    world.bodies.col_scale[scaledRotSlot] = (TrenchVec3){2.0f, 0.5f, 1.0f};
    world.bodies.col_rot[scaledRotSlot] = (TrenchQuat){0.0f, 0.0f, sinf(PI / 4.0f), cosf(PI / 4.0f)};
    TrenchTestRenderable(&world, scaledRot, 1, 0, 0, white);
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 60, 120), RED) && Same(Pixel(rt, 140, 120), RED) &&
              Same(Pixel(rt, 50, 120), BLACK) && Same(Pixel(rt, 150, 120), BLACK) &&
              Same(Pixel(rt, 100, 95), RED) && Same(Pixel(rt, 100, 145), RED) &&
              Same(Pixel(rt, 100, 85), BLACK) && Same(Pixel(rt, 100, 155), BLACK),
          "col_scale applies anisotropic 3D scaling along X and Y");
    Check(Same(Pixel(rt, 220, 95), RED) && Same(Pixel(rt, 220, 145), RED) &&
              Same(Pixel(rt, 232, 120), BLACK) && Same(Pixel(rt, 208, 120), BLACK),
          "col_scale applies before col_rot and translation (scale-rotate-translate order)");

    /* 5. Frustum culling: a frustum looking elsewhere culls a cube that is plainly on screen,
          while the true view frustum keeps it. */
    trench_world_init(&world);
    uint32_t centre = TrenchTestBody(&world, 0, 0, 0, 0);
    TrenchTestRenderable(&world, centre, 1, 0, 0, white);
    TrenchFrustum realFrustum, tightFrustum;
    BeginTextureMode(rt);
    ClearBackground(BLACK);
    BeginMode3D(cam);
    Matrix proj = rlGetMatrixProjection();
    TrenchFrustumFromMatrix(&realFrustum, MatrixMultiply(rlGetMatrixModelview(), proj));
    Matrix awayView = MatrixLookAt((Vector3){100.0f, 0.0f, 10.0f},
                                   (Vector3){100.0f, 0.0f, 0.0f}, (Vector3){0.0f, 1.0f, 0.0f});
    TrenchFrustumFromMatrix(&tightFrustum, MatrixMultiply(awayView, proj));
    EndMode3D();
    EndTextureMode();
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 160, 120), RED), "NULL frustum draws the on-screen cube");
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, &realFrustum, NULL);
    Check(Same(Pixel(rt, 160, 120), RED), "the true view frustum keeps the on-screen cube");
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, &tightFrustum, NULL);
    Check(Same(Pixel(rt, 160, 120), BLACK),
          "a frustum looking elsewhere culls the on-screen cube to zero pixels");

    /* 6. Moving parent hierarchical interpolation: when a parent body moves in the same tick,
          its child interpolates smoothly along the parent chain instead of jumping to the
          parent's end-of-tick world position at alpha = 0. */
    trench_world_init(&world);
    uint32_t movParent = TrenchTestBody(&world, 0, -2048, 0, 0);
    uint32_t movChild = TrenchTestBody(&world, movParent, 0, 0, 0);
    uint32_t mpSlot = trench_handle_slot(movParent);
    uint32_t mcSlot = trench_handle_slot(movChild);
    world.bodies.col_prev_x[mpSlot] = -2048;
    world.bodies.col_pos_x[mpSlot] = 2048;
    world.world_x[mpSlot] = 2048;
    world.world_x[mcSlot] = 2048;
    TrenchTestRenderable(&world, movChild, 1, 1, 0, white); /* green child */
    int mcLo[3], mcHi[3];
    for (int i = 0; i < 3; i++)
    {
        TrenchTestDraw(rt, cam, &world, &assets, stepAlpha[i], NULL, NULL);
        TrenchTestExtent(rt, 120, GREEN, &mcLo[i], &mcHi[i]);
    }
    Check(mcLo[0] >= 0 && mcLo[1] >= 0 && mcLo[2] >= 0,
          "child of moving parent rasterizes at all interpolation alphas");
    Check(abs(2 * (mcLo[1] + mcHi[1]) - (mcLo[0] + mcHi[0] + mcLo[2] + mcHi[2])) <= 1 &&
              mcHi[0] < mcLo[2],
          "child of moving parent interpolates smoothly along parent chain without 1-tick step jitter");

    /* 7. model->transform composition: a non-identity Model.transform composes before body transform. */
    Model shiftedModel = model;
    shiftedModel.transform = MatrixTranslate(0.0f, 2.0f, 0.0f);
    Model twoModels[2] = {model, shiftedModel};
    TrenchAssetSet assets2 = assets;
    assets2.models = twoModels;
    assets2.modelCount = 2;
    trench_world_init(&world);
    uint32_t originBody = TrenchTestBody(&world, 0, 0, 0, 0);
    TrenchTestRenderable(&world, originBody, 2, 0, 0, white); /* red shifted cube -> y = +2 (row 60) */
    TrenchTestDraw(rt, cam, &world, &assets2, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 160, 60), RED) && Same(Pixel(rt, 160, 120), BLACK),
          "DrawTrenchWorld composes model->transform before the body transform");

    /* UnloadMaterial releases the red diffuse and the maps; the rest is ours to free. */
    UnloadMaterial(mat);
    UnloadTexture(greenTex);
    UnloadTexture(whiteTex);
    UnloadShader(blueShader);
    UnloadShader(magentaShader);
    UnloadMesh(cube);
    CoreUnloadRT(&rt);
}

static void Phase5ArchitectureChecks(void)
{
    /* 1. 64-Bit Radix-Sorted Render Queue, TRENCH_PASS_OVERLAY & uint16_t Indexed Mesh Builder Check */
    {
        TrenchRenderPassTable passTable = TrenchRenderPassTableDefault();
        Check(passTable.passes[TRENCH_PASS_OVERLAY].enabled &&
                  passTable.passes[TRENCH_PASS_WORLD_OPAQUE].enabled,
              "default render pass table enables world opaque and overlay passes");

        MB mb;
        Check(MBInit(&mb, 8), "MBInit initializes quad mesh builder");
        const Vector3 qpos[4] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
        const Vector2 quv[4] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        Check(EmitQuadN(&mb, qpos, (Vector3){0, 0, 1}, quv), "EmitQuadN emits quad vertices");
        Mesh mesh = {0};
        Check(MBMesh(&mb, &mesh), "MBMesh builds and uploads indexed quad mesh");
        Check(mesh.vertexCount == 4 && mesh.triangleCount == 2 && mesh.indices != NULL,
              "MBMesh deduplicates quads into 4 vertices and 6 uint16 indices");
        MBFree(&mb);

        MB mb2;
        Check(MBInit(&mb2, 8) && EmitQuadN(&mb2, qpos, (Vector3){0, 0, 1}, quv),
              "second quad mesh builder emits quad");
        Mesh mesh2 = {0};
        Check(MBMesh(&mb2, &mesh2), "second MBMesh builds");
        MBFree(&mb2);

        const Mesh *loMesh = (mesh.vboId && mesh2.vboId && mesh.vboId[0] <= mesh2.vboId[0]) ? &mesh : &mesh2;
        const Mesh *hiMesh = (loMesh == &mesh) ? &mesh2 : &mesh;
        if (loMesh->vboId && hiMesh->vboId && loMesh->vboId[0] == hiMesh->vboId[0])
            Check(false, "distinct MBMesh instances hold distinct VBO IDs");

        Material baseMat = LoadMaterialDefault();
        MaterialMap mapA = baseMat.maps ? baseMat.maps[MATERIAL_MAP_DIFFUSE] : (MaterialMap){0};
        MaterialMap mapB = mapA;
        MaterialMap mapC = mapA;
        mapA.texture.id = 10u;
        mapB.texture.id = 20u;
        mapC.texture.id = 1u;

        Material matS10T10 = baseMat;
        matS10T10.shader.id = 10u;
        matS10T10.maps = &mapA;
        Material matS10T20 = baseMat;
        matS10T20.shader.id = 10u;
        matS10T20.maps = &mapB;
        Material matS20T1 = baseMat;
        matS20T1.shader.id = 20u;
        matS20T1.maps = &mapC;

        TrenchRenderQueue rq;
        Check(TrenchRenderQueueInit(&rq, 8), "TrenchRenderQueueInit allocates queue");
        Matrix id = MatrixIdentity();
        /* Tag each submission in tint.r (1..7) to check radix-sorted order cleanly. */
        Check(TrenchRenderQueueSubmit(&rq, TRENCH_PASS_OVERLAY, 0, loMesh, matS10T10, id,
                                      (Color){8, 255, 255, 255}, 1.0f, 100.0f) && /* overlay pass */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS10T10, id,
                                          (Color){7, 255, 255, 128}, 10.0f, 100.0f) && /* trans near */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS20T1, id,
                                          (Color){5, 255, 255, 255}, 5.0f, 100.0f) && /* shader 20 */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS10T20, id,
                                          (Color){4, 255, 255, 255}, 5.0f, 100.0f) && /* shader 10, tex 20 */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, hiMesh, matS10T10, id,
                                          (Color){3, 255, 255, 255}, 5.0f, 100.0f) && /* shader 10, tex 10, hiMesh */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS10T10, id,
                                          (Color){2, 255, 255, 255}, 80.0f, 100.0f) && /* opaque far */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS10T10, id,
                                          (Color){1, 255, 255, 255}, 20.0f, 100.0f) && /* opaque near */
                  TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, hiMesh, matS20T1, id,
                                          (Color){6, 255, 255, 128}, 90.0f, 100.0f), /* trans far */
              "TrenchRenderQueueSubmit enqueues opaque, translucent and overlay draws");

        TrenchRenderQueueSort(&rq);
        bool orderOk = (rq.count == 8u);
        for (size_t i = 0; i < rq.count && orderOk; i++)
        {
            if (rq.cmds[i].tint.r != (unsigned char)(i + 1u))
                orderOk = false;
            if (i + 1u < rq.count && rq.cmds[i].sort_key > rq.cmds[i + 1u].sort_key)
                orderOk = false;
        }
        Check(orderOk,
              "TrenchRenderQueue radix sort orders opaque state-first, translucent back-to-front, and TRENCH_PASS_OVERLAY after world passes");

        TrenchRenderQueueFree(&rq);
        UnloadMaterial(baseMat);
        UnloadMesh(mesh);
        UnloadMesh(mesh2);
    }

    /* 3. CPU SSE2 Skinning & No-Double-Skinning Guard Check */
    {
        float verts[6] = {1.0f, 2.0f, 3.0f, -2.0f, 0.5f, 4.0f};
        float norms[6] = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f};
        unsigned char boneIds[8] = {0, 1, 0, 0, 0, 1, 0, 0};
        float boneWeights[8] = {0.5f, 0.5f, 0.0f, 0.0f, 0.5f, 0.5f, 0.0f, 0.0f};
        Mesh cpuMesh = {
            .vertexCount = 2,
            .triangleCount = 0,
            .vertices = verts,
            .normals = norms,
            .boneIds = boneIds,
            .boneWeights = boneWeights,
            .boneCount = 2,
        };
        Matrix boneMats[2] = {
            MatrixMultiply(MatrixRotateXYZ((Vector3){0.3f, -0.4f, 0.2f}), MatrixTranslate(1.5f, -2.0f, 3.0f)),
            MatrixMultiply(MatrixRotateXYZ((Vector3){-0.2f, 0.5f, -0.3f}), MatrixTranslate(-0.5f, 4.0f, -1.0f)),
        };
        ActorSkinMeshCpu(&cpuMesh, boneMats, 2);
        Check(cpuMesh.animVertices != NULL && cpuMesh.animNormals != NULL,
              "ActorSkinMeshCpu allocates animVertices and animNormals");
        bool posOk = cpuMesh.animVertices != NULL;
        bool nrmOk = cpuMesh.animNormals != NULL;
        for (int v = 0; v < 2 && posOk && nrmOk; v++)
        {
            Vector3 p = {verts[v * 3 + 0], verts[v * 3 + 1], verts[v * 3 + 2]};
            Vector3 p0 = Vector3Transform(p, boneMats[0]);
            Vector3 p1 = Vector3Transform(p, boneMats[1]);
            Vector3 expectP = Vector3Scale(Vector3Add(p0, p1), 0.5f);
            Vector3 gotP = {cpuMesh.animVertices[v * 3 + 0], cpuMesh.animVertices[v * 3 + 1],
                            cpuMesh.animVertices[v * 3 + 2]};
            if (Vector3Distance(gotP, expectP) >= 1e-5f)
                posOk = false;

            Matrix r0 = boneMats[0];
            r0.m12 = r0.m13 = r0.m14 = 0.0f;
            Matrix r1 = boneMats[1];
            r1.m12 = r1.m13 = r1.m14 = 0.0f;
            Vector3 n = {norms[v * 3 + 0], norms[v * 3 + 1], norms[v * 3 + 2]};
            Vector3 expectN = Vector3Scale(Vector3Add(Vector3Transform(n, r0), Vector3Transform(n, r1)), 0.5f);
            Vector3 gotN = {cpuMesh.animNormals[v * 3 + 0], cpuMesh.animNormals[v * 3 + 1],
                            cpuMesh.animNormals[v * 3 + 2]};
            if (Vector3Distance(gotN, expectN) >= 1e-5f)
                nrmOk = false;
        }
        Check(posOk && nrmOk,
              "ActorSkinMeshCpu matches exact 0.5 * M0 * v + 0.5 * M1 * v within 1e-5f");
        MemFree(cpuMesh.animVertices);
        MemFree(cpuMesh.animNormals);

        /* Verify ActorUploadPose no-double-skinning guard resets boneMatrices to Identity. */
        BoneInfo bones[2] = {
            {.name = "root", .parent = -1},
            {.name = "child", .parent = 0},
        };
        Transform bindPose[2] = {
            {.translation = {0, 0, 0}, .rotation = QuaternionIdentity(), .scale = {1, 1, 1}},
            {.translation = {0, 1, 0}, .rotation = QuaternionIdentity(), .scale = {1, 1, 1}},
        };
        Transform animFrame[2] = {
            {.translation = {2, 0, 0}, .rotation = QuaternionFromEuler(0.1f, 0.2f, 0.0f), .scale = {1, 1, 1}},
            {.translation = {2, 1.5f, 0}, .rotation = QuaternionFromEuler(0.0f, -0.3f, 0.2f), .scale = {1, 1, 1}},
        };
        Transform *framePoses[1] = {animFrame};
        ModelAnimation anim = {
            .boneCount = 2,
            .frameCount = 1,
            .bones = bones,
            .framePoses = framePoses,
        };
        float triVerts[9] = {1, 2, 3, 0, 1, 0, -1, 0, 2};
        unsigned char triIds[12] = {0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0};
        float triWeights[12] = {0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0, 0.5f, 0.5f, 0, 0};
        Matrix meshBoneMats[2] = {boneMats[0], boneMats[1]};
        Mesh riggedMesh = {
            .vertexCount = 3,
            .triangleCount = 1,
            .vertices = triVerts,
            .boneIds = triIds,
            .boneWeights = triWeights,
            .boneMatrices = meshBoneMats,
            .boneCount = 2,
        };
        Material riggedMat = LoadMaterialDefault();
        int meshMatIdx = 0;
        Model riggedModel = {
            .transform = MatrixIdentity(),
            .meshCount = 1,
            .materialCount = 1,
            .meshes = &riggedMesh,
            .materials = &riggedMat,
            .meshMaterial = &meshMatIdx,
            .boneCount = 2,
            .bones = bones,
            .bindPose = bindPose,
        };
        ActorClip clip = {.animation = &anim, .fps = 30.0f};
        Actor actor;
        Check(ActorInit(&actor, &riggedModel, &clip, 1), "ActorInit accepts 2-bone CPU-skinned model");
        ActorSetCpuSkinning(&actor, true);
        ActorUploadPose(&actor, 1.0f);
        Matrix ident = MatrixIdentity();
        bool guardOk = (memcmp(&meshBoneMats[0], &ident, sizeof ident) == 0) &&
                       (memcmp(&meshBoneMats[1], &ident, sizeof ident) == 0);
        Check(guardOk, "CPU skinning resets mesh boneMatrices to identity to prevent double-skinning");
        Vector3 v0 = {triVerts[0], triVerts[1], triVerts[2]};
        Vector3 expect0 = Vector3Scale(
            Vector3Add(Vector3Transform(v0, actor.matrices[0]), Vector3Transform(v0, actor.matrices[1])), 0.5f);
        Vector3 got0 = riggedMesh.animVertices
                           ? (Vector3){riggedMesh.animVertices[0], riggedMesh.animVertices[1], riggedMesh.animVertices[2]}
                           : (Vector3){0};
        Check(riggedMesh.animVertices != NULL && Vector3Distance(got0, expect0) < 1e-5f,
              "ActorUploadPose skins vertices on CPU matching 0.5*M0*v + 0.5*M1*v");
        MemFree(riggedMesh.animVertices);
        UnloadMaterial(riggedMat);
    }
}

// ---- .font_c: embedded ASCII default, O(1) ASCII LUT, O(log N) non-ASCII, single-atlas batch ---
static void CoreFontChecks(void)
{
    CoreFont font = {0};
    Check(CoreFontLoadDefault(&font), "the embedded default .font_c loads with zero external files");
    if (!font.atlas.id)
        return;
    Check(font.atlas.id != 0, "the embedded default font owns a real atlas texture");
    Check(font.glyphCount == 95u && font.lineHeight == 16 && font.baseSize == 16 &&
              font.atlas.width <= 2048 && font.atlas.height <= 2048,
          "the embedded default .font_c carries 95 printable ASCII (8x16) glyphs within GL 2.1 limits");
    Check(font.ascii_lut[(uint32_t)'A'] == ('A' - 0x20) &&
              CoreFontGlyphIndex(&font, 'A') == font.ascii_lut[(uint32_t)'A'] &&
              font.fallback_index == font.ascii_lut[(uint32_t)'?'],
          "O(1) ASCII LUT maps printable ASCII directly and caches '?' fallback index");
    Check(CoreFontGlyphIndex(&font, 0x00E9u) == -1 && CoreFontGlyphIndex(&font, 0x10FFFFu) == -1,
          "codepoints outside the embedded ASCII font return -1");
    {
        uint32_t syntheticCps[2048];
        for (uint32_t i = 0; i < 2048; i++)
            syntheticCps[i] = i < 1500 ? (0x20u + i) : (0x4E00u + (i - 1500u));
        CoreFont synthetic = {.glyphCount = 2048, .codepoints = syntheticCps};
        Check(CoreFontGlyphIndex(&synthetic, 0x4E2Du) == 1545,
              "O(log N) binary search locates CJK U+4E2D in a 2048-glyph table");
        Check(CoreFontGlyphIndex(&synthetic, 0x3000u) == -1,
              "O(log N) binary search rejects gaps between Unicode blocks");
    }
    Vector2 one = CoreFontMeasure(&font, "A", (float)font.baseSize, 0);
    Vector2 two = CoreFontMeasure(&font, "AA", (float)font.baseSize, 0);
    Check(one.x == 8.0f && two.x == 16.0f && one.y == 16.0f,
          "measuring advances by the 8x16 glyph metrics");

    // Every draw path lands pixels in the render target under GL 2.1: a solid rect through the
    // white texel, a nine-slice stretched from a glyph cell, and text batched on one atlas.
    BeginTextureMode(scratch);
    ClearBackground(BLACK);
    CoreFontDrawRect(&font, (Rectangle){10, 10, 60, 20}, RED);
    int glyph = CoreFontGlyphIndex(&font, 'A');
    CoreFontDrawNineSlice(&font, font.atlas, font.srcRects[glyph], 1, 1, 1, 1,
                          (Rectangle){100, 10, 80, 40}, GREEN);
    CoreFontDrawText(&font, "Hi!", (Vector2){10, 60}, 16, 1, WHITE);
    EndTextureMode();
    Image shot = LoadImageFromTexture(scratch.texture);
    ImageFlipVertical(&shot);
    int rectPixels = 0, slicePixels = 0, textPixels = 0;
    for (int y = 0; y < shot.height; y++)
        for (int x = 0; x < shot.width; x++)
        {
            Color c = GetImageColor(shot, x, y);
            int lit = c.r + c.g + c.b > 0;
            if (x >= 10 && x < 70 && y >= 10 && y < 30)
                rectPixels += lit;
            if (x >= 100 && x < 180 && y >= 10 && y < 50)
                slicePixels += lit;
            if (x >= 10 && x < 60 && y >= 60 && y < 80)
                textPixels += lit;
        }
    UnloadImage(shot);
    Check(rectPixels > 100, "CoreFontDrawRect fills its rectangle through the white texel");
    Check(slicePixels > 100, "CoreFontDrawNineSlice stretches atlas art into the destination");
    Check(textPixels > 20, "CoreFontDrawText draws embedded ASCII glyphs");

    /* The textureless nine-slice path: the degenerate white source collapses to one solid quad,
       which must still fill the destination rather than returning early. */
    BeginTextureMode(scratch);
    ClearBackground(BLACK);
    CoreFontDrawNineSlice(&font, (Texture2D){0}, (Rectangle){0, 0, 0, 0}, 1, 1, 1, 1,
                          (Rectangle){40, 40, 60, 30}, WHITE);
    EndTextureMode();
    Image white = LoadImageFromTexture(scratch.texture);
    ImageFlipVertical(&white);
    int whitePixels = 0;
    for (int y = 40; y < 70; y++)
        for (int x = 40; x < 100; x++)
        {
            Color c = GetImageColor(white, x, y);
            whitePixels += c.r > 200 && c.g > 200 && c.b > 200;
        }
    UnloadImage(white);
    Check(whitePixels > 1500, "a textureless nine-slice draws a solid white quad");
    CoreFontFree(&font);

    /* Custom .font_c built via TrenchFontCWrite and loaded via CoreFontLoad: tests O(1) ASCII LUT,
       O(log N) non-ASCII lookup (Latin-1 U+00E9, CJK U+4E2D, supplementary emoji U+1F600),
       multi-byte UTF-8 decode/fallback, and single-atlas batching of rect + nine-slice + text. */
    enum { CW = 64, CH = 32 };
    unsigned char *atlasPixels = calloc((size_t)CW * (size_t)CH * 4u, 1u);
    const uint32_t cps[8] = {0x20u, 0x3Fu, 0x41u, 0x48u, 0x69u, 0x00E9u, 0x4E2Du, 0x1F600u};
    TrenchFontCGlyph glyphs[8];
    for (uint32_t i = 0; i < 8u; i++)
    {
        uint16_t gx = (uint16_t)(i * 8u);
        glyphs[i] = (TrenchFontCGlyph){
            .codepoint = cps[i],
            .x = gx,
            .y = 0u,
            .w = (i == 0u) ? 0u : 8u,
            .h = (i == 0u) ? 0u : 16u,
            .xoff = 0,
            .yoff = 0,
            .xadvance = 8,
            .pad = 0,
        };
        if (atlasPixels && i > 0u)
        {
            for (int py = 2; py < 14; py++)
                for (int px = 1; px < 7; px++)
                {
                    size_t idx = ((size_t)py * CW + (size_t)(gx + px)) * 4u;
                    atlasPixels[idx + 0] = 255u;
                    atlasPixels[idx + 1] = 255u;
                    atlasPixels[idx + 2] = 255u;
                    atlasPixels[idx + 3] = 255u;
                }
        }
    }
    if (atlasPixels)
    {
        size_t wp = ((size_t)(CH - 1) * CW + (size_t)(CW - 1)) * 4u;
        atlasPixels[wp + 0] = atlasPixels[wp + 1] = atlasPixels[wp + 2] = atlasPixels[wp + 3] = 255u;
    }
    TrenchFontCData fontData = {
        .header = {CW, CH, 16u, 16u, CW - 1u, CH - 1u},
        .glyphCount = 8u,
        .glyphs = glyphs,
        .pixels = atlasPixels,
    };
    unsigned char *fntcBytes = NULL;
    uint32_t fntcSize = 0u;
    bool builtFntc = atlasPixels && TrenchFontCWrite(&fontData, &fntcBytes, &fntcSize);
    free(atlasPixels);
    Check(builtFntc && fntcSize > 0u, "TrenchFontCWrite serializes a mixed ASCII/UTF-8 .font_c");
    const char *fontcPath = Scratch("regression_utf8.font_c");
    if (builtFntc)
    {
        FILE *ff = fopen(fontcPath, "wb");
        if (ff)
        {
            fwrite(fntcBytes, 1, fntcSize, ff);
            fclose(ff);
        }
        free(fntcBytes);
    }
    CoreFont utf8Font = {0};
    Check(CoreFontLoad(&utf8Font, fontcPath), "CoreFontLoad loads the custom UTF-8 .font_c");
    remove(fontcPath);
    if (utf8Font.atlas.id)
    {
        Check(utf8Font.glyphCount == 8u &&
                  utf8Font.ascii_lut[(uint32_t)'A'] == 2 &&
                  utf8Font.ascii_lut[(uint32_t)'Z'] == -1 &&
                  utf8Font.fallback_index == 1 &&
                  CoreFontGlyphIndex(&utf8Font, 'A') == 2 &&
                  CoreFontGlyphIndex(&utf8Font, 0x00E9u) == 5 &&
                  CoreFontGlyphIndex(&utf8Font, 0x4E2Du) == 6 &&
                  CoreFontGlyphIndex(&utf8Font, 0x1F600u) == 7 &&
                  CoreFontGlyphIndex(&utf8Font, 0x3000u) == -1 &&
                  CoreFontGlyphIndex(&utf8Font, 0x10FFFFu) == -1,
              "loaded .font_c populates O(1) ASCII LUT and resolves multi-byte UTF-8 via O(log N) binary search");
        Vector2 utf8Size = CoreFontMeasure(&utf8Font, "Hi \xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80", 16.0f, 0.0f);
        Check(utf8Size.x == 48.0f && utf8Size.y == 16.0f,
              "CoreFontMeasure decodes 1-, 2-, 3- and 4-byte UTF-8 sequences accurately");
        Vector2 fallbackSize = CoreFontMeasure(&utf8Font, "\xE3\x80\x80", 16.0f, 0.0f);
        Check(fallbackSize.x == 8.0f, "missing UTF-8 codepoint falls back to '?' advance");
        Check(utf8Font.whiteRec.width == 0.0f && utf8Font.whiteRec.height == 0.0f,
              "single-atlas whiteRec uses degenerate texel-center rect inside the font atlas");

        BeginTextureMode(scratch);
        ClearBackground(BLACK);
        CoreFontDrawRect(&utf8Font, (Rectangle){10, 10, 40, 16}, RED);
        CoreFontDrawNineSlice(&utf8Font, (Texture2D){0}, (Rectangle){0}, 1, 1, 1, 1,
                              (Rectangle){60, 10, 40, 16}, GREEN);
        CoreFontDrawText(&utf8Font, "A\xC3\xA9\xE4\xB8\xAD\xF0\x9F\x98\x80", (Vector2){10, 40}, 16.0f, 0.0f, WHITE);
        EndTextureMode();
        Image uShot = LoadImageFromTexture(scratch.texture);
        ImageFlipVertical(&uShot);
        bool g0 = Same(GetImageColor(uShot, 14, 48), WHITE);
        bool g1 = Same(GetImageColor(uShot, 22, 48), WHITE);
        bool g2 = Same(GetImageColor(uShot, 30, 48), WHITE);
        bool g3 = Same(GetImageColor(uShot, 38, 48), WHITE);
        Check(Same(GetImageColor(uShot, 20, 18), RED) &&
                  Same(GetImageColor(uShot, 70, 18), GREEN) &&
                  g0 && g1 && g2 && g3,
              "single-atlas batching draws rect, textureless nine-slice, and 1/2/3/4-byte UTF-8 glyphs together");
        UnloadImage(uShot);
        CoreFontFree(&utf8Font);
    }
}

// ---- the skinned vertex shader links with both its own and a minimal fragment shader -------------
static void SkinnedShaderLinkChecks(void)
{
    ShaderFile pair[1] = {{"core/shaders/skinning.vs", "core/shaders/textured.fs"}};
    Shader skinnedTex = {0};
    Check(CoreLoadShaders(pair, 1, &skinnedTex), "skinning.vs links with textured.fs");
    CoreUnloadShaders(&skinnedTex, 1);

    ShaderFile litPair[1] = {{"core/shaders/lit.vs", "core/shaders/textured.fs"}};
    Shader litTex = {0};
    Check(CoreLoadShaders(litPair, 1, &litTex), "lit.vs links with textured.fs");
    CoreUnloadShaders(&litTex, 1);

    /* A minimal GLSL 120 fragment shader that reads the world-position varying the vertex stage
       writes; the pair must link, not just compile. */
    char fsPathBuf[256];
    snprintf(fsPathBuf, sizeof fsPathBuf, "%s", Scratch("regression_fragposition.fs"));
    FILE *f = fopen(fsPathBuf, "w");
    Check(f != NULL, "the fragPosition fragment fixture opens");
    if (f)
    {
        fputs("#version 120\nvarying vec3 fragPosition;\n"
              "void main(){ gl_FragColor = vec4(fragPosition, 1.0); }\n", f);
        fclose(f);
    }
    ShaderFile minimal[1] = {{"core/shaders/skinning.vs", fsPathBuf}};
    Shader frag = {0};
    Check(CoreLoadShaders(minimal, 1, &frag), "skinning.vs links with a minimal fragPosition fragment shader");
    CoreUnloadShaders(&frag, 1);
    remove(fsPathBuf);
}

// ---- ray queries are safe on an empty mesh and exact on a known triangle -------------------------
static void Collision3DRayEdgeChecks(void)
{
    Mesh empty = {0}; /* vertexCount 0, vertices NULL: nothing to scan, nothing to hit */
    Model emptyModel = LoadModelFromMesh(empty);
    CoreCollision3D world = {0};
    Check(CoreCollision3DAdd(&world, &emptyModel, 1, 7), "an empty-mesh model registers");
    Ray ray = {{0, 0, 5}, {0, 0, -1}};
    Check(!CoreCollision3DRay(&world, ray, 100.0f, 1).hit,
          "a ray against an empty mesh hits nothing without reading its vertices");
    UnloadModel(emptyModel);

    /* One triangle in the z=0 plane: (-1,-1), (1,-1), (0,1). A ray down -Z through (0,0) hits it
       at distance 5 with a +Z normal; a ray through (3,3) misses. */
    Mesh tri = {0};
    tri.vertexCount = 3;
    tri.triangleCount = 1;
    tri.vertices = malloc(9 * sizeof(float));
    tri.normals = malloc(9 * sizeof(float));
    tri.indices = malloc(3 * sizeof(unsigned short));
    const float verts[9] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
    const float norms[9] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    memcpy(tri.vertices, verts, sizeof verts);
    memcpy(tri.normals, norms, sizeof norms);
    tri.indices[0] = 0; tri.indices[1] = 1; tri.indices[2] = 2;
    Model triModel = LoadModelFromMesh(tri);
    CoreCollision3D one = {0};
    CoreCollision3DAdd(&one, &triModel, 1, 9);
    CoreRayHit hit = CoreCollision3DRay(&one, ray, 100.0f, 1);
    Check(hit.hit && fabsf(hit.distance - 5.0f) < 1e-4f && Vector3Distance(hit.point, (Vector3){0, 0, 0}) < 1e-4f,
          "a ray through the triangle hits at the exact distance and point");
    Check(Vector3Distance(hit.normal, (Vector3){0, 0, 1}) < 1e-4f, "the triangle hit normal faces back against the ray");
    Ray miss = {{3, 3, 5}, {0, 0, -1}};
    Check(!CoreCollision3DRay(&one, miss, 100.0f, 1).hit, "a ray outside the triangle misses");
    UnloadModel(triModel);
}

int main(int argc, char **argv)
{
    SetTraceLogLevel(LOG_WARNING);
    if (argc > 1 && !strcmp(argv[1], "--runner"))
        return RunnerChecks();
    SetConfigFlags(FLAG_WINDOW_HIDDEN);
    InitWindow(320, 240, "regression");
    scratch = LoadRenderTexture(320, 240);
    FrameTextureChecks();
    ShaderIncludeChecks();
    SkinnedShaderLinkChecks();
    InputChecks();
    FileChecks();
    TextureChecks();
    ConventionChecks();
    PlaybackChecks();
    SpriteSheetChecks();
    SpriteTrimChecks();
    SpritePresentationChecks();
    NetworkChecks();
    NetClockChecks();
    Collision3DChecks();
    Collision3DRayEdgeChecks();
    ParticlesChecks();
    WaypointsChecks();
    AudioChecks();
    RigFileChecks();
    CompiledAssetChecks();
    Phase5ArchitectureChecks();
    DrawTrenchWorldChecks();
    CoreFontChecks();
    UnloadRenderTexture(scratch);
    CloseWindow();
    printf("REGRESSION TEST failures=%d checks=%d\n", failures, checks);
    return failures ? 1 : 0;
}
