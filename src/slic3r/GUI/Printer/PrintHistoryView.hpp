#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <wx/panel.h>
#include <wx/string.h>

#include "../DeviceManager.hpp"
#include "slic3r/Utils/OPCPCommands.hpp"

class wxCheckBox;
class wxDataViewListCtrl;
class Button;
class Label;
class TextInput;

namespace Slic3r {
namespace GUI {

// What the History view's row of `job` shows, column by column: the file, the result, when the job
// started and ended, and how long it printed. A value the printer did not give shows as a dash.
std::vector<wxString> print_history_row(const OPCP::PrintJob& job);

// The History view of an OPCP printer, beside its videos and models.
class PrintHistoryView : public wxPanel
{
public:
    PrintHistoryView(wxWindow* parent, std::function<MachineObject*()> selected_machine);

    using wxWindow::Update;
    void Update(MachineObject* obj, bool available);
    void Reset();
    void Activate();
    void RefreshHistory();
    void RefreshOnShow();
    void UpdateHistory(MachineObject* obj);
    void Rescale();
    void ShowHistory(bool show);
    bool IsHistoryShown() const { return m_history_shown; }
    bool OffersHistory() const { return m_offers_history; }

private:
    MachineObject* selectedHistoryObject(bool require_delete) const;
    void           showHistoryMessage(const wxString& message);
    void applyHistoryFilters();
    bool readHistoryDates(std::optional<std::int64_t>& since, std::optional<std::int64_t>& until);
    void requestHistory();
    void requestMoreHistory();
    void deleteHistorySelected();
    void deleteHistoryRange();
    void deleteHistoryAll();
    void updateHistoryControls(MachineObject* obj);

    std::function<MachineObject*()> m_selected_machine;
    std::string                     m_machine;
    bool                            m_offers_history = false;
    ::Label*                        m_history_status = nullptr;
    wxDataViewListCtrl*             m_history_list   = nullptr;
    bool                            m_history_shown  = false;
    // The query the view sends, and the jobs whose rows are shown, in row order.
    OPCP::info::PrintHistoryQuery    m_history_query;
    std::vector<std::string>         m_history_job_ids;
    // The printer's history state and update count the view shows.
    MachineObject::PrintHistoryState m_history_view_state   = MachineObject::PrintHistoryState::None;
    int                              m_history_view_updates = -1;
    MachineObject::PrintHistoryDeleteState m_history_delete_view_state   = MachineObject::PrintHistoryDeleteState::None;
    int                                    m_history_delete_view_updates = -1;
    wxString                               m_history_delete_message;
    // The history's search, date range, status and deletion controls.
    ::TextInput*              m_history_filter = nullptr;
    ::TextInput*              m_history_since  = nullptr;
    ::TextInput*              m_history_until  = nullptr;
    ::Button*                 m_history_apply  = nullptr;
    ::Button*                 m_history_more   = nullptr;
    ::Button*                 m_history_delete_selected = nullptr;
    ::Button*                 m_history_delete_range    = nullptr;
    ::Button*                 m_history_delete_all      = nullptr;
    std::vector<wxCheckBox*>  m_history_status_checks;
    std::vector<std::string>  m_history_status_values;
};

} // namespace GUI
} // namespace Slic3r
