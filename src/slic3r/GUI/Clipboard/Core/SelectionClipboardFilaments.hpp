#pragma once

#include "SelectionClipboard.hpp"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace Slic3r {

// Both project slot lists and mappings use zero-based indices.
struct ClipboardFilament
{
    std::string preset;
    std::string type;
    std::string colour;

    bool mixed = false;
    std::vector<unsigned int> components; // One-based physical slots, in blend order.
    std::string ratios;
    bool gradient = false;
    std::string gradient_range;
    std::string gradient_curve;
    bool per_part = false;

    bool operator==(const ClipboardFilament& other) const;
};

struct ClipboardFilamentReferences
{
    std::set<int> slots;
    std::set<int> physical_only;
};

ClipboardFilamentReferences selection_filament_references(const SelectionClipboard& selection);

// Seed the mapping with unambiguous matches. Components are resolved before blends.
// A local paste may keep an unresolved reference at its original eligible slot.
std::map<int, int> match_selection_filaments(const ClipboardFilamentReferences& references,
                                             const std::vector<ClipboardFilament>& source,
                                             const std::vector<ClipboardFilament>& target, bool keep_unmatched_slots = false);

std::vector<int> eligible_clipboard_filament_slots(int from, const ClipboardFilamentReferences& references,
                                                   const std::vector<ClipboardFilament>& target);

// Validation finishes before any part of the selection is changed.
bool remap_selection_filaments(SelectionClipboard& selection, const std::map<int, int>& mapping,
                               const std::vector<ClipboardFilament>& target);

} // namespace Slic3r
