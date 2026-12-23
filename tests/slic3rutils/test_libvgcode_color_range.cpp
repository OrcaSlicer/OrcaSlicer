// The colour ranges of libvgcode's graded views: the stops of each scale and the colours at them, the Overhang view's
// colours and settings that need no loaded G-code, and the moves left in view when its supports are hidden and shown.
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

#include "libvgcode/include/ColorRange.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/include/Viewer.hpp"
#include "libvgcode/src/Layers.hpp"
#include "libvgcode/src/ViewRange.hpp"
#include "libvgcode/src/ViewerImpl.hpp"

using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;
using libvgcode::Color;
using libvgcode::ColorRange;
using libvgcode::EColorRangeType;
using libvgcode::EViewType;
using libvgcode::Interval;
using libvgcode::Layers;
using libvgcode::Palette;
using libvgcode::PathVertex;
using libvgcode::ViewerImpl;
using libvgcode::ViewRange;

namespace {

// ColorRange::update() is private: ViewerImpl fills the ranges once G-code is loaded, which takes an OpenGL context.
// The names in an explicit instantiation are not access checked, so RangeUpdater can take its address and define
// update_range() around it.
void update_range(ColorRange &range, float value);

template<void (ColorRange::*Update)(float)> struct RangeUpdater
{
    friend void update_range(ColorRange &range, float value) { (range.*Update)(value); }
};
template struct RangeUpdater<&ColorRange::update>;

// Loading G-code takes an OpenGL context too, but the moves a viewer leaves in view follow from its vertices, layers
// and settings alone, so the same way in fills the first two.
std::vector<PathVertex> &vertices_of(ViewerImpl &viewer);
Layers &layers_of(ViewerImpl &viewer);
ViewRange &view_range_of(ViewerImpl &viewer);

template<std::vector<PathVertex> ViewerImpl::*VerticesPtr, Layers ViewerImpl::*LayersPtr,
         ViewRange ViewerImpl::*RangePtr>
struct ViewerState
{
    friend std::vector<PathVertex> &vertices_of(ViewerImpl &viewer) { return viewer.*VerticesPtr; }
    friend Layers &layers_of(ViewerImpl &viewer) { return viewer.*LayersPtr; }
    friend ViewRange &view_range_of(ViewerImpl &viewer) { return viewer.*RangePtr; }
};
template struct ViewerState<&ViewerImpl::m_vertices, &ViewerImpl::m_layers, &ViewerImpl::m_view_range>;

// Gives `viewer` two layers, each three wall moves between two moves like `ends` at either end, and shows them all.
void show_two_layers(ViewerImpl &viewer, const PathVertex &ends, bool top_layer_only)
{
    PathVertex wall;
    wall.type = libvgcode::EMoveType::Extrude;
    wall.role = libvgcode::EGCodeExtrusionRole::Perimeter;
    for (uint32_t layer = 0; layer < 2; ++layer)
        for (PathVertex move : {ends, ends, wall, wall, wall, ends, ends}) {
            move.layer_id = layer;
            layers_of(viewer).update(move, uint32_t(vertices_of(viewer).size()));
            vertices_of(viewer).push_back(move);
        }
    layers_of(viewer).set_view_range(0, 1);
    // The toggle puts both ends of the visible range at the ends of the enabled one.
    viewer.toggle_top_layer_only_view_range();
    if (!top_layer_only)
        viewer.toggle_top_layer_only_view_range();
}

// A way to take moves out of the view and bring them back.
struct Hiding
{
    const char *name;
    libvgcode::EMoveType hidden_type;
    void (*prepare)(ViewerImpl &);
    void (*hide)(ViewerImpl &);
    void (*show)(ViewerImpl &);
};

// A range of the given type and palette over `values`, all distinct, as ViewerImpl builds it from the G-code.
ColorRange range_of(EColorRangeType type, std::initializer_list<float> values,
                    const Palette &palette = libvgcode::DEFAULT_RANGES_COLORS)
{
    ColorRange range(type);
    range.set_palette(palette);
    for (const float value : values)
        update_range(range, value);
    return range;
}

// Colours channel by channel. Interpolating truncates each channel, so a value a hair below a stop may lose one.
void check_color(const Color &actual, const Color &expected)
{
    for (size_t channel = 0; channel < actual.size(); ++channel)
        CHECK_THAT(double(actual[channel]), WithinAbs(double(expected[channel]), 1.0));
}

} // namespace

