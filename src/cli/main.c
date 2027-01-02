#define _POSIX_C_SOURCE 200809L
#include "cli/main.h"
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <replxx.h>
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "types/repr.h"
#include "builtins/module.h"
#include "gc/gc.h"
#include "panic/panic.h"
#include "types/srcpos.h"
#include "types/list.h"
#include "cli/cli.h"
#include "cli/program_args.h"
#include "platform/platform_args.h"
#include "platform/platform_console.h"
#include "platform/platform_file.h"
#include "doc/doc.h"

// Evaluate one REPL expression and print its result; false if it panicked.
// A panic abandons the
// expression and returns to the prompt. The session survives: definitions
// made before the panic are kept, and the caller's next gc_collect sweeps
// whatever the aborted evaluation allocated. (setjmp lives in this small
// function so its frame holds no locals that change after setjmp.)
static bool repl_eval(GC *gc, Closure *global, Value *ast) {
    PanicHandler handler;
    panic_push(&handler, gc);
    if (setjmp(handler.env) != 0) {
        panic_report();
        return false;
    }

    Value *result = eval_top_level(gc, global, ast);
    // Printing stays under the handler: repr of a deeply nested value can
    // hit the stack guard (stack_guard.h) and panic.
    if (result == NULL) {
        printf("Evaluation error\n");
    } else {
        printf("%s\n", utstring_body(repr(gc, result)));
    }
    panic_pop(&handler);
    return result != NULL;
}

// Drop a byte order mark from the first line of piped input, as from a file (#468).
static void skip_bom(UT_string *line) {
    size_t bom = source_bom_length(utstring_body(line), utstring_len(line));
    line->i -= bom;
    memmove(line->d, line->d + bom, line->i + 1);  // with the closing NUL
}

// The continuation prompt for an entry still open after `length` bytes at
// `text`: "..." then two spaces per open list, so the cursor starts where a
// body would be indented. Written into `buf` (size `cap`).
static void continuation_prompt(char *buf, size_t cap, const char *text, size_t length) {
    size_t indent = 2 * parse_open_depth(text, length);
    if (indent > 40) indent = 40;  // don't push the cursor off a narrow terminal
    snprintf(buf, cap, "... %*s", (int)indent, "");
}

// What an entry's text amounts to once the user stops typing lines.
typedef enum EntryState {
    ENTRY_BLANK,       // only whitespace and comments: nothing to evaluate
    ENTRY_INCOMPLETE,  // ends inside a form: read another line
    ENTRY_INVALID,     // has a syntax error that more text can't fix
    ENTRY_READY        // every form is complete
} EntryState;

// Text typed or piped into the REPL: what it is called in errors, and the
// line its first byte is on.
typedef struct EntrySource {
    uint16_t id;
    size_t line;
} EntrySource;

static void entry_source_init(ParseSource *src, EntrySource from, const char *text, size_t length) {
    parse_source_init(src, text, length);
    src->source_id = from.id;
    src->line = src->first_line = from.line;
}

// Classify the entry without evaluating it. What is wrong with an invalid or
// incomplete one is left in panic_diagnostic(), for panic_report. The forms
// parsed here are garbage for the next collection.
static EntryState classify_entry(GC *gc, EntrySource from, const char *text, size_t length) {
    ParseSource src;
    entry_source_init(&src, from, text, length);
    bool any = false;
    for (;;) {
        ParseStatus status;
        parse_next(gc, &src, &status, panic_diagnostic());
        if (status == PARSE_EOF) return any ? ENTRY_READY : ENTRY_BLANK;
        if (status == PARSE_INCOMPLETE) return ENTRY_INCOMPLETE;
        if (status == PARSE_ERROR || status == PARSE_TOO_DEEP) return ENTRY_INVALID;
        any = true;
    }
}

// Every form of `src`, in order, or NULL if any of it doesn't parse (why is in
// panic_diagnostic()).
static Value *parse_all(GC *gc, ParseSource *src) {
    Value *forms = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, forms);
    for (;;) {
        ParseStatus status;
        Value *ast = parse_next(gc, src, &status, panic_diagnostic());
        if (status == PARSE_EOF) break;
        if (status != PARSE_OK) {
            gc_root_restore(gc, roots);
            return NULL;
        }
        forms = gc_alloc_cons_value(gc, ast, forms);
    }
    forms = list_reverse(gc, forms);
    gc_root_restore(gc, roots);
    return forms;
}

