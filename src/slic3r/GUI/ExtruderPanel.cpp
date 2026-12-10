#include "ExtruderPanel.hpp"

#include <cstddef>
#include <string>
#include <libslic3r/NozzleInventory.hpp>
#include <vector>
#include <wx/bitmap.h>
#include <wx/control.h>
#include <wx/colour.h>
#include <wx/dcclient.h>
#include <wx/event.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/button.h>
#include <wx/settings.h>
#include <wx/dcbuffer.h>
#include <wx/scrolbar.h>
#include <wx/eventfilter.h>
#include <wx/string.h>
#include <wx/utils.h>
#include <wx/menu.h>

#include <algorithm>
#include <map>
#include <functional>
#include <memory>
#include <iterator>
#include <utility>
#include <optional>

#include "I18N.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "ExtruderHelpers.hpp"
#include "ExtruderPanelGroup.hpp"
#include "DeviceCore/DevNozzleSystem.h" // DevNozzle, for the short volume type names
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "Widgets/Button.hpp"
#include "libslic3r/PresetBundle.hpp" // project_config, for reading multi-diameter mode
#include "wxExtensions.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/StateColor.hpp"
#include "wx/graphics.h"
#include <cassert>
#include <wx/image.h>

namespace Slic3r::GUI {

// Bambu Studio's per-filament nozzle picker (FilamentNozzlePopup): diameters at the first level,
// each opening the flow types that diameter is made in, so diameter and flow are picked in one
// gesture. Studio draws its own two-popup cascade; this is the same menu built from native
// wxMenu submenus, which gives the platform's cascading menu (check mark, chevron, greyed rows).
void show_filament_nozzle_menu(wxWindow *anchor, size_t filament_index, std::function<void()> on_pick)
{
    if (!anchor || !anchor->IsShownOnScreen()) return;
    auto &bundle = *wxGetApp().preset_bundle;
    // What this slot can be set to: nozzles installed on the rack that its filament can print with.
    const auto options = bundle.filament_nozzle_options(filament_index);
    const auto &config = bundle.printers.get_edited_preset().config;
    const auto types = get_extruder_supported_nozzle_volume_types(config, 0);
    const auto *selected = bundle.project_config.option<ConfigOptionStrings>("filament_diameter_map");
    const auto *volumes = bundle.project_config.option<ConfigOptionInts>("filament_volume_map");
    std::string current_diameter = selected && filament_index < selected->size() ? selected->values[filament_index] : std::string();
    const NozzleVolumeType current_volume = volumes && filament_index < volumes->size() ?
        NozzleVolumeType(volumes->values[filament_index]) : nvtStandard;
    // Same fallback the chip applies: a slot that never got a diameter shows the first option.
    if (current_diameter.empty() && !options.empty()) current_diameter = options.front().diameter;

    const auto *def = bundle.project_config.def()->get("nozzle_volume_type");
    if (!def || !def->enum_keys_map) return;

    wxMenu menu;
    std::map<int, std::pair<std::string, NozzleVolumeType>> picks;
    // Every diameter the printer is sold in, not just the installed ones: a greyed row is what tells
    // the user a nozzle is missing from the rack or cannot print this filament.
    for (const auto &diameter : bundle.printers.diameters_of_selected_printer()) {
        auto *flows = new wxMenu;
        bool diameter_pickable = false;
        for (size_t j = 0; j < def->enum_values.size() && j < def->enum_labels.size(); ++j) {
            const auto key = def->enum_keys_map->find(def->enum_values[j]);
            if (key == def->enum_keys_map->end()) continue;
            const auto type = NozzleVolumeType(key->second);
            // Left out rather than greyed: a flow type the printer is not sold with, or a
            // combination no nozzle is made in, is nothing the user can install.
            if (type == nvtHybrid || types.count(type) == 0 || !rack_nozzle_variant_exists(diameter, type)) continue;
            const bool pickable = std::any_of(options.begin(), options.end(), [&](const PresetBundle::FilamentNozzleOption &option) {
                return option.diameter == diameter && option.volume_type == type;
            });
            const bool checked = pickable && diameter == current_diameter && type == current_volume;
            const int id = wxWindow::NewControlId();
            // A greyed row says why, as Bambu Studio's picker does in its tooltip (a native menu shows no tooltip
            // on macOS, so the reason goes into the label): the nozzle is not on the rack, or it cannot print the
            // filament of this slot.
            wxString label = _L(def->enum_labels[j]);
            if (!pickable) {
                const bool installed = std::any_of(bundle.nozzle_inventory.slots(0).begin(), bundle.nozzle_inventory.slots(0).end(),
                    [&](const NozzleSlot &slot) { return !slot.empty() && slot.diameter == diameter && slot.volume_type == type; });
                label += " (" + (installed ? _L("The filament in this slot cannot print with this nozzle") :
                                             _L("To pick this, change the nozzle settings first")) + ")";
            }
            wxMenuItem *item = flows->Append(id, label, wxEmptyString, checked ? wxITEM_CHECK : wxITEM_NORMAL);
            if (checked) item->Check(true);
            item->Enable(pickable);
            if (pickable) picks[id] = {diameter, type};
            diameter_pickable |= pickable;
        }
        if (flows->GetMenuItemCount() == 0) {
            delete flows;
            continue;
        }
        const bool checked = diameter_pickable && diameter == current_diameter;
        auto *row = new wxMenuItem(&menu, wxWindow::NewControlId(), from_u8(diameter) + " mm", wxEmptyString,
                                   checked ? wxITEM_CHECK : wxITEM_NORMAL, flows);
        menu.Append(row);
        if (checked) row->Check(true);
        row->Enable(diameter_pickable);
    }
    if (menu.GetMenuItemCount() == 0) return;

    menu.Bind(wxEVT_MENU, [anchor, filament_index, picks, on_pick](wxCommandEvent &event) {
        const auto pick = picks.find(event.GetId());
        if (pick == picks.end()) return;
        // Preset changes and the sidebar rebuild must run after the menu has unwound.
        const std::string diameter = pick->second.first;
        const NozzleVolumeType type = pick->second.second;
        anchor->CallAfter([filament_index, diameter, type, on_pick] {
            if (wxGetApp().preset_bundle->set_filament_nozzle(filament_index, diameter, type))
                on_pick();
        });
    });
    anchor->PopupMenu(&menu, wxPoint(0, anchor->GetSize().y));
}

static const wxColour SelectedBgColor      = wxColour("#009688");
static const wxColour SelectedBorderColor  = SelectedBgColor;
static const wxColour SelectedTextColor    = wxColour("#FEFEFE");
static const wxColour HasNozzleBgColor     = wxColour("#FFFFFF");
static const wxColour HasNozzleBorderColor = wxColour("#CECECE");
static const wxColour HasNozzleTextColor   = wxColour("#262E30");
static const wxColour NoNozzleBgColor      = wxColour("#FFFFFF");
static const wxColour NoNozzleBorderColor  = wxColour("#EEEEEE");
static const wxColour NoNozzleTextColor    = wxColour("#CECECE");

DiameterButtonPanel::DiameterButtonPanel(wxWindow *parent, const std::vector<wxString> &diameter_choices, bool show_title,
                                         DisabledTooltipContext tooltip_context, bool show_multi_diameter_mode)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    , m_choices(diameter_choices)
    , m_show_title(show_title)
    , m_show_multi_diameter_mode(show_multi_diameter_mode)
    , m_tooltip_context(tooltip_context)
{
    SetBackgroundColour(wxColour("#FFFFFF"));
    if (!m_choices.empty()) {
        m_selected_diameter = m_choices[0];
    }

    CreateLayout();

    wxGetApp().UpdateDarkUIWin(this);
}

void DiameterButtonPanel::CreateLayout()
{
    if (GetSizer()) { GetSizer()->Clear(true); }
    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    // The mode selector itself lives on the nozzle card (see AttachModePill); only its state is
    // mirrored here. The project config is the source of truth, so re-read it on every rebuild
    // rather than trusting a local value that a preset change may have invalidated.
    if (m_show_multi_diameter_mode) {
        const auto *bundle = wxGetApp().preset_bundle;
        m_multi_diameter_mode_enabled = bundle && multi_nozzle_diameter_mode_enabled(bundle->project_config);
        if (m_multi_diameter_mode_combo)
            m_multi_diameter_mode_combo->SetSelection(m_multi_diameter_mode_enabled ? 1 : 0);
    }

    m_title_sizer = nullptr;
    if (m_show_title) {
        auto title = new Label(this, _L("Set nozzle diameter"));
        title->SetFont(Label::Body_13);
        title->SetForegroundColour(wxColour("#ACACAC"));

        m_title_sizer = new wxBoxSizer(wxHORIZONTAL);
        m_title_sizer->Add(title, 0, wxALIGN_CENTER_VERTICAL);
        main_sizer->Add(m_title_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(4));
    }
    m_button_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_buttons.clear();
    for (const auto &diameter : m_choices) {
        auto btn = new Button(this, diameter);
        btn->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
        const int button_width = m_tooltip_context == FilamentContext ? 40 : 54;
        btn->SetMinSize(wxSize(FromDIP(button_width), FromDIP(24)));
        btn->SetMaxSize(wxSize(FromDIP(button_width), FromDIP(24)));
        btn->SetFont(Label::Body_12);
        btn->SetCornerRadius(FromDIP(6));

        UpdateSingleButtonState(btn, diameter);
        btn->Bind(wxEVT_BUTTON, &DiameterButtonPanel::OnButtonClicked, this);
        m_buttons.push_back(btn);
        m_button_sizer->Add(btn, 0, wxRIGHT, FromDIP(4));
    }

    main_sizer->Add(m_button_sizer, 0, wxALIGN_LEFT);
    SetSizer(main_sizer);
    UpdateSelectorVisibility();
    Layout();
}

void DiameterButtonPanel::FitModeComboToWidestItem()
{
    if (!m_multi_diameter_mode_combo)
        return;

    int text_w = 0;
    for (unsigned int i = 0; i < m_multi_diameter_mode_combo->GetCount(); ++i)
        text_w = std::max(text_w, m_multi_diameter_mode_combo->GetTextExtent(m_multi_diameter_mode_combo->GetString(i)).x);

    // Everything the pill draws beside the label: an inset on each side, the gap, and the chevron.
    const int reserve = 2 * MODE_PILL_PAD_X + MODE_PILL_GAP + MODE_PILL_ICON_D;
    m_multi_diameter_mode_combo->SetMinSize(wxSize(text_w + FromDIP(reserve), FromDIP(MODE_PILL_H)));
}

void DiameterButtonPanel::AttachModePill(ComboBox *pill)
{
    if (!pill || m_multi_diameter_mode_combo == pill) return;
    m_multi_diameter_mode_combo = pill;

    pill->Append(_L("Single-diameter mode"), {}); // item 0 = single, 1 = multi
    pill->Append(_L("Multi-diameter mode"), {});
    FitModeComboToWidestItem();

    pill->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &event) {
        const bool enabled = m_multi_diameter_mode_combo->GetSelection() == 1;
        SetMultiDiameterMode(enabled);
        if (m_multi_diameter_mode_callback)
            m_multi_diameter_mode_callback(enabled);
        event.Skip();
    });

    // The mode may already have been pushed in before the card existed, so replay it onto the pill.
    SetMultiDiameterMode(m_multi_diameter_mode_enabled);
    ShowModeSelector(m_mode_selector_visible);
}

