#pragma once

#include <wx/string.h>
#include <wx/window.h>

namespace Slic3r { namespace GUI { namespace web_hosting {

// Shared by the hosts that show plugin HTML: WebDialog and WebPanel.

// The bundled blank page a plugin web view loads before the plugin HTML is swapped in.
constexpr const char* BOOTSTRAP_PAGE = "web/dialog/WebDialog/blank.html";

// The file:// URL of BOOTSTRAP_PAGE.
wxString bootstrap_url();

// The file:// base URL plugin HTML is loaded against, so relative URLs resolve to bundled resources.
wxString content_base_url();

// Whether `url` is the plugin HTML's base URL, ignoring any fragment. WebKit reports it for the
// injected page, a reload and a failed navigation alike, so a match alone is not a new document.
bool is_content_url(const wxString& url);

// The window.orca bridge of plugin windows and docked panels. Pages tabs ship their own.
const char* orca_bridge_script();

// Keeps a plugin window alive while one of its hooks runs, because an event loop inside the hook (a message box)
// deletes destroyed windows.
class HookRunner
{
public:
    explicit HookRunner(wxWindow& window) : m_window(window) {}

    // Skips the hook once the window's destruction is postponed.
    template<class Hook, class... Args> void run(const Hook& hook, const Args&... args)
    {
        if (m_destroy_postponed)
            return;
        struct Running
        {
            HookRunner& runner;
            explicit Running(HookRunner& r) : runner(r) { ++runner.m_running; }
            ~Running()
            {
                // The hook's caller still uses the window after this returns.
                if (--runner.m_running == 0 && runner.m_destroy_postponed)
                    runner.m_window.CallAfter([&window = runner.m_window]() { window.Destroy(); });
            }
        } running(*this);
        hook(args...);
    }

    // Called by the window's Destroy(), which must leave the window alive when this returns true.
    bool postpone_destroy()
    {
        if (m_running == 0)
            return false;
        m_destroy_postponed = true;
        return true;
    }

private:
    wxWindow& m_window;
    int       m_running{0};
    bool      m_destroy_postponed{false};
};

}}} // namespace Slic3r::GUI::web_hosting
