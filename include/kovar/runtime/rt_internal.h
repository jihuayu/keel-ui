#pragma once

/* Private C11 contract shared by the runtime modules. Keep platform and
 * scheduler representations out of the compiler-facing ABI. */
#include "kovar/runtime/rt_coro.h"
#include "kovar/runtime/rt_core.h"
#include "kovar/runtime/rt_mem.h"
#include "kovar/runtime/rt_sim.h"

#if defined(__cplusplus)
#include <atomic>
#else
#include <stdatomic.h>
#endif

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#include <fenv.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
typedef CRITICAL_SECTION kovar_os_mutex_t;
typedef CONDITION_VARIABLE kovar_os_cond_t;
typedef HANDLE kovar_os_thread_t;
typedef DWORD kovar_os_thread_id_t;
#else
typedef pthread_mutex_t kovar_os_mutex_t;
typedef pthread_cond_t kovar_os_cond_t;
typedef pthread_t kovar_os_thread_t;
typedef pthread_t kovar_os_thread_id_t;
#endif

/* Wait-operation gates are held only for short, non-blocking state changes.
 * A TTAS spin gate avoids a per-wait mutex lifecycle while preserving the
 * single-winner transition from PENDING to a terminal outcome. */
#if defined(__cplusplus)
typedef struct {
    std::atomic<uint32_t> state;
} kovar_wait_gate_t;
typedef std::atomic<uint8_t> kovar_wait_done_t;
#else
typedef struct {
    _Atomic uint32_t state;
} kovar_wait_gate_t;
typedef _Atomic uint8_t kovar_wait_done_t;
#endif

static inline void kovar_wait_spin_pause(void) {
#if defined(_WIN32)
    YieldProcessor();
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm64__)
    __asm__ __volatile__("yield" ::: "memory");
#endif
}

static inline void kovar_wait_spin_yield(void) {
#if defined(_WIN32)
    SwitchToThread();
#else
    sched_yield();
#endif
}

static inline void kovar_wait_gate_init(kovar_wait_gate_t* gate) {
#if defined(__cplusplus)
    gate->state.store(0, std::memory_order_relaxed);
#else
    atomic_store_explicit(&gate->state, 0, memory_order_relaxed);
#endif
}

static inline void kovar_wait_gate_destroy(kovar_wait_gate_t* gate) {
#if defined(__cplusplus)
    gate->state.store(0, std::memory_order_relaxed);
#else
    atomic_store_explicit(&gate->state, 0, memory_order_relaxed);
#endif
}

static inline bool kovar_wait_gate_trylock(kovar_wait_gate_t* gate) {
#if defined(__cplusplus)
    uint32_t expected = 0;
    return gate->state.compare_exchange_strong(expected, 1, std::memory_order_acquire,
                                               std::memory_order_relaxed);
#else
    uint32_t expected = 0;
    return atomic_compare_exchange_strong_explicit(&gate->state, &expected, 1,
                                                   memory_order_acquire, memory_order_relaxed);
#endif
}

