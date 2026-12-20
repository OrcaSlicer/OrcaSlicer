///|/ Copyright (c) Prusa Research 2023 Enrico Turri @enricoturri1966, Pavel Mikuš @Godrak
///|/
///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_PATHVERTEX_HPP
#define VGCODE_PATHVERTEX_HPP

#include "Types.hpp"

#include <array>
#include <cfloat>
#include <cstdint>
#include <algorithm>
#include <cmath>
#include <optional>

namespace libvgcode {

//
// Struct representating a gcode move (toolpath segment)
//
struct PathVertex
{
    //
    // Segment end position
    //
    Vec3 position{ FLT_MAX, FLT_MAX, FLT_MAX };
    //
    // Segment height
    //
    float height{ 0.0f };
    //
    // Segment width
    //
    float width{ 0.0f };
    //
    // Segment speed
    //
    float feedrate{ 0.0f };
    //
    // Segment actual speed
    //
    float actual_feedrate{ 0.0f };
    //
    // Segment mm3_per_mm
    //
    float mm3_per_mm{ 0.0f };
    //
    // Segment fan speed
    //
    float fan_speed{ 0.0f };
    //
    // Segment temperature
    //
    float temperature{ 0.0f };
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // Segment weight
    //
    float weight{ 0.0f };
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    //
    // Segment extrusion role
    //
    EGCodeExtrusionRole role{ EGCodeExtrusionRole::None };
    //
    // Segment move type
    //
    EMoveType type{ EMoveType::Noop };
    //
    // Segment extruder id
    //
    uint8_t extruder_id{ 0 };
    //
    // Segment color id
    //
    uint8_t color_id{ 0 };
    //
    // Segment gcode line id
    //
    uint32_t gcode_id{ 0 };
    //
    // Segment layer id
    //
    uint32_t layer_id{ 0 };
    //
    // Segment estimated times
    //
    std::array<float, TIME_MODES_COUNT> times{ 0.0f, 0.0f };
    //
    // Layer duration in seconds
    //
    float layer_duration{ 0.0f };
    //
    // ORCA: Add Pressure Advance visualization support
    // Pressure advance value
    //
    float pressure_advance{ 0.0f };
    //
    // ORCA: Add Acceleration visualization support
    // Acceleration value
    //
    float acceleration{ 0.0f };
    //
    // ORCA: Add Jerk visualization support
    // Jerk value
    //
    float jerk{ 0.0f };
    // Orca: Unsupported extrusion width in percent of the line width (0 = fully supported, negative = not measured).
    // Walls keep measuring how far their bead's outer edge reaches past the lower contour, up to MAX_OVERHANG_PERCENTAGE.
    float overhang_percentage{ 0.0f };
    // Orca: Actual separation of the compared slice planes; old G-code leaves this at zero.
    float overhang_z_distance{ 0.0f };
    // Width of the source extrusion, before the speed planner interpolates widths for display.
    float overhang_width{ 0.0f };

    // Orca: The G-code caps wall offsets at ten line widths, which already reads as horizontal.
    static constexpr float MAX_OVERHANG_PERCENTAGE{ 1000.0f };

    // Orca: Whether the G-code measured this line; supports and the like have no overhang data.
    bool has_overhang() const { return overhang_percentage >= 0.0f; }

    // Orca: The unsupported share of the bead, which ends at a fully unsupported line.
    float overhang_share() const { return std::clamp(overhang_percentage, 0.0f, 100.0f); }

    // Orca: Convert the contour offset using its slice-plane spacing, which differs from extrusion height
    // when adjacent layers have different thicknesses. Legacy G-code falls back to extrusion height.
    // A wall reads 90 degrees only at the cap. Other lines are measured up to a full bead, so a fully
    // unsupported one is a bridge and reads 90 degrees as well.
    float overhang_degree() const
    {
        const bool wall = role == EGCodeExtrusionRole::Perimeter || role == EGCodeExtrusionRole::ExternalPerimeter ||
            role == EGCodeExtrusionRole::OverhangPerimeter;
        const float saturation = wall ? MAX_OVERHANG_PERCENTAGE : 100.0f;
        const float percentage = std::clamp(overhang_percentage, 0.0f, saturation);
        if (percentage >= saturation)
            return 90.0f;
        const float z_distance = overhang_z_distance > 0.0f ? overhang_z_distance : height;
        const float bead_width = overhang_width > 0.0f ? overhang_width : width;
        if (percentage <= 0.0f || bead_width <= 0.0f || z_distance <= 0.0f)
            return 0.0f;

        constexpr float radians_to_degrees = 57.29577951308232f;
        return std::atan(0.01f * percentage * bead_width / z_distance) * radians_to_degrees;
    }

    // Orca: What the Overhang view grades the line by, its share in percent or its angle in degrees. A line that was
    // not measured has none.
    std::optional<float> overhang_view_value(bool percentage) const
    {
        if (!has_overhang())
            return std::nullopt;
        return percentage ? overhang_share() : overhang_degree();
    }

    //
    // Return true if the segment is an extrusion move
    //
    bool is_extrusion() const;
    //
    // Return true if the segment is an travel move
    //
    bool is_travel() const;
    //
    // Return true if the segment is an option
    // See: EOptionType
    //
    bool is_option() const;
    //
    // Return true if the segment is a wipe move
    //
    bool is_wipe() const;
    //
    // Return true if the segment was generated by custom gcode
    //
    bool is_custom_gcode() const;
    //
    // Return the volumetric flow rate of the segment
    //
    float volumetric_rate() const { return feedrate * mm3_per_mm; }
    //
    // Return the acutal volumetric flow rate of the segment
    //
    float actual_volumetric_rate() const { return actual_feedrate * mm3_per_mm; }

    static const PathVertex DUMMY_PATH_VERTEX;
};

} // namespace libvgcode

#endif // VGCODE_PATHVERTEX_HPP