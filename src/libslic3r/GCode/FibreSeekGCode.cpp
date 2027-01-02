#include "FibreSeekGCode.hpp"

#include "FiberStrandEmitter.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

constexpr double FIBRESEEK_EPS = 1e-9;

// Ports of M106.
constexpr int PLASTIC_FAN = 1;
constexpr int FIBER_FAN   = 2;

// Grams per meter, from the files of the vendor.
constexpr double FIBER_WEIGHT = 0.102;

std::string trim_copy(const std::string &s)
{
    size_t b = 0;
    size_t e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++ b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        -- e;
    return s.substr(b, e - b);
}

bool starts_with(const std::string &s, const char *prefix)
{
    const size_t n = std::char_traits<char>::length(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

// Strip a trailing ';' comment. The comment part is returned in comment.
std::string split_code_comment(const std::string &line, std::string &comment)
{
    const size_t pos = line.find(';');
    if (pos == std::string::npos) {
        comment.clear();
        return trim_copy(line);
    }
    comment = line.substr(pos);
    return trim_copy(line.substr(0, pos));
}

std::string format_number(double v, int digits)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", digits, v);
    std::string s(buf);
    if (s.find('.') != std::string::npos) {
        while (! s.empty() && s.back() == '0')
            s.pop_back();
        if (! s.empty() && s.back() == '.')
            s.pop_back();
    }
    if (s == "-0")
        s = "0";
    return s;
}

struct GWord {
    char   letter;
    double value;
};

struct ParsedCommand {
    bool               ok = false;
    char               letter = 0;
    int                number = 0;
    std::vector<GWord> words;
};

// Parse a trimmed G-code code portion (comment already removed). Fails for
// firmware macro names such as MOVE_TO_BRUSH_STATION, which are passed through.
bool parse_command(const std::string &code, ParsedCommand &out)
{
    out = ParsedCommand{};
    if (code.empty())
        return false;
    const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(code[0])));
    if (letter != 'G' && letter != 'M' && letter != 'T')
        return false;
    size_t i = 1;
    if (i >= code.size() || ! std::isdigit(static_cast<unsigned char>(code[i])))
        return false;
    int number = 0;
    while (i < code.size() && std::isdigit(static_cast<unsigned char>(code[i]))) {
        number = number * 10 + (code[i] - '0');
        ++ i;
    }
    out.letter = letter;
    out.number = number;
    while (i < code.size()) {
        while (i < code.size() && std::isspace(static_cast<unsigned char>(code[i])))
            ++ i;
        if (i >= code.size())
            break;
        const char wl = static_cast<char>(std::toupper(static_cast<unsigned char>(code[i])));
        if (! std::isalpha(static_cast<unsigned char>(wl))) {
            ++ i;
            continue;
        }
        ++ i;
        char *end = nullptr;
        const double value = std::strtod(code.c_str() + i, &end);
        if (end == code.c_str() + i) {
            out.words.push_back({wl, 0.0});
        } else {
            i = static_cast<size_t>(end - code.c_str());
            out.words.push_back({wl, value});
        }
    }
    out.ok = true;
    return true;
}

const GWord *find_word(const ParsedCommand &cmd, char letter)
{
    for (const GWord &w : cmd.words)
        if (w.letter == letter)
            return &w;
    return nullptr;
}

class FibreSeekTransformer
{
public:
    explicit FibreSeekTransformer(const FibreSeekOptions &options) : m_opt(options), m_current_tool(options.initial_tool) {}

