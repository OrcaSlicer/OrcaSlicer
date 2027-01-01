#include "PrintHistoryView.hpp"

#include "../DeviceManager.hpp"
#include "../GUI.hpp"
#include "../GUI_App.hpp"
#include "../I18N.hpp"
#include "../MsgDialog.hpp"
#include "../Widgets/Button.hpp"
#include "../Widgets/Label.hpp"
#include "../Widgets/TextInput.hpp"
#include "../format.hpp"
#include "OPCPCommands.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <wx/checkbox.h>
#include <wx/colour.h>
#include <wx/dataview.h>
#include <wx/datetime.h>
#include <wx/dvrenderers.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/variant.h>
#include <wx/vector.h>
#include <wx/wrapsizer.h>

namespace Slic3r {
namespace GUI {

PrintHistoryView::PrintHistoryView(wxWindow* parent, std::function<MachineObject*()> selected_machine)
    : wxPanel(parent, wxID_ANY)
    , m_selected_machine(std::move(selected_machine))
{
    SetBackgroundColour(0xEEEEEE);
    Hide();

    // The History view: search, status, date and deletion controls, a line on the state of the
    // history, and its jobs, newest first.
    // TRN A text field of the printer's print history: matches a job's file name.
    m_history_filter = new ::TextInput(this, "", _L("Filter file name"), "", wxDefaultPosition,
                                       wxSize(FromDIP(260), -1), wxTE_PROCESS_ENTER);
    m_history_filter->SetName("history_filter");
    // TRN A text field of the print history: the first date of a range, as YYYY-MM-DD or Unix seconds.
    m_history_since = new ::TextInput(this, "", _L("Since (YYYY-MM-DD)"), "", wxDefaultPosition,
                                      wxSize(FromDIP(180), -1), wxTE_PROCESS_ENTER);
    m_history_since->SetName("history_since");
    // TRN A text field of the print history: the last date of a range, as YYYY-MM-DD or Unix seconds.
    m_history_until = new ::TextInput(this, "", _L("Until (YYYY-MM-DD)"), "", wxDefaultPosition,
                                      wxSize(FromDIP(180), -1), wxTE_PROCESS_ENTER);
    m_history_until->SetName("history_until");
    // TRN A button of the printer's print history: applies the filter fields to the list.
    m_history_apply = new ::Button(this, _L("Apply"));
    // TRN A button of the printer's print history: asks for the next page of jobs.
    m_history_more  = new ::Button(this, _L("Load more"));
    // TRN A button of the printer's print history: deletes the jobs selected in the list.
    m_history_delete_selected = new ::Button(this, _L("Delete selected"));
    // TRN A button of the printer's print history: deletes the jobs that started in the date range.
    m_history_delete_range    = new ::Button(this, _L("Delete by date"));
    // TRN A button of the printer's print history: deletes every job the printer keeps.
    m_history_delete_all      = new ::Button(this, _L("Delete all"));
    for (auto* button : {m_history_apply, m_history_more, m_history_delete_selected, m_history_delete_range, m_history_delete_all}) {
        button->SetFont(Label::Body_12);
        button->SetCornerRadius(12);
        button->SetPaddingSize({10, 6});
        button->SetCanFocus(false);
    }
    m_history_apply->SetBorderWidth(0);
    m_history_apply->SetBackgroundColorNormal(wxColor("#009688"));
    m_history_apply->SetTextColorNormal(*wxWHITE);
    m_history_more->SetBorderWidth(0);
    m_history_more->SetBackgroundColorNormal(wxColor("#009688"));
    m_history_more->SetTextColorNormal(*wxWHITE);
    m_history_delete_selected->SetBorderColorNormal(wxColor("#FF6F00"));
    m_history_delete_selected->SetTextColorNormal(wxColor("#FF6F00"));
    m_history_delete_range->SetBorderColorNormal(wxColor("#FF6F00"));
    m_history_delete_range->SetTextColorNormal(wxColor("#FF6F00"));
    m_history_delete_all->SetBorderColorNormal(wxColor("#FF6F00"));
    m_history_delete_all->SetTextColorNormal(wxColor("#FF6F00"));

    struct StatusChoice
    {
        const char* value;
        wxString    label;
    };
    const StatusChoice status_choices[] = {
        {"completed", _L("Completed")},
        {"cancelled", _L("Canceled")},
        {"failed", _L("Failed")},
        {"interrupted", _L("Interrupted")},
        {"printing", _L("Printing")},
        {"paused", _L("Paused")},
    };
    auto* status_sizer = new wxWrapSizer(wxHORIZONTAL);
    for (const StatusChoice& choice : status_choices) {
        auto* check = new wxCheckBox(this, wxID_ANY, choice.label);
        check->SetName(wxString("history_status_") + choice.value);
        m_history_status_checks.push_back(check);
        m_history_status_values.emplace_back(choice.value);
        status_sizer->Add(check, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    }

    auto* history_filters_sizer = new wxBoxSizer(wxHORIZONTAL);
    history_filters_sizer->Add(m_history_filter, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_filters_sizer->Add(m_history_apply, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_filters_sizer->Add(m_history_more, 0, wxALIGN_CENTER_VERTICAL);
    auto* history_dates_sizer = new wxBoxSizer(wxHORIZONTAL);
    history_dates_sizer->Add(m_history_since, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_dates_sizer->Add(m_history_until, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_dates_sizer->Add(m_history_delete_selected, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_dates_sizer->Add(m_history_delete_range, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    history_dates_sizer->Add(m_history_delete_all, 0, wxALIGN_CENTER_VERTICAL);
    auto* history_controls_sizer = new wxBoxSizer(wxVERTICAL);
    history_controls_sizer->Add(history_filters_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
    history_controls_sizer->Add(history_dates_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(8));
    history_controls_sizer->Add(status_sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(8));

    m_history_status = new ::Label(this, "");
    m_history_list   = new wxDataViewListCtrl(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxDV_ROW_LINES | wxDV_MULTIPLE);
    m_history_list->SetName("print_history");
    m_history_list->AppendTextColumn(_L("File"), wxDATAVIEW_CELL_INERT, FromDIP(320), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    m_history_list->AppendTextColumn(_L("Result"), wxDATAVIEW_CELL_INERT, FromDIP(110), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: when a job started.
    m_history_list->AppendTextColumn(_L("Started"), wxDATAVIEW_CELL_INERT, FromDIP(150), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: when a job ended.
    m_history_list->AppendTextColumn(_L("Ended"), wxDATAVIEW_CELL_INERT, FromDIP(150), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: how long a job printed, without its pauses.
    m_history_list->AppendTextColumn(_L("Duration"), wxDATAVIEW_CELL_INERT, FromDIP(100), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    wxBoxSizer* history_sizer = new wxBoxSizer(wxVERTICAL);
    history_sizer->Add(history_controls_sizer, 0, wxEXPAND);
    history_sizer->Add(m_history_status, 0, wxEXPAND | wxALL, FromDIP(12));
    history_sizer->Add(m_history_list, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    SetSizer(history_sizer);
    wxGetApp().UpdateDVCDarkUI(m_history_list);

    // History filters, paging and deletion
    auto history_apply = [this](wxCommandEvent&) { applyHistoryFilters(); };
    m_history_filter->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, history_apply);
    m_history_since->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, history_apply);
    m_history_until->GetTextCtrl()->Bind(wxEVT_TEXT_ENTER, history_apply);
    m_history_apply->Bind(wxEVT_COMMAND_BUTTON_CLICKED, history_apply);
    m_history_more->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) { requestMoreHistory(); });
    m_history_delete_selected->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) { deleteHistorySelected(); });
    m_history_delete_range->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) { deleteHistoryRange(); });
    m_history_delete_all->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent&) { deleteHistoryAll(); });
    m_history_list->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent& e) {
        e.Skip();
        if (MachineObject* obj = selectedHistoryObject(false))
            updateHistoryControls(obj);
    });
}

void PrintHistoryView::Update(MachineObject* obj, bool available)
{
    m_machine        = obj ? obj->get_dev_id() : "";
    m_offers_history = available;
}

void PrintHistoryView::Reset()
{
    m_history_view_updates        = -1;
    m_history_delete_view_updates = -1;
    m_history_delete_message.clear();
    m_history_job_ids.clear();
}

void PrintHistoryView::Activate()
{
    m_history_view_updates = -1;
    m_history_delete_message.clear();
    requestHistory();
}

void PrintHistoryView::RefreshHistory()
{
    m_history_delete_message.clear();
    requestHistory();
}

void PrintHistoryView::RefreshOnShow()
{
    MachineObject* obj = selectedHistoryObject(false);
    if (obj && obj->print_history_state() != MachineObject::PrintHistoryState::Waiting)
        requestHistory();
}

void PrintHistoryView::ShowHistory(bool show)
{
    m_history_shown = show;
    if (wxSizer* sizer = GetContainingSizer())
        sizer->Show(this, show);
    else
        Show(show);
}

void PrintHistoryView::Rescale()
{
    m_history_filter->Rescale();
    m_history_since->Rescale();
    m_history_until->Rescale();
    m_history_apply->Rescale();
    m_history_more->Rescale();
    m_history_delete_selected->Rescale();
    m_history_delete_range->Rescale();
    m_history_delete_all->Rescale();

    const int history_widths[] = {320, 110, 150, 150, 100};
    for (unsigned int column = 0; column < m_history_list->GetColumnCount(); ++column)
        m_history_list->GetColumn(column)->SetWidth(FromDIP(history_widths[column]));
}

namespace {

// A value a history job leaves out: the file of an unknown job, the end and the time of one still running.
wxString history_none() { return wxString::FromUTF8("\u2014"); }

wxString history_time(std::int64_t seconds) { return wxDateTime(time_t(seconds)).Format("%Y-%m-%d %H:%M"); }

} // namespace

std::vector<wxString> print_history_row(const OPCP::PrintJob& job)
{
    wxString result;
    if (job.status == "completed")
        result = _L("Completed");
    else if (job.status == "cancelled")
        result = _L("Canceled");
    else if (job.status == "failed")
        result = _L("Failed");
    else if (job.status == "interrupted")
        // TRN The result of a print that ended because the printer or its firmware stopped, in the printer's print history.
        result = _L("Interrupted");
    else if (job.status == "printing")
        result = _L("Printing");
    else if (job.status == "paused")
        // TRN The state of a print the printer holds paused now, in the printer's print history.
        result = _L("Paused");
    return {job.file_name ? from_u8(*job.file_name) : history_none(), result, history_time(job.started_time),
            job.ended_time ? history_time(*job.ended_time) : history_none(),
            job.duration_seconds ? from_u8(short_time(get_time_dhms(float(*job.duration_seconds)))) : history_none()};
}

MachineObject* PrintHistoryView::selectedHistoryObject(bool require_delete) const
{
    MachineObject* obj = m_selected_machine ? m_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_machine)
        return nullptr;
    if (require_delete && (!m_offers_history || !obj->supports_print_history_delete()))
        return nullptr;
    return obj;
}

void PrintHistoryView::showHistoryMessage(const wxString& message)
{
    m_history_status->SetLabel(message);
    GetSizer()->Show(m_history_status, true);
    Layout();
}

namespace {

// Parses a history date field: empty for no bound, all digits for Unix seconds, or YYYY-MM-DD in
// local time (the start of the day for since, its end for until).
bool parse_history_bound(const wxString& text, bool end_of_day, std::optional<std::int64_t>& out)
{
    const std::string value = into_u8(text.Strip(wxString::both));
    if (value.empty()) {
        out.reset();
        return true;
    }
    if (std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; })) {
        std::int64_t seconds = 0;
        const auto   parsed  = std::from_chars(value.data(), value.data() + value.size(), seconds);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
            return false;
        out = seconds;
        return true;
    }
    int  year = 0, month = 0, day = 0;
    char extra = 0;
    if (std::sscanf(value.c_str(), "%d-%d-%d%c", &year, &month, &day, &extra) != 3 || month < 1 || month > 12 || day < 1 || day > 31)
        return false;
    wxDateTime date;
    date.Set(day, static_cast<wxDateTime::Month>(month - 1), year, end_of_day ? 23 : 0, end_of_day ? 59 : 0, end_of_day ? 59 : 0);
    if (!date.IsValid() || date.GetYear() != year || date.GetMonth() != month - 1 || date.GetDay() != day)
        return false;
    out = static_cast<std::int64_t>(date.GetTicks());
    return true;
}

} // namespace

bool PrintHistoryView::readHistoryDates(std::optional<std::int64_t>& since, std::optional<std::int64_t>& until)
{
    return parse_history_bound(m_history_since->GetTextCtrl()->GetValue(), false, since) &&
           parse_history_bound(m_history_until->GetTextCtrl()->GetValue(), true, until);
}

void PrintHistoryView::applyHistoryFilters()
{
    const std::string filter = into_u8(m_history_filter->GetTextCtrl()->GetValue().Strip(wxString::both));
    if (OPCP::utf8_length(filter) > 256) {
        showHistoryMessage(_L("The filter is too long."));
        return;
    }
    std::optional<std::int64_t> since, until;
    if (!readHistoryDates(since, until)) {
        showHistoryMessage(_L("Enter a date as YYYY-MM-DD."));
        return;
    }
    OPCP::info::PrintHistoryQuery query;
    query.filter = filter;
    query.status.clear();
    for (size_t i = 0; i < m_history_status_checks.size(); ++i)
        if (m_history_status_checks[i]->GetValue())
            query.status.push_back(m_history_status_values[i]);
    query.since = since;
    query.until = until;
    query.limit = MachineObject::kPrintHistoryLimit;
    m_history_query = query;
    m_history_delete_message.clear();
    requestHistory();
}

void PrintHistoryView::requestHistory()
{
    MachineObject* obj = selectedHistoryObject(false);
    if (obj && m_offers_history) {
        OPCP::info::PrintHistoryQuery query = m_history_query;
        query.offset                        = 0;
        if (query.limit <= 0)
            query.limit = MachineObject::kPrintHistoryLimit;
        obj->command_get_print_history(query);
    }
    UpdateHistory(obj);
}

void PrintHistoryView::requestMoreHistory()
{
    MachineObject* obj = selectedHistoryObject(false);
    if (!obj || !m_offers_history)
        return;
    if (obj->command_more_print_history() != 0) {
        m_history_delete_message.clear();
        showHistoryMessage(_L("The next page of print history could not be requested."));
        return;
    }
    UpdateHistory(obj);
}

void PrintHistoryView::deleteHistorySelected()
{
    MachineObject* initial = selectedHistoryObject(true);
    if (!initial)
        return;
    const std::string machine = initial->get_dev_id();
    wxDataViewItemArray selections;
    m_history_list->GetSelections(selections);
    std::vector<std::string> ids;
    for (const wxDataViewItem& item : selections) {
        const int row = m_history_list->ItemToRow(item);
        if (row >= 0 && static_cast<size_t>(row) < m_history_job_ids.size())
            ids.push_back(m_history_job_ids[row]);
    }
    if (ids.empty()) {
        showHistoryMessage(_L("Select the jobs to delete."));
        return;
    }
    if (ids.size() > 50) {
        showHistoryMessage(_L("Select at most 50 jobs to delete."));
        return;
    }
    const bool valid_ids = std::all_of(ids.begin(), ids.end(), [](const std::string& id) {
        return !id.empty() && OPCP::utf8_length(id) <= 64;
    });
    if (!valid_ids) {
        showHistoryMessage(_L("The selected jobs cannot be deleted."));
        return;
    }
    const int count = static_cast<int>(ids.size());
    const wxString question = format_wxstr(
        _L_PLURAL("Delete %1% job from the printer's history? This cannot be undone.",
                  "Delete %1% jobs from the printer's history? This cannot be undone.", count),
        count);
    if (MessageDialog(this, question, _L("Delete history"), wxYES_NO | wxICON_WARNING).ShowModal() != wxID_YES)
        return;
    MachineObject* current = selectedHistoryObject(true);
    if (!current || m_machine != machine || current->get_dev_id() != machine)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_ids(ids) != 0) {
        showHistoryMessage(_L("The selected jobs could not be deleted."));
        return;
    }
    UpdateHistory(current);
}

