#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kovar/runtime/rt_sync.h"

#include "kovar/runtime/rt_obs_stub.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KOVAR_CORO_STACK_SIZE (512ULL * 1024ULL)
#define KOVAR_CORO_GUARD_SIZE 4096ULL
#define KOVAR_CORO_SLAB_SIZE (4ULL * 1024ULL * 1024ULL)
#define KOVAR_CORO_SLAB_SMALL_STACK_SIZE (16ULL * 1024ULL)
#define KOVAR_CORO_SLAB_DEFAULT_STACK_SIZE (32ULL * 1024ULL)

/* Select 16 KiB or 32 KiB for newly created schedulers and legacy task
 * batches. Zero restores the environment default (KOVAR_STACK_SLAB=1
 * selects 32 KiB). Returns false for unsupported sizes or backends. */
bool kovar_coro_set_slab_stack_size(size_t bytes);

/* The bound is zero on a native stack or an OS-managed fiber. Call the
 * prologue check before allocating or touching a frame on a coroutine stack. */
uintptr_t kovar_coro_current_stack_limit(void);
void kovar_coro_stack_check(size_t frame_bytes);

/* Run a synchronous C callback on this thread's native stack. The callback
 * must return normally and may call systemstack recursively. It may not
 * suspend the requesting coroutine or unwind across the call boundary. */
void* kovar_systemstack_call(void* (*fn)(void*), void* arg);

typedef struct kovar_coro_slab_pool kovar_coro_slab_pool_t;
typedef struct {
    size_t stack_size;
    size_t slab_count;
    size_t vma_count;       /* Slab mappings owned by this pool. The OS may merge adjacent VMAs. */
    size_t active_stacks;
    size_t idle_slabs;
    uint64_t reclaimed_slabs;
} kovar_coro_slab_stats_t;

typedef enum {
    KOVAR_CONC_LOCAL = 0,
    KOVAR_CONC_ISOLATED = 1,
    KOVAR_CONC_SHARED_SYNC = 2,
} kovar_conc_mode_t;

typedef enum {
    KOVAR_SPAWN_OK = 0,
    KOVAR_SPAWN_OVERLOADED = 1,
    KOVAR_SPAWN_SHUTTING_DOWN = 2,
} kovar_spawn_err_t;

typedef void (*kovar_coro_fn_t)(void* arg);

typedef struct kovar_coro_ctx {
#if defined(_WIN32)
    void* fiber;
#elif defined(__aarch64__) || defined(__arm64__)
    void* x19;
    void* x20;
    void* x21;
    void* x22;
    void* x23;
    void* x24;
    void* x25;
    void* x26;
    void* x27;
    void* x28;
    void* fp;
    void* lr;
    void* sp;
    uint64_t d8;
    uint64_t d9;
    uint64_t d10;
    uint64_t d11;
    uint64_t d12;
    uint64_t d13;
    uint64_t d14;
    uint64_t d15;
#else
    void* rsp;
    void* rbx;
    void* rbp;
    void* r12;
    void* r13;
    void* r14;
    void* r15;
#endif
} kovar_coro_ctx_t;

typedef struct kovar_coro {
    kovar_coro_ctx_t ctx;
    void* stack_base;      // mmap base (first 4KB is PROT_NONE guard page)
    size_t stack_size;
    kovar_coro_fn_t fn;
    void* arg;
    bool finished;
} kovar_coro_t;

typedef struct {
    kovar_conc_mode_t mode;
    size_t max_tasks;
    size_t active_tasks;
    bool shutting_down;
    kovar_coro_t* queue[256];
    size_t q_head;
    size_t q_tail;
    size_t q_count;
    struct kovar_stack_pool* stack_pool;
} kovar_task_mgr_t;

void kovar_task_mgr_init(kovar_task_mgr_t* mgr, kovar_conc_mode_t mode, size_t max_tasks);
kovar_spawn_err_t kovar_task_mgr_spawn(kovar_task_mgr_t* mgr, kovar_coro_fn_t fn, void* arg);
void kovar_task_mgr_run_all(kovar_task_mgr_t* mgr);
void kovar_task_mgr_shutdown(kovar_task_mgr_t* mgr);
void kovar_coro_yield(void);

