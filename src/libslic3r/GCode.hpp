#ifndef slic3r_GCode_hpp_
#define slic3r_GCode_hpp_

#include "ExtrusionEntity.hpp"
#include "MultiNozzleUtils.hpp"
#include "Polygon.hpp"
#include "Config.hpp"
#include "Print.hpp"
#include "libslic3r.h"
#include "GCodeWriter.hpp"
#include "GCode/BeltKinematics.hpp"
#include "Layer.hpp"
#include "Point.hpp"
#include "PlaceholderParser.hpp"
#include "PrintConfig.hpp"
#include "GCode/AvoidCrossingPerimeters.hpp"
#include "GCode/CoolingBuffer.hpp"
#include "GCode/ExclusionVolumeTravelAvoidance.hpp"
#include "GCode/FanMover.hpp"
#include "GCode/RetractWhenCrossingPerimeters.hpp"
#include "GCode/SpiralVase.hpp"
#include "GCode/ToolOrdering.hpp"
#include "GCode/WipeTower.hpp"
#include "GCode/SeamPlacer.hpp"
#include "GCode/SpareBlocks.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "GCodeReader.hpp"
#include "GCode/ThumbnailData.hpp"
#include "libslic3r/ObjectID.hpp"
#include "GCode/ExtrusionProcessor.hpp"

#include "GCode/PressureEqualizer.hpp"
#include "GCode/SmallAreaInfillFlowCompensator.hpp"
// ORCA: post processor below used for Dynamic Pressure advance
#include "GCode/AdaptivePAProcessor.hpp"

#include "GCode/TimelapsePosPicker.hpp"
#include "libslic3r_version.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <cstdio>
#include <array>
#include <cstdlib>
#include <memory>
#include <map>
#include <unordered_map>
#include <optional>
#include <set>
#include <string>
#include <cfloat>
#include <vector>
#include <utility>
#include <cmath>
#include "BoundingBox.hpp"
#include "Polyline.hpp"
#include "BeltBrim.hpp"

namespace Slic3r { class ExtrusionEntityCollection; }

namespace Slic3r {

// Forward declarations.
class GCode;
class PurgeTower;
struct WipeInwardSupport;

namespace CustomGCode{ struct Item; }
struct PrintInstance;
class ConstPrintObjectPtrsAdaptor;

class OozePrevention {
public:
    bool enable;

    OozePrevention() : enable(false) {}
    std::string pre_toolchange(GCode &gcodegen);
    std::string post_toolchange(GCode &gcodegen);

private:
    int _get_temp(const GCode &gcodegen) const;
};

class Wipe {
public:
    bool enable;
    Polyline path;

    // Orca: retraction portions emitted before, during, and after the wipe move.
    struct RetractionValues{
        double retraction_length_before_wipe = 0.;
        double retraction_length_during_wipe = 0.;
        double retraction_length_after_wipe  = 0.;
    };

    Wipe() : enable(false) {}
    bool has_path() const { return !this->path.points.empty(); }
    void reset_path() { this->path = Polyline(); }
    std::string wipe(GCode &gcodegen, double length, bool toolchange = false, bool is_last = false);

    // Orca: calculate the retraction portions that can be emitted at wipe speed.
    RetractionValues calculateWipeRetractionLengths(GCode& gcodegen, bool toolchange);
    // Orca: rebuild the stored path while deduplicating shared path boundaries.
    void update_path(const ExtrusionPaths &paths, bool reverse = false);
};

class WipeTowerIntegration {
public:
    WipeTowerIntegration(
        const PrintConfig                                           &print_config,
        // BBS: add partplate logic
        const int                                                    plate_idx,
        const Vec3d                                                  plate_origin,
        const std::vector<WipeTower::ToolChangeResult>              &priming,
        const std::vector<std::vector<WipeTower::ToolChangeResult>> &tool_changes,
        const WipeTower::ToolChangeResult                           &final_purge,
        const std::vector<unsigned int>                             &slice_used_filaments) :
        m_left(/*float(print_config.wipe_tower_x.value)*/ 0.f),
        m_right(float(/*print_config.wipe_tower_x.value +*/ print_config.prime_tower_width.value)),
        m_wipe_tower_pos(float(print_config.wipe_tower_x.get_at(plate_idx)), float(print_config.wipe_tower_y.get_at(plate_idx))),
        m_wipe_tower_rotation(float(print_config.wipe_tower_rotation_angle)),
        m_priming(priming),
        m_tool_changes(tool_changes),
        m_final_purge(final_purge),
        m_layer_idx(-1),
        m_tool_change_idx(0),
        m_plate_origin(plate_origin),
        m_single_extruder_multi_material(print_config.single_extruder_multi_material),
        m_enable_timelapse_print(print_config.timelapse_type.value == TimelapseType::tlSmooth),
        m_enable_wrapping_detection(print_config.enable_wrapping_detection && (print_config.wrapping_exclude_area.values.size() > 2) && (slice_used_filaments.size() <= 1)),
        m_is_first_print(true),
        m_print_config(&print_config),
        m_last_wipe_tower_print_z(print_config.z_offset.value),
        m_sparse_layers_skipped(wipe_tower_sparse_layers_skipped(print_config))
    {
        // Precomputed rather than accumulated while emitting, so that the clearance validator and
        // the emitter cannot disagree about where the compacted tower sits on any given layer.
        m_compacted_tower_base_z = float(print_config.z_offset.value);
        if (m_sparse_layers_skipped)
            m_compacted_tower_z = compute_compacted_wipe_tower_z(tool_changes, m_compacted_tower_base_z);
        // initialize with the extruder offset of master extruder id
        m_extruder_offsets.resize(print_config.filament_map.size(), print_config.extruder_offset.get_at(print_config.master_extruder_id.value - 1));
        const auto& filament_map = print_config.filament_map.values; // 1 based idx
        for (size_t idx = 0; idx < filament_map.size(); ++idx)
            m_extruder_offsets[idx] = print_config.extruder_offset.get_at(filament_map[idx] - 1);
    }

    std::string prime(GCode &gcodegen);
    // Print z of the first layer the compacted tower really prints, 0 when the tower is not compacted.
    double compacted_tower_base_z() const;
    void next_layer() { ++ m_layer_idx; m_tool_change_idx = 0; m_layer_joined = false; }
    // The next object layer joined the current tower layer, so its purges print down at that layer's z.
    void join_layer() { m_layer_joined = true; }
    // Multi-diameter mode: the tower printed nothing at this layer, it is part of a slab printed above.
    bool layer_without_tower() const {
        return m_print_config->multi_nozzle_diameter_mode.value && m_layer_idx >= 0 &&
               m_layer_idx < (int) m_tool_changes.size() && m_tool_changes[m_layer_idx].empty();
    }
    std::string tool_change(GCode &gcodegen, int extruder_id, bool finish_layer);
    bool is_empty_wipe_tower_gcode(GCode &gcodegen, int extruder_id, bool finish_layer);
    std::string finalize(GCode &gcodegen);
    std::vector<float> used_filament_length() const;

    bool is_first_print() const { return m_is_first_print;}
    void set_is_first_print(bool is) { m_is_first_print = is; }