    std::string run(const std::string &input, std::vector<size_t> *new_lines)
    {
        std::vector<std::string> lines;
        {
            size_t pos = 0;
            while (pos <= input.size()) {
                const size_t nl = input.find('\n', pos);
                std::string line = input.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
                if (! line.empty() && line.back() == '\r')
                    line.pop_back();
                lines.push_back(std::move(line));
                if (nl == std::string::npos)
                    break;
                pos = nl + 1;
            }
            if (! lines.empty() && lines.back().empty() && ! input.empty() && input.back() == '\n')
                lines.pop_back();
        }

        // Pre-scan for layer count and retained preamble commands.
        int    layer_count = 0;
        bool   has_g90 = false;
        bool   has_m83 = false;
        std::string date;
        for (const std::string &line : lines) {
            if (date.empty())
                date = export_date(line);
            std::string comment;
            const std::string code = split_code_comment(line, comment);
            ParsedCommand cmd;
            if (parse_command(code, cmd)) {
                if (cmd.letter == 'G' && cmd.number == 90)
                    has_g90 = true;
                if (cmd.letter == 'M' && cmd.number == 83)
                    has_m83 = true;
            } else if (starts_with(trim_copy(line), ";LAYER_CHANGE")) {
                ++ layer_count;
            }
        }

        m_out.reserve(lines.size() + 64);
        // The printer reads the temperatures, the size of the print and the rest of what it has to know in advance only from
        // files that it takes for those of Rocket Slicer. It looks for "<name> <version> on".
        m_out.push_back("; Generated with FibreSeek Rocket Slicer v1.0.0.000" + (date.empty() ? "" : " on " + date));
        m_out.push_back("; Printer Processor Type: SK3");
        m_out.push_back("; LAYER_COUNT: " + std::to_string(layer_count));
        const bool composite = std::any_of(lines.begin(), lines.end(), [](const std::string &line) { return starts_with(line, "M1001"); });
        m_out.push_back(std::string("; PRINTING_MODE: ") + (composite ? "Plastic and Composite" : "Plastic Only"));
        if (! has_g90)
            m_out.push_back("G90");
        if (! has_m83)
            m_out.push_back("M83");
        if (m_opt.emit_preamble) {
            m_out.push_back("SET_PRESSURE_ADVANCE EXTRUDER=extruder1 SMOOTH_TIME=0.02");
            m_out.push_back("SET_PRESSURE_ADVANCE EXTRUDER=extruder1 ADVANCE=0.07");
            m_out.push_back("SET_VELOCITY_LIMIT MINIMUM_CRUISE_RATIO=0");
            m_out.push_back("SET_TOOL_CORNER_VELOCITY T=0 SCV=1");
            m_out.push_back("SET_TOOL_CORNER_VELOCITY T=1 SCV=5");
            m_out.push_back("M141 S0");
            m_out.push_back("M191 S0");
        }

        for (const std::string &line : lines) {
            process_line(line);
            if (new_lines != nullptr)
                new_lines->push_back(m_out.size());
        }

        close_section();
        if (m_strands > 0) {
            m_out.push_back("; fiber strands = " + std::to_string(m_strands));
            m_out.push_back("; fiber used [mm] = " + format_number(m_fiber_length, 2));
        }

        if (m_opt.print_info)
            m_out.push_back(print_info(*m_opt.print_info, layer_count));

        std::string result;
        for (const std::string &l : m_out) {
            result += l;
            result += '\n';
        }
        return result;
    }

private:
    const FibreSeekOptions &m_opt;
    std::vector<std::string> m_out;

    double m_cur_x = 0.0;
    double m_cur_y = 0.0;
    double m_cur_z = 0.0;
    double m_last_f = 0.0;
    int    m_current_tool;
    bool   m_z_known = false;
    // After a tool change the nozzle stays up until the next move that feeds material.
    bool   m_lifted = false;
    bool   m_moved_since_change = false;
    // The input relies on m_last_f, but a move in between was dropped or added.
    bool   m_feedrate_changed = false;
    bool   m_plastic_retracted = false;
    bool   m_plastic_used = false;
    bool   m_matrix_fed = false;
    double m_part_fan_speed = 0.0;
    int    m_strands = 0;
    double m_fiber_length = 0.0;
    bool   m_relative_e = true;
    double m_last_abs_e = 0.0;
    bool   m_absolute_xyz = true;

    int    m_layer_index = 0;
    bool   m_expect_layer_z = false;
    bool   m_seen_extrusion = false;

    // Where plastic is printed, without the skirt and the like, and the width of the current line.
    BoundingBoxf m_print_box;
    double       m_line_width = 0.;
    double       m_print_height = 0.;

    std::string m_open_section;
    std::string m_current_role;

    static constexpr const char *GENERATED_BY = "; generated by ";

