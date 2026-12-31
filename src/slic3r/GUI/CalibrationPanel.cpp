#include "libslic3r/calib.hpp"
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <wx/debug.h>
#include "slic3r/GUI/Widgets/Label.hpp"
#include "slic3r/GUI/Widgets/PopupWindow.hpp"
#include <boost/log/trivial.hpp>
#include "libslic3r/Thread.hpp"
#include <memory>
#include <vector>
#include <utility>
#include <algorithm>
#include <string>
#include "slic3r/GUI/Widgets/SideTools.hpp"
#include <cstddef>
#include "slic3r/GUI/Tabbook.hpp"
#include <wx/colour.h>
#include "slic3r/GUI/CalibrationRegistry.hpp"
#include "slic3r/GUI/HostedCalibrationPage.hpp"
#include "LazyPage.hpp"
#include <wx/dcgraph.h>
#include <wx/weakref.h>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/popupwin.h>
#include <wx/sizer.h>
#include <wx/scrolwin.h>
#include <wx/timer.h>
#include <wx/notebook.h>
#include <wx/bookctrl.h>
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "CalibrationPanel.hpp"
#include "I18N.hpp"
#include "SelectMachine.hpp"
#include "SelectMachinePop.hpp"

#include "DeviceCore/DevManager.h"
#include "slic3r/Utils/NetworkAgent.hpp"

namespace Slic3r { namespace GUI {

#define REFRESH_INTERVAL       1000

#define INITIAL_NUMBER_OF_MACHINES 0
#define LIST_REFRESH_INTERVAL 200
#define MACHINE_LIST_REFRESH_INTERVAL 2000
wxDEFINE_EVENT(EVT_FINISHED_UPDATE_MLIST, wxCommandEvent);
wxDEFINE_EVENT(EVT_UPDATE_USER_MLIST, wxCommandEvent);
wxDEFINE_EVENT(EVT_HOSTED_CALIBRATION_REFRESH, wxCommandEvent);

namespace {

wxString calibration_panel_label(const CalibrationEntry& entry)
{
    return entry.translate_metadata ? _L(entry.panel_label) : from_u8(entry.panel_label);
}

// Retires and hides a dynamically created page unless ownership is handed to the retired list.
// Page destruction is avoided during reconciliation because it stops the global calibration print worker.
class PendingHostedPage
{
public:
    explicit PendingHostedPage(HostedCalibrationPage* page) : m_page(page) {}
    ~PendingHostedPage()
    {
        if (m_page) {
            m_page->retire();
            m_page->Hide();
        }
    }

    PendingHostedPage(const PendingHostedPage&)            = delete;
    PendingHostedPage& operator=(const PendingHostedPage&) = delete;

