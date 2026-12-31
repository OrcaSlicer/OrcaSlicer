#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/BBLPrinterTransport.hpp>
#include <slic3r/Utils/BBLPrinterUploadSession.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterUploadSession.hpp>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>

#include <nlohmann/json.hpp>

#include "bambu_reports.hpp"
#include "test_utils.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

namespace {

nlohmann::json base_print()
{
    return Slic3r::test::bambu_report("bambu-p1s-ams").at("print");
}

std::shared_ptr<BambuToOpcpAdapter> seeded_adapter(const std::string& dev_id, nlohmann::json print)
{
    auto adapter = std::make_shared<BambuToOpcpAdapter>();
    adapter->set_device_identity(dev_id, "C12");
    const auto result = adapter->ingest(dev_id, "lan", nlohmann::json{{"print", std::move(print)}}.dump());
    REQUIRE(result.status == 0);
    REQUIRE(result.accepted);
    return adapter;
}

std::shared_ptr<BBLPrinterTransport> seeded_transport(const std::string& dev_id, nlohmann::json print,
                                                      std::string access_code = "secret")
{
    auto adapter = seeded_adapter(dev_id, std::move(print));
    return std::make_shared<BBLPrinterTransport>(adapter,
                                                 [access_code = std::move(access_code)](const std::string&) { return access_code; });
}

PrinterTransportContext context_for(const std::string& dev_id, bool lan_mode, std::string lan_ip, bool ready = true)
{
    PrinterTransportContext context;
    context.dev_id   = dev_id;
    context.lan_mode = lan_mode;
    context.lan_ip   = std::move(lan_ip);
    context.ready    = ready;
    return context;
}

void write_file(const boost::filesystem::path& path, const std::string& data)
{
    std::ofstream out(path.string(), std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
}

class DummyUploadSession final : public IPrinterUploadSession
{
public:
    bool prepare(const PrinterTransportContext&, const std::string&, const std::string&) override { return false; }
    void upload(const PrinterUploadProgress&, PrinterUploadDone) override {}
    void cancel() override {}
};

} // namespace

TEST_CASE("A generic upload session does not support storage discovery", "[BBLPrinterTransport]")
{
    DummyUploadSession session;
    bool              called = false;
    const bool        dispatched = session.discover_storages(
        PrinterTransportContext{}, [&](PrinterUploadStorageList) { called = true; });
    CHECK_FALSE(dispatched);
    CHECK_FALSE(called);
}

TEST_CASE("Bambu media transport snapshot reads profile state and raw overrides", "[BBLPrinterTransport]")
{
    const nlohmann::json profile = {
        {"ipcam",
         {{"liveview", {{"local", "local"}, {"remote", "tutk"}}},
          {"file", {{"local", "local"}, {"remote", "agora"}, {"model_download", "enabled"}}}}},
        {"support_brtc", true},
        {"fun2", "1"},
    };
    const BblMediaTransport from_profile = bbl_media_transport_from_print_state(nullptr, &profile);
    CHECK(from_profile.liveview_local == BblLiveviewLocal::Local);
    CHECK(from_profile.liveview_remote == BblTransportRemote::Tutk);
    CHECK(from_profile.file_local == BblFileLocal::Local);
    CHECK(from_profile.file_remote == BblTransportRemote::Agora);
    CHECK(from_profile.model_download);
    CHECK(from_profile.upload);
    CHECK(from_profile.internal_storage);
    CHECK(from_profile.supports_file_browsing());

    const nlohmann::json raw = {
        {"ipcam",
         {{"liveview", {{"local", "rtsps"}, {"remote", "tutk_agaro"}}},
          {"file", {{"local", "none"}, {"remote", "tutk_agaro"}, {"model_download", "disabled"}}},
          {"rtsp_url", "rtsps://camera/stream"}}},
        {"support_brtc", false},
        {"fun2", "0"},
    };
    const BblMediaTransport from_raw = bbl_media_transport_from_print_state(&raw, &profile);
    CHECK(from_raw.liveview_local == BblLiveviewLocal::Rtsps);
    CHECK(from_raw.liveview_remote == BblTransportRemote::TutkAgora);
    CHECK(from_raw.file_local == BblFileLocal::None);
    CHECK(from_raw.file_remote == BblTransportRemote::TutkAgora);
    CHECK_FALSE(from_raw.model_download);
    CHECK_FALSE(from_raw.upload);
    CHECK_FALSE(from_raw.internal_storage);
    CHECK(from_raw.supports_file_browsing());

    const BblMediaTransport no_files = bbl_media_transport_from_print_state(nullptr, nullptr);
    CHECK(no_files.liveview_local == BblLiveviewLocal::None);
    CHECK(no_files.liveview_remote == BblTransportRemote::None);
    CHECK(no_files.file_local == BblFileLocal::None);
    CHECK(no_files.file_remote == BblTransportRemote::None);
    CHECK_FALSE(no_files.upload);
    CHECK_FALSE(no_files.internal_storage);
    CHECK_FALSE(no_files.supports_file_browsing());
}

TEST_CASE("Bambu media transport rtsp_url and Agora promotion override the profile snapshot", "[BBLPrinterTransport]")
{
    const nlohmann::json profile = {
        {"ipcam",
         {{"liveview", {{"local", "local"}, {"remote", "tutk"}}},
          {"file", {{"local", "local"}, {"remote", "tutk"}}}}},
    };
    const auto local_for = [&](const char* rtsp_url) {
        nlohmann::json raw = {{"ipcam", {{"rtsp_url", rtsp_url}}}};
        return bbl_media_transport_from_print_state(&raw, &profile);
    };
    CHECK(local_for("").liveview_local == BblLiveviewLocal::None);
    CHECK(local_for("disable").liveview_local == BblLiveviewLocal::Disable);
    CHECK(local_for("rtsps://camera/live").liveview_local == BblLiveviewLocal::Rtsps);
    CHECK(local_for("rtsp://camera/live").liveview_local == BblLiveviewLocal::Rtsp);

    nlohmann::json raw_agora = {{"fun", "2"}};
    const BblMediaTransport promoted = bbl_media_transport_from_print_state(&raw_agora, &profile);
    CHECK(promoted.liveview_remote == BblTransportRemote::TutkAgora);
    CHECK(promoted.file_remote == BblTransportRemote::TutkAgora);

    const nlohmann::json none_profile = {
        {"ipcam", {{"liveview", {{"local", "none"}, {"remote", "none"}}}, {"file", {{"local", "none"}, {"remote", "none"}}}}},
    };
    const BblMediaTransport promoted_from_none = bbl_media_transport_from_print_state(&raw_agora, &none_profile);
    CHECK(promoted_from_none.liveview_remote == BblTransportRemote::Agora);
    CHECK(promoted_from_none.file_remote == BblTransportRemote::Agora);

    nlohmann::json raw_upload = {{"fun", "80000000"}};
    const BblMediaTransport upload_bit = bbl_media_transport_from_print_state(&raw_upload, nullptr);
    CHECK(upload_bit.upload);
    nlohmann::json raw_no_upload = {{"fun", "2"}};
    const BblMediaTransport upload_bit_off = bbl_media_transport_from_print_state(&raw_no_upload, nullptr);
    CHECK_FALSE(upload_bit_off.upload);
}

TEST_CASE("Bambu transport builds local file, live-view and upload URLs", "[BBLPrinterTransport]")
{
    BBLPrinterTransport transport(nullptr, BBLPrinterTransport::AccessCodeFn{});
    BblTransportDeviceInfo device;
    device.dev_id     = "DEV";
    device.lan_ip     = "192.168.1.50";
    device.lan_passwd = "secret";
    device.net_ver    = "01.02.03.00";
    device.dev_ver    = "01.02.03";
    device.cli_id     = "cli";
    device.media.file_local = BblFileLocal::Local;

    const std::string file_url = transport.local_file_url(device);
    CHECK_THAT(file_url, StartsWith("bambu:///local/192.168.1.50.?port=6000&user=bblp&passwd=secret"));
    CHECK_THAT(file_url, ContainsSubstring("&device=DEV"));
    CHECK_THAT(file_url, ContainsSubstring("&net_ver=01.02.03.00&dev_ver=01.02.03&cli_id=cli&cli_ver="));

    const std::string upload_url = transport.local_upload_url(device);
    CHECK(upload_url == "bambu:///local/192.168.1.50?port=6000&user=bblp&passwd=secret");
    CHECK(upload_url.find("50.?port") == std::string::npos);

    device.lan_user = "custom";
    CHECK_THAT(transport.local_upload_url(device), ContainsSubstring("&user=custom"));

    device.lan_passwd.clear();
    CHECK(transport.local_upload_url(device).empty());
    device.lan_ip.clear();
    device.lan_passwd = "secret";
    CHECK(transport.local_upload_url(device).empty());

    device.lan_ip           = "192.168.1.50";
    device.media.file_local = BblFileLocal::None;
    CHECK(transport.local_file_url(device).empty());

    CHECK(BBLPrinterTransport::remote_protocol_json(BblTransportRemote::None).empty());
    CHECK(BBLPrinterTransport::remote_protocol_json(BblTransportRemote::Tutk) == "\"tutk\"");
    CHECK(BBLPrinterTransport::remote_protocol_json(BblTransportRemote::Agora) == "\"agora\"");
    CHECK(BBLPrinterTransport::remote_protocol_json(BblTransportRemote::TutkAgora) == "\"tutk\",\"agora\"");
    CHECK(static_cast<int>(BblTransportRemote::Tutk) == 1);
    CHECK(static_cast<int>(BblTransportRemote::Agora) == 2);
    CHECK(static_cast<int>(BblTransportRemote::TutkAgora) == 3);
}

TEST_CASE("Bambu transport reports file connection statuses", "[BBLPrinterTransport]")
{
    BBLPrinterTransport transport(nullptr, BBLPrinterTransport::AccessCodeFn{});
    BblTransportDeviceInfo device;
    device.media.file_local = BblFileLocal::None;
    const std::string unsupported = transport.file_connection_status(device);
    CHECK_FALSE(unsupported.empty());

    device.media.file_local = BblFileLocal::Local;
    device.lan_ip           = "192.168.1.50";
    device.lan_mode         = true;
    CHECK(transport.file_connection_status(device).empty());

    device.device_busy = true;
    const std::string busy = transport.file_connection_status(device);
    CHECK_FALSE(busy.empty());
    CHECK(busy != transport.file_connection_status(BblTransportDeviceInfo{}));

    device.device_busy = false;
    device.lan_ip.clear();
    device.lan_mode = false;
    const std::string missing_ip = transport.file_connection_status(device);
    CHECK_FALSE(missing_ip.empty());
    CHECK(missing_ip != unsupported);

    device.media.file_local  = BblFileLocal::None;
    device.media.file_remote = BblTransportRemote::Tutk;
    device.lan_mode          = true;
    const std::string lan_only = transport.file_connection_status(device);
    CHECK_FALSE(lan_only.empty());
    CHECK(lan_only != unsupported);
}

TEST_CASE("Bambu endpoint plans resolve local live-view, virtual camera, and file endpoints", "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["ipcam"] = {{"liveview", {{"local", "local"}, {"remote", "tutk"}}},
                      {"file", {{"local", "local"}, {"remote", "tutk"}, {"model_download", "enabled"}}}};
    auto transport = seeded_transport("dev", print);
    PrinterTransportContext context = context_for("dev", true, "192.168.1.9");

