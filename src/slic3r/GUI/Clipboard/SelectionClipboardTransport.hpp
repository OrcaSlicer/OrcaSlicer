#pragma once

#include <functional>
#include <optional>
#include <string>

namespace Slic3r::GUI {

using ClipboardPayload = std::function<std::optional<std::string>()>;

// The metadata is small and immediately available. The payload is generated on
// demand and owned by the publishing process.
bool publish_clipboard_transfer(std::string metadata, ClipboardPayload payload);
std::optional<std::string> read_clipboard_transfer_metadata();
std::optional<std::string> read_clipboard_transfer_payload();

} // namespace Slic3r::GUI