    bool enable_timelapse_print() const { return m_enable_timelapse_print; }
    void set_wipe_tower_depth(float depth) { m_wipe_tower_depth = depth; }
    void set_wipe_tower_bbx(const BoundingBoxf & bbx) { m_wipe_tower_bbx = bbx; }
    void set_rib_offset(const Vec2f &rib_offset) { m_rib_offset = rib_offset; }

private:
    WipeTowerIntegration& operator=(const WipeTowerIntegration&);
    std::string append_tcr(GCode &gcodegen, const WipeTower::ToolChangeResult &tcr, int new_extruder_id, double z = -1.) const;
    Polyline generate_path_to_wipe_tower(const Point &start_pos, const Point &end_pos, const BoundingBox &avoid_polygon, const Polygons &bed_polygons) const;
    std::string append_tcr2(GCode &gcodegen, const WipeTower::ToolChangeResult &tcr, int new_extruder_id,
                           double z = -1., std::optional<double> object_z = std::nullopt) const;
    std::string travel_to_tower_gap(GCode &gcodegen, const Point &route_start, const Point &start_wipe_pos) const;
    Vec2f transform_wt2_pt(const Vec2f &pt) const;
    // The current tower layer's z in the G-code frame, where a joined layer prints its purges.
    double joined_tower_z() const { return m_tool_changes[m_layer_idx].front().print_z + m_print_config->z_offset.value; }
    Polygons shared_printable_area(GCode &gcodegen) const;

    // Postprocesses gcode: rotates and moves G1 extrusions and returns result
    std::string post_process_wipe_tower_moves(const WipeTower::ToolChangeResult& tcr, const Vec2f& translation, float angle) const;
    // Left / right edges of the wipe tower, for the planning of wipe moves.
    const float                                                  m_left;
    const float                                                  m_right;
    const Vec2f                                                  m_wipe_tower_pos;
    const float                                                  m_wipe_tower_rotation;
    std::vector<Vec2d>                                           m_extruder_offsets;

    // Reference to cached values at the Printer class.
    const std::vector<WipeTower::ToolChangeResult>              &m_priming;
    const std::vector<std::vector<WipeTower::ToolChangeResult>> &m_tool_changes;
    const WipeTower::ToolChangeResult                           &m_final_purge;
    // Current layer index.
    int                                                          m_layer_idx;
    int                                                          m_tool_change_idx;
    double                                                       m_last_wipe_tower_print_z;
    bool                                                         m_layer_joined = false;
    mutable double m_highest_tool_column_z = 0.;

    // BBS
    Vec3d                                                        m_plate_origin;
    bool                                                         m_single_extruder_multi_material;
    bool                                                         m_enable_timelapse_print;
    bool                                                         m_enable_wrapping_detection;
    bool                                                         m_is_first_print;
    const PrintConfig *                                          m_print_config;
    float                                                        m_wipe_tower_depth;
    BoundingBoxf                                                 m_wipe_tower_bbx;
    Vec2f                                                        m_rib_offset{Vec2f(0, 0)};
    // wipe_tower_no_sparse_layers, as answered by the shared compaction rule rather than by the raw
    // option: smooth timelapse and wrapping detection keep a tower on every layer regardless.
    const bool                                                   m_sparse_layers_skipped;
    // Print z of the compacted tower per planned layer. Empty when the tower is not compacted.
    std::vector<float>                                           m_compacted_tower_z;
    float                                                        m_compacted_tower_base_z = 0.f;
};

class ColorPrintColors
{
    static const std::vector<std::string> Colors;
public:
    static const std::vector<std::string>& get() { return Colors; }
};

struct SpiralVaseLayerParams
{
    bool  smooth_spiral            { false };
    float max_xy_smoothing         { 0.f };
    float starting_flow_ratio      { 0.f };
    float finishing_flow_ratio     { 0.f };
    bool  filter_short_extrusions  { false };
};

struct LayerResult {
    std::string gcode;
    size_t      layer_id;
    // Is spiral vase post processing enabled for this layer?
    bool        spiral_vase_enable { false };
    // Should the cooling buffer content be flushed at the end of this layer?
    bool        cooling_buffer_flush { false };
	// Is indicating if this LayerResult should be processed, or it is just inserted artificial LayerResult.
    // It is used for the pressure equalizer because it needs to buffer one layer back.
    bool        nop_layer_result { false };
    SpiralVaseLayerParams spiral_params;
    // Last layer of a spiral vase height-range zone (flow ramp-out), not necessarily the object's last layer.
    bool        spiral_vase_zone_last { false };

    static LayerResult make_nop_layer_result() { return {"", std::numeric_limits<size_t>::max(), false, false, true}; }
};

// The exclude-object label for one instance, with the characters Klipper cannot parse replaced.
// GCode::instance_name() caches the result per instance.
std::string get_instance_name(const PrintObject *object, size_t inst_id);

class GCode {

public:
    GCode() :
    	m_origin(Vec2d::Zero()),
        m_enable_loop_clipping(true),
        m_resonance_avoidance(true),
        m_enable_cooling_markers(false),
        m_enable_extrusion_role_markers(false),
        m_last_processor_extrusion_role(erNone),
        m_layer_count(0),
        m_layer_index(-1),
        m_layer(nullptr),
        m_object_layer_over_raft(false),
        //m_volumetric_speed(0),
        m_last_pos_defined(false),
        m_last_extrusion_role(erNone),
        m_last_notgapfill_extrusion_role(erNone),
        m_last_width(0.0f),
        m_last_overhang_percentage(0.0f),
#if ENABLE_GCODE_VIEWER_DATA_CHECKING
        m_last_mm3_per_mm(0.0),
#endif // ENABLE_GCODE_VIEWER_DATA_CHECKING
        m_brim_done(false),
        m_second_layer_things_done(false),
        m_last_obj_copy(nullptr, Point(std::numeric_limits<coord_t>::max(), std::numeric_limits<coord_t>::max())),
        // BBS
        m_toolchange_count(0),
        m_nominal_z(0.)
        {}
    virtual ~GCode() = default;

public:
    // throws std::runtime_exception on error,
    // throws CanceledException through print->throw_if_canceled().
    void            do_export(Print* print, const char* path, GCodeProcessorResult* result = nullptr, ThumbnailsGeneratorCallback thumbnail_cb = nullptr);
    void            export_layer_filaments(GCodeProcessorResult* result);
    //BBS: set offset for gcode writer
    void set_gcode_offset(double x, double y) { m_writer.set_xy_offset(x, y); m_processor.set_xy_offset(x, y);}
    // IMEX firmware-managed slice: writer offset is augmented by the IMEX shift so the
    // emitted gcode is centered at bed origin (firmware fans copies/mirrors out from there).
    // Processor offset stays at plate_origin only so the gcode-preview visualizer renders
    // the centered toolpath at bed center, not at the prepare-view zone placement. When
    // imex_x/imex_y are zero this is byte-identical to set_gcode_offset(x, y).
    void set_gcode_offset_with_imex_shift(double x, double y, double imex_x, double imex_y) {
        m_writer.set_xy_offset(x + imex_x, y + imex_y);
        m_processor.set_xy_offset(x, y);
    }

    // Exported for the helper classes (OozePrevention, Wipe) and for the Perl binding for unit tests.
    const Vec2d&    origin() const { return m_origin; }
    void            set_origin(const Vec2d &pointf);
    void            set_origin(const coordf_t x, const coordf_t y) { this->set_origin(Vec2d(x, y)); }
    Point           last_pos() const { return m_last_pos.to_point(); }
    Vec2d           point_to_gcode(const Point &point) const;
    Vec3d                    point_to_gcode(const Point3& point) const;
    Point           gcode_to_point(const Vec2d &point) const;
    Vec2d point_to_gcode_quantized(const Point& point) const;
    Vec3d                    point_to_gcode_quantized(const Point3& point) const;
    const FullPrintConfig &config() const { return m_config; }
    const Layer*    layer() const { return m_layer; }
    GCodeWriter&    writer() { return m_writer; }
    const GCodeWriter& writer() const { return m_writer; }
    PlaceholderParser& placeholder_parser() { return m_placeholder_parser_integration.parser; }
    const PlaceholderParser& placeholder_parser() const { return m_placeholder_parser_integration.parser; }
    // Process a template through the placeholder parser, collect error messages to be reported
    // inside the generated string and after the G-code export finishes.
    std::string     placeholder_parser_process(const std::string &name, const std::string &templ, unsigned int current_filament_id, const DynamicConfig *config_override = nullptr);
    bool            enable_cooling_markers() const { return m_enable_cooling_markers; }
    std::string     extrusion_role_to_string_for_parser(const ExtrusionRole &);

