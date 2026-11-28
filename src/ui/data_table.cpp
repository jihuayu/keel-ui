#include "workbench_layout.hpp"

#include <set>

namespace keel::ui {
namespace {
using namespace workbench;

struct MountedRow {
    NodeId node;
    std::vector<NodeId> cells;
};
}

struct DataTable::Impl {
    SimWindow& window;
    VirtualDataSource& source;
    std::vector<TableColumn> columns;
    Viewport viewport;
    float row_height, header_height;
    NodeId root = kNoNode, header = kNoNode, body = kNoNode;
    double x = 0, y = 0;
    std::vector<double> column_edges;
    WorkbenchRange rows, cols;
    std::vector<NodeId> headers;
    std::vector<MountedRow> body_rows;
    std::optional<TableSort> sort;
    std::set<TableRowKey> keys, excluded;
    std::optional<size_t> anchor, cursor;

    Impl(SimWindow& window, VirtualDataSource& source, std::vector<TableColumn> columns,
         Viewport viewport, float row_height, float header_height)
        : window(window), source(source), columns(std::move(columns)), viewport(viewport),
          row_height(row_height), header_height(header_height) {}
    ~Impl() { unmount(window, root); }

    void index_columns() {
        column_edges.assign(1, 0);
        for (const auto& column : columns) column_edges.push_back(column_edges.back() + column.width);
    }

    WorkbenchRange column_window() const {
        const auto first = std::upper_bound(column_edges.begin(), column_edges.end(), x) - 1;
        if (viewport.w == 0) return {size_t(first - column_edges.begin()), size_t(first - column_edges.begin())};
        const auto last = std::lower_bound(first, column_edges.end(), x + viewport.w);
        return {size_t(first - column_edges.begin()),
                std::min(columns.size(), size_t(last - column_edges.begin()))};
    }

    bool in_range(size_t row) const {
        return cursor && row >= std::min(*anchor, *cursor) && row <= std::max(*anchor, *cursor);
    }

    bool selected(size_t row, TableRowKey key) const {
        return keys.contains(key) || (in_range(row) && !excluded.contains(key));
    }

    void paint_row(size_t index) {
        const auto& row = body_rows[index];
        const auto logical = rows.begin + index;
        auto style = window.layout().node(row.node).style;
        style.paint.bg = selected(logical, source.row_key(logical)) ? 0xdbeafeff : 0;
        patch(window, row.node, style);
    }

    void render();
    bool sort_by(size_t column);
    void select(size_t row, TableSelection mode);
};

DataTable::DataTable(SimWindow& window, NodeId parent, VirtualDataSource& source,
                     std::vector<TableColumn> columns, Viewport viewport,
                     float row_height, float header_height)
    : impl_(std::make_unique<Impl>(window, source, std::move(columns), viewport, row_height, header_height)) {
    auto& t = *impl_;
    validate_viewport(viewport);
    validate_extent(row_height);
    validate_extent(header_height);
    for (const auto& column : t.columns) validate_extent(column.width);
    t.index_columns();
    t.root = mount(window, parent, PrimitiveKind::View, Role::Table, box(viewport.w, viewport.h));
    t.header = mount(window, t.root, PrimitiveKind::Scroll, Role::Row, {});
    t.body = mount(window, t.root, PrimitiveKind::Scroll, Role::Group, {});
    window.on(t.body, EventKind::Scroll, [this](SimWindow&, const SimEvent& event) {
        scroll_to(impl_->x + event.dx, impl_->y + event.dy);
    });
    t.render();
}

DataTable::~DataTable() = default;

void DataTable::Impl::render() {
    const float head = std::min(header_height, viewport.h);
    const float body_height = viewport.h - head;
    const size_t count = source.row_count();
    x = scroll_offset(x, column_edges.back(), viewport.w);
    y = scroll_offset(y, double(count) * row_height, body_height);
    rows = fixed_window(count, row_height, y, body_height);
    cols = column_window();

    patch(window, root, box(viewport.w, viewport.h));
    auto head_style = box(viewport.w, head, Direction::Row);
    head_style.paint.bg = 0xf1f5f9ff;
    head_style.composite.scroll_x = static_cast<float>(x - column_edges[cols.begin]);
    patch(window, header, head_style);
    auto body_style = box(viewport.w, body_height);
    body_style.composite.scroll_x = head_style.composite.scroll_x;
    body_style.composite.scroll_y = rows.size() ? static_cast<float>(y - double(rows.begin) * row_height) : 0;
    patch(window, body, body_style);

    while (headers.size() > cols.size()) {
        window.remove_node(headers.back());
        headers.pop_back();
    }
    for (size_t i = 0; i < cols.size(); ++i) {
        const auto column = cols.begin + i;
        auto style = box(columns[column].width, head);
        style.paint.color = 0x172033ff;
        if (i == headers.size()) {
            headers.push_back(mount(window, header, PrimitiveKind::Text, Role::ColumnHeader, style));
            window.on(headers.back(), EventKind::Click, [this, i](SimWindow&, const SimEvent&) {
                sort_by(cols.begin + i);
            });
        }
        patch(window, headers[i], style);
        auto title = columns[column].title;
        if (sort && sort->column == column) title += sort->ascending ? " ↑" : " ↓";
        window.set_text(headers[i], title);
    }

    while (body_rows.size() > rows.size()) {
        window.remove_node(body_rows.back().node);
        body_rows.pop_back();
    }
    const float row_width = static_cast<float>(column_edges[cols.end] - column_edges[cols.begin]);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto row = rows.begin + i;
        auto style = box(row_width, row_height, Direction::Row);
        style.paint.bg = selected(row, source.row_key(row)) ? 0xdbeafeff : 0;
        if (i == body_rows.size()) {
            const auto node = mount(window, body, PrimitiveKind::View, Role::Row, style);
            body_rows.push_back({node, {}});
            window.on(node, EventKind::Click, [this, i](SimWindow&, const SimEvent&) {
                select(rows.begin + i, TableSelection::Replace);
            });
        }
        auto& mounted = body_rows[i];
        patch(window, mounted.node, style);
        while (mounted.cells.size() > cols.size()) {
            window.remove_node(mounted.cells.back());
            mounted.cells.pop_back();
        }
        for (size_t j = 0; j < cols.size(); ++j) {
            const auto column = cols.begin + j;
            auto cell_style = box(columns[column].width, row_height);
            cell_style.paint.color = 0x172033ff;
            if (j == mounted.cells.size()) {
                mounted.cells.push_back(mount(window, mounted.node, PrimitiveKind::Text, Role::Cell, cell_style));
                window.on(mounted.cells.back(), EventKind::Click, [this, i](SimWindow&, const SimEvent&) {
                    select(rows.begin + i, TableSelection::Replace);
                });
            }
            auto cell = mounted.cells[j];
            patch(window, cell, cell_style);
            window.set_text(cell, source.cell(row, column));
        }
    }
}

