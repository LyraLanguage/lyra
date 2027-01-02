// Modules: `import`, `export` and the file loader (#122).
//
// A module is one file. Loading it gives it a frame of its own, like
// `%make-eval-env`: a child frame M of the prelude's root P, which holds the
// module's own definitions. There is one P per interpreter, evaluated once,
// when the interpreter's program is made (module_new_program); every
// program, context and module is a child frame of it (#346). A module's
// functions close over M, so its free names resolve in the module, never in
// the importer (#122's t11/t12). Splitting M from P is what lets `export`
// tell "defined in this module" (an own binding of M, which an import also
// makes) from "seen through the prelude".
//
// Bookkeeping lives in hidden bindings whose keys no symbol can spell (see
// HIDDEN(KEY_FILE) below), so it costs the evaluator nothing and user code can
// neither read nor rebind it. None of it is on P, which is shared:
//   - On every top-level frame (make_definitions_frame): a marker.
//   - On a module's M: its file (normalized path, for messages and
//     positions), its id (canonical path, see module_id), its chain (the
//     (id file) pairs from the program's entry file down to it, for cycle
//     detection and reports), its program (an eval-env of the program's top
//     level, below; only a module has one, which is how M is told from a
//     program's frame) and its exports (the exported symbols, in order).
//   - On a program's top level (its own frame under P, from
//     module_new_program or module_new_context: the interpreter's program or
//     a `%make-eval-env` context; or a bare root closure, in tests): the entry
//     file and its id, if the program is one (main.c sets them), and the
//     registry of loaded modules, a list of (id M-env) entries. A context has
//     its own registry, so it loads its own instances.
//
// A module is registered only once it has loaded completely, and the import
// chain comes from the importer, so a panic halfway through a load leaves no
// trace: importing it again (at the REPL) starts over.
//
// See builtins/README.md, "Modules", for the rules.

#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "builtins/intrinsics_type.h"
#include "builtins/module.h"
#include "builtins/prelude.h"
#include "eval/eval.h"
#include "eval/call.h"
#include "eval/body.h"
#include "eval/closure.h"
#include "eval/names.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include "platform/platform_file.h"
#include "reader/parser.h"
#include "types/eval_env.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/string.h"
#include "types/symbol.h"
#include "types/boolean.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Binding keys no symbol can have: an interned symbol's key never contains
// a NUL, and an uninterned one's is `name NUL digits` (types/symbol.h), so a
// NUL followed by a letter is out of reach of user code (#268 review: a
// spellable `%modules` let `(define %modules 5)` crash the loader). The
// leading `%` keeps them out of `lyra doc` listings like other internals.
#define KEY_FILE "%\0module-file"
#define KEY_ID "%\0module-id"
#define KEY_CHAIN "%\0module-chain"
#define KEY_PROGRAM "%\0module-program"
#define KEY_TOP_LEVEL "%\0module-top-level"
#define KEY_EXPORTS "%\0module-exports"
#define KEY_REGISTRY "%\0modules"
#define KEY_EXPORTED "%\0module-exported"
#define KEY_FIRST_CODE "%\0module-first-code"
#define KEY_TRACKED "%\0module-tracked"
// Followed by a name's key: where a tracked top level first defined it
#define KEY_DEFINED "%\0module-defined:"
// The same for a type's name
#define KEY_DEFINED_TYPE "%\0module-defined-type:"
// Followed by a name's key: where a pattern first used it, not as a constructor
#define KEY_PATTERN "%\0module-pattern:"
// Followed by a type's name: its constructors, the newest type's at the REPL
#define KEY_TYPE "%\0module-type:"
// The types the file is known to define: a list of each one's constructors
#define KEY_TYPES "%\0module-types"
// The prelude's names the file's code mentions so far (module_mentions)
#define KEY_MENTIONED "%\0module-mentioned"
#define HIDDEN(key) key, sizeof(key) - 1

// The libraries a bare symbol names live in this directory, beside the
// program's entry file (the working directory for the REPL and `-c`).
#define LIBRARY_DIR "lib/"
#define MODULE_EXTENSION ".lyra"

static UT_string *key_of(GC *gc, const char *name, size_t length) {
    UT_string *key = gc_alloc_string(gc);
    utstring_bincpy(key, name, length);
    return key;
}

static Value *get_hidden(GC *gc, Closure *closure, const char *name, size_t length) {
    return get_own_var(closure, key_of(gc, name, length));
}

static void set_hidden(GC *gc, Closure *closure, const char *name, size_t length, Value *value) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, value);
    set_var(gc, closure, key_of(gc, name, length), value);
    gc_root_restore(gc, roots);
}

static Value *string_value(GC *gc, const char *text) {
    UT_string *s = gc_alloc_string(gc);
    utstring_printf(s, "%s", text);
    return make_string(gc, s);
}

static const char *string_body(Value *string) {
    return utstring_body(string->data.as_string);
}

// ---- Paths ----------------------------------------------------------------
// A path is normalized lexically for display (messages, panic positions):
// `/` separators (on Windows, `\` is converted), no `.` segments, and `..`
// folded into the segment before it where there is one. A relative path
// stays relative to the working directory. Which file it *is* is decided by
// module_id, from the canonical path.

