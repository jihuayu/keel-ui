#ifndef KOVAR_RT_OBS_STUB_H
#define KOVAR_RT_OBS_STUB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOVAR_OBS_WIRE_MAGIC 0x53424F4Bu
#define KOVAR_OBS_WIRE_VERSION 1u
#define KOVAR_OBS_WIRE_MAX_PAYLOAD 65536u
/* Opt-in OpenLease request flag and mutually exclusive success reply flags. */
#define KOVAR_OBS_WIRE_LEASE_ADMISSION 0x100u
#define KOVAR_OBS_WIRE_LEASE_FRESH 0x200u
#define KOVAR_OBS_WIRE_LEASE_REPLAYED 0x400u

#define KOVAR_OBS_PRED_MAX 32u
#define KOVAR_OBS_FIELD_COUNT 3u

typedef enum {
    KOVAR_OBS_OP_GET_MANIFEST = 1,
    KOVAR_OBS_OP_OVERVIEW = 2,
    KOVAR_OBS_OP_OPEN_LEASE = 3,
    KOVAR_OBS_OP_DRILL_DOWN = 4,
    KOVAR_OBS_OP_CAUSAL_SLICE = 5,
    KOVAR_OBS_OP_CLOSE_LEASE = 6,
    KOVAR_OBS_OP_POLL_RING = 7
} kovar_obs_opcode_t;

typedef enum {
    KOVAR_OBS_OK = 0,
    KOVAR_OBS_PARTIAL = 1,
    KOVAR_OBS_UNAVAILABLE = 2,
    KOVAR_OBS_DENIED = 3,
    KOVAR_OBS_EXPIRED = 4,
    KOVAR_OBS_BAD_REQUEST = 5,
    KOVAR_OBS_BREAKER_OPEN = 6
} kovar_obs_status_t;

typedef enum {
    KOVAR_OBS_CLOSED = 0,
    KOVAR_OBS_DEGRADED = 1,
    KOVAR_OBS_OPEN = 2,
    KOVAR_OBS_HALF_OPEN = 3
} kovar_obs_breaker_state_t;

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t opcode;
    uint32_t payload_len;
    uint32_t flags;
    uint64_t request_id;
    uint32_t status;
    uint32_t crc32;
} kovar_obs_wire_hdr_t;

typedef enum {
    KOVAR_OBS_PRED_NOP = 0,
    KOVAR_OBS_PRED_LOAD_FIELD = 1,
    KOVAR_OBS_PRED_CONST_I64 = 2,
    KOVAR_OBS_PRED_EQ = 3,
    KOVAR_OBS_PRED_NE = 4,
    KOVAR_OBS_PRED_LT = 5,
    KOVAR_OBS_PRED_LE = 6,
    KOVAR_OBS_PRED_GT = 7,
    KOVAR_OBS_PRED_GE = 8,
    KOVAR_OBS_PRED_AND = 9,
    KOVAR_OBS_PRED_OR = 10,
    KOVAR_OBS_PRED_NOT = 11,
    KOVAR_OBS_PRED_BITAND = 12,
    KOVAR_OBS_PRED_RET = 13
} kovar_obs_pred_opcode_t;

typedef struct {
    uint8_t op;
    uint8_t dst;
    uint8_t src0;
    uint8_t src1;
    uint32_t field_idx;
    int64_t imm;
} kovar_obs_pred_insn_t;

typedef struct {
    uint64_t mono_ns;
    uint64_t entity_id;
    uint64_t request_tag;
    uint32_t generation;
    uint32_t site_id;
    uint32_t worker_id;
    uint16_t event_kind;
    uint16_t flags;
    int64_t fields[KOVAR_OBS_FIELD_COUNT];
} kovar_obs_event_rec_t;

