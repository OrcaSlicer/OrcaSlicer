#include "WebPresetDialog.hpp"
#include <boost/format.hpp>
#include "ConfigWizard.hpp"

#include <string.h>
#include "I18N.hpp"
#include "libslic3r/AppConfig.hpp"
#include "slic3r/GUI/wxExtensions.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "app_common/SentryWrapper.hpp"

#include <wx/sizer.h>
#include <wx/toolbar.h>
#include <wx/textdlg.h>

#include <wx/wx.h>
#include <wx/display.h>
#include <wx/fileconf.h>
#include <wx/file.h>
#include <wx/wfstream.h>

#include <boost/cast.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/filesystem.hpp>

#include "MainFrame.hpp"
#include <boost/dll.hpp>
#include <slic3r/GUI/Widgets/WebView.hpp>
#include <slic3r/Utils/Http.hpp>
#include <libslic3r/miniz_extension.hpp>
#include <libslic3r/Utils.hpp>
#include "CreatePresetsDialog.hpp"
#include "slic3r/GUI/Tab.hpp"
#include <mutex>
#include <atomic>
#include <vector>
#include <tbb/parallel_for.h>
#include <tbb/blocked_range.h>
#include "ProfileLoadUtil.hpp"

using namespace nlohmann;

namespace Slic3r { namespace GUI {

extern json m_ProfileJson;
extern std::mutex m_ProfileJson_mutex;

extern void StringReplace(string& strBase, string strSrc, string strDes);

static wxString update_custom_filaments()
{
    json m_Res                                                                    = json::object();
    m_Res["command"]                                                              = "update_custom_filaments";
    m_Res["sequence_id"]                                                          = "2000";
    json                                              m_CustomFilaments           = json::array();
    PresetBundle*                                     preset_bundle               = wxGetApp().preset_bundle;
    std::map<std::string, std::vector<Preset const*>> temp_filament_id_to_presets = preset_bundle->filaments.get_filament_presets();

    std::vector<std::pair<std::string, std::string>> need_sort;
    bool                                             need_delete_some_filament = false;
    for (std::pair<std::string, std::vector<Preset const*>> filament_id_to_presets : temp_filament_id_to_presets) {
        std::string filament_id = filament_id_to_presets.first;
        if (filament_id.empty())
            continue;
        if (filament_id == "null") {
            need_delete_some_filament = true;
        }
        bool        filament_with_base_id = false;
        bool        not_need_show         = false;
        std::string filament_name;
        for (const Preset* preset : filament_id_to_presets.second) {
            if (preset->is_system || preset->is_project_embedded) {
                not_need_show = true;
                break;
            }
            if (preset->inherits() != "")
                continue;
            if (!preset->base_id.empty())
                filament_with_base_id = true;

            if (!not_need_show) {
                auto filament_vendor = dynamic_cast<ConfigOptionStrings*>(
                    const_cast<Preset*>(preset)->config.option("filament_vendor", false));
                if (filament_vendor && filament_vendor->values.size() && filament_vendor->values[0] == "Generic")
                    not_need_show = true;
            }

            if (filament_name.empty()) {
                std::string preset_name = preset->name;
                size_t      index_at    = preset_name.find(" @");
                if (std::string::npos != index_at) {
                    preset_name = preset_name.substr(0, index_at);
                }
                filament_name = preset_name;
            }
        }
        if (not_need_show)
            continue;
        if (!filament_name.empty()) {
            if (filament_with_base_id) {
                need_sort.push_back(std::make_pair("[Action Required] " + filament_name, filament_id));
            } else {
                need_sort.push_back(std::make_pair(filament_name, filament_id));
            }
        }
    }
    std::sort(need_sort.begin(), need_sort.end(),
              [](const std::pair<std::string, std::string>& a, const std::pair<std::string, std::string>& b) { return a.first < b.first; });
    if (need_delete_some_filament) {
        need_sort.push_back(std::make_pair("[Action Required]", "null"));
    }
    json temp_j;
    for (std::pair<std::string, std::string>& filament_name_to_id : need_sort) {
        temp_j["name"] = filament_name_to_id.first;
        temp_j["id"]   = filament_name_to_id.second;
        m_CustomFilaments.push_back(temp_j);
    }
    m_Res["data"]  = m_CustomFilaments;
    wxString strJS = wxString::Format("HandleStudio(%s)", wxString::FromUTF8(m_Res.dump(-1, ' ', false, json::error_handler_t::ignore)));
    return strJS;
}

WebPresetDialog::WebPresetDialog(GUI_App* pGUI, long style)
    : DPIDialog((wxWindow*) (nullptr), wxID_ANY, "Snapmaker Orca", wxDefaultPosition, wxDefaultSize, style), m_appconfig_new()
{
    SetBackgroundColour(*wxWHITE);
    // INI
    m_SectionName    = "firstguide";
    PrivacyUse       = false;
    StealthMode      = false;
    InstallNetplugin = false;

    m_MainPtr = pGUI;

    // set the frame icon
    wxBoxSizer* topsizer = new wxBoxSizer(wxVERTICAL);

    wxString TargetUrl = SetStartPage(BBL_WELCOME, false);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  set start page to welcome ");

    // Create the webview
    m_browser = WebView::CreateWebView(this, TargetUrl);
    if (m_browser == nullptr) {
        wxLogError("Could not init m_browser");
        return;
    }
    m_browser->Hide();
    m_browser->SetSize(0, 0);

    SetSizer(topsizer);

    topsizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));

    // Log backend information
    // wxLogMessage(wxWebView::GetBackendVersionInfo().ToString());
    // wxLogMessage("Backend: %s Version: %s",
    // m_browser->GetClassInfo()->GetClassName(),wxWebView::GetBackendVersionInfo().ToString());
    // wxLogMessage("User Agent: %s", m_browser->GetUserAgent());

    // Set a more sensible size for web browsing
    wxSize pSize = FromDIP(wxSize(820, 660));
    SetSize(pSize);

    int     screenheight = wxSystemSettings::GetMetric(wxSYS_SCREEN_Y, NULL);
    int     screenwidth  = wxSystemSettings::GetMetric(wxSYS_SCREEN_X, NULL);
    int     MaxY         = (screenheight - pSize.y) > 0 ? (screenheight - pSize.y) / 2 : 0;
    wxPoint tmpPT((screenwidth - pSize.x) / 2, MaxY);
    Move(tmpPT);
#ifdef __WXMSW__
    this->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
        if ((m_page == BBL_FILAMENT_ONLY || m_page == BBL_MODELS_ONLY) && e.GetKeyCode() == WXK_ESCAPE) {
            if (this->IsModal())
                this->EndModal(wxID_CANCEL);
            else
                this->Close();
        } else
            e.Skip();
    });
#endif
    // Connect the webview events
    Bind(wxEVT_WEBVIEW_NAVIGATING, &WebPresetDialog::OnNavigationRequest, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_NAVIGATED, &WebPresetDialog::OnNavigationComplete, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_LOADED, &WebPresetDialog::OnDocumentLoaded, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_ERROR, &WebPresetDialog::OnError, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_NEWWINDOW, &WebPresetDialog::OnNewWindow, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_TITLE_CHANGED, &WebPresetDialog::OnTitleChanged, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_FULLSCREEN_CHANGED, &WebPresetDialog::OnFullScreenChanged, this, m_browser->GetId());
    Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &WebPresetDialog::OnScriptMessage, this, m_browser->GetId());

    // Connect the idle events
    // Bind(wxEVT_IDLE, &WebPresetDialog::OnIdle, this);
    // Bind(wxEVT_CLOSE_WINDOW, &WebPresetDialog::OnClose, this);
    m_load_thread = std::make_unique<std::thread>([this]() { LoadProfile(); });

    // Same document as CreateWebView (preset_bind/24); do not LoadURL again.
    SetStartPage(BBL_REGION, false);

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  finished");
    wxGetApp().UpdateDlgDarkUI(this);
}

