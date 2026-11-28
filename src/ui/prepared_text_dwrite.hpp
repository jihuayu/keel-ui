#pragma once

#include "kovar/ui/prepared_text.hpp"

#include <dwrite.h>

namespace kovar::ui {

struct DirectWriteRun {
    std::shared_ptr<IDWriteFontFace> face;
    std::vector<UINT16> indices;
    std::vector<FLOAT> advances;
    std::vector<DWRITE_GLYPH_OFFSET> offsets;
    float x, y, size;
    BOOL sideways;
    UINT32 bidi_level;
    DWRITE_MEASURING_MODE measuring_mode;
};
using DirectWriteRuns = std::vector<DirectWriteRun>;

} // namespace kovar::ui
