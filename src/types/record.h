#pragma once

// Values of the types a program defines with `type` (#409). A type has one or
// more cases, each made by a constructor and holding its fields by position:
//
//     (type Shape (Circle radius) (Rect width height) (deriving Eq Repr))
//
// The special form is read in builtins/intrinsics_type.c. This is what it
// makes: a RecordType, a Variant for each case, and for each a constructor, a
// TYPE_FUNCTION whose callable is a CONSTRUCTOR. A value is a TYPE_RECORD that
// points to its Variant. All of them are GC objects and never change once made.

#include <stdbool.h>
#include <stddef.h>
#include "types/value.h"

// What a type's `deriving` clause asks for
typedef enum Derive {
    DERIVE_EQ = 1,
    DERIVE_HASH = 2,
    DERIVE_REPR = 4,
    DERIVE_ORDER = 8
} Derive;

typedef struct RecordType {
    UT_string *name;      // a symbol key (symbol.h): utstring_body is the print name. A template's has
                          // its tags (eval/names.h), and so has a constructor's: both are private to
                          // that use of the macro
    Value *module;        // the id of the file that defines it, a string; NULL at the REPL and the like
    Value *form;          // the `type` form, as written: the fields' types are only there
    Value *constructors;  // the constructors, a list of functions in the order written
    unsigned derives;     // Derive flags
} RecordType;

struct Variant {
    RecordType *type;
    Value *name;         // the constructor's, a symbol
    Value *field_names;  // a list of symbols, without tags: `get` finds a field by a quoted name
    size_t field_count;
    size_t index;  // among the type's cases, from 0
};

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4200)  // flexible array member: standard C99, but MSVC warns
#endif
struct Record {
    Variant *variant;
    Value *fields[];  // variant->field_count of them
};
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// The value `variant`'s constructor makes of `args`, a list the caller keeps
// alive. Panics if there isn't one argument for each field.
Value *make_record(GC *gc, Variant *variant, Value *args);

// A copy of `record` (kept alive by the caller) with `value` in field `index`.
Value *record_with_field(GC *gc, Value *record, size_t index, Value *value);

// Whether `variant` has a field called `name` (a symbol), and which.
bool variant_find_field(const Variant *variant, Value *name, size_t *index);

// The variant `value` makes, if it is a constructor, or NULL.
Variant *constructor_variant(const Value *value);

// Whether `a` and `b` are the same type: the same module and name. Each
// evaluation context loads modules for itself, so one type can exist more than
// once. A file changed between two loads can give two types that differ, which
// aren't the same.
bool record_types_same(const RecordType *a, const RecordType *b);

// Whether the records `a` and `b` are of the same type and the same case, so
// that comparing their fields decides whether they are equal. Panics if they
// are of one type and it doesn't derive Eq.
bool records_same_case(Value *a, Value *b);

// What to add to `type`'s definition so that it derives `wanted` (Derive
// flags), for messages: "add `(deriving Eq)` to the end of its `type` form".
#define DERIVE_HINT_SIZE 100
const char *record_derive_hint(const RecordType *type, unsigned wanted, char out[DERIVE_HINT_SIZE]);

// The name of one Derive flag, as written: "Eq".
const char *derive_name(Derive derive);

// `record`'s type's name, as text.
const char *record_type_name(const Value *record);
