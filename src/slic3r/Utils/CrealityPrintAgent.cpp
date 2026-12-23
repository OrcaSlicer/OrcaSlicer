#include "CrealityPrintAgent.hpp"
#include "CrealityPrint.hpp"
#include "PrintHost.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "IPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "bambu_networking.hpp"
#include "slic3r/Utils/Http.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/MsgDialog.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include "slic3r/GUI/DeviceCore/DevExtruderSystem.h"
#include "slic3r/GUI/DeviceCore/DevManager.h"

#include <boost/log/trivial.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include "libslic3r/Config.hpp"
#include <exception>
#include <nlohmann/json.hpp>
#include <wx/defs.h>
#include <wx/string.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <utility>

using json = nlohmann::json;

namespace Slic3r {

namespace {

constexpr const char* CrealityPrintAgent_VERSION = "0.1.0";

std::string to_lower(std::string s)
{
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Lower-case words of a preset name with the "@scope" suffix dropped:
// "Generic PLA Matte @Creality K2-all" -> {"generic", "pla", "matte"}.
std::vector<std::string> name_words(const std::string& name)
{
    std::vector<std::string> words;
    std::string              word;
    for (char c : name.substr(0, name.find('@'))) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        } else if (!word.empty()) {
            words.push_back(word);
            word.clear();
        }
    }
    if (!word.empty())
        words.push_back(word);
    return words;
}

// A K2 printer runs two HTTP services: Creality's own web server (model info at /info,
// uploads at /upload/, the port-9999 CuraPrint WebSocket) and Moonraker behind nginx on
// another port. CrealityPrint only talks to the former, and its make_url() never appends a
// port, so the host is built from the printer's bare IP. The Moonraker base URL must not be
// passed here: its nginx does not proxy /upload/ or /info.
// The constructor copies the config values, so the local config can go away.
std::unique_ptr<CrealityPrint> make_creality_host(const std::string& dev_ip, const std::string& api_key)
{
    DynamicPrintConfig cfg;
    cfg.set_key_value("print_host", new ConfigOptionString("http://" + dev_ip));
    cfg.set_key_value("print_host_webui", new ConfigOptionString(""));
    cfg.set_key_value("printhost_cafile", new ConfigOptionString(""));
    cfg.set_key_value("printhost_port", new ConfigOptionString(""));
    cfg.set_key_value("printhost_apikey", new ConfigOptionString(api_key));
    cfg.set_key_value("printhost_ssl_ignore_revoke", new ConfigOptionBool(false));
    return std::make_unique<CrealityPrint>(&cfg);
}


} // namespace

std::string CrealityPrintAgent::moonraker_port_for(const std::string& model_code, const std::string& entered_port, bool use_ssl)
{
    // The stock K2 firmware serves Moonraker through nginx on this port; the bare address
    // is Creality's own web server, which answers Moonraker's endpoints with 404 or 501
    // (observed on a K2 Pro, firmware 1.1.5.5). An address without a port is parsed as 80.
    // Other Creality models keep the entered port. Moonraker on the K2 is not served over
    // TLS, so a printer reached by https keeps the entered port as well.
    static const std::string k2_port = "4408";
    const bool bare = entered_port.empty() || entered_port == "80";
    if (use_ssl || !bare || !CrealityPrint::is_k2_family_model_code(model_code))
        return entered_port;
    return k2_port;
}

bool CrealityPrintAgent::init_device_info(const std::string& dev_id, const std::string& dev_ip, const std::string& username,
                                          const std::string& password, bool use_ssl, const std::string& port)
{
    // Resolves the model, so the family is only known after the base call.
    if (!MoonrakerPrinterAgent::init_device_info(dev_id, dev_ip, username, password, use_ssl, port))
        return false;

    // The firmware model code stored at discovery identifies the family directly; a printer
    // saved before it was recorded is resolved from its model name or preset model id.
    std::string model_code = device_info.model_code;
    if (model_code.empty())
        model_code = CrealityPrint::model_code_for(device_info.model_name);
    if (model_code.empty())
        model_code = CrealityPrint::model_code_for(device_info.model_id);
    // A saved printer record may carry only the firmware model code ("F012") or the preset
    // model name. Replace it with the vendor model id the GUI compares against the selected
    // preset, and with the model name that id stands for.
    if (!model_code.empty()) {
        if (PresetBundle* preset_bundle = GUI::wxGetApp().preset_bundle) {
            bool resolved = false;
            for (const auto& vendor : preset_bundle->vendors) {
                for (const auto& model : vendor.second.models) {
                    if (!model.model_id.empty() && CrealityPrint::model_code_for(model.model_id) == model_code) {
                        device_info.model_id   = model.model_id;
                        device_info.model_name = model.name;
                        resolved               = true;
                        break;
                    }
                }
                if (resolved)
                    break;
            }
        }
    }
    // No vendor profile lists this firmware code: show the model name it stands for anyway.
    if (const std::string display = CrealityPrint::model_display_name(device_info.model_name); !display.empty())
        device_info.model_name = "Creality " + display;
    // dev_ip stays bare: the CrealityPrint host is built from it.
    device_info.port     = moonraker_port_for(model_code, port, use_ssl);
    device_info.base_url = normalize_base_url(use_ssl, dev_ip, device_info.port);
    return true;
}

