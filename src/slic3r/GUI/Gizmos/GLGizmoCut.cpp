#include "GLGizmoCut.hpp"
#include "slic3r/GUI/SyntheticInput.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/GUI_Colors.hpp"

#include <cmath>
#include <cstddef>
#include <Standard_Real.hxx>
#include <cereal/archives/binary.hpp>
#include <cassert>
#include <cstdlib>
#include <exception>
#include <functional>
#include <Eigen/Geometry>
#include <boost/log/trivial.hpp>
#include <glad/gl.h>

#include <algorithm>
#include "libslic3r/Color.hpp"
#include "libslic3r/libslic3r.h"
#include <string>
#include "slic3r/GUI/GLModel.hpp"
#include "libslic3r/Point.hpp"
#include <utility>
#include "slic3r/GUI/Gizmos/GLGizmoBase.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Geometry.hpp"
#include <wx/intl.h>
#include <imgui.h>
#include <vector>
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/SceneRaycaster.hpp"
#include <memory>
#include <optional>
#include "slic3r/GUI/3DScene.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Line.hpp"
#include <wx/string.h>
#include <wx/utils.h>
#include "libslic3r/TriangleMesh.hpp"
#include "slic3r/GUI/MeshUtils.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/AABBMesh.hpp"
#include <wx/busycursor.h>
#include <sstream>
#include <ios>
#include <iomanip>
#include "libslic3r/ObjectID.hpp"
#include <wx/debug.h>
#include "libslic3r/Utils.hpp"
#include "libslic3r/enum_bitmask.hpp"
#include "slic3r/GUI/Widgets/ProgressDialog.hpp"
#include "slic3r/GUI/Jobs/Job.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/progdlg.h>
#include "slic3r/GUI/Gizmos/GLGizmosCommon.hpp"

#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Shortcuts.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/Gizmos/GizmoObjectManipulation.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/UndoRedo.hpp"
#include "libslic3r/AppConfig.hpp"
#include "GLGizmoUtils.hpp"

#include "imgui/imgui_internal.h"
#include "slic3r/GUI/MsgDialog.hpp"
#include "FixModelByCgal.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/GLSelectionRectangle.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include <wx/glcanvas.h>
#include "slic3r/GUI/NotificationManager.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PathCut.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <limits>
#include <optional>
#include <tuple>
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Selection.hpp"
#include <wx/defs.h>

namespace Slic3r {
namespace GUI {

static const ColorRGBA GRABBER_COLOR = ColorRGBA::YELLOW();
// ORCA: part colors follow the color set
static const ColorRGBA& upper_part_color() { return ui_colors().cut_pair[0]; }
static const ColorRGBA& lower_part_color() { return ui_colors().cut_pair[1]; }
static const ColorRGBA MODIFIER_COLOR   = ColorRGBA(0.75f, 0.75f, 0.75f, 0.5f);

// connector colors
static const ColorRGBA PLAG_COLOR           = ColorRGBA::YELLOW();
static const ColorRGBA DOWEL_COLOR          = ColorRGBA::DARK_YELLOW();
static const ColorRGBA HOVERED_PLAG_COLOR   = ColorRGBA::CYAN();
static const ColorRGBA HOVERED_DOWEL_COLOR  = ColorRGBA(0.0f, 0.5f, 0.5f, 1.0f);
static const ColorRGBA SELECTED_PLAG_COLOR  = ColorRGBA::GRAY();
static const ColorRGBA SELECTED_DOWEL_COLOR = ColorRGBA::DARK_GRAY();
static const ColorRGBA CONNECTOR_DEF_COLOR  = ColorRGBA(1.0f, 1.0f, 1.0f, 0.5f);
static const ColorRGBA CONNECTOR_ERR_COLOR  = ColorRGBA(1.0f, 0.3f, 0.3f, 0.5f);
static const ColorRGBA HOVERED_ERR_COLOR    = ColorRGBA(1.0f, 0.3f, 0.3f, 1.0f);

static const ColorRGBA CUT_PLANE_DEF_COLOR  = ColorRGBA(0.9f, 0.9f, 0.9f, 0.5f);
static const ColorRGBA CUT_PLANE_ERR_COLOR  = ColorRGBA(1.0f, 0.3f, 0.3f, 0.5f); // ORCA: darker red, also visible with red-green colorblindness

const unsigned int AngleResolution = 64;
const unsigned int ScaleStepsCount = 72;
const float ScaleStepRad = 2.0f * float(PI) / ScaleStepsCount;
const unsigned int ScaleLongEvery = 2;
const float ScaleLongTooth = 0.1f; // in percent of radius
const unsigned int SnapRegionsCount = 8;

const float         UndefFloat = -999.f;
const std::string   UndefLabel = " ";

using namespace Geometry;

// Generates mesh for a line
static GLModel::Geometry its_make_line(Vec3f beg_pos, Vec3f end_pos)
{
    GLModel::Geometry init_data;
    init_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3 };
    init_data.reserve_vertices(2);
    init_data.reserve_indices(2);

    // vertices
    init_data.add_vertex(beg_pos);
    init_data.add_vertex(end_pos);

    // indices
    init_data.add_line(0, 1);
    return init_data;
}

//! -- #ysFIXME those functions bodies are ported from GizmoRotation
// Generates mesh for a circle 
static void init_from_circle(GLModel& model, double radius)
{
    GLModel::Geometry init_data;
    init_data.format = { GLModel::Geometry::EPrimitiveType::LineLoop, GLModel::Geometry::EVertexLayout::P3 };
    init_data.reserve_vertices(ScaleStepsCount);
    init_data.reserve_indices(ScaleStepsCount);

    // vertices + indices
    for (unsigned int i = 0; i < ScaleStepsCount; ++i) {
        const float angle = float(i * ScaleStepRad);
        init_data.add_vertex(Vec3f(::cos(angle) * float(radius), ::sin(angle) * float(radius), 0.0f));
        init_data.add_index(i);
    }

    model.init_from(std::move(init_data));
    model.set_color(ColorRGBA::WHITE());
}

// Generates mesh for a scale
static void init_from_scale(GLModel& model, double radius)
{
    const float out_radius_long  = float(radius) * (1.0f + ScaleLongTooth);
    const float out_radius_short = float(radius) * (1.0f + 0.5f * ScaleLongTooth);

    GLModel::Geometry init_data;
    init_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3 };
    init_data.reserve_vertices(2 * ScaleStepsCount);
    init_data.reserve_indices(2 * ScaleStepsCount);

    // vertices + indices
    for (unsigned int i = 0; i < ScaleStepsCount; ++i) {
        const float angle = float(i * ScaleStepRad);
        const float cosa = ::cos(angle);
        const float sina = ::sin(angle);
        const float in_x = cosa * float(radius);
        const float in_y = sina * float(radius);
        const float out_x = (i % ScaleLongEvery == 0) ? cosa * out_radius_long : cosa * out_radius_short;
        const float out_y = (i % ScaleLongEvery == 0) ? sina * out_radius_long : sina * out_radius_short;

        // vertices
        init_data.add_vertex(Vec3f(in_x, in_y, 0.0f));
        init_data.add_vertex(Vec3f(out_x, out_y, 0.0f));

        // indices
        init_data.add_line(i * 2, i * 2 + 1);
    }

    model.init_from(std::move(init_data));
    model.set_color(ColorRGBA::WHITE());
}

// Generates mesh for a snap_radii
static void init_from_snap_radii(GLModel& model, double radius)
{
    const float step = 2.0f * float(PI) / float(SnapRegionsCount);
    const float in_radius = float(radius) / 3.0f;
    const float out_radius = 2.0f * in_radius;

    GLModel::Geometry init_data;
    init_data.format = { GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3 };
    init_data.reserve_vertices(2 * ScaleStepsCount);
    init_data.reserve_indices(2 * ScaleStepsCount);

    // vertices + indices
    for (unsigned int i = 0; i < ScaleStepsCount; ++i) {
        const float angle = float(i) * step;
        const float cosa = ::cos(angle);
        const float sina = ::sin(angle);
        const float in_x = cosa * in_radius;
        const float in_y = sina * in_radius;
        const float out_x = cosa * out_radius;
        const float out_y = sina * out_radius;

        // vertices
        init_data.add_vertex(Vec3f(in_x, in_y, 0.0f));
        init_data.add_vertex(Vec3f(out_x, out_y, 0.0f));

        // indices
        init_data.add_line(i * 2, i * 2 + 1);
    }

    model.init_from(std::move(init_data));
    model.set_color(ColorRGBA::WHITE());
}

// Generates mesh for a angle_arc
static void init_from_angle_arc(GLModel& model, double angle, double radius)
{
    model.reset();

    const float step_angle = float(angle) / float(AngleResolution);
    const float ex_radius = float(radius);

    GLModel::Geometry init_data;
    init_data.format = { GLModel::Geometry::EPrimitiveType::LineStrip, GLModel::Geometry::EVertexLayout::P3 };
    init_data.reserve_vertices(1 + AngleResolution);
    init_data.reserve_indices(1 + AngleResolution);

    // vertices + indices
    for (unsigned int i = 0; i <= AngleResolution; ++i) {
        const float angle = float(i) * step_angle;
        init_data.add_vertex(Vec3f(::cos(angle) * ex_radius, ::sin(angle) * ex_radius, 0.0f));
        init_data.add_index(i);
    }

    model.init_from(std::move(init_data));
}

// Curve mode: the object is cut along a path picked on it from one view instead of a plane (see
// docs/HLSD/path-cut.md). It works on points picked on the mesh, not on the cut plane the rest of this tool
// is built around, so it has its own state, mouse handling and window; the Cut tool hands them over to it
// while it is in Curve mode. The cut runs as a job on the Plater's UI job worker, is shown with the pieces
// apart, and replaces the object only when the user performs it.
struct CurveCutJob;

class GLGizmoCut3D::Curve
{
public:
    explicit Curve(GLGizmoCut3D &cut) : m_cut(cut), m_parent(cut.m_parent) {}

    void               start_over(); // switched on or off: the points, a preview and a cut running are dropped
    bool               on_mouse(const wxMouseEvent &mouse_event);
    bool               on_key(SLAGizmoEventType action); // Enter: preview, Esc: back to editing
    void               render();
    void               render_input_window(float x, float y, float bottom_limit);
    CommonGizmosDataID requirements() const;

private:
    enum class Sweep : int { View = 0, Level = 1, Vertical = 2, Custom = 3 };
    struct Limit { bool on{false}; float mm{3.f}; };

    bool                raycast(const Vec2d &mouse_pos, Vec3d &hit_world) const;
    void                add_point(const Vec3d &hit);
    void                reset_path();
    void                reset_settings();
    Vec3d               sweep_dir() const;
    PathCut::ViewLimits view_limits() const;
    void                rebuild_preview();
    void                start_cut();
    void                cut_done(const std::shared_ptr<CurveCutJob> &job);
    void                apply_cut();
    void                clear_pending();
    void                show_object(bool show);
    void                set_message(const std::string &text, bool error);
    bool                previewing() const { return m_pending != nullptr; }

    GLGizmoCut3D &m_cut;
    GLCanvas3D   &m_parent;

    std::vector<Vec3d> m_points;                     // picked points, world coordinates
    const ModelObject *m_object{nullptr};            // object they were picked on
    Transform3d        m_inst_matrix{Transform3d::Identity()}; // its instance then
    Vec3d              m_view_dir{Vec3d::UnitY()};   // locked at the first point
    Sweep              m_sweep{Sweep::View};         // direction the path is swept along
    float              m_turn{0.f}, m_tilt{0.f};     // Sweep::Custom: around the vertical axis / below horizontal [deg]
    float              m_kerf{0.2f};                 // clearance between the pieces [mm]
    // Limits of the wall [mm]: in front of / behind the points along the sweep, past the first / last point
    // along the path. Unchecked: through the whole object.
    Limit              m_lim_front, m_lim_back{false, 20.f}, m_lim_start, m_lim_end;
    bool               m_limits_open{false};
    std::string        m_message;
    bool               m_message_is_error{false};

    GLModel m_curve, m_sphere, m_wall;               // the path, its points, the wall it sweeps (translucent)
    bool    m_preview_dirty{true};
    // Preview: the cut is computed and shown with the pieces apart; the object is hidden and untouched until
    // the cut is performed. Any edit drops it.
    std::shared_ptr<CurveCutJob> m_pending;
    GLModel m_piece_stay, m_piece_moved;
    Vec3d   m_piece_shift{Vec3d::Zero()}, m_piece_lift{Vec3d::Zero()};
    GLModel m_bridge;                                 // where a piece the cut leaves connected still holds together
    Vec3d   m_bridge_shift{Vec3d::Zero()};
    // After such a cut is performed, the same line on the object it left, to cut across: in world coordinates
    // when it was cut, drawn moved with the object while it is there.
    GLModel     m_hint;
    ObjectID    m_hint_object;
    Transform3d m_hint_inst{Transform3d::Identity()};
    void        set_hint(const ModelObject &obj, const std::vector<PathCut::V3> &segments);
    void        render_hint(const Camera &camera);
    bool    m_object_hidden{false};
    std::shared_ptr<CurveCutJob> m_running;           // the cut on the job worker
    std::shared_ptr<char> m_alive{std::make_shared<char>()}; // the job's result is dropped once the tool is gone
    std::chrono::steady_clock::time_point m_busy_since;

    // A left press on the object adds a point on release, unless the mouse is dragged: then the view orbits.
    bool  m_press_on_object{false}, m_press_adds_point{false}, m_orbiting{false}, m_right_press{false};
    Vec2d m_press_pos{Vec2d::Zero()}, m_last_pos{Vec2d::Zero()}, m_right_pos{Vec2d::Zero()};
    Vec3d m_press_hit{Vec3d::Zero()};
};

//! --

GLGizmoCut3D::GLGizmoCut3D(GLCanvas3D& parent, const std::string& icon_filename, unsigned int sprite_id)
    : GLGizmoBase(parent, icon_filename, sprite_id)
    , m_connectors_group_id (GrabberID::Count)
    , m_connector_type (CutConnectorType::Plug)
    , m_connector_style (int(CutConnectorStyle::Prism))
    , m_connector_shape_id (int(CutConnectorShape::Circle))
{
    m_curve_tool = std::make_unique<Curve>(*this);
    m_connector_modes = { _u8L("Auto"), _u8L("Manual") };

    m_connector_types = { _u8L("Plug"), _u8L("Dowel"), _u8L("Snap") };

    m_connector_styles = { _u8L("Prism"), _u8L("Frustum")
//              , _u8L("Claw")
    };

    m_connector_shapes = { _u8L("Triangle"), _u8L("Square"), _u8L("Hexagon"), _u8L("Circle")
//              , _u8L("D-shape")
    };

    m_axis_names = { "X", "Y", "Z" };

    m_part_orientation_names = {
        {"none",    _L("Keep orientation")},
        {"on_cut",  _L("Place on cut")},
        {"flip",    _L("Flip upside down")},
    };

    m_labels_map = {
        {"Connectors"   , _u8L("Connectors")},
        {"Type"         , _u8L("Type")},
        {"Style"        , _u8L("Style")},
        {"Shape"        , _u8L("Shape")},
        {"Depth"        , _u8L("Depth")},
        {"Size"         , _u8L("Size")},
        {"Rotation"     , _u8L("Rotation")},
        {"Groove"       , _u8L("Groove")},
        {"Width"        , _u8L("Width")},
        {"Flap Angle"   , _u8L("Flap Angle")},
        {"Groove Angle" , _u8L("Groove Angle")},
        {"Cut position" , _u8L("Cut position")}, // ORCA
        {"Multiple"     , _u8L("Multiple")}, // ORCA
        {"Count"        , _u8L("Count")}, // ORCA
        {"Gap"          , _u8L("Gap")}, // ORCA
        {"Spacing"      , _u8L("Spacing")} // ORCA
    };

//    update_connector_shape();
}

GLGizmoCut3D::~GLGizmoCut3D() = default;

std::string GLGizmoCut3D::get_tooltip() const
{
    std::string tooltip;
    if (m_hover_id == Z || (m_dragging && m_hover_id == CutPlane)) {
        double koef = m_imperial_units ? GizmoObjectManipulation::mm_to_in : 1.0;
        std::string unit_str = " " + (m_imperial_units ? _u8L_CONTEXT("in", "inches") : _u8L("mm"));
        const BoundingBoxf3& tbb = m_transformed_bounding_box;

        const std::string name = m_keep_as_parts ? _u8L("Part") : _u8L("Object");
        if (tbb.max.z() >= 0.0) {
            double top = (tbb.min.z() <= 0.0 ? tbb.max.z() : tbb.size().z()) * koef;
            tooltip += format(static_cast<float>(top), 2) + " " + unit_str + " (" + name + " A)";
            if (tbb.min.z() <= 0.0)
                tooltip += "\n";
        }
        if (tbb.min.z() <= 0.0) {
            double bottom = (tbb.max.z() <= 0.0 ? tbb.size().z() : (tbb.min.z() * (-1))) * koef;
            tooltip += format(static_cast<float>(bottom), 2) + " " + unit_str + " (" + name + " B)";
        }
        return tooltip;
    }

    if (!m_dragging && m_hover_id == CutPlane) {
        if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
            return _u8L("Click to flip the cut plane\n"
                        "Drag to move the cut plane");
        return _u8L("Click to flip the cut plane\n"
                    "Drag to move the cut plane\n"
                    "Right-click a part to assign it to the other side");
    }

    if (tooltip.empty() && (m_hover_id == X || m_hover_id == Y || m_hover_id == CutPlaneZRotation)) {
        std::string axis = m_hover_id == X ? "X" : m_hover_id == Y ? "Y" : "Z";
        return axis + ": " + format(float(rad2deg(m_angle)), 1) + "°";
    }

    return tooltip;
}

bool GLGizmoCut3D::on_mouse(const wxMouseEvent &mouse_event)
{
    if (m_curve)
        return m_curve_tool->on_mouse(mouse_event);
    Vec2i32 mouse_coord(mouse_event.GetX(), mouse_event.GetY());
    Vec2d mouse_pos = mouse_coord.cast<double>();

    if (mouse_event.ShiftDown() && mouse_event.LeftDown())
        return gizmo_event(SLAGizmoEventType::LeftDown, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), mouse_event.CmdDown());
    if (mouse_event.CmdDown() && mouse_event.LeftDown())
        return false;
    if (cut_line_processing()) {
        if (mouse_event.ShiftDown()) {
            if (mouse_event.Moving()|| mouse_event.Dragging())
                return gizmo_event(SLAGizmoEventType::Moving, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), mouse_event.CmdDown());
            if (mouse_event.LeftUp())
                return gizmo_event(SLAGizmoEventType::LeftUp, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), mouse_event.CmdDown());
        }
        discard_cut_line_processing();
    }
    else if (mouse_event.Moving())
        return false;

    if (m_hover_id >= CutPlane && mouse_event.LeftDown() && !m_connectors_editing) {
        // before processing of a use_grabbers(), detect start move position as a projection of mouse position to the cut plane
        Vec3d pos;
        Vec3d pos_world;
        if (unproject_on_cut_plane(mouse_pos, pos, pos_world, false))
            m_cut_plane_start_move_pos = pos_world;
    }

    if (use_grabbers(mouse_event)) {
        if (m_hover_id >= m_connectors_group_id) {
            if (mouse_event.LeftDown() && !mouse_event.CmdDown() && !mouse_event.AltDown())
                unselect_all_connectors();
            if (mouse_event.LeftUp() && !mouse_event.ShiftDown())
                gizmo_event(SLAGizmoEventType::LeftUp, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), mouse_event.CmdDown());
        }
        else if (m_hover_id == CutPlane) {
            if (mouse_event.LeftDown()) {
                m_was_cut_plane_dragged = m_was_contour_selected = false;

                // disable / enable current contour
                Vec3d pos;
                Vec3d pos_world;
                m_was_contour_selected = unproject_on_cut_plane(mouse_pos.cast<double>(), pos, pos_world);
                if (m_was_contour_selected) {
                    // Following would inform the clipper about the mouse click, so it can
                    // toggle the respective contour as disabled.
                    //m_c->object_clipper()->pass_mouse_click(pos_world);
                    //process_contours();
                    return true;
                }

            }
            else if (mouse_event.LeftUp() && !m_was_cut_plane_dragged && !m_was_contour_selected)
                flip_cut_plane();
        }

        if (m_hover_id >= CutPlane && mouse_event.Dragging() && !m_connectors_editing) {
            // if we continue to dragging a cut plane, than update a start move position as a projection of mouse position to the cut plane after processing of a use_grabbers()
            Vec3d pos;
            Vec3d pos_world;
            if (unproject_on_cut_plane(mouse_pos, pos, pos_world, false))
                m_cut_plane_start_move_pos = pos_world;
        }

        toggle_model_objects_visibility();
        return true;
    }

    static bool pending_right_up = false;
    static Vec2d click_pos = Vec2d::Zero();
    // A right press is no longer a click once the cursor leaves the click radius, even if it comes back.
    if (pending_right_up && (click_pos - mouse_pos).norm() >= 5.)
        pending_right_up = false;

    if (mouse_event.LeftDown()) {
        bool grabber_contains_mouse = (get_hover_id() != -1);
        const bool shift_down = mouse_event.ShiftDown();
        if ((!shift_down || grabber_contains_mouse) &&
            gizmo_event(SLAGizmoEventType::LeftDown, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), false))
            return true;
    }
    else if (mouse_event.Dragging()) {
        bool control_down = mouse_event.CmdDown();
        if (m_parent.get_move_volume_id() != -1) {
            // don't allow dragging objects with the Sla gizmo on
            return true;
        }
        if (!control_down &&
            gizmo_event(SLAGizmoEventType::Dragging, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), false)) {
            // the gizmo got the event and took some action, no need to do
            // anything more here
            m_parent.set_as_dirty();
            return true;
        }
        if (control_down && (mouse_event.LeftIsDown() || mouse_event.RightIsDown())) {
            // CTRL has been pressed while already dragging -> stop current action
            if (mouse_event.LeftIsDown())
                gizmo_event(SLAGizmoEventType::LeftUp, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), true);
            else if (mouse_event.RightIsDown())
                pending_right_up = false;
        }
    }
    else if (mouse_event.LeftUp() && !m_parent.is_mouse_dragging()) {
        // in case SLA/FDM gizmo is selected, we just pass the LeftUp event
        // and stop processing - neither object moving or selecting is
        // suppressed in that case
        gizmo_event(SLAGizmoEventType::LeftUp, mouse_pos, mouse_event.ShiftDown(), mouse_event.AltDown(), mouse_event.CmdDown());
        return true;
    }
    else if (mouse_event.RightDown()) {
        // A part or a connector reacts on release, so a right-button camera drag leaves it alone.
        const bool part_click      = ! m_connectors_editing && mouse_event.GetModifiers() == wxMOD_NONE &&
                                     CutMode(m_mode) == CutMode::cutPlanar;
        const bool connector_click = m_connectors_editing && m_hover_id >= m_connectors_group_id;
        pending_right_up = part_click || connector_click;
        if (pending_right_up) {
            click_pos = mouse_pos;
            return true;
        }
    }
    else if (pending_right_up && mouse_event.RightUp()) {
        pending_right_up = false;
        if (m_connectors_editing) {
            // Removes the connector under the cursor.
            if (m_parent.get_selection().get_object_idx() != -1)
                gizmo_event(SLAGizmoEventType::RightDown, mouse_pos, false, false, false);
            return true;
        }

        // Check the internal part raycasters.
        const bool had_part_selection = m_part_selection.valid();
        if (!had_part_selection) {
            if (!is_mouse_over_selected_object(mouse_pos))
                return true;
            process_contours();
        }
        if (!m_part_selection.toggle_selection(mouse_pos)) {
            // An empty-space click must not enter contour cutting mode.
            if (!had_part_selection)
                reset_cut_by_contours();
            return true;
        }
        check_and_update_connectors_state(); // after a contour is deactivated, its connectors are inside the object
        return true;
    }
    return false;
}

bool GLGizmoCut3D::is_mouse_over_selected_object(const Vec2d& mouse_pos) const
{
    const Selection& selection = m_parent.get_selection();
    const Camera& camera = wxGetApp().plater()->get_camera();
    Vec3f position, normal;
    for (unsigned int id : selection.get_volume_idxs()) {
        const GLVolume* volume = selection.get_volume(id);
        // Fall back to the cut-part hit test if the original raycaster is unavailable.
        if (volume == nullptr || volume->mesh_raycaster == nullptr)
            return true;
        // Ignore the cut plane: this only checks whether building cut parts is necessary.
        if (volume->mesh_raycaster->closest_hit(mouse_pos, volume->world_matrix(), camera, position, normal))
            return true;
    }
    return false;
}

void GLGizmoCut3D::shift_cut(double delta)
{
    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Move cut plane"), UndoRedo::SnapshotType::GizmoAction);
    set_center(m_plane_center + m_cut_normal * delta, true);
    m_ar_plane_center = m_plane_center;
}

void GLGizmoCut3D::rotate_vec3d_around_plane_center(Vec3d&vec)
{
    vec = Transformation(translation_transform(m_plane_center) * m_rotation_m * translation_transform(-m_plane_center)).get_matrix() * vec;
}

void GLGizmoCut3D::put_connectors_on_cut_plane(const Vec3d& cp_normal, double cp_offset)
{
    ModelObject* mo = m_c->selection_info()->model_object();
    if (CutConnectors& connectors = mo->cut_connectors; !connectors.empty()) {
        const float sla_shift        = m_c->selection_info()->get_sla_shift();
        const Vec3d& instance_offset = mo->instances[m_c->selection_info()->get_active_instance()]->get_offset();

        for (auto& connector : connectors) {
            // convert connetor pos to the world coordinates
            Vec3d pos = connector.pos + instance_offset;
            pos[Z] += sla_shift;
            // scalar distance from point to plane along the normal
            double distance = -cp_normal.dot(pos) + cp_offset;
            // move connector
            connector.pos += distance * cp_normal;
        }
    }
}

// returns true if the camera (forward) is pointing in the negative direction of the cut normal
bool GLGizmoCut3D::is_looking_forward() const
{
    const Camera& camera = wxGetApp().plater()->get_camera();
    const double dot = camera.get_dir_forward().dot(m_cut_normal);
    return dot < 0.05;
}

void GLGizmoCut3D::update_clipper()
{
    // update cut_normal
    Vec3d normal = m_rotation_m * Vec3d::UnitZ();
    normal.normalize();
    m_cut_normal = normal;

    // calculate normal and offset for clipping plane
    Vec3d beg = m_bb_center;
    beg[Z] -= m_radius;
    rotate_vec3d_around_plane_center(beg);

    m_clp_normal  = normal;
    double offset = normal.dot(m_plane_center);
    double dist   = normal.dot(beg);

    m_parent.set_color_clip_plane(normal, offset);

    if (!is_looking_forward()) {
        // recalculate normal and offset for clipping plane, if camera is looking downward to cut plane
        normal = m_rotation_m * (-1. * Vec3d::UnitZ());
        normal.normalize();

        beg = m_bb_center;
        beg[Z] += m_radius;
        rotate_vec3d_around_plane_center(beg);

        m_clp_normal = normal;
        offset       = normal.dot(m_plane_center);
        dist         = normal.dot(beg);
    }

    m_c->object_clipper()->set_range_and_pos(normal, offset, dist);

    put_connectors_on_cut_plane(normal, offset);

    if (m_raycasters.empty())
        on_register_raycasters_for_picking();
    else
        update_raycasters_for_picking_transform();
}

void GLGizmoCut3D::set_center(const Vec3d& center, bool update_tbb /*=false*/)
{
    set_center_pos(center, update_tbb);
    check_and_update_connectors_state();
    update_clipper();
}

void GLGizmoCut3D::switch_to_mode(size_t new_mode)
{
    m_mode = new_mode;
    update_raycasters_for_picking();

    apply_color_clip_plane_colors();
    if (auto oc = m_c->object_clipper()) {
        m_contour_width = CutMode(m_mode) == CutMode::cutTongueAndGroove ? 0.f : 0.4f;
        oc->set_behavior(m_connectors_editing, m_connectors_editing, double(m_contour_width));
    }

    update_plane_model();
    reset_cut_by_contours();
}

