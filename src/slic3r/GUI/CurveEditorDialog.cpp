#include "CurveEditorDialog.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <wx/colour.h>
#include <wx/clipbrd.h>
#include <wx/dc.h>
#include <wx/dcclient.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/event.h>
#include <wx/filedlg.h>
#include <wx/gdicmn.h>
#include <wx/grid.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/recguard.h>
#include <wx/scrolwin.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/spinbutt.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/textentry.h>
#include <wx/tglbtn.h>
#include <wx/toplevel.h>
#include <wx/window.h>
#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#endif
#include "libslic3r/CurveModel.hpp"
#include "libslic3r/AppConfig.hpp"
#include "CurveEditorPanel.hpp"
#include "CurveEditorUtils.hpp"
#include "format.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "KeyChord.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/StaticBox.hpp"
#include "Widgets/TextInput.hpp"

namespace Slic3r::GUI {
namespace {

bool read_number(wxString text, double& value)
{
    return CurveModel::read_number(into_u8(text), value);
}

void size_editor_button(Button& button, int horizontal_padding = 5)
{
    // Button retains its own minimum and padding in pixels, outside wx's DPI scaling.
    button.SetMinSize(wxDefaultSize);
    button.SetFont(Label::Body_12);
    button.SetCornerRadius(button.FromDIP(4));
    int spacing = 0;
    if (button.GetType() == ButtonType::Icon) {
        spacing = button.GetLabel().empty() ? 0 : button.FromDIP(4);
        button.SetIconSpacing(spacing);
        button.SetPaddingSize(button.FromDIP(wxSize(horizontal_padding, 5)));
    }
    button.SetMinSize(wxSize(button.GetMinSize().x + spacing, button.FromDIP(26)));
}

// Native grid header bevels ignore the dialog's border colour on Windows.
template<class Header>
class FlatGridHeaderRenderer : public Header
{
public:
    void DrawBorder(const wxGrid& grid, wxDC& dc, wxRect& rect) const override
    {
        dc.SetPen(wxPen(grid.GetGridLineColour(), 1));
        dc.DrawLine(rect.GetRight(), rect.GetTop(), rect.GetRight(), rect.GetBottom());
        dc.DrawLine(rect.GetLeft(), rect.GetBottom(), rect.GetRight(), rect.GetBottom());
        rect.Deflate(1);
    }

