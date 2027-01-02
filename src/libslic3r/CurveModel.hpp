#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

struct CurveView {
    double min_x = 0.0;
    double max_x = 1.0;
    double min_y = 0.0;
    double max_y = 1.0;
};

struct CurveViewLimits {
    CurveView bounds;
    double x_step = 1.0;
    double y_step = 0.01;
    double minimum_span = 0.001;
};

// Numeric curve rules and editable text, independent of wxWidgets. Dialogs own
// presentation; models supply interpolation, defaults and editing constraints.
class CurveModel
{
public:
    using Row = std::pair<std::string, std::string>;
    using Rows = std::vector<Row>;
    using Interpolator = std::function<double(double)>;

    explicit CurveModel(std::vector<std::string> parameters = {});
    virtual ~CurveModel() = default;

    Rows rows() const { return decode_rows(m_parameters); }
    void accept_rows(const Rows& rows);
    // Models with editable state outside the rows, such as a unit, also count its changes.
    virtual bool is_modified() const { return m_parameters != m_initial_parameters; }
    const std::vector<std::string>& parameters() const { return m_parameters; }
    const std::string& serialized_parameters() const { return m_serialized_parameters; }

    // Preserve unchanged config rows verbatim; normalize only edited numeric cells.
    // A row holds the first two comma-separated fields of its entry, so a decimal comma is never
    // read from a saved entry: only a typed or imported cell can hold one, and it is saved as a point.
    static Rows decode_rows(const std::vector<std::string>& parameters);
    static std::vector<std::string> encode_rows(const Rows& rows, const std::vector<std::string>& initial_parameters);
    // Legacy GUI value format. ConfigOptionStrings handles serialization to files.
    static std::string serialize_parameters(const std::vector<std::string>& parameters);
    static bool read_number(std::string text, double& value);
    static std::string format_number(double value);
    // Models may round generated/dragged coordinates without altering saved or typed rows.
    virtual std::string format_point_number(double value) const { return format_number(value); }
    static bool valid_view(const CurveView& view);

    // A null message means success; row identifies the offending point, or -1.
    const char* read_points(const Rows& rows, std::vector<double>& x, std::vector<double>& y, int& row) const;
    // Limit newly added/imported points without invalidating larger saved models.
    virtual size_t maximum_point_count() const = 0;
    // Insert in the requested interval, or the nearest one with room for a valid point.
    // Beside a lone point, add the seed end it lacks: the last seed row to its right when the model
    // accepts that pair, otherwise the first seed row to its left. On success row is the new point's index.
    // Leave rows and the requested position unchanged at the limit, for an empty or invalid table,
    // or when no valid point fits.
    bool insert_point(Rows& rows, int& row) const;
    // Move a point within drag_bounds(), rounding each moved coordinate with format_point_number().
    // A coordinate proposed at its current value keeps its value and text, even outside the bounds,
    // so dragging along one axis never rewrites the other. On success update x, y and point;
    // otherwise leave them unchanged.
    bool move_point(int row, double proposed_x, double proposed_y, const CurveView& view,
                    std::vector<double>& x, std::vector<double>& y, Row& point) const;
    // The history of the rows an editor shows, with the mode they are in. The editor records them when it opens and
    // after every edit: rows that differ from the last recorded ones by more than spaces or a decimal comma add a
    // step, and drop the steps undone before. The history keeps the last maximum_steps steps.
    static constexpr size_t maximum_steps = 100;
    void record_rows(const Rows& rows);
    // Gives the rows before the last step, or after the last one undone, and takes the mode they are in. Fails,
    // changing nothing, without such a step.
    bool undo_rows(Rows& rows);
    bool redo_rows(Rows& rows);
    // State of the model that an edit changes along with the rows, such as the unit of their numbers.
    virtual int rows_mode() const { return 0; }
    // CSV uses stable column identifiers and locale-independent export. Failed reads/writes
    // leave the output untouched; line is a physical CSV line, row is a table row (zero-based).
    // read_csv() also takes the saved text of comma-separated pairs with ';' between them.
    const char* read_csv(const std::string& text, Rows& rows, int& line) const;
    const char* write_csv(const Rows& rows, std::string& text, int& row) const;
    virtual std::array<const char*, 2> csv_column_names() const { return {"x", "y"}; }
    const char* read_view(const std::array<std::string, 4>& bounds, CurveView& view) const;
    // Translate the viewport as a whole, stopping at its limits without changing scale.
    CurveView panned_view(const CurveView& view, double x_offset, double y_offset) const;
    // Scale one axis around an anchor expressed as a fraction of its visible interval.
    CurveView zoomed_view(const CurveView& view, double factor, double anchor, bool vertical) const;
    virtual const char* validate_points(const std::vector<double>& x, const std::vector<double>& y, int& row) const = 0;
    // Shared by previews and numeric consumers. Override the default PCHIP
    // factory when a feature uses a different interpolation algorithm.
    virtual Interpolator make_interpolator(const std::vector<double>& x, const std::vector<double>& y) const;
    virtual CurveView fitted_view(const std::vector<double>& x, const std::vector<double>& y) const = 0;
    virtual CurveViewLimits view_limits() const = 0;
    // Keep newly edited points reachable without shrinking an existing viewport.
    // Return true when the limits change so the editor can update its controls.
    virtual bool expand_view_limits(const std::vector<double>&) { return false; }
    virtual const char* x_view_limit_message() const { return nullptr; }
    // Equal bounds lock an axis. Inverted bounds mean that axis cannot move in this viewport.
    virtual CurveView drag_bounds(int row, const std::vector<double>& x, const std::vector<double>& y,
                                  const CurveView& view) const = 0;
    virtual Rows default_rows() const = 0;
    virtual Rows seed_rows() const = 0;
    virtual const char* empty_message() const { return nullptr; }
    virtual const char* validate_view(const CurveView& view) const;

protected:
    // Completes the points read_csv() read, at least one, before it validates them. A model may rewrite their texts
    // and add points in front, or refuse them with an error at a row.
    virtual const char* complete_points(Rows&, int& /*row*/) const { return nullptr; }
    // Takes the mode of rows of the history, as rows_mode() gave it, without converting anything.
    virtual void set_rows_mode(int) {}

private:
    bool insert_beside_point(Rows& rows, int& row) const;

    struct Step
    {
        Rows rows;
        int  mode = 0;
    };
    // The rows and the mode of a step become the current ones.
    void take_step(size_t step, Rows& rows);

    std::vector<std::string> m_initial_parameters;
    std::vector<std::string> m_parameters;
    std::string m_serialized_parameters;
    // The recorded rows, oldest first; those after m_step are undone.
    std::vector<Step> m_steps;
    size_t m_step = 0;
};

} // namespace Slic3r