    // "2026/12/29 at 17:39" of "; generated by OrcaSlicer 2.6.0 on 2026-12-29 at 17:39:14".
    static std::string export_date(const std::string &line)
    {
        const size_t on = starts_with(line, GENERATED_BY) ? line.rfind(" on ") : std::string::npos;
        if (on == std::string::npos)
            return {};
        std::string date = trim_copy(line.substr(on + 4));
        std::replace(date.begin(), date.end(), '-', '/');
        return std::count(date.begin(), date.end(), ':') == 2 ? date.substr(0, date.rfind(':')) : date;
    }

    static double rounded(double value, double digits) { return std::round(value * digits) / digits; }

    std::string print_info(const FibreSeekPrintInfo &info, int layer_count) const
    {
        using json = nlohmann::ordered_json;
        const auto material = [](const FibreSeekPrintInfo::Material &m) {
            return json{{"length", rounded(m.length, 1000.)}, {"volume", rounded(m.volume, 10.)}, {"name", m.name},
                        {"weight", rounded(m.weight, 10.)}, {"cost", rounded(m.cost, 100.)}};
        };
        FibreSeekPrintInfo::Material fiber;
        fiber.name       = "X-CCF";
        fiber.length     = m_fiber_length / 1000.;
        fiber.weight     = fiber.length * FIBER_WEIGHT;
        json fiber_info  = material(fiber);
        fiber_info.erase("volume");
        const auto corner = [](double x, double y, double z) {
            return json{{"X", rounded(x, 1000.)}, {"Y", rounded(y, 1000.)}, {"Z", rounded(z, 1000.)}};
        };
        const Vec2d min = m_print_box.defined ? m_print_box.min : Vec2d(0., 0.);
        const Vec2d max = m_print_box.defined ? m_print_box.max : Vec2d(0., 0.);
        json model{{"total_layers", layer_count}, {"total_height", rounded(m_print_height, 1000.)},
                   {"boundingbox_min", corner(min.x(), min.y(), 0.)}, {"boundingbox_max", corner(max.x(), max.y(), m_print_height)}};
        for (const char *height : {"macro_layer_height", "shell_height", "plastic_perimeter_height", "infill_height", "thick_support_layer_height"})
            model[height] = rounded(info.layer_height, 1000.);
        json out;
        out["extruders"][std::to_string(FIBRESEEK_PLASTIC_TOOL)] =
            json{{"nozzle_diameter", info.plastic.nozzle_diameter}, {"p", material(info.plastic)}, {"f", nullptr}};
        out["extruders"][std::to_string(FIBRESEEK_FIBER_TOOL)] =
            json{{"nozzle_diameter", info.matrix.nozzle_diameter}, {"p", material(info.matrix)}, {"f", fiber_info}};
        out["time"]       = int(std::lround(info.time));
        out["model_info"] = model;
        return "; PRINTINFO: " + out.dump(-1, ' ', false, json::error_handler_t::replace);
    }

    void extend_print_box(double x, double y)
    {
        for (const char *role : {"Skirt", "Brim", "Prime tower", "Custom"})
            if (m_current_role == role)
                return;
        const Vec2d margin(m_line_width / 2., m_line_width / 2.);
        for (const Vec2d &point : {Vec2d(m_cur_x, m_cur_y), Vec2d(x, y)}) {
            m_print_box.merge(Vec2d(point - margin));
            m_print_box.merge(Vec2d(point + margin));
        }
        m_print_height = std::max(m_print_height, m_cur_z);
    }

    static bool is_fiber_tool(int tool) { return tool == FIBRESEEK_FIBER_TOOL; }

    void emit_line(const std::string &line) { m_out.push_back(line); }

