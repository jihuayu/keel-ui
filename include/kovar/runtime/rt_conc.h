#pragma once

#include "kovar/runtime/rt_alloc.h"
#include "kovar/runtime/rt_coro.h"
#include "kovar/runtime/rt_sync.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Hierarchical CancelState node embedded in TaskScope
#define KOVAR_CANCEL_MAX_CHILDREN 16

struct kovar_cancel_state {
    bool canceled;
    bool shielded;
    int64_t deadline_ns;
    struct kovar_cancel_state* parent;
    struct kovar_cancel_state* children[KOVAR_CANCEL_MAX_CHILDREN];
    size_t child_count;
    kovar_wait_queue_t waiters;
};

void kovar_cancel_init(kovar_cancel_state_t* cs, kovar_cancel_state_t* parent, int64_t deadline_ns);
void kovar_cancel_init_shielded(kovar_cancel_state_t* cs, int64_t own_deadline_ns);
void kovar_cancel_trigger(kovar_cancel_state_t* cs);
bool kovar_cancel_is_canceled(const kovar_cancel_state_t* cs);

/* A parent must outlive its descendants. A subscription may be notified by
 * any thread, including inline during subscribe if cancellation already won.
 * Returns NULL after inline notification or for a NULL state. Otherwise the
 * caller must unsubscribe before reclaiming the state or callback argument.
 * Callbacks must return promptly and must not park or unsubscribe.
 * An unshielded subscription created by a task also observes its sticky bit
 * and retains its execution until unsubscribe, which drains any in-flight callback. */
typedef struct kovar_cancel_subscription kovar_cancel_subscription_t;
typedef void (*kovar_cancel_notify_fn)(void* arg);
kovar_cancel_subscription_t* kovar_cancel_subscribe(kovar_cancel_state_t* cs,
                                                  kovar_cancel_notify_fn notify, void* arg);
void kovar_cancel_unsubscribe(kovar_cancel_subscription_t* subscription);

// Explicit CancelSource (token attaches to lexical tree; children cannot cancel parent)
typedef struct {
    kovar_cancel_state_t state;
} kovar_cancel_source_t;

void kovar_cancel_source_init(kovar_cancel_source_t* src);
void kovar_cancel_source_cancel(kovar_cancel_source_t* src);
kovar_cancel_state_t* kovar_cancel_source_token(kovar_cancel_source_t* src);

// Structured concurrency `task.scope` with immediate Fail-Fast cancellation broadcast
#define KOVAR_SCOPE_MAX_TASKS 32

typedef int (*kovar_scoped_task_fn)(kovar_cancel_state_t* cancel, void* arg, int64_t* result_out);

typedef struct {
    kovar_scoped_task_fn fn;
    void* arg;
    kovar_cancel_state_t cancel;
    int status;  // 0 = ok, >0 = business error, -1 = canceled
    int64_t result;
    bool finished;
} kovar_scoped_task_t;

typedef struct {
    kovar_cancel_state_t root_cancel;
    kovar_scoped_task_t tasks[KOVAR_SCOPE_MAX_TASKS];
    size_t task_count;
    int first_error;
    size_t error_count;
    bool fail_fast_triggered;
} kovar_task_scope_group_t;

/* Deadlines are absolute monotonic times. Zero leaves admission untimed
 * unless the parent has a deadline. */
void kovar_task_scope_group_init(kovar_task_scope_group_t* grp, kovar_cancel_state_t* parent, int64_t deadline_ns);
int kovar_task_scope_spawn(kovar_task_scope_group_t* grp, kovar_scoped_task_fn fn, void* arg);
int kovar_task_scope_join_all(kovar_task_scope_group_t* grp);
// task.race: runs branches; first winner cancels all siblings and returns winner index
int kovar_task_scope_race(kovar_task_scope_group_t* grp, size_t* winner_idx, int64_t* winner_val);

typedef struct kovar_vscope kovar_vscope_t;
/* The scheduler and parent token outlive the scope. A NULL parent inherits
 * the current task's token. The local scheduler must be running while
 * joining active children. A task on that same scheduler can join.
 * An expired deadline closes admission. If the deadline expires during a
 * join, the scope cancels its children and waits for all of them to exit. */
