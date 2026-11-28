#include "keel/ui_host/macos_host.hpp"

#include "keel/common/json.hpp"
#include "keel/ui/paint_color.hpp"
#include "../../ui/prepared_text_coretext.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreText/CoreText.h>
#import <QuartzCore/QuartzCore.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <ranges>
#include <set>
#include <unordered_map>
#include <unordered_set>

@interface KeelFlippedView : NSView
@end
@implementation KeelFlippedView
- (BOOL)isFlipped { return YES; }
@end

@interface KeelPreparedLabel : NSTextField {
@public
    keel::ui::PreparedTextHandle prepared;
    NSPoint textOrigin;
}
@end
@implementation KeelPreparedLabel
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    if (!prepared || prepared->format != keel::ui::PreparedTextFormat::CoreText ||
        !prepared->platform_runs) return;
    const auto& lines = *static_cast<const keel::ui::CoreTextLines*>(prepared->platform_runs.get());
    CGContextRef context = NSGraphicsContext.currentContext.CGContext;
    CGContextSaveGState(context);
    CGContextClipToRect(context, NSRectToCGRect(self.bounds));
    CGContextTranslateCTM(context, textOrigin.x, textOrigin.y);
    CGContextScaleCTM(context, 1, -1);
    CGContextSetTextMatrix(context, CGAffineTransformIdentity);
    CGContextSetFillColorWithColor(context, (self.textColor ?: NSColor.labelColor).CGColor);
    for (const auto& line : lines) {
        CGContextSetTextPosition(context, 0, -line.baseline);
        CTLineDraw(static_cast<CTLineRef>(line.line.get()), context);
    }
    CGContextRestoreGState(context);
}
@end

@interface KeelGpuSurfaceView : KeelFlippedView
@end
@implementation KeelGpuSurfaceView
- (NSView*)hitTest:(NSPoint)point {
    (void)point;
    return nil;
}
@end

@interface KeelDisplayTarget : NSObject
@property (nonatomic, copy) void (^tick)(void);
- (void)displayTick:(id)sender;
@end
@implementation KeelDisplayTarget
- (void)displayTick:(id)sender {
    (void)sender;
    if (self.tick) self.tick();
}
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
    case Role::Menu: return NSAccessibilityMenuRole;
    case Role::MenuItem: return NSAccessibilityMenuItemRole;
    case Role::TabList: return NSAccessibilityTabGroupRole;
    case Role::Tab: return NSAccessibilityRadioButtonRole;
    case Role::TabPanel: return NSAccessibilityGroupRole;
    case Role::Tree: return NSAccessibilityOutlineRole;
    case Role::TreeItem:
    case Role::Row: return NSAccessibilityRowRole;
    case Role::Table: return NSAccessibilityTableRole;
    case Role::Cell: return NSAccessibilityCellRole;
    case Role::ColumnHeader: return NSAccessibilityColumnRole;
    case Role::Separator: return NSAccessibilitySplitterRole;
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
        KeelPreparedLabel* label = [[KeelPreparedLabel alloc] initWithFrame:NSZeroRect];
        label.bordered = NO;
        label.bezeled = NO;
        label.drawsBackground = NO;
        label.editable = NO;
        label.selectable = NO;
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

struct MacGpuSurface final : ui::GpuSurface {
    explicit MacGpuSurface(IOSurfaceRef surface) : surface(surface) {
        CFRetain(surface);
        IOSurfaceIncrementUseCount(surface);
    }
    ~MacGpuSurface() override {
        IOSurfaceDecrementUseCount(surface);
        CFRelease(surface);
    }
    IOSurfaceRef const surface;
};

struct GpuMount {
    std::shared_ptr<ui::GpuViewHost> host;
    NSView* view = nil;
    std::shared_ptr<const ui::GpuSurface> presented;

    ~GpuMount() {
        [view removeFromSuperview];
        view.layer.contents = nil;
        host->shutdown();
    }

    bool present() {
        const NSSize size = view.bounds.size;
        const auto viewport = ui::GpuViewport::from_logical(
            size.width, size.height, view.window ? view.window.backingScaleFactor : 1);
        host->resize(viewport);
        auto frame = host->take_frame();
        if (!frame) return false;
        const auto* surface = dynamic_cast<const MacGpuSurface*>(frame->surface.get());
        if (!surface || IOSurfaceGetWidth(surface->surface) != viewport.pixel_width ||
            IOSurfaceGetHeight(surface->surface) != viewport.pixel_height) return false;
        view.layer.contentsScale = viewport.scale;
        view.layer.contents = (__bridge id)surface->surface;
        presented = std::move(frame->surface);
        return true;
    }
};

struct Node {
    NSView* view = nil;
    NSScrollView* scroll = nil;
    NSTextField* field = nil;
    NSVisualEffectView* backdrop = nil;
    NSString* text = @"";
    NodeId parent = kNoNode;
    std::vector<NodeId> children;
    PrimitiveKind kind = PrimitiveKind::View;
    uint32_t text_color = 0, paint_order = 0;
    KeelMountText text_spec{};
    float legacy_width = -1;
    bool legacy_text = false;
    Role role = Role::None;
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

    void set_text(NSString* string, const KeelMountText& spec, ui::PreparedTextHandle prepared) {
        if (kind != PrimitiveKind::Text) {
            set_text(string, spec.font_token, spec.font_size);
            return;
        }
        auto* label = (KeelPreparedLabel*)field;
        label.stringValue = string;
        label->textOrigin = NSMakePoint(spec.origin_x, spec.origin_y);
        legacy_text = !prepared || prepared->format != ui::PreparedTextFormat::CoreText;
        legacy_width = -1;
        text_spec = spec;
        label->prepared = std::move(prepared);
        label.needsDisplay = YES;
    }

    void sync_legacy_text() {
        if (!legacy_text) return;
        auto* label = (KeelPreparedLabel*)field;
        const float width = std::max<CGFloat>(0, label.bounds.size.width - 2 * label.layer.borderWidth);
        if (width == legacy_width) return;
        label->prepared = ui::prepare_native_text(utf8(label.stringValue), text_spec.font_token,
            text_spec.font_size, width, text_spec.tabular_nums ? ui::FontVariantNumeric::TabularNums
                                                             : ui::FontVariantNumeric::Normal);
        legacy_width = width;
        label.needsDisplay = YES;
    }

