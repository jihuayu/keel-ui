#include "prepared_text_platform.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "prepared_text_dwrite.hpp"

#include <algorithm>
#include <climits>
#include <cmath>
#include <limits>

namespace kovar::ui {
namespace {

template<class T>
std::shared_ptr<T> own(T* pointer) {
    return {pointer, [](T* value) { if (value) value->Release(); }};
}

// DirectWrite resolves shaping, fallback fonts, wrapping, and bidi positions
// when the text engine records these runs.
class RunRecorder final : public IDWriteTextRenderer {
public:
    DirectWriteRuns runs;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWritePixelSnapping) &&
            iid != __uuidof(IDWriteTextRenderer)) return E_NOINTERFACE;
        *result = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs_; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* value) override {
        *value = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* value) override {
        *value = {1, 0, 0, 1, 0, 0};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* value) override {
        *value = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE mode,
                                           const DWRITE_GLYPH_RUN* run,
                                           const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
        try {
            if (run->glyphCount == 0) return S_OK;
            run->fontFace->AddRef();
            DirectWriteRun copy{.face = own(run->fontFace), .x = x, .y = y, .size = run->fontEmSize,
                                .sideways = run->isSideways, .bidi_level = run->bidiLevel,
                                .measuring_mode = mode};
            copy.indices.assign(run->glyphIndices, run->glyphIndices + run->glyphCount);
            if (run->glyphAdvances)
                copy.advances.assign(run->glyphAdvances, run->glyphAdvances + run->glyphCount);
            if (run->glyphOffsets)
                copy.offsets.assign(run->glyphOffsets, run->glyphOffsets + run->glyphCount);
            runs.push_back(std::move(copy));
            return S_OK;
        } catch (const std::bad_alloc&) {
            return E_OUTOFMEMORY;
        }
    }
    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL,
                                               IUnknown*) override {
        return S_OK;
    }

private:
    ULONG refs_ = 1; // The recorder lives for the synchronous Draw call.
};

} // namespace

PreparedTextHandle shape_platform_text(std::string_view text, uint32_t font, float size, float width,
                                       FontVariantNumeric numeric) {
    auto prepared = std::make_shared<PreparedText>();
    prepared->format = PreparedTextFormat::DirectWrite;
    if (text.empty()) return prepared;
    if (text.size() > INT_MAX) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    if (length == 0) return {};
    std::wstring utf16(length, L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
                             utf16.data(), length)) return {};

    static const auto factory = [] {
        IDWriteFactory* value = nullptr;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(&value));
        return own(value);
    }();
    if (!factory) return {};
    IDWriteTextFormat* raw_format = nullptr;
    const auto weight = font == 2 || font == 3 ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL;
    if (FAILED(factory->CreateTextFormat(font == 4 ? L"Consolas" : L"Segoe UI", nullptr, weight,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        size, L"", &raw_format))) return {};
    const auto format = own(raw_format);
    format->SetWordWrapping(std::isfinite(width) ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    IDWriteTextLayout* raw_layout = nullptr;
    constexpr float unbounded = std::numeric_limits<float>::max();
    if (FAILED(factory->CreateTextLayout(utf16.data(), length, format.get(),
                                         std::isfinite(width) ? width : unbounded,
                                         unbounded, &raw_layout))) return {};
    const auto layout = own(raw_layout);
    if (numeric == FontVariantNumeric::TabularNums) {
        IDWriteTypography* raw_typography = nullptr;
        if (FAILED(factory->CreateTypography(&raw_typography))) return {};
        const auto typography = own(raw_typography);
        typography->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1});
        typography->AddFontFeature({DWRITE_FONT_FEATURE_TAG_KERNING, 0});
        layout->SetTypography(typography.get(), {0, static_cast<UINT32>(length)});
    }
    DWRITE_TEXT_METRICS metrics{};
    RunRecorder recorder;
    if (FAILED(layout->GetMetrics(&metrics)) || FAILED(layout->Draw(nullptr, &recorder, 0, 0))) return {};
    std::vector<DWRITE_LINE_METRICS> lines(metrics.lineCount);
    UINT32 line_count = 0;
    if (!lines.empty() && SUCCEEDED(layout->GetLineMetrics(lines.data(), metrics.lineCount, &line_count)))
        prepared->first_baseline = lines.front().baseline;
    prepared->bounds = {metrics.widthIncludingTrailingWhitespace, metrics.height, metrics.lineCount};
    prepared->platform_runs = std::make_shared<const DirectWriteRuns>(std::move(recorder.runs));
    return prepared;
}

} // namespace kovar::ui
