#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http/message.hpp>
#include <boost/beast/http/read.hpp>
#include <boost/beast/http/status.hpp>
#include <boost/beast/http/string_body.hpp>
#include <boost/beast/http/write.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>

#include <nlohmann/json.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "slic3r/Utils/IPrinterAgent.hpp"
#include "slic3r/Utils/QidiPrinterAgent.hpp"
#include "slic3r/Utils/bambu_networking.hpp"
#include "test_utils.hpp"

using namespace Slic3r;

// ams_mapping2 entries as the print dialog writes them
static const std::string no_choice     = R"({"ams_id": 255, "slot_id": 255})";
static const std::string external_main = R"({"ams_id": 255, "slot_id": 0})";

static std::string box_slot(int box, int slot) { return R"({"ams_id": )" + std::to_string(box) + R"(, "slot_id": )" + std::to_string(slot) + "}"; }

namespace {

namespace http = boost::beast::http;
using tcp      = boost::asio::ip::tcp;

// Answers like an idle QIDI printer, except for requests to the path starting with `stalled`, which get no answer
class StallingPrinter
{
public:
    explicit StallingPrinter(std::string stalled) : m_stalled(std::move(stalled)), m_thread([this] { accept_loop(); }) {}
    ~StallingPrinter()
    {
        m_stopping = true;
        boost::system::error_code ec;
        tcp::socket               wake(m_ioc);
        wake.connect(m_acceptor.local_endpoint(), ec);
        m_thread.join();
        for (std::thread& connection : m_connections)
            connection.join();
    }

    std::string base_url() const { return "http://127.0.0.1:" + std::to_string(m_acceptor.local_endpoint().port()); }
    bool        wait_for_stall() { return m_stall.get_future().wait_for(std::chrono::seconds(10)) == std::future_status::ready; }
    bool        print_started() const { return m_print_started; }

private:
    void accept_loop()
    {
        while (true) {
            tcp::socket               socket(m_ioc);
            boost::system::error_code ec;
            m_acceptor.accept(socket, ec);
            if (m_stopping || ec)
                return;
            m_connections.emplace_back([this, socket = std::move(socket)]() mutable { serve(socket); });
        }
    }

    void serve(tcp::socket& socket)
    {
        boost::system::error_code        ec;
        boost::beast::flat_buffer        buffer;
        http::request<http::string_body> request;
        http::read(socket, buffer, request, ec);
        if (ec)
            return;
        const std::string target(request.target().data(), request.target().size());
        if (boost::starts_with(target, m_stalled)) {
            m_stall.set_value();
            char byte = 0;
            boost::asio::read(socket, boost::asio::buffer(&byte, 1), ec); // Returns once the agent hangs up
            return;
        }
        if (boost::starts_with(target, "/printer/print/start"))
            m_print_started = true;

        http::response<http::string_body> response(http::status::ok, request.version());
        response.body() = boost::starts_with(target, "/printer/objects/query") ?
                              R"({"result": {"status": {"print_stats": {"state": "standby"}}}})" :
                              R"({"result": {"components": ["timelapse"]}})";
        response.keep_alive(false);
        response.prepare_payload();
        http::write(socket, response, ec);
        socket.shutdown(tcp::socket::shutdown_both, ec);
    }

    const std::string        m_stalled;
    std::atomic<bool>        m_stopping{false};
    std::atomic<bool>        m_print_started{false};
    std::promise<void>       m_stall;
    boost::asio::io_context  m_ioc;
    tcp::acceptor            m_acceptor{m_ioc, {boost::asio::ip::make_address("127.0.0.1"), 0}};
    std::vector<std::thread> m_connections;
    std::thread              m_thread;
};

class SendingAgent : public QidiPrinterAgent
{
public:
    explicit SendingAgent(const std::string& base_url) : QidiPrinterAgent("") { device_info.base_url = base_url; }

protected:
    bool accepts_3mf() const override { return false; }
};

} // namespace

