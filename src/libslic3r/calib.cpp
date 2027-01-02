#include "calib.hpp"
#include "GCode/BeltKinematics.hpp"
#include "BoundingBox.hpp"
#include "Config.hpp"
#include "Extruder.hpp"
#include "Flow.hpp"
#include "GCodeWriter.hpp"
#include "GCodeReader.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "CustomGCode.hpp"
#include "Model.hpp"
#include "GCode.hpp"
#include "PrintConfig.hpp"
#include "Preset.hpp"
#include "Utils.hpp"
#include <algorithm>
#include <deque>
#include "Point.hpp"
#include "libslic3r.h"
#include <cmath>
#include <string>
#include <string_view>
#include <sstream>
#include <math.h>
#include <iomanip>
#include <vector>
#include <cstddef>
#include <memory>
#include <utility>
#include "clonable_ptr.hpp"

namespace Slic3r {

namespace {

// A per-extruder value: the extruder's entry, the last one past the end, or `fallback` without any.
double extruder_value(const ConfigOptionFloats* opt, int extruder_id, double fallback)
{
    if (opt == nullptr || opt->values.empty())
        return fallback;
    return opt->values[std::min(static_cast<size_t>(std::max(extruder_id, 0)), opt->values.size() - 1)];
}

} // namespace

bool has_junction_deviation(const DynamicPrintConfig& printer)
{
    const auto* gcode_flavor = printer.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    const auto* junction_dev = printer.option<ConfigOptionFloats>("machine_max_junction_deviation");
    return gcode_flavor != nullptr && gcode_flavor->value == GCodeFlavor::gcfMarlinFirmware && junction_dev != nullptr &&
           !junction_dev->values.empty() && junction_dev->values.front() > 0.0;
}

Calib_Params calib_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden)
{
    Calib_Params p;
    p.mode = mode;
    switch (mode) {
    case CalibMode::Calib_Temp_Tower: p.start = 230; p.end = 190; break; // in fixed 5 °C blocks
    case CalibMode::Calib_Vol_speed_Tower: p.start = 5; p.end = 20; p.step = 0.5; break;
    case CalibMode::Calib_PA_Tower:
    case CalibMode::Calib_PA_Line:
    case CalibMode::Calib_PA_Pattern: {
        const bool pattern = mode == CalibMode::Calib_PA_Pattern;
        p.start            = 0.;
        p.end              = bowden ? 1.0 : pattern ? 0.08 : 0.1;
        p.step             = pattern ? (bowden ? 0.05 : 0.005) : (bowden ? 0.02 : 0.002);
        p.print_numbers    = mode != CalibMode::Calib_PA_Tower;
        break;
    }
    case CalibMode::Calib_Flow_Rate: p.is_linear = true; break;
    case CalibMode::Calib_Retraction_tower: p.start = 0; p.end = 2; p.step = 0.1; break;
    case CalibMode::Calib_VFA_Tower: p.start = 40; p.end = 200; p.step = 10; break;
    case CalibMode::Calib_Input_shaping_freq:
        p.freqStartX = p.freqStartY = 15;
        p.freqEndX = p.freqEndY = 110;
        p.start                 = 0.15; // the damping ratio the test prints with
        break;
    case CalibMode::Calib_Input_shaping_damp:
        p.freqStartX = p.freqStartY = 30;
        p.start                     = 0.;
        p.end                       = 0.4;
        break;
    case CalibMode::Calib_Cornering:
        if (has_junction_deviation(printer)) {
            p.start = 0.;
            p.end   = 0.25;
        } else {
            p.start = 1.;
            p.end   = 15.;
        }
        break;
    default: break;
    }
    return p;
}

std::pair<double, double> cornering_end_limits(const DynamicPrintConfig& printer)
{
    return has_junction_deviation(printer) ? std::make_pair(0.3, 0.25) : std::make_pair(100., 20.);
}

double clamp_calib_temp(double temperature) { return std::clamp(temperature, kCalibTempMin, kCalibTempMax); }

double round_calib_temp(double temperature) { return std::floor(temperature / kCalibTempBlock) * kCalibTempBlock; }

CalibParamsError check_calib_params(const Calib_Params& p, const DynamicPrintConfig& printer)
{
    using E = CalibParamsError;
    // RepRapFirmware takes one frequency range for both axes, so its dialogs have no Y fields.
    const auto* flavor = printer.option<ConfigOptionEnum<GCodeFlavor>>("gcode_flavor");
    const bool  rrf    = flavor != nullptr && flavor->value == GCodeFlavor::gcfRepRapFirmware;
    switch (p.mode) {
    case CalibMode::Calib_Temp_Tower:
        return p.start > kCalibTempMax || p.end < kCalibTempMin || p.end > p.start - kCalibTempBlock ? E::Range : E::None;
    case CalibMode::Calib_Vol_speed_Tower: return p.start <= 0 || p.step <= 0 || p.end < p.start + p.step ? E::Range : E::None;
    case CalibMode::Calib_PA_Tower:
    case CalibMode::Calib_PA_Line:
    case CalibMode::Calib_PA_Pattern: {
        if (p.start < 0 || p.step < 10 * EPSILON || p.end < p.start + p.step)
            return E::Range;
        // PA Line and PA Pattern are drawn on the belt but not validated there yet.
        const auto* belt = printer.option<ConfigOptionBool>("belt_printer");
        if (belt != nullptr && belt->value && p.mode != CalibMode::Calib_PA_Tower)
            return E::BeltMethod;
        // Accelerations are larger than speeds, so this catches the two lists swapped.
        if (!p.accelerations.empty() && !p.speeds.empty() &&
            *std::min_element(p.accelerations.begin(), p.accelerations.end()) <= *std::max_element(p.speeds.begin(), p.speeds.end()))
            return E::AccelBelowSpeed;
        return E::None;
    }
    case CalibMode::Calib_Retraction_tower: return p.start < 0 || p.step <= 0 || p.end < p.start + p.step ? E::Range : E::None;
    case CalibMode::Calib_VFA_Tower: return p.start <= 10 || p.step <= 0 || p.end < p.start + p.step ? E::Range : E::None;
    case CalibMode::Calib_Input_shaping_freq:
        if (p.freqStartX < 0 || p.freqEndX > 500 || p.freqStartX >= p.freqEndX ||
            (!rrf && (p.freqStartY < 0 || p.freqEndY > 500 || p.freqStartY >= p.freqEndY)))
            return E::Range;
        return p.start < 0 || p.start >= 1 ? E::Damping : E::None;
    case CalibMode::Calib_Input_shaping_damp:
        if (p.freqStartX < 0 || p.freqStartX > 500 || (!rrf && (p.freqStartY < 0 || p.freqStartY > 500)))
            return E::Range;
        return p.start < 0 || p.end > 1 || p.start >= p.end ? E::Damping : E::None;
    case CalibMode::Calib_Cornering:
        return p.start < 0 || p.end > cornering_end_limits(printer).first || p.start >= p.end ? E::Range : E::None;
    default: return E::None;
    }
}

std::string belt_temp_tower_asset(const Calib_Params& params)
{
    const int t_start = (int) lround(params.start);
    const int t_end   = (int) lround(params.end);
    return Slic3r::resources_dir() + "/calib/temperature_tower/belt_temp_tower_" + std::to_string(t_start) + "_" +
           std::to_string(t_end) + ".stl";
}

