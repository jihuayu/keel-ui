#include "keel/ui_host/android_host.hpp"

namespace keel::ui_host {
namespace {

ui::AgentHost agent_options(AndroidNativeHost* host, ui::AgentHost options) {
    auto allow = std::move(options.allow);
    options.allow = [host, allow = std::move(allow)](const ui::AgentInvocation& call,
                        std::string_view prompt, ui::AgentHost::Time deadline, std::stop_token cancel) {
        if (host && host->is_human_editing()) return ui::AgentDecision::Deny;
        if (allow) return allow(call, prompt, deadline, cancel);
        return host ? host->confirm(prompt, deadline, cancel) : ui::AgentDecision::Deny;
    };
    return options;
}

} // namespace

AndroidAgentBridge::AndroidAgentBridge(std::string_view hir, std::string_view sidecar,
                                       AndroidNativeHost* host, ui::AgentHost options)
    : host_(host), bridge_(hir, sidecar, agent_options(host, std::move(options))) {}

AndroidAgentBridge::AndroidAgentBridge(std::span<const uint8_t> kview,
                                       const view_backend::ViewHostRegistry& registry,
                                       bool sandbox_mode, std::string_view sidecar,
                                       AndroidNativeHost* host, ui::AgentHost options)
    : host_(host), bridge_(kview, registry, sandbox_mode, sidecar,
                          agent_options(host, std::move(options))) {}

ui::AgentHandle AndroidAgentBridge::mount(ui::AgentMount mount) {
    if (host_ && mount.dispatch) {
        mount.dispatch = [host = host_, dispatch = std::move(mount.dispatch)](
                             const ui::AgentInvocation& call, std::stop_token cancel) {
            if (host->is_human_editing()) return ui::AgentDispatch{false, "human_editing"};
            return dispatch(call, cancel);
        };
    }
    if (host_ && mount.disclose) {
        mount.disclose = [host = host_, disclose = std::move(mount.disclose)](
                             const ui::AgentInvocation& call) {
            if (host->is_human_editing()) return std::function<void()>{};
            return disclose(call);
        };
    }
    return bridge_.mount(std::move(mount));
}

bool AndroidAgentBridge::unmount(ui::AgentHandle handle) { return bridge_.unmount(handle); }
std::string AndroidAgentBridge::snapshot() { return bridge_.snapshot(); }
std::string AndroidAgentBridge::query(std::string_view request, std::stop_token cancel) {
    return bridge_.query(request, cancel);
}
std::string AndroidAgentBridge::act(std::string_view request, std::stop_token cancel) {
    return bridge_.act(request, cancel);
}

} // namespace keel::ui_host
