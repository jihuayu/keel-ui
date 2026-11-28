#include "keel/ui/workbench.hpp"
#include "keel/common/json.hpp"

#include <iostream>
#include <source_location>
#include <stdexcept>

using namespace keel::ui;

namespace {

void check(bool condition, std::source_location location = std::source_location::current()) {
    if (!condition) throw std::runtime_error("workbench check failed at line " + std::to_string(location.line()));
}

void check_budget(const SimWindow& window) {
    if (!window.frame_within_budget()) {
        throw std::runtime_error("workbench frame took " + std::to_string(window.frame_ms()) + " ms");
    }
}

class Orders : public VirtualDataSource {
public:
    size_t row_count() const override { return 120'000; }
    TableRowKey row_key(size_t row) const override { return ascending ? row : row_count() - 1 - row; }
    std::string cell(size_t row, size_t column) const override {
        ++reads;
        return std::to_string(row_key(row)) + ":" + std::to_string(column) + suffix;
    }
    bool sort(TableSort order) override {
        sorted = order;
        ascending = order.ascending;
        return true;
    }
    mutable size_t reads = 0;
    bool ascending = true;
    std::string suffix;
    std::optional<TableSort> sorted;
};

void data_table() {
    Orders source;
    SimWindow window({640, 432});
    const auto started = window.layout().root();
    {
        DataTable table(window, kNoNode, source, std::vector<TableColumn>(10'000, {"Order", 80}),
                        {640, 432});
        (void)window.commit();
        check(table.visible_rows() == WorkbenchRange{0, 17});
        check(table.visible_columns() == WorkbenchRange{0, 8});
        check(source.reads == 17 * 8);
        const auto first_row = window.layout().node(table.body()).first_child;
        const auto first_cell = window.layout().node(first_row).first_child;
        window.click_node(first_cell);
        check(table.selected(0));
        check(window.last_commit_relayout_nodes() == 0);
        table.select(100'000, TableSelection::Extend);
        check(table.selected(99'999) && !table.selected(100'001));
        table.select(99'999, TableSelection::Toggle);
        check(!table.selected(99'999));
        table.clear_selection();

        const auto header = window.layout().node(table.header()).first_child;
        window.click_node(header);
        check(source.sorted == TableSort{0, true});
        window.click_node(header);
        check(table.sort_order() == TableSort{0, false});
        check(table.resize_column(0, 160));
        check(table.visible_columns() == WorkbenchRange{0, 7});
        check(!table.resize_column(10'000, 1));

        double peak = 0;
        for (size_t i = 0; i < 72; ++i) {
            source.reads = 0;
            window.scroll_node(table.body(), i == 0 ? 300'016 : 1, i == 0 ? 1'200'011 : 105);
            check_budget(window);
            peak = std::max(peak, window.frame_ms());
            check(table.visible_rows().begin >= 50'000 && table.visible_rows().size() <= 18);
            check(table.visible_columns().begin > 3'000 && table.visible_columns().size() <= 9);
            check(source.reads == table.visible_rows().size() * table.visible_columns().size());
            check(window.last_commit_relayout_nodes() < 210);
            check(window.layout().node(table.header()).hitbox.rect.y == 0);
            check(window.layout().node(table.body()).first_child == first_row);
        }
        (void)window.frame([&] {
            source.suffix = "!";
            table.refresh();
        });
        check_budget(window);
        peak = std::max(peak, window.frame_ms());
        const auto columns = table.visible_columns();
        const auto rows = table.visible_rows();
        const auto cell = window.layout().node(first_row).first_child;
        check(window.layout().node(cell).text == source.cell(rows.begin, columns.begin));
        const auto page = table.page(110'000, 50, 7, 9);
        check(page.rows.size() == 50 && page.from == 110'050);
        check(page.rows.front().label == source.label(110'000));
        check(table.visible_rows() == rows && table.visible_columns() == columns);
        const auto trace = keel::common::JsonReader(window.trace_json()).read();
        check(trace.at("frame_within_budget").flag());
        std::cout << "DataTable peak frame " << peak << " ms\n";
    }
    (void)window.commit();
    check(window.layout().root() == started);
}

size_t subtree_size(const LayoutPipeline& layout, NodeId node) {
    size_t count = 1;
    for (auto child = layout.node(node).first_child; child; child = layout.node(child).next_sibling)
        count += subtree_size(layout, child);
    return count;
}

void dock_area() {
    SimWindow window({900, 600});
    NodeId focused = kNoNode;
    const DockFocusHooks focus{[&] { return focused; }, [&](NodeId id) { focused = id; }};
    {
        DockArea dock(window, kNoNode, {900, 600}, focus);
        const auto start = dock.root_group();
        const auto base = dock.add_tab(start, "Base", [](SimWindow& win, NodeId node) {
            win.create_node(node, {.primitive = PrimitiveKind::Input, .role = Role::TextBox, .name = "Query"});
        });
        const auto base_panel = dock.tab_panel(base);
        const auto input = window.layout().node(base_panel).first_child;
        const auto other = dock.add_tab(start, "Other");
        for (size_t i = 0; i < 256; ++i) dock.add_tab(start, "Hidden");
        (void)window.commit();
        check(dock.active_tab(start) == base);
        focused = input;
        check(window.click_by_role(Role::Tab, "Other"));
        check(dock.active_tab(start) == other && focused == dock.tab_panel(other));
        check(window.last_commit_mount_ops() == 4 && window.last_commit_relayout_nodes() == 0);
        check(!window.is_interactive(input));
        check(window.accessibility_tree_json().find("Query") == std::string::npos);
        window.input_text(input, "discarded");
        check(window.layout().node(input).text.empty());
        check(dock.activate(base) && focused == input && window.is_interactive(input));
        (void)window.commit();
        check(window.last_commit_mount_ops() == 4 && window.last_commit_relayout_nodes() == 0);

        const auto retained = subtree_size(window.layout(), dock.node());
        for (int i = 0; i < 50; ++i) {
            const auto left_right = dock.split(start, Direction::Row, false, 0.4f);
            check(left_right.has_value() && dock.pane_count() == 3);
            const auto sash = dock.sash_node(left_right->sash);
            const auto top_bottom = dock.split(left_right->group, Direction::Column, true);
            check(top_bottom.has_value() && dock.pane_count() == 5);
            const auto second_sash = dock.sash_node(top_bottom->sash);
            const auto temp = dock.add_tab(top_bottom->group, "Temporary");
            check(dock.drag_sash(left_right->sash, 23));
            (void)window.commit();
            check(window.layout().node(sash).bounds.x > 360);
            check(window.layout().node(second_sash).bounds.y > 290);
            check(dock.begin_drag(temp) && dock.drop(left_right->group));
            check(dock.pane_count() == 3 && !window.layout().contains(second_sash));
            check(window.click_by_role(Role::Button, "Close Temporary"));
            check(dock.pane_count() == 1 && !window.layout().contains(sash));
            (void)window.commit();
            check(subtree_size(window.layout(), dock.node()) == retained);
        }
        check(dock.begin_drag(other) && dock.drop(start, DockDrop::Bottom));
        const auto target = dock.group_of(other);
        check(target && *target != start && dock.active_tab(*target) == other);
        check(dock.move(other, start, base) && dock.pane_count() == 1);
        check(subtree_size(window.layout(), dock.node()) == retained);
        check(dock.close_group(start) && dock.pane_count() == 1 && dock.tab_count() == 0);
        (void)window.commit();
        check(subtree_size(window.layout(), dock.node()) == 4);
    }
    (void)window.commit();
    check(window.layout().root() == kNoNode);
}

} // namespace

int main() {
    try {
        data_table();
        dock_area();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
