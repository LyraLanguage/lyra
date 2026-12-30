// Names in macro templates: see names.h.

#include "eval/names.h"
#include "eval/closure.h"
#include "eval/rebuild.h"
#include "panic/stack_guard.h"
#include "types/boolean.h"
#include "types/champ.h"
#include "types/list.h"
#include "types/repr.h"
#include "types/srcpos.h"
#include "types/symbol.h"
#include "gc/heap.h"
#include <inttypes.h>
#include <stdlib.h>

// ---- Modules -------------------------------------------------------------------

typedef struct Module {
    Closure *frame;   // NULL once it is freed
    uint64_t uses;    // how many macro uses its code has had
    uint16_t source;  // its file (srcpos_source_id), 0 if none
    bool tracked;
} Module;

static Module *modules = NULL;  // modules[number]; modules[0] unused
static uint32_t module_count = 1;
static uint32_t module_capacity = 0;

void name_module_new(Closure *frame) {
    if (module_count >= module_capacity) {
        uint32_t capacity = module_capacity ? module_capacity * 2 : 64;
        Module *grown = realloc(modules, capacity * sizeof *grown);
        if (grown == NULL) gc_abort("lyra: out of memory numbering modules");
        modules = grown;
        module_capacity = capacity;
    }
    modules[module_count] = (Module){.frame = frame};
    frame->module = module_count++;
}

void name_module_freed(uint32_t number) {
    modules[number].frame = NULL;
}

void name_module_set_file(Closure *frame, const char *path) {
    if (frame->module != 0) modules[frame->module].source = srcpos_source_id(path);
}

void name_module_set_tracked(Closure *frame) {
    if (frame->module != 0) modules[frame->module].tracked = true;
}

uint32_t name_module_of(const Closure *closure) {
    while (closure != NULL && closure->module == 0) closure = closure->parent;
    return closure != NULL ? closure->module : 0;
}

// ---- Uses of macros ------------------------------------------------------------

MacroUse macro_use_current = {0, 0};

MacroUse macro_use_open(const Closure *closure) {
    MacroUse use = {name_module_of(closure), 0};
    if (use.file != 0) use.number = ++modules[use.file].uses;
    return use;
}

// ---- Keys ----------------------------------------------------------------------

static size_t suffix_length(NameTag tag) {
    return tag == NAME_MARKED ? NAME_MARK_SUFFIX : tag == NAME_PINNED ? NAME_PIN_SUFFIX : 0;
}

UT_string name_untag(const UT_string *key) {
    UT_string view = *key;
    view.i -= suffix_length(name_tag(key));
    return view;
}

static uint32_t home_number(const UT_string *key) {
    uint32_t number;
    memcpy(&number, key->d + key->i - suffix_length(name_tag(key)) + 1, sizeof number);
    return number;
}

Closure *name_home(const UT_string *key) {
    return modules[home_number(key)].frame;
}

// A symbol whose key is `key` and then `suffix`, positioned like `like`, which
// keeps `key` alive.
static Value *symbol_with(GC *gc, const UT_string *key, const char *suffix, size_t length, Value *like) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, like);
    UT_string *made = gc_alloc_string(gc);
    utstring_bincpy(made, key->d, key->i);
    if (length > 0) utstring_bincpy(made, suffix, length);
    Value *result = make_symbol(gc, made);
    srcpos_set(result, srcpos_of(like));
    gc_root_restore(gc, roots);
    return result;
}

Value *name_mark(GC *gc, Value *sym, uint32_t home, MacroUse use) {
    char suffix[NAME_MARK_SUFFIX] = {0};
    memcpy(suffix + 1, &home, sizeof home);
    memcpy(suffix + 5, &use.file, sizeof use.file);
    memcpy(suffix + 9, &use.number, sizeof use.number);
    suffix[NAME_MARK_SUFFIX - 1] = NAME_MARKED;
    return symbol_with(gc, sym->data.as_symbol, suffix, sizeof suffix, sym);
}