    // Calculate the interpolated value for the current layer between start_value and end_value.
    // Step will create equal layers steps from first to last value.
    // Step = 0 means gradual interpolation finishing at last value.
    float interpolate_value_across_layers(float start_value, float end_value, float step = 0.0f) const;

    // For Perl bindings, to be used exclusively by unit tests.
    unsigned int    layer_count() const { return m_layer_count; }
    void            set_layer_count(unsigned int value) { m_layer_count = value; }
    void            apply_print_config(const PrintConfig &print_config);

    std::string     travel_to(const Point& point, ExtrusionRole role, std::string comment, double z = DBL_MAX);
    bool            needs_retraction(const Polyline& travel, ExtrusionRole role, LiftType& lift_type);
    std::string     retract(bool toolchange = false, bool is_last_retraction = false, LiftType lift_type = LiftType::NormalLift, bool apply_instantly = false, ExtrusionRole role = erNone);
    // extra_retract forwards a PETG pre-extrusion over-extrusion; default 0 -> identical to the plain deretract.
    // include_unlift = false leaves the Z where it is, for the prime tower's side scrape, which deretracts
    // only after the scrape.
    std::string     unretract(float extra_retract = 0.f, bool include_unlift = true)
    {
        return (include_unlift ? m_writer.unlift() : std::string()) + m_writer.unretract(extra_retract);
    }
    std::string     set_extruder(unsigned int extruder_id, double print_z, bool by_object=false, int toolchange_temp_override = -1, bool defer_temp_wait = false);
    // Sets the pressure advance of the filament's extruder variant, if enabled for it.
    // tool addresses one IMEX carriage explicitly. -1 means no carriage: it omits the tool
    // qualifier on Klipper, Marlin and BBL, and keeps RepRapFirmware's historical `D0`, since a
    // bare M572 there applies to whatever tool is selected and errors when none is. That is
    // what every non-IMEX caller wants, and what imex_pem_tool_for() returns off IMEX.
    std::string     set_filament_pressure_advance(unsigned int filament_id, int tool = -1);
    bool is_BBL_Printer();
    WipeTowerType wipe_tower_type();
    const PurgeTower &purge_tower();

    void assign_object_label_ids(Print &print);
    // SoftFever
    std::string set_object_info(Print* print);

    // append full config to the given string
    static void append_full_config(const Print& print, std::string& str);

    // Per-filament config-slot resolvers for the current layer (m_cur_layer_idx): the filament
    // resolver keys filament-indexed arrays, the nozzle resolver keys (extruder x volume-type)
    // slot arrays. Both degenerate to filament_id / extruder index on single-volume printers.
    size_t get_filament_config_index(int filament_id) const;
    // The filament resolver for a given layer, for the export pipeline stages after the generator,
    // which run behind the current layer and concurrently with the generator.
    size_t get_filament_config_index(int filament_id, size_t layer_id) const;
    size_t get_nozzle_config_index(int filament_id) const;

    // Holds the last slot a resolver returned without locking, so only the G-code generator may
    // call the resolvers.
    struct ConfigIndexCache
    {
        bool   valid{false};
        int    filament_id{0};
        size_t layer_idx{0};
        size_t generation{0};
        size_t index{0};

        template<class Lookup> size_t get(int filament, size_t layer, size_t gen, Lookup &&lookup)
        {
            if (!valid || filament_id != filament || layer_idx != layer || generation != gen)
                *this = {true, filament, layer, gen, size_t(lookup())};
            return index;
        }
    };

    // Object and support extrusions of the same PrintObject at the same print_z.
    // public, so that it could be accessed by free helper functions from GCode.cpp
    struct LayerToPrint
    {
        LayerToPrint() : object_layer(nullptr), support_layer(nullptr), original_object(nullptr) {}
        const Layer* 		object_layer;
        const SupportLayer* support_layer;
        const PrintObject*  original_object; //BBS: used for shared object logic
        // Belt printers only: an apron band that prints BELOW the object's first
        // layer, so it has no object or support layer of its own.  Deliberately
        // not a Layer, so it cannot leak Layer::id() semantics into initial-layer
        // temperature, spiral vase, cooling or interpolation logic.  When this is
        // the only thing set, layer() is null and process_layer() takes its
        // dedicated brim-only branch.
        const BeltBrimBand* belt_brim_band { nullptr };
        const Layer* 		layer()   const
        {
            if (object_layer != nullptr)
                return object_layer;

            if (support_layer != nullptr)
                return support_layer;

            return nullptr;
        }

        const PrintObject* 	object()   const
        {
            return (this->layer() != nullptr) ? this->layer()->object() : nullptr;
        }
        coordf_t            print_z() const
        {
            coordf_t sum_z = 0.;
            size_t count = 0;
            if (object_layer != nullptr) {
                sum_z += object_layer->print_z;
                count++;
            }

            if (support_layer != nullptr) {
                sum_z += support_layer->print_z;
                count++;
            }

            // A brim-only apron band contributes no object/support layer, and
            // averaging zero terms would yield NaN.  Never folded into the
            // average, so the non-belt result is bit-identical.
            if (count == 0 && belt_brim_band != nullptr)
                return belt_brim_band->print_z;

            return sum_z / count;
        }
    };

protected:
    class GCodeOutputStream {
    public:
        GCodeOutputStream(FILE *f, GCodeProcessor &processor) : f(f), m_processor(processor) {}
        ~GCodeOutputStream() { this->close(); }

        bool is_open() const { return f; }
        bool is_error() const;
        // The OS error of the first failed write or flush, empty if none.
        std::string last_error() const;

        void flush();
        void close();

        // Write a string into a file.
        void write(const std::string& what) { this->write(what.c_str()); }
        void write(const char* what);
        // The two halves of write(), which can run on different threads: the first one collects the masses of the extrusions,
        // the second one writes the string into a file and adds up these masses.
        void estimate(const GCodeReader::ParsedBuffer& what, std::vector<GCodeProcessor::ExtrusionMass>& masses, SpareBlocks& spare_blocks)
            { m_processor.process_buffer(what, masses, &spare_blocks); }
        void write_estimated(const GCodeReader::ParsedBuffer& what, const std::vector<GCodeProcessor::ExtrusionMass>& masses);

        // Write a string into a file.
        // Add a newline, if the string does not end with a newline already.
        // Used to export a custom G-code section processed by the PlaceholderParser.
        void writeln(const std::string& what);

        // Formats and write into a file the given data.
        void write_format(const char* format, ...);

    private:
        void write_to_file(const char* what);

        FILE *f = nullptr;
        GCodeProcessor &m_processor;
        int m_write_errno = 0;
    };

    // Virtual hooks for belt printer subclass (BeltGCode).
    // No-ops in base GCode; overridden in BeltGCode.
    virtual void init_belt_writer(Print &print) {}
    virtual void write_belt_header(GCodeOutputStream &file, const Print &print) {}
    virtual void on_set_origin(const PrintObject *obj, const Point &inst_shift) {}
    // Arc fitting is suppressed whenever the writer's machine mapping cannot
    // represent a G2/G3 arc. Belt printers get this through BeltKinematics
    // rather than through an override of their own.
    virtual bool should_disable_arc_fitting() const
        { return ! m_writer.kinematics().supports_arc_moves(); }

    void            _do_export(Print &print, GCodeOutputStream &file, ThumbnailsGeneratorCallback thumbnail_cb);

    static std::vector<LayerToPrint>        		                   collect_layers_to_print(const PrintObject &object, bool skip_empty_first_layer = false);
    static std::vector<std::pair<coordf_t, std::vector<LayerToPrint>>> collect_layers_to_print(const Print &print);

