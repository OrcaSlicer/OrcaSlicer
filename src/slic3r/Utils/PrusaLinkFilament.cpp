#include "PrusaLinkFilament.hpp"

#include <algorithm>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

namespace Slic3r {

PrusaLinkFilament parse_prusalink_filament(std::string_view body, unsigned status)
{
    using State = PrusaLinkFilament::State;
    if (status == 401 || status == 403) return {State::credentials_rejected, {}};
    if (status == 404 || status == 501) return {State::not_reported, {}};
    if (status != 200) return {};

    // Buddy's GET /api/printer reports the active tool's material name.
    const auto json = nlohmann::json::parse(body, nullptr, false);
    const auto telemetry = json.find("telemetry");
    if (telemetry == json.end() || !telemetry->is_object()) return {State::not_reported, {}};
    const auto value = telemetry->find("material");
    if (value == telemetry->end() || !value->is_string()) return {State::not_reported, {}};
    auto material = boost::trim_copy(value->get_ref<const std::string&>());
    if (material.empty() || material == "---") return {State::unloaded, {}};
    if (material.size() > 64 || std::any_of(material.begin(), material.end(), [](unsigned char ch) { return ch < 32 || ch == 127; }))
        return {State::not_reported, {}};
    return {State::loaded, std::move(material)};
}

bool prusalink_material_matches(std::string_view reported, std::string_view preset_type)
{
    // Prusa calls its general flexible material FLEX. Let the user pick a TPU preset.
    return !reported.empty() && (boost::iequals(reported, preset_type) ||
        (boost::iequals(reported, "FLEX") && boost::iequals(preset_type, "TPU")));
}

} // namespace Slic3r
