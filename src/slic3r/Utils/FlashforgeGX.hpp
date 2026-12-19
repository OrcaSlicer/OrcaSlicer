#ifndef slic3r_FlashforgeGX_hpp_
#define slic3r_FlashforgeGX_hpp_

#include <cstdint>
#include <string>
#include <vector>

namespace Slic3r {

// Flashforge .gx (xgcode 1.0): 58-byte header + 80x60 BMP preview + G-code.
// The printer firmware uses the header print-time field for on-device progress
// and M27 percentage; plain .gcode uploads stay stuck at 0/100.
// Embedded PNG thumbnail comments are stripped from the G-code body (BMP stays
// in the header) — otherwise Adventurer reports "file format error".
struct FlashforgeGXMetadata
{
    std::uint32_t print_time_s{1};
    std::uint32_t filament_mm{0};
    std::uint32_t filament_left_mm{0};
    std::uint16_t multi_extruder_type{0};
    std::uint16_t layer_height_um{200};
    std::uint16_t perimeter_shells{2};
    std::uint16_t print_speed_mms{60};
    std::uint16_t bed_temp_c{0};
    std::uint16_t nozzle_temp_c{0};
    std::uint16_t nozzle_left_temp_c{0};
};

// Build a .gx buffer from UTF-8 / ASCII G-code text (with optional embedded PNG thumbnails).
// Returns empty on failure.
std::vector<std::uint8_t> build_flashforge_gx(const std::string &gcode);

// Parse slicer comments into GX header fields.
FlashforgeGXMetadata parse_flashforge_gx_metadata(const std::string &gcode);

// Prefer .gx upload names so the printer treats the job as FlashPrint-compatible.
std::string flashforge_gx_upload_filename(const std::string &filename);

bool is_flashforge_gx_payload(const std::vector<char> &data);
bool is_flashforge_gx_payload(const std::string &data);

} // namespace Slic3r

#endif
