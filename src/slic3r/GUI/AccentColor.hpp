#pragma once

#include <functional>

#include <wx/colour.h>

namespace Slic3r {

class AppConfig;

namespace GUI {

// The accent color of the desktop, or an invalid color where the system names none.
wxColour system_accent_color();

// Gives the palette (StateColor) the accent the "accent_color" preference asks for. Called at startup, before the first
// window.
void apply_accent_color(const AppConfig& config);

// Reads the accent color of the desktop again where startup chose to follow it: a desktop may have one for its light and
// one for its dark theme. Returns whether it changed.
bool refresh_system_accent_color();

// Gives the palette each new accent color the desktop reports, then calls `on_change`, on the main thread. Only desktops
// with the settings portal (Linux) report one.
void watch_system_accent_color(std::function<void()> on_change);

} // namespace GUI
} // namespace Slic3r
