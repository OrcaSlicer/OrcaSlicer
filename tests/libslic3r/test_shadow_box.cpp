#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/NSVGUtils.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ShadowBox.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

ExPolygon square(double x0, double y0, double x1, double y1)
{
    return ExPolygon(Polygon({Point(scaled(x0), scaled(y0)), Point(scaled(x1), scaled(y0)), Point(scaled(x1), scaled(y1)),
                              Point(scaled(x0), scaled(y1))}));
}

// A picture given straight in room wall millimetres: a 2 m frame centred on the axis, cast at 2 m wide.
ShadowBox::Picture wall_picture(ExPolygons shapes)
{
    ShadowBox::Picture picture;
    picture.shapes = std::move(shapes);
    picture.frame  = BoundingBox(Point(scaled(-1000.), scaled(-1000.)), Point(scaled(1000.), scaled(1000.)));
    return picture;
}

ShadowBox::Params box_params()
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Box;
    p.target        = ShadowBox::Target::Front;
    p.layout        = ShadowBox::Layout::Assembled;
    p.follow_rays   = false;
    p.tie_width     = 0.;
    p.width         = 80.;
    p.height        = 80.;
    p.depth         = 60.;
    p.thickness     = 2.;
    p.rim           = 3.;
    p.light_height  = 15.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.back_plate    = false;
    return p;
}

} // namespace

TEST_CASE("A plate carries the picture shrunk by the light to plate over light to wall distance", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 80.;
    p.thickness     = 2.;
    p.rim           = 3.;
    p.light_height  = 50.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.follow_rays   = false;
    p.tie_width     = 0.;

    // 160 mm square on the wall, a tenth of that on the plate: 16 x 16 mm, inside the rim.
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-80., -80., 80., 80.)}), p);

    const double rim_area    = 80. * 80. - 74. * 74.;
    const double shadow_area = 16. * 16.;
    CHECK_THAT(its_volume(result.lamp), WithinRel((rim_area + shadow_area) * p.thickness, 1e-3));
    // The square touches nothing, so it would drop out of the plate.
    CHECK(result.loose_pieces == 1);
}

TEST_CASE("A shadow above the axis is cut into the top wall where the light ray crosses it", "[ShadowBox]")
{
    const ShadowBox::Params p = box_params();

    // A square on the wall, u in [-s, s] and v in [V - s, V + s]. On the +Y wall (inner face at
    // h = height / 2) the ray to (u, v) crosses at height light + h * D / v, so the cut-out's area is
    // the integral of the map's Jacobian h^2 D / v^3: 2 s * h^2 D / 2 * (1 / (V - s)^2 - 1 / (V + s)^2).
    const double s = 50., V = 600., h = 40., D = p.wall_distance;
    const double area = 2. * s * h * h * D / 2. * (1. / ((V - s) * (V - s)) - 1. / ((V + s) * (V + s)));

    const double empty = its_volume(ShadowBox::generate(wall_picture({}), p).lamp);
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-s, V - s, s, V + s)}), p);

    CHECK_THAT(its_volume(result.lamp) - empty, WithinRel(area * p.thickness, 1e-2));
    CHECK(result.loose_pieces == 1);
}

TEST_CASE("A shadow reaching the box opening's projection is held by the rim", "[ShadowBox]")
{
    const ShadowBox::Params p = box_params();
    // A bar from the middle of the picture up past the opening's shadow: on the wall it starts inside
    // the lit opening, so on the +Y wall it runs into the rim along the opening edge.
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-30., 0., 30., 900.)}), p);
    CHECK(result.loose_pieces == 0);
}

