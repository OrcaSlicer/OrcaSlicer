#pragma once

#include "PrintBase.hpp"
#include "SlicingExtension.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {

// Prints loops of continuous fiber inside the plastic walls, with a composite head that has its own tool.
// The planning, the strands and the settings are common to such printers. The macros and the dialect of a printer, and the
// check of the finished file, come with the class derived for it.
class ContinuousFiberExtension : public SlicingExtension
{
public:
    std::vector<std::string> option_keys() const override;
    std::string              hidden_option_reason(const std::string &opt_key, const ConfigBase &config, bool active) const override;
    StringObjectException    validate(const Print &print, bool active) const override;
    void                     after_perimeters(Layer &layer) const override;
    std::string              gcode_before_first_tool(const Print &print, const SlicingExtensionGCodeState &state) const override;
    std::string layer_gcode(const Print &print, const std::vector<SlicingExtensionLayer> &layers, const SlicingExtensionGCodeState &state) const override;

protected:
    ContinuousFiberExtension(int fiber_tool, int plastic_tool) : m_fiber_tool(fiber_tool), m_plastic_tool(plastic_tool) {}

    static bool has_fiber(const Print &print);

private:
    // Numbers of the T commands.
    const int m_fiber_tool;
    const int m_plastic_tool;
};

// The FibreSeeker 3.
class FibreSeekExtension final : public ContinuousFiberExtension
{
public:
    FibreSeekExtension();

    std::string id() const override { return "fibreseek"; }
    // Rewrites the file into the dialect of the printer and refuses it if the fiber breaks one of the rules of check_fiber_gcode().
    std::optional<std::string> finish_gcode(const Print &print, const SlicingExtensionGCodeState &state, const std::string &gcode,
                                            std::vector<size_t> &new_lines) const override;
};

} // namespace Slic3r