    std::string generate_skirt(const Print &print,
        const ExtrusionEntityCollection &skirt,
        const Point& offset,
        const float skirt_start_angle,
        const LayerTools &layer_tools,
        const Layer& layer,
        unsigned int extruder_id,
        std::vector<coordf_t> &skirt_done,
        // Multi nozzle diameter: print_z and 0-based filament of the last skirt layer of this skirt.
        std::pair<coordf_t, unsigned int> &multi_diameter_choice);
    std::string generate_object_skirt_group(const Print &print,
        const PrintObject &object,
        size_t instance_id,
        const LayerTools &layer_tools,
        const Layer& layer,
        unsigned int extruder_id);
    std::string generate_object_brim(const Print &print,
        const PrintObject &object,
        size_t instance_id,
        bool first_layer,
        unsigned int extruder_id,
        const Layer *object_layer);

    // Belt printers: emit one brim-only apron layer.  These print below the
    // object's first layer, so there is no object or support layer for the normal
    // process_layer() machinery to work from.  Kept to the minimum a layer needs -
    // tool, Z move, extrusions - so that nothing here can perturb the
    // Layer::id()-based logic the ordinary path relies on.  Its layer change G-code
    // uses process_layer_change_gcode(), so an apron band counts in the running
    // printed mass like an object layer.
    LayerResult process_belt_brim_layer(
        const Print                     &print,
        const std::vector<LayerToPrint> &layers,
        const LayerTools                &layer_tools,
        const bool                       last_layer,
        const size_t                     single_object_instance_idx,
        const int                        most_used_extruder);

    std::string process_layer_change_gcode(const Print &print, coordf_t print_z, int most_used_extruder, bool has_wipe_tower);

    // Emit the apron bands carried by these layers whose brim filament is extruder_id
    // (0-based).  Called from both the brim-only branch and the ordinary path, since a
    // band's print_z can coincide with another object's layer on a multi-object belt.
    std::string emit_belt_brim_bands(
        const Print                     &print,
        const std::vector<LayerToPrint> &layers,
        const size_t                     single_object_instance_idx,
        const unsigned int               extruder_id);

    LayerResult process_layer(
        const Print                     &print,
        // Set of object & print layers of the same PrintObject and with the same print_z.
        const std::vector<LayerToPrint> &layers,
        const LayerTools  				&layer_tools,
        const bool                       last_layer,
		// Pairs of PrintObject index and its instance index.
		const std::vector<const PrintInstance*> *ordering,
        // idientiy timelapse pos
        const int                        most_used_extruder,
        // If set to size_t(-1), then print all copies of all objects.
        // Otherwise print a single copy of a single object.
        const size_t                     single_object_idx = size_t(-1),
        // BBS
        const bool                       prime_extruder = false);
    // Process all layers of all objects (non-sequential mode) with a parallel pipeline:
    // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
    // and export G-code into file.
    void process_layers(
        const Print                                                         &print,
        const ToolOrdering                                                  &tool_ordering,
        const std::vector<const PrintInstance*>                             &print_object_instances_ordering,
        const std::vector<std::pair<coordf_t, std::vector<LayerToPrint>>>   &layers_to_print,
        GCodeOutputStream                                                   &output_stream);
    // Process all layers of a single object instance (sequential mode) with a parallel pipeline:
    // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
    // and export G-code into file.
    void process_layers(
        const Print                             &print,
        const ToolOrdering                      &tool_ordering,
        std::vector<LayerToPrint>                layers_to_print,
        const size_t                             single_object_idx,
        GCodeOutputStream                       &output_stream,
        // BBS
        const bool                               prime_extruder = false);

    //BBS
    void check_placeholder_parser_failed();
    size_t cur_extruder_index() const;
    size_t get_extruder_id(unsigned int filament_id) const;
    void   update_placeholder_parser_with_variant_params();

    void            set_last_pos(const Point &pos) {
        m_last_pos = Point3(pos, 0);
        m_last_pos_defined = true;
        m_pending_start_gcode_position.reset();
    }
    void            set_last_pos(const Point3 &pos) {
        m_last_pos = pos;
        m_last_pos_defined = true;
        m_pending_start_gcode_position.reset();
    }
    bool            last_pos_defined() const { return m_last_pos_defined; }
    void            set_extruders(const std::vector<unsigned int> &extruder_ids);
    std::string     preamble();
    // BBS
    std::string     change_layer(coordf_t print_z);
    // Bedslinger model: derive the Y-axis acceleration limit from the machine force/bed-mass config
    // and the mass already printed. Yields the min machine Y acceleration when the A2L config keys are
    // unset (i.e. every existing printer), so it is inert for them.
    void            mass_load_limited_machine_acceleration(const PrintStatistics &curr_print_statistics, const Print &print,
                                                           double &y_acceleration_limit_res, double &accumulated_mass_res);
    // Orca: pass the complete collection of region perimeters to the extrude loop to check whether the wipe before external loop
    // should be executed
    std::string extrude_entity(const ExtrusionEntity&                     entity,
                               const std::string&                         description       = "",
                               double                                     speed             = -1.,
                               const std::vector<const ExtrusionEntity*>& region_perimeters = {},
                               const WipeInwardSupport*                   wipe_support      = nullptr);
    // Orca: pass the complete collection of region perimeters to the extrude loop to check whether the wipe before external loop
    // should be executed
    std::string extrude_loop(const ExtrusionLoop&                       loop,
                             const std::string&                         description,
                             double                                     speed             = -1.,
                             const std::vector<const ExtrusionEntity*>& region_perimeters = {},
                             const Point*                               start_point       = nullptr,
                             const WipeInwardSupport*                   wipe_support      = nullptr);
    std::string extrude_multi_path(const ExtrusionMultiPath& multipath, const std::string& description = "", double speed = -1.);
    std::string extrude_path(const ExtrusionPath& path, const std::string& description = "", double speed = -1.);

    // Orca: Adaptive PA variables
    // Used for adaptive PA when extruding paths with multiple, varying flow segments.
    // This contains the sum of the mm3_per_mm values weighted by the length of each path segment.
    // The m_multi_flow_segment_path_pa_set constrains the PA change request to the first extrusion segment.
    // It sets the mm3_mm value for the adaptive PA post processor to be the average of that path
    // as calculated and stored in the m_multi_segment_path_average_mm3_per_mm value
    double          m_multi_flow_segment_path_average_mm3_per_mm = 0;
    bool            m_multi_flow_segment_path_pa_set = false;
    // Adaptive PA last set flow to enable issuing of PA change commands when adaptive PA for overhangs
    // is enabled
    double          m_last_mm3_mm = 0;
    // Rack printers: the speeds of the overhang walls before and after the wall path being extruded, 0 for none.
    // Set by extrude_loop() for the speed transition of Bambu Studio (smooth_speed_discontinuity_area).
    double          m_rack_smooth_prev_speed = 0;
    double          m_rack_smooth_next_speed = 0;
    // Orca: Adaptive PA code segment end

    // Extruding multiple objects with soluble / non-soluble / combined supports
    // on a multi-material printer, trying to minimize tool switches.
    // Following structures sort extrusions by the extruder ID, by an order of objects and object islands.
    struct ObjectByExtruder
    {
        ObjectByExtruder() : support(nullptr), support_extrusion_role(erNone) {}
        const ExtrusionEntityCollection  *support;
        // erSupportMaterial / erSupportMaterialInterface / erSupportTransition or erMixed.
        ExtrusionRole                     support_extrusion_role;

        struct Island
        {
            struct Region {
            	// Non-owned references to LayerRegion::perimeters::entities
                std::vector<const ExtrusionEntity*> perimeters;
            	// Non-owned references to LayerRegion::fills::entities
                std::vector<const ExtrusionEntity*> infills;