TEST_CASE("The assembled box stands from the bed to its depth and the flat layout lies one panel thick", "[ShadowBox]")
{
    ShadowBox::Params p = box_params();
    p.back_plate        = true;
    const ShadowBox::Picture picture = wall_picture({square(-300., -300., 300., 300.)});

    const BoundingBoxf3 assembled = TriangleMesh(ShadowBox::generate(picture, p).lamp).bounding_box();
    CHECK_THAT(assembled.min.z(), WithinAbs(0., 1e-4));
    CHECK_THAT(assembled.max.z(), WithinAbs(p.depth, 1e-4));

    p.layout                    = ShadowBox::Layout::Flat;
    const ShadowBox::Result flat = ShadowBox::generate(picture, p);
    CHECK(its_volume(flat.lamp) > 0.f);
    const BoundingBoxf3 flat_box = TriangleMesh(flat.lamp).bounding_box();
    CHECK_THAT(flat_box.min.z(), WithinAbs(0., 1e-4));
    CHECK_THAT(flat_box.max.z(), WithinAbs(p.thickness, 1e-4));
}

namespace {

// A lamp on the wall: 80 x 80 mm inside, walls 40 mm tall, the light 50 mm out. A point of a wall at
// height z shades the room wall L / (L - z) times as far from the axis as the wall stands.
ShadowBox::Params around_params()
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Box;
    p.target        = ShadowBox::Target::Around;
    p.layout        = ShadowBox::Layout::Assembled;
    p.width         = 80.;
    p.height        = 80.;
    p.depth         = 40.;
    p.thickness     = 2.;
    p.rim           = 1.;
    p.light_height  = 50.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.tie_width     = 0.;
    p.relief        = 0.;
    return p;
}

double area_mm2(const ExPolygons &shapes)
{
    double sum = 0.;
    for (const ExPolygon &shape : shapes)
        sum += shape.area();
    return sum * SCALING_FACTOR * SCALING_FACTOR;
}

} // namespace

TEST_CASE("A lamp on the wall throws the picture's shadow onto the wall around it", "[ShadowBox]")
{
    const ShadowBox::Params p = GENERATE(around_params(), [] {
        ShadowBox::Params straight = around_params();
        straight.follow_rays       = false;
        return straight;
    }());

    // The walls shade from 40 mm to 40 * 50 / 10 = 200 mm from the axis; this square lies within, above.
    const ExPolygon         square_on_wall = square(-20., 90., 20., 130.);
    const ShadowBox::Result result         = ShadowBox::generate(wall_picture({square_on_wall}), p);

    // Around the square the shadow is the square, whatever the walls' feet shade nearer the lamp.
    const ExPolygons window = {square(-40., 70., 40., 150.)};
    CHECK_THAT(area_mm2(intersection_ex(result.preview.shadow, window)), WithinRel(40. * 40., 1e-3));
    CHECK_THAT(area_mm2(diff_ex(ExPolygons{square_on_wall}, result.preview.shadow)), WithinAbs(0., 1.));
    // It hangs in the wall above the solid foot.
    CHECK(result.loose_pieces == 1);
}

TEST_CASE("The middle of the picture is raised on the back plate of a lamp on the wall", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.light_hole        = 0.;
    const ShadowBox::Picture picture = wall_picture({square(10., 10., 30., 30.)});

    const double flat = its_volume(ShadowBox::generate(picture, p).lamp);
    p.relief          = 0.5;
    const ShadowBox::Result result = ShadowBox::generate(picture, p);

    CHECK_THAT(its_volume(result.lamp) - flat, WithinRel(20. * 20. * 0.5, 1e-3));
    // The plate is a part of its own, to take another colour.
    CHECK_THAT(its_volume(result.base), WithinRel(80. * 80. * p.thickness, 1e-3));
    // Lit all around its picture.
    CHECK_THAT(area_mm2(intersection_ex(result.preview.bright, ExPolygons{square(-40., -40., 40., 40.)})),
               WithinRel(80. * 80. - 20. * 20., 1e-3));
}

TEST_CASE("Flat panels join by tabs through slots in the back plate", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.layout            = ShadowBox::Layout::Flat;
    p.light_hole        = 0.;
    p.joint_clearance   = 0.2;
    p.hanger            = false;

    const ShadowBox::Result result = ShadowBox::generate(wall_picture({}), p);
    // The plate reaches under the 2 mm walls and a 2 mm lip past them. Each wall has two tabs
    // 0.4 * 40 = 16 mm long, and a slot is a tab's section with the clearance all around.
    const double plate = 88. * 88., slot = (16. + 0.4) * (2. + 0.4);
    CHECK_THAT(its_volume(result.base), WithinRel((plate - 8. * slot) * p.thickness, 1e-3));
    // The walls lie flat, a panel thick.
    CHECK_THAT(TriangleMesh(result.lamp).bounding_box().max.z(), WithinAbs(p.thickness, 1e-4));
}

