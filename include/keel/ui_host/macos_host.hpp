#pragma once

#include "keel/ui/layout_pipeline.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace keel::ui_host {

enum class MacOsActivationPolicy : uint8_t {
    Regular = 0,
    Accessory = 1,
    Prohibited = 2,
};

struct MacOsHostOptions {
    std::string title = "Keel";
    uint32_t width = 960;
    uint32_t height = 640;
    // Agent-facing panels must not activate the application or take key focus.
    bool non_activating_panel = true;
    MacOsActivationPolicy activation_policy = MacOsActivationPolicy::Accessory;
};

// Owns a flipped AppKit content view that can be embedded in a window. Use and
// destroy the host on the main thread. The constructor initializes AppKit.
class MacOsNativeHost {
public:
    struct Spring {
        // Critically damped, with angular frequency in radians per second.
        float angular_frequency = 24;
    };

    explicit MacOsNativeHost(MacOsHostOptions options = {});
    ~MacOsNativeHost();
    MacOsNativeHost(const MacOsNativeHost&) = delete;
    MacOsNativeHost& operator=(const MacOsNativeHost&) = delete;

    [[nodiscard]] const MacOsHostOptions& options() const noexcept;

    // Applies operations synchronously in wire order. Batch storage may be
    // reused as soon as this returns.
    //
    // SetText targeting the human-focused field editor is deferred instead of
    // replacing fieldValue, which would end IME composition and reset the
    // selection. All other updates leave the first responder and active field
    // editor untouched.
    void apply(ui::MountBatch batch);

    // Embed into the supplied NSView and fill its bounds. Pass nullptr to
    // detach. This preserves composites on trees mounted before embedding.
    void attach_to_view(void* parent_view);

    // A human editing control is guarded even when it is not an input node yet
    // (for example, an application-owned NSTextView field editor).
    void set_human_editing(bool editing) noexcept;
    [[nodiscard]] bool human_editing() const noexcept;
    [[nodiscard]] bool is_human_editing() const;
    [[nodiscard]] bool has_marked_text() const;
    [[nodiscard]] std::optional<ui::NodeId> focused_editing_node() const;
    // Ends the explicit guard. Deferred text is applied once its control no
    // longer owns the active field editor.
    void end_human_editing();
    // Applies every deferred text update whose control is no longer editing.
    void flush_deferred_text();
    [[nodiscard]] size_t deferred_text_updates() const noexcept;

    // Creates the host in a titled NSPanel. The panel is non-activating by
    // default; show_panel() never calls activateIgnoringOtherApps or
    // makeKeyAndOrderFront. Returns a borrowed NSPanel pointer.
    void* create_panel();
    void destroy_panel();
    [[nodiscard]] void* native_panel() const;
    [[nodiscard]] bool panel_created() const noexcept;
    [[nodiscard]] bool panel_non_activating() const;
    [[nodiscard]] bool panel_can_become_key_window() const;
    void show_panel();
    void hide_panel();
    [[nodiscard]] bool panel_visible() const;

    // A host-controlled confirmation prompt. The confirmation panel is never
    // part of the agent tree, never becomes key, and never receives the human
    // field editor. resolution is invoked once on approve/deny.
    void present_confirmation(std::string prompt,
                              std::function<void(bool)> resolution = {});
    void resolve_confirmation(bool approved);
    void dismiss_confirmation();
    [[nodiscard]] bool confirmation_visible() const;
    [[nodiscard]] std::string confirmation_prompt() const;
    [[nodiscard]] void* native_confirmation_panel() const;
    [[nodiscard]] bool confirmation_can_become_key_window() const;

    // Opt the node into spring transitions for subsequent transform/opacity
    // targets. Passing nullopt snaps to the current target. Scroll is immediate.
    void set_spring(ui::NodeId id, std::optional<Spring> spring);
    // Call on the main thread from a display link or during a headless test.
    // Returns true while any transitions still need ticks.
    bool step_animations(double dt_sec);

    // Borrowed NSView pointers.
    // Node-specific accessors throw std::out_of_range for unknown IDs.
    [[nodiscard]] void* native_view() const;
    [[nodiscard]] void* native_view_of(ui::NodeId id) const;
    [[nodiscard]] size_t node_count() const;
    [[nodiscard]] ui::Rect bounds_of(ui::NodeId id) const;
    [[nodiscard]] std::string text_of(ui::NodeId id) const;
    [[nodiscard]] bool layer_backed(ui::NodeId id) const;
    [[nodiscard]] std::string accessibility_role_of(ui::NodeId id) const;
    [[nodiscard]] bool has_visual_effect_backdrop(ui::NodeId id) const;
    [[nodiscard]] std::string accessibility_tree_json() const;

    // Pass as ui::TextMeasure to ShapedTextCache or the layout pipeline.
    // Uses CoreText and can run on the engine thread independently of the host.
    [[nodiscard]] static ui::ShapedText measure_text(std::string_view text, uint32_t font_token,
                                                     float font_size, float width);

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace keel::ui_host