void PrintHistoryView::deleteHistoryRange()
{
    MachineObject* initial = selectedHistoryObject(true);
    if (!initial)
        return;
    const std::string machine = initial->get_dev_id();
    std::optional<std::int64_t> since, until;
    if (!readHistoryDates(since, until) || (!since && !until)) {
        const bool empty_fields = m_history_since->GetTextCtrl()->GetValue().Strip(wxString::both).empty() &&
                                  m_history_until->GetTextCtrl()->GetValue().Strip(wxString::both).empty();
        showHistoryMessage(empty_fields ? _L("Enter a date to delete by.") : _L("Enter a date as YYYY-MM-DD."));
        return;
    }
    const wxString question = _L("Delete the jobs that started in this date range from the printer's history? This cannot be undone.");
    if (MessageDialog(this, question, _L("Delete history"), wxYES_NO | wxICON_WARNING).ShowModal() != wxID_YES)
        return;
    MachineObject* current = selectedHistoryObject(true);
    if (!current || m_machine != machine || current->get_dev_id() != machine)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_range(since, until) != 0) {
        showHistoryMessage(_L("The jobs could not be deleted."));
        return;
    }
    UpdateHistory(current);
}

void PrintHistoryView::deleteHistoryAll()
{
    MachineObject* initial = selectedHistoryObject(true);
    if (!initial)
        return;
    const std::string machine = initial->get_dev_id();
    const wxString question = _L("Delete every job from the printer's history? A job that is printing or paused stays. This cannot be undone.");
    if (MessageDialog(this, question, _L("Delete history"), wxYES_NO | wxICON_WARNING).ShowModal() != wxID_YES)
        return;
    MachineObject* current = selectedHistoryObject(true);
    if (!current || m_machine != machine || current->get_dev_id() != machine)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_all() != 0) {
        showHistoryMessage(_L("The jobs could not be deleted."));
        return;
    }
    UpdateHistory(current);
}

