#include "MediaFilePanel.h"
#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "ImageGrid.h"
#include "I18N.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "OPCPCommands.hpp"
#include "libslic3r_version.h"
#include "slic3r/Utils/NetworkAgent.hpp"
#include "Plater.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StaticBox.hpp"
#include "Widgets/TextInput.hpp"
#include "Printer/BambuCameraUrl.hpp"
#include "Printer/CameraSource.hpp"
#include "Printer/PrinterFileSystem.h"
#include "format.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "MsgDialog.hpp"
#include "Widgets/ProgressDialog.hpp"
#include <cstddef>
#include <algorithm>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <boost/smart_ptr/weak_ptr.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/lexical_cast.hpp>
#include <cstdint>
#include <ctime>
#include <functional>
#include <libslic3r/Model.hpp>
#include <libslic3r/Format/bbs_3mf.hpp>
#include <string>
#include <wx/app.h>
#include <wx/thread.h>
#include <wx/dvrenderers.h>
#include <optional>
#include <slic3r/GUI/PrePrintChecker.hpp>
#include <slic3r/GUI/DeviceCore/DevDefs.h>
#include <wx/longlong.h>
#include <wx/panel.h>
#include <wx/event.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include <wx/gdicmn.h>
#include <utility>
#include <wx/colour.h>
#include <vector>
#include <wx/progdlg.h>
#include <wx/checkbox.h>
#include <wx/dataview.h>
#include <wx/datetime.h>
#include <wx/sizer.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/textctrl.h>
#include <wx/variant.h>
#include <wx/vector.h>
#include <wx/wrapsizer.h>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <system_error>
#include <memory>
#include "libslic3r/Semver.hpp"
#include "libslic3r/Utils.hpp"
#include <sstream>
#include "slic3r/GUI/Event.hpp"
#include <wx/string.h>
#include <wx/utils.h>
#include <wx/filename.h>
#include "slic3r/GUI/GUI_Utils.hpp"
#include "DeviceCore/DevStorage.h"

