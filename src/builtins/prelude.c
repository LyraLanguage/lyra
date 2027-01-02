#include "builtins/prelude.h"
#include "eval/closure.h"
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "builtins/intrinsics_type.h"
#include "types/boolean.h"
#include "types/list.h"
#include "types/macro.h"
#include "types/function.h"
#include "eval/eval.h"
#include "eval/body.h"
#include "doc/doc.h"
#include "reader/parser.h"
#include "panic/panic.h"
#include "panic/stack_guard.h"
#include <string.h>

void define_intrinsic_value(GC *gc, Closure *closure, char *key, Value *value) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    GC_ROOT(gc, value);
    UT_string *ut_key = gc_alloc_string(gc);
    utstring_printf(ut_key, "%s", key);
    if (value->type == TYPE_MACRO && value->data.as_macro->name == NULL) {
        value->data.as_macro->name = ut_key;  // for messages (value.h)
    }

    set_var(gc, closure, ut_key, value);
    gc_root_restore(gc, roots);
}

void define_intrinsic_macro(GC *gc, Closure *closure, char *key, Intrinsic intrinsic_macro) {
    Value *value = make_intrinsic_macro(gc, intrinsic_macro);
    define_intrinsic_value(gc, closure, key, value);
}

void define_intrinsic_function(GC *gc, Closure *closure, char *key, Intrinsic intrinsic_function) {
    Value *value = make_intrinsic_function(gc, intrinsic_function);
    define_intrinsic_value(gc, closure, key, value);
}

// Evaluate one form of the prelude's Lyra source. It is read without source
// positions (types/srcpos.h, #66): a position inside the prelude's text
// means nothing to a user, and code without positions leaves an error
// reported at the user's own call (into `map`, or of a macro such as `fn`).
//
// The prelude runs once, when the interpreter's program
// is made (module_new_program; modules and contexts share it, #346), so on
// a shallow stack; but should the stack run out while this text is read
// (#316), that is a stack overflow, and panics as one, not as an error in
// text the user never wrote. Any other failure is an interpreter bug.
static Value *prelude_eval(GC *gc, Closure *closure, const char *code) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    ParseSource src;
    parse_source_init(&src, code, strlen(code));
    src.positions = false;
    src.source_id = srcpos_source_id("<prelude>");  // for a syntax error in it
    ParseStatus status;
    Value *form = parse_next(gc, &src, &status, panic_diagnostic());
    if (status == PARSE_TOO_DEEP) stack_guard_overflow();
    if (status != PARSE_OK) lyra_panic_unreadable(NULL);
    gc_root_restore(gc, roots);
    return eval_top_level(gc, closure, form);
}

// (refuse name what v): panic that `name` expects `what`, but got `v`. For the
// list functions written in Lyra below; no program can name it.
static Value *intrinsic_refuse(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // `name` and `what` are strings, from the prelude's own calls
    panic_expected(gc, utstring_body(list_index(args, 0)->data.as_string),
                   utstring_body(list_index(args, 1)->data.as_string), list_index(args, 2));
}

// Bind in `to` what `name` is bound to in `from`
static void copy_binding(GC *gc, Closure *from, Closure *to, char *name) {
    UT_string *key = gc_alloc_string(gc);
    utstring_printf(key, "%s", name);
    define_intrinsic_value(gc, to, name, get_own_var(from, key));
}