    std::string section_name_for_role(const std::string &role) const
    {
        if (role == "Outer wall")
            return "Inset XP";
        if (role == "Overhang wall")
            return "Inset XP";
        if (role == "Fiber wall")
            return "Inset XF";
        if (role == "Inner wall")
            return "Inset 0";
        if (role == "Sparse infill")
            return "Cellular infill";
        if (role == "Internal solid infill" || role == "Gap infill")
            return "Micro infill";
        if (role == "Top surface")
            return "Top most solid infill";
        if (role == "Bottom surface")
            return "Bottom most solid infill";
        if (role == "Bridge" || role == "Internal Bridge")
            return "Overhang infill";
        if (role == "Skirt")
            return "Skirt";
        if (role == "Brim")
            return "Brim";
        if (role == "Support")
            return "Support thick";
        if (role == "Support interface")
            return "Support interface";
        if (role == "Support transition")
            return "Support transition";
        if (role == "Prime tower")
            return "Prime tower";
        if (role == "Ironing")
            return "Ironing";
        if (role == "Custom")
            return "Custom";
        if (role == "Multiple")
            return "Multiple";
        return role.empty() ? "Unknown" : role;
    }

    void close_section()
    {
        if (! m_open_section.empty()) {
            m_out.push_back("; " + m_open_section + " end");
            m_open_section.clear();
        }
    }

    void open_section(const std::string &name)
    {
        if (name == m_open_section)
            return;
        close_section();
        m_out.push_back("; " + name + " start");
        m_open_section = name;
    }

    // Open the section lazily, on the first extrusion move of a feature. The
    // role tag can precede the tool change that actually prints the feature,
    // so deciding the section name here uses the tool that deposits material.
    void ensure_section_open()
    {
        if (m_current_role.empty())
            return;
        open_section(section_name_for_role(m_current_role));
    }

    void process_comment_line(const std::string &line, const std::string &comment)
    {
        const std::string t = trim_copy(comment);
        if (starts_with(t, ";TYPE:")) {
            close_section();
            m_current_role = trim_copy(t.substr(6));
            return;
        }
        if (starts_with(t, ";LAYER_CHANGE")) {
            close_section();
            ++ m_layer_index;
            m_expect_layer_z = true;
            return;
        }
        if (m_expect_layer_z && starts_with(t, ";Z:")) {
            const double z = std::strtod(t.c_str() + 3, nullptr);
            m_out.push_back("; LAYER:" + std::to_string(m_layer_index) + " [" + format_number(z, 3) + "]");
            m_expect_layer_z = false;
            return;
        }
        if (starts_with(t, ";HEIGHT:"))
            return;
        if (starts_with(t, ";WIDTH:"))
            m_line_width = std::strtod(t.c_str() + 7, nullptr);
        if (const size_t on = starts_with(t, GENERATED_BY) ? t.rfind(" on ") : std::string::npos; on != std::string::npos) {
            // "on" would make the printer take this for a file with another dialect.
            emit_line(t.substr(0, on) + ", " + t.substr(on + 4));
            return;
        }
        emit_line(line);
    }

    void process_line(const std::string &line)
    {
        std::string comment;
        const std::string code = split_code_comment(line, comment);

        if (code.empty()) {
            const std::string trimmed = trim_copy(line);
            if (! trimmed.empty() && trimmed[0] == ';') {
                process_comment_line(line, trimmed);
                return;
            }
            emit_line(line);
            return;
        }

        ParsedCommand cmd;
        if (! parse_command(code, cmd)) {
            // Firmware macro or other non G/M/T line.
            if (m_expect_layer_z && ! starts_with(trim_copy(line), ";"))
                m_expect_layer_z = false;
            emit_line(line);
            return;
        }

        if (cmd.letter == 'G' && cmd.number == 92) {
            const GWord *e = find_word(cmd, 'E');
            if (e != nullptr)
                m_last_abs_e = e->value;
            emit_line(line);
            return;
        }
        if (cmd.letter == 'G' && (cmd.number == 90 || cmd.number == 91)) {
            m_absolute_xyz = (cmd.number == 90);
            emit_line(line);
            return;
        }
        if (cmd.letter == 'M' && (cmd.number == 82 || cmd.number == 83)) {
            m_relative_e = (cmd.number == 83);
            emit_line(line);
            return;
        }
        if (cmd.letter == 'M' && cmd.number == 106) {
            rewrite_fan(cmd, line, comment);
            return;
        }
        if (cmd.letter == 'M' && cmd.number == 107) {
            m_part_fan_speed = 0.0;
            emit_fan(PLASTIC_FAN, 0.0);
            return;
        }
        if (cmd.letter == 'M' && cmd.number == 1001) {
            lower_nozzle();
            ensure_section_open();
            ++ m_strands;
            emit_line(line);
            return;
        }
        if (cmd.letter == 'T') {
            handle_tool_change(cmd.number);
            return;
        }
        if (cmd.letter == 'G' && (cmd.number == 0 || cmd.number == 1)) {
            handle_move(cmd, line);
            return;
        }
        if (cmd.letter == 'G' && (cmd.number == 2 || cmd.number == 3)) {
            handle_arc(cmd);
            return;
        }
        emit_line(line);
    }

