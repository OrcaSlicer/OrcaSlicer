#ifndef slic3r_GCode_SmoothZSpeed_hpp_
#define slic3r_GCode_SmoothZSpeed_hpp_

#include <string>

namespace Slic3r {

// Smooth the outer wall speed series along Z, the way Bambu Studio and Creality Print do
// (their libslic3r/GCode/Smoothing.cpp): seed every layer with its own fastest outer wall
// feedrate, relax that series with a gaussian kernel across layers, then lower any outer wall
// move that runs faster than its layer's relaxed value.
//
// Speeds only ever go down, overhang walls are never touched, and the first layer is left alone,
// so enabling this can never make a wall print faster than with it off.
//
// Takes the whole G-code and returns it with the outer wall feedrates rewritten. Feedrates are
// read from and written to the code part of a line only, so comments and thumbnail payloads are
// never touched, and every line keeps the terminator it came with.
std::string smooth_wall_speeds_along_z(std::string gcode);

} // namespace Slic3r

#endif
