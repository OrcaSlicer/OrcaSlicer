#include "DiscoveredPrinter.hpp"
#include "AppConfig.hpp"
#include "PrinterFamily.hpp"

#include <boost/algorithm/string/trim.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/system/error_code.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>
#include <map>
#include <cctype>
#include <sstream>
#include <utility>

namespace Slic3r {
namespace {
bool valid_address(const std::string& address)
{
    boost::system::error_code ec;
    const auto ip = boost::asio::ip::make_address(address, ec);
    return !ec && !ip.is_unspecified() && !ip.is_multicast();
}
bool valid(const DiscoveredPrinter& p)
{
    for (const auto* field : {&p.name, &p.model, &p.serial, &p.preset, &p.identity_key})
        if (std::any_of(field->begin(), field->end(), [](unsigned char c) { return c < 32 || c == 127; })) return false;
    return find_printer_family(p.vendor) && !p.name.empty() && p.name.size() <= 256 && p.model.size() <= 256 &&
           p.serial.size() <= 256 && p.preset.size() <= 512 && p.identity_key.size() <= 768 && p.port <= 65535 && valid_address(p.address);
}

unsigned discovery_identity_port(const DiscoveredPrinter& printer)
{
    // PrusaLink's advertised port 80 and a manually saved default are the same endpoint.
    return printer.vendor == "prusa" ? printer_family(printer.vendor).port(printer.port) : printer.port;
}
} // namespace

std::string DiscoveredPrinter::key() const
{
    return identity_key.empty() ? vendor + ":" + (serial.empty() ? address + ":" + std::to_string(discovery_identity_port(*this)) : serial) : identity_key;
}

bool discovered_printer_requires_code(const DiscoveredPrinter& printer)
{
    const auto& family = printer_family(printer.vendor);
    return family.credential == PrinterCredential::required || (family.reports_lan_mode &&
        printer.lan_mode.value_or(false) && printer.access_code_required != false);
}

bool printer_model_unconfirmed(const DiscoveredPrinter& printer)
{
    const auto* placeholder = printer_family(printer.vendor).unconfirmed_model;
    return placeholder && printer.model == placeholder;
}

// Protocol facts: ELEGOO elegoo-link CC2 discovery (id 0 / method 7000),
// independently implemented for Porca from private reference sources; no
// proprietary implementation or real-device fixture is copied.
std::optional<DiscoveredPrinter> parse_elegoo_printer_notice(const std::string& notice,
                                                            const std::string& sender, unsigned port)
{
    if (port != 52700 || notice.empty() || notice.size() > 8192) return std::nullopt;
    boost::system::error_code error;
    const auto ip = boost::asio::ip::make_address(sender, error);
    if (error || !ip.is_v4()) return std::nullopt;
    const auto address = ip.to_v4().to_uint();
    // Deliberately private IPv4 (RFC 1918) only: the notice carries LAN access
    // details, so link-local, CGNAT and routed addresses are not accepted.
    if (!((address & 0xff000000u) == 0x0a000000u || (address & 0xfff00000u) == 0xac100000u ||
          (address & 0xffff0000u) == 0xc0a80000u)) return std::nullopt;
    const auto json = nlohmann::json::parse(notice, nullptr, false);
    if (!json.is_object() || !json.contains("id") || !json["id"].is_number_integer() || json["id"] != 0 ||
        !json.contains("result") || !json["result"].is_object()) return std::nullopt;
    const auto& result = json["result"];
    const auto text = [&](const char* key) {
        const auto found = result.find(key);
        if (found == result.end() || !found->is_string()) return std::string();
        auto value = found->get<std::string>();
        if (value.size() > 128 || std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; })) return std::string();
        return value;
    };
    const auto flag = [&](const char* key) -> std::optional<bool> {
        const auto found = result.find(key);
        if (found == result.end()) return std::nullopt;
        if (found->is_boolean()) return found->get<bool>();
        if (found->is_number_integer() && (*found == 0 || *found == 1)) return *found == 1;
        return std::nullopt;
    };
    auto model = text("machine_model");
    boost::trim(model);
    if (model != "Centauri Carbon 2" && model != "Elegoo Centauri Carbon 2" && model != "Centauri Carbon 2 Combo") return std::nullopt;
    const auto serial = text("sn");
    if (serial.empty() || !std::all_of(serial.begin(), serial.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-';
    })) return std::nullopt;
    DiscoveredPrinter printer{"elegoo", text("host_name"), "Elegoo Centauri Carbon 2", serial, sender, 0, false, ""};
    if (printer.name.empty()) printer.name = printer.model;
    printer.lan_mode = flag("lan_status");
    printer.access_code_required = flag("token_status");
    printer.local_control = printer.lan_mode.value_or(false);
    return printer;
}

