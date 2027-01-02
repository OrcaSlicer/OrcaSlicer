#include "PrinterWebView.hpp"

#include "PrinterWebViewHandler.hpp"
#include "I18N.hpp"

#include "slic3r/GUI/PrinterWebView.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include <slic3r/GUI/Widgets/WebView.hpp>
#include <slic3r/GUI/Widgets/WebViewHostDialog.hpp>
#include "slic3r/Utils/Http.hpp"
#include "slic3r/Utils/Moonraker.hpp"
#include "slic3r/Utils/PrintHost.hpp"

#include "libslic3r_version.h"
#include <libslic3r/PrintConfig.hpp>
#include "libslic3r/Utils.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PresetBundle.hpp"

#include <boost/log/trivial.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>

#include <nlohmann/json.hpp>

#include <wx/event.h>
#include <wx/frame.h>
#include <wx/panel.h>
#include <wx/gdicmn.h>
#include <wx/log.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/toolbar.h>
#include <wx/utils.h>
#include <wx/weakref.h>
#include <wx/webview.h>

#include <algorithm>
#include <iterator>
#include <memory>
#include <utility>

class wxWindow;

#ifdef __linux__
#include <webkit2/webkit2.h>
#endif
#ifdef __APPLE__
#include "slic3r/Utils/MacDarkMode.hpp"
#endif