    void set_text(NSString* string, uint32_t font_token, float font_size) {
        if (field) {
            NSFont* font = CFBridgingRelease(ui::create_coretext_font(font_token, font_size, ui::FontVariantNumeric::Normal));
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
        if (role == Role::TabPanel) view.hidden = layer.opacity == 0;
    }

    void apply_scroll() const {
        NSClipView* clip = scroll.contentView;
        const NSPoint origin = NSMakePoint(target.scroll_x, target.scroll_y);
        if (clip && !NSEqualPoints(clip.bounds.origin, origin)) {
            clip.boundsOrigin = origin;
        }
    }
};

NSTextView* active_text_editor(NSWindow* window) {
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
    ui::HatchRegistry hatches;
    std::unordered_map<NodeId, ui::Hatch<ui::AppKitView>> hatch_keys;
    std::unordered_map<NodeId, std::unique_ptr<GpuMount>> gpu_mounts;
    CADisplayLink* display_link = nil;
    NSTimer* display_timer = nil;

    void update_display_link(MacOsNativeHost* host) {
        if (gpu_mounts.empty()) {
            [display_link invalidate];
            [display_timer invalidate];
            display_link = nil;
            display_timer = nil;
        } else if (!display_link && !display_timer) {
            KeelDisplayTarget* target = [KeelDisplayTarget new];
            target.tick = ^{ host->present_gpu_frames(); };
            if (@available(macOS 14.0, *)) {
                display_link = [root.view displayLinkWithTarget:target selector:@selector(displayTick:)];
                [display_link addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
            } else {
                display_timer = [NSTimer timerWithTimeInterval:1.0 / 60 target:target
                    selector:@selector(displayTick:) userInfo:nil repeats:YES];
                [NSRunLoop.mainRunLoop addTimer:display_timer forMode:NSRunLoopCommonModes];
            }
        }
    }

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

    NSWindow* human_window() const {
        NSWindow* window = [NSApp keyWindow];
        if (window && window != confirmation_panel) return window;
        window = root.view.window;
        if (window && window != panel && window != confirmation_panel) return window;
        window = [NSApp mainWindow];
        if (window && window != confirmation_panel) return window;
        const auto has_text_responder = [](NSWindow* candidate) {
            NSResponder* responder = candidate.firstResponder;
            if ([responder isKindOfClass:NSTextView.class]) return true;
            if (![responder isKindOfClass:NSTextField.class]) return false;
            NSTextField* field = (NSTextField*)responder;
            return field.editable || field.currentEditor != nil;
        };
        for (NSWindow* candidate in [NSApp windows]) {
            if (candidate != panel && candidate != confirmation_panel &&
                has_text_responder(candidate)) return candidate;
        }
        return root.view.window == confirmation_panel ? nil : root.view.window;
    }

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

    void sync_paint_order(NodeId id) {
        const auto& parent = get(id);
        auto* ranks = [NSMapTable<NSView*, NSNumber*> strongToStrongObjectsMapTable];
        const auto count = parent.children.size();
        for (size_t index = 0; index < count; ++index) {
            const auto& node = nodes.at(parent.children[index]);
            const auto fallback = index + 1 + (node.kind == PrimitiveKind::Overlay ? count : 0);
            [ranks setObject:@(node.paint_order ? node.paint_order : fallback) forKey:node.view];
        }
        [parent.child_container() sortSubviewsUsingFunction:[](NSView* a, NSView* b, void* context) {
            auto* table = (__bridge NSMapTable<NSView*, NSNumber*>*)context;
            const auto first = [table objectForKey:a].unsignedLongLongValue;
            const auto second = [table objectForKey:b].unsignedLongLongValue;
            return first < second ? NSOrderedAscending : first > second ? NSOrderedDescending : NSOrderedSame;
        } context:(__bridge void*)ranks];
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
        node.role = role;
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
            gpu_mounts.erase(removed);
            if (auto hatch = hatch_keys.find(removed); hatch != hatch_keys.end()) {
                hatches.revoke(hatch->second);
                hatch_keys.erase(hatch);
            }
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
    state_->hatches.clear();
    state_->gpu_mounts.clear();
    state_->update_display_link(this);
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
    NSWindow* window = state_->human_window();
    if (!window) return false;
    NSResponder* responder = window.firstResponder;
    if ([responder isKindOfClass:NSTextView.class]) return YES;
    if ([responder isKindOfClass:NSTextField.class]) {
        return ((NSTextField*)responder).editable;
    }
    return active_text_editor(window) != nil;
}

bool MacOsNativeHost::has_marked_text() const {
    require_main_thread();
    NSTextView* editor = active_text_editor(state_->human_window());
    return editor != nil && editor.hasMarkedText;
}

std::optional<ui::NodeId> MacOsNativeHost::focused_editing_node() const {
    require_main_thread();
    NSWindow* window = state_->human_window();
    if (!window) return std::nullopt;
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
    NSView* host_parent = state_->root.view.superview;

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
    if (!host_parent) attach_to_view((__bridge void*)panel.contentView);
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
    if (!state_->root.view.superview) {
        attach_to_view((__bridge void*)state_->panel.contentView);
    }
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
            NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                      NSWindowStyleMaskNonactivatingPanel;
            KeelPanel* panel = [[KeelPanel alloc]
                initWithContentRect:NSMakeRect(0, 0, width, height)
                          styleMask:style
                            backing:NSBackingStoreBuffered
                              defer:NO];
            panel.keelNonActivating = YES;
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

        std::function<void(bool)> superseded;
        if (state_->confirmation_target.resolution) {
            superseded = std::move(state_->confirmation_resolution);
            state_->confirmation_resolution = {};
            state_->confirmation_target.resolution = nil;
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
        if (superseded) superseded(false);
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
        std::unordered_set<NodeId> resized_scrolls, reordered;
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
                state_->update_display_link(this);
                break;
            case MoveNode:
                if (node.parent != op.payload.move.parent) {
                    throw std::invalid_argument("MountBatch move must stay in the same parent");
                }
                state_->place(id, node, state_->get(node.parent), op.payload.move.before);
                if (node.paint_order) reordered.insert(node.parent);
                break;
            case SetComposite:
                if (node.set_target(op.payload.composite)) state_->animating.insert(id);
                else state_->animating.erase(id);
                break;
            case SetPaint:
                node.set_paint(op.payload.paint);
                break;
            case SetBounds:
                if (node.paint_order != op.payload.bounds.paint_order) {
                    node.paint_order = op.payload.bounds.paint_order;
                    reordered.insert(node.parent);
                }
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
                    node.set_text(text, op.payload.text, batch.prepared_text(op.payload.text));
                }
                break;
            }
            case SetRepaintLayer:
                node.set_repaint_boundary(op.payload.repaint_layer != 0);
                break;
            case SetName:
                node.view.accessibilityLabel = copy_string(batch.string(op.payload.name));
                break;
            default:
                throw std::invalid_argument("unknown MountBatch opcode");
            }
        }
        for (uint32_t i = 0; i < batch.size(); ++i) {
            const auto op = batch.op(i);
            if (op.opcode != KEEL_MOUNT_SET_TEXT && op.opcode != KEEL_MOUNT_SET_BOUNDS) continue;
            if (const auto found = state_->nodes.find(op.node_id); found != state_->nodes.end())
                found->second.sync_legacy_text();
        }
        for (NodeId id : reordered) {
            if (id == kNoNode || state_->nodes.contains(id)) state_->sync_paint_order(id);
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

std::shared_ptr<const ui::GpuSurface> macos_gpu_surface(IOSurfaceRef surface) {
    return surface ? std::make_shared<MacGpuSurface>(surface) : nullptr;
}

NSView* appkit_view(ui::HatchView<ui::AppKitView> view) noexcept {
    return (__bridge NSView*)reinterpret_cast<void*>(view.raw());
}

ui::Hatch<ui::AppKitView> MacOsNativeHost::hatch(NodeId id) {
    require_main_thread();
    const auto& node = state_->get(id);
    auto& key = state_->hatch_keys[id];
    if (!key.key()) key = state_->hatches.publish<ui::AppKitView>(
        reinterpret_cast<uintptr_t>((__bridge void*)node.view));
    return key;
}

void MacOsNativeHost::set_gpu_view(NodeId id, std::shared_ptr<ui::GpuViewHost> host) {
    require_main_thread();
    auto& node = state_->get(id);
    const auto existing = state_->gpu_mounts.find(id);
    if (existing != state_->gpu_mounts.end() && existing->second->host == host) return;
    if (host && std::ranges::any_of(state_->gpu_mounts, [&](const auto& entry) {
        return entry.second->host == host;
    })) throw std::invalid_argument("GpuViewHost is already mounted");
    state_->gpu_mounts.erase(id);
    if (host) {
        const LayerTransaction transaction;
        auto mount = std::make_unique<GpuMount>();
        mount->host = std::move(host);
        mount->view = [[KeelGpuSurfaceView alloc] initWithFrame:node.view.bounds];
        mount->view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        CALayer* layer = [CALayer layer];
        layer.masksToBounds = YES;
        layer.cornerRadius = node.view.layer.cornerRadius;
        mount->view.layer = layer;
        mount->view.wantsLayer = YES;
        [node.view addSubview:mount->view positioned:node.backdrop ? NSWindowAbove : NSWindowBelow
                   relativeTo:node.backdrop];
        mount->present();
        state_->gpu_mounts.emplace(id, std::move(mount));
    }
    state_->update_display_link(this);
}

size_t MacOsNativeHost::present_gpu_frames() {
    require_main_thread();
    if (state_->gpu_mounts.empty()) return 0;
    const LayerTransaction transaction;
    size_t presented = 0;
    for (auto& [id, mount] : state_->gpu_mounts) {
        mount->view.layer.cornerRadius = state_->get(id).view.layer.cornerRadius;
        presented += mount->present();
    }
    return presented;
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
    return ui::prepare_native_text(text, font_token, font_size, width)->bounds;
}

namespace {

using common::Json;
using view_backend::AgentDomainKind;
using view_backend::AgentItem;
using view_backend::AgentNodeDescriptor;
using view_backend::AgentPolicy;
using view_backend::CodecId;
using view_backend::Literal;

using JsonFields = std::vector<std::pair<std::string, std::string>>;

std::string object_json(const JsonFields& fields) {
    std::string out = "{";
    for (const auto& [name, value] : fields) {
        if (out.size() > 1) out += ',';
        out += json_quote(name) + ':' + value;
    }
    out += '}';
    return out;
}

std::string array_json(auto&& values, auto encode) {
    std::string out = "[";
    for (const auto& value : values) {
        if (out.size() > 1) out += ',';
        out += std::invoke(encode, value);
    }
    out += ']';
    return out;
}

const char* boolean_json(bool value) {
    return value ? "true" : "false";
}

template<class T>
std::string number_json(T value) {
    char buffer[96];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    if (result.ec != std::errc{}) return "null";
    return {buffer, result.ptr};
}

std::string literal_json(const Literal& value) {
    switch (value.codec_id) {
    case CodecId::Bool: return boolean_json(value.bits != 0);
    case CodecId::I32: return std::to_string(std::bit_cast<int32_t>(uint32_t(value.bits)));
    case CodecId::I64: return json_quote(std::to_string(std::bit_cast<int64_t>(value.bits)));
    case CodecId::U32:
    case CodecId::EnumTag32: return std::to_string(uint32_t(value.bits));
    case CodecId::U64: return json_quote(std::to_string(value.bits));
    case CodecId::F32: return number_json(std::bit_cast<float>(uint32_t(value.bits)));
    case CodecId::F64: return number_json(std::bit_cast<double>(value.bits));
    case CodecId::GermanString24: return json_quote(value.text);
    case CodecId::SignalHandle8: return "null";
    }
    return "null";
}

std::string item_json(const AgentItem& item) {
    const std::string value = std::visit([](const auto& option) -> std::string {
        using T = std::decay_t<decltype(option)>;
        if constexpr (std::is_same_v<T, std::string>) return json_quote(option);
        else if constexpr (std::is_same_v<T, bool>) return boolean_json(option);
        else return std::to_string(option);
    }, item.value);
    return object_json({{"label", json_quote(item.label)}, {"value", value}});
}

std::string folded_ns(NSString* text) {
    NSString* folded = [text stringByFoldingWithOptions:
        NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch | NSWidthInsensitiveSearch
        locale:nil];
    return utf8(folded);
}

std::string folded(std::string_view text) {
    @autoreleasepool {
        return folded_ns(copy_string(text));
    }
}

bool folded_equal(std::string_view left, std::string_view right) {
    @autoreleasepool {
        NSString* a = copy_string(left);
        NSString* b = copy_string(right);
        return [a compare:b options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch |
                                      NSWidthInsensitiveSearch] == NSOrderedSame;
    }
}

bool is_word_character(unichar ch) {
    static NSCharacterSet* alphanumeric = [NSCharacterSet alphanumericCharacterSet];
    return [alphanumeric characterIsMember:ch] || ch == '_';
}

bool whole_word_contains(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return false;
    @autoreleasepool {
        NSString* text = copy_string(folded(haystack));
        NSString* match = copy_string(folded(needle));
        NSRange search = NSMakeRange(0, text.length);
        while (search.length >= match.length) {
            const NSRange found = [text rangeOfString:match options:0 range:search];
            if (found.location == NSNotFound) return false;
            const bool left = found.location == 0 ||
                !is_word_character([text characterAtIndex:found.location - 1]);
            const NSUInteger end = NSMaxRange(found);
            const bool right = end == text.length ||
                !is_word_character([text characterAtIndex:end]);
            if (left && right) return true;
            const NSUInteger next = found.location + 1;
            if (next > text.length) return false;
            search = NSMakeRange(next, text.length - next);
        }
        return false;
    }
}

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::vector<std::string_view> address_parts(std::string_view address) {
    std::vector<std::string_view> parts;
    for (auto separator = address.find('>'); separator != std::string_view::npos;
         separator = address.find('>')) {
        parts.push_back(trim(address.substr(0, separator)));
        address.remove_prefix(separator + 1);
    }
    parts.push_back(trim(address));
    return parts;
}

std::string agent_ref(MacOsAgentHandle handle) {
    return "c" + std::to_string(handle.generation);
}

std::optional<uint64_t> ref_generation(std::string_view text) {
    if (text.size() < 2 || text.front() != 'c' ||
        !std::ranges::all_of(text.substr(1), [](char ch) { return ch >= '0' && ch <= '9'; })) {
        return std::nullopt;
    }
    uint64_t generation = 0;
    const auto result = std::from_chars(text.data() + 1, text.data() + text.size(), generation);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        agent_ref({0, generation}) != text) {
        return std::nullopt;
    }
    return generation;
}

std::optional<Literal> numeric_literal(const Json& json, CodecId codec) {
    switch (codec) {
    case CodecId::I32:
        if (const auto value = json.number<int32_t>()) return Literal{codec, uint32_t(*value), {}};
        break;
    case CodecId::U32:
    case CodecId::EnumTag32:
        if (const auto value = json.number<uint32_t>()) return Literal{codec, *value, {}};
        break;
    case CodecId::F32: {
        const auto* number = std::get_if<Json::Number>(&json.value);
        if (!number) break;
        float value = 0;
        const auto result = std::from_chars(number->text.data(),
                                            number->text.data() + number->text.size(), value);
        if (result.ec == std::errc{} && result.ptr == number->text.data() + number->text.size() &&
            std::isfinite(value)) {
            return Literal{codec, std::bit_cast<uint32_t>(value), {}};
        }
        break;
    }
    case CodecId::F64: {
        const auto* number = std::get_if<Json::Number>(&json.value);
        if (!number) break;
        double value = 0;
        const auto result = std::from_chars(number->text.data(),
                                            number->text.data() + number->text.size(), value);
        if (result.ec == std::errc{} && result.ptr == number->text.data() + number->text.size() &&
            std::isfinite(value)) {
            return Literal{codec, std::bit_cast<uint64_t>(value), {}};
        }
        break;
    }
    default: break;
    }
    return std::nullopt;
}

std::optional<Literal> codec_value(const Json& json, CodecId codec) {
    if (codec == CodecId::Bool) {
        if (const auto* value = std::get_if<bool>(&json.value)) {
            return Literal{codec, *value ? 1u : 0u, {}};
        }
        return std::nullopt;
    }
    if (codec == CodecId::GermanString24) {
        if (const auto* value = std::get_if<std::string>(&json.value)) {
            return Literal{codec, 0, *value};
        }
        return std::nullopt;
    }
    if (codec == CodecId::I64 || codec == CodecId::U64) {
        const auto* text = std::get_if<std::string>(&json.value);
        if (!text) return std::nullopt;
        if (codec == CodecId::I64) {
            int64_t value = 0;
            const auto result = std::from_chars(text->data(), text->data() + text->size(), value);
            if (result.ec != std::errc{} || result.ptr != text->data() + text->size() ||
                std::to_string(value) != *text) {
                return std::nullopt;
            }
            return Literal{codec, uint64_t(value), {}};
        }
        uint64_t value = 0;
        const auto result = std::from_chars(text->data(), text->data() + text->size(), value);
        if (result.ec != std::errc{} || result.ptr != text->data() + text->size() ||
            std::to_string(value) != *text) {
            return std::nullopt;
        }
        return Literal{codec, value, {}};
    }
    return numeric_literal(json, codec);
}

std::optional<long double> numeric_value(const Literal& value) {
    switch (value.codec_id) {
    case CodecId::I32: return std::bit_cast<int32_t>(uint32_t(value.bits));
    case CodecId::I64: return std::bit_cast<int64_t>(value.bits);
    case CodecId::U32:
    case CodecId::EnumTag32: return uint32_t(value.bits);
    case CodecId::U64: return value.bits;
    case CodecId::F32: return std::bit_cast<float>(uint32_t(value.bits));
    case CodecId::F64: return std::bit_cast<double>(value.bits);
    default: return std::nullopt;
    }
}

bool item_matches(const AgentItem& item, const Literal& value) {
    return std::visit([&](const auto& option) {
        using T = std::decay_t<decltype(option)>;
        if constexpr (std::is_same_v<T, std::string>) {
            return value.codec_id == CodecId::GermanString24 && value.text == option;
        } else if constexpr (std::is_same_v<T, bool>) {
            return value.codec_id == CodecId::Bool && (value.bits != 0) == option;
        } else {
            const auto numeric = numeric_value(value);
            return numeric && *numeric == static_cast<long double>(option);
        }
    }, item.value);
}

bool in_domain(const Literal& value, const view_backend::AgentValueDomain& domain) {
    switch (domain.kind) {
    case AgentDomainKind::None:
        return value.codec_id != CodecId::EnumTag32;
    case AgentDomainKind::Bool:
        return value.codec_id == CodecId::Bool;
    case AgentDomainKind::Text:
        return value.codec_id == CodecId::GermanString24;
    case AgentDomainKind::ClosedItems:
        return std::ranges::any_of(domain.items, [&](const auto& item) {
            return item_matches(item, value);
        });
    case AgentDomainKind::Number: {
        const auto numeric = numeric_value(value);
        if (!numeric || value.codec_id == CodecId::EnumTag32) return false;
        const long double min = domain.min, max = domain.max, step = domain.step;
        if (*numeric < min || *numeric > max || step <= 0) return false;
        const long double grid = min + std::round((*numeric - min) / step) * step;
        return std::abs(*numeric - grid) <=
            std::max<long double>(step / 1000000.0L, 1e-9L);
    }
    }
    return false;
}

std::optional<CodecId> value_codec(const AgentNodeDescriptor& descriptor) {
    const auto setter = std::ranges::find(descriptor.actions, "set_value", &view_backend::AgentAction::name);
    if (setter != descriptor.actions.end() && setter->args.size() == 1) return setter->args.front();
    if (descriptor.value_domain.kind == AgentDomainKind::Bool) return CodecId::Bool;
    if (descriptor.value_domain.kind == AgentDomainKind::Text) return CodecId::GermanString24;
    return std::nullopt;
}

bool value_present(const MacOsAgentState& state) {
    if (!state.value) return false;
    if (state.value->codec_id == CodecId::GermanString24) return !state.value->text.empty();
    return true;
}

bool state_is_set(const MacOsAgentState& state) {
    return state.is_set.value_or(value_present(state));
}

struct AgentPolicyState {
    bool hidden = false;
    bool denied = false;
    std::optional<AgentPolicy> mask;
    std::string prompt;

    [[nodiscard]] std::string_view kind() const {
        if (hidden) return "Hidden";
        if (denied) return "Deny";
        if (mask == AgentPolicy::Secret) return "Secret";
        if (mask == AgentPolicy::Redact) return "Redact";
        if (!prompt.empty()) return "Confirm";
        return "Allow";
    }
};

struct AgentNode {
    MacOsAgentMount mount;
    MacOsAgentHandle handle;
    uint64_t order = 0;
    AgentPolicyState policy;
};

std::vector<std::string> disclosure_path(const AgentNode& node) {
    auto path = node.mount.descriptor.section_chain;
    const auto& label = node.mount.descriptor.label;
    if (path.empty() || path.back() != label) path.push_back(label);
    return path;
}

class DisclosureTransaction {
public:
    struct Opened {
        std::shared_ptr<AgentNode> node;
        std::function<void()> restore;
    };

    ~DisclosureTransaction() { rollback(); }

    void rollback() {
        if (retain) return;
        for (auto& item : opened | std::views::reverse) {
            try {
                if (item.restore) item.restore();
            } catch (...) {
            }
        }
        opened.clear();
    }

    std::vector<Opened> opened;
    bool retain = false;
};

bool secret_action(std::string_view action) {
    return action == "set_value" || action == "clear";
}

bool supports_action(const AgentNode& node, std::string_view action) {
    if (node.policy.hidden || node.policy.denied) return false;
    if (action.empty()) return true;
    if (node.policy.mask == AgentPolicy::Secret && !secret_action(action)) return false;
    return action == "expect" ||
        std::ranges::find(node.mount.descriptor.actions, action,
                          &view_backend::AgentAction::name) !=
            node.mount.descriptor.actions.end();
}

MacOsAgentState read_state(const AgentNode& node) {
    if (!node.mount.read) return {};
    try {
        return node.mount.read();
    } catch (...) {
        return {};
    }
}

std::string row_text(const AgentNode& node) {
    if (!node.mount.row_text) return {};
    try {
        return node.mount.row_text();
    } catch (...) {
        return {};
    }
}

std::string agent_value_json(const AgentNode& node, const MacOsAgentState& state) {
    if (node.policy.mask) return json_quote("[redacted]");
    return state.value ? literal_json(*state.value) : "null";
}

std::string agent_entry_json(const AgentNode& node, bool off_page = false) {
    const auto& descriptor = node.mount.descriptor;
    const auto state = read_state(node);
    JsonFields fields{
        {"ref", json_quote(agent_ref(node.handle))},
        {"component", json_quote(descriptor.component_kind)},
        {"label", json_quote(descriptor.label)},
    };
    if (!descriptor.section_chain.empty()) {
        fields.emplace_back("section_chain", array_json(descriptor.section_chain, json_quote));
    }
    fields.emplace_back("policy_kind", json_quote(node.policy.kind()));
    if (node.policy.mask == AgentPolicy::Secret) {
        fields.emplace_back("filled", boolean_json(value_present(state)));
    } else if (node.policy.mask == AgentPolicy::Redact) {
        fields.emplace_back("is_set", boolean_json(state_is_set(state)));
    }
    if (!node.policy.prompt.empty()) {
        fields.emplace_back("confirmation_prompt", json_quote(node.policy.prompt));
    }
    if (node.mount.output_mask) {
        const auto mask = *node.mount.output_mask;
        if (mask == AgentPolicy::Secret) fields.emplace_back("output_mask", json_quote("Secret"));
        if (mask == AgentPolicy::Redact) fields.emplace_back("output_mask", json_quote("Redact"));
    }
    if (state.value) fields.emplace_back("value", agent_value_json(node, state));
    if (state.is_open) fields.emplace_back("is_open", boolean_json(*state.is_open));
    if (state.error) {
        fields.emplace_back("error", node.policy.mask ? json_quote("[redacted]")
                                                     : json_quote(*state.error));
    }
    if (descriptor.value_domain.kind == AgentDomainKind::ClosedItems) {
        fields.emplace_back("items", array_json(descriptor.value_domain.items, item_json));
    }
    std::vector<std::string> actions;
    for (const auto& action : descriptor.actions) {
        if (supports_action(node, action.name)) actions.push_back(action.name);
    }
    fields.emplace_back("actions", array_json(actions, json_quote));
    if (off_page) fields.emplace_back("off_page", "true");
    return object_json(fields);
}

bool query_text_matches(const AgentNode& node, std::string_view text) {
    if (text.empty()) return true;
    if (whole_word_contains(node.mount.descriptor.label, text)) return true;
    if (whole_word_contains(row_text(node), text)) return true;
    return std::ranges::any_of(node.mount.descriptor.value_domain.items, [&](const auto& item) {
        return whole_word_contains(item.label, text);
    });
}

struct AgentFailure {
    std::string code;
    std::optional<size_t> index;
    JsonFields details;
};

} // namespace

struct MacOsAgentBridge::Impl {
    struct Resolved {
        std::shared_ptr<AgentNode> node;
        std::string code;
        std::vector<std::shared_ptr<AgentNode>> candidates;
    };

