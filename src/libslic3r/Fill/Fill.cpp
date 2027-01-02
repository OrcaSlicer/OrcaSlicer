#include <algorithm>
#include <assert.h>
#include <regex>
#include <cstdlib>
#include <cmath>
#include <iterator>
#include <math.h>
#include <set>
#include <map>
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include <queue>
#include <random>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <random>
#include <limits>

#include "../ClipperUtils.hpp"
#include "../Flow.hpp"
#include "../Geometry.hpp"
#include "../Layer.hpp"
#include "../LocalesUtils.hpp"
#include "../Print.hpp"
#include "../PrintConfig.hpp"
#include "../Surface.hpp"

#include <tbb/parallel_for.h>

#include "AABBTreeLines.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/BridgeDetector.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "ExtrusionEntity.hpp"
#include "Fill.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "FillAdaptive.hpp"
#include "FillRectilinear.hpp"
#include "FillLightning.hpp"
#include "FillConcentricInternal.hpp"
#include "FillTpmsD.hpp"
#include "FillTpmsFK.hpp"
#include "FillConcentric.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r.h"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/SurfaceCollection.hpp"

namespace Slic3r::FillAdaptive { struct Octree; }
namespace Slic3r::FillLightning { class Generator; }

namespace Slic3r {

inline bool is_absolute(char* cs) 
{
    return cs[0] == '_' || cs[0] == '.' || (cs[0] >= '0' && cs[0] <= '9');
};

inline Vec2d rotate_point_CW(double cx, double cy, double angle, Vec2d p)
{ 
    const double cs = cos(angle);
    const double sn = sin(angle);
    const double x  = p.x() - cx;
    const double y  = p.y() - cy;
    return Vec2d(cs * x - sn * y + cx, sn * x + cs * y + cy);
};

inline Vec2d rotate_point_CW(double angle, Vec2d p)
{ 
    const double cs = cos(angle);
    const double sn = sin(angle);
    return Vec2d(cs * p.x() - sn * p.y(), sn * p.x() + cs * p.y());
};

inline double get_layer_z(const PrintObject* object, int layer_id)
{
    layer_id      = std::max(layer_id, 0);
    int m_layer   = object->layers().size() - 1;
    int idx       = std::min(layer_id, m_layer);
    int sdx       = std::max(layer_id - m_layer, 0);
    return object->get_layer(idx)->bottom_z() + sdx * object->config().layer_height.value;
};

// An absolute value after the range of its kind is the value that the next instruction starts from.
// Splits such values into an instruction of their own: "+22.5A0C50%" gives "+22.5C50%" and "0*".
static std::vector<std::string> split_next_values(const std::string &instruction)
{
    // The density and multiline zone, or the position, shift and angle ones.
    static const std::regex zone_regex("[Dd]([+\\-]?[\\d.]*)%?[<>]?(?:([:=])([+\\-]?[\\d.]*)%?)?|"
                                       "(?:([XxYy])([_\\-]?[Yy])?|A?)([+\\-_]?[\\d.]*)(?::[\\d.]*)?(?:[&@%'\"]|cm?|mm?)?");

    std::map<char, int> values; // per kind: 1 after its start value, 2 after its range
    std::string range, next;
    std::smatch match;
    auto pos = instruction.cbegin();
    while (std::regex_search(pos, instruction.cend(), match, zone_regex, std::regex_constants::match_continuous) && match.length() > 0) {
        std::string zone = match.str();
        std::vector<std::pair<char, std::string>> parts; // kind and value
        if (zone[0] == 'D' || zone[0] == 'd') {
            if (match[2].matched && match[1].length() > 0)
                parts.emplace_back(':', match[1].str());
            if (!match[2].matched || match[3].length() > 0)
                parts.emplace_back('D', match[2].matched ? match[3].str() : match[1].str());
        } else if (match[4].matched) {
            parts.emplace_back(zone[0], match[6].str());
            if (match[5].matched && zone[0] != 'Y' && zone[0] != 'y')
                parts.emplace_back(zone[0] == 'X' ? 'Y' : 'y', match[6].str());
        } else {
            parts.emplace_back('A', match[6].str());
            if (zone[0] != 'A')
                zone.insert(0, 1, 'A'); // the zone before it may be split off
        }

        auto is_absolute_part = [](const std::pair<char, std::string> &part) {
            return part.second.find_first_of("+-") == std::string::npos && part.second.find_first_of("0123456789") != std::string::npos;
        };
        if (std::any_of(parts.begin(), parts.end(), [&](const auto &part) { return is_absolute_part(part) && values[part.first] == 2; }))
            next += zone;
        else {
            range += zone;
            for (const auto &part : parts)
                values[part.first] = is_absolute_part(part) ? values[part.first] + 1 : 2;
        }
        pos = match[0].second;
    }
    if (next.empty())
        return {instruction};
    const std::string height_and_runtime(pos, instruction.cend());
    return {range + height_and_runtime, next + (height_and_runtime.find('!') == std::string::npos ? "*" : "*!")};
}

// Calculate infill rotation angle (in radians) for a given layer from a rotation template.
// Check the link for more info: https://www.orcaslicer.com/wiki/print_settings/strength/strength_settings_infill_rotation_template_metalanguage
// Attention: all incoming and outgoing direction values in radians!
InfillParams calculate_infill_position_rad(const PrintObject* object,
                                           size_t layer_id,
                                           const double& fixed_infill_angle, // if template is used then it parameter must recieve model's direction
                                           const std::string& template_string,
                                           const double& fixed_infill_density,
                                           const int& fixed_multiline,
                                           double line_width) // Get initial value from options
{
    InfillParams params{fixed_infill_angle, Vec2d(0, 0), fixed_infill_density, fixed_multiline};
    if (template_string.empty())
        return params;
    // Convert the id to an index. Layer::id() counts the raft layers, object->layers() does not.
    const size_t first_object_layer_id = object->get_layer(0)->id();
    layer_id                           = layer_id > first_object_layer_id ? layer_id - first_object_layer_id : 0;

    // Built once: layers and objects are filled in parallel, and building a std::regex writes to a cache of the
    // shared locale, which is a data race.
    static const std::string search_string   = "\\/^~NnZz$LlUuQq#COoM|";
    static const std::string coord_string    = "XxYy";
    static const std::string density_string  = "Dd";
    static const std::string angle_string    = "A+-_0123456789.";
    static const std::string replace12       = "$1$2.";
    static const std::regex  del("[\\s,]+");
    static const std::regex  hex("(^|[^\\d.])(0+)(?=[xX])");
    static const std::regex  metalang_sign("[+\\-%AXYxyDd_*:=<>BT@&\'\"cm\\" + search_string + "]");
    static const std::regex  semicolon(";");

    std::string template_string2 = std::regex_replace(template_string, semicolon, std::string()); // remove the easy-reading separators
    if (regex_search(template_string2, metalang_sign)) { // template metalanguage of rotating infill
        std::sregex_token_iterator it(template_string2.begin(), template_string2.end(), del, -1);
        std::vector<std::string> tk;                    // metacommands array
        std::sregex_token_iterator end;
        while (it != end) {
            // Check for the "0X" character combination, which may be interpreted incorrectly by the strtod() function.
            // Replace it with "X". The cases like "10X" not replaced.
            for (const std::string &instruction : split_next_values(*it++))
                tk.push_back(std::regex_replace(instruction, hex, replace12));
        }
        
        int t{0};                                       // metacommand index
        size_t const tk_size{tk.size()};
        
        int    repeats         = 0;                     // metacommand repeats counter
        bool   cyclic_repeats  = false;
        bool   has_end_value   = false;                 // the instruction sets an absolute end value, as in "90A220"
        int    divider_steps   = 0;                     // the number of steps of the divisor
        
        double angle_start     = 0.;                    // the initial position of the angle for the current range
        double angle_add       = 0.;                    // additive for the angle step

        Vec2d  shift_add       = Vec2d(0., 0.);         // the initial position of the shift for the current range
        Vec2d  shift_dir       = Vec2d(0., 0.);         // the initial position of the directional shift for the current range
        Vec2d  shift_start     = Vec2d(0., 0.);         // additive for the shift step
        
        double density_start   = (fixed_infill_density / 100.) / fixed_multiline; // the initial position of the density in internal scale 0...1 without multiline factor
        double density_add     = 0.;                    // additive for the density step
        int    density_form    = 0;                     // flag for restoring the normal density representation when miltiline changing
        
        double multiline_start = fixed_multiline;       // the initial position of the miltiline for the current range
        double multiline_last  = fixed_multiline;  
        double multiline_add   = 0.;                    // additive for the miltiline step
        double multiline_param = 0.;
        int    multiline_round = 0;

        // The raft height, or 0 without a raft.
        const double print_z_offset = object->slicing_parameters().object_print_z_min;

        double start_fill_z = object->get_layer(0)->bottom_z();
        double limit_fill_z = start_fill_z;
        double fill_z       = 0.;
        size_t fill_form    = std::string::npos;
        bool is_negative    = false;
        
        // Vector of stop marks. "1" is the one-time running command, "2" is the dumb command
        // If the all values entire vector is unequal to 0, then stop the parsing from repeating.
        std::vector<int> stop(tk_size, 0);

        line_width = line_width ? line_width : object->config().line_width;

        // The distance between infill lines, or between the groups of lines of a multiline infill.
        auto line_distance = [&]() {
            return Flow::rounded_rectangle_extrusion_spacing(float(line_width), float(object->config().layer_height.value)) / density_start;
        };

        // The lines that share the density of the d-mark.
        auto shared_lines = [](double lines) { return lines > 0. ? lines : 1.; };

        auto update_values = [&](bool has_repeats) {
            angle_start     += angle_add;
            shift_start     += rotate_point_CW(fixed_infill_angle, shift_add) + rotate_point_CW(fixed_infill_angle + angle_start, shift_dir);
            density_start   += density_add;
            if (density_form >= 2) // d-mark: the total density stays the same
                density_start *= shared_lines(multiline_start) / shared_lines(multiline_start + multiline_add);
            multiline_start += multiline_add;
            if (density_form != 1)
                multiline_last += multiline_add;

            if (!has_repeats) {
                angle_add     = 0.;
                shift_add     = Vec2d(0., 0.);
                shift_dir     = Vec2d(0., 0.);
                density_add   = 0.;
                multiline_add = 0.;
            }
        };

        // The first absolute value of an instruction is the start of its range, the second one is the end.
        auto set_absolute = [&](bool &is_set, double value, double &start, double &add) {
            if (is_set) {
                add           = value - start;
                has_end_value = true;
            } else
                start = value;
            is_set = true;
        };

        auto update_multiline = [&](int multiline_round, double multiline_value) {
            return (!multiline_round) ? round(multiline_value) : ((multiline_round > 0) ? ceil(multiline_value) : floor(multiline_value));
        };

        for (int i = 0; i <= layer_id; i++) {
            fill_z = object->get_layer(i)->print_z;
            if (limit_fill_z <= object->get_layer(i)->bottom_z() + EPSILON) {
                if (repeats-- > 0) { // if repeats >0 then restore parameters for new iteration
                    if (cyclic_repeats && !has_end_value)
                        update_values(true);
                    if (divider_steps) {
                        start_fill_z = limit_fill_z;
                        limit_fill_z = get_layer_z(object, i + divider_steps);
                    } else {
                        double next_fill_z = limit_fill_z - start_fill_z;
                        start_fill_z       = limit_fill_z;
                        limit_fill_z      += next_fill_z;
                    }
                } else {
                    start_fill_z = limit_fill_z;
                    fill_form    = std::string::npos;
                    
                    bool more_loop = false; // dumb metacommand flag
                    do {
                        if (t >= tk_size)   // reset index
                            t = 0;

                        char* cs = &tk[t][0]; // current metacommand
                        update_values(false);

                        if (stop[t] < 2) {    // validate only non-dumb commands
                            is_negative   = false;
                            has_end_value = false;

     
                            Vec2d shift_abs(0., 0.);        // absolute XY-position accumulator
                            Vec2d shift_abs2(0., 0.);       // absolute XY-position accumulator for infill vector
                            Vec2d shift_rel(0., 0.);        // relative shift accumulator
                            Vec2d shift_rel2(0., 0.);       // relative shift accumulator for infill vector
                            bool has_abs_shift = false;     // has set of absolute XY-position

                            // Which absolute values the instruction has already set
                            bool has_abs_X = false, has_abs_Y = false, has_abs_x = false, has_abs_y = false;
                            bool has_abs_angle = false, has_abs_density = false, has_abs_multiline = false;

                            for (;;) {
                                bool   is_abs_shift      = false;
                                char   zone_mark         = cs[0];
                                double shift_value       = 0.;
                                double multiline_value   = 0.;
                                bool   is_abs_multiline  = true;
                                char   multiline_form;

                                if (coord_string.find(zone_mark) != std::string::npos) { // [XxYy-zone]
                                    cs++;

                                    int y_sign = 0.;
                                    if (cs[0] == 'Y' || cs[0] == 'y') { // get diagonal
                                        cs++;
                                        y_sign = 1.;
                                    } else if ((cs[0] == '_' || cs[0] == '-') && (cs[1] == 'Y' || cs[1] == 'y')) { // get diagonal
                                        cs += 2;
                                        y_sign = -1.;
                                    }

                                    is_abs_shift = is_absolute(cs);
                                    if (is_abs_shift) // absolute/relative
                                        has_abs_shift = true;

                                    if (cs[0] == '_') { // get value
                                        cs++;
                                        shift_value = -strtod_decimal_point(cs, &cs);
                                    } else
                                        shift_value = strtod_decimal_point(cs, &cs);

                                    if (cs[0] == ':') { // fractional
                                        if (shift_value == 0.)
                                            shift_value = 1.;
                                        cs++;
                                        double shift_frac = strtod_decimal_point(cs, &cs);
                                        if (shift_frac == 0.)
                                            shift_frac = 1.;
                                        shift_value /= shift_frac;
                                    }

                                    if (cs[0] == '&') { // value in numerical width of standard lines
                                        shift_value *= line_width;
                                        cs++;
                                    } else if (cs[0] == '@') { // value in number of standard lines counted with infill density
                                        shift_value *= line_distance();
                                        cs++;
                                    } else if (cs[0] == '%') { // value in the percents of model height
                                        shift_value *= (object->height() - print_z_offset) * 1e-8;
                                        cs++;
                                    } else if (cs[0] == '\'') { // value in the feet
                                        shift_value *= 12 * 25.4;
                                        cs++;
                                    } else if (cs[0] == '\"') { // value in the inches
                                        shift_value *= 25.4;
                                        cs++;
                                    } else if (cs[0] == 'c') { // value in centimeters
                                        shift_value *= 10.;
                                        cs++;
                                        if (cs[0] == 'm')
                                            cs++;
                                    } else if (cs[0] == 'm') {
                                        cs++;
                                        if (cs[0] == 'm') // value in the millimeters == 2x 'm' (mm). Just skip.
                                            cs++;
                                        else // value in the meters == 1x 'm' (m) 
                                            shift_value *= 1000.;
                                    }

                                    if (zone_mark == 'X') { // get X shift
                                        if (is_abs_shift) {
                                            set_absolute(has_abs_X, shift_value, shift_abs[0], shift_rel[0]);
                                            if (y_sign)
                                                set_absolute(has_abs_Y, shift_value * y_sign, shift_abs[1], shift_rel[1]);
                                        } else {
                                            shift_rel[0] += shift_value;
                                            if (y_sign)
                                                shift_rel[1] += shift_value * y_sign;
                                        }
                                    } else if (zone_mark == 'x') { // get relative X shift
                                        if (is_abs_shift) {
                                            set_absolute(has_abs_x, shift_value, shift_abs2[0], shift_rel2[0]);
                                            if (y_sign)
                                                set_absolute(has_abs_y, shift_value * y_sign, shift_abs2[1], shift_rel2[1]);
                                        } else {
                                            shift_rel2[0] += shift_value;
                                            if (y_sign)
                                                shift_rel2[1] += shift_value * y_sign;
                                        }
                                    } else if (zone_mark == 'Y') { // get Y shift
                                        if (is_abs_shift)
                                            set_absolute(has_abs_Y, shift_value, shift_abs[1], shift_rel[1]);
                                        else
                                            shift_rel[1] += shift_value;
                                    } else if (zone_mark == 'y') { // get relative Y shift
                                        if (is_abs_shift)
                                            set_absolute(has_abs_y, shift_value, shift_abs2[1], shift_rel2[1]);
                                        else
                                            shift_rel2[1] += shift_value;
                                    }
                                
                                } else if (density_string.find(cs[0]) != std::string::npos) { // [D-zone]

                                    density_form    = 0;
                                    multiline_round = 0;

                                    cs++;
                                    bool is_abs_density = is_absolute(cs);  // absolute/relative
                                    char* end;
                                    double density_value(strtod_decimal_point(cs, &end)); // read density parameter
                                    bool density_empty = (end == cs);
                                    cs = end;

                                    if ((!density_value || density_empty) && (cs[0] == '+' || cs[0] == '-')) // remove single sign 
                                        cs++;
                                    
                                    if (cs[0] == '%') { // percentage of density
                                        cs++;
                                        density_value *= .01;
                                    } 

                                    if (cs[0] == '<') { // floor rounding
                                        cs++;
                                        multiline_round = -1;
                                    } else if (cs[0] == '>') { // ceil rounding
                                        cs++;
                                        multiline_round = 1;
                                    }

                                    bool multiline_empty = true;
                                    multiline_form = cs[0];

                                    if (multiline_form == ':' || multiline_form == '=') {
                                        cs++;

                                        multiline_value  = density_value; // that is multiline value
                                        multiline_empty  = density_empty;
                                        is_abs_multiline = is_abs_density;
                                      
                                        // reinput density value
                                        is_abs_density   = is_absolute(cs); // absolute/relative
                                        density_value    = strtod_decimal_point(cs, &end);
                                        density_empty    = (end == cs);
                                        cs = end;
                                        
                                        if ((!density_value || density_empty) && (cs[0] == '+' || cs[0] == '-')) // remove single sign
                                            cs++;
                                        if (cs[0] == '%') { // percentage of density
                                            cs++;
                                            density_value *= .01;
                                        }

                                        if (!multiline_empty) { // only multiline is set
                                            if (is_abs_multiline && has_abs_multiline) { // the end value, as a step from the start
                                                is_abs_multiline = false;
                                                has_end_value    = true;
                                                multiline_value -= multiline_start;
                                                multiline_add    = 0.;
                                            }
                                            if (is_abs_multiline) { // if absolute
                                                has_abs_multiline = true;
                                                if (zone_mark == 'D') {
                                                    if (multiline_round)
                                                        multiline_value = update_multiline(multiline_round, multiline_value);
                                                    multiline_start = multiline_value;
                                                } else { // zone_mark == 'd'
                                                    if (multiline_start != multiline_value) {
                                                        if (multiline_round) {
                                                            double multiline_value2 = update_multiline(multiline_round, multiline_value);
                                                            density_start *= multiline_start / (multiline_value2 ? multiline_value2 : std::numeric_limits<double>::min());
                                                        } else
                                                            density_start *= multiline_start / (multiline_value ? multiline_value : std::numeric_limits<double>::min());
                                                    }
                                                    multiline_start = multiline_value;
                                                }
                                            } else { // if relative
                                                multiline_add += multiline_value;
                                                if (multiline_form == ':') // has discrete form
                                                    density_form = (zone_mark == 'D') ? 0 : 2;
                                                else if (multiline_form == '=') // has linear form
                                                    density_form = (zone_mark == 'D') ? 1 : 3;
                                            }
                                        }
                                    } else
                                        multiline_form = '\0';

                                    if (!density_empty) { // if density is set
                                        if (multiline_empty && (multiline_form == ':' || multiline_form == '='))
                                            multiline_start = update_multiline(multiline_round, multiline_start);
                                        if (is_abs_density) {
                                            if (zone_mark == 'D') {
                                                set_absolute(has_abs_density, density_value, density_start, density_add);
                                            } else // zone_mark == 'd'
                                                set_absolute(has_abs_density, density_value / multiline_start, density_start, density_add);
                                        } else { // if relative density
                                            if (zone_mark == 'D') {
                                                density_add += density_value;
                                            } else // zone_mark == 'd'
                                                density_add += density_value / multiline_start;
                                        }
                                    }

                                } else if (cs[0] == '.' && (cs[1] < '0' || cs[1] > '9')) { // a decimal point without digits
                                    cs++;
                                } else if (angle_string.find(cs[0]) != std::string::npos) { // [A-zone] 
                                    if (cs[0] == 'A') // Angle mark (Optional)
                                        cs++;
                                    
                                    double angle_value(0);
                                    bool is_abs_angle = is_absolute(cs); // absolute/relative

                                    if (cs[0] == '_') { // negative shift
                                        cs++;
                                        angle_value = -strtod_decimal_point(cs, &cs); // read negative absolute angle parameter
                                    } else
                                        angle_value = strtod_decimal_point(cs, &cs);  // read absolute angle parameter

                                    if (!angle_value && (cs[0] == '+' || cs[0] == '-')) // remove single sign
                                        cs++;
                                    bool is_fractional = cs[0] == ':';
                                    if (is_fractional) { // fractional
                                        if (angle_value == 0.)
                                            angle_value = 1.;
                                        cs++;
                                        double angle_frac = strtod_decimal_point(cs, &cs);
                                        if (angle_frac == 0.)
                                            angle_frac = 1.;
                                        angle_value *= 180 / angle_frac;
                                    } 

                                    if (cs[0] == '%') { // percentage of full circle
                                        angle_value *= is_fractional ? 2. : 3.6;
                                        cs++;
                                    }
                                    angle_value = Geometry::deg2rad(angle_value);
                                    if (is_abs_angle)
                                        set_absolute(has_abs_angle, angle_value, angle_start, angle_add);
                                    else
                                        angle_add += angle_value;
                                } else
                                    break;
                            }

                            // [XY-zone] final processing
                            if (has_abs_shift)  // the absolute value has changed
                                shift_start = rotate_point_CW(fixed_infill_angle, shift_abs + rotate_point_CW(angle_start, shift_abs2));

                            shift_add += shift_rel;
                            shift_dir += shift_rel2; // turned by the angle of the layer when it is used

                            repeats       = 1;
                            divider_steps = 0.;

                            if (cs[0] == '*') { // [R-zone] overall cycles - pre [Z-zone]
                                cs++;
                                repeats = strtol(cs, &cs, 0);
                            }

                            double height_value(0.);
                            cyclic_repeats = false;

                            if (cs[0] == 'B') {
                                repeats = object->print()->default_region_config().bottom_shell_layers.value;
                                cyclic_repeats = true;
                                cs++;
                            } else if (cs[0] == 'T') {
                                repeats = object->print()->default_region_config().top_shell_layers.value;
                                cyclic_repeats = true;
                                cs++;
                            } else {
                                fill_form = search_string.find(cs[0]);
                                if (fill_form != std::string::npos)
                                    cs++;
                                is_negative = (cs[0] == '-'); // negative parameter
                                height_value = std::fabs(strtod_decimal_point(cs, &cs));
                                if (cs[0] == ':') { // fractional
                                    if (height_value == 0.)
                                        height_value = 1.;
                                    cs++;
                                    double height_frac = strtod_decimal_point(cs, &cs);
                                    if (height_frac == 0.)
                                        height_frac = 1.;
                                    height_value /= height_frac;
                                }
                                if (cs[0] != '\0' && cs[0] != '!') {
                                    if (!height_value) {
                                        if (cs[0] == 'B') {
                                            cs++; 
                                            if (cs[0] == '#') {
                                                limit_fill_z = std::max(limit_fill_z, start_fill_z + std::max(object->print()->default_region_config().bottom_shell_layers.value, 0) * object->config().layer_height);
                                                cs++;
                                            } else if (cs[0] == '-') {
                                                limit_fill_z = std::max(limit_fill_z,  get_layer_z(object, object->print()->default_region_config().bottom_shell_layers.value));
                                                cs++;
                                            } else
                                                limit_fill_z = get_layer_z(object, i + object->print()->default_region_config().bottom_shell_layers.value);

                                        } else if (cs[0] == 'T') {
                                            cs++; 
                                            if (cs[0] == '#') {
                                                limit_fill_z = std::max(limit_fill_z, start_fill_z + std::max(object->print()->default_region_config().top_shell_layers.value, 0) * object->config().layer_height);
                                                cs++;
                                            } else if (cs[0] == '-') {
                                                limit_fill_z = std::max(limit_fill_z,  get_layer_z(object, object->layers().size() + 1 - object->print()->default_region_config().top_shell_layers.value));
                                                cs++;
                                            } else if (cs[0] == '_') {
                                                limit_fill_z = std::max(limit_fill_z,  get_layer_z(object, object->layers().size() - object->print()->default_region_config().top_shell_layers.value));
                                                cs++;
                                            } else
                                                limit_fill_z = get_layer_z(object, i + object->print()->default_region_config().top_shell_layers.value);
                                        } else
                                            divider_steps = std::max(round(height_value), 1.); //  divider_steps > 0 : count by layers
                                    } else {
                                        if (cs[0] == '%') { // value in the percents of fill_z
                                            limit_fill_z = start_fill_z + height_value * (object->height() - print_z_offset) * 1e-8;
                                            cs++;
                                        } else if (cs[0] == '#') { // value in the feet
                                            limit_fill_z = start_fill_z + height_value * object->config().layer_height;
                                            cs++;
                                        } else if (cs[0] == '\'') { // value in the feet
                                            limit_fill_z = start_fill_z + height_value * 12 * 25.4;
                                            cs++;
                                        } else if (cs[0] == '\"') { // value in the inches
                                            limit_fill_z = start_fill_z + height_value * 25.4;
                                            cs++;
                                        } else if (cs[0] == '&') { // value in numerical width of standard lines
                                            limit_fill_z = start_fill_z + height_value * line_width;
                                            cs++;
                                        } else if (cs[0] == '@') { // value in number of standard lines counted with infill density
                                            limit_fill_z = start_fill_z + height_value * line_distance();
                                            cs++;
                                        } else if (cs[0] == 'c') { // value in centimeters
                                            limit_fill_z = start_fill_z + height_value * 10.;
                                            cs++;
                                            if (cs[0] == 'm') // finish centimeters
                                                cs++;
                                        } else if (cs[0] == 'm') {
                                            cs++;
                                            if (cs[0] == 'm') { // value in the millimeters
                                                limit_fill_z = start_fill_z + height_value * 1.;
                                                cs++;
                                            } else {
                                                limit_fill_z = start_fill_z + height_value * 1000.;
                                            }
                                        } else 
                                            divider_steps = std::max(round(height_value), 1.); //  divider_steps > 0 : count by layers
                                    } 
                                } else
                                    divider_steps = std::max(round(height_value), 1.);
                            }

                            if (cs[0] == '*') { // [R-zone] overall cycles - post [Z-zone]
                                cs++;
                                repeats = strtol(cs, &cs, 0);
                            }

                            // Calculate the altitude when specifying the exact number of layers.
                            if (divider_steps)
                                limit_fill_z = get_layer_z(object, i + divider_steps);

                            if (!repeats) {                  // if overall cycles = 0
                                stop[t]      = 1;            // set stop mark on the dumb command
                                limit_fill_z = start_fill_z; // disable guard range
                            } else
                                repeats--; // reduce one step because it step has already been completed
                        }
                        more_loop = stop[t];
                        if (tk[t].find('!') != std::string::npos) // [R-zone] one-time running command
                            stop[t] = 2;
                        t++;
                    } while (((t < tk_size) || std::any_of(stop.begin(), stop.end(), [](int v) { return v == 0; })) && more_loop); // if this is a set of dumb or one-time running instruction which never reaprated twice
                }
            }
        }
        
        double negvalue = std::min(std::max((is_negative ? (limit_fill_z - fill_z) : (fill_z - start_fill_z)) / (limit_fill_z - start_fill_z), 0.), 1.);
        switch (fill_form) {
        case 0:  break;                                                                        // \-joint, linear, negative proportional for density
        case 1:  break;                                                                        // /-joint, linear
        // Not rand() for ^- and ~-joint: layers and objects are filled in parallel, 
        // so a generator shared between them would make the angles depend on the thread scheduling.
        case 2:  {                                                                             // ^-joint, pseudorandom, disperse at middle line
                 std::mt19937_64 rng(layer_id);
                 negvalue += double(rng()) / double(std::mt19937_64::max()) - .5; break;}
        case 3:  {                                                                             // ~-joint, random, fill the whole range
                 std::mt19937_64 rng(layer_id);
                 negvalue  = double(rng()) / double(std::mt19937_64::max()); break;}
        case 4:  negvalue -= sin(negvalue * PI * 2.) / (PI * 2.); break;                       // N-joint, sinus, vertical start
        case 5:  negvalue -= sin(negvalue * PI * 2.) / (PI * 4.); break;                       // n-joint, sinus, vertical start, lazy
        case 6:  negvalue += sin(negvalue * PI * 2.) / (PI * 2.); break;                       // Z-joint, sinus, horizontal start
        case 7:  negvalue += sin(negvalue * PI * 2.) / (PI * 4.); break;                       // z-joint, sinus, horizontal start, lazy
        case 8:  negvalue  = asin(negvalue * 2. - 1.) / PI + .5; break;                        // $-joint, arcsin
        case 9:  negvalue  = sin(negvalue * M_PI_2); break;                                    // L-joint, quarter of circle, horizontal start
        case 10: negvalue  = 1. - cos(negvalue * M_PI_2); break;                               // l-joint, quarter of circle, vertical start
        case 11: negvalue  = 1. - pow(1. - negvalue, 2); break;                                // U-joint, squared, x2
        case 12: negvalue  = pow(1 - negvalue, 2); break;                                      // u-joint, squared, x2 inverse
        case 13: negvalue  = 1. - pow(1. - negvalue, 3); break;                                // Q-joint, cubic, x3
        case 14: negvalue  = pow(1. - negvalue, 3); break;                                     // q-joint, cubic, x3 inverse
        case 15: negvalue  = is_negative ? 0. : 1.; break;                                     // #-joint, vertical at the end of range
        case 16: negvalue  = is_negative ? 1 - sqrt(1 - pow(negvalue * 2 - 1, 2)) : 
                                           sqrt(1 - pow(negvalue * 2 - 1, 2)); break;          // C-joint, half of circle
        case 17: negvalue  = (is_negative ? -.5 : .5) * cos(negvalue * PI * 2.) + .5; break;   // O-joint, vertical cosine wave
        case 18: negvalue  = .5 * sin(negvalue * PI * 2.) + .5; break;                         // O-joint, vertical sine wave
        case 19:                                                                               // M-joint, joint at middle line
        case 20: negvalue  = 0.5; break;                                                       // |-joint, copy of M-joint (is used for compatibility)
        default: negvalue  = 1.;
        }

        params.angle = angle_start + angle_add * negvalue;
        params.shift = (shift_start + (rotate_point_CW(fixed_infill_angle, shift_add) + rotate_point_CW(fixed_infill_angle + params.angle, shift_dir)) * negvalue) / SCALING_FACTOR;
     
        if (!fill_form) {
            double density_opp   = density_start + density_add;
            double density_denom = density_opp - density_add * negvalue;
            params.density       = (fabs(density_denom) > std::numeric_limits<double>::min()) ? (density_start * density_opp) / density_denom : std::numeric_limits<double>::max();
        } else 
            params.density = density_start + density_add * negvalue;

        // Adapt density if changed multiline number at next command
        double multiline_current = multiline_start + multiline_add * negvalue;
        multiline_param          = update_multiline(multiline_round, multiline_current);

        if (density_form == 1) {
            params.density /= multiline_current;
            multiline_param = round(multiline_last);
        } else if (density_form == 2) 
            params.density *= shared_lines(multiline_start) / std::max(multiline_param, 1.);
        else if (density_form == 3)
            params.density *= shared_lines(multiline_start) / multiline_current;

        // Make sure that the resulting density is within the range of EPSILON to 100%.
        // Values outside this range will be produced within these limits.
        params.density   = std::min(std::max(params.density * multiline_param * 100., EPSILON), 100.);
        params.multiline = std::max(round(multiline_param), 1.);
    } else {
        ConfigOptionFloats rotate_angles;
        // use multichar separators
        const size_t first = template_string.find_first_not_of(' ');
        std::string str = first == std::string::npos ? "0" : template_string.substr(first);
        std::replace(str.begin(), str.end(), ' ', ',');
        auto last = std::unique(str.begin(), str.end(), [](char a, char b) { return a == ',' && b == ','; });
        str.erase(last, str.end());
        rotate_angles.deserialize(str);
        auto rotate_angle_idx = layer_id % rotate_angles.size();
        params.angle          = Geometry::deg2rad(rotate_angles.values[rotate_angle_idx]);
    }
    params.angle += fixed_infill_angle;
    return params;
};

// Attention: all incoming direction value in degrees!
double calculate_infill_rotation_angle(const PrintObject* object,
                                       size_t layer_id,
                                       const double& fixed_infill_angle,
                                       const std::string& template_string,
                                       double fixed_infill_density,
                                       int fixed_multiline,
                                       double line_width)
{
    return calculate_infill_position_rad(object, layer_id, Geometry::deg2rad(fixed_infill_angle), template_string,
                                         fixed_infill_density, fixed_multiline, line_width).angle;
}

double infill_template_line_width(const PrintObject &object, const PrintRegion &region, FlowRole role)
{
    return region.flow(object, role, object.config().layer_height.value).width();
}

bool sparse_infill_prints_solid(const PrintRegionConfig &config)
{
    return std::fabs(config.sparse_infill_density.value - 100.) < EPSILON &&
           config.sparse_infill_rotate_template.value.find_first_of("Dd") == std::string::npos;
}

struct SurfaceFillParams
{
	// Zero based extruder ID.
    unsigned int 	extruder = 0;
	// Infill pattern, adjusted for the density etc.
    InfillPattern  	pattern = InfillPattern(0);
    
