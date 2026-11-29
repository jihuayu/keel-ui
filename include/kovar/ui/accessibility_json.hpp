#pragma once

#include "kovar/ui/accessibility_role.hpp"

#include <ostream>

namespace kovar::ui {

inline void write_accessibility_string(std::ostream& out, std::string_view value) {
    out << '"';
    constexpr char hex[] = "0123456789abcdef";
    for (const unsigned char byte : value) {
        if (byte < 32) out << "\\u00" << hex[byte >> 4] << hex[byte & 15];
        else {
            if (byte == '"' || byte == '\\') out << '\\';
            out << static_cast<char>(byte);
        }
    }
    out << '"';
}

inline void write_accessibility_metadata(std::ostream& out, const AccessibilityMetadata& metadata) {
    if (metadata.heading_level) out << ",\"heading_level\":" << unsigned(*metadata.heading_level);
    if (!metadata.role_description.empty()) {
        out << ",\"role_description\":";
        write_accessibility_string(out, metadata.role_description);
    }
}

} // namespace kovar::ui