void DiameterButtonPanel::RefreshLayout(const std::vector<wxString> &choices)
{
    if (choices == m_choices) { return; }
    m_choices            = choices;
    bool selected_exists = std::find(m_choices.begin(), m_choices.end(), m_selected_diameter) != m_choices.end();
    if (!selected_exists && !m_choices.empty()) { m_selected_diameter = m_choices[0]; }

    CreateLayout();

    Refresh();
}

void DiameterButtonPanel::SetMultiDiameterMode(bool enabled)
{
    m_multi_diameter_mode_enabled = enabled;
    if (m_multi_diameter_mode_combo)
        m_multi_diameter_mode_combo->SetSelection(enabled ? 1 : 0);
    ApplyMode();
}

void DiameterButtonPanel::ApplyMode()
{
    UpdateSelectorVisibility();
    // A hosting card puts the panel inside its scrolling body, so the card is an ancestor, not the parent.
    for (wxWindow *window = GetParent(); window && !window->IsTopLevel(); window = window->GetParent()) {
        if (auto *card = dynamic_cast<NozzleRackPanelGroup *>(window)) {
            card->ShowDiameterPanel(ShowsDiameterButtons());
            break;
        }
    }
}

bool DiameterButtonPanel::ShowsDiameterButtons() const
{
    return !(m_show_multi_diameter_mode && m_mode_selector_visible && m_multi_diameter_mode_enabled);
}