    void DrawHighlighted(const wxGrid& grid, wxDC& dc, wxRect& rect, int, int) const override
    {
        DrawBorder(grid, dc, rect);
    }
};

class FlatGridAttributes : public wxGridCellAttrProvider
{
public:
    const wxGridColumnHeaderRenderer& GetColumnHeaderRenderer(int) override { return m_column; }
    const wxGridRowHeaderRenderer& GetRowHeaderRenderer(int) override { return m_row; }
    const wxGridCornerHeaderRenderer& GetCornerRenderer() override { return m_corner; }

private:
    FlatGridHeaderRenderer<wxGridColumnHeaderRenderer> m_column;
    FlatGridHeaderRenderer<wxGridRowHeaderRenderer> m_row;
    FlatGridHeaderRenderer<wxGridCornerHeaderRenderer> m_corner;
};

#ifdef __WXMSW__
// Windows gives a window the DPI of the display that has the largest part of it, so a rescaled
// rect left mostly on another display changes the DPI back. Move it only then, into the display.
void keep_on_display(wxRect& rect, int display, const wxSize& min_size)
{
    if (display == wxNOT_FOUND || wxDisplay::GetFromRect(rect) == display)
        return;
    const wxRect area = wxDisplay(unsigned(display)).GetClientArea();
    // A dialog larger than its display has no use, the content scrolls. A rect that fits the area
    // is inside it after the clamp, hence owned by the display.
    rect.SetSize(wxSize(std::max(min_size.x, std::min(rect.width, area.width)),
                        std::max(min_size.y, std::min(rect.height, area.height))));
    rect.x = std::max(area.x, std::min(rect.x, area.GetRight() + 1 - rect.width));
    rect.y = std::max(area.y, std::min(rect.y, area.GetBottom() + 1 - rect.height));
    if (wxDisplay::GetFromRect(rect) == display)
        return;
    // Only a minimum size larger than the area overflows it, and the left/top aligned rect puts the
    // overflow on a neighbour that got the largest part. Try the overflow on the other side, which may
    // have a smaller neighbour or none, keeping the title bar on a display. Else keep left/top.
    const wxPoint aligned = rect.GetPosition();
    const wxPoint opposite(rect.width > area.width ? area.GetRight() + 1 - rect.width : aligned.x,
                           rect.height > area.height ? area.GetBottom() + 1 - rect.height : aligned.y);
    for (const wxPoint& position : {wxPoint(opposite.x, aligned.y), wxPoint(aligned.x, opposite.y), opposite}) {
        rect.SetPosition(position);
        if (position != aligned && wxDisplay::GetFromRect(rect) == display &&
            wxDisplay::GetFromPoint(wxPoint(std::max(rect.x, area.x), rect.y)) != wxNOT_FOUND)
            return;
    }
    rect.SetPosition(aligned);
}
#endif

} // namespace

CurveEditorDialog::CurveEditorDialog(wxWindow* parent, const wxString& title, const wxString& help_text,
                                     const CurveEditorAppearance& appearance, std::unique_ptr<CurveModel> model,
                                     std::string geometry_key)
    : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
      m_appearance(appearance), m_model(std::move(model)), m_geometry_key(std::move(geometry_key))
{
    SetBackgroundColour(*wxWHITE);

    // Give every panel a palette background before creating widgets in it. The dark-mode walk
    // recolours only palette colours, and Orca widgets copy their parent's background.
    auto new_panel = [](wxWindow* parent) {
        auto* panel = new wxPanel(parent);
        panel->SetBackgroundColour(*wxWHITE);
        return panel;
    };
    auto* main_sizer = new wxBoxSizer(wxVERTICAL);
    m_content = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_content->SetBackgroundColour(*wxWHITE);
    m_content->SetMinSize(FromDIP(wxSize(260, 80)));
    m_content->SetScrollRate(FromDIP(10), FromDIP(10));
    auto* footer = new_panel(this);
    auto* actions_area = new_panel(footer);
    m_actions_panel = new_panel(actions_area);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    m_help = new wxStaticText(m_content, wxID_ANY, help_text);
    auto* help = m_help;
    help->SetFont(Label::Body_14);
    help->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#262E30")));
    help->Wrap(FromDIP(870));
    sizer->Add(help, 0, wxEXPAND | wxTOP | wxLEFT | wxRIGHT, FromDIP(15));
    sizer->AddSpacer(FromDIP(10));
    m_header_sizer = new wxBoxSizer(wxVERTICAL);
    m_header = new_panel(m_content);
    m_header->Hide();
    m_header_sizer->Add(m_header, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
    m_note = new wxStaticText(m_content, wxID_ANY, wxEmptyString);
    m_note->SetFont(Label::Body_12);
    m_note->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#6B6B6B")));
    m_note->Hide();
    m_header_sizer->Add(m_note, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
    // From the help text's left edge to the table's right one.
    auto* header_row = new wxBoxSizer(wxHORIZONTAL);
    header_row->Add(m_header_sizer, 1, wxLEFT, FromDIP(15));
    header_row->AddSpacer(FromDIP(10));
    sizer->Add(header_row, 0, wxEXPAND);

    auto* editors = new wxBoxSizer(wxHORIZONTAL);
    auto* plot_panel = new_panel(m_content);
    auto* table_panel = m_table_panel = new_panel(m_content);
    auto* plot_sizer = new wxBoxSizer(wxVERTICAL);
    auto* table_sizer = new wxBoxSizer(wxVERTICAL);
    editors->Add(plot_panel, 1, wxEXPAND | wxRIGHT, FromDIP(12));
    editors->Add(table_panel, 0, wxALIGN_TOP);
    sizer->Add(editors, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));

    m_chart = new CurveEditorPanel(plot_panel, appearance, m_model->view_limits());
    m_chart->SetBackgroundColour(*wxWHITE);
    m_chart->SetFont(Label::Body_12);
    m_chart->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#363636")));
    m_chart->before_drag = [this] { finish_edit(); update_preview(); };
    // Dragging refreshes only the graph. What depends on the rows, such as whether a point can be added, follows here.
    m_chart->after_drag = [this] { update_preview(); };
    m_chart->on_select = [this](int row) {
        m_grid->SetGridCursor(row, 0);
        if (m_table_panel->IsShown()) m_grid->MakeCellVisible(row, 0);
    };
    m_chart->on_move = [this](int row, double x, double y) { move_point(row, x, y); };
    auto change_view = [this](const CurveEditorView& view) {
        const auto& current = m_chart->view();
        if (view.min_x == current.min_x && view.max_x == current.max_x &&
            view.min_y == current.min_y && view.max_y == current.max_y) return;
        m_chart->set_view(view);
        sync_chart_range();
    };
    m_chart->on_pan = [this, change_view](double x_offset, double y_offset) {
        const auto& view = m_chart->view();
        change_view(m_model->panned_view(view, x_offset, y_offset));
    };
    m_chart->on_zoom = [this, change_view](double steps, bool vertical, double anchor) {
        // Bound the exponent so large wheel events cannot overflow the scale factor.
        const double factor = std::pow(1.1, -std::clamp(steps, -1000.0, 1000.0));
        change_view(m_model->zoomed_view(m_chart->view(), factor, anchor, vertical));
    };
    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) { m_chart->finish_drag(); event.Skip(); });
    Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { m_chart->finish_drag(); event.Skip(); }, wxID_CANCEL);
    SetEscapeId(wxID_CANCEL);
    // Bound after DPIDialog's own hook, so this one runs first and decides what Escape does.
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& event) {
        if (event.GetKeyCode() == WXK_ESCAPE) {
            if (CurveEditorUtils::cancel_cell_edit(*m_grid)) return;
            m_chart->finish_drag();
            if (IsModal()) EndModal(wxID_CANCEL);
            else Close();
            return;
        }
        if ((event.GetKeyCode() == 'V' || event.GetKeyCode() == 'v') && event.CmdDown() && !event.AltDown() && !event.ShiftDown() && m_chart->HasFocus()) {
            paste_points();
            return;
        }
        // A cell or a field being edited undoes its own text.
        const auto step = CurveEditorUtils::history_step(event);
        if (step != CurveEditorUtils::HistoryStep::None && dynamic_cast<wxTextEntry*>(FindFocus()) == nullptr) {
            step_history(step);
            return;
        }
        event.Skip();
    });
    plot_sizer->Add(m_chart, 1, wxEXPAND);

    auto make_button = [this](wxWindow* button_parent, const wxString& label) {
        auto* button = new Button(button_parent, label);
        button->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
        size_editor_button(*button);
        rescale_on_change(button, [button] {
            button->Rescale();
            size_editor_button(*button);
        });
        return button;
    };

    auto* range_panel = new_panel(plot_panel);
    auto* range_sizer = new wxBoxSizer(wxVERTICAL);
    auto* ranges = m_ranges = new wxFlexGridSizer(4, FromDIP(6), FromDIP(8));
    ranges->AddGrowableCol(1, 1);
    ranges->AddGrowableCol(2, 1);
    auto* apply_btn_sizer = new wxBoxSizer(wxHORIZONTAL);

    auto add_title = [range_panel, ranges](const wxString& label) {
        auto* title = new wxStaticText(range_panel, wxID_ANY, label);
        title->SetFont(Label::Body_12);
        title->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#363636")));
        ranges->Add(title);
    };

    add_title(_L("Visible range"));
    add_title(_L("Minimum"));
    add_title(_L("Maximum"));
    ranges->AddSpacer(0);
    for (int axis = 0; axis < 2; ++axis) {
        auto* range_label = m_range_labels[axis] =
            new wxStaticText(range_panel, wxID_ANY, axis == 0 ? appearance.x_label : appearance.y_label);
        range_label->SetFont(Label::Body_12);
        range_label->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#363636")));
        ranges->Add(range_label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
        for (int bound = 0; bound < 2; ++bound) {
            const int index = axis * 2 + bound;
            auto* field = new TextInput(range_panel, "", "", "", wxDefaultPosition, FromDIP(wxSize(78, -1)), wxTE_PROCESS_ENTER);
            auto* text = field->GetTextCtrl();
            text->SetFont(Label::Body_12);
            // Recompute the text size without the minimum retained from TextInput's default font.
            text->SetInitialSize(wxDefaultSize);
            const wxSize field_size(FromDIP(78), std::max(FromDIP(26), text->GetSize().y + FromDIP(8)));
            field->SetMinSize(field_size);
            field->SetSize(field_size);
            m_range_fields[index] = field;
            field->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { apply_chart_range(); });
            field->GetTextCtrl()->Bind(wxEVT_KEY_DOWN, [this, index](wxKeyEvent& event) {
                if (event.GetKeyCode() == WXK_UP || event.GetKeyCode() == WXK_DOWN)
                    step_chart_range(index, event.GetKeyCode() == WXK_UP ? 1 : -1);
                else
                    event.Skip();
            });
            // Keep the styled input and its raw text: a native double spin control
            // can silently replace invalid text on focus loss before Apply validates it.
            // The native Windows default height is twice the scrollbar height and would stretch the entire row.
            const wxSize arrow_size(FromDIP(18), field_size.y);
            auto* arrows = new wxSpinButton(range_panel, wxID_ANY, wxDefaultPosition, arrow_size, wxSP_VERTICAL);
            m_range_arrows[index] = arrows;
            arrows->SetMinSize(arrow_size);
            arrows->SetRange(-1, 1);
            arrows->SetValue(0);
            arrows->Bind(wxEVT_SPIN_UP, [this, index](wxSpinEvent& event) {
                event.Veto(); // Keep the arrows centred for repeated clicks in either direction.
                step_chart_range(index, 1);
            });
            arrows->Bind(wxEVT_SPIN_DOWN, [this, index](wxSpinEvent& event) {
                event.Veto();
                step_chart_range(index, -1);
            });
            auto* input = new wxBoxSizer(wxHORIZONTAL);
            input->Add(field, 1, wxEXPAND);
            input->Add(arrows, 0, wxEXPAND | wxLEFT, FromDIP(2));
            ranges->Add(input, 1, wxEXPAND);
        }
        if (axis == 0)
            ranges->Add(apply_btn_sizer, 0, wxEXPAND | wxLEFT, FromDIP(5));
        else
            ranges->AddSpacer(0);
    }

    update_range_tooltips();
    auto* apply_range = make_button(range_panel, _L("Apply"));
    apply_range->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { apply_chart_range(); });
    apply_btn_sizer->Add(apply_range, 1, wxEXPAND);

    range_sizer->Add(ranges, 0, wxEXPAND);
    m_range_status = new wxStaticText(range_panel, wxID_ANY, wxEmptyString);
    m_range_status->SetFont(Label::Body_12);
    m_range_status->SetForegroundColour(wxColour("#E14747"));
    m_range_status->Hide();
    range_sizer->Add(m_range_status, 0, wxEXPAND | wxTOP, FromDIP(8));
    range_panel->SetSizer(range_sizer);
    range_panel->Hide();

    auto* view_actions = new wxBoxSizer(wxHORIZONTAL);
    auto make_view_checkbox = [this, plot_panel, view_actions](const wxString& label, bool checked, int spacing) {
        auto* checkbox = new CheckBox(plot_panel);
        rescale_on_change(checkbox, [checkbox] { checkbox->Rescale(); });
        checkbox->SetName(label);
        checkbox->SetValue(checked);
        auto* text = new wxStaticText(plot_panel, wxID_ANY, label);
        text->SetFont(Label::Body_12);
        text->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#363636")));
        // Give label clicks the same event and keyboard focus as the checkbox.
        text->Bind(wxEVT_LEFT_UP, [checkbox](wxMouseEvent&) {
            checkbox->SetFocus();
            checkbox->SetValue(!checkbox->GetValue());
            wxCommandEvent event(wxEVT_TOGGLEBUTTON, checkbox->GetId());
            event.SetEventObject(checkbox);
            event.SetInt(checkbox->GetValue());
            checkbox->ProcessWindowEvent(event);
        });
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(checkbox, 0, wxALIGN_CENTER_VERTICAL);
        row->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(4));
        view_actions->Add(row, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(spacing));
        return checkbox;
    };
    auto* show_range = make_view_checkbox(_L("Show range"), false, 0);
    show_range->Bind(wxEVT_TOGGLEBUTTON, [this, range_panel](wxCommandEvent& event) {
        event.Skip();
        range_panel->Show(event.IsChecked());
        // Reuse the content's size handler to update orientation and scrollbars.
        m_content->SendSizeEvent();
    });
    auto* show_table = make_view_checkbox(_L("Show table"), true, 12);
    show_table->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& event) {
        event.Skip();
        finish_edit();
        update_preview();
        m_table_panel->Show(event.IsChecked());
        m_content->SendSizeEvent();
        if (event.IsChecked() && m_grid->GetGridCursorRow() >= 0)
            m_grid->MakeCellVisible(m_grid->GetGridCursorRow(), m_grid->GetGridCursorCol());
    });
    const bool touchpad_enabled = wxGetApp().app_config && wxGetApp().app_config->get_bool("curve_editor_touchpad_controls");
    auto* touchpad = make_view_checkbox(_L("Touchpad"), touchpad_enabled, 12);
    const wxString touchpad_help = _L("Touchpad: two-finger scroll moves the graph in both directions.\n"
                                    "Pinch zooms both axes around the pointer.");
    touchpad->SetToolTip(touchpad_help);
    const bool automatic_touchpad = m_chart->has_automatic_touchpad_controls();
    view_actions->GetItem(view_actions->GetItemCount() - 1)->Show(!automatic_touchpad);
    m_chart->set_touchpad_controls(automatic_touchpad ? false : touchpad_enabled);
    touchpad->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& event) {
        event.Skip();
        m_chart->set_touchpad_controls(event.IsChecked());
        if (wxGetApp().app_config)
            wxGetApp().app_config->set("curve_editor_touchpad_controls", event.IsChecked() ? "1" : "0");
    });
    auto make_action_button = [this](wxWindow* parent, const wxString& label, const wxString& icon,
                                     int horizontal_padding = 5) {
        auto* button = new Button(parent, label, icon, 0, 16);
        button->SetStyle(ButtonStyle::Regular, ButtonType::Icon);
        size_editor_button(*button, horizontal_padding);
        rescale_on_change(button, [button, horizontal_padding] {
            button->Rescale();
            size_editor_button(*button, horizontal_padding);
        });
        return button;
    };
    const wxString ctrl = wxString::FromUTF8(KeyChord::modifier_name(wxMOD_CONTROL));
    const wxString shift = wxString::FromUTF8(KeyChord::modifier_name(wxMOD_SHIFT));
    const auto shortcut_help = [](int key, const wxString& action) {
        // TRN %1% is a keyboard shortcut, such as Ctrl+Z, %2% is what it does.
        return format_wxstr(_L("%1%: %2%"), wxString::FromUTF8(KeyChord{key, wxMOD_CONTROL}.display()), action);
    };
    const wxString controls_help = wxString::Format(
        // TRN The four %s are names of modifier keys, in this order: Shift (move vertically), Ctrl (zoom horizontally),
        // then Ctrl and Shift (zoom vertically). Ctrl is the Command key on macOS. Keep the placeholders in this order.
        _L("Drag a point to move it, or edit its values in the table.\n\n"
           "Mouse wheel: move horizontally.\n"
           "%s + mouse wheel: move vertically.\n"
           "%s + mouse wheel: zoom horizontally.\n"
           "%s + %s + mouse wheel: zoom vertically.\n\n"
           "Show range: enter exact bounds and press Enter or Apply.\n"
           "Show table: show or hide the point values.\n"
           "Reset View: show the full curve.\n"
           "Reset to defaults: restore the model's default points."), shift, ctrl, ctrl, shift) + "\n\n" +
        _L("Middle mouse button: drag to pan both axes.") + "\n\n" +
        shortcut_help('Z', _L("Undo")) + "\n" + shortcut_help('Y', _L("Redo")) + "\n\n" + touchpad_help;
    auto* help_button = make_action_button(m_actions_panel, wxEmptyString, "thermal_question");
    help_button->SetName(_L("Graph controls"));
    help_button->SetToolTip(controls_help);
    help_button->Bind(wxEVT_BUTTON, [this, controls_help](wxCommandEvent&) {
        MessageDialog dialog(this, controls_help, _L("Graph controls"), wxOK | wxICON_INFORMATION);
        dialog.ShowModal();
    });
    auto* reset_view = make_action_button(m_actions_panel, _L("Reset View"), "design_zoom");
    reset_view->SetToolTip(_L("Reset View") + "\n" + _L("Show the full curve."));
    reset_view->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        finish_edit();
        update_preview();
        fit_chart();
    });
    plot_sizer->Add(view_actions, 0, wxEXPAND | wxTOP, FromDIP(8));
    plot_sizer->Add(range_panel, 0, wxEXPAND | wxTOP, FromDIP(8));

    auto* grid_frame = new StaticBox(table_panel);
    grid_frame->SetCornerRadius(FromDIP(4));
    grid_frame->SetBorderWidth(FromDIP(1));
    grid_frame->SetBorderColorNormal(wxColour("#DFDFDF"));
    grid_frame->Bind(wxEVT_DPI_CHANGED, [grid_frame](wxDPIChangedEvent& event) {
        grid_frame->SetCornerRadius(grid_frame->FromDIP(4));
        grid_frame->SetBorderWidth(grid_frame->FromDIP(1));
        event.Skip();
    });
    auto* grid_sizer = new wxBoxSizer(wxVERTICAL);
    m_grid = new wxGrid(grid_frame, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_grid->SetFont(Label::Body_12);
    m_grid->SetDefaultCellFont(Label::Body_12);
    m_grid->CreateGrid(0, 2);
    m_grid->SetSelectionMode(wxGrid::wxGridSelectRows);
    m_grid->GetTable()->SetAttrProvider(new FlatGridAttributes);
    m_grid->SetLabelFont(Label::Body_12);
    m_grid->SetColLabelValue(0, appearance.x_label);
    m_grid->SetColLabelValue(1, appearance.y_label);
    update_grid_metrics();
    m_grid->DisableDragRowSize();
    m_grid->Bind(wxEVT_GRID_CELL_CHANGED, [this](wxGridEvent& event) { update_preview(); event.Skip(); });
    m_grid->Bind(wxEVT_GRID_SELECT_CELL, [this](wxGridEvent& event) {
        // wxGrid commits an open edit only after announcing the new cell (e.g. from a row label click).
        // Commit it first: the preview it refreshes would otherwise select the previous row again.
        finish_edit();
        // Moving the grid cursor (including from the graph) doesn't select a row by itself.
        m_grid->SelectRow(event.GetRow());
        m_chart->select_point(event.GetRow());
        event.Skip();
    });
    m_grid->GetGridWindow()->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        event.Skip();
        fit_grid_columns();
    });
    grid_sizer->Add(m_grid, 1, wxEXPAND | wxALL, FromDIP(2));
    grid_frame->SetSizer(grid_sizer);
    table_sizer->Add(grid_frame, 1, wxEXPAND);
    auto* csv_actions = new wxBoxSizer(wxHORIZONTAL);
    csv_actions->AddStretchSpacer();
    auto* paste_button = make_action_button(table_panel, _L("Paste"), "menu_paste", 10);
    paste_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { paste_points(); });
    csv_actions->Add(paste_button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    auto* export_button = m_export_csv = make_action_button(table_panel, _L("Export CSV"), "design_export", 10);
    export_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { export_csv(); });
    export_button->SetToolTip(_L("Export the current points to CSV. This does not save changes to the preset."));
    auto* import_button = make_action_button(table_panel, _L("Import CSV"), "menu_load", 10);
    import_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { import_csv(); });
    const wxString point_limit = wxString::Format(_L("Maximum number of points: %d."), int(m_model->maximum_point_count()));
    import_button->SetToolTip(_L("Import points from two CSV columns in table order. Comma or semicolon separators are supported.") +
                             "\n" + point_limit);
    csv_actions->Add(export_button, 0, wxALIGN_CENTER_VERTICAL);
    csv_actions->Add(import_button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
    table_sizer->Add(csv_actions, 0, wxEXPAND | wxTOP, FromDIP(6));

    auto* actions = new wxBoxSizer(wxHORIZONTAL);
    auto add_button = [this, actions, make_action_button](const wxString& label, const wxString& icon, auto handler) {
        auto* button = make_action_button(m_actions_panel, label, icon);
        button->Bind(wxEVT_BUTTON, handler);
        actions->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
        return button;
    };
    m_add_point = add_button(_L("Add point"), "param_add", [this](wxCommandEvent&) {
        finish_edit();
        auto rows = read_rows();
        if (rows.empty()) {
            const auto seeds = m_model->seed_rows();
            if (seeds.size() <= m_model->maximum_point_count()) load_points(seeds);
        } else if (int row = m_grid->GetGridCursorRow() + 1; m_model->insert_point(rows, row)) {
            // The model chooses the place: in an interval, or beside a lone point on either side.
            m_grid->InsertRows(row);
            m_grid->SetCellValue(row, 0, wxString::FromUTF8(rows[row].first));
            m_grid->SetCellValue(row, 1, wxString::FromUTF8(rows[row].second));
            m_grid->SetGridCursor(row, 0);
            if (m_table_panel->IsShown()) m_grid->MakeCellVisible(row, 0);
        }
        // Also when nothing was added: the edit committed above may have left no room for a point.
        update_preview();
    });
    m_add_point->SetToolTip(point_limit);
    m_remove_point = add_button(_L("Remove point"), "param_remove", [this](wxCommandEvent&) {
        finish_edit();
        const int row = m_grid->GetGridCursorRow();
        if (row >= 0 && row < m_grid->GetNumberRows()) {
            m_grid->DeleteRows(row);
            if (m_grid->GetNumberRows() > 0)
                m_grid->SetGridCursor(std::min(row, m_grid->GetNumberRows() - 1), 0);
        }
        update_preview();
    });
    m_reset = add_button(_L("Reset to defaults"), "reset_gray", [this](wxCommandEvent&) {
        finish_edit();
        load_points(m_model->default_rows());
        update_replaced_preview();
    });
    actions->Add(reset_view, 0, wxALIGN_CENTER_VERTICAL);
    actions->Add(help_button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(12));
    m_actions_panel->SetSizerAndFit(actions);
    actions_area->SetMinSize(actions->GetMinSize());
    plot_panel->SetMinSize(wxSize(std::max(m_chart->GetMinSize().x, actions->GetMinSize().x), -1));
    actions_area->Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
        event.Skip();
        layout_actions();
    });

    m_status = new wxStaticText(plot_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                              wxST_WRAP | wxST_NO_AUTORESIZE);
    m_status->SetMinSize(wxSize(1, -1));
    m_status->SetFont(Label::Body_12);
    m_status->SetForegroundColour(wxColour("#E14747"));
    m_status->Hide();
    plot_sizer->Insert(1, m_status, 0, wxEXPAND | wxTOP, FromDIP(6));

    plot_panel->SetSizer(plot_sizer);
    table_panel->SetSizer(table_sizer);
    m_content->SetSizer(sizer);
    m_content->Bind(wxEVT_SIZE, [this, editors, plot_panel, help](wxSizeEvent& event) {
        event.Skip();
        if (m_layout_depth != 0) return;
        const int width = m_content->GetClientSize().x;
        // Wrap retains the original text. Resetting the label would leave it
        // unwrapped when wxWidgets skips wrapping again at the same width.
        // Native static text adds a pixel to its measured width on Windows.
        help->Wrap(std::max(FromDIP(240), width - FromDIP(30) - 1));
        const bool header_beside = m_header_sizer->GetOrientation() == wxHORIZONTAL;
        const int header_width = header_beside ? m_header->GetBestSize().x + FromDIP(10) : 0;
        m_note->Wrap(std::max(FromDIP(240), width - FromDIP(15) - FromDIP(10) - 1 - header_width));
        editors->SetOrientation(wxHORIZONTAL);
        auto* plot_item = editors->GetItem(plot_panel);
        auto* table_item = editors->GetItem(m_table_panel);
        plot_item->SetFlag(m_table_panel->IsShown() ? wxEXPAND | wxRIGHT : wxEXPAND);
        table_item->SetFlag(wxALIGN_TOP);
        // Keep the table's headers readable; stack the panels when both no longer fit.
        if (m_table_panel->IsShown() && width < editors->GetMinSize().x + FromDIP(20)) {
            editors->SetOrientation(wxVERTICAL);
            plot_item->SetFlag(wxEXPAND | wxBOTTOM);
            table_item->SetFlag(wxEXPAND);
        }
        layout_content();
    });
    main_sizer->Add(m_content, 1, wxEXPAND);
    // Keep all actions on the same row and outside the scrollable content.
    auto* footer_sizer = new wxBoxSizer(wxHORIZONTAL);
    footer_sizer->Add(actions_area, 1, wxEXPAND | wxRIGHT, FromDIP(12));
    auto* dialog_buttons = new DialogButtons(footer, {"OK", "Cancel"});
    m_ok = dialog_buttons->GetOK();
    // DialogButtons handles DPI changes itself, but its buttons' focus borders follow the theme.
    for (Button* button : std::array{dialog_buttons->GetOK(), dialog_buttons->GetCANCEL()})
        if (button) m_theme_rescales.push_back([button] { button->Rescale(); });
    footer_sizer->Add(dialog_buttons, 0, wxEXPAND);
    footer->SetSizer(footer_sizer);
    main_sizer->Add(footer, 0, wxEXPAND | wxLEFT, FromDIP(10));
    SetSizerAndFit(main_sizer);
    wxGetApp().UpdateDlgDarkUI(this);
    update_grid_colours();

    Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        finish_edit();
        std::vector<double> x, y;
        if (!read_points(x, y)) return;
        m_model->accept_rows(read_rows());
        EndModal(wxID_OK);
    }, wxID_OK);

    load_points(m_model->rows());
    update_preview();
    fit_chart();
    fit_in_display(*this, ClientToWindowSize(FromDIP(wxSize(920, 440))));
    layout_content();
    CentreOnParent();
    if (wxGetApp().window_pos_restore(this, m_geometry_key)) {
        wxSize size = GetSize();
        size.IncTo(GetMinSize());
        SetSize(size);
        wxGetApp().window_pos_sanitize(this);
        // Sanitizing can shrink the requested rect below the enforced minimum size.
        // Move the actual window fully onto the display after that size is enforced.
        const int display_index = wxDisplay::GetFromWindow(this);
        const wxRect area = wxDisplay(display_index == wxNOT_FOUND ? 0u : static_cast<unsigned>(display_index)).GetClientArea();
        const wxRect rect = GetScreenRect();
        Move(wxPoint(std::clamp(rect.x, area.x, std::max(area.x, area.GetRight() + 1 - rect.width)),
                     std::clamp(rect.y, area.y, std::max(area.y, area.GetBottom() + 1 - rect.height))));
    }
}

