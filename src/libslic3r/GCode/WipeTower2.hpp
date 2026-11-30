// Orca: WipeTower2 for all non bbl printers, support all MMU device and toolchanger

#ifndef WipeTower2_
#define WipeTower2_

#include <cmath>
#include <cstddef>
#include <limits>
#include <math.h>
#include <string>
#include <sstream>
#include <utility>
#include <algorithm>
#include <map>
#include <vector>

#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "WipeTower.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/PrintConfig.hpp"
namespace Slic3r
{

class WipeTowerWriter2;
class PrintRegionConfig;
class ConfigBase;

class WipeTower2
{
public:
    static const std::string never_skip_tag() { return "_GCODE_WIPE_TOWER_NEVER_SKIP_TAG"; }
    // Marks the wait-for-temp-on-wipe-tower M109 so the interface-temp deduplication pass
    // in WipeTowerIntegration::append_tcr2 does not strip it.
    static const std::string wait_for_temp_tag() { return ";_WAIT_FOR_TEMP_ON_WIPE_TOWER"; }
	static std::pair<double, double> get_wipe_tower_cone_base(double width, double height, double depth, double angle_deg);
	// First-layer outline of a cone-wall tower in tower-local (scaled) coordinates: body box
	// unioned with the cone's base ellipse — the model first_layer_wipe_tower_corners uses,
	// and generate_support_cone_wall stays within it. Brim not included.
	static Polygon cone_base_polygon(double width, double depth, double height, double angle_deg);
	static std::vector<std::vector<float>> extract_wipe_volumes(const ConfigBase& config);
	// Estimated total flush volume of a SEMM print with the given number of filaments,
	// used to reserve wipe tower space before the tower is generated.
	static float estimate_semm_flush_volume(const ConfigBase& config, size_t filaments_cnt);

    
    // Construct ToolChangeResult from current state of WipeTower2 and WipeTowerWriter2.
    // WipeTowerWriter2 is moved from !
    WipeTower::ToolChangeResult construct_tcr(WipeTowerWriter2& writer,
                                   bool priming,
                                   size_t old_tool,
								   bool is_finish,
                                   bool is_contact = false) const;

    // Whether this print cuts wall openings ("skip points") at the toolchange entries.
    // Shared with the entry routing in GCode.cpp so the router and the tower agree.
    static bool use_gap_wall(const PrintConfig& config);

    // Whether the blocking toolchange temperature wait moves onto the wipe tower.
    // Shared with the defer flag in GCode.cpp append_tcr2 so the deferral and the
    // tower's tagged M109 can never disagree.
    static bool wait_for_temp_enabled(const PrintConfig& config);

	// x			-- x coordinates of wipe tower in mm ( left bottom corner )
	// y			-- y coordinates of wipe tower in mm ( left bottom corner )
	// width		-- width of wipe tower in mm ( default 60 mm - leave as it is )
	// wipe_area	-- space available for one toolchange in mm
    WipeTower2(const PrintConfig& config,
	          const PrintRegionConfig& default_region_config,
			  int plate_idx, Vec3d plate_origin,
			  const std::vector<std::vector<float>>& wiping_matrix,
			  size_t initial_tool);


	// Set the extruder properties.
    void set_extruder(size_t idx, const PrintConfig& config);

	// Appends into internal structure m_plan containing info about the future wipe tower
	// to be used before building begins. The entries must be added ordered in z.
    void plan_toolchange(float z_par, float layer_height_par, unsigned int old_tool, unsigned int new_tool, float wipe_volume = 0.f);

	// Iterates through prepared m_plan, generates ToolChangeResults and appends them to "result"
	void generate(std::vector<std::vector<WipeTower::ToolChangeResult>> &result);

    // Independent towers only plan the layers a filament actually prints, so each tower is
    // compacted even when the global no-sparse option is off (otherwise later towers print in air).
    void set_sparse_layers_skipped(bool v) { m_sparse_layers_skipped = v; }

    // One solid tower per filament. Synthetic toolchanges must not trip interface-temp/purge
    // or cut a gap-wall retract hole, and the layer is brim → walls → infill.
    void set_independent_tower(bool v) {
        m_independent_tower = v;
        if (v) {
            m_enable_tower_interface_features = false;
            m_use_gap_wall                    = false;
        }
    }