static bool is_separator(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static bool is_absolute(const char *path) {
    if (is_separator(path[0])) return true;
#ifdef _WIN32
    if (((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')) && path[1] == ':') {
        return true;
    }
#endif
    return false;
}

// `rel` resolved against the directory `dir` ("" or ending in a separator),
// normalized. A GC string.
static Value *normalize_path(GC *gc, const char *dir, const char *rel) {
    size_t dir_len = is_absolute(rel) ? 0 : strlen(dir);
    size_t rel_len = strlen(rel);
    char *joined = malloc(dir_len + rel_len + 1);
    // One segment pointer per byte is always enough
    const char **segs = malloc(sizeof *segs * (dir_len + rel_len + 1));
    size_t *seg_lens = malloc(sizeof *seg_lens * (dir_len + rel_len + 1));
    char *out = malloc(dir_len + rel_len + 3);
    if (!joined || !segs || !seg_lens || !out) {
        free(joined); free(segs); free(seg_lens); free(out);
        lyra_panic("import: out of memory");
    }
    memcpy(joined, dir, dir_len);
    memcpy(joined + dir_len, rel, rel_len);
    joined[dir_len + rel_len] = '\0';

    // The root: "/", "C:" or "C:/" (Windows), or nothing. On Windows, two or
    // more leading separators start a UNC path (`//server/share`) or a
    // `\\?\` / `\\.\` device path; the root keeps both separators and the
    // segments that name it, and `..` never folds above them (#317).
    size_t o = 0;
    const char *p = joined;
    size_t root_segs = 0;  // leading segments `..` must not fold away
    size_t nsegs = 0;
#ifdef _WIN32
    if (is_absolute(p) && p[1] == ':') {
        out[o++] = p[0];
        out[o++] = ':';
        p += 2;
    }
    bool rooted = is_separator(*p);
    if (rooted && is_separator(p[1]) && o == 0) {
        while (is_separator(*p)) p++;
        if ((p[0] == '?' || p[0] == '.') && (is_separator(p[1]) || p[1] == '\0')) {
            // `\\?\C:\x`, `\\?\UNC\server\share\x`, `\\.\COM1`: the prefix, then
            // the volume (`C:`, or `UNC` with its server and share)
            out[o++] = '/'; out[o++] = '/'; out[o++] = p[0]; out[o++] = '/';
            p++;
            while (is_separator(*p)) p++;
            root_segs = (p[0] == 'U' || p[0] == 'u') && (p[1] == 'N' || p[1] == 'n') &&
                        (p[2] == 'C' || p[2] == 'c') && is_separator(p[3]) ? 3 : 1;
        } else {
            out[o++] = '/'; out[o++] = '/';
            root_segs = 2;  // server and share
        }
        for (size_t i = 0; i < root_segs; i++) {
            const char *start = p;
            while (*p && !is_separator(*p)) p++;
            if (p == start) { root_segs = i; break; }
            segs[nsegs] = start;
            seg_lens[nsegs] = (size_t)(p - start);
            nsegs++;
            while (is_separator(*p)) p++;
        }
    } else if (rooted) {
        out[o++] = '/';
    }
#else
    bool rooted = is_separator(*p);
    if (rooted) out[o++] = '/';
#endif

    while (*p) {
        while (is_separator(*p)) p++;
        const char *start = p;
        while (*p && !is_separator(*p)) p++;
        size_t len = (size_t)(p - start);
        if (len == 0 || (len == 1 && start[0] == '.')) continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            bool last_is_up = nsegs > 0 && seg_lens[nsegs - 1] == 2 && segs[nsegs - 1][0] == '.' &&
                              segs[nsegs - 1][1] == '.';
            if (nsegs > root_segs && !last_is_up) {
                nsegs--;
                continue;
            }
            if (rooted) continue;  // "/.." is "/"
        }
        segs[nsegs] = start;
        seg_lens[nsegs] = len;
        nsegs++;
    }
    for (size_t i = 0; i < nsegs; i++) {
        if (i > 0) out[o++] = '/';
        memcpy(out + o, segs[i], seg_lens[i]);
        o += seg_lens[i];
    }
    out[o] = '\0';

    UT_string *s = gc_alloc_string(gc);
    utstring_bincpy(s, out, o);
    free(joined); free(segs); free(seg_lens); free(out);
    return make_string(gc, s);
}

// The directory part of a normalized path, with its trailing '/' ("" if
// none), as a GC string.
static Value *dir_of(GC *gc, const char *path) {
    const char *slash = strrchr(path, '/');
    UT_string *s = gc_alloc_string(gc);
    if (slash != NULL) {
        utstring_bincpy(s, path, (size_t)(slash - path) + 1);
    }
#ifdef _WIN32
    else if (is_absolute(path)) {
        size_t drive = 2;  // "C:x.lyra"
        utstring_bincpy(s, path, drive);
    }
#endif
    return make_string(gc, s);
}

// A normalized path as the OS should open it (a malloc'd copy, NULL when out
// of memory). The loader shows a `\\?\` path as `//?/...`, but Windows reads
// `//?/` as an ordinary path and normalizes it (so it stays under MAX_PATH);
// only `\\?\` with backslashes is verbatim. So a leading `//?/` goes back to
// backslashes here, and only for paths the loader normalized: other file
// functions (`read-file`) pass user paths through untouched. Elsewhere a copy.
static char *os_path(const char *normalized) {
    size_t n = strlen(normalized);
    char *copy = malloc(n + 1);
    if (copy == NULL) return NULL;
    memcpy(copy, normalized, n + 1);
#ifdef _WIN32
    if (strncmp(copy, "//?/", 4) == 0) {
        for (char *c = copy; *c; c++) {
            if (*c == '/') *c = '\\';
        }
    }
#endif
    return copy;
}

// A module's identity, the registry key and what the cycle check compares:
// the file's canonical absolute path, so every spelling of one file (absolute
// or relative, `..`, a symlink, drive-letter or name case on Windows) is one
// module. A file that can't be resolved (it doesn't exist) falls back to its
// normalized path, and opening it then fails with that name.
static Value *module_id(GC *gc, Value *path) {
    char *os = os_path(string_body(path));
    char *canonical = os == NULL ? NULL : platform_canonical_path(os);
    free(os);
    if (canonical == NULL) return path;
    UT_string *s = gc_alloc_string(gc);
    utstring_printf(s, "%s", canonical);
    free(canonical);
    return make_string(gc, s);
}

void module_set_entry_file(GC *gc, Closure *root, const char *path) {
    Value *normalized = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, root);
    GC_ROOT(gc, normalized);
    normalized = normalize_path(gc, "", path);
    set_hidden(gc, root, HIDDEN(KEY_FILE), normalized);
    name_module_set_file(root, string_body(normalized));
    set_hidden(gc, root, HIDDEN(KEY_ID), module_id(gc, normalized));
    gc_root_restore(gc, roots);
}

size_t module_loaded_count(GC *gc, Closure *program) {
    Value *registry = get_hidden(gc, program, HIDDEN(KEY_REGISTRY));
    return registry == NULL ? 0 : (size_t)list_length(registry);
}

// ---- Where an import or export is ----------------------------------------

// What a file's top level knows about itself.
typedef struct TopLevel {
    Closure *defs;     // where its definitions (and imports) go
    Closure *program;  // the program root, which holds the registry
    Closure *meta;     // a module's M (== defs), or NULL at a program root
    Value *file;       // its normalized path (a string), or NULL (REPL, -c)
    Value *chain;      // the (id file) pairs from the entry file to it, outermost first
} TopLevel;

// Make the frame where the definitions of a file (or a program) go: a child
// of the prelude's root P, so the prelude never sees them (#286), marked as a
// top level. Nothing is written into P, which every program shares (#346).
static Closure *make_definitions_frame(GC *gc, Closure *root) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, root);
    Closure *defs = make_closure(gc, root);
    GC_ROOT(gc, defs);
    name_module_new(defs);
    set_hidden(gc, defs, HIDDEN(KEY_TOP_LEVEL), TRUE);
    gc_root_restore(gc, roots);
    return defs;
}

// Whether `closure` could be a top-level frame: a child of a root. A cheap
// test before looking for the hidden bindings.
static bool is_root_child(Closure *closure) {
    return closure->parent != NULL && closure->parent->parent == NULL;
}

// Whether `closure` is a module's top-level frame M, and if so M, which
// holds the module's bookkeeping. Only a module's M knows its program.
static Closure *module_meta_of(GC *gc, Closure *closure) {
    if (!is_root_child(closure) || get_hidden(gc, closure, HIDDEN(KEY_PROGRAM)) == NULL) return NULL;
    return closure;
}

