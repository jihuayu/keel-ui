#pragma once

#include "keel/ui_host/gtk4_host.hpp"

namespace keel::ui_host::detail {

ui::AgentDecision confirm_native_approval(Gtk4NativeHost& host, std::string_view prompt,
                                          ui::AgentHost::Time deadline, std::stop_token cancel);

} // namespace keel::ui_host::detail
