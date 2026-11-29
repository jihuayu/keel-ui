#include "kovar/ui/virtual_accessibility.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace kovar::ui {

bool VirtualAccessibilityScene::empty() const {
    const std::lock_guard lock(mutex_);
    return surfaces_.empty();
}

bool VirtualAccessibilityScene::contains(NodeId surface) const {
    const std::lock_guard lock(mutex_);
    return surfaces_.contains(surface);
}

std::vector<NodeId> VirtualAccessibilityScene::surfaces() const {
    std::vector<NodeId> ids;
    if (!active()) return ids;
    const std::lock_guard lock(mutex_);
    if (!active()) return ids;
    ids.reserve(surfaces_.size());
    for (const auto& [id, surface] : surfaces_) ids.push_back(id);
    return ids;
}

void VirtualAccessibilityScene::set_active(bool enabled) {
    std::shared_ptr<const std::function<void(bool)>> handler;
    {
        const std::lock_guard lock(mutex_);
        if (closed_ || active() == enabled) return;
        active_.store(enabled);
        handler = activity_handler_;
    }
    if (handler) (*handler)(enabled);
}

void VirtualAccessibilityScene::on_activity(std::function<void(bool)> handler) {
    auto current = handler ? std::make_shared<const std::function<void(bool)>>(std::move(handler)) : nullptr;
    std::shared_ptr<const std::function<void(bool)>> previous;
    bool enabled;
    {
        const std::lock_guard lock(mutex_);
        if (closed_) return;
        previous = std::exchange(activity_handler_, current);
        enabled = active();
    }
    if (current) (*current)(enabled);
}

void VirtualAccessibilityScene::close() {
    decltype(surfaces_) retired;
    decltype(activity_handler_) handler;
    {
        const std::lock_guard lock(mutex_);
        closed_ = true;
        active_.store(false);
        retired.swap(surfaces_);
        handler = std::move(activity_handler_);
    }
}

void VirtualAccessibilityScene::set_provider(NodeId surface, VirtualAccessibilityProvider provider) {
    if (!provider) {
        remove_provider(surface);
        return;
    }
    auto shared = std::make_shared<const VirtualAccessibilityProvider>(std::move(provider));
    {
        const std::lock_guard lock(mutex_);
        shared.swap(surfaces_[surface].provider);
    }
}

void VirtualAccessibilityScene::remove_provider(NodeId surface) {
    decltype(surfaces_)::node_type retired;
    {
        const std::lock_guard lock(mutex_);
        retired = surfaces_.extract(surface);
    }
}

void VirtualAccessibilityScene::update_geometry(NodeId surface, Composite transform, Rect clip) {
    const std::lock_guard lock(mutex_);
    auto& entry = surfaces_.at(surface);
    entry.transform = transform;
    entry.clip = clip;
}

std::vector<ProjectedAccessNode> VirtualAccessibilityScene::project(NodeId surface) const {
    if (!active()) return {};
    Surface entry;
    {
        const std::lock_guard lock(mutex_);
        const auto found = surfaces_.find(surface);
        if (!active() || projecting_ || found == surfaces_.end() ||
            found->second.clip.w <= 0 || found->second.clip.h <= 0) return {};
        entry = found->second;
        projecting_ = true;
    }
    struct Projection {
        const VirtualAccessibilityScene& scene;
        ~Projection() {
            const std::lock_guard lock(scene.mutex_);
            scene.projecting_ = false;
        }
    } projection{*this};
    auto descriptors = (*entry.provider)();
    {
        const std::lock_guard lock(mutex_);
        const auto found = surfaces_.find(surface);
        if (!active() || found == surfaces_.end() || found->second.provider != entry.provider) return {};
    }

    std::unordered_set<std::string_view> keys;
    keys.reserve(descriptors.size());
    std::vector<ProjectedAccessNode> result;
    // Validate the whole response before moving strings referenced by the key set.
    for (const auto& descriptor : descriptors) {
        validate_accessibility(descriptor.role, descriptor.metadata.heading_level);
        if (descriptor.stable_key.empty() || !keys.insert(descriptor.stable_key).second) {
            throw std::invalid_argument("virtual accessibility keys must be nonempty and unique per surface");
        }
        const auto [x, y, w, h] = descriptor.bounds_in_surface;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(w) || !std::isfinite(h) ||
            w < 0 || h < 0) {
            throw std::invalid_argument("invalid virtual accessibility bounds");
        }
    }

    const auto& m = entry.transform;
    const auto& clip = entry.clip;
    for (auto& descriptor : descriptors) {
        const auto [x, y, w, h] = descriptor.bounds_in_surface;
        const double left = double(m.a) * x + double(m.c) * y + m.tx;
        const double top = double(m.b) * x + double(m.d) * y + m.ty;
        const double dx = double(m.a) * w, dy = double(m.c) * h;
        const double ux = double(m.b) * w, uy = double(m.d) * h;
        const auto [min_x, max_x] = std::minmax({0.0, dx, dy, dx + dy});
        const auto [min_y, max_y] = std::minmax({0.0, ux, uy, ux + uy});
        const double x0 = std::max(left + min_x, double(clip.x));
        const double y0 = std::max(top + min_y, double(clip.y));
        const double x1 = std::min(left + max_x, double(clip.x) + clip.w);
        const double y1 = std::min(top + max_y, double(clip.y) + clip.h);
        if (x0 < x1 && y0 < y1) {
            result.push_back({std::move(descriptor), {float(x0), float(y0), float(x1 - x0), float(y1 - y0)}});
        }
    }
    return result;
}

} // namespace kovar::ui