// LogarithmicWithZero grades by log(1 + x), so a range from zero, which a plain logarithm cannot take, still gives
// small values more colours. Its legend stops and its colours agree: stop i of n reads (1 + top)^(i / n) - 1 and takes
// the palette's colour i. The ends are kept exact rather than recomputed through the logarithm.
TEST_CASE("A zero-based logarithmic range spaces its stops by the logarithm of one more than the value", "[Libvgcode]")
{
    // the Overhang view's ranges: 0 to 90 degrees and 0 to 100 %
    const float top = GENERATE(90.0f, 100.0f);
    const ColorRange range = range_of(EColorRangeType::LogarithmicWithZero, {0.0f, 0.5f * top, top});
    const Palette &palette = range.get_palette();
    const std::vector<float> values = range.get_values();
    REQUIRE(palette.size() == 11);
    REQUIRE(values.size() == palette.size());
    CHECK_THAT(values.front(), WithinAbs(0.0, 1e-6));
    CHECK_THAT(values.back(), WithinAbs(top, 1e-6));
    const double steps = double(palette.size() - 1);
    for (size_t i = 0; i < values.size(); ++i) {
        INFO("stop " << i);
        CHECK_THAT(values[i], WithinRel(std::pow(1.0 + top, double(i) / steps) - 1.0, 1e-5));
        check_color(range.get_color_at(values[i]), palette[i]);
    }
    // the middle stop is sqrt(1 + top) - 1: 8.54 of 90 degrees, 9.05 of 100 %, where a linear range has 45 and 50
    CHECK_THAT(values[5], WithinAbs(std::sqrt(1.0 + top) - 1.0, 1e-3));
}

// The Overhang view's scale toggle retypes its ranges in place: the bounds the G-code gave and a palette the user
// chose stay, and switching back gives the linear stops again.
TEST_CASE("Changing a range's type keeps its bounds and palette", "[Libvgcode]")
{
    const Palette palette{{0, 0, 255}, {0, 255, 0}, {255, 0, 0}};
    ColorRange range = range_of(EColorRangeType::Linear, {0.0f, 50.0f, 100.0f}, palette);
    range.set_type(EColorRangeType::LogarithmicWithZero);
    CHECK(range.get_type() == EColorRangeType::LogarithmicWithZero);
    CHECK_THAT(range.get_range()[0], WithinAbs(0.0, 1e-6));
    CHECK_THAT(range.get_range()[1], WithinAbs(100.0, 1e-6));
    CHECK(range.get_palette() == palette);
    // three colours, two steps: the middle stop is sqrt(101) - 1
    std::vector<float> values = range.get_values();
    REQUIRE(values.size() == 3);
    CHECK_THAT(values[1], WithinRel(std::sqrt(101.0) - 1.0, 1e-5));
    check_color(range.get_color_at(values[1]), palette[1]);

    range.set_type(EColorRangeType::Linear);
    values = range.get_values();
    REQUIRE(values.size() == 3);
    CHECK_THAT(values[0], WithinAbs(0.0, 1e-6));
    CHECK_THAT(values[1], WithinAbs(50.0, 1e-6));
    CHECK_THAT(values[2], WithinAbs(100.0, 1e-6));
    CHECK(range.get_palette() == palette);
}

