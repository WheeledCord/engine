/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>
#else
// fsync and fileno are POSIX, outside strict C99.
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include "file.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CORE_ROOT_CAPACITY 512
#define CORE_ROOT_SEARCH_DEPTH 6

static char s_root[CORE_ROOT_CAPACITY];

#ifdef _WIN32
static wchar_t *Utf8ToWide(const char *utf8)
{
    if (!utf8 || !*utf8)
        return NULL;
    int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (needed <= 0)
        return NULL;
    wchar_t *wide = (wchar_t *)malloc((size_t)needed * sizeof(wchar_t));
    if (!wide)
        return NULL;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, wide, needed) != needed)
    {
        free(wide);
        return NULL;
    }
    return wide;
}
#endif

static bool IsRegularFile(const char *path)
{
#ifdef _WIN32
    wchar_t *wpath = Utf8ToWide(path);
    if (!wpath)
        return false;
    DWORD attr = GetFileAttributesW(wpath);
    free(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
#else
    // Not fopen: opening a directory succeeds on glibc, which would let a directory of the same
    // name shadow the file being looked for.
    struct stat entry;
    return stat(path, &entry) == 0 && S_ISREG(entry.st_mode);
#endif
}

static bool IsDirectory(const char *path)
{
#ifdef _WIN32
    wchar_t *wpath = Utf8ToWide(path);
    if (!wpath)
        return false;
    DWORD attr = GetFileAttributesW(wpath);
    free(wpath);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat entry;
    return stat(path, &entry) == 0 && S_ISDIR(entry.st_mode);
#endif
}

// A drive letter or a UNC prefix is absolute on Windows, where the leading slash test is not enough.
static bool IsAbsolutePath(const char *path)
{
    if (path[0] == '/' || path[0] == '\\')
        return true;
    return path[0] && path[1] == ':' && (path[2] == '/' || path[2] == '\\');
}

static bool HasEngineData(const char *directory)
{
    char probe[CORE_ROOT_CAPACITY + 32];
    if ((size_t)snprintf(probe, sizeof probe, "%s/core/shaders", directory) >= sizeof probe)
        return false;
    return IsDirectory(probe);
}

void CoreSetDataRoot(const char *path)
{
    s_root[0] = 0;
    if (!path || !*path)
        return;
    if ((size_t)snprintf(s_root, sizeof s_root, "%s", path) >= sizeof s_root)
    {
        s_root[0] = 0;
        return;
    }
    // The executable does not have to sit at the engine root: a build directory puts it several
    // levels below. Walk up until the engine's own data is in reach, and keep the given path when
    // it is not, so a project that packages the data beside its binary still works.
    for (int level = 0; level < CORE_ROOT_SEARCH_DEPTH; level++)
    {
        if (HasEngineData(s_root))
            return;
        char *slash = strrchr(s_root, '/');
        char *back = strrchr(s_root, '\\');
        if (back > slash)
            slash = back;
        if (!slash || slash == s_root)
            break;
        *slash = 0;
    }
    snprintf(s_root, sizeof s_root, "%s", path);
}

const char *CoreResolvePath(const char *path, char *buf, size_t buflen)
{
    if (!path || !buf || buflen == 0)
        return NULL;
    if (!s_root[0] || IsAbsolutePath(path) || IsRegularFile(path))
        return path;
    // A path that will not fit is a miss, not a silently shortened path that names something else.
    if ((size_t)snprintf(buf, buflen, "%s/%s", s_root, path) >= buflen)
        return NULL;
    return buf;
}

unsigned char *CoreReadData(const char *path, size_t *outSize)
{
    if (outSize)
        *outSize = 0;
    char resolved[1024];
    const char *actual = CoreResolvePath(path, resolved, sizeof resolved);
    FILE *f = NULL;
#ifdef _WIN32
    if (actual)
    {
        wchar_t *wactual = Utf8ToWide(actual);
        if (wactual)
        {
            f = _wfopen(wactual, L"rb");
            free(wactual);
        }
    }
#else
    f = actual ? fopen(actual, "rb") : NULL;
#endif
    if (!f)
        return NULL;
#ifdef _WIN32
    struct _stat st;
    if (_fstat(_fileno(f), &st) != 0 || (st.st_mode & _S_IFREG) == 0)
#else
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode))
#endif
    {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END))
    {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET))
    {
        fclose(f);
        return NULL;
    }
    size_t bytes = (size_t)size;
    unsigned char *data = malloc(bytes ? bytes : 1);
    if (!data)
    {
        fclose(f);
        return NULL;
    }
    size_t n = fread(data, 1, bytes, f);
    int failed = ferror(f);
    fclose(f);
    if (failed || n != bytes)
    {
        free(data);
        return NULL;
    }
    if (outSize)
        *outSize = n;
    return data;
}

