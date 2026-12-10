#pragma once

#include <functional>
#include <utility>
#include <wx/panel.h>
#include <wx/string.h>

class Button;
class wxBoxSizer;
namespace Slic3r::GUI {
// BS's external-AMS row, backed by Orca's existing count registry.
class NozzleAmsRow : public wxPanel {
public:
    enum class Style { Band, Inline };
    NozzleAmsRow(wxWindow *parent, int extruder, const wxString &label, Style style, std::function<void()> changed);
    bool set_editable(bool editable);
    // Studio: a rack printer's AMS feeds only the nozzle in its AMS slot; while that slot is empty or of another
    // diameter than the one printed, the units are drawn greyed and show no live trays.
    bool set_feedable(bool feedable);
    bool refresh();
    void restore();
    void Rescale();
private:
    std::pair<int, int> counts() const;
    void set_counts(int four, int one);
    void show_add_menu();
    int m_extruder;
    bool m_editable = true;
    bool m_feedable = true;
    Style m_style;
    std::pair<int, int> m_snapshot;
    std::function<void()> m_changed;
    wxBoxSizer *m_row = nullptr;
    wxPanel *m_units = nullptr;
    Button *m_add = nullptr;
};
} // namespace Slic3r::GUI