void CurveEditorDialog::rescale_on_change(wxWindow* widget, std::function<void()> rescale)
{
    // Orca widgets rasterise their icons and pick theme-dependent styles when rescaled.
    // Rescale each one on DPI changes, and again when the theme changes.
    widget->Bind(wxEVT_DPI_CHANGED, [rescale](wxDPIChangedEvent& event) {
        rescale();
        event.Skip();
    });
    m_theme_rescales.push_back(std::move(rescale));
}

bool CurveEditorDialog::swap_model(std::unique_ptr<CurveModel>& model)
{
    // Ended later, a drag would be recorded in the history of the other model.
    m_chart->finish_drag();
    finish_edit();
    std::vector<double> x, y;
    if (!read_points(x, y)) return false;
    m_model->accept_rows(read_rows());
    std::swap(m_model, model);
    load_model();
    return true;
}

bool CurveEditorDialog::rewrite_rows(const std::function<bool(Rows&)>& rewrite)
{
    m_chart->finish_drag();
    finish_edit();
    Rows rows = read_rows();
    if (!rewrite(rows)) return false;
    m_model->accept_rows(rows);
    load_model();
    return true;
}

void CurveEditorDialog::load_model()
{
    m_chart->set_view_limits(m_model->view_limits());
    update_range_tooltips();
    load_points(m_model->rows());
    update_preview();
    fit_chart();
}

