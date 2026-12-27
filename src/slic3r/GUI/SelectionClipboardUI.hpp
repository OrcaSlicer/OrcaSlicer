#pragma once

#include "libslic3r/SelectionClipboard.hpp"
#include "libslic3r/SelectionClipboardFilaments.hpp"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class wxWindow;

namespace Slic3r {
class PresetBundle;

namespace GUI {

enum class SelectionClipboardKind { Objects, Parts, ObjectSettings, PartSettings, RangeSettings, HeightRanges };

struct SelectionClipboardOffer
{
    SelectionClipboardKind kind;
    std::string id;
};

struct PublishedSelectionClipboard
{
    SelectionClipboardOffer offer;
    std::shared_ptr<const SelectionClipboard> selection;
};

struct ReceivedSelectionClipboard
{
    SelectionClipboard selection;
    std::vector<ClipboardFilament> filaments;
};

std::string encode_clipboard_filaments(const std::vector<ClipboardFilament>& filaments);
std::optional<std::vector<ClipboardFilament>> decode_clipboard_filaments(std::string_view bytes);
std::optional<std::map<int, int>> clipboard_filament_mapping(wxWindow* parent, const ClipboardFilamentReferences& references,
    const std::vector<ClipboardFilament>& source, const std::vector<ClipboardFilament>& target);
std::vector<ClipboardFilament> clipboard_project_filaments(const PresetBundle& bundle);
std::optional<PublishedSelectionClipboard> publish_selection_clipboard(SelectionClipboard selection, const PresetBundle& bundle);
std::optional<SelectionClipboardOffer> read_selection_clipboard_offer();
std::optional<ReceivedSelectionClipboard> read_selection_clipboard(const SelectionClipboardOffer& offer);
bool map_received_selection_filaments(wxWindow* parent, ReceivedSelectionClipboard& received, const PresetBundle& target);

} // namespace GUI
} // namespace Slic3r
