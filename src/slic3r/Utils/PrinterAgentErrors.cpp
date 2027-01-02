#include "PrinterAgentErrors.hpp"

#include "bambu_networking.hpp"

namespace Slic3r {

PrinterFileError classify_printer_file_error(int result) noexcept
{
    switch (result) {
    case BAMBU_NETWORK_SUCCESS:
        return PrinterFileError::None;
    case BAMBU_NETWORK_ERR_CONNECT_FAILED:
    case BAMBU_NETWORK_ERR_DISCONNECT_FAILED:
    case BAMBU_NETWORK_ERR_SEND_MSG_FAILED:
    case BAMBU_NETWORK_ERR_CONNECTION_TO_PRINTER_FAILED:
    case BAMBU_NETWORK_ERR_CONNECTION_TO_SERVER_FAILED:
        return PrinterFileError::Connection;
    case BAMBU_NETWORK_ERR_FILE_NOT_EXIST:
        return PrinterFileError::NotFound;
    case BAMBU_NETWORK_ERR_CHECK_MD5_FAILED:
        return PrinterFileError::Checksum;
    case ORCA_NETWORK_ERR_CMD_NOT_SUPPORTED:
    case ORCA_NETWORK_ERR_CAP_NOT_AVAILABLE:
        return PrinterFileError::Unsupported;
    case BAMBU_NETWORK_ERR_INVALID_RESULT:
        return PrinterFileError::InvalidReply;
    case BAMBU_NETWORK_ERR_CANCELED:
        return PrinterFileError::Cancelled;
    case ORCA_NETWORK_ERR_PRINTER_UPDATE_REQUIRED:
        return PrinterFileError::UpdateRequired;
    default:
        return PrinterFileError::Other;
    }
}

} // namespace Slic3r