WebPresetDialog::~WebPresetDialog()
{
    // Signal the loader to stop scheduling UI work, then wait for it to finish
    // so the background thread can no longer access this object (no UAF).
    m_destroy.store(true, std::memory_order_release);
    if (m_load_thread && m_load_thread->joinable())
        m_load_thread->join();
    if (m_browser) {
        delete m_browser;
        m_browser = nullptr;
    }
}

void WebPresetDialog::load_url(wxString& url)
{
    BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << " enter, url=" << url.ToStdString();
    WebView::LoadUrl(m_browser, url);
    m_browser->SetFocus();
    UpdateState();

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " exit";
}


//wxString WebPresetDialog::SetStartPage(GuidePage startpage, bool load)
//{
//    m_page = startpage;
//    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(" enter, load=%1%, start_page=%2%") % load % int(startpage);
//    // wxLogMessage("GUIDE: webpage_1  %s", (boost::filesystem::path(resources_dir()) /
//    // "web\\guide\\1\\index.html").make_preferred().string().c_str() );
//    wxString TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/1/index.html").make_preferred().string());
//    // wxLogMessage("GUIDE: webpage_2  %s", TargetUrl.mb_str());
//
//    if (startpage == BBL_WELCOME) {
//        SetTitle(_L("Setup Wizard"));
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/1/index.html").make_preferred().string());
//    } else if (startpage == BBL_REGION) {
//        SetTitle(_L("Setup Wizard"));
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/11/index.html").make_preferred().string());
//    } else if (startpage == BBL_MODELS) {
//        SetTitle(_L("Setup Wizard"));
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/21/index.html").make_preferred().string());
//    } else if (startpage == BBL_FILAMENTS) {
//        SetTitle(_L("Setup Wizard"));
//
//        int nSize = m_ProfileJson["model"].size();
//
//        if (nSize > 0)
//            TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/22/index.html").make_preferred().string());
//        else
//            TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/21/index.html").make_preferred().string());
//    } else if (startpage == BBL_FILAMENT_ONLY) {
//        SetTitle("");
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/23/index.html").make_preferred().string());
//    } else if (startpage == BBL_MODELS_ONLY) {
//        SetTitle("");
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/24/index.html").make_preferred().string());
//    } else {
//        SetTitle(_L("Setup Wizard"));
//        TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/21/index.html").make_preferred().string());
//    }
//
//    wxString strlang = wxGetApp().current_language_code_safe();
//    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", strlang=%1%") % into_u8(strlang);
//    if (strlang != "")
//        TargetUrl = wxString::Format("%s?lang=%s", w2s(TargetUrl), strlang);
//
//    TargetUrl = "file://" + TargetUrl;
//    if (load)
//        load_url(TargetUrl);
//
//    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " exit";
//    return TargetUrl;
//}


wxString WebPresetDialog::SetStartPage(GuidePage startpage, bool load)
{
    m_page = startpage;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(" enter, load=%1%, start_page=%2%") % load % int(startpage);
    // wxLogMessage("GUIDE: webpage_1  %s", (boost::filesystem::path(resources_dir()) /
    // "web\\guide\\1\\index.html").make_preferred().string().c_str() );
    wxString TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/1/index.html").make_preferred().string());
    // wxLogMessage("GUIDE: webpage_2  %s", TargetUrl.mb_str());

    TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/preset_bind/24/index.html").make_preferred().string());
    // TargetUrl = from_u8((boost::filesystem::path(resources_dir()) / "web/guide/24/index.html").make_preferred().string());

    wxString strlang = wxGetApp().current_language_code_safe();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(", strlang=%1%") % into_u8(strlang);
    if (strlang != "")
        TargetUrl = wxString::Format("%s?lang=%s", w2s(TargetUrl), strlang);

    TargetUrl = "file://" + TargetUrl;
    if (load)
        load_url(TargetUrl);

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " exit";
    return TargetUrl;
}

/**
 * Method that retrieves the current state from the web control and updates
 * the GUI the reflect this current state.
 */
void WebPresetDialog::UpdateState()
{
    // SetTitle(m_browser->GetCurrentTitle());
}

void WebPresetDialog::OnIdle(wxIdleEvent& WXUNUSED(evt))
{
    if (m_browser->IsBusy()) {
        wxSetCursor(wxCURSOR_ARROWWAIT);
    } else {
        wxSetCursor(wxNullCursor);
    }
}

// void WebPresetDialog::OnClose(wxCloseEvent& evt)
//{
//    this->Hide();
//}

/**
 * Callback invoked when there is a request to load a new page (for instance
 * when the user clicks a link)
 */
void WebPresetDialog::OnNavigationRequest(wxWebViewEvent& evt)
{
    // wxLogMessage("%s", "Navigation request to '" + evt.GetURL() + "'
    // (target='" + evt.GetTarget() + "')");

    UpdateState();
}

/**
 * Callback invoked when a navigation request was accepted
 */
void WebPresetDialog::OnNavigationComplete(wxWebViewEvent& evt)
{
    // wxLogMessage("%s", "Navigation complete; url='" + evt.GetURL() + "'");
    m_browser->Show();
    Layout();

    wxString NewUrl = evt.GetURL();

    UpdateState();
}

/**
 * Callback invoked when a page is finished loading
 */
void WebPresetDialog::OnDocumentLoaded(wxWebViewEvent& evt)
{
    // Only notify if the document is the main frame, not a subframe
    wxString tmpUrl = evt.GetURL();
    wxString NowUrl = m_browser->GetCurrentURL();

    if (evt.GetURL() == m_browser->GetCurrentURL()) {
        // wxLogMessage("%s", "Document loaded; url='" + evt.GetURL() + "'");
    }
    UpdateState();

    // wxCommandEvent *event = new
    // wxCommandEvent(EVT_WEB_RESPONSE_MESSAGE,this->GetId()); wxQueueEvent(this,
    // event);
}

/**
 * On new window, we veto to stop extra windows appearing
 */
void WebPresetDialog::OnNewWindow(wxWebViewEvent& evt)
{
    wxString flag = " (other)";

    wxString NewUrl = evt.GetURL();
    wxLaunchDefaultBrowser(NewUrl);
    // if (evt.GetNavigationAction() == wxWEBVIEW_NAV_ACTION_USER) { flag = " (user)"; }
    //  wxLogMessage("%s", "New window; url='" + evt.GetURL() + "'" + flag);

    // If we handle new window events then just load them in this window as we
    // are a single window browser
    // if (m_tools_handle_new_window->IsChecked())
    //    m_browser->LoadURL(evt.GetURL());

    UpdateState();
}

void WebPresetDialog::OnTitleChanged(wxWebViewEvent& evt)
{
    // SetTitle(evt.GetString());
    // wxLogMessage("%s", "Title changed; title='" + evt.GetString() + "'");
}

void WebPresetDialog::OnFullScreenChanged(wxWebViewEvent& evt)
{
    // wxLogMessage("Full screen changed; status = %d", evt.GetInt());
    ShowFullScreen(evt.GetInt() != 0);
}

