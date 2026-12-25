#include "SmoothZSpeed.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Bambu Studio / Creality Print defaults. Simple mode is deliberately zero configuration, so these
// are fixed here instead of being exposed as options.
constexpr int    kWindow             = 11;
constexpr double kRadius             = 2.0;
constexpr double kStopThresholdMmMin = 5.0 * 60.0;  // stop once adjacent layers differ by 5 mm/s
constexpr int    kMaxSteps           = 1000;
constexpr double kMinOuterWallMmMin  = 10.0 * 60.0; // never smooth a wall down below this
constexpr int    kSkipFirstLayers    = 1;
constexpr double kTwoPi              = 6.28318530717958647692;

// Orca and Prusa write ";TYPE:", Bambu flavour writes "; FEATURE:". Both are recognised. The layer
// markers stay as strict as the plugin's: a case-insensitive "^;\s*LAYER_CHANGE" also swallows the
// "; layer_change_gcode = ..." line Orca prints in its settings header, which is not a layer.
const std::regex re_layer_change(R"(^;LAYER_CHANGE)");
const std::regex re_layer_bambu (R"(^;\s*layer\s+num/total_layer_count\s*:)");
const std::regex re_feature     (R"(^;\s*(?:TYPE|FEATURE)\s*:\s*(.+))", std::regex::icase);

struct Layer {
    std::vector<double> speeds; // modal feedrate, mm/min, of each outer wall extrusion move
    std::vector<size_t> lines;  // index of the line carrying that move
};

// Split a line into the part before its comment, the comment (terminator included, empty when the
// line has none) and the terminator (empty when the comment swallowed it). Line endings survive
// the round trip untouched, so a CRLF file stays a CRLF file.
void split_line(const std::string &line, std::string &code, std::string &comment, std::string &term)
{
    size_t body = line.size();
    if (body > 0 && line[body - 1] == '\n') {
        --body;
        if (body > 0 && line[body - 1] == '\r')
            --body;
    }
    term = line.substr(body);

    const size_t semi = line.find(';');
    if (semi == std::string::npos || semi > body) {
        code = line.substr(0, body);
        comment.clear();
    } else {
        code    = line.substr(0, semi);
        comment = line.substr(semi);
        term.clear();
    }
}

// Value of the word addressed by `letter`, or false when the word is absent. Only the code part of
// a line is ever scanned, so comments and thumbnail payloads cannot be read as coordinates. Orca
// writes extrusion without a leading zero ("E.448002"), so a lone dot starts a value too.
bool word_value(const std::string &code, char letter, double &out)
{
    const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    for (size_t i = 0; i < code.size(); ++i) {
        if (code[i] != letter && code[i] != lower)
            continue;
        const char *begin = code.c_str() + i + 1;
        if (*begin != '-' && *begin != '+' && *begin != '.' && !std::isdigit(static_cast<unsigned char>(*begin)))
            continue;
        char       *endp  = nullptr;
        const double value = std::strtod(begin, &endp);
        if (endp == begin)
            continue;
        out = value;
        return true;
    }
    return false;
}

// G0..G3, rejecting G10/G20/G21/G28/G92 which share their first two characters with a move.
bool is_move(const std::string &code)
{
    if (code.size() < 2 || (code[0] != 'G' && code[0] != 'g'))
        return false;
    if (code[1] < '0' || code[1] > '3')
        return false;
    return code.size() == 2 || !std::isdigit(static_cast<unsigned char>(code[2]));
}

std::string trim_copy(const std::string &s)
{
    size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])))
        --e;
    return s.substr(b, e - b);
}

