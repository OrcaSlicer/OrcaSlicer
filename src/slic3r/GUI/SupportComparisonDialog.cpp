#include "SupportComparisonDialog.hpp"

#include <algorithm>
#include <limits>

#include <wx/sizer.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StaticLine.hpp"
#include "format.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"

namespace Slic3r { namespace GUI {

static wxString variant_name(const SupportVariant &variant)
{
    if (! variant.enabled)
        return _L("No supports");
    switch (variant.style) {
    case smsGrid:        return _L("Grid");
    case smsSnug:        return _L("Snug");
    case smsTreeSlim:    return _L("Tree Slim");
    case smsTreeStrong:  return _L("Tree Strong");
    case smsTreeHybrid:  return _L("Tree Hybrid");
    case smsTreeOrganic: return _L("Organic");
    default:             return _L("Default");
    }
}

SupportComparisonDialog::SupportComparisonDialog(wxWindow *parent, std::unique_ptr<SupportComparison> comparison,
                                                 std::vector<SupportVariant> variants, std::optional<SupportVariant> current, const wxString &note)
    : DPIDialog(parent, wxID_ANY, _L("Compare supports"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    , m_comparison(std::move(comparison))
    , m_variants(std::move(variants))
    , m_rows(m_variants.size())
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    auto *grid = new wxFlexGridSizer(ColumnCount + 2, FromDIP(8), FromDIP(20));
    grid->AddGrowableCol(0);
    const auto add_header = [this, grid](const wxString &text, const wxString &tip) {
        auto *label = new Label(this, Label::Head_14, text);
        if (! tip.empty())
            label->SetToolTip(tip);
        grid->Add(label, 0, wxALIGN_CENTER_VERTICAL);
    };
    add_header(_L("Support style"), "");
    add_header(_L("Print time"), "");
    add_header(_L("Filament"), _L("All the filament the plate uses, supports included."));
    add_header(_L("Support"), _L("The part of the filament that goes into supports."));
    add_header(_L("Contact area"), _L("How much of the model's surface supports touch. A smaller area usually leaves fewer marks to clean up."));
    grid->AddSpacer(0);

    for (size_t i = 0; i < m_variants.size(); ++ i) {
        const bool is_current = current && *current == m_variants[i];
        const wxString name   = variant_name(m_variants[i]);
        // TRN %1% is a support style, such as "Tree Slim", that the plate is set to now.
        grid->Add(new Label(this, Label::Body_14, is_current ? format_wxstr(_L("%1% (current)"), name) : name), 0, wxALIGN_CENTER_VERTICAL);
        for (Label *&cell : m_rows[i].cells) {
            cell = new Label(this, Label::Body_14, wxString::FromUTF8("\u2013"));
            cell->SetMinSize(wxSize(FromDIP(90), -1));
            grid->Add(cell, 0, wxALIGN_CENTER_VERTICAL);
        }
        m_rows[i].use = new Button(this, _L("Use"));
        m_rows[i].use->SetStyle(ButtonStyle::Regular, ButtonType::Window);
        m_rows[i].use->Enable(false);
        m_rows[i].use->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent &) {
            m_chosen = m_variants[i];
            stop();
            EndModal(wxID_OK);
        });
        grid->Add(m_rows[i].use, 0, wxALIGN_CENTER_VERTICAL);
    }

    m_status = new Label(this, Label::Body_13, " ");
    auto *note_label = new Label(this, Label::Body_13, note);
    note_label->Wrap(FromDIP(620));

    auto *buttons = new DialogButtons(this, { "Cancel" });
    const auto cancel = [this](auto &) {
        stop();
        EndModal(wxID_CANCEL);
    };
    buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [cancel](wxCommandEvent &event) { cancel(event); });
    Bind(wxEVT_CLOSE_WINDOW, [cancel](wxCloseEvent &event) { cancel(event); });

    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(grid, 1, wxEXPAND | wxALL, FromDIP(20));
    sizer->Add(m_status, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(20));
    sizer->Add(note_label, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(20));
    sizer->Add(buttons, 0, wxEXPAND);
    SetSizerAndFit(sizer);
    CentreOnParent();
    wxGetApp().UpdateDlgDarkUI(this);

    m_thread = std::thread([this]() { run(); });
}

SupportComparisonDialog::~SupportComparisonDialog() { stop(); }

// On the worker thread.
void SupportComparisonDialog::run()
{
    set_current_thread_name("orca_supports");
    try {
        for (size_t i = 0; i < m_variants.size() && ! m_stop; ++ i) {
            CallAfter([this, i]() { show_started(i); });
            const SupportVariantResult result = m_comparison->slice(m_variants[i]);
            CallAfter([this, i, result]() { show_result(i, result); });
        }
    } catch (const CanceledException &) {
        return;
    }
    if (! m_stop)
        CallAfter([this]() { show_finished(); });
}

void SupportComparisonDialog::stop()
{
    m_stop = true;
    m_comparison->cancel();
    if (m_thread.joinable())
        m_thread.join();
}

void SupportComparisonDialog::show_started(size_t row)
{
    // TRN %1% is a support style, such as "Tree Slim"; %2% of %3% counts the styles.
    m_status->SetLabel(format_wxstr(_L("Slicing: %1% (%2% of %3%)"), variant_name(m_variants[row]), row + 1, m_variants.size()));
}

void SupportComparisonDialog::show_result(size_t row, const SupportVariantResult &result)
{
    Row &shown   = m_rows[row];
    shown.result = result;
    if (! result.error.empty()) {
        shown.cells[Time]->SetLabel(_L("Not possible"));
        for (Label *cell : shown.cells)
            cell->SetToolTip(from_u8(result.error));
    } else {
        shown.cells[Time]->SetLabel(from_u8(short_time(get_time_dhms(float(result.print_time)))));
        shown.cells[Filament]->SetLabel(wxString::Format("%.1f g", result.total_weight));
        shown.cells[Support]->SetLabel(wxString::Format("%.1f g", result.support_weight));
        shown.cells[Contact]->SetLabel(wxString::Format(wxString::FromUTF8("%.1f cm\u00B2"), result.contact_area * 0.01));
        shown.use->Enable(true);
    }
    Layout();
}

void SupportComparisonDialog::show_finished()
{
    m_status->SetLabel(_L("The lowest of each column with supports is in bold."));
    const std::array<double SupportVariantResult::*, ColumnCount> values = { &SupportVariantResult::print_time, &SupportVariantResult::total_weight,
                                                                             &SupportVariantResult::support_weight, &SupportVariantResult::contact_area };
    for (size_t column = 0; column < ColumnCount; ++ column) {
        Label *lowest = nullptr;
        double value  = std::numeric_limits<double>::max();
        for (size_t i = 0; i < m_rows.size(); ++ i)
            if (const Row &row = m_rows[i]; m_variants[i].enabled && row.result && row.result->error.empty() && (*row.result).*values[column] < value) {
                value  = (*row.result).*values[column];
                lowest = row.cells[column];
            }
        if (lowest != nullptr)
            lowest->SetFont(Label::Head_14);
    }
    Layout();
}

void SupportComparisonDialog::on_dpi_changed(const wxRect &)
{
    for (Row &row : m_rows)
        row.use->Rescale();
    Fit();
    Refresh();
}

}} // namespace Slic3r::GUI
