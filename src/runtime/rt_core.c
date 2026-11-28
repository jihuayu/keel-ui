#include "kovar/runtime/rt_core.h"
#include "kovar/runtime/rt_internal.h"
#include "kovar/runtime/rt_sim.h"
#include "kovar/runtime/rt_test.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if !defined(KOVAR_WASM_MINIMAL)
#include "kovar/runtime/rt_collections.h"
#include "kovar/runtime/rt_debug.h"
#include <inttypes.h>
#include <stdarg.h>
#if defined(_WIN32)
#include <windows.h>
#endif
#endif

#define BUDGET_CLOSED (UINT32_C(1) << 31)

/* Keep public struct storage and alignment identical in C and C++. */
static atomic_flag domain_gate = ATOMIC_FLAG_INIT;
static atomic_flag test_alloc_gate = ATOMIC_FLAG_INIT;

static void lock_gate(atomic_flag* gate) {
    while (atomic_flag_test_and_set_explicit(gate, memory_order_acquire)) {}
}

static void unlock_gate(atomic_flag* gate) {
    atomic_flag_clear_explicit(gate, memory_order_release);
}

static void scoped_slot_cleanup(void* ctx, kovar_cleanup_reason_t reason) {
    (void)reason;
    kovar_scoped_slot_t* slot = ctx;
    if (slot->dispose) slot->dispose(slot);
}

static kovar_scoped_slot_t* scoped_slot_find(kovar_scoped_slot_id_t id) {
    for (kovar_cleanup_node_t* node = kovar_cleanup_top(); node; node = node->prev) {
        if (!node->armed || node->fn != scoped_slot_cleanup) continue;
        kovar_scoped_slot_t* slot = node->ctx;
        if (slot->id == id) return slot;
    }
    return NULL;
}

void kovar_scoped_slot_push(kovar_scoped_slot_t* slot, kovar_scoped_slot_id_t id,
                           const void* value, void (*dispose)(kovar_scoped_slot_t*)) {
    for (kovar_cleanup_node_t* node = kovar_cleanup_top(); node; node = node->prev) {
        if (node == &slot->cleanup) kovar_rt_fatal_trap("scoped slot already active");
    }
    slot->id = id;
    slot->value = value;
    slot->dispose = dispose;
    kovar_cleanup_push(&slot->cleanup, KOVAR_CLEANUP_KIND_EVIDENCE, scoped_slot_cleanup, slot);
}

void kovar_scoped_slot_pop(kovar_scoped_slot_t* slot) {
    if (scoped_slot_find(slot->id) != slot) kovar_rt_fatal_trap("scoped slot pop out of order");
    kovar_cleanup_remove(&slot->cleanup);
    scoped_slot_cleanup(slot, KOVAR_CLEANUP_NORMAL);
}

const void* kovar_scoped_slot_current(kovar_scoped_slot_id_t id) {
    kovar_scoped_slot_t* slot = scoped_slot_find(id);
    return slot ? slot->value : NULL;
}

kovar_attenuation_cap_t kovar_cap_intersect(kovar_attenuation_cap_t captured, kovar_attenuation_cap_t caller) {
    return (kovar_attenuation_cap_t){captured.mask & caller.mask};
}

kovar_attenuation_cap_t kovar_cap_current(void) {
    const kovar_domain_t* domain = kovar_current_frame()->domain;
    kovar_attenuation_cap_t ceiling = domain ? domain->capability_ceiling
                                           : (kovar_attenuation_cap_t){UINT64_MAX};
    const kovar_attenuation_cap_t* scoped = kovar_scoped_slot_current(KOVAR_SCOPED_SLOT_CAPABILITY);
    if (scoped) ceiling = kovar_cap_intersect(*scoped, ceiling);
    if (kovar_scoped_slot_current(KOVAR_SCOPED_SLOT_NET_EGRESS)) {
        ceiling.mask &= ~(uint64_t)KOVAR_CAP_UNRESTRICTED_EGRESS;
    }
    return ceiling;
}

kovar_attenuation_cap_t kovar_cap_snapshot(void) {
    kovar_attenuation_cap_t cap = kovar_cap_current();
    if (!(cap.mask & KOVAR_CAP_UNRESTRICTED_EGRESS)) {
        cap.mask &= ~(uint64_t)KOVAR_CAP_NET_EGRESS;
    }
    return cap;
}

static void cap_scope_push(kovar_cap_scope_t* scope, kovar_attenuation_cap_t cap,
                           void (*dispose)(kovar_scoped_slot_t*)) {
    scope->previous = kovar_cap_current();
    scope->effective = kovar_cap_intersect(cap, scope->previous);
    kovar_scoped_slot_push(&scope->slot, KOVAR_SCOPED_SLOT_CAPABILITY, &scope->effective, dispose);
}

void kovar_cap_scope_push(kovar_cap_scope_t* scope, kovar_attenuation_cap_t captured) {
    cap_scope_push(scope, captured, NULL);
}

void kovar_cap_scope_pop(kovar_cap_scope_t* scope) {
    kovar_scoped_slot_pop(&scope->slot);
}

static void cap_scope_free(kovar_scoped_slot_t* slot) { free(slot); }

kovar_attenuation_cap_t kovar_cap_push_attenuated(kovar_attenuation_cap_t cap) {
    kovar_cap_scope_t* scope = malloc(sizeof(*scope));
    if (!scope) kovar_rt_fatal_trap("capability scope allocation failed");
    cap_scope_push(scope, cap, cap_scope_free);
    return scope->previous;
}

void kovar_cap_pop(kovar_attenuation_cap_t prev) {
    kovar_scoped_slot_t* slot = scoped_slot_find(KOVAR_SCOPED_SLOT_CAPABILITY);
    if (!slot || slot->dispose != cap_scope_free || ((kovar_cap_scope_t*)slot)->previous.mask != prev.mask) {
        kovar_rt_fatal_trap("capability pop does not match active scope");
    }
    kovar_scoped_slot_pop(slot);
}

bool kovar_cap_require(uint64_t bit) {
    return (kovar_cap_current().mask & bit) == bit;
}

void kovar_budget_ledger_init(kovar_budget_ledger_t* ledger, kovar_budget_ledger_t* parent, int64_t limit) {
    ledger->parent = parent;
    atomic_init(&ledger->used, 0);
    atomic_init(&ledger->direct_used, 0);
    ledger->limit = limit > 0 ? limit : 0;
}

static bool budget_reserve(kovar_budget_ledger_t* ledger, int64_t bytes) {
    int64_t used = atomic_load_explicit(&ledger->used, memory_order_relaxed);
    do {
        if (bytes > ledger->limit - used) return false;
    } while (!atomic_compare_exchange_weak_explicit(&ledger->used, &used, used + bytes,
                                                     memory_order_relaxed, memory_order_relaxed));
    return true;
}

static void budget_unreserve(kovar_budget_ledger_t* first, const kovar_budget_ledger_t* end, int64_t bytes) {
    for (; first != end; first = first->parent) {
        atomic_fetch_sub_explicit(&first->used, bytes, memory_order_relaxed);
    }
}

bool kovar_budget_ledger_try_charge(kovar_budget_ledger_t* ledger, int64_t bytes) {
    if (!ledger || bytes < 0) return false;
    for (kovar_budget_ledger_t* entry = ledger; entry; entry = entry->parent) {
        if (!budget_reserve(entry, bytes)) {
            budget_unreserve(ledger, entry, bytes);
            return false;
        }
    }
    /* Only completed reservations can be released at this ledger. */
    atomic_fetch_add_explicit(&ledger->direct_used, bytes, memory_order_release);
    return true;
}

bool kovar_budget_ledger_release(kovar_budget_ledger_t* ledger, int64_t bytes) {
    if (!ledger || bytes < 0) return false;
    int64_t used = atomic_load_explicit(&ledger->direct_used, memory_order_relaxed);
    do {
        if (bytes > used) return false;
    } while (!atomic_compare_exchange_weak_explicit(&ledger->direct_used, &used, used - bytes,
                                                     memory_order_acquire, memory_order_relaxed));
    budget_unreserve(ledger, NULL, bytes);
    return true;
}

int64_t kovar_budget_ledger_used(const kovar_budget_ledger_t* ledger) {
    return ledger ? atomic_load_explicit(&ledger->used, memory_order_relaxed) : 0;
}

int64_t kovar_budget_ledger_remaining(const kovar_budget_ledger_t* ledger) {
    if (!ledger) return 0;
    int64_t remaining = INT64_MAX;
    for (; ledger; ledger = ledger->parent) {
        int64_t available = ledger->limit - kovar_budget_ledger_used(ledger);
        if (available < remaining) remaining = available;
    }
    return remaining;
}

void kovar_domain_boot(kovar_domain_t* dom, uint64_t domain_id, int64_t budget_bytes, uint64_t rng_seed) {
    kovar_domain_boot_with_cap(dom, domain_id, budget_bytes, rng_seed,
                              (kovar_attenuation_cap_t){UINT64_MAX});
}

void kovar_domain_boot_with_cap(kovar_domain_t* dom, uint64_t domain_id, int64_t budget_bytes,
                               uint64_t rng_seed, kovar_attenuation_cap_t ceiling) {
    memset(dom, 0, sizeof(*dom));
    dom->capability_ceiling = ceiling;
    dom->domain_id = domain_id;
    dom->rng_seed = rng_seed ? rng_seed : 0x517CC1B727220A95ULL;
    dom->root_budget_bytes = budget_bytes;
    kovar_budget_ledger_init(&dom->budget_ledger, NULL, budget_bytes > 0 ? budget_bytes : INT64_MAX);
    dom->accepting_tasks = true;
}

bool kovar_domain_accepts_tasks(const kovar_domain_t* dom) {
    if (!dom) return false;
    lock_gate(&domain_gate);
    bool accepting = dom->accepting_tasks;
    unlock_gate(&domain_gate);
    return accepting;
}

int64_t kovar_domain_budget_used(const kovar_domain_t* dom) {
    if (!dom) return 0;
    lock_gate(&domain_gate);
    int64_t used = dom->budget_users ? 0 : kovar_budget_ledger_used(&dom->budget_ledger);
    unlock_gate(&domain_gate);
    return used;
}

bool kovar_domain_on_shutdown(kovar_domain_t* dom, kovar_shutdown_phase_t phase,
                             kovar_shutdown_fn fn, void* ctx) {
    if (!dom || !fn || phase < KOVAR_SHUTDOWN_CLOSE_ADMISSION ||
        phase > KOVAR_SHUTDOWN_DESTROY_ROOT_MEM) return false;
    lock_gate(&domain_gate);
    bool added = dom->accepting_tasks &&
                 dom->shutdown_hook_count < KOVAR_DOMAIN_MAX_SHUTDOWN_HOOKS;
    if (added) {
        size_t i = dom->shutdown_hook_count++;
        dom->shutdown_hooks[i].phase = phase;
        dom->shutdown_hooks[i].fn = fn;
        dom->shutdown_hooks[i].ctx = ctx;
    }
    unlock_gate(&domain_gate);
    return added;
}

