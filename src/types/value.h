#pragma once

#include <stdbool.h>
#include <inttypes.h>  // stdint.h, and PRId64 to print an as_int
#include <utstring.h>
#include <uthash.h>
#include <utarray.h>

typedef struct Value Value;
typedef struct Cons Cons;
typedef struct Closure Closure;
typedef struct Variable Variable;
typedef struct Derived Derived;
typedef struct Callable Callable;
typedef struct ChampNode ChampNode;
typedef struct Record Record;
typedef struct Variant Variant;


typedef enum ValueType {
    TYPE_CONS,
    TYPE_INT,
    TYPE_FLOAT,
    TYPE_BOOLEAN,
    TYPE_STRING,
    TYPE_SYMBOL,
    TYPE_FUNCTION,
    TYPE_MACRO,
    TYPE_DICT,  // persistent hash map (types/champ.h)
    TYPE_SET,   // persistent hash set (types/champ.h)
    TYPE_VARIADIC_MARKER,  // Internal marker for variadic parameters (*name)
    TYPE_EVAL_ENV,  // opaque evaluation context for %eval (intrinsics_eval.c)
    TYPE_RECORD     // a value of a type the program defined with `type` (types/record.h)
} ValueType;

typedef enum CallableType{
    INTRINSIC_FUNCTION,
    INTRINSIC_MACRO,
    DERIVED_FUNCTION,
    DERIVED_MACRO,
    CONSTRUCTOR, // a function: makes a value of a user-defined type (types/record.h)
    FIELD_READER // a function: reads a field of one, as `.x` does (builtins/intrinsics_field.h)
} CallableType;

// Object types for GC (so we know how to trace and free them properly)
typedef enum GCObjectType {
    GC_VALUE,
    GC_CONS,  // a list cell: a TYPE_CONS Value and its Cons
    GC_CLOSURE,
    GC_CALLABLE,
    GC_VARIABLE,
    GC_UTSTRING,
    GC_CHAMP_NODE,  // a dict/set trie node (types/champ.h)
    GC_RECORD,      // a TYPE_RECORD Value and its Record (types/record.h)
    GC_RECORD_TYPE,
    GC_VARIANT,
    GC_FREE         // not an object: a free cell
} GCObjectType;

// GC object header. Lives immediately before the object it describes, so an
// object's header is `(GCObject *)object - 1`. Every object pays for it, so
// it is kept to 8 bytes (heap.c asserts it; gc/README.md, "The header").
// `expansion` and `source` belong to a Value's source position
// (types/srcpos.h, #66) and stay 0 in every other object.
typedef struct GCObject {
    uint8_t type;        // GCObjectType
    bool marked;
    uint16_t source;     // a Value's source name id (srcpos.h); 0 if unnamed
    uint32_t expansion;  // a Value's macro expansion id (srcpos.h); 0 if none
#ifdef LYRA_GC_STATS
    // Measurement only (gc_stats.h)
    uint32_t epoch;  // collections completed when allocated
    uint32_t size;   // bytes after the header
#endif
} GCObject;

// Where the objects live (gc/heap.h)
typedef struct GCHeap GCHeap;

// The tail call an intrinsic has requested and the evaluator hasn't picked up
// yet (eval/README.md); all NULL when there is none. A GC root.
typedef struct PendingCall {
    Closure *closure;
    Value *expr;
    Callable *callable;
    Value *args;
} PendingCall;

// GC state
typedef struct GC {
    GCHeap *heap;
    size_t num_objects;
    size_t max_objects;  // trigger GC when we hit this
    size_t gensym_counter;  // numbers gensym print names (G__0, G__1, ...)
    size_t uninterned_counter;  // serial in uninterned symbol keys (see symbol.h)
    UT_array *mark_stack;  // the mark phase's worklist of object pointers, kept between collections
    Closure **tables;  // the closures that have a `defs` table (gc_note_table)
    size_t table_count;
    size_t table_capacity;
    void ***roots;  // the shadow stack: addresses of rooted C variables (gc.h)
    size_t root_count;
    size_t root_capacity;
    PendingCall pending;  // marked like a root; written by eval_tail, apply_tail and `run` (eval/eval.c)
    bool auto_collect;  // collect during allocation (gc_set_auto_collect)
    // Cumulative allocation statistics, never reset by a collection (readers
    // take deltas). Bytes include each object's GCObject header. Malloc'd
    // memory outside GC objects (uthash tables, string buffers) isn't counted.
    size_t total_allocs;
    size_t total_bytes;
    size_t collections;
    size_t peak_objects;  // most objects ever registered at once (statistics, for tests)
} GC;

/// @struct Cons
/// @brief Cons is a single link of an immutable List. 
/// 
/// Implemented here in Lisp tradition, with the convention that
/// `car` point toward the head item of the list, while `cdr` point toward the next
/// cons cell in the list. This is terminated when `cdr` points to nil.
struct Cons {
    /// @brief Pointer to head of list
    Value *car;
    /// @brief Pointer to tail of list
    Value *cdr;
};

