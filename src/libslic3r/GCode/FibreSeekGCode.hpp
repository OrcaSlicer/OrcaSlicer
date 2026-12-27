#ifndef slic3r_GCode_FibreSeekGCode_hpp_
#define slic3r_GCode_FibreSeekGCode_hpp_

#include <string>

namespace Slic3r {

// Parameters of the FibreSeek 3 continuous-fiber G-code dialect. All defaults
// match the measured constants in the community FibreSeeker reference files
// (54.8 mm cut tail, 55 mm restart feed, V = U * P).
struct FibreSeekOptions
{
    // Extruder that drives the CFC (fiber) head. Its extrusion moves are
    // rewritten from E to U (fiber) + V (matrix) + P (matrix/fiber ratio).
    int    fiber_tool = 0;
    // Fiber feed per millimeter of toolpath.
    double fiber_per_mm = 1.0;
    // P word: matrix feed per fiber feed, V = U * P.
    double matrix_ratio = 0.034;
    // Tail length reported after the cutter fires.
    double tail_length = 54.8;
    // Fiber restart feed at the beginning of every fiber segment.
    double restart_feed = 55.0;
    // Matrix retract (V) at the end of every fiber segment.
    double retract_length = 1.0;
    // Matrix retract (V) when switching away from the fiber tool.
    double toolchange_retract_length = 4.0;
    // Matrix prime (V) at the start of every fiber segment.
    double matrix_prime = 4.0;
    // Port selector for the part-cooling fan in M106 P<n> S<speed>.
    int    part_fan_port = 1;
    // Nozzle temperatures in degrees Celsius for the fiber and plastic tools.
    // Set from the active filament presets during export; 0 disables the
    // temperature commands for that tool.
    int    fiber_temperature = 270;
    int    plastic_temperature = 240;
    // Standby/cooling temperature written for the tool being left behind.
    int    standby_temperature = 150;
    // Whether to emit the Klipper/FibreSeek preamble settings.
    bool   emit_preamble = true;
    // Chord tolerance used when replacing G2/G3 with linear segments.
    double arc_tolerance = 0.005;
    // Upper bound for fiber deposition feed rate (mm/min). Fiber feeds are slow
    // (F300 to F900 in the reference files); faster toolpath speeds are clamped.
    double max_fiber_feedrate = 900.0;

    // Per-band overrides of the knobs above, keyed by absolute Z range.
    // Populated from PrintObjectRegions::LayerRangeRegions.config (the resolved
    // per-range DynamicPrintConfig that Setting Overrides produce); bands are
    // matched against the current Z of each move, and moves outside every band
    // fall back to the global values so a missing entry never breaks slicing.
    struct LayerKnobs {
        double matrix_ratio   = 0.0;   // 0 = use global
        double fiber_per_mm   = 0.0;   // 0 = use global
        int    part_fan_port  = -1;    // -1 = use global
    };
    struct LayerBand {
        double      z_min = 0.0;
        double      z_max = 0.0;
        LayerKnobs  knobs;
    };
    std::vector<LayerBand> layer_bands;

    // Continuous fiber tow cannot bend tighter than its minimum radius; sharp
    // toolpath corners are blended into chord-approximated fillets of at least
    // this radius before emission (see blend_corners). max_arc_segment_length
    // bounds the chords used to approximate each fillet arc.
    double min_arc_radius       = 4.0;
    double max_arc_segment_length = 8.0;

    const LayerKnobs& knobs_for_z(double z) const {
        static const LayerKnobs kGlobal{};
        for (const LayerBand &band : layer_bands)
            if (z >= band.z_min && z <= band.z_max)
                return band.knobs;
        return kGlobal;
    }
};

// Rewrite standard Klipper-flavored OrcaSlicer G-code into the dialect emitted
// by FibreSeek Rocket Slicer. The transformation is deterministic and pure.
//
// Equivalent to what GCode::do_export() calls when gcode_flavor == gcfFibreSeek:
// converts fiber-tool moves to U/V/P, brackets every fiber segment with the
// M1001/M1002/M2800 cut lifecycle, rewrites layer and feature comments, fans
// to M106 P<n> S<speed>, and adds the FibreSeek preamble.
std::string fibreseek_transform_gcode(const std::string &input, const FibreSeekOptions &options);

} // namespace Slic3r

#endif // slic3r_GCode_FibreSeekGCode_hpp_
