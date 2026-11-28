#include "keel/ui/agent_bridge.hpp"

#include "keel/obs/agent_stream.hpp"

#include <unicode/brkiter.h>
#include <unicode/normalizer2.h>
#include <unicode/uchar.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <mutex>
#include <stdexcept>

namespace keel::ui {
namespace {

using namespace view_backend;
using enum AgentPolicy;
using obs::json_quote;
using Fields = std::vector<std::pair<std::string, std::string>>;

constexpr std::string_view redacted = "[redacted]";
constexpr size_t snapshot_limit = 100;
constexpr size_t virtual_limit = 50;

std::string array_json(const auto& items, auto encode) {
    std::string out = "[";
    for (const auto& item : items) {
        if (out.size() > 1) out += ',';
        out += encode(item);
    }
    return out + ']';
}

std::string object_json(const Fields& fields) {
    std::string out = "{";
    for (const auto& [key, value] : fields) {
        if (out.size() > 1) out += ',';
        out += json_quote(key) + ':' + value;
    }
    return out + '}';
}

const char* boolean(bool value) { return value ? "true" : "false"; }

std::string float_json(auto value) {
    char digits[64];
    if (!std::isfinite(value)) return "null";
    const auto result = std::to_chars(digits, digits + sizeof(digits), value);
    return result.ec == std::errc{} ? std::string(digits, result.ptr) : "null";
}

std::string value_json(const std::optional<Literal>& value) {
    if (!value) return "null";
    switch (value->codec_id) {
        case CodecId::Bool: return boolean(value->bits != 0);
        case CodecId::I32: return std::to_string(std::bit_cast<int32_t>(uint32_t(value->bits)));
        case CodecId::I64: return json_quote(std::to_string(std::bit_cast<int64_t>(value->bits)));
        case CodecId::U32:
        case CodecId::EnumTag32: return std::to_string(uint32_t(value->bits));
        case CodecId::U64: return json_quote(std::to_string(value->bits));
        case CodecId::F32: return float_json(std::bit_cast<float>(uint32_t(value->bits)));
        case CodecId::F64: return float_json(std::bit_cast<double>(value->bits));
        case CodecId::GermanString24: return json_quote(value->text);
        case CodecId::SignalHandle8: return "null";
    }
    return "null";
}

std::string item_value_json(const AgentItem& item) {
    return std::visit([](const auto& value) -> std::string {
        using T = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<T, std::string>) return json_quote(value);
        else if constexpr (std::is_same_v<T, bool>) return boolean(value);
        else return std::to_string(value);
    }, item.value);
}

icu::UnicodeString fold(std::string_view text) {
    UErrorCode status = U_ZERO_ERROR;
    const auto* normalizer = icu::Normalizer2::getNFDInstance(status);
    if (U_FAILURE(status)) throw std::runtime_error("Unicode normalization unavailable");
    auto input = icu::UnicodeString::fromUTF8(text);
    icu::UnicodeString decomposed;
    normalizer->normalize(input.foldCase(), decomposed, status);
    if (U_FAILURE(status)) throw std::runtime_error("Unicode normalization failed");
    icu::UnicodeString result;
    for (int32_t i = 0; i < decomposed.length();) {
        const auto ch = decomposed.char32At(i);
        const auto type = u_charType(ch);
        if (type != U_NON_SPACING_MARK && type != U_COMBINING_SPACING_MARK && type != U_ENCLOSING_MARK)
            result.append(ch);
        i += U16_LENGTH(ch);
    }
    return result;
}

class WordMatch {
public:
    explicit WordMatch(std::string_view text) : needle_(fold(text)) {
        if (needle_.isEmpty()) return;
        UErrorCode status = U_ZERO_ERROR;
        boundaries_.reset(icu::BreakIterator::createWordInstance(icu::Locale::getRoot(), status));
        if (U_FAILURE(status)) throw std::runtime_error("Unicode word boundaries unavailable");
    }

