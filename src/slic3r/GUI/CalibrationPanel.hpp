#ifndef slic3r_GUI_CalibrationPanel_hpp_
#define slic3r_GUI_CalibrationPanel_hpp_

#include "HostedCalibrationPage.hpp"
#include "CalibrationRegistry.hpp"
#include "Tabbook.hpp"
#include "Lazy.hpp"
#include "SelectMachinePop.hpp"
#include "Widgets/SideTools.hpp"
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <wx/string.h>
#include "libslic3r/calib.hpp"
#include <wx/panel.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include <wx/gdicmn.h>
#include <wx/event.h>
#include <wx/dc.h>
#include "slic3r/GUI/Widgets/PopupWindow.hpp"
#include <cstddef>
#include <wx/sizer.h>
#include <wx/scrolwin.h>
#include <wx/timer.h>
#include <vector>
#include <string>
#include <memory>
#include <map>
#include "slic3r/GUI/StagedBuild.hpp"

namespace Slic3r { namespace GUI {

class MObjectPanel : public wxPanel
{
private:
    bool        m_is_my_devices{ false };
    bool        m_hover{ false };

    PrinterState       m_state;
    ScalableBitmap m_printer_status_offline;
    ScalableBitmap m_printer_status_busy;
    ScalableBitmap m_printer_status_idle;
    ScalableBitmap m_printer_status_lock;
    ScalableBitmap m_printer_in_lan;
    MachineObject* m_info;

public:
    MObjectPanel(wxWindow* parent,
            wxWindowID      id = wxID_ANY,
            const wxPoint& pos = wxDefaultPosition,
            const wxSize& size = wxDefaultSize,
            long            style = wxTAB_TRAVERSAL,
            const wxString& name = wxEmptyString);

    ~MObjectPanel();

    void set_printer_state(PrinterState state);
    void update_machine_info(MachineObject* info, bool is_my_devices = false);
protected:
    void OnPaint(wxPaintEvent& event);
    void render(wxDC& dc);
    void doRender(wxDC& dc);
    void on_mouse_enter(wxMouseEvent& evt);
    void on_mouse_leave(wxMouseEvent& evt);
    void on_mouse_left_up(wxMouseEvent& evt);
};

class MPanel
{
public:
    wxString mIndex;
    MObjectPanel* mPanel;
};

class SelectMObjectPopup : public PopupWindow
{
public:
    SelectMObjectPopup(wxWindow* parent);
    ~SelectMObjectPopup();

    // PopupWindow virtual methods are all overridden to log them
    virtual void Popup(wxWindow* focus = NULL) wxOVERRIDE;
    virtual void OnDismiss() wxOVERRIDE;
    virtual bool ProcessLeftDown(wxMouseEvent& event) wxOVERRIDE;
    virtual bool Show(bool show = true) wxOVERRIDE;

    void update_machine_list(wxCommandEvent& event);
    bool was_dismiss() { return m_dismiss; }

private:
    int                                 m_my_devices_count{ 0 };
    bool                                m_dismiss{ false };
    wxBoxSizer*                         m_sizer_my_devices{ nullptr };
    wxScrolledWindow*                   m_scrolledWindow{ nullptr };
    wxTimer*                            m_refresh_timer{ nullptr };
    std::vector<MPanel*>                m_user_list_machine_panel;
    boost::thread*                      get_print_info_thread{ nullptr };
    std::string                         m_print_info;
    std::shared_ptr<int>                m_token = std::make_shared<int>(0);
    std::map<std::string, MachineObject*> m_bind_machine_list;

private:
    void OnLeftUp(wxMouseEvent& event);
    void on_timer(wxTimerEvent& event);
    void update_user_devices();
    void on_dissmiss_win(wxCommandEvent& event);
};


class CalibrationPanel : public wxPanel, public StagedBuild, public LazyInstance<CalibrationPanel>
{
public:
    CalibrationPanel(wxWindow* parent, wxWindowID id = wxID_ANY, const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize, long style = wxTAB_TRAVERSAL);
    ~CalibrationPanel();
    Tabbook* get_tabpanel() { return m_tabpanel; };
    // Activates the existing active hosted page a calibration session names, without rebuilding or
    // rehosting it. A session naming a removed entry's retained page returns false.
    bool activate_hosted_page(const CalibrationSession& session);
    // Selects the active hosted page showing `page`. Returns false when no active page shows it.
    bool select_hosted_page(HostedCalibrationPage* page);
    // Returns the active hosted page with this exact job target token, only while its registration
    // entry is still current. Retired pages are never returned; null when no active page matches.
    HostedCalibrationPage* find_active_hosted_page(int token) const;
    void update_print_error_info(int code, std::string msg, std::string extra);
    void update_all();
    void show_status(int status);
    bool Show(bool show);
    void on_printer_clicked(wxMouseEvent& event);
    void set_default();
    void msw_rescale();
    void on_sys_color_changed();
protected:
    struct HostedPage
    {
        CalibrationEntryHandle entry;
        HostedCalibrationPage* page{nullptr};
        // Set for pages added after construction until the panel initializes only that page against
        // the ready selected printer. Existing pages keep using the normal connection transition.
        bool                   needs_device_connection{false};
        // Set as soon as the registration handle becomes stale so queued actions are blocked before
        // the deferred reconciliation detaches the page.
        bool                   retired{false};
    };

    void init_tabpanel();
    void init_timer();
    void on_timer(wxTimerEvent& event);
    void on_calibration_page_requested(wxCommandEvent& event);
    bool select_hosted_page_index(int index);
    void on_registry_changed();
    void retire_stale_hosted_pages();
    void schedule_hosted_pages_refresh();
    void post_hosted_pages_refresh();
    void on_hosted_pages_refresh(wxCommandEvent& event);
    void refresh_hosted_pages();
    MachineObject* ready_selected_machine();
    void initialize_hosted_page(HostedPage& hosted);


    int                     last_status;
    std::string             last_conn_type = "undedefined";
    MachineObject*          obj{ nullptr };
    MachineObject*          last_obj { nullptr };
    SideTools*              m_side_tools{ nullptr };
    Tabbook*                m_tabpanel{ nullptr };
    SelectMObjectPopup      m_mobjectlist_popup;
    // Active hosted pages in Tabbook order, kept in lockstep with the Tabbook pages. Registry entries
    // are reconciled by registration handle identity: removing an entry detaches and hides its page
    // and moves the record to m_retired_hosted_pages, while re-registering the same ID creates a new
    // distinct page. Activations match active retained handles, never refreshed registry indices.
    std::vector<HostedPage> m_hosted_pages;
    // Removed pages and their shared entries are retained until panel destruction. Their pages are
    // never destroyed during reconciliation because StagedBuild still references initial children
    // and page destruction stops the process-global calibration print worker. Retaining an entry
    // keeps its calibration facet object alive only; this does not claim provider code-unload safety,
    // and retired pages are not candidates for session activation.
    std::vector<HostedPage> m_retired_hosted_pages;
    CalibrationSubscription m_registry_subscription;
    bool                    m_hosted_refresh_pending{false};
    bool                    m_hosted_refresh_running{false};
    // True while reconciliation is changing the Tabbook and m_hosted_pages. Tabbook operations can
    // deliver synchronous selection events; selection handlers are suppressed until the pair is
    // consistent again. Queued click stability across later layout changes is handled by Tabbook.
    bool                    m_reconciling_hosted_pages{false};
    wxTimer*                m_refresh_timer = nullptr;
};
}} // namespace Slic3r::GUI

#endif