void DataTable::resize(Viewport viewport) {
    validate_viewport(viewport);
    impl_->viewport = viewport;
    refresh();
}

void DataTable::scroll_to(double x, double y) {
    impl_->x = x;
    impl_->y = y;
    refresh();
}

void DataTable::refresh() { impl_->render(); }

bool DataTable::resize_column(size_t column, float width) {
    auto& t = *impl_;
    if (column >= t.columns.size() || !std::isfinite(width) || width <= 0) return false;
    t.columns[column].width = width;
    t.index_columns();
    refresh();
    return true;
}

bool DataTable::Impl::sort_by(size_t column) {
    if (column >= columns.size() || !columns[column].sortable) return false;
    const TableSort order{column, !sort || sort->column != column || !sort->ascending};
    if (!source.sort(order)) return false;
    sort = order;
    anchor.reset();
    cursor.reset();
    excluded.clear();
    render();
    return true;
}

void DataTable::Impl::select(size_t row, TableSelection mode) {
    if (row >= source.row_count()) return;
    const auto key = source.row_key(row);
    if (mode == TableSelection::Replace) {
        keys.clear();
        excluded.clear();
        cursor.reset();
        keys.insert(key);
    } else if (mode == TableSelection::Toggle) {
        if (selected(row, key)) {
            keys.erase(key);
            if (in_range(row)) excluded.insert(key);
        } else {
            excluded.erase(key);
            keys.insert(key);
        }
    } else {
        if (!anchor) anchor = row;
        cursor = row;
        excluded.clear();
    }
    if (!cursor) anchor = row;
    for (size_t i = 0; i < rows.size(); ++i) paint_row(i);
}

bool DataTable::sort_by(size_t column) { return impl_->sort_by(column); }

void DataTable::select(size_t row, TableSelection mode) { impl_->select(row, mode); }

void DataTable::clear_selection() {
    auto& t = *impl_;
    t.keys.clear();
    t.excluded.clear();
    t.anchor.reset();
    t.cursor.reset();
    for (size_t i = 0; i < t.rows.size(); ++i) t.paint_row(i);
}

bool DataTable::selected(size_t row) const {
    const auto& t = *impl_;
    return row < t.source.row_count() && t.selected(row, t.source.row_key(row));
}

AgentVirtualPage DataTable::page(size_t from, size_t limit, uint32_t template_id, uint32_t slot) const {
    AgentVirtualPage page;
    auto& source = impl_->source;
    const auto count = source.row_count();
    if (from >= count || limit == 0) return page;
    const auto end = from + std::min(limit, count - from);
    page.rows.reserve(end - from);
    for (size_t i = from; i < end; ++i)
        page.rows.push_back({template_id, slot, source.label(i), {}});
    if (end < count) page.from = end;
    return page;
}

NodeId DataTable::node() const noexcept { return impl_->root; }
NodeId DataTable::header() const noexcept { return impl_->header; }
NodeId DataTable::body() const noexcept { return impl_->body; }
WorkbenchRange DataTable::visible_rows() const noexcept { return impl_->rows; }
WorkbenchRange DataTable::visible_columns() const noexcept { return impl_->cols; }
std::optional<TableSort> DataTable::sort_order() const noexcept { return impl_->sort; }

} // namespace keel::ui
