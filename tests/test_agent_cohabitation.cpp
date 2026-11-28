#include "keel/common/json.hpp"
#include "keel/ui/sim_window.hpp"

#include <iostream>
#include <source_location>
#include <stdexcept>

using namespace keel::ui;
using namespace keel::view_backend;
using keel::common::JsonReader;

namespace {

void check(bool pass, std::source_location where = std::source_location::current()) {
    if (!pass) throw std::runtime_error(std::string(where.function_name()) + ':' + std::to_string(where.line()));
}

struct Reply {
    explicit Reply(std::string message) : wire(std::move(message)), json(JsonReader(wire).read()) {}
    Reply(const Reply&) = delete;
    Reply& operator=(const Reply&) = delete;

    std::string wire;
    keel::common::Json json;
};

struct Fixture {
    ViewHirUnit hir;

    Fixture() { hir.templates.push_back({1, {}}); }

    uint32_t add(std::string kind, std::string label, uint32_t parent = 0) {
        auto& nodes = hir.templates.front().nodes;
        const auto index = uint32_t(nodes.size());
        if (parent) nodes[parent - 1].children.push_back({ChildKind::Node, index});
        nodes.emplace_back().structural_slot_id = index + 1;
        hir.agent_descriptors.push_back({.template_id = 1, .structural_slot_id = index + 1,
            .component_kind = std::move(kind), .label = std::move(label), .origin = AgentValueOrigin::Public});
        return index + 1;
    }

    void action(uint32_t slot, std::string name, std::vector<CodecId> args = {}) {
        const auto index = uint32_t(hir.callback_imports.size());
        hir.callback_imports.push_back({index + 1, index + 101, CallbackRole::AgentActionEntry, true, name});
        hir.agent_descriptors[slot - 1].actions.push_back({std::move(name), index, std::move(args)});
    }

