#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "kovar/runtime/rt_core.h"

#if defined(__cplusplus)
#include <atomic>
#else
#include <stdatomic.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Cooperative shared locks. The exclusive owner owns the cleanup node until
 * release. A trap while held poisons and releases the lock before fatal exit. */
typedef struct {
#if defined(__cplusplus)
    std::atomic<int32_t> locked;
    std::atomic<bool> poisoned;
    std::atomic<bool> trap_on_poison;
#else
    _Atomic int32_t locked;
    _Atomic bool poisoned;
    _Atomic bool trap_on_poison;
#endif
    kovar_cleanup_node_t cleanup;
} kovar_mutex_t;

void kovar_mutex_init(kovar_mutex_t* m);
bool kovar_mutex_lock(kovar_mutex_t* m);
void kovar_mutex_unlock(kovar_mutex_t* m);
/* Explicit legacy poisoning still returns false on acquisition. */
void kovar_mutex_mark_poisoned(kovar_mutex_t* m);

typedef struct {
#if defined(__cplusplus)
    std::atomic<int32_t> state;
    std::atomic<bool> poisoned;
    std::atomic<bool> trap_on_poison;
#else
    _Atomic int32_t state;
    _Atomic bool poisoned;
    _Atomic bool trap_on_poison;
#endif
    kovar_cleanup_node_t cleanup;
} kovar_rwlock_t;

void kovar_rwlock_init(kovar_rwlock_t* rw);
bool kovar_rwlock_read_lock(kovar_rwlock_t* rw);
void kovar_rwlock_read_unlock(kovar_rwlock_t* rw);
bool kovar_rwlock_write_lock(kovar_rwlock_t* rw);
void kovar_rwlock_write_unlock(kovar_rwlock_t* rw);
void kovar_rwlock_mark_poisoned(kovar_rwlock_t* rw);

// Carrier-agnostic 2-word Waker + stack-intrusive WaitNode
typedef void (*kovar_wake_fn_t)(void* carrier_ctx);

/* Engine-private wait primitives, also available to stackless interop. */
typedef struct kovar_wait_op kovar_wait_op_t;
typedef struct kovar_carrier_wait_node kovar_carrier_wait_node_t;

typedef struct {
    void* carrier_ctx;
    kovar_wake_fn_t wake_fn;
} kovar_waker_t;

typedef struct kovar_wait_node {
    kovar_waker_t waker;
    uint64_t span_id;
    int64_t deadline_ns;
    bool woken;
    struct kovar_wait_node* next;
} kovar_wait_node_t;

typedef struct {
    kovar_wait_node_t* head;
    kovar_wait_node_t* tail;
    size_t count;
} kovar_wait_queue_t;

void kovar_wait_queue_init(kovar_wait_queue_t* q);
void kovar_wait_queue_push(kovar_wait_queue_t* q, kovar_wait_node_t* node);
bool kovar_wait_queue_remove(kovar_wait_queue_t* q, kovar_wait_node_t* node);
bool kovar_wait_queue_wake_one(kovar_wait_queue_t* q);
size_t kovar_wait_queue_wake_all(kovar_wait_queue_t* q);

typedef struct kovar_cancel_state kovar_cancel_state_t;
typedef int32_t kovar_wait_status_t;
enum {
    KOVAR_WAIT_OK = 1,
    KOVAR_SYNC_WAIT_CANCELED = 2,
    KOVAR_SYNC_WAIT_TIMED_OUT = 3,
    KOVAR_SYNC_WAIT_CLOSED = 4,
    KOVAR_SYNC_WAIT_LAGGED = 5,
    KOVAR_SYNC_WAIT_INIT_FAILED = 6,
};

/* Blocking operations accept a NULL cancel token and an absolute monotonic
 * deadline in nanoseconds. A deadline <= 0 is indefinite. The token can
 * supply an earlier deadline. Output parameters change only on success,
 * except for explicit lag reporting and the winning select index. */