std::optional<GLGizmoCut3D::ModeButton> GLGizmoCut3D::render_mode_buttons(ModeButton active, bool enabled)
{
    ImGuiWrapper &imgui = *m_imgui;
    const float   scale = m_parent.get_scale();
    const bool    is_dark = m_is_dark_mode;
    // Same look as the tool type buttons of the painting tools.
    const std::array<wchar_t, 3> icons = is_dark ?
        std::array<wchar_t, 3>{ ImGui::CutModePlaneDarkIcon, ImGui::CutModeDovetailDarkIcon, ImGui::CutModePathDarkIcon } :
        std::array<wchar_t, 3>{ ImGui::CutModePlaneIcon, ImGui::CutModeDovetailIcon, ImGui::CutModePathIcon };
    const std::array<std::string, 3> tooltips = { _u8L("Planar"), _u8L("Dovetail"), _u8L_CONTEXT("Curve", "Cut mode") };

    ImGui::AlignTextToFramePadding();
    imgui.text(_u8L("Mode"));
    std::optional<ModeButton> clicked;
    for (size_t i = 0; i < icons.size(); ++i) {
        ImGui::SameLine(i == 0 ? m_label_width : 0.f);
        const bool is_active = int(active) == int(i);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.f * scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.f * scale, 4.f * scale));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 1, 1, 1));
        ImGui::PushStyleColor(ImGuiCol_Button, is_active ? ImVec4(0.f, .59f, .53f, .25f) : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, is_active ? ImVec4(0.f, .59f, .53f, .25f) : ImVec4(.6f, .6f, .6f, .2f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, is_active ? ImVec4(0.f, .59f, .53f, .30f) : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, is_active ? ImGuiWrapper::COL_ORCA : ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_BorderActive, is_active ? ImGuiWrapper::COL_ORCA : ImVec4(0, 0, 0, 0));
        // glyph_button() does not honour disabled_begin(), so a disabled row ignores the click here.
        if (imgui.glyph_button(icons[i], ImVec2(16.f * scale, 16.f * scale)) && enabled && !is_active)
            clicked = ModeButton(i);
        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(3);
        if (ImGui::IsItemHovered())
            imgui.tooltip(tooltips[i], ImGui::GetFontSize() * 20.f);
    }
    return clicked;
}

void GLGizmoCut3D::set_curve(bool curve)
{
    if (curve == m_curve)
        return;
    m_curve = curve;
    if (m_state != On)
        return;
    if (curve) {
        // Nothing of the planar cut stays on screen or under the mouse.
        unregister_raycasters_for_picking();
        if (auto oc = m_c->object_clipper()) {
            oc->set_behavior(true, true, 0.);
            oc->release();
        }
        m_parent.set_use_color_clip_plane(false);
        m_curve_tool->start_over();
        m_parent.toggle_model_objects_visibility(true); // all objects in their own colors, as the Curve tool shows them
    } else {
        m_curve_tool->start_over();
        m_parent.set_use_color_clip_plane(true);
    }
    // The two tools need different common data (the Curve tool picks points on the mesh).
    m_parent.get_gizmos_manager().update_data();
    if (!curve) {
        register_raycasters_for_picking();
        reset_cut_by_contours();
    }
    m_parent.set_as_dirty();
    m_parent.request_extra_frame();
}

bool GLGizmoCut3D::render_cut_mode_buttons(bool enabled)
{
    const std::optional<ModeButton> clicked = render_mode_buttons(ModeButton(m_mode), enabled);
    if (!clicked)
        return false;
    if (*clicked == ModeButton::Curve) {
        // Switched after this frame: the window being drawn changes otherwise.
        wxGetApp().CallAfter([this]() { set_curve(true); });
        return false;
    }
    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Change cut mode"), UndoRedo::SnapshotType::GizmoAction);
    switch_to_mode(size_t(*clicked));
    check_and_update_connectors_state();
    return true;
}

bool GLGizmoCut3D::render_double_input(const std::string& label, double& value_in)
{
    ImGui::AlignTextToFramePadding();
    m_imgui->text(label);
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(m_control_width);

    double value = value_in;
    if (m_imperial_units)
        value *= GizmoObjectManipulation::mm_to_in;
    double old_val = value;
    ImGui::InputDouble(("##" + label).c_str(), &value, 0.0f, 0.0f, "%.2f", ImGuiInputTextFlags_CharsDecimal);

    ImGui::SameLine();
    m_imgui->text(m_imperial_units ? _L_CONTEXT("in", "inches") : _L("mm"));

    value_in = value * (m_imperial_units ? GizmoObjectManipulation::in_to_mm : 1.0);
    return !is_approx(old_val, value);
}

bool GLGizmoCut3D::render_slider_two_input(const std::string& label, float& value_in, float& tolerance_in, float min_val/* = -0.1f*/, float max_tolerance/* = -0.1f*/)
{
    // -------- [ ] -------- [ ]
    // slider_with + item_in_gap + first_input_width + item_out_gap + slider_with + item_in_gap + second_input_width
    double slider_with        = 0.24 * m_editing_window_width; // m_control_width * 0.35;
    double item_in_gap        = 0.01 * m_editing_window_width;
    double item_out_gap       = 0.01 * m_editing_window_width;
    double first_input_width  = 0.29 * m_editing_window_width;
    double second_input_width = 0.29 * m_editing_window_width;

    constexpr float UndefMinVal = -0.1f;
    const float f_mm_to_in = static_cast<float>(GizmoObjectManipulation::mm_to_in);

    ImGui::AlignTextToFramePadding();
    m_imgui->text(label);
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(slider_with);

    double left_width = m_label_width + slider_with + item_in_gap;

    bool m_imperial_units = false;

    float value = value_in;
    if (m_imperial_units)
        value *= f_mm_to_in;
    float old_val = value;

    const BoundingBoxf3 bbox = m_bounding_box;
    const float mean_size = float((bbox.size().x() + bbox.size().y() + bbox.size().z()) / 9.0) * (m_imperial_units ? f_mm_to_in : 1.f);
    const float min_v = min_val > 0.f ? /*std::min(max_val, mean_size)*/min_val : 1.f;

    float min_size = value_in < 0.f ? UndefMinVal : min_v;
    if (m_imperial_units) {
        min_size *= f_mm_to_in;
    }
    std::string format = value_in < 0.f ? " " : m_imperial_units ? "%.4f " + _u8L_CONTEXT("in", "inches") : "%.2f " + _u8L("mm");

    m_imgui->bbl_slider_float_style(("##" + label).c_str(), &value, min_size, mean_size, format.c_str());

    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(first_input_width);
    ImGui::BBLDragFloat(("##input_" + label).c_str(), &value, 0.05f, min_size, mean_size, format.c_str());

    value_in = value * float(m_imperial_units ? GizmoObjectManipulation::in_to_mm : 1.0);

    left_width += (first_input_width + item_out_gap);
    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(slider_with);

    float tolerance = tolerance_in;
    if (m_imperial_units)
        tolerance *= f_mm_to_in;
    float old_tolerance = tolerance;
    // std::string format_t      = tolerance_in < 0.f ? " " : "%.f %%";
    float min_tolerance = tolerance_in < 0.f ? UndefMinVal : 0.f;
    const float max_tolerance_v = max_tolerance > 0.f ? std::min(max_tolerance, 0.5f * mean_size) : 0.5f * mean_size;

    m_imgui->bbl_slider_float_style("##tolerance_" + label, &tolerance, min_tolerance, max_tolerance_v, format.c_str(), 1.f, true,
                                    _L("Tolerance"));

    left_width += (slider_with + item_in_gap);
    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(second_input_width);
    ImGui::BBLDragFloat(("##tolerance_input_" + label).c_str(), &tolerance, 0.05f, min_tolerance, max_tolerance_v, format.c_str());

    tolerance_in = tolerance * float(m_imperial_units ? GizmoObjectManipulation::in_to_mm : 1.0);

    return !is_approx(old_val, value) || !is_approx(old_tolerance, tolerance);
}

bool GLGizmoCut3D::render_slider_input(const std::string& label, float& value_in, float min_val /* = -0.1f*/, float max_val /* = 100.f*/)
{
    // -------- [ ]
    // slider_with + input_width + slider_with + item_in_gap
    double slider_with        = 0.42 * m_editing_window_width; // m_control_width * 0.35;
    double item_in_gap        = 0.01 * m_editing_window_width;
    double input_width  = 0.29 * m_editing_window_width;

    constexpr float UndefMinVal = -0.1f;
    const float     f_mm_to_in  = static_cast<float>(GizmoObjectManipulation::mm_to_in);

    ImGui::AlignTextToFramePadding();
    m_imgui->text(label);
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(slider_with);

    double left_width = m_label_width + slider_with + item_in_gap;

    bool m_imperial_units = false;

    float value = value_in;
    float max_value = max_val;
    if (m_imperial_units) {
        value *= f_mm_to_in;
        max_value *= f_mm_to_in;
    }
    float old_val = value;

    const BoundingBoxf3 bbox = m_bounding_box;
    //const float mean_size    = float((bbox.size().x() + bbox.size().y() + bbox.size().z())) * (m_imperial_units ? f_mm_to_in : 1.f);
    const float min_v        = min_val > 0.f ? /*std::min(max_val, mean_size)*/ min_val : 1.f;

    float min_size = value_in < 0.f ? UndefMinVal : min_v;
    if (m_imperial_units) {
        min_size *= f_mm_to_in;
    }
    std::string format = value_in < 0.f ? " " : m_imperial_units ? "%.4f  " + _u8L_CONTEXT("in", "inches") : "%.2f  " + _u8L("mm");

    m_imgui->bbl_slider_float_style(("##" + label).c_str(), &value, min_size, max_value, format.c_str());

    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(input_width);
    ImGui::BBLDragFloat(("##input_" + label).c_str(), &value, 0.05f, min_size, max_value, format.c_str());

    value_in = value * float(m_imperial_units ? GizmoObjectManipulation::in_to_mm : 1.0);

    return !is_approx(old_val, value);
}

void GLGizmoCut3D::render_move_center_input(int axis)
{
    m_imgui->text(m_axis_names[axis]+":");
    ImGui::SameLine();
    ImGui::PushItemWidth(0.3f*m_control_width);

    Vec3d move = m_plane_center;
    double in_val, value = in_val = move[axis];
    if (m_imperial_units)
        value *= GizmoObjectManipulation::mm_to_in;
    ImGui::InputDouble(("##move_" + m_axis_names[axis]).c_str(), &value, 0.0, 0.0, "%.2f", ImGuiInputTextFlags_CharsDecimal);
    ImGui::SameLine();

    double val = value * (m_imperial_units ? GizmoObjectManipulation::in_to_mm : 1.0);

    if (in_val != val) {
        move[axis] = val;
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Move cut plane"), UndoRedo::SnapshotType::GizmoAction);
        set_center(move, true);
        m_ar_plane_center = m_plane_center;

        reset_cut_by_contours();
    }
}

bool GLGizmoCut3D::render_connect_type_radio_button(CutConnectorType type)
{
    ImGui::SameLine(type == CutConnectorType::Plug ? m_label_width : 0);
    ImGui::PushItemWidth(m_control_width);
    if (ImGui::RadioButton(m_connector_types[size_t(type)].c_str(), m_connector_type == type)) {
        m_connector_type = type;
//        update_connector_shape();
        return true;
    }
    return false;
}

void GLGizmoCut3D::render_connect_mode_radio_button(CutConnectorMode mode)
{
    ImGui::SameLine(mode == CutConnectorMode::Auto ? m_label_width : 2 * m_label_width);
    ImGui::PushItemWidth(m_control_width);
    if (ImGui::RadioButton(m_connector_modes[int(mode)].c_str(), m_connector_mode == mode))
        m_connector_mode = mode;
}

bool GLGizmoCut3D::render_reset_button(const std::string& label_id, const std::string& tooltip) const
{
    const ImGuiStyle &style = ImGui::GetStyle();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {1, style.ItemSpacing.y});
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0);       // ORCA match button style

    ImGui::PushStyleColor(ImGuiCol_Button, {0.25f, 0.25f, 0.25f, 0.0f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {0, 0, 0, 0}); // ORCA match button style
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,  {0, 0, 0, 0}); // ORCA match button style

    const bool revert = m_imgui->button(wxString(ImGui::RevertBtn) + "##" + wxString::FromUTF8(label_id));

    ImGui::PopStyleColor(3);

    if (ImGui::IsItemHovered())
        m_imgui->tooltip(tooltip.c_str(), ImGui::GetFontSize() * 20.0f);

    ImGui::PopStyleVar(2); // ORCA

    return revert;
}

static double get_grabber_mean_size(const BoundingBoxf3& bb)
{
#if ENABLE_FIXED_GRABBER
    // Orca: make grabber larger
    return 32. * GLGizmoBase::INV_ZOOM;
#else
    return (bb.size().x() + bb.size().y() + bb.size().z()) / 30.;
#endif
}

std::vector<Vec3i32> GLGizmoCut3D::offset_indices(const std::vector<Vec3i32>& base_indices, size_t vo)
{
    std::vector<Vec3i32> offset;
    int                  vo_int = static_cast<int>(vo);
    for (const auto& tri : base_indices) {
        offset.push_back({tri[0] + vo_int, tri[1] + vo_int, tri[2] + vo_int});
    }
    return offset;
}

indexed_triangle_set GLGizmoCut3D::its_make_groove_plane()
{
    // This function generates a dovetail slot in a wall, viewed from above (top-down).
    // The slot has a wide "mouth" (closest to the wall surface) and a narrow "neck" (deepest into the wall).
    // The flaps are the tapered sides connecting the mouth to the neck.

    const float flap_taper_width  = is_approx(m_groove.flaps_angle, 0.f) ? m_groove.depth : (m_groove.depth / sin(m_groove.flaps_angle));
    const float total_flap_taper_width = 2.f * flap_taper_width * cos(m_groove.flaps_angle);

    const float slot_neck_half_width = 0.5f * (m_groove.width);
    const float slot_mouth_half_width = 0.5f * (m_groove.width + total_flap_taper_width);

    const float cut_plane_radius = 1.5f * float(m_radius);
    const float cut_plane_length = 1.5f * cut_plane_radius;

    const float plane_half_width    = 0.5f * cut_plane_radius;  // x
    const float plane_half_height   = 0.5f * cut_plane_length;  // y

    const float slot_half_depth   = 0.5f * m_groove.depth;    // z

    const float flap_taper_offset = plane_half_height * tan(m_groove.angle);

    const float slot_outer_x_max  = std::max(slot_mouth_half_width, slot_neck_half_width) + flap_taper_offset;  // max x extension

    const float wall_thickness = 0.02f; // 0.02f * (float)get_grabber_mean_size(m_bounding_box);   // cut_plane_thiknes

    int   groove_count    = this->m_groove_count;
    float groove_gap = this->m_groove_gap;

    indexed_triangle_set mesh;

    // handle multiple dovetails/grooves
    m_groove_vertices.clear();
    m_groove_vertices.reserve(8 * groove_count);
    for (int i = 0; i < groove_count; ++i) {
        bool is_first_groove = i == 0; // when a groove is not the last groove, then limit the extent of the right plane so that it doesnt overlap the next groove 
        bool is_last_groove  = i == groove_count - 1; // do the same in reverse if a groove is not the first groove
        size_t vertex_index_offset      = mesh.vertices.size();

        // The back face below shifts these, so each groove starts from its own copy.
        float slot_front_z       = slot_half_depth;
        float slot_back_z        = -slot_half_depth;
        float slot_mouth_outer_x = slot_neck_half_width + flap_taper_offset; // upper_x extension
        float slot_neck_outer_x  = slot_mouth_half_width + flap_taper_offset; // lower_x extension
        float slot_neck_inner_x  = slot_neck_half_width - flap_taper_offset; // upper_x narrowing
        float slot_mouth_inner_x = slot_mouth_half_width - flap_taper_offset; // lower_x narrowing

        // Calculate the x-axis offset for this dovetail
        float groove_offset_factor_start = -.5 * ((groove_count - 1));
        float  groove_offset_factor   = groove_offset_factor_start + i;
        // Recalculate x with offset (only X-axis offset)
        float offset_x = groove_offset_factor * (groove_gap + (2 * slot_outer_x_max));

        // Vertices of the groove used to detection if groove is valid (not used in mesh)
        {
            m_groove_vertices.emplace_back(Vec3f(-slot_neck_outer_x + offset_x, -plane_half_height, slot_front_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(-slot_mouth_inner_x + offset_x, plane_half_height, slot_front_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(-slot_mouth_outer_x + offset_x, -plane_half_height, slot_back_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(-slot_neck_outer_x + offset_x, plane_half_height, slot_back_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(slot_neck_outer_x + offset_x, -plane_half_height, slot_front_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(slot_mouth_inner_x + offset_x, plane_half_height, slot_front_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(slot_mouth_outer_x + offset_x, -plane_half_height, slot_back_z).cast<double>());
            m_groove_vertices.emplace_back(Vec3f(slot_neck_outer_x + offset_x, plane_half_height, slot_back_z).cast<double>());
        }

        //                                     ___
        // Case: Groove is open (Top&bottom: __\ /__ )
        if (slot_neck_half_width > flap_taper_offset && slot_mouth_half_width > flap_taper_offset) {
            auto get_vertices = [plane_half_width, plane_half_height]
                (float slot_front_z, float slot_back_z, float slot_neck_inner_x, float slot_mouth_inner_x, float slot_mouth_outer_x, float slot_neck_outer_x, 
                float slot_outer_x_max, bool is_first_groove, bool is_last_groove, float groove_gap, float offset_x)
                {

                return std::vector<stl_vertex>({
                    // front left part vertices
                    {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,    -plane_half_height, slot_front_z},    // *__/ \__
                    {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,    plane_half_height,  slot_front_z},    // *__/ \__
                    {-slot_neck_inner_x + offset_x,     plane_half_height,      slot_front_z},   // __*/ \__
                    {-slot_mouth_outer_x + offset_x,    -plane_half_height,     slot_front_z},   // __/* \__
                    // back part vertices
                    {-slot_neck_outer_x + offset_x,     -plane_half_height,     slot_back_z},   // __*/ \__
                    {-slot_mouth_inner_x + offset_x,    plane_half_height,      slot_back_z},   // __/* \__
                    {slot_mouth_inner_x + offset_x,     plane_half_height,      slot_back_z},   // __/ *\__
                    {slot_neck_outer_x + offset_x,      -plane_half_height,     slot_back_z},   // __/ \*__
                    // front right part vertices
                    {slot_mouth_outer_x + offset_x,     -plane_half_height,     slot_front_z},   // __/ \*__
                    {slot_neck_inner_x + offset_x,      plane_half_height,      slot_front_z},   // __/ *\__
                    {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,       plane_half_height,  slot_front_z},      // __/ \__*
                    {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,       -plane_half_height, slot_front_z}});    // __/ \__*
            };

            std::vector<stl_vertex> vertices = get_vertices(slot_front_z, slot_back_z, slot_neck_inner_x, slot_mouth_inner_x, slot_mouth_outer_x, slot_neck_outer_x, slot_outer_x_max,
                                                            is_first_groove, is_last_groove, groove_gap, offset_x);
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            // Back face
            slot_front_z        -= wall_thickness;
            slot_back_z         -= wall_thickness;

            const float slot_back_face_x_offset = wall_thickness / tan(0.5f * m_groove.flaps_angle);
            slot_neck_inner_x   += slot_back_face_x_offset;
            slot_mouth_inner_x  += slot_back_face_x_offset;
            slot_mouth_outer_x  += slot_back_face_x_offset;
            slot_neck_outer_x   += slot_back_face_x_offset;

            vertices = get_vertices(slot_front_z, slot_back_z, slot_neck_inner_x, slot_mouth_inner_x, slot_mouth_outer_x, slot_neck_outer_x,
                                    slot_outer_x_max, is_first_groove,
                                    is_last_groove, groove_gap, offset_x);
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            std::vector<Vec3i32> base_indices;
            
            base_indices  = {
                // above view
                {5,4,7}, {5,7,6},       // lower part
                {3,4,5}, {3,5,2},       // left side
                {9,6,8}, {8,6,7},       // right side
                {1,0,2}, {2,0,3},       // upper left part
                {9,8,10}, {10,8,11},    // upper right part
                // under view
                {20,21,22}, {20,22,23}, // upper right part
                {12,13,14}, {12,14,15}, // upper left part
                {18,21,20}, {18,20,19}, // right side
                {16,15,14}, {16,14,17}, // left side
                {16,17,18}, {16,18,19}, // lower part  
                // left edge
                {1,13,0}, {0,13,12},
                // front edge
                {0,12,3}, {3,12,15}, {3,15,4}, {4,15,16}, {4,16,7}, {7,16,19}, {7,19,20}, {7,20,8}, {8,20,11}, {11,20,23},
                // right edge
                {11,23,10}, {10,23,22},
                // back edge
                {1,13,2}, {2,13,14}, {2,14,17}, {2,17,5}, {5,17,6}, {6,17,18}, {6,18,9}, {9,18,21}, {9,21,10}, {10,21,22}
            };            
               
            std::vector<Vec3i32> indices = offset_indices(base_indices, vertex_index_offset);
            mesh.indices.insert(mesh.indices.end(), indices.begin(), indices.end());
        }

        //                                         __
        // CASE: Groove is closed (Top&Bottom: ___/  \___)
        else if (slot_neck_half_width < flap_taper_offset && slot_mouth_half_width < flap_taper_offset) {
            float slot_neck_apex_y = slot_neck_half_width / tan(m_groove.angle);
            float slot_mouth_apex_y = slot_mouth_half_width / tan(m_groove.angle);

            auto get_vertices = [plane_half_width, plane_half_height]
            (float slot_front_z, float slot_back_z, float slot_neck_apex_y, float slot_mouth_apex_y, float slot_mouth_outer_x, float slot_neck_outer_x,
             float slot_outer_x_max, bool is_first_groove, bool is_last_groove, float groove_gap, float offset_x)
            {
                return std::vector<stl_vertex>({
                    // front part vertices
                    {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  -plane_half_height,     slot_front_z},   // *__/\__
                    {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  plane_half_height,      slot_front_z},   // *__/\__
                    {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     plane_half_height,      slot_front_z},   // __/\__*
                    {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     -plane_half_height,     slot_front_z},   // __/\__*
                    {slot_mouth_outer_x + offset_x,     -plane_half_height,     slot_front_z},    // __*/\__
                    {offset_x,                          slot_neck_apex_y,       slot_front_z},    // __/*\__
                    {-slot_mouth_outer_x + offset_x,    -plane_half_height,     slot_front_z},    // __/\*__
                    // back part vertices
                    {-slot_neck_outer_x + offset_x,     -plane_half_height,     slot_back_z},    // __*/\__
                    {offset_x,                          slot_mouth_apex_y,      slot_back_z},    // __/*\__
                    {slot_neck_outer_x + offset_x,      -plane_half_height,     slot_back_z}});  // __/\*__
            };

            std::vector<stl_vertex> vertices = get_vertices(slot_front_z, slot_back_z, slot_neck_apex_y, slot_mouth_apex_y,
                                                            slot_mouth_outer_x, slot_neck_outer_x, slot_outer_x_max,
                                                            is_first_groove, is_last_groove, groove_gap, offset_x);
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            // Back face
            slot_front_z        -= wall_thickness;
            slot_back_z         -= wall_thickness;
            slot_neck_apex_y    += wall_thickness;
            slot_mouth_apex_y   += wall_thickness;

            const float slot_back_face_x_offset = wall_thickness / tan(0.5f * m_groove.flaps_angle);
            slot_mouth_outer_x  += slot_back_face_x_offset;
            slot_neck_outer_x   += slot_back_face_x_offset;

            vertices = get_vertices(slot_front_z, slot_back_z, slot_neck_apex_y, slot_mouth_apex_y, slot_mouth_outer_x, slot_neck_outer_x,
                                    slot_outer_x_max, is_first_groove,
                                    is_last_groove, groove_gap, offset_x);
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            std::vector<Vec3i32> base_indices = {
                // above view
                {8,7,9},                // lower part
                {5,8,6}, {6,8,7},       // left side
                {4,9,8}, {4,8,5},       // right side
                {1,0,6}, {1,6,5},{1,5,2},
                {2,5,4}, {2,4,3},       // upper part
                // under view
                {10,11,16}, {16,11,15}, 
                {15,11,12}, {15,12,14}, {14,12,13},   // upper part
                {18,15,14}, {14,18,19}, // right side
                {17,16,15}, {17,15,18}, // left side
                {17,18,19},             // lower part  
                // left edge
                {1,11,0}, {0,11,10},
                // front edge
                {0,10,6}, {6,10,16}, {6,17,16}, {6,7,17}, {7,17,19}, {7,19,9}, {4,14,19}, {4,19,9}, {4,14,13}, {4,13,3},
                // right edge
                {3,13,12}, {3,12,2},
                // back edge
                {2,12,11}, {2,11,1}
            };
            std::vector<Vec3i32> indices      = offset_indices(base_indices, vertex_index_offset);

            mesh.indices.insert(mesh.indices.end(), indices.begin(), indices.end());
        }

        // Case: Groove is closed from the roof (TOP&Bottom: __/\__ )
        else {
            float slot_neck_apex_y = slot_neck_half_width / tan(m_groove.angle);

            std::vector<stl_vertex> vertices = {
                // front part vertices
                {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  -plane_half_height,     slot_front_z},
                {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  plane_half_height,      slot_front_z},
                {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     plane_half_height,      slot_front_z},
                {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     -plane_half_height,     slot_front_z},
                {slot_mouth_outer_x + offset_x,     -plane_half_height,     slot_front_z},
                {offset_x,                          slot_neck_apex_y,       slot_front_z},
                {-slot_mouth_outer_x + offset_x,    -plane_half_height,     slot_front_z},
                // back part vertices
                {-slot_neck_outer_x + offset_x,     -plane_half_height,     slot_back_z},
                {-slot_mouth_inner_x + offset_x,    plane_half_height,      slot_back_z},
                {slot_mouth_inner_x + offset_x,     plane_half_height,      slot_back_z},
                {slot_neck_outer_x + offset_x,      -plane_half_height,     slot_back_z}};
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            // Back face
            slot_front_z        -= wall_thickness;
            slot_back_z         -= wall_thickness;

            const float slot_back_face_x_offset = wall_thickness / tan(0.5f * m_groove.flaps_angle);
            slot_mouth_inner_x  += slot_back_face_x_offset;
            slot_mouth_outer_x  += slot_back_face_x_offset;
            slot_neck_outer_x   += slot_back_face_x_offset;

            vertices = {
                // upper part vertices
                {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  -plane_half_height, slot_front_z},
                {is_first_groove ? -plane_half_width + offset_x : -(groove_gap / 2.f) - slot_outer_x_max + offset_x,  plane_half_height,  slot_front_z},
                {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     plane_half_height,  slot_front_z},
                {is_last_groove ? plane_half_width + offset_x : (groove_gap / 2.f) + slot_outer_x_max + offset_x,     -plane_half_height, slot_front_z},
                {slot_mouth_outer_x + offset_x,         -plane_half_height,     slot_front_z},
                {slot_back_face_x_offset + offset_x,    slot_neck_apex_y,       slot_front_z},
                {-slot_back_face_x_offset + offset_x,   slot_neck_apex_y,       slot_front_z},
                {-slot_mouth_outer_x + offset_x,        -plane_half_height,     slot_front_z},
                // lower part vertices
                {-slot_neck_outer_x + offset_x,         -plane_half_height,     slot_back_z},
                {-slot_mouth_inner_x + offset_x,        plane_half_height,      slot_back_z},
                {slot_mouth_inner_x + offset_x,         plane_half_height,      slot_back_z},
                {slot_neck_outer_x + offset_x,          -plane_half_height,     slot_back_z}};
            mesh.vertices.insert(mesh.vertices.end(), vertices.begin(), vertices.end());

            // Indices for this dovetail
            std::vector<Vec3i32> base_indices = {
                // above view
                {8,7,10}, {8,10,9},     // lower part
                {5,8,7}, {5,7,6},       // left side
                {4,10,9}, {4,9,5},      // right side
                {1,0,6}, {1,6,5},{1,5,2}, {2,5,4}, {2,4,3},   // upper part
                // under view
                {11,12,18}, {18,12,17}, {17,12,16}, {16,12,13}, {16,13,15}, {15,13,14},   // upper part
                {21,16,15}, {21,15,22}, // right side
                {19,18,17}, {19,17,20}, // left side
                {19,20,21}, {19,21,22}, // lower part  
                // left edge
                {1,12,11}, {1,11,0},
                // front edge
                {0,11,18}, {0,18,6}, {7,19,18}, {7,18,6}, {7,19,22}, {7,22,10}, {10,22,15}, {10,15,4}, {4,15,14}, {4,14,3},
                // right edge
                {3,14,13}, {3,14,2},
                // back edge
                {2,13,12}, {2,12,1}, {5,16,21}, {5,21,9}, {9,21,20}, {9,20,8}, {5,17,20}, {5,20,8}
            };
            std::vector<Vec3i32> indices      = offset_indices(base_indices, vertex_index_offset);

            mesh.indices.insert(mesh.indices.end(), indices.begin(), indices.end());
        }
    }

    return mesh;
}

void GLGizmoCut3D::render_cut_plane()
{
    if (cut_line_processing())
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("flat");
    if (shader == nullptr)
        return;

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_CULL_FACE));
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));

    shader->start_using();

    const Camera& camera = wxGetApp().plater()->get_camera();

    shader->set_uniform("projection_matrix", camera.get_projection_matrix());

    ColorRGBA cp_clr = can_perform_cut() && has_valid_groove() ? CUT_PLANE_DEF_COLOR : CUT_PLANE_ERR_COLOR;
    if (m_mode == size_t(CutMode::cutTongueAndGroove))
        cp_clr.a(cp_clr.a() - 0.1f);
    m_plane.model.set_color(cp_clr);

    const Transform3d view_model_matrix = camera.get_view_matrix() * translation_transform(m_plane_center) * m_rotation_m;
    shader->set_uniform("view_model_matrix", view_model_matrix);
    m_plane.model.render();

    glsafe(::glEnable(GL_CULL_FACE));
    glsafe(::glDisable(GL_BLEND));

    shader->stop_using();
}

static double get_half_size(double size)
{
    return std::max(size * 0.35, 0.05);
}

static double get_dragging_half_size(double size)
{
    return get_half_size(size) * 1.25;
}

void GLGizmoCut3D::render_model(GLModel& model, const ColorRGBA& color, Transform3d view_model_matrix)
{
    GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light");
    if (shader) {
        shader->start_using();

        shader->set_uniform("view_model_matrix", view_model_matrix);
        shader->set_uniform("emission_factor", 0.2f);
        shader->set_uniform("projection_matrix", wxGetApp().plater()->get_camera().get_projection_matrix());

        model.set_color(color);
        model.render();

        shader->stop_using();
    }
}

void GLGizmoCut3D::render_line(GLModel& line_model, const ColorRGBA& color, Transform3d view_model_matrix, float width)
{
    GLShaderProgram* shader = wxGetApp().get_shader("flat");
    if (shader) {
        shader->start_using();

        shader->set_uniform("view_model_matrix", view_model_matrix);
        shader->set_uniform("projection_matrix", wxGetApp().plater()->get_camera().get_projection_matrix());
        shader->set_uniform("width", width);

        line_model.set_color(color);
        line_model.render();

        shader->stop_using();
    }
}

void GLGizmoCut3D::render_rotation_snapping(GrabberID axis, const ColorRGBA& color)
{
    GLShaderProgram* line_shader = wxGetApp().get_shader("flat");
    if (!line_shader)
        return;

    const Camera& camera = wxGetApp().plater()->get_camera();
    Transform3d view_model_matrix = camera.get_view_matrix() * translation_transform(m_plane_center) * m_start_dragging_m;

    if (axis == X)
        view_model_matrix = view_model_matrix * rotation_transform(0.5 * PI * Vec3d::UnitY()) * rotation_transform(-PI * Vec3d::UnitZ());
    else if (axis == Y)
        view_model_matrix = view_model_matrix * rotation_transform(-0.5 * PI * Vec3d::UnitZ()) * rotation_transform(-0.5 * PI * Vec3d::UnitY());
    else
        view_model_matrix = view_model_matrix * rotation_transform(-0.5 * PI * Vec3d::UnitZ());

    line_shader->start_using();
    line_shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    line_shader->set_uniform("view_model_matrix", view_model_matrix);
    line_shader->set_uniform("width", 0.25f);

    m_circle.render();
    m_scale.render();
    m_snap_radii.render();
    m_reference_radius.render();
    if (m_dragging) {
        line_shader->set_uniform("width", 1.5f);
        m_angle_arc.set_color(color);
        m_angle_arc.render();
    }

    line_shader->stop_using();
}

void GLGizmoCut3D::render_grabber_connection(const ColorRGBA& color, Transform3d view_matrix, double line_len_koef/* = 1.0*/)
{
    const Transform3d line_view_matrix = view_matrix * scale_transform(Vec3d(1.0, 1.0, line_len_koef * m_grabber_connection_len));

    render_line(m_grabber_connection, color, line_view_matrix, 0.2f);
};

void GLGizmoCut3D::render_cut_plane_grabbers()
{
    glsafe(::glClear(GL_DEPTH_BUFFER_BIT));

    ColorRGBA color = ColorRGBA::GRAY();

    const Transform3d view_matrix = wxGetApp().plater()->get_camera().get_view_matrix() * translation_transform(m_plane_center) * m_rotation_m;

    const double mean_size = get_grabber_mean_size(m_bounding_box);
    double size;

    const bool no_xy_dragging = m_dragging && m_hover_id == CutPlane;

    if (!no_xy_dragging && m_hover_id != CutPlaneZRotation && m_hover_id != CutPlaneXMove && m_hover_id != CutPlaneYMove) {
        render_grabber_connection(GRABBER_COLOR, view_matrix);

        // render sphere grabber
        size = m_dragging ? get_dragging_half_size(mean_size) : get_half_size(mean_size);
        color = m_hover_id == Y ? ui_colors().axes[Y] : // ORCA match axis colors
                m_hover_id == X ? ui_colors().axes[X] : // ORCA match axis colors
                m_hover_id == Z ? GRABBER_COLOR                     :   ColorRGBA::GRAY();
        render_model(m_sphere.model, color, view_matrix * translation_transform(m_grabber_connection_len * Vec3d::UnitZ()) * scale_transform(size));
    }

    const bool no_xy_grabber_hovered = !m_dragging && (m_hover_id < 0 || m_hover_id == CutPlane);

    // render X grabber

    if (no_xy_grabber_hovered || m_hover_id == X)
    {
        size = m_dragging && m_hover_id == X ? get_dragging_half_size(mean_size) : get_half_size(mean_size);
        const Vec3d cone_scale = Vec3d(0.75 * size, 0.75 * size, 1.8 * size);
        //color = m_hover_id == X ? complementary(ColorRGBA::X()) : ColorRGBA::X();
        color = ui_colors().axes[X]; // ORCA match axis colors

        if (m_hover_id == X) {
            render_grabber_connection(color, view_matrix);
            render_rotation_snapping(X, color);
        }

        Vec3d offset = Vec3d(0.0, 1.25 * size, m_grabber_connection_len);
        render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitX()) * scale_transform(cone_scale));
        offset = Vec3d(0.0, -1.25 * size, m_grabber_connection_len);
        render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitX()) * scale_transform(cone_scale));
    }

    // render Y grabber

    if (no_xy_grabber_hovered || m_hover_id == Y)
    {
        size = m_dragging && m_hover_id == Y ? get_dragging_half_size(mean_size) : get_half_size(mean_size);
        const Vec3d cone_scale = Vec3d(0.75 * size, 0.75 * size, 1.8 * size);
        //color = m_hover_id == Y ? complementary(ColorRGBA::Y()) : ColorRGBA::Y();
        color = ui_colors().axes[Y]; // ORCA match axis colors

        if (m_hover_id == Y) {
            render_grabber_connection(color, view_matrix);
            render_rotation_snapping(Y, color);
        }

        Vec3d offset = Vec3d(1.25 * size, 0.0, m_grabber_connection_len);
        render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));
        offset = Vec3d(-1.25 * size, 0.0, m_grabber_connection_len);
        render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));
    }

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {

        // render CutPlaneZRotation grabber

        if (no_xy_grabber_hovered || m_hover_id == CutPlaneZRotation)
        {
            size = 0.75 * (m_dragging ? get_dragging_half_size(mean_size) : get_half_size(mean_size));
            color = ui_colors().axes[Z]; // ORCA match axis colors
            const ColorRGBA cp_color = m_hover_id == CutPlaneZRotation ? color : m_plane.model.get_color();

            const double grabber_shift = -1.75 * m_grabber_connection_len;

            render_model(m_sphere.model, cp_color, view_matrix * translation_transform(grabber_shift * Vec3d::UnitY()) * scale_transform(size));

            if (m_hover_id == CutPlaneZRotation) {
                const Vec3d cone_scale = Vec3d(0.75 * size, 0.75 * size, 1.8 * size);

                render_rotation_snapping(CutPlaneZRotation, color);
                render_grabber_connection(GRABBER_COLOR, view_matrix * rotation_transform(0.5 * PI * Vec3d::UnitX()), 1.75);

                Vec3d offset = Vec3d(1.25 * size, grabber_shift, 0.0);
                render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));
                offset = Vec3d(-1.25 * size, grabber_shift, 0.0);
                render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));
            }
        }

        const double xy_connection_len = 0.75 * m_grabber_connection_len;

        // render CutPlaneXMove grabber

        if (no_xy_grabber_hovered || m_hover_id == CutPlaneXMove)
        {
            size = (m_dragging ? get_dragging_half_size(mean_size) : get_half_size(mean_size));
            color = m_hover_id == CutPlaneXMove ? ui_colors().axes[X] : m_plane.model.get_color(); // ORCA match axis colors

            render_grabber_connection(GRABBER_COLOR, view_matrix * rotation_transform(0.5 * PI * Vec3d::UnitY()), 0.75);

            Vec3d offset = xy_connection_len * Vec3d::UnitX() - 0.5 * size * Vec3d::Ones();
            render_model(m_cube.model, color, view_matrix * translation_transform(offset) * scale_transform(size));

            const Vec3d cone_scale = Vec3d(0.5 * size, 0.5 * size, 1.8 * size);

            offset = (size + xy_connection_len) * Vec3d::UnitX();
            render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));
        }

        // render CutPlaneYMove grabber

        if (m_groove.angle > 0.0f && (no_xy_grabber_hovered || m_hover_id == CutPlaneYMove))
        {
            size = (m_dragging ? get_dragging_half_size(mean_size) : get_half_size(mean_size));
            color = m_hover_id == CutPlaneYMove ? ui_colors().axes[Y] : m_plane.model.get_color(); // ORCA match axis colors

            render_grabber_connection(GRABBER_COLOR, view_matrix * rotation_transform(-0.5 * PI * Vec3d::UnitX()), 0.75);

            Vec3d offset = xy_connection_len * Vec3d::UnitY() - 0.5 * size * Vec3d::Ones();
            render_model(m_cube.model, color, view_matrix * translation_transform(offset) * scale_transform(size));

            const Vec3d cone_scale = Vec3d(0.5 * size, 0.5 * size, 1.8 * size);

            offset = (size + xy_connection_len) * Vec3d::UnitY();
            render_model(m_cone.model, color, view_matrix * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitX()) * scale_transform(cone_scale));
        }
    }
}