    HostedCalibrationPage* get() const { return m_page; }
    HostedCalibrationPage* release() { return std::exchange(m_page, nullptr); }

private:
    HostedCalibrationPage* m_page;
};

} // namespace

MObjectPanel::MObjectPanel(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style, const wxString& name)
{
    wxPanel::Create(parent, id, pos, SELECT_MACHINE_ITEM_SIZE, style, name);
    Bind(wxEVT_PAINT, &MObjectPanel::OnPaint, this);
    SetBackgroundColour(StateColor::darkModeColorFor(*wxWHITE));


    m_printer_status_offline = ScalableBitmap(this, "printer_status_offline", 12);
    m_printer_status_busy = ScalableBitmap(this, "printer_status_busy", 12);
    m_printer_status_idle = ScalableBitmap(this, "printer_status_idle", 12);
    m_printer_status_lock = ScalableBitmap(this, "printer_status_lock", 16);
    m_printer_in_lan = ScalableBitmap(this, "printer_in_lan", 16);

    Bind(wxEVT_ENTER_WINDOW, &MObjectPanel::on_mouse_enter, this);
    Bind(wxEVT_LEAVE_WINDOW, &MObjectPanel::on_mouse_leave, this);
    Bind(wxEVT_LEFT_UP, &MObjectPanel::on_mouse_left_up, this);
}


MObjectPanel::~MObjectPanel() {}


void MObjectPanel::set_printer_state(PrinterState state)
{
    m_state = state;
    Refresh();
}

void MObjectPanel::OnPaint(wxPaintEvent & event)
{
    wxPaintDC dc(this);
    doRender(dc);
}

void MObjectPanel::render(wxDC& dc)
{
#ifdef __WXMSW__
    wxSize     size = GetSize();
    wxMemoryDC memdc;
    wxBitmap   bmp(size.x, size.y);
    memdc.SelectObject(bmp);
    memdc.Blit({ 0, 0 }, size, &dc, { 0, 0 });

    {
        wxGCDC dc2(memdc);
        doRender(dc2);
    }

    memdc.SelectObject(wxNullBitmap);
    dc.DrawBitmap(bmp, 0, 0);
#else
    doRender(dc);
#endif
}

void MObjectPanel::doRender(wxDC& dc)
{
    auto   left = 10;
    wxSize size = GetSize();
    dc.SetPen(*wxTRANSPARENT_PEN);

    auto dwbitmap = m_printer_status_offline;
    if (m_state == PrinterState::IDLE) { dwbitmap = m_printer_status_idle; }
    if (m_state == PrinterState::BUSY) { dwbitmap = m_printer_status_busy; }
    if (m_state == PrinterState::OFFLINE) { dwbitmap = m_printer_status_offline; }
    if (m_state == PrinterState::LOCK) { dwbitmap = m_printer_status_lock; }
    if (m_state == PrinterState::IN_LAN) { dwbitmap = m_printer_in_lan; }

    // dc.DrawCircle(left, size.y / 2, 3);
    dc.DrawBitmap(dwbitmap.bmp(), wxPoint(left, (size.y - dwbitmap.GetBmpSize().y) / 2));

    left += dwbitmap.GetBmpSize().x + 8;
    dc.SetFont(Label::Body_13);
    dc.SetBackgroundMode(wxTRANSPARENT);
    dc.SetTextForeground(StateColor::darkModeColorFor(SELECT_MACHINE_GREY900));
    wxString dev_name = "";
    if (m_info) {
        dev_name = from_u8(m_info->get_dev_name());

        if (m_state == PrinterState::IN_LAN) {
            dev_name += _L("(LAN)");
        }
    }
    auto        sizet = dc.GetTextExtent(dev_name);
    auto        text_end = size.x - FromDIP(15);

    wxString finally_name = dev_name;
    if (sizet.x > (text_end - left)) {
        auto limit_width = text_end - left - dc.GetTextExtent("...").x - 15;
        for (auto i = 0; i < dev_name.length(); i++) {
            auto curr_width = dc.GetTextExtent(dev_name.substr(0, i));
            if (curr_width.x >= limit_width) {
                finally_name = dev_name.substr(0, i) + "...";
                break;
            }
        }
    }

    dc.DrawText(finally_name, wxPoint(left, (size.y - sizet.y) / 2));


    if (m_hover) {
        dc.SetPen(SELECT_MACHINE_BRAND);
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(0, 0, size.x, size.y);
    }

}

void MObjectPanel::update_machine_info(MachineObject* info, bool is_my_devices)
{
    m_info = info;
    m_is_my_devices = is_my_devices;
    Refresh();
}

void MObjectPanel::on_mouse_enter(wxMouseEvent& evt)
{
    m_hover = true;
    Refresh();
}

void MObjectPanel::on_mouse_leave(wxMouseEvent& evt)
{
    m_hover = false;
    Refresh();
}

void MObjectPanel::on_mouse_left_up(wxMouseEvent& evt)
{
    if (m_is_my_devices) {
        if (m_info && m_info->is_lan_mode_printer()) {
            if (m_info->has_access_right() && m_info->is_avaliable()) {
                Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
                if (!dev) return;
                dev->set_selected_machine(m_info->get_dev_id());
            }
        }
        else {
            Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
            if (!dev) return;
            dev->set_selected_machine(m_info->get_dev_id());
        }
        wxCommandEvent event(EVT_DISSMISS_MACHINE_LIST);
        event.SetEventObject(this->GetParent()->GetParent());
        wxPostEvent(this, event);
    }
}

SelectMObjectPopup::SelectMObjectPopup(wxWindow* parent)
    :PopupWindow(parent, wxBORDER_NONE | wxPU_CONTAINS_CONTROLS), m_dismiss(false)
{
#ifdef __WINDOWS__
    SetDoubleBuffered(true);
#endif //__WINDOWS__


    SetSize(SELECT_MACHINE_POPUP_SIZE);
    SetMinSize(SELECT_MACHINE_POPUP_SIZE);
    SetMaxSize(SELECT_MACHINE_POPUP_SIZE);

    Freeze();
    wxBoxSizer* m_sizer_main = new wxBoxSizer(wxVERTICAL);
    SetBackgroundColour(SELECT_MACHINE_GREY400);



    m_scrolledWindow = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, SELECT_MACHINE_LIST_SIZE, wxHSCROLL | wxVSCROLL);
    m_scrolledWindow->SetBackgroundColour(*wxWHITE);
    m_scrolledWindow->SetMinSize(SELECT_MACHINE_LIST_SIZE);
    m_scrolledWindow->SetScrollRate(0, SELECT_MACHINE_ITEM_SIZE.y);
    auto m_sizxer_scrolledWindow = new wxBoxSizer(wxVERTICAL);
    m_scrolledWindow->SetSizer(m_sizxer_scrolledWindow);
    m_scrolledWindow->Layout();
    m_sizxer_scrolledWindow->Fit(m_scrolledWindow);

    m_sizer_my_devices = new wxBoxSizer(wxVERTICAL);
    m_sizxer_scrolledWindow->Add(m_sizer_my_devices, 0, wxEXPAND, 0);


    m_sizer_main->Add(m_scrolledWindow, 0, wxALL | wxEXPAND, FromDIP(2));

    SetSizer(m_sizer_main);
    Layout();
    Thaw();

#ifdef __APPLE__
    m_scrolledWindow->Bind(wxEVT_LEFT_UP, &SelectMObjectPopup::OnLeftUp, this);
#endif // __APPLE__