    PrinterEndpointPlan live = transport->plan_endpoint(context, PrinterEndpointUse::LiveView);
    CHECK(live.state == PrinterEndpointState::Local);
    REQUIRE(live.resolve);
    PrinterEndpointResult live_result;
    live.resolve([&](PrinterEndpointResult result) { live_result = std::move(result); });
    CHECK(live_result.state == PrinterEndpointState::Local);
    CHECK(live_result.error == 0);
    CHECK(live_result.message.empty());
    CHECK_THAT(live_result.url, StartsWith("bambu:///local/192.168.1.9.?port=6000&user=bblp&passwd=secret"));
    CHECK_THAT(live_result.url, ContainsSubstring("&device=dev"));

    PrinterEndpointPlan virtual_camera = transport->plan_endpoint(context, PrinterEndpointUse::VirtualCamera);
    CHECK(virtual_camera.state == PrinterEndpointState::Local);
    REQUIRE(virtual_camera.resolve);
    PrinterEndpointResult virtual_result;
    virtual_camera.resolve([&](PrinterEndpointResult result) { virtual_result = std::move(result); });
    CHECK(virtual_result.state == PrinterEndpointState::Local);
    CHECK_THAT(virtual_result.url, StartsWith("bambu:///local/192.168.1.9.?port=6000&user=bblp&passwd=secret"));
    CHECK_THAT(virtual_result.url, ContainsSubstring("&device=dev"));

