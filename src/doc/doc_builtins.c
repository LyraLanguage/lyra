// The documentation of every name the prelude defines, plus the reader's
// literals. See doc.h for the text format: a one-line
// summary, a blank line, then detail.
//
// When you add or change a built-in, update its entry here (test_doc fails if
// a global binding has no entry) and regenerate the reference with
//     lyra doc --markdown docs/reference
// (the cli_process_test checks it is up to date).
//
// `signature` is the parameter list as a user would write it, one form per
// line when there are optional arguments, using Lyra's own `*rest` notation
// for "any number". Lyra definitions (fn, let, foldl, ...) leave it NULL:
// their parameter list is read from the function itself.
//
// Part 2 of #98 moves the docs of prelude definitions written in Lyra into
// `##` comments in front of their definitions (#103, #252).
#include "doc/doc.h"

const DocGroup doc_groups[] = {
    {"definitions", "Definitions and control flow",
     "Making functions and macros, binding names, and choosing what to evaluate."},
    {"quoting", "Quoting and templates",
     "Code as data: `quote`, and `quasiquote` templates with `unquote` holes."},
    {"logic", "Booleans and logic",
     "Truth values, the short-circuiting `and` and `or`, and `not`. Only `false` and `nil` are falsy; "
     "everything else, including `0` and `\"\"`, is truthy."},
    {"arithmetic", "Arithmetic",
     "Integer and float arithmetic. Operands must all be ints or all floats: there is no implicit "
     "conversion, so use `float` or `int` to convert. Ints are 64-bit, from -9223372036854775808 to "
     "9223372036854775807, and wrap around on overflow. Floats are 64-bit (IEEE 754 double precision) and never NaN: an operation "
     "whose result would be NaN, such as `inf` minus `inf`, panics. Infinities are allowed."},
    {"comparison", "Equality and comparison",
     "`=` compares any two values; `<`, `<=`, `>` and `>=` order two numbers of the same type, two "
     "strings, or two values of a type that derives `Order`."},
    {"conversion", "Conversion",
     "Turning one type into another. Conversions are named after the type they produce."},
    {"predicates", "Type predicates",
     "Asking what type a value is. Each takes one value and returns `true` or `false`."},
    {"lists", "Lists",
     "Immutable linked lists, and the functions that build, take apart and walk them. `nil` (`()`) is "
     "the empty list."},
    {"functions", "Calling functions", "Calling a function on a computed list of arguments, and recursion helpers."},
    {"dicts", "Dicts and sets",
     "Persistent (immutable) hash maps and sets: every operation returns a new value and leaves its "
     "arguments unchanged. Keys and members must have total equality, so functions and macros "
     "(also nested inside a list) are rejected, and so are values of a type that doesn't derive `Hash` (see `type`). Floats are fine, since they are never NaN; `0.0` and "
     "`-0.0` are the same key, and `1` and `1.0` are different keys."},
    {"strings", "Strings",
     "UTF-8 text addressed by byte offset. There is no character type: a byte is an int 0-255. "
     "Failures that aren't type errors return `missing` instead of panicking. See also `count`, "
     "`string`, `repr` and `<`."},
    {"meta", "Symbols, macros and evaluation",
     "Fresh symbols for hygienic macros, macro expansion, reading and evaluating code at run time, "
     "and looking documentation up."},
    {"io", "Input and output", "Printing to stdout, and reading and writing whole files."},
    {"process", "Errors and the process",
     "Stopping with a panic, exiting, and the program's command-line arguments."},
    {"modules", "Modules",
     "A file's content decides its kind. A file whose top level is only definitions is a module: other "
     "files can `import` the names it lists with `export`. Any other top-level code makes the file a "
     "script, which runs top to bottom and can't be imported. Running a module directly (`lyra "
     "mod.lyra`) loads it and then calls its `main` with no arguments, if it defines one."},
};
const size_t doc_group_count = sizeof doc_groups / sizeof doc_groups[0];

