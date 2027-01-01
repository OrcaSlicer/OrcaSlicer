#include "AccentColor.hpp"

#include "Widgets/StateColor.hpp"
#include "libslic3r/AppConfig.hpp"

#include <boost/log/trivial.hpp>

#include <string>

#include <wx/string.h>

#if defined(__APPLE__)
#include "slic3r/Utils/MacDarkMode.hpp"
#elif defined(_WIN32)
#include <wx/msw/registry.h>
#else
#include <cmath>
#include <gio/gio.h>
#endif

namespace Slic3r { namespace GUI {

#if defined(__APPLE__)

wxColour system_accent_color() { return mac_accent_color(); }

#elif defined(_WIN32)

wxColour system_accent_color()
{
    wxRegKey key(wxRegKey::HKCU, "Software\\Microsoft\\Windows\\DWM");
    long     abgr = 0;
    if (!key.Exists() || !key.HasValue("AccentColor") || !key.QueryValue("AccentColor", &abgr))
        return wxColour();
    return wxColour((unsigned long) abgr & 0xFFFFFF); // wxColour packs its channels in the same order
}

#else

wxColour system_accent_color()
{
    GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (bus == nullptr)
        return wxColour();
    // Startup waits for the answer, so a portal that hangs only gets a moment.
    constexpr int timeout_ms = 500;
    GVariant* reply = g_dbus_connection_call_sync(bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop",
        "org.freedesktop.portal.Settings", "Read", g_variant_new("(ss)", "org.freedesktop.appearance", "accent-color"),
        G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, timeout_ms, nullptr, nullptr);
    g_object_unref(bus);
    if (reply == nullptr)
        return wxColour();

    GVariant* value = g_variant_get_child_value(reply, 0);
    g_variant_unref(reply);
    while (g_variant_is_of_type(value, G_VARIANT_TYPE_VARIANT)) { // Read wraps the value in a second variant
        GVariant* inner = g_variant_get_variant(value);
        g_variant_unref(value);
        value = inner;
    }

    wxColour color;
    if (g_variant_is_of_type(value, G_VARIANT_TYPE("(ddd)"))) {
        double r = -1., g = -1., b = -1.;
        g_variant_get(value, "(ddd)", &r, &g, &b);
        auto in_range = [](double channel) { return channel >= 0. && channel <= 1.; }; // out of range: no accent is set
        if (in_range(r) && in_range(g) && in_range(b))
            color.Set((unsigned char) std::lround(r * 255.), (unsigned char) std::lround(g * 255.), (unsigned char) std::lround(b * 255.));
    }
    g_variant_unref(value);
    return color;
}

#endif

void apply_accent_color(const AppConfig& config)
{
    const std::string choice = config.get("accent_color");
    wxColour          accent;
    if (choice == "system")
        accent = system_accent_color();
    else if (choice == "custom")
        accent.Set(wxString::FromUTF8(config.get("accent_color_custom")));
    else
        return;
    if (!accent.IsOk())
        BOOST_LOG_TRIVIAL(warning) << "No usable accent color for the \"" << choice << "\" choice, keeping the default";
    StateColor::SetAccentColor(accent);
}

}} // namespace Slic3r::GUI