static inline void kovar_wait_gate_lock(kovar_wait_gate_t* gate) {
    unsigned spins = 0;
    while (!kovar_wait_gate_trylock(gate)) {
#if defined(__cplusplus)
        while (gate->state.load(std::memory_order_relaxed)) {
#else
        while (atomic_load_explicit(&gate->state, memory_order_relaxed)) {
#endif
            if (spins < 64) {
                kovar_wait_spin_pause();
                ++spins;
            } else {
                kovar_wait_spin_yield();
                spins = 0;
            }
        }
    }
}

static inline void kovar_wait_gate_unlock(kovar_wait_gate_t* gate) {
#if defined(__cplusplus)
    gate->state.store(0, std::memory_order_release);
#else
    atomic_store_explicit(&gate->state, 0, memory_order_release);
#endif
}

#if defined(_MSC_VER) && !defined(__clang__)
#define KOVAR_THREAD_LOCAL __declspec(thread)
#elif defined(__cplusplus)
#define KOVAR_THREAD_LOCAL thread_local
#else
#define KOVAR_THREAD_LOCAL _Thread_local
#endif

/* Copying a live stack slice is incompatible with fiber-backed coroutines and
 * with sanitizer fiber bookkeeping. Both paths keep the feature compiled but
 * permanently disabled, with zero added latency on the hot path. */
#if defined(_WIN32)
#define KOVAR_CORO_FREEZE_SUPPORTED 0
#elif defined(__SANITIZE_ADDRESS__)
#define KOVAR_CORO_FREEZE_SUPPORTED 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KOVAR_CORO_FREEZE_SUPPORTED 0
#else
#define KOVAR_CORO_FREEZE_SUPPORTED 1
#endif
#else
#define KOVAR_CORO_FREEZE_SUPPORTED 1
#endif

typedef void (*kovar_os_thread_fn_t)(void* arg);
bool kovar_os_mutex_init(kovar_os_mutex_t* mutex);
void kovar_os_mutex_destroy(kovar_os_mutex_t* mutex);
void kovar_os_mutex_lock(kovar_os_mutex_t* mutex);
void kovar_os_mutex_unlock(kovar_os_mutex_t* mutex);
bool kovar_os_mutex_trylock(kovar_os_mutex_t* mutex);
bool kovar_os_cond_init(kovar_os_cond_t* cond);
void kovar_os_cond_destroy(kovar_os_cond_t* cond);
void kovar_os_cond_signal(kovar_os_cond_t* cond);
void kovar_os_cond_broadcast(kovar_os_cond_t* cond);
/* Absolute monotonic deadline, with zero meaning indefinite. As with any
 * condition variable, callers must recheck their predicate under mutex.
 * Returns false on timeout, with the mutex held in either case. */
bool kovar_os_cond_wait(kovar_os_cond_t* cond, kovar_os_mutex_t* mutex, uint64_t deadline_ns);
bool kovar_os_thread_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg);
bool kovar_os_worker_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg);
void kovar_os_thread_join(kovar_os_thread_t thread);
void kovar_os_thread_detach(kovar_os_thread_t thread);
kovar_os_thread_id_t kovar_os_thread_id(void);
bool kovar_os_thread_is_current(kovar_os_thread_id_t thread);
uint64_t kovar_monotonic_now_ns(void);

#if !defined(_WIN32)
/* Compare an open file with the current directory entry without following links. */
bool kovar_osfs_same_file_entry(int file, int parent, const char* name);
#endif

struct kovar_cancel_state;

typedef struct kovar_context_frame {
    int shared_write_lock_depth;
    kovar_domain_t* domain;
    kovar_chunk_mgr_t* mem_mgr;
    struct kovar_cancel_state* cancel_state;
    uint64_t deadline_ns;
} kovar_context_frame_t;

/* The old push ABI has no caller-provided storage. Reserve its original
 * capacities with the execution, and use stack nodes for the new ABI. */
#define KOVAR_SCOPE_MEM_MAX 128
#define KOVAR_SCOPE_CTX_MAX 256
#define KOVAR_ERR_MGR_MAX 32

typedef struct {
    kovar_evidence_frame_t frame;
    kovar_cleanup_node_t cleanup;
} kovar_evidence_binding_t;

typedef struct {
    kovar_evidence_binding_t binding;
    kovar_ctx_evidence_t entry;
} kovar_legacy_ctx_evidence_t;

typedef struct {
    kovar_evidence_binding_t binding;
    kovar_error_manager_t manager;
    kovar_trap_handler_fn handler;
    void* ctx;
} kovar_legacy_err_evidence_t;

typedef struct {
    kovar_evidence_frame_t* mem_top;
    kovar_evidence_frame_t* ctx_top;
    kovar_evidence_frame_t* err_top;
    kovar_evidence_frame_t* task_top;
    size_t mem_depth;
    size_t ctx_depth;
    size_t err_depth;
    kovar_evidence_binding_t legacy_mem[KOVAR_SCOPE_MEM_MAX];
    kovar_legacy_ctx_evidence_t legacy_ctx[KOVAR_SCOPE_CTX_MAX];
    kovar_legacy_err_evidence_t legacy_err[KOVAR_ERR_MGR_MAX];
} kovar_scope_stacks_t;