    PrinterEndpointPlan files = transport->plan_endpoint(context, PrinterEndpointUse::FileBrowser);
    CHECK(files.state == PrinterEndpointState::Local);
    REQUIRE(files.resolve);
    PrinterEndpointResult file_result;
    files.resolve([&](PrinterEndpointResult result) { file_result = std::move(result); });
    CHECK(file_result.state == PrinterEndpointState::Local);
    CHECK_THAT(file_result.url, StartsWith("bambu:///local/192.168.1.9.?port=6000&user=bblp&passwd=secret"));
    CHECK_THAT(file_result.url, ContainsSubstring("&device=dev"));

    PrinterTransportContext remote_context = context_for("dev", false, "192.168.1.9");
    PrinterEndpointPlan remote = transport->plan_endpoint(remote_context, PrinterEndpointUse::LiveView);
    CHECK(remote.state == PrinterEndpointState::Remote);
    CHECK(static_cast<bool>(remote.resolve));
}

TEST_CASE("Bambu endpoint plans report disabled, unsupported and address-required states", "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["ipcam"] = {{"liveview", {{"local", "local"}, {"remote", "none"}}},
                      {"file", {{"local", "local"}, {"remote", "none"}}}};
    auto transport = seeded_transport("dev", print);

    const PrinterEndpointPlan disabled_live =
        transport->plan_endpoint(context_for("dev", true, "192.168.1.9", false), PrinterEndpointUse::LiveView);
    CHECK(disabled_live.state == PrinterEndpointState::Disabled);
    REQUIRE(disabled_live.resolve);
    PrinterEndpointResult disabled_result;
    disabled_live.resolve([&](PrinterEndpointResult result) { disabled_result = std::move(result); });
    CHECK(disabled_result.state == PrinterEndpointState::Disabled);
    CHECK_FALSE(disabled_result.message.empty());

    const PrinterEndpointPlan address_live =
        transport->plan_endpoint(context_for("dev", false, ""), PrinterEndpointUse::LiveView);
    CHECK(address_live.state == PrinterEndpointState::AddressRequired);

    const PrinterEndpointPlan address_file =
        transport->plan_endpoint(context_for("dev", false, ""), PrinterEndpointUse::FileBrowser);
    CHECK(address_file.state == PrinterEndpointState::AddressRequired);

    const PrinterEndpointPlan local_file =
        transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::FileBrowser);
    CHECK(local_file.state == PrinterEndpointState::Local);

    nlohmann::json remote_only = base_print();
    remote_only["ipcam"] = {{"file", {{"local", "none"}, {"remote", "tutk"}}},
                            {"liveview", {{"local", "none"}, {"remote", "tutk"}}}};
    auto remote_transport = seeded_transport("dev", remote_only);
    const PrinterEndpointPlan lan_only =
        remote_transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::FileBrowser);
    CHECK(lan_only.state == PrinterEndpointState::LanOnlyUnavailable);

    const PrinterEndpointPlan remote_file =
        remote_transport->plan_endpoint(context_for("dev", false, ""), PrinterEndpointUse::FileBrowser);
    CHECK(remote_file.state == PrinterEndpointState::Remote);

    nlohmann::json local_disabled = base_print();
    local_disabled["ipcam"] = {{"liveview", {{"local", "disabled"}, {"remote", "none"}}},
                               {"file", {{"local", "none"}, {"remote", "none"}}}};
    auto disabled_transport = seeded_transport("dev", local_disabled);
    const PrinterEndpointPlan disabled_state =
        disabled_transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::LiveView);
    CHECK(disabled_state.state == PrinterEndpointState::Disabled);
    const PrinterEndpointPlan unsupported_file =
        disabled_transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::FileBrowser);
    CHECK(unsupported_file.state == PrinterEndpointState::Unsupported);

    nlohmann::json no_camera = base_print();
    no_camera["ipcam"] = {{"ipcam_dev", "0"}, {"liveview", {{"local", "local"}, {"remote", "none"}}}};
    auto no_camera_transport = seeded_transport("dev", no_camera);
    const PrinterEndpointPlan no_camera_live =
        no_camera_transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::LiveView);
    CHECK(no_camera_live.state == PrinterEndpointState::Unsupported);

    nlohmann::json none_media = base_print();
    none_media["ipcam"] = {{"liveview", {{"local", "none"}, {"remote", "none"}}},
                           {"file", {{"local", "none"}, {"remote", "none"}}}};
    auto none_transport = seeded_transport("dev", none_media);
    const PrinterEndpointPlan unsupported_live =
        none_transport->plan_endpoint(context_for("dev", true, "192.168.1.9"), PrinterEndpointUse::LiveView);
    CHECK(unsupported_live.state == PrinterEndpointState::Unsupported);
}