    bool in(std::string_view text) const {
        if (!boundaries_ || text.empty()) return false;
        const auto haystack = fold(text);
        boundaries_->setText(haystack);
        for (int32_t at = haystack.indexOf(needle_); at >= 0; at = haystack.indexOf(needle_, at + 1)) {
            if (boundaries_->isBoundary(at) && boundaries_->isBoundary(at + needle_.length())) return true;
        }
        return false;
    }

private:
    icu::UnicodeString needle_;
    std::unique_ptr<icu::BreakIterator> boundaries_;
};

std::string ref(AgentHandle handle) { return "c" + std::to_string(handle.generation); }

std::string descriptor_ref(const AgentNodeDescriptor& d) {
    return "d:" + std::to_string(d.template_id) + ':' + std::to_string(d.structural_slot_id);
}

std::optional<uint64_t> ref_generation(std::string_view text) {
    if (text.size() < 2 || text.front() != 'c' ||
        !std::ranges::all_of(text.substr(1), [](char c) { return c >= '0' && c <= '9'; })) return {};
    uint64_t generation = 0;
    const auto result = std::from_chars(text.data() + 1, text.data() + text.size(), generation);
    if (result.ec != std::errc{} || ref({0, generation}) != text) return 0;
    return generation;
}

struct Policy {
    bool hidden = false;
    bool denied = false;
    std::optional<AgentPolicy> mask;
    std::string prompt;
};

Policy attenuate(Policy parent, const AgentSchemaNode& schema) {
    const auto& d = schema.descriptor;
    parent.hidden |= d.policy_kind == Hidden;
    parent.denied |= d.policy_kind == Deny;
    if (d.policy_kind == Secret || schema.output_mask == Secret) parent.mask = Secret;
    else if (!parent.mask && (d.policy_kind == Redact || schema.output_mask == Redact)) parent.mask = Redact;
    if (!d.confirmation_prompt.empty()) {
        if (parent.prompt.empty() || d.confirmation_prompt == parent.prompt ||
            d.confirmation_prompt.starts_with(parent.prompt + "; ")) {
            parent.prompt = d.confirmation_prompt;
        } else {
            parent.prompt += "; " + d.confirmation_prompt;
        }
    }
    return parent;
}

std::string_view policy_name(const Policy& policy) {
    if (policy.denied) return "Deny";
    if (policy.mask == Secret) return "Secret";
    if (policy.mask == Redact) return "Redact";
    return policy.prompt.empty() ? "Allow" : "Confirm";
}

bool secret_action(std::string_view name) { return name == "set_value" || name == "clear"; }

struct Node {
    AgentHandle handle;
    const AgentSchemaNode& schema;
    AgentMount binding;
    Policy policy;

    const AgentNodeDescriptor& descriptor() const { return schema.descriptor; }
    AgentState read() const { return binding.read ? binding.read() : AgentState{}; }
};

using NodePtr = std::shared_ptr<Node>;

struct Candidate {
    NodePtr node;
    // A collection option provides an implicit value when the action takes it.
    const AgentItem* item = nullptr;
};

struct Resolution {
    std::vector<Candidate> matches;
    std::string_view code;
};

std::string_view trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == s.npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

std::vector<std::string_view> address_parts(std::string_view text) {
    std::vector<std::string_view> parts;
    for (auto separator = text.find('>'); separator != text.npos; separator = text.find('>')) {
        parts.push_back(trim(text.substr(0, separator)));
        text.remove_prefix(separator + 1);
    }
    parts.push_back(trim(text));
    return parts;
}

bool kind_is(const Node& node, std::string_view kind) {
    return fold(node.descriptor().component_kind) == fold(kind);
}

bool supports(const Node& node, std::string_view action) {
    if (action.empty()) return true;
    if (node.policy.denied) return false;
    if (node.policy.mask == Secret && !secret_action(action)) return false;
    const auto& actions = node.descriptor().actions;
    return action == "expect" || std::ranges::find(actions, action, &AgentAction::name) != actions.end();
}

std::vector<std::string> disclosure_path(const Node& node) {
    auto path = node.descriptor().section_chain;
    const auto& label = node.descriptor().label;
    if (path.empty() || path.back() != label) path.push_back(label);
    return path;
}

AgentSidecar load_kview(std::span<const uint8_t> bytes, const ViewHostRegistry& registry,
                        bool sandbox_mode, std::string_view sidecar) {
    const auto verified = verify_kview_module(bytes, registry, sandbox_mode, sidecar);
    if (!verified) throw std::invalid_argument(verified.diagnostic);
    return read_agent_sidecar({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, sidecar);
}

AgentSidecar load_hir(std::string_view hir, std::string_view sidecar) {
    auto verified = verify_view_hir_agent_sidecar(hir, sidecar);
    verified.nodes = project_agent_schema(parse_view_hir_json(hir));
    return verified;
}

} // namespace

struct AgentBridge::Impl {
    explicit Impl(AgentSidecar sidecar) : schema(std::move(sidecar.nodes)) {}

