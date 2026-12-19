// utarray's out-of-memory hook (default: a silent exit(-1)). It is expanded at
// each use, so it only has to be defined before the utarray macros are used.
#include <stdio.h>
#include <stdlib.h>
#ifndef utarray_oom
#define utarray_oom() do { \
        fputs("lyra: out of memory growing the GC mark stack\n", stderr); \
        abort(); \
    } while (0)
#endif

#include "gc/gc.h"
#include <string.h>
#include "types/list.h"
#include "types/champ.h"
#include "types/boolean.h"
#include "builtins/intrinsics.h"
#include "eval/closure.h"
#include "gc/gc_stats.h"

// Source positions live in padding (types/srcpos.h, #66): Value.pos between
// `type` and `data`, and GCObject.expansion/.source after the header's
// `type`. On 64-bit targets that costs nothing, and these checks keep it so:
// a layout change that grows either struct fails to compile instead of
// silently adding bytes to every object. (A 32-bit target has no such
// padding and pays 4 bytes per Value and 4 per header.)
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(Value) == 16, "Value must stay 16 bytes on 64-bit targets (gc/README.md, Object layout)");
_Static_assert(sizeof(GCObject) == 32, "GCObject must stay 32 bytes on 64-bit targets (gc/README.md, Object layout)");
#endif

#define GC_INITIAL_THRESHOLD 1000
#define GC_INITIAL_ROOTS 64

// Stress mode (configure with -DLYRA_GC_STRESS=ON, or compile with
// -DLYRA_GC_STRESS): collect before every allocation, so a GC object that a C
// frame forgot to root is freed at the first opportunity instead of rarely.
// Freed blocks are also overwritten with a poison byte, so a use after free
// tends to fail loudly instead of reading stale but plausible data.
#ifdef LYRA_GC_STRESS
#define GC_STRESS 1
#else
#define GC_STRESS 0
#endif
#define GC_POISON_BYTE 0xDB

// Initialize the garbage collector
void gc_init(GC *gc) {
    gc->head = NULL;
    gc->num_objects = 0;
    gc->max_objects = GC_INITIAL_THRESHOLD;
#ifdef LYRA_GC_STATS
    gc->max_objects = gc_stats_threshold(0, GC_INITIAL_THRESHOLD);
#endif
    gc->gensym_counter = 0;
    gc->uninterned_counter = 0;
    gc->total_allocs = 0;
    gc->total_bytes = 0;
    gc->collections = 0;
    static const UT_icd ptr_icd = {sizeof(void *), NULL, NULL, NULL};
    utarray_new(gc->mark_stack, &ptr_icd);
    gc->roots = NULL;
    gc->root_count = 0;
    gc->root_capacity = 0;
    gc->auto_collect = true;
    gc->peak_objects = 0;
}

void gc_set_auto_collect(GC *gc, bool on) {
    gc->auto_collect = on;
}

void gc_root_grow(GC *gc) {
    size_t capacity = gc->root_capacity ? gc->root_capacity * 2 : GC_INITIAL_ROOTS;
    void ***grown = realloc(gc->roots, capacity * sizeof *grown);
    if (!grown) {
        fputs("lyra: out of memory growing the GC shadow stack\n", stderr);
        abort();
    }
    gc->roots = grown;
    gc->root_capacity = capacity;
}

// Every GC object is one malloc block: a GCObject header immediately followed
// by the object itself, so the header of object `p` is `(GCObject *)p - 1`.
static GCObject *header_of(void *p) {
    return (GCObject *)p - 1;
}

// Collect if the heap has grown past the threshold (always, in stress mode).
// Every allocation comes through here first, so this is the only place a
// collection starts during evaluation.
static void gc_maybe_collect(GC *gc) {
#ifdef LYRA_GC_STATS
    // Measurement (gc_stats.h): LYRA_GC_PROBE_EVERY replaces the threshold
    // with fixed-interval collections.
    if (gc_stats_fixed_interval()) {
        if (gc->auto_collect && (GC_STRESS || gc_stats_collect_due())) gc_collect(gc, NULL);
        return;
    }
#endif
    if (gc->auto_collect && (GC_STRESS || gc->num_objects >= gc->max_objects)) {
        gc_collect(gc, NULL);
    }
}

