// Generated tests of the module loader (src/builtins/intrinsics_module.c,
// #122), checked against a small reference model of the decided rules:
//
//   * Module graphs. Random graphs of module files (chains, diamonds,
//     back edges that may or may not close a cycle, self-imports, missing
//     files) in two directories, each import spelled one of several ways
//     (`./`, `sub/../`, `../dir/`, absolute, `\` on Windows). Imports come in
//     three kinds: literal top-level forms, which are hoisted (#122 Q25 (b)),
//     and `begin`-wrapped and macro-generated ones, which take effect where
//     they are (Q27 (a)), so a name used above such an import isn't bound yet:
//     a `begin`'s names are known to cover the file (#400), a macro's aren't.
//     Modules re-export what they import, use imported
//     names in a definition, and sometimes carry a fault: a non-definition,
//     a panicking initializer, an exported name never defined, a syntax
//     error, or an import of a name the target doesn't export.
//     What is compared, for an import from the REPL and then the same import
//     again: success or the exact panic message, the order modules ran in
//     (each module writes a marker as it loads), how many modules are
//     registered (loaded once, and only once complete), the imported values,
//     and that a failed import binds nothing.
//   * Malformed `import`/`export` forms: random arguments of every type,
//     checked against the documented order of checks.
//   * Path normalization, seen through the "could not open" message.
//
// Seeded. A failure prints the seed and the scenario (every module's
// source) so it can be replayed. The default tier runs a few small graphs;
// LYRA_MODULE_FUZZ_ITERS=<n> (and LYRA_MODULE_FUZZ_SEED=<s>) run more, and
// the heavy tier runs many bigger ones. LYRA_MODULE_FUZZ_MODS=<n> sets how
// many modules a graph has, and LYRA_MODULE_FUZZ_TRACE shows the scenarios.
//
// The model is independent of the loader's code: where it encodes a rule,
// the rule is the decided one (builtins/README.md, "Modules"), not a copy
// of what the C does.
#include <check.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <fcntl.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#define make_dir(path) _mkdir(path)
#define remove_dir(path) _rmdir(path)
#define LY_GETPID _getpid
#define LY_OPEN _open
#define LY_CLOSE _close
#define LY_DUP _dup
#define LY_DUP2 _dup2
#define LY_FILENO _fileno
#define LY_NULL_DEVICE "NUL"
#define LY_O_WRITE _O_WRONLY
#else
#include <sys/stat.h>
#include <unistd.h>
#define make_dir(path) mkdir(path, 0755)
#define remove_dir(path) rmdir(path)
#define LY_GETPID getpid
#define LY_OPEN open
#define LY_CLOSE close
#define LY_DUP dup
#define LY_DUP2 dup2
#define LY_FILENO fileno
#define LY_NULL_DEVICE "/dev/null"
#define LY_O_WRITE O_WRONLY
#endif
#include "eval/eval.h"
#include "eval/body.h"
#include "reader/parser.h"
#include "builtins/prelude.h"
#include "builtins/module.h"
#include "builtins/intrinsics.h"
#include "platform/platform_file.h"
#include "eval/closure.h"
#include "gc/gc.h"
#include "types/repr.h"
#include "panic/panic.h"
#include "types/value.h"
#include "stack_sweep.h"
#include "test_support.h"

#ifdef LYRA_GC_STRESS
#define GRAPHS_DEFAULT 3
#define GRAPHS_HEAVY 40
#define FORMS_DEFAULT 60
#define FORMS_HEAVY 600
#define PATHS_DEFAULT 60
#define PATHS_HEAVY 600
#else
#define GRAPHS_DEFAULT 12
#define GRAPHS_HEAVY 400
#define FORMS_DEFAULT 300
#define FORMS_HEAVY 20000
#define PATHS_DEFAULT 300
#define PATHS_HEAVY 20000
#endif

// ---- xorshift64* PRNG ----
static uint64_t rng_state;
static uint32_t rng_next(void) {
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) >> 32);
}
static int rnd(int n) { return (int)(rng_next() % (uint32_t)n); }
static bool chance(int percent) { return rnd(100) < percent; }

static int env_int(const char *name, int fallback) {
    const char *v = getenv(name);
    return v && *v ? atoi(v) : fallback;
}

// ---- An interpreter ----

typedef struct Interp {
    GC gc;
    Closure *global;
} Interp;

static void interp_init(Interp *in) {
    gc_init(&in->gc);
    in->global = module_new_program(&in->gc);  // the program shape main.c runs
    GC_ROOT(&in->gc, in->global);
}

static void interp_free(Interp *in) { gc_free_all(&in->gc); }

// Evaluate `src` (one form) under a panic handler. Returns true if it
// panicked, with the message in `msg`; otherwise the value's repr goes in
// `out` (if not NULL).
static bool eval_catching(Interp *in, const char *src, char *msg, size_t msg_cap, char *out, size_t out_cap) {
    ParseSource ps;
    parse_source_init(&ps, src, strlen(src));
    ParseStatus status;
    Value *form = parse_next(&in->gc, &ps, &status, false);
    ck_assert_msg(status == PARSE_OK, "test bug: could not parse %s", src);
    size_t roots = gc_root_depth(&in->gc);
    GC_ROOT(&in->gc, form);
    PanicHandler handler;
    panic_push(&handler, &in->gc);
    if (setjmp(handler.env) == 0) {
        Value *v = eval_top_level(&in->gc, in->global, form);
        if (out) snprintf(out, out_cap, "%s", utstring_body(repr(&in->gc, v)));
        panic_pop(&handler);
        gc_root_restore(&in->gc, roots);
        return false;
    }
    snprintf(msg, msg_cap, "%s", panic_message());
    gc_root_restore(&in->gc, roots);
    return true;
}

// The reader prints each syntax error it meets (the scenarios' faulty
// modules) to stderr: keep that out of the test output. A failed assertion
// skips quiet_stop; in fork mode the test's process exits anyway, and in
// no-fork mode stderr stays quiet for the rest of this binary, whose
// failures Check reports on stdout.
static int saved_stderr = -1;

static void redirect_stderr(int fd) {
    fflush(stderr);
    if (saved_stderr < 0) saved_stderr = LY_DUP(2);
    LY_DUP2(fd, 2);
}

static void quiet_start(void) {
    if (getenv("LYRA_MODULE_FUZZ_TRACE")) return;
    int null_fd = LY_OPEN(LY_NULL_DEVICE, LY_O_WRITE);
    if (null_fd < 0) return;
    redirect_stderr(null_fd);
    LY_CLOSE(null_fd);
}

static void quiet_stop(void) {
    if (saved_stderr < 0) return;
    fflush(stderr);
    LY_DUP2(saved_stderr, 2);
    LY_CLOSE(saved_stderr);
    saved_stderr = -1;
}

// ---- Files ----------------------------------------------------------------

static char base_dir[64];     // relative to the working directory, e.g. "modfz_1234"
static char base_abs[1024];   // the same, absolute, with '/' separators

static void write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "wb");
    ck_assert_msg(f != NULL, "could not create %s", path);
    fputs(text, f);
    fclose(f);
}

