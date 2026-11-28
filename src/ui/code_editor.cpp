#include "workbench_layout.hpp"

#include "../view_backend/utf8.hpp"

namespace keel::ui {
namespace {
using namespace workbench;
using view_backend::detail::valid_utf8;

bool utf8_boundary(std::string_view text, size_t offset) {
    return offset == text.size() || (offset < text.size() && (uint8_t(text[offset]) & 0xc0) != 0x80);
}

constexpr size_t chunk_bytes = 2048;

struct Chunk {
    using Ptr = std::unique_ptr<Chunk>;
    std::string text;
    std::vector<size_t> line_breaks;
    uint64_t priority;
    Ptr left, right;
    size_t bytes, breaks;

    Chunk(std::string_view content, uint64_t priority)
        : text(content), priority(priority), bytes(content.size()), breaks(0) {
        for (size_t i = 0; i < text.size(); ++i)
            if (text[i] == '\n') line_breaks.push_back(i);
        breaks = line_breaks.size();
    }
    static size_t size(const Ptr& node) { return node ? node->bytes : 0; }
    static size_t lines(const Ptr& node) { return node ? node->breaks : 0; }

    void update() {
        bytes = text.size() + size(left) + size(right);
        breaks = line_breaks.size() + lines(left) + lines(right);
    }
};

using Chunks = Chunk::Ptr;

Chunks join(Chunks a, Chunks b) {
    if (!a) return b;
    if (!b) return a;
    if (a->priority >= b->priority) {
        a->right = join(std::move(a->right), std::move(b));
        a->update();
        return a;
    }
    b->left = join(std::move(a), std::move(b->left));
    b->update();
    return b;
}

// Keep the prefix in tree and return the suffix. Allocate new boundary
// chunks before detaching any nodes so allocation failure preserves the tree.
Chunks cut(Chunks& tree, size_t offset) {
    if (!offset) return std::move(tree);
    if (offset == Chunk::size(tree)) return {};
    const auto left = Chunk::size(tree->left);
    const auto end = left + tree->text.size();
    if (offset < left) {
        auto suffix = cut(tree->left, offset);
        suffix.swap(tree->left);
        tree->update();
        tree.swap(suffix);
        return suffix;
    }
    if (offset > end) {
        auto suffix = cut(tree->right, offset - end);
        tree->update();
        return suffix;
    }
    if (offset == left) {
        auto suffix = std::move(tree);
        tree = std::move(suffix->left);
        suffix->update();
        return suffix;
    }
    if (offset == end) {
        auto suffix = std::move(tree->right);
        tree->update();
        return suffix;
    }
    const auto text = std::string_view(tree->text);
    auto before = std::make_unique<Chunk>(text.substr(0, offset - left), tree->priority);
    auto after = std::make_unique<Chunk>(text.substr(offset - left), tree->priority);
    before->left = std::move(tree->left);
    after->right = std::move(tree->right);
    before->update();
    after->update();
    tree = std::move(before);
    return after;
}

void append_slice(const Chunks& tree, size_t start, size_t end, std::string& out) {
    if (start == end) return;
    const auto left = Chunk::size(tree->left);
    const auto own_end = left + tree->text.size();
    if (start < left) append_slice(tree->left, start, std::min(end, left), out);
    if (start < own_end && end > left)
        out.append(tree->text, std::max(start, left) - left, std::min(end, own_end) - std::max(start, left));
    if (end > own_end) append_slice(tree->right, std::max(start, own_end) - own_end, end - own_end, out);
}

char byte_at(const Chunks& tree, size_t offset) {
    for (auto* chunk = tree.get();;) {
        const auto left = Chunk::size(chunk->left);
        if (offset < left) {
            chunk = chunk->left.get();
        } else {
            offset -= left;
            if (offset < chunk->text.size()) return chunk->text[offset];
            offset -= chunk->text.size();
            chunk = chunk->right.get();
        }
    }
}
}

struct TextRope::Impl {
    Chunks root;
    uint64_t sequence = 0;

