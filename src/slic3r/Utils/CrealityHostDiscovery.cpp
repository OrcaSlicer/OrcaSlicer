#include "CrealityHostDiscovery.hpp"
#include "CrealityPrint.hpp"
#include "cxmdns.h"
#include "Http.hpp"

#include <boost/log/trivial.hpp>
#include <exception>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <mutex>
#include <unordered_map>
#include <string>
#include <vector>
#include <utility>

namespace Slic3r {

namespace {

// Model capability/name lookups live in CrealityPrint (one table shared
// with the print host) so discovery can't drift out of sync again.
bool is_cfs_capable(const std::string& code)
{
    return CrealityPrint::model_supports_multi_color(code);
}

std::string model_name_for(const std::string& code)
{
    return CrealityPrint::model_display_name(code);
}

// Model codes reported by the last scan, kept so the printer record created when the
// discovered host is saved can carry the firmware's own identifier.
std::mutex                                  g_model_codes_mutex;
std::unordered_map<std::string, std::string> g_model_codes;

void remember_model_code(const std::string& ip, const std::string& code)
{
    if (ip.empty() || code.empty())
        return;
    std::lock_guard<std::mutex> lock(g_model_codes_mutex);
    g_model_codes[ip] = code;
}

std::string cached_model_code_for_ip(const std::string& ip)
{
    std::lock_guard<std::mutex> lock(g_model_codes_mutex);
    auto it = g_model_codes.find(ip);
    return it == g_model_codes.end() ? std::string{} : it->second;
}

// Extract the device suffix from a service name like
// "_Creality-543324280CDB19._udp.local." and synthesise a hostname-ish label
// (e.g. "K2-DB19" using the last 4 hex of the MAC-derived suffix).
std::string hostname_from_service(const std::string& service_name)
{
    auto dash = service_name.find_last_of('-');
    if (dash == std::string::npos) return {};
    auto dot = service_name.find('.', dash);
    if (dot == std::string::npos) return {};
    std::string suffix = service_name.substr(dash + 1, dot - dash - 1);
    if (suffix.size() >= 4) {
        return "K2-" + suffix.substr(suffix.size() - 4);
    }
    return suffix.empty() ? std::string{} : "K2-" + suffix;
}

// Synchronously probe http://<ip>/info for {model, mac}. Short timeout --
// we don't want one slow host to drag down discovery.
void probe_info(CrealityHost& host)
{
    const std::string url = "http://" + host.ip + "/info";
    auto http = Http::get(url);
    http.timeout_connect(2)
        .timeout_max(4)
        .on_complete([&host](std::string body, unsigned /*status*/) {
            try {
                auto j = nlohmann::json::parse(body);
                if (j.contains("model") && j["model"].is_string())
                    host.model_code = j["model"].get<std::string>();
                if (j.contains("mac") && j["mac"].is_string())
                    host.mac = j["mac"].get<std::string>();
                if (is_cfs_capable(host.model_code)) {
                    host.cfs_capable = true;
                    host.model_name  = model_name_for(host.model_code);
                }
            } catch (const std::exception& e) {
                BOOST_LOG_TRIVIAL(warning)
                    << "CrealityHostDiscovery: /info parse failed for "
                    << host.ip << ": " << e.what();
            }
        })
        .on_error([&host](std::string /*body*/, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(info)
                << "CrealityHostDiscovery: /info GET failed for "
                << host.ip << ": " << error << " (HTTP " << status << ")";
        })
        .perform_sync();
}

} // namespace

std::vector<CrealityHost> CrealityHostDiscovery::scan(bool probe)
{
    const std::vector<std::string> prefixes{ "Creality", "creality" };

    BOOST_LOG_TRIVIAL(info)
        << "CrealityHostDiscovery: starting DNS-SD discovery (prefixes: Creality, creality)";

    auto raw = cxnet::syncDiscoveryService(prefixes);

    BOOST_LOG_TRIVIAL(info)
        << "CrealityHostDiscovery: mDNS returned " << raw.size() << " match(es)";

    std::vector<CrealityHost> hosts;
    hosts.reserve(raw.size());

    // Dedupe by IP -- one printer may announce twice if multi-homed or if
    // we capture both IPv4/IPv6 replies.
    std::vector<std::string> seen_ips;
    for (const auto& m : raw) {
        if (m.machineIp.empty()) continue;
        if (std::find(seen_ips.begin(), seen_ips.end(), m.machineIp) != seen_ips.end())
            continue;
        seen_ips.push_back(m.machineIp);

        CrealityHost h;
        h.ip           = m.machineIp;
        h.service_name = m.answer;
        h.hostname     = hostname_from_service(m.answer);

        if (probe) {
            probe_info(h);
            remember_model_code(h.ip, h.model_code);
        }

        hosts.push_back(std::move(h));
    }

    BOOST_LOG_TRIVIAL(info)
        << "CrealityHostDiscovery: " << hosts.size() << " unique host(s) after dedup";

    return hosts;
}

std::string CrealityHostDiscovery::model_code_for_ip(const std::string& ip)
{
    return cached_model_code_for_ip(ip);
}

} // namespace Slic3r