                std::vector<const WipingExtrusions::ExtruderPerCopy*> infills_overrides;
                std::vector<const WipingExtrusions::ExtruderPerCopy*> perimeters_overrides;

	            enum Type {
	            	PERIMETERS,
	            	INFILL,
	            };

                // Appends perimeter/infill entities and writes don't indices of those that are not to be extruder as part of perimeter/infill wiping
                void append(const Type type, const ExtrusionEntityCollection* eec, const WipingExtrusions::ExtruderPerCopy* copy_extruders);
            };


            std::vector<Region> by_region;                                    // all extrusions for this island, grouped by regions

            // Fills in by_region_per_copy_cache and returns its reference.
            const std::vector<Region>& by_region_per_copy(std::vector<Region> &by_region_per_copy_cache, unsigned int copy, unsigned int extruder, bool wiping_entities = false) const;
        };
        std::vector<Island>         islands;
    };

	struct InstanceToPrint
	{
		InstanceToPrint(ObjectByExtruder &object_by_extruder, size_t layer_id, const PrintObject &print_object, size_t instance_id, size_t label_object_id) :
			object_by_extruder(object_by_extruder), layer_id(layer_id), print_object(print_object), instance_id(instance_id), label_object_id(label_object_id) {}

		// Repository
		ObjectByExtruder		&object_by_extruder;
		// Index into std::vector<LayerToPrint>, which contains Object and Support layers for the current print_z, collected for a single object, or for possibly multiple objects with multiple instances.
		const size_t       		 layer_id;
		const PrintObject 		&print_object;
		// Instance idx of the copy of a print object.
		const size_t			 instance_id;
        //BBS: Unique id to label object to support skiping during printing
        const size_t             label_object_id;
	};

	std::vector<InstanceToPrint> sort_print_object_instances(
		std::vector<ObjectByExtruder> 					&objects_by_extruder,
		// Object and Support layers for the current print_z, collected for a single object, or for possibly multiple objects with multiple instances.
		const std::vector<LayerToPrint> 				&layers,
		// Ordering must be defined for normal (non-sequential print).
		const std::vector<const PrintInstance*>     	*ordering,
		// For sequential print, the instance of the object to be printing has to be defined.
		const size_t                     				 single_object_instance_idx);

    std::string     extrude_perimeters(const Print& print, const std::vector<ObjectByExtruder::Island::Region>& by_region, bool is_first_layer, bool is_infill_first, bool unsupported_loops_only = false);
    std::string     extrude_infill(const Print& print, const std::vector<ObjectByExtruder::Island::Region>& by_region, bool ironing, bool waves = false);
    std::string     extrude_support(const ExtrusionEntityCollection& support_fills, const ExtrusionRole support_extrusion_role);

    // Farthest-point timelapse: find the extrusion point farthest from camera (0,0)
    void compute_farthest_point(const std::vector<LayerToPrint> &layers, int most_used_extruder,
                                const std::map<std::pair<const SupportLayer *, ExtrusionRole>, unsigned int> &support_filaments);
    // Requires an active filament.
    DynamicConfig   timelapse_gcode_config(const Print &print, coordf_t print_z, int most_used_extruder,
                                           const std::vector<const PrintObject*> *printed_objects,
                                           bool skip_pos_pick);
    // Build the per-layer timelapse snapshot g-code (safe-position or, when skip_pos_pick,
    // an inline photo at the current head position). Extracted from the former process_layer lambda so the
    // per-extrusion farthest-point hook (_extrude) can call it too. Identical to the old lambda when the
    // farthest-point subsystem is disabled (skip_pos_pick=false, m_farthest_point_timelapse.enabled=false).
    std::string     generate_timelapse_gcode(const Print &print, coordf_t print_z, int most_used_extruder,
                                              const std::set<size_t> *layer_object_label_ids,
                                              const std::vector<const PrintObject*> *printed_objects,
                                              bool skip_pos_pick = false);

    // BBS
    LiftType to_lift_type(ZHopType z_hop_types);

    std::set<ObjectInstanceID>      m_objsWithBrim; // indicates the object instances with brim
    // Cache for custom seam enforcers/blockers for each layer.
    SeamPlacer                          m_seam_placer;
    SeamPlacer::PlacedOuterWalls        m_placed_outer_walls;

    // One stop of the island-level tour: consecutive islands of a single instance. An instance
    // can have several visits per layer when its islands are toured non-consecutively.
    struct InstanceVisit
    {
        // Index into the per-filament InstanceToPrint vector.
        size_t              instance_idx;
        // Islands to print, in order (indices into ObjectByExtruder::islands). Empty: print all
        // islands, ordered at extrusion time.
        std::vector<size_t> islands;
        // First visit of this instance this layer; skirt, brim and support are emitted here.
        bool                first_visit;
    };

    // One node of the island-level tour, also used as cache key: identity plus quantized position.
    struct IslandOrderNode
    {
        ObjectID object_id;
        size_t   instance_id;
        // Index into ObjectByExtruder::islands, or size_t(-1) for an instance without chainable
        // islands (e.g. support only), which is toured as a single stop.
        size_t   island_idx;
        // Island centroid in G-code coordinates, quantized to 1 mm for cache stability.
        Point    pos;
        bool operator==(const IslandOrderNode &rhs) const {
            return object_id == rhs.object_id && instance_id == rhs.instance_id &&
                   island_idx == rhs.island_idx && pos == rhs.pos;
        }
    };

    // Cache the per-filament island tour to avoid recomputing while the layer's island layout is
    // unchanged. Key: filament_id. Value: the nodes the tour was computed from, the per-instance
    // island layout (count and whether the trailing catch-all island has anything to print), and
    // the resulting visits.
    // The layout is part of the key. Nodes only cover the chainable islands, so two
    // layers with the same centroids but a different number of islands (thin walls, negative
    // volumes come and go) matched the cache and the visit's catch-all index -- islands.size() - 1
    // of the OLD layer -- ran past the new layer's islands (found by fuzzing: segfault in
    // extrude_perimeters on multi-part objects).
    struct IslandOrderCacheEntry
    {
        std::vector<IslandOrderNode>         nodes;
        std::vector<std::pair<size_t, bool>> layout;
        std::vector<InstanceVisit>           visits;
    };
    std::map<unsigned int, IslandOrderCacheEntry> m_ordering_cache;

    ExtrusionQualityEstimator m_extrusion_quality_estimator;
    // Opt-in preview data, kept apart from the speed/fan estimate so that it never changes printer commands: walls are
    // measured against the layer directly below, infill against the material printed under it.
    ExtrusionQualityEstimator m_wall_overhang_estimator;
    ExtrusionQualityEstimator m_infill_overhang_estimator;


    /* Origin of print coordinates expressed in unscaled G-code coordinates.
       This affects the input arguments supplied to the extrude*() and travel_to()
       methods. */
    Vec2d                               m_origin;
    FullPrintConfig                     m_config;
    DynamicConfig                       m_calib_config;
    // scaled G-code resolution
    double                              m_scaled_resolution;
    GCodeWriter                         m_writer;

    struct PlaceholderParserIntegration {
        void reset();
        void init(const GCodeWriter &config);
        void update_from_gcodewriter(const GCodeWriter &writer);
        void validate_output_vector_variables();

