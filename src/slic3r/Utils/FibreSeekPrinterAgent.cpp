#include "FibreSeekPrinterAgent.hpp"

#include "Http.hpp"
#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"
#include "NetworkAgentFactory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/format.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/log/trivial.hpp>

#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

const std::string FIBRESEEK_AGENT_VERSION = "0.0.1";
const std::string COMPOSITE_PREFIX        = "CFC ";

// "PLA_CF", "PLA CF" and "PLA-CF" are one material
std::string dashed_upper(std::string name)
{
    boost::trim(name);
    boost::to_upper(name);
    for (char& c : name)
        if (c == '_' || c == ' ')
            c = '-';
    return name;
}

// The material a preset is named after: "CFC ASA @FibreSeeker 3" and "ASA Plastic @FibreSeeker 3" are both for "ASA"
std::string material_of_preset(std::string name)
{
    name = name.substr(0, name.find('@'));
    boost::trim(name);
    if (boost::starts_with(name, COMPOSITE_PREFIX))
        name.erase(0, COMPOSITE_PREFIX.size());
    if (boost::ends_with(name, " Plastic"))
        name.erase(name.size() - std::string(" Plastic").size());
    return dashed_upper(name);
}

} // namespace

FibreSeekPrinterAgent::FibreSeekPrinterAgent(std::string log_dir) : MoonrakerPrinterAgent(std::move(log_dir)) {}

AgentInfo FibreSeekPrinterAgent::get_agent_info_static()
{
    return AgentInfo{FIBRESEEK_PRINTER_AGENT_ID, "FibreSeek", FIBRESEEK_AGENT_VERSION, "FibreSeek printer agent"};
}

std::string FibreSeekPrinterAgent::filament_sync_note() const
{
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    return m_sync_note;
}

bool FibreSeekPrinterAgent::fetch_config_file(const std::string& name, nlohmann::json& json) const
{
    std::string response_body;
    std::string http_error = "no answer";

    auto http = Http::get(join_url(device_info.base_url, "/server/files/config/" + name));
    if (!device_info.api_key.empty())
        http.header("X-Api-Key", device_info.api_key);
    http.timeout_connect(5)
        .timeout_max(10)
        .on_complete([&](std::string body, unsigned status) {
            if (status == 200) {
                response_body = std::move(body);
                http_error.clear();
            } else
                http_error = "HTTP " + std::to_string(status);
        })
        .on_error([&](std::string /*body*/, std::string err, unsigned status) {
            http_error = err + (status > 0 ? " (HTTP " + std::to_string(status) + ")" : std::string());
        })
        .perform_sync();

    if (http_error.empty()) {
        json = nlohmann::json::parse(response_body, nullptr, false, true);
        if (!json.is_discarded())
            return true;
        http_error = "not a JSON file";
    }
    BOOST_LOG_TRIVIAL(warning) << "FibreSeekPrinterAgent: cannot read " << name << ": " << http_error;
    return false;
}

bool FibreSeekPrinterAgent::fetch_filament_info(std::string /*dev_id*/, FilamentSyncMode /*sync_mode*/)
{
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        m_sync_note.clear();
    }

    nlohmann::json spools, materials;
    if (!fetch_config_file("spools.json", spools) || !fetch_config_file("materials.json", materials))
        return false;

    auto*                    bundle = GUI::wxGetApp().preset_bundle;
    std::vector<AmsTrayData> trays;
    std::string              note;
    if (!parse_spools(spools, materials, bundle ? &bundle->filaments : nullptr, trays, note)) {
        BOOST_LOG_TRIVIAL(warning) << "FibreSeekPrinterAgent: spools.json lists no plastic spool";
        return false;
    }

    build_ams_payload(1, static_cast<int>(trays.size()) - 1, trays);

    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    m_sync_note = std::move(note);
    return true;
}

