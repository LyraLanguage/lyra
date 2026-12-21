#pragma once

#include <stdio.h>
#include <stddef.h>

// Opens a file whose path is UTF-8, hiding the Win32 vs POSIX
// difference (as platform_dir.h does). On Windows, fopen would read the path in the ANSI
// code page, so this converts to UTF-16 and calls _wfopen; elsewhere it is
// plain fopen. Returns NULL on failure (including an invalid UTF-8 path on
// Windows). `mode` must be ASCII.
FILE *platform_fopen_utf8(const char *path, const char *mode);

// The canonical absolute path of the existing file at UTF-8 `path`, as a
// malloc'd UTF-8 string the caller frees, or NULL if it can't be resolved
// (no such file, an invalid UTF-8 path). Symlinks and `..` are resolved, so
// two spellings of one file give the same string; on Windows the case of
// each component is the one on disk. The module loader keys modules by it.
// Windows: CreateFileW + GetFinalPathNameByHandleW; elsewhere realpath.
//
// Neither function rewrites its path: on Windows `//?/x` is read as an
// ordinary path (normalized, limited to MAX_PATH), and only `\\?\x` with
// backslashes is verbatim. A caller that shows `\\?\` paths with `/` (the
// module loader) converts back before calling. The canonical path of a
// `\\?\C:\x` file is `C:\x`, and of `\\?\UNC\s\x` is `\\s\x`.
char *platform_canonical_path(const char *path);

// Length of a UTF-8 byte order mark (EF BB BF) at the start of `data`, or 0.
// Source files (the main script, load-file and so imported modules) skip one
// leading BOM, since Windows tools such as Notepad and PowerShell's `>` write
// it; strings given to `read` and -c code are not source files and keep it.
size_t source_bom_length(const char *data, size_t length);