// Whether `closure` is a program's top level, which holds the program's
// bookkeeping (entry file, registry): a program's own frame
// (module_new_program, module_new_context), or a bare root closure (the
// tests' global closure).
static bool is_program(GC *gc, Closure *closure) {
    if (closure->parent == NULL) return true;
    if (!is_root_child(closure)) return false;
    return get_hidden(gc, closure, HIDDEN(KEY_TOP_LEVEL)) != NULL &&
           get_hidden(gc, closure, HIDDEN(KEY_PROGRAM)) == NULL;
}

// The root of `closure`'s chain: the prelude's root P, for any closure of a
// program built by module_new_program (a bare root closure in tests).
static Closure *root_of(Closure *closure) {
    while (closure->parent != NULL) closure = closure->parent;
    return closure;
}

// Fill `top` for `closure`, or panic as `form` if it isn't a file's top
// level. The caller roots `top`'s values (they're reachable from `closure`,
// except `chain` at a program root, which is made here).
static void find_top_level(GC *gc, Closure *closure, const char *form, TopLevel *top) {
    Closure *meta = module_meta_of(gc, closure);
    top->defs = closure;
    top->meta = meta;
    if (meta != NULL) {
        top->program = get_hidden(gc, meta, HIDDEN(KEY_PROGRAM))->data.as_eval_env;
        top->file = get_hidden(gc, meta, HIDDEN(KEY_FILE));
        top->chain = get_hidden(gc, meta, HIDDEN(KEY_CHAIN));
        return;
    }
    if (!is_program(gc, closure)) {
        lyra_panic("%s is only allowed at the top level of a file, not inside a function or other scope",
                   form);
    }
    top->program = closure;
    top->file = get_hidden(gc, closure, HIDDEN(KEY_FILE));
    top->chain = NIL;
    if (top->file != NULL) {
        size_t roots = gc_root_depth(gc);
        Value *pair = gc_alloc_cons_value(gc, top->file, NIL);
        GC_ROOT(gc, pair);
        pair = gc_alloc_cons_value(gc, get_hidden(gc, closure, HIDDEN(KEY_ID)), pair);
        top->chain = gc_alloc_cons_value(gc, pair, NIL);
        gc_root_restore(gc, roots);
    }
}

// ---- Loading ----------------------------------------------------------------

static bool chain_contains(Value *chain, Value *id) {
    for (; !is_nil(chain); chain = list_tail(chain)) {
        if (values_equal(list_head(list_head(chain)), id)) return true;
    }
    return false;
}

// The registry entry (id M-env) for `id`, or NULL.
static Value *registry_find(GC *gc, Closure *program, Value *id) {
    Value *registry = get_hidden(gc, program, HIDDEN(KEY_REGISTRY));
    if (registry == NULL) return NULL;
    for (; !is_nil(registry); registry = list_tail(registry)) {
        Value *entry = list_head(registry);
        if (values_equal(list_head(entry), id)) return list_index(entry, 1);
    }
    return NULL;
}

LYRA_NORETURN static void panic_cycle(GC *gc, Value *chain, Value *id, Value *path) {
    UT_string *text = gc_alloc_string(gc);
    GC_ROOT(gc, text);  // the panic restores the shadow stack
    // Start the cycle where `id` first appears; what comes before it only
    // led there.
    while (!values_equal(list_head(list_head(chain)), id)) chain = list_tail(chain);
    for (; !is_nil(chain); chain = list_tail(chain)) {
        utstring_printf(text, "\"%s\" -> ", string_body(list_index(list_head(chain), 1)));
    }
    utstring_printf(text, "\"%s\"", string_body(path));
    lyra_panic("import: files can't import each other in a cycle: %s", utstring_body(text));
}

static Value *read_module_file(GC *gc, Value *path, const char *library) {
    PlatformFileKind kind = PLATFORM_FILE_REGULAR;
    char *os = os_path(string_body(path));
    FILE *file = os == NULL ? NULL : platform_fopen_regular_utf8(os, &kind);
    free(os);
    if (file == NULL) {
        if (kind != PLATFORM_FILE_REGULAR) {
            lyra_panic("import: \"%s\" is %s, not a file", string_body(path), platform_file_kind_noun(kind));
        }
        if (library != NULL) {
            lyra_panic("import: no library `%s` (looked for \"%s\")", library, string_body(path));
        }
        lyra_panic("import: could not open \"%s\"", string_body(path));
    }
    size_t capacity = 4096, length = 0;
    char *buffer = malloc(capacity);
    bool ok = buffer != NULL;
    while (ok) {
        if (length == capacity) {
            char *grown = realloc(buffer, capacity * 2);
            if (!grown) { ok = false; break; }
            buffer = grown;
            capacity *= 2;
        }
        size_t n = fread(buffer + length, 1, capacity - length, file);
        length += n;
        if (n == 0) break;
    }
    if (ferror(file)) ok = false;
    fclose(file);
    if (!ok) {
        free(buffer);
        lyra_panic("import: could not read \"%s\"", string_body(path));
    }
    UT_string *contents = gc_alloc_string(gc);
    size_t bom = source_bom_length(buffer, length);  // a leading UTF-8 BOM is skipped
    utstring_bincpy(contents, buffer + bom, length - bom);
    free(buffer);
    return make_string(gc, contents);
}

// Every form in `source` (a string named `path`), in order. Panics on a
// syntax error, at its position in the file. Running out of stack while
// parsing is the file's fault only if it nests deeply (parse_text_too_deep);
// otherwise the caller was already deep, and it is a stack overflow (#316).
static Value *read_module_forms(GC *gc, Value *source, Value *path) {
    UT_string *code = source->data.as_string;
    ParseSource src;
    parse_source_init(&src, utstring_body(code), utstring_len(code));
    src.source_id = srcpos_add_source(string_body(path), utstring_body(code), utstring_len(code), 1);
    Value *forms = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, source);
    GC_ROOT(gc, forms);
    for (;;) {
        ParseStatus status;
        Value *form = parse_next(gc, &src, &status, panic_diagnostic());
        if (status == PARSE_EOF) break;
        if (status == PARSE_TOO_DEEP && !parse_text_too_deep(&src)) stack_guard_overflow();
        if (status != PARSE_OK) lyra_panic_unreadable("imported");
        forms = gc_alloc_cons_value(gc, form, forms);
    }
    forms = list_reverse(gc, forms);
    gc_root_restore(gc, roots);
    return forms;
}

static bool is_special_form(Value *value, Intrinsic intrinsic) {
    return value != NULL && value->type == TYPE_MACRO && value->data.as_macro->type == INTRINSIC_MACRO &&
           value->data.as_macro->data.as_intrinsic == intrinsic;
}

// The value `form`'s head symbol is bound to in `closure`, or NULL.
static Value *head_binding(Closure *closure, Value *form) {
    if (form->type != TYPE_CONS || is_nil(form)) return NULL;
    Value *head = list_head(form);
    if (head->type != TYPE_SYMBOL) return NULL;
    return get_var(closure, head->data.as_symbol);
}

