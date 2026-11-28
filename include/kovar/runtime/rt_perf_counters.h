#pragma once

#if !defined(KOVAR_WASM_MINIMAL)

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOVAR_PERF_EVENT_TOTALS(X) \
    X(evacuate_calls) \
    X(evacuate_bytes) \
    X(chunk_acquires) \
    X(chunk_slow_path_growth) \
    X(chunk_slow_path_oversized) \
    X(island_creates) \
    X(island_freezes) \
    X(island_adopts) \
    X(local_gc_collections) \
    X(local_gc_reclaimed_objects) \
    X(cold_err_allocs_total) \
    X(stackless_suspends) \
    X(stackless_fallbacks)

#define KOVAR_PERF_PEAKS(X) X(stackless_frame_bytes_peak)
#define KOVAR_PERF_TOTALS(X) KOVAR_PERF_EVENT_TOTALS(X) X(heap_alloc_total)
#define KOVAR_PERF_FINAL_VALUES(X) \
    X(cold_err_live_final) \
    X(heap_live_bytes_final) \
    X(heap_live_handles_final)

typedef struct {
#define KOVAR_PERF_FIELD(name) uint64_t name;
    /* Since reset (or process startup with KOVAR_BENCH_COUNTERS_OUT set). */
    KOVAR_PERF_TOTALS(KOVAR_PERF_FIELD)
    /* Maximum requested size of a successfully allocated async frame. */
    KOVAR_PERF_PEAKS(KOVAR_PERF_FIELD)
#undef KOVAR_PERF_FIELD
#define KOVAR_PERF_FIELD(name) int64_t name;
    /* Absolute live values at snapshot time. */
    KOVAR_PERF_FINAL_VALUES(KOVAR_PERF_FIELD)
#undef KOVAR_PERF_FIELD
} kovar_perf_counters_t;

/* Start a fresh collection window at a quiescent boundary. Take the final
 * snapshot after all workers under measurement have finished. */
void kovar_perf_counters_reset(void);
void kovar_perf_counters_snapshot(kovar_perf_counters_t* out);
/* snprintf semantics: returns required length, excluding the terminator. */
int kovar_perf_counters_format_json(const kovar_perf_counters_t* snap, char* out, size_t cap);
/* Write a snapshot if KOVAR_BENCH_COUNTERS_OUT is set. Returns -1 on I/O error. */
int kovar_perf_counters_dump_env(void);
/* Full native runtime startup enables counters for instrumented fixtures. */
void kovar_perf_counters_start_from_env(void);

/* Runtime instrumentation. */
typedef enum {
#define KOVAR_PERF_EVENT(name) KOVAR_PERF_##name,
    KOVAR_PERF_EVENT_TOTALS(KOVAR_PERF_EVENT)
#undef KOVAR_PERF_EVENT
    KOVAR_PERF_EVENT_COUNT
} kovar_perf_event_t;

void kovar_perf_count(kovar_perf_event_t event, uint64_t amount);
void kovar_perf_record_frame_size(size_t bytes);

#ifdef __cplusplus
}
#endif

#endif
