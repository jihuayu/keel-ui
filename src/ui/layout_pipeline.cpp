#include "kovar/ui/layout_pipeline.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace kovar::ui {
namespace {

using enum DirtyTier;
using enum MountOpcode;

constexpr float infinity = std::numeric_limits<float>::infinity();
constexpr uint8_t bit(DirtyTier tier) { return uint8_t{1} << static_cast<unsigned>(tier); }
constexpr uint8_t layout_bits = bit(DIRTY_LAYOUT) | bit(DIRTY_TREE);

bool scrolls(PrimitiveKind kind) {
    return kind == PrimitiveKind::Scroll || kind == PrimitiveKind::VirtualList;
}

bool has_text(PrimitiveKind kind) {
    return kind == PrimitiveKind::Text || kind == PrimitiveKind::Input;
}

FontVariantNumeric text_numeric(const Style& style) noexcept {
    return style.font_variant_numeric == FontVariantNumeric::TabularNums ||
           style.font_token == static_cast<uint32_t>(FontToken::TabularNums)
        ? FontVariantNumeric::TabularNums : FontVariantNumeric::Normal;
}

bool sized_by_parent(const NodeSpec& spec) {
    return spec.style.sized_by_parent || scrolls(spec.primitive) || spec.primitive == PrimitiveKind::Overlay;
}

bool same_external_size(const Style& a, const Style& b) {
    return std::tie(a.width, a.height, a.min_width, a.min_height, a.max_width, a.max_height,
                    a.flex, a.sized_by_parent, a.margin, a.overlay_x, a.overlay_y,
                    a.flex_grow, a.flex_shrink, a.flex_basis, a.align_self, a.order, a.grid_column, a.grid_row) ==
           std::tie(b.width, b.height, b.min_width, b.min_height, b.max_width, b.max_height,
                    b.flex, b.sized_by_parent, b.margin, b.overlay_x, b.overlay_y,
                    b.flex_grow, b.flex_shrink, b.flex_basis, b.align_self, b.order, b.grid_column, b.grid_row);
}

void validate_viewport(Viewport v) {
    if (!std::isfinite(v.w) || !std::isfinite(v.h) || v.w < 0 || v.h < 0) {
        throw std::invalid_argument("invalid UI viewport");
    }
}


float limit(float size, float min, float max) {
    min = std::max(0.0f, min);
    return std::clamp(size, min, max < 0 ? infinity : std::max(min, max));
}

Viewport clamp_size(const Style& s, Viewport size) {
    return {limit(size.w, s.min_width, s.max_width), limit(size.h, s.min_height, s.max_height)};
}

float quantize_inset(float value, float unit) {
    if (!(unit > 0) || value == 0) return value;
    return std::ceil(std::min(1e8f, value / unit)) * unit;
}

float border_inset(float border, float unit) {
    if (border <= 0) return 0;
    return unit > 0 ? unit : border;
}

Edges quantized_padding(Edges padding, Viewport quantum) {
    return {quantize_inset(padding.top, quantum.h), quantize_inset(padding.right, quantum.w),
            quantize_inset(padding.bottom, quantum.h), quantize_inset(padding.left, quantum.w)};
}

Rect inset(Rect box, Edges padding, float border_x, float border_y) {
    return {box.x + padding.left + border_x, box.y + padding.top + border_y,
            std::max(0.0f, box.w - padding.left - padding.right - 2 * border_x),
            std::max(0.0f, box.h - padding.top - padding.bottom - 2 * border_y)};
}

bool is_row(Direction direction) {
    return direction == Direction::Row || direction == Direction::RowReverse;
}

Align alignment(const Style& parent, const Style& child) {
    return child.align_self == Align::Auto ? parent.align : child.align_self;
}

float row_gap(const Style& style) { return style.row_gap < 0 ? style.gap : style.row_gap; }
float column_gap(const Style& style) { return style.column_gap < 0 ? style.gap : style.column_gap; }

template<class Vector>
struct ScratchScope {
    Vector& vector;
    size_t saved = vector.size();
    ~ScratchScope() { vector.resize(saved); }
};

struct Spacing {
    float start, between;
};

Spacing spacing(Justify distribution, float remaining, size_t count) {
    switch (distribution) {
    case Justify::Start: return {};
    case Justify::Center: return {remaining / 2, 0};
    case Justify::End: return {remaining, 0};
    case Justify::SpaceBetween:
        return {0, count > 1 ? std::max(0.0f, remaining) / static_cast<float>(count - 1) : 0};
    case Justify::SpaceAround:
        if (count > 0 && remaining > 0) {
            const float space = remaining / static_cast<float>(count);
            return {space / 2, space};
        }
        return {};
    case Justify::SpaceEvenly: {
        const float space = std::max(0.0f, remaining) / static_cast<float>(count + 1);
        return {space, space};
    }
    }
    return {};
}

struct GridTrackSize {
    GridTrack track;
    float minimum = 0, preferred = 0, size = 0, offset = 0;
};

std::pmr::vector<GridTrackSize> grid_tracks(std::span<const GridTrack> declared, size_t count,
                                           std::pmr::memory_resource* memory) {
    std::pmr::vector<GridTrackSize> tracks(count, memory);
    for (size_t i = 0; i < declared.size(); ++i) {
        const auto track = declared[i];
        const float size = track.unit == GridUnit::Px ? track.value : 0;
        tracks[i] = {track, size, size, size};
    }
    return tracks;
}

void grid_contribute(std::span<GridTrackSize> span, float gap, float minimum, float preferred) {
    const bool flexible = std::ranges::any_of(span, [](const auto& t) { return t.track.unit == GridUnit::Fr; });
    const auto eligible = flexible ? GridUnit::Fr : GridUnit::Auto;
    const auto contribute = [&](float desired, float GridTrackSize::*member) {
        float spare = desired - static_cast<float>(span.size() - 1) * gap;
        float weight = 0;
        for (const auto& track : span) {
            spare -= track.*member;
            if (track.track.unit == eligible) weight += flexible ? track.track.value : 1;
        }
        if (spare <= 0 || weight == 0) return;
        for (auto& track : span) {
            if (track.track.unit == eligible)
                track.*member += spare * ((flexible ? track.track.value : 1) / weight);
        }
    };
    contribute(minimum, &GridTrackSize::minimum);
    contribute(preferred, &GridTrackSize::preferred);
}

float size_grid_tracks(std::span<GridTrackSize> tracks, float gap, float available, bool definite,
                       bool stretch, Justify justify) {
    float remaining = available - static_cast<float>(tracks.size() - 1) * gap;
    for (auto& track : tracks) {
        track.preferred = std::max(track.minimum, track.preferred);
        track.size = definite ? track.minimum : track.preferred;
        remaining -= track.size;
    }
    if (definite) {
        // Maximize intrinsic tracks before giving the remaining space to fr.
        while (remaining > 0) {
            size_t growing = 0;
            for (const auto& track : tracks)
                growing += track.track.unit == GridUnit::Auto && track.size < track.preferred;
            if (!growing) break;
            const float share = remaining / static_cast<float>(growing);
            float used = 0;
            for (auto& track : tracks) {
                if (track.track.unit != GridUnit::Auto) continue;
                const float next = std::min(track.preferred, track.size + share);
                used += next - track.size;
                track.size = next;
            }
            if (used <= 0) break;
            remaining -= used;
        }
    }

    float flex_fraction = 0;
    if (definite) {
        // Freeze tracks whose minimum exceeds their share and recompute the fr.
        float space = std::max(0.0f, remaining);
        float factors = 0;
        for (const auto& track : tracks) {
            if (track.track.unit != GridUnit::Fr) continue;
            space += track.size;
            factors += track.track.value;
        }
        flex_fraction = space / std::max(1.0f, factors);
        while (factors > 0) {
            float usable = space, active = factors;
            for (const auto& track : tracks) {
                if (track.track.unit != GridUnit::Fr || track.size <= flex_fraction * track.track.value) continue;
                usable -= track.size;
                active -= track.track.value;
            }
            const float fraction = std::max(0.0f, usable) / std::max(1.0f, active);
            if (fraction >= flex_fraction) break;
            flex_fraction = fraction;
        }
    } else {
        for (const auto& track : tracks) {
            if (track.track.unit == GridUnit::Fr)
                flex_fraction = std::max(flex_fraction, track.size / track.track.value);
        }
    }
    for (auto& track : tracks) {
        if (track.track.unit != GridUnit::Fr) continue;
        const float size = std::max(track.size, flex_fraction * track.track.value);
        remaining -= size - track.size;
        track.size = size;
    }

    const auto auto_count = std::ranges::count_if(tracks, [](const auto& t) {
        return t.track.unit == GridUnit::Auto;
    });
    const float extra = stretch && definite && auto_count
        ? std::max(0.0f, remaining) / static_cast<float>(auto_count) : 0;
    const auto distribution = definite && extra == 0 ? spacing(justify, remaining, tracks.size()) : Spacing{};
    float offset = distribution.start;
    for (auto& track : tracks) {
        if (track.track.unit == GridUnit::Auto) track.size += extra;
        track.offset = offset;
        offset += track.size + gap + distribution.between;
    }
    return offset - gap - distribution.between;
}

float grid_span(std::span<const GridTrackSize> tracks, size_t start, size_t count) {
    const auto& end = tracks[start + count - 1];
    return end.offset + end.size - tracks[start].offset;
}

struct Axis {
    bool row;
    float main(Viewport v) const { return row ? v.w : v.h; }
    float cross(Viewport v) const { return row ? v.h : v.w; }
    Viewport size(float main, float cross) const {
        return row ? Viewport{main, cross} : Viewport{cross, main};
    }
    Rect rect(float main, float cross, float extent, float cross_extent) const {
        return row ? Rect{main, cross, extent, cross_extent} : Rect{cross, main, cross_extent, extent};
    }
    float leading(Edges e) const { return row ? e.left : e.top; }
    float trailing(Edges e) const { return row ? e.right : e.bottom; }
    float cross_leading(Edges e) const { return row ? e.top : e.left; }
    float cross_trailing(Edges e) const { return row ? e.bottom : e.right; }
    float min_main(const Style& s) const { return row ? s.min_width : s.min_height; }
    float max_main(const Style& s) const { return row ? s.max_width : s.max_height; }
    float margin(Edges e) const { return leading(e) + trailing(e); }
    float cross_margin(Edges e) const { return cross_leading(e) + cross_trailing(e); }
};

Rect intersection(Rect a, Rect b) {
    const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0.0f, std::min(a.x + a.w, b.x + b.w) - x),
                  std::max(0.0f, std::min(a.y + a.h, b.y + b.h) - y)};
}