bool change_discovered_printer_connection(DiscoveredPrinter& printer, const std::string& vendor,
                                          const std::string& profile_model)
{
    if (vendor == printer.vendor) return true;
    auto updated = printer;
    updated.identity_key = printer.key();
    updated.vendor = vendor;
    if (vendor == "elegoo") {
        if (profile_model != "Elegoo Centauri Carbon" && profile_model != "Elegoo Centauri Carbon 2") return false;
        updated.model = profile_model;
    }
    if (vendor == "prusa") updated.model = profile_model;
    // Only replace the old protocol's default. An explicit custom endpoint
    // remains the user's setting and is editable alongside the connection type.
    const unsigned stored = printer_family(printer.vendor).stored_port;
    if (!updated.port || updated.port == (stored ? stored : http_port))
        updated.port = printer_family(vendor).stored_port;
    if (!valid(updated)) return false;
    printer = std::move(updated);
    return true;
}

bool address_based_printer_destination(const std::string& destination)
{
    if (destination.compare(0, 11, "scanned-id:") == 0) return false;
    auto address = destination;
    const bool scanned = address.compare(0, 8, "scanned:") == 0;
    if (scanned) {
        const auto vendor_end = address.find(':', 8);
        if (vendor_end == std::string::npos) return false;
        address.erase(0, vendor_end + 1);
    }
    if (valid_address(address)) return true;
    const auto port_start = address.rfind(':');
    if (port_start != std::string::npos) {
        if (port_start + 1 == address.size() ||
            !std::all_of(address.begin() + port_start + 1, address.end(), [](char c) { return c >= '0' && c <= '9'; }))
            return false;
        address.resize(port_start);
    }
    if (address.size() > 2 && address.front() == '[' && address.back() == ']')
        address = address.substr(1, address.size() - 2);
    if (valid_address(address)) return true;
    // Scanned serials are explicitly identified. Bare native IDs can also be
    // DNS hosts (including single-label names), so keep those tokens local.
    return !scanned && !address.empty() && std::all_of(address.begin(), address.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
    });
}

std::string portable_printer_destination(const std::string& destination, AppConfig& config)
{
    if (!address_based_printer_destination(destination)) return destination;
    auto portable = config.get(printer_destination_section, destination);
    if (portable.empty()) {
        portable = "scanned-id:" + boost::uuids::to_string(boost::uuids::random_generator()());
        config.set(printer_destination_section, destination, portable);
    }
    return portable;
}

std::string local_printer_destination(const std::string& destination, const AppConfig& config)
{
    if (destination.compare(0, 11, "scanned-id:") != 0) return destination;
    if (config.has_section(printer_destination_section))
        for (const auto& alias : config.get_section(printer_destination_section))
            if (alias.second == destination && alias.first.compare(0, 8, "scanned:") != 0) return alias.first;
    return {};
}

std::string DiscoveredPrinter::serialize() const
{
    return nlohmann::json{{"vendor", vendor}, {"name", name}, {"model", model}, {"serial", serial},
                          {"address", address}, {"port", port}, {"local_control", local_control}, {"preset", preset},
                          {"identity_key", identity_key},
                          {"lan_mode", lan_mode ? nlohmann::json(*lan_mode) : nlohmann::json(nullptr)},
                          {"access_code_required", access_code_required ? nlohmann::json(*access_code_required) : nlohmann::json(nullptr)}}.dump();
}

std::optional<DiscoveredPrinter> DiscoveredPrinter::deserialize(const std::string& value)
{
    try {
        if (value.size() > 8192) return std::nullopt;
        const auto j = nlohmann::json::parse(value);
        DiscoveredPrinter p{j.at("vendor").get<std::string>(), j.at("name").get<std::string>(),
                            j.at("model").get<std::string>(), j.value("serial", std::string()),
                            j.at("address").get<std::string>(), j.value("port", 0u),
                            j.value("local_control", false), j.value("preset", std::string()), j.value("identity_key", std::string())};
        if (j.contains("lan_mode") && j["lan_mode"].is_boolean()) p.lan_mode = j["lan_mode"].get<bool>();
        if (j.contains("access_code_required") && j["access_code_required"].is_boolean()) p.access_code_required = j["access_code_required"].get<bool>();
        if (valid(p)) return p;
    } catch (const nlohmann::json::exception&) {}
    return std::nullopt;
}