// `foldl`, `reverse`, `foldr`, `map` and `filter`. The list comes first in all
// but `reverse`, which has nothing else (#478). Each checks it before using it,
// so that a call with the function first complains by the name the user wrote,
// not as `car` or `cdr` further in. (`is-list` is true for nil.) They are
// defined in a frame of their own, under `closure`, which keeps their helpers
// out of every program's sight, and then bound in `closure` like any other.
// Each checks once and calls the helpers, so that no check is paid twice.
static void define_list_functions(GC *gc, Closure *closure) {
    size_t roots = gc_root_depth(gc);
    Closure *own = make_closure(gc, closure);
    GC_ROOT(gc, own);
    define_intrinsic_function(gc, own, "refuse", &intrinsic_refuse);
    // What the loops call for each element, so that finding one there costs
    // what it would without `own` in between
    char *per_element[] = {"is-nil", "car", "cdr", "cons"};
    for (size_t i = 0; i < sizeof per_element / sizeof per_element[0]; i++) {
        copy_binding(gc, closure, own, per_element[i]);
    }

    // foldl's loop
    prelude_eval(gc, own,
        "(fn walk (lst f acc) "
        "  (if (is-nil lst) "
        "    acc "
        "    (walk (cdr lst) f (f acc (car lst)))))"
    );

    prelude_eval(gc, own, "(fn push (acc item) (cons item acc))");

    prelude_eval(gc, own,
        "(fn foldl (lst f acc) "
        "  (if (is-list lst)"
        "    (walk lst f acc)"
        "    (refuse \"foldl\" \"a list as its first argument\" lst)))"
    );

    prelude_eval(gc, own,
        "(fn reverse (lst)"
        "  (if (is-list lst)"
        "    (walk lst push nil)"
        "    (refuse \"reverse\" \"a list\" lst)))"
    );

    // foldr is foldl over the reversed list, so it runs in constant stack
    // (#278); f still applies to the last element first, as (f elem acc).
    prelude_eval(gc, own,
        "(fn foldr (lst f acc) "
        "  (if (is-list lst)"
        "    (walk (walk lst push nil) (lambda (a item) (f item a)) acc)"
        "    (refuse \"foldr\" \"a list as its first argument\" lst)))"
    );

    prelude_eval(gc, own,
        "(fn map (lst f) "
        "  (if (is-list lst)"
        "    (walk (walk lst (lambda (acc item) (cons (f item) acc)) nil) push nil)"
        "    (refuse \"map\" \"a list as its first argument\" lst)))"
    );

    prelude_eval(gc, own,
        "(fn filter (lst f)"
        "  (if (is-list lst)"
        "    (walk (walk lst (lambda (acc item) (if (f item) (cons item acc) acc)) nil) push nil)"
        "    (refuse \"filter\" \"a list as its first argument\" lst)))"
    );

    char *names[] = {"foldl", "reverse", "foldr", "map", "filter"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        copy_binding(gc, own, closure, names[i]);
    }
    gc_root_restore(gc, roots);
}

