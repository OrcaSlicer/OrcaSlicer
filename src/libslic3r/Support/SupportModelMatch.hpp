#pragma once

#include <functional>

namespace Slic3r {

class PrintObject;

// Hands the support that touches the model to the filament of the model surface it touches
// (support_match_model_filament): the support and raft interface, and where the support base
// meets the model without one, as at the tips of tree supports, the base layers next to the model.
// Runs on the generated support layers and moves those extrusions into MatchedSupport collections.
void match_support_to_model(PrintObject &object, const std::function<void()> &throw_on_cancel);

} // namespace Slic3r