namespace Slic3r {
namespace GUI {

#ifdef __linux__
// Workaround for #7210: WebKitGTK crashes on vue-resize's hidden <object> probe used by
// older Fluidd/Mainsail pages. Swap that <object> for a <div> shim at appendChild time
// and bridge resize events through a fake contentDocument.defaultView so vue-resize keeps
// working. Workaround proposed by @VittC.
static void inject_vue_resize_workaround(wxWebView *webView)
{
    webView->AddUserScript(
        "(function() {"
        "  'use strict';"
        "  function isVueResizeObject(el) {"
        "    return el && el.tagName === 'OBJECT'"
        "        && el.type === 'text/html'"
        "        && el.getAttribute('aria-hidden') === 'true'"
        "        && el.getAttribute('tabindex') === '-1';"
        "  }"
        "  function isResizeObserverParent(p) {"
        "    return p && p.classList && p.classList.contains('resize-observer');"
        "  }"
        "  function makeShim(orig, parentForRO) {"
        "    var shim = document.createElement('div');"
        "    shim.setAttribute('aria-hidden', 'true');"
        "    shim.setAttribute('tabindex', '-1');"
        "    shim.style.display = 'none';"
        "    var fakeWin = document.createElement('div');"
        "    var ro = null;"
        "    var origRemoveEL = fakeWin.removeEventListener.bind(fakeWin);"
        "    fakeWin.removeEventListener = function(type, fn, opts) {"
        "      origRemoveEL(type, fn, opts);"
        "      if (type === 'resize' && ro) { ro.disconnect(); ro = null; }"
        "    };"
        "    Object.defineProperty(shim, 'contentDocument', {"
        "      configurable: true,"
        "      get: function() { return { defaultView: fakeWin }; }"
        "    });"
        "    Object.defineProperty(shim, 'contentWindow', {"
        "      configurable: true,"
        "      get: function() { return fakeWin; }"
        "    });"
        "    if (typeof orig.onload === 'function') { shim.onload = orig.onload; }"
        "    queueMicrotask(function() {"
        "      if (parentForRO && typeof ResizeObserver !== 'undefined') {"
        "        ro = new ResizeObserver(function() {"
        "          fakeWin.dispatchEvent(new Event('resize'));"
        "        });"
        "        ro.observe(parentForRO);"
        "      }"
        "      if (typeof shim.onload === 'function') {"
        "        try { shim.onload(new Event('load')); } catch (e) {}"
        "      }"
        "      shim.dispatchEvent(new Event('load'));"
        "    });"
        "    return shim;"
        "  }"
        "  var origAppend = Node.prototype.appendChild;"
        "  Node.prototype.appendChild = function(child) {"
        "    if (isResizeObserverParent(this) && isVueResizeObject(child)) {"
        "      return origAppend.call(this, makeShim(child, this));"
        "    }"
        "    return origAppend.call(this, child);"
        "  };"
        "  var origInsertBefore = Node.prototype.insertBefore;"
        "  Node.prototype.insertBefore = function(child, ref) {"
        "    if (isResizeObserverParent(this) && isVueResizeObject(child)) {"
        "      return origInsertBefore.call(this, makeShim(child, this), ref);"
        "    }"
        "    return origInsertBefore.call(this, child, ref);"
        "  };"
        "  console.log('[vr-fix] vue-resize WebKitGTK patch active');"
        "})();",
        wxWEBVIEW_INJECT_AT_DOCUMENT_START
    );
}
#endif

static const char* const ZOOM_KEY = "printer_webview_zoom";

// WKWebView and WebKitGTK leave zooming to the application, so the page asks for the zoom steps
// through the "wx" message handler. WebView2 zooms on Ctrl+wheel itself and would handle the keys
// too, but its Ctrl+0 returns to the zoom last set by SetZoomFactor(), the saved one, not to 100%.
static void add_zoom_shortcuts(wxWebView *webView)
{
    webView->AddUserScript(
        "(function() {"
        "  function zoom(step) {"
        "    if (window.wx) window.wx.postMessage('orca_zoom:' + step);"
        "  }"
        "  window.addEventListener('keydown', function(e) {"
        "    if (!e.metaKey && !e.ctrlKey) return;"
        "    var step = e.key === '-' ? -1 : (e.key === '=' || e.key === '+') ? 1 : e.key === '0' ? 0 : null;"
        "    if (step === null) return;"
        "    e.preventDefault();"
        "    zoom(step);"
        "  }, true);"
#ifndef __WXMSW__
        // A touchpad sends a stream of small wheel events, so take at most one step per 100 ms.
        "  var last = 0;"
        "  window.addEventListener('wheel', function(e) {"
        "    if (!e.ctrlKey || e.deltaY === 0) return;"
        "    e.preventDefault();"
        "    if (e.timeStamp - last < 100) return;"
        "    last = e.timeStamp;"
        "    zoom(e.deltaY < 0 ? 1 : -1);"
        "  }, { capture: true, passive: false });"
#endif
        "})();",
        wxWEBVIEW_INJECT_AT_DOCUMENT_START
    );
}

static double zoom_factor(wxWebView *webView)
{
#ifdef __APPLE__
    return WKWebView_pageZoom(webView->GetNativeBackend());
#else
    return webView->GetZoomFactor();
#endif
}

static void set_zoom_factor(wxWebView *webView, double zoom)
{
#ifdef __APPLE__
    WKWebView_setPageZoom(webView->GetNativeBackend(), zoom);
#else
    webView->SetZoomFactor(zoom);
#endif
}

// The strings of the page shown when the printer has no connection set up
// (resources/web/orca/missing_connection.html), keyed by its data-i18n ids.
static void add_page_strings(wxWebView *webView)
{
    const nlohmann::json strings = {
        {"printer_connection", _u8L("Printer Connection")},
        {"printer_connection_setup", _u8L("Please set up your printer connection to view the device.")},
    };
    webView->AddUserScript(wxString::FromUTF8(WebViewHostDialog::localized_strings_script(strings)));
    // Stamps data-orca-theme before first paint; the view is in g_webviews, so a theme change reloads it.
    // This view also shows third-party printer UIs (OctoPrint, Fluidd, Mainsail), so the theme is
    // limited to Orca's own local pages.
    webView->AddUserScript(wxString::FromUTF8(
        "if(location.protocol==='file:'){" + WebViewHostDialog::theme_user_script() + "}"));
}

DynamicPrintConfig with_connected_host(DynamicPrintConfig config)
{
    DeviceManager* devices = wxGetApp().getDeviceManager();
    if (devices == nullptr || !config.opt_string("print_host").empty())
        return config;
    const std::string agent_id = devices->get_current_printer_agent_id();
    MachineObject*    machine  = devices->get_selected_machine();
    // The selection can still be that of the printer used before.
    if (machine == nullptr || machine->printer_agent_id != agent_id) {
        const auto machines = devices->get_my_machine_list(agent_id);
        machine             = machines.size() == 1 ? machines.begin()->second : nullptr;
    }
    if (machine != nullptr && !machine->get_dev_ip().empty())
        config.set_key_value("print_host", new ConfigOptionString(machine->get_web_ui_host()));
    return config;
}

wxString bundled_device_page(const DynamicPrintConfig& preset)
{
    const auto* extension = preset.option<ConfigOptionString>("slicing_extension");
    const auto* host_type = preset.option<ConfigOptionEnum<PrintHostType>>("host_type");
    if (extension == nullptr || extension->value != "fibreseek" || host_type == nullptr || host_type->value != htMoonraker)
        return {};
    DynamicPrintConfig config = with_connected_host(preset);
    if (config.opt_string("print_host").empty())
        return {};
    // The addresses are part of the URL so that another printer's page is loaded afresh.
    const std::string query = "?api=" + Http::url_encode(Moonraker(&config).url("")) +
                              "&web=" + Http::url_encode(PrintHost::get_print_host_webui(&config));
    return file_url_from_path(boost::filesystem::path(resources_dir()) / "web/fibreseek/index.html") + from_u8(query);
}

void open_printer_web_window(const wxString& url, const wxString& apikey)
{
    static wxWeakRef<wxFrame> s_frame;
    static PrinterWebView*    s_view = nullptr; // a child of s_frame
    if (!s_frame) {
        s_frame = new wxFrame(wxGetApp().mainframe, wxID_ANY, _L("Printer web interface"));
        s_frame->SetSize(s_frame->FromDIP(wxSize(1280, 860)));
        s_frame->CentreOnParent();
        s_view = new PrinterWebView(s_frame);
    }
    s_frame->Show();
    if (s_frame->IsIconized())
        s_frame->Iconize(false);
    s_frame->Raise();
    wxString page = url;
    s_view->load_url(page, apikey);
}

PrinterWebView::PrinterWebView(wxWindow *parent, bool agent_view)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize)
    , m_browser(nullptr)
    , m_zoomFactor(100)
    , m_apikey()
    , m_apikey_sent(false)
    , m_url_deferred()
    , m_handler(std::make_unique<PrinterWebViewHandler>(*this))
    , m_agent_view(agent_view)
 {

    wxBoxSizer* topsizer = new wxBoxSizer(wxVERTICAL);

      // Create the webview
    create_browser();
    m_reset_on_show = WebView::NeedsRecreateOnShow();

    SetSizer(topsizer);

    topsizer->Add(m_browser, wxSizerFlags().Expand().Proportion(1));

    // Log backend information
    /* m_browser->GetUserAgent() may lead crash
    if (wxGetApp().get_mode() == comDevelop) {
        wxLogMessage(wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("Backend: %s Version: %s", m_browser->GetClassInfo()->GetClassName(),
            wxWebView::GetBackendVersionInfo().ToString());
        wxLogMessage("User Agent: %s", m_browser->GetUserAgent());
    }
    */

    //Connect the idle events
    Bind(wxEVT_CLOSE_WINDOW, &PrinterWebView::OnClose, this);

 }

PrinterWebView::~PrinterWebView()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " Start";
    SetEvtHandlerEnabled(false);
    m_handler.reset();