// Score visible compatible filament presets against the CFS spool metadata and
// return the best-matching filament_id. Scoring:
//   +20  preset name contains brand_name as a substring
//        (e.g. "Hyper PLA" in "Hyper PLA @Creality K2 0.4 nozzle")
//   +10  the preset belongs to the spool's vendor - by its owning VendorProfile OR by
//        its name. The profile test is what finds the vendor's own generics, which are
//        named "Generic <material> @<scope>" and do not repeat the vendor; the name test
//        still finds a third party filament shipped inside that vendor's bundle, which
//        carries the bundle owner's profile but names its real brand.
//    -5  per word of the preset name the spool never mentioned ("generic" excepted -
//        it marks the unbranded base product rather than a qualifier), so the least
//        specific preset that still explains the spool wins. Without it a spool
//        reporting only "PLA" scores "Generic PLA High Speed" and "Generic PLA Matte"
//        exactly as high as "Generic PLA"; those are three products with three
//        filament_ids, so whichever sorted first won and the printer got the wrong
//        one. Applied after the score gate, so it only reorders genuine matches.
//   Tiebreak: prefer the SYSTEM (shipped) preset over user copies, then by name so the
//   winner never depends on how std::sort leaves equal elements. User copies of generic
//   presets inherit a generic filament_id from their parent, so preferring the user copy
//   can collapse a brand-specific match back to "Generic PLA" via the inherited id.
// Requires the preset's declared filament_type to equal the spool's base type
// (PLA/PETG/ABS/...) so we never auto-pick a PETG preset for a PLA spool.
// Falls back to a visible system base of the same type when nothing scores.
std::string CrealityPrintAgent::match_filament_preset(const PresetCollection& filaments,
                                                      const std::string&      vendor,
                                                      const std::string&      brand_name,
                                                      const std::string&      base_type)
{
    if (base_type.empty()) return {}; // a spool the printer could not name has no preset

    const std::string vendor_lower = to_lower(vendor);
    const std::string brand_lower  = to_lower(brand_name);
    const std::string type_lower   = to_lower(base_type);

    // Everything the spool told us about itself, as words. A word in a preset's name
    // that is not in here is a qualifier the spool never claimed.
    std::set<std::string> spool_words{"generic"};
    for (const std::string& src : {brand_lower, vendor_lower, type_lower})
        for (auto& w : name_words(src))
            spool_words.insert(std::move(w));

    struct Match {
        const Preset* preset;
        int           score;
        bool          is_user;
    };
    std::vector<Match> matches;

    int considered = 0;
    for (const auto& p : filaments.get_presets()) {
        if (!p.is_visible || !p.is_compatible) continue;
        // Note: we deliberately do NOT filter on get_preset_base(p) == &p.
        // K2 owners frequently keep tweaked copies of system presets
        // (e.g. "Creality Hyper PLA @K2 (Harky)" with their per-spool PA),
        // which are derived presets — filtering to bases-only would skip
        // exactly the presets users care about most.
        ++considered;

        std::string preset_type;
        if (const auto* ft = p.config.option<ConfigOptionStrings>("filament_type"))
            if (!ft->values.empty()) preset_type = ft->values.front();
        if (to_lower(preset_type) != type_lower) continue;

        const std::string name_lower = to_lower(p.name);
        int score = 0;
        if (!brand_lower.empty() && name_lower.find(brand_lower) != std::string::npos)
            score += 20;
        // Profile OR name - neither alone covers both the vendor's own generics and the
        // third party filaments shipped inside its bundle. See the header comment.
        if (!vendor_lower.empty()
            && ((p.vendor != nullptr && to_lower(p.vendor->name) == vendor_lower)
                || name_lower.find(vendor_lower) != std::string::npos))
            score += 10;

        if (score == 0) continue;

        for (const auto& w : name_words(p.name))
            if (spool_words.count(w) == 0)
                score -= 5;

        matches.push_back({&p, score, !p.is_system && !p.is_default});
    }

    if (matches.empty()) {
        // Only a visible base of exactly this type; never sync another material to the CFS.
        const size_t      fallback_idx    = filaments.first_visible_idx_by_type(base_type);
        const Preset*     fallback_preset = fallback_idx == size_t(-1) ? nullptr : &filaments.preset(fallback_idx);
        const std::string fallback        = fallback_preset ? fallback_preset->filament_id : std::string();
        const bool        fallback_ok     = fallback_preset && fallback_preset->config.opt_string("filament_type", 0u) == base_type;
        BOOST_LOG_TRIVIAL(info)
            << "CrealityPrintAgent: no preset scored for spool {" << vendor << " "
            << brand_name << " (" << base_type << ")} after considering " << considered
            << " presets; falling back to generic preset id \"" << fallback << "\""
            << (fallback_ok ? "" : " (no visible base of this type; returning empty)");
        return fallback_ok ? fallback : std::string();
    }

    std::sort(matches.begin(), matches.end(),
              [](const Match& a, const Match& b) {
                  if (a.score   != b.score)   return a.score > b.score;
                  if (a.is_user != b.is_user) return !a.is_user; // prefer system over user
                  return a.preset->name < b.preset->name;        // keep the winner deterministic
              });

    BOOST_LOG_TRIVIAL(info)
        << "CrealityPrintAgent: matched spool {" << vendor << " " << brand_name
        << " (" << base_type << ")} -> preset \"" << matches.front().preset->name
        << "\" (score=" << matches.front().score
        << ", " << matches.size() << " candidate(s) of " << considered << " considered)";

    return matches.front().preset->filament_id;
}

