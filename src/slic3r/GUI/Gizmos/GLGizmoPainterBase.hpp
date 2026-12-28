#ifndef slic3r_GLGizmoPainterBase_hpp_
#define slic3r_GLGizmoPainterBase_hpp_

#include "GLGizmoBase.hpp"

#include "slic3r/GUI/GLModel.hpp"

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Model.hpp"

#include <array>
#include <cassert>
#include <cereal/types/vector.hpp>
#include <cstddef>
#include <glad/gl.h>

#include "libslic3r/Point.hpp"
#include "libslic3r/Color.hpp"
#include <memory>
#include <optional>
#include <vector>
#include <set>
#include <string>
#include <wx/event.h>
#include <wx/string.h>


namespace Slic3r::GUI {

enum class SLAGizmoEventType : unsigned char;
class ClippingPlane;
struct Camera;
class GLGizmoMmuSegmentation;
class Selection;

enum class PainterGizmoType {
    FDM_SUPPORTS,
    SEAM,
    MM_SEGMENTATION,
    FUZZY_SKIN,
    LOCAL_SUBDIVISION,
    TEXTURE_DISPLACEMENT,
    PAINTED_MODIFIER
};

class TriangleSelectorGUI : public TriangleSelector {
public:
    explicit TriangleSelectorGUI(const TriangleMesh& mesh, float edge_limit = 0.6f)
        : TriangleSelector(mesh, edge_limit) {}
    virtual ~TriangleSelectorGUI() = default;

    // Snapmaker port: paint-state colors used when rebuilding selectors after model data changes.
    static ColorRGBA enforcers_color;
    static ColorRGBA blockers_color;

    virtual void render(ImGuiWrapper* imgui, const Transform3d& matrix);
    // The seed-fill contour alone, as render() last built it - for a gizmo that draws over the selector
    // and has to put the contour back on top.
    void         render_paint_contour(const Transform3d& matrix);
    //void         render(const Transform3d& matrix) { this->render(nullptr, matrix); }
    void         set_wireframe_needed(bool need_wireframe) { m_need_wireframe = need_wireframe; }
    bool         get_wireframe_needed() { return m_need_wireframe; }

    // BBS
    void request_update_render_data(bool paint_changed = false)
    {
        m_update_render_data = true;
        m_paint_changed |= paint_changed;
    }

    // BBS

#ifdef PRUSASLICER_TRIANGLE_SELECTOR_DEBUG
    void render_debug(ImGuiWrapper* imgui);
    bool m_show_triangles{false};
    bool m_show_invalid{false};
#endif

protected:
    bool m_update_render_data = false;
    // BBS
    bool m_paint_changed = true;

    static ColorRGBA get_seed_fill_color(const ColorRGBA &base_color);

private:
    void update_render_data();

    GLModel                m_iva_enforcers;
    GLModel                m_iva_blockers;
    std::array<GLModel, 3> m_iva_seed_fills;
#ifdef PRUSASLICER_TRIANGLE_SELECTOR_DEBUG
    std::array<GLModel, 3> m_varrays;
#endif // PRUSASLICER_TRIANGLE_SELECTOR_DEBUG

protected:
    GLModel                      m_paint_contour;

    void update_paint_contour();

    bool                                m_need_wireframe {false};
};

// BBS
struct TrianglePatch {
    std::vector<float>  patch_vertices;
    std::vector<int> triangle_indices;
    std::vector<int> facet_indices;
    EnforcerBlockerType type = EnforcerBlockerType::NONE;
    std::set<EnforcerBlockerType> neighbor_types;
    // if area is larger than GapAreaMax, stop accumulate left triangle areas to improve performance
    float area = 0.f;

    bool is_fragment() const;
};

class TriangleSelectorPatch : public TriangleSelectorGUI {
public:
    explicit TriangleSelectorPatch(const TriangleMesh& mesh, const std::vector<ColorRGBA> ebt_colors, float edge_limit = 0.6f)
        : TriangleSelectorGUI(mesh, edge_limit), m_ebt_colors(ebt_colors) {}
    // ORCA: a selector drawn with the brush colors of the color set
    explicit TriangleSelectorPatch(const TriangleMesh& mesh, float edge_limit = 0.6f)
        : TriangleSelectorGUI(mesh, edge_limit) {}
    virtual ~TriangleSelectorPatch() = default;

