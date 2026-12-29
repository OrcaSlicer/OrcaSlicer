#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <boost/filesystem.hpp>
#include "libslic3r/libslic3r.h"
#include <vector>
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include <math.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_approx.hpp>
#include <clipper2/clipper.core.h>
#include <clipper2/clipper.offset.h>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/SVG.hpp"

using namespace Slic3r;

// #define TESTS_EXPORT_SVGS

SCENARIO("Constant offset", "[ClipperUtils]") {
	coord_t s = 1000000;
	GIVEN("20mm box") {
		ExPolygon box20mm;
		box20mm.contour.points = { Vec2crd{ 0, 0 }, Vec2crd{ 20 * s, 0 }, Vec2crd{ 20 * s, 20 * s}, Vec2crd{ 0, 20 * s} };
		std::vector<float> deltas_plus(box20mm.contour.points.size(), 1. * s);
		std::vector<float> deltas_minus(box20mm.contour.points.size(), - 1. * s);
		Polygons output;
		WHEN("Slic3r::offset()") {
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("plus 1mm, miter " << miter << "x") {
					output = Slic3r::offset(box20mm, 1. * s, jtMiter, miter);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("constant_offset_box20mm_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(box20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area is 22^2mm2") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(22. * 22. * s * s));
					}
				}
				DYNAMIC_SECTION("minus 1mm, miter " << miter << "x") {
					output = Slic3r::offset(box20mm, - 1. * s, jtMiter, miter);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("constant_offset_box20mm_minus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(box20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area is 18^2mm2") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(18. * 18. * s * s));
					}
				}
			}
		}
		WHEN("Slic3r::variable_offset_outer/inner") {
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("plus 1mm, miter " << miter << "x") {
					output = Slic3r::variable_offset_outer(box20mm, { deltas_plus }, miter);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("variable_offset_box20mm_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(box20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area is 22^2mm2") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(22. * 22. * s * s));
					}
				}
				DYNAMIC_SECTION("minus 1mm, miter " << miter << "x") {
					output = Slic3r::variable_offset_inner(box20mm, { deltas_minus }, miter);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("variable_offset_box20mm_minus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(box20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area is 18^2mm2") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(18. * 18. * s * s));
					}
				}
			}
		}
	}

	GIVEN("20mm box with 10mm hole") {
		ExPolygon box20mm;
		box20mm.contour.points = { Vec2crd{ 0, 0 }, Vec2crd{ 20 * s, 0 }, Vec2crd{ 20 * s, 20 * s}, Vec2crd{ 0, 20 * s} };
		box20mm.holes.emplace_back(Slic3r::Polygon({ Vec2crd{ 5 * s, 5 * s }, Vec2crd{ 5 * s, 15 * s}, Vec2crd{ 15 * s, 15 * s}, Vec2crd{ 15 * s, 5 * s } }));
		std::vector<float> deltas_plus(box20mm.contour.points.size(), 1. * s);
		std::vector<float> deltas_minus(box20mm.contour.points.size(), -1. * s);
		ExPolygons output;
		SECTION("Slic3r::offset()") {
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("miter " << miter << "x") {
					WHEN("plus 1mm") {
						output = Slic3r::offset_ex(box20mm, 1. * s, jtMiter, miter);
#ifdef TESTS_EXPORT_SVGS
						{
							SVG svg(debug_out_path("constant_offset_box20mm_10mm_hole_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
							svg.draw(box20mm, "blue");
							svg.draw_outline(to_polygons(output), "black", coord_t(scale_(0.01)));
						}
#endif
						THEN("Area is 22^2-8^2 mm2") {
							REQUIRE(output.size() == 1);
							REQUIRE(output.front().area() == Catch::Approx((22. * 22. - 8. * 8.) * s * s));
						}
					}
					WHEN("minus 1mm") {
						output = Slic3r::offset_ex(box20mm, - 1. * s, jtMiter, miter);
#ifdef TESTS_EXPORT_SVGS
						{
							SVG svg(debug_out_path("constant_offset_box20mm_10mm_hole_minus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
							svg.draw(box20mm, "blue");
							svg.draw_outline(to_polygons(output), "black", coord_t(scale_(0.01)));
						}
#endif
						THEN("Area is 18^2-12^2 mm2") {
							REQUIRE(output.size() == 1);
							REQUIRE(output.front().area() == Catch::Approx((18. * 18. - 12. * 12.) * s * s));
						}
					}
				}
			}
		}
		SECTION("Slic3r::variable_offset_outer()") {
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("miter " << miter << "x") {
					WHEN("plus 1mm") {
						output = Slic3r::variable_offset_outer_ex(box20mm, { deltas_plus, deltas_plus }, miter);
#ifdef TESTS_EXPORT_SVGS
						{
							SVG svg(debug_out_path("variable_offset_box20mm_10mm_hole_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
							svg.draw(box20mm, "blue");
							svg.draw_outline(to_polygons(output), "black", coord_t(scale_(0.01)));
						}
#endif
						THEN("Area is 22^2-8^2 mm2") {
							REQUIRE(output.size() == 1);
							REQUIRE(output.front().area() == Catch::Approx((22. * 22. - 8. * 8.) * s * s));
						}
					}
					WHEN("minus 1mm") {
						output = Slic3r::variable_offset_inner_ex(box20mm, { deltas_minus, deltas_minus }, miter);
#ifdef TESTS_EXPORT_SVGS
						{
							SVG svg(debug_out_path("variable_offset_box20mm_10mm_hole_minus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
							svg.draw(box20mm, "blue");
							svg.draw_outline(to_polygons(output), "black", coord_t(scale_(0.01)));
						}
#endif
						THEN("Area is 18^2-12^2 mm2") {
							REQUIRE(output.size() == 1);
							REQUIRE(output.front().area() == Catch::Approx((18. * 18. - 12. * 12.) * s * s));
						}
					}
				}
			}
		}
	}

	GIVEN("20mm right angle triangle") {
		ExPolygon triangle20mm;
		triangle20mm.contour.points = { Vec2crd{ 0, 0 }, Vec2crd{ 20 * s, 0 }, Vec2crd{ 0, 20 * s } };
		Polygons output;
		double offset = 1.;
		// Angle of the sharp corner bisector.
		double angle_bisector = M_PI / 8.;
		// Area tapered by mitering one sharp corner.
		double area_tapered = pow(offset * (1. / sin(angle_bisector) - 1.), 2.) * tan(angle_bisector);
		double l_triangle_side_offsetted = 20. + offset * (1. + 1. / tan(angle_bisector));
		double area_offsetted = (0.5 * l_triangle_side_offsetted * l_triangle_side_offsetted - 2. * area_tapered) * s * s;
		SECTION("Slic3r::offset()") {
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("Outer offset 1mm, miter " << miter << "x") {
					output = Slic3r::offset(triangle20mm, offset * s, jtMiter, 2.0);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("constant_offset_triangle20mm_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(triangle20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area matches") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(area_offsetted));
					}
				}
			}
		}
		SECTION("Slic3r::variable_offset_outer()") {
			std::vector<float> deltas(triangle20mm.contour.points.size(), 1. * s);
			for (double miter : { 2.0, 1.5, 1.2 }) {
				DYNAMIC_SECTION("Outer offset 1mm, miter " << miter << "x") {
					output = Slic3r::variable_offset_outer(triangle20mm, { deltas }, 2.0);
#ifdef TESTS_EXPORT_SVGS
					{
						SVG svg(debug_out_path("variable_offset_triangle20mm_plus1mm_miter%lf.svg", miter).c_str(), get_extents(output));
						svg.draw(triangle20mm, "blue");
						svg.draw_outline(output, "black", coord_t(scale_(0.01)));
					}
#endif
					THEN("Area matches") {
						REQUIRE(output.size() == 1);
						REQUIRE(output.front().area() == Catch::Approx(area_offsetted));
					}
				}
			}
		}
	}
}

static constexpr coord_t s = 1000000;

TEST_CASE("A clockwise polygon offsets as a hole and stays clockwise", "[ClipperUtils]") {
	const Slic3r::Polygon hole({ Vec2crd{ 0, 0 }, Vec2crd{ 0, 10 * s }, Vec2crd{ 10 * s, 10 * s }, Vec2crd{ 10 * s, 0 } });
	REQUIRE(hole.is_clockwise());
	for (const double delta : { 1., -1. }) {
		const Polygons output = Slic3r::offset(hole, float(delta * s), jtMiter, 2.);
		REQUIRE(output.size() == 1);
		CHECK(output.front().is_clockwise());
		const double side = 10. - 2. * delta;
		CHECK(- output.front().area() == Catch::Approx(side * side * s * s));
	}
}

TEST_CASE("A hole on the edge of its contour is still cut out when both are offset", "[ClipperUtils]") {
	// The hole reaches the contour's bounding box, so the two are not offset as one group.
	const Polygons input{
		Slic3r::Polygon({ Vec2crd{ 0, 0 }, Vec2crd{ 20 * s, 0 }, Vec2crd{ 20 * s, 20 * s }, Vec2crd{ 0, 20 * s } }),
		Slic3r::Polygon({ Vec2crd{ 0, 5 * s }, Vec2crd{ 0, 15 * s }, Vec2crd{ 10 * s, 15 * s }, Vec2crd{ 10 * s, 5 * s } }),
	};
	CHECK(area(Slic3r::offset_ex(input, float(1. * s), jtMiter, 2.)) == Catch::Approx((22. * 22. - 8. * 8.) * s * s));
	CHECK(area(Slic3r::offset_ex(input, float(-1. * s), jtMiter, 2.)) == Catch::Approx((18. * 18. - 10. * 12.) * s * s));
}

TEST_CASE("A contour grows beside a clockwise polygon of a larger area", "[ClipperUtils]") {
	// Clipper2 takes the largest path of a group for an outer one. The clockwise square lies in the corner of the L.
	const Polygons input{
		Slic3r::Polygon({ Vec2crd{ 0, 0 }, Vec2crd{ 20 * s, 0 }, Vec2crd{ 20 * s, 1 * s }, Vec2crd{ 1 * s, 1 * s }, Vec2crd{ 1 * s, 20 * s }, Vec2crd{ 0, 20 * s } }),
		Slic3r::Polygon({ Vec2crd{ 5 * s, 5 * s }, Vec2crd{ 5 * s, 15 * s }, Vec2crd{ 15 * s, 15 * s }, Vec2crd{ 15 * s, 5 * s } }),
	};
	CHECK(get_extents(Slic3r::offset_ex(input, float(1 * s), jtMiter, 2.)).size() == Point(22 * s, 22 * s));
}

TEST_CASE("Outlines are offset as one group only with each hole inside the box of a contour", "[ClipperUtils]") {
	const BoundingBox contour(Point(0, 0), Point(20 * s, 20 * s));
	const auto grouped = [&contour](const Point &min, const Point &max) {
		return offset_as_group({ 400., -9. }, { contour, BoundingBox(min, max) });
	};
	CHECK(grouped(Point(1, 1), Point(20 * s - 1, 20 * s - 1)));
	// A hole on any side of the contour's box may lie out of the contour.
	CHECK_FALSE(grouped(Point(0, 1), Point(20 * s - 1, 20 * s - 1)));
	CHECK_FALSE(grouped(Point(1, 1), Point(20 * s, 20 * s - 1)));
	CHECK_FALSE(grouped(Point(1, 0), Point(20 * s - 1, 20 * s - 1)));
	CHECK_FALSE(grouped(Point(1, 1), Point(20 * s - 1, 20 * s)));
	// Clipper2 takes the outline with the largest area for a contour.
	CHECK_FALSE(offset_as_group({ 39., -100. }, { contour, BoundingBox(Point(5 * s, 5 * s), Point(15 * s, 15 * s)) }));
	// An outline without area is neither a hole nor a contour.
	const BoundingBox beside(Point(30 * s, 0), Point(50 * s, 20 * s));
	CHECK(offset_as_group({ 400., 0. }, { contour, beside }));
	CHECK_FALSE(offset_as_group({ 400., 0., -9. }, { contour, beside, BoundingBox(Point(35 * s, 5 * s), Point(38 * s, 8 * s)) }));
	CHECK(offset_as_group({}, {}));
}

TEST_CASE("Outlines with a hole inside a contour are offset by Clipper2 in one go", "[ClipperUtils]") {
	// The slots of a comb close up below as it grows, and a bar crosses them above. Offset one by one, the comb is united
	// first, which rounds the points where its slots close and so turns the edges that the bar crosses.
	Slic3r::Polygon comb({ Point(0, 0), Point(66 * s, 370) });
	for (int i = 5; i >= 0; -- i) {
		const coord_t x = (8 + 10 * i) * s;
		comb.points.emplace_back(x + 2100000 + 12345 * i, 20 * s + 777 * i);
		comb.points.emplace_back(x + 250000 + 101 * i, 5 * s + 311 * i);
		comb.points.emplace_back(x - 250000, 5 * s + 97 * i);
		comb.points.emplace_back(x - 2300000 - 5431 * i, 20 * s - 533 * i);
	}
	comb.points.emplace_back(0, 20 * s);
	const Slic3r::Polygon hole({ Point(2 * s, 1 * s), Point(2 * s, 4 * s), Point(5 * s, 4 * s), Point(5 * s, 1 * s) });
	const Slic3r::Polygon bar({ Point(-2 * s, 14 * s), Point(70 * s, 14300001), Point(70 * s, 15 * s), Point(-2 * s, 14900003) });
	REQUIRE(comb.is_counter_clockwise());
	REQUIRE(hole.is_clockwise());
	REQUIRE(bar.is_counter_clockwise());

	const float delta = 0.5f * s;
	Clipper2Lib::Paths64 paths;
	Polygons apart;
	for (const Slic3r::Polygon &outline : { comb, hole, bar }) {
		Clipper2Lib::Path64 &path = paths.emplace_back();
		for (const Point &point : outline.points)
			path.emplace_back(point.x(), point.y());
		append(apart, Slic3r::offset(outline, delta, jtMiter, 2.));
	}
	Clipper2Lib::ClipperOffset offset(2.);
	offset.AddPaths(paths, Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon);
	Clipper2Lib::Paths64 grown;
	offset.Execute(delta, grown);
	Points one_go;
	for (const Clipper2Lib::Path64 &path : grown)
		for (const Clipper2Lib::Point64 &point : path)
			one_go.emplace_back(point.x, point.y);

	const auto sorted = [](Points points) {
		std::sort(points.begin(), points.end());
		return points;
	};
	REQUIRE(sorted(to_points(union_(apart))) != sorted(one_go));
	CHECK(sorted(to_points(Slic3r::offset(Polygons{ comb, hole, bar }, delta, jtMiter, 2.))) == sorted(one_go));
}

TEST_CASE("An offset finds the outer contour round every hole of a group", "[ClipperUtils]") {
	// Clipper2 drops a hole it finds no outer contour for. ClipperUtils then offsets the paths one by one, so that only
	// Clipper2 itself tells. The holes follow all of the outlines, so the last contour before a hole is seldom its own.
	const auto circle = [](double x, double y, double radius, int vertices, bool ccw) {
		Clipper2Lib::Path64 path;
		for (int k = 0; k < vertices; ++ k) {
			const double angle = (ccw ? 2. : -2.) * PI * k / vertices;
			path.emplace_back(s * (x + radius * std::cos(angle)), s * (y + radius * std::sin(angle)));
		}
		return path;
	};
	Clipper2Lib::Paths64 paths;
	for (const double centre : { 0., 50., 100. })
		paths.push_back(circle(centre, 0., 20., 120, true));
	for (const double centre : { 0., 50., 100. })
		for (int column = -4; column <= 4; ++ column)
			for (int row = -4; row <= 4; ++ row)
				paths.push_back(circle(centre + 3. * column, 3. * row, 0.8, 12, false));
	const bool has_stray = GENERATE(false, true);
	if (has_stray)
		paths.push_back(circle(25., 25., 0.8, 12, false));
	Clipper2Lib::ClipperOffset offset(2.);
	offset.AddPaths(paths, Clipper2Lib::JoinType::Miter, Clipper2Lib::EndType::Polygon);
	Clipper2Lib::Paths64 grown;
	offset.Execute(0.2 * s, grown);
	CHECK(offset.HasStrayPaths() == has_stray);
	CHECK(grown.size() == 3 * (1 + 81));
}
