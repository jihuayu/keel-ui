#include "kovar/ui/prepared_text.hpp"
#include "prepared_text_platform.hpp"
#if defined(KOVAR_HAVE_GTK4)
#include "prepared_text_pango.hpp"
#endif

#include <algorithm>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <future>
#include <thread>

namespace kovar::ui {
namespace {

constexpr float infinity = std::numeric_limits<float>::infinity();

uint32_t width_bucket(float width) {
    // Quarter-pixel buckets, rounded down to fit the narrowest width in the bucket.
    constexpr uint32_t unbounded = std::numeric_limits<uint32_t>::max();
    if (!std::isfinite(width)) return unbounded;
    return static_cast<uint32_t>(std::clamp(double{width} * 4, 0.0, double{unbounded - 1}));
}

float bucket_width(uint32_t bucket) {
    return bucket == UINT32_MAX ? infinity : bucket / 4.0f;
}

float glyph_advance(uint32_t font_token, float font_size) {
    return font_size * (font_token == 4 ? 0.6f : 0.5f);
}

struct Utf8Scalar {
    uint32_t value;
    uint8_t bytes;
};

Utf8Scalar decode_scalar(std::string_view input) {
    const auto lead = static_cast<uint8_t>(input.front());
    if (lead < 0x80) return {lead, 1};
    constexpr Utf8Scalar replacement{0xfffd, 1};
    if (lead < 0xc2 || lead > 0xf4) return replacement;
    const uint8_t length = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (input.size() < length) return replacement;
    uint32_t scalar = lead & (0x7fu >> length);
    for (uint8_t i = 1; i < length; ++i) {
        const auto byte = static_cast<uint8_t>(input[i]);
        if ((byte & 0xc0) != 0x80) return replacement;
        scalar = (scalar << 6) | (byte & 0x3f);
    }
    constexpr uint32_t minimum[] = {0, 0x80, 0x800, 0x10000};
    if (scalar < minimum[length - 1] || scalar > 0x10ffff ||
        (scalar >= 0xd800 && scalar <= 0xdfff)) return replacement;
    return {scalar, length};
}

} // namespace

bool ShapedTextRun::next(ShapedGlyph& glyph) noexcept {
    while (!done()) {
        const size_t origin = offset_;
        const auto scalar = decode_scalar(text_.substr(offset_));
        offset_ += scalar.bytes;
        if (scalar.value == '\n') {
            ++line_;
            x_ = 0;
            continue;
        }
        const float advance = scalar.value == '\t' ? 4 * advance_ : advance_;
        if (x_ > 0 && x_ + advance > width_) {
            ++line_;
            x_ = 0;
        }
        glyph = {scalar.value, origin, scalar.bytes, x_, static_cast<float>(line_) * line_height_, advance};
        x_ += advance;
        return true;
    }
    return false;
}

size_t ShapedTextRun::read(std::span<ShapedGlyph> output) noexcept {
    size_t count = 0;
    while (count < output.size() && next(output[count])) ++count;
    return count;
}

TextFingerprint TextFingerprint::of(std::string_view text) noexcept {
    uint64_t hash = 14695981039346656037ull;
    for (const unsigned char byte : text) {
        hash = (hash ^ byte) * 1099511628211ull;
    }
    return {hash, text.size()};
}

PreparedTextCache::PreparedTextCache(size_t capacity, TextMeasure measure, TextBackend backend)
    : entries_(capacity), buckets_(std::max(size_t{1}, capacity) * 2, none), measure_(measure), backend_(backend) {}

size_t PreparedTextCache::bucket(const Key& k) const noexcept {
    uint64_t hash = k.content.hash;
    for (uint64_t part : {uint64_t{k.content.length}, uint64_t{k.font_token},
                          uint64_t{std::bit_cast<uint32_t>(k.font_size)}, uint64_t{k.width_bucket},
                          uint64_t{static_cast<uint8_t>(k.kind)}, uint64_t{static_cast<uint8_t>(k.numeric)}}) {
        hash = (hash ^ part) * 1099511628211ull;
    }
    return hash % buckets_.size();
}

void PreparedTextCache::promote(size_t index) noexcept {
    if (index == newest_) return;
    Entry& e = entries_[index];
    if (e.newer != none) entries_[e.newer].older = e.older;
    if (e.older != none) entries_[e.older].newer = e.newer;
    if (index == oldest_) oldest_ = e.newer;
    e.newer = none;
    e.older = newest_;
    if (newest_ != none) entries_[newest_].newer = index;
    newest_ = index;
    if (oldest_ == none) oldest_ = index;
}

ShapedText PreparedTextCache::measure(std::string_view text, uint32_t font, float size, float width) {
    return measure(text, TextFingerprint::of(text), font, size, width);
}

ShapedText PreparedTextCache::measure(std::string_view text, TextFingerprint content,
                                   uint32_t font, float size, float width) {
    if (!measure_ && backend_ == TextBackend::Native)
        return prepare(text, content, font, size, width, FontVariantNumeric::Normal)->bounds;
    return measure_impl(text, content, font, size, width, measure_);
}

ShapedText PreparedTextCache::measure_impl(std::string_view text, TextFingerprint content,
                                        uint32_t font, float size, float width,
                                        TextMeasure measure) {
    const Key key{content, font, size, width_bucket(width),
                  measure ? Key::Kind::Callback : Key::Kind::Metrics, FontVariantNumeric::Normal};
    if (auto* entry = find(key, {})) return entry->shape;
    const float constraint = bucket_width(key.width_bucket);
    ShapedText shape{};
    if (measure) {
        shape = measure(text, font, size, constraint);
    } else if (!text.empty()) {
        ShapedTextRun run(text, glyph_advance(font, size), size * 1.2f, constraint);
        ShapedGlyph glyph{};
        while (run.next(glyph)) shape.w = std::max(shape.w, glyph.x + glyph.advance);
        shape.lines = run.line_ + 1;
        shape.h = static_cast<float>(shape.lines) * run.line_height_;
    }
    store(key, shape, {}, {});
    return shape;
}

PreparedTextCache::Entry* PreparedTextCache::find(const Key& key, std::string_view text) {
    for (size_t i = buckets_[bucket(key)]; i != none; i = entries_[i].bucket_next) {
        if (entries_[i].key == key && entries_[i].text == text) {
            ++hits_;
            promote(i);
            return &entries_[i];
        }
    }
    ++misses_;
    return nullptr;
}

void PreparedTextCache::store(const Key& key, ShapedText shape, PreparedTextHandle prepared,
                              std::string text) {
    if (entries_.empty()) return;
    const auto bucket_id = bucket(key);
    size_t index = size_;
    if (size_ < entries_.size()) {
        ++size_;
    } else {
        index = oldest_;
        size_t* link = &buckets_[bucket(entries_[index].key)];
        while (*link != index) link = &entries_[*link].bucket_next;
        *link = entries_[index].bucket_next;
    }
    Entry& entry = entries_[index];
    entry.key = key;
    entry.shape = shape;
    entry.prepared = std::move(prepared);
    entry.text = std::move(text);
    entry.bucket_next = buckets_[bucket_id];
    buckets_[bucket_id] = index;
    promote(index);
}

ShapedTextRun PreparedTextCache::shape(std::string_view text, TextFingerprint content,
                                    uint32_t font, float size, float width) {
    ShapedTextRun run(text, glyph_advance(font, size), size * 1.2f, bucket_width(width_bucket(width)));
    run.bounds_ = measure_impl(text, content, font, size, width, nullptr);
    return run;
}

PreparedTextHandle PreparedTextCache::prepare_fallback(std::string_view text, uint32_t font,
                                                       float size, float width) {
    auto prepared = std::make_shared<PreparedText>();
    if (text.empty()) return prepared;
    prepared->first_baseline = size * 0.9f;
    ShapedTextRun run(text, glyph_advance(font, size), size * 1.2f, width);
    ShapedGlyph glyph{};
    while (run.next(glyph)) {
        prepared->bounds.w = std::max(prepared->bounds.w, glyph.x + glyph.advance);
        prepared->glyphs.push_back(glyph);
    }
    prepared->bounds.lines = run.line_ + 1;
    prepared->bounds.h = static_cast<float>(run.line_ + 1) * run.line_height_;
    return prepared;
}

PreparedTextHandle PreparedTextCache::prepare(std::string_view text, uint32_t font,
                                              float size, float width, FontVariantNumeric numeric) {
    return prepare(text, TextFingerprint::of(text), font, size, width, numeric);
}

PreparedTextHandle PreparedTextCache::prepare(std::string_view text, TextFingerprint content,
                                              uint32_t font, float size, float width,
                                              FontVariantNumeric numeric) {
    const bool native = backend_ == TextBackend::Native;
    const Key key{content, font, size, native ? std::bit_cast<uint32_t>(width) : width_bucket(width),
                  Key::Kind::Prepared, numeric};
    if (auto* entry = find(key, text)) return entry->prepared;
    const float constraint = native ? width : bucket_width(key.width_bucket);
    auto prepared = backend_ == TextBackend::Native
        ? prepare_native_text(text, font, size, constraint, numeric)
        : prepare_fallback(text, font, size, constraint);
    store(key, prepared->bounds, prepared, std::string(text));
    return prepared;
}

#if defined(__APPLE__) || defined(_WIN32) || defined(KOVAR_HAVE_GTK4)
namespace {

using PlatformShaper = decltype(&shape_platform_text);

class TextEngine {
public:
    PreparedTextHandle prepare(std::string_view text, uint32_t font, float size, float width,
                               FontVariantNumeric numeric, PlatformShaper shaper) {
        Job job([=] { return shaper(text, font, size, width, numeric); });
        auto result = job.get_future();
        {
            std::lock_guard lock(mutex_);
            jobs_.push_back(std::move(job));
        }
        ready_.notify_one();
        return result.get();
    }

