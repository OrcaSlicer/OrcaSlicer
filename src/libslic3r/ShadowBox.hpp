#pragma once

#include "BoundingBox.hpp"
#include "ExPolygon.hpp"
#include "Point.hpp"
#include "admesh/stl.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct NSVGimage;

// Shadow projection box: a lamp whose walls are cut so that a point light inside throws a picture
// onto a wall.
//
// Everything is worked out in the optical frame: the light sits on the +Z axis and the room wall is a
// plane perpendicular to that axis, either the one the lamp hangs on (behind the light, the picture
// spreads around the lamp) or one facing it. Every panel of the lamp is a flat plate. Central
// projection from a point between two planes is a projective map, so straight edges of the picture
// stay straight on a panel and a polygon maps exactly by mapping its vertices: the material of a panel
// is the part of it whose projection lands on a dark part of the picture.
namespace Slic3r::ShadowBox {

// The picture to cast. Filled shapes throw shadow, coordinates are scaled with y pointing up.
struct Picture
{
    ExPolygons  shapes;
    // The whole picture with its blank margins, which sets the scale and the centre.
    BoundingBox frame;

    bool empty() const { return shapes.empty() || !frame.defined; }
};

// An 8-bit grayscale raster, row 0 at the top, 0 is black.
struct GrayImage
{
    size_t               width{0};
    size_t               height{0};
    std::vector<uint8_t> pixels; // width * height values, row by row
};

// Traces the pixels darker than threshold (or lighter, when invert is set). One pixel is 1 mm.
Picture picture_from_raster(const GrayImage &image, uint8_t threshold, bool invert);
// The dark fills and strokes of the SVG cast shadow, and light ones drawn over them take it away. The
// image is one parsed in millimetres at dpi, as nsvgParseFromFile() does by default.
Picture picture_from_svg(const NSVGimage &image, double dpi = 96.);

enum class Shape : uint8_t {
    Box,   // four walls around the light and a back plate behind it
    Plate, // a single plate between the light and a wall facing it
};

// Where a box throws the picture.
enum class Target : uint8_t {
    Around, // onto the wall the lamp hangs on: the light stands in front of the walls, which shade the
            // wall around the lamp, and the middle of the picture is raised on the back plate
    Front,  // onto a wall facing the lamp, through the walls and the open front
};

enum class Layout : uint8_t {
    Assembled, // the box in one piece, walls printed upright: shapes that hang in them need supports
    Flat,      // every panel lies flat on the bed and prints without supports; tabs at the foot of the
               // walls go into slots in the back plate
};

struct Params
{
    Shape  shape{Shape::Box};
    Target target{Target::Around};
    Layout layout{Layout::Flat};
    double width{80.};         // inside of the box, or the plate
    double height{80.};        // inside of the box, or the plate
    double depth{40.};         // box: length of the walls, from the bottom of the back plate
    double thickness{1.6};     // of every panel
    double rim{2.};            // solid border holding the cut-outs: along every panel edge, or for
                               // Target::Around only along the foot of the walls
    double light_height{60.};  // box: from the bottom of the back plate to the light; plate: light to plate
    double wall_distance{500.}; // from the light to a wall facing the lamp
    double picture_width{400.}; // width of the picture frame on the room wall
    Vec2d  picture_offset{Vec2d::Zero()}; // centre of the picture on the room wall, right and up
    bool   back_plate{true};
    double light_hole{6.};     // diameter of the hole in the back plate, 0 for none
    bool   front_plate{false}; // Target::Front: a plate for the opening, carrying the middle of the picture
    double relief{0.6};        // Target::Around: how far the picture stands out of the back plate, 0 for none
    double min_feature{0.8};   // lines thinner than this are thickened to it and narrower gaps closed, 0 keeps everything
    bool   follow_rays{true};  // cut along the light rays, so a thick wall does not narrow what passes
    double tie_width{0.8};     // bars that hold loose pieces to the rest, 0 leaves them loose
    double joint_clearance{0.15}; // Layout::Flat: play around each tab in its slot
    double wall_gap{4.};       // Target::Around, Layout::Flat: how far the wall tabs come out behind the back
                               // plate as feet, which keeps the plate that far off the room wall
    bool   hanger{true};       // a keyhole in the back plate to hang it by, where wall_gap leaves room for a nail's head
    bool   led_holder{true};   // Target::Around: a holder for the light, which stands in the hole of the back plate
    double led_diameter{5.};   // of the round LED the holder takes
};

// What the lamp does to the room wall, as someone facing that wall sees it (mm, y up).
struct Preview
{
    BoundingBoxf view;   // the part of the wall worth showing
    ExPolygons   bright; // lit, scaled coordinates; for Target::Around the back plate around its picture too
    ExPolygons   shadow; // thrown by the panels
    BoundingBoxf lamp;   // Target::Around: the lamp itself on the wall
    double       light_distance{0.}; // Target::Around: from the light to the room wall
};

struct Result
{
    indexed_triangle_set lamp; // walls, front plate and the raised picture
    indexed_triangle_set base; // the back plate, apart when it can take a colour of its own (Target::Around)
    indexed_triangle_set holder; // what holds the light in front of a lamp on the wall, as it prints
    // Pieces of shadow that touch neither the rim nor anything else: they would fall out.
    size_t  loose_pieces{0};
    size_t  ties{0}; // bars added to hold such pieces
    Preview preview;
};

Result generate(const Picture &picture, const Params &params);

// What a lamp was made from. It is kept with the lamp, as text on its walls' part, so that the lamp can
// be edited again after an undo, in a copy, and in a project opened later.
struct Design
{
    std::string picture_name;
    bool        raster{false}; // the picture was traced from pixels, as threshold and invert say
    int         threshold{128};
    bool        invert{false};
    Picture     picture;
    Params      params;
};

// A design as one line of text without quotes or angle brackets, and back. Outlines keep a micrometre.
// Text that is not a design gives none.
std::string           design_to_text(const Design &design);
std::optional<Design> design_from_text(const std::string &text);

// The picture width at which the picture frame fills what the lamp can show: the plate inside its rim,
// the wall around the lamp as far as the walls shade it, or, for a wall facing a box, the walls from a
// third of the way between the light and the opening (two thirds with a front plate, which carries the
// middle of the picture).
double fit_picture_width(const Picture &picture, const Params &params);

// The rectangle that light leaving through the open front of a box lights on the wall facing it (mm).
// Undefined for a plate, a box with a front plate and Target::Around.
BoundingBoxf opening_on_wall(const Params &params);

// Target::Around: how far around the lamp the walls can shade the wall (mm). Undefined otherwise.
BoundingBoxf shadow_reach(const Params &params);

// The inside of polygons as a width x height raster of view, 255 inside, anti-aliased, row 0 at the top.
GrayImage rasterize(const ExPolygons &polygons, const BoundingBoxf &view, size_t width, size_t height);

} // namespace Slic3r::ShadowBox
