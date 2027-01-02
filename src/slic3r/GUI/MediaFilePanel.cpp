#include "MediaFilePanel.h"
#include "ImageGrid.h"
#include "I18N.hpp"
#include "GUI_App.hpp"
#include "GUI.hpp"
#include "DeviceManager.hpp"
#include "DeviceCore/DevManager.h"
#include "Widgets/Button.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StaticBox.hpp"
#include "Printer/PrinterFileSystem.h"
#include "Printer/PrinterStorageTypes.hpp"
#include "Printer/PrintHistoryView.hpp"
#include "format.hpp"
#include "MsgDialog.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/TextInput.hpp"
#include "DeviceCore/DevStorage.h"
#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"
#include <cstddef>
#include <memory>
#include <cstdint>
#include <optional>
#include <algorithm>
#include <boost/filesystem/path.hpp>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <slic3r/GUI/Printer/StoredPrintWorkflow.hpp>
#include <string>
#include <utility>
#include <wx/app.h>
#include <wx/longlong.h>
#include <wx/panel.h>
#include <wx/event.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include <wx/gdicmn.h>
#include <wx/colour.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/toplevel.h>
#include <wx/utils.h>
#include <wx/filename.h>
#include <wx/textctrl.h>
#include <wx/weakref.h>
#include "slic3r/GUI/GUI_Utils.hpp"

#ifdef __WXMSW__
#include <shellapi.h>
#endif
#ifdef __APPLE__
#include "../Utils/MacDarkMode.hpp"
#endif


namespace Slic3r {
namespace GUI {

namespace {

// Whether the current view offers downloading: a model's download is its own capability, while
// videos and timelapses are read through the file read capability.
bool can_download_files(const PrinterStorageCapabilities &caps, const PrinterFileSystem &fs)
{
    return fs.GetFileType() == PrinterFileSystem::F_MODEL ? (caps.files.read && caps.model_download) : caps.files.read;
}

bool device_ready(MachineObject* obj)
{
    return obj && obj->is_info_ready() && obj->m_push_count > 0;
}

MachineObject* find_device(DeviceManager* devices, const std::string& dev_id)
{
    if (!devices)
        return nullptr;
    if (MachineObject* obj = devices->get_my_machine(dev_id))
        return obj;
    const auto list = devices->get_selectable_machine_list();
    const auto it   = list.find(dev_id);
    return it == list.end() ? nullptr : it->second;
}

std::shared_ptr<IPrinterAgent> device_agent(MachineObject* obj)
{
    if (!obj)
        return {};
    NetworkAgent* network = obj->get_agent();
    if (!network)
        return {};
    const std::string agent_id = obj->effective_printer_agent_id();
    if (agent_id.empty())
        return {};
    auto agent = network->agent_for(agent_id);
    if (!agent)
        return {};
    const std::string resolved_id = agent->get_agent_info().id;
    if (!resolved_id.empty() && resolved_id != agent_id)
        return {};
    return agent;
}

bool can_refresh_files(PrinterFileSystem* fs)
{
    return fs && (fs->GetStatus() == PrinterFileSystem::ListReady || fs->GetStatus() == PrinterFileSystem::Failed);
}

// Asks for a path in the printer's G-code storage: the name of a new folder, or where a file moves to.
class StoragePathDialog : public DPIDialog
{
public:
    StoragePathDialog(wxWindow* parent, const wxString& title, const wxString& prompt, const wxString& value)
        : DPIDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        auto* label = new ::Label(this, prompt);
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

} // namespace

MediaFilePanel::MediaFilePanel(wxWindow * parent)
    : wxPanel(parent, wxID_ANY)
    , m_bmp_loading(this, "media_loading", 0)
    , m_bmp_failed(this, "media_failed", 0)
    , m_bmp_empty(this, "media_empty", 0)
    , m_print_workflow(this, StoredPrintWorkflowHost{
          [this]() { return storageTarget(); }
      })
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

