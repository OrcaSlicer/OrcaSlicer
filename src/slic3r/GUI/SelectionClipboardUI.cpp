#include "SelectionClipboardUI.hpp"
#include "SelectionClipboardTransport.hpp"
#include "I18N.hpp"
#include "GUI.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/SelectionClipboard.hpp"
#include "libslic3r/SelectionClipboardCodec.hpp"
#include "libslic3r/SelectionClipboardFilaments.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>
#include <wx/arrstr.h>
#include <wx/choicdlg.h>
#include <wx/string.h>

namespace Slic3r::GUI {
namespace {

using Kind = SelectionClipboardKind;
using Json = nlohmann::json;
constexpr std::string_view offer_prefix = "ORCA_SELECTION_1";
constexpr size_t id_length = 36;
constexpr size_t max_filament_header = 64U * 1024U;
constexpr size_t slot_limit = static_cast<size_t>(EnforcerBlockerType::ExtruderMax);

Kind get_kind(const SelectionClipboard& selection)
{
    if (const auto* geometry = std::get_if<ClipboardGeometry>(&selection))
        return geometry->mode == ClipboardGeometry::Mode::Objects ? Kind::Objects : Kind::Parts;
    if (const auto* settings = std::get_if<ClipboardProcessSettings>(&selection)) {
        switch (settings->source) {
        case ClipboardProcessSettings::Level::Object: return Kind::ObjectSettings;
        case ClipboardProcessSettings::Level::Part: return Kind::PartSettings;
        case ClipboardProcessSettings::Level::HeightRange: return Kind::RangeSettings;
        }
    }
    return Kind::HeightRanges;
}

std::string offer_text(const SelectionClipboardOffer& offer)
{
    std::string text(offer_prefix);
    text.push_back(static_cast<char>('0' + static_cast<int>(offer.kind)));
    text.append(offer.id);
    return text;
}

Json filament_json(const ClipboardFilament& filament)
{
    return Json::array({filament.preset, filament.type, filament.colour, filament.mixed, filament.components,
                        filament.ratios, filament.gradient, filament.gradient_range,
                        filament.gradient_curve, filament.per_part});
}

ClipboardFilament decode_filament(const Json& json)
{
    return {json.at(0).get<std::string>(), json.at(1).get<std::string>(), json.at(2).get<std::string>(),
            json.at(3).get<bool>(), json.at(4).get<std::vector<unsigned int>>(), json.at(5).get<std::string>(),
            json.at(6).get<bool>(), json.at(7).get<std::string>(), json.at(8).get<std::string>(), json.at(9).get<bool>()};
}

std::optional<std::string> encode_offer(const std::string& id, const SelectionClipboard& selection,
                                        const std::vector<ClipboardFilament>& filaments)
{
    auto data = encode_selection_clipboard(selection);
    if (!data)
        return {};
    std::string prefix = id + encode_clipboard_filaments(filaments) + '\n';
    if (prefix.size() > max_filament_header)
        return {};
    data->insert(0, prefix);
    return data;
}

wxString slot_label(size_t index, const ClipboardFilament& slot)
{
    return wxString::Format("%zu — %s %s", index + 1, wxString::FromUTF8(slot.preset), wxString::FromUTF8(slot.colour));
}

} // namespace

std::string encode_clipboard_filaments(const std::vector<ClipboardFilament>& filaments)
{
    Json catalog = Json::array();
    for (const auto& filament : filaments)
        catalog.push_back(filament_json(filament));
    return catalog.dump();
}

std::optional<std::vector<ClipboardFilament>> decode_clipboard_filaments(std::string_view bytes)
{
    if (bytes.size() > max_filament_header)
        return {};
    try {
        const auto catalog = Json::parse(bytes.begin(), bytes.end(),
            [](int depth, Json::parse_event_t, Json&) {
                if (depth > 4)
                    throw std::invalid_argument("Invalid clipboard filament catalogue");
                return true;
            });
        if (!catalog.is_array() || catalog.size() > slot_limit)
            return {};
        std::vector<ClipboardFilament> filaments;
        for (const auto& item : catalog)
            filaments.push_back(decode_filament(item));
        return filaments;
    } catch (const std::exception&) {
        return {};
    }
}

std::vector<ClipboardFilament> clipboard_project_filaments(const PresetBundle& bundle)
{
    const auto& config = bundle.project_config;
    auto text = [&config](const char* key, size_t slot) -> std::string {
        const auto* option = config.option<ConfigOptionStrings>(key);
        return option && option->values.size() > slot ? option->values[slot] : std::string();
    };
    auto flag = [&config](const char* key, size_t slot) {
        const auto* option = config.option<ConfigOptionBools>(key);
        return option && option->values.size() > slot && option->values[slot];
    };

    std::vector<ClipboardFilament> result;
    const auto count = std::min(bundle.filament_presets.size(), slot_limit);
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        ClipboardFilament slot;
        slot.preset = bundle.filament_presets[i];
        slot.colour = text("filament_colour", i);
        slot.mixed = flag("filament_is_mixed", i);
        if (slot.mixed) {
            slot.components = parse_mixed_components(text("filament_mixed_components", i));
            slot.ratios = text("filament_mixed_sublayer_ratios", i);
            slot.gradient = flag("filament_mixed_gradient", i);
            slot.gradient_range = text("filament_mixed_gradient_range", i);
            slot.gradient_curve = text("filament_mixed_gradient_curve", i);
            slot.per_part = flag("filament_mixed_gradient_per_part", i);
        } else if (const auto* preset = bundle.filaments.find_preset(slot.preset)) {
            if (const auto* type = preset->config.option<ConfigOptionStrings>("filament_type"); type && !type->values.empty())
                slot.type = type->values.front();
        }
        result.push_back(std::move(slot));
    }
    return result;
}

