//
//  MediaFilePanel.h
//  libslic3r_gui
//
//  Created by cmguo on 2021/12/7.
//

#ifndef MediaFilePanel_h
#define MediaFilePanel_h

#include <boost/smart_ptr/shared_ptr.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <slic3r/GUI/Printer/PrinterStorageTypes.hpp>
#include <string>
#include <vector>

#include "GUI_Utils.hpp"
#include "Printer/PrinterFileSystem.h"
#include "Printer/StoredPrintWorkflow.hpp"
#include "wxExtensions.hpp"

#include <wx/event.h>
#include <string>
#include <wx/frame.h>
#include <wx/panel.h>
#include <wx/string.h>

class Button;
class SwitchButton;
class Label;
class StaticBox;
class TextInput;
class PrinterFileSystem;
class wxCheckBox;
class wxDataViewListCtrl;

namespace Slic3r {

class MachineObject;
class IPrinterAgent;

namespace GUI {

class ImageGrid;
class PrintHistoryView;

class MediaFilePanel : public wxPanel
{
public:
    MediaFilePanel(wxWindow * parent);

    ~MediaFilePanel();

    void UpdateByObj(MachineObject * obj);

    void SwitchStorage(bool external);

public:
    void Rescale();

    void SetSelecting(bool selecting);

private:
    void modeChanged(wxCommandEvent & e);

    void on_show_hide(wxShowEvent & e);

    void onFsFileChanged(wxCommandEvent & e);
    void onFsSelectChanged(wxCommandEvent & e);
    void onFsStatusChanged(wxCommandEvent & e);
    void onFsDownload(wxCommandEvent & e);
    void bindFileSystem(boost::shared_ptr<PrinterFileSystem> const & fs);
    void unbindFileSystem(boost::shared_ptr<PrinterFileSystem> const & fs);

    void doAction(size_t index, int action);

    void updateRoom(MachineObject* obj);

    const PrinterStorageCapabilities& storageCapabilities() const;
    std::optional<StoredPrintTarget>  storageTarget() const;
    std::string                       storageSelector() const;

    // The History view, beside the videos and models of a printer that keeps one.
    void showHistory(bool show);

    // Shows the folder bar, New folder and the cards' Move and Delete folder where the current
    // storage offers them.
    void updateStorageControls();
    void createFolder();
    void deleteFolder(size_t index);
    void moveFile(size_t index);
    void openDownloadedFile(size_t index, bool reveal);

private:
    ScalableBitmap m_bmp_loading;
    ScalableBitmap m_bmp_failed;
    ScalableBitmap m_bmp_empty;

    ::StaticBox *m_time_panel = nullptr;
    ::Button    *m_button_year = nullptr;
    ::Button    *m_button_month = nullptr;
    ::Button    *m_button_all = nullptr;

    ::StaticBox *   m_type_panel    = nullptr;
    ::Button *      m_button_video   = nullptr;
    ::Button *      m_button_timelapse = nullptr;
    ::Button *      m_button_model = nullptr;

    ::StaticBox *m_manage_panel        = nullptr;
    ::Button *   m_button_delete     = nullptr;
    ::Button *m_button_download = nullptr;
    ::Button *m_button_refresh = nullptr;
    ::Button *m_button_management = nullptr;
    ::Button *m_button_select_all = nullptr;
    ::Label  *m_room_label = nullptr;
    // Whether the user has been told that the printer left files out of the list shown.
    bool      m_truncated_list_told = false;

    ::Button *m_button_history = nullptr;
    PrintHistoryView *m_history_view = nullptr;
    bool      m_history_shown = false;

    // The folder of the model view: the folder shown, and the way up.
    ::StaticBox *m_folder_panel      = nullptr;
    ::Button    *m_button_up         = nullptr;
    ::Label     *m_folder_label      = nullptr;
    ::Button    *m_button_new_folder = nullptr;

    ImageGrid * m_image_grid   = nullptr;

    bool m_external = true;

    boost::shared_ptr<PrinterFileSystem> m_files;
    std::shared_ptr<Slic3r::IPrinterAgent> m_agent;
    std::string m_machine_id = "<null>";
    std::uint64_t m_connection_generation = 0;
    int m_storage_state = -1;
    std::string m_storage_medium;
    std::string m_storage_removable_state;

    StoredPrintWorkflow   m_print_workflow;

    int m_last_mode = 0;
    int m_last_type = 0;
    std::set<int> m_last_errors;

    std::vector<wxWindow*> m_show_hosts;
};


class MediaFileFrame : public DPIFrame
{
public:
    MediaFileFrame(wxWindow * parent);

    MediaFilePanel * filePanel() { return m_panel; }

    virtual void on_dpi_changed(const wxRect& suggested_rect);

private:
    MediaFilePanel* m_panel;
};

}}
#endif /* MediaFilePanel_h */