// Allocate `size` bytes of GC object, registered under `type`, without
// collecting. The object is zeroed, so a collection that reaches it before
// its creator has filled it in sees NULL pointers and empty bitmaps, never
// garbage. Returns the object, which starts right after its header.
static void *gc_alloc_block_nocollect(GC *gc, size_t size, GCObjectType type) {
#ifdef LYRA_GC_STATS
    bool timed = gc_stats_on_alloc(size, type);
    double t0 = timed ? gc_stats_now() : 0;
    GCObject *obj = malloc(sizeof(GCObject) + size);
    if (timed) gc_stats_note_malloc(gc_stats_now() - t0);
    if (obj) obj->epoch = gc_stats_epoch();
#else
    GCObject *obj = malloc(sizeof(GCObject) + size);
#endif
    if (!obj) {
        fputs("lyra: out of memory\n", stderr);
        abort();
    }
    obj->next = gc->head;
    obj->marked = false;
    obj->size = size;
    obj->type = type;
    obj->expansion = 0;  // no source position yet (srcpos.h)
    obj->source = 0;
    memset(obj + 1, 0, size);
    gc->head = obj;
    gc->num_objects++;
    gc->total_allocs++;
    gc->total_bytes += sizeof(GCObject) + size;
    if (gc->num_objects > gc->peak_objects) gc->peak_objects = gc->num_objects;
    return obj + 1;
}

// Allocate `size` bytes of GC object, collecting first if one is due.
// Anything the caller still needs afterwards must be rooted.
static void *gc_alloc_block(GC *gc, size_t size, GCObjectType type) {
    gc_maybe_collect(gc);
    return gc_alloc_block_nocollect(gc, size, type);
}

// Whether a Value of `type` holds a GC object pointer in its data.
static bool value_type_has_pointer(ValueType type) {
    switch (type) {
        case TYPE_CONS:
        case TYPE_STRING:
        case TYPE_SYMBOL:
        case TYPE_VARIADIC_MARKER:
        case TYPE_FUNCTION:
        case TYPE_MACRO:
        case TYPE_DICT:
        case TYPE_SET:
        case TYPE_EVAL_ENV:
            return true;
        default:
            return false;
    }
}

// Allocate a new Value through the GC
Value *gc_alloc_value(GC *gc, ValueType type, ValueData data) {
    // Every pointer member of ValueData is an object pointer at offset 0, so
    // rooting the union through one of them protects whichever it holds.
    size_t roots = gc_root_depth(gc);
    if (value_type_has_pointer(type)) gc_push_root(gc, (void **)&data.as_cons);
    Value *value = gc_alloc_block(gc, sizeof(Value), GC_VALUE);
    gc_root_restore(gc, roots);
    GC_STATS_VALUE_TYPE(type);
    value->type = type;
    value->data = data;
    return value;
}

Value *gc_alloc_cons_value(GC *gc, Value *car, Value *cdr) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, car);
    GC_ROOT(gc, cdr);
    gc_maybe_collect(gc);
    gc_root_restore(gc, roots);
    Cons *cons = gc_alloc_block_nocollect(gc, sizeof(Cons), GC_CONS);
    cons->car = car;
    cons->cdr = cdr;
    cons->expansion = NULL;
    Value *value = gc_alloc_block_nocollect(gc, sizeof(Value), GC_VALUE);
    GC_STATS_VALUE_TYPE(TYPE_CONS);
    value->type = TYPE_CONS;
    value->data.as_cons = cons;
    return value;
}

Cons *gc_alloc_cons(GC *gc) {
    Cons *cons = gc_alloc_block(gc, sizeof(Cons), GC_CONS);
    // Start as (nil . nil) so a cons whose car is still being computed when
    // a panic unwinds never holds garbage pointers.
    cons->car = NIL;
    cons->cdr = NIL;
    cons->expansion = NULL;
    return cons;
}

Closure *gc_alloc_closure(GC *gc, size_t capacity) {
    // Zeroed by the allocator: no parent, no table, no slots in use
    Closure *closure = gc_alloc_block(gc, sizeof(Closure) + capacity * sizeof(Binding), GC_CLOSURE);
    closure->capacity = capacity;
    return closure;
}

Callable *gc_alloc_callable(GC *gc) {
    return gc_alloc_block(gc, sizeof(Callable), GC_CALLABLE);
}

Variable *gc_alloc_variable(GC *gc) {
    return gc_alloc_block(gc, sizeof(Variable), GC_VARIABLE);
}