// The zero-based type is the Overhang view's alone: a linear range and Layer Time's logarithmic one keep their stops,
// and the viewer keeps one range of each type for Layer Time.
TEST_CASE("Linear and layer time logarithmic ranges keep their stops", "[Libvgcode]")
{
    const std::vector<float> linear = range_of(EColorRangeType::Linear, {0.0f, 45.0f, 90.0f}).get_values();
    REQUIRE(linear.size() == 11);
    for (size_t i = 0; i < linear.size(); ++i) {
        INFO("stop " << i);
        CHECK_THAT(linear[i], WithinAbs(9.0 * double(i), 1e-4));
    }
    // ten steps over two decades: stop i reads 10^(i / 5)
    const std::vector<float> logarithmic = range_of(EColorRangeType::Logarithmic, {1.0f, 10.0f, 100.0f}).get_values();
    REQUIRE(logarithmic.size() == 11);
    for (size_t i = 0; i < logarithmic.size(); ++i) {
        INFO("stop " << i);
        CHECK_THAT(logarithmic[i], WithinRel(std::pow(10.0, double(i) / 5.0), 1e-5));
    }
    // no OpenGL call is reached before init(), so a viewer needs no context to show its settings
    const libvgcode::Viewer viewer;
    CHECK(viewer.get_color_range(EViewType::LayerTimeLinear).get_type() == EColorRangeType::Linear);
    CHECK(viewer.get_color_range(EViewType::LayerTimeLogarithmic).get_type() == EColorRangeType::Logarithmic);
}

// The Overhang view greys a line without data, such as a support, in either unit and on either scale, and leaves a
// travel the travel colour, even one without data.
TEST_CASE("The overhang view greys lines without data and keeps the travel colour", "[Libvgcode][Overhang][Regression]")
{
    const bool percentage  = GENERATE(false, true);
    const bool logarithmic = GENERATE(false, true);
    libvgcode::Viewer viewer;
    viewer.set_view_type(EViewType::Overhang);
    viewer.set_overhang_percentage(percentage);
    viewer.set_overhang_logarithmic(logarithmic);

    libvgcode::PathVertex support;
    support.type                = libvgcode::EMoveType::Extrude;
    support.role                = libvgcode::EGCodeExtrusionRole::SupportMaterial;
    support.overhang_percentage = -1.0f;
    CHECK(viewer.get_vertex_color(support) == libvgcode::NO_OVERHANG_COLOR);

    libvgcode::PathVertex travel;
    travel.type                = libvgcode::EMoveType::Travel;
    travel.overhang_percentage = -1.0f;
    const Color &travel_color = viewer.get_option_color(libvgcode::EOptionType::Travels);
    REQUIRE(travel_color != libvgcode::NO_OVERHANG_COLOR);
    CHECK(viewer.get_vertex_color(travel) == travel_color);
}

TEST_CASE("Hide supports only filters the Overhang view", "[Libvgcode][Overhang][Regression]")
{
    using Role = libvgcode::EGCodeExtrusionRole;
    using View = libvgcode::EViewType;
    libvgcode::Viewer viewer;
    viewer.set_view_type(View::Overhang);
    CHECK_FALSE(viewer.hides_overhang_supports());
    CHECK(viewer.is_extrusion_role_drawn(Role::SupportMaterial));
    CHECK(viewer.is_extrusion_role_drawn(Role::SupportMaterialInterface));
    viewer.set_hide_overhang_supports(true);
    CHECK_FALSE(viewer.is_extrusion_role_drawn(Role::SupportMaterial));
    CHECK_FALSE(viewer.is_extrusion_role_drawn(Role::SupportMaterialInterface));
    CHECK_FALSE(viewer.is_extrusion_role_drawn(Role::SupportTransition));
    CHECK(viewer.is_extrusion_role_drawn(Role::Skirt));
    CHECK(viewer.is_extrusion_role_drawn(Role::Perimeter));
    viewer.set_view_type(View::FeatureType);
    CHECK(viewer.is_extrusion_role_drawn(Role::SupportMaterial));
    CHECK(viewer.is_extrusion_role_drawn(Role::SupportMaterialInterface));
    viewer.toggle_extrusion_role_visibility(Role::SupportMaterialInterface);
    viewer.set_view_type(View::Overhang);
    CHECK_FALSE(viewer.is_extrusion_role_drawn(Role::SupportMaterial));
    viewer.set_hide_overhang_supports(false);
    CHECK(viewer.is_extrusion_role_drawn(Role::SupportMaterial));
    CHECK_FALSE(viewer.is_extrusion_role_drawn(Role::SupportMaterialInterface));
}