CrealityPrintAgent::~CrealityPrintAgent() { end_callbacks(); }

CrealityPrintAgent::CrealityPrintAgent(std::string log_dir)
    : MoonrakerPrinterAgent(std::move(log_dir))
{
}

AgentInfo CrealityPrintAgent::get_agent_info_static()
{
    return AgentInfo{
        CREALITYPRINT_PRINTER_AGENT_ID,
        "CrealityPrint",
        CrealityPrintAgent_VERSION,
        "Creality K-series printer agent (CFS-aware filament sync)"
    };
}

std::string CrealityPrintAgent::normalize_filament_type(const std::string& filament_type)
{
    static const std::vector<std::string> bases = {
        "PETG", "PET", "PLA", "ABS", "ASA", "TPU", "PC", "PA", "PVA", "HIPS"
    };
    for (const auto& base : bases) {
        if (filament_type.rfind(base, 0) == 0) return base;
    }
    return filament_type;
}

// Parse the boxsInfo JSON returned by CrealityPrint::query_boxes_info().
// Schema (verified 2026-05-06 against K2 Combo F021 firmware v1.1.260206):
//   { "boxsInfo": { "materialBoxs": [
//     { "id": int, "state": int, "type": int,    // type 0 = CFS, 1 = single-spool external
//       "materials": [
//         { "id": int, "state": int,             // state 1 = loaded
//           "vendor": str, "type": str, "name": str, // all "" for an unknown RFID tag
//           "color": "#dRRGGBB" }, ...
//       ]}, ...
//   ]}}
bool CrealityPrintAgent::parse_cfs_response(const std::string&    response,
                                            std::vector<CFSSlot>& slots,
                                            int&                  box_count,
                                            std::string&          error)
{

    slots.clear();
    box_count = 0;

    if (response.empty()) {
        error = "empty response";
        return false;
    }

    json resp;
    try {
        resp = json::parse(response);
    } catch (const std::exception& e) {
        error = std::string("JSON parse error: ") + e.what();
        return false;
    }

    if (!resp.contains("boxsInfo") || !resp["boxsInfo"].contains("materialBoxs")) {
        error = "invalid schema (missing boxsInfo.materialBoxs)";
        return false;
    }

    // Sequential AMS-style index for accepted CFS boxes. The K2's raw box.id has
    // gaps (id 0 is the external spool holder, type=1, skipped) — using the raw id
    // would publish phantom slots for the gap. Renumber accepted boxes 0,1,2,...
    int cfs_count = 0;
    for (const auto& box : resp["boxsInfo"]["materialBoxs"]) {
        const int box_st   = safe_json_int(box, "state");
        const int box_type = safe_json_int(box, "type");
        if (box_st != 1)   continue; // inactive boxes
        if (box_type != 0) continue; // non-CFS (external spool holder, handled separately by upload dialog)

        const int cfs_index = cfs_count++;

        if (!box.contains("materials") || !box["materials"].is_array())
            continue;

        for (const auto& mat : box["materials"]) {
            // CFS slot state encoding observed across K2 family firmwares:
            //   * K2 (base) / K2 Pro    : 0 = empty, 1 = loaded.
            //   * K2 Plus (1.1.5.5/CFS 1.4.2 onwards): 0 = empty,
            //                                          1 = loaded AND currently
            //                                              selected as the active
            //                                              spool for printing,
            //                                          2 = loaded but not selected.
            // We treat anything non-zero as loaded. A loaded spool with an unknown RFID
            // tag reports only its colour, so only an entry with no colour either is blank.
            const int s_state = safe_json_int(mat, "state");
            const std::string s_vendor = safe_json_string(mat, "vendor");
            const std::string s_type   = safe_json_string(mat, "type");
            const std::string s_color  = safe_json_string(mat, "color");
            if (s_state == 0)                                          continue; // explicitly empty
            if (s_vendor.empty() && s_type.empty() && s_color.empty()) continue; // blank entry

            CFSSlot s;
            s.box_id        = cfs_index;
            s.slot_id       = safe_json_int(mat, "id");
            s.vendor        = s_vendor;
            s.brand_name    = safe_json_string(mat, "name");
            s.filament_type = s_type;
            s.color_hex     = s_color.empty() ? "#FFFFFF" : s_color;

            // Percentage left on the spool. The CFS works it out from the spool length in the
            // RFID tag: a holder with no tag (rfid all zeros) reports a default 100, and a tag
            // the firmware cannot name gives an impossible length. Those, like a box that does
            // not report a level, stay at -1 so the UI shows an unknown level.
            const std::string s_rfid  = safe_json_string(mat, "rfid");
            const bool        no_tag  = mat.contains("rfid") && s_rfid.find_first_not_of('0') == std::string::npos;
            const bool        unnamed = s_vendor.empty() && s_type.empty();
            if (const auto percent = mat.find("percent");
                !no_tag && !unnamed && percent != mat.end() && percent->is_number())
                s.remain = percent->get<int>();

            // Creality reports colour as "#" + a digit + "RRGGBB". Drop the digit,
            // as Creality Print does, to get a standard "#RRGGBB".
            if (s.color_hex.size() == 8 && s.color_hex[0] == '#')
                s.color_hex = "#" + s.color_hex.substr(2);

            slots.push_back(std::move(s));
        }
    }

    box_count = cfs_count;
    return true;
}