TEST_CASE("Bambu transport reports remote resolution failures without a cloud agent", "[BBLPrinterTransport]")
{
    BBLPrinterTransport transport(nullptr, BBLPrinterTransport::AccessCodeFn{});
    BblRemoteResolution result;
    bool called = false;
    transport.resolve_remote_endpoint(BblTransportDeviceInfo{}, BblTransportRemote::Tutk, [&](BblRemoteResolution resolution) {
        called = true;
        result = std::move(resolution);
    });
    CHECK(called);
    CHECK_FALSE(result.ok);
    CHECK(result.url.empty());
    CHECK_FALSE(result.message.empty());
    CHECK(result.error != 0);
}

TEST_CASE("Bambu upload sessions gate preparation on device state and the source file", "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["support_brtc"] = true;
    auto adapter   = seeded_adapter("dev", print);
    auto transport = std::make_shared<BBLPrinterTransport>(
        adapter, [](const std::string&) { return std::string("secret"); });
    auto life = std::make_shared<int>(0);
    ScopedTemporaryFile source(".gcode");
    write_file(source.path(), "G28\n");

    PrinterTransportContext context = context_for("dev", true, "192.168.1.9");
    auto session = create_bbl_printer_upload_session(transport, life);
    REQUIRE(session != nullptr);
    CHECK(session->prepare(context, source.string(), "model.gcode"));
    session->cancel();

    auto remote_session = create_bbl_printer_upload_session(transport, life);
    REQUIRE(remote_session != nullptr);
    CHECK(remote_session->prepare(context_for("dev", false, ""), source.string(), "model.gcode"));
    remote_session->cancel();

    PrinterTransportContext storage_context = context;
    storage_context.upload_storage = "sdcard";
    auto storage_session = create_bbl_printer_upload_session(transport, life);
    REQUIRE(storage_session != nullptr);
    CHECK(storage_session->prepare(storage_context, source.string(), "model.gcode"));
    storage_session->cancel();

    PrinterTransportContext missing_device = context;
    missing_device.dev_id.clear();
    CHECK_FALSE(session->prepare(missing_device, source.string(), "model.gcode"));
    CHECK_FALSE(session->prepare(context, source.string(), ""));
    CHECK_FALSE(session->prepare(context, source.string() + ".missing", "model.gcode"));

    auto expired = create_bbl_printer_upload_session(transport, std::weak_ptr<int>{});
    REQUIRE(expired != nullptr);
    CHECK_FALSE(expired->prepare(context, source.string(), "model.gcode"));

    auto no_access = std::make_shared<BBLPrinterTransport>(
        adapter, [](const std::string&) { return std::string(); });
    auto no_access_session = create_bbl_printer_upload_session(no_access, life);
    REQUIRE(no_access_session != nullptr);
    CHECK_FALSE(no_access_session->prepare(context, source.string(), "model.gcode"));

    nlohmann::json no_upload = base_print();
    no_upload["support_brtc"] = false;
    no_upload["fun"]          = "0";
    auto unsupported_transport = seeded_transport("dev", no_upload);
    auto unsupported_session   = create_bbl_printer_upload_session(unsupported_transport, life);
    REQUIRE(unsupported_session != nullptr);
    CHECK_FALSE(unsupported_session->prepare(context, source.string(), "model.gcode"));
}