std::vector<double> vfa_candidate_layer_heights(const PresetCollection& prints, const DynamicPrintConfig& printer, int extruder_id)
{
    const double machine_min_lh = extruder_value(printer.option<ConfigOptionFloats>("min_layer_height"), extruder_id, 0.0);
    const double machine_max_lh = extruder_value(printer.option<ConfigOptionFloats>("max_layer_height"), extruder_id, 0.0);
    std::vector<double> candidates;
    for (const Preset& preset : prints.get_presets()) {
        if (!preset.is_compatible || preset.is_default)
            continue;
        const auto* lh_opt = preset.config.option<ConfigOptionFloat>("layer_height");
        if (lh_opt == nullptr || lh_opt->value <= 0.0)
            continue;
        const double lh = lh_opt->value;
        if ((machine_min_lh > 0.0 && lh < machine_min_lh - 1e-6) || (machine_max_lh > 0.0 && lh > machine_max_lh + 1e-6))
            continue;
        candidates.push_back(lh);
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end(), [](double a, double b) { return std::abs(a - b) < 1e-6; }),
                     candidates.end());
    return candidates;
}

VfaSpeedFit fit_vfa_speed(const Calib_Params& params, const DynamicPrintConfig& printer, const DynamicPrintConfig& print,
                          const DynamicPrintConfig& filament, bool auto_adjust, const std::vector<double>& candidate_layer_heights)
{
    const int    extruder_id     = std::max(params.extruder_id, 0);
    const double nozzle_diameter = extruder_value(printer.option<ConfigOptionFloats>("nozzle_diameter"), extruder_id, vfa_base_nozzle_diameter);
    double       preset_lh       = nozzle_diameter / 2.0;
    if (const auto* lh_opt = print.option<ConfigOptionFloat>("layer_height"))
        if (lh_opt->value > 0.0)
            preset_lh = lh_opt->value;
    double line_width = print.get_abs_value("outer_wall_line_width", nozzle_diameter);
    if (line_width <= 0.0)
        line_width = print.get_abs_value("line_width", nozzle_diameter);
    if (line_width <= 0.0)
        line_width = nozzle_diameter;

    VfaSpeedFit fit;
    fit.max_vol_speed = extruder_value(filament.option<ConfigOptionFloats>("filament_max_volumetric_speed"), extruder_id, 0.0);
    // The tower prints at half the nozzle diameter when scaled to the nozzle, else at the process's layer height.
    fit.default_lh = params.nozzle_based_resize ? nozzle_diameter / 2.0 : preset_lh;
    // The fastest outer wall the volumetric limit allows at a layer height.
    auto speed_limit = [&](double lh) -> double {
        const double mm3_per_mm = Flow(line_width, lh, nozzle_diameter).mm3_per_mm();
        return mm3_per_mm > 0.0 ? fit.max_vol_speed / mm3_per_mm : 1e9;
    };
    if (fit.max_vol_speed <= 0.0 || nozzle_diameter <= 0.0)
        return fit;
    fit.speed_limit = speed_limit(fit.default_lh);
    if (params.end <= fit.speed_limit)
        return fit;
    fit.kind = VfaSpeedFit::Clamped;
    // Only a tower scaled to the nozzle may change its layer height.
    if (!auto_adjust || !params.nozzle_based_resize || candidate_layer_heights.empty())
        return fit;
    // The largest candidate up to the default layer height that reaches the end speed, the smallest change.
    for (auto it = candidate_layer_heights.rbegin(); it != candidate_layer_heights.rend(); ++it)
        if (*it <= fit.default_lh + 1e-6 && speed_limit(*it) >= params.end) {
            fit.kind         = VfaSpeedFit::ReducedLayerHeight;
            fit.layer_height = *it;
            return fit;
        }
    fit.kind         = VfaSpeedFit::LoweredEnd;
    fit.layer_height = candidate_layer_heights.front();
    fit.end          = std::floor(speed_limit(fit.layer_height) / params.step) * params.step; // a step multiple it reaches
    if (fit.end < params.start + params.step)
        fit.end = params.start + params.step;
    return fit;
}

// Calculate the optimal Pressure Advance speed
float CalibPressureAdvance::find_optimal_PA_speed(const DynamicPrintConfig &config, double line_width, double layer_height, int extruder_id, int filament_idx)
{
    const double general_suggested_min_speed   = 100.0;
    // Read defensively — CLI callers may hand us a config missing optional keys.
    auto vector_at = [&config](const char *key, int idx) -> double {
        if (const auto *o = config.option<ConfigOptionFloats>(key)) return o->get_at(idx);
        const ConfigOptionDef *d = config.def() ? config.def()->get(key) : nullptr;
        return (d && d->default_value) ? d->get_default_value<ConfigOptionFloats>()->get_at(idx) : 0.0;
    };
    auto nullable_at = [&config](const char *key, int idx) -> double {
        if (const auto *o = config.option<ConfigOptionFloatsNullable>(key)) return o->get_at(idx);
        const ConfigOptionDef *d = config.def() ? config.def()->get(key) : nullptr;
        return (d && d->default_value) ? d->get_default_value<ConfigOptionFloatsNullable>()->get_at(idx) : 0.0;
    };
    double       filament_max_volumetric_speed = vector_at("filament_max_volumetric_speed", filament_idx);
    // todo multi_extruders:
    const float  nozzle_diameter               = vector_at("nozzle_diameter", extruder_id);
    if (line_width <= 0.) line_width = Flow::auto_extrusion_width(frPerimeter, nozzle_diameter);
    Flow         pattern_line = Flow(line_width, layer_height, nozzle_diameter);
    auto         pa_speed     = std::min(std::max(general_suggested_min_speed, nullable_at("outer_wall_speed", extruder_id)),
                                         filament_max_volumetric_speed / pattern_line.mm3_per_mm());

    return std::floor(pa_speed);
}

std::string CalibPressureAdvance::move_to(Vec2d pt, GCodeWriter &writer, std::string comment, double z, double layer_height)
{
    std::stringstream gcode;

    gcode << writer.retract(); // retract before z move or move
    if(z > EPSILON && layer_height >= 0){
        gcode << writer.travel_to_z(z, "Z-hop"); // Perform z hop
        gcode << writer.travel_to_xy(pt, comment); // Travel with z move
        gcode << writer.travel_to_z(layer_height, "undo Z-hop"); // Undo z hop
    }else {
        gcode << writer.travel_to_xy(pt, comment);
    }
    gcode << writer.unretract(); // unretract after z move is complete

    m_last_pos = Vec3d(pt.x(), pt.y(), 0);

    return gcode.str();
}

double CalibPressureAdvance::e_per_mm(
    double line_width, double layer_height, float nozzle_diameter, float filament_diameter, float print_flow_ratio) const
{
    const Flow   line_flow     = Flow(line_width, layer_height, nozzle_diameter);
    const double filament_area = M_PI * std::pow(filament_diameter / 2, 2);

    return line_flow.mm3_per_mm() * print_flow_ratio / filament_area ;
}

std::string CalibPressureAdvance::convert_number_to_string(double num, unsigned int precision) const
{
    std::ostringstream stream;

    if (precision) {
        /* if number is > 1000 then there are no way we'll fit fractional part into 5 glyphs, so
         * in this case we keep full precision.
         * Otherwise we reduce precision by 1 to accomodate decimal separator */
        stream << std::setprecision(num >= 1000 ? precision : precision - 1);
    }

    stream << num;

    return stream.str();
}