        PlaceholderParser                   parser;
        // For random number generator etc.
        PlaceholderParser::ContextData      context;
        // Collection of templates, on which the placeholder substitution failed.
        std::map<std::string, std::string>  failed_templates;
        // Input/output from/to custom G-code block, for returning position, retraction etc.
        DynamicConfig                       output_config;
        ConfigOptionFloats                 *opt_position { nullptr };
        ConfigOptionFloat                  *opt_zhop { nullptr };
        ConfigOptionFloats                 *opt_e_position { nullptr };
        ConfigOptionFloats                 *opt_e_retracted { nullptr };
        ConfigOptionFloats                 *opt_e_restart_extra { nullptr };
        ConfigOptionFloats                 *opt_extruded_volume { nullptr };
        ConfigOptionFloats                 *opt_extruded_weight { nullptr };
        ConfigOptionFloat                  *opt_extruded_volume_total { nullptr };
        ConfigOptionFloat                  *opt_extruded_weight_total { nullptr };
        // Caches of the data passed to the script.
        size_t                              num_extruders;
        std::vector<double>                 position;
        std::vector<double>                 e_position;
        std::vector<double>                 e_retracted;
        std::vector<double>                 e_restart_extra;
    } m_placeholder_parser_integration;

    OozePrevention                      m_ooze_prevention;
    Wipe                                m_wipe;
    AvoidCrossingPerimeters             m_avoid_crossing_perimeters;
    ExclusionVolumeTravelAvoidance      m_exclusion_volume_travel_avoidance;
    RetractWhenCrossingPerimeters       m_retract_when_crossing_perimeters;
    TimelapsePosPicker                  m_timelapse_pos_picker;
    bool                                m_timelapse_uses_pos{ false };
    bool                                m_timelapse_uses_clear_to_x0{ false };

    // Farthest-point timelapse context. Corexy-only refinement layered on top of the existing
    // timelapse_type. All fields default to the inert state; `enabled` is (re)computed each layer in
    // process_layer and is false whenever the farthest_point_timelapse config toggle is off, the printer
    // is i3 (psI3), or timelapse_type is not traditional — so every shipping printer that does not set the
    // toggle is identical to the previous path.
    struct FarthestPointTimelapseContext {
        // Whether farthest-point timelapse is active for this layer
        bool    enabled{false};
        // The farthest extrusion point from camera (0,0) in global scaled coordinates (includes plate origin + inst.shift)
        Point   farthest_point;
        // farthest_point converted to mm (gcode coordinate space, includes plate origin)
        Vec2d   farthest_gcode_pos{0, 0};
        // Extruder index (0-based) that prints the farthest point
        int     farthest_extruder_id{0};
        // Whether the farthest point is printed by the photo head (most_used_extruder)
        bool    farthest_is_photo_head{false};
        // Whether inline timelapse gcode has already been inserted on this layer
        bool    inserted_this_layer{false};
        // The extruder used most on this layer, chosen as the photo head
        int     most_used_extruder{0};
        // Object labels for the current layer, used when inline timelapse is inserted from extrusion code.
        std::set<size_t> layer_object_label_ids;
    };
    FarthestPointTimelapseContext m_farthest_point_timelapse;

    bool                                m_enable_loop_clipping;
    bool                                m_spiral_vase_layer { false };
    bool                                m_range_spiral_vase_loop_end_valid { false };
    Point                               m_range_spiral_vase_loop_end;
    //resonance avoidance
    bool                                m_resonance_avoidance; 
    // If enabled, the G-code generator will put following comments at the ends
    // of the G-code lines: _EXTRUDE_SET_SPEED, _WIPE, _OVERHANG_FAN_START, _OVERHANG_FAN_END
    // Those comments are received and consumed (removed from the G-code) by the CoolingBuffer.pm Perl module.
    bool                                m_enable_cooling_markers;
    
    bool m_enable_exclude_object;
    std::vector<size_t> m_label_objects_ids;
    // Object label names by instance, built on first use from the ids assign_object_label_ids() assigns.
    std::unordered_map<const PrintInstance*, std::string> m_instance_names;
    const std::string& instance_name(const PrintInstance &instance);
    std::string _encode_label_ids_to_base64(std::vector<size_t> ids);
    // ORCA: Add support for role based fan speed control
    std::array<bool, ExtrusionRole::erCount> m_is_role_based_fan_on;
    std::array<int, ExtrusionRole::erCount>  m_role_based_fan_marker_layer;
    // Markers for the Pressure Equalizer to recognize the extrusion type.
    // The Pressure Equalizer removes the markers from the final G-code.
    bool                                m_enable_extrusion_role_markers;
    // Keeps track of the last extrusion role passed to the processor
    ExtrusionRole                       m_last_processor_extrusion_role;
    // Orca: the last extruded wall is an outer wall with retract_after_outer_wall on,
    // so the next travel ignores the retraction threshold
    bool                                m_retract_after_last_path { false };
    // Orca: the next extruded path starts an outer wall on an overhang; tag it for the preview.
    bool                                m_outer_overhang_tag_pending{false};
    // How many times will change_layer() be called?
    // change_layer() will update the progress bar.
    unsigned int                        m_layer_count;
    // Progress bar indicator. Increments from -1 up to layer_count.
    int                                 m_layer_index;
    // Current layer processed. In sequential printing mode, only a single copy will be printed.
    // In non-sequential mode, all its copies will be printed.
    const Layer*                        m_layer;
    // m_layer is an object layer and it is being printed over raft surface.
    bool                                m_object_layer_over_raft;
    //double                              m_volumetric_speed;
    // Support for the extrusion role markers. Which marker is active?
    ExtrusionRole                       m_last_extrusion_role;
    // To ignore gapfill role for retract_lift_enforce
    ExtrusionRole                       m_last_notgapfill_extrusion_role;
    // Support for G-Code Processor
    float                               m_last_height{ 0.0f };
    float                               m_last_layer_z{ 0.0f };
    float                               m_max_layer_z{ 0.0f };
    float                               m_last_width{ 0.0f };
    // Orca: Last percentage written to the G-code processor metadata stream.
    float                               m_last_overhang_percentage{ 0.0f };
    // Orca: Cache the reference-plane spacing separately from extrusion height; -1 forces the first tag.
    float                               m_last_overhang_z_distance{ -1.0f };
    // Bedslinger mass model: cumulative printed mass at the previous layer change, used to derive
    // previous_layer_mass, the mass of the layer printed since then.
    double                              m_last_layer_accumulated_mass{ 0.0 };

    // Always check gcode placeholders when building in debug mode.
#if !defined(NDEBUG)
#undef ORCA_CHECK_GCODE_PLACEHOLDERS
#define ORCA_CHECK_GCODE_PLACEHOLDERS 1
#endif
    
#if ORCA_CHECK_GCODE_PLACEHOLDERS
    std::map<std::string, std::vector<std::string>> m_placeholder_error_messages;
#endif

    Point3                              m_last_pos;
    bool                                m_last_pos_defined;

    struct ToolchangePositionState
    {
        Vec2d emitted_xy{Vec2d::Zero()};
    };

    // Capture and restore the actual command-space position around a physical
    // nozzle change. Model-space m_last_pos is tied to the active nozzle offset,
    // while the machine position itself does not change when Tx is emitted.
    std::optional<ToolchangePositionState> capture_toolchange_position();
    void synchronize_toolchange_position(const ToolchangePositionState &before,
                                         const std::string             &emitted_gcode);

    std::unique_ptr<CoolingBuffer>      m_cooling_buffer;
    std::unique_ptr<SpiralVase>         m_spiral_vase;
    std::unique_ptr<PressureEqualizer>  m_pressure_equalizer;
    
    std::unique_ptr<AdaptivePAProcessor>      m_pa_processor;

    // IMEX: active parallel mode name ("primary", "copy", "iq-copy", etc.).
    // Set at the start of export. Empty string means non-IMEX or not yet set.
    // PA and temperature tool-qualification is only applied when this is not "primary".
    std::string m_imex_parallel_mode;
    // IMEX: parsed per-plate head→filament overrides (physical T-index → 1-based filament slot).
    // Cached from imex_head_filament_map at print start. Empty map means "fall back to pem".
    std::map<int,int> m_imex_head_filament_map;

    std::unique_ptr<WipeTowerIntegration> m_wipe_tower;

