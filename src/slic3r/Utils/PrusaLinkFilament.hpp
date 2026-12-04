#pragma once

#include <string>
#include <string_view>

namespace Slic3r {

struct PrusaLinkFilament
{
    enum class State { failed, credentials_rejected, not_reported, unloaded, loaded };
    State state = State::failed;
    std::string material;
};

PrusaLinkFilament parse_prusalink_filament(std::string_view body, unsigned status);
bool prusalink_material_matches(std::string_view reported, std::string_view preset_type);

} // namespace Slic3r
