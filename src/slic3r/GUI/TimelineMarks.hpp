#pragma once

#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Types.hpp"
#include "TickCode.hpp"

namespace Slic3r {
namespace GUI {

// The marks of the layers on the preview timeline, under the rules of the layer slider: what a print lets the user add,
// and the marks a print drops when it is loaded.
class TimelineMarks
{
public:
    using Marks    = std::set<TickCode>;
    using Iterator = Marks::const_iterator;

    TimelineMarks();
    TimelineMarks(const TimelineMarks&)            = delete;
    TimelineMarks& operator=(const TimelineMarks&) = delete;

    void set_layers_z(std::vector<double> zs) { m_layers_z = std::move(zs); }
    void set_extruder_colors(std::vector<std::string> colors) { m_extruder_colors = std::move(colors); }
    void set_mode(CustomGCode::Mode mode, int only_extruder, bool can_change_color, bool spiral_vase);
    void set_sequential(bool sequential) { m_sequential = sequential; }
    // A G-code file without a project: the marks are shown, not changed.
    void set_editable(bool editable) { m_editable = editable; }
    void set_gcodes(std::string pause, std::string templ);
    // Tool changes are dropped when the filament cannot change, unless the marks come from a file.
    void set(const CustomGCode::Info& info, bool from_file);
    CustomGCode::Info info() const;
    std::optional<CustomGCode::Type> take_change();

    const Marks& all() const { return m_ticks.ticks; }
    Iterator     at(size_t layer) const { return m_ticks.ticks.find(TickCode{int(layer)}); }
    bool         has(Iterator it) const { return it != m_ticks.ticks.end(); }
    double       layer_z(size_t layer) const { return layer < m_layers_z.size() ? m_layers_z[layer] : 0.0; }
    size_t       layers_count() const { return m_layers_z.size(); }

    bool editable() const { return m_editable && !m_sequential; }
    bool sequential() const { return m_sequential; }
    bool can_change_color() const { return m_can_change_color && !m_spiral_vase && !m_sequential; }
    bool can_add(CustomGCode::Type type) const;
    const std::vector<std::string>& extruder_colors() const { return m_extruder_colors; }
    CanvasUi::Color                 color(Iterator it) const;
    const std::string&              gcode(CustomGCode::Type type) const;
    bool                            template_available() const { return !m_template_gcode.empty(); }

    void add(size_t layer, CustomGCode::Type type, int extruder = -1);
    void set_custom(size_t layer, const std::string& code);
    void erase(size_t layer);

private:
    std::string tool_change_color(Iterator it) const;

    TickCodeInfo             m_ticks;
    std::vector<double>      m_layers_z;
    std::vector<std::string> m_extruder_colors;
    CustomGCode::Mode        m_mode{CustomGCode::SingleExtruder};
    int                      m_only_extruder{-1};
    bool                     m_can_change_color{true};
    bool                     m_spiral_vase{false};
    std::optional<bool>      m_last_spiral_vase;
    bool                     m_sequential{false};
    bool                     m_editable{true};
    std::string              m_pause_gcode;
    std::string              m_template_gcode;
    std::optional<CustomGCode::Type> m_change;
};

} // namespace GUI
} // namespace Slic3r
