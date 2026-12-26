#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

namespace Slic3r::GUI {

// What opened an error dialog. The printer's status error and a failed command or
// upgrade reply share DeviceErrorDialog, but only a status error carries the
// printer's current status detail.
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

// The most bytes of an OPCP reply reason that are shown as supplemental text.
inline constexpr std::size_t OPCP_REPLY_REASON_MAX_BYTES = 1024;

// Append an OPCP command reply's optional `reason` to `command_text` as plain
// supplemental text. The command text, which already carries the error code and
// catalogue fallback, stays first and unchanged. A missing, non-string, empty or
// unusable reason leaves it unchanged. Invalid UTF-8 and control characters
// become spaces, whitespace is collapsed, and the result is capped at
// OPCP_REPLY_REASON_MAX_BYTES without splitting a UTF-8 character.
//
// A notification uses wxHtmlWindow when the message contains "<tr>" and a
// plain Label otherwise. The Label reads `&` as a mnemonic, while the HTML page
// XML-escapes the whole message. Pass `for_notification` to double the reason's
// ampersands only when the message stays on the Label branch; the command text
// is never changed and the dialog path must leave this false.
std::string append_opcp_reply_reason(const std::string& command_text, const nlohmann::json& reply, bool for_notification = false);

} // namespace Slic3r::GUI
