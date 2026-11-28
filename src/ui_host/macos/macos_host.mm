#include "keel/ui_host/macos_host.hpp"

#include "keel/common/json.hpp"
#include "keel/ui/paint_color.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <cassert>
#include <charconv>
#include <cmath>
#include <ranges>
#include <set>
#include <unordered_map>
#include <unordered_set>

@interface KeelFlippedView : NSView
@end
@implementation KeelFlippedView
- (BOOL)isFlipped { return YES; }
@end

@interface KeelImageView : NSImageView
@end
@implementation KeelImageView
- (BOOL)isFlipped { return YES; }
@end

@interface KeelScrollView : NSScrollView
@end
@implementation KeelScrollView
- (BOOL)isFlipped { return YES; }
@end

@interface KeelBackdropView : NSVisualEffectView
@end
@implementation KeelBackdropView
- (NSView*)hitTest:(NSPoint)point {
    (void)point;
    return nil;
}
@end

@interface KeelPanel : NSPanel
@property (nonatomic, assign) BOOL keelNonActivating;
@end
@implementation KeelPanel
- (BOOL)canBecomeKeyWindow {
    return !self.keelNonActivating && [super canBecomeKeyWindow];
}
- (BOOL)canBecomeMainWindow {
    return NO;
}
@end

@interface KeelConfirmationTarget : NSObject
@property (nonatomic, copy, nullable) void (^resolution)(BOOL approved);
- (void)approve:(id)sender;
- (void)deny:(id)sender;
@end
@implementation KeelConfirmationTarget
- (void)approve:(id)sender {
    (void)sender;
    void (^completion)(BOOL) = self.resolution;
    self.resolution = nil;
    if (completion) completion(YES);
}
- (void)deny:(id)sender {
    (void)sender;
    void (^completion)(BOOL) = self.resolution;
    self.resolution = nil;
    if (completion) completion(NO);
}
@end

