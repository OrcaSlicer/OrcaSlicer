#pragma once

// Wipe and ooze prevention, the per-toolhead move and standby-temperature helpers GCode drives.

#include <string>

#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Polyline.hpp"

namespace Slic3r {

class GCode;

class OozePrevention {
public:
    bool enable;

    OozePrevention() : enable(false) {}
    std::string pre_toolchange(GCode &gcodegen);
    std::string post_toolchange(GCode &gcodegen);

private:
    int _get_temp(const GCode &gcodegen) const;
};

class Wipe {
public:
    bool enable;
    Polyline path;

    // Orca: retraction portions emitted before, during, and after the wipe move.
    struct RetractionValues{
        double retraction_length_before_wipe = 0.;
        double retraction_length_during_wipe = 0.;
        double retraction_length_after_wipe  = 0.;
    };

    Wipe() : enable(false) {}
    bool has_path() const { return !this->path.points.empty(); }
    void reset_path() { this->path = Polyline(); }
    std::string wipe(GCode &gcodegen, double length, bool toolchange = false, bool is_last = false);

    // Orca: calculate the retraction portions that can be emitted at wipe speed.
    RetractionValues calculateWipeRetractionLengths(GCode& gcodegen, bool toolchange);
    // Orca: rebuild the stored path while deduplicating shared path boundaries.
    void update_path(const ExtrusionPaths &paths, bool reverse = false);
};

} // namespace Slic3r