#ifdef __WXMSW__
#include <shellapi.h>
#endif
#ifdef __APPLE__
#include "../Utils/MacDarkMode.hpp"
#endif
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace Slic3r {
namespace GUI {

MediaFilePanel::MediaFilePanel(wxWindow * parent)
    : wxPanel(parent, wxID_ANY)
    , m_bmp_loading(this, "media_loading", 0)
    , m_bmp_failed(this, "media_failed", 0)
    , m_bmp_empty(this, "media_empty", 0)
    , m_machine("<null>")
{
    SetBackgroundColour(0xEEEEEE);
    Hide();

    wxBoxSizer * sizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer * top_sizer = new wxBoxSizer(wxHORIZONTAL);
    top_sizer->SetMinSize({-1, 75 * em_unit(this) / 10});

    // Time group
    auto time_panel = new wxWindow(this, wxID_ANY);
    time_panel->SetBackgroundColour(0xEEEEEE);
    m_time_panel = new ::StaticBox(time_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_time_panel->SetCornerRadius(0);
    m_button_year  = new ::Button(m_time_panel, _L("Year"), "", wxBORDER_NONE);
    m_button_month = new ::Button(m_time_panel, _L("Month"), "", wxBORDER_NONE);
    m_button_all = new ::Button(m_time_panel, _L("All Files"), "", wxBORDER_NONE);
    m_button_year->SetToolTip(_L("Group files by year, recent first."));
    m_button_month->SetToolTip(_L("Group files by month, recent first."));
    m_button_all->SetToolTip(_L("Show all files, recent first."));
    m_button_all->SetFont(Label::Head_14); // sync with m_last_mode
    for (auto b : {m_button_year, m_button_month, m_button_all}) {
        b->SetBackgroundColor(StateColor());
        b->SetTextColor(StateColor(
            std::make_pair(0x3B4446, (int) StateColor::Checked),
            std::make_pair(*wxLIGHT_GREY, (int) StateColor::Hovered),
            std::make_pair(0xABACAC, (int) StateColor::Normal)
        ));
    }

    // The room of an OPCP printer's timelapse storage sits with the time group, which only the videos have.
    m_room_label = new ::Label(m_time_panel, "");

    wxBoxSizer *time_sizer = new wxBoxSizer(wxHORIZONTAL);
    time_sizer->Add(m_button_year, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    time_sizer->Add(m_button_month, 0, wxALIGN_CENTER_VERTICAL);
    time_sizer->Add(m_button_all, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    time_sizer->Add(m_room_label, 0, wxALIGN_CENTER_VERTICAL)->Show(false);
    m_time_panel->SetSizer(time_sizer);
    // The folder an OPCP printer's model view shows, with the way up, in place of the time group.
    m_folder_panel = new ::StaticBox(time_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_folder_panel->SetCornerRadius(0);
    m_folder_panel->SetBackgroundColor(StateColor());
    // TRN A button of the printer's storage view: opens the folder that holds the one shown.
    m_button_up = new ::Button(m_folder_panel, _L("Up"));
    m_button_up->SetToolTip(_L("Show the folder that holds this one."));
    m_button_up->SetFont(Label::Body_12);
    m_button_up->SetCornerRadius(12);
    m_button_up->SetPaddingSize({10, 6});
    m_button_up->SetCanFocus(false);
    m_folder_label = new ::Label(m_folder_panel, "/");
    wxBoxSizer *folder_sizer = new wxBoxSizer(wxHORIZONTAL);
    folder_sizer->Add(m_button_up, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    folder_sizer->Add(m_folder_label, 1, wxALIGN_CENTER_VERTICAL);
    m_folder_panel->SetSizer(folder_sizer);
    m_folder_panel->Hide();

    wxBoxSizer *time_sizer2 = new wxBoxSizer(wxHORIZONTAL);
    time_sizer2->Add(m_time_panel, 1, wxEXPAND);
    time_sizer2->Add(m_folder_panel, 1, wxEXPAND);
    time_panel->SetSizer(time_sizer2);
    top_sizer->Add(time_panel, 1, wxEXPAND);

    // File type
    StateColor background(
        std::make_pair(0xEEEEEE, (int) StateColor::Checked),
        std::make_pair(*wxLIGHT_GREY, (int) StateColor::Hovered),
        std::make_pair(*wxWHITE, (int) StateColor::Normal));
    m_type_panel = new ::StaticBox(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_type_panel->SetBackgroundColor(*wxWHITE);
    m_type_panel->SetCornerRadius(FromDIP(5));
    m_type_panel->SetMinSize({-1, 48 * em_unit(this) / 10});
    m_button_timelapse = new ::Button(m_type_panel, _L("Timelapse"), "", wxBORDER_NONE);
    m_button_timelapse->SetToolTip(_L("Switch to timelapse files."));
    m_button_video = new ::Button(m_type_panel, _L("Video"), "", wxBORDER_NONE);
    m_button_video->SetToolTip(_L("Switch to video files."));
    m_button_model = new ::Button(m_type_panel, _L("Model"), "", wxBORDER_NONE);
    m_button_video->SetToolTip(_L("Switch to 3MF model files."));
    // TRN A view of the printer's storage tab: the jobs the printer has printed.
    m_button_history = new ::Button(m_type_panel, _L("History"), "", wxBORDER_NONE);
    m_button_history->SetToolTip(_L("Show the jobs the printer has printed."));
    for (auto b : {m_button_timelapse, m_button_video, m_button_model, m_button_history}) {
        b->SetBackgroundColor(background);
        b->SetCanFocus(false);
    }

    wxBoxSizer *type_sizer = new wxBoxSizer(wxHORIZONTAL);
    type_sizer->Add(m_button_timelapse, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    //type_sizer->Add(m_button_video, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 24);
    m_button_video->Hide();
    type_sizer->Add(m_button_model, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 24);
    // Only an OPCP printer keeps a print history.
    type_sizer->Add(m_button_history, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 24)->Show(false);
    m_type_panel->SetSizer(type_sizer);
    top_sizer->Add(m_type_panel, 0, wxALIGN_CENTER_VERTICAL);

    // File management
    m_manage_panel      = new ::StaticBox(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_manage_panel->SetBackgroundColor(StateColor());
    m_button_delete     = new ::Button(m_manage_panel, _L("Delete"));
    m_button_delete->SetToolTip(_L("Delete selected files from printer."));
    m_button_download = new ::Button(m_manage_panel, _L("Download"));
    m_button_download->SetToolTip(_L("Download selected files from printer."));
    m_button_select_all = new ::Button(m_manage_panel, _L("Select All"));
    m_button_select_all->SetToolTip(_L("Select all files in the list for batch management."));
    m_button_management = new ::Button(m_manage_panel, _L("Select"));
    m_button_management->SetToolTip(_L("Batch manage files."));
    m_button_refresh = new ::Button(m_manage_panel, _L("Refresh"));
    m_button_refresh->SetToolTip(_L("Reload file list from printer."));
    m_button_new_folder = new ::Button(m_manage_panel, _L("New folder"));
    m_button_new_folder->SetToolTip(_L("Create a folder on the printer, in the folder shown."));
    for (auto b : {m_button_delete, m_button_download, m_button_refresh, m_button_management, m_button_select_all, m_button_new_folder}) {
        b->SetFont(Label::Body_12);
        b->SetCornerRadius(12);
        b->SetPaddingSize({10, 6});
        b->SetCanFocus(false);
    }
    m_button_delete->SetBorderColorNormal(wxColor("#FF6F00"));
    m_button_delete->SetTextColorNormal(wxColor("#FF6F00"));
    m_button_select_all->SetBorderWidth(0);
    m_button_select_all->SetBackgroundColorNormal(wxColor("#009688"));
    m_button_select_all->SetTextColorNormal(*wxWHITE);
    m_button_select_all->Enable(false);
    m_button_management->SetBorderWidth(0);
    m_button_management->SetBackgroundColorNormal(wxColor("#009688"));
    m_button_management->SetTextColorNormal(*wxWHITE);
    m_button_management->Enable(false);
    m_button_refresh->SetBorderWidth(0);
    m_button_refresh->SetBackgroundColorNormal(wxColor("#009688"));
    m_button_refresh->SetTextColorNormal(*wxWHITE);
    m_button_refresh->Enable(false);

    wxBoxSizer *manage_sizer = new wxBoxSizer(wxHORIZONTAL);
    manage_sizer->AddStretchSpacer(1);
    manage_sizer->Add(m_button_new_folder, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 24)->Show(false);
    manage_sizer->Add(m_button_select_all, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 24);
    manage_sizer->Add(m_button_download, 0, wxALIGN_CENTER_VERTICAL)->Show(false);
    manage_sizer->Add(m_button_delete, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24)->Show(false);
    manage_sizer->Add(m_button_refresh, 0, wxALIGN_CENTER_VERTICAL);
    manage_sizer->Add(m_button_management, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    m_manage_panel->SetSizer(manage_sizer);
    top_sizer->Add(m_manage_panel, 1, wxEXPAND);

    sizer->Add(top_sizer, 0, wxEXPAND);

    m_image_grid = new ImageGrid(this);
    m_image_grid->Bind(EVT_ITEM_ACTION, [this](wxCommandEvent &e) { doAction(size_t(e.GetExtraLong()), e.GetInt()); });
    m_image_grid->SetStatus(m_bmp_failed, _L("No printers."));
    sizer->Add(m_image_grid, 1, wxEXPAND);

    // The History view: search, status, date and deletion controls, a line on the state of the
    // history, and its jobs, newest first.
    m_history_panel = new wxPanel(this, wxID_ANY);
    m_history_panel->SetBackgroundColour(0xEEEEEE);
    // TRN A text field of the printer's print history: matches a job's file name.
    m_history_filter = new ::TextInput(m_history_panel, "", _L("Filter file name"), "", wxDefaultPosition,
                                       wxSize(FromDIP(260), -1), wxTE_PROCESS_ENTER);
    m_history_filter->SetName("history_filter");
    // TRN A text field of the print history: the first date of a range, as YYYY-MM-DD or Unix seconds.
    m_history_since = new ::TextInput(m_history_panel, "", _L("Since (YYYY-MM-DD)"), "", wxDefaultPosition,
                                      wxSize(FromDIP(180), -1), wxTE_PROCESS_ENTER);
    m_history_since->SetName("history_since");
    // TRN A text field of the print history: the last date of a range, as YYYY-MM-DD or Unix seconds.
    m_history_until = new ::TextInput(m_history_panel, "", _L("Until (YYYY-MM-DD)"), "", wxDefaultPosition,
                                      wxSize(FromDIP(180), -1), wxTE_PROCESS_ENTER);
    m_history_until->SetName("history_until");
    // TRN A button of the printer's print history: applies the filter fields to the list.
    m_history_apply = new ::Button(m_history_panel, _L("Apply"));
    // TRN A button of the printer's print history: asks for the next page of jobs.
    m_history_more  = new ::Button(m_history_panel, _L("Load more"));
    // TRN A button of the printer's print history: deletes the jobs selected in the list.
    m_history_delete_selected = new ::Button(m_history_panel, _L("Delete selected"));
    // TRN A button of the printer's print history: deletes the jobs that started in the date range.
    m_history_delete_range    = new ::Button(m_history_panel, _L("Delete by date"));
    // TRN A button of the printer's print history: deletes every job the printer keeps.
    m_history_delete_all      = new ::Button(m_history_panel, _L("Delete all"));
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
        auto* check = new wxCheckBox(m_history_panel, wxID_ANY, choice.label);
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

    m_history_status = new ::Label(m_history_panel, "");
    m_history_list   = new wxDataViewListCtrl(m_history_panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxDV_ROW_LINES | wxDV_MULTIPLE);
    m_history_list->SetName("print_history");
    m_history_list->AppendTextColumn(_L("File"), wxDATAVIEW_CELL_INERT, FromDIP(320), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    m_history_list->AppendTextColumn(_L("Result"), wxDATAVIEW_CELL_INERT, FromDIP(110), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: when a job started.
    m_history_list->AppendTextColumn(_L("Started"), wxDATAVIEW_CELL_INERT, FromDIP(150), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: when a job ended.
    m_history_list->AppendTextColumn(_L("Ended"), wxDATAVIEW_CELL_INERT, FromDIP(150), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    // TRN A column of the print history: how long a job printed, without its pauses.
    m_history_list->AppendTextColumn(_L("Duration"), wxDATAVIEW_CELL_INERT, FromDIP(100), wxALIGN_LEFT, wxDATAVIEW_COL_RESIZABLE);
    wxBoxSizer *history_sizer = new wxBoxSizer(wxVERTICAL);
    history_sizer->Add(history_controls_sizer, 0, wxEXPAND);
    history_sizer->Add(m_history_status, 0, wxEXPAND | wxALL, FromDIP(12));
    history_sizer->Add(m_history_list, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
    m_history_panel->SetSizer(history_sizer);
    sizer->Add(m_history_panel, 1, wxEXPAND)->Show(false);
    wxGetApp().UpdateDVCDarkUI(m_history_list);

    SetSizer(sizer);

    // Time group
    auto time_button_clicked = [this](wxEvent &e) {
        auto mode = PrinterFileSystem::G_NONE;
        if (e.GetEventObject() == m_button_year)
            mode = PrinterFileSystem::G_YEAR;
        else if (e.GetEventObject() == m_button_month)
            mode = PrinterFileSystem::G_MONTH;
        m_image_grid->SetGroupMode(mode);
    };
    m_button_year->Bind(wxEVT_COMMAND_BUTTON_CLICKED, time_button_clicked);
    m_button_month->Bind(wxEVT_COMMAND_BUTTON_CLICKED, time_button_clicked);
    m_button_all->Bind(wxEVT_COMMAND_BUTTON_CLICKED, time_button_clicked);
    m_button_all->SetValue(true);

    // File type
    auto type_button_clicked = [this](wxEvent &e) {
        Button *buttons[]{m_button_timelapse, m_button_video, m_button_model};
        auto    type = std::find(buttons, buttons + sizeof(buttons) / sizeof(buttons[0]), e.GetEventObject()) - buttons;
        if (m_history_shown)
            showHistory(false);
        if (m_last_type == type)
            return;
        m_image_grid->SetFileType(type, m_external ? "" : "internal");
        buttons[m_last_type]->SetValue(!buttons[m_last_type]->GetValue());
        m_last_type = type;
        buttons[m_last_type]->SetValue(!buttons[m_last_type]->GetValue());
        if (type == PrinterFileSystem::F_MODEL)
            m_image_grid->SetGroupMode(PrinterFileSystem::G_NONE);
    };
    m_button_timelapse->Bind(wxEVT_COMMAND_BUTTON_CLICKED, type_button_clicked);
    m_button_video->Bind(wxEVT_COMMAND_BUTTON_CLICKED, type_button_clicked);
    m_button_model->Bind(wxEVT_COMMAND_BUTTON_CLICKED, type_button_clicked);
    m_button_timelapse->SetValue(true);
    m_button_history->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent &) { showHistory(true); });

    // Folders
    m_button_up->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent &) {
        if (auto fs = m_image_grid->GetFileSystem(); fs && !fs->GetDirectory().empty())
            fs->EnterDirectory(PrinterFileSystem::ParentDirectory(fs->GetDirectory()));
    });
    m_button_new_folder->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](wxCommandEvent &) { createFolder(); });

    // File management
    m_button_management->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) {
        e.Skip();
        SetSelecting(!m_image_grid->IsSelecting());
    });
    m_button_select_all->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) {
        e.Skip();
        if (auto fs = m_image_grid->GetFileSystem()) {
            // Entering the selecting mode clears the selection, so do it first
            if (!m_image_grid->IsSelecting())
                SetSelecting(true);
            fs->SelectAll(true);
            m_image_grid->Refresh();
        }
    });
    m_button_refresh->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) {
        e.Skip();
        if (m_history_shown) {
            m_history_delete_message.clear();
            requestHistory();
        } else if (!m_storage_suspended) {
            if (auto fs = m_image_grid->GetFileSystem())
                fs->ListAllFiles();
        }
    });
    m_button_download->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) {
        m_image_grid->DoActionOnSelection(1);
        SetSelecting(false);
    });
    m_button_delete->Bind(wxEVT_COMMAND_BUTTON_CLICKED, [this](auto &e) {
        m_image_grid->DoActionOnSelection(0);
        SetSelecting(false);
    });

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
        DeviceManager* devices = wxGetApp().getDeviceManager();
        MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
        if (obj && obj->get_dev_id() == m_machine)
            updateHistoryControls(obj);
    });

    m_print_check_timer.SetOwner(this);
    Bind(wxEVT_TIMER, &MediaFilePanel::onPrintCheckTimer, this, m_print_check_timer.GetId());

    Bind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    // A Device sub-tab switch hides this panel; a main tab switch hides MonitorPanel
    // inside LazyPage, whose event does not reach this panel, so watch every ancestor
    // below the top-level frame.
    for (wxWindow* w = GetParent(); w && !w->IsTopLevel(); w = w->GetParent()) {
        w->Bind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
        m_show_hosts.push_back(w);
    }

    m_lan_user = "bblp";
}

