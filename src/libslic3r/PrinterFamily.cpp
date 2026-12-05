#include "PrinterFamily.hpp"
#include "I18N.hpp"
#include "PrintConfig.hpp"

#include <algorithm>
#include <string_view>
#include <vector>

namespace Slic3r {

const std::vector<PrinterFamily>& printer_families()
{
    using Id = PrinterDeviceId;
    using Credential = PrinterCredential;
    using Website = PrinterWebsite;
    // Bambu has no print host, so its host type stays at Orca's default. Flashforge
    // discovery reports only the brand; its print host owns the ports it uses.
    static const std::vector<PrinterFamily> families{
        {"bambu", L("Bambu Lab"), 8883, true, 0, "bbl", htOctoPrint, Id::serial, Credential::required,
         L("Access code"), 8, nullptr, false, false, false, false, Website::none, 4},
        {"snapmaker", L("Snapmaker"), 7125, false, 0, "snapmaker", htMoonraker, Id::host_port, Credential::none,
         L("Access code"), 0, nullptr, false, false, false, false, Website::address, 1},
        {"flashforge", L("Flashforge"), 8898, false, 0, "orca", htFlashforge, Id::address, Credential::optional,
         L("Check code"), 0, "Flashforge", true, false, false, false, Website::none, 1},
        {"creality", L("Creality"), http_port, false, 0, "crealityprint", htCrealityPrint, Id::address, Credential::none,
         L("Access code"), 0, nullptr, false, false, false, false, Website::address, 1},
        {"moonraker", L("Klipper / Moonraker"), 7125, true, 7125, "moonraker", htMoonraker, Id::host_port, Credential::none,
         L("Access code"), 0, nullptr, false, true, false, false, Website::address, 1},
        {"octoprint", L("OctoPrint"), http_port, true, 0, "orca", htOctoPrint, Id::host_port, Credential::none,
         L("API key"), 0, nullptr, false, true, false, false, Website::device_id, 1},
        {"elegoo", L("Elegoo Centauri"), http_port, true, 0, "orca", htElegooLink, Id::url_host, Credential::optional,
         L("Access code"), 0, nullptr, true, false, true, true, Website::print_host, 1},
        {"prusa", L("PrusaLink"), http_port, true, http_port, "orca", htPrusaLink, Id::url_host, Credential::optional,
         L("API key"), 0, nullptr, true, false, true, false, Website::device_id, 1},
    };
    return families;
}

const PrinterFamily* find_printer_family(std::string_view id)
{
    const auto& families = printer_families();
    const auto found = std::find_if(families.begin(), families.end(), [id](const PrinterFamily& family) { return id == family.id; });
    return found == families.end() ? nullptr : &*found;
}

const PrinterFamily& printer_family(std::string_view id)
{
    static const PrinterFamily generic{"", "", http_port, true, 0, "orca", htOctoPrint, PrinterDeviceId::address,
                                       PrinterCredential::none, L("Access code"), 0, nullptr, false, false, false,
                                       false, PrinterWebsite::none, 1};
    const auto* family = find_printer_family(id);
    return family ? *family : generic;
}

} // namespace Slic3r
