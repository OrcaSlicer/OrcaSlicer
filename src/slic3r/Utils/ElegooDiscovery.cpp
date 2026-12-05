#include "ElegooDiscovery.hpp"

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/log/trivial.hpp>
#include <boost/system/error_code.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <exception>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/socket_base.hpp>
#include <chrono>
#include <cstddef>

namespace Slic3r {

namespace {

constexpr unsigned short ELEGOO_DISCOVERY_PORT    = 3000;
constexpr const char*    ELEGOO_DISCOVERY_MESSAGE = "M99999";

std::string text(const nlohmann::json& object, const char* key)
{
    return object.contains(key) && object[key].is_string() ? object[key].get<std::string>() : std::string();
}

// The broadcast address of the /24 network of an address, since the netmask of a network card is not at hand.
std::string subnet_broadcast(const boost::asio::ip::address_v4& address)
{
    auto bytes = address.to_bytes();
    bytes[3]   = 255;
    return boost::asio::ip::address_v4(bytes).to_string();
}

} // namespace

bool ElegooDiscovery::parse_response(const std::string& datagram, const std::string& sender_ip, ElegooDiscoveredPrinter& printer)
{
    try {
        const nlohmann::json answer = nlohmann::json::parse(datagram);
        if (!answer.is_object() || !answer.contains("Id") || !answer.contains("Data") || !answer["Data"].is_object())
            return false;
        const nlohmann::json& data = answer["Data"];

        printer          = ElegooDiscoveredPrinter();
        printer.ip       = sender_ip;
        printer.name     = text(data, "Name");
        printer.model    = text(data, "MachineName");
        printer.firmware = text(data, "FirmwareVersion");
        // The printer writes its firmware as "V1.4.49"
        if (!printer.firmware.empty() && printer.firmware.front() == 'V')
            printer.firmware.erase(0, 1);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<ElegooDiscoveredPrinter> ElegooDiscovery::discover(const std::vector<std::string>& known_hosts, std::chrono::milliseconds timeout)
{
    using boost::asio::ip::udp;

    std::vector<ElegooDiscoveredPrinter> found;
    try {
        boost::asio::io_context ioc;
        udp::socket             socket(ioc, udp::endpoint(udp::v4(), 0));
        socket.set_option(boost::asio::socket_base::broadcast(true));

        // Where to ask: everyone, the /24 network of each address of this computer, and the printers already known.
        std::set<std::string> targets{"255.255.255.255"};
        boost::system::error_code ec;
        udp::resolver             resolver(ioc);
        for (const auto& entry : resolver.resolve(udp::v4(), boost::asio::ip::host_name(), "", ec))
            targets.insert(subnet_broadcast(entry.endpoint().address().to_v4()));
        for (const std::string& host : known_hosts) {
            const auto address = boost::asio::ip::make_address_v4(host, ec);
            if (!ec) {
                targets.insert(host);
                targets.insert(subnet_broadcast(address));
            }
        }

        const auto send_all = [&] {
            for (const std::string& target : targets) {
                boost::system::error_code send_ec;
                socket.send_to(boost::asio::buffer(std::string(ELEGOO_DISCOVERY_MESSAGE)),
                               udp::endpoint(boost::asio::ip::make_address_v4(target), ELEGOO_DISCOVERY_PORT), 0, send_ec);
            }
        };

        std::array<char, 4096> buffer{};
        udp::endpoint          sender;
        std::set<std::string>  seen;
        const auto             receive = [&](auto& self) -> void {
            socket.async_receive_from(boost::asio::buffer(buffer), sender, [&](const boost::system::error_code& error, std::size_t size) {
                if (error)
                    return;
                ElegooDiscoveredPrinter printer;
                if (parse_response(std::string(buffer.data(), size), sender.address().to_string(), printer) && seen.insert(printer.ip).second)
                    found.push_back(std::move(printer));
                self(self);
            });
        };

        // A datagram can be lost, so the question is asked again halfway through the wait.
        send_all();
        receive(receive);
        ioc.run_for(timeout / 2);
        send_all();
        ioc.run_for(timeout - timeout / 2);

        socket.close(ec);
        ioc.restart();
        ioc.run();
    } catch (const std::exception& e) {
        BOOST_LOG_TRIVIAL(warning) << "Elegoo discovery failed: " << e.what();
    }

    std::sort(found.begin(), found.end(), [](const ElegooDiscoveredPrinter& a, const ElegooDiscoveredPrinter& b) { return a.ip < b.ip; });
    return found;
}

} // namespace Slic3r