    uint64_t priority() {
        // SplitMix64 keeps priorities independent of edit locality.
        uint64_t value = (sequence += 0x9e3779b97f4a7c15ULL);
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    Chunks build(std::string_view text) {
        Chunks result;
        while (!text.empty()) {
            auto length = std::min(text.size(), chunk_bytes);
            while (!utf8_boundary(text, length)) --length;
            auto chunk = std::make_unique<Chunk>(text.substr(0, length), priority());
            result = join(std::move(result), std::move(chunk));
            text.remove_prefix(length);
        }
        return result;
    }
};

TextRope::TextRope(std::string_view text) : impl_(std::make_unique<Impl>()) {
    if (!valid_utf8(text)) throw std::invalid_argument("invalid UTF-8 document");
    impl_->root = impl_->build(text);
}

TextRope::~TextRope() = default;
size_t TextRope::size() const noexcept { return Chunk::size(impl_->root); }
size_t TextRope::line_count() const noexcept { return Chunk::lines(impl_->root) + 1; }

size_t TextRope::line_start(size_t line) const {
    if (line == 0) return 0;
    if (line >= line_count()) throw std::out_of_range("document line");
    size_t offset = 0;
    for (auto* chunk = impl_->root.get();;) {
        const auto left = Chunk::lines(chunk->left);
        if (line <= left) {
            chunk = chunk->left.get();
        } else {
            line -= left;
            offset += Chunk::size(chunk->left);
            if (line <= chunk->line_breaks.size()) return offset + chunk->line_breaks[line - 1] + 1;
            line -= chunk->line_breaks.size();
            offset += chunk->text.size();
            chunk = chunk->right.get();
        }
    }
}

size_t TextRope::line_at(size_t offset) const {
    if (offset > size()) throw std::out_of_range("document offset");
    size_t line = 0;
    for (auto* chunk = impl_->root.get(); chunk;) {
        const auto left = Chunk::size(chunk->left);
        if (offset < left) {
            chunk = chunk->left.get();
        } else {
            offset -= left;
            line += Chunk::lines(chunk->left);
            if (offset <= chunk->text.size()) {
                line += std::lower_bound(chunk->line_breaks.begin(), chunk->line_breaks.end(), offset)
                        - chunk->line_breaks.begin();
                break;
            }
            offset -= chunk->text.size();
            line += chunk->line_breaks.size();
            chunk = chunk->right.get();
        }
    }
    return line;
}

bool TextRope::is_boundary(size_t offset) const {
    return offset == size() || (offset < size() && (uint8_t(byte_at(impl_->root, offset)) & 0xc0) != 0x80);
}

std::string TextRope::slice(TextRange range) const {
    if (range.end < range.begin || range.end > size()) throw std::out_of_range("document range");
    std::string out;
    out.reserve(range.end - range.begin);
    append_slice(impl_->root, range.begin, range.end, out);
    return out;
}

std::string TextRope::line(size_t line) const {
    const auto start = line_start(line);
    const bool terminated = line + 1 < line_count();
    auto text = slice({start, terminated ? line_start(line + 1) - 1 : size()});
    if (terminated && text.ends_with('\r')) text.pop_back();
    return text;
}

bool TextRope::replace(TextRange range, std::string_view text) {
    if (range.end < range.begin || !is_boundary(range.begin) || !is_boundary(range.end) ||
        !valid_utf8(text)) return false;
    if (text.size() > std::numeric_limits<size_t>::max() - (size() - (range.end - range.begin)))
        return false;
    auto replacement = impl_->build(text);
    auto& root = impl_->root;
    auto suffix = cut(root, range.end);
    try {
        auto removed = cut(root, range.begin);
        root = join(join(std::move(root), std::move(replacement)), std::move(suffix));
    } catch (...) {
        root = join(std::move(root), std::move(suffix));
        throw;
    }
    return true;
}

TextRange EditorSelection::range() const noexcept { return {std::min(anchor, cursor), std::max(anchor, cursor)}; }

namespace {
constexpr float gutter_padding = 12;
constexpr uint32_t editor_text = 0x172033ff, gutter_text = 0x526078ff;
constexpr uint32_t selected_bg = 0xcfe3ffff, preedit_bg = 0xe9ddffff;

struct EditorLine {
    NodeId row, gutter, body, caret;
    std::vector<NodeId> spans;
};

struct Preedit {
    TextRange range;
    std::string text;
    size_t caret = 0;
};

float fitted_font(float line_height) { return std::min(14.0f, line_height * 0.75f); }
}

struct CodeEditor::Impl {
    SimWindow& window;
    Viewport viewport;
    TextRope text;
    float line_height;
    NodeId root = kNoNode;
    double x = 0, y = 0;
    WorkbenchRange lines;
    EditorSelection selection;
    std::optional<Preedit> preedit;
    SyntaxHighlighter highlighter;
    std::vector<EditorLine> mounted;