    float get_depth() const { return m_wipe_tower_depth; }
	std::vector<std::pair<float, float>> get_z_and_depth_pairs() const;
    float get_brim_width() const { return m_wipe_tower_brim_width_real; }
	float get_wipe_tower_height() const { return m_wipe_tower_height; }
    // ORCA: Match WipeTower API used by Print skirt/brim planning.
    // Returned bounding box is in WIPE-TOWER-LOCAL coordinates (before placement on the bed).
    // Computed from the actual first-layer polygon (including brim), like WipeTower::get_bbx().
    BoundingBoxf get_bbx() const {
        if (m_first_layer_bbx.defined)
            return m_first_layer_bbx;
        // Fallback: nominal rectangle (used if generate() hasn't run yet)
        const float brim = m_wipe_tower_brim_width_real;
        return BoundingBoxf(Vec2d(-brim, -brim), Vec2d(double(m_wipe_tower_width) + brim, double(m_wipe_tower_depth) + brim));
    }
    // Tower-local shift that puts the rib wall's first-layer min corner at the configured
    // tower position, like WipeTower::get_rib_offset(). Zero unless the rib wall is used.
    Vec2f get_rib_offset() const { return m_rib_offset; }
    float get_rib_width() const { return m_rib_width; }
    float get_rib_length() const { return m_rib_length; }

	// Switch to a next layer.
	void set_layer(
		// Print height of this layer.
		float print_z,
		// Layer height, used to calculate extrusion the rate.
		float layer_height,
		// Maximum number of tool changes on this layer or the layers below.
		size_t max_tool_changes,
		// Is this the first layer of the print? In that case print the brim first. (OBSOLETE)
		bool /*is_first_layer*/,
		// Is this the last layer of the waste tower?
		bool is_last_layer)
	{
		m_z_pos 				= print_z;
		m_layer_height			= layer_height;
		m_depth_traversed  = 0.f;
        m_current_layer_finished = false;
        m_shell_done_this_layer  = false;
        m_brim_done_this_layer   = false;
        m_purge_brim_ready       = false;
        m_purge_brim_loops.clear();
        m_prev_layer_had_interface = m_current_layer_has_interface;

		
        // Advance m_layer_info iterator, making sure we got it right
		while (!m_plan.empty() && m_layer_info->z < print_z - WT_EPSILON && m_layer_info+1 != m_plan.end())
			++m_layer_info;
        m_current_layer_has_interface = (m_layer_info != m_plan.end()) && (m_layer_info->toolchanges_depth() > WT_EPSILON);

		//m_current_shape = (! this->is_first_layer() && m_current_shape == SHAPE_NORMAL) ? SHAPE_REVERSED : SHAPE_NORMAL;
        m_current_shape = SHAPE_NORMAL;
		if (this->is_first_layer()) {
            m_num_layer_changes = 0;
            m_num_tool_changes 	= 0;
        } else
            ++ m_num_layer_changes;
		
		// Calculate extrusion flow from desired line width, nozzle diameter, filament diameter and layer_height:
		m_extrusion_flow = extrusion_flow(layer_height);

        // Orca: with volumetric speeds, a speed is its flow divided by this layer's line cross section.
        const float mm3_per_mm = m_extrusion_flow * filament_area();
        if (m_infill_volumetric_flow > 0.f)
            m_infill_speed = m_infill_volumetric_flow / mm3_per_mm;
        if (m_perimeter_volumetric_flow > 0.f)
            m_perimeter_speed = m_perimeter_volumetric_flow / mm3_per_mm;
        if (m_first_layer_volumetric_flow > 0.f)
            m_first_layer_speed = m_first_layer_volumetric_flow / mm3_per_mm;
	}

	// Return the wipe tower position.
	const Vec2f& 		 position() const { return m_wipe_tower_pos; }
    // Position override applied by the Print after clamping the configured position into
    // the printable area (the constructor only sees the raw config value).
    void                 set_position(const Vec2f &pos) { m_wipe_tower_pos = pos; }
	// Return the wipe tower width.
	float     		 width()    const { return m_wipe_tower_width; }
	// The wipe tower is finished, there should be no more tool changes or wipe tower prints.
	bool 	  		 finished() const { return m_max_color_changes == 0; }