// Evaluate every form of a complete entry, printing each result. Its
// literal imports go first (module_hoist_imports: each entry is a unit). A
// panic abandons the rest of the entry, as it would in a file, and gives false.
static bool eval_entry(GC *gc, Closure *global, EntrySource from, const char *text, size_t length) {
    // Its own source, so that a function defined here still shows its line later
    from.id = srcpos_add_source(srcpos_source_name(from.id), text, length, from.line);
    ParseSource src;
    entry_source_init(&src, from, text, length);
    Value *forms = parse_all(gc, &src);
    if (forms == NULL) return false;  // classify_entry let only complete entries through
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, forms);
    forms = module_hoist_imports(gc, global, forms);
    bool ok = true;
    for (; ok && !is_nil(forms); forms = list_tail(forms)) {
        ok = repl_eval(gc, global, list_head(forms));
    }
    gc_root_restore(gc, roots);
    return ok;
}

typedef enum ReadResult {
    READ_LINE,       // `line` holds one
    READ_ABANDONED,  // Ctrl-C at the prompt: drop the entry
    READ_END,        // the end of the input, or Ctrl-D at the prompt
    READ_FAILED      // piped input can't be read
} ReadResult;

// Read a line typed at the prompt.
static ReadResult read_typed_line(Replxx *replxx, const char *prompt, UT_string *line) {
    // Ctrl-C makes replxx_input return NULL with errno EAGAIN; Ctrl-D returns
    // NULL with errno untouched.
    errno = 0;
    const char *typed = replxx_input(replxx, prompt);
    if (typed == NULL) return errno == EAGAIN ? READ_ABANDONED : READ_END;
    // replxx hands back a C string; a terminal line can't carry a NUL
    utstring_bincpy(line, typed, strlen(typed));
    return READ_LINE;
}

// Read a line of piped input, which may hold any byte. The last one needs no
// line break (#452). `after_cr` is kept between calls, starting out false.
static ReadResult read_piped_line(UT_string *line, bool *after_cr) {
    // Whoever feeds us may be waiting for the last answer before it goes on
    fflush(stdout);
    for (;;) {
        int c = getc(stdin);
        if (c == EOF && ferror(stdin)) return READ_FAILED;  // `line` may be cut short
        if (c == EOF) return utstring_len(line) > 0 ? READ_LINE : READ_END;
        // A line ends at LF, CR or CRLF, as the parser counts them. CR ends it
        // at once: waiting to see whether LF follows could wait forever.
        bool second_half = c == '\n' && *after_cr;
        *after_cr = c == '\r';
        if (second_half) continue;
        if (c == '\n' || c == '\r') return READ_LINE;
        char byte = (char)c;
        // Doubled, since utstring grows by what is asked for: two bytes here
        if (line->n - line->i < 2) utstring_reserve(line, line->n);
        utstring_bincpy(line, &byte, 1);
    }
}