TEST_CASE("Bambu storage discovery rejects unusable requests without calling back", "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["support_brtc"] = true;
    auto adapter   = seeded_adapter("dev", print);
    auto transport = std::make_shared<BBLPrinterTransport>(
        adapter, [](const std::string&) { return std::string("secret"); });
    auto life = std::make_shared<int>(0);
    auto session = create_bbl_printer_upload_session(transport, life);
    REQUIRE(session != nullptr);

    bool called = false;
    auto done   = [&](PrinterUploadStorageList) { called = true; };
    PrinterTransportContext context = context_for("dev", true, "192.168.1.9");
    CHECK_FALSE(session->discover_storages(PrinterTransportContext{}, done));
    CHECK_FALSE(session->discover_storages(context, {}));
    CHECK_FALSE(called);

    auto expired = create_bbl_printer_upload_session(transport, std::weak_ptr<int>{});
    REQUIRE(expired != nullptr);
    CHECK_FALSE(expired->discover_storages(context, done));
    CHECK_FALSE(called);

    auto no_access = std::make_shared<BBLPrinterTransport>(
        adapter, [](const std::string&) { return std::string(); });
    auto no_access_session = create_bbl_printer_upload_session(no_access, life);
    REQUIRE(no_access_session != nullptr);
    CHECK_FALSE(no_access_session->discover_storages(context, done));
    CHECK_FALSE(called);

    nlohmann::json no_upload = base_print();
    no_upload["support_brtc"] = false;
    no_upload["fun"]          = "0";
    auto unsupported_transport = seeded_transport("dev", no_upload);
    auto unsupported_session   = create_bbl_printer_upload_session(unsupported_transport, life);
    REQUIRE(unsupported_session != nullptr);
    CHECK_FALSE(unsupported_session->discover_storages(context_for("dev", false, ""), done));
    CHECK_FALSE(called);
}

