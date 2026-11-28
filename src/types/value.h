#pragma once

#include <stdbool.h>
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
    TYPE_VARIADIC_MARKER  // Internal marker for variadic parameters (*name)
} ValueType;

typedef enum CallableType{
    INTRINSIC_FUNCTION,
    INTRINSIC_MACRO,
    DERIVED_FUNCTION,
    DERIVED_MACRO
} CallableType;

// Object types for GC (so we know how to free them properly)
typedef enum GCObjectType {
    GC_VALUE,
    GC_CONS,
    GC_CLOSURE,
    GC_CALLABLE,
    GC_VARIABLE,
    GC_UTSTRING,
    GC_CHAMP_NODE  // a dict/set trie node (types/champ.h)
} GCObjectType;

// GC object header. Lives immediately before the object it describes (one
// malloc block), so an object's header is `(GCObject *)object - 1`.
typedef struct GCObject {
    struct GCObject *next;
    bool marked;
    size_t size;
    GCObjectType type;
} GCObject;

// GC state
typedef struct GC {
    GCObject *head;
    size_t num_objects;
    size_t max_objects;  // trigger GC when we hit this
    size_t gensym_counter;  // numbers gensym print names (G__0, G__1, ...)
    size_t uninterned_counter;  // serial in uninterned symbol keys (see symbol.h)
    UT_array *mark_stack;  // the mark phase's worklist of object pointers, kept between collections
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
/// @brief Variable is an item in a Closure's hash table.
struct Variable {
    /// @brief The variable's name. 
    UT_string *key;
    /// @brief The variable's value
    Value *value;
    /// @brief Mandatory struct member for uthash items
    UT_hash_handle hh;
};

/// @struct Closure
/// @brief Storage mechanism for variable definitions.
///
/// Each Function call creates a Closure capturing the definitions inside the function.
/// The closures form a linked list back to the global closure with lexical binding semantics.
struct Closure {
    Variable *defs;
    Closure *parent;
};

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
};

/// @brief Discriminated union over CallableType.
struct Callable {
    CallableType type;
    union {
        Intrinsic as_intrinsic;
        Derived as_derived;
    } data;
};

/// @brief Union accessors for Value.
typedef union ValueData {
    Cons *as_cons;
    int as_int;
    float as_float;
    bool as_boolean;
    UT_string *as_string;
    UT_string *as_symbol;
    Callable *as_function;
    Callable *as_macro;
    ChampNode *as_champ;  // TYPE_DICT and TYPE_SET: the trie's root node
} ValueData;

/// @brief 
struct Value {
    ValueType type;
    ValueData data;
};

/// @brief The one equality, shared by `=` and `match` (defined in value.c).
/// Different types are never equal; see "Intrinsic Functions" in ARCHITECTURE.md.
bool values_equal(Value *a, Value *b);
