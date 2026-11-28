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

} // namespace

int main() {
    try {
        data_table();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