// Bounded Channel[i64]
typedef struct {
    int64_t* buf;
    size_t cap;
    size_t head;
    size_t tail;
    size_t count;
} kovar_chan_i64_t;

void kovar_chan_i64_init(kovar_chan_i64_t* ch, size_t cap);
void kovar_chan_i64_free(kovar_chan_i64_t* ch);
bool kovar_chan_i64_try_send(kovar_chan_i64_t* ch, int64_t val);
bool kovar_chan_i64_try_recv(kovar_chan_i64_t* ch, int64_t* out);


// TaskStats observability snapshot
typedef struct {
    uint64_t spawned_total;
    uint64_t completed_total;
    size_t active_tasks;
    uint64_t steal_count;
} kovar_task_stats_t;

kovar_task_stats_t kovar_task_mgr_stats(const kovar_task_mgr_t* mgr);

/* The legacy rt_sync.h waker has a separate callback-based representation.
 * A carrier waker owns a reference to one wait episode. Retain before copying
 * it to another owner. Disarm on the waiting execution, then release the
 * caller's reference. Foreign owners may wake and release it even after exit. */
typedef struct kovar_wake_target kovar_wake_target_t;
typedef struct kovar_carrier_wake_ops kovar_wake_ops_t;
typedef struct {
    kovar_wake_target_t* target;
    const kovar_wake_ops_t* ops;
} kovar_carrier_waker_t;

kovar_carrier_waker_t kovar_coro_arm_waker(void);
bool kovar_coro_park_with_waker(kovar_carrier_waker_t waker, uint64_t deadline_ns);
void kovar_coro_disarm_waker(kovar_carrier_waker_t waker);
void kovar_waker_retain(kovar_carrier_waker_t waker);
void kovar_waker_release(kovar_carrier_waker_t waker);
void kovar_waker_wake(kovar_carrier_waker_t waker);

typedef struct kovar_exec_rec kovar_exec_rec_t;

/* The borrowed current execution is NULL on a raw OS thread. Callers that
 * cancel from another thread must keep the execution alive until the call
 * returns. Cancellation is permanent and wakes interruptible waits. */
kovar_exec_rec_t* kovar_task_current_exec(void);
bool kovar_task_is_canceled(void);
void kovar_task_cancel_current(void);
void kovar_task_cancel_exec(kovar_exec_rec_t* exec);

/* The timeout is relative. Nested shields can only shorten the deadline.
 * Leave in LIFO order using the value returned by enter. */
uint64_t kovar_cancel_shield_enter(uint64_t timeout_ns);
void kovar_cancel_shield_leave(uint64_t prev_deadline_ns);

/* The caller must retire its wait registration before releasing its storage
 * after a false return. Use the transport park for mandatory drains. */
bool kovar_coro_park_interruptible(kovar_carrier_waker_t waker, uint64_t deadline_ns);

typedef struct {
    uint64_t total_allocated;   /* Cumulative mappings or Fiber handles created. */
    uint64_t pool_reused;
    size_t live_stacks;        /* Checked out by active tasks, including parked tasks. */
    size_t cached_stacks;
    /* Tier 2 below-SP physical-page reclaim. */
    uint64_t reclaimed_pages;
    /* Tier 3 home-worker fixed-VA stack freeze/thaw. */
    uint64_t freeze_count;
    uint64_t thaw_count;
    size_t frozen_live;
    size_t frozen_bytes_live;
    size_t frozen_bytes_peak;
    uint64_t pin_promotions;
} kovar_stack_stats_t;

typedef struct kovar_ws_sched kovar_ws_sched_t;
typedef struct kovar_local_sched kovar_local_sched_t;
typedef struct kovar_os_sched kovar_os_sched_t;

#define KOVAR_OBS_CURSOR_SLOTS 64u
#define KOVAR_OBS_ASYNC_SITES 4u