    MacOsNativeHost* host = nullptr;
    MacOsAgentOptions options;
    std::unordered_map<uint32_t, std::shared_ptr<AgentNode>> nodes;
    std::unordered_map<uint64_t, uint32_t> live_generations;
    std::vector<uint32_t> free_indices;
    uint32_t next_idx = 1;
    uint64_t next_generation = 1;
    uint64_t next_order = 1;
    uint64_t next_turn = 0;

    [[nodiscard]] bool is_live(MacOsAgentHandle handle) const {
        const auto found = nodes.find(handle.idx);
        return found != nodes.end() && found->second->handle == handle &&
               live_generations.contains(handle.generation);
    }

    std::shared_ptr<AgentNode> live_node(MacOsAgentHandle handle) const {
        if (!is_live(handle)) return {};
        return nodes.at(handle.idx);
    }

    AgentPolicyState policy_for(const MacOsAgentMount& mount) {
        AgentPolicyState policy;
        if (mount.parent) {
            if (const auto parent = live_node(*mount.parent)) policy = parent->policy;
        }
        const auto& descriptor = mount.descriptor;
        const auto declared = descriptor.policy_kind.value_or(
            descriptor.origin == view_backend::AgentValueOrigin::Sensitive
                ? AgentPolicy::Secret : AgentPolicy::Allow);
        if (declared == AgentPolicy::Hidden) policy.hidden = true;
        else if (declared == AgentPolicy::Deny) policy.denied = true;
        else if (declared == AgentPolicy::Secret) policy.mask = AgentPolicy::Secret;
        else if (declared == AgentPolicy::Redact && policy.mask != AgentPolicy::Secret) {
            policy.mask = AgentPolicy::Redact;
        }
        if (mount.output_mask == AgentPolicy::Secret) {
            policy.mask = AgentPolicy::Secret;
        } else if (mount.output_mask == AgentPolicy::Redact &&
                   policy.mask != AgentPolicy::Secret) {
            policy.mask = AgentPolicy::Redact;
        }
        if (!descriptor.confirmation_prompt.empty()) {
            if (policy.prompt.empty() || descriptor.confirmation_prompt == policy.prompt ||
                descriptor.confirmation_prompt.starts_with(policy.prompt + "; ")) {
                policy.prompt = descriptor.confirmation_prompt;
            } else {
                policy.prompt += "; " + descriptor.confirmation_prompt;
            }
        } else if (declared == AgentPolicy::Confirm && policy.prompt.empty()) {
            policy.prompt = "Confirm agent action";
        }
        return policy;
    }