	// Returns gcode to prime the nozzles at the front edge of the print bed.
	std::vector<WipeTower::ToolChangeResult> prime(
		// print_z of the first layer.
		float 						first_layer_height, 
		// Extruder indices, in the order to be primed. The last extruder will later print the wipe tower brim, print brim and the object.
		const std::vector<unsigned int> &tools,
		// If true, the last priming are will be the same as the other priming areas, and the rest of the wipe will be performed inside the wipe tower.
		// If false, the last priming are will be large enough to wipe the last extruder sufficiently.
		bool 						last_wipe_inside_wipe_tower);

	// Returns gcode for a toolchange and a final print head position.
	// print_shell: on the first layer, anchor the footprint with the brim before the purge.
	// The walls themselves are printed by finish_layer(), after the purge and the infill.
    WipeTower::ToolChangeResult tool_change(size_t new_tool, bool print_shell = false);

	// Fill the unfilled space with a sparse infill.
	// Call this method only if layer_finished() is false.
	WipeTower::ToolChangeResult finish_layer();

	// Is the current layer finished?
	bool 			 layer_finished() const {
        return m_current_layer_finished;
	}

    std::vector<float> get_used_filament() const { return m_used_filament_length; }
    std::vector<std::pair<float, std::vector<float>>> get_used_filament_until_layer() const { return m_used_filament_length_until_layer; }
    int get_number_of_toolchanges() const { return m_num_tool_changes; }

    struct FilamentParameters {
        std::string 	    material = "PLA";
        bool                is_soluble = false;
        bool                is_support = false;
        int  			    temperature = 0;
        int  			    first_layer_temperature = 0;
        int                 interface_print_temperature = 0;
        float               loading_speed = 0.f;
        float               loading_speed_start = 0.f;
        float               unloading_speed = 0.f;
        float               unloading_speed_start = 0.f;
        float               delay = 0.f ;

		float               filament_stamping_loading_speed = 0.f;
		float               filament_stamping_distance = 0.f;

        int                 cooling_moves = 0;
        float               cooling_initial_speed = 0.f;
        float               cooling_final_speed = 0.f;
        float               ramming_line_width_multiplicator = 1.f;
        float               ramming_step_multiplicator = 1.f;
        float               max_e_speed = std::numeric_limits<float>::max();
        std::vector<float>  ramming_speed;
        float               nozzle_diameter;
        float               filament_area;
		bool			    multitool_ramming;
		float               multitool_ramming_time = 0.f;
		float               filament_minimal_purge_on_wipe_tower = 0.f;
        float               retract_length;
        float               retract_speed;
        float               tower_interface_pre_extrusion_dist = 0.f;
        float               tower_interface_pre_extrusion_length = 0.f;
        float               tower_ironing_area = 4.f;
        float               tower_interface_purge_length = 0.f;
        // Tallest layer this filament's nozzle can lay down; caps the sparse layer combination.
        float               max_layer_height = 0.f;
    };

private:
	enum wipe_shape // A fill-in direction
	{
		SHAPE_NORMAL = 1,
		SHAPE_REVERSED = -1
	};

    const float Width_To_Nozzle_Ratio = 1.25f; // desired line width (oval) in multiples of nozzle diameter - may not be actually neccessary to adjust
    const float WT_EPSILON            = 1e-3f;
    float filament_area() const {
        return m_filpar[0].filament_area; // all extruders are assumed to have the same filament diameter at this point
    }


