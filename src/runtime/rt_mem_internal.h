#pragma once

#include "kovar/runtime/rt_alloc.h"
#include "kovar/runtime/rt_mem.h"
#define KOVAR_RT_WASM_INTERNAL
#include "kovar/runtime/rt_wasm.h"

#if !defined(__wasm__)
#include "kovar/runtime/rt_internal.h"
#include <stdlib.h>
#include <string.h>
#endif

#if defined(KOVAR_WASM_MINIMAL) && !defined(__wasm_atomics__)
#define KOVAR_WASM_LEAN_MEM 1
#endif

#define ARENA_ALIGNMENT 64
#define ARENA_BYTE_ALIGNMENT 16
#define ALIGN_TO(value, alignment) (((value) + (alignment) - 1) & ~((alignment) - 1))
#define ARENA_START ALIGN_TO(sizeof(kovar_chunk_hdr_t), ARENA_ALIGNMENT)
#define SLAB_START ARENA_START
#define ARENA_LARGE_THRESHOLD (60 * 1024)

static inline bool kovar_mem_arena_contains(const kovar_chunk_hdr_t* hdr, const void* ptr) {
    uintptr_t offset = (uintptr_t)ptr - (uintptr_t)hdr;
    return offset >= ARENA_START && offset < (uintptr_t)hdr->used_bytes;
}

#if defined(KOVAR_WASM_LEAN_MEM)
bool kovar_mem_arena_owns(const kovar_chunk_mgr_t* mgr, const void* ptr);
void kovar_mem_arena_freeze(kovar_chunk_mgr_t* mgr);
void kovar_mem_arena_adopt(kovar_chunk_mgr_t* dst, kovar_chunk_mgr_t* src);
#else
enum chunk_state { CHUNK_LEASED, CHUNK_CACHED, CHUNK_FROZEN, CHUNK_FROZEN_RETURNED };
enum chunk_kind { CHUNK_RAW, CHUNK_ARENA, CHUNK_ARENA_LARGE, CHUNK_SLAB, CHUNK_LOCAL_GC };
enum arena_state {
    ARENA_PRIVATE, ARENA_PRIVATE_BUSY, ARENA_SHARED, ARENA_SHARED_BUSY,
    ARENA_RETIRED_CACHED, ARENA_RETIRED_SHARED
};
enum { ARENA_BOUND = 1, ARENA_PINNED = 2 };

typedef struct kovar_pool_slab kovar_pool_slab_t;
typedef struct arena_lease arena_lease_t;
typedef struct kovar_chunk_record {
    void* base;
#if defined(__wasm__)
    size_t pages;
#endif
    kovar_chunk_pool_t* pool;
    enum chunk_state state;
    enum chunk_kind kind;
    kovar_pool_slab_t* slab;
    struct kovar_chunk_record* hash_next;
    struct kovar_chunk_record** hash_link;
    struct kovar_chunk_record* pool_next;
    struct kovar_chunk_record** pool_link;
    struct kovar_chunk_record* arena_next;
    struct kovar_chunk_record* arena_prev;
    KOVAR_RT_ATOMIC(unsigned int) binding;
    arena_lease_t* arena;
    arena_lease_t* origin;
    int8_t* legacy_borrows;
} chunk_record_t;

typedef struct {
    chunk_record_t* first;
    chunk_record_t* last;
    size_t count;
} chunk_chain_t;

struct arena_lease {
    chunk_chain_t available;
    chunk_chain_t oversized;
    kovar_chunk_mgr_stats_t stats;
    KOVAR_RT_ATOMIC(int) state;
    /* Shared chunks keep the combined manager and lease alive after dispose. */
    size_t refs;
};

typedef struct {
    kovar_chunk_mgr_t public;
    arena_lease_t lease;
    chunk_record_t* current;
    uint64_t owner_id;
    uint32_t island_flags;
    bool modal;
} arena_mgr_t;

#define ARENA_CACHE_CAP 8
#define ARENA_CACHE_HOT_CHUNKS 4
#define ARENA_ID_BATCH 256

typedef struct arena_cache {
    struct arena_cache* next;
    chunk_record_t* chunks[ARENA_CACHE_CAP];
    arena_mgr_t* managers[ARENA_CACHE_CAP];
    KOVAR_RT_ATOMIC(unsigned int) chunk_count;
    unsigned manager_count;
    KOVAR_RT_ATOMIC(uint64_t) reused;
    uint64_t next_id;
    unsigned ids_left;
} arena_cache_t;

extern kovar_chunk_pool_t kovar_mem_global_chunks;
extern chunk_chain_t kovar_mem_cached_arena_chunks;
extern arena_cache_t* kovar_mem_arena_caches;

