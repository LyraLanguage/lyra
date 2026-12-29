#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "types/value.h"

// Where GC objects live (gc/README.md, "The heap"). Small objects are cells in
// blocks of equal cells, one set of blocks per cell size; larger ones are
// malloc'd one by one. This file knows cells and blocks; marking, roots and
// when to collect are gc.c's.

// ---- Build variants ----------------------------------------------------------

#if defined(__SANITIZE_ADDRESS__)
#define GC_HEAP_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GC_HEAP_ASAN 1
#endif
#endif
#ifndef GC_HEAP_ASAN
#define GC_HEAP_ASAN 0
#endif

// Stress mode (configure with -DLYRA_GC_STRESS=ON): collect before every
// allocation, so a GC object that a C frame forgot to root is freed at the
// first opportunity instead of rarely.
#ifdef LYRA_GC_STRESS
#define GC_STRESS 1
#else
#define GC_STRESS 0
#endif

// Overwrite freed objects, so a use after free tends to fail loudly instead of
// reading stale but plausible data, and check on reuse that nothing wrote to them.
#if GC_STRESS || !defined(NDEBUG)
#define GC_POISON 1
#else
#define GC_POISON 0
#endif
#define GC_POISON_BYTE 0xDB

// How many collections a freed cell sits out before it can be reused. A stale
// pointer to a reused cell reads a valid object, which neither ASan nor the
// poison byte can tell from the right one. Stress mode collects on every
// allocation, so there this counts allocations.
#if GC_STRESS
#define GC_QUARANTINE 256
#elif GC_HEAP_ASAN
#define GC_QUARANTINE 2
#else
#define GC_QUARANTINE 0
#endif

#if GC_HEAP_ASAN
#include <sanitizer/asan_interface.h>
#define GC_ASAN_POISON(p, size) ASAN_POISON_MEMORY_REGION((p), (size))
#define GC_ASAN_UNPOISON(p, size) ASAN_UNPOISON_MEMORY_REGION((p), (size))
#define GC_REDZONE 16  // unused, poisoned bytes after each small object
#else
#define GC_ASAN_POISON(p, size) ((void)0)
#define GC_ASAN_UNPOISON(p, size) ((void)0)
#define GC_REDZONE 0
#endif

// ---- Layout ------------------------------------------------------------------

#define GC_GRANULE 8  // cell sizes, and so object addresses, are multiples of this
#define GC_BLOCK_BYTES (32 * 1024)
#ifdef LYRA_GC_MALLOC
#define GC_SMALL_MAX 0  // every object is "large": one malloc each
#else
#define GC_SMALL_MAX 1024  // biggest cell, header included
#endif

typedef struct GCFreeCell {
    GCObject header;  // type GC_FREE
    uintptr_t link;   // the next free cell, through gc_cell_link
} GCFreeCell;

typedef struct GCBlock {
    struct GCBlock *next;
    GCFreeCell *free;  // its free cells, lowest address first
#if GC_POISON
    size_t cell_bytes;
#endif
} GCBlock;

typedef struct GCSizeClass {
    GCFreeCell *free;  // cells to hand out, taken from one block at a time
    GCBlock *cursor;   // the next block to take free cells from
    GCBlock *blocks;   // oldest first
    GCBlock *last;
} GCSizeClass;

typedef struct GCLarge {
    struct GCLarge *next;
    size_t size;  // of the object, without its header
    GCObject header;
} GCLarge;

struct GCHeap {
    GCSizeClass classes[GC_SMALL_MAX / GC_GRANULE + 1];  // by cell size in granules
    GCLarge *large;
    GCBlock *empty;      // blocks with no objects, for any size class
    size_t block_count;  // all blocks, the empty ones included
    // As of the last sweep, small objects only
    size_t live_cells;
    size_t live_cell_bytes;
    uint32_t sweeps;
};

// ---- Functions ---------------------------------------------------------------

// Print a message and a newline on stderr and abort. Every deliberate abort in
// gc/ goes through here: a plain abort() in a Windows Debug build waits on a
// message box, in any program that hasn't turned it off.
_Noreturn void gc_abort(const char *format, ...);

GCHeap *gc_heap_new(void);

// Free every unmarked object and unmark the others. Returns how many were freed.
size_t gc_heap_sweep(GCHeap *heap);

// Give empty blocks back to the C allocator, except those the heap would need
// to grow to `objects` objects of the present average size.
void gc_heap_trim(GCHeap *heap, size_t objects);

// Free every object and the heap itself.
void gc_heap_free(GCHeap *heap);

#ifdef LYRA_GC_STATS
void gc_heap_each(GCHeap *heap, void (*visit)(GCObject *obj, void *arg), void *arg);
#endif

// gc_heap_alloc's slow paths
GCFreeCell *gc_heap_refill(GCHeap *heap, size_t size_class);
GCObject *gc_heap_alloc_large(GCHeap *heap, size_t size);
void gc_heap_check_poison(const GCFreeCell *cell, size_t bytes);

// Links are stored scrambled in poisoned builds, so that a stale pointer
// doesn't find a usable pointer in a freed object's first word.
static inline uintptr_t gc_cell_link(uintptr_t link) {
#if GC_POISON
    return link ^ (UINTPTR_MAX / 0xFF * GC_POISON_BYTE);
#else
    return link;
#endif
}

// Memory for an object of `size` bytes (at least a pointer's) and its header.
// The contents are garbage: the caller fills in the header and the object.
// Never collects; aborts if memory runs out.
static inline GCObject *gc_heap_alloc(GCHeap *heap, size_t size) {
    size_t bytes = sizeof(GCObject) + size + GC_REDZONE;
    if (bytes > GC_SMALL_MAX) return gc_heap_alloc_large(heap, size);
    size_t size_class = (bytes + GC_GRANULE - 1) / GC_GRANULE;
    GCFreeCell *cell = heap->classes[size_class].free;
    if (cell == NULL) cell = gc_heap_refill(heap, size_class);
    GC_ASAN_UNPOISON(cell, sizeof(GCObject) + size);
    heap->classes[size_class].free = (GCFreeCell *)gc_cell_link(cell->link);
#if GC_POISON
    gc_heap_check_poison(cell, sizeof(GCObject) + size);
#endif
    return &cell->header;
}
