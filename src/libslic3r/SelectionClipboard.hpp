#pragma once

#include "Model.hpp"
#include "ObjectID.hpp"
#include "PrintConfig.hpp"
#include "Slicing.hpp"

#include <variant>

namespace Slic3r {

struct ClipboardGeometry
{
    enum class Mode { Objects, Parts };

    Mode mode;
    Model model;
    ObjectID local_part_source; // Invalid for clipboard data read from another process.
};

struct ClipboardProcessSettings
{
    enum class Level { Object, Part, HeightRange };

    Level source;
    DynamicPrintConfig config;
};

struct ClipboardHeightRanges
{
    t_layer_config_ranges ranges;
};

using SelectionClipboard = std::variant<std::monostate, ClipboardGeometry, ClipboardProcessSettings, ClipboardHeightRanges>;

} // namespace Slic3r
