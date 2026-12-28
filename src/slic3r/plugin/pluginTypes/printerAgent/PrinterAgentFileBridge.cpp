#include "PrinterAgentPluginCapability.hpp"
#include "PrinterAgentFileRuntime.hpp"

#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/PrinterAgentErrors.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "slic3r/plugin/PluginAuditManager.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"

#include <pybind11/cast.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <wx/app.h>

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

namespace py = pybind11;

constexpr std::uint64_t MAX_READ_RANGE = 2u * 1024u * 1024u;

bool parse_status(py::handle object, int& status)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        return false;
    int       overflow = 0;
    long long value    = PyLong_AsLongLongAndOverflow(object.ptr(), &overflow);
    if (overflow != 0 || PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    if (value > 0 || value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())
        return false;
    status = static_cast<int>(value);
    return true;
}

bool parse_int32(py::handle object, int& value)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        return false;
    int       overflow = 0;
    long long raw      = PyLong_AsLongLongAndOverflow(object.ptr(), &overflow);
    if (overflow != 0 || PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    if (raw < std::numeric_limits<int>::min() || raw > std::numeric_limits<int>::max())
        return false;
    value = static_cast<int>(raw);
    return true;
}

bool parse_int64(py::handle object, std::int64_t& value)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        return false;
    int       overflow = 0;
    long long raw      = PyLong_AsLongLongAndOverflow(object.ptr(), &overflow);
    if (overflow != 0 || PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    value = static_cast<std::int64_t>(raw);
    return true;
}

bool parse_uint64(py::handle object, std::uint64_t& value)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        return false;
    const unsigned long long raw = PyLong_AsUnsignedLongLong(object.ptr());
    if (PyErr_Occurred()) {
        PyErr_Clear();
        return false;
    }
    value = static_cast<std::uint64_t>(raw);
    return true;
}

bool parse_double_strict(py::handle object, double& value)
{
    if (!object)
        return false;
    if (PyFloat_Check(object.ptr())) {
        value = PyFloat_AS_DOUBLE(object.ptr());
        return true;
    }
    if (PyLong_Check(object.ptr()) && !PyBool_Check(object.ptr())) {
        const double raw = PyLong_AsDouble(object.ptr());
        if (PyErr_Occurred()) {
            PyErr_Clear();
            return false;
        }
        value = raw;
        return true;
    }
    return false;
}

bool parse_bool_strict(py::handle object, bool& value)
{
    if (!object || !PyBool_Check(object.ptr()))
        return false;
    value = object.ptr() == Py_True;
    return true;
}

bool parse_unicode(py::handle object, std::string& text)
{
    if (!object || !PyUnicode_Check(object.ptr()))
        return false;
    Py_ssize_t  size = 0;
    const char* data = PyUnicode_AsUTF8AndSize(object.ptr(), &size);
    if (!data) {
        if (PyErr_Occurred())
            PyErr_Clear();
        return false;
    }
    text.assign(data, static_cast<std::size_t>(size));
    return true;
}

bool parse_bytes(py::handle object, std::string& bytes, std::uint64_t max_size = std::numeric_limits<std::uint64_t>::max())
{
    if (!object || !PyBytes_Check(object.ptr()))
        return false;
    const Py_ssize_t size = PyBytes_GET_SIZE(object.ptr());
    if (size < 0 || static_cast<std::uint64_t>(size) > max_size)
        return false;
    bytes.assign(PyBytes_AS_STRING(object.ptr()), static_cast<std::size_t>(size));
    return true;
}

bool parse_int32_list(py::handle object, std::vector<int>& out)
{
    if (!object)
        return false;
    const bool is_list  = PyList_Check(object.ptr());
    const bool is_tuple = PyTuple_Check(object.ptr());
    if (!is_list && !is_tuple)
        return false;

    const Py_ssize_t count = is_list ? PyList_GET_SIZE(object.ptr()) : PyTuple_GET_SIZE(object.ptr());
    out.clear();
    out.reserve(static_cast<std::size_t>(count));
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* item = is_list ? PyList_GET_ITEM(object.ptr(), i) : PyTuple_GET_ITEM(object.ptr(), i);
        int       value = 0;
        if (!parse_int32(py::handle(item), value))
            return false;
        out.push_back(value);
    }
    return true;
}

bool get_attribute(py::handle object, const char* name, py::object& out)
{
    PyObject* value = PyObject_GetAttrString(object.ptr(), name);
    if (!value) {
        if (PyErr_Occurred())
            PyErr_Clear();
        return false;
    }
    out = py::reinterpret_steal<py::object>(value);
    return true;
}

