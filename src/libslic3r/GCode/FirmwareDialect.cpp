#include "FirmwareDialect.hpp"

#include "BambuDialect.hpp"
#include "../I18N.hpp"
#include "../LocalesUtils.hpp"
#include "../Machine.hpp"
#include "../PrintConfig.hpp"

#include <cassert>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iomanip>
#include <ios>
#include <sstream>
#include <stdexcept>
#include <string>

namespace Slic3r {

std::string FirmwareDialect::set_pressure_advance(double pa, int /*tool*/) const
{
    // Marlin legacy and everything else: single-extruder M900, no tool parameter
    std::ostringstream gcode;
    gcode << "M900 K" << std::setprecision(4) << pa << "; Override pressure advance value\n";
    return gcode.str();
}

std::string FirmwareDialect::set_power_loss_recovery(bool /*enable*/) const { return std::string(); }

std::string FirmwareDialect::flush_planner_queue() const { return "G4 S0"; }

std::string FirmwareDialect::dwell(float seconds) const { return "G4 S" + float_to_string_decimal_point(seconds, 3); }

bool FirmwareDialect::flushes_planner_before_tool_change() const { return true; }

std::string FirmwareDialect::backup_speed_override() const { return std::string(); }

std::string FirmwareDialect::restore_speed_override() const { return std::string(); }

std::string FirmwareDialect::disable_pressure_advance(int /*tool*/) const { return "M900 K0"; }

std::string FirmwareDialect::set_extruder_motor_current(int current) const { return "M907 E" + std::to_string(current); }

std::string FirmwareDialect::set_tower_acceleration(unsigned int acceleration, bool accel_to_decel_enable, double accel_to_decel_factor) const
{
    return set_acceleration(acceleration, false, accel_to_decel_enable, accel_to_decel_factor, false);
}

void append_klipper_accel_to_decel(std::string &gcode, unsigned int acceleration, double accel_to_decel_factor)
{
    gcode += " ACCEL_TO_DECEL=";
    gcode += float_to_string_decimal_point(acceleration * accel_to_decel_factor / 100);
    gcode += " MINIMUM_CRUISE_RATIO=";
    gcode += float_to_string_decimal_point(1. - accel_to_decel_factor / 100);
}

bool FirmwareDialect::supports_separate_travel_acceleration() const { return false; }

std::string FirmwareDialect::set_acceleration(unsigned int acceleration, bool /*travel*/, bool /*accel_to_decel_enable*/,
                                              double /*accel_to_decel_factor*/, bool /*comments*/) const
{
    return "M204 S" + std::to_string(acceleration);
}

std::string FirmwareDialect::set_jerk_xy(double jerk, const JerkLimits &limits) const
{
    double jerk_x = jerk;
    double jerk_y = jerk;
    // Clamp the axis jerk to the allowed maximum.
    if (limits.x > 0 && jerk > limits.x)
        jerk_x = limits.x;
    if (limits.y > 0 && jerk > limits.y)
        jerk_y = limits.y;
    std::ostringstream gcode;
    gcode << "M205 X" << jerk_x << " Y" << jerk_y;
    return gcode.str();
}

bool FirmwareDialect::sets_acceleration_and_jerk_together() const { return false; }

std::string FirmwareDialect::set_accel_and_jerk(unsigned int /*acceleration*/, double /*jerk*/, bool /*accel_to_decel_enable*/,
                                                double /*accel_to_decel_factor*/) const
{
    return std::string();
}

bool FirmwareDialect::supports_junction_deviation() const { return false; }

std::string FirmwareDialect::set_junction_deviation(double /*junction_deviation*/) const { return std::string(); }

std::string FirmwareDialect::set_input_shaping(char /*axis*/, float /*damp*/, float /*freq*/, const std::string & /*type*/, bool /*disable*/) const
{
    throw std::runtime_error(_u8L("Input shaping is only supported by Klipper, RepRapFirmware and Marlin 2."));
}

bool FirmwareDialect::supports_input_shaping() const { return false; }

bool FirmwareDialect::shapes_all_axes_at_once() const { return false; }

bool FirmwareDialect::writes_machine_limits() const { return false; }

std::string FirmwareDialect::set_machine_limits(const MachineLimits & /*limits*/) const { return std::string(); }

std::string FirmwareDialect::set_fan(unsigned int speed) const
{
    std::ostringstream gcode;
    gcode << "M106 S" << (speed == 0 ? 0 : static_cast<unsigned int>(255.5 * speed / 100.0));
    return gcode.str();
}

std::string FirmwareDialect::firmware_retract() const { return "G10"; }

std::string FirmwareDialect::firmware_unretract() const { return "G11"; }

std::string FirmwareDialect::extruder_off() const { return std::string(); }

std::string FirmwareDialect::extruder_on() const { return std::string(); }

bool FirmwareDialect::resets_e() const { return true; }

bool FirmwareDialect::needs_e_reset_each_layer_with_relative_e() const { return false; }

std::string FirmwareDialect::tool_change_prefix() const { return "T"; }

std::string FirmwareDialect::tool_change(unsigned int filament_id, int /*nozzle_id*/) const
{
    return tool_change_prefix() + std::to_string(filament_id);
}

bool FirmwareDialect::changes_tool_for_filaments_on_one_extruder() const { return true; }

bool FirmwareDialect::sets_units_and_positioning() const { return true; }

bool FirmwareDialect::sets_extrusion_mode() const { return true; }

std::string FirmwareDialect::end_of_program() const { return std::string(); }

bool FirmwareDialect::takes_progress() const { return false; }

bool FirmwareDialect::defines_objects() const { return false; }

std::string FirmwareDialect::define_object(const std::string & /*name*/, size_t /*unique_id*/, double /*center_x*/, double /*center_y*/,
                                           const LazyText & /*outline*/) const
{
    return std::string();
}

std::string FirmwareDialect::start_object(size_t /*label_id*/, const std::string & /*name*/, size_t /*unique_id*/, const LazyText & /*label_mask*/) const
{
    return std::string();
}

std::string FirmwareDialect::end_object(size_t /*label_id*/, const std::string & /*name*/) const { return std::string(); }

std::string FirmwareDialect::start_layer_objects(int /*layer*/, const std::string & /*ids*/, const LazyText & /*label_mask*/) const
{
    return std::string();
}

std::string FirmwareDialect::end_layer_objects(int /*layer*/, const std::string & /*ids*/) const { return std::string(); }

std::string FirmwareDialect::set_temperature(unsigned int temperature, bool wait, int tool, std::string comment) const
{
    if (wait && !waits_for_temperature())
        return "";

    std::string code;
    if (wait && !waits_with_m116()) {
        code    = "M109";
        if(comment.empty())
            comment = "set nozzle temperature and wait for it to be reached";
    } else {
        code = set_temperature_command();
        if(comment.empty())
            comment = "set nozzle temperature";
    }

    std::ostringstream gcode;
    gcode << code << " " << temperature_letter() << temperature;
    if (tool != -1)
        gcode << " " << temperature_tool_letter() << tool;
    gcode << " ; " << comment << "\n";

    if (waits_with_m116() && wait)
        gcode << "M116 ; wait for temperature to be reached\n";

    return gcode.str();
}

namespace {

std::string format_line(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    va_list size_args;
    va_copy(size_args, args);
    const int length = std::vsnprintf(nullptr, 0, format, size_args);
    va_end(size_args);
    std::string line(length > 0 ? size_t(length) : 0, '\0');
    if (length > 0)
        std::vsnprintf(line.data(), size_t(length) + 1, format, args);
    va_end(args);
    return line;
}

// The M201 maximum accelerations and M203 maximum speeds; factor converts the speeds to the firmware's unit.
std::string max_acceleration_and_speed(const FirmwareDialect::MachineLimits &l, int factor)
{
    return format_line("M201 X%d Y%d Z%d E%d\n", int(l.acceleration_x + 0.5), int(l.acceleration_y + 0.5), int(l.acceleration_z + 0.5),
                       int(l.acceleration_e + 0.5)) +
           format_line("M203 X%d Y%d Z%d E%d\n", int(l.speed_x * factor + 0.5), int(l.speed_y * factor + 0.5), int(l.speed_z * factor + 0.5),
                       int(l.speed_e * factor + 0.5));
}

// M486, the object labels of Marlin and RepRapFirmware: an object starts with its number and ends with S-1.
std::string m486_start_object(size_t unique_id) { return "M486 S" + std::to_string(unique_id) + "\n"; }
std::string m486_end_object() { return "M486 S-1\n"; }
// Marlin names an object on a line of its own.
std::string marlin_define_object(const std::string &name, size_t unique_id)
{
    return "M486 S" + std::to_string(unique_id) + "\nM486 A" + name + "\nM486 S-1\n";
}

// Marlin's M205 jerk limits, in mm/s.
std::string marlin_jerk_limits(const FirmwareDialect::MachineLimits &l)
{
    assert(is_decimal_separator_point());
    return format_line("M205 X%.2lf Y%.2lf Z%.2lf E%.2lf ; sets the jerk limits, mm/sec\n", l.jerk_x, l.jerk_y, l.jerk_z, l.jerk_e);
}

// RepRapFirmware and RepRapSprinter turn pressure advance off for a tool with M572, and set the motor current with M906.
std::string m572_pressure_advance_off(int tool) { return "M572 D" + std::to_string(tool) + " S0"; }
std::string m906_motor_current(int current) { return "M906 E" + std::to_string(current); }

// What Marlin legacy and Marlin 2 share: M486 object labels, and G92 E0 at each layer with relative E.
class MarlinDialect : public FirmwareDialect
{
public:
    std::string backup_speed_override() const override { return "M220 B"; }
    std::string restore_speed_override() const override { return "M220 R"; }
    bool needs_e_reset_each_layer_with_relative_e() const override { return true; }
    bool defines_objects() const override { return true; }
    std::string define_object(const std::string &name, size_t unique_id, double, double, const LazyText &) const override
    {
        return marlin_define_object(name, unique_id);
    }
    std::string start_object(size_t, const std::string &, size_t unique_id, const LazyText &) const override { return m486_start_object(unique_id); }
    std::string end_object(size_t, const std::string &) const override { return m486_end_object(); }
};

class KlipperDialect : public FirmwareDialect
{
public:
    std::string flush_planner_queue() const override { return "M400"; }
    std::string dwell(float seconds) const override { return "G4 P" + std::to_string(std::lround(seconds * 1000.f)); }
    bool flushes_planner_before_tool_change() const override { return false; }
    std::string disable_pressure_advance(int /*tool*/) const override { return "SET_PRESSURE_ADVANCE ADVANCE=0"; }
    std::string set_extruder_motor_current(int /*current*/) const override { return std::string(); }
    std::string set_tower_acceleration(unsigned int acceleration, bool accel_to_decel_enable, double accel_to_decel_factor) const override
    {
        if (!accel_to_decel_enable)
            return "M204 S" + std::to_string(acceleration);
        // One line, so Klipper derives the limit from this acceleration rather than the previous one.
        return set_acceleration(acceleration, false, true, accel_to_decel_factor, false);
    }
    std::string set_acceleration(unsigned int acceleration, bool /*travel*/, bool accel_to_decel_enable, double accel_to_decel_factor,
                                 bool comments) const override
    {
        std::string gcode;
        gcode.reserve(128);
        gcode += "SET_VELOCITY_LIMIT ACCEL=";
        gcode += std::to_string(acceleration);
        if (accel_to_decel_enable) {
            append_klipper_accel_to_decel(gcode, acceleration, accel_to_decel_factor);
            if (comments)
                gcode += " ; adjust ACCEL_TO_DECEL";
        }
        return gcode;
    }
    std::string set_jerk_xy(double jerk, const JerkLimits &limits) const override
    {
        // Clamp the jerk to the allowed maximum.
        if (limits.x > 0 && jerk > limits.x)
            jerk = limits.x;
        if (limits.y > 0 && jerk > limits.y)
            jerk = limits.y;
        std::ostringstream gcode;
        gcode << "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=" << jerk;
        return gcode.str();
    }
    bool sets_acceleration_and_jerk_together() const override { return true; }
    bool supports_input_shaping() const override { return true; }
    bool defines_objects() const override { return true; }
    std::string define_object(const std::string &name, size_t /*unique_id*/, double center_x, double center_y, const LazyText &outline) const override
    {
        std::ostringstream gcode;
        gcode << "EXCLUDE_OBJECT_DEFINE NAME=" << name << " CENTER=" << center_x << "," << center_y << " POLYGON=" << outline() << "\n";
        return gcode.str();
    }
    std::string start_object(size_t, const std::string &name, size_t, const LazyText &) const override
    {
        return "EXCLUDE_OBJECT_START NAME=" + name + "\n";
    }
    std::string end_object(size_t, const std::string &name) const override { return "EXCLUDE_OBJECT_END NAME=" + name + "\n"; }
    std::string set_accel_and_jerk(unsigned int acceleration, double jerk, bool accel_to_decel_enable, double accel_to_decel_factor) const override
    {
        std::string gcode;
        gcode.reserve(128);
        gcode += "SET_VELOCITY_LIMIT";
        if (acceleration != 0) {
            gcode += " ACCEL=";
            gcode += std::to_string(acceleration);
            if (accel_to_decel_enable)
                append_klipper_accel_to_decel(gcode, acceleration, accel_to_decel_factor);
        }
        if (jerk > 0) {
            gcode += " SQUARE_CORNER_VELOCITY=";
            gcode += float_to_string_decimal_point(jerk);
        }
        return gcode;
    }
    std::string set_input_shaping(char axis, float damp, float freq, const std::string &type, bool disable) const override
    {
        std::ostringstream gcode;
        std::ostringstream params;
        if (!type.empty() && type != "Default") {
            params << " SHAPER_TYPE=" << type;
        }
        if (axis != 'A')
        {
            if (freq > 0.0f) {
                params << " SHAPER_FREQ_" << axis << "=" << std::fixed << std::setprecision(2) << freq;
            }
            if (damp > 0.0f) {
                params << " DAMPING_RATIO_" << axis << "=" << std::fixed << std::setprecision(3) << damp;
            }
        } else {
            if (freq > 0.0f || disable) {
                params << " SHAPER_FREQ_X=" << std::fixed << std::setprecision(2) << freq << " SHAPER_FREQ_Y=" << std::fixed << std::setprecision(2) << freq;
            }
            if (damp > 0.0f || disable) {
                params << " DAMPING_RATIO_X=" << std::fixed << std::setprecision(3) << damp << " DAMPING_RATIO_Y=" << std::fixed << std::setprecision(3) << damp;
            }
        }
        if (!params.str().empty()) {
            gcode << "SET_INPUT_SHAPER" << params.str();
        }
        return gcode.str();
    }
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // Klipper routes PA by extruder name, not active tool.
        // Convention: first extruder is "extruder", subsequent are "extruder1", "extruder2", etc.
        std::ostringstream gcode;
        gcode << "SET_PRESSURE_ADVANCE ADVANCE=" << std::setprecision(4) << pa;
        if (tool > 0)
            gcode << " EXTRUDER=extruder" << tool;
        else if (tool == 0)
            gcode << " EXTRUDER=extruder";
        // Keep the space before ';': Anycubic's Klipper port otherwise reads the value as "0.04;"
        // and sets pressure advance to 0.
        gcode << " ; Override pressure advance value\n";
        return gcode.str();
    }
};

class RepRapFirmwareDialect : public FirmwareDialect
{
    bool        waits_with_m116() const override { return true; }
    // M104 is deprecated on RepRapFirmware
    const char *set_temperature_command() const override { return "G10"; }
    char        temperature_tool_letter() const override { return 'P'; }

public:
    std::string disable_pressure_advance(int tool) const override { return m572_pressure_advance_off(tool); }
    std::string set_extruder_motor_current(int current) const override { return m906_motor_current(current); }
    bool supports_input_shaping() const override { return true; }
    bool shapes_all_axes_at_once() const override { return true; }
    bool defines_objects() const override { return true; }
    // RepRapFirmware names an object on the line that numbers it.
    std::string define_object(const std::string &name, size_t unique_id, double, double, const LazyText &) const override
    {
        return "M486 S" + std::to_string(unique_id) + " A\"" + name + "\"\nM486 S-1\n";
    }
    std::string start_object(size_t, const std::string &, size_t unique_id, const LazyText &) const override { return m486_start_object(unique_id); }
    std::string end_object(size_t, const std::string &) const override { return m486_end_object(); }
    bool writes_machine_limits() const override { return true; }
    std::string set_machine_limits(const MachineLimits &l) const override
    {
        // RRF M203 and M566 are in mm/min
        const int factor = 60;
        assert(is_decimal_separator_point());
        return max_acceleration_and_speed(l, factor) +
               format_line("M204 P%d T%d ; sets acceleration (P, T), mm/sec^2\n", int(l.acceleration_extruding + 0.5),
                           int(l.acceleration_travel + 0.5)) +
               format_line("M566 X%.2lf Y%.2lf Z%.2lf E%.2lf ; sets the jerk limits, mm/min\n", l.jerk_x * factor, l.jerk_y * factor,
                           l.jerk_z * factor, l.jerk_e * factor);
    }
    bool supports_separate_travel_acceleration() const override { return true; }
    std::string set_acceleration(unsigned int acceleration, bool travel, bool, double, bool) const override
    {
        return (travel ? "M204 T" : "M204 P") + std::to_string(acceleration);
    }
    std::string set_input_shaping(char /*axis*/, float damp, float freq, const std::string &type, bool disable) const override
    {
        std::ostringstream gcode;
        std::ostringstream params;
        if (!type.empty() && type != "Default" && type != "DAA") {
            params << " P\"" << type << "\"";
        }
        if (freq > 0.0f || disable) {
            params << " F" << std::fixed << std::setprecision(2) << freq;
        }
        if (damp > 0.0f || disable) {
            params << " S" << std::fixed << std::setprecision(3) << damp;
        }
        if (!params.str().empty()) {
            gcode << "M593" << params.str();
        }
        return gcode.str();
    }
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // RRF: M572 D<n> targets a specific extruder; a bare M572 applies to whatever tool is
        // currently selected and errors when there isn't one. Callers with no tool index keep
        // the historical D0 rather than the bare form: PA would otherwise depend on
        // tool-selection state for every RRF user, none of whom are asking for IMEX.
        std::ostringstream gcode;
        gcode << "M572 D" << (tool >= 0 ? tool : 0) << " S" << std::setprecision(4) << pa << "; Override pressure advance value\n";
        return gcode.str();
    }
};

