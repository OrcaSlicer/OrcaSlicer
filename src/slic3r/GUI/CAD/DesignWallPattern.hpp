#pragma once

#include <functional>

#include <wx/string.h>

class wxChoice;
class wxCheckBox;
class wxSizer;
class wxSpinCtrlDouble;
class wxStaticText;
class wxWindow;

namespace Slic3r {

struct CadFeature;

namespace GUI {

// The controls of the Wall pattern card: the pattern and every dimension of it (a 0 means "derived from the wall").
// Parameters only: the panel's action bar confirms or cancels.
class DesignWallPatternCard
{
public:
    // Makes one of the panel's framed spin boxes; its parent is the frame that goes into the sizer.
    using SpinFactory = std::function<wxSpinCtrlDouble *(wxWindow *parent, double value, double min, double max, double step)>;

    // Adds the controls to `into`; `changed` runs after any of them is changed by the user.
    DesignWallPatternCard(wxWindow *parent, wxSizer *into, const SpinFactory &spin, std::function<void()> changed);

    void load(const CadFeature &f);         // the feature's wp_* values into the controls
    void store(CadFeature &f) const;        // the controls into the feature's wp_* values (not wp_face, not target_body)
    void set_face(int face);                // the picked wall face, -1 = none
    void set_info(const wxString &values, const wxString &warnings);   // the derived figures and what is outside the tested range

private:
    wxWindow         *m_parent{nullptr};
    wxChoice         *m_style{nullptr};
    wxChoice         *m_first_side{nullptr};
    wxCheckBox       *m_corner_start{nullptr};
    wxCheckBox       *m_corner_end{nullptr};
    wxSpinCtrlDouble *m_base_h{nullptr};
    wxSpinCtrlDouble *m_top_h{nullptr};
    wxSpinCtrlDouble *m_amplitude{nullptr};
    wxSpinCtrlDouble *m_wavelength{nullptr};
    wxSpinCtrlDouble *m_ramp{nullptr};
    wxSpinCtrlDouble *m_rx{nullptr};
    wxSpinCtrlDouble *m_ry{nullptr};
    wxSpinCtrlDouble *m_mouth{nullptr};
    wxSpinCtrlDouble *m_depth{nullptr};
    wxSpinCtrlDouble *m_pitch{nullptr};
    wxSpinCtrlDouble *m_post{nullptr};
    wxSpinCtrlDouble *m_taper{nullptr};
    wxSpinCtrlDouble *m_ear_r{nullptr};
    wxSpinCtrlDouble *m_ear_h{nullptr};
    wxStaticText     *m_face{nullptr};
    wxStaticText     *m_values{nullptr};
    wxStaticText     *m_warnings{nullptr};
};

} // namespace GUI
} // namespace Slic3r
