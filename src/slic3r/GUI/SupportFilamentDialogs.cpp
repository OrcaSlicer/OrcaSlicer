#include "SupportFilamentDialogs.hpp"

#include "GUI_App.hpp"
#include "GUI.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/SupportFilamentRules.hpp"
#include "slic3r/Utils/MacDarkMode.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/CheckBox.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StaticBox.hpp"

#include <wx/colour.h>
#include <string>
#include <vector>
#include <slic3r/GUI/GUI_Utils.hpp>
#include <algorithm>
#include <slic3r/GUI/wxExtensions.hpp>
#include <libslic3r/Config.hpp>
#include <wx/display.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/scrolwin.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/panel.h>
#include <wx/toplevel.h>
#include <wx/utils.h>

#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r { namespace GUI {
namespace {

constexpr int GUIDE_DIALOG_WIDTH       = 580;
constexpr int GUIDE_TEXT_WIDTH         = 513;
constexpr int GUIDE_IMAGE_HEIGHT       = 206;
constexpr int GUIDE_IMAGE_HEIGHT_ZH_CN = 212;
constexpr int GUIDE_PANEL_WIDTH        = 322;
constexpr int GUIDE_PANEL_HEIGHT       = 238;
constexpr int FIRST_COLUMN_WIDTH       = 190;
constexpr int VALUE_COLUMN_WIDTH       = 150;
constexpr int TABLE_WIDTH              = FIRST_COLUMN_WIDTH + 2 * VALUE_COLUMN_WIDTH;
constexpr int TABLE_MIN_ROW_HEIGHT     = 24;
constexpr int TABLE_CELL_PADDING       = 6;
constexpr int TABLE_ROW_PADDING        = 4;

wxColour table_heading_background()
{
    return wxGetApp().dark_mode() ? wxColour(63, 63, 70) : wxColour(107, 107, 107);
}

wxColour table_row_background()
{
    return wxGetApp().dark_mode() ? wxColour(76, 76, 85) : wxColour(248, 248, 248);
}

bool is_zh_cn_language()
{
    return wxGetApp().current_language_code().BeforeFirst('_') == "zh";
}

wxFont guide_body_font()
{
    return is_zh_cn_language() ? Label::Body_13 : Label::Body_14;
}

wxSizer* CreateBulletRow(wxWindow* parent, const wxString& text)
{
    auto* row = new wxBoxSizer(wxHORIZONTAL);

    auto* bullet = new wxStaticText(parent, wxID_ANY, wxString::FromUTF8("•"), wxDefaultPosition,
                                    wxSize(parent->FromDIP(14), -1));
    bullet->SetFont(guide_body_font());
    bullet->SetForegroundColour(wxColour("#18181B"));
    row->Add(bullet, 0, wxALIGN_TOP, 0);

    auto* label = new Label(parent, guide_body_font(), text, LB_AUTO_WRAP, wxSize(parent->FromDIP(GUIDE_TEXT_WIDTH), -1));
    label->SetForegroundColour(wxColour("#18181B"));
    row->Add(label, 1, wxEXPAND, 0);

    return row;
}

std::string guide_image_name()
{
    return is_zh_cn_language() ? "support_filament_guide_zh_CN" : "support_filament_guide";
}

int guide_image_height()
{
    return is_zh_cn_language() ? GUIDE_IMAGE_HEIGHT_ZH_CN : GUIDE_IMAGE_HEIGHT;
}

void set_static_text_colour(wxWindow* window, const wxColour& colour)
{
    if (auto* text = dynamic_cast<wxStaticText*>(window))
        text->SetForegroundColour(colour);
    for (auto* child : window->GetChildren())
        set_static_text_colour(child, colour);
}

wxPanel* CreateTableRow(wxWindow* parent, const wxString& first, const wxString& second, const wxString& third, bool heading = false)
{
    auto* row = new wxPanel(parent);
    row->SetBackgroundColour(heading ? table_heading_background() : table_row_background());

    auto*     cells    = new wxBoxSizer(wxHORIZONTAL);
    const int padding  = row->FromDIP(TABLE_CELL_PADDING);
    auto      add_cell = [&](const wxString& text, int column_width) {
        const int  width = row->FromDIP(column_width) - 2 * padding;
        const long style = LB_AUTO_WRAP | (heading ? wxALIGN_CENTER_HORIZONTAL : wxALIGN_LEFT);
        auto*      label = new Label(row, Label::Body_13, text, style, wxSize(width, -1));
        label->SetForegroundColour(heading ? *wxWHITE : wxColour(107, 107, 107));
        cells->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, padding);
    };
    add_cell(first, FIRST_COLUMN_WIDTH);
    add_cell(second, VALUE_COLUMN_WIDTH);
    add_cell(third, VALUE_COLUMN_WIDTH);

