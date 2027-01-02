#pragma once

#include "IPrinterAgent.hpp"
#include "MoonrakerPrinterAgent.hpp"

#include <string>
#include <vector>

namespace Slic3r {

class PresetCollection;

// The FibreSeeker 3 keeps what is loaded in two files of its Moonraker config root: spools.json names the material of
// each spool and materials.json describes the materials. This agent reads both and writes neither.
class FibreSeekPrinterAgent final : public MoonrakerPrinterAgent
{
public:
    explicit FibreSeekPrinterAgent(std::string log_dir);
    ~FibreSeekPrinterAgent() override = default;

    // Public so the tests can check the trays parse_spools() returns.
    using MoonrakerPrinterAgent::AmsTrayData;

    static AgentInfo get_agent_info_static();
    AgentInfo        get_agent_info() override { return get_agent_info_static(); }

    bool        fetch_filament_info(std::string dev_id, FilamentSyncMode sync_mode = FilamentSyncMode::pull) override;
    std::string filament_sync_note() const override;
    bool        filament_slots_are_toolheads() const override { return true; }

    // One tray per plastic spool: the composite head's matrix (P1, filament 1), then the plastic head's (P2, filament 2).
    // The fiber is not a filament of the project, so it is named in `note`, as is a material without a preset.
    // Returns false when `spools` lists neither plastic spool.
    static bool parse_spools(const nlohmann::json&     spools,
                             const nlohmann::json&     materials,
                             const PresetCollection*   filaments,
                             std::vector<AmsTrayData>& trays,
                             std::string&              note);

    // The filament_id of the compatible preset for a material, or "" if none: the preset named after it, else the one of
    // its type with the closest nozzle temperature. Presets named "CFC ..." are for the composite head, all others for
    // the plastic head.
    static std::string find_filament_id(const PresetCollection& filaments,
                                        bool                    composite,
                                        const std::string&      material_name,
                                        const std::string&      filament_type,
                                        int                     nozzle_temp);

protected:
    std::string ams_unit_name(int /*ams_id*/) const override { return "FibreSeeker"; }

private:
    bool fetch_config_file(const std::string& name, nlohmann::json& json) const;

    std::string m_sync_note; // state_mutex
};

} // namespace Slic3r