    const std::vector<AgentSchemaNode> schema;
    std::recursive_mutex mutex;
    std::vector<NodePtr> slots;
    std::vector<uint32_t> free_slots;
    std::map<uint64_t, NodePtr> view;
    uint64_t next_generation = 1;

    const AgentSchemaNode* descriptor(uint32_t tid, uint32_t slot) const {
        const auto found = std::ranges::lower_bound(schema, std::pair{tid, slot}, {}, [](const auto& node) {
            return std::pair{node.descriptor.template_id, node.descriptor.structural_slot_id};
        });
        return found != schema.end() && found->descriptor.template_id == tid &&
               found->descriptor.structural_slot_id == slot ? &*found : nullptr;
    }

    NodePtr live(AgentHandle handle) const {
        if (handle.idx >= slots.size()) return {};
        const auto& node = slots[handle.idx];
        return node && node->handle == handle ? node : nullptr;
    }

    std::vector<NodePtr> ancestors(const Node& node) const {
        std::vector<NodePtr> result;
        auto parent = node.binding.parent;
        while (parent) {
            auto current = live(*parent);
            if (!current) break;
            parent = current->binding.parent;
            result.push_back(std::move(current));
        }
        std::ranges::reverse(result);
        return result;
    }

    bool within(const Node& node, const NodePtr& root) const {
        if (!root || node.handle == root->handle) return true;
        return std::ranges::any_of(ancestors(node), [&](const auto& parent) { return parent == root; });
    }

    bool active(const Node& node, const AgentState& state) const {
        return !node.policy.hidden && state.shown &&
            std::ranges::all_of(ancestors(node), [](const auto& parent) {
                const auto info = parent->read();
                return info.shown && info.is_open != false;
            });
    }

    std::string row(const Node& node) const {
        const auto slot = node.descriptor().row_text_slot;
        if (!slot || node.policy.mask) return {};
        for (const auto& [generation, peer] : view) {
            if (peer->descriptor().template_id != node.descriptor().template_id ||
                peer->descriptor().structural_slot_id != *slot ||
                peer->binding.key != node.binding.key || peer->binding.parent != node.binding.parent ||
                peer->policy.mask || peer->policy.hidden || !agent_value_is_public(peer->schema)) continue;
            const auto value = peer->read().value;
            if (value && value->codec_id == CodecId::GermanString24) return value->text;
        }
        return {};
    }

    std::string public_value(const Node& node, const AgentState& state) const {
        return node.policy.mask ? json_quote(redacted) : value_json(state.value);
    }

