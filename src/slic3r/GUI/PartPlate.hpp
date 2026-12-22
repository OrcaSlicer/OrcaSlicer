#ifndef __part_plate_hpp_
#define __part_plate_hpp_

#include <cmath>
#include "libslic3r/Config.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"
#include "libslic3r/WorkspaceLayout.hpp"
#include "libslic3r/PlateCapacity.hpp"
#include <memory>
#include <utility>
#include "libslic3r/Point.hpp"
#include <string>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/CustomGCode.hpp"
#include <map>
#include <cstddef>
#include <cereal/access.hpp>
#include <cereal/specialize.hpp>
#include <vector>
#include <set>
#include <unordered_set>
#include <map>
#include <array>
#include <string>
#include <functional>
#include <optional>
#include <thread>
#include <mutex>
#include <memory>
#include <wx/types.h>

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/IMEXZones.hpp"
#include "libslic3r/Slicing.hpp"
#include "libslic3r/GCode/WipeTowerEstimate.hpp"
#include "libslic3r/Arrange.hpp"
#include "Plater.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "GLCanvas3D.hpp"
#include "GLTexture.hpp"
#include "3DScene.hpp"
#include "GLModel.hpp"
#include "3DBed.hpp"
#include "ViewportLighting.hpp"
#include "WorkspaceGesture.hpp"
#include "MeshUtils.hpp"
#include "libslic3r/ParameterUtils.hpp"

class GLUquadric;
typedef class GLUquadric GLUquadricObject;


// use PLATE_CURRENT_IDX stands for using current plate
// and use PLATE_ALL_IDX
#define PLATE_CURRENT_IDX   -1
#define PLATE_ALL_IDX       -2

inline int compute_colum_count(int count)
{
    float value = sqrt((float)count);
    float round_value = round(value);
    int cols;

    if (value > round_value)
        cols = round_value +1;
    else
        cols = round_value;

    return cols;
}


extern const float WIPE_TOWER_DEFAULT_X_POS;
extern const float WIPE_TOWER_DEFAULT_Y_POS;  // Max y

extern const float I3_WIPE_TOWER_DEFAULT_X_POS;
extern const float I3_WIPE_TOWER_DEFAULT_Y_POS; // Max y



namespace Slic3r {

class Model;
class ModelObject;
class ModelInstance;
class Print;
class SLAPrint;

namespace GUI {
class Plater;
class GLCanvas3D;
struct Camera;
class PartPlateList;
class PlateEditingContext;

using GCodeResult = GCodeProcessorResult;

// What estimate_wipe_tower_polygon did to a saved tower position that no longer fits the plate.
struct WipeTowerRelocation
{
    bool moved            = false; // re-placed, not just snapped onto the bound it was dropped past
    bool overlaps_objects = false; // no spot on the plate was clear of the objects, so it sits on one
};

class PartPlate : public ObjectBase
{
public:
    enum HeightLimitMode{
        HEIGHT_LIMIT_NONE,
        HEIGHT_LIMIT_BOTTOM,
        HEIGHT_LIMIT_TOP,
        HEIGHT_LIMIT_BOTH
    };

private:
    PartPlateList* m_partplate_list {nullptr };
    Plater* m_plater; //Plater reference, not own it
    Model* m_model; //Model reference, not own it
    PrinterTechnology  printer_technology;

    std::set<std::pair<int, int>> obj_to_instance_set;
    std::set<std::pair<int, int>> instance_outside_set;
    int m_plate_index;
    Vec3d m_origin;
    bool m_has_workspace_position {false};
    Vec2d m_workspace_position {Vec2d::Zero()};
    std::string m_stage_id;
    int m_width;
    int m_depth;
    double m_height;
    float m_height_to_lid;
    float m_height_to_rod;
    bool m_printable;
    bool m_locked;
    bool m_production_done {false}; // Refreshed before drawing plate titles.
    bool m_ready_for_slice;
    bool m_slice_result_valid;
    bool m_apply_invalid {false};
    float m_slice_percent;

    Print *m_print; //Print reference, not own it, no need to serialize
    GCodeProcessorResult *m_gcode_result;
    std::vector<FilamentInfo> slice_filaments_info;
    int m_print_index;

    std::string m_tmp_gcode_path;       //use a temp path to store the gcode
    std::string m_temp_config_3mf_path; //use a temp path to store the config 3mf
    std::string m_gcode_path_from_3mf;  //use a path to store the gcode loaded from 3mf

    friend class PartPlateList;

    Pointfs m_shape;
    Pointfs m_exclude_area;
    std::vector<Pointfs> m_extruder_areas;
    std::vector<double> m_extruder_heights;
    BoundingBoxf3 m_bounding_box;
    BoundingBoxf3 m_extended_bounding_box;
    mutable std::vector<BoundingBoxf3> m_exclude_bounding_box;
    mutable BoundingBoxf3 m_grabber_box;
    Transform3d m_grabber_trans_matrix;
    Slic3r::Geometry::Transformation position;
    std::vector<Vec3f> positions;
    ExPolygon m_print_polygon;
    PickingModel m_triangles;
    GLModel m_exclude_triangles;
    GLModel m_wrapping_detection_triangles;
    GLModel m_exclusion_volume_floor_triangles;
    GLModel m_exclusion_volume_border_triangles;
    std::vector<std::pair<std::unique_ptr<GLModel>, ColorRGBA>> m_extruder_exclusion_volume_borders;
    GLModel m_active_exclusion_volume_prisms;
    GLModel m_exclusion_volume_intersection_triangles;
    std::string m_exclusion_volume_preview_cache_key;
    bool m_exclusion_volume_preview_dirty { true };
    bool m_exclusion_volume_intersections_cleared { false };
    GLModel m_logo_triangles;
    GLModel m_gridlines;
    GLModel m_workspace_outline;
    GLModel m_gridlines_bolder;
    std::vector<GLModel> m_imex_copy_zones;        // blue tint (Wong #56B4E9)
    std::vector<GLModel> m_imex_mirror_zones;      // orange tint (Wong #E69F00)
    std::vector<BoundingBoxf3> m_imex_secondary_zone_boxes; // secondary (copy/mirror) zone rects — objects blocked here
    std::vector<BoundingBoxf3> m_imex_collision_zones;      // carriage danger strips inside primary zone (mm)
    std::vector<GLModel>       m_imex_collision_overlay;    // red-orange rendered fill for danger strips
    std::vector<GLModel>       m_imex_margin_overlay;       // amber advisory bands just inside collision strips
    std::optional<BoundingBoxf> m_imex_primary_zone_box;   // primary zone extents in mm; empty when IDEX/IQEX is off/primary-only
    std::map<int, Vec2d> m_imex_head_zone_centers;         // physical-head → zone-center (mm); populated by calc_imex_zones
    // What the zones, the ghosts and m_imex_active_mode were last built from; nullopt rebuilds all three.
    std::optional<ImexLayoutKey> m_imex_layout_key;
    unsigned m_imex_layout_key_version{ 0 };  // bumped whenever m_imex_layout_key changes
    bool m_imex_zones_stale{ true };          // set when the key changes, cleared by the zone rebuild
    // Resolved only when m_imex_layout_key changes, because find_imex_mode() copies the whole
    // mode, G-code included.
    struct ImexActiveMode
    {
        std::string tools;        // the mode's imex_mode_active_tools entry; empty if there's none
        int         primary = -1; // physical head of the mode's Primary tool
        bool        resolved() const { return primary >= 0; }
    };
    ImexActiveMode m_imex_active_mode;
    std::vector<std::unique_ptr<GLVolume>> m_imex_ghost_volumes;
    // The layout key version and the objects the ghosts were built from; nullopt = unbuilt.
    std::optional<unsigned> m_imex_ghost_layout_version;
    std::set<std::pair<int, int>> m_imex_ghost_objects;
    GLModel m_height_limit_common;
    GLModel m_height_limit_bottom;
    GLModel m_height_limit_top;
    PickingModel m_del_icon;
    PickingModel m_arrange_icon;
    PickingModel m_orient_icon;
    PickingModel m_lock_icon;
    PickingModel m_plate_settings_icon;
    PickingModel m_plate_filament_map_icon;
    PickingModel m_plate_name_edit_icon;
    PickingModel m_plate_actions_icon;
    PickingModel m_move_front_icon;
    PickingModel m_imex_mode_icon;
    GLModel      m_imex_warn_icon;   // warning badge: IMEX parallel mode + multi-material conflict
    GLModel m_plate_idx_icon;
    GLTexture m_texture;
    // Display caches only: slicing continues to use this plate's printable area.
    std::unique_ptr<Bed3D> m_inactive_bed;
    DynamicPrintConfig m_inactive_bed_config;
    std::string m_inactive_bed_model;
    bool render_inactive_bed_model(const Transform3d& view_matrix, const Transform3d& projection_matrix, const ShadowRenderContext* shadow);

