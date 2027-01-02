#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libvgcode/include/GCodeInputData.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/include/Viewer.hpp"
#include "slic3r/GUI/GCodeViewer.hpp"
#include "slic3r/GUI/LibVGCode/LibVGCodeWrapper.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

TEST_CASE("Overhang preview selection round trips through saved preferences", "[GCodeViewer][Overhang][Regression]")
{
    using Slic3r::GUI::GCodeViewer;
    const std::string name = GCodeViewer::view_type_to_config_name(libvgcode::EViewType::Overhang);
    REQUIRE(name == "overhang");

    libvgcode::EViewType restored = libvgcode::EViewType::FeatureType;
    REQUIRE(GCodeViewer::view_type_from_config_name(name, restored));
    CHECK(restored == libvgcode::EViewType::Overhang);
}

// The linear and logarithmic layer time views are one entry of the legend's menu and of the "Default view type"
// preference; the scale is an option of its legend.
TEST_CASE("The view menu and the default view preference offer one layer time view", "[GCodeViewer][Regression]")
{
    using Slic3r::GUI::GCodeViewer;
    using libvgcode::EViewType;
    const std::vector<EViewType> menu = GCodeViewer::view_type_menu(false);
    CHECK(std::count(menu.begin(), menu.end(), EViewType::LayerTime) == 1);
    const auto choices = GCodeViewer::default_view_type_choices();
    CHECK(std::count_if(choices.begin(), choices.end(),
                        [](const auto &choice) { return choice.second.rfind("Layer Time", 0) == 0; }) == 1);

    REQUIRE(GCodeViewer::view_type_to_config_name(EViewType::LayerTime) == "layer_time");
    EViewType restored = EViewType::FeatureType;
    REQUIRE(GCodeViewer::view_type_from_config_name("layer_time", restored));
    CHECK(restored == EViewType::LayerTime);
}

// The actual speeds and flows are an option of the Speed and the Flow view, which are one entry each of the legend's
// menu and of the "Default view type" preference. MCP's view_set still names the actual values as views of their own.
TEST_CASE("The view menu and the default view preference offer one speed and one flow view", "[GCodeViewer][Regression]")
{
    using Slic3r::GUI::GCodeViewer;
    using libvgcode::EViewType;
    struct Case { EViewType requested, actual; const char *name, *actual_name; };
    const std::vector<EViewType> menu = GCodeViewer::view_type_menu(false);
    const auto choices = GCodeViewer::default_view_type_choices();
    const auto choice_count = [&choices](const std::string &name) {
        return std::count_if(choices.begin(), choices.end(),
                             [&name](const auto &choice) { return choice.first == name; });
    };
    const std::array<Case, 2> tests{{{EViewType::Speed, EViewType::ActualSpeed, "speed", "actual_speed"},
                                     {EViewType::VolumetricFlowRate, EViewType::ActualVolumetricFlowRate,
                                      "volumetric_flow_rate", "actual_volumetric_flow_rate"}}};
    for (const Case &test : tests) {
        CAPTURE(test.name);
        CHECK(std::count(menu.begin(), menu.end(), test.requested) == 1);
        CHECK(std::count(menu.begin(), menu.end(), test.actual) == 0);
        CHECK(choice_count(test.name) == 1);
        CHECK(choice_count(test.actual_name) == 0);
        CHECK(GCodeViewer::menu_view_type(test.requested) == test.requested);
        CHECK(GCodeViewer::menu_view_type(test.actual) == test.requested);

        CHECK(GCodeViewer::view_type_to_config_name(test.actual) == test.actual_name);
        EViewType restored = EViewType::FeatureType;
        REQUIRE(GCodeViewer::view_type_from_config_name(test.actual_name, restored));
        CHECK(restored == test.actual);
    }
    for (const EViewType type : menu)
        CHECK(GCodeViewer::menu_view_type(type) == type);
}

