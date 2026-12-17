#include "TimelineMarks.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/Color.hpp"
#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Types.hpp"
#include "TickCode.hpp"

namespace Slic3r {
namespace GUI {

using namespace CustomGCode;

namespace {

// The layer slider's tolerance, that of the G-code writer's precision for heights.
constexpr double Z_EPSILON = 0.0011;

CanvasUi::Color decoded(const std::string& color)
{
    ColorRGB rgb;
    if (!decode_color(color, rgb))
        return CanvasUi::Color::from_bytes(144, 144, 144);
    return CanvasUi::Color(rgb.r(), rgb.g(), rgb.b());
}

} // namespace

TimelineMarks::TimelineMarks() { m_ticks.set_extruder_colors(&m_extruder_colors); }

void TimelineMarks::set_mode(Mode mode, int only_extruder, bool can_change_color, bool spiral_vase)
{
    m_mode = mode;
    if (!m_ticks.mode || (m_ticks.empty() && m_ticks.mode != m_mode))
        m_ticks.mode = m_mode;
    m_only_extruder = only_extruder;
    m_ticks.set_default_colors(m_mode == SingleExtruder);
    m_can_change_color = can_change_color;
    m_spiral_vase      = spiral_vase;
}

void TimelineMarks::set_gcodes(std::string pause, std::string templ)
{
    m_pause_gcode    = std::move(pause);
    m_template_gcode = std::move(templ);
}

void TimelineMarks::set(const Info& info, bool from_file)
{
    if (m_layers_z.empty()) {
        m_ticks.mode = m_mode;
        return;
    }
    m_ticks.ticks.clear();
    for (const Item& item : info.gcodes) {
        const auto it = std::lower_bound(m_layers_z.begin(), m_layers_z.end(), item.print_z - Z_EPSILON);
        if (it != m_layers_z.end())
            m_ticks.ticks.emplace(TickCode{int(it - m_layers_z.begin()), item.type, item.extruder, item.color, item.extra});
    }
    if (m_ticks.has_tick_with_code(ToolChange) && !can_change_color() && !from_file) {
        m_ticks.erase_all_ticks_with_code(ToolChange);
        m_change = Unknown;
    }
    if (m_last_spiral_vase.value_or(false) != m_spiral_vase) {
        m_last_spiral_vase = m_spiral_vase;
        if (!m_ticks.empty()) {
            m_ticks.ticks.clear();
            m_change = Unknown;
        }
    }
    if (!m_ticks.empty() && m_sequential) {
        m_ticks.ticks.clear();
        m_change = Unknown;
    }
    if (info.mode && !info.gcodes.empty())
        m_ticks.mode = info.mode;
}

Info TimelineMarks::info() const
{
    Info info;
    for (const TickCode& tick : m_ticks.ticks) {
        if (size_t(tick.tick) >= m_layers_z.size())
            break;
        info.gcodes.emplace_back(Item{m_layers_z[size_t(tick.tick)], tick.type, tick.extruder, tick.color, tick.extra});
    }
    info.mode = m_mode;
    return info;
}

std::optional<Type> TimelineMarks::take_change() { return std::exchange(m_change, std::nullopt); }

std::string TimelineMarks::tool_change_color(Iterator it) const
{
    const int extruder = it->extruder == 0 ? std::max(m_only_extruder, 1) : it->extruder;
    for (auto before = it; before != m_ticks.ticks.begin();) {
        --before;
        if (before->type == ColorChange && before->extruder == extruder)
            return before->color;
    }
    return extruder > 0 && size_t(extruder - 1) < m_extruder_colors.size() ? m_extruder_colors[size_t(extruder - 1)] : std::string();
}

CanvasUi::Color TimelineMarks::color(Iterator it) const
{
    if (it->type == Custom || it->type == Template)
        return CanvasUi::Color::from_bytes(178, 156, 232);
    if (it->type == PausePrint)
        return CanvasUi::Color::from_bytes(255, 111, 0);
    return decoded(it->type == ToolChange && m_mode != SingleExtruder ? tool_change_color(it) : it->color);
}

const std::string& TimelineMarks::gcode(Type type) const
{
    static const std::string none;
    return type == Template ? m_template_gcode : type == PausePrint ? m_pause_gcode : none;
}

bool TimelineMarks::can_add(Type type) const
{
    if (m_ticks.mode == m_mode || (type != ColorChange && type != ToolChange) || (m_ticks.mode == SingleExtruder && m_mode == MultiAsSingle) ||
        (m_ticks.mode == MultiExtruder && m_mode == MultiAsSingle))
        return true;
    if ((m_ticks.mode == SingleExtruder && m_mode == MultiExtruder) || (m_ticks.mode == MultiExtruder && m_mode == SingleExtruder))
        return std::none_of(m_ticks.ticks.begin(), m_ticks.ticks.end(), [](const TickCode& tick) { return tick.type == ColorChange; });
    return true;
}

void TimelineMarks::add(size_t layer, Type type, int extruder)
{
    if (!editable() || layer >= m_layers_z.size() || !can_add(type))
        return;
    const int  ext = extruder > 0 ? extruder : std::max(1, m_only_extruder);
    const auto it  = m_ticks.ticks.find(TickCode{int(layer)});
    if (it == m_ticks.ticks.end()) {
        if (!m_ticks.add_tick(int(layer), type, ext, m_layers_z[layer]))
            return;
    } else if (type == ToolChange || type == ColorChange) {
        if (!m_ticks.switch_code_for_tick(it, type, ext))
            return;
    } else
        return;
    m_change = type;
}

void TimelineMarks::set_custom(size_t layer, const std::string& code)
{
    if (!editable() || layer >= m_layers_z.size())
        return;
    const auto it = m_ticks.ticks.find(TickCode{int(layer)});
    if (it != m_ticks.ticks.end())
        m_ticks.ticks.erase(it);
    m_ticks.ticks.emplace(TickCode{int(layer), Custom, std::max(1, m_only_extruder), "", code});
    m_change = Custom;
}

void TimelineMarks::erase(size_t layer)
{
    const auto it = m_ticks.ticks.find(TickCode{int(layer)});
    if (!m_editable || it == m_ticks.ticks.end())
        return;
    const Type type = it->type;
    m_ticks.ticks.erase(it);
    m_change = type;
}

} // namespace GUI
} // namespace Slic3r
