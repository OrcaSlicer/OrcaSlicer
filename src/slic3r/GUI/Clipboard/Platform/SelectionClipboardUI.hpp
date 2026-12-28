#pragma once

#include "slic3r/GUI/Clipboard/Core/ClipboardProtocol.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboard.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"

#include <map>
#include <memory>
#include <optional>
#include <vector>

class wxWindow;

namespace Slic3r {
class PresetBundle;

namespace GUI {

std::optional<std::map<int, int>> clipboard_filament_mapping(wxWindow* parent, const ClipboardFilamentReferences& references,
    const std::vector<ClipboardFilament>& source, const std::vector<ClipboardFilament>& target);
std::optional<SelectionClipboardEntry> publish_selection_clipboard(SelectionClipboard selection, const PresetBundle& bundle);
std::optional<SelectionClipboardOffer> read_selection_clipboard_offer();
std::shared_ptr<const SelectionClipboardSnapshot> read_selection_clipboard(const SelectionClipboardOffer& offer);

} // namespace GUI
} // namespace Slic3r
