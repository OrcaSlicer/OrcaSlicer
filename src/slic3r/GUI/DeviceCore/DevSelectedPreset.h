#pragma once

namespace Slic3r {

// The printer preset selected in the app, as the device layer reads it. The device layer asks
// this, never the preset bundle, so a test can say which preset is selected.
class DevSelectedPreset
{
public:
    virtual ~DevSelectedPreset() = default;
    virtual bool bbl_vendor() const = 0;
    // Not free: asked only where the device layer asks it today.
    virtual int extruder_count() const = 0;
};

// The selected preset, or null when there is none: no app, or no preset bundle.
const DevSelectedPreset* dev_selected_preset();

// Makes dev_selected_preset() answer `preset` until it is called again with null, which returns
// it to the app's preset. For tests.
void set_dev_selected_preset(const DevSelectedPreset* preset);

} // namespace Slic3r