MediaFilePanel::~MediaFilePanel()
{
    Unbind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    for (wxWindow* w : m_show_hosts)
        if (w && !w->IsBeingDeleted())
            w->Unbind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    m_show_hosts.clear();

    m_print_check_timer.Stop();
    m_history_shown = false;
    UpdateByObj(nullptr);
}

bool MediaFilePanel::SuspendStorageForReload(std::chrono::steady_clock::time_point deadline)
{
    m_storage_suspended = true;
    // Drop URL answers requested before the reload so they do not queue a target while stopped.
    m_url_request_token.reset();
    if (m_image_grid) {
        if (auto fs = m_image_grid->GetFileSystem()) {
            // Stop the receive thread's reconnect loop and gate internal Retry() calls;
            // its active native session is closed asynchronously by Reconnect() and drained
            // by the lease barrier.
            fs->Suspend();
        }
    }
    return std::chrono::steady_clock::now() < deadline;
}

void MediaFilePanel::ResumeStorageAfterReload()
{
    if (!m_storage_suspended)
        return;
    m_storage_suspended = false;
    if (auto fs = m_image_grid ? m_image_grid->GetFileSystem() : nullptr) {
        fs->Resume();
        if (IsShownOnScreen())
            fs->Start();
    }
}

void MediaFilePanel::on_show_hide(wxShowEvent& e)
{
    e.Skip();
    if (auto w = dynamic_cast<wxWindow*>(e.GetEventObject()); !w || w->IsBeingDeleted())
        return;
    CallAfter([this] {
        auto fs = m_image_grid ? m_image_grid->GetFileSystem() : nullptr;
        const bool suspended = m_storage_suspended;
        if (fs) {
            if (suspended)
                fs->Suspend();
            else if (IsShownOnScreen())
                fs->Start();
            else
                fs->Stop();
        }
        // The history is read again each time its view comes on screen, unless a read is under way.
        if (m_history_shown && IsShownOnScreen() && !suspended) {
            DeviceManager* devices = wxGetApp().getDeviceManager();
            MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
            if (obj && obj->get_dev_id() == m_machine && obj->print_history_state() != MachineObject::PrintHistoryState::Waiting)
                requestHistory();
        }
    });
}

