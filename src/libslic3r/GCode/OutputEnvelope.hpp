#pragma once

namespace Slic3r {

struct Machine;

// Where a machine's G-code reader expects the blocks of the file, and how it marks a layer's height.
// The defaults answer for the standard layout.
class OutputEnvelope
{
public:
    virtual ~OutputEnvelope() = default;

    // Whether the header carries the estimated print time placeholder.
    virtual bool writes_estimated_time_in_header() const;
    // Whether the config block follows the header rather than the end of the file.
    virtual bool writes_config_block_before_gcode() const;
    // Whether the filament and cost summary follows the config block at the end of the file.
    virtual bool writes_summary_after_config_block() const;
    // The printf format of the comment that gives a layer's Z.
    virtual const char *layer_z_comment_format() const;
};

const OutputEnvelope &output_envelope(const Machine &machine);

} // namespace Slic3r
