#pragma once

#include "../PrintConfig.hpp"

#include <cstddef>
#include <functional>
#include <string>

namespace Slic3r {

struct Machine;

// How one firmware spells the commands the G-code writer emits. The base class spells the generic form;
// a firmware whose commands differ has its own class. Dialects hold no state: the writer keeps what it
// has written and passes the values in, and adds the optional comment and the newline where a command
// returns neither.
class FirmwareDialect
{
public:
    virtual ~FirmwareDialect() = default;

    // Pressure advance pa (not negative) for tool, or -1 when the caller names none; the whole line.
    virtual std::string set_pressure_advance(double pa, int tool) const;
    // Turn power-loss recovery on or off, without comment or newline; empty when the firmware has no command for it.
    virtual std::string set_power_loss_recovery(bool enable) const;

    // Whether travel moves get their own acceleration, apart from printing moves.
    virtual bool supports_separate_travel_acceleration() const;
    // Set the printing acceleration, or the travel acceleration where supports_separate_travel_acceleration(),
    // without the trailing comment or newline. Klipper's accel_to_decel options and the comment switch are passed
    // for the firmware that writes them.
    virtual std::string set_acceleration(unsigned int acceleration, bool travel, bool accel_to_decel_enable,
                                         double accel_to_decel_factor, bool comments) const;
    // Set the XY jerk, clamped to the machine's limits (0: none), without comment or newline.
    struct JerkLimits
    {
        double x;
        double y;
        double z;
        double e;
    };
    virtual std::string set_jerk_xy(double jerk, const JerkLimits &limits) const;
    // Whether one command sets acceleration and jerk together (set_accel_and_jerk).
    virtual bool sets_acceleration_and_jerk_together() const;
    // Set acceleration (0: leave) and jerk (0: leave) in one command, without comment or newline.
    virtual std::string set_accel_and_jerk(unsigned int acceleration, double jerk, bool accel_to_decel_enable,
                                           double accel_to_decel_factor) const;
    // Whether the firmware takes a junction deviation, and its command, without comment or newline.
    virtual bool supports_junction_deviation() const;
    virtual std::string set_junction_deviation(double junction_deviation) const;
    // Input shaping for axis ('A': all) with type ("Default": the firmware's own), without comment or
    // newline; disable turns it off. Throws where the firmware has no input shaping.
    virtual std::string set_input_shaping(char axis, float damp, float freq, const std::string &type, bool disable) const;
    // Whether the firmware takes input shaping, and whether one command shapes every axis (no per-axis lines).
    virtual bool supports_input_shaping() const;
    virtual bool shapes_all_axes_at_once() const;

    // The machine limits a print starts with, in mm and seconds.
    struct MachineLimits
    {
        double acceleration_x, acceleration_y, acceleration_z, acceleration_e;
        double speed_x, speed_y, speed_z, speed_e;
        double acceleration_extruding, acceleration_retracting, acceleration_travel;
        double jerk_x, jerk_y, jerk_z, jerk_e;
    };
    // Whether the firmware takes machine limits from the G-code, and the lines that set them, each ending in a newline.
    virtual bool writes_machine_limits() const;
    virtual std::string set_machine_limits(const MachineLimits &limits) const;

    // Set the nozzle temperature of tool (-1: the current one), waiting for it when wait is set and the firmware can;
    // the whole lines, with comment (a default one when comment is empty). Empty when the firmware cannot wait.
    virtual std::string set_temperature(unsigned int temperature, bool wait, int tool, std::string comment) const;
    // Set the part cooling fan to speed percent (0: off), without comment or newline.
    virtual std::string set_fan(unsigned int speed) const;

    // Firmware retraction and unretraction, without comment or newline.
    virtual std::string firmware_retract() const;
    virtual std::string firmware_unretract() const;
    // A command turning the extruder off after a retraction and on before an unretraction, without comment or
    // newline; empty where the firmware has none.
    virtual std::string extruder_off() const;
    virtual std::string extruder_on() const;
    // Whether the firmware takes G92 E0 to reset the extruder position.
    virtual bool resets_e() const;
    // Whether relative extrusion needs G92 E0 at each layer to keep floating point accuracy.
    virtual bool needs_e_reset_each_layer_with_relative_e() const;

    // What comes before the tool number in a tool change command.
    virtual std::string tool_change_prefix() const;
    // The command that changes to filament on nozzle (-1: no particular nozzle), without comment or newline.
    virtual std::string tool_change(unsigned int filament_id, int nozzle_id) const;
    // Whether a printer with one extruder and several filaments names the next filament with a tool change
    // command; otherwise its change G-code loads it.
    virtual bool changes_tool_for_filaments_on_one_extruder() const;

