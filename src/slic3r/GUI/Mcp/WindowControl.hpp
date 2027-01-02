#pragma once

#include <wx/gdicmn.h>

#include <chrono>
#include <string>

class wxTopLevelWindow;

namespace Slic3r { namespace GUI { namespace Mcp {

// How the MCP tools read and change a top-level window's size and state where wx alone falls short. On
// Linux: on Wayland GTK never reports a minimized window, and wx counts the invisible margins of a
// client-side decorated window in its size; under X11 with no window manager, as on a bare Xvfb, nothing
// maximizes or minimizes a window unless the app does it itself. On macOS, AppKit ignores a zoom while a
// window is in the Dock, so a window minimized while zoomed comes back zoomed. Elsewhere each call is wx's
// own. UI thread.

// Follows, while `on`, the windows a Wayland compositor hides, which GTK passes on only as a visibility
// change, and the focus that ends a minimize: on before the first window_state(). Turning it off forgets
// what was followed, so a window reads minimized again only after a window_set minimizes it with this on.
void track_window_states(bool on);

// "minimized", "maximized" or "normal": a window's state as window_list reports it and window_set takes
// it. On Wayland, which reports no minimize, a window reads minimized while the compositor hides it after
// window_set minimized it.
const char* window_state(const wxTopLevelWindow& window);

// Whether every top-level window wx shows is on screen or minimized. Under X11 wx counts a window as shown before
// the window manager maps it.
bool shown_windows_on_screen();

// The window's size as the window system shows it, in the units window_list reports: wx's size, less
// the margins GTK draws a client-side decorated window's shadow in on Wayland, which the compositor and a
// window screenshot leave out.
wxSize window_size(wxTopLevelWindow& window);

// The wx size that gives a window `asked` in window_size()'s terms: `asked` plus the `extra` wx counts in
// the window's size beyond window_size(), held to its `min` and `max` wx sizes (wxDefaultCoord for none).
// `limited` says whether a limit held it.
wxSize frame_size_for(const wxSize& asked, const wxSize& extra, const wxSize& min, const wxSize& max, bool& limited);

// Gives the window `size` in window_size()'s terms, held to its minimum and maximum size; returns whether
// a limit held it.
bool resize_window(wxTopLevelWindow& window, const wxSize& size);
void maximize_window(wxTopLevelWindow& window);
void minimize_window(wxTopLevelWindow& window);
// Takes a window out of its minimized state, then out of its maximized one, touching only the state it is
// in. Returns whether the window system applies that later (GTK), so that a size or position given before
// it reads back would go to the window as it was. A window it un-minimized may need finish_restore() too.
bool restore_window(wxTopLevelWindow& window);
// Finishes restore_window() of a minimized window once the window has left the minimized state, and returns
// whether it is finished. On macOS the window stays in the Dock until the animation that brings it back
// ends, and AppKit ignores restore_window()'s un-zoom until then, so a window minimized while zoomed is
// un-zoomed here. Elsewhere restore_window() did it all.
bool finish_restore(wxTopLevelWindow& window);
// Brings the window in front of the app's other windows, keeping a dialog that belongs to it above it.
void raise_window(wxTopLevelWindow& window);
// Whether the window is the one in front of the user's other windows. On Windows the system keeps another app's
// window in front when OrcaSlicer is not the app in use, and the window still reports itself active then, so this asks
// for the foreground window: the window, or a window it owns (its own dialog or popup). Elsewhere it is IsActive().
bool window_in_front(wxTopLevelWindow& window);
// Whether bringing a minimized window back takes the window system's leave to activate it, which it may
// refuse (a Wayland compositor, and GNOME Shell on X11).
bool restore_needs_activation();
// How long window_set waits for a window to report the `state` it was asked for: 3 s, and 5 s for a
// minimize on Wayland, where Mutter reports a window hidden once it has not shown it for 3 s.
std::chrono::seconds state_change_timeout(const std::string& state);

}}} // namespace Slic3r::GUI::Mcp