void kovar_domain_shutdown(kovar_domain_t* dom) {
    if (!dom) return;
    lock_gate(&domain_gate);
    bool first = dom->accepting_tasks;
    dom->accepting_tasks = false;
    unlock_gate(&domain_gate);
    if (!first) return;

    for (kovar_shutdown_phase_t phase = KOVAR_SHUTDOWN_CLOSE_ADMISSION;
         phase <= KOVAR_SHUTDOWN_DESTROY_ROOT_MEM; ++phase) {
        for (size_t i = 0; i < dom->shutdown_hook_count; ++i) {
            if (dom->shutdown_hooks[i].phase == phase) {
                dom->shutdown_hooks[i].fn(dom, phase, dom->shutdown_hooks[i].ctx);
            }
        }
        if (phase == KOVAR_SHUTDOWN_DESTROY_ROOT_MEM) {
            lock_gate(&domain_gate);
            dom->budget_users = BUDGET_CLOSED;
            dom->used_budget_bytes = 0;
            unlock_gate(&domain_gate);
        }
        dom->shutdown_phases[dom->shutdown_count++] = phase;
    }
}

void kovar_task_scope_init(kovar_task_scope_t* scope, kovar_domain_t* dom,
                          int64_t parent_deadline_ns, int64_t timeout_ns, int64_t budget_limit) {
    memset(scope, 0, sizeof(*scope));
    scope->domain = dom;
    scope->budget_limit = budget_limit;
    kovar_budget_ledger_init(&scope->budget_ledger, dom ? &dom->budget_ledger : NULL,
                            budget_limit > 0 ? budget_limit : INT64_MAX);
    if (timeout_ns > 0) {
        uint64_t now = kovar_monotonic_now_ns();
        int64_t cand = now > (uint64_t)(INT64_MAX - timeout_ns)
            ? INT64_MAX : (int64_t)now + timeout_ns;
        scope->deadline_ns = (parent_deadline_ns > 0 && parent_deadline_ns < cand) ? parent_deadline_ns : cand;
    } else {
        scope->deadline_ns = parent_deadline_ns;
    }
}

static bool task_budget_adjust(kovar_task_scope_t* scope, int64_t bytes, bool release) {
    kovar_domain_t* dom = scope->domain;
    lock_gate(&domain_gate);
    bool adjusted = (!dom || !dom->budget_users) &&
        (release ? kovar_budget_ledger_release(&scope->budget_ledger, bytes)
                 : kovar_budget_ledger_try_charge(&scope->budget_ledger, bytes));
    if (adjusted) {
        scope->budget_used = kovar_budget_ledger_used(&scope->budget_ledger);
        if (dom) dom->used_budget_bytes = kovar_budget_ledger_used(&dom->budget_ledger);
    }
    unlock_gate(&domain_gate);
    return adjusted;
}

bool kovar_task_budget_charge(kovar_task_scope_t* scope, int64_t bytes) {
    return !scope || bytes <= 0 || task_budget_adjust(scope, bytes, false);
}

bool kovar_task_budget_release(kovar_task_scope_t* scope, int64_t bytes) {
    return !scope || bytes <= 0 || task_budget_adjust(scope, bytes, true);
}

enum { FATAL_EMPTY, FATAL_READY, FATAL_EMITTED };
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "fatal packet requires lock-free publication");
static _Atomic unsigned int fatal_state;
static _Atomic(kovar_os_thread_id_t) fatal_owner;
static kovar_fatal_packet_t fatal_packet;

static void fatal_copy(char* dst, size_t capacity, const char* src) {
    size_t i = 0;
    if (src) {
        while (i + 1 < capacity && src[i]) {
            dst[i] = src[i];
            ++i;
        }
    }
    dst[i] = '\0';
}

static bool record_fatal(const char* kind, const char* message, const kovar_trap_info_t* info,
                         uint64_t domain_id, uint64_t task_id) {
    kovar_os_thread_id_t tid = kovar_os_thread_id();
    kovar_os_thread_id_t expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&fatal_owner, &expected, tid,
                                                  memory_order_relaxed, memory_order_relaxed)) return false;
    fatal_copy(fatal_packet.kind, sizeof(fatal_packet.kind), kind);
    fatal_copy(fatal_packet.message, sizeof(fatal_packet.message), message);
    fatal_packet.domain_id = domain_id;
    _Static_assert(sizeof(tid) <= sizeof(fatal_packet.thread_id), "unsupported OS thread ID width");
    memcpy(&fatal_packet.thread_id, &tid, sizeof(tid));
    fatal_packet.task_id = task_id;
    fatal_packet.timestamp_ns = kovar_monotonic_now_ns();
    if (info) {
        fatal_packet.trap_kind = info->kind;
        uint32_t capacity = sizeof(fatal_packet.pcs) / sizeof(fatal_packet.pcs[0]);
        fatal_packet.pc_count = info->pc_count < capacity ? info->pc_count : capacity;
        memcpy(fatal_packet.pcs, info->pcs, fatal_packet.pc_count * sizeof(info->pcs[0]));
        fatal_packet.holding_shared_lock = info->holding_shared_lock;
    }
    atomic_store_explicit(&fatal_state, FATAL_READY, memory_order_release);
    return true;
}

bool kovar_rt_record_fatal_packet(const char* kind, const char* message,
                                 uint64_t domain_id, uint64_t task_id) {
    return record_fatal(kind, message, NULL, domain_id, task_id);
}

bool kovar_rt_record_fatal_trap(const char* kind, const kovar_trap_info_t* info,
                              uint64_t domain_id, uint64_t task_id) {
    return record_fatal(kind, info->message, info, domain_id, task_id);
}

const kovar_fatal_packet_t* kovar_rt_get_fatal_packet(void) {
    return atomic_load_explicit(&fatal_state, memory_order_acquire) >= FATAL_READY
        ? &fatal_packet : NULL;
}

void kovar_rt_mark_fatal_emitted(void) {
    if (atomic_load_explicit(&fatal_owner, memory_order_relaxed) == kovar_os_thread_id() &&
        atomic_load_explicit(&fatal_state, memory_order_relaxed) == FATAL_READY) {
        atomic_store_explicit(&fatal_state, FATAL_EMITTED, memory_order_release);
    }
}

bool kovar_rt_wait_fatal_emitted(void) {
    kovar_os_thread_id_t owner = atomic_load_explicit(&fatal_owner, memory_order_relaxed);
    if (!owner || owner == kovar_os_thread_id()) return false;
    uint64_t start = kovar_monotonic_now_ns();
    while (atomic_load_explicit(&fatal_state, memory_order_acquire) != FATAL_EMITTED) {
        if (kovar_monotonic_now_ns() - start >= UINT64_C(500000000)) return false;
#if defined(_WIN32)
        Sleep(1);
#else
        nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
#endif
    }
    return true;
}

void kovar_rt_reset_fatal_packet_for_test(void) {
    memset(&fatal_packet, 0, sizeof(fatal_packet));
    atomic_store_explicit(&fatal_state, FATAL_EMPTY, memory_order_relaxed);
    atomic_store_explicit(&fatal_owner, 0, memory_order_relaxed);
}

void kovar_rt_enter_shared_write_lock(void) {
    ++kovar_current_frame()->shared_write_lock_depth;
}

void kovar_rt_exit_shared_write_lock(void) {
    kovar_context_frame_t* frame = kovar_current_frame();
    if (frame->shared_write_lock_depth > 0) --frame->shared_write_lock_depth;
}

kovar_trap_action_t kovar_rt_evaluate_trap(const char* kind, const char* msg) {
    (void)kind;
    (void)msg;
    if (kovar_current_frame()->shared_write_lock_depth > 0) {
        return KOVAR_TRAP_POISON_AND_ABORT;
    }
    return KOVAR_TRAP_ISOLATE_TASK;
}

void kovar_manual_clock_init(kovar_manual_clock_t* clk, int64_t start_ns) {
    memset(clk, 0, sizeof(*clk));
    clk->now_ns = start_ns;
    clk->next_timer_id = 1;
}

int64_t kovar_manual_clock_now(const kovar_manual_clock_t* clk) {
    return clk ? clk->now_ns : 0;
}

static int64_t time_add_delay(int64_t now, int64_t delay) {
    if (delay <= 0) return now;
    return now > INT64_MAX - delay ? INT64_MAX : now + delay;
}

uint64_t kovar_manual_clock_schedule_timer(kovar_manual_clock_t* clk, int64_t delay_ns,
                                          void (*cb)(void*), void* ctx) {
    if (!clk || !clk->next_timer_id || clk->timer_count == sizeof(clk->timers) / sizeof(clk->timers[0])) {
        return 0;
    }
    int64_t fire_at = time_add_delay(clk->now_ns, delay_ns);
    size_t pos = clk->timer_count++;
    while (pos > 0 && clk->timers[pos - 1].fire_at_ns > fire_at) {
        clk->timers[pos] = clk->timers[pos - 1];
        --pos;
    }
    uint64_t id = clk->next_timer_id++;
    clk->timers[pos] = (kovar_timer_entry_t){fire_at, cb, ctx, false, id};
    return id;
}

bool kovar_manual_clock_schedule(kovar_manual_clock_t* clk, int64_t delay_ns, void (*cb)(void*), void* ctx) {
    return kovar_manual_clock_schedule_timer(clk, delay_ns, cb, ctx) != 0;
}

static void clock_remove_timer(kovar_manual_clock_t* clk, size_t index) {
    --clk->timer_count;
    memmove(&clk->timers[index], &clk->timers[index + 1],
            (clk->timer_count - index) * sizeof(clk->timers[0]));
}

bool kovar_manual_clock_cancel(kovar_manual_clock_t* clk, uint64_t timer_id) {
    if (!clk || !timer_id) return false;
    for (size_t i = 0; i < clk->timer_count; ++i) {
        if (clk->timers[i].id == timer_id) {
            clock_remove_timer(clk, i);
            return true;
        }
    }
    return false;
}

size_t kovar_manual_clock_advance(kovar_manual_clock_t* clk, int64_t delta_ns) {
    if (!clk || delta_ns < 0 || clk->advancing) return 0;
    int64_t until = time_add_delay(clk->now_ns, delta_ns);
    clk->advancing = true;
    size_t fired = 0;
    while (clk->timer_count && clk->timers[0].fire_at_ns <= until) {
        kovar_timer_entry_t timer = clk->timers[0];
        clock_remove_timer(clk, 0);
        clk->now_ns = timer.fire_at_ns;
        if (timer.cb) timer.cb(timer.ctx);
        ++fired;
    }
    clk->now_ns = until;
    clk->advancing = false;
    return fired;
}

void kovar_test_domain_init(kovar_test_domain_t* td, uint64_t seed) {
#if !defined(KOVAR_WASM_MINIMAL)
    kovar_alloc_track_start_from_env();
#endif
    memset(td, 0, sizeof(*td));
    td->seed = seed;
    td->rng_state = seed ? seed : 0x9e3779b97f4a7c15ULL;
    kovar_manual_clock_init(&td->clock, 0);
    kovar_domain_boot(&td->domain, seed ? seed : 1, 0, seed);
}

uint64_t kovar_test_domain_rng_next(kovar_test_domain_t* td) {
    uint64_t x = td->rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    td->rng_state = x;
    return x * 0x2545f4914f6cdd1dULL;
}

#if !defined(KOVAR_WASM_MINIMAL)
static const char* const alloc_track_categories[] = {
    "chunk", "island", "iobuf", "cold_err", "heap", "pin",
};

