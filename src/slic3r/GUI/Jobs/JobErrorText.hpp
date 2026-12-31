#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include <wx/string.h>

#include "slic3r/Utils/AgentResult.hpp"

namespace Slic3r {
class MachineObject;

namespace GUI {

enum class JobTextKind {
    Print,       // sends a file and prints it
    PrintStored, // prints a file already on the printer
    Send,        // sends a file
};

// What the dialog of a job says of its failure. A file too large for OrcaCloud has a limit of its own,
// which is meant when `through_orca_cloud`.
std::string job_error_text(const AgentResult& result, JobTextKind kind, bool through_orca_cloud);

// What the error panel says of an error the agent reported itself, beside the agent's own words.
std::string reported_error_text(const AgentReport& report);

// Text for a refused Orca Cloud print job: what the Cloud's code word `name` means to the user, the
// catalogue message with the full eight-digit OPCP code, or the HTTP status when neither is known. A
// refusal with neither a code nor a status gets the generic send text.
wxString cloud_print_error_text(const MachineObject* obj, const CloudRefusal& refusal);

// Message from the separate legacy Cloud-only catalogue for a numeric Cloud code, or
// nullopt when the code is not a legacy Cloud code in that catalogue. This catalogue
// is kept apart from the current OPCP device-condition catalogue.
std::optional<std::string> legacy_cloud_error_message(std::uint32_t code);

// What the print and send jobs show while a printer downloads the uploaded file from OrcaCloud, with the
// percentage it reported, or 0 without one.
std::string cloud_print_fetch_text(int percent);

}} // namespace Slic3r::GUI
