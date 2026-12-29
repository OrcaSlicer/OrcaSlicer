#include "OverhangSpeedModel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <boost/algorithm/string/trim.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/CurveModel.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/GCode/PchipInterpolatorHelper.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/format.hpp"

namespace Slic3r {
namespace {

constexpr double maximum_overhang = 100.;
// Edited and generated coordinates have two decimals.
constexpr double coordinate_step = 0.01;
// Keeps samples at least 1/1024 of the span between two points apart, also for a tolerance of 0. Only tolerances of a
// few thousandths of the unit can be missed at that bound.
constexpr int maximum_bisections = 10;
// How far slicing samples may stray from a curve in its unit: 0.25mm/s, and 0.05% of the wall speed, which is 0.25mm/s
// at 500mm/s. The speeds of a path differ by whole mm/s.
constexpr double percent_sample_tolerance = 0.05;
constexpr double speed_sample_tolerance   = 0.25;
// The samples slicing keeps at most. A curve in mm/s starts from the wall speed, which the volumetric limit can make
// another one for every line width.
constexpr size_t maximum_kept_samples = 256;

// xgettext:no-c-format, no-boost-format
const char* mixed_units_message() { return L("All speeds must be in % or all in mm/s."); }

const char* finite_number_message() { return L("Enter a finite number in each cell."); }

const char* wall_point_message()
{
    // xgettext:no-c-format, no-boost-format
    return L("The first point is the wall speed at 0% overhang and cannot be changed.");
}

// Whether the text of an overhang is that of the point at 0%, which is the wall speed and is not saved.
bool is_wall_point(const std::string& overhang)
{
    double x;
    return CurveModel::read_number(overhang, x) && x == 0.;
}

std::string format_coordinate(double value)
{
    double rounded = value;
    CurveModel::read_number(float_to_string_decimal_point(value, 2), rounded);
    return CurveModel::format_number(rounded == 0.0 ? 0.0 : rounded);
}

double round_coordinate(double value)
{
    double rounded = value;
    CurveModel::read_number(format_coordinate(value), rounded);
    return rounded;
}

// The bound of a coordinate on the two-decimal grid that does not cross the exact one.
double decimal_bound(double value, bool lower)
{
    constexpr double scale = 1. / coordinate_step;
    const double scaled = value * scale;
    if (!std::isfinite(scaled)) return value;
    // Discard one ULP of arithmetic roundoff so that an exact decimal bound does not move a step.
    const double ticks = std::nextafter(scaled, lower ? -std::numeric_limits<double>::infinity() :
                                                         std::numeric_limits<double>::infinity());
    return (lower ? std::ceil(ticks) : std::floor(ticks)) / scale;
}

// The non-blank entries of a saved value, trimmed.
std::vector<std::string> split_entries(const std::string& value)
{
    std::vector<std::string> entries;
    for (size_t start = 0; start <= value.size();) {
        size_t end = value.find(';', start);
        if (end == std::string::npos) end = value.size();
        std::string entry = boost::algorithm::trim_copy(value.substr(start, end - start));
        if (!entry.empty()) entries.push_back(std::move(entry));
        start = end + 1;
    }
    return entries;
}

// An entry's overhang and speed texts, trimmed, the speed without its '%'.
struct EntryText
{
    std::string x;
    std::string y;
    bool        percent = false;
    bool        two_fields = false;
};

EntryText split_entry(const std::string& entry)
{
    EntryText text;
    const size_t comma = entry.find(',');
    text.x = boost::algorithm::trim_copy(entry.substr(0, comma));
    if (comma == std::string::npos) return text;
    const size_t second = entry.find(',', comma + 1);
    text.two_fields = second == std::string::npos;
    const size_t length = second == std::string::npos ? std::string::npos : second - comma - 1;
    text.y = boost::algorithm::trim_copy(entry.substr(comma + 1, length));
    text.percent = !text.y.empty() && text.y.back() == '%';
    if (text.percent) {
        text.y.pop_back();
        boost::algorithm::trim_right(text.y);
    }
    return text;
}

// Checks the points from start on; the point before start, or 0% when start is 0, precedes them.
const char* check_points(OverhangSpeedUnit unit, const std::vector<double>& x, const std::vector<double>& y,
                         size_t start, int& row)
{
    double previous = start == 0 ? 0. : x[start - 1];
    for (size_t i = start; i < x.size(); ++i) {
        row = int(i);
        if (!std::isfinite(x[i]) || !std::isfinite(y[i])) return finite_number_message();
        if (start == 0 && i == 0 && x[i] == 0.) return wall_point_message();
        // xgettext:no-c-format, no-boost-format
        if (x[i] > maximum_overhang) return L("Overhangs must be at most 100%.");
        if (x[i] <= previous) return L("Overhangs must strictly increase.");
        if (y[i] <= 0.) return L("Speeds must be greater than 0.");
        if (y[i] > OverhangSpeedModel::maximum_speed(unit))
            // xgettext:no-c-format, no-boost-format
            return unit == OverhangSpeedUnit::Percent ? L("Speeds must be at most 1000%.") :
                                                        L("Speeds must be at most 2000 mm/s.");
        previous = x[i];
    }
    // A saved value, from start 0, leaves out the point at 0% that the editor's table counts.
    const size_t saved_offset = start == 0 ? 1 : 0;
    if (x.size() + saved_offset > OverhangSpeedModel::maximum_points) {
        row = int(OverhangSpeedModel::maximum_points - saved_offset);
        return L("The curve contains too many points.");
    }
    if (x.size() > start && x.back() != maximum_overhang) {
        row = int(x.size()) - 1;
        // xgettext:no-c-format, no-boost-format
        return L("The last overhang must be 100%.");
    }
    return nullptr;
}

// The rows the editor shows for a saved value, the point at 0% first, and the unit of the value: that of its first
// point, or for a blank value that of its defaults. A point in the other unit keeps its number, a third field is
// dropped, and so is a saved point at 0%; slicing rejects such a value, so the model counts it as modified and saving
// it from the editor gives all points the editor's unit.
std::pair<std::vector<std::string>, OverhangSpeedUnit> editor_parameters(const std::string& value,
                                                                         const std::string& defaults)
{
    const std::vector<std::string> entries = split_entries(value);
    if (entries.empty())
        return {{}, defaults.empty() ? OverhangSpeedUnit::Percent : editor_parameters(defaults, {}).second};
    const size_t first = is_wall_point(split_entry(entries.front()).x) ? 1 : 0;
    const OverhangSpeedUnit unit = split_entry(entries[std::min(first, entries.size() - 1)]).percent ?
                                       OverhangSpeedUnit::Percent : OverhangSpeedUnit::MillimetersPerSecond;
    // The point at 0% is filled in by the model, which knows the wall speed.
    std::vector<std::string> parameters{"0,"};
    for (size_t i = first; i < entries.size(); ++i) {
        const EntryText text = split_entry(entries[i]);
        parameters.push_back(text.x + "," + text.y);
    }
    return {std::move(parameters), unit};
}

} // namespace

const char* read_overhang_speed_curve(const std::string& value, OverhangSpeedCurve& curve, int& point)
{
    OverhangSpeedCurve result;
    point = -1;
    const std::vector<std::string> entries = split_entries(value);
    for (size_t i = 0; i < entries.size(); ++i) {
        point = int(i);
        const EntryText text = split_entry(entries[i]);
        if (!text.two_fields) return L("Each point must be an overhang and a speed separated by a comma.");
        double x, y;
        if (!CurveModel::read_number(text.x, x) || !CurveModel::read_number(text.y, y))
            return finite_number_message();
        const OverhangSpeedUnit unit = text.percent ? OverhangSpeedUnit::Percent :
                                                      OverhangSpeedUnit::MillimetersPerSecond;
        if (i == 0)
            result.unit = unit;
        else if (unit != result.unit)
            return mixed_units_message();
        result.x.push_back(x);
        result.y.push_back(y);
    }
    if (const char* error = check_points(result.unit, result.x, result.y, 0, point)) return error;
    point = -1;
    curve = std::move(result);
    return nullptr;
}

std::string overhang_speed_curve_error(const std::string& value)
{
    OverhangSpeedCurve curve;
    int point = -1;
    const char* error = read_overhang_speed_curve(value, curve, point);
    if (error == nullptr) return {};
    std::string message = _u8L(error);
    const std::vector<std::string> entries = split_entries(value);
    if (point >= 0 && point < int(entries.size())) {
        // The first row of the editor's table is the point at 0%, which a value that reads does not hold.
        const int row = is_wall_point(split_entry(entries.front()).x) ? point + 1 : point + 2;
        message = Slic3r::format(_u8L("Table row %d: %s"), row, message) + " [" + entries[point] + "]";
    }
    return message;
}

std::vector<std::pair<double, double>> sample_overhang_speed_curve(const OverhangSpeedCurve& curve, double anchor,
                                                                   double tolerance)
{
    std::vector<double> x{0.}, y{anchor};
    x.insert(x.end(), curve.x.begin(), curve.x.end());
    y.insert(y.end(), curve.y.begin(), curve.y.end());
    std::vector<std::pair<double, double>> samples{{x.front(), y.front()}};
    if (x.size() < 2) return samples;
    const PchipInterpolatorHelper pchip(x, y);
    // The chord of a span of the cubic errs by t(1 - t)(a + b t) at the fraction t of the span. Where it errs by at
    // most half the tolerance at a quarter and at three quarters, it errs by at most the tolerance anywhere.
    const double check = 0.5 * tolerance;
    struct Span { double x0, y0, x1, y1; int depth; };
    std::vector<Span> spans;
    for (size_t i = 1; i < x.size(); ++i) {
        spans.push_back({x[i - 1], y[i - 1], x[i], y[i], 0});
        while (!spans.empty()) {
            const Span span = spans.back();
            spans.pop_back();
            const auto chord_error = [&pchip, &span](double fraction) {
                const double at = span.x0 + fraction * (span.x1 - span.x0);
                return std::abs(pchip.interpolate(at) - (span.y0 + fraction * (span.y1 - span.y0)));
            };
            const double middle = 0.5 * (span.x0 + span.x1);
            // Points a few ULPs apart leave no room for a sample between them.
            if (span.depth < maximum_bisections && span.x0 < middle && middle < span.x1 &&
                (chord_error(0.25) > check || chord_error(0.75) > check)) {
                const double speed = pchip.interpolate(middle);
                spans.push_back({middle, speed, span.x1, span.y1, span.depth + 1});
                spans.push_back({span.x0, span.y0, middle, speed, span.depth + 1});
            } else {
                samples.emplace_back(span.x1, span.y1);
            }
        }
    }
    return samples;
}

const OverhangSpeedCurves::Samples& OverhangSpeedCurves::samples(const std::string& value, double wall_speed)
{
    auto curve = m_curves.find(value);
    if (curve == m_curves.end()) {
        OverhangSpeedCurve read;
        int point = -1;
        // Print::validate() reports such a value before slicing starts.
        if (read_overhang_speed_curve(value, read, point) != nullptr)
            throw Slic3r::SlicingError(
                // TRN %s is the reason the overhang speed model is invalid.
                Slic3r::format(_u8L("Overhang speed model: %s"), overhang_speed_curve_error(value)));
        curve = m_curves.emplace(value, std::move(read)).first;
    }
    const bool percent = curve->second.unit == OverhangSpeedUnit::Percent;
    // As of a path without flow; a NaN key would also match any other in the map.
    if (!percent && !std::isfinite(wall_speed)) {
        m_no_samples = Samples{};
        m_no_samples.unit = curve->second.unit;
        return m_no_samples;
    }
    const std::pair<std::string, double> key{value, percent ? 100. : wall_speed};
    auto found = m_samples.find(key);
    if (found == m_samples.end()) {
        if (m_samples.size() >= maximum_kept_samples)
            m_samples.clear();
        Samples samples;
        samples.unit = curve->second.unit;
        samples.points = sample_overhang_speed_curve(curve->second, key.second,
                                                     percent ? percent_sample_tolerance : speed_sample_tolerance);
        if (curve->second.x.size() > 1) samples.last_span_start = curve->second.x[curve->second.x.size() - 2];
        found = m_samples.emplace(key, std::move(samples)).first;
    }
    return found->second;
}

std::string overhang_speed_curve_from_ranges(const std::array<FloatOrPercent, 5>& speeds, double bridge_speed,
                                             bool slowdown_for_curled_perimeters, double wall_speed,
                                             double supported_limit, const FloatOrPercent& totally_speed,
                                             std::optional<double> overhang_wall_speed)
{
    // Slicing takes any speed above 0 here.
    const bool own_end_speed = overhang_wall_speed && totally_speed.value > 0.;
    const bool known_wall = std::isfinite(wall_speed) && wall_speed > 0.;
    // Slicing reads a target below 0.5mm/s as the wall speed, which needs no unit.
    const auto is_set = [&](const FloatOrPercent& speed) {
        if (!(speed.value > 0.)) return false;
        if (!speed.percent) return speed.value >= 0.5;
        return !known_wall || speed.value * wall_speed / 100. >= 0.5;
    };
    int percent = 0, absolute = 0;
    for (const FloatOrPercent& speed : speeds)
        if (is_set(speed)) ++(speed.percent ? percent : absolute);
    if (own_end_speed) ++(totally_speed.percent ? percent : absolute);
    const OverhangSpeedUnit unit = absolute > percent ? OverhangSpeedUnit::MillimetersPerSecond :
                                                        OverhangSpeedUnit::Percent;
    const auto wall = [&](double& out) {
        if (unit == OverhangSpeedUnit::Percent) out = 100.;
        else if (known_wall) out = wall_speed;
        else return false;
        return true;
    };
    const auto convert = [&](double value, bool value_percent, double& out) {
        if (value_percent == (unit == OverhangSpeedUnit::Percent)) out = value;
        else if (known_wall) out = value_percent ? value * wall_speed / 100. : value * 100. / wall_speed;
        else return false;
        return true;
    };
    const auto target = [&](const FloatOrPercent& speed, double& out) {
        return is_set(speed) ? convert(speed.value, speed.percent, out) : wall(out);
    };

    std::vector<std::pair<double, double>> points;
    double speed;
    if (is_set(speeds[0])) {
        // Without it the speed stays at the wall speed up to 10% anyway.
        const double limit = round_coordinate(supported_limit);
        if (limit > 0. && limit < 10.) {
            if (!wall(speed)) return {};
            points.emplace_back(limit, speed);
        }
    }
    if (!target(speeds[0], speed)) return {};
    points.emplace_back(10., speed);
    const std::array<double, 4> overhangs{25., 50., 75., 87.};
    for (size_t i = 0; i < overhangs.size(); ++i) {
        if (!target(speeds[i + 1], speed)) return {};
        points.emplace_back(overhangs[i], speed);
    }
    // A fully unsupported wall prints at the bridge speed, or an overhang wall at the 100% speed if that is set, but
    // never faster than the wall speed. The slowdown for curled perimeters limits an overhang wall to the 87% target,
    // and prints an ordinary wall at it.
    double end_speed;
    if (!wall(end_speed)) return {};
    if (slowdown_for_curled_perimeters) end_speed = std::min(end_speed, points.back().second);
    if (overhang_wall_speed || !slowdown_for_curled_perimeters) {
        double unsupported_speed = bridge_speed;
        const double own_wall_speed = overhang_wall_speed.value_or(0.);
        if (std::isfinite(own_wall_speed) && own_wall_speed > 0.) {
            // The separate speeds of an overhang wall are limited by its own wall speed and 87% target.
            if (own_end_speed)
                unsupported_speed = std::min(totally_speed.get_abs_value(own_wall_speed), own_wall_speed);
            const double curled_speed = speeds.back().get_abs_value(own_wall_speed);
            if (slowdown_for_curled_perimeters)
                unsupported_speed = std::min(unsupported_speed, curled_speed < 0.5 ? own_wall_speed : curled_speed);
        } else if (own_end_speed) {
            if (totally_speed.percent) return {};
            unsupported_speed = totally_speed.value;
        }
        if (!convert(unsupported_speed, false, speed)) return {};
        end_speed = std::min(end_speed, speed);
    }
    points.emplace_back(100., end_speed);

    std::string value;
    for (const auto& [overhang, point_speed] : points) {
        if (!value.empty()) value += ';';
        const double clamped = std::clamp(point_speed, coordinate_step, OverhangSpeedModel::maximum_speed(unit));
        value += format_coordinate(overhang) + "," + format_coordinate(clamped) +
                 (unit == OverhangSpeedUnit::Percent ? "%" : "");
    }
    return value;
}

double overhang_contour_error(double resolution, bool arachne, double wall_maximum_deviation)
{
    return (arachne ? std::max(resolution, wall_maximum_deviation) : resolution) + 0.0025;
}

double overhang_speed_supported_limit(const DynamicPrintConfig& config, double nozzle_diameter)
{
    const double error = overhang_contour_error(
        config.opt_float("resolution"),
        config.opt_enum<PerimeterGeneratorType>("wall_generator") == PerimeterGeneratorType::Arachne,
        config.opt_float("wall_maximum_deviation"));
    // As PrintRegion::flow() sizes an outer wall.
    const auto* width = config.option<ConfigOptionFloatOrPercent>("outer_wall_line_width");
    if (width->value == 0.)
        width = config.option<ConfigOptionFloatOrPercent>("line_width");
    const double line_width = !width->percent && width->value <= 0. ?
                                  Flow::auto_extrusion_width(frExternalPerimeter, float(nozzle_diameter)) :
                                  width->get_abs_value(nozzle_diameter);
    return line_width > 0. ? 100. * error / line_width : 0.;
}

// The options of the five overhang speed ranges.
static const std::array<const char*, 5> overhang_range_keys{"overhang_0_4_speed", "overhang_1_4_speed",
                                                            "overhang_2_4_speed", "overhang_3_4_speed",
                                                            "overhang_4_4_speed"};

std::string overhang_speed_curve_from_config(const DynamicPrintConfig& config, size_t column, double supported_limit)
{
    // As GCode.cpp reads them for a wall printed with this nozzle variant. An overhang wall is no outer wall there.
    std::optional<double> overhang_wall_speed;
    if (config.opt_bool("detect_overhang_wall"))
        overhang_wall_speed = config.option<ConfigOptionFloatsNullable>("inner_wall_speed")->get_at(column);
    std::array<FloatOrPercent, 5> speeds;
    for (size_t i = 0; i < overhang_range_keys.size(); ++i)
        speeds[i] = config.option<ConfigOptionFloatsOrPercentsNullable>(overhang_range_keys[i])->get_at(column);
    return overhang_speed_curve_from_ranges(
        speeds, config.option<ConfigOptionFloatsNullable>("bridge_speed")->get_at(column),
        config.option<ConfigOptionBoolsNullable>("slowdown_for_curled_perimeters")->get_at(column) != 0,
        config.option<ConfigOptionFloatsNullable>("outer_wall_speed")->get_at(column), supported_limit,
        config.option<ConfigOptionFloatsOrPercentsNullable>("overhang_totally_speed")->get_at(column),
        overhang_wall_speed);
}

std::string overhang_speed_default_curve(const DynamicPrintConfig& config, const DynamicPrintConfig& parent,
                                         size_t column, double supported_limit)
{
    DynamicPrintConfig defaults = config;
    t_config_option_keys keys(overhang_range_keys.begin(), overhang_range_keys.end());
    keys.emplace_back("overhang_totally_speed");
    defaults.apply_only(parent, keys, true);
    return overhang_speed_curve_from_config(defaults, column, supported_limit);
}

std::string overhang_speed_model_for_flag(const std::string& model, bool on, const std::string& ranges,
                                          std::string& start, const std::string& saved)
{
    if (on) {
        if (!model.empty()) return model;
        start = ranges;
        return ranges;
    }
    const std::string from = std::move(start);
    start.clear();
    if (model == saved) return model;
    return (!from.empty() && model == from) || (saved.empty() && model == ranges) ? std::string() : model;
}

bool edit_overhang_speed_model_override(ModelConfig& object, const ConfigOptionStrings& process,
                                        const std::function<void(std::vector<std::string>&)>& edit)
{
    const auto* own = dynamic_cast<const ConfigOptionStrings*>(object.option("overhang_speed_model"));
    std::vector<std::string> models = process.values;
    // An object's one model is for every variant, as in slicing: get_at() returns it for each column.
    for (size_t column = 0; own != nullptr && column < models.size(); ++column)
        if (column < own->size() || own->size() == 1)
            models[column] = own->get_at(column);
    const std::vector<std::string> before = models;
    edit(models);
    if (models == before && (own == nullptr || models != process.values)) return false;
    if (models == process.values)
        object.erase("overhang_speed_model");
    else
        object.set_key_value("overhang_speed_model", new ConfigOptionStrings(models));
    return true;
}

OverhangSpeedModel::OverhangSpeedModel(const std::string& value, double wall_speed, const std::string& defaults)
    : OverhangSpeedModel(editor_parameters(value, defaults), value, wall_speed, defaults)
{}

OverhangSpeedModel::OverhangSpeedModel(std::pair<std::vector<std::string>, OverhangSpeedUnit> parameters,
                                       const std::string& value, double wall_speed, std::string defaults)
    : CurveModel([&parameters, wall_speed]() {
          // Fill in the speed of the point at 0%, which depends on the unit and the wall speed.
          std::vector<std::string>& entries = parameters.first;
          if (entries.empty()) return std::move(entries);
          std::string anchor = "100";
          if (parameters.second == OverhangSpeedUnit::MillimetersPerSecond) {
              if (std::isfinite(wall_speed) && wall_speed > 0.)
                  anchor = format_coordinate(wall_speed);
              else if (entries.size() > 1)
                  anchor = decode_rows({entries[1]}).front().second;
          }
          entries.front() += anchor;
          return std::move(entries);
      }()),
      m_unit(parameters.second), m_initial_unit(parameters.second), m_wall_speed(wall_speed), m_value(value),
      m_defaults(std::move(defaults))
{
    const Rows initial = rows();
    if (!initial.empty())
        m_fallback_anchor = initial.front().second;
    else if (m_unit == OverhangSpeedUnit::MillimetersPerSecond)
        // The unit of the defaults.
        m_fallback_anchor = OverhangSpeedModel(m_defaults, m_wall_speed).anchor_text();
    OverhangSpeedCurve curve;
    int                point = -1;
    m_value_readable = read_overhang_speed_curve(value, curve, point) == nullptr;
}

bool OverhangSpeedModel::is_modified() const
{
    return CurveModel::is_modified() || m_unit != m_initial_unit || !m_value_readable;
}

std::string OverhangSpeedModel::anchor_text() const
{
    if (m_unit == OverhangSpeedUnit::Percent) return "100";
    if (std::isfinite(m_wall_speed) && m_wall_speed > 0.) return format_coordinate(m_wall_speed);
    return m_fallback_anchor.empty() ? std::string("100") : m_fallback_anchor;
}

double OverhangSpeedModel::anchor() const
{
    double value = 0.;
    read_number(anchor_text(), value);
    return value;
}

std::string OverhangSpeedModel::value() const
{
    if (!is_modified()) return m_value;
    const Rows points = rows();
    std::string value;
    // The point at 0% is not saved.
    for (size_t i = 1; i < points.size(); ++i) {
        if (!value.empty()) value += ';';
        value += points[i].first + "," + points[i].second + (m_unit == OverhangSpeedUnit::Percent ? "%" : "");
    }
    return value;
}

bool OverhangSpeedModel::convert_speed(std::string& speed, OverhangSpeedUnit unit) const
{
    double value;
    if (!std::isfinite(m_wall_speed) || m_wall_speed <= 0. || !read_number(speed, value)) return false;
    speed = format_coordinate(unit == OverhangSpeedUnit::Percent ? value * 100. / m_wall_speed :
                                                                   value * m_wall_speed / 100.);
    return true;
}

bool OverhangSpeedModel::convert_rows(Rows& rows, OverhangSpeedUnit unit)
{
    if (unit == m_unit) return true;
    if (!std::isfinite(m_wall_speed) || m_wall_speed <= 0.) return false;
    Rows converted = rows;
    const auto& sources = m_converted_from[m_unit];
    std::map<std::pair<double, double>, std::string> converted_from = m_converted_from[unit];
    for (Row& row : converted) {
        const std::string speed = row.second;
        std::pair<double, double> point;
        const bool numbers = read_number(row.first, point.first) && read_number(row.second, point.second);
        const auto source = numbers ? sources.find(point) : sources.end();
        if (source != sources.end())
            row.second = source->second;
        else if (!convert_speed(row.second, unit))
            return false;
        if (numbers && read_number(row.second, point.second)) converted_from[point] = speed;
    }
    m_unit = unit;
    m_converted_from[unit] = std::move(converted_from);
    // The rounded wall speed of the point at 0% would not convert back to the anchor exactly.
    if (!converted.empty() && is_wall_point(converted.front().first)) converted.front().second = anchor_text();
    rows = std::move(converted);
    return true;
}

const char* OverhangSpeedModel::complete_points(Rows& rows, int& row) const
{
    std::optional<bool> percent;
    for (size_t i = 0; i < rows.size(); ++i) {
        // A missing speed has no unit: the validation reports it.
        if (rows[i].second.empty()) continue;
        const bool in_percent = rows[i].second.back() == '%';
        if (percent.value_or(in_percent) != in_percent) {
            row = int(i);
            return mixed_units_message();
        }
        percent = in_percent;
    }
    for (Row& point : rows) {
        if (point.second.empty() || point.second.back() != '%') continue;
        std::string speed = boost::algorithm::trim_right_copy(point.second.substr(0, point.second.size() - 1));
        if (m_unit == OverhangSpeedUnit::Percent || convert_speed(speed, m_unit)) point.second = std::move(speed);
    }
    if (!is_wall_point(rows.front().first)) rows.insert(rows.begin(), {"0", anchor_text()});
    return nullptr;
}

const char* OverhangSpeedModel::validate_points(const std::vector<double>& x, const std::vector<double>& y,
                                                int& row) const
{
    row = -1;
    if (x.size() != y.size()) return finite_number_message();
    if (x.empty()) return nullptr;
    row = 0;
    if (x.size() == 1) return L("The model must contain at least two points.");
    if (!std::isfinite(x[0]) || !std::isfinite(y[0])) return finite_number_message();
    if (x[0] != 0. || y[0] != anchor()) return wall_point_message();
    return check_points(m_unit, x, y, 1, row);
}

std::string OverhangSpeedModel::format_point_number(double value) const { return format_coordinate(value); }

CurveView OverhangSpeedModel::fitted_view(const std::vector<double>&, const std::vector<double>& y) const
{
    const CurveViewLimits limits = view_limits();
    double top = anchor();
    for (double speed : y)
        if (std::isfinite(speed)) top = std::max(top, speed);
    // Not top * 1.1, which gives 220.00000000000003 for 200.
    top = std::clamp(top * 11. / 10., limits.minimum_span, limits.bounds.max_y);
    return {0., maximum_overhang, 0., top};
}

CurveViewLimits OverhangSpeedModel::view_limits() const
{
    return {{0., maximum_overhang, 0., maximum_speed(m_unit)}, 1., 1., 0.1};
}

CurveView OverhangSpeedModel::drag_bounds(int row, const std::vector<double>& x, const std::vector<double>&,
                                          const CurveView& view) const
{
    // The point at 0% is locked.
    if (row == 0) return {0., 0., anchor(), anchor()};
    CurveView bounds = view;
    if (row == int(x.size()) - 1) {
        bounds.min_x = bounds.max_x = maximum_overhang;
    } else {
        bounds.min_x = std::max(view.min_x, x[row - 1] + coordinate_step);
        bounds.max_x = std::min(view.max_x, x[row + 1] - coordinate_step);
    }
    bounds.min_y = std::max(view.min_y, coordinate_step);
    bounds.max_y = std::min(view.max_y, maximum_speed(m_unit));
    return {decimal_bound(bounds.min_x, true), decimal_bound(bounds.max_x, false), decimal_bound(bounds.min_y, true),
            decimal_bound(bounds.max_y, false)};
}

CurveModel::Rows OverhangSpeedModel::default_rows() const
{
    // An empty model slices with the separate speeds, which also stand in for defaults that do not convert to its unit.
    if (split_entries(m_defaults).empty()) return {};
    OverhangSpeedModel defaults(m_defaults, m_wall_speed);
    Rows rows = defaults.rows();
    if (!defaults.convert_rows(rows, m_unit) || rows.empty()) return {};
    // With no known wall speed the defaults start at a speed of their own.
    rows.front().second = anchor_text();
    return rows;
}

CurveModel::Rows OverhangSpeedModel::seed_rows() const
{
    const std::string anchor = anchor_text();
    return {{"0", anchor}, {"100", anchor}};
}

const char* OverhangSpeedModel::empty_message() const
{
    return L("The model is empty. The separate overhang speeds apply.");
}

double OverhangSpeedModel::maximum_speed(OverhangSpeedUnit unit)
{
    return unit == OverhangSpeedUnit::Percent ? 1000. : 2000.;
}

} // namespace Slic3r
