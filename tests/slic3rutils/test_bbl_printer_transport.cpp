#include <boost/filesystem/path.hpp>
#include <catch2/catch_all.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <ios>
#include <slic3r/Utils/BBLNetworkPlugin.hpp>
#include <slic3r/Utils/BBLPrinterAgent.hpp>
#include <slic3r/Utils/BBLPrinterFileSession.hpp>
#include <slic3r/Utils/BBLPrinterTransport.hpp>
#include <slic3r/Utils/BBLPrinterUploadSession.hpp>
#include <slic3r/Utils/IPrinterAgent.hpp>
#include <slic3r/Utils/IPrinterFileOperations.hpp>
#include <slic3r/Utils/IPrinterUploadSession.hpp>
#include <slic3r/Utils/NetworkAgent.hpp>
#include <slic3r/Utils/PrinterAgentErrors.hpp>
#include <slic3r/Utils/PrinterTransport.hpp>

#include <libslic3r/AppConfig.hpp>
#include <libslic3r/Utils.hpp>
#include <libslic3r/Zipper.hpp>
#include <nlohmann/json.hpp>

#include "bambu_reports.hpp"
#include "catch2/catch_test_macros.hpp"
#include "test_utils.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <slic3r/Utils/bambu_networking.hpp>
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

std::string read_file(const boost::filesystem::path& path)
{
    std::ifstream in(path.string(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A minimal .gcode.3mf archive with plate 1 and plate 3 sliced and plate 2 unsliced.
std::string mixed_plate_model_archive()
{
    ScopedTemporaryFile file(".3mf");
    {
        Zipper archive(file.string());
        archive.add_entry("[Content_Types].xml");
        archive << R"xml(<?xml version="1.0"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/></Types>)xml";
        archive.add_entry("_rels/.rels");
        archive << R"xml(<?xml version="1.0"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Target="/3D/3dmodel.model" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/></Relationships>)xml";
        archive.add_entry("3D/3dmodel.model");
        archive << R"xml(<?xml version="1.0" encoding="UTF-8"?>
<model unit="millimeter" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02">
<resources>
<object id="1" type="model"><mesh><vertices>
<vertex x="0" y="0" z="0"/><vertex x="1" y="0" z="0"/>
<vertex x="0" y="1" z="0"/><vertex x="0" y="0" z="1"/>
</vertices><triangles><triangle v1="0" v2="2" v3="1"/><triangle v1="0" v2="1" v3="3"/>
<triangle v1="0" v2="3" v3="2"/><triangle v1="1" v2="2" v3="3"/></triangles></mesh></object>
</resources><build><item objectid="1"/></build></model>)xml";
        archive.add_entry("Metadata/model_settings.config");
        archive << R"xml(<?xml version="1.0" encoding="UTF-8"?>
<config>
  <plate>
    <metadata key="plater_id" value="1"/>
    <metadata key="gcode_file" value="Metadata/plate_1.gcode"/>
  </plate>
  <plate>
    <metadata key="plater_id" value="2"/>
  </plate>
  <plate>
    <metadata key="plater_id" value="3"/>
    <metadata key="gcode_file" value="Metadata/plate_3.gcode"/>
  </plate>
</config>)xml";
        archive.add_entry("Metadata/slice_info.config");
        archive << R"xml(<?xml version="1.0" encoding="UTF-8"?>
<config>
  <plate>
    <metadata key="index" value="1"/>
    <metadata key="prediction" value="120"/>
    <metadata key="weight" value="1.25"/>
  </plate>
  <plate>
    <metadata key="index" value="3"/>
    <metadata key="prediction" value="240"/>
    <metadata key="weight" value="2.5"/>
  </plate>
</config>)xml";
        archive.finalize();
    }
    return read_file(file.path());
}

class DummyUploadSession final : public IPrinterUploadSession
{
public:
    bool prepare(const PrinterTransportContext&, const std::string&, const std::string&) override { return false; }
    void upload(const PrinterUploadProgress&, PrinterUploadDone) override {}
    void cancel() override {}
};

PrinterModelArchiveRequest model_archive_request(std::uint64_t size = 0)
{
    PrinterModelArchiveRequest request;
    request.dev_id = "dev";
    request.root   = PrinterFileRoot::GCodes;
    request.file   = PrinterFileIdentifier{"Vase.gcode.3mf", PrinterFileIdentifierKind::Path};
    request.size   = size;
    return request;
}

