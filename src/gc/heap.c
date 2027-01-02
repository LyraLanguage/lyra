#include "gc/heap.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utstring.h>
#include "eval/names.h"
#include "platform/platform_console.h"

#ifndef LYRA_GC_STATS
_Static_assert(sizeof(GCObject) == 8, "GCObject must stay 8 bytes (gc/README.md)");
#endif
_Static_assert(sizeof(GCObject) % GC_GRANULE == 0, "objects must stay aligned");
_Static_assert(sizeof(GCBlock) % GC_GRANULE == 0, "cells must stay aligned");
_Static_assert(sizeof(GCLarge) % GC_GRANULE == 0, "large objects must stay aligned");

void gc_abort(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    platform_no_abort_dialog();
    abort();
}

static void out_of_memory(void) {
    gc_abort("lyra: out of memory");
}

GCHeap *gc_heap_new(void) {
    GCHeap *heap = calloc(1, sizeof *heap);
    if (heap == NULL) out_of_memory();
    return heap;
}

// Release what an object owns beyond its own memory: a UT_string its character
// buffer, a module's top-level frame its entry in the module table
// (eval/names.h). Closures' tables are gone by now (release_closure_tables in
// gc.c).
static void finalize(GCObject *obj) {
    if (obj->type == GC_UTSTRING) {
        utstring_done((UT_string *)(obj + 1));
    } else if (obj->type == GC_CLOSURE) {
        uint32_t module = ((Closure *)(obj + 1))->module;
        if (module != 0) name_module_freed(module);
    }
}

// ---- Cells -------------------------------------------------------------------

static size_t cells_per_block(size_t cell_bytes) {
    return (GC_BLOCK_BYTES - sizeof(GCBlock)) / cell_bytes;
}

static GCFreeCell *block_cell(GCBlock *block, size_t cell_bytes, size_t i) {
    return (GCFreeCell *)((char *)(block + 1) + i * cell_bytes);
}

static bool cell_is_free(const GCFreeCell *cell) {
#if GC_HEAP_ASAN
    return __asan_address_is_poisoned(cell);  // reading its type would be a report
#else
    return cell->header.type == GC_FREE;
#endif
}

// Turn a cell into a free one. Its header's `expansion` holds the sweep that
// freed it, which quarantine_over reads.
static void make_free(GCFreeCell *cell, size_t cell_bytes, uint32_t sweep) {
    GC_ASAN_UNPOISON(cell, cell_bytes);
#if GC_POISON
    memset(cell, GC_POISON_BYTE, cell_bytes);
#endif
    (void)cell_bytes;
    cell->header.type = GC_FREE;
    cell->header.marked = false;  // so that marking it reaches gc_trace, which reports it
    cell->header.expansion = sweep;
    GC_ASAN_POISON(cell, cell_bytes);
}

static bool quarantine_over(const GCHeap *heap, GCFreeCell *cell) {
#if GC_QUARANTINE
    GC_ASAN_UNPOISON(&cell->header, sizeof cell->header);
    uint32_t freed = cell->header.expansion;
    GC_ASAN_POISON(&cell->header, sizeof cell->header);
    return heap->sweeps - freed >= GC_QUARANTINE;
#else
    (void)heap;
    (void)cell;
    return true;
#endif
}

// Put a free cell in front of the list `next`
static GCFreeCell *link_free(GCFreeCell *cell, GCFreeCell *next) {
    GC_ASAN_UNPOISON(&cell->link, sizeof cell->link);
    cell->link = gc_cell_link((uintptr_t)next);
    GC_ASAN_POISON(&cell->link, sizeof cell->link);
    return cell;
}

#if GC_POISON
void gc_heap_check_poison(const GCFreeCell *cell, size_t bytes) {
    const unsigned char *p = (const unsigned char *)cell;
    for (size_t i = sizeof *cell; i < bytes; i++) {
        if (p[i] != GC_POISON_BYTE) {
            gc_abort("lyra: GC bug: freed object %p was written to at byte %zu",
                     (const void *)(&cell->header + 1), i - sizeof(GCObject));
        }
    }
}

// Before an emptied block is cut into cells of another size
static void check_empty_block(GCBlock *block) {
    for (size_t i = 0; i < cells_per_block(block->cell_bytes); i++) {
        GCFreeCell *cell = block_cell(block, block->cell_bytes, i);
        GC_ASAN_UNPOISON(cell, block->cell_bytes);
        gc_heap_check_poison(cell, block->cell_bytes);
    }
}
#endif

// ---- Allocation --------------------------------------------------------------

static GCBlock *new_block(GCHeap *heap, size_t size_class) {
    GCBlock *block = heap->empty;
    if (block != NULL) {
        heap->empty = block->next;
#if GC_POISON
        check_empty_block(block);
#endif
    } else {
        block = malloc(GC_BLOCK_BYTES);
        if (block == NULL) out_of_memory();
        heap->block_count++;
    }
    size_t cell_bytes = size_class * GC_GRANULE;
    GCFreeCell *free_cells = NULL;
    for (size_t i = cells_per_block(cell_bytes); i-- > 0;) {
        GCFreeCell *cell = block_cell(block, cell_bytes, i);
        make_free(cell, cell_bytes, heap->sweeps - GC_QUARANTINE);  // usable at once
        free_cells = link_free(cell, free_cells);
    }
    block->free = free_cells;
    block->next = NULL;
#if GC_POISON
    block->cell_bytes = cell_bytes;
#endif

    GCSizeClass *class = &heap->classes[size_class];
    if (class->last != NULL) {
        class->last->next = block;
    } else {
        class->blocks = block;
    }
    class->last = block;
    return block;
}