bool parse_change_object(py::handle object, PrinterFileChange& change)
{
    if (!object)
        return false;
    const py::object owned = py::reinterpret_borrow<py::object>(object.ptr());
    if (!py::isinstance<PrinterFileChange>(owned))
        return false;

    py::object answered_obj;
    py::object result_obj;
    py::object reason_obj;
    if (!get_attribute(owned, "answered", answered_obj) || !get_attribute(owned, "result", result_obj) ||
        !get_attribute(owned, "reason", reason_obj))
        return false;

    bool        answered = false;
    int         result   = 0;
    std::string reason;
    if (!parse_bool_strict(answered_obj, answered) || !parse_status(result_obj, result) ||
        !parse_unicode(reason_obj, reason))
        return false;
    if (!answered && result == 0)
        return false;

    change.answered = answered;
    change.result   = result;
    change.reason   = std::move(reason);
    change.err_code = 0;
    return true;
}

bool parse_entries(py::handle object, const std::string& requested_directory, std::vector<PrinterFileEntry>& out)
{
    if (!object)
        return false;
    const bool is_list  = PyList_Check(object.ptr());
    const bool is_tuple = PyTuple_Check(object.ptr());
    if (!is_list && !is_tuple)
        return false;

    // Snapshot the sequence into an owned tuple of owned item references before any Python
    // attribute getter can run and mutate the original list.
    const Py_ssize_t count = is_list ? PyList_GET_SIZE(object.ptr()) : PyTuple_GET_SIZE(object.ptr());
    PyObject* snapshot_raw = PyTuple_New(count);
    if (!snapshot_raw) {
        if (PyErr_Occurred())
            PyErr_Clear();
        return false;
    }
    const py::object snapshot = py::reinterpret_steal<py::object>(snapshot_raw);
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* item = is_list ? PyList_GET_ITEM(object.ptr(), i) : PyTuple_GET_ITEM(object.ptr(), i);
        Py_INCREF(item);
        PyTuple_SET_ITEM(snapshot.ptr(), i, item);
    }

    out.clear();
    out.reserve(static_cast<std::size_t>(count));
    for (Py_ssize_t i = 0; i < count; ++i) {
        const py::object entry_obj = py::reinterpret_borrow<py::object>(PyTuple_GET_ITEM(snapshot.ptr(), i));
        if (!py::isinstance<PrinterFileEntry>(entry_obj))
            return false;

        py::object path_obj;
        py::object size_obj;
        py::object modified_obj;
        py::object is_dir_obj;
        if (!get_attribute(entry_obj, "path", path_obj) || !get_attribute(entry_obj, "size", size_obj) ||
            !get_attribute(entry_obj, "modified", modified_obj) || !get_attribute(entry_obj, "is_dir", is_dir_obj))
            return false;

        PrinterFileEntry entry;
        std::int64_t     modified = 0;
        if (!parse_unicode(path_obj, entry.path) || !parse_uint64(size_obj, entry.size) ||
            !parse_int64(modified_obj, modified) || !parse_bool_strict(is_dir_obj, entry.is_dir))
            return false;
        if (!is_safe_printer_file_path(entry.path))
            return false;
        const std::string name = printer_file_basename(entry.path);
        if (!is_safe_printer_file_basename(name))
            return false;

        const std::size_t slash  = entry.path.find_last_of('/');
        const std::string parent = slash == std::string::npos ? std::string() : entry.path.substr(0, slash);
        if (parent != requested_directory)
            return false;
        if (modified < std::numeric_limits<int>::min() || modified > std::numeric_limits<int>::max())
            return false;
        if (entry.size > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
            return false;

        entry.modified = modified;
        entry.name     = name;
        out.push_back(std::move(entry));
    }
    return true;
}

bool parse_metadata_object(py::handle object, PrinterFileMetadata& metadata)
{
    if (!object)
        return false;
    const py::object owned = py::reinterpret_borrow<py::object>(object.ptr());
    if (!py::isinstance<PrinterFileMetadata>(owned))
        return false;

    py::object estimated_time_obj;
    py::object filament_total_obj;
    py::object filament_weight_obj;
    py::object plates_obj;
    if (!get_attribute(owned, "estimated_time", estimated_time_obj) ||
        !get_attribute(owned, "filament_total", filament_total_obj) ||
        !get_attribute(owned, "filament_weight", filament_weight_obj) || !get_attribute(owned, "plates", plates_obj))
        return false;

    PrinterFileMetadata parsed;
    if (!parse_int32(estimated_time_obj, parsed.estimated_time) ||
        !parse_double_strict(filament_total_obj, parsed.filament_total) ||
        !parse_double_strict(filament_weight_obj, parsed.filament_weight) || !parse_int32_list(plates_obj, parsed.plates))
        return false;
    metadata = std::move(parsed);
    return true;
}

bool validate_metadata(const PrinterFileMetadata& metadata)
{
    if (metadata.estimated_time < 0)
        return false;
    if (!std::isfinite(metadata.filament_total) || metadata.filament_total < 0.0)
        return false;
    if (!std::isfinite(metadata.filament_weight) || metadata.filament_weight < 0.0)
        return false;
    int previous = 0;
    for (const int plate : metadata.plates) {
        if (plate <= previous)
            return false;
        previous = plate;
    }
    return true;
}