#define KOVAR_OBS_ENTITY_WIRE_BYTES 68u
/* The wire record ends at async_sites. Native tail padding is skipped. */
typedef struct {
    uint64_t entity_id;
    uint64_t since_mono_ns;
    uint64_t wait_target_id;
    uint32_t generation;
    uint32_t wait_target_gen;
    uint32_t last_site_id;
    uint16_t entity_kind;
    uint16_t wait_kind;
    uint32_t worker_id;
    uint32_t epoch;
    uint32_t async_depth;
    uint32_t async_sites[4];
} kovar_obs_entity_snap_t;

typedef struct {
    int64_t values[KOVAR_OBS_FIELD_COUNT];
} kovar_obs_scalars_t;

/* Wire structs use native little-endian layout on the supported targets. Computes
 * the frame CRC with the header's crc32 bytes treated as zero. */
uint32_t kovar_obs_wire_crc32(const kovar_obs_wire_hdr_t *header, const void *payload);

/* A source operand must have been defined by an earlier instruction. Only the
 * final instruction may return. The evaluator requires this verified plan and
 * receives scalar values by value, with no instruction that accesses host memory. */
bool kovar_obs_pred_verify(const kovar_obs_pred_insn_t *plan, uint32_t count,
                          uint64_t allowed_field_mask, uint64_t sensitive_mask);
bool kovar_obs_pred_eval(const kovar_obs_pred_insn_t *plan, uint32_t count,
                        kovar_obs_scalars_t scalars);

#define KOVAR_OBS_MAX_POOL_BYTES (8u * 1024u * 1024u)
#define KOVAR_OBS_MAX_LEASE_KEYS 1024u
#define KOVAR_OBS_TIER0_COUNT 28u
#define KOVAR_OBS_PAGE_MAX 16u
#define KOVAR_OBS_BUILD_ID_BYTES 32u
#define KOVAR_OBS_TOKEN_BYTES 32u

/* Tier-0 IDs and event kinds share the same stable numbering. */
typedef enum {
    KOVAR_OBS_ISLAND_CREATE = 1,
    KOVAR_OBS_ISLAND_FREEZE,
    KOVAR_OBS_ISLAND_ADOPT,
    KOVAR_OBS_ISLAND_EVACUATE,
    KOVAR_OBS_ISLAND_CHUNK_SLOW,
    KOVAR_OBS_ISLAND_RELEASE,
    KOVAR_OBS_GC_SWEEP_BEGIN,
    KOVAR_OBS_GC_SWEEP_END,
    KOVAR_OBS_GC_PIN_DELAY,
    KOVAR_OBS_TASK_SPAWN,
    KOVAR_OBS_TASK_PARK,
    KOVAR_OBS_TASK_YIELD,
    KOVAR_OBS_TASK_SUSPEND,
    KOVAR_OBS_TASK_RESUME,
    KOVAR_OBS_TASK_STACKFUL_FALLBACK,
    KOVAR_OBS_TASK_COMPLETE,
    KOVAR_OBS_ISOLATE_FAULT,
    KOVAR_OBS_ISOLATE_DECISION,
    KOVAR_OBS_SCOPE_CANCEL,
    KOVAR_OBS_SCOPE_CANCEL_DELIVER,
    KOVAR_OBS_LOCK_CONTENDED,
    KOVAR_OBS_LOCK_ACQUIRE,
    KOVAR_OBS_LOCK_RELEASE,
    KOVAR_OBS_IO_SUBMIT,
    KOVAR_OBS_IO_CANCEL,
    KOVAR_OBS_IO_CANCEL_COMPLETE,
    KOVAR_OBS_IO_COMPLETE,
    KOVAR_OBS_IO_ORPHAN_CQE
} kovar_obs_site_id_t;

typedef struct {
    uint32_t site_id;
    uint16_t event_kind;
    uint8_t allowed_field_mask;
    uint8_t sensitive_mask;
} kovar_obs_tier0_site_t;

extern const kovar_obs_tier0_site_t kovar_obs_tier0_sites[KOVAR_OBS_TIER0_COUNT];

typedef struct {
    uint8_t build_id[KOVAR_OBS_BUILD_ID_BYTES];
    uint8_t token[KOVAR_OBS_TOKEN_BYTES];
} kovar_obs_auth_t;

