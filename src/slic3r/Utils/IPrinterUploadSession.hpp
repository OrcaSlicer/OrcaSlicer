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

// The destinations the printer's upload protocol reports for a session, such as "emmc" and
// "sdcard". `error` is 0 on success and negative on failure; `message` is user-facing.
struct PrinterUploadStorageList
{
    std::vector<std::string> storages;
    int                      error = 0;
    std::string              message;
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
