#ifndef slic3r_PrinterWebView_hpp_
#define slic3r_PrinterWebView_hpp_


#include "wx/artprov.h"
#include "wx/cmdline.h"
#include "wx/notifmsg.h"
#include "wx/settings.h"
#include <wx/setup.h>
#include <wx/event.h>
#include <wx/webview.h>
#include <wx/string.h>

#if wxUSE_WEBVIEW_EDGE
#include "wx/msw/webview_edge.h"
#endif

#include "wx/webviewarchivehandler.h"
#include "wx/webviewfshandler.h"
#include "wx/numdlg.h"
#include "wx/infobar.h"
#include "wx/filesys.h"
#include "wx/fs_arc.h"
#include "wx/fs_mem.h"
#include "wx/stdpaths.h"
#include <wx/panel.h>
#include <wx/tbarbase.h>
#include "wx/textctrl.h"
#include <wx/timer.h>
#include <memory>
#include "Lazy.hpp"
#include "libslic3r/PrintConfig.hpp"


namespace Slic3r {
namespace GUI {

class PrinterWebViewHandler;

// The settings with the address of the connected printer if they have no print host of their own, as those of a system preset.
DynamicPrintConfig with_connected_host(DynamicPrintConfig config);
// The URL of the device page bundled for the printer of `preset`, which the Device tab shows in place of the printer's
// own web page. Empty for a printer without one, or without an address the page could talk to.
wxString bundled_device_page(const DynamicPrintConfig& preset);
// Shows the printer's own web page in a window of its own, reusing the window that is open.
void open_printer_web_window(const wxString& url, const wxString& apikey);

class PrinterWebView : public wxPanel, public LazyInstance<PrinterWebView> {
public:
    PrinterWebView(wxWindow *parent, bool agent_view = false);
    virtual ~PrinterWebView();

    void load_url(wxString& url, wxString apikey = "");
    void load_agent_url(const wxString& url);
    void clear_agent_page();
    void UpdateState();
    void OnClose(wxCloseEvent& evt);
    void OnError(wxWebViewEvent& evt);
    void OnLoaded(wxWebViewEvent& evt);
    void OnNewWindow(wxWebViewEvent& evt);
    void OnScriptMessage(wxWebViewEvent& evt);
    void reload();
    // The page last requested with load_url().
    const wxString& url() const { return m_url; }
    // Keeps the page's current zoom in the app config, to apply to the pages loaded later.
    void save_zoom();
    void update_mode();

    bool Show(bool show = true) override;

private:
    friend class PrinterWebViewHandler;

    void SendAPIKey();
    // Moves the zoom one level up (step > 0) or down (step < 0), or back to 100% (step 0).
    void step_zoom(int step);
    void create_browser();
    void reset_browser();

    wxWebView* m_browser;
    long m_zoomFactor;
    wxString m_apikey;
    bool m_apikey_sent;
    // Last url passed to load_url(), reloaded after reset_browser().
    wxString m_url;
    wxString m_url_deferred;
    // Host type the page was loaded for; it selects the handler, so a change needs a reload.
    PrintHostType m_host_type{htOctoPrint};
    // True once the page for m_url has finished loading in m_browser.
    bool m_url_loaded{false};
    std::unique_ptr<PrinterWebViewHandler> m_handler;
    bool m_reset_on_show{false};
    bool m_agent_view{false};
    bool m_agent_loading{false};
    bool m_agent_attempted{false};

    // DECLARE_EVENT_TABLE()
};

} // GUI
} // Slic3r

#endif /* slic3r_Tab_hpp_ */
