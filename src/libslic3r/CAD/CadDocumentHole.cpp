#include "libslic3r/CAD/CadDocument.hpp"
#include "libslic3r/CAD/CadDocumentInternal.hpp"
#include "libslic3r/I18N.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/CAD/SketchEngine.hpp"
#include <cstddef>
#include <stdexcept>
#include <string>

namespace Slic3r {

int CadDocument::add_hole(double diameter, double depth, bool through,
                          double x, double y, const SketchPlane& plane,
                          const std::string& name)
{
    CadFeature f;
    f.type          = CadFeatureType::Hole;
    f.name          = name;
    f.plane         = plane;
    f.hole_diameter = diameter;
    f.hole_depth    = depth;
    f.hole_through  = through;
    f.hole_x        = x;
    f.hole_y        = y;
    return append_feature(f);
}

// Hole standards: clearance hole, counterbore for a socket head cap screw, countersink for a
// flat head screw. Metric: ISO 273 medium clearance, DIN 974-1 counterbores for ISO 4762 (depth
// = head height + ~0.4 mm), 90° countersinks sized to the ISO 10642 head. Inch: ASME B18.3 /
// B18.6.3 — the counterbore is the head plus 1/32", the countersink is 82°, the angle an inch
// flat head is made with (a 90° seat under an 82° head bears only on its rim).
// Designations are the ones ThreadStandards uses ("1/4-20 UNC"); the bare form without the
// series ("1/4-20") is still accepted, since recipes and scripts were written with it.
struct HoleStdEntry { const char* desig; double clearance; double cbore_d; double cbore_depth;
                      double csink_d; double csink_angle; };
static const HoleStdEntry kHoleStdTable[] = {
    {"M3",           3.4,  6.5,  3.4,  6.7, 90},
    {"M4",           4.5,  8.0,  4.4,  9.0, 90},
    {"M5",           5.5, 10.0,  5.4, 11.3, 90},
    {"M6",           6.6, 11.0,  6.4, 13.4, 90},
    {"M8",           9.0, 15.0,  8.6, 17.9, 90},
    {"M10",         11.0, 18.0, 10.6, 22.4, 90},
    {"#6-32 UNC",    3.7,  6.4,  3.8,  7.1, 82},
    {"#8-32 UNC",    4.5,  7.9,  4.6,  8.4, 82},
    {"#10-24 UNC",   5.1,  9.5,  5.3,  9.8, 82},
    {"1/4-20 UNC",   6.8, 11.1,  6.9, 12.9, 82},
    {"5/16-18 UNC",  8.4, 13.5,  8.6, 16.1, 82},
    {"3/8-16 UNC",  10.1, 15.9, 10.2, 19.4, 82},
};
static const HoleStdEntry* hole_std_lookup(const std::string& desig)
{
    for (const auto& e : kHoleStdTable) {
        const std::string d(e.desig);
        if (d == desig) return &e;
        const size_t sp = d.find(' ');
        if (sp != std::string::npos && d.compare(0, sp, desig) == 0 && desig.size() == sp) return &e;
    }
    return nullptr;
}

int CadDocument::add_hole_styled(double diameter, double depth, bool through,
                                 double x, double y, const SketchPlane& plane, int style,
                                 double cbore_diameter, double cbore_depth,
                                 double csink_diameter, double csink_angle,
                                 const std::string& standard, const std::string& name)
{
    CadFeature f;
    f.type                = CadFeatureType::Hole;
    f.name                = name;
    f.plane               = plane;
    f.hole_diameter       = diameter;
    f.hole_depth          = depth;
    f.hole_through        = through;
    f.hole_x              = x;
    f.hole_y              = y;
    f.hole_style          = style;
    f.hole_cbore_diameter = cbore_diameter;
    f.hole_cbore_depth    = cbore_depth;
    f.hole_csink_diameter = csink_diameter;
    f.hole_csink_angle    = csink_angle;
    f.hole_standard       = standard;
    return append_feature(f);
}

int CadDocument::add_hole_standard(const std::string& designation, int style, bool through,
                                   double depth, double x, double y,
                                   const SketchPlane& plane, const std::string& name)
{
    const HoleStdEntry* e = hole_std_lookup(designation);
    if (e == nullptr)
        throw std::runtime_error(format(_u8L("unknown hole standard \"%1%\""), designation));
    return add_hole_styled(e->clearance, depth, through, x, y, plane, style,
                           e->cbore_d, e->cbore_depth, e->csink_d, e->csink_angle, e->desig, name);
}

int CadDocument::add_thread(double radius, double pitch, double height, double depth,
                            bool internal, double x, double y, const SketchPlane& plane,
                            const std::string& name)
{
    CadFeature f;
    f.type            = CadFeatureType::Thread;
    f.name            = name;
    f.plane           = plane;
    f.thread_radius   = radius;
    f.thread_pitch    = pitch;
    f.thread_height   = height;
    f.thread_depth    = depth;
    f.thread_internal = internal;
    f.thread_x        = x;
    f.thread_y        = y;
    f.thread_major_nominal = true;   // `radius` is the major (nominal) radius
    return append_feature(f);
}

} // namespace Slic3r
