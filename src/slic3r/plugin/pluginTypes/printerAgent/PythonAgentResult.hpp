#pragma once

#include <pybind11/cast.h>
#include <pybind11/pytypes.h>

#include "slic3r/Utils/AgentResult.hpp"
#include "slic3r/Utils/BBLResultCodes.hpp"

namespace pybind11 { namespace detail {

// Python agents return and receive an AgentResult as its code, with the numbers of the Bambu plug-in.
template<> struct type_caster<Slic3r::AgentResult>
{
    PYBIND11_TYPE_CASTER(Slic3r::AgentResult, const_name("int"));

    bool load(handle source, bool convert)
    {
        make_caster<int> code;
        if (!code.load(source, convert))
            return false;
        value = Slic3r::agent_result_from_bambu(cast_op<int>(code));
        return true;
    }

    static handle cast(const Slic3r::AgentResult& result, return_value_policy, handle) { return int_(result.native_code).release(); }
};

}} // namespace pybind11::detail