std::string CalibPressureAdvance::draw_digit(
    double startx, double starty, char c, CalibPressureAdvance::DrawDigitMode mode, double line_width, double e_per_mm, GCodeWriter &writer)
{
    const double len = m_digit_segment_len;
    const double gap = line_width / 2.0;

    const auto dE     = e_per_mm * len;
    const auto two_dE = dE * 2;

    Vec2d p0, p1, p2, p3, p4, p5;
    Vec2d p0_5, p4_5;
    Vec2d gap_p0_toward_p3, gap_p2_toward_p3;
    Vec2d dot_direction;

    if (mode == CalibPressureAdvance::DrawDigitMode::Bottom_To_Top) {
        //  1-------2-------5
        //  |       |       |
        //  |       |       |
        //  0-------3-------4
        p0   = Vec2d(startx, starty);
        p0_5 = Vec2d(startx, starty + len / 2);
        p1   = Vec2d(startx, starty + len);
        p2   = Vec2d(startx + len, starty + len);
        p3   = Vec2d(startx + len, starty);
        p4   = Vec2d(startx + len * 2, starty);
        p4_5 = Vec2d(startx + len * 2, starty + len / 2);
        p5   = Vec2d(startx + len * 2, starty + len);

        gap_p0_toward_p3 = p0 + Vec2d(gap, 0);
        gap_p2_toward_p3 = p2 + Vec2d(0, gap);

        dot_direction = Vec2d(-len / 2, 0);
    } else {
        //  0-------1
        //  |       |
        //  3-------2
        //  |       |
        //  4-------5
        p0   = Vec2d(startx, starty);
        p0_5 = Vec2d(startx + len / 2, starty);
        p1   = Vec2d(startx + len, starty);
        p2   = Vec2d(startx + len, starty - len);
        p3   = Vec2d(startx, starty - len);
        p4   = Vec2d(startx, starty - len * 2);
        p4_5 = Vec2d(startx + len / 2, starty - len * 2);
        p5   = Vec2d(startx + len, starty - len * 2);

        gap_p0_toward_p3 = p0 - Vec2d(0, gap);
        gap_p2_toward_p3 = p2 - Vec2d(gap, 0);

        dot_direction = Vec2d(0, len / 2);
    }

    std::stringstream gcode;

    switch (c) {
    case '0':
        gcode << move_to(p0, writer, "Glyph: 0");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(gap_p0_toward_p3, two_dE);
        break;
    case '1':
        gcode << move_to(p0_5, writer, "Glyph: 1");
        gcode << writer.extrude_to_xy(p4_5, two_dE);
        break;
    case '2':
        gcode << move_to(p0, writer, "Glyph: 2");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        break;
    case '3':
        gcode << move_to(p0, writer, "Glyph: 3");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << move_to(gap_p2_toward_p3, writer);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '4':
        gcode << move_to(p0, writer, "Glyph: 4");
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << move_to(p1, writer);
        gcode << writer.extrude_to_xy(p5, two_dE);
        break;
    case '5':
        gcode << move_to(p1, writer, "Glyph: 5");
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        break;
    case '6':
        gcode << move_to(p1, writer, "Glyph: 6");
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p4, two_dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '7':
        gcode << move_to(p0, writer, "Glyph: 7");
        gcode << writer.extrude_to_xy(p1, dE);
        gcode << writer.extrude_to_xy(p5, two_dE);
        break;
    case '8':
        gcode << move_to(p2, writer, "Glyph: 8");
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p4, dE);
        gcode << writer.extrude_to_xy(p5, dE);
        gcode << writer.extrude_to_xy(p1, two_dE);
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        break;
    case '9':
        gcode << move_to(p5, writer, "Glyph: 9");
        gcode << writer.extrude_to_xy(p1, two_dE);
        gcode << writer.extrude_to_xy(p0, dE);
        gcode << writer.extrude_to_xy(p3, dE);
        gcode << writer.extrude_to_xy(p2, dE);
        break;
    case '.':
        gcode << move_to(p4_5, writer, "Glyph: .");
        gcode << writer.extrude_to_xy(p4_5 + dot_direction, dE);
        break;
    default: break;
    }

    return gcode.str();
}

std::string CalibPressureAdvance::draw_number(double                              startx,
                                              double                              starty,
                                              double                              value,
                                              CalibPressureAdvance::DrawDigitMode mode,
                                              double                              line_width,
                                              double                              e_per_mm,
                                              double                              speed,
                                              GCodeWriter                        &writer)
{
    auto              sNumber = convert_number_to_string(value, m_number_len);
    std::stringstream gcode;
    gcode << writer.set_speed(speed);

    for (std::string::size_type i = 0; i < sNumber.length(); ++i) {
        if (i >= m_number_len) {
            break;
        }
        switch (mode) {
        case DrawDigitMode::Bottom_To_Top:
            gcode << draw_digit(startx, starty + i * number_spacing(), sNumber[i], mode, line_width, e_per_mm, writer);
            break;
        default: gcode << draw_digit(startx + i * number_spacing(), starty, sNumber[i], mode, line_width, e_per_mm, writer);
        }
    }

    return gcode.str();
}


double CalibPressureAdvance::get_distance(Vec2d from, Vec2d to) const
{
    return std::hypot((to.x() - from.x()), (to.y() - from.y()));
}

std::string CalibPressureAdvance::draw_line(
    GCodeWriter &writer, Vec2d to_pt, double line_width, double layer_height, double speed, const std::string &comment, double e_per_mm)
{
    if (e_per_mm <= 0.)
        e_per_mm = CalibPressureAdvance::e_per_mm(line_width, layer_height,
                                                  m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(m_extruder_idx),
                                                  m_config.option<ConfigOptionFloats>("filament_diameter")->get_at(m_filament_idx),
                                                  m_config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(m_filament_idx));

    const double length = get_distance(Vec2d(m_last_pos.x(), m_last_pos.y()), to_pt);
    auto         dE     = e_per_mm * length;

    std::stringstream gcode;

    gcode << writer.set_speed(speed);
    gcode << writer.extrude_to_xy(to_pt, dE, comment);

    m_last_pos = Vec3d(to_pt.x(), to_pt.y(), 0);

    return gcode.str();
}

