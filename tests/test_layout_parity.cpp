#include "keel/ui/layout_pipeline.hpp"

#include <cmath>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

namespace {

using namespace keel::ui;

void check(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) throw std::runtime_error("layout parity assertion failed at line " +
                                             std::to_string(location.line()));
}

void test_prepared_cache() {
    PreparedTextCache cache(2);
    const auto first = cache.prepare("A蟹\nB", 0, 10, 30.01f);
    check(first->bounds == ShapedText{10, 24, 2});
    check(first->glyphs.size() == 3 && first->glyphs[1].scalar == U'蟹');
    check(cache.prepare("A蟹\nB", 0, 10, 30.24f) == first);
    (void)cache.prepare("A蟹\nB", 0, 10, 30.25f);
    (void)cache.prepare("other", 0, 10, 30.01f);
    check(cache.prepare("A蟹\nB", 0, 10, 30.01f) != first);
    check(cache.cache_hits() == 1 && cache.cache_misses() == 4);
    check(first->glyphs.back().y == 12);
}

void test_counter(TextBackend backend) {
    LayoutPipeline layout({250, 100}, 32, nullptr, backend);
    NodeSpec row;
    row.style.direction = Direction::Row;
    const auto root = layout.create_node(kNoNode, row);
    NodeSpec counter;
    counter.primitive = PrimitiveKind::Text;
    counter.style.font_variant_numeric = FontVariantNumeric::TabularNums;
    counter.text = "00";
    const auto label = layout.create_node(root, counter);
    const OwnedMountBatch first(layout.commit());
    const auto prepared_in = [](MountBatch batch) {
        for (uint32_t i = 0; i < batch.size(); ++i) {
            auto op = batch.op(i);
            if (op.opcode == KEEL_MOUNT_SET_TEXT) return batch.prepared_text(op.payload.text);
        }
        return PreparedTextHandle{};
    };
    const auto first_text = prepared_in(first.view());
    check(first_text && first_text->bounds.w > 0 && first_text->bounds.lines == 1);
#if defined(__APPLE__)
    if (backend == TextBackend::Native) check(first_text->format == PreparedTextFormat::CoreText);
#elif defined(_WIN32)
    if (backend == TextBackend::Native) check(first_text->format == PreparedTextFormat::DirectWrite);
#endif
    const auto rect = layout.node(label).bounds;
    for (char digit = '1'; digit <= '9'; ++digit) {
        layout.set_text(label, std::string(2, digit));
        const auto batch = layout.commit();
        const auto prepared = prepared_in(batch);
        check(batch.size() == 1 && prepared && prepared->bounds == first_text->bounds);
        check(layout.node(label).bounds == rect && layout.trace().relayout_nodes == 0);
    }
    check(prepared_in(first.view()) == first_text);
    layout.set_text(label, "100");
    (void)layout.commit();
    check(layout.trace().relayout_nodes > 0 && layout.node(label).bounds.w > rect.w);
}

} // namespace

int main() {
    try {
        test_prepared_cache();
        test_counter(TextBackend::Deterministic);
        test_counter(TextBackend::Native);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
