// Output, panics, the process and files: `string`, `print`, `write`, `panic`,
// `exit`, `load-file`, `read-file`, `write-file`, `list-directory`.

#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/boolean.h"
#include "types/int.h"
#include "types/string.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "platform/platform_dir.h"
#include "platform/platform_file.h"
#include "panic/panic.h"
#include "cli/program_args.h"

// The C string the OS needs for a path argument (already checked to be a
// string). A NUL byte can't be represented in a path, and truncating at it
// could name a different file, so it panics: it's always a programmer error.
static const char *path_arg(const char *name, Value *path) {
    UT_string *s = path->data.as_string;
    if (memchr(utstring_body(s), 0, utstring_len(s))) {
        lyra_panic("%s: a path cannot contain a NUL byte", name);
    }
    return utstring_body(s);
}

Value *intrinsic_load_file(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (load-file "path.lisp")
    expect_arity("load-file", args, 1);

    Value *filename_val = list_index(args, 0);
    if (filename_val->type != TYPE_STRING) {
        panic_expected(gc, "load-file", "a string filename", filename_val);
    }

    const char *filename = path_arg("load-file", filename_val);

    // Open the file
    FILE *file = platform_fopen_utf8(filename, "rb");
    if (!file) {
        // TODO: result
        printf("load-file: could not open file '%s'\n", filename);
        return NIL;
    }

    // Get file size
    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    // Read file contents
    char *buffer = malloc(file_size + 1);
    if (!buffer) {
        fclose(file);
        // TODO: result (or panic? out-of-memory is arguably unrecoverable)
        printf("load-file: memory allocation failed\n");
        return NIL;
    }

    size_t read_size = fread(buffer, 1, file_size, file);
    fclose(file);

    // Create a GC-managed string with every byte read: a NUL in the file is
    // kept (%eval-string then reports it as a syntax error), not a truncation.
    UT_string *contents = gc_alloc_string(gc);
    // load-file loads source, so one leading UTF-8 BOM is skipped (read-file
    // returns the raw bytes).
    size_t bom = source_bom_length(buffer, read_size);
    utstring_bincpy(contents, buffer + bom, read_size - bom);
    free(buffer);

    return make_string(gc, contents);
}

// Whole-file I/O. Provisional: contents and paths are assumed to be UTF-8 with
// no validation, files are opened in binary mode so bytes round-trip exactly,
// and any failure returns nil (unambiguous, since contents are always a
// string). Expected to be replaced by a streaming API.
Value *intrinsic_read_file(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (read-file "path") => contents as a string, or nil on failure
    expect_arity("read-file", args, 1);
    Value *path_val = list_head(args);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "read-file", "a string path", path_val);
    }

    FILE *file = platform_fopen_utf8(path_arg("read-file", path_val), "rb");
    if (!file) {
        return NIL;
    }

    // Read until EOF rather than trusting ftell, which is meaningless on
    // non-regular files (pipes, devices).
    size_t capacity = 4096;
    size_t length = 0;
    char *buffer = malloc(capacity);
    bool ok = buffer != NULL;
    while (ok) {
        if (length == capacity) {
            char *grown = realloc(buffer, capacity * 2);
            if (!grown) {
                ok = false;
                break;
            }
            buffer = grown;
            capacity *= 2;
        }
        size_t n = fread(buffer + length, 1, capacity - length, file);
        length += n;
        if (n == 0) {
            break;
        }
    }
    if (ferror(file)) {
        ok = false;
    }
    fclose(file);
    if (!ok) {
        free(buffer);
        return NIL;
    }

    // bincpy keeps the length, so embedded NUL bytes survive in the string.
    UT_string *contents = gc_alloc_string(gc);
    utstring_bincpy(contents, buffer, length);
    free(buffer);
    return make_string(gc, contents);
}

Value *intrinsic_write_file(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    // (write-file "path" "contents") => true on success, nil on failure
    expect_arity("write-file", args, 2);
    Value *path_val = list_index(args, 0);
    Value *contents_val = list_index(args, 1);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "write-file", "a string path", path_val);
    }
    if (contents_val->type != TYPE_STRING) {
        panic_expected(gc, "write-file", "a string to write", contents_val);
    }

    FILE *file = platform_fopen_utf8(path_arg("write-file", path_val), "wb");
    if (!file) {
        return NIL;
    }
    UT_string *contents = contents_val->data.as_string;
    size_t len = utstring_len(contents);
    bool ok = fwrite(utstring_body(contents), 1, len, file) == len;
    if (fclose(file) != 0) {
        ok = false;
    }
    return ok ? TRUE : NIL;
}

// Appends the string form of one `string` argument to `out` (#173): a string
// as is, a symbol's name, an int in decimal, and everything else (floats, booleans,
// nil, lists, dicts, sets, functions, ...) with the same text `repr` gives it.
// Nothing here allocates on the GC heap, so `out` needs no root, and no value
// is refused: `string` and `print` accept every type.
static void append_string_form(UT_string *out, Value *arg) {
    switch (arg->type) {
        case TYPE_STRING:
            utstring_concat(out, arg->data.as_string);
            break;
        case TYPE_SYMBOL:
            utstring_printf(out, "%s", utstring_body(arg->data.as_symbol));
            break;
        case TYPE_INT:
            utstring_printf(out, "%" PRId64, arg->data.as_int);
            break;
        default:
            repr_append(arg, out);
            break;
    }
}