// Picking Speed or Flow opens the values its "Show actual values" option was left on, off at first. Each view has its
// own option, and a view without one opens as it is and saves nothing.
TEST_CASE("The speed and the flow view each remember whether they show actual values", "[GCodeViewer][Regression]")
{
    using Slic3r::GUI::GCodeViewer;
    using libvgcode::EViewType;
    Slic3r::AppConfig config;
    const auto check_opened = [&config](EViewType speed, EViewType flow) {
        CHECK(GCodeViewer::saved_view_type(EViewType::Speed, config) == speed);
        CHECK(GCodeViewer::saved_view_type(EViewType::VolumetricFlowRate, config) == flow);
        CHECK(GCodeViewer::saved_view_type(EViewType::FanSpeed, config) == EViewType::FanSpeed);
    };
    check_opened(EViewType::Speed, EViewType::VolumetricFlowRate);
    GCodeViewer::save_actual_values_option(EViewType::ActualSpeed, config);
    check_opened(EViewType::ActualSpeed, EViewType::VolumetricFlowRate);
    GCodeViewer::save_actual_values_option(EViewType::ActualVolumetricFlowRate, config);
    GCodeViewer::save_actual_values_option(EViewType::Speed, config);
    check_opened(EViewType::Speed, EViewType::ActualVolumetricFlowRate);
    GCodeViewer::save_actual_values_option(EViewType::FanSpeed, config);
    check_opened(EViewType::Speed, EViewType::ActualVolumetricFlowRate);
}

// The menu offers the Overhang view only for G-code with overhang metadata. Without it, the fallback the preview
// applies to a saved or selected view turns Overhang into Line Type and keeps every other view. Applying that view to
// the renderer, which keeps the line types the user hid, needs an OpenGL context and is not tested here.
TEST_CASE("The view menu offers the Overhang view only with overhang metadata and falls back to Line Type without it",
          "[GCodeViewer][Overhang][Regression]")
{
    using Slic3r::GUI::GCodeViewer;
    using libvgcode::EViewType;
    for (const bool metadata : {false, true}) {
        CAPTURE(metadata);
        const std::vector<EViewType> menu = GCodeViewer::view_type_menu(metadata);
        CHECK((std::find(menu.begin(), menu.end(), EViewType::Overhang) != menu.end()) == metadata);
        REQUIRE(std::find(menu.begin(), menu.end(), EViewType::FeatureType) != menu.end());
        for (const EViewType type : menu)
            CHECK(GCodeViewer::available_view_type(type, metadata) == type);
    }
    CHECK(GCodeViewer::available_view_type(EViewType::Overhang, false) == EViewType::FeatureType);
}

// Guard values are part of the preview conversion contract. Walls convert their whole contour offset, which may pass
// a full bead, and read horizontal only at the cap; other lines are measured up to a full bead, which is a bridge.
TEST_CASE("Overhang angles convert walls continuously and saturate bridges", "[GCodeViewer][Overhang]")
{
    using libvgcode::EGCodeExtrusionRole;
    struct Case {
        const char         *name;
        EGCodeExtrusionRole role;
        float               percentage;
        float               width_ratio;
        float               expected_degree;
    };
    constexpr float degrees = 57.29577951308232f;
    const std::array<Case, 8> cases{{
        {"fully unsupported bridge without dimensions", EGCodeExtrusionRole::BridgeInfill, 100.0f, 0.0f, 90.0f},
        {"bridge above a full bead", EGCodeExtrusionRole::BridgeInfill, 120.0f, 2.0f, 90.0f},
        {"fully supported", EGCodeExtrusionRole::ExternalPerimeter, 0.0f, 2.0f, 0.0f},
        {"percentage below the supported range", EGCodeExtrusionRole::Perimeter, -10.0f, 2.0f, 0.0f},
        {"wall without dimensions", EGCodeExtrusionRole::ExternalPerimeter, 50.0f, 0.0f, 0.0f},
        {"wall at a full bead", EGCodeExtrusionRole::ExternalPerimeter, 100.0f, 2.0f, std::atan(2.0f) * degrees},
        {"wall past a full bead", EGCodeExtrusionRole::OverhangPerimeter, 150.0f, 2.0f, std::atan(3.0f) * degrees},
        {"wall at the cap", EGCodeExtrusionRole::Perimeter, libvgcode::PathVertex::MAX_OVERHANG_PERCENTAGE, 2.0f,
         90.0f},
    }};

    for (const Case &test : cases) {
        DYNAMIC_SECTION(test.name) {
            libvgcode::PathVertex vertex;
            vertex.role                 = test.role;
            vertex.overhang_percentage  = test.percentage;
            vertex.overhang_width_ratio = test.width_ratio;
            CHECK_THAT(vertex.overhang_degree(), Catch::Matchers::WithinAbs(test.expected_degree, 1e-4));
            // The percentage view shows the unsupported share of the bead.
            CHECK_THAT(vertex.overhang_share(), Catch::Matchers::WithinAbs(std::clamp(test.percentage, 0.0f, 100.0f), 1e-6));
        }
    }
}

