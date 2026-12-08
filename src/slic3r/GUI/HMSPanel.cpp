#include "HMS.hpp"
#include "HMSPanel.hpp"
#include "IPrinterAgent.hpp"
#include "format.hpp"
#include "slic3r/GUI/DeviceCore/DevHMS.h"
#include "slic3r/Utils/NetworkAgentFactory.hpp"
#include <boost/log/trivial.hpp>
#include <cstddef>
#include <slic3r/GUI/Widgets/SideTools.hpp>
#include <slic3r/GUI/Widgets/Label.hpp>
#include <vector>
#include <wx/event.h>
#include <string>
#include <wx/panel.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/utils.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include <wx/scrolwin.h>
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "Monitor.hpp"
#include "DeviceErrorDialog.hpp"
#include <utility>

class wxWindow;

namespace Slic3r {
namespace GUI {

#define HMS_NOTIFY_ITEM_TEXT_SIZE wxSize(FromDIP(730), -1)
#define HMS_NOTIFY_ITEM_SIZE wxSize(-1, FromDIP(80))

wxDEFINE_EVENT(EVT_ALREADY_READ_HMS, wxCommandEvent);

HMSNotifyItem::HMSNotifyItem(const std::string& dev_id, wxWindow *parent, const DevHMSItem& item,
                             const wxString& text, const std::string& wiki_url, size_t index)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL)
    , m_hms_item(item)
    , dev_id(dev_id)
    , long_error_code(item.get_long_error_code())
    , m_url(wiki_url)
{
    init_bitmaps();

    this->SetBackgroundColour(*wxWHITE);

    auto main_sizer = new wxBoxSizer(wxVERTICAL);

    m_panel_hms = new wxPanel(this, wxID_ANY, wxDefaultPosition, HMS_NOTIFY_ITEM_SIZE, wxTAB_TRAVERSAL);
    m_panel_hms->SetBackgroundColour(*wxWHITE);
    auto m_panel_sizer = new wxBoxSizer(wxVERTICAL);

    auto m_panel_sizer_inner = new wxBoxSizer(wxHORIZONTAL);

    m_bitmap_notify = new wxStaticBitmap(m_panel_hms, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxDefaultSize, 0);
    m_bitmap_notify->SetBitmap(get_notify_bitmap());

    m_hms_content = new wxStaticText(m_panel_hms, wxID_ANY, "", wxDefaultPosition, wxDefaultSize);
    m_hms_content->SetForegroundColour(*wxBLACK);
    m_hms_content->SetSize(HMS_NOTIFY_ITEM_TEXT_SIZE);
    m_hms_content->SetMinSize(HMS_NOTIFY_ITEM_TEXT_SIZE);
    m_hms_content->SetLabelText(text);
    m_hms_content->Wrap(HMS_NOTIFY_ITEM_TEXT_SIZE.GetX());

    m_bitmap_arrow = new wxStaticBitmap(m_panel_hms, wxID_ANY, wxNullBitmap, wxDefaultPosition, wxDefaultSize, 0);
    if (!m_url.empty())
        m_bitmap_arrow->SetBitmap(m_img_arrow);

    m_panel_sizer_inner->Add(m_bitmap_notify, 0, wxALIGN_CENTER_VERTICAL, 0);
    m_panel_sizer_inner->AddSpacer(FromDIP(8));
    m_panel_sizer_inner->Add(m_hms_content, 0, wxALIGN_CENTER_VERTICAL, 0);
    m_panel_sizer_inner->AddStretchSpacer();
    m_panel_sizer_inner->Add(m_bitmap_arrow, 0, wxALIGN_CENTER_VERTICAL, 0);

    m_panel_sizer->Add(m_panel_sizer_inner, 1, wxEXPAND | wxALL, FromDIP(20));

    m_staticline = new wxPanel(m_panel_hms, wxID_DELETE, wxDefaultPosition, wxSize(-1, FromDIP(1)));
    m_staticline->SetBackgroundColour(wxColour(238, 238, 238));

    m_panel_sizer->Add(m_staticline, 0, wxLEFT | wxRIGHT | wxEXPAND, FromDIP(20));

    m_panel_hms->SetSizer(m_panel_sizer);
    m_panel_hms->Layout();
    m_panel_sizer->Fit(m_panel_hms);

    main_sizer->Add(m_panel_hms, 0, wxEXPAND, 0);

    this->SetSizer(main_sizer);
    this->Layout();

#ifdef __linux__
    m_panel_hms->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) {
        e.Skip();
        if (!m_url.empty()) {
            auto font = m_hms_content->GetFont();
            font.SetUnderlined(true);
            m_hms_content->SetFont(font);
            Layout();
            SetCursor(wxCURSOR_HAND);
        }
        });
    m_panel_hms->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) {
        e.Skip();
        if (!m_url.empty()) {
            auto font = m_hms_content->GetFont();
            font.SetUnderlined(false);
            m_hms_content->SetFont(font);
            Layout();
            SetCursor(wxCURSOR_ARROW);
        }
        });
    m_panel_hms->Bind(wxEVT_LEFT_UP, [this, index](wxMouseEvent& e) {
        wxCommandEvent evt(EVT_ALREADY_READ_HMS);
        evt.SetInt(static_cast<int>(index));
        if (MonitorPanel* monitor = MonitorPanel::if_built()) wxPostEvent(monitor, evt);
        if (!m_url.empty()) wxLaunchDefaultBrowser(m_url);
        });
    m_hms_content->Bind(wxEVT_LEFT_UP, [this, index](wxMouseEvent& e) {
        wxCommandEvent evt(EVT_ALREADY_READ_HMS);
        evt.SetInt(static_cast<int>(index));
        if (MonitorPanel* monitor = MonitorPanel::if_built()) wxPostEvent(monitor, evt);
        if (!m_url.empty()) wxLaunchDefaultBrowser(m_url);
        });
