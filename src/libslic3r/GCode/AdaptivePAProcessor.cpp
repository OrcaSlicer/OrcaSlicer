// AdaptivePAProcessor.cpp
// OrcaSlicer
//
// Implementation of the AdaptivePAProcessor class, responsible for processing G-code layers with adaptive pressure advance.

#include "../GCode.hpp"
#include "libslic3r/GCode/AdaptivePAInterpolator.hpp"
#include "libslic3r/libslic3r.h"
#include "AdaptivePAProcessor.hpp"
#include <boost/algorithm/string/predicate.hpp>
#include <memory>
#include <cstddef>
#include <cstdlib>
#include <regex>
#include <algorithm>
#include <exception>
#include <sstream>
#include <cmath>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>
#include "libslic3r/Config.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"

namespace Slic3r {

/**
 * @brief Constructor for AdaptivePAProcessor.
 *
 * This constructor initializes the AdaptivePAProcessor with a reference to a GCode object.
 * It also initializes the configuration reference, pressure advance interpolation object,
 * and regular expression patterns used for processing the G-code.
 *
 * @param gcodegen A reference to the GCode object that generates the G-code.
 */
AdaptivePAProcessor::AdaptivePAProcessor(GCode &gcodegen)
    : m_gcodegen(gcodegen),
      m_config(gcodegen.config()),
      m_last_predicted_pa(0.0),
      m_max_next_feedrate(0.0),
      m_next_feedrate(0.0),
      m_current_feedrate(0.0),
      m_modal_feedrate(0.0),
      m_last_config_index(-1),
      m_pa_change_pattern(R"(; PA_CHANGE:T(\d+) MM3MM:([0-9]*\.[0-9]+) ACCEL:(\d+) BR:(\d+) RC:(\d+) OV:(\d+))")
{
    const size_t indices = std::max(m_config.adaptive_pressure_advance.size(), m_config.enable_pressure_advance.size());
    for (size_t i = 0; i < indices && !m_enabled; ++i)
        m_enabled = m_config.adaptive_pressure_advance.get_at(i) && m_config.enable_pressure_advance.get_at(i);
}

// Method to get the interpolator for a specific filament config index.
// The model is built the first time an index is requested, as the indices in use depend on
// the extruder variant each filament prints with.
AdaptivePAInterpolator* AdaptivePAProcessor::getInterpolator(unsigned int config_index) {
    auto [it, inserted] = m_AdaptivePAInterpolators.try_emplace(config_index);
    // Only enable model for the index if both PA and adaptive PA options are enabled
    if (inserted && m_config.adaptive_pressure_advance.get_at(config_index) && m_config.enable_pressure_advance.get_at(config_index)) {
        it->second = std::make_unique<AdaptivePAInterpolator>();
        it->second->parseAndSetData(m_config.adaptive_pressure_advance_model.get_at(config_index));
    }
    return it->second.get();
}

static bool starts_with(std::string_view line, std::string_view prefix) { return line.compare(0, prefix.size(), prefix) == 0; }

// The line of the text at pos, without its line end. Moves pos to the next line.
static std::string_view read_line(std::string_view text, size_t &pos)
{
    const size_t begin = pos;
    const size_t end   = std::min(text.find('\n', begin), text.size());
    pos = std::min(end + 1, text.size());
    return text.substr(begin, end - begin);
}

// Tells which lines of a text contain a word found in few of them, without searching each line.
class WordFinder
{
public:
    WordFinder(std::string_view text, std::string_view word) : m_text(text), m_word(word), m_next(text.find(word)) {}