void GLGizmoCut3D::render_cut_line()
{
    if (!cut_line_processing() || m_line_end.isApprox(Vec3d::Zero()))
        return;

    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glClear(GL_DEPTH_BUFFER_BIT));

    m_cut_line.reset();
    m_cut_line.init_from(its_make_line((Vec3f)m_line_beg.cast<float>(), (Vec3f)m_line_end.cast<float>()));

    render_line(m_cut_line, GRABBER_COLOR, wxGetApp().plater()->get_camera().get_view_matrix(), 0.25f);
}

bool GLGizmoCut3D::on_init()
{
    m_grabbers.emplace_back();
    m_shortcut = Shortcut::GizmoCut;

    // initiate info shortcuts
    const wxString ctrl  = GUI::shortkey_ctrl_prefix();
    const wxString alt   = GUI::shortkey_alt_prefix();
    const wxString shift = GUI::shortkey_shift_prefix();

    m_shortcuts_cut = {
        {_L("Drag"),                        _L("Move cut line")},
        {shift + _L("Drag"),                _L("Draw cut line")}
    };

    m_shortcuts_connector = {
        {_L("Left mouse button"),           _L("Add connector")},
        {_L("Right mouse button"),          _L("Remove connector")},
        {_L("Drag"),                        _L("Move connector")},
        {shift + _L("Left mouse button"),   _L("Add connector to selection")},
        {alt + _L("Left mouse button"),     _L("Remove connector from selection")},
        {ctrl + "A",                        _L("Select all connectors")},
    };

    return true;
}

void GLGizmoCut3D::on_load(cereal::BinaryInputArchive& ar)
{
    size_t mode;
    float groove_depth;
    float groove_width;
    float groove_flaps_angle;
    float groove_angle;
    float groove_depth_tolerance;
    float groove_width_tolerance;
    int   groove_count;
    float groove_gap;

    ar( m_keep_upper, m_keep_lower, m_rotate_lower, m_rotate_upper, m_hide_cut_plane, mode, m_connectors_editing,
        m_ar_plane_center, m_rotation_m,
        groove_depth, groove_width, groove_flaps_angle, groove_angle, groove_depth_tolerance, groove_width_tolerance,
        groove_count, groove_gap);

    m_start_dragging_m = m_rotation_m;

    m_transformed_bounding_box = transformed_bounding_box(m_ar_plane_center, m_rotation_m);
    set_center_pos(m_ar_plane_center);

    // Restored in every mode, so an undo that also changes the mode brings them back too.
    const bool groove_changed = !is_approx(m_groove.depth          , groove_depth) ||
                                !is_approx(m_groove.width          , groove_width) ||
                                !is_approx(m_groove.flaps_angle    , groove_flaps_angle) ||
                                !is_approx(m_groove.angle          , groove_angle) ||
                                !is_approx(m_groove.depth_tolerance, groove_depth_tolerance) ||
                                !is_approx(m_groove.width_tolerance, groove_width_tolerance) ||
                                m_groove_count != groove_count ||
                                !is_approx(m_groove_gap, groove_gap);
    if (groove_changed) {
        m_groove.depth          = groove_depth;
        m_groove.width          = groove_width;
        m_groove.flaps_angle    = groove_flaps_angle;
        m_groove.angle          = groove_angle;
        m_groove.depth_tolerance= groove_depth_tolerance;
        m_groove.width_tolerance= groove_width_tolerance;
        m_groove_count          = groove_count;
        m_groove_gap            = groove_gap;
    }

    if (m_mode != mode)
        switch_to_mode(mode);
    else if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {
        if (groove_changed)
            update_plane_model();
        reset_cut_by_contours();
    }

    m_parent.request_extra_frame();
}

void GLGizmoCut3D::on_save(cereal::BinaryOutputArchive& ar) const
{ 
    ar( m_keep_upper, m_keep_lower, m_rotate_lower, m_rotate_upper, m_hide_cut_plane, m_mode, m_connectors_editing,
        m_ar_plane_center, m_start_dragging_m,
        m_groove.depth, m_groove.width, m_groove.flaps_angle, m_groove.angle, m_groove.depth_tolerance, m_groove.width_tolerance,
        m_groove_count, m_groove_gap);
}

std::string GLGizmoCut3D::on_get_name() const
{
    return _u8L_CONTEXT("Cut", "Cut tool");
}

void GLGizmoCut3D::apply_color_clip_plane_colors()
{
    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        m_parent.set_color_clip_plane_colors({ CUT_PLANE_DEF_COLOR , CUT_PLANE_DEF_COLOR });
    else
        m_parent.set_color_clip_plane_colors({ upper_part_color() , lower_part_color() });
}

void GLGizmoCut3D::on_set_state()
{
    if (m_curve)
        m_curve_tool->start_over();
    if (m_state == On) {
        m_parent.set_use_color_clip_plane(!m_curve);
        if (m_curve)
            m_parent.toggle_model_objects_visibility(true);

        update_bb();
        m_connectors_editing = !m_selected.empty();
        m_transformed_bounding_box = transformed_bounding_box(m_plane_center, m_rotation_m);

        // initiate archived values
        m_ar_plane_center   = m_plane_center;
        m_start_dragging_m  = m_rotation_m;
        if (!m_curve) // no cut plane in Curve mode, its parts are not split by contours
            reset_cut_by_contours();

        m_parent.request_extra_frame();
    }
    else {
        if (auto oc = m_c->object_clipper()) {
            oc->set_behavior(true, true, 0.);
            oc->release();
        }
        m_selected.clear();
        m_parent.set_use_color_clip_plane(false);
        //m_c->selection_info()->set_use_shift(false);

        // Make sure that the part selection data are released when the gizmo is closed.
        // The CallAfter is needed because in perform_cut, the gizmo is closed BEFORE
        // the cut is performed (because of undo/redo snapshots), so the data would
        // be deleted prematurely.
        if (m_part_selection.valid())
            wxGetApp().CallAfter([this]() { m_part_selection = PartSelection(); });
    }
}

void GLGizmoCut3D::on_register_raycasters_for_picking()
{
 //   assert(m_raycasters.empty());
    if (!m_raycasters.empty())
        on_unregister_raycasters_for_picking();
    if (m_curve)
        return; // the Curve tool picks on the mesh itself
    // the gizmo grabbers are rendered on top of the scene, so the raytraced picker should take it into account
    m_parent.set_raycaster_gizmos_on_top(true);

    init_picking_models();

    if (m_connectors_editing) {
        if (CommonGizmosDataObjects::SelectionInfo* si = m_c->selection_info()) {
            const CutConnectors& connectors = si->model_object()->cut_connectors;
            for (int i = 0; i < int(connectors.size()); ++i)
                m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, i + m_connectors_group_id, *(m_shapes[connectors[i].attribs]).mesh_raycaster, Transform3d::Identity()));
        }
    }
    else if (!cut_line_processing()) {
        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, X, *m_cone.mesh_raycaster, Transform3d::Identity()));
        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, X, *m_cone.mesh_raycaster, Transform3d::Identity()));

        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, Y, *m_cone.mesh_raycaster, Transform3d::Identity()));
        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, Y, *m_cone.mesh_raycaster, Transform3d::Identity()));

        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, Z, *m_sphere.mesh_raycaster, Transform3d::Identity()));

        m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::FallbackGizmo, CutPlane, *m_plane.mesh_raycaster, Transform3d::Identity()));

        if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {
            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneZRotation, *m_sphere.mesh_raycaster, Transform3d::Identity()));
            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneZRotation, *m_cone.mesh_raycaster, Transform3d::Identity()));
            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneZRotation, *m_cone.mesh_raycaster, Transform3d::Identity()));

            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneXMove, *m_cube.mesh_raycaster, Transform3d::Identity()));
            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneXMove, *m_cone.mesh_raycaster, Transform3d::Identity()));

            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneYMove, *m_cube.mesh_raycaster, Transform3d::Identity()));
            m_raycasters.emplace_back(m_parent.add_raycaster_for_picking(SceneRaycaster::EType::Gizmo, CutPlaneYMove, *m_cone.mesh_raycaster, Transform3d::Identity()));
        }
    }

    update_raycasters_for_picking_transform();
}

void GLGizmoCut3D::on_unregister_raycasters_for_picking()
{
    m_parent.remove_raycasters_for_picking(SceneRaycaster::EType::Gizmo);
    m_parent.remove_raycasters_for_picking(SceneRaycaster::EType::FallbackGizmo);
    m_raycasters.clear();
    // the gizmo grabbers are rendered on top of the scene, so the raytraced picker should take it into account
    m_parent.set_raycaster_gizmos_on_top(false);
}

void GLGizmoCut3D::update_raycasters_for_picking()
{
    on_unregister_raycasters_for_picking();
    on_register_raycasters_for_picking();
}

void GLGizmoCut3D::set_volumes_picking_state(bool state)
{
    std::vector<std::shared_ptr<SceneRaycasterItem>>* raycasters = m_parent.get_raycasters_for_picking(SceneRaycaster::EType::Volume);
    if (raycasters != nullptr) {
        const Selection& selection = m_parent.get_selection();
        const Selection::IndicesList ids = selection.get_volume_idxs();
        for (unsigned int id : ids) {
            const GLVolume* v = selection.get_volume(id);
            auto it = std::find_if(raycasters->begin(), raycasters->end(), [v](std::shared_ptr<SceneRaycasterItem> item) { return item->get_raycaster() == v->mesh_raycaster.get(); });
            if (it != raycasters->end())
                (*it)->set_active(state);
        }
    }
}

void GLGizmoCut3D::update_raycasters_for_picking_transform()
{
    if (m_connectors_editing) {
        CommonGizmosDataObjects::SelectionInfo* si = m_c->selection_info();
        if (!si) 
            return;
        const ModelObject* mo = si->model_object();
        const CutConnectors& connectors = mo->cut_connectors;
        if (connectors.empty())
            return;
        auto inst_id = m_c->selection_info()->get_active_instance();
        if (inst_id < 0)
            return;

        const Vec3d& instance_offset = mo->instances[inst_id]->get_offset();
        const double sla_shift = double(m_c->selection_info()->get_sla_shift());

        const bool looking_forward = is_looking_forward();

        for (size_t i = 0; i < connectors.size(); ++i) {
            const CutConnector& connector = connectors[i];

            float height = connector.height;
            // recalculate connector position to world position
            Vec3d pos = connector.pos + instance_offset;
            if (connector.attribs.type == CutConnectorType::Dowel &&
                connector.attribs.style == CutConnectorStyle::Prism) {
                height = 0.05f;
                if (!looking_forward)
                    pos += 0.05 * m_clp_normal;
            }
            pos[Z] += sla_shift;

            const Transform3d scale_trafo = scale_transform(Vec3f(connector.radius, connector.radius, height).cast<double>());
            m_raycasters[i]->set_transform(translation_transform(pos) * m_rotation_m * scale_trafo);
        }
    }
    else if (!cut_line_processing()){
        const Transform3d trafo = translation_transform(m_plane_center) * m_rotation_m;

        const BoundingBoxf3 box = m_bounding_box;

        const double size = get_half_size(get_grabber_mean_size(box));
        Vec3d scale = Vec3d(0.75 * size, 0.75 * size, 1.8 * size);

        int id = 0;

        Vec3d offset = Vec3d(0.0, 1.25 * size, m_grabber_connection_len);
        m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitX()) * scale_transform(scale));
        offset = Vec3d(0.0, -1.25 * size, m_grabber_connection_len);
        m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitX()) * scale_transform(scale));

        offset = Vec3d(1.25 * size, 0.0, m_grabber_connection_len);
        m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(scale));
        offset = Vec3d(-1.25 * size, 0.0, m_grabber_connection_len);
        m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitY()) * scale_transform(scale));

        m_raycasters[id++]->set_transform(trafo * translation_transform(m_grabber_connection_len * Vec3d::UnitZ()) * scale_transform(size));

        m_raycasters[id++]->set_transform(trafo);

        if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {

            double grabber_y_shift = -1.75 * m_grabber_connection_len;

            m_raycasters[id++]->set_transform(trafo * translation_transform(grabber_y_shift * Vec3d::UnitY()) * scale_transform(size));

            offset = Vec3d(1.25 * size, grabber_y_shift, 0.0);
            m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(scale));
            offset = Vec3d(-1.25 * size, grabber_y_shift, 0.0);
            m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitY()) * scale_transform(scale));

            const double xy_connection_len = 0.75 * m_grabber_connection_len;
            const Vec3d cone_scale = Vec3d(0.5 * size, 0.5 * size, 1.8 * size);

            offset = xy_connection_len * Vec3d::UnitX() - 0.5 * size * Vec3d::Ones();
            m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * scale_transform(size));
            offset = (size + xy_connection_len) * Vec3d::UnitX();
            m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(0.5 * PI * Vec3d::UnitY()) * scale_transform(cone_scale));

            if (m_groove.angle > 0.0f) {
                offset = xy_connection_len * Vec3d::UnitY() - 0.5 * size * Vec3d::Ones();
                m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * scale_transform(size));
                offset = (size + xy_connection_len) * Vec3d::UnitY();
                m_raycasters[id++]->set_transform(trafo * translation_transform(offset) * rotation_transform(-0.5 * PI * Vec3d::UnitX()) * scale_transform(cone_scale));
            }
            else {
                // discard transformation for CutPlaneYMove grabbers
                m_raycasters[id++]->set_transform(Transform3d::Identity());
                m_raycasters[id++]->set_transform(Transform3d::Identity());
            }
        }
    }
}

void GLGizmoCut3D::update_plane_model()
{
    m_plane.reset();
    on_unregister_raycasters_for_picking();

    init_picking_models();
}

void GLGizmoCut3D::on_set_hover_id() 
{
}

bool GLGizmoCut3D::on_is_activable() const
{
    const Selection& selection = m_parent.get_selection();
    const int object_idx = selection.get_object_idx();
    if (object_idx < 0 || selection.is_wipe_tower())
        return false;

    if (const ModelObject* mo = wxGetApp().plater()->model().objects[object_idx];
        mo->is_cut() && mo->volumes.size() == 1) {
        const ModelVolume* volume = mo->volumes[0];
        if (volume->is_cut_connector() && volume->cut_info.connector_type == CutConnectorType::Dowel)
            return false;
    }

    // This is assumed in GLCanvas3D::do_rotate, do not change this
    // without updating that function too.
    return selection.is_single_full_instance() && !m_parent.is_layers_editing_enabled();
}

bool GLGizmoCut3D::on_is_selectable() const
{
    return wxGetApp().get_mode() != comSimple;
}

Vec3d GLGizmoCut3D::mouse_position_in_local_plane(GrabberID axis, const Linef3& mouse_ray) const
{
    double half_pi = 0.5 * PI;

    Transform3d m = Transform3d::Identity();

    switch (axis)
    {
    case X:
    {
        m.rotate(Eigen::AngleAxisd(half_pi, Vec3d::UnitZ()));
        m.rotate(Eigen::AngleAxisd(-half_pi, Vec3d::UnitY()));
        break;
    }
    case Y:
    {
        m.rotate(Eigen::AngleAxisd(half_pi, Vec3d::UnitY()));
        m.rotate(Eigen::AngleAxisd(half_pi, Vec3d::UnitZ()));
        break;
    }
    case Z:
    default:
    {
        // no rotation applied
        break;
    }
    }

    m = m * m_start_dragging_m.inverse();
    m.translate(-m_plane_center);

    return transform(mouse_ray, m).intersect_plane(0.0);
}

void GLGizmoCut3D::dragging_grabber_move(const GLGizmoBase::UpdateData &data)
{
    Vec3d starting_drag_position;
    if (m_hover_id == Z)
        starting_drag_position = translation_transform(m_plane_center) * m_rotation_m * (m_grabber_connection_len * Vec3d::UnitZ());
    else
        starting_drag_position = m_cut_plane_start_move_pos;

    double projection  = 0.0;

    Vec3d starting_vec = m_rotation_m * (m_hover_id == CutPlaneXMove ? Vec3d::UnitX() : m_hover_id == CutPlaneYMove ? Vec3d::UnitY() : Vec3d::UnitZ());
    if (starting_vec.norm() != 0.0) {
        const Vec3d mouse_dir = data.mouse_ray.unit_vector();
        // finds the intersection of the mouse ray with the plane parallel to the camera viewport and passing through the starting position
        // use ray-plane intersection see i.e. https://en.wikipedia.org/wiki/Line%E2%80%93plane_intersection algebraic form
        // in our case plane normal and ray direction are the same (orthogonal view)
        // when moving to perspective camera the negative z unit axis of the camera needs to be transformed in world space and used as plane normal
        const Vec3d inters = data.mouse_ray.a + (starting_drag_position - data.mouse_ray.a).dot(mouse_dir) * mouse_dir;
        // vector from the starting position to the found intersection
        const Vec3d inters_vec = inters - starting_drag_position;

        starting_vec.normalize();
        // finds projection of the vector along the staring direction
        projection = inters_vec.dot(starting_vec);
    }
    if (Slic3r::GUI::get_key_state(WXK_SHIFT))
        projection = m_snap_step * std::round(projection / m_snap_step);

    const Vec3d shift = starting_vec * projection;
    if (shift != Vec3d::Zero())
        reset_cut_by_contours();

    // move  cut plane center
    set_center(m_plane_center + shift, true);

    m_was_cut_plane_dragged = true;
}

void GLGizmoCut3D::dragging_grabber_rotation(const GLGizmoBase::UpdateData &data)
{
    const Vec2d mouse_pos = to_2d(mouse_position_in_local_plane((GrabberID)m_hover_id, data.mouse_ray));

    const Vec2d orig_dir = Vec2d::UnitX();
    const Vec2d new_dir  = mouse_pos.normalized();

    const double two_pi = 2.0 * PI;

    double theta = ::acos(std::clamp(new_dir.dot(orig_dir), -1.0, 1.0));
    if (cross2(orig_dir, new_dir) < 0.0)
        theta = two_pi - theta;

    const double len = mouse_pos.norm();
    // snap to coarse snap region
    if (m_snap_coarse_in_radius <= len && len <= m_snap_coarse_out_radius) {
        const double step = two_pi / double(SnapRegionsCount);
        theta             = step * std::round(theta / step);
    }
    // snap to fine snap region (scale)
    else if (m_snap_fine_in_radius <= len && len <= m_snap_fine_out_radius) {
        const double step = two_pi / double(ScaleStepsCount);
        theta             = step * std::round(theta / step);
    }

    if (is_approx(theta, two_pi))
        theta = 0.0;
    if (m_hover_id != Y)
        theta += 0.5 * PI;

    if (!is_approx(theta, 0.0))
        reset_cut_by_contours();

    Vec3d rotation = Vec3d::Zero();
    rotation[m_hover_id == CutPlaneZRotation ? Z : m_hover_id] = theta;

    const Transform3d rotation_tmp = m_start_dragging_m * rotation_transform(rotation);
    const bool update_tbb = !m_rotation_m.rotation().isApprox(rotation_tmp.rotation());
    m_rotation_m = rotation_tmp;
    if (update_tbb)
        m_transformed_bounding_box = transformed_bounding_box(m_plane_center, m_rotation_m);

    m_angle = theta;
    while (m_angle > two_pi)
        m_angle -= two_pi;
    if (m_angle < 0.0)
        m_angle += two_pi;

    update_clipper();
}

void GLGizmoCut3D::dragging_connector(const GLGizmoBase::UpdateData &data)
{
    CutConnectors&          connectors = m_c->selection_info()->model_object()->cut_connectors;
    Vec3d                   pos;
    Vec3d                   pos_world;

    if (unproject_on_cut_plane(data.mouse_pos.cast<double>(), pos, pos_world)) {
        connectors[m_hover_id - m_connectors_group_id].pos = pos;
        update_raycasters_for_picking_transform();
    }
}