static void make_base_dirs(void) {
    snprintf(base_dir, sizeof base_dir, "modfz_%d", (int)LY_GETPID());
    make_dir(base_dir);
    char sub[96];
    snprintf(sub, sizeof sub, "%s/sub", base_dir);
    make_dir(sub);
    char *abs = platform_canonical_path(base_dir);
    ck_assert_ptr_nonnull(abs);
    snprintf(base_abs, sizeof base_abs, "%s", abs);
    free(abs);
    for (char *c = base_abs; *c; c++) {
        if (*c == '\\') *c = '/';
    }
}

// ---- The reference model of path normalization ----------------------------
// What builtins/README.md says a displayed path is: `/` separators (`\` too
// on Windows), `.` segments dropped, `..` folded into the segment before it
// when there is one (kept at the start of a relative path, dropped at the
// root), relative to the working directory unless absolute. `dir` is "" or
// ends in '/'.
static bool model_is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}

static void model_normalize(const char *dir, const char *rel, char *out, size_t cap) {
    char joined[4096];
    bool rel_abs = model_is_sep(rel[0]);
#ifdef _WIN32
    if (((rel[0] | 32) >= 'a' && (rel[0] | 32) <= 'z') && rel[1] == ':') rel_abs = true;
#endif
    snprintf(joined, sizeof joined, "%s%s", rel_abs ? "" : dir, rel);
    char prefix[4] = "";
    const char *p = joined;
#ifdef _WIN32
    if (((p[0] | 32) >= 'a' && (p[0] | 32) <= 'z') && p[1] == ':') {
        prefix[0] = p[0];
        prefix[1] = ':';
        prefix[2] = '\0';
        p += 2;
    }
#endif
    bool rooted = model_is_sep(*p);
    // Split into segments and fold them with a stack
    const char *segs[512];
    size_t lens[512];
    int n = 0;
    int floor = 0;  // segments `..` can't fold away
#ifdef _WIN32
    // Two leading separators (without a drive) start a UNC root, `//server/share`,
    // or a device root, `//?/C:` / `//?/UNC/server/share` / `//./name`, which `..` stays below
    if (rooted && model_is_sep(p[1]) && prefix[0] == '\0') {
        while (model_is_sep(*p)) p++;
        int want = 2;
        if ((p[0] == '?' || p[0] == '.') && (model_is_sep(p[1]) || p[1] == '\0')) {
            snprintf(prefix, sizeof prefix, "//%c", p[0]);
            p++;
            while (model_is_sep(*p)) p++;
            want = ((p[0] | 32) == 'u' && (p[1] | 32) == 'n' && (p[2] | 32) == 'c' && model_is_sep(p[3])) ? 3 : 1;
        } else {
            snprintf(prefix, sizeof prefix, "/");
        }
        for (int i = 0; i < want; i++) {
            const char *s = p;
            while (*p && !model_is_sep(*p)) p++;
            if (p == s) break;
            segs[n] = s;
            lens[n++] = (size_t)(p - s);
            while (model_is_sep(*p)) p++;
        }
        floor = n;
    }
#endif
    while (*p) {
        while (model_is_sep(*p)) p++;
        if (!*p) break;
        const char *s = p;
        while (*p && !model_is_sep(*p)) p++;
        size_t len = (size_t)(p - s);
        if (len == 1 && s[0] == '.') continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (n > floor && !(lens[n - 1] == 2 && segs[n - 1][0] == '.' && segs[n - 1][1] == '.')) {
                n--;
                continue;
            }
            if (rooted) continue;
        }
        ck_assert_int_lt(n, 512);
        segs[n] = s;
        lens[n++] = len;
    }
    size_t o = (size_t)snprintf(out, cap, "%s%s", prefix, rooted ? "/" : "");
    for (int i = 0; i < n; i++) {
        o += (size_t)snprintf(out + o, cap - o, "%s%.*s", i ? "/" : "", (int)lens[i], segs[i]);
    }
}

// The directory part of a displayed path, with its '/', or "".
static void model_dir_of(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) + 1 : 0;
    snprintf(out, cap, "%.*s", (int)n, path);
}

// ---- Module graphs ----------------------------------------------------------

#define MAX_MODS 12
#define MAX_FORMS 24
#define MAX_NAMES 10
#define NAME_CAP 24
#define PATH_CAP 1200
#define MISSING (-1)

enum { FK_MARK, FK_DEF, FK_USE, FK_EXPORT, FK_IMPORT, FK_NONDEF, FK_PANIC };
enum { IK_HOIST, IK_BEGIN, IK_MACRO };

typedef struct Form {
    int kind;
    int ikind;                       // FK_IMPORT: how it's written
    int target;                      // FK_IMPORT: a module, or MISSING
    char path[PATH_CAP];             // FK_IMPORT: the path as written (with '/')
    int nnames;
    char names[MAX_NAMES][NAME_CAP];  // FK_DEF: [0]; FK_USE, FK_EXPORT, FK_IMPORT: the names
} Form;

typedef struct Mod {
    int dir;  // 0: base_dir, 1: base_dir/sub
    int nforms;
    Form forms[MAX_FORMS];
    bool parse_error;
    // For generating importers: the names it exports, if it loads
    int nexports;
    char exports[MAX_NAMES * 3][NAME_CAP];
    int nprivate;
    char privates[3][NAME_CAP];
} Mod;

static int nmods;
static Mod mods[MAX_MODS];
static Form entry;  // the REPL's import of the root module
static char sources[MAX_MODS][8192];

// What each name's value prints as (every value is a string or a list)
#define MAX_KNOWN 256
static int nknown;
static char known_name[MAX_KNOWN][NAME_CAP];
static char known_repr[MAX_KNOWN][512];

static const char *repr_of(const char *name) {
    for (int i = 0; i < nknown; i++) {
        if (strcmp(known_name[i], name) == 0) return known_repr[i];
    }
    ck_abort_msg("test bug: no value for %s", name);
    return "";
}

static void know(const char *name, const char *text) {
    ck_assert_int_lt(nknown, MAX_KNOWN);
    snprintf(known_name[nknown], NAME_CAP, "%s", name);
    snprintf(known_repr[nknown], sizeof known_repr[0], "%s", text);
    nknown++;
}

static bool has_name(char (*list)[NAME_CAP], int n, const char *name) {
    for (int i = 0; i < n; i++) {
        if (strcmp(list[i], name) == 0) return true;
    }
    return false;
}