std::optional<PublishedSelectionClipboard> publish_selection_clipboard(SelectionClipboard selection, const PresetBundle& bundle)
{
    if (std::holds_alternative<std::monostate>(selection))
        return {};
    auto contents = std::make_shared<const SelectionClipboard>(std::move(selection));
    SelectionClipboardOffer offer{get_kind(*contents), boost::uuids::to_string(boost::uuids::random_generator()())};
    const bool published = publish_clipboard_transfer(offer_text(offer),
        [id = offer.id, contents, filaments = clipboard_project_filaments(bundle)] {
            return encode_offer(id, *contents, filaments);
        });
    if (!published)
        return {};
    return PublishedSelectionClipboard{std::move(offer), std::move(contents)};
}

std::optional<SelectionClipboardOffer> read_selection_clipboard_offer()
{
    const auto text = read_clipboard_transfer_metadata();
    if (!text || text->size() != offer_prefix.size() + 1 + id_length ||
        std::string_view(*text).substr(0, offer_prefix.size()) != offer_prefix)
        return {};
    const int kind = (*text)[offer_prefix.size()] - '0';
    if (kind < 0 || kind > static_cast<int>(Kind::HeightRanges))
        return {};
    return SelectionClipboardOffer{static_cast<Kind>(kind), text->substr(offer_prefix.size() + 1)};
}

std::optional<ReceivedSelectionClipboard> read_selection_clipboard(const SelectionClipboardOffer& offer)
{
    const auto payload = read_clipboard_transfer_payload();
    if (!payload || payload->size() < offer.id.size() || payload->compare(0, offer.id.size(), offer.id) != 0)
        return {};
    const auto boundary = payload->find('\n', offer.id.size());
    if (boundary == std::string::npos || boundary > max_filament_header)
        return {};
    auto filaments = decode_clipboard_filaments(std::string_view(*payload).substr(offer.id.size(), boundary - offer.id.size()));
    if (!filaments)
        return {};
    auto selection = decode_selection_clipboard(std::string_view(*payload).substr(boundary + 1));
    if (!selection || get_kind(*selection) != offer.kind)
        return {};
    return ReceivedSelectionClipboard{std::move(*selection), std::move(*filaments)};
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
        wxArrayString labels;
        std::vector<int> choices;
        for (size_t i = 0; i < target_slots.size(); ++i) {
            if (target_slots[i].mixed && references.physical_only.count(from))
                continue;
            choices.push_back(static_cast<int>(i));
            labels.Add(slot_label(i, target_slots[i]));
        }
        if (choices.empty()) {
            show_error(parent, _L("There are no eligible filament slots in this project."));
            return {};
        }
        wxSingleChoiceDialog dialog(parent,
            wxString::Format(_L("Choose a target slot for copied filament %s."), slot_label(from, source[from])),
            _L("Map copied filaments"), labels);
        if (dialog.ShowModal() != wxID_OK || dialog.GetSelection() < 0)
            return {};
        mapping.emplace(from, choices.at(dialog.GetSelection()));
    }
    return mapping;
}

bool map_received_selection_filaments(wxWindow* parent, ReceivedSelectionClipboard& received, const PresetBundle& target)
{
    const auto references = selection_filament_references(received.selection);
    if (references.slots.empty())
        return true;
    const auto target_slots = clipboard_project_filaments(target);
    const auto mapping = clipboard_filament_mapping(parent, references, received.filaments, target_slots);
    return mapping && remap_selection_filaments(received.selection, *mapping, target_slots);
}

} // namespace Slic3r::GUI
