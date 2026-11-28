#include "keel/ui/canvas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>

using namespace keel::ui;

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<class T>
T read(CanvasFrame& bytes) {
    check(bytes.size() >= sizeof(T), "truncated test frame");
    T result;
    std::memcpy(&result, bytes.data(), sizeof(result));
    bytes = bytes.subspan(sizeof(result));
    return result;
}

void test_recorder() {
    std::array<std::byte, 128> storage;
    std::pmr::monotonic_buffer_resource memory(storage.data(), storage.size(),
                                                std::pmr::null_memory_resource());
    CanvasRecorder recorder(storage.size(), &memory);
    recorder.begin_path();
    recorder.move_to(1.5f, AnimSlot{7});
    recorder.line_to(3, 4);
    recorder.close_path();
    auto frame = recorder.frame();
    check(frame.data() == storage.data(), "recording bypassed the arena");
    check(frame.size() == 32, "path words should only occupy 32 bytes");
    check(read<CanvasOp>(frame).opcode == CanvasOpcode::BeginPath, "begin path opcode");
    const auto move = read<CanvasOp>(frame);
    check(move.opcode == CanvasOpcode::MoveTo && move.operand_count == 2 &&
          move.animated_operands == 2, "move header");
    check(read<float>(frame) == 1.5f && read<uint32_t>(frame) == 7, "literal and slot payload");
    recorder.reset();
    recorder.draw_text("123", 0, 0, {"test", 12, true});
    check(recorder.frame().data() == storage.data(), "reset should reuse frame storage");
    check(recorder.frame().size() == 35, "text bytes should be inline");
}

