#define _GNU_SOURCE
#include "kovar/runtime/rt_internal.h"
#include "kovar/runtime/rt_conc.h"
#if !defined(KOVAR_WASM_MINIMAL)
#include "kovar/runtime/rt_debug.h"
#endif

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define NS_PER_SEC UINT64_C(1000000000)
#define NS_PER_MS UINT64_C(1000000)
#define WORKER_STACK_BYTES (8u * 1024u * 1024u)

typedef struct {
    kovar_os_thread_fn_t fn;
    void* arg;
} thread_start_t;

#if defined(_WIN32)
bool kovar_os_mutex_init(kovar_os_mutex_t* mutex) {
    return InitializeCriticalSectionEx(mutex, 0, 0) != 0;
}
void kovar_os_mutex_destroy(kovar_os_mutex_t* mutex) { DeleteCriticalSection(mutex); }
void kovar_os_mutex_lock(kovar_os_mutex_t* mutex) { EnterCriticalSection(mutex); }
void kovar_os_mutex_unlock(kovar_os_mutex_t* mutex) { LeaveCriticalSection(mutex); }
bool kovar_os_mutex_trylock(kovar_os_mutex_t* mutex) { return TryEnterCriticalSection(mutex) != 0; }

bool kovar_os_cond_init(kovar_os_cond_t* cond) {
    InitializeConditionVariable(cond);
    return true;
}
void kovar_os_cond_destroy(kovar_os_cond_t* cond) { (void)cond; }
void kovar_os_cond_signal(kovar_os_cond_t* cond) { WakeConditionVariable(cond); }
void kovar_os_cond_broadcast(kovar_os_cond_t* cond) { WakeAllConditionVariable(cond); }

uint64_t kovar_monotonic_now_ns(void) {
    LARGE_INTEGER now, frequency;
    if (!QueryPerformanceCounter(&now) || !QueryPerformanceFrequency(&frequency)) abort();
    uint64_t ticks = (uint64_t)now.QuadPart;
    uint64_t hz = (uint64_t)frequency.QuadPart;
    uint64_t seconds = ticks / hz;
    /* Scale the bounded remainder without overflowing a tick multiplication. */
    uint64_t ns = (uint64_t)((long double)(ticks % hz) * NS_PER_SEC / hz);
    if (seconds > (UINT64_MAX - ns) / NS_PER_SEC) return UINT64_MAX;
    return seconds * NS_PER_SEC + ns;
}

bool kovar_os_cond_wait(kovar_os_cond_t* cond, kovar_os_mutex_t* mutex, uint64_t deadline_ns) {
    DWORD ms = INFINITE;
    if (deadline_ns) {
        uint64_t now = kovar_monotonic_now_ns();
        if (now >= deadline_ns) return false;
        uint64_t remaining = deadline_ns - now;
        uint64_t rounded = remaining / NS_PER_MS + (remaining % NS_PER_MS != 0);
        ms = rounded < INFINITE ? (DWORD)rounded : INFINITE - 1;
    }
    if (SleepConditionVariableCS(cond, mutex, ms)) return true;
    if (GetLastError() != ERROR_TIMEOUT) abort();
    return kovar_monotonic_now_ns() < deadline_ns;
}

static DWORD WINAPI thread_entry(void* arg) {
#if !defined(KOVAR_WASM_MINIMAL)
    kovar_debug_prepare_thread_stack();
#endif
    thread_start_t start = *(thread_start_t*)arg;
    free(arg);
    start.fn(start.arg);
    return 0;
}

static bool thread_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg,
                         size_t stack_bytes) {
    thread_start_t* start = malloc(sizeof(*start));
    if (!start) return false;
    *start = (thread_start_t){fn, arg};
    DWORD flags = stack_bytes ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0;
    *thread = CreateThread(NULL, stack_bytes, thread_entry, start, flags, NULL);
    if (*thread) return true;
    free(start);
    return false;
}

void kovar_os_thread_detach(kovar_os_thread_t thread) {
    if (!CloseHandle(thread)) abort();
}
void kovar_os_thread_join(kovar_os_thread_t thread) {
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) abort();
    kovar_os_thread_detach(thread);
}
kovar_os_thread_id_t kovar_os_thread_id(void) { return GetCurrentThreadId(); }
bool kovar_os_thread_is_current(kovar_os_thread_id_t thread) { return thread == GetCurrentThreadId(); }
#else
bool kovar_os_mutex_init(kovar_os_mutex_t* mutex) { return pthread_mutex_init(mutex, NULL) == 0; }
void kovar_os_mutex_destroy(kovar_os_mutex_t* mutex) {
    if (pthread_mutex_destroy(mutex)) abort();
}
void kovar_os_mutex_lock(kovar_os_mutex_t* mutex) {
    if (pthread_mutex_lock(mutex)) abort();
}
void kovar_os_mutex_unlock(kovar_os_mutex_t* mutex) {
    if (pthread_mutex_unlock(mutex)) abort();
}
bool kovar_os_mutex_trylock(kovar_os_mutex_t* mutex) { return pthread_mutex_trylock(mutex) == 0; }

bool kovar_os_cond_init(kovar_os_cond_t* cond) {
#if defined(__APPLE__)
    return pthread_cond_init(cond, NULL) == 0;
#else
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) return false;
    int err = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (!err) err = pthread_cond_init(cond, &attr);
    pthread_condattr_destroy(&attr);
    return err == 0;
#endif
}
void kovar_os_cond_destroy(kovar_os_cond_t* cond) {
    if (pthread_cond_destroy(cond)) abort();
}
void kovar_os_cond_signal(kovar_os_cond_t* cond) {
    if (pthread_cond_signal(cond)) abort();
}
void kovar_os_cond_broadcast(kovar_os_cond_t* cond) {
    if (pthread_cond_broadcast(cond)) abort();
}

uint64_t kovar_monotonic_now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts)) abort();
    return (uint64_t)ts.tv_sec * NS_PER_SEC + (uint64_t)ts.tv_nsec;
}

bool kovar_os_cond_wait(kovar_os_cond_t* cond, kovar_os_mutex_t* mutex, uint64_t deadline_ns) {
    int err;
    if (!deadline_ns) {
        err = pthread_cond_wait(cond, mutex);
    } else {
        uint64_t ns = deadline_ns;
#if defined(__APPLE__)
        uint64_t now = kovar_monotonic_now_ns();
        if (now >= deadline_ns) return false;
        ns -= now;
#endif
        struct timespec ts = {(time_t)(ns / NS_PER_SEC), (long)(ns % NS_PER_SEC)};
#if defined(__APPLE__)
        err = pthread_cond_timedwait_relative_np(cond, mutex, &ts);
#else
        err = pthread_cond_timedwait(cond, mutex, &ts);
#endif
    }
    if (err && err != ETIMEDOUT) abort();
    return err != ETIMEDOUT;
}