    auto* row_sizer = new wxBoxSizer(wxVERTICAL);
    row_sizer->SetMinSize(-1, row->FromDIP(TABLE_MIN_ROW_HEIGHT));
    row_sizer->Add(cells, 1, wxEXPAND | wxTOP | wxBOTTOM, row->FromDIP(TABLE_ROW_PADDING));
    row->SetSizer(row_sizer);
    return row;
}

} // namespace

SupportParameterDiffDialog::SupportParameterDiffDialog(Mode mode, std::vector<Item> items)
    : DPIDialog(static_cast<wxWindow*>(wxGetApp().mainframe),
                wxID_ANY,
                _L("Recommendation"),
                wxDefaultPosition,
                wxDefaultSize,
                wxCAPTION | wxCLOSE_BOX)
{
    const bool recommendation = mode == Mode::ApplyRecommendation;
    SetBackgroundColour(*wxWHITE);

    auto* main_sizer = new wxBoxSizer(wxVERTICAL);
    auto* top_line   = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    top_line->SetBackgroundColour(wxColour(166, 169, 170));
    main_sizer->Add(top_line, 0, wxEXPAND, 0);
    main_sizer->AddSpacer(FromDIP(20));

    const wxSize message_size(FromDIP(TABLE_WIDTH), -1);
    auto* message = new Label(this, Label::Body_13,
                              recommendation ?
                                  _L("When using support filament as the support interface, the following settings are recommended:") :
                                  _L("If the support filament is not used for the support interface, do you want to stop using the "
                                     "support filament? After stopping, the following settings will be restored to the default values."),
                              LB_AUTO_WRAP, message_size);
    message->SetForegroundColour(wxColour(38, 46, 48));
    main_sizer->Add(message, 0, wxLEFT | wxRIGHT, FromDIP(20));
    main_sizer->AddSpacer(FromDIP(12));

    m_table = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxBORDER_NONE);
    m_table->SetBackgroundColour(table_row_background());
    auto* table_sizer = new wxBoxSizer(wxVERTICAL);
    auto* heading_row = CreateTableRow(m_table, _L("Settings"), _L("Current Value"),
                                       recommendation ? _L("Recommended Value") : _L("Default Value"), true);
    table_sizer->Add(heading_row, 0, wxEXPAND, 0);
    for (const Item& item : items)
        table_sizer->Add(CreateTableRow(m_table, item.name, item.current_value, item.target_value), 0, wxEXPAND, 0);
    m_table->SetSizer(table_sizer);
    main_sizer->Add(m_table, 0, wxLEFT | wxRIGHT, FromDIP(20));
    main_sizer->AddSpacer(FromDIP(recommendation ? 10 : 9));

    auto* confirm_message = new Label(this, Label::Body_13,
                                      recommendation ? _L("Do you want to change the settings above to the recommended values?") :
                                                       _L("Do you want to restore the settings above to the default values?"),
                                      LB_AUTO_WRAP, message_size);
    confirm_message->SetForegroundColour(wxColour(38, 46, 48));
    main_sizer->Add(confirm_message, 0, wxLEFT | wxRIGHT, FromDIP(20));
    main_sizer->AddSpacer(FromDIP(14));

    auto* button_sizer = new wxBoxSizer(wxHORIZONTAL);
    button_sizer->AddStretchSpacer();
    auto* yes_button = new Button(this, _L("Yes"));
    yes_button->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    yes_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_YES); });
    button_sizer->Add(yes_button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(ButtonProps::ChoiceButtonGap()));

    auto* no_button = new Button(this, _L("No"));
    no_button->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    no_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_NO); });
    button_sizer->Add(no_button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(ButtonProps::ChoiceButtonGap()));
    button_sizer->Add(0, 0, 0, wxRIGHT, FromDIP(20));
    main_sizer->Add(button_sizer, 0, wxEXPAND | wxTOP, FromDIP(6));
    main_sizer->AddSpacer(FromDIP(18));

    SetSizer(main_sizer);
    fit_to_display();
    Center(wxBOTH);
    Bind(wxEVT_SHOW, [yes_button](wxShowEvent& event) {
        event.Skip();
        if (event.IsShown())
            yes_button->CallAfter([yes_button]() { yes_button->SetFocus(); });
    });
    wxGetApp().UpdateDlgDarkUI(this);
    // The dark walker maps white to a dark tone; keep the heading readable.
    if (wxGetApp().dark_mode()) {
#ifdef __WXMAC__
        set_dialog_dark_appearance(GetHandle());
#endif
        set_static_text_colour(heading_row, *wxWHITE);
    }
}

