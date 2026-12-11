#ifndef slic3r_GLGizmoMmuSegmentation_hpp_
#define slic3r_GLGizmoMmuSegmentation_hpp_

#include "GLGizmoPainterBase.hpp"
#include "libslic3r/PeriodicRecolor.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/I18N.hpp"
#include <cstddef>
#include <cassert>
#include <vector>
#include "slic3r/GUI/Gizmos/GLGizmoBase.hpp"
#include <string>
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Color.hpp"
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <set>
#include <map>
#include <utility>

namespace Slic3r::GUI {

class GLMmSegmentationGizmo3DScene
{
public:
    GLMmSegmentationGizmo3DScene() = delete;

    explicit GLMmSegmentationGizmo3DScene(size_t triangle_indices_buffers_count)
    {
    }

    virtual ~GLMmSegmentationGizmo3DScene() { release_geometry(); }

    [[nodiscard]] inline bool has_VBOs(size_t triangle_indices_idx) const
    {
        assert(triangle_indices_idx < this->triangle_patches.size());
        return this->triangle_indices_VBO_ids[triangle_indices_idx] != 0;
    }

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
        this->vertices.clear();
        // BBS
        this->triangle_indices_VBO_ids.clear();
        this->triangle_indices_sizes.clear();

        for (TrianglePatch& patch : this->triangle_patches)
            patch.triangle_indices.clear();
        this->triangle_patches.clear();
    }

    void render(size_t triangle_indices_idx) const;

    std::vector<float>            vertices;
    //std::vector<std::vector<int>> triangle_indices;

    // BBS
    std::vector<TrianglePatch>    triangle_patches;

    // When the triangle indices are loaded into the graphics card as Vertex Buffer Objects,
    // the above mentioned std::vectors are cleared and the following variables keep their original length.
    std::vector<size_t> triangle_indices_sizes;

    // IDs of the Vertex Array Objects, into which the geometry has been loaded.
    // Zero if the VBOs are not sent to GPU yet.
    unsigned int              vertices_VAO_id{ 0 };
    unsigned int              vertices_VBO_id{0};
    std::vector<unsigned int> triangle_indices_VBO_ids;
};

class GLGizmoMmuSegmentation : public GLGizmoPainterBase
{
public:
    GLGizmoMmuSegmentation(GLCanvas3D& parent, const std::string& icon_filename, unsigned int sprite_id);
    ~GLGizmoMmuSegmentation() override = default;

    void render_painter_gizmo() override;

    void data_changed(bool is_serializing) override;

    // The paint material limit follows EnforcerBlockerType::ExtruderMax: TriangleSelector
    // serialization covers the extended (17..32) range through an escape nibble. Mixed-color
    // filaments occupy ordinary slots, so they draw from the same budget as physical ones.
    static const constexpr size_t EXTRUDERS_LIMIT = static_cast<size_t>(EnforcerBlockerType::ExtruderMax);

    const float get_cursor_radius_min() const override { return CursorRadiusMin; }

    // BBS
    bool on_number_key_down(int number);
    bool on_tool_shortcut(Shortcut shortcut) override;

protected:
    // BBS
    ColorRGBA get_cursor_hover_color() const override;
    void on_set_state() override;

    EnforcerBlockerType get_left_button_state_type() const override { return EnforcerBlockerType(m_selected_extruder_idx + 1); }
    EnforcerBlockerType get_right_button_state_type() const override { return EnforcerBlockerType(-1); }

    void on_render_input_window(float x, float y, float bottom_limit) override;
    std::string on_get_name() const override;
    void render_tooltip_button(float x, float y);
    bool on_is_selectable() const override;
    bool on_is_activable() const override;

    wxString handle_snapshot_action_name(bool shift_down, Button button_down) const override;

    std::string get_gizmo_entering_text() const override { return _u8L("Entering color painting"); }
    std::string get_gizmo_leaving_text() const override { return _u8L("Leaving color painting"); }
    std::string get_action_snapshot_name() const override { return _u8L("Color painting editing"); }

    // BBS
    size_t                            m_selected_extruder_idx = 0;
    std::vector<ColorRGBA>            m_extruders_colors;
    std::vector<int>                  m_volumes_extruder_idxs;

