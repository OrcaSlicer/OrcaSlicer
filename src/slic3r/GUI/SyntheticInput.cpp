#include "SyntheticInput.hpp"

#include <wx/gdicmn.h>
#include <wx/mousestate.h>
#include <wx/utils.h>
#include <wx/window.h>

#include <algorithm>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

namespace {

std::vector<int>&           held_keys() { static std::vector<int> keys; return keys; }
std::optional<wxMouseState>& held_mouse() { static std::optional<wxMouseState> mouse; return mouse; }
bool&                       view_only() { static bool on = false; return on; }
std::function<bool(wxMenu&, wxWindow&)>& menu_capture() { static std::function<bool(wxMenu&, wxWindow&)> capture; return capture; }
std::vector<std::pair<wxMenu*, wxWindow*>>& menus_shown() { static std::vector<std::pair<wxMenu*, wxWindow*>> menus; return menus; }

// The modifier a key code stands for, so a held Shift also reads as WXK_SHIFT etc.
bool same_key(int held, int asked)
{
    if (held == asked)
        return true;
#ifdef __APPLE__
    // WXK_CONTROL is Command on macOS; WXK_RAW_CONTROL is the Control key.
    return false;
#else
    return (held == WXK_CONTROL && asked == WXK_RAW_CONTROL) || (held == WXK_RAW_CONTROL && asked == WXK_CONTROL);
#endif
}

} // namespace

namespace SyntheticInput {

void press_key(int key_code)
{
    if (!is_key_down(key_code))
        held_keys().push_back(key_code);
}

void release_key(int key_code)
{
    auto& keys = held_keys();
    keys.erase(std::remove(keys.begin(), keys.end(), key_code), keys.end());
}

bool is_key_down(int key_code)
{
    const auto& keys = held_keys();
    return std::any_of(keys.begin(), keys.end(), [key_code](int k) { return same_key(k, key_code); });
}

void set_mouse(const wxMouseState& state) { held_mouse() = state; }

void release_mouse() { held_mouse().reset(); }

bool is_mouse_held() { return held_mouse().has_value(); }

bool set_view_only(bool on) { return std::exchange(view_only(), on); }

void clear()
{
    held_keys().clear();
    held_mouse().reset();
    view_only() = false;
}

void set_menu_capture(std::function<bool(wxMenu& menu, wxWindow& owner)> capture) { menu_capture() = std::move(capture); }

} // namespace SyntheticInput

bool popup_menu(wxWindow& owner, wxMenu& menu, const wxPoint& pos)
{
    // A copy: the capture may run a command whose nested event loop replaces or clears it.
    if (const auto capture = menu_capture(); capture && capture(menu, owner))
        return true;
    // PopupMenu() returns once the menu has closed.
    menus_shown().emplace_back(&menu, &owner);
    struct Closed
    {
        ~Closed() { menus_shown().pop_back(); }
    } closed;
    return owner.PopupMenu(&menu, pos);
}

const std::vector<std::pair<wxMenu*, wxWindow*>>& shown_menus() { return menus_shown(); }

bool get_key_state(wxKeyCode key)
{
    if (SyntheticInput::is_key_down(int(key)))
        return true;
    return wxGetKeyState(key);
}

wxMouseState get_mouse_state()
{
    if (const auto& mouse = held_mouse())
        return *mouse;
    return wxGetMouseState();
}

bool get_widget_key_state(wxKeyCode key) { return view_only() ? wxGetKeyState(key) : get_key_state(key); }

wxMouseState get_widget_mouse_state() { return view_only() ? wxGetMouseState() : get_mouse_state(); }

}} // namespace Slic3r::GUI
