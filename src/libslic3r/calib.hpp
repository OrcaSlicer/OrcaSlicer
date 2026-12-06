#pragma once
#include "Point.hpp"
#include <math.h>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>
#include <utility>
#include <memory>
#define calib_pressure_advance_dd

#include "GCodeWriter.hpp"
#include "PrintConfig.hpp"
#include "BoundingBox.hpp"
#include "CustomGCode.hpp"

namespace Slic3r {

class Model;
class ModelObject;
class PresetCollection;

enum class CalibMode : int {
    Calib_None = 0,
    Calib_PA_Line,
    Calib_PA_Pattern,
    Calib_PA_Tower,
    Calib_Auto_PA_Line,
    Calib_Flow_Rate,
    Calib_Temp_Tower,
    Calib_Vol_speed_Tower,
    Calib_VFA_Tower,
    Calib_Retraction_tower,
    Calib_Input_shaping_freq,
    Calib_Input_shaping_damp,
    Calib_Cornering
};

enum class CalibState { Start = 0, Preset, Calibration, CoarseSave, FineCalibration, Save, Finish };

struct Calib_Params
{
    Calib_Params() : mode(CalibMode::Calib_None){};
    // 0-based filament the test prints with, and the extruder printing it.
    int filament_id = 0;
    int extruder_id = 0;
    double    start = 0.0, end = 1.0, step = 0.1;
    bool      print_numbers = false;
    double freqStartX = 0.0, freqEndX = 1.0, freqStartY = 0.0, freqEndY = 1.0;
    int test_model = 0;
    std::string shaper_type;
    std::vector<double> accelerations;
    std::vector<double> speeds;
    // Resolved layer height for the VFA tower (0 = auto: nozzle_diameter / 2). Each speed block is a
    // fixed number of layers tall, so this also determines the physical block height / tower height.
    double vfa_layer_height = 0.0;
    // Scale the calibration model to the nozzle diameter and set the layer height accordingly (temp tower / VFA).
    // When false the 0.4 mm / 0.2 mm reference model is printed as-is.
    bool nozzle_based_resize = true;

