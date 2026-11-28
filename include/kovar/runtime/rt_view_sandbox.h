#pragma once

#include "kovar/runtime/rt_ed25519.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    KOVAR_VPKG_VERSION = 1,
    KOVAR_VPKG_KEY_ID_SIZE = 8,
    KOVAR_VPKG_HEADER_SIZE = 85,
};

typedef enum {
    KOVAR_VPKG_OK = 0,
    KOVAR_VPKG_ERR_FORMAT,
    KOVAR_VPKG_ERR_UNTRUSTED_KEY,
    KOVAR_VPKG_ERR_BAD_SIG,
} KovarViewPackageStatus;

typedef struct {
    uint8_t key_id[KOVAR_VPKG_KEY_ID_SIZE];
    uint8_t public_key[KOVAR_ED25519_PUBLIC_KEY_SIZE];
} KovarViewTrustedRoot;

typedef struct {
    const uint8_t* manifest;
    size_t manifest_len;
    const uint8_t* payload;
    size_t payload_len;
} KovarViewPackage;

/* v1 wire layout, without padding:
 *   [0,4)   "KVPK"             [4,5)   version
 *   [5,13)  opaque key ID       [13,77) Ed25519 signature
 *   [77,81) payload length LE  [81,85) manifest length LE
 *   [85,end) manifest followed by payload, without trailing bytes
 *
 * The pure Ed25519 message is bytes [0,13) followed by [77,end).
 * The manifest must be shortest-form UTF-8 and is authenticated verbatim.
 * The producer and consumer define its serialization and metadata schema.
 * Each key ID must select one root from the host's immutable trust table.
 * out_view must be disjoint from the inputs. Success borrows spans into
 * pkg_bytes. Keep those bytes alive and unchanged while consuming the spans.
 * Failure clears both output spans. */
KovarViewPackageStatus kovar_kviewpkg_verify(const uint8_t* pkg_bytes, size_t pkg_len,
                                          const KovarViewTrustedRoot* trusted_root_pubkeys,
                                          size_t root_count, KovarViewPackage* out_view);

enum {
    KOVAR_VIEW_DEFAULT_MAX_NODES = 200000,
    KOVAR_VIEW_DEFAULT_MAX_DEPTH = 1024,
    KOVAR_VIEW_DEFAULT_MAX_EVENT_STEPS = 100000,
};

typedef enum {
    KOVAR_VBUDGET_OK = 0,
    KOVAR_VBUDGET_NODE_LIMIT,
    KOVAR_VBUDGET_DEPTH_LIMIT,
    KOVAR_VBUDGET_STEP_LIMIT,
    KOVAR_VBUDGET_EGRESS_DENIED,
} KovarViewBudgetStatus;

/* A host-owned ledger per view. The host serializes access and keeps the
 * borrowed allowlist and its strings alive and immutable. The view cannot
 * access the ledger directly or replenish its own budget. */
typedef struct {
    uint32_t max_view_nodes;
    uint32_t live_view_nodes;
    uint32_t max_view_depth;
    uint32_t current_depth;
    uint32_t max_event_steps;
    uint32_t event_steps_used;
    const char* const* allowed_egress_hosts;
    size_t allowed_egress_host_count;
} KovarViewBudget;

void kovar_view_budget_init(KovarViewBudget* budget,
                           const char* const* allowed_egress_hosts, size_t host_count);
void kovar_view_budget_begin_event(KovarViewBudget* budget);

/* A failed operation leaves the ledger untouched. Release operations at zero
 * return the corresponding limit status. The host unwinds the view on error. */
KovarViewBudgetStatus kovar_view_budget_alloc_node(KovarViewBudget* budget);
KovarViewBudgetStatus kovar_view_budget_free_node(KovarViewBudget* budget);
KovarViewBudgetStatus kovar_view_budget_enter_depth(KovarViewBudget* budget);
KovarViewBudgetStatus kovar_view_budget_leave_depth(KovarViewBudget* budget);
KovarViewBudgetStatus kovar_view_budget_charge_steps(KovarViewBudget* budget, uint64_t steps);

/* URLs and patterns are NUL-terminated. Exact host matching is ASCII
 * case-insensitive and supports DNS names, canonical dotted IPv4 and bracketed
 * IPv6 literals. A *.domain pattern matches only proper DNS subdomains.
 * A permitted host applies to HTTP and HTTPS at any valid port. The host must
 * check the URL of each outbound request, including redirect destinations. */
KovarViewBudgetStatus kovar_view_sandbox_check_egress(const KovarViewBudget* budget,
                                                    const char* url);

#ifdef __cplusplus
}
#endif