// Each connected box reports under its own "T<n>" key which of its slots feeds the toolhead,
// as the slot's letter, or "None":
//   { "result": { "status": { "box": { "T1": { "state": "connect", "filament": "A" } } } } }
std::optional<int> CrealityPrintAgent::parse_loaded_slot(const std::string& response)
{
    const json resp = json::parse(response, nullptr, false);
    if (resp.is_discarded() || !resp.contains("result") || !resp["result"].contains("status")
        || !resp["result"]["status"].contains("box"))
        return std::nullopt;

    const auto&        box = resp["result"]["status"]["box"];
    std::optional<int> loaded;
    for (int box_num = 1; box_num <= 4; ++box_num) {
        const std::string key = "T" + std::to_string(box_num);
        if (!box.contains(key) || !box[key].is_object() || box[key].value("state", "") != "connect")
            continue;
        loaded = loaded.value_or(-1);
        const std::string filament = box[key].value("filament", "");
        if (filament.size() == 1 && filament[0] >= 'A' && filament[0] <= 'D')
            return (box_num - 1) * 4 + (filament[0] - 'A');
    }
    return loaded;
}

CrealityPrintAgent::SlotRefresh CrealityPrintAgent::check_slot_refresh(const std::string& response, int slot)
{
    const std::optional<int> loaded = parse_loaded_slot(response);
    if (!loaded)
        return SlotRefresh::Unknown;

    const json        status = json::parse(response)["result"]["status"];
    const auto        stats  = status.find("print_stats");
    const std::string state  = stats != status.end() ? safe_json_string(*stats, "state") : "";
    if (state.empty())
        return SlotRefresh::Unknown;
    if (state == "printing" || state == "paused")
        return SlotRefresh::Printing;
    return *loaded == slot ? SlotRefresh::Loaded : SlotRefresh::Allowed;
}

void CrealityPrintAgent::report_loaded_slot(int loaded_slot)
{
    auto*          dev_manager = GUI::wxGetApp().getDeviceManager();
    MachineObject* obj         = dev_manager ? dev_manager->get_my_machine(device_info.dev_id) : nullptr;
    if (obj)
        ExtderSystemParser::ParseLoadedSlot(loaded_slot, obj->GetExtderSystem());
}

