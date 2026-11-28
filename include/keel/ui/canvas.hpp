#pragma once

#include "keel/ui/mount_batch.hpp"

#include <array>
#include <initializer_list>

namespace keel::ui {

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

using CanvasFrame = std::span<const std::byte>;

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

    void reset() noexcept { bytes_.clear(); }
    [[nodiscard]] CanvasFrame frame() const noexcept { return bytes_; }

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
};

} // namespace keel::ui
