// The declaration comes from panic/oom.h, which every file is compiled with.
#include <stdio.h>
#include <stdlib.h>

_Noreturn void lyra_out_of_memory(const char *doing) {
    fputs("lyra: out of memory ", stderr);
    fputs(doing, stderr);
    fputc('\n', stderr);
    abort();
}
