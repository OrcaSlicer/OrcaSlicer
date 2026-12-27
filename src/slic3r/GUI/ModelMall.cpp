#include "ModelMall.hpp"
#include "GUI_App.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/Utils/CloudProvider.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DownloaderFileGet.hpp"
#include <wx/chartype.h>
#include <boost/log/trivial.hpp>

#ifdef __linux__
#include <wx/webview.h>
#include <webkit2/webkit2.h>
#endif
#include <wx/filedlg.h>
#include <boost/filesystem/path.hpp>
#include <boost/regex.hpp>
#include <string>

#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/intl.h>
#include <wx/gdicmn.h>
#include <wx/toplevel.h>
#include <wx/dialog.h>
#include <wx/panel.h>
#include <wx/string.h>
#include <wx/anybutton.h>
#include <wx/event.h>
#include "slic3r/GUI/Widgets/WebView.hpp"
#include <wx/log.h>
#include <wx/webview.h>
#include <nlohmann/json.hpp>
#include <exception>
#include <wx/wx.h>
#include <wx/sizer.h>
#include <wx/statbox.h>
#include "wx/evtloop.h"

#include "MainFrame.hpp"
#include "Plater.hpp"

using json = nlohmann::json;

namespace Slic3r::GUI { class Plater; }

namespace Slic3r {
namespace GUI {
    ModelMallDialog::ModelMallDialog(Plater* plater /*= nullptr*/, const std::string& provider)
        : DPIFrame(nullptr, wxID_ANY,
                   provider == Slic3r::SNAPMAKER_CLOUD_PROVIDER ? _L("Snapmaker Space")
                       : provider == Slic3r::BBL_CLOUD_PROVIDER ? _L("MakerWorld")
                                                                : _L("3D Models"),
                   wxDefaultPosition, wxDefaultSize, wxCLOSE_BOX|wxDEFAULT_DIALOG_STYLE|wxMAXIMIZE_BOX|wxMINIMIZE_BOX|wxRESIZE_BORDER)
        , m_provider(provider)
    {
        SetSize(MODEL_MALL_PAGE_SIZE);
        SetMinSize(wxSize(MODEL_MALL_PAGE_SIZE.x / 4, MODEL_MALL_PAGE_SIZE.y / 4));

        wxBoxSizer* m_sizer_main = new wxBoxSizer(wxVERTICAL);

        auto m_line_top = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
        m_line_top->SetBackgroundColour(wxColour(166, 169, 170));
        m_sizer_main->Add(m_line_top, 0, wxEXPAND, 0);

        m_web_control_panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, MODEL_MALL_PAGE_CONTROL_SIZE, wxTAB_TRAVERSAL);
        m_web_control_panel->SetBackgroundColour(*wxWHITE);
        m_web_control_panel->SetSize(MODEL_MALL_PAGE_CONTROL_SIZE);


        wxBoxSizer* m_sizer_web_control = new wxBoxSizer(wxHORIZONTAL);

        auto m_control_back = new ScalableButton(m_web_control_panel, wxID_ANY, "mall_control_back", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, true);
        m_control_back->SetBackgroundColour(*wxWHITE);
        m_control_back->SetSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_back->SetMinSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_back->SetMaxSize(wxSize(FromDIP(25), FromDIP(30)));

        m_control_back->Bind(wxEVT_LEFT_DOWN, &ModelMallDialog::on_back, this);
        m_control_back->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_HAND));});
        m_control_back->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_ARROW));});


        auto m_control_forward = new ScalableButton(m_web_control_panel, wxID_ANY, "mall_control_forward", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, true);
        m_control_forward->SetBackgroundColour(*wxWHITE);
        m_control_forward->SetSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_forward->SetMinSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_forward->SetMaxSize(wxSize(FromDIP(25), FromDIP(30)));

        m_control_forward->Bind(wxEVT_LEFT_DOWN, &ModelMallDialog::on_forward, this);
        m_control_forward->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_HAND)); });
        m_control_forward->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_ARROW)); });

        auto m_control_refresh = new ScalableButton(m_web_control_panel, wxID_ANY, "mall_control_refresh", wxEmptyString, wxDefaultSize, wxDefaultPosition, wxBU_EXACTFIT | wxNO_BORDER, true);
        m_control_refresh->SetBackgroundColour(*wxWHITE);
        m_control_refresh->SetSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_refresh->SetMinSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_refresh->SetMaxSize(wxSize(FromDIP(25), FromDIP(30)));
        m_control_refresh->Bind(wxEVT_LEFT_DOWN, &ModelMallDialog::on_refresh, this);
        m_control_refresh->Bind(wxEVT_ENTER_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_HAND)); });
        m_control_refresh->Bind(wxEVT_LEAVE_WINDOW, [this](auto& e) {SetCursor(wxCursor(wxCURSOR_ARROW)); });