std::optional<DiscoveredPrinter> parse_bambu_printer_notice(const std::string& notice, const std::string& sender)
{
    if (notice.size() > 8192 || !valid_address(sender)) return std::nullopt;
    std::istringstream lines(notice);
    std::string line;
    std::getline(lines, line);
    boost::trim(line);
    if (line != "NOTIFY * HTTP/1.1" && line != "HTTP/1.1 200 OK") return std::nullopt;
    std::map<std::string, std::string> fields;
    while (std::getline(lines, line)) {
        const auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        fields[boost::to_lower_copy(boost::trim_copy(line.substr(0, colon)))] = boost::trim_copy(line.substr(colon + 1));
    }
    const auto kind = fields.count("nt") ? fields["nt"] : fields["st"];
    if (kind != "urn:bambulab-com:device:3dprinter:1") return std::nullopt;
    DiscoveredPrinter p;
    p.vendor = "bambu";
    p.model = fields["devmodel.bambu.com"];
    p.serial = fields["devsn.bambu.com"];
    if (p.serial.empty()) p.serial = fields["usn"];
    if (p.serial.empty() || p.model.empty()) return std::nullopt;
    p.name = fields["devname.bambu.com"];
    if (p.name.empty()) p.name = "Bambu " + p.model;
    // The sender is authoritative; an advertised location may be stale or a URL.
    p.address = sender;
    p.port = printer_family(p.vendor).default_port;
    p.local_control = fields["devbind.bambu.com"] == "free" || fields["devconnect.bambu.com"] == "lan";
    return valid(p) ? std::optional<DiscoveredPrinter>(std::move(p)) : std::nullopt;
}

bool merge_discovered_printer(std::vector<DiscoveredPrinter>& printers, DiscoveredPrinter printer)
{
    if (!valid(printer)) return false;
    const auto found = std::find_if(printers.begin(), printers.end(), [&printer](const auto& saved) {
        return same_discovered_printer(saved, printer);
    });
    if (found == printers.end()) {
        printers.push_back(std::move(printer));
        return true;
    }
    if (printer.preset.empty()) printer.preset = found->preset;
    if (printer.serial.empty()) printer.serial = found->serial;
    if (printer.identity_key.empty()) printer.identity_key = found->identity_key;
    if (printer.vendor == "elegoo") {
        // Discovery's UDP port is not the user's HTTP endpoint. Keep confirmed setup.
        printer.port = found->port;
        if (!found->model.empty()) printer.model = found->model;
    }
    // An added printer keeps the name the user gave it and its saved endpoint: a
    // reply does not prove identity, so SavedPrinters holds another address as pending.
    if (!found->preset.empty()) {
        printer.name = found->name;
        printer.address = found->address;
        printer.port = found->port;
    }
    // Discovery that reports only the brand keeps the model explicitly chosen
    // by the user when a later scan sees the printer again.
    if ((printer_model_unconfirmed(printer) || (printer.model.empty() && printer_family(printer.vendor).model_from_profile)) &&
        !found->model.empty() && !printer_model_unconfirmed(*found))
        printer.model = found->model;
    *found = std::move(printer);
    return false;
}

bool same_discovered_printer(const DiscoveredPrinter& a, const DiscoveredPrinter& b)
{
    if (a.vendor != b.vendor) return false;
    if (!a.serial.empty() && !b.serial.empty()) return a.serial == b.serial;
    return a.address == b.address && discovery_identity_port(a) == discovery_identity_port(b);
}

std::vector<unsigned char> bambu_connect_packet(const std::string& client, const std::string& code)
{
    // MQTT 3.1.1 CONNECT: clean session, username/password, five-second keepalive.
    std::vector<unsigned char> body{0, 4, 'M', 'Q', 'T', 'T', 4, 0xc2, 0, 5};
    const auto append = [&body](const std::string& value) {
        body.push_back(static_cast<unsigned char>(value.size() >> 8));
        body.push_back(static_cast<unsigned char>(value.size() & 0xff));
        body.insert(body.end(), value.begin(), value.end());
    };
    append(client);
    append("bblp");
    append(code);
    std::vector<unsigned char> packet{0x10};
    size_t remaining = body.size();
    do {
        const auto digit = static_cast<unsigned char>(remaining % 128);
        remaining /= 128;
        packet.push_back(digit | (remaining ? 0x80 : 0));
    } while (remaining);
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
}