/// @struct Variable
/// @brief Variable is an item in a Closure's overflow hash table (`defs`).
struct Variable {
    /// @brief The variable's name. 
    UT_string *key;
    /// @brief The variable's value
    Value *value;
    /// @brief A local: bound by a parameter, a `match` pattern or a body's
    /// `define` (set_local), not by a top-level definition (closure.h)
    bool is_local;
    /// @brief Mandatory struct member for uthash items
    UT_hash_handle hh;
};

/// @brief One inline binding in a Closure's `slots`.
typedef struct Binding {
    UT_string *key;
    Value *value;
    bool is_local;  // as Variable.is_local
} Binding;

/// @struct Closure
/// @brief An environment frame: the variables bound in one scope.
///
/// Each derived function or macro call creates a Closure for its parameters;
/// the closures form a linked list back to the global closure with lexical
/// binding semantics. A frame is one GC block with room for `capacity` inline
/// bindings (`slots`, sized at creation, e.g. to a lambda's parameter count).
/// A binding that doesn't fit (every binding of the global closure, a
/// `define` beyond a frame's capacity) goes into the `defs` uthash table,
/// created only on first use. A key lives in exactly one of the two, so the
/// order lookup checks them in doesn't matter (closure.c).
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4200)  // flexible array member: standard C99, but MSVC warns
#endif
struct Closure {
    Closure *parent;
    Variable *defs;
    size_t count;     // slots in use
    size_t capacity;  // slots allocated
    Binding slots[];
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

/// @brief C lang definition of a function or macro. 
///
/// @param gc The interpreter's garbage collector
/// @param closure The closure in which it is evaluated
/// @param args The arguments provided when the intrinsic was called
typedef Value *(*Intrinsic)(GC *gc, Closure *closure, Value *args);

/// @brief A Lyra function or macro.
struct Derived {
    /// @brief The function's environment of definition. This is used to implement lexical variable binding.
    Closure *closure;
    /// @brief A List of parameter tokens.
    Value *params;
    /// @brief S-expression function definition.
    Value *definition;
    /// @brief The names the body defines at body level (#121), as the name
    /// symbols written in its `define`s, in order; nil if none. Found when
    /// the `lambda` is evaluated (eval/body.h, scan_body). Every call frame
    /// binds them all, uninitialized, before the body runs (letrec*).
    Value *locals;
    /// @brief How many names `locals` holds.
    size_t local_count;
};

/// @brief Discriminated union over CallableType.
struct Callable {
    CallableType type;
    /// @brief Documentation (doc.h): a TYPE_STRING whose first line is a
    /// one-line summary, or NULL if undocumented. Not part of the callable's
    /// identity: `=` still compares callables by pointer.
    Value *doc;
    /// @brief Intrinsics only: the parameter list(s) as a user would write
    /// them, one form per line (`get` has "(get d key)" and "(get d key
    /// default)"), as a TYPE_STRING; NULL if unknown. A derived callable's parameter
    /// list is rendered from `data.as_derived.params` instead.
    Value *signature;
    /// @brief The name in the `define` or `define-macro` that made it (or, for
    /// a macro, the prelude's), for messages such as the panic for a wrong
    /// number of arguments; NULL for a function made by any other expression,
    /// even if it is bound to a name later, and for intrinsic functions, which
    /// know theirs. A symbol key (symbol.h), so
    /// utstring_body gives the print name.
    UT_string *name;
    union {
        Intrinsic as_intrinsic;
        Derived as_derived;
        Variant *as_constructor;  // whose values it makes
        Value *as_field;  // the name of the field it reads, a symbol
    } data;
};

/// @brief Union accessors for Value.
typedef union ValueData {
    Cons *as_cons;
    int64_t as_int;  // wraps on overflow: compute in uint64_t (src/types/README.md)
    double as_float;
    bool as_boolean;
    UT_string *as_string;
    UT_string *as_symbol;
    Callable *as_function;
    Callable *as_macro;
    ChampNode *as_champ;  // TYPE_DICT and TYPE_SET: the trie's root node
    Closure *as_eval_env;  // TYPE_EVAL_ENV: the context's own frame, under the prelude's root
    Record *as_record;  // TYPE_RECORD: in the same GC object as the Value, like a cell's Cons
} ValueData;

/// @brief A Lyra value: a type tag and its data.
///
/// `pos` is where the value was written (types/srcpos.h, #66): line and
/// column packed into 32 bits, 0 if unknown. It fills the padding between
/// `type` and `data` on 64-bit targets, so it costs no memory there
/// (gc.c asserts sizeof(Value) == 16). Not part of the value: `=`, hashing
/// and `repr` ignore it. The statics (nil, true, false, missing) keep 0.
struct Value {
    ValueType type;
    uint32_t pos;
    ValueData data;
};

/// @brief The one equality, shared by `=` and `match` (defined in value.c).
/// Different types are never equal; see types/README.md. Panics on two values of a
/// user-defined type that doesn't derive Eq.
bool values_equal(Value *a, Value *b);

/// @brief How `v` is written if it is one of the reader's named literals
/// (#93): "true", "false", "nil" (the empty list), "inf" or "-inf"; else NULL.
const char *value_literal_name(Value *v);