std::string CalibPressureAdvance::draw_box(GCodeWriter &writer, double min_x, double min_y, double size_x, double size_y, DrawBoxOptArgs opt_args)
{
    std::stringstream gcode;

    double       x     = min_x;
    double       y     = min_y;
    const double max_x = min_x + size_x;
    const double max_y = min_y + size_y;

    const double spacing = opt_args.line_width - opt_args.height * (1 - M_PI / 4);

    // if number of perims exceeds size of box, reduce it to max
    const int max_perimeters = std::min(
        // this is the equivalent of number of perims for concentric fill
        std::floor(size_x * std::sin(to_radians(45))) / (spacing / std::sin(to_radians(45))),
        std::floor(size_y * std::sin(to_radians(45))) / (spacing / std::sin(to_radians(45))));

    opt_args.num_perimeters = std::min(opt_args.num_perimeters, max_perimeters);

    gcode << move_to(Vec2d(min_x, min_y), writer, "Move to box start");

    // DrawLineOptArgs line_opt_args(*this);
    auto line_arg_height     = opt_args.height;
    auto line_arg_line_width = opt_args.line_width;
    auto line_arg_speed      = opt_args.speed;
    std::string comment = "";

    for (int i = 0; i < opt_args.num_perimeters; ++i) {
        if (i != 0) { // after first perimeter, step inwards to start next perimeter
            x += spacing;
            y += spacing;
            gcode << move_to(Vec2d(x, y), writer, "Step inwards to print next perimeter");
        }

        y += size_y - i * spacing * 2;
        comment = "Draw perimeter (up)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        x += size_x - i * spacing * 2;
        comment = "Draw perimeter (right)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        y -= size_y - i * spacing * 2;
        comment = "Draw perimeter (down)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);

        x -= size_x - i * spacing * 2;
        comment = "Draw perimeter (left)";
        gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
    }

    if (!opt_args.is_filled) {
        return gcode.str();
    }

    // create box infill
    const double spacing_45 = spacing / std::sin(to_radians(45));

    const double bound_modifier = (spacing * (opt_args.num_perimeters - 1)) + (opt_args.line_width * (1 - m_encroachment));
    const double x_min_bound    = min_x + bound_modifier;
    const double x_max_bound    = max_x - bound_modifier;
    const double y_min_bound    = min_y + bound_modifier;
    const double y_max_bound    = max_y - bound_modifier;
    const int    x_count        = std::floor((x_max_bound - x_min_bound) / spacing_45);
    const int    y_count        = std::floor((y_max_bound - y_min_bound) / spacing_45);

    double x_remainder = std::fmod((x_max_bound - x_min_bound), spacing_45);
    double y_remainder = std::fmod((y_max_bound - y_min_bound), spacing_45);

    x = x_min_bound;
    y = y_min_bound;

    gcode << move_to(Vec2d(x, y), writer, "Move to fill start");

    for (int i = 0; i < x_count + y_count + (x_remainder + y_remainder >= spacing_45 ? 1 : 0);
         ++i) { // this isn't the most robust way, but less expensive than finding line intersections
        if (i < std::min(x_count, y_count)) {
            if (i % 2 == 0) {
                x += spacing_45;
                y = y_min_bound;
                gcode << move_to(Vec2d(x, y), writer, "Fill: Step right");

                y += x - x_min_bound;
                x                     = x_min_bound;
                comment = "Fill: Print up/left";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            } else {
                y += spacing_45;
                x = x_min_bound;
                gcode << move_to(Vec2d(x, y), writer, "Fill: Step up");

                x += y - y_min_bound;
                y                     = y_min_bound;
                comment = "Fill: Print down/right";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            }
        } else if (i < std::max(x_count, y_count)) {
            if (x_count > y_count) {
                // box is wider than tall
                if (i % 2 == 0) {
                    x += spacing_45;
                    y = y_min_bound;
                    gcode << move_to(Vec2d(x, y), writer, "Fill: Step right");

                    x -= y_max_bound - y_min_bound;
                    y                     = y_max_bound;
                    comment = "Fill: Print up/left";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                } else {
                    if (i == y_count) {
                        x += spacing_45 - y_remainder;
                        y_remainder = 0;
                    } else {
                        x += spacing_45;
                    }
                    y = y_max_bound;
                    gcode << move_to(Vec2d(x, y), writer, "Fill: Step right");

                    x += y_max_bound - y_min_bound;
                    y                     = y_min_bound;
                    comment = "Fill: Print down/right";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                }
            } else {
                // box is taller than wide
                if (i % 2 == 0) {
                    x = x_max_bound;
                    if (i == x_count) {
                        y += spacing_45 - x_remainder;
                        x_remainder = 0;
                    } else {
                        y += spacing_45;
                    }
                    gcode << move_to(Vec2d(x, y), writer, "Fill: Step up");

                    x = x_min_bound;
                    y += x_max_bound - x_min_bound;
                    comment = "Fill: Print up/left";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                } else {
                    x = x_min_bound;
                    y += spacing_45;
                    gcode << move_to(Vec2d(x, y), writer, "Fill: Step up");

                    x = x_max_bound;
                    y -= x_max_bound - x_min_bound;
                    comment = "Fill: Print down/right";
                    gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
                }
            }
        } else {
            if (i % 2 == 0) {
                x = x_max_bound;
                if (i == x_count) {
                    y += spacing_45 - x_remainder;
                } else {
                    y += spacing_45;
                }
                gcode << move_to(Vec2d(x, y), writer, "Fill: Step up");

                x -= y_max_bound - y;
                y                     = y_max_bound;
                comment = "Fill: Print up/left";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            } else {
                if (i == y_count) {
                    x += spacing_45 - y_remainder;
                } else {
                    x += spacing_45;
                }
                y = y_max_bound;
                gcode << move_to(Vec2d(x, y), writer, "Fill: Step right");

                y -= x_max_bound - x;
                x                     = x_max_bound;
                comment = "Fill: Print down/right";
                gcode << draw_line(writer, Vec2d(x, y), line_arg_line_width, line_arg_height, line_arg_speed, comment, opt_args.e_per_mm);
            }
        }
    }

    return gcode.str();
}
CalibPressureAdvanceLine::CalibPressureAdvanceLine(GCode* gcodegen)
    : CalibPressureAdvance(gcodegen->config()), mp_gcodegen(gcodegen)
{
    // The test prints with the filament the G-code generator has selected, on that filament's extruder.
    const Extruder *filament = gcodegen->writer().filament();
    m_nozzle_diameter   = gcodegen->config().nozzle_diameter.get_at(filament ? filament->extruder_id() : 0);
    m_line_width        = m_nozzle_diameter < 0.51 ? m_nozzle_diameter * 1.5 : m_nozzle_diameter * 1.05;
    m_height_layer      = gcodegen->config().initial_layer_print_height;
    m_number_line_width = m_thin_line_width = m_nozzle_diameter;
};

std::string CalibPressureAdvanceLine::generate_test(double start_pa /*= 0*/, double step_pa /*= 0.002*/, int count /*= 10*/)
{
    BoundingBoxf bed_ext = get_extents(mp_gcodegen->config().printable_area.values);
    if (is_delta()) {
        CalibPressureAdvanceLine::delta_scale_bed_ext(bed_ext);
    }

    auto        bed_sizes = mp_gcodegen->config().printable_area.values;
    const auto  w         = bed_ext.size().x();
    const auto  h         = bed_ext.size().y();
    count                 = std::min(count, int((h - 10) / m_space_y));

    m_length_long = 40 + std::min(w - 120.0, 0.0);

    auto startx = bed_ext.min.x() + (w - m_length_short * 2 - m_length_long - 20) / 2;
    auto starty = bed_ext.min.y() + (h - count * m_space_y) / 2;

    return print_pa_lines(startx, starty, start_pa, step_pa, count);
}

BoundingBoxf CalibPressureAdvanceLine::print_extents(const BoundingBoxf &bed_ext) const
{
    BoundingBoxf adjusted_bed = bed_ext;
    if (is_delta()) {
        CalibPressureAdvanceLine::delta_scale_bed_ext(adjusted_bed);
    }
    
    double bed_width     = adjusted_bed.size().x();
    // m_length_long adjusts for narrow beds – exactly as in generate_test()
    double line_long     = 40.0 + std::min(bed_width - 120.0, 0.0);
    double total_line_len = m_length_short * 2 + line_long;
    double start_x       = adjusted_bed.min.x() + (bed_width - 2 * m_length_short - line_long - 20.0) / 2.0;
    double box_width     = m_draw_numbers ? (number_spacing() * 8) : 0.0;   // 3.0 * 8 = 24 mm

    BoundingBoxf extent;
    extent.min.x() = start_x;
    extent.max.x() = start_x + total_line_len + m_line_width + box_width;

    // Y bounds are the full bed (the caller will inset them by -25)
    extent.min.y() = adjusted_bed.min.y();
    extent.max.y() = adjusted_bed.max.y();

    return extent;
}