static void* thread_entry(void* arg) {
#if !defined(KOVAR_WASM_MINIMAL)
    kovar_debug_prepare_thread_stack();
#endif
    thread_start_t start = *(thread_start_t*)arg;
    free(arg);
    start.fn(start.arg);
    return NULL;
}

static bool thread_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg,
                         size_t stack_bytes) {
    pthread_attr_t attrs;
    if (stack_bytes) {
        if (pthread_attr_init(&attrs)) return false;
        if (pthread_attr_setstacksize(&attrs, stack_bytes)) {
            pthread_attr_destroy(&attrs);
            return false;
        }
    }
    thread_start_t* start = malloc(sizeof(*start));
    bool started = false;
    if (start) {
        *start = (thread_start_t){fn, arg};
        started = pthread_create(thread, stack_bytes ? &attrs : NULL, thread_entry, start) == 0;
        if (!started) free(start);
    }
    if (stack_bytes) pthread_attr_destroy(&attrs);
    return started;
}
void kovar_os_thread_join(kovar_os_thread_t thread) {
    if (pthread_join(thread, NULL)) abort();
}
void kovar_os_thread_detach(kovar_os_thread_t thread) {
    if (pthread_detach(thread)) abort();
}
kovar_os_thread_id_t kovar_os_thread_id(void) { return pthread_self(); }
bool kovar_os_thread_is_current(kovar_os_thread_id_t thread) { return pthread_equal(thread, pthread_self()); }
#endif

bool kovar_os_thread_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg) {
    return thread_start(thread, fn, arg, 0);
}

bool kovar_os_worker_start(kovar_os_thread_t* thread, kovar_os_thread_fn_t fn, void* arg) {
    return thread_start(thread, fn, arg, WORKER_STACK_BYTES);
}

struct kovar_wake_target {
    _Atomic size_t refs;
    kovar_exec_rec_t* carrier;
    uint64_t episode_id;
    /* Protected by the owning scheduler's timer lock while queued. */
    kovar_deadline_queue_t* timer_queue;
    kovar_wake_target_t* timer_prev;
    kovar_wake_target_t* timer_next;
    uint64_t deadline_ns;
    bool heap_allocated;
    _Atomic bool available;
};

struct kovar_exec_rec {
    kovar_machine_ctx_t machine;
    _Atomic size_t refs;
    kovar_carrier_phase_t phase;
    bool coroutine;
    bool pending_wake;
    bool interruptible_park;
    _Atomic uint32_t canceled;
    uint32_t cancel_shield_depth;
    uint64_t cancel_shield_deadline;
    kovar_cancel_state_t task_cancel;
    kovar_cancel_state_t shield_cancel;
    uint64_t episode_id;
    uint64_t deadline_ns;
    kovar_wake_target_t* episode;
    kovar_context_frame_t root_frame;
    kovar_context_frame_t* frame;
    kovar_stack_pool_t* pool;
    kovar_stack_t* stack;
    kovar_machine_ctx_t* scheduler;
    void* owner;
    const kovar_exec_scheduler_ops_t* scheduler_ops;
    kovar_switch_observer_t observer;
    void* observer_arg;
    kovar_cleanup_node_t* cleanup_top;
    kovar_scope_stacks_t scopes;
    kovar_isolation_state_t isolation;
    kovar_wake_target_t park_target;
    /* Tier 3 home-worker fixed-VA freeze state. */
    bool freeze_eligible;
    bool on_shared_stack;
    bool frozen;
    bool home_is_worker;
    int32_t freeze_pin_depth;
    void* home;
    kovar_stack_t* frozen_stack;
    void* frozen_base;
    void* frozen_buf;
    size_t frozen_bytes;
    /* Engine-resident wait state for coroutines. External wakers may hold
     * these addresses while the coroutine's own stack is not mapped to it. */
    kovar_wait_op_t inline_wait_op;
    kovar_carrier_wait_node_t inline_wait_node;
    bool inline_wait_op_used;
    kovar_exec_rec_t* cache_next;
    unsigned cache_depth;
    /* A cached record keeps its initialized gate across leases. */
    kovar_os_mutex_t gate;
    kovar_os_cond_t thread_cond; /* Initialized only for thread-backed records. */
};

_Static_assert(sizeof(kovar_carrier_waker_t) == 2 * sizeof(void*), "two-word waker");
_Static_assert(offsetof(kovar_exec_rec_t, machine) == 0, "legacy coroutine view");
_Static_assert(offsetof(kovar_machine_ctx_t, coro) == 0, "legacy coroutine view");

static KOVAR_THREAD_LOCAL kovar_exec_rec_t* bound_rec;
static KOVAR_THREAD_LOCAL kovar_context_frame_t thread_frame;
static KOVAR_THREAD_LOCAL kovar_context_frame_t* thread_frame_current;

typedef struct {
    kovar_exec_rec_t* caller;
    void* (*fn)(void*);
    void* arg;
    void* result;
} systemstack_request_t;

static KOVAR_THREAD_LOCAL kovar_machine_ctx_t* native_scheduler;
static KOVAR_THREAD_LOCAL systemstack_request_t* systemstack_pending;
static KOVAR_THREAD_LOCAL kovar_exec_rec_t* systemstack_running;

kovar_exec_rec_t* kovar_carrier_bound(void) { return bound_rec; }

bool kovar_carrier_on_coro_stack(void) {
    return bound_rec && bound_rec->coroutine && bound_rec != systemstack_running;
}

void* kovar_carrier_call_on_native_stack(void* (*fn)(void*), void* arg) {
    if (!kovar_carrier_on_coro_stack()) return fn(arg);
    if (!native_scheduler || systemstack_pending) abort();
    kovar_exec_rec_t* rec = bound_rec;
    systemstack_request_t request = {rec, fn, arg, NULL};
    systemstack_pending = &request;
    kovar_stack_switch(&rec->machine, native_scheduler, false);
    return request.result;
}

kovar_cleanup_node_t** kovar_carrier_cleanup_slot(kovar_exec_rec_t* rec) {
    return &rec->cleanup_top;
}

