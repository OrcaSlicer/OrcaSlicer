#include "SupportComparisonDialog.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <wx/colour.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/toplevel.h>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/ProgressBar.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/StaticBox.hpp"
#include "format.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Support/SupportComparison.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"

namespace Slic3r { namespace GUI {

static constexpr int PROGRESS_STEPS = 1000;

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

    // Rows are boxes of their own, so that one can be highlighted; fixed widths line their columns up.
    const int  name_width = FromDIP(190), cell_width = FromDIP(100), use_width = FromDIP(70);
    auto      *table      = new wxBoxSizer(wxVERTICAL);
    auto      *headers    = new wxBoxSizer(wxHORIZONTAL);
    const auto add_header = [this, headers](const wxString &text, const wxString &tip, int width) {
        auto *label = new Label(this, Label::Head_14, text);
        label->SetMinSize(wxSize(width, -1));
        if (! tip.empty())
            label->SetToolTip(tip);
        headers->Add(label, 0, wxALIGN_CENTER_VERTICAL);
    };
    headers->AddSpacer(FromDIP(12));
    add_header(_L("Support style"), "", name_width);
    add_header(_L("Print time"), "", cell_width);
    add_header(_L("Filament"), _L("All the filament the plate uses, supports included."), cell_width);
    add_header(_L("Support"), _L("The part of the filament that goes into supports."), cell_width);
    add_header(_L("Overhangs held"), _L("How much of the overhangs has a support under it, or is short enough to bridge."), cell_width + FromDIP(20));
    add_header(_L("Contact area"), _L("How much of the model's surface supports touch. A smaller area usually leaves fewer marks to clean up."), cell_width);
    table->Add(headers, 0, wxBOTTOM, FromDIP(6));

    for (size_t i = 0; i < m_variants.size(); ++ i) {
        Row           &row        = m_rows[i];
        const bool     is_current = current && *current == m_variants[i];
        const wxString name       = variant_name(m_variants[i]);
        row.box = new StaticBox(this);
        row.box->SetCornerRadius(FromDIP(6));
        row.box->SetBorderWidth(0);
        row.box->SetBackgroundColor(wxColour("#FFFFFF"));
        auto *line = new wxBoxSizer(wxHORIZONTAL);
        line->AddSpacer(FromDIP(12));
        // TRN %1% is a support style, such as "Tree Slim", that the plate is set to now.
        row.name = new Label(row.box, Label::Body_14, is_current ? format_wxstr(_L("%1% (current)"), name) : name);
        row.name->SetMinSize(wxSize(name_width, -1));
        line->Add(row.name, 0, wxALIGN_CENTER_VERTICAL);
        for (size_t column = 0; column < ColumnCount; ++ column) {
            row.cells[column] = new Label(row.box, Label::Body_14, wxString::FromUTF8("\u2013"));
            row.cells[column]->SetMinSize(wxSize(column == Held ? cell_width + FromDIP(20) : cell_width, -1));
            line->Add(row.cells[column], 0, wxALIGN_CENTER_VERTICAL);
        }
        row.use = new Button(row.box, _L("Use"));
        row.use->SetStyle(ButtonStyle::Regular, ButtonType::Window);
        row.use->SetMinSize(wxSize(use_width, row.use->GetMinSize().y));
        row.use->Enable(false);
        row.use->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent &) {
            m_chosen = m_variants[i];
            stop();
            EndModal(wxID_OK);
        });
        line->Add(row.use, 0, wxALIGN_CENTER_VERTICAL | wxTOP | wxBOTTOM | wxRIGHT, FromDIP(5));
        row.box->SetSizer(line);
        table->Add(row.box, 0, wxEXPAND | wxBOTTOM, FromDIP(2));
    }

    m_progress = new ProgressBar(this, wxID_ANY, PROGRESS_STEPS);
    m_progress->SetHeight(FromDIP(8));
    m_progress->SetMaxSize(wxSize(-1, FromDIP(8)));
    m_progress->SetProgressForedColour(StateColor::darkModeColorFor(wxColour("#DFDFDF")));
    m_progress->SetDoubleBuffered(true);
    m_status = new Label(this, Label::Body_13, " ");
    auto *note_label = new Label(this, Label::Body_13, note);
    note_label->Wrap(FromDIP(680));

    auto *buttons = new DialogButtons(this, { "Cancel" });
    const auto cancel = [this](auto &) {
        stop();
        EndModal(wxID_CANCEL);
    };
    buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [cancel](wxCommandEvent &event) { cancel(event); });
    Bind(wxEVT_CLOSE_WINDOW, [cancel](wxCloseEvent &event) { cancel(event); });

    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(table, 1, wxEXPAND | wxALL, FromDIP(20));
    sizer->Add(m_progress, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(20));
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
            const auto progress = [this, i](double done) {
                const int step = int((double(i) + done) / double(m_variants.size()) * PROGRESS_STEPS);
                if (step <= m_reported)
                    return;
                m_reported = step;
                CallAfter([this, step]() { m_progress->SetValue(step); });
            };
            const SupportVariantResult result = m_comparison->slice(m_variants[i], progress);
            progress(1.);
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
    m_rows[row].cells[Time]->SetLabel(_L("Slicing..."));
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
        shown.cells[Held]->SetLabel(wxString::Format("%.0f%%", 100. * result.overhangs_held));
        shown.cells[Contact]->SetLabel(wxString::Format(wxString::FromUTF8("%.1f cm\u00B2"), result.contact_area * 0.01));
        shown.use->Enable(true);
    }
    Layout();
}

void SupportComparisonDialog::show_finished()
{
    m_progress->SetValue(PROGRESS_STEPS);
    std::vector<SupportVariantResult> results;
    for (const Row &row : m_rows)
        results.push_back(row.result.value_or(SupportVariantResult{ "?" }));
    const std::optional<size_t> best = best_support_variant(m_variants, results);
    if (best) {
        highlight(m_rows[*best]);
        const wxString name = variant_name(m_variants[*best]);
        m_status->SetLabel(m_variants[*best].enabled ?
            // TRN %1% is a support style, such as "Tree Slim".
            format_wxstr(_L("Best: %1%. It holds about as much of the overhangs as any style can, and touches the model least of the quickest ones."), name) :
            format_wxstr(_L("Best: %1%. Supports would hold hardly any more of the overhangs."), name));
    } else
        m_status->SetLabel(" ");
    Layout();
}

void SupportComparisonDialog::highlight(Row &row)
{
    row.box->SetBackgroundColor(wxColour("#009688")); // which the box makes darker in dark mode
    const wxColour background = StateColor::darkModeColorFor(wxColour("#009688"));
    const auto show = [&background](Label *label) {
        label->SetFont(Label::Head_14);
        label->SetBackgroundColour(background);
        label->SetForegroundColour(*wxWHITE);
    };
    show(row.name);
    for (Label *cell : row.cells)
        show(cell);
    row.use->SetBackgroundColour(background); // shows at its corners
    row.box->Refresh();
}

void SupportComparisonDialog::on_dpi_changed(const wxRect &)
{
    for (Row &row : m_rows)
        row.use->Rescale();
    Fit();
    Refresh();
}

}} // namespace Slic3r::GUI