// Lines without overhang data, such as supports, are not fully supported lines.
TEST_CASE("Overhang preview tells lines without data from supported ones", "[GCodeViewer][Overhang]")
{
    libvgcode::PathVertex vertex;
    vertex.role  = libvgcode::EGCodeExtrusionRole::SupportMaterial;
    vertex.width = 0.4f;
    vertex.height = 0.2f;
    vertex.overhang_percentage = -1.0f;
    CHECK_FALSE(vertex.has_overhang());
    vertex.role = libvgcode::EGCodeExtrusionRole::ExternalPerimeter;
    vertex.overhang_percentage = 0.0f;
    CHECK(vertex.has_overhang());
    CHECK_THAT(vertex.overhang_degree(), Catch::Matchers::WithinAbs(0.0, 1e-6));
}

namespace {

// A vertex of G-code line `gcode_id` reading `percentage`, negative for a line without overhang data.
libvgcode::PathVertex line_vertex(uint32_t gcode_id, float percentage)
{
    libvgcode::PathVertex vertex;
    vertex.type                = libvgcode::EMoveType::Extrude;
    vertex.role                = libvgcode::EGCodeExtrusionRole::ExternalPerimeter;
    vertex.gcode_id            = gcode_id;
    vertex.overhang_percentage = percentage;
    return vertex;
}

// The overhang the G-code line of vertex `id` among `vertices` reads, in percent or in degrees.
std::optional<float> overhang_value_of(const std::vector<libvgcode::PathVertex> &vertices, size_t id, bool percentage)
{
    const auto overhang = Slic3r::GUI::GCodeViewer::line_overhang(id, vertices.size(),
        [&vertices](size_t i) -> const libvgcode::PathVertex & { return vertices[i]; });
    return overhang ? std::optional<float>(percentage ? overhang->share : overhang->degree) : std::nullopt;
}

// The share the G-code line of vertex `id` among `vertices` reads.
std::optional<float> overhang_share_of(const std::vector<libvgcode::PathVertex> &vertices, size_t id)
{
    return overhang_value_of(vertices, id, true);
}

// Checks that the G-code line of vertex `id` among `vertices` reads `expected` percent.
void check_share(const std::vector<libvgcode::PathVertex> &vertices, size_t id, float expected)
{
    const std::optional<float> share = overhang_share_of(vertices, id);
    REQUIRE(share.has_value());
    CHECK_THAT(*share, Catch::Matchers::WithinAbs(expected, 1e-4));
}

} // namespace

// A line with a local overhang profile is drawn as several vertices of one G-code line. The marker reads the line by
// its largest measured part, whichever of its vertices it is on, and never by the lines on either side.
TEST_CASE("A line drawn as several vertices reads the overhang of its largest measured part",
          "[GCodeViewer][Overhang][Regression]")
{
    // line 7 bridges in its middle part only; lines 6 and 8 around it read more
    const std::vector<libvgcode::PathVertex> vertices{line_vertex(6, 100.0f), line_vertex(7, 0.0f),
        line_vertex(7, 80.0f), line_vertex(7, 0.0f), line_vertex(8, 100.0f)};
    for (size_t id = 1; id <= 3; ++id) {
        INFO("vertex " << id);
        check_share(vertices, id, 80.0f);
    }
    // a line of one vertex reads that vertex
    check_share(vertices, 0, 100.0f);
    check_share(vertices, 4, 100.0f);
}

