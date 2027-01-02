#include "Flashforge.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/asio.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address_v4.hpp>
#include <boost/asio/ip/host_name.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/socket_base.hpp>
#include <boost/beast/core/detail/base64.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <wx/string.h>

#include "FlashforgeDeviceServer.hpp"
#include "FlashforgeGX.hpp"
#include "Http.hpp"
#include "PrintHost.hpp"
#include "SerialMessage.hpp"
#include "SerialMessageType.hpp"
#include "TCPConsole.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/I18N.hpp"

namespace fs = boost::filesystem;
using json   = nlohmann::json;

namespace Slic3r {

namespace {

constexpr unsigned short FLASHFORGE_DISCOVERY_PORT        = 48899;
constexpr unsigned short FLASHFORGE_DISCOVERY_LISTEN_PORT = 18007;

// FlashPrint Adventurer upload (AD3 capture): M601 → M28 → ~64 KiB data writes →
// ~0.5 s settle → M29; M23 only for StartPrint (it starts the job on AD3).
constexpr size_t kUploadWriteChunk = 65536;
constexpr auto   kUploadDataTimeout = std::chrono::milliseconds(20000);
constexpr auto   kUploadSaveTimeout = std::chrono::milliseconds(300000);
constexpr auto   kPreM29Settle      = std::chrono::milliseconds(500);

const std::array<unsigned char, 20> FLASHFORGE_DISCOVERY_MESSAGE = {
    0x77, 0x77, 0x77, 0x2e, 0x75, 0x73, 0x72, 0x22,
    0x65, 0x36, 0xc0, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00
};

std::string trim_null_terminated_ascii(const char *data, size_t len)
{
    std::string out(data, data + len);
    const auto  pos = out.find('\0');
    if (pos != std::string::npos)
        out.resize(pos);
    boost::trim(out);
    return out;
}

bool parse_discovery_response(const std::vector<unsigned char> &response, const std::string &ip_address, FlashforgeDiscoveredPrinter &printer)
{
    if (response.size() < 0xC4)
        return false;

    printer.name          = trim_null_terminated_ascii(reinterpret_cast<const char *>(response.data()), 32);
    printer.serial_number = trim_null_terminated_ascii(reinterpret_cast<const char *>(response.data() + 0x92), 32);
    printer.ip_address    = ip_address;
    return !(printer.name.empty() && printer.serial_number.empty());
}

std::vector<std::string> get_discovery_broadcast_addresses()
{
    std::set<std::string> addresses = {"255.255.255.255", "192.168.0.255", "192.168.1.255"};

    try {
        boost::asio::io_context        io_context;
        boost::asio::ip::tcp::resolver resolver(io_context);
        boost::system::error_code      ec;
        const auto                     host_name = boost::asio::ip::host_name(ec);
        if (!ec) {
            const auto results = resolver.resolve(boost::asio::ip::tcp::v4(), host_name, "", ec);
            if (!ec) {
                for (const auto &entry : results) {
                    const auto addr = entry.endpoint().address();
                    if (!addr.is_v4())
                        continue;

                    const auto bytes = addr.to_v4().to_bytes();
                    if (bytes[0] == 127)
                        continue;

                    addresses.insert((boost::format("%1%.%2%.%3%.255") % static_cast<int>(bytes[0]) %
                                      static_cast<int>(bytes[1]) % static_cast<int>(bytes[2]))
                                         .str());
                }
            }
        }
    } catch (...) {
    }

    return {addresses.begin(), addresses.end()};
}

std::string safe_config_string(DynamicPrintConfig *config, const char *key)
{
    if (config == nullptr)
        return {};

    if (const auto *opt = config->option<ConfigOptionString>(key); opt != nullptr)
        return opt->value;

    return {};
}

bool try_parse_json_int(const json &value, int &out)
{
    try {
        if (value.is_number_integer() || value.is_number_unsigned()) {
            out = value.get<int>();
            return true;
        }

        if (value.is_boolean()) {
            out = value.get<bool>() ? 1 : 0;
            return true;
        }

        if (value.is_string()) {
            std::string text = value.get<std::string>();
            boost::trim(text);
            if (text.empty())
                return false;

            size_t     pos    = 0;
            const long parsed = std::stol(text, &pos, 10);
            if (pos == text.size()) {
                out = static_cast<int>(parsed);
                return true;
            }
        }
    } catch (...) {
    }

    return false;
}

bool validate_local_api_response(const std::string &response_body, wxString &error_msg)
{
    const auto parsed = json::parse(response_body, nullptr, false, true);
    if (parsed.is_discarded() || !parsed.is_object()) {
        error_msg = _(L("Flashforge returned an invalid JSON response."));
        return false;
    }

    int  result_code = 0;
    bool has_code    = false;

    if (parsed.contains("code"))
        has_code = try_parse_json_int(parsed["code"], result_code);
    if (!has_code && parsed.contains("err"))
        has_code = try_parse_json_int(parsed["err"], result_code);

    if (has_code && result_code != 0) {
        std::string message;
        if (parsed.contains("message") && parsed["message"].is_string())
            message = parsed["message"].get<std::string>();
        else if (parsed.contains("msg") && parsed["msg"].is_string())
            message = parsed["msg"].get<std::string>();

        if (message.empty())
            message = _u8L("Request failed");

        // TRN %1% is the error code returned by the printer, %2% its error message.
        error_msg = GUI::from_u8((boost::format(_u8L("Flashforge local API error %1%: %2%")) % result_code % message).str());
        return false;
    }

    return true;
}

std::string sanitize_flashforge_filename(const std::string &filename, const std::string &fallback_extension = {}, bool local_api = false)
{
    std::string basename = fs::path(filename).filename().string();
    if (basename.empty()) {
        basename = "print";
        if (!fallback_extension.empty())
            basename += fallback_extension;
    }

    for (char &ch : basename) {
        const bool is_ascii_alnum = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
        // Local API accepts the same names as FlashPrint/Orca-Flashforge: everything except <>[]:/\|?*" and control chars
        const bool is_allowed = local_api && static_cast<unsigned char>(ch) >= 0x20 && !std::strchr("<>[]:/\\|?*\"", ch);
        if (!is_ascii_alnum && !is_allowed && ch != '.' && ch != '_' && ch != '-')
            ch = '_';
    }

    return basename;
}

std::string shorten_sd_filename(std::string upload_filename, const std::string &fallback_extension, bool is_gx)
{
    boost::filesystem::path path(upload_filename);
    std::string             stem = path.stem().string();
    std::string             ext  = boost::algorithm::to_lower_copy(path.extension().string());
    if (ext.empty())
        ext = is_gx ? ".gx" : fallback_extension;
    if (stem.size() > 20)
        stem = stem.substr(0, 20);
    return sanitize_flashforge_filename(stem + ext, ext);
}

std::string read_file_bytes(const fs::path &path)
{
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in)
        return {};
    in.seekg(0, std::ios::end);
    const auto pos = in.tellg();
    if (pos <= 0)
        return {};
    std::vector<char> buf(static_cast<size_t>(pos));
    in.seekg(0, std::ios::beg);
    in.read(buf.data(), pos);
    return std::string(buf.begin(), buf.end());
}

} // namespace

