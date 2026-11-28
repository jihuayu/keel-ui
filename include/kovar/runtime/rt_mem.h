#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if !defined(__wasm__) || defined(__wasm_atomics__)
#ifdef __cplusplus
#include <atomic>
#else
#include <stdatomic.h>
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define KOVAR_CHUNK_SIZE 65536ULL
#define KOVAR_CHUNK_MASK (~(KOVAR_CHUNK_SIZE - 1ULL))
enum { KOVAR_CHUNK_FROZEN = 1, KOVAR_MEM_POISON_BYTE = 0xdd };

typedef struct kovar_chunk_mgr kovar_chunk_mgr_t;
typedef struct kovar_chunk_hdr {
    uint64_t mgr_id;
    uint64_t generation;
    int64_t used_bytes;
    int64_t live_objects;
#if !defined(KOVAR_WASM_MINIMAL) || defined(__wasm_atomics__)
    int32_t active_borrows;
    bool destroyed;
#endif
    const uint32_t* island_flags;  // modal flags are shared across all chunks
#if defined(KOVAR_WASM_MINIMAL) && !defined(__wasm_atomics__)
    struct kovar_chunk_hdr* next;
    size_t pages;
    kovar_chunk_mgr_t* origin;
#endif
} kovar_chunk_hdr_t;

struct kovar_chunk_mgr {
    kovar_chunk_hdr_t* chunk;
    uint64_t mgr_id;
    uint64_t generation;
    int64_t budget_bytes;
};

/* Legacy allocator token. Ordinary language refs are bare pointers. */
typedef struct {
    void* ptr;
    uint64_t generation;
} kovar_managed_ref_t;

typedef struct {
    int64_t used_bytes;
    int64_t live_objects;
    int32_t active_borrows;
} kovar_chunk_mgr_stats_t;

kovar_chunk_mgr_t* kovar_chunk_mgr_create(int64_t budget_bytes);
/* Destroy can race with other manager operations. Existing borrows keep their
 * storage alive. Callers must stop using unborrowed allocations before destroy. */
void kovar_chunk_mgr_destroy(kovar_chunk_mgr_t* mgr);
/* Dispose the legacy handle once callers stop using it. Destroy alone keeps
 * the handle available for post-destroy checks. Ref validation and borrow
 * operations can still overlap disposal. */
void kovar_chunk_mgr_dispose(kovar_chunk_mgr_t* mgr);
kovar_chunk_mgr_stats_t kovar_chunk_mgr_stats(const kovar_chunk_mgr_t* mgr);
kovar_managed_ref_t kovar_chunk_mgr_alloc(kovar_chunk_mgr_t* mgr, size_t size);

/* Drop idle cached 64 KiB chunks owned by this thread and the global pool.
 * Live arenas and checked-out chunks are untouched. */
void kovar_chunk_pool_reclaim_idle(void);
size_t kovar_chunk_pool_cached_count(void);

/* O(1) address calculation. Dereferencing the header requires a live chunk
 * and external synchronization with operations that change its fields. */
kovar_chunk_hdr_t* kovar_chunk_from_ptr(const void* ptr);
bool kovar_chunk_validate(kovar_managed_ref_t ref);

// Runtime RW borrow-count guard (RefCell-like)
bool kovar_borrow_read_begin(const void* ptr);
void kovar_borrow_read_end(const void* ptr);
bool kovar_borrow_write_begin(const void* ptr);
void kovar_borrow_write_end(const void* ptr);
/* Validate the generation and acquire the borrow together. End a successful
 * borrow with kovar_borrow_{read,write}_end(ref.ptr). */
bool kovar_borrow_read_begin_ref(kovar_managed_ref_t ref);
bool kovar_borrow_write_begin_ref(kovar_managed_ref_t ref);

/* Debug mode overwrites retired storage before it can be reused. */
void kovar_mem_set_sanitize(bool enabled);
uint32_t kovar_chunk_flags(const kovar_chunk_hdr_t* chunk);

typedef enum {
    KOVAR_ISLAND_LOCAL_MUT,
    KOVAR_ISLAND_FROZEN_RO,
} kovar_island_mode_t;

typedef struct kovar_island {
    kovar_island_mode_t mode;
    uint64_t mgr_id;
    kovar_chunk_mgr_t* chunk_mgr;
    uint64_t pinned_fiber;
    uint32_t pin_depth;
#if defined(__wasm__) && !defined(__wasm_atomics__)
    uint64_t island_refs;
#elif defined(__cplusplus)
    std::atomic<uint64_t> island_refs;
#else
    _Atomic uint64_t island_refs;
#endif
    struct kovar_island** imports;
    size_t import_count;
    size_t import_capacity;
    void* root;
    struct kovar_island* release_next;
} kovar_island_t;

/* LocalMut operations require exclusive ownership and may follow a logical
 * fiber across threads. Publication of a frozen handle uses normal external
 * synchronization. Retain and release may run concurrently on owned handles. */
