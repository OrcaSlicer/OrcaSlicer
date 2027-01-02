#pragma once

// why: these extend the BAMBU_NETWORK_* return space rather than opening a new one - the value
// flows through the same int domain callers already compare against BAMBU_NETWORK_SUCCESS.
// They live here and not in bambu_networking.hpp because that file is a vendor header replaced
// wholesale by header-sync commits (see c09252ce11), which would silently clobber them.
// -70xx is free: the vendor occupies -1..-25 and -10xx through -60xx.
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

namespace Slic3r {

// The cause groups callers act on for a printer-file operation's network result. Callers that
// preserve a specific user-facing error (such as PRINTER_UPDATE_REQUIRED) still keep it.
enum class PrinterFileError { None, Connection, NotFound, Unsupported, InvalidReply, Cancelled, UpdateRequired, Other, Checksum };

// Translates a network result into its cause group, preserving the listing classification:
// explicit connection failures, missing files, unsupported capabilities, malformed replies,
// cancellation, update requirement, and every other failure (including timeouts) as Other.
PrinterFileError classify_printer_file_error(int result) noexcept;

} // namespace Slic3r
