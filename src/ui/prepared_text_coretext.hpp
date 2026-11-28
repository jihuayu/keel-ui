#pragma once

#include "kovar/ui/prepared_text.hpp"

#include <CoreText/CoreText.h>

namespace kovar::ui {

CTFontRef create_coretext_font(uint32_t token, CGFloat size, FontVariantNumeric numeric);

struct CoreTextLine {
    std::shared_ptr<const void> line;
    CGFloat baseline;
};
using CoreTextLines = std::vector<CoreTextLine>;

} // namespace kovar::ui