    bool in_line(size_t line_begin, std::string_view line)
    {
        if (line_begin < m_searched_from || line_begin > m_next) {
            m_searched_from = line_begin;
            m_next          = m_text.find(m_word, line_begin);
        }
        return m_next < line_begin + line.size();
    }

private:
    std::string_view m_text;
    std::string_view m_word;
    size_t           m_searched_from{0};
    size_t           m_next; // the first match at or after m_searched_from
};

// The feedrate, in mm/s, of the value of an F word, which is in mm/min.
static double parse_feedrate(std::string_view value) { return std::stod(std::string(value)) / 60.0; }

// The feedrate, in mm/s, a G0/G1/G2/G3 line sets with its F word, or 0 when it has none.
static double feedrate_word(std::string_view line)
{
    if (line.size() < 3 || line[0] != 'G' || line[2] != ' ' || (line[1] != '0' && line[1] != '1' && line[1] != '2' && line[1] != '3'))
        return 0.0;
    std::size_t pos = line.find('F', 3);
    while (pos != std::string_view::npos && line[pos - 1] != ' ')
        pos = line.find('F', pos + 1);
    if (pos == std::string_view::npos || pos + 1 >= line.size() || !std::isdigit(static_cast<unsigned char>(line[pos + 1])) || line.find(';') < pos)
        return 0.0;
    return parse_feedrate(line.substr(pos + 1));
}

/**
 * @brief Processes a layer of G-code and applies adaptive pressure advance.
 *
 * This method processes the G-code for a single layer, identifying the appropriate
 * pressure advance settings and applying them based on the current state and configurations.
 *
 * @param gcode A string containing the G-code for the layer.
 * @return A string containing the processed G-code with adaptive pressure advance applied.
 */
std::string AdaptivePAProcessor::process_layer(std::string &&gcode) {
    // Without PA_CHANGE tags the loop below would only terminate the layer's last line.
    if (!m_enabled && gcode.find("; PA_CHANGE") == std::string::npos) {
        if (!gcode.empty() && gcode.back() != '\n')
            gcode += '\n';
        return std::move(gcode);
    }
    std::string output;
    output.reserve(gcode.size() + gcode.size() / 16);
    // The lines from here to the one being read go to the output as they are
    size_t unchanged_begin = 0;
    WordFinder wipe_start(gcode, "WIPE_START");
    WordFinder wipe_end(gcode, "WIPE_END");
    WordFinder wipe(gcode, "WIPE");
    double mm3mm_value = 0.0;
    unsigned int accel_value = 0;
    bool wipe_command = false;

    // Iterate through each line of the layer G-code
    for (size_t pos = 0; pos < gcode.size();) {
        const size_t           line_begin = pos;
        const std::string_view line       = read_line(gcode, pos);

        // If a wipe start command is found, ignore all speed changes till the wipe end part is found
        if (wipe_start.in_line(line_begin, line)) {
            wipe_command = true;
        }
                
        // Update current feed rate (this is preceding an extrude or wipe command only). Ignore any speed changes that are emitted during a wipe move.
        // Travel feedrate is output as part of a G1 X Y (Z) F command
        if (!wipe_command && starts_with(line, "G1 F"))
            m_current_feedrate = parse_feedrate(line.substr(4));
        
        // Every move with an F word sets the feedrate the firmware runs the following moves at, including travels and wipes.
        if (const double feedrate = feedrate_word(line); feedrate > 0)
            m_modal_feedrate = feedrate;

        // Wipe end found, continue searching for current feed rate.
        if (wipe_end.in_line(line_begin, line)) {
            wipe_command = false;
        }
        
        // Reset next feedrate to zero enable searching for the first encountered
        // feedrate change command after the PA change tag.
        m_next_feedrate = 0;
        
        // This line, from a filament change or custom G-code, replaces the last predicted pressure advance
        if (boost::algorithm::ends_with(line, GCodeWriter::PRESSURE_ADVANCE_COMMENT))
            resetPreviousPA();

        // Check for PA_CHANGE pattern in the line
        // We will only find this pattern for extruders where adaptive PA is enabled.
        // If there is mixed extruders in the layer (i.e. with adaptive PA on and off
        // this will only update the extruders where the adaptive PA is enabled
        // as these are the only ones where the PA pattern is output
        // For a mixed extruder layer with both adaptive PA enabled and disabled when the new tool is selected
        // the PA for that material is set. As no tag below will be found for this extruder, the original PA is retained.
        if (starts_with(line, "; PA_CHANGE")) { // prune lines quickly before running regex check as regex is more expensive to run
            output.append(gcode, unchanged_begin, line_begin - unchanged_begin);
            unchanged_begin = pos;
            std::cmatch match;
            if (std::regex_search(line.data(), line.data() + line.size(), match, m_pa_change_pattern)) {
                // The tag carries the filament config index, which selects the PA settings of the filament's extruder variant
                int config_index = std::stoi(match[1].str());
                mm3mm_value = std::stod(match[2].str());
                accel_value = std::stod(match[3].str());
                int isBridge = std::stoi(match[4].str());
                int roleChange = std::stoi(match[5].str());
                int isOverhang = std::stoi(match[6].str());
                
                // Check if the filament config index has changed
                bool config_index_changed = (config_index != m_last_config_index);
                m_last_config_index = config_index;
                
                // Look ahead for feedrate before any line containing both G and E commands
                double temp_feed_rate = 0;
                double modal_feedrate = m_modal_feedrate;
                bool extrude_move_found = false;
                int line_counter = 0;
                
                // Carry on searching on the layer gcode lines to find the print speed
                // If a G1 Fxxxx pattern is found, the new speed is identified
                // Carry on searching for feedrates to find the maximum print speed
                // until a feature change pattern or a wipe command is detected
                for (size_t next_pos = pos; next_pos < gcode.size();) {
                    const size_t           next_line_begin = next_pos;
                    const std::string_view next_line       = read_line(gcode, next_pos);
                    line_counter++;
                    // Up to the first extrusion, every move with an F word (a travel, a lift, the extrusion itself) sets the
                    // feedrate the extrusion inherits when no G1 F precedes it
                    if (!extrude_move_found)
                        if (const double feedrate = feedrate_word(next_line); feedrate > 0)
                            modal_feedrate = feedrate;
                    // Found an extrude move, set extrude move found flag and move to the next line
                    if ((!extrude_move_found) && starts_with(next_line, "G1 ") &&
                        next_line.find('X') != std::string::npos &&
                        next_line.find('Y') != std::string::npos &&
                        next_line.find('E') != std::string::npos) {
                        // Pattern matched, break the loop
                        extrude_move_found = true;
                        // No G1 F preceded the extrusion: the cooling buffer drops a feedrate the preceding travel or wipe
                        // already set, so the extrusion runs at that feedrate rather than at the last G1 F seen.
                        if (temp_feed_rate == 0 && modal_feedrate > 0) {
                            temp_feed_rate     = modal_feedrate;
                            m_next_feedrate    = modal_feedrate;
                            m_current_feedrate = modal_feedrate;
                        }
                        continue;
                    }
                    
                    // Found a travel move after we've found at least one extrude move
                    // We now need to stop searching for speeds as we're done printing this island
                    if (starts_with(next_line, "G1 ") &&
                        next_line.find('X') != std::string::npos && // X is present
                        next_line.find('Y') != std::string::npos && // Y is present
                        next_line.find('E') == std::string::npos && // no "E" present
                        extrude_move_found) {                       // An extrude move has happened already
                        // First travel move after extrude move found. Stop searching
                        break;
                    }
                    
                    // Found a WIPE command
                    // If we have a wipe command, usually the wipe speed is different (larger) than the max print speed
                    // for that feature. So stop searching if a wipe command is found because we do not want to overwrite the
                    // speed used for PA calculation by the Wipe speed.
                    if (wipe.in_line(next_line_begin, next_line)) {
                        break; // Stop searching if wipe command is found
                    }
                    
                    // Found another PA_CHANGE pattern
                    // If RC = 1, it means we have a role change, so stop trying to find the max speed for the feature.
                    // This is possibly redundant as a new feature would always have a travel move preceding it
                    // but check anyway. However check last so to not invoke it without reason...
                    if (starts_with(next_line, "; PA_CHANGE")) {
                        std::size_t rc_pos = next_line.rfind("RC:");
                        if (rc_pos != std::string::npos) {
                            int rc_value = std::stoi(std::string(next_line.substr(rc_pos + 3)));
                            if (rc_value == 1) {
                                break; // Role change found, stop searching
                            }
                        }
                    }
                    
                    // Found a Feedrate change command
                    // If the new feedrate is greater than any feedrate encountered so far after the PA change command, use that to calculate the PA value
                    // Also if this is the first feedrate we encounter, store it as the next feedrate.
                    if (starts_with(next_line, "G1 F")) {
                        const double feedrate = parse_feedrate(next_line.substr(4));
                        if(line_counter==1){ // this is the first command after the PA change pattern, and hence before any extrusion has happened. Reset
                                            // the current speed to this one
                            m_current_feedrate = feedrate;
                        }
                        if (temp_feed_rate < feedrate) {
                            temp_feed_rate = feedrate;
                        }
                        if(m_next_feedrate < EPSILON){ // This the first feedrate found after the PA Change command
                            m_next_feedrate = feedrate;
                        }
                        continue;
                    }
                }
                
                // If we found a new maximum feedrate after the PA change command, use it
                if (temp_feed_rate > 0) {
                    m_max_next_feedrate = temp_feed_rate;
                } else // If we didnt find a new feedrate at all after the PA change command, use the current feedrate.
                    m_max_next_feedrate = m_current_feedrate;
                
                // Calculate the predicted PA using the upcomming feature maximum feedrate
                // Get the interpolator for the active tool
                AdaptivePAInterpolator* interpolator = getInterpolator(m_last_config_index);
                
                double predicted_pa = 0;
                double adaptive_PA_speed = 0;
            
                if(!interpolator){ // Tool not found in the interpolator map
                    // Tool not found in the PA interpolator to tool map
                    predicted_pa = m_config.enable_pressure_advance.get_at(m_last_config_index) ? m_config.pressure_advance.get_at(m_last_config_index) : 0;
                    if(m_config.gcode_comments) output += "; APA: Tool doesnt have APA enabled\n";
                } else if (!interpolator->isInitialised() || (!m_config.adaptive_pressure_advance.get_at(m_last_config_index)) )
                    // Check if the model is not initialised by the constructor for the active extruder
                    // Also check that adaptive PA is enabled for that extruder. This should not be needed
                    // as the PA change flag should not be set upstream (in the GCode.cpp file) if adaptive PA is disabled
                    // however check for robustness sake.
                {
                    // Model failed or adaptive pressure advance not enabled - use default value from m_config
                    predicted_pa = m_config.enable_pressure_advance.get_at(m_last_config_index) ? m_config.pressure_advance.get_at(m_last_config_index) : 0;
                    if(m_config.gcode_comments) output += "; APA: Interpolator setup failed, using default pressure advance\n";
                } else { // Model setup succeeded
                    // Proceed to identify the print speed to use to calculate the adaptive PA value
                    if(isOverhang > 0){  // If we are in an overhang area, use the minimum between current print speed
                                        // and any speed immediately after
                                        // In most cases the current speed is the minimum one;
                                        // however if slowdown for layer cooling is enabled, the overhang
                                        // may be slowed down more than the current speed.
                        adaptive_PA_speed = (m_current_feedrate == 0 || m_next_feedrate == 0) ?
                                                std::max(m_current_feedrate, m_next_feedrate) :
                                                std::min(m_current_feedrate, m_next_feedrate);
                    }else{                // If this is not an overhang area, use the maximum speed from the current and
                                          // upcomming speeds for the island.
                        adaptive_PA_speed = std::max(m_max_next_feedrate,m_current_feedrate);
                    }
                    
                    // Calculate the adaptive PA value
                    predicted_pa = (*interpolator)(mm3mm_value * adaptive_PA_speed, accel_value);
                    
                    // This is a bridge, use the dedicated PA setting.
                    if(isBridge && m_config.adaptive_pressure_advance_bridges.get_at(m_last_config_index) > EPSILON)
                        predicted_pa = m_config.adaptive_pressure_advance_bridges.get_at(m_last_config_index);
                    
                    if (predicted_pa < 0) { // If extrapolation fails, fall back to the default PA for the extruder.
                        predicted_pa = m_config.enable_pressure_advance.get_at(m_last_config_index) ? m_config.pressure_advance.get_at(m_last_config_index) : 0;
                        if(m_config.gcode_comments) output += "; APA: Interpolation failed, using fallback pressure advance value\n";
                    }
                }
                if(m_config.gcode_comments) {
                    // Output debug GCode comments
                    output.append(line).append(1, '\n'); // Output PA change command tag
                    if(isBridge && m_config.adaptive_pressure_advance_bridges.get_at(m_last_config_index) > EPSILON)
                        output += "; APA Model Override (bridge)\n";
                    output += "; APA Current Speed: " + std::to_string(m_current_feedrate) + "\n";
                    output += "; APA Next Speed: " + std::to_string(m_next_feedrate) + "\n";
                    output += "; APA Max Next Speed: " + std::to_string(m_max_next_feedrate) + "\n";
                    output += "; APA Speed Used: " + std::to_string(adaptive_PA_speed) + "\n";
                    output += "; APA Flow rate: " + std::to_string(mm3mm_value * m_max_next_feedrate) + "\n";
                    output += "; APA Prev PA: " + std::to_string(m_last_predicted_pa) + " New PA: " + std::to_string(predicted_pa) + "\n";
                }
                if (config_index_changed || std::fabs(predicted_pa - m_last_predicted_pa) > EPSILON) {
                    output += m_gcodegen.writer().set_pressure_advance(predicted_pa); // Use m_writer to set pressure advance
                    m_last_predicted_pa = predicted_pa; // Update the last predicted PA value
                }
            }
        }
    }

    if (unchanged_begin < gcode.size()) {
        output.append(gcode, unchanged_begin, std::string::npos);
        if (output.back() != '\n')
            output += '\n';
    }
    return output;
}

// The model line with the whitespace around each comma-separated value removed.
static std::string trim_adaptive_pa_model_fields(const std::string& line)
{
    std::string trimmed;
    std::istringstream line_stream(line);
    std::string field;
    bool first = true;
    while (std::getline(line_stream, field, ',')) {
        const auto begin = field.find_first_not_of(" \t\r");
        const auto end   = field.find_last_not_of(" \t\r");
        if (!first)
            trimmed += ',';
        if (begin != std::string::npos)
            trimmed += field.substr(begin, end - begin + 1);
        first = false;
    }
    return trimmed;
}

std::string AdaptivePAProcessor::validate_adaptive_pa_model(const std::string& model_str)
{
    if (model_str.empty())
        return {}; // Empty model is valid
    
    std::istringstream model_stream(model_str);
    std::string line;
    int line_number = 0;
    
    while (std::getline(model_stream, line)) {
        ++line_number;
        
        // Whitespace around each value is ignored, as std::stod ignores it when the model is parsed
        line = trim_adaptive_pa_model_fields(line);
        if (line.empty())
            continue; // Skip empty lines

        // Only numbers, commas and dots are allowed (no letters or other characters)
        for (char c : line) {
            if (!std::isdigit(static_cast<unsigned char>(c)) && c != ',' && c != '.') {
                return Slic3r::format(_u8L("Line %1%: only numbers, commas and dots are allowed"), line_number);
            }
        }

        // Count commas to validate format (should be exactly 2 for 3 values)
        int comma_count = 0;
        for (char c : line) {
            if (c == ',') comma_count++;
        }
        
        if (comma_count != 2) {
            return Slic3r::format(_u8L("Line %1%: must contain exactly 3 comma-separated values (PA, flow, acceleration)"), line_number);
        }
        
        // Parse and validate the values
        try {
            std::istringstream line_stream(line);
            std::string value;
            
            // Parse PA
            if (!std::getline(line_stream, value, ','))
                return Slic3r::format(_u8L("Line %1%: missing PA value"), line_number);
            double pa = std::stod(value);
            
            // Parse flow
            if (!std::getline(line_stream, value, ','))
                return Slic3r::format(_u8L("Line %1%: missing flow value"), line_number);
            double flow = std::stod(value);
            
            // Parse acceleration
            if (!std::getline(line_stream, value, ','))
                return Slic3r::format(_u8L("Line %1%: missing acceleration value"), line_number);
            double accel = std::stod(value);
            
            // Validate constraints
            if (pa >= 2.0) {
                return Slic3r::format(_u8L("Line %1%: PA value must be less than 2"), line_number);
            }
            if (flow <= pa) {
                return Slic3r::format(_u8L("Line %1%: flow value must be greater than PA value"), line_number);
            }
            if (accel <= flow) {
                return Slic3r::format(_u8L("Line %1%: acceleration value must be greater than flow value"), line_number);
            }
        } catch (const std::exception&) {
            return Slic3r::format(_u8L("Line %1%: invalid numeric value"), line_number);
        }
    }
    
    return {}; // All validations passed
}

bool AdaptivePAProcessor::adaptive_pa_model_has_measurements(const std::string& model_str)
{
    std::istringstream model_stream(model_str);
    std::string line;
    while (std::getline(model_stream, line)) {
        std::istringstream line_stream(line);
        std::string value;
        while (std::getline(line_stream, value, ',')) {
            // a field that is not a number is left to validate_adaptive_pa_model
            char* end = nullptr;
            const double number = std::strtod(value.c_str(), &end);
            if (end != value.c_str() && number != 0.0)
                return true;
        }
    }
    return false;
}

} // namespace Slic3r
