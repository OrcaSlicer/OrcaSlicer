#include "SelectionClipboardUI.hpp"
#include "SelectionClipboardTransport.hpp"

#include "slic3r/GUI/Clipboard/Core/ClipboardProtocol.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboard.hpp"
#include "slic3r/GUI/Clipboard/Core/SelectionClipboardFilaments.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <wx/arrstr.h>
#include <wx/choicdlg.h>
#include <wx/string.h>

namespace Slic3r {
class PresetBundle;
}

namespace Slic3r::GUI {
namespace {

wxString slot_label(size_t index, const ClipboardFilament& slot)
{
    return wxString::Format(L"%zu \u2014 %s %s", index + 1, wxString::FromUTF8(slot.preset), wxString::FromUTF8(slot.colour));
}

} // namespace

std::optional<SelectionClipboardEntry> publish_selection_clipboard(SelectionClipboard selection, const PresetBundle& bundle)
{
    auto entry = make_selection_snapshot(std::move(selection), bundle);
    if (!entry || !publish_clipboard_transfer(encode_selection_offer(entry->offer), [snapshot = *entry] {
                      return encode_selection_payload(snapshot.offer, *snapshot.snapshot);
                  }))
        return {};
    return entry;
}

std::optional<SelectionClipboardOffer> read_selection_clipboard_offer()
{
    const auto text = read_clipboard_transfer_metadata();
    return text ? decode_selection_offer(*text) : std::nullopt;
}

std::shared_ptr<const SelectionClipboardSnapshot> read_selection_clipboard(const SelectionClipboardOffer& offer)
{
    const auto payload = read_clipboard_transfer_payload();
    return payload ? decode_selection_payload(offer, *payload) : nullptr;
}

std::optional<std::map<int, int>> clipboard_filament_mapping(wxWindow* parent, const ClipboardFilamentReferences& references,
    const std::vector<ClipboardFilament>& source, const std::vector<ClipboardFilament>& target_slots)
{
    auto mapping = match_selection_filaments(references, source, target_slots);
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
        wxSingleChoiceDialog dialog(parent,
            wxString::Format(_L("Choose a target slot for copied filament %s."), slot_label(from, source[from])),
            _L("Map copied filaments"), labels);
        if (dialog.ShowModal() != wxID_OK || dialog.GetSelection() < 0)
            return {};
        mapping.emplace(from, choices.at(dialog.GetSelection()));
    }
    return mapping;
}

} // namespace Slic3r::GUI
