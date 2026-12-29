#ifndef slic3r_MacDarkMode_hpp_
#define slic3r_MacDarkMode_hpp_

#include <wx/event.h>

#include <functional>
#include <string>

namespace Slic3r {
namespace GUI {

#if __APPLE__
extern bool mac_dark_mode();
extern double mac_max_scaling_factor();
extern void set_miniaturizable(void * window);
void WKWebView_evaluateJavaScript(void * web, wxString const & script, void (*callback)(wxString const &));
// Evaluates `script`, whose value is a string, and hands it to `done` on the main thread:
// done(true, value), or done(false, why). The completion holds `done` alone, never the web view.
void WKWebView_evaluateJavaScriptForResult(void * web, wxString const & script, std::function<void(bool, const std::string&)> done);
void WKWebView_setTransparentBackground(void * web);
void WKWebView_force_display(void * web);
double WKWebView_pageZoom(void * web);
void WKWebView_setPageZoom(void * web, double zoom);
void set_tag_when_enter_full_screen(bool isfullscreen);
void set_title_colour_after_set_title(void * window);
// Keeps a top-level window (by its GetHandle()) above `parent` while `keep` holds, as a Cocoa child
// window: it stays in sight when the parent is raised and moves with it. wx never attaches dialogs this
// way (it broke modal dialogs across Spaces), so a macOS dialog otherwise falls behind a raised parent.
void keep_window_above(void * window, void * parent, bool keep);
// Turns AppKit's window open and close animations off while the screens sleep. Called once, at startup.
void pause_window_animations_while_screens_sleep();
// Registers NSWorkspace system sleep/wake observers on the shared workspace notification center.
// `on_will_sleep` runs synchronously on the posting main thread so callers can tear down network
// sockets before macOS suspends; `on_did_wake` runs on the main queue after wake. Pass the
// returned opaque token to unregister_system_sleep_observers() during shutdown.
void* register_system_sleep_observers(std::function<void()> on_will_sleep, std::function<void()> on_did_wake);
void  unregister_system_sleep_observers(void* observers);
void initGestures(void * view,  wxEvtHandler * handler);
void openFolderForFile(wxString const & file);
void StaticGroup_layoutBadge(void * group, void * badge);
#endif


} // namespace GUI
} // namespace Slic3r

#endif // MacDarkMode_h