// The search for the other parts of a line stops at either end of the vertices: a line may be the first or the last
// one drawn.
TEST_CASE("A line at either end of the vertices reads its largest part without leaving them",
          "[GCodeViewer][Overhang][Regression]")
{
    const std::vector<libvgcode::PathVertex> peak_first{line_vertex(7, 80.0f), line_vertex(7, 0.0f),
        line_vertex(7, 0.0f)};
    const std::vector<libvgcode::PathVertex> peak_last{line_vertex(7, 0.0f), line_vertex(7, 0.0f),
        line_vertex(7, 80.0f)};
    for (size_t id = 0; id < 3; ++id) {
        INFO("vertex " << id);
        check_share(peak_first, id, 80.0f);
        check_share(peak_last, id, 80.0f);
    }
    const std::vector<libvgcode::PathVertex> single{line_vertex(7, 30.0f)};
    check_share(single, 0, 30.0f);
}

// A part without data is not a supported one: a measured part, even at 0 %, wins over it, and a line with no measured
// part has no value, which the marker shows as N/A.
TEST_CASE("A line reads its overhang only from its measured parts", "[GCodeViewer][Overhang][Regression]")
{
    const std::vector<libvgcode::PathVertex> unmeasured{line_vertex(6, 100.0f), line_vertex(7, -1.0f),
        line_vertex(7, -1.0f), line_vertex(8, 100.0f)};
    CHECK_FALSE(overhang_share_of(unmeasured, 1).has_value());
    CHECK_FALSE(overhang_share_of(unmeasured, 2).has_value());
    const std::vector<libvgcode::PathVertex> partly{line_vertex(7, -1.0f), line_vertex(7, 0.0f),
        line_vertex(7, -1.0f)};
    check_share(partly, 0, 0.0f);
    check_share(partly, 2, 0.0f);
    const std::vector<libvgcode::PathVertex> single{line_vertex(6, 100.0f), line_vertex(7, 50.0f),
        line_vertex(8, 100.0f)};
    check_share(single, 1, 50.0f);
}

// A vertex of another kind that carries the same G-code line number, as a marker may, is no part of the line.
TEST_CASE("A line reads its overhang only from vertices of its own kind", "[GCodeViewer][Overhang][Regression]")
{
    libvgcode::PathVertex marker = line_vertex(7, 90.0f);
    marker.type = libvgcode::EMoveType::Seam;
    const std::vector<libvgcode::PathVertex> vertices{marker, line_vertex(7, 30.0f), line_vertex(7, 10.0f)};
    check_share(vertices, 2, 30.0f);
    check_share(vertices, 0, 90.0f);
}

// A line whose profile widens is drawn with widths in between, so its largest share and its largest angle can lie on
// different parts. The marker reads each unit from the part largest in that unit.
TEST_CASE("A line reads its largest overhang in each unit", "[GCodeViewer][Overhang][Regression]")
{
    // Over slice planes 0.2 mm apart, 60 % of a 0.35 mm bead hangs 0.21 mm and 50 % of a 0.6 mm bead 0.3 mm.
    libvgcode::PathVertex narrow = line_vertex(7, 60.0f);
    narrow.overhang_width_ratio = 0.35f / 0.2f;
    libvgcode::PathVertex wide = line_vertex(7, 50.0f);
    wide.overhang_width_ratio = 0.6f / 0.2f;
    const std::vector<libvgcode::PathVertex> vertices{line_vertex(6, 100.0f), narrow, wide, line_vertex(8, 100.0f)};
    constexpr float degrees = 57.29577951308232f;
    for (size_t id = 1; id <= 2; ++id) {
        INFO("vertex " << id);
        const std::optional<float> share = overhang_share_of(vertices, id);
        REQUIRE(share.has_value());
        CHECK_THAT(*share, Catch::Matchers::WithinAbs(60.0f, 1e-4f));
        const std::optional<float> angle = overhang_value_of(vertices, id, false);
        REQUIRE(angle.has_value());
        CHECK_THAT(*angle, Catch::Matchers::WithinAbs(std::atan(1.5f) * degrees, 1e-3f));
    }
}

