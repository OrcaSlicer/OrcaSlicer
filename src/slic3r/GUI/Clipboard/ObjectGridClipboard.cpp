#include "SelectionClipboardFilaments.hpp"
#include "SelectionClipboardTransport.hpp"
#include "SelectionClipboardUI.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectTable.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/Plater.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>

#include <wx/event.h>
#include <wx/grid.h>
#include <wx/log.h>
#include <wx/string.h>

namespace Slic3r::GUI {

namespace {

constexpr char table_clipboard_tag[] = "ORCA_TABLE_CELL_1";
constexpr size_t table_cell_limit = 64U * 1024U;

std::optional<wxString> paste_cell_value(ObjectGridTable::ObjectGridCol& column, int col, std::string_view bytes,
                                        std::string_view filament_data, wxWindow* parent)
{
    wxString value = wxString::FromUTF8(bytes.data(), bytes.size());
    if (!bytes.empty() && value.empty())
        return {};
    if (column.type == coBool) {
        if (value != "0" && value != "1")
            return {};
    } else if (column.type == coInt || column.type == coEnum) {
        long index;
        if (!value.ToLong(&index) || index < 0 || index > std::numeric_limits<int>::max())
            return {};
        if (column.type == coEnum) {
            if (col == ObjectGridTable::col_filaments) {
                if (index < 1)
                    return {};
                auto source = decode_clipboard_filaments(filament_data);
                if (!source || size_t(index) > source->size())
                    return {};
                const auto target = clipboard_project_filaments(*wxGetApp().preset_bundle);
                // Slot identity is unambiguous in the same ordered catalog, even for duplicate colours.
                --index;
                if (*source != target) {
                    const int from = static_cast<int>(index);
                    const ClipboardFilamentReferences references{{from}, {}};
                    const auto mapping = clipboard_filament_mapping(parent, references, *source, target);
                    if (!mapping || !mapping->count(from))
                        return {};
                    index = mapping->at(from);
                }
            }
            if (index >= column.choice_count)
                return {};
            value = column.choices[index];
        }
    } else if (column.type == coFloat || column.type == coPercent) {
        if (column.type == coPercent && value.EndsWith("%"))
            value.RemoveLast();
        double numeric;
        if (!value.ToCDouble(&numeric) || !std::isfinite(numeric) ||
            std::abs(numeric) > std::numeric_limits<float>::max() ||
            (column.type == coPercent && (numeric < 0 || numeric > 100)))
            return {};
        value = wxString::Format("%.17g", numeric);
    }
    return value;
}

// The grid formats numbers to two decimals, indents part names and draws checkboxes as icons.
bool cell_has_value(ObjectGridTable& table, int row, int col, const wxString& value)
{
    const auto& entry  = *table.get_grid_row(row - 1);
    const auto& column = *table.get_grid_col(col);
    if (col == ObjectGridTable::col_name)
        return entry.name.value == into_u8(value);
    if (col == ObjectGridTable::col_filaments) {
        const int index = std::max(1, entry.filaments.value) - 1;
        return index < column.choice_count && column.choices[index] == value;
    }
    if (column.type == coBool)
        return table.GetValueAsBool(row, col) == (value == "1");
    if (column.type == coFloat || column.type == coPercent) {
        double number;
        return value.ToDouble(&number) && table.GetValueAsDouble(row, col) == number;
    }
    return table.GetValue(row, col) == value;
}

} // namespace

wxGridBlockCoords ObjectGrid::clipboard_block() const
{
    const wxGridBlocks blocks = GetSelectedBlocks();
    if (blocks.begin() != blocks.end())
        return *blocks.begin();
    return {GetGridCursorRow(), GetGridCursorCol(), GetGridCursorRow(), GetGridCursorCol()};
}

void ObjectGrid::OnKeyDown(wxKeyEvent& event)
{
    if (!event.CmdDown() || IsCellEditControlShown()) {
        event.Skip();
        return;
    }
    switch (event.GetKeyCode()) {
    case 'c':
    case 'C':
        copy_cell_to_clipboard();
        break;
    case 'v':
    case 'V':
        paste_cell_from_clipboard();
        break;
    default:
        event.Skip();
        break;
    }
}

void ObjectGrid::copy_cell_to_clipboard()
{
    const auto block = clipboard_block();
    const int row = block.GetTopRow();
    const int col = block.GetLeftCol();
    if (row < 1 || row >= GetNumberRows() || col < 0 || col >= GetNumberCols())
        return;
    if (row != block.GetBottomRow() || col != block.GetRightCol()) {
        wxLogWarning(_L("Copying multiple cells is not supported."));
        return;
    }
    const auto blocks = GetSelectedBlocks();
    auto block_it = blocks.begin();
    if (block_it != blocks.end() && ++block_it != blocks.end()) {
        wxLogWarning(_L("Copying multiple cells is not supported."));
        return;
    }

    auto* table = static_cast<ObjectGridTable*>(GetTable());
    const auto& column = *table->get_grid_col(col);
    if (!column.b_editable)
        return;
    auto& grid_row = *table->get_grid_row(row - 1);
    if (column.b_for_object && grid_row.row_type == ObjectGridTable::row_volume)
        return;
    ConfigOption& option = grid_row[static_cast<ObjectGridTable::GridColType>(col)];
    std::string value;
    std::string filaments;
    if (col == ObjectGridTable::col_filaments) {
        value = std::to_string(std::max(1, option.getInt()));
        filaments = encode_clipboard_filaments(clipboard_project_filaments(*wxGetApp().preset_bundle));
    } else if (col == ObjectGridTable::col_brim_type) {
        value = std::to_string(static_cast<int>(static_cast<const ConfigOptionEnum<BrimType>&>(option).value));
    } else if (column.type == coString) {
        value = static_cast<const ConfigOptionString&>(option).value;
    } else if (column.type == coFloat || column.type == coPercent) {
        value = float_to_string_decimal_point(table->GetValueAsDouble(row, col), -1, true);
    } else {
        value = option.serialize();
    }
    const std::string payload = column.key + '\n' + filaments + '\n' + value;
    if (payload.size() <= table_cell_limit &&
        !publish_clipboard_transfer(table_clipboard_tag, [payload] { return std::optional<std::string>(payload); }))
        show_error(this, _L("OrcaSlicer could not write to the system clipboard."));
}

void ObjectGrid::paste_cell_from_clipboard()
{
    if (read_clipboard_transfer_metadata() != table_clipboard_tag)
        return;
    const auto payload = read_clipboard_transfer_payload();
    if (!payload || payload->size() > table_cell_limit)
        return;
    const auto key_end = payload->find('\n');
    if (key_end == std::string::npos)
        return;
    const auto filament_end = payload->find('\n', key_end + 1);
    if (filament_end == std::string::npos)
        return;
    const std::string_view data(*payload);
    const auto key = data.substr(0, key_end);
    const auto filaments = data.substr(key_end + 1, filament_end - key_end - 1);
    const auto cell = data.substr(filament_end + 1);

    auto* table = static_cast<ObjectGridTable*>(GetTable());
    const auto block = clipboard_block();
    const int col = block.GetLeftCol();
    if (col < 0 || col >= GetNumberCols())
        return;
    auto& column = *table->get_grid_col(col);
    std::set<int> rows;
    const auto collect = [&](const wxGridBlockCoords& range) {
        if (range.GetLeftCol() != col || range.GetRightCol() != col || column.key != key)
            return false;
        for (int row = std::max(1, range.GetTopRow()); row <= range.GetBottomRow() && row < GetNumberRows(); ++row)
            if (!IsReadOnly(row, col) &&
                (!column.b_for_object || table->get_grid_row(row - 1)->row_type == ObjectGridTable::row_object))
                rows.insert(row);
        return true;
    };
    const auto blocks = GetSelectedBlocks();
    bool same_column = true;
    if (blocks.begin() == blocks.end())
        same_column = collect(block);
    else
        for (const auto& range : blocks)
            if (!collect(range)) {
                same_column = false;
                break;
            }
    if (!same_column) {
        wxLogWarning(_L("One cell can only be copied to one or more cells in the same column."));
        return;
    }
    if (rows.empty() || !column.b_editable)
        return;
    const auto value = paste_cell_value(column, col, cell, filaments, this);
    if (!value)
        return;
    std::optional<Plater::TakeSnapshot> snapshot;
    for (const int row : rows) {
        if (cell_has_value(*table, row, col, *value))
            continue;
        if (!snapshot)
            snapshot.emplace(wxGetApp().plater(), _u8L("Paste settings"));
        table->SetValue(row, col, *value);
        table->OnCellValueChanged(row, col);
    }
    if (snapshot)
        ForceRefresh();
}

} // namespace Slic3r::GUI