    float m_scale_factor{ 1.0f };
    GLUquadricObject* m_quadric;
    int m_hover_id;
    bool m_selected;
    int m_timelapse_warning_code = 0;

    // BBS
    DynamicPrintConfig m_config;
    PlatePrintSetup m_print_setup;

    // SoftFever
    // part plate name
    std::string m_name;
    GLModel m_plate_name_icon;
    GLTexture m_name_texture;
    std::array<GLTexture, 3> m_name_hover_textures;
    // What the floating title textures were last rendered from.
    struct NameLabelInputs
    {
        std::string name;
        std::string printer;
        int index{-1};
        int width{0};
        double resolution{0.};
        bool active_selected{false};
        bool group_selected{false};
        bool locked{false};
        bool independent{false};
        bool done{false};
        bool dark{false};
        bool failed{false};
    };
    NameLabelInputs m_name_label_inputs;
    wxCoord m_name_texture_width;
    wxCoord m_name_texture_height;

    // Copies m_name to the Print; invalidates the G-code export if a G-code template uses {plate_name}.
    void sync_plate_name_to_print();

    void init();
    bool valid_instance(int obj_id, int instance_id) const;
    void generate_print_polygon(ExPolygon &print_polygon);
    void generate_exclude_polygon(ExPolygon &exclude_polygon);
    void generate_logo_polygon(ExPolygon &logo_polygon);
    void calc_bounding_boxes() const;
    void calc_triangles(const ExPolygon& poly);
    void calc_exclude_triangles(const ExPolygon& poly);
    void calc_triangles_from_polygon(const ExPolygon &poly, GLModel& render_model);
    void calc_gridlines(const ExPolygon& poly, const BoundingBox& pp_bbox);
    void calc_height_limit();
    void calc_imex_zones();
    void ensure_imex_zones();           // checks the layout key, then rebuild_stale_imex_zones()
    void rebuild_stale_imex_zones();    // rebuilds the zones if they're stale; doesn't refresh the key
    // Brings m_imex_layout_key up to date; when it changes, re-resolves m_imex_active_mode and
    // marks the zones stale. Reads per-plate mode first, falling back to the process preset.
    // render() calls it once a frame, and ensure_imex_zones() for callers outside render().
    void refresh_imex_layout_key();
    void calc_imex_ghosts();            // full rebuild
    void ensure_imex_ghosts();          // cached rebuild on key change
    void render_imex_zones(bool force_default_color);
    void refresh_imex_icon();
    float icon_scale_factor() const;
    void calc_vertex_for_number(int index, bool one_number, GLModel &buffer);
    void calc_vertex_for_plate_name_edit_icon(GLTexture *texture, int index, PickingModel &model);
    void calc_vertex_for_icons(int index, PickingModel &model);
    void calc_vertex_for_imex_warn_badge(int imex_icon_index, GLModel &model);
    // void calc_vertex_for_icons_background(int icon_count, GLModel &buffer);
    void render_background(bool force_default_color = false);
    void render_logo(bool bottom, bool render_cali = true);
    void render_logo_texture(GLTexture &logo_texture, GLModel &logo_buffer, bool bottom);
    void render_exclude_area(bool force_default_color);
    void render_exclusion_volume_previews(bool force_default_color);
    void render_exclusion_volume_intersections();
    void update_exclusion_volume_preview_models();
    std::string exclusion_volume_preview_cache_key(const std::vector<BedExcludeRegion> &regions) const;
    double max_broad_phase_intersecting_object_height(const Polygons& regions) const;
    //void render_background_for_picking(const ColorRGBA render_color) const;
    void render_grid(bool bottom);
    void render_wrapping_detection_area(bool force_default_color);
    void render_height_limit(PartPlate::HeightLimitMode mode = HEIGHT_LIMIT_BOTH);
    // void render_label(GLCanvas3D& canvas) const;
    // void render_grabber(const ColorRGBA render_color, bool use_lighting) const;
    // void render_face(float x_size, float y_size) const;
    // void render_arrows(const ColorRGBA render_color, bool use_lighting) const;
    // void render_left_arrow(const ColorRGBA render_color, bool use_lighting) const;
    // void render_right_arrow(const ColorRGBA render_color, bool use_lighting) const;
    void render_icon_texture(GLModel &buffer, GLTexture &texture);
    void set_hover_tooltip(const std::string& tooltip);
    void render_icons(bool bottom, bool only_name = false, int hover_id = -1);
    // Returns true when IMEX parallel mode is active (non-primary) AND the plate
    // has objects assigned to more than one filament — a combination that warrants caution.
    bool has_imex_multimaterial_conflict() const;
    void render_only_numbers(bool bottom);
    void render_plate_name_texture(int hover_id = -1);
    void generate_floating_plate_name_texture(GLCanvas3D& canvas);
    void invalidate_plate_name_texture();
    void register_raycasters_for_picking(GLCanvas3D& canvas);
    int picking_id_component(int idx) const;

    void on_filament_map_mode_change();
    // What a re-placed tower keeps clear of: each printable instance's convex hull, grown by its
    // brim and the tower margin, in plate coordinates.
    Polygons wipe_tower_obstacles(const DynamicPrintConfig &config) const;

public:
    static constexpr unsigned int PLATE_DRAG_HOVER_ID = 7, // Reuses the legacy move-to-front control in independent projects.
        PLATE_NAME_HOVER_ID = 6;
    static constexpr unsigned int PLATE_FILAMENT_MAP_ID = 8;
    static constexpr unsigned int PLATE_IMEX_MODE_ID = 9;
    static constexpr unsigned int PLATE_ACTIONS_HOVER_ID = 10;
    static constexpr unsigned int GRABBER_COUNT = 11;

    // Sentinel encoded into GLVolume::composite_id.object_id for IMEX ghost volumes.
    // Real object_ids are small non-negative ints, so a large-negative base is unambiguous.
    // physical_head = (sentinel - IMEX_GHOST_COMPOSITE_ID_BASE); valid for 0 <= head < IMEX_GHOST_MAX_HEADS.
    static constexpr int IMEX_GHOST_COMPOSITE_ID_BASE = -100000;
    static constexpr int IMEX_GHOST_MAX_HEADS        = 256;

    static bool is_imex_ghost_composite_id(int object_id) {
        return object_id <= IMEX_GHOST_COMPOSITE_ID_BASE
            && object_id >  IMEX_GHOST_COMPOSITE_ID_BASE - IMEX_GHOST_MAX_HEADS;
    }
    static int  imex_ghost_head_from_composite_id(int object_id) {
        return IMEX_GHOST_COMPOSITE_ID_BASE - object_id;
    }
    static int  imex_ghost_composite_id_for_head(int physical_head) {
        return IMEX_GHOST_COMPOSITE_ID_BASE - physical_head;
    }

