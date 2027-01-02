#pragma once

#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"

#include <map>
#include <optional>
#include <vector>

class wxWindow;

namespace Slic3r {
namespace GUI {

std::optional<std::map<int, int>> clipboard_filament_mapping(wxWindow* parent, const ClipboardFilamentReferences& references,
    const std::vector<ClipboardFilament>& source, const std::vector<ClipboardFilament>& target, bool keep_unmatched_slots = false);

} // namespace GUI
} // namespace Slic3r