float edge_tolerance(float a, float b) {
    // World transforms and clipping round the same shared edge independently.
    constexpr float rounding = 2 * std::numeric_limits<float>::epsilon();
    return std::max(0.0001f, rounding * std::max(std::abs(a), std::abs(b)));
}

bool separated(float low, float high) {
    return high - low > edge_tolerance(low, high);
}

bool outside(Rect child, Rect parent) {
    return separated(child.x, parent.x) || separated(child.y, parent.y) ||
           separated(parent.x + parent.w, child.x + child.w) ||
           separated(parent.y + parent.h, child.y + child.h);
}

Composite multiply(const Composite& a, const Composite& b) {
    return {a.a * b.a + a.c * b.b, a.b * b.a + a.d * b.b,
            a.a * b.c + a.c * b.d, a.b * b.c + a.d * b.d,
            a.a * b.tx + a.c * b.ty + a.tx, a.b * b.tx + a.d * b.ty + a.ty, 1, 0, 0};
}

Rect transformed(Viewport v, const Composite& m) {
    const float x1 = m.a * v.w, x2 = m.c * v.h, y1 = m.b * v.w, y2 = m.d * v.h;
    const auto [min_x, max_x] = std::minmax({0.0f, x1, x2, x1 + x2});
    const auto [min_y, max_y] = std::minmax({0.0f, y1, y2, y1 + y2});
    return {m.tx + min_x, m.ty + min_y, max_x - min_x, max_y - min_y};
}

constexpr Composite identity{1, 0, 0, 1, 0, 0, 1, 0, 0};

} // namespace

void LayoutPipeline::validate_style(const Style& s) {
    const float numbers[] = {
        s.width, s.height, s.min_width, s.min_height, s.max_width, s.max_height, s.flex,
        s.gap, s.row_gap, s.column_gap, s.flex_grow, s.flex_shrink, s.flex_basis,
        s.border_width, s.padding.top, s.padding.right, s.padding.bottom,
        s.padding.left, s.margin.top, s.margin.right, s.margin.bottom, s.margin.left,
        s.overlay_x, s.overlay_y, s.font_size, s.composite.a, s.composite.b, s.composite.c,
        s.composite.d, s.composite.tx, s.composite.ty, s.composite.opacity,
        s.composite.scroll_x, s.composite.scroll_y, s.paint.radius,
    };
    if (!std::all_of(std::begin(numbers), std::end(numbers), [](float n) { return std::isfinite(n); }) ||
        s.font_size <= 0 || s.font_variant_numeric > FontVariantNumeric::TabularNums || s.flex < 0 || s.border_width < 0 ||
        s.flex_grow < 0 || s.flex_shrink < -1 || s.flex_basis < -1 ||
        s.row_gap < -1 || s.column_gap < -1 || s.flex_wrap > FlexWrap::WrapReverse ||
        s.direction > Direction::ColumnReverse || s.align > Align::Baseline ||
        s.align_self > Align::Auto || s.align_content > AlignContent::SpaceEvenly ||
        s.display > Display::Grid ||
        s.padding.top < 0 || s.padding.right < 0 || s.padding.bottom < 0 || s.padding.left < 0) {
        throw std::invalid_argument("invalid UI style");
    }
    const auto valid_tracks = [](const auto& tracks) {
        return tracks.size() <= UINT16_MAX && std::ranges::all_of(tracks, [](GridTrack t) {
            return t.unit <= GridUnit::Fr && std::isfinite(t.value) && t.value >= 0 &&
                   (t.unit != GridUnit::Fr || t.value > 0);
        });
    };
    if (!valid_tracks(s.grid_template_columns) || !valid_tracks(s.grid_template_rows) ||
        s.grid_column.span == 0 || s.grid_row.span == 0)
        throw std::invalid_argument("invalid UI grid tracks or span");
}

void* LayoutPipeline::FrameMemory::do_allocate(size_t bytes, size_t alignment) {
    auto* result = std::pmr::new_delete_resource()->allocate(bytes, alignment);
    ++allocations;
    return result;
}

void LayoutPipeline::FrameMemory::do_deallocate(void* p, size_t bytes, size_t alignment) {
    std::pmr::new_delete_resource()->deallocate(p, bytes, alignment);
}

LayoutPipeline::LayoutPipeline(Viewport viewport, size_t cache_capacity, TextMeasure measure,
                               TextBackend backend, Viewport quantum)
    : viewport_(viewport),
      quantum_(quantum),
      dirty_{std::pmr::vector<NodeId>{&frame_memory_}, std::pmr::vector<NodeId>{&frame_memory_},
             std::pmr::vector<NodeId>{&frame_memory_}, std::pmr::vector<NodeId>{&frame_memory_}},
      text_cache_(cache_capacity, measure, backend), text_backend_(backend) {
    validate_viewport(viewport);
    if (!std::isfinite(quantum.w) || !std::isfinite(quantum.h) || quantum.w < 0 || quantum.h < 0)
        throw std::invalid_argument("invalid UI layout quantum");
}

LayoutPipeline::LayoutPipeline(Viewport viewport, size_t cache_capacity, TextMeasure measure,
                               Viewport quantum)
    : LayoutPipeline(viewport, cache_capacity, measure, TextBackend::Deterministic, quantum) {}

LayoutPipeline::Node& LayoutPipeline::require_node(NodeId id) {
    auto& n = get(id);
    if (n.removed) throw std::out_of_range("removed UI node");
    return n;
}

const RetainedNode& LayoutPipeline::node(NodeId id) const {
    const auto& n = get(id);
    if (n.removed) throw std::out_of_range("removed UI node");
    return n;
}

bool LayoutPipeline::contains(NodeId id) const {
    const auto found = nodes_.find(id);
    return found != nodes_.end() && !found->second.removed;
}

void LayoutPipeline::reserve_frame(size_t nodes, size_t strings, size_t tree_changes) {
    // Tree ops are budgeted separately.
    constexpr size_t property_ops = 6;
    constexpr size_t max_bytes = UINT32_MAX;
    constexpr size_t header = sizeof(KovarMountBatchHeader), op = sizeof(KovarMountOp);
    if (strings > max_bytes - header || nodes > (max_bytes - header - strings) / (property_ops * op) ||
        tree_changes > (max_bytes - header - strings - nodes * property_ops * op) / op) {
        throw std::length_error("UI frame exceeds MountBatch ABI");
    }
    const auto bytes = header + (nodes * property_ops + tree_changes) * op + strings;
    if (bytes > arena_.capacity()) arena_.reserve(std::max(bytes, std::min(max_bytes, arena_.capacity() * 2)));
    const auto reserve = [](auto& v, size_t count) {
        if (count > v.capacity()) v.reserve(std::max(count, v.capacity() * 2));
    };
    for (auto& queue : dirty_) reserve(queue, nodes);
    for (auto* v : {&retired_, &prepaint_, &overlap_, &overlap_scratch_}) reserve(*v, nodes);
    reserve(tree_changes_, tree_changes);
    reserve(flex_items_, nodes);
    reserve(grid_items_, nodes);
    reserve(flex_lines_, nodes);
}

