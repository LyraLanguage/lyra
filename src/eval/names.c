// Names in macro templates: see names.h.

#include "eval/names.h"
#include "eval/closure.h"
#include "eval/rebuild.h"
#include "panic/stack_guard.h"
#include "types/list.h"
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

UT_string name_spelling(const UT_string *key) {
    UT_string view = *key;
    while (name_tag(&view) != NAME_PLAIN) view = name_untag(&view);
    return view;
}

Value *name_datum(GC *gc, Value *sym) {
    if (name_tag(sym->data.as_symbol) == NAME_PLAIN) return sym;
    UT_string plain = name_spelling(sym->data.as_symbol);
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

bool name_spelled(Value *value, const char *text) {
    if (value->type != TYPE_SYMBOL) return false;
    UT_string plain = name_spelling(value->data.as_symbol);
    return utstring_len(&plain) == strlen(text) && memcmp(plain.d, text, plain.i) == 0;
}

static uint64_t use_number(const UT_string *marked) {
    uint64_t number;
    memcpy(&number, marked->d + marked->i - 9, sizeof number);
    return number;
}

bool name_same_written(const UT_string *a, const UT_string *b) {
    UT_string x = *a, y = *b;
    for (NameTag tag; (tag = name_tag(&x)) != NAME_PLAIN; x = name_untag(&x), y = name_untag(&y)) {
        if (name_tag(&y) != tag || modules[home_number(&x)].source != modules[home_number(&y)].source) return false;
        if (tag == NAME_MARKED && use_number(&x) != use_number(&y)) return false;
    }
    return same_key(&x, &y);
}

Value *name_like(GC *gc, Value *sym, Value *like) {
    UT_string plain = name_spelling(sym->data.as_symbol), other = name_spelling(like->data.as_symbol);
    size_t length = like->data.as_symbol->i - other.i;
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, like);
    Value *result = symbol_with(gc, &plain, like->data.as_symbol->d + other.i, length, sym);
    gc_root_restore(gc, roots);
    return result;
}

static bool is_private_of(const UT_string *bound, const UT_string *key) {
    if (name_tag(bound) == NAME_PLAIN) return false;
    UT_string plain = name_spelling(bound);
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

Value *name_rewrite(GC *gc, Value *form, NameRewrite rewrite, void *ctx) {
    stack_guard_check();
    if (form->type == TYPE_SYMBOL) return gc_is_static_value(form) ? form : rewrite(gc, form, ctx);
    if (form->type != TYPE_CONS || is_nil(form)) return form;
    Rebuild rb = rebuild_start(form);
    size_t roots = gc_root_depth(gc);
    rebuild_root(gc, &rb);
    for (Value *cell = form; cell->type == TYPE_CONS && !is_nil(cell); cell = list_tail(cell)) {
        rebuild_set(gc, &rb, cell, name_rewrite(gc, list_head(cell), rewrite, ctx));
    }
    gc_root_restore(gc, roots);
    return rebuild_done(&rb);
}

static Value *rewrite_datum(GC *gc, Value *sym, void *ctx) {
    (void)ctx;
    return name_datum(gc, sym);
}

Value *name_datum_all(GC *gc, Value *form) {
    return name_rewrite(gc, form, rewrite_datum, NULL);
}

// ---- Printing ------------------------------------------------------------------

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
        utstring_printf(out, " %" PRIu64, use_number(&view));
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

const char *name_hint(GC *gc, const UT_string *key, const char *purpose) {
    UT_string *hint = gc_alloc_string(gc);
    utstring_printf(hint, "write `,'%s` in the template %s", utstring_body(key), purpose);
    return utstring_body(hint);
}