void DiameterButtonPanel::SetShowTitle(bool show)
{
    if (m_show_title == show)
        return;

    m_show_title = show;
    CreateLayout();
}

void DiameterButtonPanel::ShowModeSelector(bool show)
{
    if (m_mode_selector_visible != show) {
        m_mode_selector_visible = show; // remembered so a later AttachModePill replays the state
        ApplyMode();                    // a hidden selector also takes the mode out of effect
    }
    if (!m_multi_diameter_mode_combo || m_multi_diameter_mode_combo->IsShown() == show)
        return;
    m_multi_diameter_mode_combo->Show(show);
    // The pill is the card's child, so it is the card that has to re-lay out around it -- hiding it
    // also collapses the strip the card reserved for it and pulls the top border back up, which
    // changes the card's height and so the sidebar's layout too.
    if (wxWindow *card = m_multi_diameter_mode_combo->GetParent()) {
        card->Layout();
        card->Refresh();
        if (wxWindow *sidebar = card->GetParent()) sidebar->Layout();
    }
}

void DiameterButtonPanel::UpdateSelectorVisibility()
{
    if (!GetSizer()) return;
    // Only the sidebar panel (the one carrying the mode selector) drops its diameter buttons in
    // multi-diameter mode; every other context keeps them visible.
    const bool show = ShowsDiameterButtons();
    if (m_title_sizer) GetSizer()->Show(m_title_sizer, show, true);
    if (m_button_sizer) GetSizer()->Show(m_button_sizer, show, true);
    GetSizer()->Layout();
    Layout();
    if (wxWindow *parent = GetParent()) parent->Layout();
}

void DiameterButtonPanel::OnButtonClicked(wxCommandEvent &event)
{
    Button *clicked_btn = dynamic_cast<Button *>(event.GetEventObject());
    if (!clicked_btn) return;

    wxString diameter = clicked_btn->GetLabel();

    // A grey (NoNozzle) button cannot be picked; its tooltip says why. It stays enabled, because a
    // disabled window gets no mouse events and so would never show that tooltip.
    if (!clicked_btn->IsEnabled()) return;

    SetSelectedDiameter(diameter);

    event.Skip();
}

void DiameterButtonPanel::SetSelectedDiameter(const wxString &diameter)
{
    if (m_selected_diameter == diameter) {
        UpdateButtonStates();
        return;
    }

    wxString original_diameter = m_selected_diameter;
    m_selected_diameter        = diameter;
    UpdateButtonStates();

    /*wxCommandEvent evt(EVT_NOZZLE_DIAMETER_SELECTED, GetId());
    evt.SetEventObject(this);
    evt.SetString(diameter);
    evt.SetClientData(new wxString(original_diameter));
    GetEventHandler()->ProcessEvent(evt);*/
}

void DiameterButtonPanel::UpdateButtonStates()
{
    assert(m_buttons.size() == m_choices.size());
    for (size_t i = 0; i < m_buttons.size() && i < m_choices.size(); ++i) {
        UpdateSingleButtonState(m_buttons[i], m_choices[i]);
    }
}

void DiameterButtonPanel::Rescale()
{
    FitModeComboToWidestItem();
    for (auto *btn : m_buttons) {
        if (btn) {
            const int button_width = m_tooltip_context == FilamentContext ? 40 : 54;
            btn->SetMinSize(wxSize(FromDIP(button_width), FromDIP(24)));
            btn->SetMaxSize(wxSize(FromDIP(button_width), FromDIP(24)));
            btn->SetFont(Label::Body_12);
            btn->SetCornerRadius(FromDIP(6));
            btn->Rescale();
            btn->SetCenter(true);
            btn->InvalidateBestSize();
            btn->SetSize(btn->GetMinSize());
            btn->Layout();
            btn->Refresh();
        }
    }
    if (GetSizer()) {
        GetSizer()->Layout();
    }
    Layout();
    Refresh();
}