void prelude(GC *gc, Closure *closure) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);

    // `true`, `false`, `nil`, `inf` and `-inf` are reader literals (#93), not bindings.

    define_intrinsic_macro(gc, closure, "lambda", &intrinsic_lambda);
    define_intrinsic_macro(gc, closure, "let", &intrinsic_let);
    define_intrinsic_macro(gc, closure, "quote", &intrinsic_quote);
    define_intrinsic_macro(gc, closure, "quasiquote", &intrinsic_quasiquote);
    define_intrinsic_macro(gc, closure, "unquote", &intrinsic_unquote);
    define_intrinsic_macro(gc, closure, "unquote-splicing", &intrinsic_unquote_splicing);
    define_intrinsic_macro(gc, closure, "if", &intrinsic_if);
    define_intrinsic_macro(gc, closure, "define", &intrinsic_define);
    define_intrinsic_macro(gc, closure, "define-macro", &intrinsic_define_macro);
    define_intrinsic_macro(gc, closure, "type", &intrinsic_type);  // user-defined types (#409)
    define_intrinsic_macro(gc, closure, "begin", &intrinsic_begin);
    define_intrinsic_macro(gc, closure, "import", &intrinsic_import);  // modules (#122)
    define_intrinsic_macro(gc, closure, "export", &intrinsic_export);
    define_intrinsic_macro(gc, closure, "match", &intrinsic_match);

    // Boolean operators
    define_intrinsic_macro(gc, closure, "and", &intrinsic_and);
    define_intrinsic_macro(gc, closure, "or", &intrinsic_or);
    define_intrinsic_function(gc, closure, "not", &intrinsic_not);

    // Arithmetic functions
    define_intrinsic_function(gc, closure, "+", &intrinsic_add);
    define_intrinsic_function(gc, closure, "-", &intrinsic_sub);
    define_intrinsic_function(gc, closure, "*", &intrinsic_mul);
    define_intrinsic_function(gc, closure, "/", &intrinsic_div);
    define_intrinsic_function(gc, closure, "divmod", &intrinsic_divmod);
    define_intrinsic_function(gc, closure, "div", &intrinsic_floor_div);
    define_intrinsic_function(gc, closure, "mod", &intrinsic_floor_mod);

    // Comparison operators
    define_intrinsic_function(gc, closure, "=", &intrinsic_eq);
    define_intrinsic_function(gc, closure, "<", &intrinsic_lt);
    define_intrinsic_function(gc, closure, "<=", &intrinsic_lt_eq);
    define_intrinsic_function(gc, closure, ">", &intrinsic_gt);
    define_intrinsic_function(gc, closure, ">=", &intrinsic_gt_eq);

    // List functions
    define_intrinsic_function(gc, closure, "car", &intrinsic_car);
    define_intrinsic_function(gc, closure, "cdr", &intrinsic_cdr);
    define_intrinsic_function(gc, closure, "cons", &intrinsic_cons);
    define_intrinsic_function(gc, closure, "list", &intrinsic_list);

    define_intrinsic_function(gc, closure, "apply", &intrinsic_apply);

    define_intrinsic_function(gc, closure, "gensym", &intrinsic_gensym);  // Fresh identity each call
    define_intrinsic_function(gc, closure, "unique", &intrinsic_unique);  // Fresh identity each call
    define_intrinsic_function(gc, closure, "expand-macro-once", &intrinsic_expand_macro_once);
    define_intrinsic_function(gc, closure, "expand-macro", &intrinsic_expand_macro);
    define_intrinsic_function(gc, closure, "load-file", &intrinsic_load_file);  // File I/O
    // Internal (`%`, DESIGN.md "Naming"): compiler support
    define_intrinsic_function(gc, closure, "%eval-string", &intrinsic_eval_string);
    define_intrinsic_function(gc, closure, "%make-eval-env", &intrinsic_make_eval_env);
    define_intrinsic_function(gc, closure, "%eval", &intrinsic_eval);
    define_intrinsic_function(gc, closure, "read", &intrinsic_read);  // Parse one form from a string
    define_intrinsic_function(gc, closure, "read-many", &intrinsic_read_many);  // Parse all forms
    define_intrinsic_function(gc, closure, "%source-position", &intrinsic_source_position);  // the compiler's (#66)
    define_intrinsic_function(gc, closure, "print", &intrinsic_print);  // Writes to stdout, with newline
    define_intrinsic_function(gc, closure, "write", &intrinsic_write);  // Writes to stdout, no newline
    define_intrinsic_function(gc, closure, "panic", &intrinsic_panic);  // Aborts evaluation
    define_intrinsic_function(gc, closure, "panic-with-status", &intrinsic_panic_with_status);
    define_intrinsic_function(gc, closure, "command-line-args", &intrinsic_command_line_args);
    define_intrinsic_function(gc, closure, "exit", &intrinsic_exit);
    define_intrinsic_macro(gc, closure, "doc", &intrinsic_doc);  // Prints documentation (doc.h)

    // Type predicates
    define_intrinsic_function(gc, closure, "is-list", &intrinsic_is_list);
    define_intrinsic_function(gc, closure, "is-int", &intrinsic_is_int);
    define_intrinsic_function(gc, closure, "is-float", &intrinsic_is_float);
    define_intrinsic_function(gc, closure, "is-boolean", &intrinsic_is_boolean);
    define_intrinsic_function(gc, closure, "is-string", &intrinsic_is_string);
    define_intrinsic_function(gc, closure, "is-symbol", &intrinsic_is_symbol);
    define_intrinsic_function(gc, closure, "is-function", &intrinsic_is_function);
    define_intrinsic_function(gc, closure, "is-macro", &intrinsic_is_macro);
    define_intrinsic_function(gc, closure, "is-special-form", &intrinsic_is_special_form);
    define_intrinsic_function(gc, closure, "is-nil", &intrinsic_is_nil);

    // Type constructors
    define_intrinsic_function(gc, closure, "int", &intrinsic_int);
    define_intrinsic_function(gc, closure, "truncate", &intrinsic_truncate);
    define_intrinsic_function(gc, closure, "floor", &intrinsic_floor);
    define_intrinsic_function(gc, closure, "ceiling", &intrinsic_ceiling);
    define_intrinsic_function(gc, closure, "round", &intrinsic_round);
    define_intrinsic_function(gc, closure, "float", &intrinsic_float);
    define_intrinsic_function(gc, closure, "string", &intrinsic_string);
    define_intrinsic_function(gc, closure, "repr", &intrinsic_repr);
    define_intrinsic_function(gc, closure, "symbol", &intrinsic_symbol);

    // Dicts and sets (persistent; see types/champ.h)
    define_intrinsic_value(gc, closure, "missing", MISSING);
    define_intrinsic_macro(gc, closure, "dict", &intrinsic_dict);  // evaluates each (key value) pair
    define_intrinsic_function(gc, closure, "set", &intrinsic_set);
    define_intrinsic_function(gc, closure, "get", &intrinsic_get);
    define_intrinsic_function(gc, closure, "assoc", &intrinsic_assoc);
    define_intrinsic_function(gc, closure, "dissoc", &intrinsic_dissoc);
    define_intrinsic_function(gc, closure, "contains", &intrinsic_contains);
    define_intrinsic_function(gc, closure, "count", &intrinsic_count);
    define_intrinsic_function(gc, closure, "set-add", &intrinsic_set_add);
    define_intrinsic_function(gc, closure, "set-remove", &intrinsic_set_remove);
    define_intrinsic_function(gc, closure, "union", &intrinsic_union);
    define_intrinsic_function(gc, closure, "intersection", &intrinsic_intersection);
    define_intrinsic_function(gc, closure, "difference", &intrinsic_difference);
    define_intrinsic_function(gc, closure, "keys", &intrinsic_keys);
    define_intrinsic_function(gc, closure, "values", &intrinsic_values);
    define_intrinsic_function(gc, closure, "entries", &intrinsic_entries);
    define_intrinsic_function(gc, closure, "members", &intrinsic_members);
    define_intrinsic_function(gc, closure, "is-dict", &intrinsic_is_dict);
    define_intrinsic_function(gc, closure, "is-set", &intrinsic_is_set);

    // Strings (see intrinsics_string.c)
    define_intrinsic_function(gc, closure, "byte", &intrinsic_byte);
    define_intrinsic_function(gc, closure, "slice", &intrinsic_slice);
    define_intrinsic_function(gc, closure, "find", &intrinsic_find);
    define_intrinsic_function(gc, closure, "starts-with", &intrinsic_starts_with);
    define_intrinsic_function(gc, closure, "ends-with", &intrinsic_ends_with);
    define_intrinsic_function(gc, closure, "parse-int", &intrinsic_parse_int);
    define_intrinsic_function(gc, closure, "bytes", &intrinsic_bytes);
    define_intrinsic_function(gc, closure, "from-bytes", &intrinsic_from_bytes);
    define_intrinsic_function(gc, closure, "join", &intrinsic_join);

    // Whole-file I/O
    define_intrinsic_function(gc, closure, "read-file", &intrinsic_read_file);
    define_intrinsic_function(gc, closure, "write-file", &intrinsic_write_file);

    // Directory operations
    define_intrinsic_function(gc, closure, "list-directory", &intrinsic_list_directory);

    // Define fn macro: (fn name (params...) body...)
    //   => (define name ((lambda () (define name (lambda (params...) body...)) name)))
    // The body forms go straight into `lambda`, whose body is an implicit
    // `begin` with the last form in tail position.
    // The function refers to itself through `name` bound in a private frame
    // that nothing else can reach, so its recursive calls are fixed at
    // definition: redefining `name` outside later doesn't redirect them.
    // (Until #61 this used the Z combinator, which cost two fresh lambdas and
    // three extra frames per recursive call.)
    // NOTE: Hygienic - all symbols in template are user-provided (name, params, body)
    prelude_eval(gc, closure,
        "(define-macro fn (lambda (name params *body) "
        "  `(define ,name ((lambda () (define ,name (lambda ,params ,@body)) ,name)))))"
    );

    define_list_functions(gc, closure);

    // Last: copy the builtin docs (doc_builtins.c) onto everything above.
    doc_attach_builtins(gc, closure);

    gc_root_restore(gc, roots);
}
