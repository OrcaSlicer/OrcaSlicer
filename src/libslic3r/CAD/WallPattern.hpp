#pragma once

#include <string>
#include <utility>
#include <vector>

#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Dir.hxx>
#include <gp_Pnt.hxx>

namespace Slic3r {

// Anti-warp wall patterns: a straight wall (slab) standing on the bed becomes a sinusoidal wall, or gets recessed
// omega ("balloon") voids alternately from its two faces. Both relieve the stress that lifts a long wall's ends.
// The figures are empirical (ASA, one 0.4 mm nozzle perimeter, 0.2 mm layers); resolve() warns outside them.
//
// Wall frame: x along the length from one end of the picked face, y into the wall from that face, z up from its
// bottom. L, W, H are the wall's length, thickness and height.
namespace WallPattern {

// L3 and R1 are the two tested omega presets; R1 is the softer one.
enum class Style : int { Sine = 0, L3 = 1, R1 = 2 };

struct Params {
    Style  style{Style::L3};
    double base_h{3};        // straight band at the bottom
    double top_h{3};         // straight band at the top
    int    first_side{0};    // omega: 0 = the first void opens on the picked face, 1 = on the opposite one
    bool   corner_start{false}; // the wall meets a corner at x = 0: straight post, taper and mouse ears there
    bool   corner_end{false};   // the same at x = L
    // 0 = derived from the wall and the style.
    double amplitude{0};     // sine
    double wavelength{0};    // sine
    double rx{0}, ry{0};     // omega: ellipse radii
    double mouth{0};         // omega: mouth width
    double depth{0};         // omega: void depth from its face
    double pitch{0};         // omega: distance along x between consecutive voids
    double ramp{3};          // sine: height over which the amplitude goes from 0 to full beside a band
    double post{10};         // corner: straight length next to the corner
    double taper{10};        // corner, sine: length over which the amplitude grows after the post
    double ear_r{8};         // corner: mouse ear radius, 0 = none
    double ear_h{0.2};       // corner: mouse ear height
    // Corner: length of the crossing wall at that end, from the end to the inner corner; the post starts there.
    // with_corners() fills them in from the part.
    double block_start{0}, block_end{0};
};

struct Values {
    double                   amplitude{0}, wavelength{0};                   // sine
    double                   rx{0}, ry{0}, mouth{0}, depth{0}, pitch{0};    // omega
    std::vector<double>      centres;  // omega: x of every void, ascending
    std::vector<std::string> warnings; // inputs outside what was printed and measured
};

// The numbers the pattern is built from. Pure. Throws std::invalid_argument, saying why, on inputs that
// cannot give a printable one-piece wall.
Values resolve(const Params &params, double L, double W, double H);

struct Wall {
    gp_Pnt origin;           // wall frame (0, 0, 0)
    gp_Dir along;            // +x
    gp_Dir inward;           // +y; along ^ inward = +Z
    double L{0}, W{0}, H{0};
    // The body goes on past that end of the wall, or turns there: a corner of the part.
    bool   corner_start{false}, corner_end{false};
    double block_start{0}, block_end{0}; // see Params
};

// The straight wall under the vertical planar face `face` of `body`. At a corner it runs to the outer corner, and
// its frame is the outer face's whichever of the two long faces was picked, so that both give the same pattern.
// Throws std::invalid_argument when there is no full rectangular solid slab there, or the face is not one of its
// long faces.
Wall measure(const TopoDS_Shape &body, const TopoDS_Face &face);

// `params` with the corners `wall` really has added to the ones asked for, and the length of the crossing wall at
// each, past which the post runs.
Params with_corners(const Params &params, const Wall &wall);

// The straight walls of `body` long and thin enough to lift at their ends: length >= 70 mm, thickness <= 14 mm,
// at least 6 times as long as thick, at least 10 mm high. One entry per wall, with one of its two long faces.
std::vector<std::pair<TopoDS_Face, Wall>> long_walls(const TopoDS_Shape &body);

// `body` with the pattern on the wall under `face`; the rest of the body is kept. One valid solid, or throws.
TopoDS_Shape apply(const TopoDS_Shape &body, const TopoDS_Face &face, const Params &params, Values *values = nullptr);

} // namespace WallPattern
} // namespace Slic3r