void WebPresetDialog::OnScriptMessage(wxWebViewEvent& evt)
{
    try {
        wxString strInput = evt.GetString();
        // BOOST_LOG_TRIVIAL(trace) << "WebPresetDialog::OnScriptMessage;OnRecv:" << strInput.c_str();
        json j = json::parse(strInput);

        wxString strCmd = j["command"];
        // BOOST_LOG_TRIVIAL(trace) << "WebPresetDialog::OnScriptMessage;Command:" << strCmd;

        if (strCmd == "close_page") {
            this->EndModal(wxID_CANCEL);
        }
        if (strCmd == "user_clause") {
            wxString strAction = j["data"]["action"];

            if (strAction == "refuse") {
                // Refuse Clause, App quit immediately: only mark it here and
                // end the modal loop; the app close is issued after ShowModal()
                // returns (run()), once no modal loop is running anymore.
                m_clause_refused = true;
                this->EndModal(wxID_OK);
            }
        } else if (strCmd == "user_private_choice") {
            wxString strAction = j["data"]["action"];

            if (strAction == "agree") {
                PrivacyUse = true;
            } else {
                PrivacyUse = false;
            }
        } else if (strCmd == "request_userguide_profile") {
            if (!m_profile_ready.load(std::memory_order_acquire)) {
                m_profile_request_pending = true;
                return;
            }
            SendUserGuideProfile();
        } else if (strCmd == "request_custom_filaments") {
            wxString strJS = update_custom_filaments();
            wxGetApp().CallAfter([this, strJS] { RunScript(strJS); });
        } else if (strCmd == "create_custom_filament") {
            this->EndModal(wxID_OK);
            wxQueueEvent(wxGetApp().plater(), new SimpleEvent(EVT_CREATE_FILAMENT));
        } else if (strCmd == "modify_custom_filament") {
            m_editing_filament_id = j["id"];
            this->EndModal(wxID_EDIT);
        } else if (strCmd == "save_userguide_models") {
            json MSelected = j["data"];

            {
                std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
                int nModel = m_ProfileJson["model"].size();
                bool isFind = false;
                for (int m = 0; m < nModel; m++) {
                    if (m_ProfileJson["model"][m]["model"].get<std::string>() == MSelected.begin().value()["model"].get<std::string>()) {
                        // 绑定的预设已被选入系统
                        isFind = true;
                        std::string nozzle_selected = m_ProfileJson["model"][m]["nozzle_selected"].get<std::string>();
                        std::string se_nozz_selected = MSelected.begin().value()["nozzle_diameter"].get<std::string>();
                        if (nozzle_selected.find(se_nozz_selected) == std::string::npos) {
                            nozzle_selected += ";" + se_nozz_selected;
                            m_ProfileJson["model"][m]["nozzle_selected"] = nozzle_selected;
                        }

                        break;
                    }
                }
                if (!isFind) {
                    json new_item;
                    new_item["model"] = MSelected.begin().value()["model"];
                    new_item["nozzle_selected"] = MSelected.begin().value()["nozzle_diameter"];
                    m_ProfileJson["model"].push_back(new_item);
                }
            }

            wxGetApp().mainframe->plater()->sidebar().update_all_preset_comboboxes();

        } else if (strCmd == "save_userguide_filaments") {
            {
                std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
                // reset
                for (auto it = m_ProfileJson["filament"].begin(); it != m_ProfileJson["filament"].end(); ++it) {
                    m_ProfileJson["filament"][it.key()]["selected"] = 0;
                }

                json fSelected = j["data"]["filament"];
                int  nF        = fSelected.size();
                for (int m = 0; m < nF; m++) {
                    std::string fName = fSelected[m];

                    m_ProfileJson["filament"][fName]["selected"] = 1;
                }
            }
        } else if (strCmd == "user_guide_finish") {
            SaveProfile();

            std::string oldregion;
            {
                std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
                oldregion = m_ProfileJson["region"];
            }
            if (m_Region != oldregion) {
                AppConfig*    config       = GUI::wxGetApp().app_config;
                std::string   country_code = config->get_country_code();
                NetworkAgent* agent        = wxGetApp().getAgent();
                if (agent) {
                    agent->set_country_code(country_code);
                    if (wxGetApp().is_user_login()) {
                        agent->user_logout();
                    }
                }
            }

            this->EndModal(wxID_OK);

            if (InstallNetplugin)
                GUI::wxGetApp().CallAfter([this] { GUI::wxGetApp().ShowDownNetPluginDlg(); });

        } else if (strCmd == "user_guide_cancel") {
            this->EndModal(wxID_CANCEL);
            this->Close();
        } else if (strCmd == "save_region") {
            m_Region = j["region"];
            {
                std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
                m_ProfileJson["region"] = m_Region;
            }
        }
        else if (strCmd == "common_openurl") {
           
            std::string url = j["url"];
            if (!url.empty()) {
                wxLaunchDefaultBrowser(url);
            }
        } else if (strCmd == "network_plugin_install") {
            std::string sAction = j["data"]["action"];

            if (sAction == "yes") {
                if (!network_plugin_ready)
                    InstallNetplugin = true;
                else // already ready
                    InstallNetplugin = false;
            } else
                InstallNetplugin = false;
        } else if (strCmd == "save_stealth_mode") {
            wxString strAction = j["data"]["action"];

            if (strAction == "yes") {
                StealthMode = true;
            } else {
                StealthMode = false;
            }
        }
    } catch (std::exception& e) {
        // wxMessageBox(e.what(), "json Exception", MB_OK);
        // BOOST_LOG_TRIVIAL(trace) << "WebPresetDialog::OnScriptMessage;Error:" << e.what();
    }

    {
        std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
        wxString strAll = m_ProfileJson.dump(-1, ' ', false, json::error_handler_t::ignore);
    }
}

void WebPresetDialog::SendUserGuideProfile()
{
    json m_Res           = json::object();
    m_Res["command"]     = "response_userguide_profile";
    m_Res["sequence_id"] = "10001";

    json res_json;
    {
        std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
        res_json = m_ProfileJson;
    }

    const std::string model_name = "";

    if (res_json.count("model")) {
        json& model = res_json["model"];
        for (size_t i = 0; i < model.size(); ++i) {
            json& item = model[i];
            if (item.count("nozzle_selected")) {
                if (item["model"].get<std::string>() == model_name) {
                    item["nozzle_selected"] = "";

                    if (m_bind_nozzle) {
                        json cp_item = item;
                        res_json["model"].clear();
                        res_json["model"].push_back(cp_item);
                        break;
                    }
                } else {
                    item["nozzle_selected"] = "";
                }
            }
        }
    }
    m_Res["response"] = res_json;

    wxString strJS = wxString::Format("HandleStudio(%s)", m_Res.dump(-1, ' ', true));
    wxGetApp().CallAfter([this, strJS] { RunScript(strJS); });
}

void WebPresetDialog::FlushPendingProfileRequest()
{
    if (m_profile_request_pending) {
        m_profile_request_pending = false;
        SendUserGuideProfile();
    }
}

void WebPresetDialog::RunScript(const wxString& javascript)
{
    // Remember the script we run in any case, so the next time the user opens
    // the "Run Script" dialog box, it is shown there for convenient updating.
    // m_javascript = javascript;

    // wxLogMessage("Running JavaScript:\n%s\n", javascript);

    if (!m_browser)
        return;

    WebView::RunScript(m_browser, javascript);
}

#if wxUSE_WEBVIEW_IE
void WebPresetDialog::OnRunScriptObjectWithEmulationLevel(wxCommandEvent& WXUNUSED(evt))
{
    wxWebViewIE::MSWSetModernEmulationLevel();
    RunScript("function f(){var person = new Object();person.name = 'Foo'; \
    person.lastName = 'Bar';return person;}f();");
    wxWebViewIE::MSWSetModernEmulationLevel(false);
}

void WebPresetDialog::OnRunScriptDateWithEmulationLevel(wxCommandEvent& WXUNUSED(evt))
{
    wxWebViewIE::MSWSetModernEmulationLevel();
    RunScript("function f(){var d = new Date('10/08/2017 21:30:40'); \
    var tzoffset = d.getTimezoneOffset() * 60000; return \
    new Date(d.getTime() - tzoffset);}f();");
    wxWebViewIE::MSWSetModernEmulationLevel(false);
}

void WebPresetDialog::OnRunScriptArrayWithEmulationLevel(wxCommandEvent& WXUNUSED(evt))
{
    wxWebViewIE::MSWSetModernEmulationLevel();
    RunScript("function f(){ return [\"foo\", \"bar\"]; }f();");
    wxWebViewIE::MSWSetModernEmulationLevel(false);
}
#endif

/**
 * Callback invoked when a loading error occurs
 */
