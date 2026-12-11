#pragma once

#include <stdio.h>
#include <stddef.h>

// Opens a file whose path is UTF-8, hiding the Win32 vs POSIX
// difference (as platform_dir.h does). On Windows, fopen would read the path in the ANSI
// code page, so this converts to UTF-16 and calls _wfopen; elsewhere it is
// plain fopen. Returns NULL on failure (including an invalid UTF-8 path on
// Windows). `mode` must be ASCII.
FILE *platform_fopen_utf8(const char *path, const char *mode);

// Length of a UTF-8 byte order mark (EF BB BF) at the start of `data`, or 0.
// Source files (the main script, load-file and so imported modules) skip one
// leading BOM, since Windows tools such as Notepad and PowerShell's `>` write
// it; strings given to `read` and -c code are not source files and keep it.
size_t source_bom_length(const char *data, size_t length);