void CurveEditorDialog::set_appearance(const CurveEditorAppearance& appearance)
{
    m_appearance = appearance;
    m_chart->set_appearance(appearance);
    m_grid->SetColLabelValue(0, appearance.x_label);
    m_grid->SetColLabelValue(1, appearance.y_label);
    m_range_labels[0]->SetLabel(appearance.x_label);
    m_range_labels[1]->SetLabel(appearance.y_label);
    update_grid_metrics();
    // Also names the axes in the tooltips of the points again.
    update_preview();
    layout_content();
}

void CurveEditorDialog::show_header(bool beside_note)
{
    if (beside_note) {
        m_header_sizer->Clear();
        m_header_sizer->SetOrientation(wxHORIZONTAL);
        m_header_sizer->Add(m_note, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT | wxBOTTOM, FromDIP(10));
        m_header_sizer->AddStretchSpacer();
        m_header_sizer->Add(m_header, 0, wxALIGN_CENTER_VERTICAL | wxBOTTOM, FromDIP(10));
    }
    // The dialog was coloured before the derived dialog filled the header.
    wxGetApp().UpdateDarkUIWin(m_header);
    m_header->Show();
    // The content's size handler wraps the note beside the header and lays them out.
    m_content->SendSizeEvent();
}

void CurveEditorDialog::set_note(const wxString& note)
{
    m_note->SetLabel(note);
    // A new label is not wrapped again at the width the old one was: forget that width.
    m_note->Wrap(-1);
    m_note->Show(!note.empty());
    // The content's size handler wraps the note and lays it out.
    m_content->SendSizeEvent();
}

