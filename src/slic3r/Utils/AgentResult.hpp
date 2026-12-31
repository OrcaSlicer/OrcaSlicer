#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "NetworkTypes.hpp"

namespace Slic3r {

// Orca's own result codes, beside the BAMBU_NETWORK_* ones: -1..-26 and -10xx through -60xx are taken.
#define ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED -7010 // no translation exists for this command
#define ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE -7020 // a translation exists; this printer lacks the capability
// An upload the printer refused (OPCP 07, Uploading a file), each a cause the user can act on.
#define ORCA_NETWORK_ERR_UPLOAD_ACCESS_CODE -7030 // the access code is missing or wrong
#define ORCA_NETWORK_ERR_UPLOAD_PRINTER_BUSY -7040 // a job is loaded
#define ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE -7050 // larger than the printer accepts
#define ORCA_NETWORK_ERR_UPLOAD_NO_ROOM -7060 // not enough free storage
#define ORCA_NETWORK_ERR_UPLOAD_RATE_LIMITED -7070 // too many requests (HTTP 429); retry later
#define ORCA_NETWORK_ERR_UPLOAD_TEMPORARILY_UNAVAILABLE -7080 // the printer is briefly down (HTTP 503)
#define ORCA_NETWORK_ERR_UPLOAD_CONFLICT -7090 // the upload expired or conflicts with another (HTTP 409/410)
#define ORCA_NETWORK_ERR_UPLOAD_REJECTED -7100 // the printer refused the upload itself (HTTP 400/404/416)
#define ORCA_NETWORK_ERR_REQUEST_FAILED -7110 // the printer rejected the request; the reply carries the reason
// What can go wrong once a job is uploaded to OrcaCloud, which the printer then downloads it from.
#define ORCA_NETWORK_ERR_CLOUD_FETCH_FAILED -7120 // the printer could not download or store the file
#define ORCA_NETWORK_ERR_CLOUD_FETCH_TIMEOUT -7130 // the printer never said whether it has the file
#define ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED -7140 // the printer's OrcaSonar is too old to send files through OrcaCloud

// What went wrong, whichever agent and route it happened on.
enum class AgentError {
    NoError, // not "None", which X11 defines as a macro
    Unknown, // the agent's code says it
    Cancelled,
    FileNotFound,
    FileTooLarge,
    FileCheckFailed,
    UploadFailed,
    FtpUploadFailed, // an upload that is known to go over FTP
    UploadTimeout,
    UploadConflict,
    UploadRejected,
    Timeout,
    StartFailed,
    NotSupported,
    CapabilityMissing,
    AccessDenied,
    RequestRejected,
    RateLimited,
    TemporarilyUnavailable,
    PrinterBusy,
    PrinterNotReady,
    PrinterUnreachable,
    PrinterUpdateRequired,
    NoPrinterReply,
    StorageFull,
    ServerUnreachable,
    CloudRequestFailed,
    CloudFetchFailed,
    CloudFetchTimeout,
};

// An error the agent described while it worked, with the printer's or the plug-in's own words.
struct AgentReport
{
    int         code = 0;
    std::string message;
};

// OrcaCloud's answer to a request it refused.
struct CloudRefusal
{
    std::uint32_t code        = 0; // the full OPCP code, 0 without one
    unsigned      http_status = 0;
    std::string   name; // the Cloud's code word, such as PRINT_JOB_REPLACED
};

struct [[nodiscard]] AgentResult
{
    AgentError error = AgentError::NoError;
    // What the agent's own protocol returned. The error panel shows it, and users quote it.
    int native_code = 0;
    // Can be set on a success too: an agent may report an error and still finish the job.
    std::optional<AgentReport>  reported;
    std::optional<CloudRefusal> cloud;

    bool ok() const { return error == AgentError::NoError; }
};

// The result `code` stands for, a BAMBU_NETWORK_* or ORCA_NETWORK_* number. Zero and above are a success;
// a negative number without a meaning is Unknown and keeps its value.
AgentResult agent_result_from_code(int code);

// How far a job got. The values are the plug-in's SendingPrintJobStage.
enum class JobStage {
    Create      = 0,
    Upload      = 1,
    Waiting     = 2,
    Sending     = 3,
    Record      = 4,
    WaitPrinter = 5,
    Finished    = 6,
    Limit       = 8, // more printers than one task may use
};

enum class JobRoute { Lan, Cloud };

struct JobProgress
{
    JobStage    stage   = JobStage::Create;
    int         percent = 0;
    std::string message;
    JobRoute    route   = JobRoute::Lan;
};
using JobProgressFn = std::function<void(const JobProgress&)>;

// `progress_fn` with every update marked as going over `route`; empty when it is.
JobProgressFn progress_on_route(JobProgressFn progress_fn, JobRoute route);

// Runs a job of an agent that reports the way the Bambu plug-in does, where one callback carries both the
// progress and the errors: `run` gets that callback, empty when `progress_fn` is, and returns the code.
AgentResult run_reporting_job(const JobProgressFn& progress_fn, const std::function<int(OnUpdateStatusFn)>& run);

} // namespace Slic3r