void GLGizmoCut3D::on_dragging(const UpdateData& data)
{
    if (m_hover_id < 0)
        return;
    if (m_hover_id == Z || m_hover_id == CutPlane || m_hover_id == CutPlaneXMove || m_hover_id == CutPlaneYMove)
        dragging_grabber_move(data);
    else if (m_hover_id == X || m_hover_id == Y || m_hover_id == CutPlaneZRotation)
        dragging_grabber_rotation(data);
    else if (m_hover_id >= m_connectors_group_id && m_connector_mode == CutConnectorMode::Manual)
        dragging_connector(data);
    check_and_update_connectors_state();

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        reset_cut_by_contours();
}

void GLGizmoCut3D::on_start_dragging()
{
    m_angle = 0.0;
    if (m_hover_id >= m_connectors_group_id && m_connector_mode == CutConnectorMode::Manual)
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Move connector"), UndoRedo::SnapshotType::GizmoAction);

    if (m_hover_id == X || m_hover_id == Y || m_hover_id == CutPlaneZRotation)
        m_start_dragging_m = m_rotation_m;
}

void GLGizmoCut3D::on_stop_dragging()
{
    if (m_hover_id == X || m_hover_id == Y || m_hover_id == CutPlaneZRotation) {
        m_angle_arc.reset();
        m_angle = 0.0;
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Rotate cut plane"), UndoRedo::SnapshotType::GizmoAction);
        m_start_dragging_m = m_rotation_m;
    }
    else if (m_hover_id == Z || m_hover_id == CutPlane || m_hover_id == CutPlaneXMove|| m_hover_id == CutPlaneYMove) {
        if (m_was_cut_plane_dragged)
            Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Move cut plane"), UndoRedo::SnapshotType::GizmoAction);
        m_ar_plane_center = m_plane_center;
    }

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        reset_cut_by_contours();
    //check_and_update_connectors_state();
}

void GLGizmoCut3D::set_center_pos(const Vec3d& center_pos, bool update_tbb /*=false*/)
{
    BoundingBoxf3 tbb = m_transformed_bounding_box;
    if (update_tbb) {
        Vec3d normal = m_rotation_m.inverse() * Vec3d(m_plane_center - center_pos);
        tbb.translate(normal.z() * Vec3d::UnitZ());
    }

    bool can_set_center_pos = false;
    {
        double limit_val = /*CutMode(m_mode) == CutMode::cutTongueAndGroove ? 0.5 * double(m_groove.depth) : */0.5;
        if (tbb.max.z() > -limit_val && tbb.min.z() < limit_val)
            can_set_center_pos = true;
        else {
            const double old_dist = (m_bb_center - m_plane_center).norm();
            const double new_dist = (m_bb_center - center_pos).norm();
            // check if forcing is reasonable
            if (new_dist < old_dist)
                can_set_center_pos = true;
        }
    }

    if (can_set_center_pos) {
        m_transformed_bounding_box = tbb;
        m_plane_center = center_pos;
        m_center_offset = m_plane_center - m_bb_center;
    }
}

BoundingBoxf3 GLGizmoCut3D::bounding_box() const
{
    BoundingBoxf3 ret;
    const Selection& selection = m_parent.get_selection();
    const Selection::IndicesList& idxs = selection.get_volume_idxs();
    for (unsigned int i : idxs) {
        const GLVolume* volume = selection.get_volume(i);
        // respect just to the solid parts for FFF and ignore pad and supports for SLA
        if (!volume->is_modifier && !volume->is_sla_pad() && !volume->is_sla_support())
            ret.merge(volume->transformed_convex_hull_bounding_box());
    }
    return ret;
}

BoundingBoxf3 GLGizmoCut3D::transformed_bounding_box(const Vec3d& plane_center, const Transform3d& rotation_m/* = Transform3d::Identity()*/) const
{
    const Selection& selection = m_parent.get_selection();

    const auto first_volume = selection.get_first_volume();
    Vec3d instance_offset   = first_volume->get_instance_offset();
    instance_offset[Z]     += first_volume->get_sla_shift_z();

    const auto cut_matrix = Transform3d::Identity() * rotation_m.inverse() * translation_transform(instance_offset - plane_center);

    const Selection::IndicesList& idxs = selection.get_volume_idxs();
    BoundingBoxf3 ret;
    for (unsigned int i : idxs) {
        const GLVolume* volume = selection.get_volume(i);
        // respect just to the solid parts for FFF and ignore pad and supports for SLA
        if (!volume->is_modifier && !volume->is_sla_pad() && !volume->is_sla_support()) {

            const auto instance_matrix = volume->get_instance_transformation().get_matrix_no_offset();
            auto volume_trafo = instance_matrix * volume->get_volume_transformation().get_matrix();
            ret.merge(volume->transformed_convex_hull_bounding_box(cut_matrix * volume_trafo));
        }
    }
    return ret;
}

void GLGizmoCut3D::update_bb()
{
    const BoundingBoxf3 box = bounding_box();
    if (!box.defined)
        return;
    if (!m_max_pos.isApprox(box.max) || !m_min_pos.isApprox(box.min)) {

        m_bounding_box = box;

        // check, if mode is set to Planar, when object has a connectors
        if (const int object_idx = m_parent.get_selection().get_object_idx();
            object_idx >= 0 && !wxGetApp().plater()->model().objects[object_idx]->cut_connectors.empty())
            m_mode = size_t(CutMode::cutPlanar);

        invalidate_cut_plane();
        reset_cut_by_contours();
        apply_color_clip_plane_colors();

        m_max_pos = box.max;
        m_min_pos = box.min;
        m_bb_center = box.center();
        m_transformed_bounding_box = transformed_bounding_box(m_bb_center);
        if (box.contains(m_center_offset))
            set_center_pos(m_bb_center + m_center_offset);
        else
            set_center_pos(m_bb_center);

        m_contour_width = CutMode(m_mode) == CutMode::cutTongueAndGroove ? 0.f : 0.4f;

        m_radius = box.radius();
        m_grabber_connection_len = 0.5 * m_radius;// std::min<double>(0.75 * m_radius, 35.0);
        m_grabber_radius = m_grabber_connection_len * 0.85;

        m_snap_coarse_in_radius   = m_grabber_radius / 3.0;
        m_snap_coarse_out_radius  = m_snap_coarse_in_radius * 2.;
        m_snap_fine_in_radius     = m_grabber_connection_len * 0.85;
        m_snap_fine_out_radius    = m_grabber_connection_len * 1.15;

        // input params for cut with tongue and groove
        m_groove.depth = m_groove.depth_init = std::max(1.f , 0.5f * float(get_grabber_mean_size(m_bounding_box)));
        m_groove.width = m_groove.width_init = 4.0f * m_groove.depth;
        m_groove.flaps_angle = m_groove.flaps_angle_init = float(PI) / 3.f;
        m_groove.angle = m_groove.angle_init = 0.f;
        m_plane.reset();
        m_cone.reset();
        m_sphere.reset();
        m_cube.reset();
        m_grabber_connection.reset();
        m_circle.reset();
        m_scale.reset();
        m_snap_radii.reset();
        m_reference_radius.reset();

        on_unregister_raycasters_for_picking();

        clear_selection();
        if (CommonGizmosDataObjects::SelectionInfo* selection = m_c->selection_info();
            selection && selection->model_object())
            m_selected.resize(selection->model_object()->cut_connectors.size(), false);
    }
}

void GLGizmoCut3D::init_picking_models()
{
    if (!m_cone.model.is_initialized()) {
        indexed_triangle_set its = its_make_cone(1.0, 1.0, PI / 12.0);
        m_cone.model.init_from(its);
        m_cone.mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));
    }
    if (!m_sphere.model.is_initialized()) {
        indexed_triangle_set its = its_make_sphere(1.0, PI / 12.0);
        m_sphere.model.init_from(its);
        m_sphere.mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));
    }
    if (!m_cube.model.is_initialized()) {
        indexed_triangle_set its = its_make_cube(1., 1., 1.);
        m_cube.model.init_from(its);
        m_cube.mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));
    }

    if (!m_plane.model.is_initialized() && !m_hide_cut_plane && !m_connectors_editing) {
        const double cp_width = 0.02 * get_grabber_mean_size(m_bounding_box);
        indexed_triangle_set its = m_mode == size_t(CutMode::cutTongueAndGroove) ? its_make_groove_plane() :
                                   its_make_frustum_dowel((double)m_cut_plane_radius_koef * m_radius, cp_width, m_cut_plane_as_circle ? 180 : 4);

        m_plane.model.init_from(its);
        m_plane.mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));
    }

    if (m_shapes.empty())
        init_connector_shapes();
}

void GLGizmoCut3D::init_rendering_items()
{
    if (!m_grabber_connection.is_initialized())
        m_grabber_connection.init_from(its_make_line(Vec3f::Zero(), Vec3f::UnitZ()));
    if (!m_circle.is_initialized())
        init_from_circle(m_circle, m_grabber_radius);
    if (!m_scale.is_initialized())
        init_from_scale(m_scale, m_grabber_radius);
    if (!m_snap_radii.is_initialized())
        init_from_snap_radii(m_snap_radii, m_grabber_radius);
    if (!m_reference_radius.is_initialized()) {
        m_reference_radius.init_from(its_make_line(Vec3f::Zero(), m_grabber_connection_len * Vec3f::UnitX()));
        m_reference_radius.set_color(ColorRGBA::WHITE());
    }
    if (!m_angle_arc.is_initialized() || m_angle != 0.0)
        init_from_angle_arc(m_angle_arc, m_angle, m_grabber_connection_len);
}

void GLGizmoCut3D::render_clipper_cut()
{
    if (! m_connectors_editing)
        ::glDisable(GL_DEPTH_TEST);

    GLboolean cull_face = GL_FALSE;
    ::glGetBooleanv(GL_CULL_FACE, &cull_face);
    ::glDisable(GL_CULL_FACE);
    m_c->object_clipper()->render_cut(m_part_selection.get_ignored_contours_ptr());
    if (cull_face)
        ::glEnable(GL_CULL_FACE);

    if (! m_connectors_editing)
        ::glEnable(GL_DEPTH_TEST);
}

void GLGizmoCut3D::PartSelection::add_object(const ModelObject* object)
{
    m_model = Model();
    m_model.add_object(*object);

    const double sla_shift_z = wxGetApp().plater()->canvas3D()->get_selection().get_first_volume()->get_sla_shift_z();
    if (!is_approx(sla_shift_z, 0.)) {
        Vec3d inst_offset = model_object()->instances[m_instance_idx]->get_offset();
        inst_offset[Z] += sla_shift_z;
        model_object()->instances[m_instance_idx]->set_offset(inst_offset);
    }
}


GLGizmoCut3D::PartSelection::PartSelection(const ModelObject* mo, const Transform3d& cut_matrix, int instance_idx_in, const Vec3d& center, const Vec3d& normal, const CommonGizmosDataObjects::ObjectClipper& oc)
    : m_instance_idx(instance_idx_in)
{
    Cut cut(mo, instance_idx_in, cut_matrix);
    add_object(cut.perform_with_plane().front());

    const ModelVolumePtrs& volumes = model_object()->volumes;

    // split to parts
    for (int id = int(volumes.size())-1; id >= 0; id--)
        if (volumes[id]->is_splittable())
            volumes[id]->split(1, false); // No need to remap paint here, we do it later in perform_by_contour

    m_parts.clear();
    for (const ModelVolume* volume : volumes) {
        assert(volume != nullptr);
        m_parts.emplace_back(Part{GLModel(), MeshRaycaster(volume->mesh()), true, !volume->is_model_part()});
        m_parts.back().glmodel.set_color({ 0.f, 0.f, 1.f, 1.f });
        m_parts.back().glmodel.init_from(volume->mesh());

        // Now check whether this part is below or above the plane.
        Transform3d tr = (model_object()->instances[m_instance_idx]->get_matrix() * volume->get_matrix()).inverse();
        Vec3f pos = (tr * center).cast<float>();
        Vec3f norm = (tr.linear().inverse().transpose() * normal).cast<float>();
        for (const Vec3f& v : volume->mesh().its.vertices) {
            double p = (v - pos).dot(norm);
            if (std::abs(p) > EPSILON) {
                m_parts.back().selected = p > 0.;
                break;
            }
        }
    }

    // Now go through the contours and create a map from contours to parts.
    m_contour_points.clear();
    m_contour_to_parts.clear();
    m_debug_pts = std::vector<std::vector<Vec3d>>(m_parts.size(), std::vector<Vec3d>());
    if (std::vector<Vec3d> pts = oc.point_per_contour();! pts.empty()) {
        
        m_contour_to_parts.resize(pts.size());

        for (size_t pt_idx=0; pt_idx<pts.size(); ++pt_idx) {
            const Vec3d& pt = pts[pt_idx];
            const Vec3d dir = (center-pt).dot(normal) * normal;
            m_contour_points.emplace_back(dir + pt); // the result is in world coordinates.
            
            // Now, cast a ray from every contour point and see which volumes of the ones above
            // the plane are hit from the inside.
            for (size_t part_id=0; part_id<m_parts.size(); ++part_id) {
                const AABBMesh& aabb = m_parts[part_id].raycaster.get_aabb_mesh();
                const Transform3d& tr = (translation_transform(model_object()->instances[m_instance_idx]->get_offset()) * translation_transform(model_object()->volumes[part_id]->get_offset())).inverse();
                for (double d : {-1., 1.}) {
                    const Vec3d dir_mesh = d * tr.linear().inverse().transpose() * normal;
                    const Vec3d src = tr * (m_contour_points[pt_idx] + d*0.01 * normal);
                    AABBMesh::hit_result hit = aabb.query_ray_hit(src, dir_mesh);

                    m_debug_pts[part_id].emplace_back(src);

                    if (hit.is_inside()) {
                        // This part belongs to this point.
                        if (d == 1.)
                            m_contour_to_parts[pt_idx].first.emplace_back(part_id);
                        else
                            m_contour_to_parts[pt_idx].second.emplace_back(part_id);
                    }
                }
            }
        }

    }

    
    m_valid = true;
}

// In CutMode::cutTongueAndGroove we use PartSelection just for rendering
GLGizmoCut3D::PartSelection::PartSelection(const ModelObject* object, int instance_idx_in)
    : m_instance_idx (instance_idx_in)
{
    add_object(object);

    m_parts.clear();

    for (const ModelVolume* volume : object->volumes) {
        assert(volume != nullptr);
        m_parts.emplace_back(Part{ GLModel(), MeshRaycaster(volume->mesh()), true, !volume->is_model_part() });
        m_parts.back().glmodel.init_from(volume->mesh());

        // Now check whether this part is below or above the plane.
        m_parts.back().selected = volume->is_from_upper();
    }
    
    m_valid = true;
}

void GLGizmoCut3D::PartSelection::render(const Vec3d* normal, GLModel& sphere_model)
{
    if (! valid())
        return;

    const Camera&       camera          = wxGetApp().plater()->get_camera();

    if (GLShaderProgram* shader = wxGetApp().get_shader("gouraud_light")) {
        shader->start_using();
        shader->set_uniform("projection_matrix", camera.get_projection_matrix());
        shader->set_uniform("emission_factor", 0.f);

        // FIXME: Cache the transforms.

        const Vec3d         inst_offset     = model_object()->instances[m_instance_idx]->get_offset();
        const Transform3d   view_inst_matrix= camera.get_view_matrix() * translation_transform(inst_offset);

        const bool is_looking_forward = normal && camera.get_dir_forward().dot(*normal) < 0.05;

        for (size_t id=0; id<m_parts.size(); ++id) {
            if (!m_parts[id].is_modifier && normal && ((is_looking_forward && m_parts[id].selected) ||
                                                      (!is_looking_forward && !m_parts[id].selected)   ) )
                continue;
            shader->set_uniform("view_model_matrix", view_inst_matrix * model_object()->volumes[id]->get_matrix());
            if (m_parts[id].is_modifier) {
                glsafe(::glEnable(GL_BLEND));
                glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
            }
            m_parts[id].glmodel.set_color(m_parts[id].is_modifier ? MODIFIER_COLOR : (m_parts[id].selected ? upper_part_color() : lower_part_color()));
            m_parts[id].glmodel.render();
            if (m_parts[id].is_modifier)
                glsafe(::glDisable(GL_BLEND));
        }

        shader->stop_using();
    }



    // { // Debugging render:

    //     static int idx = -1;
    //     ImGui::Begin("DEBUG");
    //     for (int i=0; i<m_parts.size(); ++i)
    //         if (ImGui::Button(std::to_string(i).c_str()))
    //             idx = i;
    //     if (idx >= m_parts.size())
    //         idx = -1;
    //     ImGui::End();

    //     ::glDisable(GL_DEPTH_TEST);
    //     if (valid()) {
    //         for (size_t i=0; i<m_contour_points.size(); ++i) {
    //             const Vec3d& pt = m_contour_points[i];
    //             ColorRGBA col = ColorRGBA::GREEN();
            
    //             bool red = false;
    //             bool yellow = false;
    //             for (size_t j=0; j<m_contour_to_parts[i].first.size(); ++j) {
    //                 red |= m_parts[m_contour_to_parts[i].first[j]].selected;
    //                 yellow |= m_parts[m_contour_to_parts[i].second[j]].selected;
    //             }
    //             if (red)
    //                 col = ColorRGBA::RED();
    //             if (yellow)
    //                 col = ColorRGBA::YELLOW();
                    
    //             GLGizmoCut3D::render_model(sphere_model, col, camera.get_view_matrix() * translation_transform(pt));
    //         }
    //     }
        
    //     if (idx != -1) {
    //         render_model(m_parts[idx].glmodel, ColorRGBA::RED(), camera.get_view_matrix());
    //         for (const Vec3d& pt : m_debug_pts[idx]) {
    //             render_model(sphere_model, ColorRGBA::GREEN(), camera.get_view_matrix() * translation_transform(pt));
    //         }
    //     }
    //     ::glEnable(GL_DEPTH_TEST);
    // }
}


bool GLGizmoCut3D::PartSelection::is_one_object() const
{
    // In theory, the implementation could be just this:
    // return m_contour_to_parts.size() == m_ignored_contours.size();
    // However, this would require that the part-contour correspondence works
    // flawlessly. Because it is currently not always so for self-intersecting
    // objects, let's better check the parts itself:
    if (m_parts.size() < 2)
        return true;
    return std::all_of(m_parts.begin(), m_parts.end(), [this](const Part& part) {
        return part.is_modifier || part.selected == m_parts.front().selected;
    });
}

std::vector<Cut::Part> GLGizmoCut3D::PartSelection::get_cut_parts()
{
    std::vector<Cut::Part> parts;

    for (const auto& part : m_parts)
        parts.push_back({part.selected, part.is_modifier});

    return parts;
}


bool GLGizmoCut3D::PartSelection::toggle_selection(const Vec2d& mouse_pos)
{
    // FIXME: Cache the transforms.
    const Camera& camera     = wxGetApp().plater()->get_camera();
    const Vec3d&  camera_pos = camera.get_position();

    Vec3f pos;
    Vec3f normal;

    std::vector<std::pair<size_t, double>> hits_id_and_sqdist;

    for (size_t id=0; id<m_parts.size(); ++id) {
//        const Vec3d volume_offset = model_object()->volumes[id]->get_offset();
        Transform3d tr = translation_transform(model_object()->instances[m_instance_idx]->get_offset()) * translation_transform(model_object()->volumes[id]->get_offset());
        if (m_parts[id].raycaster.unproject_on_mesh(mouse_pos, tr, camera, pos, normal)) {
            hits_id_and_sqdist.emplace_back(id, (camera_pos - tr*(pos.cast<double>())).squaredNorm());
        }
    }
    if (! hits_id_and_sqdist.empty()) {
        size_t id = std::min_element(hits_id_and_sqdist.begin(), hits_id_and_sqdist.end(),
            [](const std::pair<size_t, double>& a, const std::pair<size_t, double>& b) { return a.second < b.second; })->first;
        m_parts[id].selected = ! m_parts[id].selected;

        // And now recalculate the contours which should be ignored.
        m_ignored_contours.clear();
        size_t cont_id = 0;
        for (const auto& [parts_above, parts_below] : m_contour_to_parts) {
            for (size_t upper : parts_above) {
                bool upper_sel = m_parts[upper].selected;
                if (std::find_if(parts_below.begin(), parts_below.end(), [this, &upper_sel](const size_t& i) { return m_parts[i].selected == upper_sel; }) != parts_below.end()) {
                    m_ignored_contours.emplace_back(cont_id);
                    break;
                }
            }
            ++cont_id;
        }
        return true;
    }
    return false;
}

void GLGizmoCut3D::PartSelection::turn_over_selection()
{
    for (Part& part : m_parts)
        part.selected = !part.selected;
}

void GLGizmoCut3D::on_render()
{
    if (m_curve) {
        m_curve_tool->render();
        return;
    }
    if (m_state == On) {
        // This gizmo is showing the object elevated. Tell the common
        // SelectionInfo object to lie about the actual shift.
        //m_c->selection_info()->set_use_shift(true);
    }

    // check objects visibility
    toggle_model_objects_visibility();

    // ORCA: the color set can change while the gizmo is open
    apply_color_clip_plane_colors();

    update_clipper();

    init_picking_models();

    init_rendering_items();

    render_connectors();

    if (!m_connectors_editing)
        m_part_selection.render(nullptr, m_sphere.model);
    else
        m_part_selection.render(&m_cut_normal, m_sphere.model);

    render_clipper_cut();

    if (!m_hide_cut_plane && !m_connectors_editing) {
        render_cut_plane();
        render_cut_plane_grabbers();
    }

    render_cut_line();

    m_selection_rectangle.render(m_parent);
}

void GLGizmoCut3D::render_debug_input_window(float x)
{
    return;
    m_imgui->begin(wxString("DEBUG"));

    m_imgui->end();
/*
    static bool  hide_clipped  = false;
    static bool  fill_cut      = false;
    static float contour_width = 0.4f;

    m_imgui->checkbox(_L("Hide cut plane and grabbers"), m_hide_cut_plane);
    if (m_imgui->checkbox("hide_clipped", hide_clipped) && !hide_clipped)
        m_clp_normal = m_c->object_clipper()->get_clipping_plane()->get_normal();
    m_imgui->checkbox("fill_cut", fill_cut);
    m_imgui->slider_float("contour_width", &contour_width, 0.f, 3.f);
    if (auto oc = m_c->object_clipper())
        oc->set_behavior(hide_clipped || m_connectors_editing, fill_cut || m_connectors_editing, double(contour_width));
*/
    ImGui::PushItemWidth(0.5f * m_label_width);
    if (auto oc = m_c->object_clipper(); oc && m_imgui->slider_float("contour_width", &m_contour_width, 0.f, 3.f))
        oc->set_behavior(m_connectors_editing, m_connectors_editing, double(m_contour_width));

    ImGui::Separator();

    if (m_imgui->checkbox(("Render cut plane as disc"), m_cut_plane_as_circle))
        m_plane.reset();

    ImGui::PushItemWidth(0.5f * m_label_width);
    if (m_imgui->slider_float("cut_plane_radius_koef", &m_cut_plane_radius_koef, 1.f, 2.f))
        m_plane.reset();

    m_imgui->end();
}

void GLGizmoCut3D::unselect_all_connectors()
{
    std::fill(m_selected.begin(), m_selected.end(), false);
    m_selected_count = 0;
    validate_connector_settings();
}

void GLGizmoCut3D::select_all_connectors()
{
    std::fill(m_selected.begin(), m_selected.end(), true);
    m_selected_count = int(m_selected.size());
}

void GLGizmoCut3D::apply_selected_connectors(std::function<void(size_t idx)> apply_fn)
{
    for (size_t idx = 0; idx < m_selected.size(); idx++)
        if (m_selected[idx])
            apply_fn(idx);
    check_and_update_connectors_state();
    update_raycasters_for_picking_transform();
}

void GLGizmoCut3D::render_connectors_input_window(CutConnectors &connectors, float x, float y, float bottom_limit)
{
    // Connectors section
        
    float f_scale = m_parent.get_gizmos_manager().get_layout_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 4.0f * f_scale));
    
    ImGui::Separator();

    // WIP : Auto : Need to implement
    // m_imgui->text(_L("Mode"));
    // render_connect_mode_radio_button(CutConnectorMode::Auto);
    // render_connect_mode_radio_button(CutConnectorMode::Manual);

    ImGui::AlignTextToFramePadding();
    m_imgui->text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, m_labels_map["Connectors"]);

    m_imgui->disabled_begin(connectors.empty());
    ImGui::SameLine(m_label_width);
    const std::string act_name = _u8L("Remove connectors");
    if (render_reset_button("connectors", act_name)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), act_name, UndoRedo::SnapshotType::GizmoAction);
        reset_connectors();
    }
    m_imgui->disabled_end();

    render_flip_plane_button(m_connectors_editing && connectors.empty());

    m_imgui->text(m_labels_map["Type"]);
    ImGuiWrapper::push_radio_style(m_parent.get_scale()); // ORCA
    bool type_changed = render_connect_type_radio_button(CutConnectorType::Plug);
    type_changed     |= render_connect_type_radio_button(CutConnectorType::Dowel);
    type_changed     |= render_connect_type_radio_button(CutConnectorType::Snap);
    if (type_changed)
        apply_selected_connectors([this, &connectors] (size_t idx) { connectors[idx].attribs.type = CutConnectorType(m_connector_type); });
    ImGuiWrapper::pop_radio_style();

    m_imgui->disabled_begin(m_connector_type != CutConnectorType::Plug);
        if (type_changed && m_connector_type == CutConnectorType::Dowel) {
            m_connector_style = int(CutConnectorStyle::Prism);
            apply_selected_connectors([this, &connectors](size_t idx) { connectors[idx].attribs.style = CutConnectorStyle(m_connector_style); });
        }
        if (render_combo(m_labels_map["Style"], m_connector_styles, m_connector_style, m_label_width, m_editing_window_width))
            apply_selected_connectors([this, &connectors](size_t idx) { connectors[idx].attribs.style = CutConnectorStyle(m_connector_style); });
    m_imgui->disabled_end();

    m_imgui->disabled_begin(m_connector_type == CutConnectorType::Snap);
        if (type_changed && m_connector_type == CutConnectorType::Snap) {
            m_connector_shape_id = int(CutConnectorShape::Circle);
            apply_selected_connectors([this, &connectors](size_t idx) { connectors[idx].attribs.shape = CutConnectorShape(m_connector_shape_id); });
        }
        if (render_combo(m_labels_map["Shape"], m_connector_shapes, m_connector_shape_id, m_label_width, m_editing_window_width))
            apply_selected_connectors([this, &connectors](size_t idx) { connectors[idx].attribs.shape = CutConnectorShape(m_connector_shape_id); });
    m_imgui->disabled_end();

    const float depth_min_value = m_connector_type == CutConnectorType::Snap ? m_connector_size : -0.1f;
    if (render_slider_two_input(m_labels_map["Depth"], m_connector_depth_ratio, m_connector_depth_ratio_tolerance, depth_min_value))
        apply_selected_connectors([this, &connectors](size_t idx) {
            if (m_connector_depth_ratio > 0)
                connectors[idx].height           = m_connector_depth_ratio;
            if (m_connector_depth_ratio_tolerance >= 0)
                connectors[idx].height_tolerance = m_connector_depth_ratio_tolerance;
        });

    if (render_slider_two_input(m_labels_map["Size"], m_connector_size, m_connector_size_tolerance))
        apply_selected_connectors([this, &connectors](size_t idx) {
            if (m_connector_size > 0)
                connectors[idx].radius           = 0.5f * m_connector_size;
            if (m_connector_size_tolerance >= 0)
                connectors[idx].radius_tolerance = 0.5f * m_connector_size_tolerance;
        });

    if (render_angle_input(m_labels_map["Rotation"], m_connector_angle, 0.f, 0.f, 180.f))
        apply_selected_connectors([this, &connectors](size_t idx) {
            connectors[idx].z_angle = m_connector_angle;
        });

    if (m_connector_type == CutConnectorType::Snap) {
        render_snap_specific_input(_u8L("Bulge"), _L("Bulge proportion related to radius"), m_snap_bulge_proportion, 0.15f, 5.f, 100.f * m_snap_space_proportion);
        render_snap_specific_input(_u8L("Space"), _L("Space proportion related to radius"), m_snap_space_proportion, 0.3f, 10.f, 50.f);
    }

    ImGui::Separator();

    render_tooltip_button(x, y);

    ImGui::SameLine();
    GLGizmoUtils::begin_right_aligned_buttons({_L("Confirm connectors"), _L("Cancel")});
    GLGizmoUtils::push_orca_button_style();
    if (m_imgui->button(_L("Confirm connectors"))) {
        unselect_all_connectors();
        set_connectors_editing(false);
    }
    GLGizmoUtils::pop_orca_button_style();

    ImGui::SameLine();
    if (m_imgui->button(_L("Cancel"))) {
        reset_connectors();
        set_connectors_editing(false);
    }

    ImGui::PopStyleVar(1); // ImGuiStyleVar_FramePadding
}

