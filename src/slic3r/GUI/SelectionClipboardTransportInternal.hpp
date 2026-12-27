#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>

namespace Slic3r::GUI {

inline constexpr size_t clipboard_metadata_limit = 64U * 1024U;
inline constexpr size_t clipboard_payload_limit = 256U * 1024U * 1024U;
using CachedClipboardPayload = std::function<std::shared_ptr<const std::string>()>;

#ifdef __APPLE__
inline constexpr char clipboard_metadata_format[] = "com.orcaslicer.selection-metadata";
inline constexpr char clipboard_payload_format[] = "com.orcaslicer.selection-payload";

bool publish_mac_clipboard_transfer(const std::string& metadata, CachedClipboardPayload payload);
#else
inline constexpr char clipboard_metadata_format[] = "application/x-orcaslicer-selection-metadata";
inline constexpr char clipboard_payload_format[] = "application/x-orcaslicer-selection-payload";
#endif

} // namespace Slic3r::GUI
