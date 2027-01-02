#include "gc/gc.h"
#include <stdio.h>
#include <stdlib.h>
#include "gc/heap.h"
#include <string.h>
#include "types/list.h"
#include "types/champ.h"
#include "types/record.h"
#include "types/boolean.h"
#include "builtins/intrinsics.h"
#include "eval/closure.h"
#include "eval/names.h"
#include "gc/gc_stats.h"

// A Value's source position (types/srcpos.h, #66) lives in padding on 64-bit
// targets: Value.pos sits between `type` and `data`. This check keeps it so: a
// layout change that grows Value fails to compile instead of silently adding
// bytes to every one. (A 32-bit target has no such padding and pays 4 bytes.)
#if UINTPTR_MAX == UINT64_MAX
_Static_assert(sizeof(Value) == 16, "Value must stay 16 bytes on 64-bit targets (gc/README.md)");
#endif

// utarray's only use here is the mark stack, so say so when it can't grow
// (the hook is expanded at each use; panic/oom.h has the generic one).
#undef utarray_oom
#define utarray_oom() gc_abort("lyra: out of memory growing the GC mark stack")

#define GC_INITIAL_THRESHOLD 1000
// Collect again when the heap reaches this many times the live objects: more
// means fewer collections and a higher peak (measured in #411).
#define GC_GROWTH 4
#define GC_INITIAL_ROOTS 64
#define GC_INITIAL_TABLES 64

// Initialize the garbage collector
void gc_init(GC *gc) {
    gc->heap = gc_heap_new();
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
    gc->tables = NULL;
    gc->table_count = 0;
    gc->table_capacity = 0;
    gc->roots = NULL;
    gc->root_count = 0;
    gc->root_capacity = 0;
    gc->pending = (PendingCall){0};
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
        gc_abort("lyra: out of memory growing the GC shadow stack");
    }
    gc->roots = grown;
    gc->root_capacity = capacity;
}

// A GCObject header is immediately followed by the object itself, so the
// header of object `p` is `(GCObject *)p - 1`.
static GCObject *header_of(void *p) {
    return (GCObject *)p - 1;
}

// A list cell is one GC object (GC_CONS): the TYPE_CONS Value and, after it,
// the Cons its data points at. The Cons has no header of its own.
typedef struct {
    Value value;  // first, so the cell's header is the Value's header
    Cons cons;
} ConsCell;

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

// Allocate `size` bytes of GC object of `type`, collecting first if one is
// due: anything the caller still needs afterwards must be rooted. The object
// is zeroed, so a collection that reaches it before its creator has filled it
// in sees NULL pointers and empty bitmaps, never garbage. Returns the object,
// which starts right after its header. Inline, since `size` is a constant in
// most callers.
static inline void *gc_alloc_block(GC *gc, size_t size, GCObjectType type) {
    gc_maybe_collect(gc);
#ifdef LYRA_GC_STATS
    bool timed = gc_stats_on_alloc(size, type);
    double t0 = timed ? gc_stats_now() : 0;
    GCObject *obj = gc_heap_alloc(gc->heap, size);
    if (timed) gc_stats_note_malloc(gc_stats_now() - t0);
    obj->epoch = gc_stats_epoch();
    obj->size = (uint32_t)size;
#else
    GCObject *obj = gc_heap_alloc(gc->heap, size);
#endif
    obj->type = (uint8_t)type;
    obj->marked = false;
    obj->source = 0;  // no source position yet (srcpos.h)
    obj->expansion = 0;
    memset(obj + 1, 0, size);
    gc->num_objects++;
    gc->total_allocs++;
    gc->total_bytes += sizeof(GCObject) + size;
    if (gc->num_objects > gc->peak_objects) gc->peak_objects = gc->num_objects;
    return obj + 1;
}

