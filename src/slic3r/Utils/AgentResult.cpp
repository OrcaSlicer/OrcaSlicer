#include "AgentResult.hpp"

#include <utility>

#include "NetworkTypes.hpp"

namespace Slic3r {

JobProgressFn progress_on_route(JobProgressFn progress_fn, JobRoute route)
{
    if (!progress_fn)
        return nullptr;
    return [progress_fn = std::move(progress_fn), route](JobProgress progress) {
        progress.route = route;
        progress_fn(progress);
    };
}

static AgentError agent_error(int code)
{
    switch (code) {
    case ORCA_NETWORK_ERR_CANCELED: return AgentError::Cancelled;
    case ORCA_NETWORK_ERR_FILE_NOT_EXIST: return AgentError::FileNotFound;
    case ORCA_NETWORK_ERR_FILE_OVER_SIZE:
    case ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE: return AgentError::FileTooLarge;
    case ORCA_NETWORK_ERR_CHECK_MD5_FAILED: return AgentError::FileCheckFailed;
    case ORCA_NETWORK_ERR_FTP_UPLOAD_FAILED: return AgentError::UploadFailed;
    case ORCA_NETWORK_ERR_PRINT_UPLOAD_FAILED:
    case ORCA_NETWORK_ERR_SEND_UPLOAD_FAILED: return AgentError::FtpUploadFailed;
    case ORCA_NETWORK_ERR_TIMEOUT: return AgentError::Timeout;
    case ORCA_NETWORK_ERR_PRINT_START_FAILED: return AgentError::StartFailed;
    case ORCA_NETWORK_ERR_CONNECT_FAILED:
    case ORCA_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED: return AgentError::PrinterUnreachable;
    case ORCA_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED: return AgentError::ServerUnreachable;
    case ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED: return AgentError::NotSupported;
    case ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE: return AgentError::CapabilityMissing;
    case ORCA_NETWORK_ERR_UPLOAD_ACCESS_CODE: return AgentError::AccessDenied;
    case ORCA_NETWORK_ERR_UPLOAD_PRINTER_BUSY: return AgentError::PrinterBusy;
    case ORCA_NETWORK_ERR_UPLOAD_NO_ROOM: return AgentError::StorageFull;
    case ORCA_NETWORK_ERR_UPLOAD_RATE_LIMITED: return AgentError::RateLimited;
    case ORCA_NETWORK_ERR_UPLOAD_TEMPORARILY_UNAVAILABLE: return AgentError::TemporarilyUnavailable;
    case ORCA_NETWORK_ERR_UPLOAD_CONFLICT: return AgentError::UploadConflict;
    case ORCA_NETWORK_ERR_UPLOAD_REJECTED: return AgentError::UploadRejected;
    case ORCA_NETWORK_ERR_REQUEST_FAILED: return AgentError::RequestRejected;
    case ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED: return AgentError::CloudFetchFailed;
    case ORCA_NETWORK_ERR_CLOUD_FETCH_TIMEOUT: return AgentError::CloudFetchTimeout;
    case ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED: return AgentError::PrinterUpdateRequired;
    default: return AgentError::Unknown;
    }
}

AgentResult agent_result_from_code(int code)
{
    return code >= 0 ? AgentResult{AgentError::NoError, code} : AgentResult{agent_error(code), code};
}

} // namespace Slic3r