#define ALLOC_TRACK_HAS_LIVE (UINT32_C(1) << 31)
#define ALLOC_TRACK_INDEX_MASK (KOVAR_ALLOC_TRACK_CAP - 1)
#define ALLOC_TRACK_INSTRUMENTED (KOVAR_ALLOC_TRACK_HEAP | KOVAR_ALLOC_TRACK_CHUNK | \
                                  KOVAR_ALLOC_TRACK_ISLAND | KOVAR_ALLOC_TRACK_COLD_ERR)

typedef struct {
    kovar_alloc_track_entry_t entry;
    const kovar_domain_t* domain;
    uint32_t key_category;
} alloc_track_slot_t;

static atomic_uint_least32_t alloc_track_mask;
static atomic_flag alloc_track_gate = ATOMIC_FLAG_INIT;
static alloc_track_slot_t alloc_track_slots[KOVAR_ALLOC_TRACK_CAP];
static size_t alloc_track_live;
static uint64_t alloc_track_unattributed;
static uint64_t alloc_track_start_ns;
static uint32_t alloc_track_generation;
static uint32_t alloc_track_missing;

static uint32_t alloc_track_flags(void) {
    return atomic_load_explicit(&alloc_track_mask, memory_order_relaxed);
}

static void alloc_track_publish(uint32_t categories) {
    atomic_store_explicit(&alloc_track_mask, categories | (alloc_track_live ? ALLOC_TRACK_HAS_LIVE : 0),
                          memory_order_relaxed);
}

static const char* alloc_track_category_name(uint32_t category) {
    for (size_t i = 0; i < sizeof(alloc_track_categories) / sizeof(alloc_track_categories[0]); ++i) {
        if (category == (1u << i)) return alloc_track_categories[i];
    }
    return NULL;
}

bool kovar_alloc_track_enable(const char* category) {
    if (!category) return false;
    uint32_t mask = 0;
    if (strcmp(category, "all") == 0) {
        mask = KOVAR_ALLOC_TRACK_ALL;
    } else {
        for (size_t i = 0; i < sizeof(alloc_track_categories) / sizeof(alloc_track_categories[0]); ++i) {
            if (strcmp(category, alloc_track_categories[i]) == 0) mask = 1u << i;
        }
    }
    if (!mask) return false;
    lock_gate(&alloc_track_gate);
    if (!alloc_track_start_ns) alloc_track_start_ns = kovar_monotonic_now_ns();
    alloc_track_missing |= mask & ~ALLOC_TRACK_INSTRUMENTED;
    alloc_track_publish(mask);
    unlock_gate(&alloc_track_gate);
    return true;
}

void kovar_alloc_track_start_from_env(void) {
    const char* category = getenv("KOVAR_TRACK_ALLOC");
    if (category && *category) (void)kovar_alloc_track_enable(category);
}

void kovar_alloc_track_disable(void) {
    lock_gate(&alloc_track_gate);
    alloc_track_publish(0);
    unlock_gate(&alloc_track_gate);
}

void kovar_alloc_track_reset(void) {
    lock_gate(&alloc_track_gate);
    memset(alloc_track_slots, 0, sizeof(alloc_track_slots));
    alloc_track_live = 0;
    alloc_track_unattributed = 0;
    uint32_t mask = alloc_track_flags() & KOVAR_ALLOC_TRACK_ALL;
    alloc_track_missing = mask & ~ALLOC_TRACK_INSTRUMENTED;
    alloc_track_start_ns = mask ? kovar_monotonic_now_ns() : 0;
    alloc_track_publish(mask);
    unlock_gate(&alloc_track_gate);
}

static size_t alloc_track_home(uint64_t id) {
    id ^= id >> 33;
    id *= UINT64_C(0xff51afd7ed558ccd);
    id ^= id >> 33;
    return (size_t)id & ALLOC_TRACK_INDEX_MASK;
}

/* Runtime resources own their address until their record is removed. Manual
 * records use a separate key space and carry a caller-supplied generation. */
static size_t alloc_track_find(uint64_t id, uint32_t generation, uint32_t key_category) {
    size_t index = alloc_track_home(id);
    for (size_t probes = 0; probes < KOVAR_ALLOC_TRACK_CAP; ++probes) {
        const alloc_track_slot_t* slot = &alloc_track_slots[index];
        if (!slot->entry.category ||
            (slot->entry.resource_id == id && slot->key_category == key_category &&
             (key_category || slot->entry.generation == generation))) return index;
        index = (index + 1) & ALLOC_TRACK_INDEX_MASK;
    }
    return KOVAR_ALLOC_TRACK_CAP;
}

static void alloc_track_remove(size_t hole) {
    uint32_t mask = alloc_track_flags() & KOVAR_ALLOC_TRACK_ALL;
    /* Shift entries whose probe chain crosses the hole, including wraparound. */
    size_t index = (hole + 1) & ALLOC_TRACK_INDEX_MASK;
    for (size_t probes = 1; probes < KOVAR_ALLOC_TRACK_CAP && alloc_track_slots[index].entry.category;
         ++probes, index = (index + 1) & ALLOC_TRACK_INDEX_MASK) {
        size_t home = alloc_track_home(alloc_track_slots[index].entry.resource_id);
        if (((hole - home) & ALLOC_TRACK_INDEX_MASK) < ((index - home) & ALLOC_TRACK_INDEX_MASK)) {
            alloc_track_slots[hole] = alloc_track_slots[index];
            hole = index;
        }
    }
    alloc_track_slots[hole] = (alloc_track_slot_t){0};
    if (--alloc_track_live == 0) alloc_track_publish(mask);
}

static void alloc_track_insert(size_t index, uint64_t id, uint32_t generation, uint32_t category,
                               size_t bytes, uint64_t owner, const kovar_domain_t* domain,
                               uint32_t key_category) {
    if (index == KOVAR_ALLOC_TRACK_CAP) {
        ++alloc_track_unattributed;
        return;
    }
    alloc_track_slot_t* slot = &alloc_track_slots[index];
    if (slot->entry.category) return;  /* Preserve the creation site and current owner. */
    *slot = (alloc_track_slot_t){{id, generation, category, bytes, owner, owner, {0}}, domain, key_category};
#if defined(_WIN32)
    void* pcs[KOVAR_ALLOC_TRACK_MAX_PCS];
    unsigned count = CaptureStackBackTrace(1, KOVAR_ALLOC_TRACK_MAX_PCS, pcs, NULL);
    for (unsigned i = 0; i < count; ++i) slot->entry.create_site_pcs[i] = (uintptr_t)pcs[i];
#else
    uint64_t pcs[KOVAR_ALLOC_TRACK_MAX_PCS];
    size_t count = kovar_debug_capture_pcs(pcs, KOVAR_ALLOC_TRACK_MAX_PCS);
    for (size_t i = 0; i < count; ++i) slot->entry.create_site_pcs[i] = (uintptr_t)pcs[i];
#endif
    if (++alloc_track_live == 1) alloc_track_publish(alloc_track_flags() & KOVAR_ALLOC_TRACK_ALL);
}

void kovar_alloc_track_record(uint64_t resource_id, uint32_t generation, uint32_t category,
                             size_t bytes, uint64_t owner_task) {
    if (!(alloc_track_flags() & category & KOVAR_ALLOC_TRACK_ALL) ||
        !alloc_track_category_name(category)) return;
    lock_gate(&alloc_track_gate);
    if (alloc_track_flags() & category) {
        alloc_track_insert(alloc_track_find(resource_id, generation, 0), resource_id, generation,
                           category, bytes, owner_task, NULL, 0);
    }
    unlock_gate(&alloc_track_gate);
}

static void alloc_track_release(uint64_t resource_id, uint32_t generation, uint32_t key_category) {
    if (!(alloc_track_flags() & ALLOC_TRACK_HAS_LIVE)) return;
    lock_gate(&alloc_track_gate);
    size_t index = alloc_track_find(resource_id, generation, key_category);
    if (index < KOVAR_ALLOC_TRACK_CAP && alloc_track_slots[index].entry.category) alloc_track_remove(index);
    unlock_gate(&alloc_track_gate);
}

void kovar_alloc_track_release(uint64_t resource_id, uint32_t generation) {
    alloc_track_release(resource_id, generation, 0);
}

static void alloc_track_transfer(uint64_t resource_id, uint32_t generation, uint32_t key_category,
                                 uint64_t new_owner_task) {
    if (!(alloc_track_flags() & ALLOC_TRACK_HAS_LIVE)) return;
    lock_gate(&alloc_track_gate);
    size_t index = alloc_track_find(resource_id, generation, key_category);
    if (index < KOVAR_ALLOC_TRACK_CAP && alloc_track_slots[index].entry.category) {
        alloc_track_slots[index].entry.owner_task = new_owner_task;
    }
    unlock_gate(&alloc_track_gate);
}

void kovar_alloc_track_transfer(uint64_t resource_id, uint32_t generation, uint64_t new_owner_task) {
    alloc_track_transfer(resource_id, generation, 0, new_owner_task);
}

size_t kovar_alloc_track_snapshot(kovar_alloc_track_summary_t* out,
                                kovar_alloc_track_entry_t* entries, size_t cap) {
    lock_gate(&alloc_track_gate);
    kovar_alloc_track_summary_t summary = {
        alloc_track_flags() & KOVAR_ALLOC_TRACK_ALL, alloc_track_live, 0, alloc_track_unattributed,
    };
    size_t copied = 0;
    for (size_t i = 0; i < KOVAR_ALLOC_TRACK_CAP; ++i) {
        const kovar_alloc_track_entry_t* entry = &alloc_track_slots[i].entry;
        if (!entry->category) continue;
        if (entry->owner_task != entry->create_owner_task) ++summary.transferred_count;
        if (entries && copied < cap) entries[copied++] = *entry;
    }
    unlock_gate(&alloc_track_gate);
    if (out) *out = summary;
    return copied;
}

static void alloc_track_record_in_domain(const kovar_domain_t* domain, const void* resource,
                                        uint32_t category, size_t bytes) {
    lock_gate(&alloc_track_gate);
    if (alloc_track_flags() & category) {
        uint64_t id = (uintptr_t)resource;
        if (++alloc_track_generation == 0) ++alloc_track_generation;
        alloc_track_insert(alloc_track_find(id, 0, category), id, alloc_track_generation,
                           category, bytes, (uintptr_t)kovar_carrier_bound(), domain, category);
    }
    unlock_gate(&alloc_track_gate);
}

void kovar_alloc_track_domain_record(const void* resource, uint32_t category, size_t bytes) {
    if (!(alloc_track_flags() & category & KOVAR_ALLOC_TRACK_ALL) ||
        !alloc_track_category_name(category)) return;
    alloc_track_record_in_domain(kovar_current_frame()->domain, resource, category, bytes);
}

void kovar_alloc_track_domain_release(const void* resource, uint32_t category) {
    alloc_track_release((uintptr_t)resource, 0, category);
}

void kovar_alloc_track_domain_transfer(const void* resource, uint32_t category) {
    alloc_track_transfer((uintptr_t)resource, 0, category, (uintptr_t)kovar_carrier_bound());
}

static void alloc_track_heap_resize(uint64_t old_id, uint64_t new_id, size_t bytes) {
    size_t index = alloc_track_find(old_id, 0, KOVAR_ALLOC_TRACK_HEAP);
    if (index < KOVAR_ALLOC_TRACK_CAP && alloc_track_slots[index].entry.category) {
        alloc_track_slots[index].entry.bytes = bytes;
        if (old_id != new_id) {
            alloc_track_slot_t moved = alloc_track_slots[index];
            alloc_track_remove(index);
            moved.entry.resource_id = new_id;
            size_t destination = alloc_track_find(new_id, 0, KOVAR_ALLOC_TRACK_HEAP);
            alloc_track_slots[destination] = moved;
            if (++alloc_track_live == 1) alloc_track_publish(alloc_track_flags() & KOVAR_ALLOC_TRACK_ALL);
        }
    }
}
#endif

