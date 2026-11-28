#pragma once

#include "kovar_client.hpp"

#include "view_hir_lowerer.hpp"

namespace kovar::ui_tool {

int run_check(const KovarClient& client, const Arguments& args);
int run_build(const KovarClient& client, const Arguments& args, const std::filesystem::path& tool_directory);
std::filesystem::path resume_loader();
std::filesystem::path shader_loader();

} // namespace kovar::ui_tool
