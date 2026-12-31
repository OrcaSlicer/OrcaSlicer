#include "JobErrorText.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/Utils/AgentResult.hpp"
#include "slic3r/Utils/IPrinterAgent.hpp"

#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>

#include <boost/filesystem/path.hpp>
#include <boost/nowide/convert.hpp>
#include <wx/app.h>
#include <wx/string.h>

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/HMS.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/OPCPErrorCatalog.hpp"
#include "slic3r/GUI/format.hpp"
#include "slic3r/Utils/NetworkTypes.hpp"

namespace fs = boost::filesystem;

namespace Slic3r {
namespace GUI {

// The Cloud takes files up to 200 MiB, so the Orca agent refuses a larger one before uploading
// it. That is the Cloud's limit, not a limit of the printer's storage.
static std::string cloud_file_too_large_text()
{
    return _u8L("The print file is too large for a Cloud upload (limit 200 MiB). Please simplify the model or use a LAN connection.");
}

static std::string send_failed_text() { return _u8L("Failed to send the print job. Please try again."); }

// The causes that read the same in the dialog and in the panel; empty for any other.
static std::string refusal_text(AgentError error)
{
    switch (error) {
    case AgentError::AccessDenied: return _u8L("Invalid access code");
    case AgentError::PrinterBusy: return _u8L("The printer is busy with another print job.");
    case AgentError::StorageFull: return _u8L("Insufficient storage space, please clear the space and try again.");
    case AgentError::RateLimited: return _u8L("The printer is receiving too many uploads right now. Please wait a moment and try again.");
    case AgentError::TemporarilyUnavailable: return _u8L("The printer is temporarily unavailable. Please try again in a moment.");
    case AgentError::UploadFailed: return _u8L("File upload failed, please try again.");
    case AgentError::UploadConflict: return _u8L("The upload has expired or conflicts with another upload. Please try again.");
    case AgentError::UploadRejected: return _u8L("The printer rejected the upload. Please check the file and try again.");
    case AgentError::CloudFetchFailed: return _u8L("The printer could not download the file from OrcaCloud. Please send it again.");
    case AgentError::CloudFetchTimeout: return _u8L("The printer did not confirm in time that it has the file. Check that it is online, then send the file again.");
    default: return {};
    }
}

// The codes any request can return. They keep the generic texts: a job's own codes say more.
static bool is_general_code(int code)
{
    return code == BAMBU_NETWORK_ERR_FILE_NOT_EXIST || code == BAMBU_NETWORK_ERR_FILE_OVER_SIZE ||
           code == BAMBU_NETWORK_ERR_CHECK_MD5_FAILED || code == BAMBU_NETWORK_ERR_TIMEOUT;
}

std::string job_error_text(const AgentResult& result, JobTextKind kind, bool through_orca_cloud)
{
    if (is_general_code(result.native_code))
        return result.error == AgentError::FileTooLarge && through_orca_cloud ? cloud_file_too_large_text() : send_failed_text();

    switch (result.error) {
    case AgentError::Cancelled: return _u8L("Task canceled.");
    case AgentError::FileNotFound: return _u8L("Print file not found; please slice again.");
    case AgentError::FileTooLarge:
        if (result.native_code == ORCA_NETWORK_ERR_UPLOAD_TOO_LARGE)
            return _u8L("The size of the print file is too large. Please adjust the file size and try again.");
        return _u8L("The print file exceeds the maximum allowable size (1GB). Please simplify the model and slice again.");
    case AgentError::FileCheckFailed: return _u8L("Cloud service connection failed. Please try again.");
    case AgentError::UploadTimeout: return _u8L("Upload task timed out. Please check the network status and try again.");
    case AgentError::FtpUploadFailed: return _u8L("Failed to upload file to ftp. Please try again.");
    // The printer is still fetching its encryption flag, which passes.
    case AgentError::PrinterNotReady:
        if (kind == JobTextKind::Send)
            break;
        return _u8L("Retrieving printer information, please try again later.");
    case AgentError::StartFailed:
        // A job that sent a file has finished its upload by then; a stored file was never sent.
        if (kind == JobTextKind::PrintStored)
            return _u8L("The print could not be started.");
        if (kind == JobTextKind::Print)
            // TRN: the print file reached the printer, then starting the print failed.
            return _u8L("The file was uploaded, but the print could not be started.");
        break;
    case AgentError::NotSupported:
        if (kind == JobTextKind::Send)
            break;
        return _u8L("The printer does not support the requested print operation.");
    default: break;
    }
    const std::string refusal = refusal_text(result.error);
    return refusal.empty() ? send_failed_text() : refusal;
}

std::string reported_error_text(const AgentReport& report)
{
    if (!is_general_code(report.code)) {
        const AgentError error = agent_result_from_code(report.code).error;
        switch (error) {
        case AgentError::FileTooLarge: return _u8L("The size of the print file is too large. Please adjust the file size and try again.");
        case AgentError::FileNotFound: return _u8L("Print file not found; please slice it again and send it for printing.");
        case AgentError::FtpUploadFailed: return _u8L("Failed to upload print file via FTP. Please check the network status and try again.");
        default: break;
        }
        if (const std::string refusal = refusal_text(error); !refusal.empty())
            return refusal;
    }
    return _u8L("Check the current status of the Bambu Lab server by clicking on the link above.");
}

static wxString cloud_print_refusal(const std::string& name)
{
    if (name == "PRINT_JOB_REPLACED")
        return _L("Another file with the same name was uploaded for this printer in the meantime. Please send the print job again.");
    if (name == "PROJECT_FILE_UNSUPPORTED")
        return _L("OrcaSonar on the printer is too old to print this file. Update OrcaSonar, then send the print job again.");
    if (name == "CONNECTOR_OFFLINE")
        return _L("The printer is not connected to OrcaCloud. Make sure it is turned on and online, then send the print job again.");
    if (name == "PRINTER_BUSY")
        return _L("The printer is busy with another print job.");
    if (name == "FORBIDDEN")
        return _L("You do not have permission to control this printer.");
    if (name == "RATE_LIMITED")
        return _L("Too many requests. Please wait a moment and try again.");
    if (name == "PAYLOAD_TOO_LARGE")
        return from_u8(cloud_file_too_large_text());
    if (name == "VALIDATION_ERROR")
        return _L("OrcaCloud did not accept the file. Its name may be too long or start with a dot.");
    return {};
}

wxString cloud_print_error_text(const MachineObject* obj, const CloudRefusal& cloud)
{
    const std::uint32_t code        = cloud.code;
    const unsigned      http_status = cloud.http_status;
    if (const wxString refusal = cloud_print_refusal(cloud.name); !refusal.empty())
        return refusal;
    if (code == 0) {
        if (http_status == 0)
            // TRN: The Cloud print job did not reach the server; this is not a refusal.
            return _L("Failed to send the print job. Please try again.");
        // TRN: A Cloud print-job request was refused without an error code this app knows.
        return format_wxstr(_L("The Cloud print job was refused (HTTP %1%)."), http_status);
    }

    char key_buffer[9];
    std::snprintf(key_buffer, sizeof(key_buffer), "%08X", static_cast<unsigned>(code));
    const std::string key = key_buffer;

    wxString message;
    bool     catalogued = false;
    if (const auto legacy = legacy_cloud_error_message(code)) {
        catalogued = true;
        message    = wxString::FromUTF8(*legacy);
    } else if (HMSQuery* query = wxTheApp ? wxGetApp().get_hms_query() : nullptr) {
        const PrinterErrorInfo info =
            query->lookup_error(HMSQuery::context_for(obj), PrinterErrorKind::dialog, key, key);
        if (info.message.has_value()) {
            catalogued = true;
            message    = wxString::FromUTF8(*info.message);
        }
    }

    const wxString full_code = wxString::FromUTF8(MachineObject::get_error_code_str(code));
    if (catalogued && message.empty())
        return full_code; // a present-but-empty message deliberately suppresses text
    if (!catalogued) {
        // TRN: The full eight-digit OPCP error code, e.g. 8700-4018.
        return format_wxstr(_L("Unknown error: %1%"), full_code);
    }
    // TRN: A catalogued error message followed by its full eight-digit code.
    return format_wxstr(_L("%1% (code %2%)"), message, full_code);
}

std::optional<std::string> legacy_cloud_error_message(uint32_t code)
{
    // Legacy Cloud codes have bit 31 set; current OPCP device conditions do not.
    if ((code & 0x80000000u) == 0 || resources_dir().empty())
        return std::nullopt;
    const fs::path path = fs::path(resources_dir()) / "hms" / "orca" / "cloud_errors_en.json";
#ifdef _WIN32
    const std::string path_utf8 = boost::nowide::narrow(path.wstring());
#else
    const std::string path_utf8 = path.string();
#endif
    const auto catalog = OPCP::ErrorCatalog::load(path_utf8);
    if (!catalog)
        return std::nullopt;
    return catalog->dialog_message(code);
}

std::string cloud_print_fetch_text(int percent)
{
    if (percent > 0 && percent <= 100)
        // TRN: %1% is a percentage, from 1 to 100.
        return format(_u8L("The printer is downloading the file: %1%%%"), percent);
    return _u8L("The printer is downloading the file");
}

}} // namespace Slic3r::GUI