struct ModelArchiveCompletion
{
    int         calls  = 0;
    int         result = 0;
    std::string archive;

    PrinterFileModelArchiveFn callback()
    {
        return [this](int value_result, std::string value_archive) {
            ++calls;
            result  = value_result;
            archive = std::move(value_archive);
        };
    }
};

struct ModelArchiveProvider
{
    int                      metadata_calls = 0;
    int                      archive_calls  = 0;
    int                      read_calls     = 0;
    std::string              metadata_path;
    std::string              archive_path;
    PrinterFileRoot          read_root = PrinterFileRoot::GCodes;
    PrinterFileIdentifier    read_file;
    std::uint64_t            read_size = 0;
    std::vector<std::string> received_thumbnails;
    std::vector<std::uint64_t> chunk_offsets;

    int                 metadata_return = 0;
    bool                metadata_invoke = true;
    int                 metadata_result = 0;
    PrinterFileMetadata metadata{};

    int         archive_return = 0;
    bool        archive_invoke = true;
    int         archive_result = 0;
    std::string archive_bytes;

    int                                                   read_return = 0;
    bool                                                  read_invoke = true;
    int                                                   read_result = 0;
    std::vector<std::string>                              read_chunks;
    std::function<int(PrinterFileChunkFn, PrinterFileReadFn)> read_custom;

    std::function<void()> pending_metadata;
    std::function<void()> pending_archive;
    std::function<void()> pending_read;