    MacOsAgentHandle mount(MacOsAgentMount binding) {
        if (binding.descriptor.origin == view_backend::AgentValueOrigin::Sensitive &&
            binding.descriptor.policy_kind == AgentPolicy::Allow) {
            throw std::invalid_argument("E_UI_SENSITIVE_EXPOSED");
        }
        if (binding.parent && !live_node(*binding.parent)) {
            throw std::invalid_argument("stale agent parent");
        }
        const auto policy = policy_for(binding);
        const uint32_t idx = free_indices.empty() ? next_idx++ : free_indices.back();
        if (!free_indices.empty()) free_indices.pop_back();
        const MacOsAgentHandle handle{idx, next_generation++};
        auto node = std::make_shared<AgentNode>(
            AgentNode{std::move(binding), handle, next_order++, policy});
        nodes.emplace(idx, std::move(node));
        live_generations.emplace(handle.generation, idx);
        return handle;
    }

    bool unmount(MacOsAgentHandle handle) {
        if (!is_live(handle)) return false;
        std::vector<MacOsAgentHandle> retired;
        for (const auto& [_, node] : nodes) {
            if (node->handle == handle || descendant_of(*node, handle)) {
                retired.push_back(node->handle);
            }
        }
        for (const auto current : retired) {
            nodes.erase(current.idx);
            live_generations.erase(current.generation);
            free_indices.push_back(current.idx);
        }
        return true;
    }