    std::unique_ptr<SmallAreaInfillFlowCompensator> m_small_area_infill_flow_compensator;
    
    // Heights (print_z) at which each grouped skirt has already been extruded.
    std::vector<std::vector<coordf_t>>   m_skirt_group_done;
    // Multi-diameter mode: the filament that printed the last skirt layer of each group, and the loops decided
    // for the layer at decided_z (the decision is taken once per layer, before the filament that prints it is up).
    struct MultiDiameterSkirtState {
        unsigned int last_filament { (unsigned int)-1 };
        coordf_t     decided_z { -1. };
        std::map<unsigned int, std::pair<size_t, size_t>> loops;
    };
    std::vector<std::pair<coordf_t, unsigned int>> m_skirt_group_multi_diameter_choice;
    size_t m_layer_grid_subdivision = 1;
    std::vector<MultiDiameterSkirtState> m_skirt_group_multi_diameter;
    // Has the brim been extruded already? Brim is being extruded only for the first object of a multi-object print.
    bool                                m_brim_done;
    // Flag indicating whether the nozzle temperature changes from 1st to 2nd layer were performed.
    bool                                m_second_layer_things_done;
    // Index of a last object copy extruded.
    std::pair<const PrintObject*, Point> m_last_obj_copy;

    // 1 << 0: A1 series cannot supprot traditional timelapse when printing by object (cannot turn on timelapse)
    // 1 << 1: A1 series cannot supprot traditional timelapse with spiral vase mode   (cannot turn on timelapse)
    // 1 << 2: Timelapse in smooth mode without wipe tower (turn on with prompt)
    int m_timelapse_warning_code = 0;
    bool m_support_traditional_timelapse = true;


    Print *m_print{nullptr};

    std::vector<const PrintObject*> m_printed_objects;

    // Processor
    GCodeProcessor m_processor;
    // Command-space endpoint after startup G-code. The processor sees direct
    // file writes synchronously, while the generator has not established its
    // first model-space point yet.
    std::optional<GCodeProcessor::PositionState> m_pending_start_gcode_position;

    //some post-processing on the file, with their data class
    std::unique_ptr<FanMover> m_fan_mover;

    // BBS
    Print* m_curr_print = nullptr;
    // The layers of every object below the layer being exported, which needs_retraction() searches for
    // overhangs a travel crosses: collected once per z range rather than once per travel.
    struct OverhangLayersCache
    {
        bool                     valid = false;
        float                    z_min = 0.f;
        float                    z_max = 0.f;
        std::vector<size_t>      idx_of_object_sorted;
        // Of each object, sorted by the area of their overhangs' bounding box, largest first.
        std::vector<LayerPtrs>   layers_of_objects;
        std::vector<BoundingBox> boundingBox_for_objects;
        VecOfPoints              objects_instances_shift;
    } m_overhang_layers_cache;
    unsigned int m_toolchange_count;
    // Printers with a hotend rack: the filament each hotend holds, which a change to that hotend flushes from.
    // A change to a hotend that already holds the filament flushes nothing.
    MultiNozzleUtils::NozzleStatusRecorder m_rack_nozzle_status;
    void record_rack_nozzle_filament(int filament_id);
    coordf_t m_nominal_z;
    // Mixed-color sublayer state. Non-zero only while emitting a mixed slot's sub-layer:
    // scales extrusion flow to the sub-layer's share of the nominal layer height, and
    // reports that sub-height as the effective extrusion height. Reset to 0 afterwards.
    double   m_sub_layer_flow_ratio = 0.0;
    double   m_sub_layer_height     = 0.0;
    bool     m_repeated_sub_layer   = false;
    bool m_need_change_layer_lift_z = false;
    int m_start_gcode_filament = -1;
    std::string m_filament_instances_code;
    // The labels opening and closing the object being printed, for the printer to exclude it. Empty between objects.
    std::pair<std::string, std::string> m_object_labels;
    std::pair<std::string, std::string> exclude_object_labels(const InstanceToPrint &instance);

    // The codes still to run inside the layer being printed, and how far the layer has got.
    struct InLayerCodes
    {
        const LayerTools *layer_tools { nullptr }; // null when no code is left
        size_t            next { 0 };              // index in layer_tools->in_layer_codes
        size_t            extruder { 0 };          // index in layer_tools->extruders of the filament printing
        double            length { 0. };           // extruded on the layer, mm (see CustomGCode::LayerPosition)
    } m_in_layer;
    // Distance along the path, mm, at which the next code inside the layer runs. Nothing when that comes after the path.
    std::optional<double> distance_to_in_layer_code(const ExtrusionPath &path) const;
    // mid_path: the code interrupts a path.
    std::string emit_in_layer_code(bool mid_path);

    // Object layer id of the layer being generated; keys the per-filament config-slot
    // resolvers. Distinct from m_layer_index (an export progress counter starting at -1).
    size_t m_cur_layer_idx{0};
    mutable ConfigIndexCache m_filament_index_cache;
    mutable ConfigIndexCache m_nozzle_index_cache;

    // Belt brim apron layers only.  They have no Layer, so the print_z that
    // _extrude() needs for the first-layer-plane probe is published here instead.
    // Scoped by BeltBrimZGuard in process_belt_brim_layer(), never left set.
    std::optional<coordf_t> m_belt_brim_z;
    // Belt brim only.  Brim and coincident apron bands are emitted before m_layer
    // is switched to their object, so belt_height_above_floor() would otherwise
    // read the previously visited object's belt description -- making a brim's
    // classification depend on plate visiting order.  Those paths publish the
    // owner here for the duration of the emission.  Never left set.
    const PrintObject *m_belt_floor_object{nullptr};
    struct BeltFloorObjectGuard {
        const PrintObject *&slot;
        BeltFloorObjectGuard(const PrintObject *&s, const PrintObject *o) : slot(s) { slot = o; }
        ~BeltFloorObjectGuard() { slot = nullptr; }
    };

    // The last extrusion segment was inside the belt's first-layer fan band (see _extrude()).
    bool m_belt_in_band{false};
    // The path that the travel being emitted leads to, for the writer's first-layer test on a
    // belt; null for any other travel.
    const ExtrusionPath *m_belt_travel_target{nullptr};
    // For a path cut at the edges of the bands above a belt (see _extrude()), the length, mm,
    // of the uncut line each of its lines comes from; null for any other path.
    const std::vector<double> *m_belt_uncut_line_lengths{nullptr};

    std::set<unsigned int>                  m_initial_layer_extruders;
    std::vector<std::vector<unsigned int>>  m_sorted_layer_filaments;
    // BBS
    int get_bed_temperature(const int extruder_id, const bool is_first_layer, const BedType bed_type) const;
    int get_highest_bed_temperature(const bool is_first_layer,const Print &print) const;

    void update_layer_related_config(int layer_id);