TEST_CASE("The tabs of flat panels come out behind the back plate as feet that hold it off the wall", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.layout            = ShadowBox::Layout::Flat;
    p.light_hole        = 0.;
    p.hanger            = false;
    p.wall_gap          = 0.;
    const ShadowBox::Result flush = ShadowBox::generate(wall_picture({}), p);
    p.wall_gap = 5.;
    const ShadowBox::Result raised = ShadowBox::generate(wall_picture({}), p);

    // Eight tabs 0.4 * 40 = 16 mm wide, each 5 mm longer.
    CHECK_THAT(its_volume(raised.lamp) - its_volume(flush.lamp), WithinRel(8. * 16. * 5. * p.thickness, 1e-3));
    // The room wall is 5 mm farther from the light: rays over the 40 mm wall tops land at
    // 40 * (50 + 5) / (50 - 40) = 220 mm from the axis, and not at 200.
    CHECK_THAT(ShadowBox::shadow_reach(p).max.x(), WithinRel(220., 1e-6));

    // With room behind it, the plate gets a keyhole for a nail.
    p.hanger = true;
    const ShadowBox::Result hung = ShadowBox::generate(wall_picture({}), p);
    CHECK(its_volume(hung.base) < its_volume(raised.base) - 30. * p.thickness);
}

TEST_CASE("A lamp on the wall comes with a holder that puts a round LED at the light's height", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.light_hole        = 6.;
    p.led_diameter      = 5.;
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({}), p);

    // As it prints: the cap on the bed, the tube's foot on top. The LED's cap stands 1 mm past the
    // light and is 1.6 mm thick, and the tube reaches down to the bottom of the back plate.
    const BoundingBoxf3 box = TriangleMesh(result.holder).bounding_box();
    CHECK_THAT(box.size().z(), WithinAbs(p.light_height + 1. + 1.6, 1e-3));
    // The cap that hides the LED from the room is the widest part, 22 mm across.
    CHECK_THAT(box.size().x(), WithinAbs(22., 0.05));
    // Beside the lamp, not in it.
    CHECK(box.max.x() < TriangleMesh(result.lamp).bounding_box().min.x());

    // No holder without a hole wide enough for its tube, and none for a box that faces a wall.
    p.light_hole = 3.;
    CHECK(ShadowBox::generate(wall_picture({}), p).holder.vertices.empty());
    CHECK(ShadowBox::generate(wall_picture({}), box_params()).holder.vertices.empty());
}

TEST_CASE("Walls cut straight meet at the corners without sharing material", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.follow_rays       = false;
    p.back_plate        = false;
    // Solid walls: with no rim asked for and nothing to cast, only what the picture shades is material.
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-5000., -5000., 5000., 5000.)}), p);

    // A 2 mm ring around the 80 x 80 mm inside, 40 mm tall: the corners counted once.
    CHECK_THAT(its_volume(result.lamp), WithinRel((84. * 84. - 80. * 80.) * p.depth, 1e-3));
}

TEST_CASE("Cuts that follow the rays widen through the plate by the light's distances to its two sides", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 80.;
    p.thickness     = 5.;
    p.rim           = 3.;
    p.light_height  = 50.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.tie_width     = 0.;
    p.follow_rays   = true;

    // The shadow is 16 x 16 mm facing the light and 55 / 50 times that on the far side, a frustum between.
    const double            empty  = its_volume(ShadowBox::generate(wall_picture({}), p).lamp);
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-80., -80., 80., 80.)}), p);
    const double near = 16. * 16., k = 55. / 50.;
    CHECK_THAT(its_volume(result.lamp) - empty, WithinRel(p.thickness / 3. * near * (1. + k + k * k), 1e-3));
}

TEST_CASE("A loose piece is tied to the rim", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 80.;
    p.rim           = 3.;
    p.light_height  = 50.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.tie_width     = 1.;

    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-80., -80., 80., 80.)}), p);
    CHECK(result.ties == 1);
    CHECK(result.loose_pieces == 0);
}