    std::vector<std::shared_ptr<AgentNode>> ordered_nodes() const {
        std::vector<std::shared_ptr<AgentNode>> result;
        result.reserve(nodes.size());
        for (const auto& [_, node] : nodes) result.push_back(node);
        std::ranges::sort(result, {}, &AgentNode::order);
        return result;
    }

    Resolved semantic(std::string_view address, std::string_view action) const {
        Resolved result;
        std::vector<std::shared_ptr<AgentNode>> candidates;
        const auto all = ordered_nodes();
        const auto parts = address_parts(address);
        if (parts.empty()) return result;
        if (parts.size() > 1) {
            const auto& label = parts.back();
            const auto& section = parts;
            for (const auto& node : all) {
                if (node->policy.hidden) continue;
                const auto& chain = node->mount.descriptor.section_chain;
                if (chain.size() + 1 != section.size()) continue;
                bool matches = true;
                for (size_t i = 0; i < chain.size(); ++i) {
                    if (!folded_equal(chain[i], section[i])) {
                        matches = false;
                        break;
                    }
                }
                if (matches && folded_equal(node->mount.descriptor.label, label)) {
                    candidates.push_back(node);
                }
            }
        } else {
            const auto label = parts.front();
            for (const auto& node : all) {
                if (!node->policy.hidden && folded_equal(node->mount.descriptor.label, label)) {
                    candidates.push_back(node);
                }
            }
            if (candidates.empty()) {
                for (const auto& node : all) {
                    if (!node->policy.hidden && folded_equal(row_text(*node), label)) {
                        candidates.push_back(node);
                    }
                }
            }
            if (candidates.empty()) {
                for (const auto& node : all) {
                    if (!node->policy.hidden &&
                        folded_equal(node->mount.descriptor.component_kind, label)) {
                        candidates.push_back(node);
                    }
                }
            }
        }
        if (candidates.size() > 1) {
            std::vector<std::shared_ptr<AgentNode>> supported;
            for (const auto& node : candidates) {
                if (supports_action(*node, action)) supported.push_back(node);
            }
            if (!supported.empty()) candidates = std::move(supported);
        }
        if (candidates.empty()) {
            result.code = "target_not_found";
        } else if (candidates.size() > 1) {
            result.code = "ambiguous_target";
            result.candidates = std::move(candidates);
        } else {
            result.node = std::move(candidates.front());
        }
        return result;
    }