Flashforge::Flashforge(DynamicPrintConfig *config)
{
    m_host          = safe_config_string(config, "print_host");
    m_serial_number = safe_config_string(config, "flashforge_serial_number");
    m_check_code    = safe_config_string(config, "printhost_apikey");
    m_printer_model = safe_config_string(config, "printer_model");
}

// Only the older Adventurer/Finder firmware needs the .gx (xgcode) wrapper to show progress and a thumbnail.
// The Adventurer 5M / 5M Pro / AD5X firmware stores and prints plain .gcode and .3mf (M27 reports progress for
// them), and only that firmware family offers the port 8898 local API.
bool Flashforge::wants_gx_wrap() const
{
    if (uses_local_api())
        return false;
    const std::string model = boost::algorithm::to_lower_copy(m_printer_model);
    if (model.find("5m") != std::string::npos || model.find("ad5x") != std::string::npos)
        return false;
    return true;
}

const char *Flashforge::get_name() const { return "Flashforge"; }

std::string Flashforge::get_print_host_webui(DynamicPrintConfig *config)
{
    if (config == nullptr)
        return {};

    // The Device tab is always the built-in dashboard: camera, controls and print log. Device UI
    // (print_host_webui) is not used for Flashforge: a camera URL kept there from older versions used
    // to replace the whole tab with the bare stream.
    const std::string host = config->opt_string("print_host");
    if (host.empty())
        return {};

    // Prefer the built-in localhost device dashboard over bare http://print_host,
    // which connection-refuses on stock Flashforge firmware (#6106).
    return FlashforgeDeviceServer::instance().ensure_url_for_host(host, "8899", safe_config_string(config, "printer_model"),
                                                                  safe_config_string(config, "flashforge_serial_number"),
                                                                  safe_config_string(config, "printhost_apikey"));
}