    void emit_fan(int port, double speed, const std::string &comment = {})
    {
        emit_line("M106 P" + std::to_string(port) + " S" + format_number(speed, 0) + (comment.empty() ? "" : " " + comment));
    }

    void rewrite_fan(const ParsedCommand &cmd, const std::string &line, const std::string &comment)
    {
        const GWord *p     = find_word(cmd, 'P');
        const GWord *s     = find_word(cmd, 'S');
        const double speed = s != nullptr ? s->value : 0.0;
        if (p == nullptr || int(p->value) == PLASTIC_FAN)
            m_part_fan_speed = speed;
        if (p != nullptr)
            emit_line(line);
        else
            emit_fan(PLASTIC_FAN, speed, comment);
    }

    static void emit_temperature(std::vector<std::string> &out, const char *command, int temperature, int tool)
    {
        if (temperature > 0)
            out.push_back(std::string(command) + " S" + std::to_string(temperature) + " T" + std::to_string(tool));
    }

    void clean_nozzle(bool wait_at_brush, int temperature, int tool)
    {
        emit_line("MOVE_TO_BRUSH_STATION");
        if (wait_at_brush)
            emit_temperature(m_out, "M109", temperature, tool);
        emit_line("CLEAN_NOZZLE");
        emit_line("MOVE_OUT_BRUSH_STATION");
    }

    // The same commands in the same order as Rocket Slicer. The T macros raise the nozzle by another 4 mm, go to
    // the tool switch and return to the height they were called at. The brush macros leave the nozzle at the back.
    void handle_tool_change(int new_tool)
    {
        if (new_tool != FIBRESEEK_FIBER_TOOL && new_tool != FIBRESEEK_PLASTIC_TOOL)
            throw SlicingError(_u8L("This printer has one fiber and one plastic extruder. Use only the first two filaments."));
        close_section();
        const std::string select = "T" + std::to_string(new_tool);
        if (new_tool == m_current_tool) {
            emit_line(select);
            return;
        }
        const bool        first     = m_current_tool < 0;
        const bool        lift      = ! first && m_z_known;
        const std::string lift_line = "G0 Z" + format_number(m_cur_z + m_opt.toolchange_lift, 3) + " F600";

        emit_line("; Start change extruder");
        emit_line("M400");
        if (is_fiber_tool(new_tool)) {
            const std::string select_fiber = select + " ; switch extruder type to:FIBER";
            if (first) {
                emit_temperature(m_out, "M104", m_opt.plastic_standby_temperature, FIBRESEEK_PLASTIC_TOOL);
                emit_fan(PLASTIC_FAN, 255.0);
                emit_temperature(m_out, "M109", m_opt.fiber_temperature, new_tool);
                emit_fan(PLASTIC_FAN, 0.0);
                emit_line(select_fiber);
                clean_nozzle(false, 0, new_tool);
            } else {
                emit_temperature(m_out, "M104", m_opt.fiber_temperature, new_tool);
                emit_temperature(m_out, "M104", m_opt.plastic_standby_temperature, FIBRESEEK_PLASTIC_TOOL);
                emit_fan(PLASTIC_FAN, 255.0);
                if (m_plastic_used && m_relative_e) {
                    emit_line("G1 F900 E-" + format_number(m_opt.plastic_toolchange_retract, 3));
                    m_plastic_retracted = true;
                }
                if (lift)
                    emit_line(lift_line);
                clean_nozzle(false, 0, new_tool);
                emit_line(select_fiber);
                emit_fan(FIBER_FAN, 255.0);
                emit_temperature(m_out, "M109", m_opt.fiber_temperature, new_tool);
                emit_fan(PLASTIC_FAN, 0.0);
            }
        } else {
            const std::string select_plastic = select + " ; switch extruder type to:PLASTIC";
            if (first) {
                emit_temperature(m_out, "M109", m_opt.plastic_temperature, new_tool);
                emit_line(select_plastic);
                clean_nozzle(false, 0, new_tool);
            } else {
                emit_temperature(m_out, "M104", m_opt.plastic_temperature, new_tool);
                emit_temperature(m_out, "M104", m_opt.fiber_standby_temperature, FIBRESEEK_FIBER_TOOL);
                if (m_matrix_fed)
                    emit_line("G1 F600 V-" + format_number(m_opt.matrix_toolchange_retract, 3));
                if (lift)
                    emit_line(lift_line);
                emit_line(select_plastic);
                emit_fan(PLASTIC_FAN, 255.0);
                clean_nozzle(true, m_opt.plastic_temperature, new_tool);
                emit_fan(FIBER_FAN, 0.0);
                if (m_part_fan_speed != 255.0)
                    emit_fan(PLASTIC_FAN, m_part_fan_speed);
            }
        }
        emit_line("; End change extruder");
        m_current_tool       = new_tool;
        m_lifted             = true;
        m_moved_since_change = false;
        m_matrix_fed         = false;
        m_feedrate_changed   = true;
    }