    static ColorRGBA SELECT_COLOR;
    static ColorRGBA UNSELECT_COLOR;
    static ColorRGBA UNSELECT_DARK_COLOR;
    static ColorRGBA DEFAULT_COLOR;
    static ColorRGBA LINE_BOTTOM_COLOR;
    static ColorRGBA LINE_TOP_COLOR;
    static ColorRGBA LINE_TOP_DARK_COLOR;
    static ColorRGBA LINE_TOP_SEL_COLOR;
    static ColorRGBA LINE_TOP_SEL_DARK_COLOR;
    static ColorRGBA HEIGHT_LIMIT_BOTTOM_COLOR;
    static ColorRGBA HEIGHT_LIMIT_TOP_COLOR;

    static void update_render_colors();
    static void load_render_colors();

    PartPlate();
    PartPlate(PartPlateList *partplate_list, Vec3d origin, int width, int depth, double height, Plater* platerObj, Model* modelObj, bool printable=true, PrinterTechnology tech = ptFFF);
    ~PartPlate();

    bool operator<(PartPlate&) const;

    //clear alll the instances in plate
    void clear(bool clear_sliced_result = true);

    BedType get_bed_type(bool load_from_project = false) const;
    void set_bed_type(BedType bed_type);
    void reset_bed_type();

    void reset_skirt_start_angle();

    DynamicPrintConfig* config() { return &m_config; }
    PlatePrintSetup& print_setup() { return m_print_setup; }
    const PlatePrintSetup& print_setup() const { return m_print_setup; }

    // set print sequence per plate
    //bool print_seq_same_global = true;
    void set_print_seq(PrintSequence print_seq = PrintSequence::ByDefault);
    PrintSequence get_print_seq() const;
    // Get the real effective print sequence of current plate.
    // If curr_plate's print_seq is ByDefault, use the global sequence
    // @return PrintSequence::{ByLayer,ByObject}
    PrintSequence get_real_print_seq(bool* plate_same_as_global=nullptr) const;

    std::vector<int> get_real_filament_maps(const DynamicConfig& g_config, bool* use_global_param = nullptr)const;
    std::vector<int> get_real_filament_volume_maps(const DynamicConfig& g_config, bool* use_global_param = nullptr) const;
    FilamentMapMode  get_real_filament_map_mode(const DynamicConfig& g_config,bool * use_global_param = nullptr) const;

    FilamentMapMode get_filament_map_mode() const;
    void set_filament_map_mode(const FilamentMapMode& mode);

    // get filament map, 0 based filament ids, 1 based extruder ids
    std::vector<int> get_filament_maps() const;
    void set_filament_maps(const std::vector<int>& f_maps);

    // per-filament nozzle-volume choice (NozzleVolumeType values, 0 based filament ids)
    std::vector<int> get_filament_volume_maps() const;
    void set_filament_volume_maps(const std::vector<int>& f_maps);
    void clear_filament_volume_map();

    // per-filament nozzle-group choice (0 based filament and nozzle ids)
    std::vector<int> get_filament_nozzle_maps() const;
    void set_filament_nozzle_maps(const std::vector<int>& f_maps);

    void clear_filament_map();
    void clear_filament_map_mode();

    bool has_spiral_mode_config() const;
    bool get_spiral_vase_mode() const;
    void set_spiral_vase_mode(bool spiral_mode, bool as_global);

    std::string get_imex_mode() const;
    // The mode that actually governs this plate: its own override if it has one,
    // otherwise the process preset's imex_parallel_mode. Zone computation, slicing
    // and validation all resolve it this way, so anything that warns about a mode,
    // or reports one, has to resolve it the same way or it describes a different plate.
    std::string get_effective_imex_mode() const;
    void        set_imex_mode(const std::string& mode);
    void        reset_imex_mode();

    // Per-plate head→filament override (PR3b).
    // Map keys are physical T-indices; values are 1-based filament slots (matches UI numbering).
    // Empty map = "no overrides stored"; G-code falls back to first_filament_for_physical_head.
    std::map<int,int> get_imex_head_filament_map() const;
    void              set_imex_head_filament_map(const std::map<int,int>& m);
    void              reset_imex_head_filament_map();

    // Returns the RGBA color a ghost rendered for `physical_head` should use,
    // respecting any imex_head_filament_map override. Falls back to GLVolume::UNPRINTABLE_COLOR
    // when no filament routes to the head.
    ColorRGBA get_imex_head_filament_color(int physical_head) const;
    // Same resolution against caller-hoisted plate-level inputs (hot paths that
    // resolve several heads should hoist pem/plate_map once and use this form).
    ColorRGBA get_imex_head_filament_color(int physical_head,
                                           const ConfigOptionInts& pem,
                                           const std::map<int, int>& plate_map) const;

    // Visual ghosts of every object on this plate, one per active secondary head.
    // Non-selectable, non-draggable. See IMEX ghost renderer spec.
    const std::vector<std::unique_ptr<GLVolume>>& get_imex_ghost_volumes() const {
        return m_imex_ghost_volumes;
    }

    // Live-drag path: update ghost transforms only, no factory rebuild.
    // If `primary_live_xf(obj_idx, inst_idx)` is provided it's consulted for the primary's
    // transform (e.g. the live GLVolume matrix during gizmo drags); when it returns nullopt
    // or no lookup is passed, the committed ModelInstance matrix is used.
    void update_imex_ghost_transforms(
        const std::function<std::optional<Transform3d>(int, int)>& primary_live_xf = {});

    // Restamp ghost RGB from the live filament palette (per frame, from the render
    // loop). Color is deliberately not part of the ghost cache key — see the .cpp.
    void update_imex_ghost_colors();

    // Invalidate the ghost cache so the next render_imex_zones() call rebuilds fully.
    void invalidate_imex_ghosts() { m_imex_ghost_layout_version.reset(); }

    std::vector<Vec2d> get_plate_wrapping_detection_area() const;

    //static const int plate_x_offset = 20; //mm
    //static const double plate_x_gap = 0.2;
    ThumbnailData thumbnail_data;
    ThumbnailData no_light_thumbnail_data;
    ThumbnailData obj_preview_thumbnail_data;
    static const int plate_thumbnail_width = 512;
    static const int plate_thumbnail_height = 512;

    ThumbnailData top_thumbnail_data;
    ThumbnailData pick_thumbnail_data;

    //ThumbnailData cali_thumbnail_data;
    PlateBBoxData cali_bboxes_data;
    //static const int cali_thumbnail_width = 2560;
    //static const int cali_thumbnail_height = 2560;

    //set the plate's index
    void set_index(int index);

    //get the plate's index
    int get_index() { return m_plate_index; }

    // SoftFever
    //get the plate's name
    std::string get_plate_name() const { return m_name; }
    void generate_plate_name_texture();
    //set the plate's name
    void set_plate_name(const std::string& name);

    void set_timelapse_warning_code(int code) { m_timelapse_warning_code = code; }
    int  timelapse_warning_code() { return m_timelapse_warning_code; }
    
    //get the print's object, result and index
    void get_print(PrintBase **print, GCodeResult **result, int *index);

    //set the print object, result and it's index
    void set_print(PrintBase *print, GCodeResult* result = nullptr, int index = -1);

    //get gcode filename
    std::string get_gcode_filename();

    bool is_valid_gcode_file();

    //get the plate's center point origin
    Vec3d get_center_origin();
    /* size and position related functions*/
    //set position and size
    void set_pos_and_size(Vec3d& origin, int width, int depth, double height, bool with_instance_move, bool do_clear = true);

    // BBS
    Vec2d get_size() const { return Vec2d(m_width, m_depth); }
    ModelObjectPtrs get_objects() { return m_model->objects; }
    ModelObjectPtrs get_objects_on_this_plate();
    ModelInstance* get_instance(int obj_id, int instance_id);
    BoundingBoxf3 get_objects_bounding_box();