static kovar_exec_rec_t* exec_alloc(bool coroutine, kovar_exec_rec_t* rec) {
    if (rec) {
        memset(rec, 0, offsetof(kovar_exec_rec_t, gate));
    } else {
        rec = calloc(1, sizeof(*rec));
        if (!rec) return NULL;
        if (!kovar_os_mutex_init(&rec->gate)) {
            free(rec);
            return NULL;
        }
        if (!coroutine && !kovar_os_cond_init(&rec->thread_cond)) {
            kovar_os_mutex_destroy(&rec->gate);
            free(rec);
            return NULL;
        }
    }
    atomic_init(&rec->refs, 1);
    atomic_init(&rec->canceled, 0);
    rec->shield_cancel.shielded = true;
    atomic_init(&rec->park_target.available, true);
    rec->coroutine = coroutine;
    rec->phase = coroutine ? KOVAR_CARRIER_READY : KOVAR_CARRIER_RUNNING;
    rec->frame = &rec->root_frame;
    return rec;
}

void kovar_exec_retain(kovar_exec_rec_t* rec) {
    atomic_fetch_add_explicit(&rec->refs, 1, memory_order_relaxed);
}

void kovar_exec_release(kovar_exec_rec_t* rec) {
    if (atomic_fetch_sub_explicit(&rec->refs, 1, memory_order_acq_rel) != 1) return;
    if (!rec->coroutine) kovar_os_cond_destroy(&rec->thread_cond);
    kovar_os_mutex_destroy(&rec->gate);
    free(rec);
}

kovar_scope_stacks_t* kovar_carrier_scopes(kovar_exec_rec_t* rec) { return &rec->scopes; }
kovar_isolation_state_t* kovar_carrier_isolation(kovar_exec_rec_t* rec) { return &rec->isolation; }

static void target_retain(kovar_wake_target_t* target) {
    atomic_fetch_add_explicit(&target->refs, 1, memory_order_relaxed);
}

static void target_release(kovar_wake_target_t* target) {
    if (atomic_fetch_sub_explicit(&target->refs, 1, memory_order_acq_rel) != 1) return;
    kovar_exec_rec_t* carrier = target->carrier;
    if (target->heap_allocated) {
        free(target);
    } else {
        atomic_store_explicit(&target->available, true, memory_order_release);
    }
    kovar_exec_release(carrier);
}

static bool episode_matches(const kovar_exec_rec_t* rec, const kovar_wake_target_t* target) {
    return rec->episode == target && rec->episode_id == target->episode_id;
}

static void notify_target(kovar_wake_target_t* target, bool timeout) {
    kovar_exec_rec_t* rec = target->carrier;
    bool enqueue = false;
    kovar_os_mutex_lock(&rec->gate);
    if (episode_matches(rec, target)) {
        if (!timeout && rec->phase == KOVAR_CARRIER_PARKING) {
            rec->pending_wake = true;
        } else if (rec->phase == KOVAR_CARRIER_PARKED) {
            rec->phase = KOVAR_CARRIER_READY;
            rec->pending_wake = !timeout;
            if (rec->coroutine) {
                if (rec->deadline_ns) rec->scheduler_ops->deadline_remove(rec->owner, target);
                enqueue = true;
            } else {
                kovar_os_cond_signal(&rec->thread_cond);
            }
        }
    }
    kovar_os_mutex_unlock(&rec->gate);
    if (enqueue) rec->scheduler_ops->ready(rec->owner, rec);
}

kovar_exec_rec_t* kovar_task_current_exec(void) { return bound_rec; }

kovar_exec_rec_t* kovar_task_interruptible_exec(void) {
    kovar_exec_rec_t* rec = bound_rec;
    return rec && !rec->cancel_shield_depth ? rec : NULL;
}

bool kovar_task_exec_canceled(const kovar_exec_rec_t* rec) {
    return rec && atomic_load_explicit(&rec->canceled, memory_order_acquire) != 0;
}

bool kovar_task_is_canceled(void) {
    return kovar_task_exec_canceled(kovar_task_interruptible_exec());
}

void kovar_task_cancel_exec(kovar_exec_rec_t* rec) {
    if (!rec || atomic_exchange_explicit(&rec->canceled, 1, memory_order_acq_rel)) return;

    kovar_os_mutex_lock(&rec->gate);
    kovar_wake_target_t* target = rec->interruptible_park ? rec->episode : NULL;
    if (target) target_retain(target);
    kovar_os_mutex_unlock(&rec->gate);
    if (target) {
        notify_target(target, false);
        target_release(target);
    }
    /* Raw I/O park resumes only after the resource-specific callback retires
     * its registration. Notify subscribers even when the task token is set. */
    kovar_cancel_notify_task(rec, &rec->task_cancel);
}

void kovar_task_cancel_current(void) { kovar_task_cancel_exec(bound_rec); }

kovar_cancel_shield_state_t kovar_task_shield_state(void) {
    kovar_exec_rec_t* rec = bound_rec;
    return rec ? (kovar_cancel_shield_state_t){rec->cancel_shield_deadline, rec->cancel_shield_depth}
               : (kovar_cancel_shield_state_t){0};
}

void kovar_task_restore_shield(kovar_cancel_shield_state_t state) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec) return;
    rec->cancel_shield_depth = state.depth;
    rec->cancel_shield_deadline = state.deadline_ns;
    rec->shield_cancel.deadline_ns = state.deadline_ns > INT64_MAX ? INT64_MAX : (int64_t)state.deadline_ns;
}

uint64_t kovar_cancel_shield_enter(uint64_t timeout_ns) {
    kovar_cancel_shield_state_t state = kovar_task_shield_state();
    if (!bound_rec) return 0;
    if (state.depth == UINT32_MAX) kovar_rt_fatal_trap("cancel shield nesting overflow");
    uint64_t previous = state.deadline_ns;
    uint64_t now = kovar_monotonic_now_ns();
    uint64_t deadline = timeout_ns > UINT64_MAX - now ? UINT64_MAX : now + timeout_ns;
    if (!previous || deadline < previous) state.deadline_ns = deadline ? deadline : 1;
    ++state.depth;
    kovar_task_restore_shield(state);
    return previous;
}

void kovar_cancel_shield_leave(uint64_t prev_deadline_ns) {
    kovar_cancel_shield_state_t state = kovar_task_shield_state();
    if (!bound_rec) return;
    if (!state.depth) kovar_rt_fatal_trap("cancel shield leave without enter");
    kovar_task_restore_shield((kovar_cancel_shield_state_t){prev_deadline_ns, state.depth - 1});
}

kovar_cancel_state_t* kovar_task_ambient_cancel(void) {
    return bound_rec && bound_rec->cancel_shield_depth ? NULL : kovar_current_frame()->cancel_state;
}

