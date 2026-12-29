#pragma once

#include "CurveEditorPanel.hpp"
#include "CurveEditorUtils.hpp"
#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <wx/defs.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/recguard.h>
#include <wx/string.h>
#include "GUI_Utils.hpp"
#include "libslic3r/CurveModel.hpp"

class wxBoxSizer;
class wxFlexGridSizer;
class wxGrid;
class wxPanel;
class wxStaticText;
class wxTextCtrl;
class wxScrolledWindow;
class wxSpinButton;
class Button;
class TextInput;

namespace Slic3r::GUI {

// Reusable presentation and interaction for a wx-independent CurveModel.
class CurveEditorDialog : public DPIDialog
{
public:
    using Rows = CurveModel::Rows;
    ~CurveEditorDialog() override;
    const std::vector<std::string>& get_parameters() const { return m_model->parameters(); }
    bool is_modified() const { return m_model->is_modified(); }

protected:
    // Use a stable, non-localized geometry key for each dialog; an empty key disables persistence.
    CurveEditorDialog(wxWindow* parent, const wxString& title, const wxString& help,
                      const CurveEditorAppearance& appearance, std::unique_ptr<CurveModel> model,
                      std::string geometry_key = {});
    void on_dpi_changed(const wxRect& suggested_rect) override;
    void on_sys_color_changed() override;
#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

    // The model the editor shows.
    CurveModel& model() const { return *m_model; }
    // Shows another model, such as that of another nozzle variant, and hands back in model the one it showed, with
    // the rows of the table accepted. Fails, changing nothing, while those rows do not read: the editor says why.
    bool swap_model(std::unique_ptr<CurveModel>& model);
    // Rewrites the rows of the table, after a cell being edited, and accepts them, as when the model converts them to
    // another unit. Fails, changing nothing, when rewrite does.
    bool rewrite_rows(const std::function<bool(Rows&)>& rewrite);
    // The labels, the reference line and the shaded range of the graph, and the labels of the table.
    void set_appearance(const CurveEditorAppearance& appearance);
    // A panel above the graph and the table for the controls of a derived dialog, hidden until show_header(). With
    // beside_note it takes the right end of the note's row, such as for one short control, and no row of its own.
    wxPanel* header() const { return m_header; }
    void show_header(bool beside_note = false);
    // A note under the header, wrapped as the help text, such as what the shaded range means. Hidden while empty.
    void set_note(const wxString& note);
    // Rescales a widget on DPI and theme changes, as the editor's own widgets.
    void rescale_on_change(wxWindow* widget, std::function<void()> rescale);
    // Grows the dialog, as far as its display allows, to show all of its content without scrolling, such as after
    // another model brought a line more.
    void fit_content_height();
    // The font of the help above the graph, such as a smaller one for a dialog with more controls.
    void set_help_font(const wxFont& font);
    // The tooltip of Reset to defaults, such as where the default points come from.
    void set_reset_tooltip(const wxString& tooltip);
    // Undoing or redoing an edit changed the mode of the model, such as its unit: the controls that show it follow.
    virtual void on_mode_changed() {}

private:
    // Shows the accepted rows of the model and its view after the model or its unit changed.
    void load_model();
    void load_points(const Rows& rows);
    Rows read_rows() const;
    bool read_points(std::vector<double>& x, std::vector<double>& y);
    void finish_edit();
    // Undoes, or redoes, the last edit of the table.
    void step_history(CurveEditorUtils::HistoryStep step);
    void update_preview();
    // update_preview() after the rows were replaced: fits the view if it showed the whole curve and no longer does.
    void update_replaced_preview();
    void refresh_chart_data(const std::vector<double>& x, const std::vector<double>& y);
    void move_point(int row, double x, double y);
    void fit_chart();
    void apply_chart_range();
    void step_chart_range(int field, int direction);
    void sync_chart_range();
    void update_range_tooltips();
    void import_csv();
    void export_csv();
    void paste_points();
    void layout_content();
    int grid_height() const;
    void layout_actions();
    void update_grid_metrics();
    void fit_grid_columns();
    void update_grid_colours();

    CurveEditorAppearance m_appearance;
    std::unique_ptr<CurveModel> m_model;
    std::string m_geometry_key;
    wxScrolledWindow* m_content;
    wxStaticText* m_help;
    // The header above the note, or right of it.
    wxBoxSizer* m_header_sizer;
    wxPanel* m_header;
    wxStaticText* m_note;
    CurveEditorPanel* m_chart;
    wxGrid* m_grid;
    std::array<int, 2> m_column_widths{};
    wxPanel* m_table_panel;
    wxPanel* m_actions_panel;
    Button* m_add_point;
    Button* m_remove_point;
    Button* m_reset;
    Button* m_export_csv;
    Button* m_ok;
    wxStaticText* m_status;
    wxFlexGridSizer* m_ranges;
    // The names of the axes in the visible range.
    wxStaticText* m_range_labels[2];
    TextInput* m_range_fields[4];
    wxSpinButton* m_range_arrows[4];
    wxStaticText* m_range_status;
    wxString m_status_text;
    std::vector<double> m_points_x;
    std::vector<double> m_points_y;
    // Redraw theme-dependent widget icons and styles after a system appearance change.
    std::vector<std::function<void()>> m_theme_rescales;
    wxRecursionGuardFlag m_layout_depth = 0;
    wxRecursionGuardFlag m_grid_resize_depth = 0;
#ifdef __WXMSW__
    // The rect of the last WM_DPICHANGED, its position relative to the window's position then,
    // and the window's size then: a border drag that goes on after the DPI change voids the rect.
    struct { wxRect rect; wxSize size; } m_dpi_suggested;
#endif
};

} // namespace Slic3r::GUI
