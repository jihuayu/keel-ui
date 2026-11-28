#pragma once

#include "keel/ui/prepared_text.hpp"

namespace keel::ui {

PreparedTextHandle shape_platform_text(std::string_view text, uint32_t font, float size, float width,
                                       FontVariantNumeric numeric);

} // namespace keel::ui