static bool is_import_form(Closure *closure, Value *form) {
    return is_special_form(head_binding(closure, form), &intrinsic_import);
}

// A file run directly that uses `export` must be a module (#122, Q19'
// (a)): `form`, a top-level non-definition, makes it a script, so that is
// an error, reported at `form`.
LYRA_NORETURN static void panic_export_in_script(GC *gc, Closure *closure, Value *form) {
    SrcLoc at = srcpos_of(form);
    if (at.pos != 0) srcpos_current = at;
    lyra_panic("export: a file that exports names is a module, which may contain only definitions, but got %s",
               code_of(gc, closure, form));
}

// The entry file's top-level non-definition `form` is about to run: the
// file is a script. Panics if it has exported names; otherwise remembers
// the first such form, for an `export` that comes later.
static void note_script_form(GC *gc, Closure *root, Value *form) {
    if (get_hidden(gc, root, HIDDEN(KEY_EXPORTED)) != NULL) panic_export_in_script(gc, root, form);
    if (get_hidden(gc, root, HIDDEN(KEY_FIRST_CODE)) == NULL) set_hidden(gc, root, HIDDEN(KEY_FIRST_CODE), form);
}

Value *module_hoist_imports(GC *gc, Closure *closure, Value *forms) {
    Value *imports = NIL, *others = NIL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, forms);
    GC_ROOT(gc, imports);
    GC_ROOT(gc, others);
    for (Value *rest = forms; !is_nil(rest); rest = list_tail(rest)) {
        Value *form = list_head(rest);
        if (is_import_form(closure, form)) {
            imports = gc_alloc_cons_value(gc, form, imports);
        } else {
            others = gc_alloc_cons_value(gc, form, others);
        }
    }
    // Both are reversed: put the others back in order, then push the
    // imports onto the front, last first
    others = list_reverse(gc, others);
    for (; !is_nil(imports); imports = list_tail(imports)) {
        others = gc_alloc_cons_value(gc, list_head(imports), others);
    }
    gc_root_restore(gc, roots);
    return others;
}

// Whether `form` is a call of a name whose definition hasn't run yet.
static bool is_undefined_yet(Closure *closure, Value *form) {
    if (form->type != TYPE_CONS || is_nil(form) || list_head(form)->type != TYPE_SYMBOL) return false;
    bool is_local;
    return get_var_binding(closure, list_head(form)->data.as_symbol, &is_local) == UNINITIALIZED;
}

// What a file is decides how it runs (#122, Q20 (d)): a file whose top
// level is only definitions is a module, anything else makes it a script.
// A definition is `define`, `define-macro`, `type`, `export` or `import`, a macro
// call that expands to one (`fn`), or a `begin` whose forms are each
// definitions (taken one by one, as if written at the top level).
//
// Evaluate one top-level form and return whether it was a definition. With
// `module_only` (a file being imported) a non-definition panics; otherwise
// (the entry file) it is evaluated like any other form and makes the file a
// script. `outer`: how many macro expansions `form` came out of.
static bool eval_top_level_form(GC *gc, Closure *defs, Value *form, bool module_only,
                                const ExpansionDepth *outer) {
    stack_guard_check();
    bool definition = true;
    ExpansionDepth depth = *outer;
    Value *resolved = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, resolved);
    FormKind kind = resolve_form(gc, defs, form, true, &depth, &resolved);
    module_declare_form(gc, defs, resolved);  // a macro call's are only known now
    Value *bound = head_binding(defs, resolved);
    if (kind == FORM_DEFINE || kind == FORM_DEFINE_MACRO || kind == FORM_TYPE ||
        is_special_form(bound, &intrinsic_export) || is_special_form(bound, &intrinsic_import)) {
        eval_top_level_expansion(gc, defs, resolved, &depth);
    } else if (kind == FORM_BEGIN) {
        for (Value *rest = list_tail(resolved); !is_nil(rest); rest = list_tail(rest)) {
            if (!eval_top_level_form(gc, defs, list_head(rest), module_only, &depth)) definition = false;
        }
    } else if (!module_only) {
        note_script_form(gc, defs, resolved);
        eval_top_level_expansion(gc, defs, resolved, &depth);  // expanded, then run
        definition = false;
    } else {
        SrcLoc at = srcpos_of(resolved);
        if (at.pos != 0) srcpos_current = at;
        if (is_undefined_yet(defs, resolved)) {
            // Likely a macro that expands to definitions, defined below
            panic_used_before_definition(defs, list_head(resolved));
        }
        lyra_panic("a module may contain only definitions (`define`, `define-macro`, `fn`, `type`, `export`, `import`) at its "
                   "top level, but got %s",
                   code_of(gc, defs, resolved));
    }
    gc_root_restore(gc, roots);
    return definition;
}

// The hidden key `prefix` followed by the key of `name`, a symbol.
static UT_string *prefixed_key(GC *gc, const char *prefix, size_t length, Value *name) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, name);
    UT_string *key = key_of(gc, prefix, length);
    gc_root_restore(gc, roots);
    utstring_bincpy(key, utstring_body(name->data.as_symbol), utstring_len(name->data.as_symbol));
    return key;
}

void module_keep_type(GC *gc, Closure *defs, RecordType *type) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, defs);
    GC_ROOT(gc, type);
    UT_string *key = prefixed_key(gc, HIDDEN(KEY_TYPE), list_index(type->form, 1));
    GC_ROOT(gc, key);
    set_var(gc, defs, key, type->constructors);
    gc_root_restore(gc, roots);
}

const char *module_type_note(GC *gc, Closure *closure, Value *name) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    UT_string *key = prefixed_key(gc, HIDDEN(KEY_TYPE), name);
    gc_root_restore(gc, roots);
    Value *constructors = get_var(closure, key);
    if (constructors == NULL) return "";
    GC_ROOT(gc, constructors);
    UT_string *note = gc_alloc_string(gc);
    gc_root_restore(gc, roots);
    utstring_printf(note, is_nil(list_tail(constructors)) ? " (it is a type, whose constructor is "
                                                          : " (it is a type, whose constructors are ");
    for (Value *c = constructors; !is_nil(c); c = list_tail(c)) {
        utstring_printf(note, "%s`%s`", c == constructors ? "" : ", ",
                        utstring_body(constructor_variant(list_head(c))->name->data.as_symbol));
    }
    utstring_printf(note, ")");
    return utstring_body(note);
}

static void reject_pattern_name(GC *gc, Closure *defs, Value *name);

