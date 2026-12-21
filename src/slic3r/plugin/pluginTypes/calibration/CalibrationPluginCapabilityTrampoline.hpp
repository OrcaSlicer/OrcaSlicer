#pragma once

#include "CalibrationPluginCapability.hpp"
#include "pybind11/pybind11.h"
#include "slic3r/plugin/PyPluginTrampoline.hpp"

#include <libslic3r/calib.hpp>
#include <memory>
#include <string>

namespace Slic3r {

class PyCalibrationPluginCapabilityTrampoline : public PyPluginCommonTrampoline<CalibrationPluginCapability>
{
public:
    using PyPluginCommonTrampoline<CalibrationPluginCapability>::PyPluginCommonTrampoline;

    std::string get_label() const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE, std::string, CalibrationPluginCapability, get_label);
    }

    Calib_Params get_default_params() const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE, Calib_Params, CalibrationPluginCapability, get_default_params);
    }

    std::string check_params(const Calib_Params& params) const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE, std::string, CalibrationPluginCapability, check_params, params);
    }

    std::string get_ui() const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE, std::string, CalibrationPluginCapability, get_ui);
    }

    void prepare_plugin(const Calib_Params& params, const std::shared_ptr<CalibrationHost>& host) const override
    {
        // The Python hook is named `prepare`; the C++ virtual is `prepare_plugin`, distinct from the
        // ProjectCalibration interface's own prepare(Plater&, ...).
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE_NAME, void, CalibrationPluginCapability, "prepare",
                                 prepare_plugin, params, host);
    }
};

} // namespace Slic3r
