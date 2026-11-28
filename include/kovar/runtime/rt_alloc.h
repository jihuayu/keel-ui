#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KOVAR_ALLOC_OK = 0,
    KOVAR_ALLOC_OOM = 1,
    KOVAR_ALLOC_INVALID_LAYOUT = 2,
} kovar_alloc_err_t;

typedef struct {
    size_t size;
    size_t align;
} kovar_layout_t;

// Byte-level std.alloc.Allocator vtable interface
typedef struct kovar_allocator {
    void* ctx;
    void* (*alloc)(void* ctx, kovar_layout_t layout, kovar_alloc_err_t* err);
    bool (*try_resize)(void* ctx, void* ptr, size_t old_size, size_t align, size_t new_size);
    void* (*realloc)(void* ctx, void* ptr, size_t old_size, size_t align, size_t new_size, kovar_alloc_err_t* err);
    void (*free)(void* ctx, void* ptr, size_t size, size_t align);
} kovar_allocator_t;

// System / Mimalloc-compatible default byte allocator
kovar_allocator_t kovar_system_allocator(void);

// FixedBufferAllocator: zero-heap linear allocator over a caller-provided stack buffer (@no_alloc)
typedef struct {
    uint8_t* buf;
    size_t cap;
    size_t offset;
} kovar_fixed_buf_alloc_t;

void kovar_fixed_buf_alloc_init(kovar_fixed_buf_alloc_t* fba, uint8_t* buf, size_t cap);
void kovar_fixed_buf_alloc_reset(kovar_fixed_buf_alloc_t* fba);
kovar_allocator_t kovar_fixed_buf_allocator(kovar_fixed_buf_alloc_t* fba);

// FaultInjectAllocator: deterministic OOM fault injection for `kovar test`
typedef struct {
    kovar_allocator_t inner;
    size_t fail_after_allocs;  // 0 = fail immediately on next alloc if enabled
    size_t alloc_count;
    size_t max_bytes;          // 0 = unlimited
    size_t used_bytes;
    bool fail_enabled;
    size_t injected_failures;
} kovar_fault_alloc_t;

void kovar_fault_alloc_init(kovar_fault_alloc_t* fa, kovar_allocator_t inner, size_t fail_after_allocs, size_t max_bytes);
kovar_allocator_t kovar_fault_allocator(kovar_fault_alloc_t* fa);

// 64KB aligned PageAllocator / ChunkPool with MADV_FREE release & freeze_chunk isolation
#define KOVAR_CHUNK_POOL_CAP 64
#define KOVAR_CHUNK_POOL_RECLAIM_WATERMARK 16

struct kovar_chunk_record;

typedef struct {
    void* free_chunks[KOVAR_CHUNK_POOL_CAP];
    size_t free_count;
    void* frozen_chunks[KOVAR_CHUNK_POOL_CAP];
    size_t frozen_count;
    uint64_t total_allocated;
    uint64_t total_reused;
    uint64_t total_frozen;
    /* Runtime-private ownership and accounting. Use the snapshot for reads
     * concurrent with pool operations. */
    struct kovar_chunk_record* owned_chunks;
    size_t checked_out;
    uint64_t lazy_reclaims;
    bool closed;
} kovar_chunk_pool_t;

typedef struct {
    size_t checked_out;
    size_t cached_chunks;
    size_t frozen_chunks;
    uint64_t total_allocated;
    uint64_t total_reused;
    uint64_t lazy_reclaims;
} kovar_chunk_pool_stats_t;

void kovar_chunk_pool_init(kovar_chunk_pool_t* pool);
void* kovar_chunk_pool_acquire_64k(kovar_chunk_pool_t* pool);
void kovar_chunk_pool_release_64k(kovar_chunk_pool_t* pool, void* chunk, bool madv_free);
/* Freeze while holding the lease. Returning a frozen lease keeps it isolated
 * until pool destruction, even when the cache and legacy frozen array fill. */
void kovar_chunk_pool_freeze_64k(kovar_chunk_pool_t* pool, void* chunk);
bool kovar_chunk_pool_is_frozen(const kovar_chunk_pool_t* pool, const void* chunk);
kovar_chunk_pool_stats_t kovar_chunk_pool_stats(const kovar_chunk_pool_t* pool);
kovar_chunk_pool_stats_t kovar_global_chunk_pool_stats(void);
/* Close the pool and release its cache. Keep the pool storage alive through
 * outstanding normal returns. Outstanding frozen leases remain mapped. */
void kovar_chunk_pool_destroy(kovar_chunk_pool_t* pool);

#ifdef __cplusplus
}
#endif
