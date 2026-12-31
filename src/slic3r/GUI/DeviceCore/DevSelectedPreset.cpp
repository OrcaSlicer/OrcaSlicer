#include "DevSelectedPreset.h"

#include <wx/app.h>

#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI_App.hpp"

namespace Slic3r {

namespace {

class AppSelectedPreset final : public DevSelectedPreset
{
public:
    bool bbl_vendor() const override { return GUI::wxGetApp().preset_bundle->is_bbl_vendor(); }
    int  extruder_count() const override { return GUI::wxGetApp().preset_bundle->get_printer_extruder_count(); }
};

const DevSelectedPreset* selected_preset_override = nullptr;

} // namespace

const DevSelectedPreset* dev_selected_preset()
{
    if (selected_preset_override != nullptr)
        return selected_preset_override;
    const auto* app = dynamic_cast<GUI::GUI_App*>(wxTheApp);
    if (app == nullptr || app->preset_bundle == nullptr)
        return nullptr;
    static const AppSelectedPreset app_preset;
    return &app_preset;
}

void set_dev_selected_preset(const DevSelectedPreset* preset) { selected_preset_override = preset; }

} // namespace Slic3r