    // Orca: special value for the pattern generator.
    // In particular, for the Hilbert curve, can specify the classic mode or choose a centered Hilbert Spiral with its order.
    int pattern_mode{0}; 

    // FillBase
    // in unscaled coordinates
    coordf_t    	spacing = 0.;
    // infill / perimeter overlap, in unscaled coordinates
    coordf_t    	overlap = 0.;
    // Angle as provided by the region config, in radians.
    float       	angle = 0.f;
    // Shift of the infill center.
    Point           shift = Point(0., 0.);
    // Orca: fixed_angle
    bool            fixed_angle = false;
    // Is bridging used for this fill? Bridging parameters may be used even if this->flow.bridge() is not set.
    bool 			bridge;
    // Non-negative for a bridge.
    float 			bridge_angle = 0.f;

    // FillParams
    float       	density = 0.f;
    // Infill line multiplier count.
    int   multiline = 1;
    InfillStrategy infill_strategy = InfillStrategy::Default;
    // Don't adjust spacing to fill the space evenly.
//    bool        	dont_adjust = false;
    // Length of the infill anchor along the perimeter line.
    // 1000mm is roughly the maximum length line that fits into a 32bit coord_t.
    float 			anchor_length     = 1000.f;
    float 			anchor_length_max = 1000.f;

