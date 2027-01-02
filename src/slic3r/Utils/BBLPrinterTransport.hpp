#pragma once

#include "PrinterTransport.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>

namespace Slic3r {

class BambuToOpcpAdapter;
class ICloudServiceAgent;

// Bambu's legacy local live-view transport tokens.
enum class BblLiveviewLocal {
    None,
    Disable,
    Local,
    Rtsps,
    Rtsp,
};

// The legacy remote transport ordering is also the index into the cloud camera-url protocol list.
enum class BblTransportRemote {
    None      = 0,
    Tutk      = 1,
    Agora     = 2,
    TutkAgora = 3,
};

enum class BblFileLocal {
    None,
    Local,
};

// The MediaTransport snapshot for one printer: raw device state overrides model profile state.
// Remote values already include the printer's Agora promotion; no getter mutates this snapshot.
struct BblMediaTransport
{
    BblLiveviewLocal   liveview_local  = BblLiveviewLocal::None;
    BblTransportRemote liveview_remote = BblTransportRemote::None;
    BblFileLocal       file_local      = BblFileLocal::None;
    BblTransportRemote file_remote     = BblTransportRemote::None;
    bool               model_download  = false; // file capability
    bool               upload          = false; // tunnel upload capability (BRTC fun bit)
    bool               internal_storage = false; // internal/eMMC print and upload capability

    bool supports_file_browsing() const { return file_local != BblFileLocal::None || file_remote != BblTransportRemote::None; }
};

BblMediaTransport bbl_media_transport_from_print_state(const nlohmann::json* raw_print,
                                                       const nlohmann::json* profile_print);

// The BBL-private device snapshot used to build transport endpoints and file connections.
struct BblTransportDeviceInfo
{
    std::string dev_id;
    std::string model_id;
    std::string dev_ver;
    std::string lan_ip;
    std::string lan_user;
    std::string lan_passwd;
    std::string net_ver;
    std::string cli_id;
    bool        lan_mode    = false;
    bool        ready       = false;
    bool        device_busy = false;
    bool        camera_exists = false;
    BblMediaTransport media;
};

// The BBL-private file-browsing connection decision for one device snapshot, shared by the
// endpoint planner and the file session so both keep the same precedence: unsupported, busy,
// usable local, missing IP, LAN-only unavailable, remote. `status` is the user-facing reason
// when the route is blocked and is empty when it can proceed.
struct BblFileRoute
{
    PrinterEndpointState state  = PrinterEndpointState::Unsupported;
    std::string          status;
};

BblFileRoute bbl_file_route(const BblTransportDeviceInfo& device);

struct BblRemoteResolution
{
    bool        ok = false;
    std::string url;
    std::string message;
    int         error = 0;
};
using BblRemoteResolutionFn = std::function<void(BblRemoteResolution)>;

// The BBL transport boundary: MediaTransport snapshot, protocol/URL serialization, endpoint plans
// and cloud tunnel URL resolution. It is private to BBLPrinterAgent and its internal sessions.
class BBLPrinterTransport
{
public:
    using AccessCodeFn = std::function<std::string(const std::string&)>;

    BBLPrinterTransport(std::shared_ptr<BambuToOpcpAdapter> adapter, AccessCodeFn access_code);
    ~BBLPrinterTransport();

    BBLPrinterTransport(const BBLPrinterTransport&)            = delete;
    BBLPrinterTransport& operator=(const BBLPrinterTransport&) = delete;

    void set_cloud_agent(std::shared_ptr<ICloudServiceAgent> cloud);

    BblMediaTransport      media_transport(const std::string& dev_id) const;
    BblTransportDeviceInfo device_info(const PrinterTransportContext& context) const;

    // Returns the status text for the file browser connection, empty when it can proceed.
    std::string file_connection_status(const BblTransportDeviceInfo& device) const;
    // The local file-browser URL, empty when local file browsing is unavailable.
    std::string local_file_url(const BblTransportDeviceInfo& device) const;
    // The local upload URL (?port=6000, no dot), empty when no local address is available.
    std::string local_upload_url(const BblTransportDeviceInfo& device) const;

    PrinterEndpointPlan plan_endpoint(const PrinterTransportContext& context, PrinterEndpointUse use);

    // Resolves a remote cloud URL for `protocol`, appends the Bambu common parameters to a
    // bambu:/// URL and reports a sanitized failure when no usable URL came back.
    void resolve_remote_endpoint(const BblTransportDeviceInfo& device, BblTransportRemote protocol,
                                 BblRemoteResolutionFn done) const;

    static std::string remote_protocol_json(BblTransportRemote protocol);

private:
    struct Impl;
    static void resolve_remote_impl(std::shared_ptr<Impl> impl, const BblTransportDeviceInfo& device,
                                    BblTransportRemote protocol, BblRemoteResolutionFn done);
    std::shared_ptr<Impl> m_impl;
};

} // namespace Slic3r