kovar_cancel_state_t* kovar_task_io_cancel(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (rec && rec->cancel_shield_depth) return &rec->shield_cancel;
    kovar_cancel_state_t* inherited = kovar_current_frame()->cancel_state;
    return inherited ? inherited : rec ? &rec->task_cancel : NULL;
}

static void target_wake(kovar_wake_target_t* target) { notify_target(target, false); }

static const kovar_wake_ops_t episode_ops = {target_retain, target_release, target_wake};

void kovar_waker_retain(kovar_carrier_waker_t waker) {
    if (waker.target) waker.ops->retain(waker.target);
}
void kovar_waker_release(kovar_carrier_waker_t waker) {
    if (waker.target) waker.ops->release(waker.target);
}
void kovar_waker_wake(kovar_carrier_waker_t waker) {
    if (waker.target) waker.ops->wake(waker.target);
}

void kovar_deadline_insert(kovar_deadline_queue_t* queue, kovar_wake_target_t* target, uint64_t deadline_ns) {
    kovar_wake_target_t** link = &queue->head;
    kovar_wake_target_t* prev = NULL;
    while (*link && (*link)->deadline_ns <= deadline_ns) {
        prev = *link;
        link = &prev->timer_next;
    }
    target_retain(target);
    target->deadline_ns = deadline_ns;
    target->timer_queue = queue;
    target->timer_prev = prev;
    target->timer_next = *link;
    if (*link) (*link)->timer_prev = target;
    *link = target;
}

static void deadline_unlink(kovar_deadline_queue_t* queue, kovar_wake_target_t* target) {
    if (target->timer_prev) target->timer_prev->timer_next = target->timer_next;
    else queue->head = target->timer_next;
    if (target->timer_next) target->timer_next->timer_prev = target->timer_prev;
    target->timer_prev = target->timer_next = NULL;
    target->timer_queue = NULL;
}

bool kovar_deadline_remove(kovar_deadline_queue_t* queue, kovar_wake_target_t* target) {
    if (target->timer_queue != queue) return false;
    deadline_unlink(queue, target);
    target_release(target);
    return true;
}

uint64_t kovar_deadline_next(const kovar_deadline_queue_t* queue) {
    return queue->head ? queue->head->deadline_ns : 0;
}

kovar_wake_target_t* kovar_deadline_pop(kovar_deadline_queue_t* queue, uint64_t now_ns) {
    kovar_wake_target_t* target = queue->head;
    if (!target || target->deadline_ns > now_ns) return NULL;
    deadline_unlink(queue, target);
    return target;
}

void kovar_deadline_deliver(kovar_wake_target_t* target) {
    notify_target(target, true);
    target_release(target);
}

static kovar_carrier_waker_t carrier_arm(kovar_exec_rec_t* rec) {
    kovar_os_mutex_lock(&rec->gate);
    if (rec->phase != KOVAR_CARRIER_RUNNING || rec->episode) {
        kovar_os_mutex_unlock(&rec->gate);
        return (kovar_carrier_waker_t){0};
    }
    kovar_wake_target_t* target;
    if (atomic_exchange_explicit(&rec->park_target.available, false,
                                 memory_order_acquire)) {
        target = &rec->park_target;
        target->heap_allocated = false;
    } else {
        target = calloc(1, sizeof(*target));
        if (!target) {
            kovar_os_mutex_unlock(&rec->gate);
            return (kovar_carrier_waker_t){0};
        }
        target->heap_allocated = true;
        atomic_init(&target->available, false);
    }
    atomic_init(&target->refs, 2); /* Waiter and armed carrier. */
    target->timer_queue = NULL;
    target->timer_prev = NULL;
    target->timer_next = NULL;
    target->deadline_ns = 0;
    kovar_exec_retain(rec);
    target->carrier = rec;
    target->episode_id = ++rec->episode_id;
    rec->episode = target;
    rec->phase = KOVAR_CARRIER_PARKING;
    rec->pending_wake = false;
    rec->deadline_ns = 0;
    kovar_os_mutex_unlock(&rec->gate);
    return (kovar_carrier_waker_t){target, &episode_ops};
}

static bool carrier_park_mode(kovar_exec_rec_t* rec, kovar_carrier_waker_t waker,
                               uint64_t deadline_ns, bool interruptible) {
    if (waker.ops != &episode_ops || waker.target->carrier != rec) return false;
    if (kovar_trap_policy_active()) kovar_rt_fatal_trap("ErrorManager.decide cannot suspend");
    kovar_os_mutex_lock(&rec->gate);
    if (!episode_matches(rec, waker.target) || rec->phase != KOVAR_CARRIER_PARKING) {
        kovar_os_mutex_unlock(&rec->gate);
        return false;
    }
    if (interruptible) {
        if (!rec->cancel_shield_depth && kovar_task_exec_canceled(rec)) {
            rec->phase = KOVAR_CARRIER_RUNNING;
            kovar_os_mutex_unlock(&rec->gate);
            return false;
        }
        uint64_t shield_deadline = rec->cancel_shield_deadline;
        if (shield_deadline && (!deadline_ns || shield_deadline < deadline_ns)) {
            deadline_ns = shield_deadline;
        }
        rec->interruptible_park = !rec->cancel_shield_depth;
    }
    if (!rec->pending_wake && (!deadline_ns || kovar_monotonic_now_ns() < deadline_ns)) {
        if (rec == systemstack_running) {
            kovar_os_mutex_unlock(&rec->gate);
            kovar_rt_fatal_trap("systemstack callback cannot suspend");
        }
        rec->deadline_ns = deadline_ns;
        if (rec->observer || rec->coroutine) {
            kovar_os_mutex_unlock(&rec->gate);
            if (rec->observer) rec->observer(rec->observer_arg, KOVAR_SWITCH_BEFORE_PARK);
            if (rec->coroutine) kovar_stack_switch(&rec->machine, rec->scheduler, false);
            kovar_os_mutex_lock(&rec->gate);
        }
        if (!rec->coroutine && !rec->pending_wake) {
            rec->phase = KOVAR_CARRIER_PARKED;
            while (rec->phase == KOVAR_CARRIER_PARKED &&
                   kovar_os_cond_wait(&rec->thread_cond, &rec->gate, deadline_ns)) {
                /* Spurious wakes only recheck the phase. */
            }
        }
    }
    bool notified = rec->pending_wake;
    rec->interruptible_park = false;
    rec->phase = KOVAR_CARRIER_RUNNING;
    kovar_os_mutex_unlock(&rec->gate);
    return notified;
}

