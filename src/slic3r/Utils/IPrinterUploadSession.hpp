#pragma once

#include "PrinterTransport.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace Slic3r {

enum class PrinterUploadState { Prepared, Uploading, Succeeded, Failed, Cancelled };

struct PrinterUploadProgress
{
    std::uint64_t sent  = 0;
    std::uint64_t total = 0;
};

struct PrinterUploadOutcome
{
    bool               ok    = false;
    PrinterUploadState state = PrinterUploadState::Failed;
    std::string        message;
};

using PrinterUploadDone = std::function<void(PrinterUploadOutcome)>;

// What an upload destination's provider token is known to name. Primary follows the printer's live
// canonical print medium and classifies tokens whose storage kind is not fixed by name; Internal
// and Removable name fixed internal or removable storage. It does not imply the provider's default
// selection.
enum class PrinterUploadStorageKind { Primary, Internal, Removable };

// One destination the provider reports for a session. `id` is an opaque token passed back in
// PrinterTransportContext::upload_storage; `kind` classifies it for callers. Primary resolves
// against the live canonical print_medium, including unknown-token fallback.
struct PrinterUploadStorage
{
    std::string               id;
    PrinterUploadStorageKind  kind = PrinterUploadStorageKind::Primary;
};

// What the caller should do when storage discovery fails: stop and report the error, or fall back
// to the send-job path.
enum class PrinterUploadFailureAction { Stop, UseSendJob };

// The destinations the printer's upload protocol reports for a session. `error` is 0 on success
// and negative on failure; `message` is user-facing.
struct PrinterUploadStorageList
{
    std::vector<PrinterUploadStorage> storages;
    int                               error = 0;
    std::string                       message;
    PrinterUploadFailureAction        failure_action = PrinterUploadFailureAction::Stop;
};

// Called once for a dispatched discovery; the callback may run on a worker thread.
using PrinterUploadStorageDone = std::function<void(PrinterUploadStorageList)>;

// One single-file upload to a printer. The provider owns tunnel setup/teardown, job state,
// fallback choice, command type, response parsing, error mapping, timeouts and cancellation.
class IPrinterUploadSession
{
public:
    virtual ~IPrinterUploadSession() = default;
    virtual bool prepare(const PrinterTransportContext& context,
                         const std::string& path,
                         const std::string& filename) = 0;
    virtual void upload(const PrinterUploadProgress& progress,
                        PrinterUploadDone done) = 0;
    virtual void cancel() = 0;

    // Ask the provider to discover the printer's upload destinations before the caller picks
    // context.upload_storage for prepare(). Returns true when the request was dispatched and `done`
    // will be called once; returns false when discovery is unsupported, a callback is missing, or
    // the session/agent cannot start it (done is not called). Calling again replaces and cancels an
    // active discovery without calling its old callback. The default is unsupported, so existing
    // providers keep their prepare/upload/cancel contract unchanged.
    virtual bool discover_storages(const PrinterTransportContext& /*context*/, PrinterUploadStorageDone /*done*/)
    {
        return false;
    }
};

} // namespace Slic3r