void SupportParameterDiffDialog::fit_to_display()
{
    // Measure the wrapped rows at full column width before limiting the viewport.
    auto* sizer = GetSizer();
    m_table->SetScrollRate(0, FromDIP(10));
    m_table->SetMinSize(m_table->GetSizer()->GetMinSize());
    sizer->SetDimension(wxPoint(0, 0), sizer->GetMinSize());

    const wxSize content      = m_table->GetSizer()->GetMinSize();
    wxSize       view         = content;
    const int    fixed_height = ClientToWindowSize(sizer->GetMinSize()).y - m_table->GetMinSize().y;
    const int    work_height  = wxDisplay(IsShown() || !GetParent() ? this : GetParent()).GetClientArea().GetHeight();
    if (work_height > 0 && fixed_height + content.y > work_height) {
        // Keep the prompts and buttons outside the scrollable area and leave the last column intact.
        view.y              = std::max(FromDIP(TABLE_MIN_ROW_HEIGHT), work_height * 4 / 5 - fixed_height);
        const int scrollbar = wxSystemSettings::GetMetric(wxSYS_VSCROLL_X, m_table);
        view.x += scrollbar > 0 ? scrollbar : FromDIP(16);
    }
    m_table->SetMinSize(view);
    m_table->SetVirtualSize(content);
    Fit();
    Layout();
}

void SupportParameterDiffDialog::on_dpi_changed(const wxRect& suggested_rect) { fit_to_display(); }