    BBLModelArchivePrimitives primitives()
    {
        BBLModelArchivePrimitives p;
        p.metadata = [this](const std::string& path, PrinterFileMetadataFn callback) {
            ++metadata_calls;
            metadata_path = path;
            auto invoke   = [this, callback = std::move(callback)]() mutable {
                if (callback)
                    callback(metadata_result, metadata);
            };
            if (metadata_invoke)
                invoke();
            else
                pending_metadata = std::move(invoke);
            return metadata_return;
        };
        p.archive = [this](const std::string& path, const std::vector<std::string>& plate_thumbnails,
                           PrinterFileModelArchiveFn callback) {
            ++archive_calls;
            archive_path        = path;
            received_thumbnails = plate_thumbnails;
            auto invoke         = [this, callback = std::move(callback)]() mutable {
                if (callback)
                    callback(archive_result, archive_bytes);
            };
            if (archive_invoke)
                invoke();
            else
                pending_archive = std::move(invoke);
            return archive_return;
        };
        p.read = [this](PrinterFileRoot root, const PrinterFileIdentifier& file, std::uint64_t size,
                        PrinterFileChunkFn chunk, PrinterFileReadFn read_done) {
            ++read_calls;
            read_root = root;
            read_file = file;
            read_size = size;
            if (read_custom)
                return read_custom(std::move(chunk), std::move(read_done));
            bool          accepted = true;
            std::uint64_t offset   = 0;
            for (const std::string& part : read_chunks) {
                chunk_offsets.push_back(offset);
                if (chunk)
                    accepted = chunk(offset, part);
                if (!accepted)
                    break;
                offset += static_cast<std::uint64_t>(part.size());
            }
            auto invoke = [this, read_done = std::move(read_done), accepted]() mutable {
                if (read_done)
                    read_done(accepted ? read_result : BAMBU_NETWORK_ERR_CANCELED);
            };
            if (read_invoke)
                invoke();
            else
                pending_read = std::move(invoke);
            return read_return;
        };
        return p;
    }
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

TEST_CASE("Bambu upload storage discovery reports a LAN failure as a send-job fallback and a remote failure as stop",
          "[BBLPrinterTransport]")
{
    nlohmann::json print = base_print();
    print["support_brtc"] = true;
    auto transport = seeded_transport("dev", print);
    auto life      = std::make_shared<int>(0);

    SECTION("LAN discovery failure")
    {
        auto session = create_bbl_printer_upload_session(transport, life);
        REQUIRE(session != nullptr);
        bool                      called = false;
        PrinterUploadStorageList  result;
        const bool                dispatched = session->discover_storages(
            context_for("dev", true, "192.168.1.9"),
            [&](PrinterUploadStorageList value) {
                called = true;
                result = std::move(value);
            });
        CHECK(dispatched);
        CHECK(called);
        CHECK(result.error != 0);
        CHECK(result.failure_action == PrinterUploadFailureAction::UseSendJob);
        session->cancel();
    }
    SECTION("remote discovery failure")
    {
        auto session = create_bbl_printer_upload_session(transport, life);
        REQUIRE(session != nullptr);
        bool                     called = false;
        PrinterUploadStorageList result;
        const bool               dispatched = session->discover_storages(
            context_for("dev", false, ""),
            [&](PrinterUploadStorageList value) {
                called = true;
                result = std::move(value);
            });
        CHECK(dispatched);
        CHECK(called);
        CHECK(result.error != 0);
        CHECK(result.failure_action == PrinterUploadFailureAction::Stop);
        session->cancel();
    }
}

TEST_CASE("Bambu upload storage lists classify aliases and preserve wire order", "[BBLPrinterTransport]")
{
    std::vector<PrinterUploadStorage> storages;
    REQUIRE(parse_bbl_upload_storage_list(
        R"({"storages":["EMMC","internal","SDCARD","emmc","internal","External","custom","external"]})", storages));
    REQUIRE(storages.size() == 7u);
    CHECK(storages[0].id == "EMMC");
    CHECK(storages[0].kind == PrinterUploadStorageKind::Internal);
    CHECK(storages[1].id == "internal");
    CHECK(storages[1].kind == PrinterUploadStorageKind::Internal);
    CHECK(storages[2].id == "SDCARD");
    CHECK(storages[2].kind == PrinterUploadStorageKind::Removable);
    CHECK(storages[3].id == "emmc");
    CHECK(storages[3].kind == PrinterUploadStorageKind::Internal);
    CHECK(storages[4].id == "External");
    CHECK(storages[4].kind == PrinterUploadStorageKind::Removable);
    CHECK(storages[5].id == "custom");
    CHECK(storages[5].kind == PrinterUploadStorageKind::Primary);
    CHECK(storages[6].id == "external");
    CHECK(storages[6].kind == PrinterUploadStorageKind::Removable);

    REQUIRE(parse_bbl_upload_storage_list(R"(["sd","removable","Internal_Storage","unknown"])", storages));
    REQUIRE(storages.size() == 4u);
    CHECK(storages[0].id == "sd");
    CHECK(storages[0].kind == PrinterUploadStorageKind::Removable);
    CHECK(storages[1].id == "removable");
    CHECK(storages[1].kind == PrinterUploadStorageKind::Removable);
    CHECK(storages[2].id == "Internal_Storage");
    CHECK(storages[2].kind == PrinterUploadStorageKind::Internal);
    CHECK(storages[3].id == "unknown");
    CHECK(storages[3].kind == PrinterUploadStorageKind::Primary);

    CHECK_FALSE(parse_bbl_upload_storage_list("not json", storages));
    CHECK_FALSE(parse_bbl_upload_storage_list(R"({"storage":[1]})", storages));
}

TEST_CASE("Bambu upload storage resolves its default and rejects absent explicit ids", "[BBLPrinterTransport]")
{
    const std::vector<PrinterUploadStorage> none;
    std::string                             resolved;
    REQUIRE(resolve_bbl_upload_storage("", none, resolved));
    CHECK(resolved == "emmc");
    REQUIRE(resolve_bbl_upload_storage("sdcard", none, resolved));
    CHECK(resolved == "sdcard");

    const std::vector<PrinterUploadStorage> discovered{{"sdcard", PrinterUploadStorageKind::Removable},
                                                       {"emmc", PrinterUploadStorageKind::Internal}};
    REQUIRE(resolve_bbl_upload_storage("", discovered, resolved));
    CHECK(resolved == "sdcard");
    REQUIRE(resolve_bbl_upload_storage("emmc", discovered, resolved));
    CHECK(resolved == "emmc");
    CHECK_FALSE(resolve_bbl_upload_storage("missing", discovered, resolved));
}

TEST_CASE("Bambu internal-storage print preference follows only the literal configuration values", "[BBLPrinterTransport]")
{
    BBLPrinterAgent agent;
    CHECK_FALSE(agent.allows_internal_storage_print("dev", nullptr));

    AppConfig config;
    CHECK_FALSE(agent.allows_internal_storage_print("dev", &config));
    config.set("disable_emmc_print", std::string{});
    CHECK_FALSE(agent.allows_internal_storage_print("dev", &config));

    const std::vector<std::pair<std::string, bool>> cases{
        {"1", false},      {"true", false}, {"TRUE", false}, {"FALSE", false}, {"False", false},
        {" 0", false},     {"0 ", false},   {"off", false},  {"0", true},      {"false", true},
    };
    for (const auto& [value, expected] : cases) {
        CAPTURE(value);
        config.set("disable_emmc_print", value);
        CHECK(agent.allows_internal_storage_print("dev", &config) == expected);
    }

    const BBLPrinterAgent& const_agent = agent;
    PrintParams            enabled_params{};
    CHECK_FALSE(enabled_params.try_emmc_print);
    const_agent.apply_internal_storage_print(enabled_params, true);
    CHECK(enabled_params.try_emmc_print);
    CHECK(BBLNetworkPlugin::as_0203(enabled_params).try_emmc_print);

    PrintParams disabled_params{};
    disabled_params.try_emmc_print = true;
    const_agent.apply_internal_storage_print(disabled_params, false);
    CHECK_FALSE(disabled_params.try_emmc_print);
    CHECK_FALSE(BBLNetworkPlugin::as_0203(disabled_params).try_emmc_print);
}

TEST_CASE("Printer storage action defaults allow model downloads while Bambu advertises its storage actions", "[BBLPrinterTransport]")
{
    const PrinterStorageActions defaults;
    CHECK(defaults.stored_print == StoredPrintMode::NoPrint);
    CHECK_FALSE(defaults.print_history);
    CHECK_FALSE(defaults.timelapse_space);
    CHECK(defaults.allow_model_download);
    CHECK_FALSE(defaults.allow_all_listed_models);
    CHECK(defaults.internal_storage_selector.empty());
    CHECK(defaults.placeholder_asset.empty());

    BBLPrinterAgent            agent;
    const PrinterStorageActions actions = agent.storage_actions("dev");
    CHECK(actions.stored_print == StoredPrintMode::ModelArchive);
    CHECK_FALSE(actions.print_history);
    CHECK(actions.timelapse_space);
    CHECK_FALSE(actions.allow_model_download);
    CHECK(actions.allow_all_listed_models);
    CHECK(actions.internal_storage_selector == "internal");
    CHECK(actions.placeholder_asset == "printer_file");
}

TEST_CASE("Bambu model archive metadata supplies plate thumbnail keys to the lightweight archive", "[BBLPrinterTransport]")
{
    ModelArchiveProvider provider;
    provider.metadata.plate_thumbnails = {"Metadata/plate_1.png", "Metadata/plate_2.png"};
    provider.archive_bytes             = "zip archive";
    ModelArchiveCompletion           completion;
    const PrinterModelArchiveRequest request = model_archive_request(11);

    const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(request, {}, completion.callback(), provider.primitives());

    CHECK(sent == 0);
    CHECK(completion.calls == 1);
    CHECK(completion.result == 0);
    CHECK(completion.archive == "zip archive");
    CHECK(provider.metadata_calls == 1);
    CHECK(provider.archive_calls == 1);
    CHECK(provider.read_calls == 0);
    CHECK(provider.metadata_path == request.file.value);
    CHECK(provider.archive_path == request.file.value);
    CHECK(provider.received_thumbnails == std::vector<std::string>{"Metadata/plate_1.png", "Metadata/plate_2.png"});
}

TEST_CASE("Bambu model archive metadata failure still fetches the archive without plate thumbnails", "[BBLPrinterTransport]")
{
    SECTION("a callback failure")
    {
        ModelArchiveProvider provider;
        provider.metadata_result = ORCA_NETWORK_ERR_REQUEST_FAILED;
        provider.archive_bytes   = "zip archive";
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(11), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "zip archive");
        CHECK(provider.metadata_calls == 1);
        CHECK(provider.archive_calls == 1);
        CHECK(provider.received_thumbnails.empty());
        CHECK(provider.read_calls == 0);
    }
    SECTION("a synchronous return failure")
    {
        ModelArchiveProvider provider;
        provider.metadata_invoke = false;
        provider.metadata_return = ORCA_NETWORK_ERR_REQUEST_FAILED;
        provider.archive_bytes   = "zip archive";
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(11), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "zip archive");
        CHECK(provider.archive_calls == 1);
        CHECK(provider.received_thumbnails.empty());
        CHECK(provider.read_calls == 0);
    }
}