    void attach(SimWindow& sim, AgentHost host = {}) const {
        const auto trusted = serialize_view_hir_json(hir);
        sim.attach_agent(trusted, generate_view_hir_agent_sidecar(trusted), std::move(host));
    }
};

void surgical_undo() {
    Fixture fixture;
    const auto slot = fixture.add("Slider", "Zoom");
    fixture.action(slot, "set_value", {CodecId::U32});
    SimWindow sim({640, 480});
    fixture.attach(sim);
    AgentState state{.value = Literal{CodecId::U32, 1}};
    std::vector<uint64_t> turns;
    const auto handle = sim.mount_agent({.template_id = 1, .structural_slot_id = slot,
        .read = [&] { return state; },
        .dispatch = [&](const AgentInvocation& call, std::stop_token) {
            state.value = call.args.front();
            ++state.version;
            turns.push_back(call.change.turn_id);
            return AgentDispatch{.committed = true};
        }});
    const auto set = [&](unsigned value) {
        const Reply reply(sim.act(R"({"steps":[{"ref":"Zoom","action":"set_value","args":[)" +
                                 std::to_string(value) + "]}]}"));
        check(reply.json.at("ok").flag());
    };
    const auto human = [&](ChangeSource source, unsigned value) {
        const auto previous = state.value;
        state.value = Literal{CodecId::U32, value};
        ++state.version;
        sim.record_agent_change(handle, previous, state.value, {source, ChangeReason::InputChange});
    };

    set(2);
    human(ChangeSource::Mouse, 3);
    set(4);
    human(ChangeSource::Keyboard, 5);
    set(6);
    human(ChangeSource::Human, 7);
    set(8);
    const Reply undone(sim.undo_source(UndoSource::Agent));
    check(state.value->bits == 7 && undone.json.at("reverted_entry_ids").items().size() == 4);
    check(undone.json.at("turn_id").number<uint64_t>() == 5);
    set(9);
    const Reply repeated(sim.undo_source(UndoSource::Agent));
    check(state.value->bits == 7 && repeated.json.at("reverted_entry_ids").items().size() == 1);
    check(turns == std::vector<uint64_t>{1, 2, 3, 4, 5, 6, 7});
    const Reply history(sim.history());
    for (const auto index : {1, 3, 5}) check(!history.json.items()[index].at("reverted").flag());
}

void ghost_preview() {
    Fixture fixture;
    const auto slot = fixture.add("Input", "Project name");
    fixture.action(slot, "set_value", {CodecId::GermanString24});
    auto& descriptor = fixture.hir.agent_descriptors.front();
    descriptor.policy_kind = AgentPolicy::Confirm;
    descriptor.confirmation_prompt = "Rename project?";

    SimWindow sim({640, 480});
    const auto input = sim.create_node(kNoNode,
        {.primitive = PrimitiveKind::Input, .role = Role::TextBox, .name = "Project name"});
    const auto human_target = sim.create_node(input,
        {.primitive = PrimitiveKind::Input, .role = Role::TextBox, .name = "Human editor"});
    (void)sim.commit();
    // The host owns the human focus channel and the composing input.
    NodeId human_focus = human_target;
    std::string composition = "draft";
    sim.on(human_target, EventKind::Input, [&](auto&, const auto& event) { composition += event.text; });
    const auto focus_before = sim.accessibility_tree_json();
    const auto mount_ops = sim.last_commit_mount_ops();
    const auto anchor = sim.layout().node(input).hitbox.rect;
    AgentState state{.value = Literal{CodecId::GermanString24, 0, "old"}};
    size_t publications = 0;
    size_t removals = 0;
    size_t approvals = 0;
    bool valid_preview = false;
    bool received_cancel = false;
    bool cancel_next = true;
    fixture.attach(sim, {
        .allow = [&](const AgentInvocation&, std::string_view, AgentHost::Time, std::stop_token token) {
            ++approvals;
            if (cancel_next) {
                received_cancel = sim.cancel_ghost_preview() && token.stop_requested();
                return AgentDecision::Allow;
            }
            sim.input_text(human_focus, "!");
            return AgentDecision::Allow;
        },
        .ghost_preview_changed = [&](const std::optional<GhostPreviewOverlay>& overlay) {
            if (!overlay) {
                ++removals;
                return;
            }
            ++publications;
            const auto current = sim.ghost_preview();
            valid_preview = current && current->target == overlay->target && overlay->anchor_node == input &&
                overlay->anchor_rect == anchor && overlay->non_focus_stealing &&
                overlay->action_label == "set_value" && overlay->prompt == "Rename project?" &&
                overlay->previous_value && overlay->previous_value->text == "old" &&
                overlay->proposed_value && overlay->proposed_value->text == "new" &&
                human_focus == human_target && sim.accessibility_tree_json() == focus_before &&
                sim.last_commit_mount_ops() == mount_ops;
        }});
    sim.mount_agent({.template_id = 1, .structural_slot_id = slot, .read = [&] { return state; },
        .dispatch = [&](const AgentInvocation& call, std::stop_token) {
            state.value = call.args.front();
            ++state.version;
            return AgentDispatch{.committed = true};
        },
        .preview_node = input});

    constexpr auto request = R"({"steps":[{"ref":"Project name","action":"set_value","args":["new"]}]})";
    const Reply cancelled(sim.act(request));
    check(cancelled.json.at("failed_step").at("code").text() == "cancelled");
    check(valid_preview && received_cancel && state.value->text == "old" && !sim.ghost_preview());
    cancel_next = false;
    const Reply allowed(sim.act(request));
    check(allowed.json.at("ok").flag() && state.value->text == "new");
    check(valid_preview && publications == 2 && removals == 2 && approvals == 2 && !sim.ghost_preview());
    check(human_focus == human_target && composition == "draft!");
}

void focus_scoped_commands() {
    Fixture fixture;
    const auto global = fixture.add("Button", "Save workspace");
    const auto editor = fixture.add("Button", "Save editor");
    fixture.action(global, "press");
    fixture.action(editor, "press");
    SimWindow sim({640, 480});
    CommandState editor_state;
    bool disable_on_approval = false;
    size_t approvals = 0;
    std::vector<std::pair<uint32_t, ChangeSource>> calls;
    fixture.attach(sim, {.allow = [&](const AgentInvocation&, std::string_view prompt, auto, auto) {
        ++approvals;
        if (disable_on_approval) editor_state.enabled = false;
        return prompt == "Save editor changes?" ? AgentDecision::Allow : AgentDecision::Deny;
    }});
    auto mount = [&](uint32_t slot, CommandSpec spec) {
        spec.invoke = [&, slot](const ChangeMeta& change) {
            calls.emplace_back(slot, change.source);
            return true;
        };
        return sim.mount_agent({.template_id = 1, .structural_slot_id = slot,
            .dispatch = [&, slot](const AgentInvocation& call, std::stop_token) {
                calls.emplace_back(slot, call.change.source);
                return AgentDispatch{.committed = true};
            },
            .commands = {{"press", std::move(spec)}}});
    };
    mount(global, {.id = "save.workspace", .label = "Save workspace", .shortcut = "Cmd+S"});
    const auto editor_handle = mount(editor, {.id = "save.editor", .label = "Save editor", .shortcut = "Cmd+S",
        .scope = 7, .read = [&] { return editor_state; }});
    auto& bridge = sim.agent();
    auto& registry = bridge.command_registry();
    check(registry.dispatch_shortcut("CMD+S") && calls.back() == std::pair{global, ChangeSource::Shortcut});
    check(registry.search("editor").empty());
    const std::array<CommandScope, 2> path{3, 7};
    registry.set_focus_path(path);
    check(registry.dispatch_shortcut("Cmd+S") && calls.back() == std::pair{editor, ChangeSource::Shortcut});
    check(registry.dispatch_shortcut("Cmd+K") && registry.palette_open());
    const auto filtered = registry.search("EDITOR");
    check(filtered.size() == 1 && filtered.front().id == "save.editor");
    const auto registered_editor = filtered.front().registration;
    check(registry.invoke_palette(registered_editor) && !registry.palette_open());
    check(calls.back() == std::pair{editor, ChangeSource::Keyboard});

    const auto act = [&] {
        return Reply(sim.act(R"({"steps":[{"ref":"Save editor","action":"press","args":[]}]})"));
    };
    editor_state.enabled = false;
    check(registry.search("editor").empty() && registry.dispatch_shortcut("Cmd+S"));
    check(calls.back() == std::pair{global, ChangeSource::Shortcut});
    check(act().json.at("failed_step").at("code").text() == "command_unavailable");
    check(Reply(bridge.commands("editor")).json.at("commands").items().empty());
    editor_state = {.policy = AgentPolicy::Hidden};
    check(Reply(bridge.commands("editor")).json.at("commands").items().empty());
    check(act().json.at("failed_step").at("code").text() == "target_not_found");
    check(registry.search("editor").size() == 1);

    editor_state = {.policy = AgentPolicy::Confirm, .confirmation_prompt = "Save editor changes?"};
    const Reply discovered(bridge.commands("editor"));
    const auto& matches = discovered.json.at("commands").items();
    check(matches.size() == 1 && matches.front().at("action").text() == "press" &&
          matches.front().at("policy_kind").text() == "Confirm");
    check(act().json.at("ok").flag() && approvals == 1 && calls.back() == std::pair{editor, ChangeSource::Agent});
    const auto previous_calls = calls.size();
    disable_on_approval = true;
    check(act().json.at("failed_step").at("code").text() == "command_unavailable" && calls.size() == previous_calls);
    check(sim.unmount_agent(editor_handle) && !registry.active(registered_editor));
}

} // namespace

int main() {
    try {
        surgical_undo();
        ghost_preview();
        focus_scoped_commands();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
