#include "Machine.hpp"

#include "Config.hpp"

#include <boost/algorithm/string/predicate.hpp>

namespace Slic3r {

Machine Machine::resolve(const ConfigBase &config)
{
    const auto *model = dynamic_cast<const ConfigOptionString *>(config.option("printer_model"));
    return from_bambu_flag(model != nullptr && boost::starts_with(model->value, "Bambu Lab"));
}

} // namespace Slic3r