CurveEditorDialog::~CurveEditorDialog()
{
    m_chart->after_drag = {};
    m_chart->finish_drag();
    m_chart->before_drag = {};
    m_chart->on_select = {};
    m_chart->on_move = {};
    m_chart->on_pan = {};
    m_chart->on_zoom = {};
    // Modal OK/Cancel/Escape hide the window without sending a close event.
    wxGetApp().window_pos_save(this, m_geometry_key);
}

void CurveEditorDialog::on_dpi_changed(const wxRect&)
{
    // wx 3.3 updates native fonts, window constraints and sizer borders before the DPI event.
    // Complete its lifecycle for custom widgets and cached metrics, without scaling those
    // native values a second time. DPIDialog freezes the window and lays it out afterwards.
#ifdef __WXMSW__
    // wx leaves the rect of a window whose DPI event was handled, as DPIDialog does, to the window.
    // Take the position Windows suggests too: the old top-left can leave the window mostly on the
    // previous monitor, which changes the DPI back. A drag rescales at the drop, so the rect follows a
    // move; a resize after the DPI change makes it stale, and the size the user left is scaled instead.
    // The rect must stay on the display whose DPI is being applied.
    const bool suggested = !m_dpi_suggested.rect.IsEmpty() && GetSize() == m_dpi_suggested.size;
    wxRect rect = suggested ? wxRect(GetPosition() + m_dpi_suggested.rect.GetPosition(), m_dpi_suggested.rect.GetSize())
                            : wxRect(GetPosition(), GetSize() * (double(scale_factor()) / prev_scale_factor()));
    const int display = wxDisplay::GetFromRect(suggested ? rect : GetRect());
    m_dpi_suggested = {};
#endif
    m_chart->finish_drag();
    m_content->SetScrollRate(FromDIP(10), FromDIP(10));
    m_ranges->SetVGap(FromDIP(6));
    m_ranges->SetHGap(FromDIP(8));
    for (int index = 0; index < 4; ++index) {
        auto* field = m_range_fields[index];
        auto* text = field->GetTextCtrl();
        text->SetMinSize(wxDefaultSize);
        text->SetInitialSize(wxDefaultSize);
        field->Rescale();
        const wxSize size(FromDIP(78), std::max(FromDIP(26), text->GetSize().y + FromDIP(8)));
        field->SetMinSize(size);
        m_range_arrows[index]->SetMinSize(wxSize(FromDIP(18), size.y));
    }
    update_grid_metrics();
    m_actions_panel->SetMinSize(m_actions_panel->GetSizer()->GetMinSize());
    m_actions_panel->GetSizer()->Fit(m_actions_panel);
    m_actions_panel->GetParent()->SetMinSize(m_actions_panel->GetMinSize());
    m_chart->GetParent()->SetMinSize(wxSize(std::max(m_chart->GetMinSize().x, m_actions_panel->GetMinSize().x), -1));
    GetSizer()->SetSizeHints(this);
#ifdef __WXMSW__
    rect.SetSize(wxSize(std::max(rect.width, GetMinSize().x), std::max(rect.height, GetMinSize().y)));
    keep_on_display(rect, display, GetMinSize());
    SetSize(rect);
#endif
    Layout();
    m_content->SendSizeEvent();
    Refresh();
}