bool CalibPressureAdvanceLine::is_delta() const { return mp_gcodegen->config().printable_area.values.size() > 4; }

std::string CalibPressureAdvanceLine::print_pa_lines(double start_x, double start_y, double start_pa, double step_pa, int num)
{
    auto       &writer = mp_gcodegen->writer();
    const auto &config = mp_gcodegen->config();

    const auto z_offset          = config.z_offset;

    // Extrude like a regular print with the selected filament: its diameter and flow ratio, times the print flow ratio.
    const Extruder *filament      = writer.filament();
    const auto      line_e_per_mm = [&](double line_width) {
        return filament->e_per_mm(Flow(line_width, m_height_layer, m_nozzle_diameter).mm3_per_mm() * config.print_flow_ratio);
    };
    const double e_per_mm        = line_e_per_mm(m_line_width);
    const double thin_e_per_mm   = line_e_per_mm(m_thin_line_width);
    const double number_e_per_mm = line_e_per_mm(m_number_line_width);

    const double      fast = CalibPressureAdvance::speed_adjust(m_fast_speed);
    const double      slow = CalibPressureAdvance::speed_adjust(m_slow_speed);
    std::stringstream gcode;
    gcode << mp_gcodegen->writer().travel_to_z(m_height_layer + z_offset);
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height, writer.is_bbl_printers()) << (m_height_layer + z_offset) << "\n";
    double y_pos = start_y;
    // Purge/first perimeter - acts as an anchor to the rest of the model
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Custom\n";
    gcode << writer.set_pressure_advance(0.0);
    auto prime_x = start_x;
    gcode << move_to(Vec2d(prime_x, y_pos + (num) * m_space_y), writer);
    gcode << writer.set_speed(slow);
    gcode << writer.extrude_to_xy(Vec2d(prime_x, y_pos), e_per_mm * m_space_y * num * 1.2);

    for (int i = 0; i < num; ++i) {
        gcode << writer.set_pressure_advance(start_pa + i * step_pa);
        gcode << move_to(Vec2d(start_x, y_pos + i * m_space_y), writer);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Custom\n";
        gcode << writer.set_speed(slow);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short, y_pos + i * m_space_y), e_per_mm * m_length_short);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Outer wall\n";
        gcode << writer.set_speed(fast);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long, y_pos + i * m_space_y), e_per_mm * m_length_long);
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Custom\n";
        gcode << writer.set_speed(slow);
        gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long + m_length_short, y_pos + i * m_space_y),
                                      e_per_mm * m_length_short);

        if (i == 0) {
            // Print extra anchor line
            gcode << writer.set_pressure_advance(0.0);
            gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long + m_length_short, y_pos + (num) * m_space_y), e_per_mm * m_space_y * num * 1.2);
        }
    }
    gcode << writer.set_pressure_advance(0.0);

    if (m_draw_numbers) {

        // Orca: skip drawing indicator lines
        // gcode << writer.set_speed(fast);
        // gcode << move_to(Vec2d(start_x + m_length_short, y_pos + (num - 1) * m_space_y + 2), writer);
        // gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short, y_pos + (num - 1) * m_space_y + 7), thin_e_per_mm * 7);
        // gcode << move_to(Vec2d(start_x + m_length_short + m_length_long, y_pos + (num - 1) * m_space_y + 7), writer);
        // gcode << writer.extrude_to_xy(Vec2d(start_x + m_length_short + m_length_long, y_pos + (num - 1) * m_space_y + 2), thin_e_per_mm * 7);

        const auto     box_start_x = start_x + m_length_short + m_length_long + m_length_short + m_line_width;
        DrawBoxOptArgs default_box_opt_args(2, m_height_layer, m_line_width, fast);
        //Draw box
        default_box_opt_args.is_filled = true;
        default_box_opt_args.e_per_mm  = e_per_mm; // same line width and height as the PA lines
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Bottom surface\n";
        gcode << draw_box(writer, box_start_x, start_y - m_space_y,
                          number_spacing() * 8, (num + 1) * m_space_y, default_box_opt_args);
        //Ensure numbers are shown on the next layer in gcode processor, as in reality
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change, writer.is_bbl_printers()) << "\n";
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height, writer.is_bbl_printers()) << (m_height_layer*2 + z_offset) << "\n";
        gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, writer.is_bbl_printers()) << "Top surface\n";
        gcode << writer.travel_to_z(m_height_layer*2 + z_offset);
        for (int i = 0; i < num; i += 2) {
            gcode << draw_number(box_start_x + 3 + m_line_width, y_pos + i * m_space_y + m_space_y / 2, start_pa + i * step_pa, m_draw_digit_mode,
                                 m_number_line_width, number_e_per_mm, 3600, writer);
        }
    }
    return gcode.str();
}

void CalibPressureAdvanceLine::delta_modify_start(double &startx, double &starty, int count)
{
    startx = -startx;
    starty = -(count * m_space_y) / 2;
}

CalibPressureAdvancePattern::CalibPressureAdvancePattern(
    const Calib_Params &params, const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin)
    : m_params(params),CalibPressureAdvance(config)
{
    this->m_draw_digit_mode = DrawDigitMode::Bottom_To_Top;
    m_filament_idx          = params.filament_id;
    m_extruder_idx          = params.extruder_id;

    refresh_setup(config, is_bbl_machine, object, origin);
}

Vec3d CalibPressureAdvancePattern::handle_pos_offset() const
{
    return Vec3d{0 - print_size_x() / 2 + handle_xy_size() / 2 + handle_spacing(),
                 0 - max_numbering_height() / 2 - m_glyph_padding_vertical,
                 max_layer_z() / 2};
}

double CalibPressureAdvancePattern::flow_val() const
{
    double flow_mult = m_config.option<ConfigOptionFloats>("filament_flow_ratio")->get_at(m_filament_idx);
    double nozzle_diameter = m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(m_extruder_idx);
    double line_width = m_config.get_abs_value("line_width", nozzle_diameter);
    if (line_width <= 0.) line_width = Flow::auto_extrusion_width(frPerimeter, nozzle_diameter);
    double layer_height = m_config.get_abs_value("layer_height");
    double speed = speed_perimeter();
    Flow pattern_line = Flow(line_width, layer_height, nozzle_diameter);

    return speed * pattern_line.mm3_per_mm() * flow_mult;
};

