# gc/: the garbage collector

`gc.c` is a non-moving mark-and-sweep collector with precise roots. `gc_stats.c` is optional measurement instrumentation. Every C file that allocates a `Value` depends on the rules below, so read this before writing C that allocates, even outside `gc/`.

## The boundary
- Everything reachable from a `Value *` is GC-managed. Never `free()` it, and never keep one alive any way other than a root or another live GC object.
- The parser is the deliberate exception: its tokens are plain `malloc`'d `UT_string`s, freed with `free_token`, because they never outlive a parse (see [../reader/README.md](../reader/README.md)).

## The rooting rule
Any allocation may collect: every allocator goes through `gc_maybe_collect`, which collects once the heap reaches the threshold (twice the live set after the last collection). So:

**A GC object that a C frame still uses after a call that may allocate must be reachable from a root at that call.** "May allocate" covers any allocator, `eval_s_expr`/`call`, `repr`, `parse`, `set_var`, and anything that calls one of them.

Roots are registered on the shadow stack, which holds the *addresses* of C variables, so a rooted variable may be reassigned while rooted:
```c
size_t roots = gc_root_depth(gc);
GC_ROOT(gc, list);
GC_ROOT(gc, item);
/* ... allocate, evaluate ... */
gc_root_restore(gc, roots);   // on every way out
return list;
```
- **Callee protects.** A function roots the parameters and locals it reads after an allocating call. It doesn't rely on its caller.
- **Intrinsics are the exception.** `run` (eval/eval.c) is their only caller and has already rooted `closure`, `args` and everything reachable from them. An intrinsic roots only what it creates: lists it is building, results it holds across another evaluation, tries it is building up.
- **Single-object constructors protect their input.** `gc_alloc_value` roots the pointer it wraps, and `gc_alloc_cons_value(gc, car, cdr)` (behind `list_append`) roots both. So `make_string(gc, gc_alloc_string(gc))` and `list_append(gc, x, list_append(gc, y, NIL))` are safe.
- **Watch argument lists with two allocating calls.** In `f(make_int(gc, 1), make_int(gc, 2))` the first result is unrooted while the second allocates. The same goes for a message built from two `repr`s (`panic_with_reprs` in builtins/intrinsics.c roots the first).
- **Interior pointers** (a `Cons *`, the `end` of a list being built, a `char *` into a string) are fine while the object they point into is rooted. A moving collector (#62) would have to re-derive them.
- **Static storage isn't scanned** unless something roots it. The evaluator's `pending` tail-call slot is the one case, and `run` roots it.
- **Panics skip `gc_root_restore`.** `panic_push(&handler, gc)` records the shadow-stack depth and the panic restores it (see [../panic/README.md](../panic/README.md)). Pass the interpreter's GC to every `panic_push`.

## Changing the collector
- **Object layout:** one `malloc` block per object, a `GCObject` header followed by the object, so `header_of(p)` is `(GCObject *)p - 1`. `gc_alloc_block_nocollect` is the only place a block is created, and it zeroes it, so a collection that reaches a half-built object sees `NULL`s (which `gc_trace` and the root scan skip). A `UT_string` lives in place (`utstring_init`/`utstring_done`, never `utstring_new`).
- **A list cell is one object (`GC_CONS`):** the `TYPE_CONS` `Value` followed by its `Cons`, with `data.as_cons` pointing into the same block. The `Cons` has no header, so never root or mark a `Cons *`, and never put another cell's `Cons` in a new `Value`: the collector wouldn't keep the first cell alive. `gc_alloc_cons_value` is the only way to make a cell.
- **The header carries source positions in its padding (#66):** on 64-bit targets `GCObject` is `next`, `size`, `type`, then a Value's `expansion` id (32 bits) and `source` name id (16 bits), then `marked`, in exactly 32 bytes; `Value` keeps its 32-bit `pos` between `type` and `data`, in 16 bytes. gc.c `_Static_assert`s both sizes on 64-bit builds, so a change that would grow every object fails to compile. Keep it so: a new header field (a moving or generational collector's forwarding pointer, age or card bits, #62) must fit the remaining 5 bytes of padding, replace one of these, or move positions out, which is a decision, not a side effect. A 32-bit target has no such padding and pays 4 bytes per Value and per header. The allocator zeroes both fields, `srcpos_set` (types/srcpos.h) is the only writer, and `marked` is the only field the collector itself changes. These fields hold no GC pointers, so writing them needs no write barrier.
- **Statics have no header:** `nil`, `true`, `false`, `missing` and the two empty CHAMP tries. The tracer and root scan filter them (`is_static_value`, `champ_is_static`). A new static value must be added there.
- **A new GC object type needs a case in `gc_trace`**, the one function that lists an object's direct children, and a destructor case in `gc_free_object` if it owns non-GC memory.
- **Marking is an explicit worklist, not recursion,** so a million-element list or a deep nest can't overflow the C stack. Keep it that way: don't add recursive marking.
- **Sweep** releases dead closures' uthash tables (`release_closure_tables`) before freeing anything, because `HASH_CLEAR` reads a `Variable` that may itself be swept.
- **Mutation sites** (future write barriers, #62): closure bindings in `set_var`/`set_local`/`del_var` (eval/closure.c), and the `cdr` of the last cell of a list still being built (`eval_args`, `list_copy_internal`, `list_concat`, the macro expander's `rebuild_append` and `rebuild_done` in eval/body.c, `srcpos_stamp_expansion` in types/srcpos.c, the reader's `parse_list`), and `doc_set` (doc/doc.c), which rewrites a callable's `doc`. Everything else is filled in right after allocation and never changed. Funnel new mutation through these places.

## Checking your work
- **Stress mode** (`-DLYRA_GC_STRESS=ON`, in its own build directory such as `build-stress/`): every allocation runs a full collection and freed blocks are filled with `0xDB`, so a missing root crashes at once. `.claude/bin/check.py` and CI run the whole suite under it. Tests shrink big loops under `#ifdef LYRA_GC_STRESS`.
- `gc_set_auto_collect(gc, false)` turns collection off for unit tests that drive data structures from C with many unrooted pointers. The interpreter never uses it.
- `gc.collections` and `gc.peak_objects` are there for tests. `gc_free_all` frees everything at exit.
- **Measurement** (`-DLYRA_GC_STATS=ON`, off by default): `gc_stats.c` counts allocations by type, times mark and sweep, records survival by age and prints a `LYRA_GC_STATS {json}` line at exit. `LYRA_GC_PROBE_EVERY`, `LYRA_GC_GROWTH`, `LYRA_GC_MIN_OBJECTS` and `LYRA_GC_SURVIVAL` tune it. The hooks in gc.c are `#ifdef`'d out of a normal build. Workloads and the driver are in [bench/gc/](../../bench/gc/README.md).