    bool   m_semm               = true; // Are we using a single extruder multimaterial printer?
	bool   m_enable_filament_ramming = true;
    // Orca: multimaterial tower (prime_tower_multimaterial). Every filament owns one region of
    // the tower footprint - the outer shell ring or the inner core - and purges into it, so a
    // filament is only ever printed on top of itself. Requested by the config, turned on in
    // generate() once the finished plan shows the layout is possible; see mm_activate().
    bool   m_mm_requested       = false;
    bool   m_mm_active          = false;
    size_t m_mm_shell_tool      = size_t(-1); // prints the shell ring, and with it the brim
    size_t m_mm_core_tool       = size_t(-1); // prints the core
    int    m_mm_shell_loops     = 0;          // shell thickness, in wall loops
    float  m_mm_loop_pitch      = 0.f;        // shell loop pitch, fixed for the whole tower
    // How much of the current layer's regions is laid down already. A filament that purges more
    // than once on a layer lays its region down in as many chunks, the last one completing it.
    int    m_mm_shell_loops_done = 0;
    int    m_mm_core_rows_done   = 0;
	bool   m_is_mk4mmu3         = false;
    int    m_wipe_tower_filament = 0;   // 1-based config value, 0 means auto
    Vec2f  m_wipe_tower_pos; 			// Left front corner of the wipe tower in mm.
	float  m_wipe_tower_width; 			// Width of the wipe tower.
	float  m_wipe_tower_depth 	= 0.f; 	// Depth of the wipe tower
	float  m_wipe_tower_height  = 0.f;
	float  m_wipe_tower_cone_angle = 0.f;
    float  m_wipe_tower_brim_width      = 0.f; 	// Width of brim (mm) from config
    float  m_wipe_tower_brim_width_real = 0.f; 	// Width of brim (mm) after generation
    float  m_wipe_tower_brim_object_gap = 0.f;
    float  m_wipe_tower_brim_flow_ratio = 1.f;
    bool   m_purge_into_brim = false;
    bool   m_purge_brim_ready = false;
    // First-layer concentric loops for each purging filament, outer loop first.
    std::map<size_t, std::vector<Polygon>> m_purge_brim_loops;
    BoundingBoxf m_first_layer_bbx;              // Actual first-layer bounding box (incl. brim/ribs)
	float  m_wipe_tower_rotation_angle = 0.f; // Wipe tower rotation angle in degrees (with respect to x axis)
    float  m_internal_rotation  = 0.f;
	float  m_y_shift			= 0.f;  // y shift passed to writer
	float  m_z_pos 				= 0.f;  // Current Z position.
	float  m_layer_height 		= 0.f; 	// Current layer height.
	size_t m_max_color_changes 	= 0; 	// Maximum number of color changes per layer.
    int    m_old_temperature    = -1;   // To keep track of what was the last temp that we set (so we don't issue the command when not neccessary)
    float  m_travel_speed       = 0.f;
	float  m_infill_speed       = 0.f;
    float  m_wipe_tower_max_purge_speed   = 90.f;
	float  m_perimeter_speed    = 0.f;
    float  m_first_layer_speed  = 0.f;
    // Volumetric flows (mm³/s) set_layer() derives the speeds above from, 0 without volumetric speeds.
    float  m_infill_volumetric_flow      = 0.f;
    float  m_perimeter_volumetric_flow   = 0.f;
    float  m_first_layer_volumetric_flow = 0.f;
    size_t m_first_layer_idx    = size_t(-1);
    bool   m_enable_tower_interface_features = false;
    bool   m_enable_tower_interface_cooldown_during_tower = false;
    bool   m_wait_for_temp_on_wipe_tower = false;
    bool   m_prev_layer_had_interface = false;
    bool   m_current_layer_has_interface = false;
    bool   m_independent_tower        = false;
    bool   m_shell_done_this_layer    = false;
    bool   m_brim_done_this_layer     = false;
    // Outer-wall centreline of the last layer that actually extruded one, in the same
    // frame the writer emits (local polygon shifted by that layer's m_y_shift). Empty
    // until the first wall. The next wall is not allowed to leave this outline by more
    // than half a bead, so a rib/cone step or a skipped layer cannot print in the air.
    Polygon m_last_outer_wall;

	int m_wall_type;
    bool   m_used_fillet                  = true;
    float  m_rib_width                    = 10;
    float  m_extra_rib_length             = 0;
    float  m_rib_length                   = 0;
    Vec2f  m_rib_offset                   = Vec2f::Zero();
    bool   m_use_gap_wall                 = false;
    // Per plan layer, each toolchange's entry position (tower-local, un-shifted frame):
    // where the wall is cut open so the entry travel does not cross the printed wall.
    // Filled by compute_wall_skip_points() once the plan is final.
    std::vector<std::vector<Vec2f>> m_wall_skip_points;

