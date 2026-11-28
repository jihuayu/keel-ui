#pragma once

#include "kovar_client.hpp"

#include <string_view>

namespace kovar::ui_tool {

int run_vocab(const Arguments& args);
std::string_view vocab_text();

} // namespace kovar::ui_tool
