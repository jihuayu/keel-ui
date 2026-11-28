#include "keel/ui/canvas.hpp"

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

} // namespace

int main() {
    try {
        test_recorder();
        test_svg();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
