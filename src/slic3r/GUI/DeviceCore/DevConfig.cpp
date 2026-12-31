#include <nlohmann/json.hpp>

#include "DevConfig.h"
#include "DevUtil.h"

using namespace nlohmann;

namespace Slic3r
{

bool DevConfig::SupportChamberTempDisplay() const
{
    if (!m_support_chamber_temp_display.has_value()) {
        return m_has_chamber;
    }

    return m_support_chamber_temp_display.value();
}

void DevConfig::ParseConfig(const json& print_json)
{
    ParseChamberConfig(print_json);
    DevJsonValParser::ParseVal(print_json, "support_external_spool", m_support_external_spool);
    ParsePrintOptionsConfig(print_json);
    ParseCalibrationConfig(print_json);
}

void DevConfig::ParseChamberConfig(const json& print_json)
{
    DevJsonValParser::ParseVal(print_json, "support_chamber", m_has_chamber);

    if (print_json.contains("support_chamber_temp_display")) {
        m_support_chamber_temp_display = DevJsonValParser::GetVal<bool>(print_json, "support_chamber_temp_display");
    }

    DevJsonValParser::ParseVal(print_json, "support_chamber_temp_edit", m_support_chamber_edit);
    if (m_support_chamber_edit)
    {
        if (print_json.contains("support_chamber_temp_edit_range"))
        {
            const auto &support_champer_range = print_json["support_chamber_temp_edit_range"];
            if (support_champer_range.is_array() && support_champer_range.size() > 1) {
                m_chamber_temp_edit_min = support_champer_range[0];
                m_chamber_temp_edit_max = support_champer_range[1];
            }
        }

    }
}

void DevConfig::ParsePrintOptionsConfig(const json& print_json)
{
    DevJsonValParser::ParseVal(print_json, "support_first_layer_inspect", m_support_first_layer_inspect);
    DevJsonValParser::ParseVal(print_json, "support_save_remote_print_file_to_storage", m_support_save_remote_print_file_to_storage);
    DevJsonValParser::ParseVal(print_json, "support_ai_monitoring", m_support_ai_monitor);
}

void DevConfig::ParseCalibrationConfig(const json& print_json)
{
    DevJsonValParser::ParseVal(print_json, "support_lidar_calibration", m_support_calibration_lidar);
    DevJsonValParser::ParseVal(print_json, "support_nozzle_offset_calibration", m_support_calibration_nozzle_offset);
    DevJsonValParser::ParseVal(print_json, "support_high_tempbed_calibration", m_support_calibration_high_temp_bed);
    DevJsonValParser::ParseVal(print_json, "support_clump_position_calibration", m_support_calibration_clump_pos);
}

}