    // Render current selection. Transformation matrices are supposed
    // to be already set.
    void render(ImGuiWrapper* imgui, const Transform3d& matrix) override;
    // TriangleSelector.m_triangles => m_gizmo_scene.triangle_patches
    void update_triangles_per_type();
    // m_gizmo_scene.triangle_patches => TriangleSelector.m_triangles
    void update_selector_triangles();
    void update_triangles_per_patch();

    void set_ebt_colors(const std::vector<ColorRGBA> ebt_colors) { m_ebt_colors = ebt_colors; }
    ColorRGBA state_color(size_t idx) const;
    void set_filter_state(bool is_filter_state);

    constexpr static float GapAreaMin = 0.f;
    constexpr static float GapAreaMax = 5.f;
    constexpr static float GapAreaStep = 0.2f;

    // BBS: fix me
    static float gap_area;

protected:
    // Release the geometry data, release OpenGL VBOs.
    void release_geometry();
    // Finalize the initialization of the geometry, upload the geometry to OpenGL VBO objects
    // and possibly releasing it if it has been loaded into the VBOs.
    void finalize_vertices();
    // Finalize the initialization of the indices, upload the indices to OpenGL VBO objects
    // and possibly releasing it if it has been loaded into the VBOs.
    void finalize_triangle_indices();

    void clear()
    {
        // BBS
        this->m_vertices_VBO_ids.clear();
        this->m_triangle_indices_VBO_ids.clear();
        this->m_triangle_indices_sizes.clear();

        for (TrianglePatch& patch : this->m_triangle_patches)
        {
            patch.patch_vertices.clear();
            patch.triangle_indices.clear();
        }
        this->m_triangle_patches.clear();
    }

    [[nodiscard]] inline bool has_VBOs(size_t triangle_indices_idx) const
    {
        assert(triangle_indices_idx < this->m_triangle_patches.size());
        return this->m_triangle_indices_VBO_ids[triangle_indices_idx] != 0;
    }

    //std::vector<float>          m_patch_vertices;
    std::vector<TrianglePatch>  m_triangle_patches;

    // When the triangle indices are loaded into the graphics card as Vertex Buffer Objects,
    // the above mentioned std::vectors are cleared and the following variables keep their original length.
    std::vector<size_t>         m_triangle_indices_sizes;

    // IDs of the Vertex Array Objects, into which the geometry has been loaded.
    // Zero if the VBOs are not sent to GPU yet.
    unsigned int                m_vertices_VAO_id{ 0 };
    //unsigned int                m_vertices_VBO_id{ 0 };
    std::vector<unsigned int>   m_vertices_VBO_ids;
    std::vector<unsigned int>   m_triangle_indices_VBO_ids;

    std::vector<ColorRGBA> m_ebt_colors;

    bool                        m_filter_state = false;

private:
    void update_render_data();
    void render(int buffer_idx, bool show_wireframe=false);
};


// Following class is a base class for a gizmo with ability to paint on mesh
// using circular blush (such as FDM supports gizmo and seam painting gizmo).
// The purpose is not to duplicate code related to mesh painting.
class GLGizmoPainterBase : public GLGizmoBase
{
private:
    ObjectID m_old_mo_id;
    size_t m_old_volumes_size = 0;
    void on_render() override {}

public:
    GLGizmoPainterBase(GLCanvas3D& parent, const std::string& icon_filename, unsigned int sprite_id);
    ~GLGizmoPainterBase() override;
    void data_changed(bool is_serializing) override;
    virtual bool gizmo_event(SLAGizmoEventType action, const Vec2d& mouse_position, bool shift_down, bool alt_down, bool control_down);
    // Switches the painting tool a Painting-context shortcut names; false when this gizmo has no such tool.
    virtual bool on_tool_shortcut(Shortcut shortcut) { return false; }

    // Following function renders the triangles and cursor. Having this separated
    // from usual on_render method allows to render them before transparent
    // objects, so they can be seen inside them. The usual on_render is called
    // after all volumes (including transparent ones) are rendered.
    virtual void render_painter_gizmo() = 0;

    virtual const float get_cursor_radius_min() const { return CursorRadiusMin; }
    virtual const float get_cursor_radius_max() const { return CursorRadiusMax; }
    virtual const float get_cursor_radius_step() const { return CursorRadiusStep; }

