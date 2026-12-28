#pragma once

#include "Config.hpp"
#include "PrintConfig.hpp"
#include "SelectionClipboard.hpp"

namespace Slic3r {

// Resolve overrides against each target's parent before touching the project or its undo stack.
DynamicPrintConfig clipboard_target_config(const ClipboardProcessSettings& settings, ClipboardProcessSettings::Level level,
                                           const ModelConfig& target, const ModelConfig& parent,
                                           const DynamicPrintConfig& global, const t_config_option_keys& part_keys);

} // namespace Slic3r