// A spelling of the path from a file in directory `from_dir` (-1: the
// REPL, 0: base_dir, 1: base_dir/sub) to module `target` (or a missing
// file) in directory `to_dir`, written into `out`.
static void spell_path(int from_dir, int target, int to_dir, char *out, size_t cap) {
    char file[32];
    if (target == MISSING) {
        snprintf(file, sizeof file, "missing%d.lyra", rnd(3));
    } else {
        snprintf(file, sizeof file, "m%d.lyra", target);
    }
    const char *to_sub = to_dir ? "sub/" : "";
    int how = rnd(5);
    if (chance(10)) {
        snprintf(out, cap, "%s/%s%s", base_abs, to_sub, file);
    } else if (from_dir < 0) {
        const char *pre[] = {"", "./", ".//", "./x/../", "x/./../"};
        snprintf(out, cap, "%s%s/%s%s", pre[how], base_dir, to_sub, file);
    } else if (from_dir == to_dir) {
        char up[96];
        snprintf(up, sizeof up, "../%s/", from_dir ? "sub" : base_dir);
        const char *pre[] = {"", "./", ".//", up, "y/../"};
        snprintf(out, cap, "%s%s", pre[how], file);
    } else if (from_dir == 0) {  // down into sub/
        const char *pre[] = {"sub/", "./sub/", "sub/./", "sub/../sub/", "sub//"};
        snprintf(out, cap, "%s%s", pre[how], file);
    } else {  // up out of sub/
        const char *pre[] = {"../", "../sub/../", "..//", "./../", "z/../../"};
        snprintf(out, cap, "%s%s", pre[how], file);
    }
#ifdef _WIN32
    // Either separator works on Windows
    if (chance(20)) {
        for (char *c = out; *c; c++) {
            if (*c == '/' && chance(50)) *c = '\\';
        }
    }
#endif
}

static void shuffle_forms(Form *forms, int n) {
    for (int i = n - 1; i > 0; i--) {
        int j = rnd(i + 1);
        Form t = forms[i];
        forms[i] = forms[j];
        forms[j] = t;
    }
}

static Form *add_form(Mod *m, int kind) {
    ck_assert_int_lt(m->nforms, MAX_FORMS);
    Form *f = &m->forms[m->nforms++];
    memset(f, 0, sizeof *f);
    f->kind = kind;
    return f;
}

// Pick the names an import of `target` lists, for module `importer`, and
// note them in `bound` (the names the importer has imported so far, so a
// name is never imported twice).
static void pick_import_names(Form *f, int target, char (*bound)[NAME_CAP], int *nbound, bool own_only) {
    f->nnames = 0;
    if (target != MISSING) {
        Mod *t = &mods[target];
        for (int k = 0; k < t->nexports && f->nnames < MAX_NAMES - 1; k++) {
            // A back edge reaches a module not generated yet: only its own
            // definitions (x...), decided up front, are known
            if (own_only && t->exports[k][0] != 'x') continue;
            if (chance(50) && !has_name(bound, *nbound, t->exports[k])) {
                snprintf(f->names[f->nnames++], NAME_CAP, "%s", t->exports[k]);
            }
        }
        if (chance(5)) {
            // A fault: a private name, or one that isn't there at all
            if (t->nprivate > 0 && chance(50)) {
                snprintf(f->names[f->nnames++], NAME_CAP, "%s", t->privates[rnd(t->nprivate)]);
            } else {
                snprintf(f->names[f->nnames++], NAME_CAP, "nope%d", target);
            }
        }
    } else if (chance(70)) {
        snprintf(f->names[f->nnames++], NAME_CAP, "gone");
    }
    for (int k = 0; k < f->nnames; k++) {
        if (!has_name(bound, *nbound, f->names[k])) snprintf(bound[(*nbound)++], NAME_CAP, "%s", f->names[k]);
    }
}

static void gen_graph(int max_mods) {
    nmods = 1 + rnd(max_mods);
    nknown = 0;
    memset(mods, 0, sizeof mods);
    // Pass 1: every module's own definitions, so a back edge can name them
    for (int i = 0; i < nmods; i++) {
        Mod *m = &mods[i];
        m->dir = chance(30) ? 1 : 0;
        int nown = rnd(4);
        for (int k = 0; k < nown; k++) {
            snprintf(m->exports[m->nexports], NAME_CAP, "x%d_%d", i, k);
            char text[64];
            snprintf(text, sizeof text, "\"x%d_%d\"", i, k);
            know(m->exports[m->nexports], text);
            m->nexports++;
        }
        m->nprivate = rnd(3);
        for (int k = 0; k < m->nprivate; k++) snprintf(m->privates[k], NAME_CAP, "p%d_%d", i, k);
    }
    // Pass 2, from the leaves up: imports, uses, re-exports, faults
    for (int i = nmods - 1; i >= 0; i--) {
        Mod *m = &mods[i];
        char bound[MAX_NAMES * 4][NAME_CAP];
        int nbound = 0;
        add_form(m, FK_MARK);
        for (int k = 0; k < m->nexports; k++) snprintf(add_form(m, FK_DEF)->names[0], NAME_CAP, "%s", m->exports[k]);
        for (int k = 0; k < m->nprivate; k++) snprintf(add_form(m, FK_DEF)->names[0], NAME_CAP, "%s", m->privates[k]);
        int nimports = rnd(4);
        for (int k = 0; k < nimports; k++) {
            int target;
            int r = rnd(100);
            if (r < 3) {
                target = MISSING;
            } else if (r < 13 || (i == nmods - 1 && r < 40)) {
                target = rnd(i + 1);  // a back edge or a self-import: a cycle only if it's on the chain
            } else if (i == nmods - 1) {
                continue;  // a leaf
            } else {
                target = i + 1 + rnd(nmods - 1 - i);
            }
            Form *f = add_form(m, FK_IMPORT);
            f->target = target;
            f->ikind = rnd(3);
            spell_path(m->dir, target, target == MISSING ? rnd(2) : mods[target].dir, f->path, sizeof f->path);
            pick_import_names(f, target, bound, &nbound, target != MISSING && target <= i);
        }
        // Use some imported names in a definition
        bool use = nbound > 0 && chance(60);
        if (use) {
            Form *f = add_form(m, FK_USE);
            snprintf(f->names[0], NAME_CAP, "u%d", i);
            char text[512] = "(";
            f->nnames = 1;
            for (int k = 0; k < nbound && f->nnames < MAX_NAMES; k++) {
                if (strncmp(bound[k], "nope", 4) == 0 || bound[k][0] == 'p' || strcmp(bound[k], "gone") == 0) continue;
                size_t len = strlen(text);
                if (!chance(60) || len + strlen(repr_of(bound[k])) + 4 > sizeof text) continue;
                snprintf(f->names[f->nnames++], NAME_CAP, "%s", bound[k]);
                snprintf(text + len, sizeof text - len, "%s%s", f->nnames > 2 ? " " : "", repr_of(bound[k]));
            }
            if (f->nnames == 1) {
                snprintf(text, sizeof text, "()");
            } else {
                strncat(text, ")", sizeof text - strlen(text) - 1);
            }
            know(f->names[0], text);
            if (chance(50)) snprintf(m->exports[m->nexports++], NAME_CAP, "u%d", i);
        }
        // Re-export some imports (not the faulty names, which never bind)
        for (int k = 0; k < nbound; k++) {
            if (chance(30) && strncmp(bound[k], "nope", 4) != 0 && bound[k][0] != 'p' && strcmp(bound[k], "gone") != 0 &&
                m->nexports < MAX_NAMES - 2 && !has_name(m->exports, m->nexports, bound[k])) {
                snprintf(m->exports[m->nexports++], NAME_CAP, "%s", bound[k]);
            }
        }
        // Export forms: one or two (a name may repeat), or none if nothing is exported
        if (m->nexports > 0 || chance(30)) {
            int split = m->nexports > 1 && chance(40) ? 1 + rnd(m->nexports - 1) : m->nexports;
            Form *e1 = add_form(m, FK_EXPORT);
            for (int k = 0; k < split; k++) snprintf(e1->names[e1->nnames++], NAME_CAP, "%s", m->exports[k]);
            if (split < m->nexports) {
                Form *e2 = add_form(m, FK_EXPORT);
                for (int k = split; k < m->nexports && e2->nnames < MAX_NAMES; k++) {
                    snprintf(e2->names[e2->nnames++], NAME_CAP, "%s", m->exports[k]);
                }
                if (chance(30) && e2->nnames < MAX_NAMES) snprintf(e2->names[e2->nnames++], NAME_CAP, "%s", m->exports[0]);
            }
            if (chance(5)) {
                Form *g = add_form(m, FK_EXPORT);
                snprintf(g->names[g->nnames++], NAME_CAP, "ghost%d", i);
            }
        }
        // Faults
        if (chance(5)) add_form(m, FK_NONDEF);
        if (chance(5)) add_form(m, FK_PANIC);
        m->parse_error = chance(3);
        shuffle_forms(m->forms, m->nforms);
        // Most of the time, a use comes after the imports that take effect in place
        if (use && chance(80)) {
            for (int k = 0; k < m->nforms; k++) {
                if (m->forms[k].kind == FK_USE) {
                    Form t = m->forms[k];
                    memmove(&m->forms[k], &m->forms[k + 1], sizeof(Form) * (size_t)(m->nforms - k - 1));
                    m->forms[m->nforms - 1] = t;
                    break;
                }
            }
        }
    }
    // The REPL imports some of the root module's exports
    memset(&entry, 0, sizeof entry);
    entry.kind = FK_IMPORT;
    entry.target = 0;
    spell_path(-1, 0, mods[0].dir, entry.path, sizeof entry.path);
    char bound[MAX_NAMES * 4][NAME_CAP];
    int nbound = 0;
    pick_import_names(&entry, 0, bound, &nbound, false);
}