UT_string *gc_alloc_string(GC *gc) {
    // Not utstring_new: that mallocs the UT_string itself. Initialize it in
    // place instead; sweep releases its buffer with utstring_done.
    UT_string *str = gc_alloc_block(gc, sizeof(UT_string), GC_UTSTRING);
    utstring_init(str);
    return str;
}

ChampNode *gc_alloc_champ_node(GC *gc, size_t nslots) {
    return gc_alloc_block(gc, sizeof(ChampNode) + nslots * sizeof(void *), GC_CHAMP_NODE);
}

// ---- Marking ---------------------------------------------------------------
//
// Marking is an explicit worklist, not recursion, so a long list or a deeply
// nested structure can't overflow the C stack. An object is marked when it is
// pushed, so it enters the stack at most once; the stack's memory belongs to
// the GC and is reused by every collection.

// The few Values that are statics rather than GC objects (no header in front):
// nil, true, false, `missing` and a body local's uninitialized marker
// (eval/closure.h). They reference no GC objects.
static bool is_static_value(const Value *v) {
    return v == NIL || v == TRUE || v == FALSE || v == MISSING || v == UNINITIALIZED;
}

bool gc_is_static_value(const Value *v) {
    return is_static_value(v);
}

// Mark `p` (a GC object, never a static) and queue it for tracing, unless it
// is NULL or already marked.
static void push_object(GC *gc, void *p) {
    if (!p) return;
    GCObject *obj = header_of(p);
    if (obj->marked) return;
    obj->marked = true;

    utarray_push_back(gc->mark_stack, &p);
}

static void push_value(GC *gc, Value *value) {
    if (value && !is_static_value(value)) push_object(gc, value);
}

static void push_champ(GC *gc, ChampNode *node) {
    if (node && !champ_is_static(node)) push_object(gc, node);
}

// A shadow-stack slot may hold any GC object pointer, a static Value or empty
// trie (which have no header), or NULL.
static void push_root_slot(GC *gc, void **slot) {
    void *p = *slot;
    if (!p || is_static_value(p) || champ_is_static(p)) return;
    push_object(gc, p);
}

// Push every object `obj` directly references. This is the one place that
// knows each heap type's layout: a new GC object type needs a case here.
static void gc_trace(GC *gc, void *obj, GCObjectType type) {
    switch (type) {
        case GC_VALUE: {
            Value *value = obj;
            switch (value->type) {
                case TYPE_CONS:
                    push_object(gc, value->data.as_cons);
                    break;
                case TYPE_STRING:
                    push_object(gc, value->data.as_string);
                    break;
                case TYPE_SYMBOL:
                case TYPE_VARIADIC_MARKER:  // a `*name` parameter; holds its name like a symbol
                    push_object(gc, value->data.as_symbol);
                    break;
                case TYPE_FUNCTION:
                case TYPE_MACRO:
                    push_object(gc, value->data.as_function);
                    break;
                case TYPE_DICT:
                case TYPE_SET:
                    push_champ(gc, value->data.as_champ);
                    break;
                case TYPE_EVAL_ENV:  // keeps the context's whole environment alive
                    push_object(gc, value->data.as_eval_env);
                    break;
                default:
                    break;
            }
            break;
        }
        case GC_CONS: {
            // cdr first: the stack is LIFO, so the car (usually small) is
            // traced next and a long list's spine doesn't pile up on the stack.
            Cons *cons = obj;
            push_value(gc, cons->expansion);  // a memoized macro expansion (value.h)
            push_value(gc, cons->cdr);
            push_value(gc, cons->car);
            break;
        }
        case GC_CLOSURE: {
            Closure *closure = obj;
            push_object(gc, closure->parent);
            for (size_t i = 0; i < closure->count; i++) {
                push_object(gc, closure->slots[i].key);
                push_value(gc, closure->slots[i].value);
            }
            Variable *var, *tmp;
            HASH_ITER(hh, closure->defs, var, tmp) {
                push_object(gc, var);
            }
            break;
        }
        case GC_VARIABLE: {
            Variable *var = obj;
            push_object(gc, var->key);
            push_value(gc, var->value);
            break;
        }
        case GC_CALLABLE: {
            Callable *callable = obj;
            push_value(gc, callable->doc);
            push_value(gc, callable->signature);
            push_object(gc, callable->name);
            if (callable->type == DERIVED_FUNCTION || callable->type == DERIVED_MACRO) {
                Derived *derived = &callable->data.as_derived;
                push_object(gc, derived->closure);
                push_value(gc, derived->params);
                push_value(gc, derived->definition);
                push_value(gc, derived->locals);
            }
            break;
        }
        case GC_CHAMP_NODE: {
            ChampNode *node = obj;
            size_t entry_slots = champ_payload_arity(node) * node->stride;
            size_t children = champ_node_arity(node);
            for (size_t i = 0; i < entry_slots; i++) push_value(gc, node->slots[i]);
            for (size_t i = 0; i < children; i++) push_champ(gc, node->slots[entry_slots + i]);
            break;
        }
        case GC_UTSTRING:
            break;  // a leaf
    }
}