void DiameterButtonPanel::UpdateSingleButtonState(Button *btn, const wxString &diameter)
{
    if (!btn) return;

    ButtonState state = NoNozzle;

    if (diameter == m_selected_diameter) {
        state = Selected;
    } else {
        if (m_nozzle_query_callback) {
            bool has_nozzle = m_nozzle_query_callback(diameter);
            state           = has_nozzle ? HasNozzle : NoNozzle;
        } else {
            state = NoNozzle;
        }
    }

    StateColor bg_color, text_color, border_color;

    switch (state) {
    case Selected:
        bg_color.append(SelectedBgColor, StateColor::Normal);
        text_color.append(SelectedTextColor, StateColor::Normal);
        border_color.append(SelectedBorderColor, StateColor::Normal);
        break;
    case HasNozzle:
        bg_color.append(HasNozzleBgColor, StateColor::Normal);
        text_color.append(HasNozzleTextColor, StateColor::Normal);
        border_color.append(HasNozzleBorderColor, StateColor::Normal);
        break;
    case NoNozzle:
        bg_color.append(NoNozzleBgColor, StateColor::Normal);
        text_color.append(NoNozzleTextColor, StateColor::Normal);
        border_color.append(NoNozzleBorderColor, StateColor::Normal);
        break;
    }

    btn->SetBackgroundColor(bg_color);
    btn->SetTextColor(text_color);
    btn->SetBorderColor(border_color);
    btn->Enable(state != NoNozzle);
    btn->EnableTooltipEvenDisabled();

    wxString tip = m_tooltip_context == FilamentContext
        ? wxString::Format(_L("This filament does not support the %smm nozzle, or no matching nozzle is configured."), btn->GetLabel())
        : wxString::Format(_L("This printer isn’t configured with a %s mm nozzle. Please configure it in “Settings” before slicing."), btn->GetLabel());
    state == NoNozzle ? btn->SetToolTip(tip) : btn->UnsetToolTip();
    btn->Refresh();
}

namespace {
// wxOSX builds a scrolled window's scrollbars as real child windows (wxWindowMac::MacCreateScrollBars),
// created visible, and the only thing that ever hides them again is wxWindowMac::SetScrollbar, through
// DoUpdateScrollbarVisibility. The cards here either draw their own bar (SlimScrollbar) or scroll
// without one, so the native pair has to be taken off by hand -- the same thing the Windows branches
// below do through ShowScrollBar().
//
// At construction the scrolled window owns nothing but those bars and wx's grow box, so hiding every
// child is safe there and takes the grow box with it. Afterwards only the bars matter, and each
// SetScrollbar call puts them back on screen as soon as the content overflows, so every such call
// needs another pass.
#ifdef __WXOSX__
void hide_native_scrollbars(wxWindow *window, bool include_grow_box = false)
{
    if (window == nullptr) return;
    for (auto *child : window->GetChildren())
        if (include_grow_box || dynamic_cast<wxScrollBar *>(child)) child->Hide();
}
#else
inline void hide_native_scrollbars(wxWindow *, bool = false) {}
#endif
} // namespace

// Prepare-page nozzle-slot tile geometry, taken from the design: a narrow card holding the
// hotend icon with its slot number stamped on it, then the diameter over the flow type.
constexpr int    TILE_W            = 37; // design minimum; overflow scrolls instead of shrinking tiles
constexpr int    TILE_GAP          = 4;
constexpr int    TILE_RADIUS       = 4;
constexpr int    TILE_ICON_H       = 38; // the hotend images' own height, so they draw 16 wide
constexpr int    TILE_ICON_TOP     = 4;  // tile top to the icon
constexpr int    TILE_BADGE_D      = 16;
constexpr int    TILE_BADGE_TEXT_W = 12; // widest label inside the badge circle; longer labels get a smaller font
constexpr int    TILE_TEXT_GAP     = 2;  // icon bottom to the diameter line
constexpr int    TILE_EMPTY_ICON   = 16; // the "no nozzle" glyph that stands in for both text lines
constexpr int    TILE_UNKNOWN_D    = 12; // the "?" badge on an unknown tool, below the slot label
constexpr int    TILE_UNKNOWN_TOP  = 16; // icon top to the "?" badge, clear of the slot label
constexpr double TILE_DIM_OPACITY  = 0.3;

static wxColour faded_tile_colour(const wxColour &colour, const wxColour &background)
{
    auto blend = [](unsigned char foreground, unsigned char backdrop) {
        return static_cast<unsigned char>(foreground * TILE_DIM_OPACITY + backdrop * (1.0 - TILE_DIM_OPACITY) + 0.5);
    };
    return wxColour(blend(colour.Red(), background.Red()),
                    blend(colour.Green(), background.Green()),
                    blend(colour.Blue(), background.Blue()));
}

static wxBitmap faded_tile_bitmap(const wxBitmap &bitmap, const wxColour &background)
{
    wxImage image = bitmap.ConvertToImage();
    for (int y = 0; y < image.GetHeight(); ++y) {
        for (int x = 0; x < image.GetWidth(); ++x) {
            const wxColour colour(image.GetRed(x, y), image.GetGreen(x, y), image.GetBlue(x, y));
            const wxColour faded = faded_tile_colour(colour, background);
            image.SetRGB(x, y, faded.Red(), faded.Green(), faded.Blue());
        }
    }
    return wxBitmap(image, -1, bitmap.GetScaleFactor());
}

/**
 * \brief Set on \p gc the largest body font, 12 down to 8, at which \p text fits in \p max_width.
 *
 * Falls back to the smallest size when even that overflows.
 *
 * \return the font now set on \p gc
 */
static const wxFont &set_fitting_font(wxGraphicsContext &gc, const wxString &text, double max_width, const wxColour &colour)
{
    const wxFont *fonts[] = {&Label::Body_12, &Label::Body_11, &Label::Body_10, &Label::Body_9, &Label::Body_8};
    for (const wxFont *font : fonts) {
        gc.SetFont(*font, colour);
        double width = 0.0;
        gc.GetTextExtent(text, &width, nullptr);
        if (width <= max_width)
            return *font;
    }
    return *fonts[std::size(fonts) - 1];
}

/**
 * \brief One physical nozzle slot: the hotend icon carrying its slot label, then diameter + flow.
 *
 * A slot tile stands for exactly one slot, so the card can address nozzles by the label the user
 * sees on the machine. Painted whole rather than assembled from child windows: the badge has to sit
 * on top of the icon, and the dimmed state composites the entire tile at one opacity, which a tree
 * of labels and static bitmaps cannot do.
 */
