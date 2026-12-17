/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "engine.h"
#include "file.h"
#include "diagnostics_internal.h"
#include "platform_win32_internal.h"
#include "core/world_draw.h"
#include "core/collision3d.h"
#include <limits.h>
#include <math.h>
#include <string.h>

#ifdef _WIN32
static unsigned char *Win32LoadFileDataCallback(const char *fileName, int *dataSize)
{
    if (dataSize)
        *dataSize = 0;
    size_t bytes = 0;
    unsigned char *raw = CoreReadData(fileName, &bytes);
    if (!raw || bytes > (size_t)INT_MAX)
    {
        CoreFreeData(raw);
        return NULL;
    }
    unsigned char *copy = (unsigned char *)MemAlloc((unsigned int)(bytes ? bytes : 1u));
    if (!copy)
    {
        CoreFreeData(raw);
        return NULL;
    }
    if (bytes)
        memcpy(copy, raw, bytes);
    CoreFreeData(raw);
    if (dataSize)
        *dataSize = (int)bytes;
    return copy;
}

static char *Win32LoadFileTextCallback(const char *fileName)
{
    size_t bytes = 0;
    unsigned char *raw = CoreReadData(fileName, &bytes);
    if (!raw || bytes >= (size_t)INT_MAX)
    {
        CoreFreeData(raw);
        return NULL;
    }
    char *copy = (char *)MemAlloc((unsigned int)(bytes + 1u));
    if (!copy)
    {
        CoreFreeData(raw);
        return NULL;
    }
    if (bytes)
        memcpy(copy, raw, bytes);
    copy[bytes] = '\0';
    CoreFreeData(raw);
    return copy;
}
#endif
static EngineInput PollInput(void)
{
    EngineInput f = {0};
    for (int i = 0; i < CORE_KEY_COUNT; i++)
    {
        f.down[i] = IsKeyDown(i);
        f.pressed[i] = IsKeyPressed(i);
        f.released[i] = IsKeyReleased(i);
    }
    for (int i = 0; i < CORE_MOUSE_BUTTON_COUNT; i++)
    {
        f.mouseDown[i] = IsMouseButtonDown(i);
        f.mousePressed[i] = IsMouseButtonPressed(i);
        f.mouseReleased[i] = IsMouseButtonReleased(i);
    }
    f.mousePosition = GetMousePosition();
    f.mouseDelta = GetMouseDelta();
    f.wheel = GetMouseWheelMove();
    int codepoint = 0;
    while (f.textCount < CORE_TEXT_INPUT_COUNT && (codepoint = GetCharPressed()) != 0)
        f.text[f.textCount++] = codepoint;
    return f;
}
EngineConfig EngineConfigDefault(void)
{
    return (EngineConfig){.title = "Core", .width = 960, .height = 540, .targetFps = 60,
                          .fixed_dt = 1.0 / 60.0, .max_frame_dt = 0.25};
}

EngineApplication EngineApplicationDefault(void)
{
    return (EngineApplication){.config = EngineConfigDefault(), .clearColor = {44, 47, 50, 255}};
}

int EngineRun(const EngineConfig *config, const EngineProject *project, void *context)
{
    EngineApplication application = EngineApplicationDefault();
    if (config) application.config = *config;
    if (project) application.callbacks = *project;
    application.context = context;
    return EngineRunApplication(&application);
}

static const EngineConfig *runningConfig;

const EngineConfig *EngineRunningConfig(void) { return runningConfig; }

bool EngineIsFullscreen(void)
{
    if (!IsWindowReady())
        return false;
    return IsWindowState(FLAG_BORDERLESS_WINDOWED_MODE) || IsWindowFullscreen();
}

void EngineEnsureCapturableWindow(void)
{
    if (!IsWindowReady())
        return;
    CorePlatformWin32EnsureCapturableWindow(GetWindowHandle());
}