    // width, height of extrusion, nozzle diameter, is bridge
    // For the output, for fill generator.
    Flow 			flow;

	// For the output
    ExtrusionRole	extrusion_role = ExtrusionRole(0);

	// Various print settings?

	// Index of this entry in a linear vector.
    size_t 			idx = 0;
	// Infill speed setting for the effective extrusion role.
	float role_speed = 0;
	// Its volumetric alternative, used with enable_volumetric_speeds.
	FloatOrPercent role_volumetric_flow;
	// Orca: the flow ratio the G-code applies to the effective extrusion role, taken from the region the fill is assigned to.
	double role_flow_ratio = 1.;

    // Params for lattice infill angles
    float lateral_lattice_angle_1 = 0.f;
    float lateral_lattice_angle_2 = 0.f;
    float infill_lock_depth       = 0;
    float skin_infill_depth       = 0;
    bool symmetric_infill_y_axis  = false;

    // Top fill for 3D honeycomb
    bool infill_complete_top = false;
  
    // Params for Lateral honeycomb
    float infill_overhang_angle = 60.f;

    // For Gyroid: when true, use the parameterized "optimized" wave.
    bool gyroid_optimized = false;

    // For TPMS: grade the density from the surface to the interior of the object.
    AdaptiveInfillMode     adaptive_infill_mode          = AdaptiveInfillMode::Disabled;
    float                adaptive_infill_interior_density  = 0.f;
    AdaptiveInfillGradient adaptive_infill_gradient = AdaptiveInfillGradient::Linear;

    // Orca: corner smoothing factor in the range [0, 1].
    double      smooth_factor { 0. };

    CenterOfSurfacePattern center_of_surface_pattern{CenterOfSurfacePattern::Each_Surface};
    bool                   separated_infills{false};

    // Orca: forced print order of surface fill loops/fragments for center-based patterns.
    SurfaceFillOrder fill_order = SurfaceFillOrder::Default;
    bool             global_fill{false};

	bool operator<(const SurfaceFillParams &rhs) const {
#define RETURN_COMPARE_NON_EQUAL(KEY) if (this->KEY < rhs.KEY) return true; if (this->KEY > rhs.KEY) return false;
#define RETURN_COMPARE_NON_EQUAL_TYPED(TYPE, KEY) if (TYPE(this->KEY) < TYPE(rhs.KEY)) return true; if (TYPE(this->KEY) > TYPE(rhs.KEY)) return false;

		// Sort first by decreasing bridging angle, so that the bridges are processed with priority when trimming one layer by the other.
		if (this->bridge_angle > rhs.bridge_angle) return true;
		if (this->bridge_angle < rhs.bridge_angle) return false;

		RETURN_COMPARE_NON_EQUAL(extruder);
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, pattern);
        RETURN_COMPARE_NON_EQUAL(pattern_mode);
		RETURN_COMPARE_NON_EQUAL(spacing);
		RETURN_COMPARE_NON_EQUAL(overlap);
		RETURN_COMPARE_NON_EQUAL(angle);
        RETURN_COMPARE_NON_EQUAL(shift.x());
        RETURN_COMPARE_NON_EQUAL(shift.y());
		RETURN_COMPARE_NON_EQUAL(fixed_angle);
		RETURN_COMPARE_NON_EQUAL(density);
		RETURN_COMPARE_NON_EQUAL(multiline);
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, infill_strategy);
//		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, dont_adjust);
		RETURN_COMPARE_NON_EQUAL(anchor_length);
		RETURN_COMPARE_NON_EQUAL(anchor_length_max);
		RETURN_COMPARE_NON_EQUAL(flow.width());
		RETURN_COMPARE_NON_EQUAL(flow.height());
		RETURN_COMPARE_NON_EQUAL(flow.nozzle_diameter());
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, bridge);
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, extrusion_role);
		RETURN_COMPARE_NON_EQUAL(role_speed);
		RETURN_COMPARE_NON_EQUAL(role_volumetric_flow.value);
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, role_volumetric_flow.percent);
		RETURN_COMPARE_NON_EQUAL(role_flow_ratio);
        RETURN_COMPARE_NON_EQUAL(lateral_lattice_angle_1);
		RETURN_COMPARE_NON_EQUAL(lateral_lattice_angle_2);
		RETURN_COMPARE_NON_EQUAL(symmetric_infill_y_axis);
		RETURN_COMPARE_NON_EQUAL(infill_complete_top);
		RETURN_COMPARE_NON_EQUAL(infill_lock_depth);
		RETURN_COMPARE_NON_EQUAL(skin_infill_depth);
        RETURN_COMPARE_NON_EQUAL(infill_overhang_angle);
		RETURN_COMPARE_NON_EQUAL(gyroid_optimized);
		RETURN_COMPARE_NON_EQUAL(adaptive_infill_mode);
		RETURN_COMPARE_NON_EQUAL(adaptive_infill_interior_density);
		RETURN_COMPARE_NON_EQUAL(adaptive_infill_gradient);
        RETURN_COMPARE_NON_EQUAL(smooth_factor);
        RETURN_COMPARE_NON_EQUAL(center_of_surface_pattern);
        RETURN_COMPARE_NON_EQUAL(separated_infills);
		RETURN_COMPARE_NON_EQUAL_TYPED(unsigned, fill_order);
        RETURN_COMPARE_NON_EQUAL(global_fill);

		return false;
	}

	bool operator==(const SurfaceFillParams &rhs) const {
		return  this->extruder 			      == rhs.extruder                &&
				this->pattern 			      == rhs.pattern                 &&
                this->pattern_mode 			  == rhs.pattern_mode            &&
				this->spacing 			      == rhs.spacing                 &&
				this->overlap 			      == rhs.overlap                 &&
				this->angle   			      == rhs.angle                   &&
                this->shift   			      == rhs.shift                   &&
				this->fixed_angle             == rhs.fixed_angle             &&
				this->bridge                  == rhs.bridge                  &&
				this->bridge_angle            == rhs.bridge_angle            &&
				this->density                 == rhs.density                 &&
				this->multiline               == rhs.multiline               &&
				this->infill_strategy         == rhs.infill_strategy         &&
//				this->dont_adjust             == rhs.dont_adjust             &&
				this->anchor_length           == rhs.anchor_length           &&
				this->anchor_length_max       == rhs.anchor_length_max       &&
				this->flow                    == rhs.flow                    &&
				this->extrusion_role          == rhs.extrusion_role          &&
				this->role_speed              == rhs.role_speed              &&
				this->role_volumetric_flow    == rhs.role_volumetric_flow    &&
				this->role_flow_ratio         == rhs.role_flow_ratio         &&
                this->lateral_lattice_angle_1 == rhs.lateral_lattice_angle_1 &&
				this->lateral_lattice_angle_2 == rhs.lateral_lattice_angle_2 &&
				this->infill_lock_depth       == rhs.infill_lock_depth       &&
				this->skin_infill_depth       == rhs.skin_infill_depth       &&
                this->infill_overhang_angle   == rhs.infill_overhang_angle   &&
                this->center_of_surface_pattern == rhs.center_of_surface_pattern &&
                this->separated_infills       == rhs.separated_infills &&
                this->gyroid_optimized        == rhs.gyroid_optimized        &&
                this->adaptive_infill_mode           == rhs.adaptive_infill_mode           &&
                this->adaptive_infill_interior_density   == rhs.adaptive_infill_interior_density   &&
                this->adaptive_infill_gradient  == rhs.adaptive_infill_gradient  &&
                this->smooth_factor           == rhs.smooth_factor           &&
                this->fill_order              == rhs.fill_order              &&
                this->global_fill             == rhs.global_fill;
	}
};

struct SurfaceFill {
	SurfaceFill(const SurfaceFillParams& params) : region_id(size_t(-1)), surface(stCount, ExPolygon()), params(params) {}

	size_t 				region_id;
	Surface 			surface;
	ExPolygons       	expolygons;
	SurfaceFillParams	params;
    // BBS
    std::vector<size_t> region_id_group;
    ExPolygons          no_overlap_expolygons;
};


// Detect narrow infill regions
// Based on the anti-vibration algorithm from PrusaSlicer:
// https://github.com/prusa3d/PrusaSlicer/blob/5dc04b4e8f14f65bbcc5377d62cad3e86c2aea36/src/libslic3r/Fill/FillEnsuring.cpp#L37-L273

static coord_t _MAX_LINE_LENGTH_TO_FILTER() // 4 mm.
{
    return scaled<coord_t>(4.);
}
const constexpr size_t  MAX_SKIPS_ALLOWED           = 2; // Skip means propagation through long line.
const constexpr size_t  MIN_DEPTH_FOR_LINE_REMOVING = 5;

struct LineNode
{
    struct State
    {
        // The total number of long lines visited before this node was reached.
        // We just need the minimum number of all possible paths to decide whether we can remove the line or not.
        int min_skips_taken             = 0;
        // The total number of short lines visited before this node was reached.
        int total_short_lines           = 0;
        // Some initial line is touching some long line. This information is propagated to neighbors.
        bool initial_touches_long_lines = false;
        bool initialized                = false;

        void reset() {
            this->min_skips_taken            = 0;
            this->total_short_lines          = 0;
            this->initial_touches_long_lines = false;
            this->initialized                = false;
        }
    };

    explicit LineNode(const Line &line) : line(line) {}

    Line                   line;
    // Pointers to line nodes in the previous and the next section that overlap with this line.
    std::vector<LineNode*> next_section_overlapping_lines;
    std::vector<LineNode*> prev_section_overlapping_lines;

    bool                   is_removed = false;

    State                  state;

    // Return true if some initial line is touching some long line and this information was propagated into the current line.
    bool is_initial_line_touching_long_lines() const {
        if (prev_section_overlapping_lines.empty())
            return false;

        for (LineNode *line_node : prev_section_overlapping_lines) {
            if (line_node->state.initial_touches_long_lines)
                return true;
        }

        return false;
    }

    // Return true if the current line overlaps with some long line in the previous section.
    bool is_touching_long_lines_in_previous_layer() const {
        if (prev_section_overlapping_lines.empty())
            return false;

        const auto MAX_LINE_LENGTH_TO_FILTER = _MAX_LINE_LENGTH_TO_FILTER();
        for (LineNode *line_node : prev_section_overlapping_lines) {
            if (!line_node->is_removed && line_node->line.length() >= MAX_LINE_LENGTH_TO_FILTER)
                return true;
        }

        return false;
    }

    // Return true if the current line overlaps with some line in the next section.
    bool has_next_layer_neighbours() const {
        if (next_section_overlapping_lines.empty())
            return false;

        for (LineNode *line_node : next_section_overlapping_lines) {
            if (!line_node->is_removed)
                return true;
        }

        return false;
    }
};

using LineNodes = std::vector<LineNode>;

inline bool are_lines_overlapping_in_y_axes(const Line &first_line, const Line &second_line) {
    return (second_line.a.y() <= first_line.a.y() && first_line.a.y() <= second_line.b.y())
        || (second_line.a.y() <= first_line.b.y() && first_line.b.y() <= second_line.b.y())
        || (first_line.a.y() <= second_line.a.y() && second_line.a.y() <= first_line.b.y())
        || (first_line.a.y() <= second_line.b.y() && second_line.b.y() <= first_line.b.y());
}

bool can_line_note_be_removed(const LineNode &line_node) {
    const auto MAX_LINE_LENGTH_TO_FILTER = _MAX_LINE_LENGTH_TO_FILTER();
    return (line_node.line.length() < MAX_LINE_LENGTH_TO_FILTER)
        && (line_node.state.total_short_lines > int(MIN_DEPTH_FOR_LINE_REMOVING)
            || (!line_node.is_initial_line_touching_long_lines() && !line_node.has_next_layer_neighbours()));
}

// Remove the node and propagate its removal to the previous sections.
void propagate_line_node_remove(const LineNode &line_node) {
    std::queue<LineNode *> line_node_queue;
    for (LineNode *prev_line : line_node.prev_section_overlapping_lines) {
        if (prev_line->is_removed)
            continue;

        line_node_queue.emplace(prev_line);
    }

    for (; !line_node_queue.empty(); line_node_queue.pop()) {
        LineNode &line_to_check = *line_node_queue.front();

        if (can_line_note_be_removed(line_to_check)) {
            line_to_check.is_removed = true;

            for (LineNode *prev_line : line_to_check.prev_section_overlapping_lines) {
                if (prev_line->is_removed)
                    continue;

                line_node_queue.emplace(prev_line);
            }
        }
    }
}

