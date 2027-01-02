#pragma once

#include <stdio.h>
#include <stddef.h>

// Opens a file whose path is UTF-8, hiding the Win32 vs POSIX
// difference (as platform_dir.h does). On Windows, fopen would read the path in the ANSI
// code page, so this converts to UTF-16 and calls _wfopen; elsewhere it is
// plain fopen. Returns NULL on failure (including an invalid UTF-8 path on
// Windows). `mode` must be ASCII.
FILE *platform_fopen_utf8(const char *path, const char *mode);

// Why a path can't be read as a file: what it is instead.
typedef enum {
    PLATFORM_FILE_REGULAR,    // not a problem
    PLATFORM_FILE_DIRECTORY,
    PLATFORM_FILE_DEVICE,     // CON, NUL, /dev/zero, a terminal
    PLATFORM_FILE_PIPE,       // a FIFO or named pipe
    PLATFORM_FILE_OTHER,      // a socket, ...
} PlatformFileKind;

// "a directory", "a device", "a pipe" or "a special file", for an error
// message of the form `"x" is <noun>, not a file`. Same on every platform.
const char *platform_file_kind_noun(PlatformFileKind kind);

// Opens the UTF-8 `path` for reading in binary mode, but only if it is a
// regular file. Returns NULL with *kind == PLATFORM_FILE_REGULAR if it can't
// be opened (missing, no permission, invalid UTF-8), and NULL with another
// *kind if it opened but is something else (the file is closed again). The
// kind is checked on the open handle, so it can't change between check and
// read, and opening never blocks (a FIFO on POSIX is opened O_NONBLOCK,
// then switched back; a device on Windows is opened, never read).
// Reading a directory, a device or a pipe until EOF can hang or run forever,
// so code that reads a named file to its end should open it with this.
FILE *platform_fopen_regular_utf8(const char *path, PlatformFileKind *kind);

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
// Source files (the main script, load-file and so imported modules) and piped
// input skip one leading BOM, since Windows tools such as Notepad and
// PowerShell's `>` write it; strings given to `read`, -c code and entries typed
// at the prompt keep it.
size_t source_bom_length(const char *data, size_t length);
