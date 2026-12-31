#include "BBLResultCodes.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include <boost/log/trivial.hpp>

#include "AgentResult.hpp"
#include "NetworkTypes.hpp"
#include "bambu_networking.hpp"

namespace Slic3r {

int orca_code_from_bambu(int code)
{
    switch (code) {
    case BAMBU_NETWORK_ERR_INVALID_HANDLE: return ORCA_NETWORK_ERR_INVALID_HANDLE;
    case BAMBU_NETWORK_ERR_CONNECT_FAILED: return ORCA_NETWORK_ERR_CONNECT_FAILED;
    case BAMBU_NETWORK_ERR_SEND_MSG_FAILED: return ORCA_NETWORK_ERR_SEND_MSG_FAILED;
    case BAMBU_NETWORK_ERR_BIND_FAILED: return ORCA_NETWORK_ERR_BIND_FAILED;
    case BAMBU_NETWORK_ERR_PUT_SETTING_FAILED: return ORCA_NETWORK_ERR_PUT_SETTING_FAILED;
    case BAMBU_NETWORK_ERR_GET_SETTING_LIST_FAILED: return ORCA_NETWORK_ERR_GET_SETTING_LIST_FAILED;
    case BAMBU_NETWORK_ERR_DEL_SETTING_FAILED: return ORCA_NETWORK_ERR_DEL_SETTING_FAILED;
    case BAMBU_NETWORK_ERR_FILE_NOT_EXIST: return ORCA_NETWORK_ERR_FILE_NOT_EXIST;
    case BAMBU_NETWORK_ERR_FILE_OVER_SIZE: return ORCA_NETWORK_ERR_FILE_OVER_SIZE;
    case BAMBU_NETWORK_ERR_CHECK_MD5_FAILED: return ORCA_NETWORK_ERR_CHECK_MD5_FAILED;
    case BAMBU_NETWORK_ERR_TIMEOUT: return ORCA_NETWORK_ERR_TIMEOUT;
    case BAMBU_NETWORK_ERR_CANCELED: return ORCA_NETWORK_ERR_CANCELED;
    case BAMBU_NETWORK_ERR_INVALID_RESULT: return ORCA_NETWORK_ERR_INVALID_RESULT;
    case BAMBU_NETWORK_ERR_FTP_UPLOAD_FAILED: return ORCA_NETWORK_ERR_FTP_UPLOAD_FAILED;
    case BAMBU_NETWORK_ERR_GET_RATING_ID_FAILED: return ORCA_NETWORK_ERR_GET_RATING_ID_FAILED;
    case BAMBU_NETWORK_ERR_OPEN_FILE_FAILED: return ORCA_NETWORK_ERR_OPEN_FILE_FAILED;
    case BAMBU_NETWORK_ERR_PARSE_CONFIG_FAILED: return ORCA_NETWORK_ERR_PARSE_CONFIG_FAILED;
    case BAMBU_NETWORK_ERR_NO_CORRESPONDING_BUCKET: return ORCA_NETWORK_ERR_NO_CORRESPONDING_BUCKET;
    case BAMBU_NETWORK_ERR_BIND_CREATE_SOCKET_FAILED: return ORCA_NETWORK_ERR_BIND_CREATE_SOCKET_FAILED;
    case BAMBU_NETWORK_ERR_BIND_SOCKET_CONNECT_FAILED: return ORCA_NETWORK_ERR_BIND_SOCKET_CONNECT_FAILED;
    case BAMBU_NETWORK_ERR_BIND_PUBLISH_LOGIN_REQUEST: return ORCA_NETWORK_ERR_BIND_PUBLISH_LOGIN_REQUEST;
    case BAMBU_NETWORK_ERR_BIND_GET_PRINTER_TICKET_TIMEOUT: return ORCA_NETWORK_ERR_BIND_GET_PRINTER_TICKET_TIMEOUT;
    case BAMBU_NETWORK_ERR_BIND_GET_CLOUD_TICKET_TIMEOUT: return ORCA_NETWORK_ERR_BIND_GET_CLOUD_TICKET_TIMEOUT;
    case BAMBU_NETWORK_ERR_BIND_POST_TICKET_TO_CLOUD_FAILED: return ORCA_NETWORK_ERR_BIND_POST_TICKET_TO_CLOUD_FAILED;
    case BAMBU_NETWORK_ERR_BIND_PARSE_LOGIN_REPORT_FAILED: return ORCA_NETWORK_ERR_BIND_PARSE_LOGIN_REPORT_FAILED;
    case BAMBU_NETWORK_ERR_BIND_ECODE_LOGIN_REPORT_FAILED: return ORCA_NETWORK_ERR_BIND_ECODE_LOGIN_REPORT_FAILED;
    case BAMBU_NETWORK_ERR_BIND_RECEIVE_LOGIN_REPORT_TIMEOUT: return ORCA_NETWORK_ERR_BIND_RECEIVE_LOGIN_REPORT_TIMEOUT;
    case BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED: return ORCA_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED;
    case BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED: return ORCA_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED;
    case BAMBU_NETWORK_ERR_PRINT_LP_UPLOAD_FTP_FAILED: return ORCA_NETWORK_ERR_PRINT_UPLOAD_FAILED;
    case BAMBU_NETWORK_ERR_PRINT_LP_PUBLISH_MSG_FAILED: return ORCA_NETWORK_ERR_PRINT_START_FAILED;
    case BAMBU_NETWORK_ERR_PRINT_SG_UPLOAD_FTP_FAILED: return ORCA_NETWORK_ERR_SEND_UPLOAD_FAILED;
    default: return code;
    }
}

// The errors of print jobs that Orca has no code of its own for.
static AgentError bambu_job_error(int code)
{
    switch (code) {
    case BAMBU_NETWORK_ERR_PRINT_WR_FILE_NOT_EXIST:
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_NOT_EXIST: return AgentError::FileNotFound;

    case BAMBU_NETWORK_ERR_PRINT_WR_FILE_OVER_SIZE:
    case BAMBU_NETWORK_ERR_PRINT_SP_FILE_OVER_SIZE:
    case BAMBU_NETWORK_ERR_PRINT_LP_FILE_OVER_SIZE: return AgentError::FileTooLarge;

    case BAMBU_NETWORK_ERR_PRINT_WR_CHECK_MD5_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_CHECK_MD5_FAILED: return AgentError::FileCheckFailed;

    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_CONFIG_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_3MF_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_WR_UPLOAD_FTP_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_CONFIG_TO_OSS_FAILED:
    case BAMBU_NETWORK_ERR_PRINT_SP_UPLOAD_3MF_TO_OSS_FAILED: return AgentError::UploadFailed;

    case BAMBU_NETWORK_ERR_PRINT_WR_GET_NOTIFICATION_TIMEOUT:
    case BAMBU_NETWORK_ERR_PRINT_SP_GET_NOTIFICATION_TIMEOUT: return AgentError::UploadTimeout;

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

    default: return AgentError::NoError;
    }
}

AgentResult agent_result_from_bambu(int code)
{
    AgentResult result = agent_result_from_code(orca_code_from_bambu(code));
    result.native_code = code;
    if (const AgentError error = bambu_job_error(code); error != AgentError::NoError)
        result.error = error;
    return result;
}

AgentResult run_reporting_job(const JobProgressFn& progress_fn, const std::function<int(OnUpdateStatusFn)>& run)
{
    if (!progress_fn)
        return agent_result_from_bambu(run(nullptr));

    // The callback runs on whatever thread the agent uses, and may outlive the call.
    struct Reported
    {
        std::mutex                 mutex;
        std::optional<AgentReport> last;
    };
    const auto reported = std::make_shared<Reported>();
    AgentResult result  = agent_result_from_bambu(run([progress_fn, reported](int stage, int code, std::string message) {
        const bool is_error = code < 0 || code > 100 || stage == PrintingStageERROR;
        if (is_error) {
            BOOST_LOG_TRIVIAL(warning) << "print job: the agent reported an error, stage=" << stage << " code=" << code;
            std::lock_guard<std::mutex> lock(reported->mutex);
            reported->last = AgentReport{agent_result_from_bambu(code).error, code, message};
        }
        if (!is_error || stage == PrintingStageLimit)
            progress_fn({static_cast<JobStage>(stage), code, std::move(message)});
    }));
    std::lock_guard<std::mutex> lock(reported->mutex);
    result.reported = reported->last;
    return result;
}

} // namespace Slic3r
