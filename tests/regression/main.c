/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

// One check per bug that has been fixed here, so none of them can come back unnoticed. Each one
// asserts on a value read back: a pixel, a rectangle, a return code. Run with no arguments for the
// checks that share one window, and with --runner for the ones that need the engine's own loop.
#define _DEFAULT_SOURCE
#include "core/capabilities.h"
#include "core/collision3d.h"
#include "core/engine.h"
#include "core/fps_camera.h"
#include "core/frame_uniforms.h"
#include "core/iso_grid.h"
#include "core/iso_map.h"
#include "core/mesh_builder.h"
#include "core/render_queue.h"
#include "core/render_target.h"
#include "core/mealy_tick.h"
#include "core/world_draw.h"
#include "core/sprite_bake.h"
#include "core/network.h"
#include "core/net_clock.h"
#include "core/audio.h"
#include "core/particles.h"
#include "core/sprite_sheet.h"
#include "core/texture.h"
#include "core/playback.h"
#include "core/pixel_draw.h"
#include "core/model_import.h"
#include "core/skeleton.h"
#include "core/animation.h"
#include "core/rig_file.h"
#include "core/file.h"
#include "core/font.h"
#include "core/shader.h"
#include "core/waypoints.h"
#include "gameplay/iso_move.h"
#include "core/transform.h"
#include "rlgl.h"
#include <GL/gl.h>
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
    FpsCamera camera;
    FpsCameraInit(&camera, (Vector3){0}, 0, 0, 60);
    Camera c = FpsCameraInterpolated(&camera, 1);
    Vector3 fps = Vector3Normalize(Vector3Subtract(c.target, c.position));
    Transform t = TransformIdentity();
    Check(Vector3Distance(fps, TransformForward(t)) < 1e-5f,
          "a zero yaw camera and an identity transform face the same way");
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

