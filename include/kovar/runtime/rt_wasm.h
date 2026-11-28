#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__wasm__) && defined(KOVAR_RT_WASM_INTERNAL)
#include "kovar/runtime/rt_mem.h"
#endif

#if defined(KOVAR_WASM_LAYERED)
#define KOVAR_WASM_ABI __attribute__((visibility("default")))
#else
#define KOVAR_WASM_ABI
#endif

/* Keep the host bridge and trap diagnostics visible in standalone modules. */
#if defined(__wasm__)
#define KOVAR_WASM_HOST_EXPORT(name) __attribute__((export_name(#name)))
#else
#define KOVAR_WASM_HOST_EXPORT(name)
#endif

/* For internal checks only. User-provided trap messages bypass this helper. */
#if defined(KOVAR_WASM_MINIMAL)
#define KOVAR_RT_TRAP_TEXT(message) ""
#else
#define KOVAR_RT_TRAP_TEXT(message) (message)
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Drive the bridge from one host event-loop thread. Register a frame at
 * the suspension boundary, after installing its cleanup and backtrace nodes.
 * Those nodes must live in suspended storage until the frame resumes.
 * A successful registration returns a one-shot ID. Returns 0 for a null
 * callback or when all 256 waker slots are in use. */
uint32_t kovar_wasm_register_waker(void* async_frame, void (*resume_fn)(void*));
/* Enqueue a live ID once. Duplicate, invalid, and consumed IDs are ignored. */
void kovar_wasm_wake(uint32_t waker_id);
/* Resume the frames ready at entry, in wake order. Wakes from a callback
 * are queued for the next step. A recursive step returns 0. A runtime trap
 * aborts the current step, leaving unconsumed wakers queued for the next. */
uint32_t kovar_wasm_step(void);

/* Returns NULL on exhaustion. Release storage through the same module. */
void* kovar_wasm_alloc_bytes(size_t len);
void kovar_wasm_free_bytes(void* ptr);

#if defined(__wasm__)
uint32_t kovar_wasm_ready_count(void);

/* A trapped module exposes the last runtime trap's kind and NUL-terminated
 * message. Returns -1 and NULL before the first trap. */
int32_t kovar_wasm_last_trap_kind(void);
const char* kovar_wasm_last_trap_message(void);
#endif

#if defined(__wasm__) && defined(KOVAR_RT_WASM_INTERNAL)
/* Internal freestanding runtime dependencies. LLVM also emits calls to the
 * memory routines for aggregate copies and initialization. */
/* The native rt_core.h currently requires 64-bit evidence frames. Mirror
 * its cleanup and trap ABI here until that header supports wasm32. */
typedef enum {
    KOVAR_CLEANUP_NORMAL = 0,
    KOVAR_CLEANUP_ERROR = 1,
    KOVAR_CLEANUP_TRAP = 2,
    KOVAR_CLEANUP_CANCEL = 3,
} kovar_cleanup_reason_t;

typedef enum {
    KOVAR_CLEANUP_KIND_DEFER = 0,
    KOVAR_CLEANUP_KIND_ERRDEFER = 1,
    KOVAR_CLEANUP_KIND_USING = 2,
    KOVAR_CLEANUP_KIND_TASK_SCOPE = 3,
    KOVAR_CLEANUP_KIND_LOCK_POISON = 4,
    KOVAR_CLEANUP_KIND_ISLAND_UNPIN = 5,
    KOVAR_CLEANUP_KIND_EVIDENCE = 6,
} kovar_cleanup_kind_t;

typedef void (*kovar_cleanup_fn_t)(void* ctx, kovar_cleanup_reason_t reason);

typedef struct kovar_cleanup_node {
    struct kovar_cleanup_node* prev;
    kovar_cleanup_fn_t fn;
    void* ctx;
    uint32_t kind;
    uint32_t armed;
} kovar_cleanup_node_t;

/* Nodes belong to the current execution and must stay live until detached.
 * Pop detaches the top node without running it. Unwind runs and detaches every
 * node above the saved mark, including nodes registered by a cleanup. */
void kovar_cleanup_push(kovar_cleanup_node_t* node, kovar_cleanup_kind_t kind,
                       kovar_cleanup_fn_t fn, void* ctx);
void kovar_cleanup_pop(kovar_cleanup_node_t* node);
void kovar_cleanup_disarm(kovar_cleanup_node_t* node);
kovar_cleanup_node_t* kovar_cleanup_top(void);
void kovar_cleanup_unwind_to(kovar_cleanup_node_t* target_top, kovar_cleanup_reason_t reason);

typedef enum {
    KOVAR_TRAP_KIND_RUNTIME = 0,
    KOVAR_TRAP_KIND_QUOTA_EXCEEDED,
    KOVAR_TRAP_KIND_BOUNDS_OUT_OF_RANGE,
    KOVAR_TRAP_KIND_ARITHMETIC_OVERFLOW,
    KOVAR_TRAP_KIND_DIV_BY_ZERO,
    KOVAR_TRAP_KIND_POISONED_LOCK,
    KOVAR_TRAP_KIND_REENTRANT_ITER,
    KOVAR_TRAP_KIND_ISLAND_VIOLATION,
    KOVAR_TRAP_KIND_EXPLICIT_PANIC,
} kovar_trap_kind_t;

