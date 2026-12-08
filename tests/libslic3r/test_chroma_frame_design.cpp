#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <map>
#include <math.h>
#include <string>
#include <utility>
#include <vector>

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/ChromaFrameDesign.hpp"
#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/TriangleMesh.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Outline = ChromaFrameDesign::Outline;
using Section = ChromaFrameDesign::Section;

namespace {

const std::vector<Outline> LOOP_OUTLINES = { Outline::Circle,  Outline::Arch,    Outline::PointedArch,
                                             Outline::Octagon, Outline::Hexagon, Outline::Heart };
const std::vector<Section> SECTIONS      = { Section::Flat, Section::Bevel, Section::Cove, Section::QuarterRound,
                                            Section::Ogee, Section::Step,  Section::Bead, Section::Scoop };

// A closed loop the sweep can scale about its centre: counter-clockwise, inside [-1, 1] and touching
// it, no point on top of the next, and every ray from the origin crossing it once - the polar angle
// only ever grows, by one full turn in all.
void check_loop(const std::vector<Vec2f> &loop)
{
    REQUIRE(loop.size() >= 3);
    float  reach = 0.f;
    double area = 0., turn = 0.;
    for (size_t i = 0; i < loop.size(); ++i) {
        const Vec2f &p = loop[i], &q = loop[(i + 1) % loop.size()];
        REQUIRE(std::isfinite(p.x()));
        REQUIRE(std::isfinite(p.y()));
        REQUIRE(std::abs(p.x()) <= 1.f + 1e-4f);
        REQUIRE(std::abs(p.y()) <= 1.f + 1e-4f);
        REQUIRE((q - p).norm() > 1e-6f);
        reach = std::max(reach, std::max(std::abs(p.x()), std::abs(p.y())));
        area += double(p.x()) * double(q.y()) - double(q.x()) * double(p.y());
        double d = std::atan2(double(q.y()), double(q.x())) - std::atan2(double(p.y()), double(p.x()));
        if (d > M_PI)
            d -= 2. * M_PI;
        else if (d < -M_PI)
            d += 2. * M_PI;
        REQUIRE(d > 0.);
        turn += d;
    }
    REQUIRE(area > 0.);
    REQUIRE_THAT(turn, WithinAbs(2. * M_PI, 1e-3));
    REQUIRE_THAT(reach, WithinAbs(1.f, 1e-3f));
}

// What a frame file's "profile" must be.
void check_profile(const std::vector<Vec2f> &profile)
{
    REQUIRE(profile.size() >= 2);
    REQUIRE_THAT(profile.front().x(), WithinAbs(0.f, 1e-6f));
    REQUIRE_THAT(profile.back().x(), WithinAbs(1.f, 1e-6f));
    REQUIRE_THAT(profile.back().y(), WithinAbs(0.f, 1e-6f));
    for (size_t i = 0; i < profile.size(); ++i) {
        REQUIRE(profile[i].x() >= 0.f);
        REQUIRE(profile[i].x() <= 1.f);
        REQUIRE(profile[i].y() >= 0.f);
        REQUIRE(profile[i].y() <= 1.f);
        if (i > 0) {
            REQUIRE(profile[i].x() >= profile[i - 1].x());
            REQUIRE((profile[i] - profile[i - 1]).norm() > 1e-6f);
        }
    }
}

// The plate the gallery puts a designed frame on, the way chroma_frame_to_plate() and
// chroma_frame_profile_points() resolve one: a keyword shape or the loop, the section stretched to the
// width and the rise.
ChromaPlate plate_for(const ChromaFrameDesign &design, float width_mm, float rise_mm, bool face_down = false)
{
    ChromaPlate plate;
    plate.generated   = true;
    plate.width_mm    = 40.f;
    plate.height_mm   = 30.f;
    plate.base_mm     = face_down ? 4.f : 1.2f;
    plate.cell_mm     = 2.f;
    plate.orientation = face_down ? ChromaOrientation::FaceDown : ChromaOrientation::FaceUp;
    ChromaFrame &frame = plate.frame;
    frame.width_mm     = width_mm;
    frame.rise_mm      = rise_mm;
    frame.profile      = chroma_frame_design_legacy_profile(design);
    if (design.outline == Outline::Rectangle)
        frame.shape = design.corner > 0.f ? ChromaFrame::Shape::Rounded : ChromaFrame::Shape::Rectangle;
    else if (design.outline == Outline::Oval)
        frame.shape = ChromaFrame::Shape::Ellipse;
    else {
        frame.shape   = ChromaFrame::Shape::Outline;
        frame.outline = chroma_frame_design_outline(design);
    }
    frame.corner_mm = std::clamp(design.corner, 0.f, 0.5f) * (std::min(plate.width_mm, plate.height_mm) + 2.f * width_mm);
    for (const Vec2f &p : chroma_frame_design_profile(design))
        frame.profile_points.emplace_back(p.x() * width_mm, p.y() * rise_mm);
    return plate;
}

// Open and non-manifold edges together, by vertex index the way the object list counts them: every
// edge has to be walked exactly once in each direction.
size_t bad_edges(const indexed_triangle_set &its)
{
    std::map<std::pair<int, int>, int> directed;
    for (const auto &f : its.indices)
        for (int k = 0; k < 3; ++k)
            ++directed[{ f[k], f[(k + 1) % 3] }];
    size_t bad = 0;
    for (const auto &[edge, n] : directed) {
        const auto back = directed.find({ edge.second, edge.first });
        if (n != 1 || back == directed.end() || back->second != 1)
            ++bad;
    }
    return bad;
}

void check_mesh(const ChromaPlate &plate)
{
    const ChromaPlateMesh mesh = chroma_plate_mesh(plate);
    REQUIRE(mesh.picture_triangles > 0);
    REQUIRE(mesh.picture_triangles < mesh.its.indices.size()); // the frame is there
    CHECK(its_num_open_edges(mesh.its) == 0);
    CHECK(bad_edges(mesh.its) == 0);
}

} // namespace