std::vector<DiscoveredPrinter> parse_snapmaker_printer_notice(const std::vector<unsigned char>& bytes, const std::string& sender)
{
    // Ported from MultiSlicer's discovery/snapmaker.rs. Keep DNS compression
    // bounded and correlate TXT, SRV and A records by service/host identity.
    if (bytes.size() < 12 || bytes.size() > 65536 || !(bytes[2] & 0x80)) return {};
    const auto word = [&bytes](size_t at) -> std::optional<unsigned> {
        if (at + 2 > bytes.size()) return std::nullopt;
        return (unsigned(bytes[at]) << 8) | bytes[at + 1];
    };
    const auto name = [&bytes](size_t& cursor) -> std::optional<std::string> {
        size_t at = cursor, resume = 0;
        unsigned hops = 0;
        std::string result;
        while (at < bytes.size()) {
            const unsigned length = bytes[at++];
            if ((length & 0xc0) == 0xc0) {
                if (at >= bytes.size() || ++hops > 32) return std::nullopt;
                if (!resume) resume = at + 1;
                at = ((length & 0x3f) << 8) | bytes[at];
            } else if (length == 0) {
                cursor = resume ? resume : at;
                return result;
            } else {
                if (length > 63 || at + length > bytes.size() || result.size() + length > 255) return std::nullopt;
                if (!result.empty()) result += '.';
                result.append(reinterpret_cast<const char*>(bytes.data() + at), length);
                at += length;
            }
        }
        return std::nullopt;
    };
    struct Service { unsigned port = 0; std::string host; std::map<std::string, std::string> fields; };
    std::map<std::string, Service> services;
    std::map<std::string, std::string> addresses;
    size_t cursor = 12;
    const unsigned questions = *word(4);
    const unsigned records = *word(6) + *word(8) + *word(10);
    if (questions > 256 || records > 256) return {};
    for (unsigned i = 0; i < questions; ++i) {
        if (!name(cursor) || cursor + 4 > bytes.size()) return {};
        cursor += 4;
    }
    for (unsigned i = 0; i < records; ++i) {
        auto owner = name(cursor);
        if (!owner || cursor + 10 > bytes.size()) return {};
        const unsigned kind = *word(cursor);
        const unsigned length = *word(cursor + 8);
        cursor += 10;
        const size_t end = cursor + length;
        if (end > bytes.size()) return {};
        boost::to_lower(*owner);
        if (kind == 1 && length == 4) {
            addresses[*owner] = std::to_string(bytes[cursor]) + "." + std::to_string(bytes[cursor + 1]) + "." +
                                std::to_string(bytes[cursor + 2]) + "." + std::to_string(bytes[cursor + 3]);
        } else if (owner->size() > 22 && owner->substr(owner->size() - 22) == "._snapmaker._tcp.local") {
            auto& service = services[*owner];
            if (kind == 33 && length >= 7) {
                service.port = *word(cursor + 4);
                size_t host_cursor = cursor + 6;
                const auto host = name(host_cursor);
                if (!host || host_cursor > end) return {};
                service.host = boost::to_lower_copy(*host);
            } else if (kind == 16) {
                size_t at = cursor;
                while (at < end) {
                    const unsigned count = bytes[at++];
                    if (at + count > end) return {};
                    const std::string pair(reinterpret_cast<const char*>(bytes.data() + at), count);
                    const auto equal = pair.find('=');
                    if (equal != std::string::npos) service.fields[boost::to_lower_copy(pair.substr(0, equal))] = pair.substr(equal + 1);
                    at += count;
                }
            }
        }
        cursor = end;
    }
    std::vector<DiscoveredPrinter> result;
    for (const auto& entry : services) {
        auto fields = entry.second.fields;
        if (fields["sn"].empty() || fields["machine_type"].empty() || !entry.second.port) continue;
        DiscoveredPrinter p{"snapmaker", fields["device_name"].empty() ? fields["machine_type"] : fields["device_name"],
                            fields["machine_type"], fields["sn"], addresses.count(entry.second.host) ? addresses[entry.second.host] : sender,
                            entry.second.port, fields["link_mode"] == "lan", ""};
        if (valid(p)) result.push_back(std::move(p));
    }
    return result;
}
} // namespace Slic3r
