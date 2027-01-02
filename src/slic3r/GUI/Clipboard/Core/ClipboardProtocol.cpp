#include "ClipboardProtocol.hpp"

#include "ClipboardTransfer.hpp"

#include "SelectionClipboard.hpp"
#include "SelectionClipboardFilaments.hpp"

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentMixer.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/TriangleSelector.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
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

namespace Slic3r {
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

} // namespace

std::string encode_selection_offer(const SelectionClipboardOffer& offer)
{
    std::string text(offer_prefix);
    text.push_back(static_cast<char>('0' + static_cast<int>(offer.kind)));
    text.append(offer.id);
    text.push_back(':');
    text.append(offer.build_commit);
    return text;
}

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

std::optional<SelectionClipboardEntry> make_selection_snapshot(SelectionClipboard selection, const PresetBundle& bundle,
                                                               std::string_view build_commit)
{
    if (std::holds_alternative<std::monostate>(selection))
        return {};
    SelectionClipboardOffer offer{get_kind(selection), boost::uuids::to_string(boost::uuids::random_generator()()),
                                  std::string(build_commit)};
    auto contents = std::make_shared<const SelectionClipboardSnapshot>(
        SelectionClipboardSnapshot{std::move(selection), clipboard_project_filaments(bundle)});
    return SelectionClipboardEntry{std::move(offer), std::move(contents)};
}

std::optional<std::string> encode_selection_payload(const SelectionClipboardOffer& offer, const SelectionClipboardSnapshot& snapshot)
{
    auto data = encode_selection_clipboard(snapshot.selection);
    if (!data)
        return {};
    std::string prefix = offer.id + encode_clipboard_filaments(snapshot.filaments) + '\n';
    if (prefix.size() > max_filament_header || data->size() > clipboard_payload_limit - prefix.size())
        return {};
    data->insert(0, prefix);
    return data;
}

std::optional<SelectionClipboardOffer> decode_selection_offer(std::string_view text)
{
    constexpr auto id_end = offer_prefix.size() + 1 + id_length;
    if (text.size() < id_end || text.substr(0, offer_prefix.size()) != offer_prefix)
        return {};
    const int kind = text[offer_prefix.size()] - '0';
    if (kind < 0 || kind > static_cast<int>(Kind::HeightRanges))
        return {};
    const auto id = text.substr(offer_prefix.size() + 1, id_length);
    const auto suffix = text.substr(id_end);
    if (!suffix.empty() && suffix.front() != ':')
        return {};
    const auto build = suffix.empty() ? std::string_view{} : suffix.substr(1);
    if (build.size() > 40 || build.find_first_not_of("0123456789abcdef") != std::string_view::npos)
        return {};
    return SelectionClipboardOffer{static_cast<Kind>(kind), std::string(id), std::string(build)};
}

std::shared_ptr<const SelectionClipboardSnapshot> decode_selection_payload(const SelectionClipboardOffer& offer, std::string_view payload)
{
    if (payload.size() > clipboard_payload_limit || payload.size() < offer.id.size() || payload.compare(0, offer.id.size(), offer.id) != 0)
        return {};
    const auto boundary = payload.find('\n', offer.id.size());
    if (boundary == std::string::npos || boundary > max_filament_header)
        return {};
    auto filaments = decode_clipboard_filaments(payload.substr(offer.id.size(), boundary - offer.id.size()));
    if (!filaments)
        return {};
    auto selection = decode_selection_clipboard(payload.substr(boundary + 1));
    if (!selection || get_kind(*selection) != offer.kind)
        return {};
    return std::make_shared<const SelectionClipboardSnapshot>(
        SelectionClipboardSnapshot{std::move(*selection), std::move(*filaments)});
}

std::optional<SelectionClipboardEntry> publish_selection_clipboard(ClipboardBackend& backend, SelectionClipboard selection,
                                                                    const PresetBundle& bundle, std::string_view build_commit)
{
    auto entry = make_selection_snapshot(std::move(selection), bundle, build_commit);
    if (!entry || !publish_clipboard_transfer(backend, encode_selection_offer(entry->offer), [snapshot = *entry] {
                      return encode_selection_payload(snapshot.offer, *snapshot.snapshot);
                  }))
        return {};
    return entry;
}

std::optional<SelectionClipboardOffer> read_selection_clipboard_offer(ClipboardBackend& backend)
{
    const auto text = backend.read_metadata();
    return text ? decode_selection_offer(*text) : std::nullopt;
}

std::shared_ptr<const SelectionClipboardSnapshot> read_selection_clipboard(ClipboardBackend& backend, const SelectionClipboardOffer& offer,
                                                                          std::string_view build_commit)
{
    if (!offer.matches_build(build_commit))
        return {};
    const auto payload = backend.read_payload();
    return payload ? decode_selection_payload(offer, *payload) : nullptr;
}

std::optional<std::string> encode_table_clipboard_cell(const TableClipboardCell& cell)
{
    std::string data(cell.key);
    data += '\n';
    data += cell.filaments;
    data += '\n';
    data += cell.value;
    if (data.size() > table_cell_limit)
        return {};
    return data;
}

std::optional<TableClipboardCell> decode_table_clipboard_cell(std::string_view data)
{
    if (data.size() > table_cell_limit)
        return {};
    const auto key_end = data.find('\n');
    if (key_end == std::string_view::npos)
        return {};
    const auto filament_end = data.find('\n', key_end + 1);
    if (filament_end == std::string_view::npos)
        return {};
    return TableClipboardCell{data.substr(0, key_end), data.substr(key_end + 1, filament_end - key_end - 1),
                              data.substr(filament_end + 1)};
}

} // namespace Slic3r