void clear_audit_denial_before_python_call()
{
    PluginAuditManager::instance().clear_audit_denial();
}

bool settle_audit_denial_after_python_call()
{
    PluginAuditManager& audit = PluginAuditManager::instance();
    if (!audit.audit_denial_pending())
        return false;
    audit.clear_current_plugin();
    audit.clear_audit_denial();
    return true;
}

int map_python_exception(py::error_already_set& err)
{
    const bool audit_denial = PluginAuditManager::instance().audit_denial_pending();
    if (audit_denial)
        PluginAuditManager::instance().clear_current_plugin();

    int result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
    if (!audit_denial) {
        if (err.matches(PyExc_FileNotFoundError))
            result = BAMBU_NETWORK_ERR_FILE_NOT_EXIST;
        else if (err.matches(PyExc_TimeoutError))
            result = BAMBU_NETWORK_ERR_TIMEOUT;
        else if (err.matches(PyExc_ConnectionError))
            result = BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
        else if (err.matches(PyExc_NotImplementedError))
            result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        else if (err.matches(PyExc_InterruptedError))
            result = BAMBU_NETWORK_ERR_CANCELED;
        else {
            PyObject* type = err.type().ptr();
            PyObject* name = type ? PyObject_GetAttrString(type, "__name__") : nullptr;
            if (name) {
                if (PyUnicode_Check(name)) {
                    const char* text = PyUnicode_AsUTF8(name);
                    if (text && std::string_view(text) == "CancelledError")
                        result = BAMBU_NETWORK_ERR_CANCELED;
                }
                Py_DECREF(name);
            }
            if (PyErr_Occurred())
                PyErr_Clear();
        }
    }
    log_python_exception_keep(err);
    if (audit_denial)
        PluginAuditManager::instance().clear_audit_denial();
    return result;
}

class BridgeOperationJob : public PrinterAgentFileJob
{
public:
    explicit BridgeOperationJob(std::shared_ptr<PrinterAgentPluginCapability> capability)
        : PrinterAgentFileJob(std::move(capability))
    {
        needs_main_dispatcher = true;
    }

    virtual const char* hook_name() const = 0;
    virtual int         invoke_python(py::function& override) = 0;
    virtual void        deliver(int result) = 0;

    void run() override
    {
        if (cancelled_or_unavailable()) {
            deliver_final(cancel_status());
            return;
        }

        int result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        {
            PythonGILState gil;
            if (!gil) {
                result = cancel_status();
            } else if (cancelled_or_unavailable()) {
                result = cancel_status();
            } else {
                clear_audit_denial_before_python_call();
                {
                    std::optional<ScopedPluginAuditContext> audit_scope;
                    if (!capability->audit_plugin_key().empty())
                        audit_scope.emplace(capability->audit_plugin_key(), capability->name());

                    try {
                        py::function override = py::get_override(capability.get(), hook_name());
                        if (!override)
                            result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
                        else
                            result = invoke_python(override);
                    } catch (py::error_already_set& err) {
                        result = map_python_exception(err);
                        BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key() << "': "
                                                 << hook_name() << " failed: " << err.what();
                    } catch (py::cast_error& ex) {
                        BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << capability->audit_plugin_key() << "': "
                                                   << hook_name() << " returned a malformed value: " << ex.what();
                        result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                    } catch (const std::exception& ex) {
                        BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key() << "': "
                                                 << hook_name() << " failed: " << ex.what();
                        result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
                    } catch (...) {
                        BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key() << "': "
                                                 << hook_name() << " failed with an unknown error";
                        result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
                    }
                }

                // A plugin that catches its own PermissionError (or a finalizer released by the
                // audit scope is denied) must not turn an audited denial into success, nor leave
                // the denial flag set for the next worker invocation.
                if (settle_audit_denial_after_python_call()) {
                    BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << capability->audit_plugin_key()
                                               << "': " << hook_name() << " had an audited permission denial";
                    result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
                }

                if (cancelled_or_unavailable())
                    result = cancel_status();
            }
        }
        if (cancelled_or_unavailable())
            result = cancel_status();
        deliver_final(result);
    }

    void run_cancelled(int result) override { deliver_final(result); }

protected:
    bool cancelled_or_unavailable() const
    {
        if (cancelled.load(std::memory_order_acquire))
            return true;
        return !capability || !capability->is_enabled() || capability->is_unloading();
    }

    int cancel_status() const
    {
        if (cancelled.load(std::memory_order_acquire))
            return cancel_result;
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    void deliver_final(int result)
    {
        if (claim_terminal())
            deliver(result);
    }
};

class ListJob final : public BridgeOperationJob
{
public:
    ListJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, PrinterFileRoot root, std::string path,
            std::size_t offset, PrinterFileListFn callback)
        : BridgeOperationJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_root(root), m_path(std::move(path)),
          m_offset(offset), m_callback(std::move(callback))
    {}

    const char* hook_name() const override { return "files_list"; }