    // Destroy the webview
    if(m_browser){
        m_browser->Destroy();
        m_browser = nullptr;
    }


    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << " End";
}

void PrinterWebView::create_browser()
{
    m_browser = WebView::CreateWebView(this, "");
    add_page_strings(m_browser);
    add_zoom_shortcuts(m_browser);

#ifdef __linux__
    inject_vue_resize_workaround(m_browser);

    auto cookiesPath = boost::filesystem::path(data_dir() + "/cache/cookies.db");
    auto wv = static_cast<WebKitWebView*>(m_browser->GetNativeBackend());
    auto wv_ctx = webkit_web_view_get_context(wv);
    auto cookieManager = webkit_web_context_get_cookie_manager(wv_ctx);
    webkit_cookie_manager_set_persistent_storage(cookieManager, cookiesPath.c_str(), WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
#endif

    m_browser->Bind(wxEVT_WEBVIEW_ERROR, &PrinterWebView::OnError, this);
    m_browser->Bind(wxEVT_WEBVIEW_LOADED, &PrinterWebView::OnLoaded, this);
    m_browser->Bind(wxEVT_WEBVIEW_NEWWINDOW, &PrinterWebView::OnNewWindow, this);
    m_browser->Bind(wxEVT_WEBVIEW_SCRIPT_MESSAGE_RECEIVED, &PrinterWebView::OnScriptMessage, this);
    update_mode();
}

void PrinterWebView::reset_browser()
{
    m_browser->Destroy(); // also removes it from the sizer
    create_browser();
    GetSizer()->Add(m_browser, wxSizerFlags().Expand().Proportion(1));
    Layout();

    // OnLoaded may have cleared m_url_deferred already, so requeue the last url for Show().
    m_apikey_sent  = false;
    m_url_loaded   = false;
    m_url_deferred = m_url;
    m_agent_loading = false;
    m_agent_attempted = false;
}

// Same lookup as create_printer_webview_handler().
static PrintHostType active_host_type()
{
    if (wxGetApp().preset_bundle == nullptr)
        return htOctoPrint;
    return wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnum<PrintHostType>>("host_type")->value;
}

void PrinterWebView::load_url(wxString& url, wxString apikey)
{
//    this->Show();
//    this->Raise();
    const PrintHostType host_type = active_host_type();
    // Selecting the tab requests the same page again; navigating would reload it and drop its state.
    if (m_url_loaded && url == m_url && apikey == m_apikey && host_type == m_host_type)
        return;

    m_url = url;
    m_apikey = apikey;
    m_host_type = host_type;
    // WebView2 drops the zoom the user set on the page when it navigates.
    save_zoom();
    m_apikey_sent = false;
    m_url_loaded = false;
    m_handler = create_printer_webview_handler(*this);

    // Orca: IsShownOnScreen(), not IsShown(): the idle prebuild builds this view inside the hidden
    // Device tab, and a new panel counts as shown, so the page and its camera stream would start
    // before the tab is opened. Show() loads the deferred page.
    if (this->IsShownOnScreen()) {
        //ORCA: m_url_deferred will be cleared on load success
        //m_url_deferred.clear();
        m_browser->LoadURL(url);
    } else {
        m_url_deferred = url;
    }
    //m_browser->SetFocus();
    UpdateState();
}

void PrinterWebView::load_agent_url(const wxString& url)
{
    if (url == m_url)
        return;
    clear_agent_page();
    m_url = url;
    m_url_deferred = url;
    m_url_loaded = false;
    if (!url.empty() && IsShownOnScreen()) {
        m_agent_loading = true;
        m_agent_attempted = true;
        m_browser->LoadURL(url);
    }
}

void PrinterWebView::clear_agent_page()
{
    if (m_url.empty())
        return;
    m_url.clear();
    m_url_deferred.clear();
    // Navigation to about:blank is asynchronous. Hide and replace the old browser
    // immediately so its printer page cannot remain visible during a switch.
    m_browser->Hide();
    reset_browser();
}

bool PrinterWebView::Show(bool show)
{
    if (show && std::exchange(m_reset_on_show, false))
        reset_browser();
    if (show && !m_url_deferred.empty() &&
        (!m_agent_view || (!m_agent_loading && (!m_agent_attempted || !IsShown())))) {
        const wxString url = m_url_deferred;
        if (m_agent_view) {
            m_agent_loading = true;
            m_agent_attempted = true;
        }
        m_browser->LoadURL(url);
        //ORCA: m_url_deferred will be cleared on load success
        //m_url_deferred.clear();
    }
    return wxPanel::Show(show);
}

void PrinterWebView::reload()
{
    m_browser->Reload();
}

void PrinterWebView::save_zoom()
{
    // Before a page has loaded, WebView2 may not have created the controller GetZoomFactor() reads.
    if (!m_url_loaded)
        return;
    // The stub used when no web view backend is available reports 0.
    if (const double zoom = zoom_factor(m_browser); zoom > 0.)
        wxGetApp().app_config->set(ZOOM_KEY, float_to_string_decimal_point(zoom));
}

void PrinterWebView::step_zoom(int step)
{
    // The zoom levels of Chromium-based browsers, WebView2 included.
    static constexpr double levels[] = {0.25, 1. / 3., 0.5, 2. / 3., 0.75, 0.8, 0.9, 1., 1.1, 1.25, 1.5, 1.75, 2., 2.5, 3., 4., 5.};
    const double zoom = zoom_factor(m_browser);
    double next = 1.;
    if (step > 0) {
        const auto it = std::upper_bound(std::begin(levels), std::end(levels), zoom + 0.001);
        next = it == std::end(levels) ? *std::prev(it) : *it;
    } else if (step < 0) {
        const auto it = std::lower_bound(std::begin(levels), std::end(levels), zoom - 0.001);
        next = it == std::begin(levels) ? *it : *std::prev(it);
    }
    set_zoom_factor(m_browser, next);
    save_zoom();
}

void PrinterWebView::update_mode()
{
    m_browser->EnableAccessToDevTools(wxGetApp().app_config->get_bool("developer_mode"));
}

/**
 * Method that retrieves the current state from the web control and updates the
 * GUI the reflect this current state.
 */
void PrinterWebView::UpdateState() {
  // SetTitle(m_browser->GetCurrentTitle());

}

void PrinterWebView::OnClose(wxCloseEvent& evt)
{
    this->Hide();
}

void PrinterWebView::SendAPIKey()
{
    if (m_apikey_sent || m_apikey.IsEmpty())
        return;
    m_apikey_sent   = true;
    wxString script = wxString::Format(R"(
    // Check if window.fetch exists before overriding
    if (window.fetch) {
        const originalFetch = window.fetch;
        window.fetch = function(input, init = {}) {
            init.headers = init.headers || {};
            init.headers['X-API-Key'] = '%s';
            return originalFetch(input, init);
        };
    }
)",
                                       m_apikey);
    m_browser->RemoveAllUserScripts();
    
#ifdef __WXGTK__
    // WebKitGTK keeps the handler and loses only its window.wx alias. Adding the handler again would
    // connect a second signal handler, which delivers every message twice.
    m_browser->AddUserScript("window.wx = window.webkit.messageHandlers.wx;");
#else
    // RemoveAllUserScripts causes WebView to forget about our script message handler, 
    // so re-add it here.
    m_browser->RemoveScriptMessageHandler("wx");
    // Marked so that CreateWebView()'s deferred add, if it is still queued, skips the duplicate.
    WebView::MarkScriptMessageHandlerAdded(m_browser);
    if (!m_browser->AddScriptMessageHandler("wx"))
        wxLogError("Could not add script message handler");
#endif

#ifdef __linux__
    // Re-inject the vue-resize/WebKitGTK workaround that RemoveAllUserScripts just cleared.
    inject_vue_resize_workaround(m_browser);
#endif
    add_page_strings(m_browser);
    add_zoom_shortcuts(m_browser);

    m_browser->AddUserScript(script);
    m_browser->Reload();
}