class RepetierDialect : public FirmwareDialect
{
public:
    std::string set_tower_acceleration(unsigned int acceleration, bool, double) const override
    {
        return set_acceleration(acceleration, false, false, 0, false) + "\n" + set_acceleration(acceleration, true, false, 0, false);
    }
    bool supports_separate_travel_acceleration() const override { return true; }
    std::string set_acceleration(unsigned int acceleration, bool travel, bool, double, bool) const override
    {
        const std::string value = std::to_string(acceleration);
        std::string       gcode;
        gcode += travel ? "M202 X" : "M201 X";
        gcode += value;
        gcode += " Y";
        gcode += value;
        return gcode;
    }
    std::string set_jerk_xy(double jerk, const JerkLimits &limits) const override
    {
        // Repetier uses M207 for temporary Jerk and combines X/Y into a single 'X' parameter.
        double jerk_xy = jerk;
        // Clamp against the X machine limit
        if (limits.x > 0 && jerk_xy > limits.x)
            jerk_xy = limits.x;
        // Clamp against the Y machine limit as well to be safe
        if (limits.y > 0 && jerk_xy > limits.y)
            jerk_xy = limits.y;
        // Output the lowest safe limit using ONLY the X parameter
        std::ostringstream gcode;
        gcode << "M207 X" << jerk_xy;
        return gcode.str();
    }
    std::string set_pressure_advance(double pa, int /*tool*/) const override
    {
        // Repetier M233: X is quadratic (K), Y is linear (L).
        // Applying the value to both parameters simultaneously.
        std::ostringstream gcode;
        gcode << "M233 X" << std::setprecision(4) << pa << " Y" << std::setprecision(4) << pa << " ; Override pressure advance value\n";
        return gcode.str();
    }
};