    Impl(SimWindow& window, Viewport viewport, std::string_view text, float height)
        : window(window), viewport(viewport), text(text), line_height(height) {}
    ~Impl() { unmount(window, root); }

    [[nodiscard]] float advance(std::string_view text, FontToken font) const {
        return window.measure_text(text, font, fitted_font(line_height),
                                   std::numeric_limits<float>::infinity()).w;
    }
    void render();
    void render_line(EditorLine& row, size_t line, float width);
};

CodeEditor::CodeEditor(SimWindow& window, NodeId parent, Viewport viewport, std::string_view text,
                       float line_height)
    : impl_(std::make_unique<Impl>(window, viewport, text, line_height)) {
    validate_viewport(viewport);
    validate_extent(line_height);
    auto& editor = *impl_;
    editor.root = mount(window, parent, PrimitiveKind::Scroll, Role::TextBox, box(viewport.w, viewport.h),
                        {}, "Code editor");
    window.on(editor.root, EventKind::Scroll, [this](SimWindow&, const SimEvent& event) {
        scroll_to(impl_->x + event.dx, impl_->y + event.dy);
    });
    editor.render();
}
CodeEditor::~CodeEditor() = default;

void CodeEditor::Impl::render() {
    y = scroll_offset(y, double(text.line_count()) * line_height, viewport.h);
    x = std::isnan(x) ? 0.0 : std::clamp(x, 0.0, double(std::numeric_limits<float>::max()));
    lines = fixed_window(text.line_count(), line_height, y, viewport.h);
    auto style = box(viewport.w, viewport.h);
    style.composite.scroll_y = lines.size() ? static_cast<float>(y - double(lines.begin) * line_height) : 0;
    patch(window, root, style);
    while (mounted.size() > lines.size()) {
        window.remove_node(mounted.back().row);
        mounted.pop_back();
    }
    const auto numbers = std::to_string(text.line_count());
    const float gutter_width = std::min(viewport.w, gutter_padding + advance(numbers, FontToken::TabularNums));
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i == mounted.size()) {
            EditorLine row{};
            row.row = mount(window, root, PrimitiveKind::View, Role::Row, {});
            row.gutter = mount(window, row.row, PrimitiveKind::Text, Role::Text, {});
            row.body = mount(window, row.row, PrimitiveKind::Scroll, Role::Group, {});
            row.caret = mount(window, row.body, PrimitiveKind::Overlay, Role::None, {});
            mounted.push_back(std::move(row));
        }
        render_line(mounted[i], lines.begin + i, gutter_width);
    }
}

void CodeEditor::Impl::render_line(EditorLine& row, size_t line, float gutter_width) {
    patch(window, row.row, box(viewport.w, line_height, Direction::Row));
    auto gutter = box(gutter_width, line_height);
    gutter.font_token = static_cast<uint32_t>(FontToken::TabularNums);
    gutter.font_size = fitted_font(line_height);
    gutter.paint.bg = 0xf1f5f9ff;
    gutter.paint.color = gutter_text;
    gutter.padding.left = std::min(gutter_padding / 2, gutter_width);
    patch(window, row.gutter, gutter);
    window.set_text(row.gutter, std::to_string(line + 1));

    const auto start = text.line_start(line);
    auto content = text.line(line);
    auto tokens = highlighter ? highlighter(line, content) : std::vector<SyntaxSpan>{};
    const auto original_end = start + content.size();
    const auto local = [&](size_t value) { return std::clamp(value, start, original_end) - start; };
    auto selected = TextRange{local(selection.range().begin), local(selection.range().end)};
    const bool show_preedit = preedit && text.line_at(preedit->range.begin) == line;
    const bool show_cursor = !preedit && text.line_at(selection.cursor) == line;
    size_t caret = local(selection.cursor);
    if (show_preedit) {
        const auto begin = local(preedit->range.begin);
        content.replace(begin, local(preedit->range.end) - begin, preedit->text);
        selected = {begin, begin + preedit->text.size()};
        caret = begin + preedit->caret;
        tokens.clear();
    }
    auto body_style = box(viewport.w - gutter_width, line_height, Direction::Row);
    body_style.composite.scroll_x = static_cast<float>(x);
    patch(window, row.body, body_style);

    std::vector<size_t> stops{0, content.size(), selected.begin, selected.end};
    if (show_cursor || show_preedit) stops.push_back(caret);
    size_t last = 0;
    for (auto& token : tokens) {
        const auto range = token.bytes;
        if (range.begin < last || range.begin >= range.end ||
            !utf8_boundary(content, range.begin) || !utf8_boundary(content, range.end)) {
            token.bytes = {};
            continue;
        }
        last = range.end;
        stops.push_back(range.begin);
        stops.push_back(range.end);
    }
    std::sort(stops.begin(), stops.end());
    stops.erase(std::unique(stops.begin(), stops.end()), stops.end());

    size_t span = 0, token = 0;
    float position = 0, caret_x = 0;
    for (size_t i = 1; i < stops.size(); ++i) {
        const auto begin = stops[i - 1];
        const auto part = std::string_view(content).substr(begin, stops[i] - begin);
        auto style = box(advance(part, FontToken::Mono) + 0.001f, line_height);
        style.font_token = static_cast<uint32_t>(FontToken::Mono);
        style.font_size = fitted_font(line_height);
        while (token < tokens.size() && tokens[token].bytes.end <= begin) ++token;
        style.paint.color = token < tokens.size() && tokens[token].bytes.begin <= begin ? tokens[token].color : editor_text;
        style.paint.bg = begin >= selected.begin && begin < selected.end
            ? (show_preedit ? preedit_bg : selected_bg) : 0;
        if (span == row.spans.size())
            row.spans.push_back(mount(window, row.body, PrimitiveKind::Text, Role::Text, style));
        patch(window, row.spans[span], style);
        window.set_text(row.spans[span++], part);
        position += style.width;
        if (stops[i] == caret) caret_x = position;
    }
    while (row.spans.size() > span) {
        window.remove_node(row.spans.back());
        row.spans.pop_back();
    }
    auto caret_style = positioned({caret_x, 0, (show_cursor || show_preedit) ? 1.0f : 0.0f, line_height});
    caret_style.paint.bg = editor_text;
    patch(window, row.caret, caret_style);
}

