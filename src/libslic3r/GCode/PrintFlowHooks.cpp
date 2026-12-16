#include "PrintFlowHooks.hpp"

#include "../Machine.hpp"
#include "../PrintConfig.hpp"

#include <memory>
#include <string>

namespace Slic3r {

std::string PrintFlowHook::before_layers(const PrintConfig &) const { return {}; }
std::string PrintFlowHook::before_second_layer(const PrintConfig &) const { return {}; }
std::string PrintFlowHook::after_layers(const PrintConfig &) const { return {}; }

namespace {

class FirstLayerScannerHook final : public PrintFlowHook
{
public:
    std::string before_second_layer(const PrintConfig &config) const override
    {
        if (!config.scan_first_layer.value)
            return {};
        return "M976 S1 P1 ; scan model before printing 2nd layer\n"
               "M400 P100\n";
    }
};

class SpaghettiDetectorHook final : public PrintFlowHook
{
public:
    std::string before_layers(const PrintConfig &) const override { return "M981 S1 P20000 ;open spaghetti detector\n"; }
    // M981 also tells xcam the last layer is finished, so it is sent even when the detector is disabled.
    std::string after_layers(const PrintConfig &) const override { return "M981 S0 P20000 ; close spaghetti detector\n"; }
};

} // namespace

PrintFlowHooks::PrintFlowHooks(const Machine &machine)
{
    if (machine.has_first_layer_scanner())
        m_hooks.push_back(std::make_unique<FirstLayerScannerHook>());
    if (machine.has_spaghetti_detector())
        m_hooks.push_back(std::make_unique<SpaghettiDetectorHook>());
}

std::string PrintFlowHooks::before_layers(const PrintConfig &config) const
{
    std::string gcode;
    for (const std::unique_ptr<PrintFlowHook> &hook : m_hooks)
        gcode += hook->before_layers(config);
    return gcode;
}

std::string PrintFlowHooks::before_second_layer(const PrintConfig &config) const
{
    std::string gcode;
    for (const std::unique_ptr<PrintFlowHook> &hook : m_hooks)
        gcode += hook->before_second_layer(config);
    return gcode;
}

std::string PrintFlowHooks::after_layers(const PrintConfig &config) const
{
    std::string gcode;
    for (const std::unique_ptr<PrintFlowHook> &hook : m_hooks)
        gcode += hook->after_layers(config);
    return gcode;
}

} // namespace Slic3r
