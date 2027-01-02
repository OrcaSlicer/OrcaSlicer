#include "PrinterAgentPluginCapability.hpp"
#include "PrinterAgentPluginCapabilityTrampoline.hpp"
#include "PrinterAgentFileRuntime.hpp"

#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/IPrinterFileOperations.hpp"
#include "slic3r/Utils/PrinterAgentErrors.hpp"
#include <pybind11/cast.h>
#include "slic3r/Utils/bambu_networking.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <pybind11/functional.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>
#include <pybind11/stl.h>

#include <string>
#include "slic3r/plugin/PythonPluginInterface.hpp"
#include <utility>
#include <vector>

namespace py = pybind11;

namespace Slic3r {

namespace {

std::string strict_type_name(py::handle object)
{
    if (!object)
        return "None";
    PyObject* type = reinterpret_cast<PyObject*>(Py_TYPE(object.ptr()));
    PyObject* name = type ? PyObject_GetAttrString(type, "__name__") : nullptr;
    if (!name) {
        if (PyErr_Occurred())
            PyErr_Clear();
        return "object";
    }
    std::string result = "object";
    if (PyUnicode_Check(name)) {
        const char* text = PyUnicode_AsUTF8(name);
        if (text)
            result = text;
    }
    Py_DECREF(name);
    if (PyErr_Occurred())
        PyErr_Clear();
    return result;
}

long long strict_longlong(py::handle object, const char* name)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        throw py::type_error(std::string(name) + " must be an int, not " + strict_type_name(object));
    int       overflow = 0;
    long long raw      = PyLong_AsLongLongAndOverflow(object.ptr(), &overflow);
    if (overflow != 0 || PyErr_Occurred()) {
        if (PyErr_Occurred())
            PyErr_Clear();
        throw py::value_error(std::string(name) + " is out of range");
    }
    return raw;
}

int strict_int32(py::handle object, const char* name)
{
    const long long raw = strict_longlong(object, name);
    if (raw < std::numeric_limits<int>::min() || raw > std::numeric_limits<int>::max())
        throw py::value_error(std::string(name) + " is out of range");
    return static_cast<int>(raw);
}

std::uint64_t strict_uint64(py::handle object, const char* name)
{
    if (!object || !PyLong_Check(object.ptr()) || PyBool_Check(object.ptr()))
        throw py::type_error(std::string(name) + " must be an int, not " + strict_type_name(object));
    const unsigned long long raw = PyLong_AsUnsignedLongLong(object.ptr());
    if (PyErr_Occurred()) {
        PyErr_Clear();
        throw py::value_error(std::string(name) + " is out of range");
    }
    return static_cast<std::uint64_t>(raw);
}

std::int64_t strict_int64(py::handle object, const char* name)
{
    return static_cast<std::int64_t>(strict_longlong(object, name));
}

double strict_double(py::handle object, const char* name)
{
    if (!object)
        throw py::type_error(std::string(name) + " must be a number");
    if (PyFloat_Check(object.ptr()))
        return PyFloat_AS_DOUBLE(object.ptr());
    if (PyLong_Check(object.ptr()) && !PyBool_Check(object.ptr())) {
        const double raw = PyLong_AsDouble(object.ptr());
        if (PyErr_Occurred()) {
            PyErr_Clear();
            throw py::value_error(std::string(name) + " is out of range");
        }
        return raw;
    }
    throw py::type_error(std::string(name) + " must be a number, not " + strict_type_name(object));
}

bool strict_bool(py::handle object, const char* name)
{
    if (!object || !PyBool_Check(object.ptr()))
        throw py::type_error(std::string(name) + " must be a bool, not " + strict_type_name(object));
    return object.ptr() == Py_True;
}

std::string strict_string(py::handle object, const char* name)
{
    if (!object || !PyUnicode_Check(object.ptr()))
        throw py::type_error(std::string(name) + " must be str, not " + strict_type_name(object));
    Py_ssize_t  size = 0;
    const char* data = PyUnicode_AsUTF8AndSize(object.ptr(), &size);
    if (!data) {
        if (PyErr_Occurred())
            PyErr_Clear();
        throw py::value_error(std::string(name) + " must be valid UTF-8 text");
    }
    return std::string(data, static_cast<std::size_t>(size));
}

int strict_status(py::handle object, const char* name)
{
    const int result = strict_int32(object, name);
    if (result > 0)
        throw py::value_error(std::string(name) + " must be 0 or a negative error code");
    return result;
}

std::vector<int> strict_int_list(py::handle object, const char* name)
{
    const bool is_list  = object && PyList_Check(object.ptr());
    const bool is_tuple = object && PyTuple_Check(object.ptr());
    if (!is_list && !is_tuple)
        throw py::type_error(std::string(name) + " must be a list of ints");

    const Py_ssize_t count = is_list ? PyList_GET_SIZE(object.ptr()) : PyTuple_GET_SIZE(object.ptr());
    std::vector<int> values;
    values.reserve(static_cast<std::size_t>(count));
    for (Py_ssize_t i = 0; i < count; ++i) {
        PyObject* item = is_list ? PyList_GET_ITEM(object.ptr(), i) : PyTuple_GET_ITEM(object.ptr(), i);
        if (!PyLong_Check(item) || PyBool_Check(item))
            throw py::type_error(std::string(name) + " items must be ints");
        int       overflow = 0;
        long long value    = PyLong_AsLongLongAndOverflow(item, &overflow);
        if (overflow != 0 || PyErr_Occurred()) {
            if (PyErr_Occurred())
                PyErr_Clear();
            throw py::value_error(std::string(name) + " contains an out-of-range int");
        }
        if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())
            throw py::value_error(std::string(name) + " contains an out-of-range int");
        values.push_back(static_cast<int>(value));
    }
    return values;
}

PrinterFileEntry make_file_entry(py::handle path_obj, py::handle size_obj, py::handle modified_obj, py::handle is_dir_obj)
{
    const std::string path = strict_string(path_obj, "path");
    if (!is_safe_printer_file_path(path))
        throw py::value_error("PrinterFileEntry path must be a safe relative path without traversal");

    PrinterFileEntry entry;
    entry.path     = path;
    entry.name     = printer_file_basename(entry.path);
    entry.size     = strict_uint64(size_obj, "size");
    entry.modified = strict_int64(modified_obj, "modified");
    entry.is_dir   = strict_bool(is_dir_obj, "is_dir");
    return entry;
}