struct kovar_isolation_frame;

typedef struct {
    struct kovar_isolation_frame* isolation_top;
    char last_trap[256];
    bool in_trap_handler;
    bool unwinding_trap;
} kovar_isolation_state_t;

typedef enum {
    KOVAR_CARRIER_READY,
    KOVAR_CARRIER_RUNNING,
    KOVAR_CARRIER_PARKING,
    KOVAR_CARRIER_PARKED,
    KOVAR_CARRIER_DONE,
} kovar_carrier_phase_t;

typedef struct kovar_carrier_hooks {
    kovar_carrier_waker_t (*arm)(kovar_exec_rec_t* carrier);
    bool (*park)(kovar_exec_rec_t* carrier, kovar_carrier_waker_t waker, uint64_t deadline_ns);
    void (*disarm)(kovar_exec_rec_t* carrier, kovar_carrier_waker_t waker);
    kovar_context_frame_t** (*current_frame_slot)(kovar_exec_rec_t* carrier);
    bool is_coro;
} kovar_carrier_hooks_t;

typedef struct {
    kovar_exec_rec_t* carrier;
    const kovar_carrier_hooks_t* hooks;
} kovar_current_carrier_t;

struct kovar_carrier_wake_ops {
    void (*retain)(kovar_wake_target_t* target);
    void (*release)(kovar_wake_target_t* target);
    void (*wake)(kovar_wake_target_t* target);
};

/* Borrowed for the current execution only. The frame slot travels with the
 * execution record. A frame and its referenced objects must outlive its use. */
kovar_current_carrier_t kovar_current_carrier(void);
kovar_context_frame_t** kovar_current_frame_slot(void);
kovar_context_frame_t* kovar_current_frame(void);

/* Returns NULL on an unbound OS thread without initializing its carrier. */
kovar_exec_rec_t* kovar_carrier_bound(void);
void kovar_exec_retain(kovar_exec_rec_t* rec);
void kovar_exec_release(kovar_exec_rec_t* rec);
typedef struct {
    uint64_t deadline_ns;
    uint32_t depth;
} kovar_cancel_shield_state_t;

kovar_cancel_shield_state_t kovar_task_shield_state(void);
void kovar_task_restore_shield(kovar_cancel_shield_state_t state);
bool kovar_task_exec_canceled(const kovar_exec_rec_t* rec);
kovar_exec_rec_t* kovar_task_interruptible_exec(void);
void kovar_cancel_notify_task(kovar_exec_rec_t* task, struct kovar_cancel_state* task_state);
struct kovar_cancel_state* kovar_task_io_cancel(void);
struct kovar_cancel_state* kovar_task_ambient_cancel(void);

kovar_cleanup_node_t** kovar_carrier_cleanup_slot(kovar_exec_rec_t* rec);

#if defined(_WIN32)
typedef CONTEXT kovar_trap_regs_t;
/* Capture in the boundary's own activation. Windows restores its PC, stack
 * pointer, nonvolatile GPRs and XMM registers via RtlRestoreContext. */
#if defined(__GNUC__) || defined(__clang__)
NTSYSAPI VOID NTAPI RtlCaptureContext(PCONTEXT regs) __attribute__((returns_twice));
#endif
#define kovar_trap_save_regs(regs) RtlCaptureContext(regs)
#else
typedef struct {
    kovar_coro_ctx_t ctx;
#if defined(__x86_64__)
    uintptr_t pc;
    uint32_t mxcsr;
    uint16_t x87_control;
#else
    uint64_t fpcr;
    uint64_t fpsr;
#endif
} kovar_trap_regs_t;