void test_svg() {
    const auto path = Path2D::from_svg("M+1 .5l2-3 4,5 h2v1 q2 4 4 2t4 0 c1 2 3 4 5 6s3 4 5 6 a5 6 30 0120 10z");
    CanvasRecorder recorder;
    recorder.append_path(path);
    auto frame = recorder.frame();
    for (auto expected : {CanvasOpcode::MoveTo, CanvasOpcode::LineTo, CanvasOpcode::LineTo,
                          CanvasOpcode::LineTo, CanvasOpcode::LineTo, CanvasOpcode::QuadTo,
                          CanvasOpcode::QuadTo, CanvasOpcode::CubicTo, CanvasOpcode::CubicTo,
                          CanvasOpcode::EllipseTo, CanvasOpcode::ClosePath}) {
        const auto op = read<CanvasOp>(frame);
        check(op.opcode == expected, "unexpected normalized SVG command");
        frame = frame.subspan(op.operand_count * sizeof(float));
    }
    check(frame.empty(), "unexpected trailing path commands");
    for (auto invalid : {"L0 0", "M,0 0", "M0 0,", "M1e 2", "M0 0 A1 1 0 2 1 1 2", "M0 0z 1 2", "M+-1 0"}) {
        bool rejected = false;
        try { (void)Path2D::from_svg(invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "malformed SVG accepted");
    }
}

void test_hit_testing() {
    CanvasRecorder canvas;
    canvas.append_path(Path2D::from_svg("M0 0 H20 V20 H0z M5 5 H15 V15 H5z"));
    canvas.fill(FillRule::EvenOdd);
    check(is_point_in_path(canvas.frame(), 10, 10), "nonzero winding should fill nested paths");
    check(!is_point_in_path(canvas.frame(), 10, 10, FillRule::EvenOdd), "even-odd hole");
    check(is_point_in_path(canvas.frame(), 2, 10, FillRule::EvenOdd), "even-odd exterior ring");
    check(!is_point_in_path(canvas.frame(), 21, 10), "outside fill");

    canvas.begin_path();
    canvas.append_path(Path2D::from_svg("M0 0 H20 V20 H0z M5 5 V15 H15 V5z"));
    check(!is_point_in_path(canvas.frame(), 10, 10), "opposite windings cancel");
    canvas.begin_path();
    canvas.move_to(0, 0);
    canvas.line_to(10, 0);
    canvas.line_to(0, 10);
    check(is_point_in_path(canvas.frame(), 4, 4), "fill implicitly closes open triangle");
    check(!is_point_in_path(canvas.frame(), 6, 6), "hit test must reject the triangle bounding box");
    canvas.set_stroke_width(2);
    canvas.stroke();
    check(is_point_in_stroke(canvas.frame(), 5, .9f), "inside stroke");
    check(!is_point_in_stroke(canvas.frame(), 5, 1.1f), "outside stroke");
    check(!is_point_in_stroke(canvas.frame(), 0, 5), "stroke leaves the subpath open");

    canvas.reset();
    canvas.save();
    canvas.translate(30, 10);
    canvas.scale(2, 1);
    canvas.append_path(Path2D::from_svg("M0 0 a10 10 0 0 1 20 0 a10 10 0 0 1 -20 0z"));
    canvas.restore();
    check(is_point_in_path(canvas.frame(), 50, 19), "scaled SVG arcs");
    check(!is_point_in_path(canvas.frame(), 32, 19), "outside ellipse inside its bounds");
    check(!is_point_in_path(canvas.frame(), 9, 9), "restore leaves transformed geometry in place");

    canvas.reset();
    canvas.move_to(0, 0);
    canvas.arc_to(10, 0, 10, 10, 5);
    canvas.line_to(10, 10);
    canvas.set_stroke_width(1);
    check(is_point_in_stroke(canvas.frame(), 8.5355f, 1.4645f), "tangent arc midpoint");
    check(!is_point_in_stroke(canvas.frame(), 10, 0), "arc removes the sharp corner");
    canvas.reset();
    canvas.rounded_rect(0, 0, 10, 10, 4);
    check(is_point_in_path(canvas.frame(), 5, 1), "rounded rectangle top");
    check(!is_point_in_path(canvas.frame(), .1f, .1f), "rounded rectangle corner");
}

void test_animation_and_damage() {
    AnimSlots slots;
    const auto x = slots.create(2);
    const auto red = slots.create(1);
    CanvasRecorder canvas;
    canvas.save();
    canvas.translate(x, 0);
    canvas.rect(0, 2, 4, 4);
    canvas.fill();
    canvas.restore();
    canvas.begin_path();
    canvas.rect(0, 20, 4, 4);
    canvas.fill();
    canvas.begin_path();
    canvas.rect(0, 30, 4, 4);
    canvas.set_fill_color({red, 0, 0});
    canvas.fill();

    const auto before = slots.snapshot();
    const std::vector bytes(canvas.frame().begin(), canvas.frame().end());
    slots.set(x, 30);
    slots.set(red, 0);
    const auto after = slots.snapshot();
    check(std::ranges::equal(bytes, canvas.frame()), "slot changes must leave the op stream unchanged");
    const auto damage = compute_damage_rects(canvas.frame(), before, after, {0, 0, 32, 40});
    check(damage.size() == 3, "only the moved and recolored draws should be invalidated");
    for (auto rect : {Rect{1, 1, 6, 6}, Rect{29, 1, 3, 6}, Rect{0, 29, 5, 6}})
        check(std::ranges::find(damage, rect) != damage.end(), "missing old/new damage or viewport clip");
    check(compute_damage_rects(canvas.frame(), after, after, {0, 0, 32, 40}).empty(), "unchanged slots");

    const auto width = slots.create(2);
    canvas.reset();
    canvas.move_to(0, 10);
    canvas.line_to(20, 10);
    canvas.set_stroke_width(width);
    canvas.stroke();
    const auto thin = slots.snapshot();
    slots.set(width, 6);
    const auto thick = slots.snapshot();
    check(!is_point_in_stroke(canvas.frame(), 10, 12, thin), "thin stroke miss");
    check(is_point_in_stroke(canvas.frame(), 10, 12, thick), "animated stroke hit");
}

void test_measure_text() {
    const CanvasFont font{"sans-serif", 24, true};
    const auto narrow = measure_text("1111", font);
    const auto wide = measure_text("8888", font);
    const auto empty = measure_text("", font);
    check(narrow.width > 0 && narrow.ascent > 0 && narrow.descent >= 0, "text metrics");
    check(std::abs(narrow.width - wide.width) < .02f, "tabular digits have equal widths");
    check(empty.width == 0, "empty text width");
    check(measure_text("office", {"sans-serif", 36}).width >
          measure_text("office", {"sans-serif", 12}).width, "font size affects measured width");
    check(measure_text("中文", font).width > 0, "UTF-8 glyphs measure");
}

} // namespace

int main() {
    try {
        test_recorder();
        test_svg();
        test_hit_testing();
        test_animation_and_damage();
        test_measure_text();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