class Marlin2Dialect : public MarlinDialect
{
public:
    bool supports_input_shaping() const override { return true; }
    bool writes_machine_limits() const override { return true; }
    std::string set_machine_limits(const MachineLimits &l) const override
    {
        // New Marlin uses M204 P[print] R[retract] T[travel]
        return max_acceleration_and_speed(l, 1) +
               format_line("M204 P%d R%d T%d ; sets acceleration (P, T) and retract acceleration (R), mm/sec^2\n",
                           int(l.acceleration_extruding + 0.5), int(l.acceleration_retracting + 0.5), int(l.acceleration_travel + 0.5)) +
               marlin_jerk_limits(l);
    }
    bool supports_separate_travel_acceleration() const override { return true; }
    std::string set_acceleration(unsigned int acceleration, bool travel, bool, double, bool) const override
    {
        return (travel ? "M204 T" : "M204 P") + std::to_string(acceleration);
    }
    bool supports_junction_deviation() const override { return true; }
    std::string set_junction_deviation(double junction_deviation) const override
    {
        std::ostringstream gcode;
        gcode << "M205 J" << std::fixed << std::setprecision(3) << junction_deviation;
        return gcode.str();
    }
    std::string set_input_shaping(char axis, float damp, float freq, const std::string & /*type*/, bool disable) const override
    {
        std::ostringstream gcode;
        std::ostringstream params;
        if (axis != 'A') {
            params << " " << axis;
        }
        if (freq > 0.0f || disable) {
            params << " F" << std::fixed << std::setprecision(2) << freq;
        }
        if (damp > 0.0f || disable) {
            params << " D" << std::fixed << std::setprecision(3) << damp;
        }
        if (!params.str().empty()) {
            gcode << "M593" << params.str();
        }
        return gcode.str();
    }
    std::string set_pressure_advance(double pa, int tool) const override
    {
        // Marlin 2.x supports T parameter for per-extruder LA
        std::ostringstream gcode;
        gcode << "M900 K" << std::setprecision(4) << pa;
        if (tool >= 0)
            gcode << " T" << tool;
        gcode << "; Override pressure advance value\n";
        return gcode.str();
    }
    std::string set_power_loss_recovery(bool enable) const override { return std::string("M413 S") + (enable ? "1" : "0"); }
};