TEST_CASE("A wall facing the lamp shows the picture the right way round", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 80.;
    p.rim           = 0.;
    p.light_height  = 50.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 0.;
    p.tie_width     = 0.;
    p.follow_rays   = false;

    // Without a rim the plate is the shadow alone. A square on the right of the picture: seen from
    // behind the light, the wall's right is at -X.
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(100., -50., 200., 50.)}), p);
    CHECK(TriangleMesh(result.lamp).bounding_box().max.x() < 0.);
    CHECK_THAT(unscaled(get_extents(result.preview.shadow).center().x()), WithinAbs(150., 1e-3));
}

TEST_CASE("Rasterizing covers the pixels inside a shape", "[ShadowBox]")
{
    // The left half of a 10 x 10 mm view, on 4 x 2 pixels.
    const ShadowBox::GrayImage image = ShadowBox::rasterize({square(0., 0., 5., 10.)},
                                                            BoundingBoxf(Vec2d(0., 0.), Vec2d(10., 10.)), 4, 2);
    REQUIRE(image.pixels.size() == 8);
    CHECK(image.pixels[0] == 255);
    CHECK(image.pixels[1] == 255);
    CHECK(image.pixels[2] == 0);
    CHECK(image.pixels[7] == 0);
}

TEST_CASE("Fitting the picture to a plate fills the plate inside its rim", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 60.;
    p.rim           = 5.;
    p.light_height  = 50.;
    p.wall_distance = 500.;

    // A 200 x 100 frame is wider than the 70 x 50 room inside the rim: width decides, 70 mm on the
    // plate, ten times that on the wall.
    ShadowBox::Picture picture;
    picture.shapes = {square(0., 0., 10., 10.)};
    picture.frame  = BoundingBox(Point(0, 0), Point(scaled(200.), scaled(100.)));
    CHECK_THAT(ShadowBox::fit_picture_width(picture, p), WithinRel(700., 1e-9));
}

TEST_CASE("Tracing a raster finds the dark pixels with y pointing up", "[ShadowBox]")
{
    // 20 x 10 white image with a black block in columns 2..7, rows 1..4 (row 0 at the top).
    ShadowBox::GrayImage image;
    image.width  = 20;
    image.height = 10;
    image.pixels.assign(image.width * image.height, 255);
    for (size_t r = 1; r <= 4; ++r)
        for (size_t c = 2; c <= 7; ++c)
            image.pixels[r * image.width + c] = 0;

    const ShadowBox::Picture picture = ShadowBox::picture_from_raster(image, 128, false);
    REQUIRE(picture.shapes.size() == 1);
    CHECK(picture.frame.size() == Point(scaled(20.), scaled(10.)));

    const BoundingBox bb     = get_extents(picture.shapes);
    const Vec2d       centre = unscaled(bb.center());
    // One pixel is a millimetre; the block's middle is at column 5 and, flipped, 10 - 3 = 7 up.
    CHECK_THAT(centre.x(), WithinAbs(5., 1.));
    CHECK_THAT(centre.y(), WithinAbs(7., 1.));

    // Inverted, the white surround is what casts shadow.
    const ShadowBox::Picture inverted = ShadowBox::picture_from_raster(image, 128, true);
    REQUIRE_FALSE(inverted.shapes.empty());
    CHECK(inverted.shapes.front().holes.size() == 1);
}

