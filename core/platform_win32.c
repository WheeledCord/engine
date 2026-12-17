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

/* Tier 2 (empty virtual desktop): create an invisible, off-screen top-level probe window so
   Windows Shell assigns it to the active virtual desktop, query its GUID, and destroy it. */
static BOOL TryProbeWindowDesktopGuid(IVirtualDesktopManager *vdm, GUID *outGuid)
{
    HWND probe = CreateWindowExW(
        WS_EX_APPWINDOW | WS_EX_LAYERED | WS_EX_NOACTIVATE,
        L"STATIC",
        L"",
        WS_POPUP,
        -32000, -32000, 1, 1,
        NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!probe)
        return FALSE;

    SetLayeredWindowAttributes(probe, 0, 0, LWA_ALPHA);
    ShowWindow(probe, SW_SHOWNOACTIVATE);

    MSG msg;
    while (PeekMessageW(&msg, probe, 0, 0, PM_REMOVE))
        DispatchMessageW(&msg);

    GUID g = {0};
    BOOL ok = SUCCEEDED(vdm->lpVtbl->GetWindowDesktopId(vdm, probe, &g)) && !IsGuidZero(&g);
    DestroyWindow(probe);
    if (ok)
        *outGuid = g;
    return ok;
}

static BOOL ReadRegGuid(const wchar_t *subkey, const wchar_t *valueName, BOOL allowList, GUID *outGuid)
{
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey, 0, KEY_READ, &key) != ERROR_SUCCESS)
        return FALSE;

    BYTE buf[256];
    DWORD type = 0;
    DWORD size = (DWORD)sizeof buf;
    LONG rc = RegQueryValueExW(key, valueName, NULL, &type, buf, &size);
    RegCloseKey(key);

    if (rc != ERROR_SUCCESS || type != REG_BINARY)
        return FALSE;
    if (!allowList)
    {
        if (size != (DWORD)sizeof(GUID))
            return FALSE;
    }
    else
    {
        if (size < (DWORD)sizeof(GUID) || (size % (DWORD)sizeof(GUID)) != 0)
            return FALSE;
    }

    GUID g = {0};
    memcpy(&g, buf, sizeof(GUID));
    if (IsGuidZero(&g))
        return FALSE;
    *outGuid = g;
    return TRUE;
}

static BOOL FormatSessionDesktopKey(DWORD sessionId, wchar_t *out, size_t cap)
{
    static const wchar_t kPrefix[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\";
    static const wchar_t kSuffix[] = L"\\VirtualDesktops";
    wchar_t digits[16];
    size_t dlen = 0;
    DWORD v = sessionId;
    do
    {
        digits[dlen++] = (wchar_t)(L'0' + (v % 10u));
        v /= 10u;
    } while (v != 0u && dlen < sizeof digits / sizeof digits[0]);

    size_t plen = (sizeof kPrefix / sizeof kPrefix[0]) - 1u;
    size_t slen = (sizeof kSuffix / sizeof kSuffix[0]) - 1u;
    if (plen + dlen + slen + 1u > cap)
        return FALSE;

    size_t pos = 0;
    memcpy(out + pos, kPrefix, plen * sizeof(wchar_t));
    pos += plen;
    while (dlen > 0)
        out[pos++] = digits[--dlen];
    memcpy(out + pos, kSuffix, (slen + 1u) * sizeof(wchar_t));
    return TRUE;
}

/* Tier 3 (fallback when empty desktop probe did not settle synchronously): read Explorer's
   CurrentVirtualDesktop (SessionInfo\<sid>\VirtualDesktops on Win10 2004+/Win11, then legacy
   VirtualDesktops, then the first entry of VirtualDesktopIDs on single-desktop installs). */
static BOOL TryRegistryCurrentDesktopGuid(GUID *outGuid)
{
    DWORD sessionId = 0;
    if (ProcessIdToSessionId(GetCurrentProcessId(), &sessionId))
    {
        wchar_t sessionKey[160];
        if (FormatSessionDesktopKey(sessionId, sessionKey, sizeof sessionKey / sizeof sessionKey[0]) &&
            ReadRegGuid(sessionKey, L"CurrentVirtualDesktop", FALSE, outGuid))
            return TRUE;
    }

    static const wchar_t kBaseKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VirtualDesktops";
    if (ReadRegGuid(kBaseKey, L"CurrentVirtualDesktop", FALSE, outGuid))
        return TRUE;
    return ReadRegGuid(kBaseKey, L"VirtualDesktopIDs", TRUE, outGuid);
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
        GUID selfGuid = {0};
        BOOL hasGuid = SUCCEEDED(vdm->lpVtbl->GetWindowDesktopId(vdm, hwnd, &selfGuid)) &&
                       !IsGuidZero(&selfGuid);
        BOOL okCur = SUCCEEDED(vdm->lpVtbl->IsWindowOnCurrentVirtualDesktop(vdm, hwnd, &onCur));
        if (!(okCur && onCur && hasGuid))
        {
            /* Windows 10/11 can leave GLFW windows unassigned to a virtual desktop, causing
               Chromium/WebRTC/OBS window-capture checks (IsWindowOnCurrentDesktop) to drop them.
               Resolve the active desktop GUID via: (1) another visible window on this desktop,
               (2) a temporary invisible top-level probe window (handles empty desktops), or
               (3) Explorer's VirtualDesktops registry keys. */
            GUID targetGuid = {0};
            BOOL found = FALSE;

            FindDesktopCtx ctx = {0};
            ctx.vdm = vdm;
            ctx.self = hwnd;
            EnumWindows(FindCurrentDesktopCb, (LPARAM)&ctx);
            if (ctx.found)
            {
                targetGuid = ctx.foundGuid;
                found = TRUE;
            }
            else if (TryProbeWindowDesktopGuid(vdm, &targetGuid))
            {
                found = TRUE;
            }
            else if (TryRegistryCurrentDesktopGuid(&targetGuid))
            {
                found = TRUE;
            }

            if (found)
                vdm->lpVtbl->MoveWindowToDesktop(vdm, hwnd, &targetGuid);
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

bool CorePlatformWin32GetExecutableDirUtf8(char *out, size_t cap)
{
    if (!out || cap < 2u)
        return false;
    out[0] = '\0';

    wchar_t widePath[4096];
    DWORD len = GetModuleFileNameW(NULL, widePath, (DWORD)(sizeof widePath / sizeof widePath[0]));
    if (len == 0u || len >= (DWORD)(sizeof widePath / sizeof widePath[0]))
        return false;

    DWORD cut = len;
    while (cut > 0u && widePath[cut - 1u] != L'\\' && widePath[cut - 1u] != L'/')
        cut--;
    if (cut == 0u)
        return false;
    if (cut > 1u && !(cut == 3u && widePath[1] == L':'))
        cut--;
    widePath[cut] = L'\0';

    int needed = WideCharToMultiByte(CP_UTF8, 0, widePath, -1, NULL, 0, NULL, NULL);
    if (needed <= 0 || (size_t)needed > cap)
        return false;
    return WideCharToMultiByte(CP_UTF8, 0, widePath, -1, out, (int)cap, NULL, NULL) == needed;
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
bool CorePlatformWin32GetExecutableDirUtf8(char *out, size_t cap)
{
    (void)out;
    (void)cap;
    return false;
}
void CorePlatformWin32ResetFrameClock(void) {}
void CorePlatformWin32WaitFrame(double targetSeconds) { (void)targetSeconds; }

#endif
