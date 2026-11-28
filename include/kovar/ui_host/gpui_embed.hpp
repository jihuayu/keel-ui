#pragma once

#include "kovar/ui/mount_batch.hpp"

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
    KOVAR_GPUI_ABI_VERSION = 1,
    KOVAR_GPUI_OK = 0,
    KOVAR_GPUI_UNHANDLED = 1,
    KOVAR_GPUI_INVALID = -1,
    KOVAR_GPUI_ERROR = -2
};

typedef struct KovarGpuiView KovarGpuiView;

typedef struct KovarGpuiPaintContext {
    uint32_t node;
    KovarUiRect bounds;       /* Window-space bounding box */
    KovarUiRect clip;         /* Window-space scissor */
    KovarUiRect local_bounds; /* Origin (0, 0), before the transform */
    KovarMountComposite transform; /* Local-to-window matrix and effective opacity */
} KovarGpuiPaintContext;

enum {
    KOVAR_GPUI_CANVAS_FILL_RECT = 0,
    KOVAR_GPUI_CANVAS_STROKE_RECT = 1,
    KOVAR_GPUI_CANVAS_LINE = 2,
    KOVAR_GPUI_CANVAS_FILL_ELLIPSE = 3
};

typedef struct KovarGpuiCanvasOp {
    uint32_t kind;
    uint32_t rgba; /* 0xRRGGBBAA */
    KovarUiRect rect; /* For LINE, x/y is the start and w/h is the delta. */
    float stroke_width;
} KovarGpuiCanvasOp;

enum {
    KOVAR_GPUI_TEXTURE_HOST = 0,
    KOVAR_GPUI_TEXTURE_CV_PIXEL_BUFFER = 1,
    KOVAR_GPUI_TEXTURE_DXGI = 2,
    KOVAR_GPUI_TEXTURE_DMABUF = 3,
    KOVAR_GPUI_TEXTURE_WGPU = 4
};

/* If retain and release are omitted, the embedder keeps the handle alive
 * until the slot is cleared/replaced or its node or surface is destroyed. */
typedef struct KovarGpuiTexture {
    uint64_t handle; /* Opaque native handle or embedder token. Zero clears the slot. */
    uint32_t kind;
    uint32_t width, height; /* Physical pixels */
    void* owner;
    void (*retain)(void* owner);
    void (*release)(void* owner);
} KovarGpuiTexture;

typedef struct KovarGpuiText {
    const char* utf8;
    size_t len;
    uint32_t font_token;
    float font_size;
    uint32_t rgba;
} KovarGpuiText;

/* Map box to GPUI paint quads, text to WindowTextSystem, and texture to the
 * platform surface backend. The adapter never reads back texture pixels.
 * The embedder retains imported texture resources through GPU completion. */
typedef struct KovarGpuiPainter {
    void* context;
    void (*box)(void*, const KovarGpuiPaintContext*, const KovarMountPaint*, float border_width);
    void (*canvas)(void*, const KovarGpuiPaintContext*, const KovarGpuiCanvasOp*, size_t);
    void (*texture)(void*, const KovarGpuiPaintContext*, const KovarGpuiTexture*);
    void (*text)(void*, const KovarGpuiPaintContext*, const KovarGpuiText*);
    void (*approval)(void*, KovarUiRect element_bounds, const char* prompt, size_t len);
} KovarGpuiPainter;

enum {
    KOVAR_GPUI_POINTER_DOWN = 0,
    KOVAR_GPUI_POINTER_UP = 1,
    KOVAR_GPUI_POINTER_MOVE = 2,
    KOVAR_GPUI_POINTER_WHEEL = 3,
    KOVAR_GPUI_POINTER_CANCEL = 4
};

enum {
    KOVAR_GPUI_MOD_SHIFT = 1,
    KOVAR_GPUI_MOD_CONTROL = 2,
    KOVAR_GPUI_MOD_ALT = 4,
    KOVAR_GPUI_MOD_PLATFORM = 8
};

