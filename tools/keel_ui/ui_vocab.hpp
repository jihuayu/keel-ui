#pragma once

#include "keelc_client.hpp"

#include <string_view>

namespace keel::ui_tool {

int run_vocab(const Arguments& args);
std::string_view vocab_text();

} // namespace keel::ui_tool