    bool   m_enable_arc_fitting           = false;

	// G-code generator parameters.
    float           m_cooling_tube_retraction   = 0.f;
    float           m_cooling_tube_length       = 0.f;
    float           m_parking_pos_retraction    = 0.f;
    float           m_extra_loading_move        = 0.f;
    float           m_bridging                  = 0.f;
    bool            m_sparse_layers_skipped     = false;
    bool            m_use_first_layer_height    = false;
    float           m_initial_layer_print_height = 0.f;
    bool            m_sparse_layers_combined    = false;
    bool            m_set_extruder_trimpot      = false;
    bool            m_adhesion                  = true;
    GCodeFlavor     m_gcode_flavor;

    // Bed properties
    enum {
        RectangularBed,
        CircularBed,
        CustomBed
    } m_bed_shape;
    float m_bed_width; // width of the bed bounding box
    Vec2f m_bed_bottom_left; // bottom-left corner coordinates (for rectangular beds)
    Polygon m_bed_polygon; // printable_area contour (scaled)

	float m_perimeter_width = 0.4f * Width_To_Nozzle_Ratio; // Width of an extrusion line, also a perimeter spacing for 100% infill.
	float m_extrusion_flow = 0.038f; //0.029f;// Extrusion flow is derived from m_perimeter_width, layer height and filament diameter.

	// Extruder specific parameters.
    std::vector<FilamentParameters> m_filpar;

	// State of the wipe tower generator.
	unsigned int m_num_layer_changes = 0; // Layer change counter for the output statistics.
	unsigned int m_num_tool_changes  = 0; // Tool change change counter for the output statistics.

	// A fill-in direction (positive Y, negative Y) alternates with each layer.
	wipe_shape   	m_current_shape = SHAPE_NORMAL;
    size_t 	m_current_tool  = 0;
    const std::vector<std::vector<float>> wipe_volumes;

	float           m_depth_traversed = 0.f; // Current y position at the wipe tower.
    bool            m_current_layer_finished = false;
	bool 			m_left_to_right   = true;
	float			m_extra_flow      = 1.f;
	float			m_extra_spacing_wipe    = 1.f;
	float			m_extra_spacing_ramming = 1.f;

    bool is_first_layer() const { return size_t(m_layer_info - m_plan.begin()) == m_first_layer_idx; }

    // Purge row lattice of toolchange_Wipe(): row pitch and extrusion width.
    float wipe_row_spacing(bool first_layer) const { return (first_layer ? m_extra_flow : m_extra_spacing_wipe) * m_perimeter_width; }
    float wipe_line_width() const { return m_perimeter_width * m_extra_flow; }

    // Whether toolchange_Unload() rams this (old) tool out.
    bool tool_ramming_enabled(size_t tool) const { return (m_semm && m_enable_filament_ramming) || m_filpar[tool].multitool_ramming; }
    // Whether the wipe restarts at the box boundary on a fresh row below the quantized
    // ram band after ramming this (old) tool out (multi-tool gap wall; SEMM keeps the
    // stock continue-from-ram-end behavior).
    bool boundary_wipe_start_enabled(size_t tool) const { return tool_ramming_enabled(tool) && !m_semm && m_use_gap_wall; }

    // With a boundary wipe start the wipe begins on a fresh row below the quantized ram
    // band. Y offset from the box start to that first wipe row.
    float wipe_start_offset_after_ram(float ramming_depth, bool first_layer) const
    {
        return ramming_depth + wipe_row_spacing(first_layer) - (m_perimeter_width + wipe_line_width()) / 2.f;
    }

    // Tower-local entry position of a toolchange whose box starts depth_traversed into
    // the layer: the box corner, moved down to the first wipe row when the plan gives
    // it a boundary wipe start (ramming_depth > 0 iff the unload rams). tool_change()
    // enters here and compute_wall_skip_points() cuts the wall gap here, so the routed
    // entry, the gap and the wipe scrub all share one opening.
    Vec2f toolchange_entry_pos(float depth_traversed, float ramming_depth, bool first_layer) const
    {
        Vec2f pos(m_perimeter_width / 2.f, m_perimeter_width / 2.f + depth_traversed);
        if (!m_semm && m_use_gap_wall && ramming_depth > 0.f)
            pos.y() += wipe_start_offset_after_ram(ramming_depth, first_layer);
        return pos;
    }

