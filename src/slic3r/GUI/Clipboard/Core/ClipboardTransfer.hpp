#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace Slic3r {

enum class ClipboardFormatFamily { Mime, Pasteboard };

struct ClipboardFormatNames
{
    const char* metadata;
    const char* payload;
};

// Each backend chooses the family used by its native clipboard.
constexpr ClipboardFormatNames clipboard_format_names(ClipboardFormatFamily family)
{
    return family == ClipboardFormatFamily::Pasteboard
        ? ClipboardFormatNames{"com.orcaslicer.selection-metadata", "com.orcaslicer.selection-payload"}
        : ClipboardFormatNames{"application/x-orcaslicer-selection-metadata", "application/x-orcaslicer-selection-payload"};
}

inline constexpr std::size_t clipboard_metadata_limit = 64U * 1024U;
inline constexpr std::size_t clipboard_payload_limit = 256U * 1024U * 1024U;

using ClipboardPayload = std::function<std::optional<std::string>()>;
using CachedClipboardPayload = std::function<std::shared_ptr<const std::string>()>;

class ClipboardBackend
{
public:
    virtual ~ClipboardBackend() = default;

    // Publish metadata immediately. The backend can retain the writer and request
    // its bytes later, until the clipboard item is replaced.
    virtual bool publish(std::string metadata, CachedClipboardPayload writer) = 0;
    virtual std::optional<std::string> read_metadata() = 0;
    virtual std::optional<std::string> read_payload() = 0;
};

CachedClipboardPayload cache_clipboard_payload(ClipboardPayload payload);
bool publish_clipboard_transfer(ClipboardBackend& backend, std::string metadata, ClipboardPayload payload);

} // namespace Slic3r