// The Overhang view grades a measured line by its unsupported share or by its angle. A line without data, such as a
// support, has no value in either unit, so it is greyed rather than read as supported.
TEST_CASE("The overhang view value follows the selected unit and is absent without data",
          "[GCodeViewer][Overhang][Regression]")
{
    using libvgcode::EGCodeExtrusionRole;
    struct Case {
        const char          *name;
        EGCodeExtrusionRole  role;
        float                percentage;
        std::optional<float> share;
        std::optional<float> degree;
    };
    constexpr float degrees = 57.29577951308232f;
    // Lines 0.4 mm wide over slice planes 0.2 mm apart: x % of the width is x / 50 of the spacing.
    const std::array<Case, 4> cases{{
        {"support without data", EGCodeExtrusionRole::SupportMaterial, -1.0f, std::nullopt, std::nullopt},
        {"supported wall", EGCodeExtrusionRole::ExternalPerimeter, 0.0f, 0.0f, 0.0f},
        // the share stops at a full bead, a wall's angle goes on: atan(150 / 50)
        {"wall past a full bead", EGCodeExtrusionRole::ExternalPerimeter, 150.0f, 100.0f, std::atan(3.0f) * degrees},
        // atan(50 / 50)
        {"half-supported bridge", EGCodeExtrusionRole::BridgeInfill, 50.0f, 50.0f, 45.0f},
    }};
    for (const Case &test : cases) {
        DYNAMIC_SECTION(test.name) {
            libvgcode::PathVertex vertex;
            vertex.type                 = libvgcode::EMoveType::Extrude;
            vertex.role                 = test.role;
            vertex.overhang_width_ratio = 0.4f / 0.2f;
            vertex.overhang_percentage  = test.percentage;
            const std::optional<float> share  = vertex.overhang_view_value(true);
            const std::optional<float> degree = vertex.overhang_view_value(false);
            REQUIRE(share.has_value() == test.share.has_value());
            REQUIRE(degree.has_value() == test.degree.has_value());
            if (test.share)
                CHECK_THAT(*share, Catch::Matchers::WithinAbs(*test.share, 1e-4));
            if (test.degree)
                CHECK_THAT(*degree, Catch::Matchers::WithinAbs(*test.degree, 1e-4));
        }
    }
}

namespace {

// The tag family these tests write in, and that of the machine processed() gives its processor.
constexpr bool bambu_tags = true;

// A comment line holding `tag`, as GCode.cpp writes it in that family.
std::string tag_line(Slic3r::GCodeProcessor::ETags tag, const std::string &value)
{
    return ";" + Slic3r::GCodeProcessor::reserved_tag(tag, bambu_tags) + value + "\n";
}

// The processor's result for G-code written in the `bambu_tags` family, timed as for an export.
const Slic3r::GCodeProcessorResult &processed(Slic3r::GCodeProcessor &processor, const std::string &gcode)
{
    processor.set_machine(Slic3r::Machine::from_bambu_flag(bambu_tags));
    processor.apply_config(Slic3r::FullPrintConfig());
    processor.initialize_result_moves();
    processor.process_buffer(gcode);
    processor.finalize(false);
    return processor.get_result();
}

// The vertices the preview draws for `result`. convert() asks the viewer nothing, and a viewer is built and destroyed
// without an OpenGL context: it reaches no OpenGL call before init().
std::vector<libvgcode::PathVertex> preview_vertices(const Slic3r::GCodeProcessorResult &result)
{
    const libvgcode::Viewer viewer;
    return libvgcode::convert(result, {"#FF0000"}, {}, viewer).vertices;
}

// The start of a perimeter 0.4 mm wide on a 0.2 mm first layer, from the origin.
std::string perimeter_start()
{
    using Slic3r::GCodeProcessor;
    return "G90\nM83\nT0\n" +
        tag_line(GCodeProcessor::ETags::Role, Slic3r::ExtrusionEntity::role_to_string(Slic3r::erPerimeter)) +
        tag_line(GCodeProcessor::ETags::Height, "0.2") + tag_line(GCodeProcessor::ETags::Width, "0.4") +
        "G1 X0 Y0 Z0.2 F600\n";
}

} // namespace

