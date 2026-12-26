#include "FavoriteSettings.hpp"

#include <set>
#include <string>
#include <vector>

#include "GUI_App.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"

namespace Slic3r { namespace GUI { namespace FavoriteSettings {

// App config key that holds the starred option keys as a C-style escaped list, the same format
// as the AMS favorite filaments (ams_favorite_filament_ids).
static const char* const CONFIG_KEY = "favorite_settings";

// The keys are read from the app config once. Every option row asks whether it is starred each
// time it is painted, so they are not parsed again for each question. toggle() keeps this copy and
// the app config in step.
static std::set<std::string>& cached_keys()
{
    static std::set<std::string> keys = [] {
        std::set<std::string>    out;
        std::vector<std::string> values;
        const std::string        serialized = wxGetApp().app_config->get(CONFIG_KEY);
        if (!serialized.empty() && unescape_strings_cstyle(serialized, values))
            out.insert(values.begin(), values.end());
        return out;
    }();
    return keys;
}

const std::set<std::string>& keys() { return cached_keys(); }

bool is_favorite(const std::string& opt_key) { return cached_keys().count(opt_key) > 0; }

void toggle(const std::string& opt_key)
{
    std::set<std::string>& keys = cached_keys();
    if (keys.erase(opt_key) == 0)
        keys.insert(opt_key);

    wxGetApp().app_config->set(CONFIG_KEY, escape_strings_cstyle(std::vector<std::string>(keys.begin(), keys.end())));
    wxGetApp().app_config->save();
}

}}} // namespace Slic3r::GUI::FavoriteSettings