// The MCP server shows or hides a legend row by flipping its visibility when that differs from the request. The Hide
// supports filter must not turn such a request around: the wrong state would then stay in every other view.
TEST_CASE("Hide supports leaves the visibility that a role's toggle flips", "[Libvgcode][Overhang][Regression]")
{
    using Role = libvgcode::EGCodeExtrusionRole;
    const bool show = GENERATE(false, true);
    const bool shown_before = GENERATE(false, true);
    CAPTURE(show, shown_before);
    libvgcode::Viewer viewer;
    if (!shown_before)
        viewer.toggle_extrusion_role_visibility(Role::SupportMaterial);
    viewer.set_view_type(EViewType::Overhang);
    viewer.set_hide_overhang_supports(true);
    CHECK(viewer.is_extrusion_role_visible(Role::SupportMaterial) == shown_before);

    if (viewer.is_extrusion_role_visible(Role::SupportMaterial) != show)
        viewer.toggle_extrusion_role_visibility(Role::SupportMaterial);
    CHECK(viewer.is_extrusion_role_visible(Role::SupportMaterial) == show);
    viewer.set_view_type(EViewType::Speed);
    CHECK(viewer.is_extrusion_role_visible(Role::SupportMaterial) == show);
}

// The moves slider stands at the end of a layer until the user moves it. Hiding the moves a layer ends with takes it
// back to the last move drawn. When they are shown again it has to follow them, or they stay out of the view with their
// legend row on. The start of the range has no handle at all to bring back the moves a layer starts with.
TEST_CASE("Moves shown again at the ends of the view are drawn again", "[Libvgcode][Overhang][Regression]")
{
    using Role = libvgcode::EGCodeExtrusionRole;
    using Option = libvgcode::EOptionType;
    const Hiding hiding = GENERATE(values<Hiding>({
        {"Hide supports", libvgcode::EMoveType::Extrude,
            [](ViewerImpl &viewer) { viewer.set_view_type(EViewType::Overhang); },
            [](ViewerImpl &viewer) { viewer.set_hide_overhang_supports(true); },
            [](ViewerImpl &viewer) { viewer.set_hide_overhang_supports(false); }},
        {"the Overhang view with Hide supports on", libvgcode::EMoveType::Extrude,
            [](ViewerImpl &viewer) { viewer.set_hide_overhang_supports(true); },
            [](ViewerImpl &viewer) { viewer.set_view_type(EViewType::Overhang); },
            [](ViewerImpl &viewer) { viewer.set_view_type(EViewType::Speed); }},
        {"the legend row of a feature type", libvgcode::EMoveType::Extrude,
            [](ViewerImpl &) {},
            [](ViewerImpl &viewer) { viewer.toggle_extrusion_role_visibility(Role::SupportMaterial); },
            [](ViewerImpl &viewer) { viewer.toggle_extrusion_role_visibility(Role::SupportMaterial); }},
        {"the legend row of travels", libvgcode::EMoveType::Travel,
            // Travels start hidden.
            [](ViewerImpl &viewer) { viewer.toggle_option_visibility(Option::Travels); },
            [](ViewerImpl &viewer) { viewer.toggle_option_visibility(Option::Travels); },
            [](ViewerImpl &viewer) { viewer.toggle_option_visibility(Option::Travels); }},
    }));
    const bool top_layer_only = GENERATE(false, true);
    const bool slider_at_end = GENERATE(true, false);
    CAPTURE(hiding.name, top_layer_only, slider_at_end);

    ViewerImpl viewer;
    hiding.prepare(viewer);
    PathVertex ends;
    ends.type = hiding.hidden_type;
    ends.role = Role::SupportMaterial;
    show_two_layers(viewer, ends, top_layer_only);
    const Interval shown = viewer.get_view_enabled_range();
    REQUIRE(viewer.get_view_visible_range() == shown);
    // Otherwise on the second of the top layer's three wall moves, which stays drawn throughout.
    const size_t slider = slider_at_end ? shown[1] : vertices_of(viewer).size() - 4;
    view_range_of(viewer).set_visible(shown[0], slider);

    hiding.hide(viewer);
    const Interval left = viewer.get_view_enabled_range();
    REQUIRE(left[0] > shown[0]);
    REQUIRE(left[1] < shown[1]);
    CHECK(viewer.get_view_visible_range() == Interval{left[0], slider_at_end ? left[1] : slider});

    hiding.show(viewer);
    REQUIRE(viewer.get_view_enabled_range() == shown);
    CHECK(viewer.get_view_visible_range() == Interval{shown[0], slider});
}

