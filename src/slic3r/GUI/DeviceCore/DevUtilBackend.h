/**
 * @file DevUtilBackend.h
 * @brief Provides common static utility methods for backend (preset/slicing).
 *
 * This class offers a collection of static helper functions such as string manipulation,
 * file operations, and other frequently used utilities.
 */

#pragma once
#include "DevDefs.h"
#include "DevFilaSystem.h"

#include "libslic3r/MultiNozzleUtils.hpp"
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace Slic3r { struct DevNozzle; }

 // Forward declarations
namespace Slic3r
{
class DynamicPrintConfig;
class MachineObject;

namespace GUI
{
class Plater;
}
}; // namespace Slic3r::GUI

namespace Slic3r
{

class DevUtilBackend
{
public:
    DevUtilBackend() = delete;

public:
    static MultiNozzleUtils::NozzleInfo GetNozzleInfo(const DevNozzle& dev_nozzle);

    // for rack
    static std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase> GetNozzleGroupResult(Slic3r::GUI::Plater *plater);
    static std::unordered_map<NozzleDef, int> CollectNozzleInfo(MultiNozzleUtils::NozzleGroupResultBase *nozzle_group_res, int logic_ext_id);

    // for filament preset
    static std::optional<DevFilamentDryingPreset> GetFilamentDryingPreset(const std::string& fila_id);
    // The drying values one filament preset's config gives, its softening temperature standing in for a heat
    // distortion or drying softening temperature the preset leaves unset.
    static DevFilamentDryingPreset ReadFilamentDryingPreset(const std::string& fila_id, const DynamicPrintConfig& config);
};

}; // namespace Slic3r