    // The room of the printer's timelapse storage sits with the time group, which only the videos have.
    m_room_label = new ::Label(m_time_panel, "");

    wxBoxSizer *time_sizer = new wxBoxSizer(wxHORIZONTAL);
    time_sizer->Add(m_button_year, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    time_sizer->Add(m_button_month, 0, wxALIGN_CENTER_VERTICAL);
    time_sizer->Add(m_button_all, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 24);
    time_sizer->Add(m_room_label, 0, wxALIGN_CENTER_VERTICAL)->Show(false);
    m_time_panel->SetSizer(time_sizer);
    // The folder of the model view, with the way up, in place of the time group.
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
    // Only a printer whose provider keeps a print history shows its view.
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
    m_history_view = new PrintHistoryView(this, []() -> MachineObject* {
        DeviceManager* devices = wxGetApp().getDeviceManager();
        return devices ? devices->get_selected_machine() : nullptr;
    });
    sizer->Add(m_history_view, 1, wxEXPAND)->Show(false);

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
        m_image_grid->SetFileType(type, storageSelector());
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
        if (!storageCapabilities().files.directories)
            return;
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
            m_history_view->RefreshHistory();
        } else if (auto fs = m_image_grid->GetFileSystem()) {
            if (fs->GetStatus() == PrinterFileSystem::Failed)
                fs->Retry();
            else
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

    Bind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    // A Device sub-tab switch hides this panel; a main tab switch hides MonitorPanel
    // inside LazyPage, whose event does not reach this panel, so watch every ancestor
    // below the top-level frame.
    for (wxWindow* w = GetParent(); w && !w->IsTopLevel(); w = w->GetParent()) {
        w->Bind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
        m_show_hosts.push_back(w);
    }

}

MediaFilePanel::~MediaFilePanel()
{
    m_print_workflow.Cancel();
    Unbind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    for (wxWindow* w : m_show_hosts)
        if (w && !w->IsBeingDeleted())
            w->Unbind(wxEVT_SHOW, &MediaFilePanel::on_show_hide, this);
    m_show_hosts.clear();

    m_history_shown = false;
    UpdateByObj(nullptr);
}

void MediaFilePanel::on_show_hide(wxShowEvent& e)
{
    e.Skip();
    if (auto w = dynamic_cast<wxWindow*>(e.GetEventObject()); !w || w->IsBeingDeleted())
        return;
    CallAfter([this] {
        if (m_files) {
            if (IsShownOnScreen())
                m_files->Start();
            else
                m_files->Stop();
        }
        // The history is read again each time its view comes on screen, unless a read is under way.
        if (m_history_shown && IsShownOnScreen())
            m_history_view->RefreshOnShow();
    });
}

void MediaFilePanel::UpdateByObj(MachineObject* obj)
{
    const std::string machine = obj ? obj->get_dev_id() : std::string();
    const auto agent = device_agent(obj);
    const std::uint64_t connection_generation = obj ? obj->connection_generation() : 0;
    const DevStorage* storage = obj ? obj->GetStorage() : nullptr;
    const int storage_state = storage ? static_cast<int>(storage->get_sdcard_state()) : -1;
    const std::string storage_medium = storage ? storage->get_print_medium() : std::string();
    const std::string removable_state = obj ? obj->get_storage_removable_state() : std::string();
    const bool machine_changed    = machine != m_machine_id;
    const bool agent_changed      = agent != m_agent;
    const bool generation_changed = connection_generation != m_connection_generation;
    const bool storage_changed = storage_state != m_storage_state || storage_medium != m_storage_medium ||
                                 removable_state != m_storage_removable_state;
    const bool filesystem_changed = machine_changed || agent_changed || generation_changed || storage_changed;
    m_agent                 = agent;
    m_connection_generation = connection_generation;
    m_storage_state = storage_state;
    m_storage_medium = storage_medium;
    m_storage_removable_state = removable_state;

    boost::shared_ptr<PrinterFileSystem> old_fs;
    if (!filesystem_changed) {
        if (m_files)
            m_files->UpdateDeviceState();
    } else {
        m_print_workflow.Cancel();
        old_fs = m_files;
        m_files.reset();
        if (old_fs) {
            if (m_image_grid->GetFileSystem() == old_fs)
                m_image_grid->SetFileSystem(nullptr);
            unbindFileSystem(old_fs);
            old_fs->Detach();
            old_fs.reset();
        }
        m_machine_id = machine;
        if (!machine.empty()) {
            boost::shared_ptr<PrinterFileSystem> fs(new PrinterFileSystem());
            const std::string dev_id = machine;
            PrinterFileSystem::DeviceContextFn context = [dev_id]() -> PrinterFileSystem::DeviceContext {
                PrinterFileSystem::DeviceContext ctx;
                DeviceManager* devices = wxGetApp().getDeviceManager();
                MachineObject* dev     = find_device(devices, dev_id);
                ctx.ready = device_ready(dev);
                if (dev) {
                    ctx.offers_command = [dev_id](const std::string& command) {
                        MachineObject* o = find_device(wxGetApp().getDeviceManager(), dev_id);
                        return o && o->offers_command(command);
                    };
                    ctx.note_unsupported = [dev_id](const std::string& command, int result, const std::string& reason) {
                        MachineObject* o = find_device(wxGetApp().getDeviceManager(), dev_id);
                        return o && o->opcp_note_unsupported(command, result, reason);
                    };
                    ctx.notify_refused = [dev_id](const std::string& command, const std::string& reason) {
                        MachineObject* o = find_device(wxGetApp().getDeviceManager(), dev_id);
                        if (o)
                            o->notify_command_refused(opcp_refusal_notice(command, reason));
                    };
                } else {
                    ctx.offers_command = [](const std::string&) { return false; };
                }
                return ctx;
            };
            fs->Attach(dev_id, agent, std::move(context));
            m_files = fs;
        }
    }
    const auto& caps = storageCapabilities();
    const bool  history_available = caps.history && m_files && m_files->GetStorageActions().print_history;
    m_history_view->Update(obj, history_available);
    updateRoom(obj);
    Enable(caps.ready);
    if (m_history_shown && !history_available)
        showHistory(false);
    updateStorageControls();
    if (!filesystem_changed) {
        if (m_history_shown)
            m_history_view->UpdateHistory(obj);
        return;
    }
    m_history_view->Reset();
    m_last_errors.clear();
    if (!old_fs)
        old_fs = m_image_grid->GetFileSystem();
    if (old_fs) {
        if (m_image_grid->GetFileSystem() == old_fs)
            m_image_grid->SetFileSystem(nullptr);
        unbindFileSystem(old_fs);
        old_fs->Detach();
    }
    m_button_refresh->Enable(false);
    m_button_management->Enable(false);
    m_button_select_all->Enable(false);
    SetSelecting(false);
    if (m_machine_id.empty()) {
        m_image_grid->SetStatus(m_bmp_failed, _L("Please confirm if the printer is connected."));
    } else if (m_files) {
        if (!m_external && m_files->GetInternalStorageSelector().empty()) {
            m_external = true;
            m_type_panel->Show(true);
        }
        m_image_grid->SetFileSystem(m_files);
        m_image_grid->SetFileType(m_last_type, storageSelector());
        bindFileSystem(m_files);
        if (IsShown())
            m_files->Start();
        else
            m_files->Stop();
    }
    wxCommandEvent e(EVT_MODE_CHANGED);
    modeChanged(e);
    updateStorageControls();
    if (m_history_shown) {
        if (obj)
            m_history_view->Activate();
        else
            m_history_view->UpdateHistory(nullptr);
    }
}

const PrinterStorageCapabilities& MediaFilePanel::storageCapabilities() const
{
    static const PrinterStorageCapabilities empty;
    return m_files ? m_files->GetStorageCapabilities() : empty;
}

std::optional<StoredPrintTarget> MediaFilePanel::storageTarget() const
{
    if (m_machine_id.empty() || !m_files || !m_files->IsAttached() || !m_agent)
        return std::nullopt;
    DeviceManager* devices  = wxGetApp().getDeviceManager();
    MachineObject* selected = devices ? devices->get_selected_machine() : nullptr;
    if (!selected || selected->get_dev_id() != m_machine_id)
        return std::nullopt;
    const std::string agent_id = selected->effective_printer_agent_id();
    if (agent_id.empty() || agent_id != m_agent->get_agent_info().id)
        return std::nullopt;
    if (device_agent(selected) != m_agent)
        return std::nullopt;
    if (selected->connection_generation() != m_connection_generation)
        return std::nullopt;
    const DevStorage* storage = selected->GetStorage();
    if ((storage ? static_cast<int>(storage->get_sdcard_state()) : -1) != m_storage_state ||
        (storage ? storage->get_print_medium() : std::string()) != m_storage_medium ||
        selected->get_storage_removable_state() != m_storage_removable_state)
        return std::nullopt;
    if (m_files->GetDeviceId() != m_machine_id)
        return std::nullopt;
    StoredPrintTarget target;
    target.files                 = m_files;
    target.operations            = m_agent;
    target.dev_id                = m_machine_id;
    target.connection_generation = m_connection_generation;
    return target;
}

std::string MediaFilePanel::storageSelector() const
{
    if (m_external || !m_files)
        return {};
    return m_files->GetInternalStorageSelector();
}

void MediaFilePanel::bindFileSystem(boost::shared_ptr<PrinterFileSystem> const & fs)
{
    if (!fs)
        return;
    fs->Bind(EVT_FILE_CHANGED, &MediaFilePanel::onFsFileChanged, this);
    fs->Bind(EVT_SELECT_CHANGED, &MediaFilePanel::onFsSelectChanged, this);
    fs->Bind(EVT_MODE_CHANGED, &MediaFilePanel::modeChanged, this);
    fs->Bind(EVT_STATUS_CHANGED, &MediaFilePanel::onFsStatusChanged, this);
    fs->Bind(EVT_DOWNLOAD, &MediaFilePanel::onFsDownload, this);
}

void MediaFilePanel::unbindFileSystem(boost::shared_ptr<PrinterFileSystem> const & fs)
{
    if (!fs)
        return;
    fs->Unbind(EVT_FILE_CHANGED, &MediaFilePanel::onFsFileChanged, this);
    fs->Unbind(EVT_SELECT_CHANGED, &MediaFilePanel::onFsSelectChanged, this);
    fs->Unbind(EVT_MODE_CHANGED, &MediaFilePanel::modeChanged, this);
    fs->Unbind(EVT_STATUS_CHANGED, &MediaFilePanel::onFsStatusChanged, this);
    fs->Unbind(EVT_DOWNLOAD, &MediaFilePanel::onFsDownload, this);
}

void MediaFilePanel::onFsFileChanged(wxCommandEvent& e)
{
    e.Skip();
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    const auto& caps = storageCapabilities();
    m_time_panel->Show(!m_history_shown && fs->GetFileType() < PrinterFileSystem::F_MODEL);
    updateStorageControls();
    //m_manage_panel->Show(fs->GetFileType() < PrinterFileSystem::F_MODEL);
    m_button_refresh->Enable(m_history_shown || can_refresh_files(fs.get()));
    const bool download_support = can_download_files(caps, *fs);
    const bool bulk_support     = caps.files.remove || download_support;
    m_button_management->Enable(fs->GetCount() > 0 && (bulk_support || m_image_grid->IsSelecting()));
    m_button_select_all->Enable(fs->GetCount() > 0 && bulk_support);
    m_image_grid->ShowDownload(download_support);
    if (fs->GetCount() == 0)
        SetSelecting(false);
    // A printer lists no more of a directory than fits one answer; the user is told once each time a
    // list comes in short.
    if (fs->IsListTruncated() != m_truncated_list_told) {
        m_truncated_list_told = fs->IsListTruncated();
        if (m_truncated_list_told) {
            DeviceManager* devices = wxGetApp().getDeviceManager();
            wxGetApp().push_notification(devices ? devices->get_selected_machine() : nullptr,
                                         _L("The printer sent only part of its file list, so some files are not shown."));
        }
    }
}

void MediaFilePanel::onFsSelectChanged(wxCommandEvent& e)
{
    e.Skip();
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    const auto& caps          = storageCapabilities();
    const bool  has_selection = e.GetInt() > 0;
    m_button_delete->Enable(has_selection && caps.files.remove);
    m_button_download->Enable(has_selection && can_download_files(caps, *fs));
}

void MediaFilePanel::onFsStatusChanged(wxCommandEvent& e)
{
    e.Skip();
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    ScalableBitmap icon;
    wxString       msg;
    int            status = e.GetInt();
    int            extra  = e.GetExtraLong();
    switch (status) {
    case PrinterFileSystem::Initializing: icon = m_bmp_loading; msg = _L("Initializing..."); break;
    case PrinterFileSystem::Connecting: icon = m_bmp_loading; msg = _L("Connecting..."); break;
    case PrinterFileSystem::Failed:
        icon = m_bmp_failed;
        if (extra != 1)
            msg = _L("Please check the network and try again. You can restart or update the printer if the issue persists.");
        break;
    case PrinterFileSystem::ListSyncing: {
        icon = m_bmp_loading;
        msg  = _L("Loading file list...");
        fs->ListAllFiles();
        break;
    }
    case PrinterFileSystem::ListReady:
        icon = extra == 0 ? m_bmp_empty : m_bmp_failed;
        msg  = extra == 0 ? _L("No files") : _L("Load failed");
        break;
    }
    int  err                = fs->GetLastError();
    bool used_connection_status = false;
    if (!e.GetString().IsEmpty())
        msg = e.GetString();
    else if (status == PrinterFileSystem::Failed && extra == 1 && !fs->connection_status().empty()) {
        msg                 = from_u8(fs->connection_status());
        used_connection_status = true;
    }
    if (err != 0 && !used_connection_status)
        msg += " [%d]";
    if (fs->GetCount() == 0 && !msg.empty())
        m_image_grid->SetStatus(icon, msg);
    if (status == PrinterFileSystem::Initializing) {
        if (!fs->connection_status().empty())
            m_image_grid->SetStatus(m_bmp_failed, from_u8(fs->connection_status()));
    }

    if ((status == PrinterFileSystem::Failed && m_last_errors.find(err) == m_last_errors.end()) ||
        status == PrinterFileSystem::ListReady) {
        m_last_errors.insert(fs->GetLastError());
    }
    m_button_refresh->Enable(m_history_shown || can_refresh_files(fs.get()));
}

void MediaFilePanel::onFsDownload(wxCommandEvent& e)
{
    e.Skip();
    if (!m_image_grid->GetFileSystem())
        return;
    int result = e.GetExtraLong();
    if (result > 1 && !e.GetString().IsEmpty())
        CallAfter([this, m = e.GetString()] {
            MessageDialog(this, m, _L("Download failed"), wxOK | wxICON_ERROR).ShowModal();
        });
}

void MediaFilePanel::SwitchStorage(bool external)
{
    if (!external && (!m_files || m_files->GetInternalStorageSelector().empty()))
        external = true;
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
    m_image_grid->SetFileType(m_last_type, storageSelector());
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
    m_history_view->Rescale();

    m_button_download->Rescale();
    m_button_delete->Rescale();
    m_button_refresh->Rescale();
    m_button_management->Rescale();
    m_button_select_all->Rescale();
    m_button_new_folder->Rescale();
    m_button_up->Rescale();

    m_image_grid->Rescale();
}

void MediaFilePanel::SetSelecting(bool selecting)
{
    m_image_grid->SetSelecting(selecting);
    m_button_management->SetLabel(selecting ? _L("Cancel") : _L("Select"));
    auto        fs               = m_image_grid->GetFileSystem();
    const auto& caps             = storageCapabilities();
    const bool  download_support = fs && can_download_files(caps, *fs);
    const bool  delete_support   = caps.files.remove;
    m_manage_panel->GetSizer()->Show(m_button_download, selecting && download_support);
    m_manage_panel->GetSizer()->Show(m_button_delete, selecting && delete_support);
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

void MediaFilePanel::doAction(size_t index, int action)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs)
        return;
    const auto& caps = storageCapabilities();
    if (action == ITEM_ACTION_OPEN_FOLDER) {
        if (caps.files.directories && index < fs->GetCount() && fs->GetFile(index).is_dir)
            fs->EnterDirectory(fs->GetFile(index).path);
        return;
    }
    if (action == ITEM_ACTION_DELETE_FOLDER) {
        if (!caps.rmdir)
            return;
        deleteFolder(index);
        return;
    }
    if (action == ITEM_ACTION_MOVE) {
        if (!caps.move)
            return;
        moveFile(index);
        return;
    }
    if (action == 0) {
        if (index == size_t(-1)) {
            if (!caps.files.remove)
                return;
            const auto files = fs->CaptureFiles(index);
            if (files.empty())
                return;
            MessageDialog dlg(this,
                wxString::Format(_L_PLURAL("You are going to delete %u file from printer. Are you sure to continue?",
                                                         "You are going to delete %u files from printer. Are you sure to continue?", files.size()),
                                               files.size()),
                _L("Delete files"), wxYES_NO | wxICON_WARNING);
            if (dlg.ShowModal() != wxID_YES)
                return;
            const auto target = storageTarget();
            if (!target || target->files != fs || m_image_grid->GetFileSystem() != fs || !fs->IsAttached() ||
                !fs->GetCapabilities().remove)
                return;
            for (const auto& file : files)
                if (!fs->ResolveFile(file))
                    return;
            fs->DeleteFiles(files);
        } else {
            if (index >= fs->GetCount())
                return;
            const bool is_dir = fs->GetFile(index).is_dir;
            if (is_dir ? !caps.rmdir : !caps.files.remove)
                return;
            const auto files = fs->CaptureFiles(index);
            if (files.empty())
                return;
            const std::string name = fs->GetFile(index).name;
            MessageDialog dlg(this,
                wxString::Format(_L("Do you want to delete the file '%s' from printer?"), from_u8(name)),
                _L("Delete file"), wxYES_NO | wxICON_WARNING);
            if (dlg.ShowModal() != wxID_YES)
                return;
            const auto target = storageTarget();
            if (!target || target->files != fs || m_image_grid->GetFileSystem() != fs || !fs->IsAttached())
                return;
            if (is_dir ? !fs->GetCapabilities().rmdir : !fs->GetCapabilities().remove)
                return;
            for (const auto& file : files)
                if (!fs->ResolveFile(file))
                    return;
            fs->DeleteFiles(files);
        }
    } else if (action == 1) {
        if (fs->GetFileType() == PrinterFileSystem::F_MODEL && index != size_t(-1)) {
            if (index >= fs->GetCount())
                return;
            if (fs->PrintPlan(fs->GetFile(index)).mode == StoredPrintMode::NoPrint)
                return;
            m_print_workflow.Start(index);
            return;
        }
        if (!can_download_files(caps, *fs))
            return;
        if (index != size_t(-1)) {
            if (index >= fs->GetCount())
                return;
            auto &file = fs->GetFile(index);
            if (file.IsDownload() && file.DownloadProgress() >= -1) {
                if (!file.local_path.empty()) {
                    openDownloadedFile(index, false);
                } else {
                    fs->DownloadCancel(index);
                }
                return;
            }
        }
        fs->DownloadFiles(index, wxGetApp().app_config->get("download_path"));
    } else if (action == 2) {
        if (!can_download_files(caps, *fs))
            return;
        if (index != size_t(-1)) {
            if (index >= fs->GetCount())
                return;
            auto &file = fs->GetFile(index);
            if (file.IsDownload() && file.DownloadProgress() >= -1) {
                if (!file.local_path.empty()) {
                    openDownloadedFile(index, true);
                } else if (fs->GetFileType() == PrinterFileSystem::F_MODEL) {
                    fs->DownloadCancel(index);
                }
                return;
            }
        }
        fs->DownloadFiles(index, wxGetApp().app_config->get("download_path"));
    }
}

void MediaFilePanel::openDownloadedFile(size_t index, bool reveal)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || index >= fs->GetCount())
        return;
    const auto &file = fs->GetFile(index);
    if (!file.IsDownload() || file.DownloadProgress() < -1 || file.local_path.empty())
        return;
    const std::string name = file.name;
    wxWeakRef<MediaFilePanel> self(this);
    fs->DownloadCheckFile(index, [self, reveal, name](std::optional<std::string> verified) {
        MediaFilePanel *panel = self.get();
        if (!panel || panel->IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(panel))
            return;
        if (!verified) {
            MessageDialog(panel, wxString::Format(_L("File '%s' was lost! Please download it again."), from_u8(name)),
                          _L("Error"), wxOK).ShowModal();
            panel->Refresh();
            return;
        }
        if (reveal) {
            desktop_open_any_folder(*verified);
            return;
        }
#ifdef __WXMSW__
        auto             wfile = boost::filesystem::path(*verified).wstring();
        SHELLEXECUTEINFO info{sizeof(info), 0, NULL, NULL, wfile.c_str(), L"", SW_HIDE};
        ::ShellExecuteEx(&info);
#else
        wxLaunchDefaultApplication(from_u8(*verified));
#endif
    });
}

