#pragma once

#include "keel/ui/workbench.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace keel::ui::workbench {

inline void validate_viewport(Viewport viewport) {
    if (!std::isfinite(viewport.w) || !std::isfinite(viewport.h) || viewport.w < 0 || viewport.h < 0)
        throw std::invalid_argument("invalid workbench viewport");
}

inline void validate_extent(float extent) {
    if (!std::isfinite(extent) || extent <= 0)
        throw std::invalid_argument("invalid workbench item extent");
}

inline double scroll_offset(double requested, double content, double viewport) {
    if (std::isnan(requested)) return 0;
    return std::clamp(requested, 0.0, std::max(0.0, content - viewport));
}

inline WorkbenchRange fixed_window(size_t count, float extent, double offset, float viewport) {
    const auto index = [count](double value) {
        return value >= static_cast<double>(count) ? count : static_cast<size_t>(value);
    };
    const auto first = index(std::floor(offset / extent));
    if (viewport == 0) return {first, first};
    return {first, index(std::ceil((offset + viewport) / extent))};
}

inline Style box(float width, float height, Direction direction = Direction::Column) {
    Style s;
    s.width = width;
    s.height = height;
    s.direction = direction;
    return s;
}

inline Style positioned(Rect rect, Direction direction = Direction::Column) {
    auto style = box(rect.w, rect.h, direction);
    style.overlay_x = rect.x;
    style.overlay_y = rect.y;
    return style;
}

inline NodeId mount(SimWindow& window, NodeId parent, PrimitiveKind kind, Role role,
                    Style style, std::string text = {}, std::string name = {}) {
    return window.create_node(parent, {.primitive = kind, .style = style, .role = role,
                                       .name = std::move(name), .text = std::move(text)});
}

inline void unmount(SimWindow& window, NodeId node) {
    if (node != kNoNode && window.layout().contains(node)) window.remove_node(node);
}

inline void patch(SimWindow& window, NodeId node, Style style) {
    if (window.layout().node(node).style != style) window.set_style(node, style);
}

} // namespace keel::ui::workbench