// Mark everything reachable from the shadow stack and from `root` (may be NULL)
static void gc_mark(GC *gc, Closure *root) {
    push_object(gc, root);
    for (size_t i = 0; i < gc->root_count; i++) {
        push_root_slot(gc, gc->roots[i]);
    }
    void **top;
    while ((top = (void **)utarray_back(gc->mark_stack)) != NULL) {
        void *obj = *top;
        utarray_pop_back(gc->mark_stack);
        gc_trace(gc, obj, header_of(obj)->type);
    }
    utarray_clear(gc->mark_stack);  // already empty; keeps the buffer for the next collection
}

// Release an object and its header. Only UT_string owns anything beyond its
// own block (its character buffer, released by utstring_done).
static void gc_free_object(GCObject *obj) {
    if (obj->type == GC_UTSTRING) utstring_done((UT_string *)(obj + 1));
    if (GC_STRESS) memset(obj, GC_POISON_BYTE, sizeof(GCObject) + obj->size);
    free(obj);
}

// Release the uthash table (buckets, not entries) of every closure that is
// unmarked, or of every closure if `all`. HASH_CLEAR reads the first Variable
// to find the table, and Variables are separate GC objects that can be swept
// before their closure, so this must run while every object is still alive.
static void release_closure_tables(GC *gc, bool all) {
    for (GCObject *obj = gc->head; obj; obj = obj->next) {
        if (obj->type == GC_CLOSURE && (all || !obj->marked)) {
            Closure *closure = (Closure *)(obj + 1);
            HASH_CLEAR(hh, closure->defs);
        }
    }
}

// Sweep phase: free all unmarked objects
void gc_sweep(GC *gc) {
    release_closure_tables(gc, false);
    GCObject **obj_ptr = &gc->head;
    while (*obj_ptr) {
        GCObject *obj = *obj_ptr;
        if (!obj->marked) {
            *obj_ptr = obj->next;
            gc_free_object(obj);
            gc->num_objects--;
        } else {
            // Unmark for next GC cycle
            obj->marked = false;
            obj_ptr = &obj->next;
        }
    }
}

// Run a full mark-and-sweep cycle
void gc_collect(GC *gc, Closure *root_closure) {
    gc->collections++;

#ifdef LYRA_GC_STATS
    double t0 = gc_stats_now();
#endif
    // Mark phase: mark all reachable objects from roots
    gc_mark(gc, root_closure);
#ifdef LYRA_GC_STATS
    gc_stats_after_mark(gc, gc_stats_now() - t0);
    double t1 = gc_stats_now();
#endif

    // Sweep phase: free unmarked objects
    gc_sweep(gc);
#ifdef LYRA_GC_STATS
    gc_stats_after_sweep(gc_stats_now() - t1);
#endif

    // Adjust threshold for next collection
    gc->max_objects = gc->num_objects * 2;
    if (gc->max_objects < GC_INITIAL_THRESHOLD) {
        gc->max_objects = GC_INITIAL_THRESHOLD;
    }
#ifdef LYRA_GC_STATS
    gc->max_objects = gc_stats_threshold(gc->num_objects, gc->max_objects);
#endif
}

// Clean up all GC-managed memory
void gc_free_all(GC *gc) {
    GC_STATS_REPORT(gc);
    // First pass: release every closure's hash table while all Variables are alive
    release_closure_tables(gc, true);

    // Second pass: free all objects
    GCObject *obj = gc->head;
    while (obj) {
        GCObject *next = obj->next;
        gc_free_object(obj);
        obj = next;
    }
    gc->head = NULL;
    gc->num_objects = 0;
    utarray_free(gc->mark_stack);
    gc->mark_stack = NULL;
    free(gc->roots);
    gc->roots = NULL;
    gc->root_count = 0;
    gc->root_capacity = 0;
}
