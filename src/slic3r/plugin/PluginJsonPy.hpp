#pragma once

#include <nlohmann/json.hpp>
#include <pybind11/cast.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace Slic3r {

// JSON <-> Python conversion shared by the plugin bindings. The caller must hold the GIL.
// Plugin config and orca.host.ui payloads both cross the boundary as plain JSON-compatible
// values, so both go through these.

// Maximum nesting depth for JSON <-> Python conversion. A self-referential or pathologically
// deep value would otherwise recurse until the native C stack overflows, an uncatchable crash;
// past this bound we raise instead. 200 is far beyond any legitimate plugin config or UI payload.
inline constexpr int kMaxJsonConversionDepth = 200;

// Thrown by the strict, bounded conversion used for printer calibration responses when the value
// would exceed the caller's serialized byte budget. Distinct from pybind11 exceptions so the
// printer calibration host can report its specific "larger than 1 MiB" error.
class JsonSizeLimitExceeded : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

inline pybind11::object json_to_py(const nlohmann::json& j, int depth = 0)
{
    namespace py = pybind11;
    using json   = nlohmann::json;

    if (depth > kMaxJsonConversionDepth)
        throw py::value_error("Plugin JSON value nested too deeply");

    switch (j.type()) {
    case json::value_t::null:            return py::none();
    case json::value_t::boolean:         return py::bool_(j.get<bool>());
    case json::value_t::number_integer:  return py::int_(j.get<std::int64_t>());
    case json::value_t::number_unsigned: return py::int_(j.get<std::uint64_t>());
    case json::value_t::number_float:    return py::float_(j.get<double>());
    case json::value_t::string:          return py::str(j.get<std::string>());
    case json::value_t::array: {
        py::list lst;
        for (const auto& e : j)
            lst.append(json_to_py(e, depth + 1));
        return lst;
    }
    case json::value_t::object: {
        py::dict d;
        for (auto it = j.begin(); it != j.end(); ++it)
            d[py::str(it.key())] = json_to_py(it.value(), depth + 1);
        return d;
    }
    default: return py::none();
    }
}

// Legacy permissive conversion used by all existing plugin APIs: unsupported values become
// strings and non-string dict keys are stringified. Printer calibration uses
// py_to_json_strict() instead so its response contract is JSON-only and size-bounded.
inline nlohmann::json py_to_json(const pybind11::handle& o, int depth = 0)
{
    namespace py = pybind11;
    using json   = nlohmann::json;

    if (depth > kMaxJsonConversionDepth)
        throw py::value_error("Plugin value nested too deeply (possible cycle)");

    if (o.is_none())
        return json(nullptr);
    if (py::isinstance<py::bool_>(o)) // bool before int (bool subclasses int in Python)
        return o.cast<bool>();
    if (py::isinstance<py::int_>(o))
        return o.cast<std::int64_t>();
    if (py::isinstance<py::float_>(o))
        return o.cast<double>();
    if (py::isinstance<py::str>(o))
        return o.cast<std::string>();
    if (py::isinstance<py::bytes>(o))
        return o.cast<std::string>();
    if (py::isinstance<py::dict>(o)) {
        json obj = json::object();
        for (auto item : py::reinterpret_borrow<py::dict>(o))
            obj[py::str(item.first).cast<std::string>()] = py_to_json(item.second, depth + 1);
        return obj;
    }
    if (py::isinstance<py::list>(o) || py::isinstance<py::tuple>(o)) {
        json arr = json::array();
        for (auto e : o)
            arr.push_back(py_to_json(e, depth + 1));
        return arr;
    }
    return py::str(o).cast<std::string>(); // legacy permissive fallback: str()
}