#ifdef __WXMSW__
WXLRESULT CurveEditorDialog::MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam)
{
    // wxDPIChangedEvent carries no rect. Keep it relative to the window, which a drag only moves.
    // Windows scales the rect from the DPI it reported last, so it fits only if the window was rescaled
    // to that DPI: not after two changes in one drag (scale_factor() is not updated yet here).
    if (message == WM_DPICHANGED) {
        const RECT& rect = *reinterpret_cast<const RECT*>(lParam);
        m_dpi_suggested = {};
        if (std::abs(scale_factor() - prev_scale_factor()) < 0.001f)
            m_dpi_suggested = {wxRect(wxPoint(rect.left, rect.top) - GetPosition(),
                                      wxSize(rect.right - rect.left, rect.bottom - rect.top)),
                               GetSize()};
    }
    return DPIDialog::MSWWindowProc(message, wParam, lParam);
}
#endif

void CurveEditorDialog::on_sys_color_changed()
{
    // The main frame recolours every window, this dialog included, from its own handler.
    // Redraw icons and reapply the grid's colours once all windows have handled the event.
    CallAfter([this] {
        for (const auto& rescale : m_theme_rescales)
            rescale();
        update_grid_colours();
        // Button::Rescale() reapplies the button style, which also resets an icon button's size.
        m_table_panel->Layout();
        m_actions_panel->Layout();
        Refresh();
    });
}

void CurveEditorDialog::update_grid_metrics()
{
    m_grid->SetDefaultCellFont(m_grid->GetFont());
    m_grid->SetLabelFont(m_grid->GetFont());
    m_grid->SetDefaultRowSize(std::max(FromDIP(22), m_grid->GetCharHeight() + FromDIP(6)), true);
    m_grid->SetRowLabelSize(FromDIP(32));
    wxInfoDC dc(m_grid);
    dc.SetFont(m_grid->GetLabelFont());
    // Reserve enough room for full-precision values, headers and the scrollbar.
    const int number_width = dc.GetTextExtent(wxString::FromUTF8(
        CurveModel::format_number(std::numeric_limits<double>::lowest()))).x + FromDIP(12);
    m_column_widths = {
        std::max(number_width, dc.GetTextExtent(m_appearance.x_label).x + FromDIP(12)),
        std::max(number_width, dc.GetTextExtent(m_appearance.y_label).x + FromDIP(12))
    };
    m_grid->SetColSize(0, m_column_widths[0]);
    m_grid->SetColSize(1, m_column_widths[1]);
    m_grid->SetColLabelSize(dc.GetTextExtent("Ag").y + FromDIP(8));
    m_grid->SetMinSize(wxSize(std::max(FromDIP(280), m_column_widths[0] + m_column_widths[1] +
        m_grid->GetRowLabelSize() + wxSystemSettings::GetMetric(wxSYS_VSCROLL_X, m_grid)), FromDIP(180)));
    // A new appearance keeps the grid's size, so no size event fits the columns again.
    fit_grid_columns();
}

void CurveEditorDialog::fit_grid_columns()
{
    // The columns fill the grid in the proportion of their widths.
    wxRecursionGuard guard(m_grid_resize_depth);
    if (guard.IsInside()) return;
    const int available = m_grid->GetGridWindow()->GetClientSize().x;
    if (available <= 0) return;
    const int first = available * m_column_widths[0] / (m_column_widths[0] + m_column_widths[1]);
    if (m_grid->GetColSize(0) != first)
        m_grid->SetColSize(0, first);
    if (m_grid->GetColSize(1) != available - first)
        m_grid->SetColSize(1, available - first);
    if (available != m_grid->GetGridWindow()->GetClientSize().x)
        m_grid->GetGridWindow()->SendSizeEvent(wxSEND_EVENT_POST);
}

void CurveEditorDialog::update_grid_colours()
{
    // Theme updates recolour windows but not wxGrid's cell, label and selection attributes.
    m_grid->SetCellHighlightColour(StateColor::darkModeColorFor(wxColour("#009688")));
    m_grid->SetGridLineColour(     StateColor::darkModeColorFor(wxColour("#DFDFDF")));
    m_grid->SetSelectionBackground(StateColor::darkModeColorFor(wxColour("#BFE1DE")));
    m_grid->SetSelectionForeground(StateColor::darkModeColorFor(wxColour("#262E30")));
    m_grid->SetDefaultCellBackgroundColour(GetBackgroundColour());
    m_grid->SetDefaultCellTextColour(StateColor::darkModeColorFor(wxColour("#262E30")));
    m_grid->SetLabelBackgroundColour(GetBackgroundColour());
    m_grid->SetLabelTextColour(StateColor::darkModeColorFor(wxColour("#262E30")));
    m_grid->ForceRefresh();
}