	// Calculates extrusion flow needed to produce required line width for given layer height
	float extrusion_flow(float layer_height = -1.f) const	// negative layer_height - return current m_extrusion_flow
	{
		if ( layer_height < 0 )
			return m_extrusion_flow;
		return layer_height * ( m_perimeter_width - layer_height * (1.f-float(M_PI)/4.f)) / filament_area();
	}


	// Calculates depth for all layers and propagates them downwards
	void plan_tower();

    // With no_sparse_layers, G-code drops every plan layer that has no tool change,
    // including the object's first layer. The first layer that actually prints then
    // carries that later object-layer height. When the option is on, reprint that
    // layer at initial_layer_print_height so the tower still sits on a first-layer bead.
    void apply_no_sparse_first_layer_height();
    void apply_purge_into_brim_first_layer();

    // Goes through m_plan, calculates border and finish_layer extrusions and subtracts them from last wipe
    void save_on_last_wipe();

    // to store information about tool changes for a given layer
	struct WipeTowerInfo{
		struct ToolChange {
            size_t old_tool;
            size_t new_tool;
			float required_depth;
            float ramming_depth;
            float first_wipe_line;
            float wipe_volume;
			float wipe_volume_total;
            ToolChange(size_t old, size_t newtool, float depth=0.f, float ramming_depth=0.f, float fwl=0.f, float wv=0.f)
            : old_tool{old}, new_tool{newtool}, required_depth{depth}, ramming_depth{ramming_depth}, first_wipe_line{fwl}, wipe_volume{wv}, wipe_volume_total{wv} {}
		};
		float z;		// z position of the layer
		float height;	// layer height
		float depth;	// depth of the layer based on all layers above
		// Folded into a later, thicker layer, so this one prints nothing at all.
		bool  combined_away{false};
		float toolchanges_depth() const { float sum = 0.f; for (const auto &a : tool_changes) sum += a.required_depth; return sum; }

		std::vector<ToolChange> tool_changes;

		WipeTowerInfo(float z_par, float layer_height_par)
			: z{z_par}, height{layer_height_par}, depth{0} {}
	};

	std::vector<WipeTowerInfo> m_plan; 	// Stores information about all layers and toolchanges for the future wipe tower (filled by plan_toolchange(...))
	std::vector<WipeTowerInfo>::iterator m_layer_info = m_plan.end();

	// This sums height of all extruded layers, not counting the layers which
	// will be later removed when the "no_sparse_layers" is used.
	float m_current_height = 0.f;

    // Stores information about used filament length per extruder:
    std::vector<float> m_used_filament_length;
	std::vector<std::pair<float, std::vector<float>>> m_used_filament_length_until_layer;

    // Return the index of the toolchange whose new filament should print the layer's
    // finish extrusions (sparse infill + wall + brim), or -1 to print them with the
    // layer's incoming filament before any toolchange happens.
    int first_toolchange_to_nonsoluble_nonsupport(
            const std::vector<WipeTowerInfo::ToolChange>& tool_changes) const;

	void toolchange_Unload(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box, 
		const std::string&	 	current_material,
		const int 				old_temperature,
		const int 				new_temperature);

	void toolchange_Change(
		WipeTowerWriter2 &writer,
        const size_t		new_tool,
		const std::string& 		new_material,
		const int 				wait_for_temp,
		const bool 				wait_beside_tower);
	
	void toolchange_Load(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box);
	
	void toolchange_Wipe(
		WipeTowerWriter2 &writer,
		const WipeTower::box_coordinates  &cleaning_box,
		float wipe_volume,
        bool interface_layer,
        bool priming = false,
        bool fill_box = false);


    Polygon generate_support_rib_wall(WipeTowerWriter2&                 writer,
                                      const WipeTower::box_coordinates& wt_box,
                                      double                 feedrate,
                                      bool                   first_layer,
                                      bool                   rib_wall,
                                      bool                   extrude_perimeter);

    Polygon generate_rib_polygon(const WipeTower::box_coordinates& wt_box);

