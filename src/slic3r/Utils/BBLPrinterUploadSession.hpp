#pragma once

#include "IPrinterUploadSession.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace Slic3r {

class BBLPrinterTransport;

// Creates the Bambu upload session bound to the transport and the owning agent's lifetime token.
std::shared_ptr<IPrinterUploadSession> create_bbl_printer_upload_session(
    std::shared_ptr<BBLPrinterTransport> transport, std::weak_ptr<int> agent_life,
    std::function<void(std::function<void()>)> queue_on_main = {});

// Parses one storage-list reply from the upload protocol into typed destinations, preserving the
// wire order and exact deduplication. Exposed for the BBL transport tests.
bool parse_bbl_upload_storage_list(const std::string& json_text, std::vector<PrinterUploadStorage>& storages);

// Resolves the requested upload destination against the discovered list: an empty request chooses
// the first discovered id or "emmc", while an explicit id must be present in a non-empty list.
// Exposed for the BBL transport tests.
bool resolve_bbl_upload_storage(const std::string& requested, const std::vector<PrinterUploadStorage>& discovered,
                                std::string& resolved);

// Creates the internal-storage upload probe callable without network I/O. It captures only the
// immutable endpoint URL and the owning agent's lifetime token; invoking it once runs the native
// tunnel probe, rejecting expired agents and probes from before a plug-in unload.
std::function<bool()> create_bbl_internal_upload_probe(std::string url, std::weak_ptr<int> agent_life);

// Cancels every active BBL upload/discovery operation and moves its tunnel/job handles to the
// teardown-retire list. Call before destroying the networking plug-in agent and before the plug-in
// module is unloaded. The upload session callbacks are not invoked for these cancelled operations.
void cancel_bbl_printer_upload_operations();

// Destroys all retired BBL FileTransferTunnel/FileTransferJob handles. Call after the networking
// plug-in agent has stopped (so no callback trampoline is running) and while the module is still
// loaded, immediately before UnloadFTModule()/dlclose.
void release_bbl_printer_upload_handles();

} // namespace Slic3r