namespace {

// These markers are part of the saved CustomGCode::Item text. Older projects have
// no other way of identifying a PA pattern after the calibration mode is lost.
constexpr std::string_view pa_pattern_begin = "; start pressure advance pattern for layer";
constexpr std::string_view pa_pattern_end   = "; end pressure advance pattern for layer";
constexpr char pa_pattern_wall[] = "Print pattern wall";

std::vector<size_t> find_pa_pattern_blocks(const GCodeWriter &writer, const std::string &pattern_gcode)
{
    if (pattern_gcode.find(pa_pattern_begin) == std::string::npos)
        return {};

    // The saved text has no explicit calibration provenance. Role tags date
    // from #14440, after #3314 made generated layers start at E0. Modern
    // blocks describe their own startup sequence: the generated retract can
    // differ from the live length (filament overrides, or edited settings).
    // Keep the existing stricter retract check for roleless legacy blocks.
    const std::string wall_comment = std::string(" ") + pa_pattern_wall;
    const std::string role = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false) + "Outer wall";
    const std::string bbl_role = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, true) + "Outer wall";
    const double retract = writer.filament()->retraction_length();
    const bool software_retract = !writer.config.use_firmware_retraction && !is_zero(retract);
    const double initial_retract = GCodeFormatter::quantize_e(-retract, writer.high_precision());
    std::vector<size_t> blocks;
    size_t start = std::string::npos, extrusion_moves = 0, pa_commands = 0;
    bool has_wall = false, has_role = false, has_motion = false, starts_at_zero = false, ends_at_zero = false;
    bool positioned = false, starts_with_retract = false, starts_with_xy = false, previous_xy = false;
    double first_e = 0., previous_e = 0., largest_following_extrusion = 0.;
    GCodeReader reader;
    auto ignore_line = [](GCodeReader &, const GCodeReader::GCodeLine &) {};
    const char *base = pattern_gcode.c_str(), *end = base + pattern_gcode.size();
    for (const char *pos = base; pos < end;) {
        GCodeReader::GCodeLine line;
        const char *line_start = pos;
        pos = reader.parse_line(pos, end, line, ignore_line);
        if (pos == line_start)
            return {};

        if (line.raw() == pa_pattern_begin) {
            if (start != std::string::npos)
                return {};
            start = size_t(line_start - base);
            extrusion_moves = pa_commands = 0;
            has_wall = has_role = has_motion = starts_at_zero = ends_at_zero = false;
            positioned = starts_with_retract = starts_with_xy = previous_xy = false;
            first_e = previous_e = largest_following_extrusion = 0.;
        } else if (line.raw() == pa_pattern_end) {
            // With zero or firmware retraction the first E move is a deposition
            // after move_to's explicit XY positioning. Its E is at most twice
            // a later deposition: the frame has opposite equal sides, the glyph
            // strokes are shorter than the PA legs, and the trick line spans
            // their combined Y projection. Allow standard G-code rounding.
            constexpr double e_tolerance = 3. * GCodeFormatter::pow_10_inv[GCodeFormatter::e_digits(false)];
            const bool modern_origin = has_role && (starts_with_retract ||
                (starts_with_xy && first_e <= 2. * largest_following_extrusion + e_tolerance));
            const bool legacy_origin = software_retract && starts_with_retract && is_approx(first_e, initial_retract, 1e-9);
            // A reset anywhere in a block does not establish its origin or
            // its final coordinate. In particular, a resetless final layer
            // before #14473 cannot be identified from other items on the plate.
            if (start == std::string::npos || !ends_at_zero || extrusion_moves < 2 || pa_commands == 0 ||
                !(has_wall || has_role || pa_commands >= 3) ||
                !(starts_at_zero || modern_origin || legacy_origin))
                return {};
            blocks.push_back(start);
            start = std::string::npos;
        } else {
            const std::string_view cmd = line.cmd();
            const bool motion = cmd == "G0" || cmd == "G1" || cmd == "G2" || cmd == "G3";
            const bool e_motion = motion && line.has_e();
            const bool reset = cmd == "G92" && line.has_e() && line.precise_value(E) == 0. &&
                               !line.has_x() && !line.has_y() && !line.has_z() && !line.has_unknown_axis();
            // Redundant absolute mode commands and pure E0 resets are safe.
            // Relative modes, tool changes and other E resets are ambiguous.
            if (cmd == "M83" || cmd == "G91" || (cmd == "G92" && !reset) ||
                (cmd.size() > 1 && cmd[0] == 'T' && cmd[1] >= '0' && cmd[1] <= '9'))
                return {};
            if (start == std::string::npos) {
                // G10/G11 are firmware retract/unretract on several flavours,
                // even though G10 can also set temperatures on RepRapFirmware.
                if (e_motion || cmd == "G10" || cmd == "G11" || cmd == "G22" || cmd == "G23")
                    return {};
                continue;
            }
            if (reset) {
                starts_at_zero |= !has_motion;
                ends_at_zero = true;
                previous_xy = false;
            }
            if (!has_motion && motion && !line.has_e() && line.has_x() && line.has_y())
                positioned = true;
            if (e_motion) {
                const bool xy = line.has_x() || line.has_y();
                const double e = line.precise_value(E);
                if (!has_motion) {
                    first_e = e;
                    starts_with_retract = !xy && !line.has_z() && e <= 0.;
                    starts_with_xy = positioned && xy && e >= 0.;
                } else if (xy && previous_xy) {
                    // Do not use the first target after a reset as a reference.
                    largest_following_extrusion = std::max(largest_following_extrusion, e - previous_e);
                }
                previous_e = e;
                previous_xy = xy;
                has_motion = true;
                ends_at_zero = false;
                if (xy)
                    ++extrusion_moves;
            }
            has_role |= line.raw() == role || line.raw() == bbl_role;
            has_wall |= line.comment() == wall_comment;
            pa_commands += line.comment() == " Override pressure advance value";
        }
    }
    if (start != std::string::npos)
        return {};
    return blocks;
}

} // namespace

std::string CalibPressureAdvancePattern::synchronized_gcode(GCodeWriter &writer, const std::string &pattern_gcode)
{
    if (writer.config.use_relative_e_distances)
        return pattern_gcode;
    const auto blocks = find_pa_pattern_blocks(writer, pattern_gcode);
    if (blocks.empty())
        return pattern_gcode;

    // Validate the whole item before touching the writer. Each block already
    // resets E on exit. Synchronize the live writer and emit the entry reset,
    // leaving the original generated and surrounding commands in place. A
    // later rejected continuous-coordinate item can inherit a different E
    // from corrected layers; such historical projects require regeneration.
    const std::string reset = writer.reset_e(true);
    if (reset.empty())
        return pattern_gcode;

    std::string result;
    result.reserve(pattern_gcode.size() + blocks.size() * reset.size());
    size_t offset = 0;
    for (size_t begin : blocks) {
        result.append(pattern_gcode, offset, begin - offset);
        result += reset;
        offset = begin;
    }
    result.append(pattern_gcode, offset, std::string::npos);
    return result;
}

