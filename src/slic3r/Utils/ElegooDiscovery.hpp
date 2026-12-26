#pragma once

#include <chrono>
#include <string>
#include <vector>

namespace Slic3r {

// An Elegoo printer that answered the discovery broadcast.
struct ElegooDiscoveredPrinter
{
    std::string ip;
    std::string name;     // the name the printer gives itself, "Centauri Carbon" by default
    std::string model;    // "Centauri Carbon"
    std::string firmware; // "1.4.49"
};

// Finds the Elegoo printers of the local network the way ElegooSlicer does: the text "M99999" sent in a UDP
// datagram to port 3000, which an SDCP printer answers with a JSON description of itself.
class ElegooDiscovery
{
public:
    // Reads the answer sent by the printer at `sender_ip`. False when the datagram is not from an Elegoo printer.
    static bool parse_response(const std::string& datagram, const std::string& sender_ip, ElegooDiscoveredPrinter& printer);

    // Broadcasts on the networks of this computer, and asks each of `known_hosts` directly, then collects the
    // answers for `timeout`. It blocks for that long, so call it off the UI thread.
    static std::vector<ElegooDiscoveredPrinter> discover(const std::vector<std::string>& known_hosts, std::chrono::milliseconds timeout);
};

} // namespace Slic3r