void WebPresetDialog::OnError(wxWebViewEvent& event)
{
    auto e = "unknown error";
    switch (event.GetInt()) {
    case wxWEBVIEW_NAV_ERR_CONNECTION: e = "wxWEBVIEW_NAV_ERR_CONNECTION"; break;
    case wxWEBVIEW_NAV_ERR_CERTIFICATE: e = "wxWEBVIEW_NAV_ERR_CERTIFICATE"; break;
    case wxWEBVIEW_NAV_ERR_AUTH: e = "wxWEBVIEW_NAV_ERR_AUTH"; break;
    case wxWEBVIEW_NAV_ERR_SECURITY: e = "wxWEBVIEW_NAV_ERR_SECURITY"; break;
    case wxWEBVIEW_NAV_ERR_NOT_FOUND: e = "wxWEBVIEW_NAV_ERR_NOT_FOUND"; break;
    case wxWEBVIEW_NAV_ERR_REQUEST: e = "wxWEBVIEW_NAV_ERR_REQUEST"; break;
    case wxWEBVIEW_NAV_ERR_USER_CANCELLED: e = "wxWEBVIEW_NAV_ERR_USER_CANCELLED"; break;
    case wxWEBVIEW_NAV_ERR_OTHER: e = "wxWEBVIEW_NAV_ERR_OTHER"; break;
    }

    BOOST_LOG_TRIVIAL(fatal) << __FUNCTION__<< boost::format(":WebPresetDialog error loading page %1% %2% %3% %4%") % event.GetURL() % event.GetTarget() %e % event.GetString();
    
}

void WebPresetDialog::OnScriptResponseMessage(wxCommandEvent& WXUNUSED(evt))
{
    // if (!m_response_js.empty())
    //{
    //    RunScript(m_response_js);
    //}

    // RunScript("This is a message to Web!");
    // RunScript("postMessage(\"AABBCCDD\");");
}

bool WebPresetDialog::IsFirstUse()
{
    wxString    strUse;
    std::string strVal = wxGetApp().app_config->get(std::string(m_SectionName.mb_str()), "finish");
    if (strVal == "1")
        return false;

    if (sm_bundle_rsrc == true)
        return true;

    return true;
}

/*int WebPresetDialog::CopyDir(const boost::filesystem::path &from_dir, const boost::filesystem::path &to_dir)
{
    if (!boost::filesystem::is_directory(from_dir)) return -1;
    // i assume to_dir.parent surely exists
    if (!boost::filesystem::is_directory(to_dir)) boost::filesystem::create_directory(to_dir);
    for (auto &dir_entry : boost::filesystem::directory_iterator(from_dir)) {
        if (!boost::filesystem::is_directory(dir_entry.path())) {
            std::string    em;
            CopyFileResult cfr = copy_file(dir_entry.path().string(), (to_dir / dir_entry.path().filename()).string(), em, false);
            if (cfr != SUCCESS) { BOOST_LOG_TRIVIAL(error) << "Error when copying files from " << from_dir << " to " << to_dir << ": " <<
em; } } else { CopyDir(dir_entry.path(), to_dir / dir_entry.path().filename());
        }
    }

    return 0;
}*/