#ifdef __APPLE__
        // FIXME: maybe should be using GUI::shortkey_ctrl_prefix() or equivalent?
        m_control_back->SetToolTip(_L("Click to return") + "(" + u8"\u2318+" /* u8"⌘+" */ + _L("Left Arrow") + ")");
        m_control_forward->SetToolTip(_L("Click to continue") + "(" + u8"\u2318+"  /* u8"⌘+" */ + _L("Right Arrow") + ")");
#else
        // FIXME: maybe should be using GUI::shortkey_alt_prefix() or equivalent?
        m_control_back->SetToolTip(_L("Click to return") + "(" + _L("Alt+") + _L("Left Arrow") + ")");
        m_control_forward->SetToolTip(_L("Click to continue") + "(" + _L("Alt+") + _L("Right Arrow") + ")");
#endif

        m_control_refresh->SetToolTip(_L("Refresh"));
        /* auto m_textCtrl1 = new wxTextCtrl(m_web_control_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(600, 30), 0);
         auto m_button1 = new wxButton(m_web_control_panel, wxID_ANY, wxT("GO"), wxDefaultPosition, wxDefaultSize, 0);
         m_button1->Bind(wxEVT_BUTTON, [this,m_textCtrl1](auto& e) {
             go_to_url(m_textCtrl1->GetValue());
         });*/

        m_sizer_web_control->Add( m_control_back, 0, wxALIGN_CENTER | wxLEFT, FromDIP(26) );
        m_sizer_web_control->Add(m_control_forward, 0, wxALIGN_CENTER | wxLEFT, FromDIP(26));
        m_sizer_web_control->Add(m_control_refresh, 0, wxALIGN_CENTER | wxLEFT, FromDIP(26));
        //m_sizer_web_control->Add(m_button1, 0, wxALIGN_CENTER|wxLEFT, 5);
        //m_sizer_web_control->Add(m_textCtrl1, 0, wxALIGN_CENTER|wxLEFT, 5);

        m_web_control_panel->SetSizer(m_sizer_web_control);
        m_web_control_panel->Layout();
        m_sizer_web_control->Fit(m_web_control_panel);

        m_browser = WebView::CreateWebView(this, wxEmptyString);
        if (m_browser == nullptr) {
            wxLogError("Could not init m_browser");
            return;
        }

