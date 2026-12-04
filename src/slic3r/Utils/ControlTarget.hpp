#pragma once

#include "libslic3r/PrintConfig.hpp"

#include <functional>
#include <optional>
#include <string>

namespace Slic3r {

// The printer native monitoring and control address: Prepare's destination, or
// a saved printer Devices is inspecting. Inspection reads its own copy of that
// printer's configuration, so the printer agent, machine selection and Device
// panel follow it while the plate, its presets and Prepare's sidebar stay as
// they were. UI thread only.
class ControlTarget
{
public:
    // Prepare's destination: the edited printer preset and the device its printer chooser selected.
    class Prepare
    {
    public:
        virtual ~Prepare() = default;
        virtual const DynamicPrintConfig* config() const = 0; // nullptr before presets load.
        virtual std::string selected_device() const = 0;
    };

    explicit ControlTarget(const Prepare& prepare) : m_prepare(prepare) {}

    // Devices shows a saved printer: its profile with the saved connection applied, and its device ID.
    void inspect(DynamicPrintConfig config, std::string device_id);
    // Monitoring follows Prepare's destination again.
    void stop();
    void restore_prepare(const std::function<void()>& select_prepare_printer);
    bool inspecting() const { return m_inspected.has_value(); }

    // What native monitoring and control read: the inspected copy, otherwise Prepare's preset.
    const DynamicPrintConfig* config() const;
    // The device they address. A Bambu configuration names no print host, so
    // Prepare's selection identifies it; any other is identified by its print host.
    std::string device_id(bool bambu) const;
    // Machine selection and status reach Prepare's sidebar, preset choices and
    // plate setup only while monitoring follows Prepare.
    bool updates_prepare() const { return !inspecting() && !m_restoring_prepare; }

private:
    struct Inspected
    {
        DynamicPrintConfig config;
        std::string device_id;
    };
    const Prepare& m_prepare;
    std::optional<Inspected> m_inspected;
    bool m_restoring_prepare = false;
};

} // namespace Slic3r