static void test_domain_adjust_allocations(kovar_test_domain_t* td, int count_delta,
                                           size_t old_size, size_t new_size) {
    lock_gate(&test_alloc_gate);
    if (count_delta > 0) ++td->live_allocations;
    if (count_delta < 0) --td->live_allocations;
    td->allocated_bytes = td->allocated_bytes - old_size + new_size;
    unlock_gate(&test_alloc_gate);
}

static void* test_domain_alloc(void* ctx, kovar_layout_t layout, kovar_alloc_err_t* err) {
    kovar_test_domain_t* td = ctx;
    kovar_allocator_t inner = kovar_system_allocator();
    void* ptr = inner.alloc(inner.ctx, layout, err);
    if (ptr) {
        test_domain_adjust_allocations(td, 1, 0, layout.size);
#if !defined(KOVAR_WASM_MINIMAL)
        if (alloc_track_flags() & KOVAR_ALLOC_TRACK_HEAP)
            alloc_track_record_in_domain(&td->domain, ptr, KOVAR_ALLOC_TRACK_HEAP, layout.size);
#endif
    }
    return ptr;
}

static bool test_domain_try_resize(void* ctx, void* ptr, size_t old_size, size_t align, size_t new_size) {
    kovar_allocator_t inner = kovar_system_allocator();
    if (!inner.try_resize(inner.ctx, ptr, old_size, align, new_size)) return false;
    test_domain_adjust_allocations(ctx, 0, old_size, new_size);
#if !defined(KOVAR_WASM_MINIMAL)
    if (alloc_track_flags() & ALLOC_TRACK_HAS_LIVE) {
        lock_gate(&alloc_track_gate);
        alloc_track_heap_resize((uintptr_t)ptr, (uintptr_t)ptr, new_size);
        unlock_gate(&alloc_track_gate);
    }
#endif
    return true;
}

static void test_domain_free(void* ctx, void* ptr, size_t size, size_t align) {
    if (!ptr) return;
    kovar_test_domain_t* td = ctx;
    kovar_allocator_t inner = kovar_system_allocator();
#if !defined(KOVAR_WASM_MINIMAL)
    kovar_alloc_track_domain_release(ptr, KOVAR_ALLOC_TRACK_HEAP);
#endif
    inner.free(inner.ctx, ptr, size, align);
    test_domain_adjust_allocations(td, -1, size, 0);
}

static void* test_domain_realloc(void* ctx, void* ptr, size_t old_size, size_t align,
                                 size_t new_size, kovar_alloc_err_t* err) {
    if (!new_size) {
        test_domain_free(ctx, ptr, old_size, align);
        if (err) *err = KOVAR_ALLOC_OK;
        return NULL;
    }
    if (!ptr) return test_domain_alloc(ctx, (kovar_layout_t){new_size, align}, err);
    kovar_allocator_t inner = kovar_system_allocator();
#if !defined(KOVAR_WASM_MINIMAL)
    uint64_t old_id = (uintptr_t)ptr;
    /* Keep another allocation from recording the old address before this
     * entry has moved. The underlying system allocator has no track hooks. */
    bool tracking = (alloc_track_flags() & ALLOC_TRACK_HAS_LIVE) != 0;
    if (tracking) lock_gate(&alloc_track_gate);
#endif
    void* replacement = inner.realloc(inner.ctx, ptr, old_size, align, new_size, err);
#if !defined(KOVAR_WASM_MINIMAL)
    if (tracking) {
        if (replacement) alloc_track_heap_resize(old_id, (uintptr_t)replacement, new_size);
        unlock_gate(&alloc_track_gate);
    }
#endif
    if (replacement) test_domain_adjust_allocations(ctx, 0, old_size, new_size);
    return replacement;
}

kovar_allocator_t kovar_test_domain_allocator(kovar_test_domain_t* td) {
    return (kovar_allocator_t){td, test_domain_alloc, test_domain_try_resize,
                              test_domain_realloc, test_domain_free};
}

void kovar_test_domain_watch_scheduler(kovar_test_domain_t* td, kovar_ws_sched_t* scheduler) {
    td->scheduler = scheduler;
}

typedef struct {
    int64_t live_objects, open_handles, active_tasks, budget_bytes;
    size_t scheduled_tasks, live_stacks, live_allocations, allocated_bytes, pending_timers;
} test_domain_metrics_t;

static test_domain_metrics_t test_domain_metrics(const kovar_test_domain_t* td) {
    test_domain_metrics_t m = {0};
    if (!td) return m;
    lock_gate(&test_alloc_gate);
    m.live_allocations = td->live_allocations;
    m.allocated_bytes = td->allocated_bytes;
    unlock_gate(&test_alloc_gate);
    m.live_objects = td->live_objects;
    m.open_handles = td->open_handles;
    m.active_tasks = td->active_tasks;
    m.budget_bytes = kovar_domain_budget_used(&td->domain);
    m.pending_timers = td->clock.timer_count;
    if (td->scheduler) {
        m.scheduled_tasks = kovar_ws_sched_stats(td->scheduler).active_tasks;
        m.live_stacks = kovar_ws_sched_stack_stats(td->scheduler).live_stacks;
    }
    return m;
}

static bool test_domain_is_clean(test_domain_metrics_t m) {
    return !m.live_objects && !m.open_handles && !m.active_tasks && !m.live_allocations &&
           !m.allocated_bytes && !m.budget_bytes && !m.scheduled_tasks && !m.live_stacks && !m.pending_timers;
}

bool kovar_test_domain_audit(const kovar_test_domain_t* td, char* err_buf, size_t err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    test_domain_metrics_t m = test_domain_metrics(td);
    if (test_domain_is_clean(m)) return true;
    if (err_buf && err_cap) {
        snprintf(err_buf, err_cap,
                 "TestDomain resource leak: live_objects=%lld open_handles=%lld active_tasks=%lld "
                 "scheduled_tasks=%zu live_stacks=%zu live_allocations=%zu allocated_bytes=%zu "
                 "budget_bytes=%lld pending_timers=%zu",
                 (long long)m.live_objects, (long long)m.open_handles, (long long)m.active_tasks,
                 m.scheduled_tasks, m.live_stacks, m.live_allocations, m.allocated_bytes,
                 (long long)m.budget_bytes, m.pending_timers);
    }
    return false;
}

#if !defined(KOVAR_WASM_MINIMAL)
typedef struct {
    char* out;
    size_t cap;
    size_t len;
} rt_json_writer_t;

static void rt_json_append(rt_json_writer_t* w, const char* fmt, ...) {
    size_t remaining = w->out && w->len < w->cap ? w->cap - w->len : 0;
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(remaining ? w->out + w->len : NULL, remaining, fmt, args);
    va_end(args);
    if (n > 0) w->len += (size_t)n;
}

static void rt_json_build_id(char out[KOVAR_DEBUG_IMAGE_BUILD_ID_SIZE]) {
    kovar_debug_image_record_t images[KOVAR_CRASH_MAX_IMAGES];
    size_t count = kovar_debug_snapshot_images(images, KOVAR_CRASH_MAX_IMAGES);
    out[0] = 0;
    for (size_t i = 0; i < count; ++i) {
        const char* id = images[i].build_id;
        if (!(images[i].flags & KOVAR_DEBUG_IMAGE_MAIN)) continue;
        size_t len = strspn(id, "0123456789abcdefABCDEF");
        if (id[len] == 0) memcpy(out, id, len + 1);
        break;
    }
}

static void rt_json_envelope(rt_json_writer_t* w, const char* build_id, const char* status) {
    rt_json_append(w, "{\"schema_version\":1,\"build_id\":");
    if (*build_id) rt_json_append(w, "\"%s\"", build_id);
    else rt_json_append(w, "null");
    rt_json_append(w, ",\"status\":\"%s\",\"coverage\":{", status);
}

size_t kovar_test_domain_audit_json(const kovar_test_domain_t* td, char* out, size_t cap) {
    rt_json_writer_t w = {out, cap, 0};
    char build_id[KOVAR_DEBUG_IMAGE_BUILD_ID_SIZE];
    rt_json_build_id(build_id);
    test_domain_metrics_t m = test_domain_metrics(td);
    lock_gate(&alloc_track_gate);
    size_t attributed = 0;
    size_t attributed_heap = 0;
    bool missing_pcs = false;
    for (size_t i = 0; td && alloc_track_live && i < KOVAR_ALLOC_TRACK_CAP; ++i) {
        const alloc_track_slot_t* slot = &alloc_track_slots[i];
        if (slot->domain != &td->domain) continue;
        ++attributed;
        attributed_heap += slot->entry.category == KOVAR_ALLOC_TRACK_HEAP;
        if (!slot->entry.create_site_pcs[0]) missing_pcs = true;
    }
    bool missing_sites = m.live_allocations > attributed_heap;
    bool partial = !*build_id || missing_sites || missing_pcs || alloc_track_unattributed || alloc_track_missing;
    rt_json_envelope(&w, build_id, !td ? "unavailable" : partial ? "partial" : "ok");
    rt_json_append(&w, "\"window\":{\"start_mono_ns\":%" PRIu64 ",\"end_mono_ns\":%" PRIu64
                       "},\"shard_epochs\":[],\"dropped\":%" PRIu64 ",\"missing\":[",
                   alloc_track_start_ns, kovar_monotonic_now_ns(), alloc_track_unattributed);
    const char* missing[] = {!td ? "test_domain" : NULL, !*build_id ? "build_id" : NULL,
                            missing_sites ? "heap_sites" : NULL, missing_pcs ? "create_site_pcs" : NULL,
                            alloc_track_unattributed ? "saturated_tracker" : NULL};
    const char* separator = "";
    for (size_t i = 0; i < sizeof(missing) / sizeof(missing[0]); ++i) {
        if (!missing[i]) continue;
        rt_json_append(&w, "%s\"%s\"", separator, missing[i]);
        separator = ",";
    }
    for (size_t i = 0; i < sizeof(alloc_track_categories) / sizeof(alloc_track_categories[0]); ++i) {
        if (!(alloc_track_missing & (1u << i))) continue;
        rt_json_append(&w, "%s\"uninstrumented_%s\"", separator, alloc_track_categories[i]);
        separator = ",";
    }
    rt_json_append(&w, "]},\"data\":{\"clean\":%s,\"metrics\":{"
                       "\"live_objects\":%" PRId64 ",\"open_handles\":%" PRId64 ",\"active_tasks\":%" PRId64
                       ",\"scheduled_tasks\":%zu,\"live_stacks\":%zu,\"live_allocations\":%zu"
                       ",\"allocated_bytes\":%zu,\"budget_bytes\":%" PRId64 ",\"pending_timers\":%zu"
                       "},\"unattributed_count\":%" PRIu64 ",\"live_sites\":[",
                   !td ? "null" : test_domain_is_clean(m) && !attributed ? "true" : "false",
                   m.live_objects, m.open_handles, m.active_tasks, m.scheduled_tasks, m.live_stacks,
                   m.live_allocations, m.allocated_bytes, m.budget_bytes, m.pending_timers,
                   alloc_track_unattributed);
    separator = "";
    for (size_t i = 0; td && attributed && i < KOVAR_ALLOC_TRACK_CAP; ++i) {
        const alloc_track_slot_t* slot = &alloc_track_slots[i];
        if (slot->domain != &td->domain) continue;
        const kovar_alloc_track_entry_t* entry = &slot->entry;
        rt_json_append(&w, "%s{\"resource_id\":%" PRIu64 ",\"generation\":%" PRIu32
                           ",\"category\":\"%s\",\"bytes\":%zu,\"owner_task\":%" PRIu64
                           ",\"create_owner_task\":%" PRIu64 ",\"transferred\":%s,\"create_site_pcs\":[",
                       separator, entry->resource_id, entry->generation, alloc_track_category_name(entry->category),
                       entry->bytes, entry->owner_task, entry->create_owner_task,
                       entry->owner_task != entry->create_owner_task ? "true" : "false");
        for (size_t j = 0; j < KOVAR_ALLOC_TRACK_MAX_PCS && entry->create_site_pcs[j]; ++j) {
            rt_json_append(&w, "%s\"0x%" PRIxPTR "\"", j ? "," : "", entry->create_site_pcs[j]);
        }
        rt_json_append(&w, "]}");
        separator = ",";
    }
    unlock_gate(&alloc_track_gate);
    rt_json_append(&w, "]}}");
    return w.len;
}