#else
    m_hms_content->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) {
        e.Skip();
        if (!m_url.empty()) {
            auto font = m_hms_content->GetFont();
            font.SetUnderlined(true);
            m_hms_content->SetFont(font);
            Layout();
            SetCursor(wxCURSOR_HAND);
        }
        });
    m_hms_content->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) {
        e.Skip();
        if (!m_url.empty()) {
            auto font = m_hms_content->GetFont();
            font.SetUnderlined(false);
            m_hms_content->SetFont(font);
            Layout();
            SetCursor(wxCURSOR_ARROW);
        }
        });
    m_hms_content->Bind(wxEVT_LEFT_UP, [this, index](wxMouseEvent& e) {
            wxCommandEvent evt(EVT_ALREADY_READ_HMS);
            evt.SetInt(static_cast<int>(index));
            if (MonitorPanel* monitor = MonitorPanel::if_built())
                wxPostEvent(monitor, evt);

            if (!m_url.empty()) wxLaunchDefaultBrowser(m_url);
        });
#endif

    wxGetApp().UpdateDarkUIWin(this);
}
HMSNotifyItem ::~HMSNotifyItem() {
    ;
}

void HMSNotifyItem::init_bitmaps() {
    m_img_notify_lv1 = create_scaled_bitmap("hms_notify_lv1", nullptr, 18);
    m_img_notify_lv2 = create_scaled_bitmap("hms_notify_lv2", nullptr, 18);
    m_img_notify_lv3 = create_scaled_bitmap("hms_notify_lv3", nullptr, 18);
    m_img_arrow      = create_scaled_bitmap("hms_arrow", nullptr, 14);
}

wxBitmap & HMSNotifyItem::get_notify_bitmap()
{
    switch (m_hms_item.get_level()) {
        case (HMS_FATAL):
            return m_img_notify_lv1;
            break;
        case (HMS_SERIOUS):
            return m_img_notify_lv2;
            break;
        case (HMS_COMMON):
            return m_img_notify_lv3;
            break;
        case (HMS_INFO):
            //return m_img_notify_lv4;
            break;
        default: break;
    }
    return wxNullBitmap;
}

HMSPanel::HMSPanel(wxWindow *parent, wxWindowID id, const wxPoint &pos, const wxSize &size, long style)
    :wxPanel(parent, id, pos, size, style)
{
    this->SetBackgroundColour(wxColour(238, 238, 238));

    auto m_main_sizer = new wxBoxSizer(wxVERTICAL);

    m_scrolledWindow = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL);
    m_scrolledWindow->SetBackgroundColour(*wxWHITE);
    m_scrolledWindow->SetScrollRate(5, FromDIP(20));

    m_top_sizer = new wxBoxSizer(wxVERTICAL);

    m_top_sizer->AddSpacer(FromDIP(30));

    m_scrolledWindow->SetSizerAndFit(m_top_sizer);

    m_main_sizer->Add(m_scrolledWindow, 1, wxEXPAND, 0);

    this->SetSizerAndFit(m_main_sizer);

    Layout();

    wxGetApp().UpdateDarkUIWin(this);
}

