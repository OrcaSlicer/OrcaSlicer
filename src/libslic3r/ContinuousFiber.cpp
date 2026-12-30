#include "ContinuousFiber.hpp"

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "Config.hpp"
#include "Exception.hpp"
#include "ExPolygon.hpp"
#include "ExtrusionEntity.hpp"
#include "FiberPerimeters.hpp"
#include "GCode/FiberGCodeCheck.hpp"
#include "GCode/FiberStrandEmitter.hpp"
#include "GCode/FibreSeekGCode.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "I18N.hpp"
#include "Layer.hpp"
#include "LocalesUtils.hpp"
#include "Point.hpp"
#include "Polyline.hpp"
#include "Print.hpp"
#include "PrintBase.hpp"
#include "PrintConfig.hpp"
#include "SlicingExtension.hpp"
#include "Surface.hpp"
#include "format.hpp"
#include "libslic3r.h"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Marks a string for translation, which the caller does.
#define L(s) (s)

namespace Slic3r {

static const std::vector<std::string> REGION_OPTIONS = {"fiber_perimeters", "fiber_line_width", "fiber_corner_radius", "fiber_speed", "fiber_corner_speed"};

std::vector<std::string> ContinuousFiberExtension::option_keys() const
{
    std::vector<std::string> keys = REGION_OPTIONS;
    keys.insert(keys.end(), {"fibreseek_fiber_diameter", "fibreseek_restart_feed", "fibreseek_cut_distance", "fibreseek_contact_radius",
                             "fibreseek_contact_radius_after_cut", "fibreseek_matrix_prime", "fibreseek_retract_length",
                             "fibreseek_toolchange_retract_length"});
    return keys;
}

std::string ContinuousFiberExtension::hidden_option_reason(const std::string &opt_key, const ConfigBase &config, bool active) const
{
    const bool is_region_option = std::find(REGION_OPTIONS.begin(), REGION_OPTIONS.end(), opt_key) != REGION_OPTIONS.end();
    const auto *loops           = is_region_option ? config.option<ConfigOptionInt>("fiber_perimeters") : nullptr;
    const bool  has_loops       = loops != nullptr && loops->value > 0;
    // A leftover number of loops has to stay visible, as it makes the print invalid.
    if (!active && !(opt_key == "fiber_perimeters" && has_loops))
        return L("This setting requires a printer with a continuous fiber head.");
    if (is_region_option && opt_key != "fiber_perimeters" && !has_loops)
        return L("Set the number of fiber perimeters to edit this setting.");
    return {};
}

StringObjectException ContinuousFiberExtension::validate(const Print &print, bool active) const
{
    const bool wants_fiber = std::any_of(print.objects().begin(), print.objects().end(), [](const PrintObject *object) {
        const auto regions = object->all_regions();
        return std::any_of(regions.begin(), regions.end(), [](const PrintRegion &region) { return region.config().fiber_perimeters.value > 0; });
    });
    if (!wants_fiber)
        return {};

    const PrintConfig    &config = print.config();
    StringObjectException err;
    if (!active)
        err.string = _u8L("Fiber perimeters need a printer with a continuous fiber head. Set the number of fiber perimeters to 0.");
    else if (config.nozzle_diameter.size() < 2 || config.filament_diameter.size() < 2)
        err.string = _u8L("Fiber perimeters need the matrix filament as the first filament and plastic as the second one.");
    else if (config.spiral_mode.value)
        err.string = _u8L("Fiber perimeters cannot be printed in spiral vase mode.");
    // The head is lifted only a little to change tools.
    else if (config.print_sequence == PrintSequence::ByObject && (print.objects().size() > 1 || print.objects().front()->instances().size() > 1))
        err.string = _u8L("Fiber perimeters cannot be printed object by object: the head would hit finished objects when it changes tools.");
    if (!err.string.empty())
        err.opt_key = "fiber_perimeters";
    return err;
}

void ContinuousFiberExtension::after_perimeters(Layer &layer) const
{
    const PrintObject &object       = *layer.object();
    const PrintConfig &print_config = object.print()->config();
    const int          layers       = int(object.layer_count());
    const int          index        = int(layer.id()) - int(object.get_layer(0)->id());
    // The composite head is lifted this much for a tool change, by the G-code and by the macros of the printer.
    constexpr double TOOL_CHANGE_LIFT = 10.;

    for (LayerRegion *layerm : layer.regions()) {
        const PrintRegionConfig &config = layerm->region().config();
        if (config.fiber_perimeters.value <= 0 || layerm->is_spiral_vase_active() || layer.print_z + TOOL_CHANGE_LIFT > print_config.printable_height.value)
            continue;
        // Plastic below and above.
        if (index < std::max(1, config.bottom_shell_layers.value) || index >= layers - std::max(1, config.top_shell_layers.value))
            continue;
        // The fiber has to fit into the line with at least as much plastic around it.
        const double fiber_area = 0.25 * PI * sqr(print_config.fibreseek_fiber_diameter.value);
        if (config.fiber_line_width.value * layer.height < 2. * fiber_area)
            continue;

        FiberPerimeterSettings settings;
        settings.loops         = config.fiber_perimeters.value;
        settings.line_width    = config.fiber_line_width.value;
        settings.corner_radius = config.fiber_corner_radius.value;
        settings.join_loops    = true;
        settings.seam          = index;
        settings.strand        = fiber_strand_settings(print_config);
        FiberPerimeters fiber  = plan_fiber_perimeters(union_ex(layerm->fill_no_overlap_expolygons), &layer.lower_layer->lslices, settings);
        if (fiber.strands.empty())
            continue;
        layerm->fiber_strands              = std::move(fiber.strands);
        layerm->fill_no_overlap_expolygons = without_fiber(layerm->fill_no_overlap_expolygons, fiber.covered);
        Surfaces fill;
        for (const Surface &surface : layerm->fill_surfaces.surfaces)
            for (ExPolygon &expolygon : without_fiber({surface.expolygon}, fiber.covered))
                fill.emplace_back(surface, std::move(expolygon));
        layerm->fill_surfaces.surfaces = std::move(fill);
        layerm->fill_expolygons        = to_expolygons(layerm->fill_surfaces.surfaces);
    }
}

bool ContinuousFiberExtension::has_fiber(const Print &print)
{
    for (const PrintObject *object : print.objects())
        for (const Layer *layer : object->layers())
            for (const LayerRegion *region : layer->regions())
                if (!region->fiber_strands.empty())
                    return true;
    return false;
}

// Settings of a strand with matrix filament for its layer height.
static FiberStrandSettings strand_settings(const SlicingExtensionGCodeState &state, int fiber_tool, double line_width, double height)
{
    const PrintConfig  &config   = state.config;
    FiberStrandSettings settings = fiber_strand_settings(config);
    settings.matrix_ratio        = fiber_matrix_ratio(line_width, height, config.fibreseek_fiber_diameter.value, config.filament_diameter.get_at(fiber_tool),
                                                      config.filament_flow_ratio.get_at(state.filament_config_index(fiber_tool)));
    return settings;
}

// The rest of the G-code generator keeps to the plastic tool and does not notice the excursion to the fiber tool.
std::string ContinuousFiberExtension::layer_gcode(const Print &, const std::vector<SlicingExtensionLayer> &layers, const SlicingExtensionGCodeState &state) const
{
    std::string gcode;
    for (const SlicingExtensionLayer &printed : layers) {
        const Layer &layer = *printed.layer;
        for (const Vec2d &shift : printed.shifts)
            for (const LayerRegion *region : layer.regions()) {
                if (region->fiber_strands.empty())
                    continue;
                const PrintRegionConfig &config   = region->region().config();
                FiberStrandSettings      settings = strand_settings(state, m_fiber_tool, config.fiber_line_width.value, layer.height);
                settings.max_speed                = config.fiber_speed.value;
                settings.max_speed_after_cut      = std::min(settings.max_speed_after_cut, settings.max_speed);
                settings.start_speed = settings.min_speed = settings.curve_speed = std::min(config.fiber_corner_speed.value, settings.max_speed);
                for (const Polyline &polyline : region->fiber_strands) {
                    FiberStrand strand;
                    strand.print_z = layer.print_z + state.config.z_offset.value;
                    strand.closed  = true;
                    for (const Point &point : polyline.points)
                        strand.centerline.emplace_back(unscale(point) + shift);
                    FiberStrandSettings this_strand = settings;
                    if (gcode.empty()) {
                        gcode = "T" + std::to_string(m_fiber_tool) + "\n" + preview_tags(erFiberPerimeter, config.fiber_line_width.value, layer.height);
                        this_strand.matrix_prime += state.config.fibreseek_toolchange_retract_length.value;
                    }
                    gcode += emit_fiber_strand(strand, this_strand).gcode;
                }
            }
    }
    if (gcode.empty())
        return gcode;
    return gcode + "T" + std::to_string(m_plastic_tool) + "\n" + preview_tags(state.role, state.width, state.height) +
           "G0 X" + float_to_string_decimal_point(state.position.x(), 3) + " Y" + float_to_string_decimal_point(state.position.y(), 3) + " F30000\n" +
           "G0 Z" + float_to_string_decimal_point(state.position.z(), 3) + " F600\n";
}

// Before the first strand of a print, one strand is laid beside the part. It fills the nozzle with matrix filament.
std::string ContinuousFiberExtension::gcode_before_first_tool(const Print &print, const SlicingExtensionGCodeState &state) const
{
    if (!has_fiber(print))
        return {};
    const PrintConfig  &config   = print.config();
    const double        width    = 0.8;
    const double        height   = config.initial_layer_print_height.value;
    FiberStrandSettings settings = strand_settings(state, m_fiber_tool, width, height);
    settings.matrix_prime += config.fibreseek_toolchange_retract_length.value;

    // What the line has to stay clear of: the first layer with skirt and brim, and all that hangs over it.
    BoundingBoxf occupied;
    for (const Point &point : print.first_layer_convex_hull().points)
        occupied.merge(unscale(point) - state.plate_offset);
    for (const PrintObject *object : print.objects())
        for (const PrintInstance &instance : object->instances())
            for (const Layer *layer : object->layers())
                for (const BoundingBox &bbox : layer->lslices_bboxes) {
                    occupied.merge(unscale(Point(bbox.min + instance.shift)) - state.plate_offset);
                    occupied.merge(unscale(Point(bbox.max + instance.shift)) - state.plate_offset);
                }
    // The nozzle runs past both ends of the line.
    constexpr double   MARGIN = 10., GAP = 4.;
    const double       length = std::max(80., settings.min_strand_length() + 1.);
    const BoundingBoxf bed(config.printable_area.values);
    const Vec2d        center = occupied.center();
    const auto         fits   = [&](int axis) { return bed.max[axis] - bed.min[axis] >= length + 2. * MARGIN; };
    // Along `axis`, with the other coordinate at `across`.
    const auto line = [&](int axis, double across) {
        const double begin = std::clamp(center[axis] - 0.5 * length, bed.min[axis] + MARGIN, bed.max[axis] - MARGIN - length);
        Vec2d        a, b;
        a[axis]     = begin;
        b[axis]     = begin + length;
        a[1 - axis] = b[1 - axis] = across;
        return std::vector<Vec2d>{a, b};
    };
    FiberStrand strand;
    strand.print_z = height + config.z_offset.value;
    for (int axis : {0, 1}) {
        const int across = 1 - axis;
        if (!fits(axis) || !strand.centerline.empty())
            continue;
        if (occupied.min[across] - GAP - MARGIN >= bed.min[across])
            strand.centerline = line(axis, occupied.min[across] - GAP);
        else if (occupied.max[across] + GAP + MARGIN <= bed.max[across])
            strand.centerline = line(axis, occupied.max[across] + GAP);
    }
    if (strand.centerline.empty())
        throw SlicingError(_u8L("There is no room on the bed for the line that primes the fiber extruder. Leave 14 mm free on one side of the print."));
    return "T" + std::to_string(m_fiber_tool) + "\n" + preview_tags(erFiberPerimeter, width, height) + emit_fiber_strand(strand, settings).gcode;
}

FibreSeekExtension::FibreSeekExtension() : ContinuousFiberExtension(FIBRESEEK_FIBER_TOOL, FIBRESEEK_PLASTIC_TOOL) {}

// What the printer shows about a file, and prepares for, before it reads the moves.
static FibreSeekPrintInfo print_info(const Print &print, const SlicingExtensionGCodeState &state)
{
    const PrintConfig              &config     = print.config();
    const PrintEstimatedStatistics &statistics = *state.statistics;
    const auto material = [&](int tool) {
        FibreSeekPrintInfo::Material out;
        out.nozzle_diameter   = config.nozzle_diameter.get_at(tool);
        const size_t filament = state.filament_config_index(tool);
        if (const auto *names = print.full_print_config().option<ConfigOptionStrings>("filament_settings_id"); names != nullptr && filament < names->values.size())
            out.name = names->values[filament];
        out.name = out.name.substr(0, out.name.find(" @"));
        if (const auto volume = statistics.total_volumes_per_extruder.find(size_t(tool)); volume != statistics.total_volumes_per_extruder.end()) {
            out.volume = volume->second / 1000.;
            out.length = volume->second / (0.25 * PI * sqr(config.filament_diameter.get_at(filament))) / 1000.;
            out.weight = out.volume * config.filament_density.get_at(filament);
            out.cost   = out.weight * config.filament_cost.get_at(filament) / 1000.;
        }
        return out;
    };
    FibreSeekPrintInfo info;
    info.matrix       = material(FIBRESEEK_FIBER_TOOL);
    info.plastic      = material(FIBRESEEK_PLASTIC_TOOL);
    info.time         = statistics.modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
    info.layer_height = print.objects().empty() ? 0. : print.objects().front()->config().layer_height.value;
    return info;
}

std::optional<std::string> FibreSeekExtension::finish_gcode(const Print &print, const SlicingExtensionGCodeState &state, const std::string &gcode,
                                                            std::vector<size_t> &new_lines) const
{
    const PrintConfig &config           = print.config();
    const auto         tool_temperature = [&state, &config](int tool) {
        const size_t index = state.filament_config_index(tool);
        return index < config.nozzle_temperature.size() ? int(config.nozzle_temperature.get_at(index)) : 0;
    };
    FibreSeekOptions options;
    options.initial_tool              = state.selects_tools ? -1 : FIBRESEEK_FIBER_TOOL;
    options.fiber_temperature         = tool_temperature(FIBRESEEK_FIBER_TOOL);
    options.plastic_temperature       = tool_temperature(FIBRESEEK_PLASTIC_TOOL);
    options.matrix_toolchange_retract = config.fibreseek_toolchange_retract_length.value;
    if (state.statistics != nullptr)
        options.print_info = print_info(print, state);
    std::string transformed = fibreseek_transform_gcode(gcode, options, &new_lines);
    if (has_fiber(print)) {
        FiberHead head;
        head.contact_radius           = config.fibreseek_contact_radius.value;
        head.contact_radius_after_cut = config.fibreseek_contact_radius_after_cut.value;
        head.cut_distance             = config.fibreseek_cut_distance.value;
        if (const std::vector<FiberViolation> violations = check_fiber_gcode(transformed, head); !violations.empty()) {
            for (const FiberViolation &violation : violations)
                BOOST_LOG_TRIVIAL(error) << "Fiber G-code check: R" << violation.rule << " line " << violation.line << ": " << violation.text;
            const FiberViolation &first = violations.front();
            throw SlicingError(Slic3r::format(
                // TRN %1% is the number of problems, %2% the number of a rule, %3% a line number, %4% an English description.
                _u8L("The G-code was not written because its continuous fiber could damage the print or the printer (%1% problems). "
                     "The first one is rule R%2% on line %3%: %4%"),
                violations.size(), first.rule, first.line, first.text));
        }
    }
    return transformed;
}

} // namespace Slic3r