// Append `s` to `buf` (capacity `cap`), escaping it as a Lyra string body.
static void append_escaped(char *buf, size_t cap, const char *s) {
    size_t o = strlen(buf);
    for (; *s && o + 3 < cap; s++) {
        if (*s == '\\' || *s == '"') buf[o++] = '\\';
        buf[o++] = *s;
    }
    buf[o] = '\0';
}

static void append(char *buf, size_t cap, const char *fmt, ...) {
    size_t o = strlen(buf);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf + o, cap - o, fmt, ap);
    va_end(ap);
}

static void import_text(const Form *f, char *buf, size_t cap) {
    append(buf, cap, "(import \"");
    append_escaped(buf, cap, f->path);
    append(buf, cap, "\" (");
    for (int k = 0; k < f->nnames; k++) append(buf, cap, "%s%s", k ? " " : "", f->names[k]);
    append(buf, cap, "))");
}

static void render(int i) {
    char *s = sources[i];
    size_t cap = sizeof sources[i];
    s[0] = '\0';
    Mod *m = &mods[i];
    for (int k = 0; k < m->nforms; k++) {
        Form *f = &m->forms[k];
        switch (f->kind) {
        case FK_MARK:
            append(s, cap, "(define mark%d (begin (write \"L%d;\") 0))\n", i, i);
            break;
        case FK_DEF:
            append(s, cap, "(define %s \"%s\")\n", f->names[0], f->names[0]);
            break;
        case FK_USE:
            append(s, cap, "(define %s (list", f->names[0]);
            for (int n = 1; n < f->nnames; n++) append(s, cap, " %s", f->names[n]);
            append(s, cap, "))\n");
            break;
        case FK_EXPORT:
            append(s, cap, "(export");
            for (int n = 0; n < f->nnames; n++) append(s, cap, " %s", f->names[n]);
            append(s, cap, ")\n");
            break;
        case FK_IMPORT:
            if (f->ikind == IK_BEGIN) {
                append(s, cap, "(begin ");
                import_text(f, s, cap);
                append(s, cap, ")\n");
            } else if (f->ikind == IK_MACRO) {
                append(s, cap, "(define-macro imp%d_%d (lambda () (quote ", i, k);
                import_text(f, s, cap);
                append(s, cap, ")))\n(imp%d_%d)\n", i, k);
            } else {
                import_text(f, s, cap);
                append(s, cap, "\n");
            }
            break;
        case FK_NONDEF:
            append(s, cap, "(write \"N%d\")\n", i);
            break;
        case FK_PANIC:
            append(s, cap, "(define boom%d (car 5))\n", i);
            break;
        }
    }
    if (m->parse_error) append(s, cap, ")\n");
}

static void module_file(int i, char *out, size_t cap) {
    snprintf(out, cap, "%s/%sm%d.lyra", base_dir, mods[i].dir ? "sub/" : "", i);
}

// ---- The reference model of loading -----------------------------------------

typedef struct ChainEntry {
    int mod;
    char display[PATH_CAP];
} ChainEntry;

typedef struct ModelState {
    bool registered[MAX_MODS];
    // A registered module's exports (in the order recorded) and own names
    int nexp[MAX_MODS];
    char exp[MAX_MODS][MAX_NAMES * 3 + 2][NAME_CAP];
    int nown[MAX_MODS];
    char own[MAX_MODS][MAX_FORMS * 2 + MAX_NAMES * 4][NAME_CAP];
    char log[4096];
    char err[4096 + 2 * PATH_CAP];
} ModelState;

static ModelState model;

#define FAIL(...) do { snprintf(model.err, sizeof model.err, __VA_ARGS__); return false; } while (0)

static bool model_load(int j, const char *display, ChainEntry *chain, int depth);

// An import of `f`, written in a file whose displayed path is `file` (NULL
// at the REPL), binding into `bound`.
static bool model_import(const Form *f, const char *file, ChainEntry *chain, int depth, char (*bound)[NAME_CAP],
                         int *nbound) {
    char dir[PATH_CAP] = "", display[PATH_CAP];
    if (file) model_dir_of(file, dir, sizeof dir);
    model_normalize(dir, f->path, display, sizeof display);
    if (f->target == MISSING) FAIL("import: could not open \"%s\"", display);
    if (!model_load(f->target, display, chain, depth)) return false;
    int t = f->target;
    for (int k = 0; k < f->nnames; k++) {
        if (has_name(model.exp[t], model.nexp[t], f->names[k])) continue;
        char why[1024];
        if (has_name(model.own[t], model.nown[t], f->names[k])) {
            snprintf(why, sizeof why, "it is defined there but not exported");
        } else if (model.nexp[t] == 0) {
            snprintf(why, sizeof why, "it exports nothing");
        } else {
            snprintf(why, sizeof why, "it exports ");
            for (int e = 0; e < model.nexp[t]; e++) append(why, sizeof why, "%s`%s`", e ? ", " : "", model.exp[t][e]);
        }
        FAIL("import: \"%s\" does not export `%s` (%s)", display, f->names[k], why);
    }
    for (int k = 0; k < f->nnames; k++) {
        if (!has_name(bound, *nbound, f->names[k])) snprintf(bound[(*nbound)++], NAME_CAP, "%s", f->names[k]);
    }
    return true;
}