// Filter out short extrusions that could create vibrations.
static std::vector<Lines> filter_vibrating_extrusions(const std::vector<Lines> &lines_sections) {
    // Initialize all line nodes.
    std::vector<LineNodes> line_nodes_sections(lines_sections.size());
    for (const Lines &lines_section : lines_sections) {
        const size_t section_idx = &lines_section - lines_sections.data();

        line_nodes_sections[section_idx].reserve(lines_section.size());
        for (const Line &line : lines_section) {
            line_nodes_sections[section_idx].emplace_back(line);
        }
    }

    // Precalculate for each line node which line nodes in the previous and next section this line node overlaps.
    for (auto curr_lines_section_it = line_nodes_sections.begin(); curr_lines_section_it != line_nodes_sections.end(); ++curr_lines_section_it) {
        if (curr_lines_section_it != line_nodes_sections.begin()) {
            const auto prev_lines_section_it = std::prev(curr_lines_section_it);
            for (LineNode &curr_line : *curr_lines_section_it) {
                for (LineNode &prev_line : *prev_lines_section_it) {
                    if (are_lines_overlapping_in_y_axes(curr_line.line, prev_line.line)) {
                        curr_line.prev_section_overlapping_lines.emplace_back(&prev_line);
                    }
                }
            }
        }

        if (std::next(curr_lines_section_it) != line_nodes_sections.end()) {
            const auto next_lines_section_it = std::next(curr_lines_section_it);
            for (LineNode &curr_line : *curr_lines_section_it) {
                for (LineNode &next_line : *next_lines_section_it) {
                    if (are_lines_overlapping_in_y_axes(curr_line.line, next_line.line)) {
                        curr_line.next_section_overlapping_lines.emplace_back(&next_line);
                    }
                }
            }
        }
    }

    const auto MAX_LINE_LENGTH_TO_FILTER = _MAX_LINE_LENGTH_TO_FILTER();
    // Select each section as the initial lines section and propagate line node states from this initial lines section to the last lines section.
    // During this propagation, we remove those lines that meet the conditions for its removal.
    // When some line is removed, we propagate this removal to previous layers.
    for (size_t initial_line_section_idx = 0; initial_line_section_idx < line_nodes_sections.size(); ++initial_line_section_idx) {
        // Stars from non-removed short lines.
        for (LineNode &initial_line : line_nodes_sections[initial_line_section_idx]) {
            if (initial_line.is_removed || initial_line.line.length() >= MAX_LINE_LENGTH_TO_FILTER)
                continue;

            initial_line.state.reset();
            initial_line.state.total_short_lines          = 1;
            initial_line.state.initial_touches_long_lines = initial_line.is_touching_long_lines_in_previous_layer();
            initial_line.state.initialized                = true;
        }

        // Iterate from the initial lines section until the last lines section.
        for (size_t propagation_line_section_idx = initial_line_section_idx; propagation_line_section_idx < line_nodes_sections.size(); ++propagation_line_section_idx) {
            // Before we propagate node states into next lines sections, we reset the state of all line nodes in the next line section.
            if (propagation_line_section_idx + 1 < line_nodes_sections.size()) {
                for (LineNode &propagation_line : line_nodes_sections[propagation_line_section_idx + 1]) {
                    propagation_line.state.reset();
                }
            }

            for (LineNode &propagation_line : line_nodes_sections[propagation_line_section_idx]) {
                if (propagation_line.is_removed || !propagation_line.state.initialized)
                    continue;

                for (LineNode *neighbour_line : propagation_line.next_section_overlapping_lines) {
                    if (neighbour_line->is_removed)
                        continue;

                    const bool is_short_line   = neighbour_line->line.length() < MAX_LINE_LENGTH_TO_FILTER;
                    const bool is_skip_allowed = propagation_line.state.min_skips_taken < int(MAX_SKIPS_ALLOWED);

                    if (!is_short_line && !is_skip_allowed)
                        continue;

                    const int neighbour_total_short_lines = propagation_line.state.total_short_lines + int(is_short_line);
                    const int neighbour_min_skips_taken   = propagation_line.state.min_skips_taken + int(!is_short_line);

                    if (neighbour_line->state.initialized) {
                        // When the state of the node was previously filled, then we need to update data in such a way
                        // that will maximize the possibility of removing this node.
                        neighbour_line->state.min_skips_taken = std::max(neighbour_line->state.min_skips_taken, neighbour_total_short_lines);
                        neighbour_line->state.min_skips_taken = std::min(neighbour_line->state.min_skips_taken, neighbour_min_skips_taken);

                        // We will keep updating neighbor initial_touches_long_lines until it is equal to false.
                        if (neighbour_line->state.initial_touches_long_lines) {
                            neighbour_line->state.initial_touches_long_lines = propagation_line.state.initial_touches_long_lines;
                        }
                    } else {
                        neighbour_line->state.total_short_lines          = neighbour_total_short_lines;
                        neighbour_line->state.min_skips_taken            = neighbour_min_skips_taken;
                        neighbour_line->state.initial_touches_long_lines = propagation_line.state.initial_touches_long_lines;
                        neighbour_line->state.initialized                = true;
                    }
                }

                if (can_line_note_be_removed(propagation_line)) {
                    // Remove the current node and propagate its removal to the previous sections.
                    propagation_line.is_removed = true;
                    propagate_line_node_remove(propagation_line);
                }
            }
        }
    }

    // Create lines sections without filtered-out lines.
    std::vector<Lines> lines_sections_out(line_nodes_sections.size());
    for (const std::vector<LineNode> &line_nodes_section : line_nodes_sections) {
        const size_t section_idx = &line_nodes_section - line_nodes_sections.data();

        for (const LineNode &line_node : line_nodes_section) {
            if (!line_node.is_removed) {
                lines_sections_out[section_idx].emplace_back(line_node.line);
            }
        }
    }

    return lines_sections_out;
}

void split_solid_surface(size_t layer_id, const SurfaceFill &fill, ExPolygons &normal_infill, ExPolygons &narrow_infill)
{
    assert(fill.surface.surface_type == stInternalSolid);

    const bool line_based_pattern =
        fill.params.pattern == ipRectilinear || fill.params.pattern == ipMonotonic ||
        fill.params.pattern == ipMonotonicLine || fill.params.pattern == ipAlignedRectilinear;

    // ORCA: For non-line patterns, split by a geometric "core" so only thin areas get rerouted.
    if (!line_based_pattern) {
        const coord_t scaled_spacing = scaled<coord_t>(fill.params.spacing);

        // Each expolygon is split on its own, so they run in parallel and are collected in their original order.
        std::vector<std::pair<ExPolygons, ExPolygons>> split_parts(fill.expolygons.size()); // normal, narrow
        tbb::parallel_for(size_t(0), fill.expolygons.size(), [&](size_t idx) {
            const ExPolygon &expolygon = fill.expolygons[idx];
            Polygons filled_area = to_polygons(expolygon);

            // "Core" area: open (erode+dilate) to drop thin features, then clamp back to the original polygon.
            Polygons inner_area  = intersection(filled_area, opening(filled_area, scaled_spacing, scaled_spacing));

            if (inner_area.empty()) {
                split_parts[idx].second.emplace_back(expolygon);
                return;
            }

            ExPolygons inner_ex = union_ex(inner_area);
            ExPolygons expolys{expolygon};
            split_parts[idx].second = diff_ex(expolys, inner_ex);         // narrow infill area
            split_parts[idx].first  = intersection_ex(expolys, inner_ex); // normal infill area
        });
        for (auto &[normal_ex, narrow_ex] : split_parts) {
            append(normal_infill, std::move(normal_ex));
            append(narrow_infill, std::move(narrow_ex));
        }

        return;
    }

    Polygons normal_fill_areas;  // Areas that filled with normal infill

    constexpr double connect_extrusions = true;

    const coord_t scaled_spacing                      = scaled<coord_t>(fill.params.spacing);
    double        distance_limit_reconnection         = 2.0 * double(scaled_spacing);
    double        squared_distance_limit_reconnection = distance_limit_reconnection * distance_limit_reconnection;
    // Calculate infill direction, see Fill::_infill_direction
    double        base_angle                          = fill.params.angle + float(M_PI / 2.);
    // For pattern other than ipAlignedRectilinear, the angle are alternated
    if (fill.params.pattern != ipAlignedRectilinear) {
        size_t idx = layer_id / fill.surface.thickness_layers;
        base_angle += (idx & 1) ? float(M_PI / 2.) : 0;
    }
    const double aligning_angle = -base_angle + PI;

    // Each expolygon is reconstructed on its own, so they run in parallel and are collected in their original order.
    std::vector<Polygons> split_reconstructed(fill.expolygons.size());
    tbb::parallel_for(size_t(0), fill.expolygons.size(), [&](size_t expolygon_idx) {
        const ExPolygon &expolygon = fill.expolygons[expolygon_idx];
        Polygons filled_area = to_polygons(expolygon);
        polygons_rotate(filled_area, aligning_angle);
        BoundingBox bb = get_extents(filled_area);

        // The opening below removes anything narrower than this, and without an inner area there is nothing to reconstruct.
        if (std::min(bb.size().x(), bb.size().y()) < 4 * scaled_spacing - SCALED_EPSILON)
            return;

        Polygons inner_area = intersection(filled_area, opening(filled_area, 2 * scaled_spacing, 3 * scaled_spacing));

        inner_area = shrink(inner_area, scaled_spacing * 0.5 - scaled<double>(fill.params.overlap));
        if (inner_area.empty())
            return;

        AABBTreeLines::LinesDistancer<Line> area_walls{to_lines(inner_area)};

        const size_t  n_vlines = (bb.max.x() - bb.min.x() + scaled_spacing - 1) / scaled_spacing;
        const coord_t y_min    = bb.min.y();
        const coord_t y_max    = bb.max.y();
        Lines         vertical_lines(n_vlines);
        for (size_t i = 0; i < n_vlines; i++) {
            coord_t x           = bb.min.x() + i * double(scaled_spacing);
            vertical_lines[i].a = Point{x, y_min};
            vertical_lines[i].b = Point{x, y_max};
        }

        if (!vertical_lines.empty()) {
            vertical_lines.push_back(vertical_lines.back());
            vertical_lines.back().a = Point{coord_t(bb.min.x() + n_vlines * double(scaled_spacing) + scaled_spacing * 0.5), y_min};
            vertical_lines.back().b = Point{vertical_lines.back().a.x(), y_max};
        }

        std::vector<Lines> polygon_sections(n_vlines);

        for (size_t i = 0; i < n_vlines; i++) {
            const auto intersections = area_walls.intersections_with_line<true>(vertical_lines[i]);

            for (int intersection_idx = 0; intersection_idx < int(intersections.size()) - 1; intersection_idx++) {
                const auto &a = intersections[intersection_idx];
                const auto &b = intersections[intersection_idx + 1];
                if (area_walls.outside((a.first + b.first) / 2) < 0) {
                    if (std::abs(a.first.y() - b.first.y()) > scaled_spacing) {
                        polygon_sections[i].emplace_back(a.first, b.first);
                    }
                }
            }
        }

        polygon_sections = filter_vibrating_extrusions(polygon_sections);

        Polygons reconstructed_area{};
        // reconstruct polygon from polygon sections
        {
            struct TracedPoly
            {
                Points lows;
                Points highs;
            };

            std::vector<std::vector<Line>> polygon_sections_w_width = polygon_sections;
            for (auto &slice : polygon_sections_w_width) {
                for (Line &l : slice) {
                    l.a -= Point{0.0, 0.5 * scaled_spacing};
                    l.b += Point{0.0, 0.5 * scaled_spacing};
                }
            }

            std::vector<TracedPoly> current_traced_polys;
            for (const auto &polygon_slice : polygon_sections_w_width) {
                std::unordered_set<const Line *> used_segments;
                for (TracedPoly &traced_poly : current_traced_polys) {
                    auto candidates_begin = std::upper_bound(polygon_slice.begin(), polygon_slice.end(), traced_poly.lows.back(),
                                                             [](const Point &low, const Line &seg) { return seg.b.y() > low.y(); });
                    auto candidates_end   = std::upper_bound(polygon_slice.begin(), polygon_slice.end(), traced_poly.highs.back(),
                                                             [](const Point &high, const Line &seg) { return seg.a.y() > high.y(); });

                    bool segment_added = false;
                    for (auto candidate = candidates_begin; candidate != candidates_end && !segment_added; candidate++) {
                        if (used_segments.find(&(*candidate)) != used_segments.end()) {
                            continue;
                        }
                        if (connect_extrusions && (traced_poly.lows.back() - candidates_begin->a).cast<double>().squaredNorm() <
                                                      squared_distance_limit_reconnection) {
                            traced_poly.lows.push_back(candidates_begin->a);
                        } else {
                            traced_poly.lows.push_back(traced_poly.lows.back() + Point{scaled_spacing / 2, coord_t(0)});
                            traced_poly.lows.push_back(candidates_begin->a - Point{scaled_spacing / 2, 0});
                            traced_poly.lows.push_back(candidates_begin->a);
                        }

                        if (connect_extrusions && (traced_poly.highs.back() - candidates_begin->b).cast<double>().squaredNorm() <
                                                      squared_distance_limit_reconnection) {
                            traced_poly.highs.push_back(candidates_begin->b);
                        } else {
                            traced_poly.highs.push_back(traced_poly.highs.back() + Point{scaled_spacing / 2, 0});
                            traced_poly.highs.push_back(candidates_begin->b - Point{scaled_spacing / 2, 0});
                            traced_poly.highs.push_back(candidates_begin->b);
                        }
                        segment_added = true;
                        used_segments.insert(&(*candidates_begin));
                    }

                    if (!segment_added) {
                        // Zero or multiple overlapping segments. Resolving this is nontrivial,
                        // so we just close this polygon and maybe open several new. This will hopefully happen much less often
                        traced_poly.lows.push_back(traced_poly.lows.back() + Point{scaled_spacing / 2, 0});
                        traced_poly.highs.push_back(traced_poly.highs.back() + Point{scaled_spacing / 2, 0});
                        Polygon &new_poly = reconstructed_area.emplace_back(std::move(traced_poly.lows));
                        new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(), traced_poly.highs.rend());
                        traced_poly.lows.clear();
                        traced_poly.highs.clear();
                    }
                }

                current_traced_polys.erase(std::remove_if(current_traced_polys.begin(), current_traced_polys.end(),
                                                          [](const TracedPoly &tp) { return tp.lows.empty(); }),
                                           current_traced_polys.end());

                for (const auto &segment : polygon_slice) {
                    if (used_segments.find(&segment) == used_segments.end()) {
                        TracedPoly &new_tp = current_traced_polys.emplace_back();
                        new_tp.lows.push_back(segment.a - Point{scaled_spacing / 2, 0});
                        new_tp.lows.push_back(segment.a);
                        new_tp.highs.push_back(segment.b - Point{scaled_spacing / 2, 0});
                        new_tp.highs.push_back(segment.b);
                    }
                }
            }

            // add not closed polys
            for (TracedPoly &traced_poly : current_traced_polys) {
                Polygon &new_poly = reconstructed_area.emplace_back(std::move(traced_poly.lows));
                new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(), traced_poly.highs.rend());
            }
        }

        split_reconstructed[expolygon_idx] = std::move(reconstructed_area);
    });
    for (Polygons &reconstructed_area : split_reconstructed)
        polygons_append(normal_fill_areas, std::move(reconstructed_area));

    polygons_rotate(normal_fill_areas, -aligning_angle);

    // Do the split
    ExPolygons normal_fill_areas_ex = union_safety_offset_ex(normal_fill_areas);
    ExPolygons narrow_fill_areas    = diff_ex(fill.expolygons, normal_fill_areas_ex);

    std::vector<BoundingBox> normal_fill_bboxes;
    normal_fill_bboxes.reserve(normal_fill_areas_ex.size());
    for (const ExPolygon &expolygon : normal_fill_areas_ex)
        normal_fill_bboxes.emplace_back(get_extents(expolygon));

    // Merge very small areas that is smaller than a single line width to the normal infill if they touches
    for (auto iter = narrow_fill_areas.begin(); iter != narrow_fill_areas.end();) {
        // An area with no normal infill within reach of the expansion below has nothing to merge into.
        // The expansion grows a sharp corner by at most DefaultMiterLimit times its distance, which is less than the spacing.
        const BoundingBox reach = get_extents(*iter).inflated(scaled_spacing);
        if (std::none_of(normal_fill_bboxes.begin(), normal_fill_bboxes.end(), [&reach](const BoundingBox &bbox) { return bbox.overlap(reach); })) {
            iter++;
            continue;
        }
        auto shrinked_expoly = offset_ex(*iter, -scaled_spacing * 0.5);
        if (shrinked_expoly.empty()) {
            // Too small! Check if it touches any normal infills
            auto     expanede_exploy          = offset_ex(*iter, scaled_spacing * 0.3);
            Polygons normal_fill_area_clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(normal_fill_areas_ex, get_extents(expanede_exploy));
            auto     touch_check              = intersection_ex(normal_fill_area_clipped, expanede_exploy);
            if (!touch_check.empty()) {
                normal_fill_areas_ex.emplace_back(*iter);
                normal_fill_bboxes.emplace_back(get_extents(*iter));
                iter = narrow_fill_areas.erase(iter);
                continue;
            }
        }
        iter++;
    }

    if (narrow_fill_areas.empty()) {
        // No split needed
        return;
    }

    // Expand the normal infills to avoid gaps between normal and narrow infills.
    // The inner_area was shrunk by scaled_spacing * 0.5, so we need to expand
    // by at least that amount to ensure proper coverage and avoid gaps.
    normal_infill = intersection_ex(offset_ex(normal_fill_areas_ex, scaled_spacing * 0.5), fill.expolygons);
    narrow_infill = narrow_fill_areas;

#ifdef DEBUG_SURFACE_SPLIT
    {
        BoundingBox bbox   = get_extents(fill.expolygons);
        bbox.offset(scale_(1.));
        ::Slic3r::SVG svg(debug_out_path("surface_split_%d.svg", layer_id), bbox);
        svg.draw(to_lines(fill.expolygons), "red", scale_(0.1));
        svg.draw(normal_infill, "blue", 0.5);
        svg.draw(narrow_infill, "green", 0.5);
        svg.Close();
    }