class NozzleSlotTile : public wxPanel
{
public:
    /**
     * \param icon      hotend image name; the image must have the height of the single-head icon
     * \param label     short slot name stamped on the icon, such as "3", "L" or "R1"
     * \param diameter  first text line; ignored for an empty face, which shows a glyph instead
     * \param flow      second text line; ignored for an empty face
     * \param face      what the slot holds
     */
    NozzleSlotTile(wxWindow *parent, const std::string &icon, const wxString &label, const wxString &diameter, const wxString &flow, SlotFace face, bool error)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
        , m_icon(this, icon, TILE_ICON_H)
        , m_label(label)
        , m_diameter(diameter)
        , m_flow(flow)
    {
        if (face == SlotFace::Empty) m_empty_glyph.emplace(this, "nozzle_slot_empty", TILE_EMPTY_ICON);
        if (face == SlotFace::Unknown) m_unknown_badge.emplace(this, "hotend_unknown_badge", TILE_UNKNOWN_D);
        else if (error) m_unknown_badge.emplace(this, "dev_rack_nozzle_error_icon", TILE_UNKNOWN_D);
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(parent->GetBackgroundColour()); // the surface the rounded corners reveal
        update_min_size();
        Bind(wxEVT_PAINT, &NozzleSlotTile::OnPaint, this);
    }

    /**
     * \brief Mark the slot as unusable in this mode, or usable again.
     *
     * \param reason  why the slot cannot be used, shown on hover; empty means usable.
     *                An unusable tile is faded out.
     */
    void SetUnavailable(const wxString &reason)
    {
        const bool dimmed = !reason.empty();
        reason.empty() ? UnsetToolTip() : SetToolTip(reason);
        if (m_dimmed == dimmed) return;
        m_dimmed = dimmed;
        Refresh();
    }

    /// \brief Reload the icon for the current DPI and light/dark theme.
    void Rescale()
    {
        m_icon.msw_rescale();
        if (m_empty_glyph) m_empty_glyph->msw_rescale();
        if (m_unknown_badge) m_unknown_badge->msw_rescale();
        update_min_size();
        Refresh();
    }

private:
    void OnPaint(wxPaintEvent &evt);

    /// \brief Size the tile to fit its icon and both text rows at any font, language or DPI.
    void update_min_size()
    {
        wxInfoDC dc(this);
        dc.SetFont(Label::Body_12);
        const int line_h = dc.GetFontMetrics().height;
        const int height = FromDIP(TILE_ICON_TOP) + m_icon.GetBmpHeight() + FromDIP(TILE_TEXT_GAP) + 2 * line_h;
        SetMinSize(wxSize(FromDIP(TILE_W), height));
    }

    ScalableBitmap                m_icon;
    std::optional<ScalableBitmap> m_empty_glyph;   // set for an empty slot, drawn in place of the text lines
    std::optional<ScalableBitmap> m_unknown_badge; // set for an unknown tool, drawn over the hotend
    wxString                      m_label;
    wxString                      m_diameter;
    wxString                      m_flow;
    bool                          m_dimmed{false};
};

void NozzleSlotTile::OnPaint(wxPaintEvent &evt)
{
    wxAutoBufferedPaintDC dc(this);
    // wxBG_STYLE_PAINT leaves the whole client area to us and the rounded card never covers its
    // corners, so the surrounding surface has to go down first or those corners keep stale pixels.
    dc.SetBackground(wxBrush(GetBackgroundColour()));
    dc.Clear();

    std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
    if (!gc) return;
    gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);

    const wxSize size = GetSize();
    const wxColour background = GetBackgroundColour();
    auto tile_colour = StateColor::darkModeColorFor(wxColour("#E8E8E8"));
    auto badge_colour = StateColor::darkModeColorFor(wxColour("#ADADAD"));
    auto text_colour = StateColor::darkModeColorFor(wxColour("#262E30"));
    // The badge stays light in both themes, so its label keeps the dark text colour.
    auto badge_text_colour = wxColour("#262E30");
    if (m_dimmed) {
        // BeginLayer(opacity) is not implemented by wxWidgets' default GDI+ renderer on Windows.
        // Blend every visual with the card surface instead, producing the same 30% result on every
        // graphics backend.
        tile_colour       = faded_tile_colour(tile_colour, background);
        badge_colour      = faded_tile_colour(badge_colour, background);
        text_colour       = faded_tile_colour(text_colour, background);
        badge_text_colour = faded_tile_colour(badge_text_colour, background);
    }

    gc->SetPen(*wxTRANSPARENT_PEN);
    gc->SetBrush(wxBrush(tile_colour));
    gc->DrawRoundedRectangle(0, 0, size.x, size.y, FromDIP(TILE_RADIUS));

    const wxSize icon_size = m_icon.GetBmpSize();
    const double icon_x    = (size.x - icon_size.x) / 2.0;
    const double icon_y    = FromDIP(TILE_ICON_TOP);
    const wxBitmap icon = m_dimmed ? faded_tile_bitmap(m_icon.bmp(), background) : m_icon.bmp();
    gc->DrawBitmap(icon, icon_x, icon_y, icon_size.x, icon_size.y);
    if (m_unknown_badge) {
        const wxSize   mark_size = m_unknown_badge->GetBmpSize();
        const wxBitmap mark      = m_dimmed ? faded_tile_bitmap(m_unknown_badge->bmp(), background) : m_unknown_badge->bmp();
        gc->DrawBitmap(mark, (size.x - mark_size.x) / 2.0, icon_y + FromDIP(TILE_UNKNOWN_TOP), mark_size.x, mark_size.y);
    }

    // The label goes on the icon, not beside it: the tile is barely wider than the icon itself.
    // The badge stays a circle for every label; labels like "R1" take a smaller font instead.
    const double badge_d = FromDIP(TILE_BADGE_D);
    const double badge_x = (size.x - badge_d) / 2.0;
    const double badge_y = icon_y; // stamped on the icon's top edge
    gc->SetBrush(wxBrush(badge_colour));
    gc->DrawEllipse(badge_x, badge_y, badge_d, badge_d);

    // dc mirrors the label font so its metrics centre the ink on the badge.
    dc.SetFont(set_fitting_font(*gc, m_label, FromDIP(TILE_BADGE_TEXT_W), badge_text_colour));
    double text_w = 0.0, text_h = 0.0, descent = 0.0, leading = 0.0;
    gc->GetTextExtent(m_label, &text_w, &text_h, &descent, &leading);
    const wxFontMetrics label_metrics = dc.GetFontMetrics();
    const double        ink_mid       = (label_metrics.internalLeading + label_metrics.ascent) / 2.0;
    gc->DrawText(m_label, badge_x + (badge_d - text_w) / 2.0, badge_y + badge_d / 2.0 - ink_mid);

    // Rows keep the Body_12 line height so a shrunk line does not shift the one below it.
    dc.SetFont(Label::Body_12);
    const double line_h = dc.GetFontMetrics().height;
    double       y      = icon_y + icon_size.y + FromDIP(TILE_TEXT_GAP);
    if (m_empty_glyph) {
        // The glyph takes the whole text area, so an empty tile keeps the height of the others.
        const wxSize   glyph_size = m_empty_glyph->GetBmpSize();
        const wxBitmap glyph      = m_dimmed ? faded_tile_bitmap(m_empty_glyph->bmp(), background) : m_empty_glyph->bmp();
        gc->DrawBitmap(glyph, (size.x - glyph_size.x) / 2.0, y + (2 * line_h - glyph_size.y) / 2.0, glyph_size.x, glyph_size.y);
        return;
    }
    for (const wxString &line : {m_diameter, m_flow}) {
        set_fitting_font(*gc, line, size.x, text_colour);
        gc->GetTextExtent(line, &text_w, &text_h, &descent, &leading);
        gc->DrawText(line, (size.x - text_w) / 2.0, y + (line_h - text_h) / 2.0);
        y += line_h;
    }
}

