#include "FilamentGroupButton.hpp"

#include <algorithm>
#include <utility>

#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/string.h>

#include "FilamentGroupPopup.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "Widgets/StateColor.hpp"
#include "libslic3r/PresetBundle.hpp"

namespace Slic3r { namespace GUI {

// The mode names the popup uses for its choices, for the tooltip and the accessible name.
static wxString mode_name(FilamentMapMode mode)
{
    switch (mode) {
    case fmmAutoForMatch: return _L("Convenience Mode");
    case fmmManual:
    case fmmNozzleManual: return _L("Custom Mode");
    default: return _L("Filament-Saving Mode");
    }
}

// The same names without "Mode", short enough for the top bar.
static wxString mode_label(FilamentMapMode mode)
{
    switch (mode) {
    case fmmAutoForMatch: return _L_CONTEXT("Convenience", "Filament grouping mode");
    case fmmManual:
    case fmmNozzleManual: return _L_CONTEXT("Custom", "Filament grouping mode");
    default: return _L_CONTEXT("Filament-Saving", "Filament grouping mode");
    }
}

// The mode the popup shows as selected: the current plate's, or the global mode it follows.
static FilamentMapMode current_mode()
{
    Plater* plater = wxGetApp().plater();
    if (!plater)
        return fmmAutoForFlush;
    const PartPlate* plate = plater->get_partplate_list().get_curr_plate();
    return plate ? plate->get_real_filament_map_mode(wxGetApp().preset_bundle->project_config) : fmmAutoForFlush;
}

FilamentGroupButton::FilamentGroupButton(wxWindow* parent, std::function<bool()> is_slice_all)
    : Button(parent, wxEmptyString, "filament_group_button", 0, 16)
    , m_is_slice_all(std::move(is_slice_all))
{
    // The colours of the slice and print buttons next to it (SideButton).
    const StateColor background(std::pair<wxColour, int>(wxColour("#6B6B6B"), StateColor::Disabled),
                                std::pair<wxColour, int>(wxColour(0, 137, 123), StateColor::Pressed),
                                std::pair<wxColour, int>(wxColour(38, 166, 154), StateColor::Hovered),
                                std::pair<wxColour, int>(wxColour("#009688"), StateColor::Normal));
    SetBackgroundColor(background);
    SetBorderColor(background);
    SetTextColor(StateColor(std::pair<wxColour, int>(wxColour("#ACACAC"), StateColor::Disabled),
                            std::pair<wxColour, int>(wxColour("#FEFEFE"), StateColor::Normal)));
    SetCornerRadius(FromDIP(12));
    SetPaddingSize(wxSize(FromDIP(12), FromDIP(5)));
    SetCanFocus(false);
    SetIconPinned(true);
    SetIconSpacing(FromDIP(6));

    m_popup = new FilamentGroupPopup(this);
    fit_width();
    update_label();
    // update_visibility() shows it for printers that use filament grouping.
    Hide();

    m_popup->Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
        if (!event.IsShown())
            m_popup_hidden_at = std::chrono::steady_clock::now();
        event.Skip();
    });
    Bind(wxEVT_LEFT_DOWN, &FilamentGroupButton::on_left_down, this);
    Bind(wxEVT_BUTTON, &FilamentGroupButton::on_click, this);
    Bind(wxEVT_UPDATE_UI, &FilamentGroupButton::on_update_ui, this);
    Bind(wxEVT_DPI_CHANGED, [this](wxDPIChangedEvent& event) {
        SetCornerRadius(FromDIP(12));
        SetPaddingSize(wxSize(FromDIP(12), FromDIP(5)));
        SetIconSpacing(FromDIP(6));
        Rescale();
        fit_width();
        event.Skip();
    });
}

bool FilamentGroupButton::update_visibility(bool allowed)
{
    const bool show = allowed && filament_group_popup_available();
    if (show == IsShown())
        return false;
    if (!show && m_popup->IsShown())
        m_popup->Dismiss();
    Show(show);
    if (show)
        update_label();
    return true;
}

void FilamentGroupButton::set_compact(bool compact)
{
    if (compact == m_compact)
        return;
    m_compact = compact;
    update_label();
}

void FilamentGroupButton::on_left_down(wxMouseEvent& event)
{
    // The click that closes the popup also reaches this button when it lands on it: on MSW while the
    // popup is still shown, on macOS re-posted just after the popup hid. It must not open it again.
    using namespace std::chrono;
    m_click_opens = !m_popup->IsShown() && steady_clock::now() - m_popup_hidden_at > milliseconds(200);
    event.Skip();
}

void FilamentGroupButton::on_click(wxCommandEvent&)
{
    const bool click_opens = m_click_opens;
    m_click_opens          = true;
    if (m_popup->CloseOnToggle() || !click_opens)
        return;
    Plater* plater = wxGetApp().plater();
    if (!plater)
        return;
    m_popup->PopupBelow(this, plater, plater->get_partplate_list().get_curr_plate(), m_is_slice_all && m_is_slice_all());
}

void FilamentGroupButton::on_update_ui(wxUpdateUIEvent& event)
{
    // The mode also changes from the plate's grouping dialog, the popup and switching plates.
    if (IsShown() && current_mode() != m_mode)
        update_label();
    event.Skip();
}

void FilamentGroupButton::update_label()
{
    m_mode = current_mode();
    SetLabel(m_compact ? wxString() : mode_label(m_mode));
    // The tooltip names the full mode, which also names the icon-only button for screen readers.
    SetToolTip(mode_name(m_mode));
    // Every mode label gets the same width, so the top bar does not move when the mode changes.
    SetMinSize(wxSize(m_compact ? 0 : m_full_width, FromDIP(24)));
    InvalidateBestSize();
}

void FilamentGroupButton::fit_width()
{
    m_full_width = 0;
    for (FilamentMapMode mode : {fmmAutoForFlush, fmmAutoForMatch, fmmManual}) {
        SetLabel(mode_label(mode));
        SetMinSize(wxSize(0, FromDIP(24)));
        m_full_width = std::max(m_full_width, GetMinSize().GetWidth());
    }
    // Button measures an icon and a label without the gap it draws between them, which would leave the
    // longest label short of its right padding.
    m_full_width += FromDIP(6);
    update_label();
}

}} // namespace Slic3r::GUI