typedef struct kovar_evidence_frame {
    struct kovar_evidence_frame* prev;
    void* payload;
} kovar_evidence_frame_t;

void kovar_trap_with_kind(kovar_trap_kind_t kind, const char* msg);
void kovar_evidence_mem_push(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup, void* mgr);
void kovar_evidence_mem_pop(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup);
void* kovar_chunk_mgr_alloc_aligned(kovar_chunk_mgr_t* mgr, size_t size, size_t alignment);

void* memcpy(void* dst, const void* src, size_t len);
void* memmove(void* dst, const void* src, size_t len);
void* memset(void* dst, int value, size_t len);
int memcmp(const void* lhs, const void* rhs, size_t len);
void* memchr(const void* src, int value, size_t len);
size_t strlen(const char* str);
int strcmp(const char* lhs, const char* rhs);

void* malloc(size_t size);
void* calloc(size_t count, size_t size);
void* realloc(void* ptr, size_t size);
void free(void* ptr);

void* kovar_wasm_aligned_alloc(size_t alignment, size_t size);
void* kovar_wasm_acquire_pages(size_t pages);
void kovar_wasm_release_pages(void* base, size_t pages);
void kovar_wasm_cancel_waker(uint32_t id, void (*resume)(void*));

_Noreturn void kovar_trap(const char* msg);
_Noreturn void kovar_rt_fatal_trap(const char* msg);
void* kovar_mem_scoped_alloc(void* arena, size_t size, size_t alignment);

#if !defined(__wasm_atomics__)
#define KOVAR_WASM_TLS
typedef struct { unsigned char unused; } kovar_wasm_lock_t;
static inline void kovar_wasm_lock(kovar_wasm_lock_t* lock) { (void)lock; }
static inline void kovar_wasm_unlock(kovar_wasm_lock_t* lock) { (void)lock; }
#else
#include <stdatomic.h>
#define KOVAR_WASM_TLS _Thread_local
typedef _Atomic unsigned int kovar_wasm_lock_t;
static inline void kovar_wasm_lock(kovar_wasm_lock_t* lock) {
    while (atomic_exchange_explicit(lock, 1, memory_order_acquire)) {}
}
static inline void kovar_wasm_unlock(kovar_wasm_lock_t* lock) {
    atomic_store_explicit(lock, 0, memory_order_release);
}
#endif
#endif

#ifdef __cplusplus
}
#endif

/* Core-runtime atomic operations compile to plain accesses in the default
 * WASM target. The threaded targets retain the original C11 memory orders. */
#if defined(KOVAR_RT_WASM_INTERNAL)
#if defined(__wasm__) && !defined(__wasm_atomics__)
#define KOVAR_RT_ATOMIC(type) type
#define kovar_rt_atomic_init(ptr, value) (*(ptr) = (value))
#define kovar_rt_atomic_load(ptr, order) (*(ptr))
#define kovar_rt_atomic_store(ptr, value, order) (*(ptr) = (value))
#define kovar_rt_atomic_update(ptr, op) __extension__ ({ \
    __auto_type kovar_atomic_ptr = (ptr); \
    __auto_type kovar_atomic_old = *kovar_atomic_ptr; \
    *kovar_atomic_ptr = op; \
    kovar_atomic_old; \
})
#define kovar_rt_atomic_exchange(ptr, value, order) kovar_rt_atomic_update(ptr, (value))
#define kovar_rt_atomic_add(ptr, value, order) kovar_rt_atomic_update(ptr, kovar_atomic_old + (value))
#define kovar_rt_atomic_sub(ptr, value, order) kovar_rt_atomic_update(ptr, kovar_atomic_old - (value))
#define kovar_rt_atomic_and(ptr, value, order) kovar_rt_atomic_update(ptr, kovar_atomic_old & (value))
#define kovar_rt_atomic_cas(ptr, expected, value, success, failure) __extension__ ({ \
    __auto_type kovar_atomic_ptr = (ptr); \
    __auto_type kovar_atomic_expected = (expected); \
    bool kovar_atomic_match = *kovar_atomic_ptr == *kovar_atomic_expected; \
    if (kovar_atomic_match) *kovar_atomic_ptr = (value); \
    else *kovar_atomic_expected = *kovar_atomic_ptr; \
    kovar_atomic_match; \
})
#define kovar_rt_atomic_cas_weak kovar_rt_atomic_cas
#else
#include <stdatomic.h>
#define KOVAR_RT_ATOMIC(type) _Atomic(type)
#define kovar_rt_atomic_init atomic_init
#define kovar_rt_atomic_load atomic_load_explicit
#define kovar_rt_atomic_store atomic_store_explicit
#define kovar_rt_atomic_exchange atomic_exchange_explicit
#define kovar_rt_atomic_add atomic_fetch_add_explicit
#define kovar_rt_atomic_sub atomic_fetch_sub_explicit
#define kovar_rt_atomic_and atomic_fetch_and_explicit
#define kovar_rt_atomic_cas atomic_compare_exchange_strong_explicit
#define kovar_rt_atomic_cas_weak atomic_compare_exchange_weak_explicit
#endif
#endif