Value *name_pin(GC *gc, const UT_string *key, Closure *home, Closure *binding, Value *like) {
    // One of the prelude's names is the prelude's whoever uses it, so that two
    // modules' `+` are equal. But the REPL and contexts may define it later, for
    // code already expanded too: there it stays the module's own `+`.
    uint32_t module = name_module_of(home);
    if (binding->module != 0 && modules[module].tracked) module = binding->module;
    char suffix[NAME_PIN_SUFFIX] = {0};
    memcpy(suffix + 1, &module, sizeof module);
    suffix[NAME_PIN_SUFFIX - 1] = NAME_PINNED;
    return symbol_with(gc, key, suffix, sizeof suffix, like);
}

// `key` without any tags, as a view.
static UT_string untag_all(const UT_string *key) {
    UT_string view = *key;
    while (name_tag(&view) != NAME_PLAIN) view = name_untag(&view);
    return view;
}

Value *name_datum(GC *gc, Value *sym) {
    if (name_tag(sym->data.as_symbol) == NAME_PLAIN) return sym;
    UT_string plain = untag_all(sym->data.as_symbol);
    return symbol_with(gc, &plain, NULL, 0, sym);
}

static bool same_key(const UT_string *a, const UT_string *b) {
    return a->i == b->i && memcmp(a->d, b->d, a->i) == 0;
}

bool name_is(const UT_string *key, const UT_string *name) {
    UT_string view = *key;
    while (!same_key(&view, name)) {
        if (name_tag(&view) == NAME_PLAIN) return false;
        view = name_untag(&view);
    }
    return true;
}

static bool is_private_of(const UT_string *bound, const UT_string *key) {
    if (name_tag(bound) == NAME_PLAIN) return false;
    UT_string plain = untag_all(bound);
    return same_key(&plain, key);
}

bool name_has_private(const Closure *closure, const UT_string *key) {
    for (; closure != NULL; closure = closure->parent) {
        for (size_t i = 0; i < closure->count; i++) {
            if (is_private_of(closure->slots[i].key, key)) return true;
        }
        for (const Variable *v = closure->defs; v != NULL; v = v->hh.next) {
            // The loader's own keys (KEY_DEFINED) end in the name's too, but
            // start with their own text
            if (is_private_of(v->key, key)) return true;
        }
    }
    return false;
}

// ---- Rewriting the names in a form ---------------------------------------------

// `form` with every symbol replaced by what `rewrite` gives for it. Shares what
// doesn't change.
typedef Value *(*Rewrite)(GC *gc, Value *sym, void *ctx);