TEST_CASE("Overhang angles use WIDTH before the display cap", "[GCodeViewer][Overhang][Regression]")
{
    using Tag = Slic3r::GCodeProcessor::ETags;
    using Catch::Matchers::WithinAbs;
    Slic3r::GCodeProcessor processor;
    const auto &result = processed(processor, perimeter_start() + tag_line(Tag::Width, "2.4") +
        tag_line(Tag::Height, "0.4") + tag_line(Tag::Overhang_Z_Distance, "0.4") +
        tag_line(Tag::Overhang, "25") + "G1 X10 E1 F600\n");
    const auto vertices = preview_vertices(result);
    REQUIRE_FALSE(vertices.empty());
    const auto &last = vertices.back();
    REQUIRE(last.is_extrusion());
    CHECK_THAT(last.width, WithinAbs(2., 1e-5));
    CHECK_THAT(last.overhang_width_ratio, WithinAbs(2.4 / 0.4, 1e-5));
    CHECK_THAT(last.overhang_degree(), WithinAbs(56.30993, 1e-4));
}

TEST_CASE("Plate statistics expose the overhang range only with metadata", "[Mcp][GCodeViewer][Overhang][Regression]")
{
    using libvgcode::EViewType;
    using Slic3r::GUI::GCodeViewer;
    for (bool metadata : {false, true}) {
        const auto types = GCodeViewer::range_view_types(metadata);
        CHECK(std::count(types.begin(), types.end(), EViewType::Overhang) == (metadata ? 1 : 0));
        CHECK(std::count(types.begin(), types.end(), EViewType::LayerTime) == 1);
        CHECK(std::count(types.begin(), types.end(), EViewType::FeatureType) == 0);
    }
}

// The statistics give the ranges of the requested and of the actual values side by side, whichever the legend shows.
TEST_CASE("Plate statistics expose the ranges of the requested and the actual speeds and flows",
          "[Mcp][GCodeViewer][Regression]")
{
    using libvgcode::EViewType;
    const auto types = Slic3r::GUI::GCodeViewer::range_view_types(false);
    for (const EViewType type : {EViewType::Speed, EViewType::ActualSpeed, EViewType::VolumetricFlowRate,
                                 EViewType::ActualVolumetricFlowRate})
        CHECK(std::count(types.begin(), types.end(), type) == 1);
}

TEST_CASE("Overhang angles keep the commanded width through acceleration", "[GCodeViewer][Overhang][Regression]")
{
    using Slic3r::GCodeProcessor;
    GCodeProcessor processor;
    const auto &result = processed(processor, perimeter_start() +
        tag_line(GCodeProcessor::ETags::Width, "0.6") + "G1 X10 E1 F600\n" +
        tag_line(GCodeProcessor::ETags::Width, "0.4") + tag_line(GCodeProcessor::ETags::Overhang, "50") +
        tag_line(GCodeProcessor::ETags::Overhang_Z_Distance, "0.2") + "G1 X110 E10 F6000\n");
    REQUIRE(std::any_of(result.moves.begin(), result.moves.end(), [](const auto &move) {
        return move.internal_only && move.overhang_percentage > 0.0f;
    }));
    const auto vertices = preview_vertices(result);
    size_t measured = 0;
    size_t paths = 0;
    for (size_t i = 1; i < vertices.size(); ++i) {
        const auto &vertex = vertices[i];
        if (!vertex.is_extrusion() || vertex.overhang_percentage <= 0.0f)
            continue;
        ++measured;
        // a path starts with a phantom vertex where the one before it ends
        paths += vertex.position == vertices[i - 1].position ? 1 : 0;
        CHECK_THAT(vertex.overhang_degree(), Catch::Matchers::WithinAbs(45.0f, 1e-3f));
    }
    CHECK(measured > 2);
    // The widths interpolated for display at the speed vertices start no path within the line.
    CHECK(paths == 1);
}

