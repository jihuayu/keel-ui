#pragma once

#include "kovar/runtime/rt_view_sandbox.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KOVAR_KVIEW_OK = KOVAR_VBUDGET_OK,
    KOVAR_KVIEW_NODE_LIMIT = KOVAR_VBUDGET_NODE_LIMIT,
    KOVAR_KVIEW_DEPTH_LIMIT = KOVAR_VBUDGET_DEPTH_LIMIT,
    KOVAR_KVIEW_STEP_LIMIT = KOVAR_VBUDGET_STEP_LIMIT,
    KOVAR_KVIEW_EGRESS_DENIED = KOVAR_VBUDGET_EGRESS_DENIED,
    KOVAR_KVIEW_INVALID_ARGUMENT,
    KOVAR_KVIEW_PACKAGE_REJECTED,
    KOVAR_KVIEW_MODULE_REJECTED,
    KOVAR_KVIEW_ARENA_FULL,
    KOVAR_KVIEW_BINDING_ERROR,
    KOVAR_KVIEW_ARITHMETIC_ERROR,
    KOVAR_KVIEW_DUPLICATE_KEY,
    KOVAR_KVIEW_STALE_EVENT,
} KovarKviewStatus;

typedef struct {
    const uint8_t* bytes;
    uint32_t length;
    uint32_t count;
} KovarKviewSection;

/* Host-owned handle. Initialize only through a prepare function and keep
 * the handle and its backing bytes immutable and alive during execution. */
typedef struct {
    KovarKviewSection strings, styles, fields, callbacks, children, programs;
    uint8_t mode;
} KovarKviewModule;

/* Trusted host hook. Return true only after verify_kview_module succeeds
 * on this exact span, using sandbox_mode and the host's .bmeta registry.
 * Verification happens at load time. A failed prepare clears out. */
typedef bool (*KovarKviewVerify)(void* context, const uint8_t* bytes, size_t length,
                               bool sandbox_mode);

KovarKviewStatus kovar_kview_prepare_native(KovarKviewModule* out, const uint8_t* bytes,
                                        size_t length, KovarKviewVerify verify, void* context);

/* The signature check precedes the bytecode verifier. package_status is
 * optional and reports the envelope verification result. */
KovarKviewStatus kovar_kview_prepare_package(KovarKviewModule* out, const uint8_t* bytes,
                                         size_t length, const KovarViewTrustedRoot* roots,
                                         size_t root_count, KovarKviewVerify verify, void* context,
                                         KovarViewPackageStatus* package_status);

typedef enum {
    KOVAR_KVIEW_BOOL = 1, KOVAR_KVIEW_I32, KOVAR_KVIEW_I64, KOVAR_KVIEW_U32,
    KOVAR_KVIEW_U64, KOVAR_KVIEW_F32, KOVAR_KVIEW_F64, KOVAR_KVIEW_STRING,
    KOVAR_KVIEW_SIGNAL_HANDLE, KOVAR_KVIEW_ENUM_TAG,
} KovarKviewCodec;

typedef enum {
    KOVAR_KVIEW_VIEW, KOVAR_KVIEW_TEXT, KOVAR_KVIEW_IMAGE, KOVAR_KVIEW_SCROLL,
    KOVAR_KVIEW_VIRTUAL_LIST, KOVAR_KVIEW_INPUT, KOVAR_KVIEW_CANVAS, KOVAR_KVIEW_OVERLAY,
} KovarKviewPrimitive;

typedef struct {
    const char* data;
    size_t length;
} KovarKviewText;

/* Scalars carry their exact low bits. A string carries a byte span. */
typedef struct {
    KovarKviewCodec codec;
    uint64_t bits;
    KovarKviewText text;
} KovarKviewValue;

typedef enum {
    KOVAR_KVIEW_WHEN_SCOPE, KOVAR_KVIEW_EACH_SCOPE, KOVAR_KVIEW_CHILD_SCOPE,
} KovarKviewScopeKind;

/* Stable identity compares the chain by value, from the outermost scope
 * through the local structural slot. Scope pointers are frame-local. */
typedef struct KovarKviewScope {
    const struct KovarKviewScope* parent;
    uint64_t key;
    uint32_t structural_slot_id;
    KovarKviewScopeKind kind;
} KovarKviewScope;

typedef struct {
    const KovarKviewScope* scope;
    uint32_t structural_slot_id;
} KovarKviewLocation;

typedef enum {
    KOVAR_KVIEW_EVENT_VOID, KOVAR_KVIEW_PURE_MEMO, KOVAR_KVIEW_PACKAGE_HOST_FN,
} KovarKviewCallbackRole;