static bool carrier_park(kovar_exec_rec_t* rec, kovar_carrier_waker_t waker, uint64_t deadline_ns) {
    return carrier_park_mode(rec, waker, deadline_ns, false);
}

static void carrier_disarm(kovar_exec_rec_t* rec, kovar_carrier_waker_t waker) {
    if (waker.ops != &episode_ops || waker.target->carrier != rec) return;
    kovar_os_mutex_lock(&rec->gate);
    bool armed = episode_matches(rec, waker.target);
    if (armed) {
        rec->episode = NULL;
        rec->phase = KOVAR_CARRIER_RUNNING;
    }
    kovar_os_mutex_unlock(&rec->gate);
    if (armed) target_release(waker.target);
}

static kovar_context_frame_t** carrier_frame_slot(kovar_exec_rec_t* rec) {
    if (bound_rec) return &rec->frame;
    if (!thread_frame_current) thread_frame_current = &thread_frame;
    return &thread_frame_current;
}

static const kovar_carrier_hooks_t thread_hooks = {
    carrier_arm, carrier_park, carrier_disarm, carrier_frame_slot, false,
};
static const kovar_carrier_hooks_t coro_hooks = {
    carrier_arm, carrier_park, carrier_disarm, carrier_frame_slot, true,
};

static void mark_done(kovar_exec_rec_t* rec) {
    kovar_os_mutex_lock(&rec->gate);
    kovar_wake_target_t* armed = rec->episode;
    rec->episode = NULL;
    rec->phase = KOVAR_CARRIER_DONE;
    kovar_os_mutex_unlock(&rec->gate);
    if (armed) target_release(armed);
}

static void root_dispose(void* arg) {
    kovar_exec_rec_t* rec = arg;
    mark_done(rec);
    kovar_exec_release(rec);
}

#if defined(_WIN32)
static INIT_ONCE root_once = INIT_ONCE_STATIC_INIT;
static DWORD root_key;

static void CALLBACK root_destructor(void* arg) { root_dispose(arg); }
static BOOL CALLBACK root_init(PINIT_ONCE once, PVOID param, PVOID* ctx) {
    (void)once;
    (void)param;
    (void)ctx;
    root_key = FlsAlloc(root_destructor);
    return root_key != FLS_OUT_OF_INDEXES;
}

static kovar_exec_rec_t* thread_root(void) {
    if (!InitOnceExecuteOnce(&root_once, root_init, NULL, NULL)) abort();
    kovar_exec_rec_t* rec = FlsGetValue(root_key);
    if (!rec) {
        rec = exec_alloc(false, NULL);
        if (!rec || !FlsSetValue(root_key, rec)) abort();
    }
    return rec;
}
#else
static pthread_once_t root_once = PTHREAD_ONCE_INIT;
static pthread_key_t root_key;

static void root_init(void) {
    if (pthread_key_create(&root_key, root_dispose)) abort();
}

static kovar_exec_rec_t* thread_root(void) {
    if (pthread_once(&root_once, root_init)) abort();
    kovar_exec_rec_t* rec = pthread_getspecific(root_key);
    if (!rec) {
        rec = exec_alloc(false, NULL);
        if (!rec || pthread_setspecific(root_key, rec)) abort();
    }
    return rec;
}
#endif

kovar_current_carrier_t kovar_current_carrier(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec) rec = thread_root();
    return (kovar_current_carrier_t){rec, rec->coroutine ? &coro_hooks : &thread_hooks};
}

kovar_context_frame_t** kovar_current_frame_slot(void) {
    return carrier_frame_slot(bound_rec);
}

kovar_context_frame_t* kovar_current_frame(void) { return *kovar_current_frame_slot(); }

kovar_carrier_waker_t kovar_coro_arm_waker(void) {
    kovar_current_carrier_t current = kovar_current_carrier();
    return current.hooks->arm(current.carrier);
}

bool kovar_coro_park_with_waker(kovar_carrier_waker_t waker, uint64_t deadline_ns) {
    if (!waker.target) return false;
    kovar_current_carrier_t current = kovar_current_carrier();
    return current.hooks->park(current.carrier, waker, deadline_ns);
}

bool kovar_coro_park_interruptible(kovar_carrier_waker_t waker, uint64_t deadline_ns) {
    if (!waker.target) return false;
    kovar_current_carrier_t current = kovar_current_carrier();
    bool notified = carrier_park_mode(current.carrier, waker, deadline_ns, true);
    return notified && !kovar_task_is_canceled();
}

void kovar_coro_disarm_waker(kovar_carrier_waker_t waker) {
    if (!waker.target) return;
    kovar_current_carrier_t current = kovar_current_carrier();
    current.hooks->disarm(current.carrier, waker);
}

bool kovar_wait_op_init(kovar_wait_op_t* op) {
    kovar_wait_gate_init(&op->gate);
    op->outcome = KOVAR_WAIT_PENDING;
    op->winning_arm = KOVAR_WAIT_NO_ARM;
    op->result = 0;
    op->user = NULL;
    op->waker = kovar_coro_arm_waker();
    if (op->waker.target) return true;
    kovar_wait_gate_destroy(&op->gate);
    return false;
}

void kovar_wait_op_destroy(kovar_wait_op_t* op) {
    kovar_coro_disarm_waker(op->waker);
    kovar_waker_release(op->waker);
    kovar_wait_gate_destroy(&op->gate);
}

static kovar_wait_outcome_t wait_op_park(kovar_wait_op_t* op, uint64_t deadline_ns,
                                        bool interruptible) {
    bool pending;
    if (kovar_wait_gate_trylock(&op->gate)) {
        pending = op->outcome == KOVAR_WAIT_PENDING;
        kovar_wait_gate_unlock(&op->gate);
    } else {
        kovar_wait_gate_lock(&op->gate);
        pending = op->outcome == KOVAR_WAIT_PENDING;
        kovar_wait_gate_unlock(&op->gate);
    }
    bool notified = pending && (interruptible
        ? kovar_coro_park_interruptible(op->waker, deadline_ns)
        : kovar_coro_park_with_waker(op->waker, deadline_ns));
    kovar_wait_gate_lock(&op->gate);
    if (pending && op->outcome == KOVAR_WAIT_PENDING && !notified) {
        op->outcome = interruptible && kovar_task_is_canceled() ? KOVAR_WAIT_CANCELED : KOVAR_WAIT_TIMED_OUT;
    }
    kovar_wait_outcome_t outcome = op->outcome;
    kovar_wait_gate_unlock(&op->gate);
    return outcome;
}

kovar_wait_outcome_t kovar_wait_op_park(kovar_wait_op_t* op, uint64_t deadline_ns) {
    return wait_op_park(op, deadline_ns, true);
}

