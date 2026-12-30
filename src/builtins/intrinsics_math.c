// Arithmetic, comparisons (`=` included) and number conversions.

#include <math.h>
#include "builtins/intrinsics.h"
#include "builtins/intrinsics_args.h"
#include "builtins/intrinsics_record.h"
#include "types/repr.h"
#include "types/list.h"
#include "types/boolean.h"
#include "types/int.h"
#include "types/float.h"
#include "types/string.h"
#include "panic/panic.h"

// Panic unless `v` is an int or a float.
static void expect_number(GC *gc, const char *name, Value *v) {
    if (v->type != TYPE_INT && v->type != TYPE_FLOAT) {
        lyra_panic("%s expects numbers, but got %s", name, utstring_body(repr(gc, v)));
    }
}

// Panic with `fmt`, which takes three strings: `name`, then the reprs of `a`
// and `b`. Each repr allocates, so the first stays rooted while the second
// is built (the panic itself drops the root).
LYRA_NORETURN static void panic_with_reprs(GC *gc, const char *fmt, const char *name, Value *a, Value *b) {
    GC_ROOT(gc, b);
    UT_string *a_repr = repr(gc, a);
    GC_ROOT(gc, a_repr);
    UT_string *b_repr = repr(gc, b);
    lyra_panic(fmt, name, utstring_body(a_repr), utstring_body(b_repr));
}

// Lyra floats are never NaN (#17, #218): a float operation whose result would
// be NaN panics instead, naming its operands. `lhs` is the running result
// before the step and `rhs` the operand it met.
static void check_float_result(GC *gc, const char *name, double result, double lhs, Value *rhs) {
    if (!isnan(result)) return;
    Value *lhs_value = make_float(gc, lhs);
    GC_ROOT(gc, lhs_value);
    panic_with_reprs(gc, "%s cannot combine %s and %s: the result is not a number (NaN)", name, lhs_value, rhs);
}

// Two's-complement negation computed in unsigned arithmetic (no signed-overflow
// UB). Converting unsigned back to signed is implementation-defined before C23,
// but wraps (as we need) on gcc, clang and MSVC.
static int64_t wrapping_negate(int64_t n) {
    return (int64_t)(0 - (uint64_t)n);
}

// Shared by + - * : folds `args` left to right. All operands must be the same
// numeric type (all ints or all floats); mixing them panics, since Lyra has no
// implicit conversions (use `int` / `float` to convert explicitly).
// For + and - the first argument is the starting value: 0.0 + -0.0 is 0.0, so
// summing from zero would lose the sign of a negative zero (#368).
// The empty fold is the int identity (0 for +, 1 for *); (-) panics.
// A float step whose result would be NaN (inf - inf, 0.0 * inf) panics.
// With a single argument, - negates it.
// Int arithmetic wraps around in two's complement. It is computed in unsigned
// arithmetic (well-defined modulo 2^64) so signed-overflow UB never happens.
typedef enum { ARITH_ADD, ARITH_SUB, ARITH_MUL } ArithOp;

static Value *arith_fold(GC *gc, const char *name, ArithOp op, Value *args) {
    uint64_t int_result = (op == ARITH_MUL) ? 1 : 0;
    double float_result = 1.0;  // used by * only: + and - start from the first operand
    Value *first_arg = NULL;  // determines the type of the whole fold
    Value *all_args = args;

    for (; !is_nil(args); args = list_tail(args)) {
        Value *arg = list_head(args);
        expect_number(gc, name, arg);

        if (!first_arg) {
            first_arg = arg;
            if (op != ARITH_MUL) {
                if (arg->type == TYPE_FLOAT) float_result = arg->data.as_float;
                else int_result = (uint64_t)arg->data.as_int;
                continue;
            }
        } else if (arg->type != first_arg->type) {
            panic_with_reprs(gc, "%s cannot combine %s and %s: mixed int and float", name, first_arg, arg);
        }

        if (arg->type == TYPE_FLOAT) {
            double operand = arg->data.as_float;
            double before = float_result;
            switch (op) {
                case ARITH_ADD: float_result += operand; break;
                case ARITH_SUB: float_result -= operand; break;
                case ARITH_MUL: float_result *= operand; break;
            }
            check_float_result(gc, name, float_result, before, arg);
        } else {
            uint64_t operand = (uint64_t)arg->data.as_int;
            switch (op) {
                case ARITH_ADD: int_result += operand; break;
                case ARITH_SUB: int_result -= operand; break;
                case ARITH_MUL: int_result *= operand; break;
            }
        }
    }

    if (op == ARITH_SUB && !first_arg) {
        lyra_panic("- expects at least 1 argument, but got 0");
    }
    if (op == ARITH_SUB && is_nil(list_tail(all_args))) {
        // (- x) negates
        if (first_arg->type == TYPE_FLOAT) return make_float(gc, -float_result);
        return make_int(gc, wrapping_negate((int64_t)int_result));
    }

    if (first_arg && first_arg->type == TYPE_FLOAT) return make_float(gc, float_result);
    return make_int(gc, (int64_t)int_result);
}