void kovar_mem_lock_chunks(void);
void kovar_mem_unlock_chunks(void);
bool kovar_mem_sanitize_enabled(void);
uint64_t kovar_mem_next_id(void);
arena_cache_t* kovar_mem_current_cache(void);
chunk_record_t* kovar_mem_find_chunk(const void* base);
chunk_record_t* kovar_mem_acquire_chunk(kovar_chunk_pool_t* pool);
void kovar_mem_release_chunk(chunk_record_t* entry, bool advise_reclaim);
void kovar_mem_detach_chunk(chunk_record_t* entry);
void kovar_mem_delete_chunk(chunk_record_t* entry);
void kovar_mem_delete_first_chunk(chunk_chain_t* chain);
void kovar_mem_chain_splice(chunk_chain_t* dst, chunk_chain_t* src);
void kovar_mem_release_arena_lease(arena_lease_t* lease);
kovar_chunk_mgr_t* kovar_mem_create_chunk_mgr(int64_t budget_bytes, bool modal);
bool kovar_mem_is_arena_chunk(const chunk_record_t* entry);
enum arena_state kovar_mem_admit_arena(arena_lease_t* lease);
void kovar_mem_leave_arena(arena_lease_t* lease, enum arena_state state);
void kovar_mem_publish_arena(arena_lease_t* lease, enum arena_state state);
bool kovar_mem_admit_arena_ref(chunk_record_t* entry, const void* ptr, const uint64_t* generation,
                     bool ending, enum arena_state* admitted);
void kovar_mem_adjust_arena_borrows(chunk_record_t* entry, int delta, enum arena_state state);
#endif

static inline bool island_require_frozen(const kovar_island_t* island) {
    if (kovar_island_is_frozen(island)) return true;
    kovar_trap(KOVAR_RT_TRAP_TEXT("operation requires a frozen island"));
    return false;
}

static inline bool kovar_mem_island_require_unpinned(uint32_t pin_depth) {
    if (!pin_depth) return true;
    kovar_trap(KOVAR_RT_TRAP_TEXT("operation requires an unpinned island"));
    return false;
}

static inline void kovar_mem_island_pin_mut(uint32_t* depth, uint64_t* pinned_fiber, uint64_t fiber_id) {
    if (*depth && *pinned_fiber != fiber_id) {
        kovar_trap(KOVAR_RT_TRAP_TEXT("mutable island is pinned by another fiber"));
        return;
    }
    if (*depth == UINT32_MAX) {
        kovar_trap(KOVAR_RT_TRAP_TEXT("mutable island pin overflow"));
        return;
    }
    *pinned_fiber = fiber_id;
    ++*depth;
}

static inline bool kovar_mem_island_unpin_mut(uint32_t* depth, uint64_t* pinned_fiber, uint64_t fiber_id) {
    if (!*depth || *pinned_fiber != fiber_id) {
        kovar_trap(KOVAR_RT_TRAP_TEXT("invalid mutable island unpin"));
        return false;
    }
    if (--*depth == 0) {
        *pinned_fiber = 0;
        return true;
    }
    return false;
}

static inline size_t island_import_index(kovar_island_t* const* imports, size_t count, uint64_t id) {
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (imports[mid]->mgr_id < id) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static inline bool island_reserve_imports(kovar_island_t*** imports, size_t count, size_t* capacity, size_t extra) {
    const size_t limit = SIZE_MAX / sizeof(**imports);
    if (extra > limit - count) return false;
    size_t need = count + extra;
    if (need <= *capacity) return true;
    size_t cap = *capacity < 4 ? 4 : *capacity;
    while (cap < need) cap = cap > limit / 2 ? need : cap * 2;
    kovar_island_t** resized = realloc(*imports, cap * sizeof(*resized));
    if (!resized) return false;
    *imports = resized;
    *capacity = cap;
    return true;
}

static inline const void* kovar_mem_island_import_frozen(kovar_island_t*** imports, size_t* count, size_t* capacity,
                                        kovar_island_t* src) {
    if (!island_require_frozen(src)) return NULL;
    size_t pos = island_import_index(*imports, *count, src->mgr_id);
    if (pos == *count || (*imports)[pos] != src) {
        if (!island_reserve_imports(imports, *count, capacity, 1)) {
            kovar_trap(KOVAR_RT_TRAP_TEXT("island import allocation failed"));
            return NULL;
        }
        if (!kovar_island_retain_frozen(src)) return NULL;
        memmove(*imports + pos + 1, *imports + pos, (*count - pos) * sizeof(**imports));
        (*imports)[pos] = src;
        ++*count;
    }
    return src->root;
}
#if !defined(KOVAR_WASM_LEAN_MEM)
void kovar_mem_island_drop_ref(kovar_island_t* island, kovar_island_t** pending);
void kovar_mem_island_reclaim(kovar_island_t* pending);
#endif