// Whether module `j` visibly defines `name` somewhere, so that it covers the
// whole file (#400). What a macro call imports isn't visible before the call
// is reached.
static bool model_declares(int j, const char *name) {
    const Mod *m = &mods[j];
    for (int k = 0; k < m->nforms; k++) {
        const Form *f = &m->forms[k];
        if ((f->kind == FK_DEF || f->kind == FK_USE) && strcmp(f->names[0], name) == 0) return true;
        if (f->kind == FK_IMPORT && f->ikind != IK_MACRO && has_name(f->names, f->nnames, name)) return true;
    }
    return false;
}

static bool model_run_form(int j, const Form *f, int index, const char *display, ChainEntry *chain, int depth,
                           char (*bound)[NAME_CAP], int *nbound, char (*exports)[NAME_CAP], int *nexports) {
    char name[NAME_CAP];
    switch (f->kind) {
    case FK_MARK:
        append(model.log, sizeof model.log, "L%d;", j);
        snprintf(name, sizeof name, "mark%d", j);
        snprintf(bound[(*nbound)++], NAME_CAP, "%s", name);
        return true;
    case FK_DEF:
        snprintf(bound[(*nbound)++], NAME_CAP, "%s", f->names[0]);
        return true;
    case FK_USE:
        for (int k = 1; k < f->nnames; k++) {
            if (has_name(bound, *nbound, f->names[k])) continue;
            if (model_declares(j, f->names[k])) FAIL("`%s` is used before its definition", f->names[k]);
            FAIL("undefined variable: `%s`", f->names[k]);
        }
        snprintf(bound[(*nbound)++], NAME_CAP, "%s", f->names[0]);
        return true;
    case FK_EXPORT:
        for (int k = 0; k < f->nnames; k++) {
            if (!has_name(exports, *nexports, f->names[k])) snprintf(exports[(*nexports)++], NAME_CAP, "%s", f->names[k]);
        }
        return true;
    case FK_IMPORT:
        if (f->ikind == IK_MACRO) {
            snprintf(name, sizeof name, "imp%d_%d", j, index);
            snprintf(bound[(*nbound)++], NAME_CAP, "%s", name);
        }
        return model_import(f, display, chain, depth + 1, bound, nbound);
    case FK_NONDEF:
        FAIL("a module may contain only definitions (define, define-macro, fn, type, export, import) at its top level, "
             "but got (write \"N%d\")",
             j);
    case FK_PANIC:
        FAIL("car expects a list, but got 5");
    }
    return true;
}

static bool model_load(int j, const char *display, ChainEntry *chain, int depth) {
    if (model.registered[j]) return true;
    for (int k = 0; k < depth; k++) {
        if (chain[k].mod != j) continue;
        // The cycle starts where `j` first appears
        char text[4096] = "";
        for (int c = k; c < depth; c++) append(text, sizeof text, "%s -> ", chain[c].display);
        FAIL("import cycle: %s%s", text, display);
    }
    Mod *m = &mods[j];
    if (m->parse_error) FAIL("import: could not parse \"%s\"", display);
    ck_assert_int_lt(depth, MAX_MODS + 1);
    chain[depth].mod = j;
    snprintf(chain[depth].display, PATH_CAP, "%s", display);
    char bound[MAX_FORMS * 2 + MAX_NAMES * 4][NAME_CAP];
    int nbound = 0;
    char exports[MAX_NAMES * 3 + 2][NAME_CAP];
    int nexports = 0;
    // Literal top-level imports first, in order; then everything else
    for (int pass = 0; pass < 2; pass++) {
        for (int k = 0; k < m->nforms; k++) {
            const Form *f = &m->forms[k];
            bool hoisted = f->kind == FK_IMPORT && f->ikind == IK_HOIST;
            if (hoisted != (pass == 0)) continue;
            if (!model_run_form(j, f, k, display, chain, depth, bound, &nbound, exports, &nexports)) return false;
        }
    }
    for (int k = 0; k < nexports; k++) {
        if (!has_name(bound, nbound, exports[k])) FAIL("export: `%s` is not defined in \"%s\"", exports[k], display);
    }
    model.registered[j] = true;
    model.nexp[j] = nexports;
    memcpy(model.exp[j], exports, sizeof(char[NAME_CAP]) * (size_t)nexports);
    model.nown[j] = nbound;
    memcpy(model.own[j], bound, sizeof(char[NAME_CAP]) * (size_t)nbound);
    return true;
}

static int model_registered_count(void) {
    int n = 0;
    for (int i = 0; i < nmods; i++) n += model.registered[i];
    return n;
}

// ---- Running a scenario -----------------------------------------------------

static void describe_scenario(char *out, size_t cap, const char *ctx) {
    out[0] = '\0';
    append(out, cap, "%s\n--- REPL: ", ctx);
    import_text(&entry, out, cap);
    append(out, cap, "\n");
    for (int i = 0; i < nmods; i++) {
        char path[256];
        module_file(i, path, sizeof path);
        append(out, cap, "--- %s:\n%s", path, sources[i]);
    }
}

static char log_path[128];

static void read_log(char *out, size_t cap) {
    FILE *f = intrinsic_print_stream();
    fflush(f);
    long n = ftell(f);
    rewind(f);
    size_t got = fread(out, 1, n < (long)cap - 1 ? (size_t)n : cap - 1, f);
    out[got] = '\0';
    // Start the next attempt's log afresh
    fclose(f);
    FILE *fresh = fopen(log_path, "w+b");
    ck_assert_ptr_nonnull(fresh);
    intrinsic_set_print_stream(fresh);
}

static int tally_ok, tally_fail, tally_cycle;

