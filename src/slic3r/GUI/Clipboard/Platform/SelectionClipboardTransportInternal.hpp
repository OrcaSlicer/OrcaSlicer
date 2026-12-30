#pragma once

#include "slic3r/GUI/Clipboard/Core/ClipboardTransfer.hpp"

#include <string>

namespace Slic3r::GUI {

enum class ClipboardFormatFamily { Mime, Pasteboard };

struct ClipboardFormatNames
{
    const char* metadata;
    const char* payload;
};

constexpr ClipboardFormatNames clipboard_format_names(ClipboardFormatFamily family)
{
    return family == ClipboardFormatFamily::Pasteboard
        ? ClipboardFormatNames{"com.orcaslicer.selection-metadata", "com.orcaslicer.selection-payload"}
        : ClipboardFormatNames{"application/x-orcaslicer-selection-metadata", "application/x-orcaslicer-selection-payload"};
}

#ifdef __APPLE__
inline constexpr auto clipboard_formats = clipboard_format_names(ClipboardFormatFamily::Pasteboard);
bool publish_mac_clipboard_transfer(const std::string& metadata, CachedClipboardPayload payload);
#else
inline constexpr auto clipboard_formats = clipboard_format_names(ClipboardFormatFamily::Mime);
#endif

} // namespace Slic3r::GUI
