#include "BBLPrinterAgent.hpp"
#include "BBLNetworkPlugin.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "PrinterCommLogger.hpp"
#include "bambu_networking.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/DeviceCore/DevManager.h"
#include "slic3r/GUI/DeviceCore/DevUtil.h"

#include <algorithm>
#include <array>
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
using json = nlohmann::json;

#include <type_traits>
#include <unordered_map>
#include <memory>

namespace Slic3r { class ICloudServiceAgent; }

namespace Slic3r {

namespace {

// Bambu's own catalog ids for every filament this app ships, Bambu's own included, since Orca
// content-addresses those too. Keyed both ways so each of the four translation entry points
// below is a single lookup. Loaded once per process, on first use. A missing or malformed file
// logs once and leaves both maps empty, so every translation degrades to identity. Same shape
// as DevFilaBlacklist::load_filaments_blacklist_config.
struct BambuFilamentIdMap { std::unordered_map<std::string, std::string> to_bambu, to_orca; };

const BambuFilamentIdMap& bambu_filament_id_map()
{
    static const BambuFilamentIdMap map = [] {
        BambuFilamentIdMap m;
        const std::string path = resources_dir() + "/printers/bambu_filament_ids.json";
        try {
            boost::nowide::ifstream file(path);
            if (!file.is_open()) {
                BOOST_LOG_TRIVIAL(warning) << "Bambu filament id map not found, ids pass through untranslated: " << path;
                return m;
            }
            json doc;
            file >> doc;
            for (const auto& [orca_filament_id, row] : doc.at("filaments").items()) {
                const std::string bambu_id = row.at("bambu_id").get<std::string>();
                m.to_bambu.emplace(orca_filament_id, bambu_id);
                m.to_orca.emplace(bambu_id, orca_filament_id);
            }
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "Bambu filament id map unreadable, ids pass through untranslated: " << e.what();
            m = {};
        }
        return m;
    }();
    return map;
}

// Keys whose string value is a filament id. "cate" and "fila_id" are the H2C nozzle rack's: the
// auto nozzle mapping request and the rack status in the push message.
constexpr std::array<std::string_view, 5> filament_id_keys{"tray_info_idx", "filament_id", "filamentId", "cate", "fila_id"};

// Rewrites every string under a filament id key, at any depth, in place.
void rewrite_filament_ids(json& j, const std::unordered_map<std::string, std::string>& map)
{
    if (j.is_object()) {
        for (auto& [key, value] : j.items()) {
            if (value.is_string() && std::find(filament_id_keys.begin(), filament_id_keys.end(), key) != filament_id_keys.end()) {
                auto it = map.find(value.get_ref<const std::string&>());
                if (it != map.end())
                    value = it->second;
            } else
                rewrite_filament_ids(value, map);
        }
    } else if (j.is_array())
        for (auto& element : j)
            rewrite_filament_ids(element, map);
}

// Text that does not parse as JSON, or that mentions none of the id keys, comes back byte-identical.
std::string rewrite_filament_ids(std::string text, const std::unordered_map<std::string, std::string>& map)
{
    if (map.empty() || std::none_of(filament_id_keys.begin(), filament_id_keys.end(),
                                    [&text](std::string_view key) { return text.find(key) != std::string::npos; }))
        return text;                                        // nothing to map, skip the parse (moved, not copied)
    try {
        json j = json::parse(text);
        rewrite_filament_ids(j, map);
        return j.dump();
    } catch (const std::exception&) {
        return text;                                        // not JSON: forward as received
    }
}

// Legacy Bambu bitfields are decoded here into named additive fields under print.bambu_additive,
// leaving the original fields untouched for the legacy parser. MachineObject::parse_additional()
// reads the names and never decodes raw cfg/fun/fun2/aux/stat/flag3/xcam.cfg bitfields.
std::optional<std::string> nonempty_string_field(const json& object, const char* key)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string())
        return std::nullopt;
    const std::string& value = it->get_ref<const std::string&>();
    if (value.empty())
        return std::nullopt;
    return value;
}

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

