#include "libslic3r/libslic3r.h"
#include "GCodeViewer.hpp"
#include "SOFIT/SOFIT.hpp"

#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/IMEXHelpers.hpp"
#include "libslic3r/IMEXZones.hpp"
//BBS: add convex hull logic for toolpath check

#include "GUI_App.hpp"
#include "GUI_Colors.hpp"
#include "Shortcuts.hpp"
#include "Plater.hpp"
#include "Camera.hpp"
#include "I18N.hpp"
#include "format.hpp"
#include "GUI.hpp"
#include "GUI_Utils.hpp"
#include "GLCanvas3D.hpp"
#include "FilamentGroupPopup.hpp"
#include "GLToolbar.hpp"
#include "libslic3r/BeltTransform.hpp"
#include "MsgDialog.hpp"
#include <boost/container_hash/hash.hpp>
#include "slic3r/GUI/MeshUtils.hpp"
#include <initializer_list>
#include <algorithm>
#include <set>
#include <string>
#include "libvgcode/include/Types.hpp"
#include <vector>
#include <utility>
#include <cstdio>
#include "libslic3r/Technologies.hpp"
#include <imgui.h>
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/OpenGLManager.hpp"
#include "slic3r/GUI/Gizmos/GLGizmoUtils.hpp"
#include "libslic3r/Point.hpp"
#include <math.h>
#include "libvgcode/include/Viewer.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include <cstddef>
#include <cstring>
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"
#include <cassert>
#include <cstdint>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/constants.hpp>
#include "slic3r/GUI/IMSlider.hpp"
#include "slic3r/GUI/TickCode.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include <exception>
#include <iterator>
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libvgcode/include/GCodeInputData.hpp"
#include "libvgcode/include/ColorRange.hpp"
#include <cfloat>
#include <initializer_list>
#include <optional>
#include "libslic3r_version.h"
#include <wx/busycursor.h>
#include "libslic3r/Slicing.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "libslic3r/Color.hpp"
#include <map>
#include <wx/event.h>
#include <wx/string.h>
#include <wx/slider.h>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Exception.hpp"
#include "slic3r/GUI/Event.hpp"
#include <string_view>
#include <functional>
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/ExtrusionEntity.hpp"

#define IMGUI_DEFINE_MATH_OPERATORS

#include <imgui/imgui_internal.h>

#include <glad/gl.h>
#include <boost/functional/hash.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/fstream.hpp>
#include <wx/progdlg.h>
#include <wx/numformatter.h>
#include <wx/utils.h>

#include <array>
#include <algorithm>
#include <limits>
#include <sstream>
#include <cmath>
#include <chrono>
#include <Eigen/Geometry>
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/ObjectID.hpp"
#include "slic3r/GUI/Gizmos/GizmoObjectManipulation.hpp"
#include "slic3r/GUI/PartPlate.hpp"

using namespace std::string_view_literals;

namespace Slic3r { class PrintBase; }


namespace Slic3r {
namespace GUI {

//BBS translation of EViewType
//const std::string EViewType_Map[(int) GCodeViewer::EViewType::Count] = {
//        _u8L("Line Type"),
//        _u8L("Layer Height"),
//        _u8L("Line Width"),
//        _u8L("Speed"),
//        _u8L("Fan Speed"),
//        _u8L("Temperature"),
//        _u8L("Flow"),
//        _u8L("Tool"),
//        _u8L("Filament")
//    };

// ORCA: a translucent filament swatch goes over the checkerboard of the sidebar's clear swatch
static void add_swatch(ImDrawList* draw_list, const ImVec2& min, const ImVec2& max, const ColorRGBA& color)
{
    if (color.is_transparent()) {
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                draw_list->AddRectFilled(ImLerp(min, max, ImVec2(0.25f * i, 0.25f * j)), ImLerp(min, max, ImVec2(0.25f * (i + 1), 0.25f * (j + 1))),
                                         (i + j) % 2 == 0 ? IM_COL32_WHITE : IM_COL32(217, 217, 217, 255));
    }
    draw_list->AddRectFilled(min, max, ImGuiWrapper::to_ImU32(color));
}

// The English name of a view type, marked for translation; empty for a type the preview does not offer.
static const char* view_type_msgid(libvgcode::EViewType view_type)
{
    if (view_type == libvgcode::EViewType::Summary)
        return L("Summary");
    else if (view_type == libvgcode::EViewType::FeatureType)
        return L("Line Type");
    else if (view_type == libvgcode::EViewType::Height)
        return L("Layer Height");
    else if (view_type == libvgcode::EViewType::Width)
        return L("Line Width");
    // Orca: Keep one menu entry; the legend option selects its units and color scale.
    else if (view_type == libvgcode::EViewType::Overhang)
        return L("Overhang");
    else if (view_type == libvgcode::EViewType::Speed)
        return L("Speed");
    else if (view_type == libvgcode::EViewType::ActualSpeed)
        return L("Actual Speed");
    else if (view_type == libvgcode::EViewType::Acceleration)
        return L("Acceleration");
    else if (view_type == libvgcode::EViewType::Jerk)
        return L("Jerk");
    else if (view_type == libvgcode::EViewType::FanSpeed)
        return L("Fan Speed");
    else if (view_type == libvgcode::EViewType::Temperature)
        return L("Temperature");
    else if (view_type == libvgcode::EViewType::VolumetricFlowRate)
        return L("Flow");
    else if (view_type == libvgcode::EViewType::ActualVolumetricFlowRate)
        return L("Actual Flow");
    else if (view_type == libvgcode::EViewType::Tool)
        return L("Tool");
    else if (view_type == libvgcode::EViewType::ColorPrint)
        return L("Filament");
    else if (view_type == libvgcode::EViewType::LayerTimeLinear)
        return L("Layer Time");
    else if (view_type == libvgcode::EViewType::LayerTimeLogarithmic)
        return L("Layer Time (log)");
// ORCA: Add Pressure Advance visualization support
    else if (view_type == libvgcode::EViewType::PressureAdvance)
        return L("Pressure Advance");
    return "";
}

static std::string get_view_type_string(libvgcode::EViewType view_type)
{
    const char* msgid = view_type_msgid(view_type);
    return *msgid == '\0' ? std::string() : _u8L(msgid);
}

// ORCA: Stable, locale independent names used to persist a view type in the application config.
// Keep these in sync with the entries of libvgcode::EViewType exposed in the preview combo box.
static const std::vector<std::pair<std::string, libvgcode::EViewType>>& view_type_config_map()
{
    static const std::vector<std::pair<std::string, libvgcode::EViewType>> map = {
        { "summary",                      libvgcode::EViewType::Summary },
        { "feature_type",                 libvgcode::EViewType::FeatureType },
        { "color_print",                  libvgcode::EViewType::ColorPrint },
        { "speed",                        libvgcode::EViewType::Speed },
        { "actual_speed",                 libvgcode::EViewType::ActualSpeed },
        { "acceleration",                 libvgcode::EViewType::Acceleration },
        { "jerk",                         libvgcode::EViewType::Jerk },
        { "height",                       libvgcode::EViewType::Height },
        { "width",                        libvgcode::EViewType::Width },
        { "overhang",                     libvgcode::EViewType::Overhang },
        { "volumetric_flow_rate",         libvgcode::EViewType::VolumetricFlowRate },
        { "actual_volumetric_flow_rate",  libvgcode::EViewType::ActualVolumetricFlowRate },
        { "layer_time_linear",            libvgcode::EViewType::LayerTimeLinear },
        { "layer_time_logarithmic",       libvgcode::EViewType::LayerTimeLogarithmic },
        { "fan_speed",                    libvgcode::EViewType::FanSpeed },
        { "temperature",                  libvgcode::EViewType::Temperature },
        { "pressure_advance",             libvgcode::EViewType::PressureAdvance },
    };
    return map;
}

// ORCA: the view type showing the value a calibration varies, when the preview has one.
static std::optional<libvgcode::EViewType> calibration_view_type(CalibMode mode)
{
    switch (mode) {
    case CalibMode::Calib_PA_Line:
    case CalibMode::Calib_PA_Pattern:
    case CalibMode::Calib_PA_Tower:        return libvgcode::EViewType::PressureAdvance;
    case CalibMode::Calib_Temp_Tower:      return libvgcode::EViewType::Temperature;
    case CalibMode::Calib_Flow_Rate:
    case CalibMode::Calib_Vol_speed_Tower: return libvgcode::EViewType::VolumetricFlowRate;
    case CalibMode::Calib_VFA_Tower:       return libvgcode::EViewType::Speed;
    case CalibMode::Calib_Cornering:       return libvgcode::EViewType::Jerk;
    default:                               return std::nullopt;
    }
}

// Find an index of a value in a sorted vector, which is in <z-eps, z+eps>.
// Returns -1 if there is no such member.
static int find_close_layer_idx(const std::vector<double> &zs, double &z, double eps)
{
    if (zs.empty()) return -1;
    auto it_h = std::lower_bound(zs.begin(), zs.end(), z);
    if (it_h == zs.end()) {
        auto it_l = it_h;
        --it_l;
        if (z - *it_l < eps) return int(zs.size() - 1);
    } else if (it_h == zs.begin()) {
        if (*it_h - z < eps) return 0;
    } else {
        auto it_l = it_h;
        --it_l;
        double dist_l = z - *it_l;
        double dist_h = *it_h - z;
        if (std::min(dist_l, dist_h) < eps) { return (dist_l < dist_h) ? int(it_l - zs.begin()) : int(it_h - zs.begin()); }
    }
    return -1;
}

static std::string format_compact_weight(double value_in_grams, bool imperial_units)
{
    char buffer[64];
    double scaled_value;
    const char* unit;

    if (imperial_units) {
        scaled_value = value_in_grams / GizmoObjectManipulation::oz_to_g;
        unit = L_CONTEXT("oz", "ounce");
    }
    else {
        const double abs_value = value_in_grams < 0.0 ? -value_in_grams : value_in_grams;
        scaled_value = value_in_grams;

        if (abs_value >= 1000000.0) {
            scaled_value /= 1000000.0;
            unit = L_CONTEXT("t", "tonne");	// tonnes, CIS languages need translation
        } else if (abs_value >= 1000.0) {
            scaled_value /= 1000.0;
            unit = L_CONTEXT("kg", "kilogram");	// kilograms, CIS languages need translation
        } else {
            unit = L_CONTEXT("g", "gram");	// grams, CIS languages need translation
        }
    }

    ::sprintf(buffer, "%.2f%s", scaled_value, unit);
    return buffer;
}

#if ENABLE_ACTUAL_SPEED_DEBUG
int GCodeViewer::SequentialView::ActualSpeedImguiWidget::plot(const char* label, const std::array<float, 2>& frame_size)
{
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->SkipItems)
        return -1;

    const ImGuiStyle& style = ImGui::GetStyle();
    const ImGuiIO& io = ImGui::GetIO();
    const ImGuiID id = window->GetID(label);

    const ImVec2 label_size = ImGui::CalcTextSize(label, nullptr, true);
    ImVec2 internal_frame_size(frame_size[0], frame_size[1]);
    internal_frame_size = ImGui::CalcItemSize(internal_frame_size, ImGui::CalcItemWidth(), label_size.y + style.FramePadding.y * 2.0f);

    const ImRect frame_bb(window->DC.CursorPos, window->DC.CursorPos + internal_frame_size);
    const ImRect inner_bb(frame_bb.Min + style.FramePadding, frame_bb.Max - style.FramePadding);
    const ImRect total_bb(frame_bb.Min, frame_bb.Max + ImVec2(label_size.x > 0.0f ? style.ItemInnerSpacing.x + label_size.x : 0.0f, 0));
    ImGui::ItemSize(total_bb, style.FramePadding.y);
    if (!ImGui::ItemAdd(total_bb, 0, &frame_bb))
        return -1;

    const bool hovered = ImGui::ItemHoverable(frame_bb, id);

    ImGui::RenderFrame(frame_bb.Min, frame_bb.Max, ImGui::GetColorU32(ImGuiCol_FrameBg), true, style.FrameRounding);

    static const int values_count_min = 2;
    const int values_count = static_cast<int>(data.size());
    int idx_hovered = -1;

    const ImVec2 offset(10.0f, 0.0f);

    const float size_y = y_range.second - y_range.first;
    const float size_x = data.back().pos - data.front().pos;
    if (size_x > 0.0f && values_count >= values_count_min) {
        const float inv_scale_y = (size_y == 0.0f) ? 0.0f : 1.0f / size_y;
        const float inv_scale_x = 1.0f / size_x;
        const float x0 = data.front().pos;
        const float y0 = y_range.first;

        const ImU32 grid_main_color = ImGui::GetColorU32(ImVec4(0.5f, 0.5f, 0.5f, 0.5f));
        const ImU32 grid_secondary_color = ImGui::GetColorU32(ImVec4(0.0f, 150.f / 255.0f, 136.0f / 255.f, 0.5f)); // ORCA color with opacity

        // horizontal levels
        for (const auto& [level, color] : levels) {
            const float y = 1.0f - ImSaturate((level - y_range.first) * inv_scale_y);
            window->DrawList->AddLine(ImLerp(inner_bb.Min, ImVec2(inner_bb.Min.x + offset.x, inner_bb.Max.y), ImVec2(0.1f, y)),
                ImLerp(inner_bb.Min, ImVec2(inner_bb.Min.x + offset.x, inner_bb.Max.y), ImVec2(0.9f, y)), ImGuiWrapper::to_ImU32(color), 3.0f);
        }

        // vertical positions
        for (int n = 0; n < values_count - 1; ++n) {
            const float x = ImSaturate((data[n].pos - x0) * inv_scale_x);
            window->DrawList->AddLine(ImLerp(inner_bb.Min + offset, inner_bb.Max, ImVec2(x, 0.0f)),
                ImLerp(inner_bb.Min + offset, inner_bb.Max, ImVec2(x, 1.0f)), data[n].internal ? grid_secondary_color : grid_main_color);
        }
        window->DrawList->AddLine(ImLerp(inner_bb.Min + offset, inner_bb.Max, ImVec2(1.0f, 0.0f)),
            ImLerp(inner_bb.Min + offset, inner_bb.Max, ImVec2(1.0f, 1.0f)), grid_main_color);

        // profiile
        const ImU32 col_base = ImGui::GetColorU32(ImVec4(0.8f, 0.8f, 0.8f, 1.0f));
        const ImU32 col_hovered = ImGui::GetColorU32(ImVec4(0.0f, 150.f / 255.0f, 136.0f / 255.f, 1.0f)); // ORCA color
        for (int n = 0; n < values_count - 1; ++n) {
            const ImVec2 tp1(ImSaturate((data[n].pos - x0) * inv_scale_x), 1.0f - ImSaturate((data[n].speed - y0) * inv_scale_y));
            const ImVec2 tp2(ImSaturate((data[n + 1].pos - x0) * inv_scale_x), 1.0f - ImSaturate((data[n + 1].speed - y0) * inv_scale_y));
            // Tooltip on hover
            if (hovered && inner_bb.Contains(io.MousePos)) {
                const float t = ImClamp((io.MousePos.x - inner_bb.Min.x - offset.x) / (inner_bb.Max.x - inner_bb.Min.x - offset.x), 0.0f, 0.9999f);
                if (tp1.x < t && t < tp2.x)
                    idx_hovered = n;
            }
            window->DrawList->AddLine(ImLerp(inner_bb.Min + offset, inner_bb.Max, tp1), ImLerp(inner_bb.Min + offset, inner_bb.Max, tp2),
                idx_hovered == n ? col_hovered : col_base, 2.0f);
        }
    }

    if (label_size.x > 0.0f)
        ImGui::RenderText(ImVec2(frame_bb.Max.x + style.ItemInnerSpacing.x, inner_bb.Min.y), label);
    return idx_hovered;
}
#endif // ENABLE_ACTUAL_SPEED_DEBUG

void GCodeViewer::SequentialView::Marker::init(std::string filename)
{
    if (filename.empty()) {
        m_model.init_from(stilized_arrow(16, 1.5f, 3.0f, 0.8f, 3.0f));
    } else {
        m_model.init_from_file(filename);
    }
    m_model.set_color(default_color());
}

//BBS: GUI refactor: add canvas size from parameters
void GCodeViewer::SequentialView::Marker::render(int canvas_width, int canvas_height, const libvgcode::EViewType& view_type)
{
    if (!m_visible)
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (shader == nullptr)
        return;

    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    shader->start_using();
    shader->set_uniform("emission_factor", 0.0f);

    const Camera& camera = wxGetApp().plater()->get_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    float scale_factor = m_scale_factor;
    // ORCA Tilt the model around the nozzle tip
    const Transform3d tilt(Eigen::Quaterniond::FromTwoVectors(Vec3d::UnitZ(), m_nozzle_axis));
    const Transform3d model_matrix = Geometry::translation_transform(m_world_position.cast<double>()) * tilt *
        Geometry::translation_transform((m_model_z_offset + scale_factor * m_model.get_bounding_box().size().z()) * Vec3d::UnitZ()) *
        Geometry::rotation_transform({ M_PI, 0.0, 0.0 }) * Geometry::scale_transform(scale_factor);
    shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) * model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
    shader->set_uniform("view_normal_matrix", view_normal_matrix);

    m_model.render();

    shader->stop_using();

    glsafe(::glDisable(GL_BLEND));
}

static std::string to_string(libvgcode::EMoveType type)
{
    switch (type)
    {
    case libvgcode::EMoveType::Noop:        { return _u8L("Noop"); }
    case libvgcode::EMoveType::Retract:     { return _u8L("Retract"); }
    case libvgcode::EMoveType::Unretract:   { return _u8L("Unretract"); }
    case libvgcode::EMoveType::Seam:        { return _u8L("Seam"); }
    case libvgcode::EMoveType::ToolChange:  { return _u8L("Tool Change"); }
    case libvgcode::EMoveType::ColorChange: { return _u8L("Color Change"); }
    case libvgcode::EMoveType::PausePrint:  { return _u8L("Pause Print"); }
    case libvgcode::EMoveType::CustomGCode: { return _u8L("Custom G-code"); }
    case libvgcode::EMoveType::Travel:      { return _u8L("Travel"); }
    case libvgcode::EMoveType::Wipe:        { return _u8L("Wipe"); }
    case libvgcode::EMoveType::Extrude:     { return _u8L("Extrude"); }
    default:                                { return _u8L("Unknown"); }
    }
}

static std::string to_string(libvgcode::EGCodeExtrusionRole role)
{
    switch (role)
    {                                                              // ORCA matched terms
    case libvgcode::EGCodeExtrusionRole::None:                     { return _u8L("Unknown"); }
    case libvgcode::EGCodeExtrusionRole::Perimeter:                { return _u8L("Inner wall"); }
    case libvgcode::EGCodeExtrusionRole::ExternalPerimeter:        { return _u8L("Outer wall"); }
    case libvgcode::EGCodeExtrusionRole::OverhangPerimeter:        { return _u8L("Overhang wall"); }
    case libvgcode::EGCodeExtrusionRole::InternalInfill:           { return _u8L("Sparse infill"); }
    case libvgcode::EGCodeExtrusionRole::SolidInfill:              { return _u8L("Internal solid infill"); }
    case libvgcode::EGCodeExtrusionRole::TopSolidInfill:           { return _u8L("Top surface"); }
    case libvgcode::EGCodeExtrusionRole::Ironing:                  { return _u8L("Ironing"); }
    case libvgcode::EGCodeExtrusionRole::BridgeInfill:             { return _u8L("Bridge"); }
    case libvgcode::EGCodeExtrusionRole::GapFill:                  { return _u8L("Gap infill"); }
    case libvgcode::EGCodeExtrusionRole::Skirt:                    { return _u8L("Skirt"); }
    case libvgcode::EGCodeExtrusionRole::SupportMaterial:          { return _u8L("Support"); }
    case libvgcode::EGCodeExtrusionRole::SupportMaterialInterface: { return _u8L("Support interface"); }
    case libvgcode::EGCodeExtrusionRole::WipeTower:                { return _u8L("Prime tower"); }
    case libvgcode::EGCodeExtrusionRole::Custom:                   { return _u8L("Custom"); }
    // ORCA
    case libvgcode::EGCodeExtrusionRole::BottomSurface:            { return _u8L("Bottom surface"); }
    case libvgcode::EGCodeExtrusionRole::InternalBridgeInfill:     { return _u8L("Internal bridge"); } // ORCA
    case libvgcode::EGCodeExtrusionRole::Brim:                     { return _u8L("Brim"); }
    case libvgcode::EGCodeExtrusionRole::SupportTransition:        { return _u8L("Support transition"); }
    case libvgcode::EGCodeExtrusionRole::Mixed:                    { return _u8L("Mixed"); }
    default:                                                       { return _u8L("Unknown"); }
    }
}

void GCodeViewer::SequentialView::Marker::render_position_window(const libvgcode::Viewer* viewer, int canvas_width, int canvas_height, const libvgcode::EViewType& view_type, bool has_overhang_metadata)
{
    static bool properties_shown = false;
    
    const std::string NA_TXT = _u8L("N/A");
    const char* NA_CSTR = NA_TXT.c_str();

    if (viewer != nullptr) {
        ImGuiWrapper& imgui = *wxGetApp().imgui();
        // const Size cnv_size = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size();
        imgui.set_next_window_pos(0.5f * static_cast<float>(canvas_width), static_cast<float>(canvas_height), ImGuiCond_Always, 0.5f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImGuiWrapper::COL_BUTTON_BACKGROUND);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGuiWrapper::COL_BUTTON_ACTIVE);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGuiWrapper::COL_BUTTON_HOVERED);
        ImGui::PushStyleColor(ImGuiCol_Border   , ImVec4(.0f,.0f,.0f,.0f));
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.f,1.f,1.f,.6f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * m_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding , ImVec2(10.f, 10.f) * m_scale);
        ImGui::SetNextWindowBgAlpha(0.8f);

        libvgcode::PathVertex vertex = viewer->get_current_vertex();
        size_t vertex_id = viewer->get_current_vertex_id();
        // Seam moves may contain non-deterministic vertex data, so use the
        // last visible non-seam vertex instead (except in FeatureType view)
        if (view_type != libvgcode::EViewType::FeatureType && vertex.type == libvgcode::EMoveType::Seam) {
            const libvgcode::Interval& visible_range = viewer->get_view_visible_range();
            if (visible_range[1] > 0) {
                vertex_id = static_cast<size_t>(visible_range[1]) - 1;
                vertex = viewer->get_vertex_at(vertex_id);
            }
        }
        const bool is_extrusion = vertex.is_extrusion();
        // Orca: A line drawn as several vertices by its overhang profile reads as its largest measured part, in each
        // unit, found once and only for a readout that shows it. A move that is no extrusion has no overhang.
        std::optional<LineOverhang> overhang;
        const bool overhang_shown = view_type == libvgcode::EViewType::Overhang ||
                                    (properties_shown && has_overhang_metadata);
        if (is_extrusion && overhang_shown) {
            if (vertex_id < viewer->get_vertices_count())
                overhang = line_overhang(vertex_id, viewer->get_vertices_count(),
                    [viewer](size_t i) -> const libvgcode::PathVertex& { return viewer->get_vertex_at(i); });
            else if (vertex.has_overhang())
                overhang = LineOverhang{vertex.overhang_share(), vertex.overhang_degree()};
        }

        const ImGuiStyle& style = ImGui::GetStyle();

        char detail_buf[1024];
        switch (view_type) {
            case libvgcode::EViewType::FeatureType:
                if (is_extrusion)
                    strcpy(detail_buf, to_string(vertex.role).c_str());
                else if (vertex.type != libvgcode::EMoveType::Noop)
                    strcpy(detail_buf, to_string(vertex.type).c_str());
                else
                    strcpy(detail_buf, NA_CSTR); // Noop moves are not shown in the "Line type" view, so show N/A for them.
                break;
            case libvgcode::EViewType::Height:
                if (is_extrusion)
                    sprintf(detail_buf, "%s%.2f", _u8L("Height: ").c_str(), vertex.height);
                else
                    sprintf(detail_buf, "%s%s", _u8L("Height: ").c_str(), NA_CSTR);
                break;
            case libvgcode::EViewType::Width:
                if (is_extrusion)
                    sprintf(detail_buf, "%s%.2f", _u8L("Width: ").c_str(), vertex.width);
                else
                    sprintf(detail_buf, "%s%s", _u8L("Width: ").c_str(), NA_CSTR);
                break;
            // Orca: Match the active legend units at the sequential marker; non-extrusion moves have no overhang.
            case libvgcode::EViewType::Overhang:
                if (overhang) {
                    if (viewer->is_overhang_percentage())
                        // TRN G-code preview, next to the position marker: the share of the line's width that has
                        // no material below it. %.1f is the number, %% the percent sign.
                        sprintf(detail_buf, _u8L("Overhang: %.1f %%").c_str(), overhang->share);
                    else
                        // TRN G-code preview, next to the position marker: the overhang angle. %.1f is the number
                        // of degrees.
                        sprintf(detail_buf, _u8L("Overhang: %.1f °").c_str(), overhang->degree);
                } else
                    // TRN G-code preview, next to the position marker: %s is "N/A", the line has no overhang data.
                    sprintf(detail_buf, _u8L("Overhang: %s").c_str(), NA_CSTR);
                break;
            case libvgcode::EViewType::VolumetricFlowRate:
                if (is_extrusion)
                    sprintf(detail_buf, "%s%.2f", _u8L("Flow: ").c_str(), vertex.volumetric_rate());
                else
                    sprintf(detail_buf, "%s%s", _u8L("Flow: ").c_str(), NA_CSTR);
                break;
            case libvgcode::EViewType::FanSpeed:
                sprintf(detail_buf, "%s%.0f", _u8L("Fan: ").c_str(), vertex.fan_speed);
                break;
            case libvgcode::EViewType::Temperature:
                sprintf(detail_buf, "%s%.0f", _u8L("Temperature: ").c_str(), vertex.temperature);
                break;
            case libvgcode::EViewType::LayerTimeLinear:
            case libvgcode::EViewType::LayerTimeLogarithmic:
                sprintf(detail_buf, "%s%.1f", _u8L("Layer Time: ").c_str(), vertex.layer_duration);
                break;
            case libvgcode::EViewType::Tool:
                sprintf(detail_buf, "%s%d", _u8L("Tool: ").c_str(), vertex.extruder_id + 1);
                break;
            case libvgcode::EViewType::ColorPrint:
                sprintf(detail_buf, "%s%d", _u8L("Color: ").c_str(), vertex.color_id + 1);
                break;
            case libvgcode::EViewType::Acceleration:
                sprintf(detail_buf, "%s%.0f", _u8L("Acceleration: ").c_str(), vertex.acceleration);
                break;
            case libvgcode::EViewType::Jerk:
                sprintf(detail_buf, "%s%.1f", _u8L("Jerk: ").c_str(), vertex.jerk);
                break;
            case libvgcode::EViewType::PressureAdvance:
                sprintf(detail_buf, "%s%.4f", _u8L("PA: ").c_str(), vertex.pressure_advance);
                break;
            default:
                detail_buf[0] = '\0';
                break;
        }

        std::vector<std::pair<std::string, std::string>> properties_rows;
        float table_content_w = 0.0f;
        if (properties_shown) {
            float label_w = 0.0f;
            float value_w = 0.0f;
            properties_rows.reserve(16);
            auto add_row = [&properties_rows, &label_w, &value_w](std::string label, std::string value) {
                 label_w = std::max(label_w, ImGui::CalcTextSize(label.c_str()).x);
                 value_w = std::max(value_w, ImGui::CalcTextSize(value.c_str()).x);
                 properties_rows.emplace_back(std::move(label), std::move(value));
            };
            char buff[1024];
            add_row(_u8L("Type"), _u8L(to_string(vertex.type)));
            add_row(_u8L("Line Type"), is_extrusion ? _u8L(to_string(vertex.role)) : NA_TXT);
            if (is_extrusion) sprintf(buff, ("%.3f " + _u8L("mm")).c_str(), vertex.width); else strcpy(buff, NA_CSTR);
            add_row(_u8L("Width"), buff);
            // Orca: Missing metadata is not evidence of a fully supported wall. Match the selector's
            // availability rule, but retain both representations for files that actually provide them.
            if (has_overhang_metadata) {
                if (overhang)
                    sprintf(buff, "%.1f %%", overhang->share);
                else
                    strcpy(buff, NA_CSTR);
                // TRN G-code preview, a row of the line's properties and the legend title: the overhang as the
                // share of the line's width with no material below it, in percent.
                add_row(_u8L("Overhang (%)"), buff);
                if (overhang)
                    sprintf(buff, "%.1f %s", overhang->degree, "°");
                else
                    strcpy(buff, NA_CSTR);
                // TRN G-code preview, a row of the line's properties and the legend title: the overhang angle, in
                // degrees.
                add_row(_u8L("Overhang (°)"), buff);
            }
            if (is_extrusion) sprintf(buff, ("%.3f " + _u8L("mm")).c_str(), vertex.height); else strcpy(buff, NA_CSTR);
            add_row(_u8L("Height"), buff);
            // ORCA: Length of the move ending at the current vertex. Arc moves (G2/G3) are discretized
            // into several vertices sharing the same gcode line id, so accumulate the whole run to report
            // the arc length instead of the length of a single chord.
            if (vertex_id > 0 && (is_extrusion || vertex.is_travel() || vertex.is_wipe())) {
                const size_t vertices_count = viewer->get_vertices_count();
                size_t first_id = vertex_id;
                while (first_id > 0 && viewer->get_vertex_at(first_id - 1).gcode_id == vertex.gcode_id)
                    --first_id;
                size_t last_id = vertex_id;
                while (last_id + 1 < vertices_count && viewer->get_vertex_at(last_id + 1).gcode_id == vertex.gcode_id)
                    ++last_id;
                float length = 0.0f;
                for (size_t i = std::max<size_t>(first_id, 1); i <= last_id; ++i) {
                    length += (libvgcode::convert(viewer->get_vertex_at(i).position) -
                               libvgcode::convert(viewer->get_vertex_at(i - 1).position)).norm();
                }
                sprintf(buff, ("%.3f " + _u8L("mm")).c_str(), length);
            }
            else
                strcpy(buff, NA_CSTR);
            add_row(_u8L("Length"), buff);
            sprintf(buff, "%d", vertex.layer_id + 1);
            add_row(_u8L("Layer"), buff);
            sprintf(buff, ("%.1f " + _u8L("mm/s")).c_str(), vertex.feedrate);
            add_row(_u8L("Speed"), buff);
            sprintf(buff, ("%.0f " + _u8L("mm/s²")).c_str(), vertex.acceleration);
            add_row(_u8L("Acceleration"), buff);
            sprintf(buff, ("%.1f " + _u8L("mm/s")).c_str(), vertex.jerk);
            add_row(_u8L("Jerk"), buff);
            if (is_extrusion) sprintf(buff, ("%.3f " + _u8L("mm³/s")).c_str(), vertex.volumetric_rate()); else strcpy(buff, NA_CSTR);
            add_row(_u8L("Flow rate"), buff);
            sprintf(buff, "%.0f %%", vertex.fan_speed);
            add_row(_u8L("Fan speed"), buff);
            sprintf(buff, ("%.0f " + _u8L("\u2103" /* °C */)).c_str(), vertex.temperature);
            add_row(_u8L("Temperature"), buff);
            sprintf(buff, "%.4f", vertex.pressure_advance);
            add_row(_u8L("Pressure Advance"), buff);
            const float estimated_time = viewer->get_estimated_time_at(vertex_id);
            const TimeUnits time_units = localized_time_units();
            snprintf(buff, sizeof(buff), "%s (%.3f%s)", get_time_dhms(estimated_time, time_units).c_str(),
                     vertex.times[static_cast<size_t>(viewer->get_time_mode())], time_units.second.c_str());
            add_row(_u8L("Time"), buff);

            table_content_w = 2 * std::max(label_w, value_w) + style.ItemInnerSpacing.x;
        }

        // "ToolPosition" layout width calculation
        const float axes_spacing_x = ImGui::CalcTextSize("sp").x;                                  // Spacing between axes labels
        const char* axes_sample    = m_high_precision_gcode ? "X 999.9999" : "X 999.999";          // The longest possible axis label, see the precision of the position below
        const float axes_width     = ImGui::CalcTextSize(axes_sample).x;                           // Width of the longest possible axis label
        const float axes_content_w = 3.0f * axes_width + 2.0f * axes_spacing_x;                    // Three axes
        const float speed_width    = ImGui::CalcTextSize((_u8L("Speed: ") + "9999  ").c_str()).x;  // Width of the longest possible speed label
        const float detail_width   = ImGui::CalcTextSize(detail_buf).x;                            // Width of the detail text
        const float info_content_w = speed_width + detail_width;                                   // Speed + detail
        const float info_group_w   = std::max(axes_content_w, info_content_w);                     // The width of the group containing position and detail info, whichever is wider
        const float fold_button_w  = 24.0f * m_scale;                                              // Width of the fold/unfold button
        const float bottom_row_w   = fold_button_w + style.ItemSpacing.x + info_group_w;           // The width of the bottom row containing the fold button and the info group
        float speed_profile_row_w  = 0.0f;
#if ENABLE_ACTUAL_SPEED_DEBUG
        const float table_btn_width = std::max(ImGui::CalcTextSize(_u8L("Hide").c_str()).x, ImGui::CalcTextSize(_u8L("Show").c_str()).x);
        const float btn_padding_x = 8.0f * m_scale;

        if (properties_shown) {
            // The width of the row containing the button to show/hide the actual speed profile table and its label
            speed_profile_row_w = table_btn_width + btn_padding_x * 2.0f + style.ItemSpacing.x + ImGui::CalcTextSize(_u8L("Actual speed profile").c_str()).x;
        }
#endif // ENABLE_ACTUAL_SPEED_DEBUG
        const float properties_w = std::max(table_content_w, speed_profile_row_w);      // The width of the properties section, whichever is wider between the properties table and the speed profile row
        const float content_w    = std::max(bottom_row_w, properties_w);                // The width of the window content, whichever is wider between the bottom row and the properties table
        const float window_w     = std::ceil(content_w + 2.0f * style.WindowPadding.x); // Final window width with padding, rounded up for better look

        // "ToolPosition" layout height calculation
        const float text_h         = ImGui::GetTextLineHeight();
        const float item_spacing_y = style.ItemSpacing.y;
        const float cell_pad_y     = style.CellPadding.y;
        const float window_pad_h   = 2.0f * style.WindowPadding.y;
        const float show_button_h  = text_h + 2.0f * 3.0f * m_scale; // ImGuiStyleVar_FramePadding.y is set to 3.f * m_scale
        const float main_row_h     = 2.0f * text_h + item_spacing_y; // Two lines of text (position and detail) + spacing between them
        const float properties_h   = static_cast<float>(properties_rows.size()) * (text_h + 2.0f * cell_pad_y) +  2.0f * cell_pad_y + 1.0f + item_spacing_y // table rows
                                    + item_spacing_y + show_button_h                    // Spacing() + Show/Hide button row
                                    + item_spacing_y + 1.0f + style.WindowPadding.y;    // Spacing() + Separator() + Dummy()
        const float folded_window_h   = std::ceil(window_pad_h + main_row_h);           // Height of the window when properties are hidden, with padding, rounded up for better look
        const float unfolded_window_h = std::ceil(folded_window_h + properties_h);      // Height of the window when properties are shown, with padding, rounded up for better look
        const float window_h = properties_shown ? unfolded_window_h : folded_window_h;  // Final window height depending on whether properties are shown or not

        ImGui::SetNextWindowSize(ImVec2(window_w, window_h), ImGuiCond_Always);

        imgui.begin(std::string("ToolPosition"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
        ImGui::AlignTextToFramePadding();

        if (properties_shown) {
            auto append_table_row = [](const std::string& label, const std::string& value) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORCA, label);
                ImGui::TableSetColumnIndex(1);
                ImGuiWrapper::text(value);
            };

            if (ImGui::BeginTable("Properties", 2)) {
                for (const auto& row : properties_rows)
                    append_table_row(row.first, row.second);

                ImGui::EndTable();
            }

#if ENABLE_ACTUAL_SPEED_DEBUG
            bool actual_speed_exist = vertex.is_extrusion() || vertex.is_travel() || vertex.is_wipe();
            static float cached_table_wnd_width = 0.0f;  // ORCA: Cache the calculated window width to avoid recalculation on every frame
            static float cached_table_wnd_scale = 0.0f;  // ORCA: Cache the calculated window scale to avoid recalculation on every frame
            ImGui::Spacing();

            static bool table_shown = false;
            imgui.push_confirm_button_style();
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding  , 3.f * m_scale);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding   , ImVec2(btn_padding_x, 3.f * m_scale));
            ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(.5f, .5f));
            if (imgui.button((table_shown ? _L("Hide") : _L("Show")).c_str(), ImVec2(table_btn_width + btn_padding_x * 2.f, 0.f), actual_speed_exist))
                table_shown = !table_shown;
            ImGui::PopStyleVar(3);
            imgui.pop_confirm_button_style();
            ImGui::SameLine();
            ImGuiWrapper::text(_u8L("Actual speed profile").c_str()); // ORCA show label and plot on external window to make main window more compact

            if (actual_speed_exist && table_shown) {
                const float plot_height = 135.f * m_scale;  // 135 is the height of the plot without labels

                if (cached_table_wnd_scale != m_scale) { // ORCA
                    // Catch the window width to avoid recalculation on every frame,
                    // but recalculate it when/if scale changes.

                    const float cell_pad_x = 9.f * m_scale; // matches ImGuiStyleVar_CellPadding.x below
                    const float wnd_pad_x = 2.0f * style.WindowPadding.x;
                    const float table_border_x = 6.0f * m_scale;

                    // Calculate the width needed to fully show each table column header
                    // but not clamping to a minimum because later the window width is clamped anyway.
                    const float col0_w = ImGui::CalcTextSize((_u8L("Position") + " (" + _u8L("mm") + ")").c_str()).x;
                    const float col1_w = ImGui::CalcTextSize((_u8L("Speed") + " (" + _u8L("mm/s") + ")").c_str()).x;

                    const float content_w = std::ceil(col0_w + col1_w + 4.0f * cell_pad_x + table_border_x + wnd_pad_x);
                    const float aspect_w = std::ceil(plot_height * (16.0f / 9.0f)); // 16:9 ratio for better look
                    // Try to obtain 16:9 ratio if possible, but keep enough width for content to make
                    // window looking good on different languages, especially with long words in table header
                    cached_table_wnd_width = std::max(content_w, aspect_w);
                    cached_table_wnd_scale = m_scale;
                }

                // ORCA: Pre-calculate the height of the table based on number of rows
                // and clamp the final window height to keep at least the same height as ToolPosition window.
                const float cell_pad_y  = 1.f * m_scale; // ImGuiStyleVar_CellPadding.y below
                const float row_height  = ImGui::GetTextLineHeight() + 2.f * cell_pad_y;
                const float rows        = static_cast<float>(m_actual_speed_imgui_widget.data.size());
                const float table_h     = row_height * (1.0f + rows) + 2.f * m_scale; // border allowance
                const float target_h    = std::ceil(plot_height + table_h + 2.f * style.WindowPadding.y);
                const float min_h       = ImGui::GetWindowHeight(); // keep at least the same height as ToolPosition window
                const float max_h       = static_cast<float>(canvas_height) - 8.f * m_scale; // keep inside canvas with a small margin
                const float final_h     = std::clamp(target_h, min_h, max_h);
                const bool  needs_scroll = target_h > max_h;
                const float table_view_h = std::max(1.0f, final_h - plot_height - 2.f * style.WindowPadding.y);

                //const ImVec2 wnd_size = ImGui::GetWindowSize();
                imgui.set_next_window_pos(ImGui::GetWindowPos().x - 5.f * m_scale /*+ wnd_size.x*/, static_cast<float>(canvas_height), ImGuiCond_Always, 1.0f, 1.0f);
                ImGui::SetNextWindowSize(ImVec2(cached_table_wnd_width, final_h), ImGuiCond_Always);
                //ImGui::SetNextWindowSizeConstraints({ 0.0f, 0.0f }, { -1.0f, wnd_size.y });
                imgui.begin(std::string("ToolPositionTableWnd"), ImGuiWindowFlags_NoTitleBar |
                    ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
                ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(9.f, 1.f) * m_scale);
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 0.f));

                ImVec4 scroll_col    = ImVec4(0.77f, 0.77f, 0.77f, m_is_dark ? .6f : 1.0f); // same color with sliced plates toolbar scrollbar
                ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.f, 0.f, 0.f, 0.f)); // ORCA using background color with opacity creates a second color. This prevents secondary color
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, scroll_col);
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, scroll_col);
                ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, scroll_col);
                ImGui::PushStyleColor(ImGuiCol_HeaderHovered , style.Colors[ImGuiCol_TableHeaderBg]);

                const int hover_id = m_actual_speed_imgui_widget.plot("##ActualSpeedProfile", { -1.f, plot_height});
                const ImGuiTableFlags table_flags = ImGuiTableFlags_Borders | (needs_scroll ? ImGuiTableFlags_ScrollY : 0);
                if (ImGui::BeginTable("ToolPositionTable", 2, table_flags, ImVec2(0.0f, needs_scroll ? table_view_h : 0.0f))) {
                    char buff[1024];
                    if (needs_scroll)
                        ImGui::TableSetupScrollFreeze(0, 1); // Make top row always visible
                    ImGui::TableSetupColumn((_u8L("Position") + " (" + _u8L("mm")   + ")").c_str());
                    ImGui::TableSetupColumn((_u8L("Speed")    + " (" + _u8L("mm/s") + ")").c_str());
                    ImGui::TableHeadersRow();
                    int counter = 0;
                    for (const ActualSpeedImguiWidget::Item& item : m_actual_speed_imgui_widget.data) {
                        const bool highlight = hover_id >= 0 && (counter == hover_id || counter == hover_id + 1);
                        ImGui::TableNextRow();
                        const ImU32 row_bg_color = ImGui::GetColorU32(item.internal ? ImVec4(0.0f, 150.f / 255.0f, 136.0f / 255.f, 0.15f) : ImVec4(0.2f, 0.2f, 0.2f, 0.25f)); // ORCA
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, row_bg_color);
                        ImGui::TableSetColumnIndex(0);
                        sprintf(buff, "%.3f", item.pos);
                        imgui.text_colored(highlight ? ImGuiWrapper::COL_ORCA : ImGuiWrapper::to_ImVec4(ColorRGBA::WHITE()), buff);
                        ImGui::TableSetColumnIndex(1);
                        sprintf(buff, "%.1f", item.speed);
                        imgui.text_colored(highlight ? ImGuiWrapper::COL_ORCA : ImGuiWrapper::to_ImVec4(ColorRGBA::WHITE()), buff);
                        ++counter;
                    }

                    ImGui::EndTable();
                }
                ImGui::PopStyleVar(2);
                ImGui::PopStyleColor(5);
                imgui.end();
            }

#endif // ENABLE_ACTUAL_SPEED_DEBUG

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Dummy({0, style.WindowPadding.y});
        }

        float draw_area_height = ImGui::GetTextLineHeight() * 2.f + style.ItemSpacing.y;
        ImGui::Dummy({10.f, draw_area_height}); // reserve area

        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding  , 3.f * m_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding   , ImVec2(2.f, 2.f) * m_scale);
        ImGui::PushStyleColor(ImGuiCol_Button            , ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered     , ImVec4(84 / 255.f, 84 / 255.f, 90 / 255.f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive      , ImVec4(84 / 255.f, 84 / 255.f, 90 / 255.f, 1.f));
         
        const float main_wnd_height = ImGui::GetWindowHeight();
        const float draw_start_y = main_wnd_height - draw_area_height - style.WindowPadding.y;

        ImGui::SetCursorPos(ImVec2(style.WindowPadding.x, draw_start_y));

        // ORCA use glyph based button for fixing button sizes changing depends on used font size on platform
        const wchar_t foldIcon = properties_shown ? ImGui::UnfoldButtonIcon : ImGui::FoldButtonIcon;
        if (imgui.glyph_button(foldIcon, ImVec2(16.f, 16.f) * m_scale)) {
            properties_shown = !properties_shown;
            static float main_wnd_height_temp = ImGui::GetWindowHeight();
            static float first_click = true;
            if (first_click || main_wnd_height_temp != main_wnd_height) {
                main_wnd_height_temp = main_wnd_height;
                first_click = false;
                imgui.set_requires_extra_frame();
            }
        }
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);

        ImGui::SetCursorPos(ImVec2(style.WindowPadding.x + style.ItemSpacing.x + 24.f * m_scale, draw_start_y - 1.f * m_scale));

        ImGui::BeginGroup(); // group contents to make information area more compact

        // Preview vertices include the plate offset for rendering in scene coordinates.
        // Show the position relative to the current plate instead.
        auto pos = vertex.position;
        const Vec3d plate_origin = wxGetApp().plater()->get_partplate_list().get_curr_plate()->get_origin();
        pos[0] -= static_cast<float>(plate_origin.x());
        pos[1] -= static_cast<float>(plate_origin.y());

        // ORCA Use colorized axis labels & reduce precision on large-scale prints,
        // show one more decimal when the G-code was exported with high precision
        int  max_value = std::round(std::max(std::max(pos[0], pos[1]), pos[2]));
        auto precision = m_high_precision_gcode ? (max_value > 9999 ? "%.2f" : max_value > 999 ? "%.3f" : "%.4f")
                                                : (max_value > 9999 ? "%.1f" : max_value > 999 ? "%.2f" : "%.3f");

        char xBuf[32];
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[X]),"X ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(xBuf, precision, pos[0]);
        ImGui::Text("%s", xBuf);

        char yBuf[32];
        ImGui::SameLine(axes_width + axes_spacing_x);
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[Y]),"Y ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(yBuf, precision, pos[1]);
        ImGui::Text("%s", yBuf);

        char zBuf[32];
        ImGui::SameLine(2.0f * (axes_width + axes_spacing_x));
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[Z]),"Z ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(zBuf, precision, pos[2]);
        ImGui::Text("%s", zBuf);

        ImGui::SameLine(3.0f * axes_width + 2.0f * axes_spacing_x);
        ImGui::Dummy({0,0});

        char spdBuf[128];
        sprintf(spdBuf, "%s%.0f ", _u8L("Speed: ").c_str(), vertex.feedrate);
        ImGuiWrapper::text(spdBuf); // render Speed as different item to keep next item in same place
        
        if (detail_buf[0] != '\0') { // dont render if buffer empty
            ImGui::SameLine(speed_width);
            ImGuiWrapper::text(detail_buf);
        }
        ImGui::EndGroup();

        imgui.end();
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(2);
    }
    else {
        ImGuiWrapper& imgui = *wxGetApp().imgui();
        //const Size cnv_size = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size();
        //imgui.set_next_window_pos(0.5f * static_cast<float>(cnv_size.get_width()), static_cast<float>(cnv_size.get_height()), ImGuiCond_Always, 0.5f, 1.0f);
        imgui.set_next_window_pos(0.5f * static_cast<float>(canvas_width), static_cast<float>(canvas_height), ImGuiCond_Always, 0.5f, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_Border   , ImVec4(.0f,.0f,.0f,.0f));
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.f,1.f,1.f,.6f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * m_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding , ImVec2(10.f, 10.f) * m_scale);
        ImGui::SetNextWindowBgAlpha(0.8f);
        imgui.begin(std::string("ToolPosition"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);

        const Vec3f pos = m_world_position + m_world_offset + m_z_offset * Vec3f::UnitZ();

        int  max_value = std::round(std::max(std::max(pos.x(), pos.y()),pos.z()));
        auto precision = max_value > 9999 ? "%.1f" : max_value > 999 ? "%.2f" : "%.3f";
        const float axes_width = ImGui::CalcTextSize("X 999.999sp").x;

        char xBuf[32];
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[X]),"X ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(xBuf, precision, pos.x());
        ImGui::Text("%s", xBuf);

        char yBuf[32]; 
        ImGui::SameLine(axes_width);
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[Y]),"Y ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(yBuf, precision, pos.y());
        ImGui::Text("%s", yBuf);

        char zBuf[32];
        ImGui::SameLine(axes_width * 2);
        ImGui::TextColored(ImGuiWrapper::to_ImVec4(ui_colors().axes[Z]),"Z ");
        ImGui::SameLine(0,0); // ignore item spacing
        sprintf(zBuf, precision, pos.z());
        ImGui::Text("%s", zBuf);

        ImGui::SameLine(axes_width * 3);
        ImGui::Dummy({0,0});

        imgui.end();
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(2);
    }
}

void GCodeViewer::SequentialView::GCodeWindow::GCodeTextView::update(uint64_t line_count, uint64_t visible_count, uint64_t current_line)
{
    m_line_count = line_count;
    m_visible_count = std::min(line_count, visible_count);
    if (m_following) {
        const uint64_t half = m_visible_count / 2;
        m_first_line = current_line > half ? current_line - half : 1;
    }
    m_first_line = std::clamp(m_first_line, uint64_t(1), max_first_line());
}

void GCodeViewer::SequentialView::GCodeWindow::GCodeTextView::scroll_to(uint64_t first_line)
{
    m_following = false;
    m_first_line = std::clamp(first_line, uint64_t(1), max_first_line());
}

void GCodeViewer::SequentialView::GCodeWindow::GCodeTextView::scroll(int lines)
{
    const uint64_t distance = lines < 0 ? -int64_t(lines) : lines;
    scroll_to(lines < 0 ? m_first_line - std::min(distance, m_first_line - 1) :
        m_first_line + std::min(distance, max_first_line() - m_first_line));
}

void GCodeViewer::SequentialView::GCodeWindow::load_gcode(const std::string& filename, const std::vector<size_t> &lines_ends)
{
    assert(! m_file.is_open());
    if (m_file.is_open())
        return;

    m_filename   = filename;
    m_lines_ends = lines_ends;

    reset_view();

    try
    {
        m_file.open(boost::filesystem::path(m_filename));
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": mapping file " << m_filename;
    }
    catch (...)
    {
        BOOST_LOG_TRIVIAL(error) << "Unable to map file " << m_filename << ". Cannot show G-code window.";
        reset();
    }
}

// Byte offset just past the first count characters of str, or its length if it is shorter.
static size_t utf8_offset(std::string_view str, size_t count)
{
    const char* const begin = str.data();
    const char* const end   = begin + str.size();
    const char*       pos   = begin;
    for (size_t i = 0; i < count && pos < end; ++i) {
        unsigned int codepoint = 0;
        pos += ImTextCharFromUtf8(&codepoint, pos, end);
    }
    return pos - begin;
}

void GCodeViewer::SequentialView::GCodeWindow::on_navigation_succeeded(uint64_t current_line)
{
    const uint64_t first_line = std::exchange(m_click_first_line_with_top_pin, 0);
    if (first_line != 0 && first_line == m_viewport.first_line() &&
        current_line >= first_line && current_line <= m_viewport.last_line()) {
        // Replace the top pin with its adjacent source row, keeping the clicked row at the
        // same height. Use the original first line so the full-height EOF clamp cannot shift twice.
        m_viewport.scroll_to(first_line - 1);
    }
}

//BBS: GUI refactor: move to right
void GCodeViewer::SequentialView::GCodeWindow::render(ImGuiWrapper& imgui, float top, float bottom, float right, uint64_t curr_line_id)
{
    // A click can only be acknowledged by navigation after this overlay frame.
    m_click_first_line_with_top_pin = 0;
    auto source_line = [this](uint64_t id) {
        // Orca: m_lines_ends indexes into a memory mapping, so it must be clamped to the mapping. If the
        // file was modified behind our back (an in-place post-processing script that shrank it), an
        // unchecked read is an access violation, which the caller's try/catch cannot catch on Windows.
        const size_t file_size = m_file.size();
        const size_t start = id == 1 ? 0 : std::min(m_lines_ends[id - 2], file_size);
        const size_t end   = std::min(m_lines_ends[id - 1], file_size);
        return std::string_view(m_file.data() + start, end > start ? end - start : 0);
    };

    // Orca: truncate long lines(>55 characters), add "..." at the end
    auto read_line = [&source_line](uint64_t id) -> Line {
        const std::string_view source = source_line(id);
        // A character is four bytes at most, so 55 of them always fit in 220.
        std::string gline(source.substr(0, 55 * 4));

        // If original line is longer than 55 characters, truncate and append "...".
        // The cut must land on a character boundary or it leaves half a character behind.
        if (gline.size() < source.size() || utf8_offset(gline, 55) < gline.size())
            gline = gline.substr(0, utf8_offset(gline, 52)) + "...";

        std::string command, parameters, comment;
        const size_t comment_start = gline.find(';');
        if (comment_start == std::string::npos)
            command = gline;
        else {
            command = gline.substr(0, comment_start);
            comment = gline.substr(comment_start);
        }

        // extract gcode command and parameters
        if (!command.empty()) {
            std::vector<std::string> tokens;
            boost::split(tokens, command, boost::is_any_of(" "), boost::token_compress_on);
            command = tokens.front();
            if (tokens.size() > 1) {
                for (size_t i = 1; i < tokens.size(); ++i) {
                    parameters += " " + tokens[i];
                }
            }
        }
        return {std::move(command), std::move(parameters), std::move(comment)};
    };

    static const ImVec4 LINE_NUMBER_COLOR    = ImGuiWrapper::COL_ORANGE_LIGHT;
    static const ImVec4 SELECTION_RECT_COLOR = ImGuiWrapper::COL_ORANGE_DARK;
    static const ImVec4 COMMAND_COLOR        = {0.8f, 0.8f, 0.0f, 1.0f};
    static const ImVec4 PARAMETERS_COLOR     = { 1.0f, 1.0f, 1.0f, 1.0f };
    static const ImVec4 COMMENT_COLOR        = { 0.7f, 0.7f, 0.7f, 1.0f };

    if (m_filename.empty() || m_lines_ends.empty() || curr_line_id == 0)
        return;

    // window height
    const float wnd_height = bottom - top;

    // number of visible lines
    const float text_height = ImGui::CalcTextSize("0").y;
    const ImGuiStyle& style = ImGui::GetStyle();
    const uint64_t lines_count = static_cast<uint64_t>(std::max(0.f,
        (wnd_height - 2.0f * style.WindowPadding.y + style.ItemSpacing.y) / (text_height + style.ItemSpacing.y)));

    if (lines_count == 0)
        return;

    // Check the viewport at full height before reserving a row for the offscreen move.
    auto update_viewport = [&] {
        GCodeTextView full_viewport = m_viewport;
        full_viewport.update(m_lines_ends.size(), lines_count, curr_line_id);
        const bool above = curr_line_id < full_viewport.first_line();
        const bool sticky = full_viewport.visible_count() > 1 && curr_line_id <= m_lines_ends.size() &&
            (above || curr_line_id > full_viewport.last_line());
        m_viewport.update(m_lines_ends.size(), lines_count - sticky, curr_line_id);
        return std::pair{sticky, above};
    };
    const auto [show_sticky, sticky_above] = update_viewport();
    const uint64_t start_id = m_viewport.first_line();
    const uint64_t end_id = m_viewport.last_line();

    std::optional<Line> sticky_line;
    // updates list of lines to show, if needed
    try {
        if (m_cached_first_line != start_id || m_lines.size() != end_id - start_id + 1) {
            std::vector<Line> lines;
            lines.reserve(end_id - start_id + 1);
            for (uint64_t id = start_id; id <= end_id; ++id)
                lines.push_back(read_line(id));
            m_lines = std::move(lines);
            m_cached_first_line = start_id;
        }
        if (show_sticky)
            sticky_line = read_line(curr_line_id);
    }
    catch (...) {
        BOOST_LOG_TRIVIAL(error) << "Error while loading from file " << m_filename << ". Cannot show G-code window.";
        return;
    }

    // line number's column width
    const float id_width = ImGui::CalcTextSize(std::to_string(show_sticky ? std::max(end_id, curr_line_id) : end_id).c_str()).x;

    // Measure the minimum source text width in digits of the active font.
    constexpr int min_text_chars = 34;
    const float min_text_width = ImGui::CalcTextSize("0").x * min_text_chars;
    float max_text_width = style.ItemSpacing.x + min_text_width;
    auto line_width = [&style](const Line& line) {
        // Only the gap between the line number and the source text uses ItemSpacing.
        float w = (!line.command.empty() || !line.comment.empty()) ? style.ItemSpacing.x : 0.f;
        if (!line.command.empty())
            w += ImGui::CalcTextSize(line.command.c_str()).x;
        if (!line.parameters.empty())
            w += ImGui::CalcTextSize(line.parameters.c_str()).x;
        if (!line.comment.empty())
            w += ImGui::CalcTextSize(line.comment.c_str()).x;
        return w;
    };
    for (const Line& line : m_lines)
        max_text_width = std::max(max_text_width, line_width(line));
    if (sticky_line)
        max_text_width = std::max(max_text_width, line_width(*sticky_line) + style.ItemSpacing.x + ImGui::GetFontSize());

    const float scrollbar_width = m_lines_ends.size() > m_viewport.visible_count() ? style.ScrollbarSize : 0.f;
    float required_width = id_width + max_text_width + 2.f * style.WindowPadding.x + scrollbar_width;

    // Keep the left edge from moving past the pointer when scrolling into shorter rows.
    // Also keep the width while a row or scrollbar drag owns the mouse.
    const ImGuiContext& context = *ImGui::GetCurrentContext();
    if (const ImGuiWindow* window = ImGui::FindWindowByName("G-code"); window && window->WasActive &&
        (context.HoveredWindow == window || (context.ActiveId != 0 && context.ActiveIdWindow == window)))
        required_width = std::max(required_width, window->Size.x);

    //BBS: GUI refactor: move to right
    imgui.set_next_window_pos(right, top + 6 * m_scale, ImGuiCond_Always, 1.0f, 0.0f); // ORCA add a small gap between legend and code viewer
    ImGui::SetNextWindowSize(ImVec2(required_width, wnd_height), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * m_scale); // ORCA add window rounding to modernize / match style
    ImGui::SetNextWindowBgAlpha(0.8f);
    // ORCA: taking focus on appearing closes open popups, like the preview menu that shows this window
    const bool popup_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    imgui.begin(std::string("G-code"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse | (popup_open ? ImGuiWindowFlags_NoFocusOnAppearing : 0));
    ImGui::PushID(std::to_string(m_load_revision).c_str());

    // center the text in the window by pushing down the first line
    const float f_lines_count = static_cast<float>(m_viewport.visible_count() + show_sticky);
    ImGui::SetCursorPosY(0.5f * (wnd_height - f_lines_count * text_height - (f_lines_count - 1.0f) * style.ItemSpacing.y));

    const ImGuiWindow* window = ImGui::GetCurrentWindowRead();
    const ImRect pane_bounds = window->OuterRectClipped;
    const ImRect window_bounds = window->Rect();
    const ImRect scrollbar_bounds(ImVec2(window_bounds.Max.x - scrollbar_width, window_bounds.Min.y), window_bounds.Max);
    const float text_right = std::min(pane_bounds.Max.x, scrollbar_bounds.Min.x);
    const float half_spacing = 0.5f * style.ItemSpacing.y;
    float row_top = ImGui::GetCursorScreenPos().y - half_spacing;

    // Split each interline gap at its midpoint. Register the hit box without advancing text layout.
    auto render_row = [&, sticky_above = sticky_above, show_sticky = show_sticky](uint64_t id, const Line& line, bool last, bool sticky) {
        const std::string id_str = std::to_string(id);
        const float text_y = ImGui::GetCursorScreenPos().y;
        const float text_bottom = text_y + text_height;
        const float row_bottom = last ? text_bottom + half_spacing :
            0.5f * (text_bottom + IM_FLOOR(text_bottom + style.ItemSpacing.y));
        const ImRect row_bounds(ImVec2(pane_bounds.Min.x + style.WindowBorderSize, row_top), ImVec2(text_right, row_bottom));
        row_top = row_bottom;
        const float rounding = 3.f * m_scale;

        // The row includes the side padding beyond ImGui's normal text clip rectangle.
        ImGui::PushClipRect(pane_bounds.Min, pane_bounds.Max, false);
        ImGui::PushID(id_str.c_str());
        const ImGuiID row_id = ImGui::GetID(sticky ? "##sticky_move" : "##source_line");
        bool hovered = false;
        if (!window->SkipItems && ImGui::ItemAdd(row_bounds, row_id) &&
            ImGui::ButtonBehavior(row_bounds, row_id, &hovered, nullptr)) {
            if (sticky) {
                const uint64_t half = lines_count / 2;
                m_viewport.scroll_to(id > half ? id - half : 1);
            } else {
                m_selected_line_id = id;
                m_requested_line = id;
                m_click_first_line_with_top_pin = show_sticky && sticky_above ? start_id : 0;
                m_viewport.scroll_to(start_id);
            }
            imgui.set_requires_extra_frame();
        }
        ImGui::PopID();
        if (sticky || id == m_selected_line_id) {
            ImVec4 color = ImGuiWrapper::COL_ORANGE_LIGHT;
            color.w = sticky && hovered ? 0.40f : (m_is_dark ? 0.25f : 0.18f);
            ImGui::GetWindowDrawList()->AddRectFilled(row_bounds.Min, row_bounds.Max, ImGui::GetColorU32(color), rounding);
        }
        if (id == curr_line_id)
            ImGui::GetWindowDrawList()->AddRect(row_bounds.Min, row_bounds.Max, ImGui::GetColorU32(SELECTION_RECT_COLOR), rounding);
        if (sticky)
            ImGui::RenderArrow(ImGui::GetWindowDrawList(),
                ImVec2(text_right - style.WindowPadding.x - ImGui::GetFontSize(), text_y),
                ImGui::GetColorU32(LINE_NUMBER_COLOR), sticky_above ? ImGuiDir_Up : ImGuiDir_Down);
        ImGui::PopClipRect();

        if (hovered) {
            std::string_view source = source_line(id);
            if (utf8_offset(source, 55) < source.size()) {
                while (!source.empty() && (source.back() == '\r' || source.back() == '\n'))
                    source.remove_suffix(1);
                imgui.tooltip(std::string(source), ImGui::GetFontSize() * 20.f);
            }
        }

        // render line number
        // spacer to right align text
        ImGui::Dummy({ id_width - ImGui::CalcTextSize(id_str.c_str()).x, text_height });
        ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, LINE_NUMBER_COLOR);
        imgui.text(id_str);
        ImGui::PopStyleColor();

        if (!line.command.empty() || !line.comment.empty())
            ImGui::SameLine();

        // render command
        if (!line.command.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, COMMAND_COLOR);
            imgui.text(line.command);
            ImGui::PopStyleColor();
        }

        // render parameters
        if (!line.parameters.empty()) {
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, PARAMETERS_COLOR);
            imgui.text(line.parameters);
            ImGui::PopStyleColor();
        }

        // render comment
        if (!line.comment.empty()) {
            if (!line.command.empty() || !line.parameters.empty()) // ORCA
                ImGui::SameLine(0.0f, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, COMMENT_COLOR);
            imgui.text(line.comment);
            ImGui::PopStyleColor();
        }
    };

    if (sticky_line && sticky_above)
        render_row(curr_line_id, *sticky_line, false, true);
    for (uint64_t id = start_id; id <= end_id; ++id)
        render_row(id, m_lines[id - start_id], id == end_id && !(sticky_line && !sticky_above), false);
    if (sticky_line && !sticky_above)
        render_row(curr_line_id, *sticky_line, true, true);

    // Keep the text at whole source lines; do not create a full-file pixel-height ImGui list.
    if (ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel != 0.f) {
        m_viewport.scroll(ImGui::GetIO().MouseWheel > 0.f ? -3 : 3);
        update_viewport();
        if (m_viewport.first_line() != start_id || m_viewport.last_line() != end_id)
            imgui.set_requires_extra_frame();
    }
    if (scrollbar_width > 0.f) {
        ImVec4 thumb_color = LINE_NUMBER_COLOR;
        thumb_color.w = 0.75f;
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg         , ImVec4(0.f, 0.f, 0.f, 0.f)); // ORCA using background color with opacity creates a second color. This prevents secondary color
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive , LINE_NUMBER_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, LINE_NUMBER_COLOR);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab       , thumb_color);
        // Match a native ImGui scrollbar: draw outside the text clip, with only the outer corners rounded.
        ImGui::PushClipRect(pane_bounds.Min, pane_bounds.Max, false);
        float offset = static_cast<float>(m_viewport.first_line() - 1);
        const bool held = ImGui::ScrollbarEx(scrollbar_bounds, ImGui::GetID("##gcode_scroll"), ImGuiAxis_Y, &offset,
            static_cast<float>(m_viewport.visible_count()), static_cast<float>(m_lines_ends.size()), ImDrawFlags_RoundCornersRight);
        ImGui::PopClipRect();
        if (held) {
            m_viewport.scroll_to(static_cast<uint64_t>(std::max(0.f, offset)) + 1);
            const bool at_end = m_viewport.last_line() == m_lines_ends.size();
            update_viewport();
            // If the sticky row appears during this drag, keep the thumb at the end.
            if (at_end)
                m_viewport.scroll_to(m_lines_ends.size());
            if (m_viewport.first_line() != start_id || m_viewport.last_line() != end_id)
                imgui.set_requires_extra_frame();
        }
        ImGui::PopStyleColor(4);
    }

    ImGui::PopID();
    imgui.end();
    ImGui::PopStyleVar();
}

void GCodeViewer::SequentialView::GCodeWindow::stop_mapping_file()
{
    //BBS: add log to trace the gcode file issue
    if (m_file.is_open()) {
        m_file.close();
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": finished mapping file " << m_filename;
    }
}
void GCodeViewer::SequentialView::render_marker(const bool has_render_path, int canvas_width, int canvas_height, const libvgcode::EViewType& view_type)
{
    if (has_render_path && m_show_marker) {
        // marker.set_world_offset(current_offset);
        marker.render(canvas_width, canvas_height, view_type);
        // IDEX/IQEX secondary carriage markers
        for (auto& sec : m_imex_secondary_markers)
            sec.render(canvas_width, canvas_height, view_type);
    }
}

void GCodeViewer::SequentialView::render_overlay(const bool has_render_path, float legend_height, const libvgcode::Viewer* viewer, uint32_t gcode_id, int canvas_width, int canvas_height, int right_margin, const libvgcode::EViewType& view_type, bool has_overhang_metadata)
{
    if (has_render_path && m_show_marker)
        marker.render_position_window(viewer, canvas_width, canvas_height, view_type, has_overhang_metadata);

    //float bottom = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size().get_height();
    // BBS
#if 0
    if (wxGetApp().is_editor())
        bottom -= wxGetApp().plater()->get_view_toolbar().get_height();
#endif
    if (has_render_path && wxGetApp().show_gcode_window())
        gcode_window.render(*wxGetApp().imgui(), legend_height + 2, std::max(10.f, (float)canvas_height - 40),
            (float)canvas_width - (float)right_margin, gcode_id);
}

GCodeViewer::GCodeViewer()
{
    m_moves_slider  = new IMSlider(0, 0, 0, 100, wxSL_HORIZONTAL);
    m_layers_slider = new IMSlider(0, 0, 0, 100, wxSL_VERTICAL);
}

GCodeViewer::~GCodeViewer()
{
    reset();
    release_caster_depth();
    if (m_moves_slider) {
        delete m_moves_slider;
        m_moves_slider = nullptr;
    }
    if (m_layers_slider) {
        delete m_layers_slider;
        m_layers_slider = nullptr;
    }
}

void GCodeViewer::init(ConfigOptionMode mode, PresetBundle* preset_bundle)
{
    if (m_gl_data_initialized)
        return;

    // initializes tool marker
    std::string filename;
    if (preset_bundle != nullptr) {
        const Preset* curr = &preset_bundle->printers.get_selected_preset();
        if (curr->is_system)
            filename = PresetUtils::system_printer_hotend_model(*curr);
        else {
            auto *printer_model = curr->config.opt<ConfigOptionString>("printer_model");
            if (printer_model != nullptr && ! printer_model->value.empty()) {
                filename = preset_bundle->get_hotend_model_for_printer_model(printer_model->value);
            }

            if (filename.empty()) {
                filename = preset_bundle->get_hotend_model_for_printer_model(PresetBundle::ORCA_DEFAULT_PRINTER_MODEL);
            }
        }
    }

    m_marker_filename = filename;
    m_sequential_view.marker.init(filename);

    // initializes point sizes
    std::array<int, 2> point_sizes;
    ::glGetIntegerv(GL_ALIASED_POINT_SIZE_RANGE, point_sizes.data());
    m_detected_point_sizes = { static_cast<float>(point_sizes[0]), static_cast<float>(point_sizes[1]) };

    // BBS initialzed view_type items
    m_user_mode = mode;
    update_by_mode(m_user_mode);

    m_layers_slider->init_texture();
    m_moves_slider->init_texture();

    m_gl_data_initialized = true;

    try
    {
        m_viewer.init(reinterpret_cast<const char*>(glGetString(GL_VERSION)));
        glcheck();
    }
    catch (const std::exception& e)
    {
        MessageDialog msg_dlg(wxGetApp().plater(), e.what(), _L("Error"), wxICON_ERROR | wxOK);
        msg_dlg.ShowModal();
    }

    // Orca:
    // Default view type at first slice.
    // May be overridden in load() once we know how many tools are actually used in the G-code.
    m_nozzle_nums = preset_bundle ? preset_bundle->get_printer_extruder_count() : 1;
    apply_default_view_type();

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": finished");
}

void GCodeViewer::on_change_color_mode(bool is_dark) {
    m_is_dark = is_dark;
    m_sequential_view.marker.on_change_color_mode(m_is_dark);
    m_sequential_view.gcode_window.on_change_color_mode(m_is_dark);
}

void GCodeViewer::set_scale(float scale)
{
    if(m_scale != scale)m_scale = scale;
    if (m_sequential_view.m_scale != scale) {
        m_sequential_view.m_scale = scale;
        m_sequential_view.marker.m_scale = scale;
        m_sequential_view.gcode_window.m_scale = scale; // ORCA
    }
}

// ORCA: Preview default view type preference, see "preview_default_view_type" in the application config.
std::string GCodeViewer::view_type_to_config_name(libvgcode::EViewType type)
{
    for (const auto& [name, value] : view_type_config_map()) {
        if (value == type)
            return name;
    }
    return std::string();
}

bool GCodeViewer::view_type_from_config_name(const std::string& name, libvgcode::EViewType& type)
{
    for (const auto& [config_name, value] : view_type_config_map()) {
        if (config_name == name) {
            type = value;
            return true;
        }
    }
    return false;
}

std::vector<std::pair<std::string, std::string>> GCodeViewer::default_view_type_choices()
{
    std::vector<std::pair<std::string, std::string>> choices = {
        { "auto", L("Automatic") },
        { "last", L("Last used") },
    };
    for (const auto& [name, type] : view_type_config_map())
        choices.push_back({ name, view_type_msgid(type) });
    return choices;
}

std::vector<libvgcode::EViewType> GCodeViewer::view_type_menu(bool has_overhang_metadata)
{
    // BBS initialzed view_type items
    std::vector<libvgcode::EViewType> items = {
        libvgcode::EViewType::Summary,
        libvgcode::EViewType::FeatureType,
        libvgcode::EViewType::ColorPrint,
        libvgcode::EViewType::Speed,
        libvgcode::EViewType::ActualSpeed,
        libvgcode::EViewType::Acceleration,
        libvgcode::EViewType::Jerk,
        libvgcode::EViewType::Height,
        libvgcode::EViewType::Width,
    };
    // Orca: Expose the unified overhang view only when loaded G-code supplies its source data.
    if (has_overhang_metadata)
        items.push_back(libvgcode::EViewType::Overhang);
    items.insert(items.end(), {
        libvgcode::EViewType::VolumetricFlowRate,
        libvgcode::EViewType::ActualVolumetricFlowRate,
        libvgcode::EViewType::LayerTimeLinear,
        libvgcode::EViewType::LayerTimeLogarithmic,
        libvgcode::EViewType::FanSpeed,
        libvgcode::EViewType::Temperature,
        // ORCA: Add Pressure Advance visualization support
        libvgcode::EViewType::PressureAdvance,
    });
    return items;
}

// Numeric legend ranges in plate_slice_stats. Both layer time scales share one range.
std::vector<libvgcode::EViewType> GCodeViewer::range_view_types(bool has_overhang_metadata)
{
    using libvgcode::EViewType;
    auto types = view_type_menu(has_overhang_metadata);
    types.erase(std::remove_if(types.begin(), types.end(), [](EViewType type) {
        return type == EViewType::Summary || type == EViewType::FeatureType || type == EViewType::ColorPrint ||
               type == EViewType::LayerTimeLogarithmic;
    }), types.end());
    return types;
}

libvgcode::EViewType GCodeViewer::available_view_type(libvgcode::EViewType type, bool has_overhang_metadata)
{
    return type == libvgcode::EViewType::Overhang && !has_overhang_metadata ? libvgcode::EViewType::FeatureType : type;
}

void GCodeViewer::select_view_type(libvgcode::EViewType type)
{
    auto it = std::find(view_type_items.begin(), view_type_items.end(), type);
    m_view_type_sel = (it != view_type_items.end()) ? static_cast<int>(std::distance(view_type_items.begin(), it)) : 0;
    set_view_type(type);
}

void GCodeViewer::pick_view_type(libvgcode::EViewType type)
{
    m_fold = false;
    select_view_type(type);
    reset_visible(type);
    // ORCA: remember the pick so the "Last used" preview default can restore it
    const std::string view_type_name = view_type_to_config_name(type);
    if (!view_type_name.empty())
        wxGetApp().app_config->set("preview_last_view_type", view_type_name);
    update_moves_slider();
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    wxGetApp().imgui()->set_requires_extra_frame();
#else
    wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
    wxGetApp().plater()->get_current_canvas3D()->request_extra_frame();
#endif
}

bool GCodeViewer::can_switch_time_mode() const
{
    std::vector<std::string> time_strs;
    for (size_t i = 0; i < m_print_statistics.modes.size(); ++i) {
        if (m_print_statistics.modes[i].time > 0.0f) {
            const std::string time_str = get_short_time_dhms(m_print_statistics.modes[i].time);
            const auto it = std::find(time_strs.begin(), time_strs.end(), time_str);
            if (it == time_strs.end())
                time_strs.emplace_back(time_str);
        }
    }
    return time_strs.size() > 1;
}

void GCodeViewer::set_time_mode(libvgcode::ETimeMode mode)
{
    m_viewer.set_time_mode(mode);
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    wxGetApp().imgui()->set_requires_extra_frame();
#else
    wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
    wxGetApp().plater()->get_current_canvas3D()->request_extra_frame();
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
}

// ORCA: Pick the view type the preview opens with, following the "preview_default_view_type" preference:
// a fixed view type, the one the user picked last ("last"), or the automatic choice ("auto", the default)
// which shows Filament for multi material prints and Line Type for single material ones.
// A calibration's view, when given, takes precedence over the preference.
// The default is only (re)applied when it actually changes, so a view type picked by hand survives a reslice.
void GCodeViewer::apply_default_view_type(std::optional<libvgcode::EViewType> calibration_view)
{
    const std::string preference = wxGetApp().app_config->get("preview_default_view_type");

    std::string key = preference;
    libvgcode::EViewType type = libvgcode::EViewType::FeatureType;
    if (calibration_view) {
        type = *calibration_view;
        key  = "calibration_" + view_type_to_config_name(type);
    }
    else if (preference == "last") {
        if (!view_type_from_config_name(wxGetApp().app_config->get("preview_last_view_type"), type))
            type = libvgcode::EViewType::FeatureType;
    }
    else if (!view_type_from_config_name(preference, type)) {
        // "auto", or an unknown value written by a newer version
        const bool multi_material = m_viewer.get_used_extruders_count() > 1;
        type = multi_material ? libvgcode::EViewType::ColorPrint : libvgcode::EViewType::FeatureType;
        key = multi_material ? "auto_multi_material" : "auto_single_material";
    }

    // A saved overhang preference is available only for G-code carrying its metadata.
    // Distinguish the fallback so the preference is applied again when metadata becomes available.
    if (const libvgcode::EViewType available = available_view_type(type, m_has_overhang_metadata); available != type) {
        type = available;
        key += "_without_overhang_metadata";
    }

    if (m_applied_default_view_type_key == key)
        return;

    m_applied_default_view_type_key = key;
    select_view_type(type);
}

void GCodeViewer::update_by_mode(ConfigOptionMode mode)
{
    // Orca: Preserve the selected semantic view while rebuilding the menu; indices shift when the
    // optional overhang entry appears or disappears.
    const libvgcode::EViewType selected_view_type =
        m_view_type_sel >= 0 && static_cast<size_t>(m_view_type_sel) < view_type_items_str.size() ?
            view_type_items[m_view_type_sel] : libvgcode::EViewType::FeatureType;

    view_type_items = view_type_menu(m_has_overhang_metadata);
    view_type_items_str.clear();
    options_items.clear();

    for (int i = 0; i < view_type_items.size(); i++) {
        view_type_items_str.push_back(get_view_type_string(view_type_items[i]));
    }

    // Orca: Restore the previous selection by type. An overhang view active for the preceding G-code falls back to
    // Line Type when the new G-code has no metadata, keeping the roles the user hid, as the default view does: only the
    // user's own pick of a view in the combo box shows them all again.
    const libvgcode::EViewType shown_view_type = available_view_type(selected_view_type, m_has_overhang_metadata);
    const auto selected_it = std::find(view_type_items.begin(), view_type_items.end(), shown_view_type);
    m_view_type_sel = selected_it != view_type_items.end() ?
        static_cast<int>(std::distance(view_type_items.begin(), selected_it)) : 0;
    if (shown_view_type != selected_view_type && m_gl_data_initialized)
        set_view_type(shown_view_type);

    // BBS for first layer inspection
    view_type_items.push_back(libvgcode::EViewType::Tool);

    options_items.push_back(EMoveType::Travel);
    options_items.push_back(EMoveType::Retract);
    options_items.push_back(EMoveType::Unretract);
    options_items.push_back(EMoveType::Wipe);
    //if (mode == ConfigOptionMode::comDevelop) {
    //    options_items.push_back(EMoveType::Tool_change);
    //}
    //BBS: seam is not real move and extrusion, put at last line
    options_items.push_back(EMoveType::Seam);
}

std::vector<int> GCodeViewer::get_plater_extruder()
{
    return m_plater_extruder;
}

//BBS: always load shell at preview
void GCodeViewer::load_as_gcode(const GCodeProcessorResult& gcode_result, const Print& print, const std::vector<std::string>& str_tool_colors,
                const std::vector<std::string>& str_color_print_colors, const BuildVolume& build_volume,
                const std::vector<BoundingBoxf3>& exclude_bounding_box, ConfigOptionMode mode, bool only_gcode)
{
    m_loaded_as_preview = false;

    // Belt printers: drive the designed/raw view UI (legend checkbox, hotkey B, canvas-toolbar
    // menu item) from the G-code itself. Only BeltGCode writes the belt header, so its tilt
    // (gcode_result.belt_tilt_angle, abs of the slicing rotation) says whether this is belt
    // G-code; the selected printer does not, for a file opened from disk. The back-transform
    // below still reads print.config(), which Plater::load_gcode() fills from the file's own
    // config block (GCodeProcessor::export_config_for_render).
    m_belt_view_enabled = gcode_result.belt_tilt_angle > 0.f;
    m_belt_angle_deg    = gcode_result.belt_tilt_angle;

    // The tool position readout shows coordinates with the precision the G-code was exported with.
    // For a file opened from disk, print.config() holds the value from its config block as well.
    m_sequential_view.marker.set_high_precision_gcode(print.config().high_precision_gcode.value);

    const bool current_top_layer_only = m_viewer.is_top_layer_only_view_range();
    const bool required_top_layer_only = get_app_config()->get_bool("seq_top_layer_only");
    if (current_top_layer_only != required_top_layer_only)
        m_viewer.toggle_top_layer_only_view_range();

    read_reduced_detail_preferences();

    // ORCA: darken the layers the preview layer slider is not scrubbed to
    m_viewer.set_dim_previous_layers(get_app_config()->get_bool("preview_dim_previous_layers"));
    m_viewer.set_dim_previous_layers_brightness(0.01f * std::stoi(get_app_config()->get("preview_dim_previous_layers_brightness")));
    m_viewer.set_translucent_filaments(get_app_config()->get_bool("preview_translucent_filaments"));
    update_ranges_colors();

    // avoid processing if called with the same gcode_result.
    // On a belt printer the toolpath geometry fed to libvgcode also depends on the
    // designed/raw view state (the back-transform is applied in convert), so the
    // same result is converted again only when that view has been toggled.
    const bool same_belt_view = !m_belt_view_enabled || m_last_belt_show_designed == m_belt_show_designed;
    if (m_last_result_id == gcode_result.id && wxGetApp().is_editor() && same_belt_view) {
        //BBS: add logs
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": the same id %1%, return directly, result %2% ") % m_last_result_id % (&gcode_result);

        m_viewer.set_tool_colors(libvgcode::convert_filament_colors(str_tool_colors));
        m_viewer.set_color_print_colors(libvgcode::convert_filament_colors(str_color_print_colors.empty() ? str_tool_colors : str_color_print_colors));
        return;
    }

    //BBS: add logs
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": gcode result %1%, new id %2%, gcode file %3% ") % (&gcode_result) % m_last_result_id % gcode_result.filename;

    // release gpu memory, if used
    reset();

    //BBS: add mutex for protection of gcode result
    wxGetApp().plater()->suppress_background_process(true);
    gcode_result.lock();
    //BBS: add safe check
    if (gcode_result.moves.size() == 0) {
        //result cleaned before slicing ,should return here
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << boost::format(": gcode result reset before, return directly!");
        gcode_result.unlock();
        wxGetApp().plater()->schedule_background_process();
        return;
    }
    m_plate_mass    = gcode_result.plate_mass;
    m_object_masses = gcode_result.object_masses;
    m_body_masses   = gcode_result.body_masses;
    m_support_masses = gcode_result.support_masses;

    // convert data from PrusaSlicer format to libvgcode format.
    // Belt printers: when the designed (upright) view is active, back-transform
    // the toolpath geometry into model/Cartesian space using the general belt
    // inverse (handles the mesh rotation, shear and axis remap). When off, the
    // raw machine-frame G-code is shown (useful for checking the transform itself).
    const bool is_belt = m_belt_view_enabled && print.config().belt_printer.value;
    Transform3d belt_inv = (is_belt && m_belt_show_designed)
        ? BeltTransformPipeline::build_gcode_back_transform(print.config()) : Transform3d::Identity();
    // Belt: move positions are stored as gcode_Z + belt_z_origin (the start G-code's
    // purge-blob advance baked into the machine-Z origin by its G92 Z0 resets). Subtract
    // that constant before the linear back-transform so every toolpath maps to the model's
    // belt coordinate. Without it the back-transform mixes the offset with the gantry-Y
    // term, leaving a per-move designed-Y error that min-corner anchoring cannot remove
    // when a bridge/keel move happens to cancel it at the bbox minimum.
    if (is_belt && m_belt_show_designed && gcode_result.belt_z_origin != 0.0f)
        belt_inv = belt_inv * Transform3d(Eigen::Translation3d(Vec3d(0.0, 0.0, -double(gcode_result.belt_z_origin))));
    const bool apply_belt = is_belt && m_belt_show_designed
        && !belt_inv.matrix().isApprox(Transform3d::Identity().matrix());
    if (apply_belt) {
        // The linear belt back-transform recovers the print's shape and orientation but not
        // the per-object placement/lift translation: the object's position on the belt, the
        // BeltSliceStrategy min-Z lift, and the centering pre-translate are applied OUTSIDE
        // build_forward_transform() (see PrintObjectSlice.cpp), so its linear inverse leaves
        // them un-undone. Uncorrected, the upright toolpaths float a fixed offset from the
        // model shell. Recover the translation generally — independent of the offset's exact
        // source or the axis remap — by anchoring the back-transformed object body onto the
        // upright model bounding box (the same space the shells render in).
        BoundingBoxf3 model_bb;
        for (const PrintObject* po : print.objects())
            for (const ModelInstance* mi : po->model_object()->instances)
                model_bb.merge(po->model_object()->instance_bounding_box(*mi));
        // Build the anchor bbox from surface toolpaths only. After the belt_z_origin
        // correction the surface back-transforms onto the model, but a few elevated
        // features (bridges/overhangs over the chevron gap) are mis-mapped by the linear
        // inverse to well outside the model body; if one becomes the bbox minimum it
        // drags the min-corner anchor by ~20mm. Drop moves that land clearly outside the
        // (correct) model bbox — a geometric filter, not a role guess.
        // Tolerance around the model bbox for outlier rejection, and the minimum fraction
        // of MOVES (by count) the clip must retain before we trust it over the full bbox.
        // Count, not bbox extent: a single far-flung outlier move (e.g. a belt-entry purge
        // that maps to y~0) inflates the full bbox so much that a size-fraction test would
        // wrongly reject the clip and re-include the outlier, dragging the min-corner anchor
        // by ~the offset. By count the clip keeps ~100% of moves here and ~0% only when the
        // object is genuinely offset from the belt entry (the real fall-back-to-full case).
        constexpr double ANCHOR_CLIP_MARGIN_MM   = 10.0;
        constexpr double ANCHOR_CLIP_MIN_KEEP    = 0.5;
        BoundingBoxf3 tp_bb_clip, tp_bb_full;
        size_t n_filtered = 0, n_clip = 0;
        const double y_lo = model_bb.defined ? model_bb.min.y() - ANCHOR_CLIP_MARGIN_MM : -1e30;
        const double y_hi = model_bb.defined ? model_bb.max.y() + ANCHOR_CLIP_MARGIN_MM :  1e30;
        // The anchor aligns the toolpath body onto the object-only model bbox, so it must be
        // built from OBJECT-body toolpaths only. Support, skirt, brim and wipe-tower extrusions
        // are not part of the model mesh and extend past it (support especially reaches well
        // beyond the object on a belt), so including them drags tp_bb.min and shifts the whole
        // back-transformed g-code off the mesh — but only when those features are present. That
        // is the "g-code shifts vs mesh as soon as supports are enabled" bug. Filter them out.
        auto is_object_body = [](ExtrusionRole r) {
            return r != erSupportMaterial && r != erSupportMaterialInterface
                && r != erSupportTransition
                && r != erSkirt && r != erBrim && r != erWipeTower;
        };
        auto accumulate = [&](bool body_only) {
            tp_bb_clip = BoundingBoxf3();
            tp_bb_full = BoundingBoxf3();
            n_filtered = 0;
            n_clip     = 0;
            for (const GCodeProcessorResult::MoveVertex& mv : gcode_result.moves)
                if (mv.type == EMoveType::Extrude && mv.layer_id >= 1 // skip layer-0 prime/skirt
                    && (!body_only || is_object_body(mv.extrusion_role))) {
                    ++n_filtered;
                    const Vec3d p = belt_inv * mv.position.cast<double>();
                    tp_bb_full.merge(p);
                    if (p.y() >= y_lo && p.y() <= y_hi) {
                        tp_bb_clip.merge(p);
                        ++n_clip;
                    }
                }
        };
        accumulate(/*body_only=*/true);
        // Fallback: a plate with no object-body extrusions above layer 0 (e.g. a
        // support-only object) would leave tp_bb undefined and silently skip the
        // anchor. Re-accumulate over ALL extrude moves so the min-corner anchor is
        // still computed rather than letting the preview float by the placement offset.
        if (n_filtered == 0)
            accumulate(/*body_only=*/false);
        // Use the clipped bbox when it still holds the bulk of the moves (outliers removed).
        // If the object sits far from the belt entry the toolpaths are grossly offset and the
        // clip drops most of them — fall back to the full bbox so the min-corner anchor still
        // recovers that gross translation rather than breaking.
        const BoundingBoxf3& tp_bb =
            (tp_bb_clip.defined && n_filtered > 0 &&
             double(n_clip) >= ANCHOR_CLIP_MIN_KEEP * double(n_filtered)) ? tp_bb_clip : tp_bb_full;
        if (model_bb.defined && tp_bb.defined) {
            // Anchor the back-transformed toolpath body onto the upright model bbox by
            // its MIN corner. (Center anchoring was tried and regressed when the toolpath
            // and model bounding boxes differ in extent.) With the belt_z_origin
            // correction above and the outlier-robust bbox below, the surface overlaps the
            // shell to well under a millimetre when the object is at the belt entry; an
            // object placed elsewhere in global-rotation mode still carries the placement
            // translation, which this min-corner step recovers.
            const Vec3d d = model_bb.min - tp_bb.min;
            belt_inv = Transform3d(Eigen::Translation3d(d)) * belt_inv;
        }
        // The masses into the toolpaths' frame.
        m_plate_mass.transform(belt_inv);
        for (std::vector<GCodeProcessorResult::ObjectMass>* masses : { &m_object_masses, &m_body_masses, &m_support_masses })
            for (GCodeProcessorResult::ObjectMass& mass : *masses)
                mass.transform(belt_inv);
    }
    libvgcode::GCodeInputData data = libvgcode::convert(gcode_result, str_tool_colors, str_color_print_colors, m_viewer,
        apply_belt ? &belt_inv : nullptr);
    // back through the view, then through what BeltKinematics::to_machine() did to the slicer's coordinates
    m_view_to_plate = Transform3d(Eigen::Translation3d(-print.get_plate_origin()));
    if (apply_belt)
        m_view_to_plate = m_view_to_plate * belt_inv.inverse();
    if (print.config().belt_printer.value)
        m_view_to_plate = BeltTransformPipeline::build_forward_transform(print.config()) * BeltTransformPipeline::build_gcode_back_transform(print.config()) *
            Eigen::Translation3d(0.0, 0.0, -double(gcode_result.belt_z_origin)) * m_view_to_plate;
    // ORCA Tilt the marker to the layer normal of the designed belt view
    Vec3d nozzle_axis = Vec3d::UnitZ();
    if (apply_belt)
        nozzle_axis = BeltTransformPipeline::build_rotation_matrix(print.config()).row(2).transpose();
    m_sequential_view.marker.set_nozzle_axis(nozzle_axis);
    data.layer_up = libvgcode::convert(Vec3f(nozzle_axis.cast<float>()));

//#define ENABLE_DATA_EXPORT 1
//#if ENABLE_DATA_EXPORT
//    auto extrusion_role_to_string = [](libvgcode::EGCodeExtrusionRole role) {
//        switch (role) {
//        case libvgcode::EGCodeExtrusionRole::None:                     { return "EGCodeExtrusionRole::None"; }
//        case libvgcode::EGCodeExtrusionRole::Perimeter:                { return "EGCodeExtrusionRole::Perimeter"; }
//        case libvgcode::EGCodeExtrusionRole::ExternalPerimeter:        { return "EGCodeExtrusionRole::ExternalPerimeter"; }
//        case libvgcode::EGCodeExtrusionRole::OverhangPerimeter:        { return "EGCodeExtrusionRole::OverhangPerimeter"; }
//        case libvgcode::EGCodeExtrusionRole::InternalInfill:           { return "EGCodeExtrusionRole::InternalInfill"; }
//        case libvgcode::EGCodeExtrusionRole::SolidInfill:              { return "EGCodeExtrusionRole::SolidInfill"; }
//        case libvgcode::EGCodeExtrusionRole::TopSolidInfill:           { return "EGCodeExtrusionRole::TopSolidInfill"; }
//        case libvgcode::EGCodeExtrusionRole::Ironing:                  { return "EGCodeExtrusionRole::Ironing"; }
//        case libvgcode::EGCodeExtrusionRole::BridgeInfill:             { return "EGCodeExtrusionRole::BridgeInfill"; }
//        case libvgcode::EGCodeExtrusionRole::GapFill:                  { return "EGCodeExtrusionRole::GapFill"; }
//        case libvgcode::EGCodeExtrusionRole::Skirt:                    { return "EGCodeExtrusionRole::Skirt"; }
//        case libvgcode::EGCodeExtrusionRole::SupportMaterial:          { return "EGCodeExtrusionRole::SupportMaterial"; }
//        case libvgcode::EGCodeExtrusionRole::SupportMaterialInterface: { return "EGCodeExtrusionRole::SupportMaterialInterface"; }
//        case libvgcode::EGCodeExtrusionRole::WipeTower:                { return "EGCodeExtrusionRole::WipeTower"; }
//        case libvgcode::EGCodeExtrusionRole::Custom:                   { return "EGCodeExtrusionRole::Custom"; }
//        case libvgcode::EGCodeExtrusionRole::COUNT:                    { return "EGCodeExtrusionRole::COUNT"; }
//        }
//    };
//
//    auto move_type_to_string = [](libvgcode::EMoveType type) {
//        switch (type) {
//        case libvgcode::EMoveType::Noop:        { return "EMoveType::Noop"; }
//        case libvgcode::EMoveType::Retract:     { return "EMoveType::Retract"; }
//        case libvgcode::EMoveType::Unretract:   { return "EMoveType::Unretract"; }
//        case libvgcode::EMoveType::Seam:        { return "EMoveType::Seam"; }
//        case libvgcode::EMoveType::ToolChange:  { return "EMoveType::ToolChange"; }
//        case libvgcode::EMoveType::ColorChange: { return "EMoveType::ColorChange"; }
//        case libvgcode::EMoveType::PausePrint:  { return "EMoveType::PausePrint"; }
//        case libvgcode::EMoveType::CustomGCode: { return "EMoveType::CustomGCode"; }
//        case libvgcode::EMoveType::Travel:      { return "EMoveType::Travel"; }
//        case libvgcode::EMoveType::Wipe:        { return "EMoveType::Wipe"; }
//        case libvgcode::EMoveType::Extrude:     { return "EMoveType::Extrude"; }
//        case libvgcode::EMoveType::COUNT:       { return "EMoveType::COUNT"; }
//        }
//    };
//
//    FilePtr out{ boost::nowide::fopen("C:/prusa/slicer/test_output/spe1872/test.data", "wb") };
//    if (out.f != nullptr) {
//        const uint32_t vertices_count = static_cast<uint32_t>(data.vertices.size());
//        fwrite((void*)&vertices_count, 1, sizeof(uint32_t), out.f);
//        for (const libvgcode::PathVertex& v : data.vertices) {
//            fwrite((void*)&v.position[0], 1, sizeof(float), out.f);
//            fwrite((void*)&v.position[1], 1, sizeof(float), out.f);
//            fwrite((void*)&v.position[2], 1, sizeof(float), out.f);
//            fwrite((void*)&v.height, 1, sizeof(float), out.f);
//            fwrite((void*)&v.width, 1, sizeof(float), out.f);
//            fwrite((void*)&v.feedrate, 1, sizeof(float), out.f);
//            fwrite((void*)&v.actual_feedrate, 1, sizeof(float), out.f);
//            fwrite((void*)&v.mm3_per_mm, 1, sizeof(float), out.f);
//            fwrite((void*)&v.fan_speed, 1, sizeof(float), out.f);
//            fwrite((void*)&v.temperature, 1, sizeof(float), out.f);
//            fwrite((void*)&v.role, 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&v.type, 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&v.gcode_id, 1, sizeof(uint32_t), out.f);
//            fwrite((void*)&v.layer_id, 1, sizeof(uint32_t), out.f);
//            fwrite((void*)&v.extruder_id, 1, sizeof(uint32_t), out.f);
//            fwrite((void*)&v.color_id, 1, sizeof(uint32_t), out.f);
//            fwrite((void*)&v.times[0], 1, sizeof(float), out.f);
//            fwrite((void*)&v.times[1], 1, sizeof(float), out.f);
//#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
//            const float weight = v.weight;
//#else
//            const float weight = 0.0f;
//#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
//            fwrite((void*)&weight, 1, sizeof(float), out.f);
//        }
//
//        const uint8_t spiral_vase_mode = data.spiral_vase_mode ? 1 : 0;
//        fwrite((void*)&spiral_vase_mode, 1, sizeof(uint8_t), out.f);
//
//        const uint32_t tool_colors_count = static_cast<uint32_t>(data.tools_colors.size());
//        fwrite((void*)&tool_colors_count, 1, sizeof(uint32_t), out.f);
//        for (const libvgcode::Color& c : data.tools_colors) {
//            fwrite((void*)&c[0], 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&c[1], 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&c[2], 1, sizeof(uint8_t), out.f);
//        }
//
//        const uint32_t color_print_colors_count = static_cast<uint32_t>(data.color_print_colors.size());
//        fwrite((void*)&color_print_colors_count, 1, sizeof(uint32_t), out.f);
//        for (const libvgcode::Color& c : data.color_print_colors) {
//            fwrite((void*)&c[0], 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&c[1], 1, sizeof(uint8_t), out.f);
//            fwrite((void*)&c[2], 1, sizeof(uint8_t), out.f);
//        }
//    }
//#endif // ENABLE_DATA_EXPORT

    // send data to the viewer
    m_gcode_ids_sorted = std::is_sorted(data.vertices.begin(), data.vertices.end(),
        [](const libvgcode::PathVertex& a, const libvgcode::PathVertex& b) { return a.gcode_id < b.gcode_id; });
    m_viewer.reset_default_extrusion_roles_colors();
    m_viewer.load(std::move(data));

    // libvgcode labels a layer with the height its last extrusion ended at, which on a
    // tilted or a Z contoured layer can be anywhere, and the layer slider looks its labels
    // and codes up in that list assuming it increases.  Give it the layers' print Z instead.
    m_layer_print_zs = gcode_result.layer_print_zs();
    if (m_layer_print_zs.size() != m_viewer.get_layers_count())
        m_layer_print_zs.clear();

    // The solid model is cut at the heights of the layer range's ends, which bound the range only
    // if the layers never drop: printed object by object, the heights start over with each object.
    // Two layers may share a height, as layers of objects with different layer heights can.
    m_layers_z_rising = true;
    float prev_z = 0.0f;
    for (size_t i = 0; i < m_viewer.get_layers_count() && m_layers_z_rising; ++i) {
        const float z = m_viewer.get_layer_z(i);
        // a layer with no extrusion has no height
        if (z == 0.0f)
            continue;
        m_layers_z_rising = z >= prev_z;
        prev_z = z;
    }

// #if !VGCODE_ENABLE_COG_AND_TOOL_MARKERS
//     const size_t vertices_count = m_viewer.get_vertices_count();
//     m_cog.reset();
//     for (size_t i = 1; i < vertices_count; ++i) {
//         const libvgcode::PathVertex& curr = m_viewer.get_vertex_at(i);
//         if (curr.type == libvgcode::EMoveType::Extrude &&
//             curr.role != libvgcode::EGCodeExtrusionRole::Skirt &&
//             curr.role != libvgcode::EGCodeExtrusionRole::SupportMaterial &&
//             curr.role != libvgcode::EGCodeExtrusionRole::SupportMaterialInterface &&
//             curr.role != libvgcode::EGCodeExtrusionRole::WipeTower &&
//             curr.role != libvgcode::EGCodeExtrusionRole::Custom) {
//             const Vec3d curr_pos = libvgcode::convert(curr.position).cast<double>();
//             const Vec3d prev_pos = libvgcode::convert(m_viewer.get_vertex_at(i - 1).position).cast<double>();
//             m_cog.add_segment(curr_pos, prev_pos, gcode_result.filament_densities[curr.extruder_id] * curr.mm3_per_mm * (curr_pos - prev_pos).norm());
//         }
//     }
// #endif // !VGCODE_ENABLE_COG_AND_TOOL_MARKERS

    const libvgcode::AABox bbox = wxGetApp().is_gcode_viewer() ?
        m_viewer.get_bounding_box() :
        m_viewer.get_extrusion_bounding_box({
            libvgcode::EGCodeExtrusionRole::Perimeter, libvgcode::EGCodeExtrusionRole::ExternalPerimeter, libvgcode::EGCodeExtrusionRole::OverhangPerimeter,
            libvgcode::EGCodeExtrusionRole::InternalInfill, libvgcode::EGCodeExtrusionRole::SolidInfill, libvgcode::EGCodeExtrusionRole::TopSolidInfill,
            libvgcode::EGCodeExtrusionRole::Ironing, libvgcode::EGCodeExtrusionRole::BridgeInfill, libvgcode::EGCodeExtrusionRole::GapFill,
            libvgcode::EGCodeExtrusionRole::Skirt, libvgcode::EGCodeExtrusionRole::SupportMaterial, libvgcode::EGCodeExtrusionRole::SupportMaterialInterface,
            libvgcode::EGCodeExtrusionRole::WipeTower,
            // ORCA
            libvgcode::EGCodeExtrusionRole::BottomSurface, libvgcode::EGCodeExtrusionRole::InternalBridgeInfill, libvgcode::EGCodeExtrusionRole::Brim,
            libvgcode::EGCodeExtrusionRole::SupportTransition, libvgcode::EGCodeExtrusionRole::Mixed
            });
    m_paths_bounding_box = BoundingBoxf3(libvgcode::convert(bbox[0]).cast<double>(), libvgcode::convert(bbox[1]).cast<double>());
    m_max_bounding_box = m_paths_bounding_box;

    if (wxGetApp().is_editor()) {
        if (is_belt) {
            // The moves are machine-frame coordinates (Z is belt travel), so the per-move
            // test inside all_paths_inside() can never pass on a belt. Judge the
            // back-transformed box instead, with room for the designed view's min-corner
            // anchor, which is only accurate to a fraction of a millimetre.
            BoundingBoxf3 bed = wxGetApp().plater()->build_volume().bounding_volume();
            bed.offset(1.);
            BuildVolume::open_edge(bed, BeltTransformPipeline::infinite_axis_edge(print.config()));
            m_contained_in_bed = !m_paths_bounding_box.defined || (bed.contains(m_paths_bounding_box.min) && bed.contains(m_paths_bounding_box.max));
        } else
            m_contained_in_bed = wxGetApp().plater()->build_volume().all_paths_inside(gcode_result, m_paths_bounding_box);
    }

    m_extruders_count = gcode_result.filaments_count;

    //BBS: move the id to the end of reset
    m_last_result_id = gcode_result.id;
    m_last_belt_show_designed = m_belt_show_designed;
    m_gcode_result = &gcode_result;
    // Orca: Rebuild the selector from parsed metadata instead of the live preset, which may have
    // changed since this G-code was generated or may not describe an imported file.
    m_has_overhang_metadata = gcode_result.has_overhang_metadata;
    update_by_mode(mode);
    m_move_type_counts.fill(0);
    for (auto& move_type_times : m_move_type_times)
        move_type_times.fill(0.0f);
    m_move_type_distances.fill(0.0f);
    for (const GCodeProcessorResult::MoveVertex& move : gcode_result.moves) {
        if (move.internal_only)
            continue;

        const size_t move_type = static_cast<size_t>(move.type);
        if (move_type < m_move_type_counts.size()) {
            ++m_move_type_counts[move_type];
            for (size_t mode = 0; mode < move.time.size(); ++mode)
                m_move_type_times[move_type][mode] += move.time[mode];
            if (move.type == EMoveType::Retract || move.type == EMoveType::Unretract)
                m_move_type_distances[move_type] += std::fabs(move.delta_extruder);
            else
                m_move_type_distances[move_type] += move.travel_dist;
        }
    }
    m_only_gcode_in_preview = only_gcode;

    m_sequential_view.gcode_window.load_gcode(gcode_result.filename, gcode_result.lines_ends);

    //BBS: add only gcode mode
    //if (wxGetApp().is_gcode_viewer())
    if (m_only_gcode_in_preview)
        m_custom_gcode_per_print_z = gcode_result.custom_gcode_per_print_z;

    m_max_print_height = gcode_result.printable_height;
    m_machine_frame_transform_active = gcode_result.machine_frame_transform_active;
    m_z_offset = gcode_result.z_offset;


    // load_toolpaths(gcode_result, build_volume, exclude_bounding_box);
    
    // ORCA: Apply the default view type now that we know how many tools the G-code actually uses.
    const bool flowrate_calib = print.calib_mode() == CalibMode::Calib_None && wxGetApp().plater()->is_flowrate_calib();
    apply_default_view_type(calibration_view_type(flowrate_calib ? CalibMode::Calib_Flow_Rate : print.calib_mode()));

    // BBS: data for rendering color arrangement recommendation
    m_nozzle_nums = print.config().option<ConfigOptionFloats>("nozzle_diameter")->values.size();
    // the shell drag mode hides the infill only where the profile covers it: with no top or bottom
    // shell, or no walls, the infill is the surface. Per-object settings are not consulted.
    const PrintRegionConfig& region = print.default_region_config();
    m_reduced_detail_hides_infill = region.top_shell_layers.value > 0 && region.bottom_shell_layers.value > 0 && region.wall_loops.value > 0;
    m_viewer.set_reduced_detail_hide_infill(m_reduced_detail_hides_infill);
    // Show the filament group, which has a left and a right nozzle, only for two tools that the map assigns and no
    // lanes fix.
    if (!print.filament_map_assigns_tools() || !configured_lane_feeds(print.config()).empty() || m_nozzle_nums != 2)
        m_nozzle_nums = 1;
    std::vector<int>         filament_maps = print.get_filament_maps();
    std::vector<std::string> color_opt     = print.config().option<ConfigOptionStrings>("filament_colour")->values;
    std::vector<std::string> type_opt      = print.config().option<ConfigOptionStrings>("filament_type")->values;
    std::vector<unsigned char> support_filament_opt = print.config().option<ConfigOptionBools>("filament_is_support")->values;
    for (auto extruder_id : m_viewer.get_used_extruders_ids()) {
        if (filament_maps[extruder_id] == 1) {
            m_left_extruder_filament.push_back({type_opt[extruder_id], color_opt[extruder_id], extruder_id, (bool)(support_filament_opt[extruder_id])});
        } else {
            m_right_extruder_filament.push_back({type_opt[extruder_id], color_opt[extruder_id], extruder_id, (bool)(support_filament_opt[extruder_id])});
        }
    }

    m_settings_ids = gcode_result.settings_ids;
    m_filament_diameters = gcode_result.filament_diameters;
    m_filament_densities = gcode_result.filament_densities;
    m_sequential_view.m_show_marker = false;

    //BBS: always load shell at preview
    /*if (wxGetApp().is_editor())
    {
        load_shells(print);
    }
    else {*/
    //BBS: add only gcode mode
    // When the file's own settings were loaded into the presets, the bed already is the file's, with the
    // model and texture of a user or custom printer too, which the lookup below cannot resolve.
    if (m_only_gcode_in_preview && !wxGetApp().plater()->gcode_settings_loaded()) {
        Pointfs printable_area;
        //BBS: add bed exclude area
        Pointfs bed_exclude_area = Pointfs();
        Pointfs wrapping_exclude_area = Pointfs();
        std::vector<Pointfs> extruder_areas;
        std::vector<double> extruder_heights;
        std::string texture;
        std::string model;

        if (!gcode_result.printable_area.empty()) {
            // bed shape detected in the gcode
            printable_area = gcode_result.printable_area;
            const auto bundle = wxGetApp().preset_bundle;
            if (bundle != nullptr && !m_settings_ids.printer.empty()) {
                const Preset* preset = bundle->printers.find_preset(m_settings_ids.printer);
                if (preset != nullptr) {
                    model = PresetUtils::system_printer_bed_model(*preset);
                    texture = PresetUtils::system_printer_bed_texture(*preset);
                }
            }

            //BBS: add bed exclude area
            if (!gcode_result.bed_exclude_area.empty())
                bed_exclude_area = gcode_result.bed_exclude_area;

            if (!gcode_result.wrapping_exclude_area.empty())
                wrapping_exclude_area = gcode_result.wrapping_exclude_area;

            if (!gcode_result.extruder_areas.empty())
                extruder_areas = gcode_result.extruder_areas;
            if (!gcode_result.extruder_heights.empty())
                extruder_heights = gcode_result.extruder_heights;

            wxGetApp().plater()->set_bed_shape(printable_area, bed_exclude_area, wrapping_exclude_area, gcode_result.printable_height, extruder_areas, extruder_heights, texture, model, gcode_result.printable_area.empty());
        }
        /*else {
            // adjust printbed size in dependence of toolpaths bbox
            const double margin = 10.0;
            const Vec2d min(m_paths_bounding_box.min.x() - margin, m_paths_bounding_box.min.y() - margin);
            const Vec2d max(m_paths_bounding_box.max.x() + margin, m_paths_bounding_box.max.y() + margin);

            const Vec2d size = max - min;
            printable_area = {
                { min.x(), min.y() },
                { max.x(), min.y() },
                { max.x(), min.y() + 0.442265 * size.y()},
                { max.x() - 10.0, min.y() + 0.4711325 * size.y()},
                { max.x() + 10.0, min.y() + 0.5288675 * size.y()},
                { max.x(), min.y() + 0.557735 * size.y()},
                { max.x(), max.y() },
                { min.x() + 0.557735 * size.x(), max.y()},
                { min.x() + 0.5288675 * size.x(), max.y() - 10.0},
                { min.x() + 0.4711325 * size.x(), max.y() + 10.0},
                { min.x() + 0.442265 * size.x(), max.y()},
                { min.x(), max.y() } };
        }*/
    }

    m_print_statistics = gcode_result.print_statistics;

    PrintEstimatedStatistics::ETimeMode time_mode = convert(m_viewer.get_time_mode());
    if (m_viewer.get_time_mode() != libvgcode::ETimeMode::Normal) {
        const float time = m_print_statistics.modes[static_cast<size_t>(time_mode)].time;
        if (time == 0.0f ||
            get_short_time_dhms(time) == get_short_time_dhms(m_print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time))
            m_viewer.set_time_mode(libvgcode::convert(PrintEstimatedStatistics::ETimeMode::Normal));
    }

    bool only_gcode_3mf = false;
    PartPlate* current_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    bool current_has_print_instances = current_plate->has_printable_instances();
    if (current_plate->is_slice_result_valid() && wxGetApp().model().objects.empty() && !current_has_print_instances)
        only_gcode_3mf = true;
    m_layers_slider->set_menu_enable(!(only_gcode || only_gcode_3mf));
    m_moves_slider->set_menu_enable(!(only_gcode || only_gcode_3mf));
    m_layers_slider->set_as_dirty();
    m_moves_slider->set_as_dirty();

    //BBS
    m_conflict_result = gcode_result.conflict_result;
    if (m_conflict_result) { m_conflict_result.value().layer = m_viewer.get_layer_id_at(static_cast<float>(m_conflict_result.value()._height)); }

    m_gcode_check_result = gcode_result.gcode_check_result;

    filament_printable_reuslt = gcode_result.filament_printable_reuslt;
    //BBS: add mutex for protection of gcode result
    gcode_result.unlock();
    wxGetApp().plater()->schedule_background_process();
}

void GCodeViewer::load_as_preview(libvgcode::GCodeInputData&& data)
{
    m_loaded_as_preview = true;
    m_plate_mass = {};
    m_object_masses.clear();
    m_body_masses.clear();
    m_support_masses.clear();

    m_move_type_counts.fill(0);
    for (auto& move_type_times : m_move_type_times)
        move_type_times.fill(0.0f);
    m_move_type_distances.fill(0.0f);
    const size_t normal_time_mode_idx = static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal);
    for (size_t i = 0; i < data.vertices.size(); ++i) {
        const libvgcode::PathVertex& vertex = data.vertices[i];
        const size_t move_type = static_cast<size_t>(vertex.type);
        if (move_type < m_move_type_counts.size()) {
            ++m_move_type_counts[move_type];
            for (size_t mode = 0; mode < vertex.times.size(); ++mode)
                m_move_type_times[move_type][mode] += vertex.times[mode];
            if (vertex.type == libvgcode::EMoveType::Retract || vertex.type == libvgcode::EMoveType::Unretract) {
                m_move_type_distances[move_type] += std::fabs(vertex.feedrate) * vertex.times[normal_time_mode_idx];
            } else if (i > 0) {
                const float dx = vertex.position[0] - data.vertices[i - 1].position[0];
                const float dy = vertex.position[1] - data.vertices[i - 1].position[1];
                const float dz = vertex.position[2] - data.vertices[i - 1].position[2];
                m_move_type_distances[move_type] += std::sqrt(dx * dx + dy * dy + dz * dz);
            }
        }
    }

    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::Skirt,                    { 127, 255, 127 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::ExternalPerimeter,        { 255, 255, 0 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::SupportMaterial,          { 127, 255, 127 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::SupportMaterialInterface, { 127, 255, 127 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::InternalInfill,           { 255, 127, 127 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::SolidInfill,              { 255, 127, 127 });
    m_viewer.set_extrusion_role_color(libvgcode::EGCodeExtrusionRole::WipeTower,                { 127, 255, 127 });
    m_viewer.load(std::move(data));

    const libvgcode::AABox bbox = m_viewer.get_extrusion_bounding_box();
    const BoundingBoxf3 paths_bounding_box(libvgcode::convert(bbox[0]).cast<double>(), libvgcode::convert(bbox[1]).cast<double>());
    m_contained_in_bed = wxGetApp().plater()->build_volume().all_paths_inside(GCodeProcessorResult(), paths_bounding_box);
}

void GCodeViewer::update_shells_color_by_extruder(const DynamicPrintConfig *config)
{
    if (config != nullptr)
        m_shells.volumes.update_colors_by_extruder(config, false);
}

void GCodeViewer::set_shell_transparency(float alpha) { m_shells.volumes.set_transparency(alpha); }

//BBS: always load shell at preview
void GCodeViewer::reset_shell()
{
    m_shells.volumes.clear();
    m_shells.flat_face_normal_z.clear();
    m_shells.print_id = -1;
    m_shells.with_wipe_tower = false;
    m_shell_bounding_box = BoundingBoxf3();
}

void GCodeViewer::reset()
{
    //BBS: should also reset the result id
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": current result id %1% ")%m_last_result_id;
    m_last_result_id = -1;
    m_gcode_result = nullptr;
    m_has_overhang_metadata = false;
    m_layer_print_zs.clear();
    //BBS: add only gcode mode
    m_only_gcode_in_preview = false;

    m_viewer.reset();

    m_paths_bounding_box = BoundingBoxf3();
    m_max_bounding_box = BoundingBoxf3();
    m_max_print_height = 0.0f;
    m_machine_frame_transform_active = false;
    m_z_offset = 0.0f;
    m_extruders_count = 0;
    m_filament_diameters = std::vector<float>();
    m_filament_densities = std::vector<float>();
    m_move_type_counts.fill(0);
    for (auto& move_type_times : m_move_type_times)
        move_type_times.fill(0.0f);
    m_move_type_distances.fill(0.0f);
    m_print_statistics.reset();
    m_custom_gcode_per_print_z = std::vector<CustomGCode::Item>();
    m_plate_mass = {};
    m_object_masses.clear();
    m_body_masses.clear();
    m_support_masses.clear();
    m_left_extruder_filament.clear();
    m_right_extruder_filament.clear();
    m_sequential_view.gcode_window.reset();
    m_contained_in_bed = true;
}

// IDEX/IQEX: resolve where every secondary carriage marker sits, relative to the primary,
// for one (printer preset, active mode, plate bed) triple. This parses the mode string
// several times over and rebuilds the zone grid, and every one of its inputs is preset or
// plate state, so render_scene() runs it only when GCodeViewer::ImexMarkerKey changes and replays
// the returned plan on all the frames in between.
//
// `mode` is already resolved (the plate's mode beats the process preset). An empty
// `carriages` list means "no secondary markers for this configuration" — IMEX off in this
// mode, firmware-managed zones, or a mode whose roster has no zone-owning secondary.
GCodeViewer::ImexMarkerPlan GCodeViewer::resolve_imex_marker_plan(const DynamicPrintConfig& printer_cfg,
                                                                  const std::string&        mode,
                                                                  const BoundingBoxf&       bed_extents)
{
    ImexMarkerPlan plan;

    // Firmware-managed-zones centers the slice at bed origin, so prim_pos
    // and the preview toolpaths sit in a shifted frame relative to the
    // plate-local bed bounds the zone math uses. Computing secondaries here
    // would place them off-bed. The firmware physically fans the centered
    // toolpath out into the zones, so the centered preview with no
    // secondaries is the honest representation.
    if (imex_cfg_bool(printer_cfg, "imex_firmware_managed_zones"))
        return plan;
    if (mode.empty() || mode == kImexPrimaryMode)
        return plan;

    // Only the gantry grouping and the mirror axis are decided here; the zone grid itself comes
    // from compute_imex_zone_layout() below, which reads the same keys through the same accessor.
    const int tools_per_gantry = std::max(1, imex_cfg_int(printer_cfg, "imex_tools_per_gantry"));
    plan.box_wx = (float)imex_cfg_float(printer_cfg, "imex_nozzle_clearance_x");
    plan.box_wy = (float)imex_cfg_float(printer_cfg, "imex_nozzle_clearance_y");

    // Parse "idx:P/C/M" via shared helpers — matches PartPlate::calc_imex_zones.
    // The role travels as an ImexRole all the way to the marker placement
    // below; there is no int encoding in between, so a role added to the enum
    // cannot silently fall into the "not Mirror, therefore Copy" branch.
    int pri_tool = -1;
    std::vector<int> sec_tool_ids;
    std::map<int, ImexRole> sec_tool_roles; // tool_id -> Copy or Mirror
    std::set<int>     sec_aggregated;  // representatives standing in for a whole gantry
    {
        // Same lookup rule as PartPlate's zones and ghosts, and as the slicer:
        // an unresolved mode, and a mode the tools array is too short to cover,
        // both come back empty and leave the marker roster empty.
        const std::string entry = find_imex_mode(printer_cfg, mode).active_tools;
        pri_tool = imex_primary_tool_for_mode(entry);
        // Aggregate per gantry via the same source of truth as PartPlate's
        // zone/ghost aggregation: in Span modes only one tool prints per
        // zone at a time, so a non-primary gantry collapses to one
        // representative marker. Non-Span gantries keep per-tool markers.
        const ImexGantryGrouping grouping =
            group_imex_active_tools_by_gantry(entry, tools_per_gantry);
        auto add_tool = [&](int phys_idx, ImexRole role, bool aggregated) {
            if (phys_idx < 0 || phys_idx == pri_tool) return;
            // Only Copy and Mirror print in a zone of their own, so only they
            // get a marker. Exhaustive with no default so -Wswitch makes a new
            // role answer "does this carriage get its own marker?" rather than
            // defaulting into a Copy-shaped one.
            switch (role) {
            case ImexRole::Copy:
            case ImexRole::Mirror:
                break;
            case ImexRole::Primary:  // not a secondary carriage
            case ImexRole::Span:     // rides in the primary's zone
                return;
            }
            sec_tool_roles[phys_idx] = role;
            sec_tool_ids.push_back(phys_idx);
            if (aggregated) sec_aggregated.insert(phys_idx);
        };
        // Out-of-grid tool indices (a stale mode string carried over from a
        // printer with more tools) are handled inconsistently by the code we
        // must agree with: compute_imex_zone_layout drops them, so they own no
        // zone, while calc_imex_ghosts still bakes a ghost for them. No single
        // policy matches both, so the marker roster is left exactly as it was
        // and such a tool simply falls back to the first zone below. Clamping
        // pri_tool instead is a trap: the -1 sentinel truncates to gantry 0 in
        // imex_mirror_axis_for and flips the marker to the opposite mirror
        // axis from the ghost. It is also why the layout's own `primary_head`
        // cannot stand in for `pri_tool` here — the layout reports -1 for an
        // off-grid primary, this roster has to keep the authored index.
        for (const auto& grp : grouping.groups) {
            // Markers: an aggregated non-primary gantry shows only its rep.
            if (grp.aggregate && grp.gantry_index != grouping.primary_gantry)
                add_tool(grp.representative_phys, grp.representative_role, true);
            else
                for (const auto& [phys_idx, role] : grp.tools)
                    add_tool(phys_idx, role, false);
        }
    }
    const int sec_count = (int)sec_tool_ids.size();
    if (sec_count == 0)
        return plan;

    // The zone grid is not re-derived here: this is the same call
    // PartPlate::calc_imex_zones() makes, with the same printer config and the
    // same bed extents, so the preview and the plate cannot place a tool
    // differently for the same mode. The T0-corner flips, the active
    // column/row sets and the zone pitch all live inside the library; the
    // markers need nothing from it but `head_zone_centers`.
    // `mode` is already resolved (per-plate mode beats the process preset),
    // so it goes in as the plate mode with no process fallback.
    const ImexZoneLayout zone_layout =
        compute_imex_zone_layout(printer_cfg, mode, std::string(), bed_extents);

    // Centre of zone (0,0), the fallback for any head the layout gave no zone —
    // a mode string naming a tool outside this printer's grid. Zone indices are
    // dense, so the lowest centre on each axis IS zone 0's. An empty layout
    // means one undivided zone, whose centre is the bed's.
    Vec2d zone0_center = bed_extents.center();
    if (!zone_layout.head_zone_centers.empty()) {
        zone0_center = zone_layout.head_zone_centers.begin()->second;
        for (const auto& head_center : zone_layout.head_zone_centers) {
            zone0_center.x() = std::min(zone0_center.x(), head_center.second.x());
            zone0_center.y() = std::min(zone0_center.y(), head_center.second.y());
        }
    }
    auto zone_center_of = [&](int tid) -> Vec2d {
        auto it = zone_layout.head_zone_centers.find(tid);
        return (it == zone_layout.head_zone_centers.end()) ? zone0_center : it->second;
    };
    const Vec2d pri_center = zone_center_of(pri_tool);

    // An aggregated gantry's zone is a full-X row strip with no column of its
    // own, so its marker tracks primary's X. calc_imex_ghosts() reaches the same
    // zero X offset by putting both frames on the bed centreline; for a single
    // marker, pinning the centre says it directly.
    auto sec_center_of = [&](int tid) -> Vec2d {
        Vec2d c = zone_center_of(tid);
        if (sec_aggregated.count(tid))
            c.x() = pri_center.x();
        return c;
    };

    // Primary carriage box: seeded from whether primary holds the leftmost zone
    // column, then turned by any secondary sitting to one side of it.
    plan.pri_box_offset_x = (pri_center.x() <= zone0_center.x()) ? 0.0f : -plan.box_wx;
    plan.pri_box_offset_y = -plan.box_wy;
    for (int i = 0; i < sec_count; ++i) {
        const Vec2d sc = sec_center_of(sec_tool_ids[i]);
        if      (sc.x() > pri_center.x()) { plan.pri_box_offset_x = 0.0f;         }
        else if (sc.x() < pri_center.x()) { plan.pri_box_offset_x = -plan.box_wx; }
        if      (sc.y() > pri_center.y()) { plan.pri_box_offset_y = 0.0f;         }
        else if (sc.y() < pri_center.y()) { plan.pri_box_offset_y = -plan.box_wy; }
    }

    plan.pri_head = pri_tool;
    plan.carriages.reserve(sec_count);
    for (int i = 0; i < sec_count; ++i) {
        const int   sec_tool   = sec_tool_ids[i];
        const Vec2d sec_center = sec_center_of(sec_tool);
        const ImexRole sec_role = sec_tool_roles[sec_tool];

        // A carriage stays inside its own zone; a Mirror reflects its
        // zone-relative offset about that zone's centerline, on the axis of the
        // boundary it shares with primary — the same rule the ghosts use:
        //   Copy                  → tracks primary on both axes.
        //   Mirror, same gantry   → reflect X (zones sit side by side).
        //   Mirror, other gantry  → reflect Y (zones sit front-to-back); X
        //                           tracks primary, since the part off that
        //                           gantry is a Y-reflection of the tool
        //                           directly behind it.
        // The axis comes from the shared helper, so the markers can never drift
        // out of step with the plate ghosts.
        const bool is_mirror    = (sec_role == ImexRole::Mirror);
        const bool cross_gantry = imex_mirror_axis_for(pri_tool, sec_tool,
                                                       tools_per_gantry) == ImexMirrorAxis::Y;

        // Tracking an axis translates by the gap between the two zone centres.
        // Mirroring it reflects primary about the midpoint of those centres —
        // the zones being equal-sized, that midpoint is the boundary between
        // them, so the carriage still lands inside its own zone. Both are a
        // single term applied to the live primary position each frame:
        // `term - pos` when mirrored, `pos + term` when tracked.
        ImexMarkerPlan::Carriage carriage;
        carriage.phys_head = sec_tool;
        carriage.mirror_x = is_mirror && !cross_gantry;
        carriage.mirror_y = is_mirror &&  cross_gantry;
        carriage.x_term   = carriage.mirror_x ? (float)(sec_center.x() + pri_center.x())
                                              : (float)(sec_center.x() - pri_center.x());
        carriage.y_term   = carriage.mirror_y ? (float)(sec_center.y() + pri_center.y())
                                              : (float)(sec_center.y() - pri_center.y());

        // The box shows the side a toolhead could COLLIDE from, not merely which
        // way its body hangs. Tools sharing a gantry share an X rail and can
        // actually run into each other, and only in a same-gantry (X-axis) mirror
        // do they converge — so that is the one case where the secondary's box
        // flips to face the primary. Tools on different gantries cannot collide
        // in X at all, so a cross-gantry mirror keeps the primary's facing, the
        // same as a Copy. Do not "fix" this to follow carriage geometry: a box on
        // the far side would point away from the only tool it can hit.
        if (is_mirror && !cross_gantry) {
            if      (sec_center.x() > pri_center.x()) carriage.box_offset_x = -plan.box_wx;
            else if (sec_center.x() < pri_center.x()) carriage.box_offset_x = 0.0f;
            else                                      carriage.box_offset_x = plan.pri_box_offset_x;
        } else {
            carriage.box_offset_x = plan.pri_box_offset_x;
        }
        // Y follows the same collision rule: face the gantry you could hit. A tool
        // on ANOTHER row faces the primary's row; a tool on the primary's OWN row
        // shares its gantry and can only hit the same other gantry, so it faces
        // wherever the primary faces. The old `else` hardcoded -imex_box_wy, which
        // happens to equal pri_box_offset_y on the rear-* layouts (primary's row
        // sits above the others, so the loop above settles on -box_wy anyway)
        // — hence a no-op there. On the front-* layouts the primary flips to 0.0f
        // and the hardcoded value pointed the same-gantry secondary away from the
        // only tools it could run into.
        if      (sec_center.y() > pri_center.y()) carriage.box_offset_y = -plan.box_wy;
        else if (sec_center.y() < pri_center.y()) carriage.box_offset_y = 0.0f;
        else                                      carriage.box_offset_y = plan.pri_box_offset_y;

        plan.carriages.push_back(carriage);
    }

    return plan;
}

//BBS: GUI refactor: add canvas width and height
void GCodeViewer::render_scene(int canvas_width, int canvas_height)
{
    glsafe(::glEnable(GL_DEPTH_TEST));
    render_shells();
    // while dragging in the solid model mode, the objects stand in for their toolpaths, cut to the
    // visible layer range; the toolpath set then holds only the range's bottom and top layers
    if (m_viewer.is_reduced_detail() && solid_model_enabled())
        render_solid_model(canvas_width, canvas_height);

    if (m_viewer.get_extrusion_roles_count() == 0)
        return;

    render_toolpaths();
    // ORCA: the markers write depth, which would hide the translucent toolpaths behind them
    if (!m_viewer.has_translucent_toolpaths())
        render_markers(canvas_width, canvas_height);
}

void GCodeViewer::render_markers(int canvas_width, int canvas_height)
{
    auto current = m_viewer.get_view_visible_range();
    auto endpoints = m_viewer.get_view_full_range();
    m_sequential_view.m_show_marker = m_sequential_view.m_show_marker || (current.back() != endpoints.back() && !m_no_render_path);
    const libvgcode::PathVertex& curr_vertex = m_viewer.get_current_vertex();
    m_sequential_view.marker.set_world_position(libvgcode::convert(curr_vertex.position));
    m_sequential_view.marker.set_z_offset(m_z_offset + 0.5f);

    // IDEX/IQEX: compute all carriage positions; update secondary nozzle markers;
    // carriage_box_draws is populated for toolhead footprint rendering after render_marker().
    // Okabe-Ito colorblind-safe palette — excludes orange (#E69F00) and sky blue (#56B4E9)
    // which are used by the bed zone fills, ensuring the markers contrast against the background.
    // It identifies the carriages in the views that colour by anything but filament; in Filament
    // view a carriage takes its own head's filament colour instead, so a marker, the ghost of
    // what it prints and the toolpaths under it all agree on what is loaded there.
    static const std::array<ColorRGBA, 4> s_carriage_colors = {{
        { 1.000f, 1.000f, 1.000f, 0.65f },   // primary      — white
        { 0.941f, 0.894f, 0.259f, 0.65f },   // secondary 1  — yellow       (#F0E442)
        { 0.835f, 0.369f, 0.000f, 0.65f },   // secondary 2  — vermilion    (#D55E00)
        { 0.800f, 0.475f, 0.655f, 0.65f },   // secondary 3  — reddish purple (#CC79A7)
    }};
    struct CarriageDraw { Vec3f pos; ColorRGBA color; float box_offset_x = 0.0f; float box_offset_y = 0.0f; };
    std::vector<CarriageDraw> carriage_box_draws;
    float imex_box_wx = 0.0f, imex_box_wy = 0.0f;
    {
        PresetBundle* preset_bundle = wxGetApp().preset_bundle;
        bool imex_active = false;
        if (preset_bundle && m_sequential_view.m_show_marker) {
            const DynamicPrintConfig& printer_cfg = preset_bundle->printers.get_edited_preset().config;
            auto* is_imex_opt = printer_cfg.opt<ConfigOptionBool>("is_imex");
            if (is_imex_opt && is_imex_opt->value) {
                const DynamicPrintConfig& process_cfg = preset_bundle->prints.get_edited_preset().config;
                auto* mode_opt = process_cfg.opt<ConfigOptionString>("imex_parallel_mode");
                std::string mode = mode_opt ? mode_opt->value : kImexPrimaryMode;
                // Per-plate mode overrides the process preset.
                PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
                PartPlate*     curr_plate = plate_list.get_curr_plate();
                if (curr_plate) {
                    // Same resolution the plate itself uses, rather than a fourth copy of it.
                    const std::string plate_mode = curr_plate->get_effective_imex_mode();
                    if (plate_mode != kImexPrimaryMode)
                        mode = plate_mode;
                }

                // Bed X and Y bounds — read from the current plate's shape, which is
                // in world/GL coordinates (same space as curr_vertex.position), and is
                // the exact same source PartPlate::calc_imex_zones() hands to the library.
                BoundingBoxf bed_extents;
                {
                    const Pointfs& plate_shape = curr_plate ? curr_plate->get_shape() : Pointfs{};
                    if (!plate_shape.empty()) {
                        bed_extents = get_extents(plate_shape);
                    } else {
                        // Fallback: use toolpath bounding box extent
                        bed_extents = BoundingBoxf(Vec2d(m_paths_bounding_box.min.x(), m_paths_bounding_box.min.y()),
                                                   Vec2d(m_paths_bounding_box.max.x(), m_paths_bounding_box.max.y()));
                    }
                }

                // Cache guard. The marker plan below is resolved from preset/plate state only,
                // so it is rebuilt when that state moves and reused otherwise — the sequential
                // slider is sticky, and re-resolving the zone layout on every frame of the rest
                // of the session showed up as a measurable per-frame cost.
                ImexMarkerKey::Plate plate;
                plate.plate_index = plate_list.get_curr_plate_index();
                plate.bed_min_x   = bed_extents.min.x();
                plate.bed_min_y   = bed_extents.min.y();
                plate.bed_max_x   = bed_extents.max.x();
                plate.bed_max_y   = bed_extents.max.y();

                const bool layout_changed = update_imex_layout_key(m_imex_marker_key.layout, &printer_cfg, mode);
                if (layout_changed || !(m_imex_marker_key.plate == plate)) {
                    m_imex_marker_key.plate = plate;
                    m_imex_marker_plan = resolve_imex_marker_plan(printer_cfg, mode, bed_extents);
                    // The carriage roster — and with it the marker count — can change with any
                    // of those inputs, so drop the markers and let the lazy init below rebuild
                    // them. Their colours are restamped every frame regardless.
                    m_sequential_view.m_imex_secondary_markers.clear();
                }

                const ImexMarkerPlan& plan      = m_imex_marker_plan;
                const int             sec_count = (int)plan.carriages.size();

                // Filament view colours the toolpaths by the filament printing them, so a
                // carriage takes its own head's filament colour there and the palette
                // everywhere else. get_imex_head_filament_color() answers UNPRINTABLE_COLOR
                // for a head it cannot resolve, which is alpha 0.5 where a filament colour
                // decodes opaque - that difference, not the black, is what distinguishes it,
                // and a head with no filament keeps the palette rather than borrowing a
                // colour that would read as a real assignment - the one point where a marker
                // and the ghost of what it prints differ, the ghost having no palette to fall
                // back to.
                //
                // The map and the pem are hoisted and each head resolved once, as
                // PartPlate::update_imex_ghost_colors() does for the ghosts: both the marker
                // and the toolhead box of a carriage want the same answer, and rebuilding it
                // per draw parses the plate's map string and rebuilds the pem vector.
                const bool color_by_filament = m_viewer.get_view_type() == libvgcode::EViewType::ColorPrint;
                std::vector<ColorRGBA> carriage_colors(sec_count + 1);
                if (sec_count > 0) {
                    const ConfigOptionInts pem       = effective_physical_extruder_map(*preset_bundle);
                    const auto             plate_map = curr_plate ? curr_plate->get_imex_head_filament_map()
                                                                  : std::map<int, int>{};
                    std::map<int, ColorRGBA> head_colors;
                    auto color_for = [&](int phys_head, size_t palette_index) {
                        const ColorRGBA fallback = s_carriage_colors[palette_index % s_carriage_colors.size()];
                        if (!color_by_filament || curr_plate == nullptr || phys_head < 0)
                            return fallback;
                        auto hc = head_colors.find(phys_head);
                        if (hc == head_colors.end())
                            hc = head_colors.emplace(phys_head,
                                     curr_plate->get_imex_head_filament_color(phys_head, pem, plate_map)).first;
                        if (hc->second == GLVolume::UNPRINTABLE_COLOR)
                            return fallback;
                        ColorRGBA c = hc->second;
                        c.a(fallback.a());   // as translucent as the palette makes them
                        return c;
                    };
                    carriage_colors[0] = color_for(plan.pri_head, 0);
                    for (int i = 0; i < sec_count; ++i)
                        carriage_colors[i + 1] = color_for(plan.carriages[i].phys_head, i + 1);
                }
                if (sec_count > 0) {
                    imex_active = true;
                    imex_box_wx = plan.box_wx;
                    imex_box_wy = plan.box_wy;

                    // Lazy init secondary nozzle markers
                    if ((int)m_sequential_view.m_imex_secondary_markers.size() != sec_count) {
                        m_sequential_view.m_imex_secondary_markers.resize(sec_count);
                        for (int i = 0; i < sec_count; ++i) {
                            m_sequential_view.m_imex_secondary_markers[i].init(m_marker_filename);
                        }
                    }
                    // Set every frame, not once at init: the view type and the filament palette
                    // both change without the marker list being rebuilt. The primary marker is
                    // one of the carriages here, so it is coloured alongside them - and restored
                    // below when no mode is active, since it is the same marker every non-IMEX
                    // preview draws.
                    m_sequential_view.marker.set_color(carriage_colors[0]);
                    for (int i = 0; i < sec_count; ++i)
                        m_sequential_view.m_imex_secondary_markers[i].set_color(carriage_colors[i + 1]);

                    const Vec3f prim_pos = libvgcode::convert(curr_vertex.position);
                    carriage_box_draws.push_back({ prim_pos, carriage_colors[0],
                                                   plan.pri_box_offset_x, plan.pri_box_offset_y });

                    for (int i = 0; i < sec_count; ++i) {
                        const ImexMarkerPlan::Carriage& carriage = plan.carriages[i];
                        // Tracking an axis translates the primary by the gap between the two
                        // zone centres; mirroring reflects it about the midpoint of those
                        // centres — the zones being equal-sized, that midpoint is the boundary
                        // between them, so the carriage still lands inside its own zone. Which
                        // axis does which, and both terms, come from resolve_imex_marker_plan().
                        const Vec3f sec_pos{ carriage.mirror_x ? carriage.x_term - prim_pos.x()
                                                               : prim_pos.x() + carriage.x_term,
                                             carriage.mirror_y ? carriage.y_term - prim_pos.y()
                                                               : prim_pos.y() + carriage.y_term,
                                             prim_pos.z() };
                        m_sequential_view.m_imex_secondary_markers[i].set_world_position(sec_pos);
                        m_sequential_view.m_imex_secondary_markers[i].set_z_offset(m_z_offset + 0.5f);
                        m_sequential_view.m_imex_secondary_markers[i].set_nozzle_axis(m_sequential_view.marker.get_nozzle_axis());
                        carriage_box_draws.push_back({
                            sec_pos, carriage_colors[i + 1],
                            carriage.box_offset_x, carriage.box_offset_y });
                    }
                }
            }
        }
        if (!imex_active) {
            m_sequential_view.m_imex_secondary_markers.clear();
            // The primary marker is the one every preview draws, so the carriage colour it may
            // have been given has to come back off when no parallel mode is active.
            m_sequential_view.marker.set_color(SequentialView::Marker::default_color());
        }
    }
    m_sequential_view.render_marker(!m_no_render_path, canvas_width, sequential_view_height(canvas_height), m_viewer.get_view_type());

    // IDEX/IQEX: render toolhead footprint boxes for each active carriage.
    // Each box is imex_nozzle_clearance_x × imex_nozzle_clearance_y, sitting above the nozzle tip.
    // Hidden when the user toggles off "Show IDEX/IQEX Toolhead Boxes" in the View menu — gives
    // an unobstructed view of the toolpaths during sequential playback. Default-on; the absence
    // of an app_config entry is also treated as on.
    const bool show_toolhead_boxes = wxGetApp().app_config->get("show_imex_toolhead_boxes") != "false";
    if (show_toolhead_boxes && !carriage_box_draws.empty() && imex_box_wx > 0.0f && imex_box_wy > 0.0f) {
        // The mesh depends only on the two clearance dimensions, which a config edit can
        // change without a G-code reload — so rebuild it when they move (or when it has not
        // been built yet) rather than on every frame.
        // Mesh origin: nozzle at x=0, centered in Y, Z starts at nozzle tip level.
        // Per-carriage box_offset_x shifts the mesh left or right so the nozzle lands
        // at the correct (collision-side) edge.
        if (!m_imex_toolhead_box.is_initialized() ||
            m_imex_box_mesh_wx != imex_box_wx || m_imex_box_mesh_wy != imex_box_wy) {
            const float box_h = std::max(imex_box_wx, imex_box_wy);
            indexed_triangle_set its = its_make_cube((double)imex_box_wx, (double)imex_box_wy, (double)box_h);
            // No vertex pre-shifting — box_offset_x/y in the per-carriage transform
            // positions the nozzle at the correct collision-side edge.
            m_imex_toolhead_box.reset();
            m_imex_toolhead_box.init_from(its);
            m_imex_box_mesh_wx = imex_box_wx;
            m_imex_box_mesh_wy = imex_box_wy;
        }

        GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
        if (shader) {
            glsafe(::glEnable(GL_BLEND));
            glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
            shader->start_using();
            shader->set_uniform("emission_factor", 0.0f);
            const Camera& camera = wxGetApp().plater()->get_camera();
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());
            const Transform3d& view_matrix = camera.get_view_matrix();
            for (const auto& draw : carriage_box_draws) {
                const Transform3d model_matrix = Geometry::translation_transform(
                    (draw.pos + Vec3f(draw.box_offset_x, draw.box_offset_y, m_z_offset)).cast<double>());
                shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
                const Matrix3d view_normal_matrix =
                    view_matrix.matrix().block(0, 0, 3, 3) *
                    model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
                shader->set_uniform("view_normal_matrix", view_normal_matrix);
                m_imex_toolhead_box.set_color(draw.color);
                m_imex_toolhead_box.render();
            }
            shader->stop_using();
            glsafe(::glDisable(GL_BLEND));
        }
    }
}

size_t GCodeViewer::shadow_casters_signature() const
{
    size_t hash = m_viewer.get_vertices_count();
    const libvgcode::Interval& visible = m_viewer.get_view_visible_range();
    const libvgcode::Interval& layers  = m_viewer.get_layers_view_range();
    for (size_t value : { size_t(visible[0]), size_t(visible[1]), size_t(layers[0]), size_t(layers[1]) })
        boost::hash_combine(hash, value);
    for (double value : { m_paths_bounding_box.min.x(), m_paths_bounding_box.min.y(), m_paths_bounding_box.min.z(),
                          m_paths_bounding_box.max.x(), m_paths_bounding_box.max.y(), m_paths_bounding_box.max.z() })
        boost::hash_combine(hash, value);
    boost::hash_combine(hash, m_viewer.is_top_layer_only_view_range());
    // the casters are drawn from the reduced set while dragging, with the solid model in its mode
    boost::hash_combine(hash, m_viewer.is_reduced_detail());
    boost::hash_combine(hash, static_cast<int>(m_reduced_detail_mode));
    for (size_t i = 0; i < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++i)
        boost::hash_combine(hash, m_viewer.is_extrusion_role_drawn(libvgcode::EGCodeExtrusionRole(i)));
    boost::hash_combine(hash, m_viewer.is_option_visible(libvgcode::EOptionType::Travels));
    boost::hash_combine(hash, m_viewer.is_option_visible(libvgcode::EOptionType::Wipes));
    for (float value : m_clipping_plane)
        boost::hash_combine(hash, value);
    return hash;
}

void GCodeViewer::render_shadow_casters(const Transform3d& light_view_matrix, const Transform3d& light_projection_matrix, const Vec3d& light_position)
{
    if (!has_data())
        return;

    m_viewer.render_shadow_casters(
        libvgcode::convert(static_cast<Matrix4f>(light_view_matrix.matrix().cast<float>())),
        libvgcode::convert(static_cast<Matrix4f>(light_projection_matrix.matrix().cast<float>())),
        libvgcode::convert(static_cast<Vec3f>(light_position.cast<float>())));
    if (m_viewer.is_reduced_detail() && solid_model_enabled())
        render_solid_model_casters(light_view_matrix, light_projection_matrix);
}

// The stencil count that tells where a body cut at one cap alone is open: with the depth test off,
// its back faces add one and its front faces take one away, so a pixel where the ray leaves the
// body through the opening ends nonzero. The caller draws the body between the two. Depth clamping
// keeps the faces past the near plane in the count: the light's frustum ends at the top visible
// layer, so without it a part above the range keeps only its far faces and counts as open.
static void begin_cap_count()
{
    glsafe(::glEnable(GL_DEPTH_CLAMP));
    glsafe(::glStencilMask(0xFF));
    glsafe(::glClear(GL_STENCIL_BUFFER_BIT));
    glsafe(::glStencilFunc(GL_ALWAYS, 0, 0xFF));
    glsafe(::glStencilOpSeparate(GL_FRONT, GL_KEEP, GL_KEEP, GL_DECR_WRAP));
    glsafe(::glStencilOpSeparate(GL_BACK, GL_KEEP, GL_KEEP, GL_INCR_WRAP));
    glsafe(::glDepthMask(GL_FALSE));
    glsafe(::glDisable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_CULL_FACE));
}

// After the count, what is drawn next lands only where the body was open.
static void end_cap_count()
{
    glsafe(::glDisable(GL_DEPTH_CLAMP));
    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDepthMask(GL_TRUE));
    glsafe(::glStencilFunc(GL_NOTEQUAL, 0, 0xFF));
    glsafe(::glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP));
    glsafe(::glStencilMask(0x00));
}

// The solid casts as the toolpaths it stands in for would: the shells, cut at the same heights,
// drawn depth-only into the shadow map the canvas has bound, and the cut faces with them. Without
// its cut faces an open body lets the light through: down onto the bed through a band cut at both
// ends, or onto its own far wall, with the end band's lines throwing their shadow through the
// hollow. The cut faces are counted and drawn as render_solid_model() draws them, which takes a
// stencil the map has not got, so they go into a depth target of the viewer's first, the map's
// size, and are copied into the map from there.
void GCodeViewer::render_solid_model_casters(const Transform3d& light_view_matrix, const Transform3d& light_projection_matrix)
{
    const std::optional<std::array<float, 2>> z_range = solid_model_z_range();
    GLShaderProgram* shader = wxGetApp().get_shader("flat_clip");
    if (m_shells.volumes.empty() || !z_range.has_value() || shader == nullptr)
        return;

    // the walls, cut by the section view as the camera sees it, so what it cuts away casts nothing
    shader->start_using();
    shader->set_uniform("projection_matrix", light_projection_matrix);
    shader->set_uniform("clipping_plane", m_clipping_plane);
    shader->set_uniform("z_range", *z_range);
    for (GLVolume* volume : m_shells.volumes.volumes) {
        const Transform3d world_matrix = volume->world_matrix();
        shader->set_uniform("volume_world_matrix", world_matrix);
        shader->set_uniform("view_model_matrix", light_view_matrix * world_matrix);
        volume->render();
    }
    shader->stop_using();

    GLShaderProgram* copy_shader = wxGetApp().get_shader("depth_copy");
    GLint viewport[4] = { 0, 0, 0, 0 };
    glsafe(::glGetIntegerv(GL_VIEWPORT, viewport));
    // without a target of its own the body casts open
    if (copy_shader == nullptr || !init_caster_depth(viewport[2], viewport[3]))
        return;
    std::array<SolidModelCap, 3> caps;
    init_solid_model_caps(*z_range, caps);

    GLint map_fbo = 0;
    glsafe(::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &map_fbo));
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, m_caster_fbo));
    glsafe(::glStencilMask(0xFF));
    glsafe(::glClear(GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
    glsafe(::glEnable(GL_STENCIL_TEST));
    shader->start_using();
    shader->set_uniform("projection_matrix", light_projection_matrix);
    for (GLVolume* volume : m_shells.volumes.volumes) {
        const Transform3d world_matrix = volume->world_matrix();
        for (SolidModelCap& cap : caps) {
            if (!cap.quad.is_initialized())
                continue;
            begin_cap_count();
            shader->set_uniform("z_range", cap.count_z_range);
            shader->set_uniform("clipping_plane", cap.count_plane);
            shader->set_uniform("volume_world_matrix", world_matrix);
            shader->set_uniform("view_model_matrix", light_view_matrix * world_matrix);
            volume->render();
            end_cap_count();
            shader->set_uniform("z_range", cap.quad_z_range);
            shader->set_uniform("clipping_plane", cap.quad_plane);
            shader->set_uniform("volume_world_matrix", Transform3d::Identity());
            shader->set_uniform("view_model_matrix", light_view_matrix);
            cap.quad.render();
        }
    }
    shader->stop_using();
    glsafe(::glStencilMask(0xFF));
    glsafe(::glDisable(GL_STENCIL_TEST));

    // into the map, where nearer than what is there
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(map_fbo)));
    GLModel screen;
    GLModel::Geometry data;
    data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
    data.add_vertex(Vec3f(-1.0f, -1.0f, 0.0f));
    data.add_vertex(Vec3f(1.0f, -1.0f, 0.0f));
    data.add_vertex(Vec3f(1.0f, 1.0f, 0.0f));
    data.add_vertex(Vec3f(-1.0f, 1.0f, 0.0f));
    data.add_triangle(0, 1, 2);
    data.add_triangle(0, 2, 3);
    screen.init_from(std::move(data));
    // bound on a unit of its own, with the volumes' own bindings left to unit 0
    glsafe(::glActiveTexture(GL_TEXTURE6));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_caster_depth));
    glsafe(::glActiveTexture(GL_TEXTURE0));
    copy_shader->start_using();
    copy_shader->set_uniform("depth_texture", 6);
    copy_shader->set_uniform("map_size", std::array<float, 2>{ static_cast<float>(viewport[2]), static_cast<float>(viewport[3]) });
    screen.render();
    copy_shader->stop_using();
    glsafe(::glActiveTexture(GL_TEXTURE6));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    glsafe(::glActiveTexture(GL_TEXTURE0));
}

// The depth and stencil target the caster pass draws the cut faces into, the size of the shadow
// map they are copied into.
bool GCodeViewer::init_caster_depth(int width, int height)
{
    if (OpenGLManager::get_framebuffers_type() != OpenGLManager::EFramebufferType::Arb || width <= 0 || height <= 0)
        return false;
    if (m_caster_depth != 0 && m_caster_width == width && m_caster_height == height)
        return true;
    if (m_caster_depth == 0) {
        glsafe(::glGenTextures(1, &m_caster_depth));
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_caster_depth));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
    }
    else
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_caster_depth));
    glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, width, height, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    m_caster_width = width;
    m_caster_height = height;

    GLint bound_fbo = 0;
    glsafe(::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound_fbo));
    if (m_caster_fbo == 0)
        glsafe(::glGenFramebuffers(1, &m_caster_fbo));
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, m_caster_fbo));
    glsafe(::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, m_caster_depth, 0));
    glsafe(::glDrawBuffer(GL_NONE));
    glsafe(::glReadBuffer(GL_NONE));
    const bool complete = ::glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(bound_fbo)));
    if (!complete)
        release_caster_depth();
    return complete;
}

void GCodeViewer::release_caster_depth()
{
    if (m_caster_fbo != 0) {
        glsafe(::glDeleteFramebuffers(1, &m_caster_fbo));
        m_caster_fbo = 0;
    }
    if (m_caster_depth != 0) {
        glsafe(::glDeleteTextures(1, &m_caster_depth));
        m_caster_depth = 0;
    }
    m_caster_width = 0;
    m_caster_height = 0;
}

void GCodeViewer::set_shadow_map(int texture_unit, const Transform3d& light_view_projection, float intensity, float texel_size)
{
    m_shadow_map = { texture_unit, light_view_projection, intensity, texel_size };
    m_viewer.set_shadow_map(texture_unit,
        libvgcode::convert(static_cast<Matrix4f>(light_view_projection.matrix().cast<float>())),
        intensity, texel_size);
}

void GCodeViewer::set_light_top_dir(const Vec3d& direction)
{
    m_light_top_dir = direction;
    m_viewer.set_light_top_dir(libvgcode::convert(static_cast<Vec3f>(direction.cast<float>())));
}

void GCodeViewer::set_tone(float exposure, float saturation)
{
    m_viewer.set_tone(exposure, saturation);
}

void GCodeViewer::set_clipping_plane(const ClippingPlane& plane)
{
    // Flipped to match ClippingPlane::distance().
    const Vec3f normal = -plane.get_normal().cast<float>();
    m_clipping_plane = plane.is_active() ?
        std::array<float, 4>{ normal.x(), normal.y(), normal.z(), float(plane.get_offset()) } :
        std::array<float, 4>{ 0.0f, 0.0f, 0.0f, 1.0f };
    m_viewer.set_clipping_plane(m_clipping_plane);
}

void GCodeViewer::render_overlay(int canvas_width, int canvas_height, int right_margin)
{
    const bool layer_interaction = m_layers_slider->consume_user_interaction();
    const bool move_interaction = m_moves_slider->consume_user_interaction();
    if (layer_interaction || move_interaction)
        resume_gcode_text_following();

    if (m_viewer.get_extrusion_roles().empty())
        return;

    float legend_height = 0.0f;
    render_legend(legend_height, canvas_width, canvas_height, right_margin);

    if (m_user_mode != wxGetApp().get_mode()) {
        update_by_mode(wxGetApp().get_mode());
        m_user_mode = wxGetApp().get_mode();
    }

    m_sequential_view.render_overlay(!m_no_render_path, legend_height, &m_viewer, m_viewer.get_current_vertex().gcode_id, canvas_width, sequential_view_height(canvas_height), right_margin * m_scale, m_viewer.get_view_type(), m_has_overhang_metadata);

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    if (is_legend_shown()) {
        ImGuiWrapper& imgui = *Slic3r::GUI::wxGetApp().imgui();
        const Size cnv_size = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size();
        ImGuiPureWrap::set_next_window_pos(static_cast<float>(cnv_size.get_width()), static_cast<float>(cnv_size.get_height()), ImGuiCond_Always, 1.0f, 1.0f);
        ImGuiPureWrap::begin(std::string("LibVGCode Viewer Controller"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize);

        ImGuiPureWrap::checkbox("Cog marker fixed screen size", m_cog_marker_fixed_screen_size);
        if (ImGui::BeginTable("Cog", 2)) {

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Cog marker size");
            ImGui::TableSetColumnIndex(1);
            imgui.slider_float("##CogSize", &m_cog_marker_size, 1.0f, 5.0f);

            ImGui::EndTable();
        }

        ImGuiPureWrap::checkbox("Tool marker fixed screen size", m_tool_marker_fixed_screen_size);
        if (ImGui::BeginTable("Tool", 2)) {

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Tool marker size");
            ImGui::TableSetColumnIndex(1);
            imgui.slider_float("##ToolSize", &m_tool_marker_size, 1.0f, 5.0f);

            ImGui::EndTable();
        }

        ImGuiPureWrap::end();
    }
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

    //BBS render slider
    render_slider(canvas_width, canvas_height);
}

int GCodeViewer::sequential_view_height(int canvas_height) const
{
    //BBS fixed bottom_margin for space to render horiz slider
    const float labels_height = m_moves_slider->GetTicks().empty() ? 0.0f : IMSlider::TICK_LABELS_HEIGHT;
    const int bottom_margin = (SLIDER_BOTTOM_MARGIN + labels_height) * GCODE_VIEWER_SLIDER_SCALE;
    // BBS fixed buttom margin. m_moves_slider.pos_y
    return canvas_height - bottom_margin * m_scale;
}

#define ENABLE_CALIBRATION_THUMBNAIL_OUTPUT 0
#if ENABLE_CALIBRATION_THUMBNAIL_OUTPUT
static void debug_calibration_output_thumbnail(const ThumbnailData& thumbnail_data)
{
    // debug export of generated image
    wxImage image(thumbnail_data.width, thumbnail_data.height);
    image.InitAlpha();

    for (unsigned int r = 0; r < thumbnail_data.height; ++r)
    {
        unsigned int rr = (thumbnail_data.height - 1 - r) * thumbnail_data.width;
        for (unsigned int c = 0; c < thumbnail_data.width; ++c)
        {
            unsigned char* px = (unsigned char*)thumbnail_data.pixels.data() + 4 * (rr + c);
            image.SetRGB((int)c, (int)r, px[0], px[1], px[2]);
            image.SetAlpha((int)c, (int)r, px[3]);
        }
    }

    image.SaveFile("D:/calibrate.png", wxBITMAP_TYPE_PNG);
}
#endif

bool GCodeViewer::can_export_toolpaths() const
{
    const libvgcode::Interval& visible_range = m_viewer.get_view_visible_range();
    for (size_t i = visible_range[0]; i <= visible_range[1]; ++i) {
        if (m_viewer.get_vertex_at(i).is_extrusion())
            return true;
    }
    return false;
}

namespace {

struct GCodeNavigationTarget
{
    uint32_t line_id;
    size_t first_vertex;
    size_t last_vertex;
};

struct GCodeNavigationCategories
{
    std::array<bool, libvgcode::GCODE_EXTRUSION_ROLES_COUNT> roles{};
    std::array<bool, libvgcode::OPTION_TYPES_COUNT> options{};
};

template<class VertexAt>
GCodeNavigationCategories gcode_navigation_categories(const GCodeNavigationTarget& target, const VertexAt& vertex_at)
{
    GCodeNavigationCategories categories;
    for (size_t i = target.first_vertex; i <= target.last_vertex; ++i) {
        const auto& vertex = vertex_at(i);
        if (vertex.type == libvgcode::EMoveType::Extrude) {
            const size_t role = static_cast<size_t>(vertex.role);
            if (role < categories.roles.size())
                categories.roles[role] = true;
        } else {
            const size_t option = static_cast<size_t>(libvgcode::move_type_to_option(vertex.type));
            if (option < categories.options.size())
                categories.options[option] = true;
        }
    }
    return categories;
}

// The accessor reads the viewer's existing vertices without copying a second line index.
// The caller checks ordering once when loading a result; unusual order uses a linear fallback.
template<class LineIdAt>
std::optional<GCodeNavigationTarget> find_gcode_navigation_target(
    uint32_t requested_line, size_t vertex_count, const LineIdAt& line_id_at, bool sorted)
{
    if (requested_line == 0 || vertex_count == 0)
        return std::nullopt;

    size_t candidate = vertex_count;
    if (sorted) {
        auto upper_bound = [&](uint32_t line) {
            size_t first = 0, last = vertex_count;
            while (first < last) {
                const size_t mid = first + (last - first) / 2;
                if (line_id_at(mid) <= line)
                    first = mid + 1;
                else
                    last = mid;
            }
            return first;
        };
        const size_t next = upper_bound(requested_line);
        candidate = next == 0 ? 0 : next - 1;
        if (line_id_at(candidate) == 0)
            candidate = upper_bound(0);
    } else {
        uint32_t preceding_line = 0;
        uint32_t first_source_line = UINT32_MAX;
        for (size_t i = 0; i < vertex_count; ++i) {
            const uint32_t line = line_id_at(i);
            if (line == 0)
                continue;
            if (line <= requested_line && line >= preceding_line) {
                preceding_line = line;
                candidate = i;
            } else if (preceding_line == 0 && line <= first_source_line) {
                first_source_line = line;
                candidate = i;
            }
        }
    }
    if (candidate == vertex_count || line_id_at(candidate) == 0)
        return std::nullopt;

    const uint32_t line = line_id_at(candidate);
    size_t first = candidate, last = candidate;
    while (first > 0 && line_id_at(first - 1) == line)
        --first;
    while (last + 1 < vertex_count && line_id_at(last + 1) == line)
        ++last;
    return GCodeNavigationTarget{line, first, last};
}

void enable_gcode_navigation_categories(libvgcode::Viewer& viewer, const GCodeNavigationCategories& categories)
{
    for (size_t i = 0; i < categories.roles.size(); ++i) {
        const auto role = static_cast<libvgcode::EGCodeExtrusionRole>(i);
        if (categories.roles[i] && !viewer.is_extrusion_role_visible(role))
            viewer.toggle_extrusion_role_visibility(role);
    }
    for (size_t i = 0; i < categories.options.size(); ++i) {
        const auto option = static_cast<libvgcode::EOptionType>(i);
        if (categories.options[i] && !viewer.is_option_visible(option))
            viewer.toggle_option_visibility(option);
    }
}

} // namespace

bool GCodeViewer::navigate_to_gcode_line(uint64_t line_id)
{
    if (m_loaded_as_preview || !has_data() || line_id == 0 || line_id > UINT32_MAX)
        return false;

    const auto vertex_at = [this](size_t i) -> const libvgcode::PathVertex& { return m_viewer.get_vertex_at(i); };
    const auto target = find_gcode_navigation_target(static_cast<uint32_t>(line_id), m_viewer.get_vertices_count(),
        [&](size_t i) { return vertex_at(i).gcode_id; }, m_gcode_ids_sorted);
    if (!target)
        return false;

    const auto old_layers = m_viewer.get_layers_view_range();
    const auto old_lower = m_viewer.get_view_visible_range()[0];
    const auto layer = vertex_at(target->last_vertex).layer_id;
    const size_t lower_layer = m_layers_slider->is_one_layer() ? layer : std::min<size_t>(old_layers[0], layer);
    const bool layer_changed = old_layers[0] != lower_layer || old_layers[1] != layer;
    if (layer_changed) {
        m_layers_slider->SetSelectionSpan(static_cast<int>(lower_layer), static_cast<int>(layer));
        m_viewer.set_layers_view_range(lower_layer, layer);
    }

    const GCodeNavigationCategories categories = gcode_navigation_categories(*target, vertex_at);
    enable_gcode_navigation_categories(m_viewer, categories);

    // Visibility and layer changes can rebuild/clamp the range. Use vertex identities, not old ticks.
    update_moves_slider();
    const int target_tick = m_moves_slider->GetTickFromValue(static_cast<double>(target->last_vertex + 1));
    if (target_tick < 0)
        return false;
    if (!layer_changed) {
        const int lower_tick = m_moves_slider->GetTickFromValue(static_cast<double>(old_lower + 1));
        m_moves_slider->SetLowerValue(lower_tick < 0 ? m_moves_slider->GetMaxValue() : lower_tick);
    }
    m_moves_slider->SetHigherValue(target_tick);
    update_sequential_view_current(static_cast<unsigned int>(m_moves_slider->GetLowerValueD() - 1.0),
        static_cast<unsigned int>(m_moves_slider->GetHigherValueD() - 1.0));
    m_sequential_view.m_show_marker = true;
    m_layers_slider->set_as_dirty(false);
    m_moves_slider->set_as_dirty(false);
    m_sequential_view.gcode_window.on_navigation_succeeded(m_viewer.get_current_vertex().gcode_id);
    return true;
}

void GCodeViewer::update_sequential_view_current(unsigned int first, unsigned int last)
{
    m_viewer.set_view_visible_range(static_cast<uint32_t>(first), static_cast<uint32_t>(last));
    const libvgcode::Interval& enabled_range = m_viewer.get_view_enabled_range();
    enable_moves_slider(enabled_range[1] > enabled_range[0]);

#if ENABLE_ACTUAL_SPEED_DEBUG
    if (enabled_range[1] != m_viewer.get_view_visible_range()[1]) {
        const libvgcode::PathVertex& curr_vertex = m_viewer.get_current_vertex();
        if (curr_vertex.is_extrusion() || curr_vertex.is_travel() || curr_vertex.is_wipe() ||
            curr_vertex.type == libvgcode::EMoveType::Seam) {
            const libvgcode::ColorRange& color_range = m_viewer.get_color_range(libvgcode::EViewType::ActualSpeed);
            const std::array<float, 2>& interval = color_range.get_range();
            const size_t vertices_count = m_viewer.get_vertices_count();
            std::vector<SequentialView::ActualSpeedImguiWidget::Item> actual_speed_data;
            // collect vertices sharing the same gcode_id
            const size_t curr_id = m_viewer.get_current_vertex_id();
            size_t start_id = curr_id;
            while (start_id > 0) {
                --start_id;
                if (curr_vertex.gcode_id != m_viewer.get_vertex_at(start_id).gcode_id)
                    break;
            }
            size_t end_id = curr_id;
            while (end_id < vertices_count - 1) {
                ++end_id;
                if (curr_vertex.gcode_id != m_viewer.get_vertex_at(end_id).gcode_id)
                    break;
            }

            if (m_viewer.get_vertex_at(end_id - 1).type == libvgcode::convert(EMoveType::Seam))
                --end_id;

            assert(end_id - start_id >= 2);

            float total_len = 0.0f;
            for (size_t i = start_id; i < end_id; ++i) {
                const libvgcode::PathVertex& v = m_viewer.get_vertex_at(i);
                const float len = (i > start_id) ?
                    (libvgcode::convert(v.position) - libvgcode::convert(m_viewer.get_vertex_at(i - 1).position)).norm() : 0.0f;
                total_len += len;
                if (i == start_id || len > EPSILON)
                    actual_speed_data.push_back({ total_len, v.actual_feedrate, v.times[0] == 0.0f });
            }

            std::vector<std::pair<float, ColorRGBA>> levels;
            const std::vector<float> values = color_range.get_values();
            for (float value : values) {
                levels.push_back(std::make_pair(value, libvgcode::convert(color_range.get_color_at(value))));
                levels.back().second.a(0.5f);
            }

            // ORCA Compress consecutive duplicate speeds with 0.1 precision
            auto sameSpeed = [](float a, float b) {
                return static_cast<int>(std::roundf(a * 10.0f)) == static_cast<int>(std::roundf(b * 10.0f));
            };
            std::vector<SequentialView::ActualSpeedImguiWidget::Item> compressed;
            if (!actual_speed_data.empty()) {
                compressed.push_back(actual_speed_data[0]);
                for (int i = 1; i < (int)actual_speed_data.size(); ++i) {
                    const bool same_as_prev = sameSpeed(actual_speed_data[i].speed, actual_speed_data[i - 1].speed);
                    const bool same_as_next = (i + 1 < (int)actual_speed_data.size()) && sameSpeed(actual_speed_data[i].speed, actual_speed_data[i + 1].speed);
                    if (!same_as_prev) {
                        if (!sameSpeed(compressed.back().speed, actual_speed_data[i - 1].speed))
                            compressed.push_back(actual_speed_data[i - 1]);
                        compressed.push_back(actual_speed_data[i]);
                    } else if (!same_as_next)
                        compressed.push_back(actual_speed_data[i]);
                }
                if (compressed.back().pos != actual_speed_data.back().pos)
                    compressed.push_back(actual_speed_data.back());
            }

            m_sequential_view.marker.set_actual_speed_data(compressed);
            m_sequential_view.marker.set_actual_speed_y_range(std::make_pair(interval[0], interval[1]));
            m_sequential_view.marker.set_actual_speed_levels(levels);
        }
    }
#endif // ENABLE_ACTUAL_SPEED_DEBUG
}

void GCodeViewer::show_layer_range(std::optional<int> low, int high)
{
    if (m_layers_slider == nullptr)
        return;
    m_layers_slider->SetHigherValue(high);
    if (low)
        m_layers_slider->SetLowerValue(*low);
    else if (m_layers_slider->is_one_layer())
        m_layers_slider->SetLowerValue(high);
    m_layers_slider->set_as_dirty();
    if (m_moves_slider != nullptr) {
        m_moves_slider->SetHigherValue(m_moves_slider->GetMaxValue());
        m_moves_slider->set_as_dirty();
    }
}

void GCodeViewer::enable_moves_slider(bool enable) const
{
    bool render_as_disabled = !enable;
    if (m_moves_slider != nullptr && m_moves_slider->is_rendering_as_disabled() != render_as_disabled) {
        m_moves_slider->set_render_as_disabled(render_as_disabled);
        m_moves_slider->set_as_dirty();
    }
}

void GCodeViewer::update_moves_slider(bool set_to_max)
{
    if (m_gcode_result->moves.empty())
        return;

    const libvgcode::Interval& range = m_viewer.get_view_enabled_range();
    const libvgcode::Interval& visible_range = m_viewer.get_view_visible_range();
    uint32_t last_gcode_id = get_gcode_vertex_at(range[0]).gcode_id;
    uint32_t gcode_id_min = get_gcode_vertex_at(visible_range[0]).gcode_id;
    uint32_t gcode_id_max = get_gcode_vertex_at(visible_range[1]).gcode_id;

    const size_t range_size = range[1] - range[0] + 1;
    std::vector<double> values;
    values.reserve(range_size);
    std::vector<double> alternate_values;
    alternate_values.reserve(range_size);

    std::optional<uint32_t> visible_range_min_id;
    std::optional<uint32_t> visible_range_max_id;
    uint32_t counter = 0;

    for (size_t i = range[0]; i <= range[1]; ++i) {
        const uint32_t gcode_id = get_gcode_vertex_at(i).gcode_id;
        bool skip = false;
        if (i > range[0]) {
            // skip consecutive moves with same gcode id (resulting from processing G2 and G3 lines)
            if (last_gcode_id == gcode_id) {
                values.back() = i + 1;
                skip = true;
            }
            else
                last_gcode_id = gcode_id;
        }

        if (!skip) {
            values.emplace_back(i + 1);
            alternate_values.emplace_back(gcode_id);
            if (alternate_values.back() == gcode_id_min)
                visible_range_min_id = counter;
            else if (alternate_values.back() == gcode_id_max)
                visible_range_max_id = counter;
            ++counter;
        }
    }

    const int span_min_id = visible_range_min_id.has_value() ? *visible_range_min_id : 0;
    const int span_max_id = visible_range_max_id.has_value() ? *visible_range_max_id : static_cast<int>(values.size()) - 1;

    bool keep_min = m_moves_slider->GetActiveValue() == m_moves_slider->GetMinValue();

    m_moves_slider->SetSliderValues(values);
    m_moves_slider->SetSliderAlternateValues(alternate_values);
    m_moves_slider->SetMaxValue(static_cast<int>(values.size()) - 1);
    m_moves_slider->SetSelectionSpan(span_min_id, span_max_id);
    if (set_to_max)
        m_moves_slider->SetHigherValue(keep_min ? m_moves_slider->GetMinValue() : m_moves_slider->GetMaxValue());

    show_codes_on_moves_slider();
}

uint32_t GCodeViewer::first_layer_on_moves_slider() const
{
    return m_viewer.get_layers_view_range()[m_viewer.is_top_layer_only_view_range() ? 1 : 0];
}

std::optional<uint32_t> GCodeViewer::layer_on_moves_slider(const std::vector<double>& layers_zs, double print_z) const
{
    const auto it = std::lower_bound(layers_zs.begin(), layers_zs.end(), print_z - epsilon());
    if (it == layers_zs.end())
        return std::nullopt;
    const uint32_t layer = static_cast<uint32_t>(it - layers_zs.begin());
    return layer >= first_layer_on_moves_slider() && layer <= m_viewer.get_layers_view_range()[1] ? std::make_optional(layer) : std::nullopt;
}

std::vector<libvgcode::CodePlace> GCodeViewer::layer_code_places(uint32_t layer) const
{
    return libvgcode::code_places([this](size_t id) -> const libvgcode::PathVertex& { return get_gcode_vertex_at(id); },
                                  m_viewer.get_vertices_count(), layer, m_view_to_plate);
}

void GCodeViewer::show_codes_on_moves_slider()
{
    std::set<TickCode>         ticks;
    const std::vector<double>& moves     = m_moves_slider->GetSliderValues(); // one past the last vertex of each move
    const std::vector<double>  layers_zs = m_layers_slider->GetInLayerCodes().empty() ? std::vector<double>() : get_layers_zs();
    for (const CustomGCode::Item& code : m_layers_slider->GetInLayerCodes()) {
        const std::optional<uint32_t> layer = layer_on_moves_slider(layers_zs, code.print_z);
        const std::vector<libvgcode::CodePlace> places = layer ? layer_code_places(*layer) : std::vector<libvgcode::CodePlace>();
        if (places.empty() || moves.empty())
            continue;
        // The lengths differ a little from one slice to the next, so a place at the same point comes before one of a closer length.
        const auto distance = [&position = *code.position](const libvgcode::CodePlace& place) {
            const bool same_point = std::hypot(place.position.x - position.x, place.position.y - position.y) < 0.01;
            return std::abs(place.position.length - position.length) + (same_point ? 0. : 0.5 + 0.001 * position.length);
        };
        const auto place = std::min_element(places.begin(), places.end(), [&distance](const auto& a, const auto& b) { return distance(a) < distance(b); });
        // A move holds one code, so that of a taken move goes to the next free one.
        const int last = static_cast<int>(moves.size()) - 1;
        int       tick = std::min(last, static_cast<int>(std::lower_bound(moves.begin(), moves.end(), double(place->vertex + 1)) - moves.begin()));
        while (tick < last && ticks.count(TickCode{ tick }) > 0)
            ++tick;
        while (tick > 0 && ticks.count(TickCode{ tick }) > 0)
            --tick;
        ticks.insert(TickCode{ tick, code.type, code.extruder, code.color, code.extra, code.position });
    }
    m_moves_slider->SetTicks(std::move(ticks));
}

void GCodeViewer::take_moves_slider_codes()
{
    if (!m_moves_slider->is_need_post_tick_event())
        return;

    const std::vector<double>      layers_zs = get_layers_zs();
    const std::vector<double>&     moves     = m_moves_slider->GetSliderValues();
    std::vector<CustomGCode::Item> codes     = m_layers_slider->GetInLayerCodes();
    codes.erase(std::remove_if(codes.begin(), codes.end(),
        [&](const CustomGCode::Item& code) { return layer_on_moves_slider(layers_zs, code.print_z).has_value(); }), codes.end());
    for (const TickCode& tick : m_moves_slider->GetTicks()) {
        const size_t vertex = static_cast<size_t>(moves[tick.tick]) - 1;
        // The slider starts with the move that leads to the first layer.
        const uint32_t layer = std::max(get_gcode_vertex_at(vertex).layer_id, first_layer_on_moves_slider());
        std::optional<CustomGCode::LayerPosition> position = tick.position;
        if (!position) {
            const std::vector<libvgcode::CodePlace> places = layer_code_places(layer);
            // The next extrusion, or the end of the layer, follows the last place reached.
            const auto next = std::upper_bound(places.begin(), places.end(), vertex,
                [](size_t id, const libvgcode::CodePlace& place) { return id < place.vertex; });
            position = (next == places.begin() ? places.front() : *std::prev(next)).position;
        }
        codes.push_back({ layers_zs[layer], tick.type, tick.extruder, tick.color, tick.extra, position });
    }
    std::stable_sort(codes.begin(), codes.end());

    m_layers_slider->SetInLayerCodes(std::move(codes));
    m_layers_slider->post_ticks_changed_event(m_moves_slider->get_post_tick_event_type());
    m_moves_slider->reset_post_tick_event();
}

void GCodeViewer::update_layers_slider_mode()
{
    //    true  -> single-extruder printer profile OR
    //             multi-extruder printer profile , but whole model is printed by only one extruder
    //    false -> multi-extruder printer profile , and model is printed by several extruders
    bool one_extruder_printed_model = true;

    // extruder used for whole model for multi-extruder printer profile
    int only_extruder = -1;

    // BBS
    if (wxGetApp().filaments_cnt() > 1) {
        const ModelObjectPtrs &objects = wxGetApp().plater()->model().objects;

        // check if whole model uses just only one extruder
        if (!objects.empty()) {
            const int extruder = objects[0]->config.has("extruder") ? objects[0]->config.option("extruder")->getInt() : 0;

            auto is_one_extruder_printed_model = [objects, extruder]() {
                for (ModelObject *object : objects) {
                    if (object->config.has("extruder") && object->config.option("extruder")->getInt() != extruder) return false;

                    for (ModelVolume *volume : object->volumes)
                        if ((volume->config.has("extruder") && volume->config.option("extruder")->getInt() != extruder) || !volume->mmu_segmentation_facets.empty()) return false;

                    for (const auto &range : object->layer_config_ranges)
                        if (range.second.has("extruder") && range.second.option("extruder")->getInt() != extruder) return false;
                }
                return true;
            };

            if (is_one_extruder_printed_model())
                only_extruder = extruder;
            else
                one_extruder_printed_model = false;
        }
    }

    // TODO m_layers_slider->SetModeAndOnlyExtruder(one_extruder_printed_model, only_extruder);
}

void GCodeViewer::update_ranges_colors()
{
    // recolors the whole preview, so only on change
    if (m_ui_color_set == ui_color_set())
        return;
    m_ui_color_set = ui_color_set();

    // view types without a range ignore it
    for (std::size_t type = 0; type < libvgcode::VIEW_TYPES_COUNT; ++type)
        m_viewer.set_color_range_palette(static_cast<libvgcode::EViewType>(type), ui_colors().ranges);
}

void GCodeViewer::set_interacting(bool interacting)
{
    // With the mode off nothing changes while dragging.
    const bool usable = m_reduced_detail_mode != libvgcode::EReducedDetailMode::Off && (!solid_model_enabled() || solid_mode_usable());
    // sampled afresh as each drag begins: the legend may have recoloured the toolpaths, and the
    // sliders may have moved the span, since the last one
    if (interacting && !m_viewer.is_reduced_detail())
        m_solid_model_colors.valid = false;
    m_viewer.set_reduced_detail(interacting && usable);
}

void GCodeViewer::read_reduced_detail_preferences()
{
    m_reduced_detail_mode = reduced_detail_mode_from_string(get_app_config()->get("preview_reduced_detail_mode"));
    m_viewer.set_reduced_detail_mode(m_reduced_detail_mode);
}

void GCodeViewer::set_reduced_detail_mode(const std::string& mode)
{
    const bool was_solid = solid_model_enabled();
    m_reduced_detail_mode = reduced_detail_mode_from_string(mode);
    m_viewer.set_reduced_detail_mode(m_reduced_detail_mode);

    // Only the prime tower comes and goes with the solid model: a full reload would drop the shells
    // whenever the print has moved on since they were loaded, leaving the solid model nothing to draw.
    if (was_solid == solid_model_enabled() || m_shells.print_id == -1 || wxGetApp().plater() == nullptr)
        return;
    // the shells are loaded from the current plate's print, which is not the plater's own
    const Print& print = wxGetApp().plater()->get_partplate_list().get_current_fff_print();
    if (static_cast<int>(print.id().id) == m_shells.print_id)
        update_shell_wipe_tower(print, m_gl_data_initialized);
}

libvgcode::EReducedDetailMode GCodeViewer::reduced_detail_mode_from_string(const std::string& mode)
{
    if (mode == "solid")
        return libvgcode::EReducedDetailMode::EndLayersOnly;
    if (mode == "shell")
        return libvgcode::EReducedDetailMode::ShellOnly;
    return libvgcode::EReducedDetailMode::Off;
}

void GCodeViewer::set_layers_z_range(const std::array<unsigned int, 2>& layers_z_range)
{
    m_viewer.set_layers_view_range(static_cast<uint32_t>(layers_z_range[0]), static_cast<uint32_t>(layers_z_range[1]));
    update_moves_slider(true);
}

class ToolpathsObjExporter
{
public:
    explicit ToolpathsObjExporter(const libvgcode::Viewer& viewer)
    : m_viewer(viewer) {
    }

    void export_to(const std::string& filename) {
        CNumericLocalesSetter locales_setter;

        // open geometry file
        FilePtr f_geo = boost::nowide::fopen(filename.c_str(), "w");
        if (f_geo.f == nullptr) {
            BOOST_LOG_TRIVIAL(error) << "ToolpathsObjExporter: Couldn't open " << filename << " for writing";
            return;
        }

        boost::filesystem::path materials_filename(filename);
        materials_filename.replace_extension("mtl");

        // write header to geometry file
        fprintf(f_geo.f, "# G-Code Toolpaths\n");
        fprintf(f_geo.f, "# Generated by %s-%s based on Slic3r\n", SLIC3R_APP_NAME, SoftFever_VERSION);
        fprintf(f_geo.f, "\nmtllib ./%s\n", materials_filename.filename().string().c_str());

        // open material file
        FilePtr f_mat = boost::nowide::fopen(materials_filename.string().c_str(), "w");
        if (f_mat.f == nullptr) {
            BOOST_LOG_TRIVIAL(error) << "ToolpathsObjExporter: Couldn't open " << materials_filename.string() << " for writing";
            return;
        }

        // write header to material file
        fprintf(f_mat.f, "# G-Code Toolpaths Materials\n");
        fprintf(f_mat.f, "# Generated by %s-%s based on Slic3r\n", SLIC3R_APP_NAME, SoftFever_VERSION);

        libvgcode::Interval visible_range = m_viewer.get_view_visible_range();
        if (m_viewer.is_top_layer_only_view_range())
            visible_range[0] = m_viewer.get_view_full_range()[0];
        for (size_t i = visible_range[0]; i <= visible_range[1]; ++i) {
            const libvgcode::PathVertex& curr = m_viewer.get_vertex_at(i);
            const libvgcode::PathVertex& next = m_viewer.get_vertex_at(i + 1);
            if (!curr.is_extrusion() || !next.is_extrusion())
                continue;

            const libvgcode::PathVertex& nextnext = m_viewer.get_vertex_at(i + 2);
            unsigned char flags = 0;
            if (curr.gcode_id == next.gcode_id)
                flags |= Flag_First;
            if (i + 1 == visible_range[1] || !nextnext.is_extrusion())
                flags |= Flag_Last;
            else
                flags |= Flag_Internal;
            export_segment(*f_geo.f, flags, i, curr, next, nextnext);
        }
        export_materials(*f_mat.f);
    }

private:
    const libvgcode::Viewer& m_viewer;
    size_t m_vertices_count{ 0 };
    std::vector<libvgcode::Color> m_colors;
    static const unsigned char Flag_First    = 0x01;
    static const unsigned char Flag_Last     = 0x02;
    static const unsigned char Flag_Internal = 0x04;
    static const float Cap_Rounding_Factor;

    struct SegmentLocalAxes
    {
        Vec3f forward;
        Vec3f right;
        Vec3f up;
    };

    SegmentLocalAxes segment_local_axes(const Vec3f& v1, const Vec3f& v2) {
        SegmentLocalAxes ret;
        ret.forward = (v2 - v1).normalized();
        ret.right   = ret.forward.cross(libvgcode::convert(m_viewer.get_layer_up())).normalized();
        ret.up      = ret.right.cross(ret.forward);
        return ret;
    }

    struct Vertex
    {
        Vec3f position;
        Vec3f normal;
    };

    struct CrossSection
    {
        Vertex right;
        Vertex top;
        Vertex left;
        Vertex bottom;
    };

    CrossSection cross_section(const Vec3f& v, const Vec3f& right, const Vec3f& up, float width, float height) {
        CrossSection ret;
        const Vec3f w_shift = 0.5f * width * right;
        const Vec3f h_shift = 0.5f * height * up;
        ret.right.position  = v + w_shift;
        ret.right.normal    = right;
        ret.top.position    = v + h_shift;
        ret.top.normal      = up;
        ret.left.position   = v - w_shift;
        ret.left.normal     = -right;
        ret.bottom.position = v - h_shift;
        ret.bottom.normal   = -up;
        return ret;
    }

    CrossSection normal_cross_section(const Vec3f& v, const SegmentLocalAxes& axes, float width, float height) {
        return cross_section(v, axes.right, axes.up, width, height);
    }

    enum CornerType : unsigned char
    {
        RightTurn,
        LeftTurn,
        Straight
    };

    CrossSection corner_cross_section(const Vec3f& v, const SegmentLocalAxes& axes1, const SegmentLocalAxes& axes2,
        float width, float height, CornerType& corner_type) {
        if (std::abs(std::abs(axes1.forward.dot(axes2.forward)) - 1.0f) < EPSILON)
            corner_type = CornerType::Straight;
        else if (axes1.up.dot(axes1.forward.cross(axes2.forward)) < 0.0f)
            corner_type = CornerType::RightTurn;
        else
            corner_type = CornerType::LeftTurn;
        const Vec3f right = (0.5f * (axes1.right + axes2.right)).normalized();
        return cross_section(v, right, axes1.up, width, height);
    }

    void export_segment(FILE& f, unsigned char flags, size_t v1_id, const libvgcode::PathVertex& v1, const libvgcode::PathVertex& v2, const libvgcode::PathVertex& v3) {
        const Vec3f v1_pos = libvgcode::convert(v1.position);
        const Vec3f v2_pos = libvgcode::convert(v2.position);
        const Vec3f v3_pos = libvgcode::convert(v3.position);
        const SegmentLocalAxes v1_v2 = segment_local_axes(v1_pos, v2_pos);
        const SegmentLocalAxes v2_v3 = segment_local_axes(v2_pos, v3_pos);

        // starting cap
        if ((flags & Flag_First) > 0) {
            const Vertex v0 = { v1_pos - Cap_Rounding_Factor * v1.width * v1_v2.forward, -v1_v2.forward };
            const CrossSection ncs = normal_cross_section(v1_pos, v1_v2, v1.width, v1.height);
            export_vertex(f, v0);         // 0
            export_vertex(f, ncs.right);  // 1
            export_vertex(f, ncs.top);    // 2
            export_vertex(f, ncs.left);   // 3
            export_vertex(f, ncs.bottom); // 4
            export_material(f, color_id(v1_id));
            export_triangle(f, vertex_id(0), vertex_id(1), vertex_id(2));
            export_triangle(f, vertex_id(0), vertex_id(2), vertex_id(3));
            export_triangle(f, vertex_id(0), vertex_id(3), vertex_id(4));
            export_triangle(f, vertex_id(0), vertex_id(4), vertex_id(1));
            m_vertices_count += 5;
        }
        // segment body + ending cap
        if ((flags & Flag_Last) > 0) {
            const Vertex v0 = { v2_pos + Cap_Rounding_Factor * v2.width * v1_v2.forward, v1_v2.forward };
            const CrossSection ncs = normal_cross_section(v2_pos, v1_v2, v2.width, v2.height);
            export_vertex(f, v0);         // 0
            export_vertex(f, ncs.right);  // 1
            export_vertex(f, ncs.top);    // 2
            export_vertex(f, ncs.left);   // 3
            export_vertex(f, ncs.bottom); // 4
            export_material(f, color_id(v1_id + 1));
            // segment body
            export_triangle(f, vertex_id(-4), vertex_id(1), vertex_id(2));
            export_triangle(f, vertex_id(-4), vertex_id(2), vertex_id(-3));
            export_triangle(f, vertex_id(-3), vertex_id(2), vertex_id(3));
            export_triangle(f, vertex_id(-3), vertex_id(3), vertex_id(-2));
            export_triangle(f, vertex_id(-2), vertex_id(3), vertex_id(4));
            export_triangle(f, vertex_id(-2), vertex_id(4), vertex_id(-1));
            export_triangle(f, vertex_id(-1), vertex_id(4), vertex_id(1));
            export_triangle(f, vertex_id(-1), vertex_id(1), vertex_id(-4));
            // ending cap
            export_triangle(f, vertex_id(0), vertex_id(3), vertex_id(2));
            export_triangle(f, vertex_id(0), vertex_id(2), vertex_id(1));
            export_triangle(f, vertex_id(0), vertex_id(1), vertex_id(4));
            export_triangle(f, vertex_id(0), vertex_id(4), vertex_id(3));
            m_vertices_count += 5;
        }
        else {
            CornerType corner_type;
            const CrossSection ccs   = corner_cross_section(v2_pos, v1_v2, v2_v3, v2.width, v2.height, corner_type);
            const CrossSection ncs12 = normal_cross_section(v2_pos, v1_v2, v2.width, v2.height);
            const CrossSection ncs23 = normal_cross_section(v2_pos, v2_v3, v2.width, v2.height);
            if (corner_type == CornerType::Straight) {
                export_vertex(f, ncs12.right);  // 0
                export_vertex(f, ncs12.top);    // 1
                export_vertex(f, ncs12.left);   // 2
                export_vertex(f, ncs12.bottom); // 3
                export_material(f, color_id(v1_id + 1));
                // segment body
                export_triangle(f, vertex_id(-4), vertex_id(0), vertex_id(1));
                export_triangle(f, vertex_id(-4), vertex_id(1), vertex_id(-3));
                export_triangle(f, vertex_id(-3), vertex_id(1), vertex_id(2));
                export_triangle(f, vertex_id(-3), vertex_id(2), vertex_id(-2));
                export_triangle(f, vertex_id(-2), vertex_id(2), vertex_id(3));
                export_triangle(f, vertex_id(-2), vertex_id(3), vertex_id(-1));
                export_triangle(f, vertex_id(-1), vertex_id(3), vertex_id(0));
                export_triangle(f, vertex_id(-1), vertex_id(0), vertex_id(-4));
                m_vertices_count += 4;
            }
            else if (corner_type == CornerType::RightTurn) {
                export_vertex(f, ncs12.left);   // 0
                export_vertex(f, ccs.left);     // 1
                export_vertex(f, ccs.right);    // 2
                export_vertex(f, ncs12.top);    // 3
                export_vertex(f, ncs23.left);   // 4
                export_vertex(f, ncs12.bottom); // 5
                export_material(f, color_id(v1_id + 1));
                // segment body
                export_triangle(f, vertex_id(-4), vertex_id(2), vertex_id(3));
                export_triangle(f, vertex_id(-4), vertex_id(3), vertex_id(-3));
                export_triangle(f, vertex_id(-3), vertex_id(3), vertex_id(0));
                export_triangle(f, vertex_id(-3), vertex_id(0), vertex_id(-2));
                export_triangle(f, vertex_id(-2), vertex_id(0), vertex_id(5));
                export_triangle(f, vertex_id(-2), vertex_id(5), vertex_id(-1));
                export_triangle(f, vertex_id(-1), vertex_id(5), vertex_id(2));
                export_triangle(f, vertex_id(-1), vertex_id(2), vertex_id(-4));
                // corner
                export_triangle(f, vertex_id(1), vertex_id(0), vertex_id(3));
                export_triangle(f, vertex_id(1), vertex_id(3), vertex_id(4));
                export_triangle(f, vertex_id(1), vertex_id(4), vertex_id(5));
                export_triangle(f, vertex_id(1), vertex_id(5), vertex_id(0));
                m_vertices_count += 6;
            }
            else {
                export_vertex(f, ncs12.right);  // 0
                export_vertex(f, ccs.right);    // 1
                export_vertex(f, ncs23.right);  // 2
                export_vertex(f, ncs12.top);    // 3
                export_vertex(f, ccs.left);     // 4
                export_vertex(f, ncs12.bottom); // 5
                export_material(f, color_id(v1_id + 1));
                // segment body
                export_triangle(f, vertex_id(-4), vertex_id(0), vertex_id(3));
                export_triangle(f, vertex_id(-4), vertex_id(3), vertex_id(-3));
                export_triangle(f, vertex_id(-3), vertex_id(3), vertex_id(4));
                export_triangle(f, vertex_id(-3), vertex_id(4), vertex_id(-2));
                export_triangle(f, vertex_id(-2), vertex_id(4), vertex_id(5));
                export_triangle(f, vertex_id(-2), vertex_id(5), vertex_id(-1));
                export_triangle(f, vertex_id(-1), vertex_id(5), vertex_id(0));
                export_triangle(f, vertex_id(-1), vertex_id(0), vertex_id(-4));
                // corner
                export_triangle(f, vertex_id(1), vertex_id(2), vertex_id(3));
                export_triangle(f, vertex_id(1), vertex_id(3), vertex_id(0));
                export_triangle(f, vertex_id(1), vertex_id(0), vertex_id(5));
                export_triangle(f, vertex_id(1), vertex_id(5), vertex_id(2));
                m_vertices_count += 6;
            }
        }
    }

    size_t vertex_id(int id) { return static_cast<size_t>(1 + static_cast<int>(m_vertices_count) + id); }

    void export_vertex(FILE& f, const Vertex& v) {
        fprintf(&f, "v %g %g %g\n", v.position.x(), v.position.y(), v.position.z());
        fprintf(&f, "vn %g %g %g\n", v.normal.x(), v.normal.y(), v.normal.z());
    }

    void export_material(FILE& f, size_t material_id) {
        fprintf(&f, "\nusemtl material_%zu\n", material_id + 1);
    }

    void export_triangle(FILE& f, size_t v1, size_t v2, size_t v3) {
        fprintf(&f, "f %zu//%zu %zu//%zu %zu//%zu\n", v1, v1, v2, v2, v3, v3);
    }

    void export_materials(FILE& f) {
        static const float inv_255 = 1.0f / 255.0f;
        size_t materials_counter = 0;
        for (const auto& color : m_colors) {
            fprintf(&f, "\nnewmtl material_%zu\n", ++materials_counter);
            fprintf(&f, "Ka 1 1 1\n");
            fprintf(&f, "Kd %g %g %g\n", static_cast<float>(color[0]) * inv_255,
                                         static_cast<float>(color[1]) * inv_255,
                                         static_cast<float>(color[2]) * inv_255);
            fprintf(&f, "Ks 0 0 0\n");
        }
    }

    size_t color_id(size_t vertex_id) {
        const libvgcode::PathVertex& v = m_viewer.get_vertex_at(vertex_id);
        const size_t top_layer_id = m_viewer.is_top_layer_only_view_range() ? m_viewer.get_layers_view_range()[1] : 0;
        const bool color_top_layer_only = m_viewer.get_view_full_range()[1] != m_viewer.get_view_visible_range()[1];
        const libvgcode::Color color = (color_top_layer_only && v.layer_id < top_layer_id &&
              (!m_viewer.is_spiral_vase_mode() || vertex_id != m_viewer.get_view_enabled_range()[0])) ?
              libvgcode::DUMMY_COLOR : m_viewer.get_vertex_color(v);
        auto color_it = std::find_if(m_colors.begin(), m_colors.end(), [&color](const libvgcode::Color& m) { return m == color; });
        if (color_it == m_colors.end()) {
            m_colors.emplace_back(color);
            color_it = std::prev(m_colors.end());
        }
        return std::distance(m_colors.begin(), color_it);
    }
};

const float ToolpathsObjExporter::Cap_Rounding_Factor = 0.25f;

void GCodeViewer::export_toolpaths_to_obj(const char* filename) const
{
    if (filename == nullptr)
        return;

    if (!has_data())
        return;

    wxBusyCursor busy;
    ToolpathsObjExporter exporter(m_viewer);
    exporter.export_to(filename);
}

// The world normal z past which a face of the object counts as flat in the solid model. The strip a
// layer leaves uncovered by the next is the layer height over the slope's tangent wide, and it
// prints as a top or bottom surface only where it is wider than the walls that follow the outline.
// The thinnest layer and the widest walls are taken, so that under a variable layer height a slope
// that prints as walls on some of its layers keeps the walls' colour. Read from the configuration
// and the model, which the background slicing does not change, and loaded whatever the drag mode,
// so a configuration the slicer would reject falls back to the default rather than throwing.
static float flat_face_normal_z(const PrintObject& object)
{
    const float fallback = GLVolumeCollection::FlatFaces().normal_z;
    double layer_height = object.config().layer_height.value;
    const ModelObject& model_object = *object.model_object();
    // the profile holds pairs of z and layer height
    const std::vector<double> profile = model_object.layer_height_profile.get();
    for (size_t i = 1; i < profile.size(); i += 2)
        if (profile[i] > 0.)
            layer_height = std::min(layer_height, profile[i]);
    for (const auto& [range, config] : model_object.layer_config_ranges)
        if (const ConfigOption* height = config.option("layer_height"); height != nullptr && height->getFloat() > 0.)
            layer_height = std::min(layer_height, height->getFloat());
    if (layer_height <= 0.)
        return fallback;
    double walls = 0.;
    try {
        for (const PrintRegion& region : object.all_regions()) {
            // only_one_wall_top is left out: it drops the inner walls only where the top surface is
            // wider than min_width_top_surface, which a slope's strip seldom is, and never over a bridge
            const int    loops = std::max(1, region.config().wall_loops.value);
            const double outer = region.flow(object, frExternalPerimeter, layer_height).width();
            const double inner = region.flow(object, frPerimeter, layer_height).spacing();
            walls              = std::max(walls, outer + (loops - 1) * inner);
        }
    } catch (const InvalidArgument&) {
        return fallback;
    }
    if (walls <= 0.)
        return fallback;
    return static_cast<float>(walls / std::hypot(walls, layer_height));
}

void GCodeViewer::load_shells(const Print& print, bool initialized, bool force_previewing)
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": initialized=%1%, force_previewing=%2%")%initialized %force_previewing;
    // the shells can load before the first G-code does, so the preferences are read here as well
    read_reduced_detail_preferences();
    if ((print.id().id == m_shells.print_id)&&(print.get_modified_count() == m_shells.print_modify_count)) {
        // the prime tower comes and goes on its own, without reloading the objects
        update_shell_wipe_tower(print, initialized);
        //BBS: update force previewing logic
        if (force_previewing)
            m_shells.previewing = force_previewing;
        //already loaded
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": already loaded, print=%1% print_id=%2%, print_modify_count=%3%, force_previewing %4%")%(&print) %m_shells.print_id %m_shells.print_modify_count %force_previewing;
        return;
    }

    //reset shell firstly
    reset_shell();

    //BBS: move behind of reset_shell, to clear previous shell for empty plate
    if (print.objects().empty()) {
        // no shells, return
        return;
    }
    // adds objects' volumes
    // BBS: fix the issue that object_idx is not assigned as index of Model.objects array
    int object_count = 0;
    const ModelObjectPtrs& model_objs = wxGetApp().model().objects;
    for (const PrintObject* obj : print.objects()) {
        const ModelObject* model_obj = obj->model_object();

        int object_idx = -1;
        for (int idx = 0; idx < model_objs.size(); idx++) {
            if (model_objs[idx]->id() == model_obj->id()) {
                object_idx = idx;
                break;
            }
        }

        // BBS: object may be deleted when this method is called when deleting an object
        if (object_idx == -1)
            continue;

        std::vector<int> instance_ids(model_obj->instances.size());
        //BBS: only add the printable instance
        int instance_index = 0;
        for (int i = 0; i < (int)model_obj->instances.size(); ++i) {
            //BBS: only add the printable instance
            if (model_obj->instances[i]->is_printable())
                instance_ids[instance_index++] = i;
        }
        instance_ids.resize(instance_index);

        size_t current_volumes_count = m_shells.volumes.volumes.size();
        m_shells.volumes.load_object(model_obj, object_idx, instance_ids, "object", initialized, false);
        m_shells.flat_face_normal_z.resize(m_shells.volumes.volumes.size(), flat_face_normal_z(*obj));

        // adjust shells' z if raft is present
        const SlicingParameters& slicing_parameters = obj->slicing_parameters();
        if (slicing_parameters.object_print_z_min != 0.0) {
            const Vec3d z_offset = slicing_parameters.object_print_z_min * Vec3d::UnitZ();
            for (size_t i = current_volumes_count; i < m_shells.volumes.volumes.size(); ++i) {
                GLVolume* v = m_shells.volumes.volumes[i];
                auto offset  = v->get_instance_transformation().get_matrix_no_offset().inverse() * z_offset;
                v->set_volume_offset(v->get_volume_offset() + offset);
            }
        }

        object_count++;
    }

    // Orca: disable wipe tower shell
    // if (wxGetApp().preset_bundle->printers.get_edited_preset().printer_technology() == ptFFF) {
        //     // BBS: adds wipe tower's volume
        //     std::vector<unsigned int> print_extruders = print.extruders(true);
        //     int extruders_count = print_extruders.size();

        //     const double max_z = print.objects()[0]->model_object()->get_model()->bounding_box().max(2);
        //     const PrintConfig& config = print.config();
        //     if (config.enable_prime_tower &&
            //         (print.enable_timelapse_print() || (extruders_count > 1 && (config.print_sequence == PrintSequence::ByLayer)))) {
            //         const float depth = print.wipe_tower_data(extruders_count).depth;
            //         const float brim_width = print.wipe_tower_data(extruders_count).brim_width;

            //         int plate_idx = print.get_plate_index();
            //         Vec3d plate_origin = print.get_plate_origin();
            //         double wipe_tower_x = config.wipe_tower_x.get_at(plate_idx) + plate_origin(0);
            //         double wipe_tower_y = config.wipe_tower_y.get_at(plate_idx) + plate_origin(1);
            //         m_shells.volumes.load_wipe_tower_preview(1000, wipe_tower_x, wipe_tower_y, config.prime_tower_width, depth, max_z, config.wipe_tower_rotation_angle,
                //             !print.is_step_done(psWipeTower), brim_width, initialized);
        //     }
    // }

    // remove modifiers
    while (true) {
        GLVolumePtrs::iterator it = std::find_if(m_shells.volumes.volumes.begin(), m_shells.volumes.volumes.end(), [](GLVolume* volume) { return volume->is_modifier; });
        if (it != m_shells.volumes.volumes.end()) {
            // the cut-offs are kept by volume index, so each goes with its volume
            if (const size_t index = std::distance(m_shells.volumes.volumes.begin(), it); index < m_shells.flat_face_normal_z.size())
                m_shells.flat_face_normal_z.erase(m_shells.flat_face_normal_z.begin() + index);
            delete (*it);
            m_shells.volumes.volumes.erase(it);
        }
        else
            break;
    }

    for (GLVolume* volume : m_shells.volumes.volumes) {
        volume->zoom_to_volumes = false;
        volume->color.a(0.5f);
        volume->force_native_color = true;
        volume->set_render_color();
        //BBS: add shell bounding box logic
        m_shell_bounding_box.merge(volume->transformed_bounding_box());
    }

    //BBS: always load shell when preview
    m_shells.print_id = print.id().id;
    m_shells.print_modify_count = print.get_modified_count();
    m_shells.previewing = true;
    update_shell_wipe_tower(print, initialized);
    BOOST_LOG_TRIVIAL(debug) << __FUNCTION__ << boost::format(": shell loaded, id change to %1%, modify_count %2%, object count %3%, glvolume count %4%")
        % m_shells.print_id % m_shells.print_modify_count % object_count %m_shells.volumes.volumes.size();
}

ColorRGBA GCodeViewer::shown_filament_color(ColorRGBA color) const
{
    if (!m_viewer.is_translucent_filaments())
        color.a(1.0f);
    return color;
}

void GCodeViewer::render_translucent_toolpaths(int canvas_width, int canvas_height)
{
    if (!m_viewer.has_translucent_toolpaths())
        return;

    const Camera& camera = wxGetApp().plater()->get_camera();
    m_viewer.render_translucent(libvgcode::convert(static_cast<Matrix4f>(camera.get_view_matrix().matrix().cast<float>())),
                                libvgcode::convert(static_cast<Matrix4f>(camera.get_projection_matrix().matrix().cast<float>())));
    glsafe(::glEnable(GL_DEPTH_TEST));
    render_markers(canvas_width, canvas_height);
}

// The prime tower as it was sliced, so that the solid model shows what the print shows. It keeps its
// opaque colour, so it never appears among the translucent shells, and stays out of their bounding box.
void GCodeViewer::update_shell_wipe_tower(const Print& print, bool initialized)
{
    const bool with_wipe_tower = solid_model_enabled() && print.is_step_done(psWipeTower) && print.wipe_tower_data().wipe_tower_mesh_data;
    if (with_wipe_tower == m_shells.with_wipe_tower)
        return;
    m_shells.with_wipe_tower = with_wipe_tower;
    GLVolumePtrs& volumes = m_shells.volumes.volumes;
    if (!with_wipe_tower) {
        volumes.erase(std::remove_if(volumes.begin(), volumes.end(), [](GLVolume* volume) {
            if (!volume->is_wipe_tower)
                return false;
            delete volume;
            return true;
        }), volumes.end());
        return;
    }
    const PrintConfig& config = print.config();
    const int plate_idx = print.get_plate_index();
    const Vec3d plate_origin = print.get_plate_origin();
    const float x = static_cast<float>(config.wipe_tower_x.get_at(plate_idx) + plate_origin.x());
    const float y = static_cast<float>(config.wipe_tower_y.get_at(plate_idx) + plate_origin.y());
    const size_t first_new = volumes.size();
    m_shells.volumes.load_real_wipe_tower_preview(1000 + plate_idx, x, y, print.wipe_tower_data().wipe_tower_mesh_data->real_wipe_tower_mesh,
                                                  print.wipe_tower_data().wipe_tower_mesh_data->real_brim_mesh, true,
                                                  static_cast<float>(config.wipe_tower_rotation_angle), false, initialized);
    for (size_t i = first_new; i < volumes.size(); ++i) {
        volumes[i]->zoom_to_volumes = false;
        volumes[i]->force_native_color = true;
        volumes[i]->set_render_color();
    }
}

void GCodeViewer::render_toolpaths()
{
    const Camera& camera = wxGetApp().plater()->get_camera();
    Matrix4f view = camera.get_view_matrix().matrix().cast<float>();
    // Belt "designed" (upright) view is produced by back-transforming the toolpath
    // GEOMETRY into model space at load time (see load_as_gcode ->
    // BeltTransformPipeline::build_gcode_back_transform -> libvgcode::convert). The camera is left untouched
    // here; transforming the view as well would double-apply the inverse. Baking the
    // transform into the geometry (not the camera) also keeps the bed and toolpaths in
    // the same frame so they stay aligned.
    const libvgcode::Mat4x4 converted_view_matrix = libvgcode::convert(view);
    const libvgcode::Mat4x4 converted_projetion_matrix = libvgcode::convert(static_cast<Matrix4f>(camera.get_projection_matrix().matrix().cast<float>()));
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    m_viewer.set_cog_marker_scale_factor(m_cog_marker_fixed_screen_size ? 10.0f * m_cog_marker_size * camera.get_inv_zoom() : m_cog_marker_size);
    m_viewer.set_tool_marker_scale_factor(m_tool_marker_fixed_screen_size ? 10.0f * m_tool_marker_size * camera.get_inv_zoom() : m_tool_marker_size);
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    m_viewer.render(converted_view_matrix, converted_projetion_matrix);

#if ENABLE_NEW_GCODE_VIEWER_DEBUG
    if (is_legend_shown()) {
        ImGuiWrapper& imgui = *wxGetApp().imgui();
        const Size cnv_size = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size();
        imgui.set_next_window_pos(static_cast<float>(cnv_size.get_width()), 0.0f, ImGuiCond_Always, 1.0f, 0.0f);
        imgui.begin(std::string("LibVGCode Viewer Debug"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize);

        if (ImGui::BeginTable("Data", 2)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "# vertices");
            ImGui::TableSetColumnIndex(1);
            ImGuiWrapper::text(std::to_string(m_viewer.get_vertices_count()));

            ImGui::Separator();

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "cpu memory");
            ImGui::TableSetColumnIndex(1);
            ImGuiWrapper::text(format_memsize(m_viewer.get_used_cpu_memory()));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "gpu memory");
            ImGui::TableSetColumnIndex(1);
            ImGuiWrapper::text(format_memsize(m_viewer.get_used_gpu_memory()));

            ImGui::Separator();

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "layers range");
            ImGui::TableSetColumnIndex(1);
            const libvgcode::Interval& layers_range = m_viewer.get_layers_view_range();
            ImGuiWrapper::text(std::to_string(layers_range[0]) + " - " + std::to_string(layers_range[1]));

            glsafe(::glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "view range (enabled)");
            ImGui::TableSetColumnIndex(1);
            const libvgcode::Interval& enabled_view_range = m_viewer.get_view_enabled_range();
            ImGuiWrapper::text(std::to_string(enabled_view_range[0]) + " - " + std::to_string(enabled_view_range[1]) + " | " +
                std::to_string(m_viewer.get_vertex_at(enabled_view_range[0]).gcode_id) + " - " +
                std::to_string(m_viewer.get_vertex_at(enabled_view_range[1]).gcode_id));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "view range (visible)");
            ImGui::TableSetColumnIndex(1);
            const libvgcode::Interval& visible_view_range = m_viewer.get_view_visible_range();
            ImGuiWrapper::text(std::to_string(visible_view_range[0]) + " - " + std::to_string(visible_view_range[1]) + " | " +
                std::to_string(m_viewer.get_vertex_at(visible_view_range[0]).gcode_id) + " - " +
                std::to_string(m_viewer.get_vertex_at(visible_view_range[1]).gcode_id));

            auto add_range_property_row = [&imgui](const std::string& label, const std::array<float, 2>& range) {
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, label);
                ImGui::TableSetColumnIndex(1);
                char buf[128];
                sprintf(buf, "%.3f - %.3f", range[0], range[1]);
                ImGuiWrapper::text(buf);
            };

            add_range_property_row("height range", m_viewer.get_color_range(libvgcode::EViewType::Height).get_range());
            add_range_property_row("width range", m_viewer.get_color_range(libvgcode::EViewType::Width).get_range());
            add_range_property_row(m_viewer.is_overhang_percentage() ? "overhang percentage range" : "overhang degree range",
                m_viewer.get_color_range(libvgcode::EViewType::Overhang).get_range());
            add_range_property_row("speed range", m_viewer.get_color_range(libvgcode::EViewType::Speed).get_range());
            add_range_property_row("acceleration range", m_viewer.get_color_range(libvgcode::EViewType::Acceleration).get_range());
            add_range_property_row("jerk range", m_viewer.get_color_range(libvgcode::EViewType::Jerk).get_range());
            add_range_property_row("fan speed range", m_viewer.get_color_range(libvgcode::EViewType::FanSpeed).get_range());
            add_range_property_row("temperature range", m_viewer.get_color_range(libvgcode::EViewType::Temperature).get_range());
// ORCA: Add Pressure Advance visualization support
            add_range_property_row("pressure advance range", m_viewer.get_color_range(libvgcode::EViewType::PressureAdvance).get_range());
            add_range_property_row("volumetric rate range", m_viewer.get_color_range(libvgcode::EViewType::VolumetricFlowRate).get_range());
            add_range_property_row("layer time linear range", m_viewer.get_color_range(libvgcode::EViewType::LayerTimeLinear).get_range());
            add_range_property_row("layer time logarithmic range", m_viewer.get_color_range(libvgcode::EViewType::LayerTimeLogarithmic).get_range());

            ImGui::EndTable();
        }

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
        ImGui::Separator();

        if (ImGui::BeginTable("Cog", 2)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Cog marker scale factor");
            ImGui::TableSetColumnIndex(1);
            ImGuiPureWrap::text(std::to_string(get_cog_marker_scale_factor()));

            ImGui::EndTable();
        }

        ImGui::Separator();

        if (ImGui::BeginTable("Tool", 2)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Tool marker scale factor");
            ImGui::TableSetColumnIndex(1);
            ImGuiPureWrap::text(std::to_string(m_viewer.get_tool_marker_scale_factor()));

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Tool marker z offset");
            ImGui::TableSetColumnIndex(1);
            float tool_z_offset = m_viewer.get_tool_marker_offset_z();
            if (imgui.slider_float("##ToolZOffset", &tool_z_offset, 0.0f, 1.0f))
                m_viewer.set_tool_marker_offset_z(tool_z_offset);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Tool marker color");
            ImGui::TableSetColumnIndex(1);
            const libvgcode::Color& color = m_viewer.get_tool_marker_color();
            std::array<float, 3> c = { static_cast<float>(color[0]) / 255.0f, static_cast<float>(color[1]) / 255.0f, static_cast<float>(color[2]) / 255.0f };
            if (ImGui::ColorPicker3("##ToolColor", c.data())) {
                m_viewer.set_tool_marker_color({ static_cast<uint8_t>(c[0] * 255.0f),
                                                  static_cast<uint8_t>(c[1] * 255.0f),
                                                  static_cast<uint8_t>(c[2] * 255.0f) });
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiPureWrap::text_colored(ImGuiPureWrap::COL_ORANGE_LIGHT, "Tool marker alpha");
            ImGui::TableSetColumnIndex(1);
            float tool_alpha = m_viewer.get_tool_marker_alpha();
            if (imgui.slider_float("##ToolAlpha", &tool_alpha, 0.25f, 0.75f))
                m_viewer.set_tool_marker_alpha(tool_alpha);

            ImGui::EndTable();
        }
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

        ImGui::Separator();
        if (ImGui::BeginTable("Radii", 2)) {

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "Travels radius");
            ImGui::TableSetColumnIndex(1);
            float travels_radius = m_viewer.get_travels_radius();
            ImGui::SetNextItemWidth(200.0f);
            if (imgui.slider_float("##TravelRadius", &travels_radius, 0.05f, 0.5f))
                m_viewer.set_travels_radius(travels_radius);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, "Wipes radius");
            ImGui::TableSetColumnIndex(1);
            float wipes_radius = m_viewer.get_wipes_radius();
            ImGui::SetNextItemWidth(200.0f);
            if (imgui.slider_float("##WipesRadius", &wipes_radius, 0.05f, 0.5f))
                m_viewer.set_wipes_radius(wipes_radius);

            ImGui::EndTable();
        }
        imgui.end();
    }
#endif // ENABLE_NEW_GCODE_VIEWER_DEBUG
}

void GCodeViewer::render_shells()
{
    //BBS: add shell previewing logic
    if ((!m_shells.previewing && !m_shells.visible) || m_shells.volumes.empty())
        //if (!m_shells.visible || m_shells.volumes.empty())
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (shader == nullptr)
        return;

    glsafe(::glDepthMask(GL_FALSE));

    shader->start_using();
    shader->set_uniform("emission_factor", 0.1f);
    const Camera& camera = wxGetApp().plater()->get_camera();
    shader->set_uniform("z_far", camera.get_far_z());
    shader->set_uniform("z_near", camera.get_near_z());
    m_shells.volumes.render(GLVolumeCollection::ERenderType::Transparent, false, camera.get_view_matrix(), camera.get_projection_matrix());
    shader->set_uniform("emission_factor", 0.0f);
    shader->stop_using();

    glsafe(::glDepthMask(GL_TRUE));
}

// The sliced objects and the prime tower drawn opaque, in their filament colours, cut to the
// visible layer range by the shader's z range. The toolpaths of the range's bottom and top layers
// are drawn afterwards and cap the cut.
// The layers at the range's ends are drawn as toolpaths, so the solid runs from the top of the
// bottom ones to the bottom of the top ones. A face of the model in either plane would otherwise
// fight the toolpaths for the same pixels and flicker while dragging.
// The layer heights are the toolpaths', which the printer's z offset is already taken out of, so
// they are in the shells' frame as they are.
// A layer with no extrusion has no height of its own; the nearest one below stands in for it.
std::optional<std::array<float, 2>> GCodeViewer::solid_model_z_range() const
{
    auto layer_top = [this](size_t id) {
        float z = m_viewer.get_layer_z(id);
        while (z == 0.0f && id > 0)
            z = m_viewer.get_layer_z(--id);
        return z;
    };
    const libvgcode::Interval whole = m_viewer.get_reduced_detail_whole_layers();
    const float z_top = (whole[1] > 0) ? layer_top(whole[1] - 1) - 0.001f : -FLT_MAX;
    const float z_bottom = layer_top(whole[0]) + 0.001f;
    // the toolpaths cover the whole range
    if (z_top <= z_bottom)
        return std::nullopt;
    return std::array<float, 2>{ z_bottom, z_top };
}

void GCodeViewer::init_solid_model_caps(const std::array<float, 2>& z_range, std::array<SolidModelCap, 3>& caps) const
{
    const auto [z_bottom, z_top] = z_range;
    auto init_quad = [](SolidModelCap& cap, const Vec3f& center, const Vec3f& u, const Vec3f& v) {
        GLModel::Geometry data;
        data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
        data.reserve_vertices(4);
        data.reserve_indices(6);
        data.add_vertex(Vec3f(center - u - v));
        data.add_vertex(Vec3f(center + u - v));
        data.add_vertex(Vec3f(center + u + v));
        data.add_vertex(Vec3f(center - u + v));
        data.add_triangle(0, 1, 2);
        data.add_triangle(0, 2, 3);
        cap.quad.init_from(std::move(data));
    };
    const Vec3f box_min = m_paths_bounding_box.min.cast<float>();
    const Vec3f box_max = m_paths_bounding_box.max.cast<float>();
    const Vec3f box_center = 0.5f * (box_min + box_max);
    const float margin = 1.0f;
    const Vec3f half_x(0.5f * (box_max.x() - box_min.x()) + margin, 0.0f, 0.0f);
    const Vec3f half_y(0.0f, 0.5f * (box_max.y() - box_min.y()) + margin, 0.0f);
    if (m_viewer.get_layers_view_range()[0] > 0) {
        SolidModelCap& cap = caps[0];
        init_quad(cap, Vec3f(box_center.x(), box_center.y(), z_bottom), half_x, half_y);
        cap.count_z_range = { z_bottom, FLT_MAX };
        cap.quad_plane = m_clipping_plane;
        cap.color_index = 0;
    }
    if (z_top > -FLT_MAX) {
        SolidModelCap& cap = caps[1];
        init_quad(cap, Vec3f(box_center.x(), box_center.y(), z_top), half_x, half_y);
        cap.count_z_range = { -FLT_MAX, z_top };
        cap.quad_plane = m_clipping_plane;
        cap.color_index = 1;
    }
    // the section view cuts the solid as it cuts the toolpaths; nothing else sets a plane on the shells
    if (m_clipping_plane[0] != 0.0f || m_clipping_plane[1] != 0.0f || m_clipping_plane[2] != 0.0f) {
        SolidModelCap& cap = caps[2];
        const Vec3f normal(m_clipping_plane[0], m_clipping_plane[1], m_clipping_plane[2]);
        const Vec3f on_plane = box_center - (normal.dot(box_center) + m_clipping_plane[3]) * normal;
        // the in-plane axes, turned from the unit axis the normal leans on least
        const Vec3f leaning = normal.cwiseAbs();
        const Vec3f axis = (leaning.x() <= leaning.y() && leaning.x() <= leaning.z()) ? Vec3f::UnitX() :
                           (leaning.y() <= leaning.z()) ? Vec3f::UnitY() : Vec3f::UnitZ();
        const Vec3f u = normal.cross(axis).normalized();
        const Vec3f v = normal.cross(u);
        const float reach = 0.5f * (box_max - box_min).norm() + margin;
        init_quad(cap, on_plane, reach * u, reach * v);
        cap.count_plane = m_clipping_plane;
        cap.quad_z_range = { z_bottom, z_top };
        cap.color_index = 2;
    }
}

void GCodeViewer::render_solid_model(int canvas_width, int canvas_height)
{
    if (m_shells.volumes.empty())
        return;
    // gouraud_light has no z range, so it could not cut the model
    GLShaderProgram* shader = wxGetApp().get_shader("gouraud");
    if (shader == nullptr)
        return;
    const std::optional<std::array<float, 2>> z_range = solid_model_z_range();
    if (!z_range.has_value())
        return;
    const auto [z_bottom, z_top] = *z_range;
    const libvgcode::Interval& layers = m_viewer.get_layers_view_range();
    const libvgcode::Interval whole = m_viewer.get_reduced_detail_whole_layers();

    // the volumes wear the solid's colours for the frame, over their own filament colours
    update_solid_model_colors(whole);
    const SolidModelColors& colors = m_solid_model_colors;
    // The layers the solid stands for are never the ones a slider thumb lights, so the solid
    // wears what the toolpath shader gives the rest of the print: dimmed to the preference's
    // brightness while the viewer dims the layers around the inspected ones, dark grey while the
    // moves slider is short of the top layer's end; see libvgcode::ViewerImpl::set_layer_colors().
    const bool top_layer_only = m_viewer.is_top_layer_only_view_range();
    const bool moves_short = m_viewer.get_view_full_range()[1] != m_viewer.get_view_visible_range()[1];
    const bool inspecting = layers[0] > 0 || layers[1] + 1 < m_viewer.get_layers_count() || moves_short;
    const bool dimmed = top_layer_only && inspecting && m_viewer.is_dim_previous_layers();
    const bool greyed = !dimmed && top_layer_only && moves_short;
    auto shade = [dimmed, greyed, brightness = m_viewer.get_dim_previous_layers_brightness()](const ColorRGBA& color) {
        if (greyed)
            return ColorRGBA(64.0f / 255.0f, 64.0f / 255.0f, 64.0f / 255.0f, 1.0f);
        if (dimmed)
            return ColorRGBA(brightness * color.r(), brightness * color.g(), brightness * color.b(), 1.0f);
        return ColorRGBA(color.r(), color.g(), color.b(), 1.0f);
    };
    std::vector<ColorRGBA> own_colors;
    own_colors.reserve(m_shells.volumes.volumes.size());
    // the tower draws itself in its own colours and leaves the volume's at the default; one list per volume
    std::vector<std::vector<ColorRGBA>> own_tower_colors(m_shells.volumes.volumes.size());
    std::vector<GLVolumeCollection::FlatFaces> flat_faces(m_shells.volumes.volumes.size());
    for (size_t k = 0; k < m_shells.volumes.volumes.size(); ++k) {
        GLVolume* volume = m_shells.volumes.volumes[k];
        own_colors.push_back(volume->color);
        const std::optional<ColorRGBA>& body = colors.bodies[k].body;
        if (auto* tower = dynamic_cast<GLWipeTowerVolume*>(volume); tower != nullptr) {
            own_tower_colors[k] = tower->colors();
            for (ColorRGBA& color : tower->colors())
                color = shade(body.value_or(color));
        }
        volume->color = shade(body.value_or(volume->color));
        volume->set_render_color();
        for (size_t f = 0; f < 2; ++f) {
            if (const std::optional<ColorRGBA>& face = colors.bodies[k].faces[f]; face.has_value())
                flat_faces[k].colors[f] = shade(*face);
        }
        if (k < m_shells.flat_face_normal_z.size())
            flat_faces[k].normal_z = m_shells.flat_face_normal_z[k];
    }
    m_shells.volumes.set_flat_faces(std::move(flat_faces));
    m_shells.volumes.set_z_range(z_bottom, z_top);
    // the section view cuts the solid as it cuts the toolpaths
    m_shells.volumes.set_clipping_plane({ m_clipping_plane[0], m_clipping_plane[1], m_clipping_plane[2], m_clipping_plane[3] });

    shader->start_using();
    // The realistic view's shadow map, bound by the canvas for the toolpaths, shades the solid
    // too, under the same light; both are off when the map is not there. The 3D view leaves its
    // own settings on the shared program, so each is set here.
    shader->set_uniform("shadow_map", m_shadow_map.texture_unit);
    shader->set_uniform("shadow_light_vp", m_shadow_map.light_view_projection);
    shader->set_uniform("shadow_map_texel", m_shadow_map.texel_size);
    shader->set_uniform("shadow_intensity", m_shadow_map.intensity);
    shader->set_uniform("use_static_light", true);
    shader->set_uniform("static_light_dir", m_light_top_dir);
    const Camera& camera = wxGetApp().plater()->get_camera();
    shader->set_uniform("z_far", camera.get_far_z());
    shader->set_uniform("z_near", camera.get_near_z());
    m_shells.volumes.render(GLVolumeCollection::ERenderType::Opaque, false, camera.get_view_matrix(), camera.get_projection_matrix());
    // the program keeps the last body's value, and not every user of it goes through the collection
    shader->set_uniform("use_flat_face_colors", false);
    shader->stop_using();

    // The cut faces, one cap of one body at a time. A pixel looks into a body through a cut where,
    // with the depth test off and the body cut at that cap alone, its back faces outnumber its
    // front faces: zero where the ray misses the body or crosses it whole, one where it leaves
    // through the opening, which is where the cap plane lies inside the body. Counted with two
    // cuts at once the body is an open tube, and a ray through both openings would count as
    // closed, one in through a wall and out through the other opening as open. There a quad in
    // the cut plane, in the colour of the infill it is cut under darkened, or the body's own,
    // stands in for the material, so that a sparse layer on the cut shows a solid inside between
    // its lines rather than whatever lies further down. The section view's plane is one more
    // cut: its cap is counted on the body cut by it alone and drawn between the heights of the
    // other two, and theirs are drawn on its kept side.
    GLShaderProgram* cap_shader = wxGetApp().get_shader("flat_clip");
    if (cap_shader != nullptr) {
        std::array<SolidModelCap, 3> caps;
        init_solid_model_caps(*z_range, caps);
        glsafe(::glEnable(GL_STENCIL_TEST));
        for (size_t n = 0; n < m_shells.volumes.volumes.size(); ++n) {
            GLVolume* volume = m_shells.volumes.volumes[n];
            const auto* tower = dynamic_cast<const GLWipeTowerVolume*>(volume);
            const Transform3d world_matrix = volume->world_matrix();
            for (SolidModelCap& cap : caps) {
                if (!cap.quad.is_initialized())
                    continue;
                begin_cap_count();
                glsafe(::glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE));
                // The body is drawn directly, on the uniforms the pass above left on the program: the
                // collection's render would build the full preset config and sort every volume, per body.
                shader->start_using();
                shader->set_uniform("z_range", cap.count_z_range);
                shader->set_uniform("clipping_plane", cap.count_plane);
                shader->set_uniform("volume_world_matrix", world_matrix);
                shader->set_uniform("view_model_matrix", camera.get_view_matrix() * world_matrix);
                volume->render();
                shader->stop_using();
                glsafe(::glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE));
                end_cap_count();

                ColorRGBA inside = volume->color;
                if (tower != nullptr && !tower->colors().empty())
                    inside = tower->colors().front();
                if (cap.color_index.has_value()) {
                    if (const std::optional<ColorRGBA>& sampled = colors.bodies[n].caps[*cap.color_index]; sampled.has_value())
                        inside = shade(*sampled);
                }
                inside = ColorRGBA(0.55f * inside.r(), 0.55f * inside.g(), 0.55f * inside.b(), 1.0f);
                cap_shader->start_using();
                cap_shader->set_uniform("view_model_matrix", camera.get_view_matrix());
                cap_shader->set_uniform("projection_matrix", camera.get_projection_matrix());
                cap_shader->set_uniform("volume_world_matrix", Transform3d::Identity());
                cap_shader->set_uniform("z_range", cap.quad_z_range);
                cap_shader->set_uniform("clipping_plane", cap.quad_plane);
                cap.quad.set_color(inside);
                cap.quad.render();
                cap_shader->stop_using();
            }
        }
        glsafe(::glEnable(GL_CULL_FACE));
        glsafe(::glStencilMask(0xFF));
        glsafe(::glDisable(GL_STENCIL_TEST));
    }

    m_shells.volumes.set_z_range(-FLT_MAX, FLT_MAX);
    m_shells.volumes.set_flat_faces({});
    for (size_t k = 0; k < m_shells.volumes.volumes.size(); ++k) {
        GLVolume* volume = m_shells.volumes.volumes[k];
        if (auto* tower = dynamic_cast<GLWipeTowerVolume*>(volume); tower != nullptr)
            tower->colors() = own_tower_colors[k];
        volume->color = own_colors[k];
        volume->set_render_color();
    }
}

// The solid stands in for the toolpaths, so it takes their colours in the view that colours them by
// something other than the filament: each body the outer wall's, its faces that point up the top
// surfaces' and those that point down the bridges' or bottom surfaces', each layer cap the infill's
// of the layer it is cut under, sparse if the layer has any, else solid, the section view's cap the
// infill's over all the layers, and the tower its own role's, each from the toolpaths within the
// body's own footprint, so that objects printed at different grades keep their own. The views that
// colour by filament leave every body its own colour. The bodies and the section view's cap are
// sampled over the layers the solid stands for and each layer cap in its own layer, each colour
// that of the vertex the viewer picks to represent the role there, so a view that grades the
// toolpaths, by speed or fan, shows the solid in the grade most of that role was printed at. The
// bodies are sampled once, as the drag begins, and held while a slider drag moves the span: sampled
// again at every step, the grade would flip with the layers the sample happens to fall on. The
// section view's cap is held with them; each layer cap follows its own layer.
void GCodeViewer::update_solid_model_colors(const libvgcode::Interval& whole_layers)
{
    SolidModelColors& colors = m_solid_model_colors;
    const libvgcode::EViewType view_type = m_viewer.get_view_type();
    const std::vector<GLVolume*>& volumes = m_shells.volumes.volumes;
    const bool held = colors.valid && colors.view_type == view_type && colors.bodies.size() == volumes.size();
    if (held && colors.whole_layers == whole_layers)
        return;
    if (!held) {
        colors = SolidModelColors();
        colors.valid = true;
        colors.view_type = view_type;
        colors.bodies.resize(volumes.size());
    }
    colors.whole_layers = whole_layers;
    if (view_type == libvgcode::EViewType::Summary || view_type == libvgcode::EViewType::ColorPrint || view_type == libvgcode::EViewType::Tool)
        return;

    using Role = libvgcode::EGCodeExtrusionRole;
    auto sample = [this](const libvgcode::Interval& layers, std::initializer_list<Role> roles, const libvgcode::XYBox& box) -> std::optional<ColorRGBA> {
        for (Role role : roles) {
            const size_t id = m_viewer.find_extrusion_vertex(layers, role, box);
            if (id < m_viewer.get_vertices_count())
                return libvgcode::convert(m_viewer.get_vertex_color(m_viewer.get_vertex_at(id)));
        }
        return std::nullopt;
    };
    const std::initializer_list<Role> walls = { Role::ExternalPerimeter, Role::Perimeter, Role::OverhangPerimeter };
    const std::initializer_list<Role> tower_role = { Role::WipeTower };
    const std::initializer_list<Role> up_faces = { Role::TopSolidInfill };
    // a face that points down above the first layer is printed over air or over a support
    const std::initializer_list<Role> down_faces = { Role::BridgeInfill, Role::BottomSurface };
    const std::initializer_list<Role> infill = { Role::InternalInfill, Role::SolidInfill, Role::TopSolidInfill, Role::BottomSurface,
                                                 Role::BridgeInfill, Role::InternalBridgeInfill, Role::Ironing };
    for (size_t n = 0; n < volumes.size(); ++n) {
        const GLVolume* volume = volumes[n];
        const bool tower = dynamic_cast<const GLWipeTowerVolume*>(volume) != nullptr;
        // the walls' centrelines lie within the outline, pushed out by a compensation at most
        const BoundingBoxf3& footprint = volume->transformed_bounding_box();
        const float margin = 1.0f;
        const libvgcode::XYBox box{ { static_cast<float>(footprint.min.x()) - margin, static_cast<float>(footprint.min.y()) - margin },
                                    { static_cast<float>(footprint.max.x()) + margin, static_cast<float>(footprint.max.y()) + margin } };
        SolidModelColors::Body& body = colors.bodies[n];
        if (!held) {
            body.body = sample(whole_layers, tower ? tower_role : walls, box);
            if (!tower)
                body.faces = { sample(whole_layers, up_faces, box), sample(whole_layers, down_faces, box) };
            // the section view's cut may cross any of the layers, so it is sampled over all of them, as the body is
            body.caps[2] = tower ? std::nullopt : sample(whole_layers, infill, box);
            if (!body.caps[2].has_value())
                body.caps[2] = body.body;
        }
        for (size_t k = 0; k < 2; ++k) {
            body.caps[k] = tower ? std::nullopt : sample({ whole_layers[k], whole_layers[k] }, infill, box);
            if (!body.caps[k].has_value())
                body.caps[k] = body.body;
        }
    }
}

//BBS
void GCodeViewer::render_all_plates_stats(const std::vector<const GCodeProcessorResult*>& gcode_result_list, bool show /*= true*/) const {
    if (!show || gcode_result_list.empty())
        return;
    for (auto gcode_result : gcode_result_list) {
        if (!gcode_result || gcode_result->moves.empty())
            return;
    }
    ImGuiWrapper& imgui = *wxGetApp().imgui();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * m_scale); // ORCA add window rounding to modernize / match style
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0, 10.0 * m_scale));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.0f, 1.0f, 1.0f, 0.6f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.00f, 0.68f, 0.26f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.00f, 0.68f, 0.26f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0.42f, 0.42f, 0.42f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0.93f, 0.93f, 0.93f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(0.93f, 0.93f, 0.93f, 1.00f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(340.f * m_scale * imgui.scaled(1.0f / 15.0f), 0));

    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), 0, ImVec2(0.5f, 0.5f));
    ImGui::Begin(_L("Statistics of All Plates").c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    std::vector<float> filament_diameters = gcode_result_list.front()->filament_diameters;
    std::vector<float> filament_densities = gcode_result_list.front()->filament_densities;
    std::vector<ColorRGBA> filament_colors;
    decode_colors(wxGetApp().plater()->get_extruder_colors_from_plater_config(gcode_result_list.back()), filament_colors);

    for (int i = 0; i < filament_colors.size(); i++) {
        filament_colors[i] = adjust_color_for_rendering(filament_colors[i]);
    }

    const auto sofit_remaining = SOFIT::all_plates_projection(gcode_result_list);
    bool imperial_units = wxGetApp().app_config->get("use_inches") == "1";
    float window_padding = 4.0f * m_scale;
    const float icon_size = ImGui::GetTextLineHeight() * 0.7;
    std::map<std::string, float> offsets;
    std::map<int, double> model_volume_of_extruders_all_plates; // map<extruder_idx, volume>
    std::map<int, double> flushed_volume_of_extruders_all_plates; // map<extruder_idx, flushed volume>
    std::map<int, double> wipe_tower_volume_of_extruders_all_plates; // map<extruder_idx, flushed volume>
    std::map<int, double> support_volume_of_extruders_all_plates; // map<extruder_idx, flushed volume>
    std::vector<double> model_used_filaments_m_all_plates;
    std::vector<double> model_used_filaments_g_all_plates;
    std::vector<double> flushed_filaments_m_all_plates;
    std::vector<double> flushed_filaments_g_all_plates;
    std::vector<double> wipe_tower_used_filaments_m_all_plates;
    std::vector<double> wipe_tower_used_filaments_g_all_plates;
    std::vector<double> support_used_filaments_m_all_plates;
    std::vector<double> support_used_filaments_g_all_plates;
    float total_time_all_plates = 0.0f;
    float total_cost_all_plates = 0.0f;
    bool show_detailed_statistics_page = false;
    struct ColumnData {
        enum {
            Model = 1,
            Flushed = 2,
            WipeTower = 4,
            Support = 1 << 3,
        };
    };
    int displayed_columns = 0;
    auto max_width = [](const std::vector<std::string>& items, const std::string& title, float extra_size = 0.0f) {
        float ret = ImGui::CalcTextSize(title.c_str()).x;
        for (const std::string& item : items) {
            ret = std::max(ret, extra_size + ImGui::CalcTextSize(item.c_str()).x);
        }
        return ret;
    };
    auto calculate_offsets = [max_width, window_padding](const std::vector<std::pair<std::string, std::vector<std::string>>>& title_columns, float extra_size = 0.0f) {
        const ImGuiStyle& style = ImGui::GetStyle();
        std::vector<float> offsets;
        offsets.push_back(max_width(title_columns[0].second, title_columns[0].first, extra_size) + 3.0f * style.ItemSpacing.x + style.WindowPadding.x);
        for (size_t i = 1; i < title_columns.size() - 1; i++)
            offsets.push_back(offsets.back() + max_width(title_columns[i].second, title_columns[i].first) + style.ItemSpacing.x);
        if (title_columns.back().first == _u8L("Display"))
            offsets.back() = ImGui::GetWindowWidth() - ImGui::CalcTextSize(_u8L("Display").c_str()).x - ImGui::GetFrameHeight() / 2 - 2 * window_padding;

        float average_col_width = ImGui::GetWindowWidth() / static_cast<float>(title_columns.size());
        std::vector<float> ret;
        ret.push_back(0);
        for (size_t i = 1; i < title_columns.size(); i++) {
            ret.push_back(std::max(offsets[i - 1], i * average_col_width));
        }

        return ret;
    };
    auto append_item = [icon_size, &imgui, &window_padding, &draw_list, this](const ColorRGBA& color, const std::vector<std::pair<std::string, float>>& columns_offsets, bool negative_remaining)
    {
        // render icon
        ImVec2 pos = ImVec2(ImGui::GetCursorScreenPos().x + window_padding * 3, ImGui::GetCursorScreenPos().y);

        add_swatch(draw_list, { pos.x + 1.0f * m_scale, pos.y + 3.0f * m_scale }, { pos.x + icon_size - 1.0f * m_scale, pos.y + icon_size + 1.0f * m_scale }, color);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(20.0 * m_scale, 6.0 * m_scale));

        // render selectable
        ImGui::Dummy({ 0.0, 0.0 });
        ImGui::SameLine();

        // render column item
        {
            float dummy_size = ImGui::GetStyle().ItemSpacing.x + icon_size;
            ImGui::SameLine(dummy_size);
            imgui.text(columns_offsets[0].first);

            for (auto i = 1; i < columns_offsets.size(); i++) {
                ImGui::SameLine(columns_offsets[i].second);
                const bool red = negative_remaining && i + 1 == columns_offsets.size();
                if (red) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.25f, 0.25f, 1.0f));
                imgui.text(columns_offsets[i].first);
                if (red) ImGui::PopStyleColor();
            }
        }

        ImGui::PopStyleVar(1);
    };
    auto append_headers = [&imgui](const std::vector<std::pair<std::string, float>>& title_offsets) {
        for (size_t i = 0; i < title_offsets.size(); i++) {
            ImGui::SameLine(title_offsets[i].second);
            imgui.bold_text(title_offsets[i].first);
        }
        ImGui::Separator();
    };
    auto get_used_filament_from_volume = [imperial_units, &filament_diameters, &filament_densities](double volume, int extruder_id) {
        double koef = imperial_units ? 1.0 / GizmoObjectManipulation::in_to_mm : 0.001;
        std::pair<double, double> ret = { koef * volume / (PI * sqr(0.5 * filament_diameters[extruder_id])),
                                            volume * filament_densities[extruder_id] * 0.001 };
        return ret;
    };

    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine();
    // title and item data
    {
        PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
        for (auto plate : plate_list.get_nonempty_plate_list())
        {
            auto plate_print_statistics = plate->get_slice_result()->print_statistics;
            auto plate_extruders = plate->get_extruders(true);
            auto max_extruders_colors = wxGetApp().plater()->get_extruders_colors().size();
            for (size_t extruder_id : plate_extruders) {
                extruder_id -= 1;
                // Skip stale/overflow extruder indices (e.g. from object assignments that outlived a
                // filament-count change) so downstream per-extruder lookups stay in range. Ported
                // from BambuStudio (STUDIO-15763).
                if (extruder_id >= max_extruders_colors)
                    continue;
                if (plate_print_statistics.model_volumes_per_extruder.find(extruder_id) == plate_print_statistics.model_volumes_per_extruder.end())
                    model_volume_of_extruders_all_plates[extruder_id] += 0;
                else {
                    double model_volume = plate_print_statistics.model_volumes_per_extruder.at(extruder_id);
                    model_volume_of_extruders_all_plates[extruder_id] += model_volume;
                }
                if (plate_print_statistics.flush_per_filament.find(extruder_id) == plate_print_statistics.flush_per_filament.end())
                    flushed_volume_of_extruders_all_plates[extruder_id] += 0;
                else {
                    double flushed_volume = plate_print_statistics.flush_per_filament.at(extruder_id);
                    flushed_volume_of_extruders_all_plates[extruder_id] += flushed_volume;
                }
                if (plate_print_statistics.wipe_tower_volumes_per_extruder.find(extruder_id) == plate_print_statistics.wipe_tower_volumes_per_extruder.end())
                    wipe_tower_volume_of_extruders_all_plates[extruder_id] += 0;
                else {
                    double wipe_tower_volume = plate_print_statistics.wipe_tower_volumes_per_extruder.at(extruder_id);
                    wipe_tower_volume_of_extruders_all_plates[extruder_id] += wipe_tower_volume;
                }
                if (plate_print_statistics.support_volumes_per_extruder.find(extruder_id) == plate_print_statistics.support_volumes_per_extruder.end())
                    support_volume_of_extruders_all_plates[extruder_id] += 0;
                else {
                    double support_volume = plate_print_statistics.support_volumes_per_extruder.at(extruder_id);
                    support_volume_of_extruders_all_plates[extruder_id] += support_volume;
                }
            }
            const PrintEstimatedStatistics::Mode& plate_time_mode = plate_print_statistics.modes[static_cast<size_t>(m_viewer.get_time_mode())];
            total_time_all_plates += plate_time_mode.time;

            Print     *print;
            plate->get_print((PrintBase **) &print, nullptr, nullptr);
            total_cost_all_plates += print->print_statistics().total_cost;
        }

        for (auto it = model_volume_of_extruders_all_plates.begin(); it != model_volume_of_extruders_all_plates.end(); it++) {
            auto [model_used_filament_m, model_used_filament_g] = get_used_filament_from_volume(it->second, it->first);
            if (model_used_filament_m != 0.0 || model_used_filament_g != 0.0)
                displayed_columns |= ColumnData::Model;
            model_used_filaments_m_all_plates.push_back(model_used_filament_m);
            model_used_filaments_g_all_plates.push_back(model_used_filament_g);
        }
        for (auto it = flushed_volume_of_extruders_all_plates.begin(); it != flushed_volume_of_extruders_all_plates.end(); it++) {
            auto [flushed_filament_m, flushed_filament_g] = get_used_filament_from_volume(it->second, it->first);
            if (flushed_filament_m != 0.0 || flushed_filament_g != 0.0)
                displayed_columns |= ColumnData::Flushed;
            flushed_filaments_m_all_plates.push_back(flushed_filament_m);
            flushed_filaments_g_all_plates.push_back(flushed_filament_g);
        }
        for (auto it = wipe_tower_volume_of_extruders_all_plates.begin(); it != wipe_tower_volume_of_extruders_all_plates.end(); it++) {
            auto [wipe_tower_filament_m, wipe_tower_filament_g] = get_used_filament_from_volume(it->second, it->first);
            if (wipe_tower_filament_m != 0.0 || wipe_tower_filament_g != 0.0)
                displayed_columns |= ColumnData::WipeTower;
            wipe_tower_used_filaments_m_all_plates.push_back(wipe_tower_filament_m);
            wipe_tower_used_filaments_g_all_plates.push_back(wipe_tower_filament_g);
        }
        for (auto it = support_volume_of_extruders_all_plates.begin(); it != support_volume_of_extruders_all_plates.end(); it++) {
            auto [support_filament_m, support_filament_g] = get_used_filament_from_volume(it->second, it->first);
            if (support_filament_m != 0.0 || support_filament_g != 0.0)
                displayed_columns |= ColumnData::Support;
            support_used_filaments_m_all_plates.push_back(support_filament_m);
            support_used_filaments_g_all_plates.push_back(support_filament_g);
        }

        char buff[64];
        double longest_str = 0.0;
        for (auto i : model_used_filaments_g_all_plates) {
            if (i > longest_str)
                longest_str = i;
        }
        ::sprintf(buff, "%.2f", longest_str);

        std::vector<std::pair<std::string, std::vector<std::string>>> title_columns;
        title_columns.push_back({ _u8L("Filament"), {""} });
        if (displayed_columns & ColumnData::Model) {
            title_columns.push_back({ _u8L("Model"), {buff} });
        }
        if (displayed_columns & ColumnData::Support) {
            title_columns.push_back({ _u8L("Support"), {buff} });
        }
        if (displayed_columns & ColumnData::Flushed) {
            title_columns.push_back({ _u8L("Flushed"), {buff} });
        }
        if (displayed_columns & ColumnData::WipeTower) {
            title_columns.push_back({ _u8L("Tower"), {buff} });
        }
        if ((displayed_columns & ~ColumnData::Model) > 0) {
            title_columns.push_back({ _u8L("Total"), {buff} });
        }
        std::vector<std::string> remaining_cells{"-"};
        for (const auto& entry : sofit_remaining) {
            char text[64];
            std::snprintf(text, sizeof(text), "%.0f g", entry.second);
            remaining_cells.emplace_back(text);
        }
        title_columns.push_back({ _u8L("Remaining"), remaining_cells });
        auto offsets_ = calculate_offsets(title_columns, icon_size);
        std::vector<std::pair<std::string, float>> title_offsets;
        for (int i = 0; i < offsets_.size(); i++) {
            title_offsets.push_back({ title_columns[i].first, offsets_[i] });
            offsets[title_columns[i].first] = offsets_[i];
        }
        append_headers(title_offsets);
    }

    // item
    {
        size_t i = 0;
        for (auto it = model_volume_of_extruders_all_plates.begin(); it != model_volume_of_extruders_all_plates.end(); it++) {
            if (i < model_used_filaments_m_all_plates.size() && i < model_used_filaments_g_all_plates.size()) {
                std::vector<std::pair<std::string, float>> columns_offsets;
                columns_offsets.push_back({ std::to_string(it->first + 1), offsets[_u8L("Filament")]});

                char buf[64];
                float column_sum_m = 0.0f;
                float column_sum_g = 0.0f;
                if (displayed_columns & ColumnData::Model) {
                    const std::string weight_text = format_compact_weight(model_used_filaments_g_all_plates[i], imperial_units);
                    if ((displayed_columns & ~ColumnData::Model) > 0)
                        ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", model_used_filaments_m_all_plates[i], weight_text.c_str());
                    else
                        ::sprintf(buf, imperial_units ? "%.2f in    %s" : "%.2f m    %s", model_used_filaments_m_all_plates[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, offsets[_u8L("Model")] });
                    column_sum_m += model_used_filaments_m_all_plates[i];
                    column_sum_g += model_used_filaments_g_all_plates[i];
                }
                if (displayed_columns & ColumnData::Support) {
                    const std::string weight_text = format_compact_weight(support_used_filaments_g_all_plates[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", support_used_filaments_m_all_plates[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, offsets[_u8L("Support")] });
                    column_sum_m += support_used_filaments_m_all_plates[i];
                    column_sum_g += support_used_filaments_g_all_plates[i];
                }
                if (displayed_columns & ColumnData::Flushed) {
                    const std::string weight_text = format_compact_weight(flushed_filaments_g_all_plates[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", flushed_filaments_m_all_plates[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, offsets[_u8L("Flushed")] });
                    column_sum_m += flushed_filaments_m_all_plates[i];
                    column_sum_g += flushed_filaments_g_all_plates[i];
                }
                if (displayed_columns & ColumnData::WipeTower) {
                    const std::string weight_text = format_compact_weight(wipe_tower_used_filaments_g_all_plates[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", wipe_tower_used_filaments_m_all_plates[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, offsets[_u8L("Tower")] });
                    column_sum_m += wipe_tower_used_filaments_m_all_plates[i];
                    column_sum_g += wipe_tower_used_filaments_g_all_plates[i];
                }
                if ((displayed_columns & ~ColumnData::Model) > 0) {
                    const std::string weight_text = format_compact_weight(column_sum_g, imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", column_sum_m, weight_text.c_str());
                    columns_offsets.push_back({ buf, offsets[_u8L("Total")] });
                }

                const auto remaining = sofit_remaining.find(SOFIT::slot_key(it->first));
                const bool tracked = remaining != sofit_remaining.end();
                if (tracked) std::snprintf(buf, sizeof(buf), "%.0f g", remaining->second);
                columns_offsets.push_back({tracked ? buf : "-", offsets[_u8L("Remaining")]});
                append_item(filament_colors[it->first], columns_offsets, tracked && remaining->second < 0.0);
            }
            i++;
        }

        ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() * 0.1));
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.title(_u8L("Total estimation"));

        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(_u8L("Total time") + ":");
        ImGui::SameLine();
        imgui.text(get_short_time_dhms(total_time_all_plates, localized_time_units()));

        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(_u8L("Total cost") + ":");
        ImGui::SameLine();
        char buf[64];
        ::sprintf(buf, "%.2f", total_cost_all_plates);
        imgui.text(buf);

    }
    ImGui::End();
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(3);
    return;
}

void GCodeViewer::render_legend_color_arr_recommen(float window_padding)
{
    ImGuiWrapper &imgui = *wxGetApp().imgui();

    auto link_text = [&](const std::string &label) {
        ImVec2 wiki_part_size = ImGui::CalcTextSize(label.c_str());

        ImColor HyperColor = ImColor(0, 150, 136, 255).Value;
        ImGui::PushStyleColor(ImGuiCol_Text, HyperColor.Value);
        imgui.text(label.c_str());
        ImGui::PopStyleColor();

        // underline
        ImVec2 lineEnd = ImGui::GetItemRectMax();
        lineEnd.y -= 2.0f;
        ImVec2 lineStart = lineEnd;
        lineStart.x      = ImGui::GetItemRectMin().x;
        ImGui::GetWindowDrawList()->AddLine(lineStart, lineEnd, HyperColor);
        // click behavior
        if (ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), true)) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                Plater *plater = wxGetApp().plater();
                wxCommandEvent evt(EVT_OPEN_FILAMENT_MAP_SETTINGS_DIALOG);
                evt.SetEventObject(plater);
                evt.SetInt(1); // 1 means from gcode viewer
                wxPostEvent(plater, evt);
            }
        }
    };

    auto link_text_set_to_optional = [&](const std::string &label) {
        ImVec2 wiki_part_size = ImGui::CalcTextSize(label.c_str());

        ImColor HyperColor = ImColor(0, 150, 136, 255).Value;
        ImGui::PushStyleColor(ImGuiCol_Text, HyperColor.Value);
        imgui.text(label.c_str());
        ImGui::PopStyleColor();
        // underline
        ImVec2 lineEnd = ImGui::GetItemRectMax();
        lineEnd.y -= 2.0f;
        ImVec2 lineStart = lineEnd;
        lineStart.x      = ImGui::GetItemRectMin().x;
        ImGui::GetWindowDrawList()->AddLine(lineStart, lineEnd, HyperColor);
        // click behavior
        if (ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), true)) {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                MessageDialog msg_dlg(nullptr, _L("Automatically re-slice according to the optimal filament grouping, and the grouping results will be displayed after slicing."), wxEmptyString, wxOK | wxCANCEL);
                if (msg_dlg.ShowModal() == wxID_OK) {
                    PartPlateList &partplate_list = wxGetApp().plater()->get_partplate_list();
                    PartPlate     *plate          = partplate_list.get_curr_plate();
                    plate->set_filament_map_mode(FilamentMapMode::fmmAutoForFlush);
                    Plater        *plater = wxGetApp().plater();
                    wxPostEvent(plater, SimpleEvent(EVT_GLTOOLBAR_SLICE_PLATE));
                }
            }
        }
    };

    auto draw_dash_line = [&](ImDrawList* draw_list, int dash_length = 5, int gap_length = 3) {
        ImVec2 p1 = ImGui::GetCursorScreenPos();
        ImVec2 p2 = ImVec2(p1.x + ImGui::GetContentRegionAvail().x, p1.y);
        for (float i = p1.x; i < p2.x; i += (dash_length + gap_length)) {
            draw_list->AddLine(ImVec2(i, p1.y), ImVec2(i + dash_length, p1.y), ImGui::GetColorU32(ImVec4(1.0f,1.0f,1.0f,0.6f))); // ORCA match color
        }
    };

    ////BBS Color Arrangement Recommendation

    auto config            = wxGetApp().plater()->get_partplate_list().get_current_fff_print().config();
    auto stats_by_extruder = wxGetApp().plater()->get_partplate_list().get_current_fff_print().statistics_by_extruder();

    float delta_weight_to_single_ext = stats_by_extruder.stats_by_single_extruder.filament_flush_weight - stats_by_extruder.stats_by_multi_extruder_curr.filament_flush_weight;
    float delta_weight_to_best = stats_by_extruder.stats_by_multi_extruder_curr.filament_flush_weight - stats_by_extruder.stats_by_multi_extruder_best.filament_flush_weight;
    // The displayed "hand changes" delta uses the per-nozzle flush_filament_change_count.
    // For single-nozzle-per-extruder printers it equals the per-extruder filament_change_count,
    // so the shown value is unchanged.
    int   delta_change_to_single_ext = stats_by_extruder.stats_by_single_extruder.flush_filament_change_count - stats_by_extruder.stats_by_multi_extruder_curr.flush_filament_change_count;
    int   delta_change_to_best = stats_by_extruder.stats_by_multi_extruder_curr.flush_filament_change_count - stats_by_extruder.stats_by_multi_extruder_best.flush_filament_change_count;

    bool any_less_to_single_ext = delta_weight_to_single_ext > EPSILON || delta_change_to_single_ext > 0;
    bool any_more_to_best = delta_weight_to_best > EPSILON || delta_change_to_best > 0;
    bool all_less_to_single_ext = delta_weight_to_single_ext > EPSILON && delta_change_to_single_ext > 0;
    bool all_more_to_best = delta_weight_to_best > EPSILON && delta_change_to_best > 0;

    auto get_filament_display_type = [](const ExtruderFilament& filament) {
        if (filament.is_support_filament && (filament.type == "PLA" || filament.type == "PA" || filament.type == "ABS"))
            return "Sup." + filament.type;
        return filament.type;
        };


    // BBS AMS containers
    float line_height          = ImGui::GetFrameHeight();
    float ams_item_height = 0;
    float filament_group_item_align_width = 0;
    {
        float three_words_width    = imgui.calc_text_size("ABC"sv).x;
        const int line_capacity = 4;

        for (const auto& extruder_filaments : {m_left_extruder_filament,m_right_extruder_filament })
        {
            float container_height = 0.f;
            for (size_t idx = 0; idx < extruder_filaments.size(); idx += line_capacity) {
                float text_line_height = 0;
                for (int j = idx; j < extruder_filaments.size() && j < idx + line_capacity; ++j) {
                    auto text_info = imgui.calculate_filament_group_text_size(get_filament_display_type(extruder_filaments[j]));
                    auto text_size = std::get<0>(text_info);
                    filament_group_item_align_width = std::max(filament_group_item_align_width, text_size.x);
                    text_line_height = std::max(text_line_height, text_size.y);
                }
                container_height += (three_words_width * 1.3f + text_line_height );
            }
            container_height += 2 * line_height;
            ams_item_height = std::max(ams_item_height, container_height);
        }
    }

    int tips_count = 8;
    if (any_more_to_best) {
        tips_count = 8;
        if (wxGetApp().app_config->get("language") != "zh_CN")
            tips_count += 1;
    }
    else if (any_less_to_single_ext) {
        tips_count = 6;
        if (wxGetApp().app_config->get("language") != "zh_CN")
            tips_count += 1;
    }
    else
        tips_count = 5;

    float AMS_container_height = ams_item_height + line_height * tips_count + line_height + window_padding * 2.f;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0)); // this shold be 0 since its child of gcodeviewer
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(window_padding * 3, 0));

    // ImGui::Dummy({window_padding, window_padding});
    ImGui::BeginChild("#AMS", ImVec2(0, AMS_container_height), true, ImGuiWindowFlags_AlwaysUseWindowPadding);
    {
        float available_width   = ImGui::GetContentRegionAvail().x;
        float half_width       = available_width * 0.49f;
        float spacing           = 18.0f * m_scale;

        ImGui::Dummy({window_padding, window_padding});
        ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.0f,1.0f,1.0f,0.6f));
        imgui.bold_text(_u8L("Filament Grouping"));
        ImGui::Separator();
        ImGui::PopStyleColor();
        ImGui::Dummy({window_padding, window_padding});

        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1, 1, 1, 0.05f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(window_padding * 2, window_padding));

        ImDrawList *child_begin_draw_list = ImGui::GetWindowDrawList();
        ImVec2      cursor_pos            = ImGui::GetCursorScreenPos();
        child_begin_draw_list->AddRectFilled(cursor_pos, ImVec2(cursor_pos.x + half_width, cursor_pos.y + line_height), IM_COL32(255, 255, 255, 10));
        ImGui::BeginChild("#LeftAMS", ImVec2(half_width, ams_item_height), false, ImGuiWindowFlags_AlwaysUseWindowPadding);
        {
            imgui.text(_u8L("Left nozzle"));
            ImGui::Dummy({window_padding, window_padding});
            int index = 1;
            for (const auto &extruder_filament : m_left_extruder_filament) {
                imgui.filament_group(get_filament_display_type(extruder_filament), extruder_filament.hex_color.c_str(), extruder_filament.filament_id, filament_group_item_align_width);
                if (index % 4 != 0) { ImGui::SameLine(0, spacing); }
                index++;
            }
            ImGui::EndChild();
        }
        ImGui::SameLine();
        cursor_pos = ImGui::GetCursorScreenPos();
        child_begin_draw_list->AddRectFilled(cursor_pos, ImVec2(cursor_pos.x + half_width, cursor_pos.y + line_height), IM_COL32(255, 255, 255, 10));
        ImGui::BeginChild("#RightAMS", ImVec2(half_width, ams_item_height), false, ImGuiWindowFlags_AlwaysUseWindowPadding);
        {
            imgui.text(_u8L("Right nozzle"));
            ImGui::Dummy({window_padding, window_padding});
            int index = 1;
            for (const auto &extruder_filament : m_right_extruder_filament) {
                imgui.filament_group(get_filament_display_type(extruder_filament), extruder_filament.hex_color.c_str(), extruder_filament.filament_id, filament_group_item_align_width);
                if (index % 4 != 0) { ImGui::SameLine(0, spacing); }
                index++;
            }
            ImGui::EndChild();
        }
        ImGui::PopStyleColor(1);
        ImGui::PopStyleVar(1);

        ImGui::Dummy({window_padding, window_padding});
        imgui.text_wrapped(from_u8(_u8L("Please place filaments on the printer based on grouping result.")), ImGui::GetContentRegionAvail().x);
        ImGui::Dummy({window_padding, window_padding});

        {
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            draw_dash_line(draw_list);
        }

        bool is_optimal_group = true;
        float parent_width = ImGui::GetContentRegionAvail().x;
        auto number_format = [](float num) {
            if (num > 1000) {
                std::string number_str = std::to_string(num);
                std::string first_three_digits = number_str.substr(0, 3);
                return std::stoi(first_three_digits);
            }
            return static_cast<int>(num);
        };

        if (any_more_to_best) {
            ImGui::Dummy({window_padding, window_padding});
            is_optimal_group = false;
            ImVec4 orangeColor = ImVec4(1.0f, 0.5f, 0.0f, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, orangeColor);
            imgui.text(_u8L("Tips:"));
            imgui.text(_u8L("Current grouping of slice result is not optimal."));
            wxString tip;
            if (delta_weight_to_best >= 0 && delta_change_to_best >= 0)
                tip = format_wxstr(_L_PLURAL("Increase %1%g filament and %2% change compared to optimal grouping.",
                                             "Increase %1%g filament and %2% changes compared to optimal grouping.", delta_change_to_best),
                                   number_format(delta_weight_to_best), delta_change_to_best);
            else if (delta_weight_to_best >= 0 && delta_change_to_best < 0)
                tip = format_wxstr(_L_PLURAL("Increase %1%g filament and save %2% change compared to optimal grouping.",
                                             "Increase %1%g filament and save %2% changes compared to optimal grouping.", std::abs(delta_change_to_best)),
                                   number_format(delta_weight_to_best), std::abs(delta_change_to_best));
            else if (delta_weight_to_best < 0 && delta_change_to_best >= 0)
                tip = format_wxstr(_L_PLURAL("Save %1%g filament and increase %2% change compared to optimal grouping.",
                                             "Save %1%g filament and increase %2% changes compared to optimal grouping.", delta_change_to_best),
                                   number_format(std::abs(delta_weight_to_best)), delta_change_to_best);

            imgui.text_wrapped(tip, parent_width);
            ImGui::PopStyleColor(1);
        }
        else if (any_less_to_single_ext) {
            ImGui::Dummy({window_padding, window_padding});
            wxString tip;
            if (delta_weight_to_single_ext >= 0 && delta_change_to_single_ext >= 0)
                tip = format_wxstr(_L_PLURAL("Save %1%g filament and %2% change compared to a printer with one nozzle.",
                                             "Save %1%g filament and %2% changes compared to a printer with one nozzle.", delta_change_to_single_ext),
                                   number_format(delta_weight_to_single_ext), delta_change_to_single_ext);
            else if (delta_weight_to_single_ext >= 0 && delta_change_to_single_ext < 0)
                tip = format_wxstr(_L_PLURAL("Save %1%g filament and increase %2% change compared to a printer with one nozzle.",
                                             "Save %1%g filament and increase %2% changes compared to a printer with one nozzle.", std::abs(delta_change_to_single_ext)),
                                   number_format(delta_weight_to_single_ext), std::abs(delta_change_to_single_ext));
            else if (delta_weight_to_single_ext < 0 && delta_change_to_single_ext >= 0)
                tip = format_wxstr(_L_PLURAL("Increase %1%g filament and save %2% change compared to a printer with one nozzle.",
                                             "Increase %1%g filament and save %2% changes compared to a printer with one nozzle.", delta_change_to_single_ext),
                                   number_format(std::abs(delta_weight_to_single_ext)), delta_change_to_single_ext);

            imgui.text_wrapped(tip, parent_width);
        }

        ImGui::Dummy({window_padding, window_padding});
        GLGizmoUtils::render_wiki_guide_button(*wxGetApp().plater()->get_current_canvas3D(), m_scale,"https://e.bambulab.com/t?c=mOkvsXkJ9pldGYp9");
        ImGui::SameLine();

        if (!is_optimal_group) {
            link_text_set_to_optional(_u8L("Set to Optimal"));
            ImGui::SameLine();
            ImGui::Dummy({window_padding, window_padding});
            ImGui::SameLine();
        }
        link_text(_u8L("Regroup filament"));

        ImGui::Dummy({window_padding, window_padding});

        ImGui::EndChild();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(1);
}

void GCodeViewer::render_legend(float &legend_height, int canvas_width, int canvas_height, int right_margin)
{
    if (!is_legend_shown())
        return;

    const Size cnv_size = wxGetApp().plater()->get_current_canvas3D()->get_canvas_size();

    ImGuiWrapper& imgui = *wxGetApp().imgui();

    //BBS: GUI refactor: move to the right
    imgui.set_next_window_pos(float(canvas_width - right_margin * m_scale), 4.0f * m_scale, ImGuiCond_Always, 1.0f, 0.0f); // ORCA add a small gap to top to create seperation with main toolbar
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * m_scale); // ORCA add window rounding to modernize / match style
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0,0.0));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(1.0f,1.0f,1.0f,0.6f));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.00f, 0.59f, 0.53f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.00f, 0.59f, 0.53f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0.42f, 0.42f, 0.42f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0.93f, 0.93f, 0.93f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ImVec4(0.93f, 0.93f, 0.93f, 1.00f));
    //ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(1.f, 1.f, 1.f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, {1, 0, 0, 0});
    ImGui::SetNextWindowBgAlpha(0.8f);
    const float max_height = 0.75f * static_cast<float>(cnv_size.get_height());
    const float child_height = 0.3333f * max_height;
    ImGui::SetNextWindowSizeConstraints({ 0.0f, 0.0f }, { -1.0f, max_height });
    imgui.begin(std::string("Legend"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove);

    enum class EItemType : unsigned char
    {
        Rect,
        Circle,
        Hexagon,
        Line,
        None
    };

    const PrintEstimatedStatistics::Mode& time_mode = m_print_statistics.modes[static_cast<size_t>(m_viewer.get_time_mode())];
    const libvgcode::EViewType curr_view_type = m_viewer.get_view_type();
    const int curr_view_type_i = static_cast<int>(curr_view_type);
    const size_t current_time_mode = static_cast<size_t>(m_viewer.get_time_mode());
    const float total_estimated_time = time_mode.time > 0.0f ? time_mode.time : m_viewer.get_estimated_time();
    bool show_estimated_time = total_estimated_time > 0.0f && (curr_view_type == libvgcode::EViewType::FeatureType ||
        curr_view_type == libvgcode::EViewType::LayerTimeLinear || curr_view_type == libvgcode::EViewType::LayerTimeLogarithmic ||
        (curr_view_type == libvgcode::EViewType::ColorPrint && !time_mode.custom_gcode_times.empty()));

    const float icon_size = ImGui::GetTextLineHeight() * 0.7;
    //BBS GUI refactor
    //const float percent_bar_size = 2.0f * ImGui::GetTextLineHeight();
    const float percent_bar_size = 0;

    bool imperial_units = wxGetApp().app_config->get("use_inches") == "1";
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImVec2 pos_rect = ImGui::GetCursorScreenPos();
    float window_padding = 4.0f * m_scale;

    auto format_compact_count = [](unsigned long long value) {
        static constexpr const char* suffixes[] = { "", "K", "M", "B", "T", "P", "E" };
        constexpr size_t suffix_count = sizeof(suffixes) / sizeof(suffixes[0]);

        if (value < 1000)
            return std::to_string(value);

        size_t suffix_index = 0;
        unsigned long long divisor = 1;
        while (suffix_index + 1 < suffix_count && value / divisor >= 1000) {
            divisor *= 1000;
            ++suffix_index;
        }

        const unsigned long long whole = value / divisor;
        const unsigned long long tenths = (value % divisor) * 10 / divisor;

        std::string ret = std::to_string(whole);
        if (tenths != 0)
            ret += "." + std::to_string(tenths);
        ret += suffixes[suffix_index];
        return ret;
    };

    auto format_percent = [](float percent) {
        if (percent == 0.0f)
            return std::string("0");

        char buffer[64];
        percent > 0.001f ? ::sprintf(buffer, "%.1f", percent * 100.0f) : ::sprintf(buffer, "<0.1");
        return std::string(buffer);
    };

    // ORCA dont use background on top bar to give modern look
    //draw_list->AddRectFilled(ImVec2(pos_rect.x,pos_rect.y - ImGui::GetStyle().WindowPadding.y),
    //ImVec2(pos_rect.x + ImGui::GetWindowWidth() + ImGui::GetFrameHeight(),pos_rect.y + ImGui::GetFrameHeight() + window_padding * 2.5),
    //ImGui::GetColorU32(ImVec4(0,0,0,0.3)));

    auto append_item = [icon_size, &imgui, &window_padding, &draw_list, this](
        EItemType type,
        const ColorRGBA& color,
        const std::vector<std::pair<std::string, float>>& columns_offsets,
        bool checkbox = true,
        float checkbox_pos = 0.f, // ORCA use calculated value for eye icon. Aligned to "Display" header or end of combo box
        bool visible = true,
        std::function<void()> callback = nullptr,
        bool negative_remaining = false)
    {
        // render icon
        ImVec2 pos = ImVec2(ImGui::GetCursorScreenPos().x + window_padding * 3, ImGui::GetCursorScreenPos().y);
        switch (type) {
        default:
        case EItemType::Rect: {
            add_swatch(draw_list, { pos.x + 1.0f * m_scale, pos.y + 3.0f * m_scale }, { pos.x + icon_size - 1.0f * m_scale, pos.y + icon_size + 1.0f * m_scale }, color);
            break;
        }
        case EItemType::Circle: {
            ImVec2 center(0.5f * (pos.x + pos.x + icon_size), 0.5f * (pos.y + pos.y + icon_size + 5.0f));
            draw_list->AddCircleFilled(center, 0.5f * icon_size, ImGuiWrapper::to_ImU32(color), 16);
            break;
        }
        case EItemType::Hexagon: {
            ImVec2 center(0.5f * (pos.x + pos.x + icon_size), 0.5f * (pos.y + pos.y + icon_size + 5.0f));
            draw_list->AddNgonFilled(center, 0.5f * icon_size, ImGuiWrapper::to_ImU32(color), 6);
            break;
        }
        case EItemType::Line: {
            draw_list->AddLine({ pos.x + 1, pos.y + icon_size + 2 }, { pos.x + icon_size - 1, pos.y + 4 }, ImGuiWrapper::to_ImU32(color), 3.0f);
            break;
        }
        case EItemType::None:
            break;
        }

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(20.0 * m_scale, 6.0 * m_scale));

        // BBS render selectable
        ImGui::Dummy({ 0.0, 0.0 });
        ImGui::SameLine();
        if (callback) {
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f * m_scale);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(20.0 * m_scale, 0.0));
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(1.00f, 0.68f, 0.26f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(1.00f, 0.68f, 0.26f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_BorderActive, ImVec4(0.00f, 0.59f, 0.53f, 1.00f));
            float max_height = 0.f;
            for (auto column_offset : columns_offsets) {
                if (ImGui::CalcTextSize(column_offset.first.c_str()).y > max_height)
                    max_height = ImGui::CalcTextSize(column_offset.first.c_str()).y;
            }
            bool b_menu_item = ImGui::BBLMenuItem(("##" + columns_offsets[0].first).c_str(), nullptr, false, true, max_height);
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);
            if (b_menu_item)
                callback();
            if (checkbox) {
                // ORCA replace checkboxes with eye icon
                // Use calculated position from argument. this method has predictable result compared to alingning button using window width
                // fixes slowly resizing window and endlessly expanding window when there is a miscalculation on position
                ImGui::SameLine(checkbox_pos);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0, 0.0)); // ensure no padding active
                ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0, 0.0)); // ensure no item spacing active
                ImGui::Text("%s", into_u8(visible ? ImGui::VisibleIcon : ImGui::HiddenIcon).c_str());
                ImGui::PopStyleVar(2);
            }
        }

        // BBS render column item
        {
            if(callback && !checkbox && !visible)
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(172 / 255.0f, 172 / 255.0f, 172 / 255.0f, 1.00f));
            float dummy_size = type == EItemType::None ? window_padding * 3 : ImGui::GetStyle().ItemSpacing.x + icon_size;
            ImGui::SameLine(dummy_size);
            imgui.text(columns_offsets[0].first);

            for (auto i = 1; i < columns_offsets.size(); i++) {
                ImGui::SameLine(columns_offsets[i].second);
                const bool red = negative_remaining && i == columns_offsets.size() - 1;
                if (red) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.25f, 0.25f, 1.0f));
                imgui.text(columns_offsets[i].first);
                if (red) ImGui::PopStyleColor();
            }
            if (callback && !checkbox && !visible)
                ImGui::PopStyleColor(1);
        }

        ImGui::PopStyleVar(1);

    };

    auto append_range = [append_item](const libvgcode::ColorRange& range, unsigned int decimals) {
        auto append_range_item = [append_item, &range](int i, float value, unsigned int decimals) {
            char buf[1024];
            ::sprintf(buf, "%.*f", decimals, value);
            append_item(EItemType::Rect, libvgcode::convert(range.get_palette()[i]), { { buf , 0} });
        };

        std::vector<float> values = range.get_values();
        if (values.size() == 1)
            // single item use case
            append_range_item(0, values.front(), decimals);
        else if (values.size() == 2) {
            append_range_item(static_cast<int>(range.get_palette().size()) - 1, values.back(), decimals);
            append_range_item(0, values.front(), decimals);
        }
        else {
            for (int i = static_cast<int>(range.get_palette().size()) - 1; i >= 0; --i) {
                append_range_item(i, values[i], decimals);
            }
        }
    };

    auto append_headers = [&imgui, window_padding, this](const std::vector<std::pair<std::string, float>>& title_offsets) {
        for (size_t i = 0; i < title_offsets.size(); i++) {
            if (title_offsets[i].first == _u8L("Display")) { // ORCA Hide Display header
                ImGui::SameLine(title_offsets[i].second);
                ImGui::Dummy({16.f * m_scale, 1}); // 16(icon_size)
                continue;
            }
            ImGui::SameLine(title_offsets[i].second);
            imgui.bold_text(title_offsets[i].first);
        }
        // Ensure right padding
        ImGui::SameLine();
        ImGui::Dummy({window_padding, 1});
        ImGui::Separator();
    };

    auto max_width = [](const std::vector<std::string>& items, const std::string& title, float extra_size = 0.0f) {
        float ret = ImGui::CalcTextSize(title.c_str()).x;
        for (const std::string& item : items) {
            ret = std::max(ret, extra_size + ImGui::CalcTextSize(item.c_str()).x);
        }
        return ret;
    };

    auto calculate_offsets = [max_width, this](const std::vector<std::pair<std::string, std::vector<std::string>>>& title_columns, float extra_size = 0.0f) {
            const ImGuiStyle& style = ImGui::GetStyle();
            std::vector<float> offsets;
            // ORCA increase spacing for more readable format. Using direct number requires much less code change in here. GetTextLineHeight for additional spacing for icon_size
            offsets.push_back(max_width(title_columns[0].second, title_columns[0].first, extra_size) + 12.f * m_scale + ImGui::GetTextLineHeight());
            for (size_t i = 1; i < title_columns.size() - 1; i++) // ORCA dont add extra spacing after icon / "Display" header
                offsets.push_back(offsets.back() + max_width(title_columns[i].second, title_columns[i].first) + ((title_columns[i].first == _u8L("Display") ? 0 : 12.f) * m_scale));
            if (title_columns.back().first == _u8L("Display") && title_columns.size() > 2)
                offsets[title_columns.size() - 2] -= 3.f; // ORCA reduce spacing after previous header

            float average_col_width = ImGui::GetWindowWidth() / static_cast<float>(title_columns.size());
            std::vector<float> ret;
            ret.push_back(0);
            for (size_t i = 1; i < title_columns.size(); i++) {
                ret.push_back(std::max(offsets[i - 1], i * average_col_width));
            }
            return ret;
    };

    auto color_print_ranges = [this](unsigned char extruder_id, const std::vector<CustomGCode::Item>& custom_gcode_per_print_z) {
        std::vector<std::pair<ColorRGBA, std::pair<double, double>>> ret;
        ret.reserve(custom_gcode_per_print_z.size());

        // Loop invariant, but built lazily: this lambda runs once per extruder on every frame
        // and most prints reach neither colour change below, so fetching it up front would cost
        // more than the per-item fetch it replaces.
        std::vector<float> zs;
        bool zs_built = false;

        for (const auto& item : custom_gcode_per_print_z) {
            if (extruder_id + 1 != static_cast<unsigned char>(item.extruder))
                continue;

            if (item.type != CustomGCode::ColorChange)
                continue;

            if (!zs_built) {
                zs = m_viewer.get_layers_zs();
                zs_built = true;
            }
            auto lower_b = std::lower_bound(zs.begin(), zs.end(),
                static_cast<float>(item.print_z - epsilon()));
            if (lower_b == zs.end())
                continue;

            const double current_z = *lower_b;
            const double previous_z = (lower_b == zs.begin()) ? 0.0 : *(--lower_b);

            // to avoid duplicate values, check adding values
            if (ret.empty() || !(ret.back().second.first == previous_z && ret.back().second.second == current_z))
            {
                ColorRGBA color;
                decode_color(item.color, color);
                ret.push_back({ color, { previous_z, current_z } });
            }
        }

        return ret;
    };

    // Whole sentences: the bare "up to"/"above"/"from"/"to" these used to be glued from gave a
    // translator no context, and left the unit and the numbers stuck in English word order.
    auto upto_label = [](double z) {
        char buf[64];
        ::sprintf(buf, "%.2f", z);
        return format(_u8L("up to %1% mm"), buf);
    };

    auto above_label = [](double z) {
        char buf[64];
        ::sprintf(buf, "%.2f", z);
        return format(_u8L("above %1% mm"), buf);
    };

    auto fromto_label = [](double z1, double z2) {
        char buf1[64];
        ::sprintf(buf1, "%.2f", z1);
        char buf2[64];
        ::sprintf(buf2, "%.2f", z2);
        return format(_u8L("from %1% to %2% mm"), buf1, buf2);
    };

    auto role_time_and_percent = [this, total_estimated_time](libvgcode::EGCodeExtrusionRole role) {
        const float time = m_viewer.get_extrusion_role_estimated_time(role);
        return std::make_pair(time, total_estimated_time > 0.0f ? time / total_estimated_time : 0.0f);
    };

    auto travel_time_and_percent = [this, total_estimated_time]() {
        const float time = m_viewer.get_travels_estimated_time();
        return std::make_pair(time, total_estimated_time > 0.0f ? time / total_estimated_time : 0.0f);
    };

    auto format_distance = [imperial_units](float distance_mm) {
        char buffer[64];
        if (imperial_units) {
            ::sprintf(buffer, "%.2f%s", distance_mm / GizmoObjectManipulation::in_to_mm, L_CONTEXT("in", "inches"));
        } else if (std::fabs(distance_mm) < 1000.0f) {
            ::sprintf(buffer, "%.0f%s", distance_mm, L("mm"));
        } else {
            ::sprintf(buffer, "%.2f%s", distance_mm / 1000.0f, L_CONTEXT("m", "meter"));
        }
        return std::string(buffer);
    };

    auto used_filament_per_role = [this, imperial_units](ExtrusionRole role) {
        auto it = m_print_statistics.used_filaments_per_role.find(role);
        if (it == m_print_statistics.used_filaments_per_role.end())
            return std::make_pair(0.0, 0.0);

        double koef        = imperial_units ? GizmoObjectManipulation::in_to_mm / 1000.0 : 1.0;
        double unit_conver = imperial_units ? GizmoObjectManipulation::oz_to_g : 1;
        return std::make_pair(it->second.first / koef, it->second.second / unit_conver);
    };

    // get used filament (meters and grams) from used volume in respect to the active extruder
    auto get_used_filament_from_volume = [this, imperial_units](double volume, int extruder_id) {
        double koef = imperial_units ? 1.0 / GizmoObjectManipulation::in_to_mm : 0.001;
        std::pair<double, double> ret = { koef * volume / (PI * sqr(0.5 * m_filament_diameters[extruder_id])),
                                          volume * m_filament_densities[extruder_id] * 0.001 };
        return ret;
    };

    //BBS display Color Scheme
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine(window_padding * 2); // ORCA Ignores item spacing to get perfect window margins since since this part uses dummies for window padding

    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(84 / 255.f, 84 / 255.f, 90 / 255.f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(84 / 255.f, 84 / 255.f, 90 / 255.f, 1.f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding , ImVec2(2.f, 2.f) * m_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f * m_scale); // ORCA Match button style with combo box

    // ORCA use glyph based button for fixing button sizes changing depends on used font size on platform
    const wchar_t foldIcon = m_fold ? ImGui::UnfoldButtonIcon : ImGui::FoldButtonIcon;
    if (imgui.glyph_button(foldIcon, ImVec2(16.f, 16.f) * m_scale)) {
        m_fold = !m_fold;
    }

    ImGui::SameLine();
    const wchar_t gCodeToggle = ImGui::gCodeButtonIcon;
    if (imgui.glyph_button(gCodeToggle, ImVec2(16.f, 16.f) * m_scale)) {
        wxGetApp().toggle_show_gcode_window();
        wxGetApp().plater()->get_current_canvas3D()->post_event(SimpleEvent(wxEVT_PAINT));
    }

    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);

    //imgui.bold_text(_u8L("Color Scheme"));
    push_combo_style();

    ImGui::SameLine();
    const char* view_type_value = view_type_items_str[m_view_type_sel].c_str();
    ImGuiComboFlags flags = ImGuiComboFlags_HeightLargest; // ORCA allow to fit all items to prevent scrolling on reaching last elements
    if (ImGui::BBLBeginCombo("", view_type_value, flags)) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
        for (int i = 0; i < view_type_items_str.size(); i++) {
            const bool is_selected = (m_view_type_sel == i);
            if (ImGui::BBLSelectable(view_type_items_str[i].c_str(), is_selected))
                pick_view_type(view_type_items[i]);
            if (is_selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::PopStyleVar(1);
        ImGui::EndCombo();
    }
    pop_combo_style();
    ImGui::SameLine(0, window_padding);               // ORCA Without (0,window_padding) it adds unnecessary item spacing after combo box
                                                      // ORCA predictable_icon_pos helpful when window size determined by combo box.
    float predictable_icon_pos = ImGui::GetCursorPosX() - icon_size - window_padding - ImGui::GetStyle().ItemSpacing.x - 1.f * m_scale; // 1 for border
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::Dummy({ window_padding, window_padding }); // ORCA Matches top-bottom window paddings
    float window_width = ImGui::GetWindowWidth();     // ORCA Store window width

    if (m_fold) {
        legend_height = ImGui::GetFrameHeight() + window_padding * 4; // ORCA using 4 instead 2 gives correct toolbar margins while its folded
        ImGui::SameLine(window_width);                // ORCA use stored window width while folded. This prevents annoying position change on fold/expand button
        ImGui::Dummy({ 0, 0 });
        imgui.end();
        ImGui::PopStyleColor(7);
        ImGui::PopStyleVar(2);
        return;
    }

    // data used to properly align items in columns when showing time
    std::vector<float> offsets;
    std::vector<std::string> labels;
    std::vector<std::string> times;
    std::string travel_time;
    std::vector<std::string> percents;
    std::vector<std::string> used_filaments_length;
    std::vector<std::string> used_filaments_weight;
    std::string travel_percent;
    std::string travel_distance;
    std::string travel_moves;
    std::vector<double> model_used_filaments_m;
    std::vector<double> model_used_filaments_g;
    double total_model_used_filament_m = 0, total_model_used_filament_g = 0;
    std::vector<double> flushed_filaments_m;
    std::vector<double> flushed_filaments_g;
    double total_flushed_filament_m = 0, total_flushed_filament_g = 0;
    std::vector<double> wipe_tower_used_filaments_m;
    std::vector<double> wipe_tower_used_filaments_g;
    double total_wipe_tower_used_filament_m = 0, total_wipe_tower_used_filament_g = 0;
    std::vector<double> support_used_filaments_m;
    std::vector<double> support_used_filaments_g;
    double total_support_used_filament_m = 0, total_support_used_filament_g = 0;
    struct ColumnData {
        enum {
            Model = 1,
            Flushed = 2,
            WipeTower = 4,
            Support = 1 << 3,
        };
    };
    int displayed_columns = 0;
    std::map<std::string, float> color_print_offsets;
    const PrintStatistics& ps = wxGetApp().plater()->get_partplate_list().get_current_fff_print().print_statistics();
    double koef = imperial_units ? GizmoObjectManipulation::in_to_mm : 1000.0;
    double unit_conver = imperial_units ? GizmoObjectManipulation::oz_to_g : 1;
    std::vector<double> used_filaments_m;
    std::vector<double> used_filaments_g;

    // used filament statistics
    for (size_t extruder_id : m_viewer.get_used_extruders_ids()) {
        if (m_print_statistics.model_volumes_per_extruder.find(extruder_id) == m_print_statistics.model_volumes_per_extruder.end()) {
            model_used_filaments_m.push_back(0.0);
            model_used_filaments_g.push_back(0.0);
        }
        else {
            double volume = m_print_statistics.model_volumes_per_extruder.at(extruder_id);
            auto [model_used_filament_m, model_used_filament_g] = get_used_filament_from_volume(volume, extruder_id);
            model_used_filaments_m.push_back(model_used_filament_m);
            model_used_filaments_g.push_back(model_used_filament_g);
            total_model_used_filament_m += model_used_filament_m;
            total_model_used_filament_g += model_used_filament_g;
            displayed_columns |= ColumnData::Model;
        }
    }

    for (size_t extruder_id : m_viewer.get_used_extruders_ids()) {
        if (m_print_statistics.wipe_tower_volumes_per_extruder.find(extruder_id) == m_print_statistics.wipe_tower_volumes_per_extruder.end()) {
            wipe_tower_used_filaments_m.push_back(0.0);
            wipe_tower_used_filaments_g.push_back(0.0);
        }
        else {
            double volume = m_print_statistics.wipe_tower_volumes_per_extruder.at(extruder_id);
            auto [wipe_tower_used_filament_m, wipe_tower_used_filament_g] = get_used_filament_from_volume(volume, extruder_id);
            wipe_tower_used_filaments_m.push_back(wipe_tower_used_filament_m);
            wipe_tower_used_filaments_g.push_back(wipe_tower_used_filament_g);
            total_wipe_tower_used_filament_m += wipe_tower_used_filament_m;
            total_wipe_tower_used_filament_g += wipe_tower_used_filament_g;
            displayed_columns |= ColumnData::WipeTower;
        }
    }

    for (size_t extruder_id : m_viewer.get_used_extruders_ids()) {
        if (m_print_statistics.flush_per_filament.find(extruder_id) == m_print_statistics.flush_per_filament.end()) {
            flushed_filaments_m.push_back(0.0);
            flushed_filaments_g.push_back(0.0);
        }
        else {
            double volume = m_print_statistics.flush_per_filament.at(extruder_id);
            auto [flushed_filament_m, flushed_filament_g] = get_used_filament_from_volume(volume, extruder_id);
            flushed_filaments_m.push_back(flushed_filament_m);
            flushed_filaments_g.push_back(flushed_filament_g);
            total_flushed_filament_m += flushed_filament_m;
            total_flushed_filament_g += flushed_filament_g;
            displayed_columns |= ColumnData::Flushed;
        }
    }

    for (size_t extruder_id : m_viewer.get_used_extruders_ids()) {
        if (m_print_statistics.support_volumes_per_extruder.find(extruder_id) == m_print_statistics.support_volumes_per_extruder.end()) {
            support_used_filaments_m.push_back(0.0);
            support_used_filaments_g.push_back(0.0);
        }
        else {
            double volume = m_print_statistics.support_volumes_per_extruder.at(extruder_id);
            auto [used_filament_m, used_filament_g] = get_used_filament_from_volume(volume, extruder_id);
            support_used_filaments_m.push_back(used_filament_m);
            support_used_filaments_g.push_back(used_filament_g);
            total_support_used_filament_m += used_filament_m;
            total_support_used_filament_g += used_filament_g;
            displayed_columns |= ColumnData::Support;
        }
    }


    // SOFIT: use the same per-slot weights as the ColorPrint legend.
    std::vector<std::string> sofit_remaining_cells;
    std::vector<bool> sofit_negative_cells;
    if (curr_view_type == libvgcode::EViewType::ColorPrint && wxGetApp().is_editor()) {
        static SOFIT::Inventory inventory;
        static bool loaded = false;
        static std::uint64_t inventory_revision = 0;
        static auto checked = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (inventory_revision != SOFIT::revision() || now - checked >= std::chrono::seconds(1)) {
            inventory_revision = SOFIT::revision();
            loaded = inventory.load();
            checked = now;
        }
        const auto* bundle = wxGetApp().preset_bundle;
        size_t row = 0;
        for (auto slot : m_viewer.get_used_extruders_ids()) {
            double remaining = 0.0;
            bool available = false;
            if (loaded && bundle) {
                const auto& printer = bundle->printers.get_selected_preset().name;
                const auto key = SOFIT::slot_key(slot);
                const auto record = inventory.get(printer, key);
                const double grams = model_used_filaments_g[row] + support_used_filaments_g[row]
                    + flushed_filaments_g[row] + wipe_tower_used_filaments_g[row];
                if (SOFIT::committed_projection(printer, key,
                        wxGetApp().plater()->get_partplate_list().get_curr_plate_index(),
                        static_cast<std::uint64_t>(m_last_result_id), remaining)) {
                    available = std::isfinite(remaining);
                } else if (record.active() && std::isfinite(grams)) {
                    remaining = record.current() - grams;
                    available = std::isfinite(remaining);
                }
            }
            char text[64];
            if (available) std::snprintf(text, sizeof(text), "%.0f g", remaining);
            sofit_remaining_cells.emplace_back(available ? text : "-");
            sofit_negative_cells.push_back(available && remaining < 0.0);
            ++row;
        }
    }

    // extrusion paths section -> title
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine();
    switch (curr_view_type)
    {
    case libvgcode::EViewType::FeatureType:
    {
        // calculate offsets to align time/percentage data
        char buffer[64];
        const std::vector<libvgcode::EGCodeExtrusionRole>& roles = m_viewer.get_extrusion_roles();
        for (libvgcode::EGCodeExtrusionRole role : roles) {
            assert(static_cast<size_t>(role) < libvgcode::GCODE_EXTRUSION_ROLES_COUNT);
            if (static_cast<size_t>(role) < libvgcode::GCODE_EXTRUSION_ROLES_COUNT) {
                labels.push_back(_u8L(ExtrusionEntity::role_to_string(convert(role))));
                auto [time, percent] = role_time_and_percent(role);
                times.push_back((time > 0.0f) ? get_short_time_dhms(time, localized_time_units()) : "");
                if (percent == 0) // ORCA remove % symbol from rows
                    ::sprintf(buffer, "0");
                else
                    percent > 0.001 ? ::sprintf(buffer, "%.1f", percent * 100) : ::sprintf(buffer, "<0.1");
                percents.push_back(buffer);

                auto [model_used_filament_m, model_used_filament_g] = used_filament_per_role(convert(role));
                ::sprintf(buffer, "%.2f%s", model_used_filament_m, imperial_units ? L_CONTEXT("in", "inches") : L_CONTEXT("m", "meter")); // ORCA don't use spacing between value and unit
                used_filaments_length.push_back(buffer);
                used_filaments_weight.push_back(format_compact_weight(model_used_filament_g, imperial_units));
            }
        }

        //BBS: get travel time and percent
        {
            auto [time, percent] = travel_time_and_percent();
            travel_time = (time > 0.0f) ? get_short_time_dhms(time, localized_time_units()) : "";
            if (percent == 0) // ORCA remove % symbol from rows
                ::sprintf(buffer, "0");
            else
                percent > 0.001 ? ::sprintf(buffer, "%.1f", percent * 100) : ::sprintf(buffer, "<0.1");
            travel_percent = buffer;
            percents.push_back(travel_percent);

            // Set travel distance and moves for the Travel row Usage columns
            travel_distance = format_distance(m_print_statistics.total_travel_distance);
            used_filaments_length.push_back(travel_distance);

            travel_moves = format_compact_count(m_print_statistics.total_travel_moves);
            used_filaments_weight.push_back(travel_moves);
        }

        // ORCA use % symbol for percentage and use "Usage" for "Used filaments"
        offsets = calculate_offsets({ {_u8L("Line Type"), labels}, {_u8L("Time"), times}, {"%", percents}, {"", used_filaments_length}, {"", used_filaments_weight}, {_u8L("Display"), {""}}}, icon_size);
        percents.pop_back();
        append_headers({{_u8L("Line Type"), offsets[0]}, {_u8L("Time"), offsets[1]}, {"%", offsets[2]}, {_u8L("Usage"), offsets[3]}, {_u8L("Display"), offsets[5]}});
        break;
    }
    case libvgcode::EViewType::Height:         { imgui.title(_u8L("Layer height (mm)")); break; }
    case libvgcode::EViewType::Width:          { imgui.title(_u8L("Line width (mm)")); break; }
    case libvgcode::EViewType::Overhang: { imgui.title(m_viewer.is_overhang_percentage() ? _u8L("Overhang (%)") : _u8L("Overhang (°)")); break; }
    case libvgcode::EViewType::Speed:
    {
        imgui.title(_u8L("Speed (mm/s)"));
        break;
    }
    case libvgcode::EViewType::ActualSpeed:
    {
        imgui.title(_u8L("Actual Speed (mm/s)"));
        break;
    }
    case libvgcode::EViewType::Acceleration:
    {
        imgui.title(_u8L("Acceleration (mm/s²)"));
        break;
    }
    case libvgcode::EViewType::Jerk:
    {
        imgui.title(_u8L("Jerk (mm/s)"));
        break;
    }
    case libvgcode::EViewType::FanSpeed:       { imgui.title(_u8L("Fan speed (%)")); break; }
    case libvgcode::EViewType::Temperature:    { imgui.title(_u8L("Temperature (℃)")); break; }
// ORCA: Add Pressure Advance visualization support
    case libvgcode::EViewType::PressureAdvance:{ imgui.title(_u8L("Pressure Advance")); break; }
    case libvgcode::EViewType::VolumetricFlowRate:
        { imgui.title(_u8L("Volumetric flow rate (mm³/s)")); break; }
    case libvgcode::EViewType::ActualVolumetricFlowRate:
        { imgui.title(_u8L("Actual volumetric flow rate (mm³/s)")); break; }
    case libvgcode::EViewType::LayerTimeLinear:
        { imgui.title(_u8L("Layer Time")); break; }
    case libvgcode::EViewType::LayerTimeLogarithmic:
        { imgui.title(_u8L("Layer Time (log)")); break; }

    case libvgcode::EViewType::Tool:
    {
        // calculate used filaments data
        const size_t extruders_count = get_extruders_count();
        used_filaments_m = std::vector<double>(extruders_count, 0.0);
        used_filaments_g = std::vector<double>(extruders_count, 0.0);
        const std::vector<uint8_t>& used_extruders_ids = m_viewer.get_used_extruders_ids();
        for (uint8_t extruder_id : used_extruders_ids) {
            if (m_print_statistics.model_volumes_per_extruder.find(extruder_id) == m_print_statistics.model_volumes_per_extruder.end())
                continue;
            double volume = m_print_statistics.model_volumes_per_extruder.at(extruder_id);

            auto [model_used_filament_m, model_used_filament_g] = get_used_filament_from_volume(volume, extruder_id);
            model_used_filaments_m.push_back(model_used_filament_m);
            model_used_filaments_g.push_back(model_used_filament_g);
        }

        offsets = calculate_offsets({ { "Extruder NNN", {""}}}, icon_size);
        append_headers({ {_u8L("Filament"), offsets[0]}, {_u8L("Usage"), offsets[1]} });
        break;
    }
    case libvgcode::EViewType::ColorPrint:
    {
        std::vector<std::string> total_filaments;
        char buffer[64];
        const std::string total_weight_text = format_compact_weight(ps.total_weight, imperial_units);
        ::sprintf(buffer, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", ps.total_used_filament / /*1000*/koef, total_weight_text.c_str());
        total_filaments.push_back(buffer);


        std::vector<std::pair<std::string, std::vector<std::string>>> title_columns;
        if (displayed_columns & ColumnData::Model) {
            title_columns.push_back({ _u8L("Filament"), {""} });
            title_columns.push_back({ _u8L("Model"), total_filaments });
        }
        if (displayed_columns & ColumnData::Support) {
            title_columns.push_back({ _u8L("Support"), total_filaments });
        }
        if (displayed_columns & ColumnData::Flushed) {
            title_columns.push_back({ _u8L("Flushed"), total_filaments });
        }
        if (displayed_columns & ColumnData::WipeTower) {
            title_columns.push_back({ _u8L("Tower"), total_filaments });
        }
        if ((displayed_columns & ~ColumnData::Model) > 0) {
            title_columns.push_back({ _u8L("Total"), total_filaments });
        }
        if (!sofit_remaining_cells.empty())
            title_columns.push_back({ _u8L("Remaining"), sofit_remaining_cells });
        title_columns.push_back({ _u8L("Display"), {""}}); // ORCA Add spacing for eye icon. used as color_print_offsets[_u8L("Display")]
        auto offsets_ = calculate_offsets(title_columns, icon_size);
        std::vector<std::pair<std::string, float>> title_offsets;
        for (int i = 0; i < offsets_.size(); i++) {
            title_offsets.push_back({ title_columns[i].first, offsets_[i] });
            color_print_offsets[title_columns[i].first] = offsets_[i];
        }
        append_headers(title_offsets);

        break;
    }
    default: { break; }
    }

    auto append_option_item = [this, append_item, current_time_mode, total_estimated_time, &format_compact_count, &format_percent, &format_distance](libvgcode::EOptionType type, std::vector<float> offsets) {
        const bool full_layout = offsets.size() > 4;
        auto option_stats = [this, current_time_mode, total_estimated_time, &format_compact_count, &format_percent, &format_distance, full_layout](libvgcode::EOptionType option_type) -> std::array<std::string, 4> {
            libvgcode::EMoveType move_type;
            bool has_move_type = true;
            switch (option_type) {
            case libvgcode::EOptionType::Wipes:         { move_type = libvgcode::EMoveType::Wipe; break; }
            case libvgcode::EOptionType::Retractions:   { move_type = libvgcode::EMoveType::Retract; break; }
            case libvgcode::EOptionType::Unretractions: { move_type = libvgcode::EMoveType::Unretract; break; }
            case libvgcode::EOptionType::Seams:         { move_type = libvgcode::EMoveType::Seam; break; }
            case libvgcode::EOptionType::ToolChanges:   { move_type = libvgcode::EMoveType::ToolChange; break; }
            default:                                    { has_move_type = false; break; }
            }

            if (!has_move_type)
                return { "", "", "", "" };

            const size_t move_type_idx = static_cast<size_t>(move_type);
            float time = m_move_type_times[move_type_idx][current_time_mode];
            if (option_type == libvgcode::EOptionType::ToolChanges) {
                // Toolchange delays are injected via synchronize() and are not attributed to ToolChange move vertices.
                time = m_print_statistics.total_filament_load_time + m_print_statistics.total_filament_unload_time + m_print_statistics.total_tool_change_time;
            }
            const std::string time_text = full_layout && time > 0.0f ? get_short_time_dhms(time, localized_time_units()) : "";
            const std::string percent_text = full_layout && total_estimated_time > 0.0f ? format_percent(time / total_estimated_time) : "";
            const float seam_distance = m_print_statistics.total_seam_gap_distance + m_print_statistics.total_seam_scarf_distance;
            const float distance = (option_type == libvgcode::EOptionType::Seams && seam_distance > 0.0f) ? seam_distance : m_move_type_distances[move_type_idx];
            const std::string distance_text = full_layout && (option_type == libvgcode::EOptionType::Wipes || option_type == libvgcode::EOptionType::Retractions || option_type == libvgcode::EOptionType::Unretractions || option_type == libvgcode::EOptionType::Seams)
                ? format_distance(distance)
                : "";
            const std::string count_text = full_layout ? format_compact_count(m_move_type_counts[move_type_idx]) : "";

            return { time_text, percent_text, distance_text, count_text };
        };

        auto append_option_item_with_type = [this, offsets, append_item, full_layout](libvgcode::EOptionType type, const ColorRGBA& color, const std::string& label, bool visible,
            const std::string& time_text, const std::string& percent_text, const std::string& distance_text, const std::string& count_text) {
            std::vector<std::pair<std::string, float>> columns_offsets;
            columns_offsets.push_back({ label , offsets[0] });
            if (full_layout && !time_text.empty())
                columns_offsets.push_back({ time_text, offsets[1] });
            if (full_layout && !percent_text.empty())
                columns_offsets.push_back({ percent_text, offsets[2] });
            if (full_layout && !distance_text.empty())
                columns_offsets.push_back({ distance_text, offsets[3] });
            if (full_layout && !count_text.empty())
                columns_offsets.push_back({ count_text, distance_text.empty() ? offsets[3] : offsets[4] });
            append_item(EItemType::Rect, color, columns_offsets, true, offsets.back()/*ORCA checkbox_pos*/, visible, [this, type]() {
                toggle_option_visibility(type);
                });
        };
        const bool visible = m_viewer.is_option_visible(type);
        if (type == libvgcode::EOptionType::Travels) {
            //BBS: only display travel time in FeatureType view
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), _u8L("Travel"), visible, "", "", "", "");
        }
        else if (type == libvgcode::EOptionType::Seams) {
            const auto option_values = option_stats(type);
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Seams)), _u8L("Seams"), visible,
                option_values[0], option_values[1], option_values[2], option_values[3]);
        }
        else if (type == libvgcode::EOptionType::Retractions) {
            const auto option_values = option_stats(type);
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Retractions)), _u8L("Retract"), visible,
                option_values[0], option_values[1], option_values[2], option_values[3]);
        }
        else if (type == libvgcode::EOptionType::Unretractions) {
            const auto option_values = option_stats(type);
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Unretractions)), _u8L("Unretract"), visible,
                option_values[0], option_values[1], option_values[2], option_values[3]);
        }
        else if (type == libvgcode::EOptionType::ToolChanges) {
            const auto option_values = option_stats(type);
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::ToolChanges)), _u8L("Filament changes"), visible,
                option_values[0], option_values[1], option_values[2], option_values[3]);
        }
        else if (type == libvgcode::EOptionType::Wipes) {
            const auto option_values = option_stats(type);
            append_option_item_with_type(type, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Wipes)), _u8L("Wipe"), visible,
                option_values[0], option_values[1], option_values[2], option_values[3]);
        }
    };

    const libvgcode::EViewType new_view_type = curr_view_type;

    // extrusion paths section -> items
    switch (new_view_type)
    {
    case libvgcode::EViewType::FeatureType:
    {
        auto roles = m_viewer.get_extrusion_roles();
        for (size_t i = 0; i < roles.size(); ++i) {
            libvgcode::EGCodeExtrusionRole role = roles[i];
            if (role >= libvgcode::EGCodeExtrusionRole::COUNT)
                continue;
            const bool visible = m_viewer.is_extrusion_role_visible(role);
            std::vector<std::pair<std::string, float>> columns_offsets;
            columns_offsets.push_back({ labels[i], offsets[0] });
            columns_offsets.push_back({ times[i], offsets[1] });
            columns_offsets.push_back({percents[i], offsets[2]});
            columns_offsets.push_back({used_filaments_length[i], offsets[3]});
            columns_offsets.push_back({used_filaments_weight[i], offsets[4]});
            append_item(EItemType::Rect, libvgcode::convert(m_viewer.get_extrusion_role_color(role)), columns_offsets,
                true, offsets.back(), visible, [this, role]() {
                    toggle_extrusion_role_visibility(role);
                });
        }

        auto options = m_viewer.get_options();
        for(auto item : options) {
            if (item != libvgcode::EOptionType::Travels) {
                append_option_item(item, offsets);
            } else {
                //BBS: show travel time in FeatureType view
                const bool visible = m_viewer.is_option_visible(item);
                std::vector<std::pair<std::string, float>> columns_offsets;
                columns_offsets.push_back({ _u8L("Travel"), offsets[0] });
                columns_offsets.push_back({ travel_time, offsets[1] });
                columns_offsets.push_back({ travel_percent, offsets[2] });
                columns_offsets.push_back({ travel_distance, offsets[3] }); // Usage column
                columns_offsets.push_back({ travel_moves, offsets[4] });    // Usage column
                append_item(EItemType::Rect, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), columns_offsets, true, offsets.back()/*ORCA checkbox_pos*/, visible, [this, item]() {
                        toggle_option_visibility(item);
                    });
            }
        }
        break;
    }
    case libvgcode::EViewType::Height:                   { append_range(m_viewer.get_color_range(libvgcode::EViewType::Height), 2); break; }
    case libvgcode::EViewType::Width:                    { append_range(m_viewer.get_color_range(libvgcode::EViewType::Width), 2); break; }
    // Orca: Keep units and scale independently selectable, defaulting to a linear angular legend.
    case libvgcode::EViewType::Overhang:
    {
        // Orca: Fractional labels distinguish the closely spaced low-end stops of the logarithmic scale.
        const bool logarithmic = m_viewer.is_overhang_logarithmic();
        append_range(m_viewer.get_color_range(libvgcode::EViewType::Overhang), logarithmic ? 1 : 0);
        // Orca: Lines the G-code does not measure keep their own color.
        append_item(EItemType::Rect, libvgcode::convert(libvgcode::NO_OVERHANG_COLOR), { { _u8L("N/A"), 0 } });
        if (ImGui::IsItemHovered())
            imgui.tooltip(_u8L("Only walls, top and bottom surfaces, and external bridges have overhang data."), ImGui::GetFontSize() * 20.0f);
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { _u8L("Show as percentage"), _u8L("Show as logarithmic scale"), _u8L("Hide supports") } },
            { _u8L("Display"), { "" } } }, icon_size);
        append_headers({ { _u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1] } });
        const bool percentage = m_viewer.is_overhang_percentage();
        // Orca: An option's tooltip shows over its whole row, the eye icon included, which starts at `row_top`.
        const auto row_hovered = [](float row_top) {
            const ImVec2 window = ImGui::GetWindowPos();
            return ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect({ window.x, row_top },
                { window.x + ImGui::GetWindowWidth(), ImGui::GetItemRectMax().y });
        };
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 3.f));
        const float percentage_row = ImGui::GetCursorScreenPos().y;
        // TRN G-code preview, an option of the Overhang view: show percentages instead of angles.
        append_item(EItemType::None, ColorRGBA::WHITE(), { { _u8L("Show as percentage"), offsets[0] } },
            true, predictable_icon_pos, percentage, [this, &imgui, percentage]() {
                // Orca: Recolor without reslicing and request another frame to refresh the legend and marker too.
                m_viewer.set_overhang_percentage(!percentage);
                imgui.set_requires_extra_frame();
                wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
            });
        if (row_hovered(percentage_row))
            // TRN G-code preview, tooltip of the "Show as percentage" option of the Overhang view, which otherwise
            // shows angles.
            imgui.tooltip(_u8L("On: the share of each line's width that has no material below it. Walls that reach "
                               "further than a full width show the full share.\n"
                               "Off: an angle. Outer walls show the angle of their face, inner walls the angle of "
                               "their own outer edge. Top and bottom surfaces and external bridges show "
                               "an equivalent angle, which "
                               "jumps to 90° once they are fully unsupported."),
                ImGui::GetFontSize() * 20.0f);
        // Orca: Reuse the legend's option row and refresh immediately without modifying G-code or reslicing.
        const float logarithmic_row = ImGui::GetCursorScreenPos().y;
        // TRN G-code preview, an option of the Overhang view: a logarithmic color scale.
        append_item(EItemType::None, ColorRGBA::WHITE(), { { _u8L("Show as logarithmic scale"), offsets[0] } },
            true, predictable_icon_pos, logarithmic, [this, &imgui, logarithmic]() {
                m_viewer.set_overhang_logarithmic(!logarithmic);
                imgui.set_requires_extra_frame();
                wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
            });
        if (row_hovered(logarithmic_row))
            // TRN G-code preview, tooltip of the "Show as logarithmic scale" option of the Overhang view.
            imgui.tooltip(_u8L("Spreads the colors over small values, so slight overhangs stand out, while steep ones "
                               "share the last colors."),
                ImGui::GetFontSize() * 20.0f);
        const bool hide_supports = m_viewer.hides_overhang_supports();
        // TRN Overhang preview only. Hides both supports and support interfaces.
        append_item(EItemType::None, ColorRGBA::WHITE(), { { _u8L("Hide supports"), offsets[0] } },
            true, predictable_icon_pos, hide_supports, [this, &imgui, hide_supports]() {
                m_viewer.set_hide_overhang_supports(!hide_supports);
                update_moves_slider();
                imgui.set_requires_extra_frame();
                wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
            });
        ImGui::PopStyleVar(1);
        break;
    }
    case libvgcode::EViewType::Speed:       {
        append_range(m_viewer.get_color_range(libvgcode::EViewType::Speed), 0);
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { _u8L("Travel")}}, { _u8L("Display"), {""}} }, icon_size);
        append_headers({ {_u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1]} });
        const bool travel_visible = m_viewer.is_option_visible(libvgcode::EOptionType::Travels);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 3.0f));
        append_item(EItemType::None, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), { {_u8L("Travel"), offsets[0] }}, true, predictable_icon_pos/*ORCA checkbox_pos*/, travel_visible, [this]() {
            toggle_option_visibility(libvgcode::EOptionType::Travels);
            // refresh(*m_gcode_result, wxGetApp().plater()->get_extruder_colors_from_plater_config(m_gcode_result));
            });
        ImGui::PopStyleVar(1);
        break;
    }
    case libvgcode::EViewType::ActualSpeed: {
        append_range(m_viewer.get_color_range(libvgcode::EViewType::ActualSpeed), 0);
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { _u8L("Travel")}}, { _u8L("Display"), {""}} }, icon_size);
        append_headers({ {_u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1]} });
        const bool travel_visible = m_viewer.is_option_visible(libvgcode::EOptionType::Travels);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 3.0f));
        append_item(EItemType::None, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), { {_u8L("Travel"), offsets[0] }}, true, predictable_icon_pos/*ORCA checkbox_pos*/, travel_visible, [this]() {
            toggle_option_visibility(libvgcode::EOptionType::Travels);
            // refresh(*m_gcode_result, wxGetApp().plater()->get_extruder_colors_from_plater_config(m_gcode_result));
            });
        ImGui::PopStyleVar(1);
        break;
    }
    case libvgcode::EViewType::Acceleration: {
        append_range(m_viewer.get_color_range(libvgcode::EViewType::Acceleration), 0);
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { _u8L("Travel")}}, { _u8L("Display"), {""}} }, icon_size);
        append_headers({ {_u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1]} });
        const bool travel_visible = m_viewer.is_option_visible(libvgcode::EOptionType::Travels);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 3.0f));
        append_item(EItemType::None, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), { {_u8L("Travel"), offsets[0] }}, true, predictable_icon_pos/*ORCA checkbox_pos*/, travel_visible, [this]() {
            toggle_option_visibility(libvgcode::EOptionType::Travels);
            });
        ImGui::PopStyleVar(1);
        break;
    }
    case libvgcode::EViewType::Jerk: {
        append_range(m_viewer.get_color_range(libvgcode::EViewType::Jerk), 1);
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { _u8L("Travel")}}, { _u8L("Display"), {""}} }, icon_size);
        append_headers({ {_u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1]} });
        const bool travel_visible = m_viewer.is_option_visible(libvgcode::EOptionType::Travels);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 3.0f));
        append_item(EItemType::None, libvgcode::convert(m_viewer.get_option_color(libvgcode::EOptionType::Travels)), { {_u8L("Travel"), offsets[0] }}, true, predictable_icon_pos/*ORCA checkbox_pos*/, travel_visible, [this]() {
            toggle_option_visibility(libvgcode::EOptionType::Travels);
            });
        ImGui::PopStyleVar(1);
        break;
    }
    case libvgcode::EViewType::FanSpeed:                 { append_range(m_viewer.get_color_range(libvgcode::EViewType::FanSpeed), 0); break; }
    case libvgcode::EViewType::Temperature:              { append_range(m_viewer.get_color_range(libvgcode::EViewType::Temperature), 0); break; }
// ORCA: Add Pressure Advance visualization support
    case libvgcode::EViewType::PressureAdvance:          { append_range(m_viewer.get_color_range(libvgcode::EViewType::PressureAdvance), 3); break; }
    case libvgcode::EViewType::LayerTimeLinear:          { append_range(m_viewer.get_color_range(libvgcode::EViewType::LayerTimeLinear), true); break; }
    case libvgcode::EViewType::LayerTimeLogarithmic:     { append_range(m_viewer.get_color_range(libvgcode::EViewType::LayerTimeLogarithmic), true); break; }
    case libvgcode::EViewType::VolumetricFlowRate:       { append_range(m_viewer.get_color_range(libvgcode::EViewType::VolumetricFlowRate), 2); break; }
    case libvgcode::EViewType::ActualVolumetricFlowRate: { append_range(m_viewer.get_color_range(libvgcode::EViewType::ActualVolumetricFlowRate), 2); break; }
    case libvgcode::EViewType::Tool:
    {
        // shows only extruders actually used
        char buf[64];
        size_t i = 0;
        const std::vector<uint8_t>& used_extruders_ids = m_viewer.get_used_extruders_ids();
        for (uint8_t extruder_id : used_extruders_ids) {
            const std::string weight_text = format_compact_weight(model_used_filaments_g[i], imperial_units);
            ::sprintf(buf, imperial_units ? "%.2f in    %s" : "%.2f m    %s", model_used_filaments_m[i], weight_text.c_str());
            append_item(EItemType::Rect, shown_filament_color(libvgcode::convert(m_viewer.get_tool_colors()[extruder_id])), { { _u8L("Extruder") + " " + std::to_string(extruder_id + 1), offsets[0]}, {buf, offsets[1]} });
            // append_item(EItemType::Rect, libvgcode::convert(m_viewer.get_tool_colors()[extruder_id]), _u8L("Extruder") + " " + std::to_string(extruder_id + 1),
            // true, "", 0.0f, 0.0f, offsets, used_filaments_m[extruder_id], used_filaments_g[extruder_id]);
            i++;
        }
        break;
    }
    case libvgcode::EViewType::Summary:
    {
        char buf[64];
        imgui.text(_u8L("Total") + ":");
        ImGui::SameLine();
        const std::string total_weight_text = format_compact_weight(ps.total_weight, imperial_units);
        ::sprintf(buf, imperial_units ? "%.2f in / %s" : "%.2f m / %s", ps.total_used_filament / koef, total_weight_text.c_str());
        imgui.text(buf);

        ImGui::Dummy({window_padding, window_padding});
        ImGui::SameLine();
        imgui.text(_u8L("Cost") + ":");
        ImGui::SameLine();
        ::sprintf(buf, "%.2f", ps.total_cost);
        imgui.text(buf);

        ImGui::Dummy({window_padding, window_padding});
        ImGui::SameLine();
        imgui.text(_u8L("Total time") + ":");
        ImGui::SameLine();
        imgui.text(get_short_time_dhms(time_mode.time, localized_time_units()));
        break;
    }
    case libvgcode::EViewType::ColorPrint: {
        //BBS: replace model custom gcode with current plate custom gcode
        const std::vector<CustomGCode::Item>& custom_gcode_per_print_z = wxGetApp().is_editor() ? wxGetApp().plater()->model().get_curr_plate_custom_gcodes().gcodes : m_custom_gcode_per_print_z;
        size_t total_items = 1;
        // BBS: no ColorChange type, use ToolChange
        //const std::vector<uint8_t>& used_extruders_ids = m_viewer.get_used_extruders_ids();
        //for (uint8_t extruder_id : used_extruders_ids) {
        //    total_items += color_print_ranges(extruder_id, custom_gcode_per_print_z).size();
        //}

        const bool need_scrollable = static_cast<float>(total_items) * (icon_size + ImGui::GetStyle().ItemSpacing.y) > child_height;

        // add scrollable region, if needed
        if (need_scrollable)
            ImGui::BeginChild("color_prints", { -1.0f, child_height }, false);

        // shows only extruders actually used
        size_t i = 0;
        const std::vector<uint8_t>& used_extruders_ids = m_viewer.get_used_extruders_ids();
        auto tool_colors = m_viewer.get_tool_colors();
        for (auto extruder_idx : used_extruders_ids) {
            if (i < model_used_filaments_m.size() && i < model_used_filaments_g.size()) {
                std::vector<std::pair<std::string, float>> columns_offsets;
                columns_offsets.push_back({ std::to_string(extruder_idx + 1), color_print_offsets[_u8L("Filament")]});

                char buf[64];
                float column_sum_m = 0.0f;
                float column_sum_g = 0.0f;
                if (displayed_columns & ColumnData::Model) {
                    const std::string weight_text = format_compact_weight(model_used_filaments_g[i], imperial_units);
                    if ((displayed_columns & ~ColumnData::Model) > 0)
                        ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", model_used_filaments_m[i], weight_text.c_str());
                    else
                        ::sprintf(buf, imperial_units ? "%.2f in    %s" : "%.2f m    %s", model_used_filaments_m[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, color_print_offsets[_u8L("Model")] });
                    column_sum_m += model_used_filaments_m[i];
                    column_sum_g += model_used_filaments_g[i];
                }
                if (displayed_columns & ColumnData::Support) {
                    const std::string weight_text = format_compact_weight(support_used_filaments_g[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", support_used_filaments_m[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, color_print_offsets[_u8L("Support")] });
                    column_sum_m += support_used_filaments_m[i];
                    column_sum_g += support_used_filaments_g[i];
                }
                if (displayed_columns & ColumnData::Flushed) {
                    const std::string weight_text = format_compact_weight(flushed_filaments_g[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", flushed_filaments_m[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, color_print_offsets[_u8L("Flushed")]});
                    column_sum_m += flushed_filaments_m[i];
                    column_sum_g += flushed_filaments_g[i];
                }
                if (displayed_columns & ColumnData::WipeTower) {
                    const std::string weight_text = format_compact_weight(wipe_tower_used_filaments_g[i], imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", wipe_tower_used_filaments_m[i], weight_text.c_str());
                    columns_offsets.push_back({ buf, color_print_offsets[_u8L("Tower")] });
                    column_sum_m += wipe_tower_used_filaments_m[i];
                    column_sum_g += wipe_tower_used_filaments_g[i];
                }
                if ((displayed_columns & ~ColumnData::Model) > 0) {
                    const std::string weight_text = format_compact_weight(column_sum_g, imperial_units);
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", column_sum_m, weight_text.c_str());
                    columns_offsets.push_back({ buf, color_print_offsets[_u8L("Total")] });
                }

                if (i < sofit_remaining_cells.size())
                    columns_offsets.push_back({ sofit_remaining_cells[i], color_print_offsets[_u8L("Remaining")] });

                float checkbox_pos = std::max(predictable_icon_pos, color_print_offsets[_u8L("Display")]); // ORCA prefer predictable_icon_pos when header not reacing end
                append_item(EItemType::Rect, shown_filament_color(libvgcode::convert(tool_colors[extruder_idx])), columns_offsets, false, checkbox_pos/*ORCA*/, true, []() {},
                    i < sofit_negative_cells.size() && sofit_negative_cells[i]);
            }
            i++;
        }

        if (need_scrollable)
            ImGui::EndChild();

        // Sum of all rows
        char buf[64];
        if (used_extruders_ids.size() > 1) {
            // Separator
            ImGuiWindow* window = ImGui::GetCurrentWindow();
            const ImRect separator(ImVec2(window->Pos.x + window_padding * 3, window->DC.CursorPos.y), ImVec2(window->Pos.x + window->Size.x - window_padding * 3, window->DC.CursorPos.y + 1.0f));
            ImGui::ItemSize(ImVec2(0.0f, 0.0f));
            const bool item_visible = ImGui::ItemAdd(separator, 0);
            window->DrawList->AddLine(separator.Min, ImVec2(separator.Max.x, separator.Min.y), ImGui::GetColorU32(ImGuiCol_Separator));

            std::vector<std::pair<std::string, float>> columns_offsets;
            columns_offsets.push_back({ _u8L("Total"), color_print_offsets[_u8L("Filament")]});
            if (displayed_columns & ColumnData::Model) {
                const std::string weight_text = format_compact_weight(total_model_used_filament_g, imperial_units);
                if ((displayed_columns & ~ColumnData::Model) > 0)
                    ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", total_model_used_filament_m, weight_text.c_str());
                else
                    ::sprintf(buf, imperial_units ? "%.2f in    %s" : "%.2f m    %s", total_model_used_filament_m, weight_text.c_str());
                columns_offsets.push_back({ buf, color_print_offsets[_u8L("Model")] });
            }
            if (displayed_columns & ColumnData::Support) {
                const std::string weight_text = format_compact_weight(total_support_used_filament_g, imperial_units);
                ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", total_support_used_filament_m, weight_text.c_str());
                columns_offsets.push_back({ buf, color_print_offsets[_u8L("Support")] });
            }
            if (displayed_columns & ColumnData::Flushed) {
                const std::string weight_text = format_compact_weight(total_flushed_filament_g, imperial_units);
                ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", total_flushed_filament_m, weight_text.c_str());
                columns_offsets.push_back({ buf, color_print_offsets[_u8L("Flushed")] });
            }
            if (displayed_columns & ColumnData::WipeTower) {
                const std::string weight_text = format_compact_weight(total_wipe_tower_used_filament_g, imperial_units);
                ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", total_wipe_tower_used_filament_m, weight_text.c_str());
                columns_offsets.push_back({ buf, color_print_offsets[_u8L("Tower")] });
            }
            if ((displayed_columns & ~ColumnData::Model) > 0) {
                const std::string weight_text = format_compact_weight(total_model_used_filament_g + total_support_used_filament_g + total_flushed_filament_g + total_wipe_tower_used_filament_g, imperial_units);
                ::sprintf(buf, imperial_units ? "%.2f in\n%s" : "%.2f m\n%s", total_model_used_filament_m + total_support_used_filament_m + total_flushed_filament_m + total_wipe_tower_used_filament_m,
                    weight_text.c_str());
                columns_offsets.push_back({ buf, color_print_offsets[_u8L("Total")] });
            }
            append_item(EItemType::None, libvgcode::convert(tool_colors[0]), columns_offsets);
        }

        //BBS display filament change times
        ImGui::Dummy({window_padding, window_padding});
        ImGui::SameLine();
        imgui.text(_u8L("Filament change times") + ":");
        ImGui::SameLine();
        imgui.text(format_compact_count(m_print_statistics.total_filament_changes));

        //display tool change times
        ImGui::Dummy({window_padding, window_padding});
        ImGui::SameLine();
        imgui.text(_u8L("Tool changes") + ":");
        ImGui::SameLine();
        imgui.text(format_compact_count(m_print_statistics.total_extruder_changes));

        //BBS display cost
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(_u8L("Cost")+":");
        ImGui::SameLine();
        ::sprintf(buf, "%.2f", ps.total_cost);
        imgui.text(buf);

        break;
    }
    default: { break; }
    }

    // partial estimated printing time section
    if (new_view_type == libvgcode::EViewType::ColorPrint) {
        using Times = std::pair<float, float>;
        using TimesList = std::vector<std::pair<CustomGCode::Type, Times>>;

        // helper structure containig the data needed to render the time items
        struct PartialTime
        {
            enum class EType : unsigned char
            {
                Print,
                ColorChange,
                Pause
            };
            EType type;
            int extruder_id;
            ColorRGBA color1;
            ColorRGBA color2;
            Times times;
            std::pair<double, double> used_filament {0.0f, 0.0f};
        };
        using PartialTimes = std::vector<PartialTime>;

        auto generate_partial_times = [this, get_used_filament_from_volume](const TimesList& times, const std::vector<double>& used_filaments) {
            PartialTimes items;

            //BBS: replace model custom gcode with current plate custom gcode
            std::vector<CustomGCode::Item> custom_gcode_per_print_z = wxGetApp().is_editor() ? wxGetApp().plater()->model().get_curr_plate_custom_gcodes().gcodes : m_custom_gcode_per_print_z;
            const size_t extruders_count = get_extruders_count();
            std::vector<ColorRGBA> last_color(extruders_count);
            for (size_t i = 0; i < extruders_count; ++i) {
                last_color[i] = shown_filament_color(libvgcode::convert(m_viewer.get_tool_colors()[i]));
            }
            int last_extruder_id = 1;
            int color_change_idx = 0;
            for (const auto& time_rec : times) {
                switch (time_rec.first)
                {
                case CustomGCode::PausePrint: {
                    auto it = std::find_if(custom_gcode_per_print_z.begin(), custom_gcode_per_print_z.end(), [time_rec](const CustomGCode::Item& item) { return item.type == time_rec.first; });
                    if (it != custom_gcode_per_print_z.end()) {
                        items.push_back({ PartialTime::EType::Print, it->extruder, last_color[it->extruder - 1], ColorRGBA::BLACK(), time_rec.second });
                        items.push_back({ PartialTime::EType::Pause, it->extruder, ColorRGBA::BLACK(), ColorRGBA::BLACK(), time_rec.second });
                        custom_gcode_per_print_z.erase(it);
                    }
                    break;
                }
                case CustomGCode::ColorChange: {
                    auto it = std::find_if(custom_gcode_per_print_z.begin(), custom_gcode_per_print_z.end(), [time_rec](const CustomGCode::Item& item) { return item.type == time_rec.first; });
                    if (it != custom_gcode_per_print_z.end()) {
                        items.push_back({ PartialTime::EType::Print, it->extruder, last_color[it->extruder - 1], ColorRGBA::BLACK(), time_rec.second, get_used_filament_from_volume(used_filaments[color_change_idx++], it->extruder - 1) });
                        ColorRGBA color;
                        decode_color(it->color, color);
                        color = shown_filament_color(color);
                        items.push_back({ PartialTime::EType::ColorChange, it->extruder, last_color[it->extruder - 1], color, time_rec.second });
                        last_color[it->extruder - 1] = color;
                        last_extruder_id = it->extruder;
                        custom_gcode_per_print_z.erase(it);
                    }
                    else
                        items.push_back({ PartialTime::EType::Print, last_extruder_id, last_color[last_extruder_id - 1], ColorRGBA::BLACK(), time_rec.second, get_used_filament_from_volume(used_filaments[color_change_idx++], last_extruder_id - 1) });

                    break;
                }
                default: { break; }
                }
            }

            return items;
        };

        auto append_color_change = [&imgui](const ColorRGBA& color1, const ColorRGBA& color2, const std::array<float, 4>& offsets, const Times& times) {
            imgui.text(_u8L("Color change"));
            ImGui::SameLine();

            float icon_size = ImGui::GetTextLineHeight();
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            ImVec2 pos = ImGui::GetCursorScreenPos();
            pos.x -= 0.5f * ImGui::GetStyle().ItemSpacing.x;

            add_swatch(draw_list, { pos.x + 1.0f, pos.y + 1.0f }, { pos.x + icon_size - 1.0f, pos.y + icon_size - 1.0f }, color1);
            pos.x += icon_size;
            add_swatch(draw_list, { pos.x + 1.0f, pos.y + 1.0f }, { pos.x + icon_size - 1.0f, pos.y + icon_size - 1.0f }, color2);

            ImGui::SameLine(offsets[0]);
            imgui.text(get_short_time_dhms(times.second - times.first, localized_time_units()));
        };

        auto append_print = [&imgui, imperial_units](const ColorRGBA& color, const std::array<float, 4>& offsets, const Times& times, std::pair<double, double> used_filament) {
            imgui.text(_u8L_CONTEXT("Print", "Noun"));
            ImGui::SameLine();

            float icon_size = ImGui::GetTextLineHeight();
            ImDrawList* draw_list = ImGui::GetWindowDrawList();
            ImVec2 pos = ImGui::GetCursorScreenPos();
            pos.x -= 0.5f * ImGui::GetStyle().ItemSpacing.x;

            add_swatch(draw_list, { pos.x + 1.0f, pos.y + 1.0f }, { pos.x + icon_size - 1.0f, pos.y + icon_size - 1.0f }, color);

            ImGui::SameLine(offsets[0]);
            imgui.text(get_short_time_dhms(times.second, localized_time_units()));
            ImGui::SameLine(offsets[1]);
            imgui.text(get_short_time_dhms(times.first, localized_time_units()));
            if (used_filament.first > 0.0f) {
                char buffer[64];
                ImGui::SameLine(offsets[2]);
                ::sprintf(buffer, "%.2f%s", used_filament.first, imperial_units ? L_CONTEXT("in", "inches") : L_CONTEXT("m", "meter")); // ORCA don't use spacing between value and unit
                imgui.text(buffer);

                ImGui::SameLine(offsets[3]);
                imgui.text(format_compact_weight(used_filament.second, imperial_units));
            }
        };

        PartialTimes partial_times = generate_partial_times(time_mode.custom_gcode_times, m_print_statistics.volumes_per_color_change);
        if (!partial_times.empty()) {
            labels.clear();
            times.clear();

            for (const PartialTime& item : partial_times) {
                switch (item.type)
                {
                case PartialTime::EType::Print:       { labels.push_back(_u8L_CONTEXT("Print", "Noun")); break; }
                case PartialTime::EType::Pause:       { labels.push_back(_u8L("Pause")); break; }
                case PartialTime::EType::ColorChange: { labels.push_back(_u8L("Color change")); break; }
                }
                times.push_back(get_short_time_dhms(item.times.second, localized_time_units()));
            }

            std::string longest_used_filament_string;
            for (const PartialTime& item : partial_times) {
                if (item.used_filament.first > 0.0f) {
                    char buffer[64];
                    ::sprintf(buffer, "%.2f%s", item.used_filament.first, imperial_units ? L_CONTEXT("in", "inches") : L_CONTEXT("m", "meter")); // ORCA don't use spacing between value and unit
                    if (::strlen(buffer) > longest_used_filament_string.length())
                        longest_used_filament_string = buffer;
                }
            }

            //offsets = calculate_offsets(labels, times, { _u8L("Event"), _u8L("Remaining time"), _u8L("Duration"), longest_used_filament_string }, 2.0f * icon_size);

            //ImGui::Spacing();
            //append_headers({ _u8L("Event"), _u8L("Remaining time"), _u8L("Duration"), _u8L("Used filament") }, offsets);
            //const bool need_scrollable = static_cast<float>(partial_times.size()) * (icon_size + ImGui::GetStyle().ItemSpacing.y) > child_height;
            //if (need_scrollable)
            //    // add scrollable region
            //    ImGui::BeginChild("events", { -1.0f, child_height }, false);

            //for (const PartialTime& item : partial_times) {
            //    switch (item.type)
            //    {
            //    case PartialTime::EType::Print: {
            //        append_print(item.color1, offsets, item.times, item.used_filament);
            //        break;
            //    }
            //    case PartialTime::EType::Pause: {
            //        imgui.text(_u8L("Pause"));
            //        ImGui::SameLine(offsets[0]);
            //        imgui.text(get_short_time_dhms(item.times.second - item.times.first, localized_time_units()));
            //        break;
            //    }
            //    case PartialTime::EType::ColorChange: {
            //        append_color_change(item.color1, item.color2, offsets, item.times);
            //        break;
            //    }
            //    }
            //}

            //if (need_scrollable)
            //    ImGui::EndChild();
        }
    }

    // travel paths section
    if (m_viewer.is_option_visible(libvgcode::EOptionType::Travels)) {
        switch (m_viewer.get_view_type())
        {
        case libvgcode::EViewType::Speed:
        case libvgcode::EViewType::ActualSpeed:
        case libvgcode::EViewType::Acceleration:
        case libvgcode::EViewType::Jerk:
        case libvgcode::EViewType::Tool:
        case libvgcode::EViewType::ColorPrint: {
            break;
        }
        default: {
            // BBS GUI:refactor
            // title
            //ImGui::Spacing();
            //imgui.title(_u8L("Travel"));
            //// items
            //append_item(EItemType::Line, Travel_Colors[0], _u8L("Movement"));
            //append_item(EItemType::Line, Travel_Colors[1], _u8L("Extrusion"));
            //append_item(EItemType::Line, Travel_Colors[2], _u8L("Retraction"));

            break;
        }
        }
    }

    // wipe paths section
    //if (m_buffers[buffer_id(EMoveType::Wipe)].visible) {
    //    switch (m_view_type)
    //    {
    //    case EViewType::Feedrate:
    //    case EViewType::Tool:
    //    case EViewType::ColorPrint: { break; }
    //    default: {
    //        // title
    //        ImGui::Spacing();
    //        ImGui::Dummy({ window_padding, window_padding });
    //        ImGui::SameLine();
    //        imgui.title(_u8L("Wipe"));

    //        // items
    //        append_item(EItemType::Line, Wipe_Color, { {_u8L("Wipe"), 0} });

    //        break;
    //    }
    //    }
    //}

    //auto add_option = [this, append_item](EMoveType move_type, EOptionsColors color, const std::string& text) {
    //    const TBuffer& buffer = m_buffers[buffer_id(move_type)];
    //    if (buffer.visible && buffer.has_data())
    //        append_item(EItemType::Circle, Options_Colors[static_cast<unsigned int>(color)], text);
    //};

    /* BBS GUI refactor */
    // options section
    //if (any_option_available()) {
    //    // title
    //    ImGui::Spacing();
    //    imgui.title(_u8L("Options"));

    //    // items
    //    add_option(EMoveType::Retract, EOptionsColors::Retractions, _u8L("Retractions"));
    //    add_option(EMoveType::Unretract, EOptionsColors::Unretractions, _u8L("Deretractions"));
    //    add_option(EMoveType::Seam, EOptionsColors::Seams, _u8L("Seams"));
    //    add_option(EMoveType::Tool_change, EOptionsColors::ToolChanges, _u8L("Tool changes"));
    //    add_option(EMoveType::Color_change, EOptionsColors::ColorChanges, _u8L("Color changes"));
    //    add_option(EMoveType::Pause_Print, EOptionsColors::PausePrints, _u8L("Print pauses"));
    //    add_option(EMoveType::Custom_GCode, EOptionsColors::CustomGCodes, _u8L("Custom G-codes"));
    //}


    // settings section
    bool has_settings = false;
    has_settings |= !m_settings_ids.print.empty();
    has_settings |= !m_settings_ids.printer.empty();
    bool has_filament_settings = true;
    has_filament_settings &= !m_settings_ids.filament.empty();
    for (const std::string& fs : m_settings_ids.filament) {
        has_filament_settings &= !fs.empty();
    }
    has_settings |= has_filament_settings;
    //BBS: add only gcode mode
    bool show_settings = m_only_gcode_in_preview; //wxGetApp().is_gcode_viewer();
    show_settings &= (new_view_type == libvgcode::EViewType::FeatureType || new_view_type == libvgcode::EViewType::Tool);
    show_settings &= has_settings;
    if (show_settings) {
        auto calc_offset = [this]() {
            float ret = 0.0f;
            if (!m_settings_ids.printer.empty())
                ret = std::max(ret, ImGui::CalcTextSize((_u8L("Printer") + std::string(":")).c_str()).x);
            if (!m_settings_ids.print.empty())
                ret = std::max(ret, ImGui::CalcTextSize((_u8L("Print settings") + std::string(":")).c_str()).x);
            if (!m_settings_ids.filament.empty()) {
                for (unsigned char i : m_viewer.get_used_extruders_ids()) {
                    ret = std::max(ret, ImGui::CalcTextSize((_u8L("Filament") + " " + std::to_string(i + 1) + ":").c_str()).x);
                }
            }
            if (ret > 0.0f)
                ret += 2.0f * ImGui::GetStyle().ItemSpacing.x;
            return ret;
        };

        ImGui::Spacing();
        imgui.title(_u8L("Settings"));

        float offset = calc_offset();

        if (!m_settings_ids.printer.empty()) {
            imgui.text(_u8L("Printer") + ":");
            ImGui::SameLine(offset);
            imgui.text(m_settings_ids.printer);
        }
        if (!m_settings_ids.print.empty()) {
            imgui.text(_u8L("Print settings") + ":");
            ImGui::SameLine(offset);
            imgui.text(m_settings_ids.print);
        }
        if (!m_settings_ids.filament.empty()) {
            for (unsigned char i : m_viewer.get_used_extruders_ids()) {
                if (i < static_cast<unsigned char>(m_settings_ids.filament.size()) && !m_settings_ids.filament[i].empty()) {
                    std::string txt = _u8L("Filament");
                    txt += (m_viewer.get_used_extruders_count() == 1) ? ":" : " " + std::to_string(i + 1);
                    imgui.text(txt);
                    ImGui::SameLine(offset);
                    imgui.text(m_settings_ids.filament[i]);
                }
            }
        }
    }
    // Custom G-code overview
    std::vector<CustomGCode::Item> custom_gcode_per_print_z = wxGetApp().is_editor() ?
                                                                  wxGetApp().plater()->model().get_curr_plate_custom_gcodes().gcodes :
                                                                  m_custom_gcode_per_print_z;
    if (custom_gcode_per_print_z.size() != 0) {
        float max_len = window_padding + 2 * ImGui::GetStyle().ItemSpacing.x;
        ImGui::Spacing();
        // Title Line
        std::string cgcode_title_str       = _u8L("Custom G-code");
        std::string cgcode_layer_str       = _u8L("Layer");
        std::string cgcode_time_str        =  _u8L("Time");
        // Types of custom gcode
        std::string cgcode_pause_str = _u8L("Pause");
        std::string cgcode_template_str= _u8L("Template");
        std::string cgcode_toolchange_str = _u8L("Tool Change");
        std::string cgcode_custom_str = _u8L("Custom");
        std::string cgcode_unknown_str = _u8L("Unknown");

        // Get longest String
        max_len += std::max(ImGui::CalcTextSize(cgcode_title_str.c_str()).x,
                                              std::max(ImGui::CalcTextSize(cgcode_pause_str.c_str()).x,
                                                       std::max(ImGui::CalcTextSize(cgcode_template_str.c_str()).x,
                                                                std::max(ImGui::CalcTextSize(cgcode_toolchange_str.c_str()).x,
                                                                         std::max(ImGui::CalcTextSize(cgcode_custom_str.c_str()).x,
                                                                                  ImGui::CalcTextSize(cgcode_unknown_str.c_str()).x))))

        );

        ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() * 0.1));
        ImGui::Dummy({window_padding, window_padding});
        ImGui::SameLine();
        imgui.title(cgcode_title_str,true);
        ImGui::SameLine(max_len);
        imgui.title(cgcode_layer_str, true);
        ImGui::SameLine(max_len*1.5);
        imgui.title(cgcode_time_str, false);

        // ORCA: Get layer Zs as doubles
        std::vector<double> layer_zs = get_layers_zs();
        // loop invariant, same reason as the layer Zs above
        const std::vector<float> layer_times = m_viewer.get_layers_estimated_times();

        for (Slic3r::CustomGCode::Item custom_gcode : custom_gcode_per_print_z) {
            ImGui::Dummy({window_padding, window_padding});
            ImGui::SameLine();

            switch (custom_gcode.type) {
            case CustomGCode::PausePrint: imgui.text(cgcode_pause_str); break;
            case CustomGCode::Template: imgui.text(cgcode_template_str); break;
            case CustomGCode::ToolChange: imgui.text(cgcode_toolchange_str); break;
            case CustomGCode::Custom: imgui.text(cgcode_custom_str); break;
            default: imgui.text(cgcode_unknown_str); break;
            }
            ImGui::SameLine(max_len);
            char buf[64];
            int layer = find_close_layer_idx(layer_zs, custom_gcode.print_z, epsilon()); // ORCA: find layer index by Z
            ::sprintf(buf, "%d", layer + 1); // +1 because layer 0 is the first layer
            imgui.text(buf);
            ImGui::SameLine(max_len * 1.5);

            float custom_gcode_time = 0;
            if (layer > 0)
            {
                for (int i = 0; i < layer; i++) { // sum all previous layers time
                    custom_gcode_time += layer_times[i];
                }
            }
            imgui.text(get_short_time_dhms(custom_gcode_time, localized_time_units()));

        }
    }


    // total estimated printing time section
    ImGui::Spacing();
    std::string time_title = m_viewer.get_view_type() == libvgcode::EViewType::FeatureType ? _u8L("Total estimation") : _u8L("Time Estimation");
    const libvgcode::ETimeMode time_mode_id = m_viewer.get_time_mode();
    if (can_switch_time_mode()) {
        switch (time_mode_id)
        {
        case libvgcode::ETimeMode::Normal: { time_title += " [" + _u8L("Normal mode") + "]"; break; }
        default: { assert(false); break; }
        }
    }
    ImGui::Dummy(ImVec2(0.0f, ImGui::GetFontSize() * 0.1));
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine();
    imgui.title(time_title);
    std::string total_filament_str = _u8L("Total Filament");
    std::string model_filament_str = _u8L("Model Filament");
    std::string sofit_remaining_str = _u8L("Filament Remaining");
    std::string cost_str = _u8L("Cost");
    std::string prepare_str = _u8L("Prepare time");
    std::string print_str = _u8L("Model printing time");
    std::string total_str = _u8L("Total time");
    float max_len = window_padding + 2 * ImGui::GetStyle().ItemSpacing.x;
    if (m_viewer.get_layers_count() == 0)
        max_len += ImGui::CalcTextSize(total_str.c_str()).x;
    else {
        if (m_viewer.get_view_type() == libvgcode::EViewType::FeatureType)
            max_len += std::max(ImGui::CalcTextSize(cost_str.c_str()).x,
                std::max(ImGui::CalcTextSize(print_str.c_str()).x,
                    std::max(std::max(ImGui::CalcTextSize(prepare_str.c_str()).x, ImGui::CalcTextSize(total_str.c_str()).x),
                        std::max(ImGui::CalcTextSize(total_filament_str.c_str()).x, std::max(ImGui::CalcTextSize(model_filament_str.c_str()).x, ImGui::CalcTextSize(sofit_remaining_str.c_str()).x)))));
        else
            max_len += std::max(ImGui::CalcTextSize(print_str.c_str()).x,
                (std::max(ImGui::CalcTextSize(prepare_str.c_str()).x, ImGui::CalcTextSize(total_str.c_str()).x)));
    }
    if (m_viewer.get_view_type() == libvgcode::EViewType::FeatureType) {
        //BBS display filament cost
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(total_filament_str + ":");
        ImGui::SameLine(max_len);
        //BBS: use current plater's print statistics
        bool imperial_units = wxGetApp().app_config->get("use_inches") == "1";
        char buf[64];
        ::sprintf(buf, "%.2f%s", ps.total_used_filament / koef, imperial_units ? L_CONTEXT("in", "inches") : L_CONTEXT("m", "meter")); // ORCA don't use spacing between value and unit
        imgui.text(buf);
        ImGui::SameLine();
        imgui.text("  " + format_compact_weight(ps.total_weight, imperial_units));
        // SOFIT Preview is informational only; it never changes inventory.
        // The summary row applies to any single active filament slot.
        // Do not charge the total print to one spool in a multi-extruder job.
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(sofit_remaining_str + ":");
        ImGui::SameLine(max_len);
        const auto* sofit_bundle = wxGetApp().preset_bundle;
        const auto& sofit_extruders = m_viewer.get_used_extruders_ids();
        bool sofit_available = false;
        double sofit_remaining = 0.0;
        if (sofit_bundle && sofit_extruders.size() == 1) {
            // Cache the independent JSON inventory briefly rather than reading
            // from disk on every ImGui frame. Reload after manual edits.
            static SOFIT::Inventory sofit_preview_inventory;
            static bool sofit_preview_loaded = false;
            static auto sofit_preview_checked = std::chrono::steady_clock::time_point{};
            static std::uint64_t sofit_preview_revision = 0;
            const auto now = std::chrono::steady_clock::now();
            if (sofit_preview_revision != SOFIT::revision() || now - sofit_preview_checked >= std::chrono::seconds(1)) {
                sofit_preview_revision = SOFIT::revision();
                sofit_preview_loaded = sofit_preview_inventory.load();
                sofit_preview_checked = now;
            }
            if (sofit_preview_loaded) {
                const auto& printer = sofit_bundle->printers.get_selected_preset().name;
                const auto filament = SOFIT::slot_key(*sofit_extruders.begin());
                const auto record = sofit_preview_inventory.get(printer, filament);
                if (SOFIT::committed_projection(printer, filament,
                        wxGetApp().plater()->get_partplate_list().get_curr_plate_index(),
                        static_cast<std::uint64_t>(m_last_result_id), sofit_remaining)) {
                    sofit_available = std::isfinite(sofit_remaining);
                } else if (record.active() && std::isfinite(ps.total_weight)) {
                    sofit_remaining = record.current() - (total_model_used_filament_g + total_support_used_filament_g + total_flushed_filament_g + total_wipe_tower_used_filament_g);
                    sofit_available = std::isfinite(sofit_remaining);
                }
            }
        }
        if (sofit_available) {
            ::sprintf(buf, "%.2f g", sofit_remaining);
            if (sofit_remaining < 0.0)
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.25f, 0.25f, 1.0f));
            imgui.text(buf);
            if (sofit_remaining < 0.0)
                ImGui::PopStyleColor();
        } else {
            imgui.text("-");
        }
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(model_filament_str + ":");
        ImGui::SameLine(max_len);
        auto exlude_m = total_support_used_filament_m + total_flushed_filament_m + total_wipe_tower_used_filament_m;
        auto exlude_g = total_support_used_filament_g + total_flushed_filament_g + total_wipe_tower_used_filament_g;
        ::sprintf(buf, "%.2f%s", ps.total_used_filament / koef - exlude_m, imperial_units ? L_CONTEXT("in", "inches") : L_CONTEXT("m", "meter")); // ORCA don't use spacing between value and unit);
        imgui.text(buf);
        ImGui::SameLine();
        imgui.text("  " + format_compact_weight(ps.total_weight - exlude_g, imperial_units));
        //BBS: display cost of filaments
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(cost_str + ":");
        ImGui::SameLine(max_len);
        ::sprintf(buf, "%.2f", ps.total_cost);
        imgui.text(buf);
    }
    //BBS: start gcode is mostly same with prepeare time
    if (time_mode.prepare_time != 0.0f) {
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        imgui.text(prepare_str + ":");
        ImGui::SameLine(max_len);
        imgui.text(get_short_time_dhms(time_mode.prepare_time, localized_time_units()));
    }
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine();
    imgui.text(print_str + ":");
    ImGui::SameLine(max_len);
    imgui.text(get_short_time_dhms(time_mode.time - time_mode.prepare_time, localized_time_units()));
    ImGui::Dummy({ window_padding, window_padding });
    ImGui::SameLine();
    imgui.text(total_str + ":");
    ImGui::SameLine(max_len);
    imgui.text(get_short_time_dhms(time_mode.time, localized_time_units()));

    auto show_mode_button = [this, &imgui](const std::string& label, libvgcode::ETimeMode mode) {
        if (can_switch_time_mode() && imgui.button(label))
            set_time_mode(mode);
    };

    switch (time_mode_id) {
    case libvgcode::ETimeMode::Normal: {
        show_mode_button(_u8L("Show stealth mode"), libvgcode::ETimeMode::Stealth);
        break;
    }
    case libvgcode::ETimeMode::Stealth: {
        show_mode_button(_u8L("Show normal mode"), libvgcode::ETimeMode::Normal);
        break;
    }
    default : { assert(false); break; }
    }

    if (m_viewer.get_view_type() == libvgcode::EViewType::ColorPrint) {
        ImGui::Spacing();
        ImGui::Dummy({ window_padding, window_padding });
        ImGui::SameLine();
        offsets = calculate_offsets({ { _u8L("Options"), { ""}}, { _u8L("Display"), {""}} }, icon_size);
        offsets[1] = std::max(predictable_icon_pos, color_print_offsets[_u8L("Display")]); // ORCA prefer predictable_icon_pos when header not reacing end
        append_headers({ {_u8L("Options"), offsets[0] }, { _u8L("Display"), offsets[1]} });
        for (auto item : m_viewer.get_options())
            append_option_item(item, offsets);
    }
    ImGui::Dummy({ window_padding, window_padding });
    if (m_nozzle_nums > 1 && (m_viewer.get_view_type() == libvgcode::EViewType::Summary || m_viewer.get_view_type() == libvgcode::EViewType::ColorPrint)) // ORCA show only on summary and filament tab
        render_legend_color_arr_recommen(window_padding);


    legend_height = ImGui::GetCurrentWindow()->Size.y;
    imgui.end();
    ImGui::PopStyleColor(7);
    ImGui::PopStyleVar(2);
}

void GCodeViewer::push_combo_style()
{
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f * m_scale); // ORCA scale rounding
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f * m_scale); // ORCA scale frame size
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0,8.0));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.3f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImVec4(0.0f, 0.0f, 0.0f, 0.8f));
    ImGui::PushStyleColor(ImGuiCol_BorderActive, ImVec4(0.00f, 0.59f, 0.53f, 1.00f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.00f, 0.59f, 0.53f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.00f, 0.59f, 0.53f, 1.0f));
}
void GCodeViewer::pop_combo_style()
{
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(8);
}

void GCodeViewer::render_slider(int canvas_width, int canvas_height) {
    m_moves_slider->render(canvas_width, canvas_height);
    m_layers_slider->render(canvas_width, canvas_height);
}

} // namespace GUI
} // namespace Slic3r