void MediaFilePanel::UpdateByObj(MachineObject* obj)
{
    bool sdcard_state_changed = false;
    std::string machine = obj ? obj->get_dev_id() : "";
    m_opcp = obj && obj->printer_supports_feature("printer_files");
    m_offers_history = m_opcp && obj->offers_command("info.get_print_history");
    m_offers_mkdir   = m_opcp && obj->offers_command("files.mkdir");
    m_offers_rmdir   = m_opcp && obj->offers_command("files.rmdir");
    m_offers_move    = m_opcp && obj->offers_command("files.move");
    updateRoom(obj);
    if (obj) {
        m_lan_mode     = obj->is_lan_mode_printer();
        m_lan_ip       = obj->get_dev_ip();
        m_lan_passwd   = obj->get_access_code();
        m_dev_ver      = obj->get_ota_version();
        m_device_busy  = obj->is_camera_busy_off();
        m_local_proto  = obj->file_local;
        m_remote_proto = obj->get_file_remote();
        // An OPCP printer's model files download as its videos do (OPCP 07, Downloading a file).
        m_model_download_support = obj->file_model_download || m_opcp;

        if (m_sdcard_exist != (obj->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL)) {
            m_sdcard_exist = obj->GetStorage()->get_sdcard_state() == DevStorage::HAS_SDCARD_NORMAL;
            sdcard_state_changed = true;
        }
    } else {
        m_lan_mode  = false;
        m_lan_ip.clear();
        m_lan_passwd.clear();
        m_dev_ver.clear();
        m_device_busy = false;
        m_local_proto = 0;
        m_remote_proto = 0;
        m_model_download_support = false;

        if (m_sdcard_exist) {
            m_sdcard_exist = false; // reset sdcard state when no object
            sdcard_state_changed = true;
        }
    }

    Enable(obj && obj->is_info_ready() && obj->m_push_count > 0);
    if (m_history_shown && !m_offers_history)
        showHistory(false);
    updateStorageControls();
    if (machine == m_machine && !sdcard_state_changed) {
        if (!m_storage_suspended &&
            ((m_waiting_enable && IsEnabled()) || (m_waiting_support && (m_local_proto || m_remote_proto || m_opcp)))) {
            auto fs = m_image_grid->GetFileSystem();
            if (fs) fs->Retry();
        }
        if (m_history_shown)
            updateHistory(obj);
        return;
    }
    m_machine.swap(machine);
    m_history_view_updates       = -1;
    m_history_delete_view_updates = -1;
    m_history_delete_message.clear();
    m_history_job_ids.clear();
    m_last_errors.clear();
    auto fs = m_image_grid->GetFileSystem();
    if (fs) {
        m_image_grid->SetFileSystem(nullptr);
        fs->Unbind(EVT_MODE_CHANGED, &MediaFilePanel::modeChanged, this);
        fs->Stop(true);
    }
    m_button_refresh->Enable(false);
    m_button_management->Enable(false);
    m_button_select_all->Enable(false);
    SetSelecting(false);
    if (m_machine.empty()) {
        m_image_grid->SetStatus(m_bmp_failed, _L("Please confirm if the printer is connected."));
    } else {
        boost::shared_ptr<PrinterFileSystem> fs(new PrinterFileSystem(
            m_opcp ? PrinterFileSystem::Route::Agent : PrinterFileSystem::Route::Native));
        fs->Attached();
        m_image_grid->SetFileSystem(fs);
        m_image_grid->SetFileType(m_last_type, m_external ? "" : "internal");
        fs->Bind(EVT_FILE_CHANGED, [this, wfs = boost::weak_ptr(fs)](auto &e) {
            e.Skip();
            boost::shared_ptr fs(wfs.lock());
            if (fs == nullptr || m_image_grid->GetFileSystem() != fs) // canceled
                return;
            m_time_panel->Show(!m_history_shown && fs->GetFileType() < PrinterFileSystem::F_MODEL);
            updateStorageControls();
            //m_manage_panel->Show(fs->GetFileType() < PrinterFileSystem::F_MODEL);
            m_button_refresh->Enable(m_history_shown || fs->GetStatus() == PrinterFileSystem::ListReady);
            m_button_management->Enable(fs->GetCount() > 0);
            m_button_select_all->Enable(fs->GetCount() > 0);
            bool download_support = fs->GetFileType() < PrinterFileSystem::F_MODEL || m_model_download_support;
            m_image_grid->ShowDownload(download_support);
            if (fs->GetCount() == 0)
                SetSelecting(false);
            // A printer lists no more of a directory than fits one answer (OPCP 07, Listing a
            // directory); the user is told once each time a list comes in short.
            if (fs->IsListTruncated() != m_truncated_list_told) {
                m_truncated_list_told = fs->IsListTruncated();
                if (m_truncated_list_told) {
                    DeviceManager* devices = wxGetApp().getDeviceManager();
                    wxGetApp().push_notification(devices ? devices->get_selected_machine() : nullptr,
                                                 _L("The printer sent only part of its file list, so some files are not shown."));
                }
            }
            // A delete drops its cards whatever the printer answered, so the list is read again to bring
            // back a file the printer refused to delete.
            if (e.GetInt() > 0 && !m_storage_suspended)
                fs->ListAllFiles();
        });
        fs->Bind(EVT_SELECT_CHANGED, [this, wfs = boost::weak_ptr(fs)](auto &e) {
            e.Skip();
            boost::shared_ptr fs(wfs.lock());
            if (fs == nullptr || m_image_grid->GetFileSystem() != fs) // canceled
                return;
            m_button_delete->Enable(e.GetInt() > 0);
            m_button_download->Enable(e.GetInt() > 0);
        });
        fs->Bind(EVT_MODE_CHANGED, &MediaFilePanel::modeChanged, this);
        fs->Bind(EVT_STATUS_CHANGED, [this, wfs = boost::weak_ptr(fs)](auto& e) {
            e.Skip();
            boost::shared_ptr fs(wfs.lock());
            if (fs == nullptr || m_image_grid->GetFileSystem() != fs) // canceled
                return;
            ScalableBitmap icon;
            wxString msg;
            int status = e.GetInt();
            int extra = e.GetExtraLong();
            switch (status) {
            case PrinterFileSystem::Initializing: icon = m_bmp_loading; msg = _L("Initializing..."); break;
            case PrinterFileSystem::Connecting: icon = m_bmp_loading; msg = _L("Connecting..."); break;
            case PrinterFileSystem::Failed: icon = m_bmp_failed; if (extra != 1) msg = _L("Please check the network and try again. You can restart or update the printer if the issue persists."); break;
            case PrinterFileSystem::ListSyncing: {
                icon = m_bmp_loading;
                msg  = _L("Loading file list...");
                if (!m_storage_suspended)
                    fs->ListAllFiles();
                break;
            }
            case PrinterFileSystem::ListReady: icon = extra == 0 ? m_bmp_empty : m_bmp_failed; msg = extra == 0 ? _L("No files") : _L("Load failed"); break;
            }
            int err = fs->GetLastError();
            if (!e.GetString().IsEmpty())
                msg = e.GetString();
            if (err != 0)
                msg += " [%d]";
            if (fs->GetCount() == 0 && !msg.empty())
                m_image_grid->SetStatus(icon, msg);
            if (e.GetInt() == PrinterFileSystem::Initializing)
                fetchUrl(boost::weak_ptr(fs));

            if ((status == PrinterFileSystem::Failed && m_last_errors.find(err) == m_last_errors.end()) ||
                status == PrinterFileSystem::ListReady) {
                m_last_errors.insert(fs->GetLastError());
            }
        });
        fs->Bind(EVT_DOWNLOAD, [this, wfs = boost::weak_ptr(fs)](auto& e) {
            e.Skip();
            boost::shared_ptr fs(wfs.lock());
            if (fs == nullptr || m_image_grid->GetFileSystem() != fs) // canceled
                return;

            int result = e.GetExtraLong();
            if (result > 1 && !e.GetString().IsEmpty())
                CallAfter([this, m = e.GetString()] {
                    MessageDialog(this, m, _L("Download failed"), wxOK | wxICON_ERROR).ShowModal();
                });

            NetworkAgent* agent = wxGetApp().getAgent();
            if (result > 1 || result == 0) {
                json j;
                j["code"] = result;
                j["dev_id"] = m_machine;
                j["dev_ip"] = m_lan_ip;
                if (result > 1) {
                    // download failed
                    j["result"] = "failed";
                } else if (result == 0) {
                    // download success
                    j["result"] = "success";
                }
            }
            return;
        });
        if (m_storage_suspended)
            fs->Suspend();
        else if (IsShown())
            fs->Start();
    }
    wxCommandEvent e(EVT_MODE_CHANGED);
    modeChanged(e);
    updateStorageControls();
    if (m_history_shown) {
        m_history_view_updates = -1;
        if (obj)
            requestHistory();
        else
            updateHistory(nullptr);
    }
}

void MediaFilePanel::SwitchStorage(bool external)
{
    if (m_external == external)
        return;
    m_external = external;
    m_type_panel->Show(external);
    if (!external) {
        Button *buttons[]{m_button_timelapse, m_button_video, m_button_model};
        auto button = buttons[PrinterFileSystem::F_MODEL];
        wxCommandEvent event(wxEVT_COMMAND_BUTTON_CLICKED, button->GetId());
        event.SetEventObject(button);
        wxPostEvent(button, event);
    }
    m_image_grid->SetFileType(m_last_type, m_external ? "" : "internal");
}

void MediaFilePanel::Rescale()
{
    m_bmp_loading.msw_rescale();
    m_bmp_failed.msw_rescale();
    m_bmp_empty.msw_rescale();

    auto top_sizer = GetSizer()->GetItem((size_t) 0)->GetSizer();
    top_sizer->SetMinSize({-1, 75 * em_unit(this) / 10});
    m_button_year->Rescale();
    m_button_month->Rescale();
    m_button_all->Rescale();

    m_button_video->Rescale();
    m_button_timelapse->Rescale();
    m_button_model->Rescale();
    m_type_panel->SetMinSize({-1, 48 * em_unit(this) / 10});

    m_button_history->Rescale();
    m_history_filter->Rescale();
    m_history_since->Rescale();
    m_history_until->Rescale();
    m_history_apply->Rescale();
    m_history_more->Rescale();
    m_history_delete_selected->Rescale();
    m_history_delete_range->Rescale();
    m_history_delete_all->Rescale();

    m_button_download->Rescale();
    m_button_delete->Rescale();
    m_button_refresh->Rescale();
    m_button_management->Rescale();
    m_button_select_all->Rescale();
    m_button_new_folder->Rescale();
    m_button_up->Rescale();

    const int history_widths[] = {320, 110, 150, 150, 100};
    for (unsigned int column = 0; column < m_history_list->GetColumnCount(); ++column)
        m_history_list->GetColumn(column)->SetWidth(FromDIP(history_widths[column]));

    m_image_grid->Rescale();
}

void MediaFilePanel::SetSelecting(bool selecting)
{
    m_image_grid->SetSelecting(selecting);
    m_button_management->SetLabel(selecting ? _L("Cancel") : _L("Select"));
    auto fs = m_image_grid->GetFileSystem();
    bool download_support = (fs && fs->GetFileType() < PrinterFileSystem::F_MODEL) || m_model_download_support;
    m_manage_panel->GetSizer()->Show(m_button_download, selecting && download_support);
    m_manage_panel->GetSizer()->Show(m_button_delete, selecting);
    m_manage_panel->GetSizer()->Show(m_button_refresh, !selecting);
    m_manage_panel->Layout();
    updateStorageControls();
}