TEST_CASE("An SVG's dark shapes cast shadow where they lie on the page, less what light shapes cover", "[ShadowBox]")
{
    // A 100 x 50 mm page: a black block in its right half, a white square drawn over the block's middle.
    const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg" width="100mm" height="50mm" viewBox="0 0 100 50">
        <rect x="60" y="10" width="30" height="20" fill="black"/>
        <rect x="70" y="15" width="10" height="10" fill="#ffffff"/>
        <circle cx="20" cy="40" r="5" fill="black"/>
    </svg>)";
    const NSVGimage_ptr image = nsvgParse(svg);
    REQUIRE(image);
    const ShadowBox::Picture picture = ShadowBox::picture_from_svg(*image);

    CHECK_THAT(unscaled<double>(picture.frame.size().x()), WithinRel(100., 1e-3));
    CHECK_THAT(unscaled<double>(picture.frame.size().y()), WithinRel(50., 1e-3));
    // A circle counts as any other shape, whichever way round its outline runs.
    const ExPolygons left = {square(0., -50., 50., 0.)}, right = {square(50., -50., 100., 0.)};
    CHECK_THAT(area_mm2(intersection_ex(picture.shapes, left)), WithinRel(PI * 5. * 5., 1e-2));
    CHECK_THAT(area_mm2(intersection_ex(picture.shapes, right)), WithinRel(30. * 20. - 10. * 10., 1e-2));
    // The block's middle is 25 mm right of the page's and 5 mm above it, y up.
    const Vec2d from_middle = unscaled(Point(get_extents(intersection_ex(picture.shapes, right)).center() - picture.frame.center()));
    CHECK_THAT(from_middle.x(), WithinAbs(25., 0.1));
    CHECK_THAT(from_middle.y(), WithinAbs(5., 0.1));
}

TEST_CASE("An SVG's strokes cast shadow as wide as they are drawn, along curves and straight lines", "[ShadowBox]")
{
    // A ring of radius 20 drawn 4 mm wide on the left, a 30 mm line drawn 2 mm wide on the right.
    const std::string svg = R"(<svg xmlns="http://www.w3.org/2000/svg" width="100mm" height="50mm" viewBox="0 0 100 50">
        <circle cx="25" cy="25" r="20" fill="none" stroke="black" stroke-width="4"/>
        <line x1="60" y1="25" x2="90" y2="25" stroke="black" stroke-width="2"/>
    </svg>)";
    const NSVGimage_ptr image = nsvgParse(svg);
    REQUIRE(image);
    const ShadowBox::Picture picture = ShadowBox::picture_from_svg(*image);

    const ExPolygons left = {square(0., -50., 50., 0.)}, right = {square(50., -50., 100., 0.)};
    CHECK_THAT(area_mm2(intersection_ex(picture.shapes, left)), WithinRel(2. * PI * 20. * 4., 1e-2));
    CHECK_THAT(area_mm2(intersection_ex(picture.shapes, right)), WithinRel(30. * 2., 1e-2));
    // The ring stays open in the middle, where it is drawn on the page.
    const ExPolygons middle = {square(15., -35., 35., -15.)};
    CHECK(intersection_ex(picture.shapes, middle).empty());
}

TEST_CASE("A design written as text reads back as the same lamp", "[ShadowBox]")
{
    ShadowBox::Design design;
    design.picture_name          = "a tree; \"old\" <1>.svg";
    design.raster                = true;
    design.threshold             = 90;
    design.invert                = true;
    design.picture               = wall_picture({square(-20., 90., 20., 130.)});
    design.picture.shapes.front().holes.emplace_back(square(-5., 100., 5., 110.).contour);
    design.picture.shapes.front().holes.back().reverse();
    design.params                = around_params();
    design.params.layout         = ShadowBox::Layout::Flat;
    design.params.picture_offset = Vec2d(3.5, -7.25);
    design.params.wall_gap       = 6.5;
    design.params.hanger         = false;

    const std::string text = ShadowBox::design_to_text(design);
    // It goes into an XML attribute and through the undo stack as it is.
    CHECK(text.find_first_of("\"<>&\n") == std::string::npos);
    const std::optional<ShadowBox::Design> read = ShadowBox::design_from_text(text);
    REQUIRE(read.has_value());
    CHECK(read->picture_name == design.picture_name);
    CHECK(read->threshold == 90);
    CHECK(read->invert);
    CHECK(read->picture.frame.min == design.picture.frame.min);
    CHECK(read->picture.frame.max == design.picture.frame.max);
    CHECK_THAT(area_mm2(read->picture.shapes), WithinRel(40. * 40. - 10. * 10., 1e-6));
    CHECK_THAT(read->params.picture_offset.y(), WithinAbs(-7.25, 1e-9));
    // The lamp made from it is the lamp made from the original.
    CHECK(ShadowBox::design_to_text(*read) == text);
    CHECK_THAT(double(its_volume(ShadowBox::generate(read->picture, read->params).lamp)),
               WithinRel(double(its_volume(ShadowBox::generate(design.picture, design.params).lamp)), 1e-6));

    // Text that is not a design gives none, and a setting a later version adds is passed by.
    CHECK_FALSE(ShadowBox::design_from_text("back-plate").has_value());
    CHECK_FALSE(ShadowBox::design_from_text("").has_value());
    const std::optional<ShadowBox::Design> later = ShadowBox::design_from_text(text + "glow=3;");
    REQUIRE(later.has_value());
    CHECK_THAT(later->params.wall_gap, WithinAbs(6.5, 1e-9));
}