static void run_scenario(const char *ctx) {
    static char scenario[MAX_MODS * 8192 + 4096];
    for (int i = 0; i < nmods; i++) {
        render(i);
        char path[256];
        module_file(i, path, sizeof path);
        write_text(path, sources[i]);
    }
    describe_scenario(scenario, sizeof scenario, ctx);
    if (getenv("LYRA_MODULE_FUZZ_TRACE")) printf("%s\n", scenario);

    memset(&model, 0, sizeof model);
    Interp in;
    interp_init(&in);
    char src[4096] = "";
    import_text(&entry, src, sizeof src);

    for (int attempt = 0; attempt < 2; attempt++) {
        model.log[0] = model.err[0] = '\0';
        ChainEntry chain[MAX_MODS + 2];
        char bound[MAX_NAMES * 4][NAME_CAP];
        int nbound = 0;
        bool model_ok = model_import(&entry, NULL, chain, 0, bound, &nbound);

        char msg[4096] = "", log[4096];
        bool panicked = eval_catching(&in, src, msg, sizeof msg, NULL, 0);
        read_log(log, sizeof log);
        ck_assert_msg(panicked == !model_ok, "attempt %d: loader %s, model %s\n%s",
                      attempt, panicked ? msg : "succeeded", model_ok ? "succeeds" : model.err, scenario);
        if (panicked) {
            ck_assert_msg(strcmp(msg, model.err) == 0, "attempt %d: loader panicked with\n  %s\nmodel says\n  %s\n%s",
                          attempt, msg, model.err, scenario);
        }
        ck_assert_msg(strcmp(log, model.log) == 0, "attempt %d: modules ran in the order \"%s\", model says \"%s\"\n%s",
                      attempt, log, model.log, scenario);
        ck_assert_msg((int)module_loaded_count(&in.gc, in.global) == model_registered_count(),
                      "attempt %d: %d modules registered, model says %d\n%s", attempt,
                      (int)module_loaded_count(&in.gc, in.global), model_registered_count(), scenario);
        // What the import bound, or that it bound nothing (reading the
        // name then panics as undefined)
        for (int k = 0; k < entry.nnames; k++) {
            char got[1024] = "", unbound[160];
            bool p = eval_catching(&in, entry.names[k], msg, sizeof msg, got, sizeof got);
            if (model_ok) {
                ck_assert_msg(!p, "attempt %d: reading `%s` panicked: %s\n%s", attempt, entry.names[k], msg,
                              scenario);
                const char *want = repr_of(entry.names[k]);
                ck_assert_msg(strcmp(got, want) == 0, "attempt %d: `%s` is %s, model says %s\n%s", attempt,
                              entry.names[k], got, want, scenario);
            } else {
                snprintf(unbound, sizeof unbound, "undefined variable: `%s`", entry.names[k]);
                ck_assert_msg(p && strcmp(msg, unbound) == 0,
                              "attempt %d: `%s` should be unbound, but reading it gave %s\n%s", attempt,
                              entry.names[k], p ? msg : got, scenario);
            }
        }
        if (attempt == 0) {
            if (model_ok) tally_ok++;
            else tally_fail++;
            if (strncmp(model.err, "import cycle", 12) == 0) tally_cycle++;
        }
    }
    interp_free(&in);
    for (int i = 0; i < nmods; i++) {
        char path[256];
        module_file(i, path, sizeof path);
        remove(path);
    }
}

static void fuzz_graphs(uint64_t seed, int graphs, int max_mods) {
    rng_state = seed ? seed : 1;
    make_base_dirs();
    snprintf(log_path, sizeof log_path, "%s/log.txt", base_dir);
    FILE *log = fopen(log_path, "w+b");
    ck_assert_ptr_nonnull(log);
    intrinsic_set_print_stream(log);
    quiet_start();
    for (int g = 0; g < graphs; g++) {
        uint64_t state = rng_state;
        gen_graph(max_mods);
        char ctx[160];
        snprintf(ctx, sizeof ctx, "seed %llu graph %d (rng state %llu)", (unsigned long long)seed, g,
                 (unsigned long long)state);
        run_scenario(ctx);
    }
    quiet_stop();
    fclose(intrinsic_print_stream());
    intrinsic_set_print_stream(NULL);
    remove(log_path);
    char sub[96];
    snprintf(sub, sizeof sub, "%s/sub", base_dir);
    remove_dir(sub);
    remove_dir(base_dir);
}

START_TEST(test_module_graphs_match_model)
{
    tally_ok = tally_fail = tally_cycle = 0;
    // Seed 3 gives a mix: of its 12 graphs, 7 load and 5 fail, 4 of those on a cycle
    uint64_t seed = (uint64_t)env_int("LYRA_MODULE_FUZZ_SEED", 3);
    fuzz_graphs(seed, env_int("LYRA_MODULE_FUZZ_ITERS", GRAPHS_DEFAULT), env_int("LYRA_MODULE_FUZZ_MODS", 6));
    if (getenv("LYRA_MODULE_FUZZ_TRACE")) printf("ok %d, failed %d, cycles %d\n", tally_ok, tally_fail, tally_cycle);
    ck_assert_int_gt(tally_ok, 0);
    ck_assert_int_gt(tally_fail, 0);
}
END_TEST

START_TEST(test_module_graphs_match_model_long)
{
    tally_ok = tally_fail = tally_cycle = 0;
    for (uint64_t seed = 1; seed <= 4; seed++) fuzz_graphs(seed * 2654435761ULL, GRAPHS_HEAVY / 4, MAX_MODS);
#ifndef LYRA_GC_STRESS
    // The generator must reach both outcomes and cycles, or the comparison proves little
    ck_assert_int_gt(tally_ok, GRAPHS_HEAVY / 10);
    ck_assert_int_gt(tally_fail, GRAPHS_HEAVY / 10);
    ck_assert_int_gt(tally_cycle, 5);
#endif
}
END_TEST

// ---- Malformed import and export forms ----------------------------------------
// Random arguments in every position, against the documented checks, in
// their order: for `import`, the argument count, the module's type, the
// names' type, then each name (a literal or reserved word, not a symbol,
// `_`, listed twice), then the path (a NUL, empty, the file). `export` at
// the REPL checks each name the same way and then does nothing.

typedef struct Arg {
    const char *src;   // as written
    const char *repr;  // as a message shows it
    int kind;
} Arg;

enum { A_STRING, A_EMPTY, A_NUL, A_LIB, A_SYMBOL, A_UNDERSCORE, A_LITERAL, A_RESERVED_NAN, A_OTHER, A_LIST, A_NIL };

static const char *usage =
    "(import \"file.lyra\" (name ...)) or (import library (name ...))";

static Arg pick_module_arg(char *buf, size_t cap) {
    switch (rnd(10)) {
    case 0: return (Arg){"\"\"", "\"\"", A_EMPTY};
    case 1: return (Arg){"\"a\\0b.lyra\"", "\"a\\0b.lyra\"", A_NUL};
    case 2: return (Arg){"nolib_zz", "nolib_zz", A_LIB};
    case 3: return (Arg){"5", "5", A_OTHER};
    case 4: return (Arg){"(quote m)", "(quote m)", A_OTHER};
    case 5: return (Arg){"true", "true", A_OTHER};
    case 6: return (Arg){"()", "()", A_OTHER};
    case 7: return (Arg){"1.5", "1.5", A_OTHER};
    default:
        snprintf(buf, cap, "\"%s/nothere.lyra\"", base_dir);
        return (Arg){buf, buf, A_STRING};
    }
}