CustomGCode::Info CalibPressureAdvancePattern::generate_custom_gcodes(const DynamicPrintConfig &config,
                                                                      bool                      is_bbl_machine,
                                                                      const ModelObject        &object,
                                                                      const Vec3d              &origin)
{
    std::stringstream gcode;
    gcode << pa_pattern_begin << "\n";

        refresh_setup(config, is_bbl_machine, object, origin);

    gcode << move_to(Vec2d(m_starting_point.x(), m_starting_point.y()), *m_writer, "Move to start XY position");
    gcode << m_writer->travel_to_z(height_first_layer() + height_z_offset(), "Move to start Z position");
    gcode << m_writer->set_pressure_advance(m_params.start);

    const DrawBoxOptArgs default_box_opt_args(wall_count(), height_first_layer(), line_width_first_layer(),
                                              speed_adjust(speed_first_layer()));

    // create anchoring frame
    //pattern uses outer wall speed/width
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer->is_bbl_printers()) << "Outer wall\n";
    gcode << draw_box(*m_writer, m_starting_point.x(), m_starting_point.y(), print_size_x(), frame_size_y(), default_box_opt_args);

    // create tab for numbers
    DrawBoxOptArgs draw_box_opt_args = default_box_opt_args;
    draw_box_opt_args.is_filled      = true;
    draw_box_opt_args.num_perimeters = wall_count();
    //draw box as bottom surface, so numbers are clearly visible on top
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer->is_bbl_printers()) << "Bottom surface\n";
    gcode << draw_box(*m_writer, m_starting_point.x(), m_starting_point.y() + frame_size_y() + line_spacing_first_layer(),
                      print_size_x(),
                      max_numbering_height() + line_spacing_first_layer() + m_glyph_padding_vertical * 2, draw_box_opt_args);

    std::vector<CustomGCode::Item> gcode_items;
    const int                      num_patterns = get_num_patterns(); // "cache" for use in loops

    const double zhop_config_value = m_config.option<ConfigOptionFloats>("z_hop")->get_at(m_extruder_idx);
    const auto accel = accel_perimeter();

    // Draw pressure advance pattern
    // pattern uses outer wall speed, label it as such
    gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer->is_bbl_printers()) << "Outer wall\n";
    for (int i = 0; i < m_num_layers; ++i) {
        const double layer_height = height_first_layer() + height_z_offset() + (i * height_layer());
        const double zhop_height = layer_height + zhop_config_value;

        if (i > 0) {
            gcode << pa_pattern_end << "\n";
            CustomGCode::Item item{};
            item.print_z = height_first_layer() + (i - 1) * height_layer();
            item.type    = CustomGCode::Type::Custom;
            item.extra   = gcode.str();
            gcode_items.push_back(item);

            gcode = std::stringstream(); // reset for next layer contents
            gcode << pa_pattern_begin << "\n";

            gcode << m_writer->travel_to_z(layer_height, "Move to layer height");
            gcode << m_writer->reset_e();
        }

        // line numbering
        if (i == 1) {
            m_number_len = max_numbering_length();

            gcode << m_writer->set_pressure_advance(m_params.start);

            double number_e_per_mm = e_per_mm(line_width(), height_layer(),
                                              m_config.option<ConfigOptionFloats>("nozzle_diameter")->get_at(m_extruder_idx),
                                              m_config.option<ConfigOptionFloats>("filament_diameter")->get_at(m_filament_idx),
                                              m_config.option<ConfigOptionFloats>("filament_flow_ratio")->get_at(m_filament_idx));

            // glyph on every other line
            gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer->is_bbl_printers()) << "Outer wall\n";
            for (int j = 0; j < num_patterns; j += 2) {
                gcode << draw_number(glyph_start_x(j), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                     m_params.start + (j * m_params.step), m_draw_digit_mode, line_width(), number_e_per_mm,
                                     speed_first_layer(), *m_writer);
            }

            // flow value
            int line_num = num_patterns + 2;
            gcode << draw_number(glyph_start_x(line_num), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                 flow_val(), m_draw_digit_mode, line_width(), number_e_per_mm,
                                 speed_first_layer(), *m_writer);

            // acceleration
            line_num = num_patterns + 4;
            gcode << draw_number(glyph_start_x(line_num), m_starting_point.y() + frame_size_y() + m_glyph_padding_vertical + line_width(),
                                 accel, m_draw_digit_mode, line_width(), number_e_per_mm,
                                 speed_first_layer(), *m_writer);
        }


        double to_x        = m_starting_point.x() + pattern_shift();
        double to_y        = m_starting_point.y();
        double side_length = m_wall_side_length;

        // shrink first layer to fit inside frame
        if (i == 0) {
            double shrink = (line_spacing_first_layer() * (wall_count() - 1) + (line_width_first_layer() * (1 - m_encroachment))) /
                            std::sin(to_radians(m_corner_angle) / 2);
            side_length = m_wall_side_length - shrink;
            to_x += shrink * std::sin(to_radians(90) - to_radians(m_corner_angle) / 2);
            to_y += line_spacing_first_layer() * (wall_count() - 1) + (line_width_first_layer() * (1 - m_encroachment));
        } else {
            // The plater interleaves patterns by layer. Reissue the limit on each layer
            // even when both acceleration requests clamp to it.
            m_writer->invalidate_acceleration();

            // Briefly lower speed and acceleration so the writer reissues the pattern settings.
            // A target below 1 mm/s² truncates to zero, so the writer cannot restore it after a temporary override.
            if (accel >= 1.)
                gcode << m_writer->set_print_acceleration(std::max<int>(1, accel - 1));
            gcode << move_to(Vec2d(m_starting_point.x(), m_starting_point.y()), *m_writer, "Move to starting point", zhop_height, layer_height);
            gcode << draw_line(*m_writer, Vec2d(m_starting_point.x(), m_starting_point.y() + frame_size_y()), line_width(), height_layer(), speed_adjust(std::max<int>(1, speed_perimeter() - 1)), "Accel/flow trick line");
            gcode << m_writer->set_print_acceleration(accel);
        }

        double initial_x = to_x;
        double initial_y = to_y;

        gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to pattern start",zhop_height,layer_height);

        for (int j = 0; j < num_patterns; ++j) {
            // increment pressure advance
            gcode << m_writer->set_pressure_advance(m_params.start + (j * m_params.step));
            gcode << ";" << GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer->is_bbl_printers()) << "Outer wall\n";
            for (int k = 0; k < wall_count(); ++k) {
                to_x += std::cos(to_radians(m_corner_angle) / 2) * side_length;
                to_y += std::sin(to_radians(m_corner_angle) / 2) * side_length;

                auto draw_line_arg_height = i == 0 ? height_first_layer() : height_layer();
                auto draw_line_arg_line_width = line_width(); // don't use line_width_first_layer so results are consistent across all layers
                auto draw_line_arg_speed   = i == 0 ? speed_adjust(speed_first_layer()) : speed_adjust(speed_perimeter());
                auto draw_line_arg_comment = pa_pattern_wall;
                gcode << draw_line(*m_writer, Vec2d(to_x, to_y), draw_line_arg_line_width, draw_line_arg_height, draw_line_arg_speed, draw_line_arg_comment);

                to_x -= std::cos(to_radians(m_corner_angle) / 2) * side_length;
                to_y += std::sin(to_radians(m_corner_angle) / 2) * side_length;

                gcode << draw_line(*m_writer, Vec2d(to_x, to_y), draw_line_arg_line_width, draw_line_arg_height, draw_line_arg_speed, draw_line_arg_comment);

                to_y = initial_y;
                if (k != wall_count() - 1) {
                    // perimeters not done yet. move to next perimeter
                    to_x += line_spacing_angle();
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to start next pattern wall", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                } else if (j != num_patterns - 1) {
                    // patterns not done yet. move to next pattern
                    to_x += m_pattern_spacing + line_width();
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move to next pattern", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                } else if (i != m_num_layers - 1) {
                    // layers not done yet. move back to start
                    to_x = initial_x;
                    gcode << move_to(Vec2d(to_x, to_y), *m_writer, "Move back to start position", zhop_height, layer_height); // Call move to command with XY as well as z hop and layer height to invoke and undo z lift
                    gcode << m_writer->reset_e(); // reset extruder before printing placeholder cube to avoid over extrusion
                } else {
                    // everything done
                }
            }
        }
    }

    gcode << m_writer->reset_e();
    gcode << m_writer->set_pressure_advance(m_params.start);
    gcode << pa_pattern_end << "\n";

    CustomGCode::Item item{};
    item.print_z = max_layer_z();
    item.type    = CustomGCode::Type::Custom;
    item.extra   = gcode.str();
    gcode_items.push_back(item);

    CustomGCode::Info info;
    info.mode   = CustomGCode::Mode::SingleExtruder;
    info.gcodes = gcode_items;

    return info;
}