enum {
    KOVAR_OBS_ENTITY_TASK = 1,
    KOVAR_OBS_WAIT_READY = 0,
    KOVAR_OBS_WAIT_RUNNING = 1,
    KOVAR_OBS_WAIT_PARKED = 2,
    KOVAR_OBS_WAIT_LOCK = 3,
    KOVAR_OBS_WAIT_IO = 4,
    KOVAR_OBS_WAIT_TASK = 5,
};

typedef struct kovar_sched_obs_worker kovar_sched_obs_worker_t;
typedef struct {
    uint64_t running_since_mono_ns;
    uint32_t last_site_id;
    uint32_t ack_epoch;
    bool in_systemstack;
    bool stale;
    uint64_t missed_slots; /* Cumulative task registrations missed on this shard. */
} kovar_sched_obs_summary_t;

typedef struct {
    uint32_t epoch;
    uint32_t slots_scanned;
    size_t count;
    bool complete;
} kovar_sched_obs_page_t;

/* Scheduler lifetime rules also apply to these handles. One control reader
 * per worker. Epochs increase strictly, with zero reserved for disabled.
 * Start a new query only after the old one is complete or abandoned. */
kovar_sched_obs_worker_t* kovar_ws_sched_obs_worker(kovar_ws_sched_t* sched, size_t index);
kovar_sched_obs_worker_t* kovar_local_sched_obs_worker(kovar_local_sched_t* sched);
bool kovar_ws_sched_obs_query(kovar_ws_sched_t* sched, uint32_t epoch);
bool kovar_local_sched_obs_query(kovar_local_sched_t* sched, uint32_t epoch);
kovar_sched_obs_summary_t kovar_sched_obs_summary(const kovar_sched_obs_worker_t* worker,
                                               uint32_t epoch, uint64_t deadline_ns,
                                               uint64_t now_ns);
/* Owner scheduler boundary only. Epoch zero in the result means no work
 * was done. A continuation is implicit in the worker's cursor. */
kovar_sched_obs_page_t kovar_sched_obs_cursor_tick(kovar_sched_obs_worker_t* worker,
                                                size_t max_slots, kovar_obs_entity_snap_t* out,
                                                size_t out_cap);
/* Copies the published page into caller storage. An undersized buffer leaves
 * the page published. A drained page lets the worker scan its next batch. */
bool kovar_sched_obs_poll(kovar_sched_obs_worker_t* worker, kovar_sched_obs_page_t* page,
                         kovar_obs_entity_snap_t* out, size_t out_cap);
/* kovar_obs_config_t.snapshot adapter. The context is a kovar_ws_sched_t*. */
kovar_obs_status_t kovar_ws_sched_obs_snapshot(void* ctx, uint16_t opcode, uint64_t entity_or_tag,
    uint32_t generation, const uint8_t build_id[KOVAR_OBS_BUILD_ID_BYTES], uint8_t* out, uint32_t* length);

struct kovar_async_frame_hdr;
/* Current task only. The frame chain must be alive on this thread for this
 * call. Only suspend_point values are retained, including across freeze. */
void kovar_sched_obs_note_wait(uint16_t wait_kind, uint64_t wait_target_id,
                              uint32_t wait_target_gen, uint32_t last_site_id,
                              uint64_t request_tag, const struct kovar_async_frame_hdr* frame);
/* Bracket a native-stack callback using this wrapper when publishing
 * systemstack activity for stalled-worker reports. */
void* kovar_sched_obs_systemstack_call(void* (*fn)(void*), void* arg);

typedef struct {
    uint64_t dispatch_count;
    uint64_t idle_wait_count;
    bool sleeping;
} kovar_ws_worker_stats_t;

/* Zero max_tasks means unlimited. Zero num_workers selects the host default
 * (at least two). Waits use an absolute monotonic deadline, or zero to wait
 * indefinitely. Active tasks include parked tasks. A worker cannot wait for
 * its own manager to drain. Destruction closes admission and drains; owners
 * must serialize destruction with external API calls, including other waits.
 * Retained wakers can still deliver wakes while destruction drains tasks. */
