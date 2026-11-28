#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
#include <atomic>
extern "C" {
#else
#include <stdatomic.h>
#endif

typedef enum {
    KOVAR_TRAP_ISOLATE_TASK = 0,
    KOVAR_TRAP_POISON_AND_ABORT = 1,
} kovar_trap_action_t;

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
    KOVAR_SLOT_DOMAIN,
    KOVAR_SLOT_SCOPED,
} kovar_slot_kind_t;

typedef enum {
    KOVAR_SCOPED_SLOT_CAPABILITY,
    KOVAR_SCOPED_SLOT_NET_EGRESS,
} kovar_scoped_slot_id_t;

typedef struct kovar_scoped_slot {
    kovar_cleanup_node_t cleanup;
    kovar_scoped_slot_id_t id;
    const void* value;
    void (*dispose)(struct kovar_scoped_slot*);
} kovar_scoped_slot_t;

/* A scoped binding follows the execution and is detached on unwind. The
 * storage and value must stay live until the binding is popped or unwound. */
void kovar_scoped_slot_push(kovar_scoped_slot_t* slot, kovar_scoped_slot_id_t id,
                           const void* value, void (*dispose)(kovar_scoped_slot_t*));
void kovar_scoped_slot_pop(kovar_scoped_slot_t* slot);
const void* kovar_scoped_slot_current(kovar_scoped_slot_id_t id);

enum {
    KOVAR_CAP_FS_READ             = 1u << 0,
    KOVAR_CAP_FS_WRITE            = 1u << 1,
    KOVAR_CAP_NET_EGRESS          = 1u << 2,
    KOVAR_CAP_NET_LISTEN          = 1u << 3,
    KOVAR_CAP_SPAWN               = 1u << 4,
    KOVAR_CAP_CLOCK               = 1u << 5,
    KOVAR_CAP_ENV                 = 1u << 6,
    KOVAR_CAP_UNRESTRICTED_EGRESS = 1u << 7,
};

typedef struct {
    uint64_t mask;
} kovar_attenuation_cap_t;

#ifdef __cplusplus
static_assert(sizeof(kovar_attenuation_cap_t) == 8, "kovar_attenuation_cap_t must be 8 bytes");
#else
_Static_assert(sizeof(kovar_attenuation_cap_t) == 8, "kovar_attenuation_cap_t must be 8 bytes");
#endif

typedef struct {
    kovar_scoped_slot_t slot;
    kovar_attenuation_cap_t effective;
    kovar_attenuation_cap_t previous;
} kovar_cap_scope_t;

kovar_attenuation_cap_t kovar_cap_current(void);
kovar_attenuation_cap_t kovar_cap_intersect(kovar_attenuation_cap_t captured, kovar_attenuation_cap_t caller);
/* Capture at closure/spawn creation and push at entry. The snapshot retains
 * egress only if the current scope has unrestricted egress. */
kovar_attenuation_cap_t kovar_cap_snapshot(void);
/* Caller-owned storage allows stack binding with zero allocations. */
void kovar_cap_scope_push(kovar_cap_scope_t* scope, kovar_attenuation_cap_t captured);
void kovar_cap_scope_pop(kovar_cap_scope_t* scope);
/* The returned token must be passed to the matching LIFO pop. */
kovar_attenuation_cap_t kovar_cap_push_attenuated(kovar_attenuation_cap_t cap);
void kovar_cap_pop(kovar_attenuation_cap_t prev);
bool kovar_cap_require(uint64_t bit);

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

typedef struct {
    kovar_trap_kind_t kind;
    const char* message;
    uintptr_t pcs[8];
    uint32_t pc_count;
    bool holding_shared_lock;
} kovar_trap_info_t;

typedef enum {
    KOVAR_TRAP_DECISION_ISOLATE_TASK = 0,
    KOVAR_TRAP_DECISION_ABORT_PROCESS = 1,
    KOVAR_TRAP_DECISION_POISON_AND_ABORT = 2,
} kovar_trap_decision_t;

typedef kovar_trap_decision_t (*kovar_trap_decide_fn)(void* ctx, const kovar_trap_info_t* info,
                                                   bool holding_shared_lock);

typedef struct kovar_evidence_frame {
    struct kovar_evidence_frame* prev;
    void* payload;
} kovar_evidence_frame_t;

#if defined(__cplusplus)
static_assert(sizeof(kovar_evidence_frame_t) == 16, "evidence frame ABI");
#else
_Static_assert(sizeof(kovar_evidence_frame_t) == 16, "evidence frame ABI");
#endif

typedef struct {
    kovar_trap_decide_fn decide;
    void* ctx;
} kovar_error_manager_t;

typedef struct {
    uint64_t type_id;
    const void* value;
} kovar_ctx_evidence_t;

/* The frame, cleanup node, and any referenced payload must outlive the
 * binding. Pop or unwind the frame before leaving its stack scope. */
void kovar_evidence_mem_push(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup, void* mgr);
void kovar_evidence_mem_pop(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup);
void kovar_evidence_err_push(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup,
                            kovar_error_manager_t* mgr);
