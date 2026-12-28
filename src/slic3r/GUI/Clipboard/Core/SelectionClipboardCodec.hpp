#pragma once

#include "SelectionClipboard.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace Slic3r {

// The bytes are independent of a project's lifetime and the sender's object IDs.
std::optional<std::string> encode_selection_clipboard(const SelectionClipboard& selection);
std::optional<SelectionClipboard> decode_selection_clipboard(std::string_view bytes);

} // namespace Slic3r
