#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/CustomGCode.hpp"
#include "slic3r/GUI/CanvasUi/Types.hpp"
#include "slic3r/GUI/PreviewTimeline.hpp"
#include "slic3r/GUI/TimelineMarks.hpp"
#include "slic3r/GUI/TimelineModel.hpp"

#include <algorithm>
#include <clocale>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;

namespace {

// Each layer is a list of move durations; every move is one vertex, layers rise by 0.2 mm.
TimelineModel make_model(const std::vector<std::vector<float>> &layers, const std::vector<float> &z = {})
{
    TimelineMoves moves;
    uint32_t      vertex = 0;
    for (size_t l = 0; l < layers.size(); ++l) {
        moves.layer_first_moves.push_back(moves.durations.size());
        moves.layer_z.push_back(z.empty() ? 0.2f * float(l + 1) : z[l]);
        for (size_t m = 0; m < layers[l].size(); ++m) {
            moves.durations.push_back(layers[l][m]);
            moves.last_vertices.push_back(vertex++);
            moves.roles.push_back(uint8_t(m % 2));
        }
    }
    TimelineModel model;
    model.set(moves);
    return model;
}

TimelineMoves uniform_moves(size_t layers, size_t moves_per_layer, float move_time)
{
    TimelineMoves moves;
    for (size_t l = 0; l < layers; ++l) {
        moves.layer_first_moves.push_back(moves.durations.size());
        moves.layer_z.push_back(0.2f * float(l + 1));
        for (size_t m = 0; m < moves_per_layer; ++m) {
            moves.durations.push_back(move_time);
            moves.last_vertices.push_back(uint32_t(moves.durations.size() - 1));
            moves.roles.push_back(0);
        }
    }
    return moves;
}

Slic3r::CustomGCode::Info marks_info(std::vector<Slic3r::CustomGCode::Item> items)
{
    Slic3r::CustomGCode::Info info;
    info.mode   = Slic3r::CustomGCode::MultiAsSingle;
    info.gcodes = std::move(items);
    return info;
}

TimelineModel uniform_model(size_t layers, size_t moves_per_layer, float move_time)
{
    return make_model(std::vector<std::vector<float>>(layers, std::vector<float>(moves_per_layer, move_time)));
}

} // namespace

TEST_CASE("Time and move map onto each other across the whole print", "[TimelineModel]")
{
    const TimelineModel model = make_model({{1.f, 2.f}, {3.f, 4.f}});

    CHECK_THAT(model.total_time(), WithinAbs(10.0, 1e-9));
    CHECK_THAT(model.move_start(2), WithinAbs(3.0, 1e-9));
    CHECK_THAT(model.move_end(2), WithinAbs(6.0, 1e-9));
    CHECK(model.move_at_time(0.5) == 0);
    CHECK(model.move_at_time(3.5) == 2);
    CHECK(model.move_at_time(100.0) == 3);
    CHECK(model.layer_of(1) == 0);
    CHECK(model.layer_of(2) == 1);
    CHECK(model.layer_last_move(0) == 1);
    CHECK_THAT(model.layer_start(1), WithinAbs(3.0, 1e-9));
    CHECK(model.move_of_vertex(3) == 3);
}

TEST_CASE("An arc's vertices belong to the one move of its G-code line", "[TimelineModel]")
{
    TimelineMoves moves;
    moves.layer_first_moves = {0};
    moves.layer_z           = {0.2f};
    moves.durations         = {1.f, 2.f};
    moves.last_vertices     = {0, 5};
    moves.roles             = {0, 0};
    TimelineModel model;
    model.set(moves);

    CHECK(model.move_of_vertex(3) == 1);
    CHECK(model.move_of_vertex(5) == 1);
}