void MediaFilePanel::modeChanged(wxCommandEvent& e1)
{
    e1.Skip();
    auto fs = m_image_grid->GetFileSystem();
    auto mode = fs ? fs->GetGroupMode() : 0;
    if (m_last_mode == mode)
        return;
    ::Button* buttons[] = {m_button_all, m_button_month, m_button_year};
    auto b = buttons[m_last_mode];
    b->SetFont(Label::Body_14);
    b->SetValue(false);
    b = buttons[mode];
    b->SetFont(Label::Head_14);
    b->SetValue(true);
    m_last_mode = mode;
}

void MediaFilePanel::fetchUrl(boost::weak_ptr<PrinterFileSystem> wfs)
{
    boost::shared_ptr fs(wfs.lock());
    if (!fs || fs != m_image_grid->GetFileSystem()) return;
    if (m_storage_suspended) {
        m_url_request_token.reset();
        fs->Suspend();
        return;
    }
    // A newer fetch supersedes any URL request still in flight.
    m_url_request_token.reset();
    if (!IsEnabled()) {
        m_waiting_enable = true;
        m_image_grid->SetStatus(m_bmp_failed, _L("Please confirm if the printer is connected."));
        fs->SetUrl("0");
        return;
    }
    m_waiting_enable = false;
    if (m_opcp) {
        m_waiting_support = false;
        fs->SetAgentTarget(m_machine,
            []() -> std::shared_ptr<IPrinterFileOperations> {
                auto* network = wxGetApp().getAgent();
                return network ? network->get_printer_agent() : nullptr;
            });
        return;
    }
    if (!m_local_proto && !m_remote_proto) {
        m_waiting_support = true;
        m_image_grid->SetStatus(m_bmp_failed, _L("Browsing file in storage is not supported in current firmware. Please update the printer firmware."));
        fs->SetUrl("0");
        return;
    }
    if (m_device_busy) {
        m_image_grid->SetStatus(m_bmp_failed, _L("The printer is currently busy downloading. Please try again after it finishes."));
        fs->SetUrl("0");
        return;
    }
    BOOST_LOG_TRIVIAL(info) << "MediaFilePanel::fetchUrl: " << m_local_proto << m_remote_proto;
    m_waiting_support = false;
    NetworkAgent *agent = wxGetApp().getAgent();
    std::string  agent_version = agent ? agent->get_version() : "";
    if ((m_lan_mode || !m_remote_proto) && m_local_proto && !m_lan_ip.empty()) {
        std::string url = "bambu:///local/" + m_lan_ip + ".?port=6000&user=" + m_lan_user + "&passwd=" + m_lan_passwd;
        url += "&device=" + m_machine;
        url += "&net_ver=" + agent_version;
        url += "&dev_ver=" + m_dev_ver;
        url += "&cli_id=" + wxGetApp().app_config->get("slicer_uuid");
        url += "&cli_ver=" + std::string(SLIC3R_VERSION);
        fs->SetUrl(url);
        return;
    }
    if (!m_remote_proto && m_local_proto) { // not support tutk
        m_image_grid->SetStatus(m_bmp_failed, _L("Please enter the IP of the printer to connect."));
        fs->SetUrl("0");
        fs.reset();
        if (wxGetApp().show_modal_ip_address_enter_dialog(false, _L("LAN Connection Failed (Failed to view sdcard)"))) {
            if (auto fs = wfs.lock(); fs && !m_storage_suspended)
                fs->Retry();
        }
        return;
    }
    if (m_lan_mode) {
        m_image_grid->SetStatus(m_bmp_failed, _L("Browsing file in storage is not supported in LAN Only Mode."));
        fs->SetUrl("0");
        return;
    }
    if (agent) {
        const std::weak_ptr<int> panel_token(m_token);
        const std::shared_ptr<int> request_token = std::make_shared<int>(0);
        m_url_request_token = request_token;
        const std::weak_ptr<int> url_token(request_token);
        std::string protocols[] = {"", "\"tutk\"", "\"agora\"", "\"tutk\",\"agora\""};
        agent->get_camera_url(m_machine + "|" + m_dev_ver + "|" + protocols[m_remote_proto],
            [this, wfs, panel_token, url_token, m = m_machine, v = agent->get_version(), dv = m_dev_ver](std::string url) {
            if (panel_token.expired() || url_token.expired())
                return;
            if (boost::algorithm::starts_with(url, "bambu:///")) {
                url += "&device=" + m;
                url += "&net_ver=" + v;
                url += "&dev_ver=" + dv;
                url += "&refresh_url=" + boost::lexical_cast<std::string>(&refresh_agora_url);
                url += "&cli_id=" + wxGetApp().app_config->get("slicer_uuid");
                url += "&cli_ver=" + std::string(SLIC3R_VERSION);
            }
            BOOST_LOG_TRIVIAL(info) << "MediaFilePanel::fetchUrl: camera_url: " << hide_passwd(url, {"?uid=", "authkey=", "passwd="});
            CallAfter([=] {
                if (panel_token.expired() || url_token.expired() || m_storage_suspended)
                    return;
                boost::shared_ptr fs(wfs.lock());
                if (!fs || fs != m_image_grid->GetFileSystem()) return;
                if (boost::algorithm::starts_with(url, "bambu:///")) {
                    fs->SetUrl(url);
                } else {
                    m_image_grid->SetStatus(m_bmp_failed, _L("Connection Failed. Please check the network and try again"));
                    std::string res = "3";
                    if (boost::ends_with(url, "]")) {
                        size_t n = url.find_last_of('[');
                        if (n != std::string::npos)
                            res = url.substr(n + 1, url.length() - n - 2);
                    }
                    fs->SetUrl(res);
                }
            });
        }, camera_cloud_provider());
    }
}

struct MediaProgressDialog : ProgressDialog
{
    MediaProgressDialog(wxString title, wxWindow * parent, std::function<void()> cancel)
        : ProgressDialog(title, "", 100, parent, wxPD_NO_PROGRESS | wxPD_APP_MODAL | wxPD_CAN_ABORT)
        , m_cancel(cancel) {}
    void OnCancel() override{m_cancel(); }
    std::function<void()> m_cancel;
};

