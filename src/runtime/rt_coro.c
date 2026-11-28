#include "kovar/runtime/rt_internal.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

/* The caller-owned legacy ring retains its manual, FIFO drain semantics.
 * A drain owns its synchronization only while it can have parked tasks. */
typedef struct legacy_drain {
    kovar_task_mgr_t* mgr;
    struct legacy_drain* parent;
    kovar_os_mutex_t gate;
    kovar_os_cond_t changed;
    kovar_deadline_queue_t deadlines;
    kovar_exec_cache_t fibers;
} legacy_drain_t;

static KOVAR_THREAD_LOCAL legacy_drain_t* current_drain;

static legacy_drain_t* find_drain(const kovar_task_mgr_t* mgr) {
    for (legacy_drain_t* drain = current_drain; drain; drain = drain->parent) {
        if (drain->mgr == mgr) return drain;
    }
    return NULL;
}

static void ring_push(kovar_task_mgr_t* mgr, kovar_coro_t* coro) {
    mgr->queue[mgr->q_tail] = coro;
    mgr->q_tail = (mgr->q_tail + 1) % 256;
    ++mgr->q_count;
}

static kovar_coro_t* ring_pop(kovar_task_mgr_t* mgr) {
    kovar_coro_t* coro = mgr->queue[mgr->q_head];
    mgr->queue[mgr->q_head] = NULL;
    mgr->q_head = (mgr->q_head + 1) % 256;
    --mgr->q_count;
    return coro;
}

static void legacy_ready(void* owner, kovar_exec_rec_t* rec) {
    legacy_drain_t* drain = owner;
    kovar_os_mutex_lock(&drain->gate);
    ring_push(drain->mgr, kovar_exec_legacy_coro(rec));
    kovar_os_cond_signal(&drain->changed);
    kovar_os_mutex_unlock(&drain->gate);
}

static void legacy_deadline_add(void* owner, kovar_wake_target_t* target, uint64_t deadline_ns) {
    legacy_drain_t* drain = owner;
    kovar_os_mutex_lock(&drain->gate);
    kovar_deadline_insert(&drain->deadlines, target, deadline_ns);
    kovar_os_mutex_unlock(&drain->gate);
}

static void legacy_deadline_remove(void* owner, kovar_wake_target_t* target) {
    legacy_drain_t* drain = owner;
    kovar_os_mutex_lock(&drain->gate);
    kovar_deadline_remove(&drain->deadlines, target);
    kovar_os_mutex_unlock(&drain->gate);
}

static const kovar_exec_scheduler_ops_t legacy_ops = {
    legacy_ready, legacy_deadline_add, legacy_deadline_remove,
};

void kovar_coro_yield(void) { kovar_carrier_yield(); }

void kovar_task_mgr_init(kovar_task_mgr_t* mgr, kovar_conc_mode_t mode, size_t max_tasks) {
    memset(mgr, 0, sizeof(*mgr));
    mgr->mode = mode;
    mgr->max_tasks = (max_tasks > 0 && max_tasks <= 256) ? max_tasks : 256;
}

kovar_spawn_err_t kovar_task_mgr_spawn(kovar_task_mgr_t* mgr, kovar_coro_fn_t fn, void* arg) {
    if (!mgr || mgr->shutting_down) return KOVAR_SPAWN_SHUTTING_DOWN;
    if (mgr->active_tasks >= mgr->max_tasks) return KOVAR_SPAWN_OVERLOADED;
    if (!mgr->active_tasks && kovar_stack_slab_size()) {
        mgr->stack_pool = malloc(sizeof(*mgr->stack_pool));
        if (!mgr->stack_pool) return KOVAR_SPAWN_OVERLOADED;
        if (!kovar_stack_pool_init(mgr->stack_pool, 0, 0)) {
            free(mgr->stack_pool);
            mgr->stack_pool = NULL;
            return KOVAR_SPAWN_OVERLOADED;
        }
    }
    legacy_drain_t* drain = find_drain(mgr);
    kovar_exec_rec_t* rec = kovar_exec_create(fn, arg, mgr->stack_pool, drain ? &drain->fibers : NULL);
    if (!rec) {
        if (!mgr->active_tasks && mgr->stack_pool) {
            kovar_stack_pool_destroy(mgr->stack_pool);
            free(mgr->stack_pool);
            mgr->stack_pool = NULL;
        }
        return KOVAR_SPAWN_OVERLOADED;
    }

    if (drain) {
        kovar_exec_attach(rec, drain, &legacy_ops);
        kovar_os_mutex_lock(&drain->gate);
    }
    ring_push(mgr, kovar_exec_legacy_coro(rec));
    ++mgr->active_tasks;
    if (drain) kovar_os_mutex_unlock(&drain->gate);
    return KOVAR_SPAWN_OK;
}

