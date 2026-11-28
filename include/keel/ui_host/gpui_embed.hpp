#pragma once

#include "keel/ui/mount_batch.hpp"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ABI v1 for a GPUI Element. Set bounds after Element layout, apply the
 * engine's retained MountBatch, then call paint during Element::paint.
 * Coordinates are logical window pixels. Calls belong to the UI thread,
 * except agent tools with thread-safe controllers. Callback arguments are
 * borrowed for the call. Callbacks must return normally through the C ABI. */
enum {
    KEEL_GPUI_ABI_VERSION = 1,
    KEEL_GPUI_OK = 0,
    KEEL_GPUI_UNHANDLED = 1,
    KEEL_GPUI_INVALID = -1,
    KEEL_GPUI_ERROR = -2
};

typedef struct KeelGpuiView KeelGpuiView;

typedef struct KeelGpuiPaintContext {
    uint32_t node;
    KeelUiRect bounds;       /* Window-space bounding box */
    KeelUiRect clip;         /* Window-space scissor */
    KeelUiRect local_bounds; /* Origin (0, 0), before the transform */
    KeelMountComposite transform; /* Local-to-window matrix and effective opacity */
} KeelGpuiPaintContext;

enum {
    KEEL_GPUI_CANVAS_FILL_RECT = 0,
    KEEL_GPUI_CANVAS_STROKE_RECT = 1,
    KEEL_GPUI_CANVAS_LINE = 2,
    KEEL_GPUI_CANVAS_FILL_ELLIPSE = 3
};

typedef struct KeelGpuiCanvasOp {
    uint32_t kind;
    uint32_t rgba; /* 0xRRGGBBAA */
    KeelUiRect rect; /* For LINE, x/y is the start and w/h is the delta. */
    float stroke_width;
} KeelGpuiCanvasOp;

enum {
    KEEL_GPUI_TEXTURE_HOST = 0,
    KEEL_GPUI_TEXTURE_CV_PIXEL_BUFFER = 1,
    KEEL_GPUI_TEXTURE_DXGI = 2,
    KEEL_GPUI_TEXTURE_DMABUF = 3,
    KEEL_GPUI_TEXTURE_WGPU = 4
};

/* If retain and release are omitted, the embedder keeps the handle alive
 * until the slot is cleared/replaced or its node or surface is destroyed. */
typedef struct KeelGpuiTexture {
    uint64_t handle; /* Opaque native handle or embedder token. Zero clears the slot. */
    uint32_t kind;
    uint32_t width, height; /* Physical pixels */
    void* owner;
    void (*retain)(void* owner);
    void (*release)(void* owner);
} KeelGpuiTexture;

typedef struct KeelGpuiText {
    const char* utf8;
    size_t len;
    uint32_t font_token;
    float font_size;
    uint32_t rgba;
} KeelGpuiText;

/* Map box to GPUI paint quads, text to WindowTextSystem, and texture to the
 * platform surface backend. The adapter never reads back texture pixels.
 * The embedder retains imported texture resources through GPU completion. */
typedef struct KeelGpuiPainter {
    void* context;
    void (*box)(void*, const KeelGpuiPaintContext*, const KeelMountPaint*, float border_width);
    void (*canvas)(void*, const KeelGpuiPaintContext*, const KeelGpuiCanvasOp*, size_t);
    void (*texture)(void*, const KeelGpuiPaintContext*, const KeelGpuiTexture*);
    void (*text)(void*, const KeelGpuiPaintContext*, const KeelGpuiText*);
    void (*approval)(void*, KeelUiRect element_bounds, const char* prompt, size_t len);
} KeelGpuiPainter;

enum {
    KEEL_GPUI_POINTER_DOWN = 0,
    KEEL_GPUI_POINTER_UP = 1,
    KEEL_GPUI_POINTER_MOVE = 2,
    KEEL_GPUI_POINTER_WHEEL = 3,
    KEEL_GPUI_POINTER_CANCEL = 4
};

enum {
    KEEL_GPUI_MOD_SHIFT = 1,
    KEEL_GPUI_MOD_CONTROL = 2,
    KEEL_GPUI_MOD_ALT = 4,
    KEEL_GPUI_MOD_PLATFORM = 8
};

typedef struct KeelGpuiPointerEvent {
    uint32_t kind, pointer_id, button, modifiers;
    float x, y;     /* Window position */
    float dx, dy;   /* Scroll deltas for WHEEL */
    uint32_t click_count;
} KeelGpuiPointerEvent;

enum {
    KEEL_GPUI_KEY_DOWN = 0,
    KEEL_GPUI_KEY_UP = 1,
    KEEL_GPUI_KEY_TEXT = 2,
    KEEL_GPUI_IME_PREEDIT = 3,
    KEEL_GPUI_IME_COMMIT = 4
};

