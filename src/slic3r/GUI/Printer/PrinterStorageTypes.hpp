#pragma once

#include "slic3r/Utils/IPrinterFileOperations.hpp"

namespace Slic3r {
namespace GUI {

// Shared with the printer-storage contract so capabilities and agent actions use the same mode.
using Slic3r::StoredPrintMode;

// The storage features of the current printer, composed by PrinterFileSystem from the owning
// agent's capabilities and the printer's own command offers.
struct PrinterStorageCapabilities {
    PrinterFileCapabilities files;
    bool                    ready           = false;
    bool                    model_download  = false;
    StoredPrintMode         stored_print    = StoredPrintMode::NoPrint;
    bool                    history         = false;
    bool                    mkdir           = false;
    bool                    rmdir           = false;
    bool                    move            = false;
    bool                    timelapse_space = false;
};

} // namespace GUI
} // namespace Slic3r