std::optional<unsigned long long> parse_hex_bitfield_field(const json& object, const char* key, int max_bits)
{
    const auto text = nonempty_string_field(object, key);
    if (!text || !is_unsigned_hex(*text))
        return std::nullopt;
    std::size_t pos = 0;
    if (text->size() >= 2 && (*text)[0] == '0' && ((*text)[1] == 'x' || (*text)[1] == 'X'))
        pos = 2;
    unsigned long long value = 0;
    for (; pos < text->size(); ++pos) {
        const unsigned char c = static_cast<unsigned char>((*text)[pos]);
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c - 'A' + 10;
        if (value > (std::numeric_limits<unsigned long long>::max() >> 4))
            return std::nullopt;
        value = (value << 4) | static_cast<unsigned long long>(digit);
        if (max_bits < 64 && value >= (1ULL << max_bits))
            return std::nullopt;
    }
    return value;
}

std::optional<long long> bounded_integer_field(const json& object, const char* key, long long min_value, long long max_value)
{
    if (!object.is_object())
        return std::nullopt;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer())
        return std::nullopt;
    try {
        const long long value = it->get<long long>();
        if (value < min_value || value > max_value)
            return std::nullopt;
        return value;
    } catch (...) {
        return std::nullopt;
    }
}

int bit_value(unsigned long long value, int start, int count = 1)
{
    return static_cast<int>((value >> start) & ((1ULL << count) - 1ULL));
}

const char* sensitivity_name(int level)
{
    switch (level) {
    case 0: return "low";
    case 1: return "medium";
    case 2: return "high";
    default: return nullptr;
    }
}

void set_sensitivity_or_invalidate(json& additive, const char* key, int level)
{
    if (const char* name = sensitivity_name(level))
        additive[key] = name;
    else
        additive[key] = nullptr;
}