Value *intrinsic_string(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Each argument is converted by the same rules and the results are
    // concatenated:
    // (string) => ""
    // (string 'foo) => "foo"   - symbol to string
    // (string 42) => "42"       - int to string
    // (string "n=" 42 " sym=" 'x) => "n=42 sym=x"
    // (string 1.5 true '(1 "a")) => "1.5true(1 \"a\")"
    UT_string *result = gc_alloc_string(gc);
    for (; !is_nil(args); args = list_tail(args)) {
        append_string_form(result, list_head(args));
    }
    return make_string(gc, result);
}

static FILE *print_stream = NULL;

void intrinsic_set_print_stream(FILE *stream) {
    print_stream = stream;
}

FILE *intrinsic_print_stream(void) {
    return print_stream ? print_stream : stdout;
}

// Shared by print/write: concatenates the args (no separator) to the output
// stream, optionally followed by a newline. A non-string arg is converted with
// `string`'s rules (#173), so everything is built before anything is written.
// A future file-handle variant of write can peel a handle off the front of args here.
static Value *write_strings(GC *gc, Value *args, bool newline) {
    UT_string *text = gc_alloc_string(gc);
    for (Value *p = args; !is_nil(p); p = list_tail(p)) {
        append_string_form(text, list_head(p));
    }
    if (newline) utstring_bincpy(text, "\n", 1);

    FILE *out = print_stream ? print_stream : stdout;
    fwrite(utstring_body(text), 1, utstring_len(text), out);
    fflush(out);
    return NIL;
}

// (print x ...) - like write, plus a trailing newline
Value *intrinsic_print(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return write_strings(gc, args, true);
}

// (write x ...) - no trailing newline
Value *intrinsic_write(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return write_strings(gc, args, false);
}

// (panic "a" "b" ...) - abort evaluation with the concatenated message.
// Like print/write, each argument is converted with `string`'s rules (#193),
// so no argument is refused. The message is the only GC allocation made
// before the panic, and nothing else allocates while it is built, so it
// needs no root.
static UT_string *panic_message_from_args(GC *gc, Value *args) {
    UT_string *message = gc_alloc_string(gc);
    for (Value *p = args; !is_nil(p); p = list_tail(p)) {
        append_string_form(message, list_head(p));
    }
    return message;
}

Value *intrinsic_panic(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    UT_string *message = panic_message_from_args(gc, args);
    lyra_panic_bytes(PANIC_DEFAULT_STATUS, utstring_body(message), utstring_len(message));
}

// (panic-with-status status "a" "b" ...) - like panic, but when the panic
// ends the process (file / -c mode) it exits with `status`, an int in
// 1..255. In the REPL it behaves exactly like panic: the status is ignored.
Value *intrinsic_panic_with_status(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    if (is_nil(args)) {
        lyra_panic("panic-with-status expects at least 1 argument, but got 0");
    }
    Value *status = list_head(args);
    if (status->type != TYPE_INT) {
        panic_expected(gc, "panic-with-status", "an int exit status", status);
    }
    if (status->data.as_int < 1 || status->data.as_int > 255) {
        lyra_panic("panic-with-status exit status must be between 1 and 255, got %" PRId64,
                   status->data.as_int);
    }
    UT_string *message = panic_message_from_args(gc, list_tail(args));
    lyra_panic_bytes((int)status->data.as_int, utstring_body(message), utstring_len(message));
}

// (command-line-args) - a fresh list of strings: the script path ("-c" for
// -c code, "" in the REPL), then the program's arguments.
Value *intrinsic_command_line_args(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    expect_arity("command-line-args", args, 0);
    Value *list = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, list);  // held across each argument's allocations
    for (int i = program_args_count() - 1; i >= 0; i--) {
        const char *arg = program_args_get(i);
        UT_string *s = gc_alloc_string(gc);
        utstring_bincpy(s, arg, strlen(arg));
        list = list_append(gc, make_string(gc, s), list);
    }
    gc_root_restore(gc, roots);
    return list;
}

// (exit) / (exit code) - flush stdout and stderr and end the process with
// `code`, an int defaulting to 0. In the REPL this ends the session.
Value *intrinsic_exit(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    int n = list_length(args);
    if (n > 1) {
        lyra_panic("exit expects at most 1 argument, but got %d", n);
    }
    int status = 0;
    if (n == 1) {
        Value *code = list_head(args);
        if (code->type != TYPE_INT) {
            lyra_panic("exit expects an int exit code, but got %s", utstring_body(repr(gc, code)));
        }
        // The C exit status is an int: cutting a wider one down to it could
        // turn a failure into a 0. #396 may narrow this to 0-255.
        if (code->data.as_int < INT_MIN || code->data.as_int > INT_MAX) {
            lyra_panic("exit status must be between %d and %d, got %" PRId64,
                       INT_MIN, INT_MAX, code->data.as_int);
        }
        status = (int)code->data.as_int;
    }
    lyra_exit(status);
}

Value *intrinsic_list_directory(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (list-directory "path") => list of filenames in directory

    expect_arity("list-directory", args, 1);

    Value *path_val = list_index(args, 0);
    if (path_val->type != TYPE_STRING) {
        panic_expected(gc, "list-directory", "a string path", path_val);
    }

    const char *path = path_arg("list-directory", path_val);

    char **entries = platform_list_directory(path);
    if (!entries) {
        // TODO: result
        printf("list-directory: could not open directory '%s'\n", path);
        return NIL;
    }

    Value *result = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    for (char **entry = entries; *entry != NULL; entry++) {
        UT_string *filename = gc_alloc_string(gc);
        utstring_printf(filename, "%s", *entry);
        Value *filename_val = make_string(gc, filename);

        list_push(gc, filename_val, &result);
    }
    platform_free_directory_listing(entries);

    gc_root_restore(gc, roots);
    return list_reverse(gc, result);
}
