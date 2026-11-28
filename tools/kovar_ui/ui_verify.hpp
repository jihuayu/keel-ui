#pragma once

#include "kovar_client.hpp"

#include <filesystem>

namespace kovar::ui_tool {

int run_verify(const Arguments& args, const std::filesystem::path& executable);

} // namespace kovar::ui_tool
