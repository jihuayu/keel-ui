#pragma once

#include "keel/view_backend/view_hir.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace keel::ui {

struct ChangeMeta;
using CommandScope = uint64_t;
using CommandRegistration = uint64_t;

struct CommandState {
    bool enabled = true;
    view_backend::AgentPolicy policy = view_backend::AgentPolicy::Allow;
    std::string confirmation_prompt;
    bool operator==(const CommandState&) const = default;
};

struct CommandSpec {
    std::string id;
    std::string label;
    std::string shortcut;
    CommandScope scope = 0; // Global.
    // Pure live-state read shared by the human surfaces and the agent bridge.
    std::function<CommandState()> read;
    std::function<bool(const ChangeMeta&)> invoke;
};

struct CommandInfo {
    CommandRegistration registration;
    std::string id;
    std::string label;
    std::string shortcut;
    CommandState state;
};

class CommandRegistry {
public:
    CommandRegistration add(CommandSpec command);
    bool remove(CommandRegistration registration);
    // From the root scope to the scope currently holding human focus.
    void set_focus_path(std::span<const CommandScope> path);

    [[nodiscard]] std::optional<CommandInfo> active(CommandRegistration registration) const;
    [[nodiscard]] std::vector<CommandInfo> search(std::string_view text = {}) const;
    // Keeps the dispatch gate held while `fn` checks and dispatches, so live
    // focus changes cannot land between the final policy check and execution.
    template <class Fn>
    decltype(auto) with_active_command(CommandRegistration registration, Fn&& fn) const {
        std::optional<CommandInfo> current;
        const std::lock_guard dispatch_lock(dispatch_mutex_);
        {
            const std::lock_guard lock(mutex_);
            if (const auto found = commands_.find(registration); found != commands_.end()) {
                if (const auto level = depth(found->second->scope))
                    current = read({registration, found->second, *level});
            }
        }
        return std::invoke(std::forward<Fn>(fn), std::move(current));
    }
    bool dispatch_shortcut(std::string_view shortcut);
    [[nodiscard]] bool palette_open() const;
    void close_palette();
    bool invoke_palette(CommandRegistration registration);

private:
    struct Candidate {
        CommandRegistration registration;
        std::shared_ptr<const CommandSpec> command;
        size_t depth;
    };

    [[nodiscard]] std::vector<Candidate> candidates() const;
    [[nodiscard]] std::optional<Candidate> candidate(CommandRegistration registration) const;
    [[nodiscard]] std::optional<size_t> depth(CommandScope scope) const;
    static std::optional<CommandInfo> read(const Candidate& candidate);
    bool invoke(CommandRegistration registration, const ChangeMeta& change);

    mutable std::mutex mutex_;
    mutable std::recursive_mutex dispatch_mutex_;
    std::map<CommandRegistration, std::shared_ptr<const CommandSpec>> commands_;
    std::vector<CommandScope> focus_path_;
    CommandRegistration next_registration_ = 1;
    bool palette_open_ = false;
};

} // namespace keel::ui
