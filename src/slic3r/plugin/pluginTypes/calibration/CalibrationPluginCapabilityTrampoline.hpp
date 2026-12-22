#pragma once

#include "CalibrationPluginCapability.hpp"
#include "slic3r/GUI/PluginCalibrationBridge.hpp"
#include "slic3r/plugin/PluginAuditManager.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"
#include "slic3r/plugin/PyPluginTrampoline.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"

#include <libslic3r/calib.hpp>
#include <memory>
#include <nlohmann/json.hpp>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <stdexcept>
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

class PyPrinterCalibrationPluginCapabilityTrampoline : public PyPluginCommonTrampoline<PrinterCalibrationPluginCapability>
{
public:
    using PyPluginCommonTrampoline<PrinterCalibrationPluginCapability>::PyPluginCommonTrampoline;

    std::string get_label() const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE, std::string, PrinterCalibrationPluginCapability, get_label);
    }

    std::string get_ui() const override
    {
        ORCA_PY_OVERRIDE_AUDITED([] {}, PYBIND11_OVERRIDE_PURE, std::string, PrinterCalibrationPluginCapability, get_ui);
    }

    nlohmann::json on_message(const nlohmann::json& message, const nlohmann::json& printer) const override
    {
        PluginCapabilityInterface::RefCounter ref_counter(*this);
        PythonGILState                         gil;
        if (!gil)
            throw std::runtime_error("Python interpreter is shutting down");

        ORCA_PY_AUDIT_SCOPE();

        pybind11::function override = pybind11::get_override(
            static_cast<const PrinterCalibrationPluginCapability*>(this), "on_message");
        if (!override)
            return nullptr;

        nlohmann::json response = nullptr;
        ORCA_PY_LOGGED_OVERRIDE_BODY({
            pybind11::object result = override(::Slic3r::json_to_py(message), ::Slic3r::json_to_py(printer));
            response = ::Slic3r::py_to_json_strict(result, ::Slic3r::GUI::kPrinterCalibrationMaxResponseBytes);
        });
        return response;
    }
};

} // namespace Slic3r