void kovar_evidence_err_pop(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup);
void kovar_evidence_task_push(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup, void* mgr);
void kovar_evidence_task_pop(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup);
void* kovar_evidence_task_current(void);
void kovar_evidence_ctx_push(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup,
                            kovar_ctx_evidence_t* entry);
void kovar_evidence_ctx_pop(kovar_evidence_frame_t* frame, kovar_cleanup_node_t* cleanup);

typedef enum {
    KOVAR_SHUTDOWN_CLOSE_ADMISSION = 1,
    KOVAR_SHUTDOWN_CANCEL_DRAIN,
    KOVAR_SHUTDOWN_FLUSH_TRACE,
    KOVAR_SHUTDOWN_DESTROY_SERVICES,
    KOVAR_SHUTDOWN_DESTROY_ROOT_MEM,
} kovar_shutdown_phase_t;

typedef struct kovar_domain kovar_domain_t;
typedef void (*kovar_shutdown_fn)(kovar_domain_t*, kovar_shutdown_phase_t, void*);

typedef struct kovar_budget_ledger {
    struct kovar_budget_ledger* parent;
#ifdef __cplusplus
    std::atomic<int64_t> used;
    std::atomic<int64_t> direct_used;
#else
    _Atomic int64_t used;
    _Atomic int64_t direct_used;
#endif
    int64_t limit;
} kovar_budget_ledger_t;

/* Limits are nonnegative (INT64_MAX is unbounded). Initialize before sharing,
 * and keep the parent chain alive and immutable until all charges are released.
 * Reserve all ancestors or roll back. Release at the original charge ledger. */
void kovar_budget_ledger_init(kovar_budget_ledger_t* ledger, kovar_budget_ledger_t* parent, int64_t limit);
bool kovar_budget_ledger_try_charge(kovar_budget_ledger_t* ledger, int64_t bytes);
bool kovar_budget_ledger_release(kovar_budget_ledger_t* ledger, int64_t bytes);
int64_t kovar_budget_ledger_used(const kovar_budget_ledger_t* ledger);
/* Includes ancestor limits. Observations may include concurrent reservations. */
int64_t kovar_budget_ledger_remaining(const kovar_budget_ledger_t* ledger);

#define KOVAR_DOMAIN_MAX_SHUTDOWN_HOOKS 16

struct kovar_domain {
    uint64_t domain_id;
    uint64_t rng_seed;
    int64_t root_budget_bytes;
    int64_t used_budget_bytes;
    bool accepting_tasks;
    int shutdown_phases[5];  // Completed phases, in execution order.
    int shutdown_count;
    /* Runtime-private shutdown bookkeeping and callbacks. */
    bool shutdown_gate;    // Reserved for ABI compatibility.
    uint32_t budget_users;
    size_t shutdown_hook_count;
    struct {
        kovar_shutdown_phase_t phase;
        kovar_shutdown_fn fn;
        void* ctx;
    } shutdown_hooks[KOVAR_DOMAIN_MAX_SHUTDOWN_HOOKS];
    /* DomainSlot set at boot, shared by executions in this domain. */
    kovar_attenuation_cap_t capability_ceiling;
    kovar_budget_ledger_t budget_ledger;
};

typedef struct {
    kovar_domain_t* domain;
    int64_t deadline_ns;     // 0 = no deadline; monotonically tightened
    int64_t budget_limit;
    int64_t budget_used;
    uint64_t trace_span_id;
    bool budget_gate;       // Reserved for ABI compatibility.
    kovar_budget_ledger_t budget_ledger;
} kovar_task_scope_t;

void kovar_domain_boot(kovar_domain_t* dom, uint64_t domain_id, int64_t budget_bytes, uint64_t rng_seed);
void kovar_domain_boot_with_cap(kovar_domain_t* dom, uint64_t domain_id, int64_t budget_bytes,
                               uint64_t rng_seed, kovar_attenuation_cap_t ceiling);
/* Register before shutdown. Hooks in a phase run in registration order. The
 * first shutdown caller executes the hooks. Reentrant calls return immediately. */
bool kovar_domain_on_shutdown(kovar_domain_t* dom, kovar_shutdown_phase_t phase,
                             kovar_shutdown_fn fn, void* ctx);
void kovar_domain_shutdown(kovar_domain_t* dom);
bool kovar_domain_accepts_tasks(const kovar_domain_t* dom);
int64_t kovar_domain_budget_used(const kovar_domain_t* dom);

void kovar_task_scope_init(kovar_task_scope_t* scope, kovar_domain_t* dom,
                          int64_t parent_deadline_ns, int64_t timeout_ns, int64_t budget_limit);
bool kovar_task_budget_charge(kovar_task_scope_t* scope, int64_t bytes);
/* Release bytes previously charged to this scope. */
bool kovar_task_budget_release(kovar_task_scope_t* scope, int64_t bytes);

