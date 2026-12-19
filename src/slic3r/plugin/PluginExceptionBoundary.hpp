#pragma once

#include "PluginAuditManager.hpp"
#include "PythonInterpreter.hpp"
#include "PythonPluginInterface.hpp"

#include <optional>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <stdexcept>
#include <utility>

namespace Slic3r {

// For C++ host callers that consume plugin errors rather than returning them to Python.
// Release the host's Python exception references under the originating audit identity.
template<class Call>
decltype(auto) call_plugin_from_host(const PluginCapabilityInterface& capability, Call&& call)
{
    PluginCapabilityInterface::RefCounter ref_counter(capability);
    PythonGILState gil;
    if (!gil)
        throw std::runtime_error("Python interpreter is shutting down");

    ScopedPluginAuditDenialState denial_state;
    std::optional<ScopedPluginAuditContext> audit;
    if (!capability.audit_plugin_key().empty())
        audit.emplace(capability.audit_plugin_key(), capability.name());

    std::optional<ScopedPluginAuditReporting> reporting;
    try {
        return std::forward<Call>(call)();
    } catch (pybind11::error_already_set& err) {
        reporting.emplace();
        throw std::runtime_error(err.what());
    }
}

} // namespace Slic3r
