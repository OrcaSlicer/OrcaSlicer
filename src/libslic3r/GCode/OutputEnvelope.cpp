#include "OutputEnvelope.hpp"

#include "../Machine.hpp"

namespace Slic3r {

bool OutputEnvelope::writes_estimated_time_in_header() const { return false; }
bool OutputEnvelope::writes_config_block_before_gcode() const { return false; }
bool OutputEnvelope::writes_summary_after_config_block() const { return true; }
const char *OutputEnvelope::layer_z_comment_format() const { return ";Z:%g\n"; }

namespace {

class BambuOutputEnvelope final : public OutputEnvelope
{
public:
    bool writes_estimated_time_in_header() const override { return true; }
    bool writes_config_block_before_gcode() const override { return true; }
    bool writes_summary_after_config_block() const override { return false; }
    const char *layer_z_comment_format() const override { return "; Z_HEIGHT: %g\n"; }
};

} // namespace

const OutputEnvelope &output_envelope(const Machine &machine)
{
    static const OutputEnvelope      standard;
    static const BambuOutputEnvelope bambu;
    return machine.is_bambu() ? static_cast<const OutputEnvelope &>(bambu) : standard;
}

} // namespace Slic3r
