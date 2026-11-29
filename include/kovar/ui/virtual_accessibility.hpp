#pragma once

#include "kovar/ui/mount_batch.hpp"

#include <functional>
#include <map>

namespace kovar::ui {

struct VirtualAccessNode {
    std::string stable_key;
    Role role = Role::None;
    std::string label;
    std::string value;
    AccessibilityMetadata metadata;
    Rect bounds_in_surface{};
};

// Called on the UI thread during inspection. Keys must be unique within the
// surface and stable across inspections. Providers read the committed view.
using VirtualAccessibilityProvider = std::function<std::vector<VirtualAccessNode>()>;

struct ProjectedAccessNode {
    VirtualAccessNode descriptor;
    Rect bounds; // Clipped viewport coordinates in logical units.
};

// Shared in-process by a layout and its host. Like the view callbacks, the
// scene is UI-thread confined. Owning a MountBatch only extends its lifetime.
class VirtualAccessibilityScene {
public:
    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] bool empty() const noexcept { return surfaces_.empty(); }
    [[nodiscard]] bool contains(NodeId surface) const { return surfaces_.contains(surface); }
    [[nodiscard]] std::vector<NodeId> surfaces() const;
    void set_active(bool active);
    // Runtimes can publish these transitions into a window-scoped Rx<bool>.
    void on_activity(std::function<void(bool)> handler);
    [[nodiscard]] std::vector<ProjectedAccessNode> project(NodeId surface) const;

private:
    friend class LayoutPipeline;
    struct Surface {
        std::shared_ptr<const VirtualAccessibilityProvider> provider;
        Composite transform{};
        Rect clip{};
    };

    void set_provider(NodeId surface, VirtualAccessibilityProvider provider);
    void update_geometry(NodeId surface, Composite transform, Rect clip);

    std::map<NodeId, Surface> surfaces_;
    std::shared_ptr<const std::function<void(bool)>> activity_handler_;
    bool active_ = false;
    mutable bool projecting_ = false;
};

} // namespace kovar::ui