// Overhang, inner and every other feature are deliberately not matched: they keep whatever speed
// their own settings gave them, which is what the review asked this family of features to hold to.
bool is_outer_wall_name(const std::string &raw)
{
    std::string name = trim_copy(raw);
    std::transform(name.begin(), name.end(), name.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name == "outer wall" || name == "outer perimeter";
}

std::vector<double> gaussian_kernel()
{
    std::vector<double> kernel;
    const int half = kWindow / 2;
    kernel.reserve(kWindow);
    for (int x = -half; x <= half; ++x)
        kernel.push_back(std::exp(-(x * x) / (2.0 * kRadius * kRadius)) / (kRadius * std::sqrt(kTwoPi)));
    return kernel;
}

// Iterative gaussian relaxation across layers, clamping down only: a filtered value is adopted only
// when it is lower than what is already there, so a slow layer never drags its neighbours down and
// nothing ever speeds up.
void relax(std::vector<double> &speeds, const std::vector<double> &kernel, double kernel_sum)
{
    const int half  = kWindow / 2;
    const int first = kSkipFirstLayers;
    const int last  = static_cast<int>(speeds.size()) - 1;
    if (last <= first)
        return;

    for (int step = 0; step < kMaxSteps; ++step) {
        double max_diff = 0.0;
        for (int i = first; i < last; ++i)
            max_diff = std::max(max_diff, std::fabs(speeds[i + 1] - speeds[i]));
        if (max_diff <= kStopThresholdMmMin)
            break;

        std::vector<double> next = speeds;
        for (int i = first; i <= last; ++i) {
            double acc = 0.0;
            for (int j = -half; j <= half; ++j) {
                const int p = std::min(std::max(i + j, first), last);
                acc += kernel[j + half] * speeds[p];
            }
            const double filtered = acc / kernel_sum;
            if (filtered < next[i])
                next[i] = filtered;
        }
        speeds = std::move(next);
    }
}

// Replace the line's feedrate, or append one when it has none. Only the code part is rewritten;
// the comment and the line terminator come back exactly as they went in.
std::string set_feedrate(const std::string &line, double mm_min)
{
    char buf[48];
    std::snprintf(buf, sizeof(buf), "F%.1f", mm_min);

    std::string code, comment, term;
    split_line(line, code, comment, term);

    size_t start = std::string::npos, end = std::string::npos;
    for (size_t i = 0; i < code.size(); ++i) {
        if (code[i] != 'F' && code[i] != 'f')
            continue;
        if (i + 1 >= code.size() || !std::isdigit(static_cast<unsigned char>(code[i + 1])))
            continue;
        if (i > 0 && std::isalpha(static_cast<unsigned char>(code[i - 1])))
            continue;
        start = i;
        end   = i + 1;
        while (end < code.size() && (std::isdigit(static_cast<unsigned char>(code[end])) || code[end] == '.'))
            ++end;
        break;
    }

    std::string out;
    if (start != std::string::npos) {
        out = code.substr(0, start) + buf + code.substr(end);
    } else {
        size_t e = code.size();
        while (e > 0 && std::isspace(static_cast<unsigned char>(code[e - 1])))
            --e;
        out  = code.substr(0, e);
        out += ' ';
        out += buf;
        if (!comment.empty())
            out += ' ';
    }
    out += comment;
    out += term;
    return out;
}

} // namespace

std::string smooth_wall_speeds_along_z(std::string gcode)
{
    std::vector<std::string> lines;
    for (size_t pos = 0; pos < gcode.size();) {
        const size_t nl = gcode.find('\n', pos);
        if (nl == std::string::npos) {
            lines.emplace_back(gcode.substr(pos));
            break;
        }
        lines.emplace_back(gcode.substr(pos, nl - pos + 1));
        pos = nl + 1;
    }

    std::vector<Layer> layers;
    double modal_f = 6000.0; // the seed before the first explicit feedrate
    bool    outer   = false;

    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string &line = lines[i];

        // Only comment-shaped lines can be a layer or feature marker, so G-code never reaches the
        // regular expressions below.
        const size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == ';') {
            if (std::regex_search(line, re_layer_change) || std::regex_search(line, re_layer_bambu)) {
                layers.emplace_back();
                outer = false;
                continue;
            }
            std::smatch match;
            if (std::regex_search(line, match, re_feature)) {
                outer = is_outer_wall_name(match[1].str());
                continue;
            }
            continue; // an ordinary comment carries no motion
        }

        std::string code, comment, term;
        split_line(line, code, comment, term);

        double f = 0.0;
        if (word_value(code, 'F', f))
            modal_f = f;

        if (!outer || layers.empty() || !is_move(code))
            continue;
        double e = 0.0;
        if (word_value(code, 'E', e) && e > 0.0) {
            layers.back().speeds.push_back(modal_f);
            layers.back().lines.push_back(i);
        }
    }

    // Nothing to relax across: leave the G-code exactly as it came in.
    if (layers.size() <= static_cast<size_t>(kSkipFirstLayers) + 1)
        return gcode;

    // Seed every layer with its own fastest outer wall feedrate, carrying the previous value into
    // layers that printed no outer wall at all.
    std::vector<double> baseline;
    baseline.reserve(layers.size());
    for (const Layer &layer : layers) {
        if (layer.speeds.empty())
            baseline.push_back(baseline.empty() ? 6000.0 : baseline.back());
        else
            baseline.push_back(*std::max_element(layer.speeds.begin(), layer.speeds.end()));
    }

    const std::vector<double> kernel     = gaussian_kernel();
    const double              kernel_sum = std::accumulate(kernel.begin(), kernel.end(), 0.0);

    std::vector<double> target = baseline;
    relax(target, kernel, kernel_sum);
    for (double &speed : target)
        speed = std::max(kMinOuterWallMmMin, speed);

    for (size_t i = kSkipFirstLayers; i < layers.size(); ++i) {
        const Layer &layer = layers[i];
        for (size_t j = 0; j < layer.speeds.size(); ++j)
            if (layer.speeds[j] > target[i])
                lines[layer.lines[j]] = set_feedrate(lines[layer.lines[j]], target[i]);
    }

    std::string out;
    out.reserve(gcode.size());
    for (const std::string &line : lines)
        out += line;
    return out;
}

} // namespace Slic3r