const BuiltinDoc builtin_docs[] = {
    // ---- Definitions and control flow ----------------------------------------
    {"lambda", "definitions", DOC_SPECIAL_FORM, "(lambda params *body)",
     "Make an anonymous function.\n"
     "\n"
     "`params` is a list of parameter names; calling the function binds them to the arguments, then "
     "evaluates the body forms in order and returns the last one's value (`nil` for an empty body). "
     "The function closes over the scope it was made in. Example: `((lambda (x y) (+ x y)) 1 2)` is `3`.\n"
     "\n"
     "- `*name` as the last parameter collects any remaining arguments into a list: "
     "`(lambda (first *rest) rest)`. It must come last. The star only counts at the start of a "
     "name, and `**` there is a syntax error: that spelling is reserved.\n"
     "- A parameter may be a list pattern, which destructures the argument: `(lambda ((a b) c) ...)` "
     "takes a two-element list and a third value. Patterns may nest and end in `*rest`.\n"
     "- `_` takes an argument and binds nothing; it may repeat, and `*_` ignores any trailing "
     "arguments. Reading `_` panics.\n"
     "- A parameter list may not bind the same name twice (panics when the `lambda` form is "
     "evaluated).\n"
     "\n"
     "Calling a function with the wrong number of arguments panics. The last body form is in tail "
     "position: Lyra guarantees proper tail calls, so a recursive call there doesn't grow the stack.\n"
     "\n"
     "In a function call, the same star spreads a list into the arguments: with `xs` the list "
     "`(1 2 3)`, `(list 0 *xs 4)` is `(0 1 2 3 4)`, and `(f *xs *ys)` passes the elements of both. "
     "Any argument may be spread, and spreading anything but a list panics. A spread is only for "
     "a function call's arguments and for rest parameters and patterns: `(define y *xs)`, or a "
     "spread among a special form's operands, panics. A macro receives `*xs` unevaluated, as the "
     "form `(%spread xs)`, which is what the reader makes of it."},
    {"fn", "definitions", DOC_MACRO, NULL,
     "Define a named function that can call itself.\n"
     "\n"
     "`(fn name params body...)` expands to `(define name ((lambda () (define name (lambda params body...)) name)))`. The function "
     "refers to itself through a private binding fixed at definition, so redefining `name` later "
     "doesn't redirect its recursive calls. The body may hold several forms, as in `lambda`: they run "
     "in order, the last one's value is the result, and it is in tail position. With no body forms the "
     "function returns `nil`. "
     "Example: `(fn factorial (n) (if (= n 0) 1 (* n (factorial (- n 1)))))`."},
    {"define", "definitions", DOC_SPECIAL_FORM, "(define name value)",
     "Bind `name` to the value of `value` in the current scope, and return that value.\n"
     "\n"
     "A `define` must stand at the top level of a body (a `lambda`, `fn` or `let` body) or of a file: "
     "written there, inside a `begin` that is, or as the expansion of a macro call that is. Anywhere "
     "else, such as an `if` branch or an argument, it panics; use `let` there.\n"
     "\n"
     "- **In a body**, a definition's scope is the whole body, as in Scheme's `letrec*`: the forms run in "
     "order, functions defined in one body can call each other, and reading a local before its "
     "`define` has run panics rather than reading an outer binding of the same name. Defining a name "
     "twice in one body, or one of the function's parameters or the `let`'s variables, is an error when the body is "
     "expanded (with the top-level form it is in), even if it never runs.\n"
     "- **At the top level** of a file (or `-c` code) a name can be defined only once; a second "
     "`define`, `define-macro` or `import` of it panics. Top-level forms run in order, and a "
     "definition covers the whole file: a top-level function may call one defined later, and using a "
     "name before its definition has run panics, even if there is a built-in of that name. What a "
     "macro of your own defines is only known when its call is reached, so there it is an error at "
     "the call to define a built-in's name that any code above mentions. The REPL "
     "is exempt from both rules: it allows redefining a name, and a built-in's name keeps its "
     "meaning until you define it.\n"
     "\n"
     "Defining `_` panics, and so does defining a literal such as `true` or a special form such as "
     "`if`: those names can't be bound by anything (a `define`, a parameter, a `let`, a `match` "
     "pattern or an `import`). Use `fn` to define a recursive function."},
    {"define-macro", "definitions", DOC_SPECIAL_FORM, "(define-macro name transformer)",
     "Define a macro: a function from a call's unevaluated arguments to the code that runs instead.\n"
     "\n"
     "`transformer` is usually a `lambda`; it receives the arguments as data and returns a form. "
     "That expansion is evaluated in the caller's scope, in the macro call's own position. "
     "`transformer` must evaluate to a function written in Lyra (a C intrinsic panics). Returns the "
     "macro. Example: after `(define-macro swap (lambda (a b) (cons b (cons a nil))))`, "
     "`(swap 1 -)` expands to `(- 1)` and gives `-1`. Macros usually build their expansion with a "
     "`quasiquote` template.\n"
     "\n"
     "What a name written in the template means doesn't depend on where the macro is used:\n"
     "\n"
     "- **A name the template uses** means what it means at the top level of the file the template is "
     "in. So an exported macro can use that file's private functions and macros, and a caller's `list` "
     "doesn't get in the way of the template's. If the file has no such name, that is an error when the "
     "macro is expanded.\n"
     "- **A name the template binds**, with `let`, `lambda`, `match`, `define` or `type`, belongs to that use of "
     "the macro. The caller's code can't see it, and a variable of the caller's with the same name stays "
     "the caller's: after `(define-macro my-or (lambda (a b) `(let ((t ,a)) (if t t ,b))))`, "
     "`(let ((t 7)) (my-or false t))` is `7`.\n"
     "- **To use or define a name where the macro is used**, write `,'name`. After "
     "`(define-macro aif (lambda (c then) `(let ((,'it ,c)) (if ,'it ,then nil))))`, "
     "`(aif (+ 1 2) (* it 10))` is `30`. A name that comes in as an argument needs nothing: "
     "`(define ,name 1)` defines the name the caller gave.\n"
     "\n"
     "Constructors are names like any other, in a pattern too: a template's `((Circle r) r)` matches the "
     "`Circle` of the file the template is in. A `type` that a template writes, with its constructors, is "
     "private to that use of the macro, unless it says `,'Circle` or gets the name as an argument. Its "
     "fields aren't variables, so `(get p 'x)` reads one wherever it is.\n"
     "\n"
     "Special forms, `_` and quoted data (`'(a b)`) are the same everywhere. All of this is about "
     "templates. In code built with `list` or `cons`, `'helper` is a plain symbol, which the caller's "
     "code can capture: write `` `helper ``, a template of one name, to mean the file's own `helper`, "
     "and use `gensym` for a variable, as in `` (list `helper x) ``.\n"
     "\n"
     "While a macro runs, a name from any template, its own included, isn't `=` to the plain symbol: "
     "`` (= `kind 'kind) `` is `false`, also in a function the macro calls, and dict keys and set members "
     "follow the same rule. So compare with `(string x)`, or write `'kind` for a name that is data. If your macro looks for a "
     "word such as `in` among its arguments, a template that calls it writes `,'in`.\n"
     "\n"
     "`define-macro` must stand at the top level of a file, the REPL or `-c` code, or in a `begin` "
     "there. Anywhere else, in a function body, an `if` branch or any other expression, it is an "
     "error when that code is expanded, even if it would never run.\n"
     "\n"
     "A macro's expansion may call macros, itself included, but only 1024 levels deep: then it panics. "
     "So a macro that calls itself must stop by testing its arguments. An `if` in the code it returns "
     "comes too late, since that code is expanded, both branches, before it runs.\n"
     "\n"
     "Macros are compile-time only. Each top-level form is expanded completely before it runs, then "
     "the next form is expanded: every macro call in it, including ones in function bodies and in "
     "branches that never run, is replaced by its expansion, once, however often the code runs. (A call "
     "in an argument that a macro uses twice is expanded in each place.) A top-level `begin` is taken apart "
     "first, so each of its forms is expanded and run before the next is expanded, and a macro it "
     "defines can be used by the forms after it. So define a macro before the code that uses it: a "
     "call expanded before its macro was defined is a function call, and panics when it runs, as "
     "does a function that uses a macro defined later in its file. Redefining a macro, at the REPL, "
     "affects only code expanded afterwards: an existing function keeps the old expansion. Code a "
     "macro will never reach is not expanded: quoted data, a `quasiquote` template except its holes, "
     "and calls whose head is a local name (a parameter, a `let` or `match` variable, or a name "
     "defined in the body), which are calls of that local. A macro can't be applied at run time: call "
     "it by its own name. `apply` on a macro panics, and so does calling one through a function "
     "parameter, a `let` binding or a `match` variable, whatever its name (`(map twice xs)` panics), "
     "or through a `define` under another name (an alias). An imported macro is called by its own "
     "name and works like any other."},
    {"type", "definitions", DOC_SPECIAL_FORM, "(type name *constructors)\n(type name *constructors (deriving *names))",
     "Define a type: its constructors, the fields each holds, and what the type can do.\n"
     "\n"
     "`(type Point (Point x y))` defines the type `Point` with one constructor, also called "
     "`Point`, and `(type Shape (Circle radius) (Rect width height))` a type with two. A "
     "constructor is a function that takes a value for each field, in order: `(Point 1 2)`, `(map "
     "Circle '(1 2))`. One with no fields is called with no arguments: after `(type Light (Red) "
     "(Green))`, `(Red)` is a value and `Red` is the function.\n"
     "\n"
     "A field is a name or a pair `(name Type)`, and the two can be mixed: `(Circle (radius "
     "Float))`. The type can be any form. It is kept as written, and nothing checks it yet.\n"
     "\n"
     "`match` takes values apart, with patterns that look like the calls: `(match s ((Circle r) r) ((Rect w h) w))`.\n"
     "\n"
     "Values can't be changed, and have only the fields declared. `(get p 'x)` reads a field and "
     "`(assoc p 'x 10)` gives a copy with another value in it; both panic if the value's "
     "constructor has no such field. A type with one field is still a type of its own: a `(Money "
     "3)` is never equal to `3`, and never prints as `3`.\n"
     "\n"
     "The last clause may be `(deriving ...)`, which asks for any of these:\n"
     "\n"
     "- `Eq`: `=` compares two values by constructor and fields. Without it, `=` on two values of "
     "the type panics.\n"
     "- `Hash`: the values can be dict keys and set members, which panic without it. Needs `Eq`.\n"
     "- `Repr`: a value prints as the call that makes it, `(Point 1 2)`. Without it, one prints as "
     "`<Point>`, the type's name.\n"
     "- `Order`: `<`, `<=`, `>` and `>=` compare two values, first by constructor, in the order "
     "the type lists them, then by the fields from first to last. Without it, they panic. Needs "
     "`Eq`.\n"
     "\n"
     "Each applies to the fields too: `=` on a type that derives `Eq` panics when it gets to a "
     "field whose type doesn't.\n"
     "\n"
     "A `type` form must stand at the top level of a file, the REPL or `-c` code, or in a `begin` "
     "there; anywhere else it is an error when that code is expanded. It is a definition, so a "
     "module may contain it, and its constructors are names like any other: a file defines each "
     "once, can use it in a function above the `type` form, and exports it to be imported. A "
     "module that doesn't export a constructor keeps to itself how its values are made. The type's "
     "own name is not a variable, so it isn't exported and may be the same as a constructor's or a "
     "function's, but a file can't define two types of one name. A malformed `type` form stops the "
     "file before any of it runs.\n"
     "\n"
     "A type is identified by its file and its name. Defining a type again at the REPL makes a new "
     "type: values of the old one are not equal to its values, and a `match` in a function defined "
     "before still means the old one. Returns `nil`."},
    {"let", "definitions", DOC_SPECIAL_FORM, "(let (*bindings) *body)",
     "Bind local names, then evaluate a body: `(let ((x 1) (y 2)) (+ x y))` is `3`.\n"
     "\n"
     "Each binding is `(name value)`, and its value can use the names bound before it: "
     "`(let ((x 1) (y (+ x 1))) y)` is `2`. It can't use its own name or a later one, which mean outer "
     "variables there: `(let ((x (+ x 1))) x)` adds 1 to an outer `x`. As in a `lambda`'s parameters, the "
     "name may be a list pattern, which destructures the value, `(let (((a *rest) xs)) ...)`, or `_`, "
     "which binds nothing.\n"
     "\n"
     "The body may hold several forms, `define`s included. The last one's value is the result (`nil` "
     "for an empty body), and it is in tail position.\n"
     "\n"
     "A malformed binding, such as `(x)` or `(x 1 2)`, and a name bound twice are errors when the "
     "`let` is expanded (with the top-level form it is in), even if it never runs."},
    {"if", "definitions", DOC_SPECIAL_FORM, "(if test then)\n(if test then else)",
     "Evaluate `then` if `test` is truthy, otherwise `else`.\n"
     "\n"
     "Only `false` and `nil` are falsy. With no `else`, a falsy `test` gives `nil`. Both branches are in "
     "tail position. Any other number of arguments panics."},
    {"begin", "definitions", DOC_SPECIAL_FORM, "(begin *forms)",
     "Evaluate forms in order and return the last one's value (`nil` if there are none).\n"
     "\n"
     "Unlike a `lambda` body, `begin` makes no new scope: a `begin` at the top level of a body or a "
     "file has its forms at that level too, so a `define` inside it binds in the surrounding scope. "
     "That makes it the way for a macro to expand into several definitions. At the top level, each of "
     "its forms is expanded and run before the next is expanded (see `define-macro`). A `begin` "
     "anywhere else is an expression, and a `define` inside it panics. The last form is in tail position."},
    {"match", "definitions", DOC_SPECIAL_FORM, "(match expr *clauses)",
     "Evaluate `expr` once, then run the first clause whose pattern matches it.\n"
     "\n"
     "Each clause is `(pattern body...)`. The matching clause's pattern variables are bound in a new "
     "scope, its body forms are evaluated, and the last one's value is the result (in tail position). "
     "If no clause matches, `match` panics. Patterns:\n"
     "\n"
     "- a literal (number, string, `true`, `false`, `nil`, `inf`, `'sym`) matches an equal value\n"
     "- a symbol matches anything and binds it; `_` matches anything and binds nothing\n"
     "- a list of patterns matches a list of the same length, element by element; a final `*rest` "
     "collects the remaining elements, and `*rest` alone matches any list\n"
     "- `,expr` evaluates `expr` in the surrounding scope and matches a value `=` to it, without binding "
     "(use this for uninterned symbols from `unique`); `,@` panics\n"
     "- `(Circle r)`, a list headed by the name of a constructor (see `type`), matches a value that "
     "constructor made, with a pattern for each field, in order; `(None)` matches one with no fields\n"
     "\n"
     "A `match` with a constructor in some pattern must cover every case, or it is an error when the "
     "code is expanded, with a case it can miss: every constructor of the type, and for each field, "
     "every value it could hold, so `(Circle 0)` alone leaves out the other circles. A clause for `_` "
     "covers the rest. Around constructor patterns, a list is taken as a tuple: "
     "`(((Some a) (Some b)) ...)` must cover the other options, but not a list of a length that no clause "
     "accepts. A name counts as a constructor if it is one in the scope of the `match`, also when its `type` "
     "stands further down the file, but not if a local variable hides it. A pattern can't use one as "
     "a variable: a bare `None` is an error.\n"
     "\n"
     "A pattern may not bind a name twice. Example: `(match '(add 1 2) (('add a b) (+ a b)) (_ 0))` is "
     "`3`."},

    // ---- Quoting and templates ------------------------------------------------
    {"quote", "quoting", DOC_SPECIAL_FORM, "(quote form)",
     "Return `form` itself, unevaluated. `'form` is shorthand.\n"
     "\n"
     "`'(1 2 3)` is a list of three ints and `'x` is the symbol `x`."},
    {"quasiquote", "quoting", DOC_SPECIAL_FORM, "(quasiquote template)",
     "Build a structure from a template, filling in holes. A backquote before a form is shorthand.\n"
     "\n"
     "Inside the template, `,expr` (`unquote`) is replaced by the value of `expr`, and `,@expr` "
     "(`unquote-splicing`) splices the elements of the list `expr` into the surrounding list. "
     "Everything else is taken as written, except that in a macro a name also remembers which file and "
     "which use of the macro it comes from (see `define-macro`). Example: if `xs` is `(x y)`, the template "
     "`(a ,(+ 1 2) ,@xs)` gives `(a 3 x y)`. The usual way for a macro to build its expansion.\n"
     "\n"
     "Templates nest. An inner backquote opens a template one level deeper, and each `,` or `,@` "
     "steps one level back out. Only holes at the outermost level are filled; the inner template is "
     "kept as written, to be filled when it is evaluated in turn, which lets a macro write a macro. "
     "Example: if `x` is 5, `` `(a `(b ,(c ,x))) `` gives `(a (quasiquote (b (unquote (c 5)))))`."},
    {"unquote", "quoting", DOC_SPECIAL_FORM, "(unquote expr)",
     "In a `quasiquote` template, a hole filled with the value of `expr`. `,expr` is shorthand.\n"
     "\n"
     "In a `match` pattern, `,expr` is a value pattern instead. Anywhere else it panics."},
    {"unquote-splicing", "quoting", DOC_SPECIAL_FORM, "(unquote-splicing expr)",
     "In a `quasiquote` template, splice the elements of the list `expr` into the surrounding list. "
     "`,@expr` is shorthand.\n"
     "\n"
     "Panics if `expr` isn't a list, or if it isn't directly inside a list in the template (one in a "
     "nested template is kept as written instead). Not allowed in `match` patterns. Outside a template "
     "it panics."},

    // ---- Booleans and logic ---------------------------------------------------
    {"true", "logic", DOC_LITERAL, NULL,
     "The boolean true.\n"
     "\n"
     "Literal syntax, like a number: `true` is not a variable, so it can't be bound, and `'(true)` holds "
     "the boolean. `@\"true\"` is the symbol with that name."},
    {"false", "logic", DOC_LITERAL, NULL,
     "The boolean false. With `nil`, one of the only two falsy values.\n"
     "\n"
     "Literal syntax, like a number: `false` is not a variable, so it can't be bound, and `'(false)` holds "
     "the boolean. `@\"false\"` is the symbol with that name."},
    {"and", "logic", DOC_SPECIAL_FORM, "(and *operands)",
     "Evaluate operands left to right and return the first falsy one's value, else the last one's.\n"
     "\n"
     "Stops at the first falsy operand. Returns operand values, not booleans: `(and 1 2)` is `2` and "
     "`(and 1 nil 2)` is `nil`. `(and)` is `true`. The last operand is in tail position."},
    {"or", "logic", DOC_SPECIAL_FORM, "(or *operands)",
     "Evaluate operands left to right and return the first truthy one's value, else the last one's.\n"
     "\n"
     "Stops at the first truthy operand. Returns operand values, not booleans: `(or false 3)` is `3` and "
     "`(or false nil)` is `nil`. `(or)` is `false`. The last operand is in tail position."},
    {"not", "logic", DOC_FUNCTION, "(not x)",
     "`true` if `x` is falsy (`false` or `nil`), otherwise `false`.\n"
     "\n"
     "`(not 0)` is `false`, since `0` is truthy. Exactly one argument."},

    // ---- Arithmetic -----------------------------------------------------------
    {"inf", "arithmetic", DOC_LITERAL, NULL,
     "Positive infinity, a float.\n"
     "\n"
     "Literal syntax, like a number: `inf` can't be bound. It is how `repr` prints infinity, so printed "
     "floats read back. A float literal too large for a float, such as `1e309`, is `inf` too. There is "
     "no `nan`: writing it is a syntax error, since floats are never NaN."},
    {"-inf", "arithmetic", DOC_LITERAL, NULL,
     "Negative infinity, a float.\n"
     "\n"
     "Literal syntax, like `inf`: it can't be bound, and `(- inf)` is `-inf`."},
    {"+", "arithmetic", DOC_FUNCTION, "(+ *numbers)",
     "Sum of the numbers. `(+)` is `0`.\n"
     "\n"
     "All operands must be ints or all floats; mixing them panics. Int arithmetic wraps around on "
     "overflow (two's complement). A float sum that would be NaN (`inf` plus `-inf`) panics."},
    {"-", "arithmetic", DOC_FUNCTION, "(- x)\n(- x *numbers)",
     "Subtract the rest of the numbers from `x`, or negate `x` if it is alone.\n"
     "\n"
     "`(- 10 3 2)` is `5` and `(- 5)` is `-5`. All operands must be ints or all floats. Int arithmetic "
     "wraps around on overflow. A float result that would be NaN (`inf` minus `inf`) panics, as does "
     "`(-)`."},
    {"*", "arithmetic", DOC_FUNCTION, "(* *numbers)",
     "Product of the numbers. `(*)` is `1`.\n"
     "\n"
     "All operands must be ints or all floats; mixing them panics. Int arithmetic wraps around on "
     "overflow. A float product that would be NaN (`0.0` times `inf`) panics."},
    {"/", "arithmetic", DOC_FUNCTION, "(/ x)\n(/ x *numbers)",
     "Divide `x` by the rest of the numbers, always giving a float; alone, the reciprocal `1/x`.\n"
     "\n"
     "Ints are converted to float first: `(/ 7 2)` is `3.5` and `(/ 4)` is `0.25`. "
     "An int past 2^53 (9007199254740992) may be rounded by that, as in `float`, so `(int (/ a b))` is "
     "not an exact division: use `div` for that. Mixing an int and a float panics, as do "
     "division by zero, a result that would be NaN (`inf` divided by `inf`) and `(/)`."},
    {"divmod", "arithmetic", DOC_FUNCTION, "(divmod a b)",
     "Integer quotient and remainder of `a` by `b`, as the list `(quotient remainder)`.\n"
     "\n"
     "Floors, like Python's `divmod`: the quotient rounds toward negative infinity and the remainder "
     "takes the divisor's sign. `(divmod 17 5)` is `(3 2)`, `(divmod -7 2)` is `(-4 1)`. "
     "`div` and `mod` give just one of the two. Division by "
     "zero panics. Overflow wraps, as in `*`: `(divmod -9223372036854775808 -1)` is "
     "`(-9223372036854775808 0)`."},
    {"div", "arithmetic", DOC_FUNCTION, "(div a b)",
     "Integer quotient of `a` by `b`, rounded toward negative infinity.\n"
     "\n"
     "The first element of `(divmod a b)`: `(div 17 5)` is `3` and `(div -7 2)` is `-4`. Takes ints only "
     "and is exact, unlike `/`, which gives a float. Division by zero panics. Overflow wraps, as in `*`: "
     "`(div -9223372036854775808 -1)` is `-9223372036854775808`."},
    {"mod", "arithmetic", DOC_FUNCTION, "(mod a b)",
     "Remainder of `a` divided by `b`, with the sign of `b`.\n"
     "\n"
     "The second element of `(divmod a b)`: `(mod 17 5)` is `2`, `(mod -7 2)` is `1` and `(mod 7 -2)` is "
     "`-1`. `a` equals `(+ (* b (div a b)) (mod a b))`. Takes ints only. A `b` of zero panics."},

    // ---- Equality and comparison ----------------------------------------------
    {"=", "comparison", DOC_FUNCTION, "(= a b)",
     "`true` if `a` and `b` are equal.\n"
     "\n"
     "Values of different types are never equal: `(= 1 1.0)` is `false`. Numbers, strings and "
     "booleans compare by value, interned symbols by name, uninterned symbols (`gensym`, `unique`) by "
     "identity. Lists compare structurally, dicts and sets by contents (regardless of insertion order). "
     "A function or macro equals only itself. Values of a type defined with `type` compare by "
     "constructor and fields if the type derives `Eq`; if it doesn't, comparing two of them panics. "
     "Exactly two arguments. `match` uses the same equality."},
    {"<", "comparison", DOC_FUNCTION, "(< a b)",
     "`true` if `a` is less than `b`.\n"
     "\n"
     "Takes two ints, two floats, or two strings (compared bytewise, not by locale), or two values "
     "of a type that derives `Order` (see `type`). Mixing types panics. Exactly two arguments."},
    {"<=", "comparison", DOC_FUNCTION, "(<= a b)",
     "`true` if `a` is less than or equal to `b`.\n"
     "\n"
     "Takes two ints, two floats, or two strings (compared bytewise). Mixing types panics."},
    {">", "comparison", DOC_FUNCTION, "(> a b)",
     "`true` if `a` is greater than `b`.\n"
     "\n"
     "Takes two ints, two floats, or two strings (compared bytewise). Mixing types panics."},
    {">=", "comparison", DOC_FUNCTION, "(>= a b)",
     "`true` if `a` is greater than or equal to `b`.\n"
     "\n"
     "Takes two ints, two floats, or two strings (compared bytewise). Mixing types panics."},

    // ---- Conversion -----------------------------------------------------------
    {"int", "conversion", DOC_FUNCTION, "(int x)",
     "Convert a number to an int, truncating a float toward zero.\n"
     "\n"
     "`(int 2.7)` is `2` and `(int -2.7)` is `-2`. Ints pass through. Infinite and out-of-range "
     "floats panic, as does a non-number. To parse a string, use `parse-int`. Same as `truncate`."},
    {"truncate", "conversion", DOC_FUNCTION, "(truncate x)",
     "Convert a number to an int, rounding toward zero. Same as `int`."},
    {"floor", "conversion", DOC_FUNCTION, "(floor x)",
     "Convert a number to an int, rounding toward negative infinity.\n"
     "\n"
     "`(floor -1.5)` is `-2`. Ints pass through; infinite and out-of-range floats panic."},
    {"ceiling", "conversion", DOC_FUNCTION, "(ceiling x)",
     "Convert a number to an int, rounding toward positive infinity.\n"
     "\n"
     "`(ceiling 1.2)` is `2`. Ints pass through; infinite and out-of-range floats panic."},
    {"round", "conversion", DOC_FUNCTION, "(round x)",
     "Convert a number to the nearest int, ties away from zero.\n"
     "\n"
     "`(round 2.5)` is `3` and `(round -2.5)` is `-3`. Ints pass through; infinite and "
     "out-of-range floats panic."},
    {"float", "conversion", DOC_FUNCTION, "(float x)",
     "Convert a number to a float.\n"
     "\n"
     "Floats pass through. An int converts exactly up to 2^53 (9007199254740992) either "
     "side of zero. Past that it may fall between two floats and becomes the nearest, or the even one if "
     "they are equally near: `(float 9007199254740993)` is `9007199254740992.0`. A non-number panics."},
    {"string", "conversion", DOC_FUNCTION, "(string *values)",
     "Convert each value to a string and concatenate the results.\n"
     "\n"
     "`(string \"n=\" 42 \" sym=\" 'x)` is `\"n=42 sym=x\"`, and `(string)` is `\"\"`. A string stays as "
     "is, a symbol becomes its name and an int prints in decimal. Every other type prints as `repr` "
     "does: `(string 1.5)` is `\"1.5\"`, `(string true)` is `\"true\"`, `(string '(1 \"a\"))` is "
     "`\"(1 \\\"a\\\")\"` (strings nested in a collection stay quoted) and `(string car)` is `\"<intrinsic>\"`. "
     "Nothing panics. To join many strings, `join` is linear where repeated `string` "
     "is quadratic."},
    {"repr", "conversion", DOC_FUNCTION, "(repr x)",
     "The text form of any value, as the REPL prints it; the inverse of `read`.\n"
     "\n"
     "`(repr \"a\")` is `\"\\\"a\\\"\"`, while `(string \"a\")` is `\"a\"`. `(read (repr x))` equals `x` for "
     "ints, floats, booleans, strings, symbols, and lists of these. Floats print the shortest text that reads back "
     "exactly (`0.1`, `3.0`). They are written out in full from `0.000001` up to below `1e21` "
     "(`1e10` prints as `10000000000.0`), and with an exponent outside that range (`1e21`, `1.5e-7`); "
     "infinities print as `inf` and `-inf`. A symbol whose name wouldn't read back as that symbol (`(symbol \"a b\")`, "
     "`(symbol \"true\")`, `(symbol \"1x\")`) prints escaped, as `@\"a b\"`. Dicts and sets print in "
     "constructor form, `(dict ('a 1))`, and so do values of a type that derives `Repr` (see `type`): "
     "`(Point 1 'a)`. That text is code, which evaluates to an equal value, so a list inside one prints "
     "quoted, or as `(list ...)` if it holds another: `(dict ('path (list (Point 1 2))))`. "
     "A list that isn't inside one prints as data, even if it holds one: `((Point 1 2))`. `read` then gives "
     "back a list of code. "
     "Exactly one argument.\n"
     "\n"
     "Values with no source form print in angle brackets: functions and macros as `<function>`, "
     "`<macro>`, `<intrinsic>` or `<intrinsic-macro>`, an evaluation context as `<eval-env>`, a "
     "value of a type that doesn't derive `Repr` as its type's name, `<Point>`, and an "
     "uninterned symbol as `<unique name serial>`, such as `<unique G__0 3>`. The serial tells apart "
     "two uninterned symbols with the same name; `missing` has none and prints as `<unique missing>`. "
     "The reader rejects `<` followed by a letter, so none of these reads back as anything."},
    {"symbol", "conversion", DOC_FUNCTION, "(symbol name)",
     "The interned symbol named by the string `name`; a symbol passes through.\n"
     "\n"
     "`(symbol \"foo\")` is `'foo`. Any characters are allowed except NUL, which panics, as does any "
     "other type. A name the reader can't produce bare is written `@\"...\"`, with string escapes: "
     "`(symbol \"a b\")` is `'@\"a b\"`, and `(symbol \"true\")` is the symbol, not the boolean. For a "
     "fresh symbol no one else can recreate, use `unique` or `gensym`."},

    // ---- Type predicates ------------------------------------------------------
    {"is-list", "predicates", DOC_FUNCTION, "(is-list x)",
     "`true` if `x` is a list, including the empty list `nil`."},
    {"is-nil", "predicates", DOC_FUNCTION, "(is-nil x)", "`true` if `x` is the empty list `nil`."},
    {"is-int", "predicates", DOC_FUNCTION, "(is-int x)", "`true` if `x` is an int."},
    {"is-float", "predicates", DOC_FUNCTION, "(is-float x)", "`true` if `x` is a float."},
    {"is-boolean", "predicates", DOC_FUNCTION, "(is-boolean x)",
     "`true` if `x` is `true` or `false`. `nil` is not a boolean."},
    {"is-string", "predicates", DOC_FUNCTION, "(is-string x)", "`true` if `x` is a string."},
    {"is-symbol", "predicates", DOC_FUNCTION, "(is-symbol x)",
     "`true` if `x` is a symbol, interned or not (`missing` is a symbol too)."},
    {"is-function", "predicates", DOC_FUNCTION, "(is-function x)",
     "`true` if `x` is a function, written in Lyra or built in. Macros and special forms are not "
     "functions."},
    {"is-macro", "predicates", DOC_FUNCTION, "(is-macro x)",
     "`true` if `x` is a macro defined in Lyra, such as `fn`. Special forms like `if` are not macros: "
     "see `is-special-form`."},
    {"is-special-form", "predicates", DOC_FUNCTION, "(is-special-form x)",
     "`true` if `x` is a built-in special form such as `if`. Macros written in Lyra are not: see "
     "`is-macro`."},
    {"is-dict", "predicates", DOC_FUNCTION, "(is-dict x)", "`true` if `x` is a dict."},
    {"is-set", "predicates", DOC_FUNCTION, "(is-set x)", "`true` if `x` is a set."},

    // ---- Lists ----------------------------------------------------------------
    {"nil", "lists", DOC_LITERAL, NULL,
     "The empty list, `()`. With `false`, one of the only two falsy values.\n"
     "\n"
     "Literal syntax for `()`, which it reads as and prints as: `nil` and `()` are the same value, "
     "`'(nil)` is `(())`, and `nil` can't be bound. `@\"nil\"` is the symbol with that name."},
    {"car", "lists", DOC_FUNCTION, "(car lst)",
     "The first element of `lst`, or `nil` if `lst` is empty.\n"
     "\n"
     "`(car '(1 2 3))` is `1`. A non-list panics."},
    {"cdr", "lists", DOC_FUNCTION, "(cdr lst)",
     "Everything after the first element of `lst`, or `nil` if `lst` is empty.\n"
     "\n"
     "`(cdr '(1 2 3))` is `(2 3)`. A non-list panics."},
    {"cons", "lists", DOC_FUNCTION, "(cons x lst)",
     "A new list with `x` in front of the list `lst`.\n"
     "\n"
     "`(cons 1 '(2 3))` is `(1 2 3)`. `lst` must be a list: there are no improper (dotted) lists, so "
     "`(cons 1 2)` panics."},
    {"list", "lists", DOC_FUNCTION, "(list *items)",
     "A new list of the evaluated arguments, in order.\n"
     "\n"
     "`(list 1 (+ 1 1) 3)` is `(1 2 3)`; `(list)` is `nil`. The result never shares structure with "
     "anything you hold."},
    {"count", "lists", DOC_FUNCTION, "(count coll)",
     "The number of items in a list, entries in a dict or set, or bytes in a string.\n"
     "\n"
     "Strings count bytes, not characters: a character outside ASCII takes 2 to 4 bytes. Anything else "
     "panics."},
    {"reverse", "lists", DOC_FUNCTION, NULL,
     "A list of the elements of `lst` in reverse order.\n"
     "\n"
     "`(reverse '(1 2 3))` is `(3 2 1)`."},
    {"map", "lists", DOC_FUNCTION, NULL,
     "A list of `(f item)` for each item of `lst`, in order.\n"
     "\n"
     "`(map (lambda (x) (* x 2)) '(1 2 3))` is `(2 4 6)`. Takes exactly one list."},
    {"filter", "lists", DOC_FUNCTION, NULL,
     "The items of `lst` for which `(f item)` is truthy, in order.\n"
     "\n"
     "`(filter (lambda (x) (> x 1)) '(1 2 3))` is `(2 3)`."},
    {"foldl", "lists", DOC_FUNCTION, NULL,
     "Reduce `lst` from the left: `(f (f (f acc x1) x2) x3)`.\n"
     "\n"
     "`f` takes the accumulator first, then an item. `(foldl + 0 '(1 2 3))` is `6`, and "
     "`(foldl - 0 '(1 2))` is `-3`. Runs in constant stack space (tail recursive)."},
    {"foldr", "lists", DOC_FUNCTION, NULL,
     "Reduce `lst` from the right: `(f x1 (f x2 (f x3 acc)))`.\n"
     "\n"
     "`f` takes an item first, then the accumulator, the reverse of `foldl`'s `f`. The list comes "
     "last, as in `foldl`: `(foldr cons nil '(1 2 3))` is `(1 2 3)`. Runs in constant stack space: it "
     "folds over a reversed copy of `lst`."},

    // ---- Calling functions ----------------------------------------------------
    {"apply", "functions", DOC_FUNCTION, "(apply f args)",
     "Call `f` with the elements of the list `args` as its arguments.\n"
     "\n"
     "`(apply + '(1 2 3))` is `6`, and `(apply f xs)` is the call `(f *xs)` (a spread, see "
     "`lambda`). The call is in tail position. A non-callable `f` panics, and so does "
     "a macro or special form: macros are expanded at compile time, so they can only be called by name."},

    // ---- Dicts and sets -------------------------------------------------------
    {"dict", "dicts", DOC_SPECIAL_FORM, "(dict *pairs)",
     "A dict built from `(key value)` pairs, both parts evaluated: `(dict ('a 1) ('b (+ 1 1)))`.\n"
     "\n"
     "A repeated key keeps its last value. `(dict)` is the empty dict. Anything other than a "
     "two-element list panics, as does a key without total equality (a function or macro)."},
    {"set", "dicts", DOC_FUNCTION, "(set *members)",
     "A set of the given members: `(set 'a 'b 'c)`. Duplicates collapse.\n"
     "\n"
     "`(set)` is the empty set. A member without total equality (a function or macro) panics."},
    {"get", "dicts", DOC_FUNCTION, "(get d key)\n(get d key default)",
     "The value stored under `key` in dict `d`, or `missing` (or `default`, if given) when absent.\n"
     "\n"
     "`missing` is distinct from a stored `nil`. Not for sets: use `contains` to test membership.\n"
     "\n"
     "If `d` is a value of a type defined with `type`, `(get d 'x)` reads its field `x`. A field the "
     "value doesn't have panics, and a `default` isn't allowed, since the type says which fields there "
     "are."},
    {"assoc", "dicts", DOC_FUNCTION, "(assoc d key value)",
     "A copy of dict `d` with `key` bound to `value` (added or replaced).\n"
     "\n"
     "If `d` is a value of a type defined with `type`, `(assoc d 'x 10)` is a copy with `10` in its "
     "field `x`, and panics if it has no such field."},
    {"dissoc", "dicts", DOC_FUNCTION, "(dissoc d key)",
     "A copy of dict `d` without `key`; `d` itself if `key` is absent."},
    {"contains", "dicts", DOC_FUNCTION, "(contains coll x)",
     "`true` if `x` is a key of the dict `coll`, or a member of the set `coll`."},
    {"set-add", "dicts", DOC_FUNCTION, "(set-add s x)", "A copy of set `s` with `x` added."},
    {"set-remove", "dicts", DOC_FUNCTION, "(set-remove s x)",
     "A copy of set `s` without `x`; unchanged if `x` is absent."},
    {"union", "dicts", DOC_FUNCTION, "(union s *sets)",
     "The set of members in any of the sets.\n"
     "\n"
     "At least one set; `(union)` panics."},
    {"intersection", "dicts", DOC_FUNCTION, "(intersection s *sets)",
     "The set of members in every one of the sets.\n"
     "\n"
     "At least one set; `(intersection)` panics."},
    {"difference", "dicts", DOC_FUNCTION, "(difference s *sets)",
     "The members of `s` that are in none of the other sets.\n"
     "\n"
     "`(difference a b c)` keeps the members of `a` in neither `b` nor `c`."},
    {"keys", "dicts", DOC_FUNCTION, "(keys d)",
     "A list of the keys of dict `d`, in no particular order."},
    {"values", "dicts", DOC_FUNCTION, "(values d)",
     "A list of the values of dict `d`, in no particular order."},
    {"entries", "dicts", DOC_FUNCTION, "(entries d)",
     "A list of the `(key value)` pairs of dict `d`, in no particular order."},
    {"members", "dicts", DOC_FUNCTION, "(members s)",
     "A list of the members of set `s`, in no particular order."},
    {"missing", "dicts", DOC_VALUE, NULL,
     "The value `get` returns for an absent key, and string functions return on failure.\n"
     "\n"
     "Test for it with `(= x missing)`. It is an uninterned symbol (it prints as `<unique missing>`), so no "
     "other value equals it, and it is distinct from a stored `nil`."},

    // ---- Strings --------------------------------------------------------------
    {"byte", "strings", DOC_FUNCTION, "(byte s i)",
     "The byte at offset `i` of string `s`, as an int 0-255, or `missing` if `i` is out of range."},
    {"slice", "strings", DOC_FUNCTION, "(slice s start end)",
     "The bytes of `s` from offset `start` up to (not including) `end`, as a string.\n"
     "\n"
     "Returns `missing` unless `0 <= start <= end <= (count s)`, or if `start` or `end` would split a "
     "multi-byte UTF-8 character. `(slice \"abc\" 1 2)` is `\"b\"`."},
    {"find", "strings", DOC_FUNCTION, "(find s sub)\n(find s sub start)",
     "The byte offset of the first occurrence of `sub` in `s` (at or after `start`), or `missing`.\n"
     "\n"
     "`(find \"abc\" \"c\")` is `2`. An empty `sub` matches at `start`. A `start` outside "
     "`[0, (count s)]` or inside a multi-byte character gives `missing`."},
    {"starts-with", "strings", DOC_FUNCTION, "(starts-with s prefix)",
     "`true` if string `s` begins with `prefix`. Every string starts with `\"\"`."},
    {"ends-with", "strings", DOC_FUNCTION, "(ends-with s suffix)",
     "`true` if string `s` ends with `suffix`. Every string ends with `\"\"`."},
    {"parse-int", "strings", DOC_FUNCTION, "(parse-int s)",
     "The int written in string `s`, or `missing` if it isn't one.\n"
     "\n"
     "The whole string must be an optional sign and decimal digits: no whitespace or trailing text. "
     "Values outside the int range give `missing`. `(parse-int \"-42\")` is `-42`."},
    {"bytes", "strings", DOC_FUNCTION, "(bytes s)",
     "The bytes of string `s` as a list of ints 0-255. `(bytes \"ab\")` is `(97 98)`."},
    {"from-bytes", "strings", DOC_FUNCTION, "(from-bytes lst)",
     "The string made of the bytes in `lst`, a list of ints 0-255.\n"
     "\n"
     "`(from-bytes '(97 98))` is `\"ab\"`. An element that isn't an int in 0-255 panics."},
    {"join", "strings", DOC_FUNCTION, "(join strings separator)",
     "Concatenate a list of strings with `separator` between them.\n"
     "\n"
     "`(join '(\"a\" \"b\") \", \")` is `\"a, b\"`. Builds the result in one pass, so it is linear in "
     "the output size. A non-string element panics."},

    // ---- Symbols, macros and evaluation ---------------------------------------
    {"gensym", "meta", DOC_FUNCTION, "(gensym)",
     "A fresh uninterned symbol, for names a macro introduces.\n"
     "\n"
     "Prints as `<unique G__0 3>`, `<unique G__1 4>`, ... (see `repr`), but its identity makes it "
     "unique, not its name: typing "
     "`'G__0` gives a different symbol. Use it for a variable in code that a macro builds with `list` or "
     "`cons`, so it can't capture or collide with the caller's names. A `quasiquote` template doesn't "
     "need it: the names it binds are private already (see `define-macro`)."},
    {"unique", "meta", DOC_FUNCTION, "(unique)\n(unique name)",
     "A fresh uninterned symbol equal only to itself, with an optional print name.\n"
     "\n"
     "`name` may be a symbol or a string and only affects printing: `(unique 'not-found)` prints as "
     "`<unique not-found 7>` (the serial varies; see `repr`), and `(= (unique 'x) (unique 'x))` is `false`. Meant for values such as error "
     "identities that no other code can recreate. Match one with a value pattern: "
     "`(match e (,not-found ...))`."},
    {"expand-macro-once", "meta", DOC_FUNCTION, "(expand-macro-once form)",
     "Expand the macro call `form` one step, without evaluating it.\n"
     "\n"
     "After `(define-macro twice (lambda (x) (list '+ x x)))`, `(expand-macro-once '(twice 3))` is "
     "`(+ 3 3)`. Only macros written in Lyra expand: special forms, function calls and atoms come back unchanged. `form` is an ordinary "
     "argument, so quote it. It always expands afresh with the macro's current definition, and never "
     "changes how `form` itself would evaluate.\n"
     "\n"
     "A name written in the macro's template is shown as a plain symbol unless that could mislead. Then it "
     "says where it comes from: `<name helper \"m/chk.lyra\">` is that file's own `helper`, `<name + prelude>` "
     "the built-in `+`, `<name helper>` one defined at the REPL, and `<name t 3>` a name written by the "
     "file's third use of a macro and private to it, or one that can't be told apart from that before the "
     "macro calls around it are expanded. In a macro's own code nothing is made plain, since the result can become "
     "part of the macro's expansion, where a plain name could mean something of the caller's. Outside a "
     "macro the result is ordinary code: if you evaluate it somewhere else, or a macro returns it later, its "
     "plain names mean what they mean there."},
    {"expand-macro", "meta", DOC_FUNCTION, "(expand-macro form)",
     "Expand `form` repeatedly at its head until the head is no longer a macro.\n"
     "\n"
     "Only the head is ever expanded: subforms are never touched, so a macro call nested inside the result stays unexpanded. Like `expand-macro-once`, special forms, calls and atoms come back "
     "unchanged, a template's names are shown the same way, and it always uses the macros' current definitions. Panics if `form` is still a macro call after 1024 expansions."},
    {"read", "meta", DOC_FUNCTION, "(read text)",
     "Parse the first form in string `text` into data, without evaluating it.\n"
     "\n"
     "`(read \"(1 'x)\")` is `(1 (quote x))`. Trailing text is ignored. An empty string, or a syntax "
     "error, gives `missing`. The inverse of `repr`."},
    {"read-many", "meta", DOC_FUNCTION, "(read-many text)",
     "Parse every form in string `text` into a list of data, without evaluating them.\n"
     "\n"
     "`(read-many \"1 (a b)\")` is `(1 (a b))`, and an empty string gives `()`. A syntax error anywhere "
     "gives `missing`."},
    {"doc", "meta", DOC_SPECIAL_FORM, "(doc name)",
     "Print the documentation of `name`: its kind, parameter list and description.\n"
     "\n"
     "`name` is not evaluated: write `(doc foldl)` (`(doc 'foldl)` works too). Works for any binding, "
     "including your own definitions, which show their parameter list. Returns `nil`. From a "
     "terminal, `lyra doc NAME` does the same, and `lyra doc --all` lists every built-in name."},

    // ---- Input and output -----------------------------------------------------
    {"print", "io", DOC_FUNCTION, "(print *values)",
     "Write the values to stdout, then a newline. Returns `nil`.\n"
     "\n"
     "Arguments that aren't strings are converted as `string` does: `(print 3)` writes `3` and "
     "`(print '(1 \"a\"))` writes `(1 \"a\")`. `(print \"a\" \"b\")` writes `ab`. Output is flushed "
     "after every call."},
    {"write", "io", DOC_FUNCTION, "(write *values)",
     "Write the values to stdout with no newline. Returns `nil`.\n"
     "\n"
     "Like `print` otherwise: non-string arguments are converted as `string` does, and output is "
     "flushed after every call."},
    {"read-file", "io", DOC_FUNCTION, "(read-file path)",
     "The whole contents of the file at `path` as a string, or `nil` if it can't be read.\n"
     "\n"
     "Bytes are read exactly (binary mode, no newline translation). Paths are UTF-8; a NUL in the path "
     "panics. Provisional: expected to be replaced by a streaming API."},
    {"write-file", "io", DOC_FUNCTION, "(write-file path text)",
     "Write the string `text` to the file at `path`, creating or truncating it.\n"
     "\n"
     "Returns `true`, or `nil` if the file couldn't be opened or fully written (nothing is printed). "
     "Bytes are written exactly (binary mode). Provisional, like `read-file`."},
    {"load-file", "io", DOC_FUNCTION, "(load-file path)",
     "The contents of the file at `path` as a string.\n"
     "\n"
     "On failure it prints a message to stdout and returns `nil`; prefer `read-file`, which prints "
     "nothing."},
    {"list-directory", "io", DOC_FUNCTION, "(list-directory path)",
     "A list of the names of the entries in the directory `path`.\n"
     "\n"
     "Excludes `.` and `..`. Order depends on the operating system. On failure it prints a message to "
     "stdout and returns `nil`."},

    // ---- Errors and the process -----------------------------------------------
    {"panic", "process", DOC_FUNCTION, "(panic *message-parts)",
     "Stop evaluation with an error message: `(panic \"bad value: \" (repr x))`.\n"
     "\n"
     "The arguments are concatenated, converting non-strings as `string` does, so `(panic \"got \" 3)` "
     "works. A panic can't be caught from Lyra code: a "
     "script, or a program piped into `lyra`, exits with status 1 and the message on stderr, and the "
     "REPL returns to its prompt."},
    {"panic-with-status", "process", DOC_FUNCTION, "(panic-with-status status *message-parts)",
     "Like `panic`, but a script or piped program exits with `status` (an int 1-255) instead of 1.\n"
     "\n"
     "The message parts are converted as in `panic`. An invalid status is itself an ordinary panic. "
     "At the REPL's prompt it behaves exactly like `panic`."},
    {"exit", "process", DOC_FUNCTION, "(exit)\n(exit code)",
     "End the process with exit status `code` (default 0), after flushing output.\n"
     "\n"
     "Remaining forms are not evaluated and no final value is printed. In the REPL it ends the "
     "session. A code that isn't an int, or doesn't fit in 32 bits, panics."},
    {"command-line-args", "process", DOC_FUNCTION, "(command-line-args)",
     "A fresh list of strings: the script path, then the program's arguments.\n"
     "\n"
     "`lyra build.lyra a b` gives `(\"build.lyra\" \"a\" \"b\")`, `lyra -c CODE x` gives `(\"-c\" \"x\")`, "
     "and the REPL gives `(\"\")`."},

    // ---- Modules --------------------------------------------------------------
    {"import", "modules", DOC_SPECIAL_FORM, "(import \"path.lyra\" (*names))\n(import library (*names))",
     "Load a module and bind the listed names, which it must export, in the current file.\n"
     "\n"
     "`(import \"util/text.lyra\" (split join))` loads the file `util/text.lyra`, relative to the "
     "directory of the file the `import` is written in (the working directory at the REPL and for "
     "`-c`); `..` and absolute paths work too. `(import math (square))`, with a bare name, loads the library `lib/math.lyra` from the "
     "`lib` directory beside the program's entry file; `/` in the name reaches subdirectories. That "
     "`lib` directory is provisional, until there is a package manager (#276). Returns `nil`.\n"
     "\n"
     "- A module is loaded once per program, the first time it is imported, and every importer "
     "shares it, however each spells its path. Its definitions see each other and its own imports, never the importer's names, so "
     "an imported function works even if it calls one you didn't import.\n"
     "- Importing a name the module doesn't export panics and binds none of the names, and so does "
     "an import cycle (a module that "
     "imports itself, directly or through others): the message names the cycle.\n"
     "- Only a module can be imported: importing a script (a file with top-level code that isn't a "
     "definition) panics, naming the first such form.\n"
     "- `import` is allowed only at the top level of a file, not inside a function. Every `import` "
     "written in a file takes effect before anything else in it runs, wherever it is written, in a "
     "module and a script alike, so a definition can use a name imported below it, and a failed import "
     "stops the file before any of its code has run. A `-c` string and each REPL entry work the same "
     "way. An `import` inside a top-level `begin`, or one that a macro call expands to, is the "
     "exception: it takes effect where it is.\n"
     "- A file, `-c` string or REPL entry is read whole before any of it runs: a syntax error anywhere "
     "in it, or in a module it imports, stops it before any of its forms run.\n"
     "- Known gap (#122, Q9, to be fixed): an imported macro's expansion is evaluated in the importer, so it can "
     "only use names the importer can see, not its own module's private ones."},
    {"export", "modules", DOC_SPECIAL_FORM, "(export *names)",
     "Make names defined in this module available to files that import it.\n"
     "\n"
     "Allowed anywhere at a module's top level, any number of times. Each name must be defined in the "
     "module by the time it has loaded, by a definition or by an `import` (so a module can re-export "
     "what it imports), or importing the module panics. Returns `nil`.\n"
     "\n"
     "A module may contain only definitions at its top level: `define`, `define-macro`, `type`, `fn` (or "
     "another macro that expands to definitions), `export` and `import`, and `begin` around them. Any "
     "other top-level form makes the file a script, and importing it panics. A definition's value "
     "should be computed without effects (no printing or file I/O), since it runs when the module "
     "loads; that is allowed for now but can't be checked yet.\n"
     "\n"
     "When a module is run directly, and at the REPL, `export` does nothing. A file run directly that "
     "uses `export` but also has a top-level form that isn't a definition panics, naming that form's "
     "line: exporting says the file is a module."},
};
const size_t builtin_doc_count = sizeof builtin_docs / sizeof builtin_docs[0];
