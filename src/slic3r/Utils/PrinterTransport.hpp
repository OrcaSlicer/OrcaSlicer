#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace Slic3r {

class AppConfig;
class IPrinterAgent;
struct PrintParams;

using PrinterUploadProgressCallback = std::function<void(std::uint64_t sent, std::uint64_t total)>;

// The caller-visible context of one printer transport decision. It carries only generic device
// facts; vendor transport state stays inside the owning agent.
struct PrinterTransportContext
{
    std::string                    dev_id;
    // The agent the caller resolved for the device, null when it has none yet.
    std::shared_ptr<IPrinterAgent> agent;
    // The trusted model identity, empty when unknown.
    std::string                    model_id;
    // The printer's LAN address when the caller already has it, empty when unknown.
    std::string                    lan_ip;
    bool                           lan_mode = false;
    // Whether the printer is connected and has reported its state.
    bool                           ready = false;
    // Selected destination storage token for an upload, opaque to the caller and passed back from
    // discovery, empty to let the provider choose its default.
    std::string                    upload_storage;
    // Optional upload progress sink. Providers report bytes sent and total bytes through it.
    PrinterUploadProgressCallback  upload_progress;
};

// What an endpoint is requested for. Each use keeps its own transport policy and URL shape.
enum class PrinterEndpointUse {
    LiveView,
    VirtualCamera,
    FileBrowser,
};

// The decision a transport takes before (or while) it resolves an endpoint.
enum class PrinterEndpointState {
    Local,
    Remote,
    Unsupported,
    Disabled,
    Busy,
    AddressRequired,
    LanOnlyUnavailable,
};

// The endpoint a transport resolved, or the reason none could be produced.
struct PrinterEndpointResult
{
    PrinterEndpointState state = PrinterEndpointState::Unsupported;
    // The endpoint to connect to, empty when none was chosen. Callers treat it as opaque.
    std::string url;
    // Failure/status text for the user, empty on success.
    std::string message;
    // Negative network/agent error, 0 when the endpoint is usable.
    int error = 0;
};

using PrinterEndpointDone = std::function<void(PrinterEndpointResult)>;

// A transport's decision for one endpoint request. `state` is the decision before resolution;
// when `resolve` is set it invokes `done` once (synchronously or asynchronously) with the final
// result. Without `resolve`, `state` is final and there is no endpoint to produce.
struct PrinterEndpointPlan
{
    PrinterEndpointState state = PrinterEndpointState::Unsupported;
    std::function<void(PrinterEndpointDone)> resolve;
};

// Compatibility adapters for the printer agent that owns the native print path. Generic callers
// ask whether the current configuration permits internal-storage printing and pass the captured
// GUI-thread eligibility into native parameters without reading the vendor preference key or
// naming the native field themselves.
bool internal_storage_print_enabled(const AppConfig* config);
void apply_internal_storage_print(PrintParams& params, bool enabled) noexcept;

} // namespace Slic3r