void CurveEditorDialog::import_csv()
{
    wxFileDialog dialog(this, _L("Import CSV"), wxEmptyString, wxEmptyString,
                        _L("CSV files (*.csv)|*.csv"), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
    if (dialog.ShowModal() != wxID_OK) return;
    std::string text;
    if (!CurveEditorUtils::read_csv_file(dialog.GetPath(), text)) {
        show_error(this, _L("Could not read the CSV file."));
        return;
    }
    Rows rows;
    int line = 0;
    if (const char* message = m_model->read_csv(text, rows, line)) {
        wxString error = _L(message);
        // TRN %d is a one-based line number of the CSV text, %s is the error found in that line.
        if (line > 0) error = wxString::Format(_L("CSV line %d: %s"), line, error);
        show_error(this, error);
        return;
    }
    finish_edit();
    load_points(rows);
    update_preview();
    fit_chart();
}

void CurveEditorDialog::export_csv()
{
    finish_edit();
    std::vector<double> x, y;
    if (!read_points(x, y)) return;
    std::string text;
    int row = -1;
    if (m_model->write_csv(read_rows(), text, row)) return;
    wxFileDialog dialog(this, _L("Export CSV"), wxEmptyString, "curve.csv",
                        _L("CSV files (*.csv)|*.csv"), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dialog.ShowModal() != wxID_OK) return;
    if (!CurveEditorUtils::write_csv_file(dialog.GetPath(), text))
        show_error(this, _L("Could not write the CSV file."));
}

void CurveEditorDialog::paste_points()
{
    using CurveEditorUtils::ClipboardText;
    std::string text;
    const ClipboardText clipboard = CurveEditorUtils::read_clipboard_text(*wxTheClipboard, text);
    if (clipboard == ClipboardText::Failed)
        show_error(this, _L("Could not read the clipboard. Another program may be using it. Please try again."));
    if (clipboard != ClipboardText::Read) return;
    Rows rows;
    int line = 0;
    if (const char* message = m_model->read_csv(text, rows, line)) {
        const wxString error = line > 0 ? wxString::Format(_L("CSV line %d: %s"), line, _L(message)) : _L(message);
        show_error(this, error);
        return;
    }
    finish_edit();
    load_points(rows);
    update_preview();
    fit_chart();
}

void CurveEditorDialog::finish_edit()
{
    if (m_grid->IsCellEditControlEnabled()) {
        m_grid->SaveEditControlValue();
        m_grid->HideCellEditControl();
        m_grid->DisableCellEditControl();
    }
}

void CurveEditorDialog::step_history(CurveEditorUtils::HistoryStep step)
{
    // A drag or a cell edit ends first, as an edit of its own.
    m_chart->finish_drag();
    finish_edit();
    const Rows before = read_rows();
    const int mode = m_model->rows_mode();
    Rows rows;
    if (!(step == CurveEditorUtils::HistoryStep::Undo ? m_model->undo_rows(rows) : m_model->redo_rows(rows))) return;
    load_points(rows);
    if (!rows.empty()) {
        // The cursor shows the first row that changed.
        const auto changed = std::mismatch(rows.begin(), rows.end(), before.begin(), before.end()).first;
        const int row = std::min(int(changed - rows.begin()), int(rows.size()) - 1);
        m_grid->SetGridCursor(row, 0);
        if (m_table_panel->IsShown()) m_grid->MakeCellVisible(row, 0);
    }
    if (m_model->rows_mode() != mode) {
        m_chart->set_view_limits(m_model->view_limits());
        update_range_tooltips();
        update_preview();
        on_mode_changed();
        fit_chart();
    } else {
        update_replaced_preview();
    }
}

void CurveEditorDialog::load_points(const Rows& rows)
{
    m_chart->finish_drag();
    if (m_grid->GetNumberRows() > 0)
        m_grid->DeleteRows(0, m_grid->GetNumberRows());
    if (!rows.empty()) m_grid->AppendRows(rows.size());
    for (size_t row = 0; row < rows.size(); ++row) {
        m_grid->SetCellValue(row, 0, wxString::FromUTF8(rows[row].first));
        m_grid->SetCellValue(row, 1, wxString::FromUTF8(rows[row].second));
    }
    if (!rows.empty()) m_grid->SetGridCursor(0, 0);
}

CurveEditorDialog::Rows CurveEditorDialog::read_rows() const
{
    Rows rows;
    for (int row = 0; row < m_grid->GetNumberRows(); ++row)
        rows.emplace_back(into_u8(m_grid->GetCellValue(row, 0)), into_u8(m_grid->GetCellValue(row, 1)));
    return rows;
}

bool CurveEditorDialog::read_points(std::vector<double>& x, std::vector<double>& y)
{
    int error_row = -1;
    const char* message = m_model->read_points(read_rows(), x, y, error_row);
    wxString error = message == nullptr ? wxString() : _L(message);
    if (!error.empty() && error_row >= 0)
        // TRN %d is a one-based table row number, %s is the validation message for that row.
        error = wxString::Format(_L("Table row %d: %s"), error_row + 1, error);
    const char* empty_message = m_model->empty_message();
    const wxString status = error.empty() && x.empty() && empty_message != nullptr ? _L(empty_message) : error;
    if (m_status_text != status) {
        m_status_text = status;
        m_status->SetLabel(status);
        m_status->Wrap(-1);
        m_status->Show(!status.empty());
        layout_content();
    }
    return error.empty();
}

void CurveEditorDialog::refresh_chart_data(const std::vector<double>& x, const std::vector<double>& y)
{
    m_points_x = x;
    m_points_y = y;
    if (m_model->expand_view_limits(x)) {
        m_chart->set_view_limits(m_model->view_limits());
        update_range_tooltips();
    }
    // TRN A line of the tooltip of a graph point. %1% is the name of an axis, e.g. "Extrusion length (mm)", %2% is the point's value on that axis.
    const wxString tooltip_line = _L("%1%: %2%");
    std::vector<wxString> tooltips;
    for (size_t row = 0; row < x.size(); ++row)
        tooltips.push_back(format_wxstr(tooltip_line, m_appearance.x_label, m_grid->GetCellValue(row, 0).Trim().Trim(false)) + "\n" +
                           format_wxstr(tooltip_line, m_appearance.y_label, m_grid->GetCellValue(row, 1).Trim().Trim(false)));
    m_chart->set_data(x, y, tooltips, x.empty() ? CurveEditorPanel::Interpolator{} : m_model->make_interpolator(x, y));
    m_chart->select_point(m_grid->GetGridCursorRow());
}

void CurveEditorDialog::update_preview()
{
    auto rows = read_rows();
    // Every edit ends here, and so does a point drag as a whole.
    m_model->record_rows(rows);
    // A button disabled by its own click would keep or lose the focus, and the undo keys would no longer work.
    const auto enable = [this](Button* button, bool on) {
        if (!on && button->HasFocus()) m_chart->SetFocus();
        button->Enable(on);
    };
    enable(m_remove_point, !rows.empty());
    // Enable Add point only when it can seed an empty table or insert a valid point.
    int row = 0;
    enable(m_add_point, rows.empty() ? m_model->seed_rows().size() <= m_model->maximum_point_count()
                                     : m_model->insert_point(rows, row));
    std::vector<double> x, y;
    const bool valid = read_points(x, y);
    // OK and Export CSV accept only valid rows; show them disabled while the status reports an error.
    enable(m_ok, valid);
    enable(m_export_csv, valid);
    if (!valid) {
        x.clear();
        y.clear();
    }
    // read_points() lays out only for a new status; also fit the table to added or removed rows.
    if (m_grid->GetMinSize().y != grid_height()) layout_content();
    refresh_chart_data(x, y);
}

void CurveEditorDialog::update_replaced_preview()
{
    // A view of a part of the curve, such as one zoomed into, stays. So does the view of rows that did not read, which
    // disable OK: the graph has no points then, as for an empty table, but the curve is not known to be in view.
    const bool showed_curve = m_ok->IsEnabled() && m_chart->all_points_visible();
    update_preview();
    if (showed_curve && !m_chart->all_points_visible()) fit_chart();
}

void CurveEditorDialog::move_point(int row, double proposed_x, double proposed_y)
{
    if (row < 0 || row >= int(m_points_x.size())) return;
    auto x = m_points_x;
    auto y = m_points_y;
    const CurveModel::Row original = {into_u8(m_grid->GetCellValue(row, 0)), into_u8(m_grid->GetCellValue(row, 1))};
    CurveModel::Row point = original;
    if (!m_model->move_point(row, proposed_x, proposed_y, m_chart->view(), x, y, point)) return;
    if (point.first != original.first) m_grid->SetCellValue(row, 0, wxString::FromUTF8(point.first));
    if (point.second != original.second) m_grid->SetCellValue(row, 1, wxString::FromUTF8(point.second));
    refresh_chart_data(x, y);
}

void CurveEditorDialog::sync_chart_range()
{
    const auto& view = m_chart->view();
    const double values[] = {view.min_x, view.max_x, view.min_y, view.max_y};
    for (int i = 0; i < 4; ++i) {
        auto* text = m_range_fields[i]->GetTextCtrl();
        const wxString value = wxString::FromUTF8(CurveModel::format_number(values[i]));
        if (text->GetValue() != value) text->ChangeValue(value);
    }
    // Only a visibility change needs layout; wheel navigation must not resize sibling controls.
    if (m_range_status->Hide()) layout_content();
}

void CurveEditorDialog::update_range_tooltips()
{
    const auto limits = m_model->view_limits();
    for (int index = 0; index < 4; ++index) {
        const double minimum = index < 2 ? limits.bounds.min_x : limits.bounds.min_y;
        const double maximum = index < 2 ? limits.bounds.max_x : limits.bounds.max_y;
        wxString tooltip =
            _L("Changes only the visible range of the graph, not the model values. Press Enter or Apply to update.") +
            "\n" + wxString::Format(_L("Allowed range: %s to %s."),
                wxString::FromUTF8(CurveModel::format_number(minimum)), wxString::FromUTF8(CurveModel::format_number(maximum)));
        if (index < 2)
            if (const char* message = m_model->x_view_limit_message()) tooltip += "\n" + _L(message);
        m_range_fields[index]->SetToolTip(tooltip);
        m_range_arrows[index]->SetToolTip(tooltip);
    }
}

void CurveEditorDialog::fit_chart()
{
    std::vector<double> x, y;
    if (!read_points(x, y)) {
        x.clear();
        y.clear();
    }
    m_chart->set_view(m_model->fitted_view(x, y));
    sync_chart_range();
}

void CurveEditorDialog::apply_chart_range()
{
    std::array<std::string, 4> bounds;
    for (int i = 0; i < 4; ++i)
        bounds[i] = into_u8(m_range_fields[i]->GetTextCtrl()->GetValue());
    CurveEditorView view;
    if (const char* error = m_model->read_view(bounds, view)) {
        m_range_status->SetLabel(_L(error));
        m_range_status->Wrap(FromDIP(520));
        m_range_status->Show();
        layout_content();
        return;
    }
    m_chart->set_view(view);
    sync_chart_range();
}

void CurveEditorDialog::step_chart_range(int field, int direction)
{
    double value;
    auto* text = m_range_fields[field]->GetTextCtrl();
    if (!read_number(text->GetValue(), value)) {
        apply_chart_range();
        return;
    }
    const auto limits = m_model->view_limits();
    const bool x_axis = field < 2;
    const double step = x_axis ? limits.x_step : limits.y_step;
    const double minimum = x_axis ? limits.bounds.min_x : limits.bounds.min_y;
    const double maximum = x_axis ? limits.bounds.max_x : limits.bounds.max_y;
    value = std::clamp(value + direction * step, minimum, maximum);
    text->ChangeValue(wxString::FromCDouble(value, 4));
    apply_chart_range();
}

void CurveEditorDialog::layout_content()
{
    wxRecursionGuard guard(m_layout_depth);
    if (guard.IsInside()) return;
    const int height = grid_height();
    if (m_grid->GetMinSize().y != height)
        m_grid->SetMinSize(wxSize(m_grid->GetMinSize().x, height));
    // Sizers force size events even when geometry is unchanged. Relayout only
    // the content: laying out the dialog here re-enters its child's size handler.
    const int width = m_content->GetClientSize().x;
    m_content->Layout();
    m_content->FitInside();
    // Scrollbars can change the available width. Rewrap after the current layout completes.
    if (width != m_content->GetClientSize().x) m_content->SendSizeEvent(wxSEND_EVENT_POST);
    layout_actions();
}

void CurveEditorDialog::fit_content_height()
{
    layout_content();
    const int missing = m_content->GetVirtualSize().y - m_content->GetClientSize().y;
    // A maximized dialog keeps its size and place.
    if (missing <= 0 || IsMaximized())
        return;
    wxRect rect = GetRect();
    rect.height += missing;
    // Until the dialog shows, GTK may place it on no display: the first one bounds it then, as when it is restored.
    const int display = wxDisplay::GetFromWindow(this);
    const wxRect area = wxDisplay(display == wxNOT_FOUND ? 0u : static_cast<unsigned>(display)).GetClientArea();
    rect.height = std::min(rect.height, std::max(area.height, GetSize().y));
    rect.y = std::max(area.y, std::min(rect.y, area.GetBottom() + 1 - rect.height));
    SetSize(rect);
}

void CurveEditorDialog::set_help_font(const wxFont& font)
{
    m_help->SetFont(font);
    // The help is not wrapped again at the width it was wrapped at in the old font: forget that width.
    m_help->Wrap(-1);
    // The content's size handler wraps the help and lays it out.
    m_content->SendSizeEvent();
}

void CurveEditorDialog::set_reset_tooltip(const wxString& tooltip)
{
    m_reset->SetToolTip(tooltip);
}

int CurveEditorDialog::grid_height() const
{
    // Show only occupied rows, with the grid's own scrollbar for longer models.
    return m_grid->GetColLabelSize() + m_grid->GetDefaultRowSize() * std::clamp(m_grid->GetNumberRows(), 1, 12);
}

void CurveEditorDialog::layout_actions()
{
    wxWindow* area = m_actions_panel->GetParent();
    const wxSize size = m_actions_panel->GetSize();
    const int chart_right = area->ScreenToClient(m_chart->ClientToScreen(wxPoint(m_chart->GetClientSize().x, 0))).x;
    // When the chart spans the dialog, stop before OK/Cancel instead of overlapping them.
    const wxPoint position(std::max(0, std::min(chart_right, area->GetClientSize().x) - size.x),
                           std::max(0, (area->GetClientSize().y - size.y) / 2));
    if (m_actions_panel->GetPosition() != position) m_actions_panel->SetPosition(position);
}

} // namespace Slic3r::GUI
