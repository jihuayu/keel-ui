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

using DockPaneId = uint64_t;
using DockTabId = uint64_t;
using DockContent = std::function<void(SimWindow&, NodeId)>;

enum class DockDrop { Into, Left, Right, Top, Bottom };

struct DockSplit {
    DockPaneId sash, group;
};

struct DockFocusHooks {
    std::function<NodeId()> current;
    std::function<void(NodeId)> request;
};

class DockArea {
public:
    DockArea(SimWindow& window, NodeId parent, Viewport viewport, DockFocusHooks focus = {});
    ~DockArea();
    DockArea(const DockArea&) = delete;
    DockArea& operator=(const DockArea&) = delete;

    void resize(Viewport viewport);
    [[nodiscard]] DockPaneId root_group() const noexcept;
    // Row splits allocate left/right panes, Column splits top/bottom panes.
    std::optional<DockSplit> split(DockPaneId group, Direction axis, bool before = false,
                                   float first_fraction = 0.5f);
    bool resize_sash(DockPaneId sash, float first_fraction);
    bool drag_sash(DockPaneId sash, float delta);
    // Mounts the content once per group placement. Keep application state in
    // the caller so it survives moves between groups.
    DockTabId add_tab(DockPaneId group, std::string title, DockContent content = {});
    bool activate(DockTabId tab, bool restore_focus = true);
    bool close(DockTabId tab);
    bool close_group(DockPaneId group);
    bool move(DockTabId tab, DockPaneId group, std::optional<DockTabId> before = {});
    bool begin_drag(DockTabId tab);
    void cancel_drag() noexcept;
    bool drop(DockPaneId group, DockDrop target = DockDrop::Into);

    [[nodiscard]] std::optional<DockTabId> active_tab(DockPaneId group) const;
    [[nodiscard]] std::optional<DockPaneId> group_of(DockTabId tab) const;
    [[nodiscard]] NodeId tab_panel(DockTabId tab) const;
    [[nodiscard]] NodeId sash_node(DockPaneId sash) const;
    [[nodiscard]] NodeId node() const noexcept;
    [[nodiscard]] size_t pane_count() const noexcept;
    [[nodiscard]] size_t tab_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace keel::ui