namespace keel::ui_host {
namespace {

using ui::Composite;
using ui::NodeId;
using ui::PrimitiveKind;
using ui::Role;
using ui::kNoNode;

constexpr Composite identity{1, 0, 0, 1, 0, 0, 1, 0, 0};
constexpr float Composite::* spring_fields[] = {
    &Composite::a, &Composite::b, &Composite::c, &Composite::d,
    &Composite::tx, &Composite::ty, &Composite::opacity,
};

void require_main_thread() {
    if (![NSThread isMainThread]) throw std::logic_error("AppKit host requires the main thread");
}

std::string json_quote(std::string_view value) {
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    for (const unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\t': out += "\\t"; break;
        case '\n': out += "\\n"; break;
        case '\f': out += "\\f"; break;
        case '\r': out += "\\r"; break;
        default:
            if (ch < 32) {
                out += "\\u00";
                out += hex[ch >> 4];
                out += hex[ch & 15];
            } else {
                out += static_cast<char>(ch);
            }
        }
    }
    out += '"';
    return out;
}

class LayerTransaction {
public:
    LayerTransaction() {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
    }
    ~LayerTransaction() { [CATransaction commit]; }
};

NSString* copy_string(std::string_view text) {
    if (text.empty()) return @"";
    NSString* string = [[NSString alloc] initWithBytes:text.data() length:text.size()
                                              encoding:NSUTF8StringEncoding];
    if (!string) throw std::invalid_argument("invalid UTF-8 in UI text");
    return string;
}

std::string utf8(NSString* string) {
    const auto length = [string lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    if (length == 0) return {};
    return {string.UTF8String, length};
}

CTFontRef create_font(uint32_t token, CGFloat size) {
    if (!std::isfinite(size) || size <= 0) throw std::invalid_argument("invalid UI font size");
    CTFontUIFontType type = kCTFontUIFontSystem;
    // FontToken.TitleMd, TitleLg, and Mono in x/ui/style.keel.
    if (token == 2 || token == 3) type = kCTFontUIFontEmphasizedSystem;
    if (token == 4) type = kCTFontUIFontUserFixedPitch;
    CTFontRef font = CTFontCreateUIFontForLanguage(type, size, nullptr);
    return font ? font : CTFontCreateWithName(CFSTR("Helvetica"), size, nullptr);
}

NSColor* rgba(uint32_t color) {
    constexpr CGFloat byte = 1.0 / 255;
    const auto rgba = ui::rgba8_from_rrggbbaa(color);
    return [NSColor colorWithSRGBRed:rgba.r * byte
                               green:rgba.g * byte
                                blue:rgba.b * byte
                               alpha:rgba.a * byte];
}

NSAccessibilityRole accessibility_role(Role role) {
    switch (role) {
    case Role::None: return nil;
    case Role::Group:
    case Role::Dialog: return NSAccessibilityGroupRole;
    case Role::Heading: return @"AXHeading";
    case Role::Text:
    case Role::Status: return NSAccessibilityStaticTextRole;
    case Role::Button: return NSAccessibilityButtonRole;
    case Role::Link: return NSAccessibilityLinkRole;
    case Role::Image: return NSAccessibilityImageRole;
    case Role::List: return NSAccessibilityListRole;
    case Role::ListItem:
    case Role::Option: return NSAccessibilityRowRole;
    case Role::TextBox: return NSAccessibilityTextFieldRole;
    }
    throw std::invalid_argument("unknown UI accessibility role");
}

NSView* make_view(PrimitiveKind kind) {
    switch (kind) {
    case PrimitiveKind::View:
    case PrimitiveKind::Canvas:
    case PrimitiveKind::Overlay:
        return [[KeelFlippedView alloc] initWithFrame:NSZeroRect];
    case PrimitiveKind::Text: {
        NSTextField* label = [NSTextField labelWithString:@""];
        label.maximumNumberOfLines = 0;
        label.lineBreakMode = NSLineBreakByWordWrapping;
        return label;
    }
    case PrimitiveKind::Image:
        return [[KeelImageView alloc] initWithFrame:NSZeroRect];
    case PrimitiveKind::Scroll:
    case PrimitiveKind::VirtualList: {
        NSScrollView* scroll = [[KeelScrollView alloc] initWithFrame:NSZeroRect];
        scroll.drawsBackground = NO;
        scroll.scrollerStyle = NSScrollerStyleOverlay;
        scroll.hasVerticalScroller = YES;
        scroll.hasHorizontalScroller = YES;
        scroll.documentView = [[KeelFlippedView alloc] initWithFrame:NSZeroRect];
        return scroll;
    }
    case PrimitiveKind::Input: {
        NSTextField* field = [[NSTextField alloc] initWithFrame:NSZeroRect];
        // Keel paints the field chrome. AppKit's bezel tracks clip visibility
        // and can invalidate its internal layout during a scroll.
        field.bordered = NO;
        field.bezeled = NO;
        field.drawsBackground = NO;
        field.editable = YES;
        field.selectable = YES;
        field.usesSingleLineMode = YES;
        return field;
    }
    }
    throw std::invalid_argument("unknown UI primitive");
}

NSVisualEffectMaterial material(uint32_t backdrop) {
    // MacBackdrop in x/ui/platform.keel.
    switch (backdrop) {
    case 1: return NSVisualEffectMaterialHeaderView;
    case 2: return NSVisualEffectMaterialSidebar;
    case 3: return NSVisualEffectMaterialHUDWindow;
    default: throw std::invalid_argument("unknown macOS backdrop");
    }
}

struct Node {
    NSView* view = nil;
    NSScrollView* scroll = nil;
    NSTextField* field = nil;
    NSVisualEffectView* backdrop = nil;
    NSString* text = @"";
    NodeId parent = kNoNode;
    std::vector<NodeId> children;
    PrimitiveKind kind = PrimitiveKind::View;
    uint32_t text_color = 0;
    float spring_frequency = 0;
    Composite target = identity;
    std::array<double, std::size(spring_fields)> displacement{};
    std::array<double, std::size(spring_fields)> velocity{};

    NSView* child_container() const { return scroll ? scroll.documentView : view; }

    void set_repaint_boundary(bool enabled) {
        // Keep the backing layer available for direct paint/composite writes.
        // A boundary redraws its view contents on explicit display requests.
        const auto policy = enabled ? NSViewLayerContentsRedrawOnSetNeedsDisplay
                                    : NSViewLayerContentsRedrawDuringViewResize;
        if (view.layerContentsRedrawPolicy != policy) {
            view.layerContentsRedrawPolicy = policy;
            view.needsDisplay = YES;
        }
    }

    void set_bounds(const KeelMountBounds& bounds) {
        const auto [x, y, w, h] = bounds.rect;
        const NSRect frame = NSMakeRect(x, y, w, h);
        if (!NSEqualRects(view.frame, frame)) {
            const bool resized = !NSEqualSizes(view.frame.size, frame.size);
            view.frame = frame;
            // AppKit resets the backing layer transform when it moves the view.
            apply_transform();
            if (resized && view.layerContentsRedrawPolicy == NSViewLayerContentsRedrawOnSetNeedsDisplay) {
                view.needsDisplay = YES;
            }
        }
        view.layer.borderWidth = bounds.border_width;
    }

    void set_paint(const ui::Paint& paint) {
        if (paint.backdrop != 0) {
            auto backdrop_material = material(paint.backdrop);
            if (!backdrop) {
                backdrop = [[KeelBackdropView alloc] initWithFrame:view.bounds];
                backdrop.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
                backdrop.blendingMode = NSVisualEffectBlendingModeWithinWindow;
                backdrop.accessibilityElement = NO;
                [view addSubview:backdrop positioned:NSWindowBelow relativeTo:nil];
            }
            backdrop.material = backdrop_material;
        } else if (backdrop) {
            [backdrop removeFromSuperview];
            backdrop = nil;
        }
        CALayer* layer = view.layer;
        layer.backgroundColor = rgba(paint.bg).CGColor;
        layer.borderColor = rgba(paint.border_color).CGColor;
        layer.cornerRadius = std::max(0.0f, paint.radius);
        // ShadowToken.None, Sm, Md, and Lg in x/ui/style.keel.
        static constexpr float shadow_opacities[] = {0, 0.16f, 0.22f, 0.28f};
        static constexpr CGFloat shadow_radii[] = {0, 2, 5, 10};
        static constexpr CGFloat shadow_offsets[] = {0, 1, 3, 6};
        const auto shadow = paint.shadow < std::size(shadow_opacities) ? paint.shadow : 0;
        layer.shadowOpacity = shadow_opacities[shadow];
        layer.shadowRadius = shadow_radii[shadow];
        layer.shadowOffset = CGSizeMake(0, shadow_offsets[shadow]);
        if (field && text_color != paint.color) {
            field.textColor = paint.color ? rgba(paint.color) : NSColor.labelColor;
            text_color = paint.color;
        }
    }

    void set_text(NSString* string, const KeelMountText& spec) {
        set_text(string, spec.font_token, spec.font_size);
    }

    void set_text(NSString* string, uint32_t font_token, float font_size) {
        if (field) {
            NSFont* font = CFBridgingRelease(create_font(font_token, font_size));
            if (![field.font isEqual:font]) field.font = font;
            if (![field.stringValue isEqualToString:string]) field.stringValue = string;
        } else {
            text = string;
        }
    }

    bool set_target(Composite value) {
        bool animating = false;
        if (spring_frequency != 0) {
            for (size_t i = 0; i < std::size(spring_fields); ++i) {
                const auto field = spring_fields[i];
                displacement[i] += double{target.*field} - value.*field;
                animating |= displacement[i] != 0 || velocity[i] != 0;
            }
        }
        target = value;
        apply_scroll();
        if (!animating) apply_transform();
        return animating;
    }

    void apply_transform() const {
        CALayer* layer = view.layer;
        const auto value = [&](size_t index) { return target.*spring_fields[index] + displacement[index]; };
        // AppKit's backing layer uses a top-left anchor for flipped views.
        layer.transform = CATransform3DMakeAffineTransform(
            CGAffineTransformMake(value(0), value(1), value(2), value(3), value(4), value(5)));
        layer.opacity = static_cast<float>(std::clamp(value(6), 0.0, 1.0));
    }

    void apply_scroll() const {
        NSClipView* clip = scroll.contentView;
        const NSPoint origin = NSMakePoint(target.scroll_x, target.scroll_y);
        if (clip && !NSEqualPoints(clip.bounds.origin, origin)) {
            clip.boundsOrigin = origin;
        }
    }
};

NSTextView* active_text_editor(NSView* root) {
    NSWindow* window = root.window ?: [NSApp keyWindow];
    if (!window) return nil;
    NSResponder* responder = window.firstResponder;
    if ([responder isKindOfClass:NSTextView.class]) return (NSTextView*)responder;
    if ([responder isKindOfClass:NSTextField.class]) {
        return (NSTextView*)((NSTextField*)responder).currentEditor;
    }
    return nil;
}

bool node_is_editing(const Node& node) {
    if (!node.field) return false;
    if (node.field.currentEditor != nil) return true;
    return node.view.window != nil && node.view.window.firstResponder == node.field;
}

} // namespace

struct MacOsNativeHost::State {
    struct DeferredText {
        std::string text;
        uint32_t font_token = 0;
        float font_size = 14;
    };