// Whether a Value of `type` holds a GC object pointer in its data.
static bool value_type_has_pointer(ValueType type) {
    switch (type) {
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
    if (type == TYPE_CONS) gc_abort("lyra: GC bug: a list cell owns its Cons, so use gc_alloc_cons_value");
    if (type == TYPE_RECORD) gc_abort("lyra: GC bug: a record owns its fields, so use gc_alloc_record_value");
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
    ConsCell *cell = gc_alloc_block(gc, sizeof(ConsCell), GC_CONS);
    gc_root_restore(gc, roots);
    GC_STATS_VALUE_TYPE(TYPE_CONS);
    cell->cons.car = car;
    cell->cons.cdr = cdr;
    cell->value.type = TYPE_CONS;
    cell->value.data.as_cons = &cell->cons;
    return &cell->value;
}

Closure *gc_alloc_closure(GC *gc, size_t capacity) {
    // Zeroed by the allocator: no parent, no table, no slots in use
    Closure *closure = gc_alloc_block(gc, sizeof(Closure) + capacity * sizeof(Binding), GC_CLOSURE);
    closure->capacity = (uint32_t)capacity;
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

Value *gc_alloc_record_value(GC *gc, Variant *variant) {
    size_t roots = gc_root_depth(gc);
    GC_ROOT(gc, variant);
    size_t size = sizeof(Value) + sizeof(Record) + variant->field_count * sizeof(Value *);
    Value *value = gc_alloc_block(gc, size, GC_RECORD);
    gc_root_restore(gc, roots);
    GC_STATS_VALUE_TYPE(TYPE_RECORD);
    value->type = TYPE_RECORD;
    value->data.as_record = (Record *)(value + 1);
    value->data.as_record->variant = variant;
    return value;
}

RecordType *gc_alloc_record_type(GC *gc) {
    return gc_alloc_block(gc, sizeof(RecordType), GC_RECORD_TYPE);
}

Variant *gc_alloc_variant(GC *gc) {
    return gc_alloc_block(gc, sizeof(Variant), GC_VARIANT);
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

// Push the modules that the tags of a name from a macro's template refer to by
// number (eval/names.h).
static void push_name_homes(GC *gc, const UT_string *key) {
    UT_string view = *key;
    for (; name_tag(&view) != NAME_PLAIN; view = name_untag(&view)) push_object(gc, name_home(&view));
}

// Push every object `obj` directly references. This is the one place that
// knows each heap type's layout: a new GC object type needs a case here.
static void gc_trace(GC *gc, void *obj, GCObjectType type) {
    switch (type) {
        case GC_VALUE: {
            Value *value = obj;
            switch (value->type) {
                case TYPE_STRING:
                    push_object(gc, value->data.as_string);
                    break;
                case TYPE_SYMBOL:
                case TYPE_VARIADIC_MARKER:  // a `*name` parameter; holds its name like a symbol
                    push_object(gc, value->data.as_symbol);
                    if (name_tag(value->data.as_symbol) != NAME_PLAIN) push_name_homes(gc, value->data.as_symbol);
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
            ConsCell *cell = obj;
            push_value(gc, cell->cons.cdr);
            push_value(gc, cell->cons.car);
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
            } else if (callable->type == CONSTRUCTOR) {
                push_object(gc, callable->data.as_constructor);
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
        case GC_RECORD: {
            // Last field first, like a cell's cdr: a recursive type usually
            // nests there (types/README.md)
            Record *record = ((Value *)obj)->data.as_record;
            for (size_t i = record->variant->field_count; i > 0; i--) push_value(gc, record->fields[i - 1]);
            push_object(gc, record->variant);
            break;
        }
        case GC_RECORD_TYPE: {
            RecordType *record_type = obj;
            push_object(gc, record_type->name);
            push_value(gc, record_type->module);
            push_value(gc, record_type->form);
            push_value(gc, record_type->constructors);
            break;
        }
        case GC_VARIANT: {
            Variant *variant = obj;
            push_object(gc, variant->type);
            push_value(gc, variant->name);
            push_value(gc, variant->field_names);
            break;
        }
        case GC_UTSTRING:
            break;  // a leaf
        case GC_FREE:
            // Something reachable points to an object that was already freed:
            // it was unreachable at an earlier collection, so a root or a
            // case above is missing.
            gc_abort("lyra: GC bug: freed object %p is still in use", obj);
    }
}

// Mark everything reachable from the shadow stack, from the pending tail call
// and from `root` (may be NULL)
static void gc_mark(GC *gc, Closure *root) {
    push_object(gc, root);
    for (size_t i = 0; i < gc->root_count; i++) {
        push_root_slot(gc, gc->roots[i]);
    }
    push_object(gc, gc->pending.closure);
    push_value(gc, gc->pending.expr);
    push_object(gc, gc->pending.callable);
    push_value(gc, gc->pending.args);
    void **top;
    while ((top = (void **)utarray_back(gc->mark_stack)) != NULL) {
        void *obj = *top;
        utarray_pop_back(gc->mark_stack);
        gc_trace(gc, obj, header_of(obj)->type);
    }
    utarray_clear(gc->mark_stack);  // already empty; keeps the buffer for the next collection
}

void gc_note_table(GC *gc, Closure *closure) {
    if (gc->table_count == gc->table_capacity) {
        size_t capacity = gc->table_capacity ? gc->table_capacity * 2 : GC_INITIAL_TABLES;
        Closure **grown = realloc(gc->tables, capacity * sizeof *grown);
        if (!grown) {
            gc_abort("lyra: out of memory growing the GC's list of tables");
        }
        gc->tables = grown;
        gc->table_capacity = capacity;
    }
    gc->tables[gc->table_count++] = closure;
}

// Release the uthash table (buckets, not entries) of every closure that is
// unmarked, or of every closure if `all`. HASH_CLEAR reads the first Variable
// to find the table, and Variables are separate GC objects that can be swept
// before their closure, so this must run while every object is still alive.
static void release_closure_tables(GC *gc, bool all) {
    size_t kept = 0;
    for (size_t i = 0; i < gc->table_count; i++) {
        Closure *closure = gc->tables[i];
        if (all || !header_of(closure)->marked) {
            HASH_CLEAR(hh, closure->defs);
        } else if (closure->defs != NULL) {  // NULL: del_var emptied it
            gc->tables[kept++] = closure;
        }
    }
    gc->table_count = kept;
}

// Sweep phase: free all unmarked objects
void gc_sweep(GC *gc) {
    release_closure_tables(gc, false);
    gc->num_objects -= gc_heap_sweep(gc->heap);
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
    gc->max_objects = gc->num_objects * GC_GROWTH;
    if (gc->max_objects < GC_INITIAL_THRESHOLD) {
        gc->max_objects = GC_INITIAL_THRESHOLD;
    }
#ifdef LYRA_GC_STATS
    gc->max_objects = gc_stats_threshold(gc->num_objects, gc->max_objects);
#endif
    gc_heap_trim(gc->heap, gc->max_objects);
}

// Clean up all GC-managed memory
void gc_free_all(GC *gc) {
    GC_STATS_REPORT(gc);
    // The tables first, while all Variables are alive
    release_closure_tables(gc, true);
    gc_heap_free(gc->heap);
    gc->heap = NULL;
    gc->num_objects = 0;
    free(gc->tables);
    gc->tables = NULL;
    gc->table_capacity = 0;
    utarray_free(gc->mark_stack);
    gc->mark_stack = NULL;
    free(gc->roots);
    gc->roots = NULL;
    gc->root_count = 0;
    gc->root_capacity = 0;
}
