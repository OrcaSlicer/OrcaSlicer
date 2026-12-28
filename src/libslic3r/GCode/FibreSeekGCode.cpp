#include "FibreSeekGCode.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace Slic3r {

namespace {

constexpr double FIBRESEEK_EPS = 1e-9;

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
    explicit FibreSeekTransformer(const FibreSeekOptions &options) : m_opt(options) {}

    std::string run(const std::string &input)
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
        for (const std::string &line : lines) {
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
        m_out.push_back("; Generated with FibreSeek Rocket Slicer v1.0.0.000");
        m_out.push_back("; Printer Processor Type: SK3");
        m_out.push_back("; LAYER_COUNT: " + std::to_string(layer_count));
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

        for (const std::string &line : lines)
            process_line(line);

        close_segment();
        close_section();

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
    int    m_current_tool = -1;
    bool   m_relative_e = true;
    double m_last_abs_e = 0.0;
    bool   m_absolute_xyz = true;

    int    m_layer_index = 0;
    bool   m_expect_layer_z = false;
    bool   m_seen_extrusion = false;

    std::string m_open_section;
    std::string m_current_role;

    bool   m_segment_open = false;
    std::vector<std::string> m_seg_moves;
    double m_seg_total_u = 0.0;
    double m_seg_end_x = 0.0;
    double m_seg_end_y = 0.0;
    double m_seg_dir_x = 1.0;
    double m_seg_dir_y = 0.0;
    bool   m_seg_has_dir = false;

    bool is_fiber_tool(int tool) const { return tool == m_opt.fiber_tool; }

    // While a fiber segment is open its content is buffered so pass-through
    // lines (fan changes, comments) keep their position relative to the moves
    // once M1001 and the restart feed have been emitted ahead of them.
    void emit_line(const std::string &line)
    {
        if (m_segment_open)
            m_seg_moves.push_back(line);
        else
            m_out.push_back(line);
    }

    std::string section_name_for_role(const std::string &role) const
    {
        if (is_fiber_tool(m_current_tool))
            return "Fiber infill";
        if (role == "Outer wall")
            return "Inset XP";
        if (role == "Overhang wall")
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

    // Replace sharp polyline corners inside a buffered fiber segment with
    // chord-approximated fillets of at least min_arc_radius so deposited tow
    // never kinks. U/V/P words are recomputed from final geometry so the M1001
    // budget stays consistent with the shortened path. Corners steeper than
    // ~171 degrees are left sharp (no sane radius fits them). Chained corners
    // stay coherent: each blended vertex becomes the start point for the next.
    void blend_corners(std::vector<std::string> &moves)
    {
        const double Rmin = m_opt.min_arc_radius;
        const double maxchord = m_opt.max_arc_segment_length > 0.0 ? m_opt.max_arc_segment_length : 8.0;
        for (size_t z = 0; z < moves.size(); ++z)
        if (moves.size() < 3 || Rmin <= 0.0)
            return;

        struct Pt { double x{}, y{}, z{}; };
        std::vector<Pt> p;
        std::vector<char> ok(moves.size(), 0);
        for (size_t i = 0; i < moves.size(); ++i) {
            std::string code = moves[i];
            const size_t semi = code.find(';');
            if (semi != std::string::npos)
                code.resize(semi);
            ParsedCommand cmd;
            if (!parse_command(code, cmd))
                continue;
            const GWord *xw = find_word(cmd, 'X');
            const GWord *yw = find_word(cmd, 'Y');
            const GWord *zw = find_word(cmd, 'Z');
            if (xw == nullptr || yw == nullptr)
                continue;
            p.push_back({xw->value, yw->value, zw != nullptr ? zw->value : 0.0});
            ok[i] = 1;
        }

        // Map each move index to its position in p/work (SIZE_MAX if not a valid XY move).
        std::vector<size_t> move_to_pidx(moves.size(), SIZE_MAX);
        {
            size_t pi = 0;
            for (size_t i = 0; i < moves.size(); ++i)
                if (ok[i])
                    move_to_pidx[i] = pi++;
        }

        std::vector<std::string> out;
        out.reserve(moves.size() + 16);
        std::vector<char> replaced(moves.size(), 0);
        std::vector<Pt> work = p;
        double lastx = p.empty() ? 0.0 : p[0].x;
        double lasty = p.empty() ? 0.0 : p[0].y;
        const double feed = m_last_f > 0.0 ? std::min(m_last_f, m_opt.max_fiber_feedrate) : 0.0;
        const double ratio = m_opt.matrix_ratio;
        const double per_mm = m_opt.fiber_per_mm;

        auto emit_move = [&](double x, double y, double z, double len) {
            const double u = len * per_mm;
            std::string line = "G1 X" + format_number(x, 3) + " Y" + format_number(y, 3);
            line += " Z" + format_number(z, 3);
            line += " V" + format_number(u * ratio, 5) + " U" + format_number(u, 5) +
                    " P" + format_number(ratio, 5);
            if (feed > 0.0)
                line += " F" + format_number(feed, 3);
            out.push_back(line);
            lastx = x;
            lasty = y;
        };

        for (size_t i = 0; i < moves.size(); ++i) {
            if (!ok[i]) {
                out.push_back(moves[i]);
                continue;
            }
            if (replaced[i])
                continue;
            // Find prev/next VALID move indices (in moves-space), then translate
            // through move_to_pidx to get the correct index into work/p.
            size_t prev_move = SIZE_MAX, next_move = SIZE_MAX;
            for (size_t j = i; j-- > 0;)
                if (ok[j]) { prev_move = j; break; }
            for (size_t j = i + 1; j < moves.size(); ++j)
                if (ok[j]) { next_move = j; break; }

            const bool has_prev = (prev_move != SIZE_MAX);
            if (next_move == SIZE_MAX) {
                out.push_back(moves[i]);
                continue;
            }
            const size_t pi = move_to_pidx[i];
            const size_t pprev = has_prev ? move_to_pidx[prev_move] : 0;
            const size_t pnext = move_to_pidx[next_move];
            const double ax = has_prev ? work[pprev].x : m_cur_x;
            const double ay = has_prev ? work[pprev].y : m_cur_y;
            const double bx = work[pi].x, by = work[pi].y;
            const double cx2 = p[pnext].x, cy2 = p[pnext].y;
            const double l1x = bx - ax, l1y = by - ay;
            const double l2x = cx2 - bx, l2y = cy2 - by;
            const double l1 = std::hypot(l1x, l1y), l2 = std::hypot(l2x, l2y);
            if (l1 <= FIBRESEEK_EPS || l2 <= FIBRESEEK_EPS) {
                out.push_back(moves[i]);
                continue;
            }
            const double pz = has_prev ? work[pprev].z : m_cur_z;
            if (std::abs(work[pi].z - pz) > 0.05 || std::abs(p[pnext].z - work[pi].z) > 0.05) {
                out.push_back(moves[i]);
                continue;
            }
            const double d1x = l1x / l1, d1y = l1y / l1;
            const double d2x = l2x / l2, d2y = l2y / l2;
            const double cross = d1x * d2y - d1y * d2x;
            const double dot = d1x * d2x + d1y * d2y;
            const double theta = std::atan2(std::abs(cross), dot);
            if (theta < 1e-4 || theta > M_PI * 0.95) {
                out.push_back(moves[i]);
                continue;
            }
            const double half = std::tan(theta / 2.0);
            const double r_fit = std::min(l1, l2) / half;
            const double R = std::min(Rmin, r_fit);
            if (R <= FIBRESEEK_EPS) {
                out.push_back(moves[i]);
                continue;
            }
            const double t = R * half;
            const double t1x = bx - d1x * t, t1y = by - d1y * t;
            const double t2x = bx + d2x * t, t2y = by + d2y * t;
            // Fillet circle center: intersection of the two perpendiculars.
            const double b1 = d1x * t1x + d1y * t1y;
            const double b2 = d2x * t2x + d2y * t2y;
            const double det = cross;
            const double ccx = (b1 * d2y - b2 * d1y) / det;
            const double ccy = (d1x * b2 - d2x * b1) / det;
            emit_move(t1x, t1y, work[pi].z, std::hypot(t1x - lastx, t1y - lasty));
            const double a1 = std::atan2(t1y - ccy, t1x - ccx);
            const double a2 = std::atan2(t2y - ccy, t2x - ccx);
            double delta = a2 - a1;
            while (delta > M_PI) delta -= 2.0 * M_PI;
            while (delta < -M_PI) delta += 2.0 * M_PI;
            const double arc_len = std::abs(delta) * R;
            const int nchords = std::max(1, static_cast<int>(std::ceil(arc_len / maxchord)));
            for (int k = 1; k <= nchords; ++k) {
                const double frac = static_cast<double>(k) / static_cast<double>(nchords);
                const double a = a1 + delta * frac;
                const double px = ccx + R * std::cos(a);
                const double py = ccy + R * std::sin(a);
                emit_move(px, py, work[pi].z, std::hypot(px - lastx, py - lasty));
            }
            work[pi] = {t2x, t2y, work[pi].z};
            replaced[i] = 1;
        }

        // Recompute the segment budget from the final geometry.
        m_seg_total_u = 0.0;
        for (const auto &line : out) {
            const size_t upos = line.find("U");
            if (upos != std::string::npos)
                m_seg_total_u += std::strtod(line.c_str() + upos + 1, nullptr);
        }
        moves.swap(out);
    }

    void close_segment()
    {
        if (! m_segment_open)
            return;
        blend_corners(m_seg_moves);
        const int budget = static_cast<int>(std::floor(m_opt.restart_feed + m_seg_total_u + FIBRESEEK_EPS));
        m_out.push_back("M1001 L" + std::to_string(budget));
        m_out.push_back("G1 F1200 U" + format_number(m_opt.restart_feed, 2) + " ; Extrude restart");
        m_out.push_back("G1 F600 V" + format_number(m_opt.matrix_prime, 2) + " ; Extrude restart");
        for (const std::string &move : m_seg_moves)
            m_out.push_back(move);
        m_out.push_back("; Start to cut");
        m_out.push_back("M2800");
        m_out.push_back("M400");
        m_out.push_back(";CUT DISTANCE " + format_number(m_opt.tail_length, 1));

        // Separation move away from the cut tow, following the last move direction.
        const double dx = m_seg_has_dir ? m_seg_dir_x : 1.0;
        const double dy = m_seg_has_dir ? m_seg_dir_y : 0.0;
        const double sep_x = m_seg_end_x + dx * 0.6;
        const double sep_y = m_seg_end_y + dy * 0.6;
        const double wipe_x = sep_x + dx * 0.6;
        const double wipe_y = sep_y + dy * 0.6;
        const double park_x = wipe_x + dx * 1.0;
        const double park_y = wipe_y + dy * 1.0;
        m_out.push_back("G0 X" + format_number(sep_x, 3) + " Y" + format_number(sep_y, 3) + " F120");
        m_out.push_back("G1 X" + format_number(wipe_x, 3) + " Y" + format_number(wipe_y, 3) +
                        " V" + format_number(0.6 * m_opt.matrix_ratio, 5) + " F600 ; Wipe matrix");
        m_out.push_back("; Cutting completed.");
        m_out.push_back("G1 F600 V-" + format_number(m_opt.retract_length, 2) + " ; Retract");
        m_out.push_back("G0 X" + format_number(park_x, 3) + " Y" + format_number(park_y, 3) + " F480 ; Wipe/park");
        m_out.push_back("M1002");

        m_cur_x = park_x;
        m_cur_y = park_y;
        m_seg_moves.clear();
        m_seg_total_u = 0.0;
        m_seg_has_dir = false;
        m_segment_open = false;
    }

    void process_comment_line(const std::string &line, const std::string &comment)
    {
        const std::string t = trim_copy(comment);
        if (starts_with(t, ";TYPE:")) {
            close_segment();
            close_section();
            m_current_role = trim_copy(t.substr(6));
            return;
        }
        if (starts_with(t, ";LAYER_CHANGE")) {
            close_segment();
            close_section();
            ++ m_layer_index;
            m_expect_layer_z = true;
            return;
        }
        if (m_expect_layer_z && starts_with(t, ";Z:")) {
            const double z = std::strtod(t.c_str() + 3, nullptr);
            m_out.push_back("; LAYER:" + std::to_string(m_layer_index) + " [" + format_number(z, 3) + "]");
            m_expect_layer_z = false;
            m_cur_z = z;
            return;
        }
        if (starts_with(t, ";HEIGHT:"))
            return;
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
            const auto& knobs = m_opt.knobs_for_z(m_cur_z);
            const int port = knobs.part_fan_port >= 0 ? knobs.part_fan_port : m_opt.part_fan_port;
            emit_line("M106 P" + std::to_string(port) + " S0");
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

    void rewrite_fan(const ParsedCommand &cmd, const std::string &line, const std::string &comment)
    {
        if (find_word(cmd, 'P') != nullptr) {
            emit_line(line);
            return;
        }
        const GWord *s = find_word(cmd, 'S');
        const double speed = s != nullptr ? s->value : 0.0;
        const auto& knobs = m_opt.knobs_for_z(m_cur_z);
        const int port = knobs.part_fan_port >= 0 ? knobs.part_fan_port : m_opt.part_fan_port;
        std::string out = "M106 P" + std::to_string(port) + " S" + format_number(speed, 0);
        if (! comment.empty())
            out += " " + comment;
        emit_line(out);
    }

    void handle_tool_change(int new_tool)
    {
        close_segment();
        close_section();
        if (new_tool == m_current_tool) {
            m_out.push_back("T" + std::to_string(new_tool));
            return;
        }
        const bool new_is_fiber = is_fiber_tool(new_tool);
        const int  new_temp     = new_is_fiber ? m_opt.fiber_temperature : m_opt.plastic_temperature;
        const bool old_is_fiber = is_fiber_tool(m_current_tool);

        m_out.push_back("; Start change extruder");
        m_out.push_back("M400");
        // Heat the incoming tool, drop the outgoing tool to standby, wait for
        // the incoming nozzle, then switch and wipe it at the brush station.
        if (new_temp > 0)
            m_out.push_back("M104 S" + std::to_string(new_temp) + " T" + std::to_string(new_tool));
        if (m_current_tool >= 0) {
            const int old_temp = old_is_fiber ? m_opt.fiber_temperature : m_opt.plastic_temperature;
            if (old_temp > 0)
                m_out.push_back("M104 S" + std::to_string(m_opt.standby_temperature) + " T" + std::to_string(m_current_tool));
            if (old_is_fiber && ! new_is_fiber) {
                m_out.push_back("G1 F600 V-" + format_number(m_opt.toolchange_retract_length, 2) + " ; Retract");
            }
        }
        if (new_temp > 0)
            m_out.push_back("M109 S" + std::to_string(new_temp) + " T" + std::to_string(new_tool));
        m_out.push_back("T" + std::to_string(new_tool) + " ; switch extruder type to:" +
                        (new_is_fiber ? "FIBER" : "PLASTIC"));
        // The T0/T1 macros both activate plastic extruders (ACTIVATE_EXTRUDER
        // EXTRUDER=extruder / extruder1); the fiber motor (extruder2) is selected
        // only via SET_EXTRUDER_MODE. Mode 1 is direct-drive UV co-extrusion
        // (resin and tow through the same nozzle); mode 2 restores plastic-only
        // motion so the tow queue does not keep feeding during resin passes.
        m_out.push_back(std::string("SET_EXTRUDER_MODE S=") + (new_is_fiber ? "1" : "2"));
        m_out.push_back("MOVE_TO_BRUSH_STATION");
        m_out.push_back("CLEAN_NOZZLE");
        m_out.push_back("MOVE_OUT_BRUSH_STATION");
        m_out.push_back("; End change extruder");
        m_current_tool = new_tool;
    }

    void handle_move(const ParsedCommand &cmd, const std::string &raw_line)
    {
        const bool g0 = cmd.number == 0;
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

        if (is_fiber_tool(m_current_tool)) {
            if (g0) {
                close_segment();
                m_out.push_back(raw_line);
                m_cur_x = x; m_cur_y = y; m_cur_z = z;
                return;
            }
            if (! has_e) {
                close_segment();
                m_out.push_back(raw_line);
                m_cur_x = x; m_cur_y = y; m_cur_z = z;
                return;
            }
            if (e_delta <= 0.0 || std::abs(e_delta) <= FIBRESEEK_EPS) {
                // Fiber retract/unretract or E-only move: U is never retracted.
                close_segment();
                return;
            }
            const double dx = x - m_cur_x;
            const double dy = y - m_cur_y;
            const double dist = std::hypot(dx, dy);
            if (dist <= FIBRESEEK_EPS) {
                // Extrusion-only move (unretract/prime): replaced by V prime at segment open.
                return;
            }
            if (! m_segment_open) {
                m_segment_open = true;
                m_seg_moves.clear();
                m_seg_total_u = 0.0;
                m_seg_has_dir = false;
            }
            if (m_seg_moves.empty())
                ensure_section_open();
            const auto& knobs = m_opt.knobs_for_z(m_cur_z);
            const double ratio       = knobs.matrix_ratio > 0 ? knobs.matrix_ratio : m_opt.matrix_ratio;
            const double feed_per_mm = knobs.fiber_per_mm   > 0 ? knobs.fiber_per_mm   : m_opt.fiber_per_mm;
            const double u = dist * feed_per_mm;
            const double v = u * ratio;
            m_seg_total_u += u;
            std::string move = "G1 X" + format_number(x, 3) + " Y" + format_number(y, 3);
            if (zw != nullptr)
                move += " Z" + format_number(z, 3);
            move += " V" + format_number(v, 5) + " U" + format_number(u, 5) +
                    " P" + format_number(ratio, 5);
            const double feed = m_last_f > 0.0 ? std::min(m_last_f, m_opt.max_fiber_feedrate) : 0.0;
            if (feed > 0.0)
                move += " F" + format_number(feed, 3);
            emit_line(move);
            m_seg_end_x = x;
            m_seg_end_y = y;
            m_seg_dir_x = dx / dist;
            m_seg_dir_y = dy / dist;
            m_seg_has_dir = true;
            m_cur_x = x; m_cur_y = y; m_cur_z = z;
            m_seen_extrusion = true;
            return;
        }

        // Fiber -> plastic tool change or other non-fiber motion closes any open fiber segment.
        close_segment();
        const double plastic_dist = std::hypot(x - m_cur_x, y - m_cur_y);
        if (has_e && e_delta > FIBRESEEK_EPS && plastic_dist > FIBRESEEK_EPS) {
            ensure_section_open();
            m_seen_extrusion = true;
        }
        m_out.push_back(raw_line);
        m_cur_x = x; m_cur_y = y; m_cur_z = z;
    }

    // Arc (G2/G3) handling: FibreSeek printers accept G0/G1 only, so arcs are
    // linearized into G1 chords. Used for both plastic and fiber tools.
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
            while (sweep <= 0.0) sweep += 2.0 * M_PI;
        } else {
            while (sweep >= 0.0) sweep -= 2.0 * M_PI;
        }
        const double tol = std::max(m_opt.arc_tolerance, 1e-4);
        const double dmax = (tol >= r) ? M_PI : 2.0 * std::acos(1.0 - tol / r);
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

std::string fibreseek_transform_gcode(const std::string &input, const FibreSeekOptions &options)
{
    FibreSeekTransformer transformer(options);
    return transformer.run(input);
}

} // namespace Slic3r