    // Designed centreline of this layer's outer wall (rib, rectangle or cone), before the
    // support clamp. Not extruded.
    Polygon desired_wall_polygon(WipeTowerWriter2& writer);
    Polygon make_cone_wall_polygon(const WipeTower::box_coordinates& wt_box) const;
    // Pull `desired` back onto m_last_outer_wall. The centreline may move by at most half a
    // bead (a small overhang that still overlaps the previous bead). Returns local coordinates.
    Polygon clamp_wall_to_support(Polygon desired) const;
    void extrude_one_wall(WipeTowerWriter2& writer, const Polygon& poly, float feedrate, bool gap);
    // Solid fill of the cone's ears. First layer only; the upper cone is a wall on that fill.
    void extrude_cone_ear_infill(WipeTowerWriter2& writer, const Polygon& poly,
                                 const WipeTower::box_coordinates& wt_box, float feedrate, float spacing);
    // First printed layer only. No-op once this layer has already anchored the brim.
    void extrude_first_layer_brim(WipeTowerWriter2& writer);

    // Two wall loops after the infill: inner first (welds to the purge), then the outer loop
    // held on the previous layer's wall. Returns the outer centreline for the wipe path.
    Polygon extrude_tower_shell(WipeTowerWriter2& writer, bool first_layer);

    // Lay the brim loops around the tower outline (first layer only) and record the brim width
    // and first-layer bounding box the Print object needs for the skirt and the preview box.
    // `poly` comes in as the tower outline and comes back as the outermost brim loop, which the
    // caller uses to place the wipe path.
    void extrude_brim(WipeTowerWriter2& writer, Polygon& poly, float spacing);
    void prepare_purge_into_brim(WipeTowerWriter2& writer);
    bool extrude_purge_brim_for_tool(WipeTowerWriter2& writer, size_t tool);

    void compute_wall_skip_points();

    // --- Multimaterial tower ---------------------------------------------------------------
    // Decide whether the finished plan can use the multimaterial layout, and which filament
    // gets the shell and which the core.
    void mm_activate();
    // Size the tower for the multimaterial layout: every region deep enough for the whole purge
    // its filament takes on the busiest layer. Replaces plan_tower() while it is active.
    void mm_plan_tower();
    // Row pitch of the core's purge rows. Fixed for the whole tower, so unlike the stock tower
    // the first layer uses the same lattice - the shell/core boundary must not move by layer.
    float mm_row_pitch() const { return m_extra_spacing_wipe * m_perimeter_width; }
    // Centerline rectangle of shell loop `loop`; loop 0 is the tower's outer wall.
    WipeTower::box_coordinates mm_shell_loop_box(int loop, float outer_depth) const;
    float mm_shell_loop_length(int loop, float outer_depth) const;
    // Centerline bounds of the core's purge rows, half a line width clear of the shell.
    WipeTower::box_coordinates mm_core_box(float outer_depth) const;
    int   mm_core_row_count(float outer_depth) const;
    float mm_core_row_length(float outer_depth) const;
    // Loops / rows still owed to purge `volume`, capped at what the region has left to lay down.
    int   mm_units_for_volume(bool shell, float volume, int done, float outer_depth, float layer_height) const;
    void  mm_extrude_shell(WipeTowerWriter2& writer, int loops, bool first_layer);
    void  mm_extrude_core(WipeTowerWriter2& writer, int rows, bool first_layer);
    void  mm_extrude_region(WipeTowerWriter2& writer, int units, bool first_layer);
    // The layer's incoming filament laying down its own region, without a toolchange.
    WipeTower::ToolChangeResult mm_region_layer(int units);
    // A toolchange that purges the new filament into that filament's own region.
    WipeTower::ToolChangeResult mm_tool_change(size_t new_tool, int units);
    void mm_generate_layer(const WipeTowerInfo& layer, std::vector<WipeTower::ToolChangeResult>& layer_result);

    // Computes the depth reserved for a toolchange (shared by plan_toolchange() and the
    // rib-wall square-tower replanning in generate()).
    WipeTowerInfo::ToolChange set_toolchange(size_t old_tool, size_t new_tool, float layer_height, float wipe_volume, bool first_layer_plan);
};




} // namespace Slic3r

#endif // slic3r_GCode_WipeTower_hpp_ 