TEST_CASE("Cancelling a send does not wait for a QIDI printer that stopped answering", "[QidiPrinterAgent]")
{
    const std::string stalled = GENERATE(as<std::string>{}, "/printer/objects/query?print_stats", "/printer/gcode/script",
                                         "/machine/timelapse/settings");
    CAPTURE(stalled);
    StallingPrinter printer(stalled);
    SendingAgent    agent(printer.base_url());
    agent.fetch_filament_info("", FilamentSyncMode::pull); // Finds the timelapse component

    ScopedTemporaryFile gcode(".gcode");
    boost::nowide::ofstream(gcode.string()) << "G28\n";
    PrintParams params{};
    params.filename    = gcode.string();
    params.ams_mapping = "[0]";

    std::atomic<bool> cancelled{false};
    auto              sending = std::async(std::launch::async, [&] {
        return agent.start_local_print(params, nullptr, [&cancelled] { return cancelled.load(); });
    });
    const bool        reached = printer.wait_for_stall();
    cancelled                 = true;
    // Well under the requests' 10 s limit
    const bool returned = sending.wait_for(std::chrono::seconds(4)) == std::future_status::ready;

    CHECK(reached);
    CHECK(returned);
    CHECK(sending.get() == BAMBU_NETWORK_ERR_CANCELED);
    CHECK_FALSE(printer.print_started());
}

TEST_CASE("A filament mapped to a Box slot turns the Box on and saves that slot in its tool variable", "[QidiPrinterAgent]")
{
    // Filament 2 is mapped to slot 5 (Box 2, slot 1); filaments 0 and 1 have no slot.
    // SAVE_VARIABLE reads VALUE as a Python literal, so the slot name needs its own quotes.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1, 5]", "[" + no_choice + ", " + no_choice + ", " + box_slot(1, 1) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot5'\"");
}

TEST_CASE("Each mapped filament gets its own tool variable line", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("[3, -1, 0]", "[" + box_slot(0, 3) + ", " + no_choice + ", " + box_slot(0, 0) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot3'\"\n"
          "SAVE_VARIABLE VARIABLE=value_t2 VALUE=\"'slot0'\"");
}

TEST_CASE("Filaments on the external spool turn the Box off and save no tool variable", "[QidiPrinterAgent]")
{
    // The print dialog writes -1 in ams_mapping for the external spool and marks it in ams_mapping2.
    // A printer without a Box offers only the external spool, so the dialog maps every filament there.
    const int ams_id = GENERATE(255, 254); // main and deputy external spool
    CAPTURE(ams_id);
    const std::string external = R"({"ams_id": )" + std::to_string(ams_id) + R"(, "slot_id": 0})";

    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", "[" + external + ", " + external + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping with both Box slots and the external spool turns the Box off and keeps the Box slots", "[QidiPrinterAgent]")
{
    // Filament 0 is on the external spool and filament 1 on slot 2.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, 2]", "[" + external_main + ", " + box_slot(0, 2) + "]") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=0\n"
          "SAVE_VARIABLE VARIABLE=value_t1 VALUE=\"'slot2'\"");
}

TEST_CASE("An external spool tray id in the slot mapping turns the Box off", "[QidiPrinterAgent]")
{
    // Calibration prints put the external spool's tray id in ams_mapping itself.
    CHECK(QidiPrinterAgent::build_tool_slot_script("[255]", "[" + external_main + "]") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
    CHECK(QidiPrinterAgent::build_tool_slot_script("[254]", "") == "SAVE_VARIABLE VARIABLE=enable_box VALUE=0");
}

TEST_CASE("A mapping without a usable Box slot or the external spool saves nothing", "[QidiPrinterAgent]")
{
    const std::string mapping = GENERATE(as<std::string>{},
                                         "",           // empty mapping
                                         "[]",         // no filaments
                                         "[-1, -1]",   // no filament has a slot
                                         "[16]",       // past the firmware's slot15
                                         "[\"slot1\"]", // not a slot index
                                         "{\"0\": 1}", // not an array
                                         "[1,");       // not valid JSON
    CAPTURE(mapping);
    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "").empty());
}