// libvgcode starts a path, with a phantom vertex in front of it, where a value the preview colours by changes. With
// overhang metadata a new percentage starts one, and so does a new ratio of the width to the slice spacing, as the
// angle reads them. G-code without it keeps the paths it had, where a width change alone starts none.
TEST_CASE("Preview paths split on overhang values only when the G-code has overhang metadata",
          "[GCodeViewer][Overhang][Regression]")
{
    using Catch::Matchers::WithinAbs;
    using Slic3r::GCodeProcessor;
    // Three 10 mm lines of the same flow, the given tags in front of the first and the second. The second line runs at
    // full speed throughout, so the processor adds no actual-speed vertex in it, which would take a width between the
    // first line's and its own.
    const auto vertices_of = [](const std::string &first, const std::string &second, bool metadata) {
        GCodeProcessor processor;
        const Slic3r::GCodeProcessorResult &result =
            processed(processor, perimeter_start() + first + "G1 X10 E1\n" + second + "G1 X20 E1\nG1 X30 E1\n");
        REQUIRE(result.has_overhang_metadata == metadata);
        return preview_vertices(result);
    };
    const std::string wider     = tag_line(GCodeProcessor::ETags::Width, "0.5");
    const std::string supported = tag_line(GCodeProcessor::ETags::Overhang, "0");
    const std::string half      = tag_line(GCodeProcessor::ETags::Overhang, "50");

    CHECK(vertices_of("", wider, false).size() == vertices_of("", "", false).size());
    CHECK(vertices_of(supported, wider, true).size() == vertices_of(supported, "", true).size() + 1);

    const std::vector<libvgcode::PathVertex> split = vertices_of(supported, half, true);
    REQUIRE(split.size() == vertices_of(supported, supported, true).size() + 1);
    // the phantom vertex sits where the first line ends, with the second line's values and no time of its own
    const auto phantom = std::find_if(split.begin(), split.end(),
        [](const libvgcode::PathVertex &v) { return std::abs(v.overhang_percentage - 50.0f) < 1e-3f; });
    REQUIRE(phantom != split.end());
    REQUIRE(phantom != split.begin());
    const libvgcode::PathVertex &before = *(phantom - 1);
    CHECK_THAT(before.overhang_percentage, WithinAbs(0.0, 1e-6));
    for (size_t axis = 0; axis < phantom->position.size(); ++axis)
        CHECK_THAT(phantom->position[axis], WithinAbs(before.position[axis], 1e-6));
    CHECK_THAT(phantom->position[0], WithinAbs(10.0, 1e-4));
    for (const float time : phantom->times)
        CHECK_THAT(time, WithinAbs(0.0, 1e-9));
}