void add_bambu_additive_fields(json& j)
{
    if (!j.is_object())
        return;
    const auto print_it = j.find("print");
    if (print_it == j.end() || !print_it->is_object())
        return;
    json& print = *print_it;
    json additive = json::object();

    // Named validity indicators merge through reconstruction like the legacy check_enable_np keys.
    if (print.contains("cfg"))
        additive["has_cfg"] = true;
    if (print.contains("fun"))
        additive["has_fun"] = true;
    if (print.contains("aux"))
        additive["has_aux"] = true;
    if (print.contains("stat"))
        additive["has_stat"] = true;

    const long long int_max = std::numeric_limits<int>::max();
    if (const auto cfg_bits = parse_hex_bitfield_field(print, "cfg", 64); cfg_bits) {
        additive["installed_upgrade_kit"] = bit_value(*cfg_bits, 25) != 0;
        additive["xcam_save_remote_print_file_to_storage"] = bit_value(*cfg_bits, 19) != 0;
        const int door_open_check = bit_value(*cfg_bits, 20, 2);
        if (door_open_check >= 0 && door_open_check <= 2)
            additive["xcam_door_open_check"] = door_open_check;
        const int idle_heating = bit_value(*cfg_bits, 32, 2);
        if (idle_heating >= 0 && idle_heating <= 2)
            additive["idle_heating_protect_detection"] = idle_heating;
        const int smart_blob = bit_value(*cfg_bits, 43, 2);
        if (smart_blob >= 0 && smart_blob <= 2)
            additive["smart_nozzle_blob_detection"] = smart_blob;
    }

    if (const auto fun_bits = parse_hex_bitfield_field(print, "fun", 64); fun_bits) {
        additive["is_support_spaghetti_detection"] = bit_value(*fun_bits, 42) != 0;
        additive["is_support_purgechutepileup_detection"] = bit_value(*fun_bits, 43) != 0;
        additive["is_support_nozzleclumping_detection"] = bit_value(*fun_bits, 44) != 0;
        additive["is_support_airprinting_detection"] = bit_value(*fun_bits, 45) != 0;
        additive["is_support_idelheadingprotect_detection"] = bit_value(*fun_bits, 62) != 0;
        additive["is_support_upgrade_kit"] = bit_value(*fun_bits, 14) != 0;
        additive["is_220V_voltage"] = bit_value(*fun_bits, 2) != 0;
        additive["is_support_internal_timelapse"] = bit_value(*fun_bits, 28) != 0;
        additive["is_support_new_auto_cali_method"] = bit_value(*fun_bits, 40) != 0;
        additive["is_support_ext_change_assist"] = bit_value(*fun_bits, 48) != 0;
        additive["support_mqtt_homing"] = bit_value(*fun_bits, 32) != 0;
        additive["is_support_brtc"] = bit_value(*fun_bits, 31) != 0;
        additive["support_mqtt_axis_control"] = bit_value(*fun_bits, 38) != 0;
        additive["support_mqtt_bet_ctrl"] = bit_value(*fun_bits, 39) != 0;
        additive["is_support_partskip"] = bit_value(*fun_bits, 49) != 0;
    }

    if (const auto fun2 = nonempty_string_field(print, "fun2"); fun2 && is_unsigned_hex(*fun2)) {
        additive["is_support_print_with_emmc"] = DevUtil::get_flag_bits_no_border(*fun2, 0) == 1;
        additive["is_support_pa_mode"] = DevUtil::get_flag_bits_no_border(*fun2, 3) == 1;
        additive["firmware_support_print_tpu_left"] = DevUtil::get_flag_bits_no_border(*fun2, 7) == 1;
        additive["is_support_check_track_switch_match_slice_printer"] = DevUtil::get_flag_bits_no_border(*fun2, 19) == 1;
        additive["is_support_filament_manual_multi_color"] = DevUtil::get_flag_bits_no_border(*fun2, 23) == 1;
    }

    if (const auto aux_bits = parse_hex_bitfield_field(print, "aux", 64); aux_bits) {
        additive["has_timelapse_kit"] = bit_value(*aux_bits, 26, 1) == 1;
    }

    if (const auto stat_bits = parse_hex_bitfield_field(print, "stat", 64); stat_bits) {
        additive["camera_recording"] = bit_value(*stat_bits, 7) != 0;
        additive["lamp_close_recheck"] = bit_value(*stat_bits, 36, 1) == 1;
    }

    if (const auto flag3 = bounded_integer_field(print, "flag3", 0, int_max); flag3) {
        const auto bits = static_cast<unsigned long long>(*flag3);
        additive["is_support_ext_change_assist_old"] = bit_value(bits, 16) != 0;
        additive["is_support_filament_32_colors"] = bit_value(bits, 17) != 0;
    }

    bool xcam_invalidated = false;
    if (const auto xcam_it = print.find("xcam"); xcam_it != print.end()) {
        if (!xcam_it->is_object()) {
            xcam_invalidated = true;
        } else if (xcam_it->contains("cfg")) {
            if (const auto xcam_cfg = bounded_integer_field(*xcam_it, "cfg", 0, int_max); xcam_cfg) {
                const auto bits = static_cast<unsigned long long>(*xcam_cfg);
                additive["xcam_cfg_valid"] = true;
                additive["xcam_spaghetti_detection"] = bit_value(bits, 7) != 0;
                set_sensitivity_or_invalidate(additive, "xcam_spaghetti_detection_sensitivity", bit_value(bits, 8, 2));
                additive["xcam_purgechutepileup_detection"] = bit_value(bits, 10) != 0;
                set_sensitivity_or_invalidate(additive, "xcam_purgechutepileup_detection_sensitivity", bit_value(bits, 11, 2));
                additive["xcam_nozzleclumping_detection"] = bit_value(bits, 13) != 0;
                set_sensitivity_or_invalidate(additive, "xcam_nozzleclumping_detection_sensitivity", bit_value(bits, 14, 2));
                additive["xcam_airprinting_detection"] = bit_value(bits, 16) != 0;
                set_sensitivity_or_invalidate(additive, "xcam_airprinting_detection_sensitivity", bit_value(bits, 17, 2));
            } else {
                xcam_invalidated = true;
            }
        }
    }
    if (xcam_invalidated) {
        additive["xcam_cfg_valid"] = false;
        additive["xcam_spaghetti_detection"] = false;
        additive["xcam_spaghetti_detection_sensitivity"] = nullptr;
        additive["xcam_purgechutepileup_detection"] = false;
        additive["xcam_purgechutepileup_detection_sensitivity"] = nullptr;
        additive["xcam_nozzleclumping_detection"] = false;
        additive["xcam_nozzleclumping_detection_sensitivity"] = nullptr;
        additive["xcam_airprinting_detection"] = false;
        additive["xcam_airprinting_detection_sensitivity"] = nullptr;
    }

    if (!additive.empty())
        print["bambu_additive"] = std::move(additive);
}

