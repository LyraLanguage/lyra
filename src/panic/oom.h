#ifndef LYRA_OOM_H
#define LYRA_OOM_H

/*
 * Out of memory. utstring, utarray and uthash each have a hook for a failed
 * allocation, and their defaults exit(-1) without a word (#394). The hooks are
 * defined here, and CMakeLists.txt force-includes this header ahead of every
 * file that builds against lyra_core, so no include order can bypass it: never
 * include it by hand. Being in front of everything, it must include nothing
 * (a system header here would come before a file's feature-test macros).
 */

// Print "lyra: out of memory <doing>" on stderr and abort. Never allocates.
// C++ is handled too: limiting the force-include to C with $<COMPILE_LANGUAGE>
// would drop it from main.c, since Visual Studio takes the `lyra` target's
// language from its linker (CXX).
#ifdef __cplusplus
extern "C" [[noreturn]] void lyra_out_of_memory(const char *doing);
#else
_Noreturn void lyra_out_of_memory(const char *doing);
#endif

#define utstring_oom() lyra_out_of_memory("growing a string")
#define utarray_oom() lyra_out_of_memory("growing an array")
#define uthash_fatal(msg) lyra_out_of_memory("growing a hash table")

#endif // LYRA_OOM_H