TEST_CASE("Consecutive moves of one line type form one span of the layer", "[TimelineModel]")
{
    TimelineMoves moves;
    moves.layer_first_moves = {0};
    moves.layer_z           = {0.2f};
    moves.durations         = {1.f, 1.f, 1.f, 1.f};
    moves.last_vertices     = {0, 1, 2, 3};
    moves.roles             = {4, 4, 7, 4};
    TimelineModel model;
    model.set(moves);

    const std::vector<TimelineSpan> spans = model.role_spans(0);
    REQUIRE(spans.size() == 3);
    CHECK(spans[0].value == 4);
    CHECK(spans[0].end_move == 2);
    CHECK(spans[1].value == 7);
    CHECK(spans[2].first_move == 3);
}

TEST_CASE("Layers printed object after object keep their print order", "[TimelineModel]")
{
    const TimelineModel model = make_model({{1.f}, {1.f}, {1.f}, {1.f}}, {0.2f, 0.4f, 0.2f, 0.4f});

    CHECK(model.layers_count() == 4);
    CHECK_THAT(model.layer_start(2), WithinAbs(2.0, 1e-9));
    CHECK(model.layer_nearest_z(0.4f) == 1);
}

TEST_CASE("No clip on the ribbon is narrower than the clip minimum", "[TimelineModel]")
{
    std::vector<std::vector<float>> layers;
    for (size_t l = 0; l < 6250; ++l)
        layers.push_back({l % 2 == 0 ? 5.f : 300.f});
    const TimelineModel model = make_model(layers);

    RibbonScaleParams params;
    params.pixels_per_second = 0.01;
    params.clip_min_width    = 12.0;
    params.move_detail_width = 1e9;
    RibbonScale scale;
    scale.build(model, params);

    for (size_t l = 0; l < model.layers_count(); ++l)
        REQUIRE(scale.layer_width(l) >= 12.0 - 1e-9);
    CHECK(scale.move_at_x(scale.layer_x(4180) + 1.0) == model.layer_first_move(4180));
}

TEST_CASE("A layer longer than the minimum keeps its width in time", "[TimelineModel]")
{
    const TimelineModel model = make_model({{40.f}, {4.f}});

    RibbonScaleParams params;
    params.pixels_per_second = 10.0;
    params.clip_min_width    = 60.0;
    params.move_detail_width = 1e9;
    RibbonScale scale;
    scale.build(model, params);

    CHECK_THAT(scale.layer_width(0), WithinAbs(400.0, 1e-9));
    CHECK_THAT(scale.layer_width(1), WithinAbs(60.0, 1e-9));
}

TEST_CASE("A short move is not narrower than the move minimum where the layer shows its moves", "[TimelineModel]")
{
    const TimelineModel model = make_model({{0.01f, 20.f, 20.f}});

    RibbonScaleParams params;
    params.pixels_per_second = 50.0;
    params.move_min_width    = 4.0;
    params.move_detail_width = 3.0;
    RibbonScale scale;
    scale.build(model, params);

    REQUIRE(scale.layer_shows_moves(0));
    CHECK(scale.move_width(0) >= 4.0);
    CHECK(scale.move_at_x(scale.move_x(0) + 1.0) == 0);
}

TEST_CASE("Time maps onto the ribbon and back to the same move", "[TimelineModel]")
{
    const TimelineModel model = make_model({{5.f, 0.01f, 1.f}, {300.f}, {2.f, 2.f}});

    RibbonScaleParams params;
    params.pixels_per_second = 2.0;
    params.clip_min_width    = 30.0;
    params.move_min_width    = 3.0;
    params.move_detail_width = 1.0;
    RibbonScale scale;
    scale.build(model, params);

    for (size_t m = 0; m < model.moves_count(); ++m) {
        const double mid = 0.5 * (model.move_start(m) + model.move_end(m));
        CHECK(model.move_at_time(scale.time_at_x(scale.x_of_time(mid))) == m);
    }
    CHECK_THAT(scale.x_of_time(model.total_time()), WithinAbs(scale.width(), 1e-9));
}