static uint64_t test_seed_from_environment(uint64_t seed) {
    const char* value = getenv("KOVAR_SIM_SEED");
    if (!value || !*value) return seed;
    uint64_t parsed = 0;
    for (; *value; ++value) {
        if (*value < '0' || *value > '9' || parsed > (UINT64_MAX - (unsigned)(*value - '0')) / 10)
            return seed;
        parsed = parsed * 10 + (unsigned)(*value - '0');
    }
    return parsed;
}

static FILE* open_test_evidence(void) {
    const char* path = getenv("KOVAR_TEST_EVIDENCE_OUT");
    return path && *path ? fopen(path, "a") : NULL;
}

void kovar_rt_ephemeral_probe_hit(const int64_t* values, uint32_t count, uint32_t limit) {
    static _Atomic uint32_t hits;
    if (count > KOVAR_EPHEMERAL_PROBE_FIELDS || limit > KOVAR_EPHEMERAL_PROBE_HITS) return;
    uint32_t current = atomic_load_explicit(&hits, memory_order_relaxed);
    do {
        if (current >= limit) return;
    } while (!atomic_compare_exchange_weak_explicit(&hits, &current, current + 1,
                                                   memory_order_relaxed, memory_order_relaxed));
    const char* path = getenv("KOVAR_EPHEMERAL_PROBE_OUT");
    FILE* output = path && *path ? fopen(path, "ab") : NULL;
    if (!output) return;
    kovar_ephemeral_probe_hit_t hit = {.mono_ns = kovar_monotonic_now_ns(), .count = count};
    memcpy(hit.values, values, count * sizeof(*values));
    (void)fwrite(&hit, sizeof(hit), 1, output);
    fclose(output);
}

int64_t kovar_std_test_domain_create(uint64_t seed) {
    kovar_test_domain_t* td = malloc(sizeof(*td));
    if (!td) return 0;
    kovar_test_domain_init(td, test_seed_from_environment(seed));
    kovar_context_frame_t* frame = kovar_current_frame();
    td->prev_domain = frame ? frame->domain : NULL;
    if (frame) frame->domain = &td->domain;
    return (int64_t)(intptr_t)td;
}

void kovar_std_test_domain_destroy(int64_t domain) {
    kovar_test_domain_t* td = (kovar_test_domain_t*)(intptr_t)domain;
    if (!td) return;
    if (getenv("KOVAR_TRACK_ALLOC")) {
        FILE* evidence = open_test_evidence();
        if (evidence) {
            const char* report = kovar_std_test_domain_audit_json(domain);
            fprintf(evidence, "{\"kind\":\"domain_audit\",\"report\":%s}\n", *report ? report : "null");
            fclose(evidence);
        }
    }
    kovar_domain_shutdown(&td->domain);
    kovar_context_frame_t* frame = kovar_current_frame();
    if (frame && frame->domain == &td->domain) frame->domain = td->prev_domain;
    free(td);
}

uint64_t kovar_std_test_domain_rng_next(int64_t domain) {
    return kovar_test_domain_rng_next((kovar_test_domain_t*)(intptr_t)domain);
}

int32_t kovar_std_test_domain_audit(int64_t domain) {
    return kovar_test_domain_audit((const kovar_test_domain_t*)(intptr_t)domain, NULL, 0);
}

const char* kovar_std_test_domain_audit_json(int64_t domain) {
    const kovar_test_domain_t* td = (const kovar_test_domain_t*)(intptr_t)domain;
    /* Allow for changes to the process-wide coverage counters between calls.
     * The caller has already quiesced all operations on this domain. */
    size_t len = kovar_test_domain_audit_json(td, NULL, 0) + 256;
    char* json = kovar_rt_alloc_cstr(len);
    return json && kovar_test_domain_audit_json(td, json, len + 1) <= len ? json : "";
}

int32_t kovar_std_test_domain_track_alloc(const char* category) {
    return kovar_alloc_track_enable(category);
}

void kovar_std_test_domain_stop_tracking(void) {
    kovar_alloc_track_disable();
}

int64_t kovar_std_test_domain_clock(int64_t domain) {
    kovar_test_domain_t* td = (kovar_test_domain_t*)(intptr_t)domain;
    return td ? (int64_t)(intptr_t)&td->clock : 0;
}

int64_t kovar_std_test_domain_clock_create(int64_t start_ns) {
    kovar_manual_clock_t* clock = malloc(sizeof(*clock));
    if (clock) kovar_manual_clock_init(clock, start_ns);
    return (int64_t)(intptr_t)clock;
}

void kovar_std_test_domain_clock_destroy(int64_t clock) {
    free((void*)(intptr_t)clock);
}

int64_t kovar_std_test_domain_clock_now(int64_t clock) {
    return kovar_manual_clock_now((const kovar_manual_clock_t*)(intptr_t)clock);
}

int64_t kovar_std_test_domain_clock_advance(int64_t clock, int64_t delta_ns) {
    return (int64_t)kovar_manual_clock_advance((kovar_manual_clock_t*)(intptr_t)clock, delta_ns);
}

uint64_t kovar_std_test_domain_clock_schedule(int64_t clock, int64_t delay_ns) {
    return kovar_manual_clock_schedule_timer((kovar_manual_clock_t*)(intptr_t)clock, delay_ns, NULL, NULL);
}

uint64_t kovar_std_test_domain_clock_schedule_callback(int64_t clock, int64_t delay_ns,
                                                      void (*on_fire)(void*)) {
    return kovar_manual_clock_schedule_timer((kovar_manual_clock_t*)(intptr_t)clock, delay_ns, on_fire, NULL);
}

int32_t kovar_std_test_domain_clock_cancel(int64_t clock, uint64_t timer) {
    return kovar_manual_clock_cancel((kovar_manual_clock_t*)(intptr_t)clock, timer);
}
#endif

int64_t kovar_black_box_i64(int64_t v) {
    volatile int64_t sink = v;
    return sink;
}

static int cmp_i64_asc(const void* a, const void* b) {
    int64_t va = *(const int64_t*)a;
    int64_t vb = *(const int64_t*)b;
    return (va > vb) - (va < vb);
}

kovar_bench_stats_t kovar_bench_compute_percentiles(int64_t* samples_ns, size_t count) {
    kovar_bench_stats_t st = {count, 0, 0, 0};
    if (!samples_ns || count == 0) return st;
    qsort(samples_ns, count, sizeof(int64_t), cmp_i64_asc);
    st.p50_ns = samples_ns[(count * 50) / 100];
    st.p99_ns = samples_ns[(count * 99) / 100];
    st.p999_ns = samples_ns[(count * 999) / 1000];
    return st;
}

bool kovar_fuzz_run(uint64_t seed, size_t iterations, kovar_fuzz_target_fn fn, uint64_t* failing_iter) {
    uint64_t state = seed ? seed : 0xdeadbeefcafeULL;
    for (size_t i = 0; i < iterations; ++i) {
        kovar_test_domain_t td;
        kovar_test_domain_init(&td, seed ^ (uint64_t)i);
        uint8_t buf[32];
        size_t len = (size_t)(kovar_test_domain_rng_next(&td) % sizeof(buf)) + 1;
        for (size_t j = 0; j < len; ++j) {
            state ^= state << 13; state ^= state >> 7; state ^= state << 17;
            buf[j] = (uint8_t)(state & 0xFF);
        }
        if (!fn(buf, len, &td)) {
            if (failing_iter) *failing_iter = (uint64_t)i;
            return false;
        }
        if (!kovar_test_domain_audit(&td, NULL, 0)) {
            if (failing_iter) *failing_iter = (uint64_t)i;
            return false;
        }
    }
    return true;
}

enum sim_trace_kind {
    SIM_TRACE_INIT = 1, SIM_TRACE_SPAWN, SIM_TRACE_PARTITION, SIM_TRACE_DROP_RATE,
    SIM_TRACE_SEND, SIM_TRACE_DELIVER, SIM_TRACE_DROP, SIM_TRACE_CRASH, SIM_TRACE_REBOOT,
    SIM_TRACE_STORAGE_CREATE, SIM_TRACE_STORAGE_WRITE, SIM_TRACE_STORAGE_FILE_SYNC,
    SIM_TRACE_STORAGE_DIR_SYNC, SIM_TRACE_STORAGE_CRASH,
};

#define SIM_HASH_OFFSET UINT64_C(14695981039346656037)
#define SIM_HASH_PRIME UINT64_C(1099511628211)

static void sim_hash_bytes(uint64_t* hash, const uint8_t* bytes, size_t count) {
    for (size_t i = 0; i < count; ++i) *hash = (*hash ^ bytes[i]) * SIM_HASH_PRIME;
}

static void sim_hash_u64(uint64_t* hash, uint64_t value) {
    /* A canonical byte order keeps the trace independent of ABI and padding. */
    for (unsigned i = 0; i < 8; ++i) {
        *hash = (*hash ^ (value & UINT64_C(255))) * SIM_HASH_PRIME;
        value >>= 8;
    }
}

static void sim_trace(kovar_sim_universe_t* u, enum sim_trace_kind kind,
                      uint64_t first, uint64_t second, uint64_t third) {
    sim_hash_u64(&u->trace_hash, kind);
    sim_hash_u64(&u->trace_hash, (uint64_t)u->now_ns);
    sim_hash_u64(&u->trace_hash, first);
    sim_hash_u64(&u->trace_hash, second);
    sim_hash_u64(&u->trace_hash, third);
}

void kovar_sim_storage_init(kovar_sim_storage_t* st) {
    memset(st, 0, sizeof(*st));
    st->trace_hash = SIM_HASH_OFFSET;
}

int kovar_sim_storage_create(kovar_sim_storage_t* st, const char* name) {
    if (!st || !name || st->file_count >= KOVAR_SIM_MAX_FILES) return -1;
    int fd = (int)st->file_count++;
    kovar_sim_file_t* f = &st->files[fd];
    memset(f, 0, sizeof(*f));
    strncpy(f->name, name, sizeof(f->name) - 1);
    f->exists_pending = true;
    f->exists_durable = false;  // Not durable until fsync_dir!
    sim_hash_u64(&st->trace_hash, SIM_TRACE_STORAGE_CREATE);
    sim_hash_u64(&st->trace_hash, (uint64_t)fd);
    sim_hash_bytes(&st->trace_hash, (const uint8_t*)f->name, sizeof(f->name));
    return fd;
}

