#pragma once

#include <optional>
#include <string>

namespace Slic3r {
class DynamicPrintConfig;

namespace SnapmakerProtocol {
// Empty when no loaded-spool selection needs to travel with the job.
std::string filament_mapping(const DynamicPrintConfig& config);
// Convert the final Print-dialog tray choices (0-based, -1 for unused filaments) to the
// U1's job mapping (1-based, 0 for default/unused). Invalid or wholly unmapped input is rejected.
std::optional<std::string> device_mapping_from_trays(const std::string& tray_mapping);
// Empty for invalid input. The U1 applies this map to tools, heaters, and its startup macros.
std::string start_script(const std::string& filename, const std::string& mapping);
}
} // namespace Slic3r
