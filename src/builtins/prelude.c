#include "builtins/prelude.h"
#include "eval/closure.h"
#include "builtins/intrinsics.h"
#include "types/boolean.h"
#include "types/list.h"
#include "types/macro.h"
#include "types/function.h"
#include "eval/eval.h"
#include "doc/doc.h"
#include "reader/parser.h"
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
// reported at the user's own call (into `map`, or of a macro such as `let`).
static Value *prelude_eval(GC *gc, Closure *closure, const char *code) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);
    ParseSource src;
    parse_source_init(&src, code, strlen(code));
    src.positions = false;
    Value *form = parse_next(gc, &src, NULL, false);
    gc_root_restore(gc, roots);
    return eval_s_expr(gc, closure, form);
}

void prelude(GC *gc, Closure *closure) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, closure);

    define_intrinsic_value(gc, closure, "true", TRUE);
    define_intrinsic_value(gc, closure, "false", FALSE);
    define_intrinsic_value(gc, closure, "nil", NIL);

    define_intrinsic_macro(gc, closure, "lambda", &intrinsic_lambda);
    define_intrinsic_macro(gc, closure, "if", &intrinsic_if);
    define_intrinsic_macro(gc, closure, "define", &intrinsic_define);
    define_intrinsic_macro(gc, closure, "define-macro", &intrinsic_define_macro);
    define_intrinsic_macro(gc, closure, "begin", &intrinsic_begin);
    define_intrinsic_macro(gc, closure, "module", &intrinsic_module);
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
    // Internal (`%`, DESIGN.md "Naming"): compiler and module-system support
    define_intrinsic_function(gc, closure, "%eval-string", &intrinsic_eval_string);  // the module loader's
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
    define_intrinsic_function(gc, closure, "get-var", &intrinsic_get_var);  // Just reads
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

    // Initialize module registry
    prelude_eval(gc, closure, "(define *module-exports* nil)");

    prelude_eval(gc, closure,
        "(define Z (lambda (f) "
        "  ((lambda (x) (f (lambda (*args) (apply (x x) args)))) "
        "   (lambda (x) (f (lambda (*args) (apply (x x) args)))))))"
    );

    // Define fn macro: (fn name (params...) body...)
    //   => (define name ((lambda () (define name (lambda (params...) body...)) name)))
    // The body forms go straight into `lambda`, whose body is an implicit
    // `begin` with the last form in tail position.
    // The function refers to itself through `name` bound in a private frame
    // that nothing else can reach, so its recursive calls are fixed at
    // definition: redefining `name` outside later doesn't redirect them.
    // (Until #61 this used the Z combinator, which cost two fresh lambdas and
    // three extra frames per recursive call; `Z` itself stays defined above.)
    // NOTE: Hygienic - all symbols in template are user-provided (name, params, body)
    prelude_eval(gc, closure,
        "(define-macro fn (lambda (name params *body) "
        "  `(define ,name ((lambda () (define ,name (lambda ,params ,@body)) ,name)))))"
    );

    prelude_eval(gc, closure,
        "(fn foldl (f acc lst) "
        "  (if (is-nil lst) "
        "    acc "
        "    (foldl f (f acc (car lst)) (cdr lst))))"
    );

    prelude_eval(gc, closure,
        "(fn reverse (lst)"
        "  (foldl (lambda (acc item) (cons item acc)) nil lst))"
    );

    // foldr is foldl over the reversed list, so it runs in constant stack
    // (#278); f still applies to the last element first, as (f elem acc).
    prelude_eval(gc, closure,
        "(fn foldr (f acc lst) "
        "  (foldl (lambda (a item) (f item a)) acc (reverse lst)))"
    );

    prelude_eval(gc, closure,
        "(fn map (f lst) "
        "  (reverse (foldl (lambda (acc item) (cons (f item) acc)) nil lst)))"
    );

    prelude_eval(gc, closure,
        "(fn filter (f lst)"
        "  (reverse (foldl (lambda (acc item) (if (f item) (cons item acc) acc)) nil lst)))"
    );

    // Define let macro: (let ((x 1) (y 2)) body...) => ((lambda (x y) body...) 1 2)
    // NOTE: Hygienic - vars/vals only used during expansion, not in generated code
    // Supports implicit progn: multiple body expressions
    prelude_eval(gc, closure,
        "(define-macro let (lambda (bindings *body) "
        "  (define vars (map car bindings)) "
        "  (define vals (map (lambda (b) (car (cdr b))) bindings)) "
        "  `((lambda ,vars ,@body) ,@vals)))"
    );

    // Helper: recursively load files from a list
    prelude_eval(gc, closure,
        "(fn load-files (module-str files-list) "
        "  (if (is-nil files-list) "
        "    nil "
        "    (begin "
        "      (define file (car files-list)) "
        "      (define path (string module-str \"/\" file)) "
        "      (%eval-string (load-file path) path) "
        "      (load-files module-str (cdr files-list)))))"
    );

    // Helper: load all module files from directory
    prelude_eval(gc, closure,
        "(define load-module-dir "
        "  (lambda (module-str) "
        "    (define files (list-directory module-str)) "
        "    (load-files module-str files)))"
    );

    // Internal: look up an exported symbol in the module registry.
    // Hoisted out of import's expansion so import adds no helper names to the
    // importer's scope (#144). Registry entries are (module-name exports),
    // exports being a list of (symbol value) pairs.
    prelude_eval(gc, closure,
        "(define %find-export "
        "  (lambda (sym exports) "
        "    (if (is-nil exports) "
        "      nil "
        "      (if (= (car (car exports)) sym) "
        "        (car (cdr (car exports))) "
        "        (%find-export sym (cdr exports))))))"
    );
    prelude_eval(gc, closure,
        "(define %module-lookup "
        "  (lambda (module-name sym registry) "
        "    (if (is-nil registry) "
        "      nil "
        "      (if (= (car (car registry)) module-name) "
        "        (%find-export sym (car (cdr (car registry)))) "
        "        (%module-lookup module-name sym (cdr registry))))))"
    );

    // Import macro: (import module-name (sym1 sym2 ...))
    // Supports multi-file modules (math/*.lyra) with (module ...) declarations
    // The macro expands to code that loads the module and imports requested symbols
    prelude_eval(gc, closure,
        "(define-macro import (lambda (module-name symbols) "
        "  (define module-str (string module-name)) "
        "  (define marker-name (symbol "
        "    (string \"*module-loaded-\" module-str \"*\"))) "
        "  `(begin "
        "     (if (is-nil (get-var ',marker-name)) "
        "       (begin "
        "         (load-module-dir ,module-str) "
        "         (define ,marker-name true)) "
        "       nil) "
        "     ,@(map (lambda (sym) "
        "              `(define ,sym (%module-lookup ',module-name ',sym *module-exports*))) "
        "            symbols))))"
    );

    // Last: copy the builtin docs (doc_builtins.c) onto everything above.
    doc_attach_builtins(gc, closure);

    gc_root_restore(gc, roots);
}