TEST_CASE("A filament with no choice in ams_mapping2 is not taken for the external spool", "[QidiPrinterAgent]")
{
    const std::string mapping2 = GENERATE(as<std::string>{},
                                          "[" + no_choice + ", " + no_choice + "]", // no filament was mapped
                                          "[" + box_slot(0, 1) + "]",               // a Box slot the dialog then dropped
                                          R"([{"ams_id": "255", "slot_id": 0}])",   // not a number
                                          R"({"ams_id": 255, "slot_id": 0})",       // not an array
                                          "[{");                                    // not valid JSON
    CAPTURE(mapping2);
    CHECK(QidiPrinterAgent::build_tool_slot_script("[-1, -1]", mapping2).empty());
}

TEST_CASE("The external spool is not read from a mapping that is not an array", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::build_tool_slot_script("", "[" + external_main + "]").empty());
}

TEST_CASE("Filaments past the firmware's last tool variable are skipped", "[QidiPrinterAgent]")
{
    // The firmware has value_t0 to value_t15: filament 15 maps to slot 1, filament 16 to slot 4.
    std::string mapping = "[";
    for (int filament = 0; filament < 15; ++filament)
        mapping += "-1, ";
    mapping += "1, 4]";

    CHECK(QidiPrinterAgent::build_tool_slot_script(mapping, "") ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t15 VALUE=\"'slot1'\"");
}

TEST_CASE("The print start of a 3MF names the plate to print", "[QidiPrinterAgent]")
{
    PrintParams params;
    params.plate_index = 2;

    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode.3mf") ==
          nlohmann::json{{"filename", "Cube.gcode.3mf"}, {"plateindex", "2"}});
    CHECK(QidiPrinterAgent::print_start_request(params, "Cube.gcode") == nlohmann::json{{"filename", "Cube.gcode"}});
}

TEST_CASE("The print script saves the Box mapping before the print options", "[QidiPrinterAgent]")
{
    PrintParams params{};
    params.ams_mapping       = "[3]";
    params.ams_mapping2      = "[" + box_slot(0, 3) + "]";
    params.task_bed_leveling = true;
    params.extra_options     = R"({"polar_cooler": true})";

    CHECK(QidiPrinterAgent::build_print_script(params, true, true) ==
          "SAVE_VARIABLE VARIABLE=enable_box VALUE=1\n"
          "SAVE_VARIABLE VARIABLE=value_t0 VALUE=\"'slot3'\"\n"
          "G31\n"
          "SAVE_VARIABLE VARIABLE=enable_polar_cooler VALUE=1");
}

TEST_CASE("The print script picks the leveling macro from the dialog's Auto Bed Leveling", "[QidiPrinterAgent]")
{
    PrintParams params{};
    params.task_bed_leveling = GENERATE(true, false);
    CAPTURE(params.task_bed_leveling);

    CHECK(QidiPrinterAgent::build_print_script(params, true, false) == (params.task_bed_leveling ? "G31" : "G32"));
}

TEST_CASE("The print script sends no leveling macro to a printer without G31 and G32", "[QidiPrinterAgent]")
{
    PrintParams params{};
    params.task_bed_leveling = GENERATE(true, false);
    CAPTURE(params.task_bed_leveling);

    CHECK(QidiPrinterAgent::build_print_script(params, false, false).empty());
}

TEST_CASE("The print script sets the polar cooler to the dialog's choice", "[QidiPrinterAgent]")
{
    const bool  on = GENERATE(true, false);
    PrintParams params{};
    params.extra_options = std::string(R"({"polar_cooler": )") + (on ? "true" : "false") + "}";

    CHECK(QidiPrinterAgent::build_print_script(params, false, true) ==
          std::string("SAVE_VARIABLE VARIABLE=enable_polar_cooler VALUE=") + (on ? "1" : "0"));
}