TEST_CASE("A step past the last move of a layer goes to the first move of the next", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(3, 4, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(model);
    cursor.set_playhead(model, model.layer_last_move(0));

    cursor.step_moves(model, 1);

    CHECK(cursor.playhead() == model.layer_first_move(1));
    CHECK(cursor.playhead_layer(model) == 1);
}

TEST_CASE("A layer step puts the playhead on the last move of the layer", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(10, 4, 1.f);
    TimelinePosition      cursor;
    cursor.set_playhead(model, model.layer_first_move(2) + 1);

    cursor.step_layers(model, 1);
    CHECK(cursor.playhead() == model.layer_last_move(3));

    cursor.step_layers(model, 5);
    CHECK(cursor.playhead() == model.layer_last_move(8));

    cursor.step_layers(model, 5);
    CHECK(cursor.playhead() == model.layer_last_move(9));
}

TEST_CASE("The In point follows the playhead below it", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(150, 2, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(model);
    cursor.set_playhead(model, model.layer_last_move(119));
    cursor.set_in_layer(model, 93);
    CHECK(cursor.in_layer() == 93);

    cursor.set_playhead(model, model.layer_last_move(79));
    CHECK(cursor.in_layer() == 79);

    cursor.reset_in_layer(model);
    CHECK(cursor.in_layer() == 0);
}

TEST_CASE("The In point cannot pass the playhead", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(20, 2, 1.f);
    TimelinePosition      cursor;
    cursor.set_playhead(model, model.layer_last_move(5));

    cursor.set_in_layer(model, 12);

    CHECK(cursor.in_layer() == 5);
}

TEST_CASE("Single layer mode keeps the range on the playhead's layer and gives back the start", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(150, 2, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(model);
    cursor.set_playhead(model, model.layer_last_move(95));
    cursor.set_in_layer(model, 10);

    cursor.set_single_layer(model, true);
    CHECK(cursor.in_layer() == 95);

    cursor.step_layers(model, 1);
    CHECK(cursor.in_layer() == 96);

    cursor.set_single_layer(model, false);
    CHECK(cursor.in_layer() == 10);

    cursor.set_single_layer(model, true);
    cursor.set_playhead(model, model.layer_last_move(4));
    cursor.set_single_layer(model, false);
    CHECK(cursor.in_layer() == 4);
}

TEST_CASE("A new result keeps the playhead and the In point at their heights", "[TimelineModel]")
{
    const TimelineModel before = uniform_model(150, 3, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(before);
    cursor.set_playhead(before, before.layer_first_move(95) + 1);
    cursor.set_in_layer(before, 40);
    const TimelineAnchor anchor = cursor.anchor(before);

    const TimelineModel after = uniform_model(150, 5, 1.f);
    cursor.restore(after, anchor);

    CHECK(cursor.playhead() == after.layer_last_move(95));
    CHECK(cursor.in_layer() == 40);
}

TEST_CASE("A new result keeps a playhead at the end and an In point at the beginning there", "[TimelineModel]")
{
    const TimelineModel before = uniform_model(100, 3, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(before);
    const TimelineAnchor anchor = cursor.anchor(before);

    const TimelineModel after = uniform_model(120, 3, 1.f);
    cursor.restore(after, anchor);

    CHECK(cursor.playhead() == after.moves_count() - 1);
    CHECK(cursor.in_layer() == 0);
}

TEST_CASE("Playback covers print time at the chosen multiple of real time", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(10, 10, 4.f);
    TimelinePosition      cursor;
    cursor.set_playhead(model, 0);
    TimelinePlayback playback;
    playback.set_speed(90.0);

    playback.start(model, cursor);
    for (int frame = 0; frame < 10; ++frame)
        playback.advance(model, cursor, 0.1);

    // From the end of the first move, at 4 s, through 90 s of the print: the move from 92 s to 96 s.
    CHECK(cursor.playhead() == 23);
    CHECK(cursor.playhead_layer(model) == 2);
    CHECK(playback.playing());
}

TEST_CASE("A frame after a pause in drawing moves playback on by one step at most", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(10, 10, 4.f);
    TimelinePosition      cursor;
    cursor.set_playhead(model, 0);
    TimelinePlayback playback;
    playback.set_speed(10.0);

    playback.start(model, cursor);
    playback.advance(model, cursor, 10.0);

    CHECK_THAT(playback.time(), WithinAbs(4.0 + 10.0 * TimelinePlayback::MAX_STEP_SECONDS, 1e-9));
    CHECK(cursor.playhead() == 1);
}

TEST_CASE("Playback stops on the last move of the print", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(3, 3, 1.f);
    TimelinePosition      cursor;
    cursor.set_playhead(model, 0);
    TimelinePlayback playback;
    playback.set_speed(1000.0);

    playback.start(model, cursor);
    playback.advance(model, cursor, 0.1);

    CHECK(cursor.playhead() == model.moves_count() - 1);
    CHECK_FALSE(playback.playing());
}

TEST_CASE("Playback started at the end begins at the first move of the In point's layer", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(10, 3, 1.f);
    TimelinePosition      cursor;
    cursor.show_all(model);
    cursor.set_in_layer(model, 4);
    TimelinePlayback playback;

    playback.start(model, cursor);

    CHECK(cursor.playhead() == model.layer_first_move(4));
    CHECK(playback.playing());
}

TEST_CASE("The ruler steps on round times with room between the divisions", "[TimelineModel]")
{
    const double              hour_and_half = 5400.0;
    const std::vector<double> ticks         = time_ruler_divisions(hour_and_half, 1900.0, 150.0);

    REQUIRE(ticks.size() >= 2);
    CHECK_THAT(ticks[1] - ticks[0], WithinAbs(600.0, 1e-9));
    CHECK(ticks.back() <= hour_and_half);

    const std::vector<double> day = time_ruler_divisions(24.0 * 3600.0 + 1872.0, 1900.0, 150.0);
    REQUIRE(day.size() >= 2);
    CHECK_THAT(day[1] - day[0], WithinAbs(2.0 * 3600.0, 1e-9));
}

TEST_CASE("A filament change survives a plate printed by object shown before its own", "[TimelineMarks]")
{
    using namespace Slic3r::CustomGCode;
    TimelineMarks marks;
    marks.set_layers_z({0.2, 0.4, 0.6});
    marks.set_extruder_colors({"#FF0000", "#00FF00"});
    marks.set_sequential(true);
    marks.set_mode(MultiAsSingle, -1, true, false);
    marks.set(marks_info({}), false);
    marks.take_change();

    marks.set_mode(MultiAsSingle, -1, true, false);
    marks.set_sequential(false);
    marks.set(marks_info({Item{0.4, ToolChange, 2, "#00FF00", ""}}), false);

    REQUIRE(marks.info().gcodes.size() == 1);
    CHECK(marks.info().gcodes.front().type == ToolChange);
    CHECK_FALSE(marks.take_change().has_value());
}

TEST_CASE("A print by object or in spiral vase drops the marks as the layer slider does", "[TimelineMarks]")
{
    using namespace Slic3r::CustomGCode;
    TimelineMarks marks;
    marks.set_layers_z({0.2, 0.4, 0.6});
    marks.set_extruder_colors({"#FF0000"});

    const bool by_object = GENERATE(true, false);
    marks.set_mode(SingleExtruder, -1, true, !by_object);
    marks.set_sequential(by_object);
    marks.set(marks_info({Item{0.4, PausePrint, 1, "", ""}}), false);

    CHECK(marks.info().gcodes.empty());
    CHECK(marks.take_change() == std::optional<Type>(Unknown));
}

TEST_CASE("A mark with a colour that does not read leaves out the digits it cannot read", "[TimelineMarks]")
{
    using namespace Slic3r::CustomGCode;
    TimelineMarks marks;
    marks.set_layers_z({0.2, 0.4});
    marks.set_extruder_colors({"#FF0000"});
    marks.set_mode(SingleExtruder, -1, true, false);
    marks.set(marks_info({Item{0.4, ColorChange, 1, "#GG0000", ""}}), false);

    const Slic3r::GUI::CanvasUi::Color color = marks.color(marks.at(1));
    CHECK(color == Slic3r::GUI::CanvasUi::Color(0.f, 0.f, 0.f));
}

TEST_CASE("The single layer mode stays on through a new result with the same moves", "[TimelineModel]")
{
    PreviewTimeline timeline;
    timeline.set_moves(uniform_moves(5, 3, 1.f));
    timeline.jump_to_layer(2);
    timeline.toggle_single_layer();

    timeline.set_moves(uniform_moves(5, 3, 1.f));

    CHECK(timeline.single_layer());
    CHECK(timeline.in_layer() == 2);
    CHECK(timeline.playhead_layer() == 2);
}

TEST_CASE("A layer printed with two filaments has their spans in print order", "[TimelineModel]")
{
    TimelineMoves moves = uniform_moves(3, 4, 1.f);
    moves.filaments     = {0, 0, 0, 0, 1, 1, 0, 0, 2, 2, 2, 2};
    TimelineModel model;
    model.set(moves);

    const std::vector<TimelineSpan> spans = model.filament_spans(1);
    REQUIRE(spans.size() == 2);
    CHECK(spans[0].value == 1);
    CHECK(spans[0].end_move == 6);
    CHECK(spans[1].value == 0);
    CHECK(model.filaments() == std::vector<uint8_t>{0, 1, 2});
    CHECK(model.layer_prints_filament(0, 0));
    CHECK_FALSE(model.layer_prints_filament(0, 1));
    CHECK(model.layer_prints_filament(1, 1));
    CHECK_FALSE(model.layer_prints_filament(2, 0));
    CHECK(model.layer_prints_filament(2, 2));
}

TEST_CASE("A print without filaments of its moves knows one filament and no spans of them", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(2, 3, 1.f);
    CHECK(model.filaments() == std::vector<uint8_t>{0});
    CHECK(model.filament_spans(0).empty());
}

TEST_CASE("The seconds of the line types of a layer come the longest first", "[TimelineModel]")
{
    TimelineMoves moves;
    moves.layer_first_moves = {0};
    moves.layer_z           = {0.2f};
    moves.durations         = {1.f, 2.f, 4.f, 1.f};
    moves.last_vertices     = {0, 1, 2, 3};
    moves.roles             = {3, 5, 3, 5};
    TimelineModel model;
    model.set(moves);

    const auto times = model.role_times(0);
    REQUIRE(times.size() == 2);
    CHECK(times[0].first == 3);
    CHECK_THAT(times[0].second, WithinAbs(5.0, 1e-9));
    CHECK(times[1].first == 5);
    CHECK_THAT(times[1].second, WithinAbs(3.0, 1e-9));
}

TEST_CASE("A long layer shows on a column of the overview that several layers share", "[TimelineModel]")
{
    // A hundred layers of a second, the thirteenth of two, early in the second of ten columns, away from its middle.
    std::vector<std::vector<float>> layers(100, std::vector<float>{1.f});
    layers[12] = {2.f};
    const TimelineModel model = make_model(layers);

    const auto columns = model.overview_columns(10);
    REQUIRE(columns.size() == 10);
    CHECK_THAT(columns[1].longest, WithinAbs(2.0, 1e-9));
    CHECK_THAT(columns[0].longest, WithinAbs(1.0, 1e-9));
    CHECK_THAT(columns[2].longest, WithinAbs(1.0, 1e-9));
    CHECK(model.overview_columns(0).empty());
}

TEST_CASE("A range field takes a layer number or a height", "[TimelineModel]")
{
    // Layers at 0.2, 0.4 ... 10.0 mm.
    const TimelineModel model = uniform_model(50, 2, 1.f);
    CHECK(parse_layer_entry("30", model) == std::optional<size_t>(29));
    CHECK(parse_layer_entry(" 1 ", model) == std::optional<size_t>(0));
    CHECK(parse_layer_entry("7.8", model) == std::optional<size_t>(38));
    CHECK(parse_layer_entry("7,8mm", model) == std::optional<size_t>(38));
    CHECK(parse_layer_entry("8 mm", model) == std::optional<size_t>(39));
    CHECK(parse_layer_entry("99.0", model) == std::optional<size_t>(49));
    CHECK_FALSE(parse_layer_entry("0", model).has_value());
    CHECK_FALSE(parse_layer_entry("51", model).has_value());
    CHECK_FALSE(parse_layer_entry("abc", model).has_value());
    CHECK_FALSE(parse_layer_entry("", model).has_value());
    CHECK_FALSE(parse_layer_entry("1.2.3", model).has_value());
    CHECK_FALSE(parse_layer_entry("99999999999", model).has_value());
    CHECK_FALSE(parse_layer_entry("mm", model).has_value());
    CHECK(parse_layer_entry(".6", model) == std::optional<size_t>(2));
    CHECK(parse_layer_entry("5.", model) == std::optional<size_t>(24));
    CHECK(parse_layer_entry("0.0mm", model) == std::optional<size_t>(0));
    CHECK(parse_layer_entry("7.8MM", model) == std::optional<size_t>(38));
    CHECK(parse_layer_entry("123456789", model) == std::nullopt);
    CHECK_FALSE(parse_layer_entry("1234567890", model).has_value());
}

TEST_CASE("A height is read with a point whatever the decimal mark of the system", "[TimelineModel]")
{
    const TimelineModel model = uniform_model(50, 2, 1.f);
    const std::string   saved = std::setlocale(LC_NUMERIC, nullptr);
    bool                comma = false;
    for (const char* name : {"de_DE.UTF-8", "de_DE.utf8", "de-DE", "German_Germany.1252"})
        if (std::setlocale(LC_NUMERIC, name) != nullptr) {
            comma = true;
            break;
        }
    CHECK(parse_layer_entry("7.8", model) == std::optional<size_t>(38));
    CHECK(parse_layer_entry("7,8mm", model) == std::optional<size_t>(38));
    std::setlocale(LC_NUMERIC, saved.c_str());
    if (!comma)
        WARN("No locale with a decimal comma: the parse ran in the C locale.");
}

TEST_CASE("Whatever the user does to the playhead stops playback", "[TimelineModel]")
{
    PreviewTimeline timeline;
    timeline.set_moves(uniform_moves(5, 3, 1.f));
    const auto playing_after = [&](auto&& action) {
        timeline.jump_to_layer(0);
        timeline.toggle_playback();
        REQUIRE(timeline.playing());
        action();
        return timeline.playing();
    };
    CHECK_FALSE(playing_after([&] { timeline.set_range(1, 3); }));
    CHECK_FALSE(playing_after([&] { timeline.show_whole_print(); }));
    CHECK_FALSE(playing_after([&] { timeline.jump_to_move_in_layer(1); }));
    CHECK_FALSE(playing_after([&] { timeline.jump_to_layer(2); }));
    CHECK(timeline.playhead_layer() == 2);
}

TEST_CASE("A move of the playhead's layer is counted from its first and kept inside the layer", "[TimelineModel]")
{
    PreviewTimeline timeline;
    timeline.set_moves(uniform_moves(5, 3, 1.f));
    timeline.jump_to_layer(2);
    timeline.jump_to_move_in_layer(1);
    CHECK(timeline.playhead_move_in_layer() == 2);
    timeline.jump_to_move_in_layer(10);
    CHECK(timeline.playhead_move_in_layer() == 3);
    CHECK(timeline.playhead_layer() == 2);
}

TEST_CASE("The range popover shows the layers between its two, or its last alone, and either leaves the other mode", "[TimelineModel]")
{
    PreviewTimeline timeline;
    timeline.set_moves(uniform_moves(10, 3, 1.f));
    timeline.apply_range(7, 2, false);
    CHECK(timeline.in_layer() == 2);
    CHECK(timeline.playhead_layer() == 7);
    CHECK_FALSE(timeline.single_layer());

    timeline.apply_range(2, 5, true);
    CHECK(timeline.single_layer());
    CHECK(timeline.in_layer() == 5);
    CHECK(timeline.playhead_layer() == 5);

    timeline.apply_range(1, 4, false);
    CHECK_FALSE(timeline.single_layer());
    CHECK(timeline.in_layer() == 1);
    CHECK(timeline.playhead_layer() == 4);
}