void CoreFreeData(void *data)
{
    free(data);
}

char *CoreReadFile(const char *path)
{
    size_t size = 0;
    unsigned char *data = CoreReadData(path, &size);
    if (!data)
        return NULL;
    char *text = realloc(data, size + 1);
    if (!text)
    {
        free(data);
        return NULL;
    }
    text[size] = 0;
    return text;
}

void CoreFreeFile(char *text)
{
    free(text);
}

FILE *CoreAtomicBegin(CoreAtomicFile *atomic, const char *path)
{
    if (!atomic)
        return NULL;
    *atomic = (CoreAtomicFile){0};
    if (!path || !*path ||
        (size_t)snprintf(atomic->path, sizeof atomic->path, "%s", path) >= sizeof atomic->path ||
        (size_t)snprintf(atomic->temporary, sizeof atomic->temporary, "%s.tmp", path) >=
            sizeof atomic->temporary)
        return NULL;
#ifdef _WIN32
    wchar_t *wtmp = Utf8ToWide(atomic->temporary);
    if (!wtmp)
        return NULL;
    int flags = _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY;
    int fd = _wopen(wtmp, flags, _S_IREAD | _S_IWRITE);
    if (fd < 0 && errno == EEXIST)
    {
        DWORD attr = GetFileAttributesW(wtmp);
        if (attr != INVALID_FILE_ATTRIBUTES &&
            (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 &&
            DeleteFileW(wtmp))
            fd = _wopen(wtmp, flags, _S_IREAD | _S_IWRITE);
    }
    if (fd < 0)
    {
        free(wtmp);
        return NULL;
    }
    atomic->file = _fdopen(fd, "wb");
    if (!atomic->file)
    {
        _close(fd);
        DeleteFileW(wtmp);
        free(wtmp);
        return NULL;
    }
    free(wtmp);
#else
    int flags = O_CREAT | O_EXCL | O_WRONLY;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    int fd = open(atomic->temporary, flags, 0666);
    if (fd < 0 && errno == EEXIST)
    {
        struct stat st;
        if (lstat(atomic->temporary, &st) == 0 && S_ISREG(st.st_mode) &&
            unlink(atomic->temporary) == 0)
            fd = open(atomic->temporary, flags, 0666);
    }
    if (fd < 0)
        return NULL;
    atomic->file = fdopen(fd, "wb");
    if (!atomic->file)
    {
        close(fd);
        unlink(atomic->temporary);
        return NULL;
    }
#endif
    return atomic->file;
}

bool CoreAtomicCommit(CoreAtomicFile *atomic, bool ok)
{
    if (!atomic || !atomic->file)
        return false;
    // Buffered bytes can still fail to write here, so every step has to be checked before the old
    // file is given up. fsync/_commit makes the replace safe against a crash as well as a full disk.
#ifdef _WIN32
    ok = ok && !ferror(atomic->file) && fflush(atomic->file) == 0 && _commit(_fileno(atomic->file)) == 0;
#else
    ok = ok && !ferror(atomic->file) && fflush(atomic->file) == 0 && fsync(fileno(atomic->file)) == 0;
#endif
    if (fclose(atomic->file) != 0)
        ok = false;
    atomic->file = NULL;
#ifdef _WIN32
    wchar_t *wtmp = Utf8ToWide(atomic->temporary);
    wchar_t *wpath = ok ? Utf8ToWide(atomic->path) : NULL;
    bool committed = false;
    if (ok && wtmp && wpath &&
        MoveFileExW(wtmp, wpath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        committed = true;
    else if (wtmp)
        DeleteFileW(wtmp);
    free(wpath);
    free(wtmp);
    return committed;
#else
    if (ok && rename(atomic->temporary, atomic->path) == 0)
        return true;
    remove(atomic->temporary);
#endif
    return false;
}