void GLGizmoCut3D::render_build_size()
{
    double   koef     = m_imperial_units ? GizmoObjectManipulation::mm_to_in : 1.0;
    wxString unit_str = m_imperial_units ? _L_CONTEXT("in", "inches") : _L("mm");
    Vec3d    tbb_sz   = m_transformed_bounding_box.size() * koef; // ORCA 

    ImGui::AlignTextToFramePadding();
    m_imgui->text(_L("Size"));
    ImGui::SameLine(m_label_width);
    ImGui::Text("%.2f x %.2f x %.2f %s", tbb_sz.x(), tbb_sz.y(), tbb_sz.z(), unit_str.ToUTF8().data()); // ORCA use regular text color and simplify format
}

void GLGizmoCut3D::reset_cut_plane()
{
    m_angle_arc.reset();
    m_transformed_bounding_box = transformed_bounding_box(m_bb_center);
    set_center(m_bb_center);
    m_start_dragging_m = m_rotation_m = Transform3d::Identity();
    m_ar_plane_center  = m_plane_center;

    reset_cut_by_contours();
    m_parent.request_extra_frame();
}

void GLGizmoCut3D::invalidate_cut_plane()
{
    m_rotation_m    = Transform3d::Identity();
    m_plane_center  = Vec3d::Zero();
    m_min_pos       = Vec3d::Zero();
    m_max_pos       = Vec3d::Zero();
    m_bb_center     = Vec3d::Zero();
    m_center_offset = Vec3d::Zero();
}

void GLGizmoCut3D::set_connectors_editing(bool connectors_editing)
{
    if (m_connectors_editing == connectors_editing)
        return;

    m_connectors_editing = connectors_editing;
    update_raycasters_for_picking();

    m_c->object_clipper()->set_behavior(m_connectors_editing, m_connectors_editing, double(m_contour_width));

    m_parent.request_extra_frame();
}

void GLGizmoCut3D::flip_cut_plane()
{
    m_rotation_m = m_rotation_m * rotation_transform(PI * Vec3d::UnitX());
    m_transformed_bounding_box = transformed_bounding_box(m_plane_center, m_rotation_m);

    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Flip cut plane"), UndoRedo::SnapshotType::GizmoAction);
    m_start_dragging_m = m_rotation_m;

    update_clipper();
    m_part_selection.turn_over_selection();

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        reset_cut_by_contours();
}

void GLGizmoCut3D::reset_cut_by_contours()
{
    m_part_selection = PartSelection();

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {
        if (m_dragging || m_groove_editing || !has_valid_groove())
            return;
        process_contours();
    }
    else
        toggle_model_objects_visibility();
}

void GLGizmoCut3D::process_contours()
{
    const Selection& selection = m_parent.get_selection();
    const ModelObjectPtrs& model_objects = selection.get_model()->objects;

    const int instance_idx = selection.get_instance_idx();
    if (instance_idx < 0)
        return;
    const int object_idx = selection.get_object_idx();

    wxBusyCursor wait;

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {
        if (has_valid_groove()) {
            Cut cut(model_objects[object_idx], instance_idx, get_cut_matrix(selection));
            const ModelObjectPtrs& new_objects = cut.perform_with_groove(m_groove, m_rotation_m, m_groove_count, m_groove_gap, m_radius,  true);
            if (!new_objects.empty())
                m_part_selection = PartSelection(new_objects.front(), instance_idx);
        }
    }
    else {
        reset_cut_by_contours();
        m_part_selection = PartSelection(model_objects[object_idx], get_cut_matrix(selection), instance_idx, m_plane_center, m_cut_normal, *m_c->object_clipper());
    }

    toggle_model_objects_visibility();
}

void GLGizmoCut3D::render_flip_plane_button(bool disable_pred /*=false*/)
{
    ImGui::SameLine();

    if (m_hover_id == CutPlane)
        ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetColorU32(ImGuiCol_ButtonHovered));

    m_imgui->disabled_begin(disable_pred);
        if (m_imgui->button(_L("Flip cut plane")))
            flip_cut_plane();
    m_imgui->disabled_end();

    if (m_hover_id == CutPlane)
        ImGui::PopStyleColor();
}

void GLGizmoCut3D::add_vertical_scaled_interval(float interval)
{
    ImGui::GetCurrentWindow()->DC.CursorPos.y += m_imgui->scaled(interval);
}

void GLGizmoCut3D::add_horizontal_scaled_interval(float interval)
{
    ImGui::GetCurrentWindow()->DC.CursorPos.x += m_imgui->scaled(interval);
}

void GLGizmoCut3D::add_horizontal_shift(float shift)
{
    ImGui::GetCurrentWindow()->DC.CursorPos.x += shift;
}

void GLGizmoCut3D::render_color_marker(float size, const ImU32& color)
{
    const float radius = 0.5f * size;
    ImVec2 pos = ImGui::GetCurrentWindow()->DC.CursorPos;
    pos.x += radius;
    pos.y += 1.4f * radius;
    ImGui::GetCurrentWindow()->DrawList->AddNgonFilled(pos, radius, color, 6);
    m_imgui->text("  ");
    ImGui::SameLine();
}

void GLGizmoCut3D::render_groove_two_float_input(const std::string& label, float& in_val, const float& init_val, float& in_tolerance)
{
    bool is_changed{false};

    float val = in_val;
    float tolerance = in_tolerance;
    if (render_slider_two_input(label, val, tolerance, -0.1f, std::min(0.3f*in_val, 1.5f))) {
        if (m_imgui->get_last_slider_status().can_take_snapshot) {
            Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", _u8L("Groove change"), label), UndoRedo::SnapshotType::GizmoAction);
            m_imgui->get_last_slider_status().invalidate_snapshot();
            m_groove_editing = true;
        }
        in_val = val;
        in_tolerance = tolerance;
        is_changed = true;
    }

    ImGui::SameLine();

    m_imgui->disabled_begin(is_approx(in_val, init_val) && is_approx(in_tolerance, 0.1f));
        const std::string act_name = _u8L("Reset");
        if (render_reset_button("##groove_" + label + act_name, act_name)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", act_name, label), UndoRedo::SnapshotType::GizmoAction);
            in_val = init_val;
            in_tolerance = 0.1f;
            is_changed = true;
        }
    m_imgui->disabled_end();

    if (is_changed) {
        update_plane_model();
        reset_cut_by_contours();
    }

    if (m_is_slider_editing_done) {
        m_groove_editing = false;
        reset_cut_by_contours();
    }
}

void GLGizmoCut3D::render_groove_float_input(const std::string& label, float& in_val, const float& init_val, const bool disabled)
{
    if (disabled)
        m_imgui->disabled_begin(true);

    bool is_changed{false};
    Vec2d plate_size = wxGetApp().plater()->get_partplate_list().get_plate(0)->get_size();
    float max_val    = std::max(plate_size.x(), plate_size.y()) / (std::max(m_groove_count - 1, 1));

    float val       = in_val;
    if (render_slider_input(label, val, -0.1f, max_val)) {
        if (m_imgui->get_last_slider_status().can_take_snapshot) {
            Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", _u8L("Groove change"), label),
                                          UndoRedo::SnapshotType::GizmoAction);
            m_imgui->get_last_slider_status().invalidate_snapshot();
            m_groove_editing = true;
        }
        in_val       = val;
        is_changed   = true;
    }

    ImGui::SameLine();

    if (!disabled) m_imgui->disabled_begin(is_approx(in_val, init_val) );
    const std::string act_name = _u8L("Reset");
    if (render_reset_button("##groove_" + label + act_name, act_name)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", act_name, label), UndoRedo::SnapshotType::GizmoAction);
        in_val       = init_val;
        is_changed   = true;
    }
    if (!disabled) m_imgui->disabled_end();

    if (is_changed) {
        update_plane_model();
        reset_cut_by_contours();
    }

    if (m_is_slider_editing_done) {
        m_groove_editing = false;
        reset_cut_by_contours();
    }

    if (disabled)
        m_imgui->disabled_end();
}

void GLGizmoCut3D::render_groove_int_input(const std::string& label, int& in_val, const int& init_val, int min_val, int max_val)
{
    bool is_changed{false};

    m_imgui->text(label);
    ImGui::AlignTextToFramePadding();
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(m_control_width);
    int val = in_val;
    if (ImGui::InputInt("##int_input", &val, 1, 5)) {
        val = std::clamp(val, min_val, max_val);
        // ORCA Holding +/- at the limit clamps back to the same value, don't rebuild for that.
        if (val != in_val) {
            // One snapshot per edit, not per keystroke or auto-repeat step.
            if (!m_int_input_snapshot_taken) {
                Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", _u8L("Groove change"), label),
                                              UndoRedo::SnapshotType::GizmoAction);
                m_int_input_snapshot_taken = true;
            }
            in_val     = val;
            is_changed = true;
        }
    }
    if (!ImGui::IsItemActive())
        m_int_input_snapshot_taken = false;
    m_imgui->request_frames_while_held(); // ORCA auto-repeat of the +/- buttons
    
    ImGui::SameLine();
    m_imgui->disabled_begin(in_val == init_val);
    const std::string act_name = _u8L("Reset");
    if (render_reset_button("##int_" + label + act_name, act_name)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", act_name, label), UndoRedo::SnapshotType::GizmoAction);
        in_val     = init_val;
        is_changed = true;
    }
    m_imgui->disabled_end();

    if (is_changed) {
        update_plane_model();
        reset_cut_by_contours();
    }
}

bool GLGizmoCut3D::render_angle_input(const std::string& label, float& in_val, const float& init_val, float min_val, float max_val)
{
    // -------- [ ]
    // slider_with + item_in_gap + input_width
    double slider_with = 0.24 * m_editing_window_width; // m_control_width * 0.35;
    double item_in_gap = 0.01 * m_editing_window_width;
    double input_width = 0.29 * m_editing_window_width;

    ImGui::AlignTextToFramePadding();
    m_imgui->text(label);
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(slider_with);

    double left_width = m_label_width + slider_with + item_in_gap;

    bool is_changed{ false };

    float val = rad2deg(in_val);
    const float old_val = val;

    const std::string format = "%.0f°";
    m_imgui->bbl_slider_float_style("##angle_" + label, &val, min_val, max_val, format.c_str(), 1.f, true, from_u8(label));

    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(input_width);
    ImGui::BBLDragFloat(("##angle_input_" + label).c_str(), &val, 0.05f, min_val, max_val, format.c_str());

    m_is_slider_editing_done |= m_imgui->get_last_slider_status().deactivated_after_edit;
    if (!is_approx(old_val, val)) {
        if (m_imgui->get_last_slider_status().can_take_snapshot) {
            // TRN: This is an entry in the Undo/Redo stack. The whole line will be 'Edited: (name of whatever was edited)'.
            Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", _L("Edited"), label), UndoRedo::SnapshotType::GizmoAction);
            m_imgui->get_last_slider_status().invalidate_snapshot();
            if (m_mode == size_t(CutMode::cutTongueAndGroove))
                m_groove_editing = true;
        }
        in_val = deg2rad(val);
        is_changed = true;
    }

    ImGui::SameLine();

    m_imgui->disabled_begin(is_approx(in_val, init_val));
    const std::string act_name = _u8L("Reset");
    if (render_reset_button("##angle_" + label + act_name, act_name)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), GUI::format("%1%: %2%", act_name, label), UndoRedo::SnapshotType::GizmoAction);
        in_val = init_val;
        is_changed = true;
    }
    m_imgui->disabled_end();

    return is_changed;
}

void GLGizmoCut3D::render_groove_angle_input(const std::string& label, float& in_val, const float& init_val, float min_val, float max_val)
{
    if (render_angle_input(label, in_val, init_val, min_val, max_val)) {
        update_plane_model();
        reset_cut_by_contours();
    }

    if (m_is_slider_editing_done) {
        m_groove_editing = false;
        reset_cut_by_contours();
    }
}

void GLGizmoCut3D::render_snap_specific_input(const std::string& label, const wxString& tooltip, float& in_val, const float& init_val, const float min_val, const float max_val)
{
    // -------- [ ]
    // slider_with + item_in_gap + input_width
    double slider_with = 0.24 * m_editing_window_width; // m_control_width * 0.35;
    double item_in_gap = 0.01 * m_editing_window_width;
    double input_width = 0.29 * m_editing_window_width;

    ImGui::AlignTextToFramePadding();
    m_imgui->text(label);
    ImGui::SameLine(m_label_width);
    ImGui::PushItemWidth(slider_with);

    double left_width = m_label_width + slider_with + item_in_gap;

    bool is_changed = false;
    const std::string format = "%.0f %%";

    float val = in_val * 100.f;
    const float old_val = val;
    m_imgui->bbl_slider_float_style("##snap_" + label, &val, min_val, max_val, format.c_str(), 1.f, true, tooltip);

    ImGui::SameLine(left_width);
    ImGui::PushItemWidth(input_width);
    ImGui::BBLDragFloat(("##snap_input_" + label).c_str(), &val, 0.05f, min_val, max_val, format.c_str());

    if (!is_approx(old_val, val)) {
        in_val = val * 0.01f;
        is_changed = true;
    }
    
    ImGui::SameLine();

    m_imgui->disabled_begin(is_approx(in_val, init_val));
    const std::string act_name = _u8L("Reset");
    if (render_reset_button("##snap_" + label + act_name, act_name)) {
        in_val = init_val;
        is_changed = true;
    }
    m_imgui->disabled_end();

    if (is_changed) {
        update_connector_shape();
        update_raycasters_for_picking();
    }
}

void GLGizmoCut3D::render_cut_plane_input_window(CutConnectors &connectors, float x, float y, float bottom_limit)
{
    const bool has_connectors = !connectors.empty();
    const bool is_cut_plane_init = m_rotation_m.isApprox(Transform3d::Identity()) && m_bb_center.isApprox(m_plane_center);

    float f_scale = m_parent.get_gizmos_manager().get_layout_scale();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 4.0f * f_scale));
    
    CutMode mode = CutMode(m_mode);
    if (mode == CutMode::cutPlanar || mode == CutMode::cutTongueAndGroove) {

        m_imgui->disabled_begin(has_connectors);
        if (render_cut_mode_buttons(!has_connectors))
            mode = CutMode(m_mode);
        m_imgui->disabled_end();

        render_build_size();

        ImGui::AlignTextToFramePadding();
        m_imgui->text(_L("Cut position"));
        ImGui::SameLine(m_label_width);
        render_move_center_input(Z);
        ImGui::SameLine();

        m_imgui->disabled_begin(is_cut_plane_init);
            std::string act_name = _u8L("Reset cutting plane");
            if (render_reset_button("cut_plane", act_name)) {
                Plater::TakeSnapshot snapshot(wxGetApp().plater(), act_name, UndoRedo::SnapshotType::GizmoAction);
                reset_cut_plane();
            }
        m_imgui->disabled_end();

        if (mode == CutMode::cutPlanar) {
            ImGui::Separator();

            m_imgui->disabled_begin(!m_keep_upper || !m_keep_lower || m_keep_as_parts || (m_part_selection.valid() && m_part_selection.is_one_object()));
                if (m_imgui->button(has_connectors ? _L("Edit connectors") : _L("Add connectors")))
                    set_connectors_editing(true);
            m_imgui->disabled_end();
        }
        else if (mode == CutMode::cutTongueAndGroove) {
            m_is_slider_editing_done = false;
            ImGui::Separator();
            m_imgui->text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, m_labels_map["Groove"] + ": ");
            render_groove_two_float_input(m_labels_map["Depth"], m_groove.depth, m_groove.depth_init, m_groove.depth_tolerance);
            render_groove_two_float_input(m_labels_map["Width"], m_groove.width, m_groove.width_init, m_groove.width_tolerance);
            render_groove_angle_input(m_labels_map["Flap Angle"], m_groove.flaps_angle, m_groove.flaps_angle_init, 30.f, 120.f);
            render_groove_angle_input(m_labels_map["Groove Angle"], m_groove.angle, m_groove.angle_init, 0.f, 15.f);

            ImGui::Spacing();
            m_imgui->text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, m_labels_map["Multiple"] + ": ");
            render_groove_int_input(m_labels_map["Count"], m_groove_count, m_groove_count_init , 1, 100);
            render_groove_float_input(m_labels_map["Gap"], m_groove_gap, m_groove_gap_init, m_groove_count == 1);

            m_imgui->disabled_begin(true);
            const float groove_width = Cut::calculate_groove_width(m_groove, m_radius);
            m_imgui->text(m_labels_map["Spacing"]);
            ImGui::SameLine(m_label_width);
            std::ostringstream oss;
            oss << std::fixed << std::setprecision(2) << (m_groove_gap + groove_width);
            m_imgui->text(oss.str() + "mm");        
            m_imgui->disabled_end();
        }

        ImGui::Separator();

        // render "After Cut" section

        ImVec2 label_size;
        for (const wxString &label : {_L("Upper part"), _L("Lower part")}) {
            const ImVec2 text_size = ImGuiWrapper::calc_text_size(label);
            if (label_size.x < text_size.x)
                label_size.x = text_size.x;
            if (label_size.y < text_size.y)
                label_size.y = text_size.y;
        }

        const float marker_size = label_size.y;
        const float h_shift     = marker_size + label_size.x + m_imgui->scaled(2.f);

        auto render_part_action_line = [this, h_shift, marker_size, &connectors](const wxString &label, const wxString &suffix, bool &keep_part,
                                                                        bool &place_on_cut_part, bool &rotate_part) {
            bool keep = true;

            ImGui::AlignTextToFramePadding();
            render_color_marker(marker_size, ImGuiWrapper::to_ImU32(suffix == "##upper" ? upper_part_color() : lower_part_color()));
            m_imgui->text(label);

            ImGui::SameLine(h_shift);

            m_imgui->disabled_begin(!connectors.empty() || m_keep_as_parts);
            m_imgui->bbl_checkbox(_L("Keep") + suffix, connectors.empty() ? keep_part : keep);
            m_imgui->disabled_end();

            ImGui::SameLine();

            m_imgui->disabled_begin(!keep_part || m_keep_as_parts);
            if (m_imgui->bbl_checkbox(_L("Place on cut") + suffix, place_on_cut_part))
                rotate_part = false;
            ImGui::SameLine();
            if (m_imgui->bbl_checkbox(_L("Flip") + suffix, rotate_part))
                place_on_cut_part = false;
            m_imgui->disabled_end();
        };

        m_imgui->text(_L("After cut") + ": ");
        render_part_action_line(_L("Upper part"), "##upper", m_keep_upper, m_place_on_cut_upper, m_rotate_upper);
        render_part_action_line(_L("Lower part"), "##lower", m_keep_lower, m_place_on_cut_lower, m_rotate_lower);

        m_imgui->disabled_begin(has_connectors || m_part_selection.valid() || mode == CutMode::cutTongueAndGroove);

            if (m_part_selection.valid())
                m_keep_as_parts = false;

            m_imgui->bbl_checkbox(_L("Cut to parts"), m_keep_as_parts);
            if (m_keep_as_parts) {
                m_keep_upper = m_keep_lower = true;
                m_place_on_cut_upper = m_place_on_cut_lower = false;
                m_rotate_upper = m_rotate_lower = false;
            }
        m_imgui->disabled_end();
    }

    ImGui::Separator();
    
    render_tooltip_button(x, y);

    if (mode == CutMode::cutPlanar) {
        ImGui::SameLine();
        m_imgui->disabled_begin(is_cut_plane_init && !has_connectors && !m_part_selection.valid());
        if (m_imgui->button(_L("Reset"),
                           // TRN: Part assignments are the upper/lower cut groups changed by right-clicking parts.
                           _L("Reset the cutting plane, remove connectors, and clear part assignments."))) {
            // Part selection is not serialized in undo snapshots.
            std::optional<Plater::TakeSnapshot> snapshot;
            if (!is_cut_plane_init || has_connectors)
                snapshot.emplace(wxGetApp().plater(), _u8L("Reset Cut"), UndoRedo::SnapshotType::GizmoAction);
            reset_cut_plane();
            reset_connectors();
        }
        m_imgui->disabled_end();
    }

    ImGui::SameLine();
    GLGizmoUtils::begin_right_aligned_buttons({_L("Perform cut"), _L("Cancel")});
    m_imgui->disabled_begin(!can_perform_cut());
    GLGizmoUtils::push_orca_button_style();
    if(m_imgui->button(_L("Perform cut")))
        perform_cut(m_parent.get_selection());
    GLGizmoUtils::pop_orca_button_style();
    m_imgui->disabled_end();

    ImGui::SameLine();
    if (m_imgui->button(_L("Cancel"))) {
        m_parent.reset_all_gizmos();
    }

    ImGui::PopStyleVar(1); // ImGuiStyleVar_FramePadding
}

void GLGizmoCut3D::validate_connector_settings()
{
    if (m_connector_depth_ratio < 0.f)
        m_connector_depth_ratio = 3.f;
    if (m_connector_depth_ratio_tolerance < 0.f)
        m_connector_depth_ratio_tolerance = 0.1f;
    if (m_connector_size < 0.f)
        m_connector_size = 2.5f;
    if (m_connector_size_tolerance < 0.f)
        m_connector_size_tolerance = 0.f;
    if (m_connector_angle < 0.f || m_connector_angle > float(PI) )
        m_connector_angle = 0.f;

    if (m_connector_type == CutConnectorType::Undef)
        m_connector_type = CutConnectorType::Plug;
    if (m_connector_style == int(CutConnectorStyle::Undef))
        m_connector_style = int(CutConnectorStyle::Prism);
    if (m_connector_shape_id == int(CutConnectorShape::Undef))
        m_connector_shape_id = int(CutConnectorShape::Circle);
}

void GLGizmoCut3D::init_input_window_data(CutConnectors &connectors)
{
    m_imperial_units = wxGetApp().app_config->get_bool("use_inches");
    m_control_width  = m_imgui->get_font_size() * 9.f;

    m_editing_window_width = 1.45 * m_control_width + 11;

    if (m_connectors_editing && m_selected_count > 0) {
        float               depth_ratio             { UndefFloat };
        float               depth_ratio_tolerance   { UndefFloat };
        float               radius                  { UndefFloat };
        float               radius_tolerance        { UndefFloat };
        float               angle                   { UndefFloat };
        CutConnectorType    type                    { CutConnectorType::Undef };
        CutConnectorStyle   style                   { CutConnectorStyle::Undef };
        CutConnectorShape   shape                   { CutConnectorShape::Undef };

        bool is_init = false;
        for (size_t idx = 0; idx < m_selected.size(); idx++)
            if (m_selected[idx]) {
                const CutConnector& connector = connectors[idx];
                if (!is_init) {
                    depth_ratio             = connector.height;
                    depth_ratio_tolerance   = connector.height_tolerance;
                    radius                  = connector.radius;
                    radius_tolerance        = connector.radius_tolerance;
                    angle                   = connector.z_angle;
                    type                    = connector.attribs.type;
                    style                   = connector.attribs.style;
                    shape                   = connector.attribs.shape;

                    if (m_selected_count == 1)
                        break;
                    is_init = true;
                }
                else {
                    if (!is_approx(depth_ratio, connector.height))
                        depth_ratio         = UndefFloat;
                    if (!is_approx(depth_ratio_tolerance, connector.height_tolerance))
                        depth_ratio_tolerance = UndefFloat;
                    if (!is_approx(radius,connector.radius))
                        radius              = UndefFloat;
                    if (!is_approx(radius_tolerance, connector.radius_tolerance))
                        radius_tolerance    = UndefFloat;
                    if (!is_approx(angle, connector.z_angle))
                        angle               = UndefFloat;

                    if (type != connector.attribs.type)
                        type = CutConnectorType::Undef;
                    if (style != connector.attribs.style)
                        style = CutConnectorStyle::Undef;
                    if (shape != connector.attribs.shape)
                        shape = CutConnectorShape::Undef;
                }
            }

        m_connector_depth_ratio             = depth_ratio;
        m_connector_depth_ratio_tolerance   = depth_ratio_tolerance;
        m_connector_size                    = 2.f * radius;
        m_connector_size_tolerance          = 2.f * radius_tolerance;
        m_connector_type                    = type;
        m_connector_angle                   = angle;
        m_connector_style                   = int(style);
        m_connector_shape_id                = int(shape);
    }

    if (m_label_width == 0.f) {
        for (const auto& item : m_labels_map) {
            const float width = m_imgui->calc_text_size(item.second).x;
            if (m_label_width < width)
                m_label_width = width;
        }
        m_label_width += m_imgui->scaled(1.f);
        m_label_width += ImGui::GetStyle().WindowPadding.x;
    }
}

void GLGizmoCut3D::render_input_window_warning() const
{
    const bool invalid_connector_warning = !m_invalid_connectors_idxs.empty();
    const bool keep_after_cut_warning    = !m_keep_upper && !m_keep_lower;
    const bool invalid_contour_warning   = !has_valid_contour();
    const bool invalid_groove_warning    = !has_valid_groove();

    if (invalid_connector_warning || keep_after_cut_warning || invalid_contour_warning || invalid_groove_warning) {
        ImGui::Separator();
    }

    if (invalid_connector_warning) {
        wxString out = /*wxString(ImGui::WarningMarkerSmall)*/ _L("Warning") + ": " + _L("Invalid connectors detected") + ":";
        if (m_info_stats.outside_cut_contour > size_t(0))
            out += "\n - " + format_wxstr(_L_PLURAL("%1$d connector is out of cut contour", "%1$d connectors are out of cut contour", m_info_stats.outside_cut_contour),
                                          m_info_stats.outside_cut_contour);
        if (m_info_stats.outside_bb > size_t(0))
            out += "\n - " + format_wxstr(_L_PLURAL("%1$d connector is out of object", "%1$d connectors are out of object", m_info_stats.outside_bb),
                                           m_info_stats.outside_bb);
        if (m_info_stats.is_overlap)
            out += "\n - " + _L("Some connectors are overlapped");
        m_imgui->warning_text(out);
    }
    if (keep_after_cut_warning)
        m_imgui->warning_text(/*wxString(ImGui::WarningMarkerSmall)*/ _L("Warning") + ": " + _L("Select at least one object to keep after cutting."));
    if (invalid_contour_warning)
        m_imgui->warning_text(/*wxString(ImGui::WarningMarkerSmall)*/ _L("Warning") + ": " + _L("Cut plane is placed out of object"));
    else if (invalid_groove_warning)
        m_imgui->warning_text(/*wxString(ImGui::WarningMarkerSmall)*/ _L("Warning") + ": " + _L("Cut plane with groove is invalid"));
}

void GLGizmoCut3D::on_render_input_window(float x, float y, float bottom_limit)
{
    if (m_curve) {
        m_curve_tool->render_input_window(x, y, bottom_limit);
        return;
    }
    GizmoImguiSetNextWIndowPos(x, y, ImGuiCond_Always, 0.0f, 0.0f);
    ImGuiWrapper::push_toolbar_style(m_parent.get_scale());
    GizmoImguiBegin(get_name(), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);

    CutConnectors& connectors = m_c->selection_info()->model_object()->cut_connectors;

    init_input_window_data(connectors);

    if (m_connectors_editing) // connectors mode
        render_connectors_input_window(connectors, x, y, bottom_limit); 
    else
        render_cut_plane_input_window(connectors, x, y, bottom_limit);

    render_input_window_warning();

    GizmoImguiEnd();

    // Orca
    ImGuiWrapper::pop_toolbar_style();

    if (!m_connectors_editing) // connectors mode
        render_debug_input_window(x);
}

void GLGizmoCut3D::render_tooltip_button(float x, float y)
{
    auto& shortcuts = m_connectors_editing ? m_shortcuts_connector : m_shortcuts_cut;

    GLGizmoUtils::render_tooltip_button(m_imgui, m_parent, shortcuts, x, y);
}

bool GLGizmoCut3D::is_outside_of_cut_contour(size_t idx, const CutConnectors& connectors, const Vec3d cur_pos)
{
    // check if connector pos is out of clipping plane
    if (m_c->object_clipper() && m_c->object_clipper()->is_projection_inside_cut(cur_pos) == -1) {
        m_info_stats.outside_cut_contour++;
        return true;
    }

    // check if connector bottom contour is out of clipping plane
    const CutConnector& cur_connector = connectors[idx];
    const CutConnectorShape shape = CutConnectorShape(cur_connector.attribs.shape);
    const int   sectorCount = shape == CutConnectorShape::Triangle  ? 3 :
                              shape == CutConnectorShape::Square    ? 4 :
                              shape == CutConnectorShape::Circle    ? 60: // supposably, 60 points are enough for conflict detection
                              shape == CutConnectorShape::Hexagon   ? 6 : 1 ;

    indexed_triangle_set mesh;
    auto& vertices = mesh.vertices;
    vertices.reserve(sectorCount + 1);

    float fa = 2 * PI / sectorCount;
    auto vec = Eigen::Vector2f(0, cur_connector.radius);
    for (float angle = 0; angle < 2.f * PI; angle += fa) {
        Vec2f p = Eigen::Rotation2Df(angle) * vec;
        vertices.emplace_back(Vec3f(p(0), p(1), 0.f));
    }
    its_transform(mesh, translation_transform(cur_pos) * m_rotation_m);

    for (const Vec3f& vertex : vertices) {
        if (m_c->object_clipper()) {
            int contour_idx = m_c->object_clipper()->is_projection_inside_cut(vertex.cast<double>());
            bool is_invalid = (contour_idx == -1);
            if (m_part_selection.valid() && ! is_invalid) {
                assert(contour_idx >= 0);
                const std::vector<size_t>& ignored = *(m_part_selection.get_ignored_contours_ptr());
                is_invalid = (std::find(ignored.begin(), ignored.end(), size_t(contour_idx)) != ignored.end());
            }
            if (is_invalid) {
                m_info_stats.outside_cut_contour++;
                return true;
            }
        }
    }

    return false;
}

