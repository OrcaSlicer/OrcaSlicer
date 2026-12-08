#pragma once

#include <optional>
#include <string>

namespace Slic3r::GUI {

// What opened an error dialog. The printer's status error and a failed command or
// upgrade reply share DeviceErrorDialog, but only a status error has the printer's
// current status detail and is acknowledged with system.uiop on dismissal.
enum class DeviceErrorOrigin {
    Command,
    Status,
};

// The text one dialog shows, composed from the catalogue entry and the printer's
// current status detail.
struct ComposedErrorText {
    // UTF-8 text, empty when the entry suppresses the dialog.
    std::string message;
    // True when the catalogue entry deliberately suppresses the dialog and its
    // task-panel text. The caller must not show either.
    bool suppressed{ false };
};

// Compose a dialog's message.
//
// `catalogue_message` is the resolver's result: nullopt means no catalogue has an
// entry for the code, so the message is the unknown-error fallback and always
// carries `full_code`; an empty string means the entry deliberately suppresses
// the dialog. `status_text` is the printer's current status detail and belongs to
// a status error, so it is appended only when `origin` is Status.
ComposedErrorText compose_device_error_text(const std::optional<std::string>& catalogue_message,
                                            const std::string& status_text,
                                            DeviceErrorOrigin origin,
                                            const std::string& full_code);

} // namespace Slic3r::GUI