void MediaFilePanel::doAction(size_t index, int action)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    if (action == ITEM_ACTION_OPEN_FOLDER) {
        if (index < fs->GetCount() && fs->GetFile(index).is_dir)
            fs->EnterDirectory(fs->GetFile(index).path);
        return;
    }
    if (action == ITEM_ACTION_DELETE_FOLDER) {
        deleteFolder(index);
        return;
    }
    if (action == ITEM_ACTION_MOVE) {
        moveFile(index);
        return;
    }
    if (action == 0) {
        if (index == -1) {
            MessageDialog dlg(this,
                wxString::Format(_L_PLURAL("You are going to delete %u file from printer. Are you sure to continue?",
                                                         "You are going to delete %u files from printer. Are you sure to continue?", fs->GetSelectCount()),
                                               fs->GetSelectCount()),
                _L("Delete files"), wxYES_NO | wxICON_WARNING);
            if (dlg.ShowModal() != wxID_YES)
                return;
        } else {
            MessageDialog dlg(this,
                wxString::Format(_L("Do you want to delete the file '%s' from printer?"), from_u8(fs->GetFile(index).name)),
                _L("Delete file"), wxYES_NO | wxICON_WARNING);
            if (dlg.ShowModal() != wxID_YES)
                return;
        }
        fs->DeleteFiles(index);
    } else if (action == 1) {
        if (fs->GetFileType() == PrinterFileSystem::F_MODEL) {
            if (index != -1 && m_opcp) {
                printStoredFile(index);
                return;
            }
            if (index != -1) {
                auto dlg = new MediaProgressDialog(_L_CONTEXT("Print", "Verb"), this, [fs] { fs->FetchModelCancel(); });
                dlg->Update(0, _L("Fetching model information..."));
                fs->FetchModel(index, [this, fs, dlg, index](int result, std::string const &data) {
                    dlg->Destroy();
                    if (result == PrinterFileSystem::ERROR_CANCEL)
                        return;
                    if (result != 0) {
                        wxString msg = data.empty() ? _L("Failed to fetch model information from printer.") :
                                                      from_u8(data);
                        CallAfter([this, msg] {
                            MessageDialog(this, msg, _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
                        });
                        return;
                    }
                    Slic3r::DynamicPrintConfig config;
                    Slic3r::Model              model;
                    Slic3r::PlateDataPtrs      plate_data_list;
                    Slic3r::Semver file_version;
                    std::istringstream is(data);
                    if (!Slic3r::load_gcode_3mf_from_stream(is, &config, &model, &plate_data_list, &file_version)
                            || plate_data_list.empty()) {
                        MessageDialog(this,
                            _L("Failed to parse model information."),
                            _L_CONTEXT("Print", "Verb"), wxOK).ShowModal();
                        return;
                    }


                    auto &file = fs->GetFile(index);

                    std::string file_path = file.path;
                    if (!file_path.empty() && file_path[0] == '/') {
                        file_path.erase(0, 1);
                    }

                    int gcode_file_count = Slic3r::GUI::wxGetApp().plater()->update_print_required_data(config, model, plate_data_list, file.name, file_path);

                    if (gcode_file_count > 0) {
                        wxPostEvent(Slic3r::GUI::wxGetApp().plater(), SimpleEvent(EVT_PRINT_FROM_SDCARD_VIEW));
                    }
                    else {
                        MessageDialog dlg(this, _L("The .gcode.3mf file contains no G-code data. Please slice it with Orca Slicer and export a new .gcode.3mf file."),
                            wxEmptyString, wxICON_WARNING | wxOK);
                        auto res = dlg.ShowModal();
                    }

                });
                return;
            }
        }
        if (index != -1) {
            auto &file = fs->GetFile(index);
            if (file.IsDownload() && file.DownloadProgress() >= -1) {
                if (!file.local_path.empty()) {
                    if (!fs->DownloadCheckFile(index)) {
                        MessageDialog(this,
                            wxString::Format(_L("File '%s' was lost! Please download it again."), from_u8(file.name)),
                            _L("Error"), wxOK).ShowModal();
                        Refresh();
                        return;
                    }
#ifdef __WXMSW__
                    auto             wfile = boost::filesystem::path(file.local_path).wstring();
                    SHELLEXECUTEINFO info{sizeof(info), 0, NULL, NULL, wfile.c_str(), L"", SW_HIDE};
                    ::ShellExecuteEx(&info);
#else
                    wxLaunchDefaultApplication(from_u8(file.local_path));
#endif
                } else {
                    fs->DownloadCancel(index);
                }
                return;
            }
        }
        fs->DownloadFiles(index, wxGetApp().app_config->get("download_path"));
    } else if (action == 2) {
        if (index != -1) {
            auto &file = fs->GetFile(index);
            if (file.IsDownload() && file.DownloadProgress() >= -1) {
                if (!file.local_path.empty()) {
                    if (!fs->DownloadCheckFile(index)) {
                        MessageDialog(this,
                            wxString::Format(_L("File '%s' was lost! Please download it again."), from_u8(file.name)),
                            _L("Error"), wxOK).ShowModal();
                        Refresh();
                        return;
                    }
                    desktop_open_any_folder(file.local_path);
                } else if (fs->GetFileType() == PrinterFileSystem::F_MODEL) {
                    fs->DownloadCancel(index);
                }
                return;
            }
        }
        fs->DownloadFiles(index, wxGetApp().app_config->get("download_path"));
    }
}

std::optional<PrintDialogStatus> stored_file_print_refusal(MachineObject* obj)
{
    // A firmware update blocks a stored-file print (OPCP 04 Firmware update state).
    if (obj->upgrade_force_upgrade)
        return PrintStatusNeedForceUpgrading;
    if (obj->is_in_upgrading())
        return PrintStatusInUpgrading;
    if (obj->is_in_printing() || obj->ams_status_main == AMS_STATUS_MAIN_FILAMENT_CHANGE)
        return PrintStatusInPrinting;
    if (obj->GetStorage()->get_sdcard_state() == DevStorage::SdcardState::NO_SDCARD)
        return PrintStatusNoSdcard;
    return std::nullopt;
}