    Vec3d get_origin() const { return m_origin; }
    bool has_workspace_position() const { return m_has_workspace_position; }
    const Vec2d& workspace_position() const { return m_workspace_position; }
    // Cancellation only: roll geometry back through move_plate/move_stage first,
    // then restore the original automatic/free-placement bookkeeping.
    bool restore_workspace_position(bool fixed, const Vec2d& position)
    {
        if (fixed && (!position.allFinite() || position.cwiseAbs().maxCoeff() > 100000.0 ||
                      (position - m_origin.head<2>()).squaredNorm() > 1e-12)) return false;
        m_has_workspace_position = fixed;
        m_workspace_position = position;
        return true;
    }
    //Vec3d calculate_wipe_tower_size(const DynamicPrintConfig &config, const double w, const double wipe_volume, int plate_extruder_size = 0, bool use_global_objects = false) const;
    // plate_extruder_size: a floor on the filaments purged on the plate; its own are always
    //                      counted, so 0 sizes for exactly those.
    // use_global_objects skips the containment test, which the CLI needs before objects are
    // assigned to plates - the layer height is then the project's thinnest, which over-reserves.
    WipeTowerFootprint estimate_wipe_tower_footprint(const DynamicPrintConfig & config, int plate_extruder_size = 0, bool use_global_objects = false) const;
    // relocation: callers that store the returned position pass it, so a re-placed tower is
    // moved clear of the plate's objects where there is room, and they are told it moved.
    arrangement::ArrangePolygon estimate_wipe_tower_polygon(const DynamicPrintConfig & config, int plate_index, Vec3d& wt_pos, Vec3d& wt_size, int plate_extruder_size = 0, bool use_global_objects = false,
                                                            WipeTowerRelocation *relocation = nullptr) const;
    bool check_objects_empty_and_gcode3mf(std::vector<int> &result) const;
    // get used filaments from config, 1 based idx
    // expand_mixed_slots = false keeps mixed filament slots as slots instead of their components.
    // Callers that mirror Print::validate need that form: validate counts the mixed slot itself,
    // so an expanded list makes the two disagree.
    std::vector<int> get_extruders(bool conside_custom_gcode = false, bool expand_mixed_slots = true) const;
    // reset_print_wide_ids = true resolves a print-wide filament id past the last slot as PresetBundle::full_config()
    // does for the edited print preset, and false resolves it as the slicer does.
    std::vector<int> get_extruders(bool conside_custom_gcode, const DynamicPrintConfig& glb_config, const DynamicPrintConfig& project_config, bool expand_mixed_slots = true, bool reset_print_wide_ids = false) const;
    std::vector<int> get_extruders_under_cli(bool conside_custom_gcode, DynamicPrintConfig& full_config, bool expand_mixed_slots = true) const;
    std::vector<int> get_extruders_without_support(bool conside_custom_gcode = false) const;
    // get used filaments from gcode result, 1 based idx
    std::vector<int> get_used_filaments();
    const std::vector<FilamentInfo>& get_slice_filaments_info() const { return slice_filaments_info; }
    int  get_physical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const;
    int  get_logical_extruder_by_filament_id(const DynamicConfig& g_config, int idx) const;
    // Resolve the mapping policy used specifically by exclusion regions.
    // Values are 1-based nozzle ids; 0 means automatic Bambu mapping has not
    // produced a concrete plate-local assignment yet.
    std::vector<int> get_effective_exclusion_filament_maps(const DynamicConfig &g_config, size_t filament_count,
                                                           size_t extruder_count) const;
    // 1-based filament id -> 0-based nozzle/exclusion-region id for the
    // object's current plate mapping. Includes every filament referenced by
    // any model volume (including painted facets).
    std::map<int, size_t> get_object_filament_extruders(const ModelObject &object, const DynamicConfig &g_config,
                                                        size_t extruder_count) const;
    bool check_filament_printable(const DynamicPrintConfig & config, wxString& error_message);
    bool check_tpu_printable_status(const DynamicPrintConfig & config, const std::vector<int> &tpu_filaments);
    bool check_mixture_of_pla_and_petg(const DynamicPrintConfig & config);
    // Warns when a mixed-color filament is used on a single-nozzle printer, where every
    // component switch costs a full filament change and purge.
    bool check_single_extruder_mixed_filament_risk(const DynamicPrintConfig &config, std::string &warning_text) const;
    bool check_mixture_filament_compatible(const DynamicPrintConfig& config, std::string &error_msg);
    bool check_compatible_of_nozzle_and_filament(const DynamicPrintConfig & config, const std::vector<std::string>& filament_presets, std::string& error_msg);

    /* instance related operations*/
    //judge whether instance is bound in plate or not
    bool contain_instance(int obj_id, int instance_id);
    bool contain_instance_totally(ModelObject* object, int instance_id) const;
    //judge whether instance is totally included in plate or not
    bool contain_instance_totally(int obj_id, int instance_id) const;
    //judge whether any of the object's instances is totally included in plate or not
    bool contain_any_instance_totally(int obj_id) const;

    //judge whether the plate's origin is at the left of instance or not
    bool is_left_top_of(int obj_id, int instance_id);

    //check whether instance is outside the plate or not
    bool check_outside(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);
    void clear_exclusion_volume_intersections();
    void invalidate_exclusion_volume_preview();

    //judge whether instance is intesected with plate or not
    bool intersect_instance(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);

    //add an instance into plate
    int add_instance(int obj_id, int instance_id, bool move_position, BoundingBoxf3* bounding_box = nullptr);

    //remove instance from plate
    int remove_instance(int obj_id, int instance_id);

    //translate instance on the plate
    void translate_all_instance(Vec3d position);

    //duplicate all instance for count
    void duplicate_all_instance(unsigned int dup_count, bool need_skip, std::map<int, bool>& skip_objects);

    //update instance exclude state
    void update_instance_exclude_status(int obj_id, int instance_id, BoundingBoxf3* bounding_box = nullptr);

    //update object's index caused by original object deleted
    void update_object_index(int obj_idx_removed, int obj_idx_max);

    // set objects configs when enabling spiral vase mode.
    void set_vase_mode_related_object_config(int obj_id = -1);

    //whether it is empty
    bool empty() const { return obj_to_instance_set.empty(); }

    int printable_instance_size() const;

    //whether it is has printable instances
    bool has_printable_instances();
    bool is_all_instances_unprintable();

    //move instances to left or right PartPlate
    void move_instances_to(PartPlate& left_plate, PartPlate& right_plate, BoundingBoxf3* bounding_box = nullptr);

    /*rendering related functions*/
    const Pointfs& get_shape() const { return m_shape; }
    bool set_shape(const Pointfs& shape, const Pointfs& exclude_areas, const std::vector<Pointfs>& extruder_areas, const std::vector<double>& extruder_heights, Vec2d position, float height_to_lid, float height_to_rod);
    const std::vector<Pointfs>& get_extruder_areas() const { return m_extruder_areas; }
    const std::vector<double>& get_extruder_heights() const { return m_extruder_heights; }
    bool contains(const Vec3d& point) const;
    bool contains(const GLVolume& v) const;
    bool contains(const BoundingBoxf3& bb) const;
    bool intersects(const BoundingBoxf3& bb) const;
    // A belt printer with belt_printer_infinite_y: the plate is open along Y for the
    // containment tests (the drawn plate keeps its shape).
    bool belt_open_y() const;
    void open_belt_y(BoundingBoxf3 &box) const { if (this->belt_open_y()) { box.min.y() = -1e5; box.max.y() = 1e5; } }

    void render(const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, bool only_body = false, bool force_background_color = false, HeightLimitMode mode = HEIGHT_LIMIT_NONE, int hover_id = -1, bool render_cali = false, bool show_grid = true, bool hide_chrome = false, const ShadowRenderContext* shadow = nullptr);

    void set_selected();
    void set_unselected();
    void set_hover_id(int id) { m_hover_id = id; }
    const BoundingBoxf3& get_bounding_box(bool extended = false) const { return extended ? m_extended_bounding_box : m_bounding_box; }
    const BoundingBox get_bounding_box_crd();
    BoundingBoxf3 get_plate_box() {return get_build_volume();}
    // The volume to place objects in. With use_share it is bounded by the area every extruder
    // reaches, or by the whole plate when there is none.
    BoundingBoxf3 get_build_volume(bool use_share = false);
    // The area every extruder reaches, in scaled world coordinates: unlike the bounding box of
    // get_build_volume(true) it keeps the corners a non-rectangular bed does not have, and it is
    // empty when the extruder areas do not overlap.
    Polygon get_shared_printable_polygon() const;