TEST_CASE("Bambu model archive accepts an asynchronous lightweight archive callback", "[BBLPrinterTransport]")
{
    ModelArchiveProvider provider;
    provider.metadata.plate_thumbnails = {"Metadata/plate_1.png"};
    provider.archive_invoke            = false;
    provider.archive_bytes             = "late archive";
    ModelArchiveCompletion completion;
    const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
        model_archive_request(11), {}, completion.callback(), provider.primitives());
    CHECK(sent == 0);
    CHECK(completion.calls == 0);
    REQUIRE(static_cast<bool>(provider.pending_archive));
    provider.pending_archive();
    CHECK(completion.calls == 1);
    CHECK(completion.result == 0);
    CHECK(completion.archive == "late archive");
    CHECK(provider.read_calls == 0);
}

TEST_CASE("Bambu model archive falls back to a full read only when the archive is unsupported", "[BBLPrinterTransport]")
{
    SECTION("an asynchronous unsupported callback")
    {
        ModelArchiveProvider provider;
        provider.archive_invoke = false;
        provider.archive_return = 0;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"hello ", "world"};
        ModelArchiveCompletion           completion;
        const PrinterModelArchiveRequest request = model_archive_request(11);
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(request, {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(completion.calls == 0);
        REQUIRE(static_cast<bool>(provider.pending_archive));
        provider.pending_archive();
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "hello world");
        CHECK(provider.archive_calls == 1);
        CHECK(provider.read_calls == 1);
        CHECK(provider.chunk_offsets == std::vector<std::uint64_t>{0, 6});
        CHECK(provider.read_root == request.root);
        CHECK(provider.read_file.value == request.file.value);
        CHECK(provider.read_size == request.size);
    }
    SECTION("a synchronous unsupported return without a callback")
    {
        ModelArchiveProvider provider;
        provider.archive_invoke = false;
        provider.archive_return = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"whole file"};
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "whole file");
        CHECK(provider.archive_calls == 1);
        CHECK(provider.read_calls == 1);
    }
    SECTION("a callback followed by a failure return is not repeated")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.archive_return = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
        provider.read_chunks    = {"whole file"};
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "whole file");
        CHECK(provider.archive_calls == 1);
        CHECK(provider.read_calls == 1);
    }
}