    // BBS: just for CursorType::HeightRange
    virtual const float get_cursor_height_min() const { return CursorHeightMin; }
    virtual const float get_cursor_height_max() const { return CursorHeightMax; }
    virtual const float get_cursor_height_step() const { return CursorHeightStep; }

    /// <summary>
    /// Implement when want to process mouse events in gizmo
    /// Click, Right click, move, drag, ...
    /// </summary>
    /// <param name="mouse_event">Keep information about mouse click</param>
    /// <returns>Return True when use the information and don't want to
    /// propagate it otherwise False.</returns>
    bool on_mouse(const wxMouseEvent &mouse_event) override;

protected:
    // Draws every model part's selector, except `skip`'s when given.
    virtual void render_triangles(const Selection& selection, const ModelVolume* skip = nullptr) const;
    // The same, skipping every part in `skip`. A gizmo can have a preview standing in for more than one
    // model part at a time - the texture-displacement gizmo previews every painted part of a multibody
    // object - and drawing those parts' selectors over it would bury the preview under a flat surface.
    void render_triangles(const Selection& selection, const std::vector<const ModelVolume*>& skip) const;
    // Whether the triangle selector of this model part is drawn by render_triangles. A derived gizmo
    // that replaces some volumes' draw with its own preview mesh overrides this to skip exactly those
    // volumes; conditions must mirror the replacement draw or volumes vanish / get drawn twice.
    virtual bool render_selector_for_volume(const ModelVolume* mv) const { return true; }
    // Whether this model part takes part in the paint session. The hit test skips parts for which
    // this returns false so a stroke can never land on hidden geometry.
    virtual bool volume_is_paint_target(const ModelVolume* mv) const { return true; }
    // Clears pointer previews and deferred cleanup state across all triangle selectors. Derived
    // gizmos intercepting button-up call this before taking their own snapshot path.
    void DiscardPaintingPreviewsAndFlush();
    // Snapmaker port: end the active painting stroke without taking a snapshot; derived gizmos call
    // this before replacing model data so stale stroke state is not written back.
    void ResetPaintingStroke();
    // Snapmaker port: finalize an in-progress stroke as a snapshot when one is committed, otherwise
    // fall back to ResetPaintingStroke. Called on tool switches and gesture cancellations.
    void FinishPaintingInteraction();
    void FinalizePaintingStroke(const wxString& actionName);
    // Snapmaker port: detach GL resources held by patch selectors before the selector list is cleared.
    // Simplified stub: main lacks TriangleSelectorPatch::DetachGlResources and the OpenGL manager's
    // buffer-delete queue, so resource reclamation is deferred until those land upstream.
    void DetachTriangleSelectorGlResources();
    void render_cursor();
    void render_cursor_circle();
    void render_cursor_sphere(const Transform3d& trafo) const;
    // BBS
    void render_cursor_height_range(const Transform3d& trafo) const;
    void render_cursor_rectangle();
    void render_cursor_polygon();
    //BBS: add logic to distinguish the first_time_update and later_update
    virtual void update_model_object() = 0;
    virtual void update_from_model_object(bool first_update) = 0;

    virtual ColorRGBA get_cursor_sphere_left_button_color() const;
    virtual ColorRGBA get_cursor_sphere_right_button_color() const;
    // ORCA: color painting paints with the filament colors, the other gizmos with the two brush colors
    bool paints_with_brush_colors() const { return get_painter_type() != PainterGizmoType::MM_SEGMENTATION; }
    // BBS
    virtual ColorRGBA get_cursor_hover_color() const { return { 0.f, 0.f, 0.f, 0.25f }; }

    virtual EnforcerBlockerType get_left_button_state_type() const { return EnforcerBlockerType::ENFORCER; }
    virtual EnforcerBlockerType get_right_button_state_type() const { return EnforcerBlockerType::BLOCKER; }
    // A hit on a model part that may not be painted counts as a miss, so that the part still occludes.
    virtual bool is_mesh_paintable(int mesh_id) const { return true; }