    // End the travel after a tool change, which Rocket Slicer does at the height of the tool change.
    void lower_nozzle()
    {
        if (! m_lifted)
            return;
        m_lifted = false;
        if (m_z_known) {
            if (! m_moved_since_change)
                emit_line("G0 X" + format_number(m_cur_x, 3) + " Y" + format_number(m_cur_y, 3) + " F30000");
            emit_line("G0 Z" + format_number(m_cur_z, 3) + " F600");
        }
        if (m_plastic_retracted && ! is_fiber_tool(m_current_tool)) {
            emit_line("G1 F900 E" + format_number(m_opt.plastic_toolchange_retract, 3));
            m_plastic_retracted = false;
        }
        m_feedrate_changed = true;
    }

    // `line` without the words in `letters`, or nothing if only a speed is left.
    static std::string without_words(const ParsedCommand &cmd, const char *letters)
    {
        std::string out = "G" + std::to_string(cmd.number);
        bool        moves = false;
        for (const GWord &w : cmd.words)
            if (std::strchr(letters, w.letter) == nullptr) {
                out += " " + std::string(1, w.letter) + format_number(w.value, 5);
                moves |= w.letter != 'F';
            }
        return moves ? out : std::string();
    }

    void handle_move(const ParsedCommand &cmd, const std::string &raw_line)
    {
        const GWord *xw = find_word(cmd, 'X');
        const GWord *yw = find_word(cmd, 'Y');
        const GWord *zw = find_word(cmd, 'Z');
        const GWord *ew = find_word(cmd, 'E');
        const GWord *fw = find_word(cmd, 'F');

        const double x = xw == nullptr ? m_cur_x : (m_absolute_xyz ? xw->value : m_cur_x + xw->value);
        const double y = yw == nullptr ? m_cur_y : (m_absolute_xyz ? yw->value : m_cur_y + yw->value);
        const double z = zw == nullptr ? m_cur_z : (m_absolute_xyz ? zw->value : m_cur_z + zw->value);
        if (fw != nullptr)
            m_last_f = fw->value;

        bool   has_e = false;
        double e_delta = 0.0;
        if (ew != nullptr) {
            has_e = true;
            if (m_relative_e) {
                e_delta = ew->value;
                m_last_abs_e += ew->value;
            } else {
                e_delta = ew->value - m_last_abs_e;
                m_last_abs_e = ew->value;
            }
        }

        const GWord *uw = find_word(cmd, 'U');
        const GWord *vw = find_word(cmd, 'V');
        if ((uw != nullptr || vw != nullptr) && ! is_fiber_tool(m_current_tool))
            throw SlicingError(_u8L("The G-code feeds fiber while the plastic extruder is active."));
        if (uw != nullptr)
            m_fiber_length += uw->value;
        m_matrix_fed |= vw != nullptr && vw->value > 0.0;

        std::string out_line = raw_line;
        if (has_e && is_fiber_tool(m_current_tool)) {
            // Ordinary extrusions cannot be turned into fiber here, one move at a time: the cut has to fall before the end
            // of a strand so that the severed tail can still be laid down. Only planned strands are fiber.
            if (e_delta > FIBRESEEK_EPS)
                throw SlicingError(_u8L("Walls, infill or supports are assigned to the continuous fiber extruder, which can only print fiber perimeters. "
                                        "Assign them to the plastic extruder and slice again."));
            // Fiber is never retracted. Keep only the words of a wiping move that move the head.
            out_line = without_words(cmd, "E");
        }

        const bool feeds = (has_e && e_delta > FIBRESEEK_EPS) || (uw != nullptr && uw->value > 0.0) || (vw != nullptr && vw->value > 0.0);
        if (m_lifted && feeds)
            lower_nozzle();
        else if (m_lifted && m_absolute_xyz && zw != nullptr)
            // lower_nozzle() goes to this height later.
            out_line = without_words(cmd, is_fiber_tool(m_current_tool) ? "ZE" : "Z");
        m_z_known |= zw != nullptr && m_absolute_xyz;
        m_moved_since_change |= xw != nullptr || yw != nullptr;
        if (out_line.empty()) {
            m_feedrate_changed = true;
            m_cur_x = x; m_cur_y = y; m_cur_z = z;
            return;
        }
        if (fw != nullptr)
            m_feedrate_changed = false;
        else if (m_feedrate_changed && m_last_f > 0.0) {
            std::string comment;
            out_line = split_code_comment(out_line, comment) + " F" + format_number(m_last_f, 3) + (comment.empty() ? "" : " " + comment);
            m_feedrate_changed = false;
        }

        if (has_e && e_delta > FIBRESEEK_EPS)
            m_plastic_used = true;
        const double plastic_dist = std::hypot(x - m_cur_x, y - m_cur_y);
        if (has_e && e_delta > FIBRESEEK_EPS && plastic_dist > FIBRESEEK_EPS) {
            ensure_section_open();
            extend_print_box(x, y);
            m_seen_extrusion = true;
        }
        m_out.push_back(out_line);
        m_cur_x = x; m_cur_y = y; m_cur_z = z;
    }