__attribute__((returns_twice)) int kovar_trap_save_regs(kovar_trap_regs_t* regs);
#endif
#if defined(__cplusplus)
[[noreturn]]
#else
_Noreturn
#endif
void kovar_trap_restore_regs(kovar_trap_regs_t* regs);
void kovar_trap_capture_pcs(kovar_trap_info_t* info, uintptr_t fp, uintptr_t pc);
bool kovar_rt_record_fatal_trap(const char* kind, const kovar_trap_info_t* info,
                              uint64_t domain_id, uint64_t task_id);

/* The scope stacks are embedded in the execution record, so this is an O(1)
 * pointer derivation with no registry lookup or lock. */
kovar_scope_stacks_t* kovar_carrier_scopes(kovar_exec_rec_t* rec);
/* Manual releases can detach a live entry below another scope kind. */
bool kovar_cleanup_try_remove(kovar_cleanup_node_t* node);
void kovar_cleanup_remove(kovar_cleanup_node_t* node);
bool kovar_trap_policy_active(void);
bool kovar_trap_unwinding(void);
kovar_isolation_state_t* kovar_carrier_isolation(kovar_exec_rec_t* rec);

/* Diagnostic count of oversized allocations still owned by the global pool. */
size_t kovar_global_chunk_pool_large_count(void);

/* Scoped allocations shared by byte buffers and typed buffers. `arena` is
 * either a real kovar_chunk_mgr_t* or a tagged custom MemManager handle. The
 * custom path requests `align` directly; the chunk path provides the same
 * alignment via a 16-byte-aligned byte span. Returns NULL on exhaustion. */
void* kovar_mem_scoped_alloc(void* arena, size_t size, size_t align);
void* kovar_chunk_mgr_alloc_aligned(kovar_chunk_mgr_t* mgr, size_t size, size_t align);

void kovar_trap(const char* msg);

/* Terminal runtime faults that must bypass user trap handlers. */
void kovar_rt_fatal_trap(const char* msg);

/* Legacy rt_sync.h owns the unprefixed node/queue names and layouts.
 * Resource predicates and membership share the resource lock. Acquire it
 * before an op gate, order two distinct op gates by address, and reject a
 * two-arm rendezvous on the same op. Publish results before unlocking. Retain
 * a notification under the op gate and fire it after releasing both locks.
 * Before destroying a stack op, unlink every arm and drain any callbacks
 * that can still access the op or its nodes. */
typedef enum {
    KOVAR_WAIT_PENDING = 0,
    KOVAR_WAIT_COMPLETED,
    KOVAR_WAIT_CANCELED,
    KOVAR_WAIT_TIMED_OUT,
    KOVAR_WAIT_CLOSED,
} kovar_wait_outcome_t;

#define KOVAR_WAIT_NO_ARM SIZE_MAX

typedef struct kovar_wait_op {
    kovar_wait_gate_t gate;
    kovar_wait_outcome_t outcome;
    size_t winning_arm;
    uintptr_t result;
    kovar_carrier_waker_t waker;
    /* Engine-private back pointer for wait-op users (rt_sync stores its
     * request there instead of relying on strict-aliasing tricks). */
    void* user;
} kovar_wait_op_t;

typedef struct kovar_carrier_wait_queue kovar_carrier_wait_queue_t;
typedef struct kovar_carrier_wait_node {
    struct kovar_carrier_wait_node* prev;
    struct kovar_carrier_wait_node* next;
    kovar_carrier_wait_queue_t* queue;
    kovar_wait_op_t* op;
    size_t arm_index;
    /* Engine-private owner of the node. Queues only carry nodes, so this
     * recovers the enclosing waiter from a foreign thread. */
    void* owner_ctx;
    /* Published by the thread that unlinks the node, after it has finished
     * accessing every field of the node and its waiter. */
    kovar_wait_done_t done;
} kovar_carrier_wait_node_t;

struct kovar_carrier_wait_queue {
    kovar_carrier_wait_node_t* head;
    kovar_carrier_wait_node_t* tail;
    size_t count;
};

