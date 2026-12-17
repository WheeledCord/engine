/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#include "platform_win32_internal.h"

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <shobjidl.h>
#include <string.h>

static const GUID kCLSID_VDM = {
    0xaa509086u, 0x5ca9u, 0x4c25u, {0x8fu, 0x95u, 0x58u, 0x9du, 0x3cu, 0x07u, 0xb4u, 0x8au}};
static const GUID kIID_VDM = {
    0xa5cd92ffu, 0x29beu, 0x454cu, {0x8du, 0x04u, 0xd8u, 0x28u, 0x79u, 0xfbu, 0x3fu, 0x1bu}};

static LARGE_INTEGER s_qpcFreq = {0};
static LARGE_INTEGER s_qpcLast = {0};
static BOOL s_timerActive = FALSE;

typedef struct FindDesktopCtx
{
    IVirtualDesktopManager *vdm;
    HWND self;
    GUID foundGuid;
    BOOL found;
} FindDesktopCtx;

static BOOL IsGuidZero(const GUID *g)
{
    static const GUID zero = {0};
    return memcmp(g, &zero, sizeof(GUID)) == 0;
}

static BOOL CALLBACK FindCurrentDesktopCb(HWND h, LPARAM lp)
{
    FindDesktopCtx *ctx = (FindDesktopCtx *)lp;
    if (ctx->found || h == ctx->self)
        return TRUE;
    if (!IsWindowVisible(h) || IsIconic(h))
        return TRUE;
    HWND owner = GetWindow(h, GW_OWNER);
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (owner && !(ex & WS_EX_APPWINDOW))
        return TRUE;
    if (ex & WS_EX_TOOLWINDOW)
        return TRUE;
    if (GetWindowTextLengthW(h) == 0)
        return TRUE;

    BOOL onCur = FALSE;
    if (SUCCEEDED(ctx->vdm->lpVtbl->IsWindowOnCurrentVirtualDesktop(ctx->vdm, h, &onCur)) && onCur)
    {
        GUID g = {0};
        if (SUCCEEDED(ctx->vdm->lpVtbl->GetWindowDesktopId(ctx->vdm, h, &g)) && !IsGuidZero(&g))
        {
            ctx->foundGuid = g;
            ctx->found = TRUE;
            return FALSE;
        }
    }
    return TRUE;
}

static void EnsureRegisteredOnCurrentVirtualDesktop(HWND hwnd)
{
    HRESULT coHr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE)
        return;

    IVirtualDesktopManager *vdm = NULL;
    if (SUCCEEDED(CoCreateInstance(&kCLSID_VDM, NULL, CLSCTX_ALL, &kIID_VDM, (void **)&vdm)) && vdm)
    {
        BOOL onCur = FALSE;
        if (SUCCEEDED(vdm->lpVtbl->IsWindowOnCurrentVirtualDesktop(vdm, hwnd, &onCur)) && !onCur)
        {
            /* Windows 10/11 can leave GLFW windows unassigned to a virtual desktop, causing
               Chromium/WebRTC/OBS window-capture checks (IsWindowOnCurrentDesktop) to drop them.
               Explicitly move the window onto the active virtual desktop GUID. */
            FindDesktopCtx ctx = {0};
            ctx.vdm = vdm;
            ctx.self = hwnd;
            EnumWindows(FindCurrentDesktopCb, (LPARAM)&ctx);
            if (ctx.found)
                vdm->lpVtbl->MoveWindowToDesktop(vdm, hwnd, &ctx.foundGuid);
        }
        vdm->lpVtbl->Release(vdm);
    }

    if (SUCCEEDED(coHr))
        CoUninitialize();
}

void CorePlatformWin32Init(void)
{
    if (!s_timerActive)
    {
        timeBeginPeriod(1);
        s_timerActive = TRUE;
    }
    QueryPerformanceFrequency(&s_qpcFreq);
    QueryPerformanceCounter(&s_qpcLast);
}

void CorePlatformWin32Shutdown(void)
{
    if (s_timerActive)
    {
        timeEndPeriod(1);
        s_timerActive = FALSE;
    }
    s_qpcLast.QuadPart = 0;
}

void CorePlatformWin32EnsureCapturableWindow(void *rawHwnd)
{
    HWND hwnd = (HWND)rawHwnd;
    if (!hwnd)
        return;

    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((ex & WS_EX_TOOLWINDOW) || !(ex & WS_EX_APPWINDOW))
    {
        ex &= ~WS_EX_TOOLWINDOW;
        ex |= WS_EX_APPWINDOW;
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    EnsureRegisteredOnCurrentVirtualDesktop(hwnd);
}

void CorePlatformWin32ResetFrameClock(void)
{
    if (s_qpcFreq.QuadPart == 0)
        QueryPerformanceFrequency(&s_qpcFreq);
    QueryPerformanceCounter(&s_qpcLast);
}

void CorePlatformWin32WaitFrame(double targetSeconds)
{
    if (s_qpcFreq.QuadPart == 0)
    {
        QueryPerformanceFrequency(&s_qpcFreq);
        QueryPerformanceCounter(&s_qpcLast);
        return;
    }
    if (targetSeconds <= 0.0 || s_qpcLast.QuadPart == 0)
    {
        QueryPerformanceCounter(&s_qpcLast);
        return;
    }

    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double elapsed = (double)(now.QuadPart - s_qpcLast.QuadPart) / (double)s_qpcFreq.QuadPart;

    while (elapsed < targetSeconds)
    {
        /* Dispatch inter-thread sent messages (WM_GETTEXT, DWM/capture queries) without
           blocking like raylib's Sleep() does. */
        MSG msg;
        PeekMessageW(&msg, NULL, 0, 0, PM_NOREMOVE);

        double remainMs = (targetSeconds - elapsed) * 1000.0;
        if (remainMs > 1.5)
        {
            DWORD waitMs = (DWORD)(remainMs - 1.0);
            if (waitMs > 4u)
                waitMs = 4u;
            MsgWaitForMultipleObjects(0, NULL, FALSE, waitMs, QS_SENDMESSAGE);
        }
        QueryPerformanceCounter(&now);
        elapsed = (double)(now.QuadPart - s_qpcLast.QuadPart) / (double)s_qpcFreq.QuadPart;
    }

    s_qpcLast = now;
}

#else

void CorePlatformWin32Init(void) {}
void CorePlatformWin32Shutdown(void) {}
void CorePlatformWin32EnsureCapturableWindow(void *rawHwnd) { (void)rawHwnd; }
void CorePlatformWin32ResetFrameClock(void) {}
void CorePlatformWin32WaitFrame(double targetSeconds) { (void)targetSeconds; }

#endif