TEST_CASE("The print script turns the polar cooler off when the dialog did not offer it", "[QidiPrinterAgent]")
{
    PrintParams params{};
    params.extra_options = GENERATE(as<std::string>{}, "", "{}", "not json", R"({"polar_cooler": "yes"})");
    CAPTURE(params.extra_options);

    CHECK(QidiPrinterAgent::build_print_script(params, false, true) == "SAVE_VARIABLE VARIABLE=enable_polar_cooler VALUE=0");
}

TEST_CASE("The print script sets no polar cooler on a printer whose firmware can't drive one", "[QidiPrinterAgent]")
{
    PrintParams params{};
    params.extra_options = R"({"polar_cooler": true})";

    CHECK(QidiPrinterAgent::build_print_script(params, false, false).empty());
}

TEST_CASE("The polar cooler setting is read from the printer's config items", "[QidiPrinterAgent]")
{
    CHECK(QidiPrinterAgent::polar_cooler_setting({{"config_items", {{"printing.polar_cooler", "1"}}}}) == std::optional<bool>(true));
    CHECK(QidiPrinterAgent::polar_cooler_setting({{"config_items", {{"printing.polar_cooler", "0"}}}}) == std::optional<bool>(false));
}

TEST_CASE("A message without the polar cooler setting leaves it unknown", "[QidiPrinterAgent]")
{
    const std::string stats = GENERATE(as<std::string>{}, "{}", R"({"config_items": null})", R"({"config_items": {"printing.cache": "1"}})");
    CAPTURE(stats);

    CHECK_FALSE(QidiPrinterAgent::polar_cooler_setting(nlohmann::json::parse(stats)).has_value());
}

TEST_CASE("A print starts only while Klipper is idle", "[QidiPrinterAgent]")
{
    const std::string idle = GENERATE(as<std::string>{}, "standby", "complete", "cancelled", "error");
    CHECK(QidiPrinterAgent::is_ready_to_print(idle));

    const std::string busy = GENERATE(as<std::string>{}, "printing", "paused", "");
    CHECK_FALSE(QidiPrinterAgent::is_ready_to_print(busy));
}

TEST_CASE("A Box slot's filament name matches its per-printer preset", "[QidiPrinterAgent]")
{
    // The Box reports vendor and product ("QIDI" + "PETG Tough"); presets add an "@<printer> <nozzle>" suffix.
    CHECK(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PETG"));
    // The type is compared before normalize_filament_type, which turns "PETG-CF" into "PETG".
    CHECK(QidiPrinterAgent::preset_matches_slot("QIDI PETG-CF", "PETG-CF", "qidi petg-cf", "petg-cf"));
}

TEST_CASE("A Box slot's filament name does not match a different product or an empty name", "[QidiPrinterAgent]")
{
    // A shared prefix is not a match, so "QIDI PETG" must not pick "QIDI PETG Tough".
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG", "PETG"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("Generic PETG @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PETG"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough", "PETG", "", "PETG"));
}

TEST_CASE("A Box slot's filament name does not match a preset for a different material", "[QidiPrinterAgent]")
{
    // The slot's name and type disagree, so the preset with that name is for another material.
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough @Qidi X-Max 4 0.4 nozzle", "PETG", "QIDI PETG Tough", "PLA"));
    CHECK_FALSE(QidiPrinterAgent::preset_matches_slot("QIDI PETG Tough", "PETG", "QIDI PETG Tough", ""));
}