void CrealityPrintAgent::report_filament_change(const std::string& dev_id)
{
    auto*          dev_manager = GUI::wxGetApp().getDeviceManager();
    MachineObject* obj         = dev_manager ? dev_manager->get_my_machine(dev_id) : nullptr;
    if (!obj)
        return;

    // The printer does not say which step it is at, so no step is named and the device page only
    // holds back Load, Unload and new prints.
    if (is_changing_filament(dev_id)) {
        obj->ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_FILAMENT_CHANGE;
        obj->ams_status_sub  = 0;
    } else if (obj->ams_status_main == AmsStatusMain::AMS_STATUS_MAIN_FILAMENT_CHANGE) {
        obj->ams_status_main = AmsStatusMain::AMS_STATUS_MAIN_IDLE;
    }
}

bool CrealityPrintAgent::is_changing_filament(const std::string& dev_id) const
{
    std::lock_guard<std::mutex> lock(changing_mutex);
    return changing_filament.count(dev_id) > 0;
}

void CrealityPrintAgent::on_printer_connected(const std::string& dev_id)
{
    // The device page shows the slots, and Load and Unload need them, without a sync from the sidebar.
    refresh_slots_async(dev_id);
}

bool CrealityPrintAgent::upload_gcode(const std::string& local_path,
                                      const std::string& filename,
                                      const std::string& /*directory*/,
                                      const std::string& /*base_url*/,
                                      const std::string& api_key,
                                      OnUpdateStatusFn update_fn,
                                      WasCancelledFn cancel_fn)
{
    namespace fs = boost::filesystem;

    fs::path source_path(local_path);
    if (!fs::exists(source_path)) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: File does not exist: " << local_path;
        return false;
    }

    // Creality's own web server serves /upload/. The base URL names Moonraker, so the host
    // is built from the bare device IP instead. print_uploaded_file starts the job once this
    // returns.
    auto host = make_creality_host(device_info.dev_ip, api_key);

    PrintHostUpload upload_data;
    upload_data.source_path = source_path;
    upload_data.upload_path = fs::path(filename); // CrealityPrint::upload applies safe_filename()
    upload_data.post_action = PrintHostPostUploadAction::None;

    bool result = true;
    std::string error;
    host->upload(
        upload_data,
        [&](Http::Progress progress, bool& cancel) {
            if (cancel_fn && cancel_fn()) {
                cancel = true;
                result = false;
                return;
            }
            if (update_fn && progress.ultotal > 0)
                update_fn(PrintingStageUpload, static_cast<int>((progress.ulnow * 100) / progress.ultotal), _u8L("Uploading..."));
        },
        [&](wxString err) {
            error  = err.ToStdString();
            result = false;
        },
        [](wxString /*tag*/, wxString /*status*/) {});

    if (!result) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: upload failed: " << error;
        return false;
    }
    return true;
}

bool CrealityPrintAgent::print_uploaded_file(const PrintParams& params, const std::string& filename)
{
    if (device_info.dev_ip.empty()) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent::print_uploaded_file: no device IP";
        return false;
    }

    // K2 firmware starts a print over the port-9999 CuraPrint WebSocket.
    auto host = make_creality_host(device_info.dev_ip, device_info.api_key);

    // Build the tool-to-slot mapping the firmware needs to feed from the CFS. Keys are
    // written densely (colorMatch_0..n) so the command builder never drops a mapped
    // tool, while each entry's id carries its own filament's extruder name.
    std::map<std::string, std::string> extended_info;
    extended_info["enableSelfTest"] = "0";
    if (!params.ams_mapping_info.empty()) {
        try {
            const nlohmann::json mapping = nlohmann::json::parse(params.ams_mapping_info);
            int next = 0;
            for (size_t idx = 0; idx < mapping.size(); ++idx) {
                const int tray = mapping[idx].value("ams", -1);
                if (tray < 0)
                    continue;
                std::string color = mapping[idx].value("targetColor", std::string());
                if (color.empty())
                    color = mapping[idx].value("sourceColor", std::string());
                if (!color.empty() && color[0] != '#')
                    color.insert(color.begin(), '#');
                if (color.size() == 9)
                    color.resize(7); // #RRGGBBAA
                else if (color.size() == 8 && color[1] == '0')
                    color = "#" + color.substr(2); // #0RRGGBB
                const std::string type = mapping[idx].value("filamentType", std::string());
                const int box          = tray >= 250 ? 0 : tray / 4 + 1;
                const int slot         = tray >= 250 ? 0 : tray % 4;
                // Creality Print derives the tool name from the 1-based extruder index.
                const int extruder          = static_cast<int>(idx) + 1;
                const int box_index         = (extruder - 1) / 4 + 1;
                const char slot_char        = static_cast<char>('A' + (extruder - 1) % 4);
                const std::string tool_name = "T" + std::to_string(box_index) + std::string(1, slot_char);
                extended_info["colorMatch_" + std::to_string(next++)] =
                    tool_name + "\t" + type + "\t" + color + "\t" + std::to_string(box) + "\t" + std::to_string(slot);
            }
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "CrealityPrintAgent: cannot parse ams_mapping_info: " << e.what();
        }
    }

    wxString error;
    if (!host->start_print_file(filename, error, extended_info)) {
        BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: start print failed: " << error.ToStdString();
        return false;
    }
    return true;
}

