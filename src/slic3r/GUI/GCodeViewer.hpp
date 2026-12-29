#ifndef slic3r_GCodeViewer_hpp_
#define slic3r_GCodeViewer_hpp_

#include "3DScene.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "IMSlider.hpp"
#include "GLModel.hpp"
#include "I18N.hpp"

#include <algorithm>
#include <boost/iostreams/device/mapped_file.hpp>

#include "LibVGCode/LibVGCodeWrapper.hpp"
// needed for tech VGCODE_ENABLE_COG_AND_TOOL_MARKERS
#include "libslic3r/Technologies.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/BoundingBox.hpp"
#include <cstddef>
#include "libslic3r/Config.hpp"
#include "libslic3r/IMEXZones.hpp"
#include "libvgcode/include/GCodeInputData.hpp"
#include <iterator>
#include <optional>
#include "libvgcode/include/PathVertex.hpp"
#include <libvgcode/include/Types.hpp>
#include "libvgcode/include/Viewer.hpp"

#include <array>
#include <cassert>
#include <optional>
#include <cstdint>
#include <float.h>
#include <memory>
#include <set>
#include "slic3r/GUI/MeshUtils.hpp"
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Slic3r {

class Print;
class TriangleMesh;
class PresetBundle;

namespace GUI {

enum class UIColorSet : unsigned char; // GUI_Colors.hpp

class PartPlateList;
class OpenGLManager;
class ImGuiWrapper;

static const float GCODE_VIEWER_SLIDER_SCALE = 0.6f;
static const float SLIDER_DEFAULT_RIGHT_MARGIN  = 10.0f;
static const float SLIDER_DEFAULT_BOTTOM_MARGIN = 10.0f;
// ORCA: match right margin to the vertical slider window width to prevent overlap.
static inline const float SLIDER_RIGHT_MARGIN = IMSlider::vertical_slider_window_width();
static const float SLIDER_BOTTOM_MARGIN = 64.0f;

class GCodeViewer
{
public:
    enum class EViewType : unsigned char;
    struct SequentialView
    {
#if ENABLE_ACTUAL_SPEED_DEBUG
        struct ActualSpeedImguiWidget
        {
            std::pair<float, float> y_range = { 0.0f, 0.0f };
            std::vector<std::pair<float, ColorRGBA>> levels;
            struct Item
            {
              float pos{ 0.0f };
              float speed{ 0.0f };
              bool internal{ false };
            };
            std::vector<Item> data;
            int plot(const char* label, const std::array<float, 2>& frame_size = { 0.0f, 0.0f });
        };
#endif // ENABLE_ACTUAL_SPEED_DEBUG

        class Marker
        {
            GLModel m_model;
            Vec3f m_world_position;
            // for seams, the position of the marker is on the last endpoint of the toolpath containing it
            // the offset is used to show the correct value of tool position in the "ToolPosition" window
            // see implementation of render() method
            Vec3f m_world_offset;
            float m_z_offset{ 0.0f };
            // z offset of the model
            float m_model_z_offset{ 0.5f };
            Vec3d m_nozzle_axis{ Vec3d::UnitZ() }; // ORCA nozzle direction, tilted for belt printers
            bool m_visible{ true };
            bool m_is_dark = false;
            // the G-code was exported with high_precision_gcode, so positions are shown with one more decimal
            bool m_high_precision_gcode{ false };
            float m_scale_factor{ 1.0f };
#if ENABLE_ACTUAL_SPEED_DEBUG
            ActualSpeedImguiWidget m_actual_speed_imgui_widget;
#endif // ENABLE_ACTUAL_SPEED_DEBUG

        public:
            float m_scale = 1.0f;

            void init(std::string filename);

            const BoundingBoxf3& get_bounding_box() const { return m_model.get_bounding_box(); }

            void set_world_position(const Vec3f& position) { m_world_position = position; }
            void set_world_offset(const Vec3f& offset) { m_world_offset = offset; }
            void set_z_offset(float z_offset) { m_z_offset = z_offset; }
            void set_nozzle_axis(const Vec3d& axis) { m_nozzle_axis = axis.normalized(); } // ORCA
            const Vec3d& get_nozzle_axis() const { return m_nozzle_axis; }
            void set_high_precision_gcode(bool high_precision) { m_high_precision_gcode = high_precision; }

#if ENABLE_ACTUAL_SPEED_DEBUG
            void set_actual_speed_y_range(const std::pair<float, float>& y_range) {
                m_actual_speed_imgui_widget.y_range = y_range;
            }
            void set_actual_speed_levels(const std::vector<std::pair<float, ColorRGBA>>& levels) {
                m_actual_speed_imgui_widget.levels = levels;
            }
            void set_actual_speed_data(const std::vector<ActualSpeedImguiWidget::Item>& data) {
                m_actual_speed_imgui_widget.data = data;
            }
#endif // ENABLE_ACTUAL_SPEED_DEBUG

            bool is_visible() const { return m_visible; }
            void set_visible(bool visible) { m_visible = visible; }
            // What a marker looks like when no IDEX/IQEX carriage colour applies to it.
            static ColorRGBA default_color() { return { 1.0f, 1.0f, 1.0f, 0.5f }; }
            void set_color(const ColorRGBA& color) { m_model.set_color(color); }

            void render(int canvas_width, int canvas_height, const libvgcode::EViewType& view_type);
            // Orca: Hide overhang properties when the loaded file has no metadata, rather than reporting false zeros.
            void render_position_window(const libvgcode::Viewer* viewer, int canvas_width, int canvas_height, const libvgcode::EViewType& view_type, bool has_overhang_metadata);
            void on_change_color_mode(bool is_dark) { m_is_dark = is_dark; }
        };

        class GCodeWindow
        {
            friend class GCodeViewer;
            friend struct GCodeTextViewTestAccess;

            // Source lines are one-based. Browsing is independent of the preview's current line.
            class GCodeTextView
            {
            public:
                void update(uint64_t line_count, uint64_t visible_count, uint64_t current_line);
                void scroll_to(uint64_t first_line);
                void scroll(int lines);

                void resume_following() { m_following = true; }
                void reset() { *this = GCodeTextView(); }
                bool following() const { return m_following; }
                uint64_t first_line() const { return m_first_line; }
                uint64_t last_line() const { return m_visible_count == 0 ? 0 : m_first_line + m_visible_count - 1; }
                uint64_t visible_count() const { return m_visible_count; }

            private:
                uint64_t max_first_line() const { return m_visible_count == 0 ? 1 : m_line_count - m_visible_count + 1; }

                uint64_t m_line_count{0};
                uint64_t m_visible_count{0};
                uint64_t m_first_line{1};
                bool m_following{true};
            };

            struct Line
            {
                std::string command;
                std::string parameters;
                std::string comment;
            };
            bool m_is_dark = false;
            GCodeTextView m_viewport;
            uint64_t m_cached_first_line{0};
            uint64_t m_selected_line_id{0};
            uint64_t m_load_revision{0};
            std::optional<uint64_t> m_requested_line;
            uint64_t m_click_first_line_with_top_pin{0};
            std::string m_filename;
            boost::iostreams::mapped_file_source m_file;
            // map for accessing data in file by line number
            std::vector<size_t> m_lines_ends;
            // current visible lines
            std::vector<Line> m_lines;

            void on_navigation_succeeded(uint64_t current_line);

        public:
            float m_scale = 1.0f;
            GCodeWindow() = default;
            ~GCodeWindow() { stop_mapping_file(); }
            void load_gcode(const std::string& filename, const std::vector<size_t> &lines_ends);
            void reset_view() {
                m_viewport.reset();
                m_cached_first_line = 0;
                m_selected_line_id = 0;
                m_requested_line.reset();
                m_click_first_line_with_top_pin = 0;
                ++m_load_revision;
            }
            void reset() {
                reset_view();
                stop_mapping_file();
                m_lines_ends.clear();
                m_lines_ends.shrink_to_fit();
                m_lines.clear();
                m_lines.shrink_to_fit();
                m_filename.clear();
                m_filename.shrink_to_fit();
            }

            void render(ImGuiWrapper& imgui, float top, float bottom, float right, uint64_t curr_line_id);
            void resume_following() { m_viewport.resume_following(); }
            std::optional<uint64_t> take_requested_line() { return std::exchange(m_requested_line, std::nullopt); }
            void on_change_color_mode(bool is_dark) { m_is_dark = is_dark; }

            void stop_mapping_file();
        };

        Marker marker;
        std::vector<Marker> m_imex_secondary_markers; // one per active secondary carriage in IDEX/IQEX mode
        GCodeWindow gcode_window;
        float m_scale = 1.0;
        bool m_show_marker = false;
        // The tool marker at the current move, drawn in 3D.
        void render_marker(const bool has_render_path, int canvas_width, int canvas_height, const libvgcode::EViewType& view_type);
        // The marker's position window and the G-code window, both ImGui.
        void render_overlay(const bool has_render_path, float legend_height, const libvgcode::Viewer* viewer, uint32_t gcode_id, int canvas_width, int canvas_height, int right_margin, const libvgcode::EViewType& view_type, bool has_overhang_metadata);
    };
    struct ExtruderFilament
    {
        std::string   type;
        std::string   hex_color;
        unsigned char filament_id;
        bool is_support_filament;
    };
    // helper to render shells
    struct Shells
    {
        GLVolumeCollection volumes;
        bool               visible{false};
        // BBS: always load shell when preview
        int  print_id{-1};
        int  print_modify_count{-1};
        bool previewing{false};
        // the prime tower was loaded with the objects, for the solid model
        bool with_wipe_tower{false};
        // per object volume, by index: the world normal z past which the solid model's faces count
        // as flat; the prime tower's, added after the objects, are past the end
        std::vector<float> flat_face_normal_z;
    };
    //BBS
    ConflictResultOpt m_conflict_result;
    GCodeCheckResult  m_gcode_check_result;
    FilamentPrintableResult filament_printable_reuslt;
    Shells            m_shells;

private:
    std::vector<int> m_plater_extruder;
    bool m_gl_data_initialized{ false };
    unsigned int m_last_result_id{ 0 };
    bool m_gcode_ids_sorted{true};
    // Belt printers: the view the loaded result was converted for (see load_as_gcode).
    bool m_last_belt_show_designed{ true };
    // The print Z of each viewer layer, in the viewer's layer numbering. Empty when the G-code does not tell it.
    std::vector<double> m_layer_print_zs;
    // From the shown toolpaths to the coordinates of the slicer, from the plate's origin.
    Transform3d m_view_to_plate{ Transform3d::Identity() };
    //BBS: save m_gcode_result as well
    const GCodeProcessorResult* m_gcode_result{ nullptr };
    bool m_has_overhang_metadata{ false };
    std::array<unsigned int, static_cast<size_t>(EMoveType::Count)> m_move_type_counts{};
    std::array<std::array<float, static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Count)>, static_cast<size_t>(EMoveType::Count)> m_move_type_times{};
    std::array<float, static_cast<size_t>(EMoveType::Count)> m_move_type_distances{};
    //BBS: add only gcode mode
    bool m_only_gcode_in_preview {false};

    //BBS: extruder dispensing filament
    std::vector<ExtruderFilament> m_left_extruder_filament;
    std::vector<ExtruderFilament> m_right_extruder_filament;
    size_t m_nozzle_nums;

    // bounding box of toolpaths
    BoundingBoxf3 m_paths_bounding_box;
    // bounding box of toolpaths + marker tools
    BoundingBoxf3 m_max_bounding_box;
    //BBS: add shell bounding box
    BoundingBoxf3 m_shell_bounding_box;
    float m_max_print_height{ 0.0f };
    bool  m_machine_frame_transform_active{ false };
    float m_z_offset{ 0.0f };

    ConfigOptionMode m_user_mode;
    bool m_fold = {false};
    std::string m_marker_filename;      // cached for lazy secondary marker init

    // IDEX/IQEX: everything render_scene() needs to place the secondary carriage markers and the
    // toolhead footprint boxes, resolved from the printer preset, the active mode and the
    // plate bed. Resolving it walks the mode string through compute_imex_zone_layout()
    // (several string parses plus a zone-grid rebuild), and none of its inputs change
    // between frames, so it is resolved once per input change -- see ImexMarkerKey -- and
    // replayed on every other frame.
    struct ImexMarkerPlan
    {
        // One entry per secondary carriage that owns a zone, in marker order. Each axis
        // either TRACKS the primary (pos + term) or MIRRORS it about the boundary the two
        // zones share (term - pos); which of the two, and the term itself, depend only on
        // the zone geometry, so both are resolved up front.
        struct Carriage
        {
            int   phys_head    = -1;   // physical head this carriage is, for its filament colour
            bool  mirror_x     = false;
            bool  mirror_y     = false;
            float x_term       = 0.0f;
            float y_term       = 0.0f;
            float box_offset_x = 0.0f;
            float box_offset_y = 0.0f;
        };
        std::vector<Carriage> carriages;        // empty => no secondary carriages to draw
        int   pri_head = -1;                    // the primary's physical head, same purpose
        float pri_box_offset_x = 0.0f;
        float pri_box_offset_y = 0.0f;
        float box_wx = 0.0f;                    // imex_nozzle_clearance_x / _y
        float box_wy = 0.0f;
    };

    // Invalidation key for the plan above: every input the plan is derived from, and
    // nothing that changes between frames. A stale plan would put the preview markers
    // somewhere the plate's own zones and ghosts do not agree with, which is exactly the
    // drift the shared layout call exists to prevent -- so the layout half is the plate's own
    // key. The preview adds the plate index and bed extents, which a plate gets for free: zone
    // centers scale with the bed, and one preview serves every plate, while each plate rebuilds
    // its zones in set_shape(). The layout key also holds imex_carriage_margin, which only sizes
    // the plate's advisory bands, so a margin change re-resolves the plan needlessly.
    struct ImexMarkerKey
    {
        std::optional<ImexLayoutKey> layout;
        struct Plate
        {
            int    plate_index = -1;
            double bed_min_x = 0.0, bed_min_y = 0.0, bed_max_x = 0.0, bed_max_y = 0.0;

            auto tied() const { return std::tie(plate_index, bed_min_x, bed_min_y, bed_max_x, bed_max_y); }
            bool operator==(const Plate& rhs) const { return tied() == rhs.tied(); }
        };
        Plate plate;
    };
    ImexMarkerKey  m_imex_marker_key;
    ImexMarkerPlan m_imex_marker_plan;
    static ImexMarkerPlan resolve_imex_marker_plan(const DynamicPrintConfig& printer_cfg,
                                                   const std::string&        mode,
                                                   const BoundingBoxf&       bed_extents);

    GLModel     m_imex_toolhead_box;    // shared box mesh for all carriage footprint overlays
    float       m_imex_box_mesh_wx{ 0.0f };  // clearance dimensions m_imex_toolhead_box was built for
    float       m_imex_box_mesh_wy{ 0.0f };

    size_t m_extruders_count;
    std::vector<float> m_filament_diameters;
    std::vector<float> m_filament_densities;
    SequentialView m_sequential_view;
    IMSlider* m_moves_slider;
    IMSlider* m_layers_slider;
#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    // whether or not to render the cog model with fixed screen size
    bool m_cog_marker_fixed_screen_size{ true };
    float m_cog_marker_size{ 1.0f };
    bool m_tool_marker_fixed_screen_size{ false };
    float m_tool_marker_size{ 1.0f };
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

    /*BBS GUI refactor, store displayed items in color scheme combobox */
    std::vector<libvgcode::EViewType> view_type_items;
    std::vector<std::string> view_type_items_str;
    int       m_view_type_sel = 0;
    // ORCA: which default view type was last applied, see apply_default_view_type(). Empty until the first one is applied.
    std::string m_applied_default_view_type_key;
    std::vector<EMoveType> options_items;

    bool m_legend_visible{ true };
    bool m_legend_enabled{ true };
    // what the preview draws while the user drags, as the preference has it
    libvgcode::EReducedDetailMode m_reduced_detail_mode{ libvgcode::EReducedDetailMode::Off };
    // whether the shell mode has infill to hide in the loaded print
    bool m_reduced_detail_hides_infill{ false };
    void read_reduced_detail_preferences();
    static libvgcode::EReducedDetailMode reduced_detail_mode_from_string(const std::string& mode);
    // in the solid model mode, the sliced objects are drawn as solid shapes instead of toolpaths
    bool solid_model_enabled() const { return m_reduced_detail_mode == libvgcode::EReducedDetailMode::EndLayersOnly; }
    // whether no layer is lower than the one before, as the solid model's cut needs
    bool m_layers_z_rising{ true };
    // the heights the solid model is cut at, unset where the toolpaths cover the whole range
    std::optional<std::array<float, 2>> solid_model_z_range() const;
    void render_solid_model(int canvas_width, int canvas_height);
    void render_solid_model_casters(const Transform3d& light_view_matrix, const Transform3d& light_projection_matrix);
    // A cut face of the solid model: a quad in the cut plane, drawn where a body cut at it alone is
    // open; see render_solid_model()
    struct SolidModelCap
    {
        GLModel quad;
        // the body as the count sees it: cut at this cap alone
        std::array<float, 2> count_z_range{ -FLT_MAX, FLT_MAX };
        std::array<float, 4> count_plane{ 0.0f, 0.0f, 0.0f, 1.0f };
        // the quad, cut by the other caps
        std::array<float, 2> quad_z_range{ -FLT_MAX, FLT_MAX };
        std::array<float, 4> quad_plane{ 0.0f, 0.0f, 0.0f, 1.0f };
        // which of the sampled cap colours it takes
        std::optional<size_t> color_index;
    };
    // the bottom cap, then the top one, then the section view's, as the colours are indexed; a cap
    // the solid is not cut at is left without a quad
    void init_solid_model_caps(const std::array<float, 2>& z_range, std::array<SolidModelCap, 3>& caps) const;
    void release_caster_depth();
    // ORCA: realistic view. The shadow map and light the canvas last passed on, which the solid
    // model samples through its own shader as the toolpaths do through theirs.
    struct ShadowMap
    {
        int         texture_unit{ 0 };
        Transform3d light_view_projection{ Transform3d::Identity() };
        float       intensity{ 0.0f };
        float       texel_size{ 0.0f };
    };
    ShadowMap m_shadow_map;
    Vec3d     m_light_top_dir{ Vec3d::Zero() };
    // the cut faces from the light, counted and drawn apart from the shadow map, which has no
    // stencil, then copied into it; see render_solid_model_casters()
    unsigned int m_caster_fbo{ 0 };
    unsigned int m_caster_depth{ 0 };
    int          m_caster_width{ 0 };
    int          m_caster_height{ 0 };
    bool init_caster_depth(int width, int height);
    // The solid model's colours in the current view, sampled from the toolpaths when the view
    // colours them by something other than the filament; see update_solid_model_colors()
    struct SolidModelColors
    {
        // cleared as a drag begins, see set_interacting()
        bool valid{ false };
        libvgcode::EViewType view_type{ libvgcode::EViewType::COUNT };
        libvgcode::Interval  whole_layers{ 0, 0 };
        // one per shell volume, from the toolpaths within its own footprint
        struct Body
        {
            // unset where the view colours by filament, or no vertex of the role was found there
            std::optional<ColorRGBA> body;
            // the bottom and top caps, then the section view's, sampled over every layer of the solid
            std::array<std::optional<ColorRGBA>, 3> caps;
            // the faces that point up and down: the top surfaces' and the bridges' or bottom
            // surfaces', sampled with the body
            std::array<std::optional<ColorRGBA>, 2> faces;
        };
        std::vector<Body> bodies;
    };
    SolidModelColors m_solid_model_colors;
    void update_solid_model_colors(const libvgcode::Interval& whole_layers);
    // the prime tower is only among the shells for the solid model, so it is added or removed when that changes
    void update_shell_wipe_tower(const Print& print, bool initialized);

    float m_legend_height;
    PrintEstimatedStatistics m_print_statistics;
    std::array<float, 2> m_detected_point_sizes = { 0.0f, 0.0f };
    GCodeProcessorResult::SettingsIds m_settings_ids;

    std::vector<CustomGCode::Item> m_custom_gcode_per_print_z;
    GCodeProcessorResult::ObjectMass              m_plate_mass;
    std::vector<GCodeProcessorResult::ObjectMass> m_object_masses;
    std::vector<GCodeProcessorResult::ObjectMass> m_body_masses;
    std::vector<GCodeProcessorResult::ObjectMass> m_support_masses;

    bool m_contained_in_bed{ true };
mutable bool m_no_render_path { false };
    bool m_is_dark = false;
    // ORCA: color set of the palette in use, see update_ranges_colors()
    UIColorSet m_ui_color_set{};

    bool  m_belt_view_enabled = false;
    bool  m_belt_show_designed = true;   // Designed (upright, back-transformed) view by default; off shows
                                         // the raw machine-frame G-code (preview menu, hotkey B).
    float m_belt_angle_deg = 0.f;

    libvgcode::Viewer m_viewer;
    // ORCA: section view, as the viewer has it: kept where the dot with it is positive, a zero
    // normal when off. The solid model is cut by it too, and what it cuts away casts no shadow.
    std::array<float, 4> m_clipping_plane{ 0.0f, 0.0f, 0.0f, 1.0f };
    bool m_loaded_as_preview{ false };

public:
    GCodeViewer();
    ~GCodeViewer();

    void on_change_color_mode(bool is_dark);
    float m_scale = 1.0;
    void set_scale(float scale = 1.0);
    void init(ConfigOptionMode mode, Slic3r::PresetBundle* preset_bundle);
    void update_by_mode(ConfigOptionMode mode);

    // extract rendering data from the given parameters
    //BBS: add only gcode mode
    void load_as_gcode(const GCodeProcessorResult& gcode_result, const Print& print, const std::vector<std::string>& str_tool_colors,
        const std::vector<std::string>& str_color_print_colors, const BuildVolume& build_volume,
        const std::vector<BoundingBoxf3>& exclude_bounding_box, ConfigOptionMode mode, bool only_gcode = false);
    void load_as_preview(libvgcode::GCodeInputData&& data);
    void update_shells_color_by_extruder(const DynamicPrintConfig* config);
    void set_shell_transparency(float alpha = 0.15f);

    void reset();
    //BBS: always load shell at preview
    void reset_shell();
    void load_shells(const Print& print, bool initialized, bool force_previewing = false);
    void set_shells_on_preview(bool is_previewing) { m_shells.previewing = is_previewing; }
    //BBS: add all plates filament statistics
    void render_all_plates_stats(const std::vector<const GCodeProcessorResult*>& gcode_result_list, bool show = true) const;
    //BBS: GUI refactor: add canvas width and height
    // Shells, toolpaths, the sequential markers and the IDEX/IQEX toolhead boxes, drawn in 3D.
    void render_scene(int canvas_width, int canvas_height);
    // ORCA: the toolpaths of translucent filaments, blended over the scene, then the markers. render_scene() leaves both out.
    void render_translucent_toolpaths(int canvas_width, int canvas_height);
    // Legend, sliders, the marker's position window and the G-code window, all ImGui.
    void render_overlay(int canvas_width, int canvas_height, int right_margin);
    // ORCA: realistic view. Depth-only pass drawing the toolpaths as the light sees them, into
    // the shadow map the caller has bound, and the map they sample back in render_scene.
    void render_shadow_casters(const Transform3d& light_view_matrix, const Transform3d& light_projection_matrix, const Vec3d& light_position);
    void set_shadow_map(int texture_unit, const Transform3d& light_view_projection, float intensity, float texel_size);
    // ORCA: tone applied to the shaded toolpaths, paying back the light the lighting term,
    // the shadow and the SSAO pass each take off. 1.0/1.0 is a no-op.
    void set_tone(float exposure, float saturation);
    // ORCA: section view
    void set_clipping_plane(const ClippingPlane& plane);
    void set_light_top_dir(const Vec3d& direction);
    // ORCA: the untinted highlight of the filaments, which the canvas gives them in realistic view only
    void set_gloss(bool gloss) { m_viewer.set_gloss(gloss); }
    //BBS
    // void _render_calibration_thumbnail_internal(ThumbnailData& thumbnail_data, const ThumbnailsParams& thumbnail_params, PartPlateList& partplate_list, OpenGLManager& opengl_manager);
    // void _render_calibration_thumbnail_framebuffer(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params, PartPlateList& partplate_list, OpenGLManager& opengl_manager);
    // void render_calibration_thumbnail(ThumbnailData& thumbnail_data, unsigned int w, unsigned int h, const ThumbnailsParams& thumbnail_params, PartPlateList& partplate_list, OpenGLManager& opengl_manager);
    bool has_data() const { return m_viewer.get_extrusion_roles_count() != 0; }
    // Orca: Whether the loaded G-code carries overhang metadata, which the Overhang view needs.
    bool has_overhang_metadata() const { return m_has_overhang_metadata; }
    // The id of the slice result last loaded, which tells whose toolpaths and layers the viewer and its
    // layer slider hold.
    unsigned int last_result_id() const { return m_last_result_id; }

    bool can_export_toolpaths() const;
    std::vector<int> get_plater_extruder();

    const float                get_max_print_height() const { return m_max_print_height; }
    bool                       is_machine_frame_transform_active() const { return m_machine_frame_transform_active; }
    const BoundingBoxf3& get_paths_bounding_box() const { return m_paths_bounding_box; }
    const BoundingBoxf3& get_max_bounding_box() const { return m_max_bounding_box; }
    const BoundingBoxf3& get_shell_bounding_box() const { return m_shell_bounding_box; }
    std::vector<double> get_layers_zs() const {
        // The layer Z the slider labels and the colour-change ticks use is the
        // layer's print Z (see load_as_gcode), not a toolpath height.
        if (! m_layer_print_zs.empty())
            return m_layer_print_zs;
        const std::vector<float> zs = m_viewer.get_layers_zs();
        std::vector<double> ret;
        std::transform(zs.begin(), zs.end(), std::back_inserter(ret), [](float z) { return static_cast<double>(z); });
        return ret;
    }
    std::vector<float> get_layers_times() const { return m_viewer.get_layers_estimated_times(); }

    const std::array<size_t,2> &get_layers_z_range() const { return m_viewer.get_layers_view_range(); }
    const GCodeProcessorResult::ObjectMass&              get_plate_mass() const { return m_plate_mass; }
    const std::vector<GCodeProcessorResult::ObjectMass>& get_object_masses() const { return m_object_masses; }
    const std::vector<GCodeProcessorResult::ObjectMass>& get_body_masses() const { return m_body_masses; }
    const std::vector<GCodeProcessorResult::ObjectMass>& get_support_masses() const { return m_support_masses; }
    size_t get_vertices_count() const { return m_viewer.get_vertices_count(); }
    size_t get_layers_count() const { return m_viewer.get_layers_count(); }
    // ORCA: realistic view. Changes whenever the toolpaths casting shadows do.
    size_t shadow_casters_signature() const;

    const SequentialView& get_sequential_view() const { return m_sequential_view; }
    void update_sequential_view_current(unsigned int first, unsigned int last);
    void resume_gcode_text_following() { m_sequential_view.gcode_window.resume_following(); }
    void reset_gcode_text_view() { m_sequential_view.gcode_window.reset_view(); }
    std::optional<uint64_t> take_gcode_line_request() { return m_sequential_view.gcode_window.take_requested_line(); }
    bool navigate_to_gcode_line(uint64_t line_id);

    /* BBS IMSlider */
    IMSlider *get_moves_slider() { return m_moves_slider; }
    IMSlider *get_layers_slider() { return m_layers_slider; }
    // Shows layers `low`..`high` (slider ticks) with every move of the top one, as dragging the layer
    // slider's thumbs does: the upper thumb, then the lower one. Where the slider shows one layer at a
    // time the two are one, so that layer is `low`. Without `low` the upper thumb alone is moved, and the
    // slider brings the lower one to `high` as it does under the mouse: when `high` is at or below it,
    // and always where it shows one layer at a time.
    void show_layer_range(std::optional<int> low, int high);
    void enable_moves_slider(bool enable) const;
    void update_moves_slider(bool set_to_max = false);
    // Hands the codes edited on the moves slider to the layers slider, which keeps all the codes of the plate.
    void take_moves_slider_codes();
    void update_layers_slider_mode();

    const libvgcode::Interval& get_gcode_view_full_range() const { return m_viewer.get_view_full_range(); }
    const libvgcode::Interval& get_gcode_view_enabled_range() const { return m_viewer.get_view_enabled_range(); }
    const libvgcode::Interval& get_gcode_view_visible_range() const { return m_viewer.get_view_visible_range(); }
    bool is_top_layer_only_view_range() const { return m_viewer.is_top_layer_only_view_range(); }
    const libvgcode::PathVertex& get_gcode_vertex_at(size_t id) const { return m_viewer.get_vertex_at(id); }
    std::shared_ptr<const std::vector<libvgcode::PathVertex>> get_gcode_vertices_snapshot() const { return m_viewer.get_vertices_snapshot(); }
    std::shared_ptr<const std::vector<libvgcode::ColorWithAlpha>> get_gcode_colors_snapshot() { return m_viewer.get_colors_snapshot(); }

    bool is_contained_in_bed() const { return m_contained_in_bed; }
    //BBS: add only gcode mode
    bool is_only_gcode_in_preview() const { return m_only_gcode_in_preview; }

    void set_view_type(libvgcode::EViewType type) {
        m_viewer.set_view_type(type);
    }
    // ORCA: select a view type in the preview combo box and apply it
    void select_view_type(libvgcode::EViewType type);
    // What picking a view type in the legend's combo box does: it also shows every feature type again and
    // is remembered for the "Last used" preview default. Only for the combo's types, and only once
    // toolpaths were loaded, since it refits the moves slider to them.
    void pick_view_type(libvgcode::EViewType type);
    // What clicking a legend row does: show or hide those toolpaths, and fit the moves slider to what shows.
    void toggle_extrusion_role_visibility(libvgcode::EGCodeExtrusionRole role) { m_viewer.toggle_extrusion_role_visibility(role); update_moves_slider(); }
    void toggle_option_visibility(libvgcode::EOptionType type) { m_viewer.toggle_option_visibility(type); update_moves_slider(); }
    // The legend offers the other time estimate only when the two read differently.
    bool can_switch_time_mode() const;
    // What the legend's "Show stealth mode" / "Show normal mode" button does.
    void set_time_mode(libvgcode::ETimeMode mode);
    // The legend folded to its title row, as its fold button leaves it; picking a view type unfolds it.
    bool is_legend_folded() const { return m_fold; }
    void fold_legend(bool fold) { m_fold = fold; }
    // ORCA: apply the "preview_default_view_type" preference, or the view of the calibration being previewed
    void apply_default_view_type(std::optional<libvgcode::EViewType> calibration_view = std::nullopt);

    // ORCA: stable, locale independent name of a view type, as stored in the application config
    static std::string view_type_to_config_name(libvgcode::EViewType type);
    static bool view_type_from_config_name(const std::string& name, libvgcode::EViewType& type);
    // ORCA: (config value, English label marked for translation) pairs for the "preview_default_view_type" preference
    static std::vector<std::pair<std::string, std::string>> default_view_type_choices();
    // Orca: The view types the legend's menu offers, in order, without the first layer inspection entry. The Overhang
    // view needs G-code with overhang metadata.
    static std::vector<libvgcode::EViewType> view_type_menu(bool has_overhang_metadata);
    static std::vector<libvgcode::EViewType> range_view_types(bool has_overhang_metadata);
    // Orca: The view type the preview shows when `type` is asked for: Line Type for the Overhang view of G-code without
    // overhang metadata, otherwise `type`.
    static libvgcode::EViewType available_view_type(libvgcode::EViewType type, bool has_overhang_metadata);
    // Orca: A line's overhang in percent and in degrees.
    struct LineOverhang
    {
        float share;
        float degree;
    };
    // Orca: The overhang of vertex `id`'s G-code line, none when no vertex of the line is measured. A line with a local
    // profile is drawn as several vertices, each with the value and the width of its part, and reads as its largest one
    // in each unit, which may be different parts. `vertex_at(i)` gives the vertex `i` of `count`.
    template<typename VertexAt>
    static std::optional<LineOverhang> line_overhang(size_t id, size_t count, const VertexAt &vertex_at)
    {
        assert(id < count);
        const libvgcode::PathVertex &line = vertex_at(id);
        const auto on_line = [&line, &vertex_at](size_t i) {
            const libvgcode::PathVertex &vertex = vertex_at(i);
            return vertex.gcode_id == line.gcode_id && vertex.type == line.type;
        };
        size_t first = id;
        while (first > 0 && on_line(first - 1))
            --first;
        std::optional<LineOverhang> largest;
        for (size_t i = first; i < count && on_line(i); ++i) {
            const libvgcode::PathVertex &vertex = vertex_at(i);
            if (!vertex.has_overhang())
                continue;
            const LineOverhang value{vertex.overhang_share(), vertex.overhang_degree()};
            if (!largest)
                largest = value;
            else
                largest = LineOverhang{std::max(largest->share, value.share), std::max(largest->degree, value.degree)};
        }
        return largest;
    }
    void reset_visible(libvgcode::EViewType type) {
        if (type == libvgcode::EViewType::FeatureType) {
            auto roles = m_viewer.get_extrusion_roles();
            for (size_t i = 0; i < roles.size(); ++i) {
                auto role = roles[i];
                if (!m_viewer.is_extrusion_role_visible(role)) {
                    m_viewer.toggle_extrusion_role_visibility(role);
                }
            }
        }
    }

    libvgcode::EViewType get_view_type() const { return m_viewer.get_view_type(); }
    bool is_extrusion_role_visible(libvgcode::EGCodeExtrusionRole role) const { return m_viewer.is_extrusion_role_visible(role); }
    bool is_extrusion_role_drawn(libvgcode::EGCodeExtrusionRole role) const { return m_viewer.is_extrusion_role_drawn(role); }
    libvgcode::Color get_gcode_vertex_color(const libvgcode::PathVertex& vertex) const { return m_viewer.get_vertex_color(vertex); }
    uint8_t get_gcode_vertex_alpha(const libvgcode::PathVertex& vertex) const { return m_viewer.get_vertex_alpha(vertex); }
    libvgcode::LayerShading get_layer_shading() const { return m_viewer.get_layer_shading(); }
    // What the legend draws from (time mode, visible feature types and options, colour ranges), for reads.
    const libvgcode::Viewer& get_viewer() const { return m_viewer; }

    // ORCA: darken the layers not scrubbed to while using the preview layer slider
    void set_dim_previous_layers(bool value) { m_viewer.set_dim_previous_layers(value); }
    bool is_dim_previous_layers() const { return m_viewer.is_dim_previous_layers(); }
    // ORCA: brightness of those darkened layers, 1.0 = unchanged, 0.0 = black
    void set_dim_previous_layers_brightness(float value) { m_viewer.set_dim_previous_layers_brightness(value); }
    float get_dim_previous_layers_brightness() const { return m_viewer.get_dim_previous_layers_brightness(); }
    // ORCA: draw the toolpaths of translucent filament colors translucent
    void set_translucent_filaments(bool value) { m_viewer.set_translucent_filaments(value); }
    bool is_translucent_filaments() const { return m_viewer.is_translucent_filaments(); }
    bool is_option_visible(libvgcode::EOptionType type) const { return m_viewer.is_option_visible(type); }
    ColorRGBA get_option_color(libvgcode::EOptionType type) const { return libvgcode::convert(m_viewer.get_option_color(type)); }
    // ORCA: gives the range views (speed, flow, layer time...) the palette of the color set
    void update_ranges_colors();

    // whether the mouse is holding either slider's handle
    bool is_slider_dragging() const { return m_layers_slider->is_dragging() || m_moves_slider->is_dragging(); }
    // while the user drags the camera or a slider, draw the reduced set, if the preference asks for one
    void set_interacting(bool interacting);
    bool is_reduced_detail() const { return m_viewer.is_reduced_detail(); }
    // whether each drag mode would draw less than the full toolpaths; the OpenGL ES path has no reduced set
#if SLIC3R_OPENGL_ES
    bool shell_mode_hides_infill() const { return false; }
    bool solid_mode_usable() const { return false; }
#else
    bool shell_mode_hides_infill() const { return m_reduced_detail_hides_infill; }
    // whether the solid model can stand in for the toolpaths: it needs shells, and a single height to cut
    // them at, which a belt printer's tilted layers do not have
    bool solid_mode_usable() const { return !m_shells.volumes.empty() && m_layers_z_rising && !m_belt_view_enabled; }
#endif
    // the preference's string value: "off", "solid" or "shell"
    void set_reduced_detail_mode(const std::string& mode);

    void set_layers_z_range(const std::array<unsigned int, 2>& layers_z_range);

    bool is_legend_shown() const { return m_legend_visible && m_legend_enabled; }
    void show_legend(bool show) { m_legend_visible = show; }
    void enable_legend(bool enable) { m_legend_enabled = enable; }
    float get_legend_height() { return m_legend_height; }

    void export_toolpaths_to_obj(const char* filename) const;

    void set_belt_printer(bool enabled, float angle_deg) { m_belt_view_enabled = enabled; m_belt_angle_deg = angle_deg; }
    bool is_belt_view() const { return m_belt_view_enabled && m_belt_angle_deg > 0.f; }
    void toggle_belt_show_designed() { if (m_belt_view_enabled) m_belt_show_designed = !m_belt_show_designed; }
    bool is_belt_show_designed() const { return m_belt_show_designed; }

    size_t get_extruders_count() { return m_extruders_count; }
    void push_combo_style();
    void pop_combo_style();

    void invalidate_legend() { /*TODO: m_legend_resizer.reset();*/ }
    void render_shells();
    void render_toolpaths();
    // The sequential markers and the IDEX/IQEX toolhead boxes.
    void render_markers(int canvas_width, int canvas_height);

#if VGCODE_ENABLE_COG_AND_TOOL_MARKERS
    float get_cog_marker_scale_factor() const { return m_viewer.get_cog_marker_scale_factor(); }
    void set_cog_marker_scale_factor(float factor) { return m_viewer.set_cog_marker_scale_factor(factor); }
#endif // VGCODE_ENABLE_COG_AND_TOOL_MARKERS

private:
    //BBS: always load shell at preview
    //void load_shells(const Print& print);
    // Canvas height minus the room the horizontal slider takes.
    int sequential_view_height(int canvas_height) const;
    // ORCA: a filament color as the toolpaths show it, opaque unless translucent filaments are shown
    ColorRGBA shown_filament_color(ColorRGBA color) const;

    //BBS: GUI refactor: add canvas size
    void render_legend(float &legend_height, int canvas_width, int canvas_height, int right_margin);
    void render_legend_color_arr_recommen(float window_padding);
    void render_slider(int canvas_width, int canvas_height);

    // The codes inside the layers of the moves slider: their marks, layers and places.
    void show_codes_on_moves_slider();
    uint32_t first_layer_on_moves_slider() const;
    // Index of the first layer at or above this height, when the moves slider has its moves.
    std::optional<uint32_t> layer_on_moves_slider(const std::vector<double>& layers_zs, double print_z) const;
    std::vector<libvgcode::CodePlace> layer_code_places(uint32_t layer) const;
};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_GCodeViewer_hpp_