// Load the module at `path` (normalized) whose identity is `id`, unless
// `program` has it already, and return its M as an eval-env. `chain` leads
// to the importer.
static Value *load_module(GC *gc, Closure *program, Value *chain, Value *path, Value *id, const char *library) {
    Value *loaded = registry_find(gc, program, id);
    if (loaded != NULL) return loaded;
    if (chain_contains(chain, id)) panic_cycle(gc, chain, id, path);

    Value *source = NULL, *forms = NULL, *own_chain = NULL, *program_env = NULL, *frame_env = NULL;
    Value *entry = NULL, *registry = NULL;
    Closure *defs = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, program);
    GC_ROOT(gc, chain);
    GC_ROOT(gc, path);
    GC_ROOT(gc, id);
    GC_ROOT(gc, source);
    GC_ROOT(gc, forms);
    GC_ROOT(gc, own_chain);
    GC_ROOT(gc, program_env);
    GC_ROOT(gc, frame_env);
    GC_ROOT(gc, entry);
    GC_ROOT(gc, registry);
    GC_ROOT(gc, defs);

    // Read and parse the whole file first, so a syntax error anywhere stops
    // the import before any of it runs.
    source = read_module_file(gc, path, library);
    forms = read_module_forms(gc, source, path);

    // A frame under the program's prelude root, shared by every module (#346)
    defs = make_definitions_frame(gc, root_of(program));
    frame_env = make_eval_env(gc, defs);
    entry = gc_alloc_cons_value(gc, path, NIL);
    entry = gc_alloc_cons_value(gc, id, entry);  // this module's (id file)
    own_chain = list_reverse(gc, chain);
    own_chain = gc_alloc_cons_value(gc, entry, own_chain);
    own_chain = list_reverse(gc, own_chain);
    program_env = make_eval_env(gc, program);
    set_hidden(gc, defs, HIDDEN(KEY_FILE), path);
    name_module_set_file(defs, string_body(path));
    set_hidden(gc, defs, HIDDEN(KEY_ID), id);
    set_hidden(gc, defs, HIDDEN(KEY_CHAIN), own_chain);
    set_hidden(gc, defs, HIDDEN(KEY_PROGRAM), program_env);
    set_hidden(gc, defs, HIDDEN(KEY_EXPORTS), NIL);
    module_track_definitions(gc, defs);  // a name may be defined once (#121)

    SrcLoc saved = srcpos_current;
    // What the file runs is its own code, even if a transformer asked for it
    MacroUse saved_use = macro_use_current;
    macro_use_current = (MacroUse){0, 0};
    // Literal top-level imports first (module_hoist_imports), so every
    // definition sees them; then the other forms, in order.
    forms = module_hoist_imports(gc, defs, forms);
    const ExpansionDepth written = {0};  // each form starts afresh
    module_declare_file(gc, defs, forms);  // each covers the whole file (#400)
    for (Value *rest = forms; !is_nil(rest); rest = list_tail(rest)) {
        eval_top_level_form(gc, defs, list_head(rest), true, &written);
    }

    // Every exported name must be defined in the module (by a definition or
    // an import), checked once the whole file has run.
    for (Value *exports = get_hidden(gc, defs, HIDDEN(KEY_EXPORTS)); !is_nil(exports); exports = list_tail(exports)) {
        Value *name = list_head(exports);
        if (get_own_var(defs, name->data.as_symbol) == NULL) {
            SrcLoc at = srcpos_of(name);
            if (at.pos != 0) srcpos_current = at;
            if (get_own_var(defs, prefixed_key(gc, HIDDEN(KEY_TYPE), name)) != NULL) {
                lyra_panic("export: `%s` is a type, and only its constructors can be exported, not its name",
                           utstring_body(name->data.as_symbol));
            }
            const char *text = utstring_body(name->data.as_symbol);
            lyra_panic_with_hint(name_has_private(defs, name->data.as_symbol)
                                     ? name_hint(gc, name->data.as_symbol, "to define it for the file")
                                     : NULL,
                                 "export: `%s` is not defined in \"%s\"%s", text, string_body(path),
                                 name_has_private(defs, name->data.as_symbol)
                                     ? ": what a macro's template defines is private to that use of the macro"
                                     : "");
        }
    }
    srcpos_current = saved;
    macro_use_current = saved_use;

    // Registered only now that it has loaded completely
    entry = gc_alloc_cons_value(gc, frame_env, NIL);
    entry = gc_alloc_cons_value(gc, id, entry);
    registry = get_hidden(gc, program, HIDDEN(KEY_REGISTRY));
    registry = gc_alloc_cons_value(gc, entry, registry == NULL ? NIL : registry);
    set_hidden(gc, program, HIDDEN(KEY_REGISTRY), registry);

    gc_root_restore(gc, roots);
    return frame_env;
}

// Whether `list` holds the symbol `sym`. Elements that aren't symbols are
// skipped: `import` checks for repeats before it has checked the later
// names' types, and symbol_eq reads both as symbols.
static bool symbol_list_contains(Value *list, Value *sym) {
    for (; !is_nil(list); list = list_tail(list)) {
        if (list_head(list)->type == TYPE_SYMBOL && symbol_eq(list_head(list), sym)) return true;
    }
    return false;
}

LYRA_NORETURN static void panic_not_exported(GC *gc, Value *path, Value *name, Closure *module_defs,
                                             Value *exports) {
    UT_string *text = gc_alloc_string(gc);
    GC_ROOT(gc, text);  // the panic restores the shadow stack
    if (get_own_var(module_defs, name->data.as_symbol) != NULL) {
        utstring_printf(text, "it is defined there but not exported");
    } else if (is_nil(exports)) {
        utstring_printf(text, "it exports nothing");
    } else {
        utstring_printf(text, "it exports ");
        for (Value *e = exports; !is_nil(e); e = list_tail(e)) {
            utstring_printf(text, "%s`%s`", e == exports ? "" : ", ", utstring_body(list_head(e)->data.as_symbol));
        }
    }
    lyra_panic("import: \"%s\" does not export `%s` (%s)", string_body(path),
               utstring_body(name->data.as_symbol), utstring_body(text));
}

// Load the module at `path` and bind `names` from it in `top->defs`.
// `library` is the library name for messages, NULL for a file import.
// All or nothing: every name is checked before any is bound.
static void import_names(GC *gc, TopLevel *top, Value *path, Value *names, const char *library) {
    Value *id = NULL;
    Value *module_env = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, id);
    GC_ROOT(gc, module_env);
    // The module exports `f` even when a template's `f` asks for it, which
    // binds that name for this use of the macro only
    Value *datums = name_datum_all(gc, names);
    GC_ROOT(gc, datums);
    id = module_id(gc, path);
    module_env = load_module(gc, top->program, top->chain, path, id, library);
    Closure *module_defs = module_env->data.as_eval_env;
    Value *exports = get_hidden(gc, module_defs, HIDDEN(KEY_EXPORTS));
    for (Value *rest = datums; !is_nil(rest); rest = list_tail(rest)) {
        Value *name = list_head(rest);
        if (!symbol_list_contains(exports, name)) {
            SrcLoc at = srcpos_of(name);
            if (at.pos != 0) srcpos_current = at;
            panic_not_exported(gc, path, name, module_defs, exports);
        }
    }
    // An import defines its names here: at a file's top level, once (#121)
    for (Value *rest = names, *datum = datums; !is_nil(rest); rest = list_tail(rest), datum = list_tail(datum)) {
        module_note_definition(gc, top->defs, list_head(rest));
        Value *value = get_own_var(module_defs, list_head(datum)->data.as_symbol);
        if (constructor_variant(value) != NULL) reject_pattern_name(gc, top->defs, list_head(rest));
    }
    for (; !is_nil(names); names = list_tail(names), datums = list_tail(datums)) {
        set_var(gc, top->defs, list_head(names)->data.as_symbol,
                get_own_var(module_defs, list_head(datums)->data.as_symbol));
    }
    gc_root_restore(gc, roots);
}