    const std::vector<BoundingBoxf3>& get_exclude_areas() { return m_exclude_bounding_box; }


    /*status related functions*/
    //update status
    void update_states();

    //is locked or not
    const std::string& stage_id() const { return m_stage_id; }
    bool is_locked() const { return m_locked; }
    void lock(bool state) { m_locked = state; }

    //is a printable plate or not
    bool is_printable() const { return m_printable; }

    //can be sliced or not
    bool can_slice() const
    {
        return m_ready_for_slice && !m_apply_invalid;
    }
    // What (if anything) on this plate overlaps an IDEX/IQEX secondary or collision zone.
    // Reported as a cause rather than a bool so the caller can name the offender; the
    // message text lives at the Plater layer where it can be translated.
    enum class ImexPlacementViolation { None, Object, PrimeTower };
    ImexPlacementViolation imex_placement_violation();
    // True if the given hull (scaled, plate-list coords) overlaps a secondary zone or
    // collision strip. Shared by the object and prime-tower checks; overlap is
    // area-based, so a hull flush against a boundary is legal — see
    // imex_hull_violates_zones() in libslic3r/IMEXHelpers.hpp.
    bool imex_hull_violates(const Polygon& hull) const;
    // Footprint of the prime tower as the scene draws it, in scaled plate-list coords.
    // Empty when the plate has no tower.
    Polygon imex_wipe_tower_hull() const;
    // Returns the primary-zone bounding box in mm when an IDEX/IQEX parallel mode is active.
    // Empty (nullopt) when IDEX/IQEX is off or the mode is "primary" (full-bed).
    std::optional<BoundingBoxf> imex_primary_zone() { ensure_imex_zones(); return m_imex_primary_zone_box; }
    // Returns carriage collision strips (mm) for the current IDEX/IQEX mode.
    // Always call imex_primary_zone() first to ensure the cache is warm.
    const std::vector<BoundingBoxf3>& imex_collision_zones() const { return m_imex_collision_zones; }
    void update_slice_ready_status(bool ready_slice)
    {
        m_ready_for_slice = ready_slice;
    }

    //bedtype mismatch or not
    bool is_apply_result_invalid() const
    {
        return m_apply_invalid;
    }
    void update_apply_result_invalid(bool invalid)
    {
        m_apply_invalid = invalid;
    }

    //is slice result valid or not
    bool is_slice_result_valid() const
    {
        return m_slice_result_valid;
    }

    //is slice result ready for print
    bool is_slice_result_ready_for_print() const
    {
        bool result = m_slice_result_valid;
        if (result)
            result = m_gcode_result ?
			(!m_gcode_result->toolpath_outside && m_gcode_result->gcode_check_result.error_code == 0 && !m_gcode_result->filament_printable_reuslt.has_value()) :
			false;// && !m_gcode_result->conflict_result.has_value()  gcode conflict can also print
        return result;
    }

    // check whether plate's slice result valid for export to file
    bool is_slice_result_ready_for_export()
    {
        return is_slice_result_ready_for_print() && has_printable_instances();
    }

    //invalid sliced result
    void update_slice_result_valid_state(bool valid = false);

    void update_slicing_percent(float percent)
    {
        m_slice_percent = percent;
    }

    float get_slicing_percent() { return m_slice_percent; }

    /*slice related functions*/
    //update current slice context into backgroud slicing process
    void update_slice_context(BackgroundSlicingProcess& process);
    //return the fff print object
    Print* fff_print() { return m_print; }
    //return the slice result
    GCodeProcessorResult* get_slice_result() { return m_gcode_result; }

    std::string           get_tmp_gcode_path();
    std::string           get_temp_config_3mf_path();
    //this API should only be used for command line usage
    void set_tmp_gcode_path(std::string new_path)
    {
        m_tmp_gcode_path = new_path;
    }
    //load gcode from file
    int load_gcode_from_file(const std::string& filename);
    //load thumbnail data from file
    int load_thumbnail_data(std::string filename, ThumbnailData& thumb_data);
    //load pattern thumbnail data from file
    int load_pattern_thumbnail_data(std::string filename);
    //load pattern box data from file
    int load_pattern_box_data(std::string filename);

    std::vector<int> get_first_layer_print_sequence() const;
    std::vector<LayerPrintSequence> get_other_layers_print_sequence() const;
    void set_first_layer_print_sequence(const std::vector<int> &sorted_filaments);
    void set_other_layers_print_sequence(const std::vector<LayerPrintSequence>& layer_seq_list);
    void update_first_layer_print_sequence(size_t filament_nums);
    void update_first_layer_print_sequence_when_delete_filament(size_t filamen_id);

    void print() const;

    void on_extruder_count_changed(int extruder_count);
    void set_filament_count(int filament_count);
    void on_filament_added();
    void on_filament_deleted(int filament_count, int filament_id);

    friend class cereal::access;
    friend class UndoRedo::StackImpl;

    template<class Archive> void load(Archive& ar) {
        std::vector<std::pair<int, int>>	objects_and_instances;
        std::vector<std::pair<int, int>>	instances_outside;

        ar(m_plate_index, m_name, m_print_index, m_origin, m_width, m_depth, m_height, m_locked, m_selected, m_ready_for_slice, m_slice_result_valid, m_apply_invalid, m_printable, m_tmp_gcode_path, objects_and_instances, instances_outside, m_config, m_print_setup, m_has_workspace_position, m_workspace_position, m_stage_id);

        for (std::vector<std::pair<int, int>>::iterator it = objects_and_instances.begin(); it != objects_and_instances.end(); ++it)
            obj_to_instance_set.insert(std::pair(it->first, it->second));

        for (std::vector<std::pair<int, int>>::iterator it = instances_outside.begin(); it != instances_outside.end(); ++it)
            instance_outside_set.insert(std::pair(it->first, it->second));

        invalidate_exclusion_volume_preview();
    }
    template<class Archive> void save(Archive& ar) const {
        std::vector<std::pair<int, int>>	objects_and_instances;
        std::vector<std::pair<int, int>>	instances_outside;

        for (std::set<std::pair<int, int>>::iterator it = instance_outside_set.begin(); it != instance_outside_set.end(); ++it)
            instances_outside.emplace_back(it->first, it->second);

        for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
            objects_and_instances.emplace_back(it->first, it->second);

        ar(m_plate_index, m_name, m_print_index, m_origin, m_width, m_depth, m_height, m_locked, m_selected, m_ready_for_slice, m_slice_result_valid, m_apply_invalid, m_printable, m_tmp_gcode_path, objects_and_instances, instances_outside, m_config, m_print_setup, m_has_workspace_position, m_workspace_position, m_stage_id);
    }
    /*template<class Archive> void serialize(Archive& ar)
    {
        std::vector<std::pair<int, int>> objects_and_instances;
        for (std::set<std::pair<int, int>>::iterator it = obj_to_instance_set.begin(); it != obj_to_instance_set.end(); ++it)
            objects_and_instances.emplace_back(it->first, it->second);
        ar(m_plate_index, m_origin, m_width, m_depth, m_height, m_locked, m_ready_for_slice, m_printable, objects_and_instances);
    }*/
};

class PartPlateList : public ObjectBase
{
    Plater* m_plater; //Plater reference, not own it
    // Binds the preset bundle to the active plate; owned by the workspace, null without one.
    PlateEditingContext* m_editing {nullptr};
    Model* m_model; //Model reference, not own it
    PrinterTechnology  printer_technology;