void kovar_task_mgr_run_all(kovar_task_mgr_t* mgr) {
    if (!mgr || mgr->active_tasks == 0 || find_drain(mgr)) return;
    legacy_drain_t drain = {.mgr = mgr, .parent = current_drain};
    if (!kovar_exec_cache_init(&drain.fibers)) abort();
    if (!kovar_os_mutex_init(&drain.gate)) abort();
    if (!kovar_os_cond_init(&drain.changed)) abort();
    kovar_machine_ctx_t scheduler = {0};
    bool converted;
    if (!kovar_stack_enter_thread(&scheduler, &converted)) abort();

    current_drain = &drain;
    for (size_t i = 0; i < mgr->q_count; ++i) {
        kovar_coro_t* coro = mgr->queue[(mgr->q_head + i) % 256];
        kovar_exec_attach(kovar_exec_from_legacy_coro(coro), &drain, &legacy_ops);
    }

    kovar_os_mutex_lock(&drain.gate);
    while (mgr->active_tasks) {
        kovar_wake_target_t* target = kovar_deadline_pop(&drain.deadlines, kovar_monotonic_now_ns());
        if (target) {
            kovar_os_mutex_unlock(&drain.gate);
            kovar_deadline_deliver(target);
            kovar_os_mutex_lock(&drain.gate);
        } else if (mgr->q_count) {
            kovar_exec_rec_t* rec = kovar_exec_from_legacy_coro(ring_pop(mgr));
            kovar_os_mutex_unlock(&drain.gate);
            bool done = kovar_exec_dispatch(rec, &scheduler);
            if (done) kovar_exec_recycle(rec, &drain.fibers);
            kovar_os_mutex_lock(&drain.gate);
            if (done) --mgr->active_tasks;
        } else {
            kovar_os_cond_wait(&drain.changed, &drain.gate, kovar_deadline_next(&drain.deadlines));
        }
    }
    kovar_os_mutex_unlock(&drain.gate);
    kovar_exec_cache_clear(&drain.fibers);
    kovar_exec_cache_destroy(&drain.fibers);
    if (mgr->stack_pool) {
        kovar_stack_pool_destroy(mgr->stack_pool);
        free(mgr->stack_pool);
        mgr->stack_pool = NULL;
    }
    current_drain = drain.parent;
    kovar_stack_leave_thread(converted);
    kovar_os_cond_destroy(&drain.changed);
    kovar_os_mutex_destroy(&drain.gate);
}

void kovar_task_mgr_shutdown(kovar_task_mgr_t* mgr) {
    if (!mgr) return;
    mgr->shutting_down = true;
    kovar_task_mgr_run_all(mgr);
}

void kovar_chan_i64_init(kovar_chan_i64_t* ch, size_t cap) {
    memset(ch, 0, sizeof(*ch));
    ch->cap = cap > 0 ? cap : 1;
    ch->buf = (int64_t*)calloc(ch->cap, sizeof(int64_t));
}

void kovar_chan_i64_free(kovar_chan_i64_t* ch) {
    free(ch->buf);
    memset(ch, 0, sizeof(*ch));
}

bool kovar_chan_i64_try_send(kovar_chan_i64_t* ch, int64_t val) {
    if (!ch || ch->count >= ch->cap) return false;
    ch->buf[ch->tail] = val;
    ch->tail = (ch->tail + 1) % ch->cap;
    ++ch->count;
    return true;
}

bool kovar_chan_i64_try_recv(kovar_chan_i64_t* ch, int64_t* out) {
    if (!ch || ch->count == 0) return false;
    if (out) *out = ch->buf[ch->head];
    ch->head = (ch->head + 1) % ch->cap;
    --ch->count;
    return true;
}

static memory_order kovar_to_c11_order(kovar_mem_order_t o) {
    switch (o) {
        case KOVAR_MEM_RELAXED: return memory_order_relaxed;
        case KOVAR_MEM_ACQUIRE: return memory_order_acquire;
        case KOVAR_MEM_RELEASE: return memory_order_release;
        case KOVAR_MEM_ACQ_REL: return memory_order_acq_rel;
        default: return memory_order_seq_cst;
    }
}

kovar_task_stats_t kovar_task_mgr_stats(const kovar_task_mgr_t* mgr) {
    kovar_task_stats_t st = {0, 0, 0, 0};
    if (mgr) {
        legacy_drain_t* drain = find_drain(mgr);
        if (drain) kovar_os_mutex_lock(&drain->gate);
        st.active_tasks = mgr->active_tasks;
        st.spawned_total = mgr->q_count + mgr->active_tasks;
        if (drain) kovar_os_mutex_unlock(&drain->gate);
    }
    return st;
}

int64_t kovar_atomic_i64_load(const kovar_atomic_i64_t* a, kovar_mem_order_t order) {
    return atomic_load_explicit((const _Atomic int64_t*)&a->value, kovar_to_c11_order(order));
}

void kovar_atomic_i64_store(kovar_atomic_i64_t* a, int64_t val, kovar_mem_order_t order) {
    atomic_store_explicit((_Atomic int64_t*)&a->value, val, kovar_to_c11_order(order));
}

int64_t kovar_atomic_i64_fetch_add(kovar_atomic_i64_t* a, int64_t delta, kovar_mem_order_t order) {
    return atomic_fetch_add_explicit((_Atomic int64_t*)&a->value, delta, kovar_to_c11_order(order));
}

bool kovar_atomic_i64_cas(kovar_atomic_i64_t* a, int64_t* expected, int64_t desired, kovar_mem_order_t order) {
    return atomic_compare_exchange_strong_explicit(
        (_Atomic int64_t*)&a->value, expected, desired,
        kovar_to_c11_order(order), memory_order_relaxed);
}