typedef struct kovar_mpmc_chan kovar_mpmc_chan_t;
/* A zero-capacity channel transfers directly between a sender and receiver. */
kovar_mpmc_chan_t* kovar_mpmc_chan_create(size_t capacity);
/* Close wakes waiters. Destroy requires all callers to have returned. */
void kovar_mpmc_chan_close(kovar_mpmc_chan_t* ch);
void kovar_mpmc_chan_destroy(kovar_mpmc_chan_t* ch);
bool kovar_mpmc_chan_try_send(kovar_mpmc_chan_t* ch, int64_t value);
bool kovar_mpmc_chan_try_recv(kovar_mpmc_chan_t* ch, int64_t* out);
/* Immediate probes for select fast paths. Returns true for either a successful
 * transfer or terminal closure, with the exact wait status in status_out. */
bool kovar_mpmc_chan_try_send_status(kovar_mpmc_chan_t* ch, int64_t value,
                                    kovar_wait_status_t* status_out);
bool kovar_mpmc_chan_try_recv_status(kovar_mpmc_chan_t* ch, int64_t* out,
                                    kovar_wait_status_t* status_out);
kovar_wait_status_t kovar_mpmc_chan_send_wait(kovar_mpmc_chan_t* ch, int64_t value,
                                          kovar_cancel_state_t* cancel, int64_t deadline_ns);
kovar_wait_status_t kovar_mpmc_chan_recv_wait(kovar_mpmc_chan_t* ch, int64_t* out,
                                          kovar_cancel_state_t* cancel, int64_t deadline_ns);

/* Non-blocking waker hooks for stackless (Tier 4) consumers. Arm registers a
 * waiter without parking the caller's OS stack. Both return true when the
 * operation completed immediately and false when the caller must wait for the
 * wait operation's carrier waker. Cancel unlinks and releases the arm; it is
 * safe to call after completion. */
bool kovar_mpmc_chan_wait_op_arm_recv(kovar_mpmc_chan_t* ch, kovar_wait_op_t* op,
                                    kovar_carrier_wait_node_t* node, int64_t* out_val,
                                    kovar_wait_status_t* out_status);
void kovar_mpmc_chan_wait_op_cancel_recv(kovar_mpmc_chan_t* ch, kovar_wait_op_t* op,
                                       kovar_carrier_wait_node_t* node);
bool kovar_mpmc_chan_wait_op_arm_send(kovar_mpmc_chan_t* ch, int64_t value, kovar_wait_op_t* op,
                                    kovar_carrier_wait_node_t* node,
                                    kovar_wait_status_t* out_status);
void kovar_mpmc_chan_wait_op_cancel_send(kovar_mpmc_chan_t* ch, kovar_wait_op_t* op,
                                       kovar_carrier_wait_node_t* node);

// 1. oneshot.Channel[i64]
typedef struct {
    int64_t value;
    bool sent;
    bool closed;
    kovar_wait_queue_t waiters;
} kovar_oneshot_i64_t;

void kovar_oneshot_i64_init(kovar_oneshot_i64_t* ch);
bool kovar_oneshot_i64_send(kovar_oneshot_i64_t* ch, int64_t val);
bool kovar_oneshot_i64_try_recv(kovar_oneshot_i64_t* ch, int64_t* out);
void kovar_oneshot_i64_close(kovar_oneshot_i64_t* ch);
kovar_wait_status_t kovar_oneshot_i64_recv_wait(kovar_oneshot_i64_t* ch, int64_t* out,
                                            kovar_cancel_state_t* cancel, int64_t deadline_ns);

// 2. watch.Channel[i64] (latest state and an independent version per receiver)
typedef struct {
    int64_t value;
    uint64_t version;
    kovar_wait_queue_t waiters;
} kovar_watch_i64_t;

void kovar_watch_i64_init(kovar_watch_i64_t* ch, int64_t initial);
void kovar_watch_i64_send(kovar_watch_i64_t* ch, int64_t val);
bool kovar_watch_i64_changed(const kovar_watch_i64_t* ch, uint64_t* last_seen_ver, int64_t* out);
kovar_wait_status_t kovar_watch_i64_changed_wait(const kovar_watch_i64_t* ch, uint64_t* last_seen_ver,
                                              int64_t* out, kovar_cancel_state_t* cancel,
                                              int64_t deadline_ns);

