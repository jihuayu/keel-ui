#pragma once

#include "kovar/ui/mount_batch.hpp"

#include <future>
#include <initializer_list>
#include <memory>
#include <mutex>

namespace kovar::ui {

enum class CanvasOpcode : uint8_t {
    BeginPath, MoveTo, LineTo, QuadTo, CubicTo, ArcTo, EllipseTo,
    Rect, RoundedRect, ClosePath,
    Save, Restore, Translate, Rotate, Scale, Transform,
    FillColor, StrokeColor, StrokeWidth, LinearGradient, RadialGradient, ColorStop,
    Shadow, Clip, Fill, Stroke, DrawText,
};

// Each header is followed by operand_count 32-bit words. A set bit in
// animated_operands selects an animation slot instead of a literal float.
// DrawText then carries two length-prefixed UTF-8 strings (text and family).
struct CanvasOp {
    CanvasOpcode opcode;
    uint8_t operand_count;
    uint16_t animated_operands;
};
static_assert(sizeof(CanvasOp) == 4);

struct AnimSlot {
    // Zero is reserved for literals. Slot handles belong to their canvas.
    uint32_t id = 0;
    bool operator==(const AnimSlot&) const = default;
};

struct CanvasValue {
    float value = 0;
    AnimSlot slot{};
    constexpr CanvasValue(float literal = 0) : value(literal) {}
    constexpr CanvasValue(AnimSlot binding) : slot(binding) {}
};

struct CanvasColor {
    CanvasValue r, g, b, a = 1;
};

struct ColorStop {
    CanvasValue offset;
    CanvasColor color;
};

enum class FillRule : uint8_t { NonZero, EvenOdd };
enum class CanvasPaint : uint8_t { Fill, Stroke };

struct CanvasFont {
    std::string_view family = "sans-serif";
    CanvasValue size = 14;
    bool tabular_nums = false;
};

struct CanvasTextMetrics {
    float width, ascent, descent;
};

using CanvasFrame = std::span<const std::byte>;
using AnimSnapshot = std::span<const float>;

// The engine allocates slots while recording. A frame driver supplies sampled
// values with set() and takes one coherent snapshot for each replay.
class AnimSlots {
public:
    AnimSlot create(float value);
    void set(AnimSlot slot, float value);
    [[nodiscard]] std::vector<float> snapshot() const;

private:
    mutable std::mutex mutex_;
    std::vector<float> values_;
};

class Path2D {
public:
    // Full SVG path command syntax, including relative, smooth and arc commands.
    // Throws std::invalid_argument on malformed data.
    [[nodiscard]] static Path2D from_svg(std::string_view svg);

private:
    friend class CanvasRecorder;
    std::vector<std::byte> commands_;
};

// One linear allocation for headers, operands and strings. Reserve once or
// supply a frame memory resource. Reset retains capacity for subsequent frames.
// Views from frame() are invalidated by recording, reset or destruction.
class CanvasRecorder {
public:
    explicit CanvasRecorder(size_t byte_capacity = 4096,
                            std::pmr::memory_resource* memory = std::pmr::get_default_resource());
    CanvasRecorder(const CanvasRecorder&) = delete;
    CanvasRecorder& operator=(const CanvasRecorder&) = delete;

    void reset() noexcept;
    [[nodiscard]] CanvasFrame frame() const noexcept { return bytes_; }
    [[nodiscard]] uint64_t revision() const noexcept { return revision_; }

    void begin_path();
    void move_to(CanvasValue x, CanvasValue y);
    void line_to(CanvasValue x, CanvasValue y);
    void quad_to(CanvasValue cx, CanvasValue cy, CanvasValue x, CanvasValue y);
    void cubic_to(CanvasValue c1x, CanvasValue c1y, CanvasValue c2x, CanvasValue c2y,
                  CanvasValue x, CanvasValue y);
    // Add a circular arc tangent to the two segments through (x1, y1).
    void arc_to(CanvasValue x1, CanvasValue y1, CanvasValue x2, CanvasValue y2, CanvasValue radius);
    void rect(CanvasValue x, CanvasValue y, CanvasValue w, CanvasValue h);
    void rounded_rect(CanvasValue x, CanvasValue y, CanvasValue w, CanvasValue h, CanvasValue radius);
    void close_path();
    void append_path(const Path2D& path);

    void save();
    void restore();
    void translate(CanvasValue x, CanvasValue y);
    void rotate(CanvasValue radians);
    void scale(CanvasValue x, CanvasValue y);
    void transform(CanvasValue a, CanvasValue b, CanvasValue c, CanvasValue d,
                   CanvasValue tx, CanvasValue ty);