NodeId LayoutPipeline::create_node(NodeId parent, NodeSpec spec, NodeId before) {
    if ((parent == kNoNode && (root_ != kNoNode || before != kNoNode)) ||
        (parent != kNoNode && !contains(parent)) ||
        (before != kNoNode && require_node(before).parent != parent)) {
        throw std::invalid_argument("invalid UI node placement");
    }
    if (next_id_ == kNoNode) throw std::length_error("UI node IDs exhausted");
    const uint32_t depth = parent == kNoNode ? 1 : get(parent).depth + 1;
    if (depth > view_backend::kMaxViewDepth) throw std::length_error("UI tree exceeds maximum depth");
    validate_style(spec.style);
    validate_accessibility(spec.role, spec.accessibility.heading_level);
    const size_t strings = string_bytes_ + spec.name.size() + spec.text.size() +
        spec.accessibility.role_description.size();
    reserve_frame(nodes_.size() + 1, strings, tree_changes_.size() + 1);
    const NodeId id = next_id_;
    auto& n = nodes_.try_emplace(id).first->second;
    auto provider = std::move(spec.virtual_accessibility);
    static_cast<NodeSpec&>(n) = std::move(spec);
    if (provider) {
        try {
            set_virtual_accessibility(id, std::move(provider));
        } catch (...) {
            nodes_.erase(id);
            throw;
        }
    }
    ++next_id_;
    n.depth = depth;
    n.declared_boundaries = n.boundary_flags;
    // Older HIR used the rigid flag for every flex child. Derive it from layout instead.
    if (n.style.flex > 0) n.declared_boundaries &= ~BOUNDARY_RELAYOUT_RIGID;
    n.fingerprint = TextFingerprint::of(n.text);
    n.hitbox.node_id = id;
    link(id, parent, before);
    n.boundary_flags = boundaries(n);
    string_bytes_ = strings;
    update_layers(id, parent == kNoNode ? id : get(parent).repaint_layer);
    tree_changes_.push_back({CreateNode, id, {parent, before}});
    queue(id, DIRTY_PAINT);
    queue(id, DIRTY_COMPOSITE);
    mark_dirty(parent == kNoNode ? id : parent, DIRTY_TREE);
    return id;
}

LayoutPipeline::~LayoutPipeline() {
    // Native hosts can retain the sidecar after the originating scene closes.
    accessibility_->close();
}

void LayoutPipeline::set_virtual_accessibility(NodeId id, VirtualAccessibilityProvider provider) {
    auto& node = require_node(id);
    if (provider && node.primitive != PrimitiveKind::Canvas && node.primitive != PrimitiveKind::View) {
        throw std::invalid_argument("virtual accessibility requires a Canvas or View");
    }
    const bool attached = bool(provider);
    accessibility_->set_provider(id, std::move(provider));
    node.has_virtual_accessibility = attached;
    if (attached) {
        const bool visible = node.composite_visible && !node.inactive_in_tree;
        accessibility_->update_geometry(id, node.world, visible ? node.hitbox.rect : Rect{});
    }
}

void LayoutPipeline::link(NodeId id, NodeId parent, NodeId before) {
    auto& n = get(id);
    n.parent = parent;
    if (parent == kNoNode) {
        root_ = id;
        return;
    }
    auto& p = get(parent);
    n.prev_sibling = before == kNoNode ? p.last_child : get(before).prev_sibling;
    n.next_sibling = before;
    if (n.prev_sibling != kNoNode) get(n.prev_sibling).next_sibling = id;
    else p.first_child = id;
    if (before != kNoNode) get(before).prev_sibling = id;
    else p.last_child = id;
}

void LayoutPipeline::unlink(NodeId id) {
    auto& n = get(id);
    if (n.parent == kNoNode) {
        root_ = kNoNode;
        return;
    }
    auto& p = get(n.parent);
    if (n.prev_sibling != kNoNode) get(n.prev_sibling).next_sibling = n.next_sibling;
    else p.first_child = n.next_sibling;
    if (n.next_sibling != kNoNode) get(n.next_sibling).prev_sibling = n.prev_sibling;
    else p.last_child = n.prev_sibling;
}

void LayoutPipeline::retire_subtree(NodeId id) {
    auto& n = get(id);
    for (NodeId child = n.first_child; child != kNoNode; child = get(child).next_sibling) {
        retire_subtree(child);
    }
    n.removed = true;
    if (n.has_virtual_accessibility) accessibility_->remove_provider(id);
    overflow_count_ -= n.overflow;
    overlap_count_ -= n.overlap;
    retired_.push_back(id);
}

void LayoutPipeline::reserve_node_removals(size_t count) {
    reserve_frame(nodes_.size(), string_bytes_, tree_changes_.size() + count);
}

void LayoutPipeline::remove_node(NodeId id) {
    const NodeId parent = require_node(id).parent;
    reserve_node_removals(1);
    unlink(id);
    retire_subtree(id);
    tree_changes_.push_back({RemoveNode, id, {parent, kNoNode}});
    if (parent != kNoNode) mark_dirty(parent, DIRTY_TREE);
}

void LayoutPipeline::reorder_children(NodeId parent, std::span<const NodeId> order) {
    const auto& p = require_node(parent);
    if (order.empty() && p.first_child == kNoNode) return;
    std::unordered_map<NodeId, size_t> old_positions;
    old_positions.reserve(order.size());
    for (NodeId id = p.first_child; id != kNoNode; id = get(id).next_sibling) {
        const size_t pos = old_positions.size();
        old_positions.emplace(id, pos);
    }
    if (old_positions.size() != order.size()) throw std::invalid_argument("incomplete UI child order");

    std::vector<size_t> positions, tails;
    positions.reserve(order.size());
    tails.reserve(order.size());
    std::vector<size_t> previous(order.size(), order.size());
    for (size_t i = 0; i < order.size(); ++i) {
        auto old = old_positions.find(order[i]);
        if (old == old_positions.end()) throw std::invalid_argument("unknown or duplicate UI child");
        const size_t pos = old->second;
        old_positions.erase(old);
        positions.push_back(pos);
        const auto tail = std::lower_bound(tails.begin(), tails.end(), pos, [&](size_t j, size_t v) {
            return positions[j] < v;
        });
        if (tail != tails.begin()) previous[i] = *(tail - 1);
        if (tail == tails.end()) tails.push_back(i);
        else *tail = i;
    }
    if (tails.size() == order.size()) return;
    reserve_frame(nodes_.size(), string_bytes_, tree_changes_.size() + order.size() - tails.size());
    size_t keep = tails.back();
    NodeId before = kNoNode;
    for (size_t i = order.size(); i-- > 0;) {
        const NodeId id = order[i];
        if (i == keep) {
            keep = previous[i];
        } else {
            unlink(id);
            link(id, parent, before);
            tree_changes_.push_back({MoveNode, id, {parent, before}});
        }
        before = id;
    }
    mark_dirty(parent, DIRTY_TREE);
}

void LayoutPipeline::set_style(NodeId id, Style style) {
    auto& n = require_node(id);
    validate_style(style);
    Style old = n.style;
    if (style == old) return;
    const uint8_t old_flags = n.boundary_flags;
    n.style = style;
    n.boundary_flags = boundaries(n);
    if ((old_flags ^ n.boundary_flags) & BOUNDARY_REPAINT_LAYER) {
        n.layer_dirty = true;
        update_layers(id, n.parent == kNoNode ? id : get(n.parent).repaint_layer);
        queue(id, DIRTY_PAINT);
    }
    if (old.paint != style.paint) {
        if (old.paint.radius != style.paint.radius) n.update_shader_geometry();
        mark_dirty(id, DIRTY_PAINT);
    }
    if (old.composite != style.composite) {
        const auto& a = old.composite;
        const auto& b = style.composite;
        if (a.scroll_x != b.scroll_x) n.scroll_changes |= KOVAR_MOUNT_SCROLL_X_CHANGED;
        if (a.scroll_y != b.scroll_y) n.scroll_changes |= KOVAR_MOUNT_SCROLL_Y_CHANGED;
        if ((a.opacity > 0) != (b.opacity > 0)
            || std::tie(a.a, a.b, a.c, a.d, a.tx, a.ty, a.scroll_x, a.scroll_y) !=
            std::tie(b.a, b.b, b.c, b.d, b.tx, b.ty, b.scroll_x, b.scroll_y)) schedule_prepaint(id);
        queue(id, DIRTY_COMPOSITE);
    }
    if (old.font_token != style.font_token || old.font_size != style.font_size ||
        old.font_variant_numeric != style.font_variant_numeric) n.text_dirty = true;
    const bool external = !same_external_size(old, style);
    old.paint = style.paint;
    old.composite = style.composite;
    old.repaint_boundary = style.repaint_boundary;
    if (old != style) {
        // A boundary's external sizing is negotiated by its parent. Its
        // internal dirtiness still stops at the first rigid ancestor.
        mark_dirty(external && n.parent != kNoNode ? n.parent : id, DIRTY_LAYOUT);
    }
}