    double      calc_max_volumetric_speed(const double layer_height, const double line_width, const std::string co_str);
    std::string _extrude(const ExtrusionPath &path, const std::string &path_description = "", double speed = -1);
    ExtrusionPaths belt_cut_at_band_edges(const ExtrusionPath &path, std::vector<std::vector<double>> &uncut_line_lengths) const;
    // _extrude() of a path that no code inside the layer interrupts.
    std::string _extrude_uninterrupted(const ExtrusionPath &path, const std::string &path_description, double speed);
    // _extrude() of a path that stays in one band above the belt (see belt_cut_at_band_edges()).
    std::string _extrude_piece(const ExtrusionPath &path, const std::string &path_description, double speed);
    // First point of the path in the slicing frame, for the per-point first-layer test.
    Vec3d path_slicing_point(const ExtrusionPath &path) const;
    // Flow in mm³ per mm the path is extruded with, after the flow ratios (the first layer's when `on_first_layer`).
    double extrusion_mm3_per_mm(const ExtrusionPath &path, bool on_first_layer) const;
    // Feed rate of a feature: its linear `speed`, or with volumetric speeds its flow divided by `mm3_per_mm`.
    double feature_speed(double speed, const ConfigOptionFloatsOrPercentsNullable &volumetric_flow, double mm3_per_mm) const;
    // Max flow in mm³/s of a path with this role, 0 for no limit.
    double volumetric_speed_limit(ExtrusionRole role) const;
    double fully_overhanging_wall_speed(double ref_speed) const;
    bool _needSAFC(const ExtrusionPath &path);
    void print_machine_envelope(GCodeOutputStream& file, Print& print);
    void _print_first_layer_bed_temperature(GCodeOutputStream &file, Print &print, const std::string &gcode, unsigned int first_printing_extruder_id, bool wait);
    void _print_first_layer_extruder_temperatures(GCodeOutputStream &file, Print &print, const std::string &gcode, unsigned int first_printing_extruder_id, bool wait);
    // On the first printing layer. This flag triggers first layer speeds.
    //BBS
    bool    on_first_layer() const { return m_layer != nullptr && m_layer->id() == 0 && abs(m_layer->bottom_z()) < EPSILON; }
    // Whether the first layer temperatures still apply. Multi-diameter mode extrudes a nozzle's bed-contact
    // band on the top grid layer of that band, so the first layer phase lasts up to the highest such layer.
    bool    in_first_layer_phase() const {
        if (m_multi_diameter_first_band_z > 0. && m_layer != nullptr)
            return m_layer->print_z <= m_multi_diameter_first_band_z + EPSILON;
        return on_first_layer();
    }
    // Multi-diameter: print_z of the highest layer extruding a band that rests on the bed, 0 when the mode is off.
    double  m_multi_diameter_first_band_z { 0. };
    // Multi-diameter: the same per filament (0-based), 0 for a filament that prints nothing onto the bed.
    std::vector<double> m_multi_diameter_filament_first_band_z;
    // Multi-diameter: filaments that left their first layer temperature at a layer change.
    std::set<unsigned int> m_nozzle_temp_transition_done;
public:
    // Whether this filament still prints with its first layer temperature (after Bambu Studio 2.9.2): until the
    // top of its own highest bed-contact band. A filament that never touches the bed, and every filament
    // outside multi-diameter mode, is in the phase on the first layer only.
    bool    filament_in_first_layer_phase(unsigned int filament_id) const {
        if (m_multi_diameter_first_band_z <= 0.)
            return this->on_first_layer();
        if (m_layer == nullptr)
            return false;
        const double band_z = filament_id < m_multi_diameter_filament_first_band_z.size() ? m_multi_diameter_filament_first_band_z[filament_id] : 0.;
        return band_z > EPSILON ? m_layer->print_z <= band_z + EPSILON : this->on_first_layer();
    }
protected:
    // Per-point first-layer test.  On a belt printer the result depends on the
    // supplied slicing-frame point (its height above the belt); otherwise we
    // delegate to the legacy per-layer test.  This is the entry point used by
    // per-path call sites in _extrude and by travels, which pass the width of the
    // extrusion they lead to (see belt_height_above_floor()).  _extrude_piece()
    // judges a belt path by all of its points (see belt_path_height()).
    bool on_first_layer(const Vec3d &point_slicing_mm, double width = 0.) const {
        double h;
        if (this->belt_height_above_floor(point_slicing_mm, h, width))
            return h <= m_config.initial_layer_print_height.value + EPSILON;
        return on_first_layer();
    }
    // "Effective layer index" used to drive layer-count thresholds like
    // slow_down_layers.  On a belt printer this is the height above the belt in
    // first_layer_band_mm() units; otherwise it is the legacy slicing layer index.
    int effective_layer_index_for_point(const Vec3d &point_slicing_mm) const {
        double h;
        if (this->belt_height_above_floor(point_slicing_mm, h))
            return this->belt_band_index(h);
        return on_first_layer() ? 0 : int(this->preset_layer_index(size_t(std::max(0, layer_id()))));
    }
    // The effective layer index of a height above the belt.
    int belt_band_index(double height_mm) const {
        return height_mm <= 0. ? 0 : int(std::floor(height_mm / this->first_layer_band_mm()));
    }

    // Band thickness for the *effective layer index*: one first layer height, so
    // "the first N layers" means the same height above the belt as on a flat bed.
    double first_layer_band_mm() const {
        const double band = m_config.initial_layer_print_height.value;
        return band > 0. ? band : 0.2;
    }

    // Height of a slicing-frame point above the belt surface, or false when this
    // is not a belt print.
    //
    // The belt surface is known exactly in the slicing frame from the slicing
    // parameters (belt_floor_shear_factor / _from_axis / _z_shift) -- the same
    // description the support generator uses, independent of every remap and
    // back-transform.
    //
    // With `width`, the point is the nozzle over an extrusion that wide, and the height
    // is taken above the highest belt under the bead: the belt rises across it, so the
    // wall of a tilted layer that rests on the belt has its nozzle half a layer plus
    // half its width x tan(tilt) up, more than one first layer at 45 degrees.
    bool belt_height_above_floor(const Vec3d &point_slicing_mm, double &height_mm, double width = 0.) const;
    // Height above the belt of a point of `path` on the layer being emitted, with the nozzle
    // over the path's bead and the Z offset of a contoured path; false when this is not a belt
    // print.  A brim line rests on the belt by construction, however narrow the spacing of the
    // bands makes its bead, so it is at 0.
    bool belt_path_height(const ExtrusionPath &path, const Point3 &p, double &height_mm) const;
    // 1 / 0 / -1: the object layer is entirely past the first-layer band above the
    // belt / reaches into it / the belt surface is not known for it.
    int  belt_layer_past_first_layer_band(const Layer *object_layer) const;
    int layer_id() const {
        if (m_layer == nullptr)
            return -1;
        return m_layer->id();
    }
    // Layer index for layer-count settings (cooling, slow down layers). Multi nozzle diameter slicing cuts every
    // preset layer into m_layer_grid_subdivision object layers, so a raw layer id would count each preset layer
    // that many times and put the first printed layer at index 1.
    size_t preset_layer_index(size_t layer_id) const {
        return m_layer_grid_subdivision > 1 ? (layer_id + m_layer_grid_subdivision) / m_layer_grid_subdivision - 1 : layer_id;
    }
    // To control print speed of 1st object layer over raft interface.
    bool                                object_layer_over_raft() const { return m_object_layer_over_raft; }

    friend ObjectByExtruder& object_by_extruder(
        std::map<unsigned int, std::vector<ObjectByExtruder>> &by_extruder,
        unsigned int                                           extruder_id,
        size_t                                                 object_idx,
        size_t                                                 num_objects);
    friend std::vector<ObjectByExtruder::Island>& object_islands_by_extruder(
        std::map<unsigned int, std::vector<ObjectByExtruder>>  &by_extruder,
        unsigned int                                            extruder_id,
        size_t                                                  object_idx,
        size_t                                                  num_objects,
        size_t                                                  num_islands);

    friend class OozePrevention;
    friend class Wipe;
    friend class WipeTowerIntegration;
    friend class PressureEqualizer;
    friend class Print;
    friend class SmallAreaInfillFlowCompensator;
};

std::vector<const PrintInstance*> sort_object_instances_by_model_order(const Print& print, bool init_order = false);

// The overhang data ExtrusionQualityEstimator needs for the object layers in `layers`, computed ahead of the generator;
// `overhang_fan` says whether the overhang fan can switch on for any filament, and `metadata` whether overhang metadata
// is exported.
std::vector<PrecomputedOverhangLayer> precompute_overhang_layers(const std::vector<GCode::LayerToPrint> &layers, bool overhang_fan,
                                                                 bool metadata = false, bool allow_arcs = true);

}

#endif
