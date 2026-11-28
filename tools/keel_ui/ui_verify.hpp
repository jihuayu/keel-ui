#pragma once

#include "keelc_client.hpp"

#include <filesystem>

namespace keel::ui_tool {

int run_verify(const Arguments& args, const std::filesystem::path& executable);

} // namespace keel::ui_tool