void LayoutPipeline::Node::update_shader_geometry() noexcept {
    if (shader) shader->set_geometry({0, 0, bounds.w, bounds.h},
                                    composite_visible ? hitbox.rect : Rect{}, style.paint.radius);
}

void LayoutPipeline::set_shader(NodeId id, std::unique_ptr<ShaderView> shader) {
    auto& node = require_node(id);
    node.shader = std::move(shader);
    node.update_shader_geometry();
    mark_dirty(id, DIRTY_PAINT);
}

ShaderView* LayoutPipeline::shader(NodeId id) { return require_node(id).shader.get(); }

const ShaderView* LayoutPipeline::shader(NodeId id) const {
    (void)node(id);
    return get(id).shader.get();
}

void LayoutPipeline::sync_scroll_offset(NodeId id, ScrollAxis axis, float offset) {
    const auto found = nodes_.find(id);
    if (found == nodes_.end() || found->second.removed || !scrolls(found->second.primitive) ||
        !std::isfinite(offset)) return;
    auto& n = found->second;
    auto& composite = n.style.composite;
    const bool horizontal = axis == ScrollAxis::X;
    auto& current = horizontal ? composite.scroll_x : composite.scroll_y;
    const auto changed = horizontal ? KOVAR_MOUNT_SCROLL_X_CHANGED : KOVAR_MOUNT_SCROLL_Y_CHANGED;
    n.scroll_changes &= ~changed;
    if (current == offset) return;
    current = offset;
    schedule_prepaint(id);
}

void LayoutPipeline::set_text(NodeId id, std::string_view text) {
    auto& n = require_node(id);
    if (n.text == text) return;
    const size_t strings = string_bytes_ - n.text.size() + text.size();
    reserve_frame(nodes_.size(), strings, tree_changes_.size());
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    bool same_metrics = n.mounted && has_text(n.primitive) &&
        text_numeric(n.style) == FontVariantNumeric::TabularNums &&
        std::ranges::equal(n.text, text, [&](char a, char b) { return a == b || (digit(a) && digit(b)); });
    const auto content = TextFingerprint::of(text);
    if (same_metrics && n.prepared && text_backend_ == TextBackend::Native) {
        const auto& s = n.style;
        const auto prepare = [&](std::string_view value, TextFingerprint fingerprint, float width) {
            return text_cache_.prepare(value, fingerprint, s.font_token, s.font_size, width,
                                       text_numeric(s));
        };
        const auto matches = [](const auto& a, const auto& b) {
            return a->bounds == b->bounds && a->first_baseline == b->first_baseline;
        };
        // Check the fitted text and its intrinsic contribution to parent sizing.
        same_metrics = matches(n.prepared, prepare(text, content, n.text_box.w)) &&
                       matches(prepare(n.text, n.fingerprint, infinity), prepare(text, content, infinity));
    }
    n.text.assign(text);
    string_bytes_ = strings;
    n.fingerprint = content;
    n.text_dirty = true;
    if (same_metrics) queue(id, DIRTY_PAINT);
    else mark_dirty(id, DIRTY_LAYOUT);
}

void LayoutPipeline::set_name(NodeId id, std::string_view name) {
    auto& n = require_node(id);
    if (n.name == name) return;
    const size_t strings = string_bytes_ - n.name.size() + name.size();
    reserve_frame(nodes_.size(), strings, tree_changes_.size());
    n.name.assign(name);
    string_bytes_ = strings;
    if (n.mounted) {
        n.name_dirty = true;
        queue(id, DIRTY_PAINT);
    }
}

void LayoutPipeline::resize(Viewport viewport) {
    validate_viewport(viewport);
    if (viewport == viewport_) return;
    viewport_ = viewport;
    if (root_ != kNoNode) queue(root_, DIRTY_LAYOUT);
}

void LayoutPipeline::set_environment(LayoutEnvironment environment) {
    const auto& s = environment.safe_area;
    const float insets[] = {s.top, s.right, s.bottom, s.left, environment.keyboard.bottom};
    if (!std::ranges::all_of(insets, [](float v) { return std::isfinite(v) && v >= 0; }))
        throw std::invalid_argument("invalid UI environment inset");
    if (environment == environment_) return;
    environment_ = environment;
    if (root_ != kNoNode) queue(root_, DIRTY_LAYOUT);
}

Edges LayoutPipeline::effective_padding(const Style& style) const {
    const auto safe = style.use_safe_area ? environment_.safe_area : SafeAreaInsets{};
    const float keyboard = style.use_keyboard_inset ? environment_.keyboard.bottom : 0;
    // Both bottom insets are measured from the viewport's bottom edge.
    return {style.padding.top + safe.top, style.padding.right + safe.right,
            style.padding.bottom + std::max(safe.bottom, keyboard), style.padding.left + safe.left};
}

void LayoutPipeline::set_subtree_inactive(NodeId id, bool inactive) {
    auto& n = require_node(id);
    if (n.inactive == inactive) return;
    n.inactive = inactive;
    schedule_prepaint(id);
}

void LayoutPipeline::queue(NodeId id, DirtyTier tier) {
    auto& n = get(id);
    if (!(n.pending & bit(tier))) {
        n.pending |= bit(tier);
        dirty_[static_cast<size_t>(tier)].push_back(id);
    }
}

bool LayoutPipeline::definite_extent(const Node& node, bool width) const {
    // Follow inherited constraints back to an explicit extent or the viewport.
    for (const Node* n = &node; n->parent != kNoNode;) {
        const auto& parent = get(n->parent);
        if (parent.style.display == Display::Grid)
            return (width ? n->style.width : n->style.height) >= 0;
        const bool main = width == is_row(parent.style.direction);
        const bool overlay = n->primitive == PrimitiveKind::Overlay;
        const bool unbounded = main && scrolls(parent.primitive) && !overlay;
        const bool flexed = main && n->style.flex > 0 && !unbounded && !overlay;
        if (!flexed) {
            if ((width ? n->style.width : n->style.height) >= 0) return true;
            const bool stretched = !main && parent.style.flex_wrap == FlexWrap::NoWrap &&
                alignment(parent.style, n->style) == Align::Stretch;
            if (!stretched && !(sized_by_parent(*n) && !unbounded)) return false;
        }
        n = &parent;
    }
    return true; // The root is sized by its style or the viewport.
}

bool LayoutPipeline::relayout_stops_here(const Node& node) const {
    const auto& style = node.style;
    if ((style.width >= 0 && style.height >= 0) || sized_by_parent(node)) return true;
    const bool declared_rigid = (node.declared_boundaries & BOUNDARY_RELAYOUT_RIGID) != 0;
    if (node.parent == kNoNode) return declared_rigid;
    const bool flex = style.flex > 0;
    if (!flex && !declared_rigid) return false;
    const auto& parent = get(node.parent);
    if (parent.style.display == Display::Grid || parent.style.flex_wrap != FlexWrap::NoWrap) return false;
    const bool row = is_row(parent.style.direction);
    // A flag inferred at lowering may no longer hold after an alignment or size change.
    const bool cross_solved = (row ? style.height : style.width) >= 0 ||
                              (alignment(parent.style, style) == Align::Stretch && definite_extent(parent, !row));
    return cross_solved && (flex ? !scrolls(parent.primitive) && definite_extent(parent, row)
                                 : (row ? style.width : style.height) >= 0);
}

uint8_t LayoutPipeline::boundaries(const Node& node) const {
    uint8_t flags = node.declared_boundaries & ~BOUNDARY_RELAYOUT_RIGID;
    if (relayout_stops_here(node)) flags |= BOUNDARY_RELAYOUT_RIGID;
    if (node.style.repaint_boundary || scrolls(node.primitive)) flags |= BOUNDARY_REPAINT_LAYER;
    return flags;
}

void LayoutPipeline::mark_dirty(NodeId id, DirtyTier tier) {
    require_node(id);
    switch (tier) {
    case DIRTY_PAINT:
        get(id).paint_dirty = true;
        [[fallthrough]];
    case DIRTY_COMPOSITE:
        queue(id, tier);
        return;
    case DIRTY_LAYOUT:
    case DIRTY_TREE:
        for (const auto* n = &get(id); n->parent != kNoNode && !relayout_stops_here(*n); n = &get(id)) {
            id = n->parent;
        }
        queue(id, tier);
        return;
    }
    throw std::invalid_argument("invalid UI dirty tier");
}

void LayoutPipeline::update_layers(NodeId id, NodeId inherited) {
    auto& n = get(id);
    n.repaint_layer = (n.boundary_flags & BOUNDARY_REPAINT_LAYER) ? id : inherited;
    for (NodeId child = n.first_child; child != kNoNode; child = get(child).next_sibling) {
        update_layers(child, n.repaint_layer);
    }
}

