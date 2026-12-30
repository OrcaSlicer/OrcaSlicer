#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r {

// Geometry of the composite head the G-code was written for, see FiberStrandSettings.
struct FiberHead
{
    double contact_radius           = 1.2;
    double contact_radius_after_cut = 1.8;
    double cut_distance             = 58.;
};

// Marks a strand whose curves are laid without swings of the nozzle. The check follows the fiber along such a strand like a
// rope behind the nozzle, and has stricter rules for it.
constexpr const char *SMOOTH_FIBER_TAG = "; Smooth fiber curves";

struct FiberViolation
{
    // R1 to R13, numbered as in scripts/fibre_check.py.
    int         rule;
    // Line of the G-code, counted from 1.
    size_t      line;
    std::string text;
};

// Check finished G-code with continuous fiber for the FibreSeeker 3. This is the "orca" rule set of
// scripts/fibre_check.py: it works out from the moves alone where the fiber ends up and knows nothing about
// how the strands were planned or written. Keep the two in step.
std::vector<FiberViolation> check_fiber_gcode(std::string_view gcode, const FiberHead &head = {});

// Does the fiber path bend too tightly (rule R9)? `points` is where the fiber lies, in mm.
// With `closed`, the last point is followed by the first one, which must not be repeated.
bool fiber_path_bends_too_tightly(const std::vector<std::pair<double, double>> &points, bool closed);

// Where the fiber of the first strand in `gcode` ends up, for strands with SMOOTH_FIBER_TAG.
std::vector<std::pair<double, double>> smooth_fiber_path(std::string_view gcode, const FiberHead &head = {});

} // namespace Slic3r