bool CrealityPrintAgent::fetch_filament_info(std::string /*dev_id*/, FilamentSyncMode /*sync_mode*/)
{
    ++slot_read; // Whatever a background read still brings is older than this one
    return apply_slots(read_slots(device_info));
}

void CrealityPrintAgent::refresh_slots_async(const std::string& dev_id)
{
    const MoonrakerDeviceInfo device = device_snapshot();
    if (device.dev_id != dev_id)
        return; // Another printer was selected since; it reads its own slots when it connects

    // The thread is not waited for, since an unreachable printer holds it for many seconds. It uses
    // only its own copies, and `deliver` drops the reading once the agent is gone.
    auto deliver = while_alive([this, read = ++slot_read](const SlotReading& reading) {
        run_on_main([this, read, reading] {
            if (read == slot_read && reading.device.dev_id == device_info.dev_id)
                apply_slots(reading);
        });
    });
    std::thread([device, deliver]() mutable {
        SlotReading reading;
        try {
            reading = read_slots(device);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: reading the slots failed: " << e.what();
            reading        = {};
            reading.device = device;
            reading.base   = FilamentReading{};
        }
        deliver(reading);
    }).detach();
}

CrealityPrintAgent::SlotReading CrealityPrintAgent::read_slots(const MoonrakerDeviceInfo& device)
{
    SlotReading reading;
    reading.device = device;

    if (device.dev_ip.empty()) {
        BOOST_LOG_TRIVIAL(warning) << "CrealityPrintAgent::read_slots: no device IP, falling back to base agent";
        reading.base = read_filament_slots(device);
        return reading;
    }

    // CrealityPrint's model detection and WS helpers (added in upstream PR #13291).
    auto                      host = make_creality_host(device.dev_ip, device.api_key);
    const CrealityPrinterInfo info = host->read_printer_info();

    // Only a K1-family `box` object is known to take the commands Load, Unload and the slot refresh
    // send, and it alone names the slot feeding the toolhead, whichever way the slots are read.
    if (info.reachable && host->is_k1_family_board())
        reading.loaded_slot = parse_loaded_slot(query_objects(device, "box"));

    const auto defer_to_base = [&] {
        reading.base = read_filament_slots(device);
        return reading;
    };

    // Defer to base if this isn't a K-series board with CFS firmware support.
    if (!info.multi_color) {
        BOOST_LOG_TRIVIAL(info)
            << "CrealityPrintAgent: " << (info.reachable ? info.model_name : std::string("unreachable"))
            << " is not CFS-capable, deferring to base Moonraker agent";
        return defer_to_base();
    }

    if (info.no_cfs) {
        BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: " << info.model_name << " reports no CFS connected, deferring to base agent";
        return defer_to_base();
    }

    BOOST_LOG_TRIVIAL(info)
        << "CrealityPrintAgent: read CFS slots from " << info.model_name;

    std::string parse_err;
    if (!parse_cfs_response(info.boxes_json, reading.slots, reading.box_count, parse_err)) {
        BOOST_LOG_TRIVIAL(warning)
            << "CrealityPrintAgent: CFS query failed (" << parse_err << "), "
            << "falling back to base agent";
        return defer_to_base();
    }

    if (reading.box_count == 0) {
        // No active CFS boxes attached — printer is in direct-spool mode. Let the
        // base agent take over so the user still gets whatever filament info
        // Moonraker exposes.
        BOOST_LOG_TRIVIAL(info)
            << "CrealityPrintAgent: no active CFS boxes, deferring to base agent";
        return defer_to_base();
    }

    BOOST_LOG_TRIVIAL(info)
        << "CrealityPrintAgent: " << reading.box_count << " CFS box(es), "
        << reading.slots.size() << " loaded slot(s)";
    return reading;
}