void LayoutPipeline::repaint(NodeId id) {
    auto& layer = get(get(id).repaint_layer);
    if (layer.paint_frame != frame_) {
        layer.paint_frame = frame_;
        ++trace_.repaint_layers;
    }
}

void LayoutPipeline::emit(NodeId id, MountOpcode opcode) {
    auto& n = get(id);
    KovarMountOp op{};
    std::memset(&op, 0, sizeof(op));
    op.opcode = static_cast<uint8_t>(opcode);
    op.node_id = id;
    switch (opcode) {
    case SetComposite:
        op.payload.composite = n.style.composite;
        op.reserved[0] = KOVAR_MOUNT_HAS_SCROLL_FLAGS | n.scroll_changes;
        n.scroll_changes = 0;
        ++trace_.composite_ops;
        break;
    case SetPaint: op.payload.paint = n.style.paint; break;
    case SetBounds: op.payload.bounds = {n.bounds, n.style.border_width, n.paint_order}; break;
    case SetText:
        op.payload.text = {arena_.copy_string(n.text), n.style.font_token, n.style.font_size,
                           arena_.add_prepared_text(n.prepared), n.text_box.x, n.text_box.y,
                           text_numeric(n.style) == FontVariantNumeric::TabularNums};
        break;
    case SetName: op.payload.name = arena_.copy_string(n.name); break;
    case SetRepaintLayer: op.payload.repaint_layer = (n.boundary_flags & BOUNDARY_REPAINT_LAYER) != 0; break;
    default: throw std::logic_error("invalid UI property operation");
    }
    arena_.push(op);
}

void LayoutPipeline::emit_tree(const TreeChange& change) {
    auto& n = get(change.id);
    KovarMountOp op{};
    std::memset(&op, 0, sizeof(op));
    op.opcode = static_cast<uint8_t>(change.opcode);
    op.node_id = change.id;
    if (change.opcode == CreateNode) {
        n.boundary_flags = boundaries(n);
        op.payload.create = {change.placement, n.structural_slot_id, static_cast<uint8_t>(n.primitive),
                             static_cast<uint8_t>(n.role), n.boundary_flags,
                             n.accessibility.heading_level.value_or(0), arena_.copy_string(n.name),
                             n.accessibility.role_description.empty() ? KovarMountString{} :
                                 arena_.copy_string(n.accessibility.role_description)};
    } else if (change.opcode == MoveNode) {
        op.payload.move = change.placement;
    }
    arena_.push(op);
    if (!n.removed) repaint(change.id);
    else if (change.opcode == RemoveNode && contains(change.placement.parent)) {
        repaint(change.placement.parent);
    }
}

bool LayoutPipeline::covered(NodeId id, uint8_t flags) const {
    for (id = get(id).parent; id != kNoNode; id = get(id).parent) {
        if (get(id).pending & flags) return true;
    }
    return false;
}

Viewport LayoutPipeline::measure(NodeId id, Viewport available, Viewport forced) {
    auto& n = get(id);
    if (n.measure_frame == frame_ && n.measure_offer == available && n.measure_forced == forced)
        return n.measured;
    const auto& s = n.style;
    Viewport result{forced.w < 0 ? s.width : forced.w, forced.h < 0 ? s.height : forced.h};
    if (sized_by_parent(n)) {
        if (result.w < 0 && std::isfinite(available.w)) result.w = available.w;
        if (result.h < 0 && std::isfinite(available.h)) result.h = available.h;
    }
    const bool auto_w = result.w < 0, auto_h = result.h < 0;
    if (auto_w || auto_h) {
        const Viewport limit_box = clamp_size(s, {auto_w ? available.w : result.w, auto_h ? available.h : result.h});
        const auto padding = quantized_padding(effective_padding(s), quantum_);
        const float pad_x = padding.left + padding.right + 2 * border_inset(s.border_width, quantum_.w);
        const float pad_y = padding.top + padding.bottom + 2 * border_inset(s.border_width, quantum_.h);
        const Viewport inner{std::max(0.0f, limit_box.w - pad_x), std::max(0.0f, limit_box.h - pad_y)};
        Viewport content{};
        if (has_text(n.primitive)) {
            const auto shape = measure_text(n, inner.w);
            content = {shape.w, shape.h};
        } else if (s.display == Display::Grid) {
            content = layout_grid(id, {0, 0, inner.w, inner.h}, false, !auto_w, !auto_h);
        } else if (s.display == Display::Flex || s.flex_wrap != FlexWrap::NoWrap) {
            const bool row = is_row(s.direction);
            content = layout_flex(id, {0, 0, inner.w, inner.h}, false,
                                  row ? !auto_w : !auto_h, row ? !auto_h : !auto_w);
        } else {
            const Axis axis{is_row(s.direction)};
            float main = 0, cross = 0;
            size_t count = 0;
            for (NodeId child = n.first_child; child != kNoNode; child = get(child).next_sibling) {
                const auto& c = get(child);
                if (c.primitive == PrimitiveKind::Overlay) continue;
                const auto& margin = c.style.margin;
                const auto size = measure(child, {std::max(0.0f, inner.w - margin.left - margin.right),
                                                  std::max(0.0f, inner.h - margin.top - margin.bottom)});
                main += axis.main(size) + axis.margin(margin);
                cross = std::max(cross, axis.cross(size) + axis.cross_margin(margin));
                ++count;
            }
            if (count > 1) main += static_cast<float>(count - 1) * (axis.row ? column_gap(s) : row_gap(s));
            content = axis.size(main, cross);
        }
        if (auto_w) result.w = content.w + pad_x;
        if (auto_h) result.h = content.h + pad_y;
    }
    n.measure_frame = frame_;
    n.measure_offer = available;
    n.measure_forced = forced;
    n.measured = clamp_size(s, result);
    return n.measured;
}

ShapedText LayoutPipeline::measure_text(const Node& n, float width) {
    const auto& s = n.style;
    if (text_backend_ == TextBackend::Native || text_numeric(s) == FontVariantNumeric::TabularNums)
        return text_cache_.prepare(n.text, n.fingerprint, s.font_token, s.font_size, width,
                                   text_numeric(s))->bounds;
    return text_cache_.measure(n.text, n.fingerprint, s.font_token, s.font_size, width);
}

void LayoutPipeline::update_prepared_text(Node& n, Rect inner) {
    const auto& s = n.style;
    if (text_backend_ == TextBackend::Native || text_numeric(s) == FontVariantNumeric::TabularNums) {
        const auto prepared = text_cache_.prepare(n.text, n.fingerprint, s.font_token, s.font_size,
                                                  inner.w, text_numeric(s));
        if (n.prepared != prepared || n.text_box.x != inner.x || n.text_box.y != inner.y)
            n.text_dirty = true;
        n.prepared = prepared;
        n.text_overflow = outside({inner.x, inner.y, prepared->bounds.w, prepared->bounds.h}, inner);
    } else {
        n.prepared.reset();
        const auto shaped = measure_text(n, inner.w);
        if (n.text_box.x != inner.x || n.text_box.y != inner.y) n.text_dirty = true;
        n.text_overflow = outside({inner.x, inner.y, shaped.w, shaped.h}, inner);
    }
    n.text_box = inner;
}

void LayoutPipeline::layout(NodeId id, Rect rect) {
    auto& n = get(id);
    const auto& s = n.style;
    n.boundary_flags = boundaries(n);
    n.layout_frame = frame_;
    ++trace_.relayout_nodes;
    if (n.bounds != rect || n.sent_border_width != s.border_width) n.bounds_dirty = true;
    n.bounds = rect;
    const auto padding = quantized_padding(effective_padding(s), quantum_);
    const Rect inner = inset({0, 0, rect.w, rect.h}, padding,
                             border_inset(s.border_width, quantum_.w),
                             border_inset(s.border_width, quantum_.h));
    if (has_text(n.primitive)) update_prepared_text(n, inner);
    if (n.bounds_dirty) {
        emit(id, SetBounds);
        n.bounds_dirty = false;
        n.sent_border_width = s.border_width;
        repaint(id);
    }
    if (n.text_dirty) {
        if (has_text(n.primitive) || !n.text.empty() || n.mounted) {
            emit(id, SetText);
            repaint(id);
        }
        n.text_dirty = false;
    }
    if (n.first_child == kNoNode) return;

    if (s.display == Display::Grid) (void)layout_grid(id, inner, true, true, true);
    else (void)layout_flex(id, inner, true, true, true);
}