kovar_ws_sched_t* kovar_ws_sched_create(size_t num_workers, size_t max_tasks);
kovar_spawn_err_t kovar_ws_sched_spawn(kovar_ws_sched_t* sched, kovar_coro_fn_t fn, void* arg);
bool kovar_ws_sched_wait_idle(kovar_ws_sched_t* sched, uint64_t deadline_ns);
void kovar_ws_sched_destroy(kovar_ws_sched_t* sched);
kovar_task_stats_t kovar_ws_sched_stats(kovar_ws_sched_t* sched);
kovar_stack_stats_t kovar_ws_sched_stack_stats(kovar_ws_sched_t* sched);
kovar_coro_slab_stats_t kovar_ws_sched_slab_stats(kovar_ws_sched_t* sched);
size_t kovar_ws_sched_num_workers(const kovar_ws_sched_t* sched);
bool kovar_ws_sched_worker_stats(kovar_ws_sched_t* sched, size_t index, kovar_ws_worker_stats_t* out);
/* Tier 3 opt-in: a worker lazily reserves one fixed-VA execution stack and
 * freezes parked tasks' live slices into heap buffers so the stack can serve
 * the next task. The default is off, and the feature is disabled on fibers
 * and sanitizer builds. */
void kovar_ws_sched_set_freeze(kovar_ws_sched_t* sched, bool enabled);
/* Drop cached stack mappings and their physical pages. Returns the number of
 * cached stacks that were reclaimed. */
size_t kovar_ws_sched_reclaim_idle_stacks(kovar_ws_sched_t* sched);

/* Local tasks run only when the creating OS thread calls wait_idle or
 * destroy. Foreign threads may spawn and wake tasks. Only the owner can
 * call wait_idle or destroy, and neither may be called from one of its tasks. */
kovar_local_sched_t* kovar_local_sched_create(size_t max_tasks);
kovar_spawn_err_t kovar_local_sched_spawn(kovar_local_sched_t* sched, kovar_coro_fn_t fn, void* arg);
bool kovar_local_sched_wait_idle(kovar_local_sched_t* sched, uint64_t deadline_ns);
void kovar_local_sched_destroy(kovar_local_sched_t* sched);
kovar_task_stats_t kovar_local_sched_stats(kovar_local_sched_t* sched);
kovar_stack_stats_t kovar_local_sched_stack_stats(kovar_local_sched_t* sched);
kovar_coro_slab_stats_t kovar_local_sched_slab_stats(kovar_local_sched_t* sched);
size_t kovar_local_sched_reclaim_idle_stacks(kovar_local_sched_t* sched);
void kovar_local_sched_set_freeze(kovar_local_sched_t* sched, bool enabled);

kovar_os_sched_t* kovar_os_sched_create(size_t max_tasks);
kovar_spawn_err_t kovar_os_sched_spawn(kovar_os_sched_t* sched, kovar_coro_fn_t fn, void* arg);
bool kovar_os_sched_wait_idle(kovar_os_sched_t* sched, uint64_t deadline_ns);
void kovar_os_sched_destroy(kovar_os_sched_t* sched);
kovar_task_stats_t kovar_os_sched_stats(kovar_os_sched_t* sched);

// Atomic[i64] with explicit memory ordering
typedef enum {
    KOVAR_MEM_RELAXED = 0,
    KOVAR_MEM_ACQUIRE = 1,
    KOVAR_MEM_RELEASE = 2,
    KOVAR_MEM_ACQ_REL = 3,
    KOVAR_MEM_SEQ_CST = 4,
} kovar_mem_order_t;

typedef struct {
    int64_t value;
} kovar_atomic_i64_t;

int64_t kovar_atomic_i64_load(const kovar_atomic_i64_t* a, kovar_mem_order_t order);
void kovar_atomic_i64_store(kovar_atomic_i64_t* a, int64_t val, kovar_mem_order_t order);
int64_t kovar_atomic_i64_fetch_add(kovar_atomic_i64_t* a, int64_t delta, kovar_mem_order_t order);
bool kovar_atomic_i64_cas(kovar_atomic_i64_t* a, int64_t* expected, int64_t desired, kovar_mem_order_t order);

#ifdef __cplusplus
}
#endif