void CodeEditor::resize(Viewport viewport) {
    validate_viewport(viewport);
    impl_->viewport = viewport;
    impl_->render();
}

void CodeEditor::scroll_to(double x, double y) {
    impl_->x = x;
    impl_->y = y;
    impl_->render();
}

void CodeEditor::highlight_with(SyntaxHighlighter highlighter) {
    impl_->highlighter = std::move(highlighter);
    impl_->render();
}

const TextRope& CodeEditor::buffer() const noexcept { return impl_->text; }
EditorSelection CodeEditor::selection() const noexcept { return impl_->selection; }

bool CodeEditor::set_selection(EditorSelection selection) {
    auto& editor = *impl_;
    if (editor.preedit || !editor.text.is_boundary(selection.anchor) ||
        !editor.text.is_boundary(selection.cursor)) return false;
    editor.selection = selection;
    editor.render();
    return true;
}

bool CodeEditor::edit(TextRange range, std::string_view text) {
    auto& editor = *impl_;
    if (editor.preedit || !editor.text.replace(range, text)) return false;
    const auto cursor = range.begin + text.size();
    editor.selection = {cursor, cursor};
    editor.render();
    return true;
}

bool CodeEditor::insert_text(std::string_view text) { return edit(selection().range(), text); }

bool CodeEditor::begin_composition() {
    if (impl_->preedit) return false;
    impl_->preedit = Preedit{selection().range(), {}, 0};
    impl_->render();
    return true;
}

bool CodeEditor::update_composition(std::string_view text, std::optional<size_t> caret) {
    if (!impl_->preedit || text.find_first_of("\r\n") != text.npos || !valid_utf8(text) ||
        !utf8_boundary(text, caret.value_or(text.size()))) return false;
    impl_->preedit->text.assign(text);
    impl_->preedit->caret = caret.value_or(text.size());
    impl_->render();
    return true;
}

bool CodeEditor::commit_composition(std::string_view text) {
    auto& editor = *impl_;
    if (!editor.preedit || !editor.text.replace(editor.preedit->range, text)) return false;
    const auto cursor = editor.preedit->range.begin + text.size();
    editor.preedit.reset();
    editor.selection = {cursor, cursor};
    editor.render();
    return true;
}

bool CodeEditor::cancel_composition() {
    if (!impl_->preedit) return false;
    impl_->preedit.reset();
    impl_->render();
    return true;
}

bool CodeEditor::composing() const noexcept { return impl_->preedit.has_value(); }
WorkbenchRange CodeEditor::visible_lines() const noexcept { return impl_->lines; }
NodeId CodeEditor::node() const noexcept { return impl_->root; }

} // namespace keel::ui