float LayoutPipeline::flex_baseline(NodeId id, float width, float height) {
    const auto& node = get(id);
    if (!has_text(node.primitive) || node.text.empty()) return height;
    const auto& s = node.style;
    const auto padding = quantized_padding(effective_padding(s), quantum_);
    const auto inner = inset({0, 0, width, height}, padding,
                             border_inset(s.border_width, quantum_.w),
                             border_inset(s.border_width, quantum_.h));
    if (text_backend_ == TextBackend::Native) {
        return inner.y + text_cache_.prepare(node.text, node.fingerprint, s.font_token, s.font_size,
                                             inner.w, text_numeric(s))->first_baseline;
    }
    return inner.y + s.font_size * 0.9f;
}

void LayoutPipeline::layout_child(NodeId id, Rect rect, uint32_t z, bool ordered) {
    auto& child = get(id);
    child.hitbox.z_index = z;
    const uint32_t order = ordered ? z + 1 : 0;
    if (child.paint_order != order) child.bounds_dirty = true;
    child.paint_order = order;
    layout(id, rect);
}

void LayoutPipeline::layout_overlays(NodeId id, Rect inner, uint32_t z, bool ordered) {
    for (NodeId child = get(id).first_child; child != kNoNode; child = get(child).next_sibling) {
        auto& node = get(child);
        if (node.primitive != PrimitiveKind::Overlay) continue;
        const auto size = measure(child, {inner.w, inner.h});
        const auto& s = node.style;
        layout_child(child, {inner.x + s.overlay_x + s.margin.left, inner.y + s.overlay_y + s.margin.top,
                             size.w, size.h}, z++, ordered);
    }
}

Viewport LayoutPipeline::layout_flex(NodeId id, Rect inner, bool arrange,
                                     bool definite_main, bool definite_cross) {
    const auto& parent = get(id);
    const auto& s = parent.style;
    const Axis axis{is_row(s.direction)};
    const bool css = s.display == Display::Flex;
    const bool wrap = s.flex_wrap != FlexWrap::NoWrap;
    const bool reverse = s.direction == Direction::RowReverse || s.direction == Direction::ColumnReverse;
    const bool wrap_reverse = s.flex_wrap == FlexWrap::WrapReverse;
    const bool scroll = scrolls(parent.primitive);
    const Viewport inside{inner.w, inner.h};
    const float available_main = scroll ? infinity : axis.main(inside);
    const float available_cross = axis.cross(inside);
    const float main_gap = axis.row ? column_gap(s) : row_gap(s);
    const float cross_gap = axis.row ? row_gap(s) : column_gap(s);
    ScratchScope items{flex_items_};
    ScratchScope lines{flex_lines_};

    size_t index = 0;
    bool ordered = false;
    for (NodeId child = parent.first_child; child != kNoNode; child = get(child).next_sibling) {
        const auto& c = get(child);
        if (c.primitive == PrimitiveKind::Overlay) continue;
        flex_items_.push_back({child, index++});
        ordered |= c.style.order != 0;
    }
    auto flow = std::span(flex_items_).subspan(items.saved);
    if (ordered) {
        std::sort(flow.begin(), flow.end(), [&](const auto& a, const auto& b) {
            return std::tie(get(a.id).style.order, a.index) < std::tie(get(b.id).style.order, b.index);
        });
    }

    const auto clamp_main = [&](const Style& child, float value) {
        return limit(value, axis.min_main(child), axis.max_main(child));
    };
    const auto cross_offer = [&](const Style& child) {
        return std::max(0.0f, available_cross - axis.cross_margin(child.margin));
    };
    const auto base = [&](const FlexItem& item) {
        const auto& c = get(item.id);
        const auto& cs = c.style;
        if (cs.flex_basis >= 0) return cs.flex_basis;
        // Stack reserves each flex child's minimum before dividing free space.
        if (cs.flex > 0 && !scroll) return css ? 0.0f : clamp_main(cs, 0);
        const float declared = axis.main({cs.width, cs.height});
        if (declared >= 0) return declared;
        const float offer = css && !sized_by_parent(c) ? infinity
            : std::max(0.0f, available_main - axis.margin(cs.margin));
        return axis.main(measure(item.id, axis.size(offer, cross_offer(cs))));
    };

    float hypothetical = 0;
    size_t first = 0;
    for (size_t i = 0; i < flow.size(); ++i) {
        auto& item = flow[i];
        const auto& cs = get(item.id).style;
        item.base = base(item);
        item.main = clamp_main(cs, item.base);
        const float outer = item.main + axis.margin(cs.margin);
        if (wrap && i > first && hypothetical + main_gap + outer > available_main) {
            flex_lines_.push_back({first, i, hypothetical});
            first = i;
            hypothetical = 0;
        }
        hypothetical += outer + (i > first ? main_gap : 0);
    }
    if (first < flow.size()) flex_lines_.push_back({first, flow.size(), hypothetical});

    float total_cross = 0, widest = 0;
    for (size_t i = lines.saved; i < flex_lines_.size(); ++i) {
        auto& line = flex_lines_[i];
        auto members = flow.subspan(line.first, line.end - line.first);
        const bool grows = line.main < available_main;
        float fixed = static_cast<float>(members.size() - 1) * main_gap;
        for (auto& item : members) {
            const auto& cs = get(item.id).style;
            item.factor = grows ? cs.flex + cs.flex_grow : (cs.flex_shrink < 0 ? float(css) : cs.flex_shrink);
            item.frozen = !definite_main || scroll || item.factor <= 0 ||
                          (grows ? item.base > item.main : item.base < item.main);
            fixed += axis.margin(cs.margin);
        }
        if (definite_main && !scroll) {
            float initial_free = available_main - fixed;
            for (const auto& item : members) initial_free -= item.frozen ? item.main : item.base;
            while (true) {
                float free = available_main - fixed, factors = 0, weights = 0;
                for (const auto& item : members) {
                    free -= item.frozen ? item.main : item.base;
                    if (!item.frozen) {
                        factors += item.factor;
                        weights += grows ? item.factor : item.factor * item.base;
                    }
                }
                if (weights <= 0) break;
                // The legacy flex shorthand always consumes its share of the
                // container. CSS grow/shrink preserves partial factors.
                if (css && factors < 1 && std::abs(initial_free * factors) < std::abs(free))
                    free = initial_free * factors;
                float violation = 0;
                for (auto& item : members) {
                    if (item.frozen) continue;
                    const float weight = grows ? item.factor : item.factor * item.base;
                    const float target = item.base + free * (weight / weights);
                    item.main = clamp_main(get(item.id).style, target);
                    item.violation = item.main - target;
                    violation += item.violation;
                }
                if (violation == 0) break;
                for (auto& item : members) {
                    if (!item.frozen && item.violation != 0 && (item.violation > 0) == (violation > 0))
                        item.frozen = true;
                }
            }
        } else if (!definite_main && !scroll) {
            // An intrinsic main extent uses the content size of a legacy flex child.
            for (auto& item : members) {
                const auto& cs = get(item.id).style;
                if (cs.flex > 0 && cs.flex_basis < 0)
                    item.main = axis.main(measure(item.id, axis.size(available_main, cross_offer(cs))));
            }
        }

        line.main = fixed;
        float below_baseline = 0;
        for (auto& item : members) {
            const auto& cs = get(item.id).style;
            line.main += item.main;
            const bool stretches = alignment(s, cs) == Align::Stretch && axis.cross({cs.width, cs.height}) < 0;
            if (!wrap && definite_cross && stretches) {
                item.cross = axis.cross(clamp_size(cs, axis.size(0, cross_offer(cs))));
            } else {
                const auto forced = css ? axis.size(item.main, -1) : Viewport{-1, -1};
                item.cross = axis.cross(measure(item.id, axis.size(item.main, cross_offer(cs)), forced));
            }
            if (css && axis.row && alignment(s, cs) == Align::Baseline) {
                item.baseline = flex_baseline(item.id, item.main, item.cross);
                line.baseline = std::max(line.baseline, item.baseline + axis.cross_leading(cs.margin));
                below_baseline = std::max(below_baseline,
                    item.cross - item.baseline + axis.cross_trailing(cs.margin));
            }
            line.cross = std::max(line.cross, item.cross + axis.cross_margin(cs.margin));
        }
        line.cross = std::max(line.cross, line.baseline + below_baseline);
        if (!wrap && definite_cross) line.cross = available_cross;
        widest = std::max(widest, line.main);
        total_cross += line.cross + (i == lines.saved ? 0 : cross_gap);
    }

    if (!arrange) return axis.size(widest, total_cross);
    const size_t line_count = flex_lines_.size() - lines.saved;
    const float free_cross = available_cross - total_cross;
    const float stretch = wrap && line_count && s.align_content == AlignContent::Stretch
        ? std::max(0.0f, free_cross) / static_cast<float>(line_count) : 0;
    const auto cross_spacing = wrap && s.align_content != AlignContent::Stretch
        ? spacing(static_cast<Justify>(static_cast<unsigned>(s.align_content) - 1), free_cross, line_count)
        : Spacing{};
    float cross_position = cross_spacing.start;
    const auto end = flex_lines_.size();
    const float main_origin = axis.main({inner.x, inner.y}), cross_origin = axis.cross({inner.x, inner.y});
    for (size_t i = lines.saved; i < end; ++i) {
        const auto line = flex_lines_[i];
        const float cross_size = line.cross + stretch;
        const float remaining = axis.main(inside) - line.main;
        const auto distribution = spacing(s.justify, css ? remaining : std::max(0.0f, remaining),
                                          line.end - line.first);
        float position = distribution.start;
        for (size_t j = line.first; j < line.end; ++j) {
            const auto item = flow[j];
            auto& child = get(item.id);
            const auto& cs = child.style;
            const Align align = alignment(s, cs);
            const float cross_lead = wrap_reverse ? axis.cross_trailing(cs.margin) : axis.cross_leading(cs.margin);
            const float cross_space = std::max(0.0f, cross_size - axis.cross_margin(cs.margin));
            const float extent = align == Align::Stretch && axis.cross({cs.width, cs.height}) < 0
                ? axis.cross(clamp_size(cs, axis.size(0, cross_space))) : item.cross;
            float cross = cross_position + cross_lead;
            if (align == Align::Center) cross += (cross_space - extent) / 2;
            if (align == Align::End || (align == Align::Baseline && !(css && axis.row)))
                cross += cross_space - extent;
            if (align == Align::Baseline && css && axis.row)
                cross = cross_position + (wrap_reverse ? cross_size - line.baseline - extent + item.baseline
                                                       : line.baseline - item.baseline);
            position += reverse ? axis.trailing(cs.margin) : axis.leading(cs.margin);
            const float main = reverse ? axis.main(inside) - position - item.main : position;
            if (wrap_reverse) cross = available_cross - cross - extent;
            layout_child(item.id, axis.rect(main_origin + main, cross_origin + cross, item.main, extent),
                         static_cast<uint32_t>(j), ordered);
            position += item.main + (reverse ? axis.leading(cs.margin) : axis.trailing(cs.margin)) +
                        main_gap + distribution.between;
        }
        cross_position += cross_size + cross_gap + cross_spacing.between;
    }
    layout_overlays(id, inner, static_cast<uint32_t>(flow.size()), ordered);
    return axis.size(widest, total_cross);
}