    void set_fill_color(CanvasColor color);
    void set_stroke_color(CanvasColor color);
    void set_stroke_width(CanvasValue width);
    void set_linear_gradient(CanvasPaint paint, CanvasValue x0, CanvasValue y0,
                             CanvasValue x1, CanvasValue y1, std::span<const ColorStop> stops);
    void set_radial_gradient(CanvasPaint paint, CanvasValue x0, CanvasValue y0, CanvasValue r0,
                             CanvasValue x1, CanvasValue y1, CanvasValue r1,
                             std::span<const ColorStop> stops);
    void set_shadow(CanvasColor color, CanvasValue x, CanvasValue y, CanvasValue blur);
    void clip(FillRule rule = FillRule::NonZero);
    void fill(FillRule rule = FillRule::NonZero);
    void stroke();
    // Coordinates locate the start of the text baseline. Uses the fill style.
    void draw_text(std::string_view text, CanvasValue x, CanvasValue y, CanvasFont font = {});

private:
    friend class Path2D;
    void reserve_append(size_t size);
    void emit(CanvasOpcode opcode, std::initializer_list<CanvasValue> operands);
    void ellipse_to(float rx, float ry, float rotation, bool large, bool sweep, float x, float y);
    void add_stops(std::span<const ColorStop> stops);
    std::pmr::vector<std::byte> bytes_;
    uint64_t revision_ = 0;
};

// These synchronous queries run on the caller's thread. The point is in canvas
// coordinates. As in Canvas 2D, the current path survives fill, stroke and clip.
[[nodiscard]] CanvasTextMetrics measure_text(std::string_view text, CanvasFont font = {},
                                             AnimSnapshot slots = {});
[[nodiscard]] bool is_point_in_path(CanvasFrame frame, float x, float y,
                                    FillRule rule = FillRule::NonZero, AnimSnapshot slots = {});
[[nodiscard]] bool is_point_in_stroke(CanvasFrame frame, float x, float y, AnimSnapshot slots = {});

// DamageScan returns pixel-aligned damage for a retained stream, including the
// old footprints of moving draws, clip changes, antialiasing and shadows.
[[nodiscard]] std::vector<Rect> compute_damage_rects(CanvasFrame frame, AnimSnapshot before,
                                                     AnimSnapshot after, Rect viewport);

struct RgbaPixel {
    uint8_t r, g, b, a;
    bool operator==(const RgbaPixel&) const = default;
};

enum class CanvasImageFormat : uint8_t { PNG, WebP };

// Software backing store for canvas hosts and offscreen capture. Coordinates
// use a top-left origin. Pixel reads return straight (unpremultiplied) RGBA.
class CanvasRaster {
public:
    CanvasRaster(int width, int height);
    ~CanvasRaster();

    void render(CanvasFrame frame, AnimSnapshot slots = {});
    void redraw(CanvasFrame frame, AnimSnapshot slots, std::span<const Rect> damage);
    [[nodiscard]] RgbaPixel pixel_at(int x, int y) const;
    [[nodiscard]] bool probe_far_corner(RgbaPixel expected) const;
    [[nodiscard]] std::vector<uint8_t> encode(CanvasImageFormat format) const;

private:
    struct Image;
    std::unique_ptr<Image> image_;
};

struct CanvasExport {
    uint64_t id;
    std::vector<uint8_t> bytes;
};

struct CanvasExportRequest {
    uint64_t id = 0;
    std::future<CanvasExport> result;
};

// A retained canvas has one engine-owned recording and a persistent backing
// store. A frame driver can call repaint() after supplying animation samples.
class Canvas {
public:
    Canvas(int width, int height);
    virtual ~Canvas() = default;
    [[nodiscard]] CanvasRecorder& context() noexcept { return recorder_; }
    [[nodiscard]] const CanvasRecorder& context() const noexcept { return recorder_; }
    [[nodiscard]] AnimSlots& animations() noexcept { return animations_; }
    [[nodiscard]] const AnimSlots& animations() const noexcept { return animations_; }

    void resize(int width, int height);
    [[nodiscard]] std::vector<Rect> repaint();
    [[nodiscard]] const CanvasRaster& raster() const;

protected:
    [[nodiscard]] int width() const noexcept { return width_; }
    [[nodiscard]] int height() const noexcept { return height_; }

private:
    int width_, height_;
    CanvasRecorder recorder_;
    AnimSlots animations_;
    std::unique_ptr<CanvasRaster> raster_;
    uint64_t painted_revision_ = 0;
    std::vector<float> painted_slots_;
};

// Record on the engine thread. Each export snapshots its own frame and slots
// so it can finish after the recorder has been reset or destroyed.
class OffscreenCanvas final : public Canvas {
public:
    using Canvas::Canvas;
    [[nodiscard]] CanvasExportRequest export_image(CanvasImageFormat format) const;
    [[nodiscard]] bool probe_far_corner(RgbaPixel expected) const;
};

} // namespace kovar::ui