bool GLGizmoCut3D::is_conflict_for_connector(size_t idx, const CutConnectors& connectors, const Vec3d cur_pos)
{
    if (is_outside_of_cut_contour(idx, connectors, cur_pos))
        return true;

    const CutConnector& cur_connector = connectors[idx];    

    const Transform3d matrix = translation_transform(cur_pos) * m_rotation_m *
                               scale_transform(Vec3f(cur_connector.radius, cur_connector.radius, cur_connector.height).cast<double>());
    const BoundingBoxf3 cur_tbb = m_shapes[cur_connector.attribs].model.get_bounding_box().transformed(matrix);

    // check if connector's bounding box is inside the object's bounding box
    if (!m_bounding_box.contains(cur_tbb)) {
        m_info_stats.outside_bb++;
        return true;
    }

    // check if connectors are overlapping 
    for (size_t i = 0; i < connectors.size(); ++i) {
        if (i == idx)
            continue;
        const CutConnector& connector = connectors[i];

        if ((connector.pos - cur_connector.pos).norm() < double(connector.radius + cur_connector.radius)) {
            m_info_stats.is_overlap = true;
            return true;
        }
    }

    return false;
}

void GLGizmoCut3D::check_and_update_connectors_state()
{
    m_info_stats.invalidate();
    m_invalid_connectors_idxs.clear();
    if (CutMode(m_mode) != CutMode::cutPlanar)
        return;
    const ModelObject* mo = m_c->selection_info()->model_object();
    auto inst_id = m_c->selection_info()->get_active_instance();
    if (inst_id < 0)
        return;
    const CutConnectors& connectors = mo->cut_connectors;
    const ModelInstance* mi = mo->instances[inst_id];
    const Vec3d& instance_offset = mi->get_offset();
    const double sla_shift       = double(m_c->selection_info()->get_sla_shift());

     for (size_t i = 0; i < connectors.size(); ++i) {
        const CutConnector& connector = connectors[i];
        Vec3d pos = connector.pos + instance_offset + sla_shift * Vec3d::UnitZ(); // recalculate connector position to world position
        if (is_conflict_for_connector(i, connectors, pos))
            m_invalid_connectors_idxs.emplace_back(i);
     }
}

void GLGizmoCut3D::toggle_model_objects_visibility()
{
    bool has_active_volume = false;
    std::vector<std::shared_ptr<SceneRaycasterItem>>* raycasters = m_parent.get_raycasters_for_picking(SceneRaycaster::EType::Volume);
    for (const std::shared_ptr<SceneRaycasterItem> &raycaster : *raycasters)
        if (raycaster->is_active()) {
            has_active_volume = true;
            break;
        }

    if (m_part_selection.valid() && has_active_volume)
        m_parent.toggle_model_objects_visibility(false);
    else if (!m_part_selection.valid() && !has_active_volume) {
        const Selection& selection = m_parent.get_selection();
        const ModelObjectPtrs& model_objects = selection.get_model()->objects;
        m_parent.toggle_model_objects_visibility(true, model_objects[selection.get_object_idx()], selection.get_instance_idx());        
    }
}

void GLGizmoCut3D::render_connectors()
{
    ::glEnable(GL_DEPTH_TEST);

    if (cut_line_processing() ||
        CutMode(m_mode) != CutMode::cutPlanar ||
        m_connector_mode == CutConnectorMode::Auto || !m_c->selection_info())
        return;

    const ModelObject* mo = m_c->selection_info()->model_object();
    auto inst_id = m_c->selection_info()->get_active_instance();
    if (inst_id < 0)
        return;
    const CutConnectors& connectors = mo->cut_connectors;
    if (connectors.size() != m_selected.size()) {
        // #ysFIXME
        clear_selection();
        m_selected.resize(connectors.size(), false);
    }

    ColorRGBA render_color = CONNECTOR_DEF_COLOR;

    const ModelInstance* mi = mo->instances[inst_id];
    const Vec3d& instance_offset = mi->get_offset();
    const double sla_shift       = double(m_c->selection_info()->get_sla_shift());

    const bool looking_forward = is_looking_forward();

    for (size_t i = 0; i < connectors.size(); ++i) {
        const CutConnector& connector = connectors[i];

        float height = connector.height;
        // recalculate connector position to world position
        Vec3d pos = connector.pos + instance_offset + sla_shift * Vec3d::UnitZ();

        // First decide about the color of the point.
        assert(std::is_sorted(m_invalid_connectors_idxs.begin(), m_invalid_connectors_idxs.end()));
        const bool conflict_connector = std::binary_search(m_invalid_connectors_idxs.begin(), m_invalid_connectors_idxs.end(), i);
        if (conflict_connector)
            render_color = CONNECTOR_ERR_COLOR;
        else // default connector color
            render_color = connector.attribs.type == CutConnectorType::Dowel ? DOWEL_COLOR          : PLAG_COLOR;

        if (!m_connectors_editing)
            render_color = CONNECTOR_ERR_COLOR;
        else if (size_t(m_hover_id - m_connectors_group_id) == i)
            render_color = conflict_connector ? HOVERED_ERR_COLOR :
                           connector.attribs.type == CutConnectorType::Dowel ? HOVERED_DOWEL_COLOR  : HOVERED_PLAG_COLOR;
        else if (m_selected[i])
            render_color = connector.attribs.type == CutConnectorType::Dowel ? SELECTED_DOWEL_COLOR : SELECTED_PLAG_COLOR;

        const Camera& camera = wxGetApp().plater()->get_camera();
        if (connector.attribs.type  == CutConnectorType::Dowel &&
            connector.attribs.style == CutConnectorStyle::Prism) {
            if (m_connectors_editing) {
                height = 0.05f;
                if (!looking_forward)
                    pos += 0.05 * m_clp_normal;
            }
            else {
                if (looking_forward)
                    pos -= static_cast<double>(height) * m_clp_normal;
                else
                    pos += static_cast<double>(height) * m_clp_normal;
                height *= 2;
            }
        }
        else if (!looking_forward)
            pos += 0.05 * m_clp_normal;

        const Transform3d view_model_matrix = camera.get_view_matrix() * translation_transform(pos) * m_rotation_m *
                                              rotation_transform(-connector.z_angle * Vec3d::UnitZ()) *
                                              scale_transform(Vec3f(connector.radius, connector.radius, height).cast<double>());

        render_model(m_shapes[connector.attribs].model, render_color, view_model_matrix);
    }
}

bool GLGizmoCut3D::can_perform_cut() const
{
    if (! m_invalid_connectors_idxs.empty() || (!m_keep_upper && !m_keep_lower) || m_connectors_editing)
        return false;

    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        return has_valid_groove();

    if (m_part_selection.valid())
        return ! m_part_selection.is_one_object();

    return true;
}

bool GLGizmoCut3D::has_valid_groove() const
{
    if (CutMode(m_mode) != CutMode::cutTongueAndGroove)
        return true;

    const float flaps_width = -2.f * m_groove.depth / tan(m_groove.flaps_angle);
    if (flaps_width > m_groove.width)
        return false;

    const Selection& selection  = m_parent.get_selection();
    const auto&list = selection.get_volume_idxs();
    // is more volumes selected?
    if (list.empty())
        return false;

    const Transform3d cp_matrix = translation_transform(m_plane_center) * m_rotation_m;

    for (size_t id = 0; id < m_groove_vertices.size(); id += 2) {
        const Vec3d beg = cp_matrix * m_groove_vertices[id];
        const Vec3d end = cp_matrix * m_groove_vertices[id + 1];

        bool intersection = false;
        for (const unsigned int volume_idx : list) {
            const GLVolume* glvol = selection.get_volume(volume_idx);
            if (!glvol->is_modifier && 
                glvol->mesh_raycaster->intersects_line(beg, end - beg, glvol->world_matrix())) {
                intersection = true;
                break;
            }
        }
        if (!intersection)
            return false;
    }

    return true;
}

bool GLGizmoCut3D::has_valid_contour() const
{
    const auto clipper = m_c->object_clipper();
    return clipper && clipper->has_valid_contour();
}

void GLGizmoCut3D::apply_connectors_in_model(ModelObject* mo, int &dowels_count)
{
    if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
        return;
    if (m_connector_mode == CutConnectorMode::Manual) {
        clear_selection();

        for (CutConnector&connector : mo->cut_connectors) {
            connector.rotation_m = m_rotation_m;

            if (connector.attribs.type == CutConnectorType::Dowel) {
                if (connector.attribs.style == CutConnectorStyle::Prism)
                    connector.height *= 2;
                dowels_count ++;
            }
            else {
                // calculate shift of the connector center regarding to the position on the cut plane
                connector.pos += m_cut_normal * 0.5 * double(connector.height);
            }
        }
        apply_cut_connectors(mo, _u8L("Connector"));
    }
}

Transform3d GLGizmoCut3D::get_cut_matrix(const Selection& selection)
{
    const int instance_idx = selection.get_instance_idx();
    const int object_idx = selection.get_object_idx();
    ModelObject* mo = selection.get_model()->objects[object_idx];
    if (!mo)
        return Transform3d::Identity();

    // m_cut_z is the distance from the bed. Subtract possible SLA elevation.
    const double sla_shift_z = selection.get_first_volume()->get_sla_shift_z();

    const Vec3d instance_offset = mo->instances[instance_idx]->get_offset();
    Vec3d cut_center_offset = m_plane_center - instance_offset;
    cut_center_offset[Z] -= sla_shift_z;

    return translation_transform(cut_center_offset) * m_rotation_m;
}

void update_object_cut_id(CutObjectBase& cut_id, ModelObjectCutAttributes attributes, const int dowels_count)
{
    // we don't save cut information, if result will not contains all parts of initial object
    if (!attributes.has(ModelObjectCutAttribute::KeepUpper) ||
        !attributes.has(ModelObjectCutAttribute::KeepLower) ||
        attributes.has(ModelObjectCutAttribute::InvalidateCutInfo))
        return;

    if (cut_id.id().invalid())
        cut_id.init();
    // increase check sum, if it's needed
    {
        int cut_obj_cnt = -1;
        if (attributes.has(ModelObjectCutAttribute::KeepUpper))    cut_obj_cnt++;
        if (attributes.has(ModelObjectCutAttribute::KeepLower))    cut_obj_cnt++;
        if (attributes.has(ModelObjectCutAttribute::CreateDowels)) cut_obj_cnt+= dowels_count;
        if (cut_obj_cnt > 0)
            cut_id.increase_check_sum(size_t(cut_obj_cnt));
    }
}

static void check_objects_after_cut(const ModelObjectPtrs& objects)
{
    std::vector<std::string> err_objects_names;
    for (const ModelObject* object : objects) {
        std::vector<std::string> connectors_names;
        connectors_names.reserve(object->volumes.size());
        for (const ModelVolume* vol : object->volumes)
            if (vol->cut_info.is_connector)
                connectors_names.push_back(vol->name);
        const size_t connectors_count = connectors_names.size();
        sort_remove_duplicates(connectors_names);
        if (connectors_count != connectors_names.size())
            err_objects_names.push_back(object->name);
    }
    if (err_objects_names.empty())
        return;

    wxString names = from_u8(err_objects_names[0]);
    for (size_t i = 1; i < err_objects_names.size(); i++)
        names += ", " + from_u8(err_objects_names[i]);
    WarningDialog(wxGetApp().plater(), format_wxstr(_L_PLURAL("Object (%1%) has duplicated connectors. "
                                "Some connectors may be missing in slicing result.\n"
                                "Please report to the OrcaSlicer team in which scenario this issue happened.\n"
                                "Thank you.",
                                "Objects (%1%) have duplicated connectors. "
                                "Some connectors may be missing in slicing result.\n"
                                "Please report to the OrcaSlicer team in which scenario this issue happened.\n"
                                "Thank you.", unsigned(err_objects_names.size())), names)).ShowModal();
}

void synchronize_model_after_cut(Model& model, const CutObjectBase& cut_id)
{
    for (ModelObject* obj : model.objects)
        if (obj->is_cut() && obj->cut_id.has_same_id(cut_id) && !obj->cut_id.is_equal(cut_id))
            obj->cut_id.copy(cut_id);
}

void GLGizmoCut3D::perform_cut(const Selection& selection)
{
    if (!can_perform_cut())
        return;
    const int instance_idx = selection.get_instance_idx();
    const int object_idx = selection.get_object_idx();

    wxCHECK_RET(instance_idx >= 0 && object_idx >= 0, "GLGizmoCut: Invalid object selection");

    Plater* plater = wxGetApp().plater();
    ModelObject* mo = plater->model().objects[object_idx];
    if (!mo)
        return;

    // deactivate CutGizmo and than perform a cut
    m_parent.reset_all_gizmos();

    // perform cut
    {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Cut by Plane"));

        // This shall delete the part selection class and deallocate the memory.
        ScopeGuard part_selection_killer([this]() { m_part_selection = PartSelection(); });

        const bool cut_with_groove = CutMode(m_mode) == CutMode::cutTongueAndGroove;
        const bool cut_by_contour = !cut_with_groove && m_part_selection.valid();

        ModelObject* cut_mo = cut_by_contour ? m_part_selection.model_object() : nullptr;
        if (cut_mo)
            cut_mo->cut_connectors = mo->cut_connectors;
        else
            cut_mo = mo;

        int dowels_count = 0;
        const bool has_connectors = !mo->cut_connectors.empty();
        // update connectors pos as offset of its center before cut performing
        apply_connectors_in_model(cut_mo , dowels_count);

        wxBusyCursor wait;

        const bool keep_painting = GUI::wxGetApp().app_config->get_bool("keep_painting");
        ModelObjectCutAttributes attributes = only_if(has_connectors ? true : m_keep_upper, ModelObjectCutAttribute::KeepUpper) |
                                              only_if(has_connectors ? true : m_keep_lower, ModelObjectCutAttribute::KeepLower) |
                                              only_if(has_connectors ? false : m_keep_as_parts, ModelObjectCutAttribute::KeepAsParts) |
                                              only_if(m_place_on_cut_upper, ModelObjectCutAttribute::PlaceOnCutUpper) |
                                              only_if(m_place_on_cut_lower, ModelObjectCutAttribute::PlaceOnCutLower) |
                                              only_if(m_rotate_upper, ModelObjectCutAttribute::FlipUpper) |
                                              only_if(m_rotate_lower, ModelObjectCutAttribute::FlipLower) |
                                              only_if(dowels_count > 0, ModelObjectCutAttribute::CreateDowels) |
                                              only_if(!has_connectors && !cut_with_groove && cut_mo->cut_id.id().invalid(), ModelObjectCutAttribute::InvalidateCutInfo) |
                                              only_if(keep_painting, ModelObjectCutAttribute::KeepPaint);

        // update cut_id for the cut object in respect to the attributes
        update_object_cut_id(cut_mo->cut_id, attributes, dowels_count);

        Cut cut(cut_mo, instance_idx, get_cut_matrix(selection), attributes);
        const ModelObjectPtrs& new_objects = cut_by_contour    ? cut.perform_by_contour(mo, m_part_selection.get_cut_parts(), dowels_count):
                                             cut_with_groove   ? cut.perform_with_groove(m_groove, m_rotation_m, m_groove_count, m_groove_gap, m_radius) :
                                                                 cut.perform_with_plane();

        // fix_non_manifold_edges
        {
            bool is_showed_dialog = false;
            bool user_fix_model   = false;
            for (size_t i = 0; i < new_objects.size(); i++) {
                for (size_t j = 0; j < new_objects[i]->volumes.size(); j++) {
                    if (its_num_open_edges(new_objects[i]->volumes[j]->mesh().its) > 0) {
                        if (!is_showed_dialog) {
                            is_showed_dialog = true;
                            MessageDialog dlg(nullptr, _L("Non-manifold edges may be caused by the cut tool: do you want to fix now\?"), "", wxYES | wxCANCEL);
                            int           ret = dlg.ShowModal();
                            if (ret == wxID_YES) {
                                user_fix_model = true;
                            }
                        }
                        if (!user_fix_model) {
                            break;
                        }
                        // model_name
                        std::vector<std::string> succes_models;
                        // model_name     failing reason
                        std::vector<std::pair<std::string, std::string>> failed_models;
                        auto                                             plater = wxGetApp().plater();
                        auto fix_and_update_progress = [keep_painting](ModelObject *model_object, const int vol_idx, const std::string &model_name, ProgressDialog &progress_dlg,
                                                                      std::vector<std::string> &succes_models, std::vector<std::pair<std::string, std::string>> &failed_models) {
                            wxString msg = _L("Repairing model object");
                            msg += ": " + from_u8(model_name) + "\n";
                            std::string res;
                            if (!fix_model_with_cgal_gui(*model_object, vol_idx, progress_dlg, msg, res, keep_painting)) return false;
                            return true;
                        };
                        ProgressDialog progress_dlg(_L("Repairing model object"), "", 100, find_toplevel_parent(plater), wxPD_AUTO_HIDE | wxPD_APP_MODAL | wxPD_CAN_ABORT, true);

                        auto model_name = new_objects[i]->name;
                        if (!fix_and_update_progress(new_objects[i], j, model_name, progress_dlg, succes_models, failed_models)) {
                            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << "run fix_and_update_progress error";
                        };
                    };
                }
            }
        }
        check_objects_after_cut(new_objects);

        // save cut_id to post update synchronization
        const CutObjectBase cut_id = cut_mo->cut_id;

        // update cut results on plater and in the model 
        plater->apply_cut_object_to_model(object_idx, new_objects);

        synchronize_model_after_cut(plater->model(), cut_id);
    }
}

// Unprojects the mouse position on the mesh and saves hit point and normal of the facet into pos_and_normal
// Return false if no intersection was found, true otherwise.
bool GLGizmoCut3D::unproject_on_cut_plane(const Vec2d& mouse_position, Vec3d& pos, Vec3d& pos_world, bool respect_contours/* = true*/)
{
    const float sla_shift = m_c->selection_info()->get_sla_shift();

    const ModelObject* mo = m_c->selection_info()->model_object();
    const ModelInstance* mi = mo->instances[m_c->selection_info()->get_active_instance()];
    const Camera& camera = wxGetApp().plater()->get_camera();

    // Calculate intersection with the clipping plane.
    const ClippingPlane* cp = m_c->object_clipper()->get_clipping_plane(true);
    Vec3d point;
    Vec3d direction;
    Vec3d hit;
    MeshRaycaster::line_from_mouse_pos(mouse_position, Transform3d::Identity(), camera, point, direction);
    Vec3d normal = -cp->get_normal().cast<double>();
    double den = normal.dot(direction);
    if (den != 0.) {
        double t = (-cp->get_offset() - normal.dot(point))/den;
        hit = (point + t * direction);
    } else
        return false;

    // Now check if the hit is not obscured by a selected part on this side of the plane.
    // FIXME: This would be better solved by remembering which contours are active. We will
    // probably need that anyway because there is not other way to find out which contours
    // to render. If you want to uncomment it, fix it first. It does not work yet.
    /*for (size_t id = 0; id < m_part_selection.parts.size(); ++id) {
        if (! m_part_selection.parts[id].selected) {
            Vec3f pos, normal;
            const ModelObject* model_object = m_part_selection.model_object;
            const Vec3d volume_offset = m_part_selection.model_object->volumes[id]->get_offset();
            Transform3d tr = model_object->instances[m_part_selection.instance_idx]->get_matrix() * model_object->volumes[id]->get_matrix();
            if (m_part_selection.parts[id].raycaster.unproject_on_mesh(mouse_position, tr, camera, pos, normal))
                return false;
        }
    }*/

    if (respect_contours)
    {
        // Do not react to clicks outside a contour (or inside a contour that is ignored)
        int cont_id = m_c->object_clipper()->is_projection_inside_cut(hit);
        if (cont_id == -1)
            return false;
        if (m_part_selection.valid()) {
            const std::vector<size_t>& ign = *m_part_selection.get_ignored_contours_ptr();
            if (std::find(ign.begin(), ign.end(), cont_id) != ign.end())
                return false;
        }    
    }
    

    // recalculate hit to object's local position
    Vec3d hit_d = hit;
    hit_d -= mi->get_offset();
    hit_d[Z] -= sla_shift;

    // Return both the point and the facet normal.
    pos = hit_d;
    pos_world = hit;

    return true; 
}

void GLGizmoCut3D::clear_selection()
{
    m_selected.clear();
    m_selected_count = 0;
}

void GLGizmoCut3D::reset_connectors()
{
    m_c->selection_info()->model_object()->cut_connectors.clear();
    update_raycasters_for_picking();
    clear_selection();
    check_and_update_connectors_state();
}

void GLGizmoCut3D::init_connector_shapes()
{
    for (const CutConnectorType& type : {CutConnectorType::Dowel, CutConnectorType::Plug, CutConnectorType::Snap})
        for (const CutConnectorStyle& style : {CutConnectorStyle::Frustum, CutConnectorStyle::Prism}) {
            if (type == CutConnectorType::Dowel && style == CutConnectorStyle::Frustum)
                continue;
            for (const CutConnectorShape& shape : {CutConnectorShape::Circle, CutConnectorShape::Hexagon, CutConnectorShape::Square, CutConnectorShape::Triangle}) {
                if (type == CutConnectorType::Snap && shape != CutConnectorShape::Circle)
                    continue;
                const CutConnectorAttributes attribs = { type, style, shape };
                indexed_triangle_set its = get_connector_mesh(attribs);
                m_shapes[attribs].model.init_from(its);
                m_shapes[attribs].mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));
            }
        }
}

void GLGizmoCut3D::update_connector_shape()
{
    CutConnectorAttributes attribs = { m_connector_type, CutConnectorStyle(m_connector_style), CutConnectorShape(m_connector_shape_id) };

    if (m_connector_type == CutConnectorType::Snap) {
        indexed_triangle_set its = get_connector_mesh(attribs);
        m_shapes[attribs].reset();
        m_shapes[attribs].model.init_from(its);
        m_shapes[attribs].mesh_raycaster = std::make_unique<MeshRaycaster>(std::make_shared<const TriangleMesh>(std::move(its)));

        //const indexed_triangle_set its = get_connector_mesh(attribs);
        //m_connector_mesh.clear();
        //m_connector_mesh = TriangleMesh(its);
    }


}

bool GLGizmoCut3D::cut_line_processing() const
{
    return !m_line_beg.isApprox(Vec3d::Zero());
}

void GLGizmoCut3D::discard_cut_line_processing()
{
    m_line_beg = m_line_end = Vec3d::Zero();
}

bool GLGizmoCut3D::process_cut_line(SLAGizmoEventType action, const Vec2d& mouse_position)
{
    const Camera& camera = wxGetApp().plater()->get_camera();

    Vec3d pt;
    Vec3d dir;
    MeshRaycaster::line_from_mouse_pos(mouse_position, Transform3d::Identity(), camera, pt, dir);
    dir.normalize();
    pt += dir; // Move the pt along dir so it is not clipped.

    if (action == SLAGizmoEventType::LeftDown && !cut_line_processing()) {
        m_line_beg = pt;
        m_line_end = pt;
        on_unregister_raycasters_for_picking();
        return true;
    }

    if (cut_line_processing()) {
        if (CutMode(m_mode) == CutMode::cutTongueAndGroove)
            m_groove_editing = true;
        reset_cut_by_contours();

        m_line_end = pt;
        if (action == SLAGizmoEventType::LeftDown || action == SLAGizmoEventType::LeftUp) {
            Vec3d line_dir = m_line_end - m_line_beg;
            if (line_dir.norm() < 3.0)
                return true;

            Vec3d cross_dir = line_dir.cross(dir).normalized();
            Eigen::Quaterniond q;
            Transform3d m = Transform3d::Identity();
            m.matrix().block(0, 0, 3, 3) = q.setFromTwoVectors(Vec3d::UnitZ(), cross_dir).toRotationMatrix();

            const Vec3d new_plane_center = m_bb_center + cross_dir * cross_dir.dot(pt - m_bb_center);
            // update transformed bb
            const auto new_tbb = transformed_bounding_box(new_plane_center, m);
            const GLVolume* first_volume = m_parent.get_selection().get_first_volume();
            Vec3d instance_offset = first_volume->get_instance_offset();
            instance_offset[Z] += first_volume->get_sla_shift_z();

            const Vec3d trans_center_pos = m.inverse() * (new_plane_center - instance_offset) + new_tbb.center();
            if (new_tbb.contains(trans_center_pos)) {
                Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Cut by line"), UndoRedo::SnapshotType::GizmoAction);
                m_transformed_bounding_box = new_tbb;
                set_center(new_plane_center);
                m_start_dragging_m = m_rotation_m = m;
                m_ar_plane_center = m_plane_center;
            }

            m_angle_arc.reset();
            discard_cut_line_processing();

            if (CutMode(m_mode) == CutMode::cutTongueAndGroove) {
                m_groove_editing = false;
                reset_cut_by_contours();
            }
        }
        else if (action == SLAGizmoEventType::Moving)
            this->set_dirty();
        return true;
    }
    return false;
}

bool GLGizmoCut3D::add_connector(CutConnectors& connectors, const Vec2d& mouse_position)
{
    if (!m_connectors_editing)
        return false;

    Vec3d pos;
    Vec3d pos_world;
    if (unproject_on_cut_plane(mouse_position.cast<double>(), pos, pos_world)) {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Add connector"), UndoRedo::SnapshotType::GizmoAction);
        unselect_all_connectors();

        connectors.emplace_back(pos, m_rotation_m,
                                m_connector_size * 0.5f, m_connector_depth_ratio,
                                m_connector_size_tolerance * 0.5f, m_connector_depth_ratio_tolerance,
                                m_connector_angle,
                                CutConnectorAttributes( CutConnectorType(m_connector_type),
                                                        CutConnectorStyle(m_connector_style),
                                                        CutConnectorShape(m_connector_shape_id)));
        m_selected.push_back(true);
        m_selected_count = 1;
        assert(m_selected.size() == connectors.size());
        update_raycasters_for_picking();
        m_parent.set_as_dirty();
        check_and_update_connectors_state();

        return true;
    }
    return false;
}

bool GLGizmoCut3D::delete_selected_connectors(CutConnectors& connectors)
{
    if (connectors.empty())
        return false;

    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _u8L("Delete connector"), UndoRedo::SnapshotType::GizmoAction);

    // remove  connectors
    for (int i = int(connectors.size()) - 1; i >= 0; i--)
        if (m_selected[i])
            connectors.erase(connectors.begin() + i);
    // remove selections
    m_selected.erase(std::remove_if(m_selected.begin(), m_selected.end(), [](const auto& selected) {
        return selected; }), m_selected.end());
    m_selected_count = 0;

    assert(m_selected.size() == connectors.size());
    update_raycasters_for_picking();
    m_parent.set_as_dirty();
    check_and_update_connectors_state();
    return true;
}

void GLGizmoCut3D::select_connector(int idx, bool select)
{
    m_selected[idx] = select;
    if (select)
        ++m_selected_count;
    else
        --m_selected_count;
}

bool GLGizmoCut3D::is_selection_changed(bool alt_down, bool shift_down)
{
    if (m_hover_id >= m_connectors_group_id) {
        if (alt_down)
            select_connector(m_hover_id - m_connectors_group_id, false);
        else {
            if (!shift_down)
                unselect_all_connectors();
            select_connector(m_hover_id - m_connectors_group_id, true);
        }
        return true;
    }
    return false;
}

void GLGizmoCut3D::process_selection_rectangle(CutConnectors &connectors)
{
    GLSelectionRectangle::EState rectangle_status = m_selection_rectangle.get_state();

    ModelObject* mo          = m_c->selection_info()->model_object();
    int          active_inst = m_c->selection_info()->get_active_instance();

    // First collect positions of all the points in world coordinates.
    Transformation trafo = mo->instances[active_inst]->get_transformation();
    trafo.set_offset(trafo.get_offset() + double(m_c->selection_info()->get_sla_shift()) * Vec3d::UnitZ());

    std::vector<Vec3d> points;
    for (const CutConnector&connector : connectors)
        points.push_back(connector.pos + trafo.get_offset());

    // Now ask the rectangle which of the points are inside.
    std::vector<unsigned int> points_idxs = m_selection_rectangle.contains(points);
    m_selection_rectangle.stop_dragging();

    for (size_t idx : points_idxs)
        select_connector(int(idx), rectangle_status == GLSelectionRectangle::EState::Select);
}