    std::vector<PartPlate*> m_plate_list;
    // Orca: custom G-codes of plates removed by undo / redo, restored if the plate comes back.
    std::map<ObjectID, CustomGCode::Info> m_custom_gcodes_by_plate_id;
    std::map<int, PrintBase*> m_print_list;
    std::map<int, GCodeResult*> m_gcode_result_list;
    std::mutex m_plates_mutex;
    int m_plate_count;
    int m_plate_cols;
    int m_current_plate;
    int m_print_index;

    int m_plate_width;
    int m_plate_depth;
    double m_plate_height;

    float m_height_to_lid;
    float m_height_to_rod;
    PartPlate::HeightLimitMode m_height_limit_mode{PartPlate::HEIGHT_LIMIT_BOTH};

    PartPlate unprintable_plate;
    Pointfs m_shape;
    Pointfs m_exclude_areas;
    Pointfs m_wrapping_exclude_areas;
    std::vector<Pointfs> m_extruder_areas;
    std::vector<double> m_extruder_heights;
    BoundingBoxf3 m_bounding_box;
    bool m_intialized;
    bool m_independent_setups{false};
    std::vector<WorkspaceStage> m_stages;
    // The plates as the project's process settings see them.
    struct ProcessPlates final : ProcessSettingsPlates
    {
        PartPlateList& list;
        explicit ProcessPlates(PartPlateList& list) : list(list) {}
        int plate_count() const override { return int(list.m_plate_list.size()); }
        PlatePrintSetup& plate_setup(int plate) override { return list.m_plate_list.at(plate)->print_setup(); }
        const PlatePrintSetup& plate_setup(int plate) const override { return list.m_plate_list.at(plate)->print_setup(); }
        DynamicPrintConfig& plate_options(int plate) override { return *list.m_plate_list.at(plate)->config(); }
        const DynamicPrintConfig& plate_options(int plate) const override { return *list.m_plate_list.at(plate)->config(); }
        const std::string& plate_stage(int plate) const override { return list.m_plate_list.at(plate)->stage_id(); }
        const DynamicPrintConfig* process_preset(const std::string& name) const override;
        void invalidate_plate(int plate) override { list.m_plate_list.at(plate)->update_slice_result_valid_state(false); }
    } m_process_plates {*this};
    ProjectProcessSettings m_process {m_process_plates};
    // Stage frames held in place by the plate drag in progress; owned by its WorkspaceGesture.
    const std::map<std::string, BoundingBoxf>* m_pinned_stage_frames {nullptr};
    std::vector<ObjectID> m_workspace_selection;
    bool m_workspace_selection_explicit {false};
    // Parsed production record for the plate labels, refreshed only when it changes.
    std::string m_production_record;
    std::unordered_set<std::string> m_production_ready_keys;
    bool m_production_record_valid {false};
    void reset_production_ready_keys();
    // The first layout change fixes every bed's absolute position so later
    // additions, removals and moves cannot reflow the existing plates.
    void freeze_workspace_positions();
    // Each plate's setup keeps only its own prime tower position, which
    // renumbering plates leaves unchanged.
    void keep_tower_positions();
    void workspace_layout_changed(bool beds_moved);
    std::vector<WorkspacePlateBounds> workspace_plate_bounds() const;
    std::vector<WorkspaceStage>::iterator find_stage(const std::string& id);
    // A layout proposal that moves beds, accepted only when each moved plate has a usable bed of its own.
    std::optional<WorkspaceOrigins> accept_bed_moves(std::optional<WorkspaceOrigins> origins) const;
    // Moves, reshapes and invalidates each plate at its new origin, after fixing the free layout.
    void apply_plate_origins(const WorkspaceOrigins& origins);
    bool move_stage_internal(const std::string& id, const Vec2d& position, bool keep_separation);
    // Gesture cancellation may restore a pre-existing overlapping stage position.
    bool restore_stage_position(const std::string& id, const Vec2d& position);
    // Gesture cancellation restores the original relative frame, including auto sizing.
    bool restore_stage_frame(const std::string& id, const BoundingBoxf& frame);
    friend class WorkspaceGesture;
    std::string m_logo_texture_filename;
    GLTexture m_logo_texture;
    GLTexture m_del_texture;
    GLTexture m_del_hovered_texture;
    GLTexture m_move_front_hovered_texture;
    GLTexture m_move_front_texture;
    GLTexture m_plate_drag_texture;
    GLTexture m_plate_drag_hovered_texture;
    GLTexture m_plate_drag_locked_texture;
    GLTexture m_arrange_texture;
    GLTexture m_arrange_hovered_texture;
    GLTexture m_orient_texture;
    GLTexture m_orient_hovered_texture;
    GLTexture m_locked_texture;
    GLTexture m_locked_hovered_texture;
    GLTexture m_lockopen_texture;
    GLTexture m_lockopen_hovered_texture;
    GLTexture m_plate_settings_texture;
    GLTexture m_plate_settings_changed_texture;
    GLTexture m_plate_settings_hovered_texture;
    GLTexture m_plate_settings_changed_hovered_texture;
    GLTexture m_plate_set_filament_map_texture;
    GLTexture m_plate_set_filament_map_hovered_texture;
    GLTexture m_plate_name_edit_texture;
    GLTexture m_plate_name_edit_hovered_texture;
    std::array<GLTexture, 4> m_imex_mode_textures;          // indexed by ImexModeKind
    std::array<GLTexture, 4> m_imex_mode_hovered_textures;
    GLTexture m_imex_warn_texture;  // warning badge for IMEX + multi-material conflict
    GLTexture m_idx_textures[max_project_plates];
    // set render option
    bool render_bedtype_logo = true;
    bool render_plate_settings = true;
    bool render_cali_logo = true;
    // Tooltip of the plate icon the last scene pass drew hovered; the canvas overlay shows it.
    std::string m_hover_tooltip;

    bool m_is_dark = false;
    bool m_icon_textures_dark = false;

    int m_filament_count = 1;

    void init();
    //compute the origin for printable plate with index i
    Vec3d compute_origin(int index, int column_count);
    //compute the origin for unprintable plate
    Vec3d compute_origin_for_unprintable();
    //compute shape position
    Vec2d compute_shape_position(int index, int cols);
    //generate icon textures
    void generate_icon_textures();
    void release_icon_textures();

    friend class cereal::access;
    friend class UndoRedo::StackImpl;
    friend class PartPlate;

public:
    void set_default_wipe_tower_pos_for_plate(int plate_idx, bool init_pos = false);
    class BedTextureInfo {
    public:
        class TexturePart {
        public:
            // position
            float x;
            float y;
            float w;
            float h;
            std::string filename;
            GLTexture* texture { nullptr };
            Vec2d offset;
            GLModel* buffer { nullptr };
            TexturePart(float xx, float yy, float ww, float hh, std::string file){
                x = xx; y = yy;
                w = ww; h = hh;
                filename = file;
                texture = nullptr;
                buffer = nullptr;
                offset = Vec2d(0, 0);
            }

            void update_pos(float xx, float yy, float ww, float hh) {
                x = xx;
                y = yy;
                w = ww;
                h = hh;
            }
            void update_file(std::string file) {
                filename = file;
            }

            void update_buffer();
            void reset();
        };
        std::vector<TexturePart> parts;
        void                     reset();
    };

    static constexpr unsigned int MAX_PLATES_COUNT = max_project_plates;
    static GLTexture bed_textures[(unsigned int)btCount];
    static bool is_load_bedtype_textures;
    static bool is_load_cali_texture;
    static bool is_load_extruder_only_area_textures;

    PartPlateList(int width, int depth, double height, Plater* platerObj, Model* modelObj, PrinterTechnology tech = ptFFF);
    PartPlateList(Plater* platerObj, Model* modelObj, PrinterTechnology tech = ptFFF);
    ~PartPlateList();

    //this may be happened after machine changed
    void reset_size(int width, int depth, double height, bool reload_objects = true, bool update_shapes = false);
    //clear all the instances in the plate, but keep the plates
    void clear(bool delete_plates = false, bool release_print_list = false, bool except_locked = false, int plate_index = -1);
    //clear all the instances in the plate, and delete the plates, only keep the first default plate
    void reset(bool do_init);
    //compute the origin for printable plate with index i using new width
    Vec3d compute_origin_using_new_size(int i, int new_width, int new_depth);