// 3. broadcast.Channel[i64] (bounded ring buffer with Lagged detection)
#define KOVAR_BROADCAST_CAP 16
typedef enum {
    KOVAR_BCAST_OK = 0,
    KOVAR_BCAST_EMPTY = 1,
    KOVAR_BCAST_LAGGED = 2,
} kovar_bcast_status_t;

typedef struct {
    int64_t ring[KOVAR_BROADCAST_CAP];
    uint64_t head_seq;  // next sequence number to write
    kovar_wait_queue_t waiters;
} kovar_broadcast_i64_t;

void kovar_broadcast_i64_init(kovar_broadcast_i64_t* ch);
void kovar_broadcast_i64_send(kovar_broadcast_i64_t* ch, int64_t val);
kovar_bcast_status_t kovar_broadcast_i64_try_recv(const kovar_broadcast_i64_t* ch, uint64_t* cursor, int64_t* out, uint64_t* skipped);
/* Subscribe to future messages. Use a zero cursor to start at the beginning
 * of the stream. Each receiver owns its cursor. A lagged receive advances it
 * to the oldest retained message and reports how many messages were skipped. */
uint64_t kovar_broadcast_i64_subscribe(const kovar_broadcast_i64_t* ch);
kovar_wait_status_t kovar_broadcast_i64_recv_wait(const kovar_broadcast_i64_t* ch, uint64_t* cursor,
                                               int64_t* out, uint64_t* skipped,
                                               kovar_cancel_state_t* cancel, int64_t deadline_ns);

// 4. Completion latch & Shutdown signal
typedef struct {
    bool completed;
    kovar_wait_queue_t waiters;
} kovar_completion_t;

void kovar_completion_init(kovar_completion_t* c);
void kovar_completion_complete(kovar_completion_t* c);
bool kovar_completion_is_done(const kovar_completion_t* c);
void kovar_completion_signal(kovar_completion_t* c);
kovar_wait_status_t kovar_completion_wait(kovar_completion_t* c, kovar_cancel_state_t* cancel,
                                       int64_t deadline_ns);

typedef struct { kovar_completion_t completion; } kovar_shutdown_t;
void kovar_shutdown_init(kovar_shutdown_t* shutdown);
void kovar_shutdown_trigger(kovar_shutdown_t* shutdown);
kovar_wait_status_t kovar_shutdown_wait(kovar_shutdown_t* shutdown, kovar_cancel_state_t* cancel,
                                     int64_t deadline_ns);

typedef enum {
    KOVAR_SELECT_RECV,
    KOVAR_SELECT_SEND,
    KOVAR_SELECT_COMPLETION,
    KOVAR_SELECT_CANCEL,
    KOVAR_SELECT_DEADLINE,
} kovar_select_kind_t;

typedef struct {
    kovar_select_kind_t kind;
    union {
        struct { kovar_mpmc_chan_t* channel; int64_t* out; } recv;
        struct { kovar_mpmc_chan_t* channel; int64_t value; } send;
        kovar_completion_t* completion;
        kovar_cancel_state_t* cancel;
        int64_t deadline_ns;
    } as;
} kovar_select_arm_t;

#define KOVAR_SELECT_NO_ARM SIZE_MAX
/* Explicit cancel/deadline arms report their index. The optional cancellation
 * and deadline arguments apply to the whole selection and report NO_ARM.
 * Ready resource arms are probed in randomized order. */
kovar_wait_status_t kovar_select_wait(const kovar_select_arm_t* arms, size_t count,
                                   kovar_cancel_state_t* cancel, int64_t deadline_ns,
                                   size_t* winner);

typedef struct { bool locked; } kovar_comutex_t;
void kovar_comutex_init(kovar_comutex_t* mutex);
bool kovar_comutex_try_lock(kovar_comutex_t* mutex);
kovar_wait_status_t kovar_comutex_lock(kovar_comutex_t* mutex, kovar_cancel_state_t* cancel,
                                   int64_t deadline_ns);
void kovar_comutex_unlock(kovar_comutex_t* mutex);

typedef struct {
    int64_t permits;
    kovar_wait_queue_t waiters;
} kovar_semaphore_t;

void kovar_semaphore_init(kovar_semaphore_t* s, int64_t permits);
bool kovar_semaphore_try_acquire(kovar_semaphore_t* s);
kovar_wait_status_t kovar_semaphore_acquire_wait(kovar_semaphore_t* s, kovar_cancel_state_t* cancel,
                                              int64_t deadline_ns);
