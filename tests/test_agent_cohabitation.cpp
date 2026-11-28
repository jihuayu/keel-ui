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

} // namespace

int main() {
    try {
        surgical_undo();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
