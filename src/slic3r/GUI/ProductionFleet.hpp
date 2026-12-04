#pragma once

#include "libslic3r/ProductionPlanning.hpp"
#include <nlohmann/json_fwd.hpp>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r {
struct PrinterSessionToken;
namespace GUI {

struct ProductionPrinter {
    std::string destination, name, device, agent, state;
    bool connected = false;
    bool busy = false;
    std::vector<LoadedFilament> filaments;
};

// UI-thread operations. Rescan owns one bounded worker; snapshot never starts I/O.
std::vector<ProductionPrinter> production_printers();
void record_bambu_production_filaments(const std::string& device, const nlohmann::json& payload,
    const std::shared_ptr<PrinterSessionToken>& session, std::uint64_t generation,
    std::chrono::steady_clock::time_point received, bool cloud = false);
void rescan_production_printers();
void cancel_production_rescan();
void shutdown_production_rescan();
bool production_rescan_running();

} // namespace GUI
} // namespace Slic3r