#define IMPORT_USAGE "write `(import \"file.lyra\" (name ...))` or `(import library (name ...))`"

Value *intrinsic_import(GC *gc, Closure *closure, Value *args) {
    // (import "path.lyra" (name ...)) or (import library (name ...))
    if (list_length(args) != 2) {
        lyra_panic_with_hint(IMPORT_USAGE, "import expects a module and a list of names, but got %d %s",
                             list_length(args), plural_args(list_length(args)));
    }
    Value *spec = list_index(args, 0);
    Value *names = list_index(args, 1);
    if (spec->type != TYPE_STRING && spec->type != TYPE_SYMBOL) {
        lyra_panic_with_hint(IMPORT_USAGE, "import expects a file path string or a library name, but got %s",
                   code_of(gc, NULL, spec));
    }
    if (names->type != TYPE_CONS) {
        lyra_panic_with_hint(IMPORT_USAGE, "import expects a list of names to import, but got %s",
                   code_of(gc, NULL, names));
    }
    for (Value *rest = names; !is_nil(rest); rest = list_tail(rest)) {
        if (rest->type != TYPE_CONS) {
            lyra_panic("import expects a list of names to import, but got %s", code_of(gc, NULL, names));
        }
        Value *name = list_head(rest);
        reject_literal_binding(name);  // import binds each name (#93)
        reject_special_form_binding(name);
        if (name->type != TYPE_SYMBOL) {
            lyra_panic("import expects symbols to import, but got %s", code_of(gc, NULL, name));
        }
        if (is_throwaway_param(name)) {
            lyra_panic("import can't import `_`: it is a throwaway and can't be read");
        }
        if (symbol_list_contains(list_tail(rest), name)) {
            lyra_panic("import: `%s` is listed twice", utstring_body(name->data.as_symbol));
        }
    }

    TopLevel top;
    find_top_level(gc, closure, "import", &top);
    Value *path = NULL;
    Value *dir = NULL;
    UT_string *rel = NULL;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, top.chain);
    GC_ROOT(gc, path);
    GC_ROOT(gc, dir);
    GC_ROOT(gc, rel);
    const char *library = NULL;
    if (spec->type == TYPE_STRING) {
        // A file, relative to the importing file's directory
        const char *text = string_body(spec);
        if (memchr(text, 0, utstring_len(spec->data.as_string)) != NULL) {
            lyra_panic("import: a path can't contain a NUL byte");
        }
        if (text[0] == '\0') {
            lyra_panic("import expects a file path, but got an empty string");
        }
        dir = top.file != NULL ? dir_of(gc, string_body(top.file)) : string_value(gc, "");
        path = normalize_path(gc, string_body(dir), text);
    } else {
        // A library: `lib/NAME.lyra` beside the program's entry file. It names
        // a file, so a template's name for it is the plain one
        spec = name_datum(gc, spec);
        GC_ROOT(gc, spec);
        if (!symbol_is_interned(spec)) {
            // Its key is `name NUL serial`, which the path would be cut at
            lyra_panic_with_hint("use an ordinary symbol or a path string",
                                 "import: an uninterned symbol (from `gensym` or `unique`) can't name a library, "
                                 "because it has no spelling to find a file by");
        }
        library = utstring_body(spec->data.as_symbol);
        Value *entry = get_hidden(gc, top.program, HIDDEN(KEY_FILE));
        dir = entry != NULL ? dir_of(gc, string_body(entry)) : string_value(gc, "");
        rel = gc_alloc_string(gc);
        utstring_printf(rel, "%s%s%s", LIBRARY_DIR, library, MODULE_EXTENSION);
        path = normalize_path(gc, string_body(dir), utstring_body(rel));
    }
    import_names(gc, &top, path, names, library);
    gc_root_restore(gc, roots);
    return NIL;
}

Value *intrinsic_export(GC *gc, Closure *closure, Value *args) {
    // (export name ...): record names for importers; checked at the end of
    // the module's load
    for (Value *rest = args; !is_nil(rest); rest = list_tail(rest)) {
        Value *name = list_head(rest);
        reject_literal_binding(name);  // nothing can define it, so say why (#93)
        reject_special_form_binding(name);
        if (name->type != TYPE_SYMBOL) {
            lyra_panic("export expects symbols, but got %s", code_of(gc, NULL, name));
        }
        if (is_throwaway_param(name)) {
            lyra_panic("export can't export `_`: it is a throwaway and can't be read");
        }
        if (name_tag(name->data.as_symbol) != NAME_PLAIN) {
            const char *text = utstring_body(name->data.as_symbol);
            if (name->pos != 0) srcpos_current = srcpos_of(name);
            lyra_panic_with_hint(name_hint(gc, name->data.as_symbol, "for the one of the file that uses the macro"),
                                 "export can't export `%s`: the macro's template wrote it, so it is private to that "
                                 "use of the macro", text);
        }
    }
    TopLevel top;
    find_top_level(gc, closure, "export", &top);
    if (top.meta == NULL) {
        // The entry file, the REPL or a context: nobody imports it, so it does
        // nothing (Q19). But an entry file that exports must be a module
        // (Q19' (a)): an error if it has already run a non-definition, and
        // noted for one that comes later (note_script_form). The REPL, `-c`
        // and contexts never note one, so there it stays a no-op.
        Value *code = get_hidden(gc, top.program, HIDDEN(KEY_FIRST_CODE));
        if (code != NULL) panic_export_in_script(gc, closure, code);
        set_hidden(gc, top.program, HIDDEN(KEY_EXPORTED), TRUE);
        return NIL;
    }
    Value *exports = get_hidden(gc, top.meta, HIDDEN(KEY_EXPORTS));
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, exports);
    // Kept in the order written (for messages); a repeated name is listed once
    Value *added = list_reverse(gc, exports);
    GC_ROOT(gc, added);
    for (Value *rest = args; !is_nil(rest); rest = list_tail(rest)) {
        if (!symbol_list_contains(added, list_head(rest))) {
            added = gc_alloc_cons_value(gc, list_head(rest), added);
        }
    }
    set_hidden(gc, top.meta, HIDDEN(KEY_EXPORTS), list_reverse(gc, added));
    gc_root_restore(gc, roots);
    return NIL;
}