// Read, evaluate and print until the input ends, or, if it is piped, until the
// first error. Returns the exit status.
static int repl(GC *gc, Closure *global) {
    bool typed = platform_input_is_terminal();
    int status = 0;
    // Piped input is a program, so it stops and fails at an error like one in a
    // file (#456 Q1). At the prompt, the user sees the error and goes on.
#ifdef LYRA_REPL_KEEPS_GOING  // the tests' build of this loop (CMakeLists.txt)
    bool keeps_going = true;
#else
    bool keeps_going = typed;
#endif

    Replxx *replxx = NULL;
    if (typed) {
        replxx = replxx_init();
        replxx_set_max_history_size(replxx, 800);
        printf("Welcome to Lyra REPL. Press Ctrl+D to exit.\n");
    } else {
        platform_input_use_binary();
    }

    // Typed entries each start at line 1. Piped input is one text, so its
    // lines are counted through.
    EntrySource from = {srcpos_source_id(typed ? "<repl>" : "<stdin>"), 1};
    size_t lines_read = 0;
    bool after_cr = false;

    // The entry being read: lines joined with '\n'. Nothing is evaluated
    // until the whole entry balances (#105).
    UT_string *entry, *line;
    utstring_new(entry);
    utstring_new(line);

    for (;;) {
        ReadResult result;
        utstring_clear(line);
        if (typed) {
            char continuation[64];
            const char *prompt = "> ";
            if (utstring_len(entry) > 0) {
                continuation_prompt(continuation, sizeof continuation, utstring_body(entry), utstring_len(entry));
                prompt = continuation;
            }
            result = read_typed_line(replxx, prompt, line);
        } else {
            result = read_piped_line(line, &after_cr);
        }
        if (result == READ_ABANDONED) {
            utstring_clear(entry);
            printf("\n");
            continue;
        }
        if (result == READ_FAILED) {
            fflush(stdout);
            fprintf(stderr, "Error: Could not read standard input\n");
            status = PANIC_DEFAULT_STATUS;
            break;
        }
        if (result == READ_END) {
            // Mid-entry, the open form is a syntax error, as at the end of a file
            if (utstring_len(entry) > 0) {
                panic_report();  // from classify_entry
                if (!typed) status = PANIC_DEFAULT_STATUS;
            }
            break;
        }

        lines_read++;
        if (!typed && lines_read == 1) skip_bom(line);
        if (!typed && utstring_len(entry) == 0) from.line = lines_read;

        // Skip empty lines; a blank line inside an entry is kept (it may sit
        // inside a string)
        if (utstring_len(line) == 0 && utstring_len(entry) == 0) continue;

        if (utstring_len(entry) > 0) utstring_bincpy(entry, "\n", 1);
        utstring_concat(entry, line);
        const char *text = utstring_body(entry);
        size_t length = utstring_len(entry);

        EntryState state = classify_entry(gc, from, text, length);
        if (state == ENTRY_INCOMPLETE) continue;

        // The entry is finished one way or another. History keeps it whole;
        // an abandoned or unfinished entry never gets here, so it isn't kept.
        if (typed && state != ENTRY_BLANK) replxx_history_add(replxx, text);
        bool ok = true;
        int failure = PANIC_DEFAULT_STATUS;
        if (state == ENTRY_INVALID) {
            panic_report();
            ok = false;
        } else if (state == ENTRY_READY) {
            ok = eval_entry(gc, global, from, text, length);
            failure = panic_exit_status();
        }
        if (!ok && !keeps_going) {
            status = failure;
            break;
        }
        utstring_clear(entry);

        // Run garbage collection after each REPL entry
        gc_collect(gc, global);
    }

    utstring_free(entry);
    utstring_free(line);
    printf("\n");
    if (replxx) replxx_end(replxx);
    return status;
}

// Parse and evaluate every expression in the `length` bytes at `source`.
// Nothing is echoed: a program prints only what it prints itself (#172; the
// REPL is the one place values are echoed). Any failure, a syntax error
// included, is a panic, for run_source. `context` (NULL for `-c` code) is the
// path of the source's file, and means the source is the program's entry
// file: its content decides whether it is a module, whose `main` is then
// called, or a script (module.h, #122). `owned`
// (may be NULL) is freed before exiting or returning.
static void eval_source(GC *gc, Closure *global, const char *source, size_t length,
                        const char *context, char *owned) {
    ParseSource src;
    parse_source_init(&src, source, length);
    src.source_id = srcpos_add_source(context ? context : "<command>", source, length, 1);
    // The whole source is parsed first: a syntax error anywhere stops it
    // before any of it runs (#122 Q26), and its literal imports are resolved
    // before anything else (module_hoist_imports, Q25).
    Value *forms = parse_all(gc, &src);
    if (forms == NULL) lyra_panic_unreadable(NULL);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, forms);
    forms = module_hoist_imports(gc, global, forms);
    // A file or `-c` code defines each name once; only the REPL may
    // redefine (#121)
    module_track_definitions(gc, global);
    module_declare_file(gc, global, forms);  // each definition covers the whole file (#400)
    bool is_module = true;  // until a top-level form isn't a definition
    for (; !is_nil(forms); forms = list_tail(forms)) {
        Value *ast = list_head(forms);
        if (context) {
            if (!module_eval_entry_form(gc, global, ast)) is_module = false;
        } else if (eval_top_level(gc, global, ast) == NULL) {
            fprintf(stderr, "Evaluation error\n");  // -c code (a file goes the other way)
            free(owned);
            lyra_exit(1);
        }
    }
    gc_root_restore(gc, roots);

    // Before freeing `owned`: a panic in `main` frees it in run_source
    if (context) {
        module_finish_entry(gc, global, is_module);
    }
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

    // Its imports are relative to it (#122)
    module_set_entry_file(gc, global, filename);

    // Skip a leading UTF-8 BOM so positions start at the first real character.
    size_t bom = source_bom_length(string, length);
    run_source(gc, global, string + bom, length - bom, filename, string);
}