kovar_wait_outcome_t kovar_wait_op_park_uninterruptible(kovar_wait_op_t* op) {
    return wait_op_park(op, 0, false);
}

kovar_carrier_waker_t kovar_wait_op_claim_locked(kovar_wait_op_t* op, kovar_wait_outcome_t outcome,
                                               size_t arm_index, uintptr_t result) {
    if (op->outcome != KOVAR_WAIT_PENDING || outcome == KOVAR_WAIT_PENDING) {
        return (kovar_carrier_waker_t){0};
    }
    op->winning_arm = arm_index;
    op->result = result;
    op->outcome = outcome;
    kovar_waker_retain(op->waker);
    return op->waker;
}

bool kovar_wait_op_try_complete(kovar_wait_op_t* op, kovar_wait_outcome_t outcome,
                               size_t arm_index, uintptr_t result) {
    if (!kovar_wait_gate_trylock(&op->gate)) kovar_wait_gate_lock(&op->gate);
    kovar_carrier_waker_t notification = kovar_wait_op_claim_locked(op, outcome, arm_index, result);
    kovar_wait_gate_unlock(&op->gate);
    bool won = notification.target != NULL;
    kovar_waker_wake(notification);
    kovar_waker_release(notification);
    return won;
}

void kovar_carrier_wait_queue_init(kovar_carrier_wait_queue_t* queue) {
    *queue = (kovar_carrier_wait_queue_t){0};
}

void kovar_carrier_wait_queue_push(kovar_carrier_wait_queue_t* queue, kovar_carrier_wait_node_t* node) {
    if (node->queue) abort();
    atomic_store_explicit(&node->done, 0, memory_order_relaxed);
    node->queue = queue;
    node->prev = queue->tail;
    node->next = NULL;
    if (queue->tail) queue->tail->next = node;
    else queue->head = node;
    queue->tail = node;
    ++queue->count;
}

bool kovar_carrier_wait_queue_remove(kovar_carrier_wait_queue_t* queue, kovar_carrier_wait_node_t* node) {
    if (node->queue != queue) return false;
    if (node->prev) node->prev->next = node->next;
    else queue->head = node->next;
    if (node->next) node->next->prev = node->prev;
    else queue->tail = node->prev;
    node->prev = node->next = NULL;
    node->queue = NULL;
    --queue->count;
    return true;
}

static kovar_exec_rec_t* exec_create(bool coroutine, kovar_coro_fn_t fn, void* arg,
                                   kovar_exec_rec_t* recycled) {
    kovar_exec_rec_t* rec = exec_alloc(coroutine, recycled);
    if (!rec) return NULL;
    rec->machine.coro.fn = fn;
    rec->machine.coro.arg = arg;
    const kovar_context_frame_t* parent = kovar_current_frame();
    rec->root_frame = *parent;
    // A virtual thread can start after the parent's scoped arena is disposed.
    if (coroutine) rec->root_frame.mem_mgr = NULL;
    rec->root_frame.shared_write_lock_depth = 0;
    return rec;
}

bool kovar_exec_cache_init(kovar_exec_cache_t* cache) {
    cache->head = NULL;
    return kovar_os_mutex_init(&cache->gate);
}

void kovar_exec_cache_destroy(kovar_exec_cache_t* cache) {
    kovar_os_mutex_destroy(&cache->gate);
}

kovar_exec_rec_t* kovar_exec_create(kovar_coro_fn_t fn, void* arg, kovar_stack_pool_t* pool,
                                        kovar_exec_cache_t* cache) {
    kovar_exec_rec_t* recycled = NULL;
    if (cache && kovar_stack_can_cache_locally(pool)) {
        kovar_os_mutex_lock(&cache->gate);
        recycled = cache->head;
        if (recycled) {
            cache->head = recycled->cache_next;
            if (pool) {
                atomic_fetch_sub_explicit(&pool->carrier_cached, 1, memory_order_relaxed);
                atomic_fetch_add_explicit(&pool->carrier_reused, 1, memory_order_relaxed);
            }
        }
        kovar_os_mutex_unlock(&cache->gate);
        if (recycled) recycled->cache_next = NULL;
    }
    kovar_stack_t* stack = recycled ? recycled->stack : kovar_stack_acquire(pool);
    if (!stack) return NULL;
    kovar_exec_rec_t* rec = exec_create(true, fn, arg, recycled);
    if (!rec) {
        kovar_stack_release(pool, stack);
        return NULL;
    }
    rec->pool = pool;
    rec->stack = stack;
    kovar_stack_prepare(stack, &rec->machine);
    return rec;
}

kovar_exec_rec_t* kovar_exec_create_deferred(kovar_coro_fn_t fn, void* arg, kovar_stack_pool_t* pool) {
    kovar_exec_rec_t* rec = exec_create(true, fn, arg, NULL);
    if (!rec) return NULL;
    rec->pool = pool;
    rec->freeze_eligible = true;
    rec->stack = NULL;
    return rec;
}

void kovar_exec_bind_shared(kovar_exec_rec_t* rec, kovar_stack_t* stack, void* home, bool worker_home) {
    rec->home = home;
    rec->home_is_worker = worker_home;
    rec->stack = stack;
    rec->on_shared_stack = true;
    kovar_stack_prepare(stack, &rec->machine);
}

bool kovar_exec_is_frozen(const kovar_exec_rec_t* rec) { return rec && rec->frozen; }
bool kovar_exec_on_shared_stack(const kovar_exec_rec_t* rec) { return rec && rec->on_shared_stack; }
int32_t kovar_exec_freeze_pin_depth(const kovar_exec_rec_t* rec) { return rec ? rec->freeze_pin_depth : 0; }
void* kovar_exec_home(const kovar_exec_rec_t* rec) { return rec ? rec->home : NULL; }
bool kovar_exec_home_is_worker(const kovar_exec_rec_t* rec) { return rec && rec->home_is_worker; }
bool kovar_exec_freezable(const kovar_exec_rec_t* rec) { return rec && rec->freeze_eligible; }
kovar_stack_t* kovar_exec_stack(const kovar_exec_rec_t* rec) { return rec ? rec->stack : NULL; }

void kovar_exec_promote(kovar_exec_rec_t* rec) {
    if (!rec || !rec->on_shared_stack) return;
    /* The running frames stay at the same virtual addresses; only ownership
     * changes, so no copy or pointer fixup is needed. */
    rec->on_shared_stack = false;
}

