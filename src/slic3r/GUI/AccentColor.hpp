#pragma once

#include <wx/colour.h>

namespace Slic3r {

class AppConfig;

namespace GUI {

// The accent color of the desktop, or an invalid color where the system names none.
wxColour system_accent_color();

// Gives the palette (StateColor) the accent the "accent_color" preference asks for. Called once at startup, before the
// first window: windows and cached icons keep the color they were created with.
void apply_accent_color(const AppConfig& config);

} // namespace GUI
} // namespace Slic3r
