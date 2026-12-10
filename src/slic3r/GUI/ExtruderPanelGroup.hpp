#pragma once

#include "ExtruderPanel.hpp"
#include <functional>
#include <vector>
#include <slic3r/GUI/ExtruderHelpers.hpp>
#include <wx/event.h>
#include <slic3r/GUI/Widgets/Button.hpp>
#include <wx/panel.h>
#include <wx/string.h>

class ComboBox;
class wxBoxSizer;
namespace Slic3r::GUI {
class NozzleAmsRow;
// Single-extruder rack portion of BS's NozzleRackPanelGroup.
class NozzleRackPanelGroup : public wxPanel {
public:
    explicit NozzleRackPanelGroup(wxWindow *parent);
    ComboBox *GetModePill() const { return m_mode_pill; }
    void SetOnClick(std::function<void()> callback);
    void AttachDiameterPanel(DiameterButtonPanel *panel);
    void ShowDiameterPanel(bool show);
    // Redraws the AMS units from the count registry, e.g. after the settings dialog reverted its edits.
    void RefreshAms();
    void UpdateNozzles(const std::vector<std::vector<NozzleConfig>> &extruders, const wxString &diameter);
    void Rescale();
    bool Layout() override;
private:
    void on_paint(wxPaintEvent &event);
    ComboBox *m_mode_pill = nullptr;
    DiameterButtonPanel *m_diameter_panel = nullptr;
    HorizontalScrollView *m_body = nullptr;
    NozzleRackPanel *m_panel = nullptr;
    NozzleAmsRow *m_ams = nullptr;
    Button *m_settings = nullptr;
};
} // namespace Slic3r::GUI