    CalibMode mode;
};

// Number of printed layers per speed block in the VFA tower. The base model has 5 mm blocks designed
// for a 0.2 mm layer height (0.4 mm nozzle), i.e. 25 layers per block.
static constexpr int vfa_layers_per_block = 25;
static constexpr double vfa_base_block_height = 5.0;
static constexpr double vfa_base_nozzle_diameter = 0.4;

// ---- Rules of the Calibration menu's dialogs, shared with automation ----------------------------

// Whether the printer corners by junction deviation (Marlin 2 with machine_max_junction_deviation set)
// rather than by classic jerk.
bool has_junction_deviation(const DynamicPrintConfig& printer);

// The values a calibration dialog opens with for `mode`: start, end and step, and for input shaping the
// frequencies and damping. The pressure advance ones are the Bowden extruder's when `bowden`; cornering's
// are junction deviation or jerk values, as the printer corners.
Calib_Params calib_default_params(CalibMode mode, const DynamicPrintConfig& printer, bool bowden = false);

// A temperature tower's start and end, as its dialog takes them when a field loses focus: brought into
// the range a tower is made for, then rounded down to the tower's blocks.
inline constexpr double kCalibTempMin = 155., kCalibTempMax = 500., kCalibTempBlock = 5.;
double clamp_calib_temp(double temperature);
double round_calib_temp(double temperature);

// The first rule of its dialog that `params` breaks for its mode on `printer`, in the order the dialog
// checks them. Each dialog shows its own message for the error.
enum class CalibParamsError { None, Range, Damping, AccelBelowSpeed, BeltMethod };
CalibParamsError check_calib_params(const Calib_Params& params, const DynamicPrintConfig& printer);

// The cornering test's largest accepted end value, and the one above which its dialog warns of layer
// shifts: junction deviation in mm, or jerk in mm/s.
std::pair<double, double> cornering_end_limits(const DynamicPrintConfig& printer);

// The belt printer temperature tower of the "Overhang" model (test_model 1) for the range of `params`:
// only the ranges it was embossed for have one, so the file may not exist.
std::string belt_temp_tower_asset(const Calib_Params& params);

// How a VFA tower's end speed fits the filament's maximum volumetric speed. The slicer caps the outer
// wall speed there, so the blocks above the cap would all print at one speed.
struct VfaSpeedFit
{
    enum Kind {
        Fits,
        ReducedLayerHeight, // a smaller layer height reaches the end speed: print at layer_height
        LoweredEnd,         // even the smallest one does not: print at layer_height up to end
        Clamped,            // not adjusted: the upper blocks print at speed_limit
    };
    Kind   kind          = Fits;
    double max_vol_speed = 0.; // the filament's limit, mm³/s
    double default_lh    = 0.; // the layer height the tower prints at unadjusted
    double speed_limit   = 0.; // the outer wall speed the limit allows at default_lh
    double layer_height  = 0.;
    double end           = 0.;
};

// The layer heights of the process presets compatible with the printer, within its layer height limits,
// smallest first: what VFA's auto-adjust may lower the layer height to.
std::vector<double> vfa_candidate_layer_heights(const PresetCollection& prints, const DynamicPrintConfig& printer, int extruder_id);

// The VFA dialog's auto-adjust: with `auto_adjust` and the model scaled to the nozzle, the largest
// candidate layer height at or below the default that reaches the end speed, else the smallest one with
// the end speed lowered to a step multiple it reaches; otherwise, or without candidates, Clamped.
VfaSpeedFit fit_vfa_speed(const Calib_Params& params, const DynamicPrintConfig& printer, const DynamicPrintConfig& print,
                          const DynamicPrintConfig& filament, bool auto_adjust, const std::vector<double>& candidate_layer_heights);

enum FlowRatioCalibrationType {
    COMPLETE_CALIBRATION = 0,
    FINE_CALIBRATION,
};

class X1CCalibInfos
{
public:
    struct X1CCalibInfo
    {
        int         extruder_id = 0;
        int         tray_id;
        int         ams_id = 0;
        int         slot_id = 0;
        int         bed_temp;
        ExtruderType        extruder_type{ExtruderType::etDirectDrive};
        NozzleVolumeType    nozzle_volume_type = NozzleVolumeType::nvtStandard;
        int         nozzle_temp;
        float       nozzle_diameter;
        std::string filament_id;
        std::string setting_id;
        float       max_volumetric_speed;
        float       flow_rate = 0.98f; // for flow ratio
    };

    std::vector<X1CCalibInfo> calib_datas;
    CalibMode                 cali_mode{ CalibMode::Calib_None };
};

class CaliPresetInfo
{
public:
    int         tray_id;
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type{nvtStandard};
    BedType     bed_type{btDefault};
    float       nozzle_diameter;
    int         nozzle_pos_id{-1};
    std::string nozzle_sn;
    std::string filament_id;
    std::string setting_id;
    std::string name;
};

struct PrinterCaliInfo
{
    std::string                 dev_id;
    bool                        cali_finished = true;
    float                       cache_flow_ratio;
    std::vector<CaliPresetInfo> selected_presets;
    FlowRatioCalibrationType    cache_flow_rate_calibration_type = FlowRatioCalibrationType::COMPLETE_CALIBRATION;
};

class PACalibResult
{
public:
    enum CalibResult {
        CALI_RESULT_SUCCESS = 0,
        CALI_RESULT_PROBLEM = 1,
        CALI_RESULT_FAILED  = 2,
    };
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int         tray_id = 0;
    int         ams_id = 0;
    int         slot_id = 0;
    int         cali_idx = -1;
    int         nozzle_pos_id = -1; //-1 means no nozzle pos
    float       nozzle_diameter;
    std::string nozzle_sn;
    std::string filament_id;
    std::string setting_id;
    std::string name;
    float       k_value    = 0.0;
    float       n_coef     = 0.0;
    int         confidence = -1; // 0: success  1: uncertain  2: failed
};

struct PACalibIndexInfo
{
    int         extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int         tray_id = 0;
    int         ams_id = 0;
    int         slot_id = 0;
    int         cali_idx = -1; // -1 means default
    int         nozzle_pos_id = -1; //-1 means no nozzle pos
    float       nozzle_diameter;
    std::string nozzle_sn;
    std::string filament_id;
};

struct PACalibExtruderInfo
{
    int              extruder_id = 0;
    NozzleVolumeType nozzle_volume_type;
    int              nozzle_pos_id = -1; //-1 means no nozzle pos
    float            nozzle_diameter;
    std::string      nozzle_sn;
    std::string      filament_id = "";
    bool             use_extruder_id{true};
    bool             use_nozzle_volume_type{true};
};

struct PACalibTabInfo
{
    float pa_calib_tab_nozzle_dia;
    int   extruder_id;
    NozzleVolumeType nozzle_volume_type;
};

class FlowRatioCalibResult
{
public:
    int         tray_id;
    float       nozzle_diameter;
    std::string filament_id;
    std::string setting_id;
    float       flow_ratio;
    int         confidence; // 0: success  1: uncertain  2: failed
};

struct DrawBoxOptArgs
{
    DrawBoxOptArgs(int num_perimeters, double height, double line_width, double speed)
        : num_perimeters{num_perimeters}, height{height}, line_width{line_width}, speed{speed} {};
    DrawBoxOptArgs() = default;