bool Flashforge::discover_printers(std::vector<FlashforgeDiscoveredPrinter> &printers, wxString &msg, int timeout_ms, int idle_timeout_ms, int max_retries)
{
    printers.clear();

    try {
        const auto                                   broadcast_addresses = get_discovery_broadcast_addresses();
        std::map<std::string, FlashforgeDiscoveredPrinter> by_ip;

        for (int attempt = 0; attempt < std::max(1, max_retries); ++attempt) {
            boost::asio::io_context      io_context;
            boost::asio::ip::udp::socket socket(io_context);
            boost::system::error_code    ec;

            socket.open(boost::asio::ip::udp::v4(), ec);
            if (ec) {
                msg = wxString::FromUTF8(ec.message().c_str());
                return false;
            }

            socket.set_option(boost::asio::socket_base::broadcast(true), ec);
            if (ec) {
                msg = wxString::FromUTF8(ec.message().c_str());
                return false;
            }

            socket.set_option(boost::asio::socket_base::reuse_address(true), ec);
            if (ec) {
                msg = wxString::FromUTF8(ec.message().c_str());
                return false;
            }

            socket.bind({boost::asio::ip::udp::v4(), FLASHFORGE_DISCOVERY_LISTEN_PORT}, ec);
            if (ec) {
                msg = wxString::FromUTF8(ec.message().c_str());
                return false;
            }

            for (const auto &addr : broadcast_addresses) {
                socket.send_to(boost::asio::buffer(FLASHFORGE_DISCOVERY_MESSAGE),
                               {boost::asio::ip::make_address_v4(addr, ec), FLASHFORGE_DISCOVERY_PORT}, 0, ec);
                ec.clear();
            }

            socket.non_blocking(true, ec);
            if (ec) {
                msg = wxString::FromUTF8(ec.message().c_str());
                return false;
            }

            const auto start      = std::chrono::steady_clock::now();
            auto       last_reply = start;

            while (true) {
                const auto now = std::chrono::steady_clock::now();
                if (std::chrono::duration_cast<std::chrono::milliseconds>(now - start).count() >= timeout_ms)
                    break;
                if (!by_ip.empty() && std::chrono::duration_cast<std::chrono::milliseconds>(now - last_reply).count() >= idle_timeout_ms)
                    break;

                std::vector<unsigned char>    buffer(512);
                boost::asio::ip::udp::endpoint remote_endpoint;
                const auto                    received = socket.receive_from(boost::asio::buffer(buffer), remote_endpoint, 0, ec);
                if (!ec) {
                    buffer.resize(received);
                    FlashforgeDiscoveredPrinter printer;
                    if (parse_discovery_response(buffer, remote_endpoint.address().to_string(), printer)) {
                        by_ip[printer.ip_address] = std::move(printer);
                        last_reply                = std::chrono::steady_clock::now();
                    }
                } else if (ec == boost::asio::error::would_block || ec == boost::asio::error::try_again) {
                    ec.clear();
                    std::this_thread::sleep_for(std::chrono::milliseconds(50));
                } else {
                    msg = wxString::FromUTF8(ec.message().c_str());
                    return false;
                }
            }

            if (!by_ip.empty())
                break;
        }

        for (auto &[_, printer] : by_ip)
            printers.emplace_back(std::move(printer));

        std::sort(printers.begin(), printers.end(), [](const FlashforgeDiscoveredPrinter &lhs, const FlashforgeDiscoveredPrinter &rhs) {
            if (lhs.name != rhs.name)
                return lhs.name < rhs.name;
            return lhs.ip_address < rhs.ip_address;
        });

        if (printers.empty()) {
            msg = _(L("No Flashforge printers were discovered on the local network."));
            return false;
        }

        return true;
    } catch (const std::exception &ex) {
        msg = wxString::FromUTF8(ex.what());
        return false;
    }
}