bool kovar_wait_op_init(kovar_wait_op_t* op);
void kovar_wait_op_destroy(kovar_wait_op_t* op);
kovar_wait_outcome_t kovar_wait_op_park(kovar_wait_op_t* op, uint64_t deadline_ns);
kovar_wait_outcome_t kovar_wait_op_park_uninterruptible(kovar_wait_op_t* op);
/* Called with op->gate held. On success the caller owns the returned
 * notification and must wake and release it after dropping its locks. */
kovar_carrier_waker_t kovar_wait_op_claim_locked(kovar_wait_op_t* op, kovar_wait_outcome_t outcome,
                                               size_t arm_index, uintptr_t result);
bool kovar_wait_op_try_complete(kovar_wait_op_t* op, kovar_wait_outcome_t outcome,
                               size_t arm_index, uintptr_t result);
void kovar_carrier_wait_queue_init(kovar_carrier_wait_queue_t* queue);
void kovar_carrier_wait_queue_push(kovar_carrier_wait_queue_t* queue, kovar_carrier_wait_node_t* node);
bool kovar_carrier_wait_queue_remove(kovar_carrier_wait_queue_t* queue, kovar_carrier_wait_node_t* node);

/* Engine-private stack leases. The pool can be destroyed after all live
 * leases have returned. A null pool requests an uncached lease. */
#define KOVAR_STACK_RECLAIM_DISABLED SIZE_MAX
typedef struct kovar_stack kovar_stack_t;
#if defined(__cplusplus)
typedef std::atomic<size_t> kovar_stack_counter_t;
#else
typedef _Atomic size_t kovar_stack_counter_t;
#endif
typedef struct {
    kovar_os_mutex_t gate;
    kovar_exec_rec_t* head;
} kovar_exec_cache_t;
#define KOVAR_EXEC_CACHE_CAPACITY 16

typedef struct kovar_stack_pool {
    kovar_os_mutex_t gate;
    kovar_stack_t* head;
    kovar_coro_slab_pool_t* slab;
    size_t cached;
    size_t capacity;
    size_t reclaim_watermark;
    kovar_stack_stats_t stats;
    kovar_stack_counter_t carrier_cached;
    kovar_stack_counter_t carrier_reused;
} kovar_stack_pool_t;

typedef struct {
    kovar_coro_t coro;
    void* sanitizer_fake_stack;
    void* stack_bottom;
    size_t stack_bytes;
    uintptr_t stack_limit;
    bool native_stack;
#if defined(_WIN32)
    fenv_t fp_env;
#else
    uint64_t fp_control;
    uint32_t fp_status;
#endif
} kovar_machine_ctx_t;

bool kovar_stack_pool_init(kovar_stack_pool_t* pool, size_t capacity, size_t reclaim_watermark);
size_t kovar_stack_slab_size(void);
kovar_coro_slab_stats_t kovar_stack_pool_slab_stats(kovar_stack_pool_t* pool);
void kovar_stack_pool_destroy(kovar_stack_pool_t* pool);
kovar_stack_stats_t kovar_stack_pool_stats(kovar_stack_pool_t* pool);
kovar_stack_t* kovar_stack_acquire(kovar_stack_pool_t* pool);
void kovar_stack_release(kovar_stack_pool_t* pool, kovar_stack_t* stack);
void kovar_stack_release_uncached(kovar_stack_pool_t* pool, kovar_stack_t* stack);
bool kovar_stack_can_cache_locally(const kovar_stack_pool_t* pool);
/* Reclaim the physical pages of every cached stack. */
size_t kovar_stack_pool_reclaim_all(kovar_stack_pool_t* pool);
/* Tier 2: evict physical pages strictly below the page containing SP. The
 * active page and everything above it are never touched. */