    // Whether a print starts by setting millimetres and absolute positioning (G21, G90), and the extrusion mode
    // (M82 or M83).
    virtual bool sets_units_and_positioning() const;
    virtual bool sets_extrusion_mode() const;
    // The command ending the program, without comment or newline; empty where the firmware has none.
    virtual std::string end_of_program() const;
    // Whether the firmware takes its print progress (M73) from the slicer.
    virtual bool takes_progress() const;

    // Labelling objects so the printer can skip them. label_mask gives the machine's encoding of the labels,
    // and outline the object's outline; each is worked out only when a firmware that writes it asks.
    using LazyText = std::function<std::string()>;
    // Whether the firmware defines the objects at the start of the print, and one object's definition, whole lines.
    virtual bool defines_objects() const;
    virtual std::string define_object(const std::string &name, size_t unique_id, double center_x, double center_y, const LazyText &outline) const;
    // The lines before and after an object's moves; empty where the firmware does not label objects.
    virtual std::string start_object(size_t label_id, const std::string &name, size_t unique_id, const LazyText &label_mask) const;
    virtual std::string end_object(size_t label_id, const std::string &name) const;
    // The lines around a layer's own moves (a timelapse) that name the objects on it (ids, comma separated),
    // so skipping an object skips them too; empty where the firmware has none.
    virtual std::string start_layer_objects(int layer, const std::string &ids, const LazyText &label_mask) const;
    virtual std::string end_layer_objects(int layer, const std::string &ids) const;

    // The commands the wipe tower writers spell. They are the flavor's own: no tower command has a Bambu form, so
    // BambuDialect forwards none of them and callers take firmware_dialect(flavor). Each is without comment or
    // newline, and empty where the firmware has none.
    // Finish the queued moves. Klipper acts on a command the moment it parses it, so a zero-second dwell does not
    // synchronize there and M400 does.
    virtual std::string flush_planner_queue() const;
    // Pause for seconds. Klipper's G4 reads only P, in milliseconds.
    virtual std::string dwell(float seconds) const;
    // Whether the tower flushes the planner queue at a tool change boundary; on Klipper M400 there only stalls the
    // toolhead over the tower. The flushes that guard a following command stay either way.
    virtual bool flushes_planner_before_tool_change() const;
    // Back up and restore the active speed override.
    virtual std::string backup_speed_override() const;
    virtual std::string restore_speed_override() const;
    // Turn pressure advance off for tool.
    virtual std::string disable_pressure_advance(int tool) const;
    // Set the extruder motor current.
    virtual std::string set_extruder_motor_current(int current) const;
    // Set the acceleration the Type 1 tower writes for itself. It differs from set_acceleration(): Klipper without
    // accel_to_decel writes M204 S, where set_acceleration() writes SET_VELOCITY_LIMIT, and Repetier sets the
    // travel acceleration (M202) with the printing one (M201). Aligning the two changes the tower's G-code.
    virtual std::string set_tower_acceleration(unsigned int acceleration, bool accel_to_decel_enable, double accel_to_decel_factor) const;

private:
    // How set_temperature() is spelled: whether the firmware can wait for a temperature from the G-code, whether
    // it waits with a separate M116 instead of M109, the command that sets a temperature without waiting, and the
    // letters of the temperature and of the tool.
    virtual bool        waits_for_temperature() const { return true; }
    virtual bool        waits_with_m116() const { return false; }
    virtual const char *set_temperature_command() const { return "M104"; }
    virtual char        temperature_letter() const { return 'S'; }
    virtual char        temperature_tool_letter() const { return 'T'; }
};

// Klipper's accel_to_decel limit for acceleration, appended to its SET_VELOCITY_LIMIT command: the legacy
// ACCEL_TO_DECEL and the MINIMUM_CRUISE_RATIO that replaced it.
void append_klipper_accel_to_decel(std::string &gcode, unsigned int acceleration, double accel_to_decel_factor);

// The dialect of a flavor. Callers without a machine (the cooling buffer, the fan mover, the G-code
// processor) get the flavor's own spelling; a family's overrides need the machine.
const FirmwareDialect &firmware_dialect(GCodeFlavor flavor);
// The dialect of a flavor on a machine: a family's command overrides layered on the flavor's dialect.
const FirmwareDialect &firmware_dialect(GCodeFlavor flavor, const Machine &machine);

} // namespace Slic3r