class MarlinLegacyDialect : public MarlinDialect
{
public:
    bool writes_machine_limits() const override { return true; }
    std::string set_machine_limits(const MachineLimits &l) const override
    {
        // Legacy Marlin should export travel acceleration the same as printing acceleration.
        const int travel = int(l.acceleration_extruding + 0.5);
        return max_acceleration_and_speed(l, 1) +
               format_line("M204 P%d R%d T%d\n", int(l.acceleration_extruding + 0.5), int(l.acceleration_retracting + 0.5), travel) +
               marlin_jerk_limits(l);
    }
    std::string set_input_shaping(char, float, float, const std::string &, bool) const override
    {
        throw std::runtime_error(_u8L("Input shaping is not supported by Marlin < 2.1.2.\nCheck your firmware version and update your G-code flavor to ´Marlin 2´."));
    }
};

class RepRapSprinterDialect : public FirmwareDialect
{
public:
    std::string disable_pressure_advance(int tool) const override { return m572_pressure_advance_off(tool); }
    std::string set_extruder_motor_current(int current) const override { return m906_motor_current(current); }
};

class TeacupDialect : public FirmwareDialect
{
    bool waits_with_m116() const override { return true; }
};

// What Mach3 and Machinekit share: temperatures and fan speeds take P.
class MachDialect : public FirmwareDialect
{
    char temperature_letter() const override { return 'P'; }

public:
    std::string set_fan(unsigned int speed) const override
    {
        if (speed == 0)
            return "M106 S0";
        std::ostringstream gcode;
        gcode << "M106 P" << static_cast<unsigned int>(255.5 * speed / 100.0);
        return gcode.str();
    }
};