TEST_CASE("Every designed outline is a loop the sweep can scale", "[ChromaStack][ChromaFrameDesign]")
{
    const Outline outline = GENERATE_COPY(Catch::Generators::from_range(LOOP_OUTLINES));
    const float   aspect  = GENERATE(0.5f, 1.f, 1.4f, 2.f);
    const float   corner  = GENERATE(0.f, 0.05f, 0.2f, 0.5f);
    CAPTURE(int(outline), aspect, corner);

    ChromaFrameDesign design;
    design.outline = outline;
    design.aspect  = aspect;
    design.corner  = corner;
    check_loop(chroma_frame_design_outline(design));
}

TEST_CASE("The keyword outlines leave the loop to the mesh builder", "[ChromaStack][ChromaFrameDesign]")
{
    ChromaFrameDesign design;
    design.outline = Outline::Rectangle;
    CHECK(!chroma_frame_design_has_loop(design));
    CHECK(chroma_frame_design_outline(design).empty());
    design.outline = Outline::Oval;
    CHECK(chroma_frame_design_outline(design).empty());
}

TEST_CASE("Rounding is bounded by the edges beside a corner", "[ChromaStack][ChromaFrameDesign]")
{
    ChromaFrameDesign design;
    design.outline = Outline::Octagon;

    SECTION("no rounding leaves the polygon's own corners")
    {
        CHECK(chroma_frame_design_outline(design).size() == 8);
        design.corner = -1.f; // below the range is no rounding, not a corner turned inside out
        CHECK(chroma_frame_design_outline(design).size() == 8);
    }

    SECTION("a rounded corner is an arc, and cuts the corner off")
    {
        const auto area = [](const std::vector<Vec2f> &loop) {
            double a = 0.;
            for (size_t i = 0; i < loop.size(); ++i) {
                const Vec2f &p = loop[i], &q = loop[(i + 1) % loop.size()];
                a += double(p.x()) * double(q.y()) - double(q.x()) * double(p.y());
            }
            return 0.5 * a;
        };
        const std::vector<Vec2f> sharp = chroma_frame_design_outline(design);
        design.corner                  = 0.1f;
        const std::vector<Vec2f> soft  = chroma_frame_design_outline(design);
        CHECK(soft.size() > sharp.size());
        CHECK(area(soft) < area(sharp));
    }

    SECTION("past what the edges allow, more rounding changes nothing")
    {
        design.corner                = CHROMA_FRAME_CORNER_MAX;
        const std::vector<Vec2f> max = chroma_frame_design_outline(design);
        design.corner                = 50.f;
        const std::vector<Vec2f> way = chroma_frame_design_outline(design);
        REQUIRE(max.size() == way.size());
        for (size_t i = 0; i < max.size(); ++i)
            CHECK((max[i] - way[i]).norm() < 1e-6f);
        check_loop(way);
    }

    SECTION("an arch's point and a heart's notch stay what they are")
    {
        design.outline = Outline::PointedArch;
        design.corner  = 0.f;
        const size_t pointed = chroma_frame_design_outline(design).size();
        design.corner        = 0.3f;
        // Only the two corners at the foot are rounded, each into one arc of samples.
        CHECK(chroma_frame_design_outline(design).size() == pointed + 2 * 8);
    }
}