// Wraps an inbound message callback so every Bambu id it delivers arrives already translated.
// A null fn is a deregistration (see GUI_App.cpp's shutdown phase 1 and NetworkAgent::apply_printer_callbacks
// clearing callbacks with {}), and must stay null rather than become a live wrapper around an empty target.
OnMessageFn to_orca_messages(OnMessageFn fn)
{
    if (!fn)
        return fn;
    return [fn = std::move(fn)](std::string dev_id, std::string msg) { fn(std::move(dev_id), BBLPrinterAgent::to_orca_payload(std::move(msg))); };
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
    const auto& map = bambu_filament_id_map().to_bambu;
    auto it = map.find(orca_filament_id);
    return it != map.end() ? it->second : orca_filament_id;
}

std::string BBLPrinterAgent::to_orca_payload(std::string json_text)
{
    const auto& map = bambu_filament_id_map().to_orca;
    const bool has_filament_id_key = !map.empty() &&
        std::any_of(filament_id_keys.begin(), filament_id_keys.end(),
                    [&json_text](std::string_view key) { return json_text.find(key) != std::string::npos; });
    static constexpr std::array<std::string_view, 7> additive_source_keys{
        "\"cfg\"", "\"fun\"", "\"fun2\"", "\"aux\"", "\"stat\"", "\"flag3\"", "\"xcam\""};
    const bool has_additive_source = std::any_of(
        additive_source_keys.begin(), additive_source_keys.end(),
        [&json_text](std::string_view key) { return json_text.find(key) != std::string::npos; });
    if (!has_filament_id_key && !has_additive_source)
        return json_text;
    try {
        json j = json::parse(json_text);
        if (has_filament_id_key)
            rewrite_filament_ids(j, map);
        if (has_additive_source)
            add_bambu_additive_fields(j);
        return j.dump();
    } catch (const std::exception&) {
        return json_text;                                   // not JSON: forward as received
    }
}

std::string BBLPrinterAgent::from_orca_payload(std::string json_text)
{
    return rewrite_filament_ids(std::move(json_text), bambu_filament_id_map().to_bambu);
}

BBLPrinterAgent::BBLPrinterAgent() : m_error_lookup(std::make_unique<BblErrorLookupState>()) {}

BBLPrinterAgent::~BBLPrinterAgent() = default;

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
    (void) cloud;
    // BBL DLL manages tokens internally, so this is just for interface compliance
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
        // i3-arch printers move the bed for Y/Z, so the on-screen direction is
        // reversed -- same negation the g-code fallback below applies.
        if (!is_core_xy && (axis == "Y" || axis == "Z")) {
            dir = -dir;
        }

        j["print"]["command"] = "xyz_ctrl";
        j["print"]["axis"] = axis;
        j["print"]["dir"] = dir;
        j["print"]["mode"] = (std::abs(input_val) >= 10) ? 1 : 0;
        return publish(dev_id, j, lan_mode);
    }

    double value = input_val;
    if (!is_core_xy && (axis == "Y" || axis == "Z")) {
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

int BBLPrinterAgent::publish(const std::string& dev_id, const nlohmann::json& j, bool lan_mode)
{
    const int rtn = lan_mode ? send_message_to_printer(dev_id, j.dump(), 0, 0) : send_message(dev_id, j.dump(), 0, 0);
    if (rtn == 0) {
        BOOST_LOG_TRIVIAL(info) << "publish_json: " << j.dump() << " code: " << rtn;
    } else {
        BOOST_LOG_TRIVIAL(error) << "publish_json: " << j.dump() << " code: " << rtn;
    }
    return rtn;
}

int BBLPrinterAgent::send_message(std::string dev_id, std::string json_str, int qos, int flag)
{
    json_str = from_orca_payload(std::move(json_str));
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
    json_str = from_orca_payload(std::move(json_str));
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
        return PRINTER_COMM_RESULT(func(agent, dev_ip, sec_link, detect),
                                   comm_call("bind_detect",
                                             {{"dev_ip", dev_ip},
                                              {"sec_link", sec_link},
                                              {"dev_id", detect.dev_id},
                                              {"dev_name", detect.dev_name},
                                              {"connect_type", detect.connect_type},
                                              {"bind_state", detect.bind_state},
                                              {"version", detect.version}},
                                             rc));
    }
    return -1;
}