/**
 * \brief Thin draggable track and thumb that scrolls \p target sideways, in place of the native bar.
 */
class SlimScrollbar : public wxPanel
{
public:
    SlimScrollbar(wxWindow *parent, wxScrolledWindow *target) : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_target(target)
    {
        SetMinSize(wxSize(-1, FromDIP(6)));
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(parent->GetBackgroundColour());

        Bind(wxEVT_PAINT, &SlimScrollbar::OnPaint, this);
        Bind(wxEVT_LEFT_DOWN, &SlimScrollbar::OnLeftDown, this);
        Bind(wxEVT_LEFT_UP, &SlimScrollbar::OnLeftUp, this);
        Bind(wxEVT_MOTION, &SlimScrollbar::OnMotion, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) { m_dragging = false; });
    }

private:
    struct ThumbGeometry
    {
        int x{0};
        int width{0};
    };

    ThumbGeometry GetThumbGeometry() const
    {
        const int width = GetClientSize().x;
        const int client_width = m_target->GetClientSize().x;
        const int virtual_width = m_target->GetVirtualSize().x;
        if (width <= 0 || client_width <= 0 || virtual_width <= client_width)
            return {0, width};

        const int thumb_width = std::max(FromDIP(24), width * client_width / virtual_width);
        int view_x = 0;
        int view_y = 0;
        int unit_x = 0;
        int unit_y = 0;
        m_target->GetViewStart(&view_x, &view_y);
        m_target->GetScrollPixelsPerUnit(&unit_x, &unit_y);
        const int scroll_x = view_x * std::max(1, unit_x);
        const int thumb_x = (width - thumb_width) * scroll_x / (virtual_width - client_width);
        return {thumb_x, thumb_width};
    }

    void ScrollToThumb(int thumb_x)
    {
        const int width = GetClientSize().x;
        const int client_width = m_target->GetClientSize().x;
        const int virtual_width = m_target->GetVirtualSize().x;
        const ThumbGeometry thumb = GetThumbGeometry();
        const int thumb_range = width - thumb.width;
        if (thumb_range <= 0 || virtual_width <= client_width) return;

        const int clamped_x = std::clamp(thumb_x, 0, thumb_range);
        const int scroll_x = clamped_x * (virtual_width - client_width) / thumb_range;
        int unit_x = 0;
        int unit_y = 0;
        m_target->GetScrollPixelsPerUnit(&unit_x, &unit_y);
        m_target->Scroll(scroll_x / std::max(1, unit_x), -1);
        Refresh();
    }

    void OnPaint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetBackgroundColour()));
        dc.Clear();

        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;

        const wxSize size = GetClientSize();
        const ThumbGeometry thumb = GetThumbGeometry();
        const double radius = size.y / 2.0;
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->SetBrush(wxBrush(StateColor::darkModeColorFor(wxColour("#F1F1F1"))));
        gc->DrawRoundedRectangle(0, 0, size.x, size.y, radius);
        gc->SetBrush(wxBrush(StateColor::darkModeColorFor(wxColour("#CECECE"))));
        gc->DrawRoundedRectangle(thumb.x, 0, thumb.width, size.y, radius);
    }

    void OnLeftDown(wxMouseEvent &event)
    {
        const ThumbGeometry thumb = GetThumbGeometry();
        m_drag_offset = event.GetX() >= thumb.x && event.GetX() < thumb.x + thumb.width
            ? event.GetX() - thumb.x
            : thumb.width / 2;
        m_dragging = true;
        if (!HasCapture()) CaptureMouse();
        ScrollToThumb(event.GetX() - m_drag_offset);
    }

    void OnLeftUp(wxMouseEvent &)
    {
        m_dragging = false;
        if (HasCapture()) ReleaseMouse();
    }

    void OnMotion(wxMouseEvent &event)
    {
        if (m_dragging && event.LeftIsDown())
            ScrollToThumb(event.GetX() - m_drag_offset);
    }

    wxScrolledWindow *m_target{nullptr};
    bool              m_dragging{false};
    int               m_drag_offset{0};
};