static Value *rewrite_names(GC *gc, Value *form, Rewrite rewrite, void *ctx) {
    stack_guard_check();
    if (form->type == TYPE_SYMBOL) return gc_is_static_value(form) ? form : rewrite(gc, form, ctx);
    if (form->type != TYPE_CONS || is_nil(form)) return form;
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (Value *cell = form; cell->type == TYPE_CONS && !is_nil(cell); cell = list_tail(cell)) {
        rebuild_set(gc, &rb, cell, rewrite_names(gc, list_head(cell), rewrite, ctx));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

static Value *rewrite_datum(GC *gc, Value *sym, void *ctx) {
    (void)ctx;
    return name_datum(gc, sym);
}

Value *name_datum_all(GC *gc, Value *form) {
    return rewrite_names(gc, form, rewrite_datum, NULL);
}

// ---- Printing ------------------------------------------------------------------

static bool has_tagged(Value *form) {
    stack_guard_check();
    if (form->type == TYPE_SYMBOL) return name_tag(form->data.as_symbol) != NAME_PLAIN;
    if (form->type != TYPE_CONS) return false;
    for (; form->type == TYPE_CONS && !is_nil(form); form = list_tail(form)) {
        if (has_tagged(list_head(form))) return true;
    }
    return false;
}

typedef struct PlainCode {
    Closure *closure;  // or NULL
    ChampNode *names;  // each name without tags -> the symbol the form has it as, or false: it may not be plain
    ChampNode *bound;  // marked names the form binds -> true, or false if that isn't known
} PlainCode;

static void note_name(GC *gc, PlainCode *code, Value *datum, Value *as) {
    code->names = champ_insert(gc, code->names, datum, as, champ_hash(datum));
}

// Collect the names in `form`, finding the ones that two different symbols have.
static Value *collect_name(GC *gc, Value *sym, void *ctx) {
    PlainCode *code = ctx;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    Value *datum = name_datum(gc, sym);
    GC_ROOT(gc, datum);
    Value **entry = champ_lookup(code->names, datum, champ_hash(datum));
    if (entry == NULL) {
        note_name(gc, code, datum, sym);
    } else if (entry[1]->type == TYPE_SYMBOL && !symbol_eq(entry[1], sym)) {
        note_name(gc, code, datum, FALSE);
    }
    gc_root_restore(gc, roots);
    return sym;
}

static bool spelled(Value *sym, const char *name) {
    return sym->type == TYPE_SYMBOL && strcmp(utstring_body(sym->data.as_symbol), name) == 0;
}

// A name that `form` defines itself stays as it is: written plainly, it would
// look like a definition the code around can use.
static void collect_defined(GC *gc, PlainCode *code, Value *form) {
    stack_guard_check();
    if (form->type != TYPE_CONS || is_nil(form)) return;
    Value *head = list_head(form), *args = list_tail(form);
    if (args->type != TYPE_CONS || is_nil(args)) return;
    if (spelled(head, "begin")) {
        for (; args->type == TYPE_CONS && !is_nil(args); args = list_tail(args)) {
            collect_defined(gc, code, list_head(args));
        }
    } else if (spelled(head, "define") || spelled(head, "define-macro") || spelled(head, "fn")) {
        Value *name = list_head(args);
        if (name->type != TYPE_SYMBOL || name_tag(name->data.as_symbol) == NAME_PLAIN) return;
        size_t roots = gc_root_depth(gc);
        Value *datum = name_datum(gc, name);
        GC_ROOT(gc, datum);
        note_name(gc, code, datum, FALSE);
        gc_root_restore(gc, roots);
    }
}

// Whether `head` calls the prelude's `fn`.
static bool is_prelude_fn_macro(Closure *closure, Value *head) {
    if (!spelled(head, "fn")) return false;
    Closure *binding = find_binding_closure(closure, head->data.as_symbol);
    return binding != NULL && binding->parent == NULL;
}

static Value *note_maybe_bound(GC *gc, Value *sym, void *ctx) {
    PlainCode *code = ctx;
    if (name_tag(sym->data.as_symbol) == NAME_MARKED) {
        code->bound = champ_insert(gc, code->bound, sym, FALSE, champ_hash(sym));
    }
    return sym;
}

static Value *note_bound(GC *gc, Value *sym, void *ctx) {
    PlainCode *code = ctx;
    if (champ_lookup(code->bound, sym, champ_hash(sym)) != NULL) return sym;
    if (name_tag(sym->data.as_symbol) == NAME_MARKED) {
        code->bound = champ_insert(gc, code->bound, sym, TRUE, champ_hash(sym));
    }
    return sym;
}

// Find the marked names that `form` binds: only those are private to the use of
// the macro, the others mean the module's. What a macro call in it binds isn't
// known before that is expanded.
static void collect_bound(GC *gc, PlainCode *code, Value *form) {
    stack_guard_check();
    if (form->type != TYPE_CONS || is_nil(form)) return;
    Value *head = list_head(form), *args = list_tail(form);
    if (args->type == TYPE_CONS && !is_nil(args) && head->type == TYPE_SYMBOL) {
        Value *first = list_head(args);
        Value *value = get_var(code->closure, head->data.as_symbol);
        if (spelled(head, "quote")) return;
        if (spelled(head, "let") || spelled(head, "match")) {
            // The names of the bindings, the patterns of the clauses
            Value *items = spelled(head, "let") ? first : list_tail(args);
            for (; items->type == TYPE_CONS && !is_nil(items); items = list_tail(items)) {
                Value *item = list_head(items);
                if (item->type == TYPE_CONS && !is_nil(item)) rewrite_names(gc, list_head(item), note_bound, code);
            }
        } else if (spelled(head, "lambda") || spelled(head, "define") || spelled(head, "define-macro")) {
            rewrite_names(gc, first, note_bound, code);
        } else if (is_prelude_fn_macro(code->closure, head)) {
            rewrite_names(gc, first, note_bound, code);
            Value *rest = list_tail(args);
            if (rest->type == TYPE_CONS && !is_nil(rest)) rewrite_names(gc, list_head(rest), note_bound, code);
        } else if (spelled(head, "quasiquote") || spelled(head, "import") ||
                   (value != NULL && value->type == TYPE_MACRO && value->data.as_macro->type == DERIVED_MACRO)) {
            rewrite_names(gc, args, note_maybe_bound, code);
            return;
        }
    }
    for (; form->type == TYPE_CONS && !is_nil(form); form = list_tail(form)) collect_bound(gc, code, list_head(form));
}

// Whether `key` and the plain `plain` mean the same in `closure`. A name bound
// nowhere is one that the form around it binds.
static bool same_meaning(Closure *closure, UT_string *key, UT_string *plain) {
    if (closure == NULL) return true;
    Closure *binding = find_binding_closure(closure, key);
    if (binding == NULL) return true;
    if (binding != find_binding_closure(closure, plain)) return false;
    Closure *home = closure;
    UT_string view = name_locate(&home, key);
    return same_key(&view, plain);
}

static Value *plain_name(GC *gc, Value *sym, void *ctx) {
    PlainCode *code = ctx;
    if (name_tag(sym->data.as_symbol) == NAME_PLAIN) return sym;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, sym);
    Value *datum = name_datum(gc, sym);
    gc_root_restore(gc, roots);
    Value **entry = champ_lookup(code->names, datum, champ_hash(datum));
    Value **bound = champ_lookup(code->bound, sym, champ_hash(sym));
    bool is_private = bound != NULL && bound[1] == TRUE;
    if (entry[1]->type == TYPE_SYMBOL &&
        (is_private || same_meaning(code->closure, sym->data.as_symbol, datum->data.as_symbol))) {
        return datum;
    }
    // Shown with its tag. If it is the module's, say so (name_repr).
    if (code->closure == NULL || bound != NULL || name_tag(sym->data.as_symbol) != NAME_MARKED) return sym;
    Closure *home = code->closure;
    UT_string view = name_locate(&home, sym->data.as_symbol);
    if (same_key(&view, sym->data.as_symbol)) return sym;  // defined for this use of the macro
    Closure *binding = find_binding_closure(home, &view);
    return binding != NULL ? name_pin(gc, &view, home, binding, sym) : sym;
}

Value *name_plain_code(GC *gc, Closure *closure, Value *form) {
    if (!has_tagged(form)) return form;
    PlainCode code = {closure, champ_empty(CHAMP_DICT_STRIDE), champ_empty(CHAMP_DICT_STRIDE)};
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, form);
    GC_ROOT(gc, code.closure);
    GC_ROOT(gc, code.names);
    GC_ROOT(gc, code.bound);
    rewrite_names(gc, form, collect_name, &code);  // changes nothing
    collect_defined(gc, &code, form);
    if (closure != NULL) collect_bound(gc, &code, form);
    Value *result = rewrite_names(gc, form, plain_name, &code);
    gc_root_restore(gc, roots);
    return result;
}