bool GLGizmoCut3D::gizmo_event(SLAGizmoEventType action, const Vec2d& mouse_position, bool shift_down, bool alt_down, bool control_down)
{
    if (m_curve)
        return m_curve_tool->on_key(action); // it takes the mouse in on_mouse()
    if (is_dragging() || m_connector_mode == CutConnectorMode::Auto)
        return false;

    if ( (m_hover_id < 0 || m_hover_id == CutPlane) && shift_down &&  ! m_connectors_editing &&
        (action == SLAGizmoEventType::LeftDown || action == SLAGizmoEventType::LeftUp || action == SLAGizmoEventType::Moving) )
        return process_cut_line(action, mouse_position);

    if (!m_keep_upper || !m_keep_lower)
        return false;

    if (!m_connectors_editing)
        return false;

    CutConnectors& connectors = m_c->selection_info()->model_object()->cut_connectors;

    if (action == SLAGizmoEventType::LeftDown) {
        if (shift_down || alt_down) {
            // left down with shift - show the selection rectangle:
            if (m_hover_id == -1)
                m_selection_rectangle.start_dragging(mouse_position, shift_down ? GLSelectionRectangle::EState::Select : GLSelectionRectangle::EState::Deselect);
        }
        else
            // If there is no selection and no hovering, add new point
            if (m_hover_id == -1 && !shift_down && !alt_down)
                if (!add_connector(connectors, mouse_position))
                    m_ldown_mouse_position = mouse_position;
        return true;
    }

    if (action == SLAGizmoEventType::LeftUp && !m_selection_rectangle.is_dragging()) {
        if ((m_ldown_mouse_position - mouse_position).norm() < 5.)
            unselect_all_connectors();
        return is_selection_changed(alt_down, shift_down);
    }

    // left up with selection rectangle - select points inside the rectangle:
    if ((action == SLAGizmoEventType::LeftUp || action == SLAGizmoEventType::ShiftUp || action == SLAGizmoEventType::AltUp) && m_selection_rectangle.is_dragging()) {
        // Is this a selection or deselection rectangle?
        process_selection_rectangle(connectors);
        return true;
    }

    // dragging the selection rectangle:
    if (action == SLAGizmoEventType::Dragging) {
        if (m_selection_rectangle.is_dragging()) {
            m_selection_rectangle.dragging(mouse_position);
            return true;
        }
        return false;
    }
    
    if (action == SLAGizmoEventType::RightDown && !shift_down) {
        // If any point is in hover state, this should initiate its move - return control back to GLCanvas:
        if (m_hover_id < m_connectors_group_id)
            return false;
        unselect_all_connectors();
        select_connector(m_hover_id - m_connectors_group_id, true);
        return delete_selected_connectors(connectors);
    }
    
    if (action == SLAGizmoEventType::Delete)
        return delete_selected_connectors(connectors);

    if (action == SLAGizmoEventType::SelectAll) {
        select_all_connectors();
        return true;
    }

    return false;
}

CommonGizmosDataID GLGizmoCut3D::on_get_requirements() const {
    if (m_curve)
        return m_curve_tool->requirements();
    return CommonGizmosDataID(
                int(CommonGizmosDataID::SelectionInfo)
              | int(CommonGizmosDataID::InstancesHider)
              | int(CommonGizmosDataID::ObjectClipper));
}

void GLGizmoCut3D::data_changed(bool is_serializing) 
{
    update_bb();
    if (m_curve)
        return; // no planar cut on screen
    if (auto oc = m_c->object_clipper())
        oc->set_behavior(m_connectors_editing, m_connectors_editing, double(m_contour_width));
}




indexed_triangle_set GLGizmoCut3D::get_connector_mesh(CutConnectorAttributes connector_attributes)
{
    indexed_triangle_set connector_mesh;

    int   sectorCount{ 1 };
    switch (CutConnectorShape(connector_attributes.shape)) {
    case CutConnectorShape::Triangle:
        sectorCount = 3;
        break;
    case CutConnectorShape::Square:
        sectorCount = 4;
        break;
    case CutConnectorShape::Circle:
        sectorCount = 360;
        break;
    case CutConnectorShape::Hexagon:
        sectorCount = 6;
        break;
    default:
        break;
    }

    if (connector_attributes.type == CutConnectorType::Snap)
        connector_mesh = its_make_snap(1.0, 1.0, m_snap_space_proportion, m_snap_bulge_proportion);
    else if (connector_attributes.style == CutConnectorStyle::Prism)
        connector_mesh = its_make_cylinder(1.0, 1.0, (2 * PI / sectorCount));
    else if (connector_attributes.type == CutConnectorType::Plug)
        connector_mesh = its_make_frustum(1.0, 1.0, (2 * PI / sectorCount));
    else
        connector_mesh = its_make_frustum_dowel(1.0, 1.0, sectorCount);

    return connector_mesh;
}

void GLGizmoCut3D::apply_cut_connectors(ModelObject* mo, const std::string& connector_name)
{
    if (mo->cut_connectors.empty())
        return;

    size_t connector_id = mo->cut_id.connectors_cnt();
    for (const CutConnector& connector : mo->cut_connectors) {
        TriangleMesh mesh = TriangleMesh(get_connector_mesh(connector.attribs));
        // Mesh will be centered when loading.
        ModelVolume* new_volume = mo->add_volume(std::move(mesh), ModelVolumeType::NEGATIVE_VOLUME);

        // Transform the new modifier to be aligned inside the instance
        new_volume->set_transformation(translation_transform(connector.pos) * connector.rotation_m *
            rotation_transform(-connector.z_angle * Vec3d::UnitZ()) *
            scale_transform(Vec3f(connector.radius, connector.radius, connector.height).cast<double>()));

        new_volume->cut_info = { connector.attribs.type, connector.radius_tolerance, connector.height_tolerance };
        new_volume->name = connector_name + "-" + std::to_string(++connector_id);
    }
    mo->cut_id.increase_connectors_cnt(mo->cut_connectors.size());

    // delete all connectors
    mo->cut_connectors.clear();
}



// ------------------------------------------------------------------------------------------------ Curve mode

static const ColorRGBA CURVE_PATH_COLOR   = {0.f, 0.588f, 0.533f, 1.f}; // Orca teal
static const ColorRGBA CURVE_POINT_COLOR  = {1.f, 0.55f, 0.f, 1.f};
static const ColorRGBA CURVE_STAY_COLOR   = {0.55f, 0.72f, 0.70f, 1.f};
static const ColorRGBA CURVE_MOVED_COLOR  = {0.95f, 0.62f, 0.25f, 1.f};
static const ColorRGBA CURVE_BRIDGE_COLOR = {0.9f, 0.1f, 0.1f, 1.f};

// A cut in flight: what it is computed from (copied on the UI thread, the job never touches the Model, and
// kept to detect edits made meanwhile) and what came out.
struct CurveCutJob
{
    // Each model part is cut on its own and keeps its settings and filament in the pieces. Meshes have the
    // instance rotation and scale baked in, relative to its offset.
    struct Part { size_t volume_idx; indexed_triangle_set mesh; };
    std::vector<Part>        parts;
    std::vector<PathCut::V3> pts; // relative to the offset too
    Vec3d                    view_dir{Vec3d::UnitY()};
    float                    kerf{0.2f};
    PathCut::ViewLimits      limits;
    // Volumes that are not cut (negative volumes, modifiers, support blockers / enforcers): each goes to the
    // pieces it is in, both if the cut runs through it. A negative volume only removes material of its own
    // object, so a hole kept whole in both pieces is the hole cut in two.
    std::vector<Part>        extras;
    int                      obj_idx{-1};
    const ModelObject       *mo{nullptr};
    Vec3d                    offset{Vec3d::Zero()};
    Transform3d              inst_matrix{Transform3d::Identity()};
    struct VolumeState { size_t id; Transform3d matrix; std::shared_ptr<const TriangleMesh> mesh; };
    std::vector<VolumeState> volumes; // the meshes are held so their addresses cannot be reused

    PathCut::Grouped           grouped; // all parts
    struct Piece { size_t volume_idx; indexed_triangle_set side[2]; }; // a part's share of side a / b
    std::vector<Piece>         pieces;
    // When the cut leaves a piece connected around it (side b): where it still holds together.
    std::vector<std::vector<PathCut::V3>> bridges;
    std::vector<unsigned char> extra_sides; // per extra: bit 0 in side_a, bit 1 in side_b
    std::string                error;       // translated
    // Set by the tool to drop the cut: the job worker is shared, and cancelling it would stop whatever job it
    // runs at that moment, which need not be this one.
    std::atomic<bool>          dropped{false};

    bool object_unchanged() const
    {
        const Model &model = wxGetApp().plater()->model();
        if (obj_idx < 0 || obj_idx >= int(model.objects.size()) || model.objects[obj_idx] != mo || mo->instances.size() != 1 ||
            !mo->instances.front()->get_matrix().isApprox(inst_matrix) || mo->volumes.size() != volumes.size())
            return false;
        for (size_t i = 0; i < volumes.size(); ++i)
            if (mo->volumes[i]->id().id != volumes[i].id || !mo->volumes[i]->get_matrix().isApprox(volumes[i].matrix) ||
                mo->volumes[i]->get_mesh_shared_ptr() != volumes[i].mesh)
                return false;
        return true;
    }
};

// Which pieces each volume that is not cut is in: those with material at some point of its surface (a hole
// is partly in the material it removes, a modifier in the part it changes). Bounding boxes are not enough:
// the box of one piece easily overlaps a hole of the other, which would then float away with it.
// sides: trees of side a and side b, none for an empty side.
static std::vector<unsigned char> extras_in_sides(const std::vector<CurveCutJob::Part> &extras, const std::optional<AABBMesh> (&sides)[2])
{
    std::vector<unsigned char> out(extras.size(), 0);
    const Vec3d                up = Vec3d(1e-4, 2e-4, 1.).normalized(); // off the axes, so the ray misses the edges
    unsigned char              bit = 1;
    for (const std::optional<AABBMesh> &side : sides) {
        if (side) {
            const AABBMesh &aabb = *side;
            auto inside = [&](const Vec3d &p) { return aabb.query_ray_hits(p, up).size() % 2 == 1; };
            for (size_t k = 0; k < extras.size(); ++k) {
                const indexed_triangle_set &m = extras[k].mesh;
                // The vertices and points inside each triangle: a hole through the piece has its vertices outside it.
                for (size_t t = 0; t < m.indices.size() && !(out[k] & bit); ++t) {
                    const Vec3d a = m.vertices[m.indices[t][0]].cast<double>(), b = m.vertices[m.indices[t][1]].cast<double>(),
                                c = m.vertices[m.indices[t][2]].cast<double>();
                    constexpr int n = 4;
                    for (int u = 0; u <= n && !(out[k] & bit); ++u)
                        for (int w = 0; u + w <= n; ++w)
                            if (inside(a + (b - a) * (double(u) / n) + (c - a) * (double(w) / n))) {
                                out[k] |= bit;
                                break;
                            }
                }
            }
        }
        bit <<= 1;
    }
    return out;
}

// Moves the piece to the free spot of the current plate nearest to the right of `rest`, keeping a gap to it
// and to every other object except `replaced` (the object being cut); just right of the rest when the plate
// has no room. (Plater::find_new_position arranges on the first plate, wherever the object is.)
static void place_piece(ModelObject &piece, const BoundingBoxf3 &rest, const ModelObject *replaced)
{
    constexpr double           gap = 5., step = 2.;
    Plater                    *plater = wxGetApp().plater();
    std::vector<BoundingBoxf3> obstacles{rest};
    for (const ModelObject *o : plater->model().objects)
        if (o != replaced)
            for (size_t i = 0; i < o->instances.size(); ++i)
                obstacles.emplace_back(o->instance_bounding_box(i));
    const BoundingBoxf3 bb   = piece.instance_bounding_box(0);
    const Vec2d         size = (bb.max - bb.min).head<2>();
    const BoundingBoxf3 bed  = plater->get_partplate_list().get_curr_plate()->get_build_volume();
    auto is_free = [&](const Vec2d &min) {
        const Vec2d max = min + size;
        if (min.x() < bed.min.x() || min.y() < bed.min.y() || max.x() > bed.max.x() || max.y() > bed.max.y())
            return false;
        for (const BoundingBoxf3 &o : obstacles)
            if (min.x() < o.max.x() + gap && max.x() > o.min.x() - gap && min.y() < o.max.y() + gap && max.y() > o.min.y() - gap)
                return false;
        return true;
    };
    const Vec2d target(rest.max.x() + gap, rest.min.y());
    Vec2d       best    = target;
    double      best_d2 = std::numeric_limits<double>::max();
    for (double x = bed.min.x(); x + size.x() <= bed.max.x(); x += step)
        for (double y = bed.min.y(); y + size.y() <= bed.max.y(); y += step)
            if (const double d2 = (Vec2d(x, y) - target).squaredNorm(); d2 < best_d2 && is_free(Vec2d(x, y))) {
                best    = Vec2d(x, y);
                best_d2 = d2;
            }
    const Vec2d delta = best - bb.min.head<2>();
    piece.instances[0]->set_offset(piece.instances[0]->get_offset() + Vec3d(delta.x(), delta.y(), 0.));
    piece.invalidate_bounding_box();
}

CommonGizmosDataID GLGizmoCut3D::Curve::requirements() const
{
    // No InstancesHider: the other objects stay on screen, the pieces of earlier cuts among them.
    return CommonGizmosDataID(int(CommonGizmosDataID::SelectionInfo) | int(CommonGizmosDataID::Raycaster) |
                              int(CommonGizmosDataID::ObjectClipper));
}

void GLGizmoCut3D::Curve::start_over()
{
    if (m_running) // a cut still running is dropped: it would apply later, on whatever is done by then
        m_running->dropped = true;
    m_running.reset();
    reset_path();
    m_message.clear();
}

void GLGizmoCut3D::Curve::set_message(const std::string &text, bool error)
{
    m_message          = text;
    m_message_is_error = error;
    if (!text.empty()) // what the panel says, for a log sent with a report
        BOOST_LOG_TRIVIAL(info) << "Cut along path: " << (error ? "error: " : "") << text;
    m_parent.set_as_dirty();
}

void GLGizmoCut3D::Curve::reset_path()
{
    clear_pending();
    m_points.clear();
    m_object        = nullptr;
    m_preview_dirty = true;
}

void GLGizmoCut3D::Curve::reset_settings()
{
    const Curve d(m_cut);
    m_sweep       = d.m_sweep;
    m_turn        = d.m_turn;
    m_tilt        = d.m_tilt;
    m_kerf        = d.m_kerf;
    m_lim_front   = d.m_lim_front;
    m_lim_back    = d.m_lim_back;
    m_lim_start   = d.m_lim_start;
    m_lim_end     = d.m_lim_end;
    m_limits_open = d.m_limits_open;
}

void GLGizmoCut3D::Curve::clear_pending()
{
    if (m_pending && !m_message_is_error) // the note about the preview goes with it, an error stays
        m_message.clear();
    m_pending.reset();
    m_piece_stay.reset();
    m_piece_moved.reset();
    m_bridge.reset();
    show_object(true);
}

// While the preview is shown, the object itself is hidden so only the pieces are seen.
void GLGizmoCut3D::Curve::show_object(bool show)
{
    if (show == !m_object_hidden)
        return;
    const Selection   &selection = m_parent.get_selection();
    const Model       &model     = wxGetApp().plater()->model();
    const int          obj_idx   = selection.get_object_idx();
    const ModelObject *mo        = obj_idx >= 0 && obj_idx < int(model.objects.size()) ? model.objects[obj_idx] : nullptr;
    if (show) {
        m_parent.toggle_model_objects_visibility(true);
        m_object_hidden = false;
    } else if (mo != nullptr) {
        m_parent.toggle_model_objects_visibility(false, mo, selection.get_instance_idx());
        m_object_hidden = true;
    }
    m_parent.set_as_dirty();
}

bool GLGizmoCut3D::Curve::raycast(const Vec2d &mouse_pos, Vec3d &hit_world) const
{
    CommonGizmosDataPool *c    = m_cut.m_c;
    const ModelObject    *mo   = c->selection_info() ? c->selection_info()->model_object() : nullptr;
    const int             inst = m_parent.get_selection().get_instance_idx();
    if (mo == nullptr || inst < 0 || inst >= int(mo->instances.size()) || c->raycaster() == nullptr)
        return false;
    const auto        &raycasters = c->raycaster()->raycasters();
    const Camera      &camera     = wxGetApp().plater()->get_camera();
    const Transform3d  inst_m     = mo->instances[inst]->get_matrix();
    double             best       = std::numeric_limits<double>::max();
    for (size_t i = 0; i < mo->volumes.size() && i < raycasters.size(); ++i) {
        if (!mo->volumes[i]->is_model_part())
            continue;
        const Transform3d trafo = inst_m * mo->volumes[i]->get_matrix();
        Vec3f             hit, normal;
        // No section view in this tool: a clipping plane left from the planar cut must not hide part of the mesh.
        static const ClippingPlane no_clip = ClippingPlane::ClipsNothing();
        if (raycasters[i]->unproject_on_mesh(mouse_pos, trafo, camera, hit, normal, &no_clip)) {
            const Vec3d w = trafo * hit.cast<double>();
            if (const double d = (camera.get_position() - w).squaredNorm(); d < best) {
                best      = d;
                hit_world = w;
            }
        }
    }
    return best < std::numeric_limits<double>::max();
}

void GLGizmoCut3D::Curve::add_point(const Vec3d &hit)
{
    const ModelObject *mo = m_cut.m_c->selection_info() ? m_cut.m_c->selection_info()->model_object() : nullptr;
    if (mo == nullptr)
        return;
    if (m_object != mo)
        m_points.clear();
    m_object = mo;
    if (m_points.empty()) {
        m_view_dir    = wxGetApp().plater()->get_camera().get_dir_forward();
        m_inst_matrix = mo->instances.front()->get_matrix();
    }
    clear_pending();
    m_points.push_back(hit);
    m_message.clear();
    m_preview_dirty = true;
    m_parent.set_as_dirty();
}

bool GLGizmoCut3D::Curve::on_mouse(const wxMouseEvent &mouse_event)
{
    if (m_running) // the scene stays as it is while a cut runs (zooming is fine)
        return mouse_event.GetWheelRotation() == 0;
    const Vec2d mouse_pos(mouse_event.GetX(), mouse_event.GetY());
    if (mouse_event.LeftDown()) {
        m_press_on_object = m_orbiting = false; // a lost release must not leave a press behind
        if (mouse_event.CmdDown())
            return false;
        Vec3d      hit;
        const bool on_part = raycast(mouse_pos, hit);
        // Empty space: the canvas orbits. On the object the press is kept from the canvas, which would move the
        // object; while the preview is shown the object is hidden and every press is kept, so a click on the
        // pieces does not deselect it.
        if (!on_part && m_parent.get_first_hover_volume_idx() < 0 && !m_pending)
            return false;
        m_press_on_object  = true;
        m_press_adds_point = on_part && !previewing();
        m_press_pos = m_last_pos = mouse_pos;
        m_press_hit        = hit;
        return true;
    }
    if (m_press_on_object && mouse_event.Dragging() && mouse_event.LeftIsDown()) {
        if (!m_orbiting && (mouse_pos - m_press_pos).norm() > 4.) {
            m_orbiting = true;
            if (!m_parent.has_mouse_capture())
                m_parent.get_wxglcanvas()->CaptureMouse(); // released by the canvas on button up
        }
        // Orbit as the canvas does on empty space, with the user's settings, around the selected object.
        const AppConfig *cfg = wxGetApp().app_config;
        if (m_orbiting && std::atoi(cfg->get("left_mouse_drag_action").c_str()) == int(GLCanvas3D::MouseAction::Rotation)) {
            const std::string mult = cfg->get("camera_orbit_mult");
            const Vec2d rot = (mouse_pos - m_last_pos) * (PI * 0.8 / 180.) * (mult.empty() ? 1. : string_to_double_decimal_point(mult));
            Camera &camera  = wxGetApp().plater()->get_camera();
            if (cfg->get_bool("use_free_camera"))
                camera.rotate_local_around_target(Vec3d(rot.y(), rot.x(), 0.));
            else {
                camera.recover_from_free_camera();
                camera.rotate_on_sphere_with_target(rot.x(), rot.y(), true, m_parent.get_selection().get_bounding_box().center());
            }
            camera.auto_type(Camera::EType::Perspective);
            m_parent.set_as_dirty();
        }
        m_last_pos = mouse_pos;
        return true;
    }
    if (m_press_on_object && mouse_event.LeftUp()) {
        m_press_on_object = false;
        if (!m_orbiting && m_press_adds_point)
            add_point(m_press_hit);
        m_orbiting = false;
        return true;
    }
    // A right click removes the last point; a right drag pans the view as usual.
    if (mouse_event.RightDown()) {
        m_right_press = true;
        m_right_pos   = mouse_pos;
        return false;
    }
    if (mouse_event.RightUp() && m_right_press) {
        m_right_press = false;
        if ((mouse_pos - m_right_pos).norm() <= 4. && !m_points.empty() && !previewing()) {
            m_points.pop_back();
            m_preview_dirty = true;
            m_parent.set_as_dirty();
            return true;
        }
    }
    return false;
}

bool GLGizmoCut3D::Curve::on_key(SLAGizmoEventType action)
{
    if (m_running)
        return false;
    if (action == SLAGizmoEventType::ApplyChanges && !previewing() && m_points.size() >= 2) {
        wxGetApp().CallAfter([this]() { start_cut(); });
        return true;
    }
    if (action == SLAGizmoEventType::Escape && previewing()) { // back to editing; Esc again closes the tool
        clear_pending();
        m_preview_dirty = true;
        return true;
    }
    return false;
}

// The view direction locked at the first point, or forced level with the bed, vertical, or set by hand.
Vec3d GLGizmoCut3D::Curve::sweep_dir() const
{
    switch (m_sweep) {
    case Sweep::Level: {
        const Vec3d d(m_view_dir.x(), m_view_dir.y(), 0.);
        return d.norm() > 1e-6 ? Vec3d(d.normalized()) : Vec3d(Vec3d::UnitY());
    }
    case Sweep::Vertical: return m_view_dir.z() > 0. ? Vec3d(Vec3d::UnitZ()) : Vec3d(-Vec3d::UnitZ());
    case Sweep::Custom: {
        const double turn = m_turn * PI / 180., tilt = m_tilt * PI / 180.;
        return {std::cos(tilt) * std::cos(turn), std::cos(tilt) * std::sin(turn), -std::sin(tilt)};
    }
    default: return m_view_dir;
    }
}

PathCut::ViewLimits GLGizmoCut3D::Curve::view_limits() const
{
    PathCut::ViewLimits l;
    l.front = m_lim_front.on ? m_lim_front.mm : -1.;
    l.back  = m_lim_back.on ? m_lim_back.mm : -1.;
    l.start = m_lim_start.on ? m_lim_start.mm : -1.;
    l.end   = m_lim_end.on ? m_lim_end.mm : -1.;
    return l;
}

// The path through the points and the wall it sweeps, clipped to a little past the object where unlimited.
void GLGizmoCut3D::Curve::rebuild_preview()
{
    m_preview_dirty = false;
    m_curve.reset();
    m_wall.reset();
    if (!m_sphere.is_initialized())
        m_sphere.init_from(smooth_sphere(16, 1.f));
    const std::vector<PathCut::V3> pts(m_points.begin(), m_points.end());
    if (pts.size() < 2)
        return;
    GLModel::Geometry line;
    line.format = {GLModel::Geometry::EPrimitiveType::LineStrip, GLModel::Geometry::EVertexLayout::P3};
    for (const PathCut::V3 &p : PathCut::smooth_path(pts)) {
        line.add_vertex(Vec3f(p.cast<float>()));
        line.add_index(unsigned(line.vertices_count() - 1));
    }
    m_curve.init_from(std::move(line));

    const BoundingBoxf3       bb = m_parent.get_selection().get_bounding_box();
    const PathCut::ViewCutter vc = PathCut::make_view_cutter(pts, sweep_dir(), bb.min, bb.max, m_kerf, view_limits());
    if (!bb.defined || !vc.valid())
        return;
    double lo = std::numeric_limits<double>::max(), hi = -lo;
    for (int c = 0; c < 8; ++c) {
        const double h = vc.frame.height(Vec3d(c & 1 ? bb.max.x() : bb.min.x(), c & 2 ? bb.max.y() : bb.min.y(), c & 4 ? bb.max.z() : bb.min.z()));
        lo = std::min(lo, h);
        hi = std::max(hi, h);
    }
    if (vc.limit_depth) {
        lo = std::max(lo, vc.h_min);
        hi = std::min(hi, vc.h_max);
    }
    const double      reach = bb.size().norm() * 0.6;
    const PathCut::V2 c     = vc.frame.to2d(bb.center());
    GLModel::Geometry g;
    g.format = {GLModel::Geometry::EPrimitiveType::Triangles, GLModel::Geometry::EVertexLayout::P3};
    for (size_t i = 0; i + 1 < vc.path.size(); ++i) {
        PathCut::V2 a = vc.path[i], b = vc.path[i + 1];
        if ((i == 0 && !vc.limit_start) || (i + 2 == vc.path.size() && !vc.limit_end)) {
            if ((a - c).norm() > reach) a = c + (a - c).normalized() * reach;
            if ((b - c).norm() > reach) b = c + (b - c).normalized() * reach;
        }
        const unsigned base = unsigned(g.vertices_count());
        for (const auto &[q, h] : {std::pair(a, lo), std::pair(b, lo), std::pair(b, hi), std::pair(a, hi)})
            g.add_vertex(Vec3f(vc.frame.to3d(q, h).cast<float>()));
        g.add_triangle(base, base + 1, base + 2);
        g.add_triangle(base, base + 2, base + 3);
    }
    m_wall.init_from(std::move(g));
}

// The line where the object left by the last cut still holds together, on that object as it is now.
void GLGizmoCut3D::Curve::render_hint(const Camera &camera)
{
    if (!m_hint.is_initialized() || previewing())
        return;
    const ModelObject *obj = nullptr;
    for (const ModelObject *o : wxGetApp().plater()->model().objects)
        if (o->id() == m_hint_object) obj = o;
    if (obj == nullptr || obj->instances.size() != 1) {
        m_hint.reset();
        return;
    }
    GLShaderProgram *shader = wxGetApp().get_shader("flat");
    if (shader == nullptr)
        return;
    const Transform3d moved = obj->instances.front()->get_matrix() * m_hint_inst.inverse();
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    shader->start_using();
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    shader->set_uniform("width", 0.6f);
    for (const bool hidden_pass : {true, false}) { // faint through the object, solid where it is in sight
        if (hidden_pass)
            glsafe(::glDisable(GL_DEPTH_TEST));
        else
            glsafe(::glEnable(GL_DEPTH_TEST));
        shader->set_uniform("view_model_matrix", camera.get_view_matrix() * moved);
        m_hint.set_color(ColorRGBA(CURVE_BRIDGE_COLOR.r(), CURVE_BRIDGE_COLOR.g(), CURVE_BRIDGE_COLOR.b(), hidden_pass ? 0.35f : 1.f));
        m_hint.render();
    }
    shader->stop_using();
    glsafe(::glEnable(GL_DEPTH_TEST));
    glsafe(::glDisable(GL_BLEND));
}