#endif
}

// Orca: what holds a bridge over the layer below.
enum class BridgeHold { Everywhere, BothSides, OneSide };

// walls: how far the bridge may be from the edge of the layer.
static BridgeHold bridge_hold(const ExPolygon &bridge, const ExPolygons &lower_slices, float walls)
{
    const float      reach   = scaled<float>(0.5);
    const Polygons   lower   = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_slices, get_extents(bridge).inflated(walls + reach));
    const ExPolygons hanging = opening_ex(diff_ex(bridge, lower), scaled<float>(0.05));
    if (area(hanging) < 0.05 * bridge.area())
        return BridgeHold::Everywhere;

    const Polygons touching    = expand(lower, scaled<float>(0.1));
    const Polygons below_walls = expand(lower, walls);
    // Out of reach of lines between two supports, and the ends in the air of lines in the best direction. The limits are
    // those the extra perimeters on overhangs use to leave an area to the bridges.
    double out_of_reach = 0., open_ends = 0., outline = 0.;
    for (const ExPolygon &piece : hanging) {
        Polylines held;
        for (const Polyline &edge : to_polylines(piece)) {
            const size_t before = held.size();
            append(held, intersection_pl(edge, touching));
            // A thin wall may end below the walls beside the bridge. Its ends do not hold the edges past them.
            for (Polyline &part : intersection_pl(edge, below_walls)) {
                // Clipping an empty polyline reads past its end.
                part.clip_end(walls);
                if (part.is_valid())
                    part.clip_start(walls);
                if (part.is_valid())
                    held.emplace_back(std::move(part));
            }
            // The outline, or a hole, that nothing holds.
            if (held.size() == before)
                return BridgeHold::OneSide;
        }
        const Polygons polygons = to_polygons(piece);
        const Polygons anchors  = offset(held, scaled<float>(0.1));
        out_of_reach += area(diff(polygons, expand(Geometry::convex_hull(anchors), reach)));
        open_ends    += std::get<1>(detect_bridging_direction(to_lines(diff_pl(to_polylines(polygons), anchors)), polygons));
        outline      += total_length(polygons);
    }
    return out_of_reach >= 0.2 * area(hanging) || open_ends >= 0.2 * outline ? BridgeHold::OneSide : BridgeHold::BothSides;
}

// Orca: the pattern of an external bridge, with Auto resolved.
static InfillPattern bridge_pattern(const ExPolygon &bridge, const LayerRegion &layerm)
{
    const Layer             &layer     = *layerm.layer();
    const PrintRegionConfig &config    = layerm.region().config();
    const bool          automatic = config.bridge_pattern == ipAuto;
    const InfillPattern held      = automatic ? ipRectilinear : config.bridge_pattern.value;
    InfillPattern       cantilever = automatic ? ipAuto : config.cantilever_bridge_pattern.value;
    if (cantilever == ipAuto)
        cantilever = layer.object()->config().enable_support ? held : ipWave;
    else if (cantilever == ipSame)
        cantilever = held;
    if ((held == cantilever && ! is_wave_pattern(held)) || layer.lower_layer == nullptr)
        return held;
    switch (bridge_hold(bridge, layer.lower_layer->lslices, float(config.wall_loops * layerm.flow(frPerimeter).scaled_width()))) {
    case BridgeHold::OneSide:   return cantilever;
    case BridgeHold::BothSides: return held;
    // Waves are too thick for a bridge that lies on another one.
    default:                    return is_wave_pattern(held) ? ipRectilinear : held;
    }
}

std::vector<SurfaceFill> group_fills(const Layer &layer, LockRegionParam &lock_param)
{
	std::vector<SurfaceFill> surface_fills;
	// Fill in a map of a region & surface to SurfaceFillParams.
	std::set<SurfaceFillParams> 						set_surface_params;
	std::vector<std::vector<const SurfaceFillParams*>> 	region_to_surface_params(layer.regions().size(), std::vector<const SurfaceFillParams*>());
    SurfaceFillParams									params;
    bool 												has_internal_voids = false;
	const PrintObjectConfig&							object_config = layer.object()->config();

	auto append_flow_param = [](std::map<Flow, ExPolygons> &flow_params, Flow flow, const ExPolygon &exp) {
        auto it = flow_params.find(flow);
        if (it == flow_params.end())
            flow_params.insert({flow, {exp}});
        else
            it->second.push_back(exp);
    };

	auto append_density_param = [](std::map<float, ExPolygons> &density_params, float density, const ExPolygon &exp) {
        auto it = density_params.find(density);
        if (it == density_params.end())
            density_params.insert({density, {exp}});
        else
            it->second.push_back(exp);
    };

	for (size_t region_id = 0; region_id < layer.regions().size(); ++ region_id) {
		const LayerRegion  &layerm = *layer.regions()[region_id];
		region_to_surface_params[region_id].assign(layerm.fill_surfaces.size(), nullptr);
	    for (const Surface &surface : layerm.fill_surfaces.surfaces)
	        if (surface.surface_type == stInternalVoid)
	        	has_internal_voids = true;
	        else {
		        const PrintRegionConfig &region_config = layerm.region().config();
		        FlowRole extrusion_role = surface.is_top() ? frTopSolidInfill : (surface.is_solid() ? frSolidInfill : frInfill);
		        bool     is_bridge 	    = layer.id() > 0 && surface.is_bridge();
		        params.extruder 	 = layerm.region().extruder(extrusion_role);
		        params.pattern 		 = region_config.sparse_infill_pattern.value;
		        params.density       = float(region_config.sparse_infill_density);
                params.lateral_lattice_angle_1 = region_config.lateral_lattice_angle_1;
                params.lateral_lattice_angle_2 = region_config.lateral_lattice_angle_2;
                params.infill_overhang_angle = region_config.infill_overhang_angle;
                params.center_of_surface_pattern = region_config.center_of_surface_pattern;
                if (params.pattern == ipLockedZag) {
                    params.infill_lock_depth = scale_(region_config.infill_lock_depth);
                    params.skin_infill_depth = scale_(region_config.skin_infill_depth);
                }
                if (params.pattern == ipCrossZag || params.pattern == ipLockedZag) {
                    params.symmetric_infill_y_axis = region_config.symmetric_infill_y_axis;
                } else if (params.pattern == ipZigZag) {
                    params.symmetric_infill_y_axis = region_config.symmetric_infill_y_axis;
                } else if (params.pattern == ip3DHoneycomb) {
                    params.infill_complete_top = region_config.infill_complete_top;
                }

                if (surface.is_solid()) {
                    if (surface.is_external() && !is_bridge) {
                        if (surface.is_top()) {
                            params.pattern = region_config.top_surface_pattern.value;
                            params.density = float(region_config.top_surface_density);
                            if (params.density <= 0.0f) continue;
                        } else { // Surface is bottom
                            params.pattern = region_config.bottom_surface_pattern.value;
                            params.density = float(region_config.bottom_surface_density);
                        }
                    } else if (surface.is_solid_infill()) {
                        params.pattern = region_config.internal_solid_infill_pattern.value;
                        params.density = 100.f;
                    } else {
                        const InfillPattern pattern = surface.is_external() ? bridge_pattern(surface.expolygon, layerm) : ipRectilinear;
                        if (pattern != ipRectilinear || (surface.is_external() && region_config.bridge_global_fill))
                            params.pattern = pattern;
                        else if (region_config.top_surface_pattern == ipMonotonic || region_config.top_surface_pattern == ipMonotonicLine)
                            params.pattern = ipMonotonic;
                        else
                            params.pattern = ipRectilinear;
                        params.density = 100.f;
                    }
                } else if (params.density <= 0)
                    continue;

				params.extrusion_role = erInternalInfill;
                if (is_bridge) {
                    if (surface.is_internal_bridge())
                        params.extrusion_role = erInternalBridgeInfill;
                    else
                        params.extrusion_role = erBridgeInfill;
                } else if (surface.is_solid()) {
                    if (surface.is_top()) {
                        params.extrusion_role = erTopSolidInfill;
                    } else if (surface.is_bottom()) {
                        params.extrusion_role = erBottomSurface;
                    } else {
                        params.extrusion_role = erSolidInfill;
                    }
                }
                if (params.extrusion_role == erTopSolidInfill)
                    params.extruder = region_config.top_surface_filament_id;
                else if (params.extrusion_role == erBottomSurface)
                    params.extruder = region_config.bottom_surface_filament_id;
                else if (params.extrusion_role == erSolidInfill)
                    params.extruder = region_config.internal_solid_filament_id;
                // Orca: forced fill order applies only to top/bottom surfaces and bridges filled with a
                // center-based pattern; everything else stays at Default to keep batching together.
                params.fill_order  = SurfaceFillOrder::Default;
                params.global_fill = false;
                if (params.pattern == ipConcentric || params.pattern == ipContourConcentric || params.pattern == ipSpiralInset ||
                    params.pattern == ipArchimedeanChords || params.pattern == ipOctagramSpiral) {
                    if (params.extrusion_role == erTopSolidInfill)
                        params.fill_order = region_config.top_surface_fill_order.value;
                    else if (params.extrusion_role == erBottomSurface)
                        params.fill_order = region_config.bottom_surface_fill_order.value;
                    else if (params.extrusion_role == erBridgeInfill)
                        // Orca: never Default, whose shortest path may lay a loop in the air before those that hold it.
                        params.fill_order = region_config.bridge_fill_order == SurfaceFillOrder::Outward ? SurfaceFillOrder::Outward : SurfaceFillOrder::Inward;
                }
                if (is_global_fill_pattern(params.pattern) &&
                    ((params.extrusion_role == erTopSolidInfill && region_config.top_surface_global_fill) ||
                     (params.extrusion_role == erBottomSurface && region_config.bottom_surface_global_fill) ||
                     (params.extrusion_role == erBridgeInfill && region_config.bridge_global_fill))) {
                    // Orca: a fill order already prints rings and spirals along their own path, across the holes.
                    if (params.pattern == ipMonotonicLine || params.pattern == ipRectilinear || params.pattern == ipAlignedRectilinear)
                        params.global_fill = true;
                    else if (params.fill_order == SurfaceFillOrder::Default)
                        params.fill_order = params.pattern == ipContourConcentric ? SurfaceFillOrder::Inward : SurfaceFillOrder::Outward;
                } else if (params.pattern == ipOneWayRectilinear)
                    params.global_fill = true;
                // Orca: apply fill multiline only for sparse infill
                params.multiline = params.extrusion_role == erInternalInfill ? int(region_config.fill_multiline) : 1;
                // Orca: resolved, so the regions printing the same paths share a fill.
                params.infill_strategy = params.extrusion_role != erInternalInfill || !has_infill_strategy(params.pattern) ? InfillStrategy::Default :
                                         is_non_crossing_strategy(region_config.sparse_infill_strategy.value, params.multiline) ? InfillStrategy::NonCrossing : InfillStrategy::Crossing;

                // Orca: Pass through separated_infills only where it can move the pattern.
                params.separated_infills = region_config.separated_infills && is_separable_infill_pattern(params.pattern) &&
                                           params.extrusion_role != erTopSolidInfill && params.extrusion_role != erBottomSurface;

                // Orca: only the TPMS sparse infill is graded; reset otherwise, as params is reused.
                params.adaptive_infill_mode = is_adaptive_infill_pattern(params.pattern) && params.extrusion_role == erInternalInfill ?
                                           region_config.adaptive_infill_mode.value : AdaptiveInfillMode::Disabled;
                const bool adaptive_infill_mode      = params.adaptive_infill_mode != AdaptiveInfillMode::Disabled;
                params.adaptive_infill_interior_density  = adaptive_infill_mode ? std::max(1.f, float(region_config.adaptive_infill_interior_density)) : 0.f;
                params.adaptive_infill_gradient = adaptive_infill_mode ? region_config.adaptive_infill_gradient.value : AdaptiveInfillGradient::Linear;

                // Pass through gyroid_optimized only when the effective pattern is Gyroid,
                // so non-Gyroid fills do not differ in SurfaceFillParams by an irrelevant flag
                // (which would unnecessarily split fill batching). Adaptive density replaces it.
                // Stored on SurfaceFillParams; copied to FillParams during conversion.
                params.gyroid_optimized = (params.pattern == ipGyroid) && region_config.gyroid_optimized && !adaptive_infill_mode;

                // ORCA: Align infill angle to model
                float align_offset = 0.f;
                if (region_config.align_infill_direction_to_model) {
                    auto m       = layer.object()->trafo().matrix();
                    align_offset = atan2((float) m(1, 0), (float) m(0, 0));
                }

                params.pattern_mode = 0;
                params.shift        = Point(0, 0);
                if (params.extrusion_role == erInternalInfill) {
                    params.fixed_angle = !region_config.sparse_infill_rotate_template.value.empty();
                    if (params.fixed_angle && params.pattern == ipHilbertCurve)
                        params.pattern_mode = 3;
                    InfillParams complex(calculate_infill_position_rad(layer.object(), layer.id(),
                                                                        align_offset + (params.fixed_angle ?
                                                                            0. : Geometry::deg2rad(region_config.infill_direction.value)),
                                                                        region_config.sparse_infill_rotate_template.value,
                                                                        params.density, params.multiline,
                                                                        infill_template_line_width(*layer.object(), layerm.region(), frInfill)));
                    params.angle       = complex.angle;
                    params.shift       = complex.shift.cast<coord_t>();
                    params.density     = complex.density;
                    params.multiline   = complex.multiline;

                    // Orca: the smoothing factor only applies to the sparse infill patterns that
                    // implement it. The fills clamp and validate the value themselves.
                    if (is_smoothable_infill_pattern(params.pattern, params.multiline, params.infill_strategy))
                        params.smooth_factor = 0.01 * region_config.sparse_infill_smooth_factor.value;
                } else {
                    const bool top_layer_direction_set    = surface.is_top() && region_config.top_layer_direction.value >= 0.;
                    const bool bottom_layer_direction_set = surface.is_bottom() && region_config.bottom_layer_direction.value >= 0.;
                    if (top_layer_direction_set || bottom_layer_direction_set) {
                        params.angle       = align_offset + Geometry::deg2rad(top_layer_direction_set ?
                                                                                  region_config.top_layer_direction.value :
                                                                                  region_config.bottom_layer_direction.value);
                        params.fixed_angle = true;
                    } else {
                        params.fixed_angle = !region_config.solid_infill_rotate_template.value.empty();
                        if (params.fixed_angle && params.pattern == ipHilbertCurve)
                            params.pattern_mode = 3;
                        InfillParams complex(calculate_infill_position_rad(layer.object(), layer.id(),
                                                                            align_offset + (params.fixed_angle ?
                                                                                0. : Geometry::deg2rad(region_config.solid_infill_direction.value)),
                                                                            region_config.solid_infill_rotate_template.value, 100., 1,
                                                                            infill_template_line_width(*layer.object(), layerm.region(), frSolidInfill)));
                        params.angle = complex.angle;
                        params.shift = complex.shift.cast<coord_t>();
                    }
                }
                params.bridge_angle = float(surface.bridge_angle);

                // Calculate the actual flow we'll be using for this infill.
		        params.bridge = is_bridge || Fill::use_bridge_flow(params.pattern);
                const bool is_thick_bridge = surface.is_bridge() && (surface.is_internal_bridge() ? object_config.thick_internal_bridges : object_config.thick_bridges);
				params.flow   = params.bridge ?
					//Orca: enable thick bridge based on config
					layerm.bridging_flow(extrusion_role, is_thick_bridge) :
					layerm.flow(extrusion_role, (surface.thickness == -1) ? layer.height : surface.thickness);

				params.role_speed = 0;
				params.role_flow_ratio = 1.;
                const size_t role_extruder_id = layer.get_extruder_id(params.extruder);
                if (params.extrusion_role == erBridgeInfill) {
                    params.role_speed = is_wave_pattern(params.pattern) ? region_config.get_abs_value_at("wave_bridge_speed", role_extruder_id) :
                                                                          region_config.bridge_speed.get_at(role_extruder_id);
                    params.role_volumetric_flow = region_config.bridge_volumetric_flow.get_at(role_extruder_id);
                } else if (params.extrusion_role == erInternalBridgeInfill) {
                    params.role_speed = region_config.get_abs_value_at("internal_bridge_speed", role_extruder_id);
                    params.role_volumetric_flow = region_config.internal_bridge_volumetric_flow.get_at(role_extruder_id);
                } else if (params.extrusion_role == erInternalInfill) {
                    params.role_speed = region_config.sparse_infill_speed.get_at(role_extruder_id);
                    params.role_volumetric_flow = region_config.sparse_infill_volumetric_flow.get_at(role_extruder_id);
                    // Orca: a modifier's sparse infill flow ratio is lost if its fill merges with another region's.
                    if (object_config.set_other_flow_ratios)
                        params.role_flow_ratio = region_config.sparse_infill_flow_ratio;
                } else if (params.extrusion_role == erTopSolidInfill) {
                    params.role_speed = region_config.top_surface_speed.get_at(role_extruder_id);
                    params.role_volumetric_flow = region_config.top_surface_volumetric_flow.get_at(role_extruder_id);
                } else if (params.extrusion_role == erSolidInfill) {
                    params.role_speed = region_config.internal_solid_infill_speed.get_at(role_extruder_id);
                    params.role_volumetric_flow = region_config.internal_solid_infill_volumetric_flow.get_at(role_extruder_id);
                }
				// Calculate flow spacing for infill pattern generation.
		        if (surface.is_solid() || is_bridge) {
		            if (is_wave_pattern(params.pattern) && region_config.thick_wave_bridges) {
		                // Orca: lines in the air stay round, and melt into the one beside them only when laid closer than they are
		                // wide: 0.15 mm3/mm every 0.35 mm with a 0.4 mm nozzle, from the wave overhang research.
		                params.flow    = Flow::bridging_flow(1.09f * layerm.bridging_flow(extrusion_role, true).width(), params.flow.nozzle_diameter());
		                params.spacing = 0.8 * params.flow.width();
		            } else
		                params.spacing = params.flow.spacing();
		            // Don't limit anchor length for solid or bridging infill.
		            // Orca: except for lines that print on their own.
		            params.anchor_length = params.pattern == ipOneWayRectilinear ? 0.f : 1000.f;
					params.anchor_length_max = params.anchor_length;
		        } else {
					// Internal infill. Calculating infill line spacing independent of the current layer height and 1st layer status,
					// so that internall infill will be aligned over all layers of the current region.
		            params.spacing = layerm.region().flow(*layer.object(), frInfill, layer.object()->config().layer_height, false).spacing();
		            // Anchor a sparse infill to inner perimeters with the following anchor length:
			        params.anchor_length = float(region_config.infill_anchor);
					if (region_config.infill_anchor.percent)
						params.anchor_length = float(params.anchor_length * 0.01 * params.spacing);
					params.anchor_length_max = float(region_config.infill_anchor_max);
					if (region_config.infill_anchor_max.percent)
						params.anchor_length_max = float(params.anchor_length_max * 0.01 * params.spacing);
					params.anchor_length = std::min(params.anchor_length, params.anchor_length_max);
				}

				//get locked region param
				if (params.pattern == ipLockedZag){
					const PrintObject *object = layerm.layer()->object();
					auto nozzle_diameter = float(nozzle_diameter_for_filament(object->print()->config(), layerm.region().extruder(extrusion_role), object->print()->filament_map_assigns_tools()));
					Flow skin_flow = params.bridge ? params.flow : Flow::new_from_config_width(extrusion_role, region_config.skin_infill_line_width, nozzle_diameter, float((surface.thickness == -1) ? layer.height : surface.thickness));
					//add skin flow
					append_flow_param(lock_param.skin_flow_params, skin_flow, surface.expolygon);

					Flow skeleton_flow = params.bridge ? params.flow : Flow::new_from_config_width(extrusion_role, region_config.skeleton_infill_line_width, nozzle_diameter, float((surface.thickness == -1) ? layer.height : surface.thickness)) ;
					// add skeleton flow
					append_flow_param(lock_param.skeleton_flow_params, skeleton_flow, surface.expolygon);

					// add skin density
					append_density_param(lock_param.skin_density_params, float(0.01 * region_config.skin_infill_density), surface.expolygon);

					// add skin density
					append_density_param(lock_param.skeleton_density_params, float(0.01 * region_config.skeleton_infill_density), surface.expolygon);

				}

                auto it_params = set_surface_params.find(params);

		        if (it_params == set_surface_params.end())
		        	it_params = set_surface_params.insert(it_params, params);
		        region_to_surface_params[region_id][&surface - &layerm.fill_surfaces.surfaces.front()] = &(*it_params);
		    }
	}

	surface_fills.reserve(set_surface_params.size());
	for (const SurfaceFillParams &params : set_surface_params) {
		const_cast<SurfaceFillParams&>(params).idx = surface_fills.size();
		surface_fills.emplace_back(params);
	}

	for (size_t region_id = 0; region_id < layer.regions().size(); ++ region_id) {
		const LayerRegion &layerm = *layer.regions()[region_id];
	    for (const Surface &surface : layerm.fill_surfaces.surfaces)
	        if (surface.surface_type != stInternalVoid) {
	        	const SurfaceFillParams *params = region_to_surface_params[region_id][&surface - &layerm.fill_surfaces.surfaces.front()];
				if (params != nullptr) {
	        		SurfaceFill &fill = surface_fills[params->idx];
                    if (fill.region_id == size_t(-1)) {
	        			fill.region_id = region_id;
	        			fill.surface = surface;
            		    fill.surface.bridge_angle = params->bridge_angle;
	        			fill.expolygons.emplace_back(std::move(fill.surface.expolygon));
						//BBS
						fill.region_id_group.push_back(region_id);
						fill.no_overlap_expolygons = layerm.fill_no_overlap_expolygons;
					} else {
						fill.expolygons.emplace_back(surface.expolygon);
						//BBS
						auto t = find(fill.region_id_group.begin(), fill.region_id_group.end(), region_id);
						if (t == fill.region_id_group.end()) {
							fill.region_id_group.push_back(region_id);
							fill.no_overlap_expolygons = union_ex(fill.no_overlap_expolygons, layerm.fill_no_overlap_expolygons);
						}
					}
				}
	        }
	}

	{
		Polygons all_polygons;
		for (SurfaceFill &fill : surface_fills)
			if (! fill.expolygons.empty()) {
				if (fill.expolygons.size() > 1 || ! all_polygons.empty()) {
					Polygons polys = to_polygons(std::move(fill.expolygons));
		            // Make a union of polygons, use a safety offset, subtract the preceding polygons.
				    // Bridges are processed first (see SurfaceFill::operator<())
		            fill.expolygons = all_polygons.empty() ? union_safety_offset_ex(polys) : diff_ex(polys, all_polygons, ApplySafetyOffset::Yes);
					append(all_polygons, std::move(polys));
				} else if (&fill != &surface_fills.back())
					append(all_polygons, to_polygons(fill.expolygons));
	        }
	}

    // we need to detect any narrow surfaces that might collapse
    // when adding spacing below
    // such narrow surfaces are often generated in sloping walls
    // by bridge_over_infill() and combine_infill() as a result of the
    // subtraction of the combinable area from the layer infill area,
    // which leaves small areas near the perimeters
    // we are going to grow such regions by overlapping them with the void (if any)
    // TODO: detect and investigate whether there could be narrow regions without
    // any void neighbors
    if (has_internal_voids) {
    	// Internal voids are generated only if "infill_only_where_needed" or "infill_every_layers" are active.
        coord_t  distance_between_surfaces = 0;
        Polygons surfaces_polygons;
        Polygons voids;
		int      region_internal_infill = -1;
		int		 region_solid_infill = -1;
		int		 region_some_infill = -1;
    	for (SurfaceFill &surface_fill : surface_fills)
			if (! surface_fill.expolygons.empty()) {
    			distance_between_surfaces = std::max(distance_between_surfaces, surface_fill.params.flow.scaled_spacing());
				append((surface_fill.surface.surface_type == stInternalVoid) ? voids : surfaces_polygons, to_polygons(surface_fill.expolygons));
				if (surface_fill.surface.surface_type == stInternalSolid)
					region_internal_infill = (int)surface_fill.region_id;
				if (surface_fill.surface.is_solid())
					region_solid_infill = (int)surface_fill.region_id;
				if (surface_fill.surface.surface_type != stInternalVoid)
					region_some_infill = (int)surface_fill.region_id;
			}
    	if (! voids.empty() && ! surfaces_polygons.empty()) {
    		// First clip voids by the printing polygons, as the voids were ignored by the loop above during mutual clipping.
    		voids = diff(voids, surfaces_polygons);
	        // Corners of infill regions, which would not be filled with an extrusion path with a radius of distance_between_surfaces/2
	        Polygons collapsed = diff(
	            surfaces_polygons,
				opening(surfaces_polygons, float(distance_between_surfaces /2), float(distance_between_surfaces / 2 + ClipperSafetyOffset)));
	        //FIXME why the voids are added to collapsed here? First it is expensive, second the result may lead to some unwanted regions being
	        // added if two offsetted void regions merge.
	        // polygons_append(voids, collapsed);
	        ExPolygons extensions = intersection_ex(expand(collapsed, float(distance_between_surfaces)), voids, ApplySafetyOffset::Yes);
	        // Now find an internal infill SurfaceFill to add these extrusions to.
	        SurfaceFill *internal_solid_fill = nullptr;
			unsigned int region_id = 0;
			if (region_internal_infill != -1)
				region_id = region_internal_infill;
			else if (region_solid_infill != -1)
				region_id = region_solid_infill;
			else if (region_some_infill != -1)
				region_id = region_some_infill;
			const LayerRegion& layerm = *layer.regions()[region_id];
	        for (SurfaceFill &surface_fill : surface_fills)
	        	if (surface_fill.surface.surface_type == stInternalSolid && std::abs(layer.height - surface_fill.params.flow.height()) < EPSILON) {
	        		internal_solid_fill = &surface_fill;
	        		break;
	        	}
	        if (internal_solid_fill == nullptr) {
	        	// Produce another solid fill.
		        params.extruder 	 = layerm.region().extruder(frSolidInfill);
                const auto top_pattern = layerm.region().config().top_surface_pattern;
                if(top_pattern == ipMonotonic || top_pattern == ipMonotonicLine)
                    params.pattern = top_pattern;
                else
                    params.pattern 		 = ipRectilinear;
	            params.density 		 = 100.f;
		        params.extrusion_role = erSolidInfill;
		        const PrintRegionConfig &region_config = layerm.region().config();

                params.fixed_angle = !region_config.solid_infill_rotate_template.value.empty();
                params.angle = calculate_infill_rotation_angle(layer.object(), layer.id(),
                                                               params.fixed_angle ? 0. : region_config.solid_infill_direction.value,
                                                               region_config.solid_infill_rotate_template.value, 100., 1,
                                                               infill_template_line_width(*layer.object(), layerm.region(), frSolidInfill));

                // calculate the actual flow we'll be using for this infill
				params.flow = layerm.flow(frSolidInfill);
		        params.spacing = params.flow.spacing();
				surface_fills.emplace_back(params);
				surface_fills.back().surface.surface_type = stInternalSolid;
				surface_fills.back().surface.thickness = layer.height;
				surface_fills.back().expolygons = std::move(extensions);
	        } else {
	        	append(extensions, std::move(internal_solid_fill->expolygons));
	        	internal_solid_fill->expolygons = union_ex(extensions);
	        }
		}
    }

	// BBS: detect narrow internal solid infill area and use ipConcentricInternal pattern instead
	if (layer.object()->config().detect_narrow_internal_solid_infill) {
		size_t surface_fills_size = surface_fills.size();
		for (size_t i = 0; i < surface_fills_size; i++) {
			if (surface_fills[i].surface.surface_type != stInternalSolid)
				continue;

			ExPolygons normal_infill;
            ExPolygons narrow_infill;
            split_solid_surface(layer.id(), surface_fills[i], normal_infill, narrow_infill);

			if (narrow_infill.empty()) {
				// BBS: has no narrow expolygon
				continue;
			} else if (normal_infill.empty()) {
				// BBS: all expolygons are narrow, directly change the fill pattern
				surface_fills[i].params.pattern = ipConcentricInternal;
			}
			else {
				// BBS: some expolygons are narrow, spilit surface_fills[i] and rearrange the expolygons
				params = surface_fills[i].params;
				params.pattern = ipConcentricInternal;
				surface_fills.emplace_back(params);
				surface_fills.back().region_id = surface_fills[i].region_id;
				surface_fills.back().surface.surface_type = stInternalSolid;
				surface_fills.back().surface.thickness = surface_fills[i].surface.thickness;
                surface_fills.back().region_id_group       = surface_fills[i].region_id_group;
                surface_fills.back().no_overlap_expolygons = surface_fills[i].no_overlap_expolygons;
			    // BBS: move the narrow expolygons to new surface_fills.back();
			    surface_fills.back().expolygons = std::move(narrow_infill);
			    // BBS: delete the narrow expolygons from old surface_fills
                surface_fills[i].expolygons = std::move(normal_infill);
			}
		}
	}

	return surface_fills;
}

