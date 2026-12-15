#ifndef slic3r_GUI_PresetSwitchLogic_hpp_
#define slic3r_GUI_PresetSwitchLogic_hpp_

#include "libslic3r/Preset.hpp"

namespace Slic3r {
namespace GUI {

enum class TransferPresetOrigin {
    Unknown,
    Default,
    System,
    User,
    Bundle,
    ProjectFile
};

inline TransferPresetOrigin transfer_preset_origin(const Preset *preset, bool project_snapshot, bool snapshot_differs_from_preset)
{
    if (project_snapshot && (preset == nullptr || preset->is_project_embedded || snapshot_differs_from_preset))
        return TransferPresetOrigin::ProjectFile;

    if (preset == nullptr)
        return TransferPresetOrigin::Unknown;
    if (preset->is_project_embedded)
        return TransferPresetOrigin::ProjectFile;
    if (preset->is_default)
        return TransferPresetOrigin::Default;
    if (preset->is_system)
        return TransferPresetOrigin::System;
    if (preset->is_from_bundle())
        return TransferPresetOrigin::Bundle;
    if (preset->is_user())
        return TransferPresetOrigin::User;

    return TransferPresetOrigin::Unknown;
}

} // namespace GUI
} // namespace Slic3r

#endif