UT_string *repr_code(GC *gc, Closure *closure, Value *form) {
    return repr(gc, name_plain_code(gc, closure, form));
}

void name_repr(const UT_string *key, UT_string *out) {
    // utstring_body stops at the first tag's NUL: the name as written
    utstring_printf(out, "<name");
    if (utstring_body(key)[0] != '\0') utstring_printf(out, " %s", utstring_body(key));
    UT_string view = *key;
    Closure *home = NULL;
    if (name_tag(&view) == NAME_PINNED) {
        home = name_home(&view);
        view = name_untag(&view);
    }
    if (name_tag(&view) == NAME_MARKED) {
        // Written by one use of a macro, and not known to be the module's
        uint64_t number;
        memcpy(&number, view.d + view.i - 9, sizeof number);
        utstring_printf(out, " %" PRIu64, number);
    } else if (home != NULL) {
        // A name in a template that a template wrote is found from the file of
        // the inner one, so show the file of the binding
        Closure *binding = find_binding_closure(home, &view);
        uint16_t source = modules[name_module_of(binding != NULL ? binding : home)].source;
        if (binding != NULL && binding->parent == NULL) {
            utstring_printf(out, " prelude");
        } else if (source != 0) {
            utstring_printf(out, " \"%s\"", srcpos_source_name(source));
        }
    }
    utstring_printf(out, ">");
}