namespace detail {

inline void subtract_json_budget(std::size_t& remaining, std::size_t cost)
{
    if (cost > remaining)
        throw JsonSizeLimitExceeded("Plugin JSON value is larger than 1 MiB");
    remaining -= cost;
}

inline std::size_t encoded_json_string_size(const std::string& value)
{
    std::size_t size = 2; // quotes
    for (unsigned char c : value) {
        if (c == '"' || c == '\\' || c == '\b' || c == '\f' || c == '\n' || c == '\r' || c == '\t')
            size += 2;
        else if (c < 0x20)
            size += 6; // \u00XX
        else
            size += 1;
    }
    return size;
}

inline std::string bounded_json_string(const pybind11::handle& o, std::size_t& remaining)
{
    namespace py = pybind11;
    const py::ssize_t code_points = py::len(o);
    if (code_points < 0 || static_cast<std::size_t>(code_points) + 2 > remaining)
        throw JsonSizeLimitExceeded("Plugin JSON value is larger than 1 MiB");
    std::string value = o.cast<std::string>();
    const std::size_t encoded = encoded_json_string_size(value);
    if (encoded > remaining)
        throw JsonSizeLimitExceeded("Plugin JSON value is larger than 1 MiB");
    subtract_json_budget(remaining, encoded);
    return value;
}

inline nlohmann::json py_to_json_strict_impl(const pybind11::handle& o, int depth, std::size_t& remaining)
{
    namespace py = pybind11;
    using json   = nlohmann::json;

    if (depth > kMaxJsonConversionDepth)
        throw py::value_error("Plugin value nested too deeply (possible cycle)");

    if (o.is_none()) {
        subtract_json_budget(remaining, 4);
        return json(nullptr);
    }
    if (py::isinstance<py::bool_>(o)) {
        subtract_json_budget(remaining, o.cast<bool>() ? 4 : 5);
        return o.cast<bool>();
    }
    if (py::isinstance<py::int_>(o)) {
        const std::int64_t value = o.cast<std::int64_t>();
        subtract_json_budget(remaining, std::to_string(value).size());
        return value;
    }
    if (py::isinstance<py::float_>(o)) {
        const double value = o.cast<double>();
        if (!std::isfinite(value))
            throw py::value_error("Plugin float is not finite");
        const json number = value;
        subtract_json_budget(remaining, number.dump().size());
        return value;
    }
    if (py::isinstance<py::str>(o))
        return bounded_json_string(o, remaining);
    if (py::isinstance<py::bytes>(o))
        return bounded_json_string(o, remaining);
    if (py::isinstance<py::dict>(o)) {
        const pybind11::dict dict = py::reinterpret_borrow<py::dict>(o);
        if (py::len(dict) < 0 || static_cast<std::size_t>(py::len(dict)) > remaining)
            throw JsonSizeLimitExceeded("Plugin JSON value is larger than 1 MiB");
        subtract_json_budget(remaining, 2);
        json object = json::object();
        bool first  = true;
        for (auto item : dict) {
            if (!py::isinstance<py::str>(item.first))
                throw py::type_error("Plugin dictionary key is not a string");
            if (!first)
                subtract_json_budget(remaining, 1);
            first = false;
            std::string key = bounded_json_string(item.first, remaining);
            subtract_json_budget(remaining, 1); // key/value colon
            object[std::move(key)] = py_to_json_strict_impl(item.second, depth + 1, remaining);
        }
        return object;
    }
    if (py::isinstance<py::list>(o) || py::isinstance<py::tuple>(o)) {
        const py::ssize_t length = py::len(o);
        if (length < 0 || static_cast<std::size_t>(length) > remaining)
            throw JsonSizeLimitExceeded("Plugin JSON value is larger than 1 MiB");
        subtract_json_budget(remaining, 2);
        json array = json::array();
        bool first = true;
        for (auto e : o) {
            if (!first)
                subtract_json_budget(remaining, 1);
            first = false;
            array.push_back(py_to_json_strict_impl(e, depth + 1, remaining));
        }
        return array;
    }
    throw py::type_error("Plugin value is not JSON-compatible");
}

} // namespace detail

// Strict, bounded conversion for printer calibration responses: JSON-compatible Python values
// only (dict/list/tuple/str/bytes/number/bool/None), string dictionary keys, finite floats, and
// an upper bound on the converted JSON size so huge values are rejected before full conversion.
inline nlohmann::json py_to_json_strict(const pybind11::handle& o, std::size_t max_bytes)
{
    std::size_t remaining = max_bytes;
    return detail::py_to_json_strict_impl(o, 0, remaining);
}

} // namespace Slic3r