bool CrealityPrintAgent::apply_slots(const SlotReading& reading)
{
    can_command_box = reading.loaded_slot.has_value();
    report_filament_change(reading.device.dev_id);

    if (reading.base) {
        const bool synced = apply_filament_slots(*reading.base);
        if (synced && reading.loaded_slot)
            report_loaded_slot(*reading.loaded_slot);
        return synced;
    }

    const std::vector<CFSSlot>& slots     = reading.slots;
    const int                   box_count = reading.box_count;

    // Index loaded slots by (box, slot) for O(1) lookup as we walk the full
    // box_count * 4 grid, emitting an AmsTrayData entry for each physical slot.
    std::map<std::pair<int, int>, const CFSSlot*> by_position;
    for (const auto& s : slots)
        by_position[{s.box_id, s.slot_id}] = &s;

    auto* bundle = GUI::wxGetApp().preset_bundle;

    const int max_slots = box_count * 4;
    std::vector<AmsTrayData> trays;
    trays.reserve(max_slots);

    for (int box = 0; box < box_count; ++box) {
        for (int idx = 0; idx < 4; ++idx) {
            AmsTrayData tray;
            tray.slot_index = box * 4 + idx;

            auto it = by_position.find({box, idx});
            if (it == by_position.end()) {
                tray.has_filament = false;
                trays.push_back(std::move(tray));
                continue;
            }

            const CFSSlot& s = *it->second;
            tray.has_filament = true;
            tray.tray_type    = normalize_filament_type(s.filament_type);
            tray.tray_color   = s.color_hex;
            tray.remain       = s.remain;

            if (bundle) {
                tray.tray_info_idx = match_filament_preset(
                    bundle->filaments, s.vendor, s.brand_name, tray.tray_type);
            }

            trays.push_back(std::move(tray));
        }
    }

    // A CFS is a four-slot box like the AMS, and the AMS view draws each spool's level, which
    // the AMS-Lite view does not.
    build_ams_payload(box_count, max_slots - 1, trays, nullptr, DevAmsType::AMS);
    if (reading.loaded_slot)
        report_loaded_slot(*reading.loaded_slot);
    return true;
}

std::string CrealityPrintAgent::change_filament_gcode(bool load, int ams_id, int slot_id, int nozzle_temp)
{
    // The box's own Tn_extrude_temp in the stock K1 box.cfg, used when the device page knows no
    // temperature for the filaments involved.
    constexpr int default_temp = 220;
    const int     temp         = nozzle_temp > 0 ? nozzle_temp : default_temp;

    // Both cut the filament at a fixed position, so the toolhead has to be homed. T<n> then cuts
    // what is loaded, feeds slot n and flushes it; BOX_QUIT_MATERIAL cuts and pulls the filament
    // back into its box. Slot n counts four per box across the chain. The nozzle goes off at the
    // end, as it does after the printer's own feed: it would otherwise stay hot until the printer
    // idles out.
    std::string gcode = "IF_NEED_HOME\nM109 S" + std::to_string(temp) + "\n";
    gcode += load ? "T" + std::to_string(ams_id * 4 + slot_id) : std::string("BOX_QUIT_MATERIAL");
    return gcode + "\nM104 S0";
}

std::string CrealityPrintAgent::refresh_slot_gcode(int ams_id, int slot_id)
{
    // ADDR counts boxes from 1; NUM is a bit mask of the slots, A being 1.
    return "BOX_INFO_REFRESH ADDR=" + std::to_string(ams_id + 1) + " NUM=" + std::to_string(1 << slot_id);
}