bool kovar_sim_storage_write_page(kovar_sim_storage_t* st, int fd, size_t page_idx, const uint8_t* data_4k) {
    if (!st || fd < 0 || (size_t)fd >= st->file_count || page_idx >= KOVAR_SIM_MAX_PAGES || !data_4k) return false;
    kovar_sim_file_t* f = &st->files[fd];
    if (!f->exists_pending && !f->exists_durable) return false;
    memcpy(f->dirty_pages[page_idx], data_4k, KOVAR_SIM_PAGE_SIZE);
    f->page_dirty[page_idx] = true;
    sim_hash_u64(&st->trace_hash, SIM_TRACE_STORAGE_WRITE);
    sim_hash_u64(&st->trace_hash, (uint64_t)fd);
    sim_hash_u64(&st->trace_hash, page_idx);
    sim_hash_bytes(&st->trace_hash, data_4k, KOVAR_SIM_PAGE_SIZE);
    return true;
}

bool kovar_sim_storage_read_page(const kovar_sim_storage_t* st, int fd, size_t page_idx, uint8_t* out_4k) {
    if (!st || fd < 0 || (size_t)fd >= st->file_count || page_idx >= KOVAR_SIM_MAX_PAGES || !out_4k) return false;
    const kovar_sim_file_t* f = &st->files[fd];
    if (!f->exists_pending && !f->exists_durable) return false;
    if (f->page_dirty[page_idx]) memcpy(out_4k, f->dirty_pages[page_idx], KOVAR_SIM_PAGE_SIZE);
    else memcpy(out_4k, f->durable_pages[page_idx], KOVAR_SIM_PAGE_SIZE);
    return true;
}

void kovar_sim_storage_fsync_file(kovar_sim_storage_t* st, int fd) {
    if (!st || fd < 0 || (size_t)fd >= st->file_count) return;
    kovar_sim_file_t* f = &st->files[fd];
    if (!f->exists_pending && !f->exists_durable) return;
    sim_hash_u64(&st->trace_hash, SIM_TRACE_STORAGE_FILE_SYNC);
    sim_hash_u64(&st->trace_hash, (uint64_t)fd);
    for (size_t p = 0; p < KOVAR_SIM_MAX_PAGES; ++p) {
        if (f->page_dirty[p]) {
            memcpy(f->durable_pages[p], f->dirty_pages[p], KOVAR_SIM_PAGE_SIZE);
            f->page_dirty[p] = false;
        }
    }
}

void kovar_sim_storage_fsync_dir(kovar_sim_storage_t* st) {
    if (!st) return;
    sim_hash_u64(&st->trace_hash, SIM_TRACE_STORAGE_DIR_SYNC);
    for (size_t i = 0; i < st->file_count; ++i) {
        if (st->files[i].exists_pending) st->files[i].exists_durable = true;
    }
}

void kovar_sim_storage_crash_and_reboot(kovar_sim_storage_t* st) {
    if (!st) return;
    sim_hash_u64(&st->trace_hash, SIM_TRACE_STORAGE_CRASH);
    for (size_t i = 0; i < st->file_count; ++i) {
        kovar_sim_file_t* f = &st->files[i];
        // Drop unsynced directory entries and all dirty (un-fsync'd) pages
        f->exists_pending = f->exists_durable;
        for (size_t p = 0; p < KOVAR_SIM_MAX_PAGES; ++p) {
            if (f->page_dirty[p]) {
                memcpy(f->dirty_pages[p], f->durable_pages[p], KOVAR_SIM_PAGE_SIZE);
                f->page_dirty[p] = false;
            }
        }
    }
}

