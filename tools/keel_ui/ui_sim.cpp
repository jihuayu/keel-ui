#include "ui_sim.hpp"

#if KEEL_HAS_UI_SIM
#include "keel/ui/sim_window.hpp"
#include <algorithm>
#include <charconv>
#include <locale>
#include <map>
#include <set>
#endif

#include <iostream>
#include <optional>

namespace keel::ui_tool {

int run_sim(const Arguments& args) {
    constexpr auto usage =
        "usage: keel-ui sim --trace <view.hir.json-or-jsonl>\n"
        "       keel-ui sim --agent <view.hir.json-or-jsonl> --sidecar <manifest.json>\n"
        "                     [--advance <ms>] [--settle <ms>]\n"
        "                     <--snapshot|--query <json>|--act <json>|--observe [id]|\n"
        "                      --history|--undo-agent|--clock|--trace-json>\n";
    if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h")) {
        std::cout << usage;
        return 0;
    }
#if KEEL_HAS_UI_SIM
    struct LoadedViews {
        std::vector<view_backend::ViewHirUnit> units;
        std::map<uint64_t, const view_backend::ViewHirUnit*> by_id;
        const view_backend::ViewHirUnit* root = nullptr;
    };
    const auto load = [](const std::string& path) {
        LoadedViews loaded;
        loaded.units = view_backend::parse_view_hir_records(read_file(path));
        if (loaded.units.empty()) throw std::runtime_error("input contains no ViewHIR records");
        std::set<uint64_t> child_ids;
        for (const auto& unit : loaded.units) {
            if (!loaded.by_id.emplace(unit.view_id, &unit).second)
                throw std::runtime_error("duplicate ViewHIR unit " + std::to_string(unit.view_id));
            for (const auto& child : unit.child_imports) child_ids.insert(child.child_view_id);
        }
        // Run the first top-level view in the file's order.
        const auto root = std::ranges::find_if(loaded.units, [&](const auto& unit) {
            return !child_ids.contains(unit.view_id);
        });
        if (root == loaded.units.end()) throw std::runtime_error("input contains no root ViewHIR unit");
        loaded.root = &*root;
        return loaded;
    };
    const auto mount_trace = [](ui::SimWindow& sim, const LoadedViews& loaded) {
        ui::HirHostBindings host;
        host.resolve_child = [&](const view_backend::ChildViewImport& child) {
            const auto found = loaded.by_id.find(child.child_view_id);
            return found == loaded.by_id.end() ? nullptr : found->second;
        };
        sim.mount_view_hir(*loaded.root, std::move(host));
    };

    if (args.size() == 2 && args[0] == "--trace") {
        const auto loaded = load(args[1]);
        ui::SimWindow sim({1280, 800});
        mount_trace(sim, loaded);
        std::cout.imbue(std::locale::classic());
        ui::write_trace(std::cout, sim);
        return 0;
    }

    if (args.empty() || args[0] != "--agent") {
        std::cerr << usage;
        return 2;
    }

    std::optional<std::string> view_path, sidecar_path;
    enum class Command { None, Snapshot, Query, Act, Observe, History, UndoAgent, Clock, Trace };
    Command command = Command::None;
    std::string request;
    uint64_t observe_after = 0;
    std::optional<uint64_t> advance_ms, settle_ms;
    bool seen_command = false;
    const auto parse_ms = [](std::string_view text) {
        uint64_t value = 0;
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size())
            throw std::invalid_argument("invalid simulator duration");
        return value;
    };
    const auto select = [&](Command next) {
        if (seen_command) throw std::invalid_argument("sim --agent accepts exactly one command");
        seen_command = true;
        command = next;
    };

    for (size_t i = 0; i < args.size(); ++i) {
        const auto& arg = args[i];
        const auto value = [&](std::string_view option) -> const std::string& {
            if (++i == args.size()) throw std::invalid_argument("missing value for " + std::string(option));
            return args[i];
        };
        if (arg == "--agent") {
            if (view_path) throw std::invalid_argument("duplicate --agent");
            view_path = value(arg);
        } else if (arg == "--sidecar") {
            if (sidecar_path) throw std::invalid_argument("duplicate --sidecar");
            sidecar_path = value(arg);
        } else if (arg == "--advance") {
            advance_ms = parse_ms(value(arg));
        } else if (arg == "--settle") {
            settle_ms = parse_ms(value(arg));
        } else if (arg == "--snapshot") {
            select(Command::Snapshot);
        } else if (arg == "--query" || arg == "--act") {
            select(arg == "--query" ? Command::Query : Command::Act);
            request = value(arg);
        } else if (arg == "--observe") {
            select(Command::Observe);
            if (i + 1 < args.size() && !args[i + 1].starts_with("--"))
                observe_after = parse_ms(value(arg));
        } else if (arg == "--history") {
            select(Command::History);
        } else if (arg == "--undo-agent") {
            select(Command::UndoAgent);
        } else if (arg == "--clock") {
            select(Command::Clock);
        } else if (arg == "--trace-json") {
            select(Command::Trace);
        } else {
            throw std::invalid_argument("unknown sim option '" + arg + "'");
        }
    }
    if (!view_path || !sidecar_path || !seen_command)
        throw std::invalid_argument("sim --agent requires a view, sidecar, and one command");

    const auto loaded = load(*view_path);
    ui::SimWindow sim({1280, 800});
    sim.attach_agent(*loaded.root, read_file(*sidecar_path));
    if (advance_ms) sim.clock().advance(*advance_ms);
    if (settle_ms) (void)sim.clock().settle(*settle_ms);

    switch (command) {
    case Command::Snapshot: std::cout << sim.snapshot() << '\n'; break;
    case Command::Query: std::cout << sim.query(request) << '\n'; break;
    case Command::Act: std::cout << sim.act(request) << '\n'; break;
    case Command::Observe: std::cout << sim.observe(observe_after) << '\n'; break;
    case Command::History: std::cout << sim.history() << '\n'; break;
    case Command::UndoAgent: std::cout << sim.undo_source(ui::UndoSource::Agent) << '\n'; break;
    case Command::Clock:
        std::cout << "{\"now_ms\":" << sim.clock().now_ms() << ",\"quiescent\":"
                  << (sim.clock().is_quiescent() ? "true" : "false") << "}\n";
        break;
    case Command::Trace:
        mount_trace(sim, loaded);
        std::cout << sim.trace_json() << '\n';
        break;
    case Command::None: break;
    }
    return 0;
#else
    std::cerr << "keel-ui sim requires KEEL_ENABLE_UI_SIM=ON\n";
    return 2;
#endif
}

} // namespace keel::ui_tool
