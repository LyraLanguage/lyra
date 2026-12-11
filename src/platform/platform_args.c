#include "platform/platform_args.h"

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <stdlib.h>

char **platform_utf8_argv(int *argc, char **argv) {
    int wargc = 0;
    LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == NULL) {
        return argv;
    }

    char **result = calloc((size_t)wargc + 1, sizeof(char *));
    if (result == NULL) {
        LocalFree(wargv);
        return argv;
    }
    for (int i = 0; i < wargc; i++) {
        int len = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, NULL, 0, NULL, NULL);
        char *s = len > 0 ? malloc((size_t)len) : NULL;
        if (s == NULL) {
            for (int j = 0; j < i; j++) free(result[j]);
            free(result);
            LocalFree(wargv);
            return argv;
        }
        WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, s, len, NULL, NULL);
        result[i] = s;
    }
    LocalFree(wargv);
    *argc = wargc;
    return result;
}

#else

char **platform_utf8_argv(int *argc, char **argv) {
    (void)argc;
    return argv;
}

#endif