    int invoke_python(py::function& override) override
    {
        py::object result = override(m_dev_id, m_root, m_path, m_offset);
        if (!PyTuple_Check(result.ptr()) || PyTuple_GET_SIZE(result.ptr()) != 3)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;

        int status = 0;
        if (!parse_status(py::handle(PyTuple_GET_ITEM(result.ptr(), 0)), status))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        std::vector<PrinterFileEntry> entries;
        if (!parse_entries(py::handle(PyTuple_GET_ITEM(result.ptr(), 1)), m_path, entries))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        bool truncated = false;
        if (!parse_bool_strict(py::handle(PyTuple_GET_ITEM(result.ptr(), 2)), truncated))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;

        if (status != 0) {
            m_entries.clear();
            m_truncated = false;
            return status;
        }
        m_entries   = std::move(entries);
        m_truncated = truncated;
        return 0;
    }

    void deliver(int result) override
    {
        if (result != 0) {
            m_entries.clear();
            m_truncated = false;
        }
        auto callback = std::move(m_callback);
        auto entries  = std::move(m_entries);
        const bool truncated = result == 0 && m_truncated;
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback), entries = std::move(entries), truncated](int final_result) mutable {
                if (final_result != 0)
                    entries.clear();
                if (callback)
                    callback(final_result, std::move(entries), final_result == 0 && truncated);
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    std::string                   m_dev_id;
    PrinterFileRoot               m_root;
    std::string                   m_path;
    std::size_t                   m_offset = 0;
    PrinterFileListFn             m_callback;
    std::vector<PrinterFileEntry> m_entries;
    bool                          m_truncated = false;
};

class ThumbnailJob final : public BridgeOperationJob
{
public:
    ThumbnailJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, PrinterFileRoot root,
                 std::string path, PrinterFileThumbnailFn callback)
        : BridgeOperationJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_root(root), m_path(std::move(path)),
          m_callback(std::move(callback))
    {}

    const char* hook_name() const override { return "files_thumbnail"; }

    int invoke_python(py::function& override) override
    {
        py::object result = override(m_dev_id, m_root, m_path);
        if (!PyTuple_Check(result.ptr()) || PyTuple_GET_SIZE(result.ptr()) != 2)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        int status = 0;
        if (!parse_status(py::handle(PyTuple_GET_ITEM(result.ptr(), 0)), status))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        py::handle image_obj(PyTuple_GET_ITEM(result.ptr(), 1));
        if (!PyBytes_Check(image_obj.ptr()))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (status != 0) {
            m_image.clear();
            return status;
        }
        std::string image;
        if (!parse_bytes(image_obj, image))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        m_image = std::move(image);
        return 0;
    }

    void deliver(int result) override
    {
        if (result != 0)
            m_image.clear();
        auto callback   = std::move(m_callback);
        auto image      = std::move(m_image);
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback), image = std::move(image)](int final_result) mutable {
                if (final_result != 0)
                    image.clear();
                if (callback)
                    callback(final_result, std::move(image));
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    std::string             m_dev_id;
    PrinterFileRoot         m_root;
    std::string             m_path;
    PrinterFileThumbnailFn  m_callback;
    std::string             m_image;
};

class ReadProjectJob final : public BridgeOperationJob
{
public:
    ReadProjectJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, std::string rel_path,
                   PrinterProjectFileFn callback)
        : BridgeOperationJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_rel_path(std::move(rel_path)),
          m_callback(std::move(callback))
    {}

    const char* hook_name() const override { return "files_read_project"; }

    int invoke_python(py::function& override) override
    {
        py::object result = override(m_dev_id, m_rel_path);
        if (!PyTuple_Check(result.ptr()) || PyTuple_GET_SIZE(result.ptr()) != 2)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        int status = 0;
        if (!parse_status(py::handle(PyTuple_GET_ITEM(result.ptr(), 0)), status))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        py::handle bytes_obj(PyTuple_GET_ITEM(result.ptr(), 1));
        if (!PyBytes_Check(bytes_obj.ptr()))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (status != 0) {
            m_bytes.clear();
            return status;
        }
        std::string bytes;
        if (!parse_bytes(bytes_obj, bytes))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        m_bytes = std::move(bytes);
        return 0;
    }

    void deliver(int result) override
    {
        if (result != 0)
            m_bytes.clear();
        auto callback   = std::move(m_callback);
        auto bytes      = std::move(m_bytes);
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback), bytes = std::move(bytes)](int final_result) mutable {
                if (final_result != 0)
                    bytes.clear();
                if (callback)
                    callback(final_result, std::move(bytes));
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    std::string          m_dev_id;
    std::string          m_rel_path;
    PrinterProjectFileFn m_callback;
    std::string          m_bytes;
};

