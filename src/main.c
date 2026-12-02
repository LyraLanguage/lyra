#define _POSIX_C_SOURCE 200809L
#include "main.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <replxx.h>
#include "eval.h"
#include "parser.h"
#include "repr.h"
#include "prelude.h"
#include "gc.h"
#include "panic.h"
#include "types/list.h"
#include "cli.h"
#include "program_args.h"
#include "platform_args.h"
#include "platform_file.h"

#ifdef _WIN32
#include <io.h>
#define isatty _isatty
#define STDIN_FILENO _fileno(stdin)
#else
#include <unistd.h>
#endif

// Evaluate one REPL expression and print its result. A panic abandons the
// expression and returns to the prompt. The session survives: definitions
// made before the panic are kept, and the caller's next gc_collect sweeps
// whatever the aborted evaluation allocated. (setjmp lives in this small
// function so its frame holds no locals that change after setjmp.)
static void repl_eval(GC *gc, Closure *global, Value *ast) {
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) != 0) {
        panic_report();
        return;
    }

    Value *result = eval_s_expr(gc, global, ast);
    // Printing stays under the handler: repr of a deeply nested value can
    // hit the stack guard (stack_guard.h) and panic.
    if (result == NULL) {
        printf("Evaluation error\n");
    } else {
        printf("%s\n", utstring_body(repr(gc, result)));
    }
    panic_pop(&handler);
}

void repl(GC *gc, Closure *global) {
    int is_tty = isatty(STDIN_FILENO);

    Replxx *replxx = replxx_init();
    replxx_set_max_history_size(replxx, 800);

    if (is_tty) {
        printf("Welcome to Lyra REPL. Press Ctrl+D to exit.\n");
    }

    const char *line;
    while ((line = replxx_input(replxx, "> ")) != NULL) {
        // Skip empty lines
        if (line[0] == '\0') continue;

        // Add to history
        replxx_history_add(replxx, line);

        // replxx hands back a C string; a terminal line can't carry a NUL
        Value *ast = parse(gc, line);
        if (ast == NULL) {
            printf("Parse error\n");
            continue;
        }

        repl_eval(gc, global, ast);

        // Run garbage collection after each REPL expression
        gc_collect(gc, global);
    }

    printf("\n");
    replxx_end(replxx);
}

// Parse and evaluate every expression in the `length` bytes at `source`,
// printing only the final result. Any failure (parse error, evaluation error,
// panic) is reported on stderr and exits with status 1. `context` (may be
// NULL) names the source in parse/evaluation error messages. `owned` (may be
// NULL) is freed before exiting or returning.
static void eval_source(GC *gc, Closure *global, const char *source, size_t length,
                        const char *context, char *owned) {
    ParseSource src;
    parse_source_init(&src, source, length);
    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);  // held across the next form's parse and evaluation

    for (;;) {
        ParseStatus status;
        Value *ast = parse_next(gc, &src, &status, false);

        if (status == PARSE_EOF) {
            break;  // only whitespace/comments left
        }
        if (status == PARSE_ERROR) {
            if (context) {
                fprintf(stderr, "Parse error in file '%s'\n", context);
            } else {
                fprintf(stderr, "Parse error\n");
            }
            free(owned);
            lyra_exit(1);
        }

        result = eval_s_expr(gc, global, ast);
        if (result == NULL) {
            if (context) {
                fprintf(stderr, "Evaluation error in file '%s'\n", context);
            } else {
                fprintf(stderr, "Evaluation error\n");
            }
            free(owned);
            lyra_exit(1);
        }
    }

    // Print only the final result
    printf("%s\n", utstring_body(repr(gc, result)));
    gc_root_restore(gc, roots);
    free(owned);

    // Run garbage collection after evaluation
    gc_collect(gc, global);
}

// eval_source under a panic handler: a panic is reported on stderr and
// exits with the panic's status (1 unless panic-with-status gave one).
static void run_source(GC *gc, Closure *global, const char *source, size_t length,
                       const char *context, char *owned) {
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) != 0) {
        panic_report();
        free(owned);
        lyra_exit(panic_exit_status());
    }
    eval_source(gc, global, source, length, context, owned);
    panic_pop(&handler);
}

void run_file(GC *gc, Closure *global, const char *filename) {
    FILE *f = platform_fopen_utf8(filename, "rb");
    if (f == NULL) {
        fprintf(stderr, "Error: Could not open file '%s'\n", filename);
        lyra_exit(1);
    }

    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);

    // The source is the bytes read, with an explicit length: a NUL in the
    // file is a syntax error, not the end of the program.
    char *string = malloc(fsize > 0 ? (size_t)fsize : 1);
    if (string == NULL) {
        fclose(f);
        fprintf(stderr, "Error: Could not read file '%s'\n", filename);
        lyra_exit(1);
    }
    size_t length = fsize > 0 ? fread(string, 1, (size_t)fsize, f) : 0;
    fclose(f);

    run_source(gc, global, string, length, filename, string);
}

void print_help(const char *program_name) {
    printf("Usage: %s [options] [--] [file [args...]]\n", program_name);
    printf("       %s [options] -c CODE [args...]\n", program_name);
    printf("\n");
    printf("Options (before the file):\n");
    printf("  -c CODE    Execute CODE and exit\n");
    printf("  -h         Show this help message\n");
    printf("  --         End of options (for a file name starting with '-')\n");
    printf("\n");
    printf("Everything after FILE (or after -c CODE) is passed to the program;\n");
    printf("a program reads it with (command-line-args).\n");
    printf("\n");
    printf("If no file or code is given:\n");
    printf("  %s         Start interactive REPL\n", program_name);
    printf("  %s FILE    Execute FILE and exit\n", program_name);
    printf("\n");
}

void run_command(GC *gc, Closure *global, const char *code) {
    // argv strings can't contain NUL, so strlen is the whole argument
    run_source(gc, global, code, strlen(code), NULL, NULL);
}

int main(int argc, char **argv) {
    // Windows hands main an ANSI-code-page argv; use the UTF-8 form instead.
    argv = platform_utf8_argv(&argc, argv);
    CliOptions cli = cli_parse(argc, argv);

    // Handle help and usage errors before initializing GC
    if (cli.mode == CLI_HELP) {
        print_help(argv[0]);
        return 0;
    }
    if (cli.mode == CLI_ERROR) {
        if (cli.error_arg) {
            fprintf(stderr, "Error: '%s': %s\n", cli.error_arg, cli.error);
        } else {
            fprintf(stderr, "Error: %s\n", cli.error);
        }
        return 1;
    }

    program_args_set(cli.program_argc, cli.program_args);

    GC gc;
    gc_init(&gc);
    Closure *global = make_closure(&gc, NULL);
    GC_ROOT(&gc, global);  // for the whole run
    prelude(&gc, global);

    if (cli.mode == CLI_COMMAND) {
        // Command mode: lyra -c "code" [args...]
        run_command(&gc, global, cli.source);
    } else if (cli.mode == CLI_FILE) {
        // File mode: lyra file.lyra [args...]
        run_file(&gc, global, cli.source);
    } else {
        // REPL mode: lyra
        repl(&gc, global);
    }

    // Clean up all GC-managed memory before exit
    gc_free_all(&gc);
    cli_free(&cli);

    return 0;
}