TEST_CASE("Bambu model archive does not fall back for an ordinary archive failure", "[BBLPrinterTransport]")
{
    ModelArchiveProvider provider;
    provider.archive_invoke = false;
    provider.archive_return = ORCA_NETWORK_ERR_REQUEST_FAILED;
    ModelArchiveCompletion completion;
    const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
        model_archive_request(10), {}, completion.callback(), provider.primitives());
    CHECK(sent == ORCA_NETWORK_ERR_REQUEST_FAILED);
    CHECK(completion.calls == 1);
    CHECK(completion.result == ORCA_NETWORK_ERR_REQUEST_FAILED);
    CHECK(completion.archive.empty());
    CHECK(provider.read_calls == 0);
}

TEST_CASE("Bambu model archive preserves update-required errors at every stage", "[BBLPrinterTransport]")
{
    SECTION("metadata")
    {
        ModelArchiveProvider provider;
        provider.metadata_result = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), {}, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
        CHECK(completion.archive.empty());
        CHECK(provider.archive_calls == 0);
        CHECK(provider.read_calls == 0);
    }
    SECTION("lightweight archive")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), {}, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
        CHECK(completion.archive.empty());
        CHECK(provider.read_calls == 0);
    }
    SECTION("full read")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"abcd"};
        provider.read_result    = ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED;
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(4), {}, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED);
        CHECK(completion.archive.empty());
        CHECK(provider.read_calls == 1);
    }
}