bool Flashforge::test(wxString &msg) const
{
    if (uses_local_api())
        return test_local_api(msg);

    Utils::TCPConsole client(m_host, m_console_port);
    client.set_line_delimiter("\r\n");
    client.enqueue_cmd(m_control_cmd);
    client.enqueue_cmd(Slic3r::Utils::SerialMessage{"~M602", Slic3r::Utils::Command});
    const bool res = client.run_queue();
    if (!res)
        msg = wxString::FromUTF8(client.error_message().c_str());
    return res;
}

wxString Flashforge::get_test_ok_msg() const
{
    if (uses_local_api())
        return _(L("Connected to Flashforge local API successfully."));
    return _(L("Serial connection to Flashforge is working correctly."));
}

wxString Flashforge::get_test_failed_msg(wxString &msg) const
{
    const std::string prefix = uses_local_api() ?
        _utf8(L("Could not connect to Flashforge local API")) :
        _utf8(L("Could not connect to Flashforge via serial"));
    return GUI::from_u8((boost::format("%s: %s") % prefix % std::string(msg.ToUTF8())).str());
}

bool Flashforge::upload(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn, InfoFn /*info_fn*/) const
{
    if (uses_local_api())
        return upload_local_api(std::move(upload_data), std::move(progress_fn), std::move(error_fn));

    // Hold the console exclusively: Device View snapshots on 8899 will corrupt M28 otherwise.
    FlashforgeDeviceServer::PrinterIoLock printer_lock;

    Utils::TCPConsole client(m_host, m_console_port);
    client.set_line_delimiter("\r\n");

    try {
        const std::string fallback_extension = upload_data.source_path.extension().string().empty()
            ? ".gcode"
            : upload_data.source_path.extension().string();
        std::string upload_filename = sanitize_flashforge_filename(upload_data.upload_path.string(), fallback_extension);
        std::string file_bytes      = read_file_bytes(upload_data.source_path);
        if (file_bytes.empty()) {
            error_fn(_(L("Failed to read the file for upload.")));
            return false;
        }

        // Wrap plain G-code as .gx so older firmware can track progress / show thumbnail.
        if (!is_flashforge_gx_payload(file_bytes) && !upload_data.use_3mf && wants_gx_wrap()) {
            auto gx = build_flashforge_gx(file_bytes);
            if (!gx.empty()) {
                file_bytes.assign(reinterpret_cast<const char *>(gx.data()), gx.size());
                upload_filename = sanitize_flashforge_filename(flashforge_gx_upload_filename(upload_filename), ".gx");
            } else {
                BOOST_LOG_TRIVIAL(warning) << "[Flashforge] GX conversion failed; uploading raw G-code";
            }
        } else if (is_flashforge_gx_payload(file_bytes)) {
            upload_filename = sanitize_flashforge_filename(flashforge_gx_upload_filename(upload_filename), ".gx");
        }

        // The 20-character SD name limit is an Adventurer 3 / Finder rule. The 5M family keeps full names, and it needs
        // the ".gcode.3mf" double extension of a sliced 3MF: shortened to "<20 chars>.3mf" the firmware takes it for an
        // unsliced project and stops at "No temps key provided" while homing (seen on a 5M Pro, fw 3.2.7).
        if (wants_gx_wrap() || is_flashforge_gx_payload(file_bytes))
            upload_filename = shorten_sd_filename(upload_filename, fallback_extension, is_flashforge_gx_payload(file_bytes));
        else if (upload_data.use_3mf && boost::algorithm::iends_with(upload_filename, ".3mf") &&
                 !boost::algorithm::iends_with(upload_filename, ".gcode.3mf"))
            upload_filename = upload_filename.substr(0, upload_filename.size() - 4) + ".gcode.3mf";

        const std::string progress_buf;
        const size_t      total  = file_bytes.size();
        size_t            sent   = 0;
        bool              cancel = false;
        bool              res    = true;

        client.set_write_timeout(kUploadDataTimeout);
        client.set_read_timeout(kUploadDataTimeout);
        client.set_tcp_queue_delay(std::chrono::milliseconds(0));

        const auto fail_upload = [&](const wxString &msg) {
            BOOST_LOG_TRIVIAL(error) << "[Flashforge] upload error: " << msg.ToUTF8().data();
            error_fn(msg);
            res = false;
            // Best-effort release: a failed M28 leaves the console held until M602 / reboot.
            try {
                client.disconnect();
                Utils::TCPConsole release(m_host, m_console_port);
                release.set_line_delimiter("\r\n");
                release.set_write_timeout(std::chrono::milliseconds(5000));
                release.set_read_timeout(std::chrono::milliseconds(5000));
                release.enqueue_cmd(m_control_cmd);
                release.enqueue_cmd(Slic3r::Utils::SerialMessage{"~M602", Slic3r::Utils::Command});
                release.run_queue(/*disconnect_when_done=*/true);
            } catch (...) {
            }
        };

        {
            Http::Progress start_progress(0, 0, total, 0, progress_buf);
            progress_fn(std::move(start_progress), cancel);
            if (cancel) {
                fail_upload(_(L("Upload cancelled")));
                return false;
            }
        }

        client.set_data_progress_callback([&](std::size_t nbytes) {
            sent = std::min(total, sent + nbytes);
            Http::Progress progress(0, 0, total, sent, progress_buf);
            progress_fn(std::move(progress), cancel);
            if (cancel)
                client.disconnect();
        });

        client.enqueue_cmd(m_control_cmd);
        res = client.run_queue(/*disconnect_when_done=*/false);
        if (!res) {
            fail_upload(wxString::FromUTF8(client.error_message().c_str()));
            return false;
        }

        client.enqueue_cmd(Slic3r::Utils::SerialMessage{
            (boost::format("~M28 %1% 0:/user/%2%") % file_bytes.size() % upload_filename).str(),
            Slic3r::Utils::Command});
        for (size_t offset = 0; offset < total; offset += kUploadWriteChunk) {
            const size_t n = std::min(kUploadWriteChunk, total - offset);
            client.enqueue_cmd(Slic3r::Utils::SerialMessage{file_bytes.substr(offset, n), Slic3r::Utils::Data});
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("[Flashforge] Uploading %1% bytes as %2%") % total % upload_filename;
        res = client.run_queue(/*disconnect_when_done=*/false);
        client.set_data_progress_callback({});
        if (!res) {
            fail_upload(wxString::FromUTF8(client.error_message().c_str()));
            return false;
        }
        if (cancel) {
            fail_upload(_(L("Upload cancelled")));
            return false;
        }

        {
            Http::Progress done_progress(0, 0, total, total, progress_buf);
            progress_fn(std::move(done_progress), cancel);
        }

        client.drain_idle_input(std::chrono::milliseconds(250));
        std::this_thread::sleep_for(kPreM29Settle);
        client.set_write_timeout(kUploadSaveTimeout);
        client.set_read_timeout(kUploadSaveTimeout);
        client.enqueue_cmd(Slic3r::Utils::SerialMessage{"~M29", Slic3r::Utils::Command});
        res = client.run_queue(/*disconnect_when_done=*/false);
        if (!res) {
            fail_upload(wxString::FromUTF8(client.error_message().c_str()));
            return false;
        }
        {
            const std::string m29 = client.last_response();
            if (boost::algorithm::icontains(m29, "Error") ||
                boost::algorithm::icontains(m29, "Not Aviable") ||
                boost::algorithm::icontains(m29, "Not Available")) {
                fail_upload(GUI::from_u8((boost::format(
                    _u8L("Upload of %1% failed while saving on the printer.\nPrinter response:\n%2%")) %
                    upload_filename % m29).str()));
                return false;
            }
        }

        // On AD3, M23 both selects and starts the job (no M24). Skip it for Upload-only.
        if (upload_data.post_action == PrintHostPostUploadAction::StartPrint) {
            client.enqueue_cmd(Slic3r::Utils::SerialMessage{
                (boost::format("~M23 0:/user/%1%") % upload_filename).str(), Slic3r::Utils::Command});
            res = client.run_queue(/*disconnect_when_done=*/false);
            if (!res) {
                fail_upload(wxString::FromUTF8(client.error_message().c_str()));
                return false;
            }
            const std::string m23 = client.last_response();
            if (boost::algorithm::icontains(m23, "Size: 0") ||
                (boost::algorithm::icontains(m23, "Error") && !boost::algorithm::icontains(m23, "Error: 0"))) {
                fail_upload(GUI::from_u8((boost::format(
                    _u8L("Upload of %1% failed on the printer (empty or invalid file).\nPrinter response:\n%2%")) %
                    upload_filename % m23).str()));
                return false;
            }
        }

        client.enqueue_cmd(Slic3r::Utils::SerialMessage{"~M602", Slic3r::Utils::Command});
        res = client.run_queue(/*disconnect_when_done=*/true);
        if (!res) {
            fail_upload(wxString::FromUTF8(client.error_message().c_str()));
            return false;
        }

        BOOST_LOG_TRIVIAL(info) << boost::format("[Flashforge] Stored on printer as %1%") % upload_filename;
        return true;
    } catch (const std::exception &e) {
        BOOST_LOG_TRIVIAL(error) << boost::format("[Flashforge] upload exception: %1%") % e.what();
        error_fn(wxString::FromUTF8(e.what()));
        return false;
    }
}

bool Flashforge::test_local_api(wxString &msg) const
{
    std::string body;
    return request_local_api_json("detail", json{{"serialNumber", m_serial_number}, {"checkCode", m_check_code}}.dump(), body, msg);
}

bool Flashforge::fetch_material_slots(std::vector<FlashforgeMaterialSlot> &slots, bool *supports_material_station, wxString &msg) const
{
    slots.clear();

    if (!uses_local_api()) {
        msg = _(L("Flashforge local API requires both serial number and access code."));
        return false;
    }

    std::string body;
    if (!request_local_api_json("detail", json{{"serialNumber", m_serial_number}, {"checkCode", m_check_code}}.dump(), body, msg))
        return false;

    if (!parse_material_slots(body, slots, supports_material_station)) {
        msg = _(L("Flashforge returned an invalid JSON response."));
        return false;
    }

    return true;
}

bool Flashforge::parse_material_slots(const std::string &body, std::vector<FlashforgeMaterialSlot> &slots, bool *supports_material_station)
{
    slots.clear();

    const auto parsed = json::parse(body, nullptr, false, true);
    if (parsed.is_discarded())
        return false;

    const auto &detail  = parsed.contains("detail") ? parsed["detail"] : parsed;
    const auto &station = detail.contains("matlStationInfo") ? detail["matlStationInfo"] :
                          detail.contains("MatlStationInfo") ? detail["MatlStationInfo"] :
                                                              json();
    const auto &slot_infos = station.contains("slotInfos") ? station["slotInfos"] :
                             station.contains("SlotInfos") ? station["SlotInfos"] :
                                                             json::array();

    bool reports_material_station = false;

    int has_material_station_flag = 0;
    if (detail.contains("hasMatlStation") && try_parse_json_int(detail["hasMatlStation"], has_material_station_flag))
        reports_material_station = has_material_station_flag != 0;
    else if (detail.contains("HasMatlStation") && try_parse_json_int(detail["HasMatlStation"], has_material_station_flag))
        reports_material_station = has_material_station_flag != 0;

    int slot_count = 0;
    if (station.contains("slotCnt") && try_parse_json_int(station["slotCnt"], slot_count))
        reports_material_station = reports_material_station || slot_count > 0;
    else if (station.contains("SlotCnt") && try_parse_json_int(station["SlotCnt"], slot_count))
        reports_material_station = reports_material_station || slot_count > 0;

    if (slot_infos.is_array() && !slot_infos.empty())
        reports_material_station = true;

    if (supports_material_station != nullptr)
        *supports_material_station = reports_material_station;

    for (const auto &slot : slot_infos) {
        if (!slot.is_object())
            continue;
        FlashforgeMaterialSlot info;
        info.slot_id = static_cast<int>(slots.size()) + 1;
        if (const auto it = slot.find("slotId"); it != slot.end())
            try_parse_json_int(*it, info.slot_id);
        int has_filament = 0;
        if (const auto it = slot.find("hasFilament"); it != slot.end() && try_parse_json_int(*it, has_filament))
            info.has_filament = has_filament != 0;
        if (const auto it = slot.find("materialName"); it != slot.end() && it->is_string())
            info.material_name = it->get<std::string>();
        if (const auto it = slot.find("materialColor"); it != slot.end() && it->is_string())
            info.material_color = it->get<std::string>();
        slots.emplace_back(std::move(info));
    }

    return true;
}

bool Flashforge::upload_local_api(PrintHostUpload upload_data, ProgressFn progress_fn, ErrorFn error_fn) const
{
    bool        res = true;
    std::string material_map_b64;
    std::string material_map_json     = "[]";
    auto        leveling_before_print = upload_data.extended_info["levelingBeforePrint"] == "1";
    auto        time_lapse_video      = upload_data.extended_info["timeLapseVideo"] == "1";
    auto        use_material_station  = upload_data.extended_info["useMatlStation"] == "1";
    auto        flow_calibration      = upload_data.extended_info["flowCalibration"] == "1";

    if (auto it = upload_data.extended_info.find("materialMappings"); it != upload_data.extended_info.end())
        material_map_json = it->second;

    material_map_b64.resize(boost::beast::detail::base64::encoded_size(material_map_json.size()));
    material_map_b64.resize(boost::beast::detail::base64::encode(material_map_b64.data(), material_map_json.data(), material_map_json.size()));

    auto              url                = make_http_url("uploadGcode");
    const std::string fallback_extension = upload_data.source_path.extension().string().empty()
        ? (upload_data.use_3mf ? ".3mf" : ".gcode")
        : upload_data.source_path.extension().string();
    auto filename = sanitize_flashforge_filename(upload_data.upload_path.string(), fallback_extension, true);

    fs::path upload_source = upload_data.source_path;
    fs::path temp_gx_path;
    const auto remove_temp = [&]() {
        if (!temp_gx_path.empty()) {
            boost::system::error_code ec;
            fs::remove(temp_gx_path, ec);
        }
    };

    if (!upload_data.use_3mf && wants_gx_wrap()) {
        try {
            std::string bytes = read_file_bytes(upload_data.source_path);
            if (!is_flashforge_gx_payload(bytes)) {
                auto gx = build_flashforge_gx(bytes);
                if (!gx.empty()) {
                    temp_gx_path = fs::temp_directory_path() / fs::unique_path("orcaslicer-ff-%%%%-%%%%-%%%%-%%%%.gx");
                    std::ofstream out(temp_gx_path.string(), std::ios::binary);
                    out.write(reinterpret_cast<const char *>(gx.data()), static_cast<std::streamsize>(gx.size()));
                    out.close();
                    upload_source = temp_gx_path;
                    filename      = sanitize_flashforge_filename(flashforge_gx_upload_filename(filename), ".gx", true);
                }
            } else {
                filename = sanitize_flashforge_filename(flashforge_gx_upload_filename(filename), ".gx", true);
            }
        } catch (const std::exception &ex) {
            BOOST_LOG_TRIVIAL(warning) << "[Flashforge] GX conversion skipped: " << ex.what();
        }
    }

    std::string file_size;
    try {
        file_size = std::to_string(fs::file_size(upload_source));
    } catch (...) {
        file_size = "0";
    }

    auto http = Http::post(url);
    http.header("serialNumber", m_serial_number)
        .header("checkCode", m_check_code)
        .header("fileSize", file_size)
        .header("printNow", upload_data.post_action == PrintHostPostUploadAction::StartPrint ? "true" : "false")
        .header("levelingBeforePrint", leveling_before_print ? "true" : "false")
        .header("flowCalibration", flow_calibration ? "true" : "false")
        .header("firstLayerInspection", "false")
        .header("timeLapseVideo", time_lapse_video ? "true" : "false")
        .header("useMatlStation", use_material_station ? "true" : "false")
        .header("gcodeToolCnt", upload_data.extended_info["gcodeToolCnt"])
        .header("materialMappings", material_map_b64)
        .form_add_file("gcodeFile", upload_source.string(), filename)
        .on_complete([&](std::string body, unsigned status) {
            wxString msg;
            if (!validate_local_api_response(body, msg)) {
                BOOST_LOG_TRIVIAL(error) << boost::format("[Flashforge] upload rejected: HTTP %1% body: `%2%`") % status % body;
                error_fn(msg);
                res = false;
            }
        })
        .on_error([&](std::string body, std::string error, unsigned status) {
            BOOST_LOG_TRIVIAL(error) << boost::format("[Flashforge] upload failed: %1%, HTTP %2%, body: `%3%`") % error % status % body;
            error_fn(format_error(body, error, status));
            res = false;
        })
        .on_progress([&](Http::Progress progress, bool &cancel) {
            progress_fn(std::move(progress), cancel);
            if (cancel)
                res = false;
        })
        .perform_sync();

    remove_temp();
    return res;
}

bool Flashforge::start_stored_file(const std::string &file_name, bool leveling_before_print, wxString &msg) const
{
    if (!uses_local_api()) {
        msg = _(L("The printer's serial number and check code are needed for this."));
        return false;
    }
    // fileName is the bare name as stored on the printer (Parallel-7 API docs, 5M fw 3.2.7).
    std::string name = file_name;
    if (const auto slash = name.find_last_of("/\\"); slash != std::string::npos)
        name = name.substr(slash + 1);
    const json body = {{"serialNumber", m_serial_number},
                       {"checkCode", m_check_code},
                       {"fileName", name},
                       {"levelingBeforePrint", leveling_before_print}};
    std::string response;
    return request_local_api_json("printGcode", body.dump(), response, msg);
}

bool Flashforge::local_control(const std::string &cmd, const std::string &args_json, wxString &msg) const
{
    if (!uses_local_api()) {
        msg = _(L("The printer's serial number and check code are needed for this."));
        return false;
    }
    json args = json::parse(args_json, nullptr, false);
    if (!args.is_object())
        args = json::object();
    const json body = {{"serialNumber", m_serial_number},
                       {"checkCode", m_check_code},
                       {"payload", {{"cmd", cmd}, {"args", args}}}};
    std::string response;
    return request_local_api_json("control", body.dump(), response, msg);
}

bool Flashforge::fetch_detail(std::string &body, wxString &msg) const
{
    if (!uses_local_api()) {
        msg = _(L("The printer's serial number and check code are needed for this."));
        return false;
    }
    bool ok   = true;
    auto http = Http::post(make_http_url("detail"));
    http.header("Content-Type", "application/json")
        .timeout_connect(3)
        .timeout_max(8)
        .set_post_body(json{{"serialNumber", m_serial_number}, {"checkCode", m_check_code}}.dump())
        .on_complete([&](std::string reply, unsigned) {
            body = std::move(reply);
            if (!validate_local_api_response(body, msg))
                ok = false;
        })
        .on_error([&](std::string reply, std::string error, unsigned status) {
            body = std::move(reply);
            msg  = format_error(body, error, status);
            ok   = false;
        })
        .perform_sync();
    return ok;
}

bool Flashforge::request_local_api_json(const std::string &path, const std::string &body, std::string &response_body, wxString &error_msg) const
{
    bool ok   = true;
    auto http = Http::post(make_http_url(path));
    http.header("Content-Type", "application/json")
        .set_post_body(body)
        .on_complete([&](std::string body_text, unsigned) {
            response_body = std::move(body_text);
            if (!validate_local_api_response(response_body, error_msg))
                ok = false;
        })
        .on_error([&](std::string body_text, std::string error, unsigned status) {
            response_body = std::move(body_text);
            error_msg     = format_error(response_body, error, status);
            ok            = false;
        })
        .perform_sync();
    return ok;
}

std::string Flashforge::make_http_url(const std::string &path) const
{
    return (boost::format("http://%1%:8898/%2%") % extract_host_name() % path).str();
}

std::string Flashforge::extract_host_name() const
{
    std::string host = m_host;
    if (host.find("://") == std::string::npos) {
        const auto slash_pos = host.find('/');
        if (slash_pos != std::string::npos)
            host = host.substr(0, slash_pos);
        return host;
    }

    std::string out  = host;
    CURLU      *hurl = curl_url();
    if (!hurl)
        return host;

    const auto rc = curl_url_set(hurl, CURLUPART_URL, host.c_str(), 0);
    if (rc == CURLUE_OK) {
        char *raw_host = nullptr;
        if (curl_url_get(hurl, CURLUPART_HOST, &raw_host, 0) == CURLUE_OK && raw_host != nullptr) {
            out = raw_host;
            curl_free(raw_host);
        }
    }

    curl_url_cleanup(hurl);
    return out;
}

} // namespace Slic3r