    float m_cursor_radius = 1.f;
    // BBS
    float m_cursor_height = 0.2f;
    static constexpr float CursorRadiusMin  = 0.4f; // cannot be zero
    static constexpr float CursorRadiusMax  = 8.f;
    static constexpr float CursorRadiusStep = 0.2f;
    float                  m_precision_factor = 1.f;
    static constexpr float PrecisionFactorMin = 1.f;
    static constexpr float PrecisionFactorMax = 8.f;
    static constexpr float CursorHeightMin = 0.1f; // cannot be zero
    static constexpr float CursorHeightMax = 8.f;
    static constexpr float CursorHeightStep = 0.2f;

    // For each model-part volume, store status and division of the triangles.
    std::vector<std::unique_ptr<TriangleSelectorGUI>> m_triangle_selectors;

    TriangleSelector::CursorType m_cursor_type = TriangleSelector::SPHERE;

    enum class ToolType {
        BRUSH,
        BUCKET_FILL,
        SMART_FILL,
        // BBS
        GAP_FILL,
        RECTANGLE,
        POLYGON,
    };

    struct ProjectedMousePosition
    {
        Vec3f  mesh_hit;
        int    mesh_idx;
        size_t facet_idx;
    };

    // BBS: projected result of mouse height range for a mesh
    struct ProjectedHeightRange
    {
        float   z_world;
        int     mesh_idx;
        size_t  first_facet_idx;
    };

    bool     m_triangle_splitting_enabled = true;
    ToolType m_tool_type                  = ToolType::BRUSH;
    float    m_smart_fill_angle           = 30.f;

    // ORCA: how the fill tools pick faces. Keep the order of the switch segments.
    enum class FillMode {
        Connected, // all connected faces (bucket fill only)
        Smart,     // connected faces within m_smart_fill_angle
        Planar,    // all faces on the plane under the cursor
    };
    FillMode m_fill_mode                  = FillMode::Smart;
    float    m_planar_fill_offset         = 0.f;   // ORCA mm, max distance from the plane
    bool     m_planar_fill_connected      = false; // ORCA only faces connected to the clicked one, see TriangleSelector::coplanar_select_triangles()

    bool     m_paint_on_overhangs_only          = false;
    float    m_highlight_by_angle_threshold_deg = 0.f;
    float    get_highlight_angle_limit_deg() const;

    // Returns the up direction accounting for build plate tilt (default: UnitZ)
    Vec3f get_tilt_up_direction() const;

    GLModel m_circle;
    Vec2d m_old_center{ Vec2d::Zero() };
    float m_old_cursor_radius{ 0.0f };
    GLModel                m_rect_overlay;
    Vec2d                  m_old_rect_start_corner = Vec2d::Zero();
    Vec2d                  m_old_rect_end_corner   = Vec2d::Zero();
    GLModel                m_polygon_overlay;
    static constexpr float SmartFillAngleMin  = 0.0f;
    static constexpr float SmartFillAngleMax  = 90.f;
    static constexpr float SmartFillAngleStep = 1.f;
    static constexpr float PlanarFillOffsetMin = 0.f;  // ORCA
    static constexpr float PlanarFillOffsetMax = 10.f; // ORCA
    static constexpr float PlanarFillOffsetStep = .1f; // ORCA Ctrl + mouse wheel

    // Orca: paint behavior enchancement
    bool m_vertical_only = false;
    bool m_horizontal_only = false;
    // Draws the switch that sets the two flags above. An option that is not shown is also switched off.
    void render_ortho_switch(float scale, bool show_vertical = true, bool show_horizontal = true);
    void render_fill_mode_switch(float scale, bool show_connected = false); // ORCA
    void render_planar_fill_options(const wxString& label, float sliders_left_width, float drag_left_width, float sliders_width, float slider_icon_width); // ORCA

    // It stores the value of the previous mesh_id to which the seed fill was applied.
    // It is used to detect when the mouse has moved from one volume to another one.
    int      m_seed_fill_last_mesh_id     = -1;

    enum class Button {
        None,
        Left,
        Right
    };

    struct ClippingPlaneDataWrapper
    {
        std::array<float, 4> clp_dataf;
        std::array<float, 2> z_range;
    };

    ClippingPlaneDataWrapper get_clipping_plane_data() const;

    TriangleSelector::ClippingPlane get_clipping_plane_in_volume_coordinates(const Transform3d &trafo) const;

    // True while a paint or erase stroke is under way.
    bool is_painting() const { return m_button_down != Button::None; }

private:
    std::vector<std::vector<ProjectedMousePosition>> get_projected_mouse_positions(const Vec2d &mouse_position, double resolution, const std::vector<Transform3d> &trafo_matrices) const;

