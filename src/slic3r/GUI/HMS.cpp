#include "HMS.hpp"

#include "DeviceCore/DevConfigUtil.h"
#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/DevFilaSystem.h"
#include "DeviceCore/DevManager.h"
#include "DeviceManager.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "IPrinterAgent.hpp"
#include "OPCPErrorCatalog.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "slic3r/Utils/NetworkAgentFactory.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/convert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <wx/app.h>
#include <wx/image.h>
#include <wx/string.h>

namespace fs = boost::filesystem;

namespace Slic3r {
namespace GUI {

namespace {

// The device's owning agent, never the selected global agent, decides whether its
// diagnostic sources may use the network. Stealth mode is the global stop; a missing
// agent fails closed because no agent can vouch for remote sources. Local catalogues
// and bundled images stay available either way.
static bool device_diagnostic_network_allowed(const std::string& dev_id, const std::string& printer_agent_id)
{
    Slic3r::AppConfig* config = Slic3r::GUI::wxGetApp().app_config;
    if (!config)
        return false;
    const std::shared_ptr<IPrinterAgent> agent = NetworkAgentFactory::find_cached_printer_agent(printer_agent_id);
    return HMSQuery::diagnostic_network_allowed(*config, agent.get(), dev_id);
}

// UTF-8 path helpers matching the project's other filesystem boundaries. On
// Windows, boost::filesystem::path stores native wide characters, so never pass a
// UTF-8 byte string to path::string() or construct a path from it directly.
fs::path path_from_utf8(const std::string& utf8)
{
#ifdef _WIN32
    return fs::path(boost::nowide::widen(utf8));
#else
    return fs::path(utf8);
#endif
}

// resources_dir() is set from boost::filesystem::path::string() in OrcaSlicer.cpp,
// i.e. the native narrow code page on Windows, not UTF-8. Construct the native path
// directly; path_to_utf8() converts it back to UTF-8 for nowide streams and display.
fs::path path_from_native(const std::string& native)
{
    return fs::path(native);
}

std::string path_to_utf8(const fs::path& path)
{
#ifdef _WIN32
    return boost::nowide::narrow(path.wstring());
#else
    return path.string();
#endif
}

std::string trim_ascii(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

bool has_uri_scheme(const std::string& value)
{
    const std::size_t colon = value.find(':');
    if (colon == std::string::npos || colon == 0)
        return false;
    // A Windows drive path (C:\ or C:/) is local, not a URI.
    if (colon == 1 && value.size() >= 3 && (value[2] == '\\' || value[2] == '/'))
        return false;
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

std::string ascii_scheme(const std::string& value)
{
    const std::size_t colon = value.find(':');
    if (colon == std::string::npos)
        return {};
    std::string scheme = value.substr(0, colon);
    for (char& c : scheme) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return scheme;
}

std::string error_code_text(uint32_t code)
{
    char buffer[9];
    std::snprintf(buffer, sizeof(buffer), "%08X", static_cast<unsigned>(code));
    return std::string(buffer);
}

bool is_hex_digit(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool is_hex_key(const std::string& text, std::size_t width)
{
    if (text.size() != width)
        return false;
    for (const char c : text) {
        if (!is_hex_digit(c))
            return false;
    }
    return true;
}

std::optional<uint32_t> parse_hex_code(const std::string& text, std::size_t width)
{
    if (!is_hex_key(text, width))
        return std::nullopt;
    try {
        return static_cast<uint32_t>(std::stoul(text, nullptr, 16));
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::pair<uint32_t, uint32_t>> parse_hms_key(const std::string& raw_code)
{
    if (!is_hex_key(raw_code, 16))
        return std::nullopt;
    try {
        return std::make_pair(static_cast<uint32_t>(std::stoul(raw_code.substr(0, 8), nullptr, 16)),
                              static_cast<uint32_t>(std::stoul(raw_code.substr(8, 8), nullptr, 16)));
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::string> catalogue_message(const OPCP::ErrorCatalog& catalogue, PrinterErrorKind kind,
                                             const std::string& code, const std::string& raw_code)
{
    if (kind == PrinterErrorKind::dialog) {
        if (auto value = parse_hex_code(code, 8))
            return catalogue.dialog_message(*value);
        return std::nullopt;
    }

    if (!raw_code.empty()) {
        if (auto key = parse_hms_key(raw_code))
            return catalogue.hms_message(key->first, key->second);
        return std::nullopt;
    }
    if (auto key = parse_hms_key(code))
        return catalogue.hms_message(key->first, key->second);
    return std::nullopt;
}

// The OPCP catalogue revision the bundled Orca fallback mirrors. A writable Orca
// cache copied from another revision is ignored so the current bundled catalogue
// still answers, without deleting the cached file.
constexpr const char* ORCA_ERROR_CATALOGUE_REVISION = "d6873575a4cfcdaad868559f8b3951ed9fa06847";

MachineObject* error_lookup_machine(const ErrorLookupContext& context)
{
    if (wxTheApp == nullptr || context.dev_id.empty())
        return nullptr;
    auto* app = dynamic_cast<GUI_App*>(wxTheApp);
    if (!app)
        return nullptr;
    DeviceManager* devices = app->getDeviceManager();
    return devices ? devices->get_my_machine(context.dev_id) : nullptr;
}

std::string box_display_name(MachineObject* machine, std::uint32_t ams_id)
{
    // Spool holders use the Device tab's names: "Ext", or "Ext T<n>" for a tool of a
    // multi-tool printer. A holder whose tool is known from its id keeps that tool even
    // when the topology has not been seen.
    if (ams_id >= 241u && ams_id <= 255u) {
        const std::uint32_t tool = 255u - ams_id;
        const int tools = machine && machine->GetExtderSystem() ? machine->GetExtderSystem()->GetTotalExtderCount() : 0;
        if (tools > 1 || tool > 0u)
            return "Ext T" + std::to_string(tool);
        return "Ext";
    }
    if (ams_id <= 239u) {
        if (machine && machine->GetFilaSystem()) {
            const wxString unit = machine->GetFilaSystem()->GetUnitLabelByPosition(static_cast<int>(ams_id));
            if (!unit.empty())
                return unit.utf8_string();
        }
        // No topology names this unit: keep an explicit id rather than a placeholder.
        return "Box " + std::to_string(ams_id);
    }
    return "AMS " + std::to_string(ams_id);
}

std::string expand_error_placeholders(std::string message, MachineObject* machine, std::uint32_t ams_id, std::uint32_t slot_id)
{
    const auto replace_all = [](std::string& text, const std::string& token, const std::string& value) {
        for (std::size_t pos = 0; (pos = text.find(token, pos)) != std::string::npos; pos += value.size())
            text.replace(pos, token.size(), value);
    };
    if (message.find("{box}") != std::string::npos)
        replace_all(message, "{box}", box_display_name(machine, ams_id));
    if (message.find("{slot}") != std::string::npos)
        replace_all(message, "{slot}", std::to_string(slot_id + 1u));
    return message;
}

// Orca/OPCP fallback lookup: exact key first, then the catalogue's box/slot
// templates. The mask clears only identity bytes whose placeholder the matching
// entry actually uses, and identity zero is still expanded.
std::optional<std::string> orca_catalogue_message(const ErrorLookupContext& context, const OPCP::ErrorCatalog& catalogue,
                                                  PrinterErrorKind kind, const std::string& code, const std::string& raw_code)
{
    MachineObject* machine = error_lookup_machine(context);
    if (kind == PrinterErrorKind::dialog) {
        const auto value = parse_hex_code(code, 8);
        if (!value)
            return std::nullopt;
        const std::uint32_t unit = (*value >> 16) & 0xFFu;
        if (auto message = catalogue.dialog_message(*value))
            return expand_error_placeholders(std::move(*message), machine, unit, 0);
        if (unit == 0)
            return std::nullopt;
        if (auto message = catalogue.dialog_message(*value & 0xFF00FFFFu)) {
            if (message->find("{box}") != std::string::npos)
                return expand_error_placeholders(std::move(*message), machine, unit, 0);
        }
        return std::nullopt;
    }

    const std::optional<std::pair<std::uint32_t, std::uint32_t>> key =
        !raw_code.empty() ? parse_hms_key(raw_code) : parse_hms_key(code);
    if (!key)
        return std::nullopt;
    const std::uint32_t attr = key->first;
    const std::uint32_t error_code = key->second;
    const std::uint32_t unit = (attr >> 16) & 0xFFu;
    const std::uint32_t slot = attr & 0xFFu;
    if (auto message = catalogue.hms_message(attr, error_code))
        return expand_error_placeholders(std::move(*message), machine, unit, slot);

    struct Candidate
    {
        std::uint32_t attr;
        bool          masked_unit;
        bool          masked_slot;
    };
    std::vector<Candidate> candidates;
    if (unit != 0)
        candidates.push_back({attr & 0xFF00FFFFu, true, false});
    if (slot != 0)
        candidates.push_back({attr & 0xFFFFFF00u, false, true});
    if (unit != 0 && slot != 0)
        candidates.push_back({attr & 0xFF00FF00u, true, true});
    for (const Candidate& candidate : candidates) {
        auto message = catalogue.hms_message(candidate.attr, error_code);
        if (!message)
            continue;
        if (candidate.masked_unit && message->find("{box}") == std::string::npos)
            continue;
        if (candidate.masked_slot && message->find("{slot}") == std::string::npos)
            continue;
        return expand_error_placeholders(std::move(*message), machine, unit, slot);
    }
    return std::nullopt;
}

// Future Orca cloud catalogues can refresh resources/hms/orca here. No network work is
// done today; the folder is a static bundled fallback.
void initialize_orca_error_catalogue(const ErrorLookupContext& /*context*/)
{
}

} // namespace

bool is_http_url(const std::string& value)
{
    const std::string text = trim_ascii(value);
    if (!has_uri_scheme(text))
        return false;
    const std::string scheme = ascii_scheme(text);
    return scheme == "http" || scheme == "https";
}

bool is_remote_or_network_path(const std::string& value)
{
    const std::string text = trim_ascii(value);
    if (text.empty())
        return false;

    // Any leading separator pair is a network path on at least one platform:
    // //server/share, \\server\share, and the mixed /\server and \/server forms.
    if (text.size() >= 2 && (text[0] == '/' || text[0] == '\\') && (text[1] == '/' || text[1] == '\\'))
        return true;
    // Windows device namespace (\\?\, \\.\) is never a normal shipped image path.
    if (text.rfind("\\\\?\\", 0) == 0 || text.rfind("\\\\.\\", 0) == 0)
        return true;
    // Any URI scheme, including HTTP(S), file, ftp, smb or an uppercase variant.
    return has_uri_scheme(text);
}

std::string HMSQuery::hms_language_code()
{
    AppConfig* config = wxGetApp().app_config;
    if (!config)
        return "en";
    std::string lang_code = wxGetApp().app_config->get_language_code();
    if (lang_code.empty())
        return "en";
    return lang_code;
}

std::string HMSQuery::build_query_params(std::string& lang)
{
    const std::string lang_code = HMSQuery::hms_language_code();
    lang = lang_code;
    return (boost::format("lang=%1%") % lang_code).str();
}

std::string HMSQuery::vendor_folder_name(const std::string& vendor_id)
{
    if (vendor_id.empty())
        return {};

    std::string folder;
    folder.reserve(vendor_id.size());
    for (const unsigned char c : vendor_id) {
        if (c < 0x20 || c == 0x7f)
            return {};
        if (c >= 'A' && c <= 'Z')
            folder.push_back(static_cast<char>(c - 'A' + 'a'));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' || c == '-' ||
                 c >= 0x80)
            folder.push_back(static_cast<char>(c));
        else
            return {}; // separators, drive/stream markers, and Windows-invalid characters
    }

    // A single safe path component: no "." / "..", no leading/trailing space, no
    // trailing dot, and no Windows device name.
    if (folder == "." || folder == ".." || folder.front() == ' ' || folder.back() == ' ' || folder.back() == '.')
        return {};

    const std::size_t dot = folder.find('.');
    const std::string base = folder.substr(0, dot);
    static const char* const reserved[] = {"con", "prn", "aux", "nul", "clock$",
                                           "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
                                           "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    for (const char* name : reserved) {
        if (base == name)
            return {};
    }
    return folder;
}

bool HMSQuery::diagnostic_network_allowed(AppConfig& config, const IPrinterAgent* owning_agent,
                                          const std::string& dev_id)
{
    if (config.get_stealth_mode())
        return false;
    return owning_agent && owning_agent->allows_diagnostic_network(dev_id);
}

ErrorLookupContext HMSQuery::context_for(const MachineObject* obj)
{
    ErrorLookupContext context;
    if (!obj)
        return context;
    context.dev_id                = obj->get_dev_id();
    context.model_id              = obj->printer_type;
    context.printer_agent_id      = obj->printer_agent_id;
    context.locale                = HMSQuery::hms_language_code();
    context.has_advertised_model  = obj->has_advertised_printer_model();
    context.allow_network         = device_diagnostic_network_allowed(context.dev_id, context.printer_agent_id);
    return context;
}

ErrorLookupContext HMSQuery::context_for(const std::string& dev_id, const std::string& printer_agent_id)
{
    ErrorLookupContext context;
    context.dev_id           = dev_id;
    context.printer_agent_id = printer_agent_id;
    context.locale           = HMSQuery::hms_language_code();
    context.allow_network    = device_diagnostic_network_allowed(dev_id, printer_agent_id);
    return context;
}

std::shared_ptr<const OPCP::ErrorCatalog> HMSQuery::load_error_catalogue(const std::string& folder,
                                                                         const std::string& locale)
{
    const std::string key = folder + "|" + locale;
    std::lock_guard<std::mutex> lock(m_error_catalogue_mutex);
    const auto it = m_error_catalogues.find(key);
    if (it != m_error_catalogues.end())
        return it->second;

    auto catalog = load_error_catalogue_file(folder, locale);
    if (catalog)
        m_error_catalogues.emplace(key, catalog);
    return catalog;
}

std::shared_ptr<const OPCP::ErrorCatalog> HMSQuery::load_error_catalogue_file(const std::string& folder,
                                                                              const std::string& locale)
{
    if (folder.empty())
        return nullptr;

    std::vector<std::string> locales{locale};
    if (locale != "en")
        locales.emplace_back("en");

    struct Root
    {
        fs::path path;
        bool     writable;
    };
    std::vector<Root> roots;
    if (!data_dir().empty())
        roots.push_back({path_from_utf8(data_dir()) / "hms" / path_from_utf8(folder), true});
    if (!resources_dir().empty())
        roots.push_back({path_from_native(resources_dir()) / "hms" / path_from_utf8(folder), false});

    for (const std::string& language : locales) {
        // Same locale: writable user data before bundled resources. Only after the
        // requested locale is exhausted in both roots do we try English.
        for (const Root& root : roots) {
            const std::string file_name = (boost::format("opcp_errors_%1%.json") % language).str();
            const fs::path path = root.path / path_from_utf8(file_name);
            if (!fs::exists(path))
                continue;
            std::string error;
            auto catalog = OPCP::ErrorCatalog::load(path_to_utf8(path), &error);
            if (!catalog) {
                BOOST_LOG_TRIVIAL(warning) << "HMS: ignoring invalid error catalogue " << path << ": " << error;
                continue;
            }
            // A writable Orca cache from another source revision is ignored so the
            // current bundled catalogue answers; the user's file is left untouched.
            if (root.writable && folder == "orca" && catalog->source().revision != ORCA_ERROR_CATALOGUE_REVISION) {
                BOOST_LOG_TRIVIAL(warning) << "HMS: ignoring Orca error catalogue " << path << " with source revision \""
                                           << catalog->source().revision << "\"";
                continue;
            }
            return std::make_shared<const OPCP::ErrorCatalog>(std::move(*catalog));
        }
    }
    return nullptr;
}

PrinterErrorInfo HMSQuery::lookup_error(const ErrorLookupContext& context, PrinterErrorKind kind,
                                        const std::string& code, const std::string& raw_code)
{
    PrinterErrorInfo result;
    const bool       opcp_agent = context.printer_agent_id == ORCA_PRINTER_AGENT_ID;

    // (1) The device's owning agent, never the selected global agent.
    if (auto agent = NetworkAgentFactory::find_cached_printer_agent(context.printer_agent_id)) {
        try {
            agent->initialize_error_lookup(context.dev_id, context.model_id, context.locale, context.allow_network);
        } catch (const std::exception& exception) {
            BOOST_LOG_TRIVIAL(warning) << "HMS: printer agent error initialization failed: " << exception.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "HMS: printer agent error initialization failed";
        }

        PrinterErrorQuery query;
        query.dev_id   = context.dev_id;
        query.model_id = context.model_id;
        query.locale   = context.locale;
        query.kind          = kind;
        query.code          = code;
        query.raw_code      = raw_code;
        query.allow_network = context.allow_network;
        try {
            if (auto info = agent->lookup_error(query))
                result = std::move(*info);
        } catch (const std::exception& exception) {
            BOOST_LOG_TRIVIAL(warning) << "HMS: printer agent error lookup failed: " << exception.what();
        } catch (...) {
            BOOST_LOG_TRIVIAL(warning) << "HMS: printer agent error lookup failed";
        }
    }

    // Never expose a remote image or help link when policy forbids networking. Local
    // images from the agent or bundled resources stay available.
    if (result.image.has_value() && is_remote_or_network_path(*result.image)) {
        // HTTP(S) images are usable only when networking is permitted. UNC, device
        // namespace and non-HTTP schemes are never handed to the UI.
        if (!context.allow_network || !is_http_url(*result.image))
            result.image.reset();
    }
    if (!context.allow_network) {
        // Wiki links are always external help; suppress them when networking is off.
        result.wiki_url.reset();
    }

    // A present message, including an empty one, is final: some vendor catalogues use
    // empty intros deliberately and must not fall through to another catalogue.
    if (result.message.has_value())
        return result;

    // (2) The vendor folder selected by the advertised model's preset vendor.
    if (context.has_advertised_model && !context.model_id.empty()) {
        const std::string vendor_id = DevPrinterConfigUtil::resolve_printer_vendor_id(context.model_id);
        const std::string folder    = vendor_folder_name(vendor_id);
        if (!folder.empty()) {
            if (auto catalogue = load_error_catalogue(folder, context.locale)) {
                auto message = opcp_agent && folder == "orca" ? orca_catalogue_message(context, *catalogue, kind, code, raw_code)
                                                              : catalogue_message(*catalogue, kind, code, raw_code);
                if (message) {
                    result.message = std::move(*message);
                    return result;
                }
            }
        }
    }

    // (3) Orca fallback. Only the OPCP agent interprets OPCP box/slot templates;
    // other agents keep exact-key fallback lookup.
    initialize_orca_error_catalogue(context);
    if (auto catalogue = load_error_catalogue("orca", context.locale)) {
        auto message = opcp_agent ? orca_catalogue_message(context, *catalogue, kind, code, raw_code)
                                  : catalogue_message(*catalogue, kind, code, raw_code);
        if (message)
            result.message = std::move(*message);
    }

    return result;
}

wxString HMSQuery::query_hms_msg(const ErrorLookupContext& context, const std::string& normalized_code,
                                 const std::string& raw_code)
{
    const PrinterErrorInfo info = lookup_error(context, PrinterErrorKind::hms, normalized_code, raw_code);
    if (!info.message.has_value() || info.message->empty())
        return wxEmptyString;
    return wxString::FromUTF8(*info.message);
}

wxString HMSQuery::query_hms_msg(const MachineObject* obj, const std::string& normalized_code,
                                 const std::string& raw_code)
{
    return query_hms_msg(context_for(obj), normalized_code, raw_code);
}

bool HMSQuery::is_internal_error(const MachineObject* obj, uint32_t print_error)
{
    const ErrorLookupContext context = context_for(obj);
    return lookup_error(context, PrinterErrorKind::dialog, error_code_text(print_error), error_code_text(print_error))
        .internal;
}

wxString HMSQuery::query_print_error_msg(const MachineObject* obj, uint32_t print_error)
{
    const ErrorLookupContext context = context_for(obj);
    const PrinterErrorInfo info =
        lookup_error(context, PrinterErrorKind::dialog, error_code_text(print_error), error_code_text(print_error));
    if (!info.message.has_value() || info.message->empty())
        return wxEmptyString;
    return wxString::FromUTF8(*info.message);
}

wxString HMSQuery::query_print_error_msg(const std::string& dev_id, const std::string& printer_agent_id, int print_error)
{
    const ErrorLookupContext context = context_for(dev_id, printer_agent_id);
    const std::string code = error_code_text(static_cast<uint32_t>(print_error));
    const PrinterErrorInfo info = lookup_error(context, PrinterErrorKind::dialog, code, code);
    if (!info.message.has_value() || info.message->empty())
        return wxEmptyString;
    return wxString::FromUTF8(*info.message);
}

wxString HMSQuery::query_print_image_action(const MachineObject* obj, uint32_t print_error,
                                            std::vector<int>& button_action)
{
    const ErrorLookupContext context = context_for(obj);
    const std::string code = error_code_text(print_error);
    const PrinterErrorInfo info = lookup_error(context, PrinterErrorKind::dialog, code, code);

    if (info.buttons.has_value())
        button_action = *info.buttons;
    if (!info.image.has_value())
        return wxEmptyString;
    return wxString::FromUTF8(*info.image);
}

std::optional<std::string> HMSQuery::resolve_local_image_path(const ErrorLookupContext& context,
                                                             const std::string& image_name)
{
    if (image_name.empty())
        return std::nullopt;
    if (is_remote_or_network_path(image_name))
        return std::nullopt;

    // An agent may return the resolved path of an image it ships or cached. Only an
    // absolute path is trusted directly; a bare or relative name must be resolved in
    // the device's designated vendor/Orca folders, so a same-named file in the
    // process working directory cannot leak into another vendor's error display.
    const fs::path image_path = path_from_utf8(image_name);
    if (image_path.is_absolute() && fs::is_regular_file(image_path))
        return path_to_utf8(image_path);

    const fs::path    wanted_path = image_path.filename();
    const std::string wanted      = path_to_utf8(wanted_path);
    if (wanted.empty() || wanted == "." || wanted == "..")
        return std::nullopt;

    std::vector<fs::path> image_dirs;

    // The owning agent resolves any image it ships or caches to an absolute path, so
    // a bare filename only searches the generic vendor and Orca folders. That keeps
    // one vendor's image from leaking into another vendor's error display.
    std::string vendor_folder;
    if (context.has_advertised_model && !context.model_id.empty())
        vendor_folder = vendor_folder_name(DevPrinterConfigUtil::resolve_printer_vendor_id(context.model_id));
    if (!vendor_folder.empty()) {
        if (!data_dir().empty())
            image_dirs.emplace_back(path_from_utf8(data_dir()) / "hms" / path_from_utf8(vendor_folder) / "local_image");
        if (!resources_dir().empty())
            image_dirs.emplace_back(path_from_native(resources_dir()) / "hms" / path_from_utf8(vendor_folder) / "local_image");
    }

    // Orca fallback, unless the designated vendor already is Orca. In that case the
    // vendor branch above already searched Orca exactly once.
    if (vendor_folder != "orca") {
        if (!data_dir().empty())
            image_dirs.emplace_back(path_from_utf8(data_dir()) / "hms" / "orca" / "local_image");
        if (!resources_dir().empty())
            image_dirs.emplace_back(path_from_native(resources_dir()) / "hms" / "orca" / "local_image");
    }

    for (const fs::path& directory : image_dirs) {
        const fs::path candidate = directory / path_from_utf8(wanted);
        if (fs::is_regular_file(candidate))
            return path_to_utf8(candidate);
    }
    return std::nullopt;
}

wxImage HMSQuery::query_image_from_local(const ErrorLookupContext& context, const wxString& image_name)
{
    const std::string utf8_name = image_name.utf8_string();
    const auto path = resolve_local_image_path(context, utf8_name);
    if (!path)
        return wxImage();
    return wxImage(from_path(path_from_utf8(*path)));
}

void HMSQuery::clear_hms_info()
{
    {
        std::lock_guard<std::mutex> lock(m_error_catalogue_mutex);
        m_error_catalogues.clear();
    }
}

std::string get_hms_wiki_url(const MachineObject* obj, std::string code)
{
    if (!obj)
        return {};

    HMSQuery* query = wxGetApp().get_hms_query();
    if (!query)
        return {};

    const ErrorLookupContext context = HMSQuery::context_for(obj);
    const PrinterErrorInfo info = query->lookup_error(context, PrinterErrorKind::hms, code, code);
    return info.wiki_url.value_or(std::string());
}

} // namespace GUI
} // namespace Slic3r