// ---- Top levels --------------------------------------------------------------

bool module_is_top_level(GC *gc, Closure *closure) {
    return is_program(gc, closure) || module_meta_of(gc, closure) != NULL;
}

Closure *module_new_program(GC *gc) {
    size_t roots = gc_root_depth(gc);
    Closure *root = make_closure(gc, NULL);
    GC_ROOT(gc, root);
    prelude(gc, root);
    Closure *defs = make_definitions_frame(gc, root);
    gc_root_restore(gc, roots);
    return defs;
}

Closure *module_new_context(GC *gc, Closure *closure) {
    return make_definitions_frame(gc, root_of(closure));
}

// Panic if code above the macro call that defines `name` in `defs`, a marked
// top level, mentions the prelude's `name`.
static void reject_mentioned(GC *gc, Closure *defs, Value *name) {
    Value *mentions = module_mentions(gc, defs);
    while (!is_nil(mentions) && !symbol_eq(list_head(mentions), name)) mentions = list_tail(mentions);
    if (is_nil(mentions)) return;
    Value *first = list_head(mentions);
    char where[300];
    srcpos_format_first(where, sizeof where, first);
    if (name->pos != 0) srcpos_current = srcpos_of(name);
    lyra_panic_with_hint("move this definition above that code",
                         "`%s` is defined by a macro here, but code above already uses the built-in one%s",
                         utstring_body(name->data.as_symbol), where);
}

Value *module_mentions(GC *gc, Closure *defs) {
    return get_hidden(gc, defs, HIDDEN(KEY_MENTIONED));
}

void module_set_mentions(GC *gc, Closure *defs, Value *names) {
    set_hidden(gc, defs, HIDDEN(KEY_MENTIONED), names);
}

// Declare `name`, which a form of `defs`' file defines. A name that nothing
// can define is left for that form to report when it is reached. `marked`:
// `defs` is known to be marked (module_track_definitions). If not, that is
// looked up last, since usually the name is bound already. A name that a
// template defines for itself is declared in any top level: nothing else can
// use it, and the other forms of the same expansion may, before it is defined.
static void declare_name(GC *gc, Closure *defs, Value *name, bool marked) {
    if (name->type != TYPE_SYMBOL || is_throwaway_param(name) || is_special_form_name(name)) return;
    if (find_binding_closure(defs, name->data.as_symbol) == defs) return;
    if (!marked && name_tag(name->data.as_symbol) == NAME_PLAIN) {
        if (get_hidden(gc, defs, HIDDEN(KEY_TRACKED)) == NULL) return;
        reject_mentioned(gc, defs, name);  // not visible until now
    }
    set_var(gc, defs, name->data.as_symbol, UNINITIALIZED);
}

// Whether the symbol `head` means the prelude's `fn` in `defs`, the one
// prelude macro that defines a name. Another one must be added here.
static bool is_prelude_fn(Closure *defs, Value *head) {
    return strcmp(utstring_body(head->data.as_symbol), "fn") == 0 &&
           find_binding_closure(defs, head->data.as_symbol)->parent == NULL;
}

RecordType *module_declared_type(GC *gc, Closure *defs, Value *form) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    Value *types = get_hidden(gc, defs, HIDDEN(KEY_TYPES));
    gc_root_restore(gc, roots);
    for (; types != NULL && !is_nil(types); types = list_tail(types)) {
        RecordType *type = constructor_variant(list_head(list_head(types)))->type;
        if (type->form == form) return type;
    }
    return NULL;
}

Value *module_declared_constructor(GC *gc, Closure *defs, const UT_string *key) {
    Value *types = get_hidden(gc, defs, HIDDEN(KEY_TYPES));
    for (; types != NULL && !is_nil(types); types = list_tail(types)) {
        for (Value *c = list_head(types); !is_nil(c); c = list_tail(c)) {
            UT_string *name = constructor_variant(list_head(c))->name->data.as_symbol;
            if (utstring_len(name) == utstring_len(key) && memcmp(name->d, key->d, name->i) == 0) return list_head(c);
        }
    }
    return NULL;
}

void module_note_pattern_name(GC *gc, Closure *defs, Value *name) {
    // What the file has defined already can't become a constructor
    if (find_binding_closure(defs, name->data.as_symbol) == defs && get_own_var(defs, name->data.as_symbol) != NULL) return;
    // Most names are noted already: look with a key on the stack, since this
    // runs for every pattern variable
    char buffer[128];
    UT_string *symbol = name->data.as_symbol;
    size_t prefix = sizeof(KEY_PATTERN) - 1, length = prefix + utstring_len(symbol);
    if (length < sizeof buffer) {
        memcpy(buffer, KEY_PATTERN, prefix);
        memcpy(buffer + prefix, utstring_body(symbol), utstring_len(symbol));
        buffer[length] = '\0';
        UT_string noted = {.d = buffer, .n = sizeof buffer, .i = length};
        if (get_own_var(defs, &noted) != NULL) return;
    }
    if (get_hidden(gc, defs, HIDDEN(KEY_TRACKED)) == NULL) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, name);
    UT_string *key = prefixed_key(gc, HIDDEN(KEY_PATTERN), name);
    GC_ROOT(gc, key);
    if (get_own_var(defs, key) == NULL) set_var(gc, defs, key, name);
    gc_root_restore(gc, roots);
}

// Panic if a pattern above the form that makes `name` a constructor in `defs` has
// used the name as something else.
static void reject_pattern_name(GC *gc, Closure *defs, Value *name) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, name);
    Value *first = get_own_var(defs, prefixed_key(gc, HIDDEN(KEY_PATTERN), name));
    gc_root_restore(gc, roots);
    if (first == NULL) return;
    char where[300];
    srcpos_format_first(where, sizeof where, first);
    if (name->pos != 0) srcpos_current = srcpos_of(name);
    lyra_panic_with_hint("move this definition above that pattern",
                         "`%s` becomes a constructor only here, but a pattern above already uses the name%s",
                         utstring_body(name->data.as_symbol), where);
}

Value *module_file_id(GC *gc, Closure *defs) {
    return get_hidden(gc, defs, HIDDEN(KEY_ID));
}

// Whether the `type` form `form` defines a constructor that is a template's own.
static bool defines_private_constructor(Value *form) {
    Value *clauses = list_tail(form);
    while (clauses->type == TYPE_CONS && !is_nil(clauses)) {
        clauses = list_tail(clauses);  // the type's name first
        Value *clause = is_nil(clauses) ? NIL : list_head(clauses);
        if (clause->type != TYPE_CONS || is_nil(clause) || is_deriving_clause(clause)) continue;
        Value *name = list_head(clause);
        if (name->type == TYPE_SYMBOL && name_tag(name->data.as_symbol) != NAME_PLAIN) return true;
    }
    return false;
}