kovar_island_t* kovar_island_create(int64_t budget_bytes);
void kovar_island_pin_mut(kovar_island_t* island, uint64_t fiber_id);
void kovar_island_unpin_mut(kovar_island_t* island, uint64_t fiber_id);
void kovar_island_set_root(kovar_island_t* island, void* root);
void* kovar_island_get_root(const kovar_island_t* island);
bool kovar_island_is_pinned(const kovar_island_t* island);
bool kovar_island_is_frozen(const kovar_island_t* island);
uint64_t kovar_island_mgr_id(const kovar_island_t* island);
kovar_island_t* kovar_island_freeze(kovar_island_t* island);
/* Both return the root of the input island. Adopt consumes child on success. */
const void* kovar_island_import_frozen(kovar_island_t* dst_mut, kovar_island_t* src_frozen);
void* kovar_island_adopt(kovar_island_t* parent_mut, kovar_island_t* child_mut);
kovar_island_t* kovar_island_retain_frozen(kovar_island_t* island);
void kovar_island_release_frozen(kovar_island_t* island);
void kovar_island_destroy(kovar_island_t* island);

/* Static descriptors and their offset arrays must outlive every allocation
 * that uses them. Only ref mut fields belong in ref_mut_offsets. */
typedef struct {
    const char* type_name;
    uint32_t size;
    uint32_t align;
    uint32_t ref_mut_count;
    const uint32_t* ref_mut_offsets;
    uint32_t ref_frozen_count;
} kovar_type_trace_info_t;

typedef struct kovar_local_gc kovar_local_gc_t;
typedef struct {
    uint64_t live_objects;
    uint64_t live_bytes;
    uint64_t total_collections;
    uint64_t total_reclaimed_objects;
    uint64_t total_reclaimed_bytes;
    uint64_t empty_chunks_returned;
} kovar_local_gc_stats_t;

/* LocalMut ownership follows the logical fiber. At quiescence, root is the
 * sole entry into the graph. Traced pointers name object bases in live islands.
 * Collect and destroy require an unpinned manager. The last unpin collects
 * when live bytes exceed the budget's three-quarter threshold (rounded up). */
kovar_local_gc_t* kovar_local_gc_create(int64_t budget_bytes);
void kovar_local_gc_destroy(kovar_local_gc_t* gc);
void kovar_local_gc_pin_mut(kovar_local_gc_t* gc, uint64_t fiber_id);
void kovar_local_gc_unpin_mut(kovar_local_gc_t* gc, uint64_t fiber_id);
/* The budget counts payload bytes (at least one per object). A nonpositive
 * budget defaults to 64 KiB. Allocations are zeroed and must fit one chunk.
 * Returns NULL on an invalid layout, exhausted budget or allocation failure. */
void* kovar_local_gc_alloc(kovar_local_gc_t* gc, const kovar_type_trace_info_t* trace);
/* A non-null root must be a live allocation with this exact descriptor.
 * Pass NULL for both arguments of the root pair to clear it. */
void kovar_local_gc_set_root(kovar_local_gc_t* gc, void* root, const kovar_type_trace_info_t* root_trace);
void* kovar_local_gc_get_root(const kovar_local_gc_t* gc);
uint64_t kovar_local_gc_mgr_id(const kovar_local_gc_t* gc);
const void* kovar_local_gc_import_frozen(kovar_local_gc_t* gc, kovar_island_t* src_frozen);
void kovar_local_gc_collect(kovar_local_gc_t* gc);
void kovar_local_gc_maybe_collect(kovar_local_gc_t* gc);
kovar_local_gc_stats_t kovar_local_gc_stats(const kovar_local_gc_t* gc);
/* Scalar ABI for std.mem. */
uint64_t kovar_local_gc_used_bytes(const kovar_local_gc_t* gc);
uint64_t kovar_local_gc_live_objects(const kovar_local_gc_t* gc);
uint64_t kovar_local_gc_reclaimed_objects(const kovar_local_gc_t* gc);

typedef struct kovar_pool_mgr kovar_pool_mgr_t;
typedef struct {
    size_t slab_count;
    size_t capacity;
    size_t live_objects;
    size_t active_borrows;
    uint64_t total_reused;
} kovar_pool_mgr_stats_t;

/* Fixed-size object slots are 64-byte aligned. Keep the generation with every
 * raw pointer so a stale reference cannot free or validate a recycled slot. */
kovar_pool_mgr_t* kovar_pool_mgr_create(size_t object_size);
kovar_managed_ref_t kovar_pool_mgr_alloc_raw(kovar_pool_mgr_t* mgr);
bool kovar_pool_mgr_free_raw(kovar_pool_mgr_t* mgr, kovar_managed_ref_t ref);
bool kovar_pool_mgr_validate(const kovar_pool_mgr_t* mgr, kovar_managed_ref_t ref);
kovar_pool_mgr_stats_t kovar_pool_mgr_stats(const kovar_pool_mgr_t* mgr);
/* Serialize destruction with callers of the handle. Returns false while a
 * slot is borrowed, leaving the pool intact for a subsequent attempt. */
bool kovar_pool_mgr_destroy(kovar_pool_mgr_t* mgr);

/* Compiler ABI for scoped memory. Pair pushes and pops on the same execution. */
void* kovar_mem_current(void);
void kovar_mem_push(void* mgr);
void kovar_mem_pop(void);
bool kovar_mem_has_scoped_arena(void);
/* Runtime helpers for byte buffers. Capture the scope at construction so
 * later growth uses the same arena. Byte allocations have 16-byte alignment
 * and may be validated by generation, but do not have distinct borrow slots. */
kovar_chunk_mgr_t* kovar_mem_scoped_arena(void);
void* kovar_chunk_mgr_alloc_bytes(kovar_chunk_mgr_t* mgr, size_t size);
/* Allocate len bytes plus room for a terminator. Outside a scope the caller
 * owns the heap allocation. Inside a scope the arena owns it. */
char* kovar_rt_alloc_cstr(size_t len);

#ifdef __cplusplus
}
#endif
