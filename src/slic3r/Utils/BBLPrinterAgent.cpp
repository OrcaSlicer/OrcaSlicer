#include "BBLPrinterAgent.hpp"
#include "BBLPrinterFileSession.hpp"
#include "BBLPrinterTransport.hpp"
#include "BBLPrinterUploadSession.hpp"
#include "BBLNetworkPlugin.hpp"
#include "IPrinterAgent.hpp"
#include "IPrinterFileOperations.hpp"
#include "IPrinterUploadSession.hpp"
#include "NetworkAgentFactory.hpp"
#include "OPCPCommands.hpp"
#include "FileTransferUtils.hpp"
#include "PrinterAgentErrors.hpp"
#include "PrinterCommLogger.hpp"
#include "PrinterTransport.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/BambuFilamentIds.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevUtil.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <thread>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/file_status.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>
#include <boost/nowide/fstream.hpp>
#include <exception>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/pemerr.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <ctime>
#include <optional>
#include <ostream>
#include <set>
#include <slic3r/GUI/DeviceManager.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <wx/app.h>
#include <wx/thread.h>
using json = nlohmann::json;

#include <type_traits>
#include <unordered_map>
#include <memory>

namespace Slic3r { class ICloudServiceAgent; }

namespace Slic3r {

namespace {

// Keys whose string value is a filament id. "cate" and "fila_id" are the H2C nozzle rack's: the
// auto nozzle mapping request and the rack status in the push message.
constexpr std::array<std::string_view, 5> filament_id_keys{"tray_info_idx", "filament_id", "filamentId", "cate", "fila_id"};

bool mentions_filament_id_key(std::string_view text)
{
    return std::any_of(filament_id_keys.begin(), filament_id_keys.end(),
                       [text](std::string_view key) { return text.find(key) != std::string_view::npos; });
}

// Rewrites every string under a filament id key, at any depth, in place. Returns whether an id changed.
bool rewrite_filament_ids(json& j, const std::unordered_map<std::string, std::string>& map)
{
    bool changed = false;
    if (j.is_object()) {
        for (auto& [key, value] : j.items()) {
            if (value.is_string() && std::find(filament_id_keys.begin(), filament_id_keys.end(), key) != filament_id_keys.end()) {
                auto it = map.find(value.get_ref<const std::string&>());
                if (it != map.end() && it->second != value.get_ref<const std::string&>()) {
                    value = it->second;
                    changed = true;
                }
            } else if (rewrite_filament_ids(value, map))
                changed = true;
        }
    } else if (j.is_array())
        for (auto& element : j)
            if (rewrite_filament_ids(element, map))
                changed = true;
    return changed;
}

// Text that does not parse as JSON, or that mentions none of the id keys, comes back byte-identical.
std::string rewrite_filament_ids(std::string text, const std::unordered_map<std::string, std::string>& map)
{
    if (map.empty() || !mentions_filament_id_key(text))
        return text;                                        // nothing to map, skip the parse (moved, not copied)
    json j = json::parse(text, nullptr, false);
    if (j.is_discarded())
        return text;                                        // not JSON: forward as received
    return rewrite_filament_ids(j, map) ? j.dump() : text;
}

constexpr std::array<std::string_view, 7> outgoing_print_commands{
    "ams_change_filament", "ams_filament_setting", "extrusion_cali", "extrusion_cali_set", "extrusion_cali_sel",
    "flowrate_cali",       "set_airflow"};

bool mentions_outgoing_print_command(std::string_view text)
{
    return std::any_of(outgoing_print_commands.begin(), outgoing_print_commands.end(),
                       [text](std::string_view command) { return text.find(command) != std::string_view::npos; });
}

// Retypes a plug-in entry point for an older plug-in generation. The detour through the
// generic function pointer marks the signature change as deliberate, which a direct cast
// between two signatures does not.
template <typename To, typename From>
To as_abi(From fn)
{
    static_assert(std::is_function_v<std::remove_pointer_t<From>>, "as_abi retypes a function pointer");
    return reinterpret_cast<To>(reinterpret_cast<void (*)()>(fn));
}

// The certificates in pem, re-encoded, when there is at least one and every one is a CA; else "".
// Only what OpenSSL parsed ends up in printer.cer, never the rest of the file.
std::string ca_certificates_pem(const std::string& pem)
{
    std::unique_ptr<BIO, decltype(&BIO_free)> in(BIO_new_mem_buf(pem.data(), int(pem.size())), &BIO_free);
    std::unique_ptr<BIO, decltype(&BIO_free)> out(BIO_new(BIO_s_mem()), &BIO_free);
    if (!in || !out)
        return {};

    ERR_clear_error();
    int  count = 0;
    bool ok    = true;
    // Never prompt for a passphrase: an encrypted block counts as broken.
    pem_password_cb* const no_passphrase = [](char*, int, int, void*) { return 0; };
    while (X509* cert = PEM_read_bio_X509(in.get(), nullptr, no_passphrase, nullptr)) {
        ok = ok && X509_check_ca(cert) >= 1 && PEM_write_bio_X509(out.get(), cert) == 1;
        X509_free(cert);
        ++count;
    }
    // Reading ends with "no start line" at the end of the input; any other error is a broken certificate.
    const unsigned long err = ERR_peek_last_error();
    ok = ok && count > 0 && ERR_GET_LIB(err) == ERR_LIB_PEM && ERR_GET_REASON(err) == PEM_R_NO_START_LINE;
    ERR_clear_error();
    if (!ok)
        return {};

    char*      data = nullptr;
    const long size = BIO_get_mem_data(out.get(), &data);
    return std::string(data, size_t(size));
}

// Replaces path in one step and only when its content changes: the plug-in may read it at any time.
void replace_file(const boost::filesystem::path& path, const std::string& content)
{
    if (boost::filesystem::exists(path)) {
        std::string current;
        load_string_file(path, current);
        if (current == content)
            return;
    }
    const boost::filesystem::path tmp = path.string() + ".tmp";
    save_string_file(tmp, content);
    if (const std::error_code ec = rename_file(tmp.string(), path.string()))
        throw std::system_error(ec, "Cannot replace " + path.string());
}

#ifdef ORCA_PRINTER_COMM_LOG
// Capture of the calls this agent makes into the Bambu network plugin. The plugin is closed and
// builds the actual traffic itself, so each call's arguments, result and progress callbacks are
// all this side can see of that exchange. Sends are recorded as the plugin receives them, after
// this agent's filament-id translation.
void comm_mqtt_send(const char* transport, const std::string& dev_id, const std::string& json_str, int qos, int rc)
{
    const json payload = json::parse(json_str, nullptr, false);
    if (payload.is_discarded()) {
        PrinterCommLogger::instance().log_event("mqtt", "send_unparsed",
                                                {{"transport", transport},
                                                 {"dev_id", dev_id},
                                                 {"qos", qos},
                                                 {"rc", rc},
                                                 {"raw", PrinterCommLogger::body_for_log(json_str, 4096)}});
        return;
    }
    PrinterCommLogger::instance().log_mqtt("send", transport, dev_id, payload, qos, rc);
}

void comm_call(const std::string& name, json args, int rc)
{
    args["rc"] = rc;
    PrinterCommLogger::instance().log_event("agent", name, args);
}

// Every stage tick of a print job or bind, as the plugin reports it.
OnUpdateStatusFn comm_wrap(const char* entry, const std::string& dev_id, OnUpdateStatusFn fn)
{
    return [entry, dev_id, fn](int stage, int code, std::string info) {
        PrinterCommLogger::instance().log_event("printjob", "stage",
                                                {{"entry", entry}, {"dev_id", dev_id}, {"stage", stage}, {"code", code}, {"info", info}});
        if (fn)
            fn(stage, code, info);
    };
}

// The plugin's job progress, which it reports as a JSON blob.
OnWaitFn comm_wrap(const char* entry, const std::string& dev_id, OnWaitFn fn)
{
    return [entry, dev_id, fn](int status, std::string job_info) -> bool {
        const json parsed = json::parse(job_info, nullptr, false);
        PrinterCommLogger::instance().log_event("printjob", "wait",
                                                {{"entry", entry},
                                                 {"dev_id", dev_id},
                                                 {"status", status},
                                                 {"job_info", parsed.is_discarded() ? json(job_info) : parsed}});
        return fn ? fn(status, job_info) : false;
    };
}

// Records a print job's params and routes its progress callbacks through the capture. Returns
// the device id, since the dispatch moves out of `params`.
std::string comm_print_job(const char* entry, const PrintParams& p, OnUpdateStatusFn& update_fn, OnWaitFn* wait_fn = nullptr)
{
    PrinterCommLogger::instance().log_event("printjob", entry,
                                            {{"dev_id", p.dev_id},
                                             {"dev_name", p.dev_name},
                                             {"dev_ip", p.dev_ip},
                                             {"task_name", p.task_name},
                                             {"project_name", p.project_name},
                                             {"preset_name", p.preset_name},
                                             {"filename", p.filename},
                                             {"config_filename", p.config_filename},
                                             {"plate_index", p.plate_index},
                                             {"ftp_folder", p.ftp_folder},
                                             {"ftp_file", p.ftp_file},
                                             {"ftp_file_md5", p.ftp_file_md5},
                                             {"nozzle_mapping", p.nozzle_mapping},
                                             {"ams_mapping", p.ams_mapping},
                                             {"ams_mapping2", p.ams_mapping2},
                                             {"ams_mapping_info", p.ams_mapping_info},
                                             {"nozzles_info", p.nozzles_info},
                                             {"connection_type", p.connection_type},
                                             {"comments", p.comments},
                                             {"origin_profile_id", p.origin_profile_id},
                                             {"stl_design_id", p.stl_design_id},
                                             {"origin_model_id", p.origin_model_id},
                                             {"print_type", p.print_type},
                                             {"dst_file", p.dst_file},
                                             {"use_ssl_for_ftp", p.use_ssl_for_ftp},
                                             {"use_ssl_for_mqtt", p.use_ssl_for_mqtt},
                                             {"username", p.username},
                                             {"password", p.password}, // redacted by the logger
                                             {"task_bed_leveling", p.task_bed_leveling},
                                             {"task_flow_cali", p.task_flow_cali},
                                             {"task_vibration_cali", p.task_vibration_cali},
                                             {"task_layer_inspect", p.task_layer_inspect},
                                             {"task_record_timelapse", p.task_record_timelapse},
                                             {"task_timelapse_use_internal", p.task_timelapse_use_internal},
                                             {"task_use_ams", p.task_use_ams},
                                             {"task_bed_type", p.task_bed_type},
                                             {"extra_options", p.extra_options},
                                             {"auto_bed_leveling", p.auto_bed_leveling},
                                             {"auto_flow_cali", p.auto_flow_cali},
                                             {"auto_offset_cali", p.auto_offset_cali},
                                             {"extruder_cali_manual_mode", p.extruder_cali_manual_mode},
                                             {"task_ext_change_assist", p.task_ext_change_assist},
                                             {"try_emmc_print", p.try_emmc_print},
                                             {"svc_context", p.svc_context},
                                             {"slicer_uid", p.slicer_uid}});
    update_fn = comm_wrap(entry, p.dev_id, update_fn);
    if (wait_fn)
        *wait_fn = comm_wrap(entry, p.dev_id, *wait_fn);
    return p.dev_id;
}
#endif

// ============================================================================
// Bambu error catalogue lookup
// ============================================================================

constexpr const char* BBL_ERROR_HOST = "e.bambulab.com";

// UTF-8 filesystem helpers. Windows paths are natively wide; never convert a
// boost::filesystem::path to/from UTF-8 through .string().
boost::filesystem::path bbl_path_from_utf8(const std::string& utf8)
{
#ifdef _WIN32
    return boost::filesystem::path(boost::nowide::widen(utf8));
#else
    return boost::filesystem::path(utf8);
#endif
}

// resources_dir() is a native narrow code-page string on Windows. Construct that
// path natively; bbl_path_to_utf8() converts it for nowide streams.
boost::filesystem::path bbl_path_from_native(const std::string& native)
{
    return boost::filesystem::path(native);
}

std::string bbl_path_to_utf8(const boost::filesystem::path& path)
{
#ifdef _WIN32
    return boost::nowide::narrow(path.wstring());
#else
    return path.string();
#endif
}

std::string bbl_error_dev_type(const std::string& dev_id)
{
    return dev_id.size() >= 3 ? dev_id.substr(0, 3) : dev_id;
}

std::string bbl_error_language(const std::string& locale)
{
    // The legacy HMS host ships no catalogue for these locales; keep its English
    // fallback inside the BBL agent rather than in the generic resolver.
    if (locale == "uk" || locale == "cs" || locale == "ru" || locale == "tr" || locale == "pt" || locale == "ko")
        return "en";
    return locale.empty() ? "en" : locale;
}

std::string bbl_error_file_name(const std::string& hms_type, const std::string& lang, const std::string& dev_type)
{
    if (hms_type == "action")
        return (boost::format("hms_action_%1%.json") % dev_type).str();
    return (boost::format("hms_%1%_%2%.json") % lang % dev_type).str();
}

std::vector<boost::filesystem::path> bbl_error_paths(const std::string& file_name)
{
    std::vector<boost::filesystem::path> paths;
    if (!data_dir().empty()) {
        paths.emplace_back(bbl_path_from_utf8(data_dir()) / "hms" / "bbl" / bbl_path_from_utf8(file_name));
        paths.emplace_back(bbl_path_from_utf8(data_dir()) / "hms" / bbl_path_from_utf8(file_name));
    }
    if (!resources_dir().empty())
        paths.emplace_back(bbl_path_from_native(resources_dir()) / "hms" / "bbl" / bbl_path_from_utf8(file_name));
    return paths;
}

std::optional<json> bbl_read_json(const boost::filesystem::path& path)
{
    try {
        boost::nowide::ifstream file(bbl_path_to_utf8(path));
        if (!file.is_open())
            return std::nullopt;
        json document;
        file >> document;
        return document;
    } catch (const std::exception& exception) {
        BOOST_LOG_TRIVIAL(warning) << "BBL error catalogue unreadable: " << path << ": " << exception.what();
        return std::nullopt;
    }
}

bool bbl_write_json(const boost::filesystem::path& path, const json& document)
{
    try {
        boost::filesystem::create_directories(path.parent_path());
        boost::nowide::ofstream file(bbl_path_to_utf8(path));
        if (!file.is_open())
            return false;
        file << document.dump(1, '\t') << std::endl;
        return true;
    } catch (const std::exception& exception) {
        BOOST_LOG_TRIVIAL(warning) << "BBL error catalogue not writable: " << path << ": " << exception.what();
        return false;
    }
}

std::string bbl_json_version(const json& document)
{
    for (const char* key : {"version", "ver"}) {
        if (document.contains(key)) {
            const json& value = document[key];
            if (value.is_string())
                return value.get<std::string>();
            if (value.is_number_integer())
                return std::to_string(value.get<long long>());
            if (value.is_number_unsigned())
                return std::to_string(value.get<unsigned long long>());
        }
    }
    return "0";
}

bool bbl_version_is_newer(const std::string& remote, const std::string& local)
{
    try {
        return std::stoull(remote) > std::stoull(local);
    } catch (...) {
        return remote != local;
    }
}

// Reads the writable copy first, then the pre-move flat cache, then the bundled
// resource. A legacy flat file is copied forward only when the writable copy does
// not exist, so a newer downloaded file is never overwritten.
std::pair<json, std::string> bbl_load_local_error_json(const std::string& hms_type, const std::string& lang,
                                                       const std::string& dev_type)
{
    const std::string file_name = bbl_error_file_name(hms_type, lang, dev_type);
    const auto        paths     = bbl_error_paths(file_name);
    for (std::size_t i = 0; i < paths.size(); ++i) {
        if (!boost::filesystem::exists(paths[i]))
            continue;
        auto document = bbl_read_json(paths[i]);
        if (!document)
            continue; // corrupt cache must not mask a valid later source
        if (i == 1 && !boost::filesystem::exists(paths[0])) {
            boost::system::error_code ec;
            boost::filesystem::create_directories(paths[0].parent_path(), ec);
            boost::filesystem::copy_file(paths[1], paths[0], boost::filesystem::copy_options::none, ec);
        }
        return {std::move(*document), bbl_json_version(*document)};
    }
    return {};
}

std::optional<json> bbl_fetch_error_json(const std::string& hms_type, const std::string& lang,
                                         const std::string& dev_type, const std::string& local_version)
{
    std::string url = (boost::format("https://%1%/query.php?lang=%2%&d=%3%") % BBL_ERROR_HOST % lang % dev_type).str();
    if (hms_type == "action")
        url = (boost::format("https://%1%/hms/GetActionImage.php?d=%2%") % BBL_ERROR_HOST % dev_type).str();
    if (!local_version.empty() && local_version != "0")
        url += (url.find('?') != std::string::npos ? "&" : "?") + (boost::format("v=%1%") % local_version).str();

    std::optional<json> result;
    Slic3r::Http http = Slic3r::Http::get(url);
    http.timeout_max(20)
        .on_complete([&result](std::string body, unsigned /*status*/) {
            try {
                json response = json::parse(body);
                if (response.contains("result") && response["result"] == 0 && response.contains("data") &&
                    response.contains("ver")) {
                    result = std::move(response);
                }
            } catch (...) {
                BOOST_LOG_TRIVIAL(warning) << "BBL error catalogue download returned invalid JSON";
            }
        })
        .on_error([](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(warning) << "BBL error catalogue download failed: status = " << status
                                       << ", error = " << error << ", body = " << body;
        })
        .perform_sync();
    return result;
}

std::optional<std::string> bbl_find_intro(const json& section, const std::string& lang, const std::string& code)
{
    if (!section.is_object())
        return std::nullopt;
    const auto lang_it = section.find(lang);
    if (lang_it == section.end() || !lang_it->is_array())
        return std::nullopt;
    for (const auto& item : *lang_it) {
        if (!item.is_object() || !item.contains("ecode") || !item["ecode"].is_string())
            continue;
        if (boost::to_upper_copy(item["ecode"].get<std::string>()) != code || !item.contains("intro"))
            continue;
        if (item["intro"].is_string())
            return item["intro"].get<std::string>();
        return std::nullopt;
    }
    return std::nullopt;
}

std::string bbl_trim_ascii(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool bbl_has_uri_scheme(const std::string& value)
{
    const std::size_t colon = value.find(':');
    if (colon == std::string::npos || colon == 0)
        return false;
    if (colon == 1 && value.size() >= 3 && (value[2] == '\\' || value[2] == '/'))
        return false; // Windows drive path
    const std::size_t slash = value.find_first_of("/\\");
    if (slash != std::string::npos && slash < colon)
        return false;
    if (!((value[0] >= 'a' && value[0] <= 'z') || (value[0] >= 'A' && value[0] <= 'Z')))
        return false;
    for (std::size_t i = 1; i < colon; ++i) {
        const char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+' ||
              c == '-' || c == '.'))
            return false;
    }
    return true;
}

bool bbl_is_http_url(const std::string& value)
{
    const std::string text = bbl_trim_ascii(value);
    if (!bbl_has_uri_scheme(text))
        return false;
    std::string scheme = text.substr(0, text.find(':'));
    for (char& c : scheme) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return scheme == "http" || scheme == "https";
}

bool bbl_is_remote_location(const std::string& value)
{
    const std::string text = bbl_trim_ascii(value);
    if (text.empty())
        return false;
    if (text.size() >= 2 && (text[0] == '/' || text[0] == '\\') && (text[1] == '/' || text[1] == '\\'))
        return true;
    if (text.rfind("\\\\?\\", 0) == 0 || text.rfind("\\\\.\\", 0) == 0)
        return true;
    return bbl_has_uri_scheme(text);
}

std::string bbl_local_image_path(const std::string& image_name)
{
    if (image_name.empty())
        return {};
    const std::string file_name = bbl_path_to_utf8(bbl_path_from_utf8(image_name).filename());
    if (file_name.empty() || file_name == "." || file_name == "..")
        return {};

    std::vector<boost::filesystem::path> roots;
    if (!data_dir().empty()) {
        roots.emplace_back(bbl_path_from_utf8(data_dir()) / "hms" / "bbl" / "local_image");
        roots.emplace_back(bbl_path_from_utf8(data_dir()) / "hms" / "local_image");
    }
    if (!resources_dir().empty())
        roots.emplace_back(bbl_path_from_native(resources_dir()) / "hms" / "bbl" / "local_image");

    for (const auto& root : roots) {
        const auto path = root / bbl_path_from_utf8(file_name);
        if (boost::filesystem::exists(path))
            return bbl_path_to_utf8(path);
    }
    return {};
}

std::string bbl_wiki_url(const std::string& code, const std::string& dev_id, const std::string& lang)
{
    return (boost::format("https://%1%/index.php?e=%2%&d=%3%&s=device_hms&lang=%4%") % BBL_ERROR_HOST % code % dev_id % lang)
        .str();
}

} // namespace

struct BBLPrinterAgent::BblErrorLookupState
{
    struct Entry
    {
        json         info;
        json         action;
        std::time_t  refreshed = 0;
        bool         loaded    = false;
    };

    mutable std::mutex            mutex;
    std::map<std::string, Entry>  entries;
};

// The plug-in has one cert folder for all printers, and multi-printer sending talks to several at
// once, so the folder trusts the CA file of every printer connected this session. It is rebuilt and
// re-pointed on every connect: restarting networking points the plug-in back at the bundled folder
// (GUI_App), and a renewed, changed or cleared CA file is picked up. Re-pointing after start()
// takes effect on the next connection.
void BBLPrinterAgent::trust_ca_file(const std::string& dev_id, const std::string& ca_file)
{
    static std::mutex                         mutex;
    static std::map<std::string, std::string> ca_file_by_dev;

    auto& plugin        = BBLNetworkPlugin::instance();
    auto  agent         = plugin.get_agent();
    auto  set_cert_file = plugin.get_set_cert_file();
    if (!agent || !set_cert_file)
        return;

    std::lock_guard<std::mutex> lock(mutex);
    if (ca_file.empty() && ca_file_by_dev.erase(dev_id) == 0)
        return; // a printer without a CA leaves the folder as it is
    if (!ca_file.empty())
        ca_file_by_dev[dev_id] = ca_file;

    std::set<std::string> ca_files;
    for (const auto& [id, file] : ca_file_by_dev)
        ca_files.insert(file);
    const std::string cert_dir = cert_dir_with_cas(resources_dir() + "/cert", data_dir() + "/cert", ca_files);
    if (const int ret = set_cert_file(agent, cert_dir, "slicer_base64.cer"); ret != 0)
        BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: set_cert_file(" << cert_dir << ") failed, ret = " << ret;
}

// ============================================================================
// Bambu vendor payload -> native OPCP translation helpers
// ============================================================================

namespace {

const auto PUSHALL_MIN_INTERVAL = std::chrono::milliseconds(3000);

bool is_unsigned_hex(std::string_view text)
{
    if (text.empty())
        return false;
    std::size_t pos = 0;
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        pos = 2;
    if (pos == text.size())
        return false;
    for (; pos < text.size(); ++pos) {
        if (!std::isxdigit(static_cast<unsigned char>(text[pos])))
            return false;
    }
    return true;
}

struct HexBits
{
    // Nibbles are stored least significant first so bit positions match the vendor's
    // unpacked integer bit numbering, including fun2 strings longer than 64 bits.
    std::vector<unsigned> nibbles;

    int bit(int start, int count = 1) const
    {
        if (start < 0 || count <= 0 || count > 32)
            return 0;
        unsigned long long value = 0;
        for (int i = 0; i < count; ++i) {
            const int pos = start + i;
            const std::size_t nibble_index = static_cast<std::size_t>(pos / 4);
            const int nibble = nibble_index < nibbles.size() ? static_cast<int>(nibbles[nibble_index]) : 0;
            const int b = (nibble >> (pos % 4)) & 1;
            value |= static_cast<unsigned long long>(b) << i;
        }
        return static_cast<int>(value);
    }
};

std::optional<HexBits> parse_hex_bits(std::string_view text, int max_bits = 0)
{
    if (!is_unsigned_hex(text))
        return std::nullopt;
    std::size_t pos = 0;
    if (text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        pos = 2;
    HexBits bits;
    for (std::size_t i = text.size(); i > pos; --i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(text[i - 1])));
        const unsigned digit = c >= '0' && c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10);
        bits.nibbles.push_back(digit);
    }
    if (max_bits > 0) {
        const std::size_t max_nibbles = static_cast<std::size_t>((max_bits + 3) / 4);
        // A value wider than the source field is malformed; leading zeroes are harmless.
        for (std::size_t i = max_nibbles; i < bits.nibbles.size(); ++i)
            if (bits.nibbles[i] != 0)
                return std::nullopt;
        if (bits.nibbles.size() > max_nibbles)
            bits.nibbles.resize(max_nibbles);
    }
    return bits;
}

std::optional<HexBits> read_hex_bits(const json& object, const char* key, int max_bits = 0)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end())
        return std::nullopt;
    if (!it->is_string())
        return std::nullopt;
    return parse_hex_bits(it->get_ref<const std::string&>(), max_bits);
}

std::optional<std::uint32_t> read_packed_u32(const json& value)
{
    if (value.is_number_unsigned()) {
        unsigned long long raw = 0;
        try {
            raw = value.get<unsigned long long>();
        } catch (...) {
            return std::nullopt;
        }
        if (raw > std::numeric_limits<std::uint32_t>::max())
            return std::nullopt;
        return static_cast<std::uint32_t>(raw);
    }
    if (value.is_number_integer()) {
        long long raw = 0;
        try {
            raw = value.get<long long>();
        } catch (...) {
            return std::nullopt;
        }
        if (raw < std::numeric_limits<std::int32_t>::min() || raw > std::numeric_limits<std::int32_t>::max())
            return std::nullopt;
        return static_cast<std::uint32_t>(static_cast<std::int32_t>(raw));
    }
    return std::nullopt;
}

std::optional<std::uint32_t> read_packed_u32_field(const json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    return it == object.end() ? std::nullopt : read_packed_u32(*it);
}

int bit_value(unsigned long long value, int start, int count = 1)
{
    if (start < 0 || count <= 0 || count > 32)
        return 0;
    return static_cast<int>((value >> start) & ((1ULL << count) - 1ULL));
}

std::optional<bool> raw_bool_field(const json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    return it != object.end() && it->is_boolean() ? std::optional<bool>(it->get<bool>()) : std::nullopt;
}

std::optional<std::string> raw_string_field(const json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? std::optional<std::string>(it->get<std::string>()) : std::nullopt;
}

std::optional<long long> read_int_json(const json& value, long long min_value, long long max_value)
{
    if (value.is_number_unsigned()) {
        unsigned long long raw = 0;
        try {
            raw = value.get<unsigned long long>();
        } catch (...) {
            return std::nullopt;
        }
        if (max_value < 0 || raw > static_cast<unsigned long long>(max_value))
            return std::nullopt;
        const long long out = static_cast<long long>(raw);
        return out >= min_value ? std::optional<long long>(out) : std::nullopt;
    }
    if (value.is_number_integer()) {
        long long raw = 0;
        try {
            raw = value.get<long long>();
        } catch (...) {
            return std::nullopt;
        }
        if (raw < min_value || raw > max_value)
            return std::nullopt;
        return raw;
    }
    return std::nullopt;
}

std::optional<long long> read_int_field(const json& object, const char* key, long long min_value, long long max_value)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    return it == object.end() ? std::nullopt : read_int_json(*it, min_value, max_value);
}

struct OutgoingTranslationResult
{
    bool changed         = false;
    bool missing_context = false;
    bool rejected        = false;
};

std::string outgoing_print_command(const json& doc)
{
    if (!doc.is_object())
        return {};
    const auto print_it = doc.find("print");
    if (print_it == doc.end() || !print_it->is_object())
        return {};
    const auto command_it = print_it->find("command");
    return command_it != print_it->end() && command_it->is_string() ? command_it->get<std::string>() : std::string();
}

std::optional<std::pair<int, int>> read_calibration_pair(const json& object)
{
    const auto ams_id = read_int_field(object, "ams_id", std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
    const auto slot_id = read_int_field(object, "slot_id", std::numeric_limits<int>::min(), std::numeric_limits<int>::max());
    if (!ams_id || !slot_id)
        return std::nullopt;
    return std::make_pair(static_cast<int>(*ams_id), static_cast<int>(*slot_id));
}

std::optional<int> resolve_calibration_tray_id(int ams_id, int slot_id, const BambuToOpcpAdapter::OutgoingContext& ctx)
{
    if (slot_id < 0 || slot_id > 63)
        return std::nullopt;
    if (slot_id == 0 && ctx.rack_holder_ids.count(ams_id) != 0)
        return ams_id;
    if (ams_id == 254 || ams_id == 255) {
        if (!ctx.per_tool_known)
            return std::nullopt;
        if (ams_id == 254)
            return 254;
        return ctx.per_tool_commands ? 255 : 254;
    }
    if (ams_id < 0 || ams_id > 239)
        return std::nullopt;
    if (!ctx.has_topology)
        return std::nullopt;
    const auto unit_it = ctx.unit_models.find(ams_id);
    const auto lanes_it = ctx.unit_lane_counts.find(ams_id);
    if (unit_it == ctx.unit_models.end() || lanes_it == ctx.unit_lane_counts.end())
        return std::nullopt;
    if (lanes_it->second < 1 || slot_id >= lanes_it->second)
        return std::nullopt;

    std::string model = unit_it->second;
    std::transform(model.begin(), model.end(), model.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto has = [&model](const char* text) { return model.find(text) != std::string::npos; };
    if (has("ams ht") || has("ams-ht") || has("amsht") || has("n3s"))
        return ams_id;
    if (has("ams-3h") || has("ams 3h") || has("zmulti_a"))
        return 28 + slot_id;
    if (has("ams-3p") || has("ams 3p") || has("zmulti_b"))
        return 37 + slot_id;
    if (has("ams lite") || has("ams-lite") || has("amslite") || has("ams_f1"))
        return ams_id == 16 ? 24 + slot_id : 4 * ams_id + slot_id;
    if (has("ams 2 pro") || has("ams 2pro") || has("ams2 pro") || has("ams2pro") || has("n3f"))
        return 4 * ams_id + slot_id;
    if (model.empty()) {
        if (ams_id == 16)
            return 24 + slot_id;
        if (ams_id >= 128 && ams_id < 153)
            return ams_id;
    }
    return 4 * ams_id + slot_id;
}

bool resolve_missing_tray_id(json& object, const BambuToOpcpAdapter::OutgoingContext* ctx, bool strict,
                             OutgoingTranslationResult& result)
{
    const auto tray_it = object.find("tray_id");
    if (tray_it != object.end()) {
        if (read_int_json(*tray_it, std::numeric_limits<long long>::min(), std::numeric_limits<long long>::max()))
            return true;
        if (strict) {
            result.missing_context = true;
            return false;
        }
        return true;
    }
    const bool has_ams  = object.find("ams_id") != object.end();
    const bool has_slot = object.find("slot_id") != object.end();
    if (!has_ams && !has_slot)
        return true;
    if (strict && (has_ams != has_slot)) {
        result.missing_context = true;
        return false;
    }
    const auto pair = read_calibration_pair(object);
    if (!pair) {
        if (strict) {
            result.missing_context = true;
            return false;
        }
        return true;
    }
    if (!ctx) {
        if (strict) {
            result.missing_context = true;
            return false;
        }
        return true;
    }
    const auto tray_id = resolve_calibration_tray_id(pair->first, pair->second, *ctx);
    if (!tray_id) {
        if (strict) {
            result.missing_context = true;
            return false;
        }
        return true;
    }
    object["tray_id"] = *tray_id;
    result.changed = true;
    return true;
}

// The G-code line for a nozzle, fan or extrude command the printer has no command of its own for:
// a printer with one nozzle takes its temperature as G-code, and one without per-tool commands
// (P1, A1) its fans and extrusion too. Empty when the command goes out as it is, which includes a
// printer that has not reported yet.
std::string gcode_for_legacy_printer(const json& print, const std::string& command, const BambuToOpcpAdapter::OutgoingContext& ctx)
{
    if (command == "set_nozzle_temp") {
        const auto temp = read_int_field(print, "target_temp", 0, 1000);
        return ctx.tool_count == 1 && temp ? "M104 S" + std::to_string(*temp) + "\n" : std::string();
    }
    if (!ctx.per_tool_known || ctx.per_tool_commands)
        return {};
    if (command == "set_fan") {
        const auto fan     = read_int_field(print, "fan_index", 1, 255);
        const auto percent = read_int_field(print, "speed", 0, 100);
        return fan && percent ? "M106 P" + std::to_string(*fan) + " S" + std::to_string(*percent * 255 / 100) + " \n" : std::string();
    }
    if (command == "set_extrusion_length") {
        const auto length = read_int_field(print, "length", -1000, 1000);
        return length ? "M83 \nG0 E" + std::to_string(*length) + ".0 F900\n" : std::string();
    }
    return {};
}

// Translates the deterministic OPCP fields of an outgoing print command to Bambu wire form.
// Calibration rows with a slot pair but no tray_id use the printer's session topology when ctx
// is provided; stateless callers skip those additions. In strict mode, a pair that cannot be
// resolved marks the result missing_context so the caller withholds the payload.
OutgoingTranslationResult translate_outgoing_print(json& print, const BambuToOpcpAdapter::OutgoingContext* ctx, bool strict)
{
    OutgoingTranslationResult result;
    if (!print.is_object())
        return result;
    const auto command_it = print.find("command");
    if (command_it == print.end() || !command_it->is_string())
        return result;
    const std::string command = command_it->get<std::string>();

    if (ctx) {
        if (const std::string gcode = gcode_for_legacy_printer(print, command, *ctx); !gcode.empty()) {
            for (const char* field : {"extruder_index", "target_temp", "fan_index", "speed", "length"})
                print.erase(field);
            print["command"] = "gcode_line";
            print["param"]   = gcode;
            result.changed   = true;
            return result;
        }
    }

    if (command == "ams_change_filament") {
        if (print.find("target") == print.end()) {
            const auto ams_id  = read_int_field(print, "ams_id", 0, 255);
            const auto slot_id = read_int_field(print, "slot_id", 0, 255);
            if (ams_id && slot_id && (*slot_id <= 63 || *slot_id == 255)) {
                const long long normalized_ams = *ams_id == 254 ? 255 : *ams_id;
                const long long target = *slot_id == 255 ? 255 : (normalized_ams < 16 ? normalized_ams * 4 + *slot_id : normalized_ams);
                if (normalized_ams != *ams_id) {
                    print["ams_id"] = normalized_ams;
                    result.changed  = true;
                }
                print["target"] = target;
                result.changed  = true;
            }
        }
    } else if (command == "print_option") {
        const auto idle_it = print.find("idle_heating_protection");
        if (idle_it != print.end()) {
            // Bambu's wire command for OPCP's print_option idle_heating_protection.
            const auto level = read_int_field(print, "idle_heating_protection", 0, 1);
            bool only_idle = level.has_value();
            for (auto it = print.begin(); only_idle && it != print.end(); ++it)
                only_idle = it.key() == "command" || it.key() == "sequence_id" || it.key() == "idle_heating_protection";
            if (only_idle) {
                print["command"] = "set_against_continued_heating_mode";
                print["enable"]  = *level == 1;
                print.erase("idle_heating_protection");
                result.changed = true;
            }
        }
    } else if (command == "ams_filament_setting") {
        if (print.find("tray_id") == print.end()) {
            const auto ams_id  = read_int_field(print, "ams_id", 0, 255);
            const auto slot_id = read_int_field(print, "slot_id", 0, 63);
            if (ams_id && slot_id) {
                const bool is_virtual = *ams_id == 254 || *ams_id == 255;
                print["tray_id"] = is_virtual ? 254 : *slot_id;
                result.changed   = true;
            }
        }
    } else if (command == "set_airflow") {
        const auto mode_it   = print.find("mode");
        const auto filter_it = print.find("cooling_filter_enabled");
        const bool mode_is_cooling =
            mode_it != print.end() && mode_it->is_string() &&
            mode_it->get_ref<const std::string&>() == "cooling";
        if (filter_it != print.end()) {
            // Filter selection is only valid in cooling mode, needs a boolean, and is sent only
            // when the printer's manifest advertises cooling-filter support. A stateless caller
            // leaves an invalid request untouched; strict preparation rejects it.
            if (!mode_is_cooling || !filter_it->is_boolean() ||
                (strict && (!ctx || !ctx->cooling_filter_supported))) {
                if (strict)
                    result.rejected = true;
                return result;
            }
        }
        if (mode_it == print.end() || !mode_it->is_string())
            return result;
        const std::string& mode = mode_it->get_ref<const std::string&>();
        int mode_id = -1;
        if (mode == "cooling")
            mode_id = 0;
        else if (mode == "heating")
            mode_id = 1;
        else if (mode == "exhaust")
            mode_id = 2;
        else if (mode == "full_cooling")
            mode_id = 3;
        if (mode_id < 0)
            return result;
        int submode = -1;
        if (filter_it != print.end()) {
            submode = filter_it->get<bool>() ? 1 : 0;
            print.erase(filter_it);
        }
        print["command"] = "set_airduct";
        print["modeId"]  = mode_id;
        print["submode"] = submode;
        print.erase("mode");
        result.changed = true;
    } else if (command == "extrusion_cali" || command == "extrusion_cali_set") {
        const bool strip_negative_cali = command == "extrusion_cali_set";
        const auto filaments_it = print.find("filaments");
        if (filaments_it != print.end() && filaments_it->is_array()) {
            for (json& row : *filaments_it) {
                if (!row.is_object())
                    continue;
                if (strip_negative_cali) {
                    const auto cali_idx_it = row.find("cali_idx");
                    if (cali_idx_it != row.end() &&
                        read_int_json(*cali_idx_it, std::numeric_limits<long long>::min(), -1)) {
                        row.erase(cali_idx_it);
                        result.changed = true;
                    }
                }
                if (!resolve_missing_tray_id(row, ctx, strict, result))
                    return result;
            }
        }
    } else if (command == "extrusion_cali_sel") {
        if (!resolve_missing_tray_id(print, ctx, strict, result))
            return result;
    } else if (command == "flowrate_cali") {
        const auto filaments_it = print.find("filaments");
        if (filaments_it != print.end() && filaments_it->is_array()) {
            for (json& row : *filaments_it) {
                if (!row.is_object())
                    continue;
                if (!resolve_missing_tray_id(row, ctx, strict, result))
                    return result;
            }
        }

        const auto missing_context = [&result]() {
            result.missing_context = true;
            return result;
        };

        const bool has_top_tray = print.find("tray_id") != print.end();
        const bool has_first = filaments_it != print.end() && filaments_it->is_array() && !filaments_it->empty() &&
                               filaments_it->front().is_object();
        const json* first = has_first ? &filaments_it->front() : nullptr;
        std::optional<int> first_tray;
        std::optional<std::pair<int, int>> first_pair;
        if (first) {
            first_tray = read_int_field(*first, "tray_id", std::numeric_limits<int>::min(),
                                        std::numeric_limits<int>::max());
            first_pair = read_calibration_pair(*first);
        }

        if (has_top_tray) {
            const auto top_tray = read_int_field(print, "tray_id", std::numeric_limits<long long>::min(),
                                                 std::numeric_limits<long long>::max());
            if (!top_tray) {
                if (strict)
                    return missing_context();
                return result;
            }
            if (strict && first_tray && *top_tray != *first_tray)
                return missing_context();
            return result;
        }

        const bool top_has_ams  = print.find("ams_id") != print.end();
        const bool top_has_slot = print.find("slot_id") != print.end();
        const bool top_has_pair_keys = top_has_ams || top_has_slot;
        if (strict && (top_has_ams != top_has_slot))
            return missing_context();
        const auto top_pair = read_calibration_pair(print);
        if (top_has_pair_keys && !top_pair) {
            if (strict)
                return missing_context();
            return result;
        }

        if (first && first_pair) {
            if (top_pair) {
                if (*top_pair != *first_pair) {
                    if (strict)
                        return missing_context();
                    return result;
                }
            }
            if (first_tray) {
                print["tray_id"] = *first_tray;
                if (top_pair) {
                    print.erase("ams_id");
                    print.erase("slot_id");
                }
                result.changed = true;
                return result;
            }
            if (strict)
                return missing_context();
            return result;
        }

        if (first && first_tray) {
            if (top_pair) {
                if (!strict)
                    return result;
                if (!ctx)
                    return missing_context();
                const auto resolved = resolve_calibration_tray_id(top_pair->first, top_pair->second, *ctx);
                if (!resolved || *resolved != *first_tray)
                    return missing_context();
            }
            print["tray_id"] = *first_tray;
            if (top_pair) {
                print.erase("ams_id");
                print.erase("slot_id");
            }
            result.changed = true;
            return result;
        }

        if (top_pair) {
            if (!ctx) {
                if (strict)
                    return missing_context();
                return result;
            }
            const auto resolved = resolve_calibration_tray_id(top_pair->first, top_pair->second, *ctx);
            if (!resolved) {
                if (strict)
                    return missing_context();
                return result;
            }
            print["tray_id"] = *resolved;
            print.erase("ams_id");
            print.erase("slot_id");
            result.changed = true;
            return result;
        }
    } else if (command == "nozzle_rack_move") {
        int action = -1;
        if (const auto pos_it = print.find("position"); pos_it != print.end() && pos_it->is_string()) {
            const std::string& position = pos_it->get_ref<const std::string&>();
            if (position == "center")
                action = 0;
            else if (position == "a_top")
                action = 1;
            else if (position == "b_top")
                action = 2;
        }
        if (action < 0) {
            if (strict)
                result.rejected = true;
            return result;
        }
        print["command"] = "nozzle_holder_ctrl";
        print["action"]  = action;
        print.erase("rack_id");
        print.erase("position");
        result.changed = true;
    } else if (command == "nozzle_rack_read" || command == "nozzle_rack_confirm") {
        int id = 0xFF;
        if (print.contains("position_id")) {
            const auto position_id = read_int_field(print, "position_id", 0, 238);
            if (!position_id) {
                if (strict)
                    result.rejected = true;
                return result;
            }
            id = 0x10 + static_cast<int>(*position_id);
        }
        print["command"] = command == "nozzle_rack_read" ? "holder_nozzle_refresh" : "nozzle_info_confirm";
        print["id"]      = id;
        print.erase("rack_id");
        print.erase("position_id");
        result.changed = true;
    }
    return result;
}

OutgoingTranslationResult translate_outgoing_document(json& doc, const BambuToOpcpAdapter::OutgoingContext* ctx, bool strict,
                                                      const std::unordered_map<std::string, std::string>& filament_map)
{
    OutgoingTranslationResult result;
    if (doc.is_object()) {
        const auto print_it = doc.find("print");
        if (print_it != doc.end() && print_it->is_object()) {
            result = translate_outgoing_print(*print_it, ctx, strict);
            if (result.missing_context || result.rejected)
                return result;
        }
    }
    if (!filament_map.empty() && rewrite_filament_ids(doc, filament_map))
        result.changed = true;
    return result;
}

std::optional<int> read_digit_string(const json& value, long long max_value)
{
    if (!value.is_string())
        return std::nullopt;
    const std::string& text = value.get_ref<const std::string&>();
    if (text.empty() || max_value < 0)
        return std::nullopt;
    unsigned long long parsed = 0;
    const auto         limit  = static_cast<unsigned long long>(max_value);
    for (char c : text) {
        if (c < '0' || c > '9')
            return std::nullopt;
        const unsigned digit = static_cast<unsigned>(c - '0');
        if (parsed > (limit - digit) / 10)
            return std::nullopt;
        parsed = parsed * 10 + digit;
    }
    return static_cast<int>(parsed);
}

std::optional<int> map_print_percent(const json& value)
{
    if (value.is_string()) {
        const auto digit = read_digit_string(value, 100);
        return digit ? std::optional<int>(*digit) : std::nullopt;
    }
    const auto number = read_int_json(value, 0, 100);
    return number ? std::optional<int>(static_cast<int>(*number)) : std::nullopt;
}

std::optional<int> map_print_remain_minutes(const json& value)
{
    // DeviceManager multiplies print_remain_time by 60 into an int, so keep that product in range.
    const long long max_minutes = std::numeric_limits<int>::max() / 60;
    if (value.is_string()) {
        const auto digit = read_digit_string(value, max_minutes);
        return digit ? std::optional<int>(*digit) : std::nullopt;
    }
    const auto number = read_int_json(value, 0, max_minutes);
    return number ? std::optional<int>(static_cast<int>(*number)) : std::nullopt;
}

std::optional<int> parse_int_string(const std::string& text, long long min_value, long long max_value)
{
    if (text.empty())
        return std::nullopt;
    try {
        std::size_t pos = 0;
        const long long value = std::stoll(text, &pos);
        if (pos != text.size() || value < min_value || value > max_value)
            return std::nullopt;
        return static_cast<int>(value);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<bool> first_bool(std::initializer_list<std::optional<bool>> values)
{
    for (const auto& value : values)
        if (value)
            return value;
    return std::nullopt;
}

bool has_removed_object_key(const json& old_value, const json& new_value)
{
    if (!old_value.is_object() || !new_value.is_object())
        return false;
    for (auto it = old_value.begin(); it != old_value.end(); ++it) {
        const auto found = new_value.find(it.key());
        if (found == new_value.end())
            return true;
        if (has_removed_object_key(it.value(), *found))
            return true;
    }
    return false;
}

json status_diff_between(const json& old_value, const json& new_value)
{
    if (!old_value.is_object() || !new_value.is_object())
        return new_value;
    json diff = json::object();
    for (auto it = new_value.begin(); it != new_value.end(); ++it) {
        const auto old_it = old_value.find(it.key());
        if (old_it == old_value.end()) {
            diff[it.key()] = it.value();
            continue;
        }
        if (*old_it == it.value())
            continue;
        if (old_it->is_object() && it.value().is_object()) {
            json nested = status_diff_between(*old_it, it.value());
            if (!nested.empty())
                diff[it.key()] = std::move(nested);
        } else {
            diff[it.key()] = it.value();
        }
    }
    return diff;
}

void merge_json_objects(const json& incoming, json& base)
{
    if (!incoming.is_object()) {
        base = incoming;
        return;
    }
    if (!base.is_object())
        base = json::object();
    for (auto it = incoming.begin(); it != incoming.end(); ++it) {
        const auto found = base.find(it.key());
        if (it.value().is_object() && found != base.end() && found->is_object())
            merge_json_objects(it.value(), *found);
        else
            base[it.key()] = it.value();
    }
}

std::string raw_record_id(const json& record, const char* key)
{
    if (!record.is_object())
        return {};
    const auto it = record.find(key);
    if (it == record.end())
        return {};
    if (it->is_string())
        return it->get<std::string>();
    if (it->is_number_integer() || it->is_number_unsigned())
        return it->dump();
    return {};
}

void merge_raw_object_recursive(json& base, const json& incoming);
void clear_raw_tray_material_fields(json& tray);
bool raw_tray_record_confirms_empty(const json& record);
bool raw_tray_has_material_data(const json& tray);
void clear_absent_raw_trays(json& raw_print);

bool raw_tray_value_all_zero(const std::string& value)
{
    for (char c : value)
        if (c != '0')
            return false;
    return true;
}

std::optional<int> raw_tray_state_value(const json& tray, long long min_value = 0,
                                        long long max_value = std::numeric_limits<int>::max())
{
    if (!tray.is_object())
        return std::nullopt;
    const auto it = tray.find("state");
    if (it == tray.end())
        return std::nullopt;
    if (it->is_string())
        return parse_int_string(it->get_ref<const std::string&>(), min_value, max_value);
    if (const auto value = read_int_json(*it, min_value, max_value))
        return static_cast<int>(*value);
    return std::nullopt;
}

bool raw_tray_has_material_data(const json& tray)
{
    if (!tray.is_object())
        return false;
    for (const char* key : {"tray_type", "tray_info_idx", "setting_id", "tray_sub_brands", "tray_weight",
                            "tray_diameter", "tray_temp", "tray_time", "bed_temp", "bed_temp_type", "tray_uuid",
                            "xcam_info", "tray_id_name", "drying_temp", "drying_time"}) {
        if (const auto value = raw_string_field(tray, key);
            value && !value->empty() && !raw_tray_value_all_zero(*value))
            return true;
    }
    for (const char* key : {"tray_color", "tag_uid"}) {
        if (const auto value = raw_string_field(tray, key); value && !value->empty() && !raw_tray_value_all_zero(*value))
            return true;
    }
    for (const char* key : {"nozzle_temp_min", "nozzle_temp_max"}) {
        const auto it = tray.find(key);
        if (it == tray.end())
            continue;
        if (it->is_string()) {
            const std::string& text = it->get_ref<const std::string&>();
            if (!text.empty() && !raw_tray_value_all_zero(text))
                return true;
        } else if (const auto value = read_int_json(*it, std::numeric_limits<long long>::min(),
                                                    std::numeric_limits<long long>::max());
                   value && *value != 0)
            return true;
    }
    if (const auto it = tray.find("cols"); it != tray.end() && it->is_array() && !it->empty())
        return true;
    return false;
}

bool raw_tray_has_explicit_empty_fields(const json& tray)
{
    if (!tray.is_object())
        return false;
    for (const char* key : {"tray_type", "tray_info_idx", "setting_id", "tray_sub_brands", "tray_weight",
                            "tray_diameter", "tray_temp", "tray_time", "bed_temp", "bed_temp_type", "tray_uuid",
                            "xcam_info", "tray_id_name", "drying_temp", "drying_time"}) {
        if (const auto value = raw_string_field(tray, key); value && value->empty())
            return true;
    }
    for (const char* key : {"tray_color", "tag_uid"}) {
        if (const auto value = raw_string_field(tray, key); value && raw_tray_value_all_zero(*value))
            return true;
    }
    for (const char* key : {"nozzle_temp_min", "nozzle_temp_max"}) {
        const auto it = tray.find(key);
        if (it == tray.end())
            continue;
        if (it->is_string()) {
            const std::string& text = it->get_ref<const std::string&>();
            if (text.empty() || raw_tray_value_all_zero(text))
                return true;
        } else if (const auto value = read_int_json(*it, std::numeric_limits<long long>::min(),
                                                    std::numeric_limits<long long>::max());
                   value && *value == 0)
            return true;
    }
    if (const auto it = tray.find("cols"); it != tray.end() && it->is_array() && it->empty())
        return true;
    return false;
}

bool raw_tray_record_confirms_empty(const json& record)
{
    if (!record.is_object() || raw_tray_has_material_data(record))
        return false;
    if (raw_tray_has_explicit_empty_fields(record))
        return true;
    if (const auto state = raw_tray_state_value(record, 0, std::numeric_limits<int>::max()))
        return *state == 0;
    if (record.contains("state"))
        return false;
    if (record.contains("rfid_state"))
        return false;
    return true; // bare {id:...} tray entry in a vendor empty-slot record
}

bool raw_tray_explicit_empty(const json& tray)
{
    if (!tray.is_object())
        return false;
    if (const auto state = raw_tray_state_value(tray, 0, std::numeric_limits<int>::max()))
        if (*state == 0)
            return true;
    if (raw_tray_has_explicit_empty_fields(tray))
        return true;
    const auto type = raw_string_field(tray, "tray_type");
    const auto info = raw_string_field(tray, "tray_info_idx");
    return tray.contains("tray_type") && tray.contains("tray_info_idx") && type && type->empty() && info &&
           info->empty();
}

void clear_raw_tray_material_fields(json& tray)
{
    if (!tray.is_object())
        return;
    static const char* const keys[] = {
        "tray_type", "tray_info_idx", "setting_id", "tray_color", "nozzle_temp_min", "nozzle_temp_max",
        "tag_uid", "tray_sub_brands", "tray_weight", "tray_diameter", "tray_temp", "tray_time",
        "bed_temp", "bed_temp_type", "tray_uuid", "xcam_info", "rfid_state", "remain", "remain_measured", "ctype", "cols",
        "k", "n", "cali_idx", "state", "tray_id_name", "drying_temp", "drying_time", "total_len"};
    for (const char* key : keys)
        tray.erase(key);
}

void merge_raw_array_by_id(json& base, const json& incoming, const char* id_key, bool tray_records = false)
{
    if (!base.is_array() || !incoming.is_array()) {
        base = incoming;
        return;
    }
    if (incoming.empty())
        return;
    for (const json& item : incoming) {
        if (!item.is_object()) {
            base = incoming;
            return;
        }
        const std::string id = raw_record_id(item, id_key);
        if (id.empty()) {
            base.push_back(item);
            continue;
        }
        bool updated = false;
        for (json& existing : base) {
            if (existing.is_object() && raw_record_id(existing, id_key) == id) {
                if (tray_records) {
                    if (raw_tray_record_confirms_empty(item))
                        clear_raw_tray_material_fields(existing);
                    else if (raw_tray_has_material_data(item) && !item.contains("state"))
                        existing.erase("state"); // stale state:0 must not hide a newly populated tray
                }
                merge_raw_object_recursive(existing, item);
                updated = true;
                break;
            }
        }
        if (!updated)
            base.push_back(item);
    }
}

void merge_raw_object_recursive(json& base, const json& incoming)
{
    if (!base.is_object() || !incoming.is_object()) {
        base = incoming;
        return;
    }
    for (auto it = incoming.begin(); it != incoming.end(); ++it) {
        const std::string& key = it.key();
        const auto         found = base.find(key);
        if ((key == "ams" || key == "tray") && found != base.end() && found->is_array() &&
            it.value().is_array()) {
            merge_raw_array_by_id(*found, it.value(), "id", key == "tray");
        } else if (found != base.end() && found->is_object() && it.value().is_object()) {
            merge_raw_object_recursive(*found, it.value());
        } else {
            base[key] = it.value();
        }
    }
}

// Raw Bambu push_status diffs are recursive for objects; arrays usually replace whole except the
// vendor's partial AMS/vir_slot inventory updates, which are merged by slot/unit id so a delta
// cannot discard units or trays it did not mention. Full snapshots replace the base wholesale.
void merge_raw_status_print(json& base, const json& incoming)
{
    if (!base.is_object())
        base = json::object();
    for (auto it = incoming.begin(); it != incoming.end(); ++it) {
        const std::string& key = it.key();
        const auto         found = base.find(key);
        if (key == "ams" && found != base.end() && found->is_object() && it.value().is_object()) {
            merge_raw_object_recursive(*found, it.value());
        } else if (key == "vir_slot" && found != base.end() && found->is_array() && it.value().is_array()) {
            merge_raw_array_by_id(*found, it.value(), "id", true);
        } else if (key == "vt_tray" && found != base.end() && found->is_object() && it.value().is_object()) {
            if (raw_tray_record_confirms_empty(it.value()))
                clear_raw_tray_material_fields(*found);
            merge_raw_object_recursive(*found, it.value());
        } else if (it.value().is_object() && found != base.end() && found->is_object()) {
            merge_raw_status_print(*found, it.value());
        } else {
            base[key] = it.value();
        }
    }
}

// ----------------------------------------------------------------------------
// Trusted model profile lookup (static hardware capabilities only)
// ----------------------------------------------------------------------------

bool model_profile_file_path(const std::string& model, std::string& out_path)
{
    if (model.empty())
        return false;
    for (const std::string& root : {data_dir(), resources_dir()}) {
        if (root.empty())
            continue;
        const boost::filesystem::path path = boost::filesystem::path(root) / "printers" / (model + ".json");
        if (boost::filesystem::exists(path)) {
            out_path = path.string();
            return true;
        }
    }
    return false;
}

std::string resolve_model_identity(const std::string& reported)
{
    if (reported.empty())
        return {};
    const std::string resolved = DevPrinterConfigUtil::resolve_printer_model_id(reported);
    if (!resolved.empty())
        return resolved;
    std::string path;
    if (model_profile_file_path(reported, path))
        return reported;
    return {};
}

std::string raw_status_model_identity(const json& raw_print)
{
    if (!raw_print.is_object())
        return {};
    if (const auto reported = raw_string_field(raw_print, "printer_type"))
        return resolve_model_identity(*reported);
    return {};
}

std::string native_manifest_model_identity(const json& native_manifest)
{
    if (!native_manifest.is_object())
        return {};
    const auto caps_it = native_manifest.find("capabilities");
    if (caps_it == native_manifest.end() || !caps_it->is_object())
        return {};
    const auto model_it = caps_it->find("machine_model");
    if (model_it == caps_it->end() || !model_it->is_object())
        return {};
    if (const auto id = raw_string_field(*model_it, "model_id"))
        return resolve_model_identity(*id);
    return {};
}

bool load_model_profile(const std::string& model, const std::string& printer_version, json& out_root)
{
    out_root = json::object();
    std::string path;
    if (!model_profile_file_path(model, path))
        return false;
    try {
        boost::nowide::ifstream file(path);
        if (!file.is_open())
            return false;
        json versions;
        file >> versions;
        if (!versions.is_object())
            return false;
        const std::string version = printer_version.empty() ? std::string("00.00.00.00") : printer_version;
        for (auto it = versions.begin(); it != versions.end(); ++it) {
            if (it.key() > version)
                break;
            if (it.value().is_object())
                merge_json_objects(it.value(), out_root);
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::string printer_series_for_model(const std::string& model, const json& profile_root)
{
    if (model.empty())
        return {};
    if (profile_root.is_object()) {
        const auto series_it = profile_root.find("printer_series");
        if (series_it != profile_root.end() && series_it->is_string())
            return series_it->get<std::string>();
    }
    const std::string series = DevPrinterConfigUtil::get_printer_series_str(model);
    if (!series.empty())
        return series;
    try {
        std::string path;
        if (!model_profile_file_path(model, path))
            return {};
        boost::nowide::ifstream file(path);
        if (!file.is_open())
            return {};
        json doc;
        file >> doc;
        if (doc.is_object() && doc.contains("00.00.00.00") && doc["00.00.00.00"].is_object()) {
            const auto& base = doc["00.00.00.00"];
            if (base.contains("printer_series") && base["printer_series"].is_string())
                return base["printer_series"].get<std::string>();
        }
    } catch (...) {
    }
    return {};
}

std::string resolve_version_from_modules(const json& modules, const std::string& series)
{
    if (!modules.is_array() || modules.empty())
        return {};
    std::string ota, rv1126, esp32;
    for (const json& module : modules) {
        if (!module.is_object() || !module.contains("name") || !module["name"].is_string() ||
            !module.contains("sw_ver") || !module["sw_ver"].is_string())
            continue;
        const std::string name   = module["name"].get<std::string>();
        const std::string sw_ver = module["sw_ver"].get<std::string>();
        if (name == "ota")
            ota = sw_ver;
        else if (name == "rv1126")
            rv1126 = sw_ver;
        else if (name == "esp32")
            esp32 = sw_ver;
    }
    if (!ota.empty())
        return ota;
    if (series == "series_x1" || series == "series_o")
        return rv1126;
    return esp32;
}

// ----------------------------------------------------------------------------
// Capability flags
// ----------------------------------------------------------------------------

bool is_manifest_only_flag(const std::string& key)
{
    static const std::set<std::string> manifest_only = {
        "support_filament_slots", "support_manual_multicolor", "support_fms", "support_filament_mapping",
        "support_remote_dry", "support_zone_drying", "support_consistency_recovery",
        "support_air_purification", "support_airflow_control", "support_cooling_filter",
        "support_files_batch", "support_print_history_delete", "support_aux_fan", "support_chamber_fan",
        "support_remote_liveview", "support_remote_file_transfer", "support_model_download",
        "support_internal_storage_print", "support_upgrade_kit", "support_internal_timelapse",
        "support_xcam_pileup_detector", "support_xcam_clump_detector", "support_xcam_airprint_detector",
        "support_xcam_plate_offset_switch", "support_xcam_fod_check", "support_xcam_model_movement_check",
        "support_nozzle_blob_detect", "support_air_print_detect", "support_idle_heating_protection",
        "support_pa_calibration", "support_flow_ratio_calibration", "support_door_check",
        "support_skip_objects", "support_pa_profile_mode", "support_external_change_assist",
        "support_filament_setting_while_printing", "support_filament_change_abort",
        "support_filament_32_colors", "support_tool_select", "support_nozzle_rack_control",
        "support_xcam_refined_detectors", "support_xcam_spaghetti_detector",
        "support_nozzle_auto_mapping"};
    return manifest_only.count(key) != 0;
}

bool is_canonical_support_flag(const std::string& key)
{
    static const std::set<std::string> canonical = {
        "support_filament_slots", "support_manual_multicolor", "support_fms", "support_filament_mapping",
        "support_remote_dry", "support_zone_drying", "support_consistency_recovery",
        "support_air_purification", "support_airflow_control", "support_cooling_filter",
        "support_send_to_sd", "support_files_batch", "support_print_history_delete",
        "support_bed_leveling", "support_chamber", "support_chamber_temp_edit",
        "support_aux_fan", "support_chamber_fan", "support_timelapse",
        "support_remote_liveview", "support_remote_file_transfer", "support_model_download",
        "support_internal_storage_print", "support_upgrade_kit", "support_internal_timelapse",
        "support_first_layer_inspect", "support_ai_monitoring", "support_build_plate_marker_detect",
        "support_xcam_pileup_detector", "support_xcam_clump_detector", "support_xcam_airprint_detector",
        "support_xcam_plate_offset_switch", "support_xcam_fod_check", "support_xcam_model_movement_check",
        "support_lidar_calibration", "support_nozzle_blob_detect", "support_air_print_detect",
        "support_auto_recovery_step_loss", "support_prompt_sound", "support_filament_tangle_detect",
        "support_filament_backup", "support_idle_heating_protection", "support_update_remain",
        "support_1080dpi", "support_cloud_print_only", "support_motor_noise_cali",
        "support_high_tempbed_calibration", "support_clump_position_calibration",
        "support_nozzle_offset_calibration", "support_user_preset", "support_refresh_nozzle",
        "support_save_remote_print_file_to_storage", "support_skip_objects", "support_pa_calibration",
        "support_pa_profile_mode", "support_external_change_assist", "support_flow_ratio_calibration",
        "support_door_check", "support_filament_setting_while_printing",
        "support_filament_change_abort", "support_filament_32_colors", "support_tool_select",
        "support_nozzle_rack_control", "support_xcam_refined_detectors", "support_xcam_spaghetti_detector",
        "support_nozzle_auto_mapping"};
    return canonical.count(key) != 0;
}

bool is_valid_support_flag_value(const std::string& key, const json& value)
{
    if (value.is_null())
        return true;
    if (key == "support_air_purification" || key == "support_pa_calibration" ||
        key == "support_bed_leveling" || key == "support_nozzle_offset_calibration")
        return value.is_number_integer() || value.is_number_unsigned();
    if (key == "support_chamber_temp_edit")
        return value.is_boolean() || value.is_object();
    return value.is_boolean();
}

bool has_outside_exhaust_capability(const json& raw_print)
{
    if (!raw_print.is_object())
        return false;
    const auto device_it = raw_print.find("device");
    if (device_it == raw_print.end() || !device_it->is_object())
        return false;
    const auto airduct_it = device_it->find("airduct");
    if (airduct_it == device_it->end() || !airduct_it->is_object())
        return false;
    const auto parts_it = airduct_it->find("parts");
    if (parts_it == airduct_it->end() || !parts_it->is_array())
        return false;
    for (const json& part : *parts_it) {
        if (!part.is_object())
            continue;
        const auto id_it = part.find("id");
        if (id_it == part.end())
            continue;
        const auto id = read_int_json(*id_it, 0, 0xFFFFFFFFll);
        if (!id)
            continue;
        if (bit_value(static_cast<unsigned long long>(*id), 4, 8) == 3)
            return true;
    }
    return false;
}

bool has_airflow_control_modes(const json& raw_print)
{
    if (!raw_print.is_object())
        return false;
    const auto device_it = raw_print.find("device");
    if (device_it == raw_print.end() || !device_it->is_object())
        return false;
    if (const auto airflow_it = device_it->find("airflow");
        airflow_it != device_it->end() && airflow_it->is_object()) {
        const auto modes_it = airflow_it->find("modes");
        if (modes_it != airflow_it->end() && modes_it->is_array() && !modes_it->empty())
            return true;
    }
    if (const auto airduct_it = device_it->find("airduct");
        airduct_it != device_it->end() && airduct_it->is_object()) {
        const auto list_it = airduct_it->find("modeList");
        if (list_it != airduct_it->end() && list_it->is_array()) {
            for (const json& mode : *list_it)
                if (mode.is_object() && read_int_field(mode, "modeId", 0, 3))
                    return true;
        }
    }
    return false;
}

bool ams_firmware_switch_ams2_or_ht(const json& raw_print)
{
    if (!raw_print.is_object())
        return false;
    const auto upgrade_it = raw_print.find("upgrade_state");
    if (upgrade_it == raw_print.end() || !upgrade_it->is_object())
        return false;
    const auto mc_it = upgrade_it->find("mc_for_ams_firmware");
    if (mc_it == upgrade_it->end() || !mc_it->is_object())
        return false;
    const auto run_it = mc_it->find("current_run_firmware_id");
    if (run_it == mc_it->end())
        return false;
    const auto run = read_int_json(*run_it, 0, 1);
    if (!run || *run != 1)
        return false;
    const auto fw_it = mc_it->find("firmware");
    if (fw_it == mc_it->end() || !fw_it->is_array())
        return false;
    for (const json& entry : *fw_it) {
        if (!entry.is_object())
            continue;
        const auto id_it = entry.find("id");
        const auto id    = id_it == entry.end() ? std::nullopt : read_int_json(*id_it, 0, 1);
        if (id && *id == 1)
            return true;
    }
    return false;
}

// Private camera/file transport helpers, defined with the private transport state below.
const json* private_ipcam_object(const json* print);
std::optional<std::string> private_ipcam_string(const json* raw_ipcam, const json* profile_ipcam,
                                                const char* parent, const char* key);
std::optional<std::string> private_ipcam_model_download(const json* raw_ipcam, const json* profile_ipcam);
std::string normalize_private_remote(const std::string& value);

void add_chamber_edit_manifest_flag(json& flags, const json& raw, const json& profile_print)
{
    json* target = nullptr;
    if (raw.is_object() && raw.contains("support_chamber_temp_edit"))
        target = &flags;
    else if (profile_print.is_object() && profile_print.contains("support_chamber_temp_edit"))
        target = &flags;
    if (!target)
        return;
    const json& source = raw.is_object() && raw.contains("support_chamber_temp_edit") ? raw : profile_print;
    const json& value  = source["support_chamber_temp_edit"];
    if (value.is_boolean()) {
        if (!value.get<bool>()) {
            flags["support_chamber_temp_edit"] = false;
            return;
        }
    } else if (value.is_object()) {
        const auto min_it = value.find("min");
        const auto max_it = value.find("max");
        if (min_it != value.end() && max_it != value.end() && min_it->is_number_integer() && max_it->is_number_integer()) {
            flags["support_chamber_temp_edit"] = json{{"min", *min_it}, {"max", *max_it}};
            return;
        }
    }
    if (const auto range_it = source.find("support_chamber_temp_edit_range");
        range_it != source.end() && range_it->is_array() && range_it->size() >= 2 &&
        (*range_it)[0].is_number_integer() && (*range_it)[1].is_number_integer()) {
        flags["support_chamber_temp_edit"] = json{{"min", (*range_it)[0]}, {"max", (*range_it)[1]}};
    } else {
        flags["support_chamber_temp_edit"] = true;
    }
}

json build_capability_flags(const json& raw, const json& profile_print, const std::string& model,
                            const json* native_flags)
{
    json flags = json::object();
    if (native_flags && native_flags->is_object()) {
        for (auto it = native_flags->begin(); it != native_flags->end(); ++it) {
            if (it.key().rfind("support_", 0) != 0)
                continue;
            if (it.value().is_boolean() || it.value().is_number_integer() || it.value().is_null() || it.value().is_object())
                flags[it.key()] = it.value();
        }
    }

    const auto home  = read_packed_u32_field(raw, "home_flag");
    const auto cfg   = read_hex_bits(raw, "cfg", 64);
    const auto fun   = read_hex_bits(raw, "fun", 64);
    const auto fun2  = read_hex_bits(raw, "fun2", 0);
    const auto flag3 = read_packed_u32_field(raw, "flag3");

    const auto raw_bool = [&raw](const char* key) { return raw_bool_field(raw, key); };
    const auto profile_bool = [&profile_print](const char* key) { return raw_bool_field(profile_print, key); };
    const auto raw_or_profile_bool = [&](const char* key) { return first_bool({raw_bool(key), profile_bool(key)}); };
    const auto raw_or_profile_level = [&](const char* key) -> std::optional<int> {
        for (const json* object : {&raw, &profile_print}) {
            if (!object->is_object())
                continue;
            const auto it = object->find(key);
            if (it == object->end())
                continue;
            if (it->is_boolean())
                return it->get<bool>() ? 1 : 0;
            const auto value = read_int_json(*it, 0, 2);
            if (value)
                return static_cast<int>(*value);
        }
        return std::nullopt;
    };

    const auto hex_bit = [](const std::optional<HexBits>& bits, int start, int count = 1) -> std::optional<bool> {
        if (!bits)
            return std::nullopt;
        return bits->bit(start, count) != 0;
    };
    const auto home_bit = [&home](int start, int count = 1) -> std::optional<bool> {
        if (!home)
            return std::nullopt;
        return bit_value(*home, start, count) != 0;
    };
    const auto fun2_bit = [&fun2](int start, int count = 1) -> std::optional<bool> {
        if (!fun2)
            return std::nullopt;
        return fun2->bit(start, count) != 0;
    };
    const auto set_bool = [&flags](const char* key, const std::optional<bool>& value) {
        if (value)
            flags[key] = *value;
    };

    // Bit-derived boolean flags: explicit canonical raw field, then vendor bit, then static profile.
    auto set_fun_home = [&](const char* key, int fun_bit_no, int home_bit_no) {
        const auto value = first_bool({raw_bool(key), hex_bit(fun, fun_bit_no), home_bit(home_bit_no), profile_bool(key)});
        set_bool(key, value);
    };
    auto set_fun = [&](const char* key, int fun_bit_no) {
        const auto value = first_bool({raw_bool(key), hex_bit(fun, fun_bit_no), profile_bool(key)});
        set_bool(key, value);
    };
    auto set_home = [&](const char* key, int home_bit_no) {
        const auto value = first_bool({raw_bool(key), home_bit(home_bit_no), profile_bool(key)});
        set_bool(key, value);
    };
    // Level flags.
    if (const auto explicit_level = raw_or_profile_level("support_bed_leveling"))
        flags["support_bed_leveling"] = *explicit_level;
    if (const auto explicit_value = raw_bool("support_send_to_sd"))
        flags["support_send_to_sd"] = *explicit_value;
    else if (const auto sdcard = raw_bool_field(raw, "sdcard"))
        flags["support_send_to_sd"] = *sdcard;
    else if (const auto profile_value = profile_bool("support_send_to_sd"))
        flags["support_send_to_sd"] = *profile_value;
    set_bool("support_chamber", raw_or_profile_bool("support_chamber"));
    {
        std::optional<bool> aux_found, chamber_found;
        if (raw.contains("device") && raw["device"].is_object()) {
            const auto airduct_it = raw["device"].find("airduct");
            if (airduct_it != raw["device"].end() && airduct_it->is_object()) {
                if (const auto parts_it = airduct_it->find("parts");
                    parts_it != airduct_it->end() && parts_it->is_array()) {
                    for (const json& part : *parts_it) {
                        if (!part.is_object())
                            continue;
                        const auto func_it = part.find("func");
                        const auto func    = func_it == part.end() ? std::nullopt : read_int_json(*func_it, 0, 100);
                        if (func && (*func == 2 || *func == 10))
                            aux_found = true;
                        if (func && *func == 3)
                            chamber_found = true;
                    }
                }
            }
        }
        if (const auto value = first_bool({raw_bool("support_aux_fan"), aux_found, profile_bool("support_aux_fan")}))
            flags["support_aux_fan"] = *value;
        if (const auto value = first_bool({raw_bool("support_chamber_fan"), chamber_found, profile_bool("support_chamber_fan")}))
            flags["support_chamber_fan"] = *value;
    }
    {
        std::optional<bool> explicit_1080 = raw_bool("support_1080dpi");
        const bool raw_ipcam_1080 = [&raw]() {
            if (!raw.contains("ipcam") || !raw["ipcam"].is_object())
                return false;
            const auto res_it = raw["ipcam"].find("resolution_supported");
            if (res_it == raw["ipcam"].end() || !res_it->is_array())
                return false;
            for (const json& res : *res_it)
                if (res.is_string() && res.get<std::string>() == "1080p")
                    return true;
            return false;
        }();
        if (const auto value = first_bool({explicit_1080,
                                           raw_ipcam_1080 ? std::optional<bool>(true) : std::nullopt,
                                           profile_bool("support_1080dpi")}))
            flags["support_1080dpi"] = *value;
    }
    {
        bool raw_ipcam_timelapse = false;
        if (raw.contains("ipcam") && raw["ipcam"].is_object())
            raw_ipcam_timelapse = raw["ipcam"].contains("timelapse") || raw["ipcam"].contains("ipcam_record");
        if (const auto value = first_bool({raw_bool("support_timelapse"),
                                           raw_ipcam_timelapse ? std::optional<bool>(true) : std::nullopt,
                                           profile_bool("support_timelapse")}))
            flags["support_timelapse"] = *value;
    }
    set_bool("support_cloud_print_only", raw_or_profile_bool("support_cloud_print_only"));
    set_bool("support_refresh_nozzle", raw_or_profile_bool("support_refresh_nozzle"));
    if (raw.contains("device") && raw["device"].is_object()) {
        const auto holder_it = raw["device"].find("holder");
        if (holder_it != raw["device"].end() && holder_it->is_object()) {
            flags["support_nozzle_rack_control"] = true;
            flags["support_nozzle_auto_mapping"]  = true;
        }
    }
    set_bool("support_filament_backup", raw_or_profile_bool("support_filament_backup"));
    set_bool("support_update_remain", raw_or_profile_bool("support_update_remain"));
    set_bool("support_auto_recovery_step_loss", raw_or_profile_bool("support_auto_recovery_step_loss"));
    set_bool("support_save_remote_print_file_to_storage", raw_or_profile_bool("support_save_remote_print_file_to_storage"));
    const auto native_flag_bool = [native_flags](const char* key) -> std::optional<bool> {
        if (!native_flags || !native_flags->is_object())
            return std::nullopt;
        const auto it = native_flags->find(key);
        if (it == native_flags->end() || !it->is_boolean())
            return std::nullopt;
        return it->get<bool>();
    };
    // BBL firmware always allowed consistency confirmation; under OPCP that is this manifest flag.
    // An explicit native or status value wins, then a reported boolean consistency_request, then the profile.
    const auto upgrade_it = raw.find("upgrade_state");
    const bool reports_repair = upgrade_it != raw.end() && raw_bool_field(*upgrade_it, "consistency_request").has_value();
    set_bool("support_consistency_recovery",
             first_bool({native_flag_bool("support_consistency_recovery"),
                         raw_bool("support_consistency_recovery"),
                         reports_repair ? std::optional<bool>(true) : std::nullopt,
                         profile_bool("support_consistency_recovery")}));
    // Airflow control follows an advertised mode policy, never a parts-only report, unless the
    // native manifest already gave an explicit value.
    if (const auto native = native_flag_bool("support_airflow_control"))
        flags["support_airflow_control"] = *native;
    else if (const auto value = first_bool({raw_bool("support_airflow_control"),
                                            profile_bool("support_airflow_control"),
                                            has_airflow_control_modes(raw) ? std::optional<bool>(true) : std::nullopt}))
        flags["support_airflow_control"] = *value;
    {
        const json* xcam = raw.contains("xcam") && raw["xcam"].is_object() ? &raw["xcam"] : nullptr;
        if (const auto value = first_bool({raw_bool("support_first_layer_inspect"),
                                           xcam && xcam->contains("first_layer_inspector") ? std::optional<bool>(true)
                                                                                           : std::nullopt,
                                           profile_bool("support_first_layer_inspect")}))
            flags["support_first_layer_inspect"] = *value;
        if (const auto value = first_bool({raw_bool("support_build_plate_marker_detect"),
                                           xcam && xcam->contains("buildplate_marker_detector") ? std::optional<bool>(true)
                                                                                                 : std::nullopt,
                                           profile_bool("support_build_plate_marker_detect")}))
            flags["support_build_plate_marker_detect"] = *value;
    }
    // The model file says which printers have AI monitoring: some without it report printing_monitor too.
    set_bool("support_ai_monitoring", raw_or_profile_bool("support_ai_monitoring"));
    set_bool("support_lidar_calibration", raw_or_profile_bool("support_lidar_calibration"));
    set_bool("support_high_tempbed_calibration", raw_or_profile_bool("support_high_tempbed_calibration"));
    set_bool("support_clump_position_calibration", raw_or_profile_bool("support_clump_position_calibration"));

    if (const auto explicit_level = raw_or_profile_level("support_nozzle_offset_calibration"))
        flags["support_nozzle_offset_calibration"] = *explicit_level;

    set_fun_home("support_prompt_sound", 8, 18);
    set_fun_home("support_filament_tangle_detect", 9, 19);
    set_fun_home("support_motor_noise_cali", 10, 21);
    set_fun_home("support_user_preset", 11, 22);
    set_fun_home("support_nozzle_blob_detect", 13, 25);
    set_home("support_air_print_detect", 29);
    if (ams_firmware_switch_ams2_or_ht(raw))
        flags["support_air_print_detect"] = false;
    set_fun("support_door_check", 12);
    set_fun("support_skip_objects", 49);
    // An explicit native manifest value wins; otherwise legacy fun bit 46 advertises the cooling
    // filter, matching the legacy BBL device layer.
    if (const auto native = native_flag_bool("support_cooling_filter"))
        flags["support_cooling_filter"] = *native;
    else
        set_fun("support_cooling_filter", 46);
    set_fun("support_internal_timelapse", 28);
    set_fun_home("support_upgrade_kit", 14, 27);

    set_fun("support_xcam_spaghetti_detector", 42);
    set_fun("support_xcam_pileup_detector", 43);
    set_fun("support_xcam_clump_detector", 44);
    set_fun("support_xcam_airprint_detector", 45);
    // Firmware that reports xcam.cfg has the refined detectors in place of the AI monitoring switch.
    if (const auto xcam = raw.find("xcam"); xcam != raw.end() && xcam->is_object() && xcam->contains("cfg"))
        flags["support_xcam_refined_detectors"] = true;
    if (const auto value = first_bool({raw_bool("support_xcam_plate_offset_switch"), fun2_bit(2), profile_bool("support_xcam_plate_offset_switch")}))
        flags["support_xcam_plate_offset_switch"] = *value;
    if (const auto value = first_bool({raw_bool("support_xcam_fod_check"), fun2_bit(13), profile_bool("support_xcam_fod_check")}))
        flags["support_xcam_fod_check"] = *value;
    if (const auto value = first_bool({raw_bool("support_xcam_model_movement_check"), fun2_bit(14), profile_bool("support_xcam_model_movement_check")}))
        flags["support_xcam_model_movement_check"] = *value;

    // Calibration and filament-level flags.
    const std::string series   = printer_series_for_model(model, json::object());
    const bool       series_o  = series == "series_o";
    const bool       series_p  = series == "series_p1p";

    if (!flags.contains("support_pa_calibration")) {
        std::optional<bool> pa = hex_bit(fun, 7);
        if (!pa)
            pa = home_bit(16);
        if (pa) {
            bool enabled = *pa;
            if (series_p)
                enabled = false;
            int level = enabled ? 1 : 0;
            if (enabled) {
                const auto auto_flow = raw_or_profile_bool("support_auto_flow_calibration");
                if (auto_flow && *auto_flow)
                    level = 2;
            }
            flags["support_pa_calibration"] = level;
        } else if (const auto explicit_level = raw_or_profile_level("support_pa_calibration")) {
            flags["support_pa_calibration"] = *explicit_level;
        } else if (const auto auto_flow = raw_or_profile_bool("support_auto_flow_calibration"); auto_flow && *auto_flow) {
            flags["support_pa_calibration"] = 2;
        }
    }

    if (!flags.contains("support_flow_ratio_calibration")) {
        std::optional<bool> flow = hex_bit(fun, 6);
        if (!flow)
            flow = home_bit(15);
        if (!flow) {
            if (const auto explicit_flow = raw_or_profile_bool("support_flow_ratio_calibration"))
                flow = explicit_flow;
            else if (const auto legacy_flow = profile_bool("support_flow_calibration"))
                flow = legacy_flow;
        }
        if (flow) {
            bool enabled = *flow;
            if (series_o)
                enabled = false;
            flags["support_flow_ratio_calibration"] = enabled;
        }
    }

    if (const auto value = first_bool({raw_bool("support_manual_multicolor"), fun2_bit(23),
                                       profile_bool("support_manual_multicolor")}))
        flags["support_manual_multicolor"] = *value;
    if (const auto value = first_bool({raw_bool("support_pa_profile_mode"), fun2_bit(3),
                                       profile_bool("support_pa_profile_mode")}))
        flags["support_pa_profile_mode"] = *value;
    if (const auto value = first_bool({raw_bool("support_internal_storage_print"), fun2_bit(0),
                                       profile_bool("support_internal_storage_print")}))
        flags["support_internal_storage_print"] = *value;
    if (const auto value = first_bool({raw_bool("support_remote_dry"), fun2_bit(5),
                                       profile_bool("support_remote_dry")}))
        flags["support_remote_dry"] = *value;
    if (const auto value = first_bool({raw_bool("support_idle_heating_protection"), hex_bit(fun, 62),
                                       profile_bool("support_idle_heating_protection")}))
        flags["support_idle_heating_protection"] = *value;
    if (const auto value = first_bool({raw_bool("support_external_change_assist"), hex_bit(fun, 48),
                                       flag3 ? std::optional<bool>(bit_value(*flag3, 16) != 0) : std::nullopt,
                                       profile_bool("support_external_change_assist")}))
        flags["support_external_change_assist"] = *value;

    if (!flags.contains("support_air_purification")) {
        if (const auto explicit_level = raw_or_profile_level("support_air_purification")) {
            flags["support_air_purification"] = *explicit_level;
        } else if (const auto air = fun2_bit(4)) {
            flags["support_air_purification"] = *air ? (has_outside_exhaust_capability(raw) ? 2 : 1) : 0;
        }
    }

    // Slot-level capabilities: explicit canonical fields, then the presence of the slot group
    // (BBL printers that report slots support slot records and the physical feeder commands).
    if (!flags.contains("support_filament_slots")) {
        if (const auto explicit_flag = raw_or_profile_bool("support_filament_slots"))
            flags["support_filament_slots"] = *explicit_flag;
        else if (raw.contains("ams") || raw.contains("vir_slot") || raw.contains("vt_tray"))
            flags["support_filament_slots"] = true;
    }
    if (!flags.contains("support_fms")) {
        if (const auto explicit_flag = raw_or_profile_bool("support_fms"))
            flags["support_fms"] = *explicit_flag;
        else if (raw.contains("ams") || raw.contains("vir_slot") || raw.contains("vt_tray"))
            flags["support_fms"] = true;
    }
    if (!flags.contains("support_filament_mapping")) {
        if (const auto explicit_flag = raw_or_profile_bool("support_filament_mapping"))
            flags["support_filament_mapping"] = *explicit_flag;
        else
            flags["support_filament_mapping"] = false;
    }
    if (const auto value = first_bool({native_flag_bool("support_filament_setting_while_printing"),
                                       raw_bool("support_filament_setting_while_printing"),
                                       raw_bool("support_filament_setting_inprinting"),
                                       flag3 ? std::optional<bool>(bit_value(*flag3, 3) != 0) : std::nullopt}))
        flags["support_filament_setting_while_printing"] = *value;
    if (const auto value = first_bool({native_flag_bool("support_filament_32_colors"),
                                       raw_bool("support_filament_32_colors"),
                                       flag3 ? std::optional<bool>(bit_value(*flag3, 17) != 0) : std::nullopt}))
        flags["support_filament_32_colors"] = *value;
    if (const auto value = first_bool({native_flag_bool("support_filament_change_abort"),
                                       raw_bool("support_filament_change_abort"),
                                       raw_bool("support_ams_filament_change_abort"),
                                       profile_bool("support_ams_filament_change_abort")}))
        flags["support_filament_change_abort"] = *value;

    if (!flags.contains("support_filament_slots"))
        flags["support_filament_slots"] = false;
    if (!flags.contains("support_fms"))
        flags["support_fms"] = false;
    const auto flag_is_true = [&flags](const char* key) {
        const auto it = flags.find(key);
        return it != flags.end() && it->is_boolean() && it->get<bool>();
    };
    if (!flag_is_true("support_filament_slots"))
        flags.erase("support_manual_multicolor");

    // Camera/file availability-only flags come from the same private transport selection the
    // device layer reads: no credentials, endpoints or extra commands are ever published.
    {
        const json* raw_ipcam     = private_ipcam_object(&raw);
        const json* profile_ipcam = private_ipcam_object(&profile_print);
        flags["support_remote_liveview"] = normalize_private_remote(
            private_ipcam_string(raw_ipcam, profile_ipcam, "liveview", "remote").value_or("none")) != "none";
        flags["support_remote_file_transfer"] = normalize_private_remote(
            private_ipcam_string(raw_ipcam, profile_ipcam, "file", "remote").value_or("none")) != "none";
        flags["support_model_download"] =
            private_ipcam_model_download(raw_ipcam, profile_ipcam).value_or("disabled") == "enabled";
    }

    add_chamber_edit_manifest_flag(flags, raw, profile_print);

    // Keep only PR33-defined capability flags with canonical value types; vendor-only or draft
    // names never leave the adapter.
    std::vector<std::string> noncanonical_flags;
    for (auto it = flags.begin(); it != flags.end(); ++it)
        if (!is_canonical_support_flag(it.key()) || !is_valid_support_flag_value(it.key(), it.value()))
            noncanonical_flags.push_back(it.key());
    for (const std::string& key : noncanonical_flags)
        flags.erase(key);

    return flags;
}

// ----------------------------------------------------------------------------
// Canonical status projection
// ----------------------------------------------------------------------------

bool is_hex_digits_of_length(const std::string& text, std::size_t length)
{
    if (text.size() != length)
        return false;
    for (char c : text)
        if (!std::isxdigit(static_cast<unsigned char>(c)))
            return false;
    return true;
}

bool is_decimal_string(const std::string& text)
{
    if (text.empty())
        return false;
    std::size_t i = text[0] == '-' ? 1 : 0;
    if (i == text.size())
        return false;
    bool digits = false;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; ++i)
        digits = true;
    if (!digits)
        return false;
    if (i == text.size())
        return true;
    if (text[i] != '.')
        return false;
    ++i;
    if (i == text.size())
        return false;
    for (; i < text.size(); ++i)
        if (text[i] < '0' || text[i] > '9')
            return false;
    return true;
}

std::optional<std::string> numeric_id_string(const json& value, int min_value, int max_value)
{
    if (value.is_string()) {
        const std::string& text = value.get_ref<const std::string&>();
        const auto         parsed = parse_int_string(text, min_value, max_value);
        if (parsed)
            return std::to_string(*parsed);
    } else if (value.is_number_integer() || value.is_number_unsigned()) {
        const auto parsed = read_int_json(value, min_value, max_value);
        if (parsed)
            return std::to_string(*parsed);
    }
    return std::nullopt;
}

int raw_tray_mask_index(int ams_id, int slot_id)
{
    if (ams_id < 0 || slot_id < 0 || slot_id > 63)
        return -1;
    if (ams_id == 16)
        return 24 + slot_id; // Bambu mixed AMS-Lite (A2L/N9) slot bits 24..27
    if (ams_id >= 128 && ams_id < 153)
        return 16 + (ams_id - 128) + slot_id; // AMS-HT bits 16..
    const int index = ams_id * 4 + slot_id;
    return index >= 0 ? index : -1;
}

void clear_absent_raw_trays(json& raw_print)
{
    if (!raw_print.is_object())
        return;
    const auto ams_it = raw_print.find("ams");
    if (ams_it == raw_print.end() || !ams_it->is_object())
        return;
    const auto mask_it = ams_it->find("tray_exist_bits");
    if (mask_it == ams_it->end() || !mask_it->is_string())
        return;
    const auto mask = parse_hex_bits(mask_it->get_ref<const std::string&>(), 0);
    if (!mask)
        return;
    const auto units_it = ams_it->find("ams");
    if (units_it == ams_it->end() || !units_it->is_array())
        return;
    for (json& unit : *units_it) {
        if (!unit.is_object())
            continue;
        const auto unit_id_it = unit.find("id");
        const auto unit_id = unit_id_it == unit.end() ? std::nullopt : numeric_id_string(*unit_id_it, 0, 239);
        if (!unit_id)
            continue;
        const int ams_id = std::stoi(*unit_id);
        const auto info_bits = read_hex_bits(unit, "info", 64);
        const int  type_id   = info_bits ? info_bits->bit(0, 4) : 1;
        const auto trays_it = unit.find("tray");
        if (trays_it == unit.end() || !trays_it->is_array())
            continue;
        for (json& tray : *trays_it) {
            if (!tray.is_object())
                continue;
            const auto tray_id_it = tray.find("id");
            const auto tray_id = tray_id_it == tray.end() ? std::nullopt : numeric_id_string(*tray_id_it, 0, 63);
            if (!tray_id)
                continue;
            const int slot  = std::stoi(*tray_id);
            const int index = type_id == 6 ? 28 + slot :
                              type_id == 7 ? 37 + slot :
                              raw_tray_mask_index(ams_id, slot);
            if (index >= 0 && mask->bit(index) == 0)
                clear_raw_tray_material_fields(tray);
        }
    }
}

std::optional<int> canonical_tool_index(const std::string& text)
{
    if (text.size() < 2 || text[0] != 'T')
        return std::nullopt;
    const auto index = parse_int_string(text.substr(1), 0, 14);
    if (!index || text != "T" + std::to_string(*index))
        return std::nullopt;
    return index;
}

std::optional<double> parse_number_value(const json& value)
{
    if (value.is_number()) {
        try {
            return value.get<double>();
        } catch (...) {
            return std::nullopt;
        }
    }
    if (!value.is_string())
        return std::nullopt;
    std::string text = bbl_trim_ascii(value.get_ref<const std::string&>());
    if (!text.empty() && text.back() == '%') {
        text.pop_back();
        text = bbl_trim_ascii(std::move(text));
    }
    if (text.empty())
        return std::nullopt;
    try {
        std::size_t consumed = 0;
        const double parsed = std::stod(text, &consumed);
        if (consumed == text.size() && std::isfinite(parsed))
            return parsed;
    } catch (...) {
    }
    return std::nullopt;
}

std::optional<std::string> canonical_humidity_level(const json& raw_obj)
{
    if (const auto raw_it = raw_obj.find("humidity_raw"); raw_it != raw_obj.end()) {
        if (const auto percent = parse_number_value(*raw_it)) {
            const double clamped = std::clamp(*percent, 0.0, 100.0);
            if (clamped < 20.0)
                return std::string("5");
            if (clamped < 40.0)
                return std::string("4");
            if (clamped < 60.0)
                return std::string("3");
            if (clamped < 80.0)
                return std::string("2");
            return std::string("1");
        }
    }
    if (const auto it = raw_obj.find("humidity"); it != raw_obj.end()) {
        if (const auto value = parse_int_string(it->is_string() ? it->get<std::string>() : it->dump(), 1, 5))
            return std::to_string(*value);
    }
    return std::nullopt;
}

std::optional<int> raw_tray_flat_index(const json& raw, const char* key)
{
    const auto parse = [](const json& source) -> std::optional<int> {
        if (source.is_string())
            return parse_int_string(source.get_ref<const std::string&>(), 0, 0xFF);
        if (const auto value = read_int_json(source, 0, 0xFF))
            return static_cast<int>(*value);
        return std::nullopt;
    };
    if (const auto it = raw.find(key); it != raw.end())
        if (const auto value = parse(*it))
            return value;
    if (const auto ams_it = raw.find("ams"); ams_it != raw.end() && ams_it->is_object()) {
        if (const auto it = ams_it->find(key); it != ams_it->end())
            if (const auto value = parse(*it))
                return value;
    }
    return std::nullopt;
}

int normalize_packed_slot(long long value)
{
    if (value < 0 || value > 0xFFFF)
        return 65535;
    const int packed = static_cast<int>(value);
    if ((packed & 0xFF) == 0xFF)
        return 65535;
    const int ams_id = (packed >> 8) & 0xFF;
    const int slot_id = packed & 0xFF;
    if (slot_id > 63)
        return 65535;
    if (!(ams_id <= 239 || (ams_id >= 241 && ams_id <= 255)))
        return 65535;
    // An AMS HT unit (ids 0x80..0x87) has one lane; normalize stale lane bits to lane 0.
    if (ams_id >= 0x80 && ams_id <= 0x87)
        return ams_id << 8;
    return packed;
}

int normalize_packed_slot_for_tools(long long value, int tool_count)
{
    const int packed = normalize_packed_slot(value);
    if (packed != 65535 && tool_count <= 1 && packed == (254 << 8))
        return 255 << 8; // legacy single-tool external holder is tool 0's slot 255
    return packed;
}

bool raw_slot_exists_in_ams(const json& raw, int ams_id, int slot_id)
{
    if (ams_id >= 241)
        return true;
    const auto ams_it = raw.find("ams");
    if (ams_it == raw.end() || !ams_it->is_object())
        return true;
    const auto units_it = ams_it->find("ams");
    if (units_it == ams_it->end() || !units_it->is_array())
        return true;
    for (const json& unit : *units_it) {
        if (!unit.is_object())
            continue;
        const auto id_it = unit.find("id");
        const auto id = id_it == unit.end() ? std::nullopt : numeric_id_string(*id_it, 0, 239);
        if (!id || std::stoi(*id) != ams_id)
            continue;
        const auto info_bits = read_hex_bits(unit, "info", 64);
        const int  type_id   = info_bits ? info_bits->bit(0, 4) : 1;
        if (type_id == 4 && slot_id != 0)
            return false;
        const auto trays_it = unit.find("tray");
        if (trays_it != unit.end() && trays_it->is_array()) {
            for (const json& tray : *trays_it) {
                if (!tray.is_object())
                    continue;
                const auto tray_id = tray.contains("id") ? numeric_id_string(tray["id"], 0, 63) : std::nullopt;
                if (tray_id && std::stoi(*tray_id) == slot_id)
                    return true;
            }
            return false;
        }
        return true;
    }
    return false;
}

int infer_raw_tool_count(const json& raw);

std::optional<int> raw_active_slot_packed(const json& raw, const char* key)
{
    const auto value = raw_tray_flat_index(raw, key);
    if (!value)
        return std::nullopt;
    if (*value == 255)
        return 65535;
    if (*value == 254) {
        // Legacy single-tool statuses use 254 for the only spool holder; PR33 calls that tool 0 (255).
        return infer_raw_tool_count(raw) <= 1 ? (255 << 8) : (254 << 8);
    }
    int ams_id = 0;
    int slot_id = 0;
    if (*value >= 0x80 && *value <= 0x87) {
        ams_id = *value;
        slot_id = 0; // AMS HT has a single lane; old lane-bit decoding produced invalid lane 1+
    } else {
        ams_id = *value >> 2;
        slot_id = *value & 0x3;
    }
    if (ams_id < 0 || ams_id > 239 || slot_id < 0 || slot_id > 63)
        return std::nullopt;
    if (!raw_slot_exists_in_ams(raw, ams_id, slot_id))
        return std::nullopt;
    return (ams_id << 8) | slot_id;
}

std::optional<int> raw_ams_status_value(const json& raw)
{
    const auto it = raw.find("ams_status");
    if (it == raw.end())
        return std::nullopt;
    if (it->is_string())
        return parse_int_string(it->get_ref<const std::string&>(), 0, 0xFFFF);
    if (const auto value = read_int_json(*it, 0, 0xFFFF))
        return static_cast<int>(*value);
    return std::nullopt;
}

int infer_raw_tool_count(const json& raw)
{
    const auto device_it = raw.find("device");
    if (device_it == raw.end() || !device_it->is_object())
        return 1;
    const auto ext_it = device_it->find("extruder");
    if (ext_it == device_it->end() || !ext_it->is_object())
        return 1;
    int count = 0;
    if (const auto state = read_int_field(*ext_it, "state", 0, 0xFFFFFFFFll)) {
        const int state_count = bit_value(static_cast<unsigned int>(*state), 0, 4);
        if (state_count >= 1 && state_count <= 15)
            count = state_count;
    }
    if (const auto info_it = ext_it->find("info"); info_it != ext_it->end() && info_it->is_array()) {
        std::set<int> ids;
        for (const json& entry : *info_it) {
            if (!entry.is_object())
                continue;
            if (const auto id = read_int_field(entry, "id", 0, 14))
                ids.insert(static_cast<int>(*id));
        }
        if (!ids.empty()) {
            const int info_count = *ids.rbegin() + 1;
            count = count > 0 ? std::max(count, info_count) : info_count;
        }
    }
    return std::clamp(count > 0 ? count : 1, 1, 15);
}

struct RawNozzleRackState
{
    bool present = false;
    std::string id = "rack-0";
    std::string kind = "shared";
    std::string position = "unknown";
    std::string state = "unknown";
    std::optional<bool> calibrated;
    struct Position
    {
        int id = 0;
        bool occupied = false;
        std::optional<int> nozzle_id;
        std::optional<bool> connected;
    };
    std::vector<Position> positions;
};

std::optional<int> raw_rack_address(const RawNozzleRackState& rack,
                                    const json& entry, int id)
{
    if (!rack.present)
        return std::nullopt;
    if (rack.kind == "direct") {
        if (const auto addr = read_int_field(entry, "addr_id", 0, 15))
            return static_cast<int>(*addr);
    }
    if (id >= 16 && id <= 31)
        return id - 16;
    return std::nullopt;
}

RawNozzleRackState translate_raw_nozzle_rack(const json& raw)
{
    RawNozzleRackState rack;
    const auto device_it = raw.find("device");
    if (device_it == raw.end() || !device_it->is_object())
        return rack;
    const auto holder_it = device_it->find("holder");
    if (holder_it == device_it->end() || !holder_it->is_object())
        return rack;
    const json& holder = *holder_it;
    rack.present = true;
    if (const auto id = raw_string_field(holder, "id"); id && !id->empty())
        rack.id = *id;

    const auto info2 = read_int_field(holder, "info2", 0, 0xFFFFFFFFll);
    const int  rack_type = info2 ? bit_value(static_cast<unsigned int>(*info2), 1, 4) : 0;
    rack.kind = rack_type > 0 ? "direct" : "shared";

    if (const auto position = raw_string_field(holder, "pos");
        position && (*position == "center" || *position == "a_top" || *position == "b_top" ||
                     *position == "unknown")) {
        rack.position = *position;
    } else if (const auto pos = read_int_field(holder, "pos", 0, 3)) {
        switch (*pos) {
        case 1: rack.position = "a_top"; break;
        case 2: rack.position = "b_top"; break;
        case 3: rack.position = "center"; break;
        default: rack.position = "unknown"; break;
        }
    }

    if (const auto state = raw_string_field(holder, "stat");
        state && (*state == "idle" || *state == "centering_nozzle" || *state == "centering_tool" ||
                  *state == "calibrating" || *state == "cutting" || *state == "unlocking" ||
                  *state == "lifting" || *state == "placing" || *state == "picking" ||
                  *state == "locking" || *state == "unknown")) {
        rack.state = *state;
    } else if (const auto stat = read_int_field(holder, "stat", 0, 9)) {
        static const char* states[] = {"idle", "centering_nozzle", "centering_tool", "calibrating",
                                       "cutting", "unlocking", "lifting", "placing", "picking", "locking"};
        rack.state = states[*stat];
    }

    if (info2) {
        rack.calibrated = (static_cast<unsigned int>(*info2) & 1u) != 0;
    } else if (const auto info = read_int_field(holder, "info", 0, 1)) {
        rack.calibrated = *info == 1;
    }

    std::optional<unsigned long long> exist_bits;
    const json* nozzle = nullptr;
    if (const auto nozzle_it = device_it->find("nozzle");
        nozzle_it != device_it->end() && nozzle_it->is_object()) {
        nozzle = &*nozzle_it;
        if (const auto exist_it = nozzle->find("exist"); exist_it != nozzle->end()) {
            try {
                if (exist_it->is_number_unsigned())
                    exist_bits = exist_it->get<unsigned long long>();
                else if (exist_it->is_number_integer() && exist_it->get<long long>() >= 0)
                    exist_bits = static_cast<unsigned long long>(exist_it->get<long long>());
            } catch (...) {
            }
        }
    }

    std::set<int> mounted;
    if (const auto ext_it = device_it->find("extruder");
        ext_it != device_it->end() && ext_it->is_object()) {
        if (const auto info_it = ext_it->find("info"); info_it != ext_it->end() && info_it->is_array()) {
            for (const json& tool : *info_it) {
                if (!tool.is_object())
                    continue;
                const auto raw_info = read_int_field(tool, "info", 0, 0xFFFFFFFFll);
                if (!raw_info || (bit_value(static_cast<unsigned int>(*raw_info), 3) == 0))
                    continue;
                if (const auto hnow = read_int_field(tool, "hnow", 0, 63))
                    mounted.insert(static_cast<int>(*hnow));
            }
        }
    }

    std::map<int, std::optional<int>> dock_nozzle;
    int max_position = -1;
    if (nozzle) {
        if (const auto info_it = nozzle->find("info"); info_it != nozzle->end() && info_it->is_array()) {
            for (const json& entry : *info_it) {
                if (!entry.is_object())
                    continue;
                const auto id = read_int_field(entry, "id", 0, 63);
                if (!id || ((*id < 16 || *id > 31) &&
                            !mounted.count(static_cast<int>(*id))))
                    continue;
                const auto addr = raw_rack_address(rack, entry, static_cast<int>(*id));
                if (!addr)
                    continue;
                const int position = *addr;
                max_position = std::max(max_position, position);
                bool present = true;
                if (exist_bits)
                    present = ((*exist_bits >> static_cast<unsigned>(*id)) & 1ULL) != 0;
                if (present && mounted.count(static_cast<int>(*id)) == 0)
                    dock_nozzle[position] = static_cast<int>(*id);
                else
                    dock_nozzle.try_emplace(position, std::nullopt);
            }
        }
    }
    const auto hc = nozzle && rack.kind == "direct"
        ? read_packed_u32_field(*nozzle, "hc")
        : std::nullopt;
    for (int pos = 0; pos <= max_position; ++pos) {
        RawNozzleRackState::Position position;
        position.id = pos;
        if (const auto it = dock_nozzle.find(pos); it != dock_nozzle.end() && it->second) {
            position.occupied = true;
            position.nozzle_id = it->second;
        }
        if (hc)
            position.connected = bit_value(*hc, pos) != 0;
        rack.positions.push_back(position);
    }
    return rack;
}

json raw_nozzle_rack_status_json(const RawNozzleRackState& rack)
{
    json out = json{{"id", rack.id}, {"position", rack.position}, {"state", rack.state}};
    if (rack.calibrated)
        out["calibrated"] = *rack.calibrated;
    json positions = json::array();
    for (const auto& position : rack.positions) {
        json item = json{{"id", position.id}, {"occupied", position.occupied}};
        if (position.occupied && position.nozzle_id)
            item["nozzle_id"] = *position.nozzle_id;
        if (position.connected.has_value())
            item["connected"] = *position.connected;
        positions.push_back(std::move(item));
    }
    out["positions"] = std::move(positions);
    return out;
}

json project_tray(const json& raw_tray, bool external)
{
    json tray = json::object();
    if (!raw_tray.is_object())
        return tray;
    const auto id_it = raw_tray.find("id");
    const auto id    = id_it == raw_tray.end() ? std::nullopt
                                                : numeric_id_string(*id_it, external ? 241 : 0, external ? 255 : 63);
    if (!id)
        return json();
    tray["id"] = *id;

    const auto raw_type = raw_string_field(raw_tray, "tray_type");
    const auto raw_info = raw_string_field(raw_tray, "tray_info_idx");
    const bool material_less = (!raw_type || raw_type->empty()) && (!raw_info || raw_info->empty());

    // A canonical empty slot carries the required slot fields: state 0 forces it even over stale
    // merged material, and a material-less record with explicit clear fields is one too. A bare
    // material-less record with no explicit empty signal is an unknown id instead. An external
    // spool holder cannot sense a spool, so empty material data there always means unknown
    // contents: only the id (plus RFID state and a placeholder marker) is reported.
    bool canonical_empty = false;
    if (external) {
        if (material_less) {
            if (const auto value = raw_string_field(raw_tray, "rfid_state");
                value && (*value == "reading" || *value == "done"))
                tray["rfid_state"] = *value;
            if (const auto placeholder_it = raw_tray.find("tray_slot_placeholder");
                placeholder_it != raw_tray.end())
                tray["tray_slot_placeholder"] = *placeholder_it;
            return tray;
        }
    } else if (const auto state = raw_tray_state_value(raw_tray, 0, std::numeric_limits<int>::max());
               state && *state == 0) {
        canonical_empty = true;
    } else if (material_less) {
        if (!raw_tray_explicit_empty(raw_tray))
            return tray;
        canonical_empty = true;
    }
    if (canonical_empty) {
        tray["tray_type"]     = "";
        tray["tray_info_idx"] = "";
        tray["tray_color"]    = "00000000";
        tray["nozzle_temp_min"] = "0";
        tray["nozzle_temp_max"] = "0";
        tray["tag_uid"]         = "0000000000000000";
        tray["setting_id"]      = "";
        if (const auto value = raw_string_field(raw_tray, "rfid_state");
            value && (*value == "reading" || *value == "done"))
            tray["rfid_state"] = *value;
        if (const auto placeholder_it = raw_tray.find("tray_slot_placeholder");
            placeholder_it != raw_tray.end())
            tray["tray_slot_placeholder"] = *placeholder_it;
        return tray;
    }

    tray["tray_type"]     = raw_type.value_or("");
    tray["tray_info_idx"] = raw_info.value_or("");
    if (auto color = raw_string_field(raw_tray, "tray_color"); color && is_hex_digits_of_length(*color, 8))
        tray["tray_color"] = *color;
    for (const char* key : {"nozzle_temp_min", "nozzle_temp_max"}) {
        if (const auto value = raw_string_field(raw_tray, key); value && is_decimal_string(*value))
            tray[key] = *value;
        else
            tray[key] = "0";
    }
    if (auto tag = raw_string_field(raw_tray, "tag_uid"); tag && is_hex_digits_of_length(*tag, 16))
        tray["tag_uid"] = *tag;
    else
        tray["tag_uid"] = "0000000000000000";
    tray["setting_id"] = raw_string_field(raw_tray, "setting_id").value_or("");

    static const std::array<const char*, 10> string_fields = {
        "tray_sub_brands", "tray_weight", "tray_diameter", "tray_temp", "tray_time",
        "bed_temp", "bed_temp_type", "tray_uuid", "xcam_info", "rfid_state"};
    for (const char* key : string_fields) {
        if (const auto value = raw_string_field(raw_tray, key))
            tray[key] = *value;
    }
    if (const auto value = raw_string_field(raw_tray, "rfid_state");
        value && *value != "reading" && *value != "done")
        tray.erase("rfid_state");
    if (const auto remain = read_int_field(raw_tray, "remain", -1, 100))
        tray["remain"] = static_cast<int>(*remain);
    if (const auto measured = raw_bool_field(raw_tray, "remain_measured"))
        tray["remain_measured"] = *measured;
    if (const auto ctype = read_int_field(raw_tray, "ctype", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()))
        tray["ctype"] = static_cast<int>(*ctype);
    if (const auto cols_it = raw_tray.find("cols"); cols_it != raw_tray.end() && cols_it->is_array()) {
        json cols = json::array();
        for (const json& color : *cols_it)
            if (color.is_string() && is_hex_digits_of_length(color.get<std::string>(), 8))
                cols.push_back(color);
        if (!cols.empty())
            tray["cols"] = std::move(cols);
    }
    for (const char* key : {"k", "n"}) {
        const auto it = raw_tray.find(key);
        if (it != raw_tray.end() && it->is_number())
            tray[key] = *it;
    }
    if (const auto cali = read_int_field(raw_tray, "cali_idx", std::numeric_limits<int>::min(), std::numeric_limits<int>::max()))
        tray["cali_idx"] = static_cast<int>(*cali);
    if (const auto placeholder_it = raw_tray.find("tray_slot_placeholder");
        placeholder_it != raw_tray.end())
        tray["tray_slot_placeholder"] = *placeholder_it;
    return tray;
}

json project_unit(const json& raw_unit)
{
    json unit = json::object();
    if (!raw_unit.is_object())
        return unit;
    const auto id_it = raw_unit.find("id");
    const auto id    = id_it == raw_unit.end() ? std::nullopt : numeric_id_string(*id_it, 0, 239);
    if (!id)
        return json();
    unit["id"] = *id;

    json trays = json::array();
    if (const auto trays_it = raw_unit.find("tray"); trays_it != raw_unit.end() && trays_it->is_array()) {
        for (const json& raw_tray : *trays_it) {
            json tray = project_tray(raw_tray, false);
            if (tray.is_object() && tray.contains("id"))
                trays.push_back(std::move(tray));
        }
    }
    unit["tray"] = std::move(trays);

    if (const auto tool_now = read_int_field(raw_unit, "tool_now", 0, 14))
        unit["tool_now"] = static_cast<int>(*tool_now);
    if (const auto value = raw_string_field(raw_unit, "temp"))
        unit["temp"] = *value;
    if (const auto humidity = canonical_humidity_level(raw_unit))
        unit["humidity"] = *humidity;
    if (const auto value = raw_string_field(raw_unit, "humidity_raw"))
        unit["humidity_raw"] = *value;
    if (const auto value = read_int_field(raw_unit, "dry_time", 0, std::numeric_limits<int>::max()))
        unit["dry_time"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw_unit, "dry_status", 0, 6))
        unit["dry_status"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw_unit, "dry_sub_status", 0, 2))
        unit["dry_sub_status"] = static_cast<int>(*value);
    if (const auto setting_it = raw_unit.find("dry_setting"); setting_it != raw_unit.end() && setting_it->is_object()) {
        json setting = json::object();
        for (const char* key : {"dry_filament"}) {
            if (const auto value = raw_string_field(*setting_it, key))
                setting[key] = *value;
        }
        if (const auto value = read_int_field(*setting_it, "dry_temperature",
                                              std::numeric_limits<int>::min(), std::numeric_limits<int>::max()))
            setting["dry_temperature"] = static_cast<int>(*value);
        if (const auto value = read_int_field(*setting_it, "dry_duration", 0, std::numeric_limits<int>::max()))
            setting["dry_duration"] = static_cast<int>(*value);
        if (!setting.empty())
            unit["dry_setting"] = std::move(setting);
    }
    if (const auto reasons_it = raw_unit.find("dry_sf_reason");
        reasons_it != raw_unit.end() && reasons_it->is_array()) {
        json reasons = json::array();
        for (const json& reason : *reasons_it) {
            const auto value = read_int_json(reason, 0, 10);
            if (!value)
                continue;
            const int code = static_cast<int>(*value);
            if (code == 0 || code == 1 || code == 2 || code == 3 || code == 4 || code == 6 || code == 7 || code == 8 ||
                code == 10)
                reasons.push_back(code);
        }
        unit["dry_sf_reason"] = std::move(reasons);
    }

    // Drying state fields can be packed in the vendor unit info string; translate only the
    // documented named states, never the packed string itself.
    if (const auto info_bits = read_hex_bits(raw_unit, "info", 64)) {
        if (!unit.contains("dry_status")) {
            const int status = info_bits->bit(4, 4);
            if (status >= 0 && status <= 6)
                unit["dry_status"] = status;
        }
        if (!unit.contains("dry_sub_status")) {
            const int sub = info_bits->bit(22, 2);
            if (sub >= 0 && sub <= 2 && sub != 0)
                unit["dry_sub_status"] = sub;
        }
        for (int fan = 0; fan < 2; ++fan) {
            const int raw_state = info_bits->bit(fan == 0 ? 18 : 20, 2);
            if (raw_state == 0)
                unit[fan == 0 ? "dry_fan1_on" : "dry_fan2_on"] = false;
            else if (raw_state == 1)
                unit[fan == 0 ? "dry_fan1_on" : "dry_fan2_on"] = true;
        }
    }
    if (const auto zone_it = raw_unit.find("zone_info"); zone_it != raw_unit.end() && zone_it->is_array()) {
        json zones = json::array();
        for (const json& raw_zone : *zone_it) {
            if (!raw_zone.is_object())
                continue;
            const auto zone_id = read_int_field(raw_zone, "zone_id", 0, std::numeric_limits<int>::max());
            if (!zone_id)
                continue;
            json zone = json{{"zone_id", static_cast<int>(*zone_id)}};
            if (const auto value = raw_string_field(raw_zone, "temp"))
                zone["temp"] = *value;
            if (const auto humidity = canonical_humidity_level(raw_zone))
                zone["humidity"] = *humidity;
            if (const auto value = raw_string_field(raw_zone, "humidity_raw"))
                zone["humidity_raw"] = *value;
            for (const auto& [key, max_value] : std::initializer_list<std::pair<const char*, int>>{
                     {"dry_time", std::numeric_limits<int>::max()}, {"dry_status", 6}, {"dry_sub_status", 2}}) {
                if (const auto value = read_int_field(raw_zone, key, 0, max_value))
                    zone[key] = static_cast<int>(*value);
            }
            if (const auto setting_it = raw_zone.find("dry_setting");
                setting_it != raw_zone.end() && setting_it->is_object()) {
                json setting = json::object();
                if (const auto value = raw_string_field(*setting_it, "dry_filament"))
                    setting["dry_filament"] = *value;
                if (const auto value = read_int_field(*setting_it, "dry_temperature",
                                                      std::numeric_limits<int>::min(), std::numeric_limits<int>::max()))
                    setting["dry_temperature"] = static_cast<int>(*value);
                if (const auto value = read_int_field(*setting_it, "dry_duration", 0, std::numeric_limits<int>::max()))
                    setting["dry_duration"] = static_cast<int>(*value);
                if (!setting.empty())
                    zone["dry_setting"] = std::move(setting);
            }
            if (const auto reasons_it = raw_zone.find("dry_sf_reason");
                reasons_it != raw_zone.end() && reasons_it->is_array()) {
                json reasons = json::array();
                for (const json& reason : *reasons_it) {
                    const auto value = read_int_json(reason, 0, 10);
                    if (!value)
                        continue;
                    const int code = static_cast<int>(*value);
                    if (code == 0 || code == 1 || code == 2 || code == 3 || code == 4 || code == 6 || code == 7 ||
                        code == 8 || code == 10)
                        reasons.push_back(code);
                }
                zone["dry_sf_reason"] = std::move(reasons);
            }
            zones.push_back(std::move(zone));
        }
        unit["zone_info"] = std::move(zones);
    }
    return unit;
}

void project_slot_group(const json& raw, json& rack_feeds, json& print_out)
{
    const auto raw_ams_it = raw.find("ams");
    const bool has_ams_object = raw_ams_it != raw.end() && raw_ams_it->is_object();
    const bool has_slot_group = has_ams_object || raw.contains("vir_slot") || raw.contains("vt_tray");
    if (!has_slot_group)
        return;

    const auto cfg = read_hex_bits(raw, "cfg", 64);
    const auto home = read_packed_u32_field(raw, "home_flag");

    json ams = json::object();
    json units = json::array();
    if (has_ams_object) {
        if (const auto units_it = raw_ams_it->find("ams"); units_it != raw_ams_it->end() && units_it->is_array()) {
            for (const json& raw_unit : *units_it) {
                json unit = project_unit(raw_unit);
                if (unit.is_object() && unit.contains("id"))
                    units.push_back(std::move(unit));
            }
        }
        if (const auto value = read_int_field(*raw_ams_it, "cali_stat", std::numeric_limits<int>::min(),
                                              std::numeric_limits<int>::max()))
            ams["cali_stat"] = static_cast<int>(*value);
        if (const auto value = read_int_field(*raw_ams_it, "version", std::numeric_limits<int>::min(),
                                              std::numeric_limits<int>::max()))
            ams["version"] = static_cast<int>(*value);
        if (const auto cfs_it = raw_ams_it->find("cfs"); cfs_it != raw_ams_it->end() && cfs_it->is_array()) {
            json cfs = json::array();
            for (const json& value : *cfs_it)
                if (value.is_number_integer()) {
                    const auto parsed = read_int_json(value, 2, 8);
                    if (parsed)
                        cfs.push_back(static_cast<int>(*parsed));
                }
            ams["cfs"] = std::move(cfs);
        }
        if (const auto backup_it = raw_ams_it->find("backup_groups");
            backup_it != raw_ams_it->end() && backup_it->is_array()) {
            json             groups = json::array();
            std::set<std::string> tools;
            for (const json& raw_group : *backup_it) {
                if (!raw_group.is_object())
                    continue;
                const auto tool_id = raw_string_field(raw_group, "tool_id");
                if (!tool_id || !canonical_tool_index(*tool_id) || !tools.insert(*tool_id).second)
                    continue;
                const auto slots_it = raw_group.find("slots");
                if (slots_it == raw_group.end() || !slots_it->is_array())
                    continue;
                json             slots = json::array();
                std::set<std::string> seen_slots;
                for (const json& raw_slot : *slots_it) {
                    if (!raw_slot.is_object())
                        continue;
                    const auto ams_id = read_int_field(raw_slot, "ams_id", 0, 255);
                    const auto slot_id = read_int_field(raw_slot, "slot_id", 0, 63);
                    if (!ams_id || !slot_id)
                        continue;
                    if (*ams_id == 240 || (*ams_id >= 241 && *slot_id != 0))
                        continue;
                    const std::string key = std::to_string(*ams_id) + ":" + std::to_string(*slot_id);
                    if (!seen_slots.insert(key).second)
                        continue;
                    slots.push_back(json{{"ams_id", static_cast<int>(*ams_id)},
                                         {"slot_id", static_cast<int>(*slot_id)}});
                }
                if (slots.size() >= 2)
                    groups.push_back(json{{"tool_id", *tool_id}, {"slots", std::move(slots)}});
            }
            ams["backup_groups"] = std::move(groups);
        }
    }
    if (has_ams_object) {
        ams["ams"] = std::move(units);
        auto read_bool_ams = [&](const char* key) -> std::optional<bool> {
            if (const auto value = raw_bool_field(*raw_ams_it, key))
                return value;
            return std::nullopt;
        };
        if (const auto value = first_bool({read_bool_ams("insert_flag"),
                                           cfg ? std::optional<bool>(cfg->bit(0) != 0) : std::nullopt}))
            ams["insert_flag"] = *value;
        if (const auto value = first_bool({read_bool_ams("power_on_flag"),
                                           cfg ? std::optional<bool>(cfg->bit(1) != 0) : std::nullopt}))
            ams["power_on_flag"] = *value;
        if (const auto value = first_bool({read_bool_ams("calibrate_remain_flag"),
                                           cfg ? std::optional<bool>(cfg->bit(17) != 0) : std::nullopt,
                                           home ? std::optional<bool>(bit_value(*home, 7) != 0) : std::nullopt}))
            ams["calibrate_remain_flag"] = *value;
        print_out["ams"] = std::move(ams);
    }

    const int tool_count = infer_raw_tool_count(raw);
    json vir_slot = json::array();
    std::set<std::string> seen_ids;
    const auto add_external_tray = [&](json tray, bool single_vt_tray) {
        if (!tray.is_object() || !tray.contains("id") || !tray["id"].is_string())
            return;
        std::string id = tray["id"].get<std::string>();
        if (single_vt_tray) {
            // Bambu's vt_tray is always the tool-0 spool holder, however its vendor id is numbered.
            id = "255";
        } else {
            const auto parsed = parse_int_string(id, 241, 255);
            if (!parsed)
                return;
            if (rack_feeds.is_object() && 255 - *parsed >= tool_count) {
                if (seen_ids.insert(id).second)
                    rack_feeds["holders"].push_back(std::move(tray));
                return;
            }
            if (tool_count <= 1 && *parsed == 254) {
                id = "255"; // legacy single-tool vendor external id
            } else {
                const int tool = 255 - *parsed;
                if (tool < 0 || tool >= tool_count)
                    return;
            }
        }
        tray["id"] = id;
        if (!seen_ids.insert(id).second)
            return;
        vir_slot.push_back(std::move(tray));
    };
    if (const auto vir_it = raw.find("vir_slot"); vir_it != raw.end() && vir_it->is_array()) {
        for (const json& raw_tray : *vir_it)
            add_external_tray(project_tray(raw_tray, true), false);
    }
    if (const auto vt_it = raw.find("vt_tray"); vt_it != raw.end() && vt_it->is_object()) {
        // Bambu's vt_tray is always the tool-0 spool holder, however its vendor id is numbered
        // (or absent in legacy reports).
        json vt_tray = *vt_it;
        vt_tray["id"] = "255";
        add_external_tray(project_tray(vt_tray, true), true);
    }
    // Only holders the report actually carries become canonical vir_slot entries; an unreported
    // external spool holder is not synthesized for every tool.
    print_out["vir_slot"] = std::move(vir_slot);
}

std::optional<std::string> map_xcam_sensitivity(int code)
{
    switch (code) {
    case 0: return "low";
    case 1: return "medium";
    case 2: return "high";
    default: return std::nullopt;
    }
}

std::optional<std::string> map_halt_sensitivity(int code)
{
    // Top-level cfg bits 13-14: 0 is the vendor's never_halt state, 1..3 low/medium/high.
    switch (code) {
    case 1: return "low";
    case 2: return "medium";
    case 3: return "high";
    default: return std::nullopt;
    }
}

void project_xcam(const json& raw, const json& cfg_bits, json& print_out)
{
    const auto xcam_it = raw.find("xcam");
    const json* xcam   = xcam_it != raw.end() && xcam_it->is_object() ? &*xcam_it : nullptr;
    const bool xcam_present = xcam_it != raw.end();
    json out = json::object();

    const auto valid_sensitivity = [](const std::string& value) {
        return value == "low" || value == "medium" || value == "high";
    };

    if (xcam) {
        if (const auto value = raw_bool_field(*xcam, "printing_monitor"))
            out["printing_monitor"] = *value;
        else if (const auto value = raw_bool_field(*xcam, "spaghetti_detector"))
            out["printing_monitor"] = *value;
        for (const char* key : {"first_layer_inspector", "buildplate_marker_detector", "print_halt",
                                "pileup_detector", "clump_detector", "airprint_detector",
                                "plate_offset_switch", "fod_check", "model_movement_check"})
            if (const auto value = raw_bool_field(*xcam, key))
                out[key] = *value;
        if (const auto value = raw_string_field(*xcam, "halt_print_sensitivity");
            value && valid_sensitivity(*value))
            out["halt_print_sensitivity"] = *value;
        for (const char* key : {"pileup_detector_sensitivity", "clump_detector_sensitivity",
                                "airprint_detector_sensitivity"}) {
            const auto it = xcam->find(key);
            if (it == xcam->end())
                continue;
            if (it->is_null()) {
                out[key] = nullptr;
            } else if (it->is_string()) {
                const std::string& value = it->get_ref<const std::string&>();
                if (valid_sensitivity(value))
                    out[key] = value;
            }
        }

        const auto cfg_it = xcam->find("cfg");
        if (cfg_it != xcam->end()) {
            const auto xcam_cfg = read_packed_u32(*cfg_it);
            if (xcam_cfg) {
                const auto set_bool_fallback = [&](const char* key, int state_bit) {
                    if (!out.contains(key))
                        out[key] = bit_value(*xcam_cfg, state_bit) != 0;
                };
                const auto set_detector_fallback = [&](const char* state_key, const char* sens_key, int state_bit,
                                                       int sens_bit) {
                    if (!out.contains(state_key))
                        out[state_key] = bit_value(*xcam_cfg, state_bit) != 0;
                    if (!out.contains(sens_key)) {
                        if (const auto sensitivity = map_xcam_sensitivity(bit_value(*xcam_cfg, sens_bit, 2)))
                            out[sens_key] = *sensitivity;
                        else
                            out[sens_key] = nullptr;
                    }
                };
                // The spaghetti detector is read from these bits alone: the named fields beside them are the
                // older AI monitoring's, and their sensitivity may differ.
                set_detector_fallback("spaghetti_detector", "spaghetti_detector_sensitivity", 7, 8);
                set_bool_fallback("printing_monitor", 7);
                if (!out.contains("halt_print_sensitivity")) {
                    if (const auto sensitivity = map_xcam_sensitivity(bit_value(*xcam_cfg, 8, 2)))
                        out["halt_print_sensitivity"] = *sensitivity;
                }
                set_detector_fallback("pileup_detector", "pileup_detector_sensitivity", 10, 11);
                set_detector_fallback("clump_detector", "clump_detector_sensitivity", 13, 14);
                set_detector_fallback("airprint_detector", "airprint_detector_sensitivity", 16, 17);
                set_bool_fallback("plate_offset_switch", 20);
                set_bool_fallback("fod_check", 21);
                set_bool_fallback("model_movement_check", 22);
            } else {
                // Invalid xcam.cfg clears derived detector states and sensitivities; raw named fields win.
                for (const char* key : {"pileup_detector", "clump_detector", "airprint_detector",
                                        "plate_offset_switch", "fod_check", "model_movement_check"})
                    if (!out.contains(key))
                        out[key] = false;
                for (const char* key : {"pileup_detector_sensitivity", "clump_detector_sensitivity",
                                        "airprint_detector_sensitivity"})
                    if (!out.contains(key))
                        out[key] = nullptr;
            }
        }
    } else if (xcam_present) {
        for (const char* key : {"pileup_detector", "clump_detector", "airprint_detector",
                                "plate_offset_switch", "fod_check", "model_movement_check"})
            out[key] = false;
        for (const char* key : {"pileup_detector_sensitivity", "clump_detector_sensitivity",
                                "airprint_detector_sensitivity"})
            out[key] = nullptr;
        out["printing_monitor"] = false;
    }

    (void) cfg_bits;
    if (!out.contains("halt_print_sensitivity")) {
        // The top-level cfg bitfield carries the legacy sensitivity/never_halt choice.
        if (const auto cfg = read_hex_bits(raw, "cfg", 64)) {
            const int code = cfg->bit(13, 2);
            if (code == 0) {
                out["print_halt"] = false;
            } else if (const auto sensitivity = map_halt_sensitivity(code)) {
                out["halt_print_sensitivity"] = *sensitivity;
            }
        }
    }
    if (!out.empty() || xcam_present)
        print_out["xcam"] = std::move(out);
}

std::optional<std::string> safe_url_or_empty(const std::string& url, bool allow_rtsp)
{
    if (url.empty())
        return std::nullopt;
    const std::string trimmed = url;
    if (trimmed.find("://") == std::string::npos)
        return std::nullopt;
    const std::size_t scheme_end = trimmed.find("://");
    std::string scheme = trimmed.substr(0, scheme_end);
    for (char& c : scheme)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (!(scheme == "http" || scheme == "https" || (allow_rtsp && (scheme == "rtsp" || scheme == "rtsps"))))
        return std::nullopt;
    const std::string rest = trimmed.substr(scheme_end + 3);
    const std::size_t authority_end = rest.find_first_of("/?#");
    const std::string authority = rest.substr(0, authority_end);
    if (authority.empty() || authority.find('@') != std::string::npos)
        return std::nullopt;
    std::string host = authority;
    if (!host.empty() && host.front() == '[') {
        const std::size_t close = host.find(']');
        host = close == std::string::npos ? std::string() : host.substr(1, close - 1);
    } else {
        const std::size_t colon = host.find(':');
        if (colon != std::string::npos)
            host = host.substr(0, colon);
    }
    for (char& c : host)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (host.empty() || host == "localhost" || host == "::1" || host == "::" || host == "0.0.0.0" ||
        host.rfind("127.", 0) == 0)
        return std::nullopt;
    // Credential-shaped query keys are never advertised; the Printer's own query keys are
    // unknown to this adapter, so a query string is rejected when it names any common credential.
    static const std::array<const char*, 10> credential_keys = {"token", "accesstoken", "password", "passwd",
                                                                "pass", "pwd", "apikey", "secret", "auth",
                                                                "session"};
    const std::size_t query_start = trimmed.find('?');
    if (query_start != std::string::npos) {
        const std::string query = trimmed.substr(query_start + 1);
        std::size_t pos = 0;
        while (pos <= query.size()) {
            const std::size_t amp = query.find('&', pos);
            const std::string pair = query.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
            const std::size_t eq = pair.find('=');
            std::string key = pair.substr(0, eq);
            for (char& c : key)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            for (const char* bad : credential_keys)
                if (key == bad)
                    return std::nullopt;
            if (amp == std::string::npos)
                break;
            pos = amp + 1;
        }
    }
    return trimmed;
}

void project_ipcam(const json& raw, const json& profile_print, const json& stat_bits, const json& home_bits,
                   json& print_out)
{
    // Vendor transport fields (liveview/file, stream_url, tutk_server, agora_service, brtc_service,
    // bs_state, mode_bits, tl_store_*, laser_preview_res) are intentionally dropped: they are not
    // OPCP canonical status and some carry transport or session identifiers. A stream_url is only
    // advertised when it arrives as a verified ipcam.streams entry with a usable LAN URL.
    const auto raw_it = raw.find("ipcam");
    const json* raw_ipcam = raw_it != raw.end() && raw_it->is_object() ? &*raw_it : nullptr;
    const auto profile_it = profile_print.find("ipcam");
    const json* profile_ipcam = profile_it != profile_print.end() && profile_it->is_object() ? &*profile_it : nullptr;
    const auto cfg = read_hex_bits(raw, "cfg", 64);
    json out = json::object();

    if (raw_ipcam) {
        if (const auto value = raw_string_field(*raw_ipcam, "ipcam_dev"))
            out["ipcam_dev"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "ipcam_record");
            value && (*value == "enable" || *value == "disable"))
            out["ipcam_record"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "timelapse");
            value && (*value == "enable" || *value == "disable"))
            out["timelapse"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "resolution");
            value && (*value == "720p" || *value == "1080p"))
            out["resolution"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "virtual_camera");
            value && (*value == "enabled" || *value == "disabled"))
            out["virtual_camera"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "cap_pic");
            value && (*value == "enable" || *value == "disable"))
            out["cap_pic"] = *value;
        if (const auto value = raw_string_field(*raw_ipcam, "cap_pic_enable");
            value && (*value == "enable" || *value == "disable"))
            out["cap_pic"] = *value;
        if (const auto value = raw_bool_field(*raw_ipcam, "recording"))
            out["recording"] = *value;
        for (const char* key : {"flip_h", "flip_v"})
            if (const auto value = raw_bool_field(*raw_ipcam, key))
                out[key] = *value;
        if (const auto value = read_int_field(*raw_ipcam, "rotation", 0, 270)) {
            const int rotation = static_cast<int>(*value);
            if (rotation == 0 || rotation == 90 || rotation == 180 || rotation == 270)
                out["rotation"] = rotation;
        }
        if (const auto supported_it = raw_ipcam->find("resolution_supported");
            supported_it != raw_ipcam->end() && supported_it->is_array()) {
            json supported = json::array();
            for (const json& value : *supported_it)
                if (value.is_string() && (value.get_ref<const std::string&>() == "720p" ||
                                          value.get_ref<const std::string&>() == "1080p"))
                    supported.push_back(value);
            if (!supported.empty())
                out["resolution_supported"] = std::move(supported);
        }
        if (const auto streams_it = raw_ipcam->find("streams");
            streams_it != raw_ipcam->end() && streams_it->is_array()) {
            json streams = json::array();
            for (const json& entry : *streams_it) {
                if (!entry.is_object())
                    continue;
                const auto mode = raw_string_field(entry, "mode");
                const auto url  = raw_string_field(entry, "url");
                if (!mode || !url)
                    continue;
                if (*mode != "rtsp" && *mode != "http" && *mode != "http_snapshot")
                    continue;
                const auto safe = safe_url_or_empty(*url, *mode == "rtsp");
                if (!safe)
                    continue;
                streams.push_back(json{{"mode", *mode}, {"url", *safe}});
            }
            out["streams"] = std::move(streams);
        }
        if (const auto rtsp = raw_string_field(*raw_ipcam, "rtsp_url")) {
            const auto safe = safe_url_or_empty(*rtsp, true);
            if (safe)
                out["rtsp_url"] = *safe;
        }
    }
    if (profile_ipcam) {
        if (!out.contains("resolution_supported")) {
            if (const auto supported_it = profile_ipcam->find("resolution_supported");
                supported_it != profile_ipcam->end() && supported_it->is_array()) {
                json supported = json::array();
                for (const json& value : *supported_it)
                    if (value.is_string() && (value.get_ref<const std::string&>() == "720p" ||
                                              value.get_ref<const std::string&>() == "1080p"))
                        supported.push_back(value);
                if (!supported.empty())
                    out["resolution_supported"] = std::move(supported);
            }
        }
        if (!out.contains("virtual_camera")) {
            if (const auto value = raw_string_field(*profile_ipcam, "virtual_camera");
                value && (*value == "enabled" || *value == "disabled"))
                out["virtual_camera"] = *value;
        }
    }
    if (raw_ipcam || profile_ipcam || cfg) {
        if (!out.contains("ipcam_record")) {
            if (cfg) {
                const int bit = cfg->bit(3);
                if (bit == 0 || bit == 1)
                    out["ipcam_record"] = bit == 1 ? "enable" : "disable";
            }
        }
        if (!out.contains("timelapse")) {
            if (cfg) {
                const int bit = cfg->bit(5);
                if (bit == 0 || bit == 1)
                    out["timelapse"] = bit == 1 ? "enable" : "disable";
            }
        }
        if (!out.contains("resolution")) {
            if (cfg) {
                const int bit = cfg->bit(4);
                if (bit == 0 || bit == 1)
                    out["resolution"] = bit == 1 ? "1080p" : "720p";
            }
        }
        if (!out.contains("cap_pic")) {
            if (cfg) {
                const int value = cfg->bit(38, 2);
                if (value == 1)
                    out["cap_pic"] = "disable";
                else if (value == 2)
                    out["cap_pic"] = "enable";
            }
        }
    }
    if (!out.contains("recording")) {
        if (const auto stat = read_hex_bits(raw, "stat", 64)) {
            const int bit = stat->bit(7);
            if (bit == 0 || bit == 1)
                out["recording"] = bit == 1;
        } else if (const auto home = read_packed_u32_field(raw, "home_flag")) {
            out["recording"] = bit_value(*home, 5) != 0;
        }
    }
    (void) stat_bits;
    (void) home_bits;
    if (!out.empty())
        print_out["ipcam"] = std::move(out);
}

std::optional<std::string> canonical_airflow_function(const std::string& value)
{
    static const std::set<std::string> allowed = {"controller", "recirculation", "filter",
                                                  "chamber_damper", "recirculation_damper",
                                                  "top_damper", "other"};
    return allowed.count(value) ? std::optional<std::string>(value) : std::nullopt;
}

bool is_fixed_vendor_airflow_index(int index)
{
    // Heatbreak, part-cooling, auxiliary and chamber-exhaust fans are fixed fan controls and stay
    // out of device.airflow.parts even when a mode policy names them.
    return index == 0 || index == 1 || index == 2 || index == 3 || index == 4 || index == 10;
}

std::optional<std::string> map_vendor_airflow_function(int func)
{
    if (is_fixed_vendor_airflow_index(func))
        return std::nullopt;
    switch (func) {
    case 5: return "controller";
    case 6: return "recirculation";
    case 11: return "filter";
    case 12: return "chamber_damper";
    case 13: return "recirculation_damper";
    case 14: return "top_damper";
    case 15: return "other";
    default: return std::nullopt;
    }
}

std::optional<std::string> map_legacy_airduct_part_function(int raw_func, int raw_id)
{
    // Legacy airduct parts pack the actuator type in the low nibble and the AIR_FUN part index
    // above it. The raw func can disagree with that index: H2D/H2C report the recirculation fan as
    // packed id 96 (part index 6) with func 3 or 4. Keep fixed packed part indices out of the
    // canonical parts, then prefer a non-fixed raw func and finally the packed part index.
    const int legacy_part_index = bit_value(static_cast<unsigned long long>(raw_id), 4, 8);
    if (is_fixed_vendor_airflow_index(legacy_part_index))
        return std::nullopt;
    if (const auto raw_function = map_vendor_airflow_function(raw_func))
        return raw_function;
    return map_vendor_airflow_function(legacy_part_index);
}

void project_airflow(const json& device, json& device_out)
{
    const auto airflow_it = device.find("airflow");
    if (airflow_it != device.end() && airflow_it->is_object()) {
        json       airflow        = json::object();
        const json& raw_airflow    = *airflow_it;
        if (const auto value = raw_string_field(raw_airflow, "mode");
            value && (*value == "cooling" || *value == "heating" || *value == "exhaust" ||
                      *value == "full_cooling" || *value == "unknown"))
            airflow["mode"] = *value;
        if (const auto value = raw_bool_field(raw_airflow, "cooling_filter_enabled"))
            airflow["cooling_filter_enabled"] = *value;

        std::set<std::string> part_ids;
        const auto            parts_it = raw_airflow.find("parts");
        if (parts_it != raw_airflow.end() && parts_it->is_array()) {
            json parts = json::array();
            for (const json& raw_part : *parts_it) {
                if (!raw_part.is_object())
                    continue;
                const auto id   = raw_string_field(raw_part, "id");
                const auto kind = raw_string_field(raw_part, "kind");
                const auto fn   = raw_string_field(raw_part, "function");
                if (!id || id->empty() || !kind || !fn)
                    continue;
                if (*kind != "fan" && *kind != "damper")
                    continue;
                const auto function = canonical_airflow_function(*fn);
                if (!function || part_ids.count(*id) != 0)
                    continue;
                json part = json{{"id", *id}, {"kind", *kind}, {"function", *function}};
                if (const auto tool_id = raw_string_field(raw_part, "tool_id");
                    tool_id && canonical_tool_index(*tool_id))
                    part["tool_id"] = *tool_id;
                if (const auto state = read_int_field(raw_part, "state_percent", 0, 100))
                    part["state_percent"] = static_cast<int>(*state);
                const auto min_percent = read_int_field(raw_part, "min_percent", 0, 100);
                const auto max_percent = read_int_field(raw_part, "max_percent", 0, 100);
                if (min_percent && max_percent && *min_percent > *max_percent)
                    continue;
                if (min_percent)
                    part["min_percent"] = static_cast<int>(*min_percent);
                if (max_percent)
                    part["max_percent"] = static_cast<int>(*max_percent);
                part_ids.insert(*id);
                parts.push_back(std::move(part));
            }
            airflow["parts"] = std::move(parts);
        }

        const auto modes_it = raw_airflow.find("modes");
        if (modes_it != raw_airflow.end() && modes_it->is_array()) {
            json              modes = json::array();
            std::set<std::string> seen_modes;
            const auto project_refs = [&part_ids](const json& list) {
                json out = json::array();
                if (!list.is_array())
                    return out;
                std::set<std::string> seen;
                for (const json& value : list) {
                    if (!value.is_string())
                        continue;
                    const std::string& ref = value.get_ref<const std::string&>();
                    if (part_ids.count(ref) && seen.insert(ref).second)
                        out.push_back(ref);
                }
                return out;
            };
            for (const json& raw_mode : *modes_it) {
                if (!raw_mode.is_object())
                    continue;
                const auto mode = raw_string_field(raw_mode, "mode");
                if (!mode || (*mode != "cooling" && *mode != "heating" && *mode != "exhaust" &&
                              *mode != "full_cooling"))
                    continue;
                if (!seen_modes.insert(*mode).second)
                    continue;
                const auto manual_it = raw_mode.find("manual_parts");
                const auto off_it    = raw_mode.find("off_parts");
                json manual = manual_it == raw_mode.end() ? json::array() : project_refs(*manual_it);
                json off    = off_it == raw_mode.end() ? json::array() : project_refs(*off_it);
                std::set<std::string> manual_ids;
                for (const json& id : manual)
                    if (id.is_string())
                        manual_ids.insert(id.get<std::string>());
                json filtered_off = json::array();
                for (const json& id : off)
                    if (id.is_string() && !manual_ids.count(id.get<std::string>()))
                        filtered_off.push_back(id);
                modes.push_back(json{{"mode", *mode},
                                     {"manual_parts", std::move(manual)},
                                     {"off_parts", std::move(filtered_off)}});
            }
            airflow["modes"] = std::move(modes);
        }
        if (!airflow.empty())
            device_out["airflow"] = std::move(airflow);
        return;
    }
    const auto airduct_it = device.find("airduct");
    if (airduct_it == device.end() || !airduct_it->is_object())
        return;
    const json& airduct = *airduct_it;
    json airflow = json::object();
    const auto mode_id = read_int_field(airduct, "modeCur", 0, 3);
    if (mode_id) {
        static const std::array<const char*, 4> mode_names = {"cooling", "heating", "exhaust", "full_cooling"};
        airflow["mode"] = mode_names[static_cast<std::size_t>(*mode_id)];
    }
    // In legacy cooling mode subMode 1 enables the filter and 0 disables it. Other modes have no
    // cooling-filter state, and an absent or invalid subMode is omitted.
    if (mode_id && *mode_id == 0) {
        if (const auto submode = read_int_field(airduct, "subMode", 0, 1))
            airflow["cooling_filter_enabled"] = *submode == 1;
    }

    struct RawAirPart
    {
        int                        raw_id = -1;
        json                       part = json::object();
        std::optional<std::string> function;
    };
    std::vector<RawAirPart> raw_parts;
    if (const auto parts_it = airduct.find("parts"); parts_it != airduct.end() && parts_it->is_array()) {
        for (const json& raw_part : *parts_it) {
            if (!raw_part.is_object())
                continue;
            const auto id_it = raw_part.find("id");
            const auto id    = id_it == raw_part.end() ? std::nullopt : read_int_json(*id_it, 0, 65535);
            if (!id)
                continue;
            RawAirPart parsed;
            parsed.raw_id = static_cast<int>(*id);
            const int type = bit_value(static_cast<unsigned long long>(parsed.raw_id), 0, 4);
            const auto func_it = raw_part.find("func");
            const auto func    = func_it == raw_part.end() ? std::nullopt : read_int_json(*func_it, 0, 100);
            parsed.function    = map_legacy_airduct_part_function(static_cast<int>(func.value_or(-1)), parsed.raw_id);
            parsed.part        = json{{"kind", type == 1 ? "damper" : "fan"}};
            if (const auto state_it = raw_part.find("state"); state_it != raw_part.end()) {
                if (const auto parsed_state = read_int_json(*state_it, 0, 0xFFFFFFFFll)) {
                    const int state = bit_value(static_cast<unsigned long long>(*parsed_state), 0, 8);
                    if (state >= 0 && state <= 100)
                        parsed.part["state_percent"] = state;
                }
            }
            if (const auto range_it = raw_part.find("range"); range_it != raw_part.end()) {
                if (const auto parsed_range = read_int_json(*range_it, 0, 0xFFFFFFFFll)) {
                    const unsigned long long range = static_cast<unsigned long long>(*parsed_range);
                    const int min_percent = bit_value(range, 0, 16);
                    const int max_percent = bit_value(range, 16, 16);
                    if (min_percent >= 0 && min_percent <= 100 && max_percent >= 0 && max_percent <= 100 &&
                        min_percent <= max_percent) {
                        parsed.part["min_percent"] = min_percent;
                        parsed.part["max_percent"] = max_percent;
                    }
                }
            }
            raw_parts.push_back(std::move(parsed));
        }
    }

    struct RawAirMode
    {
        std::string      mode;
        std::vector<int> manual;
        std::vector<int> off;
    };
    std::vector<RawAirMode> raw_modes;
    if (const auto modes_it = airduct.find("modeList"); modes_it != airduct.end() && modes_it->is_array()) {
        static const std::array<const char*, 4> mode_names = {"cooling", "heating", "exhaust", "full_cooling"};
        std::set<std::string>                   seen_modes;
        for (const json& raw_mode : *modes_it) {
            if (!raw_mode.is_object())
                continue;
            const auto mode_id = read_int_field(raw_mode, "modeId", 0, 3);
            if (!mode_id)
                continue;
            const std::string mode_name = mode_names[static_cast<std::size_t>(*mode_id)];
            if (seen_modes.count(mode_name) != 0)
                continue;
            const auto read_ids = [](const json& source, const char* key) {
                std::vector<int> ids;
                const auto       it = source.find(key);
                if (it == source.end() || !it->is_array())
                    return ids;
                std::set<int> seen;
                for (const json& value : *it) {
                    const auto id = read_int_json(value, 0, 65535);
                    if (!id)
                        continue;
                    const int raw_id = static_cast<int>(*id);
                    if (seen.insert(raw_id).second)
                        ids.push_back(raw_id);
                }
                return ids;
            };
            std::vector<int> manual = read_ids(raw_mode, "ctrl");
            std::vector<int> off    = read_ids(raw_mode, "off");
            seen_modes.insert(mode_name);
            raw_modes.push_back(RawAirMode{mode_name, std::move(manual), std::move(off)});
        }
    }

    json                     parts = json::array();
    std::map<int, std::string> canonical_ids;
    int                      index = 0;
    for (RawAirPart& raw_part : raw_parts) {
        // Fixed/standard fan functions and unknown raw functions are not airflow parts, even when
        // a legacy mode policy references them. They stay canonical fixed fan controls.
        if (!raw_part.function)
            continue;
        if (canonical_ids.count(raw_part.raw_id) != 0)
            continue;
        const std::string canonical_id = "part-" + std::to_string(index++);
        json              part = raw_part.part;
        part["id"]             = canonical_id;
        part["function"]       = *raw_part.function;
        canonical_ids.emplace(raw_part.raw_id, canonical_id);
        parts.push_back(std::move(part));
    }
    // Keep the array present when the raw block described parts but all were filtered out, so a
    // client sees an explicit empty non-standard actuator set rather than a stale prior report.
    if (!parts.empty() || !raw_parts.empty())
        airflow["parts"] = std::move(parts);

    if (!raw_modes.empty()) {
        json modes = json::array();
        for (const RawAirMode& raw_mode : raw_modes) {
            const auto project_ids = [&canonical_ids](const std::vector<int>& raw_ids) {
                json                  ids = json::array();
                std::set<std::string> seen;
                for (int raw_id : raw_ids) {
                    const auto it = canonical_ids.find(raw_id);
                    if (it == canonical_ids.end() || !seen.insert(it->second).second)
                        continue;
                    ids.push_back(it->second);
                }
                return ids;
            };
            json                  manual = project_ids(raw_mode.manual);
            json                  off    = project_ids(raw_mode.off);
            std::set<std::string> manual_ids;
            for (const json& id : manual)
                if (id.is_string())
                    manual_ids.insert(id.get<std::string>());
            const bool overlap = std::any_of(off.begin(), off.end(), [&manual_ids](const json& id) {
                return id.is_string() && manual_ids.count(id.get<std::string>()) != 0;
            });
            if (overlap)
                continue;
            modes.push_back(json{{"mode", raw_mode.mode},
                                 {"manual_parts", std::move(manual)},
                                 {"off_parts", std::move(off)}});
        }
        if (!modes.empty())
            airflow["modes"] = std::move(modes);
    }
    if (!airflow.empty())
        device_out["airflow"] = std::move(airflow);
}

std::optional<std::string> map_door_state(int code)
{
    switch (code) {
    case 0: return "absent";
    case 1: return "ready";
    case 2: return "error";
    case 3: return "read_only";
    default: return std::nullopt;
    }
}

void project_device_hardware(const json& raw, const json& profile_print, const json& projected_print,
                             json& device_out)
{
    (void) profile_print;
    (void) projected_print;
    const auto raw_device_it = raw.find("device");
    const json* raw_device = raw_device_it != raw.end() && raw_device_it->is_object() ? &*raw_device_it : nullptr;
    const auto cfg   = read_hex_bits(raw, "cfg", 64);
    const auto aux   = read_hex_bits(raw, "aux", 64);
    const auto stat  = read_hex_bits(raw, "stat", 64);
    const auto fun2  = read_hex_bits(raw, "fun2", 0);
    const auto home  = read_packed_u32_field(raw, "home_flag");
    const auto hex_bit = [](const std::optional<HexBits>& bits, int start, int count = 1) -> std::optional<bool> {
        if (!bits)
            return std::nullopt;
        return bits->bit(start, count) != 0;
    };

    // cam + timelapse kit: the canonical room pair is single; prefer raw canonical pair, then the
    // external storage pair (the timelapse destination), then the internal pair.
    json cam = json::object();
    if (raw_device) {
        if (const auto cam_it = raw_device->find("cam"); cam_it != raw_device->end() && cam_it->is_object()) {
            const auto add_pair = [&](const char* free_key, const char* total_key) {
                if (cam.contains("tl_free_kb") || cam.contains("tl_total_kb"))
                    return false;
                const auto free_kb  = read_int_field(*cam_it, free_key, 0, std::numeric_limits<int>::max());
                const auto total_kb = read_int_field(*cam_it, total_key, 0, std::numeric_limits<int>::max());
                if (!free_kb || !total_kb || *free_kb > *total_kb)
                    return false;
                cam["tl_free_kb"]  = static_cast<int>(*free_kb);
                cam["tl_total_kb"] = static_cast<int>(*total_kb);
                return true;
            };
            add_pair("tl_free_kb", "tl_total_kb") || add_pair("tl_external_free_kb", "tl_external_total_kb") ||
                add_pair("tl_internal_free_kb", "tl_internal_total_kb");
            if (const auto value = raw_bool_field(*cam_it, "has_timelapse_kit"))
                cam["has_timelapse_kit"] = *value;
        }
    }
    if (const auto kit = hex_bit(aux, 26))
        cam["has_timelapse_kit"] = *kit;
    if (!cam.empty())
        device_out["cam"] = std::move(cam);

    // storage
    json storage = json::object();
    if (raw_device) {
        if (const auto storage_it = raw_device->find("storage");
            storage_it != raw_device->end() && storage_it->is_object()) {
            if (const auto value = raw_string_field(*storage_it, "print_medium");
                value && (*value == "internal" || *value == "removable" || *value == "other" || *value == "unknown"))
                storage["print_medium"] = *value;
            if (const auto value = raw_string_field(*storage_it, "removable_state");
                value && (*value == "absent" || *value == "ready" || *value == "error" || *value == "read_only" ||
                          *value == "unknown"))
                storage["removable_state"] = *value;
        }
    }
    if (!storage.contains("print_medium")) {
        if (const auto emmc = hex_bit(fun2, 0))
            storage["print_medium"] = *emmc ? "internal" : "removable";
    }
    if (!storage.contains("removable_state")) {
        std::optional<int> sdcard_state;
        if (aux)
            sdcard_state = aux->bit(12, 2);
        else if (home)
            sdcard_state = bit_value(*home, 8, 2);
        if (sdcard_state) {
            const int state = *sdcard_state;
            if (state == 0 || state == 1 || state == 2 || state == 3)
                if (const auto removable = map_door_state(state))
                    storage["removable_state"] = *removable;
        }
    }
    if (!storage.empty())
        device_out["storage"] = std::move(storage);

    // upgrade kit installed
    {
        std::optional<bool> installed;
        if (raw_device) {
            if (const auto dev_it = raw_device->find("upgrade_kit_installed"); dev_it != raw_device->end()) {
                if (dev_it->is_boolean())
                    installed = dev_it->get<bool>();
            }
        }
        if (!installed) {
            if (cfg)
                installed = cfg->bit(25) != 0;
            else if (home)
                installed = bit_value(*home, 26) != 0;
        }
        if (installed)
            device_out["upgrade_kit_installed"] = *installed;
    }

    // power: only a verified positive input voltage measurement is canonical.
    json power = json::object();
    if (raw_device) {
        if (const auto power_it = raw_device->find("power");
            power_it != raw_device->end() && power_it->is_object()) {
            if (const auto value_it = power_it->find("input_voltage_v");
                value_it != power_it->end() && value_it->is_number()) {
                const double value = value_it->get<double>();
                if (value > 0.0)
                    power["input_voltage_v"] = value;
            }
        }
    }
    if (!power.empty())
        device_out["power"] = std::move(power);

    // device settings: only the three canonical readbacks.
    json settings = json::object();
    if (raw_device) {
        if (const auto settings_it = raw_device->find("settings");
            settings_it != raw_device->end() && settings_it->is_object()) {
            if (const auto value = raw_bool_field(*settings_it, "save_remote_print_file_to_storage"))
                settings["save_remote_print_file_to_storage"] = *value;
            if (const auto value = read_int_field(*settings_it, "door_open_check", 0, 2))
                settings["door_open_check"] = static_cast<int>(*value);
            if (const auto value = raw_bool_field(*settings_it, "lamp_close_recheck"))
                settings["lamp_close_recheck"] = *value;
        }
    }
    if (!settings.contains("save_remote_print_file_to_storage") && cfg)
        settings["save_remote_print_file_to_storage"] = cfg->bit(19) != 0;
    if (!settings.contains("door_open_check") && cfg) {
        const int door = cfg->bit(20, 2);
        if (door >= 0 && door <= 2)
            settings["door_open_check"] = door;
    }
    if (!settings.contains("lamp_close_recheck") && stat)
        settings["lamp_close_recheck"] = stat->bit(36) != 0;
    if (!settings.empty())
        device_out["settings"] = std::move(settings);

    // filament switches: canonical switch records with port/filament_present routes only.
    json switches = json::array();
    if (raw_device && raw_device->contains("filament_switches") &&
        (*raw_device)["filament_switches"].is_array()) {
        std::set<std::string> switch_ids;
        for (const json& sw : (*raw_device)["filament_switches"]) {
            if (!sw.is_object())
                continue;
            const auto id = raw_string_field(sw, "id");
            if (!id || id->empty() || !switch_ids.insert(*id).second)
                continue;
            const auto installed = raw_bool_field(sw, "installed");
            if (!installed)
                continue;
            const auto calibration = raw_string_field(sw, "calibration");
            if (!calibration || (*calibration != "idle" && *calibration != "running" && *calibration != "unknown"))
                continue;
            json routes = json::array();
            if (const auto routes_it = sw.find("routes"); routes_it != sw.end() && routes_it->is_array()) {
                std::set<std::string> ports;
                for (const json& route : *routes_it) {
                    if (!route.is_object())
                        continue;
                    const auto port = raw_string_field(route, "port");
                    if (!port || port->empty() || !ports.insert(*port).second)
                        continue;
                    json out_route = json{{"port", *port}};
                    if (const auto present = raw_bool_field(route, "filament_present"))
                        out_route["filament_present"] = *present;
                    routes.push_back(std::move(out_route));
                }
            }
            switches.push_back(json{{"id", *id},
                                    {"installed", *installed},
                                    {"calibration", *calibration},
                                    {"routes", std::move(routes)}});
        }
        device_out["filament_switches"] = std::move(switches);
    } else if (raw_device) {
        const auto fs_it = raw_device->find("fila_switch");
        const bool has_raw_switch = fs_it != raw_device->end() && fs_it->is_object();
        const auto installed   = hex_bit(aux, 29);
        if (has_raw_switch || installed) {
            const bool is_installed = installed ? *installed : true;
            if (!is_installed) {
                device_out["filament_switches"] = json::array();
            } else if (!has_raw_switch) {
                device_out["filament_switches"] = json::array(
                    {json{{"id", "sw0"}, {"installed", true}, {"calibration", "unknown"}, {"routes", json::array()}}});
            } else if (has_raw_switch) {
                const json& fs = *fs_it;
                json routes = json::array();
                const auto info_it = fs.find("info");
                std::optional<int> info_bits;
                if (info_it != fs.end())
                    if (const auto parsed = read_int_json(*info_it, 0, 0xFFFFFFFFll))
                        info_bits = static_cast<int>(*parsed);
                for (int i = 0; i < 2; ++i) {
                    const std::string port = i == 0 ? "in_b" : "in_a";
                    json route = json{{"port", port}};
                    if (info_bits && bit_value(static_cast<unsigned int>(*info_bits), i, 1) != 0)
                        route["filament_present"] = true;
                    else if (info_bits)
                        route["filament_present"] = false;
                    routes.push_back(std::move(route));
                }
                std::string calibration = "unknown";
                if (const auto stat_value = read_int_field(fs, "stat", 0, std::numeric_limits<int>::max())) {
                    if (*stat_value == 0)
                        calibration = "idle";
                    else if (*stat_value == 1)
                        calibration = "running";
                }
                json sw = json{{"id", "sw0"}, {"installed", true}, {"calibration", calibration}, {"routes", std::move(routes)}};
                switches.push_back(std::move(sw));
                device_out["filament_switches"] = std::move(switches);
            }
        }
    }

    // links
    json links = json::array();
    if (raw_device && raw_device->contains("links") && (*raw_device)["links"].is_array()) {
        std::set<std::string> seen_links;
        for (const json& link : (*raw_device)["links"]) {
            if (!link.is_object())
                continue;
            const auto kind = raw_string_field(link, "kind");
            const auto id   = raw_string_field(link, "id");
            const auto state = raw_string_field(link, "state");
            if (!kind || !id || id->empty() || !state)
                continue;
            if ((*kind != "toolhead" && *kind != "material_unit"))
                continue;
            if (*state != "online" && *state != "offline" && *state != "fault" && *state != "unknown")
                continue;
            if (!seen_links.insert(*kind + ":" + *id).second)
                continue;
            links.push_back(json{{"kind", *kind}, {"id", *id}, {"state", *state}});
        }
        device_out["links"] = std::move(links);
    } else {
        // The vendor link state aliases are only numeric strings; map them conservatively to the
        // canonical link states (0 offline, 1 online, 2 fault) while keeping ids stable.
        const auto online_it = raw.find("online");
        auto add_link = [&links](const std::string& kind, const std::string& id, const std::string& state) {
            for (const json& link : links)
                if (raw_string_field(link, "kind").value_or("") == kind &&
                    raw_string_field(link, "id").value_or("") == id)
                    return;
            links.push_back(json{{"kind", kind}, {"id", id}, {"state", state}});
        };
        auto state_from_code = [](const std::string& value) {
            if (value == "0") return std::string("offline");
            if (value == "1") return std::string("online");
            if (value == "2") return std::string("fault");
            return std::string("unknown");
        };
        if (online_it != raw.end() && online_it->is_object()) {
            if (const auto value = raw_bool_field(*online_it, "ahb"))
                add_link("material_unit", "ahb", *value ? "online" : "offline");
            if (const auto value = raw_bool_field(*online_it, "ext"))
                add_link("toolhead", "ext", *value ? "online" : "offline");
        }
        if (const auto value = raw_string_field(raw, "link_th_state"))
            add_link("toolhead", "th", state_from_code(*value));
        if (const auto value = raw_string_field(raw, "link_ams_state"))
            add_link("material_unit", "ams", state_from_code(*value));
        if (!links.empty())
            device_out["links"] = std::move(links);
    }

    // firmware channel: canonical build_channel only.
    json firmware = json::object();
    if (raw_device) {
        if (const auto firmware_it = raw_device->find("firmware");
            firmware_it != raw_device->end() && firmware_it->is_object()) {
            if (const auto value = raw_string_field(*firmware_it, "build_channel");
                value && (*value == "engineering" || *value == "production"))
                firmware["build_channel"] = *value;
        }
    }
    if (!firmware.contains("build_channel")) {
        if (const auto value = raw_string_field(raw, "mess_production_state")) {
            if (*value == "engineer" || *value == "engineering")
                firmware["build_channel"] = "engineering";
            else if (*value == "product" || *value == "production")
                firmware["build_channel"] = "production";
        }
    }
    if (!firmware.empty())
        device_out["firmware"] = std::move(firmware);

    // device mode
    if (raw_device) {
        if (const auto mode_it = raw_device->find("mode"); mode_it != raw_device->end() && mode_it->is_string()) {
            const std::string& mode = mode_it->get_ref<const std::string&>();
            if (mode == "fdm" || mode == "laser" || mode == "cutting" || mode == "unknown")
                device_out["mode"] = mode;
        }
        if (!device_out.contains("mode")) {
            if (const auto type_it = raw_device->find("type"); type_it != raw_device->end()) {
                if (const auto value = read_int_json(*type_it, 0, 0xFFFFFFFFll)) {
                    const unsigned int type = static_cast<unsigned int>(*value);
                    if (type & 0x1u)
                        device_out["mode"] = "fdm";
                    else if (type & 0x10u)
                        device_out["mode"] = "laser";
                    else if (type & 0x100u)
                        device_out["mode"] = "cutting";
                    else
                        device_out["mode"] = "unknown";
                }
            }
        }
    }

    // extension modules
    if (raw_device) {
        if (const auto modules_it = raw_device->find("extension_modules");
            modules_it != raw_device->end() && modules_it->is_array()) {
            json modules = json::array();
            std::set<std::string> ids;
            for (const json& module : *modules_it) {
                if (!module.is_object())
                    continue;
                const auto id = raw_string_field(module, "id");
                const auto kind = raw_string_field(module, "kind");
                if (!id || !kind || id->empty())
                    continue;
                if (*kind != "cutter" && *kind != "laser" && *kind != "fan" && *kind != "other")
                    continue;
                if (!ids.insert(*id).second)
                    continue;
                json out = json{{"id", *id}, {"kind", *kind}};
                if (const auto value = raw_string_field(module, "model"))
                    out["model"] = *value;
                if (const auto value = raw_string_field(module, "mount_state");
                    value && (*value == "not_mounted" || *value == "mounted" || *value == "missing_module" ||
                              *value == "missing_cable"))
                    out["mount_state"] = *value;
                if (const auto value = raw_string_field(module, "calibration_state");
                    value && (*value == "none" || *value == "initial" || *value == "mount"))
                    out["calibration_state"] = *value;
                modules.push_back(std::move(out));
            }
            device_out["extension_modules"] = std::move(modules);
        } else if (const auto ext_it = raw_device->find("ext_tool"); ext_it != raw_device->end() && ext_it->is_object()) {
            const auto type = raw_string_field(*ext_it, "type").value_or("");
            if (!type.empty()) {
                const char* kind = "other";
                if (type == "CP00")
                    kind = "cutter";
                else if (type == "LB00")
                    kind = "laser";
                else if (type == "F000")
                    kind = "fan";
                json module = json{{"id", "ext0"}, {"kind", kind}, {"model", type}};
                if (const auto mount = read_int_field(*ext_it, "mount_3d", 0, 3)) {
                    static const char* names[] = {"not_mounted", "mounted", "missing_module", "missing_cable"};
                    module["mount_state"] = names[*mount];
                }
                if (const auto calib = read_int_field(*ext_it, "calib", 0, 2)) {
                    static const char* names[] = {"none", "initial", "mount"};
                    module["calibration_state"] = names[*calib];
                }
                device_out["extension_modules"] = json::array({module});
            } else {
                device_out["extension_modules"] = json::array();
            }
        }
    }

    if (raw_device)
        project_airflow(*raw_device, device_out);
}

json project_nozzle_racks(const json& raw_racks)
{
    json       racks = json::array();
    std::set<std::string> ids;
    if (!raw_racks.is_array())
        return racks;
    static const std::set<std::string> valid_positions = {"center", "a_top", "b_top", "unknown"};
    static const std::set<std::string> valid_states = {
        "idle", "centering_nozzle", "centering_tool", "calibrating", "cutting",
        "unlocking", "lifting", "placing", "picking", "locking", "unknown"};
    for (const json& raw_rack : raw_racks) {
        if (!raw_rack.is_object())
            continue;
        const auto id = raw_string_field(raw_rack, "id");
        if (!id || id->empty() || !ids.insert(*id).second)
            continue;
        const auto position = raw_string_field(raw_rack, "position");
        const auto state    = raw_string_field(raw_rack, "state");
        if (!position || valid_positions.count(*position) == 0)
            continue;
        if (!state || valid_states.count(*state) == 0)
            continue;
        json rack = json{{"id", *id}, {"position", *position}, {"state", *state}};
        if (const auto calibrated = raw_bool_field(raw_rack, "calibrated"))
            rack["calibrated"] = *calibrated;
        json             positions = json::array();
        std::set<int>    position_ids;
        const auto       positions_it = raw_rack.find("positions");
        if (positions_it != raw_rack.end() && positions_it->is_array()) {
            for (const json& raw_pos : *positions_it) {
                if (!raw_pos.is_object())
                    continue;
                const auto pos_id = read_int_field(raw_pos, "id", 0, std::numeric_limits<int>::max());
                const auto occupied = raw_bool_field(raw_pos, "occupied");
                if (!pos_id || !occupied || !position_ids.insert(static_cast<int>(*pos_id)).second)
                    continue;
                json pos = json{{"id", static_cast<int>(*pos_id)}, {"occupied", *occupied}};
                if (*occupied) {
                    if (const auto nozzle_id = read_int_field(raw_pos, "nozzle_id", 0, 63))
                        pos["nozzle_id"] = static_cast<int>(*nozzle_id);
                }
                if (const auto connected = raw_bool_field(raw_pos, "connected"))
                    pos["connected"] = *connected;
                positions.push_back(std::move(pos));
            }
        }
        rack["positions"] = std::move(positions);
        racks.push_back(std::move(rack));
    }
    return racks;
}

struct NozzleMaterial
{
    const char* name = nullptr;
    const char* code = nullptr;
};

NozzleMaterial parse_nozzle_material_name(const std::string& material)
{
    if (material == "stainless_steel")
        return {"stainless_steel", "00"};
    if (material == "hardened_steel")
        return {"hardened_steel", "01"};
    if (material == "tungsten_carbide")
        return {"tungsten_carbide", "05"};
    if (material == "brass")
        return {"brass", nullptr};
    return {};
}

NozzleMaterial parse_nozzle_type_material(const std::string& raw_type)
{
    if (const auto material = parse_nozzle_material_name(raw_type); material.name)
        return material;
    if (raw_type.size() == 4) {
        const std::string code = raw_type.substr(2, 2);
        if (code == "00")
            return {"stainless_steel", "00"};
        if (code == "01")
            return {"hardened_steel", "01"};
        if (code == "05")
            return {"tungsten_carbide", "05"};
    }
    return {};
}

char canonical_nozzle_flow_char(const std::string& flow_class)
{
    if (flow_class == "standard")
        return 'S';
    if (flow_class == "high_flow" || flow_class == "tpu_high_flow" || flow_class == "e3d_high_flow")
        return 'H';
    return '\0';
}

std::optional<std::string> canonical_nozzle_flow_class_from_type(const std::string& raw_type)
{
    if (raw_type.size() != 4)
        return std::nullopt;
    switch (raw_type[1]) {
    case 'S':
    case 'A':
    case 'X': return std::string("standard");
    case 'H':
    case 'E': return std::string("high_flow");
    case 'U': return std::string("tpu_high_flow");
    case 'B': return std::string("e3d_high_flow");
    default: return std::nullopt;
    }
}

char parse_nozzle_type_flow_char(const std::string& raw_type)
{
    const auto flow_class = canonical_nozzle_flow_class_from_type(raw_type);
    return flow_class ? canonical_nozzle_flow_char(*flow_class) : '\0';
}

struct CanonicalNozzleFields
{
    bool        has_material = false;
    bool        material_is_string = false;
    std::string material;
    bool        has_flow_class = false;
    bool        flow_class_is_string = false;
    std::string flow_class;
};

// Builds a type that cannot contradict emitted canonical optional fields.
std::string canonical_nozzle_type(const std::string& raw_type, const CanonicalNozzleFields& fields)
{
    if (!fields.has_material && !fields.has_flow_class)
        return raw_type;

    NozzleMaterial material = parse_nozzle_type_material(raw_type);
    if (fields.has_material)
        material = fields.material_is_string ? parse_nozzle_material_name(fields.material) : NozzleMaterial{};

    char flow_char = parse_nozzle_type_flow_char(raw_type);
    if (fields.has_flow_class)
        flow_char = fields.flow_class_is_string ? canonical_nozzle_flow_char(fields.flow_class) : '\0';

    if (material.name) {
        if (material.code && flow_char)
            return std::string("H") + flow_char + material.code;
        return material.name;
    }
    return "N/A";
}

std::optional<json> project_nozzle_exchange(const json& raw_exchange)
{
    if (raw_exchange.is_null())
        return json(nullptr);
    if (!raw_exchange.is_object())
        return std::nullopt;
    const auto tool_id = raw_string_field(raw_exchange, "tool_id");
    if (!tool_id || !canonical_tool_index(*tool_id))
        return std::nullopt;
    json exchange = json{{"tool_id", *tool_id}};
    if (const auto source = read_int_field(raw_exchange, "source_nozzle_id", 0, 63))
        exchange["source_nozzle_id"] = static_cast<int>(*source);
    if (const auto target = read_int_field(raw_exchange, "target_nozzle_id", 0, 63))
        exchange["target_nozzle_id"] = static_cast<int>(*target);
    return exchange;
}

void project_tools_and_nozzles(const json& raw,
                               const RawNozzleRackState& raw_rack,
                               json& rack_feeds, json& device_out)
{
    const auto raw_device_it = raw.find("device");
    const json* raw_device = raw_device_it != raw.end() && raw_device_it->is_object() ? &*raw_device_it : nullptr;

    json nozzles = json::array();
    std::set<int> nozzle_ids;
    int raw_nozzle_state = -1;
    const json* raw_nozzle_block = nullptr;
    if (raw_device) {
        if (const auto nozzle_it = raw_device->find("nozzle");
            nozzle_it != raw_device->end() && nozzle_it->is_object()) {
            raw_nozzle_block = &*nozzle_it;
            if (const auto state = read_int_field(*nozzle_it, "state", std::numeric_limits<int>::min(),
                                                  std::numeric_limits<int>::max()))
                raw_nozzle_state = static_cast<int>(*state);
            if (const auto info_it = nozzle_it->find("info"); info_it != nozzle_it->end() && info_it->is_array()) {
                for (const json& raw_nozzle : *info_it) {
                    if (!raw_nozzle.is_object())
                        continue;
                    const auto id = read_int_field(raw_nozzle, "id", 0, 63).value_or(-1);
                    if (id < 0)
                        continue;
                    const auto diameter = raw_nozzle.find("diameter");
                    if (diameter == raw_nozzle.end() || !diameter->is_number() || !(diameter->get<double>() > 0.0))
                        continue;
                    const auto type = raw_string_field(raw_nozzle, "type");
                    if (!type || !nozzle_ids.insert(id).second)
                        continue;
                    json nozzle = json{{"id", id}, {"diameter", *diameter}, {"type", *type}};
                    if (const auto value = read_int_field(raw_nozzle, "p_t", 0, 2147483647))
                        nozzle["p_t"] = static_cast<int>(*value);
                    if (const auto value = read_int_field(raw_nozzle, "c_t", 0, 2147483647))
                        nozzle["c_t"] = static_cast<int>(*value);
                    if (const auto home_it = raw_nozzle.find("home_position");
                        home_it != raw_nozzle.end() && home_it->is_object()) {
                        const auto rack_id = raw_string_field(*home_it, "rack_id");
                        const auto pos_id  = read_int_field(*home_it, "position_id", 0,
                                                           std::numeric_limits<int>::max());
                        if (rack_id && !rack_id->empty() && pos_id)
                            nozzle["home_position"] =
                                json{{"rack_id", *rack_id}, {"position_id", static_cast<int>(*pos_id)}};
                    }
                    if (!nozzle.contains("home_position")) {
                        if (const auto addr = raw_rack_address(
                                raw_rack, raw_nozzle, static_cast<int>(id)))
                            nozzle["home_position"] = {
                                {"rack_id", raw_rack.id}, {"position_id", *addr}};
                    }
                    if (const auto value = raw_bool_field(raw_nozzle, "metadata_reliable"))
                        nozzle["metadata_reliable"] = *value;
                    if (const auto value = raw_string_field(raw_nozzle, "condition");
                        value && (*value == "normal" || *value == "abnormal" || *value == "unknown"))
                        nozzle["condition"] = *value;
                    if (const auto value = raw_string_field(raw_nozzle, "thermal_state");
                        value && (*value == "idle" || *value == "heating" || *value == "holding" ||
                                  *value == "cooling"))
                        nozzle["thermal_state"] = *value;
                    if (const auto stat = read_int_field(raw_nozzle, "stat", std::numeric_limits<int>::min(),
                                                         std::numeric_limits<int>::max())) {
                        const unsigned int bits = static_cast<unsigned int>(*stat);
                        if (!nozzle.contains("metadata_reliable"))
                            nozzle["metadata_reliable"] = (bits & 1u) == 0;
                        if (!nozzle.contains("condition")) {
                            const int condition = bit_value(bits, 1, 2);
                            nozzle["condition"] =
                                condition == 0 ? "normal" : condition == 1 ? "abnormal" : "unknown";
                        }
                        if (!nozzle.contains("thermal_state")) {
                            const int thermal = bit_value(bits, 3, 2);
                            if (thermal == 0)
                                nozzle["thermal_state"] = "idle";
                            else if (thermal == 1)
                                nozzle["thermal_state"] = "heating";
                            else if (thermal == 2)
                                nozzle["thermal_state"] = "holding";
                            else if (thermal == 3)
                                nozzle["thermal_state"] = "cooling";
                        }
                    }
                    // Raw vendor wear is on an unverified scale; only a verified canonical
                    // wear_percent value (0-100) is forwarded.
                    if (const auto wear_it = raw_nozzle.find("wear_percent");
                        wear_it != raw_nozzle.end() && wear_it->is_number()) {
                        const double wear = wear_it->get<double>();
                        if (wear >= 0.0 && wear <= 100.0)
                            nozzle["wear_percent"] = wear;
                    }
                    CanonicalNozzleFields canonical;
                    if (const auto it = raw_nozzle.find("material"); it != raw_nozzle.end()) {
                        if (it->is_null()) {
                            canonical.has_material = true;
                            nozzle["material"] = nullptr;
                        } else if (it->is_string() && !it->get_ref<const std::string&>().empty()) {
                            canonical.has_material         = true;
                            canonical.material_is_string    = true;
                            canonical.material              = it->get<std::string>();
                            nozzle["material"]              = canonical.material;
                        }
                    }
                    if (const auto it = raw_nozzle.find("flow_class"); it != raw_nozzle.end()) {
                        if (it->is_null()) {
                            canonical.has_flow_class = true;
                            nozzle["flow_class"] = nullptr;
                        } else if (it->is_string() && !it->get_ref<const std::string&>().empty()) {
                            canonical.has_flow_class        = true;
                            canonical.flow_class_is_string  = true;
                            canonical.flow_class            = it->get<std::string>();
                            nozzle["flow_class"]            = canonical.flow_class;
                        }
                    }
                    if (canonical.has_material || canonical.has_flow_class) {
                        const std::string normalized_type = canonical_nozzle_type(*type, canonical);
                        nozzle["type"] = normalized_type;
                        if (canonical.has_material && !raw_nozzle.contains("flow_class")) {
                            if (const auto flow_class = canonical_nozzle_flow_class_from_type(*type)) {
                                const bool carries_flow = normalized_type.size() == 4;
                                const bool specific =
                                    *flow_class == "tpu_high_flow" || *flow_class == "e3d_high_flow";
                                if (!carries_flow || specific)
                                    nozzle["flow_class"] = *flow_class;
                            }
                        }
                    }
                    if (rack_feeds.is_object() && nozzle.contains("home_position") &&
                        nozzle["home_position"]["rack_id"] == raw_rack.id) {
                        const auto bits = read_packed_u32_field(raw_nozzle, "stat").value_or(0);
                        json feed = {
                            {"nozzle_id", id},
                            {"bound_units", json::array()},
                            {"filament_at_inlet",
                             bit_value(bits, 5) != 0 || bit_value(bits, 6, 3) != 0}
                        };

                        const int packed = normalize_packed_slot(
                            read_int_field(raw_nozzle, "snow", 0, 65535).value_or(65535));
                        if (packed != 65535) {
                            const int unit = packed >> 8;
                            feed["source"] = {
                                {"ams_id", unit},
                                {"slot_id", unit >= 241 ? 0 : (packed & 255)}
                            };
                        }

                        if (const auto it = raw_nozzle.find("bind_ams");
                            it != raw_nozzle.end() && it->is_array()) {
                            for (const json& value : *it)
                                if (const auto unit = read_int_json(value, 0, 239))
                                    feed["bound_units"].push_back(static_cast<int>(*unit));
                        }
                        rack_feeds["feeds"].push_back(std::move(feed));
                    }
                    nozzles.push_back(std::move(nozzle));
                }
            }
        }
    }
    const auto flat_diameter_it = raw.find("nozzle_diameter");
    const auto flat_type_it     = raw.find("nozzle_type");
    const bool has_flat_nozzle = flat_diameter_it != raw.end() && flat_type_it != raw.end() &&
                                 flat_type_it->is_string();
    if (nozzles.empty() && has_flat_nozzle) {
        std::optional<double> diameter;
        if (flat_diameter_it->is_number())
            diameter = flat_diameter_it->get<double>();
        else if (flat_diameter_it->is_string())
            try {
                diameter = std::stod(flat_diameter_it->get<std::string>());
            } catch (...) {
            }
        if (diameter && *diameter > 0.0) {
            std::string            type = flat_type_it->get<std::string>();
            CanonicalNozzleFields fields;
            if (parse_nozzle_material_name(type).name) {
                fields.has_material      = true;
                fields.material_is_string = true;
                fields.material          = type;
            }
            if (const auto flag3 = read_packed_u32_field(raw, "flag3")) {
                const int flow_bits = bit_value(*flag3, 10, 3);
                if (flow_bits == 0 || flow_bits == 1) {
                    fields.has_flow_class       = true;
                    fields.flow_class_is_string = true;
                    fields.flow_class           = flow_bits == 0 ? "standard" : "high_flow";
                }
            }

            json nozzle = json{{"id", 0}, {"diameter", *diameter}};
            if (fields.has_material)
                nozzle["material"] = fields.material;
            if (fields.has_flow_class)
                nozzle["flow_class"] = fields.flow_class;
            nozzle["type"] = canonical_nozzle_type(type, fields);
            nozzles.push_back(std::move(nozzle));
            nozzle_ids.insert(0);
        }
    }

    // device.extruder
    json extruder = json::object();
    json extruder_info = json::array();
    if (raw_device) {
        if (const auto ext_it = raw_device->find("extruder");
            ext_it != raw_device->end() && ext_it->is_object()) {
            if (const auto info_it = ext_it->find("info"); info_it != ext_it->end() && info_it->is_array()) {
                struct ToolEntry { int raw_id; json raw; };
                std::vector<ToolEntry> entries;
                for (const json& raw_tool : *info_it) {
                    if (!raw_tool.is_object())
                        continue;
                    const auto id = read_int_field(raw_tool, "id", 0, 14).value_or(-1);
                    if (id >= 0)
                        entries.push_back(ToolEntry{static_cast<int>(id), raw_tool});
                }
                std::sort(entries.begin(), entries.end(),
                          [](const ToolEntry& a, const ToolEntry& b) { return a.raw_id < b.raw_id; });
                if (!entries.empty() && entries.size() <= 15) {
                    const int count = static_cast<int>(entries.size());
                    for (std::size_t index = 0; index < entries.size(); ++index) {
                        const json& raw_tool = entries[index].raw;
                        const auto temp = read_int_field(raw_tool, "temp", 0, 0xFFFFFFFFll).value_or(0);
                        const auto raw_info = read_int_field(raw_tool, "info", 0, 0xFFFFFFFFll).value_or(0);
                        const unsigned int raw_bits = static_cast<unsigned int>(raw_info);
                        const bool filament_present = bit_value(raw_bits, 1) != 0;
                        const bool filament_reading = bit_value(raw_bits, 16) != 0;
                        const bool nozzle_mounted   = bit_value(raw_bits, 3) != 0;
                        int canonical_info = (nozzle_mounted ? 8 : 0);
                        if (filament_reading || filament_present)
                            canonical_info |= 65536 | (filament_present ? 2 : 0);
                        json entry = json::object();
                        entry["id"] = static_cast<int>(index);
                        entry["temp"] = temp;
                        entry["info"] = canonical_info;
                        const auto slot_value = [&](const char* key, const char* tray_key) {
                            if (const auto value = read_int_field(raw_tool, key, 0, 65535))
                                return normalize_packed_slot_for_tools(*value, count); // an explicit none stays none
                            if (index == 0) {
                                if (const auto mapped = raw_active_slot_packed(raw, tray_key))
                                    return *mapped;
                            }
                            return 65535;
                        };
                        entry["snow"] = slot_value("snow", "tray_now");
                        entry["star"] = slot_value("star", "tray_tar");
                        entry["spre"] = slot_value("spre", "tray_pre");
                        entry["hnow"] = static_cast<int>(
                            read_int_field(raw_tool, "hnow", 0, 63).value_or(static_cast<long long>(index)));
                        entry["filam_bak"] = json::array();
                        extruder_info.push_back(std::move(entry));
                    }
                    const auto raw_state = read_int_field(*ext_it, "state", 0, 0xFFFFFFFFll).value_or(0);
                    const unsigned int state_bits = static_cast<unsigned int>(raw_state);
                    int current = bit_value(state_bits, 4, 4);
                    if (current >= count)
                        current = 0;
                    int target = bit_value(state_bits, 8, 4);
                    if (target >= count)
                        target = current;
                    int loading = bit_value(state_bits, 15, 4);
                    const int raw_busy = bit_value(state_bits, 19, 1);
                    int switch_state = bit_value(state_bits, 12, 3);
                    if (switch_state > 3)
                        switch_state = 0;
                    int busy = raw_busy;
                    const auto raw_ams_status = raw_ams_status_value(raw);
                    const bool ams_change = raw_ams_status && ((*raw_ams_status >> 8) & 0xFF) == 1;
                    if (raw_ams_status) {
                        if (ams_change) {
                            // While a load or unload runs on a tool, its loading bits name that tool;
                            // a raw block that does not encode them yet falls back to the target tool.
                            if (loading >= count || (raw_busy == 0 && loading == 0 && target != 0))
                                loading = target;
                            busy = 1;
                        } else {
                            loading = 0;
                            busy = 0;
                        }
                    } else if (loading >= count) {
                        loading = 0;
                    }
                    // Keep every idle tool's target slot equal to its loaded slot; only the tool
                    // with a change running may carry a distinct star.
                    const bool running = raw_ams_status ? ams_change : busy != 0;
                    for (json& entry : extruder_info) {
                        if (!running || entry["id"].get<int>() != loading)
                            entry["star"] = entry["snow"];
                    }
                    const unsigned int canonical_state =
                        static_cast<unsigned int>(count) | (static_cast<unsigned int>(current) << 4) |
                        (static_cast<unsigned int>(target) << 8) | (static_cast<unsigned int>(switch_state) << 12) |
                        (static_cast<unsigned int>(loading) << 15) | (static_cast<unsigned int>(busy) << 19);
                    extruder["state"] = static_cast<int>(canonical_state);
                    extruder["info"] = extruder_info;
                }
            }
        }
    }
    if (!extruder.empty()) {
        // A full snapshot carries extruder and nozzle together; only publish them as a pair.
        if (!nozzles.empty()) {
            device_out["extruder"] = std::move(extruder);
            json nozzle_block = json::object();
            nozzle_block["info"] = std::move(nozzles);
            if (raw_nozzle_block) {
                if (const auto value = raw_string_field(*raw_nozzle_block, "reader_state");
                    value && (*value == "idle" || *value == "refreshing"))
                    nozzle_block["reader_state"] = *value;
                if (const auto value = read_int_field(*raw_nozzle_block, "reading_count", 0, 15))
                    nozzle_block["reading_count"] = static_cast<int>(*value);
                if (const auto value = read_int_field(*raw_nozzle_block, "reading_index", 0, 15))
                    nozzle_block["reading_index"] = static_cast<int>(*value);
                if (const auto racks_it = raw_nozzle_block->find("racks");
                    racks_it != raw_nozzle_block->end() && racks_it->is_array()) {
                    nozzle_block["racks"] = project_nozzle_racks(*racks_it);
                } else if (raw_rack.present) {
                    nozzle_block["racks"] = json::array({raw_nozzle_rack_status_json(raw_rack)});
                }
                if (const auto exchange_it = raw_nozzle_block->find("exchange");
                    exchange_it != raw_nozzle_block->end() &&
                    (exchange_it->is_null() || exchange_it->is_object())) {
                    if (const auto exchange = project_nozzle_exchange(*exchange_it))
                        nozzle_block["exchange"] = *exchange;
                } else if (raw_rack.present && raw_rack.state == "idle") {
                    // The vendor rack is idle and carries no canonical exchange object. Its
                    // src_id/tar_id pair is an unresolved replacement reference (often equal or 255),
                    // so status truthfully reports that no exchange runs.
                    const auto src = read_int_field(*raw_nozzle_block, "src_id", 0, 255);
                    const auto tar = read_int_field(*raw_nozzle_block, "tar_id", 0, 255);
                    if (!src || !tar || *src == *tar || (*src == 255 && *tar == 255))
                        nozzle_block["exchange"] = nullptr;
                }
            }
            if (!nozzle_block.contains("reader_state") && raw_nozzle_state >= 0) {
                const int reading_count = bit_value(static_cast<unsigned int>(raw_nozzle_state), 4, 4);
                const int reading_index = bit_value(static_cast<unsigned int>(raw_nozzle_state), 8, 4);
                nozzle_block["reader_state"] = reading_count > 0 ? "refreshing" : "idle";
                nozzle_block["reading_count"] = reading_count;
                nozzle_block["reading_index"] = reading_index;
            }
            device_out["nozzle"] = std::move(nozzle_block);
        }
    } else if (!nozzles.empty() && (has_flat_nozzle || raw.contains("nozzle_temper") || raw.contains("nozzle_target_temper"))) {
        // Single-tool devices without packed tool blocks: build tool 0 from the canonical flat
        // temperatures and the flat nozzle fields, then carry the matching nozzle block.
        const auto flat_temp = [&raw](const char* key) -> int {
            const auto it = raw.find(key);
            if (it == raw.end() || !it->is_number())
                return 0;
            return static_cast<int>(std::lround(it->get<double>()));
        };
        const int current = flat_temp("nozzle_temper");
        const int target  = flat_temp("nozzle_target_temper");
        const bool filament_present = read_int_field(raw, "hw_switch_state", 0, 0xFFFFFFFFll).value_or(0) != 0;
        int info = (has_flat_nozzle ? 8 : 0);
        if (filament_present) {
            info |= 65536 | 2;
        }
        const std::uint32_t packed_temp =
            (static_cast<std::uint32_t>(current) & 0xFFFFu) |
            ((static_cast<std::uint32_t>(target) & 0xFFFFu) << 16);
        const auto flat_slot = [&](const char* key) {
            if (const auto mapped = raw_active_slot_packed(raw, key))
                return *mapped;
            return 65535;
        };
        const auto flat_ams_status = raw_ams_status_value(raw);
        const bool flat_change = flat_ams_status && ((*flat_ams_status >> 8) & 0xFF) == 1;
        const int snow = flat_slot("tray_now");
        json tool = json{{"id", 0},
                         {"temp", static_cast<long long>(packed_temp)},
                         {"info", info},
                         {"snow", snow},
                         {"star", flat_change ? flat_slot("tray_tar") : snow},
                         {"spre", flat_slot("tray_pre")},
                         {"hnow", 0},
                         {"filam_bak", json::array()}};
        const int flat_state = 1 | (flat_change ? (1 << 19) : 0);
        device_out["extruder"] = json{{"state", flat_state}, {"info", json::array({tool})}};
        json nozzle_block = json::object();
        nozzle_block["info"] = std::move(nozzles);
        if (raw_rack.present)
            nozzle_block["racks"] = json::array({raw_nozzle_rack_status_json(raw_rack)});
        if (raw_nozzle_state >= 0) {
            nozzle_block["reader_state"] = bit_value(static_cast<unsigned int>(raw_nozzle_state), 4, 4) > 0 ? "refreshing" : "idle";
            nozzle_block["reading_count"] = bit_value(static_cast<unsigned int>(raw_nozzle_state), 4, 4);
            nozzle_block["reading_index"] = bit_value(static_cast<unsigned int>(raw_nozzle_state), 8, 4);
        }
        device_out["nozzle"] = std::move(nozzle_block);
    }
}

json build_topology(const json& raw, const json& projected, const json& version_modules, const std::string& model,
                    const json& profile_print)
{
    json topology = json::object();
    std::vector<std::string> tool_ids;
    const auto projected_device_it = projected.find("device");
    if (projected_device_it != projected.end() && projected_device_it->is_object()) {
        const auto extruder_it = projected_device_it->find("extruder");
        if (extruder_it != projected_device_it->end() && extruder_it->is_object()) {
            if (const auto info_it = extruder_it->find("info"); info_it != extruder_it->end() && info_it->is_array())
                for (const json& entry : *info_it)
                    if (entry.is_object() && entry.contains("id") && entry["id"].is_number_integer())
                        tool_ids.push_back("T" + std::to_string(entry["id"].get<int>()));
        }
    }
    if (tool_ids.empty()) {
        const auto raw_device_it = raw.find("device");
        if (raw_device_it != raw.end() && raw_device_it->is_object()) {
            if (const auto ext_it = raw_device_it->find("extruder");
                ext_it != raw_device_it->end() && ext_it->is_object()) {
                const auto state = read_int_field(*ext_it, "state", 0, 0xFFFFFFFFll).value_or(1);
                const int count = std::clamp(bit_value(static_cast<unsigned int>(state), 0, 4), 1, 15);
                for (int i = 0; i < count; ++i)
                    tool_ids.push_back("T" + std::to_string(i));
            }
        }
    }
    if (tool_ids.empty() && (raw.contains("nozzle_temper") || raw.contains("nozzle_diameter") || raw.contains("ams") ||
                             raw.contains("vir_slot")))
        tool_ids.push_back("T0");

    if (!tool_ids.empty()) {
        json tools = json::array();
        for (const std::string& tool_id : tool_ids)
            tools.push_back(json{{"id", tool_id}});
        topology["tools"] = std::move(tools);
    }

    {
        const RawNozzleRackState rack = translate_raw_nozzle_rack(raw);
        if (rack.present && !tool_ids.empty()) {
            json positions = json::array();
            for (const auto& position : rack.positions) {
                json entry = json{{"id", position.id}, {"tools", tool_ids}};
                positions.push_back(std::move(entry));
            }
            topology["nozzle_racks"] =
                json::array({json{{"id", rack.id}, {"kind", rack.kind}, {"positions", std::move(positions)}}});
        }
    }

    json units = json::array();
    std::set<int> seen_units;
    const auto raw_ams_it = raw.find("ams");
    if (raw_ams_it != raw.end() && raw_ams_it->is_object()) {
        if (const auto list_it = raw_ams_it->find("ams"); list_it != raw_ams_it->end() && list_it->is_array()) {
            for (const json& raw_unit : *list_it) {
                if (!raw_unit.is_object())
                    continue;
                const auto id_it = raw_unit.find("id");
                const auto ams_id = id_it == raw_unit.end() ? std::nullopt : numeric_id_string(*id_it, 0, 239);
                if (!ams_id)
                    continue;
                const int ams_id_int = std::stoi(*ams_id);
                if (!seen_units.insert(ams_id_int).second)
                    continue;
                const auto info_bits = read_hex_bits(raw_unit, "info", 64);
                const int type_id = info_bits ? info_bits->bit(0, 4) : 1;
                const int ext_id  = info_bits ? info_bits->bit(8, 4) : 0;
                int max_slot = -1;
                if (const auto trays_it = raw_unit.find("tray"); trays_it != raw_unit.end() && trays_it->is_array()) {
                    for (const json& tray : *trays_it) {
                        if (!tray.is_object())
                            continue;
                        const auto tray_id = tray.contains("id") ? numeric_id_string(tray["id"], 0, 63) : std::nullopt;
                        if (tray_id)
                            max_slot = std::max(max_slot, std::stoi(*tray_id));
                    }
                }
                int default_lanes = 4;
                switch (type_id) {
                case 4: default_lanes = 1; break;
                case 6:
                case 7: default_lanes = 9; break;
                case 8:
                case 9: default_lanes = 1; break;
                default: default_lanes = 4; break;
                }
                const int lane_count = std::clamp(std::max(default_lanes, max_slot + 1), 1, 64);

                std::string model_name;
                if (version_modules.is_array()) {
                    for (const json& module : version_modules) {
                        if (!module.is_object())
                            continue;
                        const auto name = raw_string_field(module, "name");
                        if (!name)
                            continue;
                        const auto slash = name->rfind('/');
                        if (slash == std::string::npos || name->substr(slash + 1) != *ams_id)
                            continue;
                        if (const auto product = raw_string_field(module, "product_name"); product && !product->empty()) {
                            model_name = *product;
                            break;
                        }
                    }
                }
                if (model_name.empty()) {
                    switch (type_id) {
                    case 1: model_name = "AMS"; break;
                    case 2: model_name = "AMS Lite"; break;
                    case 3: model_name = "AMS 2 Pro"; break;
                    case 4: model_name = "AMS HT"; break;
                    case 5: model_name = "AMS Lite"; break;
                    case 6: model_name = "AMS-3H"; break;
                    case 7: model_name = "AMS-3P"; break;
                    default: model_name = "Box"; break;
                    }
                }

                std::vector<std::string> feeds;
                if (ext_id == 14) {
                    if (tool_ids.size() >= 2)
                        feeds = {"T0", "T1"};
                    else
                        feeds = {"T0"};
                } else if (ext_id >= 0 && ext_id < 15 && ext_id < static_cast<int>(tool_ids.size()))
                    feeds.push_back("T" + std::to_string(ext_id));
                else
                    feeds.push_back("T0");

                json unit = json{{"ams_id", ams_id_int},
                                 {"model", model_name},
                                 {"lane_count", lane_count},
                                 {"feeds", feeds},
                                 {"dryer", false},
                                 {"rfid", type_id != 2}};
                if (const auto sn = raw_string_field(raw_unit, "sn"); sn && !sn->empty())
                    unit["sn"] = *sn;
                const bool is_dryer = type_id == 3 || type_id == 4 || model_name.find("AMS 2 Pro") != std::string::npos ||
                                      model_name.find("AMS HT") != std::string::npos ||
                                      model_name.find("Dryer") != std::string::npos;
                if (is_dryer) {
                    unit["dryer"] = true;
                    const bool ht = type_id == 4 || model_name.find("AMS HT") != std::string::npos;
                    unit["dry_temp_min"] = 45;
                    unit["dry_temp_max"] = ht ? 85 : 65;
                }
                if (type_id == 1 || type_id == 3 || type_id == 4)
                    unit["environment"] = json{{"humidity_sensor", true}};
                if (const auto zones_it = raw_unit.find("zone_info");
                    zones_it != raw_unit.end() && zones_it->is_array()) {
                    json             zones = json::array();
                    std::set<int>    zone_ids;
                    std::set<int>    dryable_slots;
                    for (const json& raw_zone : *zones_it) {
                        if (!raw_zone.is_object())
                            continue;
                        const auto zone_id =
                            read_int_field(raw_zone, "zone_id", 0, std::numeric_limits<int>::max());
                        if (!zone_id || !zone_ids.insert(static_cast<int>(*zone_id)).second)
                            continue;
                        const auto slots_it = raw_zone.find("zone_slots");
                        if (slots_it == raw_zone.end() || !slots_it->is_array())
                            continue;
                        json          slots = json::array();
                        std::set<int> slot_set;
                        bool          usable = true;
                        for (const json& slot : *slots_it) {
                            const auto value = read_int_json(slot, 0, 63);
                            if (!value || *value >= lane_count || !slot_set.insert(static_cast<int>(*value)).second) {
                                usable = false;
                                break;
                            }
                            slots.push_back(static_cast<int>(*value));
                        }
                        if (!usable)
                            continue;
                        bool dryer = slot_set.size() == 2;
                        if (const auto dry_info = raw_zone.find("zone_dry_info");
                            dry_info != raw_zone.end()) {
                            std::optional<int> level;
                            if (dry_info->is_string())
                                level = parse_int_string(dry_info->get<std::string>(), 0, 1);
                            else if (const auto raw_level = read_int_json(*dry_info, 0, 1))
                                level = static_cast<int>(*raw_level);
                            if (level)
                                dryer = *level == 1;
                        }
                        if (dryer) {
                            bool overlaps = false;
                            for (int slot : slot_set)
                                if (dryable_slots.count(slot) != 0)
                                    overlaps = true;
                            if (overlaps)
                                continue;
                            for (int slot : slot_set)
                                dryable_slots.insert(slot);
                        }
                        json zone = json{{"zone_id", static_cast<int>(*zone_id)},
                                         {"zone_slots", std::move(slots)},
                                         {"dryer", dryer}};
                        if (!dryer || raw_zone.contains("humidity") || raw_zone.contains("humidity_raw") ||
                            raw_zone.contains("temp"))
                            zone["humidity_sensor"] = true;
                        zones.push_back(std::move(zone));
                    }
                    if (!zones.empty())
                        unit["zones"] = std::move(zones);
                }
                if (units.size() < 64)
                    units.push_back(std::move(unit));
            }
        }
    }
    topology["material_units"] = std::move(units);
    (void) model;
    (void) profile_print;
    return topology;
}

void merge_generated_rack_topology(json& caps, const json& generated)
{
    if (!generated.contains("nozzle_racks"))
        return;

    json& topology = caps["topology"];
    if (!topology.is_object())
        topology = json::object();

    topology["nozzle_racks"] = generated.at("nozzle_racks");
    for (const char* key : {"tools", "material_units"})
        if (!topology.contains(key) && generated.contains(key))
            topology[key] = generated.at(key);
}

json build_manifest_info(const json& raw, const json& profile_print, const json& flags,
                         const json& topology, const json& native_manifest)
{
    std::string advertised_model = raw_status_model_identity(raw);
    if (advertised_model.empty())
        advertised_model = native_manifest_model_identity(native_manifest);
    json info = json::object();
    if (native_manifest.is_object() && !native_manifest.empty()) {
        info = native_manifest;
        info.erase("sequence_id");
        info["command"] = "get_capabilities";
        info["result"]  = 0;
        if (!info.contains("protocol_version"))
            info["protocol_version"] = "1.1.0";
        if (!info.contains("schema_version"))
            info["schema_version"] = "1.1.0";
        json capabilities = info.contains("capabilities") && info["capabilities"].is_object()
                                ? info["capabilities"]
                                : json::object();
        if (flags.is_object() && !flags.empty())
            capabilities["flags"] = flags;
        else if (!capabilities.contains("flags") || !capabilities["flags"].is_object())
            capabilities["flags"] = json::object();
        if (!capabilities.contains("topology") && topology.is_object() && !topology.empty())
            capabilities["topology"] = topology;
        else
            merge_generated_rack_topology(capabilities, topology);
        if (!capabilities.contains("machine_model") && !advertised_model.empty())
            capabilities["machine_model"] = json{{"model_id", advertised_model}};
        info["capabilities"] = std::move(capabilities);
        return info;
    }

    info["command"]          = "get_capabilities";
    info["result"]           = 0;
    info["protocol_version"] = "1.1.0";
    info["schema_version"]   = "1.1.0";

    json capabilities = json::object();
    if (!flags.empty())
        capabilities["flags"] = flags;
    if (topology.is_object() && !topology.empty())
        capabilities["topology"] = topology;

    if (const auto method = raw_string_field(raw, "pa_auto_method");
        method && (*method == "standard" || *method == "slot_aware"))
        capabilities["calibration"] = json{{"pa_auto_method", *method}};
    else if (const auto fun = read_hex_bits(raw, "fun", 64))
        capabilities["calibration"] = json{{"pa_auto_method", fun->bit(40) == 1 ? "slot_aware" : "standard"}};
    else if (const auto profile_method = raw_string_field(profile_print, "pa_auto_method");
             profile_method && (*profile_method == "standard" || *profile_method == "slot_aware"))
        capabilities["calibration"] = json{{"pa_auto_method", *profile_method}};

    {
        json modes = json::array();
        const auto raw_device_it = raw.find("device");
        if (raw_device_it != raw.end() && raw_device_it->is_object()) {
            if (const auto type_it = raw_device_it->find("type"); type_it != raw_device_it->end()) {
                if (const auto value = read_int_json(*type_it, 0, 0xFFFFFFFFll)) {
                    const unsigned int type = static_cast<unsigned int>(*value);
                    if (type & 0x1u)
                        modes.push_back("fdm");
                    if (type & 0x10u)
                        modes.push_back("laser");
                    if (type & 0x100u)
                        modes.push_back("cutting");
                }
            }
        }
        if (!modes.empty())
            capabilities["device_modes"] = std::move(modes);
    }

    {
        json kinds = json::array();
        auto add_kind = [&kinds](const std::string& kind) {
            for (const json& existing : kinds)
                if (existing.is_string() && existing.get<std::string>() == kind)
                    return;
            kinds.push_back(kind);
        };
        const auto raw_device_it = raw.find("device");
        if (raw_device_it != raw.end() && raw_device_it->is_object()) {
            if (const auto modules_it = raw_device_it->find("extension_modules");
                modules_it != raw_device_it->end() && modules_it->is_array()) {
                for (const json& module : *modules_it)
                    if (module.is_object())
                        if (const auto kind = raw_string_field(module, "kind");
                            kind && (*kind == "cutter" || *kind == "laser" || *kind == "fan" || *kind == "other"))
                            add_kind(*kind);
            }
            if (const auto ext_it = raw_device_it->find("ext_tool");
                ext_it != raw_device_it->end() && ext_it->is_object()) {
                const auto type = raw_string_field(*ext_it, "type").value_or("");
                if (type == "CP00")
                    add_kind("cutter");
                else if (type == "LB00")
                    add_kind("laser");
                else if (type == "F000")
                    add_kind("fan");
                else if (!type.empty())
                    add_kind("other");
            }
        }
        if (!kinds.empty())
            capabilities["extension_types"] = std::move(kinds);
    }

    if (!advertised_model.empty())
        capabilities["machine_model"] = json{{"model_id", advertised_model}};
    info["capabilities"] = std::move(capabilities);
    return info;
}

json build_canonical_print(const json& raw, const json& profile_print, const std::string& model, const json& flags)
{
    json out = json::object();
    const std::string series = printer_series_for_model(model, json::object());
    const bool has_chamber_sensor = series != "series_n" && series != "series_p1p";

    // Job and progress
    for (const char* key : {"gcode_state", "subtask_name", "gcode_file", "gcode_file_prepare_percent"}) {
        if (const auto value = raw_string_field(raw, key))
            out[key] = *value;
    }
    if (const auto value = raw_string_field(raw, "thumbnail_url"); value && !value->empty()) {
        if (const auto safe = safe_url_or_empty(*value, false))
            out["thumbnail_url"] = *safe;
    }
    if (const auto value = raw_string_field(raw, "print_type");
        value && (*value == "idle" || *value == "local" || *value == "system"))
        out["print_type"] = *value;
    else if (const auto value = raw_string_field(raw, "print_type"); value && *value == "cloud")
        out["print_type"] = "local"; // OPCP has no cloud print_type; the job ids carry cloud provenance.

    if (const auto it = raw.find("print_percent"); it != raw.end()) {
        if (const auto value = map_print_percent(*it))
            out["print_percent"] = *value;
    } else if (const auto it = raw.find("mc_percent"); it != raw.end()) {
        if (const auto value = map_print_percent(*it))
            out["print_percent"] = *value;
    }
    if (const auto it = raw.find("print_remain_time"); it != raw.end()) {
        if (const auto value = map_print_remain_minutes(*it))
            out["print_remain_time"] = *value;
    } else if (const auto it = raw.find("mc_remaining_time"); it != raw.end()) {
        if (const auto value = map_print_remain_minutes(*it))
            out["print_remain_time"] = *value;
    }

    for (const char* key : {"job_id", "task_id", "subtask_id", "project_id", "profile_id"}) {
        const auto it = raw.find(key);
        if (it == raw.end())
            continue;
        if (it->is_string())
            out[key] = *it;
        else if (it->is_number_integer() || it->is_number_unsigned())
            out[key] = it->dump();
    }
    const auto raw_3d_it = raw.find("3D");
    const json* raw_3d = raw_3d_it != raw.end() && raw_3d_it->is_object() ? &*raw_3d_it : nullptr;
    if (const auto value = read_int_field(raw, "layer_num", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["layer_num"] = static_cast<int>(*value);
    else if (raw_3d)
        if (const auto value = read_int_field(*raw_3d, "layer_num", std::numeric_limits<int>::min(),
                                              std::numeric_limits<int>::max()))
            out["layer_num"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw, "total_layer_num", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["total_layer_num"] = static_cast<int>(*value);
    else if (raw_3d)
        if (const auto value = read_int_field(*raw_3d, "total_layer_num", std::numeric_limits<int>::min(),
                                              std::numeric_limits<int>::max()))
            out["total_layer_num"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw, "queue_number", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["queue_number"] = static_cast<int>(*value);
    if (const auto it = raw.find("plate_idx"); it != raw.end() && (it->is_number_integer() || it->is_string()))
        out["plate_idx"] = *it;
    else if (const auto it = raw.find("plate_id"); it != raw.end() && (it->is_number_integer() || it->is_string()))
        out["plate_idx"] = *it;
    if (const auto value = read_int_field(raw, "job_attr", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["job_attr"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw, "cali_version", 0, std::numeric_limits<int>::max()))
        out["cali_version"] = static_cast<int>(*value);

    if (const auto value = read_int_field(raw, "print_error", 0, 2147483647))
        out["print_error"] = static_cast<int>(*value);
    else if (const auto it = raw.find("mc_print_error_code"); it != raw.end()) {
        int parsed = 0;
        if (it->is_number_integer()) {
            parsed = it->get<int>();
        } else if (it->is_string()) {
            if (const auto value = parse_int_string(it->get<std::string>(), 0, 2147483647))
                parsed = *value;
        }
        if (parsed >= 0)
            out["print_error"] = parsed;
    }
    if (!out.contains("print_error"))
        out["print_error"] = 0;
    if (const auto value = raw_string_field(raw, "message"))
        out["message"] = *value;

    // Filament change progress: only main 0 (idle) and 1 (a load or unload runs) are defined
    // canonical values; reserved vendor main values report no step.
    if (const auto value = raw_ams_status_value(raw)) {
        const int main = (*value >> 8) & 0xFF;
        const int sub  = *value & 0xFF;
        out["ams_status"] = main == 1 ? ((1 << 8) | sub) : 0;
    }

    {
        json hms = json::array();
        if (const auto hms_it = raw.find("hms"); hms_it != raw.end() && hms_it->is_array()) {
            for (const json& item : *hms_it) {
                if (!item.is_object())
                    continue;
                const auto attr = read_int_field(item, "attr", 0, 2147483647);
                const auto code = read_int_field(item, "code", 0, 2147483647);
                if (!attr || !code)
                    continue;
                json hms_item = json{{"attr", static_cast<int>(*attr)}, {"code", static_cast<int>(*code)}};
                if (const auto message = raw_string_field(item, "message"))
                    hms_item["message"] = *message;
                hms.push_back(std::move(hms_item));
            }
        }
        out["hms"] = std::move(hms);
    }
    {
        json s_obj = json::array();
        if (const auto it = raw.find("s_obj"); it != raw.end() && it->is_array()) {
            for (const json& value : *it)
                if (const auto id = read_int_json(value, 0, std::numeric_limits<int>::max()))
                    s_obj.push_back(static_cast<int>(*id));
        }
        out["s_obj"] = std::move(s_obj);
    }

    // Stage fields
    if (const auto stg_it = raw.find("stg"); stg_it != raw.end() && stg_it->is_array()) {
        json stages = json::array();
        for (const json& value : *stg_it)
            if (const auto id = read_int_json(value, 0, 2147483647))
                stages.push_back(static_cast<int>(*id));
        out["stg"] = std::move(stages);
    }
    if (const auto value = read_int_field(raw, "stg_cur", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["stg_cur"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw, "stg_cd", 0, 2147483647))
        out["stg_cd"] = static_cast<int>(*value);
    if (const auto value = read_int_field(raw, "gcode_line_number", 0, 2147483647)) {
        out["gcode_line_number"] = static_cast<int>(*value);
    } else if (const auto it = raw.find("mc_print_line_number"); it != raw.end()) {
        int parsed = -1;
        if (it->is_string())
            parsed = parse_int_string(it->get<std::string>(), 0, 2147483647).value_or(-1);
        else if (const auto value = read_int_json(*it, 0, 2147483647))
            parsed = static_cast<int>(*value);
        if (parsed >= 0)
            out["gcode_line_number"] = parsed;
    }

    // Temperatures
    for (const char* key : {"nozzle_temper", "nozzle_target_temper", "bed_temper", "bed_target_temper",
                            "frame_temper"}) {
        const auto it = raw.find(key);
        if (it != raw.end() && it->is_number())
            out[key] = *it;
    }
    if (has_chamber_sensor) {
        for (const char* key : {"chamber_temper", "ctt"}) {
            const auto it = raw.find(key);
            if (it != raw.end() && it->is_number())
                out[key] = *it;
        }
    }
    const auto raw_device_it = raw.find("device");
    const json* raw_device = raw_device_it != raw.end() && raw_device_it->is_object() ? &*raw_device_it : nullptr;
    if (raw_device) {
        if (!out.contains("bed_temper") || !out.contains("bed_target_temper")) {
            if (const auto bed_it = raw_device->find("bed_temp"); bed_it != raw_device->end()) {
                if (const auto packed = read_packed_u32(*bed_it)) {
                    if (!out.contains("bed_temper"))
                        out["bed_temper"] = static_cast<int>(*packed & 0xFFFFu);
                    if (!out.contains("bed_target_temper"))
                        out["bed_target_temper"] = static_cast<int>((*packed >> 16) & 0xFFFFu);
                }
            }
        }
        if (has_chamber_sensor) {
            if (const auto ctc_it = raw_device->find("ctc"); ctc_it != raw_device->end() && ctc_it->is_object()) {
                if (const auto info_it = ctc_it->find("info"); info_it != ctc_it->end() && info_it->is_object()) {
                    if (const auto temp_it = info_it->find("temp"); temp_it != info_it->end()) {
                        if (const auto packed = read_packed_u32(*temp_it)) {
                            // The packed pair takes the legacy reader's precedence over the flat fields.
                            out["chamber_temper"] = static_cast<int>(*packed & 0xFFFFu);
                            out["ctt"] = static_cast<int>((*packed >> 16) & 0xFFFFu);
                        }
                    }
                }
            }
        }
    }
    // Ranges and limits: profile fallback when the status omits them.
    for (const char* key : {"nozzle_temp_range", "bed_temp_range"}) {
        if (const auto it = raw.find(key); it != raw.end() && it->is_array()) {
            json values = json::array();
            for (const json& value : *it)
                if (value.is_number_integer())
                    values.push_back(value);
            if (values.size() >= 2)
                out[key] = std::move(values);
        } else if (const auto pit = profile_print.find(key); pit != profile_print.end() && pit->is_array()) {
            json values = json::array();
            for (const json& value : *pit)
                if (value.is_number_integer())
                    values.push_back(value);
            if (values.size() >= 2)
                out[key] = std::move(values);
        }
    }
    if (const auto value = read_int_field(raw, "bed_temperature_limit", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max())) {
        out["bed_temperature_limit"] = static_cast<int>(*value);
    } else if (const auto value = read_int_field(profile_print, "bed_temperature_limit", std::numeric_limits<int>::min(),
                                                 std::numeric_limits<int>::max())) {
        out["bed_temperature_limit"] = static_cast<int>(*value);
    }

    // Connectivity and misc telemetry
    if (const auto value = raw_string_field(raw, "wifi_signal"))
        out["wifi_signal"] = *value;
    if (const auto net_it = raw.find("net"); net_it != raw.end() && net_it->is_object()) {
        json net = json::object();
        if (const auto conf = read_int_field(*net_it, "conf", std::numeric_limits<int>::min(),
                                             std::numeric_limits<int>::max()))
            net["conf"] = static_cast<int>(*conf);
        if (const auto info_it = net_it->find("info"); info_it != net_it->end() && info_it->is_array()) {
            json info = json::array();
            for (const json& entry : *info_it) {
                if (!entry.is_object())
                    continue;
                json item = json::object();
                if (const auto ip = read_int_field(entry, "ip", 0, 0xFFFFFFFFll))
                    item["ip"] = static_cast<long long>(*ip);
                if (!item.empty())
                    info.push_back(std::move(item));
            }
            if (!info.empty())
                net["info"] = std::move(info);
        }
        if (!net.empty())
            out["net"] = std::move(net);
    }
    if (const auto online_it = raw.find("online"); online_it != raw.end() && online_it->is_object()) {
        json online = json::object();
        if (const auto value = raw_bool_field(*online_it, "ahb"))
            online["ahb"] = *value;
        if (const auto value = raw_bool_field(*online_it, "rfid"))
            online["rfid"] = *value;
        if (const auto value = read_int_field(*online_it, "version", std::numeric_limits<int>::min(),
                                              std::numeric_limits<int>::max()))
            online["version"] = static_cast<int>(*value);
        if (!online.empty())
            out["online"] = std::move(online);
    }

    // Fans, speed, lights
    if (const auto value = read_int_field(raw, "fan_gear", 0, 0xFFFFFF))
        out["fan_gear"] = static_cast<int>(*value);
    for (const char* key : {"cooling_fan_speed", "big_fan1_speed", "big_fan2_speed", "heatbreak_fan_speed"})
        if (const auto value = raw_string_field(raw, key))
            out[key] = *value;
    if (const auto value = read_int_field(raw, "spd_mag", std::numeric_limits<int>::min(),
                                          std::numeric_limits<int>::max()))
        out["spd_mag"] = static_cast<int>(*value);
    {
        std::optional<int> speed;
        if (const auto value = read_int_field(raw, "spd_lvl", 1, 4))
            speed = static_cast<int>(*value);
        else if (const auto cfg = read_hex_bits(raw, "cfg", 64)) {
            const int candidate = cfg->bit(8, 3);
            if (candidate >= 1 && candidate <= 4)
                speed = candidate;
        }
        if (speed)
            out["spd_lvl"] = *speed;
    }
    if (const auto lights_it = raw.find("lights_report"); lights_it != raw.end() && lights_it->is_array()) {
        json lights = json::array();
        for (const json& light : *lights_it) {
            if (!light.is_object())
                continue;
            const auto node = raw_string_field(light, "node");
            const auto mode = raw_string_field(light, "mode");
            if (!node || !mode)
                continue;
            if (*mode != "on" && *mode != "off" && *mode != "flashing")
                continue;
            // The lamp switch sets every light listed here, and on a Bambu printer it sets only the chamber lights.
            if (*node != "chamber_light" && *node != "chamber_light2")
                continue;
            lights.push_back(json{{"node", *node}, {"mode", *mode}});
        }
        out["lights_report"] = std::move(lights);
    } else if (const auto cfg = read_hex_bits(raw, "cfg", 64)) {
        out["lights_report"] = json::array(
            {json{{"node", "chamber_light"}, {"mode", cfg->bit(7) == 1 ? "on" : "off"}}});
    }

    // Print options and homed axes
    {
        const auto cfg  = read_hex_bits(raw, "cfg", 64);
        const auto home = read_packed_u32_field(raw, "home_flag");
        static const std::set<std::string> canonical_options = {
            "auto_recovery", "sound_enable", "nozzle_blob_detect", "filament_tangle_detect",
            "auto_switch_filament", "air_print_detect", "idle_heating_protection"};
        json options = json::object();
        if (const auto it = raw.find("print_options"); it != raw.end() && it->is_object()) {
            for (const auto& [key, value] : it->items()) {
                if (key == "air_purification") {
                    if (const auto level = read_int_json(value, 0, 2))
                        options[key] = static_cast<int>(*level);
                } else if (canonical_options.count(key) != 0 && value.is_boolean()) {
                    options[key] = value;
                }
            }
        }
        auto set_option = [&](const char* key, std::optional<bool> value) {
            if (value && !options.contains(key))
                options[key] = *value;
        };
        auto bit_or_home = [&](int cfg_bit, int home_bit) -> std::optional<bool> {
            if (const auto bit = cfg ? std::optional<bool>(cfg->bit(cfg_bit) != 0) : std::nullopt)
                return bit;
            if (home)
                return bit_value(*home, home_bit) != 0;
            return std::nullopt;
        };
        set_option("auto_recovery", bit_or_home(16, 4));
        set_option("auto_switch_filament", bit_or_home(18, 10));
        set_option("sound_enable", bit_or_home(22, 17));
        set_option("filament_tangle_detect", bit_or_home(23, 20));
        set_option("nozzle_blob_detect", bit_or_home(24, 24));
        if (home)
            set_option("air_print_detect", bit_value(*home, 28) != 0);
        if (!options.contains("idle_heating_protection")) {
            // Legacy 2-bit readback: 0 off, 1 on, 2 temporarily unavailable (omitted canonically).
            std::optional<int> level;
            if (raw_device) {
                if (const auto settings_it = raw_device->find("settings");
                    settings_it != raw_device->end() && settings_it->is_object())
                    level = read_int_field(*settings_it, "idle_heating_protection", 0, 2);
            }
            if (!level && cfg)
                level = cfg->bit(32, 2);
            if (level && *level <= 1)
                options["idle_heating_protection"] = *level == 1;
        }
        if (!options.contains("air_purification") && cfg) {
            const int level = cfg->bit(36, 2);
            if (level >= 0 && level <= 2)
                options["air_purification"] = level;
        }
        if (!options.empty())
            out["print_options"] = std::move(options);

        std::optional<std::string> homed;
        if (const auto value = raw_string_field(raw, "homed_axes")) {
            bool valid = true;
            for (char c : *value)
                if (c != 'x' && c != 'y' && c != 'z')
                    valid = false;
            if (valid)
                homed = *value;
        }
        if (!homed && home) {
            std::string axes;
            if (*home == 0) {
                // Vendor home_flag 0 means all axes homed; OPCP empty means none are.
                axes = "xyz";
            } else {
                if ((*home & 1u) != 0)
                    axes += 'x';
                if ((*home & 2u) != 0)
                    axes += 'y';
                if ((*home & 4u) != 0)
                    axes += 'z';
            }
            homed = axes;
        }
        if (homed)
            out["homed_axes"] = *homed;
        if (const auto value = raw_string_field(raw, "home_state");
            value && (*value == "idle" || *value == "homing" || *value == "failed"))
            out["home_state"] = *value;
    }

    // Slots: the source group is the only vendor AMS representation; masks and unit info stay
    // private and only canonical slot records are projected.
    const auto raw_rack = translate_raw_nozzle_rack(raw);
    json rack_feeds;
    if (raw_rack.present && raw_rack.kind == "direct") {
        rack_feeds = {{"rack_id", raw_rack.id},
                      {"holders", json::array()},
                      {"feeds", json::array()}};
    }
    project_slot_group(raw, rack_feeds, out);

    // Camera and AI modules
    project_xcam(raw, flags, out);
    project_ipcam(raw, profile_print, json::object(), json::object(), out);

    // Upgrade state
    {
        json upgrade = json::object();
        const auto raw_upgrade_it = raw.find("upgrade_state");
        if (raw_upgrade_it != raw.end() && raw_upgrade_it->is_object()) {
            const json& src = *raw_upgrade_it;
            for (const char* key : {"status", "progress", "module", "message", "ota_new_version_number"})
                if (const auto value = raw_string_field(src, key))
                    upgrade[key] = *value;
            for (const char* key : {"new_version_state", "err_code"})
                if (const auto value = read_int_field(src, key, std::numeric_limits<int>::min(),
                                                      std::numeric_limits<int>::max()))
                    upgrade[key] = static_cast<int>(*value);
            if (const auto value = read_int_field(src, "dis_state", 0, 3))
                upgrade["dis_state"] = static_cast<int>(*value);
            if (const auto value = raw_bool_field(src, "force_upgrade"))
                upgrade["force_upgrade"] = *value;
            if (const auto value = raw_bool_field(src, "consistency_request"))
                upgrade["consistency_request"] = *value;
            if (const auto list_it = src.find("new_ver_list"); list_it != src.end() && list_it->is_array()) {
                json list = json::array();
                for (const json& item : *list_it) {
                    if (!item.is_object())
                        continue;
                    json entry = json::object();
                    for (const char* key : {"name", "cur_ver", "new_ver"})
                        if (const auto value = raw_string_field(item, key))
                            entry[key] = *value;
                    if (!entry.empty())
                        list.push_back(std::move(entry));
                }
                upgrade["new_ver_list"] = std::move(list);
            }
            if (const auto profiles_it = src.find("module_profiles");
                profiles_it != src.end() && profiles_it->is_array()) {
                json                   modules = json::array();
                std::set<std::string> seen_modules;
                for (const json& raw_module : *profiles_it) {
                    if (!raw_module.is_object())
                        continue;
                    const auto module = raw_string_field(raw_module, "module");
                    if (!module || module->empty() || !seen_modules.insert(*module).second)
                        continue;
                    const auto raw_profiles_it = raw_module.find("profiles");
                    if (raw_profiles_it == raw_module.end() || !raw_profiles_it->is_array())
                        continue;
                    json             profiles = json::array();
                    std::set<std::string> profile_ids;
                    for (const json& raw_profile : *raw_profiles_it) {
                        if (!raw_profile.is_object())
                            continue;
                        const auto id      = raw_string_field(raw_profile, "id");
                        const auto name    = raw_string_field(raw_profile, "name");
                        const auto version = raw_string_field(raw_profile, "version");
                        if (!id || id->empty() || !name || !version || !profile_ids.insert(*id).second)
                            continue;
                        profiles.push_back(json{{"id", *id}, {"name", *name}, {"version", *version}});
                    }
                    const auto selected_it = raw_module.find("selected_id");
                    const auto running_it  = raw_module.find("running_id");
                    if (selected_it == raw_module.end() || running_it == raw_module.end())
                        continue;
                    std::optional<std::string> selected_id;
                    if (selected_it->is_string())
                        selected_id = selected_it->get<std::string>();
                    else if (!selected_it->is_null())
                        continue;
                    std::optional<std::string> running_id;
                    if (running_it->is_string())
                        running_id = running_it->get<std::string>();
                    else if (!running_it->is_null())
                        continue;
                    if (selected_id && profile_ids.count(*selected_id) == 0)
                        continue;
                    if (running_id && profile_ids.count(*running_id) == 0)
                        continue;
                    const auto state = raw_string_field(raw_module, "state");
                    if (!state || (*state != "idle" && *state != "switching"))
                        continue;
                    json entry = json{{"module", *module},
                                      {"profiles", std::move(profiles)},
                                      {"selected_id", selected_id ? json(*selected_id) : json(nullptr)},
                                      {"running_id", running_id ? json(*running_id) : json(nullptr)},
                                      {"state", *state}};
                    modules.push_back(std::move(entry));
                }
                upgrade["module_profiles"] = std::move(modules);
            }
        }
        // mc_for_ams_firmware and the per-module version aliases have no canonical status home
        // (they stay internal to the manifest capability guards); only documented upgrade_state
        // fields are projected. This is lossy for clients that read the legacy vendor field.
        if (!upgrade.contains("force_upgrade")) {
            if (const auto value = raw_bool_field(raw, "force_upgrade"))
                upgrade["force_upgrade"] = *value;
            else if (const auto cfg = read_hex_bits(raw, "cfg", 64))
                upgrade["force_upgrade"] = cfg->bit(2) != 0;
        }
        if (!upgrade.empty())
            out["upgrade_state"] = std::move(upgrade);
    }

    // Device block
    {
        json device = json::object();
        project_tools_and_nozzles(raw, raw_rack, rack_feeds, device);
        project_device_hardware(raw, profile_print, out, device);
        if (!device.empty())
            out["device"] = std::move(device);
    }
    if (rack_feeds.is_object())
        out["extensions"]["orca.rack_feeds"] = std::move(rack_feeds);

    // The flat nozzle temperatures report tool 0. When the vendor sent a packed tool block, derive
    // them from canonical tool 0 so the tool block and flat fields cannot disagree (and never let
    // a stale flat pair overwrite tool 0).
    {
        bool packed_tools = false;
        if (const auto rd = raw.find("device"); rd != raw.end() && rd->is_object()) {
            if (const auto ext = rd->find("extruder"); ext != rd->end() && ext->is_object()) {
                if (const auto info = ext->find("info"); info != ext->end() && info->is_array())
                    packed_tools = !info->empty();
            }
        }
        if (packed_tools) {
            if (const auto dev = out.find("device"); dev != out.end() && dev->is_object()) {
                if (const auto ext = dev->find("extruder"); ext != dev->end() && ext->is_object()) {
                    if (const auto info = ext->find("info"); info != ext->end() && info->is_array()) {
                        for (const json& entry : *info) {
                            if (!entry.is_object())
                                continue;
                            const auto id = read_int_field(entry, "id", 0, 14);
                            if (!id || *id != 0)
                                continue;
                            if (const auto temp = read_int_field(entry, "temp", 0, 0xFFFFFFFFll)) {
                                const unsigned int packed = static_cast<unsigned int>(*temp);
                                out["nozzle_temper"]        = static_cast<int>(packed & 0xFFFFu);
                                out["nozzle_target_temper"] = static_cast<int>((packed >> 16) & 0xFFFFu);
                            }
                            break;
                        }
                    }
                }
            }
        }
    }

    // Storage gate: canonical sdcard is a boolean derived from raw sdcard or vendor state bits.
    {
        std::optional<bool> sdcard;
        if (const auto value = raw_bool_field(raw, "sdcard"))
            sdcard = *value;
        else {
            const auto aux  = read_hex_bits(raw, "aux", 64);
            const auto home = read_packed_u32_field(raw, "home_flag");
            if (aux)
                sdcard = aux->bit(12, 2) == 1;
            else if (home)
                sdcard = bit_value(*home, 8, 2) == 1;
        }
        if (sdcard)
            out["sdcard"] = *sdcard;
    }

    // Capability flags shared with status; manifest-only flags stay in the manifest.
    {
        const json* range_source = nullptr;
        if (profile_print.is_object() && profile_print.contains("support_chamber_temp_edit_range"))
            range_source = &profile_print;
        if (raw.is_object() && raw.contains("support_chamber_temp_edit_range"))
            range_source = &raw;
        for (auto it = flags.begin(); it != flags.end(); ++it) {
            const std::string& key = it.key();
            if (is_manifest_only_flag(key))
                continue;
            if (key == "support_chamber_temp_edit") {
                if (it.value().is_object()) {
                    const auto min_it = it.value().find("min");
                    const auto max_it = it.value().find("max");
                    if (min_it != it.value().end() && max_it != it.value().end()) {
                        out["support_chamber_temp_edit"] = true;
                        out["support_chamber_temp_edit_range"] = json::array({*min_it, *max_it});
                    }
                } else if (it.value().is_boolean()) {
                    out["support_chamber_temp_edit"] = it.value();
                    if (it.value().get<bool>() && range_source) {
                        const auto range_it = range_source->find("support_chamber_temp_edit_range");
                        if (range_it != range_source->end() && range_it->is_array() && range_it->size() >= 2)
                            out["support_chamber_temp_edit_range"] = json::array({(*range_it)[0], (*range_it)[1]});
                    }
                }
                continue;
            }
            if (it.value().is_boolean() || it.value().is_number_integer() || it.value().is_string() ||
                it.value().is_object())
                out[key] = it.value();
        }
    }

    rewrite_filament_ids(out, bambu_filament_id_map().to_orca);
    return out;
}

// ----------------------------------------------------------------------------
// Reply normalization and stateless compatibility translation
// ----------------------------------------------------------------------------

std::string lowercase_ascii(std::string text)
{
    for (char& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

void normalize_result_field(json& body)
{
    if (!body.is_object())
        return;
    const auto it = body.find("result");
    if (it == body.end())
        return;
    if (it->is_string()) {
        const std::string text = lowercase_ascii(it->get<std::string>());
        if (text == "success" || text == "ok" || text == "true") {
            body["result"] = 0;
            return;
        }
        if (text == "fail" || text == "failed" || text == "failure" || text == "error" ||
            text == "false" || text == "unsuccessful") {
            body["result"] = -1;
            return;
        }
        if (const auto parsed = parse_int_string(text, std::numeric_limits<int>::min(),
                                                 std::numeric_limits<int>::max())) {
            body["result"] = *parsed;
            return;
        }
        // An unknown non-numeric outcome is a failure, never an omitted (implicit success) result.
        body["result"] = -1;
        return;
    }
    if (it->is_boolean()) {
        body["result"] = it->get<bool>() ? 0 : -1;
        return;
    }
    if (it->is_number_integer() || it->is_number_unsigned())
        return;
    if (it->is_number_float()) {
        const double value = it->get<double>();
        if (std::isfinite(value) && std::trunc(value) == value &&
            value >= std::numeric_limits<int>::min() && value <= std::numeric_limits<int>::max())
            body["result"] = static_cast<int>(value);
        else
            body["result"] = -1;
        return;
    }
    body["result"] = -1;
}

bool reply_result_is_success(const json& body)
{
    if (!body.is_object())
        return false;
    const auto it = body.find("result");
    if (it == body.end())
        return true; // Bambu success replies on several commands omit result entirely.
    if (it->is_number_integer() || it->is_number_unsigned())
        return read_int_json(*it, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()).value_or(-1) == 0;
    if (it->is_string()) {
        const std::string text = lowercase_ascii(it->get<std::string>());
        return text == "success" || text == "ok";
    }
    return false;
}

void strip_forbidden_fields(json& value, const std::string& parent_key = {}, bool strip_vendor_only = true,
                            bool strip_status_only = false)
{
    if (value.is_object()) {
        static const std::set<std::string> forbidden = {
            "home_flag", "cfg", "fun", "fun2", "aux", "stat", "flag3", "bambu_additive",
            "job", "job_state", "printer_type",
            "password", "passwd", "pwd", "access_code", "user_access_code", "dev_access_code",
            "secret", "sec_link", "license", "auth_code", "code_verifier", "id_token",
            "provider_token", "provider_refresh_token", "client_secret", "api_key", "apikey",
            "credential", "liveview", "stream_url", "tutk_server", "agora_service", "brtc_service",
            "mode_bits", "bs_state", "tl_store_path_type", "tl_store_hpd_type", "current_liveview",
            "support_liveview_cams", "cam_present", "enable_record_cams", "support_record_cams",
            "laser_preview_res", "liveview_preview", "tray_now", "tray_tar", "tray_pre",
            "ams_exist_bits", "ams_exist_bits_raw", "tray_exist_bits", "tray_is_bbl_bits",
            "tray_read_done_bits", "tray_reading_bits", "unbind_ams_stat", "mc_for_ams_firmware"};
        static const std::set<std::string> status_only = {"mapping", "filament_mapping", "ams_mapping"};
        static const std::set<std::string> vendor_nozzle_only = {
            "wear", "fila_id", "color_m", "addr_id", "bind_ams", "exist", "hc", "pos",
            "info2", "holder", "step", "xcam_status", "hw_switch_state", "link_th_state",
            "link_ams_state", "mess_production_state"};
        std::vector<std::string> remove;
        for (auto it = value.begin(); it != value.end(); ++it) {
            const std::string& key = it.key();
            if (forbidden.count(key) != 0 ||
                (strip_status_only && status_only.count(key) != 0) ||
                (strip_vendor_only && vendor_nozzle_only.count(key) != 0) ||
                (key == "file" && parent_key == "ipcam") ||
                (key == "info" && (parent_key == "ams" || parent_key == "zone_info")) ||
                ((key == "src_id" || key == "tar_id") && parent_key != "upgrade") ||
                (key == "entries" && (parent_key == "nozzle" || parent_key == "holder")))
                remove.push_back(key);
        }
        for (const std::string& key : remove)
            value.erase(key);
        for (auto it = value.begin(); it != value.end(); ++it)
            strip_forbidden_fields(it.value(), it.key(), strip_vendor_only, strip_status_only);
    } else if (value.is_array()) {
        for (json& item : value)
            strip_forbidden_fields(item, parent_key, strip_vendor_only, strip_status_only);
    }
}

json sanitize_capability_flags(const json& flags)
{
    json out = json::object();
    if (!flags.is_object())
        return out;
    for (auto it = flags.begin(); it != flags.end(); ++it) {
        if (!is_canonical_support_flag(it.key()) || !is_valid_support_flag_value(it.key(), it.value()))
            continue;
        out[it.key()] = it.value();
    }
    return out;
}

json sanitize_topology_json(const json& raw)
{
    json out = json::object();
    if (!raw.is_object())
        return out;
    std::set<std::string> valid_tools;
    if (const auto tools_it = raw.find("tools"); tools_it != raw.end() && tools_it->is_array()) {
        json tools = json::array();
        for (const json& raw_tool : *tools_it) {
            if (!raw_tool.is_object())
                continue;
            const auto id = raw_string_field(raw_tool, "id");
            if (!id || !canonical_tool_index(*id) || !valid_tools.insert(*id).second)
                continue;
            json tool = json{{"id", *id}};
            if (const auto value = raw_bool_field(raw_tool, "filament_sensor"))
                tool["filament_sensor"] = *value;
            if (const auto value = raw_bool_field(raw_tool, "part_fan"))
                tool["part_fan"] = *value;
            if (const auto ms_it = raw_tool.find("material_support");
                ms_it != raw_tool.end() && ms_it->is_object()) {
                json ms = json::object();
                for (auto it = ms_it->begin(); it != ms_it->end(); ++it)
                    if (!it.key().empty() && it.value().is_boolean())
                        ms[it.key()] = it.value();
                if (!ms.empty())
                    tool["material_support"] = std::move(ms);
            }
            tools.push_back(std::move(tool));
        }
        if (!tools.empty())
            out["tools"] = std::move(tools);
    }
    if (const auto racks_it = raw.find("nozzle_racks"); racks_it != raw.end() && racks_it->is_array()) {
        json                   racks = json::array();
        std::set<std::string> rack_ids;
        for (const json& raw_rack : *racks_it) {
            if (!raw_rack.is_object())
                continue;
            const auto id = raw_string_field(raw_rack, "id");
            const auto kind = raw_string_field(raw_rack, "kind");
            if (!id || id->empty() || !rack_ids.insert(*id).second || !kind ||
                (*kind != "shared" && *kind != "direct"))
                continue;
            json            positions = json::array();
            std::set<int>   pos_ids;
            const auto      pos_it = raw_rack.find("positions");
            if (pos_it != raw_rack.end() && pos_it->is_array()) {
                for (const json& raw_pos : *pos_it) {
                    if (!raw_pos.is_object())
                        continue;
                    const auto pos_id = read_int_field(raw_pos, "id", 0, std::numeric_limits<int>::max());
                    if (!pos_id || !pos_ids.insert(static_cast<int>(*pos_id)).second)
                        continue;
                    const auto tools_it = raw_pos.find("tools");
                    if (tools_it == raw_pos.end() || !tools_it->is_array())
                        continue;
                    json                   tools = json::array();
                    std::set<std::string> seen;
                    for (const json& t : *tools_it) {
                        if (!t.is_string())
                            continue;
                        const std::string& tid = t.get_ref<const std::string&>();
                        if (canonical_tool_index(tid) && seen.insert(tid).second)
                            tools.push_back(tid);
                    }
                    if (tools.empty())
                        continue;
                    positions.push_back(json{{"id", static_cast<int>(*pos_id)}, {"tools", std::move(tools)}});
                }
            }
            racks.push_back(json{{"id", *id}, {"kind", *kind}, {"positions", std::move(positions)}});
        }
        if (!racks.empty())
            out["nozzle_racks"] = std::move(racks);
    }
    if (const auto units_it = raw.find("material_units");
        units_it != raw.end() && units_it->is_array()) {
        json            units = json::array();
        std::set<int>   unit_ids;
        for (const json& raw_unit : *units_it) {
            if (!raw_unit.is_object())
                continue;
            const auto ams_id = read_int_field(raw_unit, "ams_id", 0, 239);
            const auto model  = raw_string_field(raw_unit, "model");
            const auto lanes  = read_int_field(raw_unit, "lane_count", 1, 64);
            const auto dryer  = raw_bool_field(raw_unit, "dryer");
            const auto rfid   = raw_bool_field(raw_unit, "rfid");
            if (!ams_id || !model || !lanes || !dryer || !rfid ||
                !unit_ids.insert(static_cast<int>(*ams_id)).second)
                continue;
            json unit = json{{"ams_id", static_cast<int>(*ams_id)},
                             {"model", *model},
                             {"lane_count", static_cast<int>(*lanes)},
                             {"dryer", *dryer},
                             {"rfid", *rfid}};
            if (const auto sn = raw_string_field(raw_unit, "sn"); sn && !sn->empty())
                unit["sn"] = *sn;
            if (const auto name_it = raw_unit.find("unit_name");
                name_it != raw_unit.end() && (name_it->is_string() || name_it->is_null()))
                unit["unit_name"] = *name_it;
            if (*dryer) {
                const auto min_it = read_int_field(raw_unit, "dry_temp_min", std::numeric_limits<int>::min(),
                                                   std::numeric_limits<int>::max());
                const auto max_it = read_int_field(raw_unit, "dry_temp_max", std::numeric_limits<int>::min(),
                                                   std::numeric_limits<int>::max());
                if (!min_it || !max_it)
                    continue;
                unit["dry_temp_min"] = static_cast<int>(*min_it);
                unit["dry_temp_max"] = static_cast<int>(*max_it);
            }
            const auto feeds_it = raw_unit.find("feeds");
            if (feeds_it == raw_unit.end() || !feeds_it->is_array())
                continue;
            json                   feeds = json::array();
            std::set<std::string> seen_feeds;
            for (const json& t : *feeds_it) {
                if (!t.is_string())
                    continue;
                const std::string& tid = t.get_ref<const std::string&>();
                if (canonical_tool_index(tid) && seen_feeds.insert(tid).second)
                    feeds.push_back(tid);
            }
            if (feeds.empty())
                continue;
            unit["feeds"] = std::move(feeds);
            if (const auto lane_feeds_it = raw_unit.find("lane_feeds");
                lane_feeds_it != raw_unit.end() && lane_feeds_it->is_array() &&
                static_cast<int>(lane_feeds_it->size()) == static_cast<int>(*lanes)) {
                json                   lane_feeds = json::array();
                bool                   usable     = true;
                for (const json& t : *lane_feeds_it) {
                    if (!t.is_string() || !canonical_tool_index(t.get_ref<const std::string&>())) {
                        usable = false;
                        break;
                    }
                    lane_feeds.push_back(t);
                }
                if (usable)
                    unit["lane_feeds"] = std::move(lane_feeds);
            }
            if (const auto env_it = raw_unit.find("environment");
                env_it != raw_unit.end() && env_it->is_object()) {
                if (const auto h = raw_bool_field(*env_it, "humidity_sensor"))
                    unit["environment"] = json{{"humidity_sensor", *h}};
            }
            if (const auto zones_it = raw_unit.find("zones");
                zones_it != raw_unit.end() && zones_it->is_array()) {
                json            zones = json::array();
                std::set<int>   zone_ids;
                std::set<int>   dry_slots;
                for (const json& raw_zone : *zones_it) {
                    if (!raw_zone.is_object())
                        continue;
                    const auto zone_id =
                        read_int_field(raw_zone, "zone_id", 0, std::numeric_limits<int>::max());
                    const auto z_dryer = raw_bool_field(raw_zone, "dryer");
                    const auto slots_it = raw_zone.find("zone_slots");
                    if (!zone_id || !z_dryer || !zone_ids.insert(static_cast<int>(*zone_id)).second)
                        continue;
                    if (slots_it == raw_zone.end() || !slots_it->is_array())
                        continue;
                    json          slots = json::array();
                    std::set<int> slot_set;
                    bool          usable = true;
                    for (const json& slot : *slots_it) {
                        const auto value = read_int_json(slot, 0, 63);
                        if (!value || *value >= *lanes || !slot_set.insert(static_cast<int>(*value)).second) {
                            usable = false;
                            break;
                        }
                        slots.push_back(static_cast<int>(*value));
                    }
                    if (!usable)
                        continue;
                    if (*z_dryer) {
                        bool overlap = false;
                        for (int slot : slot_set)
                            if (dry_slots.count(slot) != 0)
                                overlap = true;
                        if (overlap)
                            continue;
                        for (int slot : slot_set)
                            dry_slots.insert(slot);
                    }
                    json zone = json{{"zone_id", static_cast<int>(*zone_id)},
                                     {"zone_slots", std::move(slots)},
                                     {"dryer", *z_dryer}};
                    if (const auto min_it = read_int_field(raw_zone, "dry_temp_min",
                                                           std::numeric_limits<int>::min(),
                                                           std::numeric_limits<int>::max()))
                        zone["dry_temp_min"] = static_cast<int>(*min_it);
                    if (const auto max_it = read_int_field(raw_zone, "dry_temp_max",
                                                           std::numeric_limits<int>::min(),
                                                           std::numeric_limits<int>::max()))
                        zone["dry_temp_max"] = static_cast<int>(*max_it);
                    if (const auto h = raw_bool_field(raw_zone, "humidity_sensor"))
                        zone["humidity_sensor"] = *h;
                    zones.push_back(std::move(zone));
                }
                if (!zones.empty())
                    unit["zones"] = std::move(zones);
            }
            if (units.size() < 64)
                units.push_back(std::move(unit));
        }
        if (!units.empty() || units_it->empty())
            out["material_units"] = std::move(units);
    }
    return out;
}

void sanitize_capability_reply(json& doc)
{
    if (!doc.is_object())
        return;
    strip_forbidden_fields(doc);
    const auto info_it = doc.find("info");
    if (info_it == doc.end() || !info_it->is_object())
        return;
    json& info = *info_it;
    if (raw_string_field(info, "command").value_or("") != "get_capabilities")
        return;
    static const std::set<std::string> info_keys = {
        "command", "sequence_id", "result", "reason", "err_code", "message",
        "protocol_version", "schema_version", "agent_id", "capabilities", "custom"};
    std::vector<std::string> remove;
    for (auto it = info.begin(); it != info.end(); ++it)
        if (info_keys.count(it.key()) == 0)
            remove.push_back(it.key());
    for (const std::string& key : remove)
        info.erase(key);
    if (!info.contains("capabilities") || !info["capabilities"].is_object())
        return;
    const json& raw_caps = info["capabilities"];
    json        caps     = json::object();
    if (const auto source = raw_string_field(raw_caps, "source"); source)
        caps["source"] = *source;
    if (const auto cal_it = raw_caps.find("calibration");
        cal_it != raw_caps.end() && cal_it->is_object()) {
        if (const auto method_it = cal_it->find("pa_auto_method"); method_it != cal_it->end()) {
            if ((method_it->is_string() && (method_it->get_ref<const std::string&>() == "standard" ||
                                            method_it->get_ref<const std::string&>() == "slot_aware")) ||
                method_it->is_null())
                caps["calibration"] = json{{"pa_auto_method", *method_it}};
        }
    }
    if (const auto modes_it = raw_caps.find("device_modes");
        modes_it != raw_caps.end() && modes_it->is_array()) {
        json              modes = json::array();
        std::set<std::string> seen;
        for (const json& mode : *modes_it) {
            if (!mode.is_string())
                continue;
            const std::string& value = mode.get_ref<const std::string&>();
            if ((value == "fdm" || value == "laser" || value == "cutting") && seen.insert(value).second)
                modes.push_back(value);
        }
        if (!modes.empty())
            caps["device_modes"] = std::move(modes);
    }
    if (const auto kinds_it = raw_caps.find("extension_types");
        kinds_it != raw_caps.end() && kinds_it->is_array()) {
        json              kinds = json::array();
        std::set<std::string> seen;
        for (const json& kind : *kinds_it) {
            if (!kind.is_string())
                continue;
            const std::string& value = kind.get_ref<const std::string&>();
            if ((value == "cutter" || value == "laser" || value == "fan" || value == "other") &&
                seen.insert(value).second)
                kinds.push_back(value);
        }
        if (!kinds.empty())
            caps["extension_types"] = std::move(kinds);
    }
    if (const auto flags_it = raw_caps.find("flags"); flags_it != raw_caps.end() && flags_it->is_object())
        caps["flags"] = sanitize_capability_flags(*flags_it);
    if (const auto model_it = raw_caps.find("machine_model");
        model_it != raw_caps.end() && model_it->is_object()) {
        json model = json::object();
        if (const auto name = raw_string_field(*model_it, "name"))
            model["name"] = *name;
        if (const auto id = raw_string_field(*model_it, "model_id"))
            model["model_id"] = *id;
        if (!model.empty())
            caps["machine_model"] = std::move(model);
    }
    if (const auto topo_it = raw_caps.find("topology");
        topo_it != raw_caps.end() && topo_it->is_object()) {
        json topology = sanitize_topology_json(*topo_it);
        if (!topology.empty())
            caps["topology"] = std::move(topology);
    }
    info["capabilities"] = std::move(caps);
}

std::optional<json> status_sequence_id(const json& print);

void sanitize_command_reply_fields(json& doc)
{
    if (!doc.is_object())
        return;
    const auto print_it = doc.find("print");
    if (print_it == doc.end() || !print_it->is_object())
        return;
    json& print = *print_it;
    // The vendor replies to an airflow mode command with its legacy command name and mode echoes.
    // Present the canonical command and keep only the reply outcome fields.
    if (const auto command = raw_string_field(print, "command"); command && *command == "set_airduct") {
        print["command"] = "set_airflow";
        print.erase("modeId");
        print.erase("submode");
    }
    if (const auto sequence = status_sequence_id(print))
        print["sequence_id"] = *sequence;

    const auto mapping_it = print.find("mapping");
    if (mapping_it == print.end())
        return;
    bool  valid   = mapping_it->is_array();
    json  mapping = json::array();
    if (valid) {
        for (const json& item : *mapping_it) {
            const auto value = read_int_json(item, -1, 65535);
            if (!value) {
                valid = false;
                break;
            }
            mapping.push_back(static_cast<int>(*value));
        }
    }
    if (valid) {
        print["mapping"] = std::move(mapping);
        return;
    }
    print.erase("mapping");
    if (raw_string_field(print, "command").value_or("") == "get_auto_nozzle_mapping")
        print["result"] = -1;
}

void normalize_reply_envelope(json& doc)
{
    if (!doc.is_object())
        return;
    std::optional<std::string> get_access_code_reply;
    for (const char* ns : {"print", "info", "camera", "xcam", "upgrade", "files", "pushing", "system", "event"}) {
        const auto it = doc.find(ns);
        if (it == doc.end() || !it->is_object())
            continue;
        normalize_result_field(*it);
        if (std::string_view(ns) == "system") {
            if (raw_string_field(*it, "command").value_or("") == "get_access_code") {
                if (const auto code_it = it->find("access_code");
                    code_it != it->end() && code_it->is_string() && !code_it->get_ref<const std::string&>().empty())
                    get_access_code_reply = code_it->get<std::string>();
                // BBL replies may carry a numeric sequence id; canonical replies use a decimal string
                // so the agent can correlate it with its pending request.
                if (const auto seq_it = it->find("sequence_id");
                    seq_it != it->end() && !seq_it->is_string()) {
                    if (seq_it->is_number_unsigned()) {
                        try { *seq_it = std::to_string(seq_it->get<unsigned long long>()); } catch (...) {}
                    } else if (seq_it->is_number_integer()) {
                        try {
                            const long long value = seq_it->get<long long>();
                            if (value >= 0)
                                *seq_it = std::to_string(value);
                        } catch (...) {}
                    }
                }
            }
            it->erase("access_code"); // stripped everywhere except the agent's correlated access-code reply path
        }
    }
    sanitize_command_reply_fields(doc);
    sanitize_capability_reply(doc);
    strip_forbidden_fields(doc);
    if (get_access_code_reply) {
        if (const auto system_it = doc.find("system"); system_it != doc.end() && system_it->is_object())
            (*system_it)["access_code"] = *get_access_code_reply;
    }
    rewrite_filament_ids(doc, bambu_filament_id_map().to_orca);
}

std::optional<json> status_sequence_id(const json& print)
{
    if (!print.is_object())
        return std::nullopt;
    const auto it = print.find("sequence_id");
    if (it == print.end())
        return std::nullopt;
    if (it->is_string()) {
        const std::string& value = it->get_ref<const std::string&>();
        if (value.empty())
            return std::nullopt;
        return json(value);
    }
    if (it->is_number_unsigned()) {
        try {
            return json(std::to_string(it->get<unsigned long long>()));
        } catch (...) {
            return std::nullopt;
        }
    }
    if (it->is_number_integer()) {
        try {
            const long long value = it->get<long long>();
            if (value >= 0)
                return json(std::to_string(value));
        } catch (...) {
        }
    }
    return std::nullopt;
}

std::optional<long long> status_t_utc(const json& envelope, const json& print)
{
    for (const json* source : {&envelope, &print}) {
        if (!source->is_object())
            continue;
        const auto it = source->find("t_utc");
        if (it != source->end() && !it->is_boolean() && it->is_number_integer())
            if (const auto value = read_int_json(*it, 0, std::numeric_limits<long long>::max()))
                return *value;
    }
    return std::nullopt;
}

std::optional<int> canonical_status_msg(const json& print)
{
    if (!print.is_object())
        return std::nullopt;
    const auto it = print.find("msg");
    if (it == print.end())
        return 0; // BBL LAN reports without msg are full snapshots.
    if (it->is_number_integer()) {
        const auto value = read_int_json(*it, 0, 1);
        if (value)
            return static_cast<int>(*value);
        return std::nullopt;
    }
    if (it->is_string()) {
        if (it->get<std::string>() == "0")
            return 0;
        if (it->get<std::string>() == "1")
            return 1;
    }
    return std::nullopt;
}

std::string stateless_translate_payload(std::string json_text)
{
    json doc = json::parse(json_text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object())
        return "{}";

    const auto print_it = doc.find("print");
    if (print_it != doc.end() && print_it->is_object()) {
        const std::string command = raw_string_field(*print_it, "command").value_or("");
        if (print_it->contains("result")) {
            // A push_status is never a reply; reject it instead of forwarding raw vendor fields.
            if (command == "push_status")
                return "{}";
        } else {
            const auto msg = canonical_status_msg(*print_it);
            if (command == "push_status" && msg) {
                try {
                    json raw_print = *print_it;
                    clear_absent_raw_trays(raw_print);
                    const std::string reported_model = raw_string_field(raw_print, "printer_type").value_or("");
                    const std::string model = resolve_model_identity(reported_model);
                    const json        flags = build_capability_flags(raw_print, json::object(), model, nullptr);
                    json              fields = build_canonical_print(raw_print, json::object(), model, flags);
                    fields["command"] = "push_status";
                    fields["msg"]     = *msg;
                    if (const auto sequence = status_sequence_id(raw_print))
                        fields["sequence_id"] = *sequence;
                    json envelope = json::object();
                    if (const auto t_utc = status_t_utc(doc, raw_print))
                        envelope["t_utc"] = *t_utc;
                    envelope["print"] = std::move(fields);
                    rewrite_filament_ids(envelope, bambu_filament_id_map().to_orca);
                    return envelope.dump();
                } catch (const std::exception& e) {
                    BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: OPCP status projection failed: " << e.what();
                    return "{}";
                }
            }
        }
    }

    bool reply_shape = false;
    for (const char* ns : {"print", "info", "camera", "xcam", "upgrade", "files", "pushing", "system", "event"}) {
        const auto it = doc.find(ns);
        if (it == doc.end() || !it->is_object())
            continue;
        const auto command = raw_string_field(*it, "command");
        if ((command && !command->empty()) || it->contains("result")) {
            reply_shape = true;
            break;
        }
    }
    if (reply_shape) {
        normalize_reply_envelope(doc);
    } else {
        // A fragment without a reply envelope keeps its legacy nozzle fields for compatibility,
        // but still cannot carry forbidden packed/job/mapping/credential fields.
        strip_forbidden_fields(doc, {}, false, true);
        rewrite_filament_ids(doc, bambu_filament_id_map().to_orca);
    }
    return doc.dump();
}

} // namespace

struct BBLPrinterAgent::CallbackOwnership
{
    struct DeliveryGate
    {
        struct Item
        {
            std::function<void()> fn;
            bool                  done = false;
        };

        std::mutex                mutex;
        std::condition_variable   cv;
        std::deque<std::shared_ptr<Item>> queue;
        bool                      draining = false;
        std::thread::id           draining_thread;

        void run(std::function<void()> fn)
        {
            auto item = std::make_shared<Item>();
            item->fn  = std::move(fn);
            bool            drainer = false;
            std::thread::id drainer_thread;
            {
                std::lock_guard<std::mutex> lock(mutex);
                queue.push_back(item);
                if (!draining) {
                    draining        = true;
                    draining_thread = std::this_thread::get_id();
                    drainer         = true;
                }
                drainer_thread = draining_thread;
            }
            if (!drainer) {
                if (std::this_thread::get_id() == drainer_thread)
                    return; // same-session reentry drains after the outer callback returns
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&item] { return item->done; });
                return;
            }

            std::exception_ptr first_error;
            while (true) {
                std::shared_ptr<Item> next;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if (queue.empty()) {
                        draining        = false;
                        draining_thread = std::thread::id{};
                        break;
                    }
                    next = std::move(queue.front());
                    queue.pop_front();
                }
                try {
                    next->fn();
                } catch (...) {
                    if (!first_error)
                        first_error = std::current_exception();
                }
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    next->done = true;
                }
                cv.notify_all();
            }
            if (first_error)
                std::rethrow_exception(first_error);
        }
    };

    struct Session
    {
        std::uint64_t                 generation = 0;
        std::shared_ptr<DeliveryGate> gate;
    };

    mutable std::mutex                   mutex;
    std::mutex                           setup_mutex;
    bool                                 lan_active = false;
    std::string                          lan_dev;
    std::uint64_t                        lan_generation = 0;
    std::shared_ptr<DeliveryGate>        lan_gate;
    std::map<std::string, Session>       cloud;
    std::string                          selected_cloud;
    OnMessageFn                          local_fn;
    OnMessageFn                          cloud_fn;
    OnLocalConnectedFn                   local_connect_fn;
    OnMsgArrivedFn                       ssdp_fn;
    OnPrinterConnectedFn                 connected_fn;
    std::map<std::string, std::string>   access_code_requests;
    std::map<std::string, std::string>   access_codes;
    std::map<std::string, bool>          cloud_status_tunnel;
    bool                                 last_status_tunnel = false;
};

namespace {

struct BblRequestPushall
{
    static void send(const std::string& dev_id, const std::string& transport)
    {
        auto& plugin = BBLNetworkPlugin::instance();
        auto  agent  = plugin.get_agent();
        if (!agent)
            return;
        json j = OPCP::pushing::pushall(MachineObject::m_sequence_id++);
        const std::string payload = BBLPrinterAgent::from_orca_payload(j.dump());
        if (transport == "lan") {
            auto func = plugin.get_send_message_to_printer();
            if (!func)
                return;
            switch (plugin.network_abi()) {
            case NetworkAbi::Legacy:
                as_abi<func_send_message_to_printer_legacy>(func)(agent, dev_id, payload, 0);
                break;
            case NetworkAbi::V0203:
            case NetworkAbi::Current:
                func(agent, dev_id, payload, 0, 0);
                break;
            default: break;
            }
        } else {
            auto func = plugin.get_send_message();
            if (!func)
                return;
            switch (plugin.network_abi()) {
            case NetworkAbi::Legacy:
                as_abi<func_send_message_legacy>(func)(agent, dev_id, payload, 0);
                break;
            case NetworkAbi::V0203:
            case NetworkAbi::Current:
                func(agent, dev_id, payload, 0, 0);
                break;
            default: break;
            }
        }
    }
};

struct BblRequestAccessCode
{
    static void send(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership, const std::string& dev_id)
    {
        if (!ownership || dev_id.empty())
            return;
        auto& plugin = BBLNetworkPlugin::instance();
        auto  agent  = plugin.get_agent();
        auto  func   = plugin.get_send_message();
        if (!func || !agent)
            return;

        const std::string sequence_id = std::to_string(MachineObject::m_sequence_id++);
        json              j;
        j["system"]["command"]     = "get_access_code";
        j["system"]["sequence_id"] = sequence_id;
        const std::string payload  = j.dump();
        PRINTER_COMM_LOG(const std::string sent_dev_id = dev_id, sent_json = payload);
        {
            std::lock_guard<std::mutex> lock(ownership->mutex);
            ownership->access_code_requests[dev_id] = sequence_id;
        }

        int rc = -1;
        switch (plugin.network_abi()) {
        case NetworkAbi::Legacy:
            rc = as_abi<func_send_message_legacy>(func)(agent, dev_id, payload, 0);
            break;
        case NetworkAbi::V0203:
        case NetworkAbi::Current:
            rc = func(agent, dev_id, payload, 0, 0);
            break;
        default: break;
        }
        if (rc != 0) {
            std::lock_guard<std::mutex> lock(ownership->mutex);
            const auto pending = ownership->access_code_requests.find(dev_id);
            if (pending != ownership->access_code_requests.end() && pending->second == sequence_id)
                ownership->access_code_requests.erase(pending);
        }
    }
};

bool consume_access_code_reply(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                               const std::string& dev_id, const std::string& envelope)
{
    if (!ownership)
        return false;
    json doc = json::parse(envelope, nullptr, false);
    if (doc.is_discarded() || !doc.is_object())
        return false;
    const auto system_it = doc.find("system");
    if (system_it == doc.end() || !system_it->is_object() ||
        raw_string_field(*system_it, "command").value_or("") != "get_access_code")
        return false;

    const std::string sequence_id = raw_string_field(*system_it, "sequence_id").value_or("");
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        const auto pending = ownership->access_code_requests.find(dev_id);
        if (pending == ownership->access_code_requests.end() || pending->second != sequence_id)
            return true;
        ownership->access_code_requests.erase(pending);
        if (reply_result_is_success(*system_it)) {
            const auto code_it = system_it->find("access_code");
            if (code_it != system_it->end() && code_it->is_string() && !code_it->get_ref<const std::string&>().empty())
                ownership->access_codes[dev_id] = code_it->get<std::string>();
        }
    }
    return true;
}

} // namespace

struct BambuToOpcpAdapter::State
{
    struct Device
    {
        std::uint64_t generation      = 0;
        std::string   transport;
        json          raw_print       = json::object();
        bool          has_raw_base    = false;
        json          last_projection = json::object();
        bool          has_projection  = false;
        json          native_manifest_info = json::object();
        bool          has_native_manifest  = false;
        json          last_manifest_info   = json::object();
        bool          manifest_initialized = false;
        json          version_modules = json::array();
        std::string   profile_model;
        std::string   profile_version;
        json          profile_root  = json::object();
        json          profile_print = json::object();
        std::chrono::steady_clock::time_point last_pushall{};
    };

    mutable std::mutex                      mutex;
    std::map<std::string, Device>           devices;
    std::map<std::string, std::string>      trusted_models;
    std::uint64_t                           next_generation = 1;
    bool                                    has_selected    = false;
    std::string                             selected_device;
    std::string                             last_active_device;
};

namespace {

using AdapterState = BambuToOpcpAdapter::State;

AdapterState::Device& ensure_device(AdapterState& state, const std::string& dev_id, const std::string& transport)
{
    auto it = state.devices.find(dev_id);
    if (it == state.devices.end()) {
        AdapterState::Device device;
        device.generation = state.next_generation++;
        device.transport  = transport;
        state.last_active_device = dev_id;
        return state.devices.emplace(dev_id, std::move(device)).first->second;
    }
    if (it->second.transport.empty())
        it->second.transport = transport;
    state.last_active_device = dev_id;
    return it->second;
}

std::string prepare_device_context(AdapterState& state, AdapterState::Device& device, const std::string& dev_id,
                                   const json& raw_print)
{
    std::string model = raw_status_model_identity(raw_print);
    if (model.empty()) {
        const auto trusted = state.trusted_models.find(dev_id);
        if (trusted != state.trusted_models.end())
            model = trusted->second;
    }
    if (model.empty() && device.has_native_manifest)
        model = native_manifest_model_identity(device.native_manifest_info);

    std::string version;
    if (!model.empty()) {
        const std::string series  = printer_series_for_model(model, json::object());
        version                   = resolve_version_from_modules(device.version_modules, series);
        if (version.empty())
            version = "00.00.00.00";
    } else {
        version = "00.00.00.00";
    }

    if (model != device.profile_model || version != device.profile_version) {
        device.profile_model   = model;
        device.profile_version = version;
        device.profile_root    = json::object();
        device.profile_print   = json::object();
        if (!model.empty()) {
            json root;
            if (load_model_profile(model, version, root)) {
                device.profile_root = root;
                if (const auto print_it = root.find("print");
                    print_it != root.end() && print_it->is_object())
                    device.profile_print = *print_it;
            }
        }
    }
    return model;
}

std::vector<std::string> build_status_envelopes(AdapterState& state, AdapterState::Device& device,
                                                const std::string& dev_id, const json& envelope,
                                                const json& frame_print, bool full_snapshot)
{
    std::vector<std::string> envelopes;
    const json& raw_print = device.raw_print;
    const std::string model = prepare_device_context(state, device, dev_id, raw_print);

    const json* native_flags = nullptr;
    if (device.has_native_manifest && device.native_manifest_info.is_object()) {
        const auto caps_it = device.native_manifest_info.find("capabilities");
        if (caps_it != device.native_manifest_info.end() && caps_it->is_object()) {
            const auto flags_it = caps_it->find("flags");
            if (flags_it != caps_it->end() && flags_it->is_object())
                native_flags = &*flags_it;
        }
    }

    const json flags      = build_capability_flags(raw_print, device.profile_print, model, native_flags);
    const json projection = build_canonical_print(raw_print, device.profile_print, model, flags);
    const json topology   = build_topology(raw_print, projection, device.version_modules, model, device.profile_print);
    json       manifest   = build_manifest_info(raw_print, device.profile_print, flags, topology,
                                                device.has_native_manifest ? device.native_manifest_info : json::object());
    if (projection.contains("extensions") &&
        projection.at("extensions").contains("orca.rack_feeds")) {
        if (!manifest["extensions"].is_object())
            manifest["extensions"] = json::object();
        manifest["extensions"]["orca.rack_feeds"] = json::object();
    }

    if (!device.manifest_initialized || manifest != device.last_manifest_info) {
        envelopes.push_back(json{{"info", manifest}}.dump());
        device.last_manifest_info   = manifest;
        device.manifest_initialized = true;
    }

    bool force_full = full_snapshot || !device.has_projection;
    if (!force_full && has_removed_object_key(device.last_projection, projection))
        force_full = true;

    json status_fields = force_full ? projection : status_diff_between(device.last_projection, projection);
    if (!force_full && status_fields.is_object()) {
        if (status_fields.contains("ams") || status_fields.contains("vir_slot")) {
            // The OPCP slot group replaces each key whole; never send a partial ams/vir_slot diff.
            if (projection.contains("ams"))
                status_fields["ams"] = projection["ams"];
            if (projection.contains("vir_slot"))
                status_fields["vir_slot"] = projection["vir_slot"];
        }
        if (const auto dev_diff = status_fields.find("device"); dev_diff != status_fields.end() &&
                                                                dev_diff->is_object()) {
            if (const auto dev_full = projection.find("device");
                dev_full != projection.end() && dev_full->is_object()) {
                for (const char* block : {"extruder", "nozzle"}) {
                    if (dev_diff->contains(block) && dev_full->contains(block))
                        (*dev_diff)[block] = (*dev_full)[block];
                }
                if (dev_diff->contains("cam") && dev_full->contains("cam") && (*dev_diff)["cam"].is_object() &&
                    (*dev_full)["cam"].is_object()) {
                    const json& full_cam = (*dev_full)["cam"];
                    json&       diff_cam = (*dev_diff)["cam"];
                    if ((diff_cam.contains("tl_free_kb") || diff_cam.contains("tl_total_kb")) &&
                        full_cam.contains("tl_free_kb") && full_cam.contains("tl_total_kb")) {
                        diff_cam["tl_free_kb"]  = full_cam["tl_free_kb"];
                        diff_cam["tl_total_kb"] = full_cam["tl_total_kb"];
                    }
                }
            }
        }
        // The error text has explicit clearing rules: a message always travels with its condition,
        // and an error identity change carries the current text (or omits it to clear).
        if (status_fields.contains("message") && !status_fields.contains("print_error") &&
            projection.contains("print_error"))
            status_fields["print_error"] = projection["print_error"];
        if (status_fields.contains("print_error") && !status_fields.contains("message") &&
            projection.contains("message"))
            status_fields["message"] = projection["message"];
    }

    json fields = std::move(status_fields);
    fields["command"] = "push_status";
    fields["msg"]     = force_full ? 0 : 1;
    if (const auto sequence_id = status_sequence_id(frame_print))
        fields["sequence_id"] = *sequence_id;

    json status_envelope = json::object();
    if (const auto t_utc = status_t_utc(envelope, frame_print))
        status_envelope["t_utc"] = *t_utc;
    status_envelope["print"] = std::move(fields);
    envelopes.push_back(status_envelope.dump());

    device.last_projection = projection;
    device.has_projection  = true;
    return envelopes;
}

} // namespace

BambuToOpcpAdapter::BambuToOpcpAdapter() : m_state(std::make_unique<State>()) {}
BambuToOpcpAdapter::~BambuToOpcpAdapter() = default;

std::uint64_t BambuToOpcpAdapter::begin_connection(const std::string& dev_id, const std::string& transport)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    State::Device device;
    device.generation = m_state->next_generation++;
    device.transport  = transport;
    const std::uint64_t generation = device.generation;
    auto& stored = m_state->devices[dev_id] = std::move(device);
    prepare_device_context(*m_state, stored, dev_id, stored.raw_print);
    return generation;
}

std::uint64_t BambuToOpcpAdapter::begin_cloud_connection(const std::string& dev_id)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto existing = m_state->devices.find(dev_id);
    if (existing != m_state->devices.end() && existing->second.transport == "lan")
        return 0; // a delayed cloud-connected notification must not replace an active LAN session
    State::Device device;
    device.generation = m_state->next_generation++;
    device.transport  = "cloud";
    const std::uint64_t generation = device.generation;
    auto& stored = m_state->devices[dev_id] = std::move(device);
    prepare_device_context(*m_state, stored, dev_id, stored.raw_print);
    return generation;
}

void BambuToOpcpAdapter::end_connection(const std::string& dev_id)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (dev_id.empty())
        m_state->devices.clear();
    else
        m_state->devices.erase(dev_id);
}

void BambuToOpcpAdapter::end_transport_connection(const std::string& transport)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    for (auto it = m_state->devices.begin(); it != m_state->devices.end();) {
        if (it->second.transport == transport)
            it = m_state->devices.erase(it);
        else
            ++it;
    }
}

void BambuToOpcpAdapter::end_connection_if_transport(const std::string& dev_id, const std::string& transport,
                                                     std::uint64_t expected_generation)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    if (it != m_state->devices.end() && it->second.transport == transport &&
        (expected_generation == 0 || it->second.generation == expected_generation))
        m_state->devices.erase(it);
}

void BambuToOpcpAdapter::reset_all()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->devices.clear();
    m_state->trusted_models.clear();
    m_state->has_selected = false;
    m_state->selected_device.clear();
}

void BambuToOpcpAdapter::select_machine(const std::string& dev_id)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->has_selected && m_state->selected_device == dev_id)
        return;
    if (m_state->has_selected && !m_state->selected_device.empty())
        m_state->devices.erase(m_state->selected_device);
    if (!dev_id.empty())
        m_state->devices.erase(dev_id);
    m_state->selected_device = dev_id;
    m_state->has_selected    = true;
}

std::uint64_t BambuToOpcpAdapter::session_generation(const std::string& dev_id) const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    return it == m_state->devices.end() ? 0 : it->second.generation;
}

void BambuToOpcpAdapter::set_device_identity(const std::string& dev_id, const std::string& reported_model)
{
    if (dev_id.empty() || reported_model.empty())
        return;
    const std::string resolved = resolve_model_identity(reported_model);
    if (resolved.empty())
        return;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->trusted_models[dev_id] = resolved;
    if (const auto it = m_state->devices.find(dev_id); it != m_state->devices.end())
        prepare_device_context(*m_state, it->second, dev_id, it->second.raw_print);
}

std::optional<json> BambuToOpcpAdapter::merged_raw_state(const std::string& dev_id) const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    if (it == m_state->devices.end() || !it->second.has_raw_base)
        return std::nullopt;
    return json{{"print", it->second.raw_print}};
}

std::optional<json> BambuToOpcpAdapter::active_raw_state() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    auto selected_device = std::string();
    if (m_state->has_selected && !m_state->selected_device.empty())
        selected_device = m_state->selected_device;
    const auto pick = [this](const std::string& dev_id) -> const State::Device* {
        if (dev_id.empty())
            return nullptr;
        const auto it = m_state->devices.find(dev_id);
        return it == m_state->devices.end() ? nullptr : &it->second;
    };
    const State::Device* device = pick(selected_device);
    if (!device)
        device = pick(m_state->last_active_device);
    if (!device && m_state->devices.size() == 1)
        device = &m_state->devices.begin()->second;
    if (!device || !device->has_raw_base)
        return std::nullopt;
    return json{{"print", device->raw_print}};
}

std::optional<json> BambuToOpcpAdapter::device_profile_print(const std::string& dev_id) const
{
    std::string model;
    json version_modules = json::array();
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        const auto it = m_state->devices.find(dev_id);
        if (it != m_state->devices.end() && it->second.profile_print.is_object() &&
            !it->second.profile_print.empty())
            return it->second.profile_print;
        if (it != m_state->devices.end()) {
            version_modules = it->second.version_modules;
            model = raw_status_model_identity(it->second.raw_print);
            if (model.empty() && it->second.has_native_manifest)
                model = native_manifest_model_identity(it->second.native_manifest_info);
        }
        if (model.empty()) {
            const auto trusted = m_state->trusted_models.find(dev_id);
            if (trusted != m_state->trusted_models.end())
                model = trusted->second;
        }
    }
    if (model.empty())
        return std::nullopt;
    std::string version = "00.00.00.00";
    const std::string series = printer_series_for_model(model, json::object());
    const std::string resolved_version = resolve_version_from_modules(version_modules, series);
    if (!resolved_version.empty())
        version = resolved_version;
    json root;
    if (!load_model_profile(model, version, root))
        return std::nullopt;
    const auto print_it = root.find("print");
    if (print_it != root.end() && print_it->is_object() && !print_it->empty())
        return *print_it;
    return std::nullopt;
}

std::optional<json> BambuToOpcpAdapter::projected_status(const std::string& dev_id) const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    if (it == m_state->devices.end() || !it->second.has_projection)
        return std::nullopt;
    return it->second.last_projection;
}

std::optional<json> BambuToOpcpAdapter::manifest(const std::string& dev_id) const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    if (it == m_state->devices.end() || !it->second.manifest_initialized)
        return std::nullopt;
    return it->second.last_manifest_info;
}

BambuToOpcpAdapter::OutgoingContext BambuToOpcpAdapter::outgoing_context(const std::string& dev_id) const
{
    OutgoingContext out;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    const auto it = m_state->devices.find(dev_id);
    if (it == m_state->devices.end())
        return out;
    const State::Device& device = it->second;
    if (device.has_raw_base) {
        out.per_tool_known = true;
        if (device.raw_print.is_object())
            out.per_tool_commands = device.raw_print.contains("cfg") && device.raw_print.contains("fun") &&
                                    device.raw_print.contains("aux") && device.raw_print.contains("stat");
    }
    if (device.has_projection && device.last_projection.is_object()) {
        if (const auto ext_it = device.last_projection.find("extensions");
            ext_it != device.last_projection.end() && ext_it->is_object()) {
            if (const auto feeds_it = ext_it->find("orca.rack_feeds");
                feeds_it != ext_it->end() && feeds_it->is_object()) {
                if (const auto holders_it = feeds_it->find("holders");
                    holders_it != feeds_it->end() && holders_it->is_array()) {
                    for (const json& holder : *holders_it) {
                        if (!holder.is_object())
                            continue;
                        const auto id_it = holder.find("id");
                        const auto id = id_it == holder.end() ? std::nullopt : numeric_id_string(*id_it, 241, 255);
                        if (id)
                            out.rack_holder_ids.insert(std::stoi(*id));
                    }
                }
            }
        }
    }
    const auto read_cooling_filter_flag = [](const json& manifest) -> std::optional<bool> {
        const auto capabilities_it = manifest.find("capabilities");
        if (capabilities_it == manifest.end() || !capabilities_it->is_object())
            return std::nullopt;
        const auto flags_it = capabilities_it->find("flags");
        if (flags_it == capabilities_it->end() || !flags_it->is_object())
            return std::nullopt;
        if (const auto filter_it = flags_it->find("support_cooling_filter");
            filter_it != flags_it->end() && filter_it->is_boolean())
            return filter_it->get<bool>();
        return std::nullopt;
    };
    // An explicit native manifest value wins; otherwise use the manifest built from translated
    // status, whose support_cooling_filter already derives from legacy fun bit 46.
    if (const auto native = device.has_native_manifest ? read_cooling_filter_flag(device.native_manifest_info)
                                                       : std::nullopt)
        out.cooling_filter_supported = *native;
    else if (device.manifest_initialized)
        out.cooling_filter_supported = read_cooling_filter_flag(device.last_manifest_info).value_or(false);

    if (!device.manifest_initialized)
        return out;
    const auto capabilities_it = device.last_manifest_info.find("capabilities");
    if (capabilities_it == device.last_manifest_info.end() || !capabilities_it->is_object())
        return out;
    const auto topology_it = capabilities_it->find("topology");
    if (topology_it == capabilities_it->end() || !topology_it->is_object())
        return out;
    if (const auto tools_it = topology_it->find("tools"); tools_it != topology_it->end() && tools_it->is_array())
        out.tool_count = tools_it->size();
    const auto units_it = topology_it->find("material_units");
    if (units_it == topology_it->end() || !units_it->is_array())
        return out;
    out.has_topology = true;
    for (const json& unit : *units_it) {
        if (!unit.is_object())
            continue;
        const auto ams_id     = read_int_field(unit, "ams_id", 0, 239);
        const auto model      = raw_string_field(unit, "model");
        const auto lane_count = read_int_field(unit, "lane_count", 1, 64);
        if (ams_id && model) {
            const int id = static_cast<int>(*ams_id);
            out.unit_models.emplace(id, *model);
            if (lane_count)
                out.unit_lane_counts.emplace(id, static_cast<int>(*lane_count));
        }
    }
    return out;
}

BambuToOpcpAdapter::IngestResult BambuToOpcpAdapter::ingest(const std::string& dev_id, const std::string& transport,
                                                           const std::string& message, std::uint64_t expected_generation)
{
    IngestResult result;
    std::lock_guard<std::mutex> lock(m_state->mutex);
    json parsed = json::parse(message, nullptr, false);
    // Malformed, non-object and empty-device messages cannot be projected and are never forwarded raw.
    if (parsed.is_discarded() || !parsed.is_object() || dev_id.empty()) {
        result.accepted = false;
        return result;
    }

    auto existing = m_state->devices.find(dev_id);
    if (expected_generation != 0 &&
        (existing == m_state->devices.end() || existing->second.generation != expected_generation)) {
        result.accepted = false;
        return result;
    }
    if (existing != m_state->devices.end() && existing->second.transport != transport) {
        // A late callback from the old route must not replace the active session.
        result.accepted = false;
        return result;
    }
    State::Device& device = ensure_device(*m_state, dev_id, transport);
    result.session_generation = device.generation;

    const bool   has_print  = parsed.contains("print") && parsed["print"].is_object();
    const json*  frame_print = has_print ? &parsed["print"] : nullptr;
    std::string  print_command;
    if (frame_print && frame_print->contains("command") && (*frame_print)["command"].is_string())
        print_command = (*frame_print)["command"].get<std::string>();
    const bool print_has_result = frame_print && frame_print->contains("result");
    const bool looks_like_status_without_command =
        frame_print && !print_has_result && print_command.empty() &&
        (frame_print->contains("gcode_state") || frame_print->contains("mc_percent") ||
         frame_print->contains("ams") || frame_print->contains("device") || frame_print->contains("home_flag"));
    if (frame_print && print_command == "push_status" && print_has_result) {
        // A status frame must never carry result; never treat it as a reply and never forward it raw.
        result.status   = -1;
        result.accepted = false;
        return result;
    }
    const bool is_status = frame_print && !print_has_result &&
                           (print_command == "push_status" || looks_like_status_without_command);

    if (is_status) {
        const auto msg = canonical_status_msg(*frame_print);
        if (!msg)
            return result;
        const bool full_snapshot = *msg == 0;
        const bool delta         = *msg == 1;
        if (delta && !device.has_raw_base) {
            const auto now = std::chrono::steady_clock::now();
            if (device.last_pushall.time_since_epoch().count() == 0 ||
                now - device.last_pushall >= PUSHALL_MIN_INTERVAL) {
                device.last_pushall   = now;
                result.needs_pushall = true;
            }
            result.status   = -1;
            result.accepted = false;
            return result;
        }
        const json previous_raw = device.raw_print;
        const bool previous_has_base = device.has_raw_base;
        const json previous_projection = device.last_projection;
        const bool previous_has_projection = device.has_projection;
        const json previous_manifest = device.last_manifest_info;
        const bool previous_manifest_initialized = device.manifest_initialized;
        try {
            if (full_snapshot)
                device.raw_print = *frame_print;
            else
                merge_raw_status_print(device.raw_print, *frame_print);
            clear_absent_raw_trays(device.raw_print);
            device.has_raw_base = true;
            result.envelopes = build_status_envelopes(*m_state, device, dev_id, parsed, *frame_print, full_snapshot);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: OPCP status projection failed: " << e.what();
            device.raw_print           = previous_raw;
            device.has_raw_base        = previous_has_base;
            device.last_projection     = previous_projection;
            device.has_projection      = previous_has_projection;
            device.last_manifest_info  = previous_manifest;
            device.manifest_initialized = previous_manifest_initialized;
            result.envelopes.clear();
            result.status   = -1;
            result.accepted = false;
        }
        return result;
    }

    // Replies and other messages never become status. Normalize result strings and record the
    // version/capability context; the reply itself is forwarded unchanged otherwise.
    json normalized = parsed;
    normalize_reply_envelope(normalized);

    if (const auto info_it = normalized.find("info"); info_it != normalized.end() && info_it->is_object()) {
        json& info = *info_it;
        const std::string command = raw_string_field(info, "command").value_or("");
        const bool        success = reply_result_is_success(info);
        if (command == "get_version") {
            if (success) {
                if (const auto module_it = info.find("module"); module_it != info.end() && module_it->is_array())
                    device.version_modules = *module_it;
            }
        } else if (command == "get_capabilities") {
            if (success) {
                const auto valid_version = [](const json& value) {
                    if (!value.is_string())
                        return false;
                    const std::string& text = value.get_ref<const std::string&>();
                    int                parts = 0;
                    std::size_t        pos   = 0;
                    while (pos <= text.size()) {
                        const std::size_t dot = text.find('.', pos);
                        const std::string part = text.substr(pos, dot == std::string::npos ? std::string::npos : dot - pos);
                        if (part.empty() || part.size() > 9)
                            return false;
                        for (char c : part)
                            if (c < '0' || c > '9')
                                return false;
                        ++parts;
                        if (dot == std::string::npos)
                            break;
                        pos = dot + 1;
                    }
                    return parts == 3;
                };
                if (!info.contains("protocol_version") || !valid_version(info["protocol_version"]))
                    info["protocol_version"] = "1.1.0";
                if (!info.contains("schema_version") || !valid_version(info["schema_version"]))
                    info["schema_version"] = "1.1.0";
                if (!info.contains("capabilities") || !info["capabilities"].is_object())
                    info["capabilities"] = json::object();
                json base = info;
                base.erase("sequence_id");
                device.native_manifest_info = std::move(base);
                device.has_native_manifest  = true;

                // Forwarded native manifests replace the client's manifest as a whole, so keep
                // the adapter's rack extension advertisement and generated rack topology.
                if (device.has_raw_base) {
                    const RawNozzleRackState rack = translate_raw_nozzle_rack(device.raw_print);
                    if (rack.present && rack.kind == "direct") {
                        if (!info["extensions"].is_object())
                            info["extensions"] = json::object();
                        info["extensions"]["orca.rack_feeds"] = json::object();
                    }
                    const json topology = build_topology(
                        device.raw_print,
                        device.has_projection ? device.last_projection : json::object(),
                        device.version_modules, device.profile_model, device.profile_print);
                    merge_generated_rack_topology(info["capabilities"], topology);
                }
            }
        }
    }

    result.envelopes.push_back(normalized.dump());
    return result;
}

namespace {

int install_cloud_message_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter);
int install_local_message_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter);
int install_local_connect_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter);

int install_local_message_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto  agent  = plugin.get_agent();
    auto  func   = plugin.get_set_on_local_message_fn();
    if (!func || !agent || !ownership)
        return -1;
    std::lock_guard<std::mutex> setup_lock(ownership->setup_mutex);

    OnMessageFn fn;
    bool        active = false;
    std::string owner_dev;
    std::uint64_t generation = 0;
    std::shared_ptr<BBLPrinterAgent::CallbackOwnership::DeliveryGate> gate;
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        fn         = ownership->local_fn;
        active     = ownership->lan_active;
        owner_dev  = ownership->lan_dev;
        generation = ownership->lan_generation;
        gate       = ownership->lan_gate;
    }
    if (!fn)
        return func(agent, OnMessageFn{});

    OnMessageFn wrapped = [fn = std::move(fn), adapter, ownership, active, owner_dev = std::move(owner_dev),
                           generation, gate = std::move(gate)](std::string dev_id, std::string msg) {
        std::string payload_dev = std::move(dev_id);
        std::string payload_msg = std::move(msg);
        auto deliver = [fn, adapter, ownership, active, owner_dev, generation, dev = std::move(payload_dev),
                        payload = std::move(payload_msg)]() mutable {
            BambuToOpcpAdapter::IngestResult res;
            const std::uint64_t expected = active && dev == owner_dev ? generation : 0;
            try {
                if (adapter)
                    res = adapter->ingest(dev, "lan", payload, expected);
                else
                    res.accepted = false;
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: OPCP status projection failed: " << e.what();
                res.accepted = false;
            }
            if (res.needs_pushall)
                BblRequestPushall::send(dev, "lan");
            if (!res.accepted && res.envelopes.empty())
                return;
            for (std::string& envelope : res.envelopes) {
                if (consume_access_code_reply(ownership, dev, envelope))
                    continue;
                fn(dev, std::move(envelope));
            }
        };
        if (active && gate)
            gate->run(std::move(deliver));
        else
            deliver();
    };
    return func(agent, std::move(wrapped));
}

int install_cloud_message_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto  agent  = plugin.get_agent();
    auto  func   = plugin.get_set_on_message_fn();
    if (!func || !agent || !ownership)
        return -1;
    std::lock_guard<std::mutex> setup_lock(ownership->setup_mutex);

    OnMessageFn fn;
    std::map<std::string, BBLPrinterAgent::CallbackOwnership::Session> snapshot;
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        fn       = ownership->cloud_fn;
        snapshot = ownership->cloud;
    }
    if (!fn)
        return func(agent, OnMessageFn{});

    auto fallback_gate = std::make_shared<BBLPrinterAgent::CallbackOwnership::DeliveryGate>();
    OnMessageFn wrapped = [fn = std::move(fn), adapter, ownership, snapshot = std::move(snapshot),
                           fallback_gate](std::string dev_id, std::string msg) {
        const auto session    = snapshot.find(dev_id);
        const bool has_session = session != snapshot.end();
        const std::uint64_t generation = has_session ? session->second.generation : 0;
        std::shared_ptr<BBLPrinterAgent::CallbackOwnership::DeliveryGate> gate =
            has_session && session->second.gate ? session->second.gate : fallback_gate;
        std::string payload_dev = std::move(dev_id);
        std::string payload_msg = std::move(msg);
        auto deliver = [fn, adapter, ownership, has_session, generation, dev = std::move(payload_dev),
                        payload = std::move(payload_msg)]() mutable {
            BambuToOpcpAdapter::IngestResult res;
            try {
                if (adapter)
                    res = adapter->ingest(dev, "cloud", payload, has_session ? generation : 0);
                else
                    res.accepted = false;
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: OPCP status projection failed: " << e.what();
                res.accepted = false;
            }
            if (res.needs_pushall)
                BblRequestPushall::send(dev, "cloud");
            if (!res.accepted && res.envelopes.empty())
                return;
            for (std::string& envelope : res.envelopes) {
                if (consume_access_code_reply(ownership, dev, envelope))
                    continue;
                fn(dev, std::move(envelope));
            }
        };
        if (gate)
            gate->run(std::move(deliver));
        else
            deliver();
    };
    return func(agent, std::move(wrapped));
}

int install_local_connect_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                                  const std::shared_ptr<BambuToOpcpAdapter>& adapter)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto  agent  = plugin.get_agent();
    auto  func   = plugin.get_set_on_local_connect_fn();
    if (!func || !agent || !ownership)
        return -1;
    std::lock_guard<std::mutex> setup_lock(ownership->setup_mutex);

    OnLocalConnectedFn fn;
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        fn = ownership->local_connect_fn;
    }
    if (!fn)
        return func(agent, OnLocalConnectedFn{});

    OnLocalConnectedFn wrapped = [ownership, adapter, fn = std::move(fn)](int state, std::string dev_id,
                                                                          std::string msg) {
        if (state == ConnectStatusOk) {
            bool need_session = false;
            {
                std::lock_guard<std::mutex> lock(ownership->mutex);
                need_session = !(ownership->lan_active && ownership->lan_dev == dev_id);
            }
            if (need_session && adapter && !dev_id.empty()) {
                const std::uint64_t generation = adapter->begin_connection(dev_id, "lan");
                {
                    std::lock_guard<std::mutex> lock(ownership->mutex);
                    if (!ownership->lan_active || ownership->lan_dev == dev_id) {
                        ownership->lan_active     = true;
                        ownership->lan_dev        = dev_id;
                        ownership->lan_generation = generation;
                        ownership->lan_gate       = std::make_shared<BBLPrinterAgent::CallbackOwnership::DeliveryGate>();
                    }
                }
                install_local_message_wrapper(ownership, adapter);
            }
            fn(state, std::move(dev_id), std::move(msg));
            return;
        }

        bool cleared = false;
        std::uint64_t generation = 0;
        bool owned_by_another = false;
        {
            std::lock_guard<std::mutex> lock(ownership->mutex);
            if (ownership->lan_active && ownership->lan_dev == dev_id) {
                generation                = ownership->lan_generation;
                ownership->lan_active     = false;
                ownership->lan_dev.clear();
                ownership->lan_generation = 0;
                ownership->lan_gate.reset();
                cleared = true;
            } else if (ownership->lan_active && ownership->lan_dev != dev_id) {
                owned_by_another = true; // stale failure from an earlier session
            }
        }
        if (owned_by_another)
            return;
        if (cleared) {
            if (adapter)
                adapter->end_connection_if_transport(dev_id, "lan", generation);
            install_local_message_wrapper(ownership, adapter);
        }
        fn(state, std::move(dev_id), std::move(msg));
    };
    return func(agent, std::move(wrapped));
}

int install_connected_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                              const std::shared_ptr<BambuToOpcpAdapter>& adapter)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto  agent  = plugin.get_agent();
    auto  func   = plugin.get_set_on_printer_connected_fn();
    if (!func || !agent || !ownership)
        return -1;
    std::lock_guard<std::mutex> setup_lock(ownership->setup_mutex);

    OnPrinterConnectedFn fn;
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        fn = ownership->connected_fn;
    }
    if (!fn)
        return func(agent, OnPrinterConnectedFn{});

    OnPrinterConnectedFn wrapped = [ownership, adapter, fn = std::move(fn)](std::string dev_id) {
        std::string normalized = dev_id;
        static constexpr const char* tunnel_prefix = "tunnel/";
        bool tunnel = false;
        if (normalized.rfind(tunnel_prefix, 0) == 0) {
            tunnel = true;
            normalized.erase(0, std::char_traits<char>::length(tunnel_prefix));
        }
        bool rejected = false;
        if (adapter) {
            if (!normalized.empty()) {
                try {
                    const std::uint64_t generation = adapter->begin_cloud_connection(normalized);
                    if (generation == 0) {
                        rejected = true; // active LAN session owns this device; drop stale notification
                    } else {
                        {
                            std::lock_guard<std::mutex> lock(ownership->mutex);
                            BBLPrinterAgent::CallbackOwnership::Session session;
                            session.generation = generation;
                            session.gate       = std::make_shared<BBLPrinterAgent::CallbackOwnership::DeliveryGate>();
                            ownership->cloud[normalized] = std::move(session);
                        }
                        install_cloud_message_wrapper(ownership, adapter);
                    }
                } catch (const std::exception& e) {
                    BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: cloud session reset failed: " << e.what();
                }
            }
        }
        if (!rejected) {
            if (ownership && !normalized.empty()) {
                std::lock_guard<std::mutex> lock(ownership->mutex);
                ownership->cloud_status_tunnel[normalized] = tunnel;
                ownership->last_status_tunnel = tunnel;
            }
            BblRequestAccessCode::send(ownership, normalized);
            fn(normalized);
        }
    };
    return func(agent, std::move(wrapped));
}

int install_ssdp_wrapper(const std::shared_ptr<BBLPrinterAgent::CallbackOwnership>& ownership,
                         const std::shared_ptr<BambuToOpcpAdapter>& adapter)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto  agent  = plugin.get_agent();
    auto  func   = plugin.get_set_on_ssdp_msg_fn();
    if (!func || !agent || !ownership)
        return -1;
    std::lock_guard<std::mutex> setup_lock(ownership->setup_mutex);

    OnMsgArrivedFn fn;
    {
        std::lock_guard<std::mutex> lock(ownership->mutex);
        fn = ownership->ssdp_fn;
    }
    if (!fn)
        return func(agent, OnMsgArrivedFn{});

    OnMsgArrivedFn wrapped = [adapter, fn = std::move(fn)](std::string payload) {
        if (adapter) {
            const json discovered = json::parse(payload, nullptr, false);
            if (discovered.is_object()) {
                const auto dev_it  = discovered.find("dev_id");
                const auto type_it = discovered.find("dev_type");
                if (dev_it != discovered.end() && dev_it->is_string() && type_it != discovered.end() &&
                    type_it->is_string() && !dev_it->get_ref<const std::string&>().empty())
                    adapter->set_device_identity(dev_it->get<std::string>(), type_it->get<std::string>());
            }
        }
        fn(std::move(payload));
    };
    return func(agent, std::move(wrapped));
}

} // namespace

std::string BBLPrinterAgent::to_orca_filament_id(const std::string& printer_filament_id) const
{
    const auto& map = bambu_filament_id_map().to_orca;
    auto it = map.find(printer_filament_id);
    return it != map.end() ? it->second : printer_filament_id;
}

std::string BBLPrinterAgent::from_orca_filament_id(const std::string& orca_filament_id) const
{
    return bambu_filament_id(orca_filament_id);
}

std::string BBLPrinterAgent::bambu_filament_id(const std::string& orca_filament_id)
{
    return Slic3r::bambu_filament_id(orca_filament_id);
}

std::string BBLPrinterAgent::to_orca_payload(std::string json_text)
{
    return stateless_translate_payload(std::move(json_text));
}

std::string BBLPrinterAgent::from_orca_payload(std::string json_text)
{
    const bool has_command = mentions_outgoing_print_command(json_text);
    const bool has_id_key  = mentions_filament_id_key(json_text);
    if (!has_command && !has_id_key)
        return json_text;                                   // unrelated payload: skip the parse (moved, not copied)

    const auto& map = bambu_filament_id_map().to_bambu;
    if (!has_command) {
        if (map.empty())
            return json_text;
        return rewrite_filament_ids(std::move(json_text), map);
    }

    json j = json::parse(json_text, nullptr, false);
    if (j.is_discarded())
        return json_text;                                   // not JSON: forward as received

    const OutgoingTranslationResult result = translate_outgoing_document(j, nullptr, false, map);
    return result.changed ? j.dump() : json_text;
}

int BBLPrinterAgent::prepare_outgoing_payload(const std::string& dev_id, std::string& json_text) const
{
    json j = json::parse(json_text, nullptr, false);
    if (j.is_discarded())
        return 0;

    const std::string command = outgoing_print_command(j);
    const bool calibration = command == "extrusion_cali" || command == "extrusion_cali_set" ||
                             command == "extrusion_cali_sel" || command == "flowrate_cali";
    const bool airflow = command == "set_airflow";
    const bool control = command == "set_nozzle_temp" || command == "set_fan" || command == "set_extrusion_length";
    const bool rack = command == "nozzle_rack_move" || command == "nozzle_rack_read" || command == "nozzle_rack_confirm";
    OutgoingTranslationResult result;
    if (calibration || airflow || control || rack) {
        BambuToOpcpAdapter::OutgoingContext ctx;
        if (m_opcp_adapter)
            ctx = m_opcp_adapter->outgoing_context(dev_id);
        result = translate_outgoing_document(j, &ctx, true, bambu_filament_id_map().to_bambu);
        if (result.missing_context || result.rejected) {
            BOOST_LOG_TRIVIAL(warning) << "BBLPrinterAgent: cannot prepare outgoing " << command
                                       << " payload for dev_id=" << dev_id
                                       << (result.missing_context ? ": missing calibration topology"
                                                                  : ": invalid or unsupported request");
            return -1;
        }
    } else {
        result = translate_outgoing_document(j, nullptr, false, bambu_filament_id_map().to_bambu);
    }
    if (result.changed)
        json_text = j.dump();
    return 0;
}

int BBLPrinterAgent::prepare_print_mapping(PrintParams& params) const
{
    json mapping = json::parse(params.ams_mapping, nullptr, false);
    json info    = json::parse(params.ams_mapping_info, nullptr, false);

    BambuToOpcpAdapter::OutgoingContext ctx;
    if (m_opcp_adapter)
        ctx = m_opcp_adapter->outgoing_context(params.dev_id);

    const auto tray_id = [&ctx](const json& value) -> std::optional<int> {
        const int key = value.get<int>();
        // A spool holder (241-255) is keyed by its id alone, see opcp_slot_key().
        if (key < 0 || (key >= 241 && key <= 255))
            return key;
        const int ams_id  = key >> 8;
        const int slot_id = key & 0xFF;
        // After a reconnect a print can start before the next full report. An AMS (units 0-3) and an AMS HT
        // (128 and up) have the same tray ids whatever that report says; the other units' depend on their type.
        if (!ctx.has_topology) {
            if (ams_id <= 3 && slot_id <= 3)
                return 4 * ams_id + slot_id;
            if (ams_id >= 128 && ams_id < 153 && slot_id == 0)
                return ams_id;
        }
        return resolve_calibration_tray_id(ams_id, slot_id, ctx);
    };
    const auto refuse = [&params](const json& value) {
        BOOST_LOG_TRIVIAL(error) << "BBLPrinterAgent: cannot start the print, dev_id=" << params.dev_id
                                 << " did not report slot " << value;
        return -1;
    };

    if (mapping.is_array()) {
        for (json& value : mapping) {
            if (!value.is_number_integer())
                continue;
            std::optional<int> id = tray_id(value);
            if (id == 254 || id == 255) {
                // Each kind of print start has its own name for the external spool: a sent plate, the only one with
                // an ams_mapping_info, says -1; a file on the printer the holder's id; a calibration its tray id.
                if (info.is_array())
                    id = -1;
                else if (params.print_type != "from_sdcard_view")
                    id = resolve_calibration_tray_id(*id, 0, ctx);
            }
            if (!id)
                return refuse(value);
            value = *id;
        }
    }
    if (info.is_array()) {
        for (json& item : info) {
            const auto ams = item.is_object() ? item.find("ams") : item.end();
            if (ams == item.end() || !ams->is_number_integer())
                continue;
            const std::optional<int> id = tray_id(*ams);
            if (!id)
                return refuse(*ams);
            *ams = *id;
        }
    }

    if (mapping.is_array())
        params.ams_mapping = mapping.dump();
    params.ams_mapping_info = from_orca_payload(info.is_array() ? info.dump() : std::move(params.ams_mapping_info));
    return 0;
}

namespace {

std::optional<std::pair<std::string, CameraStreamMode>> private_camera_stream_from_raw(const json& raw)
{
    const auto print_it = raw.find("print");
    if (print_it == raw.end() || !print_it->is_object())
        return std::nullopt;
    const auto ipcam_it = print_it->find("ipcam");
    if (ipcam_it == print_it->end() || !ipcam_it->is_object())
        return std::nullopt;
    const json& ipcam = *ipcam_it;

    const auto from_url = [](const std::string& url) -> std::optional<std::pair<std::string, CameraStreamMode>> {
        const auto safe = safe_url_or_empty(url, true);
        if (!safe)
            return std::nullopt;
        const std::size_t scheme_end = safe->find("://");
        const std::string scheme = lowercase_ascii(safe->substr(0, scheme_end));
        if (scheme == "rtsp" || scheme == "rtsps")
            return std::make_pair(*safe, CameraStreamMode::rtsp);
        if (scheme == "https")
            return std::make_pair(*safe, CameraStreamMode::https);
        return std::make_pair(*safe, CameraStreamMode::http);
    };
    if (const auto direct = raw_string_field(ipcam, "stream_url"))
        return from_url(*direct);
    if (const auto streams_it = ipcam.find("streams");
        streams_it != ipcam.end() && streams_it->is_array()) {
        for (const json& entry : *streams_it) {
            if (!entry.is_object())
                continue;
            const auto mode = raw_string_field(entry, "mode");
            const auto url  = raw_string_field(entry, "url");
            if (!mode || !url)
                continue;
            auto parsed = from_url(*url);
            if (!parsed)
                continue;
            if (*mode == "http_snapshot")
                parsed->second = CameraStreamMode::http_snapshot;
            return parsed;
        }
    }
    return std::nullopt;
}

} // namespace

namespace {

std::string normalize_private_remote(const std::string& value)
{
    const std::string lower = lowercase_ascii(value);
    if (lower == "tutk" || lower == "agora")
        return lower;
    if (lower == "tutk_agora" || lower == "tutk_agaro")
        return "tutk_agora";
    return "none";
}

const json* private_ipcam_object(const json* print)
{
    if (!print || !print->is_object())
        return nullptr;
    const auto it = print->find("ipcam");
    return it != print->end() && it->is_object() ? &*it : nullptr;
}

std::optional<std::string> private_ipcam_string(const json* raw_ipcam, const json* profile_ipcam,
                                                const char* parent, const char* key)
{
    for (const json* ipcam : {raw_ipcam, profile_ipcam}) {
        if (!ipcam || !ipcam->is_object())
            continue;
        const auto parent_it = ipcam->find(parent);
        if (parent_it == ipcam->end() || !parent_it->is_object())
            continue;
        if (const auto value = raw_string_field(*parent_it, key))
            return value;
    }
    return std::nullopt;
}

std::optional<std::string> private_ipcam_model_download(const json* raw_ipcam, const json* profile_ipcam)
{
    for (const json* ipcam : {raw_ipcam, profile_ipcam}) {
        if (!ipcam || !ipcam->is_object())
            continue;
        const auto file_it = ipcam->find("file");
        if (file_it == ipcam->end() || !file_it->is_object())
            continue;
        if (const auto value = raw_string_field(*file_it, "model_download"))
            return value;
        if (const auto value = raw_bool_field(*file_it, "model_download"))
            return *value ? std::optional<std::string>("enabled") : std::optional<std::string>("disabled");
    }
    return std::nullopt;
}

} // namespace

CameraStreamMode BBLPrinterAgent::get_camera_stream_mode() const
{
    if (!m_opcp_adapter)
        return CameraStreamMode::none;
    const auto raw = m_opcp_adapter->active_raw_state();
    if (!raw)
        return CameraStreamMode::none;
    const auto stream = private_camera_stream_from_raw(*raw);
    return stream ? stream->second : CameraStreamMode::none;
}

std::string BBLPrinterAgent::get_camera_url() const
{
    if (!m_opcp_adapter)
        return {};
    const auto raw = m_opcp_adapter->active_raw_state();
    if (!raw)
        return {};
    const auto stream = private_camera_stream_from_raw(*raw);
    return stream ? stream->first : std::string();
}

bool BBLPrinterAgent::get_camera_orientation(bool& flip_horizontal, bool& flip_vertical, int& rotation) const
{
    flip_horizontal = false;
    flip_vertical   = false;
    rotation        = 0;
    if (!m_opcp_adapter)
        return false;
    const auto raw = m_opcp_adapter->active_raw_state();
    if (!raw)
        return false;
    const auto print_it = raw->find("print");
    if (print_it == raw->end() || !print_it->is_object())
        return false;
    const auto ipcam_it = print_it->find("ipcam");
    if (ipcam_it == print_it->end() || !ipcam_it->is_object())
        return false;
    const json& ipcam = *ipcam_it;
    bool reported = false;
    if (const auto value = raw_bool_field(ipcam, "flip_h")) {
        flip_horizontal = *value;
        reported = true;
    }
    if (const auto value = raw_bool_field(ipcam, "flip_v")) {
        flip_vertical = *value;
        reported = true;
    }
    if (const auto value = read_int_field(ipcam, "rotation", 0, 270)) {
        if (*value == 0 || *value == 90 || *value == 180 || *value == 270) {
            rotation = static_cast<int>(*value);
            reported = true;
        }
    }
    return reported;
}

CameraOrientation BBLPrinterAgent::get_camera_orientation() const
{
    CameraOrientation orientation;
    get_camera_orientation(orientation.flip_horizontal, orientation.flip_vertical, orientation.rotation);
    return orientation;
}

bool BBLPrinterAgent::owns_virtual_camera_stream(const std::string& dev_id, const std::string& service_url) const
{
    if (dev_id.empty() || service_url.rfind("bambu:///", 0) != 0)
        return false;
    const std::size_t query = service_url.find('?');
    if (query == std::string::npos)
        return false;
    std::string_view params(service_url.data() + query + 1, service_url.size() - query - 1);
    if (const std::size_t fragment = params.find('#'); fragment != std::string_view::npos)
        params = params.substr(0, fragment);
    while (!params.empty()) {
        const std::size_t      amp   = params.find('&');
        const std::string_view item  = params.substr(0, amp);
        const std::size_t      equal = item.find('=');
        if (equal != std::string_view::npos && item.substr(0, equal) == "device" &&
            item.substr(equal + 1) == std::string_view(dev_id))
            return true;
        if (amp == std::string_view::npos)
            break;
        params.remove_prefix(amp + 1);
    }
    return false;
}

std::string BBLPrinterAgent::access_code(const std::string& dev_id) const
{
    if (!m_callback_ownership || dev_id.empty())
        return {};
    std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
    const auto it = m_callback_ownership->access_codes.find(dev_id);
    return it == m_callback_ownership->access_codes.end() ? std::string() : it->second;
}

void BBLPrinterAgent::clear_access_code(const std::string& dev_id)
{
    if (!m_callback_ownership)
        return;
    std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
    m_callback_ownership->access_codes.erase(dev_id);
}

bool BBLPrinterAgent::supports_feature(const std::string& dev_id, const std::string& feature) const
{
    if (feature == "firmware_support_print_tpu_left" || feature == "tpu_left") {
        if (!m_opcp_adapter)
            return false;
        const auto raw_state = m_opcp_adapter->merged_raw_state(dev_id);
        const auto profile   = m_opcp_adapter->device_profile_print(dev_id);
        if (!raw_state && !profile)
            return false;
        const json* raw_print = nullptr;
        if (raw_state) {
            const auto print_it = raw_state->find("print");
            if (print_it != raw_state->end() && print_it->is_object())
                raw_print = &*print_it;
        }
        const json* profile_print = profile ? &*profile : nullptr;
        const bool profile_tpu_left =
            profile_print && raw_bool_field(*profile_print, "support_print_check_firmware_for_tpu_left").value_or(false);
        bool raw_tpu_left = false;
        if (raw_print) {
            if (raw_bool_field(*raw_print, "firmware_support_print_tpu_left").value_or(false))
                raw_tpu_left = true;
            else if (const auto fun2 = read_hex_bits(*raw_print, "fun2", 0))
                raw_tpu_left = fun2->bit(7) == 1;
        }
        return profile_tpu_left && raw_tpu_left;
    }
    if (!m_opcp_adapter)
        return false;
    if (feature != "support_mqtt_alive" && feature != "support_filament_setting_inprinting" &&
        feature != "support_filament_32_colors" && feature != "per_tool_commands" && feature != "addressed_ams_commands")
        return false;

    const auto raw_state = m_opcp_adapter->merged_raw_state(dev_id);
    const auto profile   = m_opcp_adapter->device_profile_print(dev_id);
    const json* raw_print = nullptr;
    if (raw_state) {
        const auto print_it = raw_state->find("print");
        if (print_it != raw_state->end() && print_it->is_object())
            raw_print = &*print_it;
    }
    const json* profile_print = profile ? &*profile : nullptr;

    if (feature == "support_mqtt_alive") {
        if (raw_print) {
            if (const auto value = raw_bool_field(*raw_print, "support_mqtt_alive"))
                return *value;
        }
        if (profile_print) {
            if (const auto value = raw_bool_field(*profile_print, "support_mqtt_alive"))
                return *value;
        }
        return false;
    }

    if (feature == "support_filament_setting_inprinting") {
        if (raw_print) {
            if (const auto value = raw_bool_field(*raw_print, "support_filament_setting_inprinting"))
                return *value;
            if (const auto flag3 = read_packed_u32_field(*raw_print, "flag3"))
                return bit_value(*flag3, 3) != 0;
        }
        return false;
    }

    if (feature == "support_filament_32_colors") {
        if (raw_print) {
            if (const auto flag3 = read_packed_u32_field(*raw_print, "flag3"))
                return bit_value(*flag3, 17) != 0;
        }
        return false;
    }

    const bool per_tool_commands = raw_print && raw_print->contains("cfg") && raw_print->contains("fun") &&
                                   raw_print->contains("aux") && raw_print->contains("stat");
    if (feature == "per_tool_commands")
        return per_tool_commands;
    if (per_tool_commands)
        return true;
    if (raw_print) {
        if (const auto flag3 = read_packed_u32_field(*raw_print, "flag3"))
            return bit_value(*flag3, 9) != 0;
    }
    return false;
}

BambuToOpcpAdapter::IngestResult BBLPrinterAgent::ingest_opcp(const std::string& dev_id, const std::string& transport,
                                                              std::string json_text, std::uint64_t expected_generation)
{
    if (!m_opcp_adapter)
        return {};
    return m_opcp_adapter->ingest(dev_id, transport, json_text, expected_generation);
}

std::vector<std::string> BBLPrinterAgent::to_opcp_envelopes(const std::string& dev_id, const std::string& transport,
                                                            std::string json_text)
{
    return ingest_opcp(dev_id, transport, std::move(json_text)).envelopes;
}

void BBLPrinterAgent::reset_opcp_session(const std::string& dev_id)
{
    if (!m_opcp_adapter)
        return;
    if (dev_id.empty())
        m_opcp_adapter->reset_all();
    else
        m_opcp_adapter->end_connection(dev_id);
}

void BBLPrinterAgent::set_device_identity(const std::string& dev_id, const std::string& reported_model)
{
    if (m_opcp_adapter)
        m_opcp_adapter->set_device_identity(dev_id, reported_model);
}

void BBLPrinterAgent::install_cloud_message_callback()
{
    install_cloud_message_wrapper(m_callback_ownership, m_opcp_adapter);
}

void BBLPrinterAgent::install_local_message_callback()
{
    install_local_message_wrapper(m_callback_ownership, m_opcp_adapter);
}

void BBLPrinterAgent::install_local_connect_callback()
{
    install_local_connect_wrapper(m_callback_ownership, m_opcp_adapter);
}

void BBLPrinterAgent::install_connected_callback()
{
    install_connected_wrapper(m_callback_ownership, m_opcp_adapter);
}

void BBLPrinterAgent::install_ssdp_callback()
{
    install_ssdp_wrapper(m_callback_ownership, m_opcp_adapter);
}

namespace {

bool bbl_file_device_ready(const std::string& dev_id)
{
    if (!wxTheApp)
        return false;
    auto* devices = GUI::wxGetApp().getDeviceManager();
    auto* obj     = devices ? devices->get_my_machine(dev_id) : nullptr;
    return obj && obj->is_info_ready() && obj->m_push_count > 0;
}

} // namespace

struct BBLPrinterAgent::FileSessionState : public std::enable_shared_from_this<BBLPrinterAgent::FileSessionState>
{
    explicit FileSessionState(std::shared_ptr<BBLPrinterTransport> transport_in)
        : transport(std::move(transport_in))
    {}

    BblMediaTransport transport_snapshot(const std::string& dev_id) const
    {
        return transport ? transport->media_transport(dev_id) : BblMediaTransport{};
    }

    BblTransportDeviceInfo capture_snapshot(const std::string& dev_id) const
    {
        PrinterTransportContext context;
        context.dev_id = dev_id;
        context.ready  = bbl_file_device_ready(dev_id);
        return transport ? transport->device_info(context) : BblTransportDeviceInfo{};
    }

    std::shared_ptr<BBLPrinterFileSession> get_or_create(const std::string& dev_id)
    {
        std::function<void(std::function<void()>)> queue;
        std::shared_ptr<BBLPrinterFileSession>     session;
        bool                                       created = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            session = sessions[dev_id];
            if (session && session->is_shutdown()) {
                sessions.erase(dev_id);
                session.reset();
            }
            if (!session) {
                session = std::make_shared<BBLPrinterFileSession>(dev_id, transport);
                sessions[dev_id] = session;
                created = true;
            }
            queue = main_queue;
        }
        if (created)
            register_bbl_printer_file_session(session);
        if (session && queue)
            session->set_main_queue(queue);
        return session;
    }

    std::shared_ptr<BBLPrinterFileSession> find_session(const std::string& dev_id) const
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = sessions.find(dev_id);
        if (it == sessions.end() || !it->second || it->second->is_shutdown())
            return nullptr;
        return it->second;
    }

    std::function<void(std::function<void()>)> main_queue_fn() const
    {
        std::lock_guard<std::mutex> lock(mutex);
        return main_queue;
    }

    void set_main_queue(std::function<void(std::function<void()>)> fn)
    {
        std::vector<std::shared_ptr<BBLPrinterFileSession>> copy;
        {
            std::lock_guard<std::mutex> lock(mutex);
            main_queue = fn;
            copy.reserve(sessions.size());
            for (const auto& entry : sessions)
                if (entry.second)
                    copy.push_back(entry.second);
        }
        for (const auto& session : copy)
            session->set_main_queue(fn);
    }

    void shutdown()
    {
        std::vector<std::shared_ptr<BBLPrinterFileSession>> copy;
        {
            std::lock_guard<std::mutex> lock(mutex);
            main_queue = {};
            copy.reserve(sessions.size());
            for (const auto& entry : sessions)
                if (entry.second)
                    copy.push_back(entry.second);
            sessions.clear();
        }
        for (const auto& session : copy)
            session->shutdown();
    }

    void prepare(const std::string& dev_id, bool enabled, PrinterFileConnectionInfoFn done,
                 PrinterFileConnectionErrorFn on_failure)
    {
        if (wxTheApp && !wxIsMainThread()) {
            auto weak = weak_from_this();
            wxTheApp->CallAfter([weak, dev_id, enabled, done = std::move(done), on_failure = std::move(on_failure)]() mutable {
                if (auto state = weak.lock())
                    state->prepare_on_main(dev_id, enabled, std::move(done), std::move(on_failure));
            });
            return;
        }
        prepare_on_main(dev_id, enabled, std::move(done), std::move(on_failure));
    }

    void prepare_on_main(const std::string& dev_id, bool enabled, PrinterFileConnectionInfoFn done,
                         PrinterFileConnectionErrorFn on_failure)
    {
        auto session = get_or_create(dev_id);
        if (!session) {
            if (done)
                done(PrinterFileConnectionInfo{});
            return;
        }
        BblTransportDeviceInfo snapshot = capture_snapshot(dev_id);
        auto weak = weak_from_this();
        auto retry = [weak, dev_id]() {
            if (auto state = weak.lock())
                (void) state->retry(dev_id);
        };
        session->prepare_connection(snapshot, enabled, std::move(done), std::move(on_failure), std::move(retry));
    }

    void ensure_operation_preparation(const std::shared_ptr<BBLPrinterFileSession>& session, const std::string& dev_id)
    {
        if (!session || !session->begin_transparent_preparation())
            return;
        auto weak  = weak_from_this();
        auto start = [weak, session, dev_id]() {
            auto state = weak.lock();
            if (!state || !session->take_scheduled_preparation())
                return;
            BblTransportDeviceInfo snapshot = state->capture_snapshot(dev_id);
            const bool enabled = bbl_file_device_ready(dev_id);
            auto retry = [weak, dev_id]() {
                if (auto current = weak.lock())
                    (void) current->retry(dev_id);
            };
            session->prepare_transparent(snapshot, enabled, std::move(retry));
        };
        if (wxTheApp && !wxIsMainThread())
            wxTheApp->CallAfter(std::move(start));
        else
            start();
    }

    PrinterFileRetry retry(const std::string& dev_id)
    {
        auto session = find_session(dev_id);
        if (!session)
            return PrinterFileRetry::NotHandled;
        if (wxTheApp && !wxIsMainThread()) {
            if (!session->can_retry())
                return PrinterFileRetry::NotHandled;
            auto weak = weak_from_this();
            wxTheApp->CallAfter([weak, dev_id]() {
                if (auto state = weak.lock())
                    (void) state->retry(dev_id);
            });
            return PrinterFileRetry::Handled;
        }
        BblTransportDeviceInfo snapshot = capture_snapshot(dev_id);
        const bool enabled = session->last_enabled() || bbl_file_device_ready(dev_id);
        return session->prepare_retry(snapshot, enabled);
    }

    void reset(const std::string& dev_id)
    {
        if (auto session = find_session(dev_id))
            session->reset_connection();
    }

    std::shared_ptr<BBLPrinterTransport> transport;
    mutable std::mutex                   mutex;
    std::map<std::string, std::shared_ptr<BBLPrinterFileSession>> sessions;
    std::function<void(std::function<void()>)> main_queue;
};

BBLPrinterAgent::BBLPrinterAgent()
    : m_error_lookup(std::make_unique<BblErrorLookupState>())
    , m_opcp_adapter(std::make_shared<BambuToOpcpAdapter>())
    , m_callback_ownership(std::make_shared<CallbackOwnership>())
    , m_transport(std::make_shared<BBLPrinterTransport>(
          m_opcp_adapter, [ownership = m_callback_ownership](const std::string& dev_id) {
              if (!ownership || dev_id.empty())
                  return std::string();
              std::lock_guard<std::mutex> lock(ownership->mutex);
              const auto it = ownership->access_codes.find(dev_id);
              return it == ownership->access_codes.end() ? std::string() : it->second;
          }))
    , m_file_state(std::make_shared<FileSessionState>(m_transport))
    , m_life_token(std::make_shared<int>(0))
{}

BBLPrinterAgent::~BBLPrinterAgent()
{
    if (m_file_state)
        m_file_state->shutdown();
    if (m_life_token)
        m_life_token.reset();
}

PrinterFileCapabilities BBLPrinterAgent::file_capabilities(const std::string& /*dev_id*/) const
{
    // The native file protocol lists, previews, reads and deletes files and directories, reads G-code
    // metadata and the running job's project files. It has no command for creating, removing or
    // moving storage entries.
    PrinterFileCapabilities capabilities;
    capabilities.list         = true;
    capabilities.thumbnail    = true;
    capabilities.read         = true;
    capabilities.remove       = true;
    capabilities.metadata     = true;
    capabilities.read_project = true;
    capabilities.directories  = true;
    capabilities.move         = false;
    capabilities.mkdir        = false;
    capabilities.rmdir        = false;
    // The native file list request returns one snapshot; its truncated flag means the printer's
    // snapshot is incomplete, not that another page can be requested.
    capabilities.list_is_snapshot = true;
    return capabilities;
}

PrinterStorageActions BBLPrinterAgent::storage_actions(const std::string& dev_id) const
{
    PrinterStorageActions actions;
    actions.stored_print              = StoredPrintMode::ModelArchive;
    actions.print_history             = false;
    actions.timelapse_space           = true;
    actions.allow_model_download      = m_file_state ? m_file_state->transport_snapshot(dev_id).model_download : false;
    actions.allow_all_listed_models   = true;
    actions.internal_storage_selector = "internal";
    actions.placeholder_asset         = "printer_file";
    return actions;
}

PrinterEndpointPlan BBLPrinterAgent::plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use)
{
    if (!m_transport)
        return {};
    return m_transport->plan_endpoint(context, use);
}

std::shared_ptr<IPrinterUploadSession> BBLPrinterAgent::create_upload_session(const PrinterTransportContext& context)
{
    if (!m_transport || context.dev_id.empty() || !m_life_token)
        return nullptr;
    const BblTransportDeviceInfo device = m_transport->device_info(context);
    if (!device.media.upload)
        return nullptr;
    if (device.lan_mode && m_transport->local_upload_url(device).empty())
        return nullptr;
    std::function<void(std::function<void()>)> queue_on_main = m_file_state ? m_file_state->main_queue_fn() : nullptr;
    if (!queue_on_main && wxTheApp)
        queue_on_main = [](std::function<void()> fn) {
            if (wxTheApp && fn)
                wxTheApp->CallAfter(std::move(fn));
            else if (fn)
                fn();
        };
    return create_bbl_printer_upload_session(m_transport, m_life_token, std::move(queue_on_main));
}

bool BBLPrinterAgent::allows_internal_storage_print(const std::string& /*dev_id*/, const AppConfig* config) const
{
    if (!config)
        return false;
    const std::string disable_emmc_print = config->get("disable_emmc_print");
    return disable_emmc_print == "0" || disable_emmc_print == "false";
}

void BBLPrinterAgent::apply_internal_storage_print(PrintParams& params, bool enabled) const noexcept
{
    params.try_emmc_print = enabled;
}

std::function<bool()> BBLPrinterAgent::make_internal_upload_probe(const PrinterTransportContext& context)
{
    if (!m_transport || !m_life_token)
        return {};
    // Called on the GUI thread: snapshot the device here so the worker probe never touches GUI or
    // shared device state. Eligibility, including the internal-storage print preference, is
    // captured by the caller from the GUI before this preparation.
    const BblTransportDeviceInfo device = m_transport->device_info(context);
    bool internal_storage = device.media.internal_storage;
    if (!internal_storage && wxTheApp) {
        auto* devices = GUI::wxGetApp().getDeviceManager();
        auto* obj     = devices ? devices->get_my_machine(context.dev_id) : nullptr;
        if (obj)
            internal_storage = obj->is_support_internal_storage_print;
    }
    if (!device.lan_mode || !internal_storage)
        return {};
    const std::string url = m_transport->local_upload_url(device);
    if (url.empty())
        return {};
    return create_bbl_internal_upload_probe(url, m_life_token);
}

bool BBLPrinterAgent::uses_status_tunnel() const
{
    if (!m_callback_ownership)
        return false;
    std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
    if (!m_callback_ownership->selected_cloud.empty()) {
        const auto it = m_callback_ownership->cloud_status_tunnel.find(m_callback_ownership->selected_cloud);
        if (it != m_callback_ownership->cloud_status_tunnel.end())
            return it->second;
    }
    return m_callback_ownership->last_status_tunnel;
}

PrinterFileConnectionInfo BBLPrinterAgent::printer_file_connection_info(const std::string& dev_id) const
{
    auto session = m_file_state ? m_file_state->find_session(dev_id) : nullptr;
    return session ? session->connection_info() : PrinterFileConnectionInfo{};
}

void BBLPrinterAgent::prepare_printer_file_connection(const std::string& dev_id, bool enabled,
                                                      PrinterFileConnectionInfoFn done,
                                                      PrinterFileConnectionErrorFn on_failure)
{
    if (!m_file_state || dev_id.empty()) {
        if (done)
            done(PrinterFileConnectionInfo{});
        return;
    }
    m_file_state->prepare(dev_id, enabled, std::move(done), std::move(on_failure));
}

PrinterFileRetry BBLPrinterAgent::retry_printer_file_connection(const std::string& dev_id)
{
    if (!m_file_state || dev_id.empty())
        return PrinterFileRetry::NotHandled;
    return m_file_state->retry(dev_id);
}

void BBLPrinterAgent::reset_printer_file_connection(const std::string& dev_id)
{
    if (m_file_state && !dev_id.empty())
        m_file_state->reset(dev_id);
}

int BBLPrinterAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                        std::size_t offset, PrinterFileListFn callback)
{
    return list_printer_files(dev_id, root, std::string(), path, offset, std::move(callback));
}

int BBLPrinterAgent::list_printer_files(const std::string& dev_id, PrinterFileRoot root, const std::string& storage,
                                        const std::string& path, std::size_t offset, PrinterFileListFn callback)
{
    if (!m_file_state || dev_id.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, false);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->list_printer_files(root, storage, path, offset, std::move(callback));
    if (result != 0 && report)
        report(result, {}, false);
    return result;
}

int BBLPrinterAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                                PrinterFileThumbnailFn callback)
{
    return get_printer_file_thumbnail(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path},
                                      std::string(), std::move(callback));
}

int BBLPrinterAgent::get_printer_file_thumbnail(const std::string& dev_id, PrinterFileRoot root,
                                                const PrinterFileIdentifier& file, const std::string& thumbnail,
                                                PrinterFileThumbnailFn callback)
{
    if (!m_file_state || dev_id.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->get_printer_file_thumbnail(root, file, thumbnail, std::move(callback));
    if (result != 0 && report)
        report(result, {});
    return result;
}

int BBLPrinterAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                       std::uint64_t size, PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    return read_printer_file(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path}, size,
                             std::move(chunk), std::move(done));
}

int BBLPrinterAgent::read_printer_file(const std::string& dev_id, PrinterFileRoot root,
                                       const PrinterFileIdentifier& file, std::uint64_t size,
                                       PrinterFileChunkFn chunk, PrinterFileReadFn done)
{
    if (!m_file_state || dev_id.empty())
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    return session->read_printer_file(root, file, size, std::move(chunk), std::move(done));
}

int BBLPrinterAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root, const std::string& path,
                                         PrinterFileDeleteFn callback)
{
    return delete_printer_file(dev_id, root, PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path},
                               std::move(callback));
}

int BBLPrinterAgent::delete_printer_file(const std::string& dev_id, PrinterFileRoot root,
                                         const PrinterFileIdentifier& file, PrinterFileDeleteFn callback)
{
    if (!m_file_state || dev_id.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->delete_printer_file(root, file, std::move(callback));
    if (result != 0 && report)
        report(result);
    return result;
}

bool BBLPrinterAgent::supports_files_batch(const std::string& /*dev_id*/) const
{
    return true;
}

int BBLPrinterAgent::delete_printer_files(const std::string& dev_id, PrinterFileRoot root,
                                          const std::vector<std::string>& paths, PrinterFileDeleteBatchFn callback)
{
    std::vector<PrinterFileIdentifier> files;
    files.reserve(paths.size());
    for (const std::string& path : paths)
        files.push_back(PrinterFileIdentifier{path, PrinterFileIdentifierKind::Path});
    return delete_printer_files(dev_id, root, files, std::move(callback));
}

int BBLPrinterAgent::delete_printer_files(const std::string& dev_id, PrinterFileRoot root,
                                          const std::vector<PrinterFileIdentifier>& files,
                                          PrinterFileDeleteBatchFn callback)
{
    if (files.empty()) {
        PrinterFileDeleteOutcome outcome;
        outcome.answered = false;
        outcome.result   = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        if (callback)
            callback(outcome);
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    if (!m_file_state || dev_id.empty()) {
        PrinterFileDeleteOutcome outcome;
        outcome.result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        for (const PrinterFileIdentifier& file : files)
            outcome.failed.push_back(file.value);
        if (callback)
            callback(outcome);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->delete_printer_files(root, files, std::move(callback));
    if (result != 0 && report) {
        PrinterFileDeleteOutcome outcome;
        outcome.answered = false;
        outcome.result   = result;
        for (const PrinterFileIdentifier& file : files)
            outcome.failed.push_back(file.value);
        report(outcome);
    }
    return result;
}

int BBLPrinterAgent::get_printer_file_metadata(const std::string& dev_id, const std::string& path,
                                               PrinterFileMetadataFn callback)
{
    if (!m_file_state || dev_id.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->get_printer_file_metadata(path, std::move(callback));
    if (result != 0 && report)
        report(result, {});
    return result;
}

int BBLPrinterAgent::get_printer_file_metadata_batch(const std::string& dev_id, PrinterFileRoot root,
                                                     const std::vector<std::string>& paths,
                                                     PrinterFileMetadataBatchFn callback)
{
    if (paths.empty()) {
        PrinterFileMetadataBatch outcome;
        outcome.request_result = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        outcome.result         = BAMBU_NETWORK_ERR_INVALID_HANDLE;
        if (callback)
            callback(outcome);
        return BAMBU_NETWORK_ERR_INVALID_HANDLE;
    }
    if (!m_file_state || dev_id.empty()) {
        PrinterFileMetadataBatch outcome;
        outcome.request_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        outcome.result         = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        for (const std::string& path : paths) {
            PrinterFileMetadataEntry entry;
            entry.path   = path;
            entry.result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
            outcome.results.push_back(std::move(entry));
        }
        if (callback)
            callback(outcome);
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->get_printer_file_metadata_batch(root, paths, std::move(callback));
    if (result != 0 && report) {
        PrinterFileMetadataBatch outcome;
        outcome.request_result = result;
        outcome.result         = result;
        for (const std::string& path : paths) {
            PrinterFileMetadataEntry entry;
            entry.path   = path;
            entry.result = result;
            outcome.results.push_back(std::move(entry));
        }
        report(outcome);
    }
    return result;
}

namespace {

struct ModelArchiveFetchState
{
    ModelArchiveFetchState(PrinterModelArchiveRequest request_in, PrinterFileCancelledFn cancelled_in,
                           PrinterFileModelArchiveFn done_in, BBLModelArchivePrimitives primitives_in)
        : request(std::move(request_in))
        , cancelled(std::move(cancelled_in))
        , done(std::move(done_in))
        , primitives(std::move(primitives_in))
    {}

    const PrinterModelArchiveRequest request;
    const PrinterFileCancelledFn     cancelled;
    PrinterFileModelArchiveFn        done;
    const BBLModelArchivePrimitives  primitives;

    std::mutex  cancelled_mutex;
    std::mutex  bytes_mutex;
    std::mutex  finish_mutex;
    std::string read_bytes;
    bool        read_invalid = false;
    bool        finished     = false;
    int         final_result = 0;

    std::atomic<bool> metadata_once{false};
    std::atomic<bool> archive_once{false};
    std::atomic<bool> read_done_once{false};
};

bool model_archive_finished(const std::shared_ptr<ModelArchiveFetchState>& state)
{
    std::lock_guard<std::mutex> lock(state->finish_mutex);
    return state->finished;
}

bool model_archive_cancelled(const std::shared_ptr<ModelArchiveFetchState>& state)
{
    if (!state->cancelled)
        return false;
    std::lock_guard<std::mutex> lock(state->cancelled_mutex);
    if (!state->cancelled)
        return false;
    try {
        return state->cancelled();
    } catch (...) {
        return true;
    }
}

bool finish_model_archive(const std::shared_ptr<ModelArchiveFetchState>& state, int result, std::string archive)
{
    PrinterFileModelArchiveFn done;
    {
        std::lock_guard<std::mutex> lock(state->finish_mutex);
        if (state->finished)
            return false;
        state->finished     = true;
        state->final_result = result;
        done                = std::move(state->done);
    }
    if (done)
        done(result, std::move(archive));
    return true;
}

void start_model_archive_metadata(const std::shared_ptr<ModelArchiveFetchState>& state);
void start_model_archive_lightweight(const std::shared_ptr<ModelArchiveFetchState>& state,
                                     std::vector<std::string> plate_thumbnails);
void start_model_archive_full_read(const std::shared_ptr<ModelArchiveFetchState>& state);

void on_model_archive_metadata(const std::shared_ptr<ModelArchiveFetchState>& state, int result, PrinterFileMetadata metadata)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    if (result == BAMBU_NETWORK_ERR_CANCELED || result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED) {
        finish_model_archive(state, result, {});
        return;
    }
    // Metadata only supplies the plate thumbnail keys; losing it still permits the lightweight
    // archive fetch without them.
    std::vector<std::string> thumbnails;
    if (result == 0)
        thumbnails = std::move(metadata.plate_thumbnails);
    start_model_archive_lightweight(state, std::move(thumbnails));
}

void start_model_archive_metadata(const std::shared_ptr<ModelArchiveFetchState>& state)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    auto callback = [state](int result, PrinterFileMetadata metadata) {
        if (state->metadata_once.exchange(true))
            return;
        on_model_archive_metadata(state, result, std::move(metadata));
    };
    const int sent = state->primitives.metadata
                         ? state->primitives.metadata(state->request.file.value, callback)
                         : ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (sent != 0 && !state->metadata_once.exchange(true))
        on_model_archive_metadata(state, sent, {});
}

void on_model_archive_lightweight(const std::shared_ptr<ModelArchiveFetchState>& state, int result, std::string archive)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    if (result == 0) {
        finish_model_archive(state, 0, std::move(archive));
        return;
    }
    if (result == BAMBU_NETWORK_ERR_CANCELED || result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED) {
        finish_model_archive(state, result, {});
        return;
    }
    if (result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED) {
        start_model_archive_full_read(state);
        return;
    }
    finish_model_archive(state, result, {});
}

void start_model_archive_lightweight(const std::shared_ptr<ModelArchiveFetchState>& state,
                                     std::vector<std::string> plate_thumbnails)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    auto callback = [state](int result, std::string archive) {
        if (state->archive_once.exchange(true))
            return;
        on_model_archive_lightweight(state, result, std::move(archive));
    };
    const int sent = state->primitives.archive
                         ? state->primitives.archive(state->request.file.value, plate_thumbnails, callback)
                         : ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (sent != 0 && !state->archive_once.exchange(true))
        on_model_archive_lightweight(state, sent, {});
}

void on_model_archive_full_read(const std::shared_ptr<ModelArchiveFetchState>& state, int result)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    bool        invalid = false;
    std::string bytes;
    {
        std::lock_guard<std::mutex> lock(state->bytes_mutex);
        invalid = state->read_invalid;
        if (!invalid && result == 0)
            bytes = std::move(state->read_bytes);
    }
    if (invalid) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_INVALID_RESULT, {});
        return;
    }
    if (result != 0) {
        finish_model_archive(state, result, {});
        return;
    }
    if (static_cast<std::uint64_t>(bytes.size()) != state->request.size) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_INVALID_RESULT, {});
        return;
    }
    finish_model_archive(state, 0, std::move(bytes));
}

void start_model_archive_full_read(const std::shared_ptr<ModelArchiveFetchState>& state)
{
    if (model_archive_finished(state))
        return;
    if (model_archive_cancelled(state)) {
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
        return;
    }
    auto chunk = [state](std::uint64_t offset, std::string data) -> bool {
        if (model_archive_finished(state))
            return false;
        if (model_archive_cancelled(state))
            return false;
        std::lock_guard<std::mutex> lock(state->bytes_mutex);
        if (offset != static_cast<std::uint64_t>(state->read_bytes.size())) {
            state->read_invalid = true;
            return false;
        }
        if (offset > state->request.size || static_cast<std::uint64_t>(data.size()) > state->request.size - offset) {
            state->read_invalid = true;
            return false;
        }
        state->read_bytes.append(data);
        return true;
    };
    auto callback = [state](int result) {
        if (state->read_done_once.exchange(true))
            return;
        on_model_archive_full_read(state, result);
    };
    const int sent = state->primitives.read
                         ? state->primitives.read(state->request.root, state->request.file, state->request.size, chunk, callback)
                         : ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (sent != 0 && !state->read_done_once.exchange(true))
        on_model_archive_full_read(state, sent);
}

} // namespace

int BBLPrinterAgent::fetch_printer_model_archive_sequence(PrinterModelArchiveRequest request,
                                                          PrinterFileCancelledFn cancelled,
                                                          PrinterFileModelArchiveFn done,
                                                          BBLModelArchivePrimitives primitives)
{
    if (!done)
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (request.dev_id.empty() || request.file.value.empty()) {
        done(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto state = std::make_shared<ModelArchiveFetchState>(std::move(request), std::move(cancelled), std::move(done),
                                                          std::move(primitives));
    if (model_archive_cancelled(state))
        finish_model_archive(state, BAMBU_NETWORK_ERR_CANCELED, {});
    else
        start_model_archive_metadata(state);
    std::lock_guard<std::mutex> lock(state->finish_mutex);
    return state->finished ? state->final_result : 0;
}

int BBLPrinterAgent::fetch_printer_model_archive(PrinterModelArchiveRequest request,
                                                 PrinterFileCancelledFn cancelled,
                                                 PrinterFileModelArchiveFn done)
{
    if (!done)
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    if (!m_file_state || request.dev_id.empty() || request.file.value.empty()) {
        done(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(request.dev_id);
    if (!session) {
        done(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    m_file_state->ensure_operation_preparation(session, request.dev_id);

    std::weak_ptr<BBLPrinterFileSession> weak_session = session;
    BBLModelArchivePrimitives            primitives;
    primitives.metadata = [weak_session](const std::string& path, PrinterFileMetadataFn callback) {
        auto current = weak_session.lock();
        return current ? current->get_printer_file_metadata(path, std::move(callback)) : BAMBU_NETWORK_ERR_CANCELED;
    };
    primitives.archive = [weak_session](const std::string& path, const std::vector<std::string>& plate_thumbnails,
                                        PrinterFileModelArchiveFn callback) {
        auto current = weak_session.lock();
        return current ? current->fetch_printer_model_archive(path, plate_thumbnails, std::move(callback))
                       : BAMBU_NETWORK_ERR_CANCELED;
    };
    primitives.read = [weak_session](PrinterFileRoot root, const PrinterFileIdentifier& file, std::uint64_t size,
                                     PrinterFileChunkFn chunk, PrinterFileReadFn read_done) {
        auto current = weak_session.lock();
        return current ? current->read_printer_file(root, file, size, std::move(chunk), std::move(read_done))
                       : BAMBU_NETWORK_ERR_CANCELED;
    };
    return fetch_printer_model_archive_sequence(std::move(request), std::move(cancelled), std::move(done),
                                                std::move(primitives));
}

int BBLPrinterAgent::read_project_file(const std::string& dev_id, const std::string& rel_path,
                                       PrinterProjectFileFn callback)
{
    if (!m_file_state || dev_id.empty()) {
        if (callback)
            callback(ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {});
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
    }
    auto session = m_file_state->get_or_create(dev_id);
    m_file_state->ensure_operation_preparation(session, dev_id);
    auto report  = callback;
    const int result = session->read_project_file(rel_path, std::move(callback));
    if (result != 0 && report)
        report(result, {});
    return result;
}

int BBLPrinterAgent::move_printer_file(const std::string& /*dev_id*/, const std::string& /*path*/,
                                       const std::string& /*to*/, PrinterFileChangeFn callback)
{
    if (callback)
        callback(PrinterFileChange{false, ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, 0});
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int BBLPrinterAgent::make_printer_directory(const std::string& /*dev_id*/, const std::string& /*path*/,
                                            PrinterFileChangeFn callback)
{
    if (callback)
        callback(PrinterFileChange{false, ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, 0});
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

int BBLPrinterAgent::remove_printer_directory(const std::string& /*dev_id*/, const std::string& /*path*/,
                                              PrinterFileChangeFn callback)
{
    if (callback)
        callback(PrinterFileChange{false, ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED, {}, 0});
    return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
}

bool BBLPrinterAgent::network_plugin_enabled(const AppConfig* config)
{
    return config && config->get_bool("installed_networking");
}

bool BBLPrinterAgent::allows_diagnostic_network(const std::string& /*dev_id*/) const
{
    // A missing GUI application or configuration means the plug-in is not available,
    // so its online sources are unavailable too.
    const GUI::GUI_App* app = dynamic_cast<const GUI::GUI_App*>(wxTheApp);
    return app && network_plugin_enabled(app->app_config);
}

void BBLPrinterAgent::initialize_error_lookup(const std::string& dev_id, const std::string& /*model_id*/,
                                              const std::string& locale, bool allow_network)
{
    const std::string dev_type = bbl_error_dev_type(dev_id);
    if (dev_type.empty())
        return;

    const std::string lang = bbl_error_language(locale);
    const std::string key  = dev_type + "|" + lang;
    auto&             state = *m_error_lookup;
    std::lock_guard<std::mutex> lock(state.mutex);
    auto& entry = state.entries[key];

    const std::time_t now = std::time(nullptr);
    const bool        empty = entry.info.empty() || entry.action.empty();
    const std::time_t ttl   = empty ? 60 : (24 * 60 * 60);
    if (entry.loaded && entry.refreshed != 0 && now - entry.refreshed < ttl)
        return;

    entry.loaded    = true;
    entry.refreshed = now;

    auto info   = bbl_load_local_error_json("info", lang, dev_type);
    auto action = bbl_load_local_error_json("action", lang, dev_type);
    if (info.first.is_object())
        entry.info = std::move(info.first);
    if (action.first.is_object())
        entry.action = std::move(action.first);

    if (!allow_network)
        return;

    const std::string info_version = bbl_json_version(entry.info);
    if (auto fetched = bbl_fetch_error_json("info", lang, dev_type, info_version);
        fetched && bbl_version_is_newer(bbl_json_version(*fetched), info_version)) {
        entry.info = std::move(*fetched);
        if (!data_dir().empty())
            bbl_write_json(bbl_path_from_utf8(data_dir()) / "hms" / "bbl" /
                               bbl_path_from_utf8(bbl_error_file_name("info", lang, dev_type)),
                           entry.info);
    }

    const std::string action_version = bbl_json_version(entry.action);
    if (auto fetched = bbl_fetch_error_json("action", lang, dev_type, action_version);
        fetched && bbl_version_is_newer(bbl_json_version(*fetched), action_version)) {
        entry.action = std::move(*fetched);
        if (!data_dir().empty())
            bbl_write_json(bbl_path_from_utf8(data_dir()) / "hms" / "bbl" /
                               bbl_error_file_name("action", locale, dev_type),
                           entry.action);
    }
}

std::optional<PrinterErrorInfo> BBLPrinterAgent::lookup_error(const PrinterErrorQuery& query) const
{
    if (!m_error_lookup)
        return std::nullopt;

    const std::string dev_type = bbl_error_dev_type(query.dev_id);
    if (dev_type.empty())
        return std::nullopt;

    const std::string lang = bbl_error_language(query.locale);
    auto& state = *m_error_lookup;
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto                  it = state.entries.find(dev_type + "|" + lang);
    if (it == state.entries.end() || !it->second.loaded)
        return std::nullopt;

    const auto& entry = it->second;
    const std::string code = boost::to_upper_copy(query.code);
    const bool may_network = query.allow_network;

    if (query.kind == PrinterErrorKind::hms) {
        if (!entry.info.is_object() || !entry.info.contains("data"))
            return std::nullopt;
        const auto& data = entry.info["data"];
        if (!data.is_object() || !data.contains("device_hms"))
            return std::nullopt;

        auto intro = bbl_find_intro(data["device_hms"], lang, code);
        if (!intro)
            return std::nullopt;

        PrinterErrorInfo result;
        result.message = std::move(*intro);
        if (may_network)
            result.wiki_url = bbl_wiki_url(code, query.dev_id, lang);
        return result;
    }

    PrinterErrorInfo result;
    bool             found = false;

    if (entry.info.is_object() && entry.info.contains("data")) {
        const auto& data = entry.info["data"];
        if (data.is_object() && data.contains("device_error")) {
            if (auto intro = bbl_find_intro(data["device_error"], lang, code)) {
                result.message  = std::move(*intro);
                result.internal = result.message->empty();
                found           = true;
            }
        }
    }

    if (entry.action.is_object() && entry.action.contains("data") && entry.action["data"].is_array()) {
        for (const auto& item : entry.action["data"]) {
            if (!item.is_object() || !item.contains("ecode") || !item["ecode"].is_string())
                continue;
            if (boost::to_upper_copy(item["ecode"].get<std::string>()) != code)
                continue;

            bool device_matches = false;
            if (item.contains("device") && item["device"].is_string()) {
                const std::string device = item["device"].get<std::string>();
                device_matches = boost::to_upper_copy(device) == boost::to_upper_copy(dev_type) ||
                                 boost::to_upper_copy(device) == "DEFAULT";
            }
            if (!device_matches)
                continue;

            if (item.contains("image") && item["image"].is_string()) {
                const std::string image_value = item["image"].get<std::string>();
                if (bbl_is_http_url(image_value)) {
                    if (may_network)
                        result.image = image_value;
                } else if (!bbl_is_remote_location(image_value)) {
                    const std::string image = bbl_local_image_path(image_value);
                    if (!image.empty())
                        result.image = image;
                }
            }
            if (item.contains("actions") && item["actions"].is_array()) {
                std::vector<int> buttons;
                for (const auto& action : item["actions"]) {
                    if (action.is_number_integer())
                        buttons.push_back(action.get<int>());
                }
                result.buttons = std::move(buttons);
            }
            found = true;
            break;
        }
    }

    // Legacy Bambu dialog codes the server catalogue does not describe with action
    // rows. These ids match DeviceErrorDialog's DBL_CHECK_RETRY, DBL_CHECK_OK and
    // JUMP_TO_LIVEVIEW values.
    if (code.size() == 8) {
        const std::string legacy_code = code.substr(0, 4) + "-" + code.substr(4);
        if (legacy_code == "0701-8004" || legacy_code == "0701-8005" || legacy_code == "0701-8007" ||
            legacy_code == "0701-8012" || legacy_code == "0702-8012" || legacy_code == "0703-8012" ||
            legacy_code == "07FF-8012" || legacy_code == "07FF-8013") {
            result.buttons = std::vector<int>{10002, 10004};
            found          = true;
        } else if (legacy_code == "0300-8003" || legacy_code == "0300-8002" || legacy_code == "0300-800A") {
            if (!result.buttons.has_value())
                result.buttons = std::vector<int>{};
            result.buttons->push_back(13);
            found = true;
        }
    }

    if (!found)
        return std::nullopt;
    return result;
}

void BBLPrinterAgent::set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud)
{
    // BBL uses the networking plug-in for cloud transport, but its cloud agent owns the
    // camera/tunnel URL lookup used by remote endpoints and upload fallback.
    if (m_transport)
        m_transport->set_cloud_agent(std::move(cloud));
}

// ============================================================================
// Communication
// ============================================================================

int BBLPrinterAgent::command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    if (ams_id == -1) {
        const std::string gcode   = (boost::format("M620 R%1% \n") % slot_id).str();
        j["print"]["command"]     = "gcode_line";
        j["print"]["param"]       = gcode;
        j["print"]["sequence_id"] = std::to_string(sequence_id);
        return publish(dev_id, j, lan_mode);
    }

    j["print"]["command"]     = "ams_get_rfid";
    j["print"]["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
    j["print"]["ams_id"]      = ams_id;
    j["print"]["slot_id"]     = slot_id;
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_get_auto_nozzle_mapping(std::string dev_id, const nlohmann::json& request, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]                = request;
    j["print"]["command"]     = "get_auto_nozzle_mapping";
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_ams_switch_firmware(std::string dev_id, int firmware_idx, int sequence_id, bool lan_mode,
                                                 nlohmann::json* out_request)
{
    nlohmann::json j;
    j["upgrade"]["command"]     = "mc_for_ams_firmware_upgrade";
    j["upgrade"]["sequence_id"] = std::to_string(sequence_id);
    j["upgrade"]["src_id"]      = 1;
    j["upgrade"]["id"]          = firmware_idx;
    if (out_request)
        *out_request = j;
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_ack_proceed(std::string dev_id, const nlohmann::json& proceed, bool lan_mode)
{
    if (!proceed.is_object() || !proceed.contains("command") || proceed["command"].empty())
        return -1;
    nlohmann::json print = proceed;
    print["err_code"]    = 0;
    if (print.contains("err_ignored"))
        print["err_ignored"].push_back(print["err_index"]);
    else
        print["err_ignored"] = std::vector<int>{print["err_index"]};
    for (auto& item : print["err_ignored"]) {
        nlohmann::json error_item;
        error_item["idx"]  = item.get<int>();
        error_item["mode"] = 0;
        print["rm_idx"].push_back(error_item);
    }
    print["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
    nlohmann::json j;
    j["print"] = std::move(print);
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_dont_remind_next_time(std::string dev_id, const nlohmann::json& mqtt_guard_json, bool lan_mode)
{
    if (!mqtt_guard_json.contains("command") || !mqtt_guard_json.contains("err_index") || mqtt_guard_json["err_index"].empty())
        return -1;
    try {
        nlohmann::json print;
        print["sequence_id"] = std::to_string(MachineObject::m_sequence_id++);
        print["command"]     = mqtt_guard_json["command"].get<std::string>();
        const int err_index  = mqtt_guard_json["err_index"].get<int>();
        if (mqtt_guard_json.contains("err_ignored") && mqtt_guard_json["err_ignored"].is_array()) {
            print["err_ignored"] = mqtt_guard_json["err_ignored"];
            print["err_ignored"].push_back(err_index);
        } else {
            print["err_ignored"] = std::vector<int>{err_index};
        }
        for (auto& item : print["err_ignored"]) {
            if (!item.is_number_integer())
                continue;
            nlohmann::json item_json;
            item_json["idx"]  = item.get<int>();
            item_json["mode"] = 1;
            print["rm_idx"].push_back(item_json);
        }
        nlohmann::json j;
        j["print"] = std::move(print);
        return publish(dev_id, j, lan_mode, 1);
    } catch (const nlohmann::json::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "JSON parsing error in command_dont_remind_next_time: " << e.what();
        return -1;
    }
}

int BBLPrinterAgent::command_ams_calibrate(std::string dev_id, int ams_id, int sequence_id, bool lan_mode)
{
    const std::string gcode = (boost::format("M620 C%1% \n") % ams_id).str();
    nlohmann::json j;
    j["print"]["command"] = "gcode_line";
    j["print"]["param"] = gcode;
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_ams_select_tray(std::string dev_id, std::string tray_id, int sequence_id, bool lan_mode)
{
    const std::string gcode = (boost::format("M620 P%1% \n") % tray_id).str();
    nlohmann::json j;
    j["print"]["command"] = "gcode_line";
    j["print"]["param"] = gcode;
    j["print"]["sequence_id"] = std::to_string(sequence_id);
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::command_axis_control(std::string dev_id, std::string axis, double unit, double input_val, int speed,
                                           bool is_core_xy, bool supports_mqtt_axis_control, int sequence_id, bool lan_mode)
{
    nlohmann::json j;
    j["print"]["sequence_id"] = std::to_string(sequence_id);

    if (supports_mqtt_axis_control) {
        int dir = input_val > 0 ? 1 : -1;
        // i3-arch printers move the bed for Y, so the on-screen direction is
        // reversed -- same negation the g-code fallback below applies. Z comes
        // with its sign in G-code coordinates already.
        if (!is_core_xy && axis == "Y") {
            dir = -dir;
        }

        j["print"]["command"] = "xyz_ctrl";
        j["print"]["axis"] = axis;
        j["print"]["dir"] = dir;
        j["print"]["mode"] = (std::abs(input_val) >= 10) ? 1 : 0;
        return publish(dev_id, j, lan_mode);
    }

    double value = input_val;
    if (!is_core_xy && axis == "Y") {
        value = -1.0 * input_val;
    }

    std::string value_str = (boost::format("%.1f") % (value * unit)).str();
    std::string gcode;
    if (axis == "X" || axis == "Y" || axis == "Z") {
        gcode = (boost::format("M211 S \nM211 X1 Y1 Z1\nM1002 push_ref_mode\nG91 \nG1 %1%%2% F%3%\nM1002 pop_ref_mode\nM211 R\n")
                 % axis % value_str % speed).str();
    } else if (axis == "E") {
        gcode = (boost::format("M83 \nG0 %1%%2% F%3%\n") % axis % value_str % speed).str();
    } else {
        return -1;
    }

    j["print"]["command"] = "gcode_line";
    j["print"]["param"] = gcode;
    return publish(dev_id, j, lan_mode);
}

int BBLPrinterAgent::publish(const std::string& dev_id, const nlohmann::json& j, bool lan_mode, int qos)
{
    const int rtn = lan_mode ? send_message_to_printer(dev_id, j.dump(), qos, 0) : send_message(dev_id, j.dump(), qos, 0);
    if (rtn == 0) {
        BOOST_LOG_TRIVIAL(info) << "publish_json: " << j.dump() << " code: " << rtn;
    } else {
        BOOST_LOG_TRIVIAL(error) << "publish_json: " << j.dump() << " code: " << rtn;
    }
    return rtn;
}

int BBLPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    if (const int prepare_rc = prepare_outgoing_payload(dev_id, json_str); prepare_rc != 0)
        return prepare_rc;
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_send_message();
    PRINTER_COMM_LOG(const std::string sent_dev_id = dev_id, sent_json = json_str);
    if (func && agent) {
        // Only the legacy plug-in lacks `flag`; 02.03.00 already takes it, and routing that
        // series through the legacy form would silently drop MessageFlag sign/encrypt.
        switch (plugin.network_abi()) {
        case NetworkAbi::Legacy: {
            auto legacy_func = as_abi<func_send_message_legacy>(func);
            return PRINTER_COMM_RESULT(legacy_func(agent, std::move(dev_id), std::move(json_str), qos),
                                       comm_mqtt_send("cloud-mqtt", sent_dev_id, sent_json, qos, rc));
        }
        case NetworkAbi::V0203:
        case NetworkAbi::Current:
            return PRINTER_COMM_RESULT(func(agent, std::move(dev_id), std::move(json_str), qos, flag),
                                       comm_mqtt_send("cloud-mqtt", sent_dev_id, sent_json, qos, rc));
        default:
            return -1;
        }
    }
    return -1;
}

int BBLPrinterAgent::connect_printer(const PrinterConnectionParams& params)
{
    if (m_opcp_adapter && !params.dev_id.empty()) {
        // A new connection starts a fresh per-device session; stale messages from the old
        // generation are rejected by the expected-generation check.
        m_opcp_adapter->end_transport_connection("lan");
        const std::uint64_t generation = m_opcp_adapter->begin_connection(params.dev_id, "lan");
        if (m_callback_ownership) {
            {
                std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
                m_callback_ownership->lan_active     = true;
                m_callback_ownership->lan_dev        = params.dev_id;
                m_callback_ownership->lan_generation = generation;
                m_callback_ownership->lan_gate       = std::make_shared<BBLPrinterAgent::CallbackOwnership::DeliveryGate>();
            }
            install_local_message_callback();
            install_local_connect_callback();
        }
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_connect_printer();
#if !BBL_RELEASE_TO_PUBLIC
    const bool use_ssl_for_mqtt = GUI::wxGetApp().app_config &&
                                  GUI::wxGetApp().app_config->get_bool("enable_ssl_for_mqtt");
#else
    bool use_ssl_for_mqtt = true;
    if (auto* dev_manager = GUI::wxGetApp().getDeviceManager()) {
        if (auto* machine = dev_manager->get_my_machine(params.dev_id))
            use_ssl_for_mqtt = machine->local_use_ssl;
    }
#endif
    if (func && agent) {
        trust_ca_file(params.dev_id, params.ca_file);
        return PRINTER_COMM_RESULT(func(agent, params.dev_id, params.host, params.username, params.password, use_ssl_for_mqtt),
                                   comm_call("connect_printer",
                                             {{"dev_id", params.dev_id},
                                              {"host", params.host},
                                              {"username", params.username},
                                              {"password", params.password},
                                              {"use_ssl", use_ssl_for_mqtt}},
                                             rc));
    }
    return -1;
}

std::string BBLPrinterAgent::cert_dir_with_cas(const std::string& bundled_dir, const std::string& out_dir, const std::set<std::string>& extra_cas)
{
    namespace fs = boost::filesystem;

    std::string extra;
    for (const std::string& ca_file : extra_cas) {
        std::string pem;
        try {
            load_string_file(ca_file, pem);
        } catch (const std::exception&) {
            pem.clear();
        }
        const std::string certs = ca_certificates_pem(pem);
        if (certs.empty()) {
            BOOST_LOG_TRIVIAL(warning) << "Ignoring CA file, it holds no readable CA certificate: " << ca_file;
            continue;
        }
        extra += certs;
    }
    if (extra.empty())
        return bundled_dir;

    try {
        std::string bundle;
        load_string_file(fs::path(bundled_dir) / "printer.cer", bundle);
        if (!bundle.empty() && bundle.back() != '\n')
            bundle += '\n';

        const fs::path out(out_dir);
        fs::create_directories(out);
        for (const fs::directory_entry& entry : fs::directory_iterator(bundled_dir)) {
            if (!fs::is_regular_file(entry.status()) || entry.path().filename() == "printer.cer")
                continue;
            std::string content;
            load_string_file(entry.path(), content);
            replace_file(out / entry.path().filename(), content);
        }
        replace_file(out / "printer.cer", bundle + extra);
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(error) << "Cannot build cert folder with custom CAs, using the bundled one: " << e.what();
        return bundled_dir;
    }
    return out_dir;
}

int BBLPrinterAgent::disconnect_printer()
{
    if (m_opcp_adapter) {
        m_opcp_adapter->end_transport_connection("lan");
        m_opcp_adapter->end_transport_connection("cloud");
    }
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->lan_active     = false;
            m_callback_ownership->lan_dev.clear();
            m_callback_ownership->lan_generation = 0;
            m_callback_ownership->lan_gate.reset();
            m_callback_ownership->cloud.clear();
            m_callback_ownership->selected_cloud.clear();
            m_callback_ownership->access_code_requests.clear();
            m_callback_ownership->access_codes.clear();
            m_callback_ownership->cloud_status_tunnel.clear();
            m_callback_ownership->last_status_tunnel = false;
        }
        install_cloud_message_callback();
        install_local_message_callback();
        install_local_connect_callback();
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_disconnect_printer();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent), comm_call("disconnect_printer", json::object(), rc));
    }
    return -1;
}

int BBLPrinterAgent::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    if (const int prepare_rc = prepare_outgoing_payload(dev_id, json_str); prepare_rc != 0)
        return prepare_rc;
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_send_message_to_printer();
    PRINTER_COMM_LOG(const std::string sent_dev_id = dev_id, sent_json = json_str);
    if (func && agent) {
        switch (plugin.network_abi()) {
        case NetworkAbi::Legacy: {
            auto legacy_func = as_abi<func_send_message_to_printer_legacy>(func);
            return PRINTER_COMM_RESULT(legacy_func(agent, std::move(dev_id), std::move(json_str), qos),
                                       comm_mqtt_send("lan-mqtt", sent_dev_id, sent_json, qos, rc));
        }
        case NetworkAbi::V0203:
        case NetworkAbi::Current:
            return PRINTER_COMM_RESULT(func(agent, std::move(dev_id), std::move(json_str), qos, flag),
                                       comm_mqtt_send("lan-mqtt", sent_dev_id, sent_json, qos, rc));
        default:
            return -1;
        }
    }
    return -1;
}

// ============================================================================
// Certificates
// ============================================================================

int BBLPrinterAgent::check_cert()
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_check_cert();
    if (func && agent) {
        return func(agent);
    }
    return -1;
}

void BBLPrinterAgent::install_device_cert(std::string dev_id, bool lan_only)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_install_device_cert();
    if (func && agent) {
        func(agent, dev_id, lan_only);
    }
}

// ============================================================================
// Discovery
// ============================================================================

bool BBLPrinterAgent::start_discovery(bool start, bool sending)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_start_discovery();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, start, sending),
                                   comm_call("start_discovery", {{"start", start}, {"sending", sending}}, rc ? 0 : -1));
    }
    return false;
}

bool BBLPrinterAgent::discovers_on_lan() const
{
    // Discovery runs inside the network plug-in, so it exists only while the plug-in is loaded.
    auto& plugin = BBLNetworkPlugin::instance();
    return plugin.is_loaded() && plugin.has_agent();
}

// ============================================================================
// Binding
// ============================================================================

int BBLPrinterAgent::ping_bind(std::string ping_code)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_ping_bind();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, ping_code), comm_call("ping_bind", {{"ping_code", ping_code}}, rc));
    }
    return -1;
}

int BBLPrinterAgent::bind_detect(std::string dev_ip, std::string sec_link, detectResult& detect)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_bind_detect();
    if (func && agent) {
        const int result = PRINTER_COMM_RESULT(func(agent, dev_ip, sec_link, detect),
                                               comm_call("bind_detect",
                                                         {{"dev_ip", dev_ip},
                                                          {"sec_link", sec_link},
                                                          {"dev_id", detect.dev_id},
                                                          {"dev_name", detect.dev_name},
                                                          {"connect_type", detect.connect_type},
                                                          {"bind_state", detect.bind_state},
                                                          {"version", detect.version}},
                                                         rc));
        if (result == 0 && m_opcp_adapter && !detect.dev_id.empty())
            m_opcp_adapter->set_device_identity(detect.dev_id, detect.model_id);
        return result;
    }
    return -1;
}

int BBLPrinterAgent::bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link, std::string timezone, bool improved, OnUpdateStatusFn update_fn)
{
    if (m_opcp_adapter && !dev_id.empty())
        m_opcp_adapter->set_device_identity(dev_id, dev_model);
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_bind();
    PRINTER_COMM_LOG(PrinterCommLogger::instance().log_event("bind", "bind",
                                                             {{"dev_ip", dev_ip},
                                                              {"dev_id", dev_id},
                                                              {"dev_model", dev_model},
                                                              {"sec_link", sec_link},
                                                              {"timezone", timezone},
                                                              {"improved", improved}});
                     update_fn = comm_wrap("bind", dev_id, update_fn));
    if (func && agent) {
        // dev_model was added in 02.08.01. Passing it to a plug-in that takes the 7-argument
        // form shifts every following argument, so the older generations get the older call.
        switch (plugin.network_abi()) {
        case NetworkAbi::Legacy:
        case NetworkAbi::V0203: {
            auto older_func = as_abi<func_bind_pre0208>(func);
            return PRINTER_COMM_RESULT(older_func(agent, dev_ip, dev_id, sec_link, timezone, improved, update_fn),
                                       comm_call("bind.result", {{"dev_id", dev_id}}, rc));
        }
        case NetworkAbi::Current:
            return PRINTER_COMM_RESULT(func(agent, dev_ip, dev_id, dev_model, sec_link, timezone, improved, update_fn),
                                       comm_call("bind.result", {{"dev_id", dev_id}}, rc));
        default:
            return -1;
        }
    }
    return -1;
}

int BBLPrinterAgent::unbind(std::string dev_id)
{
    if (m_opcp_adapter)
        m_opcp_adapter->end_connection(dev_id);
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->cloud.erase(dev_id);
            m_callback_ownership->access_code_requests.erase(dev_id);
            m_callback_ownership->access_codes.erase(dev_id);
            m_callback_ownership->cloud_status_tunnel.erase(dev_id);
            if (m_callback_ownership->selected_cloud == dev_id) {
                m_callback_ownership->selected_cloud.clear();
                m_callback_ownership->last_status_tunnel = false;
            }
            if (m_callback_ownership->lan_dev == dev_id) {
                m_callback_ownership->lan_active     = false;
                m_callback_ownership->lan_dev.clear();
                m_callback_ownership->lan_generation = 0;
                m_callback_ownership->lan_gate.reset();
            }
        }
        install_cloud_message_callback();
        install_local_message_callback();
        install_local_connect_callback();
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_unbind();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, dev_id), comm_call("unbind", {{"dev_id", dev_id}}, rc));
    }
    return -1;
}

int BBLPrinterAgent::request_bind_ticket(std::string* ticket)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_request_bind_ticket();
    if (func && agent) {
        return func(agent, ticket);
    }
    return -1;
}

int BBLPrinterAgent::get_hms_snapshot(std::string dev_id, std::string file_name, std::function<void(std::string, int)> callback)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_hms_snapshot();
    // dev_id/file_name are passed as lvalues to bind the plugin's std::string& params.
    // A null func (older plugin without this symbol) falls through to -1 so callers degrade gracefully.
    if (func && agent) {
        return func(agent, dev_id, file_name, callback);
    }
    return -1;
}

int BBLPrinterAgent::set_server_callback(OnServerErrFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_server_callback();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

// ============================================================================
// Machine Selection
// ============================================================================

std::string BBLPrinterAgent::get_user_selected_machine()
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_get_user_selected_machine();
    if (func && agent) {
        return func(agent);
    }
    return "";
}

int BBLPrinterAgent::set_user_selected_machine(std::string dev_id)
{
    if (m_opcp_adapter)
        m_opcp_adapter->select_machine(dev_id);
    if (m_callback_ownership) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            if (m_callback_ownership->selected_cloud != dev_id) {
                if (!m_callback_ownership->selected_cloud.empty()) {
                    m_callback_ownership->cloud.erase(m_callback_ownership->selected_cloud);
                    m_callback_ownership->access_codes.erase(m_callback_ownership->selected_cloud);
                    m_callback_ownership->cloud_status_tunnel.erase(m_callback_ownership->selected_cloud);
                }
                if (!dev_id.empty()) {
                    m_callback_ownership->cloud.erase(dev_id);
                    m_callback_ownership->access_codes.erase(dev_id);
                    m_callback_ownership->cloud_status_tunnel.erase(dev_id);
                }
                m_callback_ownership->selected_cloud = dev_id;
                m_callback_ownership->last_status_tunnel = false;
                changed = true;
            }
        }
        if (changed)
            install_cloud_message_callback();
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_user_selected_machine();
    if (func && agent) {
        return func(agent, dev_id);
    }
    return -1;
}

// ============================================================================
// Subscriptions
// ============================================================================

int BBLPrinterAgent::start_subscribe(std::string module)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_start_subscribe();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, module), comm_call("start_subscribe", {{"module", module}}, rc));
    }
    return -1;
}

int BBLPrinterAgent::stop_subscribe(std::string module)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_stop_subscribe();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, module), comm_call("stop_subscribe", {{"module", module}}, rc));
    }
    return -1;
}

int BBLPrinterAgent::add_subscribe(std::vector<std::string> dev_list)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_add_subscribe();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, dev_list), comm_call("add_subscribe", {{"count", dev_list.size()}, {"dev_list", dev_list}}, rc));
    }
    return -1;
}

int BBLPrinterAgent::del_subscribe(std::vector<std::string> dev_list)
{
    if (m_opcp_adapter)
        for (const std::string& dev_id : dev_list)
            m_opcp_adapter->end_connection_if_transport(dev_id, "cloud");
    if (m_callback_ownership) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            for (const std::string& dev_id : dev_list) {
                changed = m_callback_ownership->cloud.erase(dev_id) > 0 || changed;
                m_callback_ownership->access_code_requests.erase(dev_id);
                m_callback_ownership->access_codes.erase(dev_id);
                m_callback_ownership->cloud_status_tunnel.erase(dev_id);
                if (m_callback_ownership->selected_cloud == dev_id) {
                    m_callback_ownership->selected_cloud.clear();
                    m_callback_ownership->last_status_tunnel = false;
                }
            }
        }
        if (changed)
            install_cloud_message_callback();
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_del_subscribe();
    if (func && agent) {
        return PRINTER_COMM_RESULT(func(agent, dev_list), comm_call("del_subscribe", {{"count", dev_list.size()}, {"dev_list", dev_list}}, rc));
    }
    return -1;
}

// ============================================================================
// Agent Information
// ============================================================================
AgentInfo BBLPrinterAgent::get_agent_info_static()
{
    return AgentInfo{BBL_PRINTER_AGENT_ID, "Bambu Lab", "", "Bambu Lab printer agent"};
}

// ============================================================================
// Print Job Operations
// ============================================================================

namespace {

// Shared dispatcher for the start_* operations, whose params layout differs per generation.
// The per-generation typedefs are template arguments so a swapped pair fails to compile
// (each arm's converted params must match the casted signature). Each arm converts and calls
// in one step: as_legacy()/as_0203() move out of `params` and their prvalue result lands in
// the by-value ABI argument without another copy; the Current arm moves `params` outright.
template <typename LegacyFn, typename Fn0203, typename CurrentFn, typename... CallbackFns>
int dispatch_start(const BBLPrinterAgent& printer_agent, CurrentFn func, PrintParams& params, const CallbackFns&... callbacks)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    if (!func || !agent)
        return -1;
    if (const int rc = printer_agent.prepare_print_mapping(params); rc < 0)
        return rc;
    switch (plugin.network_abi()) {
    case NetworkAbi::Legacy:
        return as_abi<LegacyFn>(func)(agent, BBLNetworkPlugin::as_legacy(params), callbacks...);
    case NetworkAbi::V0203:
        return as_abi<Fn0203>(func)(agent, BBLNetworkPlugin::as_0203(params), callbacks...);
    case NetworkAbi::Current:
        return func(agent, std::move(params), callbacks...);
    default:
        return -1;
    }
}

} // namespace

int BBLPrinterAgent::start_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_print", params, update_fn, &wait_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_print_legacy, func_start_print_0203>(
                                   *this, BBLNetworkPlugin::instance().get_start_print(), params, update_fn, cancel_fn, wait_fn)),
                               comm_call("start_print.result", {{"dev_id", job_dev_id}}, rc));
}

int BBLPrinterAgent::start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_local_print_with_record", params, update_fn, &wait_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_local_print_with_record_legacy, func_start_local_print_with_record_0203>(
                                   *this, BBLNetworkPlugin::instance().get_start_local_print_with_record(), params, update_fn, cancel_fn, wait_fn)),
                               comm_call("start_local_print_with_record.result", {{"dev_id", job_dev_id}}, rc));
}

int BBLPrinterAgent::start_send_gcode_to_sdcard(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    // dispatch_start() moves out of `params`, so snapshot the diagnostic fields first;
    // logging them after the call would print empty strings.
    const bool        try_emmc_print = params.try_emmc_print;
    const std::string dev_ip         = params.dev_ip;
    const std::string dev_id         = params.dev_id;
    PRINTER_COMM_LOG(comm_print_job("start_send_gcode_to_sdcard", params, update_fn, &wait_fn));

    int result = dispatch_start<func_start_send_gcode_to_sdcard_legacy, func_start_send_gcode_to_sdcard_0203>(
        *this, BBLNetworkPlugin::instance().get_start_send_gcode_to_sdcard(), params, update_fn, cancel_fn, wait_fn);
    if (result != 0) {
        BOOST_LOG_TRIVIAL(error) << "start_send_gcode_to_sdcard failed: result=" << result
            << ", try_emmc_print=" << try_emmc_print
            << ", legacy_mode=" << BBLNetworkPlugin::instance().use_legacy_network()
            << ", dev_ip=" << dev_ip << ", dev_id=" << dev_id;
    }
    PRINTER_COMM_LOG(comm_call("start_send_gcode_to_sdcard.result", {{"dev_id", dev_id}}, result));
    return result;
}

int BBLPrinterAgent::start_local_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_local_print", params, update_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_local_print_legacy, func_start_local_print_0203>(
                                   *this, BBLNetworkPlugin::instance().get_start_local_print(), params, update_fn, cancel_fn)),
                               comm_call("start_local_print.result", {{"dev_id", job_dev_id}}, rc));
}

int BBLPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_sdcard_print", params, update_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_sdcard_print_legacy, func_start_sdcard_print_0203>(
                                   *this, BBLNetworkPlugin::instance().get_start_sdcard_print(), params, update_fn, cancel_fn)),
                               comm_call("start_sdcard_print.result", {{"dev_id", job_dev_id}}, rc));
}

// ============================================================================
// Callbacks
// ============================================================================

int BBLPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn)
{
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->ssdp_fn = fn;
        }
        return install_ssdp_wrapper(m_callback_ownership, m_opcp_adapter);
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_ssdp_msg_fn();
    if (func && agent)
        return func(agent, fn);
    return -1;
}

int BBLPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->connected_fn = fn;
        }
        return install_connected_wrapper(m_callback_ownership, m_opcp_adapter);
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_printer_connected_fn();
    if (func && agent)
        return func(agent, fn);
    return -1;
}

int BBLPrinterAgent::set_on_subscribe_failure_fn(GetSubscribeFailureFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_subscribe_failure_fn();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

int BBLPrinterAgent::set_on_message_fn(OnMessageFn fn)
{
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->cloud_fn = fn;
        }
        return install_cloud_message_wrapper(m_callback_ownership, m_opcp_adapter);
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_message_fn();
    if (func && agent)
        return func(agent, std::move(fn));
    return -1;
}

int BBLPrinterAgent::set_on_user_message_fn(OnMessageFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_user_message_fn();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

int BBLPrinterAgent::set_on_local_connect_fn(OnLocalConnectedFn fn)
{
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->local_connect_fn = fn;
        }
        return install_local_connect_wrapper(m_callback_ownership, m_opcp_adapter);
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_local_connect_fn();
    if (func && agent)
        return func(agent, std::move(fn));
    return -1;
}

int BBLPrinterAgent::set_on_local_message_fn(OnMessageFn fn)
{
    if (m_callback_ownership) {
        {
            std::lock_guard<std::mutex> lock(m_callback_ownership->mutex);
            m_callback_ownership->local_fn = fn;
        }
        return install_local_message_wrapper(m_callback_ownership, m_opcp_adapter);
    }
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_local_message_fn();
    if (func && agent)
        return func(agent, std::move(fn));
    return -1;
}

int BBLPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
    if (m_file_state)
        m_file_state->set_main_queue(fn);
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_queue_on_main_fn();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

// ============================================================================
// Filament Operations
// ============================================================================

FilamentSyncMode BBLPrinterAgent::get_filament_sync_mode() const
{
    // BBL uses MQTT subscription for real-time filament updates
    return FilamentSyncMode::subscription;
}

} // namespace Slic3r
