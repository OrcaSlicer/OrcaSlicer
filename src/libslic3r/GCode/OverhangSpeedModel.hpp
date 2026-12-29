#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/CurveModel.hpp"

namespace Slic3r {

class DynamicPrintConfig;
class ModelConfig;

enum class OverhangSpeedUnit {
    // Percent of the speed the wall prints at without the overhang.
    Percent,
    MillimetersPerSecond,
};

// One nozzle variant's value of the overhang speed model: points "x,y" separated by ';'. x is the overhang, the part of
// the wall line width that is unsupported, in %, above 0 and up to 100, where the last point must be. y is the speed
// there: in % of the wall speed when it ends in '%', otherwise in mm/s, one unit for all points. The point at 0% is
// not saved: it is the speed of the wall itself. A blank value has no points; the separate overhang speeds apply then:
// those of the five ranges and the 100% one.
struct OverhangSpeedCurve
{
    OverhangSpeedUnit   unit = OverhangSpeedUnit::Percent;
    std::vector<double> x;
    std::vector<double> y;
};

// Reads a saved value. Returns nullptr on success, a blank value included, otherwise the message of the first error,
// with point set to the zero-based index of the entry it refers to, or -1, and curve unchanged.
const char* read_overhang_speed_curve(const std::string& value, OverhangSpeedCurve& curve, int& point);

// The message for a saved value that does not read, translated, with the row of the editor's table and the entry it
// refers to. Empty for a value that reads, a blank value included.
std::string overhang_speed_curve_error(const std::string& value);

// Points of the PCHIP curve through (0, anchor) and the points of the curve, from 0% to 100%, close enough together
// that the polyline through them stays within tolerance (in the curve's unit) of the curve, unless that needs samples
// closer than 1/1024 of the distance between two points, or two points are a few ULPs apart. They include every point
// of the curve. The curve must have been read without error.
std::vector<std::pair<double, double>> sample_overhang_speed_curve(const OverhangSpeedCurve& curve, double anchor,
                                                                   double tolerance);

// The curves of the saved values a slice meets, each read once and sampled once for the speed it starts from.
class OverhangSpeedCurves
{
public:
    struct Samples
    {
        OverhangSpeedUnit                      unit = OverhangSpeedUnit::Percent;
        // From 0% to the last point at 100%: overhang in %, speed in the unit of the curve.
        std::vector<std::pair<double, double>> points;
        // The overhang of the curve's point before the one at 100%, or 0.
        double                                 last_span_start = 0.;
    };

    // The samples of the curve of a saved value, from 100% at 0% in %, or from wall_speed in mm/s. Only the point at 0%
    // for a blank value, and none in mm/s for a wall speed that is not finite. Valid until the next call. Throws
    // Slic3r::SlicingError, naming the row of the editor's table, for a value that does not read.
    const Samples& samples(const std::string& value, double wall_speed);

private:
    std::map<std::string, OverhangSpeedCurve> m_curves;
    Samples                                   m_no_samples;
    // By value and the speed at 0%.
    std::map<std::pair<std::string, double>, Samples> m_samples;
};

// The saved value of a curve with the shape the five overhang speed ranges give a nozzle variant: their targets at
// 10%, 25%, 50%, 75% and 87%, the bridge speed at 100% (or, with the slowdown for curled perimeters, the 87% target),
// and a point at the wall speed where readings stop counting as slicing inaccuracy (supported_limit, in %), if that
// is below 10% and the 0-10% speed is set. A target below 0.5mm/s, such as 0, is the wall speed, as slicing reads it;
// one in % that needs a wall speed to tell counts as set. The curve takes the unit of most set
// targets; wall_speed converts the others. Empty when that needs a wall speed and none is known.
// Where overhang walls are detected, they are the walls at 100%: overhang_wall_speed is the wall speed their separate
// speeds refer to, 0 when unknown, and the point at 100% is totally_speed, at most overhang_wall_speed, if it is above
// 0, otherwise the bridge speed. Either is at most wall_speed, and with the slowdown for curled perimeters the 87%
// target at the lower of the two wall speeds.
std::string overhang_speed_curve_from_ranges(const std::array<FloatOrPercent, 5>& speeds, double bridge_speed,
                                             bool slowdown_for_curled_perimeters, double wall_speed,
                                             double supported_limit, const FloatOrPercent& totally_speed = {},
                                             std::optional<double> overhang_wall_speed = std::nullopt);

// The overhang in mm a supported wall can read. A wall and the contours of the layer below it are simplified
// separately: the wall by the resolution, or by Arachne within the maximum wall deviation if that is larger, and the
// contours when slicing by 0.0025mm (see params_base.resolution in PrintObjectSlice.cpp). Slicing skips that at the
// finest resolutions, where the 0.0025mm still counts as a small margin, as the tooltip says.
double overhang_contour_error(double resolution, bool arachne, double wall_maximum_deviation);

// That overhang in % of the line width of an outer wall printed with a nozzle of nozzle_diameter, as slicing sizes it;
// 0 when the width is automatic and the nozzle is not known.
double overhang_speed_supported_limit(const DynamicPrintConfig& config, double nozzle_diameter);

// The curve of overhang_speed_curve_from_ranges() for one nozzle variant, a column of the print settings, with its
// outer wall speed as the wall speed, and the inner one for overhang walls. A column the settings do not have takes
// their first.
std::string overhang_speed_curve_from_config(const DynamicPrintConfig& config, size_t column, double supported_limit);

// The curve Reset to defaults loads: that of overhang_speed_curve_from_config() with the overhang speeds of parent
// and the other settings of config, so that a range at the wall speed, or a speed in %, follows the variant's own wall
// speed, and the curve ends at its own bridge speed where parent sets no 100% overhang speed.
std::string overhang_speed_default_curve(const DynamicPrintConfig& config, const DynamicPrintConfig& parent,
                                         size_t column, double supported_limit);

// The overhang speed model of a variant once its flag turns on or off. On, an empty model starts from ranges, the curve
// of the separate overhang speeds, which start remembers; one that does not read is left for the editor to show. Off, a
// model that is still the curve it started from is empty again, and so is one that is the curve the ranges give now
// where saved, the model saved, is empty (an undo brings the curve back but not start): trying the check box leaves the
// settings as they were. The model saved stays.
std::string overhang_speed_model_for_flag(const std::string& model, bool on, const std::string& ranges,
                                          std::string& start, const std::string& saved);

// Edits the overhang speed models that an object overrides those of the process with, or a part or a height range those
// of its object, and tells whether the override changed. Strings have no nil entry, so an override holds the models of
// all variants: edit gets those the object has, and the process's for the others. An override with one model has it for
// all variants, as in slicing. An override that ends up equal to the process's models is dropped, because it would not
// follow them.
bool edit_overhang_speed_model_override(ModelConfig& object, const ConfigOptionStrings& process,
                                        const std::function<void(std::vector<std::string>&)>& edit);

// The editing rules of one nozzle variant's curve. Its rows start with the point at 0% overhang, which shows the wall
// speed: 100 in %, wall_speed in mm/s. That point is locked and is not saved.
class OverhangSpeedModel : public CurveModel
{
public:
    // value: the saved value of the variant. wall_speed: its outer wall speed in mm/s, or 0 when unknown, which
    // places the point at 0% in mm/s and converts units. defaults: the saved value that Reset to defaults loads; when
    // blank, or in another unit with no known wall speed, it loads an empty model, which slices with the separate
    // speeds. A model of a blank value is in their unit, so that a reset saves them as they are.
    explicit OverhangSpeedModel(const std::string& value = {}, double wall_speed = 0.0,
                                const std::string& defaults = {});