bool kovar_exec_thaw(kovar_exec_rec_t* rec, kovar_stack_t* stack) {
    if (!rec || !rec->frozen || !stack || rec->frozen_stack != stack) return false;
    memcpy(rec->frozen_base, rec->frozen_buf, rec->frozen_bytes);
    free(rec->frozen_buf);
    size_t bytes = rec->frozen_bytes;
    rec->frozen_buf = NULL;
    rec->frozen_bytes = 0;
    rec->frozen = false;
    rec->stack = stack;
    rec->on_shared_stack = true;
    kovar_stack_attach(stack, &rec->machine);
    kovar_stack_pool_note_thaw(rec->pool, bytes);
    return true;
}

void kovar_exec_attach(kovar_exec_rec_t* rec, void* owner, const kovar_exec_scheduler_ops_t* ops) {
    rec->owner = owner;
    rec->scheduler_ops = ops;
}

kovar_coro_t* kovar_exec_legacy_coro(kovar_exec_rec_t* rec) { return &rec->machine.coro; }
kovar_exec_rec_t* kovar_exec_from_legacy_coro(kovar_coro_t* coro) { return (kovar_exec_rec_t*)coro; }

kovar_exec_rec_t* kovar_exec_create_thread(kovar_coro_fn_t fn, void* arg) {
    return exec_create(false, fn, arg, NULL);
}

void kovar_exec_run_thread(kovar_exec_rec_t* rec) {
    kovar_exec_rec_t* root = bound_rec;
    bound_rec = rec;
    if (rec->machine.coro.fn) rec->machine.coro.fn(rec->machine.coro.arg);
    bound_rec = root;
    mark_done(rec);
}

void kovar_exec_dispose(kovar_exec_rec_t* rec) {
    if (rec->coroutine) {
        if (rec->frozen_buf) {
            free(rec->frozen_buf);
            rec->frozen_buf = NULL;
            rec->frozen = false;
        }
        /* A shared fixed-VA stack stays owned by its home worker until the
         * scheduler is destroyed. */
        if (!rec->on_shared_stack && rec->stack) kovar_stack_release(rec->pool, rec->stack);
        rec->stack = NULL;
    }
    kovar_exec_release(rec);
}

void kovar_exec_recycle(kovar_exec_rec_t* rec, kovar_exec_cache_t* cache) {
    if (!cache || !rec->stack || rec->freeze_eligible || !kovar_stack_can_cache_locally(rec->pool) ||
        atomic_load_explicit(&rec->refs, memory_order_acquire) != 1) {
        /* A stale waker may still retain the record after its stack is idle. */
        kovar_exec_dispose(rec);
        return;
    }
    bool full;
    kovar_os_mutex_lock(&cache->gate);
    kovar_exec_rec_t* head = cache->head;
    full = head && head->cache_depth == KOVAR_EXEC_CACHE_CAPACITY;
    if (!full) {
        rec->cache_next = head;
        rec->cache_depth = head ? head->cache_depth + 1 : 1;
        if (rec->pool) atomic_fetch_add_explicit(&rec->pool->carrier_cached, 1, memory_order_relaxed);
        cache->head = rec;
    }
    kovar_os_mutex_unlock(&cache->gate);
    if (full) kovar_exec_dispose(rec);
}

size_t kovar_exec_cache_clear(kovar_exec_cache_t* cache) {
    kovar_os_mutex_lock(&cache->gate);
    kovar_exec_rec_t* rec = cache->head;
    cache->head = NULL;
    kovar_os_mutex_unlock(&cache->gate);
    size_t count = 0;
    while (rec) {
        kovar_exec_rec_t* next = rec->cache_next;
        rec->cache_next = NULL;
        if (rec->pool) atomic_fetch_sub_explicit(&rec->pool->carrier_cached, 1, memory_order_relaxed);
        kovar_stack_release_uncached(rec->pool, rec->stack);
        kovar_exec_release(rec);
        rec = next;
        ++count;
    }
    return count;
}

void kovar_exec_entry(void) {
    kovar_exec_rec_t* rec = bound_rec;
    kovar_stack_first_entry(&rec->machine);
    if (rec->machine.coro.fn) rec->machine.coro.fn(rec->machine.coro.arg);
    rec->machine.coro.finished = true;
    kovar_stack_switch(&rec->machine, rec->scheduler, true);
    /* Only a pooled Win32 Fiber returns here, on its next lease. */
}

void kovar_carrier_copy_stack_bounds(kovar_machine_ctx_t* ctx) {
    const kovar_machine_ctx_t* active = NULL;
    if (kovar_carrier_on_coro_stack()) active = &bound_rec->machine;
    else if (systemstack_running) active = native_scheduler;
    if (active) {
        ctx->stack_bottom = active->stack_bottom;
        ctx->stack_bytes = active->stack_bytes;
        ctx->stack_limit = active->stack_limit;
    }
}

/* Copy the live slice of a parked fixed-VA execution stack into the heap. The
 * caller holds the carrier gate, so no foreign waker can publish the task
 * READY while the copy is in flight. */
static bool freeze_record(kovar_exec_rec_t* rec) {
#if KOVAR_CORO_FREEZE_SUPPORTED
    if (!rec->stack) return false;
    void* sp = kovar_stack_sp(&rec->machine);
    if (!sp) return false;
    uintptr_t low = (uintptr_t)kovar_stack_usable_low(rec->stack);
    uintptr_t top = (uintptr_t)kovar_stack_usable_top(rec->stack);
    uintptr_t start = (uintptr_t)sp;
#if defined(__x86_64__)
    /* The SysV red zone may hold live locals below the saved stack pointer. */
    const size_t redzone = 128;
#else
    const size_t redzone = 64;
#endif
    start = start > low + redzone ? start - redzone : low;
    start &= ~(uintptr_t)15;
    if (start > top) return false;
    size_t used = (size_t)(top - start);
    if (!used) return false;
    void* copy = malloc(used);
    if (!copy) return false;
    memcpy(copy, (void*)start, used);
    rec->frozen_stack = rec->stack;
    rec->frozen_base = (void*)start;
    rec->frozen_buf = copy;
    rec->frozen_bytes = used;
    rec->frozen = true;
    rec->stack = NULL;
    rec->on_shared_stack = false;
    kovar_stack_pool_note_freeze(rec->pool, used);
    return true;
#else
    (void)rec;
    return false;
#endif
}