    Resolved resolve(const Json& reference, std::string_view action) const {
        if (const auto* address = std::get_if<std::string>(&reference.value)) {
            if (const auto generation = ref_generation(*address)) {
                const auto found = live_generations.find(*generation);
                if (found == live_generations.end()) return {.code = "stale_ref"};
                const auto node = live_node({found->second, *generation});
                if (!node) return {.code = "stale_ref"};
                return {.node = node};
            }
            if (address->starts_with("d:")) return {.code = "stale_ref"};
            if (trim(*address).empty()) return {.code = "target_not_found"};
            return semantic(*address, action);
        }
        if (const auto* object = std::get_if<Json::Object>(&reference.value)) {
            (void)object;
            const auto idx = reference.at("idx").number<uint32_t>();
            const auto generation = reference.at("generation").number<uint64_t>();
            if (!idx || !generation || *generation == 0) return {.code = "stale_ref"};
            const auto node = live_node({*idx, *generation});
            if (!node) return {.code = "stale_ref"};
            return {.node = node};
        }
        return {.code = "stale_ref"};
    }

    bool descendant_of(const AgentNode& node, MacOsAgentHandle ancestor) const {
        auto parent = node.mount.parent;
        for (size_t depth = 0; parent && depth < 1024; ++depth) {
            if (*parent == ancestor) return true;
            const auto found = live_node(*parent);
            if (!found) break;
            parent = found->mount.parent;
        }
        return false;
    }

    std::vector<std::shared_ptr<AgentNode>> ancestors(const AgentNode& node) const {
        std::vector<std::shared_ptr<AgentNode>> result;
        auto parent = node.mount.parent;
        for (size_t depth = 0; parent && depth < 1024; ++depth) {
            auto current = live_node(*parent);
            if (!current) break;
            parent = current->mount.parent;
            result.push_back(std::move(current));
        }
        std::ranges::reverse(result);
        return result;
    }

    bool has_closed_disclosure(const AgentNode& node) const {
        return std::ranges::any_of(ancestors(node), [](const auto& parent) {
            return read_state(*parent).is_open == false;
        });
    }

    MacOsAgentDecision request_reveal_approval(const AgentNode& node,
                                               const MacOsAgentInvocation& invocation) {
        MacOsAgentDecision decision = MacOsAgentDecision::Deny;
        if (options.confirm) {
            try {
                decision = options.confirm(node.policy.prompt, invocation);
            } catch (...) {
                decision = MacOsAgentDecision::Deny;
            }
        } else if (host && options.present_non_activating_prompt) {
            const std::string prompt = node.policy.prompt.empty()
                ? "Allow agent to reveal " + node.mount.descriptor.label + "?"
                : node.policy.prompt;
            host->present_confirmation(prompt);
        }
        return decision;
    }

    std::optional<AgentFailure> reveal_ancestors(size_t index,
                                                 const std::shared_ptr<AgentNode>& target,
                                                 DisclosureTransaction& changes,
                                                 uint64_t turn) {
        const auto path = ancestors(*target);
        const bool closed = std::ranges::any_of(path, [](const auto& parent) {
            return read_state(*parent).is_open == false;
        });
        if (!closed) return std::nullopt;

        for (const auto& parent : path) {
            if (!is_live(parent->handle)) {
                return AgentFailure{"target_not_found", index, {}};
            }
            if (read_state(*parent).is_open != false) continue;
            if (parent->policy.denied) {
                return AgentFailure{"policy_denied", index, {}};
            }
            if (!(parent->mount.descriptor.agent_flags & view_backend::FLAG_REVEALS_CHILDREN) ||
                !parent->mount.disclose) {
                return AgentFailure{"target_not_found", index, {}};
            }
            if (changes.opened.size() >= 24) {
                return AgentFailure{"reveal_limit", index, {}};
            }

            MacOsAgentInvocation invocation{
                parent->handle, index, "reveal", {}, turn, true};
            const auto decision = request_reveal_approval(*parent, invocation);
            if (decision == MacOsAgentDecision::Deny) {
                return AgentFailure{"approval_denied", index, {}};
            }
            if (decision == MacOsAgentDecision::Cancel) {
                return AgentFailure{"cancelled", index, {}};
            }
            if (!is_live(parent->handle)) {
                return AgentFailure{"stale_ref", index, {}};
            }

            std::function<void()> restore;
            try {
                restore = parent->mount.disclose(invocation);
            } catch (...) {
                return AgentFailure{"validation_failed", index, {}};
            }
            if (!restore) {
                return AgentFailure{"validation_failed", index, {}};
            }
            changes.opened.push_back({parent, std::move(restore)});
            if (!is_live(target->handle)) {
                return AgentFailure{"stale_ref", index, {}};
            }
            if (read_state(*parent).is_open != true) {
                return AgentFailure{"validation_failed", index, {}};
            }
        }
        return std::nullopt;
    }

    std::string values_json(const std::map<uint64_t, std::string>& values) const {
        JsonFields fields;
        for (const auto& [generation, value] : values) {
            const auto found = live_generations.find(generation);
            if (found == live_generations.end()) continue;
            fields.emplace_back(agent_ref({found->second, generation}), value);
        }
        return object_json(fields);
    }

    std::string receipt(uint64_t turn, const std::vector<std::string>& steps,
                        const std::map<uint64_t, std::string>& values,
                        const std::optional<AgentFailure>& failure = std::nullopt,
                        const std::vector<std::string>& reveals = {}) const {
        JsonFields fields{
            {"turn_id", std::to_string(turn)},
            {"ok", boolean_json(!failure)},
            {"steps", "[" + [&] {
                std::string joined;
                for (const auto& step : steps) {
                    if (!joined.empty()) joined += ',';
                    joined += step;
                }
                return joined;
            }() + "]"},
            {"reveals", array_json(reveals, [](const std::string& reveal) {
                return reveal;
            })},
            {"values", values_json(values)},
        };
        if (failure) {
            JsonFields failed{
                {"index", failure->index ? std::to_string(*failure->index) : "null"},
                {"code", json_quote(failure->code)},
            };
            failed.insert(failed.end(), failure->details.begin(), failure->details.end());
            fields.emplace_back("failed_step", object_json(failed));
        }
        return object_json(fields);
    }

    std::string step_json(size_t index, const AgentNode& node,
                          std::string_view action, bool committed) const {
        return object_json({
            {"index", std::to_string(index)},
            {"ref", json_quote(agent_ref(node.handle))},
            {"action", json_quote(action)},
            {"committed", boolean_json(committed)},
        });
    }

    void record_value(std::map<uint64_t, std::string>& values, const AgentNode& node) const {
        if (node.policy.mask) {
            values[node.handle.generation] = json_quote("[redacted]");
            return;
        }
        const auto state = read_state(node);
        if (state.value) values[node.handle.generation] = literal_json(*state.value);
    }