static Arg pick_name(void) {
    switch (rnd(18)) {
    case 0: return (Arg){"_", "_", A_UNDERSCORE};
    case 1: return (Arg){"true", "true", A_LITERAL};
    case 2: return (Arg){"false", "false", A_LITERAL};
    case 3: return (Arg){"nil", "nil", A_LITERAL};
    case 4: return (Arg){"inf", "inf", A_LITERAL};
    case 5: return (Arg){"-inf", "-inf", A_LITERAL};
    case 6: return (Arg){"@\"true\"", "true", A_LITERAL};
    case 7: return (Arg){"@\"nan\"", "nan", A_RESERVED_NAN};
    case 8: return (Arg){"5", "5", A_OTHER};
    case 9: return (Arg){"\"s\"", "\"s\"", A_OTHER};
    case 10: return (Arg){"(x)", "(x)", A_OTHER};
    case 11: return (Arg){"2.5", "2.5", A_OTHER};
    case 12: return (Arg){"@\"a b\"", "a b", A_SYMBOL};
    case 13: return (Arg){"%p", "%p", A_SYMBOL};
    case 14: return (Arg){"\xce\xbb", "\xce\xbb", A_SYMBOL};
    case 15: return (Arg){"b", "b", A_SYMBOL};
    default: return (Arg){"a", "a", A_SYMBOL};
    }
}

// The message a literal name is refused with, or NULL.
static bool name_refusal(const Arg *a, char *out, size_t cap) {
    if (a->kind == A_LITERAL) {
        snprintf(out, cap, "`%s` is a literal and can't be bound", a->repr);
        return true;
    }
    if (a->kind == A_RESERVED_NAN) {
        snprintf(out, cap, "`nan` is reserved and can't be bound: Lyra has no NaN");
        return true;
    }
    return false;
}

static void gen_import_form(char *src, size_t cap, char *want, size_t want_cap) {
    char modbuf[128];
    int argc = chance(80) ? 2 : rnd(4);
    Arg mod = pick_module_arg(modbuf, sizeof modbuf);
    int names_shape = rnd(10);  // 0: a symbol, 1: a string, 2: an int, else a list
    Arg names[6];
    int nnames = names_shape >= 3 ? rnd(5) : 0;
    for (int i = 0; i < nnames; i++) names[i] = pick_name();

    src[0] = '\0';
    append(src, cap, "(import");
    char names_src[256] = "";
    if (names_shape == 0) {
        snprintf(names_src, sizeof names_src, "x");
    } else if (names_shape == 1) {
        snprintf(names_src, sizeof names_src, "\"x\"");
    } else if (names_shape == 2) {
        snprintf(names_src, sizeof names_src, "7");
    } else {
        append(names_src, sizeof names_src, "(");
        for (int i = 0; i < nnames; i++) append(names_src, sizeof names_src, "%s%s", i ? " " : "", names[i].src);
        append(names_src, sizeof names_src, ")");
    }
    if (argc >= 1) append(src, cap, " %s", mod.src);
    if (argc >= 2) append(src, cap, " %s", names_src);
    if (argc >= 3) append(src, cap, " ()");
    append(src, cap, ")");

    if (argc != 2) {
        snprintf(want, want_cap, "import expects a module and a list of names, as %s, but got %d arguments", usage,
                 argc);
        return;
    }
    if (mod.kind == A_OTHER) {
        snprintf(want, want_cap, "import expects a file path string or a library name, as %s, but got %s", usage,
                 mod.repr);
        return;
    }
    if (names_shape < 3) {
        snprintf(want, want_cap, "import expects a list of names to import, as %s, but got %s", usage, names_src);
        return;
    }
    for (int i = 0; i < nnames; i++) {
        if (name_refusal(&names[i], want, want_cap)) return;
        if (names[i].kind == A_OTHER) {
            snprintf(want, want_cap, "import expects symbols to import, but got %s", names[i].repr);
            return;
        }
        if (names[i].kind == A_UNDERSCORE) {
            snprintf(want, want_cap, "import cannot import `_`: it is a throwaway and cannot be read");
            return;
        }
        for (int j = i + 1; j < nnames; j++) {
            if (names[j].kind == A_SYMBOL && strcmp(names[j].src, names[i].src) == 0) {
                snprintf(want, want_cap, "import: `%s` is listed twice", names[i].repr);
                return;
            }
        }
    }
    switch (mod.kind) {
    case A_NUL: snprintf(want, want_cap, "import: a path cannot contain a NUL byte"); return;
    case A_EMPTY: snprintf(want, want_cap, "import expects a file path, but got an empty string"); return;
    case A_LIB:
        snprintf(want, want_cap, "import: no library `nolib_zz` (looked for \"lib/nolib_zz.lyra\")");
        return;
    default: snprintf(want, want_cap, "import: could not open \"%s/nothere.lyra\"", base_dir); return;
    }
}

static void gen_export_form(char *src, size_t cap, char *want, size_t want_cap) {
    int n = rnd(5);
    Arg names[6];
    src[0] = '\0';
    append(src, cap, "(export");
    for (int i = 0; i < n; i++) {
        names[i] = pick_name();
        append(src, cap, " %s", names[i].src);
    }
    append(src, cap, ")");
    want[0] = '\0';  // a no-op at the REPL
    for (int i = 0; i < n; i++) {
        if (name_refusal(&names[i], want, want_cap)) return;
        if (names[i].kind == A_OTHER) {
            snprintf(want, want_cap, "export expects symbols, but got %s", names[i].repr);
            return;
        }
        if (names[i].kind == A_UNDERSCORE) {
            snprintf(want, want_cap, "export cannot export `_`: it is a throwaway and cannot be read");
            return;
        }
    }
}

static void fuzz_forms(uint64_t seed, int iterations) {
    rng_state = seed ? seed : 1;
    snprintf(base_dir, sizeof base_dir, "modfz_%d", (int)LY_GETPID());  // never created: every file is missing
    Interp in;
    interp_init(&in);
    for (int it = 0; it < iterations; it++) {
        char src[512], want[512], msg[1024], out[256];
        if (chance(70)) {
            gen_import_form(src, sizeof src, want, sizeof want);
        } else {
            gen_export_form(src, sizeof src, want, sizeof want);
        }
        bool panicked = eval_catching(&in, src, msg, sizeof msg, out, sizeof out);
        if (want[0] == '\0') {
            ck_assert_msg(!panicked, "seed %llu iter %d: %s panicked with \"%s\", expected no panic",
                          (unsigned long long)seed, it, src, msg);
            ck_assert_str_eq(out, "()");
        } else {
            ck_assert_msg(panicked, "seed %llu iter %d: %s did not panic, expected \"%s\"", (unsigned long long)seed,
                          it, src, want);
            ck_assert_msg(strcmp(msg, want) == 0, "seed %llu iter %d: %s panicked with\n  %s\nexpected\n  %s",
                          (unsigned long long)seed, it, src, msg, want);
        }
    }
    ck_assert_uint_eq(module_loaded_count(&in.gc, in.global), 0);
    interp_free(&in);
}

START_TEST(test_import_export_forms_match_model)
{
    fuzz_forms(0x93ULL, FORMS_DEFAULT);
}
END_TEST

START_TEST(test_import_export_forms_match_model_long)
{
    for (uint64_t seed = 1; seed <= 4; seed++) fuzz_forms(seed * 40503ULL, FORMS_HEAVY / 4);
}
END_TEST

// ---- Path normalization ------------------------------------------------------
// A path to a file that doesn't exist, built from `.`, `..`, empty and
// ordinary segments: the "could not open" message shows it normalized.