    // Orca: periodic feature recoloring. m_periodic_patterns is the working copy of the patterns
    // stored on the currently selected ModelObject.
    void                              render_periodic_recolor_ui(float window_width, float sliders_left_width, float sliders_width,
                                                                 float drag_left_width, float slider_icon_width,
                                                                 float scale);
    void                              load_periodic_patterns();
    void                              commit_periodic_patterns();
    // Commits an unfinished edit when the panel stops rendering before its widget is released.
    void                              flush_periodic_patterns();
    PeriodicRecolorPatterns            m_periodic_patterns;
    // The object m_periodic_patterns was loaded from, so a selection change reloads rather than
    // writing one object's patterns onto another.
    const ModelObject                *m_periodic_patterns_object = nullptr;
    // Value before the in-progress edit, so undo captures the state the user started from.
    std::vector<double>               m_periodic_patterns_before_edit;
    // Set by a slider or drag edit and cleared when it is committed on release.
    bool                              m_periodic_patterns_dirty = false;

    // Band preview: a translucent tint in the target filament's color over the surface each band covers, plus outlines
    // at the band edges. One fill and one outline model per pattern, so many bands still take two draw calls.
    void                              render_periodic_bands();
    void                              update_periodic_band_models();
    struct PeriodicBandModel { GLModel fill; GLModel outline; int filament = 0; };  // 1-based
    std::vector<PeriodicBandModel>    m_periodic_band_models;
    // Signature of the inputs the band models were built from, so they are not rebuilt on every frame.
    std::string                       m_periodic_bands_key;

    // BBS
    wchar_t                           m_current_tool = 0;
    
    // Filament remap feature
    std::vector<size_t>               m_extruder_remap;      // index → target extruder index
    // Colours each gradient mixed filament actually prints, bottom of the model first, mirrored
    // from Plater so the extruder swatches draw the same fade the editor previews. Plain
    // filament slots keep an empty ramp.
    std::vector<std::vector<wxColour>> m_gradient_ramps;
    // ORCA: Cache used filaments to filter UI
    std::set<size_t>                  m_used_filaments;      // Set of used filament indices (cached)

    static const constexpr float      CursorRadiusMin = 0.1f; // cannot be zero

private:
    bool on_init() override;

    // BBS. remove const.
    void update_model_object() override;
    //BBS: add logic to distinguish the first_time_update and later_update
    void update_from_model_object(bool first_update = false) override;
    void tool_changed(wchar_t old_tool, wchar_t new_tool);

    void on_opening() override;
    void on_shutdown() override;
    PainterGizmoType get_painter_type() const override;

    void init_model_triangle_selectors();

    // ORCA
    bool draw_color_button(int idx, const char* id_str, const ColorRGBA& color, ColorRGBA& map_color, bool active, float scale);
    // Gradient ramp of a filament slot, or nullptr when the slot is a plain single color
    // filament. A non-null result is never empty.
    const std::vector<wxColour>* gradient_of(int idx) const
    {
        return idx >= 0 && idx < (int) m_gradient_ramps.size() && !m_gradient_ramps[idx].empty() ? &m_gradient_ramps[idx] : nullptr;
    }

    // BBS
    void update_triangle_selectors_colors();
    void init_extruders_data();
    
    // Filament remapping methods
    void remap_filament_assignments();
    void render_filament_remap_ui(float window_width, float max_tooltip_width, float scale);
    // ORCA: Helper to update the cache of used filaments
    void update_used_filaments();

    // This map holds all translated description texts, so they can be easily referenced during layout calculations
    // etc. When language changes, GUI is recreated and this class constructed again, so the change takes effect.
    std::map<std::string, wxString> m_desc;

    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_brush;
    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_bucket_fill;
    std::vector<std::pair<wxString, wxString>> m_shortcuts_planar_fill; // ORCA
    std::vector<std::pair<wxString, wxString>> m_shortcuts_connected_fill; // ORCA no Ctrl + mouse wheel line
    // Contains all shortcuts in the format of {shortcut, description}, e.g. {alt + _L("Left mouse button"), _L("Part_selection")}
    std::vector<std::pair<wxString, wxString>> m_shortcuts_gap_fill;
};

} // namespace Slic3r


#endif // slic3r_GLGizmoMmuSegmentation_hpp_