size_t kovar_stack_reclaim_below_sp(kovar_stack_t* stack, void* current_sp);
void* kovar_stack_usable_top(const kovar_stack_t* stack);
void* kovar_stack_usable_low(const kovar_stack_t* stack);
void* kovar_stack_sp(const kovar_machine_ctx_t* ctx);
/* Remember the freeze/thaw telemetry in the owning pool. */
void kovar_stack_pool_note_freeze(kovar_stack_pool_t* pool, size_t bytes);
void kovar_stack_pool_note_thaw(kovar_stack_pool_t* pool, size_t bytes);
void kovar_stack_pool_note_pin_promotion(kovar_stack_pool_t* pool);
void kovar_stack_pool_note_reclaim(kovar_stack_pool_t* pool, size_t pages);
void kovar_stack_prepare(kovar_stack_t* stack, kovar_machine_ctx_t* ctx);
/* Rebind a machine context to a stack without resetting its saved registers. */
void kovar_stack_attach(kovar_stack_t* stack, kovar_machine_ctx_t* ctx);
bool kovar_stack_enter_thread(kovar_machine_ctx_t* ctx, bool* converted);
void kovar_stack_leave_thread(bool converted);
void kovar_stack_switch(kovar_machine_ctx_t* from, kovar_machine_ctx_t* to, bool exiting);
void kovar_stack_first_entry(kovar_machine_ctx_t* ctx);
void kovar_carrier_copy_stack_bounds(kovar_machine_ctx_t* ctx);
bool kovar_carrier_on_coro_stack(void);
void* kovar_carrier_call_on_native_stack(void* (*fn)(void*), void* arg);
void kovar_exec_entry(void);
void kovar_carrier_yield(void);

/* Engine-private timer queue. The caller serializes queue access. A popped
 * target carries the queue's reference until kovar_deadline_deliver(). The
 * scheduler never holds its gate while delivering the expired notification. */
typedef struct {
    kovar_wake_target_t* head;
} kovar_deadline_queue_t;

void kovar_deadline_insert(kovar_deadline_queue_t* queue, kovar_wake_target_t* target, uint64_t deadline_ns);
bool kovar_deadline_remove(kovar_deadline_queue_t* queue, kovar_wake_target_t* target);
uint64_t kovar_deadline_next(const kovar_deadline_queue_t* queue);
kovar_wake_target_t* kovar_deadline_pop(kovar_deadline_queue_t* queue, uint64_t now_ns);
void kovar_deadline_deliver(kovar_wake_target_t* target);

typedef struct {
    /* Only called once per READY transition, after releasing the carrier
     * gate. Publish before notifying workers. May run on a foreign thread. */
    void (*ready)(void* owner, kovar_exec_rec_t* rec);
    /* Called with the carrier gate held. Scheduler gate must never nest
     * outside the carrier gate. */
    void (*deadline_add)(void* owner, kovar_wake_target_t* target, uint64_t deadline_ns);
    void (*deadline_remove)(void* owner, kovar_wake_target_t* target);
} kovar_exec_scheduler_ops_t;

/* Coalesce ready work from a batch of native reactor notifications. End the
 * batch before invoking any callback that can wait on the published work. */
void kovar_sched_wake_batch_begin(void);
void kovar_sched_wake_batch_end(void);


kovar_exec_rec_t* kovar_exec_create(kovar_coro_fn_t fn, void* arg, kovar_stack_pool_t* pool,
                                        kovar_exec_cache_t* cache);
/* Called after terminal dispatch has returned to the scheduler. Cache access is
 * carrier-local, except that idle-stack reclaim may detach the list. */
bool kovar_exec_cache_init(kovar_exec_cache_t* cache);
void kovar_exec_cache_destroy(kovar_exec_cache_t* cache);
void kovar_exec_recycle(kovar_exec_rec_t* rec, kovar_exec_cache_t* cache);
size_t kovar_exec_cache_clear(kovar_exec_cache_t* cache);
/* Spawn path for freeze mode: no stack is acquired until the first dispatch. */
kovar_exec_rec_t* kovar_exec_create_deferred(kovar_coro_fn_t fn, void* arg, kovar_stack_pool_t* pool);
void kovar_exec_attach(kovar_exec_rec_t* rec, void* owner, const kovar_exec_scheduler_ops_t* ops);
/* Tier 3 bindings. `home` is the owning worker or local scheduler; the flag
 * distinguishes a worker home from the local scheduler home. */