TEST_CASE("A Bambu agent returns an upload session only when upload is supported", "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["support_brtc"] = true;
    BBLPrinterAgent agent;
    agent.set_device_identity("dev", "C12");
    REQUIRE(agent.ingest_opcp("dev", "lan", nlohmann::json{{"print", print}}.dump()).accepted);

    PrinterTransportContext context = context_for("dev", false, "");
    CHECK(agent.create_upload_session(context) != nullptr);
    PrinterTransportContext missing_device = context;
    missing_device.dev_id.clear();
    CHECK(agent.create_upload_session(missing_device) == nullptr);
    CHECK(agent.create_upload_session(context_for("dev", true, "192.168.1.9")) == nullptr);

    BBLPrinterAgent without_upload;
    nlohmann::json no_upload = base_print();
    no_upload["support_brtc"] = false;
    no_upload["fun"]          = "0";
    without_upload.set_device_identity("dev", "C12");
    REQUIRE(without_upload.ingest_opcp("dev", "lan", nlohmann::json{{"print", no_upload}}.dump()).accepted);
    CHECK(without_upload.create_upload_session(context) == nullptr);

    const PrinterEndpointPlan plan = without_upload.plan_endpoint(context, PrinterEndpointUse::LiveView);
    CHECK(plan.state == PrinterEndpointState::Unsupported);
}