class Mach3Dialect : public MachDialect
{
public:
    bool resets_e() const override { return false; }
    bool sets_extrusion_mode() const override { return false; }
};

class MachinekitDialect : public MachDialect
{
public:
    std::string firmware_retract() const override { return "G22"; }
    std::string firmware_unretract() const override { return "G23"; }
    bool        sets_extrusion_mode() const override { return false; }
    std::string end_of_program() const override { return "M2"; }
};

class SailfishDialect : public FirmwareDialect
{
    bool waits_for_temperature() const override { return false; }

public:
    std::string tool_change_prefix() const override { return "M108 T"; }
    bool        sets_extrusion_mode() const override { return false; }
    bool        takes_progress() const override { return true; }
    std::string set_fan(unsigned int speed) const override { return speed == 0 ? "M127" : "M126"; }
    bool        resets_e() const override { return false; }
};

// Sailfish's commands, and the extruder turned off and on around retractions.
class MakerWareDialect : public SailfishDialect
{
public:
    std::string extruder_off() const override { return "M103"; }
    std::string extruder_on() const override { return "M101"; }
    std::string tool_change_prefix() const override { return "M135 T"; }
    bool        sets_units_and_positioning() const override { return false; }
};

class NoExtrusionDialect : public FirmwareDialect
{
public:
    bool sets_extrusion_mode() const override { return false; }
};

} // namespace

