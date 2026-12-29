#include "CurveModel.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <istream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include "I18N.hpp"
#include "GCode/PchipInterpolatorHelper.hpp"
#include "LocalesUtils.hpp"

namespace Slic3r {
namespace {

// The first two comma-separated fields of a saved entry, which are the ones its consumer reads.
// A later comma is never a decimal separator there, so the text from it on is left out of the row
// rather than shown as a fraction that the consumer does not see.
CurveModel::Row split_point(const std::string& parameter)
{
    const auto comma = parameter.find(',');
    if (comma == std::string::npos) return {boost::algorithm::trim_copy(parameter), std::string()};
    return {boost::algorithm::trim_copy(parameter.substr(0, comma)),
            boost::algorithm::trim_copy(parameter.substr(comma + 1, parameter.find(',', comma + 1) - comma - 1))};
}

// The text of a cell as it is saved: without spaces around it and with a decimal point.
std::string saved_cell(const std::string& text)
{
    std::string saved = boost::algorithm::trim_copy(text);
    std::replace(saved.begin(), saved.end(), ',', '.');
    return saved;
}

bool split_csv_row(const std::string& line, char separator, CurveModel::Row& row)
{
    std::vector<std::string> cells;
    size_t position = 0;
    while (true) {
        std::string cell;
        while (position < line.size() && (line[position] == ' ' || line[position] == '\t')) ++position;
        if (position < line.size() && line[position] == '"') {
            ++position;
            bool closed = false;
            while (position < line.size()) {
                const char character = line[position++];
                if (character != '"') cell += character;
                else if (position < line.size() && line[position] == '"') {
                    cell += '"';
                    ++position;
                } else {
                    closed = true;
                    break;
                }
            }
            if (!closed) return false;
            while (position < line.size() && (line[position] == ' ' || line[position] == '\t')) ++position;
            if (position < line.size() && line[position] != separator) return false;
        } else {
            const size_t start = position;
            while (position < line.size() && line[position] != separator) {
                if (line[position] == '"') return false;
                ++position;
            }
            cell = line.substr(start, position - start);
        }
        boost::algorithm::trim(cell);
        cells.push_back(std::move(cell));
        if (cells.size() > 2) return false;
        if (position == line.size()) break;
        ++position;
    }
    if (cells.size() != 2) return false;
    row = {std::move(cells[0]), std::move(cells[1])};
    return true;
}

} // namespace

CurveModel::CurveModel(std::vector<std::string> parameters)
    : m_initial_parameters(std::move(parameters)), m_parameters(m_initial_parameters),
      m_serialized_parameters(serialize_parameters(m_parameters))
{}

CurveModel::Interpolator CurveModel::make_interpolator(const std::vector<double>& x, const std::vector<double>& y) const
{
    if (x.empty() && y.empty()) return {};
    return [model = PchipInterpolatorHelper(x, y)](double value) { return model.interpolate(value); };
}

void CurveModel::accept_rows(const Rows& rows)
{
    m_parameters = encode_rows(rows, m_initial_parameters);
    m_serialized_parameters = serialize_parameters(m_parameters);
}

CurveModel::Rows CurveModel::decode_rows(const std::vector<std::string>& parameters)
{
    Rows rows;
    for (const auto& parameter : parameters)
        if (!boost::algorithm::trim_copy(parameter).empty())
            rows.push_back(split_point(parameter));
    return rows;
}

std::vector<std::string> CurveModel::encode_rows(const Rows& rows, const std::vector<std::string>& initial_parameters)
{
    std::vector<std::string> output;
    if (rows == decode_rows(initial_parameters)) return initial_parameters;
    std::vector<std::string> initial;
    for (const auto& parameter : initial_parameters)
        if (!boost::algorithm::trim_copy(parameter).empty()) initial.push_back(parameter);
    for (size_t row = 0; row < rows.size(); ++row) {
        if (row < initial.size() && rows[row] == split_point(initial[row]))
            output.push_back(initial[row]);
        else {
            output.push_back((row == 0 ? "" : "\n") + saved_cell(rows[row].first) + "," + saved_cell(rows[row].second));
        }
    }
    return output;
}

std::string CurveModel::serialize_parameters(const std::vector<std::string>& parameters)
{
    std::string serialized;
    for (const auto& parameter : parameters)
        serialized += parameter + ";";
    return serialized;
}

bool CurveModel::read_number(std::string text, double& value)
{
    boost::algorithm::trim(text);
    std::replace(text.begin(), text.end(), ',', '.');
    return try_parse_double_decimal_point(text, value);
}

std::string CurveModel::format_number(double value)
{
    return float_to_string_decimal_point(value, -1, true);
}

bool CurveModel::insert_point(Rows& rows, int& row) const
{
    if (rows.size() >= maximum_point_count()) return false;
    if (rows.size() == 1) return insert_beside_point(rows, row);
    std::vector<double> x, y;
    int error_row;
    if (read_points(rows, x, y, error_row) || x.size() < 2) return false;
    const auto x_limits = std::minmax_element(x.begin(), x.end());
    const auto y_limits = std::minmax_element(y.begin(), y.end());
    const CurveView point_view = {*x_limits.first, *x_limits.second, *y_limits.first, *y_limits.second};
    const int count = int(x.size());
    const int preferred = std::clamp(row, 1, count - 1);
    auto midpoint = [](double a, double b) {
        return std::signbit(a) == std::signbit(b) ? a + (b - a) / 2 : a / 2 + b / 2;
    };
    for (int distance = 0; distance < count - 1; ++distance) {
        for (int position : std::array<int, 2>{preferred + distance, preferred - distance}) {
            if (position < 1 || position >= count) continue;
            Row point = {format_point_number(midpoint(x[position - 1], x[position])),
                         format_point_number(midpoint(y[position - 1], y[position]))};
            double new_x, new_y;
            if (!read_number(point.first, new_x) || !read_number(point.second, new_y)) continue;
            auto candidate_x = x;
            auto candidate_y = y;
            candidate_x.insert(candidate_x.begin() + position, new_x);
            candidate_y.insert(candidate_y.begin() + position, new_y);
            // Rounding a midpoint can collapse it onto a neighbor. Also honor the
            // model's editing bounds, which may reserve a larger gap than validation.
            if (validate_points(candidate_x, candidate_y, error_row)) continue;
            const auto bounds = drag_bounds(position, candidate_x, candidate_y, point_view);
            if (new_x < bounds.min_x || new_x > bounds.max_x || new_y < bounds.min_y || new_y > bounds.max_y) continue;
            rows.insert(rows.begin() + position, std::move(point));
            row = position;
            return true;
        }
    }
    return false;
}

bool CurveModel::insert_beside_point(Rows& rows, int& row) const
{
    const Rows seeds = seed_rows();
    double x, y;
    if (seeds.empty() || !read_number(rows.front().first, x) || !read_number(rows.front().second, y)) return false;
    const CurveViewLimits limits = view_limits();
    for (int position : std::array<int, 2>{1, 0}) {
        const Row& seed = position == 1 ? seeds.back() : seeds.front();
        double new_x, new_y;
        if (!read_number(seed.first, new_x) || !read_number(seed.second, new_y)) continue;
        // A seed that is not on this side of the point lends only its other coordinate.
        if (position == 1 ? new_x <= x : new_x >= x) new_x = position == 1 ? x + limits.x_step : x - limits.x_step;
        std::vector<double> candidate_x = {x}, candidate_y = {y};
        candidate_x.insert(candidate_x.begin() + position, new_x);
        candidate_y.insert(candidate_y.begin() + position, new_y);
        // The editing bounds carry the model's rules for an end point, such as a locked coordinate.
        const CurveView bounds = drag_bounds(position, candidate_x, candidate_y, limits.bounds);
        if (!(bounds.min_x <= bounds.max_x) || !(bounds.min_y <= bounds.max_y)) continue;
        Row point = {format_point_number(std::clamp(new_x, bounds.min_x, bounds.max_x)),
                     format_point_number(std::clamp(new_y, bounds.min_y, bounds.max_y))};
        int error_row;
        if (!read_number(point.first, candidate_x[position]) || !read_number(point.second, candidate_y[position]) ||
            candidate_x[0] >= candidate_x[1] || validate_points(candidate_x, candidate_y, error_row)) continue;
        rows.insert(rows.begin() + position, std::move(point));
        row = position;
        return true;
    }
    return false;
}

bool CurveModel::move_point(int row, double proposed_x, double proposed_y, const CurveView& view,
                            std::vector<double>& x, std::vector<double>& y, Row& point) const
{
    if (row < 0 || size_t(row) >= x.size() || x.size() != y.size()) return false;
    const CurveView bounds = drag_bounds(row, x, y, view);
    auto moved_x = x;
    auto moved_y = y;
    Row moved = point;
    auto move_axis = [this](double value, double lower, double upper, double& current, std::string& text) {
        // The graph proposes the drag-start value for an axis the pointer has not moved. Saved
        // points may lie closer to a neighbor or a view edge than these bounds, so clamping
        // that value would silently rewrite it.
        if (value == current || lower > upper) return;
        std::string rounded_text = format_point_number(std::clamp(value, lower, upper));
        double rounded;
        if (!read_number(rounded_text, rounded) || rounded < lower || rounded > upper || rounded == current) return;
        current = rounded;
        text = std::move(rounded_text);
    };
    move_axis(proposed_x, bounds.min_x, bounds.max_x, moved_x[row], moved.first);
    move_axis(proposed_y, bounds.min_y, bounds.max_y, moved_y[row], moved.second);
    int error_row;
    if (moved == point || validate_points(moved_x, moved_y, error_row)) return false;
    x = std::move(moved_x);
    y = std::move(moved_y);
    point = std::move(moved);
    return true;
}

void CurveModel::record_rows(const Rows& rows)
{
    if (!m_steps.empty()) {
        const Step& current = m_steps[m_step];
        const auto same = [](const Row& a, const Row& b) {
            return saved_cell(a.first) == saved_cell(b.first) && saved_cell(a.second) == saved_cell(b.second);
        };
        if (current.mode == rows_mode() &&
            std::equal(rows.begin(), rows.end(), current.rows.begin(), current.rows.end(), same))
            return;
        m_steps.resize(m_step + 1);
        // The oldest rows are only what the first step goes back to.
        if (m_steps.size() > maximum_steps) m_steps.erase(m_steps.begin());
    }
    m_steps.push_back({rows, rows_mode()});
    m_step = m_steps.size() - 1;
}

void CurveModel::take_step(size_t step, Rows& rows)
{
    m_step = step;
    set_rows_mode(m_steps[step].mode);
    rows = m_steps[step].rows;
}

bool CurveModel::undo_rows(Rows& rows)
{
    if (m_step == 0) return false;
    take_step(m_step - 1, rows);
    return true;
}

bool CurveModel::redo_rows(Rows& rows)
{
    if (m_step + 1 >= m_steps.size()) return false;
    take_step(m_step + 1, rows);
    return true;
}

const char* CurveModel::read_csv(const std::string& text, Rows& rows, int& line) const
{
    const std::string content = text.compare(0, 3, "\xEF\xBB\xBF") == 0 ? text.substr(3) : text;
    const bool single_line = boost::algorithm::trim_copy(content).find('\n') == std::string::npos;
    std::istringstream stream(content);
    Rows candidate;
    std::vector<int> line_numbers;
    std::string record;
    char separator = 0;
    bool header = false;
    bool legacy = false;
    line = 0;
    int current_line = 0;
    const auto columns = csv_column_names();
    while (std::getline(stream, record)) {
        ++current_line;
        boost::algorithm::trim(record);
        if (record.empty()) continue;
        if (!separator) {
            // The documented preset format separates comma-separated pairs with ';', with or without
            // one after the last pair. Keep semicolon CSV (including decimal commas) as a separate
            // dialect: a line that is two numbers around one ';' is a row of it.
            Row trial;
            double first, second;
            const bool semicolon = record.find(';') != std::string::npos;
            legacy = semicolon && record.find(',') != std::string::npos &&
                !(split_csv_row(record, ';', trial) && read_number(trial.first, first) && read_number(trial.second, second));
            // Two pairs on the only line, such as "0,0;10,1", also read as one such row with decimal
            // commas. They are the two pairs unless that row is a curve by itself.
            if (single_line && trial.first.find(',') != std::string::npos && trial.second.find(',') != std::string::npos) {
                std::vector<double> x, y;
                int row;
                legacy = legacy || read_points({trial}, x, y, row) != nullptr;
            }
            separator = legacy || !semicolon ? ',' : ';';
        }
        line = current_line;
        std::vector<std::string> records;
        if (legacy) {
            std::istringstream pairs(record);
            std::string pair;
            while (std::getline(pairs, pair, ';'))
                if (!boost::algorithm::trim_copy(pair).empty()) records.push_back(std::move(pair));
        } else {
            records.push_back(record);
        }
        for (const auto& pair : records) {
            Row point;
            if (!split_csv_row(pair, separator, point)) return L("CSV must contain exactly two columns per line.");
            if (candidate.empty() && !header &&
                ((boost::algorithm::iequals(point.first, columns[0]) && boost::algorithm::iequals(point.second, columns[1])) ||
                 (boost::algorithm::iequals(point.first, "x") && boost::algorithm::iequals(point.second, "y")))) {
                header = true;
                continue;
            }
            if (candidate.size() >= maximum_point_count()) return L("The curve contains too many points.");
            candidate.push_back(std::move(point));
            line_numbers.push_back(current_line);
        }
    }
    line = 0;
    if (candidate.empty() && !header) return L("The CSV file contains no points.");
    if (const size_t points_read = candidate.size(); points_read > 0) {
        int row = -1;
        if (const char* error = complete_points(candidate, row)) {
            if (row >= 0) line = line_numbers[row];
            return error;
        }
        // An error in a point added in front names the first line read.
        const int first_line = line_numbers.front();
        line_numbers.insert(line_numbers.begin(), candidate.size() - points_read, first_line);
    }
    std::vector<double> x, y;
    int row = -1;
    if (const char* error = read_points(candidate, x, y, row)) {
        if (row >= 0) line = line_numbers[row];
        return error;
    }
    rows = std::move(candidate);
    return nullptr;
}

const char* CurveModel::write_csv(const Rows& rows, std::string& text, int& row) const
{
    std::vector<double> x, y;
    if (const char* error = read_points(rows, x, y, row)) return error;
    const auto columns = csv_column_names();
    std::string output = std::string(columns[0]) + "," + columns[1] + "\n";
    for (const auto& point : rows) {
        // Keep all entered digits, including values more precise than a double.
        std::string first = boost::algorithm::trim_copy(point.first);
        std::string second = boost::algorithm::trim_copy(point.second);
        std::replace(first.begin(), first.end(), ',', '.');
        std::replace(second.begin(), second.end(), ',', '.');
        output += first + "," + second + "\n";
    }
    text = std::move(output);
    return nullptr;
}

bool CurveModel::valid_view(const CurveView& view)
{
    return std::isfinite(view.min_x) && std::isfinite(view.max_x) &&
           std::isfinite(view.min_y) && std::isfinite(view.max_y) &&
           view.min_x < view.max_x && view.min_y < view.max_y &&
           std::isfinite(view.max_x - view.min_x) && std::isfinite(view.max_y - view.min_y);
}

const char* CurveModel::validate_view(const CurveView& view) const
{
    if (!valid_view(view)) return L("Enter finite bounds with minimum less than maximum.");
    const auto limits = view_limits();
    if (view.min_x < limits.bounds.min_x || view.max_x > limits.bounds.max_x ||
        view.min_y < limits.bounds.min_y || view.max_y > limits.bounds.max_y)
        return L("Visible range bounds are outside the allowed limits.");
    if (view.max_x < view.min_x + limits.minimum_span || view.max_y < view.min_y + limits.minimum_span)
        return L("The visible range is too small.");
    return nullptr;
}

const char* CurveModel::read_view(const std::array<std::string, 4>& bounds, CurveView& view) const
{
    double values[4];
    for (size_t i = 0; i < bounds.size(); ++i)
        if (!read_number(bounds[i], values[i]))
            return L("Enter finite bounds with minimum less than maximum.");
    const CurveView candidate = {values[0], values[1], values[2], values[3]};
    if (const char* error = validate_view(candidate)) return error;
    view = candidate;
    return nullptr;
}

CurveView CurveModel::panned_view(const CurveView& view, double x_offset, double y_offset) const
{
    if (validate_view(view) || !std::isfinite(x_offset) || !std::isfinite(y_offset)) return view;
    const auto limits = view_limits();
    const auto& bounds = limits.bounds;
    const double dx = std::clamp(x_offset, bounds.min_x - view.min_x, bounds.max_x - view.max_x);
    const double dy = std::clamp(y_offset, bounds.min_y - view.min_y, bounds.max_y - view.max_y);
    CurveView panned = {view.min_x + dx, view.max_x + dx, view.min_y + dy, view.max_y + dy};
    // Translation toward zero can expose roundoff in a minimum span accepted at larger coordinates.
    if (dx != 0.0) panned.max_x = std::max(panned.max_x, panned.min_x + limits.minimum_span);
    if (dy != 0.0) panned.max_y = std::max(panned.max_y, panned.min_y + limits.minimum_span);
    return validate_view(panned) ? view : panned;
}

CurveView CurveModel::zoomed_view(const CurveView& view, double factor, double anchor, bool vertical) const
{
    if (validate_view(view) || !std::isfinite(factor) || factor <= 0.0 ||
        !std::isfinite(anchor) || anchor < 0.0 || anchor > 1.0 || factor == 1.0) return view;
    const auto limits = view_limits();
    const double lower = vertical ? limits.bounds.min_y : limits.bounds.min_x;
    const double upper = vertical ? limits.bounds.max_y : limits.bounds.max_x;
    CurveView zoomed = view;
    double& minimum = vertical ? zoomed.min_y : zoomed.min_x;
    double& maximum = vertical ? zoomed.max_y : zoomed.max_x;
    const double span = maximum - minimum;
    const double new_span = std::clamp(span * factor, limits.minimum_span, upper - lower);
    if (new_span == span) return view;
    const double position = minimum + span * anchor;
    minimum = std::clamp(position - new_span * anchor, lower, upper - new_span);
    maximum = std::min(upper, minimum + new_span);
    return validate_view(zoomed) ? view : zoomed;
}

const char* CurveModel::read_points(const Rows& rows, std::vector<double>& x, std::vector<double>& y, int& row) const
{
    x.clear();
    y.clear();
    for (size_t i = 0; i < rows.size(); ++i) {
        double vx, vy;
        if (!read_number(rows[i].first, vx) || !read_number(rows[i].second, vy)) {
            row = int(i);
            return L("Enter a finite number in each cell.");
        }
        x.push_back(vx);
        y.push_back(vy);
    }
    return validate_points(x, y, row);
}

} // namespace Slic3r