// The free and the total room of the printer's timelapse storage, shown beside its videos.
void MediaFilePanel::updateRoom(MachineObject* obj)
{
    const bool has_timelapse_space = m_files && m_files->GetStorageActions().timelapse_space;
    const bool known = has_timelapse_space && m_last_type == PrinterFileSystem::F_TIMELAPSE && obj && obj->timelapse_free_kb && obj->timelapse_total_kb;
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
    m_history_view->ShowHistory(show);
    m_time_panel->Show(!show && m_last_type < PrinterFileSystem::F_MODEL);
    m_time_panel->GetParent()->Layout();
    auto fs = m_image_grid->GetFileSystem();
    m_manage_panel->GetSizer()->Show(m_button_management, !show);
    m_manage_panel->GetSizer()->Show(m_button_select_all, !show);
    m_button_refresh->Enable(show || can_refresh_files(fs.get()));
    updateStorageControls();
    m_manage_panel->Layout();
    Layout();
    if (show)
        m_history_view->Activate();
}

void MediaFilePanel::updateStorageControls()
{
    auto       fs     = m_image_grid ? m_image_grid->GetFileSystem() : nullptr;
    const auto& caps  = storageCapabilities();
    const bool  history_available = caps.history && m_files && m_files->GetStorageActions().print_history;
    const bool models = caps.files.directories && !m_history_shown && fs && fs->GetFileType() == PrinterFileSystem::F_MODEL;

    bool relayout = false;
    if (wxSizerItem* item = m_type_panel->GetSizer()->GetItem(m_button_history); item && item->IsShown() != history_available) {
        m_type_panel->GetSizer()->Show(m_button_history, history_available);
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
    const bool new_folder = models && caps.mkdir && !m_image_grid->IsSelecting();
    if (m_button_new_folder->IsShown() != new_folder) {
        m_manage_panel->GetSizer()->Show(m_button_new_folder, new_folder);
        m_manage_panel->Layout();
    }
    const bool can_print = m_files && m_files->GetStorageActions().stored_print != StoredPrintMode::NoPrint;
    const bool download_support = fs && can_download_files(caps, *fs);
    m_image_grid->ShowDownload(download_support);
    if (fs) {
        const bool bulk_support = caps.files.remove || download_support;
        const bool selecting = m_image_grid->IsSelecting();
        m_button_management->Enable(fs->GetCount() > 0 && (bulk_support || selecting));
        m_button_select_all->Enable(fs->GetCount() > 0 && bulk_support);
        m_button_download->Enable(fs->GetSelectCount() > 0 && download_support);
        if (m_button_download->IsShown() != (selecting && download_support)) {
            m_manage_panel->GetSizer()->Show(m_button_download, selecting && download_support);
            m_manage_panel->Layout();
        }
    }
    m_image_grid->ShowPrint(can_print);
    m_image_grid->ShowStorageActions(caps.move, caps.rmdir);
    if (relayout)
        Layout();
}

void MediaFilePanel::createFolder()
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || !storageCapabilities().mkdir)
        return;
    const std::string directory = fs->GetDirectory();
    const std::string device    = fs->GetDeviceId();
    const auto        type      = fs->GetFileType();
    StoragePathDialog dlg(this, _L("New folder"), _L("Name of the new folder:"), wxEmptyString);
    if (dlg.ShowModal() != wxID_OK || dlg.value().empty())
        return;
    const auto target = storageTarget();
    if (!target || target->files != fs || m_image_grid->GetFileSystem() != fs || !fs->IsAttached() ||
        !fs->GetCapabilities().mkdir || fs->GetDirectory() != directory || fs->GetDeviceId() != device ||
        fs->GetFileType() != type)
        return;
    const std::string path = PrinterFileSystem::JoinPath(directory, dlg.value());
    fs->MakeDirectory(path);
}