void kovar_exec_bind_shared(kovar_exec_rec_t* rec, kovar_stack_t* stack, void* home, bool worker_home);
bool kovar_exec_is_frozen(const kovar_exec_rec_t* rec);
bool kovar_exec_thaw(kovar_exec_rec_t* rec, kovar_stack_t* stack);
void kovar_exec_promote(kovar_exec_rec_t* rec);
bool kovar_exec_on_shared_stack(const kovar_exec_rec_t* rec);
int32_t kovar_exec_freeze_pin_depth(const kovar_exec_rec_t* rec);
void* kovar_exec_home(const kovar_exec_rec_t* rec);
bool kovar_exec_home_is_worker(const kovar_exec_rec_t* rec);
bool kovar_exec_freezable(const kovar_exec_rec_t* rec);
kovar_stack_t* kovar_exec_stack(const kovar_exec_rec_t* rec);
/* Tier 3 pin hooks: keep a task on its fixed-VA stack while stack pointers
 * may be observed by an external thread. */
void kovar_coro_pin_freeze(void);
void kovar_coro_unpin_freeze(void);
/* Tier 4 helpers: engine-resident wait state for stackless interop. */
kovar_wait_op_t* kovar_carrier_acquire_wait_op(bool* is_inline);
void kovar_carrier_release_wait_op(kovar_wait_op_t* op, bool is_inline);
kovar_carrier_wait_node_t* kovar_carrier_inline_wait_node(void);
bool kovar_carrier_is_coroutine(void);
/* True only when the current task was spawned into freeze mode, so callers
 * can keep the ordinary stack-resident wait path at zero extra allocation. */
bool kovar_carrier_may_freeze(void);
kovar_coro_t* kovar_exec_legacy_coro(kovar_exec_rec_t* rec);
kovar_exec_rec_t* kovar_exec_from_legacy_coro(kovar_coro_t* coro);
/* Returns true when the task has terminated, granting permission to dispose.
 * On a nonterminal return another worker may already have acquired the stack. */
bool kovar_exec_dispatch(kovar_exec_rec_t* rec, kovar_machine_ctx_t* scheduler);
kovar_exec_rec_t* kovar_exec_create_thread(kovar_coro_fn_t fn, void* arg);
void kovar_exec_run_thread(kovar_exec_rec_t* rec);
void kovar_exec_dispose(kovar_exec_rec_t* rec);

typedef enum {
    KOVAR_CHAOS_SEED = 16,
    KOVAR_CHAOS_SPAWN,
    KOVAR_CHAOS_READY,
    KOVAR_CHAOS_DISPATCH,
    KOVAR_CHAOS_SUSPEND,
    KOVAR_CHAOS_COMPLETE,
    KOVAR_CHAOS_QUEUE_JITTER,
    KOVAR_CHAOS_YIELD,
    KOVAR_CHAOS_CANCEL,
    KOVAR_CHAOS_QUOTA,
    KOVAR_CHAOS_BUDGET,
    KOVAR_CHAOS_LOCK,
} kovar_chaos_event_t;

void kovar_sim_chaos_trace(kovar_sim_chaos_t* chaos, uint64_t event, uint64_t subject, uint64_t detail);
bool kovar_sim_chaos_chance(kovar_sim_chaos_t* chaos, uint32_t ppm);

/* Dispatch observations for deterministic race tests. Callbacks run with no
 * carrier locks held. AFTER_RETURN runs on the scheduler with its frame bound.
 * Only a running task may install or clear its own observer. */
typedef enum {
    KOVAR_SWITCH_BEFORE_PARK,
    KOVAR_SWITCH_AFTER_RETURN,
} kovar_switch_stage_t;

typedef void (*kovar_switch_observer_t)(void* arg, kovar_switch_stage_t stage);
void kovar_carrier_set_switch_observer(kovar_switch_observer_t observer, void* arg);
kovar_carrier_phase_t kovar_carrier_waker_phase(kovar_carrier_waker_t waker);

#ifdef __cplusplus
}
#endif