    std::string snapshot() {
        const auto ordered = ordered_nodes();
        std::vector<std::string> entries;
        size_t omitted = 0;
        for (const auto& node : ordered) {
            if (node->policy.hidden) continue;
            if (entries.size() < 100) entries.push_back(agent_entry_json(*node));
            else ++omitted;
        }
        if (omitted) {
            entries.push_back(object_json({
                {"ref", json_quote("more")},
                {"component", json_quote("more")},
                {"more", std::to_string(omitted)},
            }));
        }
        return "[" + [&] {
            std::string joined;
            for (const auto& entry : entries) {
                if (!joined.empty()) joined += ',';
                joined += entry;
            }
            return joined;
        }() + "]";
    }

    static std::string query_failure(std::string_view code) {
        return object_json({{"ok", "false"}, {"code", json_quote(code)}});
    }

    std::string query(std::string_view request) {
        Json json;
        try {
            json = common::JsonReader(request).read();
        } catch (...) {
            return query_failure("invalid_structure");
        }
        if (!std::holds_alternative<Json::Object>(json.value)) {
            return query_failure("invalid_structure");
        }
        const auto text = json.at("text");
        if (!std::holds_alternative<std::monostate>(text.value) &&
            !std::holds_alternative<std::string>(text.value)) {
            return query_failure("invalid_structure");
        }
        size_t from = 0;
        if (!std::holds_alternative<std::monostate>(json.at("from").value)) {
            const auto value = json.at("from").number<size_t>();
            if (!value) return query_failure("invalid_structure");
            from = *value;
        }
        std::optional<MacOsAgentHandle> within_handle;
        if (!std::holds_alternative<std::monostate>(json.at("within").value)) {
            const auto resolved = resolve(json.at("within"), "");
            if (!resolved.node) return query_failure(resolved.code.empty() ? "target_not_found" : resolved.code);
            within_handle = resolved.node->handle;
        }
        const std::string query_text = text.text();
        const std::string kind = json.at("kind").text();
        std::vector<std::shared_ptr<AgentNode>> matches;
        for (const auto& node : ordered_nodes()) {
            if (node->policy.hidden) continue;
            if (within_handle && !descendant_of(*node, *within_handle)) continue;
            if (!kind.empty() && !folded_equal(node->mount.descriptor.component_kind, kind)) continue;
            if (!query_text.empty() && !query_text_matches(*node, query_text)) continue;
            matches.push_back(node);
        }
        constexpr size_t limit = 50;
        std::vector<std::string> entries;
        for (size_t i = from; i < matches.size() && entries.size() < limit; ++i) {
            entries.push_back(agent_entry_json(*matches[i], i >= 50));
        }
        JsonFields fields{{"entries", "[" + [&] {
            std::string joined;
            for (const auto& entry : entries) {
                if (!joined.empty()) joined += ',';
                joined += entry;
            }
            return joined;
        }() + "]"}};
        if (from + entries.size() < matches.size()) {
            fields.emplace_back("from", std::to_string(from + entries.size()));
        }
        return object_json(fields);
    }

