#include "ui_sim.hpp"

#if KEEL_HAS_UI_SIM
#include "keel/ui/sim_window.hpp"
#include <algorithm>
#include <locale>
#include <map>
#include <set>
#endif

#include <iostream>

namespace keel::ui_tool {

int run_sim(const Arguments& args) {
    constexpr auto usage = "usage: keel-ui sim --trace <view.hir.json-or-jsonl>\n";
    if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h")) {
        std::cout << usage;
        return 0;
    }
#if KEEL_HAS_UI_SIM
    if (args.size() != 2 || args[0] != "--trace") {
        std::cerr << usage;
        return 2;
    }
    const auto units = view_backend::parse_view_hir_records(read_file(args[1]));
    if (units.empty()) throw std::runtime_error("input contains no ViewHIR records");
    std::map<uint64_t, const view_backend::ViewHirUnit*> by_id;
    std::set<uint64_t> child_ids;
    for (const auto& unit : units) {
        if (!by_id.emplace(unit.view_id, &unit).second)
            throw std::runtime_error("duplicate ViewHIR unit " + std::to_string(unit.view_id));
        for (const auto& child : unit.child_imports) child_ids.insert(child.child_view_id);
    }
    // Trace the first top-level view in the file's order.
    const auto root = std::ranges::find_if(units, [&](const auto& unit) { return !child_ids.contains(unit.view_id); });
    if (root == units.end()) throw std::runtime_error("input contains no root ViewHIR unit");
    ui::HirHostBindings host;
    host.resolve_child = [&](const view_backend::ChildViewImport& child) {
        const auto found = by_id.find(child.child_view_id);
        return found == by_id.end() ? nullptr : found->second;
    };
    ui::SimWindow sim({1280, 800});
    sim.mount_view_hir(*root, std::move(host));
    std::cout.imbue(std::locale::classic());
    ui::write_trace(std::cout, sim);
    return 0;
#else
    std::cerr << "keel-ui sim requires KEEL_ENABLE_UI_SIM=ON\n";
    return 2;
#endif
}

} // namespace keel::ui_tool
