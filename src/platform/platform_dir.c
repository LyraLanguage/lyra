#define _POSIX_C_SOURCE 200809L
#include "platform/platform_dir.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <wchar.h>

#ifdef _WIN32
#include <windows.h>

// The path is UTF-8 and the names returned are UTF-8 (the ANSI FindFirstFileA
// would mangle non-ASCII text; see platform_file.h).
static char *wide_to_utf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *out = malloc((size_t)n);
    if (!out) return NULL;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, n, NULL, NULL) <= 0) {
        free(out);
        return NULL;
    }
    return out;
}

char **platform_list_directory(const char *path) {
    size_t path_len = strlen(path);
    char *pattern = malloc(path_len + 3);
    if (!pattern) return NULL;
    memcpy(pattern, path, path_len);
    memcpy(pattern + path_len, "/*", 3);
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, NULL, 0);
    wchar_t *wpattern = wlen > 0 ? malloc((size_t)wlen * sizeof(wchar_t)) : NULL;
    if (!wpattern ||
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, wpattern, wlen) <= 0) {
        free(pattern);
        free(wpattern);
        return NULL;
    }
    free(pattern);

    WIN32_FIND_DATAW entry;
    HANDLE dir = FindFirstFileW(wpattern, &entry);
    free(wpattern);
    if (dir == INVALID_HANDLE_VALUE) {
        return NULL;
    }

    size_t capacity = 16;
    size_t count = 0;
    char **entries = malloc(capacity * sizeof(char *));

    do {
        if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) {
            continue;
        }

        char *name = wide_to_utf8(entry.cFileName);
        if (!name) {
            continue;
        }

        if (count + 1 >= capacity) {
            capacity *= 2;
            entries = realloc(entries, capacity * sizeof(char *));
        }

        entries[count++] = name;
    } while (FindNextFileW(dir, &entry) != 0);

    FindClose(dir);
    entries[count] = NULL;
    return entries;
}

#else
#include <dirent.h>

char **platform_list_directory(const char *path) {
    DIR *dir = opendir(path);
    if (!dir) {
        return NULL;
    }

    size_t capacity = 16;
    size_t count = 0;
    char **entries = malloc(capacity * sizeof(char *));

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }

        if (count + 1 >= capacity) {
            capacity *= 2;
            entries = realloc(entries, capacity * sizeof(char *));
        }

        entries[count++] = strdup(entry->d_name);
    }

    closedir(dir);
    entries[count] = NULL;
    return entries;
}

#endif

void platform_free_directory_listing(char **entries) {
    if (!entries) {
        return;
    }
    for (char **p = entries; *p != NULL; p++) {
        free(*p);
    }
    free(entries);
}