// Orca: Anchors and printed infill must share the same body origin. Keep the choice
// here so per-model surface centering and separated sparse infill cannot drift apart.
// Returns the connected body the fill region is laid out on, or -1 to keep the object's origin.
static int infill_body(const Layer &layer, const SurfaceFill &fill, const ExPolygon &expoly)
{
    const auto &params = fill.params;
    const bool is_top_bottom = (params.extrusion_role == erTopSolidInfill || params.extrusion_role == erBottomSurface);
    const bool per_model     = is_top_bottom && params.center_of_surface_pattern == CenterOfSurfacePattern::Each_Model &&
                               (params.pattern == ipArchimedeanChords || params.pattern == ipOctagramSpiral);
    const bool per_type      = params.separated_infills || (params.pattern == ipHilbertCurve && !params.pattern_mode);

    int body = -1;
    if (per_model || per_type || is_octree_infill_pattern(params.pattern)) {
        const BoundingBox box          = get_extents(expoly);
        double            best_overlap = 0.;
        for (size_t i = 0; i < layer.lslices.size() && i < layer.lslices_separated_component_ids.size(); ++i) {
            if (! layer.lslices_bboxes[i].overlap(box))
                continue;
            const double overlap = area(intersection_ex(layer.lslices[i], expoly));
            if (overlap > best_overlap) {
                best_overlap = overlap;
                body         = int(layer.lslices_separated_component_ids[i]);
            }
        }
    }
    return body;
}

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
void export_group_fills_to_svg(const char *path, const std::vector<SurfaceFill> &fills)
{
    BoundingBox bbox;
    for (const auto &fill : fills)
        for (const auto &expoly : fill.expolygons)
            bbox.merge(get_extents(expoly));
    Point legend_size = export_surface_type_legend_to_svg_box_size();
    Point legend_pos(bbox.min(0), bbox.max(1));
    bbox.merge(Point(std::max(bbox.min(0) + legend_size(0), bbox.max(0)), bbox.max(1) + legend_size(1)));

    SVG svg(path, bbox);
    const float transparency = 0.5f;
    for (const auto &fill : fills)
        for (const auto &expoly : fill.expolygons)
            svg.draw(expoly, surface_type_to_color_name(fill.surface.surface_type), transparency);
    export_surface_type_legend_to_svg(svg, legend_pos);
    svg.Close();
}
#endif