void MediaFilePanel::deleteFolder(size_t index)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || !storageCapabilities().rmdir || index >= fs->GetCount() || !fs->GetFile(index).is_dir)
        return;
    const auto        files = fs->CaptureFiles(index);
    if (files.empty())
        return;
    const std::string path = fs->GetFile(index).path;
    // TRN %1% is the name of a folder in the printer's storage.
    MessageDialog dlg(this, format_wxstr(_L("Do you want to delete the folder '%1%' from the printer? Only an empty folder can be deleted."),
                                         fs->GetFile(index).name),
                      _L("Delete folder"), wxYES_NO | wxICON_WARNING);
    if (dlg.ShowModal() != wxID_YES)
        return;
    const auto target = storageTarget();
    if (!target || target->files != fs || m_image_grid->GetFileSystem() != fs || !fs->IsAttached() ||
        !fs->GetCapabilities().rmdir || !fs->ResolveFile(files.front()))
        return;
    fs->RemoveDirectory(path);
}

void MediaFilePanel::moveFile(size_t index)
{
    auto fs = m_image_grid->GetFileSystem();
    if (!fs || !storageCapabilities().move || index >= fs->GetCount() || fs->GetFile(index).is_dir)
        return;
    const auto        files = fs->CaptureFiles(index);
    if (files.empty())
        return;
    const std::string path = fs->GetFile(index).path;
    StoragePathDialog dlg(this, _L("Move file"), _L("New path of the file in the printer's storage, its folders separated by '/':"), from_u8(path));
    if (dlg.ShowModal() != wxID_OK || dlg.value().empty() || dlg.value() == path)
        return;
    const std::string to = dlg.value();
    const auto target = storageTarget();
    if (!target || target->files != fs || m_image_grid->GetFileSystem() != fs || !fs->IsAttached() ||
        !fs->GetCapabilities().move || !fs->ResolveFile(files.front()))
        return;
    fs->MoveFile(path, to);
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
