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

} // namespace Slic3r