int BBLPrinterAgent::bind(std::string dev_ip, std::string dev_id, std::string dev_model, std::string sec_link, std::string timezone, bool improved, OnUpdateStatusFn update_fn)
{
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
int dispatch_start(CurrentFn func, PrintParams& params, const CallbackFns&... callbacks)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    if (!func || !agent)
        return -1;
    params.ams_mapping_info = BBLPrinterAgent::from_orca_payload(std::move(params.ams_mapping_info));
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
                                   BBLNetworkPlugin::instance().get_start_print(), params, update_fn, cancel_fn, wait_fn)),
                               comm_call("start_print.result", {{"dev_id", job_dev_id}}, rc));
}

int BBLPrinterAgent::start_local_print_with_record(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn, OnWaitFn wait_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_local_print_with_record", params, update_fn, &wait_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_local_print_with_record_legacy, func_start_local_print_with_record_0203>(
                                   BBLNetworkPlugin::instance().get_start_local_print_with_record(), params, update_fn, cancel_fn, wait_fn)),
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
        BBLNetworkPlugin::instance().get_start_send_gcode_to_sdcard(), params, update_fn, cancel_fn, wait_fn);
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
                                   BBLNetworkPlugin::instance().get_start_local_print(), params, update_fn, cancel_fn)),
                               comm_call("start_local_print.result", {{"dev_id", job_dev_id}}, rc));
}

int BBLPrinterAgent::start_sdcard_print(PrintParams params, OnUpdateStatusFn update_fn, WasCancelledFn cancel_fn)
{
    PRINTER_COMM_LOG(const std::string job_dev_id = comm_print_job("start_sdcard_print", params, update_fn));
    return PRINTER_COMM_RESULT((dispatch_start<func_start_sdcard_print_legacy, func_start_sdcard_print_0203>(
                                   BBLNetworkPlugin::instance().get_start_sdcard_print(), params, update_fn, cancel_fn)),
                               comm_call("start_sdcard_print.result", {{"dev_id", job_dev_id}}, rc));
}

// ============================================================================
// Callbacks
// ============================================================================

int BBLPrinterAgent::set_on_ssdp_msg_fn(OnMsgArrivedFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_ssdp_msg_fn();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

int BBLPrinterAgent::set_on_printer_connected_fn(OnPrinterConnectedFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_printer_connected_fn();
    if (func && agent) {
        return func(agent, fn);
    }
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
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_message_fn();
    if (func && agent) {
        return func(agent, to_orca_messages(std::move(fn)));
    }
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
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_local_connect_fn();
    if (func && agent) {
        return func(agent, fn);
    }
    return -1;
}

int BBLPrinterAgent::set_on_local_message_fn(OnMessageFn fn)
{
    auto& plugin = BBLNetworkPlugin::instance();
    auto agent = plugin.get_agent();
    auto func = plugin.get_set_on_local_message_fn();
    if (func && agent) {
        return func(agent, to_orca_messages(std::move(fn)));
    }
    return -1;
}

int BBLPrinterAgent::set_queue_on_main_fn(QueueOnMainFn fn)
{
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