    // Arc (G2/G3) handling: FibreSeek printers accept G0/G1 only, so arcs are
    // linearized into G1 chords.
    void handle_arc(const ParsedCommand &cmd)
    {
        const bool ccw = cmd.number == 3;
        const GWord *xw = find_word(cmd, 'X');
        const GWord *yw = find_word(cmd, 'Y');
        const GWord *zw = find_word(cmd, 'Z');
        const GWord *ew = find_word(cmd, 'E');
        const GWord *fw = find_word(cmd, 'F');
        const GWord *iw = find_word(cmd, 'I');
        const GWord *jw = find_word(cmd, 'J');

        const double tx = xw == nullptr ? m_cur_x : (m_absolute_xyz ? xw->value : m_cur_x + xw->value);
        const double ty = yw == nullptr ? m_cur_y : (m_absolute_xyz ? yw->value : m_cur_y + yw->value);
        const double tz = zw == nullptr ? m_cur_z : (m_absolute_xyz ? zw->value : m_cur_z + zw->value);
        const double cx = m_cur_x + (iw != nullptr ? iw->value : 0.0);
        const double cy = m_cur_y + (jw != nullptr ? jw->value : 0.0);
        if (fw != nullptr)
            m_last_f = fw->value;

        bool   has_e = ew != nullptr;
        double e_delta = 0.0;
        const double start_abs_e = m_last_abs_e;
        if (has_e)
            e_delta = m_relative_e ? ew->value : (ew->value - m_last_abs_e);

        const double sx = m_cur_x;
        const double sy = m_cur_y;
        const double r = std::hypot(sx - cx, sy - cy);
        if (r <= FIBRESEEK_EPS) {
            // Degenerate arc: a single chord.
            std::string line = "G1 X" + format_number(tx, 3) + " Y" + format_number(ty, 3);
            if (zw != nullptr)
                line += " Z" + format_number(tz, 3);
            const double chord_e = m_relative_e ? e_delta : (start_abs_e + e_delta);
            if (has_e)
                line += " E" + format_number(chord_e, 5);
            if (m_last_f > 0.0)
                line += " F" + format_number(m_last_f, 3);
            ParsedCommand g1;
            g1.ok = true; g1.letter = 'G'; g1.number = 1;
            g1.words.push_back({'X', tx});
            g1.words.push_back({'Y', ty});
            if (zw != nullptr) g1.words.push_back({'Z', tz});
            if (has_e) g1.words.push_back({'E', chord_e});
            if (m_last_f > 0.0) g1.words.push_back({'F', m_last_f});
            // Use the parsed absolute-position aware path only if not relative; arcs are absolute (G90).
            const bool saved_abs = m_absolute_xyz;
            m_absolute_xyz = true;
            handle_move(g1, line);
            m_absolute_xyz = saved_abs;
            return;
        }

        double a0 = std::atan2(sy - cy, sx - cx);
        double a1 = std::atan2(ty - cy, tx - cx);
        double sweep = a1 - a0;
        if (ccw) {
            while (sweep <= 0.0) sweep += 2.0 * PI;
        } else {
            while (sweep >= 0.0) sweep -= 2.0 * PI;
        }
        const double tol = std::max(m_opt.arc_tolerance, 1e-4);
        const double dmax = (tol >= r) ? PI : 2.0 * std::acos(1.0 - tol / r);
        const int n = std::max(2, static_cast<int>(std::ceil(std::abs(sweep) / std::max(dmax, 1e-9))));

        const double start_z = m_cur_z;
        for (int i = 1; i <= n; ++ i) {
            const double a = a0 + sweep * (static_cast<double>(i) / static_cast<double>(n));
            const double px = (i == n) ? tx : cx + r * std::cos(a);
            const double py = (i == n) ? ty : cy + r * std::sin(a);
            const double pz = (i == n) ? tz : start_z;
            const double chord_e = m_relative_e ? (e_delta / n)
                                                : (start_abs_e + e_delta * (static_cast<double>(i) / static_cast<double>(n)));
            ParsedCommand g1;
            g1.ok = true; g1.letter = 'G'; g1.number = 1;
            g1.words.push_back({'X', px});
            g1.words.push_back({'Y', py});
            if (zw != nullptr && i == n)
                g1.words.push_back({'Z', pz});
            if (has_e)
                g1.words.push_back({'E', chord_e});
            if (m_last_f > 0.0)
                g1.words.push_back({'F', m_last_f});
            std::string line = "G1 X" + format_number(px, 3) + " Y" + format_number(py, 3);
            if (zw != nullptr && i == n)
                line += " Z" + format_number(pz, 3);
            if (has_e)
                line += " E" + format_number(chord_e, 5);
            if (m_last_f > 0.0)
                line += " F" + format_number(m_last_f, 3);
            const bool saved_abs = m_absolute_xyz;
            m_absolute_xyz = true;
            handle_move(g1, line);
            m_absolute_xyz = saved_abs;
        }
    }
};

} // namespace

std::string fibreseek_transform_gcode(const std::string &input, const FibreSeekOptions &options, std::vector<size_t> *new_lines)
{
    if (new_lines != nullptr)
        new_lines->clear();
    FibreSeekTransformer transformer(options);
    return transformer.run(input, new_lines);
}

FiberStrandSettings fiber_strand_settings(const PrintConfig &config)
{
    FiberStrandSettings settings;
    settings.restart_length           = config.fibreseek_restart_feed.value;
    settings.cut_distance             = config.fibreseek_cut_distance.value;
    settings.contact_radius           = config.fibreseek_contact_radius.value;
    settings.contact_radius_after_cut = config.fibreseek_contact_radius_after_cut.value;
    settings.matrix_prime             = config.fibreseek_matrix_prime.value;
    settings.matrix_retract           = config.fibreseek_retract_length.value;
    return settings;
}

} // namespace Slic3r