    OverhangSpeedUnit unit() const { return m_unit; }
    double            wall_speed() const { return m_wall_speed; }
    // The speed of the point at 0% in the unit of the model.
    double            anchor() const;
    // Also after a unit switch, and from the start for a saved value that slicing rejects but the rows do not show,
    // such as one with points in both units, so that saving rewrites it from the rows.
    bool              is_modified() const override;
    // The saved value of the accepted rows: the value read while the model is not modified.
    std::string       value() const;
    // Converts rows to the unit through the wall speed and makes it the unit of the model. A point an earlier
    // conversion gave gets back the speed it had before, which rounding would change. Fails, changing nothing, when
    // the wall speed is unknown or a row does not hold numbers.
    bool              convert_rows(Rows& rows, OverhangSpeedUnit unit);

    // The unit.
    int         rows_mode() const override { return int(m_unit); }

    const char* validate_points(const std::vector<double>& x, const std::vector<double>& y, int& row) const override;
    std::string format_point_number(double value) const override;
    // Counting the point at 0%, which a saved value leaves out.
    static constexpr size_t maximum_points = 50;
    size_t maximum_point_count() const override { return maximum_points; }
    CurveView fitted_view(const std::vector<double>& x, const std::vector<double>& y) const override;
    CurveViewLimits view_limits() const override;
    std::array<const char*, 2> csv_column_names() const override { return {"overhang", "speed"}; }
    CurveView drag_bounds(int row, const std::vector<double>& x, const std::vector<double>& y,
                          const CurveView& view) const override;
    Rows default_rows() const override;
    Rows seed_rows() const override;
    const char* empty_message() const override;

    // The largest speed a point may have.
    static double maximum_speed(OverhangSpeedUnit unit);

protected:
    // So that a saved value pastes: adds the point at 0% it leaves out, and reads speeds in % in either unit. As in
    // slicing, either all speeds end with % or none.
    const char* complete_points(Rows& rows, int& row) const override;
    void set_rows_mode(int mode) override { m_unit = OverhangSpeedUnit(mode); }

private:
    OverhangSpeedModel(std::pair<std::vector<std::string>, OverhangSpeedUnit> parameters, const std::string& value,
                       double wall_speed, std::string defaults);
    // The text of the speed of the point at 0%.
    std::string anchor_text() const;
    // Converts the text of a speed to the unit, from the other one. Fails, changing nothing, when the wall speed is
    // unknown or the text is not a number.
    bool        convert_speed(std::string& speed, OverhangSpeedUnit unit) const;

    OverhangSpeedUnit m_unit;
    OverhangSpeedUnit m_initial_unit;
    double            m_wall_speed;
    std::string       m_value;
    std::string       m_defaults;
    // In mm/s with no known wall speed, the point at 0% takes the speed of the first saved point, or of the defaults.
    std::string       m_fallback_anchor;
    // The points the conversions to each unit gave, with the texts of the speeds they converted. An undo can go back
    // to either unit.
    std::map<OverhangSpeedUnit, std::map<std::pair<double, double>, std::string>> m_converted_from;
    bool              m_value_readable = true;
};

} // namespace Slic3r