// Fallout's own published conversions, kept here verbatim as the reference the grid is checked
// against: if core/iso_grid.c ever stops agreeing with these, it has stopped being that grid.
static void FalloutHexToScreen(int x, int y, int *sx, int *sy)
{
    *sx = 4816 - ((((x + 1) >> 1) << 5) + ((x >> 1) << 4) - (y << 4));
    *sy = ((12 * (x >> 1)) + (y * 12)) + 11;
}
static void FalloutTileToScreen(int x, int y, int *sx, int *sy)
{
    x = 99 - x;
    *sx = 4752 + (32 * y) - (48 * x);
    *sy = (24 * y) + (12 * x);
}
static bool GapInWall(void *user, IsoHex hex)
{
    (void)user;
    return hex.x == 5 && hex.y != 9; // a wall down one column with a single way through
}
static void IsoGridChecks(void)
{
    bool hexMatches = true, tileMatches = true, pairsUp = true, hexRoundTrips = true,
         tileRoundTrips = true;
    for (int x = 0; x < 40 && hexMatches; x++)
        for (int y = 0; y < 40; y++)
        {
            int sx, sy;
            FalloutHexToScreen(x, y, &sx, &sy);
            Vector2 ours = IsoHexToScreen((IsoHex){x, y});
            if ((int)ours.x + 4816 != sx || (int)ours.y + 11 != sy)
            {
                hexMatches = false;
                break;
            }
        }
    for (int x = 0; x < 40 && tileMatches; x++)
        for (int y = 0; y < 40; y++)
        {
            int sx, sy;
            FalloutTileToScreen(99 - x, y, &sx, &sy);
            Vector2 ours = IsoTileToScreen((IsoTile){x, y});
            if ((int)ours.x + 4752 != sx || (int)ours.y != sy)
            {
                tileMatches = false;
                break;
            }
        }
    Check(hexMatches, "hex projection agrees with Fallout's own hex conversion");
    Check(tileMatches, "tile projection agrees with Fallout's own tile conversion");
    // One tile is a 2x2 block of hexes, which is the whole reason the two grids can share ground.
    for (int x = 0; x < 40 && pairsUp; x++)
        for (int y = 0; y < 40; y++)
        {
            Vector2 tile = IsoTileToScreen((IsoTile){x, y});
            Vector2 hex = IsoHexToScreen(IsoTileHex((IsoTile){x, y}));
            IsoTile back = IsoHexTile(IsoTileHex((IsoTile){x, y}));
            if (tile.x != hex.x || tile.y != hex.y || back.x != x || back.y != y)
            {
                pairsUp = false;
                break;
            }
        }
    Check(pairsUp, "each tile is the 2x2 hex block at the same place on screen");
    for (int x = 0; x < 40 && hexRoundTrips; x++)
        for (int y = 0; y < 40; y++)
        {
            IsoHex hex = {x, y};
            IsoHex back = IsoScreenToHex(IsoHexToScreen(hex));
            if (back.x != x || back.y != y)
            {
                hexRoundTrips = false;
                break;
            }
        }
    for (int x = 0; x < 40 && tileRoundTrips; x++)
        for (int y = 0; y < 40; y++)
        {
            // A hair inside the cell: its own corner belongs to a neighbour just as legitimately.
            Vector2 screen = IsoTileToScreen((IsoTile){x, y});
            screen.x += 1;
            screen.y += 1;
            IsoTile back = IsoScreenToTile(screen);
            if (back.x != x || back.y != y)
            {
                tileRoundTrips = false;
                break;
            }
        }
    Check(hexRoundTrips, "a hex centre picks its own hex back out of the screen");
    Check(tileRoundTrips, "a point inside a tile picks its own tile back out of the screen");
    // Neighbours must be mutual, distinct, and one step away in both directions.
    bool reciprocal = true, distinct = true, adjacent = true;
    for (int x = 0; x < 20; x++)
        for (int y = 0; y < 20; y++)
        {
            IsoHex hex = {x, y};
            for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
            {
                IsoHex step = IsoHexNeighbour(hex, (IsoDir)dir);
                IsoHex home = IsoHexNeighbour(step, (IsoDir)((dir + 3) % ISO_DIR_COUNT));
                reciprocal &= home.x == hex.x && home.y == hex.y;
                adjacent &= IsoHexDistance(hex, step) == 1;
                for (int other = 0; other < dir; other++)
                {
                    IsoHex was = IsoHexNeighbour(hex, (IsoDir)other);
                    distinct &= was.x != step.x || was.y != step.y;
                }
            }
        }
    Check(reciprocal, "stepping to a neighbour and back again returns to the same hex");
    Check(distinct, "the six neighbours of a hex are six different hexes");
    Check(adjacent, "every neighbour is exactly one step away");
    // The real proof that the distance is a hex distance: a breadth-first search agrees with it.
    enum
    {
        SPAN = 20
    };
    int bfs[SPAN][SPAN];
    for (int x = 0; x < SPAN; x++)
        for (int y = 0; y < SPAN; y++)
            bfs[x][y] = -1;
    IsoHex queue[SPAN * SPAN];
    int head = 0, tail = 0;
    IsoHex origin = {10, 10};
    bfs[origin.x][origin.y] = 0;
    queue[tail++] = origin;
    while (head < tail)
    {
        IsoHex hex = queue[head++];
        for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
        {
            IsoHex step = IsoHexNeighbour(hex, (IsoDir)dir);
            if (step.x < 0 || step.y < 0 || step.x >= SPAN || step.y >= SPAN)
                continue;
            if (bfs[step.x][step.y] >= 0)
                continue;
            bfs[step.x][step.y] = bfs[hex.x][hex.y] + 1;
            queue[tail++] = step;
        }
    }
    bool distanceAgrees = true;
    for (int x = 0; x < SPAN; x++)
        for (int y = 0; y < SPAN; y++)
        {
            int measured = IsoHexDistance(origin, (IsoHex){x, y});
            if (measured <= 5 && bfs[x][y] != measured)
                distanceAgrees = false;
        }
    Check(distanceAgrees, "hex distance agrees with a breadth-first walk of the same grid");
    // Facing: stepping in a direction should read back as that direction.
    bool facingReads = true;
    for (int x = 0; x < 20; x++)
        for (int y = 0; y < 20; y++)
            for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
            {
                IsoHex hex = {x, y};
                IsoHex step = IsoHexNeighbour(hex, (IsoDir)dir);
                facingReads &= IsoHexDirection(hex, step) == (IsoDir)dir;
            }
    Check(facingReads, "a step in one of the six directions reads back as that direction");
    // Cell outlines. A cell that tiles the plane has exactly the area of the lattice it belongs to,
    // so an outline that overlaps its neighbours or leaves a gap between them fails this.
    Vector2 tileCell[4];
    IsoTileCorners((IsoTile){3, 5}, tileCell);
    float tileArea = 0;
    for (int i = 0; i < 4; i++)
    {
        Vector2 a = tileCell[i], b = tileCell[(i + 1) % 4];
        tileArea += a.x * b.y - b.x * a.y;
    }
    tileArea = fabsf(tileArea) / 2;
    Check(tileArea == 1536.0f, "a tile's outline covers exactly one tile of ground");
    Vector2 hexCell[6];
    IsoHexCellCorners((IsoHex){7, 9}, hexCell);
    float hexArea = 0;
    for (int i = 0; i < 6; i++)
    {
        Vector2 a = hexCell[i], b = hexCell[(i + 1) % 6];
        hexArea += a.x * b.y - b.x * a.y;
    }
    hexArea = fabsf(hexArea) / 2;
    Check(hexArea == 384.0f, "a hex's outline covers exactly one hex of ground");
    // And the outline agrees with which hex a point actually belongs to: just inside every corner
    // is still this hex's ground.
    IsoHex owner = {7, 9};
    Vector2 centre = IsoHexToScreen(owner);
    bool cornersBelong = true;
    for (int i = 0; i < 6; i++)
    {
        Vector2 inside = {centre.x + (hexCell[i].x - centre.x) * 0.9f,
                          centre.y + (hexCell[i].y - centre.y) * 0.9f};
        IsoHex at = IsoScreenToHex(inside);
        cornersBelong &= at.x == owner.x && at.y == owner.y;
    }
    Check(cornersBelong, "ground just inside a hex's outline belongs to that hex");
    // Painting order. Storage order is not draw order, and getting it wrong is a character standing
    // in front of the wall that should hide it.
    IsoDrawItem items[64];
    int count = 0;
    for (int x = 0; x < 8; x++)
        for (int y = 0; y < 8; y++)
            items[count++] = (IsoDrawItem){.hex = {x, y}};
    // Shuffle deterministically, so the sort is doing the work and not the order they went in.
    for (int i = count - 1; i > 0; i--)
    {
        int j = (i * 7919 + 13) % (i + 1);
        IsoDrawItem swap = items[i];
        items[i] = items[j];
        items[j] = swap;
    }
    IsoDepthSort(items, count);
    bool farToNear = true;
    for (int i = 1; i < count; i++)
        farToNear &= IsoHexToScreen(items[i - 1].hex).y <= IsoHexToScreen(items[i].hex).y;
    Check(farToNear, "painting order runs from furthest to nearest");
    // A hex one step toward the viewer must be painted after the one it stands in front of, in
    // whichever order the two were handed over.
    bool coversBoth = true;
    for (int dir = 0; dir < ISO_DIR_COUNT; dir++)
    {
        IsoHex behind = {4, 4}, front = IsoHexNeighbour(behind, (IsoDir)dir);
        if (IsoHexToScreen(front).y <= IsoHexToScreen(behind).y)
            continue; // a level step: neither is in front, nothing to prove
        IsoDrawItem pair[2] = {{.hex = front}, {.hex = behind}};
        IsoDepthSort(pair, 2);
        coversBoth &= pair[0].hex.x == behind.x && pair[0].hex.y == behind.y;
        IsoDrawItem swapped[2] = {{.hex = behind}, {.hex = front}};
        IsoDepthSort(swapped, 2);
        coversBoth &= swapped[0].hex.x == behind.x && swapped[0].hex.y == behind.y;
    }
    Check(coversBoth, "a nearer hex is painted over the hex it stands in front of, given either way round");
    // Two hexes at the same depth are ordered the same way every time they are sorted.
    IsoHex level = IsoHexNeighbour((IsoHex){4, 4}, ISO_E);
    Check(IsoHexToScreen(level).y == IsoHexToScreen((IsoHex){4, 4}).y,
          "a level step really is level, so the tie is a real tie");
    IsoDrawItem tie[2] = {{.hex = level}, {.hex = {4, 4}}}, retie[2] = {{.hex = {4, 4}}, {.hex = level}};
    IsoDepthSort(tie, 2);
    IsoDepthSort(retie, 2);
    Check(tie[0].hex.x == retie[0].hex.x && tie[0].hex.y == retie[0].hex.y,
          "items at the same depth are ordered the same way whichever order they arrive in");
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
    if (which < 4)
        DrawTexturePro(sheet->atlas, cell, at, (Vector2){0}, 0, WHITE);
    else /* scaled 3x and turned 30 degrees about the ground anchor, as SpriteSheetDraw places it */
        DrawTexturePro(sheet->atlas, cell, (Rectangle){100, 100, 8 * 3, 8 * 3}, (Vector2){4 * 3, 8 * 3}, 30, WHITE);
}
static void TrimSprite(const SpriteSheet *sheet, int which)
{
    SpritePresentation p = SpritePresentationDefault();
    p.ground = (Vector2){100, 100};
    if (which >= 4) { p.scale = 3; p.rotation = 30; }
    SpriteSheetDraw(sheet, which % 2, p);
}
static void TrimPiece(const SpriteSheet *sheet, int which)
{
    IsoMapPiece piece = {.ground = {100, 100}, .sheet = sheet, .frame = which % 2, .sliceFrom = -1e6f, .sliceTo = 1e6f};
    IsoMapPieceDraw(&piece, WHITE);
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
        for (int which = 0; which < 6; which++) /* frames 0 and 1: sprite, map piece, sprite turned */
        {
            Camera2D camera = {.offset = {3, 5}, .zoom = zooms[z]};
            Image expected = TrimShot(camera, false, TrimWholeCell, &sheet, which);
            Image actual = TrimShot(camera, false, which / 2 == 1 ? TrimPiece : TrimSprite, &sheet, which);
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
    Check(same, "a trimmed sprite or map piece draws the same pixels as its whole cell");

    // The quad itself covers only the opaque part: under a blend that writes every fragment, the
    // cell's transparent margin and an empty frame leave the backdrop alone. Cell corner (96, 92).
    Camera2D flat = {.zoom = 1};
    for (int piece = 0; piece < 2; piece++)
    {
        void (*draw)(const SpriteSheet *, int) = piece ? TrimPiece : TrimSprite;
        Image shot = TrimShot(flat, true, draw, &sheet, 0);
        ImageFlipVertical(&shot);
        bool margin = Same(GetImageColor(shot, 96, 92), RED) && Same(GetImageColor(shot, 103, 99), RED) &&
                      !Same(GetImageColor(shot, 98, 95), RED);
        UnloadImage(shot);
        shot = TrimShot(flat, true, draw, &sheet, 1);
        ImageFlipVertical(&shot);
        bool empty = true;
        for (int y = 92; y < 100; y++)
            for (int x = 96; x < 104; x++)
                empty &= Same(GetImageColor(shot, x, y), RED);
        UnloadImage(shot);
        Check(margin, piece ? "a map piece's quad stops at its frame's opaque rectangle"
                            : "a sprite's quad stops at its frame's opaque rectangle");
        Check(empty, piece ? "a map piece with an empty frame draws nothing" : "an empty sprite frame draws nothing");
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
static void IsoMoveChecks(void)
{
    IsoPathfinder finder;
    Check(IsoPathfinderInit(&finder, 20, 20), "pathfinder sizes itself to the grid");
    IsoPath path;
    Check(IsoPathInit(&path, 512), "path allocates");
    // Open ground: the route is as long as the distance, and every step is a real neighbour.
    IsoHex from = {2, 2}, to = {14, 11};
    Check(IsoPathfinderSolve(&finder, &path, from, to, NULL, NULL), "a route across open ground exists");
    Check(path.count == IsoHexDistance(from, to) + 1,
          "an open-ground route is exactly as long as the hex distance");
    bool contiguous = path.count > 1;
    for (int i = 1; i < path.count; i++)
        contiguous &= IsoHexDistance(path.hexes[i - 1], path.hexes[i]) == 1;
    Check(contiguous, "every step of a route enters an adjacent hex");
    Check(path.hexes[0].x == from.x && path.hexes[0].y == from.y &&
              path.hexes[path.count - 1].x == to.x && path.hexes[path.count - 1].y == to.y,
          "a route starts where asked and ends where asked");
    // A wall with one gap: the route must exist, and must be longer than the open-ground one.
    IsoHex left = {2, 2}, right = {9, 2};
    int direct = IsoHexDistance(left, right);
    Check(IsoPathfinderSolve(&finder, &path, left, right, GapInWall, NULL), "a route finds the gap in a wall");
    Check(path.count - 1 > direct, "going round a wall costs more than going straight");
    bool avoidsWall = true;
    for (int i = 0; i < path.count; i++)
        avoidsWall &= !GapInWall(NULL, path.hexes[i]);
    Check(avoidsWall, "a route never enters a blocked hex");
    Check(!IsoPathfinderSolve(&finder, &path, left, (IsoHex){5, 3}, GapInWall, NULL),
          "there is no route onto a blocked hex");
    Check(!IsoPathfinderSolve(&finder, &path, left, (IsoHex){99, 99}, NULL, NULL),
          "there is no route off the edge of the grid");
    IsoPathFree(&path);
    // A walk runs its whole route unless the caller cuts it; what rations movement is the game's.
    IsoMover mover;
    Check(IsoMoverInit(&mover, (IsoHex){2, 2}, 512), "a mover starts on its hex");
    IsoHex goal = {14, 11};
    Check(IsoMoverGoTo(&mover, &finder, goal, NULL, NULL), "a walk sets off");
    Check(IsoMoverRemainingSteps(&mover) == IsoHexDistance((IsoHex){2, 2}, goal),
          "a fresh walk has one step per hex of the route");
    mover.hexesPerSecond = 1000;
    IsoMoverUpdate(&mover, 1.0f);
    Check(mover.hex.x == goal.x && mover.hex.y == goal.y, "an uncut walk arrives");
    Check(!IsoMoverMoving(&mover), "a walk that arrives has stopped");
    // Cut short: the walk stops exactly where the caller allowed, and no further.
    mover.hex = (IsoHex){2, 2};
    Check(IsoMoverGoTo(&mover, &finder, goal, NULL, NULL), "a walk to be cut sets off");
    IsoMoverTruncate(&mover, 3);
    Check(IsoMoverRemainingSteps(&mover) == 3, "a cut walk keeps only the steps it was allowed");
    IsoMoverUpdate(&mover, 1.0f);
    Check(IsoHexDistance((IsoHex){2, 2}, mover.hex) == 3, "a cut walk stops where it was cut");
    Check(!IsoMoverMoving(&mover), "a cut walk ends rather than carrying on");
    // Cutting to more than the route has leaves the route alone.
    mover.hex = (IsoHex){2, 2};
    IsoMoverGoTo(&mover, &finder, goal, NULL, NULL);
    int full = IsoMoverRemainingSteps(&mover);
    IsoMoverTruncate(&mover, full + 50);
    Check(IsoMoverRemainingSteps(&mover) == full, "cutting past the end of a route changes nothing");
    // A new destination mid-step: the walk carries on from the hex being entered, without a jump,
    // even when the new route lies back past the hex it left.
    IsoMoverStop(&mover);
    mover.hex = (IsoHex){7, 6};
    mover.hexesPerSecond = 1;
    IsoMoverGoTo(&mover, &finder, goal, NULL, NULL);
    IsoMoverUpdate(&mover, 0.5f);
    IsoHex leaving = mover.hex, entering = mover.path.hexes[mover.step];
    IsoDir back = (IsoDir)((IsoHexDirection(leaving, entering) + 3) % ISO_DIR_COUNT);
    IsoHex behind = IsoHexNeighbour(IsoHexNeighbour(leaving, back), back);
    Vector2 before = IsoMoverScreen(&mover);
    bool routed = IsoMoverGoTo(&mover, &finder, behind, NULL, NULL);
    Vector2 after = IsoMoverScreen(&mover);
    Check(routed && fabsf(after.x - before.x) <= 1 && fabsf(after.y - before.y) <= 1,
          "a walk sent elsewhere mid-step stays where it is drawn");
    IsoHex first = mover.hex;
    for (int i = 0; i < 1000 && IsoHexDistance(first, leaving) == 0 && IsoMoverMoving(&mover); i++)
    {
        IsoMoverUpdate(&mover, 0.01f);
        first = mover.hex;
    }
    Check(IsoHexDistance(first, entering) == 0, "a walk sent elsewhere mid-step first enters the hex it was entering");
    mover.hexesPerSecond = 1000;
    IsoMoverUpdate(&mover, 1.0f);
    Check(IsoHexDistance(mover.hex, behind) == 0 && !IsoMoverMoving(&mover), "and then walks to the new destination");
    IsoMoverFree(&mover);
    IsoPathfinderFree(&finder);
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

// ---- the first-person controller, against the hand-written one Trenchfoot carried ----------
/* A line-for-line transcription of the movement Trenchfoot wrote inline in its main loop
   (main_trench.c, look + sway + walk + slide + eye follow + gait + bob), with the game's own
   modifiers -- wading, wounds, the limp, the ladder, the mortar shake -- left out, because those
   stay the game's. The engine controller must reproduce it step for step. */
typedef struct FpsReference
{
    float yaw, pitch, prevYaw, prevPitch, lagYaw, lagPitch, camY, phase, blend;
    Vector3 body, vel;
    double time;
} FpsReference;

static bool FpsTestCanWalk(float x, float z) { (void)z; return x < 5.0f; } // a wall at x = 5
static float FpsTestGround(void *context, float x, float z)
{
    (void)context;
    return 0.2f * sinf(x) + 0.1f * z;
}
static Vector3 FpsTestSlide(void *context, Vector3 p, Vector3 desired)
{
    (void)context;
    if (FpsTestCanWalk(desired.x, desired.z))
        return desired;
    if (FpsTestCanWalk(desired.x, p.z))
        return (Vector3){desired.x, desired.y, p.z};
    if (FpsTestCanWalk(p.x, desired.z))
        return (Vector3){p.x, desired.y, desired.z};
    return p;
}

static int FpsReferenceStep(FpsReference *r, const FpsCameraConfig *g, Vector2 md, float ix, float iz,
                            float speed, bool crouch, float dt, Camera *cam)
{
    r->yaw -= md.x * g->sensitivity;
    r->pitch -= md.y * g->sensitivity;
    r->pitch = Clamp(r->pitch, -g->pitchLimit, g->pitchLimit);
    const ViewmodelMotion *vm = &g->viewmodel;
    float yawDelta = r->yaw - r->prevYaw;
    if (yawDelta > PI) yawDelta -= 2.0f * PI;
    if (yawDelta < -PI) yawDelta += 2.0f * PI;
    float swayResponse = fmaxf(vm->swayResponse, 0.01f), swayMax = fmaxf(vm->swayMax, 0.0001f);
    float invFrame = 1.0f / fmaxf(dt, 0.001f);
    float yawTarget = -yawDelta * invFrame / swayResponse;
    float pitchTarget = -(r->pitch - r->prevPitch) * invFrame / swayResponse;
    yawTarget = swayMax * tanhf(yawTarget / swayMax);
    pitchTarget = swayMax * tanhf(pitchTarget / swayMax);
    float swayFollow = 1.0f - expf(-swayResponse * dt);
    r->lagYaw += (yawTarget - r->lagYaw) * swayFollow;
    r->lagPitch += (pitchTarget - r->lagPitch) * swayFollow;
    r->prevYaw = r->yaw;
    r->prevPitch = r->pitch;
    Vector3 fwd = {cosf(r->pitch) * sinf(r->yaw), sinf(r->pitch), cosf(r->pitch) * cosf(r->yaw)};
    Vector3 flat = Vector3Normalize((Vector3){fwd.x, 0, fwd.z});
    Vector3 right = {-flat.z, 0, flat.x};
    Vector3 old = r->body;
    float il = sqrtf(ix * ix + iz * iz);
    if (il > 1.0f) { ix /= il; iz /= il; }
    Vector3 wish = Vector3Scale(Vector3Add(Vector3Scale(right, ix), Vector3Scale(flat, iz)), speed);
    float va = 1.0f - expf(-((il > 0) ? g->acceleration : g->deceleration) * dt);
    r->vel.x += (wish.x - r->vel.x) * va;
    r->vel.z += (wish.z - r->vel.z) * va;
    Vector3 p = r->body, mv = Vector3Scale(r->vel, dt);
    p = FpsTestSlide(NULL, p, (Vector3){p.x + mv.x, p.y, p.z + mv.z});
    if (fabsf(p.x - old.x) < fabsf(mv.x) * 0.5f) r->vel.x = 0;
    if (fabsf(p.z - old.z) < fabsf(mv.z) * 0.5f) r->vel.z = 0;
    float target = FpsTestGround(NULL, p.x, p.z) + (crouch ? g->crouchEye : g->eyeHeight);
    r->camY += (target - r->camY) * (1.0f - expf(-g->eyeFollow * dt));
    p.y = r->camY;
    r->body = p;
    float travelled = sqrtf((p.x - old.x) * (p.x - old.x) + (p.z - old.z) * (p.z - old.z));
    float actualSpeed = travelled / fmaxf(dt, 0.0001f);
    float runMix = Clamp((actualSpeed - g->walkSpeed) / fmaxf(g->runSpeed - g->walkSpeed, 0.01f), 0, 1);
    r->blend += (Clamp(actualSpeed / g->walkSpeed, 0, 1) - r->blend) * (1.0f - expf(-g->bobResponse * dt));
    float stepLen = g->stepWalk + (g->stepRun - g->stepWalk) * runMix;
    float next = r->phase + travelled * PI / stepLen;
    int footfall = (int)(next / PI) > (int)(r->phase / PI);
    r->phase = fmodf(next, 2.0f * PI);
    r->time += dt;
    float amp = r->blend * (1.0f + (g->bobRunScale - 1.0f) * runMix);
    float doubleWave = sinf(2.0f * r->phase);
    float bobY = g->bobVertical * amp * (-0.5f * cosf(2.0f * r->phase) + 0.1f * sinf(4.0f * r->phase));
    float roll = g->bobRoll * amp * cosf(r->phase), nod = g->bobPitch * amp * doubleWave;
    float breath = sinf((float)r->time * 2.0f * PI * g->breathRate) * g->breathAmount * (1.0f - r->blend);
    Vector3 viewPos = Vector3Add(p, Vector3Add(Vector3Scale(right, g->bobSide * amp * cosf(r->phase)),
                                               Vector3Scale(flat, g->bobForward * amp * doubleWave)));
    viewPos.y += bobY + breath;
    fwd = Vector3Normalize(Vector3RotateByAxisAngle(fwd, right, nod));
    Vector3 viewUp = Vector3Normalize(Vector3CrossProduct(right, fwd));
    *cam = (Camera){viewPos, Vector3Add(viewPos, fwd), Vector3Normalize(Vector3RotateByAxisAngle(viewUp, fwd, roll)),
                    g->fov, CAMERA_PERSPECTIVE};
    return footfall;
}

static float FpsTestGap(Vector3 a, Vector3 b) { return Vector3Distance(a, b); }

static void FpsControllerChecks(void)
{
    FpsCameraConfig config = FpsCameraDefaults();
    FpsCamera engine;
    Vector3 start = {0, FpsTestGround(NULL, 0, 0) + config.eyeHeight, 0};
    FpsCameraInit(&engine, start, 0.3f, 0.0f, config.fov);
    FpsReference ref = {.yaw = 0.3f, .prevYaw = 0.3f, .body = start, .camY = start.y};
    FpsWorld world = {NULL, FpsTestSlide, FpsTestGround};
    float worst = 0, worstLag = 0, worstPhase = 0;
    int engineSteps = 0, referenceSteps = 0;
    for (int i = 0; i < 600; i++)
    {
        float dt = (i % 7 == 0) ? 1.0f / 30.0f : 1.0f / 60.0f;      // an uneven frame rate
        Vector2 look = {(i % 90 < 30) ? 6.0f : ((i % 90 < 45) ? -14.0f : 0.0f), (i % 50 < 10) ? 3.0f : -1.0f};
        float ix = (i % 200 < 100) ? 1.0f : 0.0f, iz = (i % 240 < 200) ? 1.0f : 0.0f;
        bool crouch = i % 300 > 260;
        float speed = (i % 150 < 75 ? config.runSpeed : config.walkSpeed) * (i % 100 < 20 ? 0.45f : 1.0f);
        FpsInput input = {.move = {ix, 0, iz}, .lookDelta = look, .crouch = crouch, .useSpeed = true, .speed = speed};
        engineSteps += FpsCameraUpdate(&engine, &config, input, world, dt);
        Camera reference;
        referenceSteps += FpsReferenceStep(&ref, &config, look, ix, iz, speed, crouch, dt, &reference);
        worst = fmaxf(worst, FpsTestGap(engine.current.position, reference.position));
        worst = fmaxf(worst, FpsTestGap(Vector3Subtract(engine.current.target, engine.current.position),
                                        Vector3Subtract(reference.target, reference.position)));
        worst = fmaxf(worst, FpsTestGap(engine.current.up, reference.up));
        worstLag = fmaxf(worstLag, fmaxf(fabsf(engine.lagYaw - ref.lagYaw), fabsf(engine.lagPitch - ref.lagPitch)));
        worstPhase = fmaxf(worstPhase, fabsf(engine.phase - ref.phase));
    }
    // Float rounding only: measured at 8.6e-6 m and 1.4e-5 rad over these 600 steps.
    Check(worst < 1e-4f && worstLag < 1e-6f && worstPhase < 1e-4f && engineSteps == referenceSteps &&
              engineSteps > 10,
          "the engine's FPS controller reproduces the hand-written game controller step for step");
    Check(engine.position.x < 5.0f, "the controller slides along what the world says blocks it");
    FpsInput rooted = {.move = {0, 0, 1}, .useSpeed = true, .speed = 0};
    Vector3 before = engine.position;
    for (int i = 0; i < 30; i++)
        FpsCameraUpdate(&engine, &config, rooted, world, 1.0f / 60.0f);
    Check(fabsf(engine.position.x - before.x) < 0.2f && fabsf(engine.position.z - before.z) < 0.2f &&
              engine.bobAmp >= 0.0f,
          "a speed the game sets holds even at zero, rather than falling back to walking");
    Vector3 standing = engine.position, facing = Vector3Subtract(engine.current.target, engine.current.position);
    float lagBefore = engine.lagYaw;
    FpsCameraLook(&engine, &config, (Vector2){200, 0});
    Vector3 turned = Vector3Subtract(engine.current.target, engine.current.position);
    Check(Vector3Distance(engine.position, standing) < 1e-6f && Vector3DotProduct(facing, turned) < 0.95f &&
              engine.lagYaw == lagBefore,
          "the view turns while time stands still, and nothing else moves");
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

static void PixelDrawChecks(void)
{
    Vector2 hex[6]; IsoHexCellCorners((IsoHex){0,0},hex);
    for(int i=0;i<6;i++) { hex[i].x+=40; hex[i].y+=30; }
    BeginTextureMode(scratch); ClearBackground(BLACK);
    Check(CoreDrawPixelPath(hex,6,true,WHITE),"pixel hex path accepts native world coordinates");
    EndTextureMode();
    Image native=LoadImageFromTexture(scratch.texture); ImageFlipVertical(&native);
    BeginTextureMode(scratch); ClearBackground(BLACK);
    BeginMode2D((Camera2D){.zoom=2});
    CoreDrawPixelPath(hex,6,true,WHITE);
    EndMode2D(); EndTextureMode();
    Image zoomed=LoadImageFromTexture(scratch.texture); ImageFlipVertical(&zoomed);
    bool exact=true; int visible=0;
    for(int y=0;y<60;y++) for(int x=0;x<80;x++)
    {
        Color a=GetImageColor(native,x,y); visible+=a.r>0;
        for(int sy=0;sy<2;sy++) for(int sx=0;sx<2;sx++)
            if(!Same(a,GetImageColor(zoomed,x*2+sx,y*2+sy))) exact=false;
    }
    Check(exact && visible>60,"world hex at zoom two is an exact nearest 2x native raster, not screen-width GL lines");
    Texture2D raster=LoadTextureFromImage(native);
    SetTextureFilter(raster,TEXTURE_FILTER_POINT);
    const float scales[]={.5f,1,2};
    for(int z=0;z<3;z++)
    {
        Camera2D camera={.offset={3,5},.zoom=scales[z]};
        BeginTextureMode(scratch); ClearBackground(BLACK); BeginMode2D(camera);
        DrawTexture(raster,0,0,WHITE); EndMode2D(); EndTextureMode();
        Image expected=LoadImageFromTexture(scratch.texture);
        BeginTextureMode(scratch); ClearBackground(BLACK); BeginMode2D(camera);
        CoreDrawPixelPath(hex,6,true,WHITE); EndMode2D(); EndTextureMode();
        Image actual=LoadImageFromTexture(scratch.texture);
        bool matches=true;
        int ax0=10000,ay0=10000,ax1=-1,ay1=-1,ex0=10000,ey0=10000,ex1=-1,ey1=-1;
        for(int y=0;y<actual.height;y++) for(int x=0;x<actual.width;x++)
        {
            Color a=GetImageColor(actual,x,y),e=GetImageColor(expected,x,y);
            if(!Same(a,e)) matches=false;
            if(a.r) { if(x<ax0) ax0=x; if(x>ax1) ax1=x; if(y<ay0) ay0=y; if(y>ay1) ay1=y; }
            if(e.r) { if(x<ex0) ex0=x; if(x>ex1) ex1=x; if(y<ey0) ey0=y; if(y>ey1) ey1=y; }
        }
        if(scales[z]<1)
            Check(ax1>=0 && abs(ax0-ex0)<=1 && abs(ax1-ex1)<=1 && abs(ay0-ey0)<=1 && abs(ay1-ey1)<=1,
                  "half zoom preserves sprite-sized bounds; subpixel detail aliases within one screen pixel");
        else Check(matches,"world pixel path exactly matches nearest sprite raster at native and double zoom");
        UnloadImage(actual); UnloadImage(expected);
    }
    UnloadTexture(raster);
    UnloadImage(native); UnloadImage(zoomed);
    BeginTextureMode(scratch); ClearBackground(BLACK);
    CoreDrawPixelPath(hex,6,true,(Color){255,255,255,128});
    EndTextureMode();
    Check(Pixel(scratch,56,26).r<=129,"pixel path corners are not double-blended");
    Check(!CoreDrawPixelPath(NULL,6,true,WHITE) &&
          !CoreDrawPixelLine((Vector2){NAN,0},(Vector2){1,1},WHITE) &&
          !CoreDrawPixelLine((Vector2){0},(Vector2){100000,0},WHITE),
          "pixel primitive rejects missing, nonfinite and excessive geometry");
}
static void ModelTextureChecks(void)
{
    const char *models[] = {"external.fbx", "embedded.fbx", "embedded.glb"};
    char override[256];
    snprintf(override, sizeof override, "%s", Scratch("model-override.png"));
    Image green = GenImageColor(2, 2, GREEN);
    Check(ExportImage(green, override), "write manual model albedo fixture");
    UnloadImage(green);
    Check(!ModelImportSetAlbedo(NULL, override), "null model rejects albedo override");
    ImportedModel empty = {0};
    Check(!ModelImportSetAlbedo(&empty, override), "empty model rejects albedo override");
    for (size_t i = 0; i < sizeof models/sizeof *models; i++)
    {
        char path[256];
        snprintf(path, sizeof path, "tests/regression/fixtures/model-textures/%s", models[i]);
        ImportedModel model = {0};
        bool loaded = ModelImport(&model, path, NULL);
        Check(loaded, "FBX/GLB texture fixture imports");
        if (!loaded) continue;
        int material = model.model.meshMaterial[0];
        MaterialMap original = model.model.materials[material].maps[MATERIAL_MAP_DIFFUSE];
        Check(original.texture.id != rlGetTextureIdDefault() && original.texture.width == 2,
              "external FBX and embedded FBX/GLB automatically load base-colour images");
        Image image = LoadImageFromTexture(original.texture);
        Color colour = GetImageColor(image, 0, 0);
        Check(colour.r > colour.g*2 && colour.a == 255, "automatic image pixels reach the GPU");
        UnloadImage(image);
        Mesh *meshes = model.model.meshes;
        Check(ModelImportSetAlbedo(&model, override), "manual albedo loads without reimporting the model");
        Check(model.model.meshes == meshes && model.originalAlbedo != NULL,
              "manual override preserves geometry and original materials");
        bool all = true;
        for (int m = 0; m < model.model.materialCount; m++)
            all &= model.model.materials[m].maps[MATERIAL_MAP_DIFFUSE].texture.id == model.albedoOverride.id;
        Check(all, "override applies to every material");
        unsigned int retained = model.albedoOverride.id;
        Check(!ModelImportSetAlbedo(&model, "missing-model-texture.png") && model.albedoOverride.id == retained,
              "missing override preserves previous valid appearance");
        Check(ModelImportSetAlbedo(&model, override), "replacing an override is supported");
        Check(ModelImportSetAlbedo(&model, NULL), "automatic reset restores imported material maps");
        MaterialMap restored = model.model.materials[material].maps[MATERIAL_MAP_DIFFUSE];
        Check(restored.texture.id == original.texture.id && restored.color.r == original.color.r &&
                  !model.albedoOverride.id && !model.originalAlbedo,
              "reset restores original texture ownership and material tint");
        image = LoadImageFromTexture(restored.texture);
        Check(GetImageColor(image, 0, 0).r == colour.r, "original image survives multiple overrides");
        UnloadImage(image);
        Check(ModelImportSetAlbedo(&model, override), "active override can be freed with its model");
        ModelImportFree(&model);
        ModelImportFree(&model);
        Check(!model.model.meshes && !model.originalAlbedo && !model.albedoOverride.id,
              "model free releases override and original maps once and is repeatable");
    }
}

static void GroundChunkChecks(void)
{
    // Each chunk is its own texture and so its own draw batch: fewer, larger chunks where allowed.
    static IsoTileset none;
    IsoMap m = {0};
    IsoGround g = {0};
    if (!IsoMapInit(&m, 12, 30, "") || !IsoGroundBuild(&g, &m, &none))
    {
        Check(false, "a ground builds for the chunk check");
        IsoMapFree(&m);
        return;
    }
    int side = CoreMaxTextureSize() >= 1024 ? 512 : 256;
    Check(g.canvas.width > 512 && g.canvas.height > 512 && g.chunk == side && g.chunks[0].width == side && g.chunks[0].height == side &&
              g.columns == (g.canvas.width + side - 1) / side,
          "the ground is cut into 512-texel chunks where the device takes textures of 1024 or more");
    IsoGroundFree(&g);
    IsoMapFree(&m);
}
static void FogChecks(void)
{
    IsoMap m = {0};
    IsoFog fog = {0};
    if (!IsoMapInit(&m, 12, 12, "") || !IsoFogBuild(&fog, &m, 2))
    {
        Check(false, "a tiny map's fog builds");
        IsoMapFree(&m);
        return;
    }
    // Read the fog back from its GL_ALPHA8 chunks (raylib cannot), then sample it in world pixels.
    unsigned char *parts[16] = {0};
    int count = fog.columns * fog.rows;
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int i = 0; i < count && i < 16; i++)
    {
        parts[i] = calloc((size_t)fog.chunks[i].width * (size_t)fog.chunks[i].height, 1);
        glBindTexture(GL_TEXTURE_2D, fog.chunks[i].id);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_ALPHA, GL_UNSIGNED_BYTE, parts[i]);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
#define FOG_CHUNK(wx, wy) (((int)(wy) - (int)fog.area.y) / fog.chunk * fog.columns + ((int)(wx) - (int)fog.area.x) / fog.chunk)
#define FOG_ALPHA(wx, wy) parts[FOG_CHUNK(wx, wy)][(((int)(wy) - (int)fog.area.y) % fog.chunk) * fog.chunks[FOG_CHUNK(wx, wy)].width + \
                                                  ((int)(wx) - (int)fog.area.x) % fog.chunk]
    Rectangle bounds = IsoMapBounds(&m);
    Vector2 centre = {floorf(fog.clear.x + fog.clear.width / 2), floorf(fog.clear.y + fog.clear.height / 2)};
    Check(fog.chunks[0].width > 0 && fog.chunks[0].format == PIXELFORMAT_UNCOMPRESSED_GRAYSCALE,
          "the fog is kept as one byte a texel");
    Check(count <= 16 && fog.clear.width > 0 && FOG_ALPHA(centre.x, centre.y) == 0,
          "a map's fog is clear at its centre");
    Check(FOG_ALPHA(fog.area.x, fog.area.y) == 255 && FOG_ALPHA(bounds.x - 1, bounds.y + bounds.height / 2) == 255 &&
              FOG_ALPHA(fog.area.x + fog.area.width - 1, fog.area.y + fog.area.height - 1) == 255,
          "a map's fog is solid outside its bounds");
    bool clear = count <= 16;
    for (int y = (int)fog.clear.y; clear && y < (int)(fog.clear.y + fog.clear.height); y++)
        for (int x = (int)fog.clear.x; x < (int)(fog.clear.x + fog.clear.width); x++)
            clear &= FOG_ALPHA(x, y) == 0;
    Check(clear, "every pixel of the fog's computed clear middle is transparent");
    // Drawn at zoom 1 from a whole-pixel camera, the clear middle is skipped and the rest is laid
    // down: under a blend that writes every fragment, the backdrop survives inside the clear middle only.
    Camera2D camera = {.offset = {160, 120}, .target = centre, .zoom = 1};
    BeginTextureMode(scratch);
    ClearBackground(RED);
    BeginMode2D(camera);
    rlSetBlendFactors(RL_ONE, RL_ZERO, RL_FUNC_ADD);
    BeginBlendMode(BLEND_CUSTOM);
    IsoFogDraw(&fog, (Rectangle){centre.x - 160, centre.y - 120, 320, 240});
    EndBlendMode();
    EndMode2D();
    EndTextureMode();
    Image shot = LoadImageFromTexture(scratch.texture);
    ImageFlipVertical(&shot);
    int inX = (int)(fog.clear.x - centre.x + 160) + 1, inY = (int)(fog.clear.y - centre.y + 120) + 1;
    int outX = inX - 3;
    Check(Same(GetImageColor(shot, 160, 120), RED) && Same(GetImageColor(shot, inX, inY), RED) &&
              GetImageColor(shot, outX, inY).a == FOG_ALPHA(fog.clear.x - 2, fog.clear.y + 1) &&
              !Same(GetImageColor(shot, outX, inY), RED),
          "the fog draws around its clear middle and not over it");
    UnloadImage(shot);
#undef FOG_ALPHA
#undef FOG_CHUNK
    for (int i = 0; i < count && i < 16; i++)
        free(parts[i]);
    IsoFogFree(&fog);
    Check(!fog.chunks && fog.columns == 0, "a freed fog holds nothing");
    IsoMapFree(&m);
}
static void MapQueryCacheChecks(void)
{
    IsoMap m = {0};
    IsoMapQueryCache cache = {0};
    static IsoTileset set;
    set.pathCount = set.propCount = 1;
    set.paths[0].blocking = true;
    set.props[0].blocking = true;
    set.props[0].footprintCount = 1;
    set.props[0].footprint[0] = (IsoHex){0, 0};
    Check(!IsoMapCachedBlocking(NULL, &m, &set) && !IsoMapCachedRoofRegion(&cache, &m, (IsoTile){0, 0}),
          "map query caches reject missing storage and uninitialised maps");
    if (!IsoMapInit(&m, 4, 3, "")) { Check(false, "query cache map allocates"); return; }
    unsigned char expected[48];
    IsoMapSetBlock(&m, (IsoTile){1, 1}, 0, 0);
    IsoMapSetPath(&m, (IsoHex){6, 4}, 0);
    IsoMapAddProp(&m, (IsoHex){0, 0}, 0);
    IsoMapBuildBlocking(&m, &set, expected);
    const unsigned char *actual = IsoMapCachedBlocking(&cache, &m, &set);
    Check(actual && !memcmp(actual, expected, sizeof expected), "cached blocking equals uncached blocking byte for byte");
    unsigned builds = cache.blockingBuilds;
    IsoMapCachedBlocking(&cache, &m, &set);
    Check(cache.blockingBuilds == builds, "unchanged collision data is built once");
    m.blocks[(1 * m.width + 1) * ISO_MAP_LEVELS] = -1;
    set.paths[0].blocking = false;
    set.props[0].footprint[0] = (IsoHex){1, 0};
    IsoMapBuildBlocking(&m, &set, expected);
    actual = IsoMapCachedBlocking(&cache, &m, &set);
    Check(actual && !memcmp(actual, expected, sizeof expected) && cache.blockingBuilds == builds + 1,
          "direct map edits and changed tileset footprints invalidate cached collision");
    IsoMapSetWall(&m, (IsoTile){2, 1}, 0);
    actual = IsoMapCachedBlocking(&cache, &m, &set);
    Check(actual && actual[2 * 8 + 4] && actual[2 * 8 + 5] && actual[3 * 8 + 4] && actual[3 * 8 + 5] &&
              !actual[2 * 8 + 6] && cache.blockingBuilds == builds + 2,
          "a wall blocks its tile's four hexes and invalidates cached collision");
    IsoMapSetWall(&m, (IsoTile){2, 0}, 0);
    IsoMapSetWall(&m, (IsoTile){3, 1}, 0);
    Check(IsoMapWallMask(&m, (IsoTile){2, 1}) == 3 && IsoMapWallMask(&m, (IsoTile){2, 0}) == 4 &&
              IsoMapWallMask(&m, (IsoTile){0, 2}) == 0,
          "a wall's mask is which of its four neighbours have walls");
    IsoMapSetRoof(&m, (IsoTile){0, 0}, 2, 0);
    IsoMapSetRoof(&m, (IsoTile){1, 0}, 2, 0);
    unsigned char roof[12];
    IsoMapRoofRegion(&m, (IsoTile){0, 0}, roof);
    actual = IsoMapCachedRoofRegion(&cache, &m, (IsoTile){0, 0});
    Check(actual && !memcmp(actual, roof, sizeof roof), "cached roof region equals the original flood fill");
    builds = cache.roofBuilds;
    IsoMapCachedRoofRegion(&cache, &m, (IsoTile){0, 0});
    Check(cache.roofBuilds == builds, "stationary roof visibility reuses its region");
    m.roofs[1] = -1;
    actual = IsoMapCachedRoofRegion(&cache, &m, (IsoTile){0, 0});
    Check(actual && actual[0] == 1 && actual[1] == 0 && cache.roofBuilds == builds + 1,
          "a direct roof edit invalidates the region");
    actual = IsoMapCachedRoofRegion(&cache, &m, (IsoTile){3, 2});
    Check(actual && actual[0] == 0, "moving out of a roof region clears hidden tiles");
    Check(IsoMapResize(&m, 2, 2), "cached map can resize");
    actual = IsoMapCachedBlocking(&cache, &m, &set);
    Check(actual && cache.blockingSize == 16, "resizing automatically resizes query storage");
    IsoMapQueryCacheFree(&cache);
    IsoMapQueryCacheFree(&cache);
    Check(!cache.blocking && !cache.hidden, "query cache release is repeatable");
    IsoMapFree(&m);
}

static int WallPixels(const IsoMapPiece *pieces, int count)
{
    BeginTextureMode(scratch);
    ClearBackground(BLACK);
    for (int i = 0; i < count; i++)
    {
        IsoMapPiece p = pieces[i];
        p.ground = (Vector2){160, 140};
        IsoMapPieceDraw(&p, WHITE);
    }
    EndTextureMode();
    Image image = LoadImageFromTexture(scratch.texture);
    Color *pixels = LoadImageColors(image);
    int coloured = 0;
    for (int i = 0; i < image.width * image.height; i++)
        if (pixels[i].r > 100)
            coloured++;
    UnloadImageColors(pixels);
    UnloadImage(image);
    return coloured;
}
static void ConnectedWallChecks(void)
{
    static IsoTileset set;
    memset(&set, 0, sizeof set);
    IsoMap map = {0};
    IsoMapPiece pieces[64];
    Check(IsoMapInit(&map, 5, 5, ""), "connected wall map allocates");
    Image image = GenImageColor(100, 100, RED);
    Texture2D texture = LoadTextureFromImage(image);
    UnloadImage(image);
    set.wallCount = 1;
    set.walls[0] = (IsoPiece){.hasArt = true,
                              .wallWidth = .2f,
                              .wallLevels = 1,
                              .art = {.atlas = texture, .meta = {100, 100, 1, 1, 1, 1, true, 50, 70}}};
    Rectangle visible = {-1000, -1000, 2000, 2000};
    IsoMapSetWall(&map, (IsoTile){2, 2}, 0);
    int count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    Check(count == 2 && pieces[0].wallShape.cells == (1u << 4),
          "an isolated wall is one post using two depth slices");
    Check(pieces[0].sheet == &set.walls[0].art, "connected walls borrow their existing block atlas");
    int thin = WallPixels(pieces, count);
    Check(thin > 100 && thin < 1500, "a narrow wall renders clipped surfaces rather than a full cube");
    set.walls[0].wallWidth = 1;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    int wide = WallPixels(pieces, count);
    Check(wide > thin * 2, "wall width changes the rendered footprint without new sprites");
    set.walls[0].wallWidth = .2f;
    IsoMapSetWall(&map, (IsoTile){2, 1}, 0);
    IsoMapSetWall(&map, (IsoTile){3, 2}, 0);
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    IsoWallShape corner = {0};
    for (int i = 0; i < count; i++)
        if (pieces[i].index == 12)
            corner = pieces[i].wallShape;
    Check(corner.cells == ((1u << 1) | (1u << 4) | (1u << 5)), "wall arms follow the two painted neighbours");
    for (int y = 1; y <= 3; y++)
        for (int x = 1; x <= 3; x++)
            IsoMapSetWall(&map, (IsoTile){x, y}, 0);
    set.walls[0].wallFilled = true;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    for (int i = 0; i < count; i++)
        if (pieces[i].index == 12)
            corner = pieces[i].wallShape;
    Check(corner.cells == 511, "filled interior reuses the top over all nine cells");
    IsoMapPiece centre[2]; int centreCount=0;
    for(int i=0;i<count && centreCount<2;i++) if(pieces[i].index==12) centre[centreCount++]=pieces[i];
    Check(centreCount==2 && WallPixels(centre,centreCount)==wide,
          "merged fill has the same solid silhouette as a full-width block");
    set.walls[0].wallPlacement = 1;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    IsoWallShape outward = {0}, inward = {0};
    for (int i = 0; i < count; i++)
        if (pieces[i].index == 11)
            outward = pieces[i].wallShape;
    set.walls[0].wallPlacement = -1;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    for (int i = 0; i < count; i++)
        if (pieces[i].index == 11)
            inward = pieces[i].wallShape;
    Check(fabsf(outward.u[1]) < .0001f && fabsf(inward.u[2] - 1) < .0001f,
          "outward and inward align the wall to opposite edges of its boundary tile");
    set.walls[0].wallLevels = 2;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    Check(pieces[0].wallShape.levels == 2, "wall height reuses vertical sections of the same atlas");
    set.walls[0].wallLevels=8;
    Vector2 ground=IsoMapTileCentre((IsoTile){2,2});
    int middle=IsoMapCollectPieces(&map,&set,(Rectangle){ground.x-2,ground.y-150,4,4},pieces,64);
    bool hasMiddle=false;
    for(int i=0;i<middle;i++) hasMiddle|=pieces[i].index==12;
    Check(hasMiddle,"tall walls remain visible when only their middle crosses the viewport");
    set.walls[0].wallLevels=2;

    IsoMap copy = {0};
    Check(IsoMapCopy(&copy, &map) && copy.wallCache != map.wallCache,
          "undo copies own independent wall topology caches");
    IsoMapFree(&copy);
    set.walls[0].wallWidth = 0;
    count = IsoMapCollectPieces(&map, &set, visible, pieces, 64);
    Check(!pieces[0].wallShape.cells, "legacy wall atlases retain their existing rendering path");
    set.walls[0].wallWidth = .2f;
    IsoMapQueryCache query = {0};
    IsoMapCachedBlocking(&query, &map, &set);
    unsigned builds = query.blockingBuilds;
    set.walls[0].wallPlacement = 0;
    IsoMapCachedBlocking(&query, &map, &set);
    Check(query.blockingBuilds == builds + 1, "wall placement invalidates cached navigation");
    IsoMapQueryCacheFree(&query);
    IsoMapFree(&map);
    UnloadTexture(texture);
}

static void SourcePaletteChecks(void)
{
    const Color tones[4] = {{20, 16, 8, 255}, {78, 61, 40, 255}, {117, 105, 86, 255}, {235, 221, 190, 255}};
    Color original[64], pixels[64];
    for (int i = 0; i < 64; i++)
        original[i] = tones[i / 16];
    memcpy(pixels, original, sizeof pixels);
    SpriteReducePalette(pixels, 64, 2);
    bool sourceOnly = true, dark = false, bright = false;
    unsigned selected = 0;
    for (int i = 0; i < 64; i++)
    {
        bool found = false;
        for (int j = 0; j < 4; j++)
            if (pixels[i].r == tones[j].r && pixels[i].g == tones[j].g && pixels[i].b == tones[j].b)
            {
                found = true;
                selected |= 1u << j;
            }
        sourceOnly &= found;
        dark |= pixels[i].r == tones[0].r && pixels[i].g == tones[0].g && pixels[i].b == tones[0].b;
        bright |= pixels[i].r == tones[3].r && pixels[i].g == tones[3].g && pixels[i].b == tones[3].b;
    }
    Check(sourceOnly, "palette reduction chooses source colours instead of RGB averages");
    Check(dark && bright, "palette reduction keeps the source shadow and highlight range");
    int used = 0;
    for (int i = 0; i < 4; i++)
        used += (selected >> i) & 1;
    Check(used <= 2, "contrast preservation respects the requested palette size");
    for (int i = 0; i < 64; i++)
    {
        pixels[i] = original[i];
        pixels[i].a = (unsigned char)(i * 4);
    }
    pixels[0] = (Color){0, 255, 255, 0};
    Color transparent = pixels[0];
    SpriteReducePalette(pixels, 64, 3);
    bool alpha = true;
    for (int i = 0; i < 64; i++)
        alpha &= pixels[i].a == (unsigned char)(i * 4);
    Check(alpha && !memcmp(&pixels[0], &transparent, sizeof(Color)),
          "palette reduction preserves alpha and ignores transparent RGB");
    Color unchanged[4];
    memcpy(unchanged, tones, sizeof tones);
    SpriteReducePalette(unchanged, 4, 0);
    Check(!memcmp(unchanged, tones, sizeof tones), "disabled palette reduction leaves colours unchanged");
    SpriteReducePalette(NULL, 64, 2);
    SpriteReducePalette(unchanged, 4, 256);
    Check(!memcmp(unchanged, tones, sizeof tones),
          "a palette larger than the input preserves the input exactly");
    SpriteReducePalette(unchanged, 4, 257);
    Check(!memcmp(unchanged, tones, sizeof tones), "invalid palette sizes leave the input unchanged");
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

    /* 4. Yaw rotates in local space before the world translation: a cube at x = +2 turned 45
          degrees keeps its centre on px 220 and widens to sqrt(2) units (~42 px). */
    trench_world_init(&world);
    uint32_t spun = TrenchTestBody(&world, 0, 2048, 0, 0);
    world.bodies.col_yaw[trench_handle_slot(spun)] = PI / 4.0f;
    TrenchTestRenderable(&world, spun, 1, 0, 0, white);
    TrenchTestDraw(rt, cam, &world, &assets, 1.0f, NULL, NULL);
    Check(Same(Pixel(rt, 220, 120), RED) && Same(Pixel(rt, 235, 120), RED) &&
              Same(Pixel(rt, 245, 120), BLACK),
          "yaw rotates the mesh about its own centre, then translates (rotation-before-translation order)");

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
    /* 1. 2.5D Oblique Hardware Depth Math & Pixel-Occlusion FBO Check */
    {
        IsoMap map = {0};
        Check(IsoMapInit(&map, 4, 4, ""), "2.5D depth test map allocates");
        Vector2 c00 = IsoMapTileCentre((IsoTile){0, 0});
        Vector2 uv00 = IsoScreenToTileUV(&map, c00);
        Check(fabsf(uv00.x - 0.5f) < 1e-4f && fabsf(uv00.y - 0.5f) < 1e-4f,
              "IsoScreenToTileUV exact inverse at tile (0,0) centre");
        Vector2 c35 = IsoMapTileCentre((IsoTile){3, 5});
        Vector2 uv35 = IsoScreenToTileUV(&map, c35);
        Check(fabsf(uv35.x - 3.5f) < 1e-4f && fabsf(uv35.y - 5.5f) < 1e-4f,
              "IsoScreenToTileUV exact inverse at tile (3,5) centre");

        float s1 = IsoDepthScalar(1.0f, 1.0f, 0.0f);
        float s2 = IsoDepthScalar(3.0f, 4.0f, 96.0f);
        Check(fabsf((s2 - s1) - 192.0f) < 1e-4f,
              "sightline nullspace step (U+2, V+3, H+96) increases IsoDepthScalar by +192");
        float z1 = IsoDepthEyeZ(s1);
        float z2 = IsoDepthEyeZ(s2);
        Check(z2 > z1 && z2 <= 0.0f && z1 >= -1.0f,
              "sightline nullspace step produces strictly closer IsoDepthEyeZ nearer 0.0f");

        RenderTexture2D rt = {0};
        Check(MakeRT(&rt, 320, 240, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8, true),
              "MakeRT creates a depth-attached render target for 2.5D occlusion");
        if (rt.id)
        {
            const Color pureBlue = {0, 0, 255, 255};
            const Color pureRed = {255, 0, 0, 255};
            const Color pureGreen = {0, 255, 0, 255};
            Image blockImg = GenImageColor(96, 96, pureBlue);
            Image actorImg = GenImageColor(48, 64, pureRed);
            Image roofImg = GenImageColor(64, 64, pureGreen);
            Texture2D blockTex = LoadTextureFromImage(blockImg);
            Texture2D actorTex = LoadTextureFromImage(actorImg);
            Texture2D roofTex = LoadTextureFromImage(roofImg);
            UnloadImage(blockImg);
            UnloadImage(actorImg);
            UnloadImage(roofImg);

            SpriteSheet blockSheet = {
                .atlas = blockTex,
                .meta = {.cellWidth = 96,
                         .cellHeight = 96,
                         .columns = 1,
                         .rows = 1,
                         .frameCount = 1,
                         .fps = 1.0f,
                         .loop = false,
                         .anchorX = 48,
                         .anchorY = 64},
            };
            SpriteSheet actorSheet = {
                .atlas = actorTex,
                .meta = {.cellWidth = 48,
                         .cellHeight = 64,
                         .columns = 1,
                         .rows = 1,
                         .frameCount = 1,
                         .fps = 1.0f,
                         .loop = false,
                         .anchorX = 24,
                         .anchorY = 60},
            };
            SpriteSheet roofSheet = {
                .atlas = roofTex,
                .meta = {.cellWidth = 64,
                         .cellHeight = 64,
                         .columns = 1,
                         .rows = 1,
                         .frameCount = 1,
                         .fps = 1.0f,
                         .loop = false,
                         .anchorX = 48,
                         .anchorY = 32},
            };

            Vector2 centre00 = IsoMapTileCentre((IsoTile){0, 0});
            Vector2 centre11 = IsoMapTileCentre((IsoTile){1, 1});
            Vector2 centre22 = IsoMapTileCentre((IsoTile){2, 2});

            IsoMapPiece blockPiece = {
                .kind = ISO_PIECE_BLOCK,
                .ground = centre11,
                .sheet = &blockSheet,
                .frame = 0,
                .sliceFrom = -1e6f,
                .sliceTo = 1e6f,
                .tile = {1, 1},
                .baseHeight = 0.0f,
            };
            SpritePresentation roofP = SpritePresentationDefault();
            roofP.ground = (Vector2){centre11.x, centre11.y - 72.0f};
            roofP.tint = pureGreen;
            SpritePresentation actor0P = SpritePresentationDefault();
            actor0P.ground = centre00;
            actor0P.tint = pureRed;
            SpritePresentation actor2P = SpritePresentationDefault();
            actor2P.ground = centre22;
            actor2P.tint = pureRed;

            Camera2D cam = {.offset = {160.0f, 120.0f}, .target = {0.0f, 0.0f}, .zoom = 1.0f};
            BeginTextureMode(rt);
            ClearBackground(BLACK);
            BeginMode2D(cam);
            IsoDepthPassBegin(&map);
            /* Submit the lifted roof BEFORE the block to prove hardware depth resolves occlusion. */
            IsoSpriteDraw25DLifted(&map, &roofSheet, 0, roofP, 72.0f);
            IsoBlockDraw25D(&blockPiece, pureBlue);
            IsoSpriteDraw25D(&map, &actorSheet, 0, actor0P);
            IsoSpriteDraw25D(&map, &actorSheet, 0, actor2P);
            IsoDepthPassEnd();
            EndMode2D();
            EndTextureMode();

            /* (-66, -10) -> screen (94, 110): roof (S=106) overlaps block left wing (S=91) */
            Check(Same(Pixel(rt, 160 - 66, 120 - 10), pureGreen),
                  "hardware depth sorts lifted roof IN FRONT of block despite out-of-order submission");
            /* (-4, +4) -> screen (156, 124): block (S=114) occludes tile (0,0) actor (S=20) */
            Check(Same(Pixel(rt, 160 - 4, 120 + 4), pureBlue),
                  "hardware depth sorts tile (0,0) actor BEHIND block");
            /* (+4, -30) -> screen (164, 90): unoccluded upper portion of tile (0,0) actor */
            Check(Same(Pixel(rt, 160 + 4, 120 - 30), pureRed),
                  "tile (0,0) actor renders outside block silhouette");
            /* (-40, +42) -> screen (120, 162): tile (2,2) actor (S=126) occludes block (S=78) */
            Check(Same(Pixel(rt, 160 - 40, 120 + 42), pureRed),
                  "hardware depth sorts tile (2,2) actor IN FRONT of block");

            IsoDepthShutdown();
            UnloadTexture(blockTex);
            UnloadTexture(actorTex);
            UnloadTexture(roofTex);
            CoreUnloadRT(&rt);
        }
        IsoMapFree(&map);
    }

    /* 2. 64-Bit Radix-Sorted Render Queue & uint16_t Indexed Mesh Builder Check */
    {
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
        Check(TrenchRenderQueueSubmit(&rq, TRENCH_PASS_WORLD_OPAQUE, 0, loMesh, matS10T10, id,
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
              "TrenchRenderQueueSubmit enqueues opaque and translucent draws");

        TrenchRenderQueueSort(&rq);
        bool orderOk = (rq.count == 7u);
        for (size_t i = 0; i < rq.count && orderOk; i++)
        {
            if (rq.cmds[i].tint.r != (unsigned char)(i + 1u))
                orderOk = false;
            if (i + 1u < rq.count && rq.cmds[i].sort_key > rq.cmds[i + 1u].sort_key)
                orderOk = false;
        }
        Check(orderOk,
              "TrenchRenderQueue radix sort orders opaque state-first (shader->tex->mesh->depth) and translucent back-to-front");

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

// ---- .font_c: one atlas, binary-search glyphs, skinless 2D draws ---------------------------------
static void CoreFontChecks(void)
{
    CoreFont font = {0};
    Check(CoreFontLoadDefault(&font), "the default .font_c loads");
    if (!font.atlas.id)
        return;
    Check(font.atlas.id != 0, "the compiled font owns a real atlas texture");
    Check(font.glyphCount >= 190 && font.atlas.width <= 2048 && font.atlas.height <= 2048,
          "the default .font_c stays compact within GL 2.1 2048x2048 texture limits");
    Check(CoreFontGlyphIndex(&font, 'A') >= 0, "ASCII A is found");
    Check(CoreFontGlyphIndex(&font, 0x00E9u) >= 0, "Latin-1 e-acute (U+00E9) is found by binary search");
    Check(CoreFontGlyphIndex(&font, 0x10FFFFu) == -1, "a codepoint the font does not carry answers -1");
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
    Check(one.x > 0 && two.x > one.x, "measuring advances with the text");

    // Every draw path lands pixels in the render target under GL 2.1: a solid rect through the
    // white texel, a nine-slice stretched from a glyph cell, and UTF-8 text.
    BeginTextureMode(scratch);
    ClearBackground(BLACK);
    CoreFontDrawRect(&font, (Rectangle){10, 10, 60, 20}, RED);
    int glyph = CoreFontGlyphIndex(&font, 'A');
    CoreFontDrawNineSlice(&font, font.atlas, font.srcRects[glyph], 1, 1, 1, 1,
                          (Rectangle){100, 10, 80, 40}, GREEN);
    CoreFontDrawText(&font, "Hi \xC3\xA9", (Vector2){10, 60}, 16, 1, WHITE);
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
            if (x >= 10 && x < 120 && y >= 60 && y < 90)
                textPixels += lit;
        }
    UnloadImage(shot);
    Check(rectPixels > 100, "CoreFontDrawRect fills its rectangle through the white texel");
    Check(slicePixels > 100, "CoreFontDrawNineSlice stretches atlas art into the destination");
    Check(textPixels > 20, "CoreFontDrawText draws UTF-8 glyphs, CJK included");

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
}

// ---- pixel primitives match an independent Bresenham reference, pixel for pixel ------------------
/* The implementation merges horizontal runs into rectangles; this reference emits one pixel at a
   time with the same integer-error walk, so any coverage drift in the optimisation shows up as a
   mismatch. World coordinates map 1:1 to pixels under an identity 2D camera. */
static unsigned char s_bresRef[320 * 240];
static void BresRefSegment(Vector2 a, Vector2 b, bool end)
{
    int x = (int)roundf(a.x), y = (int)roundf(a.y), tx = (int)roundf(b.x), ty = (int)roundf(b.y);
    int dx = abs(tx - x), dy = -abs(ty - y), sx = x < tx ? 1 : -1, sy = y < ty ? 1 : -1, err = dx + dy;
    for (;;)
    {
        bool last = (x == tx && y == ty);
        if (last && !end)
            break;
        if (x >= 0 && x < 320 && y >= 0 && y < 240)
            s_bresRef[y * 320 + x] = 1;
        if (last)
            break;
        int twice = 2 * err;
        if (twice >= dy) { err += dy; x += sx; }
        if (twice <= dx) { err += dx; y += sy; }
    }
}
static bool BresCoverageMatches(void)
{
    Image img = LoadImageFromTexture(scratch.texture);
    ImageFlipVertical(&img);
    bool ok = true;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 320; x++)
            if ((GetImageColor(img, x, y).r > 0) != (s_bresRef[y * 320 + x] != 0))
                ok = false;
    UnloadImage(img);
    return ok;
}
static bool BresLineExact(Vector2 a, Vector2 b)
{
    memset(s_bresRef, 0, sizeof s_bresRef);
    BresRefSegment(a, b, true);
    BeginTextureMode(scratch); ClearBackground(BLACK);
    BeginMode2D((Camera2D){.zoom = 1});
    bool drawn = CoreDrawPixelLine(a, b, WHITE);
    EndMode2D(); EndTextureMode();
    return drawn && BresCoverageMatches();
}
static bool BresPathExact(const Vector2 *p, size_t n, bool closed)
{
    memset(s_bresRef, 0, sizeof s_bresRef);
    size_t segs = closed ? n : n - 1;
    for (size_t i = 0; i < segs; i++)
        BresRefSegment(p[i], p[(i + 1) % n], !closed && i == segs - 1);
    BeginTextureMode(scratch); ClearBackground(BLACK);
    BeginMode2D((Camera2D){.zoom = 1});
    bool drawn = CoreDrawPixelPath(p, n, closed, WHITE);
    EndMode2D(); EndTextureMode();
    return drawn && BresCoverageMatches();
}
static void PixelBresenhamChecks(void)
{
    Check(BresLineExact((Vector2){10, 20}, (Vector2){60, 20}), "pixel line: horizontal matches Bresenham exactly");
    Check(BresLineExact((Vector2){15, 5}, (Vector2){15, 70}), "pixel line: vertical matches Bresenham exactly");
    Check(BresLineExact((Vector2){10, 10}, (Vector2){70, 28}), "pixel line: shallow matches Bresenham exactly");
    Check(BresLineExact((Vector2){10, 10}, (Vector2){28, 70}), "pixel line: steep matches Bresenham exactly");
    Check(BresLineExact((Vector2){10, 10}, (Vector2){60, 60}), "pixel line: diagonal matches Bresenham exactly");
    Check(BresLineExact((Vector2){60, 10}, (Vector2){10, 60}), "pixel line: anti-diagonal matches Bresenham exactly");
    Check(BresLineExact((Vector2){30, 30}, (Vector2){30, 30}), "pixel line: a single point draws exactly one pixel");
    Check(BresLineExact((Vector2){70, 70}, (Vector2){10, 20}), "pixel line: reversed direction matches Bresenham exactly");
    const Vector2 open[4] = {{10, 10}, {70, 25}, {90, 80}, {30, 90}};
    Check(BresPathExact(open, 4, false), "pixel path: open matches Bresenham, terminal pixel only on the last segment");
    Check(BresPathExact(open, 4, true), "pixel path: closed matches Bresenham with no double-owned corners");
    const Vector2 two[2] = {{20, 20}, {80, 60}};
    Check(BresPathExact(two, 2, false), "pixel path: two points open is a single segment");
    Check(BresPathExact(two, 2, true), "pixel path: two points closed covers the segment both ways");
}

// ---- the importer welds shared corners into indexed uint16 meshes --------------------------------
static void ModelIndexedMeshChecks(void)
{
    /* A quad as two triangles sharing an edge: six corners, four distinct (position, normal, uv,
       colour, bone) tuples. The importer must weld the shared pair and emit 16-bit indices. */
    char objPathBuf[256];
    snprintf(objPathBuf, sizeof objPathBuf, "%s", Scratch("regression_weld.obj"));
    FILE *f = fopen(objPathBuf, "w");
    Check(f != NULL, "the welded-quad OBJ fixture opens");
    if (f)
    {
        fputs("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
              "vn 0 0 1\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
              "f 1/1/1 2/2/1 3/3/1\nf 1/1/1 3/3/1 4/4/1\n", f);
        fclose(f);
    }
    unsigned int fallback = rlGetTextureIdDefault();
    Check(glIsTexture(fallback) == GL_TRUE, "raylib's default texture is live before importing");
    ImportedModel quad = {0};
    bool loaded = ModelImport(&quad, objPathBuf, NULL);
    Check(loaded, "the shared-vertex OBJ imports");
    if (loaded)
    {
        Check(quad.model.meshCount >= 1, "the welded quad produces a mesh");
        const Mesh *m = &quad.model.meshes[0];
        Check(m->indices != NULL, "the imported mesh is indexed, not a flat triangle soup");
        Check(m->vertexCount == 4, "the six corners weld to four unique vertices");
        Check(m->triangleCount == 2, "triangleCount is indexCount/3");
        bool inRange = m->indices != NULL;
        if (m->indices)
            for (int i = 0; i < m->triangleCount * 3; i++)
                if (m->indices[i] >= m->vertexCount)
                    inRange = false;
        Check(inRange, "every 16-bit index names a vertex inside the welded chunk");
    }
    ModelImportFree(&quad);
    Check(glIsTexture(fallback) == GL_TRUE, "freeing a textureless model leaves raylib's default texture intact");
    remove(objPathBuf);

    /* The raylib glTF path keeps the file's own indexed geometry. */
    ImportedModel glb = {0};
    if (ModelImport(&glb, "tests/regression/fixtures/model-textures/embedded.glb", NULL))
    {
        const Mesh *m = &glb.model.meshes[0];
        Check(m->indices != NULL && m->triangleCount == 12 && m->vertexCount == 24,
              "the glTF cube stays indexed with its original 24 vertices and 12 triangles");
        ModelImportFree(&glb);
    }
    else
        Check(false, "the embedded glb fixture imports for the indexed check");
    Check(glIsTexture(fallback) == GL_TRUE, "the default texture still lives after freeing a textured model");
}

// ---- a >65535-vertex mesh splits at a triangle boundary, never mid-triangle ----------------------
static void ModelChunkSeamChecks(void)
{
    /* A fan of 65599 triangles around one shared centre: 65601 unique positions, so the welder
       must split into two uint16 chunks. The sharing is the point: with wholly disjoint triangles
       the unique-vertex count only ever reaches 65535 at a triangle start, but here every triangle
       after the first adds exactly one new corner, so the chunk fills at a triangle's THIRD corner
       -- the old mid-triangle flush truncated that triangle and index-misaligned every triangle
       after it in chunk 1. Triangle i is (centre, a_i, a_{i+1}) with a_i = (i+1, 1, 0): planar,
       consistent -Z winding, integer coordinates that survive the import bit-exactly. */
    enum { RING = 65600, TRIS = RING - 1, SEAM = 65531 };
    char objPathBuf[256];
    snprintf(objPathBuf, sizeof objPathBuf, "%s", Scratch("regression_seam.obj"));
    FILE *f = fopen(objPathBuf, "w");
    Check(f != NULL, "the 65601-vertex fan OBJ fixture opens");
    if (f)
    {
        fputs("v 0 0 0\n", f); /* the shared centre, OBJ index 1 */
        for (int i = 0; i < RING; i++)
            fprintf(f, "v %d 1 0\n", i + 1);
        for (int i = 0; i < TRIS; i++)
            fprintf(f, "f 1 %d %d\n", i + 2, i + 3);
        fclose(f);
    }
    ImportedModel m = {0};
    bool loaded = ModelImport(&m, objPathBuf, NULL);
    Check(loaded, "the >65535-vertex fan imports");
    if (loaded)
    {
        Check(m.model.meshCount == 2, "the fan splits into exactly two welded chunks");
        int total = 0;
        bool sane = m.model.meshCount == 2;
        for (int c = 0; c < m.model.meshCount; c++)
        {
            const Mesh *mesh = &m.model.meshes[c];
            total += mesh->triangleCount;
            if (!mesh->indices || mesh->vertexCount > 65535 || mesh->triangleCount <= 0)
                sane = false;
            else
                for (int k = 0; k < mesh->triangleCount * 3; k++)
                    if (mesh->indices[k] >= mesh->vertexCount)
                        sane = false;
        }
        Check(sane, "every chunk is indexed, holds <=65535 vertices, and every index names its own chunk");
        Check(total == TRIS, "no triangle is dropped or truncated across the 65535 seam");
        if (sane)
        {
            const Mesh *a = &m.model.meshes[0], *b = &m.model.meshes[1];
            /* The boundary flush fires at the first triangle start with count > 65532; the fan's
               count is triangles+2, so chunk 0 holds 65531 triangles and 65533 vertices. */
            Check(a->triangleCount == SEAM && a->vertexCount == SEAM + 2,
                  "chunk 0 flushes at a triangle boundary, 65531 whole triangles");
            Check(b->triangleCount == TRIS - SEAM, "chunk 1 holds exactly the remaining triangles");
            /* Spot-check the actual coordinates of chunk 1's first triangle: fan triangle SEAM,
                       corner for corner. Any mid-triangle split shifts these by one or two corners. */
            const float seamWant[9] = {0, 0, 0, 65532, 1, 0, 65533, 1, 0};
            bool seamExact = true;
            for (int k = 0; k < 3; k++)
            {
                const float *p = &b->vertices[b->indices[k] * 3];
                for (int j = 0; j < 3; j++)
                    if (p[j] != seamWant[k * 3 + j])
                        seamExact = false;
            }
            Check(seamExact, "chunk 1's first triangle is fan triangle 65531 corner-for-corner (zero seam shift)");
            /* And the whole stream: every triangle of both chunks against the generator, so a
               misalignment anywhere -- not just at the seam -- fails. */
            bool aligned = true;
            for (int c = 0; c < 2 && aligned; c++)
            {
                const Mesh *mesh = &m.model.meshes[c];
                int base = c == 0 ? 0 : SEAM;
                for (int t = 0; t < mesh->triangleCount && aligned; t++)
                {
                    int g = base + t;
                    const float want[9] = {0, 0, 0, (float)(g + 1), 1, 0, (float)(g + 2), 1, 0};
                    for (int k = 0; k < 3; k++)
                    {
                        const float *p = &mesh->vertices[mesh->indices[t * 3 + k] * 3];
                        for (int j = 0; j < 3; j++)
                            if (p[j] != want[k * 3 + j])
                                aligned = false;
                    }
                }
            }
            Check(aligned, "every triangle in both chunks matches the generated fan exactly");
        }
    }
    ModelImportFree(&m);
    remove(objPathBuf);
}

// ---- the skinned vertex shader links with both its own and a minimal fragment shader -------------
static void SkinnedShaderLinkChecks(void)
{
    ShaderFile pair[1] = {{"core/shaders/skinning.vs", "core/shaders/toonlit.fs"}};
    Shader toon = {0};
    Check(CoreLoadShaders(pair, 1, &toon), "skinning.vs links with toonlit.fs");
    CoreUnloadShaders(&toon, 1);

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
    SourcePaletteChecks();
    ConventionChecks();
    PixelDrawChecks();
    PixelBresenhamChecks();
    ModelTextureChecks();
    ModelIndexedMeshChecks();
    ModelChunkSeamChecks();
    PlaybackChecks();
    SpriteSheetChecks();
    SpriteTrimChecks();
    SpritePresentationChecks();
    IsoGridChecks();
    GroundChunkChecks();
    FogChecks();
    MapQueryCacheChecks();
    ConnectedWallChecks();
    IsoMoveChecks();
    NetworkChecks();
    NetClockChecks();
    Collision3DChecks();
    Collision3DRayEdgeChecks();
    ParticlesChecks();
    WaypointsChecks();
    AudioChecks();
    FpsControllerChecks();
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