    std::vector<ProjectedHeightRange> get_projected_height_range(const Vec2d& mouse_position, double resolution, const std::vector<const ModelVolume*>& part_volumes, const std::vector<Transform3d>& trafo_matrices) const;

    void apply_rectangle_mask(EnforcerBlockerType new_state);
    void apply_polygon_mask(EnforcerBlockerType new_state);

    bool is_mesh_point_clipped(const Vec3d& point, const Transform3d& trafo) const;
    // World transforms of the model parts, in mo->volumes order.
    std::vector<Transform3d> mesh_trafo_matrices() const;
    void update_raycast_cache(const Vec2d& mouse_position,
                              const Camera& camera,
                              const std::vector<Transform3d>& trafo_matrices) const;

    static std::shared_ptr<GLModel> s_sphere;

    bool m_internal_stack_active = false;
    bool m_schedule_update = false;

protected:
    // Stroke state, reset when the mouse button is released. Protected so derived gizmos can end
    // strokes the same way as the base class (Snapmaker LocalSubdivision intercepts button-up).
    Vec2d m_last_mouse_click = Vec2d::Zero();
    Button m_button_down = Button::None;
    // Whether the current stroke changed any selector state; the stroke ends in a snapshot only when it did.
    bool m_strokeHasCommittedState = false;
    // Hit Z of the previous height-range event in the current stroke; empty when the sweep restarts.
    std::optional<float> _heightRangeLastBottomZ;
    // Reentrancy guard, set while stroke-finalizing cleanup runs.
    bool m_finishingPaintingInteraction = false;
    // Snapmaker port: rectangle and polygon mask tool drag state.
    Vec2d m_rect_start_corner = Vec2d::Zero();
    Vec2d m_rect_end_corner   = Vec2d::Zero();
    bool  m_rect_dragging     = false;

    std::vector<Vec2d>     m_polygon_points;
    int                    m_polygon_dragged_vertex = -1;
    static constexpr float PolygonCloseRadiusPx     = 8.f;

private:
    EState m_old_state = Off; // to be able to see that the gizmo has just been closed (see on_set_state)

    // Following cache holds result of a raycast query. The queries are asked
    // during rendering the sphere cursor and painting, this saves repeated
    // raycasts when the mouse position is the same as before.
    struct RaycastResult {
        Vec2d mouse_position;
        int mesh_id;
        Vec3f hit;
        size_t facet;
    };
    mutable RaycastResult m_rr = {Vec2d::Zero(), -1, Vec3f::Zero(), 0};

    // BBS
    struct CutContours
    {
        TriangleMesh mesh;
        GLModel contours;
        double cut_z{ 0.0 };
        Vec3d position{ Vec3d::Zero() };
        Vec3d shift{ Vec3d::Zero() };
        ObjectID object_id;
        int instance_idx{ -1 };
    };
    mutable std::vector<CutContours> m_cut_contours;
    mutable int                      m_volumes_index = 0;
    mutable float       m_cursor_z{0};
    mutable double      m_height_start_z_in_imgui{0};
    mutable bool        m_is_set_height_start_z_by_imgui{false};
    mutable Vec2i32       m_height_start_pos{0, 0};
    mutable bool        m_is_cursor_in_imgui{false};
    BoundingBoxf3 bounding_box() const;
    void update_contours(int i, const TriangleMesh& vol_mesh, float cursor_z, float max_z, float min_z) const;

protected:
    void on_set_state() override;
    virtual void on_opening() = 0;
    virtual void on_shutdown() = 0;
    virtual PainterGizmoType get_painter_type() const = 0;

    bool on_is_activable() const override;
    bool render_follows_cursor() const override;
    bool on_is_selectable() const override;
    void on_load(cereal::BinaryInputArchive& ar) override;
    void on_save(cereal::BinaryOutputArchive& ar) const override {}
    CommonGizmosDataID on_get_requirements() const override;
    bool wants_enter_leave_snapshots() const override { return true; }

    virtual wxString handle_snapshot_action_name(bool shift_down, Button button_down) const = 0;

    friend class ::Slic3r::GUI::GLGizmoMmuSegmentation;
};


} // namespace Slic3r::GUI

#endif // slic3r_GLGizmoPainterBase_hpp_