TEST_CASE("Bambu agent file operations accept storage and identifier forms and report a missing tunnel", "[BBLPrinterTransport]")
{
    BBLPrinterAgent agent;
    const std::string empty;

    int list_calls = 0;
    int list_result = 0;
    std::size_t list_file_count = 99;
    bool list_truncated = true;
    const int list_sent = agent.list_printer_files(
        "dev", PrinterFileRoot::GCodes, "sdcard", empty, 2,
        [&](int result, std::vector<PrinterFileEntry> files, bool truncated) {
            ++list_calls;
            list_result     = result;
            list_file_count = files.size();
            list_truncated  = truncated;
        });
    CHECK(list_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(list_calls == 1);
    CHECK(list_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(list_file_count == 0);
    CHECK_FALSE(list_truncated);
    const PrinterFileConnectionInfo after_list = agent.printer_file_connection_info("dev");
    CHECK(after_list.waiting_enable);
    CHECK_FALSE(after_list.status.empty());

    int metadata_calls = 0;
    int metadata_result = 0;
    PrinterFileMetadata metadata;
    const int metadata_sent = agent.get_printer_file_metadata("dev", "Vase.gcode.3mf", [&](int result, PrinterFileMetadata value) {
        ++metadata_calls;
        metadata_result = result;
        metadata        = std::move(value);
    });
    CHECK(metadata_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(metadata_calls == 1);
    CHECK(metadata_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(metadata.title.empty());
    CHECK(metadata.thumbnail.empty());
    CHECK(metadata.plate_thumbnails.empty());

    const PrinterFileIdentifier legacy{"clip.mp4", PrinterFileIdentifierKind::Name};
    int thumbnail_calls = 0;
    int thumbnail_result = 0;
    std::string image = "kept";
    const int thumbnail_sent = agent.get_printer_file_thumbnail(
        "dev", PrinterFileRoot::Timelapse, legacy, "Metadata/plate_1.png",
        [&](int result, std::string bytes) {
            ++thumbnail_calls;
            thumbnail_result = result;
            image            = std::move(bytes);
        });
    CHECK(thumbnail_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(thumbnail_calls == 1);
    CHECK(thumbnail_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(image.empty());

    const int read_sent = agent.read_printer_file(
        "dev", PrinterFileRoot::Timelapse, legacy, 3,
        [](std::uint64_t, std::string) { return true; }, [](int) {});
    CHECK(read_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);

    int delete_calls = 0;
    int delete_result = 0;
    const int delete_sent = agent.delete_printer_file("dev", PrinterFileRoot::Timelapse, legacy, [&](int result) {
        ++delete_calls;
        delete_result = result;
    });
    CHECK(delete_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(delete_calls == 1);
    CHECK(delete_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);

    std::vector<PrinterFileIdentifier> identities{legacy, PrinterFileIdentifier{"folder/clip.mp4", PrinterFileIdentifierKind::Path}};
    int batch_calls = 0;
    PrinterFileDeleteOutcome outcome;
    outcome.result = 0;
    const int batch_sent = agent.delete_printer_files(
        "dev", PrinterFileRoot::Timelapse, identities, [&](const PrinterFileDeleteOutcome& value) {
            ++batch_calls;
            outcome = value;
        });
    CHECK(batch_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(batch_calls == 1);
    CHECK_FALSE(outcome.answered);
    CHECK(outcome.result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(outcome.failed == std::vector<std::string>{"clip.mp4", "folder/clip.mp4"});

    int archive_calls = 0;
    int archive_result = 0;
    std::string archive = "kept";
    const int archive_sent = agent.fetch_printer_model_archive(
        "dev", "Vase.gcode.3mf", {"Metadata/plate_1.png"},
        [&](int result, std::string bytes) {
            ++archive_calls;
            archive_result = result;
            archive       = std::move(bytes);
        });
    CHECK(archive_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(archive_calls == 1);
    CHECK(archive_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(archive.empty());

    archive_calls = 0;
    CHECK(agent.fetch_printer_model_archive("", "Vase.gcode.3mf", {}, [&](int result, std::string bytes) {
        ++archive_calls;
        archive_result = result;
        archive       = std::move(bytes);
    }) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(archive_calls == 1);
    CHECK(archive_result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(archive.empty());

    int project_calls = 0;
    int project_result = 0;
    std::string project = "kept";
    const int project_sent = agent.read_project_file("dev", "Metadata/slice_info.config", [&](int result, std::string bytes) {
        ++project_calls;
        project_result = result;
        project        = std::move(bytes);
    });
    CHECK(project_sent == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(project_calls == 1);
    CHECK(project_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    CHECK(project.empty());
}

TEST_CASE("A Bambu agent reports native file capabilities and model archive actions", "[BBLPrinterTransport]")
{
    BBLPrinterAgent agent;
    const PrinterFileCapabilities caps = agent.file_capabilities("dev");
    CHECK(caps.list);
    CHECK(caps.thumbnail);
    CHECK(caps.read);
    CHECK(caps.remove);
    CHECK(caps.metadata);
    CHECK(caps.read_project);
    CHECK(caps.directories);
    CHECK_FALSE(caps.move);
    CHECK_FALSE(caps.mkdir);
    CHECK_FALSE(caps.rmdir);
    CHECK(agent.supports_files_batch("dev"));

    const PrinterStorageActions actions = agent.storage_actions("dev");
    CHECK(actions.stored_print == StoredPrintMode::ModelArchive);
    CHECK(actions.effective_stored_print() == StoredPrintMode::ModelArchive);
    CHECK(actions.timelapse_space);
    CHECK_FALSE(actions.start_stored_file);
    CHECK_FALSE(actions.print_history);
    CHECK_FALSE(actions.model_download);

    PrinterFileChange change;
    int calls = 0;
    CHECK(agent.move_printer_file("dev", "a.gcode", "b.gcode", [&](PrinterFileChange value) {
        change = std::move(value);
        ++calls;
    }) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(calls == 1);
    CHECK_FALSE(change.answered);
    CHECK(change.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    calls = 0;
    CHECK(agent.make_printer_directory("dev", "folder", [&](PrinterFileChange value) {
        change = std::move(value);
        ++calls;
    }) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(calls == 1);
    CHECK(change.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    calls = 0;
    CHECK(agent.remove_printer_directory("dev", "folder", [&](PrinterFileChange value) {
        change = std::move(value);
        ++calls;
    }) == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);
    CHECK(calls == 1);
    CHECK(change.result == ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED);

    nlohmann::json print = base_print();
    print["ipcam"] = {{"file", {{"model_download", "enabled"}}}};
    agent.set_device_identity("dev", "C12");
    REQUIRE(agent.ingest_opcp("dev", "lan", nlohmann::json{{"print", print}}.dump()).accepted);
    CHECK(agent.storage_actions("dev").model_download);
}

TEST_CASE("A Bambu agent reports a disabled file connection while the printer is not ready", "[BBLPrinterTransport]")
{
    BBLPrinterAgent agent;
    CHECK_FALSE(agent.printer_file_connection_info("dev").waiting_enable);
    bool called = false;
    bool failed = false;
    PrinterFileConnectionInfo info;
    agent.prepare_printer_file_connection(
        "dev", false,
        [&](PrinterFileConnectionInfo value) {
            called = true;
            info = value;
        },
        [&](const std::string&) { failed = true; });
    CHECK(called);
    CHECK_FALSE(failed);
    CHECK(info.waiting_enable);
    CHECK_FALSE(info.waiting_support);
    CHECK_FALSE(info.status.empty());
    CHECK(agent.printer_file_connection_info("dev").waiting_enable);
    CHECK_FALSE(agent.uses_status_tunnel());
    CHECK_FALSE(agent.probe_internal_upload(PrinterTransportContext{}));

    agent.reset_printer_file_connection("dev");
    CHECK_FALSE(agent.printer_file_connection_info("dev").waiting_enable);

    called = false;
    info   = {};
    agent.prepare_printer_file_connection(
        "dev", true,
        [&](PrinterFileConnectionInfo value) {
            called = true;
            info = value;
        },
        [&](const std::string&) { failed = true; });
    CHECK(called);
    CHECK_FALSE(failed);
    CHECK_FALSE(info.waiting_enable);
    CHECK(info.waiting_support);
    CHECK_FALSE(info.status.empty());
    agent.reset_printer_file_connection("dev");

    called = false;
    agent.prepare_printer_file_connection(
        "", false,
        [&](PrinterFileConnectionInfo value) {
            called = true;
            info = value;
        },
        {});
    CHECK(called);
    CHECK_FALSE(info.waiting_enable);
}