    bool   is_filled{false};
    int    num_perimeters;
    double height;
    double line_width;
    double speed;
    double e_per_mm{0.}; // 0: extrude with the test filament's settings
};
class CalibPressureAdvance
{
public:
    static float find_optimal_PA_speed(const DynamicPrintConfig &config, double line_width, double layer_height, int extruder_id = 0, int filament_idx = 0);

protected:
    CalibPressureAdvance()  = default;
    CalibPressureAdvance(const DynamicPrintConfig& config) : m_config(config){};
    CalibPressureAdvance(const FullPrintConfig &config) { m_config.apply(config); };
    ~CalibPressureAdvance() = default;

    enum class DrawDigitMode { Left_To_Right, Bottom_To_Top };

    void delta_scale_bed_ext(BoundingBoxf &bed_ext) const { bed_ext.scale(1.0f / 1.41421f); }

    void refresh_writer(std::shared_ptr<GCodeWriter> &writer, bool is_bbl_machine, unsigned int filament_id, const Vec3d &origin);
    std::string move_to(Vec2d pt, GCodeWriter &writer, std::string comment = std::string(), double z = 0, double layer_height = -1);
    double e_per_mm(double line_width, double layer_height, float nozzle_diameter, float filament_diameter, float print_flow_ratio) const;
    double speed_adjust(int speed) const { return speed * 60; };

    std::string convert_number_to_string(double num, unsigned precision = 0) const;
    double      number_spacing() const { return m_digit_segment_len + m_digit_gap_len; };
    std::string draw_digit(double                              startx,
                           double                              starty,
                           char                                c,
                           CalibPressureAdvance::DrawDigitMode mode,
                           double                              line_width,
                           double                              e_per_mm,
                           GCodeWriter                        &writer);
    std::string draw_number(double                              startx,
                            double                              starty,
                            double                              value,
                            CalibPressureAdvance::DrawDigitMode mode,
                            double                              line_width,
                            double                              e_per_mm,
                            double                              speed,
                            GCodeWriter                        &writer);

    std::string draw_line(GCodeWriter       &writer,
                          Vec2d              to_pt,
                          double             line_width,
                          double             layer_height,
                          double             speed,
                          const std::string &comment  = std::string(),
                          double             e_per_mm = 0.);
    std::string draw_box(GCodeWriter &writer, double min_x, double min_y, double size_x, double size_y, DrawBoxOptArgs opt_args);

    double to_radians(double degrees) const { return degrees * M_PI / 180; };
    double get_distance(Vec2d from, Vec2d to) const;

    Vec3d m_last_pos;
    DynamicPrintConfig m_config;
    // Filament the test prints with and its extruder, 0 based.
    int m_filament_idx{0};
    int m_extruder_idx{0};

