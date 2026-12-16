#ifndef _WIN32
#define _XOPEN_SOURCE 700  // realpath
#endif
#include "platform/platform_file.h"

#ifdef _WIN32
#include <windows.h>
#include <stdlib.h>
#include <string.h>

// Windows reads `//?/` as an ordinary path and normalizes it (so it stays
// under MAX_PATH); only `\\?\` with backslashes is verbatim. The loader shows
// `\\?\` paths as `//?/...`, so turn the separators back before opening.
static void verbatim_backslashes(wchar_t *wpath) {
    if (wcsncmp(wpath, L"//?/", 4) != 0) return;
    for (wchar_t *c = wpath; *c; c++) {
        if (*c == L'/') *c = L'\\';
    }
}

FILE *platform_fopen_utf8(const char *path, const char *mode) {
    int wpath_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wpath_len <= 0) {
        return NULL;
    }
    wchar_t *wpath = malloc((size_t)wpath_len * sizeof(wchar_t));
    if (!wpath) {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wpath_len);
    verbatim_backslashes(wpath);

    wchar_t wmode[16];
    size_t i = 0;
    for (; mode[i] != '\0' && i < 15; i++) {
        wmode[i] = (wchar_t)(unsigned char)mode[i];
    }
    wmode[i] = L'\0';

    FILE *file = _wfopen(wpath, wmode);
    free(wpath);
    return file;
}

char *platform_canonical_path(const char *path) {
    int wpath_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wpath_len <= 0) {
        return NULL;
    }
    wchar_t *wpath = malloc((size_t)wpath_len * sizeof(wchar_t));
    if (!wpath) {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wpath_len);
    verbatim_backslashes(wpath);
    // Opening the file and asking for its final path resolves symlinks,
    // `..`, short (8.3) names and the case of every component.
    HANDLE file = CreateFileW(wpath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(wpath);
    if (file == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    char *result = NULL;
    DWORD wlen = GetFinalPathNameByHandleW(file, NULL, 0, FILE_NAME_NORMALIZED);
    wchar_t *wfinal = wlen > 0 ? malloc((size_t)wlen * sizeof(wchar_t)) : NULL;
    if (wfinal && GetFinalPathNameByHandleW(file, wfinal, wlen, FILE_NAME_NORMALIZED) < wlen) {
        int len = WideCharToMultiByte(CP_UTF8, 0, wfinal, -1, NULL, 0, NULL, NULL);
        result = len > 0 ? malloc((size_t)len) : NULL;
        if (result && WideCharToMultiByte(CP_UTF8, 0, wfinal, -1, result, len, NULL, NULL) <= 0) {
            free(result);
            result = NULL;
        }
        // Drop the `\\?\` prefix of a drive path (`\\?\C:\x` is `C:\x`) and
        // turn `\\?\UNC\server\share\x` into `\\server\share\x`, so each spelling of
        // a file has one canonical form. The length checks keep a path that
        // is just the prefix from being read past its end.
        if (result && strncmp(result, "\\\\?\\", 4) == 0) {
            size_t n = strlen(result);
            if (n >= 6 && result[5] == ':') {
                memmove(result, result + 4, n - 4 + 1);
            } else if (n >= 8 && strncmp(result + 4, "UNC\\", 4) == 0) {
                memmove(result + 2, result + 8, n - 8 + 1);
            }
        }
    }
    free(wfinal);
    CloseHandle(file);
    return result;
}

#else
#include <stdlib.h>

FILE *platform_fopen_utf8(const char *path, const char *mode) {
    return fopen(path, mode);
}

char *platform_canonical_path(const char *path) {
    return realpath(path, NULL);
}

#endif

size_t source_bom_length(const char *data, size_t length) {
    return (length >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB &&
            (unsigned char)data[2] == 0xBF) ? 3 : 0;
}
