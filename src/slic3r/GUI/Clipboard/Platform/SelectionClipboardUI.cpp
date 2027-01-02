#include "SelectionClipboardUI.hpp"

#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/SingleChoiceDialog.hpp"

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <vector>

#include <wx/arrstr.h>
#include <wx/string.h>

namespace Slic3r::GUI {
namespace {

wxString slot_label(size_t index, const ClipboardFilament& slot)
{
    return wxString::Format(L"%zu \u2014 %s %s", index + 1, wxString::FromUTF8(slot.preset), wxString::FromUTF8(slot.colour));
}

} // namespace

std::optional<std::map<int, int>> clipboard_filament_mapping(wxWindow* parent, const ClipboardFilamentReferences& references,
    const std::vector<ClipboardFilament>& source, const std::vector<ClipboardFilament>& target_slots, bool keep_unmatched_slots)
{
    auto mapping = match_selection_filaments(references, source, target_slots, keep_unmatched_slots);
    for (const auto from : references.slots) {
        if (mapping.count(from))
            continue;
        if (from < 0 || size_t(from) >= source.size()) {
            show_error(parent, _L("The copied selection refers to an unavailable filament."));
            return {};
        }
        const auto choices = eligible_clipboard_filament_slots(from, references, target_slots);
        if (choices.empty()) {
            show_error(parent, _L("There are no eligible filament slots in this project."));
            return {};
        }
        wxArrayString labels;
        for (const auto slot : choices)
            labels.Add(slot_label(slot, target_slots[slot]));
        const auto same_slot = std::find(choices.begin(), choices.end(), from);
        const int initial = same_slot == choices.end() ? 0 : static_cast<int>(same_slot - choices.begin());
        SingleChoiceDialog dialog(
            wxString::Format(_L("Choose a target slot for copied filament %s."), slot_label(from, source[from])),
            _L("Map copied filaments"), labels, initial, parent);
        const int selected = dialog.GetSingleChoiceIndex();
        if (selected < 0)
            return {};
        mapping.emplace(from, choices.at(selected));
    }
    return mapping;
}

} // namespace Slic3r::GUI
