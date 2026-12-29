#include "SlicingExtension.hpp"

#include "ContinuousFiber.hpp"
#include "Exception.hpp"
#include "ExtrusionEntity.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "I18N.hpp"
#include "LocalesUtils.hpp"
#include "Print.hpp"
#include "PrintBase.hpp"
#include "PrintConfig.hpp"
#include "format.hpp"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Marks a string for translation, which the caller does.
#define L(s) (s)

namespace Slic3r {

std::string SlicingExtension::hidden_option_reason(const std::string &, const ConfigBase &, bool active) const
{
    return active ? std::string() : L("This setting is not used by the selected printer.");
}

StringObjectException SlicingExtension::validate(const Print &, bool) const { return {}; }

void SlicingExtension::after_perimeters(Layer &) const {}

std::string SlicingExtension::gcode_before_first_tool(const Print &, const SlicingExtensionGCodeState &) const { return {}; }

std::string SlicingExtension::layer_gcode(const Print &, const std::vector<SlicingExtensionLayer> &, const SlicingExtensionGCodeState &) const { return {}; }

std::optional<std::string> SlicingExtension::finish_gcode(const Print &, const SlicingExtensionGCodeState &, const std::string &, std::vector<size_t> &) const
{
    return std::nullopt;
}

static std::vector<std::unique_ptr<const SlicingExtension>>& registry()
{
    static std::vector<std::unique_ptr<const SlicingExtension>> extensions = [] {
        std::vector<std::unique_ptr<const SlicingExtension>> built_in;
        built_in.push_back(std::make_unique<FibreSeekExtension>());
        return built_in;
    }();
    return extensions;
}

const std::vector<std::unique_ptr<const SlicingExtension>>& slicing_extensions() { return registry(); }

const SlicingExtension* find_slicing_extension(const std::string &id)
{
    if (id.empty())
        return nullptr;
    const auto &all = registry();
    const auto  it  = std::find_if(all.begin(), all.end(), [&id](const auto &extension) { return extension->id() == id; });
    return it == all.end() ? nullptr : it->get();
}

void register_slicing_extension(std::unique_ptr<const SlicingExtension> extension)
{
    if (extension->id().empty() || find_slicing_extension(extension->id()) != nullptr)
        throw InvalidArgument("The id of a slicing extension is empty or already in use: " + extension->id());
    registry().push_back(std::move(extension));
}

void unregister_slicing_extension(const std::string &id)
{
    auto &all = registry();
    all.erase(std::remove_if(all.begin(), all.end(), [&id](const auto &extension) { return extension->id() == id; }), all.end());
}

StringObjectException validate_slicing_extensions(const Print &print)
{
    const std::string &id = print.config().slicing_extension.value;
    if (!id.empty() && find_slicing_extension(id) == nullptr) {
        StringObjectException err;
        err.opt_key = "slicing_extension";
        // TRN %1% is the identifier of a slicing extension, such as "continuous_fiber".
        err.string  = Slic3r::format(_u8L("The printer needs the slicing extension \"%1%\", which this version of OrcaSlicer does not have."), id);
        return err;
    }
    for (const auto &extension : slicing_extensions())
        if (StringObjectException err = extension->validate(print, extension->id() == id); !err.string.empty())
            return err;
    return {};
}

std::string preview_tags(ExtrusionRole role, double width, double height)
{
    const auto tag = [](GCodeProcessor::ETags tag, const std::string &value) {
        return ";" + GCodeProcessor::reserved_tag(tag, false) + value + "\n";
    };
    return tag(GCodeProcessor::ETags::Role, ExtrusionEntity::role_to_string(role)) +
           tag(GCodeProcessor::ETags::Width, float_to_string_decimal_point(width, 3)) +
           tag(GCodeProcessor::ETags::Height, float_to_string_decimal_point(height, 3));
}

static constexpr std::string_view HIDDEN_LINE = ";EXTENSION|";

std::string hide_extension_gcode(const std::string &gcode)
{
    std::string out;
    for (size_t begin = 0; begin < gcode.size();) {
        const size_t end = std::min(gcode.find('\n', begin), gcode.size());
        out += HIDDEN_LINE;
        // Keep tags in the hidden lines from being recognized as well.
        if (gcode[begin] == ';') {
            out += '#';
            ++begin;
        }
        out.append(gcode, begin, end - begin);
        out += '\n';
        begin = end + 1;
    }
    return out;
}

// The F word of a G0 to G3 line, or an empty string.
static std::string move_feedrate(std::string_view line)
{
    line = line.substr(0, line.find(';'));
    const size_t begin = line.find_first_not_of(" \t");
    if (begin == std::string_view::npos || line.size() < begin + 2 || line[begin] != 'G' || line[begin + 1] < '0' || line[begin + 1] > '3' ||
        (line.size() > begin + 2 && line[begin + 2] != ' ' && line[begin + 2] != '\t'))
        return {};
    const size_t f = line.find('F', begin + 2);
    if (f == std::string_view::npos)
        return {};
    return std::string(line.substr(f + 1, line.find_first_not_of("0123456789.", f + 1) - f - 1));
}

std::string reveal_extension_gcode(std::string gcode)
{
    if (gcode.find(HIDDEN_LINE) == std::string::npos)
        return gcode;
    std::string out, feedrate;
    bool        hidden_before = false;
    for (size_t begin = 0; begin < gcode.size();) {
        const size_t end    = std::min(gcode.find('\n', begin), gcode.size());
        std::string  line   = gcode.substr(begin, end - begin);
        begin               = end + 1;
        const bool   hidden = line.compare(0, HIDDEN_LINE.size(), HIDDEN_LINE) == 0;
        if (hidden_before && !hidden && !feedrate.empty())
            out += "G1 F" + feedrate + "\n";
        hidden_before = hidden;
        if (hidden) {
            line.erase(0, HIDDEN_LINE.size());
            if (!line.empty() && line.front() == '#')
                line.front() = ';';
        } else if (std::string f = move_feedrate(line); !f.empty())
            feedrate = std::move(f);
        out += line + "\n";
    }
    if (hidden_before && !feedrate.empty())
        out += "G1 F" + feedrate + "\n";
    return out;
}

} // namespace Slic3r