GCFreeCell *gc_heap_refill(GCHeap *heap, size_t size_class) {
    GCSizeClass *class = &heap->classes[size_class];
    GCBlock *block = class->cursor;
    while (block != NULL && block->free == NULL) block = block->next;
    if (block == NULL) block = new_block(heap, size_class);
    class->cursor = block->next;
    class->free = block->free;
    block->free = NULL;
    return class->free;
}

GCObject *gc_heap_alloc_large(GCHeap *heap, size_t size) {
    GCLarge *large = size <= SIZE_MAX - sizeof(GCLarge) ? malloc(sizeof(GCLarge) + size) : NULL;
    if (large == NULL) out_of_memory();
    large->next = heap->large;
    large->size = size;
    heap->large = large;
    return &large->header;
}

// ---- Sweeping ----------------------------------------------------------------

// Sweep one block and rebuild its list of free cells, lowest address first.
// Returns how many cells are in use, counting quarantined ones, so that a
// block holding one isn't given to another size class.
static size_t sweep_block(GCHeap *heap, GCBlock *block, size_t cell_bytes, size_t *freed) {
    size_t cells = cells_per_block(cell_bytes);
    size_t live = 0, quarantined = 0;
    GCFreeCell *free_cells = NULL;
    for (size_t i = cells; i-- > 0;) {
        GCFreeCell *cell = block_cell(block, cell_bytes, i);
        if (!cell_is_free(cell)) {
            if (cell->header.marked) {
                cell->header.marked = false;
                live++;
                continue;
            }
            finalize(&cell->header);
            make_free(cell, cell_bytes, heap->sweeps);
            ++*freed;
        }
        if (quarantine_over(heap, cell)) {
            free_cells = link_free(cell, free_cells);
        } else {
            quarantined++;
        }
    }
    block->free = free_cells;
    heap->live_cells += live;
    heap->live_cell_bytes += live * cell_bytes;
    return live + quarantined;
}

static size_t sweep_large(GCHeap *heap) {
    size_t freed = 0;
    GCLarge **link = &heap->large;
    while (*link != NULL) {
        GCLarge *large = *link;
        if (large->header.marked) {
            large->header.marked = false;
            link = &large->next;
            continue;
        }
        *link = large->next;
        finalize(&large->header);
#if GC_POISON
        memset(large, GC_POISON_BYTE, sizeof(GCLarge) + large->size);
#endif
        free(large);
        freed++;
    }
    return freed;
}

size_t gc_heap_sweep(GCHeap *heap) {
    heap->sweeps++;
    heap->live_cells = 0;
    heap->live_cell_bytes = 0;
    size_t freed = sweep_large(heap);
    for (size_t c = 1; c <= GC_SMALL_MAX / GC_GRANULE; c++) {
        GCSizeClass *class = &heap->classes[c];
        GCBlock **link = &class->blocks;
        class->last = NULL;
        while (*link != NULL) {
            GCBlock *block = *link;
            if (sweep_block(heap, block, c * GC_GRANULE, &freed) > 0) {
                class->last = block;
                link = &block->next;
            } else {
                *link = block->next;
                block->next = heap->empty;
                heap->empty = block;
            }
        }
        class->free = NULL;
        class->cursor = class->blocks;
    }
    return freed;
}

void gc_heap_trim(GCHeap *heap, size_t objects) {
    size_t average = heap->live_cells ? heap->live_cell_bytes / heap->live_cells : 0;
    size_t keep = objects * average / GC_BLOCK_BYTES + 1;
    while (heap->empty != NULL && heap->block_count > keep) {
        GCBlock *block = heap->empty;
        heap->empty = block->next;
        free(block);
        heap->block_count--;
    }
}

static void free_blocks(GCBlock *block) {
    while (block != NULL) {
        GCBlock *next = block->next;
        free(block);
        block = next;
    }
}

void gc_heap_free(GCHeap *heap) {
    while (heap->large != NULL) {
        GCLarge *next = heap->large->next;
        finalize(&heap->large->header);
        free(heap->large);
        heap->large = next;
    }
    for (size_t c = 1; c <= GC_SMALL_MAX / GC_GRANULE; c++) {
        size_t cell_bytes = c * GC_GRANULE;
        for (GCBlock *block = heap->classes[c].blocks; block != NULL; block = block->next) {
            for (size_t i = 0; i < cells_per_block(cell_bytes); i++) {
                GCFreeCell *cell = block_cell(block, cell_bytes, i);
                if (!cell_is_free(cell)) finalize(&cell->header);
            }
        }
        free_blocks(heap->classes[c].blocks);
    }
    free_blocks(heap->empty);
    free(heap);
}

#ifdef LYRA_GC_STATS
void gc_heap_each(GCHeap *heap, void (*visit)(GCObject *obj, void *arg), void *arg) {
    for (GCLarge *large = heap->large; large != NULL; large = large->next) visit(&large->header, arg);
    for (size_t c = 1; c <= GC_SMALL_MAX / GC_GRANULE; c++) {
        for (GCBlock *block = heap->classes[c].blocks; block != NULL; block = block->next) {
            for (size_t i = 0; i < cells_per_block(c * GC_GRANULE); i++) {
                GCFreeCell *cell = block_cell(block, c * GC_GRANULE, i);
                if (!cell_is_free(cell)) visit(&cell->header, arg);
            }
        }
    }
}
#endif