#ifdef __linux__
        // Integration branch: share the cloud pane's persistent cookie store so a Bambu Cloud
        // session made elsewhere in the app carries into the MakerWorld browser (and the mall
        // keeps its own login across restarts). Mirrors WebViewPanel::create_cloud_browser.
        if (m_provider == Slic3r::BBL_CLOUD_PROVIDER) {
            if (auto* wv = static_cast<WebKitWebView*>(m_browser->GetNativeBackend())) {
                const auto cookies_path = boost::filesystem::path(data_dir() + "/cache/cloud_cookies.db");
                auto*    cookie_manager = webkit_web_context_get_cookie_manager(webkit_web_view_get_context(wv));
                webkit_cookie_manager_set_persistent_storage(cookie_manager, cookies_path.c_str(),
                                                             WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
            }
        }
#endif

        m_browser->SetSize(MODEL_MALL_PAGE_WEB_SIZE);
        m_browser->SetMinSize(MODEL_MALL_PAGE_WEB_SIZE);
        m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &ModelMallDialog::OnScriptMessage, this, m_browser->GetId());

        if (m_provider == Slic3r::BBL_CLOUD_PROVIDER) {
            // MakerWorld model links are intercepted here and routed into Plater's import
            // pipeline (the same path Downloader uses for makerworld URLs opened externally).
            m_browser->Bind(wxEVT_WEBVIEW_NAVIGATING, &ModelMallDialog::on_navigating, this, m_browser->GetId());
        }

        m_sizer_main->Add(m_web_control_panel, 0, wxEXPAND, 0);
        m_sizer_main->Add(m_browser, 1, wxEXPAND, 0);
        SetSizer(m_sizer_main);
        Layout();
        Fit();

        Centre(wxBOTH);
        Bind(wxEVT_SHOW, &ModelMallDialog::on_show, this);

        Bind(wxEVT_CLOSE_WINDOW, [this](auto& e) {
            this->Hide();
        });

        // Provider-aware initial page.
        if (m_provider == Slic3r::SNAPMAKER_CLOUD_PROVIDER) {
            wxString url = wxGetApp().gateway_web_url("home_page");
            go_to_url(url.empty() ? wxString(_T("https://space.snapmaker.com/")) : url);
        } else if (m_provider == Slic3r::BBL_CLOUD_PROVIDER) {
            go_to_mall(wxString(_T("https://makerworld.com/en/")));
        }
    }


    ModelMallDialog::~ModelMallDialog()
    {
    }

    void ModelMallDialog::OnScriptMessage(wxWebViewEvent& evt)
    {
        try {
            wxString strInput = evt.GetString();
            json     j = json::parse(strInput.utf8_string());

            const std::string strCmd = into_u8(j["command"]);

            if (strCmd == "request_close_publish_window") {
                this->Hide();
                return;
            }

            // Integration branch: flutter pages speak a sw_* bridge protocol. The full handler
            // lives in SSWCP (not yet registered; it needs fork-era GUI_App/MainFrame/PrintHost
            // members that main lacks). These targeted branches cover what matters today;
            // everything else is logged as unhandled until the SSWCP cluster lands.
            if (strCmd == "sw_OpenProject") {
                wxFileDialog dlg(this, _L("Open Project"), wxEmptyString, wxEmptyString,
                                _L("3MF files (*.3mf)|*.3mf|All files (*.*)|*.*"),
                                wxFD_OPEN | wxFD_FILE_MUST_EXIST);
                if (dlg.ShowModal() == wxID_OK) {
                    wxGetApp().request_open_project(into_u8(dlg.GetPath()));
                }
                return;
            }
            if (strCmd == "sw_Exit") {
                this->Hide();
                return;
            }
            if (strCmd == "sw_OpenBrowser") {
                const std::string url = j.value("url", std::string());
                if (!url.empty()) {
                    wxGetApp().CallAfter([url] { desktop_open_any_folder(url); });
                }
                return;
            }

            BOOST_LOG_TRIVIAL(debug) << "[mall] unhandled sw command: " << strCmd;
        }
        catch (std::exception&) {
            // wxMessageBox(e.what(), "json Exception", MB_OK);
        }
    }

    void ModelMallDialog::on_navigating(wxWebViewEvent& evt)
    {
        const std::string url_s = evt.GetURL().utf8_string();
        if (Slic3r::is_makerworld_link(url_s)) {
            // Only real model detail pages are downloads. Everything else on
            // makerworld.com (category tabs, feeds, search) must navigate normally.
            static boost::regex re("//makerworld\\.com(/[a-zA-Z]{2}/(models|model)/[0-9]+[^\\s\"']*)");
            boost::smatch results;
            if (boost::regex_search(url_s, results, re)) {
                evt.Veto();
                const std::string escaped_url = FileGet::escape_url(results[1].str());
                wxGetApp().plater()->request_model_download(wxString::FromUTF8(escaped_url));
                return;
            }
        }
        evt.Skip();
    }

    void ModelMallDialog::on_dpi_changed(const wxRect& suggested_rect)
    {
    }

    void ModelMallDialog::on_show(wxShowEvent& event)
    {
        wxGetApp().UpdateFrameDarkUI(this);
        if (event.IsShown()) {
            Centre(wxBOTH);
        }
        /*else {
            go_to_url(m_url);
        }*/
        event.Skip();
    }

    void ModelMallDialog::on_refresh(wxMouseEvent& evt)
    {
        if (!m_browser->GetCurrentURL().empty()) {
            m_browser->Reload();
        }
    }

    void ModelMallDialog::on_back(wxMouseEvent& evt)
    {
        if (m_browser->CanGoBack()) {
            m_browser->GoBack();
        }
    }

    void ModelMallDialog::on_forward(wxMouseEvent& evt)
    {
        if (m_browser->CanGoForward()) {
            m_browser->GoForward();
        }
    }

    void ModelMallDialog::go_to_url(wxString url)
    {
        //m_browser->LoadURL(url);
        WebView::LoadUrl(m_browser, url);
    }

    void ModelMallDialog::show_control(bool show)
    {
        m_web_control_panel->Show(show);
        Layout();
        Fit();
    }

    void ModelMallDialog::go_to_mall(wxString url)
    {
        /*if (!url.empty() && m_homepage_url.empty()) {
            m_homepage_url = url;
        }*/
        if(url.empty())return;
        m_url = url;
        go_to_url(url);
    }

    void ModelMallDialog::go_to_publish(wxString url)
    {
        /*if (!url.empty() && m_publish_url.empty()) {
            m_publish_url = url;
        }*/
        if(url.empty())return;
        m_url = url;
        go_to_url(url);
    }

}
} // namespace Slic3r::GUI