    m_refresh_timer = new wxTimer();
    m_refresh_timer->SetOwner(this);
    Bind(EVT_UPDATE_USER_MLIST, &SelectMObjectPopup::update_machine_list, this);
    Bind(wxEVT_TIMER, &SelectMObjectPopup::on_timer, this);
    Bind(EVT_DISSMISS_MACHINE_LIST, &SelectMObjectPopup::on_dissmiss_win, this);
}

SelectMObjectPopup::~SelectMObjectPopup() { delete m_refresh_timer; }

void SelectMObjectPopup::Popup(wxWindow* WXUNUSED(focus))
{
    BOOST_LOG_TRIVIAL(trace) << "get_print_info: start";
    if (m_refresh_timer) {
        m_refresh_timer->Stop();
        m_refresh_timer->Start(MACHINE_LIST_REFRESH_INTERVAL);
    }

    const std::string provider = wxGetApp().get_printer_cloud_provider();
    if (wxGetApp().is_user_login(provider)) {
        if (!get_print_info_thread) {
            get_print_info_thread = new boost::thread(Slic3r::create_thread([this, token = std::weak_ptr<int>(m_token), provider] {
                NetworkAgent* agent = wxGetApp().getAgent();
                unsigned int http_code;
                std::string body;
                int result = agent->get_user_print_info(&http_code, &body, provider);

                wxGetApp().CallAfter([token, this, result, body]() {
                    if (token.expired()) {return;}
                    if (result == 0) {
                        m_print_info = body;
                    }
                    else {
                        m_print_info = "";
                    }

                    wxCommandEvent event(EVT_UPDATE_USER_MLIST);
                    event.SetEventObject(this);
                    wxPostEvent(this, event);
                });
            }));
        }
    }

    wxPostEvent(this, wxTimerEvent(*m_refresh_timer));
    PopupWindow::Popup();
}

void SelectMObjectPopup::OnDismiss()
{
    BOOST_LOG_TRIVIAL(trace) << "get_print_info: dismiss";
    m_dismiss = true;

    if (m_refresh_timer) {
        m_refresh_timer->Stop();
    }
    if (get_print_info_thread) {
        if (get_print_info_thread->joinable()) {
            get_print_info_thread->join();
            delete get_print_info_thread;
            get_print_info_thread = nullptr;
        }
    }

    wxCommandEvent event(EVT_FINISHED_UPDATE_MLIST);
    event.SetEventObject(this);
    wxPostEvent(this, event);
}

bool SelectMObjectPopup::ProcessLeftDown(wxMouseEvent& event) {
    return PopupWindow::ProcessLeftDown(event);
}

bool SelectMObjectPopup::Show(bool show) {
    if (show) {
        for (int i = 0; i < m_user_list_machine_panel.size(); i++) {
            m_user_list_machine_panel[i]->mPanel->update_machine_info(nullptr);
            m_user_list_machine_panel[i]->mPanel->Hide();
        }
    }
    return PopupWindow::Show(show);
}

void SelectMObjectPopup::on_timer(wxTimerEvent& event)
{
    BOOST_LOG_TRIVIAL(trace) << "SelectMObjectPopup on_timer";
    wxCommandEvent user_event(EVT_UPDATE_USER_MLIST);
    user_event.SetEventObject(this);
    wxPostEvent(this, user_event);
}

void SelectMObjectPopup::update_user_devices()
{
    Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;

    if (!m_print_info.empty()) {
        dev->parse_user_print_info(m_print_info);
        m_print_info = "";
    }

    m_bind_machine_list.clear();
    m_bind_machine_list = dev->get_my_machine_list(dev->get_current_printer_agent_id());

    //sort list
    std::vector<std::pair<std::string, MachineObject*>> user_machine_list;
    for (auto& it : m_bind_machine_list) {
        user_machine_list.push_back(it);
    }

    std::sort(user_machine_list.begin(), user_machine_list.end(), [&](auto& a, auto& b) {
        if (a.second && b.second) {
            return a.second->get_dev_name().compare(b.second->get_dev_name()) < 0;
        }
        return false;
        });

    BOOST_LOG_TRIVIAL(trace) << "SelectMObjectPopup update_machine_list start";
    this->Freeze();
    m_scrolledWindow->Freeze();
    int i = 0;

    for (auto& elem : user_machine_list) {
        MachineObject* mobj = elem.second;
        MObjectPanel* op = nullptr;
        if (i < m_user_list_machine_panel.size()) {
            op = m_user_list_machine_panel[i]->mPanel;
            op->Show();
        }
        else {
            op = new MObjectPanel(m_scrolledWindow, wxID_ANY);
            MPanel* mpanel = new MPanel();
            mpanel->mIndex = wxString::Format("%d", i);
            mpanel->mPanel = op;
            m_user_list_machine_panel.push_back(mpanel);
            m_sizer_my_devices->Add(op, 0, wxEXPAND, 0);
        }
        i++;
        op->update_machine_info(mobj, true);
        //set in lan
        if (mobj->is_lan_mode_printer()) {
            if (!mobj->is_online()) {
                continue;
            }
            else {
                if (mobj->has_access_right() && mobj->is_avaliable()) {
                    op->set_printer_state(PrinterState::IN_LAN);
                    op->SetToolTip(_L("Online"));
                }
                else {
                    op->set_printer_state(PrinterState::LOCK);
                }
            }
        }
        else {
            if (!mobj->is_online()) {
                op->SetToolTip(_L("Offline"));
                op->set_printer_state(PrinterState::OFFLINE);
            }
            else {
                if (mobj->is_in_printing()) {
                    op->SetToolTip(_L("Busy"));
                    op->set_printer_state(PrinterState::BUSY);
                }
                else {
                    op->SetToolTip(_L("Online"));
                    op->set_printer_state(PrinterState::IDLE);
                }
            }
        }
    }

    for (int j = i; j < m_user_list_machine_panel.size(); j++) {
        m_user_list_machine_panel[j]->mPanel->update_machine_info(nullptr);
        m_user_list_machine_panel[j]->mPanel->Hide();
    }
    //m_sizer_my_devices->Layout();

    if (m_my_devices_count != i) {
        m_scrolledWindow->Fit();
    }
    m_scrolledWindow->Layout();
    m_scrolledWindow->Thaw();
    Layout();
    Fit();
    this->Thaw();
    m_my_devices_count = i;
}

void SelectMObjectPopup::on_dissmiss_win(wxCommandEvent& event)
{
    Dismiss();
}

void SelectMObjectPopup::update_machine_list(wxCommandEvent& event)
{
    update_user_devices();
    BOOST_LOG_TRIVIAL(trace) << "SelectMObjectPopup update_machine_list end";
}

void SelectMObjectPopup::OnLeftUp(wxMouseEvent& event)
{
    auto mouse_pos = ClientToScreen(event.GetPosition());
    auto wxscroll_win_pos = m_scrolledWindow->ClientToScreen(wxPoint(0, 0));

    if (mouse_pos.x > wxscroll_win_pos.x && mouse_pos.y > wxscroll_win_pos.y && mouse_pos.x < (wxscroll_win_pos.x + m_scrolledWindow->GetSize().x) &&
        mouse_pos.y < (wxscroll_win_pos.y + m_scrolledWindow->GetSize().y)) {

        for (MPanel* p : m_user_list_machine_panel) {
            auto p_rect = p->mPanel->ClientToScreen(wxPoint(0, 0));
            if (mouse_pos.x > p_rect.x && mouse_pos.y > p_rect.y && mouse_pos.x < (p_rect.x + p->mPanel->GetSize().x) && mouse_pos.y < (p_rect.y + p->mPanel->GetSize().y)) {
                wxMouseEvent event(wxEVT_LEFT_UP);
                auto         tag_pos = p->mPanel->ScreenToClient(mouse_pos);
                event.SetPosition(tag_pos);
                event.SetEventObject(p->mPanel);
                wxPostEvent(p->mPanel, event);
            }
        }
    }
}


CalibrationPanel::CalibrationPanel(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size, long style)
    : wxPanel(parent, id, pos, size, style),
    m_mobjectlist_popup(SelectMObjectPopup(this))
{
    SetBackgroundColour(*wxWHITE);

    Bind(EVT_HOSTED_CALIBRATION_REFRESH, &CalibrationPanel::on_hosted_pages_refresh, this);

    // Subscribe before the first snapshot so a registration during initial page construction is not
    // missed; the refresh waits until the panel's staged build completes.
    wxWeakRef<CalibrationPanel> self(this);
    m_registry_subscription = calibration_registry().subscribe([self]() {
        if (CalibrationPanel* panel = self.get())
            panel->on_registry_changed();
    });

    init_tabpanel();

    wxBoxSizer* sizer_main = new wxBoxSizer(wxVERTICAL);
    sizer_main->Add(m_tabpanel, 1, wxEXPAND, 0);

    SetSizerAndFit(sizer_main);
    Layout();

    init_timer();
    Bind(wxEVT_TIMER, &CalibrationPanel::on_timer, this);
}

void CalibrationPanel::init_tabpanel() {
    m_side_tools = new SideTools(this, wxID_ANY);
    m_side_tools->get_panel()->Connect(wxEVT_LEFT_DOWN, wxMouseEventHandler(CalibrationPanel::on_printer_clicked), NULL, this);


    wxBoxSizer* sizer_side_tools = new wxBoxSizer(wxVERTICAL);
    sizer_side_tools->Add(m_side_tools, 1, wxEXPAND, 0);

    m_tabpanel = new Tabbook(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, sizer_side_tools, wxNB_LEFT | wxTAB_TRAVERSAL | wxNB_NOPAGETHEME);
    m_side_tools->set_table_panel(m_tabpanel);
    m_tabpanel->SetBackgroundColour(wxColour("#FEFFFF")); // ORCA match sidebar background color

    // Tabbook binds its direct page-selection handler in its constructor. Binding after it makes this
    // handler run first; handling the request here routes it through the calibration session boundary and
    // still ends in the normal SetSelection/page-changed path. Placement, page lifetime and polling are
    // unchanged.
    m_tabpanel->Bind(wxCUSTOMEVT_TABBOOK_SEL_CHANGED, &CalibrationPanel::on_calibration_page_requested, this);

    // The printer-connected wizards are persistent panel pages. The registry names and orders them,
    // and each entry's printer facet builds its page. The registry is snapshotted here; later hosted
    // registrations are reconciled into snapshot order by refresh_hosted_pages(), and removals leave
    // existing pages intact.
    const std::vector<CalibrationEntryHandle> hosted_entries = calibration_registry().hosted_pages();
    m_hosted_pages.reserve(hosted_entries.size());
    for (const CalibrationEntryHandle& entry : hosted_entries) {
        if (entry == nullptr)
            continue;
        const auto printer_calibration = entry->printer_calibration();
        if (printer_calibration == nullptr)
            continue;
        HostedCalibrationPage* page = printer_calibration->create_page(m_tabpanel);
        wxASSERT(page != nullptr);
        if (page != nullptr)
            m_hosted_pages.push_back({entry, page});
    }

    for (size_t i = 0; i < m_hosted_pages.size(); ++i) {
        const HostedPage& hosted = m_hosted_pages[i];
        m_tabpanel->AddPage(hosted.page, calibration_panel_label(*hosted.entry), i == 0);
    }

    for (const HostedPage& hosted : m_hosted_pages)
        add_build_steps_of(*hosted.page);

    // The wizard switched to is refreshed at once. It learns the selected printer only from a
    // refresh, and the timer refreshes only the wizard shown, so until the next tick it would have no
    // printer, and a calibration started in that time would be dropped. Bound once every page is
    // added and its build steps queued, so the first page's selection finds the panel unbuilt.
    m_tabpanel->Bind(wxEVT_BOOKCTRL_PAGE_CHANGED, [this](wxBookCtrlEvent& e) {
        update_all();
        e.Skip();
    }, m_tabpanel->GetId());

    // ORCA use standard paddings and keep arrow icon for consistent look between sidebars
    //for (size_t i = 0; i < m_hosted_pages.size(); i++)
    //    m_tabpanel->SetPageImage(i, "");

    //auto padding_size = m_tabpanel->GetBtnsListCtrl()->GetPaddingSize(0);
    //m_tabpanel->GetBtnsListCtrl()->SetPaddingSize({ FromDIP(15), padding_size.y });
}

bool CalibrationPanel::select_hosted_page_index(int index)
{
    if (m_reconciling_hosted_pages || m_tabpanel == nullptr || index < 0 ||
        index >= int(m_hosted_pages.size()) || m_hosted_pages[index].retired ||
        m_tabpanel->GetPage(size_t(index)) != m_hosted_pages[index].page)
        return false;
    m_tabpanel->SetSelection(size_t(index));
    return true;
}

void CalibrationPanel::on_calibration_page_requested(wxCommandEvent& event)
{
    if (m_reconciling_hosted_pages)
        return;
    const int index = event.GetId();
    if (index < 0 || index >= int(m_hosted_pages.size()) || m_hosted_pages[index].retired ||
        m_tabpanel->GetPage(size_t(index)) != m_hosted_pages[index].page ||
        m_hosted_pages[index].entry == nullptr || m_hosted_pages[index].entry->printer_calibration() == nullptr)
        return;

    const CalibrationEntryHandle requested = m_hosted_pages[index].entry;
    CalibrationSessionHost       host;
    host.activate_page = [this, index, requested](const CalibrationSession& session) {
        if (session.entry != requested)
            return false;
        return select_hosted_page_index(index);
    };
    if (!activate_calibration_session(std::string(requested->id()), host))
        return;
}

bool CalibrationPanel::activate_hosted_page(const CalibrationSession& session)
{
    if (m_reconciling_hosted_pages || session.entry == nullptr ||
        session.entry->printer_calibration() == nullptr || m_tabpanel == nullptr)
        return false;

    for (size_t i = 0; i < m_hosted_pages.size(); ++i) {
        if (!m_hosted_pages[i].retired && m_hosted_pages[i].entry == session.entry)
            return select_hosted_page_index(int(i));
    }
    return false;
}

bool CalibrationPanel::select_hosted_page(HostedCalibrationPage* page)
{
    if (page == nullptr)
        return false;
    for (size_t i = 0; i < m_hosted_pages.size(); ++i) {
        if (!m_hosted_pages[i].retired && m_hosted_pages[i].page == page)
            return select_hosted_page_index(int(i));
    }
    return false;
}

HostedCalibrationPage* CalibrationPanel::find_active_hosted_page(int token) const
{
    for (const HostedPage& hosted : m_hosted_pages) {
        if (hosted.retired || hosted.page == nullptr || hosted.entry == nullptr)
            continue;
        if (hosted.page->job_target_id() != token)
            continue;
        if (calibration_registry().find(hosted.entry->id()) != hosted.entry)
            continue;
        return hosted.page;
    }
    return nullptr;
}

void CalibrationPanel::on_registry_changed()
{
    if (IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(this) || wxGetApp().is_closing())
        return;
    retire_stale_hosted_pages();
    schedule_hosted_pages_refresh();
}

void CalibrationPanel::retire_stale_hosted_pages()
{
    const std::vector<CalibrationEntryHandle> hosted_entries = calibration_registry().hosted_pages();
    for (HostedPage& hosted : m_hosted_pages) {
        if (hosted.retired || hosted.entry == nullptr || hosted.page == nullptr)
            continue;
        if (std::find(hosted_entries.begin(), hosted_entries.end(), hosted.entry) == hosted_entries.end()) {
            hosted.page->retire();
            hosted.retired = true;
        }
    }
}

void CalibrationPanel::schedule_hosted_pages_refresh()
{
    if (m_hosted_refresh_pending)
        return;
    if (IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(this) || wxGetApp().is_closing())
        return;
    m_hosted_refresh_pending = true;
    if (m_hosted_refresh_running)
        return;

    // Wait for the original panel's staged build to finish; do not retry from CallAfter.
    wxWeakRef<CalibrationPanel> self(this);
    CalibrationPanel::when_built([self](CalibrationPanel&) {
        if (CalibrationPanel* panel = self.get()) {
            if (!panel->IsBeingDeleted() && !wxGetApp().IsScheduledForDestruction(panel) &&
                !wxGetApp().is_closing())
                panel->post_hosted_pages_refresh();
            else
                panel->m_hosted_refresh_pending = false;
        }
    });
}

void CalibrationPanel::post_hosted_pages_refresh()
{
    if (!m_hosted_refresh_pending || m_hosted_refresh_running)
        return;
    if (IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(this) || wxGetApp().is_closing()) {
        m_hosted_refresh_pending = false;
        return;
    }
    wxCommandEvent event(EVT_HOSTED_CALIBRATION_REFRESH);
    event.SetEventObject(this);
    wxPostEvent(this, event);
}

void CalibrationPanel::on_hosted_pages_refresh(wxCommandEvent&)
{
    if (m_hosted_refresh_running || !m_hosted_refresh_pending)
        return;
    m_hosted_refresh_pending = false;
    if (IsBeingDeleted() || wxGetApp().IsScheduledForDestruction(this) || wxGetApp().is_closing())
        return;
    if (!built() || m_tabpanel == nullptr)
        return;

    m_hosted_refresh_running = true;
    refresh_hosted_pages();
    m_hosted_refresh_running = false;
    if (m_hosted_refresh_pending)
        post_hosted_pages_refresh();
}

void CalibrationPanel::refresh_hosted_pages()
{
    // Tabbook RemovePage/AddPage can emit synchronous selection events while the Tabbook and
    // m_hosted_pages are briefly out of step; suppress selection handling until both are consistent.
    struct ReconcileGuard
    {
        bool& flag;
        explicit ReconcileGuard(bool& value) : flag(value) { flag = true; }
        ~ReconcileGuard() { flag = false; }
    } reconcile_guard(m_reconciling_hosted_pages);

    const std::vector<CalibrationEntryHandle> hosted_entries = calibration_registry().hosted_pages();
    const int selected_index = m_tabpanel->GetSelection();
    HostedCalibrationPage* selected_page = nullptr;
    if (selected_index >= 0 && selected_index < int(m_hosted_pages.size()))
        selected_page = m_hosted_pages[selected_index].page;

    // Retire detached or failed pages, hide them and retain their pointer + shared entry until panel
    // destruction; never Destroy them here.
    const auto retain_retired_page = [this](HostedPage hosted) {
        if (hosted.page != nullptr) {
            if (!hosted.retired)
                hosted.page->retire();
            hosted.retired = true;
            hosted.page->Hide();
        }
        hosted.needs_device_connection = false;
        m_retired_hosted_pages.push_back(std::move(hosted));
    };

    // Reconcile removals by registration handle identity. Detach obsolete pages from the Tabbook in
    // lockstep with m_hosted_pages. A page retired by an earlier change is always removed and
    // recreated if its handle is registered again (e.g. a replacement was installed and then removed
    // before this deferred refresh ran).
    bool removed_any = false;
    for (size_t i = 0; i < m_hosted_pages.size();) {
        const HostedPage& hosted = m_hosted_pages[i];
        const bool still_registered = !hosted.retired && hosted.entry != nullptr &&
            std::find(hosted_entries.begin(), hosted_entries.end(), hosted.entry) != hosted_entries.end();
        if (still_registered) {
            ++i;
            continue;
        }
        if (!m_tabpanel->RemovePage(i)) {
            wxASSERT(false);
            ++i;
            continue;
        }
        HostedPage retired = std::move(m_hosted_pages[i]);
        m_hosted_pages.erase(m_hosted_pages.begin() + i);
        retain_retired_page(std::move(retired));
        removed_any = true;
    }

    if (removed_any && selected_page != nullptr) {
        const auto selected_it = std::find_if(m_hosted_pages.begin(), m_hosted_pages.end(),
            [selected_page](const HostedPage& hosted) { return hosted.page == selected_page; });
        if (selected_it != m_hosted_pages.end()) {
            m_tabpanel->ChangeSelection(size_t(selected_it - m_hosted_pages.begin()));
        } else if (!m_hosted_pages.empty()) {
            const int fallback = std::min(std::max(selected_index, 0), int(m_hosted_pages.size()) - 1);
            m_tabpanel->ChangeSelection(size_t(fallback));
        }
    }

    HostedCalibrationPage* selected_after_removal = nullptr;
    if (const int selection = m_tabpanel->GetSelection();
        selection >= 0 && selection < int(m_hosted_pages.size()))
        selected_after_removal = m_hosted_pages[selection].page;

    for (size_t entry_index = 0; entry_index < hosted_entries.size(); ++entry_index) {
        const CalibrationEntryHandle& entry = hosted_entries[entry_index];
        if (entry == nullptr)
            continue;
        const auto printer_calibration = entry->printer_calibration();
        if (printer_calibration == nullptr)
            continue;

        // Match new entries by registration handle; a re-registered ID is a new handle/page.
        const auto existing = std::find_if(m_hosted_pages.begin(), m_hosted_pages.end(),
            [&entry](const HostedPage& hosted) { return hosted.entry == entry; });
        if (existing != m_hosted_pages.end())
            continue;

        // A reentrant registry mutation may have removed or replaced the snapshot handle.
        if (calibration_registry().find(entry->id()) != entry)
            continue;

        HostedCalibrationPage* page = printer_calibration->create_page(m_tabpanel);
        wxASSERT(page != nullptr);
        if (page == nullptr)
            continue;
        PendingHostedPage pending(page);
        page->Hide();
        while (!page->built())
            page->build_step();
        if (calibration_registry().find(entry->id()) != entry) {
            retain_retired_page({entry, pending.release(), false});
            continue;
        }

        // Place the new page at its snapshot position among the surviving pages so the tab order
        // follows the registry's registration-group order.
        size_t insert_index = m_hosted_pages.size();
        for (size_t i = 0; i < m_hosted_pages.size(); ++i) {
            const auto position = std::find(hosted_entries.begin(), hosted_entries.end(), m_hosted_pages[i].entry);
            if (position != hosted_entries.end() && size_t(position - hosted_entries.begin()) > entry_index) {
                insert_index = i;
                break;
            }
        }

        apply_dark_ui_to_lazy_panel(pending.get());
        if (!m_tabpanel->InsertPage(insert_index, pending.get(), calibration_panel_label(*entry), false)) {
            retain_retired_page({entry, pending.release(), false});
            continue;
        }
        HostedCalibrationPage* added = pending.release();
        m_hosted_pages.insert(m_hosted_pages.begin() + static_cast<std::ptrdiff_t>(insert_index), {entry, added, true});
        initialize_hosted_page(m_hosted_pages[insert_index]);
    }

    if (selected_after_removal != nullptr) {
        const auto selected_it = std::find_if(m_hosted_pages.begin(), m_hosted_pages.end(),
            [selected_after_removal](const HostedPage& hosted) { return hosted.page == selected_after_removal; });
        if (selected_it != m_hosted_pages.end()) {
            const size_t selected_position = size_t(selected_it - m_hosted_pages.begin());
            if (m_tabpanel->GetSelection() != int(selected_position))
                m_tabpanel->ChangeSelection(selected_position);
        }
    }
}

MachineObject* CalibrationPanel::ready_selected_machine()
{
    DeviceManager* dev = wxGetApp().getDeviceManager();
    MachineObject* selected = dev != nullptr ? dev->get_selected_machine() : nullptr;
    if (selected == nullptr || dev->get_my_machine(selected->get_dev_id()) == nullptr ||
        !selected->is_info_ready() || !selected->is_connected())
        return nullptr;
    return selected;
}

void CalibrationPanel::initialize_hosted_page(HostedPage& hosted)
{
    if (hosted.retired || hosted.page == nullptr || !hosted.needs_device_connection)
        return;
    MachineObject* selected = ready_selected_machine();
    // If existing pages have not yet received this device, the normal connection transition in
    // update_all() initializes all pages, including this one.
    if (selected == nullptr || selected != last_obj)
        return;
    hosted.page->on_device_connected(selected);
    hosted.needs_device_connection = false;
}

void CalibrationPanel::init_timer()
{
    m_refresh_timer = new wxTimer();
    m_refresh_timer->SetOwner(this);
    m_refresh_timer->Start(REFRESH_INTERVAL);
    wxPostEvent(this, wxCommandEvent(wxEVT_TIMER));
}

void CalibrationPanel::on_timer(wxTimerEvent& event) {
    update_all();
}

void CalibrationPanel::update_print_error_info(int code, std::string msg, std::string extra) {
    // update current wizard only
    int curr_selected = m_tabpanel->GetSelection();
    if (curr_selected >= 0 && curr_selected < int(m_hosted_pages.size())) {
        HostedPage& hosted = m_hosted_pages[curr_selected];
        if (!hosted.retired && hosted.page)
            hosted.page->update_print_error_info(code, msg, extra);
    }
}

void CalibrationPanel::update_all() {
    // Every wizard's pages exist once the last build step has run.
    if (!built()) return;

    NetworkAgent* m_agent = wxGetApp().getAgent();
    Slic3r::DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
    if (!dev) return;
    obj = dev->get_selected_machine();

    // check valid machine
    if (obj && dev->get_my_machine(obj->get_dev_id()) == nullptr) {
        dev->set_selected_machine("");
        if (m_agent) m_agent->set_user_selected_machine("");
        show_status((int) MONITOR_NO_PRINTER);
        return;
    }

    // update current wizard only
    int curr_selected = m_tabpanel->GetSelection();

    if (curr_selected >= 0 && curr_selected < int(m_hosted_pages.size())) {
        HostedPage& hosted = m_hosted_pages[curr_selected];
        if (!hosted.retired && hosted.page)
            hosted.page->update(obj);
    }

    if (obj) {
        if (last_obj != obj && obj->is_info_ready()) {
            for (HostedPage& hosted : m_hosted_pages) {
                if (!hosted.retired && hosted.page && !hosted.needs_device_connection)
                    hosted.page->on_device_connected(obj);
            }
            last_obj = obj;
        }
    }

    // Newly added pages wait for the currently selected ready printer even when last_obj still names
    // it after a deselect/reselect, without reconnecting existing pages.
    if (MachineObject* selected = ready_selected_machine()) {
        for (HostedPage& hosted : m_hosted_pages) {
            if (!hosted.retired && hosted.page != nullptr && hosted.needs_device_connection) {
                hosted.page->on_device_connected(selected);
                hosted.needs_device_connection = false;
            }
        }
    }

    if (obj && obj->connection_type() != last_conn_type) {
        last_conn_type = obj->connection_type();
    }

    m_side_tools->update_status(obj);

    if (!obj) {
        show_status((int)MONITOR_NO_PRINTER);
        return;
    }

    if (obj->is_connecting()) {
        show_status(MONITOR_CONNECTING);
        return;
    }
    else if (!obj->is_connected()) {
        int server_status = 0;
        // only disconnected server in cloud mode
        if (obj->connection_type() != "lan") {
            if (m_agent) {
                server_status = m_agent->is_server_connected(wxGetApp().get_printer_cloud_provider()) ? 0 : (int)MONITOR_DISCONNECTED_SERVER;
            }
        }
        show_status((int)MONITOR_DISCONNECTED + server_status);
        return;
    }

    show_status(MONITOR_NORMAL);
}

void CalibrationPanel::show_status(int status)
{
    if (!built()) return;
    if (last_status == status)return;
    last_status = status;

    BOOST_LOG_TRIVIAL(info) << "monitor: show_status = " << status;


    Freeze();
    // update panels
    if (m_side_tools) { m_side_tools->show_status(status); };

    if ((status & (int)MonitorStatus::MONITOR_NO_PRINTER) != 0) {
        set_default();
        m_tabpanel->Layout();
    }
    else if (((status & (int)MonitorStatus::MONITOR_NORMAL) != 0)
        || ((status & (int)MonitorStatus::MONITOR_DISCONNECTED) != 0)
        || ((status & (int)MonitorStatus::MONITOR_DISCONNECTED_SERVER) != 0)
        || ((status & (int)MonitorStatus::MONITOR_CONNECTING) != 0))
    {

        if (((status & (int)MonitorStatus::MONITOR_DISCONNECTED) != 0)
            || ((status & (int)MonitorStatus::MONITOR_DISCONNECTED_SERVER) != 0)
            || ((status & (int)MonitorStatus::MONITOR_CONNECTING) != 0))
        {
            set_default();
        }
        m_tabpanel->Layout();
    }
    Layout();
    Thaw();
}

bool CalibrationPanel::Show(bool show) {
    if (show) {
        m_refresh_timer->Stop();
        m_refresh_timer->SetOwner(this);
        m_refresh_timer->Start(REFRESH_INTERVAL);
        wxPostEvent(this, wxCommandEvent(wxEVT_TIMER));

        DeviceManager* dev = Slic3r::GUI::wxGetApp().getDeviceManager();
        if (dev) {
            //set a default machine when obj is null
            obj = dev->get_selected_machine();
            if (obj == nullptr) {
                dev->load_last_machine();
            }
            else {
                obj->reset_update_time();
            }
        }

    }
    else {
        m_refresh_timer->Stop();
    }
    return wxPanel::Show(show);
}

void CalibrationPanel::on_printer_clicked(wxMouseEvent& event)
{
    if (m_mobjectlist_popup.CloseOnToggle())
        return;
    auto mouse_pos = ClientToScreen(event.GetPosition());
    wxPoint rect = m_side_tools->ClientToScreen(wxPoint(0, 0));

    if (!m_side_tools->is_in_interval()) {
        wxPoint pos = m_side_tools->ClientToScreen(wxPoint(0, 0));
        pos.y += m_side_tools->GetRect().height;
        m_mobjectlist_popup.Move(pos);

#ifdef __linux__
        m_mobjectlist_popup.SetSize(wxSize(m_side_tools->GetSize().x, -1));
        m_mobjectlist_popup.SetMaxSize(wxSize(m_side_tools->GetSize().x, -1));
        m_mobjectlist_popup.SetMinSize(wxSize(m_side_tools->GetSize().x, -1));
#endif

        m_mobjectlist_popup.Popup();
    }
}

void CalibrationPanel::set_default()
{
    obj = nullptr;
    last_conn_type = "undefined";
}

void CalibrationPanel::msw_rescale()
{
    for (const HostedPage& hosted : m_hosted_pages) {
        if (!hosted.retired && hosted.page)
            hosted.page->msw_rescale();
    }
}

void CalibrationPanel::on_sys_color_changed()
{
    for (const HostedPage& hosted : m_hosted_pages) {
        if (!hosted.retired && hosted.page)
            hosted.page->on_sys_color_changed();
    }
}

CalibrationPanel::~CalibrationPanel() {
    m_registry_subscription = CalibrationSubscription{};
    m_side_tools->get_panel()->Disconnect(wxEVT_LEFT_DOWN, wxMouseEventHandler(CalibrationPanel::on_printer_clicked), NULL, this);
    if (m_refresh_timer)
        m_refresh_timer->Stop();
    delete m_refresh_timer;
}

}}
