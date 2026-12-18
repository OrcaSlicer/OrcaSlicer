#ifndef slic3r_GUI_FilamentGroupButton_hpp_
#define slic3r_GUI_FilamentGroupButton_hpp_

#include <chrono>
#include <functional>

#include <wx/event.h>
#include <wx/window.h>

#include "libslic3r/PrintConfig.hpp"
#include "Widgets/Button.hpp"

namespace Slic3r { namespace GUI {

class FilamentGroupPopup;

// Orca: the top bar button left of the slice button. A click opens the filament grouping popup
// under it, and its label shows the current plate's grouping mode. Bambu Studio opens the same popup
// when the slice button is hovered, which got in the way of the controls next to it.
// The button lives in its own file and FilamentGroupPopup only gains a click mode, so changes to
// Bambu Studio's MainFrame and FilamentGroupPopup keep porting with few conflicts.
class FilamentGroupButton : public Button
{
public:
    // is_slice_all tells whether the slice button is set to "Slice all", in which case the popup
    // applies the chosen mode to every plate.
    FilamentGroupButton(wxWindow* parent, std::function<bool()> is_slice_all);

    FilamentGroupPopup* popup() const { return m_popup; }

    // Shows the button when allowed is true and the printer uses filament grouping.
    // Returns whether the button was shown or hidden.
    bool update_visibility(bool allowed);

    // Icon only, for a top bar too narrow for the label. The tab labels shrink only after this.
    void set_compact(bool compact);

private:
    void on_left_down(wxMouseEvent& event);
    void on_click(wxCommandEvent& event);
    void on_update_ui(wxUpdateUIEvent& event);
    void update_label();
    void fit_width();

    FilamentGroupPopup*                   m_popup{nullptr};
    std::function<bool()>                 m_is_slice_all;
    FilamentMapMode                       m_mode{fmmDefault};
    bool                                  m_compact{false};
    int                                   m_full_width{0};
    bool                                  m_click_opens{true};
    std::chrono::steady_clock::time_point m_popup_hidden_at;
};

}} // namespace Slic3r::GUI

#endif // slic3r_GUI_FilamentGroupButton_hpp_
