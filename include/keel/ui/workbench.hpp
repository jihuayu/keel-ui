#pragma once

#include "keel/ui/sim_window.hpp"

namespace keel::ui {

struct WorkbenchRange {
    size_t begin = 0, end = 0;
    [[nodiscard]] size_t size() const noexcept { return end - begin; }
    bool operator==(const WorkbenchRange&) const = default;
};

using TableRowKey = uint64_t;

struct TableSort {
    size_t column;
    bool ascending = true;
    bool operator==(const TableSort&) const = default;
};

struct TableColumn {
    std::string title;
    float width = 120;
    bool sortable = true;
};

// The provider defines the current row order and supplies cells on demand.
// Keys identify the same logical row across sorting and source updates.
class VirtualDataSource {
public:
    virtual ~VirtualDataSource() = default;
    [[nodiscard]] virtual size_t row_count() const = 0;
    [[nodiscard]] virtual TableRowKey row_key(size_t row) const = 0;
    [[nodiscard]] virtual std::string cell(size_t row, size_t column) const = 0;
    [[nodiscard]] virtual std::string label(size_t row) const { return cell(row, 0); }
    // Return true after publishing a new order. Remote sources can publish
    // later and the caller can then refresh the table.
    virtual bool sort(TableSort order) { (void)order; return false; }
};

enum class TableSelection { Replace, Toggle, Extend };

class DataTable {
public:
    // The window and source outlive the table. Mutations run on the UI thread.
    DataTable(SimWindow& window, NodeId parent, VirtualDataSource& source,
              std::vector<TableColumn> columns, Viewport viewport,
              float row_height = 24, float header_height = 24);
    ~DataTable();
    DataTable(const DataTable&) = delete;
    DataTable& operator=(const DataTable&) = delete;

    void resize(Viewport viewport);
    void scroll_to(double x, double y);
    void refresh();
    bool resize_column(size_t column, float width);
    bool sort_by(size_t column);
    void select(size_t row, TableSelection mode = TableSelection::Replace);
    void clear_selection();
    [[nodiscard]] bool selected(size_t row) const;
    // Can be used as the backing read for AgentMount::virtual_page.
    [[nodiscard]] AgentVirtualPage page(size_t from, size_t limit, uint32_t template_id,
                                        uint32_t structural_slot_id) const;
    [[nodiscard]] NodeId node() const noexcept;
    [[nodiscard]] NodeId header() const noexcept;
    [[nodiscard]] NodeId body() const noexcept;
    [[nodiscard]] WorkbenchRange visible_rows() const noexcept;
    [[nodiscard]] WorkbenchRange visible_columns() const noexcept;
    [[nodiscard]] std::optional<TableSort> sort_order() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::ui