class MetadataJob final : public BridgeOperationJob
{
public:
    MetadataJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, std::string path,
                PrinterFileMetadataFn callback)
        : BridgeOperationJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_path(std::move(path)),
          m_callback(std::move(callback))
    {}

    const char* hook_name() const override { return "files_metadata"; }

    int invoke_python(py::function& override) override
    {
        py::object result = override(m_dev_id, m_path);
        if (!PyTuple_Check(result.ptr()) || PyTuple_GET_SIZE(result.ptr()) != 2)
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        int status = 0;
        if (!parse_status(py::handle(PyTuple_GET_ITEM(result.ptr(), 0)), status))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        py::handle metadata_obj(PyTuple_GET_ITEM(result.ptr(), 1));
        if (metadata_obj.is_none()) {
            if (status == 0)
                return BAMBU_NETWORK_ERR_INVALID_RESULT;
            m_metadata = PrinterFileMetadata{};
            return status;
        }
        if (!py::isinstance<PrinterFileMetadata>(metadata_obj))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        PrinterFileMetadata metadata;
        if (!parse_metadata_object(metadata_obj, metadata))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        if (status != 0) {
            m_metadata = PrinterFileMetadata{};
            return status;
        }
        if (!validate_metadata(metadata))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        m_metadata = std::move(metadata);
        return 0;
    }

    void deliver(int result) override
    {
        if (result != 0)
            m_metadata = PrinterFileMetadata{};
        auto callback   = std::move(m_callback);
        auto metadata   = std::move(m_metadata);
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback), metadata = std::move(metadata)](int final_result) mutable {
                if (final_result != 0)
                    metadata = PrinterFileMetadata{};
                if (callback)
                    callback(final_result, std::move(metadata));
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    std::string           m_dev_id;
    std::string           m_path;
    PrinterFileMetadataFn m_callback;
    PrinterFileMetadata   m_metadata;
};

class DeleteJob final : public BridgeOperationJob
{
public:
    DeleteJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, PrinterFileRoot root,
              std::string path, PrinterFileDeleteFn callback)
        : BridgeOperationJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_root(root), m_path(std::move(path)),
          m_callback(std::move(callback))
    {}

    const char* hook_name() const override { return "files_delete"; }

    int invoke_python(py::function& override) override
    {
        py::object result = override(m_dev_id, m_root, m_path);
        int status = 0;
        if (!parse_status(result, status))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        return status;
    }

    void deliver(int result) override
    {
        auto callback   = std::move(m_callback);
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback)](int final_result) {
                if (callback)
                    callback(final_result);
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    std::string          m_dev_id;
    PrinterFileRoot      m_root;
    std::string          m_path;
    PrinterFileDeleteFn  m_callback;
};

class ChangeJob final : public BridgeOperationJob
{
public:
    enum class Kind { Move, Mkdir, Rmdir };

    ChangeJob(std::shared_ptr<PrinterAgentPluginCapability> capability, Kind kind, std::string dev_id, std::string path,
              std::string to, PrinterFileChangeFn callback)
        : BridgeOperationJob(std::move(capability)), m_kind(kind), m_dev_id(std::move(dev_id)), m_path(std::move(path)),
          m_to(std::move(to)), m_callback(std::move(callback))
    {}

    const char* hook_name() const override
    {
        switch (m_kind) {
        case Kind::Move: return "files_move";
        case Kind::Mkdir: return "files_mkdir";
        case Kind::Rmdir: return "files_rmdir";
        }
        return "files_move";
    }

    int invoke_python(py::function& override) override
    {
        py::object result = m_kind == Kind::Move ? override(m_dev_id, m_path, m_to)
                                                  : override(m_dev_id, m_path);
        PrinterFileChange change;
        if (!parse_change_object(result, change))
            return BAMBU_NETWORK_ERR_INVALID_RESULT;
        m_change = std::move(change);
        return 0;
    }

    void deliver(int result) override
    {
        if (result != 0) {
            m_change        = PrinterFileChange{};
            m_change.result = result;
        }
        auto callback   = std::move(m_callback);
        auto change     = m_change;
        const int initial_result = result;
        auto completion = std::make_shared<PrinterAgentFileCompletion>(
            [callback = std::move(callback), change, initial_result](int final_result) mutable {
                if (final_result != initial_result) {
                    change        = PrinterFileChange{};
                    change.result = final_result;
                }
                if (callback)
                    callback(change);
            });
        PrinterAgentFileRuntime::instance().post_main_completion(*this, result, std::move(completion));
    }

private:
    Kind                m_kind;
    std::string         m_dev_id;
    std::string         m_path;
    std::string         m_to;
    PrinterFileChangeFn m_callback;
    PrinterFileChange   m_change;
};