HMSPanel::~HMSPanel() {
    ;
}

void HMSPanel::append_hms_panel(const ErrorLookupContext& context, const DevHMSItem& item, size_t index) {
    HMSQuery* query = wxGetApp().get_hms_query();
    if (!query) {
        BOOST_LOG_TRIVIAL(info) << "hms: query is unavailable";
        return;
    }

    const PrinterErrorInfo info =
        query->lookup_error(context, PrinterErrorKind::hms, item.get_long_error_code(), item.get_raw_error_code());

    wxString msg;
    if (info.message.has_value()) {
        // A present but empty message is a deliberate suppression, as in the legacy
        // Bambu intros. Do not replace it with the unknown-code text.
        if (info.message->empty()) {
            BOOST_LOG_TRIVIAL(info) << "hms: suppressing empty message for " << item.get_raw_error_code();
            return;
        }
        msg = from_u8(*info.message);
    } else {
        msg = format_wxstr(_L("Unknown HMS error: %1%"), item.get_raw_error_code());
    }

    if (!item.get_message().empty()) {
        msg += "\n";
        msg += from_u8(item.get_message());
    }

    HMSNotifyItem* notify_item =
        new HMSNotifyItem(context.dev_id, m_scrolledWindow, item, msg, info.wiki_url.value_or(std::string()), index);
    m_top_sizer->Add(notify_item, 0, wxALIGN_CENTER_HORIZONTAL);
}

void HMSPanel::delete_hms_panels() {
    m_scrolledWindow->DestroyChildren();
}

void HMSPanel::clear_hms_tag()
{
    temp_hms_list.clear();
    malformed_hms = false;
    needs_update = true;
}

bool HMSPanel::is_stale(const MachineObject *obj)
{
    return obj && obj->printer_agent_id == ORCA_PRINTER_AGENT_ID && obj->GetHMS()->IsStale();
}

void HMSPanel::update(MachineObject *obj)
{
    if (obj) {
        this->Freeze();
        delete_hms_panels();
        const auto& current = obj->GetHMS()->GetHMSItems();
        std::vector<bool> matched(temp_hms_list.size(), false);
        std::vector<DevHMSItem> updated;
        for (auto item : current) {
            for (size_t i = 0; i < temp_hms_list.size(); ++i) {
                const auto& old = temp_hms_list[i];
                if (!matched[i] && old.get_attr() == item.get_attr() && old.get_code() == item.get_code() &&
                    old.get_message() == item.get_message()) {
                    matched[i] = true;
                    if (old.has_read()) item.set_read();
                    break;
                }
            }
            updated.push_back(item);
        }
        temp_hms_list = std::move(updated);
        malformed_hms = obj->GetHMS()->HasMalformedHMS();
        stale_hms = is_stale(obj);
        needs_update = false;
        if (stale_hms) {
            auto* waiting = new Label(m_scrolledWindow, _L("Waiting for printer health information."), LB_AUTO_WRAP);
            m_top_sizer->Add(waiting, 0, wxALL | wxEXPAND, FromDIP(20));
        } else {
            const ErrorLookupContext context = HMSQuery::context_for(obj);
            for (size_t i = 0; i < temp_hms_list.size(); ++i)
                append_hms_panel(context, temp_hms_list[i], i);
            if (malformed_hms) {
                auto* warning = new wxStaticText(m_scrolledWindow, wxID_ANY, _L("Unknown HMS error: malformed data."));
                m_top_sizer->Add(warning, 0, wxALL | wxALIGN_CENTER_HORIZONTAL, FromDIP(20));
            }
        }

        Layout();
        m_scrolledWindow->FitInside();
        this->Thaw();
    } else {
        delete_hms_panels();
        Layout();
    }
}

void HMSPanel::show_status(int status)
{
    if (last_status == status) return;
    last_status = status;

    if (((status & (int)MonitorStatus::MONITOR_DISCONNECTED) != 0)
        || ((status & (int)MonitorStatus::MONITOR_DISCONNECTED_SERVER) != 0)
        || ((status & (int)MonitorStatus::MONITOR_CONNECTING) != 0)
        || ((status & (int)MonitorStatus::MONITOR_NO_PRINTER) != 0)
        ) {
        delete_hms_panels();
        needs_update = true;
        Layout();
    }
}

bool HMSPanel::Show(bool show)
{
    return wxPanel::Show(show);
}

}}