TEST_CASE("Bambu model archive stops at cancellation before every stage", "[BBLPrinterTransport]")
{
    SECTION("before metadata")
    {
        ModelArchiveProvider provider;
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), [] { return true; }, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(completion.archive.empty());
        CHECK(provider.metadata_calls == 0);
        CHECK(provider.archive_calls == 0);
        CHECK(provider.read_calls == 0);
    }
    SECTION("after metadata")
    {
        ModelArchiveProvider        provider;
        provider.metadata.plate_thumbnails = {"Metadata/plate_1.png"};
        BBLModelArchivePrimitives   primitives = provider.primitives();
        bool                        cancelled  = false;
        primitives.metadata = [&](const std::string& path, PrinterFileMetadataFn callback) {
            ++provider.metadata_calls;
            provider.metadata_path = path;
            cancelled              = true;
            callback(0, provider.metadata);
            return 0;
        };
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(10), [&cancelled] { return cancelled; }, completion.callback(), std::move(primitives));
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(completion.archive.empty());
        CHECK(provider.archive_calls == 0);
        CHECK(provider.read_calls == 0);
    }
    SECTION("after lightweight archive")
    {
        ModelArchiveProvider      provider;
        provider.archive_bytes    = "late archive";
        BBLModelArchivePrimitives primitives = provider.primitives();
        bool                      cancelled  = false;
        primitives.archive = [&](const std::string& path, const std::vector<std::string>& thumbnails,
                                 PrinterFileModelArchiveFn callback) {
            ++provider.archive_calls;
            provider.archive_path        = path;
            provider.received_thumbnails = thumbnails;
            cancelled                    = true;
            callback(0, provider.archive_bytes);
            return 0;
        };
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(13), [&cancelled] { return cancelled; }, completion.callback(), std::move(primitives));
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(completion.archive.empty());
        CHECK(provider.archive_calls == 1);
        CHECK(provider.read_calls == 0);
    }
    SECTION("during the full read")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        bool cancelled          = false;
        bool first_accepted     = false;
        bool second_accepted    = true;
        provider.read_custom = [&](PrinterFileChunkFn chunk, PrinterFileReadFn read_done) {
            first_accepted  = chunk(0, "ab");
            cancelled       = true;
            second_accepted = chunk(2, "cd");
            read_done(BAMBU_NETWORK_ERR_CANCELED);
            return 0;
        };
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(4), [&cancelled] { return cancelled; }, completion.callback(), provider.primitives());
        CHECK(first_accepted);
        CHECK_FALSE(second_accepted);
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_CANCELED);
        CHECK(completion.archive.empty());
        CHECK(provider.read_calls == 1);
    }
}

TEST_CASE("Bambu model archive full read validates contiguous offsets and final byte count", "[BBLPrinterTransport]")
{
    SECTION("a gap in offsets is rejected")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        std::vector<char> accepted;
        provider.read_custom = [&](PrinterFileChunkFn chunk, PrinterFileReadFn read_done) {
            accepted.push_back(chunk(0, "ab") ? 1 : 0);
            accepted.push_back(chunk(3, "cd") ? 1 : 0);
            read_done(BAMBU_NETWORK_ERR_CANCELED);
            return 0;
        };
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(4), {}, completion.callback(), provider.primitives());
        REQUIRE(accepted.size() == 2u);
        CHECK(accepted[0]);
        CHECK_FALSE(accepted[1]);
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(completion.archive.empty());
    }
    SECTION("a short final byte count is rejected")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"abc"};
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(5), {}, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(completion.archive.empty());
    }
    SECTION("more bytes than the listed size are rejected")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"abc", "d"};
        ModelArchiveCompletion completion;
        (void) BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(3), {}, completion.callback(), provider.primitives());
        CHECK(completion.calls == 1);
        CHECK(completion.result == BAMBU_NETWORK_ERR_INVALID_RESULT);
        CHECK(completion.archive.empty());
    }
}