int WebPresetDialog::SaveProfile()
{
    // SoftFever: don't collect info
    // privacy
    // if (PrivacyUse == true) {
    //     m_MainPtr->app_config->set(std::string(m_SectionName.mb_str()), "privacyuse", "1");
    // } else
    //     m_MainPtr->app_config->set(std::string(m_SectionName.mb_str()), "privacyuse", "0");

    // m_MainPtr->app_config->set("region", m_Region);
    // m_MainPtr->app_config->set_bool("stealth_mode", StealthMode);

    // finish
    m_MainPtr->app_config->set(std::string(m_SectionName.mb_str()), "finish", "1");

    m_MainPtr->app_config->save();

    std::string strAll;
    {
        std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
        strAll = m_ProfileJson.dump(-1, ' ', false, json::error_handler_t::ignore);
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "before save to app_config: " << std::endl << strAll;

    // set filaments to app_config
    const std::string&                 section_name = AppConfig::SECTION_FILAMENTS;
    std::map<std::string, std::string> section_new;
    m_appconfig_new.clear_section(section_name);
    {
        std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
        for (auto it = m_ProfileJson["filament"].begin(); it != m_ProfileJson["filament"].end(); ++it) {
            if (it.value()["selected"] == 1) {
                section_new[it.key()] = "true";
            }
        }
    }
    m_appconfig_new.set_section(section_name, section_new);

    // set vendors to app_config
    Slic3r::AppConfig::VendorMap empty_vendor_map;
    m_appconfig_new.set_vendors(empty_vendor_map);
    {
        std::lock_guard<std::mutex> lock(m_ProfileJson_mutex);
        for (auto it = m_ProfileJson["model"].begin(); it != m_ProfileJson["model"].end(); ++it) {
            if (it.value().is_object()) {
                json        temp_model  = it.value();
                std::string model_name  = temp_model["model"];
                std::string vendor_name = temp_model["vendor"];
                std::string selected        = temp_model["nozzle_selected"];
                std::string nozzle_diameter = temp_model["nozzle_diameter"];
                boost::trim(selected);
                boost::trim(nozzle_diameter);
                if (!selected.empty()) {
                    std::string nozzle;
                    while (nozzle_diameter.size() > 0) {
                        auto pos = nozzle_diameter.find(';');
                        if (pos != std::string::npos) {
                            nozzle = nozzle_diameter.substr(0, pos);
                            boost::trim(nozzle);
                            if (!nozzle.empty())
                                m_appconfig_new.set_variant(vendor_name, model_name, nozzle, "true");
                            nozzle_diameter = nozzle_diameter.substr(pos + 1);
                            boost::trim(nozzle_diameter);
                        } else {
                            boost::trim(nozzle_diameter);
                            if (!nozzle_diameter.empty())
                                m_appconfig_new.set_variant(vendor_name, model_name, nozzle_diameter, "true");
                            break;
                        }
                    }
                }
            }
        }
    }

    // m_appconfig_new

    return 0;
}

static std::set<std::string> get_new_added_presets(const std::map<std::string, std::string>& old_data,
                                                   const std::map<std::string, std::string>& new_data)
{
    auto get_aliases = [](const std::map<std::string, std::string>& data) {
        std::set<std::string> old_aliases;
        for (auto item : data) {
            const std::string& name = item.first;
            size_t             pos  = name.find("@");
            old_aliases.emplace(pos == std::string::npos ? name : name.substr(0, pos - 1));
        }
        return old_aliases;
    };

    std::set<std::string> old_aliases = get_aliases(old_data);
    std::set<std::string> new_aliases = get_aliases(new_data);
    std::set<std::string> diff;
    std::set_difference(new_aliases.begin(), new_aliases.end(), old_aliases.begin(), old_aliases.end(), std::inserter(diff, diff.begin()));

    return diff;
}

static std::string get_first_added_preset(const std::map<std::string, std::string>& old_data,
                                          const std::map<std::string, std::string>& new_data)
{
    std::set<std::string> diff = get_new_added_presets(old_data, new_data);
    if (diff.empty())
        return std::string();
    return *diff.begin();
}

bool WebPresetDialog::apply_config(AppConfig* app_config, PresetBundle* preset_bundle, const PresetUpdater* updater, bool& apply_keeped_changes)
{
    const auto enabled_vendors     = m_appconfig_new.vendors();
    const auto old_enabled_vendors = app_config->vendors();

    const auto enabled_filaments     = m_appconfig_new.has_section(AppConfig::SECTION_FILAMENTS) ?
                                           m_appconfig_new.get_section(AppConfig::SECTION_FILAMENTS) :
                                           std::map<std::string, std::string>();
    const auto old_enabled_filaments = app_config->has_section(AppConfig::SECTION_FILAMENTS) ?
                                           app_config->get_section(AppConfig::SECTION_FILAMENTS) :
                                           std::map<std::string, std::string>();

    bool                     check_unsaved_preset_changes = false;
    std::vector<std::string> install_bundles;
    std::vector<std::string> remove_bundles;
    const auto               vendor_dir = (boost::filesystem::path(Slic3r::data_dir()) / PRESET_SYSTEM_DIR).make_preferred();
    for (const auto& it : enabled_vendors) {
        if (it.second.size() > 0) {
            auto vendor_file = vendor_dir / (it.first + ".json");
            if (!fs::exists(vendor_file)) {
                install_bundles.emplace_back(it.first);
            }
        }
    }

    // add the removed vendor bundles
    for (const auto& it : old_enabled_vendors) {
        if (it.second.size() > 0) {
            if (enabled_vendors.find(it.first) != enabled_vendors.end())
                continue;
            auto vendor_file = vendor_dir / (it.first + ".json");
            if (fs::exists(vendor_file)) {
                remove_bundles.emplace_back(it.first);
            }
        }
    }

    check_unsaved_preset_changes = (enabled_vendors != old_enabled_vendors) || (enabled_filaments != old_enabled_filaments);
    wxString header              = _L("The configuration package is changed in previous Config Guide");
    wxString caption             = _L("Configuration package changed");
    int      act_btns            = ActionButtons::KEEP | ActionButtons::SAVE;

    if (check_unsaved_preset_changes && !wxGetApp().check_and_keep_current_preset_changes(caption, header, act_btns, &apply_keeped_changes))
        return false;

    if (install_bundles.size() > 0) {
        // Install bundles from resources.
        // Don't create snapshot - we've already done that above if applicable.
        if (!updater->install_bundles_rsrc(std::move(install_bundles), false))
            return false;
    } else {
        BOOST_LOG_TRIVIAL(info) << "No bundles need to be installed from resource directory";
    }

    // Not remove, because these bundles may be updated
    // if (remove_bundles.size() > 0) {
    //    //remove unused bundles
    //    for (const auto &it : remove_bundles) {
    //        auto vendor_file = vendor_dir/(it + ".json");
    //        auto sub_dir = vendor_dir/(it);
    //        if (fs::exists(vendor_file))
    //            fs::remove(vendor_file);
    //        if (fs::exists(sub_dir))
    //            fs::remove_all(sub_dir);
    //    }
    //} else {
    //    BOOST_LOG_TRIVIAL(info) << "No bundles need to be removed";
    //}

    std::string       preferred_model;
    std::string       preferred_variant;
    PrinterTechnology preferred_pt   = ptFFF;
    auto get_preferred_printer_model = [preset_bundle, enabled_vendors, old_enabled_vendors, preferred_pt](const std::string& bundle_name,
                                                                                                           std::string&       variant) {
        const auto config = enabled_vendors.find(bundle_name);
        if (config == enabled_vendors.end())
            return std::string();

        const std::map<std::string, std::set<std::string>>& model_maps = config->second;
        // for (const auto& vendor_profile : preset_bundle->vendors) {
        for (const auto& model_it : model_maps) {
            if (model_it.second.size() > 0) {
                variant               = *model_it.second.begin();
                const auto config_old = old_enabled_vendors.find(bundle_name);
                if (config_old == old_enabled_vendors.end())
                    return model_it.first;
                const auto model_it_old = config_old->second.find(model_it.first);
                if (model_it_old == config_old->second.end())
                    return model_it.first;
                else if (model_it_old->second != model_it.second) {
                    for (const auto& var : model_it.second)
                        if (model_it_old->second.find(var) == model_it_old->second.end()) {
                            variant = var;
                            return model_it.first;
                        }
                }
            }
        }
        //}
        if (!variant.empty())
            variant.clear();
        return std::string();
    };
    // Prusa printers are considered first, then 3rd party.
    if (preferred_model = get_preferred_printer_model(PresetBundle::SM_BUNDLE, preferred_variant); preferred_model.empty()) {
        for (const auto& bundle : enabled_vendors) {
            if (bundle.first == PresetBundle::SM_BUNDLE) {
                continue;
            }
            if (preferred_model = get_preferred_printer_model(bundle.first, preferred_variant); !preferred_model.empty())
                break;
        }
    }

    std::string first_added_filament;
    auto        get_first_added_material_preset = [this, app_config](const std::string& section_name, std::string& first_added_preset) {
        if (m_appconfig_new.has_section(section_name)) {
            // get first of new added preset names
            const std::map<std::string, std::string>& old_presets = app_config->has_section(section_name) ?
                                                                               app_config->get_section(section_name) :
                                                                               std::map<std::string, std::string>();
            first_added_preset = get_first_added_preset(old_presets, m_appconfig_new.get_section(section_name));
        }
    };
    // Not switch filament
    // get_first_added_material_preset(AppConfig::SECTION_FILAMENTS, first_added_filament);

    // update the app_config
    app_config->set_section(AppConfig::SECTION_FILAMENTS, enabled_filaments);
    app_config->set_vendors(m_appconfig_new);

    if (check_unsaved_preset_changes)
        preset_bundle->load_presets(*app_config, ForwardCompatibilitySubstitutionRule::Enable,
                                    {preferred_model, preferred_variant, first_added_filament, std::string()});

    // Update the selections from the compatibilty.
    preset_bundle->export_selections(*app_config);

    return true;
}

bool WebPresetDialog::run()
{
    // BOOST_LOG_TRIVIAL(info) << boost::format("Running ConfigWizard, reason: %1%, start_page: %2%") % reason % start_page;

    GUI_App& app = wxGetApp();

    // p->set_run_reason(reason);
    // p->set_start_page(start_page);
    app.preset_bundle->export_selections(*app.app_config);

    BOOST_LOG_TRIVIAL(info) << "WebPresetDialog before ShowModal";
    // display position
    int main_frame_display_index = wxDisplay::GetFromWindow(wxGetApp().mainframe);
    int guide_display_index      = wxDisplay::GetFromWindow(this);
    if (main_frame_display_index != guide_display_index) {
        wxDisplay display    = wxDisplay(main_frame_display_index);
        wxRect    screenRect = display.GetGeometry();
        int       guide_x    = screenRect.x + (screenRect.width - this->GetSize().GetWidth()) / 2;
        int       guide_y    = screenRect.y + (screenRect.height - this->GetSize().GetHeight()) / 2;
        this->SetPosition(wxPoint(guide_x, guide_y));
    }

    int result = this->ShowModal();
    if (m_clause_refused) {
        BOOST_LOG_TRIVIAL(info) << "WebPresetDialog: user clause refused, closing app";
        m_MainPtr->mainframe->Close();
        return false;
    }
    if (result == wxID_OK) {
        bool apply_keeped_changes = false;
        BOOST_LOG_TRIVIAL(info) << "WebPresetDialog returned ok";
        if (!this->apply_config(app.app_config, app.preset_bundle, app.preset_updater, apply_keeped_changes))
            return false;

        if (apply_keeped_changes)
            app.apply_keeped_preset_modifications();

        app.app_config->set_legacy_datadir(false);
        app.update_mode();
        // BBS
        // app.obj_manipul()->update_ui_from_settings();
        BOOST_LOG_TRIVIAL(info) << "WebPresetDialog applied";
        this->Close();
        return true;
    } else if (result == wxID_CANCEL) {
        BOOST_LOG_TRIVIAL(info) << "WebPresetDialog cancelled";
        if (app.preset_bundle->printers.only_default_printers()) {
            // we install the default here
            bool apply_keeped_changes = false;
            // clear filament section and use default materials
            app.app_config->set_variant(PresetBundle::SM_BUNDLE, PresetBundle::SM_DEFAULT_PRINTER_MODEL,
                                        PresetBundle::SM_DEFAULT_PRINTER_VARIANT, "true");
            app.app_config->clear_section(AppConfig::SECTION_FILAMENTS);
            app.preset_bundle->load_selections(*app.app_config,
                                               {PresetBundle::SM_DEFAULT_PRINTER_MODEL, PresetBundle::SM_DEFAULT_PRINTER_VARIANT,
                                                PresetBundle::SM_DEFAULT_FILAMENT, std::string()});

            app.app_config->set_legacy_datadir(false);
            app.update_mode();
            return true;
        } else
            return false;
    } else if (result == wxID_EDIT) {
        this->Close();
        Filamentinformation* filament_info = new Filamentinformation();
        filament_info->filament_id         = m_editing_filament_id;
        wxQueueEvent(wxGetApp().plater(), new SimpleEvent(EVT_MODIFY_FILAMENT, filament_info));
        return false;
    } else
        return false;
}

int WebPresetDialog::GetFilamentInfo(std::string VendorDirectory, const json& pFilaList, std::string filepath, std::string& sVendor, std::string& sType)
{
    // GetStardardFilePath(filepath);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " GetFilamentInfo:VendorDirectory - " << VendorDirectory << ", Filepath - " << filepath;

    try {
        std::string contents;
        LoadFile(filepath, contents);
        json jLocal = json::parse(contents);

        if (sVendor == "") {
            if (jLocal.contains("filament_vendor"))
                sVendor = jLocal["filament_vendor"][0];
            else {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << filepath << " - Not Contains filament_vendor";
            }
        }

        if (sType == "") {
            if (jLocal.contains("filament_type"))
                sType = jLocal["filament_type"][0];
            else {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << filepath << " - Not Contains filament_type";
            }
        }

        if (sVendor == "" || sType == "") {
            if (jLocal.contains("inherits")) {
                std::string FName = jLocal["inherits"];

                if (!pFilaList.contains(FName)) {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "pFilaList - Not Contains inherits filaments: " << FName;
                    return -1;
                }

                const json &inherited = pFilaList.at(FName);
                if (!inherited.contains("sub_path") || !inherited["sub_path"].is_string()) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << "inherits filament " << FName << " has no sub_path";
                    return -1;
                }
                std::string FPath = inherited["sub_path"];
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Before Format Inherits Path: VendorDirectory - " << VendorDirectory
                                        << ", sub_path - " << FPath;
                // Avoid w2s()/mb_str(): ANSI code page breaks Unicode paths on Windows.
                boost::filesystem::path inherits_path = (boost::filesystem::path(VendorDirectory) / FPath).make_preferred();

                if (boost::filesystem::exists(inherits_path))
                    return GetFilamentInfo(VendorDirectory, pFilaList, inherits_path.string(), sVendor, sType);
                else {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " inherits File Not Exist: " << inherits_path;
                    return -1;
                }
            } else {
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << filepath << " - Not Contains inherits";
                if (sType == "") {
                    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "sType is Empty";
                    return -1;
                } else
                    sVendor = "Generic";
                return 0;
            }
        } else
            return 0;
    } catch (nlohmann::detail::parse_error& err) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << filepath
                                 << " got a nlohmann::detail::parse_error, reason = " << err.what();
        return -1;
    } catch (std::exception& e) {
        // wxLogMessage("GUIDE: load_profile_error  %s ", e.what());
        // wxMessageBox(e.what(), "", MB_OK);
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << filepath << " got exception: " << e.what();
        return -1;
    }

    return 0;
}