    explicit State(MacOsHostOptions value) : options(std::move(value)) {}

    MacOsHostOptions options;
    Node root;
    std::unordered_map<NodeId, Node> nodes;
    std::unordered_set<NodeId> animating;
    bool human_editing = false;
    std::unordered_map<NodeId, DeferredText> deferred_text;
    KeelPanel* panel = nil;
    bool panel_non_activating = true;
    KeelPanel* confirmation_panel = nil;
    KeelConfirmationTarget* confirmation_target = nil;
    std::function<void(bool)> confirmation_resolution;
    std::string confirmation_text;

    Node& get(NodeId id) { return id == kNoNode ? root : nodes.at(id); }

    bool is_editing(NodeId id) const {
        if (id == kNoNode) return false;
        const auto found = nodes.find(id);
        return found != nodes.end() && node_is_editing(found->second);
    }

    void flush_deferred_text() {
        if (deferred_text.empty()) return;
        @autoreleasepool {
            const LayerTransaction transaction;
            for (auto it = deferred_text.begin(); it != deferred_text.end();) {
                const auto found = nodes.find(it->first);
                if (found == nodes.end() || is_editing(it->first)) {
                    ++it;
                    continue;
                }
                found->second.set_text(copy_string(it->second.text), it->second.font_token,
                                       it->second.font_size);
                it = deferred_text.erase(it);
            }
        }
    }

