#ifndef _WIN32
#define _XOPEN_SOURCE 700  // realpath
#endif
#include "platform/platform_file.h"

const char *platform_file_kind_noun(PlatformFileKind kind) {
    switch (kind) {
        case PLATFORM_FILE_DIRECTORY: return "a directory";
        case PLATFORM_FILE_DEVICE: return "a device";
        case PLATFORM_FILE_PIPE: return "a pipe";
        default: return "a special file";
    }
}

#ifdef _WIN32
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdlib.h>
#include <string.h>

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

FILE *platform_fopen_regular_utf8(const char *path, PlatformFileKind *kind) {
    *kind = PLATFORM_FILE_REGULAR;
    int wpath_len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wpath_len <= 0) {
        return NULL;
    }
    wchar_t *wpath = malloc((size_t)wpath_len * sizeof(wchar_t));
    if (!wpath) {
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wpath_len);
    // BACKUP_SEMANTICS lets a directory open, so it can be told apart from a
    // missing file. Device names (CON, NUL, nul.txt, \\.\COM1) open as char devices.
    HANDLE handle = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(wpath);
    if (handle == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    DWORD type = GetFileType(handle);
    if (type == FILE_TYPE_CHAR) {
        *kind = PLATFORM_FILE_DEVICE;
    } else if (type == FILE_TYPE_PIPE) {
        *kind = PLATFORM_FILE_PIPE;
    } else if (type != FILE_TYPE_DISK) {
        *kind = PLATFORM_FILE_OTHER;
    } else {
        BY_HANDLE_FILE_INFORMATION info;
        if (GetFileInformationByHandle(handle, &info) && (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            *kind = PLATFORM_FILE_DIRECTORY;
        }
    }
    if (*kind != PLATFORM_FILE_REGULAR) {
        CloseHandle(handle);
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)handle, _O_RDONLY | _O_BINARY);
    if (fd < 0) {
        CloseHandle(handle);
        return NULL;
    }
    FILE *file = _fdopen(fd, "rb");
    if (!file) {
        _close(fd);
    }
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
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

FILE *platform_fopen_utf8(const char *path, const char *mode) {
    return fopen(path, mode);
}

FILE *platform_fopen_regular_utf8(const char *path, PlatformFileKind *kind) {
    *kind = PLATFORM_FILE_REGULAR;
    // O_NONBLOCK: opening a FIFO for reading would otherwise wait for a writer.
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        *kind = S_ISDIR(st.st_mode)                        ? PLATFORM_FILE_DIRECTORY
                : (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode)) ? PLATFORM_FILE_DEVICE
                : S_ISFIFO(st.st_mode)                     ? PLATFORM_FILE_PIPE
                                                           : PLATFORM_FILE_OTHER;
        close(fd);
        return NULL;
    }
    int flags = fcntl(fd, F_GETFL);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        close(fd);
    }
    return file;
}

char *platform_canonical_path(const char *path) {
    return realpath(path, NULL);
}

#endif

size_t source_bom_length(const char *data, size_t length) {
    return (length >= 3 && (unsigned char)data[0] == 0xEF && (unsigned char)data[1] == 0xBB &&
            (unsigned char)data[2] == 0xBF) ? 3 : 0;
}