// friend to Layer
// ORCA: Bridge anchor walls. A thick bridge is extruded as high as the nozzle diameter, which fits only over the void.
// Over its anchor, on the layer below, there is room for the layer height only, and the extra material of a long anchor
// is squeezed out and may be hit by the nozzle on the next layers. Split the bridge lines where they cross the edge of
// the supported area, and extrude the parts over it with the flow of a line of the same width at the layer height,
// keeping each line one path without travels.
static void reduce_thick_bridge_anchor_flow(ExtrusionEntitiesPtr &entities, const ExPolygons &supported, float layer_height)
{
    if (supported.empty())
        return;
    const Lines edges = to_lines(supported);
    const auto  is_supported = [&supported](const Point &pt) {
        return std::any_of(supported.begin(), supported.end(), [&pt](const ExPolygon &expoly) { return expoly.contains(pt); });
    };
    for (ExtrusionEntity *&entity : entities) {
        auto *path = dynamic_cast<ExtrusionPath *>(entity);
        if (path == nullptr || path->role() != erBridgeInfill || !path->can_reverse() || path->height <= layer_height + EPSILON)
            continue;
        const Polyline polyline = path->polyline.to_polyline();
        if (polyline.points.size() < 2)
            continue;
        // Runs of the line over the void and over the supported area, in order.
        std::vector<std::pair<Polyline, bool>> runs;
        const auto add_point = [&runs](const Point &pt, bool over_support) {
            if (runs.empty() || runs.back().second != over_support) {
                Polyline run;
                if (!runs.empty())
                    run.points.push_back(runs.back().first.points.back());
                runs.emplace_back(std::move(run), over_support);
            }
            runs.back().first.points.push_back(pt);
        };
        for (size_t i = 1; i < polyline.points.size(); ++i) {
            const Line          line(polyline.points[i - 1], polyline.points[i]);
            const BoundingBox   line_bbox(line.a, line.b);
            std::vector<double> params{0., 1.};
            for (const Line &edge : edges) {
                if (std::max(edge.a.x(), edge.b.x()) < line_bbox.min.x() || std::min(edge.a.x(), edge.b.x()) > line_bbox.max.x() ||
                    std::max(edge.a.y(), edge.b.y()) < line_bbox.min.y() || std::min(edge.a.y(), edge.b.y()) > line_bbox.max.y())
                    continue;
                Point ip;
                if (line.intersection(edge, &ip))
                    params.push_back((ip - line.a).cast<double>().dot((line.b - line.a).cast<double>()) / std::max(1., (line.b - line.a).cast<double>().squaredNorm()));
            }
            std::sort(params.begin(), params.end());
            const auto point_at = [&line](double t) { return Point((line.a.cast<double>() + t * (line.b - line.a).cast<double>()).cast<coord_t>()); };
            if (runs.empty())
                add_point(line.a, is_supported(point_at(params[1] / 2.)));
            for (size_t j = 1; j < params.size(); ++j)
                if (params[j] > params[j - 1] + EPSILON)
                    add_point(point_at(params[j]), is_supported(point_at((params[j - 1] + params[j]) / 2.)));
        }
        if (std::none_of(runs.begin(), runs.end(), [](const auto &run) { return run.second; }))
            continue;
        const Flow          anchor_flow(path->width, layer_height, path->width);
        ExtrusionMultiPath *multi_path = new ExtrusionMultiPath();
        for (std::pair<Polyline, bool> &run : runs) {
            if (run.first.points.size() < 2 || run.first.length() < SCALED_EPSILON)
                continue;
            ExtrusionPath part(*path);
            part.polyline = Polyline3(std::move(run.first));
            if (run.second) {
                part.mm3_per_mm = std::min(path->mm3_per_mm, anchor_flow.mm3_per_mm());
                part.height     = layer_height;
            }
            multi_path->paths.emplace_back(std::move(part));
        }
        delete entity;
        entity = multi_path;
    }
}

void Layer::make_fills(const FillAdaptive::RegionOctrees* fill_octrees, FillLightning::Generator* lightning_generator)
{
	for (LayerRegion *layerm : m_regions)
		layerm->fills.clear();


#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
//	this->export_region_fill_surfaces_to_svg_debug("10_fill-initial");
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
    LockRegionParam lock_param;
    std::vector<SurfaceFill>     surface_fills = group_fills(*this, lock_param);
	const Slic3r::BoundingBox bbox 			= this->object()->bounding_box();
	const auto                resolution 	= this->object()->print()->config().resolution.value;

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
	{
		static int iRun = 0;
		export_group_fills_to_svg(debug_out_path("Layer-fill_surfaces-10_fill-final-%d.svg", iRun ++).c_str(), surface_fills);
	}
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

    for (SurfaceFill &surface_fill : surface_fills) {
        // Create the filler object.
        std::unique_ptr<Fill> f = std::unique_ptr<Fill>(Fill::new_from_type(surface_fill.params.pattern));
        f->set_bounding_box(bbox);
        f->layer_id = this->id();
        {
            const auto &rcfg = m_regions[surface_fill.region_id]->region().config();
            f->dont_alternate_fill_direction = rcfg.zaa_enabled && rcfg.zaa_dont_alternate_fill_direction;
        }
        f->z 		= this->print_z;
        f->angle 	= surface_fill.params.angle;
        f->shift    = surface_fill.params.shift;
        f->fixed_angle = surface_fill.params.fixed_angle;
        const FillAdaptive::Octrees *octrees = fill_octrees ? fill_octrees->region(surface_fill.region_id) : nullptr;
        f->adaptive_infill_field   = this->object()->adaptive_infill_field(surface_fill.params.adaptive_infill_mode);
        f->print_config        = &this->object()->print()->config();
        f->print_object_config = &this->object()->config();
		if (surface_fill.params.pattern == ipConcentricInternal) {
            FillConcentricInternal *fill_concentric = dynamic_cast<FillConcentricInternal *>(f.get());
            assert(fill_concentric != nullptr);
            fill_concentric->print_config        = &this->object()->print()->config();
            fill_concentric->print_object_config = &this->object()->config();
        } else if (surface_fill.params.pattern == ipConcentric) {
            FillConcentric *fill_concentric = dynamic_cast<FillConcentric *>(f.get());
            assert(fill_concentric != nullptr);
            fill_concentric->print_config = &this->object()->print()->config();
            fill_concentric->print_object_config = &this->object()->config();
        } else if (surface_fill.params.pattern == ipLightning)
            dynamic_cast<FillLightning::Filler*>(f.get())->generator = lightning_generator;
        // calculate flow spacing for infill pattern generation
        // Orca: the lines of a wave overlap, so their flow does not follow from their spacing either.
        bool using_internal_flow = (! surface_fill.surface.is_solid() && ! surface_fill.params.bridge) || is_wave_pattern(surface_fill.params.pattern);
        double link_max_length = 0.;
        if (! surface_fill.params.bridge) {
#if 0
            link_max_length = layerm.region()->config().get_abs_value(surface.is_external() ? "external_fill_link_max_length" : "fill_link_max_length", flow.spacing());
//            printf("flow spacing: %f,  is_external: %d, link_max_length: %lf\n", flow.spacing(), int(surface.is_external()), link_max_length);
#else
            if (surface_fill.params.density > 80.) // 80%
                link_max_length = 3. * f->spacing;
#endif
        }

        LayerRegion* layerm = this->m_regions[surface_fill.region_id];

        // Maximum length of the perimeter segment linking two infill lines.
        f->link_max_length = (coord_t)scale_(link_max_length);
        // Used by the concentric infill pattern to clip the loops to create extrusion paths.
        f->loop_clipping = coord_t(scale_(layerm->region().config().seam_gap.get_abs_value(surface_fill.params.flow.nozzle_diameter())));

        // apply half spacing using this flow's own spacing and generate infill
        FillParams params;
        params.density 		     = float(0.01 * surface_fill.params.density);
        params.multiline         = surface_fill.params.multiline;
        params.infill_strategy   = surface_fill.params.infill_strategy;
		params.dont_adjust		 = false; //  surface_fill.params.dont_adjust;
        params.anchor_length     = surface_fill.params.anchor_length;
		params.anchor_length_max = surface_fill.params.anchor_length_max;
		params.resolution        = resolution;
        params.use_arachne       = surface_fill.params.pattern == ipConcentric || surface_fill.params.pattern == ipContourConcentric ||
                                   surface_fill.params.pattern == ipSpiralInset || surface_fill.params.pattern == ipConcentricInternal;
        params.layer_height      = layerm->layer()->height;
        params.lateral_lattice_angle_1   = surface_fill.params.lateral_lattice_angle_1;
        params.lateral_lattice_angle_2   = surface_fill.params.lateral_lattice_angle_2;
        params.infill_overhang_angle   = surface_fill.params.infill_overhang_angle;
        params.gyroid_optimized          = surface_fill.params.gyroid_optimized;
        params.adaptive_infill_mode             = surface_fill.params.adaptive_infill_mode;
        params.adaptive_infill_interior_density     = float(0.01 * surface_fill.params.adaptive_infill_interior_density);
        params.adaptive_infill_gradient    = surface_fill.params.adaptive_infill_gradient;
        params.smooth_factor             = surface_fill.params.smooth_factor;

		// BBS
		params.flow = surface_fill.params.flow;
		params.extrusion_role = surface_fill.params.extrusion_role;
		params.using_internal_flow = using_internal_flow;
		params.no_extrusion_overlap = surface_fill.params.overlap;
        auto &region_config = layerm->region().config();
        params.config               = &region_config;
        params.pattern              = surface_fill.params.pattern;
        params.pattern_mode         = surface_fill.params.pattern_mode;
        params.fill_order           = surface_fill.params.fill_order;
        params.global_fill          = surface_fill.params.global_fill;
        params.lower_slices         = this->lower_layer != nullptr ? &this->lower_layer->lslices : nullptr;

        // Orca: Checking the filling of a centered surface by drawing for each model parts
        bool is_top_or_bottom = params.extrusion_role == erTopSolidInfill || params.extrusion_role == erBottomSurface;
        if (is_top_or_bottom) {
            params.center_of_surface_pattern = surface_fill.params.center_of_surface_pattern; // Orca: center of surface pattern
        }
     
        if( surface_fill.params.pattern == ipLockedZag ) {
			params.locked_zag = true;
            params.infill_lock_depth = surface_fill.params.infill_lock_depth;
            params.skin_infill_depth = surface_fill.params.skin_infill_depth;
            f->set_lock_region_param(lock_param);
		}
        if (surface_fill.params.pattern == ipCrossZag || surface_fill.params.pattern == ipLockedZag) {
            if (f->layer_id % 2 == 0) {
                params.horiz_move -= scale_(region_config.infill_shift_step) * (f->layer_id / 2);
            } else {
                params.horiz_move += scale_(region_config.infill_shift_step) * (f->layer_id / 2);
            }

            params.symmetric_infill_y_axis = surface_fill.params.symmetric_infill_y_axis;

        } else if (surface_fill.params.pattern == ipZigZag) {
            params.symmetric_infill_y_axis = surface_fill.params.symmetric_infill_y_axis;

        } else if (surface_fill.params.pattern == ip3DHoneycomb) {
            params.infill_complete_top = surface_fill.params.infill_complete_top;
        }
		if (surface_fill.params.pattern == ipGrid || is_wave_pattern(surface_fill.params.pattern))
			params.can_reverse = false;
		for (ExPolygon& expoly : surface_fill.expolygons) {

            // Orca: Reuse the body box and octree used for bridge anchoring, resetting them for each surface.
            const int body = infill_body(*this, surface_fill, expoly);
            f->set_bounding_box(body >= 0 ? this->object()->separated_body_bboxes()[body] : bbox);
            f->adapt_fill_octree = octrees ? octrees->get(body) : nullptr;

            // Only the part of the layer-wide no-overlap area under this expolygon matters, so clip it to the
            // expolygon's box first (padded past the safety offset, which grows the clip side). The result is
            // identical; the cost is not: a layer split into many small fills, e.g. by colour painting,
            // otherwise intersects every one of them with the whole layer.
            BoundingBox no_overlap_bbox = get_extents(expoly);
            no_overlap_bbox.offset(SCALED_EPSILON);
            f->no_overlap_expolygons = intersection_ex(
                ClipperUtils::clip_clipper_polygons_with_subject_bbox(surface_fill.no_overlap_expolygons, no_overlap_bbox),
                ExPolygons() = {expoly}, ApplySafetyOffset::Yes);
            if (params.symmetric_infill_y_axis) {
                params.symmetric_y_axis = f->extended_object_bounding_box().center().x();
                expoly.symmetric_y(params.symmetric_y_axis);
            }

			// Spacing is modified by the filler to indicate adjustments. Reset it for each expolygon.
			f->spacing = surface_fill.params.spacing;
			surface_fill.surface.expolygon = std::move(expoly);

			if(surface_fill.params.bridge && surface_fill.surface.is_external() && surface_fill.params.density > 99.0){
				params.density = layerm->region().config().bridge_density.get_abs_value(1.0);
				params.dont_adjust = true;
			}
            if(surface_fill.surface.is_internal_bridge()){
                params.density = f->print_object_config->internal_bridge_density.get_abs_value(1.0);
                params.dont_adjust = true;
            }
            // Orca: Elephant foot compensation for solid layers above bottommost by infill density manipulation.
            float elefant_density = f->print_object_config->elefant_foot_layers_density.get_abs_value(1.0);
            if (!is_approx(elefant_density, 1.0f) && surface_fill.surface.is_solid_infill()) {
                size_t elefant_layers = f->print_object_config->elefant_foot_compensation_layers.value;
                if (f->layer_id > 0 && f->layer_id <= elefant_layers)
                    params.density = 1.0f - (1.0f - elefant_density) * (elefant_layers - (f->layer_id - 1)) / elefant_layers; // Reverse calculation - The higher layer number means the higher density. Counting starts from the second layer.
            }
            // make fill
			f->fill_surface_extrusion(&surface_fill.surface,
				params,
				m_regions[surface_fill.region_id]->fills.entities);
            // ORCA: Bridge anchor walls, print the long anchor of a thick external bridge at the layer height.
            if (params.extrusion_role == erBridgeInfill && this->lower_layer != nullptr &&
                layerm->region().config().bridge_anchor_walls.value > 0 && f->print_object_config->thick_bridges &&
                !m_regions[surface_fill.region_id]->fills.entities.empty()) {
                if (auto *eec = dynamic_cast<ExtrusionEntityCollection *>(m_regions[surface_fill.region_id]->fills.entities.back()))
                    // Only where the whole width of the line is over the layer below.
                    reduce_thick_bridge_anchor_flow(eec->entities,
                                                    offset_ex(this->lower_layer->lslices, -0.5f * float(params.flow.scaled_width())),
                                                    float(this->height));
            }
		}
    }

    // add thin fill regions
    // Unpacks the collection, creates multiple collections per path.
    // The path type could be ExtrusionPath, ExtrusionLoop or ExtrusionEntityCollection.
    // Why the paths are unpacked?
	for (LayerRegion *layerm : m_regions)
	    for (const ExtrusionEntity *thin_fill : layerm->thin_fills.entities) {
	        ExtrusionEntityCollection &collection = *(new ExtrusionEntityCollection());
	        layerm->fills.entities.push_back(&collection);
	        collection.entities.push_back(thin_fill->clone());
	    }

#ifndef NDEBUG
	for (LayerRegion *layerm : m_regions)
	    for (size_t i = 0; i < layerm->fills.entities.size(); ++ i)
    	    assert(dynamic_cast<ExtrusionEntityCollection*>(layerm->fills.entities[i]) != nullptr);
#endif
}
/**
 * Generate sparse-infill polylines for anchoring/analysis purposes.
 *
 * This produces the geometric polylines of internal sparse infill for the current
 * layer (using the same infill pattern, angle, rotation template, and spacing that
 * normal slicing would use), but it does not create extrusion entities.
 *
 * The returned polylines are consumed by internal-bridge detection on the next
 * layer to derive anchor lines and compute the bridge direction over sparse infill.
 *
 * Notes:
 * - Only `stInternal` surfaces are considered.
 * - Rotation templates (e.g. `sparse_infill_rotate_template`) are applied so the
 *   anchors reflect the actual infill orientation.
 * - For lightning/adaptive patterns, the respective generators are wired so their
 *   polylines match the final infill layout.
 */