namespace {

// Asks which plate of a stored project to print, when the project holds G-code for several.
class PlatePickDialog : public DPIDialog
{
public:
    PlatePickDialog(wxWindow* parent, const wxString& file, const std::vector<int>& plates)
        : DPIDialog(parent, wxID_ANY, _L("Print file"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX), m_plates(plates)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        // TRN %1% is the name of a sliced project stored on the printer.
        auto* label = new ::Label(this, format_wxstr(_L("Which plate of '%1%' do you want to print?"), file));
        label->Wrap(FromDIP(320));
        m_choice = new ::ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(320), -1), 0, nullptr, wxCB_READONLY);
        m_choice->SetName("plate");
        for (const int plate : plates)
            // TRN %1% is the number of a plate of the project, counted from 1.
            m_choice->Append(format_wxstr(_L("Plate %1%"), plate));
        m_choice->SetSelection(0);
        sizer->Add(label, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
        sizer->Add(m_choice, 0, wxEXPAND | wxALL, FromDIP(12));
        auto* btns = new DialogButtons(this, {"OK", "Cancel"});
        btns->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
        btns->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        sizer->Add(btns, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

    int plate() const
    {
        const int at = m_choice->GetSelection();
        return at >= 0 && at < int(m_plates.size()) ? m_plates[at] : m_plates.front();
    }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        m_choice->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

private:
    std::vector<int> m_plates;
    ::ComboBox*      m_choice = nullptr;
};

} // namespace

// A stored file of an OPCP printer is started as it is, from here rather than through the print dialog: the
// start carries no job options, so the printer prints by its own settings (OPCP 07, Job options). A sliced
// project starts one of the plates it holds G-code for, which the printer lists in the file's metadata;
// a plain G-code starts whole.
void MediaFilePanel::printStoredFile(size_t index)
{
    auto           fs      = m_image_grid->GetFileSystem();
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
    // A print still waiting for its timelapse storage check is the one being started.
    if (!fs || !obj || obj->get_dev_id() != m_machine || index >= fs->GetCount() || !fs->IsPrintable(fs->GetFile(index)) ||
        m_print_check_timer.IsRunning())
        return;
    if (const auto refusal = stored_file_print_refusal(obj)) {
        MessageDialog(this, PrePrintChecker::get_pre_state_msg(*refusal), _L("Print file"), wxOK | wxICON_WARNING).ShowModal();
        return;
    }

    const std::string path = fs->GetFile(index).path;
    const std::string name = fs->GetFile(index).name;
    if (!boost::iends_with(path, ".gcode.3mf")) {
        confirmStoredPrint(path, from_u8(name), 0, {});
        return;
    }
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent) {
        MessageDialog(this, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
        return;
    }
    if (m_print_plates_pending)
        return;
    m_print_plates_pending = true;
    const std::string      machine = m_machine;
    // Keep only plain-data lifetime handles in the agent callback: raw `this` is dereferenced
    // exclusively on the GUI thread and only after m_token confirms the panel still lives. No
    // wxWeakRef or other wx object is copied or destroyed on the worker thread.
    const std::weak_ptr<int> token(m_token);
    auto answer = [this, token, machine, path, name](int result, PrinterFileMetadata meta) {
        if (token.expired())
            return;
        m_print_plates_pending = false;
        if (m_machine != machine)
            return;
        if (result != BAMBU_NETWORK_SUCCESS) {
            MessageDialog(this, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
            return;
        }
        if (meta.plates.empty()) {
            MessageDialog(this, _L("This project holds no sliced plate to print."), _L("Print file"), wxOK | wxICON_WARNING).ShowModal();
            return;
        }
        confirmStoredPrint(path, from_u8(name), meta.plates.front(), meta.plates);
    };
    // The agent answers on the main thread, by when the panel may have gone or moved to another printer. A request
    // it cannot send it answers at once, or only by its result.
    const int sent = agent->get_printer_file_metadata(machine, path,
        [answer = std::move(answer)](int result, PrinterFileMetadata meta) mutable {
            if (wxIsMainThread()) {
                answer(result, std::move(meta));
                return;
            }
            if (wxTheApp == nullptr)
                return;
            wxGetApp().CallAfter([answer = std::move(answer), result, meta = std::move(meta)]() mutable {
                answer(result, std::move(meta));
            });
        });
    if (sent != BAMBU_NETWORK_SUCCESS && m_print_plates_pending) {
        m_print_plates_pending = false;
        MessageDialog(this, _L("Failed to fetch model information from printer."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
    }
}

void MediaFilePanel::confirmStoredPrint(const std::string& path, const wxString& name, int plate, const std::vector<int>& plates)
{
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_machine || m_print_check_timer.IsRunning())
        return;
    if (plates.size() > 1) {
        PlatePickDialog dlg(this, name, plates);
        if (dlg.ShowModal() != wxID_OK)
            return;
        plate = dlg.plate();
    } else {
        MessageDialog dlg(this, wxString::Format(_L("Do you want to print the file '%s' from printer?"), name), _L("Print file"),
                          wxYES_NO | wxICON_WARNING);
        if (dlg.ShowModal() != wxID_YES)
            return;
    }
    // As from the print dialog, a print that records a timelapse first asks whether the timelapse storage
    // has room. A stored file's layer count is not known, which the check reads as 0 (OPCP 08, Timelapse
    // storage).
    if (obj->checks_timelapse_storage()) {
        m_print_check_machine            = m_machine;
        m_print_check_path               = path;
        m_print_check_plate              = plate;
        m_print_check_deleting           = false;
        m_print_check_elapsed_ms         = 0;
        obj->timelapse_storage_check_done   = false;
        obj->timelapse_storage_check_result = -1;
        obj->command_ipcam_check_timelapse_storage("", 0);
        m_print_check_timer.Start(kPrintCheckIntervalMs);
        return;
    }
    sendStoredPrint(path, plate);
}

void MediaFilePanel::sendStoredPrint(const std::string& path, int plate)
{
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_machine)
        return;
    PrintParams params;
    params.dev_id          = m_machine;
    params.dst_file        = path;
    params.plate_index     = plate;
    params.connection_type = obj->connection_type();
    NetworkAgent* agent = wxGetApp().getAgent();
    if (!agent || agent->start_sdcard_print(params, {}, {}) != BAMBU_NETWORK_SUCCESS)
        MessageDialog(this, _L("Failed to start the print job."), _L("Print file"), wxOK | wxICON_ERROR).ShowModal();
}

// Waits for the reply to the timelapse storage check, then for the deletion the user chose, each at most
// kPrintCheckTimeoutMs: a check that fails or goes unanswered lets the print go ahead.
void MediaFilePanel::onPrintCheckTimer(wxTimerEvent&)
{
    m_print_check_elapsed_ms += kPrintCheckIntervalMs;
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_print_check_machine || m_print_check_machine != m_machine) {
        m_print_check_timer.Stop();
        return;
    }
    const bool done = m_print_check_deleting ? obj->timelapse_delete_done.load() : obj->timelapse_storage_check_done.load();
    if (!done && m_print_check_elapsed_ms < kPrintCheckTimeoutMs)
        return;
    m_print_check_timer.Stop();
    if (m_print_check_deleting || !obj->timelapse_storage_lacks_room()) {
        sendStoredPrint(m_print_check_path, m_print_check_plate);
        return;
    }
    const int answer = ask_to_delete_oldest_timelapse_videos(this);
    if (answer == wxID_YES) {
        obj->command_ipcam_delete_oldest_timelapse("", 0);
        m_print_check_deleting   = true;
        m_print_check_elapsed_ms = 0;
        m_print_check_timer.Start(kPrintCheckIntervalMs);
    } else if (answer == wxID_NO) {
        sendStoredPrint(m_print_check_path, m_print_check_plate);
    }
}

// The free and the total room of an OPCP printer's timelapse storage, shown beside its videos.
void MediaFilePanel::updateRoom(MachineObject* obj)
{
    const bool known = m_opcp && m_last_type == PrinterFileSystem::F_TIMELAPSE && obj && obj->timelapse_free_kb && obj->timelapse_total_kb;
    if (known) {
        // TRN The free and the total room of the printer's timelapse storage, such as "2.0 GB free of 7.0 GB".
        const wxString room = format_wxstr(_L("%1% free of %2%"),
                                           wxFileName::GetHumanReadableSize(wxULongLong(*obj->timelapse_free_kb * 1024)),
                                           wxFileName::GetHumanReadableSize(wxULongLong(*obj->timelapse_total_kb * 1024)));
        if (m_room_label->GetLabel() != room)
            m_room_label->SetLabel(room);
    }
    if (m_room_label->IsShown() != known) {
        m_time_panel->GetSizer()->Show(m_room_label, known);
        m_time_panel->Layout();
    }
}

namespace {

// Asks for a path in the printer's G-code storage: the name of a new folder, or where a file moves to.
class PrinterPathDialog : public DPIDialog
{
public:
    PrinterPathDialog(wxWindow* parent, const wxString& title, const wxString& prompt, const wxString& value)
        : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* sizer  = new wxBoxSizer(wxVERTICAL);
        auto* label  = new ::Label(this, prompt);
        label->Wrap(FromDIP(320));
        m_input = new ::TextInput(this, value, wxEmptyString, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(320), -1), wxTE_PROCESS_ENTER);
        m_input->SetName("printer_path");
        m_input->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { EndModal(wxID_OK); });
        sizer->Add(label, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));
        sizer->Add(m_input, 0, wxEXPAND | wxALL, FromDIP(12));
        auto* btns = new DialogButtons(this, {"OK", "Cancel"});
        btns->GetOK()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_OK); });
        btns->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EndModal(wxID_CANCEL); });
        sizer->Add(btns, 0, wxEXPAND);
        SetSizerAndFit(sizer);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
        m_input->GetTextCtrl()->SetFocus();
        m_input->GetTextCtrl()->SelectAll();
    }

    // The path typed, without surrounding spaces or slashes: a path the printer resolves inside its root.
    std::string value() const
    {
        std::string path = into_u8(m_input->GetTextCtrl()->GetValue().Strip(wxString::both));
        while (!path.empty() && path.front() == '/')
            path.erase(0, 1);
        while (!path.empty() && path.back() == '/')
            path.pop_back();
        return path;
    }

protected:
    void on_dpi_changed(const wxRect&) override
    {
        m_input->Rescale();
        GetSizer()->SetSizeHints(this);
        Refresh();
    }

private:
    ::TextInput* m_input = nullptr;
};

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

MachineObject* MediaFilePanel::selectedHistoryObject(bool require_delete) const
{
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_selected_machine() : nullptr;
    if (!obj || obj->get_dev_id() != m_machine)
        return nullptr;
    if (require_delete && (!m_offers_history || !obj->supports_print_history_delete()))
        return nullptr;
    return obj;
}

void MediaFilePanel::showHistoryMessage(const wxString& message)
{
    m_history_status->SetLabel(message);
    m_history_panel->GetSizer()->Show(m_history_status, true);
    m_history_panel->Layout();
}

void MediaFilePanel::showHistory(bool show)
{
    if (m_history_shown == show)
        return;
    m_history_shown = show;
    Button* buttons[]{m_button_timelapse, m_button_video, m_button_model};
    buttons[m_last_type]->SetValue(!show);
    m_button_history->SetValue(show);
    if (show)
        SetSelecting(false);
    GetSizer()->Show(m_image_grid, !show);
    GetSizer()->Show(m_history_panel, show);
    m_time_panel->Show(!show && m_last_type < PrinterFileSystem::F_MODEL);
    m_time_panel->GetParent()->Layout();
    auto fs = m_image_grid->GetFileSystem();
    m_manage_panel->GetSizer()->Show(m_button_management, !show);
    m_manage_panel->GetSizer()->Show(m_button_select_all, !show);
    m_button_refresh->Enable(show || (fs && fs->GetStatus() == PrinterFileSystem::ListReady));
    updateStorageControls();
    m_manage_panel->Layout();
    Layout();
    if (show) {
        m_history_view_updates = -1;
        m_history_delete_message.clear();
        requestHistory();
    }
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

bool MediaFilePanel::readHistoryDates(std::optional<std::int64_t>& since, std::optional<std::int64_t>& until)
{
    return parse_history_bound(m_history_since->GetTextCtrl()->GetValue(), false, since) &&
           parse_history_bound(m_history_until->GetTextCtrl()->GetValue(), true, until);
}

void MediaFilePanel::applyHistoryFilters()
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

void MediaFilePanel::requestHistory()
{
    MachineObject* obj = selectedHistoryObject(false);
    if (obj && m_offers_history) {
        OPCP::info::PrintHistoryQuery query = m_history_query;
        query.offset                        = 0;
        if (query.limit <= 0)
            query.limit = MachineObject::kPrintHistoryLimit;
        obj->command_get_print_history(query);
    }
    updateHistory(obj);
}

void MediaFilePanel::requestMoreHistory()
{
    MachineObject* obj = selectedHistoryObject(false);
    if (!obj || !m_offers_history)
        return;
    if (obj->command_more_print_history() != 0) {
        m_history_delete_message.clear();
        showHistoryMessage(_L("The next page of print history could not be requested."));
        return;
    }
    updateHistory(obj);
}

void MediaFilePanel::deleteHistorySelected()
{
    if (!selectedHistoryObject(true))
        return;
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
    if (!current)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_ids(ids) != 0) {
        showHistoryMessage(_L("The selected jobs could not be deleted."));
        return;
    }
    updateHistory(current);
}

