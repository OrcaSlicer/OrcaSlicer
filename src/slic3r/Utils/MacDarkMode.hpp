#ifndef slic3r_MacDarkMode_hpp_
#define slic3r_MacDarkMode_hpp_

#include <wx/event.h>

#include <functional>
#include <optional>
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
void initGestures(void * view,  wxEvtHandler * handler);
// The trackpad scroll being handled, in points: positive moves the content right and down.
struct MacTrackpadScroll
{
    double delta_x;
    double delta_y;
    bool   began;
    bool   momentum;
};
// Nothing if the current event is not a scroll in the window of `view`, or comes from an ordinary mouse wheel.
std::optional<MacTrackpadScroll> mac_trackpad_scroll(void * view);
// Whether the current event is a drag in the window of `view`, with any button, made on a touch surface rather than with a mouse.
bool mac_is_trackpad_drag(void * view);
void openFolderForFile(wxString const & file);
void StaticGroup_layoutBadge(void * group, void * badge);
#endif


} // namespace GUI
} // namespace Slic3r

#endif // MacDarkMode_h
