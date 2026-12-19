#pragma once

#include <string>
#include <vector>

namespace Slic3r::LayerAlignment {

// Integer micrometres in the shared print coordinate system. The first
// layer is fixed independently of the limits for the remaining layers.
using Z = int;

struct Settings {
    Z first;
    Z min;
    Z max;
    Z nominal;
};

struct Surface {
    Z    z;
    bool locked = false;
};

struct Result {
    std::vector<Z>    layers;     // Top Zs up to the last match, excluding the bed.
    std::vector<Z>    aligned;    // Nearest top per input, in original order.
    std::vector<Z>    deviation;  // Aligned minus requested. Positive means higher.
    std::vector<bool> shared;     // Distinct requests map to the same top.
    std::string       error;      // Empty on success. Never return a partial plan.

    // Recompute after inserting Adaptive layers or preserving event intervals.
    void update_matches(const std::vector<Surface> &surfaces);
};

Result failure(const std::string &message);

// Minimize worst then total absolute Z error across distinct heights, then
// total thickness change from nominal, then the number of changed layers.
// Combining objects is a union of their targets, not a vote by face count.
// A request at zero is the bed and should be removed by the geometry reader.
Result optimize(const Settings &settings, const std::vector<Surface> &surfaces);

// Keep the optimal surface matches, redistributing the existing Adaptive
// layers between them. Reference tops include the fixed first layer.
Result optimize_adaptive(const Settings &settings, const std::vector<Surface> &surfaces,
                         const std::vector<Z> &reference);

// Orca's flat (Z, thickness) pairs in mm, for a fixed first layer with no
// raft or Z shrinkage. Clip to the actual mesh height (including a curved
// tip), continuing at nominal thickness above the last requested plane.
std::vector<double> layer_height_profile(const Result &plan, Z nominal, double object_height_mm);

} // namespace Slic3r::LayerAlignment