typedef struct KeelGpuiKeyEvent {
    uint32_t kind, modifiers;
    const char* key; /* GPUI keystroke name (e.g. "tab", "escape") */
    size_t key_len;
    const char* text; /* Committed text or current IME preedit */
    size_t text_len;
    uint8_t repeat;
} KeelGpuiKeyEvent;

typedef struct KeelGpuiInput {
    void* context;
    int (*pointer)(void*, uint32_t node, const KeelGpuiPointerEvent*, float local_x, float local_y);
    int (*key)(void*, uint32_t node, const KeelGpuiKeyEvent*);
} KeelGpuiInput;

typedef void (*KeelGpuiJsonSink)(void* context, const char* json, size_t len);

KeelGpuiView* keel_gpui_view_create(uint32_t abi_version);
void keel_gpui_view_destroy(KeelGpuiView* view);
int keel_gpui_view_set_bounds(KeelGpuiView* view, KeelUiRect bounds);
int keel_gpui_view_apply(KeelGpuiView* view, const void* mount_batch, size_t len);
int keel_gpui_view_set_canvas(KeelGpuiView* view, uint32_t node, const KeelGpuiCanvasOp* ops, size_t count);
int keel_gpui_view_set_texture(KeelGpuiView* view, uint32_t node, const KeelGpuiTexture* texture);
int keel_gpui_view_paint(KeelGpuiView* view, const KeelGpuiPainter* painter);
int keel_gpui_view_set_input(KeelGpuiView* view, const KeelGpuiInput* input);
int keel_gpui_view_focus(KeelGpuiView* view, uint32_t node);
uint32_t keel_gpui_view_focused_node(const KeelGpuiView* view);
/* The embedder forwards events after GPUI routes them to this Element and its
 * FocusHandle. Clear focus with node zero when the Element loses GPUI focus. */
int keel_gpui_view_pointer(KeelGpuiView* view, const KeelGpuiPointerEvent* event);
int keel_gpui_view_key(KeelGpuiView* view, const KeelGpuiKeyEvent* event);

/* Agent tools use the bridge and trusted controller bindings installed by the
 * Keel application runtime. Policy and action failures are JSON receipts. */
int keel_gpui_view_snapshot(KeelGpuiView* view, KeelGpuiJsonSink sink, void* context);
int keel_gpui_view_query(KeelGpuiView* view, const char* json, size_t len, KeelGpuiJsonSink sink, void* context);
int keel_gpui_view_act(KeelGpuiView* view, const char* json, size_t len, KeelGpuiJsonSink sink, void* context);

#ifdef __cplusplus
} // extern "C"

#include "keel/ui/agent_bridge.hpp"

namespace keel::ui_host {

using Bounds = ui::Rect;
using CanvasOp = KeelGpuiCanvasOp;
using GpuView = KeelGpuiTexture;
using GpuiAgentBridge = ui::AgentBridge;

class GpuiEmbedSurface {
public:
    GpuiEmbedSurface();
    ~GpuiEmbedSurface();
    GpuiEmbedSurface(const GpuiEmbedSurface&) = delete;
    GpuiEmbedSurface& operator=(const GpuiEmbedSurface&) = delete;

    // The GPUI Element supplies its bounds after layout. Apply copies the
    // MountBatch, including its strings, and keeps the last valid scene on error.
    void set_bounds(Bounds bounds);
    [[nodiscard]] Bounds bounds() const noexcept;
    void apply(ui::MountBatch batch);
    void set_canvas(ui::NodeId node, std::span<const CanvasOp> ops);
    void set_texture(ui::NodeId node, GpuView texture);
    // The painter must not mutate the surface. Input callbacks may apply a
    // new frame synchronously and should return nonzero if they handled it.
    void paint(const KeelGpuiPainter& painter);
    void set_input(KeelGpuiInput input);
    [[nodiscard]] ui::NodeId hit_test(float x, float y);
    [[nodiscard]] bool focus(ui::NodeId node);
    [[nodiscard]] ui::NodeId focused_node() const noexcept;
    [[nodiscard]] bool pointer(const KeelGpuiPointerEvent& event);
    [[nodiscard]] bool key(const KeelGpuiKeyEvent& event);

    // The agent bridge owns policy and disclosure. An allow callback presents
    // the trusted human decision. paint() exposes that prompt as a ghost banner
    // outside the focus chain and agent mount registry.
    GpuiAgentBridge& install_agent_bridge(std::string_view hir, std::string_view sidecar,
                                         ui::AgentHost host = {});
    [[nodiscard]] GpuiAgentBridge* agent_bridge() noexcept;
    ui::AgentHandle mount_agent_node(ui::NodeId node, ui::AgentMount mount);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

using SurfaceElement = GpuiEmbedSurface;

// The C handle owns this surface. Use this to wire trusted C++ controllers to
// a handle hosted in GPUI. Its lifetime ends at keel_gpui_view_destroy().
[[nodiscard]] GpuiEmbedSurface& gpui_embed_surface(KeelGpuiView& view) noexcept;

} // namespace keel::ui_host
#endif
