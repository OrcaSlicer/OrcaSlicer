#include "BambuDialect.hpp"

#include "FirmwareDialect.hpp"
#include "../PrintConfig.hpp"

#include <cstddef>
#include <iomanip>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Bambu's overrides on whichever flavor the printer preset sets. Every command it does not override
// forwards to that flavor's dialect.
class BambuDialect : public FirmwareDialect
{
public:
    explicit BambuDialect(const FirmwareDialect &base) : m_base(base) {}

    std::string set_pressure_advance(double pa, int /*tool*/) const override
    {
        // SoftFever: set L1000 to use linear model
        std::ostringstream gcode;
        gcode << "M900 K" << std::setprecision(4) << pa << " L1000 M10 ; Override pressure advance value\n";
        return gcode.str();
    }
    std::string set_power_loss_recovery(bool enable) const override { return std::string("M1003 S") + (enable ? "1" : "0"); }
    // The flavor's XY jerk, followed by the machine's Z and E jerk limits, on any flavor.
    std::string set_jerk_xy(double jerk, const JerkLimits &limits) const override
    {
        std::ostringstream gcode;
        gcode << m_base.set_jerk_xy(jerk, limits) << std::setprecision(2) << " Z" << limits.z << " E" << limits.e;
        return gcode.str();
    }

    bool supports_separate_travel_acceleration() const override { return m_base.supports_separate_travel_acceleration(); }
    std::string set_acceleration(unsigned int acceleration, bool travel, bool accel_to_decel_enable, double accel_to_decel_factor,
                                 bool comments) const override
    {
        return m_base.set_acceleration(acceleration, travel, accel_to_decel_enable, accel_to_decel_factor, comments);
    }
    bool sets_acceleration_and_jerk_together() const override { return m_base.sets_acceleration_and_jerk_together(); }
    std::string set_accel_and_jerk(unsigned int acceleration, double jerk, bool accel_to_decel_enable, double accel_to_decel_factor) const override
    {
        return m_base.set_accel_and_jerk(acceleration, jerk, accel_to_decel_enable, accel_to_decel_factor);
    }
    bool supports_junction_deviation() const override { return m_base.supports_junction_deviation(); }
    std::string set_junction_deviation(double junction_deviation) const override { return m_base.set_junction_deviation(junction_deviation); }
    std::string set_input_shaping(char axis, float damp, float freq, const std::string &type, bool disable) const override
    {
        return m_base.set_input_shaping(axis, damp, freq, type, disable);
    }
    bool supports_input_shaping() const override { return m_base.supports_input_shaping(); }
    bool shapes_all_axes_at_once() const override { return m_base.shapes_all_axes_at_once(); }
    bool writes_machine_limits() const override { return m_base.writes_machine_limits(); }
    std::string set_machine_limits(const MachineLimits &limits) const override { return m_base.set_machine_limits(limits); }
    std::string set_temperature(unsigned int temperature, bool wait, int tool, std::string comment) const override
    {
        return m_base.set_temperature(temperature, wait, tool, std::move(comment));
    }
    std::string set_fan(unsigned int speed) const override { return m_base.set_fan(speed); }
    std::string firmware_retract() const override { return m_base.firmware_retract(); }
    std::string firmware_unretract() const override { return m_base.firmware_unretract(); }
    std::string extruder_off() const override { return m_base.extruder_off(); }
    std::string extruder_on() const override { return m_base.extruder_on(); }
    bool        resets_e() const override { return m_base.resets_e(); }
    // Bambu firmware keeps its precision with relative E without a reset at each layer.
    bool        needs_e_reset_each_layer_with_relative_e() const override { return false; }
    std::string tool_change_prefix() const override { return m_base.tool_change_prefix(); }
    // nozzle_id is signed: the null-safe nozzle lookup yields -1 ("no specific nozzle"), matching the literal
    // H-1 the stock change templates emit.
    std::string tool_change(unsigned int filament_id, int nozzle_id) const override
    {
        std::ostringstream gcode;
        gcode << "M1020 S" << filament_id << " H" << nozzle_id;
        return gcode.str();
    }
    // A Bambu printer's change G-code loads the next filament of its AMS.
    bool        changes_tool_for_filaments_on_one_extruder() const override { return false; }
    bool        sets_units_and_positioning() const override { return m_base.sets_units_and_positioning(); }
    bool        sets_extrusion_mode() const override { return m_base.sets_extrusion_mode(); }
    std::string end_of_program() const override { return m_base.end_of_program(); }
    bool        takes_progress() const override { return m_base.takes_progress(); }

    // Bambu firmware skips an object by the bit of its label in a mask (M624), with no definitions, so
    // define_object() is never asked for.
    bool        defines_objects() const override { return false; }
    std::string start_object(size_t label_id, const std::string &, size_t, const LazyText &label_mask) const override
    {
        return "; start printing object, unique label id: " + std::to_string(label_id) + "\nM624 " + label_mask() + "\n";
    }
    std::string end_object(size_t label_id, const std::string &) const override
    {
        return "; stop printing object, unique label id: " + std::to_string(label_id) + "\nM625\n";
    }
    std::string start_layer_objects(int layer, const std::string &ids, const LazyText &label_mask) const override
    {
        return "; object ids of layer " + std::to_string(layer) + " start: " + ids + "\nM624 " + label_mask() + "\n";
    }
    std::string end_layer_objects(int layer, const std::string &ids) const override
    {
        return "; object ids of this layer" + std::to_string(layer) + " end: " + ids + "\nM625\n";
    }

private:
    const FirmwareDialect &m_base;
};

} // namespace

const FirmwareDialect &bambu_dialect(GCodeFlavor flavor)
{
    static const std::vector<BambuDialect> dialects = [] {
        std::vector<BambuDialect> out;
        out.reserve(size_t(gcfNoExtrusion) + 1);
        for (size_t i = 0; i <= size_t(gcfNoExtrusion); ++i)
            out.emplace_back(firmware_dialect(GCodeFlavor(i)));
        return out;
    }();
    // A flavor past the last one known here gets no Bambu commands rather than reading past the table.
    return size_t(flavor) < dialects.size() ? dialects[size_t(flavor)] : firmware_dialect(flavor);
}

} // namespace Slic3r