    const double m_encroachment{1. / 3.};
    DrawDigitMode                m_draw_digit_mode{DrawDigitMode::Left_To_Right};
    const double                 m_digit_segment_len{2};
    const double                 m_digit_gap_len{1};
    const std::string::size_type m_max_number_len{5};
    std::string::size_type       m_number_len{m_max_number_len}; /* Current length of number labels */
};

class CalibPressureAdvanceBatch
{
public:
    virtual ~CalibPressureAdvanceBatch() = default;

    virtual std::unique_ptr<CalibPressureAdvanceBatch> clone() const      = 0;
    virtual double handle_xy_size() const                                 = 0;
    virtual double handle_spacing() const                                 = 0;
    virtual Vec3d handle_pos_offset() const                               = 0;
    virtual double print_size_x() const                                   = 0;
    virtual double print_size_y() const                                   = 0;
    virtual double max_layer_z() const                                    = 0;
    virtual const char* object_name_prefix() const                        = 0;
    virtual Vec3d get_start_offset()                                      = 0;
    virtual CustomGCode::Info generate_custom_gcodes(const DynamicPrintConfig& config,
                                                     bool is_bbl_machine,
                                                     const ModelObject& object,
                                                     const Vec3d& origin) = 0;
};

class CalibPressureAdvanceLine : public CalibPressureAdvance, public CalibPressureAdvanceBatch
{
public:
    CalibPressureAdvanceLine(
        const Calib_Params& params, const DynamicPrintConfig& config, bool is_bbl_machine, const ModelObject& object, const Vec3d& origin);
    ~CalibPressureAdvanceLine() override = default;

    std::unique_ptr<CalibPressureAdvanceBatch> clone() const override { return std::make_unique<CalibPressureAdvanceLine>(*this); }
    double handle_xy_size() const override { return m_handle_xy_size; }
    double handle_spacing() const override { return m_handle_spacing; }
    Vec3d handle_pos_offset() const override;
    double print_size_x() const override;
    double print_size_y() const override;
    double max_layer_z() const override;
    const char* object_name_prefix() const override { return "pa_line_"; }
    Vec3d get_start_offset() override { return m_starting_point; }
    CustomGCode::Info generate_custom_gcodes(const DynamicPrintConfig& config,
                                             bool is_bbl_machine,
                                             const ModelObject& object,
                                             const Vec3d& origin) override;
    CustomGCode::Info generate_custom_gcodes(const DynamicPrintConfig& config,
                                             bool is_bbl_machine,
                                             const ModelObject& object,
                                             const Vec3d& origin,
                                             bool follows_another_test);

    const double &line_width() { return m_line_width; };

private:
    void refresh_setup(const DynamicPrintConfig& config, bool is_bbl_machine, const ModelObject& object, const Vec3d& origin);
    int num_lines() const;
    double label_box_width() const;
    double label_box_height() const;
    double label_box_y_offset() const;
    double number_layer_height() const;
    double flow_val() const;

    Calib_Params m_params;
    std::shared_ptr<GCodeWriter> m_writer{std::make_shared<GCodeWriter>()};
    Vec3d m_starting_point;

    double m_nozzle_diameter{0.4};
    double m_slow_speed{20.0}, m_fast_speed{100.0};

    double m_height_layer{0.2};
    double m_line_width{0.6};
    double m_number_line_width{0.48};
    const double m_space_y{3.5};

    double m_length_short{20.0}, m_length_long{40.0};
    const double m_handle_xy_size{5.0};
    const double m_handle_spacing{1.2};
    const double m_label_padding{1.0};
};

struct SuggestedConfigCalibPAPattern
{
    const std::vector<std::pair<std::string, std::vector<double>>> floats_pairs{{"initial_layer_speed", {30}}};

    const std::vector<std::pair<std::string, double>> nozzle_ratio_pairs{{"line_width", 112.5}, {"initial_layer_line_width", 140}};

    const std::vector<std::pair<std::string, int>> int_pairs{{"skirt_loops", 0}, {"wall_loops", 3}};

    const std::pair<std::string, BrimType> brim_pair{"brim_type", BrimType::btNoBrim};
};

class CalibPressureAdvancePattern : public CalibPressureAdvance, public CalibPressureAdvanceBatch
{
    friend struct DrawBoxOptArgs;

public:
    CalibPressureAdvancePattern(
        const Calib_Params &params, const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin);