PrinterFileMetadata make_file_metadata(py::handle estimated_time_obj, py::handle filament_total_obj,
                                       py::handle filament_weight_obj, py::handle plates_obj)
{
    PrinterFileMetadata metadata;
    metadata.estimated_time  = strict_int32(estimated_time_obj, "estimated_time");
    metadata.filament_total  = strict_double(filament_total_obj, "filament_total");
    metadata.filament_weight = strict_double(filament_weight_obj, "filament_weight");
    metadata.plates          = strict_int_list(plates_obj, "plates");
    return metadata;
}

PrinterFileChange make_file_change(py::handle answered_obj, py::handle result_obj, py::handle reason_obj)
{
    PrinterFileChange change;
    change.answered = strict_bool(answered_obj, "answered");
    change.result   = strict_status(result_obj, "result");
    if (!change.answered && change.result == 0)
        throw py::value_error("PrinterFileChange result must be negative when answered is False");
    change.reason   = strict_string(reason_obj, "reason");
    change.err_code = 0;
    return change;
}

PrinterFileChange unsupported_change()
{
    PrinterFileChange change;
    change.result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    return change;
}

} // namespace

PrinterStorageActions PrinterAgentPluginCapability::storage_actions(const std::string& dev_id) const
{
    PrinterStorageActions actions;
    if (!is_enabled() || is_unloading() || !file_hooks_initialized())
        return actions;

    // start_sdcard_print() is a required plugin operation, so stored-file printing is available.
    actions.stored_print = StoredPrintMode::StoredPath;
    // Model download reads the stored file through the files_read hook, so it is allowed only when
    // the plugin implements that hook.
    actions.allow_model_download = (file_hook_mask() & printer_file_hook_bit(PrinterFileHook::Read)) != 0;
    actions.allow_all_listed_models = false;
    actions.internal_storage_selector.clear();
    actions.placeholder_asset.clear();
    // The plugin API has no hook or supports_command() override for print history or timelapse
    // storage commands, and supports_command() inherits the always-true default. Preserve the
    // legacy Storage-tab behavior: offer these actions only when the plugin opts into
    // "printer_files" for this device.
    const bool printer_files = supports_feature(dev_id, "printer_files");
    actions.print_history   = printer_files;
    actions.timelapse_space = printer_files;
    return actions;
}

