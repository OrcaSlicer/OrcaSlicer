#include "GCodeViewer.hpp"
#include "PreviewPanels.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/include/Viewer.hpp"
#include "slic3r/GUI/GCodePanelText.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/PreviewOverlayLayout.hpp"
#include "slic3r/GUI/PreviewPanelSlots.hpp"
#include "slic3r/GUI/PreviewTimeline.hpp"
#include "slic3r/GUI/CanvasUi/Context.hpp"
#include "slic3r/GUI/CanvasUi/Theme.hpp"
#include "slic3r/GUI/CanvasUi/Types.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/PreviewPositionCard.hpp"
#include "slic3r/GUI/TimelineModel.hpp"
#include "slic3r/GUI/format.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Point.hpp"
#include "libvgcode/include/ColorRange.hpp"

namespace Slic3r {
namespace GUI {

// Defined in GCodeViewer.cpp, where the upstream position window names the moves and the line types with them.
std::string to_string(libvgcode::EMoveType type);
std::string to_string(libvgcode::EGCodeExtrusionRole role);


bool GCodeViewer::is_legend_shown() const { return m_legend_enabled && wxGetApp().show_legend(); }

bool GCodeViewer::is_summary_shown() const { return m_legend_enabled && wxGetApp().show_print_summary(); }

bool GCodeViewer::is_panel_shown(PreviewPanel panel) const
{
    switch (panel) {
    case PreviewPanel::Legend: return is_legend_shown();
    case PreviewPanel::Summary: return is_summary_shown();
    case PreviewPanel::GCode: return !m_no_render_path && wxGetApp().show_gcode_window();
    case PreviewPanel::Count: break;
    }
    return false;
}

void GCodeViewer::set_panel_slots(const PreviewPanelSlots& slots)
{
    m_panel_slots = slots;
    save_preview_panel_slots(*wxGetApp().app_config, slots);
}

// The first vertex of the line or, if the line moves nothing, of the next line that does; the vertex count past the last.
static size_t first_vertex_from_line(const libvgcode::Viewer& viewer, uint64_t line)
{
    size_t lo = 0;
    size_t hi = viewer.get_vertices_count();
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (viewer.get_vertex_at(mid).gcode_id < line)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

void GCodeViewer::bind_gcode_panel()
{
    m_panel_slots = load_preview_panel_slots(*wxGetApp().app_config);
    m_sequential_view.gcode_window.load_settings(*wxGetApp().app_config);
    m_sequential_view.gcode_window.save_settings = [](const GCodePanelSettings& settings) {
        save_gcode_panel_settings(*wxGetApp().app_config, settings);
    };
    m_sequential_view.gcode_window.collapse.save = [](bool collapsed) {
        save_preview_panel_collapsed(*wxGetApp().app_config, PreviewPanel::GCode, collapsed);
    };
    m_sequential_view.gcode_window.line_color = [this](uint64_t line) -> std::optional<CanvasUi::Color> {
        const size_t vertex = first_vertex_from_line(m_viewer, line);
        if (vertex == m_viewer.get_vertices_count())
            return std::nullopt;
        const libvgcode::PathVertex& v = m_viewer.get_vertex_at(vertex);
        if (v.gcode_id != line)
            return std::nullopt;
        const libvgcode::EOptionType option = libvgcode::move_type_to_option(v.type);
        if (!v.is_extrusion() && option == libvgcode::EOptionType::COUNT)
            return std::nullopt;
        const libvgcode::Color& c = v.is_extrusion() && !v.is_wipe() ? m_viewer.get_extrusion_role_color(v.role) : m_viewer.get_option_color(option);
        return CanvasUi::Color::from_bytes(c[0], c[1], c[2]);
    };
    m_sequential_view.gcode_window.go_to_line = [this](uint64_t line) {
        const size_t vertex = first_vertex_from_line(m_viewer, line);
        if (vertex == m_viewer.get_vertices_count())
            return;
        if (classic_sliders()) {
            const libvgcode::PathVertex& v = m_viewer.get_vertex_at(vertex);
            show_up_to_layer(v.layer_id);
            m_pending_gcode_id = v.gcode_id;
        } else
            m_timeline.jump_to_vertex(uint32_t(vertex));
        CanvasUi::Context::current()->request_frame();
    };
}

PreviewPanelPlacement GCodeViewer::panel_place(PreviewPanel panel, const PreviewOverlayLayout& layout) const
{
    PreviewPanelHeights heights{};
    PreviewPanelShown   shown{};
    for (size_t i = 0; i < PREVIEW_PANEL_COUNT; ++i) {
        heights[i] = m_panel_rects[i].height();
        shown[i]   = is_panel_shown(PreviewPanel(i));
    }
    PreviewPanelPlacement place = layout.place_panels(m_panel_slots, heights, shown)[size_t(panel)];
    // The G-code panel keeps clear of the move panel itself, as the move panel is drawn just before it.
    const CanvasUi::Rect& last = m_panel_rects[size_t(panel)];
    if (panel != PreviewPanel::GCode && last.width() > 0.f)
        place.bottom = std::max(place.top, layout.bottom_clear_of(m_sequential_view.marker.panel_rect(), last.left, last.right, place.bottom));
    return place;
}

void GCodeViewer::panel_drawn(PreviewPanel panel, const CanvasUi::Rect& rect)
{
    CanvasUi::Rect& last = m_panel_rects[size_t(panel)];
    // Placing the panels takes these heights, so a change lays them out again in the next frame.
    if (rect.height() != last.height())
        CanvasUi::Context::current()->request_frame();
    last = rect;
}

void GCodeViewer::render_all_plates_stats(const std::vector<const GCodeProcessorResult*>& gcode_result_list, bool show) const
{
    m_panels->render_all_plates_stats(gcode_result_list, show);
}

static std::string color_scheme_value(const libvgcode::PathVertex& vertex, libvgcode::EViewType view_type, const std::string& na)
{
    const bool is_extrusion = vertex.is_extrusion();
    switch (view_type) {
    case libvgcode::EViewType::FeatureType:
        return is_extrusion ? to_string(vertex.role) : vertex.type != libvgcode::EMoveType::Noop ? to_string(vertex.type) : na;
    case libvgcode::EViewType::Height: return _u8L("Height: ") + (is_extrusion ? format("%.2f", vertex.height) : na);
    case libvgcode::EViewType::Width: return _u8L("Width: ") + (is_extrusion ? format("%.2f", vertex.width) : na);
    case libvgcode::EViewType::VolumetricFlowRate: return _u8L("Flow: ") + (is_extrusion ? format("%.2f", vertex.volumetric_rate()) : na);
    case libvgcode::EViewType::FanSpeed: return _u8L("Fan: ") + format("%.0f", vertex.fan_speed);
    case libvgcode::EViewType::Temperature: return _u8L("Temperature: ") + format("%.0f", vertex.temperature);
    case libvgcode::EViewType::LayerTimeLinear:
    case libvgcode::EViewType::LayerTimeLogarithmic: return _u8L("Layer Time: ") + format("%.1f", vertex.layer_duration);
    case libvgcode::EViewType::Tool: return _u8L("Tool: ") + std::to_string(vertex.extruder_id + 1);
    case libvgcode::EViewType::ColorPrint: return _u8L("Color: ") + std::to_string(vertex.color_id + 1);
    case libvgcode::EViewType::Acceleration: return _u8L("Acceleration: ") + format("%.0f", vertex.acceleration);
    case libvgcode::EViewType::Jerk: return _u8L("Jerk: ") + format("%.1f", vertex.jerk);
    case libvgcode::EViewType::PressureAdvance: return _u8L("PA: ") + format("%.4f", vertex.pressure_advance);
    default: return {};
    }
}

// ORCA: Length and duration of the move ending at the vertex, or a length of -1 for a move that
// does not travel. Arc moves (G2/G3) are discretized into several vertices sharing the same gcode
// line id, so the whole run is accumulated to report the arc instead of a single chord.
static std::pair<float, float> move_length_and_duration(const libvgcode::Viewer& viewer, const libvgcode::PathVertex& vertex, size_t vertex_id)
{
    const size_t time_mode = static_cast<size_t>(viewer.get_time_mode());
    if (vertex_id == 0 || !(vertex.is_extrusion() || vertex.is_travel() || vertex.is_wipe()))
        return {-1.f, vertex.times[time_mode]};

    const size_t vertices_count = viewer.get_vertices_count();
    size_t       first_id       = vertex_id;
    while (first_id > 0 && viewer.get_vertex_at(first_id - 1).gcode_id == vertex.gcode_id)
        --first_id;
    size_t last_id = vertex_id;
    while (last_id + 1 < vertices_count && viewer.get_vertex_at(last_id + 1).gcode_id == vertex.gcode_id)
        ++last_id;
    float length   = 0.f;
    float duration = 0.f;
    for (size_t i = std::max<size_t>(first_id, 1); i <= last_id; ++i) {
        const libvgcode::PathVertex& v = viewer.get_vertex_at(i);
        length += (libvgcode::convert(v.position) - libvgcode::convert(viewer.get_vertex_at(i - 1).position)).norm();
        duration += v.times[time_mode];
    }
    return {length, duration};
}

namespace {

struct MoveDetailRow
{
    std::string label;
    std::string value;
    std::string widest;
};

struct MoveDetailGroup
{
    std::string                title;
    std::vector<MoveDetailRow> rows;
};

} // namespace

static std::vector<MoveDetailGroup> move_detail_groups(const libvgcode::PathVertex& vertex, float length, const std::string& na)
{
    const bool        is_extrusion = vertex.is_extrusion();
    const std::string mm           = _u8L("mm");
    const std::string mm_s         = _u8L("mm/s");
    auto value_or_na = [&na](bool defined, const std::string& value) { return defined ? value : na; };
    return {
        {_u8L_CONTEXT("Line", "Move details"),
         {{_u8L("Type"), to_string(vertex.type), ""},
          // TRN Width × height of the extrusion line.
          {_u8L("W × H"), value_or_na(is_extrusion, format("%.3f × %.3f %s", vertex.width, vertex.height, mm)), "9.999 × 9.999 " + mm},
          {_u8L("Length"), value_or_na(length >= 0.f, format("%.3f %s", length, mm)), "9999.999 " + mm}}},
        {_u8L_CONTEXT("Motion", "Move details"),
         {{_u8L("Speed"), format("%.1f %s", vertex.feedrate, mm_s), "9999.9 " + mm_s},
          {_u8L("Acceleration"), format("%.0f %s", vertex.acceleration, _u8L("mm/s²")), "99999 " + _u8L("mm/s²")},
          {_u8L("Jerk"), format("%.1f %s", vertex.jerk, mm_s), "999.9 " + mm_s}}},
        {_u8L_CONTEXT("Extrusion", "Move details"),
         {{_u8L("Flow rate"), value_or_na(is_extrusion, format("%.3f %s", vertex.volumetric_rate(), _u8L("mm³/s"))), "999.999 " + _u8L("mm³/s")},
          {_u8L("Pressure Advance"), format("%.4f", vertex.pressure_advance), "9.9999"}}},
        {_u8L_CONTEXT("Thermal", "Move details"),
         {{_u8L("Temperature"), format("%.0f %s", vertex.temperature, _u8L("\u2103" /* °C */)), "999 " + _u8L("\u2103" /* °C */)},
          {_u8L("Fan speed"), format("%.0f %%", vertex.fan_speed), "100 %"}}},
    };
}

void GCodeViewer::SequentialView::Marker::render_position_card(const libvgcode::Viewer* viewer, const PreviewOverlayLayout& layout,
                                                                  const libvgcode::EViewType& view_type)
{
    m_panel_rect = CanvasUi::Rect();
    if (viewer == nullptr)
        return;

    const std::string NA_TXT = _u8L("N/A");
    const std::string mm_s   = _u8L("mm/s");

    libvgcode::PathVertex vertex    = viewer->get_current_vertex();
    size_t                vertex_id = viewer->get_current_vertex_id();
    // Seam moves may contain non-deterministic vertex data, so use the
    // last visible non-seam vertex instead (except in FeatureType view)
    if (view_type != libvgcode::EViewType::FeatureType && vertex.type == libvgcode::EMoveType::Seam) {
        const libvgcode::Interval& visible_range = viewer->get_view_visible_range();
        if (visible_range[1] > 0) {
            vertex_id = static_cast<size_t>(visible_range[1]) - 1;
            vertex    = viewer->get_vertex_at(vertex_id);
        }
    }

    const CanvasUi::Theme& theme = CanvasUi::Context::current()->theme();
    const auto readable = [&theme](const ColorRGBA& color) {
        CanvasUi::Color c(color.r(), color.g(), color.b());
        for (int step = 1; step <= 10 && CanvasUi::contrast_ratio(c, theme.card) < 4.5f; ++step)
            c = CanvasUi::blend_over(CanvasUi::faded(theme.foreground, 0.1f * float(step)), CanvasUi::Color(color.r(), color.g(), color.b()));
        return c;
    };
    const auto to_color = [](const ColorRGBA& color) { return CanvasUi::Color(color.r(), color.g(), color.b()); };

    PositionCardModel model;
    const Vec3d      plate_origin = wxGetApp().plater()->get_partplate_list().get_curr_plate()->get_origin();
    libvgcode::AABox extent       = m_toolpaths_extent;
    for (libvgcode::Vec3& corner : extent) {
        corner[0] -= static_cast<float>(plate_origin.x());
        corner[1] -= static_cast<float>(plate_origin.y());
    }
    const float extent_max = std::max({std::abs(extent[0][0]), std::abs(extent[1][0]), std::abs(extent[0][1]), std::abs(extent[1][1]),
                                       std::abs(extent[0][2]), std::abs(extent[1][2])});
    const char* precision  = m_high_precision_gcode ? (extent_max > 9999 ? "%.2f" : extent_max > 999 ? "%.3f" : "%.4f")
                                                    : (extent_max > 9999 ? "%.1f" : extent_max > 999 ? "%.2f" : "%.3f");
    auto pos = vertex.position;
    pos[0] -= static_cast<float>(plate_origin.x());
    pos[1] -= static_cast<float>(plate_origin.y());
    const std::array<ColorRGBA, 3> axes = {ColorRGBA::X(), ColorRGBA::Y(), ColorRGBA::Z()};
    for (size_t i = 0; i < 3; ++i) {
        const std::string low  = format(precision, extent[0][i]);
        const std::string high = format(precision, extent[1][i]);
        model.position[i]      = {format(precision, pos[i]), low.size() > high.size() ? low : high};
        model.axis_colors[i]   = readable(axes[i]);
    }
    const float max_speed = viewer->get_color_range(libvgcode::EViewType::Speed).get_range()[1];
    model.speed = {format("%.0f %s", vertex.feedrate, mm_s), format("%.0f %s", max_speed > 0.f && max_speed < 1e6f ? max_speed : vertex.feedrate, mm_s)};
    if (viewer->get_used_extruders_count() > 1) {
        const libvgcode::PaletteWithAlpha& tools = viewer->get_tool_colors();
        model.filament_color = to_color(vertex.extruder_id < tools.size() ? libvgcode::convert(tools[vertex.extruder_id]) : ColorRGBA::GRAY());
        std::string widest;
        for (const uint8_t id : viewer->get_used_extruders_ids())
            if (std::to_string(id + 1).size() > widest.size())
                widest = std::to_string(id + 1);
        model.filament = {std::to_string(vertex.extruder_id + 1), widest};
    }
    if (view_type == libvgcode::EViewType::FeatureType && vertex.type != libvgcode::EMoveType::Noop)
        model.swatch = to_color(libvgcode::convert(viewer->get_vertex_color(vertex)));
    model.detail.text = color_scheme_value(vertex, view_type, NA_TXT);
    if (view_type == libvgcode::EViewType::FeatureType)
        for (size_t r = 0; r < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++r) {
            const std::string role = to_string(libvgcode::EGCodeExtrusionRole(r));
            if (role.size() > model.detail.widest.size())
                model.detail.widest = role;
        }

    if (m_card.unfolded()) {
        const auto [length, duration] = move_length_and_duration(*viewer, vertex, vertex_id);
        for (const MoveDetailGroup& group : move_detail_groups(vertex, length, NA_TXT)) {
            PositionCardGroup card_group{group.title, {}};
            for (const MoveDetailRow& row : group.rows)
                card_group.rows.push_back({row.label, {row.value, row.widest}});
            model.groups.push_back(std::move(card_group));
        }
        // TRN Title of the speed chart of a move: its length in millimeters and its duration in seconds.
        model.profile_title     = format(_u8L("Actual speed profile · %1% mm · %2% s"), format("%.3f", std::max(length, 0.f)), format("%.3f", duration));
        model.profile_available = vertex.is_extrusion() || vertex.is_travel() || vertex.is_wipe();
    }
    m_panel_rect = m_card.render(model, layout);
}


void GCodeViewer::update_timeline()
{
    if (classic_sliders()) {
        m_timeline.set_moves({});
        return;
    }
    const size_t                 mode = static_cast<size_t>(m_viewer.get_time_mode());
    const size_t                 count = m_viewer.get_vertices_count();
    constexpr uint8_t            NOT_A_LINE_TYPE = 0xFF;
    TimelineMoves                moves;
    uint32_t                     layer = 0;
    for (size_t i = 0; i < count; ++i) {
        const libvgcode::PathVertex& v = m_viewer.get_vertex_at(i);
        const bool same_line = i > 0 && !moves.durations.empty() && v.gcode_id == m_viewer.get_vertex_at(i - 1).gcode_id &&
                               v.layer_id == m_viewer.get_vertex_at(i - 1).layer_id;
        if (same_line) {
            moves.durations.back() += v.times[mode];
            moves.last_vertices.back() = uint32_t(i);
            continue;
        }
        if (moves.durations.empty() || v.layer_id > layer) {
            layer = moves.durations.empty() ? 0 : v.layer_id;
            // A layer without a move of its own, if the viewer had one, starts where the next one does.
            while (moves.layer_first_moves.size() <= layer) {
                moves.layer_first_moves.push_back(moves.durations.size());
                moves.layer_z.push_back(m_viewer.get_layer_z(moves.layer_first_moves.size() - 1));
            }
        }
        moves.durations.push_back(v.times[mode]);
        moves.last_vertices.push_back(uint32_t(i));
        moves.roles.push_back(v.is_extrusion() && !v.is_wipe() ? uint8_t(v.role) : NOT_A_LINE_TYPE);
        moves.filaments.push_back(v.extruder_id);
    }
    std::vector<CanvasUi::Color> colors;
    for (size_t r = 0; r < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++r) {
        const libvgcode::Color& c = m_viewer.get_extrusion_role_color(libvgcode::EGCodeExtrusionRole(r));
        colors.push_back(CanvasUi::Color::from_bytes(c[0], c[1], c[2]));
    }
    std::vector<std::string> names;
    for (size_t r = 0; r < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++r)
        names.push_back(_u8L(ExtrusionEntity::role_to_string(libvgcode::convert(libvgcode::EGCodeExtrusionRole(r)))));
    m_timeline.set_role_colors(std::move(colors));
    m_timeline.set_role_names(std::move(names));
    m_timeline.set_filaments(m_panels->timeline_filaments());
    m_timeline.set_moves(std::move(moves));
}

} // namespace GUI
} // namespace Slic3r