void PrinterWebView::OnError(wxWebViewEvent &evt)
{
    auto e = "unknown error";
    switch (evt.GetInt()) {
      case wxWEBVIEW_NAV_ERR_CONNECTION:
        e = "wxWEBVIEW_NAV_ERR_CONNECTION";
        break;
      case wxWEBVIEW_NAV_ERR_CERTIFICATE:
        e = "wxWEBVIEW_NAV_ERR_CERTIFICATE";
        break;
      case wxWEBVIEW_NAV_ERR_AUTH:
        e = "wxWEBVIEW_NAV_ERR_AUTH";
        break;
      case wxWEBVIEW_NAV_ERR_SECURITY:
        e = "wxWEBVIEW_NAV_ERR_SECURITY";
        break;
      case wxWEBVIEW_NAV_ERR_NOT_FOUND:
        e = "wxWEBVIEW_NAV_ERR_NOT_FOUND";
        break;
      case wxWEBVIEW_NAV_ERR_REQUEST:
        e = "wxWEBVIEW_NAV_ERR_REQUEST";
        break;
      case wxWEBVIEW_NAV_ERR_USER_CANCELLED:
        e = "wxWEBVIEW_NAV_ERR_USER_CANCELLED";
        break;
      case wxWEBVIEW_NAV_ERR_OTHER:
        e = "wxWEBVIEW_NAV_ERR_OTHER";
        break;
      }
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": error loading page %1% %2% %3% %4%") %evt.GetURL() %evt.GetTarget() %e %evt.GetString();
    // Some wx backends do not set the event object, but all supply the browser's id.
    if (m_agent_view && evt.GetId() == m_browser->GetId() && m_agent_loading)
        m_agent_loading = false;
}