void CalibPressureAdvancePattern::set_start_offset(const Vec3d &offset)
{
    m_starting_point = offset;
    m_is_start_point_fixed = true;
}

Vec3d CalibPressureAdvancePattern::get_start_offset()
{
    return m_starting_point;
}

double CalibPressureAdvancePattern::line_width_first_layer() const
{
    const double nozzle_diameter = m_config.opt_float("nozzle_diameter", m_extruder_idx);
    const double width           = m_config.get_abs_value("initial_layer_line_width", nozzle_diameter);
    if (width <= 0.)
        return Flow::auto_extrusion_width(frExternalPerimeter, nozzle_diameter);
    return width;
};

double CalibPressureAdvancePattern::line_width() const
{
    const double nozzle_diameter = m_config.opt_float("nozzle_diameter", m_extruder_idx);
    const double width           = m_config.get_abs_value("line_width", nozzle_diameter);
    if (width <= 0.)
        return Flow::auto_extrusion_width(frExternalPerimeter, nozzle_diameter);
    return width;
};

void CalibPressureAdvancePattern::refresh_setup(const DynamicPrintConfig &config,
                                                bool                      is_bbl_machine,
                                                const ModelObject         &object,
                                                const Vec3d              &origin)
{
    m_config = config;
    m_config.apply(object.config.get(), true);
    m_config.apply(object.volumes.front()->config.get(), true);

    _refresh_starting_point(object);
    _refresh_writer(is_bbl_machine, object, origin);
}

void CalibPressureAdvancePattern::_refresh_starting_point(const ModelObject &object)
{
    if (m_is_start_point_fixed)
        return;

    BoundingBoxf3 bbox = object.instance_bounding_box(*object.instances.front(), false);

    m_starting_point = Vec3d(bbox.min.x(), bbox.max.y(), 0);
    m_starting_point.x() -= m_handle_spacing;
    m_starting_point.y() -= std::sin(to_radians(m_corner_angle) / 2) * m_wall_side_length + (bbox.max.y() - bbox.min.y()) / 2;
}

void CalibPressureAdvancePattern::_refresh_writer(bool is_bbl_machine, const ModelObject &object, const Vec3d &origin)
{
    PrintConfig print_config;
    print_config.apply(m_config, true);

    // ORCA-Belt: the pattern is drawn in logical bed coordinates directly on
    // the build surface — on a belt printer that means the belt plane, which
    // needs the machine kinematics (axis remap + frame shear/scale) with the
    // coordinates interpreted as world points (see set_world_coordinates).
    if (print_config.belt_printer.value) {
        auto belt_writer = std::make_shared<GCodeWriter>();
        install_belt_kinematics(*belt_writer, print_config, /*world_coordinates=*/true);
        const int rx = int(print_config.gcode_remap_x.value);
        const int ry = int(print_config.gcode_remap_y.value);
        const int rz = int(print_config.gcode_remap_z.value);
        if (rx != 0 || ry != 1 || rz != 2) {
            belt_writer->set_axis_remap(rx, ry, rz);
            BoundingBoxf bbox_bed(print_config.printable_area.values);
            belt_writer->set_build_volume_max(Vec3d(bbox_bed.max.x(), bbox_bed.max.y(),
                                                    print_config.printable_height.value));
        }
        m_writer = std::move(belt_writer);
    } else if (m_writer && dynamic_cast<const BeltKinematics *>(&m_writer->kinematics()) != nullptr) {
        // Previously configured for a belt printer; drop back to a plain writer.
        m_writer = std::make_shared<GCodeWriter>();
    }

    m_writer->apply_print_config(print_config);
    m_writer->set_xy_offset(origin(0), origin(1));
    m_writer->set_is_bbl_machine(is_bbl_machine);

    // The writer takes 0 based filament ids, the volume a 1 based extruder.
    const unsigned int filament_id = unsigned(std::max(object.volumes.front()->extruder_id() - 1, 0));
    m_writer->set_extruders({filament_id});
    m_writer->set_extruder(filament_id);
}

double CalibPressureAdvancePattern::object_size_x() const
{
    return get_num_patterns() * ((wall_count() - 1) * line_spacing_angle()) +
           (get_num_patterns() - 1) * (m_pattern_spacing + line_width()) + std::cos(to_radians(m_corner_angle) / 2) * m_wall_side_length +
           line_spacing_first_layer() * wall_count();
}

double CalibPressureAdvancePattern::object_size_y() const
{
    return 2 * (std::sin(to_radians(m_corner_angle) / 2) * m_wall_side_length) + max_numbering_height() + m_glyph_padding_vertical * 2 +
           line_width_first_layer();
}

double CalibPressureAdvancePattern::glyph_start_x(int pattern_i) const
{
    // note that pattern_i is zero-based!
    // align glyph's start with first perimeter of specified pattern
    double x =
        // starting offset
        m_starting_point.x() + pattern_shift() +

        // width of pattern extrusions
        pattern_i * (wall_count() - 1) * line_spacing_angle() + // center to center distance of extrusions
        pattern_i * line_width() +                              // endcaps. center to end on either side = 1 line width

        // space between each pattern
        pattern_i * m_pattern_spacing;

    // align to middle of pattern walls
    x += wall_count() * line_spacing_angle() / 2;

    // shift so glyph is centered on pattern
    // m_digit_segment_len = half of X length of glyph
    x -= (glyph_length_x() / 2);

    return x;
}

double CalibPressureAdvancePattern::glyph_length_x() const
{
    // half of line_width sticks out on each side
    return line_width() + (2 * m_digit_segment_len);
}

double CalibPressureAdvancePattern::glyph_tab_max_x() const
{
    // only every other glyph is shown, starting with 1
    int num     = get_num_patterns();
    int max_num = (num % 2 == 0) ? num - 1 : num;

    // padding at end should be same as padding at start
    double padding = glyph_start_x(0) - m_starting_point.x();

    return glyph_start_x(max_num - 1) + // glyph_start_x is zero-based
           (glyph_length_x() - line_width() / 2) + padding;
}

size_t CalibPressureAdvancePattern::max_numbering_length() const
{
    std::string::size_type most_characters = 0;
    const int              num_patterns    = get_num_patterns();

    // note: only every other number is printed
    for (std::string::size_type i = 0; i < num_patterns; i += 2) {
        std::string sNumber = convert_number_to_string(m_params.start + (i * m_params.step));

        if (sNumber.length() > most_characters) {
            most_characters = sNumber.length();
        }
    }

    std::string sAccel = convert_number_to_string(accel_perimeter());
    most_characters = std::max(most_characters, sAccel.length());

    /* don't actually check flow value: we'll print as many fractional digits as fits */

    return std::min(most_characters, m_max_number_len);
}

double CalibPressureAdvancePattern::max_numbering_height() const
{
    std::string::size_type num_characters = max_numbering_length();
    return (num_characters * m_digit_segment_len) + ((num_characters - 1) * m_digit_gap_len);
}

double CalibPressureAdvancePattern::pattern_shift() const
{
    return (wall_count() - 1) * line_spacing_first_layer() + line_width_first_layer() + m_glyph_padding_horizontal;
}

} // namespace Slic3r