bool FibreSeekPrinterAgent::parse_spools(const nlohmann::json&     spools_file,
                                         const nlohmann::json&     materials_file,
                                         const PresetCollection*   filaments,
                                         std::vector<AmsTrayData>& trays,
                                         std::string&              note)
{
    trays.clear();
    note.clear();

    const auto member = [](const nlohmann::json& object, const std::string& key) {
        const auto it = object.is_object() ? object.find(key) : object.end();
        return object.is_object() && it != object.end() ? *it : nlohmann::json();
    };
    const nlohmann::json spools    = member(spools_file, "spools");
    const nlohmann::json materials = member(materials_file, "materials");
    if (!member(spools, "P1").is_object() && !member(spools, "P2").is_object())
        return false;

    std::vector<std::string> notes;
    const auto add_spool = [&](const std::string& key, bool composite) {
        AmsTrayData tray;
        tray.slot_index     = static_cast<int>(trays.size());
        tray.extruder_index = tray.slot_index;

        const nlohmann::json spool       = member(spools, key);
        const std::string    material_id = spool.is_object() ? safe_json_string(spool, "material_id") : std::string();
        if (!material_id.empty()) {
            const nlohmann::json material = member(materials, material_id);
            tray.has_filament             = true;
            tray.tray_color               = safe_json_string(spool, "color");
            std::string name              = material_id;
            if (material.is_object()) {
                name             = safe_json_string(material, "name");
                tray.tray_type   = dashed_upper(safe_json_string(material, "polymer_type"));
                tray.nozzle_temp = safe_json_int(material, "extrusion_temp");
                if (filaments != nullptr)
                    tray.tray_info_idx = find_filament_id(*filaments, composite, name, tray.tray_type, tray.nozzle_temp);
            }
            // Without a preset the slot is a placeholder, so the project keeps its filament there.
            if (tray.tray_info_idx.empty())
                notes.push_back(GUI::into_u8(GUI::format_wxstr(
                    composite ? _L("There is no preset for %1% in the composite head. Its filament was not changed.") :
                                _L("There is no preset for %1% in the plastic head. Its filament was not changed."),
                    name)));
        }
        trays.emplace_back(std::move(tray));
    };
    add_spool("P1", true);
    add_spool("P2", false);

    const nlohmann::json fiber    = member(spools, "F");
    const std::string    fiber_id = fiber.is_object() ? safe_json_string(fiber, "material_id") : std::string();
    if (fiber_id.empty())
        notes.push_back(GUI::into_u8(_L("The printer reports no continuous fiber loaded.")));
    else {
        const nlohmann::json material = member(materials, fiber_id);
        const std::string    name     = material.is_object() ? safe_json_string(material, "name") : std::string();
        notes.push_back(GUI::into_u8(GUI::format_wxstr(_L("Continuous fiber loaded: %1%"), name.empty() ? fiber_id : name)));
    }
    note = boost::algorithm::join(notes, "\n");
    return true;
}

std::string FibreSeekPrinterAgent::find_filament_id(const PresetCollection& filaments,
                                                    bool                    composite,
                                                    const std::string&      material_name,
                                                    const std::string&      filament_type,
                                                    int                     nozzle_temp)
{
    const std::string wanted_name = dashed_upper(material_name);
    const std::string wanted_type = dashed_upper(filament_type);
    if (wanted_type.empty())
        return {};

    const Preset* closest          = nullptr;
    int           closest_distance = 0;
    for (const Preset& preset : filaments.get_presets()) {
        if (!preset.is_compatible || preset.is_default || preset.filament_id.empty() || filaments.get_preset_base(preset) != &preset ||
            boost::starts_with(preset.name, COMPOSITE_PREFIX) != composite ||
            dashed_upper(preset.config.opt_string("filament_type", 0u)) != wanted_type)
            continue;
        if (material_of_preset(preset.name) == wanted_name)
            return preset.filament_id;
        const int distance = std::abs(preset.config.opt_int("nozzle_temperature", 0u) - nozzle_temp);
        if (closest == nullptr || distance < closest_distance) {
            closest          = &preset;
            closest_distance = distance;
        }
    }
    return closest != nullptr ? closest->filament_id : std::string();
}

} // namespace Slic3r