SupportFilamentGuideDialog::SupportFilamentGuideDialog(const std::string& guide_url)
    : DPIDialog(static_cast<wxWindow*>(wxGetApp().mainframe),
                wxID_ANY,
                _L("Support Filament User Guide"),
                wxDefaultPosition,
                wxDefaultSize,
                wxCAPTION | wxCLOSE_BOX)
{
    SetBackgroundColour(*wxWHITE);
    SetFont(wxGetApp().normal_font());

    auto* root = new wxBoxSizer(wxVERTICAL);

    auto* content = new wxBoxSizer(wxVERTICAL);
    root->Add(content, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(20));

    content->Add(CreateBulletRow(this, _L("If you are using support filament for the first time, "
                                          "we strongly recommend reading the official guide first to avoid poor print results.")),
                 0, wxLEFT, FromDIP(12));
    content->AddSpacer(FromDIP(10));
    content->Add(CreateBulletRow(this, _L("To use this support filament, go to the Process settings and change "
                                          "\u201cSupport/raft interface\u201d to the corresponding filament, "
                                          "and the appropriate support parameters will be recommended for you automatically.")),
                 0, wxLEFT, FromDIP(12));
    content->AddSpacer(FromDIP(12));

    auto* image_panel = new StaticBox(this, wxID_ANY, wxDefaultPosition, wxSize(FromDIP(GUIDE_PANEL_WIDTH), FromDIP(GUIDE_PANEL_HEIGHT)),
                                      wxTAB_TRAVERSAL | wxBORDER_NONE);
    image_panel->SetBackgroundColorNormal(wxColour("#F7F7F7"));
    image_panel->SetCornerRadius(FromDIP(4));
    auto* image_sizer = new wxBoxSizer(wxVERTICAL);
    ScalableBitmap guide_bitmap(this, guide_image_name(), guide_image_height());
    m_guide_bitmap = new wxStaticBitmap(image_panel, wxID_ANY, guide_bitmap.bmp());
    image_sizer->Add(m_guide_bitmap, 1, wxALIGN_CENTER, 0);
    image_panel->SetSizer(image_sizer);
    content->Add(image_panel, 0, wxLEFT, FromDIP(12));

    root->AddSpacer(FromDIP(20));

    auto* divider = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, FromDIP(1)), wxBORDER_NONE);
    divider->SetBackgroundColour(wxGetApp().dark_mode() ? wxColour("#3F3E47") : wxColour("#DEDEE0"));
    root->Add(divider, 0, wxEXPAND, 0);

    auto* footer = new wxBoxSizer(wxHORIZONTAL);
    m_dont_show_checkbox = new ::CheckBox(this);
    footer->Add(m_dont_show_checkbox, 0, wxALIGN_CENTER_VERTICAL, 0);
    auto* checkbox_label = new wxStaticText(this, wxID_ANY, _L("Don't remind me again"));
    checkbox_label->SetFont(guide_body_font());
    checkbox_label->SetForegroundColour(wxColour("#18181B"));
    footer->Add(checkbox_label, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
    footer->AddStretchSpacer();

    m_got_it_button = new Button(this, _L("Got it"));
    m_got_it_button->SetStyle(ButtonStyle::Regular, ButtonType::Choice);
    m_got_it_button->SetMinSize(FromDIP(wxSize(is_zh_cn_language() ? 108 : 130, 32)));
    m_got_it_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
    footer->Add(m_got_it_button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));

    m_guide_button = new Button(this, _L("View Guide"));
    m_guide_button->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_guide_button->SetMinSize(FromDIP(wxSize(is_zh_cn_language() ? 120 : 130, 32)));
    m_guide_button->Bind(wxEVT_BUTTON, [guide_url](wxCommandEvent&) { wxGetApp().open_browser_with_warning_dialog(from_u8(guide_url)); });
    footer->Add(m_guide_button, 0, wxALIGN_CENTER_VERTICAL, 0);

    root->AddSpacer(FromDIP(15));
    root->Add(footer, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(20));
    root->AddSpacer(FromDIP(14));

    SetSizer(root);
    SetMinSize(FromDIP(wxSize(GUIDE_DIALOG_WIDTH, -1)));
    root->SetDimension(wxPoint(0, 0), root->GetMinSize());
    Fit();
    Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
        event.Skip();
        CallAfter([this]() { SetFocus(); });
    });
    Center(wxBOTH);
    wxGetApp().UpdateDlgDarkUI(this);
    if (wxGetApp().dark_mode()) {
#ifdef __WXMAC__
        set_dialog_dark_appearance(GetHandle());
#endif
        set_static_text_colour(this, *wxWHITE);
    }
}

bool SupportFilamentGuideDialog::dont_show_again() const { return m_dont_show_checkbox != nullptr && m_dont_show_checkbox->GetValue(); }

void SupportFilamentGuideDialog::on_dpi_changed(const wxRect& suggested_rect)
{
    if (m_dont_show_checkbox != nullptr)
        m_dont_show_checkbox->Rescale();
    if (m_got_it_button != nullptr)
        m_got_it_button->Rescale();
    if (m_guide_button != nullptr)
        m_guide_button->Rescale();
    if (m_guide_bitmap != nullptr) {
        ScalableBitmap guide_bitmap(this, guide_image_name(), guide_image_height());
        m_guide_bitmap->SetBitmap(guide_bitmap.bmp());
    }
    Fit();
}

void show_support_filament_guide_if_needed(const Preset& preset)
{
    const SupportFilamentKind kind = classify_support_filament(preset.config);
    if (kind == SupportFilamentKind::None)
        return;

    const std::string guide_url = support_filament_guide_url(kind, into_u8(wxGetApp().current_language_code()));
    if (guide_url.empty())
        return;

    const auto* vendor_opt = preset.config.option<ConfigOptionStrings>("filament_vendor");
    if (vendor_opt == nullptr || vendor_opt->empty())
        return;

    const std::string vendor = vendor_opt->get_at(0);
    if (!boost::algorithm::iequals(vendor, "Snapmaker"))
        return;

    AppConfig* app_config = wxGetApp().app_config;
    if (app_config == nullptr)
        return;

    const int choice = support_guide_choice_from_string(app_config->get("support_material_guide_choice"));
    if (support_guide_choice_hidden(choice, kind))
        return;

    SupportFilamentGuideDialog dialog(guide_url);
    dialog.ShowModal();
    if (!dialog.dont_show_again())
        return;

    const int updated_choice = choice | support_guide_choice_bit(kind);
    app_config->set("support_material_guide_choice", std::to_string(updated_choice));
    app_config->save();
}

}} // namespace Slic3r::GUI