// With only supports on the layers shown, hiding them leaves nothing in view.
TEST_CASE("A layer of supports alone is drawn again after Hide supports", "[Libvgcode][Overhang][Regression]")
{
    ViewerImpl viewer;
    viewer.set_view_type(EViewType::Overhang);
    PathVertex support;
    support.type = libvgcode::EMoveType::Extrude;
    support.role = libvgcode::EGCodeExtrusionRole::SupportMaterial;
    show_two_layers(viewer, support, false);
    for (PathVertex &vertex : vertices_of(viewer))
        if (vertex.layer_id == 1)
            vertex.role = support.role;
    viewer.set_layers_view_range(1, 1);
    const Interval shown = viewer.get_view_enabled_range();
    REQUIRE(shown[1] > shown[0]);
    view_range_of(viewer).set_visible(shown);

    viewer.set_hide_overhang_supports(true);
    REQUIRE(viewer.get_view_enabled_range() == Interval{0, 0});
    viewer.set_hide_overhang_supports(false);
    CHECK(viewer.get_view_enabled_range() == shown);
    CHECK(viewer.get_view_visible_range() == shown);
}

// One toggle sets the scale of both overhang units and one palette colours both, so switching units keeps what the
// legend shows. Layer Time's ranges keep their own types.
TEST_CASE("The overhang scale and palette apply to both units", "[Libvgcode][Overhang][Regression]")
{
    libvgcode::Viewer viewer;
    // the angle is the default unit
    REQUIRE_FALSE(viewer.is_overhang_percentage());
    CHECK(viewer.get_color_range(EViewType::Overhang).get_type() == EColorRangeType::Linear);

    viewer.set_overhang_logarithmic(true);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_type() == EColorRangeType::LogarithmicWithZero);
    viewer.set_overhang_percentage(true);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_type() == EColorRangeType::LogarithmicWithZero);
    CHECK(viewer.get_color_range(EViewType::LayerTimeLinear).get_type() == EColorRangeType::Linear);
    CHECK(viewer.get_color_range(EViewType::LayerTimeLogarithmic).get_type() == EColorRangeType::Logarithmic);

    viewer.set_overhang_logarithmic(false);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_type() == EColorRangeType::Linear);
    viewer.set_overhang_percentage(false);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_type() == EColorRangeType::Linear);

    const Palette palette{{0, 0, 255}, {255, 0, 0}};
    viewer.set_color_range_palette(EViewType::Overhang, palette);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_palette() == palette);
    viewer.set_overhang_percentage(true);
    CHECK(viewer.get_color_range(EViewType::Overhang).get_palette() == palette);
}
