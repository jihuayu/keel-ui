#pragma once

#include "keel/view_backend/agent_schema.hpp"

#include <functional>
#include <memory>

namespace keel::ui {

struct AgentHandle {
    uint32_t idx;
    uint64_t generation;
    bool operator==(const AgentHandle&) const = default;
};

using AgentAddress = std::variant<std::string, AgentHandle>;

struct AgentState {
    std::optional<view_backend::Literal> value;
    std::optional<bool> is_set;
    std::optional<bool> is_open;
    std::optional<std::string> error;
    std::optional<std::string> button_text;
    bool shown = true;
    bool popup = false;
    bool repeats_trigger = false;
    // Advance this on committed state changes, including changes with no public value.
    uint64_t version = 0;
};

struct AgentVirtualRow {
    uint32_t template_id;
    uint32_t structural_slot_id;
    std::string label;
    std::optional<AgentHandle> mounted;
};

struct AgentVirtualPage {
    std::vector<AgentVirtualRow> rows;
    std::optional<size_t> from;
};

// Installed by the trusted renderer in view order, including logical instances
// behind closed disclosures. The key is stable across remounts and must be
// unique within this descriptor and parent. It is never used as a live ref.
struct AgentMount {
    uint32_t template_id;
    uint32_t structural_slot_id;
    std::optional<AgentHandle> parent;
    std::string key;
    std::function<AgentState()> read;
    std::optional<bool> default_boolean;
    // A pure source read with a maximum row count, independent of the viewport.
    std::function<AgentVirtualPage(size_t from, size_t limit)> virtual_page;
};

struct AgentQuery {
    std::string text;
    std::string kind;
    std::optional<AgentAddress> within;
    size_t from = 0;
};

struct AgentToolHints {
    bool untrustedContentHint = true;
    bool readOnlyHint = false;
    bool consequentialHint = false;
};

class AgentBridge {
public:
    static constexpr AgentToolHints snapshot_hints{.readOnlyHint = true};
    static constexpr AgentToolHints query_hints{};
    static constexpr AgentToolHints act_hints{.consequentialHint = true};

    AgentBridge(std::string_view trusted_view_hir, std::string_view sidecar);
    AgentBridge(std::span<const uint8_t> trusted_kview,
                const view_backend::ViewHostRegistry& registry,
                bool sandbox_mode, std::string_view sidecar);
    ~AgentBridge();

    AgentBridge(const AgentBridge&) = delete;
    AgentBridge& operator=(const AgentBridge&) = delete;

    AgentHandle mount(AgentMount mount);
    bool unmount(AgentHandle handle);

    [[nodiscard]] std::string snapshot();
    [[nodiscard]] std::string query(const AgentQuery& request);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::ui