Viewport LayoutPipeline::layout_grid(NodeId id, Rect inner, bool arrange,
                                     bool definite_width, bool definite_height) {
    const auto& parent = get(id);
    const auto& s = parent.style;
    const float x_gap = column_gap(s), y_gap = row_gap(s);
    ScratchScope scratch{grid_items_};
    constexpr size_t auto_line = std::numeric_limits<size_t>::max();
    const auto start = [](GridPlacement p) { return p.start ? size_t{p.start} - 1 : auto_line; };

    size_t column_count = std::max(size_t{1}, s.grid_template_columns.size());
    size_t row_count = std::max(size_t{1}, s.grid_template_rows.size());
    bool ordered = false;
    for (NodeId child = parent.first_child; child != kNoNode; child = get(child).next_sibling) {
        const auto& node = get(child);
        if (node.primitive == PrimitiveKind::Overlay) continue;
        const auto& cs = node.style;
        const size_t column = start(cs.grid_column), row = start(cs.grid_row);
        grid_items_.push_back({child, grid_items_.size() - scratch.saved, column, row,
                               cs.grid_column.span, cs.grid_row.span,
                               column != auto_line && row != auto_line});
        column_count = std::max(column_count, (column == auto_line ? 0 : column) + cs.grid_column.span);
        if (row != auto_line) row_count = std::max(row_count, row + cs.grid_row.span);
        ordered |= cs.order != 0;
    }
    auto items = std::span(grid_items_).subspan(scratch.saved);
    if (ordered) {
        std::sort(items.begin(), items.end(), [&](const auto& a, const auto& b) {
            return std::tie(get(a.id).style.order, a.index) < std::tie(get(b.id).style.order, b.index);
        });
    }

    const auto first_collision = [&](const GridItem& item, size_t column, size_t row) -> const GridItem* {
        for (const auto& other : items) {
            if (!other.placed) continue;
            if (row < other.row + other.rows && other.row < row + item.rows &&
                column < other.column + other.columns && other.column < column + item.columns)
                return &other;
        }
        return nullptr;
    };
    const auto place = [&](GridItem& item, size_t column, size_t row) {
        item.column = column;
        item.row = row;
        item.placed = true;
        column_count = std::max(column_count, column + item.columns);
        row_count = std::max(row_count, row + item.rows);
    };

    // Definite rows are placed before the sparse row-major auto-flow cursor.
    for (auto& item : items) {
        if (item.placed || item.row == auto_line) continue;
        size_t column = 0;
        for (const auto& previous : items.first(static_cast<size_t>(&item - items.data()))) {
            if (previous.placed && previous.row == item.row && get(previous.id).style.grid_column.start == 0)
                column = std::max(column, previous.column + previous.columns);
        }
        for (const auto* overlap = first_collision(item, column, item.row); overlap;
             overlap = first_collision(item, column, item.row)) {
            column = overlap->column + overlap->columns;
        }
        place(item, column, item.row);
    }

    size_t column = 0, row = 0;
    for (auto& item : items) {
        if (item.placed) continue;
        if (item.column != auto_line) {
            if (item.column < column) ++row;
            column = item.column;
            for (const auto* overlap = first_collision(item, column, row); overlap;
                 overlap = first_collision(item, column, row)) {
                row = overlap->row + overlap->rows;
            }
        } else {
            while (true) {
                if (column + item.columns > column_count) {
                    column = 0;
                    ++row;
                }
                const auto* overlap = first_collision(item, column, row);
                if (!overlap) break;
                column = overlap->column + overlap->columns;
            }
        }
        place(item, column, row);
    }

    auto columns = grid_tracks(s.grid_template_columns, column_count, &frame_memory_);
    auto rows = grid_tracks(s.grid_template_rows, row_count, &frame_memory_);
    const auto width_span = [&](const GridItem& item) {
        return grid_span(columns, item.column, item.columns);
    };
    const auto contribute = [&](bool horizontal) {
        auto tracks = horizontal ? std::span(columns) : std::span(rows);
        const float gap = horizontal ? x_gap : y_gap;
        for (bool single : {true, false}) {
            for (const auto& item : items) {
                const size_t length = horizontal ? item.columns : item.rows;
                if ((length == 1) != single) continue;
                auto span = tracks.subspan(horizontal ? item.column : item.row, length);
                if (std::ranges::all_of(span, [](const auto& t) { return t.track.unit == GridUnit::Px; }))
                    continue;
                const auto& cs = get(item.id).style;
                const float margin_x = cs.margin.left + cs.margin.right;
                if (horizontal) {
                    const auto max = measure(item.id, {infinity, infinity}).w + margin_x;
                    const auto min = measure(item.id, {0, infinity}).w + margin_x;
                    grid_contribute(span, gap, min, max);
                } else {
                    const float offer = std::max(0.0f, width_span(item) - margin_x);
                    const float forced = cs.width < 0 ? offer : -1;
                    const auto height = measure(item.id, {offer, infinity}, {forced, -1}).h +
                                        cs.margin.top + cs.margin.bottom;
                    grid_contribute(span, gap, height, height);
                }
            }
        }
    };
    contribute(true);
    const float width = size_grid_tracks(columns, x_gap, inner.w, definite_width,
                                         s.justify == Justify::Start, s.justify);
    contribute(false);
    const bool stretch = s.align_content == AlignContent::Stretch;
    const auto align_rows = stretch ? Justify::Start
        : static_cast<Justify>(static_cast<unsigned>(s.align_content) - 1);
    const bool definite_rows = definite_height && !scrolls(parent.primitive);
    const float height = size_grid_tracks(rows, y_gap, inner.h, definite_rows, stretch, align_rows);

    if (arrange) {
        uint32_t z = 0;
        for (const auto& item : items) {
            auto& child = get(item.id);
            const auto& cs = child.style;
            const auto align = alignment(s, cs);
            const float available_width = std::max(0.0f, width_span(item) - cs.margin.left - cs.margin.right);
            const float available_height = std::max(0.0f, grid_span(rows, item.row, item.rows) -
                                                             cs.margin.top - cs.margin.bottom);
            const float width = limit(cs.width < 0 ? available_width : cs.width, cs.min_width, cs.max_width);
            const float height = cs.height < 0 && align == Align::Stretch
                ? limit(available_height, cs.min_height, cs.max_height)
                : measure(item.id, {width, available_height}, {width, -1}).h;
            float y = inner.y + rows[item.row].offset + cs.margin.top;
            if (align == Align::Center) y += (available_height - height) / 2;
            if (align == Align::End || align == Align::Baseline) y += available_height - height;
            layout_child(item.id, {inner.x + columns[item.column].offset + cs.margin.left, y, width, height},
                         z++, ordered);
        }
        layout_overlays(id, inner, z, ordered);
    }
    return {width, height};
}

