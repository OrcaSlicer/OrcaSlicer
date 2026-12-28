#pragma once

#include "slic3r/GUI/Clipboard/Core/ClipboardTransfer.hpp"

#include <string>

namespace Slic3r::GUI {

#ifdef __APPLE__
inline constexpr auto clipboard_formats = clipboard_format_names(ClipboardFormatFamily::Pasteboard);
bool publish_mac_clipboard_transfer(const std::string& metadata, CachedClipboardPayload payload);
#else
inline constexpr auto clipboard_formats = clipboard_format_names(ClipboardFormatFamily::Mime);
#endif

} // namespace Slic3r::GUI