    //reset partplate to init states
    void reinit();

    //get the plate stride
    double plate_stride_x();
    double plate_stride_y();
    void get_plate_size(int& width, int& depth, double& height) {
        width = m_plate_width;
        depth = m_plate_depth;
        height = m_plate_height;
    }

    // Pantheon: update plates after moving plate to the front
    void update_plates();
    void invalidate_exclusion_volume_previews();
    void render_exclusion_volume_intersections(const Transform3d &view_matrix, const Transform3d &projection_matrix);

    /*basic plate operations*/
    //create an empty plate and return its index
    int create_plate(bool adjust_position = true);

    // duplicate plate
    int duplicate_plate(int index);

    //destroy print which has the index of print_index
    int destroy_print(int print_index);

    //delete a plate by index
    int delete_plate(int index);

    //delete a plate by pointer
    //int delete_plate(PartPlate* plate);
    void delete_selected_plate();

    bool check_all_plate_local_bed_type(const std::vector<BedType>& cur_bed_types);
    //get a plate pointer by index
    PartPlate* get_plate(int index);

    void get_height_limits(float& height_to_lid, float& height_to_rod)
    {
        height_to_lid = m_height_to_lid;
        height_to_rod = m_height_to_rod;
    }

    void set_height_limits_mode(PartPlate::HeightLimitMode mode)
    {
        m_height_limit_mode = mode;
    }

    int get_curr_plate_index() const { return m_current_plate; }
    // Ascending indices of empty, unlocked plates; leaves one selected plate if all are empty.
    std::vector<int> empty_plate_indices_to_remove() const;
    bool move_plate(int index, const Vec2d& position);
    // First free origin in a stage's grid for a new plate copying the current
    // plate's bed, or nothing when every candidate is blocked.
    std::optional<Vec2d> new_stage_plate_position(const Vec2d& anchor) const;
    // Proposed origins for movable ungrouped plates, excluding plates that an
    // optimization preview will remove. Empty when there is nothing to arrange
    // or a safe layout cannot be computed.
    WorkspaceOrigins workspace_arrangement(const std::vector<int>& removed = {}) const;
    bool arrange_workspace_plates();
    bool can_move_plates(const std::vector<int>& indices, const Vec2d& delta) const;
    bool move_plates(const std::vector<int>& indices, const Vec2d& delta);
    std::vector<int> workspace_selection() const;
    bool is_workspace_selected(int index) const;
    // False once the explicit selection holds no plate; the active plate then keeps its cue.
    bool has_workspace_selection() const;
    void select_workspace_plate(int index, bool toggle = false);
    void clear_workspace_selection();
    // Layout edits wait for slicing, which reads every plate's workspace coordinates.
    bool workspace_busy() const;
    // Footprints and stages as they stand, including frames pinned by a plate drag.
    WorkspaceLayout workspace_layout() const;
    const std::vector<WorkspaceStage>& stages() const { return m_stages; }
    // Every plate's process settings and the project's catalog of shared settings.
    ProjectProcessSettings& process() { return m_process; }
    const ProjectProcessSettings& process() const { return m_process; }
    std::string create_stage(const std::string& name, const Vec2d& position, int member_index = -1,
                             const std::string& id_prefix = {});
    bool rename_stage(const std::string& id, const std::string& name);
    bool remove_stage(const std::string& id);
    bool can_set_plate_stage(int index, const std::string& id) const;
    bool set_plate_stage(int index, const std::string& id);
    bool can_set_plates_stage(const std::vector<int>& indices, const std::string& id) const;
    bool set_plates_stage(const std::vector<int>& indices, const std::string& id);
    // position is the stage anchor; all members retain their bed-relative placement.
    bool move_stage(const std::string& id, const Vec2d& position);
    bool can_move_stage(const std::string& id, const Vec2d& position) const;
    BoundingBoxf stage_bounds(const std::string& id) const;
    BoundingBoxf stage_minimum_bounds(const std::string& id) const;
    bool can_resize_stage(const std::string& id, const BoundingBoxf& bounds) const;
    bool resize_stage(const std::string& id, const BoundingBoxf& bounds);
    bool independent_setups() const { return m_independent_setups; }
    struct ProductionCompletion {
        std::set<int> plates;
        std::set<std::string> stages;
    };
    // Uses the project's record unless Production has a newer journal revision.
    ProductionCompletion production_completion(const std::string* record = nullptr);
    void enable_independent_setups();
    void set_editing_context(PlateEditingContext* editing) { m_editing = editing; }
    PartPlate* get_curr_plate() { return m_plate_list[m_current_plate]; }
    const PartPlate* get_curr_plate() const { return m_plate_list[m_current_plate]; }

    std::vector<PartPlate*>& get_plate_list() { return m_plate_list; };

    PartPlate* get_selected_plate();

    std::vector<PartPlate*> get_nonempty_plate_list();

    std::vector<const GCodeProcessorResult*> get_nonempty_plates_slice_results();

    //compute the origin for printable plate with index i
    Vec3d get_current_plate_origin() { return compute_origin(m_current_plate, m_plate_cols); }
    Vec2d get_current_shape_position() { return compute_shape_position(m_current_plate, m_plate_cols); }
    Pointfs get_exclude_area() { return m_exclude_areas; }
    Pointfs get_wrapping_exclude_area() const { return m_wrapping_exclude_areas; }

    std::set<int> get_extruders(bool conside_custom_gcode = false) const;

    //select plate
    // discard_live_setup: the editing context belonged to a plate that no longer
    // exists, so load the selected plate's setup without capturing into it.
    int select_plate(int index, bool discard_live_setup = false);

    //get the plate counts, not including the invalid plate
    int get_plate_count() const;

    // Invalidate every plate's IMEX ghost cache. Use after any batch mutation
    // (selection commits, undo/redo) that can move objects between plates or
    // change per-instance transforms without flowing through set_imex_*.
    void invalidate_all_imex_ghosts();

    //update the plate cols due to plate count change
    void update_plate_cols();

    void update_all_plates_pos_and_size(bool adjust_position = true, bool with_unprintable_move = true, bool switch_plate_type = false, bool do_clear = true);

    //get the plate cols
    int get_plate_cols() { return m_plate_cols; }

    //move the plate to position index
    int move_plate_to_index(int old_index, int new_index);
    // Orca: custom G-codes are keyed by plate index; re-key them by plate ID after plates are reordered.
    std::vector<ObjectID> get_plate_ids() const;
    void remap_custom_gcodes(const std::vector<ObjectID>& plate_ids_before);

    //lock plate
    int lock_plate(int index, bool state);

    //is locked
    bool is_locked(int index) { return m_plate_list[index]->is_locked();}

    //find plate by print index, return -1 if not found
    int find_plate_by_print_index(int index);

    /*instance related operations*/
    //find instance in which plate, return -1 when not found
    //this function only judges whether it is intersect with plate
    int find_instance(int obj_id, int instance_id);
    int find_instance(BoundingBoxf3& bounding_box);

    //find instance belongs to which plate
    //this function not only judges whether it is intersect with plate, but also judges whether it is fully included in plate
    //returns -1 when can not find any plate
    int find_instance_belongs(int obj_id, int instance_id);

    //notify instance's update, need to refresh the instance in plates
    int notify_instance_update(int obj_id, int instance_id, bool is_new = false);

    //notify instance is removed
    int notify_instance_removed(int obj_id, int instance_id);

    //add instance to special plate, need to remove from the original plate
    int add_to_plate(int obj_id, int instance_id, int plate_id);

    //reload all objects
    int reload_all_objects(bool except_locked = false, int plate_index = -1, bool preserve_slice_results = false);

    //reload objects for newly created plate
    int construct_objects_list_for_new_plate(int plate_index);