void kovar_semaphore_release(kovar_semaphore_t* s);

typedef struct {
    int32_t readers;
    bool has_upgrader;
    bool writing;
    bool poisoned;
} kovar_upgradable_rwlock_t;

void kovar_upgradable_rwlock_init(kovar_upgradable_rwlock_t* rw);
bool kovar_upgradable_rwlock_try_read(kovar_upgradable_rwlock_t* rw);
void kovar_upgradable_rwlock_read_unlock(kovar_upgradable_rwlock_t* rw);
bool kovar_upgradable_rwlock_try_upgradable(kovar_upgradable_rwlock_t* rw);
bool kovar_upgradable_rwlock_upgrade_to_write(kovar_upgradable_rwlock_t* rw);
kovar_wait_status_t kovar_upgradable_rwlock_read_wait(kovar_upgradable_rwlock_t* rw,
                                                  kovar_cancel_state_t* cancel, int64_t deadline_ns);
kovar_wait_status_t kovar_upgradable_rwlock_write_wait(kovar_upgradable_rwlock_t* rw,
                                                   kovar_cancel_state_t* cancel, int64_t deadline_ns);
kovar_wait_status_t kovar_upgradable_rwlock_upgradable_wait(kovar_upgradable_rwlock_t* rw,
                                                        kovar_cancel_state_t* cancel, int64_t deadline_ns);
/* On cancellation or timeout the caller still holds the upgradable lock. */
kovar_wait_status_t kovar_upgradable_rwlock_upgrade_wait(kovar_upgradable_rwlock_t* rw,
                                                     kovar_cancel_state_t* cancel, int64_t deadline_ns);
void kovar_upgradable_rwlock_upgradable_unlock(kovar_upgradable_rwlock_t* rw);
void kovar_upgradable_rwlock_write_unlock(kovar_upgradable_rwlock_t* rw);

typedef bool (*kovar_once_init_fn)(void* arg);
typedef struct { uint8_t state; } kovar_once_t;
void kovar_once_init(kovar_once_t* once);
/* A failed initializer returns INIT_FAILED to its caller and lets a waiter
 * or a later caller retry. Cancellation can stop callers waiting to run. */
kovar_wait_status_t kovar_once_call(kovar_once_t* once, kovar_once_init_fn init, void* arg,
                                kovar_cancel_state_t* cancel, int64_t deadline_ns);

// SingleFlight[i64, i64]: coalesces concurrent duplicate lookups by key; leader cancel does not kill waiters
typedef int64_t (*kovar_sf_loader_fn)(int64_t key, void* ctx);
typedef struct {
    int64_t key;
    int64_t value;
    bool ready;
    uint32_t calls;
} kovar_singleflight_entry_t;

typedef struct {
    kovar_singleflight_entry_t entries[32];
    size_t count;
} kovar_singleflight_t;

void kovar_singleflight_init(kovar_singleflight_t* sf);
/* Legacy cached lookup. Up to 32 completed keys are retained. */
int64_t kovar_singleflight_do(kovar_singleflight_t* sf, int64_t key, kovar_sf_loader_fn loader, void* ctx, bool* shared);
/* Coalesce only concurrent executions. The leader's loader runs to completion
 * and each caller can independently cancel or time out while waiting to join. */
kovar_wait_status_t kovar_singleflight_do_wait(kovar_singleflight_t* sf, int64_t key,
                                           kovar_sf_loader_fn loader, void* ctx, int64_t* out,
                                           bool* shared, kovar_cancel_state_t* cancel, int64_t deadline_ns);

typedef struct kovar_once_map kovar_once_map_t;
kovar_once_map_t* kovar_once_map_create(void);
/* Requires all lookups to have returned. */
void kovar_once_map_destroy(kovar_once_map_t* map);
kovar_wait_status_t kovar_once_map_get_wait(kovar_once_map_t* map, int64_t key, kovar_sf_loader_fn loader,
                                        void* ctx, int64_t* out, kovar_cancel_state_t* cancel,
                                        int64_t deadline_ns);

#ifdef __cplusplus
}
#endif