    std::string entry(const Node& node, const AgentState& state) const {
        const auto& d = node.descriptor();
        Fields fields{{"ref", json_quote(ref(node.handle))}, {"component", json_quote(d.component_kind)},
                      {"label", json_quote(d.label)}, {"policy_kind", json_quote(policy_name(node.policy))}};
        if (!d.section_chain.empty())
            fields.emplace_back("section_chain", array_json(d.section_chain, json_quote));
        const auto row_text = row(node);
        if (!row_text.empty()) fields.emplace_back("row", json_quote(row_text));
        const bool is_default = state.value && state.value->codec_id == CodecId::Bool &&
                                node.binding.default_boolean == (state.value->bits != 0);
        if (node.policy.mask || (state.value && !is_default)) fields.emplace_back("value", public_value(node, state));
        if (state.is_set) fields.emplace_back("is_set", boolean(*state.is_set));
        if (state.is_open) fields.emplace_back("is_open", boolean(*state.is_open));
        if (node.policy.mask == Secret) fields.emplace_back("error", json_quote(redacted));
        else if (state.error) fields.emplace_back("error", json_quote(node.policy.mask ? redacted : *state.error));
        if (!node.policy.prompt.empty()) fields.emplace_back("confirmation_prompt", json_quote(node.policy.prompt));
        std::vector<std::string> actions;
        for (const auto& action : d.actions)
            if (supports(node, action.name)) actions.push_back(action.name);
        if (!actions.empty()) fields.emplace_back("actions", array_json(actions, json_quote));
        const auto& items = d.value_domain.items;
        if (!node.policy.mask && items.size() > 10) fields.emplace_back("more", std::to_string(items.size()));
        else if (!node.policy.mask && !items.empty()) {
            fields.emplace_back("items", array_json(items, [](const AgentItem& item) {
                return object_json({{"value", item_value_json(item)}, {"label", json_quote(item.label)}});
            }));
        }
        return object_json(fields);
    }

    bool include(const Node& node, const AgentState& state) const {
        return active(node, state) && !(state.is_open == false && state.repeats_trigger && kind_is(node, "Tooltip")) &&
               !(!state.error && node.policy.mask != Secret && kind_is(node, "Field"));
    }

    bool popup(const Node& node, const AgentState& state) const {
        if (state.is_open != false && state.popup) return true;
        return std::ranges::any_of(ancestors(node), [](const auto& parent) {
            const auto info = parent->read();
            return info.popup && info.is_open != false;
        });
    }

    std::string candidates(const Resolution& result) const {
        return array_json(result.matches, [&](const Candidate& candidate) {
            const auto& node = *candidate.node;
            Fields fields{{"label", json_quote(node.descriptor().label)}};
            if (active(node, node.read())) fields.emplace_back("ref", json_quote(ref(node.handle)));
            const auto row_text = row(node);
            if (!row_text.empty()) fields.emplace_back("row", json_quote(row_text));
            return object_json(fields);
        });
    }

    Resolution resolve(const AgentAddress& address, std::string_view action = {}, bool label_only = false) const {
        auto exact = [](const NodePtr& node) -> Resolution {
            if (!node) return {{}, "stale_ref"};
            if (node->policy.hidden) return {{}, "target_not_found"};
            return {{{node}}, {}};
        };
        if (const auto* handle = std::get_if<AgentHandle>(&address)) return exact(live(*handle));
        const auto& text = std::get<std::string>(address);
        if (const auto generation = ref_generation(text)) {
            const auto found = view.find(*generation);
            return exact(found == view.end() ? nullptr : found->second);
        }
        if (text.starts_with("d:")) return {{}, "stale_ref"};

        const auto parts = address_parts(text);
        const WordMatch match(parts.back());
        std::vector<NodePtr> dialogs;
        for (const auto& [generation, node] : view) {
            if (node->policy.hidden || !kind_is(*node, "Dialog")) continue;
            const auto state = node->read();
            if (state.is_open == true && active(*node, state)) dialogs.push_back(node);
        }
        for (int level = 2; level <= (label_only ? 2 : 5); ++level) {
            std::vector<Candidate> matches;
            for (const auto& [generation, node] : view) {
                if (node->policy.hidden) continue;
                const auto& d = node->descriptor();
                switch (level) {
                    case 2:
                        if (parts.size() > 1) {
                            if (parts.size() != d.section_chain.size() + 1) break;
                            const auto sections = std::span(parts).first(parts.size() - 1);
                            if (!std::ranges::equal(sections, d.section_chain, [](auto a, const auto& b) {
                                    return fold(a) == fold(b);
                                })) break;
                        }
                        if (match.in(d.label) || (!label_only && match.in(row(*node)))) matches.push_back({node});
                        break;
                    case 3:
                        if (!node->policy.mask && parts.size() == 1) {
                            const AgentItem* selected = nullptr;
                            bool multiple = false;
                            for (const auto& item : d.value_domain.items) {
                                if (!match.in(item.label)) continue;
                                multiple |= selected != nullptr;
                                selected = &item;
                            }
                            if (selected) matches.push_back({node, multiple ? nullptr : selected});
                        }
                        break;
                    case 4:
                        if (kind_is(*node, text)) matches.push_back({node});
                        break;
                    case 5:
                        if (dialogs.size() == 1 && kind_is(*node, "Button") && !node->policy.mask &&
                            within(*node, dialogs[0])) {
                            const auto state = node->read();
                            if (active(*node, state) && state.button_text.value_or(d.label) == text)
                                matches.push_back({node});
                        }
                        break;
                }
            }
            if (matches.empty()) continue;
            std::vector<Candidate> supported;
            std::ranges::copy_if(matches, std::back_inserter(supported),
                [&](const auto& candidate) { return supports(*candidate.node, action); });
            if (supported.size() == 1) return {std::move(supported), {}};
            if (supported.size() > 1) return {std::move(supported), "ambiguous_target"};
            if (matches.size() == 1 && matches[0].node->policy.denied) return {std::move(matches), {}};
            if (matches.size() == 1) return {std::move(matches), "invalid_structure"};
            return {std::move(matches), "ambiguous_target"};
        }
        return {{}, "target_not_found"};
    }

