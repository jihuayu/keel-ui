#pragma once

#include "kovar/ui/prepared_text.hpp"

namespace kovar::ui {

PreparedTextHandle shape_platform_text(std::string_view text, uint32_t font, float size, float width,
                                       FontVariantNumeric numeric);

} // namespace kovar::ui