    /* arrangement related functions */
    //compute the plate index
    int compute_plate_index(arrangement::ArrangePolygon& arrange_polygon);
    //preprocess an arrangement::ArrangePolygon, return true if it is in a locked plate
    bool preprocess_arrange_polygon(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected);
    bool preprocess_arrange_polygon_other_locked(int obj_index, int instance_index, arrangement::ArrangePolygon& arrange_polygon, bool selected);
    bool preprocess_exclude_areas(arrangement::ArrangePolygons &unselected, const DynamicPrintConfig &config,
                                  bool enable_wrapping_detect, int num_plates = 16, float inflation = 0);
    bool preprocess_nonprefered_areas(arrangement::ArrangePolygons& regions, int num_plates = 1, float inflation=0);

    void postprocess_bed_index_for_selected(arrangement::ArrangePolygon& arrange_polygon);
    void postprocess_bed_index_for_unselected(arrangement::ArrangePolygon& arrange_polygon);
    void postprocess_bed_index_for_current_plate(arrangement::ArrangePolygon& arrange_polygon);

    //postprocess an arrangement:;ArrangePolygon
    void postprocess_arrange_polygon(arrangement::ArrangePolygon& arrange_polygon, bool selected);

    /*rendering related functions*/
    void on_change_color_mode(bool is_dark) { m_is_dark = is_dark; }
    void render(const Transform3d& view_matrix, const Transform3d& projection_matrix, bool bottom, bool only_current = false, bool only_body = false, int hover_id = -1, bool render_cali = false, bool show_grid = true, bool hide_chrome = false, const ShadowRenderContext* shadow = nullptr, bool hide_inactive = false);
    void set_render_option(bool bedtype_texture, bool plate_settings);
    void set_render_cali(bool value = true) { render_cali_logo = value; }
    void render_hover_tooltip() const;
    void clear_hover_tooltip() { m_hover_tooltip.clear(); }
    void register_raycasters_for_picking(GLCanvas3D& canvas)
    {
        for (auto plate : m_plate_list)
            plate->register_raycasters_for_picking(canvas);
    }
    BoundingBoxf3& get_bounding_box() { return m_bounding_box; }
    //int select_plate_by_hover_id(int hover_id);
    int select_plate_by_obj(int obj_index, int instance_index);
    void calc_bounding_boxes();
    void select_plate_view();
    bool set_shapes(const Pointfs              &shape,
                    const Pointfs              &exclude_areas,
                    const Pointfs              &wrapping_exclude_areas,
                    const std::vector<Pointfs> &extruder_areas,
                    const std::vector<double>  &extruder_heights,
                    const std::string          &custom_texture,
                    float                       height_to_lid,
                    float                       height_to_rod);
    void set_hover_id(int id);
    void reset_hover_id();
    bool intersects(const BoundingBoxf3 &bb);
    bool contains(const BoundingBoxf3 &bb);

    const std::string &get_logo_texture_filename() { return m_logo_texture_filename; }
    void               update_logo_texture_filename(const std::string &texture_filename);
    /*slice related functions*/
    //update current slice context into backgroud slicing process
    void update_slice_context_to_current_plate(BackgroundSlicingProcess& process);
    //return the current fff print object
    Print& get_current_fff_print() const;
    //return the slice result
    GCodeProcessorResult* get_current_slice_result() const;
    //will create a plate and load gcode, return the plate index
    int create_plate_from_gcode_file(const std::string& filename);

    //invalid all the plater's slice result
    void invalid_all_slice_result();
    //set current plater's slice result to valid
    void update_current_slice_result_state(bool valid) { m_plate_list[m_current_plate]->update_slice_result_valid_state(valid); }
    //is slice result valid or not
    bool is_all_slice_results_valid() const;
    bool is_all_slice_results_ready_for_print() const;
    bool is_all_plates_ready_for_slice() const;
    bool is_all_slice_result_ready_for_export() const;
    void print() const;

    //get the all the sliced result
    // Porca: `sources` records the settings each valid result was produced from.
    void get_sliced_result(std::vector<bool>& sliced_result, std::vector<std::string>& gcode_paths, PlateSliceSources& sources);
    //retruct plates structures after de-serialize
    int rebuild_plates_after_deserialize(std::vector<bool>& previous_sliced_result, std::vector<std::string>& previous_gcode_paths,
                                         const PlateSliceSources& previous_sources);

    //retruct plates structures after auto-arrangement
    int rebuild_plates_after_arrangement(bool recycle_plates = true, bool except_locked = false, int plate_index = -1);

    /* load/store releted functions, with_gcode = true and plate_idx = -1, export all gcode
    * if with_gcode = true and specify plate_idx, export plate_idx gcode only
    */
    int store_to_3mf_structure(PlateDataPtrs& plate_data_list, bool with_slice_info = true, int plate_idx = -1, bool with_statistics = false);
    int load_from_3mf_structure(PlateDataPtrs& plate_data_list, int filament_count = 1);
    // Incoming positions and setup have been validated on an isolated model.
    // Existing jobs, their slice results and the active editing setup stay owned here.
    void append_project_plates(const Model& incoming, const std::vector<PlateData>& plates);
    //load gcode files
    int load_gcode_files();

    template<class Archive> void serialize(Archive& ar)
    {
        //ar(cereal::base_class<ObjectBase>(this));
        //Cancel undo/redo for m_shape ,Because the printing area of different models is different, currently if the grid changes, it cannot correspond to the model on the left ui
        ar(m_plate_width, m_plate_depth, m_plate_height, m_height_to_lid, m_height_to_rod, m_height_limit_mode, m_plate_count, m_current_plate, m_plate_list, unprintable_plate, m_independent_setups, m_stages, m_process);
        //ar(m_plate_width, m_plate_depth, m_plate_height, m_plate_count, m_current_plate);
    }
    struct Rect
    {
        int x;
        int y;
        int w;
        int h;
    };
    bool calc_extruder_only_area(Rect &left_only_rect, Rect &right_only_rect);
    void init_bed_type_info();
    bool init_extruder_only_area_info();
    // Each load_*_textures() loads whatever of its set is not loaded yet; each load_next_*()
    // loads one texture and returns false once none remain.
    void load_bedtype_textures();
    bool load_next_bedtype_texture();
    void load_extruder_only_area_textures();
    bool load_next_extruder_only_area_texture();
    // Starts loading the printer's logo texture, or sends the levels compressed since; false when
    // there is no logo to draw.
    bool load_logo_texture();

    void show_cali_texture(bool show = true);
    void init_cali_texture_info();
    void load_cali_textures();
    bool load_next_cali_texture();
    bool icon_textures_loaded() const { return m_del_texture.get_id() != 0 && m_icon_textures_dark == m_is_dark; }
    void load_icon_textures();
    // Loads the next bed-type, calibration or extruder-area texture, or the logo, which rendering
    // otherwise loads on first use; false once none remain.
    bool load_next_plate_texture();

    void on_extruder_count_changed(int extruder_count);
    // Re-position the IMEX mode icon on all plates without a full shape rebuild.
    void refresh_imex_icons();

    void set_filament_count(int filament_count);
    void on_filament_deleted(int filament_count, int filament_id);
    void on_filament_added(int filament_count);

    std::map<int, bool> m_allow_bed_type_in_double_nozzle;
    BedTextureInfo bed_texture_info[btCount];
    BedTextureInfo cali_texture_info;
    BedTextureInfo extruder_only_area_info[(unsigned char) Slic3r::ExtruderOnlyAreaType::btAreaCount];

private:
    // The next part to load in each texture set, counted across the set's parts in order; reset
    // with the set's is_load_* flag.
    size_t m_next_bedtype_texture{ 0 };
    size_t m_next_cali_texture{ 0 };
    size_t m_next_extruder_only_area_texture{ 0 };
};

} // namespace GUI
} // namespace Slic3r

namespace cereal
{
    template <class Archive> struct specialize<Archive, Slic3r::GUI::PartPlate, cereal::specialization::member_load_save> {};
}
#endif //__part_plate_hpp_
