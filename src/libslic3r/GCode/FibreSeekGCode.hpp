#ifndef slic3r_GCode_FibreSeekGCode_hpp_
#define slic3r_GCode_FibreSeekGCode_hpp_

#include "FiberStrandEmitter.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

class PrintConfig;

// The macros and the fan ports of the printer fix what each tool is.
constexpr int FIBRESEEK_FIBER_TOOL   = 0;
constexpr int FIBRESEEK_PLASTIC_TOOL = 1;

// What the printer shows about a file and prepares for it: how much material it needs, how long it takes.
struct FibreSeekPrintInfo
{
    struct Material
    {
        std::string name;
        double      nozzle_diameter = 0.; // mm
        double      length          = 0.; // m
        double      volume          = 0.; // cm3
        double      weight          = 0.; // g
        double      cost            = 0.;
    };
    Material matrix;
    Material plastic;
    double   time         = 0.; // s
    double   layer_height = 0.; // mm
};

// Parameters of the FibreSeeker 3 G-code dialect.
struct FibreSeekOptions
{
    // Tool that is active before the first T command, or -1 if the G-code always selects one.
    // OrcaSlicer writes no T command at all when a print uses only the first extruder.
    int    initial_tool = -1;
    // Nozzle temperatures in degrees Celsius. 0 disables the temperature commands for that tool.
    int    fiber_temperature = 270;
    int    plastic_temperature = 240;
    // Temperatures of the tool being left behind.
    int    fiber_standby_temperature = 100;
    int    plastic_standby_temperature = 150;
    // Filament pulled back when a tool is left. The matrix filament is fed again by the next strand.
    double plastic_toolchange_retract = 5.;
    double matrix_toolchange_retract = 4.;
    // The bed is lowered this much for a tool change, on top of what the macros of the printer add.
    double toolchange_lift = 5.;
    // Whether to emit the Klipper/FibreSeek preamble settings.
    bool   emit_preamble = true;
    // Chord tolerance used when replacing G2/G3 with linear segments.
    double arc_tolerance = 0.005;
    // Written at the end of the file, together with the size of the print.
    std::optional<FibreSeekPrintInfo> print_info;
};

// Rewrite standard Klipper-flavored OrcaSlicer G-code into the dialect emitted by FibreSeek Rocket Slicer:
// layer and feature comments, fan ports, tool changes and the preamble. Strands written by
// emit_fiber_strand() pass through. FibreSeekExtension calls it.
//
// Throws SlicingError if the fiber tool extrudes with E words. A fiber strand has to be planned as a whole,
// which is not possible from finished extrusion moves, so nothing is written instead of something unsafe.
//
// new_lines receives for every line of the input the number of the last line written for it, or of the line before if
// it was dropped. Lines count from 1 and new_lines[0] stands for the first one.
std::string fibreseek_transform_gcode(const std::string &input, const FibreSeekOptions &options, std::vector<size_t> *new_lines = nullptr);

// Geometry of the composite head. Speeds and the matrix flow depend on the region and the layer.
FiberStrandSettings fiber_strand_settings(const PrintConfig &config);

} // namespace Slic3r

#endif // slic3r_GCode_FibreSeekGCode_hpp_
