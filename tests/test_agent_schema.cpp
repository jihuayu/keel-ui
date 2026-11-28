#include "keel/view_backend/agent_schema.hpp"

#include "keel/common/json.hpp"
#include "keel/common/sha256.hpp"

#include <algorithm>
#include <iostream>
#include <source_location>

using namespace keel::view_backend;
using enum AgentPolicy;

namespace {

void check(bool condition, const std::source_location where = std::source_location::current()) {
    if (!condition)
        throw std::runtime_error("check failed on line " + std::to_string(where.line()));
}

void rejects(auto attempt, std::string_view diagnostic,
             const std::source_location where = std::source_location::current()) {
    try {
        attempt();
    } catch (const std::runtime_error& error) {
        check(std::string_view(error.what()).find(diagnostic) != std::string_view::npos, where);
        return;
    }
    check(false, where);
}

ViewHirUnit settings() {
    ViewHirUnit unit;
    unit.target_abi_id = 0x10008;
    unit.callback_imports = {{17, 71, CallbackRole::AgentActionEntry, true, "set_token"},
                             {18, 72, CallbackRole::AgentActionEntry, true, "clear_token"},
                             {19, 73, CallbackRole::AgentActionEntry, true, "save"}};
    auto& root = unit.templates.emplace_back();
    root.template_id = 4;
    root.nodes.resize(5);
    for (uint32_t i = 0; i < root.nodes.size(); ++i)
        root.nodes[i].structural_slot_id = i + 1;
    root.nodes[0].children = {{ChildKind::Node, 1}, {ChildKind::Node, 2}, {ChildKind::Node, 3}};
    root.nodes[3].children = {{ChildKind::Node, 4}};
    root.nodes[1].primitive = PrimitiveKind::Input;
    root.nodes[1].source_span = {"/keel-ws/keel-ui/settings.keel", 4, 3, 4, 29};

    AgentNodeDescriptor container;
    container.template_id = 4;
    container.structural_slot_id = 1;
    container.component_kind = "tabs";
    container.label = "设置";
    container.origin = AgentValueOrigin::Public;
    container.policy_kind = Confirm;
    container.confirmation_prompt = "Update settings?";
    container.agent_flags = FLAG_REVEALS_CHILDREN | FLAG_CLOSED_DOMAIN;
    container.value_domain.kind = AgentDomainKind::ClosedItems;
    container.value_domain.items = {{std::string("general"), "General"}, {int64_t{2}, "Delivery"}};

    AgentNodeDescriptor token;
    token.template_id = 4;
    token.structural_slot_id = 2;
    token.component_kind = "input";
    token.label = "API token";
    token.origin = AgentValueOrigin::Sensitive;
    token.section_chain = {"General"};
    token.value_domain.kind = AgentDomainKind::Text;
    token.policy_kind = Confirm;
    token.confirmation_prompt = "Replace the token?";
    token.actions = {{"set_value", 0, {CodecId::GermanString24}}, {"clear", 1, {}}, {"press", 2, {}}};

    AgentNodeDescriptor save;
    save.template_id = 4;
    save.structural_slot_id = 3;
    save.component_kind = "button";
    save.label = "Save\nchanges";
    save.section_chain = {"General"};
    save.origin = AgentValueOrigin::ProvenDerived;
    save.actions = {{"press", 2, {}}};

    auto hidden = container;
    hidden.structural_slot_id = 4;
    hidden.component_kind = "section";
    hidden.label = "Recovery";
    hidden.policy_kind = Hidden;
    hidden.confirmation_prompt.clear();
    hidden.agent_flags = 0;
    hidden.value_domain = {};

    auto child = save;
    child.structural_slot_id = 5;
    child.label = "Recovery code";
    child.policy_kind = Allow;
    unit.agent_descriptors = {child, token, save, hidden, container};
    return unit;
}

void generates_settings_sidecar() {
    const auto unit = settings();
    const auto hir = serialize_view_hir_json(unit);
    check(parse_view_hir_json(hir) == unit);
    const auto sidecar_json = generate_view_hir_agent_sidecar(hir, true);
    const auto json = keel::common::JsonReader(sidecar_json).read();
    check(json.at("schema").text() == kAgentSchema);
    check(json.at("view_digest").text() == keel::common::sha256_hex(hir));
    check(json.at("schema_digest").text().size() == 64 && json.at("policy_digest").text().size() == 64);

    const auto& nodes = json.at("nodes").items();
    check(nodes.size() == 5);
    check(nodes[0].at("ref_id").text() == "d:4:1");
    check(nodes[0].at("label").text() == "设置");
    check(nodes[0].at("value_domain").at("items").items().size() == 2);
    check(nodes[1].at("policy_kind").text() == "Secret");
    check(nodes[1].at("confirmation_prompt").text() == "Update settings?; Replace the token?");
    check(nodes[1].at("actions").items().size() == 2);
    check(nodes[1].at("source_span").at("file").text() == "/keel-ws/keel-ui/settings.keel");
    check(nodes[2].at("policy_kind").text() == "Confirm");
    check(nodes[2].at("label").text() == "Save\nchanges");
    check(nodes[4].at("policy_kind").text() == "Hidden");
    check(nodes[4].at("actions").items().empty());

    auto reordered = unit;
    std::ranges::reverse(reordered.agent_descriptors);
    const auto reordered_json = generate_view_hir_agent_sidecar(serialize_view_hir_json(reordered));
    const auto reordered_sidecar = keel::common::JsonReader(reordered_json).read();
    check(reordered_sidecar.at("schema_digest").text() == json.at("schema_digest").text());
    check(reordered_sidecar.at("policy_digest").text() == json.at("policy_digest").text());
    check(verify_view_hir_agent_sidecar(hir, sidecar_json).nodes.size() == 5);
    rejects([&] { (void)verify_view_hir_agent_sidecar(hir + "\n", sidecar_json); }, "view_digest");
}

void rejects_explicit_sensitive_allow() {
    auto unit = settings();
    auto& token = unit.agent_descriptors[1];
    token.policy_kind = Allow;
    token.confirmation_prompt.clear();
    rejects([&] { (void)project_agent_schema(unit); }, "E_UI_SENSITIVE_EXPOSED");
}

void hides_unknown_origin() {
    auto unit = settings();
    auto& save = unit.agent_descriptors[2];
    save.origin = AgentValueOrigin::Unknown;
    save.policy_kind = Allow;
    const auto projected = project_agent_schema(unit);
    check(projected[2].descriptor.policy_kind == Hidden);
    check(projected[2].descriptor.actions.empty());
}

void inherits_policy_across_templates() {
    auto unit = settings();
    auto& container = unit.agent_descriptors.back();
    container.policy_kind = Deny;
    container.confirmation_prompt.clear();
    auto& root = unit.templates.front();
    root.nodes[0].children.push_back({ChildKind::When, 9, kNoIndex, 6,
                                      {{ExprOp::Literal, {CodecId::Bool, 1, {}}}}});
    unit.templates.push_back({9, {{.structural_slot_id = 7}}});
    AgentNodeDescriptor node;
    node.template_id = 9;
    node.structural_slot_id = 7;
    node.component_kind = "input";
    node.label = "Email";
    node.origin = AgentValueOrigin::Public;
    node.policy_kind = Redact;
    unit.agent_descriptors.push_back(node);
    const auto projected = project_agent_schema(unit);
    check(projected[1].descriptor.policy_kind == Deny);
    check(projected[1].output_mask == Secret && projected[1].descriptor.actions.empty());
    check(projected.back().descriptor.policy_kind == Deny);
    check(projected.back().output_mask == Redact);
}

} // namespace

int main() {
    try {
        generates_settings_sidecar();
        rejects_explicit_sensitive_allow();
        hides_unknown_origin();
        inherits_policy_across_templates();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