TEST_CASE("Every designed section is a cross-section a frame file can hold", "[ChromaStack][ChromaFrameDesign]")
{
    const Section section = GENERATE_COPY(Catch::Generators::from_range(SECTIONS));
    const bool    flip    = GENERATE(false, true);
    const float   lip     = GENERATE(0.f, 0.25f, CHROMA_FRAME_LIP_MAX);
    const float   inner   = GENERATE(0.f, 0.15f, CHROMA_FRAME_INNER_STEP_MAX);
    const int     count   = GENERATE(1, 3);
    const float   curve   = GENERATE(0.f, 1.f);
    CAPTURE(int(section), flip, lip, inner, count, curve);

    ChromaFrameDesign design;
    design.section    = section;
    design.flip       = flip;
    design.lip        = lip;
    design.inner_step = inner;
    design.count      = count;
    design.curve      = curve;
    check_profile(chroma_frame_design_profile(design));
}

TEST_CASE("A section's modifiers do what they say", "[ChromaStack][ChromaFrameDesign]")
{
    ChromaFrameDesign design;
    design.section = Section::Bevel;

    // Rising towards the picture, or falling towards it once flipped.
    std::vector<Vec2f> profile = chroma_frame_design_profile(design);
    CHECK_THAT(profile.front().y(), WithinAbs(0.f, 1e-6f));
    CHECK_THAT(profile[profile.size() - 2].y(), WithinAbs(1.f, 1e-6f));
    design.flip = true;
    profile     = chroma_frame_design_profile(design);
    CHECK_THAT(profile.front().y(), WithinAbs(1.f, 1e-6f));

    // A lip is a flat at the outer edge, as wide as asked.
    design.lip = 0.25f;
    profile    = chroma_frame_design_profile(design);
    REQUIRE(profile.size() >= 3);
    CHECK_THAT(profile[1].x(), WithinAbs(0.25f, 1e-6f));
    CHECK_THAT(profile[1].y(), WithinAbs(profile[0].y(), 1e-6f));

    // Steps are counted.
    ChromaFrameDesign steps;
    steps.section = Section::Step;
    steps.count   = 3;
    size_t risers = 0;
    profile       = chroma_frame_design_profile(steps);
    for (size_t i = 1; i + 1 < profile.size(); ++i)
        risers += std::abs(profile[i].x() - profile[i - 1].x()) < 1e-6f && profile[i].y() > profile[i - 1].y();
    CHECK(risers == 3);
}