    std::string act(std::string_view request) {
        const uint64_t turn = ++next_turn;
        Json json;
        try {
            json = common::JsonReader(request).read();
        } catch (...) {
            return receipt(turn, {}, {}, AgentFailure{
                .code = "invalid_structure",
                .index = std::nullopt,
            });
        }
        const auto* steps = std::get_if<Json::Array>(&json.at("steps").value);
        if (!std::holds_alternative<Json::Object>(json.value) || !steps) {
            return receipt(turn, {}, {}, AgentFailure{
                .code = "invalid_structure",
                .index = std::nullopt,
            });
        }

        struct Prepared {
            std::shared_ptr<AgentNode> node;
            std::string action;
            bool expects = false;
            std::vector<Literal> args;
        };

        std::vector<Prepared> prepared;
        prepared.reserve(steps->size());
        for (size_t index = 0; index < steps->size(); ++index) {
            const auto& step = (*steps)[index];
            if (!std::holds_alternative<Json::Object>(step.value)) {
                return receipt(turn, {}, {}, AgentFailure{"invalid_structure", index, {}});
            }
            const auto action = step.at("action").text();
            const auto* raw_args = std::get_if<Json::Array>(&step.at("args").value);
            const auto reference = step.at("ref");
            if (action.empty() || !raw_args ||
                !(std::holds_alternative<std::string>(reference.value) ||
                  std::holds_alternative<Json::Object>(reference.value))) {
                return receipt(turn, {}, {}, AgentFailure{"invalid_structure", index, {}});
            }
            auto resolved = resolve(reference, action);
            if (!resolved.node) {
                AgentFailure failure{resolved.code, index, {}};
                if (!resolved.candidates.empty()) {
                    failure.details.emplace_back("candidates", array_json(
                        resolved.candidates, [](const auto& node) {
                            return object_json({
                                {"ref", json_quote(agent_ref(node->handle))},
                                {"label", json_quote(node->mount.descriptor.label)},
                                {"row", json_quote(row_text(*node))},
                            });
                        }));
                }
                return receipt(turn, {}, {}, failure);
            }
            const auto& node = resolved.node;
            if (node->policy.hidden) {
                return receipt(turn, {}, {}, AgentFailure{"target_not_found", index, {}});
            }

            Prepared current{node, action, action == "expect", {}};
            if (node->policy.denied ||
                (node->policy.mask == AgentPolicy::Secret &&
                 (current.expects || !secret_action(action)))) {
                return receipt(turn, {}, {}, AgentFailure{"policy_denied", index, {}});
            }

            const auto invalid = [&](std::optional<CodecId> codec,
                                     const view_backend::AgentValueDomain* domain) {
                JsonFields details;
                if (codec) {
                    details.emplace_back("expected_args", array_json(
                        std::span<const CodecId>(&*codec, 1),
                        [](CodecId value) {
                            return std::to_string(static_cast<uint16_t>(value));
                        }));
                }
                if (domain && domain->kind == AgentDomainKind::ClosedItems) {
                    details.emplace_back("allowed_values", array_json(
                        domain->items, item_json));
                }
                return receipt(turn, {}, {},
                               AgentFailure{"invalid_structure", index, std::move(details)});
            };

            if (current.expects) {
                if (node->policy.mask == AgentPolicy::Redact) {
                    if (raw_args->size() != 1 ||
                        !std::holds_alternative<std::string>((*raw_args)[0].value)) {
                        return invalid(CodecId::GermanString24, nullptr);
                    }
                    current.args.push_back(Literal{
                        CodecId::GermanString24, 0, (*raw_args)[0].text()});
                } else {
                    const auto codec = value_codec(node->mount.descriptor);
                    if (!codec || raw_args->size() != 1) return invalid(codec, nullptr);
                    auto value = codec_value((*raw_args)[0], *codec);
                    if (!value) return invalid(codec, nullptr);
                    current.args.push_back(std::move(*value));
                }
            } else {
                const auto& actions = node->mount.descriptor.actions;
                const auto action_it = std::ranges::find(actions, action,
                                                         &view_backend::AgentAction::name);
                if (action_it == actions.end()) {
                    return receipt(turn, {}, {},
                                   AgentFailure{"invalid_structure", index, {}});
                }
                if (raw_args->size() != action_it->args.size()) {
                    return receipt(turn, {}, {}, AgentFailure{
                        .code = "invalid_structure",
                        .index = index,
                        .details = {{"expected_args", array_json(
                            action_it->args, [](CodecId codec) {
                                return std::to_string(static_cast<uint16_t>(codec));
                            })}},
                    });
                }
                for (size_t arg = 0; arg < raw_args->size(); ++arg) {
                    auto value = codec_value((*raw_args)[arg], action_it->args[arg]);
                    if (!value) {
                        JsonFields details{{"expected_args", array_json(
                            action_it->args, [](CodecId codec) {
                                return std::to_string(static_cast<uint16_t>(codec));
                            })}};
                        return receipt(turn, {}, {},
                                       AgentFailure{"invalid_structure", index, std::move(details)});
                    }
                    if (arg == 0 && action_it->args.size() == 1 &&
                        node->mount.descriptor.value_domain.kind != AgentDomainKind::None &&
                        !in_domain(*value, node->mount.descriptor.value_domain)) {
                        JsonFields details;
                        if (node->mount.descriptor.value_domain.kind ==
                            AgentDomainKind::ClosedItems) {
                            details.emplace_back("allowed_values", array_json(
                                node->mount.descriptor.value_domain.items, item_json));
                        } else if (node->mount.descriptor.value_domain.kind ==
                                   AgentDomainKind::Number) {
                            const auto& domain = node->mount.descriptor.value_domain;
                            details.emplace_back("expected_range", object_json({
                                {"min", number_json(domain.min)},
                                {"max", number_json(domain.max)},
                                {"step", number_json(domain.step)},
                            }));
                        }
                        return receipt(turn, {}, {},
                                       AgentFailure{"invalid_structure", index, std::move(details)});
                    }
                    current.args.push_back(std::move(*value));
                }
            }
            prepared.push_back(std::move(current));
        }

        std::vector<std::string> step_entries;
        std::map<uint64_t, std::string> values;
        std::vector<std::string> reveal_entries;
        const auto fail = [&](size_t index, std::string code, JsonFields details = {}) {
            return receipt(turn, step_entries, values,
                           AgentFailure{std::move(code), index, std::move(details)},
                           reveal_entries);
        };

        for (size_t index = 0; index < prepared.size(); ++index) {
            const auto& step = prepared[index];
            if (!is_live(step.node->handle)) return fail(index, "stale_ref");
            if (step.node->policy.hidden) return fail(index, "target_not_found");
            if (step.node->policy.denied) return fail(index, "policy_denied");
            if (step.node->policy.mask == AgentPolicy::Secret && step.expects) {
                return fail(index, "policy_denied");
            }
            if (!step.expects && host && host->is_human_editing()) {
                return fail(index, "human_editing");
            }

            if (step.expects && !step.node->policy.prompt.empty()) {
                MacOsAgentInvocation invocation{
                    step.node->handle, index, step.action, step.args, turn, false};
                bool authorized = false;
                if (options.authorize_expect) {
                    try {
                        authorized = options.authorize_expect(invocation);
                    } catch (...) {
                        authorized = false;
                    }
                }
                if (!authorized) return fail(index, "policy_denied");
            }

            if (step.expects) {
                const auto state = read_state(*step.node);
                if (step.node->policy.mask == AgentPolicy::Redact) {
                    if (step.args.empty()) return fail(index, "invalid_structure");
                    const auto& predicate = step.args.front().text;
                    bool matched = false;
                    if (predicate == "is_set") matched = state_is_set(state);
                    else if (predicate == "is_open") matched = state.is_open.value_or(false);
                    else return fail(index, "policy_denied");
                    if (!matched) return fail(index, "expect_failed");
                } else {
                    if (!state.value || step.args.empty() ||
                        !(*state.value == step.args.front())) {
                        return fail(index, "expect_failed");
                    }
                }
                step_entries.push_back(step_json(index, *step.node, step.action, false));
                record_value(values, *step.node);
                continue;
            }

            DisclosureTransaction disclosures;
            if (const auto failure =
                    reveal_ancestors(index, step.node, disclosures, turn)) {
                return fail(index, failure->code, failure->details);
            }

            const auto before = read_state(*step.node);
            if (!step.node->policy.prompt.empty()) {
                MacOsAgentInvocation invocation{
                    step.node->handle, index, step.action, step.args, turn, false};
                MacOsAgentDecision decision = MacOsAgentDecision::Deny;
                if (options.confirm) {
                    try {
                        decision = options.confirm(step.node->policy.prompt, invocation);
                    } catch (...) {
                        decision = MacOsAgentDecision::Deny;
                    }
                } else if (host && options.present_non_activating_prompt) {
                    host->present_confirmation(step.node->policy.prompt);
                }
                if (decision == MacOsAgentDecision::Deny) return fail(index, "approval_denied");
                if (decision == MacOsAgentDecision::Cancel) return fail(index, "cancelled");
                if (!is_live(step.node->handle)) return fail(index, "stale_ref");
                if (host && host->is_human_editing()) return fail(index, "human_editing");
                if (read_state(*step.node).version != before.version) {
                    return fail(index, "validation_failed");
                }
            }

            if (!is_live(step.node->handle)) return fail(index, "stale_ref");
            if (has_closed_disclosure(*step.node)) {
                return fail(index, "validation_failed");
            }
            if (!step.node->mount.dispatch) return fail(index, "validation_failed");
            MacOsAgentInvocation invocation{
                step.node->handle, index, step.action, step.args, turn, false};
            MacOsAgentDispatch outcome;
            try {
                outcome = step.node->mount.dispatch(invocation);
            } catch (const std::exception& error) {
                return fail(index, "validation_failed",
                            {{"diagnostic", json_quote(step.node->policy.mask
                                ? std::string("[redacted]") : std::string(error.what()))}});
            } catch (...) {
                return fail(index, "validation_failed");
            }
            const bool committed = outcome.committed || !outcome.error.has_value();
            if (committed) {
                step_entries.push_back(step_json(index, *step.node, step.action, true));
            }
            if (outcome.error) {
                return fail(index, "validation_failed",
                            {{"diagnostic", json_quote(step.node->policy.mask
                                ? std::string("[redacted]") : *outcome.error)}});
            }
            record_value(values, *step.node);
            disclosures.retain = true;
            for (const auto& opened : disclosures.opened) {
                if (!is_live(opened.node->handle) ||
                    read_state(*opened.node).is_open != true) continue;
                reveal_entries.push_back(object_json({
                    {"index", std::to_string(index)},
                    {"section_chain", array_json(disclosure_path(*opened.node), json_quote)},
                }));
            }
        }
        return receipt(turn, step_entries, values, std::nullopt, reveal_entries);
    }
};

MacOsAgentBridge::MacOsAgentBridge(MacOsNativeHost* host, MacOsAgentOptions options)
    : impl_(std::make_unique<Impl>()) {
    impl_->host = host;
    impl_->options = std::move(options);
}

MacOsAgentBridge::~MacOsAgentBridge() = default;

MacOsAgentHandle MacOsAgentBridge::mount(MacOsAgentMount binding) {
    return impl_->mount(std::move(binding));
}

bool MacOsAgentBridge::unmount(MacOsAgentHandle handle) {
    return impl_->unmount(handle);
}

bool MacOsAgentBridge::is_live(MacOsAgentHandle handle) const noexcept {
    return impl_->is_live(handle);
}

void MacOsAgentBridge::set_host(MacOsNativeHost* host) noexcept {
    impl_->host = host;
}

void MacOsAgentBridge::set_options(MacOsAgentOptions options) {
    impl_->options = std::move(options);
}

std::string MacOsAgentBridge::snapshot() {
    return impl_->snapshot();
}

std::string MacOsAgentBridge::query(std::string_view request) {
    return impl_->query(request);
}

std::string MacOsAgentBridge::act(std::string_view request) {
    return impl_->act(request);
}

} // namespace keel::ui_host
