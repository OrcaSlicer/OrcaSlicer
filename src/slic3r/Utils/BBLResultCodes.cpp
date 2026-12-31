#include "AgentResult.hpp"
#include "NetworkTypes.hpp"
#include "bambu_networking.hpp"

namespace Slic3r {

static AgentError agent_error(int code)
{
    switch (code) {
    case BAMBU_NETWORK_ERR_CANCELED: return AgentError::Cancelled;

    case BAMBU_NETWORK_ERR_FILE_NOT_EXIST:
    case BAMBU_NETWORK_ERR_PRINT_WR_FILE_NOT_EXIST:
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_NOT_EXIST: return AgentError::FileNotFound;

    case BAMBU_NETWORK_ERR_FILE_OVER_SIZE:
    case BAMBU_NETWORK_ERR_PRINT_WR_FILE_OVER_SIZE:
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_OVER_SIZE:
    case BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE:
    case ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE: return AgentError::FileTooLarge;

    case BAMBU_NETWORK_ERR_CHECK_MD5_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_CHECK_MD5_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_CHECK_MD5_FAILED: return AgentError::FileCheckFailed;

    case BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_CONFIG_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_CONFIG_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_TO_OSS_FAILED: return AgentError::UploadFailed;

    case BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED: return AgentError::FtpUploadFailed;

    case BAMBU_NETWORK_ERR_PRINT_WR_GET_NOTIFICATION_TIMEOUT:
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_TIMEOUT: return AgentError::UploadTimeout;

    case BAMBU_NETWORK_ERR_TIMEOUT: return AgentError::Timeout;
    case BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED: return AgentError::StartFailed;

    case BAMBU_NETWORK_ERR_PRINT_WR_REQUEST_PROJECT_ID_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_PUT_NOTIFICATION_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_GET_NOTIFICATION_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_PATCH_PROJECT_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_GET_MY_SETTING_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_POST_TASK_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_GET_USER_UPLOAD_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_REQUEST_PROJECT_ID_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_PUT_NOTIFICATION_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_USER_UPLOAD_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_PATCH_PROJECT_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_POST_TASK_FAILED: return AgentError::CloudRequestFailed;

    case BAMBU_NETOWRK_ERR_PRINT_SP_ENC_FLAG_NOT_READY: return AgentError::PrinterNotReady;
    case BAMBU_NETWORK_ERR_PRINT_SP_WAIT_PRINTER_FAILED: return AgentError::NoPrinterReply;

    case BAMBU_NETWORK_ERR_CONNECT_FAILED:
    case BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED: return AgentError::PrinterUnreachable;
    case BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED: return AgentError::ServerUnreachable;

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
