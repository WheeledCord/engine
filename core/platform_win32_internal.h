/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifndef CORE_PLATFORM_WIN32_INTERNAL_H
#define CORE_PLATFORM_WIN32_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

/* Internal Win32 platform helpers kept isolated from raylib.h so <windows.h> macros
   (CloseWindow, DrawText, Rectangle, ShowCursor, PlaySound) never collide with raylib.
   All calls compile to clean no-ops on non-Windows targets. */
void CorePlatformWin32Init(void);
void CorePlatformWin32Shutdown(void);
void CorePlatformWin32EnsureCapturableWindow(void *rawHwnd);
bool CorePlatformWin32GetExecutableDirUtf8(char *out, size_t cap);
void CorePlatformWin32ResetFrameClock(void);
void CorePlatformWin32WaitFrame(double targetSeconds);

#endif
