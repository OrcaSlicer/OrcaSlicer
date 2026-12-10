#pragma once

#include "CalibrationPluginCapability.hpp"
#include "slic3r/plugin/PluginAuditManager.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"
#include "slic3r/plugin/PyPluginTrampoline.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"

#include <nlohmann/json.hpp>
#include <pybind11/pybind11.h>

#include <stdexcept>
#include <string>
#include <tuple>

namespace Slic3r {

class PyCalibrationPluginCapabilityTrampoline : public PyPluginCommonTrampoline<CalibrationPluginCapability>
{
public:
    using PyPluginCommonTrampoline<CalibrationPluginCapability>::PyPluginCommonTrampoline;

    std::string get_label() const override
    {
        ORCA_PY_OVERRIDE_AUDITED(
            [] {},
            PYBIND11_OVERRIDE_PURE,
            std::string,
            CalibrationPluginCapability,
            get_label);
    }

    std::string get_ui() const override
    {
        ORCA_PY_OVERRIDE_AUDITED(
            [] {},
            PYBIND11_OVERRIDE,
            std::string,
            CalibrationPluginCapability,
            get_ui);
    }

    nlohmann::json get_defaults() const override { return call_json_override("get_defaults"); }

    nlohmann::json validate(const nlohmann::json& parameters, const nlohmann::json& context) const override
    {
        return call_json_override("validate", parameters, context);
    }

    nlohmann::json prepare(const nlohmann::json& parameters, const nlohmann::json& context) const override
    {
        return call_json_override("prepare", parameters, context);
    }

private:
    // nlohmann::json has no pybind11 caster, so these hooks convert explicitly through the shared
    // PluginJsonPy helpers. Otherwise the call is the same audited trampoline path as the macro:
    // ref counter, runtime lease, audit scope, traceback-preserving rethrow.
    //
    // Every pybind object is created, passed and destroyed inside this function, after the GIL and
    // audit scope are active. In particular, do not convert arguments at the call site: that would
    // build py::objects before PythonGILState has acquired the GIL.
    template<typename... Args>
    nlohmann::json call_json_override(const char* method, const Args&... args) const
    {
        PluginCapabilityInterface::RefCounter ref_counter(*this);
        PythonGILState                          gil;
        if (!gil)
            throw std::runtime_error("Python interpreter is shutting down");

        ORCA_PY_AUDIT_SCOPE();

        try {
            pybind11::function override =
                pybind11::get_override(static_cast<const CalibrationPluginCapability*>(this), method);
            if (!override)
                pybind11::pybind11_fail(std::string("Tried to call pure virtual function \"CalibrationPluginCapability::") +
                                        method + "\"");

            auto converted = std::make_tuple(::Slic3r::json_to_py(args)...);
            pybind11::object result = std::apply(
                [&override](auto&... py_args) { return override(py_args...); }, converted);
            return ::Slic3r::py_to_json(result);
        } catch (pybind11::error_already_set& err) {
            const bool audit_denial = PluginAuditManager::instance().audit_denial_pending();
            if (audit_denial)
                PluginAuditManager::instance().clear_current_plugin();
            ::Slic3r::log_python_exception_keep(err);
            if (audit_denial)
                PluginAuditManager::instance().clear_audit_denial();
            throw;
        }
    }
};

} // namespace Slic3r