typedef struct {
    kovar_obs_auth_t auth;
    uint8_t idempotency_key[16];
    uint64_t ttl_ns;
    uint32_t site_id;
    uint32_t count;
    kovar_obs_pred_insn_t plan[KOVAR_OBS_PRED_MAX];
} kovar_obs_open_req_t;

typedef struct {
    uint64_t lease_id;
    uint64_t expires_mono_ns;
} kovar_obs_lease_t;

typedef struct {
    kovar_obs_auth_t auth;
    uint64_t lease_id;
    uint32_t worker_id;
    uint32_t limit;
} kovar_obs_poll_req_t;

typedef struct {
    kovar_obs_auth_t auth;
    uint64_t lease_id;
} kovar_obs_close_req_t;

typedef struct {
    uint64_t cooldown_until_ns;
    uint64_t disabled_gen;
    uint32_t breaker_state;
    uint32_t worker_count;
} kovar_obs_overview_t;

typedef struct {
    uint32_t count;
    uint32_t dropped; /* Cumulative since this lease opened on this worker. */
    kovar_obs_event_rec_t records[KOVAR_OBS_PAGE_MAX];
} kovar_obs_page_t;

typedef struct {
    uint8_t build_id[KOVAR_OBS_BUILD_ID_BYTES];
    kovar_obs_tier0_site_t sites[KOVAR_OBS_TIER0_COUNT];
} kovar_obs_manifest_t;

#define KOVAR_OBS_SNAPSHOT_WORKERS 16u
#define KOVAR_OBS_SNAPSHOT_PAGES 4u
#define KOVAR_OBS_SNAPSHOT_CAP (32u + 2u * KOVAR_OBS_BUILD_ID_BYTES + \
    24u * KOVAR_OBS_SNAPSHOT_WORKERS + KOVAR_OBS_PAGE_MAX * KOVAR_OBS_ENTITY_WIRE_BYTES)

typedef struct {
    uint64_t start_mono_ns, end_mono_ns, dropped;
    uint16_t shards, entities, events, build_id_bytes;
} kovar_obs_evidence_header_t;

enum {
    KOVAR_OBS_SHARD_IN_SYSTEMSTACK = 1u,
    KOVAR_OBS_SHARD_STALE = 2u,
    KOVAR_OBS_SHARD_MISSED_SLOTS = 4u,
};

typedef struct {
    uint32_t worker_id, epoch;
    uint64_t running_since_mono_ns;
    uint32_t last_site_id, flags;
} kovar_obs_shard_wire_t;

typedef struct {
    kovar_obs_auth_t auth;
    uint64_t lease_id;
    uint64_t entity_or_tag;
    uint32_t generation;
} kovar_obs_snapshot_req_t;

typedef union {
    kovar_obs_auth_t auth;
    kovar_obs_open_req_t open;
    kovar_obs_poll_req_t poll;
    kovar_obs_close_req_t close;
    kovar_obs_lease_t lease;
    kovar_obs_overview_t overview;
    kovar_obs_page_t page;
    kovar_obs_manifest_t manifest;
    kovar_obs_snapshot_req_t snapshot;
    uint8_t evidence[KOVAR_OBS_SNAPSHOT_CAP];
} kovar_obs_payload_t;

typedef struct kovar_obs_stub kovar_obs_stub_t;
typedef uint64_t (*kovar_obs_clock_fn)(void *ctx);
typedef kovar_obs_status_t (*kovar_obs_snapshot_fn)(void *ctx, uint16_t opcode, uint64_t entity_or_tag,
    uint32_t generation, const uint8_t build_id[KOVAR_OBS_BUILD_ID_BYTES], uint8_t *out, uint32_t *length);