typedef struct {
    char kind[48];
    char message[256];
    uint64_t domain_id;
    uint64_t thread_id;  /* OS thread identity when available. */
    uint64_t task_id;    /* Zero when no task ID is available. */
    uint64_t timestamp_ns;
    kovar_trap_kind_t trap_kind;
    uint32_t pc_count;   /* Zero for a message-only fatal record. */
    uintptr_t pcs[8];
    bool holding_shared_lock;
} kovar_fatal_packet_t;

/* First writer wins. Text is copied into bounded static storage. The returned
 * packet is immutable until reset, which requires all readers/writers to stop. */
bool kovar_rt_record_fatal_packet(const char* kind, const char* message,
                                 uint64_t domain_id, uint64_t task_id);
const kovar_fatal_packet_t* kovar_rt_get_fatal_packet(void);
/* The packet owner calls this after writing the diagnostic. */
void kovar_rt_mark_fatal_emitted(void);
/* Returns false on reentry by the owner or after the bounded wait expires. */
bool kovar_rt_wait_fatal_emitted(void);
void kovar_rt_reset_fatal_packet_for_test(void);

void kovar_rt_domain_boot(void);
void kovar_rt_domain_shutdown(void);
void kovar_ctx_push(uint64_t type_id, const void* ptr);
void kovar_ctx_pop(uint64_t type_id);
const void* kovar_ctx_get(uint64_t type_id);

void kovar_rt_enter_shared_write_lock(void);
void kovar_rt_exit_shared_write_lock(void);
kovar_trap_action_t kovar_rt_evaluate_trap(const char* kind, const char* msg);

/* ============================================================
 * ErrorManager trap isolation (`.IsolateTask` vs `.PoisonAndAbort`)
 * ============================================================ */

/* Consulted with the running task's shared-write-lock depth. Returning
 * KOVAR_TRAP_ISOLATE_TASK unwinds to the enclosing isolation boundary when the
 * task holds no shared write lock; the abort action is always fatal. */
typedef int64_t (*kovar_trap_handler_fn)(void* ctx, const char* kind, const char* msg,
                                        int64_t holding_shared_lock);
typedef int64_t (*kovar_isolated_fn)(void* arg);

/* Returns true and initializes result_out on success. On a recovered trap,
 * returns false and writes trap_out. Its message belongs to this execution
 * until the next trap or execution teardown. An active evidence policy takes
 * precedence over decide, which must not suspend. Outputs may be NULL. */
bool kovar_rt_isolate_call(kovar_isolated_fn fn, void* arg,
                          kovar_trap_decide_fn decide, void* decide_ctx,
                          int64_t* result_out, kovar_trap_info_t* trap_out);
void kovar_trap_with_kind(kovar_trap_kind_t kind, const char* msg);

/* Runs fn(arg) under an active ErrorManager trap boundary. If fn traps:
 * - on_trap (or the innermost kovar_err_mgr_push handler) decides the action.
 * - KOVAR_TRAP_ISOLATE_TASK with holding_lock == 0 unwinds cleanly, restores
 *   the coroutine/thread mem and ctx scope depths saved at entry, records the
 *   message for kovar_rt_last_trap_message(), and returns 0 with *trapped_out=1.
 * - KOVAR_TRAP_POISON_AND_ABORT or holding_lock > 0 records the fatal packet
 *   and exits 101.
 * Boundaries nest; the innermost one catches the trap. */
int64_t kovar_rt_trap_try_call(kovar_isolated_fn fn, void* arg,
                              kovar_trap_handler_fn on_trap, void* handler_ctx,
                              int64_t* trapped_out);
/* Thread/coroutine-local scoped ErrorManager push/pop for `with (err: ...)`.
 * Handlers installed here take precedence over the try_call handler. */
void kovar_err_mgr_push(kovar_trap_handler_fn on_trap, void* ctx);
void kovar_err_mgr_pop(void);
/* Message of the most recent isolated trap on this execution, or "". */
const char* kovar_rt_last_trap_message(void);
/* Number of live custom MemManager descriptors (diagnostics and leak tests). */
size_t kovar_custom_mem_mgr_live_count(void);

/* ============================================================
 * Custom MemManager hook ABI
 * ============================================================ */

typedef void* (*kovar_custom_alloc_fn)(void* state, int64_t size, int64_t align);
typedef void (*kovar_custom_destroy_fn)(void* state);
typedef int64_t (*kovar_custom_used_fn)(void* state);

/* Registers a user-owned MemManager and returns a tagged handle suitable for
 * kovar_mem_push / `with (mem: ...)`. The runtime never frees `state`; it calls
 * destroy_fn exactly once from kovar_custom_mem_mgr_destroy (or
 * kovar_arena_destroy on the handle). alloc_fn must return 16-byte-aligned
 * storage for `align == 16` and NULL when the quota is exhausted. */
int64_t kovar_custom_mem_mgr_create(void* state, kovar_custom_alloc_fn alloc_fn,
                                   kovar_custom_destroy_fn destroy_fn,
                                   kovar_custom_used_fn used_fn);
void kovar_custom_mem_mgr_destroy(int64_t handle);
int64_t kovar_custom_mem_mgr_used(int64_t handle);

#ifdef __cplusplus
}
#endif