void LayoutPipeline::schedule_prepaint(NodeId id) {
    auto& n = get(id);
    if (n.prepaint_frame != frame_ + 1) {
        n.prepaint_frame = frame_ + 1;
        prepaint_.push_back(id);
    }
}

void LayoutPipeline::schedule_overlap(NodeId id) {
    auto& n = get(id);
    if (n.overlap_frame != frame_) {
        n.overlap_frame = frame_;
        overlap_.push_back(id);
    }
}

void LayoutPipeline::prepaint(NodeId id) {
    const auto& n = get(id);
    if (n.parent == kNoNode) {
        prepaint(id, identity, {0, 0, viewport_.w, viewport_.h}, true, false);
    } else {
        const auto& p = get(n.parent);
        const auto& s = p.style.composite;
        const auto origin = multiply(p.world, {1, 0, 0, 1, -s.scroll_x, -s.scroll_y, 1, 0, 0});
        prepaint(id, origin, p.clip, p.composite_visible, p.inactive_in_tree);
    }
}

void LayoutPipeline::prepaint(NodeId id, const Composite& parent, Rect clip,
                              bool parent_visible, bool parent_inactive) {
    auto& n = get(id);
    auto local = n.style.composite;
    local.tx += n.bounds.x;
    local.ty += n.bounds.y;
    n.world = multiply(parent, local);
    const Rect world_box = transformed({n.bounds.w, n.bounds.h}, n.world);
    const Rect visible = intersection(world_box, clip);
    const bool is_scroll = scrolls(n.primitive);
    n.clip = is_scroll ? visible : clip;
    const auto p = n.parent;
    n.composite_visible = parent_visible && local.opacity > 0;
    n.inactive_in_tree = parent_inactive || n.inactive;
    const auto hitbox = n.inactive_in_tree ? Rect{} : visible;
    if (p != kNoNode && hitbox != n.hitbox.rect) schedule_overlap(p);
    n.hitbox.rect = hitbox;
    if (n.has_virtual_accessibility) {
        accessibility_->update_geometry(id, n.world, n.composite_visible ? hitbox : Rect{});
    }
    n.update_shader_geometry();
    const Rect container = p == kNoNode ? Rect{0, 0, viewport_.w, viewport_.h}
                                        : Rect{0, 0, get(p).bounds.w, get(p).bounds.h};
    const bool overflow = n.text_overflow ||
                          ((p == kNoNode || !scrolls(get(p).primitive)) && outside(n.bounds, container));
    overflow_count_ -= n.overflow;
    overflow_count_ += overflow;
    n.overflow = overflow;
    if (n.layout_frame == frame_) schedule_overlap(id);
    const auto scrolled = multiply(n.world, {1, 0, 0, 1, -local.scroll_x, -local.scroll_y, 1, 0, 0});
    for (NodeId child = n.first_child; child != kNoNode; child = get(child).next_sibling) {
        prepaint(child, scrolled, n.clip, n.composite_visible, n.inactive_in_tree);
    }
}

void LayoutPipeline::check_overlap(NodeId id) {
    auto& n = get(id);
    auto& visible = overlap_scratch_;
    visible.clear();
    for (NodeId child = n.first_child; child != kNoNode; child = get(child).next_sibling) {
        const auto box = get(child).hitbox.rect;
        if (box.w > 0 && box.h > 0) visible.push_back(child);
    }
    const bool row = n.style.direction == Direction::Row;
    const auto start = [&](NodeId child) {
        const auto rect = get(child).hitbox.rect;
        return row ? rect.x : rect.y;
    };
    const auto before = [&](NodeId a, NodeId b) { return start(a) < start(b); };
    if (!std::is_sorted(visible.begin(), visible.end(), before)) {
        std::sort(visible.begin(), visible.end(), before);
    }
    bool overlap = false;
    for (size_t i = 0; i < visible.size() && !overlap; ++i) {
        const auto a = get(visible[i]).hitbox.rect;
        const float end = row ? a.x + a.w : a.y + a.h;
        for (size_t j = i + 1; j < visible.size() && separated(start(visible[j]), end); ++j) {
            const auto box = intersection(a, get(visible[j]).hitbox.rect);
            if (separated(box.x, box.x + box.w) && separated(box.y, box.y + box.h)) {
                overlap = true;
                break;
            }
        }
    }
    overlap_count_ -= n.overlap;
    overlap_count_ += overlap;
    n.overlap = overlap;
}

MountBatch LayoutPipeline::commit() {
    const bool geometry_may_change = !prepaint_.empty() || !dirty_[static_cast<size_t>(DIRTY_TREE)].empty() ||
                                     !dirty_[static_cast<size_t>(DIRTY_LAYOUT)].empty();
    // Allocate before emitting ops invalidates the last batch and consumes dirty flags.
    auto accessibility = accessibility_->prepare_snapshot(geometry_may_change);
    const size_t allocations = frame_memory_.allocations;
    ++frame_;
    trace_frame_ = frame_;
    trace_ = {};
    for (const auto& change : tree_changes_) emit_tree(change);

    for (auto tier : {DIRTY_TREE, DIRTY_LAYOUT}) {
        for (NodeId id : dirty_[static_cast<size_t>(tier)]) {
            auto& n = get(id);
            if (n.removed || n.layout_frame == frame_ || covered(id, layout_bits)) continue;
            Rect rect = n.bounds;
            if (id == root_) {
                const auto& s = n.style;
                const auto size = clamp_size(s, {s.width < 0 ? viewport_.w - s.margin.left - s.margin.right : s.width,
                                                 s.height < 0 ? viewport_.h - s.margin.top - s.margin.bottom : s.height});
                rect = {s.margin.left, s.margin.top, size.w, size.h};
            }
            layout(id, rect);
            // schedule_prepaint uses next-frame stamps during mutations.
            if (n.prepaint_frame != frame_) {
                n.prepaint_frame = frame_;
                prepaint_.push_back(id);
            }
        }
    }
    for (NodeId id : prepaint_) {
        const auto& n = get(id);
        if (n.removed) continue;
        auto parent = n.parent;
        while (parent != kNoNode && get(parent).prepaint_frame != frame_) parent = get(parent).parent;
        if (parent == kNoNode) prepaint(id);
    }
    for (NodeId id : overlap_) check_overlap(id);

    for (NodeId id : dirty_[static_cast<size_t>(DIRTY_PAINT)]) {
        auto& n = get(id);
        if (n.removed) continue;
        bool emitted_text = false;
        if (n.text_dirty && n.layout_frame != frame_ && has_text(n.primitive)) {
            update_prepared_text(n, n.text_box);
            emit(id, SetText);
            n.text_dirty = false;
            emitted_text = true;
        }
        if (n.name_dirty) {
            emit(id, SetName);
            n.name_dirty = false;
        }
        if (!n.layer_dirty && !n.paint_dirty && !emitted_text) continue;
        if (n.layer_dirty) {
            if (n.mounted || (n.boundary_flags & BOUNDARY_REPAINT_LAYER)) emit(id, SetRepaintLayer);
            n.layer_dirty = false;
        }
        if (n.paint_dirty) {
            emit(id, SetPaint);
            n.paint_dirty = false;
        }
        repaint(id);
        n.mounted = true;
    }
    for (NodeId id : dirty_[static_cast<size_t>(DIRTY_COMPOSITE)]) {
        if (!get(id).removed) emit(id, SetComposite);
    }

    accessibility = accessibility_->finish_snapshot(std::move(accessibility));
    const auto batch = arena_.seal();
    trace_.mount_ops = batch.size();
    for (auto& queue : dirty_) {
        for (NodeId id : queue) get(id).pending = 0;
        queue.clear();
    }
    for (NodeId id : retired_) {
        const auto& n = get(id);
        string_bytes_ -= n.text.size() + n.name.size() + n.accessibility.role_description.size();
        nodes_.erase(id);
    }
    retired_.clear();
    tree_changes_.clear();
    prepaint_.clear();
    overlap_.clear();
    trace_.heap_allocs = frame_memory_.allocations - allocations;
    committed_accessibility_ = std::move(accessibility);
    return MountBatch{batch.bytes(), batch.prepared_texts(), committed_accessibility_};
}

void LayoutPipeline::clear_trace() noexcept {
    trace_ = {};
    trace_frame_ = 0;
}

ShapedText LayoutPipeline::measure_text(std::string_view text, FontToken font, float size, float width) {
    return text_cache_.measure(text, static_cast<uint32_t>(font), size, width);
}

bool LayoutPipeline::visited_in_last_layout(NodeId id) const {
    return trace_frame_ != 0 && contains(id) && get(id).layout_frame == trace_frame_;
}

} // namespace kovar::ui