void print_help(const char *program_name) {
    printf("Usage: %s [options] [--] [file [args...]]\n", program_name);
    printf("       %s [options] -c CODE [args...]\n", program_name);
    printf("       %s doc NAME | --all | --markdown DIR\n", program_name);
    printf("\n");
    printf("Options (before the file):\n");
    printf("  -c CODE    Execute CODE and exit\n");
    printf("  -h         Show this help message\n");
    printf("  --         End of options (for a file name starting with '-')\n");
    printf("\n");
    printf("Everything after FILE (or after -c CODE) is passed to the program;\n");
    printf("a program reads it with (command-line-args).\n");
    printf("\n");
    printf("Documentation:\n");
    printf("  doc NAME            Show NAME's kind, parameter list and description\n");
    printf("  doc --all           List every built-in name with a one-line summary\n");
    printf("  doc --markdown DIR  Write the Markdown reference into DIR (must exist)\n");
    printf("In the REPL, (doc name) shows the same as doc NAME.\n");
    printf("\n");
    printf("If no file or code is given:\n");
    printf("  %s         Start interactive REPL\n", program_name);
    printf("  %s FILE    Execute FILE and exit\n", program_name);
    printf("\n");
}

// lyra doc ...: returns the process exit status.
static int run_doc(Closure *global, const CliOptions *cli) {
    switch (cli->doc_action) {
        case CLI_DOC_ALL:
            doc_print_all(stdout, global);
            return 0;
        case CLI_DOC_MARKDOWN:
            return doc_write_markdown(global, cli->doc_arg) ? 0 : 1;
        case CLI_DOC_NAME:
            if (doc_print(stdout, global, cli->doc_arg)) return 0;
            doc_print_not_found(stderr, global, cli->doc_arg);
            return 1;
    }
    return 1;
}

void run_command(GC *gc, Closure *global, const char *code) {
    // argv strings can't contain NUL, so strlen is the whole argument
    run_source(gc, global, code, strlen(code), NULL, NULL);
}

int main(int argc, char **argv) {
    // Windows consoles decode output with a legacy code page; ask for UTF-8.
    platform_console_use_utf8();
    // An abort (out of memory) must end the process, not wait for a click.
    platform_no_abort_dialog();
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
        cli_free(&cli);  // `lyra doc` sets program args even on a usage error
        return 1;
    }

    program_args_set(cli.program_argc, cli.program_args);

    GC gc;
    gc_init(&gc);
    // The program's own frame, under the prelude's root (#286): user
    // definitions shadow prelude names without the prelude seeing them
    Closure *global = module_new_program(&gc);
    GC_ROOT(&gc, global);  // for the whole run, and the prelude's root with it

    int status = 0;
    if (cli.mode == CLI_DOC) {
        status = run_doc(global, &cli);
    } else if (cli.mode == CLI_COMMAND) {
        // Command mode: lyra -c "code" [args...]
        run_command(&gc, global, cli.source);
    } else if (cli.mode == CLI_FILE) {
        // File mode: lyra file.lyra [args...]
        run_file(&gc, global, cli.source);
    } else {
        // REPL mode: lyra
        status = repl(&gc, global);
    }

    // Clean up all GC-managed memory before exit
    gc_free_all(&gc);
    cli_free(&cli);

    return status;
}