Polylines Layer::generate_sparse_infill_polylines_for_anchoring(const FillAdaptive::RegionOctrees* fill_octrees, FillLightning::Generator* lightning_generator) const
{
    LockRegionParam skin_inner_param;
    std::vector<SurfaceFill> surface_fills = group_fills(*this, skin_inner_param);
	const Slic3r::BoundingBox bbox = this->object()->bounding_box();
	const auto                resolution = this->object()->print()->config().resolution.value;

    Polylines sparse_infill_polylines{};

    for (SurfaceFill &surface_fill : surface_fills) {
		if (surface_fill.surface.surface_type != stInternal) {
			continue;
		}

        switch (surface_fill.params.pattern) {
        case ipCount: continue; break;
        case ipAuto: continue; break;
        case ipSame: continue; break;
        case ipSupportBase: continue; break;
        case ipConcentricInternal: continue; break;
        case ipLightning:
		case ipAdaptiveCubic:
        case ipSupportCubic:
        case ipRectilinear:
        case ipMonotonic:
        case ipMonotonicLine:
        case ipAlignedRectilinear:
        case ipGrid:
        case ipLateralLattice:
        case ipTriangles:
        case ipStars:
        case ipCubic:
        case ipLine:
        case ipConcentric:
        case ipContourConcentric:
        case ipSpiralInset:
        case ipHoneycomb:
        case ipLateralHoneycomb:
        case ip3DHoneycomb:
        case ipGyroid:
        case ipTpmsD:
        case ipTpmsFK:
        case ipHilbertCurve:
        case ipArchimedeanChords:
        case ipOctagramSpiral:
        case ipWave:
        case ipWaveZigZag:
        case ipOneWayRectilinear:
        case ipZigZag:
        case ipCrossZag:
		case ipLockedZag: break;
        }

        // Create the filler object.
        std::unique_ptr<Fill> f = std::unique_ptr<Fill>(Fill::new_from_type(surface_fill.params.pattern));
        f->set_bounding_box(bbox);
        f->layer_id = this->id() - this->object()->get_layer(0)->id(); // We need to subtract raft layers.
        {
            const auto &rcfg = m_regions[surface_fill.region_id]->region().config();
            f->dont_alternate_fill_direction = rcfg.zaa_enabled && rcfg.zaa_dont_alternate_fill_direction;
        }
        f->z        = this->print_z;
        f->angle    = surface_fill.params.angle;
        f->shift    = surface_fill.params.shift;
        f->fixed_angle = surface_fill.params.fixed_angle;
        const FillAdaptive::Octrees *octrees = fill_octrees ? fill_octrees->region(surface_fill.region_id) : nullptr;
        f->adaptive_infill_field   = this->object()->adaptive_infill_field(surface_fill.params.adaptive_infill_mode);
        f->print_config        = &this->object()->print()->config();
        f->print_object_config = &this->object()->config();

        if (surface_fill.params.pattern == ipLightning)
            dynamic_cast<FillLightning::Filler *>(f.get())->generator = lightning_generator;

        // calculate flow spacing for infill pattern generation
        double link_max_length = 0.;
        if (!surface_fill.params.bridge) {
#if 0
            link_max_length = layerm.region()->config().get_abs_value(surface.is_external() ? "external_fill_link_max_length" : "fill_link_max_length", flow.spacing());
//            printf("flow spacing: %f,  is_external: %d, link_max_length: %lf\n", flow.spacing(), int(surface.is_external()), link_max_length);
#else
            if (surface_fill.params.density > 80.) // 80%
                link_max_length = 3. * f->spacing;
#endif
        }

        LayerRegion &layerm = *m_regions[surface_fill.region_id];

        // Maximum length of the perimeter segment linking two infill lines.
        f->link_max_length = (coord_t) scale_(link_max_length);
        // Used by the concentric infill pattern to clip the loops to create extrusion paths.
        f->loop_clipping = coord_t(scale_(layerm.region().config().seam_gap.get_abs_value(surface_fill.params.flow.nozzle_diameter())));

        // apply half spacing using this flow's own spacing and generate infill
        FillParams params;
        params.density           = float(0.01 * surface_fill.params.density);
        params.dont_adjust       = false; //  surface_fill.params.dont_adjust;
        params.anchor_length     = surface_fill.params.anchor_length;
        params.anchor_length_max = surface_fill.params.anchor_length_max;
        params.resolution        = resolution;
        params.use_arachne       = false;
        params.layer_height      = layerm.layer()->height;
        params.lateral_lattice_angle_1   = surface_fill.params.lateral_lattice_angle_1;
        params.lateral_lattice_angle_2   = surface_fill.params.lateral_lattice_angle_2;
        params.infill_overhang_angle   = surface_fill.params.infill_overhang_angle;
        params.multiline         = surface_fill.params.multiline;
        params.infill_strategy   = surface_fill.params.infill_strategy;
        params.gyroid_optimized          = surface_fill.params.gyroid_optimized;
        params.adaptive_infill_mode             = surface_fill.params.adaptive_infill_mode;
        params.adaptive_infill_interior_density     = float(0.01 * surface_fill.params.adaptive_infill_interior_density);
        params.adaptive_infill_gradient    = surface_fill.params.adaptive_infill_gradient;
        params.smooth_factor             = surface_fill.params.smooth_factor;
        // Orca: Match make_fills() when choosing the origin of plane-path patterns.
        // Without the sparse extrusion role, the filler uses each surface's bounds
        // instead of the object's bounds, so bridge anchors shift away from printed infill.
        params.extrusion_role            = surface_fill.params.extrusion_role;
        params.pattern                   = surface_fill.params.pattern;
        params.pattern_mode              = surface_fill.params.pattern_mode;
        for (ExPolygon &expoly : surface_fill.expolygons) {
            // Orca: Match the per-body box and octree of make_fills() before generating physical anchors.
            const int body = infill_body(*this, surface_fill, expoly);
            f->set_bounding_box(body >= 0 ? this->object()->separated_body_bboxes()[body] : bbox);
            f->adapt_fill_octree = octrees ? octrees->get(body) : nullptr;
            // Spacing is modified by the filler to indicate adjustments. Reset it for each expolygon.
            f->spacing                     = surface_fill.params.spacing;
            surface_fill.surface.expolygon = std::move(expoly);
            try {
                Polylines polylines = f->fill_surface(&surface_fill.surface, params);
                sparse_infill_polylines.insert(sparse_infill_polylines.end(), polylines.begin(), polylines.end());
            } catch (InfillFailedException &) {}
        }
    }

    return sparse_infill_polylines;
}

// Returns the filament id (1-based) the region is ironed with, or -1 when the
// region is not ironed. AllSolid always irons. TopSurfaces and TopmostOnly need
// either some top shells or, in spiral mode, more than one bottom shell, and
// TopmostOnly additionally needs the layer to be the topmost one.
int Layer::choose_ironing_extruder(const PrintRegionConfig &cfg,
                                   bool spiral_mode,
                                   bool is_topmost_layer)
{
    if (cfg.ironing_type == IroningType::NoIroning)
        return -1;
    const bool gate = (cfg.ironing_type == IroningType::AllSolid)
        || ((cfg.top_shell_layers > 0 || (spiral_mode && cfg.bottom_shell_layers > 1))
            && (cfg.ironing_type == IroningType::TopSurfaces
                || (cfg.ironing_type == IroningType::TopmostOnly && is_topmost_layer)));
    if (!gate)
        return -1;
    return cfg.top_surface_filament_id;
}

// Create ironing extrusions over top surfaces.
void Layer::make_ironing()
{
	// LayerRegion::slices contains surfaces marked with SurfaceType.
	// Here we want to collect top surfaces extruded with the same extruder.
	// A surface will be ironed with the same extruder to not contaminate the print with another material leaking from the nozzle.

	// First classify regions based on the extruder used.
	struct IroningParams {
		InfillPattern pattern;
		int 		extruder 	= -1;
		bool 		just_infill = false;
		// Spacing of the ironing lines, also to calculate the extrusion flow from.
		double 		line_spacing;
		// Height of the extrusion, to calculate the extrusion flow from.
		double 		height;
		double 		speed;
		double 		angle;
        bool        fixed_angle;
        double 		inset;

		bool operator<(const IroningParams &rhs) const {
            RETURN_COMPARE_NON_EQUAL(extruder);
            RETURN_COMPARE_NON_EQUAL(just_infill);
            RETURN_COMPARE_NON_EQUAL(line_spacing);
            RETURN_COMPARE_NON_EQUAL(height);
            RETURN_COMPARE_NON_EQUAL(speed);
            RETURN_COMPARE_NON_EQUAL(angle);
            RETURN_COMPARE_NON_EQUAL(fixed_angle);
            RETURN_COMPARE_NON_EQUAL(inset);
			return false;
		}

		bool operator==(const IroningParams &rhs) const {
			return  this->extruder == rhs.extruder  && 
                    this->just_infill == rhs.just_infill &&
				    this->line_spacing == rhs.line_spacing && 
                    this->height == rhs.height && 
                    this->speed == rhs.speed && 
                    this->angle == rhs.angle && 
                    this->fixed_angle == rhs.fixed_angle && 
                    this->pattern == rhs.pattern && 
                    this->inset == rhs.inset;
		}

		LayerRegion *layerm		= nullptr;

		// IdeaMaker: ironing
		// ironing flowrate (5% percent)
		// ironing speed (10 mm/sec)

		// Kisslicer:
		// iron off, Sweep, Group
		// ironing speed: 15 mm/sec

		// Cura:
		// Pattern (zig-zag / concentric)
		// line spacing (0.1mm)
		// flow: from normal layer height. 10%
		// speed: 20 mm/sec
	};

	std::vector<IroningParams> by_extruder;
    double default_layer_height = this->object()->config().layer_height;

	for (LayerRegion *layerm : m_regions)
		if (! layerm->slices.empty()) {
			IroningParams ironing_params;
			const PrintRegionConfig &config = layerm->region().config();
			ironing_params.extruder = Layer::choose_ironing_extruder(
				config,
				/*spiral_mode=*/this->object()->print()->config().spiral_mode,
				/*is_topmost_layer=*/layerm->layer()->upper_layer == nullptr);
			if (ironing_params.extruder != -1) {
				//TODO just_infill is currently not used.
				ironing_params.just_infill 	= false;
				// ORCA: Get filament-specific overrides if configured, otherwise use process values
				size_t extruder_idx = ironing_params.extruder - 1;
				ironing_params.line_spacing = std::max(IRONING_SPACING_MIN, !config.filament_ironing_spacing.is_nil(extruder_idx)
					? config.filament_ironing_spacing.get_at(extruder_idx)
					: config.ironing_spacing.value);
                ironing_params.inset = (!config.filament_ironing_inset.is_nil(extruder_idx)
					? config.filament_ironing_inset.get_at(extruder_idx)
					: config.ironing_inset);
				ironing_params.height = default_layer_height * 0.01 * (!config.filament_ironing_flow.is_nil(extruder_idx)
					? config.filament_ironing_flow.get_at(extruder_idx)
					: config.ironing_flow);
                ironing_params.speed = (!config.filament_ironing_speed.is_nil(extruder_idx)
                    ? config.filament_ironing_speed.get_at(extruder_idx)
                    : config.ironing_speed);
                const bool top_layer_direction_set = config.top_layer_direction.value >= 0.;
                ironing_params.fixed_angle = config.ironing_angle_fixed || top_layer_direction_set || !config.solid_infill_rotate_template.value.empty();
                const double top_layer_base_angle  = top_layer_direction_set ?
                    Geometry::deg2rad(config.top_layer_direction.value) :
                    calculate_infill_rotation_angle(this->object(), this->id(), 
                                                    ironing_params.fixed_angle ? 0. : config.solid_infill_direction.value, 
                                                    config.solid_infill_rotate_template.value, 100., 1,
                                                    infill_template_line_width(*this->object(), layerm->region(), frSolidInfill));
                double ironing_angle = (config.ironing_angle_fixed ? 0. : top_layer_base_angle) + config.ironing_angle * M_PI / 180.;
                if (config.align_infill_direction_to_model) {
                    auto m = this->object()->trafo().matrix();
                    ironing_angle += atan2((double)m(1, 0), (double)m(0, 0));
                }
                ironing_params.angle      = ironing_angle;
				ironing_params.pattern      = config.ironing_pattern;
				ironing_params.layerm 		= layerm;
				by_extruder.emplace_back(ironing_params);
			}
		}
	std::sort(by_extruder.begin(), by_extruder.end());

    FillParams 			fill_params;
    fill_params.density 	 = 1.;
    fill_params.monotonic    = true;
    InfillPattern         f_pattern = ipRectilinear;
    std::unique_ptr<Fill> f         = std::unique_ptr<Fill>(Fill::new_from_type(f_pattern));
    f->set_bounding_box(this->object()->bounding_box());
    f->layer_id = this->id();
    f->z        = this->print_z;
    f->overlap  = 0;
	for (size_t i = 0; i < by_extruder.size();) {
		// Find span of regions equivalent to the ironing operation.
		IroningParams &ironing_params = by_extruder[i];
        f->dont_alternate_fill_direction = ironing_params.layerm->region().config().zaa_enabled && ironing_params.layerm->region().config().zaa_dont_alternate_fill_direction;
		// Create the filler object.
		if( f_pattern != ironing_params.pattern )
		{
            f_pattern               = ironing_params.pattern;
            f = std::unique_ptr<Fill>(Fill::new_from_type(f_pattern));
            f->set_bounding_box(this->object()->bounding_box());
            f->layer_id = this->id();
            f->z        = this->print_z;
            f->overlap  = 0;
		}

		size_t j = i;
		for (++ j; j < by_extruder.size() && ironing_params == by_extruder[j]; ++ j) ;

		// Create the ironing extrusions for regions <i, j)
		ExPolygons ironing_areas;
		double nozzle_dmr = nozzle_diameter_for_filament(this->object()->print()->config(), ironing_params.extruder, this->object()->print()->filament_map_assigns_tools());
		if (ironing_params.just_infill) {
			//TODO just_infill is currently not used.
			// Just infill.
		} else {
			// Infill and perimeter.
			// Merge top surfaces with the same ironing parameters.
			Polygons polys;
			Polygons infills;
			for (size_t k = i; k < j; ++ k) {
				const IroningParams		 &ironing_params  = by_extruder[k];
				const PrintRegionConfig  &region_config   = ironing_params.layerm->region().config();
				bool					  iron_everything = region_config.ironing_type == IroningType::AllSolid;
				bool					  iron_completely = iron_everything;
				if (iron_everything) {
					// Check whether there is any non-solid hole in the regions.
					bool internal_infill_solid = region_config.sparse_infill_density.value > 95.;
					for (const Surface &surface : ironing_params.layerm->fill_surfaces.surfaces)
						if ((!internal_infill_solid && surface.surface_type == stInternal) || surface.surface_type == stInternalBridge || surface.surface_type == stInternalVoid) {
							// Some fill region is not quite solid. Don't iron over the whole surface.
							iron_completely = false;
							break;
						}
				}
				if (iron_completely) {
					// Iron everything. This is likely only good for solid transparent objects.
					for (const Surface &surface : ironing_params.layerm->slices.surfaces)
						polygons_append(polys, surface.expolygon);
				} else {
					for (const Surface &surface : ironing_params.layerm->slices.surfaces)
						if ((surface.surface_type == stTop && (region_config.top_shell_layers > 0 || this->object()->print()->config().spiral_mode)) || (iron_everything && surface.surface_type == stBottom && region_config.bottom_shell_layers > 0))
							// stBottomBridge is not being ironed on purpose, as it would likely destroy the bridges.
							polygons_append(polys, surface.expolygon);
				}
				if (iron_everything && ! iron_completely) {
					// Add solid fill surfaces. This may not be ideal, as one will not iron perimeters touching these
					// solid fill surfaces, but it is likely better than nothing.
					for (const Surface &surface : ironing_params.layerm->fill_surfaces.surfaces)
						if (surface.surface_type == stInternalSolid)
							polygons_append(infills, surface.expolygon);
				}
			}

			if (! infills.empty() || j > i + 1) {
				// Ironing over more than a single region or over solid internal infill.
				if (! infills.empty())
					// For IroningType::AllSolid only:
					// Add solid infill areas for layers, that contain some non-ironable infil (sparse infill, bridge infill).
					append(polys, std::move(infills));
				polys = union_safety_offset(polys);
			}
			// Trim the top surfaces with half the nozzle diameter.
            // BBS: ironing inset
            double ironing_areas_offset = ironing_params.inset == 0 ? float(scale_(0.5 * nozzle_dmr)) : scale_(ironing_params.inset);
			ironing_areas = intersection_ex(polys, offset(this->lslices, - ironing_areas_offset));
		}

        // Create the filler object.
        f->spacing = ironing_params.line_spacing;
        f->angle = float(ironing_params.angle);
        f->fixed_angle = ironing_params.fixed_angle;
        f->link_max_length = (coord_t) scale_(3. * f->spacing);
		double  extrusion_height = ironing_params.height * f->spacing / nozzle_dmr;
		float  extrusion_width  = Flow::rounded_rectangle_extrusion_width_from_spacing(float(nozzle_dmr), float(extrusion_height));
		double flow_mm3_per_mm = nozzle_dmr * extrusion_height;
        Surface surface_fill(stTop, ExPolygon());
        for (ExPolygon &expoly : ironing_areas) {
			surface_fill.expolygon = std::move(expoly);
			Polylines polylines;
			try {
				polylines = f->fill_surface(&surface_fill, fill_params);
			} catch (InfillFailedException &) {
			}
	        if (! polylines.empty()) {
		        // Save into layer.
				ExtrusionEntityCollection *eec = nullptr;
		        ironing_params.layerm->fills.entities.push_back(eec = new ExtrusionEntityCollection());
		        // Don't sort the ironing infill lines as they are monotonicly ordered.
				eec->no_sort = true;
		        extrusion_entities_append_paths(
		            eec->entities, std::move(polylines),
		            erIroning,
		            flow_mm3_per_mm, extrusion_width, float(extrusion_height));
		    }
		}

		// Regions up to j were processed.
		i = j;
	}
}

} // namespace Slic3r