TEST_CASE("Text from a project file that is no sound design gives none or a lamp within bounds", "[ShadowBox]")
{
    // A ring far out of any picture's reach, and a frame turned inside out.
    CHECK_FALSE(ShadowBox::design_from_text("shadow-lamp 1;ring=c 0 0 999999999999 0 0 5;").has_value());
    CHECK_FALSE(ShadowBox::design_from_text("shadow-lamp 1;frame=10 10 0 0;").has_value());

    // Sizes no lamp has are brought to what one can have, and what is left over is passed by: a hole
    // before any outline, a ring cut short, a name with a broken escape.
    const std::optional<ShadowBox::Design> read = ShadowBox::design_from_text(
        "shadow-lamp 1;name=a%zzb%00c;width=1e300;min_feature=1e9;threshold=1e12;shape=77;ring=h 0 0 5 0 5 5;ring=c 0 0 5;"
        "frame=0 0 1000 1000;ring=c 0 0 1000 0 1000 1000;");
    REQUIRE(read.has_value());
    CHECK(read->picture_name == "a%zzbc");
    CHECK_THAT(read->params.width, WithinAbs(1000., 1e-9));
    CHECK_THAT(read->params.min_feature, WithinAbs(10., 1e-9));
    CHECK(read->threshold == 254);
    CHECK(read->params.shape == ShadowBox::Shape::Box);
    REQUIRE(read->picture.shapes.size() == 1);
    CHECK(read->picture.shapes.front().holes.empty());
    // And the lamp it describes can be made.
    CHECK(its_volume(ShadowBox::generate(read->picture, read->params).lamp) > 0.f);
}

TEST_CASE("The keyhole keeps clear of the hole for the light on a short plate", "[ShadowBox]")
{
    ShadowBox::Params p = around_params();
    p.layout            = ShadowBox::Layout::Flat;
    p.light_hole        = 6.;
    p.led_holder        = false;
    p.wall_gap          = 5.;
    // 30 mm tall: the keyhole would start 15 - 4 - 4 - 6 - 4 = -3 mm from the middle, inside the hole.
    p.height = 30.;
    p.hanger = true;
    const float with = its_volume(ShadowBox::generate(wall_picture({}), p).base);
    p.hanger = false;
    const float without = its_volume(ShadowBox::generate(wall_picture({}), p).base);
    CHECK_THAT(double(with), WithinRel(double(without), 1e-6));
}

TEST_CASE("A line too thin to print is fattened towards the smallest detail", "[ShadowBox]")
{
    ShadowBox::Params p;
    p.shape         = ShadowBox::Shape::Plate;
    p.width         = 80.;
    p.height        = 80.;
    p.rim           = 3.;
    p.light_height  = 50.;
    p.wall_distance = 500.;
    p.picture_width = 2000.;
    p.min_feature   = 1.;
    p.tie_width     = 0.;

    // A line 2 mm wide on the wall, 0.2 mm on the plate, from rim to rim. It is kept, 0.6 mm wider:
    // 8 mm on the wall.
    const ShadowBox::Result result = ShadowBox::generate(wall_picture({square(-1000., -1., 1000., 1.)}), p);
    const ExPolygons        window = {square(-100., -50., 100., 50.)};
    CHECK_THAT(area_mm2(intersection_ex(result.preview.shadow, window)), WithinRel(200. * 8., 0.02));
}