int CrealityPrintAgent::send_message_to_printer(std::string dev_id, std::string json_str, int qos, int flag)
{
    const json j = json::parse(json_str, nullptr, false);
    if (!can_command_box || j.is_discarded() || !j.contains("print") || j["print"].value("command", "") != "ams_change_filament")
        return MoonrakerPrinterAgent::send_message_to_printer(std::move(dev_id), std::move(json_str), qos, flag);

    const auto& cmd     = j["print"];
    const int   ams_id  = cmd.value("ams_id", -1);
    const int   slot_id = cmd.value("slot_id", -1);
    // An unload marks itself with slot 255; the external spool and other virtual trays sit above
    // the 16 boxes' ids and have no box to load them.
    const bool  load    = slot_id != 255;
    if (load && (ams_id < 0 || ams_id >= 16 || slot_id < 0 || slot_id > 3))
        return ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;

    // The printer would queue a second script and cut and flush again once the first is done.
    {
        std::lock_guard<std::mutex> lock(changing_mutex);
        if (!changing_filament.insert(dev_id).second) {
            BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: the CFS is already changing filament";
            return BAMBU_NETWORK_ERR_SEND_MSG_FAILED;
        }
    }
    run_on_main([this, dev_id] { report_filament_change(dev_id); });

    const int         temp  = std::max(cmd.value("curr_temp", -1), cmd.value("tar_temp", -1));
    const std::string gcode = change_filament_gcode(load, ams_id, slot_id, temp);
    BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: " << (load ? "loading" : "unloading") << " the CFS: " << gcode;

    // Heating, cutting and flushing take minutes; the slots are read back once the box is done, which
    // is also when the device page offers Load and Unload again.
    send_gcode_async(dev_id, gcode, [this, dev_id](bool success) {
        if (!success)
            BOOST_LOG_TRIVIAL(warning) << "CrealityPrintAgent: the CFS did not finish changing filament";
        {
            std::lock_guard<std::mutex> lock(changing_mutex);
            changing_filament.erase(dev_id);
        }
        refresh_slots_async(dev_id);
    }, 600);
    return BAMBU_NETWORK_SUCCESS;
}

int CrealityPrintAgent::command_ams_refresh_rfid(std::string dev_id, int ams_id, int slot_id, int sequence_id, bool lan_mode)
{
    // The device page's older form names no box and counts the slot across every box.
    if (ams_id < 0 && slot_id >= 0) {
        ams_id  = slot_id / 4;
        slot_id = slot_id % 4;
    }
    if (!can_command_box || ams_id < 0 || slot_id < 0 || slot_id > 3)
        return MoonrakerPrinterAgent::command_ams_refresh_rfid(std::move(dev_id), ams_id, slot_id, sequence_id, lan_mode);
    // The printer would answer only after the filament change, past this command's timeout.
    if (is_changing_filament(dev_id))
        return BAMBU_NETWORK_ERR_SEND_MSG_FAILED;

    const MoonrakerDeviceInfo device = device_snapshot();
    if (device.dev_id != dev_id)
        return BAMBU_NETWORK_ERR_SEND_MSG_FAILED;

    // The printer is asked first: a filament loaded at the printer or by a print is not known here.
    auto proceed = while_alive([this, dev_id, ams_id, slot_id](SlotRefresh check) {
        // A filament change or another printer may have been picked meanwhile.
        if (is_changing_filament(dev_id) || device_snapshot().dev_id != dev_id)
            return;
        if (check != SlotRefresh::Allowed) {
            report_refused_refresh(dev_id, check);
            return;
        }
        const std::string gcode = refresh_slot_gcode(ams_id, slot_id);
        BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: reading a CFS tag: " << gcode;
        send_gcode_async(dev_id, gcode, [this, dev_id](bool success) {
            if (!success)
                BOOST_LOG_TRIVIAL(warning) << "CrealityPrintAgent: the CFS did not read the slot's tag again";
            refresh_slots_async(dev_id);
        }, 120);
    });
    std::thread([device, slot = ams_id * 4 + slot_id, proceed]() mutable {
        SlotRefresh check = SlotRefresh::Unknown;
        try {
            check = check_slot_refresh(query_objects(device, "box&print_stats"), slot);
        } catch (const std::exception& e) {
            BOOST_LOG_TRIVIAL(error) << "CrealityPrintAgent: checking the printer failed: " << e.what();
        }
        proceed(check);
    }).detach();
    return BAMBU_NETWORK_SUCCESS;
}

void CrealityPrintAgent::report_refused_refresh(const std::string& dev_id, SlotRefresh reason)
{
    BOOST_LOG_TRIVIAL(info) << "CrealityPrintAgent: not reading a CFS tag, reason " << static_cast<int>(reason);
    if (reason == SlotRefresh::Loaded)
        refresh_slots_async(dev_id); // The device page may not show the slot as loaded yet

    run_on_main([reason] {
        // Shown from a later event, as run_on_main() holds off the agent's other callbacks meanwhile.
        GUI::wxGetApp().CallAfter([reason] {
            const wxString text = reason == SlotRefresh::Printing ? _L("The printer is busy with another print job.") :
                                  reason == SlotRefresh::Loaded ?
                                      _L("Cannot read filament info: the filament is loaded to the tool head. Please unload the filament and try again.") :
                                      _L("Failed to connect to printer.");
            GUI::MessageDialog(nullptr, text, wxEmptyString, wxICON_WARNING | wxOK).ShowModal();
        });
    });
}

} // namespace Slic3r