const FirmwareDialect &firmware_dialect(GCodeFlavor flavor)
{
    static const FirmwareDialect       generic;
    static const KlipperDialect        klipper;
    static const RepRapFirmwareDialect reprap_firmware;
    static const RepRapSprinterDialect reprap_sprinter;
    static const RepetierDialect       repetier;
    static const Marlin2Dialect        marlin2;
    static const MarlinLegacyDialect   marlin_legacy;
    static const TeacupDialect         teacup;
    static const Mach3Dialect          mach3;
    static const MachinekitDialect     machinekit;
    static const SailfishDialect       sailfish;
    static const MakerWareDialect      makerware;
    static const NoExtrusionDialect    no_extrusion;
    switch (flavor) {
    case gcfTeacup: return teacup;
    case gcfMach3: return mach3;
    case gcfMachinekit: return machinekit;
    case gcfSailfish: return sailfish;
    case gcfMakerWare: return makerware;
    case gcfNoExtrusion: return no_extrusion;
    case gcfMarlinLegacy: return marlin_legacy;
    case gcfKlipper: return klipper;
    case gcfRepRapFirmware: return reprap_firmware;
    case gcfRepRapSprinter: return reprap_sprinter;
    case gcfRepetier: return repetier;
    case gcfMarlinFirmware: return marlin2;
    default: return generic;
    }
}

const FirmwareDialect &firmware_dialect(GCodeFlavor flavor, const Machine &machine)
{
    return machine.is_bambu() ? bambu_dialect(flavor) : firmware_dialect(flavor);
}

} // namespace Slic3r