TEST_CASE("Bambu model archive tolerates a provider that calls back and also returns failure", "[BBLPrinterTransport]")
{
    SECTION("metadata")
    {
        ModelArchiveProvider provider;
        provider.metadata_return = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
        provider.archive_bytes   = "zip";
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(3), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(provider.metadata_calls == 1);
        CHECK(provider.archive_calls == 1);
        CHECK(provider.received_thumbnails.empty());
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "zip");
    }
    SECTION("lightweight archive")
    {
        ModelArchiveProvider provider;
        provider.archive_return = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
        provider.archive_bytes  = "zip";
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(3), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(provider.archive_calls == 1);
        CHECK(provider.read_calls == 0);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "zip");
    }
    SECTION("full read")
    {
        ModelArchiveProvider provider;
        provider.archive_result = ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED;
        provider.read_chunks    = {"abc"};
        provider.read_return    = BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
        ModelArchiveCompletion completion;
        const int sent = BBLPrinterAgent::fetch_printer_model_archive_sequence(
            model_archive_request(3), {}, completion.callback(), provider.primitives());
        CHECK(sent == 0);
        CHECK(provider.read_calls == 1);
        CHECK(completion.calls == 1);
        CHECK(completion.result == 0);
        CHECK(completion.archive == "abc");
    }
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
    PrinterModelArchiveRequest archive_request;
    archive_request.dev_id = "dev";
    archive_request.root   = PrinterFileRoot::GCodes;
    archive_request.file   = PrinterFileIdentifier{"Vase.gcode.3mf", PrinterFileIdentifierKind::Path};
    archive_request.size   = 10;
    const int archive_sent = agent.fetch_printer_model_archive(
        archive_request, {},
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
    CHECK(agent.fetch_printer_model_archive(PrinterModelArchiveRequest{}, {}, [&](int result, std::string bytes) {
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
    CHECK(caps.list_is_snapshot);
    CHECK_FALSE(caps.move);
    CHECK_FALSE(caps.mkdir);
    CHECK_FALSE(caps.rmdir);
    CHECK(agent.supports_files_batch("dev"));

    const PrinterStorageActions actions = agent.storage_actions("dev");
    CHECK(actions.stored_print == StoredPrintMode::ModelArchive);
    CHECK(actions.timelapse_space);
    CHECK_FALSE(actions.print_history);
    CHECK_FALSE(actions.allow_model_download);
    CHECK(actions.allow_all_listed_models);
    CHECK(actions.internal_storage_selector == "internal");
    CHECK(actions.placeholder_asset == "printer_file");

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
    CHECK(agent.storage_actions("dev").allow_model_download);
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
    CHECK_FALSE(static_cast<bool>(agent.make_internal_upload_probe(PrinterTransportContext{})));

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

TEST_CASE("Bambu file listing returns one sorted native snapshot without paging", "[BBLPrinterTransport]")
{
    nlohmann::json reply;
    reply["file_lists"] = nlohmann::json::array();
    for (int i = 0; i < 1000; ++i) {
        const std::string name = "file_" + std::to_string(i) + ".gcode";
        reply["file_lists"].push_back(
            {{"name", name}, {"path", name}, {"time", i}, {"size", i * 10}, {"is_dir", false}});
    }
    reply["truncated"] = false;

    std::vector<PrinterFileEntry> entries;
    bool                          truncated = true;
    REQUIRE(BBLPrinterFileSession::decode_file_list(reply, PrinterFileRoot::GCodes, 0, entries, truncated));
    CHECK(entries.size() == 1000u);
    CHECK_FALSE(truncated);
    CHECK(entries.front().name == "file_999.gcode");
    CHECK(entries.back().name == "file_0.gcode");

    // The printer's own truncation flag is preserved and never asks for another page.
    reply["truncated"] = true;
    std::vector<PrinterFileEntry> truncated_entries;
    REQUIRE(BBLPrinterFileSession::decode_file_list(reply, PrinterFileRoot::GCodes, 0, truncated_entries, truncated));
    CHECK(truncated_entries.size() == 1000u);
    CHECK(truncated_entries.front().name == "file_999.gcode");
    CHECK(truncated);

    // Unsupported file types are filtered out; offset applies to the sorted snapshot.
    reply["truncated"] = false;
    reply["file_lists"].push_back({{"name", "notes.txt"}, {"path", "notes.txt"}, {"time", 2000}, {"size", 1}, {"is_dir", false}});
    std::vector<PrinterFileEntry> tail;
    REQUIRE(BBLPrinterFileSession::decode_file_list(reply, PrinterFileRoot::GCodes, 998, tail, truncated));
    REQUIRE(tail.size() == 2u);
    CHECK(tail[0].name == "file_1.gcode");
    CHECK(tail[1].name == "file_0.gcode");
    CHECK_FALSE(truncated);
}

TEST_CASE("Bambu model archive metadata lists only sliced plates one-based", "[BBLPrinterTransport]")
{
    PrinterFileMetadata meta;
    REQUIRE(BBLPrinterFileSession::parse_model_archive_metadata(mixed_plate_model_archive(), meta));
    CHECK(meta.plates == std::vector<int>{1, 3});
    CHECK(meta.estimated_time == 360);
    CHECK(meta.filament_weight > 3.7);
    CHECK(meta.filament_weight < 3.8);
}

TEST_CASE("A Bambu agent retries only a live prepared file session", "[BBLPrinterTransport]")
{
    BBLPrinterAgent agent;
    CHECK(agent.retry_printer_file_connection("dev") == PrinterFileRetry::NotHandled);

    int completions = 0;
    agent.prepare_printer_file_connection("dev", false, [&](PrinterFileConnectionInfo) { ++completions; }, {});
    CHECK(completions == 1);
    CHECK(agent.retry_printer_file_connection("dev") == PrinterFileRetry::Handled);
    CHECK(completions == 2);

    agent.reset_printer_file_connection("dev");
    CHECK(agent.retry_printer_file_connection("dev") == PrinterFileRetry::NotHandled);
    CHECK(completions == 2);
    CHECK(agent.retry_printer_file_connection("missing") == PrinterFileRetry::NotHandled);

    NetworkAgent network(nullptr, std::make_shared<BBLPrinterAgent>());
    CHECK(network.retry_printer_file_connection("dev") == PrinterFileRetry::NotHandled);
}

TEST_CASE("A Bambu file session allows first-use transparent preparation", "[BBLPrinterTransport]")
{
    auto transport = std::make_shared<BBLPrinterTransport>(nullptr, BBLPrinterTransport::AccessCodeFn{});
    auto session   = std::make_shared<BBLPrinterFileSession>("dev", transport);
    REQUIRE(session->begin_transparent_preparation());
    CHECK(session->take_scheduled_preparation());

    int       list_calls  = 0;
    int       list_result = 0;
    const int list_sent   = session->list_printer_files(
        PrinterFileRoot::GCodes, std::string(), std::string(), 0,
        [&](int result, std::vector<PrinterFileEntry>, bool) {
            ++list_calls;
            list_result = result;
        });
    CHECK(list_sent == 0); // deferred until the transparent preparation runs

    BblTransportDeviceInfo snapshot;
    snapshot.dev_id = "dev";
    // Rejecting an explicit retry before the scheduled transparent preparation runs must not
    // clear that scheduled preparation.
    CHECK(session->prepare_retry(snapshot, false) == PrinterFileRetry::NotHandled);
    CHECK(session->take_scheduled_preparation());
    session->prepare_transparent(snapshot, false);
    CHECK(list_calls == 1);
    CHECK(list_result == BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED);
    const PrinterFileConnectionInfo info = session->connection_info();
    CHECK(info.waiting_enable);
    CHECK_FALSE(info.status.empty());
    CHECK(session->prepare_retry(snapshot, false) == PrinterFileRetry::NotHandled);
}

TEST_CASE("A Bambu internal upload probe rejects expired agents and plug-in unloads", "[BBLPrinterTransport]")
{
    auto life = std::make_shared<int>(0);
    auto probe = create_bbl_internal_upload_probe("bambu:///local/192.168.1.9?port=6000", life);
    REQUIRE(static_cast<bool>(probe));

    cancel_bbl_printer_upload_operations();
    ScopeGuard restore([] { release_bbl_printer_upload_handles(); });
    CHECK_FALSE(probe());
    release_bbl_printer_upload_handles();
    restore.reset();
    CHECK_FALSE(probe()); // stale epoch stays rejected after the unloading flag clears

    std::weak_ptr<int> expired;
    CHECK_FALSE(static_cast<bool>(create_bbl_internal_upload_probe("bambu:///local/192.168.1.9?port=6000", expired)));
    CHECK_FALSE(static_cast<bool>(create_bbl_internal_upload_probe("", life)));
}

TEST_CASE("A Bambu agent matches virtual-camera service URLs by exact device parameter", "[BBLPrinterTransport]")
{
    BBLPrinterAgent  agent;
    const std::string url =
        "bambu:///local/192.168.1.9.?port=6000&user=bblp&passwd=secret&device=00M09A123456789&dev_ver=01.02.03";
    CHECK(agent.owns_virtual_camera_stream("00M09A123456789", url));
    CHECK_FALSE(agent.owns_virtual_camera_stream("00M09A12345678", url));
    CHECK_FALSE(agent.owns_virtual_camera_stream("00M09A1234567890", url));
    CHECK_FALSE(agent.owns_virtual_camera_stream("00M09A123456789",
                                                 "http://192.168.1.9:6000/?device=00M09A123456789"));
    CHECK_FALSE(agent.owns_virtual_camera_stream("00M09A123456789",
                                                 "bambu:///local/192.168.1.9.?port=6000&device=00M09A1234567891"));

    NetworkAgent network(nullptr, std::make_shared<BBLPrinterAgent>());
    CHECK(network.owns_virtual_camera_stream("00M09A123456789", url));
    CHECK_FALSE(static_cast<bool>(network.make_internal_upload_probe(PrinterTransportContext{})));
}