TEST_CASE("A design survives its frame file", "[ChromaStack][ChromaFrameDesign]")
{
    ChromaFrameDesign design;
    design.outline    = Outline::Heart;
    design.corner     = 0.12f;
    design.aspect     = 1.3f;
    design.section    = Section::Bead;
    design.count      = 3;
    design.curve      = 0.7f;
    design.flip       = true;
    design.lip        = 0.2f;
    design.inner_step = 0.1f;

    nlohmann::json json;
    chroma_frame_design_to_json(design, json);
    ChromaFrameDesign back;
    REQUIRE(chroma_frame_design_from_json(nlohmann::json::parse(json.dump()), back));
    CHECK(back.outline == design.outline);
    CHECK(back.section == design.section);
    CHECK(back.count == 3);
    CHECK(back.flip);
    CHECK_THAT(back.corner, WithinAbs(0.12f, 1e-6f));
    CHECK_THAT(back.aspect, WithinAbs(1.3f, 1e-6f));
    CHECK_THAT(back.curve, WithinAbs(0.7f, 1e-6f));
    CHECK_THAT(back.lip, WithinAbs(0.2f, 1e-6f));
    CHECK_THAT(back.inner_step, WithinAbs(0.1f, 1e-6f));

    SECTION("a name this version does not know is refused, a number out of range is clamped")
    {
        nlohmann::json newer = json;
        newer["outline"]     = "star";
        CHECK(!chroma_frame_design_from_json(newer, back));
        nlohmann::json wild = json;
        wild["corner"]      = 9.;
        wild["count"]       = 40;
        REQUIRE(chroma_frame_design_from_json(wild, back));
        CHECK_THAT(back.corner, WithinAbs(CHROMA_FRAME_CORNER_MAX, 1e-6f));
        CHECK(back.count == CHROMA_FRAME_COUNT_MAX);
    }
}

TEST_CASE("Every designed frame sweeps into a closed plate", "[ChromaStack][ChromaFrameDesign]")
{
    const Outline outline = GENERATE(Outline::Rectangle, Outline::Oval, Outline::Circle, Outline::Arch,
                                     Outline::PointedArch, Outline::Octagon, Outline::Hexagon, Outline::Heart);
    const Section section = GENERATE_COPY(Catch::Generators::from_range(SECTIONS));
    const bool    extras  = GENERATE(false, true);
    const bool    down    = GENERATE(false, true);
    CAPTURE(int(outline), int(section), extras, down);

    ChromaFrameDesign design;
    design.outline = outline;
    design.section = section;
    design.curve   = chroma_frame_section_default_curve(section);
    if (extras) {
        design.corner     = 0.15f;
        design.aspect     = 1.3f;
        design.flip       = true;
        design.count      = 2;
        design.lip        = 0.2f;
        design.inner_step = 0.15f;
    }
    check_mesh(plate_for(design, 6.f, 2.5f, down));
}

TEST_CASE("Every shipped designed frame sweeps into a closed plate", "[ChromaStack][ChromaFrameDesign]")
{
    const boost::filesystem::path dir = boost::filesystem::path(PROFILES_DIR).parent_path() / "chroma_frames";
    REQUIRE(boost::filesystem::is_directory(dir));

    size_t designed = 0;
    for (const boost::filesystem::directory_entry &entry : boost::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() != ".json")
            continue;
        CAPTURE(entry.path().filename().string());
        std::ifstream        in(entry.path().string());
        const nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
        REQUIRE(!root.is_discarded());
        const auto it = root.find("design");
        if (it == root.end())
            continue; // a frame drawn as points, which the gallery's own checks cover
        ChromaFrameDesign design;
        REQUIRE(chroma_frame_design_from_json(*it, design));
        REQUIRE(root.contains("width_mm"));
        REQUIRE(root.contains("rise_mm"));
        if (chroma_frame_design_has_loop(design))
            check_loop(chroma_frame_design_outline(design));
        check_profile(chroma_frame_design_profile(design));
        check_mesh(plate_for(design, root["width_mm"].get<float>(), root["rise_mm"].get<float>()));
        ++designed;
    }
    CHECK(designed >= 10);
}