TEST_CASE("The external spool's filament is read from the controller's extra object", "[QidiPrinterAgent]")
{
    // As a Q2 on firmware that stores the external spool as slot16 reports it
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {"identity": "external",
        "filament_info": {"filament_id": "QFB54", "filament_str": "ABS Rapido", "filament_type": "ABS",
                          "color_rgb_str": ["#060606"], "vendor_str": "QIDI", "min_temp": 240, "max_temp": 280}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.name == "QIDI ABS Rapido");
    CHECK(spool.type == "ABS");
    CHECK(spool.colors == std::vector<std::string>{"#060606"});
}

TEST_CASE("An external spool without a vendor or product keeps its type but no name", "[QidiPrinterAgent]")
{
    const auto status = nlohmann::json::parse(R"({"multi_color_controller": {"extra": {
        "filament_info": {"filament_type": "PETG", "vendor_str": "", "filament_str": "PETG Tough", "color_rgb_str": []}}}})");

    QidiPrinterAgent::ExternalSpool spool;
    REQUIRE(QidiPrinterAgent::parse_external_spool(status, spool));
    CHECK(spool.name.empty());
    CHECK(spool.type == "PETG");
    CHECK(spool.colors.empty());
}

TEST_CASE("No external spool is read when the printer reports no material for it", "[QidiPrinterAgent]")
{
    const std::string status = GENERATE(as<std::string>{},
                                        R"({})",                                                          // older firmware
                                        R"({"multi_color_controller": {"extra": {}}})",                    // no filament info
                                        R"({"multi_color_controller": {"extra": {"filament_info": []}}})", // not an object
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": " "}}}})",
                                        R"({"multi_color_controller": {"extra": {"filament_info": {"filament_type": 3}}}})");
    CAPTURE(status);

    QidiPrinterAgent::ExternalSpool spool;
    CHECK_FALSE(QidiPrinterAgent::parse_external_spool(nlohmann::json::parse(status), spool));
}

namespace {

struct FilamentSpec
{
    const char* name;
    const char* filament_id;
    const char* filament_type;
};

// A standalone collection of visible, compatible system base filament presets
struct FilamentPresets : public PresetCollection
{
    explicit FilamentPresets(const std::vector<FilamentSpec>& specs)
        : PresetCollection(Preset::TYPE_FILAMENT, Preset::filament_options(), static_cast<const PrintRegionConfig&>(FullPrintConfig::defaults()))
    {
        for (const FilamentSpec& spec : specs) {
            DynamicPrintConfig config(default_preset().config);
            config.option<ConfigOptionStrings>("filament_type", true)->values = {spec.filament_type};
            load_preset(std::string(), spec.name, config, /*select=*/false);
        }
        // A second pass, as load_preset() keeps the presets sorted and moves earlier ones
        for (const FilamentSpec& spec : specs) {
            Preset* preset        = find_preset(spec.name);
            preset->filament_id   = spec.filament_id;
            preset->is_system     = true;
            preset->is_default    = false;
            preset->is_visible    = true;
            preset->is_compatible = true;
        }
    }
};

} // namespace

TEST_CASE("A spool's carbon-fiber type picks a carbon-fiber preset over one of its plain material", "[QidiPrinterAgent]")
{
    // normalize_filament_type turns "PETG-CF" into "PETG" and "PA-CF" into "PA"
    const auto [plain, carbon_fiber] = GENERATE(table<const char*, const char*>({{"PETG", "PETG-CF"}, {"PA", "PA-CF"}}));
    const FilamentPresets filaments({{"Plain", "PLAIN", plain}, {"Carbon fiber", "CARBON-FIBER", carbon_fiber}});
    CHECK(QidiPrinterAgent::find_filament_id(filaments, "", carbon_fiber, plain, "") == "CARBON-FIBER");
}

TEST_CASE("A spool type with no preset of its own picks a preset of its normalized type", "[QidiPrinterAgent]")
{
    const FilamentPresets filaments({{"Plain", "PLAIN", "PETG"}});
    CHECK(QidiPrinterAgent::find_filament_id(filaments, "", "PETG-HF", "PETG", "") == "PLAIN");
}