    std::string query_entries(const AgentQuery& request, const NodePtr& root) const {
        const WordMatch match(request.text);
        std::vector<std::string> entries;
        if (root && !root->policy.mask && root->binding.virtual_page &&
            (root->descriptor().agent_flags & FLAG_VIRTUAL_SOURCE) && active(*root, root->read())) {
            const auto page = root->binding.virtual_page(request.from, virtual_limit);
            for (const auto& item : std::span(page.rows).first(std::min(virtual_limit, page.rows.size()))) {
                if (!request.text.empty() && !match.in(item.label)) continue;
                const auto node = item.mounted ? live(*item.mounted) : nullptr;
                if (node && within(*node, root)) {
                    const auto state = node->read();
                    if (include(*node, state) && (request.kind.empty() || kind_is(*node, request.kind)))
                        entries.push_back(entry(*node, state));
                } else if (!item.mounted) {
                    const auto* schema = descriptor(item.template_id, item.structural_slot_id);
                    if (!schema || !agent_value_is_public(*schema)) continue;
                    const auto& d = schema->descriptor;
                    if (!request.kind.empty() && fold(request.kind) != fold(d.component_kind)) continue;
                    entries.push_back(object_json({{"component", json_quote(d.component_kind)},
                                                   {"label", json_quote(item.label)}, {"off_page", "true"}}));
                }
            }
            Fields fields{{"entries", array_json(entries, std::identity{})}};
            if (page.from && *page.from > request.from) fields.emplace_back("from", std::to_string(*page.from));
            return object_json(fields);
        }
        for (const auto& [generation, node] : view) {
            if (node->policy.hidden || !within(*node, root)) continue;
            const auto state = node->read();
            if (!include(*node, state) || (!request.kind.empty() && !kind_is(*node, request.kind))) continue;
            const auto& d = node->descriptor();
            if (!request.text.empty() && !match.in(d.label) && !match.in(row(*node)) &&
                (node->policy.mask || !std::ranges::any_of(d.value_domain.items, [&](const auto& item) {
                    return match.in(item.label);
                }))) continue;
            entries.push_back(entry(*node, state));
        }
        return object_json({{"entries", array_json(entries, std::identity{})}});
    }
};

AgentBridge::AgentBridge(std::string_view hir, std::string_view sidecar)
    : impl_(std::make_unique<Impl>(load_hir(hir, sidecar))) {}

AgentBridge::AgentBridge(std::span<const uint8_t> kview, const ViewHostRegistry& registry,
                         bool sandbox_mode, std::string_view sidecar)
    : impl_(std::make_unique<Impl>(load_kview(kview, registry, sandbox_mode, sidecar))) {}

AgentBridge::~AgentBridge() = default;

AgentHandle AgentBridge::mount(AgentMount mount) {
    const std::lock_guard lock(impl_->mutex);
    const auto schema = impl_->descriptor(mount.template_id, mount.structural_slot_id);
    if (!schema) throw std::invalid_argument("unknown agent descriptor");
    const auto parent = mount.parent ? impl_->live(*mount.parent) : nullptr;
    if (mount.parent && !parent) throw std::invalid_argument("stale agent parent");
    if (std::ranges::any_of(impl_->view, [&](const auto& pair) {
            const auto& node = *pair.second;
            return &node.schema == &*schema && node.binding.key == mount.key && node.binding.parent == mount.parent;
        })) throw std::invalid_argument("duplicate agent mount key");
    if (impl_->next_generation == 0 ||
        (impl_->free_slots.empty() && impl_->slots.size() >= kNoIndex)) {
        throw std::overflow_error("agent handle space exhausted");
    }
    const auto index = impl_->free_slots.empty() ? uint32_t(impl_->slots.size()) : impl_->free_slots.back();
    const AgentHandle handle{index, impl_->next_generation++};
    auto policy = attenuate(parent ? parent->policy : Policy{}, *schema);
    auto node = std::make_shared<Node>(Node{handle, *schema, std::move(mount), std::move(policy)});
    if (index == impl_->slots.size()) impl_->slots.push_back(node);
    else {
        impl_->free_slots.pop_back();
        impl_->slots[index] = node;
    }
    impl_->view.emplace(handle.generation, node);
    return handle;
}

bool AgentBridge::unmount(AgentHandle handle) {
    const std::lock_guard lock(impl_->mutex);
    const auto node = impl_->live(handle);
    if (!node) return false;
    std::vector<AgentHandle> retired;
    for (const auto& [generation, candidate] : impl_->view)
        if (impl_->within(*candidate, node)) retired.push_back(candidate->handle);
    for (const auto old : retired) {
        impl_->view.erase(old.generation);
        impl_->slots[old.idx].reset();
        impl_->free_slots.push_back(old.idx);
    }
    return true;
}

std::string AgentBridge::snapshot() {
    const std::lock_guard lock(impl_->mutex);
    std::vector<std::pair<NodePtr, AgentState>> entries;
    std::vector<std::vector<std::string>> closed;
    for (const auto& [generation, node] : impl_->view) {
        if (node->policy.hidden) continue;
        auto state = node->read();
        if (state.is_open == false && (node->descriptor().agent_flags & FLAG_REVEALS_CHILDREN) &&
            impl_->active(*node, state)) closed.push_back(disclosure_path(*node));
        if (impl_->include(*node, state)) entries.emplace_back(node, std::move(state));
    }
    std::ranges::stable_partition(entries, [&](const auto& entry) {
        return impl_->popup(*entry.first, entry.second);
    });
    std::vector<std::string> result;
    for (const auto& [node, state] : std::span(entries).first(std::min(snapshot_limit, entries.size()))) {
        result.push_back(impl_->entry(*node, state));
    }
    if (entries.size() > snapshot_limit) {
        result.push_back(object_json({{"ref", json_quote("more")}, {"component", json_quote("more")},
                                      {"more", std::to_string(entries.size() - snapshot_limit)}}));
    }
    if (!closed.empty()) {
        result.push_back(object_json({{"ref", json_quote("closed")}, {"component", json_quote("closed")},
            {"closed", array_json(closed, [](const auto& path) { return array_json(path, json_quote); })}}));
    }
    return array_json(result, std::identity{});
}

std::string AgentBridge::query(const AgentQuery& request) {
    const std::lock_guard lock(impl_->mutex);
    NodePtr root;
    if (request.within) {
        const auto resolved = impl_->resolve(*request.within, {}, true);
        if (!resolved.code.empty()) {
            Fields fields{{"code", json_quote(resolved.code)}};
            if (resolved.code == "ambiguous_target") fields.emplace_back("candidates", impl_->candidates(resolved));
            return object_json(fields);
        }
        root = resolved.matches.front().node;
    }
    return impl_->query_entries(request, root);
}

} // namespace keel::ui