Value *intrinsic_add(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (+ arg1 arg2 ...)
    return arith_fold(gc, "+", ARITH_ADD, args);
}

Value *intrinsic_sub(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (- arg1 arg2 ...)
    return arith_fold(gc, "-", ARITH_SUB, args);
}

Value *intrinsic_mul(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (* arg1 arg2 ...)
    return arith_fold(gc, "*", ARITH_MUL, args);
}

Value *intrinsic_div(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (/ x) is 1/x; (/ arg1 arg2 ...) -- true division, always produces a float. int/int
    // converts each to float first, rounding one past 2^53 to the nearest; mixed
    // int/float panics.
    if (is_nil(args)) {
        lyra_panic("/ expects at least 1 argument, but got 0");
    }

    Value *first = list_head(args);
    expect_number(gc, "/", first);
    double float_result = (first->type == TYPE_FLOAT) ? first->data.as_float : (double)first->data.as_int;

    // (/ x) is the reciprocal 1/x
    if (is_nil(list_tail(args))) {
        if (float_result == 0.0) {
            lyra_panic("division by zero");
        }
        return make_float(gc, 1.0 / float_result);
    }

    for (args = list_tail(args); !is_nil(args); args = list_tail(args)) {
        Value *arg = list_head(args);
        expect_number(gc, "/", arg);
        if (arg->type != first->type) {
            panic_with_reprs(gc, "%s cannot combine %s and %s: mixed int and float", "/", first, arg);
        }
        double divisor = (arg->type == TYPE_FLOAT) ? arg->data.as_float : (double)arg->data.as_int;
        if (divisor == 0.0) {
            lyra_panic("division by zero");
        }
        double before = float_result;
        float_result /= divisor;
        check_float_result(gc, "/", float_result, before, arg);
    }

    return make_float(gc, float_result);
}

// Shared by divmod, div and mod, so they always agree: check that `args` is
// two ints with a nonzero divisor, and divide, rounding toward negative
// infinity (Python style), so the remainder takes the divisor's sign.
typedef struct { int64_t quot, rem; } FloorDivision;

static FloorDivision floor_divide(GC *gc, const char *name, Value *args) {
    expect_arity(name, args, 2);
    Value *dividend = list_index(args, 0);
    Value *divisor = list_index(args, 1);
    if (dividend->type != TYPE_INT || divisor->type != TYPE_INT) {
        panic_with_reprs(gc, "%s expects integers, but got %s and %s", name, dividend, divisor);
    }
    int64_t a = dividend->data.as_int, b = divisor->data.as_int;
    if (b == 0) {
        lyra_panic("division by zero");
    }
    if (b == -1) {
        // INT64_MIN / -1 and INT64_MIN % -1 are UB in C (and trap on x86). Like
        // + - *, the quotient wraps (to INT64_MIN); the remainder is 0.
        return (FloorDivision){wrapping_negate(a), 0};
    }
    // C truncates toward zero; adjust to floor. This cannot overflow: b != -1,
    // so quot is far from INT64_MIN, and rem and b have opposite signs here.
    FloorDivision d = {a / b, a % b};
    if (d.rem != 0 && ((d.rem < 0) != (b < 0))) {
        d.quot -= 1;
        d.rem += b;
    }
    return d;
}

// `div` and `mod`; `intrinsic_div` is `/`, which gives a float.
Value *intrinsic_floor_div(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (div dividend divisor) => quotient
    return make_int(gc, floor_divide(gc, "div", args).quot);
}

Value *intrinsic_floor_mod(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (mod dividend divisor) => remainder
    return make_int(gc, floor_divide(gc, "mod", args).rem);
}

Value *intrinsic_divmod(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (divmod dividend divisor) => (quotient remainder)
    FloorDivision d = floor_divide(gc, "divmod", args);

    Value *result = list_append(gc, make_int(gc, d.rem), NIL);
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, result);
    Value *quot_val = make_int(gc, d.quot);
    result = list_append(gc, quot_val, result);
    gc_root_restore(gc, roots);

    return result;
}

Value *intrinsic_eq(GC *gc, Closure *closure, Value *args) {
    (void)gc;
    (void)closure;
    // (= arg1 arg2)
    expect_arity("=", args, 2);

    Value *first = list_index(args, 0);
    Value *second = list_index(args, 1);

    return values_equal(first, second) ? TRUE : FALSE;
}

typedef enum { CMP_LT, CMP_LE, CMP_GT, CMP_GE } CmpOp;