    void place(NodeId id, Node& node, Node& parent, NodeId before) {
        auto& siblings = parent.children;
        const auto relative = std::find(siblings.begin(), siblings.end(), before);
        if (before != kNoNode && relative == siblings.end()) {
            throw std::invalid_argument("MountBatch sibling is in a different parent");
        }
        if (before == id) return;
        const auto old = std::find(siblings.begin(), siblings.end(), id);
        if (old != siblings.end()) siblings.erase(old);
        const auto position = std::find(siblings.begin(), siblings.end(), before);
        const auto next = siblings.insert(position, id);

        // Match LayoutPipeline paint and hit-test order: overlays above flow.
        const bool overlay = node.kind == PrimitiveKind::Overlay;
        const auto same_plane = [&](NodeId sibling) {
            return (nodes.at(sibling).kind == PrimitiveKind::Overlay) == overlay;
        };
        auto visual_before = std::find_if(next + 1, siblings.end(), same_plane);
        if (visual_before == siblings.end() && !overlay) {
            visual_before = std::find_if(siblings.begin(), siblings.end(),
                                         [&](NodeId sibling) { return !same_plane(sibling); });
        }
        [parent.child_container() addSubview:node.view
                                  positioned:visual_before == siblings.end() ? NSWindowAbove : NSWindowBelow
                                  relativeTo:visual_before == siblings.end() ? nil : nodes.at(*visual_before).view];
        node.apply_transform();
    }

    void create(NodeId id, const KeelMountCreate& create, const ui::MountBatch& batch) {
        if (id == kNoNode || nodes.contains(id)) throw std::invalid_argument("duplicate MountBatch node");
        auto& parent = get(create.placement.parent);
        const auto role = static_cast<Role>(create.role);
        const auto kind = static_cast<PrimitiveKind>(create.primitive);
        NSAccessibilityRole native_role = accessibility_role(role);
        NSString* label = copy_string(batch.string(create.name));
        Node node;
        node.view = make_view(kind);
        node.kind = kind;
        node.parent = create.placement.parent;
        node.view.autoresizingMask = NSViewNotSizable;
        node.view.wantsLayer = YES;
        node.set_repaint_boundary((create.boundary_flags & ui::BOUNDARY_REPAINT_LAYER) != 0);
        node.view.accessibilityElement = native_role != nil;
        node.view.accessibilityRole = native_role;
        node.view.accessibilityLabel = label;
        if (role == Role::Dialog) node.view.accessibilitySubrole = NSAccessibilityDialogSubrole;
        if (kind == PrimitiveKind::Scroll || kind == PrimitiveKind::VirtualList) {
            node.scroll = (NSScrollView*)node.view;
        }
        if (kind == PrimitiveKind::Text || kind == PrimitiveKind::Input) {
            node.field = (NSTextField*)node.view;
        }
        const auto inserted = nodes.emplace(id, std::move(node)).first;
        try {
            place(id, inserted->second, parent, create.placement.before);
        } catch (...) {
            nodes.erase(inserted);
            throw;
        }
    }

    void remove(NodeId id) {
        auto& node = nodes.at(id);
        std::vector<NodeId> subtree{id};
        for (size_t i = 0; i < subtree.size(); ++i) {
            const auto& children = nodes.at(subtree[i]).children;
            subtree.insert(subtree.end(), children.begin(), children.end());
        }
        auto& siblings = get(node.parent).children;
        siblings.erase(std::find(siblings.begin(), siblings.end(), id));
        [node.view removeFromSuperview];
        for (NodeId removed : subtree) {
            animating.erase(removed);
            deferred_text.erase(removed);
            nodes.erase(removed);
        }
    }

