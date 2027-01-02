#include "ClipboardTransfer.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace Slic3r {

CachedClipboardPayload cache_clipboard_payload(ClipboardPayload payload)
{
    struct State {
        std::once_flag once;
        std::shared_ptr<const std::string> bytes;
    };
    auto state = std::make_shared<State>();
    return [state, producer = std::move(payload)]() mutable {
        std::call_once(state->once, [&] {
            try {
                auto data = producer();
                if (data && !data->empty() && data->size() <= clipboard_payload_limit)
                    state->bytes = std::make_shared<const std::string>(std::move(*data));
            } catch (...) {
                // A clipboard request is made through a native callback.
            }
            producer = {};
        });
        return state->bytes;
    };
}

bool publish_clipboard_transfer(ClipboardBackend& backend, std::string metadata, ClipboardPayload payload)
{
    if (metadata.empty() || metadata.size() > clipboard_metadata_limit || !payload)
        return false;

    return backend.publish(std::move(metadata), cache_clipboard_payload(std::move(payload)));
}

} // namespace Slic3r