kovar_vscope_t* kovar_vscope_create_ws(kovar_ws_sched_t* sched, kovar_cancel_state_t* parent,
                                    int64_t deadline_ns);
kovar_vscope_t* kovar_vscope_create_local(kovar_local_sched_t* sched, kovar_cancel_state_t* parent,
                                       int64_t deadline_ns);
kovar_spawn_err_t kovar_vscope_spawn(kovar_vscope_t* scope, kovar_scoped_task_fn fn, void* arg);
kovar_cancel_state_t* kovar_cancel_current(void);
void kovar_vscope_cancel(kovar_vscope_t* scope);
/* Join closes admission and waits for all admitted children. Returns the
 * first positive child error, -1 on cancellation, or 0. Join and destroy
 * belong to the scope owner and cannot be called from an owned child. */
int kovar_vscope_join(kovar_vscope_t* scope);
/* Cancels and joins any remaining children. Serialize with other callers. */
void kovar_vscope_destroy(kovar_vscope_t* scope);

/* Lexical TaskScope. Keep the guard and child arguments live until leave or
 * unwind. A guarded child observes scope cancellation via its sticky bit.
 * Join may suspend and runs before unwinding to the enclosing scope. */
typedef struct {
    kovar_cleanup_node_t cleanup;
    kovar_vscope_t* scope;
    int result;
    bool pinned;
} kovar_task_scope_guard_t;

bool kovar_task_scope_guard_enter_ws(kovar_task_scope_guard_t* guard, kovar_ws_sched_t* sched,
                                    int64_t deadline_ns);
bool kovar_task_scope_guard_enter_local(kovar_task_scope_guard_t* guard, kovar_local_sched_t* sched,
                                       int64_t deadline_ns);
kovar_spawn_err_t kovar_task_scope_guard_spawn(kovar_task_scope_guard_t* guard,
                                             kovar_scoped_task_fn fn, void* arg);
int kovar_task_scope_guard_leave(kovar_task_scope_guard_t* guard, kovar_cleanup_reason_t reason);

// Supervisor: detached background task pool with backpressure & graceful shutdown
typedef struct {
    kovar_task_mgr_t mgr;
    kovar_cancel_state_t shutdown_cancel;
    size_t max_detached;
    size_t spawned_detached;
    bool stopping;
    uint64_t frozen_chunk_alerts;
} kovar_supervisor_t;

void kovar_supervisor_init(kovar_supervisor_t* sup, size_t max_detached);
kovar_spawn_err_t kovar_supervisor_spawn_detached(kovar_supervisor_t* sup, kovar_coro_fn_t fn, void* arg);
void kovar_supervisor_shutdown_and_drain(kovar_supervisor_t* sup, kovar_chunk_pool_t* pool, void* stuck_chunk);

typedef struct kovar_vsupervisor kovar_vsupervisor_t;
/* Adopted work is admitted immediately and gets an independent shutdown
 * token. The scheduler outlives the supervisor. A zero limit is unlimited. */
kovar_vsupervisor_t* kovar_vsupervisor_create_ws(kovar_ws_sched_t* sched, size_t max_detached);
kovar_vsupervisor_t* kovar_vsupervisor_create_local(kovar_local_sched_t* sched, size_t max_detached);
kovar_spawn_err_t kovar_vsupervisor_adopt(kovar_vsupervisor_t* supervisor,
                                       kovar_scoped_task_fn fn, void* arg);
/* Stop closes admission and requests cooperative cancellation. Drain also
 * waits for every adopted task to exit. The owner calls drain and destroy
 * outside adopted work, while the scheduler is running. */
void kovar_vsupervisor_stop(kovar_vsupervisor_t* supervisor);
void kovar_vsupervisor_drain(kovar_vsupervisor_t* supervisor);
/* Drains any remaining work. Serialize with other callers. */
void kovar_vsupervisor_destroy(kovar_vsupervisor_t* supervisor);

#ifdef __cplusplus
}
#endif