// Read the type that `form`, a `type` form of `defs`' file, defines, keep it
// (module_declared_type), and declare its constructors. As for declare_name,
// those of a template are declared in any top level.
static void declare_type(GC *gc, Closure *defs, Value *form, bool marked) {
    if (!marked && !defines_private_constructor(form) && get_hidden(gc, defs, HIDDEN(KEY_TRACKED)) == NULL) return;
    if (module_declared_type(gc, defs, form) != NULL) return;
    size_t roots = gc_root_depth(gc);
    RecordType *type = read_type_form(gc, form, module_file_id(gc, defs));
    Value *constructors = type->constructors;
    GC_ROOT(gc, constructors);  // which keep `type`
    module_keep_type(gc, defs, type);
    Value *types = get_hidden(gc, defs, HIDDEN(KEY_TYPES));
    set_hidden(gc, defs, HIDDEN(KEY_TYPES), gc_alloc_cons_value(gc, constructors, types == NULL ? NIL : types));
    for (Value *c = constructors; !is_nil(c); c = list_tail(c)) {
        if (!marked) reject_pattern_name(gc, defs, constructor_variant(list_head(c))->name);
        declare_name(gc, defs, constructor_variant(list_head(c))->name, marked);
    }
    gc_root_restore(gc, roots);
}

// Declare what `form` visibly defines. Expands nothing: a transformer is
// user code, which must not run ahead of the forms before it, and even
// `fn`'s would report a malformed call too early.
static void declare_form(GC *gc, Closure *defs, Value *form, bool marked) {
    stack_guard_check();  // recursion follows `begin` nesting
    if (form->type != TYPE_CONS || is_nil(form)) return;
    Value *args = list_tail(form);
    Value *bound = head_binding(defs, form);  // NULL if the file defines the head itself
    if (bound == NULL || bound->type != TYPE_MACRO) return;
    if (is_special_form(bound, &intrinsic_type)) {
        declare_type(gc, defs, form, marked);
        return;
    }
    if (args->type != TYPE_CONS || is_nil(args)) return;
    if (is_special_form(bound, &intrinsic_begin)) {
        for (; args->type == TYPE_CONS && !is_nil(args); args = list_tail(args)) {
            declare_form(gc, defs, list_head(args), marked);
        }
    } else if (is_special_form(bound, &intrinsic_import)) {
        Value *names = list_tail(args);
        if (names->type != TYPE_CONS || is_nil(names)) return;
        for (names = list_head(names); names->type == TYPE_CONS && !is_nil(names); names = list_tail(names)) {
            declare_name(gc, defs, list_head(names), marked);
        }
    } else if (is_special_form(bound, &intrinsic_define) || is_special_form(bound, &intrinsic_define_macro) ||
               is_prelude_fn(defs, list_head(form))) {
        declare_name(gc, defs, list_head(args), marked);
    }
}

void module_declare_form(GC *gc, Closure *defs, Value *form) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, defs);
    GC_ROOT(gc, form);
    declare_form(gc, defs, form, false);
    gc_root_restore(gc, roots);
}

void module_declare_file(GC *gc, Closure *defs, Value *forms) {
    if (get_hidden(gc, defs, HIDDEN(KEY_TRACKED)) == NULL) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, defs);
    GC_ROOT(gc, forms);
    for (; !is_nil(forms); forms = list_tail(forms)) {
        declare_form(gc, defs, list_head(forms), true);
    }
    gc_root_restore(gc, roots);
}

void module_track_definitions(GC *gc, Closure *defs) {
    name_module_set_tracked(defs);
    set_hidden(gc, defs, HIDDEN(KEY_TRACKED), TRUE);
    set_hidden(gc, defs, HIDDEN(KEY_MENTIONED), NIL);
}

// Record that `defs` defines `name` under the hidden key `prefix` followed by the
// name, or panic if it does already, calling it `what` ("" or "the type ").
static void note_defined(GC *gc, Closure *defs, Value *name, const char *prefix, size_t length, const char *what) {
    if (get_hidden(gc, defs, HIDDEN(KEY_TRACKED)) == NULL) return;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, defs);
    GC_ROOT(gc, name);
    UT_string *key = key_of(gc, prefix, length);
    GC_ROOT(gc, key);
    UT_string *name_key = name->data.as_symbol;
    utstring_bincpy(key, utstring_body(name_key), utstring_len(name_key));
    Value *first = get_own_var(defs, key);
    if (first != NULL) {
        char where[300];
        srcpos_format_first(where, sizeof where, first);
        SrcLoc again_at = srcpos_of(name);
        if (again_at.pos != 0) srcpos_current = again_at;
        // utstring_body stops at an uninterned name's NUL: the print name
        lyra_panic("%s`%s` is defined twice at the top level%s; only the REPL allows redefinition", what,
                   utstring_body(name_key), where);
    }
    set_var(gc, defs, key, name);
    gc_root_restore(gc, roots);
}

void module_note_definition(GC *gc, Closure *defs, Value *name) {
    note_defined(gc, defs, name, HIDDEN(KEY_DEFINED), "");
}

void module_note_type(GC *gc, Closure *defs, Value *name) {
    note_defined(gc, defs, name, HIDDEN(KEY_DEFINED_TYPE), "the type ");
}

// ---- Running a file directly ----------------------------------------------

bool module_eval_entry_form(GC *gc, Closure *root, Value *form) {
    const ExpansionDepth written = {0};
    return eval_top_level_form(gc, root, form, false, &written);
}

void module_finish_entry(GC *gc, Closure *root, bool is_module) {
    if (!is_module) {
        return;  // a script has run (an export in it was caught as it ran)
    }
    // A module run directly: call its `main`, with no arguments (Q22, Q24)
    UT_string *key = gc_alloc_string(gc);
    utstring_printf(key, "main");
    Value *main_value = get_own_var(root, key);
    if (main_value == NULL) {
        return;  // loading it was the point (it has been checked)
    }
    // No form is being evaluated, so an error about `main` itself is at its definition
    SrcLoc saved_loc = srcpos_current;
    Value *name = get_hidden(gc, root, HIDDEN(KEY_DEFINED "main"));
    if (name != NULL && name->pos != 0) srcpos_current = srcpos_of(name);
    if (main_value->type != TYPE_FUNCTION) {
        lyra_panic("`main` must be a function, but it is %s", repr_of(gc, main_value));
    }
    Callable *function = main_value->data.as_function;
    if (function->type == DERIVED_FUNCTION) {
        bool at_least;
        int expected = count_params(function->data.as_derived.params, &at_least);
        if (expected > 0) {
            lyra_panic_with_hint("`(command-line-args)` gives the program's arguments",
                                 "`main` is called without arguments, but it expects %s%d",
                                 at_least ? "at least " : "", expected);
        }
    }
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, main_value);
    call(gc, root, main_value->data.as_function, NIL);  // its value is ignored
    gc_root_restore(gc, roots);
    srcpos_current = saved_loc;
}
