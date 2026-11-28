#pragma once

// Lists the entries of a directory (excluding "." and ".."), hiding the
// Win32 vs POSIX difference behind a plain C API.
//
// Returns a NULL-terminated, heap-allocated array of heap-allocated filename
// strings, or NULL if the directory could not be opened. Free with
// platform_free_directory_listing().
char **platform_list_directory(const char *path);
void platform_free_directory_listing(char **entries);