typedef struct {
    uint64_t callback_id;
    uint64_t signature_id;
    uint64_t generation;
    uint32_t event_id;
    bool sandboxed;
} KovarKviewEvent;

typedef enum {
    KOVAR_KVIEW_CREATE_NODE, KOVAR_KVIEW_SET_PROP, KOVAR_KVIEW_SET_TEXT,
    KOVAR_KVIEW_BIND_EVENT, KOVAR_KVIEW_CLOSE_NODE,
} KovarKviewOpKind;

typedef struct {
    KovarKviewLocation location;
    KovarKviewOpKind kind;
    uint16_t property_id;
    uint8_t primitive;
    uint8_t dirty_tier;
    uint8_t boundary_flags;
    union {
        KovarKviewValue value;
        KovarKviewEvent event;
    } data;
} KovarKviewOp;

typedef struct {
    const KovarKviewModule* module;
    const void* owner;
    size_t owner_size;
    uint64_t owner_type_id;
} KovarKviewBinding;

typedef bool (*KovarKviewInvoke)(void* context, KovarKviewLocation location,
                               const KovarKviewValue* args, size_t arg_count,
                               KovarKviewValue* result);

typedef struct {
    const KovarKviewCodec* parameters;
    size_t parameter_count;
    KovarKviewCodec result_codec; /* Zero denotes void. */
    bool package_callable;
    KovarKviewInvoke invoke;
} KovarKviewCallback;

/* Hooks are trusted, synchronous, allocation-free host adapters for the
 * same registry and state snapshot used to admit the modules. Slot and
 * signal strings may borrow that snapshot through the end of execution.
 * Callback results must remain readable until copied after invoke returns.
 * Package bindings use read_slot by schema ID and ignore the owner pointer.
 * The host advances generation whenever retained event bindings expire. */
typedef struct {
    void* context;
    uint64_t generation;
    uint8_t platform_mask;
    bool (*read_slot)(void*, KovarKviewLocation, uint64_t owner_type_id, uint32_t field_id,
                      KovarKviewCodec codec, KovarKviewValue*);
    bool (*read_signal)(void*, KovarKviewLocation, uint64_t owner_type_id, uint32_t field_id,
                        uint64_t handle, KovarKviewValue*);
    bool (*resolve_callback)(void*, uint64_t callback_id, uint64_t signature_id,
                             KovarKviewCallbackRole, KovarKviewCallback*);
    bool (*resolve_child)(void*, KovarKviewLocation, uint64_t child_view_id,
                          uint64_t bmeta_contract_hash, KovarKviewBinding*);
    /* Supply this hook for keyed data. Absence selects positional keys.
     * A failed lookup aborts the frame. Keys must be unique within one Each. */
    bool (*each_key)(void*, KovarKviewLocation, uint32_t ordinal, uint64_t* key);
    /* Additional URL sinks defined by the host. Image.Text is always a URL
     * sink in package mode. Route redirects through the host egress policy. */
    bool (*is_url_property)(void*, KovarKviewPrimitive, uint16_t property_id);
} KovarKviewHost;

typedef struct {
    uint32_t nodes_emitted;
    uint64_t steps_executed;
    size_t arena_bytes_used;
    size_t heap_allocs;
} KovarKviewStats;

typedef struct {
    const KovarKviewOp* ops;
    size_t op_count;
    KovarKviewStats stats;
} KovarKviewFrame;

/* The arena is caller-owned and disjoint from inputs and out. Output and
 * all its slices last until the next use of that arena. The VM resets bump
 * cursors in O(1). A failure publishes no ops and preserves the previous
 * live node count. A success replaces the live count for this view.
 * Pass a budget for package execution. The host resets step usage with
 * kovar_view_budget_begin_event at the event boundary. The VM charges
 * instructions, iteration starts, table scans and bulk string work.
 * Float expressions assume the host's default IEEE rounding environment.
 * Float ToString uses exact, locale-independent hexadecimal notation. */
KovarKviewStatus kovar_kview_execute(const KovarKviewBinding* binding, const KovarKviewHost* host,
                                  KovarViewBudget* budget, void* arena, size_t arena_size,
                                  KovarKviewFrame* out);

/* Deliver a live BindEvent op with its arena still valid. Package event
 * dispatch requires the same view budget and charges one step. */
KovarKviewStatus kovar_kview_dispatch_event(const KovarKviewHost* host, KovarViewBudget* budget,
                                         const KovarKviewOp* event,
                                         const KovarKviewValue* args, size_t arg_count);

#ifdef __cplusplus
}
#endif