void MediaFilePanel::deleteHistoryRange()
{
    if (!selectedHistoryObject(true))
        return;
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
    if (!current)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_range(since, until) != 0) {
        showHistoryMessage(_L("The jobs could not be deleted."));
        return;
    }
    updateHistory(current);
}

void MediaFilePanel::deleteHistoryAll()
{
    if (!selectedHistoryObject(true))
        return;
    const wxString question = _L("Delete every job from the printer's history? A job that is printing or paused stays. This cannot be undone.");
    if (MessageDialog(this, question, _L("Delete history"), wxYES_NO | wxICON_WARNING).ShowModal() != wxID_YES)
        return;
    MachineObject* current = selectedHistoryObject(true);
    if (!current)
        return;
    m_history_delete_message.clear();
    if (current->command_delete_print_history_all() != 0) {
        showHistoryMessage(_L("The jobs could not be deleted."));
        return;
    }
    updateHistory(current);
}

void MediaFilePanel::updateHistoryControls(MachineObject* obj)
{
    if (!m_history_panel)
        return;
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
    m_history_panel->Layout();
}

void MediaFilePanel::updateHistory(MachineObject* obj)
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
    m_history_panel->GetSizer()->Show(m_history_status, !status.empty());
    m_history_panel->GetSizer()->Show(m_history_list, state == State::Ready && obj && !obj->print_history.empty());
    m_history_panel->Layout();
    updateHistoryControls(obj);
    if (refresh_after_delete) {
        CallAfter([this, machine = m_machine] {
            if (!m_history_shown || m_machine != machine)
                return;
            DeviceManager* devices = wxGetApp().getDeviceManager();
            MachineObject* current = devices ? devices->get_selected_machine() : nullptr;
            if (current && current->get_dev_id() == machine && m_offers_history)
                requestHistory();
        });
    }
}

void MediaFilePanel::updateStorageControls()
{
    auto       fs     = m_image_grid ? m_image_grid->GetFileSystem() : nullptr;
    const bool models = m_opcp && !m_history_shown && fs && fs->GetFileType() == PrinterFileSystem::F_MODEL;

    bool relayout = false;
    if (wxSizerItem* item = m_type_panel->GetSizer()->GetItem(m_button_history); item && item->IsShown() != (m_opcp && m_offers_history)) {
        m_type_panel->GetSizer()->Show(m_button_history, m_opcp && m_offers_history);
        m_type_panel->Layout();
        relayout = true;
    }
    if (m_folder_panel->IsShown() != models) {
        m_folder_panel->Show(models);
        m_time_panel->GetParent()->Layout();
    }
    if (models) {
        const wxString folder = from_u8("/" + fs->GetDirectory());
        if (m_folder_label->GetLabel() != folder)
            m_folder_label->SetLabel(folder);
        m_button_up->Enable(!fs->GetDirectory().empty());
        m_folder_panel->Layout();
    }
    const bool new_folder = models && m_offers_mkdir && !m_image_grid->IsSelecting();
    if (m_button_new_folder->IsShown() != new_folder) {
        m_manage_panel->GetSizer()->Show(m_button_new_folder, new_folder);
        m_manage_panel->Layout();
    }
    m_image_grid->ShowStorageActions(m_opcp && m_offers_move, m_opcp && m_offers_rmdir);
    if (relayout)
        Layout();
}

void MediaFilePanel::createFolder()
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    PrinterPathDialog dlg(this, _L("New folder"), _L("Name of the new folder:"), wxEmptyString);
    if (dlg.ShowModal() != wxID_OK || dlg.value().empty())
        return;
    const std::string path = PrinterFileSystem::JoinPath(fs->GetDirectory(), dlg.value());
    changeStorage("files.mkdir", [this, path](IPrinterAgent& agent, PrinterFileChangeFn done) {
        return agent.make_printer_directory(m_machine, path, std::move(done));
    });
}

void MediaFilePanel::deleteFolder(size_t index)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || index >= fs->GetCount() || !fs->GetFile(index).is_dir)
        return;
    const std::string path = fs->GetFile(index).path;
    // TRN %1% is the name of a folder in the printer's storage.
    MessageDialog dlg(this, format_wxstr(_L("Do you want to delete the folder '%1%' from the printer? Only an empty folder can be deleted."),
                                         fs->GetFile(index).name),
                      _L("Delete folder"), wxYES_NO | wxICON_WARNING);
    if (dlg.ShowModal() != wxID_YES)
        return;
    changeStorage("files.rmdir", [this, path](IPrinterAgent& agent, PrinterFileChangeFn done) {
        return agent.remove_printer_directory(m_machine, path, std::move(done));
    });
}

void MediaFilePanel::moveFile(size_t index)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || index >= fs->GetCount() || fs->GetFile(index).is_dir)
        return;
    const std::string path = fs->GetFile(index).path;
    PrinterPathDialog dlg(this, _L("Move file"), _L("New path of the file in the printer's storage, its folders separated by '/':"), from_u8(path));
    if (dlg.ShowModal() != wxID_OK || dlg.value().empty() || dlg.value() == path)
        return;
    const std::string to = dlg.value();
    changeStorage("files.move", [this, path, to](IPrinterAgent& agent, PrinterFileChangeFn done) {
        return agent.move_printer_file(m_machine, path, to, std::move(done));
    });
}

void MediaFilePanel::changeStorage(const std::string& command, const std::function<int(IPrinterAgent&, PrinterFileChangeFn)>& send)
{
    NetworkAgent* network = wxGetApp().getAgent();
    const auto    agent   = network ? network->get_printer_agent() : nullptr;
    if (!agent)
        return;
    // The answer may come on the agent's own thread.
    send(*agent, [this, token = std::weak_ptr<int>(m_token), command, machine = m_machine](PrinterFileChange change) {
        wxGetApp().CallAfter([this, token, command, machine, change] {
            if (!token.expired())
                storageChanged(command, machine, change);
        });
    });
}

void MediaFilePanel::storageChanged(const std::string& command, const std::string& machine, const PrinterFileChange& change)
{
    if (change.answered && change.result == 0) {
        if (auto fs = m_image_grid->GetFileSystem(); fs && machine == m_machine && !m_storage_suspended)
            fs->ListAllFiles();
        return;
    }
    DeviceManager* devices = wxGetApp().getDeviceManager();
    MachineObject* obj     = devices ? devices->get_my_machine(machine) : nullptr;
    if (!obj)
        return;
    // A printer without the command loses its control for the session; another refusal tells its reason.
    if (obj->opcp_note_unsupported(command, change.result, change.reason)) {
        if (machine == m_machine)
            UpdateByObj(obj);
        return;
    }
    // A device err_code is presented once by DeviceManager's request-scoped diagnostic,
    // which carries the result and reason; no-err_code and timeout failures stay here.
    if (change.err_code != 0)
        return;
    obj->notify_command_refused(opcp_refusal_notice(command, change.reason));
}

MediaFileFrame::MediaFileFrame(wxWindow* parent)
    : DPIFrame(parent, wxID_ANY, "Media Files", wxDefaultPosition, { 1600, 900 })
{
    m_panel = new MediaFilePanel(this);
    wxBoxSizer * sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(m_panel, 1, wxEXPAND);
    SetSizer(sizer);

    Bind(wxEVT_CLOSE_WINDOW, [this](auto & e){
        Hide();
        e.Veto();
    });
}

void MediaFileFrame::on_dpi_changed(const wxRect& suggested_rect) { m_panel->Rescale(); Refresh(); }

}}