void PrintHistoryView::updateHistoryControls(MachineObject* obj)
{
    const bool can_delete = m_history_shown && m_offers_history && obj && obj->get_dev_id() == m_machine && obj->supports_print_history_delete();
    const bool delete_busy = can_delete && obj->print_history_delete_state() == MachineObject::PrintHistoryDeleteState::Waiting;
    m_history_delete_selected->Show(can_delete);
    m_history_delete_range->Show(can_delete);
    m_history_delete_all->Show(can_delete);
    m_history_delete_selected->Enable(can_delete && !delete_busy && m_history_list->GetSelectedItemsCount() > 0);
    m_history_delete_range->Enable(can_delete && !delete_busy);
    m_history_delete_all->Enable(can_delete && !delete_busy);
    const bool can_more = m_history_shown && obj && obj->get_dev_id() == m_machine && m_offers_history &&
                          obj->print_history_state() == MachineObject::PrintHistoryState::Ready &&
                          (obj->print_history_truncated ||
                           (obj->print_history_total && obj->print_history_received < *obj->print_history_total));
    m_history_more->Show(m_history_shown);
    m_history_more->Enable(can_more);
    Layout();
}

void PrintHistoryView::UpdateHistory(MachineObject* obj)
{
    using State       = MachineObject::PrintHistoryState;
    const State state = obj ? obj->print_history_state() : State::None;
    const int updates = obj ? obj->print_history_updates : -1;
    const auto delete_state = obj ? obj->print_history_delete_state() : MachineObject::PrintHistoryDeleteState::None;
    const int delete_updates = obj ? obj->print_history_delete_updates : -1;
    if (state == m_history_view_state && updates == m_history_view_updates &&
        delete_state == m_history_delete_view_state && delete_updates == m_history_delete_view_updates) {
        updateHistoryControls(obj);
        return;
    }
    m_history_view_state   = state;
    m_history_view_updates = updates;
    const bool delete_changed = delete_state != m_history_delete_view_state || delete_updates != m_history_delete_view_updates;
    m_history_delete_view_state   = delete_state;
    m_history_delete_view_updates = delete_updates;
    bool refresh_after_delete = false;
    if (delete_changed && obj) {
        if (delete_state == MachineObject::PrintHistoryDeleteState::Ready) {
            const OPCP::PrintHistoryDeleteOutcome& outcome = obj->print_history_delete;
            std::vector<wxString>                  parts;
            if (outcome.result < 0 || !outcome.failed.empty()) {
                // TRN %1% is the printer's own reason.
                if (!outcome.reason.empty())
                    parts.push_back(format_wxstr(_L("The printer did not delete the jobs: %1%"), outcome.reason));
                else
                    parts.push_back(_L("The printer did not delete the jobs."));
                if (!outcome.failed.empty()) {
                    wxString ids;
                    for (size_t i = 0; i < outcome.failed.size(); ++i) {
                        if (i != 0)
                            ids += ", ";
                        ids += from_u8(outcome.failed[i]);
                    }
                    // TRN %1% is the comma-separated list of job ids the printer did not delete.
                    parts.push_back(format_wxstr(_L("Jobs not deleted: %1%"), ids));
                }
            } else if (!outcome.deleted) {
                parts.push_back(_L("The jobs were deleted."));
            }
            if (outcome.deleted) {
                const int deleted = static_cast<int>(*outcome.deleted);
                // TRN %1% is the number of jobs the printer deleted.
                parts.push_back(format_wxstr(
                    _L_PLURAL("%1% job was deleted.", "%1% jobs were deleted.", deleted), deleted));
            }
            for (size_t i = 0; i < parts.size(); ++i) {
                if (i != 0)
                    m_history_delete_message += "\n";
                m_history_delete_message += parts[i];
            }
            refresh_after_delete = true;
        } else if (delete_state == MachineObject::PrintHistoryDeleteState::Failed) {
            m_history_delete_message = _L("The printer did not answer the deletion.");
        }
    }

    m_history_list->DeleteAllItems();
    m_history_job_ids.clear();
    wxString status;
    if (!obj) {
        status = _L("Please confirm if the printer is connected.");
    } else if (state == State::Failed) {
        // TRN %1% is the printer's own reason.
        status = obj->print_history_failure.empty() ? _L("The printer did not send its print history.")
                                                    : format_wxstr(_L("The printer did not send its print history: %1%"), obj->print_history_failure);
    } else if (state != State::Ready) {
        status = _L("Loading print history...");
    } else if (obj->print_history.empty()) {
        const bool filtered = !m_history_query.filter.empty() || !m_history_query.status.empty() || m_history_query.since || m_history_query.until;
        status = filtered ? _L("No jobs match the filter.") : _L("The printer has no print history.");
    } else {
        for (const OPCP::PrintJob& job : obj->print_history) {
            wxVector<wxVariant> row;
            for (const wxString& cell : print_history_row(job))
                row.push_back(wxVariant(cell));
            m_history_list->AppendItem(row);
            m_history_job_ids.push_back(job.id);
        }
        if (obj->print_history_total) {
            const int total_count = static_cast<int>(std::min<std::int64_t>(*obj->print_history_total, 1000000000));
            // TRN %1% is the number of jobs shown and %2% the number of matching jobs.
            status = format_wxstr(_L_PLURAL("Showing %1% of %2% job.", "Showing %1% of %2% jobs.", total_count),
                                  from_u8(std::to_string(obj->print_history.size())), from_u8(std::to_string(*obj->print_history_total)));
        }
        if (obj->print_history_truncated) {
            const wxString more = _L("The printer left some jobs out of this page.");
            if (status.empty())
                status = more;
            else {
                status += "\n";
                status += more;
            }
        }
    }
    if (!m_history_delete_message.empty()) {
        if (status.empty())
            status = m_history_delete_message;
        else {
            status += "\n";
            status += m_history_delete_message;
        }
    }
    m_history_status->SetLabel(status);
    GetSizer()->Show(m_history_status, !status.empty());
    GetSizer()->Show(m_history_list, state == State::Ready && obj && !obj->print_history.empty());
    Layout();
    updateHistoryControls(obj);
    if (refresh_after_delete) {
        CallAfter([this, machine = m_machine] {
            if (!m_history_shown || m_machine != machine)
                return;
            MachineObject* current = m_selected_machine ? m_selected_machine() : nullptr;
            if (current && current->get_dev_id() == machine && m_offers_history)
                requestHistory();
        });
    }
}

} // namespace GUI
} // namespace Slic3r
