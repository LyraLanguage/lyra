#pragma once

// Names in macro templates (#231, #405).
//
// A name written in a macro's template means what it means where the template
// is written, and a name the template binds is private to that use of the
// macro. Both come from what is attached to the symbol's identity key
// (types/symbol.h), as a suffix after a NUL:
//
//   - A *marked* name is what quasiquote makes of a template's literal symbol
//     while a transformer runs: the name, the module the template is in, and
//     which use of a macro wrote it. Equal only to the same name from the same
//     use, so it can bind a variable or a definition of its own. A marked name
//     that goes through another template is marked again, on the outside.
//   - A *pinned* name is a marked one that nothing around it binds, once the
//     expander (body.c) knows that: that binding of that module, whichever use
//     it came from. Its lookup goes straight to the module.
//
// Modules are numbered as they are made and uses are counted per file, never
// stored as addresses, so the same program gets the same keys every time.

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "types/value.h"
#include "gc/gc.h"

// ---- Modules -------------------------------------------------------------------
// Here a module is any top-level frame: a file's, the REPL's, an evaluation
// context's, or the prelude's root. The table is process-wide, like the source
// ids of types/srcpos.h, and doesn't keep a frame alive by itself: the
// collector does, for the modules of every marked or pinned symbol it reaches.

// Number `frame`, a new top-level frame (Closure.module). Numbers aren't reused.
void name_module_new(Closure *frame);

// `frame` is module `number`'s frame no more: it is being freed.
void name_module_freed(uint32_t number);

// The file `frame` is the top level of, for printing its names. None for the
// REPL, `-c` code and contexts.
void name_module_set_file(Closure *frame, const char *path);

// No name can be defined twice in `frame` (module_track_definitions).
void name_module_set_tracked(Closure *frame);

// The module that code in `closure` is written in: the number of the nearest
// numbered frame, 0 if there is none.
uint32_t name_module_of(const Closure *closure);

// ---- Uses of macros ------------------------------------------------------------

// One use of a macro: the `number`th in module `file`, from 1.
typedef struct MacroUse {
    uint32_t file;  // 0: no transformer is running
    uint64_t number;
} MacroUse;

// The use whose transformer is running. Restored by a panic (panic.h).
extern MacroUse macro_use_current;

// A new use, by a call in `closure`.
MacroUse macro_use_open(const Closure *closure);

// ---- Keys ----------------------------------------------------------------------

typedef enum NameTag {
    NAME_PLAIN = 0,  // an ordinary symbol, or one from `gensym` or `unique`
    NAME_MARKED = 1,
    NAME_PINNED = 2
} NameTag;

// The suffixes: NUL, the module (4 bytes), for a mark the use's file (4) and
// number (8), then the NameTag. No other key ends that way: an interned one
// has no NUL, and what follows it in the others ends in a digit or a letter.
#define NAME_PIN_SUFFIX 6
#define NAME_MARK_SUFFIX 18

// The outermost tag of `key`. Inline: every variable lookup asks.
static inline NameTag name_tag(const UT_string *key) {
    size_t n = key->i;
    if (n < NAME_PIN_SUFFIX) return NAME_PLAIN;
    char last = key->d[n - 1];
    if (last == NAME_PINNED) return key->d[n - NAME_PIN_SUFFIX] == '\0' ? NAME_PINNED : NAME_PLAIN;
    if (last != NAME_MARKED || n < NAME_MARK_SUFFIX) return NAME_PLAIN;
    return key->d[n - NAME_MARK_SUFFIX] == '\0' ? NAME_MARKED : NAME_PLAIN;
}

// The tagged `key` without its outermost tag, as a view of the same bytes: only
// for looking up and comparing, never to be stored.
UT_string name_untag(const UT_string *key);

// The frame of the module the outermost tag of `key` names.
Closure *name_home(const UT_string *key);

// The symbol `sym`, written in a template in module `home`, marked with `use`.
Value *name_mark(GC *gc, Value *sym, uint32_t home, MacroUse use);

// The key `key`, looked up from `home`, whose binding is in `binding`, as a
// pinned symbol with the position of `like`.
Value *name_pin(GC *gc, const UT_string *key, Closure *home, Closure *binding, Value *like);

// `sym` as data: without its tags, the symbol its author wrote.
Value *name_datum(GC *gc, Value *sym);

// `key` without any tags: the name as its author wrote it. A view, as from
// name_untag.
UT_string name_spelling(const UT_string *key);

// `form` with every symbol in it, however deep in lists, replaced by what
// `rewrite` gives for it. Shares what doesn't change.
typedef Value *(*NameRewrite)(GC *gc, Value *sym, void *ctx);
Value *name_rewrite(GC *gc, Value *form, NameRewrite rewrite, void *ctx);

// `form` as data: with every symbol in it, however deep in lists, as data.
// Shares what doesn't change.
Value *name_datum_all(GC *gc, Value *form);

// Whether `key` is `name`, or `name` with tags.
bool name_is(const UT_string *key, const UT_string *name);

// Whether `value` is a symbol spelled `text`, with tags or without: for the
// words of a form's syntax that aren't special forms' names.
bool name_spelled(Value *value, const char *text);

// Whether `a` and `b` are the same name, also if the files that tagged them
// were loaded once for each: the same spelling, from the same use of a macro.
bool name_same_written(const UT_string *a, const UT_string *b);

// The name `sym` as the author of the symbol `like` would write it there: with
// that one's tags.
Value *name_like(GC *gc, Value *sym, Value *like);

// Whether `closure` or a frame around it binds a name that a template wrote,
// spelled like the plain `key`: a definition private to a use of a macro.
bool name_has_private(const Closure *closure, const UT_string *key);

// ---- Printing ------------------------------------------------------------------

// The code `form` for people (plain_code.c): each name spelled the same way is
// plain, unless reading the form in `closure` would then give one of them
// another meaning, or `form` defines it for a use of a macro only (and the
// plain name stays undefined). A name left tagged is pinned if it is a
// module's. `closure` may be NULL for a message about a form's shape, where
// only two different names spelled the same are kept apart.
Value *name_plain_code(GC *gc, Closure *closure, Value *form);

// The repr of name_plain_code, cut for a message as repr_of cuts it. Valid
// until the next allocation.
const char *code_of(GC *gc, Closure *closure, Value *form);

// The hint of a message about the name `key` in a template, for which the macro's
// author may have meant the caller's: "write `,'key` in the template " and then
// `purpose`. Valid until the next allocation.
const char *name_hint(GC *gc, const UT_string *key, const char *purpose);

// The repr of name_plain_code.
UT_string *repr_code(GC *gc, Closure *closure, Value *form);

// Append the printed form of a tagged key: `<name helper "m/chk.lyra">` or
// `<name + prelude>` for a pinned one, `<name t 3>` for a marked one, which use
// 3 wrote. name_plain_code pins the names it can tell are a module's.
void name_repr(const UT_string *key, UT_string *out);
