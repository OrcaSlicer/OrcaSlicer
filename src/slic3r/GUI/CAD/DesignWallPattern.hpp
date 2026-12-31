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
namespace WallPattern { struct Values; }

namespace GUI {

// The controls of the Wall pattern card. One of four looks is chosen and only its rows show; the fine-tuning rows
// are folded under "Advanced". A dimension the kernel can derive has an "auto" tick: ticked, it shows the derived
// figure greyed and the feature stores 0. Parameters only: the panel's action bar confirms or cancels.
class DesignWallPatternCard
{
public:
    // Makes one of the panel's framed spin boxes; its parent is the frame that goes into the sizer.
    using SpinFactory = std::function<wxSpinCtrlDouble *(wxWindow *parent, double value, double min, double max, double step)>;

    // Adds the controls to `into`; `changed` runs after any change by the user that changes the feature.
    DesignWallPatternCard(wxWindow *parent, wxSizer *into, const SpinFactory &spin, std::function<void()> changed);

    void load(const CadFeature &f);   // the feature's wp_* values and expressions into the controls
    void store(CadFeature &f) const;  // the controls into the feature (not wp_face, not target_body)
    void refresh_rows();              // show the rows of the chosen look; call after the card's sizer is shown
    void refresh_bindings(const CadFeature &f); // after an expression was set or cleared: only those rows change
    int  look() const;                // the chosen WallLook
    // The corners the wall really has: their toggles show ticked and locked. What the user ticked is kept.
    void set_found(bool start, bool end);
    void set_computed(const WallPattern::Values &v);                  // into the fields that are on "auto"
    void set_info(const wxString &summary, const wxString &warnings); // the wall and the pattern, and what is untested

private:
    // One caption and its control; `field` is the feature field an expression can drive, "" for none.
    struct Row
    {
        wxStaticText     *caption{nullptr};
        wxSpinCtrlDouble *spin{nullptr};
        wxCheckBox       *autobox{nullptr}; // only where 0 means "derived from the wall"
        wxWindow         *control{nullptr}; // the window shown where there is no spin
        const char       *field{""};
        wxString          text;             // the caption without its "(fx)" mark
        bool              bound{false};     // an expression drives it: shown, not editable
    };
    void show_row(const Row &row, bool shown) const;
    void enable_row(const Row &row) const;

    wxWindow     *m_parent{nullptr};
    wxStaticText *m_summary{nullptr};
    wxStaticText *m_warnings{nullptr};
    wxChoice     *m_look_choice{nullptr};
    wxChoice     *m_softness{nullptr};
    wxChoice     *m_first_side{nullptr};
    wxCheckBox   *m_corner_start{nullptr};
    wxCheckBox   *m_corner_end{nullptr};
    wxCheckBox   *m_advanced{nullptr};
    Row           m_softness_row, m_first_side_row;
    Row           m_base_h, m_top_h, m_amplitude, m_wavelength, m_ramp;
    Row           m_rx, m_ry, m_mouth, m_depth, m_pitch;
    Row           m_post, m_taper, m_ear_r, m_ear_h;
    bool          m_found_start{false}, m_found_end{false};
    bool          m_asked_start{false}, m_asked_end{false}; // the user's ticks while a found corner covers them
};

} // namespace GUI
} // namespace Slic3r
