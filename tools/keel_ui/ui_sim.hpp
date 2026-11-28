#pragma once

#include "keelc_client.hpp"

namespace keel::ui_tool {

int run_sim(const Arguments& args);
int run_workbench_trace(std::string_view scenario);

} // namespace keel::ui_tool