static void fuzz_paths(uint64_t seed, int iterations) {
    rng_state = seed ? seed : 1;
    Interp in;
    interp_init(&in);
    for (int it = 0; it < iterations; it++) {
        static const char *segs[] = {"a", "bb", "c.d", ".", "..", "", "\xc3\xa9t\xc3\xa9", "a b"};
        char path[512] = "";
#ifdef _WIN32
        // UNC and device roots (#317). The server is always `localhost`, so
        // no lookup leaves the machine; the share doesn't exist.
        static const char *roots[] = {"//localhost/nosuchshare_zz/", "\\\\localhost\\nosuchshare_zz\\",
                                      "\\\\?\\UNC\\localhost\\nosuchshare_zz\\", "\\\\?\\Q:\\",
                                      "//?/Q:/", "//./Q:/", "/", "/"};
        if (chance(30)) append(path, sizeof path, "%s", roots[rnd(sizeof roots / sizeof roots[0])]);
#else
        if (chance(15)) append(path, sizeof path, "/");
#endif
        int n = rnd(8);
        for (int i = 0; i < n; i++) {
            const char *seg = segs[rnd(sizeof segs / sizeof segs[0])];
#ifdef _WIN32
            // Never a leading double separator that isn't one of `roots`: its
            // first segment would be a server name to look up
            if (seg[0] == '\0' && strspn(path, "/\\") == strlen(path)) seg = "a";
#endif
            append(path, sizeof path, "%s", seg);
#ifdef _WIN32
            append(path, sizeof path, chance(30) ? "\\" : "/");
#else
            append(path, sizeof path, "/");
#endif
        }
        // No file is named like this, wherever the path leads
        append(path, sizeof path, "zz%d_qq.lyra", rnd(100));
        char src[1100] = "(import \"", want[1100], shown[600], msg[1100];
        append_escaped(src, sizeof src, path);
        append(src, sizeof src, "\" ())");
        model_normalize("", path, shown, sizeof shown);
        snprintf(want, sizeof want, "import: could not open \"%s\"", shown);
        bool panicked = eval_catching(&in, src, msg, sizeof msg, NULL, 0);
        ck_assert_msg(panicked && strcmp(msg, want) == 0, "seed %llu iter %d: %s gave\n  %s\nexpected\n  %s",
                      (unsigned long long)seed, it, src, panicked ? msg : "no panic", want);
    }
    interp_free(&in);
}

START_TEST(test_paths_normalize_like_model)
{
    fuzz_paths(0x214ULL, PATHS_DEFAULT);
}
END_TEST

START_TEST(test_paths_normalize_like_model_long)
{
    for (uint64_t seed = 1; seed <= 4; seed++) fuzz_paths(seed * 7919ULL, PATHS_HEAVY / 4);
}
END_TEST

// ---- Loading near the end of the stack -----------------------------------------
// Every module load parses the module; with the stack nearly used up, the
// parser's own guard can trip inside the parse. Whatever the stack left,
// loading must either work or panic with the stack-overflow message: never
// crash, and never call a good file unparseable (before #316 it did both).
// The prelude's own parses are swept in test_eval_env.c.

typedef struct LoadAttempt {
    Interp in;
    Value *import_form, *name;
    Value *loaded;  // what the import bound `name` to, or NULL
} LoadAttempt;

static void load_body(void *arg) {
    LoadAttempt *a = arg;
    // A context of its own (#346), so that each attempt loads the module anew
    Closure *context = module_new_context(&a->in.gc, a->in.global);
    size_t roots = gc_root_depth(&a->in.gc);
    GC_ROOT(&a->in.gc, context);
    eval_top_level(&a->in.gc, context, a->import_form);
    a->loaded = get_own_var(context, a->name->data.as_symbol);
    gc_root_restore(&a->in.gc, roots);
}

static bool load_attempt(void *arg, int budget) {
    LoadAttempt *a = arg;
    a->loaded = NULL;
    bool overflowed = overflows_stack_budget(&a->in.gc, budget, load_body, a);
    ck_assert_msg(overflowed || a->loaded != NULL, "budget %d: the import neither panicked nor bound its name", budget);
    return overflowed;
}

START_TEST(test_load_near_stack_limit)
{
    make_base_dirs();
    char path[128];
    snprintf(path, sizeof path, "%s/leaf.lyra", base_dir);
    // Nested so that parsing it goes deeper than the evaluation before it,
    // whatever the build's frame sizes: some budgets then run out in the parse
    write_text(path, "(export v)\n(define v '((((((((((((((((1)))))))))))))))))\n");
    char src[256];
    snprintf(src, sizeof src, "(import \"%s\" (v))", path);

    LoadAttempt a;
    interp_init(&a.in);
    a.import_form = parse(&a.in.gc, src);
    ck_assert_ptr_nonnull(a.import_form);
    GC_ROOT(&a.in.gc, a.import_form);
    a.name = parse(&a.in.gc, "v");
    ck_assert_ptr_nonnull(a.name);
    GC_ROOT(&a.in.gc, a.name);

    // The parser says on stderr that it ran out of stack, which is how the
    // sweep is known to have reached it
    char stderr_path[128];
    snprintf(stderr_path, sizeof stderr_path, "%s/stderr.txt", base_dir);
    FILE *log = fopen(stderr_path, "w+b");
    ck_assert_ptr_nonnull(log);
    redirect_stderr(LY_FILENO(log));
    sweep_stack_budgets(load_attempt, &a);
    quiet_stop();
    bool in_parser = false;
    char line[256];
    rewind(log);
    while (fgets(line, sizeof line, log)) {
        if (strstr(line, "Parse error: nesting too deep") != NULL) in_parser = true;
    }
    fclose(log);
    ck_assert_msg(in_parser, "no budget ran out of stack inside the module's parse");

    interp_free(&a.in);
    remove(stderr_path);
    remove(path);
    snprintf(path, sizeof path, "%s/sub", base_dir);
    remove_dir(path);
    remove_dir(base_dir);
}
END_TEST

static Suite *module_fuzz_suite(void) {
    Suite *s = suite_create("ModuleFuzz");
    TCase *tc = tcase_create("ModuleFuzz");
    tcase_set_timeout(tc, 60);
    tcase_add_test(tc, test_module_graphs_match_model);
    tcase_add_test(tc, test_import_export_forms_match_model);
    tcase_add_test(tc, test_paths_normalize_like_model);
    tcase_add_test(tc, test_load_near_stack_limit);
    suite_add_tcase(s, tc);

    TCase *heavy = tcase_create("ModuleFuzzHeavy");
    tcase_set_tags(heavy, TEST_TIER_HEAVY);
    tcase_set_timeout(heavy, 1800);
    tcase_add_test(heavy, test_module_graphs_match_model_long);
    tcase_add_test(heavy, test_import_export_forms_match_model_long);
    tcase_add_test(heavy, test_paths_normalize_like_model_long);
    suite_add_tcase(s, heavy);
    return s;
}

int main(int argc, char **argv) {
    SRunner *sr = srunner_create(module_fuzz_suite());
    int failed = run_test_tier(sr, argc, argv);
    srunner_free(sr);
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
