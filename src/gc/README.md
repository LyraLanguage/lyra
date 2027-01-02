# gc/: the garbage collector

`gc.c` is a non-moving mark-and-sweep collector with precise roots: marking, roots and when to collect. `heap.c` is where objects live: allocation and sweeping. `gc_stats.c` is optional measurement instrumentation. Every C file that allocates a `Value` depends on the rules below, so read this before writing C that allocates, even outside `gc/`.

## The boundary
- Everything reachable from a `Value *` is GC-managed. Never `free()` it, and never keep one alive any way other than a root or another live GC object.
- The parser is the deliberate exception: its tokens are plain `malloc`'d `UT_string`s, freed with `free_token`, because they never outlive a parse (see [../reader/README.md](../reader/README.md)).

## The rooting rule
Any allocation may collect: every allocator goes through `gc_maybe_collect`, which collects once the heap reaches the threshold (four times the live set after the last collection, `GC_GROWTH`). So:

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
- **Watch argument lists with two allocating calls.** In `f(make_int(gc, 1), make_int(gc, 2))` the first result is unrooted while the second allocates. The same goes for a message built from two `repr`s (`panic_with_reprs` in builtins/intrinsics_math.c roots the first).
- **Interior pointers** (a `Cons *`, the `end` of a list being built, a `char *` into a string) are fine while the object they point into is rooted. A moving collector (#62) would have to re-derive them.
- **Static storage isn't scanned** unless something roots it.
- **The pending tail call is a root of its own.** `gc_mark` marks the four fields of `gc->pending` (see [../eval/README.md](../eval/README.md#proper-tail-calls-are-a-guarantee)), so nobody puts them on the shadow stack.
- **Panics skip `gc_root_restore`.** `panic_push(&handler, gc)` records the shadow-stack depth and the panic restores it (see [../panic/README.md](../panic/README.md)). Pass the interpreter's GC to every `panic_push`.

## Changing the collector
- **Object layout:** a `GCObject` header followed by the object, so `header_of(p)` is `(GCObject *)p - 1`. `gc_alloc_block` is the only place an object is created, and it zeroes it, so a collection that reaches a half-built object sees `NULL`s (which `gc_trace` and the root scan skip). A `UT_string` lives in place (`utstring_init`/`utstring_done`, never `utstring_new`). Objects are aligned to 8 bytes, no more.
- **A list cell is one object (`GC_CONS`):** the `TYPE_CONS` `Value` followed by its `Cons`, with `data.as_cons` pointing into the same block. The `Cons` has no header, so never root or mark a `Cons *`, and never put another cell's `Cons` in a new `Value`: the collector wouldn't keep the first cell alive. `gc_alloc_cons_value` is the only way to make a cell.
- **A value of a user-defined type is one object (`GC_RECORD`)** in the same way: the `TYPE_RECORD` `Value`, then its `Record` with the fields inline. `gc_alloc_record_value` makes it with `NULL` fields, for the caller to fill before anything else allocates or with the value rooted. Its `RecordType` and `Variant` are objects of their own.
- **The header is 8 bytes:** `type` and `marked` (a byte each), then a Value's `source` name id (16 bits) and `expansion` id (32 bits, #66). `Value` is 16 bytes on 64-bit targets, with its 32-bit `pos` in the padding between `type` and `data`. Both sizes are `_Static_assert`ed, so a change that would grow every object fails to compile. Keep it so: growing either is a decision, not a side effect. Seven bits of `marked` and most of `type` are free. The allocator zeroes the position fields, `srcpos_set` (types/srcpos.h) is the only writer, and `marked` is the only field of a live object the collector changes. None hold GC pointers, so writing them needs no write barrier. (A `LYRA_GC_STATS` build adds 8 bytes.)
- **Statics have no header:** `nil`, `true`, `false`, `missing` and the two empty CHAMP tries. The tracer and root scan filter them (`is_static_value`, `champ_is_static`). A new static value must be added there.
- **A new GC object type needs a case in `gc_trace`**, the one function that lists an object's direct children, and a destructor case in `finalize` (heap.c) if it owns non-GC memory.
- **Marking is an explicit worklist, not recursion,** so a million-element list or a deep nest can't overflow the C stack. Keep it that way: don't add recursive marking.
- **Sweep** releases dead closures' uthash tables (`release_closure_tables`) before freeing anything, because `HASH_CLEAR` reads a `Variable` that may itself be swept. The GC keeps a list of the closures that have a table (`gc->tables`), so whatever adds the first entry to a closure's `defs` calls `gc_note_table` first. A closure can be in the list any number of times: it is added again each time `del_var` has emptied its table and it fills again, and a collection keeps every copy while the table has an entry. That is harmless, since clearing an already cleared table does nothing.
- **A symbol from a macro's template refers to modules by number** (eval/names.h), so tracing one marks those modules' top-level frames, and sweeping such a frame (`finalize` in heap.c) clears its entry in the module table.
- **Mutation sites** (future write barriers, #62): closure bindings in `set_var`/`set_local`/`declare_local`/`del_var` (eval/closure.c), and the `cdr` of the last cell of a list still being built (`eval_args`, `list_copy_internal`, `list_concat`, the macro expander's `rebuild_append` and `rebuild_done` in eval/rebuild.c and rebuild.h, `srcpos_stamp_expansion` in types/srcpos.c, the reader's `parse_list`), `doc_set` (doc/doc.c), which rewrites a callable's `doc`, `doc_attach_builtins` (doc/doc.c), which writes its `doc` and `signature`, and `define_intrinsic_value` (builtins/prelude.c) and `perform_define_macro` (builtins/intrinsics_forms.c), which name a macro. Everything else is filled in right after allocation and never changed. Funnel new mutation through these places.
- **Abort with `gc_abort`** (heap.h), never `abort()` or `assert`: on Windows, those make a Debug build wait on a message box, so a test run would hang instead of failing.

## The heap
heap.h's `GCHeap` holds every object. Only gc.c and gc_stats.c use it.
- **Small objects** (up to 1 KiB with their header) are cells in 32 KiB blocks. All cells of a block have one size, a multiple of 8 bytes, and each size has its own list of blocks. Larger objects are `malloc`'d one by one.
- **Allocating** pops the first cell of the size's free list, which holds one block's free cells. When it runs out, the next block with free cells supplies them, and after the last one a new block. Blocks are used oldest first and cells lowest address first, so that newer blocks tend to empty.
- **Sweeping** visits every cell of every block, in place: there is no list of objects. It rebuilds each block's free list and takes out the blocks with no live object, which can then serve any size.
- **Memory goes back:** after each collection, `gc_heap_trim` returns empty blocks to the C allocator, keeping as many as the heap would need to reach the next threshold with objects of today's average size. So a peak is given back once its objects are dead, and steady work doesn't return blocks only to ask for them again. A block with one live object stays, since nothing moves, but its other cells are reused.
- **A free cell** has type `GC_FREE` and a link to the next one in its first word. `gc_trace` aborts with `lyra: GC bug: freed object ... is still in use` if it reaches one, in every build.
- **Use after free stays visible.** Don't weaken these; `tests/test_gc_heap.c` and `tests/gc/` check them:
  - Debug and stress builds fill freed cells with `0xDB`, and abort when a cell is reused if something wrote to it since.
  - ASan builds poison free cells and 16 bytes after each small object, so touching either is a `use-after-poison` report.
  - A freed cell isn't reused for `GC_QUARANTINE` collections (256 under stress, 2 under ASan), because a stale pointer to a reused cell would find a valid object.
- **`-DLYRA_GC_MALLOC=ON`** gives every object its own `malloc`. Use it with valgrind, which can't see into blocks, or with ASan to learn where a stale object was allocated and freed.

## Checking your work
- **Stress mode** (`-DLYRA_GC_STRESS=ON`, in its own build directory such as `build-stress/`): every allocation runs a full collection and freed objects are filled with `0xDB`, so a missing root crashes at once. `.claude/bin/check.py` and CI run the whole suite under it. Tests shrink big loops under `#ifdef LYRA_GC_STRESS`.
- `gc_set_auto_collect(gc, false)` turns collection off for unit tests that drive data structures from C with many unrooted pointers. The interpreter never uses it.
- `gc.collections` and `gc.peak_objects` are there for tests. `gc_free_all` frees everything at exit.
- **Measurement** (`-DLYRA_GC_STATS=ON`, off by default): `gc_stats.c` counts allocations by type, times mark and sweep, records survival by age and prints a `LYRA_GC_STATS {json}` line at exit. `LYRA_GC_PROBE_EVERY`, `LYRA_GC_GROWTH`, `LYRA_GC_MIN_OBJECTS` and `LYRA_GC_SURVIVAL` tune it. The hooks in gc.c are `#ifdef`'d out of a normal build. Workloads and the driver are in [bench/gc/](../../bench/gc/README.md).