    ~TextEngine() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        ready_.notify_one();
        thread_.join();
    }

private:
    using Job = std::packaged_task<PreparedTextHandle()>;
    std::mutex mutex_;
    std::condition_variable ready_;
    bool stopping_ = false;
    std::deque<Job> jobs_;
    std::thread thread_{[this] {
        std::unique_lock lock(mutex_);
        while (true) {
            ready_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return;
            auto job = std::move(jobs_.front());
            jobs_.pop_front();
            lock.unlock();
            job();
            lock.lock();
        }
    }};
};

TextEngine& text_engine() {
    static TextEngine engine;
    return engine;
}

} // namespace
#endif

#if defined(KOVAR_HAVE_GTK4)
PreparedTextHandle prepare_pango_text(std::string_view text, uint32_t font, float size, float width,
                                     FontVariantNumeric numeric) {
    return text_engine().prepare(text, font, size, width, numeric, shape_pango_text);
}
#endif

PreparedTextHandle prepare_native_text(std::string_view text, uint32_t font, float size, float width,
                                       FontVariantNumeric numeric) {
    if (!std::isfinite(size) || size <= 0 || std::isnan(width) || width < 0)
        throw std::invalid_argument("invalid prepared text dimensions");
#if defined(__APPLE__) || defined(_WIN32) || defined(KOVAR_HAVE_GTK4)
    if (auto prepared = text_engine().prepare(text, font, size, width, numeric, shape_platform_text))
        return prepared;
#endif
    return PreparedTextCache::prepare_fallback(text, font, size, width);
}

} // namespace kovar::ui