    void sync_scroll_document(NodeId id) {
        const auto& node = nodes.at(id);
        NSView* document = node.child_container();
        NSSize size = node.scroll.contentSize;
        for (NodeId child : node.children) {
            const NSRect frame = nodes.at(child).view.frame;
            size.width = std::max(size.width, NSMaxX(frame));
            size.height = std::max(size.height, NSMaxY(frame));
        }
        if (!NSEqualSizes(document.frame.size, size)) [document setFrameSize:size];
        node.apply_scroll();
    }
};

MacOsNativeHost::MacOsNativeHost(MacOsHostOptions options) {
    require_main_thread();
    [NSApplication sharedApplication];
    if (options.activation_policy == MacOsActivationPolicy::Accessory) {
        [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    } else if (options.activation_policy == MacOsActivationPolicy::Prohibited) {
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    } else {
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    }
    state_ = std::make_unique<State>(std::move(options));
    state_->root.view = [[KeelFlippedView alloc] initWithFrame:NSZeroRect];
    state_->root.view.wantsLayer = YES;
}

MacOsNativeHost::~MacOsNativeHost() {
    assert([NSThread isMainThread]);
    if (state_->confirmation_panel) {
        state_->confirmation_target.resolution = nil;
        [state_->confirmation_panel orderOut:nil];
        state_->confirmation_panel = nil;
    }
    if (state_->panel) {
        [state_->panel orderOut:nil];
        if (state_->root.view.superview == state_->panel.contentView) {
            [state_->root.view removeFromSuperview];
        }
        state_->panel = nil;
    }
    [state_->root.view removeFromSuperview];
    for (NodeId id : state_->root.children) [state_->nodes.at(id).view removeFromSuperview];
}

const MacOsHostOptions& MacOsNativeHost::options() const noexcept {
    return state_->options;
}

void MacOsNativeHost::attach_to_view(void* parent_view) {
    require_main_thread();
    NSView* parent = (__bridge NSView*)parent_view;
    NSView* view = state_->root.view;
    if (parent == view || (parent && [parent isDescendantOf:view])) {
        throw std::invalid_argument("cannot embed an AppKit host in its own view tree");
    }
    if (parent != view.superview) {
        {
            const LayerTransaction transaction;
            [view removeFromSuperview];
            if (parent) {
                view.frame = parent.bounds;
                view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
                [parent addSubview:view];
                [parent layoutSubtreeIfNeeded];
            }
        }
        // AppKit synchronizes the new backing layer hierarchy at commit time.
        [CATransaction flush];
    }
    const LayerTransaction transaction;
    for (const auto& entry : state_->nodes) entry.second.apply_transform();
}

void MacOsNativeHost::set_human_editing(bool editing) noexcept {
    state_->human_editing = editing;
}

bool MacOsNativeHost::human_editing() const noexcept {
    return state_->human_editing;
}

bool MacOsNativeHost::is_human_editing() const {
    require_main_thread();
    if (state_->human_editing) return true;
    NSWindow* window = state_->root.view.window ?: [NSApp keyWindow];
    NSResponder* responder = window.firstResponder;
    if ([responder isKindOfClass:NSTextView.class]) return YES;
    if ([responder isKindOfClass:NSTextField.class]) {
        return ((NSTextField*)responder).editable;
    }
    return active_text_editor(state_->root.view) != nil;
}

bool MacOsNativeHost::has_marked_text() const {
    require_main_thread();
    NSTextView* editor = active_text_editor(state_->root.view);
    return editor != nil && editor.hasMarkedText;
}

std::optional<ui::NodeId> MacOsNativeHost::focused_editing_node() const {
    require_main_thread();
    NSWindow* window = state_->root.view.window ?: [NSApp keyWindow];
    NSResponder* responder = window.firstResponder;
    NSText* editor = nil;
    if ([responder isKindOfClass:NSTextView.class]) editor = (NSTextView*)responder;
    else if ([responder isKindOfClass:NSTextField.class]) {
        editor = ((NSTextField*)responder).currentEditor;
        if (!editor && ((NSTextField*)responder).editable) {
            for (const auto& [id, node] : state_->nodes) {
                if (node.field == responder) return id;
            }
        }
    }
    if (!editor) return std::nullopt;
    for (const auto& [id, node] : state_->nodes) {
        if (node.field && node.field.currentEditor == editor) return id;
    }
    return std::nullopt;
}

void MacOsNativeHost::end_human_editing() {
    state_->human_editing = false;
    flush_deferred_text();
}

void MacOsNativeHost::flush_deferred_text() {
    require_main_thread();
    state_->flush_deferred_text();
}

size_t MacOsNativeHost::deferred_text_updates() const noexcept {
    return state_->deferred_text.size();
}

void* MacOsNativeHost::create_panel() {
    require_main_thread();
    if (state_->panel) return (__bridge void*)state_->panel;

    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                              NSWindowStyleMaskResizable | NSWindowStyleMaskMiniaturizable;
    if (state_->options.non_activating_panel) style |= NSWindowStyleMaskNonactivatingPanel;
    KeelPanel* panel = [[KeelPanel alloc]
        initWithContentRect:NSMakeRect(0, 0, state_->options.width, state_->options.height)
                  styleMask:style
                    backing:NSBackingStoreBuffered
                      defer:NO];
    panel.keelNonActivating = state_->options.non_activating_panel;
    panel.title = copy_string(state_->options.title);
    panel.level = NSFloatingWindowLevel;
    panel.hidesOnDeactivate = NO;
    panel.releasedWhenClosed = NO;
    panel.becomesKeyOnlyIfNeeded = YES;
    panel.collectionBehavior |= NSWindowCollectionBehaviorCanJoinAllSpaces |
                                NSWindowCollectionBehaviorIgnoresCycle |
                                NSWindowCollectionBehaviorTransient;
    panel.contentView = [[KeelFlippedView alloc]
        initWithFrame:NSMakeRect(0, 0, state_->options.width, state_->options.height)];
    panel.initialFirstResponder = nil;
    state_->panel = panel;
    state_->panel_non_activating = state_->options.non_activating_panel;
    attach_to_view((__bridge void*)panel.contentView);
    return (__bridge void*)panel;
}

void MacOsNativeHost::destroy_panel() {
    require_main_thread();
    if (!state_->panel) return;
    [state_->panel orderOut:nil];
    if (state_->root.view.superview == state_->panel.contentView) {
        [state_->root.view removeFromSuperview];
    }
    state_->panel = nil;
}

void* MacOsNativeHost::native_panel() const {
    require_main_thread();
    return (__bridge void*)state_->panel;
}

bool MacOsNativeHost::panel_created() const noexcept {
    return state_->panel != nil;
}

bool MacOsNativeHost::panel_non_activating() const {
    require_main_thread();
    return state_->panel ? state_->panel.keelNonActivating : state_->panel_non_activating;
}

bool MacOsNativeHost::panel_can_become_key_window() const {
    require_main_thread();
    return state_->panel && [state_->panel canBecomeKeyWindow];
}

void MacOsNativeHost::show_panel() {
    require_main_thread();
    create_panel();
    // orderFrontRegardless displays without activating the process or asking
    // the window server for key status.
    [state_->panel orderFrontRegardless];
}

void MacOsNativeHost::hide_panel() {
    require_main_thread();
    if (state_->panel) [state_->panel orderOut:nil];
}

bool MacOsNativeHost::panel_visible() const {
    require_main_thread();
    return state_->panel && state_->panel.visible;
}

void MacOsNativeHost::present_confirmation(std::string prompt,
                                           std::function<void(bool)> resolution) {
    require_main_thread();
    @autoreleasepool {
        if (!state_->confirmation_panel) {
            constexpr CGFloat width = 440;
            constexpr CGFloat height = 168;
            NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable;
            if (state_->options.non_activating_panel) {
                style |= NSWindowStyleMaskNonactivatingPanel;
            }
            KeelPanel* panel = [[KeelPanel alloc]
                initWithContentRect:NSMakeRect(0, 0, width, height)
                          styleMask:style
                            backing:NSBackingStoreBuffered
                              defer:NO];
            panel.keelNonActivating = state_->options.non_activating_panel;
            panel.title = @"Keel agent confirmation";
            panel.level = NSFloatingWindowLevel;
            panel.hidesOnDeactivate = NO;
            panel.releasedWhenClosed = NO;
            panel.becomesKeyOnlyIfNeeded = YES;
            panel.collectionBehavior |= NSWindowCollectionBehaviorCanJoinAllSpaces |
                                        NSWindowCollectionBehaviorIgnoresCycle |
                                        NSWindowCollectionBehaviorTransient;

            NSView* content = [[KeelFlippedView alloc] initWithFrame:NSMakeRect(0, 0, width, height)];
            NSTextField* label = [NSTextField labelWithString:@""];
            label.frame = NSMakeRect(20, 86, width - 40, 54);
            label.lineBreakMode = NSLineBreakByWordWrapping;
            label.maximumNumberOfLines = 3;
            label.accessibilityElement = YES;
            label.accessibilityRole = NSAccessibilityStaticTextRole;
            label.accessibilityLabel = @"Agent confirmation prompt";
            [content addSubview:label];

            KeelConfirmationTarget* target = [[KeelConfirmationTarget alloc] init];
            NSButton* deny = [NSButton buttonWithTitle:@"Deny" target:target action:@selector(deny:)];
            deny.frame = NSMakeRect(width - 200, 30, 80, 32);
            deny.refusesFirstResponder = YES;
            deny.keyEquivalent = @"";
            [content addSubview:deny];
            NSButton* allow = [NSButton buttonWithTitle:@"Allow" target:target action:@selector(approve:)];
            allow.frame = NSMakeRect(width - 108, 30, 88, 32);
            allow.refusesFirstResponder = YES;
            allow.keyEquivalent = @"";
            [content addSubview:allow];

            panel.contentView = content;
            panel.initialFirstResponder = nil;
            state_->confirmation_panel = panel;
            state_->confirmation_target = target;
        }

        if (state_->confirmation_target.resolution) {
            [state_->confirmation_target deny:nil];
        }
        state_->confirmation_text = std::move(prompt);
        NSTextField* label = (NSTextField*)state_->confirmation_panel.contentView.subviews.firstObject;
        label.stringValue = copy_string(state_->confirmation_text);
        state_->confirmation_resolution = std::move(resolution);
        __weak KeelPanel* panel = state_->confirmation_panel;
        KeelConfirmationTarget* target = state_->confirmation_target;
        target.resolution = ^(BOOL approved) {
            auto completion = std::move(state_->confirmation_resolution);
            state_->confirmation_resolution = {};
            state_->confirmation_text.clear();
            [panel orderOut:nil];
            if (completion) completion(approved == YES);
        };
        [state_->confirmation_panel orderFrontRegardless];
    }
}

void MacOsNativeHost::resolve_confirmation(bool approved) {
    require_main_thread();
    if (!state_->confirmation_target) return;
    if (approved) [state_->confirmation_target approve:nil];
    else [state_->confirmation_target deny:nil];
}

void MacOsNativeHost::dismiss_confirmation() {
    resolve_confirmation(false);
}

bool MacOsNativeHost::confirmation_visible() const {
    require_main_thread();
    return state_->confirmation_panel && state_->confirmation_panel.visible;
}

std::string MacOsNativeHost::confirmation_prompt() const {
    require_main_thread();
    return state_->confirmation_text;
}

void* MacOsNativeHost::native_confirmation_panel() const {
    require_main_thread();
    return (__bridge void*)state_->confirmation_panel;
}

bool MacOsNativeHost::confirmation_can_become_key_window() const {
    require_main_thread();
    return state_->confirmation_panel && [state_->confirmation_panel canBecomeKeyWindow];
}

void MacOsNativeHost::apply(ui::MountBatch batch) {
    require_main_thread();
    state_->flush_deferred_text();
    @autoreleasepool {
        const LayerTransaction transaction;
        std::unordered_set<NodeId> resized_scrolls;
        const auto note_scroll = [&](NodeId id) {
            if (state_->get(id).scroll) resized_scrolls.insert(id);
        };
        using enum ui::MountOpcode;
        for (uint32_t i = 0; i < batch.size(); ++i) {
            const auto op = batch.op(i);
            const auto opcode = static_cast<ui::MountOpcode>(op.opcode);
            const auto id = op.node_id;
            if (opcode == CreateNode) {
                state_->create(id, op.payload.create, batch);
                note_scroll(op.payload.create.placement.parent);
                continue;
            }
            auto& node = state_->nodes.at(id);
            switch (opcode) {
            case CreateNode: break;
            case RemoveNode:
                note_scroll(node.parent);
                state_->remove(id);
                break;
            case MoveNode:
                if (node.parent != op.payload.move.parent) {
                    throw std::invalid_argument("MountBatch move must stay in the same parent");
                }
                state_->place(id, node, state_->get(node.parent), op.payload.move.before);
                break;
            case SetComposite:
                if (node.set_target(op.payload.composite)) state_->animating.insert(id);
                else state_->animating.erase(id);
                break;
            case SetPaint:
                node.set_paint(op.payload.paint);
                break;
            case SetBounds:
                node.set_bounds(op.payload.bounds);
                note_scroll(id);
                note_scroll(node.parent);
                break;
            case SetText: {
                const auto text = copy_string(batch.string(op.payload.text.text));
                if (state_->is_editing(id)) {
                    state_->deferred_text[id] = {
                        utf8(text), op.payload.text.font_token, op.payload.text.font_size};
                } else {
                    node.set_text(text, op.payload.text);
                }
                break;
            }
            case SetRepaintLayer:
                node.set_repaint_boundary(op.payload.repaint_layer != 0);
                break;
            default:
                throw std::invalid_argument("unknown MountBatch opcode");
            }
        }
        for (NodeId id : resized_scrolls) {
            if (state_->nodes.contains(id)) state_->sync_scroll_document(id);
        }
    }
}

void MacOsNativeHost::set_spring(NodeId id, std::optional<Spring> spring) {
    require_main_thread();
    auto& node = state_->nodes.at(id);
    if (spring && (!std::isfinite(spring->angular_frequency) || spring->angular_frequency <= 0)) {
        throw std::invalid_argument("invalid UI spring frequency");
    }
    node.spring_frequency = spring ? spring->angular_frequency : 0;
    if (!spring && state_->animating.erase(id)) {
        const LayerTransaction transaction;
        node.displacement = {};
        node.velocity = {};
        node.apply_transform();
    }
}

bool MacOsNativeHost::step_animations(double dt_sec) {
    require_main_thread();
    if (!std::isfinite(dt_sec) || dt_sec < 0) throw std::invalid_argument("invalid UI spring timestep");
    if (dt_sec == 0 || state_->animating.empty()) return !state_->animating.empty();
    const LayerTransaction transaction;
    for (auto it = state_->animating.begin(); it != state_->animating.end();) {
        auto& node = state_->nodes.at(*it);
        const double omega = node.spring_frequency;
        const double decay = std::exp(-omega * dt_sec);
        bool at_rest = true;
        for (size_t i = 0; i < std::size(spring_fields); ++i) {
            auto& distance = node.displacement[i];
            auto& velocity = node.velocity[i];
            const double slope = velocity + omega * distance;
            // Closed-form solution for a critically damped spring.
            distance = decay * distance + (decay * dt_sec) * slope;
            velocity = decay * velocity - (decay * dt_sec) * omega * slope;
            at_rest &= std::abs(distance) < 0.0001 && std::abs(velocity) < 0.001;
        }
        if (at_rest) {
            node.displacement = {};
            node.velocity = {};
            it = state_->animating.erase(it);
        } else {
            ++it;
        }
        node.apply_transform();
    }
    return !state_->animating.empty();
}

void* MacOsNativeHost::native_view() const {
    require_main_thread();
    return (__bridge void*)state_->root.view;
}

void* MacOsNativeHost::native_view_of(NodeId id) const {
    require_main_thread();
    return (__bridge void*)state_->nodes.at(id).view;
}

size_t MacOsNativeHost::node_count() const {
    require_main_thread();
    return state_->nodes.size();
}

ui::Rect MacOsNativeHost::bounds_of(NodeId id) const {
    NSView* view = (__bridge NSView*)native_view_of(id);
    const auto r = view.frame;
    return {static_cast<float>(r.origin.x), static_cast<float>(r.origin.y),
            static_cast<float>(r.size.width), static_cast<float>(r.size.height)};
}

std::string MacOsNativeHost::text_of(NodeId id) const {
    require_main_thread();
    const auto& node = state_->nodes.at(id);
    return utf8(node.field ? node.field.stringValue : node.text);
}

bool MacOsNativeHost::layer_backed(NodeId id) const {
    NSView* view = (__bridge NSView*)native_view_of(id);
    return view.layer != nil;
}

std::string MacOsNativeHost::accessibility_role_of(NodeId id) const {
    NSView* view = (__bridge NSView*)native_view_of(id);
    return view.isAccessibilityElement ? utf8(view.accessibilityRole) : std::string{};
}

bool MacOsNativeHost::has_visual_effect_backdrop(NodeId id) const {
    require_main_thread();
    const auto& node = state_->nodes.at(id);
    return node.backdrop && node.backdrop.superview == node.view;
}

std::string MacOsNativeHost::accessibility_tree_json() const {
    require_main_thread();
    const auto encode_node = [&](NodeId id, auto&& self) -> std::string {
        const auto& node = state_->nodes.at(id);
        const auto frame = node.view.frame;
        std::string children;
        for (const NodeId child : node.children) {
            if (!children.empty()) children += ',';
            children += self(child, self);
        }
        std::string out = "{\"node_id\":" + std::to_string(id);
        out += ",\"role\":" + json_quote(node.view.isAccessibilityElement
                                             ? utf8(node.view.accessibilityRole)
                                             : std::string{});
        out += ",\"label\":" + json_quote(utf8(node.view.accessibilityLabel ?: @""));
        out += ",\"bounds\":{";
        out += "\"x\":" + std::to_string(frame.origin.x);
        out += ",\"y\":" + std::to_string(frame.origin.y);
        out += ",\"w\":" + std::to_string(frame.size.width);
        out += ",\"h\":" + std::to_string(frame.size.height);
        out += "},\"children\":[" + children + "]}";
        return out;
    };

    std::string children;
    for (const NodeId child : state_->root.children) {
        if (!children.empty()) children += ',';
        children += encode_node(child, encode_node);
    }
    return "{\"role\":\"AXGroup\",\"label\":\"\",\"children\":[" + children + "]}";
}

ui::ShapedText MacOsNativeHost::measure_text(std::string_view text, uint32_t font_token,
                                             float font_size, float width) {
    if (text.empty()) return {};
    @autoreleasepool {
        NSString* string = copy_string(text);
        CTFontRef font = create_font(font_token, font_size);
        NSDictionary* attributes = @{(__bridge NSString*)kCTFontAttributeName : (__bridge id)font};
        const auto empty_height = CTFontGetAscent(font) + CTFontGetDescent(font) + CTFontGetLeading(font);
        CFRelease(font);

        ui::ShapedText result{};
        const auto add_line = [&](CTLineRef line, bool wrapped) {
            CGFloat ascent, descent, leading;
            double advance = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
            // CoreText includes the space consumed at a soft break in the advance.
            if (wrapped) advance -= CTLineGetTrailingWhitespaceWidth(line);
            result.w = std::max(result.w, static_cast<float>(advance));
            result.h += static_cast<float>(ascent + descent + leading);
            ++result.lines;
            CFRelease(line);
        };
        for (NSUInteger start = 0, end = 0; start < string.length; start = end) {
            NSUInteger contents_end;
            [string getLineStart:nullptr end:&end contentsEnd:&contents_end forRange:NSMakeRange(start, 0)];
            NSString* paragraph = [string substringWithRange:NSMakeRange(start, contents_end - start)];
            if (paragraph.length == 0) {
                result.h += static_cast<float>(empty_height);
                ++result.lines;
            } else {
                NSAttributedString* attributed = [[NSAttributedString alloc] initWithString:paragraph
                                                                               attributes:attributes];
                auto chars = (__bridge CFAttributedStringRef)attributed;
                if (!std::isfinite(width)) {
                    add_line(CTLineCreateWithAttributedString(chars), false);
                } else {
                    CTTypesetterRef typesetter = CTTypesetterCreateWithAttributedString(chars);
                    const auto length = static_cast<CFIndex>(paragraph.length);
                    for (CFIndex pos = 0; pos < length;) {
                        auto count = CTTypesetterSuggestLineBreak(typesetter, pos, std::max(0.0f, width));
                        if (count == 0) {
                            count = [paragraph rangeOfComposedCharacterSequenceAtIndex:pos].length;
                        }
                        add_line(CTTypesetterCreateLine(typesetter, CFRangeMake(pos, count)),
                                 pos + count < length);
                        pos += count;
                    }
                    CFRelease(typesetter);
                }
            }
            if (end == string.length && end != contents_end) {
                result.h += static_cast<float>(empty_height);
                ++result.lines;
            }
        }
        return result;
    }
}

} // namespace keel::ui_host