void PrinterAgentPluginCapability::RegisterBindings(pybind11::module_& module)
{
    auto printer_agent_module = module.def_submodule("printer_agent", "Printer Agent API");

    py::enum_<FilamentSyncMode>(printer_agent_module, "FilamentSyncMode",
                                "How the host gets a printer's filament (AMS) data; returned by\n"
                                "PrinterAgentBase.get_filament_sync_mode().")
        .value("None_", FilamentSyncMode::none, "The agent provides no filament data.")
        .value("Subscription", FilamentSyncMode::subscription,
               "The printer's status messages carry the filament data as it changes.")
        .value("Pull", FilamentSyncMode::pull, "The host calls fetch_filament_info() whenever it needs the data.")
        .export_values();

    py::enum_<CameraStreamMode>(printer_agent_module, "CameraStreamMode",
                                "How the host shows a printer's camera; returned by\n"
                                "PrinterAgentBase.get_camera_stream_mode(). Every mode but None_ plays the URL from\n"
                                "get_camera_url().")
        .value("None_", CameraStreamMode::none, "The printer has no camera view.")
        .value("HTTP", CameraStreamMode::http, "An http:// video stream.")
        .value("HTTPS", CameraStreamMode::https, "An https:// video stream.")
        .value("HTTP_SNAPSHOT", CameraStreamMode::http_snapshot, "An HTTP endpoint that returns one image per request.")
        .value("RTSP", CameraStreamMode::rtsp, "An rtsp:// stream on the LAN.")
        .export_values();

    py::enum_<PrinterErrorKind>(printer_agent_module, "PrinterErrorKind",
                                "Which device error lookup is being performed.")
        .value("HMS", PrinterErrorKind::hms, "A health-monitoring item.")
        .value("Dialog", PrinterErrorKind::dialog, "A print or command error dialog code.")
        .export_values();

    py::enum_<PrinterFileRoot>(printer_agent_module, "PrinterFileRoot",
                               "A printer storage root named by the file hooks on PrinterAgentBase.")
        .value("GCodes", PrinterFileRoot::GCodes, "The gcodes root: G-code files, projects and folders.")
        .value("Timelapse", PrinterFileRoot::Timelapse, "The timelapse root: recorded videos.")
        .export_values();

    py::class_<PrinterFileEntry>(printer_agent_module, "PrinterFileEntry",
                                 "One file or folder entry in a storage listing returned by PrinterAgentBase.files_list().")
        .def(py::init([](py::object path, py::object size, py::object modified, py::object is_dir) {
                 return make_file_entry(path, size, modified, is_dir);
             }),
             py::arg("path"), py::arg("size"), py::arg("modified") = 0, py::arg("is_dir") = false,
             "An entry at path relative to its storage root, with its size in bytes, Unix modification time\n"
             "and whether it is a folder. path must be a safe relative path without traversal.")
        .def_property_readonly(
            "name", [](const PrinterFileEntry& entry) { return printer_file_basename(entry.path); },
            "The basename of path, for display and as the local download filename.")
        .def_property(
            "path", [](const PrinterFileEntry& entry) { return entry.path; },
            [](PrinterFileEntry& entry, py::object path_obj) {
                std::string path = strict_string(path_obj, "path");
                if (!is_safe_printer_file_path(path))
                    throw py::value_error("PrinterFileEntry path must be a safe relative path without traversal");
                entry.path = std::move(path);
                entry.name = printer_file_basename(entry.path);
            },
            "Path of the entry relative to its storage root.")
        .def_property(
            "size", [](const PrinterFileEntry& entry) { return entry.size; },
            [](PrinterFileEntry& entry, py::object size_obj) { entry.size = strict_uint64(size_obj, "size"); },
            "Size in bytes.")
        .def_property(
            "modified", [](const PrinterFileEntry& entry) { return entry.modified; },
            [](PrinterFileEntry& entry, py::object modified_obj) {
                entry.modified = strict_int64(modified_obj, "modified");
            },
            "Unix modification time in seconds.")
        .def_property(
            "is_dir", [](const PrinterFileEntry& entry) { return entry.is_dir; },
            [](PrinterFileEntry& entry, py::object is_dir_obj) { entry.is_dir = strict_bool(is_dir_obj, "is_dir"); },
            "True when the entry is a folder.");

    py::class_<PrinterFileMetadata>(printer_agent_module, "PrinterFileMetadata",
                                    "File-card metadata returned by PrinterAgentBase.files_metadata().")
        .def(py::init([](py::object estimated_time, py::object filament_total, py::object filament_weight, py::object plates) {
                 return make_file_metadata(estimated_time, filament_total, filament_weight, plates);
             }),
             py::arg("estimated_time") = 0, py::arg("filament_total") = 0.0,
             py::arg("filament_weight") = 0.0, py::arg("plates") = py::list(),
             "Metadata of a G-code or project file: estimated print time in seconds, filament length in\n"
             "millimetres and weight in grams, and the 1-based plate numbers of a sliced project.")
        .def_property(
            "estimated_time", [](const PrinterFileMetadata& metadata) { return metadata.estimated_time; },
            [](PrinterFileMetadata& metadata, py::object value) {
                metadata.estimated_time = strict_int32(value, "estimated_time");
            },
            "Estimated print time in seconds.")
        .def_property(
            "filament_total", [](const PrinterFileMetadata& metadata) { return metadata.filament_total; },
            [](PrinterFileMetadata& metadata, py::object value) {
                metadata.filament_total = strict_double(value, "filament_total");
            },
            "Filament length in millimetres.")
        .def_property(
            "filament_weight", [](const PrinterFileMetadata& metadata) { return metadata.filament_weight; },
            [](PrinterFileMetadata& metadata, py::object value) {
                metadata.filament_weight = strict_double(value, "filament_weight");
            },
            "Filament weight in grams.")
        .def_property(
            "plates", [](const PrinterFileMetadata& metadata) { return metadata.plates; },
            [](PrinterFileMetadata& metadata, py::object value) { metadata.plates = strict_int_list(value, "plates"); },
            "1-based plate numbers of a sliced project, ascending.");

    py::class_<PrinterFileChange>(printer_agent_module, "PrinterFileChange",
                                  "The answer to a storage change such as files_move(), files_mkdir() or files_rmdir().")
        .def(py::init([](py::object answered, py::object result, py::object reason) {
                 return make_file_change(answered, result, reason);
             }),
             py::arg("answered"), py::arg("result"), py::arg("reason") = std::string(),
             "answered says whether the printer replied; result is 0 on success or a negative code. reason is\n"
             "the printer's refusal text when it gave one.")
        .def_property(
            "answered", [](const PrinterFileChange& change) { return change.answered; },
            [](PrinterFileChange& change, py::object value) {
                const bool answered = strict_bool(value, "answered");
                if (!answered && change.result == 0)
                    throw py::value_error("PrinterFileChange result must be negative when answered is False");
                change.answered = answered;
            },
            "Whether the printer replied.")
        .def_property(
            "result", [](const PrinterFileChange& change) { return change.result; },
            [](PrinterFileChange& change, py::object value) {
                const int result = strict_status(value, "result");
                if (!change.answered && result == 0)
                    throw py::value_error("PrinterFileChange result must be negative when answered is False");
                change.result = result;
            },
            "0 on success, or a negative error code.")
        .def_property(
            "reason", [](const PrinterFileChange& change) { return change.reason; },
            [](PrinterFileChange& change, py::object value) { change.reason = strict_string(value, "reason"); },
            "The printer's reason for a refusal, when given.")
        .def_property_readonly("err_code", [](const PrinterFileChange& change) { return change.err_code; },
                               "Always 0 for plugin file changes.");

    py::class_<PrinterErrorQuery>(printer_agent_module, "PrinterErrorQuery",
                                  "One per-device error lookup passed to PrinterAgentBase.lookup_error().")
        .def(py::init<>())
        .def_readwrite("dev_id", &PrinterErrorQuery::dev_id, "The printer's device id.")
        .def_readwrite("model_id", &PrinterErrorQuery::model_id,
                       "The printer's model id as reported by the device or preset; empty when unknown.")
        .def_readwrite("locale", &PrinterErrorQuery::locale, "The requested message locale.")
        .def_readwrite("kind", &PrinterErrorQuery::kind, "PrinterErrorKind.HMS or PrinterErrorKind.Dialog.")
        .def_readwrite("code", &PrinterErrorQuery::code,
                       "The normalised lookup key: the legacy HMS key or the eight-digit dialog code.")
        .def_readwrite("raw_code", &PrinterErrorQuery::raw_code,
                       "The exact OPCP key where it differs: the full sixteen-digit HMS attr/code key.")
        .def_readwrite("allow_network", &PrinterErrorQuery::allow_network,
                       "False when policy forbids network access. Do not return remote image or wiki URLs then.");

    py::class_<PrinterErrorInfo>(printer_agent_module, "PrinterErrorInfo",
                                 "What PrinterAgentBase.lookup_error() found. Every field is optional, so a "
                                 "present but empty message stays different from no entry.")
        .def(py::init<>())
        .def_readwrite("message", &PrinterErrorInfo::message,
                       "The message, or None when this lookup has no message. An empty string is a deliberate "
                       "suppression and the host does not fall back.")
        .def_readwrite("image", &PrinterErrorInfo::image, "A local image path or HTTP URL, or None.")
        .def_readwrite("buttons", &PrinterErrorInfo::buttons,
                       "Action ids for the error dialog, or None. They use DeviceErrorDialog's ActionButton values.")
        .def_readwrite("wiki_url", &PrinterErrorInfo::wiki_url, "A help page URL, or None.")
        .def_readwrite("internal", &PrinterErrorInfo::internal,
                       "True when the error is internal and must not open a dialog.");

    py::class_<AgentInfo>(printer_agent_module, "AgentInfo",
                          "Identity of a printer agent, returned by PrinterAgentBase.get_agent_info().")
        .def(py::init<>())
        .def(py::init([](std::string id, std::string name, std::string version, std::string description) {
                 return AgentInfo{std::move(id), std::move(name), std::move(version), std::move(description)};
             }),
             py::arg("id"), py::arg("name"), py::arg("version"), py::arg("description"),
             "An AgentInfo with these fields, each as its property describes; AgentInfo() leaves them all empty.")
        .def_readwrite("id", &AgentInfo::id,
                       "Agent id, e.g. \"moonraker\". Printer presets select their agent by this id, so it must be\n"
                       "non-empty and must not change; a capability whose id another agent already uses is disabled.")
        .def_readwrite("name", &AgentInfo::name, "Name shown to the user, e.g. \"Moonraker\".")
        .def_readwrite("version", &AgentInfo::version, "Agent version string, e.g. \"1.0.0\".")
        .def_readwrite("description", &AgentInfo::description, "Short description of the agent.");

    py::class_<detectResult>(printer_agent_module, "DetectResult",
                             "What PrinterAgentBase.bind_detect() reports about a printer found at an IP address.")
        .def(py::init<>())
        .def_readwrite("result_msg", &detectResult::result_msg, "Detail text. The host does not read it.")
        .def_readwrite("command", &detectResult::command, "The host does not read it.")
        .def_readwrite("dev_id", &detectResult::dev_id, "The printer's device id (serial number).")
        .def_readwrite("model_id", &detectResult::model_id,
                       "The printer's model id, stored as the device's printer type.")
        .def_readwrite("dev_name", &detectResult::dev_name, "The printer's display name.")
        .def_readwrite("version", &detectResult::version, "The printer's firmware version.")
        .def_readwrite("bind_state", &detectResult::bind_state,
                       "\"free\" when the printer can be added, \"occupied\" when it is bound to another account (the\n"
                       "host then refuses it).")
        .def_readwrite("connect_type", &detectResult::connect_type,
                       "\"lan\" for a printer in LAN-only mode, \"cloud\" for one in cloud mode (the host then asks\n"
                       "the user to switch it to LAN only).");

    py::class_<PrintParams>(printer_agent_module, "PrintParams",
                            "A print or send job, passed to the PrinterAgentBase start_* methods. A send job sets\n"
                            "fewer fields than a print job; the print options hold no meaningful value there.")
        .def(py::init<>())
        .def_readwrite("dev_id", &PrintParams::dev_id, "Device id of the target printer.")
        .def_readwrite("task_name", &PrintParams::task_name, "Task name. The host leaves it empty.")
        .def_readwrite("project_name", &PrintParams::project_name,
                       "Job name for the printer: the project or model name for a print, \"<project>.gcode.3mf\"\n"
                       "for a send, and \"verify_job\" for the connection check (see start_send_gcode_to_sdcard()).")
        .def_readwrite("preset_name", &PrintParams::preset_name,
                       "Name of the print profile for the job record, or \"<project>_plate_<n>\" when none is known.")
        .def_readwrite("filename", &PrintParams::filename,
                       "Local path of the file to send: a .3mf holding the sliced plate's G-code, or a small\n"
                       "temporary file for the connection check.")
        .def_readwrite("config_filename", &PrintParams::config_filename,
                       "Local path of a .3mf holding only the project's configuration.")
        .def_readwrite("plate_index", &PrintParams::plate_index,
                       "1-based number of the plate to print, whose G-code is inside filename.")
        .def_readwrite("ftp_folder", &PrintParams::ftp_folder,
                       "For agents opting into supports_upload_directories(), the relative directory from the user's job name;\n"
                       "empty means the storage root. Otherwise, the printer model's configured folder, if any.")
        .def_readwrite("ftp_file", &PrintParams::ftp_file, "The host leaves it empty.")
        .def_readwrite("ftp_file_md5", &PrintParams::ftp_file_md5, "The host leaves it empty.")
        .def_readwrite("nozzle_mapping", &PrintParams::nozzle_mapping,
                       "JSON nozzle mapping for printers with several nozzles; empty otherwise.")
        .def_readwrite("ams_mapping", &PrintParams::ams_mapping,
                       "JSON array with one entry per project filament: the printer tray index it prints from, or -1\n"
                       "when it has none or uses an external spool.")
        .def_readwrite("ams_mapping2", &PrintParams::ams_mapping2,
                       "JSON array with one {\"ams_id\": int, \"slot_id\": int} object per project filament; both are\n"
                       "255 when the filament is not mapped.")
        .def_readwrite("ams_mapping_info", &PrintParams::ams_mapping_info,
                       "JSON array with one object per project filament, holding ams (tray index or -1),\n"
                       "sourceColor, targetColor, filamentId, filamentType and nozzleId.")
        .def_readwrite("nozzles_info", &PrintParams::nozzles_info,
                       "JSON array describing the printer's nozzles; filled only for two-nozzle printers.")
        .def_readwrite("connection_type", &PrintParams::connection_type,
                       "\"lan\" for a printer in LAN-only mode, \"cloud\" otherwise.")
        .def_readwrite("comments", &PrintParams::comments,
                       "Note the host sets on the cloud print path saying why a LAN send was not used or failed,\n"
                       "e.g. \"no_ip\", \"low_version\", \"no_sdcard\", \"no_password\", \"upload_failed\" or\n"
                       "\"failed(<code>)\".")
        .def_readwrite("origin_profile_id", &PrintParams::origin_profile_id,
                       "Designer profile id from the project's 3MF metadata, or 0.")
        .def_readwrite("stl_design_id", &PrintParams::stl_design_id,
                       "Online model library design id of the project's model, or 0.")
        .def_readwrite("origin_model_id", &PrintParams::origin_model_id,
                       "Designer model id from the project's 3MF metadata, or empty.")
        .def_readwrite("print_type", &PrintParams::print_type,
                       "\"from_normal\" for a sliced project, \"from_sdcard_view\" for a file already on the\n"
                       "printer's storage.")
        .def_readwrite("dst_file", &PrintParams::dst_file,
                       "Path of the file on the printer's storage when print_type is \"from_sdcard_view\".")
        .def_readwrite("dev_name", &PrintParams::dev_name,
                       "Printer display name. Set only for jobs sent to several printers at once.")
        .def_readwrite("dev_ip", &PrintParams::dev_ip, "IP address of the printer.")
        .def_readwrite("use_ssl_for_ftp", &PrintParams::use_ssl_for_ftp, "Whether the file upload should use TLS.")
        .def_readwrite("use_ssl_for_mqtt", &PrintParams::use_ssl_for_mqtt,
                       "Whether the printer's LAN message connection should use TLS.")
        .def_readwrite("username", &PrintParams::username,
                       "LAN user name. The host takes it from the agent's default LAN user name, which is empty for a\n"
                       "plugin agent.")
        .def_readwrite("password", &PrintParams::password, "The access code stored for the printer.")
        .def_readwrite("task_bed_leveling", &PrintParams::task_bed_leveling, "Level the bed before printing.")
        .def_readwrite("task_flow_cali", &PrintParams::task_flow_cali, "Run flow dynamics calibration before printing.")
        .def_readwrite("task_vibration_cali", &PrintParams::task_vibration_cali,
                       "Run vibration compensation calibration before printing.")
        .def_readwrite("task_layer_inspect", &PrintParams::task_layer_inspect, "Inspect the first layer.")
        .def_readwrite("task_record_timelapse", &PrintParams::task_record_timelapse, "Record a timelapse.")
        .def_readwrite("task_use_ams", &PrintParams::task_use_ams,
                       "Feed filament from the AMS rather than an external spool.")
        .def_readwrite("task_bed_type", &PrintParams::task_bed_type,
                       "Plate type: \"cool_plate\", \"textured_cool_plate\", \"eng_plate\", \"hot_plate\",\n"
                       "\"textured_plate\", \"supertack_plate\" or \"unknown\".")
        .def_readwrite("extra_options", &PrintParams::extra_options, "The host leaves it empty.")
        .def_readwrite("auto_bed_leveling", &PrintParams::auto_bed_leveling,
                       "Bed leveling choice: 0 off, 1 on, 2 auto.")
        .def_readwrite("auto_flow_cali", &PrintParams::auto_flow_cali,
                       "Flow dynamics calibration choice: 0 off, 1 on, 2 auto.")
        .def_readwrite("auto_offset_cali", &PrintParams::auto_offset_cali,
                       "Nozzle offset calibration choice: 0 off, 1 on, 2 auto.")
        .def_readwrite("task_ext_change_assist", &PrintParams::task_ext_change_assist,
                       "The user changes the external spool by hand for a multi-color print.")
        .def_readwrite("try_emmc_print", &PrintParams::try_emmc_print,
                       "Send the job to the printer's internal (eMMC) storage rather than its SD card.");

    py::class_<PrinterConnectionParams>(printer_agent_module, "PrinterConnectionParams",
                                        "Where and how to reach a LAN printer; passed to\n"
                                        "PrinterAgentBase.connect_printer().")
        .def(py::init<>())
        .def_readwrite("dev_id", &PrinterConnectionParams::dev_id, "The printer's device id.")
        .def_readwrite("host", &PrinterConnectionParams::host,
                       "Host name or IP address, without the http:// or https:// prefix.")
        .def_readwrite("port", &PrinterConnectionParams::port,
                       "Port as a string, from the printer address or the preset's printhost_port; empty when unset.")
        .def_readwrite("username", &PrinterConnectionParams::username,
                       "LAN user name: the agent's default LAN user name, which is empty for a plugin agent.")
        .def_readwrite("password", &PrinterConnectionParams::password,
                       "The access code or API key stored for the printer.")
        .def_readwrite("use_ssl", &PrinterConnectionParams::use_ssl, "True when the printer address starts with https.")
        .def_readwrite("ca_file", &PrinterConnectionParams::ca_file,
                       "Path of a CA certificate file from the preset's printhost_cafile, or empty.");

    py::class_<PrinterAgentPluginCapability, PluginCapabilityInterface, PyPrinterAgentPluginCapabilityTrampoline, std::shared_ptr<PrinterAgentPluginCapability>>(
        printer_agent_module, "PrinterAgentBase",
        "Base for a printer agent capability: the protocol OrcaSlicer uses to find printers, connect to them,\n"
        "send them commands and start print jobs. A printer preset picks its agent by get_agent_info().id.\n"
        "\n"
        "Methods marked Required must be overridden: without one the host logs an error and gets the failure\n"
        "value. Methods returning an int return 0 on success and a negative error code on failure. A command\n"
        "the agent cannot translate returns -7010, one this printer lacks returns -7020, and the host shows a\n"
        "dialog for both. An exception raised by any method is logged and the host gets -1, or False, \"\" or\n"
        "the default value for other return types. The files_* hooks map FileNotFoundError to -14, TimeoutError to\n"
        "-17, NotImplementedError to -7010, ConnectionError to -6020 and InterruptedError/CancelledError to -18;\n"
        "other exceptions and audited permission denials get -1, and malformed returns get -19. In the\n"
        "command_* methods, sequence_id is the command id the host tracks and lan_mode is True for a printer\n"
        "in LAN-only mode.\n"
        "\n"
        "The agent reports back through callables the host hands over with these methods, which the plugin\n"
        "also implements by name, storing the callable (None clears it) and returning 0:\n"
        "set_on_local_connect_fn(fn) with fn(status, dev_id, msg), status 0 connected, 1 failed, 2 lost;\n"
        "set_on_local_message_fn(fn) and set_on_message_fn(fn) with fn(dev_id, json_msg) for messages from\n"
        "LAN and cloud printers; set_on_user_message_fn(fn) with fn(dev_id, json_msg);\n"
        "set_on_printer_connected_fn(fn) with fn(dev_id); set_on_subscribe_failure_fn(fn) with fn(dev_id);\n"
        "set_on_ssdp_msg_fn(fn) with fn(device_json) for discovered printers (see start_discovery());\n"
        "set_queue_on_main_fn(fn) with fn(callable), which runs callable on the UI thread; and\n"
        "set_server_callback(fn) with fn(url, http_status).")
        .def(py::init<>())
        .def("get_type", &PrinterAgentPluginCapability::get_type, "Return PluginType.PrinterConnection.")
        .def("get_agent_info", &PrinterAgentPluginCapability::get_agent_info,
             "Required. Return the AgentInfo identifying this agent. The host reads it when it registers the\n"
             "capability and whenever it checks which agent is active, so return the same values every time.")
        .def("initialize_error_lookup", &PrinterAgentPluginCapability::initialize_error_lookup, py::arg("dev_id"),
             py::arg("model_id"), py::arg("locale"), py::arg("allow_network"),
             "Optional. Load or refresh this device's error data before lookup_error() is called. The host\n"
             "calls it for the device's owning agent. allow_network is False when stealth mode or the\n"
             "networking-disabled policy forbids downloads; local caches and bundled data still apply.")
        .def("lookup_error", &PrinterAgentPluginCapability::lookup_error, py::arg("query"),
             "Optional. Return a PrinterErrorInfo for query, or None when this agent has no entry. The host\n"
             "then tries the advertised model's vendor folder and the Orca fallback. A returned message that\n"
             "is an empty string is a deliberate suppression: the host does not fall back and does not show\n"
             "the empty text as unknown. Use code for the normalised key and raw_code for the exact OPCP\n"
             "HMS key when they differ.")
        .def("supports_feature", &PrinterAgentPluginCapability::supports_feature, py::arg("dev_id"), py::arg("feature"),
             "Optional. Return True when this agent supports the per-printer feature named feature for dev_id.\n"
             "The feature \"printer_files\" does not select a file route: the Storage tab attaches this agent's\n"
             "IPrinterFileOperations implementation directly, and files_list() and the other files_* hooks provide\n"
             "the typed operations. The feature enables print-history and timelapse-space storage actions in\n"
             "storage_actions(). The host may call this on the GUI thread whenever the Storage tab refreshes, so\n"
             "it must be fast and answer from memory without network I/O, blocking or locks. The default returns False.")
        .def("files_list",
             [](const PrinterAgentPluginCapability&, const std::string&, PrinterFileRoot, const std::string&, std::size_t) {
                 return py::make_tuple(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, py::list(), false);
             },
             py::arg("dev_id"), py::arg("root"), py::arg("path"), py::arg("offset"),
             "Optional. List one directory page of root at path (empty for the root), starting at offset, newest first.\n"
             "Return (result, entries, truncated): result is 0 on success or a negative error code; entries is a\n"
             "list of PrinterFileEntry whose paths belong to path; truncated is True when entries after this page\n"
             "were left out. The default returns (-7010, [], False).")
        .def("files_thumbnail",
             [](const PrinterAgentPluginCapability&, const std::string&, PrinterFileRoot, const std::string&) {
                 return py::make_tuple(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, py::bytes());
             },
             py::arg("dev_id"), py::arg("root"), py::arg("path"),
             "Optional. Return (result, image) for the picture of the file at path in root: image is bytes, empty when\n"
             "the file has no picture. result is 0 on success or a negative error code. The default returns\n"
             "(-7010, b\"\").")
        .def("files_read",
             [](const PrinterAgentPluginCapability&, const std::string&, PrinterFileRoot, const std::string&, std::uint64_t,
                std::uint64_t) {
                 return py::make_tuple(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, py::bytes());
             },
             py::arg("dev_id"), py::arg("root"), py::arg("path"), py::arg("offset"), py::arg("length"),
             "Optional. Synchronously read the next range of the file at path in root, from offset for at most length\n"
             "bytes, and return (result, bytes). The host calls this repeatedly with ranges of at most 2 MiB until\n"
             "the whole file is read; a successful range must not be empty before the end of the file and must not\n"
             "exceed length. For a listed size of 0 the host requests 1 byte to detect a file that grew after\n"
             "listing and rejects a nonempty reply as a stale listing; growth beyond a nonzero listed size is the\n"
             "plugin's responsibility to detect. The default returns (-7010, b\"\").")
        .def("files_delete",
             [](const PrinterAgentPluginCapability&, const std::string&, PrinterFileRoot, const std::string&) {
                 return static_cast<int>(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
             },
             py::arg("dev_id"), py::arg("root"), py::arg("path"),
             "Optional. Delete the file at path in root. Return 0 on success or a negative error code. The default\n"
             "returns -7010.")
        .def("files_metadata",
             [](const PrinterAgentPluginCapability&, const std::string&, const std::string&) {
                 return py::make_tuple(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, py::none());
             },
             py::arg("dev_id"), py::arg("path"),
             "Optional. Return (result, metadata) for the G-code or project file at path, where metadata is a\n"
             "PrinterFileMetadata or None on failure. The default returns (-7010, None).")
        .def("files_read_project",
             [](const PrinterAgentPluginCapability&, const std::string&, const std::string&) {
                 return py::make_tuple(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, py::bytes());
             },
             py::arg("dev_id"), py::arg("rel_path"),
             "Optional. Return (result, bytes) of the file rel_path inside the project the printer's running job was\n"
             "started from. result is 0 on success or a negative error code. The default returns (-7010, b\"\").")
        .def("files_move",
             [](const PrinterAgentPluginCapability&, const std::string&, const std::string&, const std::string&) {
                 return unsupported_change();
             },
             py::arg("dev_id"), py::arg("path"), py::arg("to"),
             "Optional. Move or rename path to to inside the gcodes root. Return a PrinterFileChange; answered says\n"
             "whether the printer replied and result is 0 on success or a negative code. The default returns\n"
             "PrinterFileChange(False, -7010).")
        .def("files_mkdir",
             [](const PrinterAgentPluginCapability&, const std::string&, const std::string&) {
                 return unsupported_change();
             },
             py::arg("dev_id"), py::arg("path"),
             "Optional. Create the folder path inside the gcodes root. Return a PrinterFileChange. The default\n"
             "returns PrinterFileChange(False, -7010).")
        .def("files_rmdir",
             [](const PrinterAgentPluginCapability&, const std::string&, const std::string&) {
                 return unsupported_change();
             },
             py::arg("dev_id"), py::arg("path"),
             "Optional. Remove the empty folder path inside the gcodes root. Return a PrinterFileChange. The default\n"
             "returns PrinterFileChange(False, -7010).")
        .def("connect_printer", &PrinterAgentPluginCapability::connect_printer, py::arg("params"),
             "Required. Called to connect to a LAN printer described by params, a PrinterConnectionParams. Start\n"
             "connecting, in the background if it takes time, and report the outcome through the\n"
             "set_on_local_connect_fn() callable. Return 0 when the attempt started, a negative code otherwise.")
        .def("disconnect_printer", &PrinterAgentPluginCapability::disconnect_printer,
             "Required. Close the connection connect_printer() opened. Called when the user switches printers or\n"
             "agents and when OrcaSlicer closes, which waits at most 3 seconds for it. Return 0 on success.")
        .def("send_message", &PrinterAgentPluginCapability::send_message, py::arg("dev_id"), py::arg("json_str"),
             py::arg("qos"), py::arg("flag"),
             "Required. Send a command to a printer that is not in LAN-only mode, through the cloud.\n"
             "json_str is a Bambu-style JSON command such as\n"
             "{\"print\": {\"command\": \"gcode_line\", \"param\": \"G28\\n\", \"sequence_id\": \"1\"}};\n"
             "qos is the MQTT QoS level, 0 or 1; the host always passes flag=0. Return 0 when sent.")
        .def("send_message_to_printer", &PrinterAgentPluginCapability::send_message_to_printer, py::arg("dev_id"),
             py::arg("json_str"), py::arg("qos"), py::arg("flag"),
             "Required. Send a command straight to a printer in LAN-only mode. The arguments and return value\n"
             "are those of send_message().")
        .def("command_ams_refresh_rfid", &PrinterAgentPluginCapability::command_ams_refresh_rfid, py::arg("dev_id"),
             py::arg("ams_id"), py::arg("slot_id"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Ask the printer to re-read the RFID tag of slot slot_id in AMS unit ams_id. When ams_id is -1,\n"
             "slot_id is a tray index counted across all units (unit * 4 + slot). The default returns -7010.")
        .def("command_ams_calibrate", &PrinterAgentPluginCapability::command_ams_calibrate, py::arg("dev_id"),
             py::arg("ams_id"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Ask the printer to calibrate AMS unit ams_id. The default returns -7010.")
        .def("command_ams_select_tray", &PrinterAgentPluginCapability::command_ams_select_tray, py::arg("dev_id"),
             py::arg("tray_id"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Ask the printer to load filament from a tray; tray_id is the tray index counted across all AMS units\n"
             "(unit * 4 + slot), as a string. The default returns -7010.")
        .def("command_start_camera", &PrinterAgentPluginCapability::command_start_camera, py::arg("dev_id"),
             "Ask the printer to start its camera. The default returns -7010.")
        .def("command_xyz_abs", &PrinterAgentPluginCapability::command_xyz_abs, py::arg("dev_id"),
             py::arg("sequence_id"), py::arg("lan_mode"),
             "Switch the printer to absolute positioning. The default sends G90 as a gcode_line command through\n"
             "send_message_to_printer() when lan_mode is True, send_message() otherwise.")
        .def("command_auto_leveling", &PrinterAgentPluginCapability::command_auto_leveling, py::arg("dev_id"),
             py::arg("sequence_id"), py::arg("lan_mode"),
             "Level the bed. The default sends G29 as a gcode_line command, as command_xyz_abs() does.")
        .def("command_go_home", &PrinterAgentPluginCapability::command_go_home, py::arg("dev_id"),
             py::arg("is_printing"), py::arg("supports_mqtt_homing"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Home the axes. is_printing is True while the printer prints. The default sends the\n"
             "back_to_center command when supports_mqtt_homing is True, otherwise G28 (G28 X while printing).")
        .def("command_set_bed", &PrinterAgentPluginCapability::command_set_bed, py::arg("dev_id"), py::arg("temp"),
             py::arg("supports_mqtt_bed_ctrl"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Set the bed temperature to temp, in degrees Celsius. The default sends the set_bed_temp command when\n"
             "supports_mqtt_bed_ctrl is True, otherwise M140.")
        .def("command_set_nozzle", &PrinterAgentPluginCapability::command_set_nozzle, py::arg("dev_id"),
             py::arg("temp"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Set the nozzle temperature to temp, in degrees Celsius. The default sends M104.")
        .def("command_axis_control", &PrinterAgentPluginCapability::command_axis_control, py::arg("dev_id"),
             py::arg("axis"), py::arg("unit"), py::arg("input_val"), py::arg("speed"), py::arg("is_core_xy"),
             py::arg("supports_mqtt_axis_control"), py::arg("sequence_id"), py::arg("lan_mode"),
             "Jog one axis. axis is \"X\", \"Y\", \"Z\" or \"E\"; the move is input_val * unit millimeters,\n"
             "negative to go back; speed is the feed rate in mm/min; is_core_xy says whether the printer is\n"
             "CoreXY. The default sends a relative G1 move (G0 after M83 for E), inverting Y moves when\n"
             "is_core_xy is False, and returns -1 for any other axis.")
        .def("start_discovery", &PrinterAgentPluginCapability::start_discovery, py::arg("start"), py::arg("sending"),
             "Required. Called with start=True when OrcaSlicer starts looking for printers and start=False when\n"
             "it stops; the host always passes sending=False. Report each printer found by calling the\n"
             "set_on_ssdp_msg_fn() callable with a JSON string holding dev_id, dev_name, dev_ip, dev_type,\n"
             "dev_signal, connect_type and bind_state, plus optional sec_link, ssdp_version and connection_name.\n"
             "Return True on success.")
        .def("discovers_on_lan", &PrinterAgentPluginCapability::discovers_on_lan,
             "Optional. Return True when start_discovery() scans the network for printers, so the host\n"
             "runs it in the background once the plugin is loaded, also while this agent is not the\n"
             "selected one, unless the user turned it off in Preferences. The default is False: discovery\n"
             "then runs only while this agent is selected.")
        .def("bind_detect", &PrinterAgentPluginCapability::bind_detect, py::arg("dev_ip"), py::arg("sec_link"),
             py::arg("detect"),
             "Required. Called when the user adds a printer by IP address dev_ip; the host passes\n"
             "sec_link=\"secure\". Set the fields of detect, a DetectResult the host reads afterwards, in place.\n"
             "Return 0 on success; on failure -1 tells the user the connection failed and -2 that the login\n"
             "request could not be sent.")
        .def("get_user_selected_machine", &PrinterAgentPluginCapability::get_user_selected_machine,
             "Required. Return the device id last stored by set_user_selected_machine(), or \"\".")
        .def("set_user_selected_machine", &PrinterAgentPluginCapability::set_user_selected_machine, py::arg("dev_id"),
             "Required. Called with the device id of the printer the user selects, or \"\" to clear the\n"
             "selection. Store it for get_user_selected_machine() and return 0.")
        .def("start_send_gcode_to_sdcard", &PrinterAgentPluginCapability::start_send_gcode_to_sdcard,
             py::arg("params"), py::arg("update_fn"), py::arg("cancel_fn"), py::arg("wait_fn"),
             "Required. Upload params.filename to the printer's storage without starting it. Before a LAN\n"
             "print or send, the host also calls it as a connection check, with project_name \"verify_job\", a\n"
             "small temporary file and None for all three callables; return 0 when that upload works. See\n"
             "start_print() for the callables and the return value.")
        .def("start_local_print", &PrinterAgentPluginCapability::start_local_print, py::arg("params"),
             py::arg("update_fn"), py::arg("cancel_fn"),
             "Required. Upload the job to a printer in LAN-only mode and start it. params is a PrintParams; see\n"
             "start_print() for the callables and the return value.")
        .def("tool_display_order", &PrinterAgentPluginCapability::tool_display_order,
             py::arg("dev_id"), py::arg("tool_count"),
             "Device tool IDs in display order, or an empty list when unknown.")
        .def("supports_upload_directories", &PrinterAgentPluginCapability::supports_upload_directories,
             "Optional. Return True to accept the user-selected directory in PrintParams.ftp_folder for print and send.\n"
             "The directory is relative to the storage root; empty means the root. Default: False.")
        .def("get_filament_sync_mode", &PrinterAgentPluginCapability::get_filament_sync_mode,
             "Return the FilamentSyncMode saying how the host gets the printer's filament data. The default is\n"
             "FilamentSyncMode.None_.")
        .def("get_camera_stream_mode", &PrinterAgentPluginCapability::get_camera_stream_mode,
             "Return the CameraStreamMode saying how the host shows the printer's camera. The default is\n"
             "CameraStreamMode.None_.")
        .def("fetch_filament_info", &PrinterAgentPluginCapability::fetch_filament_info, py::arg("dev_id"),
             py::arg("sync_mode"),
             "Called when get_filament_sync_mode() is Pull, before the host reads the printer's filament slots;\n"
             "sync_mode is FilamentSyncMode.Pull. Refresh the data and return True, or False when none is\n"
             "available. The default returns False.")
        .def("get_camera_url", &PrinterAgentPluginCapability::get_camera_url,
             "Return the camera URL of the connected printer, played as get_camera_stream_mode() says. The\n"
             "default returns \"\".")
        .def("get_printer_web_url", &PrinterAgentPluginCapability::get_printer_web_url, py::arg("dev_id"),
             "Return the web interface URL of the printer with device id dev_id, such as \"http://192.168.0.2\",\n"
             "or \"\" when no web interface is available. The default returns \"\".")
        .def("get_printer_admin_url", &PrinterAgentPluginCapability::get_printer_admin_url, py::arg("dev_id"),
             "Return the administration page URL of the printer with device id dev_id, or \"\" when no\n"
             "administration page is available. The default returns \"\".")
        .def("check_cert", &PrinterAgentPluginCapability::check_cert,
             "Return 0 when the user's certificate for the printer is valid. The host does not call it.")
        .def("install_device_cert", &PrinterAgentPluginCapability::install_device_cert, py::arg("dev_id"),
             py::arg("lan_only"),
             "Called for the selected printer after it connects and again periodically, to install or refresh\n"
             "its certificate for TLS; lan_only is True for a printer in LAN-only mode. Returns nothing. The\n"
             "default does nothing.")
        .def("ping_bind", &PrinterAgentPluginCapability::ping_bind, py::arg("ping_code"),
             "Required. Called with the PIN code the user typed to bind a printer to the signed-in account.\n"
             "Return 0 when it is accepted, a negative value otherwise.")
        .def("bind", &PrinterAgentPluginCapability::bind, py::arg("dev_ip"), py::arg("dev_id"), py::arg("dev_model"),
             py::arg("sec_link"), py::arg("timezone"), py::arg("improved"), py::arg("update_fn"),
             "Required. Bind the printer to the signed-in account. dev_model is the model name shown to the\n"
             "user, sec_link the value the printer announced at discovery, timezone the local offset such as\n"
             "\"UTC+08:00\", and improved whether the user joined the user experience improvement program.\n"
             "Report progress by calling update_fn(stage, code, msg), stage 0 to 5 from connecting to\n"
             "finished, code 0 or a negative error code. Return 0 on success.")
        .def("unbind", &PrinterAgentPluginCapability::unbind, py::arg("dev_id"),
             "Required. Remove the printer from the signed-in account. Return 0 on success.")
        .def("start_print", &PrinterAgentPluginCapability::start_print, py::arg("params"), py::arg("update_fn"),
             py::arg("cancel_fn"), py::arg("wait_fn"),
             "Required. Start a print through the cloud, for a printer that is not in LAN-only mode. params is a\n"
             "PrintParams. Report progress by calling update_fn(stage, code, msg): stage 0 create, 1 upload,\n"
             "2 waiting, 3 sending, 4 record, 5 wait for printer, 6 finished, 7 error; code is a percentage\n"
             "during upload and record, or a negative error code. cancel_fn() returns True once the user\n"
             "cancelled; return -18 then. wait_fn(stage, job_info_json) waits until the printer has taken the\n"
             "job and returns True. Any callable may be None. Return 0 on success or a negative error code,\n"
             "e.g. -14 file not found, -4020 LAN upload failed, -5010 upload to storage failed.")
        .def("start_local_print_with_record", &PrinterAgentPluginCapability::start_local_print_with_record,
             py::arg("params"), py::arg("update_fn"), py::arg("cancel_fn"), py::arg("wait_fn"),
             "Required. Upload the job over the LAN to a printer that is not in LAN-only mode and start it, also\n"
             "recording it with the cloud. After a negative result the host normally falls back to start_print().\n"
             "See start_print() for the arguments and the return value.")
        .def("start_sdcard_print", &PrinterAgentPluginCapability::start_sdcard_print, py::arg("params"),
             py::arg("update_fn"), py::arg("cancel_fn"),
             "Required. Print a file already on the printer's storage, named by params.dst_file. See\n"
             "start_print() for the callables and the return value.");
}

} // namespace Slic3r