    std::unique_ptr<CalibPressureAdvanceBatch> clone() const override { return std::make_unique<CalibPressureAdvancePattern>(*this); }
    double handle_xy_size() const override { return m_handle_xy_size; };
    double handle_spacing() const override { return m_handle_spacing; };
    Vec3d handle_pos_offset() const override;
    double print_size_x() const override { return object_size_x() + pattern_shift(); };
    double print_size_y() const override { return object_size_y(); };
    double max_layer_z() const override { return height_first_layer() + ((m_num_layers - 1) * height_layer()); };
    const char* object_name_prefix() const override { return "pa_pattern_"; }
    double flow_val() const;

    CustomGCode::Info generate_custom_gcodes(const DynamicPrintConfig& config,
                                             bool is_bbl_machine,
                                             const ModelObject& object,
                                             const Vec3d& origin) override;

    void set_start_offset(const Vec3d &offset);
    Vec3d get_start_offset() override;

protected:
    // todo multi_extruders:
    double speed_first_layer() const { return m_config.get_abs_value_at("initial_layer_speed", m_params.extruder_id); };
    double speed_perimeter() const { return m_config.get_abs_value_at("outer_wall_speed", m_params.extruder_id); };
    double accel_perimeter() const { return m_config.get_abs_value_at("outer_wall_acceleration", m_params.extruder_id); }
    double line_width_first_layer() const;
    double line_width() const;
    int    wall_count() const { return m_config.option<ConfigOptionInt>("wall_loops")->value; };

private:
    void refresh_setup(const DynamicPrintConfig &config, bool is_bbl_machine, const ModelObject &object, const Vec3d &origin);
    void _refresh_starting_point(const ModelObject &object);

    double    height_first_layer() const { return m_config.option<ConfigOptionFloat>("initial_layer_print_height")->value; };
    double    height_z_offset() const { return m_config.option<ConfigOptionFloat>("z_offset")->value; };
    double    height_layer() const { return m_config.option<ConfigOptionFloat>("layer_height")->value; };
    const int get_num_patterns() const { return std::ceil((m_params.end - m_params.start) / m_params.step + 1); }

    /*
    from slic3r documentation: spacing = extrusion_width - layer_height * (1 - PI/4)
    "spacing" = center-to-center distance of adjacent extrusions, which partially overlap
        https://manual.slic3r.org/advanced/flow-math
        https://ellis3dp.com/Print-Tuning-Guide/articles/misconceptions.html#two-04mm-perimeters--08mm
    */
    double line_spacing() const { return line_width() - height_layer() * (1 - M_PI / 4); };
    double line_spacing_first_layer() const { return line_width_first_layer() - height_first_layer() * (1 - M_PI / 4); };
    double line_spacing_angle() const { return line_spacing() / std::sin(to_radians(m_corner_angle) / 2); };

    double object_size_x() const;
    double object_size_y() const;
    double frame_size_y() const { return std::sin(to_radians(double(m_corner_angle) / 2)) * m_wall_side_length * 2; };

    double glyph_start_x(int pattern_i = 0) const;
    double glyph_length_x() const;
    double glyph_tab_max_x() const;
    double max_numbering_height() const;
    size_t max_numbering_length() const;

    double pattern_shift() const;

    // A copy: the pattern outlives the call that made it and is read again whenever the plate is
    // sliced, while callers pass params that may be temporaries.
    const Calib_Params m_params;

    // Belt printers get belt kinematics installed on it (refresh_writer);
    // shared_ptr keeps the class copyable — the writer is rebuilt by
    // refresh_setup() before every use anyway.
    std::shared_ptr<GCodeWriter> m_writer{std::make_shared<GCodeWriter>()};
    Vec3d              m_starting_point;
    bool               m_is_start_point_fixed = false;

    const double m_handle_xy_size{5};
    const double m_handle_spacing{1.2};
    const int    m_num_layers{4};

    const double m_wall_side_length{30.0};
    const int    m_corner_angle{90};
    const int    m_pattern_spacing{2};

    const double m_glyph_padding_horizontal{1};
    const double m_glyph_padding_vertical{1};
};

} // namespace Slic3r
