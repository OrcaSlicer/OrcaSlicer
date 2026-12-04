#pragma once

#include "libslic3r/DiscoveredPrinter.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace Slic3r {

inline bool bambu_pairing_pin_valid(const std::string& pin)
{
    return pin.size() == 6 && std::all_of(pin.begin(), pin.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    });
}

struct BambuAccountPrinter {
    DiscoveredPrinter printer;
    std::optional<bool> online;
    std::string job;
};

using BambuAccountPrinters = std::map<std::string, BambuAccountPrinter>;

// Copy only the fields used by Devices. The SDK response can also contain LAN credentials.
inline std::optional<BambuAccountPrinters> bambu_account_printers(const std::string& body)
{
    const auto data = nlohmann::json::parse(body, nullptr, false);
    if (!data.is_object() || !data.contains("devices") || !data["devices"].is_array()) return {};
    BambuAccountPrinters printers;
    for (const auto& row : data["devices"]) {
        auto field = [&](const char* key) -> std::string {
            const auto it = row.find(key);
            return it != row.end() && it->is_string() ? it->get<std::string>() : std::string();
        };
        const std::string serial = field("dev_id");
        if (serial.empty() || serial.size() > 128 || !std::all_of(serial.begin(), serial.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-';
        })) continue;
        BambuAccountPrinter entry;
        auto& p = entry.printer;
        p.vendor = "bambu";
        p.serial = serial;
        p.name = field("dev_name");
        if (p.name.empty()) p.name = serial;
        p.model = field("dev_model_name");
        if (p.model.empty()) p.model = field("dev_product_name");
        if (row.contains("dev_online") && row["dev_online"].is_boolean()) entry.online = row["dev_online"].get<bool>();
        entry.job = field("task_status");
        printers.insert_or_assign(serial, std::move(entry));
    }
    return printers;
}
struct BambuFleetResult {
    bool paired = false;
    std::optional<BambuAccountPrinters> printers;
};

// Both operations use the signed-in Bambu SDK account, independently of Prepare's agent.
template<class Cloud, class Bind>
BambuFleetResult load_bambu_fleet(Cloud& cloud, const std::string& account, const std::string& pin, Bind bind)
{
    BambuFleetResult result;
    const auto same_account = [&] { return !account.empty() && cloud.is_user_login() && cloud.get_user_id() == account; };
    if (!same_account()) return result;
    if (!pin.empty()) {
        if (!bambu_pairing_pin_valid(pin) || bind(pin) < 0) return result;
        result.paired = true;
    }
    if (!same_account()) return result;
    unsigned int status = 0;
    std::string body;
    if (cloud.get_user_print_info(&status, &body) == 0 && (status == 0 || status / 100 == 2) && same_account())
        result.printers = bambu_account_printers(body);
    return result;
}
} // namespace Slic3r