void PrinterWebView::OnLoaded(wxWebViewEvent& evt)
{
    // The web view's initial empty document (about:blank on WebKit) is not the requested page.
    if (evt.GetURL().IsEmpty() || evt.GetURL() == "about:blank")
        return;
    if (m_agent_view) {
        if (evt.GetId() == m_browser->GetId() && m_agent_loading) {
            m_agent_loading = false;
            m_url_loaded = true;
            m_url_deferred.clear();
        }
        return;
    }
    //ORCA: url loaded successfully, safe to clear
    m_url_deferred.clear();
    // WebView2 also reports in-page route changes as loads, and the zoom set here lasts across navigations.
    if (!std::exchange(m_url_loaded, true)) {
        if (const double zoom = string_to_double_decimal_point(wxGetApp().app_config->get(ZOOM_KEY)); zoom > 0.)
            set_zoom_factor(m_browser, zoom);
    }
    SendAPIKey();
  
    if (m_handler != nullptr) {
        m_handler->on_loaded(evt);
        return;
    }
}

void PrinterWebView::OnNewWindow(wxWebViewEvent& evt)
{
  const wxString url = evt.GetURL();
  if (!url.empty())
    wxLaunchDefaultBrowser(url);
  evt.Veto();
}

void PrinterWebView::OnScriptMessage(wxWebViewEvent& evt)
{
  long step = 0;
  if (wxString arg; evt.GetString().StartsWith("orca_zoom:", &arg) && arg.ToLong(&step)) {
    step_zoom(int(step));
    return;
  }
  if (m_handler != nullptr)
    m_handler->on_script_message(evt);
}


} // GUI
} // Slic3r