bool kovar_exec_dispatch(kovar_exec_rec_t* rec, kovar_machine_ctx_t* scheduler) {
    kovar_os_mutex_lock(&rec->gate);
    if (rec->phase != KOVAR_CARRIER_READY) abort();
    rec->phase = KOVAR_CARRIER_RUNNING;
    rec->scheduler = scheduler;
    kovar_os_mutex_unlock(&rec->gate);

    kovar_exec_rec_t* root = bound_rec;
    kovar_machine_ctx_t* previous_native = native_scheduler;
    if (scheduler->native_stack) native_scheduler = scheduler;
    bound_rec = rec;
    kovar_stack_switch(scheduler, &rec->machine, false);
    /* The native dispatcher services requests directly, including those
     * from a coroutine nested inside another local scheduler. Keep the
     * task bound and resume it without a READY transition or migration. */
    while (systemstack_pending) {
        systemstack_request_t* request = systemstack_pending;
        systemstack_pending = NULL;
        kovar_exec_rec_t* caller = request->caller;
        kovar_exec_rec_t* previous_running = systemstack_running;
        systemstack_running = caller;
        /* An unhandled callback trap must stay on the native stack until it
         * terminates. A callback may create its own isolation boundary. */
        struct kovar_isolation_frame* boundary = caller->isolation.isolation_top;
        caller->isolation.isolation_top = NULL;
        request->result = request->fn(request->arg);
        caller->isolation.isolation_top = boundary;
        systemstack_running = previous_running;
        kovar_stack_switch(scheduler, &caller->machine, false);
    }
    native_scheduler = previous_native;
    bound_rec = root;
    if (rec->observer) rec->observer(rec->observer_arg, KOVAR_SWITCH_AFTER_RETURN);

    if (rec->machine.coro.finished) {
        mark_done(rec);
        return true;
    }

    kovar_os_mutex_lock(&rec->gate);
    bool ready = true;
    if (rec->phase == KOVAR_CARRIER_PARKING && !rec->pending_wake) {
        if (!rec->deadline_ns || kovar_monotonic_now_ns() < rec->deadline_ns) {
            if (rec->freeze_eligible && rec->on_shared_stack && rec->freeze_pin_depth == 0) {
                (void)freeze_record(rec);
            } else if (rec->stack && !rec->on_shared_stack && rec->pool &&
                       rec->pool->reclaim_watermark != KOVAR_STACK_RECLAIM_DISABLED) {
                void* sp = kovar_stack_sp(&rec->machine);
                size_t pages = kovar_stack_reclaim_below_sp(rec->stack, sp);
                if (pages) kovar_stack_pool_note_reclaim(rec->pool, pages);
            }
            rec->phase = KOVAR_CARRIER_PARKED;
            ready = false;
            if (rec->deadline_ns) {
                rec->scheduler_ops->deadline_add(rec->owner, rec->episode, rec->deadline_ns);
            }
        }
    }
    if (ready) {
        /* A freeze-eligible task may return RUNNING (yield), with a concurrent
         * pending wake, or after its deadline expired. It must not remain on
         * the shared fixed-VA stack while another task can be dispatched over
         * it. Freeze inline before publishing READY; if the copy is impossible
         * the scheduler promotes it off *shared instead. */
        if (rec->freeze_eligible && rec->on_shared_stack && rec->freeze_pin_depth == 0) {
            (void)freeze_record(rec);
        }
        rec->phase = KOVAR_CARRIER_READY;
    }
    kovar_os_mutex_unlock(&rec->gate);
    if (ready) rec->scheduler_ops->ready(rec->owner, rec);
    return false;
}

void kovar_carrier_yield(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec || !rec->coroutine) return;
    if (rec == systemstack_running) kovar_rt_fatal_trap("systemstack callback cannot suspend");
    if (kovar_trap_policy_active()) kovar_rt_fatal_trap("ErrorManager.decide cannot suspend");
    kovar_os_mutex_lock(&rec->gate);
    bool running = rec->phase == KOVAR_CARRIER_RUNNING;
    kovar_os_mutex_unlock(&rec->gate);
    if (running) kovar_stack_switch(&rec->machine, rec->scheduler, false);
}

void kovar_carrier_set_switch_observer(kovar_switch_observer_t observer, void* arg) {
    kovar_exec_rec_t* rec = kovar_current_carrier().carrier;
    rec->observer = observer;
    rec->observer_arg = arg;
}

bool kovar_carrier_is_coroutine(void) {
    return bound_rec && bound_rec->coroutine;
}

bool kovar_carrier_may_freeze(void) {
    kovar_exec_rec_t* rec = bound_rec;
    return rec && rec->coroutine && rec->freeze_eligible;
}

void kovar_coro_pin_freeze(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec || !rec->coroutine) return;
    ++rec->freeze_pin_depth;
}

void kovar_coro_unpin_freeze(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec || !rec->coroutine || rec->freeze_pin_depth <= 0) return;
    --rec->freeze_pin_depth;
}

kovar_wait_op_t* kovar_carrier_acquire_wait_op(bool* is_inline) {
    *is_inline = false;
    kovar_exec_rec_t* rec = bound_rec;
    kovar_wait_op_t* op;
    if (rec && rec->coroutine && !rec->inline_wait_op_used) {
        rec->inline_wait_op_used = true;
        op = &rec->inline_wait_op;
        *is_inline = true;
    } else {
        op = calloc(1, sizeof(*op));
        if (!op) return NULL;
    }
    if (!kovar_wait_op_init(op)) {
        if (*is_inline) rec->inline_wait_op_used = false;
        else free(op);
        return NULL;
    }
    return op;
}

void kovar_carrier_release_wait_op(kovar_wait_op_t* op, bool is_inline) {
    if (!op) return;
    kovar_wait_op_destroy(op);
    if (is_inline) {
        kovar_exec_rec_t* rec = bound_rec;
        if (rec && op == &rec->inline_wait_op) rec->inline_wait_op_used = false;
    } else {
        free(op);
    }
}

kovar_carrier_wait_node_t* kovar_carrier_inline_wait_node(void) {
    kovar_exec_rec_t* rec = bound_rec;
    if (!rec || !rec->coroutine) return NULL;
    kovar_carrier_wait_node_t* node = &rec->inline_wait_node;
    *node = (kovar_carrier_wait_node_t){0};
    return node;
}

kovar_carrier_phase_t kovar_carrier_waker_phase(kovar_carrier_waker_t waker) {
    if (waker.ops != &episode_ops) return KOVAR_CARRIER_DONE;
    kovar_exec_rec_t* rec = waker.target->carrier;
    kovar_os_mutex_lock(&rec->gate);
    kovar_carrier_phase_t phase = episode_matches(rec, waker.target) ? rec->phase : KOVAR_CARRIER_DONE;
    kovar_os_mutex_unlock(&rec->gate);
    return phase;
}
