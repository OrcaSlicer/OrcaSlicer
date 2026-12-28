#pragma once

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "SelectionClipboard.hpp"

#include <optional>
#include <vector>

namespace Slic3r {

// All positions are in world coordinates. Move the copied group as one footprint.
std::optional<Vec2d> clipboard_paste_center(const Polygon& bed, const Vec2d& start, const Vec2d& size,
                                           const std::vector<BoundingBoxf3>& occupied);

// Resolve overrides against each target's parent before touching the project or its undo stack.
DynamicPrintConfig clipboard_target_config(const ClipboardProcessSettings& settings, ClipboardProcessSettings::Level level,
                                           const ModelConfig& target, const ModelConfig& parent,
                                           const DynamicPrintConfig& global, const t_config_option_keys& part_keys);

} // namespace Slic3r