// Shared by < <= > >=. Exactly two numbers of the same type, two strings
// (compared bytewise) or two values of a type that derives Order.
static Value *compare_numbers(GC *gc, const char *name, CmpOp op, Value *args) {
    expect_arity(name, args, 2);

    Value *a = list_index(args, 0);
    Value *b = list_index(args, 1);
    if (a->type == TYPE_STRING && b->type == TYPE_STRING) {
        int c = string_compare(a, b);
        return (op == CMP_LT ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_GT ? c > 0 : c >= 0) ? TRUE : FALSE;
    }
    if ((a->type != TYPE_INT && a->type != TYPE_FLOAT) || (b->type != TYPE_INT && b->type != TYPE_FLOAT)) {
        if (a->type == TYPE_RECORD && b->type == TYPE_RECORD) {
            int c = record_order(gc, name, a, b);
            return (op == CMP_LT ? c < 0 : op == CMP_LE ? c <= 0 : op == CMP_GT ? c > 0 : c >= 0) ? TRUE : FALSE;
        }
        panic_with_reprs(gc, a->type == TYPE_RECORD || b->type == TYPE_RECORD
                                 ? "%s expects two numbers, two strings or two values of one type, but got %s and %s"
                                 : "%s expects two numbers or two strings, but got %s and %s",
                         name, a, b);
    }
    if (a->type != b->type) {
        panic_with_reprs(gc, "%s cannot compare %s and %s: mixed int and float", name, a, b);
    }

    bool result;
    if (a->type == TYPE_INT) {
        int64_t x = a->data.as_int, y = b->data.as_int;
        result = op == CMP_LT ? x < y : op == CMP_LE ? x <= y : op == CMP_GT ? x > y : x >= y;
    } else {
        double x = a->data.as_float, y = b->data.as_float;
        result = op == CMP_LT ? x < y : op == CMP_LE ? x <= y : op == CMP_GT ? x > y : x >= y;
    }
    return result ? TRUE : FALSE;
}

Value *intrinsic_lt(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, "<", CMP_LT, args);
}

Value *intrinsic_lt_eq(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, "<=", CMP_LE, args);
}

Value *intrinsic_gt(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, ">", CMP_GT, args);
}

Value *intrinsic_gt_eq(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return compare_numbers(gc, ">=", CMP_GE, args);
}

typedef enum { ROUND_TRUNC, ROUND_FLOOR, ROUND_CEIL, ROUND_AWAY } RoundMode;

// Shared by int/floor/ceiling/round: float -> int with the given rounding.
// Ints pass through. NaN, infinity and out-of-range results panic.
static Value *float_to_int(GC *gc, const char *name, RoundMode mode, Value *args) {
    expect_arity(name, args, 1);
    Value *v = list_head(args);
    if (v->type == TYPE_INT) return v;
    if (v->type != TYPE_FLOAT) {
        lyra_panic("%s expects a number, but got %s", name, utstring_body(repr(gc, v)));
    }
    double f = v->data.as_float;
    switch (mode) {
        case ROUND_TRUNC: f = trunc(f); break;
        case ROUND_FLOOR: f = floor(f); break;
        case ROUND_CEIL:  f = ceil(f); break;
        case ROUND_AWAY:  f = round(f); break;  // ties away from zero
    }
    // The bounds of [-2^63, 2^63) are exactly representable in double (INT64_MAX
    // is not: it would round up to 2^63); the negated comparison also rejects NaN.
    if (!(f >= -9223372036854775808.0 && f < 9223372036854775808.0)) {
        lyra_panic("%s cannot convert %s: out of range", name, utstring_body(repr(gc, v)));
    }
    return make_int(gc, (int64_t)f);
}

Value *intrinsic_int(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (int x): truncate toward zero
    return float_to_int(gc, "int", ROUND_TRUNC, args);
}

Value *intrinsic_truncate(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Alias of int's float -> int behavior
    return float_to_int(gc, "truncate", ROUND_TRUNC, args);
}

Value *intrinsic_floor(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return float_to_int(gc, "floor", ROUND_FLOOR, args);
}

Value *intrinsic_ceiling(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    return float_to_int(gc, "ceiling", ROUND_CEIL, args);
}

Value *intrinsic_round(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // Ties round away from zero: (round 2.5) => 3, (round -2.5) => -3
    return float_to_int(gc, "round", ROUND_AWAY, args);
}

Value *intrinsic_float(GC *gc, Closure *closure, Value *args) {
    (void)closure;
    // (float x) => float. Floats pass through; ints convert to the
    // nearest double (ties to even), which is exact up to 2^53.
    expect_arity("float", args, 1);
    Value *v = list_head(args);
    if (v->type == TYPE_FLOAT) return v;
    if (v->type != TYPE_INT) {
        lyra_panic("float expects a number, but got %s", utstring_body(repr(gc, v)));
    }
    return make_float(gc, (double)v->data.as_int);
}