// ----------------------------------------------------------------------------
// HorizontalScrollView
// ----------------------------------------------------------------------------

namespace {
constexpr int SCROLLBAR_GAP     = 4;  // content bottom to the slim scrollbar
constexpr int WHEEL_SCROLL_STEP = 40; // pixels per wheel notch

/// \brief A scrolled window that never shows the native scrollbar; SlimScrollbar stands in for it.
class BarlessScrolledWindow : public wxScrolledWindow
{
public:
    explicit BarlessScrolledWindow(wxWindow *parent) : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        // wxScrolled::Create turns a style naming neither direction into both, so wxOSX builds a
        // horizontal and a vertical bar here even though this window never asks for either, and the
        // empty SetScrollbar below leaves them on screen for good. Nothing shows them again once
        // they are hidden: MacChildAdded only raises them.
        hide_native_scrollbars(this, true);
    }

    // wxScrollHelper keeps the scroll state itself and only mirrors it onto the native bar here, so
    // dropping the mirror hides the bar while scrolling keeps working. Hiding it through
    // ShowScrollbars(wxSHOW_SB_NEVER) instead would also clamp the content to the client width.
    void SetScrollbar(int, int, int, int, bool) override {}
};

/**
 * \brief Hands every wheel turn made over \p window to \p handler, whichever window Windows sent it to.
 *
 * Windows sends the wheel to the focused window -- usually the 3D canvas -- or, depending on a system
 * setting, to the innermost window under the pointer, so binding the event on one window catches it
 * only some of the time. An app-wide filter sees it in every case. A window covering this one, such
 * as a popup, keeps its wheel: only turns whose pointer is over this window or its children count.
 */
class WheelOverWindowFilter : public wxEventFilter
{
public:
    WheelOverWindowFilter(wxWindow *window, std::function<bool(const wxMouseEvent &)> handler) : m_window(window), m_handler(std::move(handler))
    { wxEvtHandler::AddFilter(this); }
    ~WheelOverWindowFilter() override { wxEvtHandler::RemoveFilter(this); }

    int FilterEvent(wxEvent &event) override
    {
        if (event.GetEventType() != wxEVT_MOUSEWHEEL || !m_window->IsShownOnScreen()) return Event_Skip;

#ifdef __WXMSW__
        wxWindow *target = wxFindWindowAtPoint(wxGetMousePosition());
#else
        wxWindow *target = dynamic_cast<wxWindow *>(event.GetEventObject());
#endif
        for (wxWindow *hit = target; hit; hit = hit->GetParent()) {
            if (hit == m_window) return m_handler(static_cast<const wxMouseEvent &>(event)) ? Event_Processed : Event_Skip;
            if (hit->IsTopLevel()) break;
        }
        return Event_Skip;
    }

private:
    wxWindow                                 *m_window;
    std::function<bool(const wxMouseEvent &)> m_handler;
};
} // namespace

HorizontalScrollView::HorizontalScrollView(wxWindow *parent) : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
{
    SetBackgroundColour(parent->GetBackgroundColour());

    m_content = new BarlessScrolledWindow(this);
    m_content->SetBackgroundColour(GetBackgroundColour());
    m_content->SetSizer(new wxBoxSizer(wxVERTICAL));
    m_content->SetScrollRate(1, 0); // horizontal only, so the content still sets the view's height

    // A wheel the filter lets through while nothing overflows would be swallowed by wxScrollHelper
    // once it reached the content; pass it on to the enclosing windows instead.
    m_content->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent &evt) {
        for (wxWindow *window = GetParent(); window && !window->IsTopLevel(); window = window->GetParent())
            if (window->GetEventHandler()->ProcessEvent(evt)) return;
    });
    m_wheel_filter = std::make_unique<WheelOverWindowFilter>(this, [this](const wxMouseEvent &evt) { return ScrollByWheel(evt); });

    m_scrollbar = new SlimScrollbar(this, m_content);
    m_scrollbar->Hide();

    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_content, 0, wxEXPAND);
    sizer->Add(m_scrollbar, 0, wxEXPAND | wxTOP, FromDIP(SCROLLBAR_GAP));
    SetSizer(sizer);
}

HorizontalScrollView::~HorizontalScrollView() = default;

wxWindow *HorizontalScrollView::Content() const { return m_content; }

wxBoxSizer *HorizontalScrollView::ContentSizer() const { return static_cast<wxBoxSizer *>(m_content->GetSizer()); }

// Overflow is judged from the content's own minimum rather than from the scrolled window, whose
// virtual size is only refreshed after it has been resized. Showing the bar here, before the view
// is laid out, lets a parent that reads the view's height right after laying it out see the bar.
bool HorizontalScrollView::Layout()
{
    m_scrollbar->Show(ContentSizer()->GetMinSize().x > GetClientSize().x);

    const bool laid_out = wxPanel::Layout();
    m_content->FitInside();
    m_content->Layout();
    m_scrollbar->Refresh();
    return laid_out;
}

bool HorizontalScrollView::ScrollByWheel(const wxMouseEvent &evt)
{
    if (!m_scrollbar->IsShown()) return false;

    const int notches = evt.GetWheelDelta() == 0 ? 0 : evt.GetWheelRotation() / evt.GetWheelDelta();
    // A horizontal wheel turns positive towards the right, a vertical one positive away from the user.
    const int direction = evt.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL ? 1 : -1;
    int       view_x = 0, view_y = 0;
    m_content->GetViewStart(&view_x, &view_y);
    m_content->Scroll(std::max(0, view_x + direction * notches * FromDIP(WHEEL_SCROLL_STEP)), -1);
    m_scrollbar->Refresh();
    return true;
}