bool kovar_sim_storage_file_exists(const kovar_sim_storage_t* st, const char* name) {
    if (!st || !name) return false;
    for (size_t i = 0; i < st->file_count; ++i) {
        if ((st->files[i].exists_durable || st->files[i].exists_pending) &&
            strcmp(st->files[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

void kovar_sim_universe_init(kovar_sim_universe_t* u, uint64_t seed, int64_t max_drift_ns) {
    memset(u, 0, sizeof(*u));
    u->seed = seed;
    u->rng_state = seed ? seed : 0x517cc1b727220a95ULL;
    u->max_drift_ns = max_drift_ns;
    u->trace_hash = SIM_HASH_OFFSET;
    sim_trace(u, SIM_TRACE_INIT, seed, (uint64_t)max_drift_ns, 0);
}

uint64_t kovar_sim_rng_next(kovar_sim_universe_t* u) {
    uint64_t x = u->rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    u->rng_state = x;
    return x * 0x2545f4914f6cdd1dULL;
}

kovar_node_proxy_t kovar_sim_spawn_node(kovar_sim_universe_t* u, kovar_sim_storage_t* storage) {
    kovar_node_proxy_t proxy = {0, 0};
    if (!u || u->node_count >= KOVAR_SIM_MAX_NODES) return proxy;
    uint32_t nid = (uint32_t)u->node_count++;
    kovar_sim_node_t* n = &u->nodes[nid];
    n->node_id = nid;
    n->domain_id = 1000ULL + nid;
    n->clock_drift_ns = u->max_drift_ns > 0 ? (int64_t)(kovar_sim_rng_next(u) % (uint64_t)u->max_drift_ns) : 0;
    n->crashed = false;
    n->storage = storage;
    n->incarnation = 1;
    proxy.node_id = nid;
    proxy.domain_id = n->domain_id;
    sim_trace(u, SIM_TRACE_SPAWN, nid, n->domain_id, (uint64_t)n->clock_drift_ns);
    return proxy;
}

int64_t kovar_sim_node_clock_ns(const kovar_sim_universe_t* u, uint32_t node_id) {
    if (!u || node_id >= u->node_count) return 0;
    return time_add_delay(u->now_ns, u->nodes[node_id].clock_drift_ns);
}

void kovar_sim_net_partition(kovar_sim_universe_t* u, uint32_t src, uint32_t dst, bool blocked) {
    if (!u || src >= KOVAR_SIM_MAX_NODES || dst >= KOVAR_SIM_MAX_NODES) return;
    u->partitioned[src][dst] = blocked;
    sim_trace(u, SIM_TRACE_PARTITION, src, dst, blocked);
}

#define SIM_DROP_SCALE UINT32_C(1000000)

bool kovar_sim_net_set_drop_rate(kovar_sim_universe_t* u, uint32_t src, uint32_t dst, uint32_t drop_ppm) {
    if (!u || src >= KOVAR_SIM_MAX_NODES || dst >= KOVAR_SIM_MAX_NODES || drop_ppm > SIM_DROP_SCALE) return false;
    u->drop_ppm[src][dst] = drop_ppm;
    sim_trace(u, SIM_TRACE_DROP_RATE, src, dst, drop_ppm);
    return true;
}

bool kovar_sim_net_send(kovar_sim_universe_t* u, uint32_t src, uint32_t dst,
                       int64_t base_latency_ns, int64_t jitter_ns,
                       int64_t payload, kovar_sim_deliver_fn cb, void* ctx) {
    if (!u || src >= u->node_count || dst >= u->node_count ||
        u->event_count >= KOVAR_SIM_MAX_EVENTS) return false;
    int64_t jitter = jitter_ns > 0 ? (int64_t)(kovar_sim_rng_next(u) % (uint64_t)jitter_ns) : 0;
    int64_t deliver_at = time_add_delay(time_add_delay(u->now_ns, base_latency_ns), jitter);
    size_t pos = u->event_count++;
    while (pos > 0 && u->events[pos - 1].deliver_at_ns > deliver_at) {
        u->events[pos] = u->events[pos - 1];
        --pos;
    }
    const kovar_sim_node_t* from = &u->nodes[src];
    const kovar_sim_node_t* to = &u->nodes[dst];
    u->events[pos] = (kovar_sim_event_t){deliver_at, src, dst, payload, cb, ctx, true,
                                       from->incarnation, to->incarnation, !from->crashed && !to->crashed};
    sim_trace(u, SIM_TRACE_SEND, src, dst, (uint64_t)payload);
    sim_hash_u64(&u->trace_hash, (uint64_t)deliver_at);
    return true;
}

void kovar_sim_crash_node(kovar_sim_universe_t* u, uint32_t node_id) {
    if (!u || node_id >= u->node_count || u->nodes[node_id].crashed) return;
    kovar_sim_node_t* node = &u->nodes[node_id];
    node->crashed = true;
    ++node->incarnation;
    if (node->storage) {
        kovar_sim_storage_crash_and_reboot(node->storage);
    }
    sim_trace(u, SIM_TRACE_CRASH, node_id, node->incarnation,
              node->storage ? node->storage->trace_hash : 0);
}

bool kovar_sim_reboot_node(kovar_sim_universe_t* u, uint32_t node_id) {
    if (!u || node_id >= u->node_count || !u->nodes[node_id].crashed) return false;
    kovar_sim_node_t* node = &u->nodes[node_id];
    node->crashed = false;
    sim_trace(u, SIM_TRACE_REBOOT, node_id, node->incarnation,
              node->storage ? node->storage->trace_hash : 0);
    return true;
}

typedef enum { SIM_DROP_NONE, SIM_DROP_NODE, SIM_DROP_PARTITION, SIM_DROP_SEEDED } sim_drop_reason_t;

static sim_drop_reason_t sim_drop_reason(kovar_sim_universe_t* u, const kovar_sim_event_t* ev) {
    const kovar_sim_node_t* src = &u->nodes[ev->src_node];
    const kovar_sim_node_t* dst = &u->nodes[ev->dst_node];
    if (!ev->endpoints_online || src->crashed || dst->crashed ||
        src->incarnation != ev->src_incarnation || dst->incarnation != ev->dst_incarnation) {
        return SIM_DROP_NODE;
    }
    if (u->partitioned[ev->src_node][ev->dst_node]) return SIM_DROP_PARTITION;
    uint32_t rate = u->drop_ppm[ev->src_node][ev->dst_node];
    if (rate && kovar_sim_rng_next(u) % SIM_DROP_SCALE < rate) return SIM_DROP_SEEDED;
    return SIM_DROP_NONE;
}

size_t kovar_sim_run_until_idle(kovar_sim_universe_t* u) {
    if (!u || u->running) return 0;
    u->running = true;
    size_t processed = 0;
    while (u->event_count) {
        kovar_sim_event_t ev = u->events[0];
        --u->event_count;
        memmove(u->events, u->events + 1, u->event_count * sizeof(u->events[0]));
        u->now_ns = ev.deliver_at_ns;
        sim_drop_reason_t reason = sim_drop_reason(u, &ev);
        if (reason != SIM_DROP_NONE) {
            sim_trace(u, SIM_TRACE_DROP, ev.src_node, ev.dst_node, (uint64_t)ev.payload);
            sim_hash_u64(&u->trace_hash, reason);
            u->dropped_count++;
            continue;
        }
        sim_trace(u, SIM_TRACE_DELIVER, ev.src_node, ev.dst_node, (uint64_t)ev.payload);
        u->delivered_count++;
        processed++;
        if (ev.cb) ev.cb(ev.dst_node, ev.src_node, ev.payload, ev.ctx);
    }
    u->running = false;
    return processed;
}

uint64_t kovar_sim_trace_hash(const kovar_sim_universe_t* u) {
    if (!u) return 0;
    uint64_t hash = u->trace_hash;
    for (size_t i = 0; i < u->node_count; ++i) {
        const kovar_sim_storage_t* storage = u->nodes[i].storage;
        sim_hash_u64(&hash, i);
        sim_hash_u64(&hash, storage ? storage->trace_hash : 0);
    }
    return hash;
}

#if !defined(KOVAR_WASM_MINIMAL)
static const char* const sim_decision_names[] = {
    "STEP_TASK", "YIELD_JITTER", "INJECT_CANCEL", "INJECT_QUOTA_TRAP", "INJECT_LOCK_CONTEND",
    "NET_DELIVER", "NET_DROP", "NET_PARTITION", "NODE_CRASH", "NODE_REBOOT", "CLOCK_ADVANCE", "PAYLOAD_BYTES",
};

static bool sim_decision_valid(const kovar_sim_decision_t* d) {
    return d->kind >= KOVAR_SIM_STEP_TASK && d->kind <= KOVAR_SIM_PAYLOAD_BYTES &&
           (d->kind != KOVAR_SIM_STEP_TASK || d->value > 0) &&
           d->payload_len <= (d->kind == KOVAR_SIM_PAYLOAD_BYTES ? KOVAR_SIM_DECISION_PAYLOAD_CAP : 0);
}

static void sim_decision_hash(uint64_t* hash, const kovar_sim_decision_t* d) {
    sim_hash_u64(hash, d->kind);
    sim_hash_u64(hash, d->subject);
    sim_hash_u64(hash, d->value);
    sim_hash_u64(hash, d->payload_len);
    sim_hash_bytes(hash, d->payload, d->payload_len);
}

void kovar_sim_decision_log_init(kovar_sim_decision_log_t* log) {
    if (!log) return;
    memset(log, 0, sizeof(*log));
    log->transcript_hash = SIM_HASH_OFFSET;
}

bool kovar_sim_decision_log_push(kovar_sim_decision_log_t* log, kovar_sim_decision_t decision) {
    if (!log || !sim_decision_valid(&decision)) return false;
    if (log->count >= KOVAR_SIM_DECISION_LOG_CAP) {
        if (log->dropped_count < UINT32_MAX) ++log->dropped_count;
        return false;
    }
    memset(decision.payload + decision.payload_len, 0, sizeof(decision.payload) - decision.payload_len);
    log->decisions[log->count++] = decision;
    sim_decision_hash(&log->transcript_hash, &decision);
    return true;
}

uint64_t kovar_sim_decision_log_hash(const kovar_sim_decision_log_t* log) {
    if (!log || log->count > KOVAR_SIM_DECISION_LOG_CAP) return 0;
    uint64_t hash = SIM_HASH_OFFSET;
    for (size_t i = 0; i < log->count; ++i) {
        const kovar_sim_decision_t* d = &log->decisions[i];
        if (!sim_decision_valid(d)) return 0;
        sim_decision_hash(&hash, d);
    }
    return hash;
}

size_t kovar_sim_decision_log_format_json(const kovar_sim_decision_log_t* log, char* out, size_t cap) {
    rt_json_writer_t w = {out, cap, 0};
    char build_id[KOVAR_DEBUG_IMAGE_BUILD_ID_SIZE];
    rt_json_build_id(build_id);
    uint64_t hash = kovar_sim_decision_log_hash(log);
    bool valid = log && hash && hash == log->transcript_hash;
    uint32_t count = hash ? log->count : 0;
    uint32_t dropped = log ? log->dropped_count : 0;
    rt_json_envelope(&w, build_id, !log ? "unavailable" : (!*build_id || !valid || dropped) ? "partial" : "ok");
    rt_json_append(&w, "\"window\":{\"start_step\":0,\"end_step\":%" PRIu32
                       "},\"shard_epochs\":[],\"dropped\":%" PRIu32 ",\"missing\":[", count, dropped);
    const char* separator = "";
    const char* missing[] = {!*build_id ? "build_id" : NULL, !valid ? "valid_transcript" : NULL,
                            dropped ? "dropped_decisions" : NULL};
    for (size_t i = 0; i < sizeof(missing) / sizeof(missing[0]); ++i) {
        if (!missing[i]) continue;
        rt_json_append(&w, "%s\"%s\"", separator, missing[i]);
        separator = ",";
    }
    rt_json_append(&w, "]},\"data\":{\"transcript_hash\":\"%016" PRIx64
                       "\",\"hash_verified\":%s,\"decisions\":[", log ? log->transcript_hash : 0,
                   valid ? "true" : "false");
    for (size_t i = 0; i < count; ++i) {
        const kovar_sim_decision_t* d = &log->decisions[i];
        rt_json_append(&w, "%s{\"kind\":\"%s\",\"subject\":%" PRIu64 ",\"value\":%" PRIu64,
                       i ? "," : "", sim_decision_names[d->kind - KOVAR_SIM_STEP_TASK], d->subject, d->value);
        if (d->kind == KOVAR_SIM_PAYLOAD_BYTES) {
            rt_json_append(&w, ",\"payload_hex\":\"");
            for (size_t j = 0; j < d->payload_len; ++j) rt_json_append(&w, "%02x", (unsigned)d->payload[j]);
            rt_json_append(&w, "\"");
        }
        rt_json_append(&w, "}");
    }
    rt_json_append(&w, "]}}");
    return w.len;
}

typedef struct {
    kovar_sim_replay_fn replay;
    void* ctx;
    uint64_t invariant_id, fail_site;
    kovar_sim_shrink_result_t* result;
    kovar_sim_decision_log_t candidate;
    bool changed;
} sim_shrink_t;

static bool sim_shrink_reproduces(const sim_shrink_t* s, const kovar_sim_decision_log_t* log) {
    kovar_sim_replay_outcome_t outcome = {0};
    return s->replay(log, s->ctx, &outcome) && outcome.failed &&
           outcome.invariant_id == s->invariant_id && outcome.fail_site == s->fail_site;
}

static bool sim_shrink_try(sim_shrink_t* s) {
    s->candidate.transcript_hash = kovar_sim_decision_log_hash(&s->candidate);
    if (!s->candidate.transcript_hash) return false;
    ++s->result->candidates_tested;
    if (!sim_shrink_reproduces(s, &s->candidate)) return false;
    s->result->log = s->candidate;
    s->changed = true;
    return true;
}

static bool sim_decision_removable(uint32_t kind) {
    switch (kind) {
    case KOVAR_SIM_YIELD_JITTER:
    case KOVAR_SIM_INJECT_CANCEL:
    case KOVAR_SIM_INJECT_QUOTA_TRAP:
    case KOVAR_SIM_INJECT_LOCK_CONTEND:
    case KOVAR_SIM_NET_DROP:
    case KOVAR_SIM_NET_PARTITION:
    case KOVAR_SIM_NODE_CRASH:
    case KOVAR_SIM_NODE_REBOOT:
    case KOVAR_SIM_CLOCK_ADVANCE:
        return true;
    default:
        return false;
    }
}

static void sim_shrink_faults(sim_shrink_t* s) {
    const kovar_sim_decision_log_t* log = &s->result->log;
    size_t granularity = 1;
    for (;;) {
        size_t eligible = 0;
        for (size_t i = 0; i < log->count; ++i) eligible += sim_decision_removable(log->decisions[i].kind);
        if (!eligible) return;
        if (granularity > eligible) granularity = eligible;
        size_t width = (eligible + granularity - 1) / granularity;
        bool accepted = false;
        for (size_t first = 0; first < eligible; first += width) {
            size_t ordinal = 0;
            s->candidate.count = 0;
            for (size_t i = 0; i < log->count; ++i) {
                const kovar_sim_decision_t* d = &log->decisions[i];
                if (sim_decision_removable(d->kind)) {
                    size_t pos = ordinal++;
                    if (pos >= first && pos - first < width) continue;
                }
                s->candidate.decisions[s->candidate.count++] = *d;
            }
            if (sim_shrink_try(s)) {
                accepted = true;
                break;
            }
        }
        if (accepted) {
            if (granularity > 1) --granularity;
        } else {
            if (granularity == eligible) return;  /* The single-decision pass finished. */
            granularity *= 2;
        }
    }
}

static bool sim_shrink_join_steps(sim_shrink_t* s, size_t first, size_t end, uint64_t steps) {
    s->candidate = s->result->log;
    s->candidate.decisions[first].value = steps;
    memmove(s->candidate.decisions + first + 1, s->candidate.decisions + end,
            (s->candidate.count - end) * sizeof(s->candidate.decisions[0]));
    s->candidate.count -= (uint32_t)(end - first - 1);
    return sim_shrink_try(s);
}

static void sim_shrink_steps(sim_shrink_t* s) {
    const kovar_sim_decision_log_t* log = &s->result->log;
    for (size_t first = 0; first + 1 < log->count;) {
        const kovar_sim_decision_t* d = &log->decisions[first];
        size_t end = first + 1;
        uint64_t steps = d->value;
        while (d->kind == KOVAR_SIM_STEP_TASK && end < log->count) {
            const kovar_sim_decision_t* next = &log->decisions[end];
            if (next->kind != d->kind || next->subject != d->subject || UINT64_MAX - steps < next->value) break;
            steps += next->value;
            ++end;
        }
        if (end > first + 1 && sim_shrink_join_steps(s, first, end, steps)) continue;
        if (end > first + 2 &&
            sim_shrink_join_steps(s, first, first + 2, d->value + log->decisions[first + 1].value)) continue;
        ++first;
    }
}

static void sim_shrink_payload(sim_shrink_t* s, size_t index) {
    const kovar_sim_decision_t* d = &s->result->log.decisions[index];
    for (size_t width = d->payload_len; width; width = (width == 1 ? 0 : (width + 1) / 2)) {
        for (size_t first = 0; first + width <= d->payload_len;) {
            s->candidate = s->result->log;
            kovar_sim_decision_t* reduced = &s->candidate.decisions[index];
            reduced->payload_len -= (uint32_t)width;
            memmove(reduced->payload + first, reduced->payload + first + width,
                    reduced->payload_len - first);
            memset(reduced->payload + reduced->payload_len, 0, width);
            if (!sim_shrink_try(s)) ++first;
        }
    }
}

static bool sim_shrink_magnitude(uint32_t kind) {
    return kind == KOVAR_SIM_STEP_TASK || kind == KOVAR_SIM_YIELD_JITTER ||
           kind == KOVAR_SIM_INJECT_QUOTA_TRAP || kind == KOVAR_SIM_INJECT_LOCK_CONTEND ||
           kind == KOVAR_SIM_CLOCK_ADVANCE;
}

static void sim_shrink_values(sim_shrink_t* s) {
    const kovar_sim_decision_log_t* log = &s->result->log;
    for (size_t i = 0; i < log->count; ++i) {
        const kovar_sim_decision_t* d = &log->decisions[i];
        if (d->kind == KOVAR_SIM_PAYLOAD_BYTES) sim_shrink_payload(s, i);
        if (!sim_shrink_magnitude(d->kind)) continue;
        uint64_t low = d->kind == KOVAR_SIM_STEP_TASK ? 1 : 0;
        uint64_t high = d->value;
        /* Probe the smallest value first, then narrow toward the known reproducer. */
        uint64_t probe = low;
        while (low < high) {
            s->candidate = *log;
            s->candidate.decisions[i].value = probe;
            if (sim_shrink_try(s)) high = probe;
            else low = probe + 1;
            probe = low + (high - low) / 2;
        }
    }
}

bool kovar_sim_shrink_decisions(const kovar_sim_decision_log_t* initial, kovar_sim_replay_fn replay,
                               void* ctx, uint64_t target_invariant_id, uint64_t target_fail_site,
                               kovar_sim_shrink_result_t* out) {
    if (!out) return false;
    sim_shrink_t s = {.replay = replay, .ctx = ctx, .invariant_id = target_invariant_id,
                      .fail_site = target_fail_site, .result = out};
    /* Support a caller feeding the previous result back in as the input. */
    if (initial) s.candidate = *initial;
    *out = (kovar_sim_shrink_result_t){0};
    uint64_t hash = kovar_sim_decision_log_hash(&s.candidate);
    if (!initial || !replay || s.candidate.dropped_count || !hash || hash != s.candidate.transcript_hash) return false;
    out->log = s.candidate;
    out->original_steps = out->shrunk_steps = s.candidate.count;
    out->transcript_hash = hash;
    if (!sim_shrink_reproduces(&s, &out->log)) return false;
    do {
        s.changed = false;
        sim_shrink_faults(&s);
        sim_shrink_steps(&s);
        sim_shrink_values(&s);
    } while (s.changed);
    out->shrunk_steps = out->log.count;
    out->transcript_hash = out->log.transcript_hash;
    out->replay_verified = sim_shrink_reproduces(&s, &out->log);
    return out->replay_verified;
}

int64_t kovar_std_sim_create(uint64_t seed, int64_t max_drift_ns) {
    if (max_drift_ns < 0) return 0;
    kovar_sim_universe_t* sim = malloc(sizeof(*sim));
    if (sim) kovar_sim_universe_init(sim, test_seed_from_environment(seed), max_drift_ns);
    return (int64_t)(intptr_t)sim;
}

void kovar_std_sim_destroy(int64_t universe) {
    free((void*)(intptr_t)universe);
}

int64_t kovar_std_sim_spawn_node(int64_t universe) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    if (!sim || sim->node_count == KOVAR_SIM_MAX_NODES) return -1;
    return kovar_sim_spawn_node(sim, NULL).node_id;
}

static bool std_sim_has_node(const kovar_sim_universe_t* sim, int64_t node) {
    return sim && node >= 0 && (uint64_t)node < sim->node_count;
}

int64_t kovar_std_sim_node_clock(int64_t universe, int64_t node) {
    const kovar_sim_universe_t* sim = (const kovar_sim_universe_t*)(intptr_t)universe;
    return std_sim_has_node(sim, node) ? kovar_sim_node_clock_ns(sim, (uint32_t)node) : -1;
}

uint64_t kovar_std_sim_rng_next(int64_t universe) {
    return kovar_sim_rng_next((kovar_sim_universe_t*)(intptr_t)universe);
}

int32_t kovar_std_sim_net_send(int64_t universe, int64_t src, int64_t dst, int64_t latency_ns,
                              int64_t jitter_ns, int64_t payload) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    return std_sim_has_node(sim, src) && std_sim_has_node(sim, dst) && latency_ns >= 0 && jitter_ns >= 0 &&
           kovar_sim_net_send(sim, (uint32_t)src, (uint32_t)dst, latency_ns, jitter_ns, payload, NULL, NULL);
}

int32_t kovar_std_sim_net_partition(int64_t universe, int64_t src, int64_t dst, int32_t blocked) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    if (!std_sim_has_node(sim, src) || !std_sim_has_node(sim, dst)) return 0;
    kovar_sim_net_partition(sim, (uint32_t)src, (uint32_t)dst, blocked != 0);
    return 1;
}

int32_t kovar_std_sim_net_set_drop_rate(int64_t universe, int64_t src, int64_t dst, int64_t drop_ppm) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    return std_sim_has_node(sim, src) && std_sim_has_node(sim, dst) && drop_ppm >= 0 && drop_ppm <= SIM_DROP_SCALE &&
           kovar_sim_net_set_drop_rate(sim, (uint32_t)src, (uint32_t)dst, (uint32_t)drop_ppm);
}

int32_t kovar_std_sim_crash_node(int64_t universe, int64_t node) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    if (!std_sim_has_node(sim, node) || sim->nodes[node].crashed) return 0;
    kovar_sim_crash_node(sim, (uint32_t)node);
    return 1;
}