// A line with a local profile reaches the preview as one piece per run of equal cells, and the piece after a change
// of value starts a path. The pieces share out the line's time, so the preview's total stays the processor's.
TEST_CASE("A line overhang profile becomes one preview piece per run", "[GCodeViewer][Overhang][Regression]")
{
    using Catch::Matchers::WithinAbs;
    using Catch::Matchers::WithinRel;
    using libvgcode::EMoveType;
    using libvgcode::PathVertex;
    using Slic3r::GCodeProcessor;
    const std::string start = perimeter_start() + tag_line(GCodeProcessor::ETags::Overhang, "0");
    GCodeProcessor plain_processor;
    const std::vector<PathVertex> plain = preview_vertices(processed(plain_processor, start + "G1 X8 E1\n"));
    // four 2 mm cells over X0 to X8, the last one bridging
    GCodeProcessor processor;
    const Slic3r::GCodeProcessorResult &result = processed(processor, start +
        tag_line(GCodeProcessor::ETags::Overhang_Line, "4,0,0*3,100") + "G1 X8 E1 ;" +
        GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Overhang_Line_Apply, bambu_tags) + "\n");
    REQUIRE(result.overhang_line_profiles.size() == 1);
    const std::vector<PathVertex> vertices = preview_vertices(result);
    // the piece over the bridging cell, and the phantom vertex in front of it
    CHECK(vertices.size() == plain.size() + 2);
    for (size_t i = 1; i < vertices.size(); ++i) {
        const float from = vertices[i - 1].position[0];
        const float to   = vertices[i].position[0];
        // a phantom vertex has no length of its own
        if (vertices[i].type != EMoveType::Extrude || to - from < 1e-6f)
            continue;
        INFO("piece from x = " << from << " to x = " << to);
        CHECK_THAT(vertices[i].overhang_percentage, WithinAbs(0.5f * (from + to) < 6.0f ? 0.0 : 100.0, 1e-6));
    }
    // the supported cells end at x = 6, three quarters of the line
    const auto cells_end = std::find_if(vertices.begin(), vertices.end(), [](const PathVertex &v) {
        return v.type == EMoveType::Extrude && std::abs(v.position[0] - 6.0f) < 1e-4f;
    });
    REQUIRE(cells_end != vertices.end());
    CHECK_THAT(cells_end->overhang_percentage, WithinAbs(0.0, 1e-6));
    const auto line_end = std::find_if(vertices.rbegin(), vertices.rend(),
        [](const PathVertex &v) { return v.type == EMoveType::Extrude; });
    REQUIRE(line_end != vertices.rend());
    CHECK_THAT(line_end->position[0], WithinAbs(8.0, 1e-4));
    CHECK_THAT(line_end->overhang_percentage, WithinAbs(100.0, 1e-6));

    double preview_time = 0.0;
    for (const PathVertex &v : vertices)
        preview_time += v.times[0];
    double moves_time = 0.0;
    for (const Slic3r::GCodeProcessorResult::MoveVertex &move : result.moves)
        moves_time += move.time[0];
    REQUIRE(moves_time > 0.0);
    CHECK_THAT(preview_time, WithinRel(moves_time, 1e-5));
}

// Lines the G-code does not measure, such as supports, reach the preview without a value, which the Overhang view
// greys, while the measured lines of the same file keep theirs.
TEST_CASE("Preview vertices of lines without overhang data carry none", "[GCodeViewer][Overhang][Regression]")
{
    using libvgcode::EGCodeExtrusionRole;
    using Slic3r::GCodeProcessor;
    GCodeProcessor processor;
    const Slic3r::GCodeProcessorResult &result = processed(processor, "G90\nM83\nT0\n" +
        tag_line(GCodeProcessor::ETags::Role, Slic3r::ExtrusionEntity::role_to_string(Slic3r::erSupportMaterial)) +
        tag_line(GCodeProcessor::ETags::Height, "0.2") + tag_line(GCodeProcessor::ETags::Width, "0.4") +
        "G1 X0 Y0 Z0.2 F600\nG1 X10 E1\n" +
        tag_line(GCodeProcessor::ETags::Role, Slic3r::ExtrusionEntity::role_to_string(Slic3r::erPerimeter)) +
        tag_line(GCodeProcessor::ETags::Overhang, "30") + "G1 X20 E1\n");
    REQUIRE(result.has_overhang_metadata);
    size_t supports = 0;
    size_t walls    = 0;
    for (const libvgcode::PathVertex &v : preview_vertices(result)) {
        if (v.type != libvgcode::EMoveType::Extrude)
            continue;
        if (v.role == EGCodeExtrusionRole::SupportMaterial) {
            ++supports;
            CHECK_FALSE(v.has_overhang());
        } else if (v.role == EGCodeExtrusionRole::Perimeter) {
            ++walls;
            CHECK_THAT(v.overhang_percentage, Catch::Matchers::WithinAbs(30.0, 1e-6));
        }
    }
    CHECK(supports > 0);
    CHECK(walls > 0);
}