class ReadFileJob final : public PrinterAgentFileJob
{
public:
    ReadFileJob(std::shared_ptr<PrinterAgentPluginCapability> capability, std::string dev_id, PrinterFileRoot root,
                std::string path, std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
        : PrinterAgentFileJob(std::move(capability)), m_dev_id(std::move(dev_id)), m_root(root), m_path(std::move(path)),
          m_size(size), m_chunk(std::move(chunk)), m_done(std::move(done))
    {}

    void run() override
    {
        if (cancelled_or_unavailable()) {
            finish(cancel_status());
            return;
        }

        if (m_size == 0) {
            if (m_chunk && !m_chunk(0, std::string{})) {
                finish(BAMBU_NETWORK_ERR_CANCELED);
                return;
            }
            if (cancelled_or_unavailable()) {
                finish(cancel_status());
                return;
            }
            // Ask for one byte so an empty listing can still detect a file that grew after it
            // was listed; only an empty success reply confirms the zero length.
            std::string bytes;
            const int   result = invoke_read(0, 1, bytes);
            if (result != 0) {
                finish(result);
                return;
            }
            if (!bytes.empty()) {
                finish(BAMBU_NETWORK_ERR_INVALID_RESULT);
                return;
            }
            if (cancelled_or_unavailable()) {
                finish(cancel_status());
                return;
            }
            finish(0);
            return;
        }

        // Growth beyond a nonzero listed size is not discoverable while reading exactly the
        // listed ranges; the plugin's files_read implementation is responsible for reporting
        // the current file as the printer sees it (for example by checking its own size/version).
        std::uint64_t offset = 0;
        while (offset < m_size) {
            if (cancelled_or_unavailable()) {
                finish(cancel_status());
                return;
            }
            if (m_chunk && !m_chunk(offset, std::string{})) {
                finish(BAMBU_NETWORK_ERR_CANCELED);
                return;
            }
            if (cancelled_or_unavailable()) {
                finish(cancel_status());
                return;
            }

            const std::uint64_t remaining = m_size - offset;
            const std::uint64_t requested = std::min<std::uint64_t>(remaining, MAX_READ_RANGE);
            std::string         bytes;
            const int           result = invoke_read(offset, requested, bytes);
            if (result != 0) {
                finish(result);
                return;
            }
            if (cancelled_or_unavailable()) {
                finish(cancel_status());
                return;
            }
            if (bytes.empty() || bytes.size() > requested || bytes.size() > remaining) {
                finish(BAMBU_NETWORK_ERR_INVALID_RESULT);
                return;
            }

            const std::uint64_t got = static_cast<std::uint64_t>(bytes.size());
            if (m_chunk && !m_chunk(offset, std::move(bytes))) {
                finish(BAMBU_NETWORK_ERR_CANCELED);
                return;
            }
            offset += got;
        }
        if (cancelled_or_unavailable()) {
            finish(cancel_status());
            return;
        }
        finish(0);
    }

    void run_cancelled(int result) override { finish(result); }

private:
    bool cancelled_or_unavailable() const
    {
        if (cancelled.load(std::memory_order_acquire))
            return true;
        return !capability || !capability->is_enabled() || capability->is_unloading();
    }

    int cancel_status() const
    {
        if (cancelled.load(std::memory_order_acquire))
            return cancel_result;
        return BAMBU_NETWORK_ERR_CANCELED;
    }

    void finish(int result)
    {
        if (!claim_terminal())
            return;
        if (m_done)
            m_done(result);
    }

    // Returns 0 on success with bytes filled, a negative error/mapped Python exception result, or
    // -19 for a malformed reply. Cancellation is folded into the returned result.
    int invoke_read(std::uint64_t offset, std::uint64_t length, std::string& bytes)
    {
        if (cancelled_or_unavailable())
            return cancel_status();

        PythonGILState gil;
        if (!gil)
            return cancel_status();
        if (cancelled_or_unavailable())
            return cancel_status();

        clear_audit_denial_before_python_call();
        int result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        {
            std::optional<ScopedPluginAuditContext> audit_scope;
            if (!capability->audit_plugin_key().empty())
                audit_scope.emplace(capability->audit_plugin_key(), capability->name());

            try {
                py::function override = py::get_override(capability.get(), "files_read");
                if (!override) {
                    result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
                } else {
                    py::object reply = override(m_dev_id, m_root, m_path, offset, length);
                    if (!PyTuple_Check(reply.ptr()) || PyTuple_GET_SIZE(reply.ptr()) != 2) {
                        result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                    } else {
                        int status = 0;
                        if (!parse_status(py::handle(PyTuple_GET_ITEM(reply.ptr(), 0)), status)) {
                            result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                        } else {
                            py::handle bytes_obj(PyTuple_GET_ITEM(reply.ptr(), 1));
                            if (!PyBytes_Check(bytes_obj.ptr())) {
                                result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                            } else if (status != 0) {
                                result = status;
                            } else {
                                std::string chunk;
                                if (!parse_bytes(bytes_obj, chunk, length))
                                    result = BAMBU_NETWORK_ERR_INVALID_RESULT;
                                else {
                                    bytes  = std::move(chunk);
                                    result = 0;
                                }
                            }
                        }
                    }
                }
            } catch (py::error_already_set& err) {
                result = map_python_exception(err);
                BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key()
                                         << "': files_read failed: " << err.what();
            } catch (py::cast_error& ex) {
                BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << capability->audit_plugin_key()
                                           << "': files_read returned a malformed value: " << ex.what();
                result = BAMBU_NETWORK_ERR_INVALID_RESULT;
            } catch (const std::exception& ex) {
                BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key()
                                         << "': files_read failed: " << ex.what();
                result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
            } catch (...) {
                BOOST_LOG_TRIVIAL(error) << "Printer agent plugin '" << capability->audit_plugin_key()
                                         << "': files_read failed with an unknown error";
                result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
            }
        }

        if (settle_audit_denial_after_python_call()) {
            BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << capability->audit_plugin_key()
                                       << "': files_read had an audited permission denial";
            result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        }

        if (cancelled_or_unavailable())
            result = cancel_status();
        if (result != 0)
            bytes.clear();
        return result;
    }

    std::string         m_dev_id;
    PrinterFileRoot     m_root;
    std::string         m_path;
    std::uint64_t       m_size = 0;
    PrinterFileChunkFn  m_chunk;
    PrinterFileReadFn   m_done;
};

void ensure_file_bridge_ready(PrinterAgentPluginCapability& self)
{
    if (self.file_hooks_initialized())
        return;
    PluginCapabilityInterface::RefCounter ref_counter(static_cast<PluginCapabilityInterface&>(self));
    if (!self.is_enabled() || self.is_unloading())
        return;

    PythonGILState gil;
    if (!gil || !self.is_enabled() || self.is_unloading())
        return;
    if (!self.file_runtime_self()) {
        try {
            py::object py_self = py::cast(static_cast<PrinterAgentPluginCapability*>(&self),
                                          py::return_value_policy::reference);
            if (py_self) {
                auto alias = py_self.cast<std::shared_ptr<PrinterAgentPluginCapability>>();
                if (alias)
                    self.set_file_runtime_self(alias);
            }
        } catch (...) {
            if (PyErr_Occurred())
                PyErr_Clear();
        }
    }
    if (!self.file_hooks_initialized())
        self.initialize_file_hooks();
}

int check_file_dispatch(PrinterAgentPluginCapability& self, PrinterFileHook hook, bool needs_main_dispatcher,
                        std::shared_ptr<PrinterAgentPluginCapability>& capability)
{
    ensure_file_bridge_ready(self);
    if ((self.file_hook_mask() & printer_file_hook_bit(hook)) == 0)
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (!self.is_enabled() || self.is_unloading())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    capability = self.file_runtime_self();
    if (!capability || !capability->is_enabled() || capability->is_unloading())
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    if (needs_main_dispatcher && wxTheApp != nullptr &&
        !PrinterAgentFileRuntime::instance().has_valid_dispatcher(&self))
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    return 0;
}

int submit_status(const PrinterAgentFileRuntime::SubmitResult result)
{
    switch (result) {
    case PrinterAgentFileRuntime::SubmitResult::Accepted: return 0;
    case PrinterAgentFileRuntime::SubmitResult::QueueFull: return BAMBU_NETWORK_ERR_SEND_MSG_FAILED;
    case PrinterAgentFileRuntime::SubmitResult::Unavailable: return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    return BAMBU_NETWORK_ERR_INVALID_HANDLE;
}

PrinterFileChange failed_change(int result)
{
    PrinterFileChange change;
    change.result = result;
    return change;
}

int validate_change_path(const std::string& path, const std::string* to = nullptr)
{
    if (!is_safe_printer_file_path(path) || (to && !is_safe_printer_file_path(*to)))
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    return 0;
}

} // namespace

void PrinterAgentPluginCapability::set_file_runtime_self(const std::shared_ptr<PrinterAgentPluginCapability>& self)
{
    std::lock_guard<std::mutex> lock(m_file_self_mutex);
    m_file_self = self;
}

std::shared_ptr<PrinterAgentPluginCapability> PrinterAgentPluginCapability::file_runtime_self() const
{
    std::lock_guard<std::mutex> lock(m_file_self_mutex);
    return m_file_self.lock();
}

void PrinterAgentPluginCapability::initialize_file_hooks()
{
    PluginCapabilityInterface::RefCounter ref_counter(static_cast<PluginCapabilityInterface&>(*this));
    std::uint32_t                        mask = 0;
    clear_audit_denial_before_python_call();
    {
        std::optional<ScopedPluginAuditContext> audit_scope;
        if (!audit_plugin_key().empty())
            audit_scope.emplace(audit_plugin_key(), name());
        try {
            const std::pair<const char*, PrinterFileHook> hooks[] = {
                {"files_list", PrinterFileHook::List},
                {"files_thumbnail", PrinterFileHook::Thumbnail},
                {"files_read", PrinterFileHook::Read},
                {"files_delete", PrinterFileHook::Delete},
                {"files_metadata", PrinterFileHook::Metadata},
                {"files_read_project", PrinterFileHook::ReadProject},
                {"files_move", PrinterFileHook::Move},
                {"files_mkdir", PrinterFileHook::Mkdir},
                {"files_rmdir", PrinterFileHook::Rmdir},
            };
            for (const auto& [name, hook] : hooks) {
                py::function override = py::get_override(static_cast<const PrinterAgentPluginCapability*>(this), name);
                if (override)
                    mask |= printer_file_hook_bit(hook);
            }
        } catch (py::error_already_set& err) {
            const bool audit_denial = PluginAuditManager::instance().audit_denial_pending();
            if (audit_denial) {
                PluginAuditManager::instance().clear_current_plugin();
                log_python_exception_keep(err);
                PluginAuditManager::instance().clear_audit_denial();
            } else {
                log_python_exception_keep(err);
            }
        } catch (const std::exception& ex) {
            BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << audit_plugin_key()
                                       << "': file hook detection failed: " << ex.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << audit_plugin_key()
                                       << "': file hook detection failed";
        }
    }
    if (settle_audit_denial_after_python_call())
        BOOST_LOG_TRIVIAL(warning) << "Printer agent plugin '" << audit_plugin_key()
                                   << "': file hook detection had an audited permission denial";
    m_file_hook_mask.store(mask, std::memory_order_release);
    m_file_hooks_initialized.store(true, std::memory_order_release);
}

PrinterAgentPluginCapability::~PrinterAgentPluginCapability()
{
    PrinterAgentFileRuntime::instance().forget_capability(static_cast<PluginCapabilityInterface*>(this));
}

int PrinterAgentPluginCapability::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                     std::size_t offset, PrinterFileListFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::List, true, capability); status != 0) {
        if (callback)
            callback(status, {}, false);
        return status;
    }
    auto job = std::make_shared<ListJob>(capability, dev_id, root, path, offset, callback);
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(status, {}, false);
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root,
                                                             const std::string& path, PrinterFileThumbnailFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::Thumbnail, true, capability); status != 0) {
        if (callback)
            callback(status, {});
        return status;
    }
    auto job = std::make_shared<ThumbnailJob>(capability, dev_id, root, path, callback);
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(status, {});
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                    std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::Read, false, capability); status != 0)
        return status;
    auto job = std::make_shared<ReadFileJob>(capability, dev_id, root, path, size, std::move(chunk), std::move(done));
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    return status == 0 ? 0 : status;
}