void EngineToggleFullscreen(void)
{
    if (!IsWindowReady())
        return;
    /* Prefer borderless windowed fullscreen over exclusive fullscreen so Windows Desktop
       Duplication (Discord, OBS, WebRTC) keeps capturing the window cleanly. */
    if (IsWindowFullscreen())
        ToggleFullscreen();
    else
        ToggleBorderlessWindowed();
    CorePlatformWin32EnsureCapturableWindow(GetWindowHandle());
}

void EngineSetFullscreen(bool fullscreen)
{
    if (!IsWindowReady())
        return;
    if (EngineIsFullscreen() != fullscreen)
        EngineToggleFullscreen();
}

int EngineRunApplication(const EngineApplication *application)
{
    if (!application) { TraceLog(LOG_ERROR, "Engine: missing application descriptor"); return 1; }
    if (runningConfig != NULL)
    {
        TraceLog(LOG_ERROR, "Engine: EngineRunApplication is not re-entrant");
        return 1;
    }
    const EngineConfig *c = &application->config;
    const EngineProject *p = &application->callbacks;
    void *context = application->context;
    if (c->width <= 0 || c->height <= 0 || c->targetFps < 0 || c->idleFps < 0 || c->backgroundFps < 0 ||
        !isfinite(c->fixed_dt) || c->fixed_dt < 0 || !isfinite(c->max_frame_dt) || c->max_frame_dt < 0)
    {
        TraceLog(LOG_ERROR, "Engine: dimensions must be positive; FPS and finite timesteps must be nonnegative");
        return 1;
    }
    runningConfig = c;
    CorePlatformWin32Init();
#ifdef _WIN32
    SetLoadFileDataCallback(Win32LoadFileDataCallback);
    SetLoadFileTextCallback(Win32LoadFileTextCallback);
#endif
    SetConfigFlags(c->windowFlags);
    InitWindow(c->width, c->height, c->title ? c->title : "Core");
    if (!IsWindowReady())
    {
#ifdef _WIN32
        SetLoadFileDataCallback(NULL);
        SetLoadFileTextCallback(NULL);
#endif
        CorePlatformWin32Shutdown();
        runningConfig = NULL;
        return 1;
    }
    CorePlatformWin32EnsureCapturableWindow(GetWindowHandle());
    if (c->engine_path)
    {
        CoreSetDataRoot(c->engine_path);
    }
    else
    {
        char exeDir[512];
        CoreSetDataRoot(CorePlatformWin32GetExecutableDirUtf8(exeDir, sizeof exeDir)
                            ? exeDir
                            : GetApplicationDirectory());
    }
    SetExitKey(KEY_NULL);
#ifdef _WIN32
    /* Pace frames via QS_SENDMESSAGE-aware MsgWaitForMultipleObjects instead of raylib's Sleep(). */
    SetTargetFPS(0);
#else
    SetTargetFPS(c->targetFps);
#endif
    if (!CoreCheckCapabilities(c->requirements))
    {
        CloseWindow();
#ifdef _WIN32
        SetLoadFileDataCallback(NULL);
        SetLoadFileTextCallback(NULL);
#endif
        CorePlatformWin32Shutdown();
        runningConfig = NULL;
        return 1;
    }
    CoreDiagnostics diagnostics = {0};
    CoreDiagnosticsSetCurrent(&diagnostics);
    bool initialised = !p->Init || p->Init(context);
    if (!initialised)
        TraceLog(LOG_ERROR, "Engine: the project's Init returned false; shutting down");
    int result = initialised ? 0 : 1;
    double last = GetTime(), accumulator = 0;
    EngineInput pending = {0};
    bool running = initialised;
    double lastActivity = last;
    int frameLimit = c->targetFps;
    bool eventWaiting = false;
    while (running && !WindowShouldClose())
    {
        double now = GetTime(), dt = now - last;
        if (!isfinite(dt) || dt < 0.0)
            dt = 0.0;
        diagnostics.frameDt = dt;
        diagnostics.updates = 0;
        diagnostics.frames++;
        last = now;
        if (c->max_frame_dt > 0 && dt > c->max_frame_dt)
        {
            if (!eventWaiting)
                TraceLog(LOG_WARNING, "Frame time clamped from %.3f to %.3f seconds", dt, c->max_frame_dt);
            dt = c->max_frame_dt;
        }
        EngineInput frame = PollInput();
        bool active = frame.mouseDelta.x != 0 || frame.mouseDelta.y != 0 || frame.wheel != 0 ||
                      frame.textCount != 0 || IsWindowResized();
        for (int i = 0; i < CORE_KEY_COUNT; i++)
            active |= frame.down[i] || frame.pressed[i] || frame.released[i];
        for (int i = 0; i < CORE_MOUSE_BUTTON_COUNT; i++)
            active |= frame.mouseDown[i] || frame.mousePressed[i] || frame.mouseReleased[i];
        if (active) lastActivity = now;
        if (p->FrameInput) p->FrameInput(context, &frame);
        EngineInputCapture capture = {0};
        if (application->CaptureInput)
        {
            EngineInputCapture extra = application->CaptureInput(context, &frame);
            capture.keyboard |= extra.keyboard;
            capture.mouse |= extra.mouse;
        }
        EngineInputRoute(&pending, &frame, capture);
        float alpha = 1;
        if (c->fixed_dt >= 1e-6)
        {
            accumulator += dt;
            int steps = 0;
            while (accumulator >= c->fixed_dt && running && steps < 32)
            {
                running = !p->Update || p->Update(context, c->fixed_dt, &pending);
                diagnostics.updates++;
                EngineInputDrain(&pending);
                accumulator -= c->fixed_dt;
                steps++;
            }
            if (steps >= 32 && accumulator >= c->fixed_dt)
                accumulator = 0.0;
            alpha = (float)(accumulator / c->fixed_dt);
        }
        else
        {
            running = !p->Update || p->Update(context, dt, &pending);
            diagnostics.updates++;
            EngineInputDrain(&pending);
        }
        diagnostics.fixedBacklog = accumulator;
        /* Godot main/main.cpp:5086 also lets applications opt into reduced work at rest.
           Frame pacing is what this policy changes; with waitWhenIdle the sleep itself is not
           free either -- the wake-up frame's elapsed time is clamped to max_frame_dt above, so
           a long idle sleep does not feed a giant dt into Update. */
        int limit = c->targetFps;
        bool idle = now - lastActivity >= 0.25 && application->NeedsContinuousFrames &&
                    !application->NeedsContinuousFrames(context);
        if (c->idleFps > 0 && idle)
            limit = limit > 0 && limit < c->idleFps ? limit : c->idleFps;
        if (c->backgroundFps > 0 && (!IsWindowFocused() || IsWindowMinimized()))
            limit = limit > 0 && limit < c->backgroundFps ? limit : c->backgroundFps;
#ifdef _WIN32
        frameLimit = limit;
#else
        if (limit != frameLimit) { SetTargetFPS(limit); frameLimit = limit; }
#endif
        if (running)
        {
            BeginDrawing();
            ClearBackground(application->clearColor);
            if (p->Draw) p->Draw(context, alpha);
            /* Draw may enqueue a preview or other tool work; decide whether to sleep afterwards. */
            bool wait = running && c->waitWhenIdle && now - lastActivity >= 0.25 &&
                        application->NeedsContinuousFrames && !application->NeedsContinuousFrames(context);
            if (wait != eventWaiting)
            {
                if (wait) EnableEventWaiting();
                else DisableEventWaiting();
                eventWaiting = wait;
            }
            EndDrawing();
#ifdef _WIN32
            if (frameLimit > 0 && !eventWaiting)
                CorePlatformWin32WaitFrame(1.0 / (double)frameLimit);
            else
                CorePlatformWin32ResetFrameClock();
#endif
        }
    }
    if (p->Shutdown) p->Shutdown(context);
    if (eventWaiting)
        DisableEventWaiting();
    WorldDrawShutdown();
    CoreCollision3DInvalidateCache();
    CloseWindow();
#ifdef _WIN32
    SetLoadFileDataCallback(NULL);
    SetLoadFileTextCallback(NULL);
#endif
    CorePlatformWin32Shutdown();
    runningConfig = NULL;
    CoreDiagnosticsSetCurrent(NULL);
    return result;
}