int WebPresetDialog::LoadProfile()
{
    std::unique_lock<std::mutex> lock(m_ProfileJson_mutex);
    try {
        // wxString ExePath            = boost::dll::program_location().parent_path().string();
        // wxString TargetFolder       = ExePath + "\\resources\\profiles\\";
        // wxString TargetFolderSearch = ExePath + "\\resources\\profiles\\*.json";

        // intptr_t    handle;
        //_finddata_t findData;

        // handle = _findfirst(TargetFolderSearch.mb_str(), &findData); // ???????????
        // if (handle == -1) { return -1; }

        // do {
        //     if (findData.attrib & _A_SUBDIR && strcmp(findData.name, ".") == 0 && strcmp(findData.name, "..") == 0) // ??????????"."?".."
        //     {
        //         // cout << findData.name << "\t<dir>\n";
        //     } else {
        //         wxString strVendor = wxString(findData.name).BeforeLast('.');
        //         LoadProfileFamily(strVendor, TargetFolder + findData.name);
        //     }

        //} while (_findnext(handle, &findData) == 0); // ???????????

        // BBS: change directories by design
        // BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  will load config from %1%.") % bbl_bundle_path;
        m_ProfileJson = json::parse("{}");
        // m_ProfileJson["configpath"] = Slic3r::data_dir();
        m_ProfileJson["model"]    = json::array();
        m_ProfileJson["machine"]  = json::object();
        m_ProfileJson["filament"] = json::object();
        m_ProfileJson["process"]  = json::array();

        vendor_dir      = (boost::filesystem::path(Slic3r::data_dir()) / PRESET_SYSTEM_DIR).make_preferred();
        rsrc_vendor_dir = (boost::filesystem::path(resources_dir()) / "profiles").make_preferred();

        // BBS: add BBL as default
        // BBS: add json logic for vendor bundle
        auto sm_bundle_path = vendor_dir;
        sm_bundle_rsrc      = false;
        if (!boost::filesystem::exists((vendor_dir / PresetBundle::SM_BUNDLE).replace_extension(".json"))) {
            sm_bundle_path = rsrc_vendor_dir;
            sm_bundle_rsrc = true;
        }

        // intptr_t    handle;
        //_finddata_t findData;

        // handle = _findfirst((bbl_bundle_path / "*.json").make_preferred().string().c_str(), &findData); // ???????????
        //  if (handle == -1) { return -1; }

        // do {
        //    if (findData.attrib & _A_SUBDIR && strcmp(findData.name, ".") == 0 && strcmp(findData.name, "..") == 0) // ??????????"."?".."
        //    {
        //        // cout << findData.name << "\t<dir>\n";
        //    } else {
        //        wxString strVendor = wxString(findData.name).BeforeLast('.');
        //        LoadProfileFamily(w2s(strVendor), vendor_dir.make_preferred().string() + "\\"+ findData.name);
        //    }

        //} while (_findnext(handle, &findData) == 0); // ???????????

        // load BBL bundle from user data path
        string                                targetPath = sm_bundle_path.make_preferred().string();
        boost::filesystem::path               myPath(targetPath);
        boost::filesystem::directory_iterator endIter;
        for (boost::filesystem::directory_iterator iter(myPath); iter != endIter; iter++) {
            if (boost::filesystem::is_directory(*iter)) {
                // cout << "is dir" << endl;
                // cout << iter->path().string() << endl;
            } else {
                // cout << "is a file" << endl;
                // cout << iter->path().string() << endl;

                wxString strVendor    = from_u8(iter->path().string()).BeforeLast('.');
                strVendor             = strVendor.AfterLast('\\');
                strVendor             = strVendor.AfterLast('/');
                wxString strExtension = from_u8(iter->path().string()).AfterLast('.').Lower();

                if (w2s(strVendor) == PresetBundle::SM_BUNDLE && strExtension.CmpNoCase("json") == 0)
                    LoadProfileFamily(w2s(strVendor), iter->path().string());
            }
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

        // string                                others_targetPath = rsrc_vendor_dir.string();
        boost::filesystem::directory_iterator others_endIter;
        for (boost::filesystem::directory_iterator iter(rsrc_vendor_dir); iter != others_endIter; iter++) {
            if (boost::filesystem::is_directory(*iter)) {
                // cout << "is dir" << endl;
                // cout << iter->path().string() << endl;
            } else {
                // cout << "is a file" << endl;
                // cout << iter->path().string() << endl;
                wxString strVendor    = from_u8(iter->path().string()).BeforeLast('.');
                strVendor             = strVendor.AfterLast('\\');
                strVendor             = strVendor.AfterLast('/');
                wxString strExtension = from_u8(iter->path().string()).AfterLast('.').Lower();

                if (w2s(strVendor) != PresetBundle::SM_BUNDLE && strExtension.CmpNoCase("json") == 0)
                    LoadProfileFamily(w2s(strVendor), iter->path().string());
            }
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

        // LoadProfileFamily(PresetBundle::BBL_BUNDLE, bbl_bundle_path.string());

        const auto enabled_filaments = wxGetApp().app_config->has_section(AppConfig::SECTION_FILAMENTS) ?
                                           wxGetApp().app_config->get_section(AppConfig::SECTION_FILAMENTS) :
                                           std::map<std::string, std::string>();
        m_appconfig_new.set_vendors(*wxGetApp().app_config);
        m_appconfig_new.set_section(AppConfig::SECTION_FILAMENTS, enabled_filaments);

        for (auto it = m_ProfileJson["model"].begin(); it != m_ProfileJson["model"].end(); ++it) {
            if (it.value().is_object()) {
                json&       temp_model      = it.value();
                std::string model_name      = temp_model["model"];
                std::string vendor_name     = temp_model["vendor"];
                std::string nozzle_diameter = temp_model["nozzle_diameter"];
                std::string selected;
                boost::trim(nozzle_diameter);
                std::string nozzle;
                bool        enabled = false;
                bool        any_enabled = false;
                while (nozzle_diameter.size() > 0) {
                    auto pos = nozzle_diameter.find(';');
                    if (pos != std::string::npos) {
                        nozzle  = nozzle_diameter.substr(0, pos);
                        enabled = m_appconfig_new.get_variant(vendor_name, model_name, nozzle);
                        any_enabled = any_enabled || enabled;
                        nozzle_diameter = nozzle_diameter.substr(pos + 1);
                        boost::trim(nozzle_diameter);
                    } else {
                        enabled = m_appconfig_new.get_variant(vendor_name, model_name, nozzle_diameter);
                        any_enabled = any_enabled || enabled;
                        break;
                    }
                }
                temp_model["nozzle_selected"] = any_enabled ? temp_model["nozzle_diameter"] : "";
                // m_ProfileJson["model"][a]["nozzle_selected"]
            }
        }

        if (m_ProfileJson["model"].size() == 1) {
            std::string strNozzle                        = m_ProfileJson["model"][0]["nozzle_diameter"];
            m_ProfileJson["model"][0]["nozzle_selected"] = strNozzle;
        }

        for (auto it = m_ProfileJson["filament"].begin(); it != m_ProfileJson["filament"].end(); ++it) {
            // json temp_filament = it.value();
            std::string filament_name = it.key();
            if (enabled_filaments.find(filament_name) != enabled_filaments.end())
                m_ProfileJson["filament"][filament_name]["selected"] = 1;
        }

        //----region
        m_Region                = wxGetApp().app_config->get("region");
        m_ProfileJson["region"] = m_Region;

        m_ProfileJson["network_plugin_install"]     = wxGetApp().app_config->get("app", "installed_networking");
        m_ProfileJson["network_plugin_compability"] = wxGetApp().is_compatibility_version() ? "1" : "0";
        network_plugin_ready                        = wxGetApp().is_compatibility_version();

        StealthMode                   = wxGetApp().app_config->get_bool("app", "stealth_mode");
        m_ProfileJson["stealth_mode"] = StealthMode;
    } catch (std::exception& e) {
        // wxLogMessage("GUIDE: load_profile_error  %s ", e.what());
        //  wxMessageBox(e.what(), "", MB_OK);
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ", error: " << e.what() << std::endl;
    }
    lock.unlock(); // release before marking ready / scheduling UI work

    m_profile_ready.store(true, std::memory_order_release);
    if (!m_destroy.load(std::memory_order_acquire))
        CallAfter([this] {
            FlushPendingProfileRequest();
        });

    return 0;
}

// Precondition: the caller (LoadProfile) holds m_ProfileJson_mutex for the
// whole load. The TBB workers below read the shared m_ProfileJson via const
// references without locking; that is only race-free because every other
// accessor of the global locks the same mutex and this thread owns it here.
int WebPresetDialog::LoadProfileFamily(std::string strVendor, std::string strFilePath)
{
    // wxString strFolder = strFilePath.BeforeLast(boost::filesystem::path::preferred_separator);
    boost::filesystem::path file_path(strFilePath);
    boost::filesystem::path vendor_dir = boost::filesystem::absolute(file_path.parent_path() / strVendor).make_preferred();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  vendor path %1%.") % vendor_dir.string();
    try {
        // wxLogMessage("GUIDE: json_path1  %s", w2s(strFilePath));

        std::string vendor_contents;
        LoadFile(strFilePath, vendor_contents);
        json jLocal = json::parse(vendor_contents, nullptr, false);
        if (jLocal.is_discarded() || !jLocal.is_object()) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": vendor index " << strFilePath << " malformed, skipped";
            return -1;
        }

        // BBS:models
        json pmodels = jLocal["machine_model_list"];
        int  nsize   = pmodels.size();

        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  got %1% machine models") % nsize;

        {
            const json &pmodels_ro = pmodels;
            load_section(nsize, m_destroy, [&](int n, json &slot) {
                json OneModel = pmodels_ro.at(n);
                if (!OneModel.is_object() || !OneModel["name"].is_string() || !OneModel["sub_path"].is_string()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: machine model " << n << " of vendor " << strVendor << " malformed, skipped";
                    return;
                }

                OneModel["model"] = OneModel["name"];
                OneModel.erase("name");

                std::string s1 = OneModel["model"];
                std::string s2 = OneModel["sub_path"];

                boost::system::error_code ec;
                boost::filesystem::path sub_path = boost::filesystem::absolute(vendor_dir / s2).make_preferred();
                if (!boost::filesystem::exists(sub_path, ec) || ec) return;
                std::string sub_file = sub_path.string();

                std::string contents;
                LoadFile(sub_file, contents);
                json pm = json::parse(contents, nullptr, false);
                if (pm.is_discarded() || !pm.is_object() || !pm["nozzle_diameter"].is_string()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: model file " << sub_file << " malformed, skipped";
                    return;
                }

                OneModel["vendor"]    = strVendor;
                std::string NozzleOpt = pm["nozzle_diameter"];
                StringReplace(NozzleOpt, " ", "");
                OneModel["nozzle_diameter"] = NozzleOpt;
                OneModel["materials"]       = pm["default_materials"];

                std::string             cover_file = s1 + "_cover.png";
                boost::filesystem::path cover_path = boost::filesystem::absolute(boost::filesystem::path(resources_dir()) / "/profiles/" /
                                                                                 strVendor / cover_file)
                                                         .make_preferred();
                if (!boost::filesystem::exists(cover_path, ec) || ec) {
                    cover_path = (boost::filesystem::absolute(boost::filesystem::path(resources_dir()) / "/web/image/printer/") / cover_file)
                                     .make_preferred();
                }
                OneModel["cover"] = cover_path.string();

                OneModel["nozzle_selected"] = "";

                slot = std::move(OneModel);
            }, [this](json &item) { m_ProfileJson["model"].push_back(std::move(item)); });
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

        // BBS:Machine
        json pmachine = jLocal["machine_list"];
        nsize         = pmachine.size();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  got %1% machines") % nsize;
        {
            const json &pmachine_ro = pmachine;
            load_section(nsize, m_destroy, [&](int n, json &slot) {
                json OneMachine = pmachine_ro.at(n);

                // Validate here: the serial merge below reads slot["name"]
                // unguarded, so a malformed entry must drop only itself.
                if (!OneMachine.is_object() || !OneMachine["name"].is_string() || !OneMachine["sub_path"].is_string()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: machine " << n << " of vendor " << strVendor << " malformed, skipped";
                    return;
                }

                std::string s2 = OneMachine["sub_path"];

                boost::system::error_code ec;
                boost::filesystem::path sub_path = boost::filesystem::absolute(vendor_dir / s2).make_preferred();
                if (!boost::filesystem::exists(sub_path, ec) || ec) return;
                std::string sub_file = sub_path.string();

                std::string contents;
                LoadFile(sub_file, contents);
                json pm = json::parse(contents, nullptr, false);
                if (pm.is_discarded() || !pm.is_object()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: machine file " << sub_file << " malformed, skipped";
                    return;
                }

                if (pm["instantiation"] == "true") {
                    const json &nd = pm["nozzle_diameter"];
                    if (!nd.is_array() && !nd.is_null()) {
                        BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: machine file " << sub_file << " has malformed nozzle_diameter, skipped";
                        return;
                    }
                    OneMachine["model"]  = pm["printer_model"];
                    OneMachine["nozzle"] = (nd.is_array() && !nd.empty()) ? nd[0] : json();

                    slot = std::move(OneMachine);
                }
            }, [this](json &item) {
                std::string s1 = item["name"];
                m_ProfileJson["machine"][s1] = std::move(item);
            });
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

        // BBS:Filament
        json pFilament = jLocal["filament_list"];
        json tFilaList = json::object();
        nsize          = pFilament.size();

        for (int n = 0; n < nsize; n++) {
            json OneFF = pFilament.at(n);
            if (!OneFF.is_object() || !OneFF["name"].is_string()) continue;

            std::string s1 = OneFF["name"];

            tFilaList[s1] = OneFF;
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "Vendor: " << strVendor << ", tFilaList Add: " << s1;
        }

        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  got %1% filaments") % nsize;
        {
            const json &pFilament_ro        = pFilament;
            const json &tFilaList_ro        = tFilaList;
            const json &machines_ro         = m_ProfileJson["machine"];
            const json &loaded_filaments_ro = m_ProfileJson["filament"];
            load_section(nsize, m_destroy, [&](int n, json &slot) {
                json OneFF = pFilament_ro.at(n);
                if (!OneFF.is_object() || !OneFF["name"].is_string() || !OneFF["sub_path"].is_string()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: filament " << n << " of vendor " << strVendor << " malformed, skipped";
                    return;
                }

                std::string s1 = OneFF["name"];
                std::string s2 = OneFF["sub_path"];

                if (loaded_filaments_ro.contains(s1)) return;

                boost::system::error_code ec;
                boost::filesystem::path sub_path = boost::filesystem::absolute(vendor_dir / s2).make_preferred();
                if (!boost::filesystem::exists(sub_path, ec) || ec) return;
                std::string sub_file = sub_path.string();

                std::string contents;
                LoadFile(sub_file, contents);
                if (contents == "") return;
                json pm = json::parse(contents, nullptr, false);
                if (pm.is_discarded() || !pm.is_object()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: filament file " << sub_file << " malformed, skipped";
                    return;
                }

                bool instant = (pm["instantiation"] == "true");
                BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << "Load Filament:" << s1 << ",Path:" << sub_file << ",instantiation?" << (instant ? "true" : "false");

                if (!instant) return;

                std::string sV;
                std::string sT;

                int nRet = GetFilamentInfo(vendor_dir.string(), tFilaList_ro, sub_file, sV, sT);
                if (nRet != 0) {
                    BOOST_LOG_TRIVIAL(info)
                        << __FUNCTION__ << "Load Filament:" << s1 << ",GetFilamentInfo Failed, Vendor:" << sV << ",Type:" << sT;
                    return;
                }

                OneFF["vendor"] = sV;
                OneFF["type"]   = sT;

                OneFF["models"] = "";

                const json &pPrinters = pm["compatible_printers"];
                std::string ModelList = "";
                if (pPrinters.is_array()) {
                    for (const json &printer : pPrinters) {
                        if (!printer.is_string()) continue;
                        std::string sP = printer;
                        if (!machines_ro.contains(sP)) continue;
                        const json &m = machines_ro.at(sP);
                        if (!m.contains("model") || !m["model"].is_string() || !m.contains("nozzle") || !m["nozzle"].is_string()) continue;
                        std::string mModel  = m["model"];
                        std::string mNozzle = m["nozzle"];

                        ModelList += "[" + mModel + "++" + mNozzle + "]";
                    }
                }

                OneFF["models"]   = ModelList;
                OneFF["selected"] = 0;

                slot = std::move(OneFF);
            }, [this](json &item) {
                std::string s1 = item["name"];
                // first occurrence wins, matching the old serial semantics
                if (!m_ProfileJson["filament"].contains(s1))
                    m_ProfileJson["filament"][s1] = std::move(item);
            });
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

        // process
        json pProcess = jLocal["process_list"];
        nsize         = pProcess.size();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(",  got %1% processes") % nsize;
        {
            const json &pProcess_ro = pProcess;
            load_section(nsize, m_destroy, [&](int n, json &slot) {
                json OneProcess = pProcess_ro.at(n);
                if (!OneProcess.is_object() || !OneProcess["sub_path"].is_string()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: process " << n << " of vendor " << strVendor << " malformed, skipped";
                    return;
                }

                std::string s2 = OneProcess["sub_path"];
                boost::system::error_code ec;
                boost::filesystem::path sub_path = boost::filesystem::absolute(vendor_dir / s2).make_preferred();
                if (!boost::filesystem::exists(sub_path, ec) || ec) return;
                std::string sub_file = sub_path.string();

                std::string contents;
                LoadFile(sub_file, contents);
                json pm = json::parse(contents, nullptr, false);
                if (pm.is_discarded() || !pm.is_object()) {
                    BOOST_LOG_TRIVIAL(warning) << "LoadProfileFamily: process file " << sub_file << " malformed, skipped";
                    return;
                }

                if (pm["instantiation"] == "true") slot = std::move(OneProcess);
            }, [this](json &item) { m_ProfileJson["process"].push_back(std::move(item)); });
            if (m_destroy.load(std::memory_order_acquire)) return 0;
        }

    } catch (nlohmann::detail::parse_error& err) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << strFilePath
                                 << " got a nlohmann::detail::parse_error, reason = " << err.what();
        return -1;
    } catch (std::exception& e) {
        // wxMessageBox(e.what(), "", MB_OK);
        // wxLogMessage("GUIDE: LoadFamily Error: %s", e.what());
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << strFilePath << " got exception: " << e.what();
        return -1;
    }

    return 0;
}

void WebPresetDialog::StrReplace(std::string& strBase, std::string strSrc, std::string strDes)
{
    int pos    = 0;
    int srcLen = strSrc.size();
    int desLen = strDes.size();
    pos        = strBase.find(strSrc, pos);
    while ((pos != std::string::npos)) {
        strBase.replace(pos, srcLen, strDes);
        pos = strBase.find(strSrc, (pos + desLen));
    }
}

std::string WebPresetDialog::w2s(wxString sSrc) { return std::string(sSrc.mb_str()); }

void WebPresetDialog::GetStardardFilePath(std::string& FilePath)
{
    StrReplace(FilePath, "\\", w2s(wxString::Format("%c", boost::filesystem::path::preferred_separator)));
    StrReplace(FilePath, "/", w2s(wxString::Format("%c", boost::filesystem::path::preferred_separator)));
}

bool WebPresetDialog::LoadFile(std::string jPath, std::string& sContent)
{
    try {
        boost::nowide::ifstream t(jPath);
        std::stringstream       buffer;
        buffer << t.rdbuf();
        sContent = buffer.str();
        BOOST_LOG_TRIVIAL(trace) << __FUNCTION__ << boost::format(", load %1% into buffer") % jPath;
    } catch (std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ",  got exception: " << e.what();
        return false;
    }

    return true;
}

int WebPresetDialog::DownloadPlugin()
{
    return wxGetApp().download_plugin(
        "plugins", "network_plugin.zip",
        [this](int status, int percent, bool& cancel) { return ShowPluginStatus(status, percent, cancel); }, nullptr);
}

int WebPresetDialog::InstallPlugin()
{
    return wxGetApp().install_plugin("plugins", "network_plugin.zip",
                                     [this](int status, int percent, bool& cancel) { return ShowPluginStatus(status, percent, cancel); });
}

int WebPresetDialog::ShowPluginStatus(int status, int percent, bool& cancel)
{
    // TODO
    return 0;
}

}} // namespace Slic3r::GUI