int32_t kovar_std_sim_reboot_node(int64_t universe, int64_t node) {
    kovar_sim_universe_t* sim = (kovar_sim_universe_t*)(intptr_t)universe;
    return std_sim_has_node(sim, node) && kovar_sim_reboot_node(sim, (uint32_t)node);
}

int64_t kovar_std_sim_run_until_idle(int64_t universe) {
    return (int64_t)kovar_sim_run_until_idle((kovar_sim_universe_t*)(intptr_t)universe);
}

uint64_t kovar_std_sim_trace_hash(int64_t universe) {
    return kovar_sim_trace_hash((const kovar_sim_universe_t*)(intptr_t)universe);
}

int64_t kovar_std_decision_log_create(void) {
    kovar_sim_decision_log_t* log = malloc(sizeof(*log));
    if (log) kovar_sim_decision_log_init(log);
    return (int64_t)(intptr_t)log;
}

void kovar_std_decision_log_destroy(int64_t log) {
    free((void*)(intptr_t)log);
}

int32_t kovar_std_decision_log_push(int64_t log, uint32_t kind, uint64_t subject, uint64_t value) {
    return kovar_sim_decision_log_push((kovar_sim_decision_log_t*)(intptr_t)log,
                                     (kovar_sim_decision_t){.kind = kind, .subject = subject, .value = value});
}

int32_t kovar_std_decision_log_push_payload(int64_t log, uint64_t subject, int64_t bytes) {
    int64_t len = kovar_bytes_len(bytes);
    if (!bytes || len < 0 || len > KOVAR_SIM_DECISION_PAYLOAD_CAP) return 0;
    kovar_sim_decision_t d = {.kind = KOVAR_SIM_PAYLOAD_BYTES, .subject = subject, .payload_len = (uint32_t)len};
    if (len) memcpy(d.payload, kovar_bytes_data(bytes), (size_t)len);
    return kovar_sim_decision_log_push((kovar_sim_decision_log_t*)(intptr_t)log, d);
}

static const kovar_sim_decision_t* std_decision_at(int64_t handle, int64_t index) {
    const kovar_sim_decision_log_t* log = (const kovar_sim_decision_log_t*)(intptr_t)handle;
    return log && index >= 0 && index < log->count ? &log->decisions[index] : NULL;
}

int64_t kovar_std_decision_log_count(int64_t log) {
    return log ? ((const kovar_sim_decision_log_t*)(intptr_t)log)->count : 0;
}

uint32_t kovar_std_decision_log_kind(int64_t log, int64_t index) {
    const kovar_sim_decision_t* d = std_decision_at(log, index);
    return d ? d->kind : 0;
}

uint64_t kovar_std_decision_log_subject(int64_t log, int64_t index) {
    const kovar_sim_decision_t* d = std_decision_at(log, index);
    return d ? d->subject : 0;
}

uint64_t kovar_std_decision_log_value(int64_t log, int64_t index) {
    const kovar_sim_decision_t* d = std_decision_at(log, index);
    return d ? d->value : 0;
}

int64_t kovar_std_decision_log_payload_len(int64_t log, int64_t index) {
    const kovar_sim_decision_t* d = std_decision_at(log, index);
    return d ? d->payload_len : 0;
}

int64_t kovar_std_decision_log_payload_byte(int64_t log, int64_t index, int64_t offset) {
    const kovar_sim_decision_t* d = std_decision_at(log, index);
    return d && offset >= 0 && offset < d->payload_len ? d->payload[offset] : -1;
}

uint64_t kovar_std_decision_log_hash(int64_t log) {
    return kovar_sim_decision_log_hash((const kovar_sim_decision_log_t*)(intptr_t)log);
}

const char* kovar_std_decision_log_format_json(int64_t handle) {
    const kovar_sim_decision_log_t* log = (const kovar_sim_decision_log_t*)(intptr_t)handle;
    size_t len = kovar_sim_decision_log_format_json(log, NULL, 0);
    char* json = kovar_rt_alloc_cstr(len);
    if (!json) return "";
    kovar_sim_decision_log_format_json(log, json, len + 1);
    return json;
}

typedef struct {
    kovar_std_sim_replay_fn fn;
    int64_t context;
} std_sim_replay_t;

static bool std_sim_replay(const kovar_sim_decision_log_t* candidate, void* ctx, kovar_sim_replay_outcome_t* outcome) {
    const std_sim_replay_t* replay = ctx;
    return replay->fn((int64_t)(intptr_t)candidate, replay->context, (int64_t)(intptr_t)outcome) == 1;
}

void kovar_std_sim_report_failure(int64_t outcome, uint64_t invariant_id, uint64_t fail_site) {
    kovar_sim_replay_outcome_t* out = (kovar_sim_replay_outcome_t*)(intptr_t)outcome;
    if (out) *out = (kovar_sim_replay_outcome_t){true, invariant_id, fail_site};
}

int64_t kovar_std_sim_shrink(int64_t log, kovar_std_sim_replay_fn replay, int64_t context,
                            uint64_t invariant_id, uint64_t fail_site) {
    if (!log || !replay) return 0;
    kovar_sim_shrink_result_t* result = malloc(sizeof(*result));
    if (!result) return 0;
    std_sim_replay_t ctx = {replay, context};
    if (kovar_sim_shrink_decisions((const kovar_sim_decision_log_t*)(intptr_t)log, std_sim_replay, &ctx,
                                  invariant_id, fail_site, result)) {
        if (getenv("KOVAR_SIM_SHRINK")) {
            FILE* evidence = open_test_evidence();
            if (evidence) {
                const char* replay_log = kovar_std_decision_log_format_json((int64_t)(intptr_t)&result->log);
                fprintf(evidence, "{\"kind\":\"schedule_shrink\",\"invariant_id\":%" PRIu64
                    ",\"fail_site\":%" PRIu64 ",\"original_steps\":%zu,\"shrunk_steps\":%" PRIu32 ","
                    "\"replay_verified\":true,\"log\":%s}\n", invariant_id, fail_site,
                    result->original_steps, result->log.count, *replay_log ? replay_log : "null");
                fclose(evidence);
            }
        }
        return (int64_t)(intptr_t)result;
    }
    free(result);
    return 0;
}

void kovar_std_sim_shrink_destroy(int64_t result) {
    free((void*)(intptr_t)result);
}

int64_t kovar_std_sim_shrink_log(int64_t handle) {
    const kovar_sim_shrink_result_t* result = (const kovar_sim_shrink_result_t*)(intptr_t)handle;
    return (int64_t)(intptr_t)&result->log;
}

int64_t kovar_std_sim_shrink_original_steps(int64_t handle) {
    return (int64_t)((const kovar_sim_shrink_result_t*)(intptr_t)handle)->original_steps;
}

int64_t kovar_std_sim_shrink_candidates_tested(int64_t handle) {
    return (int64_t)((const kovar_sim_shrink_result_t*)(intptr_t)handle)->candidates_tested;
}
#endif
