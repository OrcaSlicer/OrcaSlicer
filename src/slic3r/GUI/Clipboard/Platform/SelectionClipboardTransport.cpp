#include "SelectionClipboardTransport.hpp"
#include "SelectionClipboardTransportInternal.hpp"

#include "slic3r/GUI/Clipboard/Core/ClipboardTransfer.hpp"

#include <cstddef>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/string.h>

namespace Slic3r::GUI {
namespace {

class ClipboardBytes : public wxDataObjectSimple
{
public:
    ClipboardBytes(const char* format, size_t limit, CachedClipboardPayload writer = {})
        : wxDataObjectSimple(wxDataFormat(wxString::FromUTF8(format))),
          m_limit(limit), m_writer(std::move(writer)) {}

    size_t GetDataSize() const override
    {
        const auto bytes = m_writer ? m_writer() : nullptr;
        return bytes ? bytes->size() : 0;
    }

    bool GetDataHere(void* buffer) const override
    {
        const auto bytes = m_writer ? m_writer() : nullptr;
        if (!bytes || bytes->empty() || buffer == nullptr)
            return false;
        std::memcpy(buffer, bytes->data(), bytes->size());
        return true;
    }

    bool SetData(size_t size, const void* buffer) override
    {
        if (size == 0 || size > m_limit || buffer == nullptr)
            return false;
        m_data.emplace(static_cast<const char*>(buffer), size);
        return true;
    }

    std::optional<std::string> take_data() { return std::move(m_data); }

private:
    size_t m_limit;
    CachedClipboardPayload m_writer;
    std::optional<std::string> m_data;
};

std::optional<std::string> read_clipboard_bytes(const char* format, size_t limit)
{
    wxClipboardLocker clipboard;
    if (!clipboard)
        return std::nullopt;
    ClipboardBytes target(format, limit);
    if (!wxTheClipboard->GetData(target))
        return std::nullopt;
    return target.take_data();
}

} // namespace

bool publish_clipboard_transfer(std::string metadata, ClipboardPayload payload)
{
    if (metadata.empty() || metadata.size() > clipboard_metadata_limit || !payload)
        return false;

    auto writer = cache_clipboard_payload(std::move(payload));
#ifdef __APPLE__
    return publish_mac_clipboard_transfer(metadata, std::move(writer));
#else
    wxClipboardLocker clipboard;
    if (!clipboard)
        return false;

    auto bytes = std::make_shared<const std::string>(std::move(metadata));
    auto data = std::make_unique<wxDataObjectComposite>();
    data->Add(new ClipboardBytes(clipboard_formats.metadata, clipboard_metadata_limit, [bytes] { return bytes; }), true);
    data->Add(new ClipboardBytes(clipboard_formats.payload, clipboard_payload_limit, std::move(writer)));
    return wxTheClipboard->SetData(data.release());
#endif
}

std::optional<std::string> read_clipboard_transfer_metadata()
{
    return read_clipboard_bytes(clipboard_formats.metadata, clipboard_metadata_limit);
}

std::optional<std::string> read_clipboard_transfer_payload()
{
    return read_clipboard_bytes(clipboard_formats.payload, clipboard_payload_limit);
}

} // namespace Slic3r::GUI
