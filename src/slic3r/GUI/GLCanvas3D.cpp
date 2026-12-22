#include "PlateTransfer.hpp"
#include "PlateLayoutDialog.hpp"
#include "PreviewLayout.hpp"
#include "PreviewEstimate.hpp"
#include "ToolbarStyle.hpp"
#include "LiveToolbarStyle.hpp"
#include "DesignTokens.hpp"
#include "Widgets/Label.hpp"
#include "Typography.hpp"
#include <wx/font.h>
#include <wx/dcclient.h>
#include <wx/weakref.h>
#include "libslic3r/libslic3r.h"
#include "slic3r/GUI/SyntheticInput.hpp"
#include "slic3r/GUI/ToolbarLayout.hpp"
#include "libslic3r/Point.hpp"
#include <limits>
#include <string>
#include <sstream>
#include <iomanip>
#include <imgui.h>
#include <wx/event.h>
#include "slic3r/GUI/Event.hpp"
#include <vector>
#include <utility>
#include "libslic3r/Slicing.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include <cstddef>
#include <array>
#include <cassert>
#include <climits>
#include "libslic3r/BoundingBox.hpp"
#include <chrono>
#include "libslic3r/Polygon.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Config.hpp"
#include <wx/timer.h>
#include "slic3r/GUI/IMSlider.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ObjectID.hpp"
#include <memory>
#include "slic3r/GUI/SceneRaycaster.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/GCodeViewer.hpp"
#include <optional>
#include <map>
#include "slic3r/GUI/GUI_Geometry.hpp"
#include "libslic3r/PrintBase.hpp"
#include <tuple>
#include "libslic3r/SLA/SupportPoint.hpp"
#include "slic3r/GUI/MeshUtils.hpp"
#include "libslic3r/GCode/WipeTowerEstimate.hpp"
#include "slic3r/GUI/Gizmos/GLGizmoBase.hpp"
#include <wx/window.h>
#include "slic3r/GUI/GLTexture.hpp"
#include <ratio>
#include <wx/string.h>
#include "slic3r/GUI/GLToolbar.hpp"
#include <math.h>
#include <Eigen/Core>
#include <iterator>
#include <wx/app.h>
#include <cstdlib>
#include <wx/setup.h>
#include "libslic3r/Line.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/LifecycleEvents.hpp"
#include "slic3r/GUI/GUI_ObjectLayers.hpp"
#include "libslic3r/GCode/WipeTower.hpp"
#include "libslic3r/Geometry.hpp"
#include <wx/gdicmn.h>
#include "slic3r/GUI/Jobs/Job.hpp"
#include <cstring>
#include "libslic3r/Color.hpp"
#include <boost/container_hash/hash.hpp>
#include <cstdint>
#include <functional>
#include <wx/colour.h>
#include <wx/mousestate.h>
#include <string_view>
#include "slic3r/GUI/Selection.hpp"
#include "GLCanvas3D.hpp"
#include "ViewportLighting.hpp"
#include "WorkspaceStyle.hpp"
#include <Eigen/Geometry>
#include "SequentialPrintClearance.hpp"
#ifdef SLIC3R_CAD
#include "slic3r/GUI/CAD/DesignSketchTool.hpp"   // Design tab: interactive 2D sketch tool
#endif

#include <igl/unproject.h>

#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/Technologies.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/AppConfig.hpp"
#include "3DScene.hpp"
#include "BackgroundSlicingProcess.hpp"
#include "CameraUtils.hpp"
#include "GLModel.hpp"
#include "GLShader.hpp"
#include "libslic3r/ConnectedBodies.hpp"
#include "GUI.hpp"
#include "Tab.hpp"
#include "GUI_Preview.hpp"
#include "OpenGLManager.hpp"
#include "Plater.hpp"
#include "PartPlate.hpp"
#include "PlateEditingContext.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "MainFrame.hpp"
#include "WipeTowerDialog.hpp"
#include "ToolbarCustomizeDialog.hpp"
#include "GUI_App.hpp"
#include "Shortcuts.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_Colors.hpp"
#include "Mouse3DController.hpp"
#include "I18N.hpp"
#include "format.hpp"
#include "NotificationManager.hpp"
#include "PreviewFrameRateMonitor.hpp"
#include "DailyTips.hpp"
#include "FilamentMapDialog.hpp"
#include "Gizmos/GLGizmoUtils.hpp"

#include "slic3r/GUI/Gizmos/GLGizmoPainterBase.hpp"
#include "slic3r/Utils/UndoRedo.hpp"
#include "slic3r/Utils/MacDarkMode.hpp"
#include "slic3r/plugin/PluginManager.hpp"

#include <slic3r/GUI/GUI_Utils.hpp>

#if ENABLE_RETINA_GL
#include "slic3r/Utils/RetinaHelper.hpp"
#endif

#ifdef __APPLE__
#include "MacIME.hpp"
#endif

#include <glad/gl.h>

#include <wx/glcanvas.h>
#include <wx/bitmap.h>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/settings.h>
#include <wx/tooltip.h>
#include <wx/debug.h>
#include <wx/utils.h>
#include <wx/fontutil.h>
// Print now includes tbb, and tbb includes Windows. This breaks compilation of wxWidgets if included before wx.
#include "libslic3r/Print.hpp"
#include "libslic3r/SLAPrint.hpp"

#include "wxExtensions.hpp"

#include <tbb/parallel_for.h>
#include <tbb/spin_mutex.h>

#include <boost/functional/hash.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <iostream>
#include <float.h>
#include <algorithm>
#include <cmath>
#include <set>

#ifndef IMGUI_DEFINE_MATH_OPERATORS
#define IMGUI_DEFINE_MATH_OPERATORS
#endif
#include <imgui/imgui_internal.h>

#include <imguizmo/ImGuizmo.h>
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/SLA/Pad.hpp"
#include "libslic3r/TextConfiguration.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/3DBed.hpp"
#include "slic3r/GUI/FrameProfiler.hpp"
#include "slic3r/GUI/GLSelectionRectangle.hpp"
#include "slic3r/GUI/IMToolbar.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/KeyChord.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/SceneCache.hpp"
#include "slic3r/Utils/NetworkAgent.hpp"

#ifdef __WXMSW__
#if wxUSE_POPUPWIN
#include <wx/popupwin.h>
extern wxPopupWindow* wxCurrentPopupWindow;
#endif
#endif

using namespace std::string_view_literals;

static constexpr const float TRACKBALLSIZE = 0.8f;

static Slic3r::ColorRGBA DEFAULT_BG_LIGHT_COLOR      = { 0.906f, 0.906f, 0.906f, 1.0f };
static Slic3r::ColorRGBA DEFAULT_BG_LIGHT_COLOR_DARK = { 0.329f, 0.329f, 0.353f, 1.0f };
static Slic3r::ColorRGBA ERROR_BG_LIGHT_COLOR        = { 0.753f, 0.192f, 0.039f, 1.0f };
static Slic3r::ColorRGBA ERROR_BG_LIGHT_COLOR_DARK   = { 0.753f, 0.192f, 0.039f, 1.0f };

void Slic3r::GUI::GLCanvas3D::update_render_colors()
{
    DEFAULT_BG_LIGHT_COLOR = ImGuiWrapper::from_ImVec4(RenderColor::colors[RenderCol_3D_Background]);
}

void Slic3r::GUI::GLCanvas3D::load_render_colors()
{
    RenderColor::colors[RenderCol_3D_Background] = ImGuiWrapper::to_ImVec4(DEFAULT_BG_LIGHT_COLOR);
}

//static constexpr const float AXES_COLOR[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };

namespace Slic3r {
namespace GUI {

static void pan_camera(Camera& camera, const Vec2d& screen_delta, const Vec3d& anchor)
{
    // Orca: Derive world-units-per-pixel from the projection which produced the visible frame.
    // Perspective additionally scales with the eye-space depth of the point being dragged.
    const auto& viewport = camera.get_viewport();
    const auto& projection = camera.get_projection_matrix().matrix();
    const double depth_scale = camera.get_type() == Camera::EType::Perspective ?
        (anchor - camera.get_position()).dot(camera.get_dir_forward()) : 1.0;
    const double projection_x = projection(0, 0) * viewport[2];
    const double projection_y = projection(1, 1) * viewport[3];

    // Orca: X/Y projection coefficients already include zoom. Using them directly avoids a
    // project/unproject round-trip through window depth, whose precision depends on the scene frustum.
    if (viewport[2] > 0 && viewport[3] > 0 && anchor.allFinite() && depth_scale > EPSILON &&
        std::abs(projection_x) > EPSILON && std::abs(projection_y) > EPSILON) {
        const Vec3d displacement = 2.0 * depth_scale *
            (screen_delta.y() / projection_y * camera.get_dir_up() -
             screen_delta.x() / projection_x * camera.get_dir_right());
        if (displacement.allFinite()) {
            camera.translate(displacement);
            return;
        }
    }

    // Orca: Preserve the former target-plane behavior if the projection or anchor is invalid.
    // Screen Y grows downward, and the camera moves opposite to the drag.
    camera.translate(camera.get_inv_zoom() *
        (screen_delta.y() * camera.get_dir_up() - screen_delta.x() * camera.get_dir_right()));
}

#ifdef __WXGTK3__
// wxGTK3 seems to simulate OSX behavior in regard to HiDPI scaling support.
RetinaHelper::RetinaHelper(wxWindow* window) : m_window(window), m_self(nullptr) {}
RetinaHelper::~RetinaHelper() {}
float RetinaHelper::get_scale_factor() { return float(m_window->GetContentScaleFactor()); }
#endif // __WXGTK3__

// Fixed the collision between BuildVolume_Type::Convex and macro Convex defined inside /usr/include/X11/X.h that is included by WxWidgets 3.0.
#if defined(__linux__) && defined(Convex)
#undef Convex
#endif


std::string& get_object_limited_text() {
    static std::string object_limited_text = _u8L("An object is placed in the left/right nozzle-only area or exceeds the printable height of the left nozzle.\n"
            "Please ensure the filaments used by this object are not arranged to other nozzles.");
    return object_limited_text;
}

std::string& get_object_clashed_text() {
    static std::string object_clashed_text = _u8L("An object is laid over the boundary of plate or exceeds the height limit.\n"
            "Please solve the problem by moving it totally on or off the plate, and confirming that the height is within the build volume.");
    return object_clashed_text;
}

std::string& get_left_extruder_unprintable_text() {
    static std::string left_unprintable_text;
    return left_unprintable_text;
}

std::string& get_right_extruder_unprintable_text() {
    static std::string right_unprintable_text;
    return right_unprintable_text;
}

std::string& get_nozzle_filament_incompatible_text() {
    static std::string nozzle_filament_incompatible_text;
    return nozzle_filament_incompatible_text;
}

std::string& get_filament_mixture_warning_text(){
    static std::string filament_mixture_warning_text;
    return filament_mixture_warning_text;
}

std::string& get_single_extruder_mixed_filament_warning_text(){
    static std::string single_extruder_mixed_filament_warning_text;
    return single_extruder_mixed_filament_warning_text;
}


static std::string format_number(float value)
{
    std::ostringstream oss;
    oss << std::fixed << std::setprecision((static_cast<int>(value * 10) % 10 == 0) ? 0 : 1) << value;
    return oss.str();
}

wxString filament_printable_error_msg;

GLCanvas3D::LayersEditing::~LayersEditing()
{
    if (m_z_texture_id != 0) {
        glsafe(::glDeleteTextures(1, &m_z_texture_id));
        m_z_texture_id = 0;
    }
    for (auto &[object_id, object] : m_other_textures)
        this->release_object_texture(object);
    delete m_slicing_parameters;
}

const float GLCanvas3D::LayersEditing::THICKNESS_BAR_WIDTH = 70.0f;

void GLCanvas3D::LayersEditing::init()
{
    m_z_texture_id = create_texture();
}

unsigned int GLCanvas3D::LayersEditing::create_texture()
{
    GLuint texture_id = 0;
    glsafe(::glGenTextures(1, &texture_id));
    glsafe(::glBindTexture(GL_TEXTURE_2D, texture_id));
    if (!OpenGLManager::get_gl_info().is_core_profile() || !OpenGLManager::get_gl_info().is_mesa()) {
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
    }
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    return texture_id;
}

void GLCanvas3D::LayersEditing::set_config(const DynamicPrintConfig* config)
{
    m_config = config;
    delete m_slicing_parameters;
    m_slicing_parameters = nullptr;
    m_layers_texture.valid = false;
    m_layer_height_profile.clear();
    // The other objects read their slicing parameters and profiles again the next time they are drawn.
    // Their textures stay: they are regenerated only if what they show has changed.
    ++m_config_version;
}

void GLCanvas3D::LayersEditing::select_object(const Model& model, int object_id)
{
    const ModelObject* model_object_new = (object_id >= 0) ? model.objects[object_id] : nullptr;
    // Maximum height of an object changes when the object gets rotated or scaled.
    // Changing maximum height of an object will invalidate the layer heigth editing profile.
    // m_model_object->bounding_box() is cached, therefore it is cheap even if this method is called frequently.
    const float new_max_z = (model_object_new == nullptr) ? 0.0f : static_cast<float>(model_object_new->max_z());

    if (m_model_object != model_object_new || this->last_object_id != object_id || m_object_max_z != new_max_z ||
        (model_object_new != nullptr && m_model_object->id() != model_object_new->id())) {
        m_layer_height_profile.clear();
        delete m_slicing_parameters;
        m_slicing_parameters = nullptr;
        m_layers_texture.valid = false;
        this->last_object_id = object_id;
        m_model_object = model_object_new;
        m_object_max_z = new_max_z;
    }
    m_model = &model;
}

bool GLCanvas3D::LayersEditing::is_allowed() const
{
    return wxGetApp().get_shader("variable_layer_height") != nullptr && m_z_texture_id > 0;
}

float GLCanvas3D::LayersEditing::s_overlay_window_width;

// Orca: on a bar shared by several objects, the height at which lower ones end: a line across the
// bar, and an arrow pointing at it from the names of the objects. The label is kept on the canvas,
// below min_label_top, the bottom of the label above it, and below the toolbar row when it would reach
// into that row: toolbar_end is the bottom right corner of the row. Returns the bottom of this label.
static float render_object_top_mark(const std::string& label, float bar_left, float bar_right, float y, float min_label_top, float canvas_height,
                                    const ImVec2& toolbar_end)
{
    ImDrawList*  draw_list = ImGui::GetBackgroundDrawList();
    const ImU32  color     = ImGui::GetColorU32(ImGuiWrapper::COL_ORCA);
    const float  arrow     = 0.6f * ImGui::GetFontSize();
    const float  tip       = bar_left - 2.0f;
    draw_list->AddLine({ bar_left, y }, { bar_right, y }, color, 2.0f);

    const ImVec2 text_size = ImGui::CalcTextSize(label.c_str());
    const ImVec2 padding   = { 0.4f * ImGui::GetFontSize(), 0.2f * ImGui::GetFontSize() };
    const float  half_box  = 0.5f * text_size.y + padding.y;
    const float  text_x    = tip - arrow - 2.0f * padding.x - text_size.x;
    const float  min_top   = text_x - padding.x < toolbar_end.x ? std::max(min_label_top, toolbar_end.y) : min_label_top;
    const float  label_y   = std::min(std::max(y, std::max(min_top, 0.0f) + half_box), canvas_height - half_box);
    draw_list->AddTriangleFilled({ tip, y }, { tip - arrow, label_y - 0.6f * arrow }, { tip - arrow, label_y + 0.6f * arrow }, color);

    const ImVec2 text_pos  = { text_x, label_y - 0.5f * text_size.y };
    draw_list->AddRectFilled({ text_pos.x - padding.x, text_pos.y - padding.y }, { text_pos.x + text_size.x + padding.x, text_pos.y + text_size.y + padding.y },
        color, padding.y);
    draw_list->AddText(text_pos, IM_COL32_WHITE, label.c_str());
    return label_y + half_box;
}

// Orca: the names of the objects that end at one height, such as "Cube x3, Cone" with a multiplication
// sign: the first three names, then how many objects are left.
static std::string object_top_mark_label(const std::vector<std::pair<std::string, size_t>>& names)
{
    static constexpr size_t max_names = 3;
    std::string label;
    size_t      listed = 0;
    size_t      total  = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        total += names[i].second;
        if (i >= max_names)
            continue;
        if (i > 0)
            label += ", ";
        label += names[i].first;
        if (names[i].second > 1)
            // U+00D7 MULTIPLICATION SIGN, in the default ImGui glyph range.
            label += " \xC3\x97" + std::to_string(names[i].second);
        listed += names[i].second;
    }
    if (listed < total)
        label += " +" + std::to_string(total - listed);
    return label;
}

void GLCanvas3D::LayersEditing::render_variable_layer_height_dialog(GLCanvas3D& canvas) {
    if (!m_enabled)
        return;

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const Size& cnv_size = canvas.get_canvas_size();
    float left_pos = canvas.m_main_toolbar.get_item("layersediting")->render_left_pos;
    float x = (1 + left_pos) * cnv_size.get_width() / 2;

    const auto canvas_width = cnv_size.get_width();
    if (abs(GLCanvas3D::LayersEditing::s_overlay_window_width) > 0.01f) {
        if (x + GLCanvas3D::LayersEditing::s_overlay_window_width > canvas_width) {
            if (GLCanvas3D::LayersEditing::s_overlay_window_width > canvas_width)
                x = 0;
            else
                x = canvas_width - GLCanvas3D::LayersEditing::s_overlay_window_width;
        }
    }
    x = std::max(x, 0.0f);

    imgui.set_next_window_pos(x, canvas.m_main_toolbar.get_height(), ImGuiCond_Always, 0.0f, 0.0f);

    imgui.push_toolbar_style(canvas.get_scale());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * canvas.get_scale(), 4.0f * canvas.get_scale()));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * canvas.get_scale(), 10.0f * canvas.get_scale()));
    imgui.begin(_L("Variable layer height"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
    const float sliders_width = imgui.scaled(7.0f);
    const float input_box_width = 1.5 * imgui.get_slider_icon_size().x;

    if (imgui.button(_L("Adaptive")))
        wxPostEvent((wxEvtHandler*)canvas.get_wxglcanvas(), Event<float>(EVT_GLCANVAS_ADAPTIVE_LAYER_HEIGHT_PROFILE, m_adaptive_quality));
    ImGui::SameLine();
    static float text_align = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    text_align = std::max(text_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(text_align);
    imgui.text(_L("Quality / Speed"));
    if (ImGui::IsItemHovered()) {
        //ImGui::BeginTooltip();
        //ImGui::TextUnformatted(_L("Higher print quality versus higher print speed.").ToUTF8());
        //ImGui::EndTooltip();
    }
    ImGui::SameLine();
    static float slider_align = ImGui::GetCursorPosX();
    ImGui::PushItemWidth(sliders_width);
    m_adaptive_quality = std::clamp(m_adaptive_quality, 0.0f, 1.f);
    slider_align = std::max(slider_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(slider_align);
    imgui.bbl_slider_float_style("##adaptive_slider", &m_adaptive_quality, 0.0f, 1.f, "%.2f");
    ImGui::SameLine();
    static float input_align = ImGui::GetCursorPosX();
    ImGui::PushItemWidth(input_box_width);
    input_align = std::max(input_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(input_align);
    ImGui::BBLDragFloat("##adaptive_input", &m_adaptive_quality, 0.05f, 0.0f, 0.0f, "%.2f");

    if (imgui.button(_L_CONTEXT("Smooth", "Mesh action")))
        wxPostEvent((wxEvtHandler*)canvas.get_wxglcanvas(), HeightProfileSmoothEvent(EVT_GLCANVAS_SMOOTH_LAYER_HEIGHT_PROFILE, m_smooth_params));
    ImGui::SameLine();
    text_align = std::max(text_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(text_align);
    ImGui::AlignTextToFramePadding();
    imgui.text(_L("Radius"));
    ImGui::SameLine();
    slider_align = std::max(slider_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(slider_align);
    ImGui::PushItemWidth(sliders_width);
    int radius = (int)m_smooth_params.radius;
    int v_min = 1, v_max = 10;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(238 / 255.0f, 238 / 255.0f, 238 / 255.0f, 0.00f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(238 / 255.0f, 238 / 255.0f, 238 / 255.0f, 0.00f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.81f, 0.81f, 0.81f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImGuiWrapper::to_ImVec4(WorkspaceStyle::color(DesignSystem::ColorRole::AccentInk, wxGetApp().dark_mode())));
    if(ImGui::BBLSliderScalar("##radius_slider", ImGuiDataType_S32, &radius, &v_min, &v_max)){
        radius = std::clamp(radius, 1, 10);
        m_smooth_params.radius = (unsigned int)radius;
    }
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar();
    ImGui::SameLine();
    input_align = std::max(input_align, ImGui::GetCursorPosX());
    ImGui::SetCursorPosX(input_align);
    ImGui::PushItemWidth(input_box_width);
    ImGui::PushStyleColor(ImGuiCol_BorderActive, ImGuiWrapper::to_ImVec4(WorkspaceStyle::color(DesignSystem::ColorRole::AccentInk, wxGetApp().dark_mode())));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::BBLDragScalar("##radius_input", ImGuiDataType_S32, &radius, 1, &v_min, &v_max);
    ImGui::PopStyleColor(3);

    imgui.bbl_checkbox("##keep_min", m_smooth_params.keep_min);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    imgui.text(_L("Keep min"));

    if (!m_other_object_ids.empty()) {
        // Several objects are selected: by default they share one profile, which the prime tower requires.
        imgui.bbl_checkbox("##each_separately", m_each_separately);
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        // TRN Variable layer height tool, checkbox shown with several objects selected: give each object its own
        // layer heights instead of one profile they all share.
        imgui.text(_L("Each object separately"));
        if (m_bar_object_ids.size() > 1)
            // TRN Variable layer height tool: each selected object has a layer height bar at the right edge of the 3D view.
            // Painting over an object in the 3D view, or over its bar, edits the layer heights of that object.
            imgui.text(_L("Paint over an object or its bar to edit its layers."));
    }

    ImGui::Separator();

    const wxString shift = GUI::shortkey_shift_prefix();
    const wxString ctrl  = GUI::shortkey_ctrl_prefix();
    std::vector<std::pair<wxString, wxString>> shortcuts = {
        {_L("Left mouse button"),          _L("Add detail")},
        {_L("Right mouse button"),         _L("Remove detail")},
        {shift + _L("Left mouse button"),  _L("Reset to base")},
        {shift + _L("Right mouse button"), _L("Smoothing")},
        {ctrl + _L("Mouse wheel"),         _L("Increase/decrease edit area")},
        // TRN Variable layer height tool: the plain wheel resizes the edit area only with the cursor on a layer height bar.
        {_L("Mouse wheel"),                _L("Increase/decrease edit area on the bar")}
    };

    float y = canvas.m_main_toolbar.get_height();
    GLGizmoUtils::render_tooltip_button(&imgui, canvas, shortcuts, x, y);

    ImGui::SameLine();
    imgui.disabled_begin(m_other_object_ids.empty() && check_object_layers_fixed(*m_slicing_parameters, m_layer_height_profile));
    if (imgui.button(_L("Reset"))) {
        wxPostEvent((wxEvtHandler*) canvas.get_wxglcanvas(), SimpleEvent(EVT_GLCANVAS_RESET_LAYER_HEIGHT_PROFILE));
    }
    imgui.disabled_end();

    ImGui::SameLine();
    GLGizmoUtils::begin_right_aligned_buttons({_L("Done")});
    if (imgui.button(_L("Done"))) {
        m_enabled = false;

        GLToolbarItem* item = canvas.m_main_toolbar.get_item("layersediting");
        item->set_state(GLToolbarItem::Normal);

        canvas.set_as_dirty();
        canvas.request_extra_frame();
    }

    GLCanvas3D::LayersEditing::s_overlay_window_width = ImGui::GetWindowSize().x;
    imgui.end();
    ImGui::PopStyleVar(2);
    imgui.pop_toolbar_style();

    if (m_bar_object_ids.size() <= 1 && m_object_max_z > 0.0f) {
        // One mark for each height at which other objects end. An object as tall as the one shown ends at
        // the top of the bar and needs none, and objects that end at the same height share one.
        struct TopMark
        {
            double                                     z;
            std::vector<std::pair<std::string, size_t>> names;
        };
        std::vector<TopMark> marks;
        for (int object_id : m_other_object_ids) {
            if (object_id < 0 || object_id >= int(m_model->objects.size()))
                continue;
            const ModelObject& object = *m_model->objects[object_id];
            const double       z      = object.max_z();
            if (z > double(m_object_max_z) - EPSILON)
                continue;
            auto mark = std::find_if(marks.begin(), marks.end(), [z](const TopMark& m) { return std::abs(m.z - z) < EPSILON; });
            if (mark == marks.end())
                mark = marks.insert(marks.end(), TopMark{ z, {} });
            auto name = std::find_if(mark->names.begin(), mark->names.end(), [&object](const auto& n) { return n.first == object.name; });
            if (name == mark->names.end())
                mark->names.emplace_back(object.name, 1);
            else
                ++name->second;
        }
        // From the top down, so that a label pushed down by the one above it does not cover the next.
        std::sort(marks.begin(), marks.end(), [](const TopMark& lhs, const TopMark& rhs) { return lhs.z > rhs.z; });
        const float cnv_width    = float(cnv_size.get_width());
        const float cnv_height   = float(cnv_size.get_height());
        float       label_bottom = 0.0f;
        // The toolbar row can end next to the bar, where the labels near its top would cover its last buttons.
        ImVec2 toolbar_end(0.0f, 0.0f);
        if (canvas.m_main_toolbar.is_enabled())
            toolbar_end = ImVec2(float(canvas.get_main_toolbar_offset()) + canvas.get_top_toolbar_width(),
                                 std::max(canvas.m_main_toolbar.get_height(), canvas.m_gizmos.get_scaled_total_height()));
        for (const TopMark& mark : marks)
            label_bottom = render_object_top_mark(object_top_mark_label(mark.names), cnv_width - thickness_bar_width(canvas), cnv_width,
                cnv_height * (1.0f - float(mark.z) / m_object_max_z), label_bottom, cnv_height, toolbar_end);
    }
}

void GLCanvas3D::LayersEditing::render_overlay(GLCanvas3D& canvas)
{
    render_active_object_annotations(canvas);
    render_profile(canvas);
}

float GLCanvas3D::LayersEditing::get_cursor_z_relative(const GLCanvas3D& canvas)
{
    // Orca: Painting on the object.
    const LayersEditing& editing = canvas.m_layers_editing;
    if (editing.state == Editing && editing.editing_on_object)
        return editing.last_z / editing.m_object_max_z;

    const Vec2d mouse_pos = canvas.get_local_mouse_position();
    const Rect& rect = get_bar_rect_screen(canvas);
    float x = (float)mouse_pos.x();
    float y = (float)mouse_pos.y();
    float t = rect.get_top();
    float b = rect.get_bottom();

    return (rect.get_left() <= x && x <= rect.get_right() && t <= y && y <= b) ?
        // Inside the bar.
        (b - y - 1.0f) / (b - t - 1.0f) :
        // Outside the bar. Orca: on an object a press would paint, the height under the cursor.
        (editing.state != Editing && editing.hover_z != -1000.0f) ? editing.hover_z / editing.m_object_max_z : -1000.0f;
}

// Whether the point is on any of the bars.
bool GLCanvas3D::LayersEditing::bar_rect_contains(const GLCanvas3D& canvas, float x, float y)
{
    return bar_at(canvas, x, y) >= 0;
}

int GLCanvas3D::LayersEditing::bar_at(const GLCanvas3D& canvas, float x, float y)
{
    const Size& cnv_size = canvas.get_canvas_size();
    const float w        = (float)cnv_size.get_width();
    const float h        = (float)cnv_size.get_height();
    const float bar_w    = thickness_bar_width(canvas);
    const int   bars     = std::max(1, int(canvas.m_layers_editing.m_bar_object_ids.size()));
    if (x < w - float(bars) * bar_w || x > w || y < 0.0f || y > h)
        return -1;
    const int bar = std::min(bars - 1, int((w - x) / bar_w));
    // Above a lower bar the scene shows through, and the mouse belongs to it.
    return y < h * (1.0f - canvas.m_layers_editing.bar_fraction(size_t(bar))) ? -1 : bar;
}

// Whether a bar is being pointed at or painted, or the object it edits is pointed at in the scene.
bool GLCanvas3D::LayersEditing::bar_in_focus(const GLCanvas3D& canvas) const
{
    const Vec2d mouse_pos = canvas.get_local_mouse_position();
    return state == Editing || hover_z != -1000.0f || bar_at(canvas, float(mouse_pos.x()), float(mouse_pos.y())) >= 0;
}

size_t GLCanvas3D::LayersEditing::active_bar() const
{
    const auto it = std::find(m_bar_object_ids.begin(), m_bar_object_ids.end(), last_object_id);
    return it == m_bar_object_ids.end() ? 0 : size_t(it - m_bar_object_ids.begin());
}

// The bar of the object shown, which is the one the mouse edits.
Rect GLCanvas3D::LayersEditing::get_bar_rect_screen(const GLCanvas3D& canvas)
{
    const Size& cnv_size = canvas.get_canvas_size();
    float w = (float)cnv_size.get_width();
    float h = (float)cnv_size.get_height();
    const float  bar_w  = thickness_bar_width(canvas);
    const size_t active = canvas.m_layers_editing.active_bar();
    const float  right  = w - float(active) * bar_w;

    return { right - bar_w, h * (1.0f - canvas.m_layers_editing.bar_fraction(active)), right, h };
}

int GLCanvas3D::LayersEditing::choose_shown_object(const GLCanvas3D& canvas, const Model& model, const std::vector<int>& object_ids, int hover_object_id)
{
    // Objects past MAX_BARS still get Adaptive, Smooth and Reset, but have no bar to show or paint.
    const bool bars_notice = m_each_separately && object_ids.size() > MAX_BARS;
    if (bars_notice != m_bars_notice_shown) {
        m_bars_notice_shown = bars_notice;
        // TRN "Adaptive", "Smooth" and "Reset" are the buttons of the variable layer height tool.
        const std::string notice_text = _u8L("Variable layer height: only the three tallest selected objects have a bar. The others still take Adaptive, Smooth and Reset.");
        NotificationManager& notification_manager = *wxGetApp().plater()->get_notification_manager();
        if (bars_notice)
            notification_manager.push_plater_warning_notification(notice_text);
        else
            notification_manager.close_plater_warning_notification(notice_text);
    }

    m_bar_object_ids.clear();
    m_bar_fractions.clear();
    if (object_ids.empty())
        return -1;

    m_bar_object_ids.assign(object_ids.begin(), object_ids.begin() + (m_each_separately ? std::min(object_ids.size(), MAX_BARS) : 1));
    const double tallest = model.objects[m_bar_object_ids.front()]->max_z();
    for (int object_id : m_bar_object_ids)
        m_bar_fractions.emplace_back(tallest > 0. ? float(std::min(1., model.objects[object_id]->max_z() / tallest)) : 1.0f);
    int shown = std::find(m_bar_object_ids.begin(), m_bar_object_ids.end(), last_object_id) != m_bar_object_ids.end() ?
        last_object_id : m_bar_object_ids.front();
    // A profile being painted stays with its object, wherever the mouse wanders.
    if (state != Editing) {
        const Vec2d mouse_pos = canvas.get_local_mouse_position();
        if (const int bar = bar_at(canvas, float(mouse_pos.x()), float(mouse_pos.y())); bar >= 0)
            shown = m_bar_object_ids[bar];
        // Orca: so does pointing at an object that has a bar, where a press starts painting it.
        else if (std::find(m_bar_object_ids.begin(), m_bar_object_ids.end(), hover_object_id) != m_bar_object_ids.end())
            shown = hover_object_id;
    }
    return shown;
}

void GLCanvas3D::LayersEditing::release_unselected_textures(const Model& model, const std::vector<int>& object_ids)
{
    for (auto it = m_other_textures.begin(); it != m_other_textures.end();) {
        const size_t id       = it->first;
        const bool   selected = std::any_of(object_ids.begin(), object_ids.end(), [&model, id](int object_id) { return model.objects[object_id]->id().id == id; });
        if (selected)
            ++it;
        else {
            this->release_object_texture(it->second);
            it = m_other_textures.erase(it);
        }
    }
}

bool GLCanvas3D::LayersEditing::is_initialized() const
{
    return wxGetApp().get_shader("variable_layer_height") != nullptr;
}

std::string GLCanvas3D::LayersEditing::get_tooltip(const GLCanvas3D& canvas) const
{
    std::string ret;
    if (m_enabled && m_layer_height_profile.size() >= 4) {
        float z = get_cursor_z_relative(canvas);
        if (z != -1000.0f) {
            z *= m_object_max_z;

            float h = 0.0f;
            for (size_t i = m_layer_height_profile.size() - 2; i >= 2; i -= 2) {
                const float zi = static_cast<float>(m_layer_height_profile[i]);
                const float zi_1 = static_cast<float>(m_layer_height_profile[i - 2]);
                if (zi_1 <= z && z <= zi) {
                    float dz = zi - zi_1;
                    h = (dz != 0.0f) ? static_cast<float>(lerp(m_layer_height_profile[i - 1], m_layer_height_profile[i + 1], (z - zi_1) / dz)) :
                        static_cast<float>(m_layer_height_profile[i + 1]);
                    break;
                }
            }
            if (h > 0.0f)
                ret = wxString::Format("%.3f",h).ToStdString();
        }
    }
    return ret;
}

void GLCanvas3D::LayersEditing::render_active_object_annotations(const GLCanvas3D& canvas)
{
    if (!m_enabled)
        return;

    const Size cnv_size = canvas.get_canvas_size();
    const float cnv_width  = (float)cnv_size.get_width();
    const float cnv_height = (float)cnv_size.get_height();
    if (cnv_width == 0.0f || cnv_height == 0.0f)
        return;

    const float cnv_inv_width = 1.0f / cnv_width;
    // The width the mouse is tested against, so that every bar is drawn where it is hit.
    const float bar_w         = thickness_bar_width(canvas);

    GLShaderProgram* shader = wxGetApp().get_shader("variable_layer_height");
    if (shader == nullptr)
        return;

    shader->start_using();

    generate_layer_height_texture();

    shader->set_uniform("z_texture_row_to_normalized", 1.0f / (float)m_layers_texture.height);
    shader->set_uniform("z_cursor_band_width", band_width);
    shader->set_uniform("dimming", 0.0f);
    shader->set_uniform("view_model_matrix", Transform3d::Identity());
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    shader->set_uniform("view_normal_matrix", (Matrix3d)Matrix3d::Identity());

    // Render the color bars, one per object that has one. Each is drawn at the scale of its own object.
    const size_t active = this->active_bar();
    const size_t bars   = std::max<size_t>(1, m_bar_object_ids.size());
    this->reset_bar_models(bars);
    for (size_t bar = 0; bar < bars; ++bar) {
        const LayersTexture* texture = &m_layers_texture;
        float                max_z   = m_object_max_z;
        if (bar == active)
            this->bind_shown_texture();
        else {
            ObjectTexture& other = this->other_object(m_bar_object_ids[bar]);
            texture = &this->bind_object_texture(other);
            max_z   = float(other.max_z);
        }

        shader->set_uniform("z_to_texture_row", float(texture->cells - 1) / (float(texture->width) * max_z));
        shader->set_uniform("z_cursor", bar == active ? max_z * this->get_cursor_z_relative(canvas) : -1000.0f * max_z);
        shader->set_uniform("object_max_z", max_z);

        BarModels&               models = m_bar_models[bar];
        const std::vector<float> layout{ cnv_width, bar_w, this->bar_fraction(bar) };
        if (models.background_layout != layout) {
            models.background_layout = layout;
            models.background.reset();

            GLModel::Geometry init_data;
            init_data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3N3T2 };
            init_data.reserve_vertices(4);
            init_data.reserve_indices(6);

            // vertices
            const float l = 1.0f - 2.0f * float(bar + 1) * bar_w * cnv_inv_width;
            const float r = 1.0f - 2.0f * float(bar) * bar_w * cnv_inv_width;
            const float t = -1.0f + 2.0f * this->bar_fraction(bar);
            const float b = -1.0f;
            init_data.add_vertex(Vec3f(l, b, 0.0f), Vec3f::UnitZ(), Vec2f(0.0f, 0.0f));
            init_data.add_vertex(Vec3f(r, b, 0.0f), Vec3f::UnitZ(), Vec2f(1.0f, 0.0f));
            init_data.add_vertex(Vec3f(r, t, 0.0f), Vec3f::UnitZ(), Vec2f(1.0f, 1.0f));
            init_data.add_vertex(Vec3f(l, t, 0.0f), Vec3f::UnitZ(), Vec2f(0.0f, 1.0f));

            // indices
            init_data.add_triangle(0, 1, 2);
            init_data.add_triangle(2, 3, 0);

            models.background.init_from(std::move(init_data));
        }
        models.background.render();
    }

    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));

    shader->stop_using();
}

void GLCanvas3D::LayersEditing::render_profile(const GLCanvas3D& canvas)
{
    if (!m_enabled)
        return;

    //FIXME show some kind of legend.

    if (!m_slicing_parameters)
        return;

    const Size cnv_size = canvas.get_canvas_size();
    const float cnv_width  = (float)cnv_size.get_width();
    const float cnv_height = (float)cnv_size.get_height();
    if (cnv_width == 0.0f || cnv_height == 0.0f)
        return;

    const float bar_w          = thickness_bar_width(canvas);
    const float cnv_inv_width  = 1.0f / cnv_width;
    const float cnv_inv_height = 1.0f / cnv_height;
    const auto  to_ndc_x       = [cnv_inv_width](float x) { return 2.0f * (x * cnv_inv_width - 0.5f); };
    const auto  to_ndc_y       = [cnv_inv_height](float y) { return 2.0f * (y * cnv_inv_height - 0.5f); };

    const size_t active = this->active_bar();
    const size_t bars   = std::max<size_t>(1, m_bar_object_ids.size());
    this->reset_bar_models(bars);

    // The layer height curve of each bar, at the scale of its own object and of its own layer heights.
    // The straight lines are laid out from the canvas, the active bar, and the axis and the top of each bar.
    std::vector<float> lines_layout{ cnv_width, cnv_height, bar_w, float(active) };
    for (size_t bar = 0; bar < bars; ++bar) {
        const ObjectTexture*       other   = bar == active ? nullptr : &this->other_object(m_bar_object_ids[bar]);
        const SlicingParameters&   params  = other == nullptr ? *m_slicing_parameters : other->slicing_parameters;
        const std::vector<double>& profile = other == nullptr ? m_layer_height_profile : other->profile;
        const float                max_z   = other == nullptr ? m_object_max_z : float(other->max_z);
        // Make the vertical bar a bit wider so the layer height curve does not touch the edge of the bar region.
        const float                scale_x = bar_w / float(1.12 * params.max_layer_height);
        const float                scale_y = cnv_height * this->bar_fraction(bar) / max_z;
        const float                left    = cnv_width - float(bar + 1) * bar_w;
        lines_layout.push_back(to_ndc_x(left + float(params.layer_height) * scale_x));
        lines_layout.push_back(this->bar_fraction(bar));

        BarModels&               models = m_bar_models[bar];
        const std::vector<float> layout{ cnv_width, cnv_height, bar_w, this->bar_fraction(bar), max_z, float(params.max_layer_height) };
        if (models.profile_layout != layout || models.profile_source != profile) {
            models.profile_layout = layout;
            models.profile_source = profile;
            models.profile.reset();
            if (profile.size() >= 4) {
                GLModel::Geometry init_data;
                init_data.format = { GLModel::Geometry::EPrimitiveType::LineStrip, GLModel::Geometry::EVertexLayout::P2 };
                init_data.color = ColorRGBA::BLUE();
                init_data.reserve_vertices(profile.size() / 2);
                init_data.reserve_indices(profile.size() / 2);

                // vertices + indices
                for (unsigned int i = 0; i + 1 < (unsigned int)profile.size(); i += 2) {
                    init_data.add_vertex(Vec2f(to_ndc_x(left + float(profile[i + 1]) * scale_x), to_ndc_y(float(profile[i]) * scale_y)));
                    init_data.add_index(i / 2);
                }
                models.profile.init_from(std::move(init_data));
            }
        }
    }

    if (m_bar_lines_layout != lines_layout) {
        m_bar_lines_layout = lines_layout;

        // Straight lines: the baseline of each bar and, with several bars, the outline of each.
        GLModel::Geometry lines_data;
        lines_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P2 };
        lines_data.color  = ColorRGBA::BLACK();
        unsigned int lines_count = 0;
        const auto add_line = [&lines_data, &lines_count](const Vec2f& from, const Vec2f& to) {
            lines_data.add_vertex(from);
            lines_data.add_vertex(to);
            lines_data.add_line(2 * lines_count, 2 * lines_count + 1);
            ++lines_count;
        };
        for (size_t bar = 0; bar < bars; ++bar) {
            const float axis_x = lines_layout[4 + 2 * bar];
            const float top    = -1.0f + 2.0f * lines_layout[5 + 2 * bar];
            add_line(Vec2f(axis_x, -1.0f), Vec2f(axis_x, top));
            if (bars > 1) {
                // The outline of the bar: its left edge and its top. The next bar to the right is at least as tall.
                const float left  = to_ndc_x(cnv_width - float(bar + 1) * bar_w);
                const float right = to_ndc_x(cnv_width - float(bar) * bar_w);
                add_line(Vec2f(left, -1.0f), Vec2f(left, top));
                add_line(Vec2f(left, top), Vec2f(right, top));
            }
        }
        m_bar_lines.reset();
        m_bar_lines.init_from(std::move(lines_data));

        // With several bars, the one pointed at is framed in white.
        m_bar_frame.reset();
        if (bars > 1) {
            GLModel::Geometry frame_data;
            frame_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P2 };
            frame_data.color  = ColorRGBA::WHITE();
            // Kept a pixel inside the bar, so the frame is not drawn over by the edge between bars.
            const float l = to_ndc_x(cnv_width - float(active + 1) * bar_w + 1.0f);
            const float r = to_ndc_x(cnv_width - float(active) * bar_w - 1.0f);
            const float t = to_ndc_y(cnv_height * this->bar_fraction(active) - 1.0f);
            frame_data.add_vertex(Vec2f(l, -1.0f));
            frame_data.add_vertex(Vec2f(l, t));
            frame_data.add_vertex(Vec2f(r, t));
            frame_data.add_vertex(Vec2f(r, -1.0f));
            frame_data.add_line(0, 1);
            frame_data.add_line(1, 2);
            frame_data.add_line(2, 3);
            m_bar_frame.init_from(std::move(frame_data));
        }
    }

#if SLIC3R_OPENGL_ES
    GLShaderProgram* shader = wxGetApp().get_shader("dashed_lines");
#else
    GLShaderProgram* shader = OpenGLManager::get_gl_info().is_core_profile() ? wxGetApp().get_shader("dashed_thick_lines") : wxGetApp().get_shader("flat");
#endif // SLIC3R_OPENGL_ES
    if (shader != nullptr) {
        shader->start_using();
        shader->set_uniform("view_model_matrix", Transform3d::Identity());
        shader->set_uniform("projection_matrix", Transform3d::Identity());
#if !SLIC3R_OPENGL_ES
        if (OpenGLManager::get_gl_info().is_core_profile()) {
#endif // !SLIC3R_OPENGL_ES
            const std::array<int, 4>& viewport = wxGetApp().plater()->get_camera().get_viewport();
            shader->set_uniform("viewport_size", Vec2d(double(viewport[2]), double(viewport[3])));
            shader->set_uniform("width", 0.25f);
            shader->set_uniform("gap_size", 0.0f);
#if !SLIC3R_OPENGL_ES
        }
#endif // !SLIC3R_OPENGL_ES
        m_bar_lines.render();
        if (bars > 1 && this->bar_in_focus(canvas))
            m_bar_frame.render();
        for (size_t bar = 0; bar < bars; ++bar)
            if (m_bar_models[bar].profile.is_initialized())
                m_bar_models[bar].profile.render();
        shader->stop_using();
    }
}

void GLCanvas3D::LayersEditing::render_volumes(const GLCanvas3D& canvas, const GLVolumeCollection& volumes)
{
    assert(this->is_allowed());
    assert(this->last_object_id != -1);

    GLShaderProgram* current_shader = wxGetApp().get_current_shader();
    ScopeGuard guard([current_shader]() { if (current_shader != nullptr) current_shader->start_using(); });
    if (current_shader != nullptr)
        current_shader->stop_using();

    GLShaderProgram* shader = wxGetApp().get_shader("variable_layer_height");
    if (shader == nullptr)
        return;

    shader->start_using();

    generate_layer_height_texture();

    // Uniforms were resolved, go ahead using the layer editing shader.
    shader->set_uniform("z_texture_row_to_normalized", 1.0f / float(m_layers_texture.height));
    shader->set_uniform("z_cursor_band_width", float(this->band_width));
    // The band at the height under the mouse goes on the objects the edit will change: all of them
    // while they share a profile, or the object shown alone when each has its own.
    const float z_cursor = float(m_object_max_z) * float(this->get_cursor_z_relative(canvas));
    shader->set_uniform("projection_matrix", wxGetApp().plater()->get_camera().get_projection_matrix());

    // Orca: the other selected objects. Those on the layers of the object shown are drawn with its
    // texture, the others with their own. With a profile each, pointing at a bar tones down the
    // objects it does not edit.
    const float dimming = m_each_separately && this->bar_in_focus(canvas) ? 0.6f : 0.0f;
    for (int object_id : this->edited_object_ids())
        if (object_id != this->last_object_id) {
            ObjectTexture& other = this->other_object(object_id);
            if (this->shares_shown_layers(other)) {
                this->bind_shown_texture();
                this->render_object_volumes(volumes, *shader, object_id, m_layers_texture, m_object_max_z, z_cursor, dimming);
            } else {
                const LayersTexture& texture = this->bind_object_texture(other);
                this->render_object_volumes(volumes, *shader, object_id, texture, other.max_z,
                    this->follows_shown_object(other.slicing_parameters) ? z_cursor : -1000.0f * float(other.max_z), dimming);
            }
        }
    this->bind_shown_texture();
    this->render_object_volumes(volumes, *shader, this->last_object_id, m_layers_texture, m_object_max_z, z_cursor, 0.0f);
    // Revert back to the previous shader.
    glBindTexture(GL_TEXTURE_2D, 0);
}

void GLCanvas3D::LayersEditing::render_object_volumes(const GLVolumeCollection& volumes, GLShaderProgram& shader, int object_id, const LayersTexture& texture, double object_max_z, float z_cursor, float dimming)
{
    shader.set_uniform("z_to_texture_row", float(texture.cells - 1) / (float(texture.width) * float(object_max_z)));
    shader.set_uniform("z_cursor", z_cursor);
    shader.set_uniform("dimming", dimming);

    const Transform3d& view_matrix = wxGetApp().plater()->get_camera().get_view_matrix();
    for (GLVolume* glvolume : volumes.volumes) {
        // Render the object using the layer editing shader and texture.
        if (!glvolume->is_active || glvolume->composite_id.object_id != object_id || glvolume->is_modifier)
            continue;

        shader.set_uniform("volume_world_matrix", glvolume->world_matrix());
        shader.set_uniform("object_max_z", 0.0f);
        const Transform3d model_matrix = glvolume->world_matrix();
        shader.set_uniform("view_model_matrix", view_matrix * model_matrix);
        // Orca: the shader also tells the horizontal faces from the normals in world space, which need the inverse transpose
        // too: the world matrix itself tilts them under a non-uniform scale.
        const Matrix3d world_normal_matrix = model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
        shader.set_uniform("volume_world_normal_matrix", world_normal_matrix);
        const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) * world_normal_matrix;
        shader.set_uniform("view_normal_matrix", view_normal_matrix);

        glvolume->render();
    }
}

// Sends the texture to the GPU as texture_id and leaves it bound.
void GLCanvas3D::LayersEditing::load_texture(const LayersTexture& texture, unsigned int texture_id)
{
    // Initialize the layer height texture mapping.
    const GLsizei w = (GLsizei)texture.width;
    const GLsizei h = (GLsizei)texture.height;
    const GLsizei half_w = w / 2;
    const GLsizei half_h = h / 2;
    glsafe(::glPixelStorei(GL_UNPACK_ALIGNMENT, 1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, texture_id));
    glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0));
    glsafe(::glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA, half_w, half_h, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0));
    glsafe(::glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, texture.data.data()));
    glsafe(::glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, half_w, half_h, GL_RGBA, GL_UNSIGNED_BYTE, texture.data.data() + texture.width * texture.height * 4));
}

void GLCanvas3D::LayersEditing::bind_shown_texture()
{
    if (m_layers_texture.uploaded)
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_z_texture_id));
    else {
        load_texture(m_layers_texture, m_z_texture_id);
        m_layers_texture.uploaded = true;
    }
}

// A copy of a GLModel shares the GPU buffers that the original deletes, so the models of the bars
// are not moved when the vector grows: they are all made again when the number of bars changes.
void GLCanvas3D::LayersEditing::reset_bar_models(size_t bars)
{
    if (m_bar_models.size() != bars) {
        m_bar_models.clear();
        m_bar_models.resize(bars);
    }
}

bool GLCanvas3D::LayersEditing::is_edited_object(int object_id) const
{
    return object_id == last_object_id || std::find(m_other_object_ids.begin(), m_other_object_ids.end(), object_id) != m_other_object_ids.end();
}

// Orca: The object shown, or, while the selected objects share one profile, another of them that takes the
// profile when the stroke ends (accept_changes()). These are the objects render_volumes() draws the band on.
bool GLCanvas3D::LayersEditing::is_painted_object(int object_id)
{
    if (last_object_id < 0 || !this->is_edited_object(object_id))
        return false;
    if (object_id == last_object_id)
        return true;
    // With a profile each, follows_shown_object() is false for every other object.
    this->update_slicing_parameters();
    return this->follows_shown_object(this->other_object(object_id).slicing_parameters);
}

// Orca: whether two objects, whatever their heights, are sliced at the same layers by the same profile,
// and have their layer heights drawn in the same colours.
static bool same_layer_parameters(const SlicingParameters& lhs, const SlicingParameters& rhs)
{
    return lhs.layer_height == rhs.layer_height && lhs.min_layer_height == rhs.min_layer_height &&
        lhs.max_layer_height == rhs.max_layer_height && lhs.first_object_layer_height == rhs.first_object_layer_height &&
        lhs.first_object_layer_height_fixed() == rhs.first_object_layer_height_fixed() &&
        lhs.object_print_z_min == rhs.object_print_z_min && lhs.object_shrinkage_compensation_z == rhs.object_shrinkage_compensation_z;
}

GLCanvas3D::LayersEditing::ObjectTexture& GLCanvas3D::LayersEditing::other_object(int object_id)
{
    const ModelObject&                   model_object = *m_model->objects[object_id];
    ObjectTexture&                       object       = m_other_textures[model_object.id().id];
    const ObjectWithTimestamp::Timestamp timestamp    = model_object.layer_height_profile.timestamp();
    const double                         max_z        = model_object.max_z();
    if (object.config_version != m_config_version || object.model_profile_timestamp != timestamp || object.max_z != max_z) {
        object.config_version          = m_config_version;
        object.model_profile_timestamp = timestamp;
        object.max_z                   = max_z;
        const SlicingParameters slicing_parameters = this->slicing_parameters_of(model_object);
        std::vector<double>     profile;
        PrintObject::update_layer_height_profile(model_object, slicing_parameters, profile);
        if (profile != object.profile || !same_layer_parameters(slicing_parameters, object.slicing_parameters) ||
            slicing_parameters.object_print_z_height() != object.slicing_parameters.object_print_z_height()) {
            object.profile            = std::move(profile);
            object.slicing_parameters = slicing_parameters;
            object.texture.valid      = false;
            object.shares_version     = size_t(-1);
        }
    }
    return object;
}

const GLCanvas3D::LayersEditing::LayersTexture& GLCanvas3D::LayersEditing::bind_object_texture(ObjectTexture& object)
{
    LayersTexture& texture = object.texture;
    if (!texture.valid) {
        if (texture.data.empty()) {
            texture.width  = 1024;
            texture.height = 1024;
            texture.levels = 2;
            texture.data.assign(texture.width * texture.height * 5, 0);
        }
        texture.cells = Slic3r::generate_layer_height_texture(
            object.slicing_parameters,
            Slic3r::generate_object_layers(object.slicing_parameters, object.profile, false),
            texture.data.data(), texture.height, texture.width, true);
        texture.valid    = true;
        texture.uploaded = false;
    }
    if (object.texture_id == 0)
        object.texture_id = create_texture();
    if (texture.uploaded)
        glsafe(::glBindTexture(GL_TEXTURE_2D, object.texture_id));
    else {
        load_texture(texture, object.texture_id);
        texture.uploaded = true;
        // The GPU keeps the texture; the 5 MB here are only needed to make it again.
        std::vector<char>().swap(texture.data);
    }
    return texture;
}

bool GLCanvas3D::LayersEditing::follows_shown_object(const SlicingParameters& slicing_parameters) const
{
    // The first entries of a shared profile are those of the object shown, and
    // PrintObject::update_layer_height_profile() drops a profile whose first layer is not the object's own.
    return !m_each_separately && m_slicing_parameters != nullptr &&
        std::abs(slicing_parameters.first_object_layer_height - m_slicing_parameters->first_object_layer_height) < EPSILON &&
        slicing_parameters.first_object_layer_height_fixed() == m_slicing_parameters->first_object_layer_height_fixed() &&
        std::abs(slicing_parameters.object_print_z_min - m_slicing_parameters->object_print_z_min) < EPSILON;
}

bool GLCanvas3D::LayersEditing::shares_shown_layers(ObjectTexture& object) const
{
    if (!this->follows_shown_object(object.slicing_parameters))
        return false;
    // While a profile is painted, the others take it when the stroke ends (accept_changes()), so they show it already.
    if (state == Editing)
        return true;
    if (object.shares_version != m_layers_texture_version) {
        object.shares_version = m_layers_texture_version;
        object.shares         = m_slicing_parameters != nullptr && m_layer_height_profile.size() >= 4 && object.max_z > EPSILON &&
            same_layer_parameters(object.slicing_parameters, *m_slicing_parameters);
        if (object.shares) {
            const std::vector<double> fitted = layer_height_profile_fit_to_height(m_layer_height_profile, object.max_z);
            object.shares = fitted.size() == object.profile.size() &&
                std::equal(fitted.begin(), fitted.end(), object.profile.begin(), [](double lhs, double rhs) { return std::abs(lhs - rhs) < EPSILON; });
        }
    }
    return object.shares;
}

void GLCanvas3D::LayersEditing::release_object_texture(ObjectTexture& object)
{
    if (object.texture_id != 0) {
        glsafe(::glDeleteTextures(1, &object.texture_id));
        object.texture_id = 0;
    }
}

void GLCanvas3D::LayersEditing::adjust_layer_height_profile()
{
    this->update_slicing_parameters();
    PrintObject::update_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile);
    Slic3r::adjust_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile, this->last_z, this->strength, this->band_width, this->last_action);
    m_layers_texture.valid = false;
}

std::vector<int> GLCanvas3D::LayersEditing::edited_object_ids() const
{
    std::vector<int> object_ids{ last_object_id };
    for (int object_id : m_other_object_ids)
        if (object_id >= 0 && object_id < int(m_model->objects.size()) && object_id != last_object_id)
            object_ids.emplace_back(object_id);
    return object_ids;
}

SlicingParameters GLCanvas3D::LayersEditing::slicing_parameters_of(const ModelObject& model_object) const
{
    return PrintObject::slicing_parameters(*m_config, model_object, float(model_object.max_z()), m_shrinkage_compensation);
}

// profiles[0] is the profile of the object shown.
void GLCanvas3D::LayersEditing::set_profiles(GLCanvas3D& canvas, const std::vector<int>& object_ids, const std::vector<std::vector<double>>& profiles)
{
    for (size_t i = 0; i < object_ids.size(); ++i) {
        m_model->objects[object_ids[i]]->layer_height_profile.set(profiles[i]);
        wxGetApp().obj_list()->update_info_items(object_ids[i]);
    }
    m_layer_height_profile = profiles.front();
    m_layers_texture.valid = false;
    canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
}

void GLCanvas3D::LayersEditing::reset_layer_height_profile(GLCanvas3D & canvas)
{
    for (int object_id : this->edited_object_ids()) {
        m_model->objects[object_id]->layer_height_profile.clear();
        wxGetApp().obj_list()->update_info_items(object_id);
    }
    m_layer_height_profile.clear();
    m_layers_texture.valid = false;
    canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
}

void GLCanvas3D::LayersEditing::adaptive_layer_height_profile(GLCanvas3D & canvas, float quality_factor)
{
    this->update_slicing_parameters();
    const std::vector<int> object_ids = this->edited_object_ids();
    std::vector<std::vector<double>> profiles;
    // The objects that share one profile: all of them by default, but an object that starts its layers
    // elsewhere (a raft of its own, say) keeps its own adaptive profile, as does one too thin for a profile.
    std::vector<size_t> sharing;
    for (size_t i = 0; i < object_ids.size(); ++i) {
        const ModelObject&      model_object       = *m_model->objects[object_ids[i]];
        const SlicingParameters slicing_parameters = this->slicing_parameters_of(model_object);
        profiles.emplace_back(layer_height_profile_adaptive(slicing_parameters, model_object, quality_factor));
        if (profiles.back().size() >= 4 && (i == 0 || this->follows_shown_object(slicing_parameters)))
            sharing.emplace_back(i);
    }
    if (sharing.size() > 1 && sharing.front() == 0 && !m_each_separately) {
        // One profile for them: the finest layer height any of them asks for at each Z.
        std::vector<std::vector<double>> shared;
        for (size_t i : sharing)
            shared.emplace_back(profiles[i]);
        const std::vector<double> merged = layer_height_profile_merge_finest(shared);
        for (size_t i : sharing)
            profiles[i] = layer_height_profile_fit_to_height(merged, m_model->objects[object_ids[i]]->max_z());
    }
    this->set_profiles(canvas, object_ids, profiles);
}

void GLCanvas3D::LayersEditing::smooth_layer_height_profile(GLCanvas3D & canvas, const HeightProfileSmoothingParams & smoothing_params)
{
    this->update_slicing_parameters();
    // A frame of the open panel has loaded the profile already; without one, start from the object's
    // profile, or the one its height ranges give.
    PrintObject::update_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile);
    const std::vector<int> object_ids = this->edited_object_ids();
    // The object shown is the tallest one, so its profile covers the others when they share one.
    std::vector<std::vector<double>> profiles{ smooth_height_profile(m_layer_height_profile, *m_slicing_parameters, smoothing_params) };
    for (size_t i = 1; i < object_ids.size(); ++i) {
        const ModelObject&      model_object       = *m_model->objects[object_ids[i]];
        const SlicingParameters slicing_parameters = this->slicing_parameters_of(model_object);
        if (this->follows_shown_object(slicing_parameters))
            profiles.emplace_back(layer_height_profile_fit_to_height(profiles.front(), model_object.max_z()));
        else {
            std::vector<double> profile;
            PrintObject::update_layer_height_profile(model_object, slicing_parameters, profile);
            profiles.emplace_back(smooth_height_profile(profile, slicing_parameters, smoothing_params));
        }
    }
    this->set_profiles(canvas, object_ids, profiles);
}

void GLCanvas3D::LayersEditing::generate_layer_height_texture()
{
    this->update_slicing_parameters();
    // Always try to update the layer height profile.
    bool update = !m_layers_texture.valid;
    if (PrintObject::update_layer_height_profile(*m_model_object, *m_slicing_parameters, m_layer_height_profile)) {
        // Initialized to the default value.
        update = true;
    }
    // Update if the layer height profile was changed, or when the texture is not valid.
    if (!update && !m_layers_texture.data.empty() && m_layers_texture.cells > 0)
        // Texture is valid, don't update.
        return;

    if (m_layers_texture.data.empty()) {
        m_layers_texture.width = 1024;
        m_layers_texture.height = 1024;
        m_layers_texture.levels = 2;
        m_layers_texture.data.assign(m_layers_texture.width * m_layers_texture.height * 5, 0);
    }

    bool level_of_detail_2nd_level = true;
    m_layers_texture.cells = Slic3r::generate_layer_height_texture(
        *m_slicing_parameters,
        Slic3r::generate_object_layers(*m_slicing_parameters, m_layer_height_profile, false),
        m_layers_texture.data.data(), m_layers_texture.height, m_layers_texture.width, level_of_detail_2nd_level);
    m_layers_texture.valid = true;
    // Orca: sent to the GPU when next drawn, and the other objects check whether they still share it.
    m_layers_texture.uploaded = false;
    ++m_layers_texture_version;
}

void GLCanvas3D::LayersEditing::accept_changes(GLCanvas3D & canvas)
{
    if (last_object_id >= 0) {
        wxGetApp().plater()->take_snapshot("Variable layer height - Manual edit");
        const_cast<ModelObject*>(m_model_object)->layer_height_profile.set(m_layer_height_profile);
        // The other selected objects share the profile that was just edited, if they can.
        for (int object_id : this->edited_object_ids())
            if (object_id != last_object_id) {
                ModelObject& model_object = *m_model->objects[object_id];
                if (this->follows_shown_object(this->slicing_parameters_of(model_object))) {
                    model_object.layer_height_profile.set(layer_height_profile_fit_to_height(m_layer_height_profile, model_object.max_z()));
                    wxGetApp().obj_list()->update_info_items(object_id);
                }
            }
        canvas.post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));
        wxGetApp().obj_list()->update_info_items(last_object_id);
    }
}

void GLCanvas3D::LayersEditing::update_slicing_parameters()
{
    if (m_slicing_parameters == nullptr) {
        m_slicing_parameters = new SlicingParameters();
        *m_slicing_parameters = PrintObject::slicing_parameters(*m_config, *m_model_object, m_object_max_z, m_shrinkage_compensation);
    }

}

float GLCanvas3D::LayersEditing::thickness_bar_width(const GLCanvas3D & canvas)
{
    return
#if ENABLE_RETINA_GL
        canvas.get_canvas_size().get_scale_factor()
#else
        canvas.get_wxglcanvas()->GetContentScaleFactor()
#endif
        * THICKNESS_BAR_WIDTH;
}

const Point GLCanvas3D::Mouse::Drag::Invalid_2D_Point(INT_MAX, INT_MAX);
const Vec3d GLCanvas3D::Mouse::Drag::Invalid_3D_Point(DBL_MAX, DBL_MAX, DBL_MAX);
const int GLCanvas3D::Mouse::Drag::MoveThresholdPx = 5;

void GLCanvas3D::Labels::render(const std::vector<const ModelInstance*>& sorted_instances) const
{
    if (!m_enabled || !is_shown() || m_canvas.get_gizmos_manager().is_running())
        return;

    const Camera& camera = wxGetApp().plater()->get_camera();
    const Model* model = m_canvas.get_model();
    if (model == nullptr)
        return;

    Transform3d world_to_eye = camera.get_view_matrix();
    Transform3d world_to_screen = camera.get_projection_matrix() * world_to_eye;
    const std::array<int, 4>& viewport = camera.get_viewport();

    struct Owner
    {
        int obj_idx;
        int inst_idx;
        size_t model_instance_id;
        BoundingBoxf3 world_box;
        double eye_center_z;
        std::string title;
        std::string label;
        std::string print_order;
        bool selected;
    };

    // collect owners world bounding boxes and data from volumes
    std::vector<Owner> owners;
    const GLVolumeCollection& volumes = m_canvas.get_volumes();
    PartPlate* cur_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    for (const GLVolume* volume : volumes.volumes) {
        int obj_idx = volume->object_idx();
        if (0 <= obj_idx && obj_idx < (int)model->objects.size()) {
            int inst_idx = volume->instance_idx();
            //only show current plate's label
            if (!cur_plate->contain_instance(obj_idx, inst_idx))
                continue;
            std::vector<Owner>::iterator it = std::find_if(owners.begin(), owners.end(), [obj_idx, inst_idx](const Owner& owner) {
                return (owner.obj_idx == obj_idx) && (owner.inst_idx == inst_idx);
                });
            if (it != owners.end()) {
                it->world_box.merge(volume->transformed_bounding_box());
                it->selected &= volume->selected;
            } else {
                const ModelObject* model_object = model->objects[obj_idx];
                Owner owner;
                owner.obj_idx = obj_idx;
                owner.inst_idx = inst_idx;
                owner.model_instance_id = model_object->instances[inst_idx]->id().id;
                owner.world_box = volume->transformed_bounding_box();
                owner.title = "object" + std::to_string(obj_idx) + "_inst##" + std::to_string(inst_idx);
                owner.label = model_object->name;
                if (model_object->instances.size() > 1)
                    owner.label += " (" + std::to_string(inst_idx + 1) + ")";
                owner.selected = volume->selected;
                owners.emplace_back(owner);
            }
        }
    }

    // updates print order strings
    if (sorted_instances.size() > 0) {
        for (size_t i = 0; i < sorted_instances.size(); ++i) {
            size_t id = sorted_instances[i]->id().id;
            std::vector<Owner>::iterator it = std::find_if(owners.begin(), owners.end(), [id](const Owner& owner) {
                return owner.model_instance_id == id;
                });
            if (it != owners.end())
                //it->print_order = std::string((_(L("Sequence"))).ToUTF8()) + "#: " + std::to_string(i + 1);
                it->print_order = std::string((_(L("Sequence"))).ToUTF8()) + "#: " + std::to_string(sorted_instances[i]->arrange_order);
        }
    }

    // calculate eye bounding boxes center zs
    for (Owner& owner : owners) {
        owner.eye_center_z = (world_to_eye * owner.world_box.center())(2);
    }

    // sort owners by center eye zs and selection
    std::sort(owners.begin(), owners.end(), [](const Owner& owner1, const Owner& owner2) {
        if (!owner1.selected && owner2.selected)
            return true;
        else if (owner1.selected && !owner2.selected)
            return false;
        else
            return (owner1.eye_center_z < owner2.eye_center_z);
        });

    ImGuiWrapper& imgui = *wxGetApp().imgui();

    // render info windows
    for (const Owner& owner : owners) {
        Vec3d screen_box_center = world_to_screen * owner.world_box.center();
        float x = 0.0f;
        float y = 0.0f;
        if (camera.get_type() == Camera::EType::Perspective) {
            x = (0.5f + 0.001f * 0.5f * (float)screen_box_center(0)) * viewport[2];
            y = (0.5f - 0.001f * 0.5f * (float)screen_box_center(1)) * viewport[3];
        } else {
            x = (0.5f + 0.5f * (float)screen_box_center(0)) * viewport[2];
            y = (0.5f - 0.5f * (float)screen_box_center(1)) * viewport[3];
        }

        if (x < 0.0f || viewport[2] < x || y < 0.0f || viewport[3] < y)
            continue;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, owner.selected ? 3.0f : 1.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_Border, owner.selected ? ImVec4(0.757f, 0.404f, 0.216f, 1.0f) : ImVec4(0.75f, 0.75f, 0.75f, 1.0f));
        imgui.set_next_window_pos(x, y, ImGuiCond_Always, 0.5f, 0.5f);
        imgui.begin(owner.title, ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
        float win_w = ImGui::GetWindowWidth();
        ImGui::AlignTextToFramePadding();
        imgui.text(owner.label);

        if (!owner.print_order.empty()) {
            ImGui::Separator();
            float po_len = imgui.calc_text_size(owner.print_order).x;
            ImGui::SetCursorPosX(0.5f * (win_w - po_len));
            ImGui::AlignTextToFramePadding();
            imgui.text(owner.print_order);
        }

        // force re-render while the windows gets to its final size (it takes several frames)
        if (ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
            imgui.set_requires_extra_frame();

        imgui.end();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
    }
}

// The sums a solid adds to a marker.
static GCodeProcessorResult::ObjectMass::Sum mass_sum(const MassProperties& solid)
{
    GCodeProcessorResult::ObjectMass::Sum sum{ solid.mass, solid.volume, solid.mass * solid.center };
    sum.set_second_moments(solid.mass * (solid.spread + solid.center * solid.center.transpose()));
    return sum;
}

// The ImGui id of the window with a marker's details, whatever its title.
static constexpr const char* details_window = "###center_of_mass";

// On screen, of the plates, the objects, the supports and the bodies, each smaller than the one before, so that markers at
// one place still show.
static constexpr std::array<double, 4> marker_radii{ 9., 7., 6., 5. };

// As the canvas toolbar scales for the display's DPI.
static double marker_scale(const GLCanvas3D& canvas)
{
    double scale = canvas.get_scale();
#ifdef WIN32
    scale *= double(get_dpi_for_window(wxGetApp().GetTopWindow())) / double(DPI_DEFAULT);
#endif // WIN32
    return scale;
}

GLCanvas3D::CenterOfMass::Markers GLCanvas3D::CenterOfMass::model_markers(const GLCanvas3D& canvas)
{
    Markers markers;
    if (canvas.get_model() == nullptr)
        return markers;

    struct Instance
    {
        Transform3d                   trafo;
        std::vector<const GLVolume*> volumes;
    };
    std::map<int, std::map<int, Instance>> objects;
    const ModelObjectPtrs&                 model_objects = canvas.get_model()->objects;
    for (const GLVolume* volume : canvas.get_volumes().volumes) {
        const int obj_idx = volume->object_idx();
        const int vol_idx = volume->volume_idx();
        if (!volume->is_active || volume->is_wipe_tower || obj_idx < 0 || obj_idx >= int(model_objects.size()) || vol_idx < 0 ||
            vol_idx >= int(model_objects[obj_idx]->volumes.size()))
            continue;
        Instance& instance = objects[obj_idx][volume->instance_idx()];
        instance.trafo     = volume->get_instance_transformation().get_matrix();
        instance.volumes.emplace_back(volume);
    }

    // From the filament presets, as the plater config holds the values of the last filament edited only.
    const PresetBundle& preset_bundle = *wxGetApp().preset_bundle;
    std::vector<double> filament_densities;
    for (const std::string& name : preset_bundle.filament_presets)
        filament_densities.emplace_back(preset_bundle.filaments.find_preset(name, true)->config.opt_float("filament_density", 0));
    const auto density = [&filament_densities](const ModelVolume& volume) {
        const size_t filament = size_t(std::max(1, volume.extruder_id()));
        const double density  = filament <= filament_densities.size() ? filament_densities[filament - 1] : 0.;
        return density > 0. ? density : double(DEFAULT_FILAMENT_DENSITY);
    };

    // One per plate, of the instances on it.
    PartPlateList&                   plate_list = wxGetApp().plater()->get_partplate_list();
    std::map<int, Marker>            plates;
    std::map<size_t, MassProperties> meshes;
    std::map<size_t, Bodies>         bodies;
    for (const auto& [obj_idx, instances] : objects) {
        const ModelObject& object = *model_objects[obj_idx];
        // An assembly is sliced, so that its overlapping parts are united and its negative volumes cut away, in the
        // order of its volumes, as the later one prints where two overlap.
        std::vector<const GLVolume*> volumes = instances.begin()->second.volumes;
        std::sort(volumes.begin(), volumes.end(), [](const GLVolume* l, const GLVolume* r) { return l->volume_idx() < r->volume_idx(); });
        std::vector<MeshInPlace>    solids;
        std::vector<double>         densities;
        std::vector<MeshInPlace>    negatives;
        std::vector<Bodies::Volume> sliced;
        for (const GLVolume* volume : volumes) {
            const ModelVolume& model_volume = *object.volumes[volume->volume_idx()];
            if (!model_volume.is_model_part() && !model_volume.is_negative_volume())
                continue;
            const Transform3d trafo = volume->get_volume_transformation().get_matrix();
            if (model_volume.is_model_part()) {
                solids.emplace_back(&model_volume.mesh().its, trafo);
                densities.emplace_back(density(model_volume));
            } else
                negatives.emplace_back(&model_volume.mesh().its, trafo);
            sliced.push_back({ model_volume.id().id, model_volume.is_negative_volume(), model_volume.is_model_part() ? densities.back() : 0., trafo });
        }
        const std::vector<SolidBody>* assembly = nullptr;
        if (solids.size() > 1 || (!solids.empty() && !negatives.empty())) {
            // Coarser while a part is dragged.
            const size_t slabs  = canvas.is_dragging() ? 100 : 500;
            const auto   cached = m_bodies.find(object.id().id);
            const bool   valid  = cached != m_bodies.end() && cached->second.slabs >= slabs && cached->second.volumes == sliced;
            Bodies& entry = bodies[object.id().id];
            entry = valid ? std::move(cached->second) : Bodies{ std::move(sliced), slabs, solid_bodies(solids, densities, negatives, slabs) };
            assembly      = &entry.bodies;
        }

        for (const auto& [inst_idx, instance] : instances) {
            // The box of its parts, which the object's size shows.
            Marker object_marker;
            object_marker.assembly = assembly != nullptr;
            for (const GLVolume* volume : instance.volumes)
                if (object.volumes[volume->volume_idx()]->is_model_part())
                    object_marker.box.merge(volume->transformed_convex_hull_bounding_box());
            if (assembly != nullptr) {
                std::vector<Marker> parts;
                for (const SolidBody& body : *assembly)
                    if (body.mass > 0.) {
                        parts.push_back({ mass_sum(body.transformed(instance.trafo)), body.bounding_box(instance.trafo) });
                        object_marker.sum.add(parts.back().sum);
                    }
                if (parts.size() > 1)
                    append(markers[mkBody], std::move(parts));
            } else
                for (const GLVolume* volume : instance.volumes) {
                    // The parts the object info's volume sums.
                    const ModelVolume& model_volume = *object.volumes[volume->volume_idx()];
                    if (!model_volume.is_model_part())
                        continue;
                    const auto [it, inserted] = meshes.try_emplace(model_volume.id().id);
                    if (inserted) {
                        const auto cached = m_meshes.find(it->first);
                        it->second = cached != m_meshes.end() ? cached->second : its_mass_properties(model_volume.mesh().its);
                    }
                    MassProperties part = it->second.transformed(volume->world_matrix());
                    part.mass *= density(model_volume);
                    object_marker.sum.add(mass_sum(part));
                }
            if (object_marker.sum.mass > 0.) {
                if (const int plate = plate_list.find_instance(obj_idx, inst_idx); plate >= 0) {
                    plates[plate].sum.add(object_marker.sum);
                    plates[plate].box.merge(object_marker.box);
                }
                markers[mkObject].emplace_back(std::move(object_marker));
            }
        }
    }
    m_meshes = std::move(meshes);
    m_bodies = std::move(bodies);
    for (auto& [plate, marker] : plates)
        markers[mkPlate].emplace_back(std::move(marker));
    return markers;
}

void GLCanvas3D::CenterOfMass::render(GLCanvas3D& canvas)
{
    m_drawn = {};
    const bool preview = canvas.m_canvas_type == ECanvasType::CanvasPreview;
    // The other gizmos work on the surface the marker would cover.
    const GLGizmosManager::EType gizmo = canvas.get_gizmos_manager().get_current_type();
    if (!wxGetApp().show_center_of_mass() || canvas.m_design_canvas ||
        !(canvas.m_canvas_type == ECanvasType::CanvasView3D || (preview && canvas.m_render_preview)) ||
        (gizmo != GLGizmosManager::Undefined && gizmo != GLGizmosManager::Move && gizmo != GLGizmosManager::Rotate &&
         gizmo != GLGizmosManager::Scale && gizmo != GLGizmosManager::Flatten))
        return;
    GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (shader == nullptr)
        return;

    // Preview adds markers for what is printed up to the top layer shown, unless that is the last, which is the finished print.
    bool printing = false;
    if (preview) {
        const GCodeViewer& gcode_viewer = canvas.get_gcode_viewer();
        m_top_layer                     = gcode_viewer.get_layers_z_range()[1];
        printing                        = m_top_layer + 1 < gcode_viewer.get_layers_count();
        const auto add = [this, printing](const GCodeProcessorResult::ObjectMass& mass, MarkerKind kind) {
            if (const Sum total = mass.total(); total.mass > 0.)
                m_drawn[0][kind].push_back({ total, mass.box, mass.assembly });
            if (printing && !mass.printed_up_to_layer.empty())
                if (const Sum& sum = mass.printed_up_to_layer[std::min(m_top_layer, mass.printed_up_to_layer.size() - 1)]; sum.mass > 0.)
                    m_drawn[1][kind].push_back({ sum, mass.box, mass.assembly });
        };
        add(gcode_viewer.get_plate_mass(), mkPlate);
        for (const GCodeProcessorResult::ObjectMass& object : gcode_viewer.get_object_masses())
            add(object, mkObject);
        for (const GCodeProcessorResult::ObjectMass& body : gcode_viewer.get_body_masses())
            add(body, mkBody);
        for (const GCodeProcessorResult::ObjectMass& support : gcode_viewer.get_support_masses())
            add(support, mkSupport);
    } else
        m_drawn[0] = model_markers(canvas);
    // The section view cuts them away by their centers, as it does the toolpaths' option markers.
    if (const ClippingPlane plane = canvas._get_section_view_plane(); plane.is_active())
        for (Markers& markers : m_drawn)
            for (std::vector<Marker>& kind : markers)
                kind.erase(std::remove_if(kind.begin(), kind.end(), [&plane](const Marker& marker) { return plane.is_point_clipped(marker.center()); }),
                           kind.end());
    if (std::all_of(m_drawn.begin(), m_drawn.end(),
                    [](const Markers& markers) { return std::all_of(markers.begin(), markers.end(), [](const auto& kind) { return kind.empty(); }); }))
        return;

    if (!m_octants[0].is_initialized()) {
        // A resolution divisible by 4 puts every triangle within one octant.
        const GLModel::Geometry          sphere = smooth_sphere(32, 1.f);
        std::array<GLModel::Geometry, 2> octants;
        for (size_t i = 0; i + 2 < sphere.indices_count(); i += 3) {
            const std::array<unsigned int, 3> ids = { sphere.extract_index(i), sphere.extract_index(i + 1), sphere.extract_index(i + 2) };
            const Vec3f c = sphere.extract_position_3(ids[0]) + sphere.extract_position_3(ids[1]) + sphere.extract_position_3(ids[2]);
            GLModel::Geometry& octant = octants[c.x() * c.y() * c.z() > 0.f ? 0 : 1];
            for (const unsigned int id : ids)
                octant.add_vertex(sphere.extract_position_3(id), sphere.extract_normal_3(id));
            const auto n = (unsigned int)octant.vertices_count();
            octant.add_triangle(n - 3, n - 2, n - 1);
        }
        for (size_t i = 0; i < octants.size(); ++i)
            m_octants[i].init_from(std::move(octants[i]));
    }

    const Camera&      camera      = wxGetApp().plater()->get_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    const double       scale       = marker_scale(canvas) * camera.get_inv_zoom();

    // Seen through the object it lies in; culling keeps the sphere's far half behind its near one.
    glsafe(::glDisable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_CULL_FACE));
    shader->start_using();
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    shader->set_uniform("view_normal_matrix", (Matrix3d)view_matrix.matrix().block(0, 0, 3, 3));
    shader->set_uniform("emission_factor", 0.1f);
    const std::array<std::array<ColorRGBA, 2>, mkCount> colors = { {
        { ColorRGBA(0.1f, 0.1f, 0.1f, 1.f), ColorRGBA::WHITE() },
        { ColorRGBA(0x5A / 255.f, 0x9B / 255.f, 0xD4 / 255.f, 1.f), ColorRGBA::WHITE() },
        { ColorRGBA(0.f, 0.6f, 0.f, 1.f), ColorRGBA(0.1f, 0.1f, 0.1f, 1.f) },
        { ColorRGBA(0.7f, 0.f, 0.f, 1.f), ColorRGBA::YELLOW() },
    } };
    const auto draw = [&](const Markers& markers, float alpha) {
        for (size_t kind = 0; kind < mkCount; ++kind)
            for (const Marker& marker : markers[kind]) {
                shader->set_uniform("view_model_matrix", view_matrix * Geometry::translation_transform(marker.center()) *
                                                             Geometry::scale_transform(marker_radii[kind] * scale));
                for (size_t i = 0; i < m_octants.size(); ++i) {
                    ColorRGBA color = colors[kind][i];
                    color.a(alpha);
                    m_octants[i].set_color(color);
                    m_octants[i].render();
                }
            }
    };
    // Preview fades the finished parts' markers under those of what is printed so far.
    draw(m_drawn[0], printing ? 0.4f : 1.f);
    draw(m_drawn[1], 1.f);
    shader->stop_using();
    glsafe(::glEnable(GL_DEPTH_TEST));
}

bool GLCanvas3D::CenterOfMass::on_left_down(GLCanvas3D& canvas, const Vec2d& mouse)
{
    const bool    shown  = m_picked.has_value();
    const Camera& camera = wxGetApp().plater()->get_camera();
    const double  scale  = marker_scale(canvas) * camera.get_inv_zoom();
    m_picked.reset();
    // In the order they cover each other: what is printed so far over the finished print, smaller kinds over larger ones.
    for (size_t set = m_drawn.size(); set-- > 0 && !m_picked;)
        for (size_t kind = mkCount; kind-- > 0 && !m_picked;)
            for (size_t index = 0; index < m_drawn[set][kind].size(); ++index) {
                const Vec3d              center = m_drawn[set][kind][index].center();
                const std::vector<Vec3d> ends   = { center, center + marker_radii[kind] * scale * camera.get_dir_right() };
                const Points             screen = CameraUtils::project(camera, ends);
                if ((screen[0].cast<double>() - mouse).norm() <= (screen[1] - screen[0]).cast<double>().norm()) {
                    m_picked = Pick{ set, kind, index, m_drawn[set][kind].size() };
                    break;
                }
            }
    if (shown || m_picked)
        canvas._set_overlay_as_dirty();
    return m_picked.has_value();
}

void GLCanvas3D::CenterOfMass::render_details(GLCanvas3D& canvas)
{
    if (!m_picked)
        return;
    const Pick&                pick    = *m_picked;
    const std::vector<Marker>& markers = m_drawn[pick.set][pick.kind];
    // Gone with the markers, or with what it stood for.
    if (markers.size() != pick.count) {
        m_picked.reset();
        return;
    }
    const Marker& marker = markers[pick.index];
    const Sum&    sum    = marker.sum;
    const Vec3d   center = marker.center();
    // About the axes through the center, from how far the mass spreads along the two others.
    const Vec3d spread  = (sum.second / sum.mass - center.cwiseProduct(center)).cwiseMax(0.);
    const Vec3d inertia = sum.mass * Vec3d(spread.y() + spread.z(), spread.x() + spread.z(), spread.x() + spread.y());

    // Beside the marker.
    const Point   screen = CameraUtils::project(wxGetApp().plater()->get_camera(), center);
    ImGuiWrapper& imgui  = *wxGetApp().imgui();
    imgui.set_next_window_pos(float(screen.x() + 2. * marker_radii[pick.kind] * marker_scale(canvas)), float(screen.y()), ImGuiCond_Always, 0.f, 0.5f);
    const std::string title = pick.kind == mkPlate  ? _u8L("Plate center of mass") :
                              pick.kind == mkBody   ? _u8L("Part center of mass") :
                              pick.kind == mkSupport ? _u8L("Support center of mass") :
                              marker.assembly       ? _u8L("Assembly center of mass") :
                                                      _u8L("Object center of mass");
    bool open = true;
    imgui.begin(title + details_window, &open,
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    if (ImGui::IsWindowAppearing())
        imgui.set_requires_extra_frame();
    if (canvas.get_canvas_type() == ECanvasType::CanvasPreview)
        imgui.text(pick.set == 0 ? _u8L("Finished print") : (boost::format(_u8L("Printed up to layer %1%")) % (m_top_layer + 1)).str());
    // Masses are in mg, volumes in mm³.
    const auto xyz = [](const Vec3d& v, const char* format, const std::string& unit) {
        return (boost::format(format) % v.x() % v.y() % v.z()).str() + " " + unit;
    };
    if (ImGui::BeginTable("##center_of_mass_details", 2)) {
        const auto row = [](const std::string& label, const std::string& value) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORCA, label);
            ImGui::TableSetColumnIndex(1);
            ImGuiWrapper::text(value);
        };
        row(_u8L("Weight"), (boost::format("%.2f g") % (sum.mass / 1000.)).str());
        row(_u8L("Volume"), (boost::format(u8"%.2f cm³") % (sum.volume / 1000.)).str());
        if (marker.box.defined) {
            row(_u8L("Center in bounding box"), xyz(center - marker.box.min, "X: %.2f, Y: %.2f, Z: %.2f", _u8L("mm")));
            row(_u8L("Bounding box size"), xyz(marker.box.size(), "X: %.2f, Y: %.2f, Z: %.2f", _u8L("mm")));
        }
        row(_u8L("Moment of inertia"), xyz(inertia / 1000., "X: %.0f, Y: %.0f, Z: %.0f", u8"g·mm²"));
        ImGui::EndTable();
    }
    imgui.end();
    if (!open)
        hide_details(canvas);
}

bool GLCanvas3D::CenterOfMass::details_hovered() const
{
    const ImGuiWindow* hovered = ImGui::GetCurrentContext()->HoveredWindow;
    return m_picked && hovered != nullptr && hovered == ImGui::FindWindowByName(details_window);
}

bool GLCanvas3D::CenterOfMass::details_contain(const Vec2d& point) const
{
    const ImGuiWindow* window = ImGui::FindWindowByName(details_window);
    return m_picked && window != nullptr && window->Rect().Contains(ImVec2(float(point.x()), float(point.y())));
}

bool GLCanvas3D::CenterOfMass::details_pressed() const
{
    if (!details_hovered())
        return false;
    const ImGuiContext& g      = *ImGui::GetCurrentContext();
    const ImGuiWindow*  window = g.HoveredWindow;
    // The close button is active after a press on it, the window's move id after a press elsewhere on the window.
    if (g.ActiveIdWindow == window && g.ActiveId != window->MoveId)
        return false;
    for (int button = 0; button < IM_ARRAYSIZE(g.IO.MouseDown); ++button)
        if (g.IO.MouseDown[button] && window->Rect().Contains(g.IO.MouseClickedPos[button]))
            return true;
    return false;
}

bool GLCanvas3D::CenterOfMass::hide_details(GLCanvas3D& canvas)
{
    if (!m_picked)
        return false;
    m_picked.reset();
    canvas._set_overlay_as_dirty();
    return true;
}

void GLCanvas3D::Tooltip::set_text(const std::string& text)
{
    // If the mouse is inside an ImGUI dialog, then the tooltip is suppressed.
    m_text = m_in_imgui ? std::string() : text;
}

void GLCanvas3D::Tooltip::render(const Vec2d& mouse_position, GLCanvas3D& canvas)
{
    static ImVec2 size(0.0f, 0.0f);

    auto validate_position = [](const Vec2d& position, const GLCanvas3D& canvas, const ImVec2& wnd_size) {
        const Size cnv_size = canvas.get_canvas_size();
        const float x = std::clamp((float)position.x(), 0.0f, (float)cnv_size.get_width() - wnd_size.x);
        const float y = std::clamp((float)position.y() + 16.0f, 0.0f, (float)cnv_size.get_height() - wnd_size.y);
        return Vec2f(x, y);
    };

    if (m_text.empty()) {
        m_start_time = std::chrono::steady_clock::now();
        return;
    }

    // draw the tooltip as hidden until the delay is expired
    // use a value of alpha slightly different from 0.0f because newer imgui does not calculate properly the window size if alpha == 0.0f
    const float alpha = (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - m_start_time).count() < 500) ? 0.01f : 1.0f;

    const Vec2f position = validate_position(mouse_position, canvas, size);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    imgui.set_next_window_pos(position.x(), position.y(), ImGuiCond_Always, 0.0f, 0.0f);

    imgui.begin(wxString("canvas_tooltip"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMouseInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::TextUnformatted(m_text.c_str());

    // force re-render while the windows gets to its final size (it may take several frames) or while hidden
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    if (alpha < 1.0f || ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
        imgui.set_requires_extra_frame();
#else
    if (alpha < 1.0f || ImGui::GetWindowContentRegionWidth() + 2.0f * ImGui::GetStyle().WindowPadding.x != ImGui::CalcWindowNextAutoFitSize(ImGui::GetCurrentWindow()).x)
        canvas.request_extra_frame();
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    size = ImGui::GetWindowSize();

    imgui.end();
    ImGui::PopStyleVar(2);
}

//BBS: add height limit logic
void GLCanvas3D::SequentialPrintClearance::set_polygons(const Polygons& polygons, const std::vector<std::pair<Polygon, float>>& height_polygons)
{
    //BBS: add height limit logic
    m_height_limit.reset();
    m_perimeter.reset();
    m_fill.reset();
    if (!polygons.empty()) {
        if (m_render_fill) {
            GLModel::Geometry fill_data;
            fill_data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
            fill_data.color  = { 0.8f, 0.8f, 1.0f, 0.5f };

            // vertices + indices
            const ExPolygons polygons_union = union_ex(polygons);
            unsigned int vertices_counter = 0;
            for (const ExPolygon& poly : polygons_union) {
                const std::vector<Vec3d> triangulation = triangulate_expolygon_3d(poly);
                fill_data.reserve_vertices(fill_data.vertices_count() + triangulation.size());
                fill_data.reserve_indices(fill_data.indices_count() + triangulation.size());
                for (const Vec3d& v : triangulation) {
                    fill_data.add_vertex((Vec3f)(v.cast<float>() + 0.0125f * Vec3f::UnitZ())); // add a small positive z to avoid z-fighting
                    ++vertices_counter;
                    if (vertices_counter % 3 == 0)
                        fill_data.add_triangle(vertices_counter - 3, vertices_counter - 2, vertices_counter - 1);
                }
            }

            m_fill.init_from(std::move(fill_data));
        }

        m_perimeter.init_from(polygons, 0.025f); // add a small positive z to avoid z-fighting
    }

    //BBS: add the height limit compute logic
    if (!height_polygons.empty()) {
        GLModel::Geometry height_fill_data;
        height_fill_data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
        height_fill_data.color  = {0.8f, 0.8f, 1.0f, 0.5f};

        // vertices + indices
        unsigned int vertices_counter = 0;
        for (const auto &poly : height_polygons) {
            ExPolygon                ex_poly(poly.first);
            const std::vector<Vec3d> height_triangulation = triangulate_expolygon_3d(ex_poly);
            for (const Vec3d &v : height_triangulation) {
                Vec3f point{(float) v.x(), (float) v.y(), poly.second};
                height_fill_data.add_vertex(point);
                ++vertices_counter;
                if (vertices_counter % 3 == 0)
                    height_fill_data.add_triangle(vertices_counter - 3, vertices_counter - 2, vertices_counter - 1);
            }
        }

        m_height_limit.init_from(std::move(height_fill_data));
    }
}

void GLCanvas3D::SequentialPrintClearance::render()
{
    const ColorRGBA FILL_COLOR = { 0.7f, 0.7f, 1.0f, 0.5f };
    const ColorRGBA NO_FILL_COLOR = { 0.75f, 0.75f, 0.75f, 0.75f };

    GLShaderProgram* shader = wxGetApp().get_shader("flat");
    if (shader == nullptr)
        return;

    shader->start_using();

    const Camera& camera = wxGetApp().plater()->get_camera();
    shader->set_uniform("view_model_matrix", camera.get_view_matrix());
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_CULL_FACE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    m_perimeter.set_color(m_render_fill ? FILL_COLOR : NO_FILL_COLOR);
    m_perimeter.render();
    m_fill.render();
    //BBS: add height limit
    m_height_limit.set_color(m_render_fill ? FILL_COLOR : NO_FILL_COLOR);
    m_height_limit.render();

    glsafe(::glDisable(GL_BLEND));
    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glDisable(GL_DEPTH_TEST));

    shader->stop_using();
}

wxDEFINE_EVENT(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_OBJECT_SELECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_NAME_CHANGE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_SELECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RIGHT_CLICK, RBtnEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PLATE_RIGHT_CLICK, RBtnPlateEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_REMOVE_OBJECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ARRANGE, SimpleEvent);
//BBS: add arrange and orient event
wxDEFINE_EVENT(EVT_GLCANVAS_ARRANGE_PARTPLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ORIENT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ORIENT_PARTPLATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SELECT_CURR_PLATE_ALL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SELECT_ALL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_QUESTION_MARK, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INCREASE_INSTANCES, Event<int>);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_MOVED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_ROTATED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_INSTANCE_SCALED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_FORCE_UPDATE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, Event<bool>);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE_GEOMETRY, Vec3dsEvent<2>);
wxDEFINE_EVENT(EVT_GLCANVAS_MOUSE_DRAGGING_STARTED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE_BED_SHAPE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_TAB, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RESETGIZMOS, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UNDO, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_REDO, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SWITCH_TO_OBJECT, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_SWITCH_TO_GLOBAL, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_COLLAPSE_SIDEBAR, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RELOAD_FROM_DISK, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RENDER_TIMER, wxTimerEvent/*RenderTimerEvent*/);
wxDEFINE_EVENT(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, wxTimerEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, wxTimerEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_UPDATE, SimpleEvent);
wxDEFINE_EVENT(EVT_CUSTOMEVT_TICKSCHANGED, wxCommandEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_RESET_LAYER_HEIGHT_PROFILE, SimpleEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_ADAPTIVE_LAYER_HEIGHT_PROFILE, Event<float>);
wxDEFINE_EVENT(EVT_GLCANVAS_SMOOTH_LAYER_HEIGHT_PROFILE, HeightProfileSmoothEvent);
wxDEFINE_EVENT(EVT_GLCANVAS_PRINTABLE, SimpleEvent);


const double GLCanvas3D::DefaultCameraZoomToBoxMarginFactor = 1.25;
const double GLCanvas3D::DefaultCameraZoomToBedMarginFactor = 2.00;
const double GLCanvas3D::DefaultCameraZoomToPlateMarginFactor = 1.25;
// Main-thread only: _render_frame never runs off it, so no atomic is needed.
int GLCanvas3D::s_frames_in_progress = 0;

void GLCanvas3D::load_arrange_settings()
{
    // Each key must match what _render_arrange_menu writes, which appends a per-mode
    // postfix to the base name.
    auto load_float = [](const char *key, float &out) {
        // The menu writes these with float_to_string_decimal_point, so parse them back
        // the same way rather than with anything locale-dependent.
        std::string value = wxGetApp().app_config->get("arrange", key);
        size_t      parsed = 0;
        double      number = string_to_double_decimal_point(value, &parsed);
        if (parsed > 0)
            out = float(number);
    };
    auto load_bool = [](const char *key, bool &out) {
        std::string value = wxGetApp().app_config->get("arrange", key);
        if (!value.empty())
            out = (value == "1" || value == "true");
    };

    load_float("min_object_distance_fff",           m_arrange_settings_fff.distance);
    load_float("min_object_distance_fff_seq_print", m_arrange_settings_fff_seq_print.distance);
    load_float("min_object_distance_sla",           m_arrange_settings_sla.distance);

    load_bool("enable_rotation_fff",           m_arrange_settings_fff.enable_rotation);
    load_bool("enable_rotation_fff_seq_print", m_arrange_settings_fff_seq_print.enable_rotation);
    load_bool("enable_rotation_sla",           m_arrange_settings_sla.enable_rotation);

    // These two keys carry no postfix, so the one stored value covers both FFF modes.
    load_bool("allow_multi_materials_on_same_plate", m_arrange_settings_fff.allow_multi_materials_on_same_plate);
    load_bool("allow_multi_materials_on_same_plate", m_arrange_settings_fff_seq_print.allow_multi_materials_on_same_plate);
    load_bool("avoid_extrusion_cali_region",         m_arrange_settings_fff.avoid_extrusion_cali_region);
    load_bool("avoid_extrusion_cali_region",         m_arrange_settings_fff_seq_print.avoid_extrusion_cali_region);

    //BBS: add specific arrange settings
    m_arrange_settings_fff_seq_print.is_seq_print = true;
}

GLCanvas3D::ArrangeSettings& GLCanvas3D::get_arrange_settings()
{
    PrinterTechnology ptech = current_printer_technology();

    auto* ptr = &m_arrange_settings_fff;

    if (ptech == ptSLA) {
        ptr = &m_arrange_settings_sla;
    }
    else if (ptech == ptFFF) {
        if (wxGetApp().global_print_sequence() == PrintSequence::ByObject)
            ptr = &m_arrange_settings_fff_seq_print;
        else
            ptr = &m_arrange_settings_fff;
    }

    return *ptr;
}

void GLCanvas3D::store_arrange_settings()
{
    // The panel's keys: spacing and rotation carry the print mode's postfix, the material rule is
    // one key for every mode. Align to Y axis is not stored.
    const PrinterTechnology ptech   = current_printer_technology();
    const std::string       postfix = ptech == ptSLA ? "_sla" :
                                      wxGetApp().global_print_sequence() == PrintSequence::ByObject ? "_fff_seq_print" : "_fff";
    const ArrangeSettings&  settings = get_arrange_settings();
    AppConfig*              appcfg   = wxGetApp().app_config;
    appcfg->set("arrange", "min_object_distance" + postfix, float_to_string_decimal_point(settings.distance));
    appcfg->set("arrange", "enable_rotation" + postfix, settings.enable_rotation);
    if (ptech == ptFFF)
        appcfg->set("arrange", "allow_multi_materials_on_same_plate", settings.allow_multi_materials_on_same_plate);
}

int GLCanvas3D::GetHoverId()
{
    if (m_hover_plate_idxs.size() == 0) {
        return -1; }
    return m_hover_plate_idxs.front();

}

PrinterTechnology GLCanvas3D::current_printer_technology() const {
    return m_process->current_printer_technology();
}

GLCanvas3D::GLCanvas3D(wxGLCanvas* canvas, Bed3D &bed)
    : m_canvas(canvas)
    , m_context(nullptr)
    , m_bed(bed)
#if ENABLE_RETINA_GL
    , m_retina_helper(nullptr)
#endif
    , m_in_render(false)
    , m_main_toolbar(GLToolbar::Normal, "Main")
    , m_separator_toolbar(GLToolbar::Normal, "Separator")
    , m_assemble_view_toolbar(GLToolbar::Normal, "Assembly_View")
    , m_return_toolbar()
    , m_canvas_type(ECanvasType::CanvasView3D)
    , m_gizmos(*this)
    , m_use_clipping_planes(false)
    , m_sidebar_field("")
    , m_extra_frame_requested(false)
    , m_config(nullptr)
    , m_process(nullptr)
    , m_model(nullptr)
    , m_dirty(true)
    , m_initialized(false)
    , m_apply_zoom_to_volumes_filter(false)
    , m_picking_enabled(false)
    , m_moving_enabled(false)
    , m_dynamic_background_enabled(false)
    , m_multisample_allowed(false)
    , m_moving(false)
    , m_camera_movement(false)
    , m_cursor_type(Standard)
    , m_color_by("volume")
    , m_reload_delayed(false)
    , m_render_sla_auxiliaries(true)
    , m_labels(*this)
    , m_slope(m_volumes)
{
    if (m_canvas != nullptr) {
        m_timer.SetOwner(m_canvas);
        m_render_timer.SetOwner(m_canvas);
#if ENABLE_RETINA_GL
        m_retina_helper.reset(new RetinaHelper(canvas));
#endif // ENABLE_RETINA_GL
    }
    m_timer_set_color.Bind(wxEVT_TIMER, &GLCanvas3D::on_set_color_timer, this);
    m_fps_overlay_timer.Bind(wxEVT_TIMER, &GLCanvas3D::on_fps_overlay_timer, this);
    if (DesignSystem::live_toolbar_style().enabled()) {
        m_toolbar_style_timer.Bind(wxEVT_TIMER, &GLCanvas3D::on_toolbar_style_timer, this);
        m_toolbar_style_timer.Start(500);
    }
    load_arrange_settings();

    m_selection.set_volumes(&m_volumes.volumes);

    const wxString alt   = GUI::shortkey_alt_prefix();

    m_shortcuts_assembly_view = {
        {_L("Left mouse button"),       _L("Object selection")},
        {alt + _L("Left mouse button"), _L("Part selection")},
        {_L("1~16 number keys"),        _L("Number keys can quickly change the color of objects")},
    };
}

GLCanvas3D::~GLCanvas3D()
{
    if (m_canvas && m_canvas->HasCapture()) m_canvas->ReleaseMouse();
    m_toolbar_style_timer.Stop();
    m_toolbar_style_timer.Unbind(wxEVT_TIMER, &GLCanvas3D::on_toolbar_style_timer, this);
    if (_set_current()) {
        m_scene_cache.reset();
        m_studio_environment.reset();
        m_selection_outline.reset();
        m_frame_profiler.reset();
        if (m_fxaa_texture_id != 0) {
            glsafe(::glDeleteTextures(1, &m_fxaa_texture_id));
            m_fxaa_texture_id = 0;
        }
        if (m_fxaa_framebuffer_id != 0) {
            glsafe(::glDeleteFramebuffers(1, &m_fxaa_framebuffer_id));
            m_fxaa_framebuffer_id = 0;
        }
        if (m_ssao_color_texture_id != 0) {
            glsafe(::glDeleteTextures(1, &m_ssao_color_texture_id));
            m_ssao_color_texture_id = 0;
        }
        if (m_ssao_depth_texture_id != 0) {
            glsafe(::glDeleteTextures(1, &m_ssao_depth_texture_id));
            m_ssao_depth_texture_id = 0;
        }
        if (m_shadow_map_texture_id != 0) {
            glsafe(::glDeleteTextures(1, &m_shadow_map_texture_id));
            m_shadow_map_texture_id = 0;
        }
        if (m_shadow_map_fbo != 0) {
            glsafe(::glDeleteFramebuffers(1, &m_shadow_map_fbo));
            m_shadow_map_fbo = 0;
        }
        m_plate_shadow_mask.reset();
        m_stage_surfaces.reset();
        m_stage_title_bars.reset();
        m_stage_edit_texture.reset();
        m_stage_outlines.reset();
        m_stage_labels.clear();
        m_stage_control_marks.reset();
        m_stage_hover_mark.reset();
        m_stage_drop_mark.reset();
        m_section_view_caps.clear();
    }
    m_plate_shadow_mask_key.clear();
    if (m_section_view->owner == this)
        m_section_view->owner = nullptr;

    reset_volumes();

    m_sel_plate_toolbar.del_all_item();
    m_sel_plate_toolbar.del_stats_item();
    m_plate_switcher_items.clear();
}

void GLCanvas3D::post_event(wxEvent &&event)
{
    event.SetEventObject(m_canvas);
    wxPostEvent(m_canvas, event);
}

bool GLCanvas3D::init()
{
    if (m_initialized)
        return true;

    if (m_canvas == nullptr || m_context == nullptr)
        return false;

    // init dark mode status
    on_change_color_mode(wxGetApp().app_config->get("dark_color_mode") == "1", false);

    m_show_world_axes = wxGetApp().app_config->get("show_axes") == "true";
    
    // Controls the display of object names directly over the object
    m_labels.show(wxGetApp().app_config->get_bool("show_labels"));
    // Controls the color coding of overhang surfaces
    m_slope.globalUse(wxGetApp().app_config->get_bool("show_overhang"));

    BOOST_LOG_TRIVIAL(info) <<__FUNCTION__<< " enter";
    glsafe(::glClearColor(1.0f, 1.0f, 1.0f, 1.0f));
    glsafe(::glClearDepth(1.0f));

    glsafe(::glDepthFunc(GL_LESS));

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    if (m_multisample_allowed)
        glsafe(::glEnable(GL_MULTISAMPLE));

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": before m_layers_editing init";
    if (m_main_toolbar.is_enabled())
        m_layers_editing.init();

    BOOST_LOG_TRIVIAL(info) <<__FUNCTION__<< ": before gizmo init";
    if (m_gizmos.is_enabled() && !m_gizmos.init())
        std::cout << "Unable to initialize gizmos: please, check that all the required textures are available" << std::endl;

    BOOST_LOG_TRIVIAL(info) <<__FUNCTION__<< ": before _init_toolbars";
    if (!_init_toolbars())
        return false;

    BOOST_LOG_TRIVIAL(info) <<__FUNCTION__<< ": finish _init_toolbars";
    if (m_selection.is_enabled() && !m_selection.init())
        return false;

    BOOST_LOG_TRIVIAL(info) <<__FUNCTION__<< ": finish m_selection";

#if ENABLE_IMGUI_STYLE_EDITOR
    //BBS load render color for style editor
    GLVolume::load_render_colors();
    PartPlate::load_render_colors();
    GLGizmoBase::load_render_colors();
    GLCanvas3D::load_render_colors();
    Bed3D::load_render_colors();
#endif
    //if (!wxGetApp().is_gl_version_greater_or_equal_to(3, 0))
    //    wxGetApp().plater()->enable_wireframe(false);
    m_initialized = true;

    return true;
}

void GLCanvas3D::on_change_color_mode(bool is_dark, bool reinit) {
    m_is_dark = is_dark;
    // Bed color
    m_bed.on_change_color_mode(is_dark);
    // GcodeViewer color
    m_gcode_viewer.on_change_color_mode(is_dark);
    // ImGui Style
    wxGetApp().imgui()->on_change_color_mode(is_dark);
    // Notification
    wxGetApp().plater()->get_notification_manager()->on_change_color_mode(is_dark);
    // DailyTips Window
    wxGetApp().plater()->get_dailytips()->on_change_color_mode(is_dark);
    // Preview Slider
    IMSlider* m_layers_slider = get_gcode_viewer().get_layers_slider();
    IMSlider* m_moves_slider = get_gcode_viewer().get_moves_slider();
    m_layers_slider->on_change_color_mode(is_dark);
    m_moves_slider->on_change_color_mode(is_dark);
    // Partplate
    wxGetApp().plater()->get_partplate_list().on_change_color_mode(is_dark);
    // Plates toolbar - Reload All Stats button images
    _init_select_plate_toolbar();

    // Toolbar
    if (m_canvas_type == CanvasView3D) {
        m_gizmos.on_change_color_mode(is_dark);
        if (reinit) {
            // reset svg
            _switch_toolbars_icon_filename();
            m_gizmos.switch_gizmos_icon_filename();
            // set dirty to re-generate icon texture
            m_separator_toolbar.set_icon_dirty();
            m_main_toolbar.set_icon_dirty();
            collapse_toolbar().set_icon_dirty();
            m_assemble_view_toolbar.set_icon_dirty();
            m_gizmos.set_icon_dirty();
        }
    }
    if (m_canvas_type == CanvasAssembleView) {
        m_gizmos.on_change_color_mode(is_dark);
        if (reinit) {
            // reset svg
            m_gizmos.switch_gizmos_icon_filename();
            // set dirty to re-generate icon texture
            m_gizmos.set_icon_dirty();
        }
    }
    m_dirty = true;
}

const float GLCanvas3D::get_scale() const
{
#if ENABLE_RETINA_GL
    return m_retina_helper->get_scale_factor();
#else
    return 1.0f;
#endif
}

void GLCanvas3D::reset_volumes()
{
    if (!m_initialized)
        return;

    if (m_volumes.empty())
        return;

    _set_current();

    m_selection.clear();
    m_volumes.clear();
    m_section_view_caps.clear();
    m_dirty = true;

    _set_warning_notification(EWarning::ObjectOutside, false);
}

//BBS: get current plater's bounding box
BoundingBoxf3 GLCanvas3D::_get_current_partplate_print_volume()
{
    BoundingBoxf3 test_volume;
    if (m_process && m_config)
    {
        BoundingBoxf3 plate_bb = m_process->get_current_plate()->get_bounding_box(false);
        BoundingBoxf3 print_volume({ plate_bb.min(0), plate_bb.min(1), 0.0 }, { plate_bb.max(0), plate_bb.max(1), m_config->opt_float("printable_height") });
        // Allow the objects to protrude below the print bed
        print_volume.min(2) = -1e10;
        print_volume.min(0) -= Slic3r::BuildVolume::BedEpsilon;
        print_volume.min(1) -= Slic3r::BuildVolume::BedEpsilon;
        print_volume.max(0) += Slic3r::BuildVolume::BedEpsilon;
        print_volume.max(1) += Slic3r::BuildVolume::BedEpsilon;
        test_volume = print_volume;
    }
    else
        test_volume = BoundingBoxf3();

    return test_volume;
}

static bool construct_error_string(ObjectFilamentResults& object_result, std::string& error_string)
{
    error_string.clear();
    if (!object_result.partly_outside_objects.empty()) {
        error_string += _u8L("Following objects are laid over the boundary of plate or exceeds the height limit:\n");
        for(auto& object: object_result.partly_outside_objects)
        {
            error_string += object->name;
            error_string += "\n";
        }
        error_string += _u8L("Please solve the problem by moving it totally on or off the plate, and confirming that the height is within the build volume.\n");
        return true;
    }
    return false;
}

static std::pair<bool, bool> construct_extruder_unprintable_error(ObjectFilamentResults& object_result, std::string& left_extruder_unprintable_text, std::string& right_extruder_unprintable_text)
{
    left_extruder_unprintable_text.clear();
    right_extruder_unprintable_text.clear();
    if (object_result.filaments.empty())
        return {false,false};

    const std::vector<std::string> nozzle_name_list = { _u8L("left nozzle"), _u8L("right nozzle") };

    std::vector<ObjectFilamentInfo> left_unprintable_objects;
    std::vector<ObjectFilamentInfo> right_unprintable_objects;

    std::vector<int> conflicted_filaments = object_result.filaments;

    auto mode = object_result.mode;

    for (auto& obj_filament : object_result.object_filaments) {
        bool found_left = false;
        bool found_right = false;

        if (mode == FilamentMapMode::fmmManual) {
            for (auto& elem : obj_filament.manual_filaments) {
                int extruder_id = elem.second;
                if (extruder_id == 1) {
                    found_left = true;
                }
                if (extruder_id == 2) {
                    found_right = true;
                }
            }
        }
        else {
            if (!obj_filament.auto_filaments.empty()) {
                found_left = true;
                found_right = true;
            }
        }

        if (found_left)
            left_unprintable_objects.emplace_back(obj_filament);
        if (found_right)
            right_unprintable_objects.emplace_back(obj_filament);
    }

    Preset &preset = GUI::wxGetApp().preset_bundle->printers.get_edited_preset();
    float   left_x_min = 0, left_x_max = 0, left_y_min = 0, left_y_max = 0, left_z_min = 0, left_z_max = 0;
    float   right_x_min = 0, right_x_max = 0, right_y_min = 0, right_y_max = 0, right_z_min = 0, right_z_max = 0;
    auto printable_height_option = preset.config.option<ConfigOptionFloatsNullable>("extruder_printable_height");
    if (printable_height_option && printable_height_option->values.size() == 2) {
        left_z_max = (float) printable_height_option->values[0];
        right_z_max = (float) printable_height_option->values[1];
    }
    std::vector<Pointfs> printable_areas = preset.config.option<ConfigOptionPointsGroups>("extruder_printable_area")->values;
    if (printable_areas.size() == 2 && printable_areas[0].size() == 4) {
        left_x_min = printable_areas[0][0][0];
        left_y_min = printable_areas[0][0][1];
        left_x_max = printable_areas[0][2][0];
        left_y_max = printable_areas[0][2][1];

        right_x_min = printable_areas[1][0][0];
        right_y_min = printable_areas[1][0][1];
        right_x_max = printable_areas[1][2][0];
        right_y_max = printable_areas[1][2][1];
    }

    std::vector<std::string> tips(2);
    for (size_t idx = 0; idx < tips.size(); ++idx) {
        const auto& unprintable_objs = idx == 0 ? left_unprintable_objects : right_unprintable_objects;
        auto& output_text = idx == 0 ? left_extruder_unprintable_text : right_extruder_unprintable_text;
        if (unprintable_objs.empty())
            continue;
        std::string nozzle_name = nozzle_name_list[idx];
        std::string model_prefix;
        if ((idx == 0 && left_unprintable_objects.size() > 1) || (idx == 1 && right_unprintable_objects.size() > 1))
            model_prefix = (boost::format(_u8L("The position or size of some models exceeds the %s's printable range.")) % nozzle_name).str();
        else
            model_prefix = (boost::format(_u8L("The position or size of the model %s exceeds the %s's printable range."))
                           %unprintable_objs.front().object->name % nozzle_name).str();
        tips[idx] += model_prefix;

        tips[idx] += (boost::format(_u8L(" Please check and adjust the part's position or size to fit the printable range:\n"))).str();
        if (idx == 0)
            tips[idx] += (boost::format(_u8L("Left nozzle: X:%1%-%2%, Y:%3%-%4%, Z:%5%-%6%\n"))
                         % format_number(left_x_min) % format_number(left_x_max) % format_number(left_y_min)
                         % format_number(left_y_max) % format_number(left_z_min) % format_number(left_z_max)).str();
        else
            tips[idx] += (boost::format(_u8L("Right nozzle: X:%1%-%2%, Y:%3%-%4%, Z:%5%-%6%"))
                         %format_number(right_x_min) %format_number(right_x_max) %format_number(right_y_min)
                         %format_number(right_y_max) %format_number(right_z_min) %format_number(right_z_max)).str();
        output_text = tips[idx];
    }

    // Conflicts on extruders beyond the left/right pair (3+ tool machines) have
    // no bucket above; without a message the slice would be blocked silently.
    if (left_unprintable_objects.empty() && right_unprintable_objects.empty()) {
        left_extruder_unprintable_text = _u8L("The position or size of some models exceeds the assigned extruder's printable range. "
                                              "Please check and adjust the part's position or size to fit the printable range.");
        return { true, false };
    }

    return { !left_unprintable_objects.empty(),!right_unprintable_objects.empty() };
}

ModelInstanceEPrintVolumeState GLCanvas3D::check_volumes_outside_state(ObjectFilamentResults* object_results) const
{
    //BBS: if not initialized, return inside directly insteadof assert
    if (!m_initialized) {
        return ModelInstancePVS_Inside;
    }
    //assert(m_initialized);

    ModelInstanceEPrintVolumeState state;
    m_volumes.check_outside_state(m_bed.build_volume(), &state, object_results);

    construct_error_string(*object_results, get_object_clashed_text());
    construct_extruder_unprintable_error(*object_results, get_left_extruder_unprintable_text(), get_right_extruder_unprintable_text());
    return state;
}

static constexpr double SECTION_VIEW_START_RATIO = 0.5;

void GLCanvas3D::set_section_view_ratio(double ratio)
{
    ratio = std::clamp(ratio, 0., 1.);
    if (ratio == m_section_view->ratio)
        return;

    if (ratio == 0.)
        m_section_view->last_ratio = m_section_view->ratio;
    m_section_view->ratio = ratio;
    // Only the first cut faces the camera; later ones keep their angle until it is set again.
    if (m_section_view->normal.isZero())
        align_section_view_to_camera();
    else
        _on_section_view_changed();
}

void GLCanvas3D::toggle_section_view()
{
    const double last_ratio = m_section_view->last_ratio;
    set_section_view_ratio(is_section_view_active() ? 0. : last_ratio > 0. ? last_ratio : SECTION_VIEW_START_RATIO);
}

void GLCanvas3D::align_section_view_to_camera()
{
    m_section_view->normal = -wxGetApp().plater()->get_camera().get_dir_forward();
    _on_section_view_changed();
}

void GLCanvas3D::_on_section_view_changed()
{
    m_gizmos.update_section_view();
    // Set from the overlay, after this frame's scene was drawn.
    set_as_dirty();
    request_extra_frame();
}

void GLCanvas3D::toggle_world_axes_visibility(bool force_show)
{
    if (force_show) {
        m_show_world_axes = true;
    } else {
        m_show_world_axes = !m_show_world_axes;
    }
    wxGetApp().app_config->set_bool("show_axes", m_show_world_axes);
    set_as_dirty();
}

void GLCanvas3D::toggle_selected_volume_visibility(bool selected_visible)
{
    m_render_sla_auxiliaries = !selected_visible;
    if (selected_visible) {
        const Selection::IndicesList &idxs = m_selection.get_volume_idxs();
        if (idxs.size() > 0) {
            for (GLVolume *vol : m_volumes.volumes) {
                if (vol->composite_id.object_id >= 1000 && vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count())
                    continue; // the wipe tower
                if (vol->composite_id.volume_id >= 0) {
                    vol->is_active = false;
                }
            }
            for (unsigned int idx : idxs) {
                GLVolume *v  = const_cast<GLVolume *>(m_selection.get_volume(idx));
                v->is_active = true;
            }
        }
    } else { // show all
        for (GLVolume *vol : m_volumes.volumes) {
            if (vol->composite_id.object_id >= 1000 && vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count())
                continue; // the wipe tower
            if (vol->composite_id.volume_id >= 0) {
                vol->is_active = true;
            }
        }
    }

    // A scene reloaded while the other volumes were hidden registered their raycasters as inactive.
    if (auto *raycasters = get_raycasters_for_picking(SceneRaycaster::EType::Volume))
        for (const std::shared_ptr<SceneRaycasterItem> &item : *raycasters) {
            const int i = SceneRaycaster::decode_id(SceneRaycaster::EType::Volume, item->get_id());
            if (0 <= i && i < int(m_volumes.volumes.size()))
                item->set_active(m_volumes.volumes[i]->is_active);
        }
}

void GLCanvas3D::toggle_sla_auxiliaries_visibility(bool visible, const ModelObject *mo, int instance_idx)
{
    if (current_printer_technology() != ptSLA)
        return;

    m_render_sla_auxiliaries = visible;

    std::vector<std::shared_ptr<SceneRaycasterItem>>* raycasters = get_raycasters_for_picking(SceneRaycaster::EType::Volume);

    for (GLVolume* vol : m_volumes.volumes) {
        if (vol->composite_id.object_id >= 1000 &&
            vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count())
            continue; // the wipe tower
      if ((mo == nullptr || m_model->objects[vol->composite_id.object_id] == mo)
            && (instance_idx == -1 || vol->composite_id.instance_id == instance_idx)
            && vol->composite_id.volume_id < 0) {
            vol->is_active = visible;
            auto it = std::find_if(raycasters->begin(), raycasters->end(), [vol](std::shared_ptr<SceneRaycasterItem> item) { return item->get_raycaster() == vol->mesh_raycaster.get(); });
            if (it != raycasters->end())
                (*it)->set_active(vol->is_active);
        }
    }
}

void GLCanvas3D::toggle_model_objects_visibility(bool visible, const ModelObject* mo, int instance_idx, const ModelVolume* mv)
{
    std::vector<std::shared_ptr<SceneRaycasterItem>>* raycasters = get_raycasters_for_picking(SceneRaycaster::EType::Volume);
    for (GLVolume* vol : m_volumes.volumes) {
        // BBS: add partplate logic
        if (vol->composite_id.object_id >= 1000 &&
            vol->composite_id.object_id < 1000 + wxGetApp().plater()->get_partplate_list().get_plate_count()) { // wipe tower
            vol->is_active = (visible && mo == nullptr);
        }
        else {
            if ((mo == nullptr || m_model->objects[vol->composite_id.object_id] == mo)
            && (instance_idx == -1 || vol->composite_id.instance_id == instance_idx)
            && (mv == nullptr || m_model->objects[vol->composite_id.object_id]->volumes[vol->composite_id.volume_id] == mv)) {
                vol->is_active = visible;
                if (!vol->is_modifier)
                    vol->color.a(1.f);

                if (instance_idx == -1) {
                    vol->force_native_color = false;
                    vol->force_neutral_color = false;
                } else {
                    const GLGizmosManager& gm = get_gizmos_manager();
                    auto gizmo_type = gm.get_current_type();
                    if (  (gizmo_type == GLGizmosManager::FdmSupports
                        || gizmo_type == GLGizmosManager::Seam
                        || gizmo_type == GLGizmosManager::Cut
                        || gizmo_type == GLGizmosManager::FuzzySkin
                        || gizmo_type == GLGizmosManager::PaintedModifier)
                        && !vol->is_modifier) {
                        vol->force_neutral_color = true;
                    }
                    else if (gizmo_type == GLGizmosManager::BrimEars)
                        vol->force_neutral_color = false;
                    else if (gizmo_type == GLGizmosManager::MmSegmentation)
                        vol->is_active = false;
                    else if (gizmo_type == GLGizmosManager::TextureDisplacement) {
                        vol->force_native_color = true;
                        if (vol->is_modifier) // GLVolume::is_modifier == any non-model-part volume
                            vol->is_active = false;
                    }
                    else
                        vol->force_native_color = true;
                }
            }
        }

        auto it = std::find_if(raycasters->begin(), raycasters->end(), [vol](std::shared_ptr<SceneRaycasterItem> item) { return item->get_raycaster() == vol->mesh_raycaster.get(); });
        if (it != raycasters->end())
            (*it)->set_active(vol->is_active);
    }

    if (visible && !mo)
        toggle_sla_auxiliaries_visibility(true, mo, instance_idx);

    if (!mo && !visible && !m_model->objects.empty() && (m_model->objects.size() > 1 || m_model->objects.front()->instances.size() > 1))
        _set_warning_notification(EWarning::SomethingNotShown, true);

    if (!mo && visible)
        _set_warning_notification(EWarning::SomethingNotShown, false);
}

void GLCanvas3D::update_instance_printable_state_for_object(const size_t obj_idx)
{
    ModelObject* model_object = m_model->objects[obj_idx];
    for (int inst_idx = 0; inst_idx < (int)model_object->instances.size(); ++inst_idx) {
        ModelInstance* instance = model_object->instances[inst_idx];

        for (GLVolume* volume : m_volumes.volumes) {
            if ((volume->object_idx() == (int)obj_idx) && (volume->instance_idx() == inst_idx))
                volume->printable = instance->printable;
                if (!volume->printable) {
                    volume->render_color = GLVolume::UNPRINTABLE_COLOR;
                }
        }
    }
}

void GLCanvas3D::update_instance_printable_state_for_objects(const std::vector<size_t>& object_idxs)
{
    for (size_t obj_idx : object_idxs)
        update_instance_printable_state_for_object(obj_idx);
}

void GLCanvas3D::set_config(const DynamicPrintConfig* config)
{
    m_config = config;
    m_layers_editing.set_config(config);

    // Orca: Filament shrinkage compensation
    const Print *print = fff_print();
    if (print != nullptr)
        m_layers_editing.set_shrinkage_compensation(fff_print()->shrinkage_compensation());
}

void GLCanvas3D::set_model(Model* model)
{
    m_model = model;
    m_selection.set_model(m_model);
}

void GLCanvas3D::bed_shape_changed()
{
    refresh_camera_scene_box();
    // Restoring a plate changes the active bed, not the user's workspace view.
    if (!wxGetApp().plater()->editing().loading())
        wxGetApp().plater()->get_camera().requires_zoom_to_bed = true;
    m_dirty = true;
}

void GLCanvas3D::plates_count_changed()
{
    refresh_camera_scene_box();
    m_dirty = true;
}

Camera& GLCanvas3D::get_camera()
{
    return camera;
}

void GLCanvas3D::set_color_by(const std::string& value)
{
    m_color_by = value;
}

void GLCanvas3D::refresh_camera_scene_box()
{
    Camera& camera = wxGetApp().plater()->get_camera();
    camera.set_scene_box(scene_bounding_box());
    // Ordinary Orca projects keep their zoom-out limit.
    camera.set_min_zoom_factor(wxGetApp().plater()->get_partplate_list().independent_setups()
        ? Camera::WorkspaceMinZoomFactor : Camera::DefaultMinZoomFactor);
}

BoundingBoxf3 GLCanvas3D::volumes_bounding_box(bool current_plate_only) const
{
    BoundingBoxf3 bb;
    BoundingBoxf3 expand_part_plate_list_box;
    bool          is_limit = m_canvas_type != ECanvasType::CanvasAssembleView;
    if (is_limit) {
        if (current_plate_only) {
            expand_part_plate_list_box = _current_plate_box();
        } else {
            auto        plate_list_box = wxGetApp().plater()->get_partplate_list().get_bounding_box();
            auto        horizontal_radius = 0.5 * sqrt(std::pow(plate_list_box.min[0] - plate_list_box.max[0], 2) + std::pow(plate_list_box.min[1] - plate_list_box.max[1], 2));
            const float scale             = 2;
            expand_part_plate_list_box.merge(plate_list_box.min - scale * Vec3d(horizontal_radius, horizontal_radius, 0));
            expand_part_plate_list_box.merge(plate_list_box.max + scale * Vec3d(horizontal_radius, horizontal_radius, 0));
        }
    }
    for (const GLVolume *volume : m_volumes.volumes) {
        if (!m_apply_zoom_to_volumes_filter || ((volume != nullptr) && volume->zoom_to_volumes)) {
            const auto v_bb     = volume->transformed_bounding_box();
            // A broken transformation must not blow the box up and blank the view; 1e8 mm is 100 km.
            if (!v_bb.min.allFinite() || !v_bb.max.allFinite() || v_bb.min.cwiseAbs().maxCoeff() > 1e8 || v_bb.max.cwiseAbs().maxCoeff() > 1e8)
                continue;
            if (is_limit && !expand_part_plate_list_box.overlap(v_bb))
                continue;
            bb.merge(v_bb);
        }
    }
    return bb;
}

BoundingBoxf3 GLCanvas3D::scene_bounding_box() const
{
    BoundingBoxf3 bb = volumes_bounding_box();
    bb.merge(m_bed.extended_bounding_box());
    double h = m_bed.build_volume().printable_height();
    //FIXME why -h?
    bb.min.z() = std::min(bb.min.z(), -h);
    bb.max.z() = std::max(bb.max.z(), h);

    //BBS merge plate scene bounding box
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        PartPlateList& plate = wxGetApp().plater()->get_partplate_list();
        bb.merge(plate.get_bounding_box());
    }

    return bb;
}

BoundingBoxf3 GLCanvas3D::plate_scene_bounding_box(int plate_idx) const
{
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);

    BoundingBoxf3 bb = plate->get_bounding_box(true);
    if (m_config != nullptr) {
        double h = m_config->opt_float("printable_height");
        bb.min(2) = std::min(bb.min(2), -h);
        bb.max(2) = std::max(bb.max(2), h);
    }

    return bb;
}

// The Variable layer height panel's buttons act on the objects its last frame picked, with the profile
// that frame drew. A caller without the panel open (MCP) has had no such frame, so the selected object
// is picked here, alone and from its model profile; with the panel open this is the frame's own pick.
bool GLCanvas3D::_select_layers_editing_object()
{
    if (m_layers_editing.is_enabled())
        _update_layers_editing_objects(false);
    else {
        m_layers_editing.select_object(*m_model, -1);
        const int idx = m_selection.get_object_idx();
        m_layers_editing.select_object(*m_model, 0 <= idx && idx < int(m_model->objects.size()) ? idx : -1);
        m_layers_editing.set_other_objects({});
    }
    return m_layers_editing.last_object_id >= 0;
}

void GLCanvas3D::reset_layer_height_profile()
{
    if (!_select_layers_editing_object())
        return;
    wxGetApp().plater()->take_snapshot("Variable layer height - Reset");
    m_layers_editing.reset_layer_height_profile(*this);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

void GLCanvas3D::adaptive_layer_height_profile(float quality_factor)
{
    if (!_select_layers_editing_object())
        return;
    wxGetApp().plater()->take_snapshot("Variable layer height - Adaptive");
    m_layers_editing.adaptive_layer_height_profile(*this, quality_factor);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

void GLCanvas3D::smooth_layer_height_profile(const HeightProfileSmoothingParams& smoothing_params)
{
    if (!_select_layers_editing_object())
        return;
    wxGetApp().plater()->take_snapshot("Variable layer height - Smooth all");
    m_layers_editing.smooth_layer_height_profile(*this, smoothing_params);
    m_layers_editing.state = LayersEditing::Completed;
    m_dirty = true;
}

std::vector<int> GLCanvas3D::get_layers_editing_object_idxs() const
{
    std::vector<int> object_idxs;
    if (m_model == nullptr)
        return object_idxs;
    for (const auto& [object_idx, instance_idxs] : m_selection.get_content())
        // Orca: an object needs some height above the bed to have layers to edit.
        if (object_idx >= 0 && object_idx < int(m_model->objects.size()) && m_model->objects[object_idx]->max_z() > EPSILON)
            object_idxs.emplace_back(object_idx);
    std::stable_sort(object_idxs.begin(), object_idxs.end(), [this](int lhs, int rhs) {
        return m_model->objects[lhs]->max_z() > m_model->objects[rhs]->max_z();
    });
    return object_idxs;
}

void GLCanvas3D::enable_layers_editing(bool enable)
{
    m_layers_editing.set_enabled(enable);
    set_as_dirty();
}

void GLCanvas3D::reset_select_plate_toolbar_selection() {
    if (m_sel_plate_toolbar.m_all_plates_stats_item)
        m_sel_plate_toolbar.m_all_plates_stats_item->selected = false;
    if (wxGetApp().mainframe)
        wxGetApp().mainframe->update_slice_print_status(MainFrame::eEventSliceUpdate, true, true);
}

void GLCanvas3D::enable_select_plate_toolbar(bool enable)
{
    m_sel_plate_toolbar.set_enabled(enable);
}

void GLCanvas3D::enable_assemble_view_toolbar(bool enable)
{
    m_assemble_view_toolbar.set_enabled(enable);
}

void GLCanvas3D::enable_return_toolbar(bool enable)
{
    m_return_toolbar.set_enabled(enable);
}

void GLCanvas3D::enable_separator_toolbar(bool enable)
{
    m_separator_toolbar.set_enabled(enable);
}

void GLCanvas3D::enable_collapse_toolbar(bool enable)
{
    m_collapse_toolbar_enabled = enable;
}

void GLCanvas3D::set_collapse_toolbar(GLToolbar* toolbar, std::function<CollapseSide()> side)
{
    m_collapse_toolbar = toolbar;
    m_collapse_side    = std::move(side);
}

void GLCanvas3D::enable_plate_chrome(bool enable)
{
    m_plate_chrome_enabled = enable;
}

bool GLCanvas3D::has_mouse_capture() const {
    return m_canvas != nullptr && m_canvas->HasCapture();
}

void GLCanvas3D::zoom_to_bed()
{
    BoundingBoxf3 box = m_bed.build_volume().bounding_volume();
    box.min.z() = 0.0;
    box.max.z() = 0.0;
    _zoom_to_box(box, DefaultCameraZoomToBedMarginFactor);
}

void GLCanvas3D::zoom_to_volumes()
{
    m_apply_zoom_to_volumes_filter = true;
    _zoom_to_box(volumes_bounding_box());
    m_apply_zoom_to_volumes_filter = false;
}

void GLCanvas3D::zoom_to_selection()
{
    if (!m_selection.is_empty())
        _zoom_to_box(m_selection.get_bounding_box());
}

void GLCanvas3D::zoom_to_gcode()
{
    _zoom_to_box(m_gcode_viewer.get_paths_bounding_box(), 1.05);
}

void GLCanvas3D::zoom_to_plate(int plate_idx)
{
    BoundingBoxf3 box;
    if (plate_idx == REQUIRES_ZOOM_TO_ALL_PLATE && _hides_inactive_plates())
        plate_idx = REQUIRES_ZOOM_TO_CUR_PLATE;
    if (plate_idx == REQUIRES_ZOOM_TO_ALL_PLATE) {
        box = wxGetApp().plater()->get_partplate_list().get_bounding_box();
        box.min.z() = 0.0;
        box.max.z() = 0.0;
        _zoom_to_box(box, DefaultCameraZoomToPlateMarginFactor);
    } else {
        PartPlate* plate = nullptr;
        if (plate_idx == REQUIRES_ZOOM_TO_CUR_PLATE) {
            plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
        }else {
            assert(plate_idx >= 0 && plate_idx < wxGetApp().plater()->get_partplate_list().get_plate_count());
            plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);
        }
        box = plate->get_bounding_box(true);
        box.min.z() = 0.0;
        box.max.z() = 0.0;
        _zoom_to_box(box, DefaultCameraZoomToPlateMarginFactor);
    }
}

void GLCanvas3D::toggle_focus_mode()
{
    if (m_canvas_type != CanvasView3D || m_design_canvas || m_mouse.dragging ||
        m_gizmos.is_dragging() || m_rectangle_selection.is_dragging())
        return;

    wxGetApp().toggle_focus_mode();
    if (wxGetApp().focus_mode())
        zoom_to_plate(REQUIRES_ZOOM_TO_CUR_PLATE);
    m_dirty = true;
    request_extra_frame();
}

void GLCanvas3D::select_view(const std::string& direction)
{
    wxGetApp().plater()->get_camera().select_view(direction);
    if (m_canvas != nullptr)
        m_canvas->Refresh();
}

void GLCanvas3D::select_plate()
{
    wxGetApp().plater()->get_partplate_list().select_plate_view();
    if (m_canvas != nullptr)
        m_canvas->Refresh();
}

void GLCanvas3D::update_volumes_colors_by_extruder()
{
    if (m_config == nullptr) return;
    m_volumes.update_colors_by_extruder(m_config);
    auto& plates = wxGetApp().plater()->get_partplate_list();
    if (!plates.independent_setups()) return;
    for (GLVolume* volume : m_volumes.volumes) {
        if (!volume || volume->is_modifier || volume->is_wipe_tower || volume->volume_idx() < 0) continue;
        const int index = plates.find_instance_belongs(volume->object_idx(), volume->instance_idx());
        if (index < 0) continue;
        const auto& setup = plates.get_plate(index)->print_setup();
        const auto* colors = setup.config.option<ConfigOptionStrings>("filament_colour");
        const int slot = std::max(0, volume->extruder_id - 1);
        if (!colors || slot >= int(colors->values.size())) continue;
        ColorRGBA color;
        if (decode_color(colors->values[slot], color)) {
            color.a(volume->color.a());
            volume->color = color;
        }
    }
}

float GLCanvas3D::get_assemble_view_gizmos_left() const
{
    const float right_inset = get_assemble_view_toolbar_margin() + (is_collapse_toolbar_on_left() ? 0.f : get_collapse_toolbar_width());
    return (float)get_canvas_size().get_width() - right_inset - m_gizmos.get_scaled_total_width();
}

bool GLCanvas3D::is_collapse_toolbar_on_left() const
{
    return collapse_side() == CollapseSide::Left;
}

float GLCanvas3D::get_collapse_toolbar_width() const
{
    return collapse_side() != CollapseSide::None ? collapse_toolbar().get_width() : 0;
}

float GLCanvas3D::get_collapse_toolbar_height() const
{
    return collapse_side() != CollapseSide::None ? collapse_toolbar().get_height() : 0;
}

// The canvas corner (top-left in Preview): the 3D navigator and round buttons beside it, in
// units of the toolbar scale. Shared by _render_3d_navigator, _render_canvas_toolbar and
// get_canvas_toolbar_right, so an overlay kept clear of the corner follows its layout.
static constexpr float NAVIGATOR_SIZE         = 128.f;
static constexpr float CANVAS_TOOLBAR_MARGIN  = 10.f;   // off the canvas edge, when there is no navigator
static constexpr float CANVAS_TOOLBAR_PADDING = 2.f;
static constexpr float CANVAS_TOOLBAR_BUTTON  = 36.f;
static constexpr float CANVAS_TOOLBAR_SPACING = 6.f;

// What the corner takes at the left edge of the canvas: the 3D navigator, or else the canvas toolbar.
static float canvas_corner_height()
{
    if (wxGetApp().show_3d_navigator())
        return NAVIGATOR_SIZE;
    const int buttons = wxGetApp().show_canvas_zoom_button() ? 3 : 2;
    return CANVAS_TOOLBAR_MARGIN + 2.f * CANVAS_TOOLBAR_PADDING + buttons * CANVAS_TOOLBAR_BUTTON + (buttons - 1) * CANVAS_TOOLBAR_SPACING;
}

float GLCanvas3D::get_canvas_toolbar_right() const
{
    // The toolbar scale, which on Windows follows the monitor's DPI where the ImGui style does not.
    float sc = get_scale();
#ifdef WIN32
    sc *= (float) get_dpi_for_window(wxGetApp().GetTopWindow()) / (float) DPI_DEFAULT;
#endif // WIN32
    const float left = wxGetApp().show_3d_navigator() ? NAVIGATOR_SIZE : CANVAS_TOOLBAR_MARGIN;
    return (left + 2.f * CANVAS_TOOLBAR_PADDING + CANVAS_TOOLBAR_BUTTON) * sc;
}

GLToolbar& GLCanvas3D::collapse_toolbar() const
{
    return m_collapse_toolbar != nullptr ? *m_collapse_toolbar : wxGetApp().plater()->get_collapse_toolbar();
}

CollapseSide GLCanvas3D::collapse_side() const
{
    if (m_collapse_side)
        return m_collapse_side();
    switch (wxGetApp().plater()->get_sidebar_docking_state()) {
    case Sidebar::Left: return CollapseSide::Left;
    case Sidebar::Right: return CollapseSide::Right;
    default: return CollapseSide::None;
    }
}

bool GLCanvas3D::make_current_for_postinit() {
    return _set_current();
}

// Redraws the scene and presents it.
void GLCanvas3D::render(bool only_init)
{
    m_presented_signature.reset();
    _render_frame(true, only_init);
}

bool GLCanvas3D::render_and_capture(wxImage& out, std::string& err)
{
    if (m_in_render) {
        err = "The 3D view is in the middle of drawing a frame (a dialog was opened from it); capture the window instead";
        return false;
    }
    if (m_canvas == nullptr || !_is_shown_on_screen()) {
        err = "The 3D view is not shown; switch to its tab first";
        return false;
    }
    // A change that takes more than one frame to show, such as an ImGui window sizing itself to new
    // content, asks for extra frames, which the idle loop draws next. A capture is often the first frame
    // after the change, so it first draws those frames as the idle loop does, redrawing the scene only
    // when something asked for it: a few at most, since a fading tooltip keeps asking.
    ImGuiWrapper& imgui = *wxGetApp().imgui();
    for (int i = 0; i < 3 && (m_extra_frame_requested || imgui.requires_extra_frame()); ++i) {
        const bool scene_dirty = m_dirty || m_extra_frame_requested;
        m_dirty = m_extra_frame_requested = false;
        imgui.reset_requires_extra_frame();
        _refresh_if_shown_on_screen(scene_dirty);
    }
    out = wxImage();
    m_frame_capture = &out;
    Slic3r::ScopeGuard reset([this]() { m_frame_capture = nullptr; });
    render();
    if (!out.IsOk()) {
        err = "The 3D view did not draw a frame";
        return false;
    }
    return true;
}

void GLCanvas3D::_render_frame(bool scene_dirty, bool only_init)
{
    if (m_in_render) {
        // if called recursively, return
        m_dirty = true;
        return;
    }

    m_in_render = true;
    ++s_frames_in_progress;
    Slic3r::ScopeGuard in_render_guard([this]() { m_in_render = false; --s_frames_in_progress; });
    (void)in_render_guard;

    if (m_canvas == nullptr)
        return;

    //BBS: add enable_render
    if (!m_enable_render)
        return;

    // ensures this canvas is current and initialized
    if (!_is_shown_on_screen())
        return;
    if (!_set_current()) {
        wxGetApp().get_opengl_manager().report_make_current_failure(*m_canvas, m_context);
        return;
    }
    if (!wxGetApp().init_opengl())
        return;

    if (!is_initialized() && !init())
        return;

    // If a scene reload was postponed while the canvas was hidden, consume it on first visible render.
    if (m_reload_delayed) {
        reload_scene(true);
        if (m_reload_delayed)
            return;
    }

    if (m_canvas_type == ECanvasType::CanvasView3D  && m_gizmos.get_current_type() == GLGizmosManager::Undefined) {
        enable_return_toolbar(false);
    }
    if (!m_main_toolbar.is_enabled())
        m_gcode_viewer.init(wxGetApp().get_mode(), wxGetApp().preset_bundle);

    if (! m_bed.build_volume().valid()) {
        // this happens at startup when no data is still saved under <>\AppData\Roaming\Slic3rPE
        post_event(SimpleEvent(EVT_GLCANVAS_UPDATE_BED_SHAPE));
        return;
    }

    if (only_init)
        return;

    const auto frame_start = std::chrono::steady_clock::now();

#if ENABLE_ENVIRONMENT_MAP
    if (wxGetApp().is_editor())
        wxGetApp().plater()->init_environment_texture();
#endif // ENABLE_ENVIRONMENT_MAP

    const Size& cnv_size = get_canvas_size();
    // Probably due to different order of events on Linux/GTK2, when one switched from 3D scene
    // to preview, this was called before canvas had its final size. It reported zero width
    // and the viewport was set incorrectly, leading to tripping glAsserts further down
    // the road (in apply_projection). That's why the minimum size is forced to 10.
    Camera& camera = wxGetApp().plater()->get_camera();
    camera.set_viewport(0, 0, std::max(10u, (unsigned int)cnv_size.get_width()), std::max(10u, (unsigned int)cnv_size.get_height()));
    camera.apply_viewport();

    if (camera.requires_zoom_to_bed) {
        zoom_to_bed();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_bed = false;
    }

    if (camera.requires_zoom_to_plate > REQUIRES_ZOOM_TO_PLATE_IDLE) {
        zoom_to_plate(camera.requires_zoom_to_plate);
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_plate = REQUIRES_ZOOM_TO_PLATE_IDLE;
    }

    if (camera.requires_zoom_to_volumes) {
        zoom_to_volumes();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());
        camera.requires_zoom_to_volumes = false;
    }

    const bool workspace_plane = m_canvas_type == CanvasView3D && !m_design_canvas;
    // The workspace is larger than the printable beds. Give its surface room
    // in the depth range without including it in camera fitting or navigation.
    const bool fixed_perspective_zoom = wxGetApp().app_config->get_bool("fixed_perspective_zoom") &&
        camera.get_type() == Camera::EType::Perspective;
    auto apply_projection = [&] {
        camera.apply_projection(_max_bounding_box(true, true, true), workspace_plane && !fixed_perspective_zoom ? 100.0 : -1.0,
            workspace_plane ? camera.get_distance() + 50000.0 : -1.0, fixed_perspective_zoom);

        if (m_canvas_type == CanvasPreview && m_render_preview &&
            (m_gcode_viewer.has_data() || is_select_plate_toolbar_enabled())) {
            const float scale = get_scale();
            const auto layout = preview_layout(float(cnv_size.get_width()), float(cnv_size.get_height()), scale,
                is_select_plate_toolbar_enabled(), m_gcode_viewer.get_gcode_height(cnv_size.get_height()));
            const bool sliced = m_gcode_viewer.has_data();
            camera.apply_screen_insets(layout.center_left + 8.f * scale,
                layout.inspector_width + (sliced ? IMSlider::vertical_slider_window_width() : 8.f) * scale,
                layout.drawer_height + (sliced ? 60.f : 8.f) * scale);
        }
    };
    apply_projection();

    if (m_canvas_type == CanvasPreview && m_render_preview && m_check_preview_camera && m_gcode_viewer.has_data()) {
        m_check_preview_camera = false;
        // Prepare may be aimed at another plate. Recover a completely offscreen
        // slice once it loads, while preserving any framing that still shows it.
        const BoundingBoxf3& paths = m_gcode_viewer.get_paths_bounding_box();
        if (paths.defined && !camera.is_box_visible(paths)) {
            zoom_to_bed();
            apply_projection();
        }
    }

    if (m_section_view->follow_camera && is_section_view_active() && m_section_view->normal != -camera.get_dir_forward()) {
        align_section_view_to_camera();
        scene_dirty = true;
    }

    // Automation records ImGui items per canvas (ImGuiWrapper::set_item_recording).
    wxGetApp().imgui()->set_frame_owner(this);
    const ImGuiID active_id = ImGui::GetActiveID();
    wxGetApp().imgui()->new_frame();

    if (_update_inactive_plates_visibility())
        scene_dirty = true;

    // Only the Preview showing G-code draws the sliders and toolpaths.
    const bool render_gcode = m_canvas_type == ECanvasType::CanvasPreview && m_render_preview;
    // Slider moves made since the last frame reach the toolpaths before they are drawn, so a frame drawn
    // right after a move, such as a screenshot, shows it.
    if (render_gcode && apply_gcode_sliders())
        scene_dirty = true;

    // Orca: found again by the regular picking pass, which is not run while dragging.
    m_layers_editing.hover_z = -1000.0f;
    if (m_picking_enabled && !m_benchmarking) {
        if (m_rectangle_selection.is_dragging())
            // picking pass using rectangle selection
            _rectangular_selection_picking_pass();
        //BBS: enable picking when no volumes for partplate logic
        //else if (!m_volumes.empty())
        else {
            // regular picking pass
            _picking_pass();

#if ENABLE_RAYCAST_PICKING_DEBUG
            ImGuiWrapper& imgui = *wxGetApp().imgui();
            imgui.begin(std::string("Hit result"), ImGuiWindowFlags_AlwaysAutoResize);
            imgui.text("Picking disabled");
            imgui.end();
#endif // ENABLE_RAYCAST_PICKING_DEBUG
        }
    }

    const bool overlay_tick = m_fps_overlay_tick;
    m_fps_overlay_tick = false;

    // Whether the preview draws its reduced set is decided before the cached scene is consulted,
    // since switching changes what the scene pass draws.
    m_preview_interacting = false;
    if (m_canvas_type == ECanvasType::CanvasPreview && m_render_preview && m_gcode_viewer.has_data() && _update_preview_interaction())
        scene_dirty = true;

    // An overlay-only frame reuses the last scene pass. The overlay is rebuilt either way, and drawn
    // below once it is known whether the frame differs from the one on screen.
    const bool reuse_scene = !scene_dirty && _can_reuse_cached_scene(camera);
    // Only frames that redraw the scene are profiled.
    if (!reuse_scene && (_is_render_timings_enabled() || m_frame_profiler.is_averaging()))
        m_frame_profiler.begin_frame();
    Slic3r::ScopeGuard profiler_guard([this]() { m_frame_profiler.end_frame(); });
    if (!reuse_scene) {
        _render_scene(camera, cnv_size);
        _capture_scene_cache(camera, scene_dirty);
        m_frame_profiler.mark("cache");
        if (!overlay_tick)
            m_render_stats.increment_scene_fps_counter();
    }

    if (render_gcode) {
        // BBS: GUI refactor: add canvas size as parameters
        _render_gcode_overlay(cnv_size.get_width(), cnv_size.get_height());
        m_frame_profiler.mark("legend");
    }

    // draw overlays
    _render_overlays();
    m_frame_profiler.mark("ui");

    const int current_fps = m_render_stats.get_fps_and_reset_if_needed();
    if (_is_fps_overlay_enabled() || _is_render_timings_enabled())
        _render_fps_overlay(current_fps);
    if (_is_fps_overlay_enabled()) {
        // The timer requests an overlay-only frame a second from now. A frame it requested
        // re-arms it only while a count is above zero.
        if (!overlay_tick || current_fps > 0 || m_render_stats.get_scene_fps() > 0)
            m_fps_overlay_timer.StartOnce(1000);
    }

    if (wxGetApp().plater()->is_render_statistic_dialog_visible()) {
        ImGui::ShowMetricsWindow();

        ImGuiWrapper& imgui = *wxGetApp().imgui();
        imgui.begin(std::string("Render statistics"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse);
        imgui.text("FPS (SwapBuffers() calls per second):");
        ImGui::SameLine();
        imgui.text(std::to_string(current_fps));
        ImGui::Separator();
        imgui.text("Compressed textures:");
        ImGui::SameLine();
        imgui.text(OpenGLManager::are_compressed_textures_supported() ? "supported" : "not supported");
        imgui.text("Max texture size:");
        ImGui::SameLine();
        imgui.text(std::to_string(OpenGLManager::get_gl_info().get_max_tex_size()));
        imgui.end();
    }

#if ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW
    if (wxGetApp().is_editor() && wxGetApp().plater()->is_view3D_shown())
        wxGetApp().plater()->render_project_state_debug_window();
#endif // ENABLE_PROJECT_DIRTY_STATE_DEBUG_WINDOW

#if ENABLE_CAMERA_STATISTICS
    camera.debug_render();
#endif // ENABLE_CAMERA_STATISTICS

#if ENABLE_IMGUI_STYLE_EDITOR
    if (wxGetApp().get_mode() == ConfigOptionMode::comDevelop)
        _render_style_editor();
#endif


    std::string tooltip;

	// Negative coordinate means out of the window, likely because the window was deactivated.
	// In that case the tooltip should be hidden.
    if ((m_mouse.position.x() >= 0. && m_mouse.position.y() >= 0.) || has_mouse_capture()) { // ORCA continue to capture mouse pos mid drag
        if (tooltip.empty())
            tooltip = m_layers_editing.get_tooltip(*this);

	    if (tooltip.empty())
	        tooltip = m_gizmos.get_tooltip();

	    if (tooltip.empty())
	        tooltip = m_main_toolbar.get_tooltip();

        //BBS: GUI refactor: GLToolbar
        if (tooltip.empty())
            tooltip = m_assemble_view_toolbar.get_tooltip();

	    if (tooltip.empty())
            tooltip = collapse_toolbar().get_tooltip();

        // BBS
#if 0
	    if (tooltip.empty())
            tooltip = wxGetApp().plater()->get_view_toolbar().get_tooltip();
#endif
    }

    // Suppress the regular object-name/toolbar tooltip while hovering an IMEX
    // ghost; the swatch overlay below stands in for it.
    if (m_hover_ghost_head >= 0)
        tooltip.clear();

    if (m_workspace_gesture.kind() == WorkspaceGesture::Kind::Plates && m_mouse.dragging) {
        const auto& stages = wxGetApp().plater()->get_partplate_list().stages();
        const auto target = std::find_if(stages.begin(), stages.end(),
            [&](const WorkspaceStage& stage) { return stage.id == m_plate_drop_stage; });
        const bool group = m_workspace_gesture.plates().size() > 1;
        tooltip = target != stages.end()
            ? (boost::format(group ? _u8L("Release to move selected plates to %1%") : _u8L("Release to move this plate to %1%")) % target->name).str()
            : (group ? _u8L("Release to leave selected plates outside the stages") : _u8L("Release to leave this plate outside the stages"));
    }

    set_tooltip(tooltip);

    if (m_tooltip_enabled)
        m_tooltip.render(m_mouse.position, *this);

    // IMEX ghost hover overlay: layered on top of the normal tooltip pass.
    _render_imex_ghost_tooltip();

    wxGetApp().plater()->get_mouse3d_controller().render_settings_dialog(*this);

    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        float right_margin = SLIDER_DEFAULT_RIGHT_MARGIN;
        float bottom_margin = SLIDER_DEFAULT_BOTTOM_MARGIN;
        if (m_canvas_type == ECanvasType::CanvasPreview && m_gcode_viewer.has_data()) { // ORCA only shift position of notifiations when sliders / gcode_viewer exist
            float scale_factor = get_scale();
#ifdef WIN32
            int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
            scale_factor *= (float) dpi / (float) DPI_DEFAULT;
#endif // WIN32
            right_margin = SLIDER_RIGHT_MARGIN * scale_factor * GCODE_VIEWER_SLIDER_SCALE;
            bottom_margin = SLIDER_BOTTOM_MARGIN * scale_factor * GCODE_VIEWER_SLIDER_SCALE;
        }
        wxGetApp().plater()->get_notification_manager()->render_notifications(*this, get_overlay_window_width(), bottom_margin, right_margin);
        wxGetApp().plater()->get_dailytips()->render();
    }
    m_frame_profiler.mark("notifications");

    ImDrawData* draw_data = wxGetApp().imgui()->end_frame();
    m_overlay_dirty |= active_id != ImGui::GetActiveID();

    std::optional<size_t> signature;
    // A changed scene must be presented regardless of its overlay. Hashing all
    // overlay vertices on every orbit/zoom frame cannot skip that frame; start
    // comparing on the next overlay-only frame instead.
    if (reuse_scene && _is_frame_skipping_enabled())
        signature = _overlay_signature(draw_data);
    m_frame_profiler.mark("imgui end");

    if (reuse_scene) {
        // A reused scene under an unchanged overlay is the frame already on screen.
        if (signature.has_value() && signature == m_presented_signature)
            return;
        m_scene_cache.render(m_background);
    }

    _render_overlay_toolbars();
    m_frame_profiler.mark("toolbars");

    wxGetApp().imgui()->render(draw_data);
    m_frame_profiler.mark("imgui draw");

    if (m_frame_capture != nullptr) {
        const Size size = get_canvas_size();
        const int  w = size.get_width(), h = size.get_height();
        if (w > 0 && h > 0) {
            std::vector<unsigned char> pixels(size_t(w) * size_t(h) * 4);
            glsafe(::glPixelStorei(GL_PACK_ALIGNMENT, 1));
            glsafe(::glReadBuffer(GL_BACK));
            glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data()));
            m_frame_capture->Create(w, h, false);
            unsigned char* rgb = m_frame_capture->GetData();
            // OpenGL rows run bottom-up.
            for (int y = 0; y < h; ++y) {
                const unsigned char* src = pixels.data() + size_t(h - 1 - y) * size_t(w) * 4;
                for (int x = 0; x < w; ++x, src += 4, rgb += 3) {
                    rgb[0] = src[0];
                    rgb[1] = src[1];
                    rgb[2] = src[2];
                }
            }
        }
    }

    // On Wayland, eglSwapBuffers blocks when the canvas is hidden or
    // occluded. Skip the swap to avoid stalling the render loop.
    // Code run from inside this frame - a modal dialog a gizmo opened from its ImGui panel, a
    // synchronous paint of another canvas - may have made a different surface current. Bind this one
    // again before presenting, so the swap is not issued against a window the context no longer
    // belongs to: on Mesa/X11 that is a fatal BadMatch, not the no-op it is on other platforms. Draws
    // already issued before this point cannot be redirected - only this swap is protected.
    if (m_canvas->IsShownOnScreen() && _set_current()) {
        m_canvas->SwapBuffers();
        ++m_presented_frames;
        m_frame_profiler.mark("swap");
        if (!overlay_tick)
            m_render_stats.increment_fps_counter();
        m_presented_signature = signature;
        // A slider drag rebuilds the visible range on the CPU, which a cheaper drag mode does not speed up.
        if (m_preview_interacting && !reuse_scene && !overlay_tick && !m_benchmarking && !m_gcode_viewer.is_slider_dragging())
            _track_preview_frame_time(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame_start).count());
    }
    else {
        if (m_canvas->IsShownOnScreen()) {
            // Logged once: if the rebind fails it does so every frame, and a warning per frame would
            // bury everything else.
            static bool rebind_failure_logged = false;
            if (!rebind_failure_logged) {
                rebind_failure_logged = true;
                BOOST_LOG_TRIVIAL(warning) << "GLCanvas3D: could not rebind the GL context to this canvas before "
                                              "SwapBuffers(); the frame is not presented";
            }
        }
        m_presented_signature.reset();
    }
}

// Everything drawn into the 3D scene, from the clear to the post processing passes, ending in the
// capture an overlay-only frame reuses.
void GLCanvas3D::_render_scene(const Camera& camera, const Size& cnv_size)
{
    // Recorded by PartPlate::render_icons() below, when it runs.
    wxGetApp().plater()->get_partplate_list().clear_hover_tooltip();
    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT));
    m_outlined_volumes.clear();
    // Invalidate the shadow map each frame; the View3D and Preview paths below rebuild it. This
    // keeps the Assemble canvas from sampling a stale map with an outdated light matrix.
    m_shadow_map_valid = false;
    _render_background();

    //BBS add partplater rendering logic
    bool only_current = false, only_body = false;
    const bool show_bed = is_bed_visible();
    bool show_grid = true;
    GLGizmosManager::EType gizmo_type = m_gizmos.get_current_type();
    if (!m_main_toolbar.is_enabled()) {
        //only_body = true;
        only_current = true;
    }
    else if (gizmo_type == GLGizmosManager::BrimEars && !camera.is_looking_downward())
        show_grid = false;
    if (m_design_canvas)
        // Design tab: the plate grid is generated from the plate's front-left corner, so it
        // floats mid-cell under the modeling-origin triad. Suppress it here; a CAD grid centred
        // on the origin is rendered in its place (see _render_cad_grid).
        show_grid = false;

    /* view3D render*/
    int hover_id = (m_hover_plate_idxs.size() > 0)?m_hover_plate_idxs.front():-1;
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        const bool plastic = _is_prepare_plastic_enabled();
        if (plastic) {
            _render_shadows(camera.get_view_matrix(), camera.get_projection_matrix(), true);
            m_frame_profiler.mark("shadows");
        }
        // Only independent projects share a workspace plane; ordinary Orca projects keep their background.
        if (!m_design_canvas && show_bed && wxGetApp().plater()->get_partplate_list().independent_setups())
            _render_workspace_plane(camera.get_view_matrix(), camera.get_projection_matrix());
        // m_show_bed gates the plate list too: hiding the bed but leaving its grid and outline
        // floating would read as a rendering fault rather than a deliberate view option.
        if (show_bed) {
            bool show_axes = m_show_world_axes;
#ifdef SLIC3R_CAD
            // Design tab: while its reference planes are up they draw their own axes from the modeling
            // origin, where the bed's triad would otherwise sit on top of them.
            show_axes = show_axes && !(m_design_sketch_tool != nullptr && m_design_sketch_tool->draws_reference_axes());
#endif
            _render_bed(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), show_axes);
        }
        m_frame_profiler.mark("bed");
        // Exception: the painting gizmos hide the bed mesh on purpose and draw the plate instead,
        // so there the plate list is the only bed reference in the scene.
        if (show_bed || _is_below_plate_view_active()) //BBS: add outline logic
            _render_platelist(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), only_current, only_body, hover_id, true, show_grid);
        if (m_design_canvas && show_bed)
            // Design tab: replace the plate's corner-origin grid with the origin-centred CAD grid.
            _render_cad_grid(camera.get_view_matrix(), camera.get_projection_matrix());
        m_frame_profiler.mark("plates");
        //BBS: add outline logic
        // Depth pass for object-on-object and self shadows; consumed by the gouraud shader below.
        if (!plastic) {
            _render_shadows(camera.get_view_matrix(), camera.get_projection_matrix());
            m_frame_profiler.mark("shadows");
        }
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_below_plate_volumes();
        m_frame_profiler.mark("objects");
        // Collision previews follow the same visibility rule as the bed.
        const bool show_exclusion_intersections = m_show_bed &&
            (!m_main_toolbar.is_enabled() ||
             (gizmo_type != GLGizmosManager::FdmSupports && gizmo_type != GLGizmosManager::Seam &&
              gizmo_type != GLGizmosManager::MmSegmentation && gizmo_type != GLGizmosManager::FuzzySkin &&
              gizmo_type != GLGizmosManager::PaintedModifier));
        if (show_exclusion_intersections)
            wxGetApp().plater()->get_partplate_list().render_exclusion_volume_intersections(
                camera.get_view_matrix(), camera.get_projection_matrix());
        _render_sla_slices();
        _render_selection();
        _render_objects(GLVolumeCollection::ERenderType::Transparent, !m_gizmos.is_running());
        _render_wireframe_overlay();
        m_frame_profiler.mark("transparent");
        _render_selection_outline();
        m_frame_profiler.mark("outline");
    }
    /* preview render */
    else if (m_canvas_type == ECanvasType::CanvasPreview && m_render_preview) {
        // Before the shadow pass, so the cut away part casts no shadow.
        m_gcode_viewer.set_clipping_plane(_get_section_view_plane());
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_sla_slices();
        _render_selection();
        m_frame_profiler.mark("objects");
        _render_bed(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), m_show_world_axes);
        m_frame_profiler.mark("bed");
        _render_platelist(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), only_current, true, hover_id);
        m_frame_profiler.mark("plates");
        _render_selection_outline();
        // Realistic view: the print casts a shadow onto the plate here as it does in View3D.
        _render_shadows(camera.get_view_matrix(), camera.get_projection_matrix());
        m_frame_profiler.mark("shadows");
        // BBS: GUI refactor: add canvas size as parameters
        _render_gcode(cnv_size.get_width(), cnv_size.get_height());
        m_frame_profiler.mark("gcode");
    }
    /* assemble render*/
    else if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        //BBS: add outline logic
        //if (m_show_world_axes) {
        //    m_axes.render();
        //}
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_selection();
        //_render_bed(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), show_axes);
        _render_plane();
        //BBS: add outline logic insteadof selection under assemble view
        //_render_selection();
        // BBS: add outline logic
        _render_objects(GLVolumeCollection::ERenderType::Transparent, !m_gizmos.is_running());
        _render_wireframe_overlay();
        m_frame_profiler.mark("objects");
        _render_selection_outline();
        m_frame_profiler.mark("outline");
    }

    _render_sequential_clearance();
#if ENABLE_RENDER_SELECTION_CENTER
    _render_selection_center();
#endif // ENABLE_RENDER_SELECTION_CENTER
    // sidebar hints need to be rendered before the gizmos because the depth buffer
    // could be invalidated by the following gizmo render methods
    _render_selection_sidebar_hints();
    _render_current_gizmo();

#if ENABLE_RAYCAST_PICKING_DEBUG
    if (m_picking_enabled && !m_mouse.dragging && !m_gizmos.is_dragging() && !m_rectangle_selection.is_dragging())
        m_scene_raycaster.render_hit(camera);
#endif // ENABLE_RAYCAST_PICKING_DEBUG

#if ENABLE_SHOW_CAMERA_TARGET
    _render_camera_target();
#endif // ENABLE_SHOW_CAMERA_TARGET

    if (m_picking_enabled && m_rectangle_selection.is_dragging())
        m_rectangle_selection.render(*this);
    m_frame_profiler.mark("gizmos");

    if (_is_ssao_enabled()) {
        _render_ssao_pass(static_cast<unsigned int>(cnv_size.get_width()), static_cast<unsigned int>(cnv_size.get_height()));
        m_frame_profiler.mark("ssao");
    }

    if (m_canvas_type == ECanvasType::CanvasPreview && m_render_preview) {
        _render_gcode_translucent(cnv_size.get_width(), cnv_size.get_height());
        m_frame_profiler.mark("gcode translucent");
    }

    // After the occlusion pass, which would shade it as the surface behind it.
    m_center_of_mass.render(*this);

    if (_is_fxaa_enabled()) {
        _render_fxaa_pass(static_cast<unsigned int>(cnv_size.get_width()), static_cast<unsigned int>(cnv_size.get_height()));
        m_frame_profiler.mark("fxaa");
    }

    // Design tab: interactive 2D sketch overlay, drawn over the scene but
    // beneath the UI overlays (toolbars, labels).
#ifdef SLIC3R_CAD
    if (m_design_sketch_tool != nullptr && m_design_sketch_tool->has_display())
        m_design_sketch_tool->render(*this);
#endif

}

void GLCanvas3D::render_thumbnail(ThumbnailData &         thumbnail_data,
                                  unsigned int            w,
                                  unsigned int            h,
                                  const ThumbnailsParams &thumbnail_params,
                                  Camera::EType           camera_type,
                                  Camera::ViewAngleType   camera_view_angle_type,
                                  bool                    for_picking,
                                  bool                    ban_light)
{
    ModelObjectPtrs &model_objects = (m_project_owner ? m_project_owner->model() : GUI::wxGetApp().model()).objects;
    render_thumbnail(thumbnail_data, w, h, thumbnail_params, model_objects, m_volumes, camera_type, camera_view_angle_type, for_picking, ban_light);
}

bool GLCanvas3D::_set_shown_canvas_current()
{
    // Called before GL work outside render(), where another library's GL context (e.g. WebKitGTK's) can be current.
    // Inside render(), the shown canvas is the one already bound.
    return wxGetApp().plater()->get_current_canvas3D()->_set_current();
}

void GLCanvas3D::render_thumbnail(ThumbnailData &           thumbnail_data,
                                  unsigned int              w,
                                  unsigned int              h,
                                  const ThumbnailsParams &  thumbnail_params,
                                  ModelObjectPtrs &         model_objects,
                                  const GLVolumeCollection &volumes,
                                  Camera::EType             camera_type,
                                  Camera::ViewAngleType     camera_view_angle_type,
                                  bool                      for_picking,
                                  bool                      ban_light)
{
    if (!_set_shown_canvas_current())
        return;

    GLShaderProgram* shader = nullptr;
    if (for_picking)
        shader = wxGetApp().get_shader("flat");
    else
        shader = wxGetApp().get_shader("thumbnail");
    std::vector<ColorRGBA> colors = (m_project_owner ? m_project_owner : wxGetApp().plater())->get_extruders_colors();
    if (m_project_owner && thumbnail_params.plate_id >= 0) {
        auto* plate = m_project_owner->get_partplate_list().get_plate(thumbnail_params.plate_id);
        if (plate && plate->fff_print()) {
            if (const auto* slots = plate->fff_print()->full_print_config().option<ConfigOptionStrings>("filament_colour")) {
                colors.resize(slots->values.size());
                for (std::size_t i = 0; i < slots->values.size(); ++i) decode_color(slots->values[i], colors[i]);
            }
        }
    }
    switch (OpenGLManager::get_framebuffers_type())
    {
    case OpenGLManager::EFramebufferType::Arb:
        { render_thumbnail_framebuffer(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, colors, shader, camera_type,
                                     camera_view_angle_type, for_picking, ban_light);
        break;
    }
    case OpenGLManager::EFramebufferType::Ext:
        { render_thumbnail_framebuffer_ext(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, colors, shader, camera_type,
                                         camera_view_angle_type, for_picking, ban_light);
        break;
    }
    default:{
        render_thumbnail_legacy(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, colors, shader, camera_type,
                                camera_view_angle_type, for_picking, ban_light);
        break;
    }
    }
}

void GLCanvas3D::render_thumbnail(ThumbnailData &                    thumbnail_data,
                                  std::vector<ColorRGBA> &           extruder_colors,
                                  unsigned int                       w,
                                  unsigned int                       h,
                                  const ThumbnailsParams &           thumbnail_params,
                                  ModelObjectPtrs &                  model_objects,
                                  const GLVolumeCollection &         volumes,
                                  Camera::EType                      camera_type,
                                  Camera::ViewAngleType              camera_view_angle_type,
                                  bool                               for_picking,
                                  bool                               ban_light)
{
    if (!_set_shown_canvas_current())
        return;

    GLShaderProgram *shader = wxGetApp().get_shader("thumbnail");
    switch (OpenGLManager::get_framebuffers_type()) {
        case OpenGLManager::EFramebufferType::Arb: {
            render_thumbnail_framebuffer(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, extruder_colors, shader,
                                         camera_type, camera_view_angle_type, for_picking, ban_light);
            break;
        }
        case OpenGLManager::EFramebufferType::Ext: {
            render_thumbnail_framebuffer_ext(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, extruder_colors, shader,
                                             camera_type, camera_view_angle_type, for_picking, ban_light);
            break;
        }
        default: {
            render_thumbnail_legacy(thumbnail_data, w, h, thumbnail_params, (m_project_owner ? m_project_owner : wxGetApp().plater())->get_partplate_list(), model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type, for_picking, ban_light);
            break;
        }
    }
}

//BBS
void GLCanvas3D::select_curr_plate_all()
{
    m_selection.add_curr_plate();
    m_dirty = true;
}

void GLCanvas3D::select_all_from_shortcut(long input_timestamp)
{
    if (!m_gizmos.is_allow_select_all() || m_layers_editing.state == LayersEditing::Editing ||
        dynamic_cast<GLGizmoPainterBase*>(m_gizmos.get_current())) {
        m_select_all_sequence.reset();
        return;
    }
    if (m_selection.get_volume_idxs() != m_select_all_selection)
        m_select_all_sequence.reset();
    auto* plater = wxGetApp().plater();
    const bool expand = !m_layers_editing.is_enabled() &&
                        m_select_all_sequence.press(SelectAllSequence::Clock::now(),
                                                    plater->get_partplate_list().get_curr_plate_index(), input_timestamp);
    if (expand)
        plater->select_all();
    else
        plater->select_curr_plate_all();
    m_select_all_selection = m_selection.get_volume_idxs();
}

void GLCanvas3D::select_object_from_idx(std::vector<int>& object_idxs) {
    m_selection.add_object_from_idx(object_idxs);
    m_dirty = true;
}

//BBS
void GLCanvas3D::remove_curr_plate_all()
{
    m_selection.remove_curr_plate();
    m_dirty = true;
}

void GLCanvas3D::select_all()
{
    if (!m_gizmos.is_allow_select_all()) {
        return;
    }
    m_selection.add_all();
    m_dirty = true;
}

void GLCanvas3D::deselect_all()
{
    m_selection.remove_all();
    // BBS
    //wxGetApp().obj_manipul()->set_dirty();
    m_gizmos.reset_all_states();
    m_gizmos.update_data();
    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
}

void GLCanvas3D::exit_gizmo() {
    if (m_gizmos.get_current_type() != GLGizmosManager::Undefined) {
        m_gizmos.reset_all_states();
        m_gizmos.update_data();
    }
}

void GLCanvas3D::set_selected_visible(bool visible)
{
    for (unsigned int i : m_selection.get_volume_idxs()) {
        GLVolume* volume = const_cast<GLVolume*>(m_selection.get_volume(i));
        volume->visible = visible;
        volume->color.a(visible ? 1.f : GLVolume::MODEL_HIDDEN_COL.a());
        volume->render_color.a(volume->color.a());
        volume->force_native_color = !visible;
    }
}

void GLCanvas3D::ensure_on_bed(unsigned int object_idx, bool allow_negative_z)
{
    //BBS if asseble view canvas
    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        return;
    }

    if (allow_negative_z)
        return;

    typedef std::map<std::pair<int, int>, double> InstancesToZMap;
    InstancesToZMap instances_min_z;

    for (GLVolume* volume : m_volumes.volumes) {
        ModelObject* mo = m_model->objects[volume->object_idx()];

        if (!mo->auto_drop) {
            continue;
        }

        if (volume->object_idx() == (int)object_idx && !volume->is_modifier) {
            double min_z = volume->transformed_convex_hull_bounding_box().min.z();
            std::pair<int, int> instance = std::make_pair(volume->object_idx(), volume->instance_idx());
            InstancesToZMap::iterator it = instances_min_z.find(instance);
            if (it == instances_min_z.end())
                it = instances_min_z.insert(InstancesToZMap::value_type(instance, DBL_MAX)).first;

            it->second = std::min(it->second, min_z);
        }
    }

    for (GLVolume* volume : m_volumes.volumes) {
        std::pair<int, int> instance = std::make_pair(volume->object_idx(), volume->instance_idx());
        InstancesToZMap::iterator it = instances_min_z.find(instance);
        if (it != instances_min_z.end())
            volume->set_instance_offset(Z, volume->get_instance_offset(Z) - it->second);
    }
}


std::vector<int> GLCanvas3D::load_object(const ModelObject& model_object, int obj_idx, std::vector<int> instance_idxs)
{
    if (instance_idxs.empty()) {
        for (unsigned int i = 0; i < model_object.instances.size(); ++i) {
            instance_idxs.emplace_back(i);
        }
    }
    return m_volumes.load_object(&model_object, obj_idx, instance_idxs, m_color_by, m_initialized);
}

std::vector<int> GLCanvas3D::load_object(const Model& model, int obj_idx)
{
    if (0 <= obj_idx && obj_idx < (int)model.objects.size()) {
        const ModelObject* model_object = model.objects[obj_idx];
        if (model_object != nullptr)
            return load_object(*model_object, obj_idx, std::vector<int>());
    }

    return std::vector<int>();
}

void GLCanvas3D::mirror_selection(Axis axis)
{
    TransformationType transformation_type;
    //transformation_type.set_world();
    transformation_type.set_relative();
    m_selection.setup_cache();
    m_selection.mirror(axis, transformation_type);
    do_mirror(L("Mirror object"));
    // BBS
    //wxGetApp().obj_manipul()->set_dirty();
}

// Reload the 3D scene of
// 1) Model / ModelObjects / ModelInstances / ModelVolumes
// 2) Print bed
// 3) SLA support meshes for their respective ModelObjects / ModelInstances
// 4) Wipe tower preview
// 5) Out of bed collision status & message overlay (texture)
void GLCanvas3D::reload_scene(bool refresh_immediately, bool force_full_scene_refresh)
{
    if (m_canvas == nullptr || m_config == nullptr || m_model == nullptr)
        return;

    if (!m_initialized || !_set_current()) {
        m_reload_delayed = true;
        set_as_dirty();
        return;
    }

    m_hover_volume_idxs.clear();

    struct ModelVolumeState {
        ModelVolumeState(const GLVolume* volume) :
            model_volume(nullptr), geometry_id(volume->geometry_id), volume_idx(-1) {}
        ModelVolumeState(const ModelVolume* model_volume, const ObjectID& instance_id, const GLVolume::CompositeID& composite_id) :
            model_volume(model_volume), geometry_id(std::make_pair(model_volume->id().id, instance_id.id)), composite_id(composite_id), volume_idx(-1) {}
        ModelVolumeState(const ObjectID& volume_id, const ObjectID& instance_id) :
            model_volume(nullptr), geometry_id(std::make_pair(volume_id.id, instance_id.id)), volume_idx(-1) {}
        bool new_geometry() const { return this->volume_idx == size_t(-1); }
        const ModelVolume* model_volume;
        // ObjectID of ModelVolume + ObjectID of ModelInstance
        // or timestamp of an SLAPrintObjectStep + ObjectID of ModelInstance
        std::pair<size_t, size_t>   geometry_id;
        GLVolume::CompositeID       composite_id;
        // Volume index in the new GLVolume vector.
        size_t                      volume_idx;
    };
    std::vector<ModelVolumeState> model_volume_state;
    std::vector<ModelVolumeState> aux_volume_state;

    struct GLVolumeState {
        GLVolumeState() :
            volume_idx(size_t(-1)) {}
        GLVolumeState(const GLVolume* volume, unsigned int volume_idx) :
            composite_id(volume->composite_id), volume_idx(volume_idx) {}
        GLVolumeState(const GLVolume::CompositeID &composite_id) :
            composite_id(composite_id), volume_idx(size_t(-1)) {}

        GLVolume::CompositeID       composite_id;
        // Volume index in the old GLVolume vector.
        size_t                      volume_idx;
    };

    // SLA steps to pull the preview meshes for.
	typedef std::array<SLAPrintObjectStep, 3> SLASteps;
    SLASteps sla_steps = { slaposDrillHoles, slaposSupportTree, slaposPad };
    struct SLASupportState {
        std::array<PrintStateBase::StateWithTimeStamp, std::tuple_size<SLASteps>::value> step;
    };
    // State of the sla_steps for all SLAPrintObjects.
    std::vector<SLASupportState>   sla_support_state;

    std::vector<size_t> instance_ids_selected;
    std::vector<size_t> map_glvolume_old_to_new(m_volumes.volumes.size(), size_t(-1));
    std::vector<GLVolumeState> deleted_volumes;
    // BBS
    std::vector<GLVolumeState> deleted_wipe_towers;
    std::vector<GLVolume*> glvolumes_new;
    glvolumes_new.reserve(m_volumes.volumes.size());
    auto model_volume_state_lower = [](const ModelVolumeState& m1, const ModelVolumeState& m2) { return m1.geometry_id < m2.geometry_id; };

    m_reload_delayed = !m_canvas->IsShown() && !refresh_immediately && !force_full_scene_refresh;
    if (m_reload_delayed) {
        set_as_dirty();
        return;
    }

    PrinterTechnology printer_technology = current_printer_technology();

    // BBS: support wipe tower for multi-plates
    PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
    int n_plates = ppl.get_plate_count();
    std::vector<int> volume_idxs_wipe_tower_old(n_plates, -1);

    // Release invalidated volumes to conserve GPU memory in case of delayed refresh (see m_reload_delayed).
    // First initialize model_volumes_new_sorted & model_instances_new_sorted.
    for (int object_idx = 0; object_idx < (int)m_model->objects.size(); ++object_idx) {
        const ModelObject* model_object = m_model->objects[object_idx];
        for (int instance_idx = 0; instance_idx < (int)model_object->instances.size(); ++instance_idx) {
            const ModelInstance* model_instance = model_object->instances[instance_idx];
            for (int volume_idx = 0; volume_idx < (int)model_object->volumes.size(); ++volume_idx) {
                const ModelVolume* model_volume = model_object->volumes[volume_idx];
                // A painted modifier shares its host's mesh; its paint is shown by its gizmo only.
                if (model_volume->is_painted_modifier())
                    continue;
                if (m_canvas_type == ECanvasType::CanvasAssembleView) {
                    if (model_volume->is_model_part())
                        model_volume_state.emplace_back(model_volume, model_instance->id(), GLVolume::CompositeID(object_idx, volume_idx, instance_idx));
                }
                else {
                    model_volume_state.emplace_back(model_volume, model_instance->id(), GLVolume::CompositeID(object_idx, volume_idx, instance_idx));
                }
            }
        }
    }
    if (printer_technology == ptSLA) {
        const SLAPrint* sla_print = this->sla_print();
#ifndef NDEBUG
        // Verify that the SLAPrint object is synchronized with m_model.
        check_model_ids_equal(*m_model, sla_print->model());
#endif /* NDEBUG */
        sla_support_state.reserve(sla_print->objects().size());
        for (const SLAPrintObject* print_object : sla_print->objects()) {
            SLASupportState state;
            for (size_t istep = 0; istep < sla_steps.size(); ++istep) {
                state.step[istep] = print_object->step_state_with_timestamp(sla_steps[istep]);
                if (state.step[istep].state == PrintStateBase::DONE) {
                    if (!print_object->has_mesh(sla_steps[istep]))
                        // Consider the DONE step without a valid mesh as invalid for the purpose
                        // of mesh visualization.
                        state.step[istep].state = PrintStateBase::INVALID;
                    else if (sla_steps[istep] != slaposDrillHoles)
                        for (const ModelInstance* model_instance : print_object->model_object()->instances)
                            // Only the instances, which are currently printable, will have the SLA support structures kept.
                            // The instances outside the print bed will have the GLVolumes of their support structures released.
                            if (model_instance->is_printable())
                                aux_volume_state.emplace_back(state.step[istep].timestamp, model_instance->id());
                }
            }
            sla_support_state.emplace_back(state);
        }
    }
    std::sort(model_volume_state.begin(), model_volume_state.end(), model_volume_state_lower);
    std::sort(aux_volume_state.begin(), aux_volume_state.end(), model_volume_state_lower);

    // BBS: normalize painting data with current filament count
    for (unsigned int obj_idx = 0; obj_idx < (unsigned int)m_model->objects.size(); ++obj_idx) {
        const ModelObject& model_object = *m_model->objects[obj_idx];
        for (int volume_idx = 0; volume_idx < (int)model_object.volumes.size(); ++volume_idx) {
            ModelVolume& model_volume = *model_object.volumes[volume_idx];
            if (!model_volume.is_model_part())
                continue;

            unsigned int filaments_count = (unsigned int)dynamic_cast<const ConfigOptionStrings*>(m_config->option("filament_colour"))->values.size();
            if (!ppl.independent_setups())
                model_volume.update_extruder_count(filaments_count);
        }
    }

    // Release all ModelVolume based GLVolumes not found in the current Model. Find the GLVolume of a hollowed mesh.
    for (size_t volume_id = 0; volume_id < m_volumes.volumes.size(); ++volume_id) {
        GLVolume* volume = m_volumes.volumes[volume_id];
        ModelVolumeState  key(volume);
        ModelVolumeState* mvs = nullptr;
        if (volume->volume_idx() < 0) {
            auto it = std::lower_bound(aux_volume_state.begin(), aux_volume_state.end(), key, model_volume_state_lower);
            if (it != aux_volume_state.end() && it->geometry_id == key.geometry_id)
                // This can be an SLA support structure that should not be rendered (in case someone used undo
                // to revert to before it was generated). We only reuse the volume if that's not the case.
                if (m_model->objects[volume->composite_id.object_id]->sla_points_status != sla::PointsStatus::NoPoints)
                    mvs = &(*it);
        }
        else {
            auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
            if (it != model_volume_state.end() && it->geometry_id == key.geometry_id)
                mvs = &(*it);
        }
        // Emplace instance ID of the volume. Both the aux volumes and model volumes share the same instance ID.
        // The wipe tower has its own wipe_tower_instance_id().
        if (m_selection.contains_volume(volume_id)) {
            if (m_canvas_type == ECanvasType::CanvasAssembleView) {
                if (!volume->is_modifier)
                    instance_ids_selected.emplace_back(volume->geometry_id.second);
            }
            else {
                instance_ids_selected.emplace_back(volume->geometry_id.second);
            }
        }
        if (mvs == nullptr || force_full_scene_refresh) {
            // This GLVolume will be released.
            if (volume->is_wipe_tower) {
                // There is only one wipe tower.
                //assert(volume_idx_wipe_tower_old == -1);
                int plate_id = volume->composite_id.object_id - 1000;
                if (plate_id < n_plates)
                    volume_idxs_wipe_tower_old[plate_id] = (int)volume_id;
            }
            if (!m_reload_delayed) {
                deleted_volumes.emplace_back(volume, volume_id);
                // BBS
                if (volume->is_wipe_tower)
                    deleted_wipe_towers.emplace_back(volume, volume_id);
                delete volume;
            }
        }
        else {
            // This GLVolume will be reused.
            volume->set_sla_shift_z(0.0);
            map_glvolume_old_to_new[volume_id] = glvolumes_new.size();
            mvs->volume_idx = glvolumes_new.size();
            glvolumes_new.emplace_back(volume);
            // Update color of the volume based on the current extruder.
            if (mvs->model_volume != nullptr) {
                int extruder_id = mvs->model_volume->extruder_id();
                if (extruder_id != -1)
                    volume->extruder_id = extruder_id;

                volume->is_modifier = !mvs->model_volume->is_model_part();
                volume->set_color(color_from_model_volume(*mvs->model_volume));

                const ModelInstance& instance = *mvs->model_volume->get_object()->instances[mvs->composite_id.instance_id];
                // Follow the instance's printable flag on every reload; the assemble view never shows it.
                if (m_canvas_type != ECanvasType::CanvasAssembleView)
                    volume->printable = instance.printable;

                // updates volumes transformations
                if (m_canvas_type != ECanvasType::CanvasAssembleView) {
                    volume->set_instance_transformation(instance.get_transformation());
                    volume->set_volume_transformation(mvs->model_volume->get_transformation());
                    // updates volumes convex hull
                    if (mvs->model_volume->is_model_part() && ! volume->convex_hull())
                        // Model volume was likely changed from modifier or support blocker / enforcer to a model part.
                        // Only model parts require convex hulls.
                        volume->set_convex_hull(mvs->model_volume->get_convex_hull_shared_ptr());
                    volume->set_offset_to_assembly(Vec3d(0, 0, 0));
                }
                else {
                    volume->set_instance_transformation(instance.get_assemble_transformation());
                    volume->set_volume_transformation(mvs->model_volume->get_transformation());
                    // updates volumes convex hull
                    if (mvs->model_volume->is_model_part() && ! volume->convex_hull())
                        // Model volume was likely changed from modifier or support blocker / enforcer to a model part.
                        // Only model parts require convex hulls.
                        volume->set_convex_hull(mvs->model_volume->get_convex_hull_shared_ptr());
                    volume->set_offset_to_assembly(instance.get_offset_to_assembly());
                }
            }
        }
    }
    sort_remove_duplicates(instance_ids_selected);
    auto deleted_volumes_lower = [](const GLVolumeState &v1, const GLVolumeState &v2) { return v1.composite_id < v2.composite_id; };
    std::sort(deleted_volumes.begin(), deleted_volumes.end(), deleted_volumes_lower);

    //BBS clean hover_volume_idxs
    m_hover_volume_idxs.clear();

    // BBS: do not check wipe tower changes
    bool update_object_list = false;
    if (deleted_volumes.size() != deleted_wipe_towers.size())
        update_object_list = true;

    if (m_volumes.volumes != glvolumes_new && !update_object_list) {
        int vol_idx = 0;
        for (; vol_idx < std::min(m_volumes.volumes.size(), glvolumes_new.size()); vol_idx++) {
            if (m_volumes.volumes[vol_idx] != glvolumes_new[vol_idx]) {
                update_object_list = true;
                break;
            }
        }
        for (int temp_idx = vol_idx; temp_idx < m_volumes.volumes.size() && !update_object_list; temp_idx++) {
            // Volumes in m_volumes might not exist anymore, so we cannot
            // directly check if they are is_wipe_towers, for which we do
            // not want to update the object list.  Instead, we do a kind of
            // slow thing of seeing if they were in the deleted list, and if
            // so, if they were a wipe tower.
            bool was_deleted_wipe_tower = false;
            for (int del_idx = 0; del_idx < deleted_wipe_towers.size(); del_idx++) {
                if (deleted_wipe_towers[del_idx].volume_idx == temp_idx) {
                    was_deleted_wipe_tower = true;
                    break;
                }
            }
            if (!was_deleted_wipe_tower) {
                update_object_list = true;
            }
        }
        for (int temp_idx = vol_idx; temp_idx < glvolumes_new.size() && !update_object_list; temp_idx++) {
            if (!glvolumes_new[temp_idx]->is_wipe_tower)
                update_object_list = true;
        }
    }
    m_volumes.volumes = std::move(glvolumes_new);
    for (unsigned int obj_idx = 0; obj_idx < (unsigned int)m_model->objects.size(); ++ obj_idx) {
        const ModelObject &model_object = *m_model->objects[obj_idx];
        for (int volume_idx = 0; volume_idx < (int)model_object.volumes.size(); ++ volume_idx) {
			const ModelVolume &model_volume = *model_object.volumes[volume_idx];
            if ((m_canvas_type == ECanvasType::CanvasAssembleView && !model_volume.is_model_part()) || model_volume.is_painted_modifier())
                continue;
            for (int instance_idx = 0; instance_idx < (int)model_object.instances.size(); ++ instance_idx) {
				const ModelInstance &model_instance = *model_object.instances[instance_idx];
				ModelVolumeState key(model_volume.id(), model_instance.id());
				auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
				assert(it != model_volume_state.end() && it->geometry_id == key.geometry_id);
                if (it->new_geometry()) {
                    // New volume.
                    auto it_old_volume = std::lower_bound(deleted_volumes.begin(), deleted_volumes.end(), GLVolumeState(it->composite_id), deleted_volumes_lower);
                    if (it_old_volume != deleted_volumes.end() && it_old_volume->composite_id == it->composite_id)
                        // If a volume changed its ObjectID, but it reuses a GLVolume's CompositeID, maintain its selection.
                        map_glvolume_old_to_new[it_old_volume->volume_idx] = m_volumes.volumes.size();
                    // Note the index of the loaded volume, so that we can reload the main model GLVolume with the hollowed mesh
                    // later in this function.
                    it->volume_idx = m_volumes.volumes.size();
                    m_volumes.load_object_volume(&model_object, obj_idx, volume_idx, instance_idx, m_color_by, m_initialized, m_canvas_type == ECanvasType::CanvasAssembleView);
                    m_volumes.volumes.back()->geometry_id = key.geometry_id;
                    if (m_canvas_type != ECanvasType::CanvasAssembleView)
                        m_volumes.volumes.back()->printable = model_instance.printable;
                    update_object_list = true;
                } else {
					// Recycling an old GLVolume.
					GLVolume &existing_volume = *m_volumes.volumes[it->volume_idx];
                    assert(existing_volume.geometry_id == key.geometry_id);
					// Update the Object/Volume/Instance indices into the current Model.
					if (existing_volume.composite_id != it->composite_id) {
						existing_volume.composite_id = it->composite_id;
						update_object_list = true;
					}
                }
            }
        }
    }
    if (printer_technology == ptSLA) {
        size_t idx = 0;
        const SLAPrint *sla_print = this->sla_print();
		std::vector<double> shift_zs(m_model->objects.size(), 0);
        double relative_correction_z = sla_print->relative_correction().z();
        if (relative_correction_z <= EPSILON)
            relative_correction_z = 1.;
		for (const SLAPrintObject *print_object : sla_print->objects()) {
            SLASupportState   &state        = sla_support_state[idx ++];
            const ModelObject *model_object = print_object->model_object();
            // Find an index of the ModelObject
            int object_idx;
            // There may be new SLA volumes added to the scene for this print_object.
            // Find the object index of this print_object in the Model::objects list.
            auto it = std::find(sla_print->model().objects.begin(), sla_print->model().objects.end(), model_object);
            assert(it != sla_print->model().objects.end());
			object_idx = it - sla_print->model().objects.begin();
			// Cache the Z offset to be applied to all volumes with this object_idx.
			shift_zs[object_idx] = print_object->get_current_elevation() / relative_correction_z;
            // Collect indices of this print_object's instances, for which the SLA support meshes are to be added to the scene.
            // pairs of <instance_idx, print_instance_idx>
			std::vector<std::pair<size_t, size_t>> instances[std::tuple_size<SLASteps>::value];
            for (size_t print_instance_idx = 0; print_instance_idx < print_object->instances().size(); ++ print_instance_idx) {
                const SLAPrintObject::Instance &instance = print_object->instances()[print_instance_idx];
                // Find index of ModelInstance corresponding to this SLAPrintObject::Instance.
				auto it = std::find_if(model_object->instances.begin(), model_object->instances.end(),
                    [&instance](const ModelInstance *mi) { return mi->id() == instance.instance_id; });
                assert(it != model_object->instances.end());
                int instance_idx = it - model_object->instances.begin();
                for (size_t istep = 0; istep < sla_steps.size(); ++ istep)
                    if (sla_steps[istep] == slaposDrillHoles) {
                    	// Hollowing is a special case, where the mesh from the backend is being loaded into the 1st volume of an instance,
                    	// not into its own GLVolume.
                        // There shall always be such a GLVolume allocated.
                        ModelVolumeState key(model_object->volumes.front()->id(), instance.instance_id);
                        auto it = std::lower_bound(model_volume_state.begin(), model_volume_state.end(), key, model_volume_state_lower);
                        assert(it != model_volume_state.end() && it->geometry_id == key.geometry_id);
                        assert(!it->new_geometry());
                        GLVolume &volume = *m_volumes.volumes[it->volume_idx];
                        if (! volume.offsets.empty() && state.step[istep].timestamp != volume.offsets.front()) {
                        	// The backend either produced a new hollowed mesh, or it invalidated the one that the front end has seen.
                            volume.model.reset();
                            if (state.step[istep].state == PrintStateBase::DONE) {
                                TriangleMesh mesh = print_object->get_mesh(slaposDrillHoles);
	                            assert(! mesh.empty());
                                mesh.transform(sla_print->sla_trafo(*m_model->objects[volume.object_idx()]).inverse());
                                volume.model.init_from(mesh);
                                volume.mesh_raycaster = std::make_unique<GUI::MeshRaycaster>(std::make_shared<TriangleMesh>(mesh));
                            }
                            else {
	                        	// Reload the original volume.
                                const TriangleMesh& new_mesh = m_model->objects[volume.object_idx()]->volumes[volume.volume_idx()]->mesh();
                                volume.model.init_from(new_mesh);
                                volume.mesh_raycaster = std::make_unique<GUI::MeshRaycaster>(std::make_shared<TriangleMesh>(new_mesh));
                            }
	                    }
                    	//FIXME it is an ugly hack to write the timestamp into the "offsets" field to not have to add another member variable
                    	// to the GLVolume. We should refactor GLVolume significantly, so that the GLVolume will not contain member variables
                    	// of various concenrs (model vs. 3D print path).
                    	volume.offsets = { state.step[istep].timestamp };
                    }
                    else if (state.step[istep].state == PrintStateBase::DONE) {
                        // Check whether there is an existing auxiliary volume to be updated, or a new auxiliary volume to be created.
						ModelVolumeState key(state.step[istep].timestamp, instance.instance_id.id);
						auto it = std::lower_bound(aux_volume_state.begin(), aux_volume_state.end(), key, model_volume_state_lower);
						assert(it != aux_volume_state.end() && it->geometry_id == key.geometry_id);
                    	if (it->new_geometry()) {
                            // This can be an SLA support structure that should not be rendered (in case someone used undo
                            // to revert to before it was generated). If that's the case, we should not generate anything.
                            if (model_object->sla_points_status != sla::PointsStatus::NoPoints)
                                instances[istep].emplace_back(std::pair<size_t, size_t>(instance_idx, print_instance_idx));
                            else
                                shift_zs[object_idx] = 0.;
                        }
                        else {
                            // Recycling an old GLVolume. Update the Object/Instance indices into the current Model.
                            m_volumes.volumes[it->volume_idx]->composite_id = GLVolume::CompositeID(object_idx, m_volumes.volumes[it->volume_idx]->volume_idx(), instance_idx);
                            m_volumes.volumes[it->volume_idx]->set_instance_transformation(model_object->instances[instance_idx]->get_transformation());
                        }
                    }
            }

            for (size_t istep = 0; istep < sla_steps.size(); ++istep)
                if (!instances[istep].empty())
                    m_volumes.load_object_auxiliary(print_object, object_idx, instances[istep], sla_steps[istep], state.step[istep].timestamp);
        }

		// Shift-up all volumes of the object so that it has the right elevation with respect to the print bed
		for (GLVolume* volume : m_volumes.volumes)
			if (volume->object_idx() < (int)m_model->objects.size() && m_model->objects[volume->object_idx()]->instances[volume->instance_idx()]->is_printable())
				volume->set_sla_shift_z(shift_zs[volume->object_idx()]);
    }

    // BBS
    if (printer_technology == ptFFF && m_config->has("filament_colour") && (m_canvas_type != ECanvasType::CanvasAssembleView)) {
        // Should the wipe tower be visualized ?
        unsigned int filaments_count = (unsigned int)dynamic_cast<const ConfigOptionStrings*>(m_config->option("filament_colour"))->values.size();

        bool wt = dynamic_cast<const ConfigOptionBool*>(m_config->option("enable_prime_tower"))->value;
        auto co = dynamic_cast<const ConfigOptionEnum<PrintSequence>*>(m_config->option<ConfigOptionEnum<PrintSequence>>("print_sequence"));

        const DynamicPrintConfig &dconfig           = wxGetApp().preset_bundle->prints.get_edited_preset().config;
        auto timelapse_type = dconfig.option<ConfigOptionEnum<TimelapseType>>("timelapse_type");
        bool need_wipe_tower = timelapse_type ? (timelapse_type->value == TimelapseType::tlSmooth) : false;

        if (dconfig.has("enable_wrapping_detection")) {
            need_wipe_tower |= dynamic_cast<const ConfigOptionBool*>(dconfig.option("enable_wrapping_detection"))->value;
        }

        // Belt printers replace the classic wipe tower with the auto-generated
        // belt purge prism (a real model object), so never draw the tower widget.
        bool is_belt_printer = false;
        if (const auto *belt_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionBool>("belt_printer"))
            is_belt_printer = belt_opt->value;

        if (wt && !is_belt_printer && (need_wipe_tower || filaments_count > 1) && !wxGetApp().plater()->only_gcode_mode() && !wxGetApp().plater()->is_gcode_3mf()) {
            // The tower size estimate reads printer- and filament-scope keys, which the print preset
            // does not carry; built once here rather than per plate.
            const DynamicPrintConfig full_config = wxGetApp().preset_bundle->full_config();
            for (int plate_id = 0; plate_id < n_plates; plate_id++) {
                // If print ByObject and there is only one object in the plate, the wipe tower is allowed to be generated.
                PartPlate* part_plate = ppl.get_plate(plate_id);
                if (part_plate->get_print_seq() == PrintSequence::ByObject ||
                    (part_plate->get_print_seq() == PrintSequence::ByDefault && co != nullptr && co->value == PrintSequence::ByObject)) {
                    if (ppl.get_plate(plate_id)->printable_instance_size() != 1)
                        continue;
                }

                DynamicPrintConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
                float x = dynamic_cast<const ConfigOptionFloats*>(proj_cfg.option("wipe_tower_x"))->get_at(plate_id);
                float y = dynamic_cast<const ConfigOptionFloats*>(proj_cfg.option("wipe_tower_y"))->get_at(plate_id);
                float a = dynamic_cast<const ConfigOptionFloat*>(m_config->option("wipe_tower_rotation_angle"))->value;
                Vec3d plate_origin = ppl.get_plate(plate_id)->get_origin();

                const Print* current_print = part_plate->fff_print();
                if (part_plate->get_objects_on_this_plate().empty()) continue;

                // Body and brim from this plate's own estimate: m_process->fff_print() is the
                // selected plate's, so an auto brim drew every tower with that plate's brim.
                const WipeTowerFootprint footprint = part_plate->estimate_wipe_tower_footprint(full_config);
                // The estimate is also the answer to whether this plate prints a tower;
                // deciding it here as well only gave the two room to drift.
                if (footprint.depth <= 0.) continue;
                float brim_width = float(footprint.brim_width);
                Vec3d wipe_tower_size(footprint.width, footprint.depth, footprint.height);

                // set_default_wipe_tower_pos_for_plate doesn't rerun when painting changes the
                // filament count, so redo its clamp here on every reload — unconditionally: a
                // paint-triggered reload can arrive before the background process invalidates
                // psWipeTower, so gating on it would skip the clamp exactly when it is needed.
                {
                    Vec3d clamped_pos, clamped_size;
                    WipeTowerRelocation relocation;
                    part_plate->estimate_wipe_tower_polygon(full_config, plate_id, clamped_pos, clamped_size, 0, false, &relocation);
                    if (std::abs(x - (float) clamped_pos(0)) > EPSILON || std::abs(y - (float) clamped_pos(1)) > EPSILON) {
                        x = (float) clamped_pos(0);
                        y = (float) clamped_pos(1);
                        ConfigOptionFloat wt_x_opt(x), wt_y_opt(y);
                        dynamic_cast<ConfigOptionFloats*>(proj_cfg.option("wipe_tower_x"))->set_at(&wt_x_opt, plate_id, 0);
                        dynamic_cast<ConfigOptionFloats*>(proj_cfg.option("wipe_tower_y"))->set_at(&wt_y_opt, plate_id, 0);
                        // The stored position changes once, so this is shown once per move.
                        if (NotificationManager *notifications = wxGetApp().notification_manager(); notifications != nullptr && relocation.moved) {
                            if (relocation.overlaps_objects)
                                notifications->push_notification(NotificationType::CustomNotification, NotificationManager::NotificationLevel::WarningNotificationLevel,
                                    // TRN %1% is the plate number.
                                    format(_u8L("The prime tower on plate %1% no longer fits where it was placed. There is no free space left on the plate for it, so it was moved onto an object."), plate_id + 1));
                            else
                                notifications->push_notification(NotificationType::CustomNotification, NotificationManager::NotificationLevel::RegularNotificationLevel,
                                    // TRN %1% is the plate number.
                                    format(_u8L("The prime tower on plate %1% no longer fits where it was placed, so it was moved to free space on the plate."), plate_id + 1));
                        }
                    }
                }

                if (!current_print->is_step_done(psWipeTower) || !current_print->wipe_tower_data().wipe_tower_mesh_data) {
                    // update for wipe tower position
                    int volume_idx_wipe_tower_new = m_volumes.load_wipe_tower_preview(1000 + plate_id, x + plate_origin(0), y + plate_origin(1),
                                                                                      (float) wipe_tower_size(0), (float) wipe_tower_size(1), (float) wipe_tower_size(2),
                                                                                      a,
                                                                                      /*!print->is_step_done(psWipeTower)*/ true, brim_width);
                    int volume_idx_wipe_tower_old = volume_idxs_wipe_tower_old[plate_id];
                    if (volume_idx_wipe_tower_old != -1) map_glvolume_old_to_new[volume_idx_wipe_tower_old] = volume_idx_wipe_tower_new;
                } else {
                    int volume_idx_wipe_tower_new = m_volumes.load_real_wipe_tower_preview(1000 + plate_id, x + plate_origin(0), y + plate_origin(1),
                                                                                           current_print->wipe_tower_data().wipe_tower_mesh_data->real_wipe_tower_mesh,
                                                                                           current_print->wipe_tower_data().wipe_tower_mesh_data->real_brim_mesh,
                                                                                        true,a,/*!print->is_step_done(psWipeTower)*/ true, m_initialized);
                    int volume_idx_wipe_tower_old = volume_idxs_wipe_tower_old[plate_id];
                    if (volume_idx_wipe_tower_old != -1) map_glvolume_old_to_new[volume_idx_wipe_tower_old] = volume_idx_wipe_tower_new;
                }
            }
        }
    }

    update_volumes_colors_by_extruder();

    // ORCA-Belt: render the auto-generated belt purge prism like a wipe tower —
    // semi-transparent, in its (filament) color. It is a real sliced object, so
    // the G-code preview already shows the actual per-layer purge colors; here in
    // the editor we just make the block translucent so it reads as a purge tower
    // rather than a solid part. update_colors_by_extruder() preserves alpha when
    // not updating alpha, so lowering it once sticks across recolors.
    if (m_model != nullptr) {
        for (GLVolume *volume : m_volumes.volumes) {
            if (volume == nullptr || volume->volume_idx() < 0)
                continue;
            const int obj_idx = volume->object_idx();
            if (obj_idx < 0 || obj_idx >= (int) m_model->objects.size())
                continue;
            const ConfigOption *opt = m_model->objects[obj_idx]->config.option("belt_purge_tower_object");
            if (opt != nullptr && opt->getBool()) {
                volume->color.a(0.66f);
                volume->force_transparent = true;
            }
        }
    }

	// Update selection indices based on the old/new GLVolumeCollection.
    if (m_selection.get_mode() == Selection::Instance)
        m_selection.instances_changed(instance_ids_selected);
    else
        m_selection.volumes_changed(map_glvolume_old_to_new);

    // @Enrico suggest this solution to preven accessing pointer on caster without data
    m_scene_raycaster.remove_raycasters(SceneRaycaster::EType::Bed);
    m_scene_raycaster.remove_raycasters(SceneRaycaster::EType::Volume);
    m_gizmos.update_data();
    m_gizmos.refresh_on_off_state();

    // Update the toolbar
    //BBS: notify the PartPlateList to reload all objects
    if (update_object_list)
        post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));

    //BBS:exclude the assmble view
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        _update_slice_error_status();
        // checks for geometry outside the print volume to render it accordingly
        if (!m_volumes.empty()) {
            ModelInstanceEPrintVolumeState state;
            ObjectFilamentResults object_results;
            const bool contained_min_one = m_volumes.check_outside_state(m_bed.build_volume(), &state, &object_results);
            const bool partlyOut = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Partly_Outside);
            const bool fullyOut = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Fully_Outside);
           // const bool objectLimited = (state == ModelInstanceEPrintVolumeState::ModelInstancePVS_Limited);

            PartPlate *cur_plate  = wxGetApp().plater()->get_partplate_list().get_curr_plate();
            bool show_read_wipe_tower = cur_plate->fff_print()->is_step_done(psWipeTower);
            bool       wipe_tower_outside   = m_volumes.check_wipe_tower_outside_state(m_bed.build_volume(), wxGetApp().plater()->get_partplate_list().get_curr_plate_index());
            bool show_wipe_tower_outside_error = show_read_wipe_tower ? !wipe_tower_outside : false;
            _set_warning_notification(EWarning::PrimeTowerOutside, show_wipe_tower_outside_error);

            auto clash_flag = construct_error_string(object_results, get_object_clashed_text());
            auto unprintable_flag= construct_extruder_unprintable_error(object_results, get_left_extruder_unprintable_text(), get_right_extruder_unprintable_text());

            bool is_flushing_volume_valid = is_flushing_matrix_error();
            _set_warning_notification(EWarning::FlushingVolumeZero, is_flushing_volume_valid);
            _set_warning_notification(EWarning::ObjectClashed, clash_flag);
            _set_warning_notification(EWarning::LeftExtruderPrintableError, unprintable_flag.first);
            _set_warning_notification(EWarning::RightExtruderPrintableError, unprintable_flag.second);
            //_set_warning_notification(EWarning::ObjectLimited, objectLimited);
            //BBS: turn off the warning when fully outside
            //_set_warning_notification(EWarning::ObjectOutside, fullyOut);
            //if (printer_technology != ptSLA || !contained_min_one)
            //    _set_warning_notification(EWarning::SlaSupportsOutside, false);

            auto full_config_temp = wxGetApp().preset_bundle->full_config();
            bool tpu_valid = cur_plate->check_tpu_printable_status(full_config_temp, wxGetApp().preset_bundle->get_used_tpu_filaments(cur_plate->get_extruders(true)));
            _set_warning_notification(EWarning::TPUPrintableError, !tpu_valid);

            bool filament_printable = cur_plate->check_filament_printable(full_config_temp, filament_printable_error_msg);
            _set_warning_notification(EWarning::FilamentPrintableError, !filament_printable);

            bool mix_pla_and_petg = cur_plate->check_mixture_of_pla_and_petg(full_config_temp);
            _set_warning_notification(EWarning::MixUsePLAAndPETG, !mix_pla_and_petg);

            bool single_extruder_mixed_risk = cur_plate->check_single_extruder_mixed_filament_risk(full_config_temp, get_single_extruder_mixed_filament_warning_text());
            _set_warning_notification(EWarning::SingleExtruderMixedFilament, single_extruder_mixed_risk);

            bool filament_nozzle_compatible = cur_plate->check_compatible_of_nozzle_and_filament(full_config_temp, wxGetApp().preset_bundle->filament_presets, get_nozzle_filament_incompatible_text());
            _set_warning_notification(EWarning::NozzleFilamentIncompatible, !filament_nozzle_compatible);

            bool filament_mixture_compatible = cur_plate->check_mixture_filament_compatible(full_config_temp, get_filament_mixture_warning_text());
            _set_warning_notification(EWarning::MixtureFilamentIncompatible, !filament_mixture_compatible);

            bool model_fits = contained_min_one && !m_model->objects.empty() && !partlyOut && object_results.filaments.empty() && tpu_valid && filament_printable;
            // Honor the missing-plugin block so this geometry-only path does not re-enable slicing
            // that Plater::validate_current_plate disabled (otherwise moving an object would briefly
            // re-enable the Slice button while required plugins are still missing).
            if (wxGetApp().plater() && wxGetApp().plater()->plugins_block_slicing())
                model_fits = false;
            post_event(Event<bool>(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, model_fits));
            ppl.get_curr_plate()->update_slice_ready_status(model_fits);
        }
        else {
            _set_warning_notification(EWarning::ObjectOutside, false);
            _set_warning_notification(EWarning::FlushingVolumeZero, false);
            _set_warning_notification(EWarning::ObjectClashed, false);
            _set_warning_notification(EWarning::LeftExtruderPrintableError, false);
            _set_warning_notification(EWarning::RightExtruderPrintableError, false);
            //_set_warning_notification(EWarning::ObjectLimited, false);
            //_set_warning_notification(EWarning::SlaSupportsOutside, false);
           _set_warning_notification(EWarning::TPUPrintableError, false);
           _set_warning_notification(EWarning::FilamentPrintableError, false);
           _set_warning_notification(EWarning::MixUsePLAAndPETG, false);
           _set_warning_notification(EWarning::SingleExtruderMixedFilament, false);
           _set_warning_notification(EWarning::PrimeTowerOutside, false);
           _set_warning_notification(EWarning::MultiExtruderPrintableError,false);
           _set_warning_notification(EWarning::MultiExtruderHeightOutside,false);
           _set_warning_notification(EWarning::NozzleFilamentIncompatible,false);
           _set_warning_notification(EWarning::MixtureFilamentIncompatible,false);

           post_event(Event<bool>(EVT_GLCANVAS_ENABLE_ACTION_BUTTONS, false));
        }
    }

    refresh_camera_scene_box();

    if (m_selection.is_empty()) {
        // If no object is selected, deactivate the active gizmo, if any
        // Otherwise it may be shown after cleaning the scene (if it was active while the objects were deleted)
        m_gizmos.reset_all_states();
        // BBS
#if 0
        // If no object is selected, reset the objects manipulator on the sidebar
        // to force a reset of its cache
        auto manip = wxGetApp().obj_manipul();
        if (manip != nullptr)
            manip->set_dirty();
#endif
    }

    // refresh bed raycasters for picking
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        wxGetApp().plater()->get_partplate_list().register_raycasters_for_picking(*this);
    }

    // refresh volume raycasters for picking
    for (size_t i = 0; i < m_volumes.volumes.size(); ++i) {
        const GLVolume* v = m_volumes.volumes[i];
        assert(v->mesh_raycaster != nullptr);
        std::shared_ptr<SceneRaycasterItem> raycaster = add_raycaster_for_picking(SceneRaycaster::EType::Volume, i, *v->mesh_raycaster, v->world_matrix());
        raycaster->set_active(v->is_active);
    }

    // refresh gizmo elements raycasters for picking
    GLGizmoBase* curr_gizmo = m_gizmos.get_current();
    if (curr_gizmo != nullptr)
        curr_gizmo->unregister_raycasters_for_picking();
    m_scene_raycaster.remove_raycasters(SceneRaycaster::EType::Gizmo);
    m_scene_raycaster.remove_raycasters(SceneRaycaster::EType::FallbackGizmo);
    if (curr_gizmo != nullptr && !m_selection.is_empty())
        curr_gizmo->register_raycasters_for_picking();

    // and force this canvas to be redrawn.
    m_dirty = true;
}

void GLCanvas3D::load_shells(const Print& print, bool force_previewing)
{
    if (m_initialized)
    {
        _set_shown_canvas_current();
        m_gcode_viewer.load_shells(print, m_initialized, force_previewing);
        m_gcode_viewer.update_shells_color_by_extruder(m_config);
    }
}

void GLCanvas3D::set_shell_transparence(float alpha){
    m_gcode_viewer.set_shell_transparency(alpha);

}
//BBS: add only gcode mode
void GLCanvas3D::load_gcode_preview(const GCodeProcessorResult& gcode_result, const std::vector<std::string>& str_tool_colors, const std::vector<std::string>& str_color_print_colors, bool only_gcode)
{
    PartPlateList& partplate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate* plate = partplate_list.get_curr_plate();
    const std::vector<BoundingBoxf3>& exclude_bounding_box = plate->get_exclude_areas();

    // The first frames of a new preview upload it; they say nothing about how fast it draws.
    m_preview_frame_monitor.reset();

    _set_shown_canvas_current();
    // The viewer uploads to the GPU from here on. Without a context the driver lets us make
    // current, the OpenGL functions were never loaded and there is nothing to draw it with.
    if (!wxGetApp().init_opengl())
        return;

    //BBS: init is called in GLCanvas3D.render()
    //when load gcode directly, it is too late
    m_gcode_viewer.init(wxGetApp().get_mode(), wxGetApp().preset_bundle);
    m_gcode_viewer.enable_legend(true);


    const bool first_preview = !m_gcode_viewer.has_data();
    m_gcode_viewer.load_as_gcode(gcode_result, *this->fff_print(), str_tool_colors, str_color_print_colors, wxGetApp().plater()->build_volume(), exclude_bounding_box,
        wxGetApp().get_mode(), only_gcode);
    // Equal bounds and segment counts do not imply equal toolpaths after a re-slice.
    m_shadow_map_key = 0;
    m_gcode_layers_times_cache = m_gcode_viewer.get_layers_times();
    m_check_preview_camera = true;
    // The initial Prepare camera can cover many plates. Start Preview at the
    // active bed; later reloads keep the user's camera unless the slice is lost.
    if (first_preview && m_gcode_viewer.has_data() && !only_gcode)
        wxGetApp().plater()->get_camera().requires_zoom_to_bed = true;

    m_gcode_viewer.get_moves_slider()->SetHigherValue(m_gcode_viewer.get_moves_slider()->GetMaxValue());

    if (wxGetApp().is_editor()) {
        //BBS: always load shell at preview, do this in load_shells
        _update_slice_error_status();
    }

    set_as_dirty();
    request_extra_frame();
}

void GLCanvas3D::load_sla_preview()
{
    const SLAPrint* print = sla_print();
    if (m_canvas != nullptr && print != nullptr) {
        _set_current();
	    // Release OpenGL data before generating new data.
	    reset_volumes();
        _load_sla_shells();
        _update_sla_shells_outside_state();
        _set_warning_notification_if_needed(EWarning::SlaSupportsOutside);
    }
}

void GLCanvas3D::bind_event_handlers()
{
    if (m_canvas != nullptr) {
        m_canvas->Bind(wxEVT_SIZE, &GLCanvas3D::on_size, this);
        m_canvas->Bind(wxEVT_IDLE, &GLCanvas3D::on_idle, this);
        m_canvas->Bind(wxEVT_CHAR, &GLCanvas3D::on_char, this);
        m_canvas->Bind(wxEVT_KEY_DOWN, &GLCanvas3D::on_key, this);
        m_canvas->Bind(wxEVT_KEY_UP, &GLCanvas3D::on_key, this);
        m_canvas->Bind(wxEVT_MOUSEWHEEL, &GLCanvas3D::on_mouse_wheel, this);
        m_canvas->Bind(wxEVT_MOUSE_CAPTURE_LOST, &GLCanvas3D::on_workspace_capture_lost, this);
        m_canvas->Bind(wxEVT_TIMER, &GLCanvas3D::on_timer, this);
        m_canvas->Bind(EVT_GLCANVAS_RENDER_TIMER, &GLCanvas3D::on_render_timer, this);
        m_toolbar_highlighter.set_timer_owner(m_canvas, 0);
        m_canvas->Bind(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, [this](wxTimerEvent&) { m_toolbar_highlighter.blink(); });
        m_gizmo_highlighter.set_timer_owner(m_canvas, 0);
        m_canvas->Bind(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, [this](wxTimerEvent&) { m_gizmo_highlighter.blink(); });
        m_canvas->Bind(wxEVT_LEFT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MOTION, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_ENTER_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEAVE_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_LEFT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_MIDDLE_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_RIGHT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Bind(wxEVT_PAINT, &GLCanvas3D::on_paint, this);
        m_canvas->Bind(wxEVT_SET_FOCUS, &GLCanvas3D::on_set_focus, this);
        m_canvas->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& evt) {
                m_select_all_sequence.reset();
                // Losing focus cancels a workspace gesture. Its rollback moves beds, edits the
                // undo history, releases capture and refreshes the plater, so it runs after the
                // focus change rather than inside it. Capture loss still cancels at once.
                if ((m_workspace_gesture.kind() != WorkspaceGesture::Kind::None || !m_stage_action_pressed.empty()) &&
                    !std::exchange(m_workspace_drag_cancel_pending, true)) {
                    wxWeakRef<wxGLCanvas> weak(m_canvas);
                    m_canvas->CallAfter([weak] {
                        if (!weak || wxGetApp().is_closing()) return;
                        auto* plater = wxGetApp().plater();
                        auto* canvas = plater ? plater->get_view3D_canvas3D() : nullptr;
                        if (canvas && canvas->get_wxglcanvas() == weak.get())
                            canvas->_finish_cancelled_workspace_drag();
                    });
                }
                if (_is_shown_on_screen())
                    ImGuiWrapper::cancel_mouse_drag();
                // The key-up that would commit a keyboard edit goes to whatever took the focus.
                if (m_selection_edit.kind != SelectionEdit::None)
                    finish_selection_edit();
                release_held_modifiers();
                wxGetApp().imgui()->forget_key_claims();
#ifdef __APPLE__
                // ImGuiWrapper stops updating the view once it is no longer the IME target.
                if (ImGui::GetIO().ImeWindowHandle == m_canvas->GetHandle()) {
                    mac_ime_set_active(m_canvas->GetHandle(), false);
                    ImGui::GetIO().ImeWindowHandle = nullptr;
                }
#endif
                ImGui::SetWindowFocus(nullptr);
                // a drag cut short never sees its button release, which would leave the reduced set drawn
                if (m_canvas_type == CanvasPreview && m_mouse.dragging && m_gcode_viewer.is_reduced_detail())
                    mouse_up_cleanup();
                // nor does the navigator's, whose flag holds for as long as the button is known to be down
                m_navigator_dragging = false;
                render();
                evt.Skip();
            });
        // ORCA If the mouse capture is lost while a button is held (Alt+Tab, dialog, lock screen), the button-up
        // never arrives and ImGui keeps the widget active. Cancel the interaction: clear the active widget
        // before releasing the buttons so the release is not taken as a click.
        m_canvas->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
                if (GImGui != nullptr) {
                    ImGui::ClearActiveID();
                    ImGuiIO& io = ImGui::GetIO();
                    for (bool& down : io.MouseDown)
                        down = false;
                }
                // a drag cut short never sees its button release, which would leave the solid model drawn
                if (m_canvas_type == CanvasPreview && m_mouse.dragging && m_gcode_viewer.is_reduced_detail())
                    mouse_up_cleanup();
                if (m_navigator_dragging) {
                    m_navigator_dragging = false;
                    m_mouse.down_on_toolbar = false;
                    m_dirty = true;
                    wxWakeUpIdle();
                }
                render();
            });
        m_event_handlers_bound = true;

        m_canvas->Bind(wxEVT_GESTURE_PAN, &GLCanvas3D::on_gesture, this);
        m_canvas->Bind(wxEVT_GESTURE_ZOOM, &GLCanvas3D::on_gesture, this);
        m_canvas->Bind(wxEVT_GESTURE_ROTATE, &GLCanvas3D::on_gesture, this);
        m_canvas->EnableTouchEvents(wxTOUCH_ZOOM_GESTURE | wxTOUCH_ROTATE_GESTURE);
#if __WXOSX__
        initGestures(m_canvas->GetHandle(), m_canvas); // for UIPanGestureRecognizer allowedScrollTypesMask
#endif
    }
}

void GLCanvas3D::unbind_event_handlers()
{
    if (m_canvas != nullptr && m_event_handlers_bound) {
        // A slice can switch to Preview mid-drag. Once the outgoing canvas
        // stops handling button-up it can no longer release its mouse capture.
        if (has_mouse_capture()) {
            if (m_workspace_gesture.kind() != WorkspaceGesture::Kind::None)
                _cancel_workspace_drag();
            else
                mouse_up_cleanup();
            m_rectangle_selection.stop_dragging();
            m_navigator_dragging = false;
            if (GImGui != nullptr)
                ImGuiWrapper::cancel_mouse_drag();
        }
        m_canvas->Unbind(wxEVT_SIZE, &GLCanvas3D::on_size, this);
        m_canvas->Unbind(wxEVT_IDLE, &GLCanvas3D::on_idle, this);
        m_canvas->Unbind(wxEVT_CHAR, &GLCanvas3D::on_char, this);
        m_canvas->Unbind(wxEVT_KEY_DOWN, &GLCanvas3D::on_key, this);
        m_canvas->Unbind(wxEVT_KEY_UP, &GLCanvas3D::on_key, this);
        m_canvas->Unbind(wxEVT_MOUSEWHEEL, &GLCanvas3D::on_mouse_wheel, this);
        m_canvas->Unbind(wxEVT_MOUSE_CAPTURE_LOST, &GLCanvas3D::on_workspace_capture_lost, this);
        m_canvas->Unbind(wxEVT_TIMER, &GLCanvas3D::on_timer, this);
        m_canvas->Unbind(EVT_GLCANVAS_RENDER_TIMER, &GLCanvas3D::on_render_timer, this);
        m_canvas->Unbind(wxEVT_LEFT_DOWN, &GLCanvas3D::on_mouse, this);
		m_canvas->Unbind(wxEVT_LEFT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_DOWN, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_UP, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MOTION, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_ENTER_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_LEAVE_WINDOW, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_LEFT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_MIDDLE_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_RIGHT_DCLICK, &GLCanvas3D::on_mouse, this);
        m_canvas->Unbind(wxEVT_PAINT, &GLCanvas3D::on_paint, this);
        m_canvas->Unbind(wxEVT_SET_FOCUS, &GLCanvas3D::on_set_focus, this);
        m_event_handlers_bound = false;

        m_canvas->Unbind(wxEVT_GESTURE_PAN, &GLCanvas3D::on_gesture, this);
        m_canvas->Unbind(wxEVT_GESTURE_ZOOM, &GLCanvas3D::on_gesture, this);
        m_canvas->Unbind(wxEVT_GESTURE_ROTATE, &GLCanvas3D::on_gesture, this);
#if __WXOSX__
        initGestures(m_canvas->GetHandle(), nullptr);
#endif
    }
}

void GLCanvas3D::on_idle(wxIdleEvent& evt)
{
    if (!m_initialized || m_benchmarking)
        return;

    // Toolbar states, notifications and ImGui's own layout settling only touch the overlay.
    m_overlay_dirty |= m_main_toolbar.update_items_state();
    //BBS: GUI refactor: GLToolbar
    m_overlay_dirty |= m_assemble_view_toolbar.update_items_state();
    // BBS
    //m_dirty |= wxGetApp().plater()->get_view_toolbar().update_items_state();
    m_overlay_dirty |= collapse_toolbar().update_items_state();
    // apply() DRAINS the 3D-mouse queue, so only the canvas actually on screen may call it: a
    // hidden canvas renders nothing, so the motion it swallowed moves the shared camera without
    // ever being drawn and the next visible frame jumps several states at once.
    bool mouse3d_controller_applied = _is_shown_on_screen()
        && wxGetApp().plater()->get_mouse3d_controller().apply(wxGetApp().plater()->get_camera());
    m_dirty |= mouse3d_controller_applied;
    m_overlay_dirty |= wxGetApp().plater()->get_notification_manager()->update_notifications(*this);
    auto gizmo = wxGetApp().plater()->get_view3D_canvas3D()->get_gizmos_manager().get_current();
    if (gizmo != nullptr) m_dirty |= gizmo->update_items_state();
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    // ImGuiWrapper::m_requires_extra_frame may have been set by a render made outside of the OnIdle mechanism
    bool imgui_requires_extra_frame = wxGetApp().imgui()->requires_extra_frame();
    m_overlay_dirty |= imgui_requires_extra_frame;
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    m_dirty |= GLTexture::Compressor::has_compressed_texture_to_refresh();
    // the render timer only wakes the idle loop; the frame that puts the preview's toolpaths back
    // after a wheel burst has to be asked for here, once the settle time is really up
    if (m_preview_settle_pending) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= m_preview_interaction_until) {
            m_preview_settle_pending = false;
            m_dirty = true;
        }
        else // the timer fired early
            schedule_extra_frame(static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(m_preview_interaction_until - now).count()) + 1);
    }

    if (!m_dirty && !m_overlay_dirty)
        return;

#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    // this needs to be done here.
    // during the render launched by the refresh the value may be set again
    wxGetApp().imgui()->reset_requires_extra_frame();
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT

    const int fps_cap = _get_effective_fps_cap();
    if (fps_cap > 0) {
        const auto now = std::chrono::steady_clock::now();
        const auto min_frame_time = std::chrono::duration<double>(1.0 / static_cast<double>(fps_cap));
        const auto elapsed = now - m_last_frame_start_time;
        if (elapsed < min_frame_time) {
            const int wait_ms = std::max(1, static_cast<int>(std::ceil(std::chrono::duration<double, std::milli>(min_frame_time - elapsed).count())));
            schedule_extra_frame(wait_ms);
            evt.RequestMore();
            return;
        }

        // Pace by frame-start interval so rendering time is part of the target budget.
        m_last_frame_start_time = now;
    }

    // Read and cleared before the render; a request made during it is left for the next frame.
    const bool scene_dirty = m_dirty;
    m_dirty = false;
    m_overlay_dirty = false;
    _refresh_if_shown_on_screen(scene_dirty);

    if (m_extra_frame_requested || mouse3d_controller_applied) {
        m_dirty = true;
        m_extra_frame_requested = false;
    }

    if (m_dirty)
        evt.RequestMore();
#if ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
    else if (imgui_requires_extra_frame || wxGetApp().imgui()->requires_extra_frame()) {
        // ImGui settling a window or fading a tooltip.
        m_overlay_dirty = true;
        evt.RequestMore();
    }
#endif // ENABLE_ENHANCED_IMGUI_SLIDER_FLOAT
}

void GLCanvas3D::on_char(wxKeyEvent& evt)
{
    if (!m_initialized)
        return;

    // see include/wx/defs.h enum wxKeyCode
    int keyCode = evt.GetKeyCode();

    auto       imgui         = wxGetApp().imgui();
    const bool imgui_claimed = imgui->claim_key_event(evt);
    if (imgui->update_key_data(evt) || imgui_claimed)
        render();
    if (imgui_claimed)
        return;

    // Design tab: Delete, Esc, Ctrl+Z/Y and F are NOT handled here. DesignPanel's CHAR_HOOK owns
    // them (one route per key, whatever holds focus) and only lets a key through to this canvas
    // when an in-canvas value field is open -- which is exactly when Backspace must edit the
    // number rather than delete the geometry it measures.

    //BBS: add orient deactivate logic
    if (keyCode == WXK_ESCAPE
        && (_deactivate_arrange_menu() || _deactivate_orient_menu()))
        return;

    // Esc first closes an open toolbar group's list.
    if (keyCode == WXK_ESCAPE && m_main_toolbar.close_group_list()) {
        set_as_dirty();
        return;
    }

    if (m_gizmos.on_char(evt))
        return;

    if (const KeyChord chord = KeyChord::from_event(evt); chord.is_punctuation() && handle_shortcut(chord))
        return;

    if (evt.HasModifiers()) {
        evt.Skip();
        return;
    }

    auto obj_list = wxGetApp().obj_list();
    switch (keyCode)
    {
    case WXK_ESCAPE: {
        // Escape clears objects first; the plate selection goes only once no object is selected.
        if (m_selection.is_empty())
            wxGetApp().plater()->get_partplate_list().clear_workspace_selection();
        m_dirty = true;
        deselect_all();
        break;
    }

    // BBS: use keypad to change extruder
    case '1': {
        if (!m_timer_set_color.IsRunning()) {
            m_timer_set_color.StartOnce(500);
            break;
        }
    }
    case '0':   //Color logic for material 10
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9': {
        if (m_timer_set_color.IsRunning()) {
            if (keyCode < '7')  keyCode += 10;
            m_timer_set_color.Stop();
        }
        if (m_gizmos.get_current_type() != GLGizmosManager::MmSegmentation)
            obj_list->set_extruder_for_selected_items(keyCode - '0');
        break;
    }
    default:  { evt.Skip(); break; }
    }
}

bool GLCanvas3D::handle_forwarded_shortcut(const KeyChord& chord, bool repeat)
{
    m_key_down = { chord.key, repeat };
    return handle_shortcut(chord);
}

bool GLCanvas3D::handle_shortcut(const KeyChord& chord)
{
    const ShortcutContext                       context = m_canvas_type == CanvasPreview ? ShortcutContext::Preview : ShortcutContext::Plater;
    const std::optional<ShortcutRegistry::Match> match   = wxGetApp().shortcuts().match(context, chord);
    if (!match.has_value()) {
        if (chord.valid()) m_select_all_sequence.reset();
        return false;
    }
    const Shortcut shortcut = match->shortcut;
    if (shortcut != Shortcut::SelectAll) m_select_all_sequence.reset();
    const int      held     = match->step_modifiers;
    if (m_key_down.repeat && !shortcut_info(shortcut).repeatable)
        return true;

    const bool painting = dynamic_cast<GLGizmoPainterBase*>(m_gizmos.get_current()) != nullptr;
    const bool can_edit = m_canvas_type == CanvasView3D || m_canvas_type == CanvasAssembleView;
    auto edit_selection = [this](SelectionEdit::Kind kind, const Vec3d& direction) {
        if (!m_gizmos.is_enabled() || m_selection.is_empty() || m_canvas_type == CanvasAssembleView)
            return false;
        m_selection_edit.kind      = kind;
        m_selection_edit.key       = m_key_down.code;
        m_selection_edit.direction = direction;
        return true;
    };
    auto move_selection = [&](const Vec3d& direction) {
        if (edit_selection(SelectionEdit::Move, direction))
            apply_selection_move((held & wxMOD_SHIFT) != 0, (held & wxMOD_CONTROL) != 0);
    };
    auto rotate_selection = [&](double angle_z_rad) {
        if (edit_selection(SelectionEdit::Rotate, Vec3d::UnitZ()))
            apply_selection_rotate(angle_z_rad);
    };
    auto step_slider = [this, held](auto&& step) {
        IMSlider* layers = get_gcode_viewer().get_layers_slider();
        IMSlider* moves  = get_gcode_viewer().get_moves_slider();
        step(layers, moves, held != 0 ? 5 : 1);
        if (layers->is_dirty() && layers->is_one_layer())
            layers->SetLowerValue(layers->GetHigherValue());
        m_dirty = true;
    };

    switch (shortcut) {
    // Orca: the variable layer height tool works on several objects, so selecting all the plate's stays
    // available in it, though not while a profile is painted. All the plates' would mix their layers.
    case Shortcut::SelectAll:
        select_all_from_shortcut(m_key_down.timestamp);
        break;
    case Shortcut::SelectAllPlates:
        if (!painting && !m_layers_editing.is_enabled())
            post_event(SimpleEvent(EVT_GLCANVAS_SELECT_ALL));
        break;
    case Shortcut::Copy:  if (!painting) post_event(SimpleEvent(EVT_GLTOOLBAR_COPY)); break;
    case Shortcut::Paste: if (!painting) post_event(SimpleEvent(EVT_GLTOOLBAR_PASTE)); break;
    case Shortcut::Cut:   if (!painting) post_event(SimpleEvent(EVT_GLTOOLBAR_CUT)); break;
    case Shortcut::Undo:  if (can_edit) post_event(SimpleEvent(EVT_GLCANVAS_UNDO)); break;
    case Shortcut::Redo:  if (can_edit) post_event(SimpleEvent(EVT_GLCANVAS_REDO)); break;
    case Shortcut::DeleteSelected:
        if (!m_gizmos.on_delete_key())
            post_event(SimpleEvent(EVT_GLTOOLBAR_DELETE));
        break;
    case Shortcut::DeleteAll:      post_event(SimpleEvent(EVT_GLTOOLBAR_DELETE_ALL)); break;
    case Shortcut::CloneSelected:  post_event(SimpleEvent(EVT_GLTOOLBAR_CLONE)); break;
    case Shortcut::AddInstance:    post_event(Event<int>(EVT_GLCANVAS_INCREASE_INSTANCES, +1)); break;
    case Shortcut::RemoveInstance: post_event(Event<int>(EVT_GLCANVAS_INCREASE_INSTANCES, -1)); break;
    case Shortcut::TogglePrintable: post_event(SimpleEvent(EVT_GLCANVAS_PRINTABLE)); break;
    case Shortcut::ReloadFromDisk:
        // Only where the context menu offers it: the 3D view's selection, with no gizmo open.
        if (m_canvas_type == CanvasView3D && !m_gizmos.is_running() && wxGetApp().plater()->can_reload_from_disk())
            wxGetApp().plater()->reload_from_disk();
        break;
    case Shortcut::Arrange:
        if (!m_gizmos.is_running())
            post_event(SimpleEvent(EVT_GLCANVAS_ARRANGE));
        break;
    case Shortcut::ArrangePlate:
        if (!m_gizmos.is_running())
            post_event(SimpleEvent(EVT_GLCANVAS_ARRANGE_PARTPLATE));
        break;
    case Shortcut::Orient:       post_event(SimpleEvent(EVT_GLCANVAS_ORIENT)); break;
    case Shortcut::OrientPlate:  post_event(SimpleEvent(EVT_GLCANVAS_ORIENT_PARTPLATE)); break;
    case Shortcut::RotateSelectionLeft:  rotate_selection(0.25 * M_PI); break;
    case Shortcut::RotateSelectionRight: rotate_selection(-0.25 * M_PI); break;
    case Shortcut::MoveSelectionLeft:  move_selection(-Vec3d::UnitX()); break;
    case Shortcut::MoveSelectionRight: move_selection(Vec3d::UnitX()); break;
    case Shortcut::MoveSelectionUp:    move_selection(Vec3d::UnitY()); break;
    case Shortcut::MoveSelectionDown:  move_selection(-Vec3d::UnitY()); break;
    case Shortcut::ZoomIn:  _update_camera_zoom(1.0); break;
    case Shortcut::ZoomOut: _update_camera_zoom(-1.0); break;
    case Shortcut::SwitchView: post_event(SimpleEvent(EVT_GLCANVAS_TAB)); break;
    case Shortcut::CollapseSidebar:
        if (!wxGetApp().is_gcode_viewer())
            post_event(SimpleEvent(EVT_GLCANVAS_COLLAPSE_SIDEBAR));
        break;
    case Shortcut::ShowWireframe:
        wxGetApp().plater()->toggle_show_wireframe();
        m_dirty = true;
        break;
    case Shortcut::Mouse3DSettings: {
        Mouse3DController& controller = wxGetApp().plater()->get_mouse3d_controller();
        if (controller.can_show_settings_dialog()) {
            controller.show_settings_dialog(!controller.is_settings_dialog_shown());
            m_dirty = true;
        }
        break;
    }
    case Shortcut::ReloadDevicePage:
        if (wxGetApp().mainframe->is_printer_view())
            wxGetApp().mainframe->load_printer_url();
        break;
    case Shortcut::KeyboardShortcuts: post_event(SimpleEvent(EVT_GLCANVAS_QUESTION_MARK)); break;
    case Shortcut::ToggleGcodeWindow:
        wxGetApp().toggle_show_gcode_window();
        m_dirty = true;
        request_extra_frame();
        break;
    case Shortcut::ToggleFocusMode:
        toggle_focus_mode();
        break;
    case Shortcut::ToggleOneLayerMode:
        get_gcode_viewer().get_layers_slider()->switch_one_layer_mode();
        m_dirty = true;
        break;
    case Shortcut::ToggleBeltRawGcode:
        // Same state as the canvas view menu item. The designed-view back-transform is
        // baked into the toolpaths at load time, so the preview is re-converted.
        if (m_gcode_viewer.is_belt_view()) {
            m_gcode_viewer.toggle_belt_show_designed();
            if (Plater* plater = wxGetApp().plater())
                plater->refresh_belt_view();
            m_dirty = true;
        }
        break;
    case Shortcut::GoToLayer:
        if (!m_gizmos.is_enabled()) {
            get_gcode_viewer().get_layers_slider()->show_go_to_layer(true);
            m_dirty = true;
        }
        break;
    case Shortcut::LayerSliderUp:
    case Shortcut::LayerSliderDown:
        step_slider([up = shortcut == Shortcut::LayerSliderUp](IMSlider* layers, IMSlider* moves, int increment) {
            const int delta = up ? increment : -increment;
            if (layers->GetSelection() == ssHigher) {
                layers->SetHigherValue(layers->GetHigherValue() + delta);
                moves->SetHigherValue(moves->GetMaxValue());
            }
            else if (layers->GetSelection() == ssLower)
                layers->SetLowerValue(layers->GetLowerValue() + delta);
        });
        break;
    case Shortcut::MovesSliderLeft:
        step_slider([](IMSlider* layers, IMSlider* moves, int increment) {
            if (moves->GetHigherValue() == moves->GetMinValue() && layers->GetHigherValue() > layers->GetMinValue()) {
                layers->SetHigherValue(layers->GetHigherValue() - 1);
                moves->SetHigherValue(moves->GetMaxValue());
            }
            else
                moves->SetHigherValue(moves->GetHigherValue() - increment);
        });
        break;
    case Shortcut::MovesSliderRight:
        step_slider([](IMSlider* layers, IMSlider* moves, int increment) {
            if (moves->GetHigherValue() == moves->GetMaxValue() && layers->GetHigherValue() < layers->GetMaxValue()) {
                layers->SetHigherValue(layers->GetHigherValue() + 1);
                moves->SetHigherValue(moves->GetMinValue());
            }
            else
                moves->SetHigherValue(moves->GetHigherValue() + increment);
        });
        break;
    case Shortcut::MovesSliderStart:
    case Shortcut::MovesSliderEnd:
        step_slider([start = shortcut == Shortcut::MovesSliderStart](IMSlider*, IMSlider* moves, int) {
            moves->SetHigherValue(start ? moves->GetMinValue() : moves->GetMaxValue());
            moves->set_as_dirty();
        });
        break;
    default:
        if (!m_gizmos.open_gizmo_by_shortcut(shortcut))
            return false;
        m_dirty = true;
        break;
    }
    return true;
}

void GLCanvas3D::apply_selection_move(bool slow, bool camera_space)
{
    m_selection.setup_cache();
    const double multiplier = slow ? 1.0 : 10.0;

    Vec3d displacement;
    if (camera_space) {
        Eigen::Matrix<double, 3, 3, Eigen::DontAlign> inv_view_3x3 = wxGetApp().plater()->get_camera().get_view_matrix().inverse().matrix().block(0, 0, 3, 3);
        displacement = multiplier * (inv_view_3x3 * m_selection_edit.direction);
        displacement.z() = 0.0;
    }
    else
        displacement = multiplier * m_selection_edit.direction;

    TransformationType trafo_type;
    trafo_type.set_relative();
    m_selection.translate(displacement, trafo_type);
    m_dirty = true;
}

void GLCanvas3D::apply_selection_rotate(double angle_z_rad)
{
    m_selection.setup_cache();
    m_selection.rotate(angle_z_rad * m_selection_edit.direction, TransformationType(TransformationType::World_Relative_Joint));
    m_dirty = true;
}

void GLCanvas3D::finish_selection_edit()
{
    const SelectionEdit::Kind kind = m_selection_edit.kind;
    m_selection_edit.kind          = SelectionEdit::None;
    if (kind == SelectionEdit::Move)
        do_move(L("Tool move"));
    else
        do_rotate(L("Tool Rotate"));
    m_gizmos.update_data();
    // Let the plater know that the dragging finished, so a delayed refresh
    // of the scene with the background processing data should be performed.
    post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
    // updates camera target constraints
    refresh_camera_scene_box();
    m_dirty = true;
}

// Keys held since their last key-up, shared by every canvas because a shortcut can move the
// focus, and with it the key-up, to another one.
static std::set<int> s_keys_down;

static bool key_repeats(const wxKeyEvent& event)
{
#if defined(__WXOSX__) || defined(__WXMSW__)
    // Cocoa can omit key-up while Command is held. A second physical tap is
    // still a fresh press; the native repeat flag distinguishes it from a hold.
    return event.IsAutoRepeat();
#else
    const int key = event.GetKeyCode();
    for (auto it = s_keys_down.begin(); it != s_keys_down.end();)   // drops keys released while no canvas had the focus
        it = Slic3r::GUI::get_key_state(wxKeyCode(*it)) ? std::next(it) : s_keys_down.erase(it);
    return !s_keys_down.insert(key).second;
#endif
}

static void key_released(int key) { s_keys_down.erase(key); }

void GLCanvas3D::release_held_modifiers()
{
    for (const int key : { WXK_SHIFT, WXK_CONTROL, WXK_ALT }) {
        if (s_keys_down.count(key) == 0)
            continue;
        wxKeyEvent release(wxEVT_KEY_UP);
        release.m_keyCode = key;
        on_key(release);
    }
}

void GLCanvas3D::on_key(wxKeyEvent& evt)
{
#ifdef __APPLE__
    // A key the input method used for a composition must not also edit the text field: Esc would revert
    // it, Backspace delete a character, Enter add a line.
    if (evt.GetEventType() == wxEVT_KEY_DOWN && mac_ime_owns_key(m_canvas->GetHandle()))
        return;
#endif

    auto       imgui         = wxGetApp().imgui();
    const int  keyCode       = evt.GetKeyCode();
    const bool imgui_claimed = imgui->claim_key_event(evt);
    if (evt.GetEventType() == wxEVT_KEY_DOWN && keyCode == WXK_ESCAPE &&
        (m_workspace_gesture.kind() != WorkspaceGesture::Kind::None || !m_stage_action_pressed.empty())) {
        _cancel_workspace_drag();
        return;
    }
    if (evt.GetEventType() == wxEVT_KEY_DOWN)
        m_key_down = { keyCode, key_repeats(evt), evt.GetTimestamp() };
    else if (evt.GetEventType() == wxEVT_KEY_UP)
        key_released(keyCode);
    const bool alt_wheel_released = evt.GetEventType() == wxEVT_KEY_UP && keyCode == WXK_ALT && std::exchange(m_alt_wheel_used, false);

    // ImGui closes a popup on Esc only through keyboard navigation, which is off.
    if (imgui_claimed && evt.GetEventType() == wxEVT_KEY_DOWN && keyCode == WXK_ESCAPE)
        imgui->close_top_popup();
    if (imgui->update_key_data(evt) || imgui_claimed)
        render();
    if (!imgui_claimed)
    {
        // Before the gizmos and the selection, which Esc also closes.
        if (evt.GetEventType() == wxEVT_KEY_DOWN && keyCode == WXK_ESCAPE &&
            (std::exchange(m_section_view->panel_open, false) || m_center_of_mass.hide_details(*this))) {
            _set_overlay_as_dirty();
            return;
        }
        if (!m_gizmos.on_key(evt)) {
            if (evt.GetEventType() == wxEVT_KEY_UP) {
                if (evt.ShiftDown() && evt.ControlDown() && keyCode == WXK_SPACE) {
#if !BBL_RELEASE_TO_PUBLIC
                    wxGetApp().plater()->toggle_render_statistic_dialog();
                    m_dirty = true;
#endif
                }
                else if (keyCode == WXK_SHIFT) {
                    if (m_picking_enabled && m_rectangle_selection.is_dragging()) {
                        _update_selection_from_hover();
                        m_rectangle_selection.stop_dragging();
                        m_mouse.ignore_left_up = true;
                        m_dirty = true;
                    }
                    else if (m_is_touchpad_navigation && m_mouse.drag.camera_pan_anchor.has_value())
                        mouse_up_cleanup();
//                    set_cursor(Standard);
                }
                else if (keyCode == WXK_ALT) {
                    if (m_picking_enabled && m_rectangle_selection.is_dragging()) {
                        _update_selection_from_hover();
                        m_rectangle_selection.stop_dragging();
                        m_mouse.ignore_left_up = true;
                        m_dirty = true;
                    }
                    // Orbit stores its last pointer position in the 3D slot. A pan or a new button press sets the 2D slot.
                    else if (m_is_touchpad_navigation && m_camera_movement && m_mouse.is_start_position_3D_defined() &&
                             !m_mouse.is_start_position_2D_defined())
                        mouse_up_cleanup();
//                    set_cursor(Standard);
                }
                else if (keyCode == WXK_CONTROL)
                    m_dirty = true;
                else if (m_selection_edit.kind != SelectionEdit::None && keyCode == m_selection_edit.key)
                    finish_selection_edit();
            }
            else if (evt.GetEventType() == wxEVT_KEY_DOWN) {
                if (handle_shortcut(KeyChord::from_event(evt)))
                    return;
                if (keyCode == WXK_SHIFT) {
                    if (m_selection_edit.kind == SelectionEdit::Move)
                        apply_selection_move(true, evt.CmdDown());

                    if (m_picking_enabled /*&& (m_gizmos.get_current_type() != GLGizmosManager::SlaSupports)*/)
                    {
                        m_mouse.ignore_left_up = false;
//                        set_cursor(Cross);
                    }
                }
                else if (keyCode == WXK_ALT) {
                    if (m_picking_enabled /*&& (m_gizmos.get_current_type() != GLGizmosManager::SlaSupports)*/)
                    {
                        m_mouse.ignore_left_up = false;
//                        set_cursor(Cross);
                    }
                }
                else if (keyCode == WXK_CONTROL)
                    m_dirty = true;
            }
        }
        else return;
    }

    if (keyCode != WXK_TAB
        && keyCode != WXK_LEFT
        && keyCode != WXK_UP
        && keyCode != WXK_RIGHT
        && keyCode != WXK_DOWN
        && !alt_wheel_released) {
        evt.Skip();   // Needed to have EVT_CHAR generated as well
    }
}

void GLCanvas3D::on_mouse_wheel(wxMouseEvent& evt)
{
#ifdef WIN32
    // Try to filter out spurious mouse wheel events comming from 3D mouse.
    if (wxGetApp().plater()->get_mouse3d_controller().process_mouse_wheel())
        return;
#endif

    if (!m_initialized)
        return;

    // Ignore the wheel events if the middle button is pressed.
    if (evt.MiddleIsDown())
        return;

    m_alt_wheel_used |= evt.AltDown();

#if ENABLE_RETINA_GL
    const float scale = m_retina_helper->get_scale_factor();
    evt.SetX(evt.GetX() * scale);
    evt.SetY(evt.GetY() * scale);
#endif

    // A marker's details move with the view, so zooming can bring them under the mouse, where the wheel keeps zooming.
    if (wxGetApp().imgui()->update_mouse_data(evt) && !m_center_of_mass.details_hovered()) {
        const ImGuiWindow* hovered = GImGui != nullptr ? GImGui->HoveredWindow : nullptr;
        const ImGuiWindow* root = hovered != nullptr ? hovered->RootWindow : nullptr;
        if (m_canvas_type == CanvasPreview && root != nullptr &&
            (root == ImGui::FindWindowByName("Preview plates") ||
             root == ImGui::FindWindowByName("Legend") ||
             root == ImGui::FindWindowByName("###PreviewCodeDrawer"))) {
            // Coalesce trackpad events at the normal frame rate and reuse the 3D scene.
            // These panels scroll independently of the toolpaths and layer range. Drawing
            // the whole slice here for every wheel event defeats source-list virtualization.
            _set_overlay_as_dirty();
            wxWakeUpIdle();
            return;
        }
        if (m_canvas_type == CanvasPreview) {
            IMSlider* m_layers_slider = get_gcode_viewer().get_layers_slider();
            IMSlider* m_moves_slider = get_gcode_viewer().get_moves_slider();
            m_layers_slider->on_mouse_wheel(evt);
            m_moves_slider->on_mouse_wheel(evt);
        }
        render();
        m_dirty = true;
        return;
    }

    // only a wheel the panels did not take moves the camera; a wheel step is over before the next
    // frame, so it holds the preview's reduced set for a settle time
    if (m_canvas_type == CanvasPreview)
        m_preview_interaction_until = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);

#ifdef __WXMSW__
	// For some reason the Idle event is not being generated after the mouse scroll event in case of scrolling with the two fingers on the touch pad,
	// if the event is not allowed to be passed further.
    // evt.Skip() used to trigger the needed screen refresh, but it does no more. wxWakeUpIdle() seem to work now.
    wxWakeUpIdle();
#endif /* __WXMSW__ */

    // Performs layers editing updates, if enabled
    // Orca: with several objects selected, the tool shows the tallest one.
    if (is_layers_editing_enabled() && m_layers_editing.last_object_id != -1) {
        // Orca: Ctrl + wheel sets the width of the band wherever the cursor is, as it sets the brush size of the
        // painting gizmos: over an object the plain wheel zooms. On a layer thickness bar the plain wheel still does.
        // On macOS both Cmd, which the tooltip names, and Control, which the painting gizmos take.
        if (evt.CmdDown() || evt.RawControlDown() || m_layers_editing.bar_rect_contains(*this, (float)evt.GetX(), (float)evt.GetY())) {
            // Adjust the width of the selection.
            m_layers_editing.band_width = std::max(std::min(m_layers_editing.band_width * (1.0f + 0.1f * (float)evt.GetWheelRotation() / (float)evt.GetWheelDelta()), 10.0f), 1.5f);
            if (m_canvas != nullptr)
                m_canvas->Refresh();

            return;
        }
    }

    // Inform gizmos about the event so they have the opportunity to react.
    if (m_gizmos.on_mouse_wheel(evt))
        return;

    if (evt.AltDown()) {
        set_section_view_ratio(get_section_view_ratio() + (evt.GetWheelRotation() < 0 ? -0.01 : 0.01));
        return;
    }

    if (m_canvas_type == CanvasAssembleView && evt.CmdDown()) {
        float rotation = (float)evt.GetWheelRotation() / (float)evt.GetWheelDelta();
        m_explosion_ratio = rotation < 0.f
            ? std::max(1., m_explosion_ratio - 0.01)
            : std::min(3., m_explosion_ratio + 0.01);
        if (m_explosion_ratio != GLVolume::explosion_ratio) {
            for (GLVolume* volume : m_volumes.volumes) {
                volume->set_bounding_boxes_as_dirty();
            }
            GLVolume::explosion_ratio = m_explosion_ratio;
        }
        return;
    }
    // Calculate the zoom delta and apply it to the current zoom factor
    double direction_factor = wxGetApp().app_config->get_bool("reverse_mouse_wheel_zoom") ? -1.0 : 1.0;
    auto delta = direction_factor * (double)evt.GetWheelRotation() / (double)evt.GetWheelDelta();
    bool zoom_to_mouse = wxGetApp().app_config->get("zoom_to_mouse") == "true";
    if (!zoom_to_mouse) {// zoom to center
        _update_camera_zoom(delta);
    }
    else {
        auto cnv_size = get_canvas_size();
        float z{0.f};
        auto screen_center_3d_pos = _mouse_to_3d({ cnv_size.get_width() * 0.5, cnv_size.get_height() * 0.5 }, &z);
        auto mouse_3d_pos = _mouse_to_3d({evt.GetX(), evt.GetY()}, &z);
        Vec3d displacement = mouse_3d_pos - screen_center_3d_pos;

        wxGetApp().plater()->get_camera().translate(displacement);
        auto origin_zoom = wxGetApp().plater()->get_camera().get_zoom();
        _update_camera_zoom(delta);
        auto new_zoom = wxGetApp().plater()->get_camera().get_zoom();
        wxGetApp().plater()->get_camera().translate((-displacement) / (new_zoom / origin_zoom));
    }
}

void GLCanvas3D::on_timer(wxTimerEvent& evt)
{
    if (m_layers_editing.state == LayersEditing::Editing)
        _perform_layer_editing_action();
}

void GLCanvas3D::on_render_timer(wxTimerEvent& evt)
{
    // no need to wake up idle
    // right after this event, idle event is fired
    // m_dirty = true;
    // wxWakeUpIdle();
}

void GLCanvas3D::on_set_color_timer(wxTimerEvent& evt)
{
    auto obj_list = wxGetApp().obj_list();
    if (m_gizmos.get_current_type() != GLGizmosManager::MmSegmentation)
        obj_list->set_extruder_for_selected_items(1);
    m_timer_set_color.Stop();
}

void GLCanvas3D::on_fps_overlay_timer(wxTimerEvent& evt)
{
    m_fps_overlay_tick = true;
    _set_overlay_as_dirty();
    wxWakeUpIdle();
}

void GLCanvas3D::on_toolbar_style_timer(wxTimerEvent&)
{
    if (!wxTheApp || wxGetApp().is_closing() || !m_initialized || m_benchmarking ||
        m_canvas_type != CanvasView3D || m_design_canvas || !m_canvas || !m_canvas->IsShownOnScreen() ||
        is_dragging() || m_mouse.dragging || m_rectangle_selection.is_dragging() ||
        m_layers_editing.state == LayersEditing::Editing || m_canvas->HasCapture())
        return;

    auto& style = DesignSystem::live_toolbar_style();
    const std::string previous_error = style.error();
    style.poll();
    if (!style.error().empty() && style.error() != previous_error)
        BOOST_LOG_TRIVIAL(warning) << "Toolbar style reload: " << style.error();
    if (m_toolbar_style_revision == style.revision()) return;
    m_toolbar_style_revision = style.revision();
    // Geometry and hit bounds use these same layout fields. GPU uploads wait
    // for the next render, where the canvas owns the current GL context.
    _check_and_update_toolbar_icon_scale();
    m_main_toolbar.set_icon_dirty();
    m_assemble_view_toolbar.set_icon_dirty();
    m_separator_toolbar.set_icon_dirty();
    m_gizmos.set_icon_dirty();
    _set_overlay_as_dirty();
    wxWakeUpIdle();
}

void GLCanvas3D::schedule_extra_frame(int milliseconds)
{
    // Schedule idle event right now
    if (milliseconds == 0)
    {
        // We want to wakeup idle event but most likely this is call inside render cycle so we need to wait
        if (m_in_render)
            milliseconds = 33;
        else {
            m_dirty = true;
            wxWakeUpIdle();
            return;
        }
    }
    int remaining_time = m_render_timer.GetInterval();
    // Timer is not running
    if (!m_render_timer.IsRunning()) {
        m_render_timer.StartOnce(milliseconds);
    // Timer is running - restart only if new period is shorter than remaining period
    } else {
        if (milliseconds + 20 < remaining_time) {
            m_render_timer.Stop();
            m_render_timer.StartOnce(milliseconds);
        }
    }
}

#ifndef NDEBUG
// #define SLIC3R_DEBUG_MOUSE_EVENTS
#endif

#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
std::string format_mouse_event_debug_message(const wxMouseEvent &evt)
{
	static int idx = 0;
	char buf[2048];
	std::string out;
	sprintf(buf, "Mouse Event %d - ", idx ++);
	out = buf;

	if (evt.Entering())
		out += "Entering ";
	if (evt.Leaving())
		out += "Leaving ";
	if (evt.Dragging())
		out += "Dragging ";
	if (evt.Moving())
		out += "Moving ";
	if (evt.Magnify())
		out += "Magnify ";
	if (evt.LeftDown())
		out += "LeftDown ";
	if (evt.LeftUp())
		out += "LeftUp ";
	if (evt.LeftDClick())
		out += "LeftDClick ";
	if (evt.MiddleDown())
		out += "MiddleDown ";
	if (evt.MiddleUp())
		out += "MiddleUp ";
	if (evt.MiddleDClick())
		out += "MiddleDClick ";
	if (evt.RightDown())
		out += "RightDown ";
	if (evt.RightUp())
		out += "RightUp ";
	if (evt.RightDClick())
		out += "RightDClick ";
    if (evt.AltDown())
        out += "AltDown ";
    if (evt.ShiftDown())
        out += "ShiftDown ";
    if (evt.ControlDown())
        out += "ControlDown ";

	sprintf(buf, "(%d, %d)", evt.GetX(), evt.GetY());
	out += buf;
	return out;
}
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */

void GLCanvas3D::on_gesture(wxGestureEvent &evt)
{
    if (!m_initialized || !_set_current())
        return;

    auto & camera = wxGetApp().plater()->get_camera();
    if (evt.GetEventType() == wxEVT_GESTURE_PAN) {
        // Orca: Gesture coordinates must use framebuffer pixels, and one stable world-space
        // anchor must be retained for the complete gesture to prevent perspective drift.
        const auto p = evt.GetPosition();
        auto d = static_cast<wxPanGestureEvent&>(evt).GetDelta();
        Vec2d screen_position(p.x, p.y);
        Vec2d screen_delta(d.x, d.y);
        apply_retina_scale(screen_position);
        apply_retina_scale(screen_delta);
        if (evt.IsGestureStart() || !m_gesture_pan_anchor.has_value())
            m_gesture_pan_anchor = get_camera_pan_anchor(camera, ECameraNavigationType::Gesture,
                screen_position - screen_delta);
        pan_camera(camera, screen_delta, *m_gesture_pan_anchor);
        if (evt.IsGestureEnd())
            m_gesture_pan_anchor.reset();
    } else if (evt.GetEventType() == wxEVT_GESTURE_ZOOM) {
        static float zoom_start = 1;
        if (evt.IsGestureStart())
            zoom_start = camera.get_zoom();
        camera.set_zoom(zoom_start * static_cast<wxZoomGestureEvent&>(evt).GetZoomFactor());
    } else if (evt.GetEventType() == wxEVT_GESTURE_ROTATE) {
        // Orca: Rotation starts a different navigation operation, so a previous pan anchor
        // must not be reused; rotation and pan fallbacks share the same navigation pivot.
        m_gesture_pan_anchor.reset();
        bool rotate_limit = current_printer_technology() != ptSLA;
        static double last_rotate = 0;
        if (evt.IsGestureStart())
            last_rotate = 0;
        auto rotate = static_cast<wxRotateGestureEvent&>(evt).GetRotationAngle() - last_rotate;
        last_rotate += rotate;
        const std::optional<Vec3d> rotate_target = get_camera_orbit_target(ECameraNavigationType::Gesture);
        if (rotate_target.has_value())
            camera.rotate_on_sphere_with_target(-rotate, 0, rotate_limit, *rotate_target);
        else
            camera.rotate_on_sphere(-rotate, 0, rotate_limit);
        camera.auto_type(Camera::EType::Perspective);
    }
    m_dirty = true;
}

static void queue_stage_action(wxGLCanvas* canvas, std::function<void(Plater&)> action);

std::string GLCanvas3D::_plate_drop_stage_at(const Vec2d& screen)
{
    auto& plates = wxGetApp().plater()->get_partplate_list();
    const int index = m_workspace_gesture.plate();
    if (index < 0 || index >= plates.get_plate_count()) return {};
    const auto& camera = wxGetApp().plater()->get_camera();
    const auto& viewport = camera.get_viewport();
    const auto center = plates.get_plate(index)->get_bounding_box().center().head<2>().eval();
    std::vector<Vec2d> candidates;
    if (screen.x() >= 0. && screen.y() >= m_main_toolbar.get_height() &&
        screen.x() < viewport[2] && screen.y() < viewport[3] && camera.is_looking_downward()) {
        const Linef3 ray = mouse_ray(Point(coord_t(screen.x()), coord_t(screen.y())));
        if (std::abs(ray.vector().z()) >= 1e-9) {
            const double distance = (WorkspaceStyle::chrome_z - ray.a.z()) / ray.vector().z();
            const Vec3d pointer = ray.a + distance * ray.vector();
            if (distance >= 0. && distance <= 1. && pointer.allFinite()) candidates.emplace_back(pointer.head<2>());
        }
    }
    if (center.allFinite()) candidates.emplace_back(center);
    // The grip stays under the pointer. Prefer that visible drop position, then
    // accept a bed already inside a stage even if its title is just above it.
    for (const Vec2d& point : candidates)
        for (auto stage = plates.stages().rbegin(); stage != plates.stages().rend(); ++stage) {
            const auto bounds = WorkspaceStyle::stage_display_area(plates.stage_bounds(stage->id));
            if (!bounds.defined) continue;
            if (bounds.contains(point) && plates.can_set_plates_stage(m_workspace_gesture.plates(), stage->id))
                return stage->id;
        }
    return {};
}

// ORCA true when the pressed button is the only one held, so no other drag is in progress
static bool is_only_one_button_down(const wxMouseEvent& evt)
{
    return int(evt.LeftIsDown()) + int(evt.MiddleIsDown()) + int(evt.RightIsDown()) + int(evt.Aux1IsDown()) + int(evt.Aux2IsDown()) == 1;
}
void GLCanvas3D::on_mouse(wxMouseEvent& evt)
{
    if (evt.ButtonDown() || evt.ButtonDClick()) m_select_all_sequence.reset();
    if (!m_initialized || !_set_current())
        return;

    // A focus loss cancelled the workspace gesture: finish it before this event can
    // continue or commit it. Its button release belongs to the cancelled gesture.
    if (m_workspace_drag_cancel_pending) {
        _finish_cancelled_workspace_drag();
        if (evt.ButtonUp()) return;
    }

    // BBS: single snapshot
    Plater::SingleSnapshot single(wxGetApp().plater());

#ifdef __WXMAC__
    // On macOS, the mouse key state is only present for mouse btn related events such as wxEVT_LEFT_DOWN.
    // For other events, all buttons are reported as non-pressed, such as window leaving event. This causes
    // imgui stopped responding if cursor moved out of window, such as
    // https://github.com/OrcaSlicer/OrcaSlicer/pull/14999#issuecomment-5151344759
    // We solve this by correcting the state of the event from the actual mouse state querying with `get_mouse_state()`
    // so it works like on other platforms.
    // Only fill in state the event does not carry, to preserve wx's synthetic right button for Ctrl+left.
    if (!evt.ButtonIsDown(wxMOUSE_BTN_ANY)) {
        const auto state = Slic3r::GUI::get_mouse_state();
        evt.SetLeftDown(state.LeftIsDown());
        evt.SetMiddleDown(state.MiddleIsDown());
        evt.SetRightDown(state.RightIsDown());
        evt.SetAux1Down(state.Aux1IsDown());
        evt.SetAux2Down(state.Aux2IsDown());
    }
#endif

#if ENABLE_RETINA_GL
    const float scale = m_retina_helper->get_scale_factor();
    evt.SetX(evt.GetX() * scale);
    evt.SetY(evt.GetY() * scale);
#endif

    Point pos(evt.GetX(), evt.GetY());

    // A press anywhere but the open group list or its button closes the list, whichever part of the canvas takes it.
    if (evt.LeftDown() || evt.LeftDClick() || evt.RightDown()) {
        m_gizmos.close_group_list_unless_at(pos.cast<double>());
        m_main_toolbar.close_group_list_unless_at(pos.cast<double>(), *this);
    }

    // Once a plate grip owns the gesture, keep routing motion here even when
    // the cursor crosses a stage, an overlay, or leaves the original hit area.
    const auto gesture = m_workspace_gesture.kind();
    if (gesture == WorkspaceGesture::Kind::Plates || gesture == WorkspaceGesture::Kind::Held) {
        wxGetApp().imgui()->update_mouse_data(evt);
        m_mouse.position = pos.cast<double>();
        m_tooltip.set_in_imgui(false);
        auto* plater = wxGetApp().plater();
        auto& plates = plater->get_partplate_list();
        const int index = m_workspace_gesture.plate();
        if (index >= 0 && index < plates.get_plate_count() && evt.Dragging() && evt.LeftIsDown() &&
            m_mouse.is_move_threshold_met(pos) && !plater->is_background_process_slicing()) {
            if (m_workspace_gesture.update(mouse_ray(pos).intersect_plane(WorkspaceStyle::chrome_z)))
                m_mouse.dragging = true;
            m_plate_drop_stage = _plate_drop_stage_at(pos.cast<double>());
            m_dirty = true;
        }
        if (evt.LeftUp()) {
            const bool moved = m_mouse.dragging;
            const bool pending = m_workspace_gesture.update_pending();
            if (moved && index >= 0 && index < plates.get_plate_count())
                m_workspace_gesture.drop(_plate_drop_stage_at(pos.cast<double>()));
            mouse_up_cleanup();
            if (index >= 0) plater->schedule_background_process(moved || pending);
            if (moved) post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
        }
        return;
    }

    if (!m_stage_action_pressed.empty()) {
        wxGetApp().imgui()->update_mouse_data(evt);
        m_mouse.position = pos.cast<double>();
        if (evt.LeftUp()) {
            const auto* control = _workspace_stage_control_at(pos.cast<double>());
            const std::string id = m_stage_action_pressed;
            const auto kind = m_stage_action_kind;
            const bool clicked = control && control->kind == kind && control->id == id;
            mouse_up_cleanup();
            if (clicked) queue_stage_action(m_canvas, [id, kind](Plater& plater) {
                if (kind == StageControl::Rename) plater.rename_workspace_stage(id);
                else plater.show_workspace_stage_menu(id);
            });
        }
        return;
    }

    if (gesture == WorkspaceGesture::Kind::Stage || gesture == WorkspaceGesture::Kind::Resize) {
        wxGetApp().imgui()->update_mouse_data(evt);
        m_mouse.position = pos.cast<double>();
        m_tooltip.set_in_imgui(false);
        auto* plater = wxGetApp().plater();
        if (!m_workspace_gesture.blocked() && evt.Dragging() && evt.LeftIsDown() && m_mouse.is_move_threshold_met(pos) &&
            m_workspace_gesture.update(mouse_ray(pos).intersect_plane(WorkspaceStyle::chrome_z))) {
            m_mouse.dragging = true;
            m_dirty = true;
        }
        if (evt.LeftUp()) {
            const bool moved = m_mouse.dragging;
            const bool pending = m_workspace_gesture.update_pending();
            const bool resizing = gesture == WorkspaceGesture::Kind::Resize;
            mouse_up_cleanup();
            plater->schedule_background_process((moved && !resizing) || pending);
            if (moved && !resizing) post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
        }
        return;
    }

    const auto* stage_control = _workspace_stage_control_at(pos.cast<double>());
    if (evt.Moving() || evt.Leaving()) {
        const std::string id = stage_control && !evt.Leaving() ? stage_control->id : std::string();
        const auto kind = stage_control ? stage_control->kind : StageControl::Title;
        const int corner = stage_control ? stage_control->corner : -1;
        if (id != m_stage_hover_id || kind != m_stage_hover_kind || corner != m_stage_hover_corner) {
            m_stage_hover_id = id;
            m_stage_hover_kind = kind;
            m_stage_hover_corner = corner;
            m_dirty = true;
        }
    }
    // Plane controls own their press before ImGui can consume the gesture.
    if (stage_control && evt.LeftDown()) {
        auto* plater = wxGetApp().plater();
        auto& plates = plater->get_partplate_list();
        if (stage_control->kind == StageControl::Actions || stage_control->kind == StageControl::Rename) {
            m_stage_action_pressed = stage_control->id;
            m_stage_action_kind = stage_control->kind;
            m_canvas->SetFocus();
            if (!has_mouse_capture()) m_canvas->CaptureMouse();
            wxGetApp().imgui()->update_mouse_data(evt);
            return;
        }
        const bool resize = stage_control->kind == StageControl::Resize;
        const Vec3d anchor = mouse_ray(pos).intersect_plane(WorkspaceStyle::chrome_z);
        m_canvas->SetFocus();
        if (m_workspace_gesture.begin_stage(plates, m_workspace_gesture_host, stage_control->id, resize ? stage_control->corner : -1,
                anchor, plater->is_background_process_update_scheduled(), resize ? _u8L("Resize stage") : _u8L("Move stage"))) {
            m_mouse.drag.move_start_threshold_position_2D = pos;
            if (!m_workspace_gesture.blocked()) plater->suppress_background_process(true);
            if (!has_mouse_capture()) m_canvas->CaptureMouse();
            wxGetApp().imgui()->update_mouse_data(evt);
            return;
        }
    }

    if (stage_control && evt.Moving() && !evt.AltDown() && !evt.ShiftDown()) {
        wxGetApp().imgui()->update_mouse_data(evt);
        m_mouse.position = pos.cast<double>();
        m_tooltip.set_in_imgui(false);
        if (stage_control->kind == StageControl::Resize) m_tooltip.set_text(_u8L("Drag to resize this stage"));
        else if (stage_control->kind == StageControl::Actions) m_tooltip.set_text(_u8L("Stage actions"));
        else if (stage_control->kind == StageControl::Rename) m_tooltip.set_text(_u8L("Rename stage"));
        else {
            auto& plates = wxGetApp().plater()->get_partplate_list();
            const auto& stages = plates.stages();
            const auto stage = std::find_if(stages.begin(), stages.end(), [&](const WorkspaceStage& value) { return value.id == stage_control->id; });
            if (stage != stages.end()) {
                bool locked = false;
                for (int i = 0; i < plates.get_plate_count(); ++i)
                    locked |= plates.get_plate(i)->stage_id() == stage->id && plates.is_locked(i);
                m_tooltip.set_text(stage->name + "\n" + (locked ? _u8L("Unlock the plates to move this stage") : _u8L("Drag to move this stage")));
            }
        }
        _set_overlay_as_dirty();
        return;
    }
    ImGuiWrapper* imgui = wxGetApp().imgui();
    if (m_tooltip.is_in_imgui() && evt.LeftUp())
        // ignore left up events coming from imgui windows and not processed by them
        m_mouse.ignore_left_up = true;
    m_tooltip.set_in_imgui(false);

    // while a non-ImGui drag is already in progress (gizmo grabber, object move, rectangle selection, layer editing),
    // don't let ImGui/ImGuizmo claim the event just because the cursor is hovering something like the navigator cube
    // that incorrectly suppresses the active drag's tooltip and can interrupt its processing. The active drag always takes priority.
    const bool other_drag_active = m_gizmos.is_dragging() || m_mouse.dragging || m_rectangle_selection.is_dragging() || m_layers_editing.state == LayersEditing::Editing;

    // A drag that starts on a marker's details moves the view, as over empty space. Checked on the first drag event only,
    // while ImGui still hovers what was under the press. After that, m_mouse.dragging keeps the drag on the canvas.
    const bool camera_drag = evt.Dragging() && !other_drag_active && m_center_of_mass.details_pressed();
    if (camera_drag) {
        // Else the object under the details keeps a left drag from turning the view.
        m_hover_volume_idxs.clear();
        // From the press, as the canvas does, which went to the ImGui branch below and left its position in m_mouse.position.
        m_mouse.drag.start_position_2D = Point(m_mouse.position.x(), m_mouse.position.y());
        // Its release is no right click on the canvas, also when the view has not turned yet, as that takes a second drag event.
        m_mouse.ignore_right_up = true;
    }
    // A click that closes a context menu has no move before it, so ImGui may not yet hover the details.
    const bool click_on_details = (evt.ButtonDown() || evt.ButtonUp()) && m_center_of_mass.details_contain(pos.cast<double>());

    if ((imgui->update_mouse_data(evt) || click_on_details) && !other_drag_active && !camera_drag) {
        if ((evt.LeftDown() || (evt.Moving() && (evt.AltDown() || evt.ShiftDown()))) && m_canvas != nullptr)
            m_canvas->SetFocus();
        m_mouse.position = evt.Leaving() ? Vec2d(-1.0, -1.0) : pos.cast<double>();
        m_tooltip.set_in_imgui(true);

        // ORCA keep tracking mouse position while drag active and cursor not in window bounds
        const bool imgui_dragging_active = (GImGui != nullptr && ImGui::GetIO().MouseDown[0] && GImGui->ActiveId != 0) || m_navigator_dragging;
        // Any press ImGui takes must deliver its release here. ImGui clears a held button only
        // from that release, so a right or middle release outside the canvas would otherwise
        // leave the overlay owning the mouse. The release below and capture loss both end it.
        const bool imgui_press = evt.ButtonDown() || evt.ButtonDClick();
        if (!has_mouse_capture() && (imgui_dragging_active || imgui_press))
            m_canvas->CaptureMouse();

        // release capture as soon as the button goes up
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();

        // Hovering an ImGui window only changes the overlay.
        const ImGuiWindow* active_window = GImGui != nullptr ? GImGui->ActiveIdWindow : nullptr;
        const bool code_drag = m_canvas_type == CanvasPreview && evt.Dragging() && active_window != nullptr &&
            active_window->RootWindow == ImGui::FindWindowByName("###PreviewCodeDrawer");
        const bool overlay_only = (evt.Moving() || code_drag) && !m_mouse.dragging;
        // ImGui takes a press or a release only inside a frame. Motion is rendered from on_idle().
        if (evt.ButtonDown() || evt.ButtonUp() || evt.ButtonDClick())
            _render_frame(true);
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
        printf((format_mouse_event_debug_message(evt) + " - Consumed by ImGUI\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
        if (overlay_only)
            _set_overlay_as_dirty();
        else
            m_dirty = true;
        // do not return if dragging or tooltip not empty to allow for tooltip update
        // also, do not return if the mouse is moving and also is inside MM gizmo to allow update seed fill selection
        if (!m_mouse.dragging && m_tooltip.is_empty() && (m_gizmos.get_current_type() != GLGizmosManager::MmSegmentation || !evt.Moving()))
            return;
    }

    // Design tab: the interactive sketch tool owns the mouse whenever it has
    // something on screen — an active session OR committed sketch overlays that the user
    // can click to select. It runs after ImGui (so dialogs still work) but before
    // camera/toolbar/gizmo handling; on_mouse returns false for events it doesn't consume
    // (drag/orbit/wheel) so the camera keeps working over the display-only plate.
#ifdef SLIC3R_CAD
    if (m_design_sketch_tool != nullptr && m_design_sketch_tool->has_display()) {
        // Except over the sidebar collapse button, which is drawn over the sketch.
        if (collapse_toolbar().on_mouse(evt, *this)) {
            if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
                mouse_up_cleanup();
            m_mouse.set_start_position_3D_as_invalid();
            return;
        }
        if (evt.LeftDown() && m_canvas != nullptr)
            m_canvas->SetFocus();   // grab keyboard focus so Delete/keys reach this canvas
        // A Touchpad-style orbit or pan (a plain move with Alt or Shift held) is the camera's,
        // whatever the tool would make of the move. Only a drag consults the button mappings.
        const bool camera_move = evt.Moving() && (is_camera_rotate(evt, {}) || is_camera_pan(evt, {}));
        if (!camera_move && m_design_sketch_tool->on_mouse(evt, *this)) {
            m_dirty = true;
            render();   // force an immediate redraw so the sketch overlay updates live
            return;
        }
    }
#endif

#ifdef __WXMSW__
	bool on_enter_workaround = false;
    if (! evt.Entering() && ! evt.Leaving() && m_mouse.position.x() == -1.0) {
        // Workaround for SPE-832: There seems to be a mouse event sent to the window before evt.Entering()
        m_mouse.position = pos.cast<double>();
        render();
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
		printf((format_mouse_event_debug_message(evt) + " - OnEnter workaround\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
		on_enter_workaround = true;
    } else
#endif /* __WXMSW__ */
    {
#ifdef SLIC3R_DEBUG_MOUSE_EVENTS
		printf((format_mouse_event_debug_message(evt) + " - other\n").c_str());
#endif /* SLIC3R_DEBUG_MOUSE_EVENTS */
    }
    const int selected_object_idx      = m_selection.get_object_idx();
    // Orca: with several objects selected, the tool shows the tallest one.
    const int layer_editing_object_idx = is_layers_editing_enabled() ?
        (selected_object_idx != -1 ? selected_object_idx : m_layers_editing.last_object_id) : -1;
    const bool mouse_in_layer_editing  = layer_editing_object_idx != -1 && m_layers_editing.bar_rect_contains(*this, pos(0), pos(1));

    // A right click anywhere on the top toolbars, an icon, a divider or a gap between gizmos, opens their menu.
    if (evt.RightDown())
        m_mouse.menu_armed = m_canvas_type == CanvasView3D && !mouse_in_layer_editing && _is_mouse_over_top_toolbar(pos.cast<double>());
    else if (evt.RightUp() && std::exchange(m_mouse.menu_armed, false) && _is_mouse_over_top_toolbar(pos.cast<double>()))
        show_toolbar_context_menu();

    if (!mouse_in_layer_editing && m_main_toolbar.on_mouse(evt, *this)) {
        if (m_main_toolbar.is_any_item_pressed())
            m_gizmos.reset_all_states();
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }

    //BBS: GUI refactor: GLToolbar
    if (!mouse_in_layer_editing && m_assemble_view_toolbar.on_mouse(evt, *this)) {
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }

    if (!mouse_in_layer_editing && collapse_toolbar().on_mouse(evt, *this)) {
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }

    // BBS
#if 0
    if (wxGetApp().plater()->get_view_toolbar().on_mouse(evt, *this)) {
        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();
        m_mouse.set_start_position_3D_as_invalid();
        return;
    }
#endif

    for (GLVolume* volume : m_volumes.volumes) {
        volume->force_sinking_contours = false;
    }

    auto show_sinking_contours = [this]() {
        const Selection::IndicesList& idxs = m_selection.get_volume_idxs();
        for (unsigned int idx : idxs) {
            m_volumes.volumes[idx]->force_sinking_contours = true;
        }
        m_dirty = true;
    };

    // ORCA a press on toolbar empty areas must not reach the 3D scene (selection, camera, painting...).
    // Swallow it with the drags and the release that follow, wherever the mouse goes.
    if (m_mouse.down_on_toolbar) {
        const bool button_event = evt.ButtonDown() || evt.ButtonUp() || evt.ButtonDClick();
        // all buttons released, also covers a release that never reached this handler. Clears down_on_toolbar
        if (!evt.ButtonIsDown(wxMOUSE_BTN_ANY) && !evt.ButtonDown() && !evt.ButtonDClick())
            mouse_up_cleanup();
        if (button_event || evt.Dragging())
            return;
    }
    else if (!mouse_in_layer_editing && (evt.ButtonDown() || evt.ButtonDClick()) && is_only_one_button_down(evt) &&
             !m_gizmos.is_mouse_over_toolbar_icon(pos.cast<double>()) && _is_mouse_over_top_toolbar(pos.cast<double>())) {
        m_mouse.down_on_toolbar = true;
        m_mouse.set_start_position_2D_as_invalid();
        m_mouse.set_start_position_3D_as_invalid();
        if (!has_mouse_capture()) // keep getting the release when it happens outside the canvas
            m_canvas->CaptureMouse();
        return;
    }

    if (m_canvas_type == CanvasView3D && !m_design_canvas &&
        wxGetApp().plater()->get_partplate_list().independent_setups()) {
        auto* plater = wxGetApp().plater();
        auto& plates = plater->get_partplate_list();
        int handle_id = -1;
        if ((evt.LeftDown() || evt.LeftDClick()) && m_picking_enabled) {
            // A quick press may arrive before the next hover frame. Pick at the
            // press position so grabbing a title cannot fall through to orbit.
            const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
            const auto hit = m_scene_raycaster.hit(pos.cast<double>(), plater->get_camera(), &clipping_plane);
            if (hit.type == SceneRaycaster::EType::Bed && hit.is_valid() &&
                (hit.raycaster_id % PartPlate::GRABBER_COUNT == PartPlate::PLATE_DRAG_HOVER_ID ||
                 (evt.LeftDown() && evt.ShiftDown() && hit.raycaster_id % PartPlate::GRABBER_COUNT == 0)))
                handle_id = hit.raycaster_id;
        }
        if (handle_id >= 0) {
            const int index = handle_id / PartPlate::GRABBER_COUNT;
            if (evt.LeftDClick()) {
                // Activation is independent of the movement lock and group selection.
                // Consume the release too, so it cannot invoke another plate action.
                if (plater->select_plate(index) == 0) {
                    deselect_all();
                    plates.select_workspace_plate(index);
                    plater->sidebar().select_settings_scope(ProcessSettingsScope::Plate);
                }
                m_workspace_gesture.hold();
                m_canvas->SetFocus();
                m_dirty = true;
                if (!has_mouse_capture()) m_canvas->CaptureMouse();
                return;
            }
            if (evt.ShiftDown()) {
                // Selection changes neither the active printer nor the camera.
                plates.select_workspace_plate(index, true);
                deselect_all();
                m_gizmos.reset_all_states();
                m_workspace_gesture.hold();
                m_canvas->SetFocus();
                m_dirty = true;
                if (!has_mouse_capture()) m_canvas->CaptureMouse();
                return;
            }
            if (!plates.is_workspace_selected(index)) plates.select_workspace_plate(index);
            auto indices = plates.workspace_selection();
            m_dirty = true;
            if (std::any_of(indices.begin(), indices.end(), [&](int i) { return plates.is_locked(i); }) ||
                plater->is_background_process_slicing()) {
                m_workspace_gesture.hold(); // Consume a blocked handle gesture without orbiting the camera.
                if (!has_mouse_capture()) m_canvas->CaptureMouse();
                return;
            }
            // A group grip must not switch configurations just to move beds.
            if (indices.size() > 1 || plater->select_plate(index) == 0) {
                deselect_all();
                m_gizmos.reset_all_states();
                const Vec3d anchor = mouse_ray(pos).intersect_plane(WorkspaceStyle::chrome_z);
                m_canvas->SetFocus();
                std::string name = indices.size() > 1 ? _u8L("Move plates") : _u8L("Move plate");
                m_workspace_gesture.begin_plates(plates, m_workspace_gesture_host, index, std::move(indices), anchor,
                    plater->is_background_process_update_scheduled(), std::move(name));
                plater->suppress_background_process(true);
                m_mouse.drag.move_start_threshold_position_2D = pos;
                if (!has_mouse_capture()) m_canvas->CaptureMouse();
                return;
            }
            // A refused switch (a running task) still owns the grip: never orbit from a title.
            m_workspace_gesture.hold();
            if (!has_mouse_capture()) m_canvas->CaptureMouse();
            return;
        }

    }
    if (!mouse_in_layer_editing && m_gizmos.on_mouse(evt)) {
        if (m_gizmos.is_running()) {
            _deactivate_arrange_menu();
            _deactivate_orient_menu();
            _deactivate_layersediting_menu();
        }
        if (wxWindow::FindFocus() != m_canvas)
            // Grab keyboard focus for input in gizmo dialogs.
            m_canvas->SetFocus();

        if (evt.LeftDown()) {
            // Clear hover state in main toolbar
            wxMouseEvent evt2 = evt;
            evt2.SetEventType(wxEVT_MOTION);
            evt2.SetLeftDown(false);
            m_main_toolbar.on_mouse(evt2, *this);
        }

        // ORCA keep tracking mouse position while drag active and cursor not in window bounds
        if (!has_mouse_capture() && evt.LeftIsDown() && m_gizmos.is_dragging())
            m_canvas->CaptureMouse();

        if (evt.LeftUp() || evt.MiddleUp() || evt.RightUp())
            mouse_up_cleanup();

        m_mouse.set_start_position_3D_as_invalid();
        m_mouse.position = pos.cast<double>();

        // It should be detection of volume change
        // Not only detection of some modifiers !!!
        if (evt.Dragging()) {
            if (PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_curr_plate())
                plate->clear_exclusion_volume_intersections();
            GLGizmosManager::EType c = m_gizmos.get_current_type();
            if (current_printer_technology() == ptFFF &&
                (fff_print()->config().print_sequence == PrintSequence::ByObject)) {
                if (can_sequential_clearance_show_in_gizmo())
                    update_sequential_clearance();
            } else {
                // Orca: by-layer counterpart, for a prime tower compacted by "No sparse layers".
                if (current_printer_technology() == ptFFF && can_sequential_clearance_show_in_gizmo())
                    update_compacted_wipe_tower_clearance();
                if (c == GLGizmosManager::EType::Move ||
                    c == GLGizmosManager::EType::Scale ||
                    c == GLGizmosManager::EType::Rotate)
                    show_sinking_contours();
            }
        }
        else if (evt.LeftUp() &&
            m_gizmos.get_current_type() == GLGizmosManager::EType::Scale &&
            m_gizmos.get_current()->get_state() == GLGizmoBase::EState::On) {
            wxGetApp().obj_list()->selection_changed();
        }

        // A gizmo that acts on a click or a drag may not request a frame itself.
        if (!evt.Moving())
            m_dirty = true;
        return;
    }

    // wxGTK's FindFocus() returns the requested focus even when GTK has not moved it, so it cannot tell whether this grab is needed.
    if (evt.ButtonDown())
        m_canvas->SetFocus();

    // A click on a center of mass marker shows its details instead of selecting.
    if (evt.LeftDown() && !mouse_in_layer_editing && m_center_of_mass.on_left_down(*this, pos.cast<double>())) {
        m_mouse.ignore_left_up = true;
        return;
    }
    // A right click off the details hides them, as a left one does.
    if (evt.RightDown() && !mouse_in_layer_editing)
        m_center_of_mass.hide_details(*this);

    bool any_gizmo_active = m_gizmos.get_current() != nullptr;

    std::map<MouseButton, MouseAction> button_mappings;
    button_mappings[MouseButton::Left] = static_cast<MouseAction>(std::atoi(wxGetApp().app_config->get("left_mouse_drag_action").c_str()));
    button_mappings[MouseButton::Middle] = static_cast<MouseAction>(std::atoi(wxGetApp().app_config->get("middle_mouse_drag_action").c_str()));
    button_mappings[MouseButton::Right] = static_cast<MouseAction>(std::atoi(wxGetApp().app_config->get("right_mouse_drag_action").c_str()));

    if (m_mouse.drag.move_requires_threshold && m_mouse.is_move_start_threshold_position_2D_defined() && m_mouse.is_move_threshold_met(pos)) {
        m_mouse.drag.move_requires_threshold = false;
        m_mouse.set_move_start_threshold_position_2D_as_invalid();
    }

    if (evt.Entering()) {
        // Set focus in order to remove it from sidebar fields and ensure hotkeys work
        if (m_canvas != nullptr) {
#if defined(__WXMSW__) && wxUSE_POPUPWIN
            // Don't steal focus when a popup window is active (e.g., search dropdown).
            // Stealing focus triggers MSWDismissUnfocusedPopup, closing the popup unexpectedly.
            if (!wxCurrentPopupWindow)
#endif
            {
                // Only set focus if the top level window of this canvas is active.
                auto p = dynamic_cast<wxWindow*>(evt.GetEventObject());
                while (p->GetParent())
                    p = p->GetParent();
                auto *top_level_wnd = dynamic_cast<wxTopLevelWindow*>(p);
                //Orca: Set focus so hotkeys like 'tab' work when a notification is shown.
                //But don't steal focus from text input controls.
                wxWindow* focused            = wxWindow::FindFocus();
                bool      focus_in_text_ctrl = dynamic_cast<wxTextCtrl*>(focused) != nullptr;
                if (top_level_wnd != nullptr && top_level_wnd->IsActive() && !focus_in_text_ctrl)
                    m_canvas->SetFocus();
            }
            m_mouse.position = pos.cast<double>();
            m_tooltip_enabled = false;
            // 1) forces a frame render to ensure that m_hover_volume_idxs is updated even when the user right clicks while
            // the context menu is shown, ensuring it to disappear if the mouse is outside any volume and to
            // change the volume hover state if any is under the mouse
            // 2) when switching between 3d view and preview the size of the canvas changes if the side panels are visible,
            // so forces a resize to avoid multiple renders with different sizes (seen as flickering)
            _refresh_if_shown_on_screen();
            m_tooltip_enabled = true;
        }
        m_mouse.set_start_position_2D_as_invalid();
    }
    else if (evt.Leaving()) {
        // to remove hover on objects when the mouse goes out of this canvas
        m_mouse.position = Vec2d(-1.0, -1.0);
        m_dirty = true;
    }
    else if (evt.LeftDClick()) {
        // switch to object panel if double click on object, otherwise switch to global panel if double click on background
        if (selected_object_idx >= 0)
            post_event(SimpleEvent(EVT_GLCANVAS_SWITCH_TO_OBJECT));
        else
            post_event(SimpleEvent(EVT_GLCANVAS_SWITCH_TO_GLOBAL));
    }
    else if (evt.LeftDown() || evt.RightDown() || evt.MiddleDown()) {
        // Orca: Retain the click position even if the first motion event crosses a surface edge.
        m_mouse.set_start_position_2D_as_invalid();
        m_mouse.drag.start_position_2D = pos;
        m_mouse.drag.camera_start_position_2D = pos;

        //BBS: add orient deactivate logic
        if (!m_gizmos.on_mouse(evt)) {
            if (_deactivate_arrange_menu() || _deactivate_orient_menu())
                return;
        }

        // If user pressed left or right button we first check whether this happened on a volume or not.
        m_layers_editing.state = LayersEditing::Unknown;
        // Orca: A left/right press on an object the tool edits paints the layer height there instead of dragging the object.
        // Ctrl and Alt stay with the selection, and a modifier is not painted: the band is not drawn on it.
        int pressed_object_idx = -1;
        if (!mouse_in_layer_editing && layer_editing_object_idx != -1 && (evt.LeftDown() || evt.RightDown()) &&
            !evt.CmdDown() && !evt.AltDown() && !m_hover_volume_idxs.empty()) {
            const GLVolume& hover_volume = *m_volumes.volumes[get_first_hover_volume_idx()];
            if (!hover_volume.is_modifier)
                pressed_object_idx = hover_volume.object_idx();
        }
        if (mouse_in_layer_editing || pressed_object_idx != -1)
            // Orca: edit the object of the bar under the mouse, though no frame was drawn since it got there,
            // or the object under the mouse, if it has a bar of its own.
            _update_layers_editing_objects(false, pressed_object_idx);
        m_layers_editing.editing_on_object = pressed_object_idx != -1 && m_layers_editing.is_painted_object(pressed_object_idx);
        if (mouse_in_layer_editing || m_layers_editing.editing_on_object) {
            // A volume is selected and the mouse is inside the layer thickness bar or over an object it edits.
            // No edit before the cursor is found on the object. On the bar, the height is set right away.
            m_layers_editing.last_z = -1000.0f;
            // Start editing the layer height.
            m_layers_editing.state = LayersEditing::Editing;
            _perform_layer_editing_action(&evt);

            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                m_canvas->CaptureMouse();
        }

        else {
            // BBS: define Alt key to enable volume selection mode
            m_selection.set_volume_selection_mode(evt.AltDown() ? Selection::Volume : Selection::Instance);
            if (evt.LeftDown() && evt.ShiftDown() && m_picking_enabled && m_layers_editing.state != LayersEditing::Editing) {
                if (/*m_gizmos.get_current_type() != GLGizmosManager::SlaSupports
                    &&*/ m_gizmos.get_current_type() != GLGizmosManager::FdmSupports
                    && m_gizmos.get_current_type() != GLGizmosManager::Seam
                    && m_gizmos.get_current_type() != GLGizmosManager::Cut
                    && m_gizmos.get_current_type() != GLGizmosManager::MmSegmentation
                    && m_gizmos.get_current_type() != GLGizmosManager::FuzzySkin
                    && m_gizmos.get_current_type() != GLGizmosManager::Measure
                    && m_gizmos.get_current_type() != GLGizmosManager::Assembly
                    && m_gizmos.get_current_type() != GLGizmosManager::PaintedModifier) {
                    m_rectangle_selection.start_dragging(m_mouse.position, evt.ShiftDown() ? GLSelectionRectangle::Select : GLSelectionRectangle::Deselect);

                    if (!has_mouse_capture())  // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                        m_canvas->CaptureMouse();

                    m_dirty = true;
                }
            }
            else {
                // Select volume in this 3D canvas.
                // Don't deselect a volume if layer editing is enabled or any gizmo is active. We want the object to stay selected
                // during the scene manipulation.

                if (m_picking_enabled && (m_gizmos.is_allow_multi_select_parts_or_objects() || !evt.CmdDown()) && (!m_hover_volume_idxs.empty())) {
                    if (evt.LeftDown() && !m_hover_volume_idxs.empty()) {
                        int volume_idx = get_first_hover_volume_idx();
                        bool already_selected = m_selection.contains_volume(volume_idx);
                        bool ctrl_down = evt.CmdDown();
                        bool alt_down  = evt.AltDown();
                        Selection::IndicesList curr_idxs = m_selection.get_volume_idxs();

                        if (already_selected && ctrl_down)
                            m_selection.remove(volume_idx);
                        else if (alt_down && m_gizmos.is_allow_multi_select_parts_or_objects() && m_selection.get_mode() == Selection::Volume &&
                                 m_selection.get_object_idx() == m_volumes.volumes[volume_idx]->object_idx() &&
                                 m_selection.get_instance_idx() == m_volumes.volumes[volume_idx]->instance_idx()) {
                            // Alt+click on another part of the selected parts' instance adds it, and on a selected
                            // part removes it, unless it is the only one.
                            if (!already_selected)
                                m_selection.add_volumes(Selection::Volume, {(unsigned int) volume_idx}, false);
                            else if (curr_idxs.size() > 1)
                                m_selection.remove_volumes(Selection::Volume, {(unsigned int) volume_idx});
                        }
                        else if (alt_down) {
                            // Select just the clicked part, also when an object is selected.
                            Selection::EMode mode = Selection::Volume;
                            if (already_selected) {
                                std::vector<unsigned int> volume_idxs;
                                for (auto idx : curr_idxs) { volume_idxs.emplace_back(idx); }
                                m_selection.remove_volumes(mode, volume_idxs);
                            }
                            std::vector<unsigned int> add_volume_idxs;
                            add_volume_idxs.emplace_back(volume_idx);
                            m_selection.add_volumes(mode, add_volume_idxs, true);
                        }
                        else {
                            m_selection.add(volume_idx, !ctrl_down, true);
                            m_mouse.drag.move_requires_threshold = !already_selected;
                            if (already_selected)
                                m_mouse.set_move_start_threshold_position_2D_as_invalid();
                            else
                                m_mouse.drag.move_start_threshold_position_2D = pos;
                        }

                        // propagate event through callback
                        if (curr_idxs != m_selection.get_volume_idxs()) {
                            if (m_selection.is_empty())
                                m_gizmos.reset_all_states();
                            else
                                m_gizmos.refresh_on_off_state();

                            m_gizmos.update_data();
                            post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
                            m_dirty = true;
                        }
                    }
                }

                if (!m_hover_volume_idxs.empty()) {
                    if (evt.LeftDown() && m_moving_enabled && m_mouse.drag.move_volume_idx == -1) {
                        // Only accept the initial position, if it is inside the volume bounding box.
                        int volume_idx = get_first_hover_volume_idx();
                        BoundingBoxf3 volume_bbox = m_volumes.volumes[volume_idx]->transformed_bounding_box();
                        volume_bbox.offset(1.0);
                        const bool is_cut_connector_selected = m_selection.is_any_connector();
                        const Vec3d scene_position = _mouse_to_3d(pos);
                        if ((!any_gizmo_active || !evt.CmdDown()) && volume_bbox.contains(scene_position) && !is_cut_connector_selected) {
                            m_volumes.volumes[volume_idx]->hover = GLVolume::HS_None;
                            // The dragging operation is initiated.
                            m_mouse.drag.move_volume_idx = volume_idx;
                            m_selection.setup_cache();
                            m_mouse.drag.start_position_3D = scene_position;
                            m_sequential_print_clearance_first_displacement = true;
                            m_moving = true;

                            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                                m_canvas->CaptureMouse();
                        }
                    }
                }
            }
        }
    }
    else if (evt.Dragging() && evt.LeftIsDown() && m_mouse.drag.move_volume_idx != -1 && m_layers_editing.state == LayersEditing::Unknown) {
        if (m_canvas_type != ECanvasType::CanvasAssembleView) {

            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                m_canvas->CaptureMouse();

            if (!m_mouse.drag.move_requires_threshold) {
                m_mouse.dragging = true;
                if (PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_curr_plate())
                    plate->clear_exclusion_volume_intersections();
                Vec3d cur_pos = m_mouse.drag.start_position_3D;
                // we do not want to translate objects if the user just clicked on an object while pressing shift to remove it from the selection and then drag
                if (m_selection.contains_volume(get_first_hover_volume_idx())) {
                    const Camera& camera = wxGetApp().plater()->get_camera();
                    if (std::abs(camera.get_dir_forward()(2)) < EPSILON) {
                        // side view -> move selected volumes orthogonally to camera view direction
                        Linef3 ray = mouse_ray(pos);
                        Vec3d dir = ray.unit_vector();
                        // finds the intersection of the mouse ray with the plane parallel to the camera viewport and passing throught the starting position
                        // use ray-plane intersection see i.e. https://en.wikipedia.org/wiki/Line%E2%80%93plane_intersection algebric form
                        // in our case plane normal and ray direction are the same (orthogonal view)
                        // when moving to perspective camera the negative z unit axis of the camera needs to be transformed in world space and used as plane normal
                        Vec3d inters = ray.a + (m_mouse.drag.start_position_3D - ray.a).dot(dir) / dir.squaredNorm() * dir;
                        // vector from the starting position to the found intersection
                        Vec3d inters_vec = inters - m_mouse.drag.start_position_3D;

                        Vec3d camera_right = camera.get_dir_right();
                        Vec3d camera_up = camera.get_dir_up();

                        // finds projection of the vector along the camera axes
                        double projection_x = inters_vec.dot(camera_right);
                        double projection_z = inters_vec.dot(camera_up);

                        // apply offset
                        cur_pos = m_mouse.drag.start_position_3D + projection_x * camera_right + projection_z * camera_up;
                    }
                    else {
                        // Generic view
                        // Get new position at the same Z of the initial click point.
                        float z0 = 0.0f;
                        float z1 = 1.0f;
                        cur_pos = Linef3(_mouse_to_3d(pos, &z0), _mouse_to_3d(pos, &z1)).intersect_plane(m_mouse.drag.start_position_3D(2));
                    }
                }

                TransformationType trafo_type;
                trafo_type.set_relative();
                m_selection.translate(cur_pos - m_mouse.drag.start_position_3D, trafo_type);
                // Ghost transforms refresh from _render_imex_ghosts via the live GLVolume
                // lookup, so no explicit update call is needed here.
                if (current_printer_technology() == ptFFF) {
                    if (fff_print()->config().print_sequence == PrintSequence::ByObject)
                        update_sequential_clearance();
                    else
                        update_compacted_wipe_tower_clearance();
                }
                // BBS
                //wxGetApp().obj_manipul()->set_dirty();
                m_dirty = true;
            }
        }
    }
    else if (evt.Dragging() && evt.LeftIsDown() && m_picking_enabled && m_rectangle_selection.is_dragging()) {
        //BBS not in assemble view
        if (m_canvas_type != ECanvasType::CanvasAssembleView) {

            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                m_canvas->CaptureMouse();

            m_rectangle_selection.dragging(pos.cast<double>());
            m_dirty = true;
        }
    }
    else if (evt.Dragging() || is_camera_rotate(evt, button_mappings) || is_camera_pan(evt, button_mappings)) {
        m_mouse.dragging = true;

        if (m_layers_editing.state != LayersEditing::Unknown && layer_editing_object_idx != -1) {
            if (m_layers_editing.state == LayersEditing::Editing) {
                if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                    m_canvas->CaptureMouse();

                _perform_layer_editing_action(&evt);
                m_mouse.position = pos.cast<double>();
            }
        }
        // do not process the dragging if the left mouse was set down in another canvas
        else if (is_camera_rotate(evt, button_mappings)) {
            // Orca: Rotation and panning use different drag coordinates and cached anchors.
            // Clear the pan state before processing rotation or switching buttons mid-drag.
            m_mouse.set_start_position_2D_as_invalid();

            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                m_canvas->CaptureMouse();

            // Orca: Sphere rotation for painting view
            // if dragging over blank area with left button or other button mapped to rotate, then rotate
            bool middle_or_right_button_used_as_rotate = (evt.MiddleIsDown() && button_mappings[MouseButton::Middle] == MouseAction::Rotation) ||
                                                         (evt.RightIsDown() && button_mappings[MouseButton::Right] == MouseAction::Rotation);         
            if ((any_gizmo_active || middle_or_right_button_used_as_rotate || m_hover_volume_idxs.empty()) &&
                m_mouse.is_start_position_3D_defined()) {
                Camera& camera = wxGetApp().plater()->get_camera();
                auto mult_pref = wxGetApp().app_config->get("camera_orbit_mult");
                const double mult = mult_pref.empty() ? 1.0 : string_to_double_decimal_point(mult_pref);
                const Vec3d rot = (Vec3d(pos.x(), pos.y(), 0.) - m_mouse.drag.start_position_3D) * (PI * TRACKBALLSIZE / 180.) * mult;
                if (this->m_canvas_type == ECanvasType::CanvasAssembleView || m_gizmos.get_current_type() == GLGizmosManager::FdmSupports ||
                    m_gizmos.get_current_type() == GLGizmosManager::Seam || m_gizmos.get_current_type() == GLGizmosManager::MmSegmentation ||
                    m_gizmos.get_current_type() == GLGizmosManager::FuzzySkin || m_gizmos.get_current_type() == GLGizmosManager::PaintedModifier) {
                    // Orca: Reuse the centralized pivot policy for scene-oriented tools.
                    const std::optional<Vec3d> rotate_target = get_camera_orbit_target(ECameraNavigationType::Mouse);
                    if (rotate_target.has_value())
                        camera.rotate_on_sphere_with_target(rot.x(), rot.y(), false, *rotate_target);
                    else
                        camera.rotate_on_sphere(rot.x(), rot.y(), false);
                }
                else {
                    if (wxGetApp().app_config->get_bool("use_free_camera"))
                        // Virtual track ball (similar to the 3DConnexion mouse).
                        camera.rotate_local_around_target(Vec3d(rot.y(), rot.x(), 0.));
                    else {
                        // Forces camera right vector to be parallel to XY plane in case it has been misaligned using the 3D mouse free rotation.
                        // It is cheaper to call this function right away instead of testing wxGetApp().plater()->get_mouse3d_controller().connected(),
                        // which checks an atomics (flushes CPU caches).
                        // See GH issue #3816.
                        bool rotate_limit = current_printer_technology() != ptSLA;

                        camera.recover_from_free_camera();
                        if (evt.ControlDown() || evt.CmdDown()) {
                            if ((m_rotation_center.x() == 0.f) && (m_rotation_center.y() == 0.f) && (m_rotation_center.z() == 0.f)) {
                                auto canvas_w = float(get_canvas_size().get_width());
                                auto canvas_h = float(get_canvas_size().get_height());
                                Point screen_center(canvas_w/2, canvas_h/2);
                                m_rotation_center = _mouse_to_3d(screen_center);
                                m_rotation_center(2) = 0.f;
                            }
                            camera.rotate_on_sphere_with_target(rot.x(), rot.y(), rotate_limit, m_rotation_center);
                        } else {
                            // Orca: Keep regular mouse orbit and perspective-pan fallback centered
                            // on the same selection, active-plate, or scene reference.
                            const std::optional<Vec3d> rotate_target = get_camera_orbit_target(ECameraNavigationType::Mouse);
                            if (rotate_target.has_value())
                                camera.rotate_on_sphere_with_target(rot.x(), rot.y(), rotate_limit, *rotate_target);
                            else
                                camera.rotate_on_sphere(rot.x(), rot.y(), rotate_limit);
                        }
                    }
                }

                camera.auto_type(Camera::EType::Perspective);
                m_dirty = true;
                // Only a real drag cancels the right click context menu, not a few pixels of jitter (#10268).
                if (m_mouse.is_camera_drag_threshold_met(pos))
                    m_mouse.ignore_right_up = true;  // will be reset on button up event even if not right button is pressed
            }

            m_camera_movement = true;
            m_mouse.drag.start_position_3D = Vec3d((double)pos(0), (double)pos(1), 0.0);
        }
        else if (is_camera_pan(evt, button_mappings)) {
            // Orca: Pan uses screen coordinates and must not inherit the rotation start point.
            m_mouse.set_start_position_3D_as_invalid();

            if (!has_mouse_capture()) // ORCA keep tracking mouse position while drag active and cursor not in window bounds
                m_canvas->CaptureMouse();

            // if dragging with right button or if button functions swapped and dragging with left button over blank area then pan
            if (m_mouse.is_start_position_2D_defined()) {
                Camera& camera = wxGetApp().plater()->get_camera();
                if (this->m_canvas_type != ECanvasType::CanvasAssembleView) {
                    // Orca: Use a constrained camera when navigating the 3D scene with a regular mouse, if the free camera is not selected
                    if (!wxGetApp().app_config->get_bool("use_free_camera"))
                        // Forces camera right vector to be parallel to XY plane in case it has been misaligned using the 3D mouse free rotation.
                        // It is cheaper to call this function right away instead of testing wxGetApp().plater()->get_mouse3d_controller().connected(),
                        // which checks an atomics (flushes CPU caches).
                        // See GH issue #3816.
                        camera.recover_from_free_camera();
                }

                // Orca: Cache the surface under the initial click and apply every incremental
                // cursor delta at that depth, so perspective zoom and camera angle stay exact.
                const Vec2d screen_delta =
                    pos.cast<double>() - m_mouse.drag.start_position_2D.cast<double>();
                if (!m_mouse.drag.camera_pan_anchor.has_value())
                    m_mouse.drag.camera_pan_anchor = get_camera_pan_anchor(camera, ECameraNavigationType::Mouse,
                        m_mouse.drag.start_position_2D.cast<double>());
                pan_camera(camera, screen_delta, *m_mouse.drag.camera_pan_anchor);
                m_dirty = true;
                // Only a real drag cancels the right click context menu, not a few pixels of jitter (#10268).
                if (m_mouse.is_camera_drag_threshold_met(pos))
                    m_mouse.ignore_right_up = true;  // will be reset on button up event even if not right button is pressed
            }

            m_camera_movement = true;
            m_mouse.drag.start_position_2D = pos;
        }
    }
    else if ((evt.LeftUp() || evt.MiddleUp() || evt.RightUp()) ||
               (m_camera_movement && !is_camera_rotate(evt, button_mappings) && !is_camera_pan(evt, button_mappings))) {
        m_mouse.position = pos.cast<double>();

        // Check if the button that was released is mapped to rotation
        if ((evt.LeftUp() && button_mappings[MouseButton::Left] == MouseAction::Rotation) ||
            (evt.MiddleUp() && button_mappings[MouseButton::Middle] == MouseAction::Rotation) ||
            (evt.RightUp() && button_mappings[MouseButton::Right] == MouseAction::Rotation)) {
            m_rotation_center(0) = m_rotation_center(1) = m_rotation_center(2) = 0.f;
        }

        if (m_layers_editing.state != LayersEditing::Unknown) {
            m_layers_editing.state = LayersEditing::Unknown;
            _stop_timer();
            m_layers_editing.accept_changes(*this);
        }
        else if (m_mouse.drag.move_volume_idx != -1 && m_mouse.dragging) {
            do_move(L("Move object"));
            // BBS
            //wxGetApp().obj_manipul()->set_dirty();
            // Let the plater know that the dragging finished, so a delayed refresh
            // of the scene with the background processing data should be performed.
            post_event(SimpleEvent(EVT_GLCANVAS_MOUSE_DRAGGING_FINISHED));
        }
        else if (evt.LeftUp() && m_picking_enabled && m_rectangle_selection.is_dragging() && m_layers_editing.state != LayersEditing::Editing) {
            //BBS: don't use alt as de-select
            //if (evt.ShiftDown() || evt.AltDown())
            if (evt.ShiftDown())
                _update_selection_from_hover();

            m_rectangle_selection.stop_dragging();
        }
        else if (evt.LeftUp() && !m_mouse.dragging && m_hover_ghost_head >= 0) {
            // IMEX ghost click: dispatch to Plater (filament picker). The else-if chain
            // already prevents deselect/plate-select from firing on the same event; we
            // fall through to mouse_up_cleanup() below so mouse capture and drag state
            // get reset like every other branch in this chain.
            wxGetApp().plater()->on_imex_ghost_click(m_hover_ghost_head);
        }
        else if (evt.LeftUp() && !m_mouse.ignore_left_up && !m_mouse.dragging && m_hover_volume_idxs.empty() && m_hover_plate_idxs.empty() && !is_layers_editing_enabled()) {
            wxGetApp().plater()->get_partplate_list().clear_workspace_selection();
            // deselect and propagate event through callback
            if (!evt.ShiftDown() && (!any_gizmo_active || !evt.CmdDown()) && m_picking_enabled)
                deselect_all();
        }
        //BBS Select plate in this 3D canvas.
        // The left up may come from an ImGui window (e.g. a drag started on the gizmo floating window and released over the bed),
        // in which case it must not be treated as a click on the plate, otherwise the gizmo would be closed (see deselect_all below).
        else if (evt.LeftUp() && !m_mouse.ignore_left_up && !m_mouse.dragging && m_picking_enabled && !m_hover_plate_idxs.empty() && (m_canvas_type == CanvasView3D) && !is_layers_editing_enabled())
        {
                Vec2d logical_pos = pos.cast<double>();
#if ENABLE_RETINA_GL
                const float factor = m_retina_helper->get_scale_factor();
                logical_pos = logical_pos.cwiseQuotient(Vec2d(factor, factor));
#endif
                click_plate(m_hover_plate_idxs.front(), false, logical_pos);
        }
        else if (evt.RightUp() && !is_layers_editing_enabled()) {
            // forces a frame render to ensure that m_hover_volume_idxs is updated even when the user right clicks while
            // the context menu is already shown
            render();
            // Orca: do not select the hovered volume when ending a camera pan/rotation
            const bool camera_dragged = m_mouse.ignore_right_up;
            if (!camera_dragged && !m_hover_volume_idxs.empty()) {
                // if right clicking on volume, propagate event through callback (shows context menu)
                int volume_idx = get_first_hover_volume_idx();
                if (!m_volumes.volumes[volume_idx]->is_wipe_tower // no context menu for the wipe tower
                    /*&& m_gizmos.get_current_type() != GLGizmosManager::SlaSupports*/)  // disable context menu when the gizmo is open
                {
                    // forces the selection of the volume
                    /* m_selection.add(volume_idx); // #et_FIXME_if_needed
                     * To avoid extra "Add-Selection" snapshots,
                     * call add() with check_for_already_contained=true
                     * */
                    m_selection.add(volume_idx, true, true);
                    m_gizmos.refresh_on_off_state();
                    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
                    m_gizmos.update_data();
                    // BBS
                    //wxGetApp().obj_manipul()->set_dirty();
                    // forces a frame render to update the view before the context menu is shown
                    render();
                }
            }

            Vec2d logical_pos = pos.cast<double>();
#if ENABLE_RETINA_GL
            const float factor = m_retina_helper->get_scale_factor();
            logical_pos = logical_pos.cwiseQuotient(Vec2d(factor, factor));
#endif // ENABLE_RETINA_GL

            //BBS change plate selection
            if (!m_hover_plate_idxs.empty())
                click_plate(m_hover_plate_idxs.front(), true, logical_pos);
            else {
                //ORCA allow right click on empty space while an object selected
                if (m_hover_volume_idxs.empty() && (m_canvas_type == CanvasView3D) && !camera_dragged) {
                    deselect_all();
                    render();
                }
                // do not post the event if the user is panning the scene
                // or if right click was done over the wipe tower
                if (!m_mouse.ignore_right_up && m_gizmos.get_current_type() == GLGizmosManager::EType::Undefined &&
                    (m_hover_volume_idxs.empty() || !m_volumes.volumes[get_first_hover_volume_idx()]->is_wipe_tower))
                    post_event(RBtnEvent(EVT_GLCANVAS_RIGHT_CLICK, { logical_pos, m_hover_volume_idxs.empty() }));
            }
        }

        mouse_up_cleanup();
    }
    else if (evt.Moving()) {
        m_mouse.position = pos.cast<double>();

        // updates gizmos overlay; an open group list, which a group of tools that need a selection also shows
        // without one, stays open
        if (m_selection.is_empty() && !m_gizmos.is_group_list_open())
            m_gizmos.reset_all_states();

        _set_overlay_as_dirty();
    }
    else
        evt.Skip();

    // Detection of doubleclick on text to open emboss edit window
    auto type = m_gizmos.get_current_type();
    if (evt.LeftDClick() && !m_hover_volume_idxs.empty() &&
        (type == GLGizmosManager::EType::Undefined ||
         type == GLGizmosManager::EType::Move ||
         type == GLGizmosManager::EType::Rotate ||
         type == GLGizmosManager::EType::Scale ||
         type == GLGizmosManager::EType::Emboss ||
         type == GLGizmosManager::EType::Svg) ) {
        for (int hover_volume_id : m_hover_volume_idxs) {
            const GLVolume &hover_gl_volume = *m_volumes.volumes[hover_volume_id];
            int object_idx = hover_gl_volume.object_idx();
            if (object_idx < 0 || static_cast<size_t>(object_idx) >= m_model->objects.size()) continue;
            const ModelObject* hover_object = m_model->objects[object_idx];
            int hover_volume_idx = hover_gl_volume.volume_idx();
            if (hover_volume_idx < 0 || static_cast<size_t>(hover_volume_idx) >= hover_object->volumes.size()) continue;
            const ModelVolume* hover_volume = hover_object->volumes[hover_volume_idx];

            if (hover_volume->text_configuration.has_value()) {
                m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                if (type != GLGizmosManager::EType::Emboss)
                    m_gizmos.open_gizmo(GLGizmosManager::EType::Emboss);
                wxGetApp().obj_list()->update_selections();
                return;
            } else if (hover_volume->emboss_shape.has_value()) {
                m_selection.add_volumes(Selection::EMode::Volume, {(unsigned) hover_volume_id});
                if (type != GLGizmosManager::EType::Svg)
                    m_gizmos.open_gizmo(GLGizmosManager::EType::Svg);
                wxGetApp().obj_list()->update_selections();
                return;
            }
        }
    }

    if (m_moving)
        show_sinking_contours();

#ifdef __WXMSW__
	if (on_enter_workaround)
		m_mouse.position = Vec2d(-1., -1.);
#endif /* __WXMSW__ */
}

void GLCanvas3D::click_plate(int picking_id, bool right_click, const Vec2d& logical_pos)
{
    if (!right_click) {
        auto& plates = wxGetApp().plater()->get_partplate_list();
        if (picking_id % PartPlate::GRABBER_COUNT == 0)
            plates.select_workspace_plate(picking_id / PartPlate::GRABBER_COUNT);
        const int result = wxGetApp().plater()->select_plate_by_hover_id(picking_id);
        if (result == 0 && picking_id % PartPlate::GRABBER_COUNT == PartPlate::PLATE_ACTIONS_HOVER_ID)
            post_event(RBtnPlateEvent(EVT_GLCANVAS_PLATE_RIGHT_CLICK, { logical_pos, picking_id }));
        //deselect all the objects
        if (m_gizmos.get_current_type() != GLGizmosManager::MeshBoolean && m_hover_volume_idxs.empty())
            deselect_all();
        return;
    }
    bool plate_icon_popup_shown = false;
    if ((m_canvas_type == CanvasView3D) && !m_mouse.ignore_right_up) {
        plate_icon_popup_shown = (wxGetApp().plater()->select_plate_by_hover_id(picking_id, true) == 1);
        if (m_hover_volume_idxs.empty())
            deselect_all();
        render();
    }
    //BBS post right click event
    if (!m_mouse.ignore_right_up && m_gizmos.get_current_type() == GLGizmosManager::EType::Undefined && !plate_icon_popup_shown)
        post_event(RBtnPlateEvent(EVT_GLCANVAS_PLATE_RIGHT_CLICK, { logical_pos, picking_id }));
}

void GLCanvas3D::on_paint(wxPaintEvent& evt)
{
    m_presented_signature.reset();
    if (m_initialized) {
#ifdef __WXMSW__
        // Idle events are not dispatched during the Windows resize modal loop,
        // so render immediately to avoid blank frames.
        _refresh_if_shown_on_screen();
        m_dirty = false;
#else
        m_dirty = true;
#endif
    } else {
        // Call render directly, so it gets initialized immediately, not from On Idle handler.
        this->render();
    }
}

void GLCanvas3D::force_set_focus() {
    m_canvas->SetFocus();
};

void GLCanvas3D::on_set_focus(wxFocusEvent& evt)
{
#ifdef __APPLE__
    // The focused canvas is the one whose view takes input-method text (see ImGuiWrapper::end_frame()).
    ImGui::GetIO().ImeWindowHandle = m_canvas->GetHandle();
#endif
    m_tooltip_enabled = false;
    _refresh_if_shown_on_screen();
    m_tooltip_enabled = true;
    m_is_touchpad_navigation = wxGetApp().app_config->get_bool("camera_navigation_style");
}

bool GLCanvas3D::clicked_button_matches_action(const wxMouseEvent& evt, const MouseAction action, const std::map<MouseButton, MouseAction>& mappings) const
{
    MouseButton clicked = MouseButton::None;
    if (evt.LeftIsDown()) {
        clicked = MouseButton::Left;
    }
    if (evt.MiddleIsDown()) {
        clicked = MouseButton::Middle;
    }
    if (evt.RightIsDown()) {
        clicked = MouseButton::Right;
    }

    auto it = mappings.find(clicked);
    if (it == mappings.end()) {
        return false;
    }
    return it->second == action;
}

bool GLCanvas3D::is_camera_rotate(const wxMouseEvent& evt, const std::map<MouseButton, MouseAction>& mappings) const
{
    if (m_is_touchpad_navigation) {
        return evt.Moving() && evt.AltDown() && !evt.ShiftDown();
    } else {
        return evt.Dragging() && clicked_button_matches_action(evt, MouseAction::Rotation, mappings);
    }
}

bool GLCanvas3D::is_camera_pan(const wxMouseEvent& evt, const std::map<MouseButton, MouseAction>& mappings) const
{
    if (m_is_touchpad_navigation) {
        return evt.Moving() && evt.ShiftDown() && !evt.AltDown();
    } else {
        return evt.Dragging() && clicked_button_matches_action(evt, MouseAction::Pan, mappings);
        ;
    }
}

Size GLCanvas3D::get_canvas_size() const
{
    int w = 0;
    int h = 0;

    if (m_canvas != nullptr)
        m_canvas->GetSize(&w, &h);

#if ENABLE_RETINA_GL
    const float factor = m_retina_helper->get_scale_factor();
    w *= factor;
    h *= factor;
#else
    const float factor = 1.0f;
#endif

    return Size(w, h, factor);
}

Vec2d GLCanvas3D::get_local_mouse_position() const
{
    if (m_canvas == nullptr)
		return Vec2d::Zero();

    // Use the cached mouse position from event handlers (m_mouse.position)
    // instead of wxGetMousePosition() + ScreenToClient(), because
    // wxGetMousePosition() returns (0,0) on Wayland for global coords.
    // m_mouse.position already stores local canvas coordinates (set from
    // event.GetX(), event.GetY()) and is already scaled by the retina factor
    // in on_mouse(), so we can return it directly.
    return m_mouse.position;
}

void GLCanvas3D::set_tooltip(const std::string& tooltip)
{
    if (m_canvas != nullptr)
        m_tooltip.set_text(tooltip);
}

void GLCanvas3D::do_move(const std::string& snapshot_type, bool force_volume_move)
{
    if (m_model == nullptr)
        return;

    if (defer_plate_transfer(*this, snapshot_type))
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    std::set<std::pair<int, int>> done;  // keeps track of modified instances
    bool object_moved = false;

    // BBS: support wipe-tower for multi-plates
    int n_plates = wxGetApp().plater()->get_partplate_list().get_plate_count();
    std::vector<Vec3d> wipe_tower_origins(n_plates, Vec3d::Zero());

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        if (volume_idx < 0)
            continue;

        std::pair<int, int> done_id(object_idx, instance_idx);

        if (0 <= object_idx && object_idx < (int)m_model->objects.size()) {
            done.insert(done_id);

            // Move instances/volumes
            ModelObject* model_object = m_model->objects[object_idx];
            if (model_object == nullptr)
                continue;

            if (force_volume_move || selection_mode == Selection::Volume) {
                auto cur_mv = model_object->volumes[volume_idx];
                if (cur_mv->get_transformation() != v->get_volume_transformation()) {
                    cur_mv->set_transformation(v->get_volume_transformation());
                    // BBS: backup
                    Slic3r::save_object_mesh(*model_object);
                }
            }
            else if (selection_mode == Selection::Instance) {
                if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                    if ((model_object->instances[instance_idx]->get_assemble_offset() - v->get_instance_offset()).norm() > 1e-2) {
                        model_object->instances[instance_idx]->set_assemble_transformation(v->get_instance_transformation());
                    }
                } else {
                    model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
                }
            }

            object_moved = true;
            model_object->invalidate_bounding_box();
            
        }
        else if (object_idx >= 1000 && object_idx < 1000 + n_plates) {
            // Move a wipe tower proxy.
            wipe_tower_origins[object_idx - 1000] = v->get_volume_offset();
        }
    }

    //BBS: notify instance updates to part plater list
    // Only what moved: the selected instances, or every instance of an object one of whose
    // parts moved. Notifying a plate about an instance that stayed put invalidates its slice
    // result, and notifying instance 0 alone left a moved copy unregistered on its new plate.
    {
        const bool parts_moved = force_volume_move || selection_mode == Selection::Volume;
        std::set<std::pair<int, int>> notified;
        for (unsigned int i : m_selection.get_volume_idxs()) {
            const GLVolume* v          = m_volumes.volumes[i];
            const int       object_idx = v->object_idx();
            if (object_idx < 0 || object_idx >= static_cast<int>(m_model->objects.size()))
                continue;
            const std::pair<int, int> key(object_idx, parts_moved ? -1 : v->instance_idx());
            if (notified.insert(key).second)
                m_selection.notify_instance_update(key.first, key.second);
        }
    }

    // Fixes sinking/flying instances (snaps object to buildplate)
    for (const std::pair<int, int>& i : done) {
        ModelObject* mo = m_model->objects[i.first];

        const double shift_z = mo->get_instance_min_z(i.second);
        //BBS: don't call translate if the z is zero
        if (mo->auto_drop && (current_printer_technology() == ptSLA || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
            const Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            mo->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
    }
    
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    if (object_moved) {
        Slic3r::LifecycleEventContext ctx;
        ctx.code = Slic3r::LifecycleEvtCode::Ok;
        ctx.msg = "moved";
        if (done.size() == 1)
            ctx.name = m_model->objects[done.begin()->first]->name;
        Slic3r::fire_lifecycle_event(Slic3r::LifecycleEvent::ObjectTransformed, ctx);

        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_MOVED));
    }

    // BBS: support wipe-tower for multi-plates
    for (int plate_id = 0; plate_id < wipe_tower_origins.size(); plate_id++) {
        Vec3d& wipe_tower_origin = wipe_tower_origins[plate_id];
        if (wipe_tower_origin == Vec3d::Zero())
            continue;

        PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
        DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
        Vec3d plate_origin = ppl.get_plate(plate_id)->get_origin();
        ConfigOptionFloat wipe_tower_x(wipe_tower_origin(0) - plate_origin(0));
        ConfigOptionFloat wipe_tower_y(wipe_tower_origin(1) - plate_origin(1));

        ConfigOptionFloats* wipe_tower_x_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_x", true);
        ConfigOptionFloats* wipe_tower_y_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_y", true);
        wipe_tower_x_opt->set_at(&wipe_tower_x, plate_id, 0);
        wipe_tower_y_opt->set_at(&wipe_tower_y, plate_id, 0);
    }

    reset_sequential_print_clearance();

    // IMEX: selection commit may have moved/added/removed objects — ghost cache key
    // doesn't encode per-instance transforms, so force a full rebuild on next render.
    wxGetApp().plater()->get_partplate_list().invalidate_all_imex_ghosts();

    m_dirty = true;
}

void GLCanvas3D::do_rotate(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
        const ModelObject* obj = m_model->objects[i];
        for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
            if (snapshot_type == L("Gizmo-Place on Face") && m_selection.get_object_idx() == i) {
                // This means we are flattening this object. In that case pretend
                // that it is not sinking (even if it is), so it is placed on bed
                // later on (whatever is sinking will be left sinking).
                min_zs[{ i, j }] = SINKING_Z_THRESHOLD;
            }
            else
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();

        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        const int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        const int instance_idx = v->instance_idx();
        const int volume_idx = v->volume_idx();

        if (volume_idx < 0)
            continue;

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Rotate instances/volumes.
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object == nullptr)
            continue;

        if (selection_mode == Selection::Instance) {
            if (m_canvas_type == GLCanvas3D::ECanvasType::CanvasAssembleView) {
                model_object->instances[instance_idx]->set_assemble_from_transform(v->get_instance_transformation().get_matrix());
            } else {
                model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
            }
        }
        else if (selection_mode == Selection::Volume) {
            auto cur_mv = model_object->volumes[volume_idx];
            if (cur_mv->get_transformation() != v->get_volume_transformation()) {
                cur_mv->set_transformation(v->get_volume_transformation());
                // BBS: backup
                Slic3r::save_object_mesh(*model_object);
            }
        }
        model_object->invalidate_bounding_box();
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);

    if (m_canvas_type != CanvasAssembleView) {
        // Fixes sinking/flying instances (snaps object to buildplate)
        for (const std::pair<int, int> &i : done) {
            ModelObject *mo = m_model->objects[i.first];

            // BBS: don't call translate if the z is zero
            const double shift_z = mo->get_instance_min_z(i.second);
            // leave sinking instances as sinking
            if (mo->auto_drop && (min_zs.find({i.first, i.second})->second >= SINKING_Z_THRESHOLD || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
                const Vec3d shift(0.0, 0.0, -shift_z);
                m_selection.translate(i.first, i.second, shift);
                mo->translate_instance(i.second, shift);
                // BBS: notify instance updates to part plater list
                m_selection.notify_instance_update(i.first, i.second);
            }

            wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
        }
    }

    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    if (!done.empty()) {
        Slic3r::LifecycleEventContext ctx;
        ctx.code = Slic3r::LifecycleEvtCode::Ok;
        ctx.msg = "rotated";
        if (done.size() == 1)
            ctx.name = m_model->objects[done.begin()->first]->name;
        Slic3r::fire_lifecycle_event(Slic3r::LifecycleEvent::ObjectTransformed, ctx);

        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_ROTATED));
    }

    // IMEX: rotate changes per-instance transforms without touching the ghost cache key.
    wxGetApp().plater()->get_partplate_list().invalidate_all_imex_ghosts();

    m_dirty = true;
}

void GLCanvas3D::do_scale(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    if (!snapshot_type.empty()) {
        for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
            const ModelObject* obj = m_model->objects[i];
            for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();
            }
        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        const int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        const int instance_idx = v->instance_idx();
        const int volume_idx = v->volume_idx();

        if (volume_idx < 0)
            continue;

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Rotate instances/volumes
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object == nullptr)
            continue;

        if (selection_mode == Selection::Instance) {
            ModelInstance* instance = model_object->instances[instance_idx];
            // ORCA: Apply the same change of scale to the pose in the assembly view.
            // Done here, after the snapshot is taken, so that undo reverts it.
            const Transform3d change = instance->get_transformation().get_matrix_no_offset().inverse() *
                                       v->get_instance_transformation().get_matrix_no_offset();
            if (instance->is_assemble_initialized() && !change.isApprox(Transform3d::Identity()))
                instance->set_assemble_from_transform(instance->get_assemble_transformation().get_matrix() * change);
            instance->set_transformation(v->get_instance_transformation());
        }
        else if (selection_mode == Selection::Volume) {
            auto cur_mv = model_object->volumes[volume_idx];
            if (cur_mv->get_transformation() != v->get_volume_transformation()) {
                model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
                cur_mv->set_transformation(v->get_volume_transformation());
                // BBS: backup
                Slic3r::save_object_mesh(*model_object);
            }
        }
        model_object->invalidate_bounding_box();
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);

    // Fixes sinking/flying instances (snaps object to buildplate)
    for (const std::pair<int, int>& i : done) {
        ModelObject* mo = m_model->objects[i.first];

        //BBS: don't call translate if the z is zero
        double shift_z = mo->get_instance_min_z(i.second);
        // leave sinking instances as sinking
        if (mo->auto_drop && (min_zs.empty() || min_zs.find({ i.first, i.second })->second >= SINKING_Z_THRESHOLD || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
            Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            mo->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));
    }
    
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();
    //BBS: notify object info update
    wxGetApp().plater()->show_object_info();

    if (!done.empty()) {
        Slic3r::LifecycleEventContext ctx;
        ctx.code = Slic3r::LifecycleEvtCode::Ok;
        ctx.msg = "scaled";
        if (done.size() == 1)
            ctx.name = m_model->objects[done.begin()->first]->name;
        Slic3r::fire_lifecycle_event(Slic3r::LifecycleEvent::ObjectTransformed, ctx);

        post_event(SimpleEvent(EVT_GLCANVAS_INSTANCE_SCALED));
    }

    // IMEX: scale changes per-instance transforms without touching the ghost cache key.
    wxGetApp().plater()->get_partplate_list().invalidate_all_imex_ghosts();

    m_dirty = true;
}

void GLCanvas3D::do_center()
{
    if (m_model == nullptr)
        return;

    m_selection.center();
}

void GLCanvas3D::do_drop()
{
    if (m_model == nullptr)
        return;

    m_selection.drop();
}

void GLCanvas3D::do_center_plate(const int plate_idx) {
    if (m_model == nullptr)
        return;

    m_selection.center_plate(plate_idx);
}

void GLCanvas3D::do_mirror(const std::string& snapshot_type)
{
    if (m_model == nullptr)
        return;

    if (!snapshot_type.empty())
        wxGetApp().plater()->take_snapshot(snapshot_type);

    // stores current min_z of instances
    std::map<std::pair<int, int>, double> min_zs;
    if (!snapshot_type.empty()) {
        for (int i = 0; i < static_cast<int>(m_model->objects.size()); ++i) {
            const ModelObject* obj = m_model->objects[i];
            for (int j = 0; j < static_cast<int>(obj->instances.size()); ++j) {
                min_zs[{ i, j }] = obj->instance_bounding_box(j).min.z();
            }
        }
    }

    std::set<std::pair<int, int>> done;  // keeps track of modified instances

    Selection::EMode selection_mode = m_selection.get_mode();

    for (const GLVolume* v : m_volumes.volumes) {
        int object_idx = v->object_idx();
        if (object_idx < 0 || (int)m_model->objects.size() <= object_idx)
            continue;

        int instance_idx = v->instance_idx();
        int volume_idx = v->volume_idx();

        done.insert(std::pair<int, int>(object_idx, instance_idx));

        // Mirror instances/volumes
        ModelObject* model_object = m_model->objects[object_idx];
        if (model_object == nullptr)
            continue;

        if (selection_mode == Selection::Instance)
            model_object->instances[instance_idx]->set_transformation(v->get_instance_transformation());
        else if (selection_mode == Selection::Volume) {
            if (model_object->volumes[volume_idx]->get_transformation() != v->get_volume_transformation()) {
                model_object->volumes[volume_idx]->set_transformation(v->get_volume_transformation());
                // BBS: backup
                Slic3r::save_object_mesh(*model_object);
            }
        }

        model_object->invalidate_bounding_box();
    }

    //BBS: notify instance updates to part plater list
    m_selection.notify_instance_update(-1, -1);

    // Fixes sinking/flying instances (snaps object to buildplate)
    for (const std::pair<int, int>& i : done) {
        ModelObject* mo = m_model->objects[i.first];

        //BBS: don't call translate if the z is zero
        double shift_z = mo->get_instance_min_z(i.second);
        // leave sinking instances as sinking
        if (mo->auto_drop && (min_zs.empty() || min_zs.find({ i.first, i.second })->second >= SINKING_Z_THRESHOLD || shift_z > SINKING_Z_THRESHOLD) && (shift_z != 0.0f)) {
            Vec3d shift(0.0, 0.0, -shift_z);
            m_selection.translate(i.first, i.second, shift);
            mo->translate_instance(i.second, shift);
            //BBS: notify instance updates to part plater list
            m_selection.notify_instance_update(i.first, i.second);
        }
        wxGetApp().obj_list()->update_info_items(static_cast<size_t>(i.first));

        //BBS: notify instance updates to part plater list
        PartPlateList &plate_list = wxGetApp().plater()->get_partplate_list();
        plate_list.notify_instance_update(i.first, i.second);
    }    
    
    //BBS: nofity object list to update
    wxGetApp().plater()->sidebar().obj_list()->update_plate_values_for_items();

    post_event(SimpleEvent(EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS));

    // IMEX: mirror changes per-instance transforms without touching the ghost cache key.
    wxGetApp().plater()->get_partplate_list().invalidate_all_imex_ghosts();

    m_dirty = true;
}

void GLCanvas3D::update_gizmos_on_off_state()
{
    set_as_dirty();
    m_gizmos.update_data();
    m_gizmos.refresh_on_off_state();
}

void GLCanvas3D::handle_sidebar_focus_event(const std::string& opt_key, bool focus_on)
{
    const std::string field = focus_on ? opt_key : "";
    // The gizmo panels report this on every build.
    if (m_sidebar_field == field)
        return;
    m_sidebar_field = field;

    //BBS: this event was sent from gizmo now, no need to clear gizmo
    //if (!m_sidebar_field.empty())
    //    m_gizmos.reset_all_states();

    m_dirty = true;
}

void GLCanvas3D::handle_layers_data_focus_event(const t_layer_height_range range, const EditorType type)
{
    std::string field = "layer_" + std::to_string(type) + "_" + std::to_string(range.first) + "_" + std::to_string(range.second);
    m_gizmos.reset_all_states();
    handle_sidebar_focus_event(field, true);
}

void GLCanvas3D::update_ui_from_settings()
{
    m_dirty = true;

#if __APPLE__
    // Update OpenGL scaling on OSX after the user toggled the "use_retina_opengl" settings in Preferences dialog.
    const float orig_scaling = m_retina_helper->get_scale_factor();

    const bool use_retina = true;
    BOOST_LOG_TRIVIAL(debug) << "GLCanvas3D: Use Retina OpenGL: " << use_retina;
    m_retina_helper->set_use_retina(use_retina);
    const float new_scaling = m_retina_helper->get_scale_factor();

    if (new_scaling != orig_scaling) {
        BOOST_LOG_TRIVIAL(debug) << "GLCanvas3D: Scaling factor: " << new_scaling;

        Camera& camera = wxGetApp().plater()->get_camera();
        camera.set_zoom(camera.get_zoom() * new_scaling / orig_scaling);
        _refresh_if_shown_on_screen();
    }
#endif // ENABLE_RETINA_GL
}

// BBS: add partplate logic
GLCanvas3D::WipeTowerInfo GLCanvas3D::get_wipe_tower_info(int plate_idx) const
{
    WipeTowerInfo wti;

    for (const GLVolume* vol : m_volumes.volumes) {
        if (vol->is_wipe_tower && vol->object_idx() - 1000 == plate_idx) {
            DynamicPrintConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
            wti.m_pos = Vec2d(proj_cfg.opt<ConfigOptionFloats>("wipe_tower_x")->get_at(plate_idx),
                              proj_cfg.opt<ConfigOptionFloats>("wipe_tower_y")->get_at(plate_idx));
            // BBS: don't support rotation
            //wti.m_rotation = (M_PI/180.) * proj_cfg->opt_float("wipe_tower_rotation_angle");

            auto& preset = wxGetApp().preset_bundle->prints.get_edited_preset();
            float wt_brim_width = preset.config.opt_float("prime_tower_brim_width");

            const BoundingBoxf3& bb = vol->bounding_box();
            if (wt_brim_width < 0) wt_brim_width = WipeTower::get_auto_brim_by_height((float)bb.max.z());
            wti.m_bb = BoundingBoxf{to_2d(bb.min), to_2d(bb.max)};
            wti.m_bb.offset(wt_brim_width);

            float brim_width = wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_float("prime_tower_brim_width");
            if (brim_width < 0) brim_width = WipeTower::get_auto_brim_by_height((float) bb.max.z());
            wti.m_bb.offset((brim_width));

            // BBS: the wipe tower pos might be outside bed
            PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_plate(plate_idx);
            Vec2d plate_size = plate->get_size();
            wti.m_pos.x() = std::clamp(wti.m_pos.x(), 0.0, plate_size(0) - wti.m_bb.size().x());
            wti.m_pos.y() = std::clamp(wti.m_pos.y(), 0.0, plate_size(1) - wti.m_bb.size().y());

            // BBS: add partplate logic
            wti.m_plate_idx = plate_idx;
            break;
        }
    }

    return wti;
}

Linef3 GLCanvas3D::mouse_ray(const Point& mouse_pos)
{
    float z0 = 0.0f;
    float z1 = 1.0f;
    return Linef3(_mouse_to_3d(mouse_pos, &z0), _mouse_to_3d(mouse_pos, &z1));
}

double GLCanvas3D::get_size_proportional_to_max_bed_size(double factor) const
{
    const BoundingBoxf& bbox = m_bed.build_volume().bounding_volume2d();
    return factor * std::max(bbox.size()[0], bbox.size()[1]);
}

//BBS
std::vector<Vec2f> GLCanvas3D::get_empty_cells(const Vec2f start_point, const Vec2f step)
{
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    BoundingBoxf3 build_volume = plate->get_build_volume();
    Vec2d vmin(build_volume.min.x(), build_volume.min.y()), vmax(build_volume.max.x(), build_volume.max.y());
    BoundingBoxf bbox(vmin, vmax);
    std::vector<Vec2f> cells;
    std::vector<Vec2f> cells_ret;
    auto min_x = start_point.x() - step(0) * int((start_point.x() - bbox.min.x()) / step(0));
    auto min_y = start_point.y() - step(1) * int((start_point.y() - bbox.min.y()) / step(1));
    cells.reserve(((bbox.max.x() - min_x) / step(0)) * ((bbox.max.y() - min_y) / step(1)));
    cells_ret.reserve(cells.size());
    for (float x = min_x; x < bbox.max.x() - step(0) / 2; x += step(0))
        for (float y = min_y; y < bbox.max.y() - step(1) / 2; y += step(1))
        {
            cells.emplace_back(x, y);
        }
    for (size_t i = 0; i < m_model->objects.size(); ++i) {
        ModelObject* model_object = m_model->objects[i];
        auto id = model_object->id().id;
        ModelInstance* model_instance0 = model_object->instances.front();
        Polygon hull_2d = model_object->convex_hull_2d(Geometry::assemble_transform({ 0.0, 0.0, model_instance0->get_offset().z() }, model_instance0->get_rotation(),
            model_instance0->get_scaling_factor(), model_instance0->get_mirror()));
        if (hull_2d.empty())
            continue;

        const auto& instances = model_object->instances;
        double rotation_z0 = instances.front()->get_rotation().z();
        for (const auto& instance : instances) {
            Geometry::Transformation transformation;
            const Vec3d& offset = instance->get_offset();
            transformation.set_offset({ scale_(offset.x()), scale_(offset.y()), 0.0 });
            transformation.set_rotation(Z, instance->get_rotation().z() - rotation_z0);
            const Transform3d& trafo = transformation.get_matrix();
            Polygon inst_hull_2d = hull_2d.transform(trafo);

            for (auto it = cells.begin(); it != cells.end(); )
            {
                if (!inst_hull_2d.contains(Point(scale_(it->x()), scale_(it->y()))))
                    cells_ret.push_back(*it);

                it++;
            }
        }
    }

    Vec2f start = start_point;
    if (start_point(0) < 0 && start_point(1) < 0) {
        start(0) = bbox.center()(0);
        start(1) = bbox.center()(1);
    }
    std::sort(cells_ret.begin(), cells_ret.end(), [start](const Vec2f& cell1, const Vec2f& cell2) {return (cell1 - start).norm() < (cell2 - start).norm(); });
    return cells_ret;
}

Vec2f GLCanvas3D::get_nearest_empty_cell(const Vec2f start_point, const Vec2f step)
{
    std::vector<Vec2f> empty_cells = get_empty_cells(start_point, step);
    if (!empty_cells.empty())
        return empty_cells.front();
    else {
        double offset = get_size_proportional_to_max_bed_size(0.05);
        return { start_point(0) + offset, start_point(1) + offset };
    }
}

void GLCanvas3D::set_cursor(ECursorType type)
{
    if ((m_canvas != nullptr) && (m_cursor_type != type))
    {
        switch (type)
        {
        case Standard: { m_canvas->SetCursor(*wxSTANDARD_CURSOR); break; }
        case Cross: { m_canvas->SetCursor(*wxCROSS_CURSOR); break; }
        }

        m_cursor_type = type;
    }
}

void GLCanvas3D::mouse_up_cleanup()
{
    const bool refresh_workspace = is_workspace_dragging() && m_mouse.dragging;
    m_workspace_gesture.end();
    m_plate_drop_stage.clear();
    // Both direct dragging and gizmo manipulation clear the expensive red
    // exclusion-intersection mesh while moving. Gizmo drags do not always set
    // m_mouse.dragging, so every completed mouse operation must allow the
    // cached preview to restore/recompute that mesh.
    if (PartPlate *plate = wxGetApp().plater()->get_partplate_list().get_curr_plate())
        plate->invalidate_exclusion_volume_preview();

    m_moving = false;
    m_camera_movement = false;
    m_mouse.drag.move_volume_idx = -1;
    m_stage_action_pressed.clear();
    m_workspace_drag_cancel_pending = false;
    m_mouse.set_start_position_3D_as_invalid();
    m_mouse.set_start_position_2D_as_invalid();
    m_mouse.set_camera_start_position_2D_as_invalid();
    m_mouse.dragging = false;
    m_mouse.ignore_left_up = false;
    m_mouse.ignore_right_up = false;
    m_mouse.down_on_toolbar = false;
    m_mouse.menu_armed      = false;
    m_dirty = true;
    // the frame that follows a release puts the preview's toolpaths back, and on some platforms
    // no idle event follows a button release until the next input
    wxWakeUpIdle();

    if (m_canvas->HasCapture())
        m_canvas->ReleaseMouse();

    if (refresh_workspace) {
        wxGetApp().plater()->update();
        wxGetApp().plater()->update_title_dirty_status();
    }
}

std::optional<size_t> GLCanvas3D::WorkspaceGestureHost::take_snapshot(const std::string& name)
{
    return wxGetApp().plater()->take_cancellable_snapshot(name);
}

void GLCanvas3D::WorkspaceGestureHost::discard_snapshot(size_t time)
{
    wxGetApp().plater()->discard_cancelled_snapshot(time);
}

void GLCanvas3D::_cancel_workspace_drag()
{
    if (m_workspace_gesture.kind() == WorkspaceGesture::Kind::None) {
        if (!m_stage_action_pressed.empty()) mouse_up_cleanup();
        return;
    }
    const bool pending = m_workspace_gesture.update_pending();
    m_workspace_gesture.cancel();
    mouse_up_cleanup();
    wxGetApp().plater()->schedule_background_process(pending);
}

void GLCanvas3D::_finish_cancelled_workspace_drag()
{
    // Escape, capture loss or a release may already have ended the gesture.
    if (!std::exchange(m_workspace_drag_cancel_pending, false)) return;
    _cancel_workspace_drag();
    m_dirty = true;
}

void GLCanvas3D::on_workspace_capture_lost(wxMouseCaptureLostEvent&)
{
    _cancel_workspace_drag();
    ImGuiWrapper::cancel_mouse_drag();
    m_dirty = true;
}

bool GLCanvas3D::can_sequential_clearance_show_in_gizmo() {
    switch (m_gizmos.get_current_type()) {
    case GLGizmosManager::EType::Move:
    case GLGizmosManager::EType::Scale:
    case GLGizmosManager::EType::Rotate: {
        return true;
    }
    }
    return false;
}

// Live preview of the compacted prime tower clearance, the by-layer counterpart of
// update_sequential_clearance(). Called while the user drags a volume / gizmo; idle visibility
// matches sequential print (hidden when valid, filled when Print::validate reports a collision).
// Print::compacted_wipe_tower_clearance_valid() answers the same question authoritatively, but it
// reads the tower position from the config, which only catches up once do_move() writes it back on
// mouse release. Recomputing from the volumes here is what makes the keep-out zone follow the tower
// while it is still under the cursor.
void GLCanvas3D::update_compacted_wipe_tower_clearance()
{
    if (current_printer_technology() != ptFFF)
        return;
    const Print *print = fff_print();
    if (print == nullptr)
        return;
    const PrintConfig &config = print->config();
    if (config.print_sequence != PrintSequence::ByLayer || ! wipe_tower_sparse_layers_skipped(config) || ! print->has_wipe_tower())
        return;

    PartPlateList &plate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate     *plate      = plate_list.get_curr_plate();
    if (plate == nullptr)
        return;
    const int plate_id = plate_list.get_curr_plate_index();

    // Once the tower has been generated the scene shows its real mesh with the brim merged in,
    // otherwise it is a bare estimated cube with no brim at all. Only the latter needs the brim added
    // here, and the width comes from WipeTowerData, the same source the preview box is sized from, so
    // the zone cannot be padded against a brim the preview was not built with.
    const bool   preview_carries_brim = print->is_step_done(psWipeTower) && print->wipe_tower_data().wipe_tower_mesh_data.has_value();
    const double brim                 = preview_carries_brim ? 0. : double(print->wipe_tower_data(print->extruders().size()).brim_width);
    const double padding              = compacted_tower_footprint_padding(config, brim);

    // Tower footprint straight from the volume the user sees, so that dragging either the tower or an
    // object updates the zone on the very next frame.
    Polygon tower_footprint;
    for (const GLVolume *v : m_volumes.volumes) {
        if (! v->is_wipe_tower || v->object_idx() - 1000 != plate_id)
            continue;
        const BoundingBoxf3 bbox = v->transformed_convex_hull_bounding_box();
        tower_footprint = Polygon({ Point(scale_(bbox.min.x() - padding), scale_(bbox.min.y() - padding)),
                                    Point(scale_(bbox.max.x() + padding), scale_(bbox.min.y() - padding)),
                                    Point(scale_(bbox.max.x() + padding), scale_(bbox.max.y() + padding)),
                                    Point(scale_(bbox.min.x() - padding), scale_(bbox.max.y() + padding)) });
        break;
    }

    const CompactedTowerZone zone = compacted_wipe_tower_zone(config, tower_footprint);
    if (zone.empty()) {
        reset_sequential_print_clearance();
        return;
    }

    // While dragging, outline every on-plate instance next to the tower ring, the way sequential print
    // outlines every object. Both carry half of the clearance, so the two outlines meeting is precisely
    // the moment that object goes over its limit - which is what makes the pair worth drawing at all.
    // The tier is per object, so a short object gets the narrow nozzle outline rather than the wide
    // body one it is not subject to; without that, a 3 mm object parked beside the tower would be drawn
    // deep inside the keep-out ring while passing the check. Only the instances the validation refuses,
    // next to the nozzle or within the toolhead radius, also get a height limit plane.
    Polygons                               outlines;
    std::vector<std::pair<Polygon, float>> height_polygons;
    bool                                   body_tier_used = false;
    const BoundingBox                      plate_bb       = plate->get_bounding_box_crd();
    for (const ModelObject *model_object : m_model->objects) {
        for (size_t i = 0; i < model_object->instances.size(); ++i) {
            Geometry::Transformation trafo(model_object->instances[i]->get_transformation());
            const Vec3d              offset = trafo.get_offset();
            trafo.set_offset(Vec3d(offset.x(), offset.y(), 0.0));
            const Polygon inst_hull = model_object->convex_hull_2d(trafo.get_matrix());
            if (inst_hull.points.empty() || ! plate_bb.overlap(inst_hull.bounding_box()))
                continue;

            // Same tiers and the same rise measured from the plate as
            // Print::compacted_wipe_tower_clearance_valid(), so that the preview shows a height limit on
            // the very objects the validation that follows refuses. Orca: like it, the preview leaves an
            // object away from the toolhead to the check after slicing, which measures its rise from the
            // tower as printed, so such an object gets no height limit plane.
            const double                  object_top = model_object->get_instance_max_z(i);
            const CompactedTowerClearance clearance  = compacted_wipe_tower_clearance(config, zone, inst_hull, object_top);
            body_tier_used                           = body_tier_used || compacted_tower_body_tier(clearance);

            const Polygon outline = compacted_wipe_tower_offender_outline(inst_hull, clearance.body_clearance);
            outlines.emplace_back(outline);
            if (! clearance.near_nozzle && ! clearance.near_body)
                continue;
            height_polygons.emplace_back(outline, float(clearance.allowed_rise));
        }
    }

    Polygons polygons = compacted_wipe_tower_rings(zone, body_tier_used);
    append(polygons, outlines);

    set_sequential_print_clearance_visible(true);
    set_sequential_print_clearance_render_fill(false);
    set_sequential_print_clearance_polygons(polygons, height_polygons);
}

void GLCanvas3D::update_sequential_clearance()
{
    if (current_printer_technology() != ptFFF || (fff_print()->config().print_sequence == PrintSequence::ByLayer))
        return;

    if (m_gizmos.is_dragging())
        return;

    // collects instance transformations from volumes
    // first define temporary cache
    unsigned int instances_count = 0;
    std::vector<std::vector<std::optional<Geometry::Transformation>>> instance_transforms;
    for (size_t obj = 0; obj < m_model->objects.size(); ++obj) {
        instance_transforms.emplace_back(std::vector<std::optional<Geometry::Transformation>>());
        const ModelObject* model_object = m_model->objects[obj];
        for (size_t i = 0; i < model_object->instances.size(); ++i) {
            instance_transforms[obj].emplace_back(std::optional<Geometry::Transformation>());
            ++instances_count;
        }
    }

    //if (instances_count == 1)
    //    return;

    // second fill temporary cache with data from volumes
    for (const GLVolume* v : m_volumes.volumes) {
        if (v->is_modifier || v->is_wipe_tower)
            continue;

        auto& transform = instance_transforms[v->object_idx()][v->instance_idx()];
        if (!transform.has_value())
            transform = v->get_instance_transformation();
    }

    // calculates objects 2d hulls (see also: Print::sequential_print_horizontal_clearance_valid())
    // this is done only the first time this method is called while moving the mouse,
    // the results are then cached for following displacements
    if (m_sequential_print_clearance_first_displacement) {
        m_sequential_print_clearance.m_hull_2d_cache.clear();

        double mitter_limit = scale_(0.1);
        m_sequential_print_clearance.m_hull_2d_cache.reserve(m_model->objects.size());
        for (size_t i = 0; i < m_model->objects.size(); ++i) {
            ModelObject* model_object = m_model->objects[i];
            ModelInstance* model_instance0 = model_object->instances.front();
            Polygon hull_no_offset = model_object->convex_hull_2d(Geometry::assemble_transform({ 0.0, 0.0, model_instance0->get_offset().z() }, model_instance0->get_rotation(),
                model_instance0->get_scaling_factor(), model_instance0->get_mirror()));

            const PrintObjectConfig* obj_cfg = nullptr;
            for (const PrintObject* po : fff_print()->objects())
                if (po->model_object()->id() == model_object->id()) {
                    obj_cfg = &po->config();
                    break;
                }

            float object_skirt_offset = fff_print()->object_skirt_offset(&hull_no_offset, obj_cfg);
            float shrink_factor;
            if (fff_print()->is_all_objects_are_short())
                shrink_factor = scale_(std::max(float(MAX_OUTER_NOZZLE_DIAMETER), object_skirt_offset)/2 - 0.1);
            else
                shrink_factor = static_cast<float>(scale_(0.5 * fff_print()->config().extruder_clearance_radius.value + object_skirt_offset - 0.1));

            auto tmp = offset(hull_no_offset,
                // Shrink the extruder_clearance_radius a tiny bit, so that if the object arrangement algorithm placed the objects
                // exactly by satisfying the extruder_clearance_radius, this test will not trigger collision.
                shrink_factor,
                jtRound, mitter_limit);
            Polygon hull_2d = !tmp.empty() ? tmp.front() : hull_no_offset;// tmp may be empty due to clipper's bug, see STUDIO-2452

            Pointf3s& cache_hull_2d = m_sequential_print_clearance.m_hull_2d_cache.emplace_back(Pointf3s());
            cache_hull_2d.reserve(hull_2d.points.size());
            for (const Point& p : hull_2d.points) {
                cache_hull_2d.emplace_back(unscale<double>(p.x()), unscale<double>(p.y()), 0.0);
            }
        }
        m_sequential_print_clearance_first_displacement = false;
    }

    // calculates instances 2d hulls (see also: Print::sequential_print_horizontal_clearance_valid())
    //BBS: add the height logic
    PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    Polygons polygons;
    polygons.reserve(instances_count);
    std::vector<SequentialClearanceInstance> convex_and_bounding_boxes;
    convex_and_bounding_boxes.reserve(instances_count);
    std::map<ObjectID, int> print_order;
    for (const PrintObject* print_object : fff_print()->objects())
        for (const PrintInstance& instance : print_object->instances())
            print_order.emplace(instance.model_instance->id(), instance.model_instance->arrange_order);

    for (size_t i = 0; i < instance_transforms.size(); ++i) {
        const size_t first_instance = convex_and_bounding_boxes.size();
        const auto& instances = instance_transforms[i];
        double rotation_z0 = instances.front()->get_rotation().z();
        int index = 0;
        for (const auto& instance : instances) {
            Geometry::Transformation transformation;
            const Vec3d& offset = instance->get_offset();
            transformation.set_offset({ offset.x(), offset.y(), 0.0 });
            transformation.set_rotation(Z, instance->get_rotation().z() - rotation_z0);
            const Transform3d& trafo = transformation.get_matrix();
            const Pointf3s& hull_2d = m_sequential_print_clearance.m_hull_2d_cache[i];
            Points inst_pts;
            inst_pts.reserve(hull_2d.size());
            for (size_t j = 0; j < hull_2d.size(); ++j) {
                const Vec3d p = trafo * hull_2d[j];
                inst_pts.emplace_back(scaled<double>(p.x()), scaled<double>(p.y()));
            }
            Polygon convex_hull(std::move(inst_pts));
            BoundingBox bouding_box = convex_hull.bounding_box();
            BoundingBox plate_bb = plate->get_bounding_box_crd();
            const ObjectID instance_id = m_model->objects[i]->instances[index]->id();
            double instance_height = m_model->objects[i]->get_instance_max_z(index++);
            //skip the object for not current plate
            if (!plate_bb.overlap(bouding_box))
                continue;
            convex_and_bounding_boxes.push_back({instance_height, bouding_box, convex_hull, instance_id});
            polygons.emplace_back(std::move(convex_hull));
        }
        sort_sequential_clearance_instances(convex_and_bounding_boxes.begin() + first_instance, convex_and_bounding_boxes.end(), print_order);
    }

    const auto& config = fff_print()->config();
    const auto height_polygons = sequential_clearance_height_polygons(convex_and_bounding_boxes, config.printable_height,
        config.extruder_clearance_height_to_lid, config.extruder_clearance_height_to_rod);

    // sends instances 2d hulls to be rendered
    set_sequential_print_clearance_visible(true);
    set_sequential_print_clearance_render_fill(false);
    set_sequential_print_clearance_polygons(polygons, height_polygons);
}

bool GLCanvas3D::is_object_sinking(int object_idx) const
{
    for (const GLVolume* v : m_volumes.volumes) {
        if (v->object_idx() == object_idx && (v->is_sinking() || (!v->is_modifier && v->is_below_printbed())))
            return true;
    }
    return false;
}

void GLCanvas3D::apply_retina_scale(Vec2d &screen_coordinate) const
{
#if ENABLE_RETINA_GL
    double scale = static_cast<double>(m_retina_helper->get_scale_factor());
    screen_coordinate *= scale;
#endif // ENABLE_RETINA_GL
}

bool GLCanvas3D::_is_shown_on_screen() const
{
    return (m_canvas != nullptr) ? m_canvas->IsShownOnScreen() : false;
}

// Getter for the const char*[]
static bool string_getter(const bool is_undo, int idx, const char** out_text)
{
    return wxGetApp().plater()->undo_redo_string_getter(is_undo, idx, out_text);
}

// Getter for the const char*[] for the search list
static bool search_string_getter(int idx, const char** label, const char** tooltip)
{
    return wxGetApp().plater()->search_string_getter(idx, label, tooltip);
}

//BBS: GUI refactor: adjust main toolbar position
bool GLCanvas3D::_render_orient_menu(float left, float right, float bottom, float top)
{
    ImGuiWrapper* imgui = wxGetApp().imgui();

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());
    //BBS: GUI refactor: move main toolbar to the right
    //original use center as {0.0}, and top is (canvas_h/2), bottom is (-canvas_h/2), also plus inv_camera
    //now change to left_up as {0,0}, and top is 0, bottom is canvas_h
#if BBS_TOOLBAR_ON_TOP
    const float x = (1 + left) * canvas_w / 2;
    ImGuiWrapper::push_toolbar_style(get_scale());
    imgui->set_next_window_pos(x, m_main_toolbar.get_height(), ImGuiCond_Always, 0.5f, 0.0f);
#else
    const float x = canvas_w - m_main_toolbar.get_width();
    const float y = 0.5f * canvas_h - top * float(wxGetApp().plater()->get_camera().get_zoom());
    imgui->set_next_window_pos(x, y, ImGuiCond_Always, 1.0f, 0.0f);
#endif

    imgui->begin(_L("Auto orientation options"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse);

    OrientSettings settings = get_orient_settings();
    OrientSettings& settings_out = get_orient_settings();

    auto& appcfg = wxGetApp().app_config;
    PrinterTechnology ptech = current_printer_technology();

    bool settings_changed = false;
    float angle_min = 45.f;
    std::string angle_key = "overhang_angle", rot_key = "enable_rotation";
    std::string key_min_area = "min_area";
    std::string postfix = "_fff";

    if (ptech == ptSLA) {
        angle_min = 45.f;
        postfix = "_sla";
    }


    angle_key += postfix;
    rot_key += postfix;

    //if (imgui->slider_float(_L("Overhang Angle"), &settings.overhang_angle, angle_min, 90.0f, "%5.2f") || angle_min > settings.overhang_angle) {
    //    settings.overhang_angle = std::max(angle_min, settings.overhang_angle);
    //    settings_out.overhang_angle = settings.overhang_angle;
    //    appcfg->set("orient", angle_key, std::to_string(settings_out.overhang_angle));
    //    settings_changed = true;
    //}

    if (imgui->checkbox(_L("Enable rotation"), settings.enable_rotation)) {
        settings_out.enable_rotation = settings.enable_rotation;
        appcfg->set("orient", rot_key, settings_out.enable_rotation ? "1" : "0");
        settings_changed = true;
    }

    if (imgui->checkbox(_L("Optimize support interface area"), settings.min_area)) {
        settings_out.min_area = settings.min_area;
        appcfg->set("orient", key_min_area, settings_out.min_area ? "1" : "0");
        settings_changed = true;
    }

    ImGui::Separator();

    if (imgui->button(_L("Orient"))) {
        wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
        wxGetApp().plater()->orient();
    }

    ImGui::SameLine();

    if (imgui->button(_L("Reset"))) {
        settings_out = OrientSettings{};
        settings_out.overhang_angle = 60.f;
        appcfg->set("orient", angle_key, std::to_string(settings_out.overhang_angle));
        appcfg->set("orient", rot_key, settings_out.enable_rotation ? "1" : "0");
        appcfg->set("orient", key_min_area, settings_out.min_area? "1" : "0");
        settings_changed = true;
    }

    imgui->end();
    ImGuiWrapper::pop_toolbar_style();
    return settings_changed;
}

//BBS: GUI refactor: adjust main toolbar position
void GLCanvas3D::_render_arrange_menu(float left, float right, float bottom, float top)
{
    ImGuiWrapper *imgui = wxGetApp().imgui();

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());
    //BBS: GUI refactor: move main toolbar to the right
    //original use center as {0.0}, and top is (canvas_h/2), bottom is (-canvas_h/2), also plus inv_camera
    //now change to left_up as {0,0}, and top is 0, bottom is canvas_h
#if BBS_TOOLBAR_ON_TOP
    float left_pos = m_main_toolbar.get_item("arrange")->render_left_pos;
    const float x = (1 + left_pos) * canvas_w / 2;
    imgui->set_next_window_pos(x, m_main_toolbar.get_height(), ImGuiCond_Always, 0.0f, 0.0f);

#else
    const float x = canvas_w - m_main_toolbar.get_width();
    const float y = 0.5f * canvas_h - top * float(wxGetApp().plater()->get_camera().get_zoom());
    imgui->set_next_window_pos(x, y, ImGuiCond_Always, 1.0f, 0.0f);
#endif

    //BBS
    ImGuiWrapper::push_toolbar_style(get_scale());

    imgui->begin(_L("Arrange options"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    if (imgui->button(_L("Arrange with preview"))) wxGetApp().plater()->preview_plate_layout();
    imgui->disabled_begin(!can_fill_plate(*wxGetApp().plater()));
    if (imgui->button(_L("Fill plate"))) wxGetApp().plater()->fill_bed_with_instances();
    imgui->disabled_end();
    ImGui::Separator();

    ArrangeSettings &settings_out = get_arrange_settings();
    const float slider_icon_width = imgui->get_slider_icon_size().x;
    const float cursor_slider_left = imgui->calc_text_size(_L("Spacing")).x + imgui->scaled(1.5f);
    const float minimal_slider_width = imgui->scaled(4.f);
    float window_width  = minimal_slider_width + 2 * slider_icon_width;
    auto &appcfg = wxGetApp().app_config;
    PrinterTechnology ptech = current_printer_technology();

    std::string dist_key = "min_object_distance", rot_key = "enable_rotation";
    std::string multi_material_key = "allow_multi_materials_on_same_plate";
    std::string avoid_extrusion_key = "avoid_extrusion_cali_region";
    std::string postfix;
    //BBS:
    bool seq_print = false;

    if (ptech == ptSLA) {
        postfix      = "_sla";
    } else if (ptech == ptFFF) {
        seq_print    = wxGetApp().global_print_sequence() == PrintSequence::ByObject;
        postfix      = seq_print ? "_fff_seq_print" : "_fff";
    }

    dist_key += postfix;
    rot_key  += postfix;

    ImGui::AlignTextToFramePadding();
    imgui->text(_L("Spacing"));
    ImGui::SameLine(1.2 * cursor_slider_left);
    ImGui::PushItemWidth(window_width - slider_icon_width);
    bool b_Spacing = imgui->bbl_slider_float_style("##Spacing", &settings_out.distance, 0.f, 100.0f, "%5.2f", 1.0f, /*clamp=*/false);
    ImGui::SameLine(window_width - slider_icon_width + 1.3 * cursor_slider_left);
    ImGui::PushItemWidth(1.5 * slider_icon_width);
    bool b_spacing_input = ImGui::BBLDragFloat("##spacing_input", &settings_out.distance, 0.05f, 0.0f, 0.0f, "%.2f");
    if (b_Spacing || b_spacing_input) {
        settings_out.distance = std::max(0.f, settings_out.distance);
        appcfg->set("arrange", dist_key.c_str(), float_to_string_decimal_point(settings_out.distance));
    }
    imgui->text(_L("0 means auto spacing."));

    ImGui::Separator();
    if (imgui->bbl_checkbox(_L("Auto rotate for arrangement"), settings_out.enable_rotation))
        appcfg->set("arrange", rot_key.c_str(), settings_out.enable_rotation);

    if (imgui->bbl_checkbox(_L("Allow multiple materials on same plate"), settings_out.allow_multi_materials_on_same_plate))
        appcfg->set("arrange", multi_material_key.c_str(), settings_out.allow_multi_materials_on_same_plate);

    // only show this option if the printer has micro Lidar and can do first layer scan
    DynamicPrintConfig &current_config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    const bool has_lidar = wxGetApp().preset_bundle->is_bbl_vendor();
    auto                op             = current_config.option("scan_first_layer");
    if (has_lidar && op && op->getBool()) {
        if (imgui->bbl_checkbox(_L("Avoid extrusion calibration region"), settings_out.avoid_extrusion_cali_region))
            appcfg->set("arrange", avoid_extrusion_key.c_str(), settings_out.avoid_extrusion_cali_region);
    } else {
        settings_out.avoid_extrusion_cali_region = false;
    }

    // Align to Y axis. Only enable this option when auto rotation not enabled
    {
        if (settings_out.enable_rotation) {  // do not allow align to Y axis if rotation is enabled
            imgui->disabled_begin(true);
            settings_out.apply_option_rules();
        }

        imgui->bbl_checkbox(_L("Align to Y axis"), settings_out.align_to_y_axis);

        if (settings_out.enable_rotation == true) { imgui->disabled_end(); }
    }

    ImGui::Separator();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(15.0f, 10.0f));
    if (imgui->button(_L("Arrange"))) {
        wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
        wxGetApp().plater()->arrange();
    }

    ImGui::SameLine();

    if (imgui->button(_L("Reset"))) {
        settings_out = ArrangeSettings{};
        //BBS: add specific arrange settings
        if (seq_print) settings_out.is_seq_print = true;

        if (auto printer_structure_opt = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionEnum<PrinterStructure>>("printer_structure")) {
            settings_out.align_to_y_axis = (printer_structure_opt->value == PrinterStructure::psI3);
        }
        else
            settings_out.align_to_y_axis = false;

        appcfg->erase("arrange", dist_key);
        appcfg->erase("arrange", rot_key);
        appcfg->erase("arrange", multi_material_key);
        appcfg->erase("arrange", avoid_extrusion_key);
    }
    ImGui::PopStyleVar(1);
    imgui->end();

    //BBS
    ImGuiWrapper::pop_toolbar_style();
}

static const float cameraProjection[16] = {1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f};

void GLCanvas3D::_render_3d_navigator()
{
    if (!wxGetApp().show_3d_navigator()) {
        m_canvas_toolbar_pos[0] = 0;
        m_navigator_dragging = false;
        m_navigator_animating = false;
        return;
    }

    // Fix stealing capture event from other drag events
    const bool other_drag_active = !m_navigator_dragging && (m_moving || m_rectangle_selection.is_dragging() || m_gizmos.is_dragging() || m_layers_editing.state == LayersEditing::Editing);

    ImGuiIO& io = ImGui::GetIO();
    const bool saved_mouse_down0 = io.MouseDown[0];
    if (other_drag_active)
        io.MouseDown[0] = false;

    ImGuizmo::BeginFrame();

    auto& style                                = ImGuizmo::GetStyle();
    style.Colors[ImGuizmo::COLOR::DIRECTION_X] = ImGuiWrapper::to_ImVec4(ColorRGBA::Y());
    style.Colors[ImGuizmo::COLOR::DIRECTION_Y] = ImGuiWrapper::to_ImVec4(ColorRGBA::Z());
    style.Colors[ImGuizmo::COLOR::DIRECTION_Z] = ImGuiWrapper::to_ImVec4(ColorRGBA::X());
    style.Colors[ImGuizmo::COLOR::TEXT] = m_is_dark ? ImVec4(224 / 255.f, 224 / 255.f, 224 / 255.f, 1.f) : ImVec4(.2f, .2f, .2f, 1.0f);
    style.Colors[ImGuizmo::COLOR::FACE]        = m_is_dark ? ImVec4(0.23f, 0.23f, 0.23f, 1.f) : ImVec4(0.77f, 0.77f, 0.77f, 1);
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_X], _u8L_CONTEXT("Y", "Axis").c_str()); // ORCA use uppercase to match text on tranform widgets
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_Y], _u8L_CONTEXT("Z", "Axis").c_str()); // ORCA use uppercase to match text on tranform widgets
    strcpy(style.AxisLabels[ImGuizmo::Axis::Axis_Z], _u8L_CONTEXT("X", "Axis").c_str()); // ORCA use uppercase to match text on tranform widgets
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_FRONT], _u8L_CONTEXT("Front", "Camera View").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_BACK], _u8L_CONTEXT("Back", "Camera View").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_TOP], _u8L_CONTEXT("Top", "Camera View").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_BOTTOM], _u8L_CONTEXT("Bottom", "Camera View").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_LEFT], _u8L_CONTEXT("Left", "Camera View").c_str());
    strcpy(style.FaceLabels[ImGuizmo::FACES::FACE_RIGHT], _u8L_CONTEXT("Right", "Camera View").c_str());

    float sc = get_scale();
#ifdef WIN32
    const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
    sc *= (float) dpi / (float) DPI_DEFAULT;
#endif // WIN32

    const auto preview = preview_layout(io.DisplaySize.x, io.DisplaySize.y, get_scale(), is_select_plate_toolbar_enabled(),
        m_gcode_viewer.get_gcode_height(int(io.DisplaySize.y)));
    const float viewManipulateLeft = m_canvas_type == CanvasPreview ? preview.center_left : 0.f;
    const float viewManipulateTop  = m_canvas_type == CanvasPreview ? CANVAS_TOOLBAR_MARGIN * sc : io.DisplaySize.y - NAVIGATOR_SIZE * sc;
    const float camDistance        = 8.f;

    Camera&     camera           = wxGetApp().plater()->get_camera();
    Transform3d m                = Transform3d::Identity();
    m.matrix().block(0, 0, 3, 3) = camera.get_view_rotation().toRotationMatrix();
    // Rotate along X and Z axis for 90 degrees to have Y-up
    const auto coord_mapping_transform = Geometry::rotation_transform(Vec3d(0.5 * PI, 0, 0.5 * PI));
    m = m * coord_mapping_transform;
    float cameraView[16];
    for (unsigned int c = 0; c < 4; ++c) {
        for (unsigned int r = 0; r < 4; ++r) {
            cameraView[c * 4 + r] = m(r, c);
        }
    }

    const float size  = NAVIGATOR_SIZE * sc;
    m_canvas_toolbar_pos[0] = size;
    const auto result = ImGuizmo::ViewManipulate(cameraView, cameraProjection, ImGuizmo::OPERATION::ROTATE, ImGuizmo::MODE::WORLD, nullptr,
                                                 camDistance, ImVec2(viewManipulateLeft, viewManipulateTop), ImVec2(size, size),
                                                 0x00101010);

    // Restore the real mouse-down state
    if (other_drag_active)
        io.MouseDown[0] = saved_mouse_down0;

    if (result.changed) {
        for (unsigned int c = 0; c < 4; ++c) {
            for (unsigned int r = 0; r < 4; ++r) {
                m(r, c) = cameraView[c * 4 + r];
            }
        }
        // Rotate back
        m = m * (coord_mapping_transform.inverse());
        camera.set_rotation(m);

        if (result.dragging) {
            // Switch back to perspective view when normal dragging
            camera.auto_type(Camera::EType::Perspective);
        } else if (result.clicked_box >= 0) {
            switch (result.clicked_box) {
            case 4: // back
            case 10: // top
            case 12: // right
            case 14: // left
            case 16: // bottom
            case 22: // front
                // Automatically switch to orthographic view when click the center face of the navigator
                camera.auto_type(Camera::EType::Ortho); break;
            default:
                // Otherwise switch back to perspective view
                camera.auto_type(Camera::EType::Perspective); break;
            }
        }

        request_extra_frame();
    }

    // The navigator reports a drag only on a frame the mouse moved in, which would drop the flag on
    // every still frame of a drag and leave it up after a release with no motion; it holds for as
    // long as the button does.
    m_navigator_dragging = result.dragging || (m_navigator_dragging && io.MouseDown[0]);
    // A click on a face or a corner turns the camera over the frames that follow, with no button
    // held, each reported as a change that is not a drag. The frame after the last of them is asked
    // for, so that what the turn held back is drawn again.
    const bool animating = result.changed && !result.dragging;
    if (m_navigator_animating && !animating)
        request_extra_frame();
    m_navigator_animating = animating;
}

#define ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT 0
#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
static void debug_output_thumbnail(const ThumbnailData& thumbnail_data)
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

    image.SaveFile("C:/bambu/test/test.png", wxBITMAP_TYPE_PNG);
}
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT

void GLCanvas3D::render_thumbnail_internal(ThumbnailData& thumbnail_data, const ThumbnailsParams& thumbnail_params,
    PartPlateList& partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<ColorRGBA>& extruder_colors,
                                           GLShaderProgram *                  shader,
                                           Camera::EType                      camera_type,
                                           Camera::ViewAngleType              camera_view_angle_type,
                                           bool                               for_picking,
                                           bool                               ban_light)
{
    //BBS modify visible calc function
    static ColorRGBA                  curr_color;
    static const std::array<float, 4> orange = {0.923f, 0.504f, 0.264f, 1.0f};
    static const std::array<float, 4> gray   = {0.64f, 0.64f, 0.64f, 1.0f};
    GLVolumePtrs                      visible_volumes;
    BoundingBoxf3                     plate_build_volume;
    if (thumbnail_params.use_plate_box) {
        int           plate_idx          = thumbnail_params.plate_id;
        PartPlate *   plate              = partplate_list.get_plate(plate_idx);
        plate_build_volume = plate->get_build_volume();
        plate_build_volume.min(0) -= Slic3r::BuildVolume::SceneEpsilon;
        plate_build_volume.min(1) -= Slic3r::BuildVolume::SceneEpsilon;
        plate_build_volume.min(2) -= Slic3r::BuildVolume::SceneEpsilon;
        plate_build_volume.max(0) += Slic3r::BuildVolume::SceneEpsilon;
        plate_build_volume.max(1) += Slic3r::BuildVolume::SceneEpsilon;
        plate_build_volume.max(2) += Slic3r::BuildVolume::SceneEpsilon;
        /*if (m_config != nullptr) {
            double h = m_config->opt_float("printable_height");
            plate_build_volume.min(2) = std::min(plate_build_volume.min(2), -h);
            plate_build_volume.max(2) = std::max(plate_build_volume.max(2), h);
        }*/

        auto is_visible = [plate_idx, plate_build_volume](const GLVolume &v) {
            bool ret = v.printable;
            if (plate_idx >= 0) {
                bool          contained          = false;
                BoundingBoxf3 plate_bbox         = plate_build_volume;
                plate_bbox.min(2)                = -1e10;
                const BoundingBoxf3 &volume_bbox = v.transformed_convex_hull_bounding_box();
                if (plate_bbox.contains(volume_bbox) && (volume_bbox.max(2) > 0)) { contained = true; }
                ret &= contained;
            } else {
                ret &= (!v.shader_outside_printer_detection_enabled || !v.is_outside);
            }
            return ret;
        };

        for (GLVolume *vol : volumes.volumes) {
            if (!vol->is_modifier && !vol->is_wipe_tower && (!thumbnail_params.parts_only || vol->composite_id.volume_id >= 0)) {
                if (is_visible(*vol)) { visible_volumes.emplace_back(vol); }
            }
        }
        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: plate_idx %1% volumes size %2%, shader %3%, use_top_view=%4%, for_picking=%5%") % plate_idx %
                                       visible_volumes.size() % shader % (int)camera_view_angle_type % for_picking;
    } else {
        visible_volumes = volumes.volumes;
    }
    //BoundingBoxf3 volumes_box = plate_build_volume;
    BoundingBoxf3 volumes_box;
    volumes_box.min.z() = 0;
    volumes_box.max.z() = 0;
    if (!visible_volumes.empty()) {
        for (const GLVolume* vol : visible_volumes) {
            volumes_box.merge(vol->transformed_bounding_box());
        }
    }
    volumes_box.min.z() = -Slic3r::BuildVolume::SceneEpsilon;
    double width = volumes_box.max.x() - volumes_box.min.x();
    double depth = volumes_box.max.y() - volumes_box.min.y();
    double height = volumes_box.max.z() - volumes_box.min.z();
    volumes_box.max.x() = volumes_box.max.x() + width * 0.01f;
    volumes_box.min.x() = volumes_box.min.x() - width * 0.01f;
    volumes_box.max.y() = volumes_box.max.y() + depth * 0.01f;
    volumes_box.min.y() = volumes_box.min.y() - depth * 0.01f;
    volumes_box.max.z() = volumes_box.max.z() + height * 0.02f;
    volumes_box.min.z() = volumes_box.min.z() - height * 0.02f;

    Camera camera;
    camera.set_type(camera_type);
    //BBS modify scene box to plate scene bounding box
    //plate_build_volume.min(2) = - plate_build_volume.max(2);
    if (thumbnail_params.use_plate_box) {
        camera.set_scene_box(plate_build_volume);
    }

    camera.set_viewport(0, 0, thumbnail_data.width, thumbnail_data.height);
    camera.apply_viewport();

    //BoundingBoxf3 plate_box = plate->get_bounding_box(false);
    //plate_box.min.z() = 0.0;
    //plate_box.max.z() = 0.0;

    if (camera_view_angle_type == Camera::ViewAngleType::Top_Plate) {
        float center_x = (plate_build_volume.max(0) + plate_build_volume.min(0))/2;
        float center_y = (plate_build_volume.max(1) + plate_build_volume.min(1))/2;
        float distance_z = plate_build_volume.max(2) - plate_build_volume.min(2);
        Vec3d center(center_x, center_y, 0.f);
        double zoom_ratio, scale_x, scale_y;

        scale_x = ((double)thumbnail_data.width)/(plate_build_volume.max(0) - plate_build_volume.min(0));
        scale_y = ((double)thumbnail_data.height)/(plate_build_volume.max(1) - plate_build_volume.min(1));
        zoom_ratio = (scale_x <= scale_y)?scale_x:scale_y;
        camera.look_at(center + distance_z * Vec3d::UnitZ(), center, Vec3d::UnitY());
        camera.set_zoom(zoom_ratio);
        //camera.select_view("top");
    }
    else {
        camera.select_view(camera_view_angle_type);
        camera.zoom_to_box(volumes_box);
    }

    const Transform3d &view_matrix = camera.get_view_matrix();
    if (thumbnail_params.use_plate_box) {
        camera.apply_projection(plate_build_volume);
    }
    else {
        camera.apply_projection(volumes_box);
    }

    // Both passes draw with a shader, which is null until OpenGL has loaded the shaders or when one
    // failed to load.
    if (shader == nullptr) {
        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: shader is null (for_picking=%1%), return directly") % for_picking;
        return;
    }

    //if (thumbnail_params.transparent_background)
    glsafe(::glClearColor(0.f, 0.f, 0.f, 0.f));


    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    glsafe(::glEnable(GL_DEPTH_TEST));
    if (ban_light) {
        glsafe(::glDisable(GL_BLEND));
    }
    const Transform3d &projection_matrix = camera.get_projection_matrix();

    if (for_picking) {
        //if (OpenGLManager::can_multisample())
              // This flag is often ignored by NVIDIA drivers if rendering into a screen buffer.
        //    glsafe(::glDisable(GL_MULTISAMPLE));
        shader->start_using();

        glsafe(::glDisable(GL_BLEND));

        static const GLfloat INV_255 = 1.0f / 255.0f;

        // do not cull backfaces to show broken geometry, if any
        glsafe(::glDisable(GL_CULL_FACE));

        for (GLVolume* vol : visible_volumes) {
            // Object picking mode. Render the object with a color encoding the object index.
            // we reserve color = (0,0,0) for occluders (as the printbed)
            // so we shift volumes' id by 1 to get the proper color
            //BBS: remove the bed picking logic
            unsigned int id = vol->model_object_ID;
            //unsigned int id = 1 + volume.second.first;
            unsigned int r = (id & (0x000000FF << 0)) >> 0;
            unsigned int g = (id & (0x000000FF << 8)) >> 8;
            unsigned int b = (id & (0x000000FF << 16)) >> 16;
            unsigned int a = 0xFF;
            vol->model.set_color({(GLfloat)r * INV_255, (GLfloat)g * INV_255, (GLfloat)b * INV_255, (GLfloat)a * INV_255});
            /*curr_color[0] = (GLfloat)r * INV_255;
            curr_color[1] = (GLfloat)g * INV_255;
            curr_color[2] = (GLfloat)b * INV_255;
            curr_color[3] = (GLfloat)a * INV_255;
            shader->set_uniform("uniform_color", curr_color);*/

            const bool is_active = vol->is_active;
            vol->is_active = true;
            vol->picking   = true;

            const Transform3d model_matrix = vol->world_matrix();
            shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
            shader->set_uniform("projection_matrix", projection_matrix);
            vol->simple_render(shader, model_objects, extruder_colors);
            vol->is_active = is_active;
            vol->picking   = false;
        }

        //glsafe(::glDisableClientState(GL_NORMAL_ARRAY));
        //glsafe(::glDisableClientState(GL_VERTEX_ARRAY));

        glsafe(::glEnable(GL_CULL_FACE));

        //if (OpenGLManager::can_multisample())
        //    glsafe(::glEnable(GL_MULTISAMPLE));
    }
    else {
        shader->start_using();
        shader->set_uniform("emission_factor", 0.1f);
        shader->set_uniform("ban_light", ban_light);
        for (GLVolume* vol : visible_volumes) {
            //BBS set render color for thumbnails
            curr_color = vol->color;

            ColorRGBA new_color = adjust_color_for_rendering(curr_color);
            if (ban_light) {
                new_color[3] =(255 - (vol->extruder_id -1))/255.0f;
            }
            vol->model.set_color(new_color);
            shader->set_uniform("volume_world_matrix", vol->world_matrix());
            //BBS set all volume to orange
            //shader->set_uniform("uniform_color", orange);
            /*if (plate_idx > 0) {
                shader->set_uniform("uniform_color", orange);
            }
            else {
                shader->set_uniform("uniform_color", (vol->printable && !vol->is_outside) ? orange : gray);
            }*/
            // the volume may have been deactivated by an active gizmo
            const bool is_active = vol->is_active;
            vol->is_active = true;
            const Transform3d model_matrix = vol->world_matrix();
            shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
            shader->set_uniform("projection_matrix", projection_matrix);
            const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) * model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
            shader->set_uniform("view_normal_matrix", view_normal_matrix);
            // ORCA simple_render() brightens the painted colors of a selected volume
            // A thumbnail shows the filament colors, so the selection highlight must stay out of it
            const bool is_selected = vol->selected;
            vol->selected = false;
            vol->simple_render(shader,  model_objects, extruder_colors, ban_light);
            vol->selected = is_selected;
            vol->is_active = is_active;
        }
        shader->stop_using();
    }

    glsafe(::glDisable(GL_DEPTH_TEST));

    //don't render plate in thumbnail
    //plate->render( false, true, true);

    // restore background color
    //if (thumbnail_params.transparent_background)
    //    glsafe(::glClearColor(1.0f, 1.0f, 1.0f, 1.0f));
    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail: finished");

    // Puts the canvas viewport back in place of the thumbnail one set above. The CLI renders
    // thumbnails with no application and no plater, so there is no canvas viewport to restore.
    if (wxTheApp != nullptr)
        if (Plater *plater = wxGetApp().plater(); plater != nullptr)
            plater->get_camera().apply_viewport();
}

void GLCanvas3D::render_thumbnail_framebuffer(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params,
    PartPlateList& partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<ColorRGBA>& extruder_colors,
                                              GLShaderProgram *                  shader,
                                              Camera::EType                      camera_type,
                                              Camera::ViewAngleType              camera_view_angle_type,
                                              bool                               for_picking,
                                              bool                               ban_light)
{
    thumbnail_data.set(w, h);
    if (!thumbnail_data.is_valid())
        return;

    bool multisample = OpenGLManager::can_multisample();
    if (for_picking)
        multisample = false;
    //if (!multisample)
    //    glsafe(::glEnable(GL_MULTISAMPLE));

    GLint max_samples;
    glsafe(::glGetIntegerv(GL_MAX_SAMPLES, &max_samples));
    GLsizei num_samples = max_samples / 2;

    GLuint render_fbo;
    glsafe(::glGenFramebuffers(1, &render_fbo));
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, render_fbo));

    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail prepare: w %1%, h %2%, max_samples  %3%, render_fbo %4%") %w %h %max_samples % render_fbo;
    GLuint render_tex = 0;
    GLuint render_tex_buffer = 0;
    if (multisample) {
        // use renderbuffer instead of texture to avoid the need to use glTexImage2DMultisample which is available only since OpenGL 3.2
        glsafe(::glGenRenderbuffers(1, &render_tex_buffer));
        glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, render_tex_buffer));
        glsafe(::glRenderbufferStorageMultisample(GL_RENDERBUFFER, num_samples, GL_RGBA8, w, h));
        glsafe(::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, render_tex_buffer));
    }
    else {
        glsafe(::glGenTextures(1, &render_tex));
        glsafe(::glBindTexture(GL_TEXTURE_2D, render_tex));
        glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
        glsafe(::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, render_tex, 0));
    }

    GLuint render_depth;
    glsafe(::glGenRenderbuffers(1, &render_depth));
    glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, render_depth));
    if (multisample)
        glsafe(::glRenderbufferStorageMultisample(GL_RENDERBUFFER, num_samples, GL_DEPTH_COMPONENT24, w, h));
    else
        glsafe(::glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, w, h));

    glsafe(::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, render_depth));

    GLenum drawBufs[] = { GL_COLOR_ATTACHMENT0 };
    glsafe(::glDrawBuffers(1, drawBufs));

    if (::glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
        render_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type,
                                  for_picking, ban_light);

        if (multisample) {
            GLuint resolve_fbo;
            glsafe(::glGenFramebuffers(1, &resolve_fbo));
            glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, resolve_fbo));

            GLuint resolve_tex;
            glsafe(::glGenTextures(1, &resolve_tex));
            glsafe(::glBindTexture(GL_TEXTURE_2D, resolve_tex));
            glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
            glsafe(::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, resolve_tex, 0));

            glsafe(::glDrawBuffers(1, drawBufs));

            if (::glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
                glsafe(::glBindFramebuffer(GL_READ_FRAMEBUFFER, render_fbo));
                glsafe(::glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_fbo));
                glsafe(::glBlitFramebuffer(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR));

                glsafe(::glBindFramebuffer(GL_READ_FRAMEBUFFER, resolve_fbo));
                glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void*)thumbnail_data.pixels.data()));
            }

            glsafe(::glDeleteTextures(1, &resolve_tex));
            glsafe(::glDeleteFramebuffers(1, &resolve_fbo));
        }
        else
            glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void*)thumbnail_data.pixels.data()));

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
        debug_output_thumbnail(thumbnail_data);
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
    }
    else {
        BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail prepare: GL_FRAMEBUFFER not complete");
    }

    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, 0));
    glsafe(::glDeleteRenderbuffers(1, &render_depth));
    if (render_tex_buffer != 0)
        glsafe(::glDeleteRenderbuffers(1, &render_tex_buffer));
    if (render_tex != 0)
        glsafe(::glDeleteTextures(1, &render_tex));
    glsafe(::glDeleteFramebuffers(1, &render_fbo));

    //if (!multisample)
    //    glsafe(::glDisable(GL_MULTISAMPLE));
    BOOST_LOG_TRIVIAL(info) << boost::format("render_thumbnail prepare: finished");
}

void GLCanvas3D::render_thumbnail_framebuffer_ext(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params,
    PartPlateList& partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<ColorRGBA>& extruder_colors,
                                                  GLShaderProgram *                  shader,
                                                  Camera::EType                      camera_type,
                                                  Camera::ViewAngleType              camera_view_angle_type,
                                                  bool                               for_picking,
                                                  bool                               ban_light)
{
    thumbnail_data.set(w, h);
    if (!thumbnail_data.is_valid())
        return;

    bool multisample = OpenGLManager::can_multisample();
    if (for_picking)
        multisample = false;
    //if (!multisample)
    //    glsafe(::glEnable(GL_MULTISAMPLE));

    GLint max_samples;
    glsafe(::glGetIntegerv(GL_MAX_SAMPLES_EXT, &max_samples));
    GLsizei num_samples = max_samples / 2;

    GLuint render_fbo;
    glsafe(::glGenFramebuffersEXT(1, &render_fbo));
    glsafe(::glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, render_fbo));

    GLuint render_tex = 0;
    GLuint render_tex_buffer = 0;
    if (multisample) {
        // use renderbuffer instead of texture to avoid the need to use glTexImage2DMultisample which is available only since OpenGL 3.2
        glsafe(::glGenRenderbuffersEXT(1, &render_tex_buffer));
        glsafe(::glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, render_tex_buffer));
        glsafe(::glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, num_samples, GL_RGBA8, w, h));
        glsafe(::glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_RENDERBUFFER_EXT, render_tex_buffer));
    }
    else {
        glsafe(::glGenTextures(1, &render_tex));
        glsafe(::glBindTexture(GL_TEXTURE_2D, render_tex));
        glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
        glsafe(::glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, render_tex, 0));
    }

    GLuint render_depth;
    glsafe(::glGenRenderbuffersEXT(1, &render_depth));
    glsafe(::glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, render_depth));
    if (multisample)
        glsafe(::glRenderbufferStorageMultisampleEXT(GL_RENDERBUFFER_EXT, num_samples, GL_DEPTH_COMPONENT24, w, h));
    else
        glsafe(::glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT, w, h));

    glsafe(::glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, render_depth));

    GLenum drawBufs[] = { GL_COLOR_ATTACHMENT0_EXT };
    glsafe(::glDrawBuffers(1, drawBufs));

    if (::glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT) {
        render_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type,
                                  for_picking,
                                  ban_light);

        if (multisample) {
            GLuint resolve_fbo;
            glsafe(::glGenFramebuffersEXT(1, &resolve_fbo));
            glsafe(::glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, resolve_fbo));

            GLuint resolve_tex;
            glsafe(::glGenTextures(1, &resolve_tex));
            glsafe(::glBindTexture(GL_TEXTURE_2D, resolve_tex));
            glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
            glsafe(::glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, resolve_tex, 0));

            glsafe(::glDrawBuffers(1, drawBufs));

            if (::glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) == GL_FRAMEBUFFER_COMPLETE_EXT) {
                glsafe(::glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, render_fbo));
                glsafe(::glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, resolve_fbo));
                glsafe(::glBlitFramebufferEXT(0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_LINEAR));

                glsafe(::glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, resolve_fbo));
                glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void*)thumbnail_data.pixels.data()));
            }

            glsafe(::glDeleteTextures(1, &resolve_tex));
            glsafe(::glDeleteFramebuffersEXT(1, &resolve_fbo));
        }
        else
            glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void*)thumbnail_data.pixels.data()));

#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
        debug_output_thumbnail(thumbnail_data);
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
    }

    glsafe(::glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0));
    glsafe(::glDeleteRenderbuffersEXT(1, &render_depth));
    if (render_tex_buffer != 0)
        glsafe(::glDeleteRenderbuffersEXT(1, &render_tex_buffer));
    if (render_tex != 0)
        glsafe(::glDeleteTextures(1, &render_tex));
    glsafe(::glDeleteFramebuffersEXT(1, &render_fbo));

    //if (!multisample)
    //    glsafe(::glDisable(GL_MULTISAMPLE));
}

void GLCanvas3D::render_thumbnail_legacy(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params, PartPlateList &partplate_list, ModelObjectPtrs& model_objects, const GLVolumeCollection& volumes, std::vector<ColorRGBA>& extruder_colors, GLShaderProgram* shader, Camera::EType camera_type,
                                         Camera::ViewAngleType              camera_view_angle_type,
                                         bool                               for_picking,
                                         bool                               ban_light)
{
    // check that thumbnail size does not exceed the default framebuffer size
    /*const Size& cnv_size = get_canvas_size();
    unsigned int cnv_w = (unsigned int)cnv_size.get_width();
    unsigned int cnv_h = (unsigned int)cnv_size.get_height();
    if (w > cnv_w || h > cnv_h) {
        float ratio = std::min((float)cnv_w / (float)w, (float)cnv_h / (float)h);
        w = (unsigned int)(ratio * (float)w);
        h = (unsigned int)(ratio * (float)h);
    }*/

    thumbnail_data.set(w, h);
    if (!thumbnail_data.is_valid())
        return;

    render_thumbnail_internal(thumbnail_data, thumbnail_params, partplate_list, model_objects, volumes, extruder_colors, shader, camera_type, camera_view_angle_type, for_picking,
                              ban_light);

    glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, (void*)thumbnail_data.pixels.data()));
#if ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
    debug_output_thumbnail(thumbnail_data);
#endif // ENABLE_THUMBNAIL_GENERATOR_DEBUG_OUTPUT
}

//BBS: GUI refractor

void GLCanvas3D::_update_slice_error_status()
{
    _set_warning_notification_if_needed(EWarning::ToolHeightOutside);
    _set_warning_notification_if_needed(EWarning::ToolpathOutside);
    _set_warning_notification_if_needed(EWarning::GCodeConflict);
    _set_warning_notification_if_needed(EWarning::MultiExtruderPrintableError);
    _set_warning_notification_if_needed(EWarning::MultiExtruderHeightOutside);
    _set_warning_notification_if_needed(EWarning::FilamentUnPrintableOnFirstLayer);
}

void GLCanvas3D::_switch_toolbars_icon_filename()
{
    BackgroundTexture::Metadata background_data;
    const bool token_toolbar = m_canvas_type == CanvasView3D && !m_design_canvas;
    background_data.filename = token_toolbar ? (m_is_dark ? "porca_toolbar_dark.png" : "porca_toolbar_light.png") :
        (m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png");
    background_data.left = background_data.top = background_data.right = background_data.bottom = token_toolbar ? 90 : 16;
    m_main_toolbar.init(background_data);
    m_assemble_view_toolbar.init(background_data);
    m_separator_toolbar.init(background_data);
    // Sidebar chrome keeps its own background and hit geometry.
    background_data.filename = m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png";
    background_data.left = background_data.top = background_data.right = background_data.bottom = 16;
    collapse_toolbar().init(background_data);

    // main toolbar
    {
        GLToolbarItem* item;
        item = m_main_toolbar.get_item("add");
        item->set_icon_filename(m_is_dark ? "toolbar_open_dark.svg" : "toolbar_open.svg");

        item = m_main_toolbar.get_item("addplate");
        item->set_icon_filename(m_is_dark ? "toolbar_add_plate_dark.svg" : "toolbar_add_plate.svg");

        item = m_main_toolbar.get_item("orient");
        item->set_icon_filename(m_is_dark ? "toolbar_orient_dark.svg" : "toolbar_orient.svg");

        item = m_main_toolbar.get_item("addplate");
        item->set_icon_filename(m_is_dark ? "toolbar_add_plate_dark.svg" : "toolbar_add_plate.svg");

        item = m_main_toolbar.get_item("arrange");
        item->set_icon_filename(m_is_dark ? "toolbar_arrange_dark.svg" : "toolbar_arrange.svg");

        item = m_main_toolbar.get_item("more");
        item->set_icon_filename(m_is_dark ? "instance_add_dark.svg" : "instance_add.svg");

        item = m_main_toolbar.get_item("fewer");
        item->set_icon_filename(m_is_dark ? "instance_remove_dark.svg" : "instance_remove.svg");

        item = m_main_toolbar.get_item("splitobjects");
        item->set_icon_filename(m_is_dark ? "split_objects_dark.svg" : "split_objects.svg");

        item = m_main_toolbar.get_item("splitvolumes");
        item->set_icon_filename(m_is_dark ? "split_parts_dark.svg" : "split_parts.svg");

        item = m_main_toolbar.get_item("layersediting");
        item->set_icon_filename(m_is_dark ? "toolbar_variable_layer_height_dark.svg" : "toolbar_variable_layer_height.svg");
    }

    // assemble view toolbar
    {
        GLToolbarItem* item;
        item = m_assemble_view_toolbar.get_item("assembly_view");
        item->set_icon_filename(m_is_dark ? "toolbar_assemble_dark.svg" : "toolbar_assemble.svg");
    }
}
bool GLCanvas3D::_init_toolbars()
{
    if (!_init_main_toolbar())
        return false;

    //BBS: GUI refractor
    if (!_init_assemble_view_toolbar())
        return false;

    if (!_init_return_toolbar())
        return false;

    if (!_init_separator_toolbar())
        return false;

    if (!_init_select_plate_toolbar())
        return false;

#if 0
    if (!_init_view_toolbar())
        return false;
#endif

    if (!_init_collapse_toolbar())
        return false;

    return true;
}

//BBS: GUI refactor: GLToolbar
void GLCanvas3D::force_main_toolbar_left_action(int item_id)
{
    // Pressing an invisible toggable item disables every other item with no pressed icon to show why, so a
    // hidden layer editing button only toggles layer editing.
    if (item_id >= 0 && item_id == get_main_toolbar_item_id("layersediting") && !m_main_toolbar.is_item_visible("layersediting")) {
        if (m_canvas != nullptr)
            wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_LAYERSEDITING));
        return;
    }
    m_main_toolbar.force_left_action(item_id, *this);
}

bool GLCanvas3D::is_toolbar_item_available(const std::string& id) const
{
    if (id == "layersediting")
        return current_printer_technology() == ptFFF;
    const GLGizmosManager::EType gizmo = GLGizmosManager::gizmo_type_of(id);
    return gizmo == GLGizmosManager::Undefined || m_gizmos.is_bar_item_available(gizmo);
}

void GLCanvas3D::apply_toolbar_layout()
{
    // An uninitialised canvas reads the layout when it initialises.
    if (m_canvas_type != CanvasView3D || !m_initialized || !m_main_toolbar.is_enabled() || !_set_current())
        return;

    const ToolbarLayout layout = load_toolbar_layout();
    const GLGizmosManager::EType current = m_gizmos.get_current_type();
    if (current != GLGizmosManager::Undefined && layout.gizmos.hidden.count(GLGizmosManager::gizmo_id(current)) != 0)
        m_gizmos.reset_all_states();

    // The rebuild deletes the items: close what they own and drop the highlighter's pointer first.
    _deactivate_arrange_menu();
    _deactivate_layersediting_menu();
    m_toolbar_highlighter.invalidate();
    _init_main_toolbar();
    m_main_toolbar.set_icon_dirty();
    m_gizmos.set_bar_layout(layout.gizmos, layout.groups);

    set_as_dirty();
    request_extra_frame();
}

void GLCanvas3D::close_toolbar_group_lists()
{
    m_main_toolbar.close_group_list();
    m_gizmos.close_group_list();
    set_as_dirty();
    request_extra_frame();
}

bool GLCanvas3D::_init_main_toolbar()
{
    if (!m_main_toolbar.is_enabled())
        return true;

    BackgroundTexture::Metadata background_data;
    const bool token_toolbar = m_canvas_type == CanvasView3D && !m_design_canvas;
    background_data.filename = token_toolbar ? (m_is_dark ? "porca_toolbar_dark.png" : "porca_toolbar_light.png") :
        (m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png");
    background_data.left = background_data.top = background_data.right = background_data.bottom = token_toolbar ? 90 : 16;

    if (!m_main_toolbar.init(background_data))
    {
        // unable to init the toolbar texture, disable it
        m_main_toolbar.set_enabled(false);
        return true;
    }
    // init arrow
    if (!m_main_toolbar.init_arrow("toolbar_arrow.svg"))
        BOOST_LOG_TRIVIAL(error) << "Main toolbar failed to load arrow texture.";

    // m_gizmos is created at constructor, thus we can init arrow here.
    if (!m_gizmos.init_arrow("toolbar_arrow.svg"))
        BOOST_LOG_TRIVIAL(error) << "Gizmos manager failed to load arrow texture.";

    m_main_toolbar.set_layout_type(GLToolbar::Layout::Horizontal);
    //BBS: main toolbar is at the top and left, we don't need the rounded-corner effect at the right side and the top side
    m_main_toolbar.set_horizontal_orientation(GLToolbar::Layout::HO_Right);
    m_main_toolbar.set_vertical_orientation(GLToolbar::Layout::VO_Top);
    m_main_toolbar.set_border(4.0f);
    m_main_toolbar.set_corner_radius(GLToolbar::Top_Corner_Radius);
    m_main_toolbar.set_separator_size(4);
    m_main_toolbar.set_gap_size(4);

    m_main_toolbar.del_all_item();

    GLToolbarItem::Data item;

    item.name = "add";
    item.icon_filename = m_is_dark ? "toolbar_open_dark.svg" : "toolbar_open.svg";
    item.sprite_id = 0;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_ADD)); };
    item.enabling_callback = []()->bool {return wxGetApp().plater()->can_add_model(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "addplate";
    item.icon_filename = m_is_dark ? "toolbar_add_plate_dark.svg" : "toolbar_add_plate.svg";
    item.tooltip = _utf8(L("Add plate"));
    item.sprite_id++;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_ADD_PLATE)); };
    item.enabling_callback = []()->bool {return wxGetApp().plater()->can_add_plate(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    if (token_toolbar) {
        item.name = "addstage";
        item.icon_filename = "toolbar_add_stage.svg";
        item.tooltip = _u8L("Add stage…");
        item.sprite_id++;
        item.left.action_callback = []() {
            wxWeakRef<Plater> weak(wxGetApp().plater());
            if (weak) weak->CallAfter([weak]() {
                if (weak && !weak->IsBeingDeleted()) weak->create_workspace_stage();
            });
        };
        item.enabling_callback = []() {
            const auto* plater = wxGetApp().plater();
            return plater && plater->printer_technology() == ptFFF && !plater->is_background_process_slicing();
        };
        if (!m_main_toolbar.add_item(item))
            return false;
    }

    item.name = "orient";
    item.icon_filename = m_is_dark ? "toolbar_orient_dark.svg" : "toolbar_orient.svg";
    item.sprite_id++;
    item.left.render_callback = nullptr;
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_arrange(); };
    item.left.toggable = false;  // allow right mouse click
    //BBS: GUI refactor: adjust the main toolbar position
    item.left.action_callback = [this]() {
        if (m_canvas != nullptr)
        {
            wxGetApp().plater()->set_prepare_state(Job::PREPARE_STATE_DEFAULT);
            wxGetApp().plater()->orient();
            //BBS do not show orient menu
            //_render_orient_menu(left, right, bottom, top);
            NetworkAgent* agent = GUI::wxGetApp().getAgent();
            if (agent) agent->track_update_property("auto_orient", std::to_string(++auto_orient_count));
        }
    };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "arrange";
    item.icon_filename = m_is_dark ? "toolbar_arrange_dark.svg" : "toolbar_arrange.svg";
    item.sprite_id++;
    item.left.action_callback = []() {};
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_arrange(); };
    item.left.toggable = true;
    //BBS: GUI refactor: adjust the main toolbar position
    item.left.render_callback = [this](float left, float right, float bottom, float top) {
        if (m_canvas != nullptr)
        {
            _render_arrange_menu(left, right, bottom, top);
            //_render_arrange_menu(0.5f * (left + right));
        }
    };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.right.toggable = false;
    item.right.render_callback = GLToolbarItem::Default_Render_Callback;

    if (!m_main_toolbar.add_separator())
        return false;

    item.name = "align";
    item.icon_filename = "toolbar_align.svg";
    item.tooltip = _u8L("Align objects");
    item.sprite_id++;
    item.left.render_callback = nullptr;
    item.left.toggable = false;
    item.left.action_callback = [] { wxGetApp().plater()->align_selection(); };
    item.enabling_callback = [] { return can_align_selection(*wxGetApp().plater()); };
    if (!m_main_toolbar.add_item(item)) return false;

    item.name = "fillplate";
    item.icon_filename = "toolbar_fill_plate.svg";
    item.tooltip = _u8L("Fill plate");
    item.sprite_id++;
    item.left.action_callback = [] { wxGetApp().plater()->fill_bed_with_instances(); };
    item.enabling_callback = [] { return can_fill_plate(*wxGetApp().plater()); };
    if (!m_main_toolbar.add_item(item)) return false;

    item.name = "more";
    item.tooltip.clear();
    item.icon_filename = m_is_dark ? "instance_add_dark.svg" : "instance_add.svg";
    item.sprite_id++;
    item.left.render_callback = nullptr;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_MORE)); };
    item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
    item.left.toggable = false;
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_increase_instances(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "fewer";
    item.icon_filename = m_is_dark ? "instance_remove_dark.svg" : "instance_remove.svg";
    item.sprite_id++;
    item.left.render_callback = nullptr;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_FEWER)); };
    item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
    item.left.toggable = false;
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_decrease_instances(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "splitobjects";
    item.icon_filename = m_is_dark ? "split_objects_dark.svg" : "split_objects.svg";
    item.tooltip = _utf8(L("Split to objects"));
    item.sprite_id++;
    item.left.render_callback = nullptr;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_SPLIT_OBJECTS)); };
    item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
    item.left.toggable = false;
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_split_to_objects(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "splitvolumes";
    item.icon_filename = m_is_dark ? "split_parts_dark.svg" : "split_parts.svg";
    item.tooltip = _utf8(L("Split to parts"));
    item.sprite_id++;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_SPLIT_VOLUMES)); };
    item.visibility_callback = GLToolbarItem::Default_Visibility_Callback;
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_split_to_volumes(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    item.name = "layersediting";
    item.icon_filename = m_is_dark ? "toolbar_variable_layer_height_dark.svg" : "toolbar_variable_layer_height.svg";
    item.tooltip = _utf8(L("Variable layer height"));
    item.sprite_id++;
    item.left.toggable = true; // ORCA Closes popup if other toolbar icon clicked and it allows closing popup when clicked its button
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLTOOLBAR_LAYERSEDITING)); };
    item.visibility_callback = [this]()->bool {
        bool res = current_printer_technology() == ptFFF;
        // turns off if changing printer technology
        if (!res && m_main_toolbar.is_item_visible("layersediting") && m_main_toolbar.is_item_pressed("layersediting"))
            force_main_toolbar_left_action(get_main_toolbar_item_id("layersediting"));

        return res;
    };
    item.enabling_callback = []()->bool { return wxGetApp().plater()->can_layers_editing(); };
    if (!m_main_toolbar.add_item(item))
        return false;

    const ToolbarLayout layout = load_toolbar_layout();
    m_main_toolbar.apply_layout(layout.main);
    m_main_toolbar.set_groups(layout.groups);

    update_shortcut_tooltips();
    return true;
}

void GLCanvas3D::update_shortcut_tooltips()
{
    const ShortcutRegistry& shortcuts = wxGetApp().shortcuts();
    m_main_toolbar.set_tooltip(m_main_toolbar.get_item_id("add"), shortcuts.with_key(_u8L("Add"), Shortcut::ImportModel));
    m_main_toolbar.set_tooltip(m_main_toolbar.get_item_id("orient"), shortcuts.with_key(_u8L("Auto orient all/selected objects"), Shortcut::Orient) + "\n" + shortcuts.with_key(_u8L("Auto orient all objects on current plate"), Shortcut::OrientPlate));
    m_main_toolbar.set_tooltip(m_main_toolbar.get_item_id("arrange"), shortcuts.with_key(_u8L("Arrange all objects"), Shortcut::Arrange) + "\n" + shortcuts.with_key(_u8L("Arrange objects on selected plates"), Shortcut::ArrangePlate));
    m_main_toolbar.set_tooltip(m_main_toolbar.get_item_id("more"), shortcuts.with_key(_u8L("Add instance"), Shortcut::AddInstance));
    m_main_toolbar.set_tooltip(m_main_toolbar.get_item_id("fewer"), shortcuts.with_key(_u8L("Remove instance"), Shortcut::RemoveInstance));
}

//BBS: GUI refactor: GLToolbar
bool GLCanvas3D::_init_select_plate_toolbar()
{
    std::string path = resources_dir() + "/images/";
    IMToolbarItem* item = new IMToolbarItem();
    // ORCA add dark mode support and load images with 2x resolution to prevent blurry image on hi-dpi screens
    std::string    ext  = m_is_dark ? "_dark.svg" : ".svg";
    bool result      = item->image_stats.load_from_svg_file(   path + "im_all_plates_stats"   + ext, false, false, false, 200);
    result = result && item->image_idle.load_from_svg_file(    path + "im_all_plates_idle"    + ext, false, false, false, 200);
    result = result && item->image_slicing.load_from_svg_file( path + "im_all_plates_slicing" + ext, false, false, false, 200);
    result = result && item->image_failed.load_from_svg_file(  path + "im_all_plates_failed"  + ext, false, false, false, 200);
    m_sel_plate_toolbar.m_all_plates_stats_item = item;

    return result;
}

void GLCanvas3D::_update_select_plate_toolbar_stats_item(bool force_selected) {
    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    if (plate_list.get_nonempty_plate_list().size() > 1)
        m_sel_plate_toolbar.show_stats_item = true;
    else
        m_sel_plate_toolbar.show_stats_item = false;

    if (force_selected && m_sel_plate_toolbar.show_stats_item && m_sel_plate_toolbar.m_all_plates_stats_item)
        m_sel_plate_toolbar.m_all_plates_stats_item->selected = true;
}

bool GLCanvas3D::_update_imgui_select_plate_toolbar()
{
    // A changed slice badge may dirty this even when movement itself does not.
    // Keep thumbnail rendering out of the pointer-motion path in either case.
    if (is_workspace_dragging())
        return false;
    if (!m_sel_plate_toolbar.is_enabled()) {
        return false;
    }

    const auto& p_plater = wxGetApp().plater();
    if (!p_plater) {
        return false;
    }

    if (!p_plater->is_plate_toolbar_image_dirty()) {
        return false;
    }

    if (!p_plater->is_gcode_3mf()) { 
        p_plater->update_all_plate_thumbnails(true);
    }

    _update_select_plate_toolbar_stats_item();

    m_sel_plate_toolbar.del_all_item();

    PartPlateList& plate_list = p_plater->get_partplate_list();
    for (int i = 0; i < plate_list.get_plate_count(); i++) {
        IMToolbarItem* item = new IMToolbarItem();
        if (PartPlate* plate = plate_list.get_plate(i))
            item->set_thumbnail(plate->thumbnail_data);
        m_sel_plate_toolbar.m_items.push_back(item);
    }
    p_plater->clear_plate_toolbar_image_dirty();
    m_sel_plate_toolbar.is_display_scrollbar = false;
    return true;
}

//BBS: GUI refactor
//init the assemble view toolbar on the top
bool GLCanvas3D::_init_assemble_view_toolbar()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": enter,  m_assemble_view_toolbar.is_enabled=" << m_assemble_view_toolbar.is_enabled() << "\n";
    if (!m_assemble_view_toolbar.is_enabled())
        return true;

    BackgroundTexture::Metadata background_data;
    const bool token_toolbar = m_canvas_type == CanvasView3D && !m_design_canvas;
    background_data.filename = token_toolbar ? (m_is_dark ? "porca_toolbar_dark.png" : "porca_toolbar_light.png") :
        (m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png");
    background_data.left = background_data.top = background_data.right = background_data.bottom = token_toolbar ? 90 : 16;

    if (!m_assemble_view_toolbar.init(background_data))
    {
        // unable to init the toolbar texture, disable it
        m_assemble_view_toolbar.set_enabled(false);
        return true;
    }

    m_assemble_view_toolbar.set_layout_type(GLToolbar::Layout::Horizontal);
    //BBS: assemble toolbar is at the top and right, we don't need the rounded-corner effect at the left side and the top side
    m_assemble_view_toolbar.set_horizontal_orientation(GLToolbar::Layout::HO_Left);
    m_assemble_view_toolbar.set_vertical_orientation(GLToolbar::Layout::VO_Top);
    m_assemble_view_toolbar.set_border(4.0f);
    m_assemble_view_toolbar.set_corner_radius(GLToolbar::Top_Corner_Radius);
    m_assemble_view_toolbar.set_separator_size(10);
    m_assemble_view_toolbar.set_gap_size(4);

    m_assemble_view_toolbar.del_all_item();

    GLToolbarItem::Data item;
    item.name = "assembly_view";
    item.icon_filename = m_is_dark ? "toolbar_assemble_dark.svg" : "toolbar_assemble.svg";
    item.tooltip = _utf8(L("Assembly View"));
    item.sprite_id = 1;
    item.left.toggable = false;
    item.left.action_callback = [this]() { if (m_canvas != nullptr) wxPostEvent(m_canvas, SimpleEvent(EVT_GLVIEWTOOLBAR_ASSEMBLE)); };
    item.left.render_callback = GLToolbarItem::Default_Render_Callback;
    item.visible = true;
    item.visibility_callback = []()->bool { return true; };
    item.enabling_callback = []()->bool {
        return wxGetApp().plater()->has_assmeble_view();
    };
    if (!m_assemble_view_toolbar.add_item(item))
        return false;

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << ": Finished Successfully\n";
    return true;
}

bool GLCanvas3D::_init_return_toolbar()
{
    if (!m_return_toolbar.is_enabled())
        return true;

    return m_return_toolbar.init();
}

bool GLCanvas3D::_init_separator_toolbar()
{
    if (!m_separator_toolbar.is_enabled())
        return true;

    BackgroundTexture::Metadata background_data;
    background_data.filename = m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png";
    // The separator sits between other toolbars, so it keeps square corners (no corner radius) and
    // samples only the square center of the texture.
    background_data.left = 16;
    background_data.top = 16;
    background_data.right = 16;
    background_data.bottom = 16;

    if (!m_separator_toolbar.init(background_data))
    {
        // unable to init the toolbar texture, disable it
        m_separator_toolbar.set_enabled(false);
        return true;
    }

    m_separator_toolbar.set_layout_type(GLToolbar::Layout::Horizontal);
    //BBS: assemble toolbar is at the top and right, we don't need the rounded-corner effect at the left side and the top side
    m_separator_toolbar.set_horizontal_orientation(GLToolbar::Layout::HO_Left);
    m_separator_toolbar.set_vertical_orientation(GLToolbar::Layout::VO_Top);
    m_separator_toolbar.set_border(4.0f);

    m_separator_toolbar.del_all_item();

    GLToolbarItem::Data sperate_item;
    sperate_item.name = "start_seperator";
    sperate_item.icon_filename = "seperator.svg";
    sperate_item.sprite_id = 0;
    sperate_item.left.action_callback = []() {};
    sperate_item.visibility_callback = []()->bool { return true; };
    sperate_item.enabling_callback = []()->bool { return false; };
    if (!m_separator_toolbar.add_item(sperate_item))
        return false;

     return true;
}


// BBS
#if 0
bool GLCanvas3D::_init_view_toolbar()
{
    return wxGetApp().plater()->init_view_toolbar();
}
#endif

bool GLCanvas3D::_init_collapse_toolbar()
{
    if (m_collapse_toolbar == nullptr)
        return wxGetApp().plater()->init_collapse_toolbar();

    // Its owner laid it out; the background needs the GL context.
    BackgroundTexture::Metadata background_data;
    background_data.filename = m_is_dark ? "toolbar_background_dark.png" : "toolbar_background.png";
    background_data.left = background_data.top = background_data.right = background_data.bottom = 16;
    return m_collapse_toolbar->init(background_data);
}

bool GLCanvas3D::_set_current()
{
    return m_context != nullptr && m_canvas->SetCurrent(*m_context);
}

void GLCanvas3D::_resize(unsigned int w, unsigned int h)
{
    if (m_canvas == nullptr && m_context == nullptr)
        return;

    const std::array<unsigned int, 2> new_size = { w, h };
    if (m_old_size == new_size)
        return;

    m_old_size = new_size;

    auto* imgui = wxGetApp().imgui();
    imgui->set_display_size(static_cast<float>(w), static_cast<float>(h));

    //BBS reduce render
    if (m_last_w == w && m_last_h == h) {
        return;
    }

    m_last_w = w;
    m_last_h = h;

    set_imgui_scaling();

    this->request_extra_frame();

    // ensures that this canvas is current
    _set_current();
}

void GLCanvas3D::set_imgui_scaling()
{
    float font_size = wxGetApp().em_unit();

#ifdef _WIN32
    // On Windows, if manually scaled here, rendering issues can occur when the system's Display
    // scaling is greater than 300% as the font's size gets to be to large. So, use imgui font
    // scaling instead (see: ImGuiWrapper::init_font() and issue #3401)
    font_size *= (font_size > 30.0f) ? 1.0f : 1.5f;
#else
    font_size *= 1.5f;
#endif

#if ENABLE_RETINA_GL
    wxGetApp().imgui()->set_scaling(font_size, 1.0f, m_retina_helper->get_scale_factor());
#else
    wxGetApp().imgui()->set_scaling(font_size, m_canvas->GetContentScaleFactor(), 1.0f);
#endif
}

BoundingBoxf3 GLCanvas3D::_max_bounding_box(bool include_gizmos, bool include_bed_model, bool include_plates) const
{
    BoundingBoxf3 bb = volumes_bounding_box();

    // The following is a workaround for gizmos not being taken in account when calculating the tight camera frustrum
    // A better solution would ask the gizmo manager for the bounding box of the current active gizmo, if any
    if (include_gizmos && m_gizmos.is_running())
    {
        BoundingBoxf3 sel_bb = m_selection.get_bounding_box();
        Vec3d sel_bb_center = sel_bb.center();
        Vec3d extend_by = sel_bb.max_size() * Vec3d::Ones();
        bb.merge(BoundingBoxf3(sel_bb_center - extend_by, sel_bb_center + extend_by));
    }

    bb.merge(include_bed_model ? m_bed.extended_bounding_box() : m_bed.build_volume().bounding_volume());
    if (include_plates) {
        auto& plates = wxGetApp().plater()->get_partplate_list();
        bb.merge(plates.get_bounding_box());
        if (m_canvas_type == CanvasView3D && !m_design_canvas && plates.independent_setups())
            for (const auto& stage : plates.stages()) {
                const auto bounds = plates.stage_bounds(stage.id);
                if (bounds.defined) bb.merge(BoundingBoxf3(Vec3d(bounds.min.x(), bounds.min.y(), -3.),
                    Vec3d(bounds.max.x(), bounds.max.y(), 0.)));
            }
    }

    if (!m_main_toolbar.is_enabled()) {
        const BoundingBoxf3& toolpath_bb = m_gcode_viewer.get_max_bounding_box();
        if (toolpath_bb.max_size() > 0.f)
            bb.merge(toolpath_bb);
        else
            bb.merge(m_gcode_viewer.get_shell_bounding_box());
    }

    if ((m_canvas_type == CanvasView3D) && (fff_print()->config().print_sequence == PrintSequence::ByObject)) {
        float height_to_lid, height_to_rod;
        wxGetApp().plater()->get_partplate_list().get_height_limits(height_to_lid, height_to_rod);
        bb.max.z() = std::max(bb.max.z(), (double)height_to_lid);
    }

    return bb;
}

void GLCanvas3D::_zoom_to_box(const BoundingBoxf3& box, double margin_factor)
{
    wxGetApp().plater()->get_camera().zoom_to_box(box, margin_factor);
    m_dirty = true;
}

void GLCanvas3D::_update_camera_zoom(double zoom)
{
    wxGetApp().plater()->get_camera().update_zoom(zoom);
    m_dirty = true;
}

void GLCanvas3D::_refresh_if_shown_on_screen(bool scene_dirty)
{
    if (_is_shown_on_screen()) {
        const Size& cnv_size = get_canvas_size();
        _resize((unsigned int)cnv_size.get_width(), (unsigned int)cnv_size.get_height());

        // Because of performance problems on macOS, where PaintEvents are not delivered
        // frequently enough, we render here directly when we can.
        _render_frame(scene_dirty);
    }
}

void GLCanvas3D::_picking_pass()
{
    if (!m_picking_enabled || m_mouse.dragging || m_mouse.position == Vec2d(DBL_MAX, DBL_MAX) || m_gizmos.is_dragging()) {
#if ENABLE_RAYCAST_PICKING_DEBUG
        ImGuiWrapper& imgui = *wxGetApp().imgui();
        imgui.begin(std::string("Hit result"), ImGuiWindowFlags_AlwaysAutoResize);
        imgui.text("Picking disabled");
        imgui.end();
#endif // ENABLE_RAYCAST_PICKING_DEBUG
        return;
    }

    m_hover_volume_idxs.clear();
    m_hover_plate_idxs.clear();

    // Orca: Picking and camera navigation must interpret the active gizmo clipping plane identically.
    const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
    const SceneRaycaster::HitResult hit = m_scene_raycaster.hit(m_mouse.position, wxGetApp().plater()->get_camera(), &clipping_plane);
    if (hit.is_valid()) {
        switch (hit.type)
        {
        case SceneRaycaster::EType::Volume:
        {
            if (0 <= hit.raycaster_id && hit.raycaster_id < (int)m_volumes.volumes.size()) {
                const GLVolume* volume = m_volumes.volumes[hit.raycaster_id];
                if (volume->is_active && !volume->disabled && (volume->composite_id.volume_id >= 0 || m_render_sla_auxiliaries)) {
                    // do not add the volume id if CTRL is pressed while a gizmo that does not allow Ctrl+click selection is active
                    if (m_gizmos.is_allow_multi_select_parts_or_objects() || !Slic3r::GUI::get_key_state(WXK_CONTROL))
                        m_hover_volume_idxs.emplace_back(hit.raycaster_id);
                    m_gizmos.set_hover_id(-1);
                }
            }
            else
                assert(false);

            break;
        }
        case SceneRaycaster::EType::Gizmo:
        case SceneRaycaster::EType::FallbackGizmo:
        {
            const Size& cnv_size = get_canvas_size();
            const bool inside = 0 <= m_mouse.position.x() && m_mouse.position.x() < cnv_size.get_width() &&
                0 <= m_mouse.position.y() && m_mouse.position.y() < cnv_size.get_height();
            m_gizmos.set_hover_id(inside ? hit.raycaster_id : -1);
            break;
        }
        case SceneRaycaster::EType::Bed:
        {
            // BBS: add plate picking logic
            int plate_hover_id = hit.raycaster_id;
            if (plate_hover_id >= 0 && plate_hover_id < PartPlateList::MAX_PLATES_COUNT * PartPlate::GRABBER_COUNT) {
                wxGetApp().plater()->get_partplate_list().set_hover_id(plate_hover_id);
                m_hover_plate_idxs.emplace_back(plate_hover_id);
            } else {
                wxGetApp().plater()->get_partplate_list().reset_hover_id();
            }
            m_gizmos.set_hover_id(-1);
            break;
        }
        default:
        {
            assert(false);
            break;
        }
        }
    }
    else
        m_gizmos.set_hover_id(-1);

    _update_volumes_hover_state();

    // Orca: the variable layer height tool shows where a press would paint: the band is drawn on the object
    // under the cursor, as it is for the cursor on a bar. Not where the press does not reach the scene.
    if (is_layers_editing_enabled() && m_layers_editing.state != LayersEditing::Editing &&
        hit.type == SceneRaycaster::EType::Volume && !m_hover_volume_idxs.empty() &&
        !wxGetApp().imgui()->want_mouse() && !_is_mouse_over_top_toolbar(m_mouse.position) &&
        !m_layers_editing.bar_rect_contains(*this, (float)m_mouse.position.x(), (float)m_mouse.position.y())) {
        const GLVolume& hover_volume = *m_volumes.volumes[get_first_hover_volume_idx()];
        if (!hover_volume.is_modifier) {
            // As a press does, show the object under the cursor, if it has a bar of its own. This also takes in
            // a selection changed since the last frame drawn.
            _update_layers_editing_objects(false, hover_volume.object_idx());
            if (m_layers_editing.is_painted_object(hover_volume.object_idx()))
                m_layers_editing.hover_z = std::min(hit.position.z(), m_layers_editing.object_max_z());
        }
    }

    // IMEX ghost picking runs unconditionally after the normal pass: ghosts visually
    // occlude the main volumes, so their tooltip/click handling must fire even when a
    // regular volume hit also occurred underneath.
    _picking_pass_imex_ghosts();

#if ENABLE_RAYCAST_PICKING_DEBUG
    ImGuiWrapper& imgui = *wxGetApp().imgui();
    imgui.begin(std::string("Hit result"), ImGuiWindowFlags_AlwaysAutoResize);
    std::string object_type = "None";
    switch (hit.type)
    {
    case SceneRaycaster::EType::Bed:   { object_type = "Bed"; break; }
    case SceneRaycaster::EType::Gizmo: { object_type = "Gizmo element"; break; }
    case SceneRaycaster::EType::FallbackGizmo: { object_type = "Gizmo2 element"; break; }
    case SceneRaycaster::EType::Volume:
    {
        if (m_volumes.volumes[hit.raycaster_id]->is_wipe_tower)
            object_type = "Volume (Wipe tower)";
        else if (m_volumes.volumes[hit.raycaster_id]->volume_idx() == -int(slaposPad))
            object_type = "Volume (SLA pad)";
        else if (m_volumes.volumes[hit.raycaster_id]->volume_idx() == -int(slaposSupportTree))
            object_type = "Volume (SLA supports)";
        else if (m_volumes.volumes[hit.raycaster_id]->is_modifier)
            object_type = "Volume (Modifier)";
        else
            object_type = "Volume (Part)";
        break;
    }
    default: { break; }
    }

    auto add_strings_row_to_table = [&imgui](const std::string& col_1, const ImVec4& col_1_color, const std::string& col_2, const ImVec4& col_2_color,
        const std::string& col_3 = "", const ImVec4& col_3_color = ImGui::GetStyleColorVec4(ImGuiCol_Text)) {
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        imgui.text_colored(col_1_color, col_1.c_str());
        ImGui::TableSetColumnIndex(1);
        imgui.text_colored(col_2_color, col_2.c_str());
        if (!col_3.empty()) {
            ImGui::TableSetColumnIndex(2);
            imgui.text_colored(col_3_color, col_3.c_str());
        }
    };

    char buf[1024];
    if (hit.type != SceneRaycaster::EType::None) {
        if (ImGui::BeginTable("Hit", 2)) {
            add_strings_row_to_table("Object ID", ImGuiWrapper::COL_ORANGE_LIGHT, std::to_string(hit.raycaster_id), ImGui::GetStyleColorVec4(ImGuiCol_Text));
            add_strings_row_to_table("Type", ImGuiWrapper::COL_ORANGE_LIGHT, object_type, ImGui::GetStyleColorVec4(ImGuiCol_Text));
            sprintf(buf, "%.3f, %.3f, %.3f", hit.position.x(), hit.position.y(), hit.position.z());
            add_strings_row_to_table("Position", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
            sprintf(buf, "%.3f, %.3f, %.3f", hit.normal.x(), hit.normal.y(), hit.normal.z());
            add_strings_row_to_table("Normal", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
            ImGui::EndTable();
        }
    }
    else
        imgui.text("NO HIT");

    ImGui::Separator();
    imgui.text("Registered for picking:");
    if (ImGui::BeginTable("Raycasters", 2)) {
        sprintf(buf, "%d (%d)", (int)m_scene_raycaster.beds_count(), (int)m_scene_raycaster.active_beds_count());
        add_strings_row_to_table("Beds", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
        sprintf(buf, "%d (%d)", (int)m_scene_raycaster.volumes_count(), (int)m_scene_raycaster.active_volumes_count());
        add_strings_row_to_table("Volumes", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
        sprintf(buf, "%d (%d)", (int)m_scene_raycaster.gizmos_count(), (int)m_scene_raycaster.active_gizmos_count());
        add_strings_row_to_table("Gizmo elements", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
        sprintf(buf, "%d (%d)", (int)m_scene_raycaster.fallback_gizmos_count(), (int)m_scene_raycaster.active_fallback_gizmos_count());
        add_strings_row_to_table("Gizmo2 elements", ImGuiWrapper::COL_ORANGE_LIGHT, std::string(buf), ImGui::GetStyleColorVec4(ImGuiCol_Text));
        ImGui::EndTable();
    }

    std::vector<std::shared_ptr<SceneRaycasterItem>>* gizmo_raycasters = m_scene_raycaster.get_raycasters(SceneRaycaster::EType::Gizmo);
    if (gizmo_raycasters != nullptr && !gizmo_raycasters->empty()) {
        ImGui::Separator();
        imgui.text("Gizmo raycasters IDs:");
        if (ImGui::BeginTable("GizmoRaycasters", 3)) {
            for (size_t i = 0; i < gizmo_raycasters->size(); ++i) {
                add_strings_row_to_table(std::to_string(i), ImGuiWrapper::COL_ORANGE_LIGHT,
                    std::to_string(SceneRaycaster::decode_id(SceneRaycaster::EType::Gizmo, (*gizmo_raycasters)[i]->get_id())), ImGui::GetStyleColorVec4(ImGuiCol_Text),
                    to_string(Geometry::Transformation((*gizmo_raycasters)[i]->get_transform()).get_offset()), ImGui::GetStyleColorVec4(ImGuiCol_Text));
            }
            ImGui::EndTable();
        }
    }

    std::vector<std::shared_ptr<SceneRaycasterItem>>* gizmo2_raycasters = m_scene_raycaster.get_raycasters(SceneRaycaster::EType::FallbackGizmo);
    if (gizmo2_raycasters != nullptr && !gizmo2_raycasters->empty()) {
        ImGui::Separator();
        imgui.text("Gizmo2 raycasters IDs:");
        if (ImGui::BeginTable("Gizmo2Raycasters", 3)) {
            for (size_t i = 0; i < gizmo2_raycasters->size(); ++i) {
                add_strings_row_to_table(std::to_string(i), ImGuiWrapper::COL_ORANGE_LIGHT,
                    std::to_string(SceneRaycaster::decode_id(SceneRaycaster::EType::FallbackGizmo, (*gizmo2_raycasters)[i]->get_id())), ImGui::GetStyleColorVec4(ImGuiCol_Text),
                    to_string(Geometry::Transformation((*gizmo2_raycasters)[i]->get_transform()).get_offset()), ImGui::GetStyleColorVec4(ImGuiCol_Text));
            }
            ImGui::EndTable();
        }
    }

    imgui.end();
#endif // ENABLE_RAYCAST_PICKING_DEBUG
}

void GLCanvas3D::_picking_pass_imex_ghosts()
{
    m_hover_ghost_head  = -1;
    m_hover_ghost_plate = -1;

    if (!m_picking_enabled || m_mouse.dragging || m_mouse.position == Vec2d(DBL_MAX, DBL_MAX) || m_gizmos.is_dragging())
        return;

    // Build a world-space ray from the mouse: mouse_ray(pos) returns the near/far
    // world-space points, so direction is b - a.
    const Linef3 ray = mouse_ray(Point(static_cast<coord_t>(m_mouse.position.x()),
                                       static_cast<coord_t>(m_mouse.position.y())));
    const Vec3d ray_origin = ray.a;
    const Vec3d ray_dir    = ray.b - ray.a;
    if (ray_dir.squaredNorm() == 0.0)
        return;

    // Standard slab ray-vs-AABB test. Accept a hit when the nearest plane entry is
    // closer than the farthest plane exit and the exit is in front of the origin.
    auto ray_hits_bbox = [](const Vec3d& o, const Vec3d& d, const BoundingBoxf3& bb) -> bool {
        double tmin = -std::numeric_limits<double>::infinity();
        double tmax =  std::numeric_limits<double>::infinity();
        for (int i = 0; i < 3; ++i) {
            if (std::abs(d[i]) < 1e-12) {
                if (o[i] < bb.min[i] || o[i] > bb.max[i])
                    return false;
            }
            else {
                double t1 = (bb.min[i] - o[i]) / d[i];
                double t2 = (bb.max[i] - o[i]) / d[i];
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) return false;
            }
        }
        return tmax >= 0.0;
    };

    // Match _render_imex_ghosts: only hit-test ghosts on the active plate. Picking
    // through ghosts on background plates would hand the user a stale plate index
    // for the head-filament popover and let them edit a plate they aren't looking at.
    PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
    PartPlate* active_plate = ppl.get_curr_plate();
    if (active_plate) {
        const auto& ghosts = active_plate->get_imex_ghost_volumes();
        for (const auto& g : ghosts) {
            if (!g || !g->is_active || !g->picking) continue;
            const BoundingBoxf3 bbox = g->transformed_bounding_box();
            if (ray_hits_bbox(ray_origin, ray_dir, bbox)) {
                m_hover_ghost_head  = PartPlate::imex_ghost_head_from_composite_id(g->composite_id.object_id);
                m_hover_ghost_plate = ppl.get_curr_plate_index();
                return;  // first hit wins
            }
        }
    }
}

void GLCanvas3D::_render_imex_ghosts(bool xray_pass)
{
    // Draws through whichever shader the caller bound: the shaded pass leaves gouraud current,
    // the X-Ray pass its own program. Both are fed per volume below; the uniforms a pass sets
    // once for itself are the caller's (see _render_imex_ghosts_xray for the X-Ray pass's).
    // GLVolume::render() only binds its mesh, so we must set the per-volume
    // matrices AND uniform_color that GLVolumeCollection::render would normally
    // set; otherwise ghosts pick up whatever the last main volume left behind.
    GLShaderProgram* shader = wxGetApp().get_current_shader();
    if (shader == nullptr)
        return;

    // Primary-volume live transform lookup: during a gizmo drag the GLVolume's
    // instance_transformation is the source of truth (the ModelInstance matrix
    // only catches up on mouse-up). Returning it from here makes ghosts track
    // the drag every frame instead of snapping when the user releases.
    auto primary_live_xf = [this](int obj_idx, int inst_idx) -> std::optional<Transform3d> {
        for (const GLVolume* v : m_volumes.volumes) {
            if (!v) continue;
            if (v->composite_id.object_id == obj_idx &&
                v->composite_id.instance_id == inst_idx)
                return v->get_instance_transformation().get_matrix();
        }
        return std::nullopt;
    };

    const Camera& camera = wxGetApp().plater()->get_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    // Ghosts live outside the build volume check; disable the partly-inside path.
    shader->set_uniform("print_volume.type", -1);
    shader->set_uniform("slope.actived", false);

    // Only render ghosts for the active plate. Iterating every plate here causes
    // ghosts from background plates to bleed through into the active scene
    // (e.g. when entering paint mode), since the GL state is shared across the
    // whole canvas. Per-plate ghost volumes still live on each PartPlate so they
    // round-trip through 3MF saves; we just don't draw them when their plate
    // isn't the one the user is currently looking at.
    PartPlateList& ppl = wxGetApp().plater()->get_partplate_list();
    PartPlate* active_plate = ppl.get_curr_plate();
    if (active_plate) {
        // Refresh per-frame so ghost positions reflect the primary's live drag state,
        // and restamp ghost RGB from the live filament palette so color-only changes
        // (palette edits, late-loading project colors) never leave stale ghosts.
        active_plate->update_imex_ghost_transforms(primary_live_xf);
        active_plate->update_imex_ghost_colors();
        const auto& ghosts = active_plate->get_imex_ghost_volumes();
        for (const auto& g : ghosts) {
            if (!g || !g->is_active) continue;
            const Transform3d model_matrix = g->world_matrix();
            shader->set_uniform("volume_world_matrix", model_matrix);
            shader->set_uniform("slope.volume_world_normal_matrix",
                static_cast<Matrix3f>(model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose().cast<float>()));
            shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
            const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3)
                * model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
            shader->set_uniform("view_normal_matrix", view_normal_matrix);
            g->set_render_color();
            // GLModel::render() pushes its own data.color into uniform_color,
            // so we must stamp the ghost's color onto the model before render
            // or it draws black. Pattern matches 3DScene.cpp:1099.
            // X-Ray derives its own coverage from view angle and multiplies the colour's alpha
            // into it, so a ghost carrying its translucency as well composites about three times
            // fainter than the body it mirrors. Hand that pass an opaque colour and let its
            // density be the only source of translucency.
            ColorRGBA ghost_color = g->render_color;
            if (xray_pass)
                ghost_color.a(1.0f);
            g->model.set_color(ghost_color);
            g->render();
        }
    }
}

void GLCanvas3D::_render_imex_ghost_tooltip()
{
    if (m_hover_ghost_head < 0)
        return;

    // Hover state can outlive the ghosts that produced it: _picking_pass_imex_ghosts
    // only resets m_hover_ghost_head when it runs, and _picking_pass early-returns
    // (mouse drag, mouse off-canvas, gizmo drag) skip that reset. If the user switches
    // from an IMEX printer to a non-IMEX one during such a window, the plate clears its
    // ghost volumes but the stale head index survives — producing an orphan tooltip.
    // Validate against live ghosts and self-heal before rendering.
    const PartPlate* plate = wxGetApp().plater()->get_partplate_list().get_plate(m_hover_ghost_plate);
    if (!plate || plate->get_imex_ghost_volumes().empty()) {
        m_hover_ghost_head  = -1;
        m_hover_ghost_plate = -1;
        return;
    }

    const auto t = wxGetApp().plater()->format_imex_ghost_tooltip(m_hover_ghost_head);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const Vec2i32 mouse = m_mouse.position.cast<int>();
    const float cursor_offset = imgui.scaled(1.6f); // ~16px @ 100%, scales with DPI
    imgui.set_next_window_pos(float(mouse.x()) + cursor_offset, float(mouse.y()) + cursor_offset,
                              ImGuiCond_Always, 0.0f, 0.0f);
    imgui.begin(std::string("##imex_ghost_tooltip"),
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove |
                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings |
                ImGuiWindowFlags_NoMouseInputs);
    // Color swatch + label on the same row. imgui.scaled() keeps it readable on high-DPI.
    const ImVec4 col(t.swatch.r(), t.swatch.g(), t.swatch.b(), t.swatch.a());
    const float swatch_size = imgui.scaled(1.4f);
    ImGui::ColorButton("##swatch", col,
        ImGuiColorEditFlags_NoBorder | ImGuiColorEditFlags_NoTooltip,
        ImVec2(swatch_size, swatch_size));
    ImGui::SameLine();
    imgui.text(t.label);
    imgui.end();
}

void GLCanvas3D::_rectangular_selection_picking_pass()
{
    m_gizmos.set_hover_id(-1);

    std::set<int> idxs;

    if (m_picking_enabled) {
        const size_t width  = std::max<size_t>(m_rectangle_selection.get_width(), 1);
        const size_t height = std::max<size_t>(m_rectangle_selection.get_height(), 1);

        const OpenGLManager::EFramebufferType framebuffers_type = OpenGLManager::get_framebuffers_type();
        bool use_framebuffer = framebuffers_type != OpenGLManager::EFramebufferType::Unknown;

        GLuint render_fbo = 0;
        GLuint render_tex = 0;
        GLuint render_depth = 0;
        if (use_framebuffer) {
            // setup a framebuffer which covers only the selection rectangle
            if (framebuffers_type == OpenGLManager::EFramebufferType::Arb) {
                glsafe(::glGenFramebuffers(1, &render_fbo));
                glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, render_fbo));
            }
            else {
                glsafe(::glGenFramebuffersEXT(1, &render_fbo));
                glsafe(::glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, render_fbo));
            }
            glsafe(::glGenTextures(1, &render_tex));
            glsafe(::glBindTexture(GL_TEXTURE_2D, render_tex));
            glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST));
            if (framebuffers_type == OpenGLManager::EFramebufferType::Arb) {
                glsafe(::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, render_tex, 0));
                glsafe(::glGenRenderbuffers(1, &render_depth));
                glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, render_depth));
                glsafe(::glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, width, height));
                glsafe(::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, render_depth));
            }
            else {
                glsafe(::glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, render_tex, 0));
                glsafe(::glGenRenderbuffersEXT(1, &render_depth));
                glsafe(::glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, render_depth));
                glsafe(::glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT, width, height));
                glsafe(::glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, render_depth));
            }
            const GLenum drawBufs[] = { GL_COLOR_ATTACHMENT0 };
            glsafe(::glDrawBuffers(1, drawBufs));
            if (framebuffers_type == OpenGLManager::EFramebufferType::Arb) {
                if (::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
                    use_framebuffer = false;
            }
            else {
                if (::glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT)
                    use_framebuffer = false;
            }
        }

        if (m_multisample_allowed)
        	// This flag is often ignored by NVIDIA drivers if rendering into a screen buffer.
            glsafe(::glDisable(GL_MULTISAMPLE));

        glsafe(::glDisable(GL_BLEND));
        glsafe(::glEnable(GL_DEPTH_TEST));

        glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));

        Camera& main_camera = wxGetApp().plater()->get_camera();
        Camera framebuffer_camera;
        Camera* camera = &main_camera;
        if (use_framebuffer) {
            // setup a camera which covers only the selection rectangle
            const std::array<int, 4>& viewport = camera->get_viewport();
            const double near_left   = camera->get_near_left();
            const double near_bottom = camera->get_near_bottom();
            const double near_width  = camera->get_near_width();
            const double near_height = camera->get_near_height();

            const double ratio_x = near_width / double(viewport[2]);
            const double ratio_y = near_height / double(viewport[3]);

            const double rect_near_left   = near_left + double(m_rectangle_selection.get_left()) * ratio_x;
            const double rect_near_bottom = near_bottom + (double(viewport[3]) - double(m_rectangle_selection.get_bottom())) * ratio_y;
            double rect_near_right = near_left + double(m_rectangle_selection.get_right()) * ratio_x;
            double rect_near_top   = near_bottom + (double(viewport[3]) - double(m_rectangle_selection.get_top())) * ratio_y;

            if (rect_near_left == rect_near_right)
                rect_near_right = rect_near_left + ratio_x;
            if (rect_near_bottom == rect_near_top)
                rect_near_top = rect_near_bottom + ratio_y;

            framebuffer_camera.look_at(camera->get_position(), camera->get_target(), camera->get_dir_up());
            framebuffer_camera.set_type(camera->get_type());
            framebuffer_camera.apply_projection(rect_near_left, rect_near_right, rect_near_bottom, rect_near_top, camera->get_near_z(), camera->get_far_z());
            framebuffer_camera.set_viewport(0, 0, width, height);
            framebuffer_camera.apply_viewport();
            camera = &framebuffer_camera;
        }

        _render_volumes_for_picking(*camera);
        //BBS: remove the bed picking logic
        //_render_bed_for_picking(!wxGetApp().plater()->get_camera().is_looking_downward());

        if (m_multisample_allowed)
            glsafe(::glEnable(GL_MULTISAMPLE));

        const size_t px_count = width * height;

        const size_t left = use_framebuffer ? 0 : (size_t)m_rectangle_selection.get_left();
        const size_t top  = use_framebuffer ? 0 : (size_t)get_canvas_size().get_height() - (size_t)m_rectangle_selection.get_top();
#define USE_PARALLEL 1
#if USE_PARALLEL
            struct Pixel
            {
                std::array<GLubyte, 4> data;
            	// Only non-interpolated colors are valid, those have their lowest three bits zeroed.
                bool valid() const { return picking_checksum_alpha_channel(data[0], data[1], data[2]) == data[3]; }
                // we reserve color = (0,0,0) for occluders (as the printbed)
                // volumes' id are shifted by 1
                // see: _render_volumes_for_picking()
                //BBS: remove the bed picking logic
                int id() const { return data[0] + (data[1] << 8) + (data[2] << 16); }
                //int id() const { return data[0] + (data[1] << 8) + (data[2] << 16) - 1; }
            };

            std::vector<Pixel> frame(px_count);
            glsafe(::glReadPixels(left, top, width, height, GL_RGBA, GL_UNSIGNED_BYTE, (void*)frame.data()));

            tbb::spin_mutex mutex;
            tbb::parallel_for(tbb::blocked_range<size_t>(0, frame.size(), (size_t)width),
                [this, &frame, &idxs, &mutex](const tbb::blocked_range<size_t>& range) {
                for (size_t i = range.begin(); i < range.end(); ++i)
                	if (frame[i].valid()) {
                    	int volume_id = frame[i].id();
                    	if (0 <= volume_id && volume_id < (int)m_volumes.volumes.size()) {
                        	mutex.lock();
                        	idxs.insert(volume_id);
                        	mutex.unlock();
                    	}
                	}
            });
#else
            std::vector<GLubyte> frame(4 * px_count);
            glsafe(::glReadPixels(left, top, width, height, GL_RGBA, GL_UNSIGNED_BYTE, (void*)frame.data()));

            for (int i = 0; i < px_count; ++i)
            {
                int px_id = 4 * i;
                int volume_id = frame[px_id] + (frame[px_id + 1] << 8) + (frame[px_id + 2] << 16);
                if (0 <= volume_id && volume_id < (int)m_volumes.volumes.size())
                    idxs.insert(volume_id);
            }
#endif // USE_PARALLEL
            if (camera != &main_camera)
                main_camera.apply_viewport();

            if (framebuffers_type == OpenGLManager::EFramebufferType::Arb) {
                glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, 0));
                if (render_depth != 0)
                    glsafe(::glDeleteRenderbuffers(1, &render_depth));
                if (render_fbo != 0)
                    glsafe(::glDeleteFramebuffers(1, &render_fbo));
            }
            else if (framebuffers_type == OpenGLManager::EFramebufferType::Ext) {
                glsafe(::glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0));
                if (render_depth != 0)
                    glsafe(::glDeleteRenderbuffersEXT(1, &render_depth));
                if (render_fbo != 0)
                    glsafe(::glDeleteFramebuffersEXT(1, &render_fbo));
            }

            if (render_tex != 0)
                glsafe(::glDeleteTextures(1, &render_tex));
    }

    m_hover_volume_idxs.assign(idxs.begin(), idxs.end());
    _update_volumes_hover_state();
}

bool GLCanvas3D::_is_fxaa_enabled() const
{
    return wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_FXAA_ENABLED);
}

bool GLCanvas3D::_is_realistic_view_enabled() const
{
    const AppConfig* cfg = wxGetApp().app_config;
    if (cfg == nullptr || !cfg->get_bool(SETTING_OPENGL_REALISTIC_MODE))
        return false;
    // Prepare and Assemble follow the umbrella toggle alone; Preview needs its own opt-in.
    return m_canvas_type != ECanvasType::CanvasPreview || cfg->get_bool(SETTING_OPENGL_REALISTIC_PREVIEW);
}

// Above the front left of the plate.
static const Vec3d STATIC_LIGHT_DIR = Vec3d(-0.4, -0.6, 1.0).normalized();

bool GLCanvas3D::_is_prepare_plastic_enabled() const
{
    const AppConfig* cfg = wxGetApp().app_config;
    const bool supported = wxGetApp().get_shader("prepare_plastic") != nullptr &&
        wxGetApp().get_shader("prepare_flat_receiver") != nullptr &&
        wxGetApp().get_shader("prepare_bed_receiver") != nullptr;
    return cfg != nullptr && prepare_plastic_enabled(cfg->get_bool(SETTING_OPENGL_ENHANCED_MATERIAL_SURFACE),
        cfg->get_bool(SETTING_OPENGL_REALISTIC_MODE), m_canvas_type == CanvasView3D,
        m_design_canvas, supported);
}

ShadowRenderContext GLCanvas3D::_prepare_shadow_context() const
{
    ShadowRenderContext shadow;
    if (!_is_prepare_plastic_enabled())
        return shadow;
    if (m_shadow_map_valid) {
        shadow.texture = m_shadow_map_texture_id;
        shadow.size = m_shadow_map_size;
    }
    shadow.light_vp = m_shadow_light_vp;
    shadow.depth_bias = m_shadow_depth_bias;
    shadow.receiver_bounds = m_shadow_plate_bounds;
    const Matrix3d rotation = wxGetApp().plater()->get_camera().get_view_matrix().matrix().block<3, 3>(0, 0);
    shadow.light_direction_eye = _shadow_mode() == EShadowMode::Orbit ?
        Vec3f(Vec3f(-0.4574957f, 0.4574957f, 0.7624929f).normalized()) :
        Vec3f((rotation * STATIC_LIGHT_DIR).cast<float>());
    return shadow;
}

bool GLCanvas3D::_is_ssao_enabled() const
{
    if (wxGetApp().app_config == nullptr)
        return false;
    return _is_realistic_view_enabled() && !_is_prepare_plastic_enabled() &&
           wxGetApp().app_config->get_bool(SETTING_OPENGL_PHONG_SSAO);
}

int GLCanvas3D::_get_effective_fps_cap() const
{
    if (wxGetApp().app_config == nullptr)
        return 0;

    int fps_cap = 0;
    try {
        fps_cap = std::stoi(wxGetApp().app_config->get(SETTING_OPENGL_FPS_CAP));
    }
    catch (...) {
        fps_cap = 0;
    }

    fps_cap = std::max(0, std::min(fps_cap, 240));

    return fps_cap;
}

bool GLCanvas3D::_is_fps_overlay_enabled() const
{
    return !m_benchmarking && wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_SHOW_FPS_OVERLAY);
}


std::optional<Vec3d> GLCanvas3D::_static_light_dir_eye() const
{
    if (!_is_realistic_view_enabled() || _shadow_mode() != EShadowMode::Static)
        return std::nullopt;
    const Matrix3d view_rot = wxGetApp().plater()->get_camera().get_view_matrix().matrix().block<3, 3>(0, 0);
    return Vec3d((view_rot * STATIC_LIGHT_DIR).normalized());
}

GLCanvas3D::EShadowMode GLCanvas3D::_shadow_mode() const
{
    const std::string mode = wxGetApp().app_config != nullptr ? wxGetApp().app_config->get(SETTING_OPENGL_REALISTIC_SHADOWS) : std::string();
    return mode == "static" ? EShadowMode::Static : mode == "orbit" ? EShadowMode::Orbit : EShadowMode::Off;
}

// The Z range _render_objects() draws the volumes in.
static std::array<float, 2> volumes_z_range(const GLCanvas3D& canvas)
{
    if (!canvas.get_use_clipping_planes())
        return { -FLT_MAX, FLT_MAX };
    const std::array<ClippingPlane, 2>& planes = canvas.get_clipping_planes();
    return { float(-planes[0].get_data()[3]), float(planes[1].get_data()[3]) };
}

size_t GLCanvas3D::_shadow_casters_signature(bool toolpath_casters, bool geometry_revision) const
{
    if (toolpath_casters)
        return m_gcode_viewer.shadow_casters_signature();

    size_t hash = 1;
    const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
    for (double value : clipping_plane.get_data())
        boost::hash_combine(hash, value);
    for (float value : volumes_z_range(*this))
        boost::hash_combine(hash, value);
    for (const GLVolume* volume : m_volumes.volumes) {
        if (volume == nullptr || !volume->is_active || !volume->printable || volume->is_modifier || volume->is_wipe_tower)
            continue;
        boost::hash_combine(hash, volume);
        if (geometry_revision) {
            boost::hash_combine(hash, volume->model.geometry_revision());
            boost::hash_combine(hash, volume->model.is_render_disabled());
        }
        boost::hash_combine(hash, volume->model.vertices_count());
        boost::hash_combine(hash, volume->model.indices_count());
        const BoundingBoxf3& bb = volume->model.get_bounding_box();
        for (double value : { bb.min.x(), bb.min.y(), bb.min.z(), bb.max.x(), bb.max.y(), bb.max.z() })
            boost::hash_combine(hash, value);
        const Transform3d world = volume->world_matrix();
        for (int i = 0; i < 16; ++i)
            boost::hash_combine(hash, world.matrix().data()[i]);
    }
    return hash;
}

bool GLCanvas3D::_is_render_timings_enabled() const
{
    return !m_benchmarking && wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_SHOW_RENDER_TIMINGS);
}

bool GLCanvas3D::_is_scene_cache_enabled() const
{
    return wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_SCENE_CACHE);
}

bool GLCanvas3D::_is_scene_cacheable() const
{
    if (!_is_scene_cache_enabled())
        return false;

#ifdef SLIC3R_CAD
    // The Design tab draws its sketch overlay, ImGui included, inside the scene.
    if (m_design_sketch_tool != nullptr && m_design_sketch_tool->has_display())
        return false;
#endif

    // The scene follows the cursor while the user drags, under a gizmo that draws at the cursor, and
    // while the cursor is on the layer height bar, where the object shader draws a band at its height,
    // or on an object the layer height tool paints, where the band is drawn under the cursor.
    const GLGizmoBase* gizmo = m_gizmos.get_current();
    const bool cursor_on_layers_bar = is_layers_editing_enabled() && (m_layers_editing.hover_z != -1000.0f ||
        m_layers_editing.bar_rect_contains(*this, (float)m_mouse.position.x(), (float)m_mouse.position.y()));
    return !is_user_interacting() && (gizmo == nullptr || !gizmo->render_follows_cursor()) && !cursor_on_layers_bar;
}

// Whether the user is holding something that moves the scene: the camera, the navigator, a gizmo,
// the rectangle selection or a preview slider, or the navigator is still turning the camera for them.
bool GLCanvas3D::is_user_interacting() const
{
    // the navigator's flag is cleared by the overlay, later in the frame than this is asked
    const bool navigator_dragging = m_navigator_dragging && GImGui != nullptr && ImGui::GetIO().MouseDown[0];
    return m_mouse.dragging || navigator_dragging || m_navigator_animating || m_gizmos.is_dragging() ||
           m_rectangle_selection.is_dragging() || m_gcode_viewer.is_slider_dragging();
}

bool GLCanvas3D::_is_frame_skipping_enabled() const
{
    return wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_SKIP_IDENTICAL_FRAMES);
}

void GLCanvas3D::_render_fps_overlay(int fps) const
{
    const bool show_fps = _is_fps_overlay_enabled() && fps >= 0;
    const std::vector<FrameProfiler::Section>& sections = m_frame_profiler.sections();
    const bool show_timings = _is_render_timings_enabled() && !sections.empty();
    if (!show_fps && !show_timings)
        return;

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const float margin = 10.0f * get_scale();
    const ImVec2 display_size = ImGui::GetIO().DisplaySize;
    ImVec2 pos(display_size.x - margin, margin);
    // Last frame's size; zero until the overlay has been shown once.
    const ImGuiWindow* self = ImGui::FindWindowByName("###fps_overlay");
    const float left = pos.x - (self != nullptr ? self->Size.x : 0.0f);
    // The Preview legend takes the top-right corner.
    if (const ImGuiWindow* legend = ImGui::FindWindowByName("Legend"); m_canvas_type == ECanvasType::CanvasPreview && legend != nullptr && legend->Active)
        pos = ImVec2(legend->Pos.x - margin, legend->Pos.y);
    // The toolbar row can reach the corner on a narrow canvas; stack the overlay below it then.
    else if (m_main_toolbar.is_enabled() && get_main_toolbar_offset() + get_top_toolbar_width() > left)
        pos.y = get_top_toolbar_height() + margin;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.35f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.0f * get_scale());
    imgui.begin(
        std::string("###fps_overlay"),
        ImGuiWindowFlags_AlwaysAutoResize |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoInputs);
    if (show_fps) {
        imgui.text(std::string("FPS: ") + std::to_string(fps));
        ImGui::SameLine();
        // The subset of those frames that redrew the scene rather than reusing the cached one.
        imgui.text(std::string("3D: ") + std::to_string(m_render_stats.get_scene_fps()));
    }
    if (show_timings && ImGui::BeginTable("frame_sections", 3, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("ms");
        ImGui::TableSetupColumn("CPU");
        ImGui::TableSetupColumn("GPU");
        ImGui::TableHeadersRow();
        double cpu_ms = 0.0;
        double gpu_ms = 0.0;
        auto row = [](const char* name, double cpu, double gpu) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(name);
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%.2f", cpu);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.2f", gpu);
        };
        for (const FrameProfiler::Section& section : sections) {
            row(section.name, section.cpu_ms, section.gpu_ms);
            cpu_ms += section.cpu_ms;
            gpu_ms += section.gpu_ms;
        }
        row("total", cpu_ms, gpu_ms);
        ImGui::EndTable();
    }
    imgui.end();
    ImGui::PopStyleVar();
}

void GLCanvas3D::_render_fxaa_pass(unsigned int width, unsigned int height)
{
    if (width == 0 || height == 0)
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("fxaa");
    if (shader == nullptr)
        return;

    GLTexture::copy_from_framebuffer(m_fxaa_texture_id, m_fxaa_framebuffer_id, m_fxaa_texture_size, width, height, GL_LINEAR);

    glsafe(::glDisable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glClear(GL_COLOR_BUFFER_BIT));

    shader->start_using();
    shader->set_uniform("view_model_matrix", Transform3d::Identity());
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    shader->set_uniform("uniform_texture", 0);
    shader->set_uniform("inv_tex_size", Vec2f(1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)));

    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_fxaa_texture_id));
    m_background.render();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    shader->stop_using();

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
}

void GLCanvas3D::_render_ssao_pass(unsigned int width, unsigned int height)
{
    if (width == 0 || height == 0)
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("ssao");
    if (shader == nullptr)
        return;

    // Preview panels are opaque. Resolving and shading the pixels they cover
    // wastes bandwidth, especially on a multisampled Retina canvas.
    const bool clip_to_preview = m_canvas_type == CanvasPreview && m_render_preview &&
        m_gcode_viewer.has_data() && m_gcode_viewer.is_legend_shown();
    int left = 0, bottom = 0, right = int(width);
    if (clip_to_preview) {
        const auto layout = preview_layout(float(width), float(height), get_scale(),
            is_select_plate_toolbar_enabled(), m_gcode_viewer.get_gcode_height(height));
        left = std::clamp(int(std::floor(layout.center_left)), 0, int(width));
        right = std::clamp(int(std::ceil(layout.center_right)), left, int(width));
        bottom = std::clamp(int(std::floor(float(height) - layout.scene_bottom)), 0, int(height));
    }
    if (right <= left || int(height) <= bottom)
        return;
    // The shader samples up to eight pixels away and reconstructs normals from
    // neighbouring depth values. Preserve those samples along the panel edges.
    constexpr int guard = 12;
    const int copy_left = std::max(0, left - guard);
    const int copy_bottom = std::max(0, bottom - guard);
    const int copy_width = std::min(int(width), right + guard) - copy_left;
    const int copy_height = int(height) - copy_bottom;

    if (m_ssao_color_texture_id == 0) {
        glsafe(::glGenTextures(1, &m_ssao_color_texture_id));
         glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_color_texture_id));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
     }
     if (m_ssao_depth_texture_id == 0) {
         glsafe(::glGenTextures(1, &m_ssao_depth_texture_id));
         glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_depth_texture_id));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE));
         glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
     }

    if (m_ssao_texture_size[0] != width || m_ssao_texture_size[1] != height) {
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_color_texture_id));
        glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr));
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_depth_texture_id));
        glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, width, height, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr));
        m_ssao_texture_size = { { width, height } };
    }

    glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_color_texture_id));
    glsafe(::glCopyTexSubImage2D(GL_TEXTURE_2D, 0, copy_left, copy_bottom, copy_left, copy_bottom, copy_width, copy_height));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_depth_texture_id));
    glsafe(::glCopyTexSubImage2D(GL_TEXTURE_2D, 0, copy_left, copy_bottom, copy_left, copy_bottom, copy_width, copy_height));

    const Camera& camera = wxGetApp().plater()->get_camera();

    GLboolean previous_scissor_enabled = GL_FALSE;
    GLint previous_scissor[4] = {};
    if (clip_to_preview) {
        previous_scissor_enabled = ::glIsEnabled(GL_SCISSOR_TEST);
        glsafe(::glGetIntegerv(GL_SCISSOR_BOX, previous_scissor));
        int clip_left = left, clip_bottom = bottom, clip_right = right, clip_top = int(height);
        if (previous_scissor_enabled) {
            clip_left = std::max(clip_left, previous_scissor[0]);
            clip_bottom = std::max(clip_bottom, previous_scissor[1]);
            clip_right = std::min(clip_right, previous_scissor[0] + previous_scissor[2]);
            clip_top = std::min(clip_top, previous_scissor[1] + previous_scissor[3]);
        }
        glsafe(::glEnable(GL_SCISSOR_TEST));
        glsafe(::glScissor(clip_left, clip_bottom, std::max(0, clip_right - clip_left), std::max(0, clip_top - clip_bottom)));
    }
    Slic3r::ScopeGuard scissor_guard([&] {
        if (clip_to_preview) {
            glsafe(::glScissor(previous_scissor[0], previous_scissor[1], previous_scissor[2], previous_scissor[3]));
            if (!previous_scissor_enabled) glsafe(::glDisable(GL_SCISSOR_TEST));
        }
    });

    glsafe(::glDisable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_BLEND));

    shader->start_using();
    shader->set_uniform("view_model_matrix", Transform3d::Identity());
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    shader->set_uniform("color_texture", 0);
    shader->set_uniform("depth_texture", 1);
    shader->set_uniform("inv_tex_size", Vec2f(1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height)));
    shader->set_uniform("z_far", camera.get_far_z());
    // The shader reconstructs the surface normal from the depth buffer, there being no normal
    // target to read: it unprojects a pixel back into view space, then measures the result
    // against world +Z expressed in view space to tell a top surface from a wall.
    const Matrix4d inv_projection_matrix = camera.get_projection_matrix().matrix().inverse();
    shader->set_uniform("inv_projection_matrix", inv_projection_matrix);
    const Vec3d up_view = (camera.get_view_matrix().matrix().block<3, 3>(0, 0) * Vec3d::UnitZ()).normalized();
    shader->set_uniform("up_view", up_view);

    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_color_texture_id));
    glsafe(::glActiveTexture(GL_TEXTURE1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, m_ssao_depth_texture_id));
    // The selection outline sits on top of the surfaces, so it is not shaded by their occlusion.
    const bool keep_outline = m_selection_outline.uses_stencil();
    if (keep_outline) {
        glsafe(::glEnable(GL_STENCIL_TEST));
        glsafe(::glStencilMask(0x00));
        glsafe(::glStencilFunc(GL_NOTEQUAL, SelectionOutline::DrawnBit, SelectionOutline::DrawnBit));
    }
    m_background.render();
    if (keep_outline) {
        glsafe(::glDisable(GL_STENCIL_TEST));
        glsafe(::glStencilMask(0xFF));
    }
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    shader->stop_using();

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
}

SceneCache::Key GLCanvas3D::_scene_cache_key(const Camera& camera) const
{
    SceneCache::Key key;
    const std::array<int, 4>& viewport = camera.get_viewport();
    key.size = { { (unsigned int)viewport[2], (unsigned int)viewport[3] } };
    key.view_matrix = camera.get_view_matrix();
    key.projection_matrix = camera.get_projection_matrix();
    // Hover reaches the scene only through the sinking contour a hovered volume draws over
    // itself (GLVolumeCollection::render()), the plate icons (PartPlate::render_icons()) and the
    // open gizmo's grabbers.
    for (size_t i = 0; i < m_volumes.volumes.size(); ++i) {
        const GLVolume& volume = *m_volumes.volumes[i];
        if (volume.hover != GLVolume::HS_None && volume.is_sinking() && !volume.is_below_printbed())
            key.sinking_hover_volume_idxs.emplace_back((int)i);
    }
    for (int id : m_hover_plate_idxs) {
        if (id % PartPlate::GRABBER_COUNT != 0)
            key.hover_plate_icon_idxs.emplace_back(id);
    }
    const GLGizmoBase* gizmo = m_gizmos.get_current();
    key.gizmo_hover_id = gizmo != nullptr ? gizmo->get_hover_id() : -1;
    key.render_preview = m_render_preview;
    if (m_canvas_type == CanvasView3D && !m_design_canvas) {
        auto& plates = wxGetApp().plater()->get_partplate_list();
        boost::hash_combine(key.render_settings_signature, m_stage_hover_id);
        boost::hash_combine(key.render_settings_signature, int(m_stage_hover_kind));
        boost::hash_combine(key.render_settings_signature, m_stage_hover_corner);
        boost::hash_combine(key.render_settings_signature, m_plate_drop_stage);
        for (const auto& stage : plates.stages()) {
            boost::hash_combine(key.render_settings_signature, stage.id);
            boost::hash_combine(key.render_settings_signature, stage.name);
            const auto bounds = plates.stage_bounds(stage.id);
            for (int axis = 0; axis < 2; ++axis) {
                boost::hash_combine(key.render_settings_signature, stage.position[axis]);
                boost::hash_combine(key.render_settings_signature, bounds.min[axis]);
                boost::hash_combine(key.render_settings_signature, bounds.max[axis]);
            }
        }
        const auto completion = plates.production_completion();
        for (int i = 0; i < plates.get_plate_count(); ++i) {
            boost::hash_combine(key.render_settings_signature, plates.get_plate(i)->stage_id());
            boost::hash_combine(key.render_settings_signature, completion.plates.count(i));
        }
    }
    if (const AppConfig* cfg = wxGetApp().app_config) {
        for (const char* setting : {SETTING_OPENGL_ENHANCED_MATERIAL_SURFACE, SETTING_OPENGL_REALISTIC_MODE,
                SETTING_OPENGL_REALISTIC_PHONG, SETTING_OPENGL_REALISTIC_SHADOWS,
                SETTING_OPENGL_REALISTIC_PREVIEW, SETTING_OPENGL_REALISTIC_GLOSS,
                SETTING_OPENGL_PHONG_SSAO, SETTING_OPENGL_FXAA_ENABLED, "fixed_perspective_zoom"})
            boost::hash_combine(key.render_settings_signature, cfg->get(setting));
        boost::hash_combine(key.render_settings_signature, GUI_App::dark_mode());
        if (_is_prepare_plastic_enabled()) {
            // Profile names can change a finish without changing a mesh or color.
            boost::hash_combine(key.render_settings_signature, filament_surface_signature(m_config));
            auto& plates = wxGetApp().plater()->get_partplate_list();
            if (plates.independent_setups())
                for (int i = 0; i < plates.get_plate_count(); ++i)
                    if (i != plates.get_curr_plate_index())
                        boost::hash_combine(key.render_settings_signature, filament_surface_signature(&plates.get_plate(i)->print_setup().config));
        }
    }
    return key;
}

bool GLCanvas3D::_can_reuse_cached_scene(const Camera& camera) const
{
    return _is_scene_cacheable() && m_scene_cache.matches(_scene_cache_key(camera));
}

void GLCanvas3D::_capture_scene_cache(const Camera& camera, bool scene_changed)
{
    if (!_is_scene_cache_enabled()) {
        m_scene_cache.reset();
        return;
    }

    // Navigation and layer changes replace the scene on every frame. Resolving
    // and copying each of those frames is wasted work. The first overlay-only
    // frame redraws and captures the settled scene; subsequent overlays reuse it.
    if (scene_changed || !_is_scene_cacheable()) {
        m_scene_cache.invalidate();
        return;
    }

    m_scene_cache.capture(_scene_cache_key(camera));
}

void GLCanvas3D::_render_background()
{
    bool use_error_color = false;
    if (wxGetApp().is_editor()) {
        use_error_color = m_dynamic_background_enabled &&
        (current_printer_technology() != ptSLA || !m_volumes.empty());

        if (!m_volumes.empty())
            use_error_color &= _is_any_volume_outside();
        else {
            //BBS: use current plater's bounding box
            //BoundingBoxf3 test_volume = (m_config != nullptr) ? print_volume(*m_config) : BoundingBoxf3();
            BoundingBoxf3 test_volume = (const_cast<GLCanvas3D*>(this))->_get_current_partplate_print_volume();
            const BoundingBoxf3& path_bounding_box = m_gcode_viewer.get_paths_bounding_box();
            if (empty(path_bounding_box))
                use_error_color = false;
            else
                //BBS: use previous result
                use_error_color = (test_volume.radius() > 0.0) ? m_toolpath_outside : false;
            //use_error_color &= (test_volume.radius() > 0.0) ? !test_volume.contains(path_bounding_box) : false;
        }
    }

    // Draws a bottom to top gradient over the complete screen.
    glsafe(::glDisable(GL_DEPTH_TEST));

    ColorRGBA background_color = m_is_dark ? DEFAULT_BG_LIGHT_COLOR_DARK : DEFAULT_BG_LIGHT_COLOR;
    ColorRGBA error_background_color = m_is_dark ? ERROR_BG_LIGHT_COLOR_DARK : ERROR_BG_LIGHT_COLOR;
    if ((m_canvas_type == CanvasView3D || m_canvas_type == CanvasPreview) && !m_design_canvas)
        background_color = WorkspaceStyle::color(DesignSystem::ColorRole::Viewport, m_is_dark);
    const ColorRGBA bottom_color = use_error_color ? error_background_color : background_color;

    if (!m_background.is_initialized()) {
        m_background.reset();

        GLModel::Geometry init_data;
        init_data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P2T2 };
        init_data.reserve_vertices(4);
        init_data.reserve_indices(6);

        // vertices
        init_data.add_vertex(Vec2f(-1.0f, -1.0f), Vec2f(0.0f, 0.0f));
        init_data.add_vertex(Vec2f(1.0f, -1.0f),  Vec2f(1.0f, 0.0f));
        init_data.add_vertex(Vec2f(1.0f, 1.0f),   Vec2f(1.0f, 1.0f));
        init_data.add_vertex(Vec2f(-1.0f, 1.0f),  Vec2f(0.0f, 1.0f));

        // indices
        init_data.add_triangle(0, 1, 2);
        init_data.add_triangle(2, 3, 0);

        m_background.init_from(std::move(init_data));
    }

    GLShaderProgram* shader = wxGetApp().get_shader("background");
    if (shader != nullptr) {
        shader->start_using();
        shader->set_uniform("top_color", bottom_color);
        shader->set_uniform("bottom_color", bottom_color);
        m_background.render();
        shader->stop_using();
    }

    glsafe(::glEnable(GL_DEPTH_TEST));
}

void GLCanvas3D::_render_workspace_plane(const Transform3d& view_matrix, const Transform3d& projection_matrix)
{
    auto& plates = wxGetApp().plater()->get_partplate_list();
    BoundingBoxf3 bounds = plates.get_bounding_box();
    for (const auto& stage : plates.stages()) {
        const auto frame = plates.stage_bounds(stage.id);
        if (frame.defined) bounds.merge(BoundingBoxf3(Vec3d(frame.min.x(), frame.min.y(), WorkspaceStyle::floor_z),
            Vec3d(frame.max.x(), frame.max.y(), 0.)));
    }
    const Vec2d low = (bounds.min.head<2>() / 1000.0).array().floor().matrix() * 1000.0 - Vec2d::Constant(10000.0);
    const Vec2d high = (bounds.max.head<2>() / 1000.0).array().ceil().matrix() * 1000.0 + Vec2d::Constant(10000.0);
    if (!m_workspace_surface.is_initialized() || m_workspace_extent.min != low || m_workspace_extent.max != high) {
        m_workspace_extent = BoundingBoxf(low, high);
        m_workspace_surface.reset();
        GLModel::Geometry surface;
        surface.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
        surface.add_vertex(Vec3f(float(low.x()), float(low.y()), WorkspaceStyle::floor_z));
        surface.add_vertex(Vec3f(float(high.x()), float(low.y()), WorkspaceStyle::floor_z));
        surface.add_vertex(Vec3f(float(high.x()), float(high.y()), WorkspaceStyle::floor_z));
        surface.add_vertex(Vec3f(float(low.x()), float(high.y()), WorkspaceStyle::floor_z));
        surface.add_triangle(0, 1, 2);
        surface.add_triangle(0, 2, 3);
        m_workspace_surface.init_from(std::move(surface));
        auto build_grid = [&](GLModel& model, double step, bool major) {
            model.reset();
            GLModel::Geometry lines;
            lines.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
            auto line = [&](double x1, double y1, double x2, double y2) {
                const unsigned int index = static_cast<unsigned int>(lines.vertices_count());
                lines.add_vertex(Vec3f(float(x1), float(y1), WorkspaceStyle::floor_z + 0.002f));
                lines.add_vertex(Vec3f(float(x2), float(y2), WorkspaceStyle::floor_z + 0.002f));
                lines.add_line(index, index + 1);
            };
            for (double x = low.x(); x <= high.x(); x += step)
                if (major || std::fmod(x, step * 5.0) != 0.0) line(x, low.y(), x, high.y());
            for (double y = low.y(); y <= high.y(); y += step)
                if (major || std::fmod(y, step * 5.0) != 0.0) line(low.x(), y, high.x(), y);
            model.init_from(std::move(lines));
        };
        const double spacing = (high - low).maxCoeff() > 10000.0 ? 50.0 : 10.0;
        build_grid(m_workspace_grid_minor, spacing, false);
        build_grid(m_workspace_grid_major, spacing * 5.0, true);
    }
    const ShadowRenderContext shadow = _prepare_shadow_context();
    const bool plastic = _is_prepare_plastic_enabled();
    const ShadowTextureBinding binding(plastic ? &shadow : nullptr);
    auto* shader = wxGetApp().get_shader(plastic ? "prepare_flat_receiver" : "flat");
    if (!shader) return;
    shader->start_using();
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);
    if (plastic) {
        shadow.set_uniforms(*shader);
        shader->set_uniform("shadow_world_matrix", Transform3d::Identity());
    }
    glsafe(::glEnable(GL_DEPTH_TEST));
    const bool dark = GUI_App::dark_mode();
    const ColorRGBA ground = WorkspaceStyle::color(DesignSystem::ColorRole::Viewport, dark);
    const ColorRGBA line = WorkspaceStyle::color(DesignSystem::ColorRole::LineControl, dark);
    m_workspace_surface.set_color(ground);
    m_workspace_surface.render();
    glsafe(::glLineWidth(1.0f));
    m_workspace_grid_minor.set_color(lerp(ground, line, 0.12f));
    m_workspace_grid_minor.render();
    m_workspace_grid_major.set_color(lerp(ground, line, 0.35f));
    m_workspace_grid_major.render();
    shader->stop_using();
    _render_workspace_stages(view_matrix, projection_matrix);
}

void GLCanvas3D::_render_workspace_stages(const Transform3d& view_matrix, const Transform3d& projection_matrix)
{
    auto& plates = wxGetApp().plater()->get_partplate_list();
    m_stage_controls.clear();
    if (_hides_inactive_plates()) return;
    for (auto label = m_stage_labels.begin(); label != m_stage_labels.end();) {
        if (std::none_of(plates.stages().begin(), plates.stages().end(),
            [&](const WorkspaceStage& stage) { return stage.id == label->first; })) label = m_stage_labels.erase(label);
        else ++label;
    }
    if (plates.stages().empty()) return;
    const bool dark = GUI_App::dark_mode();
    const wxColour ink(DesignSystem::color_hex(DesignSystem::ColorRole::Ink, dark));
    const int font_size = std::max(48, wxGetApp().em_unit() * 4);
    auto font = DesignSystem::font(DesignSystem::TypeStyle::Heading);
    font.SetPixelSize(wxSize(0, font_size));
    constexpr double title_height = WorkspaceStyle::stage_title_text_height;
    if (m_stage_edit_texture.get_id() == 0 || m_stage_edit_dark != dark) {
        m_stage_edit_texture.reset();
        m_stage_edit_texture.load_from_svg_file(resources_dir() + "/images/" +
            (dark ? "stage_title_edit_dark.svg" : "stage_title_edit.svg"), true, false, false, 128);
        m_stage_edit_dark = dark;
    }
    size_t signature = plates.stages().size();
    boost::hash_combine(signature, dark);
    boost::hash_combine(signature, font_size);
    BoundingBoxf drop_bounds;
    const auto rect = [](GLModel::Geometry& geometry, const BoundingBoxf& box, float z) {
        const unsigned int base = static_cast<unsigned int>(geometry.vertices_count());
        for (const Vec2d& point : {Vec2d(box.min.x(), box.min.y()), Vec2d(box.max.x(), box.min.y()),
                                 Vec2d(box.max.x(), box.max.y()), Vec2d(box.min.x(), box.max.y())})
            geometry.add_vertex(Vec3f(float(point.x()), float(point.y()), z));
        geometry.add_triangle(base, base + 1, base + 2);
        geometry.add_triangle(base, base + 2, base + 3);
    };
    const auto completion = plates.production_completion();
    for (const auto& stage : plates.stages()) {
        const auto frame = plates.stage_bounds(stage.id);
        if (!frame.defined) continue;
        if (stage.id == m_plate_drop_stage)
            drop_bounds = WorkspaceStyle::stage_display_area(frame);
        auto& label = m_stage_labels[stage.id];
        if (!label) label = std::make_unique<StageLabel>();
        const double max_width = std::max(24., std::min(320., frame.size().x() - 140.));
        const std::string name = completion.stages.count(stage.id) ? format(_u8L("Done · %1%"), stage.name) : stage.name;
        if (label->name != name || label->dark != dark || label->font_size != font_size ||
            label->available_width != max_width || label->texture.get_id() == 0) {
            wxString title = from_u8(name);
            wxInfoDC dc(m_canvas);
            dc.SetFont(font);
            bool shortened = false;
            while (title.length() > 1 && title_height * dc.GetTextExtent(title + (shortened ? wxString("…") : wxString())).x /
                std::max(1, dc.GetTextExtent(title).y) > max_width) {
                title.RemoveLast();
                shortened = true;
            }
            const std::string text = into_u8(title + (shortened ? wxString("…") : wxString()));
            if (label->text != text || label->dark != dark || label->font_size != font_size || label->texture.get_id() == 0) {
                label->texture.reset();
                label->texture.generate_from_text_string(text, font, *wxBLACK, ink);
                label->model.reset();
            }
            label->text = text;
            label->name = name;
            label->dark = dark;
            label->font_size = font_size;
            label->available_width = max_width;
        }
        const double width = title_height * label->texture.m_original_width / std::max(1, label->texture.m_original_height);
        const WorkspaceStyle::StageLayout layout = WorkspaceStyle::stage_layout(frame, width);
        const Vec2d start = layout.text_origin;
        const BoundingBoxf title_bounds(start, start + Vec2d(width, title_height));
        if (!label->model.is_initialized() || label->bounds.min != title_bounds.min || label->bounds.max != title_bounds.max) {
            label->model.reset();
            label->bounds = title_bounds;
            GLModel::Geometry geometry;
            geometry.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3T2};
            const float u = float(label->texture.m_original_width) / std::max(1, label->texture.get_width());
            const float v = float(label->texture.m_original_height) / std::max(1, label->texture.get_height());
            geometry.add_vertex(Vec3f(float(start.x()), float(start.y()), WorkspaceStyle::chrome_z), Vec2f(0.f, v));
            geometry.add_vertex(Vec3f(float(start.x() + width), float(start.y()), WorkspaceStyle::chrome_z), Vec2f(u, v));
            geometry.add_vertex(Vec3f(float(start.x() + width), float(start.y() + title_height), WorkspaceStyle::chrome_z), Vec2f(u, 0.f));
            geometry.add_vertex(Vec3f(float(start.x()), float(start.y() + title_height), WorkspaceStyle::chrome_z), Vec2f(0.f, 0.f));
            geometry.add_triangle(0, 1, 2);
            geometry.add_triangle(0, 2, 3);
            label->model.init_from(std::move(geometry));
        }
        const BoundingBoxf& rename = layout.rename;
        if (!label->rename_model.is_initialized() || label->rename_bounds.min != rename.min || label->rename_bounds.max != rename.max) {
            // This small quad follows the same bar placement as the text.
            label->rename_model.reset();
            label->rename_bounds = rename;
            GLModel::Geometry geometry;
            geometry.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3T2};
            const Vec2d low = rename.min + Vec2d(6., 6.), high = rename.max - Vec2d(6., 6.);
            geometry.add_vertex(Vec3f(float(low.x()), float(low.y()), WorkspaceStyle::chrome_z), Vec2f(0.f, 1.f));
            geometry.add_vertex(Vec3f(float(high.x()), float(low.y()), WorkspaceStyle::chrome_z), Vec2f(1.f, 1.f));
            geometry.add_vertex(Vec3f(float(high.x()), float(high.y()), WorkspaceStyle::chrome_z), Vec2f(1.f, 0.f));
            geometry.add_vertex(Vec3f(float(low.x()), float(high.y()), WorkspaceStyle::chrome_z), Vec2f(0.f, 0.f));
            geometry.add_triangle(0, 1, 2);
            geometry.add_triangle(0, 2, 3);
            label->rename_model.init_from(std::move(geometry));
        }
        m_stage_controls.push_back({stage.id, layout.title, StageControl::Title});
        m_stage_controls.push_back({stage.id, layout.rename, StageControl::Rename});
        m_stage_controls.push_back({stage.id, layout.actions, StageControl::Actions});
        for (int corner = 0; corner < 4; ++corner)
            m_stage_controls.push_back({stage.id, layout.corners[corner], StageControl::Resize, corner});
        boost::hash_combine(signature, stage.id);
        boost::hash_combine(signature, label->text);
        for (int axis = 0; axis < 2; ++axis) {
            boost::hash_combine(signature, frame.min[axis]);
            boost::hash_combine(signature, frame.max[axis]);
        }
    }
    const bool rebuild_geometry = !m_stage_surfaces.is_initialized() || signature != m_stage_geometry_signature;
    if (rebuild_geometry) {
        m_stage_surfaces.reset();
        m_stage_outlines.reset();
        m_stage_control_marks.reset();
        m_stage_title_bars.reset();
        GLModel::Geometry surfaces, bars, outlines, marks;
        surfaces.format = bars.format = marks.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
        outlines.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
        for (const auto& stage : plates.stages()) {
            const auto bounds = plates.stage_bounds(stage.id);
            if (!bounds.defined) continue;
            rect(surfaces, bounds, WorkspaceStyle::floor_z + 0.005f);
            const unsigned int bar_base = static_cast<unsigned int>(bars.vertices_count());
            const auto bar = WorkspaceStyle::stage_layout(bounds, m_stage_labels.at(stage.id)->bounds.size().x()).bar;
            const double radius = 6.;
            const Vec3f center(float(bar.center().x()), float(bar.center().y()), WorkspaceStyle::floor_z + 0.01f);
            bars.add_vertex(center);
            for (int corner = 0; corner < 4; ++corner)
                for (int segment = 0; segment <= 6; ++segment) {
                    const double angle = (corner * .5 + segment / 12.) * PI;
                    const double x = corner == 0 || corner == 3 ? bar.max.x() - radius : bar.min.x() + radius;
                    const double y = corner < 2 ? bar.max.y() - radius : bar.min.y() + radius;
                    bars.add_vertex(Vec3f(float(x + radius * std::cos(angle)),
                        float(y + radius * std::sin(angle)), WorkspaceStyle::floor_z + 0.01f));
                }
            const unsigned int bar_count = static_cast<unsigned int>(bars.vertices_count()) - bar_base - 1;
            for (unsigned int i = 0; i < bar_count; ++i)
                bars.add_triangle(bar_base, bar_base + 1 + i, bar_base + 1 + (i + 1) % bar_count);
            const unsigned int edge = static_cast<unsigned int>(outlines.vertices_count());
            for (const Vec2d& corner : {Vec2d(bounds.min.x(), bounds.min.y()), Vec2d(bounds.max.x(), bounds.min.y()),
                                       Vec2d(bounds.max.x(), bounds.max.y()), Vec2d(bounds.min.x(), bounds.max.y())})
                outlines.add_vertex(Vec3f(float(corner.x()), float(corner.y()), WorkspaceStyle::floor_z + 0.015f));
            for (unsigned int i = 0; i < 4; ++i) outlines.add_line(edge + i, edge + (i + 1) % 4);
        }
        for (const auto& control : m_stage_controls) {
            const auto& box = control.bounds;
            if (control.kind == StageControl::Resize) {
                // Small corner brackets, rather than a large control over the workspace.
                const Vec2d corner(control.corner & 1 ? box.max.x() : box.min.x(),
                    control.corner & 2 ? box.max.y() : box.min.y());
                const double sx = control.corner & 1 ? -1. : 1.;
                const double sy = control.corner & 2 ? -1. : 1.;
                const Vec2d end = corner + Vec2d(20. * sx, 20. * sy);
                rect(marks, BoundingBoxf(corner.cwiseMin(Vec2d(end.x(), corner.y() + 2. * sy)),
                    corner.cwiseMax(Vec2d(end.x(), corner.y() + 2. * sy))), WorkspaceStyle::floor_z + 0.035f);
                rect(marks, BoundingBoxf(corner.cwiseMin(Vec2d(corner.x() + 2. * sx, end.y())),
                    corner.cwiseMax(Vec2d(corner.x() + 2. * sx, end.y()))), WorkspaceStyle::floor_z + 0.035f);
            } else if (control.kind == StageControl::Actions) {
                for (int dot = 0; dot < 3; ++dot) {
                    const Vec2d center(box.center().x() - 6. + dot * 6., box.center().y());
                    rect(marks, BoundingBoxf(center - Vec2d(1.2, 1.2), center + Vec2d(1.2, 1.2)), WorkspaceStyle::floor_z + 0.04f);
                }
            } else if (control.kind == StageControl::Title) {
                for (int column = 0; column < 2; ++column)
                    for (int row = 0; row < 3; ++row) {
                        const Vec2d center(box.min.x() + 12. + column * 8., box.min.y() + 10. + row * 8.);
                        rect(marks, BoundingBoxf(center - Vec2d(1.5, 1.5), center + Vec2d(1.5, 1.5)), WorkspaceStyle::floor_z + 0.04f);
                    }
            }
        }
        m_stage_surfaces.init_from(std::move(surfaces));
        m_stage_title_bars.init_from(std::move(bars));
        m_stage_outlines.init_from(std::move(outlines));
        m_stage_control_marks.init_from(std::move(marks));
        m_stage_geometry_signature = signature;
    }
    // Hovering chrome changes only its own mark, like the drop outline below. The
    // stage surfaces, title bars and controls keep their existing GPU buffers.
    size_t hover_signature = signature;
    boost::hash_combine(hover_signature, m_stage_hover_id);
    boost::hash_combine(hover_signature, int(m_stage_hover_kind));
    boost::hash_combine(hover_signature, m_stage_hover_corner);
    if (rebuild_geometry || hover_signature != m_stage_hover_signature) {
        m_stage_hover_mark.reset();
        GLModel::Geometry hover;
        hover.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
        for (const auto& control : m_stage_controls) {
            if (control.id != m_stage_hover_id || control.kind != m_stage_hover_kind || control.corner != m_stage_hover_corner)
                continue;
            const auto& box = control.bounds;
            if (control.kind != StageControl::Resize) rect(hover, box, WorkspaceStyle::floor_z + 0.025f);
            else for (const auto& border : {
                BoundingBoxf(box.min, Vec2d(box.max.x(), box.min.y() + 1.)),
                BoundingBoxf(Vec2d(box.min.x(), box.max.y() - 1.), box.max),
                BoundingBoxf(box.min, Vec2d(box.min.x() + 1., box.max.y())),
                BoundingBoxf(Vec2d(box.max.x() - 1., box.min.y()), box.max)}) rect(hover, border, WorkspaceStyle::floor_z + 0.04f);
        }
        if (hover.vertices_count() > 0) m_stage_hover_mark.init_from(std::move(hover));
        m_stage_hover_signature = hover_signature;
    }
    // Entering or leaving a drop target changes only its outline. Keep the
    // stages' surfaces, title bars and controls in their existing GPU buffers.
    if (drop_bounds.defined) {
        // Compare at the same float precision used by GLModel's vertices.
        const Vec2d low = drop_bounds.min.cast<float>().cast<double>();
        const Vec2d high = drop_bounds.max.cast<float>().cast<double>();
        const auto& cached = m_stage_drop_mark.get_bounding_box();
        if (!m_stage_drop_mark.is_initialized() || cached.min.head<2>() != low || cached.max.head<2>() != high) {
            m_stage_drop_mark.reset();
            GLModel::Geometry drop;
            drop.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
            for (const auto& border : {
                BoundingBoxf(drop_bounds.min, Vec2d(drop_bounds.max.x(), drop_bounds.min.y() + 2.)),
                BoundingBoxf(Vec2d(drop_bounds.min.x(), drop_bounds.max.y() - 2.), drop_bounds.max),
                BoundingBoxf(drop_bounds.min, Vec2d(drop_bounds.min.x() + 2., drop_bounds.max.y())),
                BoundingBoxf(Vec2d(drop_bounds.max.x() - 2., drop_bounds.min.y()), drop_bounds.max)})
                rect(drop, border, WorkspaceStyle::floor_z + 0.04f);
            m_stage_drop_mark.init_from(std::move(drop));
        }
    }
    const bool plastic = _is_prepare_plastic_enabled();
    const ShadowRenderContext shadow = _prepare_shadow_context();
    const ShadowTextureBinding binding(plastic ? &shadow : nullptr);
    auto* shader = wxGetApp().get_shader(plastic ? "prepare_flat_receiver" : "flat");
    if (!shader) return;
    shader->start_using();
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);
    if (plastic) {
        shadow.set_uniforms(*shader);
        shader->set_uniform("shadow_world_matrix", Transform3d::Identity());
    }
    const wxColour surface(DesignSystem::color_hex(DesignSystem::ColorRole::SurfaceRaised, dark));
    const wxColour line(DesignSystem::color_hex(DesignSystem::ColorRole::LineControl, dark));
    const ColorRGBA plane = WorkspaceStyle::color(DesignSystem::ColorRole::Viewport, dark);
    m_stage_surfaces.set_color(ColorRGBA(0.8f * plane.r() + 0.2f * surface.Red() / 255.f,
        0.8f * plane.g() + 0.2f * surface.Green() / 255.f, 0.8f * plane.b() + 0.2f * surface.Blue() / 255.f, 1.f));
    m_stage_outlines.set_color(ColorRGBA(line.Red() / 255.f, line.Green() / 255.f, line.Blue() / 255.f, 1.f));
    m_stage_control_marks.set_color(WorkspaceStyle::color(DesignSystem::ColorRole::InkMuted, dark));
    glsafe(::glEnable(GL_DEPTH_TEST));
    m_stage_surfaces.render();
    shader->stop_using();
    // Stage fills receive the same shadows as the surrounding plane. Keep the
    // title bars and editing marks unlit so their contrast stays consistent.
    shader = wxGetApp().get_shader("flat");
    if (!shader) return;
    shader->start_using();
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);
    m_stage_title_bars.set_color(WorkspaceStyle::color(DesignSystem::ColorRole::Surface, dark));
    m_stage_title_bars.render();
    glsafe(::glLineWidth(1.f));
    m_stage_outlines.render();
    m_stage_control_marks.render();
    const wxColour accent(DesignSystem::color_hex(m_stage_hover_kind == StageControl::Resize
        ? DesignSystem::ColorRole::AccentInk : DesignSystem::ColorRole::SurfaceHover, dark));
    m_stage_hover_mark.set_color(ColorRGBA(accent.Red() / 255.f, accent.Green() / 255.f, accent.Blue() / 255.f, 1.f));
    if (m_stage_hover_mark.is_initialized()) m_stage_hover_mark.render();
    if (drop_bounds.defined && m_stage_drop_mark.is_initialized()) {
        const wxColour drop_color(DesignSystem::color_hex(DesignSystem::ColorRole::AccentInk, dark));
        m_stage_drop_mark.set_color(ColorRGBA(drop_color.Red() / 255.f, drop_color.Green() / 255.f, drop_color.Blue() / 255.f, 1.f));
        m_stage_drop_mark.render();
    }
    shader->stop_using();
    shader = wxGetApp().get_shader("printbed");
    if (!shader) return;
    shader->start_using();
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);
    shader->set_uniform("transparent_background", false);
    shader->set_uniform("svg_source", false);
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    glsafe(::glDepthMask(GL_FALSE));
    for (const auto& label : m_stage_labels) {
        glsafe(::glBindTexture(GL_TEXTURE_2D, label.second->texture.get_id()));
        label.second->model.render();
        glsafe(::glBindTexture(GL_TEXTURE_2D, m_stage_edit_texture.get_id()));
        label.second->rename_model.render();
    }
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    glsafe(::glDepthMask(GL_TRUE));
    glsafe(::glDisable(GL_BLEND));
    shader->stop_using();
}

void GLCanvas3D::_render_bed(const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, bool show_axes)
{
    float scale_factor = 1.0;
#if ENABLE_RETINA_GL
    scale_factor = m_retina_helper->get_scale_factor();
#endif // ENABLE_RETINA_GL

    /*
    bool show_texture = ! bottom ||
            (m_gizmos.get_current_type() != GLGizmosManager::FdmSupports
          && m_gizmos.get_current_type() != GLGizmosManager::SlaSupports
          && m_gizmos.get_current_type() != GLGizmosManager::Hollow
          && m_gizmos.get_current_type() != GLGizmosManager::Seam
          && m_gizmos.get_current_type() != GLGizmosManager::MmSegmentation
          && m_gizmos.get_current_type() != GLGizmosManager::FuzzySkin);
    */
    //bool show_texture = true;
    //BBS set axes mode
    if (m_design_canvas) {
        // Design tab: triad at the bed centre = modeling origin (set every frame because
        // set_shape/set_axes_mode otherwise reset it to the bed corner).
        const Vec2d bc = m_bed.build_volume().bed_center();
        m_bed.set_axes_origin(Vec3d(bc.x(), bc.y(), 0.0));
    } else if (m_canvas_type == ECanvasType::CanvasView3D || m_canvas_type == ECanvasType::CanvasPreview) {
        // The active bed's position is its print-coordinate origin in the
        // workspace, refreshed on selection and throughout plate/stage dragging.
        m_bed.set_axes_mode(false);
    } else {
        // With the other plates hidden, the axes go to the current plate as in Preview.
        m_bed.set_axes_mode(m_main_toolbar.is_enabled() && !_hides_inactive_plates());
    }
    const ShadowRenderContext shadow = _prepare_shadow_context();
    const ShadowRenderContext* context = _is_prepare_plastic_enabled() ? &shadow : nullptr;
    const ShadowTextureBinding binding(context);
    m_bed.render(*this, view_matrix, projection_matrix, bottom, scale_factor, show_axes, context);
}

bool GLCanvas3D::_is_below_plate_view_active() const
{
    return dynamic_cast<const GLGizmoPainterBase*>(m_gizmos.get_current()) != nullptr && m_gizmos.is_hiding_instances();
}

// The painting gizmo clips the selected object at the plate, so the part under the plate is not drawn.
// This pass draws that part of the selected instance again at 50% opacity, depth writes off.
void GLCanvas3D::_render_below_plate_volumes()
{
    if (!_is_below_plate_view_active() || m_volumes.empty())
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("gouraud");
    if (shader == nullptr)
        return;

    const Camera& camera = wxGetApp().plater()->get_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    const Transform3d& proj_matrix = camera.get_projection_matrix();
    const int object_idx = m_selection.get_object_idx();
    const int instance_idx = m_selection.get_instance_idx();

    // Depth test stays on so whatever is already in the depth buffer hides the ghost; depth writes
    // are off and back faces are culled, so each pixel blends only the near surface once.
    const GLboolean cull_face = ::glIsEnabled(GL_CULL_FACE);
    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glCullFace(GL_BACK));
    glsafe(::glDepthMask(GL_FALSE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    shader->start_using();
    // Keep z <= SINKING_Z_THRESHOLD, the complement of the clip the painting gizmo applies.
    shader->set_uniform("z_range", std::array<float, 2>{ -FLT_MAX, float(SINKING_Z_THRESHOLD) });
    shader->set_uniform("clipping_plane", m_volumes.get_clipping_plane());
    shader->set_uniform("use_color_clip_plane", false);
    shader->set_uniform("slope.actived", false);
    shader->set_uniform("print_volume.type", -1);
    shader->set_uniform("extruder_printable_heights", std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
    shader->set_uniform("shadow_intensity", 0.0f);

    // simple_render() needs these to reach the plain surface; with ban_color_volume it ignores both.
    ModelObjectPtrs&       model_objects   = wxGetApp().model().objects;
    std::vector<ColorRGBA> extruder_colors = wxGetApp().plater()->get_extruders_colors();

    for (GLVolume* volume : m_volumes.volumes) {
        // is_active cannot gate this pass: the color painter marks the whole instance inactive and
        // draws it in its own gizmo pass. The instance and print-part checks below are what pick
        // this ghost out of the scene.
        if (volume->object_idx() != object_idx || volume->instance_idx() != instance_idx ||
            volume->is_modifier || volume->is_wipe_tower || volume->volume_idx() < 0)
            continue;

        volume->set_render_color();
        ColorRGBA color = volume->render_color;
        color.a(0.5f);
        volume->model.set_color(color);

        const Transform3d model_matrix = volume->world_matrix();
        shader->set_uniform("view_model_matrix", view_matrix * model_matrix);
        shader->set_uniform("projection_matrix", proj_matrix);
        shader->set_uniform("volume_world_matrix", model_matrix);
        const Matrix3d view_normal_matrix = view_matrix.matrix().block(0, 0, 3, 3) * model_matrix.matrix().block(0, 0, 3, 3).inverse().transpose();
        shader->set_uniform("view_normal_matrix", view_normal_matrix);
        // Painted facets would send render() through the MMU segmentation sub-models, which carry
        // their own opaque filament colours; the ghost draws the plain surface so the alpha holds.
        volume->simple_render(shader, model_objects, extruder_colors, false, true);
    }
    shader->stop_using();

    glsafe(::glDisable(GL_BLEND));
    glsafe(::glDepthMask(GL_TRUE));
    if (cull_face == GL_FALSE)
        glsafe(::glDisable(GL_CULL_FACE));
}

bool GLCanvas3D::_hides_inactive_plates() const
{
    return m_canvas_type == ECanvasType::CanvasView3D && !m_design_canvas && wxGetApp().focus_mode();
}

bool GLCanvas3D::_update_inactive_plates_visibility()
{
    const bool hide = _hides_inactive_plates();
    if (!hide && !m_inactive_plates_hidden)
        return false;

    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate*     plate      = hide ? plate_list.get_curr_plate() : nullptr;

    struct Instance
    {
        BoundingBoxf3 box;
        bool          selected{ false };
    };
    std::map<std::pair<int, int>, Instance> instances;
    if (plate != nullptr)
        for (const GLVolume* volume : m_volumes.volumes) {
            Instance& instance = instances[{ volume->object_idx(), volume->instance_idx() }];
            // The footprint counts the same volumes plate membership does, the parts: a modifier
            // or negative volume reaching over another plate does not put the object on it.
            if (!volume->is_modifier)
                instance.box.merge(volume->transformed_convex_hull_bounding_box());
            instance.selected |= volume->selected;
        }

    // A gizmo that hides the other objects shows them all again when it closes.
    const bool keep_hidden = m_gizmos.is_hiding_instances();
    bool changed    = false;
    bool any_hidden = false;
    std::vector<bool> shown_again(m_volumes.volumes.size(), false);
    for (size_t i = 0; i < m_volumes.volumes.size(); ++i) {
        GLVolume*       volume   = m_volumes.volumes[i];
        const Instance* instance = plate != nullptr ? &instances[{ volume->object_idx(), volume->instance_idx() }] : nullptr;
        if (instance != nullptr && !instance->selected && instance->box.defined && !plate->get_bounding_box().overlap(instance->box)) {
            changed |= volume->is_active;
            volume->is_active       = false;
            volume->on_hidden_plate = true;
        } else if (volume->on_hidden_plate && !keep_hidden) {
            volume->is_active       = true;
            volume->on_hidden_plate = false;
            shown_again[i]          = true;
            changed                 = true;
        }
        any_hidden |= volume->on_hidden_plate;
    }

    if (auto* raycasters = get_raycasters_for_picking(SceneRaycaster::EType::Volume))
        for (const std::shared_ptr<SceneRaycasterItem>& item : *raycasters) {
            const int i = SceneRaycaster::decode_id(SceneRaycaster::EType::Volume, item->get_id());
            if (0 <= i && i < int(m_volumes.volumes.size()) && (m_volumes.volumes[i]->on_hidden_plate || shown_again[i]))
                item->set_active(shown_again[i]);
        }
    if (auto* raycasters = get_raycasters_for_picking(SceneRaycaster::EType::Bed))
        for (const std::shared_ptr<SceneRaycasterItem>& item : *raycasters)
            item->set_active(!hide || SceneRaycaster::decode_id(SceneRaycaster::EType::Bed, item->get_id()) / PartPlate::GRABBER_COUNT ==
                                          plate_list.get_curr_plate_index());

    m_inactive_plates_hidden = hide || any_hidden;
    return changed;
}

void GLCanvas3D::_render_platelist(const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, bool only_current, bool only_body, int hover_id, bool render_cali, bool show_grid)
{
    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    // Design tab: its bed stays at the printer bed's home whichever plate is current, so the
    // current plate's exclude areas are moved from that plate onto it.
    PartPlate* curr_plate = plate_list.get_curr_plate();
    const Transform3d plate_view_matrix = m_design_canvas && curr_plate != nullptr ?
        Transform3d(view_matrix * Geometry::translation_transform(-curr_plate->get_origin())) : view_matrix;
    const ShadowRenderContext shadow = _prepare_shadow_context();
    const ShadowRenderContext* context = _is_prepare_plastic_enabled() ? &shadow : nullptr;
    const ShadowTextureBinding binding(context);
    plate_list.render(plate_view_matrix, projection_matrix, bottom, only_current, only_body, hover_id,
        render_cali, show_grid, !m_plate_chrome_enabled, context, _hides_inactive_plates());
}

BoundingBoxf3 GLCanvas3D::_current_plate_box() const
{
    // Design tab: its own bed stands in for the current plate (see _render_platelist).
    const BuildVolume& build_volume = m_bed.build_volume();
    if (m_design_canvas && build_volume.valid()) {
        // Flat at z = 0 like the plate's own box. Merged, as PartPlate builds it: the min/max
        // constructor leaves a flat box undefined.
        const BoundingBoxf bb = build_volume.bounding_volume2d();
        BoundingBoxf3      box;
        box.merge(Vec3d(bb.min.x(), bb.min.y(), 0.));
        box.merge(Vec3d(bb.max.x(), bb.max.y(), 0.));
        return box;
    }
    PartPlate* curr_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    return curr_plate != nullptr ? curr_plate->get_bounding_box() : BoundingBoxf3();
}

// Design tab: CAD grid on the bed plane, drawn in place of the plate's corner-origin grid.
// Generated from the bed centre (= modeling origin) so a grid line passes exactly through the
// triad in both axes. Minor lines every 10 mm, major every 50 mm; the two GLModels are built
// once and rebuilt only when the bed shape changes, not per frame.
void GLCanvas3D::_render_cad_grid(const Transform3d& view_matrix, const Transform3d& projection_matrix)
{
    const BuildVolume& build_volume = m_bed.build_volume();
    if (!build_volume.valid())
        return;

    const Vec2d        center = build_volume.bed_center();
    const BoundingBoxf bb     = build_volume.bounding_volume2d();
    if (!m_cad_grid_valid || m_cad_grid_center != center || m_cad_grid_bb != bb) {
        m_cad_grid_center = center;
        m_cad_grid_bb     = bb;
        m_cad_grid_valid  = true;

        // Same z as PartPlate::GROUND_Z_GRIDLINE (-0.26f): just below the bed fill (GROUND_Z =
        // -0.03f, which is drawn with the depth mask disabled) and above the physical bed model
        // (offset z = -0.41), so the grid never z-fights the bed quad. Chosen by construction,
        // not by magic number: it is the exact z the plate grid already uses on the shared bed.
        const float z = -0.26f;

        auto build_grid = [&z, &center, &bb](double step, GLModel& model) {
            std::vector<std::pair<Vec2d, Vec2d>> segs;
            // Constant-x (vertical on screen) lines, both directions from the centre so the
            // centre column itself is always present. Clipped to the bed bounding box so nothing
            // spills past the bed quad.
            for (double x = center.x(); x >= bb.min.x(); x -= step)
                segs.emplace_back(Vec2d(x, bb.min.y()), Vec2d(x, bb.max.y()));
            for (double x = center.x() + step; x <= bb.max.x(); x += step)
                segs.emplace_back(Vec2d(x, bb.min.y()), Vec2d(x, bb.max.y()));
            // Constant-y (horizontal on screen) lines, same centre-first convention.
            for (double y = center.y(); y >= bb.min.y(); y -= step)
                segs.emplace_back(Vec2d(bb.min.x(), y), Vec2d(bb.max.x(), y));
            for (double y = center.y() + step; y <= bb.max.y(); y += step)
                segs.emplace_back(Vec2d(bb.min.x(), y), Vec2d(bb.max.x(), y));

            GLModel::Geometry data;
            data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3 };
            data.reserve_vertices(2 * segs.size());
            data.reserve_indices(2 * segs.size());
            for (const auto& s : segs) {
                data.add_vertex(Vec3f(float(s.first.x()), float(s.first.y()), z));
                data.add_vertex(Vec3f(float(s.second.x()), float(s.second.y()), z));
                const unsigned int vc = static_cast<unsigned int>(data.vertices_count());
                data.add_line(vc - 2, vc - 1);
            }
            model.init_from(std::move(data));
        };

        m_cad_grid_minor.reset();
        m_cad_grid_major.reset();
        build_grid(10.0, m_cad_grid_minor);
        build_grid(50.0, m_cad_grid_major);
    }

    if (!m_cad_grid_minor.is_initialized() || !m_cad_grid_major.is_initialized())
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("flat");
    if (shader == nullptr)
        return;

    shader->start_using();
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", projection_matrix);

    // White every 5 cm, grey every 1 cm — the SAME in both themes, deliberately. There is no
    // "white bed" to vanish against: the plate is dark grey either way, DEFAULT_MODEL_COLOR
    // {0.326,0.337,0.337} on light and DEFAULT_MODEL_COLOR_DARK {0.255,0.255,0.283} on dark
    // (3DBed.cpp:185-186), a difference of 0.07. A per-theme palette here would be a branch
    // that buys nothing and one more thing to keep in step.
    //
    // For contrast with what this replaces: the plate's own grid uses LINE_TOP_DARK_COLOR, a
    // 0.43 grey, for BOTH its thin and its bold family — which is most of why the stock grid
    // reads as a flat mesh with no scale to it.
    const ColorRGBA minor_color(0.40f, 0.40f, 0.42f, 1.0f);
    const ColorRGBA major_color(0.90f, 0.90f, 0.90f, 1.0f);

    glsafe(::glLineWidth(1.0f));
    m_cad_grid_minor.set_color(minor_color);
    m_cad_grid_minor.render();

    glsafe(::glLineWidth(2.0f));
    m_cad_grid_major.set_color(major_color);
    m_cad_grid_major.render();

    glsafe(::glDisable(GL_BLEND));
}

void GLCanvas3D::_render_shadows(const Transform3d& view_matrix, const Transform3d& projection_matrix, bool map_only)
{
    if (wxGetApp().app_config == nullptr)
        return;
    if (!_is_realistic_view_enabled())
        return;
    const EShadowMode mode = _shadow_mode();
    if (mode == EShadowMode::Off)
        return;

    // The preview canvas holds no volumes of its own for FFF. Once slicing has run its printed
    // geometry is the G-code toolpaths, which both cast into the map here and sample it back in
    // _render_gcode; before slicing there are only shells, and nothing casts at all. View3D and
    // SLA preview use m_volumes. The shells are deliberately never casters: they are a
    // translucent ghost of the whole object, so they would drop the solid shadow of a print that
    // has not been sliced, and at any layer below the last, one that is not there yet.
    const bool toolpath_casters = m_canvas_type == ECanvasType::CanvasPreview && m_gcode_viewer.has_data();
    if (!toolpath_casters && m_volumes.empty())
        return;

    if (OpenGLManager::get_framebuffers_type() == OpenGLManager::EFramebufferType::Arb) {

        // Orbit: the light used for shading, fixed to the camera. Static: a world light, also used for shading.
        const Vec3d light_dir_eye = Vec3d(-0.4574957, 0.4574957, 0.7624929).normalized();
        const Matrix3d view_rot = view_matrix.matrix().block<3, 3>(0, 0);
        const Vec3d dir_to_light = mode == EShadowMode::Static ? STATIC_LIGHT_DIR :
                                                                 Vec3d((view_rot.transpose() * light_dir_eye).normalized());

        // Bounding box of the printable objects (the shadow casters).
        BoundingBoxf3 obj_bb;
        if (toolpath_casters) {
            // Merged corner by corner: BoundingBoxf3(min, max) marks itself undefined at zero
            // Z extent, which a single layer print gives, and the check below would then drop
            // every shadow in the frame.
            const BoundingBoxf3& paths_bb = m_gcode_viewer.get_paths_bounding_box();
            if ((paths_bb.min.array() <= paths_bb.max.array()).all()) {
                obj_bb.merge(paths_bb.min);
                obj_bb.merge(paths_bb.max);
            }
            // Only the enabled layers are drawn, so fitting the map to the whole print wastes
            // its depth range and makes contact shadows shift as the slider moves. The z = 0
            // shadow is enclosed separately below, so the plate shadow is unaffected. A belt
            // print's layers are tilted and its layer Zs are print Zs, which bound none of its
            // toolpaths in either view, so it keeps the whole print.
            const std::vector<double> layer_zs = m_gcode_viewer.get_layers_zs();
            if (!layer_zs.empty() && !m_gcode_viewer.is_belt_view()) {
                const std::array<size_t, 2>& layers_range = m_gcode_viewer.get_layers_z_range();
                const size_t top    = std::min<size_t>(layers_range[1], layer_zs.size() - 1);
                const size_t bottom = std::min(layers_range[0], top);
                // Layer Z drops back down for each object in a by object print, so take the highest enabled layer.
                const double max_z = *std::max_element(layer_zs.begin() + bottom, layer_zs.begin() + top + 1);
                obj_bb.max.z() = std::max(obj_bb.min.z(), std::min(obj_bb.max.z(), max_z));
            }
        }
        else {
            for (const GLVolume* volume : m_volumes.volumes) {
                if (volume == nullptr || !volume->is_active || !volume->printable || volume->is_modifier || volume->is_wipe_tower)
                    continue;
                obj_bb.merge(volume->transformed_bounding_box());
            }
        }
        if (!obj_bb.defined)
            return; // no objects to cast shadows

        const unsigned int size = 2048;
        Matrix4d light_view = Matrix4d::Identity();
        Matrix4d light_proj = Matrix4d::Identity();
        Vec3d eye = Vec3d::Zero();
        if (map_only) {
            const auto fit = fit_workspace_shadow(obj_bb, dir_to_light, size,
                WorkspaceStyle::floor_z);
            if (!fit)
                return;
            light_view = fit->view.matrix();
            light_proj = fit->projection.matrix();
            m_shadow_depth_bias = fit->depth_bias;
            m_shadow_plate_bounds = fit->receiver_bounds;
        } else {
            // Orthographic light-space basis (z points toward the light).
            const Vec3d up     = (std::abs(dir_to_light.z()) > 0.99) ? Vec3d::UnitY() : Vec3d::UnitZ();
            const Vec3d z_axis = dir_to_light;
            const Vec3d x_axis = up.cross(z_axis).normalized();
            const Vec3d y_axis = z_axis.cross(x_axis).normalized();

            // Fit the frustum to the object AABB *and* the object's shadow projected onto the plate
            // (clamped to the plate footprint). This keeps the map tight/high-res for short shadows
            // while still covering long shadows at grazing light angles, which previously fell outside
            // the map and were clipped.
            const Vec3d ray_dir = -dir_to_light; // direction the shadow travels
            const BoundingBoxf3 plate_bb = m_bed.build_volume().valid() ? m_bed.build_volume().bounding_volume() : obj_bb;

            Vec3d lmin(DBL_MAX, DBL_MAX, DBL_MAX);
            Vec3d lmax(-DBL_MAX, -DBL_MAX, -DBL_MAX);
            auto enclose = [&](const Vec3d& p) {
                const Vec3d lp(x_axis.dot(p), y_axis.dot(p), z_axis.dot(p));
                lmin = lmin.cwiseMin(lp);
                lmax = lmax.cwiseMax(lp);
            };
            // The plate area a shadow can reach: the casters' footprint and where their corners land on z = 0.
            Vec2d reach_min(DBL_MAX, DBL_MAX);
            Vec2d reach_max(-DBL_MAX, -DBL_MAX);
            auto reach = [&](const Vec3d& p) {
                reach_min = reach_min.cwiseMin(Vec2d(p.x(), p.y()));
                reach_max = reach_max.cwiseMax(Vec2d(p.x(), p.y()));
            };
            for (int i = 0; i < 8; ++i) {
                const Vec3d corner((i & 1) ? obj_bb.max.x() : obj_bb.min.x(),
                                   (i & 2) ? obj_bb.max.y() : obj_bb.min.y(),
                                   (i & 4) ? obj_bb.max.z() : obj_bb.min.z());
                enclose(corner);
                reach(corner);
                // Where this corner's shadow lands on z = 0, clamped to the plate so a grazing angle
                // (t -> infinity) stays bounded.
                if (ray_dir.z() < -1e-6) {
                    const double t = -corner.z() / ray_dir.z();
                    Vec3d s = corner + t * ray_dir;
                    s.x() = std::min(std::max(s.x(), plate_bb.min.x()), plate_bb.max.x());
                    s.y() = std::min(std::max(s.y(), plate_bb.min.y()), plate_bb.max.y());
                    s.z() = 0.0;
                    enclose(s);
                    reach(s);
                }
            }

            // Light "camera" placed just past the nearest enclosed point, looking toward the scene.
            const double range  = lmax.z() - lmin.z();
            const double margin = std::max(1.0, 0.05 * range);
            const double cx     = 0.5 * (lmin.x() + lmax.x());
            const double cy     = 0.5 * (lmin.y() + lmax.y());
            eye = x_axis * cx + y_axis * cy + z_axis * (lmax.z() + margin);

            light_view = Matrix4d::Identity();
            light_view.block<1, 3>(0, 0) = x_axis.transpose();
            light_view.block<1, 3>(1, 0) = y_axis.transpose();
            light_view.block<1, 3>(2, 0) = z_axis.transpose();
            light_view(0, 3) = -x_axis.dot(eye);
            light_view(1, 3) = -y_axis.dot(eye);
            light_view(2, 3) = -z_axis.dot(eye);

            // Ortho fit to the light-space extent (symmetric in X/Y around cx,cy; +2% edge padding).
            const double halfx  = std::max(0.5 * (lmax.x() - lmin.x()), 1.0) * 1.02;
            const double halfy  = std::max(0.5 * (lmax.y() - lmin.y()), 1.0) * 1.02;
            const double near_z = margin * 0.5;
            const double far_z  = range + margin * 1.5;
            light_proj = Matrix4d::Identity();
            light_proj(0, 0) = 1.0 / halfx;
            light_proj(1, 1) = 1.0 / halfy;
            light_proj(2, 2) = -2.0 / (far_z - near_z);
            light_proj(2, 3) = -(far_z + near_z) / (far_z - near_z);

            // Padded by the filter's 2 texel reach, stretched where the light grazes the plate.
            const double reach_margin = 3.0 * 2.0 * std::max(halfx, halfy) / size / std::max(0.1, std::abs(dir_to_light.z()));
            m_shadow_plate_bounds = { float(reach_min.x() - reach_margin), float(reach_min.y() - reach_margin),
                                      float(reach_max.x() + reach_margin), float(reach_max.y() + reach_margin) };
        }
        m_shadow_light_vp = Transform3d(light_proj * light_view);

        if (m_shadow_map_texture_id == 0) {
            glsafe(::glGenTextures(1, &m_shadow_map_texture_id));
            glsafe(::glBindTexture(GL_TEXTURE_2D, m_shadow_map_texture_id));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER));
            glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER));
            const float border[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
            glsafe(::glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border));
            m_shadow_map_size = 0;
        }
        if (m_shadow_map_size != size) {
            glsafe(::glBindTexture(GL_TEXTURE_2D, m_shadow_map_texture_id));
            glsafe(::glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr));
            m_shadow_map_size = size;
        }
        if (m_shadow_map_fbo == 0)
            glsafe(::glGenFramebuffers(1, &m_shadow_map_fbo));

        GLGizmoBase* gizmo = m_gizmos.get_current();
        const ClippingPlane caster_clip = gizmo != nullptr && !gizmo->apply_clipping_plane() ?
            ClippingPlane::ClipsNothing() : _get_volumes_clipping_plane();
        const Vec2d caster_z_range = m_use_clipping_planes ?
            Vec2d(-m_clipping_planes[0].get_data()[3], m_clipping_planes[1].get_data()[3]) :
            Vec2d(-FLT_MAX, FLT_MAX);
        // Panning and zooming do not change an orbit light's direction either.
        // Reuse the toolpath map until the light frustum or enabled paths change;
        // orbiting still changes light_view and invalidates it.
        size_t cache_key = 0;
        if (mode == EShadowMode::Static || toolpath_casters) {
            cache_key = _shadow_casters_signature(toolpath_casters, map_only);
            for (int i = 0; i < 16; ++i)
                boost::hash_combine(cache_key, m_shadow_light_vp.matrix().data()[i]);
            boost::hash_combine(cache_key, map_only);
            if (map_only) {
                for (int i = 0; i < 4; ++i)
                    boost::hash_combine(cache_key, caster_clip.get_data()[i]);
                boost::hash_combine(cache_key, caster_z_range.x());
                boost::hash_combine(cache_key, caster_z_range.y());
            }
        }
        if (cache_key != 0 && cache_key == m_shadow_map_key)
            m_shadow_map_valid = true;
        else {
            m_shadow_map_key = 0;
            // Save OpenGL state that we will modify
            GLint prev_viewport[4] = { 0, 0, 0, 0 };
            glsafe(::glGetIntegerv(GL_VIEWPORT, prev_viewport));
            GLint prev_fbo = 0;
            glsafe(::glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev_fbo));
            GLboolean prev_color_mask[4] = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
            glsafe(::glGetBooleanv(GL_COLOR_WRITEMASK, prev_color_mask));
            const GLboolean prev_cull = ::glIsEnabled(GL_CULL_FACE);
            GLint prev_depth_func = GL_LESS;
            glsafe(::glGetIntegerv(GL_DEPTH_FUNC, &prev_depth_func));
            GLboolean prev_depth_mask = GL_TRUE;
            glsafe(::glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_mask));
            glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, m_shadow_map_fbo));
            glsafe(::glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_shadow_map_texture_id, 0));
            glsafe(::glDrawBuffer(GL_NONE));
            glsafe(::glReadBuffer(GL_NONE));

            if (::glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
                glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo)));
                m_shadow_map_valid = false;
            } else {
                glsafe(::glViewport(0, 0, size, size));
                glsafe(::glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE));
                glsafe(::glEnable(GL_DEPTH_TEST));
                glsafe(::glDepthMask(GL_TRUE));
                glsafe(::glDepthFunc(GL_LESS));
                glsafe(::glClear(GL_DEPTH_BUFFER_BIT));
                glsafe(::glEnable(GL_POLYGON_OFFSET_FILL));
                glsafe(::glPolygonOffset(4.0f, 4.0f));
                glsafe(::glDisable(GL_CULL_FACE));

                if (toolpath_casters)
                    m_gcode_viewer.render_shadow_casters(Transform3d(light_view), Transform3d(light_proj), eye);
                // Only this branch draws through "flat_clip"; the toolpaths bring their own program.
                else if (GLShaderProgram* shader = wxGetApp().get_shader("flat_clip"); shader != nullptr) {
                    shader->start_using();
                    shader->set_uniform("projection_matrix", Transform3d(light_proj));
                    shader->set_uniform("clipping_plane", caster_clip.get_data());
                    shader->set_uniform("z_range", caster_z_range);
                    for (GLVolume* volume : m_volumes.volumes) {
                        if (volume == nullptr || !volume->is_active || !volume->printable || volume->is_modifier || volume->is_wipe_tower)
                            continue;
                        const Transform3d world = volume->world_matrix();
                        shader->set_uniform("volume_world_matrix", world);
                        shader->set_uniform("view_model_matrix", Transform3d(light_view) * world);
                        volume->model.render(shader);
                    }
                    shader->stop_using();
                }

                // Restore state
                glsafe(::glDisable(GL_POLYGON_OFFSET_FILL));
                glsafe(::glColorMask(prev_color_mask[0], prev_color_mask[1], prev_color_mask[2], prev_color_mask[3]));
                if (prev_cull)
                    glsafe(::glEnable(GL_CULL_FACE));
                else
                    glsafe(::glDisable(GL_CULL_FACE));
                glsafe(::glDepthFunc(prev_depth_func));
                glsafe(::glDepthMask(prev_depth_mask));
                glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(prev_fbo)));
                glsafe(::glViewport(prev_viewport[0], prev_viewport[1], prev_viewport[2], prev_viewport[3]));

                m_shadow_map_valid = true;
            }
            if (m_shadow_map_valid)
                m_shadow_map_key = cache_key;
        }
    } else {
        m_shadow_map_valid = false;
    }

    // ----------------------------------------------------------------------------------
    // Unified plate shadow: draw the build-plate footprint and darken it wherever the same
    // depth shadow map (built above) says the light is occluded. This replaces the old planar
    // stencil projection so plate, object and self shadows all come from one technique.
    // Enhanced receivers sample the map during their own surface draw.
    if (map_only)
        return;

    // ----------------------------------------------------------------------------------
    if (!m_shadow_map_valid)
        return;

    GLShaderProgram* plate_shader = wxGetApp().get_shader("printbed_shadow");
    if (plate_shader == nullptr)
        return;

    if (const BuildVolume& build_volume = m_bed.build_volume(); build_volume.valid()) {
        const std::string mask_key = build_volume.type() == BuildVolume_Type::Rectangle
            ? (boost::format("rect|%1$.5f|%2$.5f|%3$.5f|%4$.5f")
                % build_volume.bounding_volume().min.x()
                % build_volume.bounding_volume().min.y()
                % build_volume.bounding_volume().max.x()
                % build_volume.bounding_volume().max.y()).str()
            : (build_volume.type() == BuildVolume_Type::Circle
                ? (boost::format("circle|%1$.5f|%2$.5f|%3$.5f")
                    % unscaled<double>(build_volume.circle().center.x())
                    % unscaled<double>(build_volume.circle().center.y())
                    % unscaled<double>(build_volume.circle().radius)).str()
                : std::string("invalid"));

        if (mask_key != m_plate_shadow_mask_key) {
            m_plate_shadow_mask.reset();
            m_plate_shadow_mask_key = mask_key;

            GLModel::Geometry mask;
            mask.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };

            if (build_volume.type() == BuildVolume_Type::Rectangle) {
                const BoundingBox3Base<Vec3d> bb = build_volume.bounding_volume();
                mask.reserve_vertices(4);
                mask.reserve_indices(6);
                mask.add_vertex(Vec3f((float)bb.min.x(), (float)bb.min.y(), 0.0f));
                mask.add_vertex(Vec3f((float)bb.max.x(), (float)bb.min.y(), 0.0f));
                mask.add_vertex(Vec3f((float)bb.max.x(), (float)bb.max.y(), 0.0f));
                mask.add_vertex(Vec3f((float)bb.min.x(), (float)bb.max.y(), 0.0f));
                mask.add_triangle(0, 1, 2);
                mask.add_triangle(0, 2, 3);
            }
            else if (build_volume.type() == BuildVolume_Type::Circle) {
                const Vec2f c = Vec2f(unscaled<float>(build_volume.circle().center.x()), unscaled<float>(build_volume.circle().center.y()));
                const float r = unscaled<float>(build_volume.circle().radius);
                const int segments = 64;
                mask.reserve_vertices(segments + 1);
                mask.reserve_indices(segments * 3);
                mask.add_vertex(Vec3f(c.x(), c.y(), 0.0f));
                for (int i = 0; i < segments; ++i) {
                    const float a = (2.0f * float(PI) * float(i)) / float(segments);
                    mask.add_vertex(Vec3f(c.x() + r * std::cos(a), c.y() + r * std::sin(a), 0.0f));
                }
                for (int i = 0; i < segments; ++i) {
                    const unsigned int i1 = 1 + i;
                    const unsigned int i2 = 1 + ((i + 1) % segments);
                    mask.add_triangle(0, i1, i2);
                }
            }

            if (mask.vertices_count() > 0 && mask.indices_count() > 0)
                m_plate_shadow_mask.init_from(std::move(mask));
        }

        if (m_plate_shadow_mask.is_initialized()) {
            // Blend the shadow over the already-drawn plate. Depth test keeps it behind anything
            // already in front; depth writes are off, and a small negative polygon offset lifts it
            // just above the bed to avoid z-fighting.
            GLboolean prev_depth_mask = GL_TRUE;
            glsafe(::glGetBooleanv(GL_DEPTH_WRITEMASK, &prev_depth_mask));
            GLint prev_depth_func = GL_LESS;
            glsafe(::glGetIntegerv(GL_DEPTH_FUNC, &prev_depth_func));

            glsafe(::glEnable(GL_DEPTH_TEST));
            glsafe(::glDepthMask(GL_FALSE));
            glsafe(::glDepthFunc(GL_LEQUAL));
            glsafe(::glEnable(GL_BLEND));
            glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
            glsafe(::glEnable(GL_POLYGON_OFFSET_FILL));
            glsafe(::glPolygonOffset(-1.0f, -1.0f));

            glsafe(::glActiveTexture(GL_TEXTURE4));
            glsafe(::glBindTexture(GL_TEXTURE_2D, m_shadow_map_texture_id));
            glsafe(::glActiveTexture(GL_TEXTURE0));

            plate_shader->start_using();
            plate_shader->set_uniform("view_model_matrix", view_matrix);
            plate_shader->set_uniform("projection_matrix", projection_matrix);
            plate_shader->set_uniform("shadow_map", 4);
            plate_shader->set_uniform("shadow_light_vp", m_shadow_light_vp);
            plate_shader->set_uniform("shadow_intensity", 0.35f);
            plate_shader->set_uniform("shadow_map_texel", 1.0f / static_cast<float>(m_shadow_map_size));
            plate_shader->set_uniform("shadow_bounds", m_shadow_plate_bounds);
            m_plate_shadow_mask.render(plate_shader);
            plate_shader->stop_using();

            glsafe(::glActiveTexture(GL_TEXTURE4));
            glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            glsafe(::glActiveTexture(GL_TEXTURE0));

            glsafe(::glDisable(GL_POLYGON_OFFSET_FILL));
            glsafe(::glDisable(GL_BLEND));
            glsafe(::glDepthFunc(prev_depth_func));
            glsafe(::glDepthMask(prev_depth_mask));
        }
    }
}


void GLCanvas3D::_render_plane() const
{
    ;//TODO render assemble plane
}

//BBS: add outline drawing logic
void GLCanvas3D::_render_objects(GLVolumeCollection::ERenderType type, bool with_outline)
{
    if (m_volumes.empty())
        return;

    glsafe(::glEnable(GL_DEPTH_TEST));

    m_camera_clipping_plane = _get_volumes_clipping_plane();

    if (m_picking_enabled)
        // Update the layer editing selection to the tallest object selected, update the current object maximum Z.
        _update_layers_editing_objects(true);

    if (const BuildVolume &build_volume = m_bed.build_volume(); build_volume.valid()) {
        switch (build_volume.type()) {
        case BuildVolume_Type::Rectangle: {
            const BoundingBox3Base<Vec3d> bed_bb = build_volume.bounding_volume().inflated(BuildVolume::SceneEpsilon);
            m_volumes.set_print_volume({ 0, // Rectangle
                { float(bed_bb.min.x()), float(bed_bb.min.y()), float(bed_bb.max.x()), float(bed_bb.max.y()) },
                { 0.0f, float(build_volume.printable_height()) } });
            break;
        }
        case BuildVolume_Type::Circle: {
            m_volumes.set_print_volume({ 1, // Circle
                { unscaled<float>(build_volume.circle().center.x()), unscaled<float>(build_volume.circle().center.y()), unscaled<float>(build_volume.circle().radius + BuildVolume::SceneEpsilon), 0.0f },
                { 0.0f, float(build_volume.printable_height() + BuildVolume::SceneEpsilon) } });
            break;
        }
        default:
        case BuildVolume_Type::Convex:
        case BuildVolume_Type::Custom: {
            m_volumes.set_print_volume({ static_cast<int>(type),
                { -FLT_MAX, -FLT_MAX, FLT_MAX, FLT_MAX },
                { -FLT_MAX, FLT_MAX } }
            );
        }
        }
        if (m_requires_check_outside_state) {
            m_volumes.check_outside_state(build_volume, nullptr, nullptr);
            m_requires_check_outside_state = false;
        }
    }

    const std::array<float, 2> z_range = volumes_z_range(*this);
    m_volumes.set_z_range(z_range[0], z_range[1]);

    GLGizmosManager& gm = get_gizmos_manager();
    GLGizmoBase* current_gizmo = gm.get_current();
    if (current_gizmo && !current_gizmo->apply_clipping_plane()) {
        m_volumes.set_clipping_plane(ClippingPlane::ClipsNothing().get_data());
    }
    else {
        m_volumes.set_clipping_plane(m_camera_clipping_plane.get_data());
    }
    if (m_canvas_type == CanvasAssembleView || !m_sinking_contours_enabled)
        m_volumes.set_show_sinking_contours(false);
    else
        m_volumes.set_show_sinking_contours(!m_gizmos.is_hiding_instances());

    // Orca: X-Ray replaces both shaded passes with a single one, driven from the opaque call, and
    // reuses the volume state (print volume, z range, clipping plane) set up above.
    if (_is_xray_view_active()) {
        if (type == GLVolumeCollection::ERenderType::Opaque)
            _render_xray_volumes();
        else
            _render_imex_ghosts_xray();
        m_camera_clipping_plane = ClippingPlane::ClipsNothing();
        return;
    }

    const bool realistic_mode = _is_realistic_view_enabled();
    const bool realistic_phong = wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_REALISTIC_PHONG);
    const bool plastic = _is_prepare_plastic_enabled() && type == GLVolumeCollection::ERenderType::Opaque;
    const std::string shader_name = plastic ? "prepare_plastic" :
        (m_studio_lighting || (realistic_mode && realistic_phong)) ? "phong" : "gouraud";
    GLShaderProgram* shader = wxGetApp().get_shader(shader_name);
    if (shader == nullptr && shader_name != "gouraud")
        shader = wxGetApp().get_shader("gouraud");
    const bool studio = m_studio_lighting && shader != nullptr && shader->get_name() == "phong";
    ECanvasType canvas_type = this->m_canvas_type;
    bool                 partly_inside_enable = canvas_type == ECanvasType::CanvasAssembleView ? false : true;
    // The edited printer's per-extruder printable heights feed the object shader's
    // extruder_printable_heights uniform. Empty for single-extruder printers, so the shader flag stays
    // 0.0 and rendering is pixel-identical there (see GLVolumeCollection::render).
    auto printable_height_option = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("extruder_printable_height");
    std::vector<double>* printable_heights = printable_height_option ? &printable_height_option->values : nullptr;
    if (shader != nullptr) {
        shader->start_using();

        const bool phong_ssao = wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_PHONG_SSAO);
        shader->set_uniform("enable_ssao", phong_ssao);
        // Set on every use: the program is shared, so a canvas that leaves it unset would inherit
        // the last canvas's choice.
        shader->set_uniform("lighting_model", studio ? 1 : 0);
        GLint previous_radiance = 0, previous_brdf = 0, previous_active = 0;
        if (plastic) {
            glGetIntegerv(GL_ACTIVE_TEXTURE, &previous_active);
            glActiveTexture(GL_TEXTURE2);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_radiance);
            glActiveTexture(GL_TEXTURE3);
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous_brdf);
            glActiveTexture(previous_active);
            const Camera& camera = wxGetApp().plater()->get_camera();
            const Matrix3d rotation = camera.get_view_matrix().matrix().block<3, 3>(0, 0);
            const ShadowRenderContext shadow = _prepare_shadow_context();
            const Vec3d world_key = rotation.transpose() * shadow.light_direction_eye.cast<double>();
            const Matrix3d room_rotation = Eigen::Quaterniond::FromTwoVectors(STATIC_LIGHT_DIR, world_key).toRotationMatrix();
            shader->set_uniform("inverse_view_rotation", Matrix3f(rotation.transpose().cast<float>()));
            shader->set_uniform("environment_rotation", Matrix3f(room_rotation.transpose().cast<float>()));
            shader->set_uniform("plastic_fill_dir", Vec3f((rotation * room_rotation * Vec3d(0.8, 0.3, 0.55).normalized()).cast<float>()));
            shader->set_uniform("world_up_eye", Vec3f((rotation * room_rotation * Vec3d::UnitZ()).cast<float>()));
            shader->set_uniform("plastic_layer_up_eye", Vec3f((rotation * Vec3d::UnitZ()).cast<float>()));
            shader->set_uniform("plastic_orthographic", camera.get_type() == Camera::EType::Ortho);
#if !SLIC3R_OPENGL_ES
            shader->set_uniform("plastic_encode_srgb", !glIsEnabled(GL_FRAMEBUFFER_SRGB));
#endif
            shader->set_uniform("studio_radiance", 2);
            shader->set_uniform("studio_brdf", 3);
            const bool environment = m_studio_environment.ensure_loaded();
            shader->set_uniform("studio_environment_enabled", environment);
            if (environment) {
                glsafe(::glActiveTexture(GL_TEXTURE2));
                glsafe(::glBindTexture(GL_TEXTURE_2D, m_studio_environment.radiance_texture()));
                glsafe(::glActiveTexture(GL_TEXTURE3));
                glsafe(::glBindTexture(GL_TEXTURE_2D, m_studio_environment.brdf_texture()));
                glsafe(::glActiveTexture(GL_TEXTURE0));
            }
            shadow.set_uniforms(*shader);
        }
        shader->set_uniform("translucent_gloss", realistic_mode);
        if (studio) {
            const Transform3d& view = wxGetApp().plater()->get_camera().get_view_matrix();
            shader->set_uniform("world_up_eye", Vec3f((view.matrix().block<3, 3>(0, 0) * Vec3d::UnitZ()).cast<float>()));
        }

        // Object-on-object and self shadows: sample the depth map built in _render_shadow_map_pass().
        // shadow_intensity == 0 disables the effect entirely (unchanged behavior when off / unsupported).
        if (m_shadow_map_valid && m_shadow_map_texture_id != 0) {
            glsafe(::glActiveTexture(GL_TEXTURE4));
            glsafe(::glBindTexture(GL_TEXTURE_2D, m_shadow_map_texture_id));
            glsafe(::glActiveTexture(GL_TEXTURE0));
            shader->set_uniform("shadow_map", 4);
            shader->set_uniform("shadow_light_vp", m_shadow_light_vp);
            shader->set_uniform("shadow_map_texel", 1.0f / static_cast<float>(m_shadow_map_size));
            shader->set_uniform("shadow_intensity", plastic ? 0.85f : 0.35f);
        }
        else
            shader->set_uniform("shadow_intensity", 0.0f);
        const std::optional<Vec3d> static_light = plastic ?
            std::optional<Vec3d>(_prepare_shadow_context().light_direction_eye.cast<double>()) : _static_light_dir_eye();
        shader->set_uniform("use_static_light", static_light.has_value());
        if (static_light.has_value())
            shader->set_uniform("static_light_dir", *static_light);

        std::vector<GLVolume*>* outlined_volumes = wxGetApp().show_outline() ? &m_outlined_volumes : nullptr;
        switch (type)
        {
        default:
        case GLVolumeCollection::ERenderType::Opaque:
        {
            GLGizmosManager& gm = get_gizmos_manager();
            if (dynamic_cast<GLGizmoPainterBase*>(gm.get_current()) == nullptr)
            {
                if (m_picking_enabled && m_layers_editing.is_enabled() && (m_layers_editing.last_object_id != -1) && (m_layers_editing.object_max_z() > 0.0f)) {
                const Camera& camera = wxGetApp().plater()->get_camera();
                m_volumes.render(type, false, camera.get_view_matrix(), camera.get_projection_matrix(), [this](const GLVolume& volume) {
                    // Which volume to paint without the layer height profile shader?
                    return volume.is_active && (volume.is_modifier || !m_layers_editing.is_edited_object(volume.composite_id.object_id));
                    }, true, nullptr, outlined_volumes);
                    m_layers_editing.render_volumes(*this, m_volumes);
                }
                else {
                    /*if (wxGetApp().plater()->is_wireframe_enabled()) {
                        if (wxGetApp().plater()->is_show_wireframe())
                            shader->set_uniform("show_wireframe", true);
                        else
                            shader->set_uniform("show_wireframe", false);
                    }*/
                    //BBS:add assemble view related logic
                    // do not cull backfaces to show broken geometry, if any
                const Camera& camera = wxGetApp().plater()->get_camera();
                    m_volumes.render(type, m_picking_enabled, camera.get_view_matrix(), camera.get_projection_matrix(), [this, canvas_type](const GLVolume& volume) {
                        if (canvas_type == ECanvasType::CanvasAssembleView) {
                            return !volume.is_modifier && !volume.is_wipe_tower;
                        }
                        else {
                            return (m_render_sla_auxiliaries || volume.composite_id.volume_id >= 0);
                        }
                        },
                        partly_inside_enable, printable_heights, outlined_volumes);
                }
            }
            else {
                // In case a painting gizmo is open, it should render the painted triangles
                // before transparent objects are rendered. Otherwise they would not be
                // visible when inside modifier meshes etc.
//                GLGizmosManager::EType type = gm.get_current_type();
                if (dynamic_cast<GLGizmoPainterBase*>(gm.get_current())) {
                    shader->stop_using();
                    gm.render_painter_gizmo();
                    shader->start_using();
                }
            }

            _render_section_view_caps();
            break;
        }
        case GLVolumeCollection::ERenderType::Transparent:
        {
            /*if (wxGetApp().plater()->is_wireframe_enabled()) {
                if (wxGetApp().plater()->is_show_wireframe())
                    shader->set_uniform("show_wireframe", true);
                else
                    shader->set_uniform("show_wireframe", false);
            }*/
            const Camera& camera = wxGetApp().plater()->get_camera();
            //BBS:add assemble view related logic
            m_volumes.render(type, false, camera.get_view_matrix(), camera.get_projection_matrix(), [canvas_type](const GLVolume& volume) {
                if (canvas_type == ECanvasType::CanvasAssembleView) {
                    return !volume.is_modifier;
                }
                else {
                    return true;
                }
                },
                partly_inside_enable, printable_heights, outlined_volumes);
            // IMEX ghosts are transparent and share the same shader/camera state;
            // render them right after the main transparent pass while the shader is still bound.
            _render_imex_ghosts();
            break;
        }
        }

        /*if (wxGetApp().plater()->is_wireframe_enabled()) {
            shader->set_uniform("show_wireframe", false);
        }*/

        if (m_shadow_map_valid && m_shadow_map_texture_id != 0) {
            glsafe(::glActiveTexture(GL_TEXTURE4));
            glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            glsafe(::glActiveTexture(GL_TEXTURE0));
        }
        shader->set_uniform("use_static_light", false);
        if (plastic) {
            glsafe(::glActiveTexture(GL_TEXTURE2));
            glsafe(::glBindTexture(GL_TEXTURE_2D, previous_radiance));
            glsafe(::glActiveTexture(GL_TEXTURE3));
            glsafe(::glBindTexture(GL_TEXTURE_2D, previous_brdf));
            glsafe(::glActiveTexture(previous_active));
        }

        shader->stop_using();
    }

    m_camera_clipping_plane = ClippingPlane::ClipsNothing();
}

void GLCanvas3D::_render_selection_outline()
{
    // With the clipping the object passes left in m_volumes.
    m_selection_outline.render(m_outlined_volumes, wxGetApp().plater()->get_camera(), m_volumes.get_z_range(),
                               m_volumes.get_clipping_plane(), get_scale(), m_background);
    m_outlined_volumes.clear();
}

void GLCanvas3D::_render_section_view_caps()
{
    // A gizmo with its own clipper draws its own cut faces.
    const ClippingPlane plane = m_gizmos.get_clipping_plane().has_value() ? ClippingPlane::ClipsNothing() : _get_section_view_plane();
    if (!plane.is_active() || m_model == nullptr) {
        m_section_view_caps.clear();
        return;
    }

    // Last frame's clippers are reused, so unchanged cuts are not recomputed.
    std::map<const GLVolume*, MeshClipper> caps;
    for (const GLVolume* volume : m_volumes.volumes) {
        if (!volume->is_active || volume->is_modifier || volume->is_wipe_tower || volume->volume_idx() < 0 ||
            volume->object_idx() >= int(m_model->objects.size()))
            continue;
        const ModelObject* object = m_model->objects[volume->object_idx()];
        if (volume->volume_idx() >= int(object->volumes.size()))
            continue;
        // Skip volumes the plane misses.
        const BoundingBoxf3& box = volume->transformed_bounding_box();
        if (std::abs(plane.distance(box.center())) > 0.5 * box.size().dot(plane.get_normal().cwiseAbs()))
            continue;

        auto node = m_section_view_caps.extract(volume);
        MeshClipper& clipper = node ? caps.insert(std::move(node)).position->second : caps[volume];
        clipper.set_mesh(object->volumes[volume->volume_idx()]->mesh().its);
        clipper.set_plane(plane);
        clipper.set_transformation(Geometry::Transformation(volume->world_matrix()));
        // No cut face below the plate.
        if (m_canvas_type != CanvasAssembleView)
            clipper.set_limiting_plane(ClippingPlane(Vec3d::UnitZ(), -SINKING_Z_THRESHOLD));
        // The part's own color, below the 30-85% of it its lit faces show, or above them on a dark part.
        const ColorRGB color = to_rgb(volume->render_color);
        const float    luma  = 0.299f * color.r() + 0.587f * color.g() + 0.114f * color.b();
        clipper.render_cut(to_rgba(luma > 0.3f ? 0.35f * color : lerp(color, ColorRGB::WHITE(), 0.4f)));
    }
    m_section_view_caps = std::move(caps);
}

bool GLCanvas3D::_is_xray_view_active() const
{
    if (m_canvas_type == ECanvasType::CanvasPreview || !wxGetApp().plater()->is_show_xray())
        return false;

    // A painting gizmo and the layer height editor draw the object through their own shaders, and
    // would lose what they draw if X-Ray took the pass over.
    if (dynamic_cast<const GLGizmoPainterBase*>(m_gizmos.get_current()) != nullptr)
        return false;
    return !(m_picking_enabled && m_layers_editing.is_enabled() && m_layers_editing.last_object_id != -1 &&
             m_layers_editing.object_max_z() > 0.0f);
}

void GLCanvas3D::_render_xray_volumes()
{
    if (m_volumes.empty())
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("xray");
    if (shader == nullptr)
        return;

    const Camera&     camera      = wxGetApp().plater()->get_camera();
    const ECanvasType canvas_type = m_canvas_type;

    // Depth writes off so every surface along a view ray composites, not just the nearest one, and
    // back faces kept for the far wall of a hollow part. The low, near-uniform coverage the shader
    // emits saturates towards the volume color whatever the order, so the volumes are not sorted.
    glsafe(::glDepthMask(GL_FALSE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    shader->start_using();
    m_volumes.render(GLVolumeCollection::ERenderType::All, true, camera.get_view_matrix(), camera.get_projection_matrix(),
        [this, canvas_type](const GLVolume& volume) {
            if (canvas_type == ECanvasType::CanvasAssembleView)
                return !volume.is_modifier && !volume.is_wipe_tower;
            return m_render_sla_auxiliaries || volume.composite_id.volume_id >= 0;
        });
    shader->stop_using();

    glsafe(::glDisable(GL_BLEND));
    glsafe(::glDepthMask(GL_TRUE));
}

// The IDEX/IQEX ghosts are not in m_volumes, so the X-Ray pass that replaces both shaded passes
// does not reach them on its own. They go through the X-Ray shader here rather than their own,
// which is what makes a ghost read as one more see-through body.
void GLCanvas3D::_render_imex_ghosts_xray()
{
    GLShaderProgram* shader = wxGetApp().get_shader("xray");
    if (shader == nullptr)
        return;

    // The blend and depth state _render_xray_volumes() uses, plus its two-sided drawing: the
    // shader shades back faces too, so a hollow ghost shows its far wall like a real body does.
    glsafe(::glDepthMask(GL_FALSE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    glsafe(::glDisable(GL_CULL_FACE));

    shader->start_using();
    // _render_imex_ghosts() sets the per-volume matrices and the color, but the two uniforms
    // the volume collection would have set for the whole pass are this pass's to supply, and
    // the vertex shader discards everything outside z_range - an unset one hides every ghost.
    shader->set_uniform("z_range", m_volumes.get_z_range());
    shader->set_uniform("clipping_plane", m_volumes.get_clipping_plane());
    _render_imex_ghosts(/*xray_pass=*/true);
    shader->stop_using();

    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glDepthMask(GL_TRUE));
}

void GLCanvas3D::_render_wireframe_overlay()
{
    if (!wxGetApp().plater()->is_show_wireframe())
        return;
    if (m_volumes.empty())
        return;

#if SLIC3R_OPENGL_ES
    GLShaderProgram* shader = wxGetApp().get_shader("wireframe");
#else
    GLShaderProgram* shader = wxGetApp().get_shader("mm_contour");
#endif
    if (shader == nullptr)
        return;

    const Camera&      camera      = wxGetApp().plater()->get_camera();
    const Transform3d& view_matrix = camera.get_view_matrix();
    const Transform3d& proj_matrix = camera.get_projection_matrix();

    shader->start_using();
    shader->set_uniform("offset", OpenGLManager::get_gl_info().is_mesa() ? 0.0005 : 0.00001);
    shader->set_uniform("view_model_matrix", view_matrix);
    shader->set_uniform("projection_matrix", proj_matrix);

    glsafe(::glEnable(GL_DEPTH_TEST));
#if !SLIC3R_OPENGL_ES
    if (!OpenGLManager::get_gl_info().is_core_profile())
        glsafe(::glLineWidth(1.0f));
    glsafe(::glPolygonMode(GL_FRONT_AND_BACK, GL_LINE));
#endif

    m_volumes.render(GLVolumeCollection::ERenderType::All, false, view_matrix, proj_matrix, [](const GLVolume& volume) {
        return !volume.render_color.is_transparent() || (volume.visible && !volume.is_modifier && volume.color.is_transparent());
    });

#if !SLIC3R_OPENGL_ES
    glsafe(::glPolygonMode(GL_FRONT_AND_BACK, GL_FILL));
#endif
    shader->stop_using();
}

void GLCanvas3D::_track_preview_frame_time(double frame_ms)
{
    const AppConfig* cfg = wxGetApp().app_config;
    const std::optional<std::string> suggested = suggested_preview_drag_mode(cfg->get("preview_reduced_detail_mode"),
                                                                             m_gcode_viewer.shell_mode_hides_infill(),
                                                                             m_gcode_viewer.solid_mode_usable());
    if (!suggested || s_preview_slow_hints_shown.count(*suggested) > 0 || !cfg->get_bool("show_preview_slow_render_hint")) {
        m_preview_frame_monitor.reset();
        return;
    }
    if (const std::optional<double> fps = m_preview_frame_monitor.add_frame(frame_ms)) {
        s_preview_slow_hints_shown.insert(*suggested);
        const int max_shown_fps = static_cast<int>(std::ceil(PreviewFrameRateMonitor::min_fps)) - 1;
        wxGetApp().plater()->get_notification_manager()->push_preview_slow_render_notification(
            std::clamp(static_cast<int>(std::lround(*fps)), 1, max_shown_fps), *suggested);
    }
}

void GLCanvas3D::apply_preview_reduced_detail_mode(const std::string& mode)
{
    AppConfig* cfg = wxGetApp().app_config;
    cfg->set("preview_reduced_detail_mode", mode);
    cfg->save();
    m_gcode_viewer.set_reduced_detail_mode(mode);
    // slow seconds counted in the old mode say nothing about the new one, and a hint still on screen
    // would offer to replace the mode just chosen
    m_preview_frame_monitor.reset();
    wxGetApp().plater()->get_notification_manager()->close_notification_of_type(NotificationType::PreviewSlowRender);
    set_as_dirty();
    request_extra_frame();
}

// The reduced set is drawn while the camera, the navigator or either slider is dragged. A wheel
// step has no duration, so it holds the reduced set for a settle time instead, and the frame that
// restores the full toolpaths is scheduled for when that time runs out. Returns whether what the scene
// pass draws changed, since a frame that reuses the cached scene would hide the change.
bool GLCanvas3D::_update_preview_interaction()
{
    const auto now = std::chrono::steady_clock::now();
    const bool settling = now < m_preview_interaction_until;
    const bool dragging = is_user_interacting();
    m_preview_interacting = dragging || settling;
    const bool was_reduced = m_gcode_viewer.is_reduced_detail();
    m_gcode_viewer.set_interacting(dragging || settling);
    if (settling && !dragging && m_gcode_viewer.is_reduced_detail()) {
        m_preview_settle_pending = true;
        schedule_extra_frame(static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(m_preview_interaction_until - now).count()) + 1);
    }
    return m_gcode_viewer.is_reduced_detail() != was_reduced;
}

//BBS: GUI refactor: add canvas size as parameters
void GLCanvas3D::_render_gcode(int canvas_width, int canvas_height)
{
    // Realistic view: the toolpaths receive the same depth map they were rendered into by
    // _render_shadows, which is what gives them object-on-object and self shadows. Intensity 0
    // short-circuits the lookup in the shader, so this is inert whenever the map is missing.
    if (_bind_gcode_shadow_map(true))
        m_gcode_viewer.set_shadow_map(4, m_shadow_light_vp, 0.35f, 1.0f / static_cast<float>(m_shadow_map_size));
    else
        m_gcode_viewer.set_shadow_map(4, Transform3d::Identity(), 0.0f, 0.0f);

    // The lighting term leaves the print dimmer and duller than the legend colours. Saturation
    // pays back the duller half in both modes; brightness only where something takes light off
    // again - realistic view with at least one lossy pass on - else the lift would just clip.
    const AppConfig* cfg = wxGetApp().app_config;
    const bool lossy_passes = cfg != nullptr && _is_realistic_view_enabled() &&
                              (_shadow_mode() != EShadowMode::Off || cfg->get_bool(SETTING_OPENGL_PHONG_SSAO));
    m_gcode_viewer.set_tone(lossy_passes ? 1.1f : 1.0f, 1.15f);
    m_gcode_viewer.set_light_top_dir(_static_light_dir_eye().value_or(Vec3d(-0.4574957, 0.4574957, 0.7624929)));
    m_gcode_viewer.set_gloss(_is_realistic_view_enabled() && cfg != nullptr && cfg->get_bool(SETTING_OPENGL_REALISTIC_GLOSS));

    m_gcode_viewer.render_scene(canvas_width, canvas_height);
    _bind_gcode_shadow_map(false);
}

void GLCanvas3D::_render_gcode_translucent(int canvas_width, int canvas_height)
{
    _bind_gcode_shadow_map(true);
    m_gcode_viewer.render_translucent_toolpaths(canvas_width, canvas_height);
    _bind_gcode_shadow_map(false);
}

bool GLCanvas3D::_bind_gcode_shadow_map(bool bind) const
{
    if (!m_shadow_map_valid || m_shadow_map_texture_id == 0 || m_shadow_map_size == 0)
        return false;
    glsafe(::glActiveTexture(GL_TEXTURE4));
    glsafe(::glBindTexture(GL_TEXTURE_2D, bind ? m_shadow_map_texture_id : 0));
    glsafe(::glActiveTexture(GL_TEXTURE0));
    return true;
}

void GLCanvas3D::_render_gcode_overlay(int canvas_width, int canvas_height)
{
    m_gcode_viewer.render_overlay(canvas_width, canvas_height, SLIDER_RIGHT_MARGIN * GCODE_VIEWER_SLIDER_SCALE);

    send_layer_ticks_changes();

    // A slider dragged in this overlay moved after the scene was drawn; the next frame shows the move.
    if (apply_gcode_sliders())
        post_event(SimpleEvent(EVT_GLCANVAS_UPDATE));
}

bool GLCanvas3D::apply_gcode_sliders()
{
    IMSlider *layers_slider = m_gcode_viewer.get_layers_slider();
    IMSlider *moves_slider  = m_gcode_viewer.get_moves_slider();
    bool      moved         = false;

    if (layers_slider->is_dirty()) {
        set_volumes_z_range({layers_slider->GetLowerValueD(), layers_slider->GetHigherValueD()});
        if (m_gcode_viewer.has_data()) {
            m_gcode_viewer.set_layers_z_range({static_cast<unsigned int>(layers_slider->GetLowerValue()), static_cast<unsigned int>(layers_slider->GetHigherValue())});
        }
        layers_slider->set_as_dirty(false);
        moved = true;
    }

    if (moves_slider->is_dirty()) {
        moves_slider->set_as_dirty(false);
        m_gcode_viewer.update_sequential_view_current((moves_slider->GetLowerValueD() - 1.0), static_cast<unsigned int>(moves_slider->GetHigherValueD() - 1.0));
        moved = true;
    }
    return moved;
}

void GLCanvas3D::send_layer_ticks_changes()
{
    IMSlider* layers_slider = m_gcode_viewer.get_layers_slider();
    if (layers_slider->is_need_post_tick_event()) {
        wxCommandEvent evt(EVT_CUSTOMEVT_TICKSCHANGED, m_canvas->GetId());
        evt.SetInt((int)layers_slider->get_post_tick_event_type());
        wxPostEvent(m_canvas, evt);
        layers_slider->reset_post_tick_event();
    }
}

void GLCanvas3D::_render_selection()
{
    float scale_factor = 1.0;
#if ENABLE_RETINA_GL
    scale_factor = m_retina_helper->get_scale_factor();
#endif // ENABLE_RETINA_GL

    if (!m_gizmos.is_running())
        m_selection.render(scale_factor);
}

void GLCanvas3D::_render_sequential_clearance()
{
    if (m_gizmos.is_dragging())
        return;
    auto type = m_gizmos.get_current_type();
    if (type == GLGizmosManager::EType::Undefined
        || can_sequential_clearance_show_in_gizmo()) {
        m_sequential_print_clearance.render();
    }
}

void GLCanvas3D::_check_and_update_toolbar_icon_scale()
{
    // Update collapse toolbar
    GLToolbar& collapse_toolbar = this->collapse_toolbar();
    collapse_toolbar.set_enabled(collapse_side() != CollapseSide::None);

    // Don't update a toolbar scale, when we are on a Preview. Asked of this canvas, not of the
    // plater: the Design tab's canvas is on screen while the plater's current view may be Preview.
    if (m_canvas_type == CanvasPreview) {
        IMSlider   *m_layers_slider = get_gcode_viewer().get_layers_slider();
        IMSlider   *m_moves_slider  = get_gcode_viewer().get_moves_slider();
        float sc              = get_scale();
#ifdef WIN32
        int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
        sc *= (float) dpi / (float) DPI_DEFAULT;
#endif // WIN32

        m_layers_slider->set_scale(sc * GCODE_VIEWER_SLIDER_SCALE);
        m_moves_slider->set_scale(sc * GCODE_VIEWER_SLIDER_SCALE);
        m_gcode_viewer.set_scale(sc);

        auto *m_notification = wxGetApp().plater()->get_notification_manager();
        m_notification->set_scale(sc);
        return;
    }

    // The fitted size is shared by the application, but each project's canvas can have its own
    // width. Start from the size this canvas last fitted, so showing it again does not rebuild
    // its icon textures for another canvas's size and then once more for its own.
    if (m_fitted_toolbar_icon_scale && *m_fitted_toolbar_icon_scale != wxGetApp().toolbar_icon_scale())
        wxGetApp().set_auto_toolbar_icon_scale(*m_fitted_toolbar_icon_scale);

    float scale = wxGetApp().toolbar_icon_scale() * get_scale();
    Size cnv_size = get_canvas_size();

    //BBS: GUI refactor: GLToolbar
    const auto& toolbar_style = DesignSystem::live_toolbar_style().snapshot();
    const float base_size = m_canvas_type == CanvasView3D && !m_design_canvas ? toolbar_style.control_size : GLToolbar::Default_Icons_Size;
    int size_i = int(base_size * scale);
    // force even size
    if (size_i % 2 != 0)
        size_i -= 1;
    float size   = size_i;

    // Set current size for all top toolbars. It will be used for next calculations
    //BBS: GUI refactor: GLToolbar
    if (m_canvas_type == CanvasView3D && !m_design_canvas) {
        for (GLToolbar* toolbar : {&m_main_toolbar, &m_assemble_view_toolbar, &m_separator_toolbar}) {
            toolbar->set_border(toolbar_style.border * get_scale());
            toolbar->set_gap_size(toolbar_style.gap * get_scale());
            toolbar->set_separator_size(toolbar_style.gap * get_scale());
        }
    }
    m_main_toolbar.set_icons_size(size);
    m_assemble_view_toolbar.set_icons_size(size);
    m_separator_toolbar.set_icons_size(size);
    collapse_toolbar.set_icons_size(GLToolbar::Default_Icons_Size * scale / 2.0);
    m_gizmos.set_overlay_icon_size(size);

    //BBS: GUI refactor: GLToolbar
#if BBS_TOOLBAR_ON_TOP
    float collapse_toolbar_width = collapse_toolbar.is_enabled() ? collapse_toolbar.get_width() : 0;

    float top_tb_width = get_top_toolbar_width() + collapse_toolbar_width * 2;
    int   items_cnt = m_main_toolbar.get_visible_items_cnt() + m_gizmos.get_selectable_icons_cnt() + m_assemble_view_toolbar.get_visible_items_cnt() + m_separator_toolbar.get_visible_items_cnt() + collapse_toolbar.get_visible_items_cnt();
    float noitems_width = top_tb_width - size * items_cnt; // width of separators and borders in top toolbars

    // calculate scale needed for items in all top toolbars
    float new_h_scale = (cnv_size.get_width() - noitems_width) / (items_cnt * base_size);

    //for protect
    if (new_h_scale <= 0) {
        new_h_scale = 1;
    }

    //use the same value as horizon
    float new_v_scale = new_h_scale;
#else
    float top_tb_width = = collapse_toolbar.get_width();
    int   items_cnt = collapse_toolbar.get_visible_items_cnt();
    float noitems_width = top_tb_width - size * items_cnt; // width of separators and borders in top toolbars

    // calculate scale needed for items in all top toolbars
    float new_h_scale = (cnv_size.get_width() - noitems_width) / (items_cnt * base_size);

    //items_cnt = m_main_toolbar.get_visible_items_cnt() + m_gizmos.get_selectable_icons_cnt() + 3; // +3 means a place for top and view toolbars and separators in gizmos toolbar

    // calculate scale needed for items in the gizmos toolbar
    items_cnt = m_main_toolbar.get_visible_items_cnt() + m_gizmos.get_selectable_icons_cnt() + m_assemble_view_toolbar.get_visible_items_cnt();
    float new_v_scale = cnv_size.get_height() / (items_cnt * GLGizmosManager::Default_Icons_Size);
#endif

    // set minimum scale as a auto scale for the toolbars
    float new_scale = std::min(new_h_scale, new_v_scale);
    new_scale /= get_scale();
    // Only a canvas with toolbars to fit sets the shared size: a collapse button alone (the Design
    // tab's canvas) always fits at the largest.
    if (items_cnt > collapse_toolbar.get_visible_items_cnt()) {
        if (fabs(new_scale - scale) > 0.05) // scale is changed by 5% and more
            wxGetApp().set_auto_toolbar_icon_scale(new_scale);
        m_fitted_toolbar_icon_scale = wxGetApp().toolbar_icon_scale();
    }
}

static void queue_stage_action(wxGLCanvas* canvas, std::function<void(Plater&)> action)
{
    if (!canvas || wxGetApp().is_closing()) return;
    wxWeakRef<wxGLCanvas> weak(canvas);
    canvas->CallAfter([weak, action = std::move(action)] {
        if (!weak || wxGetApp().is_closing()) return;
        auto* plater = wxGetApp().plater();
        if (plater && plater->get_view3D_canvas3D()->get_wxglcanvas() == weak.get()) action(*plater);
    });
}

const GLCanvas3D::StageControl* GLCanvas3D::_workspace_stage_control_at(const Vec2d& screen)
{
    if (m_canvas_type != CanvasView3D || m_design_canvas || !m_show_bed || _hides_inactive_plates() ||
        screen.y() < m_main_toolbar.get_height() || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return nullptr;
    const auto& plates = wxGetApp().plater()->get_partplate_list();
    if (!plates.independent_setups() || plates.stages().empty() || m_gizmos.is_dragging() || m_mouse.dragging ||
        m_rectangle_selection.is_dragging() || m_layers_editing.state == LayersEditing::Editing) return nullptr;
    if (m_main_toolbar.contains_point(screen, *this) || collapse_toolbar().contains_point(screen, *this) ||
        m_assemble_view_toolbar.contains_point(screen, *this)) return nullptr;
    // The label stays on the plane, but UI drawn over it retains input priority.
    if (GImGui)
        for (const auto* window : GImGui->Windows)
            if ((window->Active || window->WasActive) && !window->Hidden && !(window->Flags & ImGuiWindowFlags_NoMouseInputs) &&
                window->OuterRectClipped.Contains(ImVec2(float(screen.x()), float(screen.y())))) return nullptr;
    const auto* gizmo = m_gizmos.get_current();
    if (gizmo && gizmo->get_hover_id() >= 0) return nullptr;
    const auto& camera = wxGetApp().plater()->get_camera();
    const auto& viewport = camera.get_viewport();
    if (!camera.is_looking_downward()) return nullptr;
    const double navigator = m_canvas_toolbar_pos[0];
    if (navigator > 0. && screen.x() < navigator && screen.y() > viewport[3] - navigator) return nullptr;
    const Linef3 ray = mouse_ray(Point(coord_t(screen.x()), coord_t(screen.y())));
    if (std::abs(ray.vector().z()) < 1e-9) return nullptr;
    const double distance = (WorkspaceStyle::chrome_z - ray.a.z()) / ray.vector().z();
    if (distance < 0. || distance > 1.) return nullptr;
    const Vec3d point = ray.a + distance * ray.vector();
    if (!point.allFinite()) return nullptr;
    const StageControl* candidate = nullptr;
    for (auto control = m_stage_controls.rbegin(); control != m_stage_controls.rend() && !candidate; ++control)
        if (control->bounds.contains(point.head<2>())) candidate = &*control;
    if (!candidate) {
        // Padding is used only when no exact control hit exists.
        const Matrix4d projection = camera.get_projection_matrix().matrix() * camera.get_view_matrix().matrix();
        double nearest_distance = m_canvas->FromDIP(18) * get_scale();
        for (const auto& control : m_stage_controls) {
            const Vec2d center = control.kind == StageControl::Title
                ? Vec2d(control.bounds.min.x() + 16., control.bounds.center().y()) : control.bounds.center();
            const Vec4d clip = projection * Vec4d(center.x(), center.y(), WorkspaceStyle::chrome_z, 1.);
            if (!clip.allFinite() || clip.w() <= 0.) continue;
            const Vec3d ndc = clip.head<3>() / clip.w();
            if (ndc.z() < -1. || ndc.z() > 1.) continue;
            const Vec2d projected((ndc.x() + 1.) * .5 * viewport[2], (1. - ndc.y()) * .5 * viewport[3]);
            const double distance = (screen - projected).norm();
            if (distance <= nearest_distance) {
                candidate = &control;
                nearest_distance = distance;
            }
        }
    }
    // A control, or its screen-size padding, must not cover a visible plate grip, pencil or bed.
    // Use the press position, since hover picking may still describe the previous frame. Pick
    // only near a control: most pointer motion over the workspace has no candidate at all.
    if (candidate && m_picking_enabled) {
        const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
        if (m_scene_raycaster.hit(screen, camera, &clipping_plane).is_valid()) return nullptr;
    }
    return candidate;
}

// The ImGui half of the overlay, drawn by ImGui at the end of the frame.
void GLCanvas3D::_render_overlays()
{
    _check_and_update_toolbar_icon_scale();

    _render_assemble_control();
    _render_assemble_info();

    //BBS: GUI refactor: GLToolbar
    _render_imgui_select_plate_toolbar();
    _render_plate_switcher();
    _render_return_toolbar();
    // BBS
    //_render_view_toolbar();
    _render_paint_toolbar();

    // The options window of a pressed toolbar item (arrange). Placed here too: the GL half places it later in the frame.
    _place_main_toolbar();
    m_main_toolbar.render_item_windows(*this);
    if (const std::string picked = m_main_toolbar.take_picked_group_item(); !picked.empty())
        // After this frame: the item's action may render the canvas.
        m_canvas->CallAfter([this, picked]() { force_main_toolbar_left_action(get_main_toolbar_item_id(picked)); });

    m_gizmos.render_overlay_input_window();

    if (m_layers_editing.last_object_id >= 0 && m_layers_editing.object_max_z() > 0.0f)
        m_layers_editing.render_variable_layer_height_dialog(*this);

	auto curr_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    auto curr_print_seq = curr_plate->get_real_print_seq();
    const Print* print = fff_print();
    bool sequential_print = (curr_print_seq == PrintSequence::ByObject) || print->config().print_order == PrintOrder::AsObjectList;
    std::vector<const ModelInstance*> sorted_instances;
    if (sequential_print) {
        if (print) {
            for (const PrintObject *print_object : print->objects())
            {
                for (const PrintInstance &instance : print_object->instances())
                {
                    sorted_instances.emplace_back(instance.model_instance);
                }
            }
        }
        /*for (ModelObject* model_object : m_model->objects)
            for (ModelInstance* model_instance : model_object->instances) {
                sorted_instances.emplace_back(model_instance);
            }*/
    }
    m_labels.render(sorted_instances);
    m_center_of_mass.render_details(*this);

    _render_3d_navigator();

    _render_canvas_toolbar();

    // Recorded by the scene pass, which a reused frame skips.
    wxGetApp().plater()->get_partplate_list().render_hover_tooltip();
}

// The GL half of the overlay.
void GLCanvas3D::_render_overlay_toolbars()
{
    glsafe(::glDisable(GL_DEPTH_TEST));

    _render_main_toolbar();
    _render_separator_toolbar_right();
    _render_separator_toolbar_left();
    _render_collapse_toolbar();
    _render_assemble_view_toolbar();
    //BBS: GUI refactor: GLToolbar
    //move gizmos behind of main
    _render_gizmos_overlay();

    if (m_layers_editing.last_object_id >= 0 && m_layers_editing.object_max_z() > 0.0f)
        m_layers_editing.render_overlay(*this);
}

size_t GLCanvas3D::_overlay_signature(const ImDrawData* draw_data) const
{
    // The recorded ImGui geometry plus the state of the toolbars and the gizmo bar, which draw
    // outside ImGui.
    size_t hash = ImGuiWrapper::draw_data_signature(draw_data);
    for (size_t state_hash : { m_main_toolbar.get_state_hash(), m_separator_toolbar.get_state_hash(),
                               m_assemble_view_toolbar.get_state_hash(),
                               collapse_toolbar().get_state_hash(),
                               m_gizmos.get_overlay_state_hash() })
        boost::hash_combine(hash, state_hash);
    const auto& style = DesignSystem::live_toolbar_style();
    if (m_canvas_type == CanvasView3D && !m_design_canvas && style.enabled())
        boost::hash_combine(hash, style.revision());
    return hash;
}

void GLCanvas3D::_render_style_editor()
{
    bool show_style_editor = true;
    ImGui::Begin("ImGui Style Editor", &show_style_editor);
    // You can pass in a reference ImGuiStyle structure to compare to, revert to and save to
    // (without a reference style pointer, we will use one compared locally as a reference)

    ImGui::PushItemWidth(ImGui::GetWindowWidth() * 0.50f);
    ImGui::ShowFontSelector("Fonts##Selector");
    ImGui::Separator();

    if (ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_None))
    {
        if (ImGui::BeginTabItem("Colors"))
        {
            static int output_dest = 0;
            static bool output_only_modified = false;
            if (ImGui::Button("Export"))
            {
                if (output_dest == 0)
                    ImGui::LogToClipboard();
                else
                    ImGui::LogToTTY();

                ImGui::LogText("RenderColors:" IM_NEWLINE);
                for (int i = 0; i < RenderCol_Count; i++)
                {
                    const ImVec4& col = RenderColor::colors[i];
                    const char* name = GetRenderColName(i);
                    if (!output_only_modified || memcmp(&col, &RenderColor::colors[i], sizeof(ImVec4)) != 0)
                        ImGui::LogText("RenderColor::colors[%s]%*s= ImVec4(%.2ff, %.2ff, %.2ff, %.2ff);" IM_NEWLINE,
                            name, 23 - (int)strlen(name), "", col.x, col.y, col.z, col.w);
                }
                ImGui::LogFinish();
            }
            ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::Combo("##output_type", &output_dest, "To Clipboard\0To TTY\0");
            ImGui::SameLine(); ImGui::Checkbox("Only Modified Colors", &output_only_modified);

            static ImGuiTextFilter filter;
            filter.Draw("Filter colors", ImGui::GetFontSize() * 16);

            static ImGuiColorEditFlags alpha_flags = 0;
            if (ImGui::RadioButton("Opaque", alpha_flags == ImGuiColorEditFlags_None)) { alpha_flags = ImGuiColorEditFlags_None; } ImGui::SameLine();
            if (ImGui::RadioButton("Alpha", alpha_flags == ImGuiColorEditFlags_AlphaPreview)) { alpha_flags = ImGuiColorEditFlags_AlphaPreview; } ImGui::SameLine();
            if (ImGui::RadioButton("Both", alpha_flags == ImGuiColorEditFlags_AlphaPreviewHalf)) { alpha_flags = ImGuiColorEditFlags_AlphaPreviewHalf; } ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered())
            {
                ImGui::BeginTooltip();
                ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
                ImGui::TextUnformatted("In the color list:\n"
                "Left-click on color square to open color picker,\n"
                    "Right-click to open edit options menu.");
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
            ImGui::BeginChild("##colors", ImVec2(0, 0), true, ImGuiWindowFlags_AlwaysVerticalScrollbar | ImGuiWindowFlags_AlwaysHorizontalScrollbar | ImGuiWindowFlags_NavFlattened);
            ImGui::PushItemWidth(-160);
            for (int i = 0; i < RenderCol_Count; i++)
            {
                const char* name = GetRenderColName(i);
                if (!filter.PassFilter(name))
                    continue;
                ImGui::PushID(i);
                ImGui::ColorEdit4("##color", (float*)&RenderColor::colors[i], ImGuiColorEditFlags_AlphaBar | alpha_flags);
                // Tips: in a real user application, you may want to merge and use an icon font into the main font,
                // so instead of "Save"/"Revert" you'd use icons!
                // Read the FAQ and docs/FONTS.md about using icon fonts. It's really easy and super convenient!
                ImGui::SameLine(0.0f, 3.0f);
                if (ImGui::Button("Set")) {
                    GLVolume::update_render_colors();
                    PartPlate::update_render_colors();
                    GLGizmoBase::update_render_colors();
                    GLCanvas3D::update_render_colors();
                    Bed3D::update_render_colors();
                }
                ImGui::SameLine(0.0f, 3.0f);
                ImGui::TextUnformatted(name);
                ImGui::PopID();
            }
            ImGui::PopItemWidth();
            ImGui::EndChild();

            ImGui::EndTabItem();
        }

        ImGui::EndTabBar();
    }

    ImGui::PopItemWidth();
    ImGui::End();
}

void GLCanvas3D::_render_volumes_for_picking(const Camera& camera) const
{
    GLShaderProgram* shader = wxGetApp().get_shader("flat_clip");
    if (shader == nullptr)
        return;

    // do not cull backfaces to show broken geometry, if any
    glsafe(::glDisable(GL_CULL_FACE));

    const Transform3d& view_matrix = camera.get_view_matrix();
    for (size_t type = 0; type < 2; ++ type) {
        GLVolumeWithIdAndZList to_render = volumes_to_render(m_volumes.volumes, (type == 0) ? GLVolumeCollection::ERenderType::Opaque : GLVolumeCollection::ERenderType::Transparent, view_matrix);
        for (const GLVolumeWithIdAndZ& volume : to_render)
	        if (!volume.first->disabled && (volume.first->composite_id.volume_id >= 0 || m_render_sla_auxiliaries)) {
		        // Object picking mode. Render the object with a color encoding the object index.
                // we reserve color = (0,0,0) for occluders (as the printbed)
                // so we shift volumes' id by 1 to get the proper color
                //BBS: remove the bed picking logic
                const unsigned int id = volume.second.first;
                //const unsigned int id = 1 + volume.second.first;
                volume.first->model.set_color(picking_decode(id));
                shader->start_using();
                shader->set_uniform("view_model_matrix", view_matrix * volume.first->world_matrix());
                shader->set_uniform("projection_matrix", camera.get_projection_matrix());
                shader->set_uniform("volume_world_matrix", volume.first->world_matrix());
                shader->set_uniform("z_range", m_volumes.get_z_range());
                shader->set_uniform("clipping_plane", m_volumes.get_clipping_plane());
                volume.first->picking = true;
                volume.first->render();
                volume.first->picking = false;
                shader->stop_using();
	        }
	}

    glsafe(::glEnable(GL_CULL_FACE));
}

void GLCanvas3D::_render_current_gizmo() const
{
    //BBS update inv_zoom
    GLGizmoBase::INV_ZOOM = (float)wxGetApp().plater()->get_camera().get_inv_zoom();
    m_gizmos.render_current_gizmo();
}

//BBS: GUI refactor: GLToolbar adjust
//move the size calc to GLCanvas
void GLCanvas3D::_render_gizmos_overlay()
{
/*#if ENABLE_RETINA_GL
//     m_gizmos.set_overlay_scale(m_retina_helper->get_scale_factor());
    const float scale = m_retina_helper->get_scale_factor()*wxGetApp().toolbar_icon_scale();
    m_gizmos.set_overlay_scale(scale); //! #ys_FIXME_experiment
#else
//     m_gizmos.set_overlay_scale(m_canvas->GetContentScaleFactor());
//     m_gizmos.set_overlay_scale(wxGetApp().em_unit()*0.1f);
    const float size = int(GLGizmosManager::Default_Icons_Size * wxGetApp().toolbar_icon_scale());
    m_gizmos.set_overlay_icon_size(size); //! #ys_FIXME_experiment
#endif */ /* __WXMSW__ */
    m_gizmos.render_overlay();

    if (m_gizmo_highlighter.m_render_arrow)
    {
        m_gizmos.render_arrow(*this, m_gizmo_highlighter.m_gizmo_type);
    }
}

float GLCanvas3D::get_top_toolbar_width() const
{
    return m_main_toolbar.get_width() + get_separator_toolbar_width(true) + m_gizmos.get_scaled_total_width() + get_separator_toolbar_width(false) +
           m_assemble_view_toolbar.get_width();
}

float GLCanvas3D::get_separator_toolbar_width(bool left) const
{
    const bool shown = left ? m_main_toolbar.get_width() > 0.0f : m_gizmos.get_scaled_total_width() > 0.0f;
    return shown ? 0.5f * m_separator_toolbar.get_width() : 0.0f;
}

float GLCanvas3D::get_top_toolbar_height() const
{
    return std::max({ m_main_toolbar.get_height(), m_gizmos.get_scaled_total_height(), m_assemble_view_toolbar.get_height() });
}

int GLCanvas3D::get_main_toolbar_offset() const
{
    const float cnv_width              = get_canvas_size().get_width();
    const float collapse_toolbar_width = get_collapse_toolbar_width() * 2;
    const float toolbar_total_width    = get_top_toolbar_width() + collapse_toolbar_width;

    if (cnv_width < toolbar_total_width) {
        return is_collapse_toolbar_on_left() ? collapse_toolbar_width : 0;
    } else {
        const float offset = (cnv_width - toolbar_total_width) / 2;
        return is_collapse_toolbar_on_left() ? offset + collapse_toolbar_width : offset;
    }
}

void GLCanvas3D::_place_main_toolbar()
{
    const Size cnv_size = get_canvas_size();
    m_main_toolbar.set_position(0.5f * static_cast<float>(cnv_size.get_height()) - DesignSystem::toolbar_top_inset(*this),
                                -0.5f * cnv_size.get_width() + get_main_toolbar_offset());
}

//BBS: GUI refactor: GLToolbar adjust
//when rendering, {0, 0} is at the center, left-up is -0.5, 0.5, right-up is 0.5, -0.5
void GLCanvas3D::_render_main_toolbar()
{
    // With every item hidden there is nothing to draw, not even the background's corners.
    if (!m_main_toolbar.is_enabled() || m_main_toolbar.get_width() == 0.0f)
        return;

    _place_main_toolbar();
    if (m_canvas_type == CanvasView3D && !m_design_canvas)
        m_main_toolbar.render_surface(*this, get_top_toolbar_width());
    m_main_toolbar.render(*this);
    if (m_toolbar_highlighter.m_render_arrow)
        m_main_toolbar.render_arrow(*this, m_toolbar_highlighter.m_toolbar_item);
}

// The scrollbar of the plate toolbars of Preview and Prepare, in units of the toolbar scale.
static constexpr float PLATE_TOOLBAR_SCROLLBAR = 14.f;

// Pushes 4 colors and 1 style var.
static void push_plate_toolbar_scrollbar_style(bool is_dark, float scrollbar_size)
{
    const ImVec4 grab(0.77f, 0.77f, 0.77f, is_dark ? .6f : 1.f);
    // A background with opacity over the window's would make a second color.
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, grab);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, grab);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, grab);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, scrollbar_size);
}

// The border of a hovered plate in the plate toolbars, when it is not the current one.
static ImVec4 plate_toolbar_hover_color(bool is_dark)
{
    return ImVec4(0.67f, 0.67f, 0.67f, is_dark ? .6f : 1.f);
}

// Not IsWindowHovered(), which is false while a button is held down and would drop the bar.
static bool plate_toolbar_keeps_scrollbar(bool shown, float scrollbar_size)
{
    const ImVec2 pos = ImGui::GetWindowPos();
    return ImGui::IsMouseHoveringRect(pos, pos + ImGui::GetWindowSize() + ImVec2(shown ? scrollbar_size : 0.f, 0.f), !shown) ||
           (ImGui::GetIO().MouseDown[0] && GImGui->ActiveId != 0 && GImGui->ActiveIdWindow == ImGui::GetCurrentWindow());
}

//BBS: GUI refactor: GLToolbar adjust
//when rendering, {0, 0} is at the center, {-0.5, 0.5} at the left-up
void GLCanvas3D::_render_preview_navigation()
{
    auto& plates = wxGetApp().plater()->get_partplate_list();
    if (m_preview_plate_index != plates.get_curr_plate_index()) {
        m_preview_scope_selected = false;
        m_preview_plate_index = plates.get_curr_plate_index();
    }
    if (!m_preview_stage_id.empty() && std::none_of(plates.stages().begin(), plates.stages().end(),
            [this](const WorkspaceStage& stage) { return stage.id == m_preview_stage_id; }))
        m_preview_scope_selected = false;
    const float scale = get_scale();
    const auto size = get_canvas_size();
    const auto layout = preview_layout(float(size.get_width()), float(size.get_height()), scale, true,
        m_gcode_viewer.get_gcode_height(size.get_height()));
    const auto color = [this](DesignSystem::ColorRole role) {
        return ImGuiWrapper::to_ImVec4(WorkspaceStyle::color(role, m_is_dark));
    };
    auto& imgui = *wxGetApp().imgui();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, color(DesignSystem::ColorRole::Surface));
    ImGui::PushStyleColor(ImGuiCol_Text, color(DesignSystem::ColorRole::Ink));
    ImGui::PushStyleColor(ImGuiCol_Header, color(DesignSystem::ColorRole::AccentSoft));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, color(DesignSystem::ColorRole::SurfaceHover));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, color(DesignSystem::ColorRole::SurfaceHover));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, color(DesignSystem::ColorRole::Surface));
    ImGui::PushStyleColor(ImGuiCol_Border, color(DesignSystem::ColorRole::Line));
    ImGui::PushStyleColor(ImGuiCol_Separator, color(DesignSystem::ColorRole::Line));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, color(DesignSystem::ColorRole::Surface));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, color(DesignSystem::ColorRole::InkMuted));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, color(DesignSystem::ColorRole::Ink));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, color(DesignSystem::ColorRole::Ink));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.f, 16.f) * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.f, 3.f) * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 8.f * scale);
    ImGui::SetNextWindowPos({0.f, 0.f}, ImGuiCond_Always);
    ImGui::SetNextWindowSize({layout.navigation_width, float(size.get_height())}, ImGuiCond_Always);
    imgui.begin(std::string("Preview plates"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollWithMouse);
    const auto navigation_button = [&](const std::string& label, bool settings, bool expanded) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, DesignSystem::radius_md * scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(36.f, 8.f) * scale);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.f, .5f));
        ImGui::PushStyleColor(ImGuiCol_Button, color(expanded ? DesignSystem::ColorRole::AccentSoft : DesignSystem::ColorRole::SurfaceRaised));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, color(DesignSystem::ColorRole::SurfaceHover));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, color(DesignSystem::ColorRole::AccentSoft));
        ImGui::PushStyleColor(ImGuiCol_Border, color(DesignSystem::ColorRole::LineControl));
        ImGui::PushStyleColor(ImGuiCol_Text, color(expanded ? DesignSystem::ColorRole::AccentInk : DesignSystem::ColorRole::Ink));
        const bool clicked = ImGui::Button(label.c_str(), {-1.f, DesignSystem::control_lg * scale});
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 lo = ImGui::GetItemRectMin();
        const ImVec2 hi = ImGui::GetItemRectMax();
        const ImVec2 icon(lo.x + 18.f * scale, (lo.y + hi.y) * .5f);
        const ImU32 ink = ImGui::GetColorU32(color(expanded ? DesignSystem::ColorRole::AccentInk : DesignSystem::ColorRole::InkMuted));
        const float stroke = 1.5f * scale;
        if (settings) {
            for (int i = 0; i < 3; ++i) {
                const float y = icon.y + (i - 1) * 5.f * scale;
                const float x = icon.x + (i == 1 ? 3.f : -3.f) * scale;
                draw->AddLine({icon.x - 7.f * scale, y}, {icon.x + 7.f * scale, y}, ink, stroke);
                draw->AddCircleFilled({x, y}, 2.2f * scale, ink, 12);
            }
            const ImVec2 tip(hi.x - 15.f * scale, icon.y);
            const float direction = expanded ? -1.f : 1.f;
            draw->AddLine(tip + ImVec2(-direction * 2.f, -4.f) * scale,
                tip + ImVec2(direction * 2.f, 0.f) * scale, ink, stroke);
            draw->AddLine(tip + ImVec2(direction * 2.f, 0.f) * scale,
                tip + ImVec2(-direction * 2.f, 4.f) * scale, ink, stroke);
        } else {
            draw->AddLine(icon + ImVec2(-6.f, 0.f) * scale, icon + ImVec2(6.f, 0.f) * scale, ink, stroke);
            draw->AddLine(icon + ImVec2(-6.f, 0.f) * scale, icon + ImVec2(-1.f, -5.f) * scale, ink, stroke);
            draw->AddLine(icon + ImVec2(-6.f, 0.f) * scale, icon + ImVec2(-1.f, 5.f) * scale, ink, stroke);
        }
        ImGui::PopStyleColor(5);
        ImGui::PopStyleVar(4);
        return clicked;
    };
    const bool settings_available = wxGetApp().plater()->is_sidebar_enabled();
    if (settings_available) {
        const bool collapsed = wxGetApp().plater()->is_sidebar_collapsed();
        if (navigation_button(_u8L("Print settings"), true, !collapsed)) {
            wxWeakRef<wxGLCanvas> weak(m_canvas);
            m_canvas->CallAfter([weak, collapsed] {
                if (!weak || wxGetApp().is_closing()) return;
                auto* plater = wxGetApp().plater();
                if (plater && plater->is_preview_shown())
                    plater->collapse_sidebar(!collapsed);
            });
        }
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }
    imgui.bold_text(_u8L("Plates"));
    ImGui::Spacing();
    if (ImGui::Selectable(_u8L("All plates").c_str(), m_preview_scope_selected && m_preview_stage_id.empty(), 0, {0.f, 28.f * scale})) {
        m_preview_scope_selected = true;
        m_preview_stage_id.clear();
        set_as_dirty(); request_extra_frame();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    // Only the list scrolls; the title and project overview stay within reach.
    ImGui::BeginChild("##plate_list", ImVec2(0.f, -50.f * scale), false);
    const auto row_text = [&](const std::string& text, const ImVec2& pos, float right, DesignSystem::ColorRole role) {
        if (right <= pos.x) return;
        ImGui::PushStyleColor(ImGuiCol_Text, color(role));
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), pos,
            ImVec2(right, pos.y + ImGui::GetTextLineHeight()), right, right, text.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
    };
    const auto draw_plate = [&](int index) {
        auto* plate = plates.get_plate(index);
        const auto* result = plate->get_slice_result();
        const bool fresh = plate->is_slice_result_valid() && !plate->is_apply_result_invalid() && result && !result->moves.empty();
        static const std::string no_printer;
        const auto& setup = plate->print_setup();
        const std::string unassigned = plates.independent_setups() && setup.destination.empty() ? _u8L("No printer assigned") : std::string{};
        const std::string* printer_source = !unassigned.empty() ? &unassigned : &setup.destination_name;
        if (printer_source->empty()) {
            const auto& config = plates.independent_setups() ? plate->print_setup().config : wxGetApp().preset_bundle->printers.get_edited_preset().config;
            const auto* model = config.option<ConfigOptionString>("printer_model");
            printer_source = model ? &model->value : &no_printer;
        }
        const std::string& printer = *printer_source;
        // Rows are drawn every frame; format their text only when it changes.
        if (index >= int(m_preview_plate_rows.size())) m_preview_plate_rows.resize(index + 1);
        auto& row = m_preview_plate_rows[index];
        const bool empty = plate->empty();
        const float time = fresh && !empty ? result->print_statistics.modes[0].time : 0.f;
        std::string plate_name = plate->get_plate_name();
        if (!row.valid || row.plate_name != plate_name || row.empty != empty || row.fresh != fresh || row.time != time) {
            row = {true, std::move(plate_name), empty, fresh, time};
            row.name = std::to_string(index + 1) + " · " + (row.plate_name.empty() ? _u8L("Untitled") : row.plate_name);
            row.status = empty ? _u8L("Empty plate") : fresh ? _u8L("Sliced") : _u8L("Needs slicing");
            if (fresh && !empty) {
                PreviewEstimate estimate;
                estimate.add_time(time);
                if (estimate.seconds)
                    row.status += " · " + short_time(get_time_dhms(*estimate.seconds));
            }
        }
        const std::string& name = row.name;
        const std::string& status = row.status;
        ImGui::PushID(index);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const ImVec2 row_size(ImGui::GetContentRegionAvail().x, 68.f * scale);
        const bool selected = !m_preview_scope_selected && index == plates.get_curr_plate_index();
        const bool hovered = ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(pos, pos + row_size);
        auto* draw = ImGui::GetWindowDrawList();
        if (selected || hovered)
            draw->AddRectFilled(pos, pos + row_size, ImGui::GetColorU32(color(selected
                ? DesignSystem::ColorRole::AccentSoft : DesignSystem::ColorRole::SurfaceHover)), 5.f * scale);
        ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.f, 0.f, 0.f, 0.f));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.f, 0.f, 0.f, 0.f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.f, 0.f, 0.f, 0.f));
        const bool clicked = ImGui::Selectable("##plate", selected, 0, row_size);
        ImGui::PopStyleColor(3);
        if (clicked && (!m_process || !m_process->running())) {
            m_preview_scope_selected = false;
            m_render_preview = true;
            if (plate->empty()) {
                // Selecting an empty plate must not manufacture a slice result.
                wxWeakRef<wxGLCanvas> weak(m_canvas);
                m_canvas->CallAfter([weak, index] {
                    if (!weak || wxGetApp().is_closing()) return;
                    auto* plater = wxGetApp().plater();
                    if (plater && index < plater->get_partplate_list().get_plate_count()) {
                        plater->select_plate(index);
                        plater->reset_gcode_toolpaths();
                        plater->reload_print();
                    }
                });
            } else {
                auto* event = new wxCommandEvent(EVT_GLTOOLBAR_SELECT_SLICED_PLATE);
                event->SetInt(index);
                event->SetExtraLong(1); // keep the camera when switching plates
                wxQueueEvent(wxGetApp().plater(), event);
            }
            set_as_dirty(); request_extra_frame();
        }
        if (index < int(m_sel_plate_toolbar.m_items.size())) {
            const auto* item = m_sel_plate_toolbar.m_items[index];
            if (item->texture_id) draw->AddImage(item->texture_id, pos + ImVec2(5.f, 14.f) * scale,
                pos + ImVec2(41.f, 50.f) * scale, {0.f, 1.f}, {1.f, 0.f});
        }
        const float text_left = pos.x + 48.f * scale;
        const float right = pos.x + row_size.x - 20.f * scale;
        row_text(name, {text_left, pos.y + 8.f * scale}, right,
            selected ? DesignSystem::ColorRole::AccentInk : DesignSystem::ColorRole::Ink);
        ImGui::SetWindowFontScale(0.85f);
        row_text(printer, {text_left, pos.y + 29.f * scale}, right, DesignSystem::ColorRole::InkMuted);
        row_text(status, {text_left, pos.y + 46.f * scale}, right,
            fresh || plate->empty() ? DesignSystem::ColorRole::InkMuted : DesignSystem::ColorRole::Warning);
        ImGui::SetWindowFontScale(1.f);
        const ImVec2 status_pos(pos.x + row_size.x - 12.f * scale, pos.y + 25.f * scale);
        if (plate->empty())
            draw->AddLine(status_pos - ImVec2(3.f, 0.f) * scale, status_pos + ImVec2(3.f, 0.f) * scale,
                ImGui::GetColorU32(color(DesignSystem::ColorRole::InkMuted)), 1.5f * scale);
        else if (fresh)
            ImGui::RenderCheckMark(draw, status_pos - ImVec2(4.f, 4.f) * scale,
                ImGui::GetColorU32(color(DesignSystem::ColorRole::Success)), 8.f * scale);
        else
            draw->AddCircle(status_pos, 3.f * scale,
                ImGui::GetColorU32(color(DesignSystem::ColorRole::Warning)), 12, 1.5f * scale);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\n%s\n%s", name.c_str(), printer.c_str(), status.c_str());
        ImGui::PopID();
    };
    const auto group = [&](const std::string& id, const std::string& title, int count, bool selectable) {
        ImGui::PushID(id.c_str());
        ImGui::Spacing();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.f, 7.f) * scale);
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float right = pos.x + ImGui::GetContentRegionAvail().x - 5.f * scale;
        const bool selected = selectable && m_preview_scope_selected && m_preview_stage_id == id;
        ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_NoTreePushOnOpen |
            ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding;
        if (selectable) flags |= ImGuiTreeNodeFlags_OpenOnArrow;
        if (selected) flags |= ImGuiTreeNodeFlags_Selected;
        const bool open = ImGui::TreeNodeEx("##group", flags);
        if (selectable && ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
            m_preview_scope_selected = true;
            m_preview_stage_id = id;
            set_as_dirty(); request_extra_frame();
        }
        const std::string count_text = std::to_string(count);
        const float count_width = ImGui::CalcTextSize(count_text.c_str()).x;
        row_text(title, pos + ImVec2(23.f, 7.f) * scale, right - count_width - 10.f * scale,
            selected ? DesignSystem::ColorRole::AccentInk : DesignSystem::ColorRole::InkMuted);
        row_text(count_text, {right - count_width, pos.y + 7.f * scale}, right, DesignSystem::ColorRole::InkMuted);
        ImGui::PopStyleVar();
        ImGui::PopID();
        return open;
    };
    for (const auto& stage : plates.stages()) {
        const int count = int(std::count_if(plates.get_plate_list().begin(), plates.get_plate_list().end(),
            [&](const PartPlate* plate) { return plate->stage_id() == stage.id; }));
        if (!group(stage.id, stage.name, count, true)) continue;
        const ImVec2 guide = ImGui::GetCursorScreenPos() + ImVec2(5.f * scale, 0.f);
        ImGui::Indent(12.f * scale);
        for (int i = 0; i < plates.get_plate_count(); ++i)
            if (plates.get_plate(i)->stage_id() == stage.id) draw_plate(i);
        ImGui::Unindent(12.f * scale);
        ImGui::GetWindowDrawList()->AddLine(guide, {guide.x, ImGui::GetCursorScreenPos().y - 3.f * scale},
            ImGui::GetColorU32(color(DesignSystem::ColorRole::Line)), scale);
        if (count == 0) ImGui::TextColored(color(DesignSystem::ColorRole::InkMuted), "%s", _u8L("No plates in this stage").c_str());
    }
    const int ungrouped = int(std::count_if(plates.get_plate_list().begin(), plates.get_plate_list().end(),
        [](const PartPlate* plate) { return plate->stage_id().empty(); }));
    if (ungrouped && group("##outside", _u8L("Outside stages"), ungrouped, false))
        for (int i = 0; i < plates.get_plate_count(); ++i)
            if (plates.get_plate(i)->stage_id().empty()) draw_plate(i);
    ImGui::EndChild();
    ImGui::Separator();
    ImGui::Spacing();
    if (navigation_button(_u8L("Edit in Prepare"), false, false)) {
        wxWeakRef<wxGLCanvas> weak(m_canvas);
        m_canvas->CallAfter([weak] {
            if (!weak || wxGetApp().is_closing()) return;
            wxGetApp().mainframe->select_tab(TAB_ID_PREPARE);
        });
    }
    imgui.end();
    m_sel_plate_toolbar.m_all_plates_stats_item->selected = false;
    m_render_preview = !m_preview_scope_selected;
    if (!m_preview_scope_selected && !m_gcode_viewer.has_data()) {
        ImGui::SetNextWindowPos({layout.center_right, 0.f}, ImGuiCond_Always);
        ImGui::SetNextWindowSize({layout.inspector_width, float(size.get_height())}, ImGuiCond_Always);
        imgui.begin(std::string("Slice estimate###PreviewEmpty"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        auto* plate = plates.get_curr_plate();
        imgui.bold_text(format(_u8L("Plate %1%"), plates.get_curr_plate_index() + 1));
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        const bool slicing = m_process && m_process->running();
        imgui.bold_text(plate->empty() ? _u8L("Empty plate") : slicing ? _u8L("Slicing") : _u8L("Needs slicing"));
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetWindowContentRegionMax().x);
        imgui.text(plate->empty() ? _u8L("Add a model in Prepare to slice this plate.") :
            slicing ? _u8L("Your preview will appear when slicing finishes.") :
            _u8L("Slice this plate to see its preview and estimate."));
        ImGui::PopTextWrapPos();
        imgui.end();
    }
    if (m_preview_scope_selected) {
        std::string title = _u8L("All plates");
        for (const auto& stage : plates.stages()) if (stage.id == m_preview_stage_id) title = stage.name;
        const float width = layout.inspector_width;
        const float overview_width = layout.center_width();
        if (overview_width > 120.f * scale) {
            ImGui::PushStyleColor(ImGuiCol_WindowBg, color(DesignSystem::ColorRole::Viewport));
            ImGui::SetNextWindowPos({layout.center_left, 0.f}, ImGuiCond_Always);
            ImGui::SetNextWindowSize({overview_width, std::max(80.f * scale, float(size.get_height()))}, ImGuiCond_Always);
            imgui.begin(std::string("Stage plates###PreviewStageOverview"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
            ImGui::SetWindowFontScale(1.3f);
            imgui.bold_text(title);
            ImGui::SetWindowFontScale(1.f);
            ImGui::Spacing();
            ImGui::PushTextWrapPos(ImGui::GetWindowContentRegionMax().x);
            imgui.text(_u8L("Choose a plate to inspect its slice."));
            ImGui::PopTextWrapPos();
            ImGui::Spacing();
            bool empty = true;
            for (int i = 0; i < plates.get_plate_count(); ++i) {
                if (!m_preview_stage_id.empty() && plates.get_plate(i)->stage_id() != m_preview_stage_id) continue;
                draw_plate(i);
                empty = false;
            }
            if (empty) imgui.text(_u8L("No plates in this stage"));
            imgui.end();
            ImGui::PopStyleColor();
        }
        ImGui::SetNextWindowPos({layout.center_right, 0.f}, ImGuiCond_Always);
        ImGui::SetNextWindowSize({width, float(size.get_height())}, ImGuiCond_Always);
        imgui.begin(std::string("Stage estimate###PreviewScope"), ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove);
        imgui.bold_text(title);
        size_t count = 0, sliced = 0;
        PreviewEstimate estimate;
        for (int i = 0; i < plates.get_plate_count(); ++i) {
            auto* plate = plates.get_plate(i);
            if (!m_preview_stage_id.empty() && plate->stage_id() != m_preview_stage_id) continue;
            ++count;
            const auto* result = plate->get_slice_result();
            if (plate->empty() || !plate->is_slice_result_valid() || plate->is_apply_result_invalid() || !result || result->moves.empty()) continue;
            ++sliced;
            estimate.add_time(result->print_statistics.modes[0].time);
            for (const auto& [slot, volume] : result->print_statistics.total_volumes_per_extruder) {
                const double density = slot < result->filament_densities.size() ? result->filament_densities[slot] : 0.0;
                const std::optional<double> price = slot < result->filament_costs.size()
                    ? std::optional<double>(result->filament_costs[slot]) : std::nullopt;
                estimate.add_filament(volume, density, price);
            }
        }
        auto& summary = m_preview_scope_summary;
        if (!summary.valid || summary.count != count || summary.sliced != sliced) {
            summary.progress = format(_u8L("%1% of %2% plates sliced"), sliced, count);
            summary.count = count;
            summary.sliced = sliced;
        }
        if (!summary.valid || summary.seconds != estimate.seconds) {
            summary.time = estimate.seconds ? short_time(get_time_dhms(*estimate.seconds)) : _u8L("Unavailable");
            summary.seconds = estimate.seconds;
        }
        summary.valid = true;
        ImGui::Spacing();
        imgui.text(summary.progress);
        if (sliced) {
            ImGui::Spacing();
            ImGui::SetWindowFontScale(1.4f);
            imgui.text(summary.time);
            ImGui::SetWindowFontScale(1.f);
            ImGui::TextColored(color(DesignSystem::ColorRole::InkMuted), "%s", _u8L("Sum of plate times").c_str());
            ImGui::Spacing();
            imgui.text(_u8L("Filament")); ImGui::SameLine(160.f * scale);
            if (estimate.grams) {
                const bool imperial = wxGetApp().app_config->get_bool("use_inches");
                ImGui::Text(imperial ? "%.2f oz" : "%.2f g", imperial ? *estimate.grams / GizmoObjectManipulation::oz_to_g : *estimate.grams);
            } else imgui.text(_u8L("Unavailable"));
            imgui.text(_u8L("Estimated cost")); ImGui::SameLine(160.f * scale);
            if (estimate.cost) ImGui::Text("%.2f", *estimate.cost); else imgui.text(_u8L("Unavailable"));
        }
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - 32.f * scale);
        imgui.text(_u8L("Select a plate to inspect its slice and G-code."));
        imgui.text(_u8L("Plate times are added together. They do not predict when separate printers will finish."));
        if (sliced < count) imgui.text(_u8L("Unsliced plates are excluded from the estimate."));
        ImGui::PopTextWrapPos();
        imgui.end();
    }
    m_render_preview = !m_preview_scope_selected;
    ImGui::PopStyleVar(5);
    ImGui::PopStyleColor(12);
}

void GLCanvas3D::_render_imgui_select_plate_toolbar()
{
    if (!m_sel_plate_toolbar.is_enabled()) {
        if (!m_render_preview)
            m_render_preview = true;
        return;
    }

    _update_imgui_select_plate_toolbar();

    if (m_canvas_type == CanvasPreview) {
        _render_preview_navigation();
        return;
    }

    IMToolbarItem* all_plates_stats_item = m_sel_plate_toolbar.m_all_plates_stats_item;

    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    size_t         sliced_plates_cnt = 0; // ORCA make it accesable for other conditions

    for (int i = 0; i < plate_list.get_plate_count(); i++) {
        if (i < m_sel_plate_toolbar.m_items.size()) {
            if (i == plate_list.get_curr_plate_index() && !all_plates_stats_item->selected)
                m_sel_plate_toolbar.m_items[i]->selected = true;
            else
                m_sel_plate_toolbar.m_items[i]->selected = false;

            m_sel_plate_toolbar.m_items[i]->percent = plate_list.get_plate(i)->get_slicing_percent();

            bool can_slice = plate_list.get_plate(i)->can_slice();
            bool is_empty  = plate_list.get_plate(i)->empty();

            if (plate_list.get_plate(i)->is_slice_result_valid()) {
                if ((!is_empty && can_slice) && plate_list.get_plate(i)->is_slice_result_ready_for_print())
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICED;
                else
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
            }
            else {
                // A plate using a mixed filament whose components are broken cannot be sliced,
                // so surface that on the plate toolbar the same way an unsliceable plate is.
                if ((!is_empty && !can_slice) || (plate_list.get_plate(i)->has_printable_instances() && !plate_list.get_plate(i)->can_slice())
                    || wxGetApp().plater()->sidebar().has_broken_mixed_filament(plate_list.get_plate(i)))
                    m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
                else {
                    if (plate_list.get_plate(i)->get_slicing_percent() < 0.0f)
                        m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::UNSLICED;
                    else
                        m_sel_plate_toolbar.m_items[i]->slice_state = IMToolbarItem::SliceState::SLICING;
                }
            }
        }
    }
    if (m_sel_plate_toolbar.show_stats_item) {
        all_plates_stats_item->percent = 0.0f;

        for (auto plate : plate_list.get_nonempty_plate_list()) {
            if (plate->is_slice_result_valid() && plate->is_slice_result_ready_for_print())
                sliced_plates_cnt++;
        }
        all_plates_stats_item->percent = (float)(sliced_plates_cnt) / (float)(plate_list.get_nonempty_plate_list().size()) * 100.0f;

        if (all_plates_stats_item->percent == 0.0f)
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::UNSLICED;
        else if (sliced_plates_cnt == plate_list.get_nonempty_plate_list().size())
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICED;
        else if (all_plates_stats_item->percent < 100.0f)
            all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICING;

        for (auto toolbar_item : m_sel_plate_toolbar.m_items) {
            if(toolbar_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
                all_plates_stats_item->slice_state = IMToolbarItem::SliceState::SLICE_FAILED;
                all_plates_stats_item->selected = false;
                break;
            }
        }

        // Changing parameters does not invalid all plates, need extra logic to validate
        bool gcode_result_valid = true;
        for (auto gcode_result : plate_list.get_nonempty_plates_slice_results()) {
            if (gcode_result->moves.size() == 0) {
                gcode_result_valid = false;
            }
        }
        if (all_plates_stats_item->selected && all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICED && gcode_result_valid) {
            m_gcode_viewer.render_all_plates_stats(plate_list.get_nonempty_plates_slice_results());
            m_render_preview = false;
        }
        else{
            m_gcode_viewer.render_all_plates_stats(plate_list.get_nonempty_plates_slice_results(), false);
            m_render_preview = true;
        }
    }else
        m_render_preview = true;

    // places the toolbar on the top_left corner of the 3d scene
    float f_scale = get_scale();
    #ifdef WIN32
        const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
        f_scale *= (float) dpi / (float) DPI_DEFAULT;
    #endif // WIN32
    Size cnv_size = get_canvas_size();
    auto canvas_w = float(cnv_size.get_width());
    auto canvas_h = float(cnv_size.get_height());

    m_sel_plate_toolbar.set_icon_size(100.0f * f_scale, 100.0f * f_scale);

    float button_width = m_sel_plate_toolbar.icon_width;
    float button_height = m_sel_plate_toolbar.icon_height;

    float frame_padding = 1.0f * f_scale;
    float margin_size = 4.0f * f_scale;
    float button_margin = frame_padding;

    const float y_offset = is_collapse_toolbar_on_left() ? (get_collapse_toolbar_height() + 5) : 0;
    // Make sure the window does not overlap the 3d navigator
    auto window_height_max = canvas_h - y_offset;
    if (wxGetApp().show_3d_navigator()) {
        window_height_max -= (128 * f_scale + 5);
    }
    else { // ORCA spacing for canvas menu
        window_height_max -= (96 * f_scale + 5);
    }

    // ORCA simplify and correct window size and margin calculations and get values from style
    ImGuiWrapper& imgui = *wxGetApp().imgui();

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 8.0f) * f_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,   ImVec2(4.0f, 4.0f) * f_scale);

    int item_count           = m_sel_plate_toolbar.m_items.size() + (m_sel_plate_toolbar.show_stats_item ? 1 : 0);
    float window_height_calc = std::max(0, item_count - 1) * ImGui::GetStyle().ItemSpacing.y + ImGui::GetStyle().WindowPadding.y * 2.0f;
    if (m_sel_plate_toolbar.show_stats_item)
        window_height_calc += button_height + (margin_size + button_margin) * 2.0f;
    for (int i = 0; i < int(m_sel_plate_toolbar.m_items.size()); ++i)
        window_height_calc += (plate_list.get_plate(i)->empty() ? 44.0f * f_scale : button_height) + (margin_size + button_margin) * 2.0f;
    const bool stage_tools = m_canvas_type == CanvasView3D && !m_design_canvas;
    if (stage_tools) window_height_calc += 36.f * f_scale;
    bool  show_scroll        = m_sel_plate_toolbar.is_display_scrollbar && (window_height_calc > window_height_max);
    float scrollbar_size     = PLATE_TOOLBAR_SCROLLBAR * f_scale;
    float window_height      = std::min(window_height_calc, window_height_max);
    float window_width       = button_width + (margin_size + button_margin + ImGui::GetStyle().WindowPadding.x) * 2 + (show_scroll ? scrollbar_size : 0);

    const auto theme = [this](DesignSystem::ColorRole role) {
        return ImGuiWrapper::to_ImVec4(WorkspaceStyle::color(role, m_is_dark));
    };
    const ImVec4 window_bg = theme(DesignSystem::ColorRole::Surface);
    const ImVec4 button_active = theme(DesignSystem::ColorRole::Accent);
    const ImVec4 button_hover = theme(DesignSystem::ColorRole::SurfaceHover);
    const ImVec4 orca_active = theme(DesignSystem::ColorRole::Accent);
    const ImVec4 orca_hover = theme(DesignSystem::ColorRole::PrimaryHover);
    const ImVec4 scroll_col = theme(DesignSystem::ColorRole::InkMuted);
    ImVec4 plate_overlay = theme(DesignSystem::ColorRole::SurfaceHover);
    plate_overlay.w = 0.18f;
    const ImU32 plate_bg = ImGui::GetColorU32(plate_overlay);
    plate_overlay = theme(DesignSystem::ColorRole::Surface);
    plate_overlay.w = 0.72f;
    const ImU32 plate_dim = ImGui::GetColorU32(plate_overlay);
    const float button_radius = 6.0f * f_scale;
    ImGui::PushStyleColor(ImGuiCol_Text, theme(DesignSystem::ColorRole::Ink));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, window_bg);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_active);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hover);
    push_plate_toolbar_scrollbar_style(m_is_dark, scrollbar_size);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, show_scroll ? (6.f * f_scale) : (button_radius + margin_size + frame_padding + ImGui::GetStyle().WindowPadding.x));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, button_radius + margin_size);

    imgui.set_next_window_pos(canvas_w * 0 + 5.0f * f_scale, canvas_h * 0 + y_offset, ImGuiCond_Always, 0, 0); // ORCA Add slight gap on left edge so toolbar looks like floating and it creates separation with sidebar
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);

    if (show_scroll)
        imgui.begin(_L("Select Plate"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
    else
        imgui.begin(_L("Select Plate"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);
    ImGui::SetWindowFontScale(1.2f);

    if (stage_tools) {
        ImGui::SetWindowFontScale(0.9f);
        if (ImGui::Button(_u8L("New stage").c_str(), ImVec2(button_width + 2.f * margin_size, 30.f * f_scale)))
            queue_stage_action(m_canvas, [](Plater& plater) { plater.create_workspace_stage(); });
        ImGui::SetWindowFontScale(1.2f);
    }

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f * f_scale);

    ImVec2 size = ImVec2(button_width, button_height); // Size of the image we want to make visible
    ImVec4 bg_col = ImVec4(128.0f, 128.0f, 128.0f, 0.0f);
    ImVec4 tint_col = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);               // No tint
    ImVec2 margin = ImVec2(margin_size, margin_size);

    if(m_sel_plate_toolbar.show_stats_item)
    {
        // draw image
        ImVec2 button_start_pos = ImGui::GetCursorScreenPos();

        auto stats_hover_rect = button_start_pos + ImGui::GetWindowPos() - ImGui::GetCurrentWindow()->Scroll;
        bool is_stats_hovered = ImGui::IsMouseHoveringRect(stats_hover_rect, stats_hover_rect + size);

        if (all_plates_stats_item->selected) {
            auto border_color = is_stats_hovered ? orca_hover : orca_active;
            ImGui::PushStyleColor(ImGuiCol_Button       , border_color);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, border_color);
            ImGui::PushStyleColor(ImGuiCol_ButtonActive , border_color);
        }
        else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(128.0f, 128.0f, 128.0f, 0.0f));
            if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_Button));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGui::GetStyleColorVec4(ImGuiCol_Button));
            }
            else {
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, button_hover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, button_hover);
            }
        }

        ImVec4 text_clr = m_is_dark ? ImVec4(.9f, .9f, .9f, 1) : ImVec4(.3f, .3f, .3f, 1);;
        ImTextureID btn_texture_id;
        if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::UNSLICED || all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICING){
            btn_texture_id = (ImTextureID)(intptr_t)(m_process->running() ? all_plates_stats_item->image_slicing.get_id() : all_plates_stats_item->image_idle.get_id());
        } else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
            btn_texture_id = (ImTextureID)(intptr_t)(all_plates_stats_item->image_failed.get_id());
        } else {
            btn_texture_id = (ImTextureID)(intptr_t)(all_plates_stats_item->image_stats.get_id());
        }

        if (ImGui::ImageButton2(btn_texture_id, size, {0,0}, {1,1}, frame_padding, bg_col, tint_col, margin)) {
            if (all_plates_stats_item->slice_state != IMToolbarItem::SliceState::SLICE_FAILED) {
                if (m_process && !m_process->running()) {
                    for (int i = 0; i < m_sel_plate_toolbar.m_items.size(); i++) {
                        m_sel_plate_toolbar.m_items[i]->selected = false;
                    }
                    all_plates_stats_item->selected = true;
                    wxGetApp().plater()->update(true, true);
                    wxCommandEvent evt = wxCommandEvent(EVT_GLTOOLBAR_SLICE_ALL);
                    wxPostEvent(wxGetApp().plater(), evt);
                }
            }
        }

        ImGui::PopStyleColor(3);

        ImVec2 start_pos = ImVec2(button_start_pos.x + frame_padding + margin.x, button_start_pos.y + frame_padding + margin.y);

        // ORCA add more useful information about slicing process and use progress bar on stats button
        std::string text_top;
        std::string text_bottom;
        ImVec2 bar_size         = ImVec2(size.x - margin.x * 2, 5.0f * f_scale);
        ImVec2 bar_bg_bgn       = start_pos + ImVec2(margin.x, size.y - bar_size.y - margin.y);
        ImVec2 bar_bg_end       = bar_bg_bgn + bar_size;
        int    total_plates_cnt = plate_list.get_nonempty_plate_list().size();
        ImGui::GetWindowDrawList()->AddRectFilled(start_pos, start_pos + size, plate_bg, button_radius); // Button background

        if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::UNSLICED || all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICING) {
            float bar_current_perc_pos  = 0;
            float bar_total_perc_pos    = all_plates_stats_item->percent * (bar_size.x / 100.0f);
            int   current_slicing_plate = 0;
            if (m_process->running()) {
                for (int i = 0; i < total_plates_cnt; i++) {
                    if (m_sel_plate_toolbar.m_items[i]->slice_state == IMToolbarItem::SliceState::SLICING) {
                        current_slicing_plate = i;
                        bar_current_perc_pos  = m_sel_plate_toolbar.m_items[i]->percent * (bar_size.x / total_plates_cnt / 100.0f);
                    }
                }
                text_top = _u8L("Slicing") + ": " + std::to_string(current_slicing_plate + 1);
            } else {
                text_top = _u8L("Slice all");
            }
            text_bottom = std::to_string(sliced_plates_cnt) + " / " + std::to_string(total_plates_cnt);
            ImVec2 bar_fg_end = ImVec2(bar_bg_bgn.x + bar_total_perc_pos + bar_current_perc_pos, bar_bg_end.y);
            ImGui::GetWindowDrawList()->AddRectFilled(bar_bg_bgn, bar_bg_end, IM_COL32(128, 128, 128, 255), bar_size.y); // BAR BACKGROUND
            ImGui::GetWindowDrawList()->AddRectFilled(bar_bg_bgn, bar_fg_end, ImGui::GetColorU32(orca_active),   bar_size.y); // BAR PROGRESS
        }
        else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED) {
            text_top    = _u8L("Failed");
            text_bottom = std::to_string(sliced_plates_cnt) + " / " + std::to_string(total_plates_cnt);
            ImGui::GetWindowDrawList()->AddRectFilled(bar_bg_bgn, bar_bg_end, IM_COL32(225, 74, 74, 255),   bar_size.y);
        }
        else if (all_plates_stats_item->slice_state == IMToolbarItem::SliceState::SLICED) {
            text_top    = _u8L("All Plates");
            text_bottom = _u8L("Stats");
        }

        // draw text
        GImGui->FontSize = 15.0f * f_scale;
        ImGui::PushStyleColor(ImGuiCol_Text, text_clr);
        ImVec2 text_size = ImGui::CalcTextSize(text_top.c_str());
        ImVec2 text_start_pos = ImVec2(start_pos.x + (button_width - text_size.x) / 2, start_pos.y + 3.0f * button_height / 5.0f);
        ImGui::RenderText(text_start_pos, text_top.c_str());
        text_size = ImGui::CalcTextSize(text_bottom.c_str());
        text_start_pos = ImVec2(start_pos.x + (button_width - text_size.x) / 2, text_start_pos.y + ImGui::GetTextLineHeight());
        ImGui::RenderText(text_start_pos, text_bottom.c_str());
        ImGui::PopStyleColor();
        ImGui::SetWindowFontScale(1.2f);
    }

    for (int i = 0; i < m_sel_plate_toolbar.m_items.size(); i++) {
        IMToolbarItem* item = m_sel_plate_toolbar.m_items[i];

        auto current_plate = plate_list.get_plate(i);
        bool can_slice     = current_plate->can_slice();
        bool is_empty      = current_plate->empty();
        const ImVec2 size(button_width, is_empty ? 44.0f * f_scale : button_height);

        // draw image
        ImVec2 button_start_pos = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        ImVec2 uv0 = ImVec2(0.0f, 1.0f);    // UV coordinates for lower-left
        ImVec2 uv1 = ImVec2(1.0f, 0.0f);    // UV coordinates in our texture

        auto button_pos = ImGui::GetCursorPos();
        ImGui::SetCursorPos(button_pos + margin);

        ImGui::Image(item->texture_id, size, uv0, uv1, tint_col);

        ImGui::SetCursorPos(button_pos);

        // invisible button
        auto button_size = size + margin + margin + ImVec2(2 * frame_padding, 2 * frame_padding);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f * f_scale);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(.0f, .0f, .0f, .0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(.0f, .0f, .0f, .0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(.0f, .0f, .0f, .0f));
        // Translate window pos to abs pos, also account for the window scrolling
        auto hover_rect = button_pos + ImGui::GetWindowPos() - ImGui::GetCurrentWindow()->Scroll;
        bool is_plate_hovered = ImGui::IsMouseHoveringRect(hover_rect, hover_rect + button_size);

        if (item->selected)
            ImGui::PushStyleColor(ImGuiCol_Border, is_plate_hovered ? orca_hover : orca_active);
        else
            ImGui::PushStyleColor(ImGuiCol_Border, is_plate_hovered ? button_hover : ImVec4(.0f, .0f, .0f, .0f));

        if(ImGui::Button("##invisible_button", button_size)){
            // ORCA switch back to prepare tab when clicked failed plates
            if (!is_empty && item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED){
                if (m_canvas != nullptr && !wxGetApp().is_closing()) {
                    m_canvas->CallAfter([this, i]() {
                        auto& app = wxGetApp();
                        if (!app.is_closing()){
                            auto* plater = app.plater();
                            if (plater){
                                plater->select_view_3D("3D"); // ensure its in 3D view
                                plater->select_plate(i);
                                zoom_to_bed();
                                auto* view3d_canvas = plater->get_view3D_canvas3D();
                                if(view3d_canvas){
                                    view3d_canvas->get_gizmos_manager().reset_all_states(); // close all gizmos
                                    view3d_canvas->reload_scene(true);
                                }
                                app.mainframe->select_tab(TAB_ID_PREPARE);
                            }
                        }
                    });
                }
            }
            else if (m_process && !m_process->running()) {
                all_plates_stats_item->selected = false;
                bool was_active = item->selected;
                item->selected = true;
                // begin to slicing plate
                if (item->slice_state != IMToolbarItem::SliceState::SLICED)
                    wxGetApp().plater()->update(true, true);
                wxCommandEvent* evt = new wxCommandEvent(EVT_GLTOOLBAR_SELECT_SLICED_PLATE);
                // ORCA dont reset viewing angle if item was active and non sliced to allow making comparisons on parameter changes
                if(!was_active || (was_active && item->slice_state == IMToolbarItem::SliceState::SLICED)) 
                    evt->SetExtraLong(1); // 1 = skip zooming plate
                evt->SetInt(i);
                wxQueueEvent(wxGetApp().plater(), evt);
            }
        }
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar();

        ImVec2 start_pos = ImVec2(button_start_pos.x + frame_padding + margin.x, button_start_pos.y + frame_padding + margin.y);
        ImVec2 end_pos   = ImVec2(start_pos.x + size.x, start_pos.y + size.y);
        // ORCA show additional information depends on state
        auto draw_info_btn = [end_pos, f_scale, margin](std::string str, ImVec4 bg_color, ImVec4 fg_color){
            GImGui->FontSize = 15.0f * f_scale;
            ImVec2 txt_slice_sz  = ImGui::CalcTextSize(str.c_str());
            ImVec2 btn_pad       = ImVec2(8.f, 1.f) * f_scale;
            ImVec2 txt_slice_pos = end_pos - txt_slice_sz - margin - btn_pad;
            ImVec2 txt_slice_end = end_pos - margin - btn_pad;
            ImGui::GetWindowDrawList()->AddRectFilled(txt_slice_pos - btn_pad, txt_slice_end + btn_pad, ImGui::GetColorU32(bg_color), (txt_slice_sz.y + btn_pad.y) * .5f);
            ImGui::PushStyleColor(ImGuiCol_Text, fg_color);
            ImGui::RenderText(txt_slice_pos, str.c_str());
            ImGui::PopStyleColor(1);
            ImGui::SetWindowFontScale(1.2f);
        };

        if (is_empty){
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos,
                ImGui::GetColorU32(theme(DesignSystem::ColorRole::SurfaceHover)), button_radius);
            const std::string empty_text = _u8L("Empty plate");
            ImGui::SetWindowFontScale(0.85f);
            const float text_width = ImGui::CalcTextSize(empty_text.c_str()).x;
            if (text_width > size.x - 12.0f * f_scale)
                ImGui::SetWindowFontScale(0.85f * (size.x - 12.0f * f_scale) / text_width);
            const ImVec2 text_size = ImGui::CalcTextSize(empty_text.c_str());
            ImGui::GetWindowDrawList()->AddText(start_pos + ImVec2(6.0f * f_scale, size.y - text_size.y - 4.0f * f_scale),
                ImGui::GetColorU32(theme(DesignSystem::ColorRole::InkMuted)), empty_text.c_str());
            ImGui::SetWindowFontScale(1.2f);
        } else if (can_slice && item->slice_state == IMToolbarItem::SliceState::UNSLICED) {
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, plate_dim, button_radius);
            // ORCA add slice button to guide user
            bool is_processing = m_process && m_process->running() ;
            draw_info_btn(_u8L("Slice"),
                is_processing ? window_bg : (is_plate_hovered ? orca_hover : orca_active),
                m_is_dark ? ImVec4(.9f, .9f, .9f, 1) : (is_processing ? ImVec4(.3f, .3f, .3f, 1) : ImVec4(1, 1, 1, 1))
            );
        } else if (item->slice_state == IMToolbarItem::SliceState::SLICING) {
            // ORCA use bottom to top for shade animation that matches with printing / slicing orientation
            ImVec2 rect_size = ImVec2(button_width, button_height * item->percent / 100.0f);
            ImVec2 rect_start_pos = ImVec2(start_pos.x, start_pos.y);
            ImVec2 rect_end_pos = ImVec2(start_pos.x + button_width, start_pos.y + button_height - rect_size.y);
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, plate_bg, button_radius);
            ImGui::GetWindowDrawList()->AddRectFilled(rect_start_pos, rect_end_pos, plate_dim, button_radius);
            // ORCA show percentage as text
            draw_info_btn(std::to_string(int(item->percent)) + "%", 
                window_bg,
                m_is_dark ? ImVec4(.9f, .9f, .9f, 1) : ImVec4(.3f, .3f, .3f, 1)
            );
        } else if (!is_empty && (!can_slice || item->slice_state == IMToolbarItem::SliceState::SLICE_FAILED)) {
            // Draw exclamation mark that matches with icon
            ImVec2 center  = ImVec2(start_pos.x + button_width/2, start_pos.y + button_height/2 - ImGui::GetTextLineHeight() * .5f);
            auto draw_list =ImGui::GetWindowDrawList();
            auto clr = m_is_dark ? IM_COL32(60, 44, 48, 255) : IM_COL32(202, 186, 186, 255);
            draw_list->AddRectFilled(start_pos, end_pos, IM_COL32(64, 1, 1, 64), button_radius);
            draw_list->AddCircleFilled(center, 14.f * f_scale,IM_COL32(225, 74, 74, 255));
            draw_list->AddRectFilled(center - ImVec2(2.f, 10.f) * f_scale, center + ImVec2(2.f, 4.f) * f_scale, clr, 2.f * f_scale);
            draw_list->AddCircleFilled(center + ImVec2(0, 8.f * f_scale),2.f * f_scale, clr);
            draw_info_btn(_u8L("Review"),
                ImGui::ColorConvertU32ToFloat4(is_plate_hovered ? IM_COL32(239, 88, 88, 255) : IM_COL32(225, 74, 74, 255)),
                m_is_dark ? ImVec4(.9f, .9f, .9f, 1) : ImVec4(1, 1, 1, 1)
            );
        } else if (item->slice_state == IMToolbarItem::SliceState::SLICED) {
            ImGui::GetWindowDrawList()->AddRectFilled(start_pos, end_pos, plate_bg, button_radius);
        }

        // draw text
        GImGui->FontSize = 18.0f * f_scale; // ORCA fix font scaling
        ImVec2 text_start_pos = ImVec2(start_pos.x + 4.0f * f_scale, start_pos.y + 2.0f * f_scale); // ORCA move close to corner to prevent overlapping with preview
        ImGui::RenderText(text_start_pos, std::to_string(i + 1).c_str());
        ImGui::SetWindowFontScale(1.2f); // ORCA fix font scaling

        ImGui::PopID();
    }
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor(8);
    ImGui::PopStyleVar(7);

    m_sel_plate_toolbar.is_display_scrollbar = plate_toolbar_keeps_scrollbar(show_scroll, scrollbar_size);

    imgui.end();
}

void GLCanvas3D::_render_plate_switcher()
{
    Plater*        plater      = wxGetApp().plater();
    PartPlateList& plate_list  = plater->get_partplate_list();
    const int      plate_count = plate_list.get_plate_count();
    if (!_hides_inactive_plates() || plate_count < 2 || m_gizmos.get_current_type() != GLGizmosManager::Undefined)
        return;

    // The thumbnails are the ones of the Preview plate toolbar.
    const unsigned version = plater->plate_toolbar_image_version();
    if (m_plate_switcher_version != version || m_plate_switcher_items.size() != size_t(plate_count)) {
        // Only the current plate is edited here; the others are redrawn when their thumbnails go invalid.
        for (int i = 0; i < plate_count && !plater->is_gcode_3mf(); ++i)
            plater->update_plate_thumbnails(i, i == plate_list.get_curr_plate_index());
        m_plate_switcher_items.clear();
        for (int i = 0; i < plate_count; ++i) {
            m_plate_switcher_items.push_back(std::make_unique<IMToolbarItem>());
            m_plate_switcher_items.back()->set_thumbnail(plate_list.get_plate(i)->thumbnail_data);
        }
        m_plate_switcher_version = version;
    }

    float sc = get_scale();
#ifdef WIN32
    sc *= (float) get_dpi_for_window(wxGetApp().GetTopWindow()) / (float) DPI_DEFAULT;
#endif // WIN32

    ImGuiWrapper& imgui     = *wxGetApp().imgui();
    const ImVec2  btn_size  = ImVec2(72.f, 72.f) * sc;
    const ImVec2  padding   = ImVec2(8.f, 8.f) * sc;
    const float   spacing   = 8.f * sc;
    const float   rounding  = 4.f * sc;
    const float   scrollbar = PLATE_TOOLBAR_SCROLLBAR * sc;
    const float   top       = std::max(m_main_toolbar.get_height(), m_gizmos.get_scaled_total_height()) + CANVAS_TOOLBAR_MARGIN * sc;
    const float   content_h = plate_count * (btn_size.y + spacing) - spacing + 2.f * padding.y;
    const float   max_h     = std::max(btn_size.y + 2.f * padding.y, float(get_canvas_size().get_height()) - top - (canvas_corner_height() + CANVAS_TOOLBAR_MARGIN) * sc);
    // As in the Preview plate toolbar, the scrollbar shows only while the mouse is over the column.
    const bool    scroll    = m_plate_switcher_scrollbar && content_h > max_h;

    const ImVec4 text_color  = m_is_dark ? ImVec4(.9f, .9f, .9f, 1.f) : ImVec4(.3f, .3f, .3f, 1.f);
    const ImVec4 empty_color = ImVec4(text_color.x, text_color.y, text_color.z, .45f);
    const ImVec4 hover       = plate_toolbar_hover_color(m_is_dark);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, spacing));
    // Concentric with the thumbnails; tighter around the scrollbar, as in the Preview plate toolbar.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, scroll ? 6.f * sc : rounding + padding.x);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, m_is_dark ? ImVec4(.13f, .13f, .15f, .5f) : ImVec4(1.f, 1.f, 1.f, .7f));
    push_plate_toolbar_scrollbar_style(m_is_dark, scrollbar);

    imgui.set_next_window_pos(CANVAS_TOOLBAR_MARGIN * sc, top, ImGuiCond_Always, 0.f, 0.f);
    imgui.set_next_window_size(btn_size.x + 2.f * padding.x + (scroll ? scrollbar : 0.f), std::min(content_h, max_h), ImGuiCond_Always);
    imgui.begin(std::string("##PlateSwitcher"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar |
                                                ImGuiWindowFlags_NoCollapse | (scroll ? 0 : ImGuiWindowFlags_NoScrollbar));

    const int curr_plate = plate_list.get_curr_plate_index();
    ImDrawList*  draw_list = ImGui::GetWindowDrawList();
    const ImU32  plate_bg  = m_is_dark ? IM_COL32(255, 255, 255, 10) : IM_COL32(0, 0, 0, 10);
    const ImU32  plate_dim = m_is_dark ? IM_COL32(30, 30, 30, 100) : IM_COL32(0, 0, 0, 50);
    for (int i = 0; i < plate_count; ++i) {
        PartPlate* plate   = plate_list.get_plate(i);
        const bool current = i == curr_plate;
        const ImVec2 pos   = ImGui::GetCursorScreenPos();
        ImGui::PushID(i);
        const bool clicked = ImGui::InvisibleButton("##plate", btn_size);
        ImGui::PopID();
        const bool hovered = ImGui::IsItemHovered();

        draw_list->AddRectFilled(pos, pos + btn_size, plate_bg, rounding);
        if (ImTextureID texture = m_plate_switcher_items[i]->texture_id)
            draw_list->AddImageRounded(texture, pos, pos + btn_size, ImVec2(0.f, 1.f), ImVec2(1.f, 0.f), IM_COL32_WHITE, rounding);
        if (plate->empty())
            draw_list->AddRectFilled(pos, pos + btn_size, plate_dim, rounding);
        if (current || hovered) {
            const float border = 2.f * sc;
            draw_list->AddRect(pos - ImVec2(border, border) * .5f, pos + btn_size + ImVec2(border, border) * .5f,
                               ImGui::GetColorU32(current ? (hovered ? ImGuiWrapper::COL_ORCA_HOVER : ImGuiWrapper::COL_ORCA) : hover),
                               rounding + border * .5f, 0, border);
        }
        draw_list->AddText(pos + ImVec2(4.f, 2.f) * sc, ImGui::GetColorU32(plate->empty() ? empty_color : text_color), std::to_string(i + 1).c_str());

        if (clicked && !current)
            plater->CallAfter([i]() {
                wxGetApp().plater()->select_plate(i);
                wxGetApp().plater()->deselect_all();
            });
        if (hovered) {
            const std::string name = plate->get_plate_name();
            imgui.tooltip(_u8L("Plate") + " " + std::to_string(i + 1) + (name.empty() ? "" : " (" + name + ")"), ImGui::GetFontSize() * 20.f);
        }
    }

    m_plate_switcher_scrollbar = plate_toolbar_keeps_scrollbar(scroll, scrollbar);
    imgui.end();
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(5);
}

//BBS: GUI refactor: GLToolbar adjust
//when rendering, {0, 0} is at the center, {-0.5, 0.5} at the left-up
void GLCanvas3D::_render_assemble_view_toolbar() const
{
    if (!m_assemble_view_toolbar.is_enabled())
        return;

    const Size cnv_size = get_canvas_size();
    const float top = 0.5f * (float)cnv_size.get_height() - DesignSystem::toolbar_top_inset(*this);
    const float main_toolbar_left = -0.5f * cnv_size.get_width() + get_main_toolbar_offset();
    const float left = main_toolbar_left + get_top_toolbar_width() - m_assemble_view_toolbar.get_width();

    m_assemble_view_toolbar.set_position(top, left);
    m_assemble_view_toolbar.render(*this);
}

void GLCanvas3D::_render_return_toolbar() const
{
    if (!m_return_toolbar.is_enabled())
        return;

    float font_size = ImGui::GetFontSize();
    ImVec2 real_size = ImVec2(font_size * 4, font_size * 1.7);
    ImVec2 button_icon_size = ImVec2(font_size * .55, font_size * 1.1); // ORCA

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    Size cnv_size = get_canvas_size();
    auto canvas_w = float(cnv_size.get_width());
    auto canvas_h = float(cnv_size.get_height());
    float window_width = real_size.x + button_icon_size.x + imgui.scaled(2.0f);
    float window_height = button_icon_size.y + imgui.scaled(2.0f);
    float window_pos_x = get_assemble_view_toolbar_margin() + (is_collapse_toolbar_on_left() ? get_collapse_toolbar_width() : 0.f); // ORCA place return button closer to corner
    float window_pos_y = 0.0f; // ORCA

    imgui.set_next_window_pos(window_pos_x, window_pos_y, ImGuiCond_Always, 0, 0);
#ifdef __WINDOWS__
    imgui.set_next_window_size(window_width, window_height, ImGuiCond_Always);
#endif

    ImVec4 fg_color = m_is_dark ? ImVec4(1.f, 1.f, 1.f, 0.88f) : ImVec4(50 / 255.f, 58 / 255.f, 61 / 255.f, 1.f);
    ImVec4 bg_color = m_is_dark ? ImGuiWrapper::COL_TOOLBAR_BG_DARK : ImGuiWrapper::COL_TOOLBAR_BG;
    ImVec4 bg_color_hover = bg_color +  (m_is_dark ? ImVec4(.03f, .03f, .03f, 0) : ImVec4(-.02f, -.02f, -.02f, 0));

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 18.0f);
    ImGui::PushStyleColor(ImGuiCol_Button,        bg_color); // ORCA Toolbar color
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, bg_color_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  bg_color);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, fg_color);

    imgui.begin(_L("Assembly Return"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse);

    float button_width = 20;
    float button_height = 20;
    ImVec2 size = ImVec2(button_width, button_height); // Size of the image we want to make visible
    ImVec2 uv0 = ImVec2(0.0f, 0.0f);
    ImVec2 uv1 = ImVec2(1.0f, 1.0f);

    ImVec4 bg_col = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    ImVec4 tint_col = fg_color; // icon color
    ImVec2 margin = ImVec2(10.0f, 0.0f);

    if (ImGui::ImageTextButton(real_size,_utf8(L("Return")).c_str(), m_return_toolbar.get_return_texture_id(), button_icon_size, uv0, uv1, -1, bg_col, tint_col, margin)) {
        const_cast<GLGizmosManager*>(&m_gizmos)->reset_all_states();
        if (m_canvas != nullptr && !wxGetApp().is_closing()) {
            m_canvas->CallAfter([]() {
                auto& app = wxGetApp();
                if (app.is_closing())
                    return;

                auto* plater = app.plater();
                if (plater == nullptr)
                    return;

                plater->select_view_3D("3D");

                auto* view3d_canvas = plater->get_view3D_canvas3D();
                if (view3d_canvas == nullptr)
                    return;

                view3d_canvas->get_gizmos_manager().reset_all_states();
                view3d_canvas->reload_scene(true);
            });
        }
    }
    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar(1);

    m_return_toolbar_right = ImGui::GetWindowWidth() + window_pos_x;
    imgui.end();
}

void GLCanvas3D::_render_canvas_toolbar() 
{
    ImGuiWrapper &imgui    = *wxGetApp().imgui();
    float         sc       = get_scale();

    #ifdef WIN32
        const int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
        sc *= (float) dpi / (float) DPI_DEFAULT;
    #endif // WIN32

    ImVec2        btn_size = ImVec2(CANVAS_TOOLBAR_BUTTON, CANVAS_TOOLBAR_BUTTON) * sc;
    ImVec2        margin   = ImVec2(m_canvas_toolbar_pos[0] > 0 ? 0.f : (CANVAS_TOOLBAR_MARGIN * sc), CANVAS_TOOLBAR_MARGIN * sc);
    ImVec2        spacing  = ImVec2(CANVAS_TOOLBAR_SPACING, CANVAS_TOOLBAR_SPACING) * sc;
    ImVec2        padding  = ImVec2(CANVAS_TOOLBAR_PADDING, CANVAS_TOOLBAR_PADDING) * sc;
    Vec2i32       pos      = {
        m_canvas_toolbar_pos[0]        + margin.x,
        get_canvas_size().get_height() - margin.y
    };
    if (m_canvas_type == CanvasPreview) {
        const auto size = get_canvas_size();
        const auto layout = preview_layout(float(size.get_width()), float(size.get_height()), get_scale(),
            is_select_plate_toolbar_enabled(), m_gcode_viewer.get_gcode_height(size.get_height()));
        pos[0] += int(layout.center_left);
        pos[1] = int(margin.y);
    }
    bool          zoom_btn = wxGetApp().show_canvas_zoom_button();

    const bool top_left = m_canvas_type == CanvasPreview;
    imgui.set_next_window_pos(pos[0], pos[1], ImGuiCond_Always, 0, top_left ? 0.f : 1.f);

    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0    );
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding   , {0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing    , {0,0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding  , padding); // without padding images clipping

    imgui.begin(_L("Canvas Toolbar"), ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoMove |
                                           ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollWithMouse);//

    // Preview opens its panel beside the controls; other views keep it above them.
    const bool  section_view = is_section_view_active();
    ImTextureID s_normal_id  = m_gizmos.get_icon_texture_id(section_view ?
        (m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_ACTIVE_DARK : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_ACTIVE) :
        (m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_DARK        : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION));
    ImTextureID s_hover_id   = m_gizmos.get_icon_texture_id(section_view ?
        (m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_ACTIVE_DARK_HOVER : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_ACTIVE_HOVER) :
        (m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_DARK_HOVER        : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_SECTION_HOVER));

    if (ImGui::ImageButton3(s_normal_id, s_hover_id, btn_size)) {
        m_section_view->panel_open = !m_section_view->panel_open;
        if (m_section_view->panel_open && !section_view)
            set_section_view_ratio(SECTION_VIEW_START_RATIO);
    } else if (ImGui::IsItemHovered()) {
        if (const float wheel = ImGui::GetIO().MouseWheel; wheel != 0.f)
            set_section_view_ratio(get_section_view_ratio() + (wheel < 0.f ? -0.01 : 0.01));
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            toggle_section_view();
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
            align_section_view_to_camera();
        imgui.tooltip(_L("Section view"), ImGui::GetFontSize() * 20.0f);
    }
    const ImVec2 section_panel_pos = top_left ?
        ImVec2(ImGui::GetItemRectMax().x + spacing.x, ImGui::GetItemRectMin().y) :
        ImGui::GetItemRectMin() - ImVec2(0.f, spacing.y);

    ImGui::Dummy({ 0, spacing.y});

    ImTextureID m_normal_id = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_MENU_DARK       : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_MENU);
    ImTextureID m_hover_id  = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_MENU_DARK_HOVER : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_MENU_HOVER);

    if (ImGui::ImageButton3(m_normal_id, m_hover_id, btn_size)) {
        if(!ImGui::IsPopupOpen("CanvasToolbarMenu")){
            if (top_left)
                ImGui::SetNextWindowPos({ImGui::GetItemRectMax().x + spacing.x, ImGui::GetItemRectMin().y}, ImGuiCond_Always);
            else
                ImGui::SetNextWindowPos(ImVec2(pos[0] + padding.x, pos[1] - padding.y - (zoom_btn ? (btn_size.y + spacing.y) : 0.f)), ImGuiCond_Always, ImVec2(0, 1));
            ImGui::OpenPopup("CanvasToolbarMenu");
        }
    }
 
    if(zoom_btn){
        ImGui::Dummy({ 0, spacing.y});

        ImTextureID z_normal_id = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_ZOOM_DARK       : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_ZOOM);
        ImTextureID z_hover_id  = m_gizmos.get_icon_texture_id(m_is_dark ? GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_ZOOM_DARK_HOVER : GLGizmosManager::MENU_ICON_NAME::IC_CANVAS_ZOOM_HOVER);

        if (ImGui::ImageButton3(z_normal_id, z_hover_id, btn_size)) {
#ifdef SLIC3R_CAD
            // The Design tab selects and sketches outside the canvas's selection and volumes, so
            // it names what to frame. Framed along the current view, which is often square to a
            // sketch plane; an empty tab falls through to the bed.
            const BoundingBoxf3 design_box = m_design_sketch_tool != nullptr ? m_design_sketch_tool->fit_box(m_volumes) : BoundingBoxf3();
            if (design_box.defined)
                _zoom_to_box(design_box);
            else
#endif
            {
                select_view("plate");
                if (m_selection.is_empty()) {
                    if (m_canvas_type == ECanvasType::CanvasAssembleView)
                        zoom_to_volumes();
                    else
                        zoom_to_bed();
                } else {
                    zoom_to_selection();
                }
            }
        } else if (ImGui::IsItemHovered()) {
            auto tooltip_str_wx = _L("Fit camera to scene or selected object.");
            std::string tooltip_str = tooltip_str_wx.ToUTF8().data();

            float width = ImGui::CalcTextSize(tooltip_str.c_str()).x + imgui.scaled(2.0f);
            imgui.tooltip(tooltip_str, width);
        }
    }

    ImGui::PopStyleVar(4); // Window

    ImGui::PushStyleColor(ImGuiCol_PopupBg           , m_is_dark ? ImGuiWrapper::COL_TOOLBAR_BG_DARK : ImGuiWrapper::COL_TOOLBAR_BG);
    ImGui::PushStyleColor(ImGuiCol_Separator         , m_is_dark ? ImVec4(1, 1, 1, .20f) : ImVec4(0, 0, 0, .2f));
    ImGui::PushStyleColor(ImGuiCol_Text              , m_is_dark ? ImVec4(1, 1, 1, .88f) : ImVec4(50 / 255.f, 58 / 255.f, 61 / 255.f, 1.f));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled      , m_is_dark ? ImVec4(1, 1, 1, .44f) : ImVec4(50 / 255.f, 58 / 255.f, 61 / 255.f, .5f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered     , ImVec4(0, 0, 0, 0.f)); // bg color for menu item
    ImGui::PushStyleColor(ImGuiCol_BorderActive      , ImGuiWrapper::COL_ORCA);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.f     );
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding  , 8.f * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding  , 2.f * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding  , ImVec2(4.f, 10.f) * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing    , ImVec2(0.f, 8.f ) * sc);

    // Drawn after the popup's style is popped, so the tooltip does not take the popup's colors.
    std::string hovered_tip;
    if (ImGui::BeginPopup("CanvasToolbarMenu", ImGuiWindowFlags_NoMove)) {
        ImGui::PushItemFlag(ImGuiItemFlags_SelectableDontClosePopup, true);

        Plater*    p   = wxGetApp().plater();
        AppConfig* cfg = wxGetApp().app_config;

        auto create_menu_item = [sc, &hovered_tip](
            const std::string& name,
            bool enable,
            bool condition,
            const std::function<void()>& action,
            const std::string& tooltip = {}
        ) {
            ImGui::Dummy({2.f * sc,0});
            ImGui::SameLine();
            if (ImGui::BBLMenuItem(("        " + _u8L(name)).c_str(), nullptr, false, enable, ImGui::CalcTextSize(_u8L(name).c_str()).y))
                action();
            if (!tooltip.empty() && ImGui::IsItemHovered())
                hovered_tip = tooltip;
            ImGui::SameLine(12.f * sc);
            ImGui::TextColored(enable ? ImVec4(1,1,1,1) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", into_u8(condition ? ImGui::VisibleIcon : ImGui::HiddenIcon).c_str());
        };


        create_menu_item( _utf8(L("3D Navigator")),
            m_canvas_type != ECanvasType::CanvasAssembleView, // not work on assembly
            wxGetApp().show_3d_navigator(),
            []{
                wxGetApp().toggle_show_3d_navigator();
                ImGui::CloseCurrentPopup(); // Close popup to show changes on UI
            }
        );

        create_menu_item( _utf8(L("Zoom button")),
            true, // work on all
            wxGetApp().show_canvas_zoom_button(),
            []{
                wxGetApp().toggle_canvas_zoom_button();
                ImGui::CloseCurrentPopup(); // Close popup to show changes on UI
            }
        );

        ImGui::Separator();

        create_menu_item( _utf8(L("Overhangs")),
            m_canvas_type == ECanvasType::CanvasView3D, // work only on prepare
            p->is_view3D_overhang_shown(),
            [p]{p->show_view3D_overhang(!p->is_view3D_overhang_shown());}
        );

        create_menu_item( _utf8(L("Outline")),
            m_canvas_type != ECanvasType::CanvasPreview, // not work on preview
            wxGetApp().show_outline(),
            [this]{wxGetApp().toggle_show_outline(); m_dirty = true;}
        );

        create_menu_item( _utf8(L("Wireframe")),
            m_canvas_type != ECanvasType::CanvasPreview, // not work on preview
            p->is_show_wireframe(),
            [this, p]{p->toggle_show_wireframe(); m_dirty = true;}
        );

        // TRN View toggle that draws models see-through, so hidden parts show.
        create_menu_item( _utf8(L("X-Ray")),
            m_canvas_type != ECanvasType::CanvasPreview, // not work on preview
            p->is_show_xray(),
            [this, p]{p->toggle_show_xray(); m_dirty = true;}
        );

        create_menu_item( _utf8(L("Realistic View")),
            true, // work on all
            cfg->get_bool(SETTING_OPENGL_REALISTIC_MODE),
            [&cfg]{
                cfg->set_bool(SETTING_OPENGL_REALISTIC_MODE, !cfg->get_bool(SETTING_OPENGL_REALISTIC_MODE));
                cfg->save();
            }
        );

        ImGui::Separator();

        create_menu_item( _utf8(L("Perspective")),
            true, // work on all
            cfg->get_bool("use_perspective_camera"),
            [&cfg]{
                cfg->set_bool("use_perspective_camera", !(cfg->get_bool("use_perspective_camera")));
                wxGetApp().update_ui_from_settings();
            }
        );

        ImGui::Separator();

        create_menu_item( _utf8(L("Axes")),
            m_canvas_type != ECanvasType::CanvasAssembleView, // not work on assembly
            m_show_world_axes,
            [this]{toggle_world_axes_visibility(false);}
        );

        create_menu_item( _utf8(L("Gridlines")),
            m_canvas_type != ECanvasType::CanvasAssembleView, // not work on assembly
            wxGetApp().show_plate_gridlines(),
            []{wxGetApp().toggle_show_plate_gridlines();}
        );

        create_menu_item( wxGetApp().shortcuts().with_key(_u8L("Focus mode"), Shortcut::ToggleFocusMode),
            m_canvas_type == ECanvasType::CanvasView3D && !m_design_canvas, // work only on prepare
            wxGetApp().focus_mode(),
            [this]{ toggle_focus_mode(); }
        );

        ImGui::Separator();

        create_menu_item( _utf8(L("Labels")),
            m_canvas_type == ECanvasType::CanvasView3D, // work only on prepare
            p->are_view3D_labels_shown(),
            [p]{p->show_view3D_labels(!p->are_view3D_labels_shown());}
        );

        create_menu_item( _utf8(L("Center of mass")),
            m_canvas_type != ECanvasType::CanvasAssembleView && !m_design_canvas, // work on prepare and preview
            wxGetApp().show_center_of_mass(),
            [this]{wxGetApp().toggle_show_center_of_mass(); m_dirty = true;}
        );

        ImGui::Separator();

        // Both eyes closed means the full toolpaths are drawn while dragging.
        const std::string reduced_detail_mode = cfg->get("preview_reduced_detail_mode");
        auto create_drag_mode_item = [&](const std::string& name, const std::string& mode, const std::string& tooltip) {
            const bool on = reduced_detail_mode == mode;
            create_menu_item(name,
                m_canvas_type == ECanvasType::CanvasPreview, // work only on preview
                on,
                [this, p, next = on ? std::string("off") : mode]{
                    p->CallAfter([this, next]{ apply_preview_reduced_detail_mode(next); });
                },
                tooltip
            );
        };
        // TRN View menu toggle: what the sliced preview draws while the camera or a slider is dragged.
        create_drag_mode_item(_utf8(L("Solid model while dragging")), "solid",
            _u8L("While you drag the camera or a preview slider, or zoom, the sliced objects are drawn as solid shapes. "
                 "The full toolpaths return when you let go. A print made object by object, or one on a belt printer, keeps its full toolpaths."));
        // TRN View menu toggle: what the sliced preview draws while the camera or a slider is dragged.
        create_drag_mode_item(_utf8(L("Shell only while dragging")), "shell",
            _u8L("While you drag the camera or a preview slider, or zoom, the toolpaths are drawn without the infill hidden under the walls. "
                 "The full toolpaths return when you let go."));

        // Belt printers, G-code preview only: show the raw machine-frame G-code instead of
        // the designed (upright) view. This menu is the only place the toggle lives (plus
        // its shortcut); the reload is deferred (CallAfter) so the preview is not rebuilt
        // mid-render.
        if (m_canvas_type == ECanvasType::CanvasPreview && m_gcode_viewer.is_belt_view()) {
            ImGui::Separator();
            create_menu_item( _utf8(L("Show raw G-code (belt only)")),
                true,
                !m_gcode_viewer.is_belt_show_designed(), // eye lit = raw machine-frame G-code (designed view off)
                [this, p]{
                    m_gcode_viewer.toggle_belt_show_designed();
                    p->CallAfter([p]{ p->refresh_belt_view(); });
                }
            );
        }

        ImGui::PopItemFlag();
        ImGui::EndPopup();
    }

    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(6);

    if (!hovered_tip.empty())
        imgui.tooltip(hovered_tip, ImGui::GetFontSize() * 20.f);

    imgui.end();

    _render_section_view_panel(section_panel_pos);
}

void GLCanvas3D::_render_section_view_panel(const ImVec2& bottom_left)
{
    if (!m_section_view->panel_open)
        return;

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const float   sc    = get_scale();

    ImGuiWrapper::push_toolbar_style(sc);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, m_is_dark ? ImGuiWrapper::COL_TOOLBAR_BG_DARK : ImGuiWrapper::COL_TOOLBAR_BG);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 8.f * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12.f, 8.f) * sc);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.f, 4.f) * sc);

    const bool top_left = m_canvas_type == CanvasPreview;
    ImGui::SetNextWindowPos(bottom_left, ImGuiCond_Always, ImVec2(0.f, top_left ? 0.f : 1.f));
    imgui.begin(std::string("##CanvasSectionView"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove |
                                                   ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar);

    const wxString alt = GUI::shortkey_alt_prefix();
    const std::vector<std::pair<wxString, wxString>> tips = {
        { alt + _L("Mouse wheel"),    _L("Move section plane") },
        { _L("Mouse wheel on icon"),  _L("Move section plane") },
        { _L("Right click on icon"),  _L("Toggle section view") },
        { _L("Middle click on icon"), _L("Set viewing angle") },
    };
    // Keep tips below a top-anchored panel and above a bottom-anchored one.
    const ImGuiStyle& style  = ImGui::GetStyle();
    const float       tips_h = tips.size() * (ImGui::GetTextLineHeight() + style.ItemSpacing.y) - style.ItemSpacing.y + 2.f * style.WindowPadding.y;
    GLGizmoUtils::render_tooltip_button(&imgui, *this, tips, ImGui::GetWindowPos().x,
        top_left ? ImGui::GetWindowPos().y + style.ItemSpacing.y :
        ImGui::GetWindowPos().y - style.ItemSpacing.y - tips_h - ImGui::GetContentRegionMax().y - ImGui::GetFrameHeight());

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    imgui.text(_L("Section view"));

    float percent = float(get_section_view_ratio() * 100.);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(imgui.scaled(7.f));
    bool changed = imgui.bbl_slider_float_style("##section_view", &percent, 0.f, 100.f, "%.1f%%", 1.0f, true);
    bool hovered = ImGui::IsItemHovered();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcTextSize("100.0%").x + 2.f * style.FramePadding.x);
    changed |= ImGui::BBLDragFloat("##section_view_input", &percent, 1.f, 0.0f, 0.0f, "%.1f%%");
    hovered |= ImGui::IsItemHovered();
    if (const float wheel = ImGui::GetIO().MouseWheel; hovered && wheel != 0.f)
        set_section_view_ratio(get_section_view_ratio() + (wheel < 0.f ? -0.01 : 0.01));
    else if (changed)
        set_section_view_ratio(percent / 100.);

    ImGui::SameLine();
    imgui.disabled_begin(m_section_view->follow_camera);
    if (imgui.button(_L("Set viewing angle")))
        align_section_view_to_camera();
    imgui.disabled_end();

    ImGui::SameLine();
    if (imgui.bbl_checkbox(_L("Follow camera"), m_section_view->follow_camera))
        align_section_view_to_camera();

    imgui.disabled_begin(!is_section_view_active());
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.f, 0.f, 0.f, 0.f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.f);
    if (imgui.button(wxString(ImGui::RevertBtn) + "##section_view_reset", _L("Reset")))
        set_section_view_ratio(0.);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
    imgui.disabled_end();

    imgui.end();

    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    ImGuiWrapper::pop_toolbar_style();
}

void GLCanvas3D::_render_separator_toolbar_right() const
{
    if (!m_separator_toolbar.is_enabled() || get_separator_toolbar_width(false) == 0.0f)
        return;

    const Size cnv_size = get_canvas_size();
    const float top = 0.5f * (float)cnv_size.get_height() - DesignSystem::toolbar_top_inset(*this);
    const float main_toolbar_left = -0.5f * cnv_size.get_width() + get_main_toolbar_offset();
    const float left = main_toolbar_left + (m_main_toolbar.get_width() + get_separator_toolbar_width(true) + m_gizmos.get_scaled_total_width());

    m_separator_toolbar.set_position(top, left);
    m_separator_toolbar.render(*this,GLToolbarItem::SeparatorLine);
}

void GLCanvas3D::_render_separator_toolbar_left() const
{
    if (!m_separator_toolbar.is_enabled() || get_separator_toolbar_width(true) == 0.0f)
        return;

    const Size cnv_size = get_canvas_size();
    const float top = 0.5f * (float)cnv_size.get_height() - DesignSystem::toolbar_top_inset(*this);
    const float main_toolbar_left = -0.5f * cnv_size.get_width() + get_main_toolbar_offset();
    const float left = main_toolbar_left + (m_main_toolbar.get_width());

    m_separator_toolbar.set_position(top, left);
    m_separator_toolbar.render(*this,GLToolbarItem::SeparatorLine);
}

// ORCA is mouse over the top toolbar area
bool GLCanvas3D::_is_mouse_over_top_toolbar(const Vec2d& mouse_pos) const
{
    float left, width, height;
    if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        if (!m_gizmos.is_enabled() || m_gizmos.get_selectable_icons_cnt() == 0)
            return false;
        left   = get_assemble_view_gizmos_left();
        width  = m_gizmos.get_scaled_total_width();
        height = m_gizmos.get_scaled_total_height();
    } else {
        if (!m_main_toolbar.is_enabled())
            return false;
        left   = (float)get_main_toolbar_offset();
        width  = get_top_toolbar_width();
        height = get_top_toolbar_height();
    }

    const float top = DesignSystem::toolbar_top_inset(*this);
    return left <= (float)mouse_pos.x() && (float)mouse_pos.x() <= left + width &&
           top  <= (float)mouse_pos.y() && (float)mouse_pos.y() <= top + height;
}

void GLCanvas3D::_render_collapse_toolbar() const
{
    if (!m_collapse_toolbar_enabled ||
        (m_canvas_type == CanvasPreview && wxGetApp().plater()->printer_technology() == ptFFF))
        return;

    const CollapseSide side = collapse_side();
    if (side == CollapseSide::None) {
        return;
    }

    GLToolbar& collapse_toolbar = this->collapse_toolbar();

    const Size cnv_size = get_canvas_size();
    const float top  = 0.5f * (float)cnv_size.get_height();
    const float left = side == CollapseSide::Right ? 0.5f * (float) cnv_size.get_width() - (float) collapse_toolbar.get_width() :
                                                     -0.5f * (float) cnv_size.get_width();

    // Round only the bottom corner facing the canvas.
    collapse_toolbar.set_horizontal_orientation(side == CollapseSide::Right ? GLToolbar::Layout::HO_Right : GLToolbar::Layout::HO_Left);
    collapse_toolbar.set_position(top, left);
    collapse_toolbar.render(*this);
}

//BBS reander assemble toolbar
void GLCanvas3D::_render_paint_toolbar() const
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView)
        return;
#if ENABLE_RETINA_GL
    float f_scale = m_retina_helper->get_scale_factor();
#else
    float f_scale = 1.0f;
#endif
#ifdef WIN32
    f_scale *= (float) get_dpi_for_window(wxGetApp().GetTopWindow()) / (float) DPI_DEFAULT; // ORCA scale with the screen
#endif

    std::vector<std::string> colors = wxGetApp().plater()->get_extruder_colors_from_plater_config();
    int extruder_num = colors.size();
    std::vector<std::string> filament_text_first_line;
    std::vector<std::string> filament_text_second_line;
    {
        auto preset_bundle = wxGetApp().preset_bundle;
        for (auto filament_name : preset_bundle->filament_presets) {
            for (auto iter = preset_bundle->filaments.lbegin(); iter != preset_bundle->filaments.end(); iter++) {
                if (filament_name.compare(iter->name) == 0) {
                    std::string display_filament_type;
                    iter->config.get_filament_type(display_filament_type);
                    auto pos = display_filament_type.find(' ');
                    if (pos == std::string::npos)
                        pos = display_filament_type.find('-'); // ORCA also try to split with "-". it saves space for -AERO, -CF
                    if (pos != std::string::npos) {
                        filament_text_first_line.push_back(display_filament_type.substr(0, pos));
                        filament_text_second_line.push_back(display_filament_type.substr(pos + 1));
                    }
                    else {
                        filament_text_first_line.push_back(display_filament_type);
                        filament_text_second_line.push_back("");
                    }
                }
            }
        }
    }
    // ORCA: the loop above only labels a slot whose preset was found in the preset collection,
    // while the render loop below iterates extruder_num. Pad the label arrays so a slot without a
    // matching preset cannot index past them; a garbage std::string crashes ImGui::CalcTextSize.
    while (int(filament_text_first_line.size()) < extruder_num) {
        filament_text_first_line.emplace_back();
        filament_text_second_line.emplace_back();
    }

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    const float assembly_icon_h = m_assemble_view_toolbar.get_scaled_icon_size();
    const ImVec2 button_size = ImVec2(assembly_icon_h * 1.2f, assembly_icon_h); // ORCA match button size with toolbar height
    const float spacing = 4.f * f_scale;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(spacing, spacing));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(spacing, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, m_is_dark ? ImGuiWrapper::COL_TOOLBAR_BG_DARK : ImGuiWrapper::COL_TOOLBAR_BG); // ORCA Toolbar color

    // ORCA center it between the return button and the gizmo bar
    const float max_pos_x = get_assemble_view_gizmos_left() - get_assemble_view_toolbar_margin();
    imgui.set_next_window_pos(0.5f * (m_return_toolbar_right + max_pos_x), 0, ImGuiCond_Always, 0.5f, 0.0f);
    // Keep room for one button on a canvas too narrow for the bar: ImGui reads a negative limit as "keep the current size".
    float constraint_window_width = std::max(max_pos_x - m_return_toolbar_right, button_size.x + spacing * 2.f);
    ImGui::SetNextWindowSizeConstraints({ 0, 0 }, { constraint_window_width, assembly_icon_h + spacing * 2.f });
    imgui.begin(_L("Paint Toolbar"), ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const float cursor_y = ImGui::GetCursorPosY();
    const ImVec2 arrow_button_size = ImVec2(0.375f * button_size.x, ImGui::GetWindowHeight());
    const ImRect left_arrow_button = ImRect(ImGui::GetCurrentWindow()->Pos, ImGui::GetCurrentWindow()->Pos + arrow_button_size);
    const ImRect right_arrow_button = ImRect(ImGui::GetCurrentWindow()->Pos + ImGui::GetWindowSize() - arrow_button_size, ImGui::GetCurrentWindow()->Pos + ImGui::GetWindowSize());
    // ORCA an arrow shows only when the bar can scroll that way. It covers the button under it while it shows, and after
    // it hides until the cursor leaves its place: spamming an arrow to reach the end must not change a color
    const bool show_left_arrow  = ImGui::GetScrollX() > 0.0f;
    const bool show_right_arrow = ImGui::GetScrollX() < ImGui::GetScrollMaxX();
    bool& left_arrow_held  = m_paint_toolbar_arrow_held[0];
    bool& right_arrow_held = m_paint_toolbar_arrow_held[1];
    left_arrow_held  = ImGui::IsMouseHoveringRect(left_arrow_button.Min, left_arrow_button.Max) && (show_left_arrow || left_arrow_held);
    right_arrow_held = ImGui::IsMouseHoveringRect(right_arrow_button.Min, right_arrow_button.Max) && (show_right_arrow || right_arrow_held);
    ImU32 arrow_color = ImGui::GetColorU32(m_is_dark ? ImGuiWrapper::COL_TOOLBAR_BG : ImGuiWrapper::COL_TOOLBAR_BG_DARK); // ORCA
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    ImGuiContext& context = *GImGui;
    bool disabled = !wxGetApp().plater()->can_fillcolor();
    ColorRGBA rgba;

    // Gradient mixed filaments fade over Z, so their swatch is drawn as that fade rather than
    // the single blended colour in `colors`. Every other slot's ramp is empty.
    const auto& gradient_ramps = wxGetApp().plater()->get_filament_gradient_ramps();

    for (int i = 0; i < extruder_num; i++) {
        if (i > 0)
            ImGui::SameLine();
        decode_color(colors[i], rgba);
        ImGui::PushStyleColor(ImGuiCol_Button, ImGuiWrapper::to_ImVec4(rgba));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGuiWrapper::to_ImVec4(rgba));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImGuiWrapper::to_ImVec4(rgba));
        if (disabled)
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
        if (ImGui::Button(("##filament_button" + std::to_string(i)).c_str(), button_size)) {
            if (!left_arrow_held && !right_arrow_held)
                wxPostEvent(m_canvas, IntEvent(EVT_GLTOOLBAR_FILLCOLOR, i + 1));
        }
        if (i < (int) gradient_ramps.size() && !gradient_ramps[i].empty())
            ImGuiWrapper::draw_gradient_ramp(draw_list, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), gradient_ramps[i]);
        if (ImGui::IsItemHovered() && i < 9) {
            if (!left_arrow_held && !right_arrow_held) {
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 20.0f * f_scale, 10.0f * f_scale });
                ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3.0f * f_scale);
                imgui.tooltip(wxString::Format(_L("Shortcut Key %d"), i + 1), ImGui::GetFontSize() * 20.0f);
                ImGui::PopStyleVar(2);
            }
        }
        ImGui::PopStyleColor(3);
        if (disabled)
            ImGui::PopItemFlag();
    }

    const float text_offset_y = 2.f * f_scale;
    for (int i = 0; i < extruder_num; i++) {
        // A gradient slot's swatch shows its fade instead of the blended colour in `colors`, so the
        // labels take their contrast from the colour printed at the middle of the fade they sit on.
        if (i < (int) gradient_ramps.size() && !gradient_ramps[i].empty()) {
            const wxColour& c = gradient_ramps[i][gradient_ramps[i].size() / 2];
            rgba = ColorRGBA(c.Red(), c.Green(), c.Blue(), c.Alpha());
        } else
            decode_color(colors[i], rgba);
        float  gray       = 0.299 * rgba.r_uchar() + 0.587 * rgba.g_uchar() + 0.114 * rgba.b_uchar();
        ImVec4 text_color = gray < 80 ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f) : ImVec4(0, 0, 0, 1.0f);

        imgui.push_bold_font();
        ImVec2 number_label_size = ImGui::CalcTextSize(std::to_string(i + 1).c_str());
        ImGui::SetCursorPosY(cursor_y + text_offset_y);
        ImGui::SetCursorPosX(spacing + i * (spacing + button_size.x) + (button_size.x - number_label_size.x) / 2);
        ImGui::TextColored(text_color, "%s", std::to_string(i + 1).c_str());
        imgui.pop_bold_font();

        ImVec2 filament_first_line_label_size = ImGui::CalcTextSize(filament_text_first_line[i].c_str());
        ImGui::SetCursorPosY(cursor_y + text_offset_y + number_label_size.y * .8f * (filament_text_second_line[i].empty() ? 1.5f : 1.f)); // ORCA center a single line
        ImGui::SetCursorPosX(spacing + i * (spacing + button_size.x) + (button_size.x - filament_first_line_label_size.x) / 2);
        ImGui::TextColored(text_color, "%s", filament_text_first_line[i].c_str());

        ImVec2 filament_second_line_label_size = ImGui::CalcTextSize(filament_text_second_line[i].c_str());
        ImGui::SetCursorPosY(cursor_y + text_offset_y + number_label_size.y * .6f + filament_first_line_label_size.y);
        ImGui::SetCursorPosX(spacing + i * (spacing + button_size.x) + (button_size.x - filament_second_line_label_size.x) / 2);
        ImGui::TextColored(text_color, "%s", filament_text_second_line[i].c_str());
    }

    // ORCA an arrow scrolls further the more buttons are in view, in whole buttons so they keep their place under the arrows
    const float button_stride   = button_size.x + spacing;
    const int   visible_buttons = int((ImGui::GetWindowWidth() - spacing) / button_stride);
    const float scroll_step     = (visible_buttons > 8 ? 4 : visible_buttons > 4 ? 2 : 1) * button_stride;
    auto render_arrow_button = [&](const ImRect& rect, ImGuiDir dir) {
        const bool hovered = ImGui::IsMouseHoveringRect(rect.Min, rect.Max);
        if (hovered && context.IO.MouseClicked[ImGuiMouseButton_Left]) {
            ImGui::SetScrollX(ImGui::GetScrollX() + (dir == ImGuiDir_Left ? -1.f : 1.f) * scroll_step);
            imgui.set_requires_extra_frame();
        }
        draw_list->AddRectFilled(rect.Min, rect.Max, ImGui::GetColorU32(ImGuiCol_WindowBg, hovered ? .9f : .7f)); // ORCA the toolbar's color, see through
        ImGui::BBLRenderArrow(draw_list, rect.GetCenter() - ImVec2(draw_list->_Data->FontSize, draw_list->_Data->FontSize) * 0.5f, arrow_color, dir, 2.f * f_scale);
    };
    if (show_left_arrow)
        render_arrow_button(left_arrow_button, ImGuiDir_Left);
    if (show_right_arrow)
        render_arrow_button(right_arrow_button, ImGuiDir_Right);

    imgui.end();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
}

float GLCanvas3D::_render_assembly_tooltip_button(ImGuiWrapper* imgui_wrapper) const
{
    const float text_height = imgui_wrapper->calc_text_size(_L("Part selection")).y;
    ImVec2      windowPos   = ImGui::GetWindowPos();
    float       x           = windowPos.x;
    float       y           = windowPos.y - ImGui::GetFrameHeight() - (5 * text_height);
    y -= ImGui::GetContentRegionMax().y + ImGui::GetFrameHeight(); // correct default ToolTipButton behaviour

    GLGizmoUtils::render_tooltip_button(imgui_wrapper, *this, m_shortcuts_assembly_view, x, y);
    ImGui::SameLine();
    ImGui::Dummy(ImVec2(12.f, 0.f));

    float scale = get_scale();
#ifdef WIN32
    int dpi = get_dpi_for_window(wxGetApp().GetTopWindow());
    scale *= (float) dpi / (float) DPI_DEFAULT;
#endif                                                   // WIN32
    ImVec2 button_size = ImVec2(25 * scale, 25 * scale); // ORCA: Use exact resolution will prevent blur on icon

    float same_line_width = button_size.x * 1.8; // with an space size
    ImGui::SameLine(same_line_width);
    same_line_width = imgui_wrapper->calc_text_size("|"sv).x + same_line_width + imgui_wrapper->calc_text_size("  "sv).x;
    imgui_wrapper->text_colored(ImGuiWrapper::COL_ACTIVE, "|");
    ImGui::SameLine(same_line_width);

    return same_line_width; // return the width of the space taken by the tooltip button and the separator
}

//BBS
void GLCanvas3D::_render_assemble_control()
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        GLVolume::explosion_ratio = m_explosion_ratio = 1.0;
        return;
    }
    if (m_gizmos.get_current_type() == GLGizmosManager::EType::MmSegmentation)
        return;

    ImGuiWrapper* imgui = wxGetApp().imgui();

    ImGuiWrapper::push_toolbar_style(get_scale());

    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());

    const float text_padding = 7.0f;
    const float slider_width = 60.0f;
    const float value_size = imgui->calc_text_size("3.00"sv).x + text_padding * 2;
    const float item_spacing = imgui->get_item_spacing().x;
    ImVec2 window_padding = ImGui::GetStyle().WindowPadding;

    imgui->set_next_window_pos(canvas_w / 2, canvas_h - 10.0f * get_scale(), ImGuiCond_Always, 0.5f, 1.0f);
    imgui->begin(_L("Assembly Control"), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    ImGui::AlignTextToFramePadding();
    float tooltip_button_width;
    {
        tooltip_button_width = _render_assembly_tooltip_button(imgui);
    }
    float same_line_width = tooltip_button_width;
    {
        auto temp_x = imgui->calc_text_size(_L("Explosion Ratio")).x;
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(temp_x);
        imgui->text(_L("Explosion Ratio"));

        same_line_width +=   (temp_x + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(slider_width);
        bool explosion_slider_changed = imgui->bbl_slider_float_style("##ratio_slider", &m_explosion_ratio, 1.0f, 3.0f, "%1.2f");

        same_line_width +=  (slider_width + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(value_size);
        bool explosion_input_changed = ImGui::BBLDragFloat("##ratio_input", &m_explosion_ratio, 0.1f, 1.0f, 3.0f, "%1.2f");
        same_line_width    +=   (value_size + item_spacing*2);
    }
    {
        ImGui::SameLine(same_line_width);
        // input
        std::vector<std::string> modes = {_u8L("Object"), _u8L("Part")};
        int selection_idx = m_selection.get_volume_selection_mode() == Selection::Instance ? 0 : 1;
        auto label         = _u8L("Selection Mode") + ":" ;
        auto label_width   = imgui->calc_text_size(label).x ;
        auto item_width    = imgui->calc_text_size(_u8L("Object")).x * 2.5 + imgui->calc_text_size("xx"sv).x+ item_spacing;
        //render imgui
        ImGui::AlignTextToFramePadding();
        ImGui::PushItemWidth(label_width);
        imgui->text(label);
        same_line_width += (label_width + item_spacing);
        ImGui::SameLine(same_line_width);
        ImGui::PushItemWidth(item_width);
        size_t selection_out = selection_idx;
        const char *selected_str = (selection_idx >= 0 && selection_idx < int(modes.size())) ? modes[selection_idx].c_str() : "";
        ImGuiWrapper::push_combo_style(get_scale());
        if (ImGui::BBLBeginCombo(("##" + label).c_str(), selected_str, 0)) {
            for (size_t line_idx = 0; line_idx < modes.size(); ++line_idx) {
                ImGui::PushID(int(line_idx));
                if (ImGui::Selectable("", line_idx == selection_idx))
                    selection_out = line_idx;

                ImGui::SameLine();
                ImGui::Text("%s", modes[line_idx].c_str());
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGuiWrapper::pop_combo_style();
        if (selection_idx != selection_out) {//do
            if (selection_out == 0) { m_selection.unlock_volume_selection_mode(); }
            m_selection.set_volume_selection_mode(selection_out == 1 ? Selection::Volume : Selection::Instance);
            if (selection_out == 1) { m_selection.lock_volume_selection_mode(); }
        }
        same_line_width += (label_width + item_width);
    }
    imgui->end();

    ImGuiWrapper::pop_toolbar_style();

    //BBS check ratio changed
    if (m_explosion_ratio != GLVolume::explosion_ratio) {
        for (GLVolume* volume : m_volumes.volumes) {
            volume->set_bounding_boxes_as_dirty();
        }
        GLVolume::explosion_ratio = m_explosion_ratio;
    }
}
void GLCanvas3D::_render_assemble_info() const
{
    if (m_canvas_type != ECanvasType::CanvasAssembleView) {
        return;
    }

    if (m_selection.is_empty()) {
        return;
    }

    ImGuiWrapper* imgui = wxGetApp().imgui();
    auto canvas_w = float(get_canvas_size().get_width());
    auto canvas_h = float(get_canvas_size().get_height());

    ImGuiIO& io = ImGui::GetIO();
    ImFont* font = io.Fonts->Fonts[0];
    float origScale = font->Scale;
    font->Scale = 1.2;
    ImGui::PushFont(font);
    ImGui::PopFont();
    float margin = 10.0f * get_scale();
    imgui->set_next_window_pos(canvas_w - margin, canvas_h - margin, ImGuiCond_Always, 1.0f, 1.0f);
    ImGuiWrapper::push_common_window_style(get_scale()); // ORCA use window style for popups with title
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding   , ImVec2(margin, margin)); // Use less horizontal padding
    ImGui::PushStyleVar(ImGuiStyleVar_WindowTitleAlign, ImVec2(.5f, .5f)); // Use centered title
    imgui->begin(_L("Assembly Info"), ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);
    font->Scale = origScale;
    ImGui::PushFont(font);
    ImGui::PopFont();

    double size0 = m_selection.get_bounding_box().size()(0);
    double size1 = m_selection.get_bounding_box().size()(1);
    double size2 = m_selection.get_bounding_box().size()(2);
    if (!m_selection.is_empty()) {
        imgui->bold_text(_L("Volume:").utf8_string()); // ORCA draw on new line to make modal smaller
        ImGui::Text("%.2f", size0 * size1 * size2);
        imgui->bold_text(_L("Size:").utf8_string());   // ORCA draw on new line to make modal smaller
        ImGui::Text("%.2f x %.2f x %.2f", size0, size1, size2);
    }
    imgui->end();
    ImGui::PopStyleVar(2);
    ImGuiWrapper::pop_common_window_style();
}

#if ENABLE_SHOW_CAMERA_TARGET
void GLCanvas3D::_render_camera_target()
{
    static const float half_length = 5.0f;

    glsafe(::glDisable(GL_DEPTH_TEST));
#if !SLIC3R_OPENGL_ES
    if (!OpenGLManager::get_gl_info().is_core_profile())
        glsafe(::glLineWidth(2.0f));
#endif // !SLIC3R_OPENGL_ES
    const Vec3f& target = wxGetApp().plater()->get_camera().get_target().cast<float>();
    bool target_changed = !m_camera_target.target.isApprox(target.cast<double>());
    m_camera_target.target = target.cast<double>();

    for (int i = 0; i < 3; ++i) {
        if (!m_camera_target.axis[i].is_initialized() || target_changed) {
            m_camera_target.axis[i].reset();

            GLModel::Geometry init_data;
            init_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3, GLModel::Geometry::EIndexType::USHORT };
            init_data.color = (i == X) ? ColorRGBA::X() : ((i == Y) ? ColorRGBA::Y() : ColorRGBA::Z());
            init_data.reserve_vertices(2);
            init_data.reserve_indices(2);

            // vertices
            if (i == X) {
                init_data.add_vertex(Vec3f(target.x() - half_length, target.y(), target.z()));
                init_data.add_vertex(Vec3f(target.x() + half_length, target.y(), target.z()));
            }
            else if (i == Y) {
                init_data.add_vertex(Vec3f(target.x(), target.y() - half_length, target.z()));
                init_data.add_vertex(Vec3f(target.x(), target.y() + half_length, target.z()));
            }
            else {
                init_data.add_vertex(Vec3f(target.x(), target.y(), target.z() - half_length));
                init_data.add_vertex(Vec3f(target.x(), target.y(), target.z() + half_length));
            }

            // indices
            init_data.add_line(0, 1);

            m_camera_target.axis[i].init_from(std::move(init_data));
        }
    }

    GLShaderProgram* shader = wxGetApp().get_shader("flat");
    if (shader != nullptr) {
        shader->start_using();
        const Camera& camera = wxGetApp().plater()->get_camera();
        shader->set_uniform("view_model_matrix", camera.get_view_matrix());
        shader->set_uniform("projection_matrix", camera.get_projection_matrix());
        for (int i = 0; i < 3; ++i) {
            m_camera_target.axis[i].render();
        }
        shader->stop_using();
    }
}
#endif // ENABLE_SHOW_CAMERA_TARGET

void GLCanvas3D::_render_sla_slices()
{
    if (!m_use_clipping_planes || current_printer_technology() != ptSLA)
        return;

    const SLAPrint* print = this->sla_print();
    const PrintObjects& print_objects = print->objects();
    if (print_objects.empty())
        // nothing to render, return
        return;

    double clip_min_z = -m_clipping_planes[0].get_data()[3];
    double clip_max_z = m_clipping_planes[1].get_data()[3];
    for (unsigned int i = 0; i < (unsigned int)print_objects.size(); ++i) {
        const SLAPrintObject* obj = print_objects[i];

        if (!obj->is_step_done(slaposSliceSupports))
            continue;

        SlaCap::ObjectIdToModelsMap::iterator it_caps_bottom = m_sla_caps[0].triangles.find(i);
        SlaCap::ObjectIdToModelsMap::iterator it_caps_top = m_sla_caps[1].triangles.find(i);
        {
            if (it_caps_bottom == m_sla_caps[0].triangles.end())
                it_caps_bottom = m_sla_caps[0].triangles.emplace(i, SlaCap::Triangles()).first;
            if (!m_sla_caps[0].matches(clip_min_z)) {
                m_sla_caps[0].z = clip_min_z;
                it_caps_bottom->second.object.reset();
                it_caps_bottom->second.supports.reset();
            }
            if (it_caps_top == m_sla_caps[1].triangles.end())
                it_caps_top = m_sla_caps[1].triangles.emplace(i, SlaCap::Triangles()).first;
            if (!m_sla_caps[1].matches(clip_max_z)) {
                m_sla_caps[1].z = clip_max_z;
                it_caps_top->second.object.reset();
                it_caps_top->second.supports.reset();
            }
        }
        GLModel& bottom_obj_triangles = it_caps_bottom->second.object;
        GLModel& bottom_sup_triangles = it_caps_bottom->second.supports;
        GLModel& top_obj_triangles = it_caps_top->second.object;
        GLModel& top_sup_triangles = it_caps_top->second.supports;

        auto init_model = [](GLModel& model, const Pointf3s& triangles, const ColorRGBA& color) {
            GLModel::Geometry init_data;
            init_data.format = { GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3 };
            init_data.reserve_vertices(triangles.size());
            init_data.reserve_indices(triangles.size() / 3);
            init_data.color = color;

            unsigned int vertices_count = 0;
            for (const Vec3d& v : triangles) {
                init_data.add_vertex((Vec3f)v.cast<float>());
                ++vertices_count;
                if (vertices_count % 3 == 0) {
                    init_data.add_triangle(vertices_count - 3, vertices_count - 2, vertices_count - 1);
                }
            }

            if (!init_data.is_empty())
                model.init_from(std::move(init_data));
        };

        if ((!bottom_obj_triangles.is_initialized() || !bottom_sup_triangles.is_initialized() ||
            !top_obj_triangles.is_initialized() || !top_sup_triangles.is_initialized()) && !obj->get_slice_index().empty()) {
            double layer_height         = print->default_object_config().layer_height.value;
            double initial_layer_height = print->material_config().initial_layer_height.value;
            bool   left_handed          = obj->is_left_handed();

            coord_t key_zero = obj->get_slice_index().front().print_level();
            // Slice at the center of the slab starting at clip_min_z will be rendered for the lower plane.
            coord_t key_low  = coord_t((clip_min_z - initial_layer_height + layer_height) / SCALING_FACTOR) + key_zero;
            // Slice at the center of the slab ending at clip_max_z will be rendered for the upper plane.
            coord_t key_high = coord_t((clip_max_z - initial_layer_height) / SCALING_FACTOR) + key_zero;

            const SliceRecord& slice_low  = obj->closest_slice_to_print_level(key_low, coord_t(SCALED_EPSILON));
            const SliceRecord& slice_high = obj->closest_slice_to_print_level(key_high, coord_t(SCALED_EPSILON));

            // Offset to avoid OpenGL Z fighting between the object's horizontal surfaces and the triangluated surfaces of the cuts.
            double plane_shift_z = 0.002;

            if (slice_low.is_valid()) {
                const ExPolygons& obj_bottom = slice_low.get_slice(soModel);
                const ExPolygons& sup_bottom = slice_low.get_slice(soSupport);
                // calculate model bottom cap
                // calculate model bottom cap
                if (!bottom_obj_triangles.is_initialized() && !obj_bottom.empty())
                    init_model(bottom_obj_triangles, triangulate_expolygons_3d(obj_bottom, clip_min_z - plane_shift_z, !left_handed), { 1.0f, 0.37f, 0.0f, 1.0f });
                // calculate support bottom cap
                if (!bottom_sup_triangles.is_initialized() && !sup_bottom.empty())
                    init_model(bottom_sup_triangles, triangulate_expolygons_3d(sup_bottom, clip_min_z - plane_shift_z, !left_handed), { 1.0f, 0.0f, 0.37f, 1.0f });
            }

            if (slice_high.is_valid()) {
                const ExPolygons& obj_top = slice_high.get_slice(soModel);
                const ExPolygons& sup_top = slice_high.get_slice(soSupport);
                // calculate model top cap
                // calculate model top cap
                if (!top_obj_triangles.is_initialized() && !obj_top.empty())
                    init_model(top_obj_triangles, triangulate_expolygons_3d(obj_top, clip_max_z + plane_shift_z, left_handed), { 1.0f, 0.37f, 0.0f, 1.0f });
                // calculate support top cap
                if (!top_sup_triangles.is_initialized() && !sup_top.empty())
                    init_model(top_sup_triangles, triangulate_expolygons_3d(sup_top, clip_max_z + plane_shift_z, left_handed), { 1.0f, 0.0f, 0.37f, 1.0f });
            }
        }

        GLShaderProgram* shader = wxGetApp().get_shader("flat");
        if (shader != nullptr) {
            shader->start_using();

            for (const SLAPrintObject::Instance& inst : obj->instances()) {
                const Camera& camera = wxGetApp().plater()->get_camera();
                const Transform3d view_model_matrix = camera.get_view_matrix() *
                    Geometry::assemble_transform(Vec3d(unscale<double>(inst.shift.x()), unscale<double>(inst.shift.y()), 0.0),
                        inst.rotation * Vec3d::UnitZ(), Vec3d::Ones(),
                        obj->is_left_handed() ? Vec3d(-1.0f, 1.0f, 1.0f) : Vec3d::Ones());

                shader->set_uniform("view_model_matrix", view_model_matrix);
                shader->set_uniform("projection_matrix", camera.get_projection_matrix());

                bottom_obj_triangles.render();
                top_obj_triangles.render();
                bottom_sup_triangles.render();
                top_sup_triangles.render();

            }

            shader->stop_using();
        }
    }
}

void GLCanvas3D::_update_volumes_hover_state()
{
    for (GLVolume* v : m_volumes.volumes) {
        v->hover = GLVolume::HS_None;
    }

    if (m_hover_volume_idxs.empty())
        return;

    bool ctrl_pressed = Slic3r::GUI::get_key_state(WXK_CONTROL); // additive select/deselect
    bool shift_pressed = Slic3r::GUI::get_key_state(WXK_SHIFT);  // select by rectangle
    bool alt_pressed = Slic3r::GUI::get_key_state(WXK_ALT);      // deselect by rectangle

    if (alt_pressed && (shift_pressed || ctrl_pressed)) {
        // illegal combinations of keys
        m_hover_volume_idxs.clear();
        return;
    }

    bool selection_modifiers_only = m_selection.is_empty() || m_selection.is_any_modifier();

    bool hover_modifiers_only = true;
    for (int i : m_hover_volume_idxs) {
        if (!m_volumes.volumes[i]->is_modifier) {
            hover_modifiers_only = false;
            break;
        }
    }

    std::set<std::pair<int, int>> hover_instances;
    for (int i : m_hover_volume_idxs) {
        const GLVolume& v = *m_volumes.volumes[i];
        hover_instances.insert(std::make_pair(v.object_idx(), v.instance_idx()));
    }

    bool hover_from_single_instance = hover_instances.size() == 1;

    if (hover_modifiers_only && !hover_from_single_instance) {
        // do not allow to select volumes from different instances
        m_hover_volume_idxs.clear();
        return;
    }

    for (int i : m_hover_volume_idxs) {
        GLVolume& volume = *m_volumes.volumes[i];
        if (volume.hover != GLVolume::HS_None)
            continue;

        bool deselect = volume.selected && ((ctrl_pressed && !shift_pressed) || alt_pressed);
        // (volume->is_modifier && !selection_modifiers_only && !is_ctrl_pressed) -> allows hovering on selected modifiers belonging to selection of type Instance
        bool select = (!volume.selected || (volume.is_modifier && !selection_modifiers_only && !ctrl_pressed)) && !alt_pressed;

        if (select || deselect) {
            bool as_volume =
                volume.is_modifier && hover_from_single_instance && !ctrl_pressed &&
                (
                (!deselect) ||
                (deselect && !m_selection.is_single_full_instance() && (volume.object_idx() == m_selection.get_object_idx()) && (volume.instance_idx() == m_selection.get_instance_idx()))
                );

            if (as_volume)
                volume.hover = deselect ? GLVolume::HS_Deselect : GLVolume::HS_Select;
            else {
                int object_idx = volume.object_idx();
                int instance_idx = volume.instance_idx();

                for (GLVolume* v : m_volumes.volumes) {
                    if (v->object_idx() == object_idx && v->instance_idx() == instance_idx)
                        v->hover = deselect ? GLVolume::HS_Deselect : GLVolume::HS_Select;
                }
            }
        }
        else if (volume.selected)
            volume.hover = GLVolume::HS_Hover;
    }
}

void GLCanvas3D::_update_layers_editing_objects(bool rendering, int hover_object_idx)
{
    std::vector<int> object_idxs = this->is_layers_editing_enabled() ? this->get_layers_editing_object_idxs() : std::vector<int>();
    if (rendering)
        m_layers_editing.release_unselected_textures(*m_model, object_idxs);
    const int shown = m_layers_editing.choose_shown_object(*this, *m_model, object_idxs, hover_object_idx);
    m_layers_editing.select_object(*m_model, shown);
    object_idxs.erase(std::remove(object_idxs.begin(), object_idxs.end(), shown), object_idxs.end());
    m_layers_editing.set_other_objects(std::move(object_idxs));
}

void GLCanvas3D::_perform_layer_editing_action(wxMouseEvent* evt)
{
    int object_idx_selected = m_layers_editing.last_object_id;
    if (object_idx_selected == -1)
        return;

    // A volume is selected. Test, whether hovering over a layer thickness bar.
    if (evt != nullptr) {
        if (m_layers_editing.editing_on_object) {
            // Orca: Z under the cursor. Keep the last one when the cursor leaves the objects the stroke edits,
            // or is over one of their modifiers, which the band is not drawn on.
            const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
            const SceneRaycaster::HitResult hit = m_scene_raycaster.hit(Vec2d((double)evt->GetX(), (double)evt->GetY()),
                wxGetApp().plater()->get_camera(), &clipping_plane);
            if (hit.type == SceneRaycaster::EType::Volume && 0 <= hit.raycaster_id && hit.raycaster_id < (int)m_volumes.volumes.size()) {
                const GLVolume& hit_volume = *m_volumes.volumes[hit.raycaster_id];
                if (!hit_volume.is_modifier && m_layers_editing.is_painted_object(hit_volume.object_idx()))
                    m_layers_editing.last_z = std::min(hit.position.z(), m_layers_editing.object_max_z());
            }
        }
        else {
            const Rect& rect = LayersEditing::get_bar_rect_screen(*this);
            float b = rect.get_bottom();
            m_layers_editing.last_z = m_layers_editing.object_max_z() * (b - evt->GetY() - 1.0f) / (b - rect.get_top());
        }
        m_layers_editing.last_action =
            evt->ShiftDown() ? (evt->RightIsDown() ? LAYER_HEIGHT_EDIT_ACTION_SMOOTH : LAYER_HEIGHT_EDIT_ACTION_REDUCE) :
            (evt->RightIsDown() ? LAYER_HEIGHT_EDIT_ACTION_INCREASE : LAYER_HEIGHT_EDIT_ACTION_DECREASE);
    }

    m_layers_editing.adjust_layer_height_profile();
    _refresh_if_shown_on_screen();

    // Automatic action on mouse down with the same coordinate.
    _start_timer();
}

Vec3d GLCanvas3D::_mouse_to_3d(const Point& mouse_pos, float* z)
{
    if (m_canvas == nullptr)
        return Vec3d(DBL_MAX, DBL_MAX, DBL_MAX);

    if (z == nullptr) {
        const SceneRaycaster::HitResult hit = m_scene_raycaster.hit(mouse_pos.cast<double>(), wxGetApp().plater()->get_camera(), nullptr);
        return hit.is_valid() ? hit.position.cast<double>() : _mouse_to_bed_3d(mouse_pos);
    }
    else {
        const Camera& camera = wxGetApp().plater()->get_camera();
        const Vec4i32 viewport(camera.get_viewport().data());
        Vec3d out;
        igl::unproject(Vec3d(mouse_pos.x(), viewport[3] - mouse_pos.y(), *z), camera.get_view_matrix().matrix(), camera.get_projection_matrix().matrix(), viewport, out);
        return out;
    }
}

Vec3d GLCanvas3D::_mouse_to_bed_3d(const Point& mouse_pos)
{
    return mouse_ray(mouse_pos).intersect_plane(0.0);
}

ClippingPlane GLCanvas3D::_get_section_view_plane() const
{
    const SectionView& section_view = *m_section_view;
    if (section_view.ratio == 0.)
        return ClippingPlane::ClipsNothing();

    // The owner's objects, so Preview cuts where Prepare does.
    const GLCanvas3D& owner = section_view.owner != nullptr ? *section_view.owner : *this;
    BoundingBoxf3 box = owner.volumes_bounding_box(true);
    if (!box.defined)
        box = owner.volumes_bounding_box();
    // G-code without objects: its toolpaths, merged by corner as a flat box is undefined.
    if (!box.defined && m_gcode_viewer.has_data()) {
        box.merge(m_gcode_viewer.get_paths_bounding_box().min);
        box.merge(m_gcode_viewer.get_paths_bounding_box().max);
    }
    if (!box.defined)
        return ClippingPlane::ClipsNothing();

    // Sweeps the bounding sphere from the camera side (0) to the far side (1), as ObjectClipper does.
    const double radius = box.radius();
    return ClippingPlane(section_view.normal, section_view.normal.dot(box.center()) + radius - 2. * radius * section_view.ratio);
}

ClippingPlane GLCanvas3D::_get_volumes_clipping_plane() const
{
    const std::optional<ClippingPlane> gizmo_plane = m_gizmos.get_clipping_plane();
    return gizmo_plane.has_value() ? *gizmo_plane : _get_section_view_plane().inverted_normal();
}

ClippingPlane GLCanvas3D::get_raycaster_clipping_plane() const
{
    // Orca: Ignore the gizmo clipping plane when the active tool does not apply it, and
    // invert the result into the convention expected by SceneRaycaster.
    GLGizmoBase* current_gizmo = m_gizmos.get_current();
    return ((!current_gizmo || current_gizmo->apply_clipping_plane()) ? _get_volumes_clipping_plane() :
                                                                       ClippingPlane::ClipsNothing())
        .inverted_normal();
}

std::optional<Vec3d> GLCanvas3D::get_camera_orbit_target(ECameraNavigationType navigation_type) const
{
    // Orca: Centralize the pre-existing pivot rules so orbiting and pan fallback cannot
    // choose different reference depths for the same canvas and active tool.
    const BoundingBoxf3 plate_box = _current_plate_box();
    if (navigation_type == ECameraNavigationType::Gesture)
        return plate_box.defined ? std::make_optional(plate_box.center()) : std::nullopt;

    const GLGizmosManager::EType gizmo_type = m_gizmos.get_current_type();
    const bool use_scene_target = m_canvas_type == ECanvasType::CanvasAssembleView ||
        gizmo_type == GLGizmosManager::FdmSupports || gizmo_type == GLGizmosManager::Seam ||
        gizmo_type == GLGizmosManager::MmSegmentation || gizmo_type == GLGizmosManager::FuzzySkin || gizmo_type == GLGizmosManager::PaintedModifier;
    if (use_scene_target) {
        if (!m_selection.is_empty())
            return m_selection.get_bounding_box().center();

        // Orca: Preserve the world-origin fallback used by orbit in an empty scene.
        return volumes_bounding_box().center();
    }

    // Orca: Free-camera rotation uses Camera::m_target rather than a plate or selection pivot.
    if (wxGetApp().app_config->get_bool("use_free_camera"))
        return std::nullopt;

    Vec3d target = Vec3d::Zero();
    if (m_canvas_type == ECanvasType::CanvasPreview) {
        if (plate_box.defined)
            target = plate_box.center();
    } else if (!m_selection.is_empty()) {
        target = m_selection.get_bounding_box().center();
    } else {
        // Orca: Match regular mouse orbit: objects on the active plate, then the plate itself.
        BoundingBoxf3 bbox = volumes_bounding_box(true);
        if (!bbox.defined)
            bbox = plate_box;
        if (bbox.defined)
            target = bbox.center();
    }

    // Orca: Preserve the existing zero sentinel used by regular mouse orbit.
    return target.isZero() ? std::nullopt : std::make_optional(target);
}

bool GLCanvas3D::is_bed_visible() const
{
    if (m_canvas_type == ECanvasType::CanvasPreview)
        return m_render_preview;
    if (m_canvas_type != ECanvasType::CanvasView3D || !m_show_bed)
        return false;
    if (!m_main_toolbar.is_enabled())
        return true;

    // The painting gizmos clip the selected instance at the plate (see InstancesHider), so the bed
    // mesh would sit in front of the part below it. They draw the plate and its grid instead (see
    // _render_scene) and the below-plate part as a translucent ghost.
    return !_is_below_plate_view_active();
}

Vec3d GLCanvas3D::get_camera_pan_anchor(Camera& camera, ECameraNavigationType navigation_type,
    const Vec2d& screen_position) const
{
    // Orthographic panning has the same scale at every depth, so no raycast is needed.
    if (camera.get_type() != Camera::EType::Perspective)
        return camera.get_target();

    // Orca: Reject non-finite anchors and points behind the camera before their depth is
    // allowed to scale a perspective pan.
    const Vec3d camera_position = camera.get_position();
    const Vec3d camera_forward = camera.get_dir_forward();
    const auto is_valid_anchor = [&camera_position, &camera_forward](const Vec3d& anchor) {
        return anchor.allFinite() && (anchor - camera_position).dot(camera_forward) > EPSILON;
    };

    // Orca: Prefer the nearest visible bed or volume surface and exclude gizmos and
    // selected-volume picking priority from navigation depth selection.
    const ClippingPlane clipping_plane = get_raycaster_clipping_plane();
    const bool bed_visible = is_bed_visible();
    const SceneRaycaster::HitResult hit = m_scene_raycaster.hit(screen_position, camera, &clipping_plane,
        bed_visible ? SceneRaycaster::EHitMode::SceneOnly : SceneRaycaster::EHitMode::VolumesOnly);
    if (hit.is_valid()) {
        const Vec3d hit_position = hit.position.cast<double>();
        if (is_valid_anchor(hit_position))
            return hit_position;
    }

    // Orca: When the cursor is just outside the visible plate, use the point under it on the active
    // plate plane. Using the plate center here would give it a different perspective depth.
    PartPlate* current_plate = wxGetApp().plater()->get_partplate_list().get_curr_plate();
    // Orca: An almost edge-on perspective makes intersection depth extremely sensitive to
    // the cursor's vertical position. Use the stable orbit depth around horizontal views.
    static constexpr double min_plate_plane_forward_z = 0.05;
    if (bed_visible && std::abs(camera_forward.z()) >= min_plate_plane_forward_z &&
        current_plate != nullptr && current_plate->get_bounding_box().defined) {
        Vec3d ray_origin;
        Vec3d ray_direction;
        CameraUtils::ray_from_screen_pos(camera, screen_position, ray_origin, ray_direction);
        const double z_direction = ray_direction.z();
        if (ray_origin.allFinite() && ray_direction.allFinite() && std::abs(z_direction) > EPSILON) {
            const double plate_z = current_plate->get_bounding_box().center().z();
            const double distance = (plate_z - ray_origin.z()) / z_direction;
            const Vec3d plate_position = ray_origin + distance * ray_direction;
            const double eye_depth = (plate_position - camera_position).dot(camera_forward);
            if (distance >= 0.0 && is_valid_anchor(plate_position) &&
                eye_depth >= camera.get_near_z() && eye_depth <= camera.get_far_z())
                return plate_position;
        }
    }

    // Orca: Near-horizontal rays and points outside the scene depth use the orbit reference point.
    const std::optional<Vec3d> orbit_target = get_camera_orbit_target(navigation_type);
    return orbit_target.has_value() && is_valid_anchor(*orbit_target) ? *orbit_target : camera.get_target();
}

// While it looks like we can call
// this->reload_scene(true, true)
// the two functions are quite different:
// 1) This function only loads objects, for which the step slaposSliceSupports already finished. Therefore objects outside of the print bed never load.
// 2) This function loads object mesh with the relative scaling correction (the "relative_correction" parameter) was applied,
// 	  therefore the mesh may be slightly larger or smaller than the mesh shown in the 3D scene.
void GLCanvas3D::_load_sla_shells()
{
    const SLAPrint* print = this->sla_print();
    if (print->objects().empty())
        // nothing to render, return
        return;

    auto add_volume = [this](const SLAPrintObject &object, int volume_id, const SLAPrintObject::Instance& instance,
        const TriangleMesh& mesh, const ColorRGBA& color, bool outside_printer_detection_enabled) {
        m_volumes.volumes.emplace_back(new GLVolume(color));
        GLVolume& v = *m_volumes.volumes.back();
        v.model.init_from(mesh);
        v.shader_outside_printer_detection_enabled = outside_printer_detection_enabled;
        v.composite_id.volume_id = volume_id;
        v.set_instance_offset(unscale(instance.shift.x(), instance.shift.y(), 0.0));
        v.set_instance_rotation({ 0.0, 0.0, (double)instance.rotation });
        v.set_instance_mirror(X, object.is_left_handed() ? -1. : 1.);
        v.set_convex_hull(mesh.convex_hull_3d());
    };

    // adds objects' volumes
    for (const SLAPrintObject* obj : print->objects())
        if (obj->is_step_done(slaposSliceSupports)) {
            unsigned int initial_volumes_count = (unsigned int)m_volumes.volumes.size();
            for (const SLAPrintObject::Instance& instance : obj->instances()) {
                add_volume(*obj, 0, instance, obj->get_mesh_to_print(), GLVolume::MODEL_COLOR[0], true);
                // Set the extruder_id and volume_id to achieve the same color as in the 3D scene when
                // through the update_volumes_colors_by_extruder() call.
                m_volumes.volumes.back()->extruder_id = obj->model_object()->volumes.front()->extruder_id();
                if (obj->is_step_done(slaposSupportTree) && obj->has_mesh(slaposSupportTree))
                    add_volume(*obj, -int(slaposSupportTree), instance, obj->support_mesh(), GLVolume::SLA_SUPPORT_COLOR, true);
                if (obj->is_step_done(slaposPad) && obj->has_mesh(slaposPad))
                    add_volume(*obj, -int(slaposPad), instance, obj->pad_mesh(), GLVolume::SLA_PAD_COLOR, false);
            }
            double shift_z = obj->get_current_elevation();
            for (unsigned int i = initial_volumes_count; i < m_volumes.volumes.size(); ++ i) {
                // apply shift z
                m_volumes.volumes[i]->set_sla_shift_z(shift_z);
            }
        }

    update_volumes_colors_by_extruder();
}

void GLCanvas3D::_set_warning_notification_if_needed(EWarning warning)
{
    _set_current();
    bool show = false;
    if (!m_volumes.empty()) {
        show = _is_any_volume_outside();
        show &= m_gcode_viewer.has_data() && m_gcode_viewer.is_contained_in_bed() && m_gcode_viewer.m_conflict_result.has_value();
    } else {
        if (wxGetApp().is_editor()) {
            if (current_printer_technology() != ptSLA) {
                unsigned int max_z_layer = m_gcode_viewer.get_layers_z_range().back();
                if (warning == EWarning::ToolHeightOutside) // check if max z_layer height exceed max print height
                    // Belt printer with active post-gcode machine-frame transform: layer Z values
                    // live in the machine frame, not the build-volume frame, so the comparison
                    // against printable_height is meaningless.  Suppress the warning entirely.
                    show = m_gcode_viewer.has_data() && !m_gcode_viewer.is_machine_frame_transform_active()
                        && (m_gcode_viewer.get_layers_zs()[max_z_layer] - m_gcode_viewer.get_max_print_height() >= 1e-6);
                else if (warning == EWarning::ToolpathOutside) { // check if max x,y coords exceed bed area
                    show = m_gcode_viewer.has_data() && !m_gcode_viewer.is_contained_in_bed() &&
                           (m_gcode_viewer.get_max_print_height() -m_gcode_viewer.get_layers_zs()[max_z_layer] >= 1e-6);
                }
                else if (warning == EWarning::GCodeConflict)
                    show = m_gcode_viewer.has_data() && m_gcode_viewer.is_contained_in_bed() && m_gcode_viewer.m_conflict_result.has_value();
                else if (warning == EWarning::MultiExtruderPrintableError)
                    show = m_gcode_viewer.has_data() && (m_gcode_viewer.m_gcode_check_result.error_code & 1);
                else if (warning == EWarning::MultiExtruderHeightOutside)
                    show = m_gcode_viewer.has_data() && (m_gcode_viewer.m_gcode_check_result.error_code & (1 << 1));
                else if (warning == EWarning::FilamentUnPrintableOnFirstLayer)
                    show = m_gcode_viewer.has_data() && m_gcode_viewer.filament_printable_reuslt.has_value();
            }
        }
    }

    _set_warning_notification(warning, show);
}

void GLCanvas3D::_set_warning_notification(EWarning warning, bool state)
{
    // Skip on shutdown: Plater's pImpl is already freed, so get_notification_manager() would use-after-free.
    if (wxGetApp().is_closing())
        return;
    using NotificationLevel = NotificationManager::NotificationLevel;
    enum ErrorType{
        PLATER_WARNING,
        PLATER_ERROR,
        SLICING_SERIOUS_WARNING,
        SLICING_ERROR,
        SLICING_LIMIT_ERROR,
        SLICING_HEIGHT_OUTSIDE
    };
    const static std::vector<std::string> extruder_name_list= {_u8L("left nozzle"), _u8L("right nozzle")};  // in ui, we treat extruder as nozzle
    std::string text;
    ErrorType error = ErrorType::PLATER_WARNING;
    const ModelObject* conflictObj=nullptr;
    const ModelInstance* conflictInst=nullptr;
    switch (warning) {
    case EWarning::GCodeConflict: {
        static std::string prevConflictText;
        text  = prevConflictText;
        error = ErrorType::SLICING_SERIOUS_WARNING;
        if (!m_gcode_viewer.m_conflict_result) { break; }
        std::string objName1 = m_gcode_viewer.m_conflict_result.value()._objName1;
        std::string objName2 = m_gcode_viewer.m_conflict_result.value()._objName2;
        double      height   = m_gcode_viewer.m_conflict_result.value()._height;
        int         layer    = m_gcode_viewer.m_conflict_result.value().layer;
        const PrintInstance *inst2 = reinterpret_cast<const PrintInstance *>(m_gcode_viewer.m_conflict_result.value()._obj2);

        text = (boost::format(_u8L("Conflicts of G-code paths have been found at layer %d, Z = %.2lfmm. Please separate the conflicted objects farther (%s <-> %s).")) % layer %
                height % objName1 % objName2)
                   .str();
        prevConflictText        = text;
        
        if (inst2) {
            if (inst2->model_instance) conflictInst = inst2->model_instance;
            else if (inst2->print_object) conflictObj = inst2->print_object->model_object();
        }
        break;
    }
    case EWarning::ObjectOutside:      text = _u8L("An object is laid over the plate boundaries."); break;
    case EWarning::ToolHeightOutside:  text = _u8L("A G-code path goes beyond the max print height."); error = ErrorType::SLICING_ERROR; break;
    case EWarning::ToolpathOutside:    text = _u8L("A G-code path goes beyond plate boundaries."); error = ErrorType::SLICING_ERROR; break;
    case EWarning::TPUPrintableError: {
        text = _u8L("Not support printing 2 or more TPU filaments.");
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::FilamentPrintableError: {
        text  = filament_printable_error_msg.ToUTF8();
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::LeftExtruderPrintableError:
    case EWarning::RightExtruderPrintableError: {
        error = ErrorType::PLATER_ERROR;
        break;
    }
    case EWarning::MultiExtruderPrintableError: {
        for (auto error_iter = m_gcode_viewer.m_gcode_check_result.print_area_error_infos.begin(); error_iter != m_gcode_viewer.m_gcode_check_result.print_area_error_infos.end(); ++error_iter) {
            if (error_iter != m_gcode_viewer.m_gcode_check_result.print_area_error_infos.begin()) {
                text += "\n";
            }
            int extruder_id = error_iter->first + 1; // change extruder id to 1 based
            std::string filaments;
            std::vector<int> slice_error_object_idxs;
            for (size_t i = 0; i < error_iter->second.size(); ++i) {
                if (i > 0) {
                    filaments += ", ";
                }
                int filament_id = error_iter->second[i].first + 1; // change filament id to 1 based
                int object_label_id = error_iter->second[i].second;

                filaments += std::to_string(filament_id);
                for (int object_idx = 0; object_idx < (int) m_model->objects.size(); ++object_idx) {
                    const ModelObject *model_object = m_model->objects[object_idx];
                    for (int instance_idx = 0; instance_idx < (int) model_object->instances.size(); ++instance_idx) {
                        const ModelInstance *model_instance = model_object->instances[instance_idx];
                        auto                 expect_id      = model_instance->get_labeled_id();
                        if (object_label_id == expect_id) {
                            slice_error_object_idxs.emplace_back(object_idx);
                        }
                    }
                }
            }
            for (GLVolume *volume : m_gcode_viewer.m_shells.volumes.volumes) {
                for (auto obj_idx : slice_error_object_idxs) {
                    if (volume->object_idx() == obj_idx) {
                        volume->slice_error = true;
                        volume->selected    = true;
                    }
                }
            }
            std::string extruder_name;
            if(wxGetApp().preset_bundle->is_bbl_vendor()){
                extruder_name = extruder_name_list[extruder_id-1];
            }
            else{
                extruder_name += (boost::format(_u8L("Tool %d"))%extruder_id).str();
            }

            text += format(_L_PLURAL("Filament %1% is placed in the %2%, but the generated G-code path exceeds the printable range of the %2%.",
                                     "Filaments %1% are placed in the %2%, but the generated G-code path exceeds the printable range of the %2%.",
                                     error_iter->second.size()),
                           filaments, extruder_name);
        }
        error = ErrorType::SLICING_LIMIT_ERROR;
        break;
    }
    case EWarning::MultiExtruderHeightOutside: {
        for (auto error_iter = m_gcode_viewer.m_gcode_check_result.print_height_error_infos.begin(); error_iter != m_gcode_viewer.m_gcode_check_result.print_height_error_infos.end(); ++error_iter) {
            if (error_iter != m_gcode_viewer.m_gcode_check_result.print_height_error_infos.begin()) {
                text += "\n";
            }
            int              extruder_id = error_iter->first + 1; // change extruder id to 1 based
            std::set<int>    filament_ids;
            std::vector<int> slice_error_object_idxs;
            for (size_t i = 0; i < error_iter->second.size(); ++i) {
                int filament_id     = error_iter->second[i].first + 1; // change filament id to 1 based
                int object_label_id = error_iter->second[i].second;
                filament_ids.insert(filament_id);
                for (int object_idx = 0; object_idx < (int) m_model->objects.size(); ++object_idx) {
                    const ModelObject *model_object = m_model->objects[object_idx];
                    for (int instance_idx = 0; instance_idx < (int) model_object->instances.size(); ++instance_idx) {
                        const ModelInstance *model_instance = model_object->instances[instance_idx];
                        auto                 expect_id      = model_instance->get_labeled_id();
                        if (object_label_id == expect_id) {
                            slice_error_object_idxs.emplace_back(object_idx);
                        }
                    }
                }
            }

            std::string filaments;
            int         index = 0;
            for (auto filament_id : filament_ids) {
                if (index > 0) {
                    filaments += ", ";
                }
                filaments += std::to_string(filament_id);
                ++index;
            }

            for (GLVolume *volume : m_gcode_viewer.m_shells.volumes.volumes) {
                for (auto obj_idx : slice_error_object_idxs) {
                    if (volume->object_idx() == obj_idx) {
                        volume->slice_error = true;
                        volume->selected    = true;
                    }
                }
            }
            std::string extruder_name = extruder_name_list[extruder_id-1];
            text += format(_L_PLURAL("Filament %1% is placed in the %2%, but the generated G-code path exceeds the printable height of the %2%.",
                                     "Filaments %1% are placed in the %2%, but the generated G-code path exceeds the printable height of the %2%.",
                                     filament_ids.size()),
                           filaments, extruder_name);
        }
        if (!text.empty()) {
            text += "\n";
            text += _u8L("Open wiki for more information.");
        }
        error = ErrorType::SLICING_HEIGHT_OUTSIDE;
        break;
    }

    // BBS: remove _u8L() for SLA
    case EWarning::SlaSupportsOutside: text = ("SLA supports outside the print area were detected."); error = ErrorType::PLATER_ERROR; break;
    case EWarning::SomethingNotShown:  text = _u8L("Only the object being edited is visible."); break;
    case EWarning::ObjectClashed:
        error = ErrorType::PLATER_ERROR;
        break;
    case EWarning::ObjectLimited:
        text = get_object_limited_text();
        break;
    case EWarning::FilamentUnPrintableOnFirstLayer: {
        std::string             warning;
        const std::vector<int> &conflict_filament = m_gcode_viewer.filament_printable_reuslt.conflict_filament;
        auto                    iter              = conflict_filament.begin();
        for (int filament : conflict_filament) {
            warning += std::to_string(filament + 1);
            warning += " ";
        }
        text  = (boost::format(into_u8(_L_PLURAL("Filament %s cannot be printed directly on the surface of this plate.",
                                                 "Filaments %s cannot be printed directly on the surface of this plate.", conflict_filament.size()))) % warning).str();
        error = ErrorType::SLICING_ERROR;
        break;
    }
    case EWarning::MixUsePLAAndPETG:
        text = _u8L("PLA and PETG filaments detected in the mixture. Adjust parameters according to the Wiki to ensure print quality.");
        break;
    case EWarning::SingleExtruderMixedFilament:
        text = get_single_extruder_mixed_filament_warning_text();
        break;
    case EWarning::PrimeTowerOutside:
        text  = _u8L("The prime tower extends beyond the plate boundary.");
        break;
    case EWarning::NozzleFilamentIncompatible: {
        text = _u8L(get_nozzle_filament_incompatible_text());
        break;
    }
    case EWarning::MixtureFilamentIncompatible: {
        text = _u8L(get_filament_mixture_warning_text());
        break;
    }
    case EWarning::FlushingVolumeZero:
        text = _u8L("Partial flushing volume set to 0. Multi-color printing may cause color mixing in models. Please readjust flushing settings.");
        error = ErrorType::SLICING_ERROR;
        break;
    }
    //BBS: this may happened when exit the app, plater is null
    if (!wxGetApp().plater())
        return;
    auto& notification_manager = *wxGetApp().plater()->get_notification_manager();

    switch (error)
    {
    case PLATER_WARNING:
        if (warning == EWarning::MixUsePLAAndPETG) {
            if (state) {
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLMixUsePLAAndPETG, NotificationLevel::WarningNotificationLevel, text, _u8L("Click Wiki for help."),
                    [](wxEvtHandler*) {
                        std::string language = wxGetApp().app_config->get("language");
                        wxString    region = L"en";
                        if (language.find("zh") == 0)
                        	region = L"zh";
                        // Although this link looks like it's only for the H2D, its guidance is generic.
                        wxGetApp().open_browser_with_warning_dialog(wxString::Format(L"https://wiki.bambulab.com/%s/filament-acc/filament/h2d-pla-and-petg-mutual-support", region));
                        return false;
                    });
            }
            else
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLMixUsePLAAndPETG, NotificationLevel::WarningNotificationLevel);
        }
        else if (warning == EWarning::NozzleFilamentIncompatible){
            if(state){
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::WarningNotificationLevel, text);
            }
            else{
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLNozzleFilamentIncompatible, NotificationLevel::WarningNotificationLevel);
            }
        }
        else if (warning == EWarning::SingleExtruderMixedFilament) {
            // Close by type: check_single_extruder_mixed_filament_risk() clears the shared text
            // buffer on every call, so a close-by-text would miss once the risk is gone.
            if (state)
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLSingleExtruderMixedFilamentRisk, NotificationLevel::WarningNotificationLevel, text);
            else
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLSingleExtruderMixedFilamentRisk, NotificationLevel::WarningNotificationLevel);
        }
        else {
            if (state)
                notification_manager.push_plater_warning_notification(text);
            else
                notification_manager.close_plater_warning_notification(text);
        }
        break;
    case PLATER_ERROR:
        if (warning == EWarning::LeftExtruderPrintableError) {
            if (state) {
                if (auto left_str = get_left_extruder_unprintable_text(); !left_str.empty())
                    notification_manager.bbl_show_filament_map_invalid_notification_before_slice(NotificationType::LeftExtruderUnprintableError, left_str);
            }
            else {
                notification_manager.bbl_close_filament_map_invalid_notification_before_slice(NotificationType::LeftExtruderUnprintableError);
            }
        }
        else if (warning == EWarning::RightExtruderPrintableError) {
            if (state) {
                if (auto right_str = get_right_extruder_unprintable_text(); !right_str.empty())
                    notification_manager.bbl_show_filament_map_invalid_notification_before_slice(NotificationType::RightExtruderUnprintableError, right_str);
            }
            else {
                notification_manager.bbl_close_filament_map_invalid_notification_before_slice(NotificationType::RightExtruderUnprintableError);
            }
        }
        else if (warning == EWarning::ObjectClashed) {
            auto str = get_object_clashed_text();
            if(state){
                if (!str.empty())
                    notification_manager.push_plater_error_notification(str);
            }
            else{
                notification_manager.close_plater_error_notification(str);
            }
        }
        else {
            if (state)
                notification_manager.push_plater_error_notification(text);
            else
                notification_manager.close_plater_error_notification(text);
        }
        break;
    case SLICING_SERIOUS_WARNING:
        if (state) {
            if (conflictInst) {
                notification_manager.push_slicing_serious_warning_notification(text, std::vector<ModelInstance const*>{conflictInst});
            } else {
                notification_manager.push_slicing_serious_warning_notification(text, conflictObj ? std::vector<ModelObject const*>{conflictObj} : std::vector<ModelObject const*>{});
            }
        }
        else
            notification_manager.close_slicing_serious_warning_notification(text);
        break;
    case SLICING_ERROR:
        if (warning == EWarning::FilamentUnPrintableOnFirstLayer) {
            if (state) {
                notification_manager.bbl_show_bed_filament_incompatible_notification(text);
            }
            else {
                notification_manager.bbl_close_bed_filament_incompatible_notification();
            }
        }
        if (warning == EWarning::FilamentPrintableError) {
            if (state){
                auto callback = [](wxEvtHandler*) {
                    auto plater = wxGetApp().plater();
                    auto partplate = plater->get_partplate_list().get_curr_plate();
                    try_pop_up_before_slice(false, plater, partplate, true); // ignore the return value
                    return false;
                };
                // Only Bambu printers can regroup; without the link the callback is unreachable.
                const std::string regroup = wxGetApp().preset_bundle->is_bbl_vendor() ? _u8L("Click here to regroup") : "";
                notification_manager.push_slicing_customize_error_notification(NotificationType::BBLFilamentPrintableError, NotificationLevel::ErrorNotificationLevel, text,  regroup, callback);
            }
            else
                notification_manager.close_slicing_customize_error_notification(NotificationType::BBLFilamentPrintableError, NotificationLevel::ErrorNotificationLevel);
        }
        else if (warning == EWarning::FlushingVolumeZero) {
            if (state) {
                auto callback = [](wxEvtHandler *) {
                    auto                              plater              = wxGetApp().plater();
                    const wxEventTypeTag<SimpleEvent> EVT_SCHEDULE_BACKGROUND_PROCESS(wxNewEventType());
                    open_flushing_dialog(plater, SimpleEvent(EVT_SCHEDULE_BACKGROUND_PROCESS, plater));
                    plater->get_view3D_canvas3D()->reload_scene(true);
                    return false;
                };
                notification_manager.push_flushing_volume_error_notification(NotificationType::BBLFlushingVolumeZero, NotificationLevel::WarningNotificationLevel, text, _u8L("Flushing Volume"), callback);
            } else
                notification_manager.close_flushing_volume_error_notification(NotificationType::BBLFlushingVolumeZero, NotificationLevel::WarningNotificationLevel);
        }
        else {
            if (state)
                notification_manager.push_slicing_error_notification(text, conflictObj ? std::vector<ModelObject const*>{conflictObj} : std::vector<ModelObject const*>{});
            else
                notification_manager.close_slicing_error_notification(text);
        }
        break;
    case SLICING_LIMIT_ERROR:
        if (state)
            notification_manager.bbl_show_filament_map_invalid_notification_after_slice(NotificationType::BBLSliceLimitError, text);
        else
            notification_manager.bbl_close_filament_map_invalid_notification_after_slice(NotificationType::BBLSliceLimitError);
        break;
    case SLICING_HEIGHT_OUTSIDE:
        if (state)
            notification_manager.push_slicing_customize_error_notification(NotificationType::BBLSliceMultiExtruderHeightOutside, NotificationLevel::ErrorNotificationLevel, text);
        else
            notification_manager.close_slicing_customize_error_notification(NotificationType::BBLSliceMultiExtruderHeightOutside, NotificationLevel::ErrorNotificationLevel);
        break;
    default:
        break;
    }
}

bool GLCanvas3D::is_flushing_matrix_error() {

    // Flushing volumes only apply to single-extruder multi-material (SEMM) and BBL printers
    if (!Sidebar::should_show_SEMM_buttons())
        return false;

    std::vector<int> plate_extruders = wxGetApp().plater()->get_partplate_list().get_curr_plate()->get_extruders(true);
    if (plate_extruders.size() < 2)
        return false;

    const auto                &project_config = wxGetApp().preset_bundle->project_config;
    const std::vector<double> &config_matrix  = (project_config.option<ConfigOptionFloats>("flush_volumes_matrix"))->values;
    const std::vector<double> &config_multiplier = (project_config.option<ConfigOptionFloats>("flush_multiplier"))->values;
    return has_zero_flush_volume_for_used_filaments(config_matrix, config_multiplier, plate_extruders);
}

bool GLCanvas3D::_is_any_volume_outside() const
{
    for (const GLVolume* volume : m_volumes.volumes) {
        if (volume != nullptr && volume->is_outside)
            return true;
    }

    return false;
}

void GLCanvas3D::_update_selection_from_hover()
{
    bool ctrl_pressed = Slic3r::GUI::get_key_state(WXK_CONTROL);

    if (m_hover_volume_idxs.empty()) {
        // As below for a rectangle that leaves nothing selected: close the gizmos and update the object list.
        if (!ctrl_pressed && (m_rectangle_selection.get_state() == GLSelectionRectangle::Select))
            deselect_all();

        return;
    }

    GLSelectionRectangle::EState state = m_rectangle_selection.get_state();

    bool hover_modifiers_only = true;
    for (int i : m_hover_volume_idxs) {
        if (!m_volumes.volumes[i]->is_modifier) {
            hover_modifiers_only = false;
            break;
        }
    }

    bool selection_changed = false;
    if (state == GLSelectionRectangle::Select) {
        bool contains_all = true;
        for (int i : m_hover_volume_idxs) {
            if (!m_selection.contains_volume((unsigned int)i)) {
                contains_all = false;
                break;
            }
        }

        // the selection is going to be modified (Add)
        if (!contains_all) {
            wxGetApp().plater()->take_snapshot(std::string("Select by rectangle"), UndoRedo::SnapshotType::Selection);
            selection_changed = true;
        }
    }
    else {
        bool contains_any = false;
        for (int i : m_hover_volume_idxs) {
            if (m_selection.contains_volume((unsigned int)i)) {
                contains_any = true;
                break;
            }
        }

        // the selection is going to be modified (Remove)
        if (contains_any) {
            wxGetApp().plater()->take_snapshot(std::string("Unselect by rectangle"), UndoRedo::SnapshotType::Selection);
            selection_changed = true;
        }
    }

    if (!selection_changed)
        return;

    Plater::SuppressSnapshots suppress(wxGetApp().plater());

    if ((state == GLSelectionRectangle::Select) && !ctrl_pressed)
        m_selection.clear();

    for (int i : m_hover_volume_idxs) {
        if (state == GLSelectionRectangle::Select) {
            if (hover_modifiers_only) {
                const GLVolume& v = *m_volumes.volumes[i];
                m_selection.add_volume(v.object_idx(), v.volume_idx(), v.instance_idx(), false);
            }
            else
                m_selection.add(i, false);
        }
        else
            m_selection.remove(i);
    }

    if (m_selection.is_empty())
        m_gizmos.reset_all_states();
    else
        m_gizmos.refresh_on_off_state();

    m_gizmos.update_data();
    post_event(SimpleEvent(EVT_GLCANVAS_OBJECT_SELECT));
    m_dirty = true;
}

bool GLCanvas3D::_deactivate_arrange_menu()
{
    if (m_main_toolbar.is_item_pressed("arrange")) {
        m_main_toolbar.force_right_action(m_main_toolbar.get_item_id("arrange"), *this);
        return true;
    }

    return false;
}

//BBS: add deactivate orient menu
bool GLCanvas3D::_deactivate_orient_menu()
{
    if (m_main_toolbar.is_item_pressed("orient")) {
        m_main_toolbar.force_right_action(m_main_toolbar.get_item_id("orient"), *this);
        return true;
    }

    return false;
}

//BBS: add deactivate layersediting menu
bool GLCanvas3D::_deactivate_layersediting_menu()
{
    if (m_main_toolbar.is_item_pressed("layersediting")) {
        m_main_toolbar.force_left_action(m_main_toolbar.get_item_id("layersediting"), *this);
        return true;
    }

    return false;
}

bool GLCanvas3D::_deactivate_collapse_toolbar_items()
{
    GLToolbar& collapse_toolbar = this->collapse_toolbar();
    if (collapse_toolbar.is_item_pressed("print")) {
        collapse_toolbar.force_left_action(collapse_toolbar.get_item_id("print"), *this);
        return true;
    }

    return false;
}

void GLCanvas3D::highlight_toolbar_item(const std::string& item_name)
{
    GLToolbarItem* item = m_main_toolbar.get_item(item_name);
    if (!item || !item->is_visible())
        return;
    m_toolbar_highlighter.init(item, this);
}

void GLCanvas3D::highlight_gizmo(const std::string& gizmo_name)
{
    GLGizmosManager::EType gizmo = m_gizmos.get_gizmo_from_name(gizmo_name);
    if(gizmo == GLGizmosManager::EType::Undefined)
        return;
    m_gizmo_highlighter.init(&m_gizmos, gizmo, this);
}

const Print* GLCanvas3D::fff_print() const
{
    return (m_process == nullptr) ? nullptr : m_process->fff_print();
}

const SLAPrint* GLCanvas3D::sla_print() const
{
    return (m_process == nullptr) ? nullptr : m_process->sla_print();
}

void GLCanvas3D::WipeTowerInfo::apply_wipe_tower(Vec2d pos, double rot) const
{
    // BBS: add partplate logic
    DynamicConfig& proj_cfg = wxGetApp().preset_bundle->project_config;
    Vec3d plate_origin = wxGetApp().plater()->get_partplate_list().get_plate(m_plate_idx)->get_origin();
    ConfigOptionFloat wipe_tower_x(pos(X) - plate_origin(0));
    ConfigOptionFloat wipe_tower_y(pos(Y) - plate_origin(1));

    ConfigOptionFloats* wipe_tower_x_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_x", true);
    ConfigOptionFloats* wipe_tower_y_opt = proj_cfg.option<ConfigOptionFloats>("wipe_tower_y", true);
    wipe_tower_x_opt->set_at(&wipe_tower_x, m_plate_idx, 0);
    wipe_tower_y_opt->set_at(&wipe_tower_y, m_plate_idx, 0);

    //q->update();
}

void GLCanvas3D::RenderTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), RenderTimerEvent( EVT_GLCANVAS_RENDER_TIMER, *this));
}

void GLCanvas3D::ToolbarHighlighterTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), ToolbarHighlighterTimerEvent(EVT_GLCANVAS_TOOLBAR_HIGHLIGHTER_TIMER, *this));
}

void GLCanvas3D::GizmoHighlighterTimer::Notify()
{
    wxPostEvent((wxEvtHandler*)GetOwner(), GizmoHighlighterTimerEvent(EVT_GLCANVAS_GIZMO_HIGHLIGHTER_TIMER, *this));
}

void GLCanvas3D::ToolbarHighlighter::init(GLToolbarItem* toolbar_item, GLCanvas3D* canvas)
{
    if (m_timer.IsRunning())
        invalidate();
    if (!toolbar_item || !canvas)
        return;

    m_timer.Start(300, false);

    m_toolbar_item = toolbar_item;
    m_canvas       = canvas;
}

void GLCanvas3D::ToolbarHighlighter::invalidate()
{
    m_timer.Stop();

    if (m_toolbar_item)
        m_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::NotHighlighted);

    m_toolbar_item = nullptr;
    m_blink_counter = 0;
    m_render_arrow = false;
}

void GLCanvas3D::ToolbarHighlighter::blink()
{
    if (m_toolbar_item) {
        char state = m_toolbar_item->get_highlight();
        if (state != (char)GLToolbarItem::EHighlightState::HighlightedShown)
            m_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::HighlightedShown);
        else
            m_toolbar_item->set_highlight(GLToolbarItem::EHighlightState::HighlightedHidden);

        m_render_arrow = !m_render_arrow;
        m_canvas->set_as_dirty();
    }
    else
        invalidate();

    if ((++m_blink_counter) >= 11)
        invalidate();
}

void GLCanvas3D::GizmoHighlighter::init(GLGizmosManager* manager, GLGizmosManager::EType gizmo, GLCanvas3D* canvas)
{
    if (m_timer.IsRunning())
        invalidate();
    if (!gizmo || !canvas)
        return;

    m_timer.Start(300, false);

    m_gizmo_manager = manager;
    m_gizmo_type    = gizmo;
    m_canvas        = canvas;
}

void GLCanvas3D::GizmoHighlighter::invalidate()
{
    m_timer.Stop();

    if (m_gizmo_manager) {
        m_gizmo_manager->set_highlight(GLGizmosManager::EType::Undefined, false);
    }
    m_gizmo_manager = nullptr;
    m_gizmo_type = GLGizmosManager::EType::Undefined;
    m_blink_counter = 0;
    m_render_arrow = false;
}

void GLCanvas3D::GizmoHighlighter::blink()
{
    if (m_gizmo_manager) {
        if (m_blink_counter % 2 == 0)
            m_gizmo_manager->set_highlight(m_gizmo_type, true);
        else
            m_gizmo_manager->set_highlight(m_gizmo_type, false);

        m_render_arrow = !m_render_arrow;
        m_canvas->set_as_dirty();
    }
    else
        invalidate();

    if ((++m_blink_counter) >= 11)
        invalidate();
}

const ModelVolume *get_model_volume(const GLVolume &v, const Model &model)
{
    const ModelVolume * ret = nullptr;

    if (v.object_idx() < (int)model.objects.size()) {
        const ModelObject *obj = model.objects[v.object_idx()];
        if (v.volume_idx() < (int)obj->volumes.size())
            ret = obj->volumes[v.volume_idx()];
    }

    return ret;
}

ModelVolume *get_model_volume(const ObjectID &volume_id, const ModelObjectPtrs &objects)
{
    for (const ModelObject *obj : objects)
        for (ModelVolume *vol : obj->volumes)
            if (vol->id() == volume_id)
                return vol;
    return nullptr;
}

ModelVolume *get_model_volume(const GLVolume &v, const ModelObject& object) {
    if (v.volume_idx() < 0)
        return nullptr;

    size_t volume_idx = static_cast<size_t>(v.volume_idx());
    if (volume_idx >= object.volumes.size())
        return nullptr;

    return object.volumes[volume_idx];
}

ModelVolume *get_model_volume(const GLVolume &v, const ModelObjectPtrs &objects)
{
    if (v.object_idx() < 0)
        return nullptr;
    size_t objext_idx = static_cast<size_t>(v.object_idx());
    if (objext_idx >= objects.size())
        return nullptr;
    if (objects[objext_idx] == nullptr)
        return nullptr;
    return get_model_volume(v, *objects[objext_idx]);
}

GLVolume *get_first_hovered_gl_volume(const GLCanvas3D &canvas) {
    int hovered_id_signed = canvas.get_first_hover_volume_idx();
    if (hovered_id_signed < 0)
        return nullptr;

    size_t hovered_id = static_cast<size_t>(hovered_id_signed);
    const GLVolumePtrs &volumes = canvas.get_volumes().volumes;
    if (hovered_id >= volumes.size())
        return nullptr;

    return volumes[hovered_id];
}

GLVolume *get_selected_gl_volume(const GLCanvas3D &canvas) {
    const GLVolume *gl_volume = get_selected_gl_volume(canvas.get_selection());
    if (gl_volume == nullptr)
        return nullptr;

    const GLVolumePtrs &gl_volumes = canvas.get_volumes().volumes;
    for (GLVolume *v : gl_volumes)
        if (v->composite_id == gl_volume->composite_id)
            return v;
    return nullptr;
}

ModelObject *get_model_object(const GLVolume &gl_volume, const Model &model) {
    return get_model_object(gl_volume, model.objects);
}

ModelObject *get_model_object(const GLVolume &gl_volume, const ModelObjectPtrs &objects) {
    if (gl_volume.object_idx() < 0)
        return nullptr;
    size_t objext_idx = static_cast<size_t>(gl_volume.object_idx());
    if (objext_idx >= objects.size())
        return nullptr;
    return objects[objext_idx];
}

ModelInstance *get_model_instance(const GLVolume &gl_volume, const Model& model) {
    return get_model_instance(gl_volume, model.objects);
}

ModelInstance *get_model_instance(const GLVolume &gl_volume, const ModelObjectPtrs &objects) {
    if (gl_volume.instance_idx() < 0)
        return nullptr;
    ModelObject *object = get_model_object(gl_volume, objects);
    return get_model_instance(gl_volume, *object);
}

ModelInstance *get_model_instance(const GLVolume &gl_volume, const ModelObject &object) {
    if (gl_volume.instance_idx() < 0)
        return nullptr;
    size_t instance_idx = static_cast<size_t>(gl_volume.instance_idx());
    if (instance_idx >= object.instances.size())
        return nullptr;
    return object.instances[instance_idx];
}

} // namespace GUI
} // namespace Slic3r
