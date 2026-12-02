#include "BambuDialect.hpp"

#include "FirmwareDialect.hpp"
#include "../PrintConfig.hpp"

#include <cstddef>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace Slic3r {

namespace {

// Bambu's overrides on whichever flavor the printer preset sets. Every command it does not override
// forwards to that flavor's dialect.
class BambuDialect : public FirmwareDialect
{
public:
    explicit BambuDialect(const FirmwareDialect &base) : m_base(base) {}

    std::string set_pressure_advance(double pa, int /*tool*/) const override
    {
        // SoftFever: set L1000 to use linear model
        std::ostringstream gcode;
        gcode << "M900 K" << std::setprecision(4) << pa << " L1000 M10 ; Override pressure advance value\n";
        return gcode.str();
    }
    std::string set_power_loss_recovery(bool enable) const override { return std::string("M1003 S") + (enable ? "1" : "0"); }

private:
    [[maybe_unused]] const FirmwareDialect &m_base;
};

} // namespace

const FirmwareDialect &bambu_dialect(GCodeFlavor flavor)
{
    static const std::vector<BambuDialect> dialects = [] {
        std::vector<BambuDialect> out;
        out.reserve(size_t(gcfNoExtrusion) + 1);
        for (size_t i = 0; i <= size_t(gcfNoExtrusion); ++i)
            out.emplace_back(firmware_dialect(GCodeFlavor(i)));
        return out;
    }();
    // A flavor past the last one known here gets no Bambu commands rather than reading past the table.
    return size_t(flavor) < dialects.size() ? dialects[size_t(flavor)] : firmware_dialect(flavor);
}

} // namespace Slic3r