int PrinterAgentPluginCapability::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                      PrinterFileDeleteFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::Delete, true, capability); status != 0) {
        if (callback)
            callback(status);
        return status;
    }
    auto job = std::make_shared<DeleteJob>(capability, dev_id, root, path, callback);
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(status);
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                                            PrinterFileMetadataFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::Metadata, true, capability); status != 0) {
        if (callback)
            callback(status, PrinterFileMetadata{});
        return status;
    }
    auto job = std::make_shared<MetadataJob>(capability, dev_id, path, callback);
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(status, PrinterFileMetadata{});
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::read_project_file(const std::string& dev_id, const std::string& rel_path,
                                                    PrinterProjectFileFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    if (const int status = check_file_dispatch(*this, PrinterFileHook::ReadProject, true, capability); status != 0) {
        if (callback)
            callback(status, {});
        return status;
    }
    auto job = std::make_shared<ReadProjectJob>(capability, dev_id, rel_path, callback);
    const int status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(status, {});
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::move_printer_file(const std::string& dev_id, const std::string& path, const std::string& to,
                                                    PrinterFileChangeFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    int status = check_file_dispatch(*this, PrinterFileHook::Move, true, capability);
    if (status == 0)
        status = validate_change_path(path, &to);
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    auto job = std::make_shared<ChangeJob>(capability, ChangeJob::Kind::Move, dev_id, path, to, callback);
    status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::make_printer_directory(const std::string& dev_id, const std::string& path,
                                                         PrinterFileChangeFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    int status = check_file_dispatch(*this, PrinterFileHook::Mkdir, true, capability);
    if (status == 0)
        status = validate_change_path(path);
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    auto job = std::make_shared<ChangeJob>(capability, ChangeJob::Kind::Mkdir, dev_id, path, std::string(), callback);
    status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    return 0;
}

int PrinterAgentPluginCapability::remove_printer_directory(const std::string& dev_id, const std::string& path,
                                                           PrinterFileChangeFn callback)
{
    std::shared_ptr<PrinterAgentPluginCapability> capability;
    int status = check_file_dispatch(*this, PrinterFileHook::Rmdir, true, capability);
    if (status == 0)
        status = validate_change_path(path);
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    auto job = std::make_shared<ChangeJob>(capability, ChangeJob::Kind::Rmdir, dev_id, path, std::string(), callback);
    status = submit_status(PrinterAgentFileRuntime::instance().submit(job));
    if (status != 0) {
        if (callback)
            callback(failed_change(status));
        return status;
    }
    return 0;
}

} // namespace Slic3r