typedef struct {
    kovar_obs_auth_t auth; /* Raw build ID, zero-padded, and a random instance token. */
    size_t pool_bytes; /* Zero selects the 8 MiB default cap. */
    uint32_t worker_count;
    uint32_t ring_capacity; /* Power of two, in records per worker. */
    uint32_t attempts_per_worker;
    uint32_t page_units_per_worker;
    uint32_t probe_units; /* Total across workers and both types of work. */
    uint32_t soft_pressure;
    uint32_t hard_pressure;
    uint64_t max_ttl_ns;
    uint64_t budget_window_ns; /* Minimum time between ordinary reservations. */
    uint64_t cooldown_ns;
    uint64_t probe_window_ns;
    kovar_obs_clock_fn clock; /* Thread-safe monotonic nanoseconds, or NULL on POSIX. */
    void *clock_ctx;
    uint32_t peer_uid; /* Expected kernel UID when configured. */
    bool peer_uid_configured; /* Otherwise use the effective UID at init. */
    kovar_obs_snapshot_fn snapshot; /* Optional bounded scheduler query, on the control thread. */
    void *snapshot_ctx;
} kovar_obs_config_t;

typedef enum {
    KOVAR_OBS_EMIT_INACTIVE,
    KOVAR_OBS_EMIT_FILTERED,
    KOVAR_OBS_EMIT_RECORDED,
    KOVAR_OBS_EMIT_DROPPED,
    KOVAR_OBS_EMIT_THROTTLED
} kovar_obs_emit_result_t;

/* POSIX reserves the full ring budget at init with untouched anonymous pages,
 * so lease admission performs no malloc/mmap; reclaimed pages are released
 * with madvise. Other platforms allocate rings lazily at admission. Each
 * worker index has one owner. Serialize control calls (request, health, listen,
 * serve_once) on one control thread. Destroy only after all control and worker
 * calls have stopped. */
kovar_obs_stub_t *kovar_obs_init(const kovar_obs_config_t *config);
void kovar_obs_destroy(kovar_obs_stub_t *stub);
void kovar_obs_worker_tick(kovar_obs_stub_t *stub, uint32_t worker_id);
kovar_obs_emit_result_t kovar_obs_emit(kovar_obs_stub_t *stub, uint32_t worker_id,
                                     kovar_obs_event_rec_t event);

/* Supply an independent deployment pressure sample each health window.
 * Exhausted worker slices add to the sample. Socket requests cannot supply it. */
kovar_obs_breaker_state_t kovar_obs_health(kovar_obs_stub_t *stub, uint32_t pressure);

/* Request and response payloads share a buffer. Wire flags and request status
 * are zero except for the opt-in lease admission flags. GET_MANIFEST takes no payload. OVERVIEW takes auth. OPEN_LEASE
 * takes the prefix through count and exactly count instructions. CLOSE_LEASE
 * and POLL_RING take their respective fixed requests. DRILL_DOWN and
 * CAUSAL_SLICE take a lease and identity or request tag. A poll advances the worker ring by a bounded page. Each page
 * attempt and each record returned costs one unit from that worker's page
 * slice. Zero remaining units yields PARTIAL with no payload.
 *
 * One detailed lease at a time. Keys are retained for the instance lifetime
 * (up to KOVAR_OBS_MAX_LEASE_KEYS) and never reactivated. A duplicate live key
 * returns the original lease. A retired key returns EXPIRED with the original
 * lease. HALF_OPEN admits one probe for the configured duration, with all its
 * work and ring access confined to worker 0. Its requested TTL must cover
 * that window. */
kovar_obs_status_t kovar_obs_request(kovar_obs_stub_t *stub, uint16_t opcode,
                                    kovar_obs_payload_t *payload, uint32_t *len);

/* Listen on a new pathname in a deployment-owned private directory. One
 * credential-checked request/reply per connection. Serve once accepts from
 * the nonblocking listener and bounds I/O on the accepted socket. Returns -1
 * on I/O failure, credential rejection or unsupported platform. */
int kovar_obs_listen(kovar_obs_stub_t *stub, const char *path);
int kovar_obs_serve_once(kovar_obs_stub_t *stub);

#ifdef __cplusplus
}
#endif

#endif