// ----------------------------------------------------------------------------
// NozzleRackPanel — every extruder's slot tiles in one row
// ----------------------------------------------------------------------------

namespace {
wxString volume_short(NozzleVolumeType volume) { return wxString::FromUTF8(nozzle_volume_short_string(volume)); }

/**
 * \brief The label stamped on a slot tile.
 *
 * One extruder counts its slots 1..N. With two, a slot carries its side, L or R, followed by its
 * position unless it is the only slot on that side.
 */
wxString slot_label(int extruder_count, int extruder, int slot, int slots_on_extruder)
{
    if (extruder_count < 2) return wxString::Format("%d", slot + 1);

    const wxString side = extruder == 0 ? "L" : "R";
    return slots_on_extruder == 1 ? side : wxString::Format("%s%d", side, slot + 1);
}

// Why a slot cannot print at the selected diameter; empty when it can.
wxString unavailable_reason(SlotFace face, bool usable)
{
    if (usable) return {};
    switch (face) {
    case SlotFace::Empty: return _L("No nozzle is installed in this slot.");
    case SlotFace::Unknown: return _L("Hotend information is unknown. Please refresh nozzle information before use.");
    default: return _L("Nozzle diameter mismatch. This nozzle cannot be used.");
    }
}

} // namespace

NozzleRackPanel::NozzleRackPanel(wxWindow *parent) : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
{
    SetForegroundColour(wxColour("#CECECE"));
    // The panel is a region of the card that frames it, so it takes the card's surface rather than
    // naming one of its own.
    SetBackgroundColour(parent->GetBackgroundColour());

    auto *main_sizer = new wxBoxSizer(wxVERTICAL);
    // Floor the panel on the sizer, not on the window: a min height on the window would also cap it.
    main_sizer->SetMinSize(wxSize(-1, FromDIP(40)));

    // The rack stays on one line at the design's minimum tile width, so the panel is as wide as the
    // whole rack; the card scrolls it rather than shrinking or clipping the trailing slots.
    m_tile_row = new wxBoxSizer(wxHORIZONTAL);
    main_sizer->Add(m_tile_row, 0, wxEXPAND | wxTOP, FromDIP(8));

    SetSizer(main_sizer);
    Layout();

    wxGetApp().UpdateDarkUIWin(this);
}

void NozzleRackPanel::UpdateNozzles(const std::vector<std::vector<NozzleConfig>> &extruders, const wxString &selected_diameter)
{
    m_extruders         = extruders;
    m_selected_diameter = selected_diameter;
    rebuild_tiles();
}

void NozzleRackPanel::sync_machine_slots(int extruder, std::vector<MachineSlot> slots)
{
    if (extruder < 0 || extruder >= MAX_EXTRUDERS) return;
    if (m_machine_slots[extruder] == slots) return; // runs on every printer message; redraw on change only
    m_machine_slots[extruder] = std::move(slots);
    if (!m_extruders.empty()) rebuild_tiles(); // else UpdateNozzles() applies the slots when it builds the tiles
}

void NozzleRackPanel::rebuild_tiles()
{
    m_tile_row->Clear(true); // destroy the tiles from the previous projection

    const int count  = std::min(static_cast<int>(m_extruders.size()), MAX_EXTRUDERS);
    m_extruder_count = std::max(count, 1);

    const auto *bundle = wxGetApp().preset_bundle;
    const bool multi_diameter = bundle && multi_nozzle_diameter_mode_enabled(bundle->project_config);
    for (int extruder = 0; extruder < count; ++extruder)
        add_extruder_tiles(extruder, multi_diameter);

    Layout();
    Refresh();
}

void NozzleRackPanel::add_extruder_tiles(int extruder, bool multi_diameter)
{
    const std::vector<NozzleConfig> &configs = m_extruders[extruder];
    const std::vector<MachineSlot>  &machine = m_machine_slots[extruder];
    const int                        slots   = static_cast<int>(configs.size());
    for (int slot = 0; slot < slots; ++slot) {
        const NozzleConfig &cfg  = configs[slot];
        const auto          kind = slot < static_cast<int>(machine.size()) ? machine[slot] : MachineSlot::Blank;
        const bool on_selected = !cfg.is_empty() && cfg.diameter == m_selected_diameter;

        const SlotFace face = slot_face(cfg, kind);
        // An unknown nozzle has no diameter or flow; an empty slot shows a glyph in place of both lines.
        const bool     tool     = face == SlotFace::Unknown;
        const wxString diameter = tool ? wxString("-") : cfg.diameter;
        const wxString flow     = tool ? wxString() : volume_short(cfg.volume);
        const wxString label    = slot_label(m_extruder_count, extruder, slot, slots);
        auto          *tile     = new NozzleSlotTile(this, "prepare_nozzle_normal_short", label, diameter, flow, face, cfg.status == NozzleStatus::nsError);
        tile->SetName(wxString::Format(_L("Nozzle %s: %s"), label, format_nozzle_spec(cfg)));
        // Single-diameter mode dims every slot that cannot print at the selected diameter and says why on hover.
        tile->SetUnavailable(cfg.status == NozzleStatus::nsError ? _L("Hotend information is abnormal. Please refresh nozzle information before use.") :
                             unavailable_reason(face, multi_diameter || on_selected));

        if (!m_tile_row->IsEmpty()) m_tile_row->AddSpacer(FromDIP(TILE_GAP));
        m_tile_row->Add(tile, 1, wxALIGN_CENTER_VERTICAL);
        wxGetApp().UpdateDarkUIWin(tile); // tiles are created after the constructor's dark-mode pass
    }
}

void NozzleRackPanel::Rescale()
{
    for (wxSizerItem *item : m_tile_row->GetChildren())
        if (auto *tile = dynamic_cast<NozzleSlotTile *>(item->GetWindow())) tile->Rescale();

    Layout();
    Refresh();
}

} // namespace Slic3r::GUI