typedef struct KovarGpuiPointerEvent {
    uint32_t kind, pointer_id, button, modifiers;
    float x, y;     /* Window position */
    float dx, dy;   /* Scroll deltas for WHEEL */
    uint32_t click_count;
} KovarGpuiPointerEvent;

enum {
    KOVAR_GPUI_KEY_DOWN = 0,
    KOVAR_GPUI_KEY_UP = 1,
    KOVAR_GPUI_KEY_TEXT = 2,
    KOVAR_GPUI_IME_PREEDIT = 3,
    KOVAR_GPUI_IME_COMMIT = 4
};

typedef struct KovarGpuiKeyEvent {
    uint32_t kind, modifiers;
    const char* key; /* GPUI keystroke name (e.g. "tab", "escape") */
    size_t key_len;
    const char* text; /* Committed text or current IME preedit */
    size_t text_len;
    uint8_t repeat;
} KovarGpuiKeyEvent;

typedef struct KovarGpuiInput {
    void* context;
    int (*pointer)(void*, uint32_t node, const KovarGpuiPointerEvent*, float local_x, float local_y);
    int (*key)(void*, uint32_t node, const KovarGpuiKeyEvent*);
} KovarGpuiInput;

typedef void (*KovarGpuiJsonSink)(void* context, const char* json, size_t len);

KovarGpuiView* kovar_gpui_view_create(uint32_t abi_version);
void kovar_gpui_view_destroy(KovarGpuiView* view);
int kovar_gpui_view_set_bounds(KovarGpuiView* view, KovarUiRect bounds);
int kovar_gpui_view_apply(KovarGpuiView* view, const void* mount_batch, size_t len);
int kovar_gpui_view_set_canvas(KovarGpuiView* view, uint32_t node, const KovarGpuiCanvasOp* ops, size_t count);
int kovar_gpui_view_set_texture(KovarGpuiView* view, uint32_t node, const KovarGpuiTexture* texture);
int kovar_gpui_view_paint(KovarGpuiView* view, const KovarGpuiPainter* painter);
int kovar_gpui_view_set_input(KovarGpuiView* view, const KovarGpuiInput* input);
int kovar_gpui_view_focus(KovarGpuiView* view, uint32_t node);
uint32_t kovar_gpui_view_focused_node(const KovarGpuiView* view);
/* The embedder forwards events after GPUI routes them to this Element and its
 * FocusHandle. Clear focus with node zero when the Element loses GPUI focus. */
int kovar_gpui_view_pointer(KovarGpuiView* view, const KovarGpuiPointerEvent* event);
int kovar_gpui_view_key(KovarGpuiView* view, const KovarGpuiKeyEvent* event);

/* Agent tools use the bridge and trusted controller bindings installed by the
 * Kovar application runtime. Policy and action failures are JSON receipts. */
int kovar_gpui_view_snapshot(KovarGpuiView* view, KovarGpuiJsonSink sink, void* context);
int kovar_gpui_view_query(KovarGpuiView* view, const char* json, size_t len, KovarGpuiJsonSink sink, void* context);
int kovar_gpui_view_act(KovarGpuiView* view, const char* json, size_t len, KovarGpuiJsonSink sink, void* context);

#ifdef __cplusplus
} // extern "C"

#include "kovar/ui/agent_bridge.hpp"

namespace kovar::ui_host {

using Bounds = ui::Rect;
using CanvasOp = KovarGpuiCanvasOp;
using GpuView = KovarGpuiTexture;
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
    void paint(const KovarGpuiPainter& painter);
    void set_input(KovarGpuiInput input);
    [[nodiscard]] ui::NodeId hit_test(float x, float y);
    [[nodiscard]] bool focus(ui::NodeId node);
    [[nodiscard]] ui::NodeId focused_node() const noexcept;
    [[nodiscard]] bool pointer(const KovarGpuiPointerEvent& event);
    [[nodiscard]] bool key(const KovarGpuiKeyEvent& event);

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
// a handle hosted in GPUI. Its lifetime ends at kovar_gpui_view_destroy().
[[nodiscard]] GpuiEmbedSurface& gpui_embed_surface(KovarGpuiView& view) noexcept;

} // namespace kovar::ui_host
#endif
