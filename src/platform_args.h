#pragma once

// The process's command-line arguments as UTF-8, hiding the Win32 vs POSIX
// difference (as platform_file.h does). On Windows, main's argv arrives in the
// ANSI code page, which mangles non-ASCII text, so this re-reads the command
// line as UTF-16 and converts it. Elsewhere it returns argv itself (bytes are
// passed through untouched).
//
// Returns an array of `*argc` strings plus a NULL terminator. The array lives
// for the rest of the process; do not free it. If the Windows conversion
// fails it falls back to the original argv.
char **platform_utf8_argv(int *argc, char **argv);