void GLGizmoCut3D::Curve::render()
{
    render_hint(wxGetApp().plater()->get_camera());
    if (m_points.empty())
        return;
    if (m_preview_dirty)
        rebuild_preview();
    const Camera      &camera = wxGetApp().plater()->get_camera();
    const Transform3d &view   = camera.get_view_matrix();
    if (previewing()) {
        if (GLShaderProgram *shader = wxGetApp().get_shader("gouraud_light")) {
            shader->start_using();
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());
            shader->set_uniform("emission_factor", 0.1f);
            shader->set_uniform("view_normal_matrix", Matrix3d(view.matrix().block(0, 0, 3, 3)));
            for (auto [model, shift, color] : {std::tuple(&m_piece_stay, m_piece_lift, CURVE_STAY_COLOR),
                                               std::tuple(&m_piece_moved, Vec3d(m_piece_shift + m_piece_lift), CURVE_MOVED_COLOR)}) {
                shader->set_uniform("view_model_matrix", view * Geometry::translation_transform(m_pending->offset + shift));
                model->set_color(color);
                model->render();
            }
            shader->stop_using();
        }
    } else if (m_wall.is_initialized()) {
        if (GLShaderProgram *shader = wxGetApp().get_shader("flat")) {
            glsafe(::glDisable(GL_CULL_FACE));
            glsafe(::glEnable(GL_BLEND));
            glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
            shader->start_using();
            shader->set_uniform("view_model_matrix", view);
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());
            m_wall.set_color(ColorRGBA(CURVE_PATH_COLOR.r(), CURVE_PATH_COLOR.g(), CURVE_PATH_COLOR.b(), 0.25f));
            m_wall.render();
            shader->stop_using();
            glsafe(::glDisable(GL_BLEND));
            glsafe(::glEnable(GL_CULL_FACE));
        }
    }

    // The path and its points twice: faint through everything, so the whole path stays readable, then solid
    // where nothing is in front of them, drawn a hair towards the viewer so the surface they lie on does not
    // hide them.
    const BoundingBoxf3 sel_bb = m_parent.get_selection().get_bounding_box();
    const Vec3d         toward = -camera.get_dir_forward() * std::clamp(sel_bb.size().norm() * 0.003, 0.05, 0.6);
    const Matrix4d     &proj   = camera.get_projection_matrix().matrix();
    const double        vp_h   = std::max(1, int(camera.get_viewport()[3]));
    const double        max_r  = std::clamp(sel_bb.size().norm() * 0.004, 0.15, 1.2);
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    for (const bool hidden_pass : {true, false}) {
        const Transform3d bias  = hidden_pass ? Transform3d::Identity() : Transform3d(Geometry::translation_transform(toward));
        const float       alpha = hidden_pass ? 0.25f : 1.f;
        if (hidden_pass)
            glsafe(::glDisable(GL_DEPTH_TEST));
        else
            glsafe(::glEnable(GL_DEPTH_TEST));
        GLShaderProgram *shader = wxGetApp().get_shader("flat");
        if (shader != nullptr && m_curve.is_initialized()) {
            shader->start_using();
            shader->set_uniform("view_model_matrix", view * bias);
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());
            shader->set_uniform("width", 0.4f);
            m_curve.set_color(ColorRGBA(CURVE_PATH_COLOR.r(), CURVE_PATH_COLOR.g(), CURVE_PATH_COLOR.b(), alpha));
            m_curve.render();
            shader->stop_using();
        }
        if (shader != nullptr && previewing() && m_bridge.is_initialized()) {
            shader->start_using();
            shader->set_uniform("view_model_matrix", view * bias * Geometry::translation_transform(m_bridge_shift));
            shader->set_uniform("projection_matrix", camera.get_projection_matrix());
            shader->set_uniform("width", 0.6f);
            m_bridge.set_color(ColorRGBA(CURVE_BRIDGE_COLOR.r(), CURVE_BRIDGE_COLOR.g(), CURVE_BRIDGE_COLOR.b(), alpha));
            m_bridge.render();
            shader->stop_using();
        }
        if ((shader = wxGetApp().get_shader("gouraud_light")) == nullptr)
            continue;
        shader->start_using();
        shader->set_uniform("projection_matrix", camera.get_projection_matrix());
        shader->set_uniform("emission_factor", 0.5f);
        m_sphere.set_color(ColorRGBA(CURVE_POINT_COLOR.r(), CURVE_POINT_COLOR.g(), CURVE_POINT_COLOR.b(), alpha));
        for (const Vec3d &p : m_points) {
            // A few pixels across however far the view is zoomed in: one pixel at the point is 2 w / (P11 h).
            const Vec4d       pv    = proj * (view * Vec4d(p.x(), p.y(), p.z(), 1.));
            const double      r     = std::min(max_r, 8. * std::abs(pv.w()) / (std::abs(proj(1, 1)) * vp_h));
            const Transform3d model = bias * Geometry::translation_transform(p) * Geometry::scale_transform(r);
            shader->set_uniform("view_model_matrix", view * model);
            shader->set_uniform("view_normal_matrix", Matrix3d(view.matrix().block(0, 0, 3, 3) * model.matrix().block(0, 0, 3, 3).inverse().transpose()));
            m_sphere.render();
        }
        shader->stop_using();
    }
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glEnable(GL_DEPTH_TEST));
}

void GLGizmoCut3D::Curve::start_cut()
{
    if (m_running)
        return;
    clear_pending();
    const Selection &selection = m_parent.get_selection();
    const int        obj_idx   = selection.get_object_idx();
    Plater          *plater    = wxGetApp().plater();
    // Never silently: a preview button that does nothing looks broken.
    ModelObject *mo = obj_idx >= 0 && obj_idx < int(plater->model().objects.size()) ? plater->model().objects[obj_idx] : nullptr;
    if (mo == nullptr || mo != m_object) {
        reset_path();
        return set_message(_u8L("Select the object to cut and place the points on it again."), true);
    }
    // The cut replaces the object by its pieces, so other copies of it would go too.
    if (mo->instances.size() > 1)
        return set_message(_u8L("This object has several copies. Cutting it would remove the other copies: make them separate "
                                "objects first, then cut one of them."), true);
    const ModelInstance *mi = mo->instances.front();
    if (!mi->get_matrix().isApprox(m_inst_matrix)) {
        reset_path();
        return set_message(_u8L("The object was moved since the points were placed. Place them again."), true);
    }

    // Millimetres as printed: the instance rotation and scale are baked into the meshes, the offset is kept.
    auto st         = std::make_shared<CurveCutJob>();
    st->obj_idx     = obj_idx;
    st->mo          = mo;
    st->offset      = mi->get_offset();
    st->inst_matrix = mi->get_matrix();
    const Transform3d inst_no_offset = mi->get_transformation().get_matrix_no_offset();
    for (size_t i = 0; i < mo->volumes.size(); ++i) {
        const ModelVolume *v = mo->volumes[i];
        st->volumes.push_back({v->id().id, v->get_matrix(), v->get_mesh_shared_ptr()});
        indexed_triangle_set its = v->mesh().its;
        its_transform(its, inst_no_offset * v->get_matrix(), true);
        if (v->is_model_part())
            st->parts.push_back({i, std::move(its)});
        else
            st->extras.push_back({i, std::move(its)});
    }
    for (const Vec3d &p : m_points)
        st->pts.emplace_back(p - st->offset);
    st->view_dir = sweep_dir();
    st->kerf     = m_kerf;
    st->limits   = view_limits();

    m_running    = st;
    m_busy_since = std::chrono::steady_clock::now();
    set_message(_u8L("Cutting, please wait..."), false);
    const bool queued = queue_job(plater->get_ui_job_worker(),
        [st](Job::Ctl &ctl) {
            auto canceled = [&ctl, &st]() { return st->dropped || ctl.was_canceled(); };
            if (canceled())
                return;
            const std::string status = _u8L("Cutting along the path");
            ctl.update_status(0, status);
            // The progress notification stays until the job reports 100 %, also when the cut stops with a message.
            struct Done
            {
                Job::Ctl          &ctl;
                const std::string &status;
                ~Done() { try { ctl.update_status(100, status); } catch (...) {} }
            } done{ctl, status};
            BoundingBoxf3 bb;
            size_t        n_tris = 0;
            for (CurveCutJob::Part &p : st->parts) {
                PathCut::make_edge_manifold(p.mesh);
                bb.merge(Slic3r::bounding_box(p.mesh));
                n_tris += p.mesh.indices.size();
            }
            BOOST_LOG_TRIVIAL(info) << "Cut along path: " << st->parts.size() << " parts, " << n_tris << " triangles, kerf " << st->kerf;
            {
                // The picked points, relative to the instance offset, to reproduce a cut from the log.
                std::ostringstream pts;
                pts << "path:";
                for (const PathCut::V3 &p : st->pts) pts << ' ' << p.x() << ',' << p.y() << ',' << p.z();
                pts << " | instance matrix:";
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c) pts << ' ' << st->inst_matrix(r, c);
                BOOST_LOG_TRIVIAL(debug) << "Cut along path: " << pts.str();
            }
            const PathCut::ViewCutter cutter = PathCut::make_view_cutter(st->pts, st->view_dir, bb.min, bb.max, st->kerf, st->limits);
            if (!cutter.error.empty()) {
                st->error = cutter.error;
                return;
            }
            // Each part on its own, so that every piece keeps the settings and filament of the part it comes from.
            bool                             joined = false;
            std::vector<CurveCutJob::Part>  untouched;
            PathCut::Grouped                &all = st->grouped;
            for (CurveCutJob::Part &p : st->parts) {
                PathCut::CutResult res = PathCut::cut_with_slab(std::move(p.mesh), cutter, 0.5, canceled);
                if (canceled())
                    return;
                if (!res.error.empty()) {
                    st->error = res.error;
                    return;
                }
                if (res.first_cap >= res.mesh.indices.size()) { // the cut does not reach this part
                    untouched.push_back({p.volume_idx, std::move(res.mesh)});
                    continue;
                }
                bool             j = false;
                PathCut::Grouped g = PathCut::group_cut(res, cutter, &j);
                if (j) {
                    joined = true;
                    for (std::vector<PathCut::V3> &line : PathCut::connections(res))
                        st->bridges.push_back(std::move(line));
                }
                its_merge(all.side_a, g.side_a);
                its_merge(all.side_b, g.side_b);
                st->pieces.push_back({p.volume_idx, {std::move(g.side_a), std::move(g.side_b)}});
                ctl.update_status(int(90 * (&p - st->parts.data() + 1) / st->parts.size()), status);
            }
            // A part the cut does not reach goes to the side it is on.
            for (size_t k = 0; k < untouched.size(); ++k) {
                const auto  &vs   = untouched[k].mesh.vertices;
                const size_t step = std::max<size_t>(1, vs.size() / 2000);
                long         vote = 0;
                for (size_t v = 0; v < vs.size(); v += step) vote += cutter.side(vs[v].cast<double>());
                const int s = vote >= 0 ? 0 : 1;
                CurveCutJob::Piece piece{untouched[k].volume_idx, {}};
                piece.side[s] = std::move(untouched[k].mesh);
                st->pieces.push_back(std::move(piece));
            }
            // The merged sides above lack the untouched parts: add them for the preview and the checks below.
            for (size_t k = st->pieces.size() - untouched.size(); k < st->pieces.size(); ++k) {
                its_merge(all.side_a, st->pieces[k].side[0]);
                its_merge(all.side_b, st->pieces[k].side[1]);
            }
            // A piece still connected around the cut is shown with where it holds together: the cut can be performed
            // all the same, and a second cut across that line detaches it (an arm whose hand rests on the hip).
            if (joined && st->bridges.empty())
                st->error = _u8L("The cut does not separate the object: it is still connected around the path. Make the path "
                                 "cross the object completely, or change the limits.");
            else if (!joined && (all.side_a.indices.empty() || all.side_b.indices.empty()))
                st->error = _u8L("The path did not split the object. Make sure it crosses the object completely.");
            else if (!st->extras.empty()) {
                // Trees of the two sides, with the untouched parts, to place the volumes that are not cut.
                std::optional<AABBMesh> trees[2];
                for (int i = 0; i < 2; ++i)
                    if (const indexed_triangle_set &m = i == 0 ? all.side_a : all.side_b; !m.indices.empty()) trees[i].emplace(m);
                st->extra_sides = extras_in_sides(st->extras, trees);
            }
        },
        [this, alive = std::weak_ptr<char>(m_alive), st](bool canceled, std::exception_ptr &eptr) {
            if (alive.expired() || m_running != st)
                return; // the tool is gone, was closed or the cut cancelled meanwhile
            m_running.reset();
            if (eptr) {
                try { std::rethrow_exception(eptr); } catch (const std::exception &e) {
                    BOOST_LOG_TRIVIAL(error) << "Cut along path: " << e.what();
                }
                eptr = nullptr; // handled here
                st->error = _u8L("The cut failed unexpectedly. The log has the details.");
            }
            if (canceled)
                return set_message(_u8L("Cut cancelled."), false);
            cut_done(st);
        });
    if (!queued) {
        m_running.reset();
        set_message(_u8L("The cut could not be started. Try again."), true);
    }
    m_parent.set_as_dirty();
}

// The red line where a performed cut left the piece connected, on the object left.
// segments: pairs of points relative to the instance offset, with its rotation and scale baked in.
void GLGizmoCut3D::Curve::set_hint(const ModelObject &obj, const std::vector<PathCut::V3> &segments)
{
    m_hint_inst   = obj.instances.front()->get_matrix();
    m_hint_object = obj.id();
    const Vec3d       offset = obj.instances.front()->get_offset();
    GLModel::Geometry g;
    g.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
    for (size_t i = 0; i + 1 < segments.size(); i += 2) {
        g.add_vertex(Vec3f((offset + segments[i]).cast<float>()));
        g.add_vertex(Vec3f((offset + segments[i + 1]).cast<float>()));
        g.add_line(unsigned(g.vertices_count() - 2), unsigned(g.vertices_count() - 1));
    }
    m_hint.reset();
    m_hint.init_from(std::move(g));
}

// The cut is computed: show the pieces apart, the smaller one (detached when the cut is performed) moved away
// from the other along the line between their centres.
void GLGizmoCut3D::Curve::cut_done(const std::shared_ptr<CurveCutJob> &st)
{
    if (!st->error.empty())
        return set_message(st->error, true);
    if (!st->object_unchanged()) {
        reset_path();
        return set_message(_u8L("The object was changed while it was being cut. Cut it again."), true);
    }
    m_pending = st;
    const bool                  a_moves = std::abs(its_volume(st->grouped.side_a)) <= std::abs(its_volume(st->grouped.side_b));
    const indexed_triangle_set &moved   = a_moves ? st->grouped.side_a : st->grouped.side_b;
    const indexed_triangle_set &stay    = a_moves ? st->grouped.side_b : st->grouped.side_a;
    if (!stay.indices.empty())
        m_piece_stay.init_from(stay);
    if (!moved.indices.empty()) // empty when the cut leaves the piece connected (see bridges)
        m_piece_moved.init_from(moved);
    m_piece_shift = PathCut::preview_shift(moved, stay);
    m_piece_lift  = Vec3d(0., 0., PathCut::preview_lift(moved, stay, m_piece_shift));
    show_object(false);
    if (!st->bridges.empty()) {
        GLModel::Geometry g;
        g.format = {GLModel::Geometry::EPrimitiveType::Lines, GLModel::Geometry::EVertexLayout::P3};
        for (const std::vector<PathCut::V3> &line : st->bridges)
            for (size_t i = 0; i + 1 < line.size(); ++i) {
                g.add_vertex(Vec3f(line[i].cast<float>()));
                g.add_vertex(Vec3f(line[i + 1].cast<float>()));
                g.add_line(unsigned(g.vertices_count() - 2), unsigned(g.vertices_count() - 1));
            }
        m_bridge.init_from(std::move(g));
        // The connected piece is on side b.
        m_bridge_shift = m_pending->offset + m_piece_lift + (a_moves ? Vec3d::Zero() : m_piece_shift);
        return set_message(_u8L("The piece is still connected around the path, along the red line. Perform the cut, then cut "
                                "again across the red line to detach it."), false);
    }
    set_message(_u8L("Preview: the pieces are shown apart. Perform the cut if it is right, or edit it."), false);
}

// An exception escaping here (UI thread, from a CallAfter) would end the application.
void GLGizmoCut3D::Curve::apply_cut()
{
    const std::shared_ptr<CurveCutJob> st = m_pending;
    clear_pending();
    if (!st || !st->object_unchanged()) {
        reset_path();
        return set_message(_u8L("The object was changed while it was being cut. Cut it again."), true);
    }
    try {
        Plater      *plater = wxGetApp().plater();
        ModelObject *mo     = plater->model().objects[st->obj_idx];
        // The detached piece (the smaller one) first, then the rest. side: index into Piece::side; bit: in extra_sides.
        struct Side { int side; unsigned char bit; } sides[2] = {{0, 1}, {1, 2}};
        if (std::abs(its_volume(st->grouped.side_a)) > std::abs(its_volume(st->grouped.side_b)))
            std::swap(sides[0], sides[1]);
        const bool        both     = !st->grouped.side_a.indices.empty() && !st->grouped.side_b.indices.empty();
        // TRN %1%: the name of the object that was cut; "piece" is the part detached, "rest" what is left
        const std::string names[2] = {both ? GUI::format(_u8L("%1% - piece"), mo->name) : mo->name,
                                      both ? GUI::format(_u8L("%1% - rest"), mo->name) : mo->name};
        Model tmp;
        int   rest_with_bridges = -1; // index in tmp.objects of the object the bridges are on (side b)
        m_hint.reset();
        for (int i = 0; i < 2; ++i) {
            if ((sides[i].side == 0 ? st->grouped.side_a : st->grouped.side_b).indices.empty())
                continue; // a cut that leaves the piece connected (see bridges) may leave nothing on the other side
            ModelObject *no = nullptr;
            mo->clone_for_cut(&no);
            tmp.objects.push_back(no); // deleted with tmp
            no->clear_instances();
            no->cut_connectors.clear();
            no->cut_id.invalidate();
            no->name        = names[i];
            for (const CurveCutJob::Piece &piece : st->pieces) {
                const indexed_triangle_set &mesh = piece.side[sides[i].side];
                if (mesh.indices.empty())
                    continue;
                const ModelVolume *src = mo->volumes[piece.volume_idx];
                ModelVolume       *nv  = no->add_volume(TriangleMesh(mesh));
                nv->name               = st->parts.size() > 1 ? src->name : names[i];
                nv->config.apply(src->config);
                nv->set_material_id(src->material_id());
            }
            for (size_t k = 0; k < st->extras.size(); ++k)
                if (st->extra_sides[k] & sides[i].bit) {
                    const ModelVolume *src = mo->volumes[st->extras[k].volume_idx];
                    ModelVolume       *ev  = no->add_volume(TriangleMesh(st->extras[k].mesh), src->type());
                    ev->name               = src->name;
                    ev->config.apply(src->config);
                }
            no->add_instance()->set_offset(st->offset);
            no->invalidate_bounding_box();
            no->ensure_on_bed();
            if (sides[i].side == 1 && !st->bridges.empty())
                rest_with_bridges = int(tmp.objects.size()) - 1;
        }
        if (tmp.objects.size() == 2)
            place_piece(*tmp.objects[0], tmp.objects[1]->instance_bounding_box(0), mo);
        const size_t rest_idx = tmp.objects.size() - 1;

        m_parent.reset_all_gizmos();
        Plater::TakeSnapshot snapshot(plater, _u8L("Cut along path"));
        if (mo->is_cut()) // the other pieces of an earlier planar cut with connectors lose their link to this one
            wxGetApp().obj_list()->invalidate_cut_info_for_object(st->obj_idx);
        plater->apply_cut_object_to_model(size_t(st->obj_idx), tmp.objects);
        if (rest_with_bridges >= 0) {
            // The new objects are added at the end of the model, in order. The pieces have the instance
            // offset of the object that was cut (moved onto the bed), and its rotation and scale baked in.
            const ModelObjectPtrs &objects = plater->model().objects;
            const ModelObject     *rest    = objects[objects.size() - tmp.objects.size() + size_t(rest_with_bridges)];
            std::vector<PathCut::V3> segments;
            for (const std::vector<PathCut::V3> &line : st->bridges)
                for (size_t i = 0; i + 1 < line.size(); ++i) { segments.push_back(line[i]); segments.push_back(line[i + 1]); }
            set_hint(*rest, segments);
        }
        // A cut that leaves the piece connected needs another: the tool opens again on the rest, the last of the
        // new objects, ready for it. Once the piece is detached the cut is done and the settings go back to the
        // defaults for the next one.
        if (rest_with_bridges < 0)
            return reset_settings();
        const ObjectID next = plater->model().objects[plater->model().objects.size() - tmp.objects.size() + rest_idx]->id();
        wxGetApp().CallAfter([this, alive = std::weak_ptr<char>(m_alive), next]() {
            if (alive.expired())
                return;
            const ModelObjectPtrs &objects = wxGetApp().plater()->model().objects;
            for (size_t i = 0; i < objects.size(); ++i)
                if (objects[i]->id() == next) {
                    m_parent.get_selection().add_object(unsigned(i), true);
                    wxGetApp().obj_list()->update_selections();
                    m_parent.get_gizmos_manager().open_gizmo(GLGizmosManager::Cut);
                    break;
                }
        });
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << "Cut along path: applying the cut failed: " << e.what();
        wxGetApp().plater()->get_notification_manager()->push_notification(NotificationType::CustomNotification,
            NotificationManager::NotificationLevel::ErrorNotificationLevel, _u8L("The cut could not be applied."));
    }
}

void GLGizmoCut3D::Curve::render_input_window(float x, float y, float bottom_limit)
{
    ImGuiWrapper &imgui   = *m_cut.m_imgui;
    const bool    busy    = m_running != nullptr;
    auto          changed = [this]() { // a preview made with the old settings is dropped
        clear_pending();
        m_preview_dirty = true;
    };
    // A preview of an object changed meanwhile (moved, edited elsewhere) cannot be performed.
    if (m_pending && !m_pending->object_unchanged()) {
        clear_pending();
        set_message(_u8L("The object was changed during the preview. Make the preview again."), true);
    }

    ImGuiWrapper::push_toolbar_style(m_parent.get_scale());
    ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(FLT_MAX, std::max(100.f, bottom_limit - y)));
    m_cut.GizmoImguiSetNextWIndowPos(x, y, ImGuiCond_Always, 0.0f, 0.0f);
    m_cut.GizmoImguiBegin(m_cut.get_name(), ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar);
    // The Cut tool's frame padding and label column, so the mode row and the fields stay in place.
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f, 4.0f * m_parent.get_gizmos_manager().get_layout_scale()));
    const std::vector<std::string> sweeps{_u8L("From the view"), _u8L("Level with the bed"), _u8L("Vertical"), _u8L("Custom")};
    float label_w = 0.f;
    for (const std::string &l : {_u8L("Clearance (mm)"), _u8L("Cut direction"), _u8L("Turn (deg)"), _u8L("Tilt (deg)"), _u8L("In front (mm)"),
                                 _u8L("Behind (mm)"), _u8L("Beginning (mm)"), _u8L("Ending (mm)")})
        label_w = std::max(label_w, ImGui::CalcTextSize(l.c_str()).x);
    const float field_x = std::max(m_cut.m_label_width, ImGui::GetStyle().WindowPadding.x + ImGui::GetFrameHeight() * 1.5f + label_w);
    float       field_w = ImGui::CalcTextSize("000.00").x * 1.5f + 2.f * (ImGui::GetFrameHeight() + ImGui::GetStyle().ItemInnerSpacing.x);
    for (const std::string &s : sweeps)
        field_w = std::max(field_w, ImGui::CalcTextSize(s.c_str()).x + ImGui::GetFrameHeight() + 3.f * ImGui::GetStyle().FramePadding.x);

    if (const std::optional<ModeButton> clicked = m_cut.render_mode_buttons(ModeButton::Curve, !busy))
        wxGetApp().CallAfter([this, mode = size_t(*clicked)]() {
            m_cut.set_curve(false);
            if (mode != m_cut.m_mode) {
                m_cut.switch_to_mode(mode);
                m_cut.check_and_update_connectors_state();
            }
        });
    ImGui::Separator();

    imgui.disabled_begin(busy || previewing());
    ImGui::AlignTextToFramePadding();
    imgui.text(GUI::format(_u8L("Points: %1%"), m_points.size()));
    ImGui::SameLine();
    if (imgui.button(_L("Undo point"), ImVec2(0, 0), !m_points.empty())) {
        m_points.pop_back();
        changed();
    }
    auto float_row = [&](const std::string &label, const char *id, float &value, float step, float lo, float hi, const char *fmt) {
        ImGui::AlignTextToFramePadding();
        imgui.text(label);
        ImGui::SameLine(field_x);
        ImGui::PushItemWidth(field_w);
        if (ImGui::InputFloat(id, &value, step, step * 5.f, fmt))
            changed();
        ImGui::PopItemWidth();
        value = std::clamp(value, lo, hi);
    };
    float_row(_u8L("Clearance (mm)"), "##curve_kerf", m_kerf, 0.05f, 0.02f, 2.f, "%.2f");
    // The direction the path is swept along: as seen when the first point was placed, level with the bed (a cut
    // parallel to the bed for a path drawn from the front), vertical, or set by hand.
    int sweep = int(m_sweep);
    if (m_cut.render_combo(_u8L("Cut direction"), sweeps, sweep, field_x, field_w)) {
        if (Sweep(sweep) == Sweep::Custom) { // starting from the current direction
            const Vec3d d = sweep_dir();
            m_turn        = float(std::atan2(d.y(), d.x()) * 180. / PI);
            m_tilt        = float(std::asin(std::clamp(-d.z(), -1., 1.)) * 180. / PI);
        }
        m_sweep = Sweep(sweep);
        changed();
    }
    if (m_sweep == Sweep::View) {
        ImGui::SameLine();
        if (m_cut.render_reset_button("curve_view_dir", _u8L("Take the cut direction from the current view"))) {
            m_view_dir = wxGetApp().plater()->get_camera().get_dir_forward();
            changed();
        }
    } else if (m_sweep == Sweep::Custom) {
        float_row(_u8L("Turn (deg)"), "##curve_turn", m_turn, 1.f, -180.f, 180.f, "%.0f");
        float_row(_u8L("Tilt (deg)"), "##curve_tilt", m_tilt, 1.f, -90.f, 90.f, "%.0f");
    }
    // How far the wall reaches: through everything unless limited. Collapsed, the title tells whether a limit is set.
    const bool any_limit = m_lim_front.on || m_lim_back.on || m_lim_start.on || m_lim_end.on;
    ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, 0.f);
    m_limits_open = ImGui::TreeNodeEx(((!m_limits_open && any_limit ? _u8L("Limits (enabled)") : _u8L("Limits")) + "###curve_limits").c_str(),
                                      ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding);
    if (m_limits_open) {
        for (auto [label, lim, id] : {std::tuple(_L("In front (mm)"), &m_lim_front, "##curve_front"), std::tuple(_L("Behind (mm)"), &m_lim_back, "##curve_back"),
                                      std::tuple(_L("Beginning (mm)"), &m_lim_start, "##curve_start"), std::tuple(_L("Ending (mm)"), &m_lim_end, "##curve_end")}) {
            if (imgui.bbl_checkbox(label, lim->on))
                changed();
            if (lim->on) {
                ImGui::SameLine(field_x);
                ImGui::PushItemWidth(field_w);
                if (ImGui::InputFloat(id, &lim->mm, 0.5f, 5.f, "%.1f"))
                    changed();
                ImGui::PopItemWidth();
                lim->mm = std::clamp(lim->mm, 0.f, 1000.f);
            }
        }
        ImGui::TreePop();
    }
    ImGui::PopStyleVar();
    imgui.disabled_end();

    // Bottom bar, as in the Cut tool: the tips and the editing actions on the left, the main action and Cancel
    // (closes the tool) on the right.
    ImGui::Separator();
    GLGizmoUtils::render_tooltip_button(&imgui, m_parent, {{_L("Left mouse button"), _L("Add a point along the line to cut")},
                                                           {_L("Right mouse button"), _L("Remove the last point")}}, x, y);
    ImGui::SameLine();
    if (busy) {
        GLGizmoUtils::begin_right_aligned_buttons({_L("Cancel")});
        if (imgui.button(_L("Cancel"))) {
            m_running->dropped = true;
            m_running.reset();
            set_message(_u8L("Cut cancelled."), false);
        }
    } else {
        if (previewing()) {
            if (imgui.button(_L("Edit cut"))) {
                clear_pending();
                m_preview_dirty = true;
            }
        } else {
            imgui.disabled_begin(m_points.empty());
            if (imgui.button(_L("Reset"), _L("Remove all the points"))) {
                reset_path();
                m_message.clear();
            }
            imgui.disabled_end();
            ImGui::SameLine();
            GLGizmoUtils::push_orca_button_style();
            // TRN Button of the Curve mode of the Cut tool: computes the cut and shows the pieces apart before it is made.
            if (imgui.button(_L_CONTEXT("Preview", "Cut along path"), ImVec2(0, 0), m_points.size() >= 2))
                wxGetApp().CallAfter([this]() { start_cut(); });
            GLGizmoUtils::pop_orca_button_style();
        }
        ImGui::SameLine();
        GLGizmoUtils::begin_right_aligned_buttons({_L("Perform cut"), _L("Cancel")});
        GLGizmoUtils::push_orca_button_style();
        if (imgui.button(_L("Perform cut"), ImVec2(0, 0), previewing()))
            wxGetApp().CallAfter([this]() { if (previewing()) apply_cut(); });
        GLGizmoUtils::pop_orca_button_style();
        ImGui::SameLine();
        if (imgui.button(_L("Cancel")))
            wxGetApp().CallAfter([this]() { m_parent.reset_all_gizmos(); });
    }

    // Notes and warnings below the bottom bar, so the controls stay in place.
    if (!m_message.empty()) {
        ImGui::Separator();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.f);
        if (m_message_is_error)
            ImGuiWrapper::text_colored(ImGuiWrapper::COL_ORANGE_LIGHT, m_message);
        else
            imgui.text(m_message);
        ImGui::PopTextWrapPos();
    }
    if (busy) { // the seconds taken, so the tool is seen working (the cut does not report how far it is)
        // TRN %1%: whole seconds since the cut started
        imgui.text(GUI::format(_u8L("%1% s"), int(std::chrono::duration<float>(std::chrono::steady_clock::now() - m_busy_since).count())));
        m_parent.schedule_extra_frame(500);
    }
    ImGui::PopStyleVar();
    m_cut.GizmoImguiEnd();
    ImGuiWrapper::pop_toolbar_style();
}

} // namespace GUI
} // namespace Slic3r
