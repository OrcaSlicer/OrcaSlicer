#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/SpaceMouseCalibration.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::SpaceMouseCalibration;

namespace {

// ---- synthetic device (no external data) ----------------------------------------------------------------------------

struct SynthDevice
{
    std::array<int, 6> src{0, 1, 2, 3, 4, 5};  // raw axis feeding canonical c
    std::array<int, 6> sign{1, 1, 1, 1, 1, 1}; // per canonical c
    Raw rest{};
    std::array<int, 6> span_pos{300, 300, 300, 300, 300, 300}; // canonical direction
    std::array<int, 6> span_neg{300, 300, 300, 300, 300, 300};
    std::array<std::array<double, 6>, 6> crosstalk{}; // [c][r] raw units per unit deflection of c
    int noise = 1;                                    // ONLY rest samples alternate +noise/-noise
};

// One reading: raw[src[c]] += sign * round(d * span), plus cross-talk, plus (optionally) noise.
Raw reading(const SynthDevice& dev, const std::array<double, 6>& defl, int tick, bool noisy = false)
{
    std::array<double, 6> v{};
    for (int r = 0; r < 6; ++r)
        v[r] = dev.rest[r];
    for (int c = 0; c < 6; ++c) {
        const double d    = defl[c];
        const double span = d >= 0. ? dev.span_pos[c] : dev.span_neg[c];
        v[dev.src[c]] += dev.sign[c] * std::round(d * span);
        for (int r = 0; r < 6; ++r)
            v[r] += std::round(dev.crosstalk[c][r] * d);
    }
    if (noisy)
        for (int r = 0; r < 6; ++r)
            v[r] += (tick % 2 != 0) ? dev.noise : -dev.noise;
    Raw out{};
    for (int r = 0; r < 6; ++r)
        out[r] = int(std::lround(v[r]));
    return out;
}

std::array<double, 6> deflection_of(int step, double level)
{
    std::array<double, 6> d{};
    d[step / 2] = (step % 2 == 0 ? 1. : -1.) * level;
    return d;
}

Raw uniform_offset(const SynthDevice& dev, int offset)
{
    Raw r = dev.rest;
    for (int& v : r)
        v += offset;
    return r;
}

// A complete recording as the wizard would collect it.
Recording record(const SynthDevice& dev, double touch_offset = 6.)
{
    Recording rec;
    for (int i = 0; i < 200; ++i)
        rec.rest.push_back(reading(dev, {}, i, true));
    for (int i = 0; i < 100; ++i)
        rec.touch.push_back(uniform_offset(dev, int(touch_offset)));
    for (int s = 0; s < StepCount; ++s) {
        for (int i = 0; i < 10; ++i)
            rec.held[s].push_back(reading(dev, deflection_of(s, 0.5 + 0.49 * i / 9.), 0));
        for (int i = 0; i < 60; ++i)
            rec.held[s].push_back(reading(dev, deflection_of(s, 1.), 0));
        for (int i = 0; i < 20; ++i)
            rec.after_release[s].push_back(reading(dev, {}, 0));
    }
    return rec;
}

// 100 Hz timeline for the Wizard.
struct Timeline
{
    std::vector<std::pair<double, Raw>> samples;
    int tick = 0;

    void push(const Raw& raw)
    {
        samples.emplace_back(tick * 0.01, raw);
        ++tick;
    }
    void rest_noisy(const SynthDevice& dev, double seconds)
    {
        for (int i = 0, n = int(std::lround(seconds * 100)); i < n; ++i)
            push(reading(dev, {}, tick, true));
    }
    void still(const SynthDevice& dev, double seconds)
    {
        for (int i = 0, n = int(std::lround(seconds * 100)); i < n; ++i)
            push(reading(dev, {}, tick));
    }
    void touch(const SynthDevice& dev, double seconds, int offset = 6)
    {
        for (int i = 0, n = int(std::lround(seconds * 100)); i < n; ++i)
            push(uniform_offset(dev, offset));
    }
    // 0.1 s ramp (0.5..0.99 of full) and then hold_s at full deflection.
    void motion(const SynthDevice& dev, int step, double hold_s)
    {
        for (int i = 0; i < 10; ++i)
            push(reading(dev, deflection_of(step, 0.5 + 0.49 * i / 9.), 0));
        for (int i = 0, n = int(std::lround(hold_s * 100)); i < n; ++i)
            push(reading(dev, deflection_of(step, 1.), 0));
    }
    // Like motion(), but to a given fraction of full deflection.
    void motion_to(const SynthDevice& dev, int step, double level, double hold_s)
    {
        for (int i = 0; i < 10; ++i)
            push(reading(dev, deflection_of(step, level * (0.5 + 0.49 * i / 9.)), 0));
        for (int i = 0, n = int(std::lround(hold_s * 100)); i < n; ++i)
            push(reading(dev, deflection_of(step, level), 0));
    }
    void level(const SynthDevice& dev, int step, double lvl, double seconds)
    {
        for (int i = 0, n = int(std::lround(seconds * 100)); i < n; ++i)
            push(reading(dev, deflection_of(step, lvl), 0));
    }
    void prelude(const SynthDevice& dev, int touch_offset = 6)
    {
        rest_noisy(dev, 1.6);
        touch(dev, 3.1, touch_offset);
    }
    void step(const SynthDevice& dev, int s, double hold_s = 0.6)
    {
        still(dev, 0.2);
        motion(dev, s, hold_s);
        still(dev, 0.6);
    }
};

// Feeds a timeline into the wizard; returns the stage sequence (consecutive duplicates removed).
// With confirm (default) the user clicks Confirm the moment it becomes available; without, nothing but the test advances.
std::vector<Stage> feed_all(Wizard& wiz, const Timeline& tl, size_t from = 0, std::vector<int>* steps_seen = nullptr, bool confirm = true)
{
    std::vector<Stage> stages;
    for (size_t i = from; i < tl.samples.size(); ++i) {
        wiz.feed(tl.samples[i].second, tl.samples[i].first);
        if (confirm && wiz.can_confirm())
            wiz.confirm(tl.samples[i].first);
        if (stages.empty() || stages.back() != wiz.stage())
            stages.push_back(wiz.stage());
        if (steps_seen != nullptr && wiz.stage() == Stage::Motion && (steps_seen->empty() || steps_seen->back() != wiz.step()))
            steps_seen->push_back(wiz.step());
    }
    return stages;
}

// A wizard that has finished Rest and Touch and waits in Motion step 0. tl holds the samples fed so far.
Wizard wizard_in_motion(const SynthDevice& dev, Timeline& tl)
{
    tl.prelude(dev);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    REQUIRE(wiz.stage() == Stage::Motion);
    REQUIRE(wiz.step() == 0);
    return wiz;
}

Calibration ideal_cal(int rest = 0, int dead_zone = 10, int full_neg = 300, int full_pos = 300)
{
    Calibration cal;
    for (int r = 0; r < 6; ++r)
        cal.axes[r] = AxisCalibration{rest, dead_zone, full_neg, full_pos};
    return cal;
}

const char* example_text = "v1;12,9,280,300;-7,6,300,300;3,6,300,300;0,6,300,300;5,6,250,260;0,1,0,0";

std::string join_entries(const std::vector<std::string>& entries, const std::string& version = "v1")
{
    std::string out = version;
    for (const std::string& e : entries)
        out += ";" + e;
    return out;
}

std::vector<std::string> base_entries() { return std::vector<std::string>(6, "0,6,300,300"); }

std::string with_entry(int index, const std::string& entry)
{
    std::vector<std::string> e = base_entries();
    e[index]                   = entry;
    return join_entries(e);
}

void check_usable_and_round_trips(const SolveResult& res)
{
    REQUIRE(res.error == Error::None);
    REQUIRE(res.calibration.has_value());
    CHECK(is_usable(*res.calibration));
    const std::optional<Calibration> back = from_string(to_string(*res.calibration));
    REQUIRE(back.has_value());
    CHECK(*back == *res.calibration);
}

} // namespace

// ---- [Format] -------------------------------------------------------------------------------------------------------

TEST_CASE("A calibration survives a round trip through its string", "[SpaceMouseCalibration][Format]")
{
    const std::optional<Calibration> cal = from_string(example_text);
    REQUIRE(cal.has_value());
    CHECK(cal->axes[0].rest == 12);
    CHECK(cal->axes[1].rest == -7);
    CHECK(cal->axes[4].full_neg == 250);
    CHECK_FALSE(cal->axes[5].calibrated());
    CHECK(to_string(*cal) == std::string(example_text));
    const std::optional<Calibration> again = from_string(to_string(*cal));
    REQUIRE(again.has_value());
    CHECK(*again == *cal);
}

TEST_CASE("Malformed or unsafe calibration strings are rejected", "[SpaceMouseCalibration][Format]")
{
    const std::string good = "0,6,300,300";
    const std::string none = "0,1,0,0";
    const std::string text =
        GENERATE_COPY(std::string(""), join_entries(base_entries(), "v2"),
                      join_entries(std::vector<std::string>(5, good)), join_entries(std::vector<std::string>(7, good)),
                      with_entry(1, "0,a,300,300"), with_entry(1, "0,6,300,300x"), with_entry(1, "0,6,300"),
                      with_entry(1, "40000,6,300,300"),  // rest out of range
                      with_entry(1, "0,0,300,300"),      // dead zone 0
                      with_entry(1, "0,6,0,300"),        // one direction missing
                      with_entry(1, "0,6,11,300"),       // a touch could reach full speed
                      with_entry(1, "0,6,20,300"),       // one direction twelve times weaker, ratio above the limit
                      join_entries(std::vector<std::string>(6, none)));
    INFO("text: " << text);
    CHECK_FALSE(from_string(text).has_value());
}

TEST_CASE("A missing calibration key reads as not calibrated", "[SpaceMouseCalibration][Format]")
{ CHECK_FALSE(from_string("").has_value()); }

TEST_CASE("The 90th percentile picks the sorted value at floor of 0.9 times n minus one", "[SpaceMouseCalibration][Format]")
{
    CHECK(p90({}) == 0.);
    CHECK(p90({5.}) == 5.);
    std::vector<double> v;
    for (int i = 10; i >= 0; --i)
        v.push_back(i); // 0..10, n = 11, index floor(0.9*10) = 9
    CHECK(p90(v) == 9.);
}

TEST_CASE("Rest statistics report the mean and the widest deviation per raw axis", "[SpaceMouseCalibration][Format]")
{
    const RestStats st = rest_stats({Raw{10, 0, 0, 0, 0, 0}, Raw{14, 0, 0, 0, 0, 0}, Raw{12, 0, 0, 0, 0, 0}});
    CHECK(st.mean[0] == Catch::Approx(12.).margin(1e-9));
    CHECK(st.wander[0] == Catch::Approx(2.).margin(1e-9));
    CHECK(st.wander[1] == Catch::Approx(1.).margin(1e-9)); // never below 1
}

// ---- [Correct] ------------------------------------------------------------------------------------------------------

TEST_CASE("The rest reading gives zero on every axis", "[SpaceMouseCalibration][Correct]")
{
    Calibration cal = ideal_cal();
    const Raw rest{12, -7, 3, 0, 5, -2};
    for (int r = 0; r < 6; ++r)
        cal.axes[r].rest = rest[r];
    const Values v = correct(cal, rest);
    for (int r = 0; r < 6; ++r) {
        INFO("axis " << r << " got " << v[r]);
        CHECK(v[r] == 0.);
    }
}

TEST_CASE("Readings inside the dead zone give zero", "[SpaceMouseCalibration][Correct]")
{
    const Calibration cal = ideal_cal(0, 10);
    const int off         = GENERATE(-10, -5, 5, 10);
    const Values v        = correct(cal, Raw{off, off, off, off, off, off});
    INFO("offset " << off << " got " << v[0]);
    CHECK(v[0] == 0.);
}

TEST_CASE("Full deflection gives the mean full scale of the group in each direction", "[SpaceMouseCalibration][Correct]")
{
    Calibration cal = ideal_cal(0, 10, 300, 300);
    cal.axes[0].full_neg = 200; // translation: (250 + 300 + 300) / 3, rotation stays 300
    const double mean = 850. / 3.;
    CHECK(correct(cal, Raw{300, 0, 0, 0, 0, 0})[0] == Catch::Approx(mean).margin(1e-9));
    CHECK(correct(cal, Raw{-200, 0, 0, 0, 0, 0})[0] == Catch::Approx(-mean).margin(1e-9));
    CHECK(correct(cal, Raw{0, -300, 0, 0, 0, 0})[1] == Catch::Approx(-mean).margin(1e-9));
    CHECK(correct(cal, Raw{0, 0, 0, 300, 0, 0})[3] == Catch::Approx(300.).margin(1e-9));
}

TEST_CASE("Output grows monotonically up to the cap", "[SpaceMouseCalibration][Correct]")
{
    const Calibration cal = ideal_cal(0, 10, 300, 300);
    double prev           = 0.;
    for (int off = 0; off <= 600; ++off) {
        const double v = correct(cal, Raw{off, 0, 0, 0, 0, 0})[0];
        INFO("offset " << off << " got " << v << " after " << prev);
        CHECK(v >= prev);
        CHECK(v - prev < 2.);
        prev = v;
    }
    CHECK(correct(cal, Raw{3000, 0, 0, 0, 0, 0})[0] == Catch::Approx(MaxOutput / FullScale * 300.).margin(1e-9));
}

TEST_CASE("An axis that is not calibrated passes through", "[SpaceMouseCalibration][Correct]")
{
    const Raw raw{-32768, 32767, 7, -1, 0, 350};
    const Values none = correct(Calibration{}, raw);
    for (int r = 0; r < 6; ++r)
        CHECK(none[r] == raw[r]);

    Calibration cal = ideal_cal();
    cal.axes[2]     = AxisCalibration{};
    const Values v  = correct(cal, raw);
    CHECK(v[2] == 7.);
    CHECK(std::isfinite(v[0]));
    CHECK(std::abs(v[0]) <= MaxOutput);
}

// ---- [Solve] --------------------------------------------------------------------------------------------------------

TEST_CASE("An ideal device solves to the identity", "[SpaceMouseCalibration][Solve]")
{
    const SolveResult res = solve(record(SynthDevice{}));
    check_usable_and_round_trips(res);
    for (int c = 0; c < 6; ++c) {
        const AxisCalibration& a = res.calibration->axes[c];
        INFO("axis " << c);
        CHECK(a.rest == 0);
        CHECK(a.full_neg == 300);
        CHECK(a.full_pos == 300);
        CHECK(a.dead_zone == 6);
    }
}

TEST_CASE("A permuted and reversed device is recovered", "[SpaceMouseCalibration][Solve]")
{
    SynthDevice dev;
    dev.src               = {1, 0, 2, 5, 3, 4};
    dev.sign              = {1, -1, 1, 1, -1, 1};
    dev.span_pos[0]       = 280;
    dev.rest              = {12, -7, 3, 0, 5, -2}; // per raw axis
    const SolveResult res = solve(record(dev));
    check_usable_and_round_trips(res);
    for (int c = 0; c < 6; ++c) {
        const AxisCalibration& a = res.calibration->axes[dev.src[c]];
        INFO("motion axis " << c);
        CHECK(a.rest == dev.rest[dev.src[c]]);
        const int raw_up   = dev.sign[c] > 0 ? dev.span_pos[c] : dev.span_neg[c];
        const int raw_down = dev.sign[c] > 0 ? dev.span_neg[c] : dev.span_pos[c];
        CHECK(a.full_pos == raw_up);
        CHECK(a.full_neg == raw_down);
    }
    CHECK(res.calibration->axes[1].full_pos == 280);
}

TEST_CASE("Cross-talk does not steal an axis", "[SpaceMouseCalibration][Solve]")
{
    SynthDevice dev;
    dev.crosstalk[0][4] = 340; // sliding X also moves raw 4 by 340, while X moves raw 0 by 300
    dev.span_pos[4] = dev.span_neg[4] = 350;
    const SolveResult res             = solve(record(dev));
    REQUIRE(res.calibration.has_value());
    CHECK(res.calibration->axes[0].full_pos == 300);
    CHECK(res.calibration->axes[4].full_pos == 350);
}

TEST_CASE("A drifting rest is re-centred from readings after release", "[SpaceMouseCalibration][Solve]")
{
    Recording rec = record(SynthDevice{});
    for (auto& steps : rec.after_release)
        for (Raw& r : steps)
            for (int& v : r)
                v = 5;
    const SolveResult res = solve(rec);
    check_usable_and_round_trips(res);
    for (int c = 0; c < 6; ++c) {
        INFO("axis " << c);
        CHECK(res.calibration->axes[c].rest == 2); // middle of -1..+5
    }
    const Values v = correct(*res.calibration, Raw{5, 5, 5, 5, 5, 5});
    for (int c = 0; c < 6; ++c)
        CHECK(v[c] == 0.);
}

TEST_CASE("The dead zone follows the resting hand, bounded by the full scale", "[SpaceMouseCalibration][Solve]")
{
    const auto row        = GENERATE(table<int, int>({{15, 15}, {200, 75}, {0, 1}}));
    const int offset      = std::get<0>(row);
    const int expected    = std::get<1>(row);
    const SolveResult res = solve(record(SynthDevice{}, offset));
    REQUIRE(res.calibration.has_value());
    INFO("touch offset " << offset);
    for (int c = 0; c < 6; ++c)
        CHECK(res.calibration->axes[c].dead_zone == expected);
}

TEST_CASE("A missing motion is reported by step", "[SpaceMouseCalibration][Solve]")
{
    Recording rec = record(SynthDevice{});
    rec.held[7].clear();
    const SolveResult res = solve(rec);
    CHECK(res.error == Error::NotRecorded);
    CHECK(res.index == 7);
}

TEST_CASE("An axis with too little travel is reported", "[SpaceMouseCalibration][Solve]")
{
    SynthDevice dev;
    dev.span_pos[5] = dev.span_neg[5] = 1;
    const SolveResult res             = solve(record(dev));
    CHECK(res.error == Error::NoResponse);
    CHECK(res.index == 5);
}

TEST_CASE("An axis much weaker than the others is reported", "[SpaceMouseCalibration][Solve]")
{
    SynthDevice dev;
    dev.span_pos[3] = dev.span_neg[3] = 20;
    const SolveResult res             = solve(record(dev));
    CHECK(res.error == Error::NoResponse);
    CHECK(res.index == 3);
}

TEST_CASE("Skipping every axis is an error", "[SpaceMouseCalibration][Solve]")
{
    Recording rec = record(SynthDevice{});
    rec.skipped.fill(true);
    CHECK(solve(rec).error == Error::AllSkipped);
}

TEST_CASE("A skipped axis is not calibrated and the others still solve", "[SpaceMouseCalibration][Solve]")
{
    Recording rec  = record(SynthDevice{});
    rec.skipped[3] = true;
    rec.held[6].clear();
    rec.held[7].clear();
    const SolveResult res = solve(rec);
    check_usable_and_round_trips(res);
    CHECK_FALSE(res.calibration->axes[3].calibrated());
    for (int c : {0, 1, 2, 4, 5})
        CHECK(res.calibration->axes[c].calibrated());
}

TEST_CASE("Every solve result is usable and round-trips", "[SpaceMouseCalibration][Solve]")
{
    SynthDevice permuted;
    permuted.src  = {2, 0, 1, 4, 5, 3};
    permuted.sign = {-1, 1, 1, -1, 1, 1};
    SynthDevice crossy;
    crossy.crosstalk[1][2] = 120;
    check_usable_and_round_trips(solve(record(SynthDevice{})));
    check_usable_and_round_trips(solve(record(permuted)));
    check_usable_and_round_trips(solve(record(crossy)));
}

// ---- [Wizard] -------------------------------------------------------------------------------------------------------

TEST_CASE("The wizard walks through every stage for a full recording", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.prelude(dev);
    for (int s = 0; s < StepCount; ++s)
        tl.step(dev, s);

    Wizard wiz;
    CHECK(wiz.stage() == Stage::Intro);
    wiz.start(tl.samples.front().first);
    CHECK(wiz.stage() == Stage::Rest);
    std::vector<int> steps;
    const std::vector<Stage> stages = feed_all(wiz, tl, 0, &steps);
    const std::vector<Stage> expected{Stage::Rest, Stage::Touch, Stage::Motion, Stage::Review};
    CHECK(stages == expected);
    std::vector<int> all_steps;
    for (int s = 0; s < StepCount; ++s)
        all_steps.push_back(s);
    CHECK(steps == all_steps);
    REQUIRE(wiz.stage() == Stage::Review);
    const SolveResult& res = wiz.result();
    REQUIRE(res.calibration.has_value());
    for (int c = 0; c < 6; ++c) {
        const AxisCalibration& a = res.calibration->axes[c];
        INFO("axis " << c);
        CHECK(a.rest == 0);
        CHECK(a.full_neg == 300);
        CHECK(a.full_pos == 300);
        CHECK(a.dead_zone == 6);
    }
}

TEST_CASE("A motion released too early restarts the step", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.prelude(dev);
    tl.still(dev, 0.2);
    tl.motion(dev, 0, 0.2); // too short
    tl.still(dev, 0.6);
    const size_t after_first = tl.samples.size();
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    CHECK(wiz.stage() == Stage::Motion);
    CHECK(wiz.step() == 0);
    CHECK(wiz.early_releases() == 1);

    Timeline more;
    more.tick = int(after_first);
    more.motion(dev, 0, 0.6);
    more.still(dev, 0.6);
    feed_all(wiz, more);
    CHECK(wiz.step() == 1);
    CHECK(wiz.early_releases() == 0);
}

TEST_CASE("Back clears the previous step", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.prelude(dev);
    for (int s = 0; s < 3; ++s)
        tl.step(dev, s);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    REQUIRE(wiz.stage() == Stage::Motion);
    REQUIRE(wiz.step() == 3);
    wiz.back();
    CHECK(wiz.step() == 2);
    CHECK_FALSE(wiz.can_confirm());
    CHECK_FALSE(wiz.holding());
    CHECK(wiz.early_releases() == 0);

    Timeline replay;
    replay.tick = int(tl.samples.size());
    for (int s = 2; s < StepCount; ++s)
        replay.step(dev, s);
    feed_all(wiz, replay);
    REQUIRE(wiz.stage() == Stage::Review);
    REQUIRE(wiz.result().calibration.has_value());
    for (int r = 0; r < 6; ++r)
        CHECK(wiz.result().calibration->axes[r].calibrated());
}

TEST_CASE("Skip drops both directions of an axis", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.prelude(dev);
    for (int s = 0; s < 6; ++s)
        tl.step(dev, s);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    REQUIRE(wiz.step() == 6);
    wiz.skip_axis();
    CHECK(wiz.step() == 8);
    CHECK_FALSE(wiz.can_confirm());

    Timeline rest;
    rest.tick = int(tl.samples.size());
    for (int s = 8; s < StepCount; ++s)
        rest.step(dev, s);
    feed_all(wiz, rest);
    REQUIRE(wiz.stage() == Stage::Review);
    REQUIRE(wiz.result().calibration.has_value());
    CHECK_FALSE(wiz.result().calibration->axes[3].calibrated());
    CHECK(wiz.result().calibration->axes[4].calibrated());
}

TEST_CASE("A hand left resting after the motion counts as release", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.prelude(dev);
    tl.still(dev, 0.2);
    tl.motion(dev, 0, 0.6);
    tl.level(dev, 0, 0.4, 0.6); // 40% of the peak, steady
    tl.still(dev, 0.6);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    CHECK(wiz.stage() == Stage::Motion);
    CHECK(wiz.step() == 1);
    CHECK(wiz.early_releases() == 0);
}

TEST_CASE("A failed solve shows the error and start over measures the rest again", "[SpaceMouseCalibration][Wizard]")
{
    SynthDevice dev;
    dev.span_pos[5] = dev.span_neg[5] = 3; // above the hold threshold, below twice the rest wander
    Timeline tl;
    tl.prelude(dev, 0);
    for (int s = 0; s < StepCount; ++s)
        tl.step(dev, s);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    REQUIRE(wiz.stage() == Stage::Failed);
    CHECK(wiz.result().error == Error::NoResponse);
    CHECK(wiz.result().index == 5);
    wiz.start(0.);
    CHECK(wiz.stage() == Stage::Rest);
}

namespace {

// Runs a whole wizard on a device whose Z motion is too weak, so that it ends in Failed with index 2.
Wizard wizard_with_weak_z(Timeline& tl)
{
    SynthDevice weak;
    weak.span_pos[2] = weak.span_neg[2] = 3;
    tl.prelude(weak, 0);
    for (int s = 0; s < StepCount; ++s)
        tl.step(weak, s);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl);
    return wiz;
}

} // namespace

TEST_CASE("A failed motion can be redone on its own", "[SpaceMouseCalibration][Wizard]")
{
    Timeline tl;
    Wizard wiz = wizard_with_weak_z(tl);
    REQUIRE(wiz.stage() == Stage::Failed);
    REQUIRE(wiz.result().error == Error::NoResponse);
    REQUIRE(wiz.result().index == 2);
    REQUIRE(wiz.can_redo());

    wiz.redo();
    REQUIRE(wiz.stage() == Stage::Motion);
    CHECK(wiz.step() == 4);
    CHECK_FALSE(wiz.can_confirm());
    CHECK_FALSE(wiz.can_back()); // the other motions are done

    const SynthDevice dev;
    Timeline again;
    again.tick = int(tl.samples.size());
    again.step(dev, 4);
    feed_all(wiz, again);
    REQUIRE(wiz.step() == 5);
    CHECK(wiz.can_back());
    wiz.back();
    CHECK(wiz.step() == 4);
    wiz.back();
    CHECK(wiz.step() == 4);

    Timeline both;
    both.tick = int(tl.samples.size() + again.samples.size());
    both.step(dev, 4);
    both.step(dev, 5);
    feed_all(wiz, both);
    REQUIRE(wiz.stage() == Stage::Review);
    REQUIRE(wiz.result().calibration.has_value());
    for (int r = 0; r < 6; ++r)
        CHECK(wiz.result().calibration->axes[r].calibrated());
}

TEST_CASE("Skipping the redone motion finishes the calibration without it", "[SpaceMouseCalibration][Wizard]")
{
    Timeline tl;
    Wizard wiz = wizard_with_weak_z(tl);
    REQUIRE(wiz.can_redo());
    wiz.redo();
    wiz.skip_axis();
    REQUIRE(wiz.stage() == Stage::Review);
    REQUIRE(wiz.result().calibration.has_value());
    CHECK_FALSE(wiz.result().calibration->axes[2].calibrated());
    CHECK(wiz.result().calibration->axes[3].calibrated());

    // A new run after a redo goes through all the motions again.
    wiz.start(0.);
    const SynthDevice dev;
    Timeline full;
    full.prelude(dev);
    for (int s = 0; s < StepCount; ++s)
        full.step(dev, s);
    std::vector<int> steps;
    feed_all(wiz, full, 0, &steps);
    CHECK(steps.size() == size_t(StepCount));
    CHECK(wiz.stage() == Stage::Review);
}

TEST_CASE("Only a failed motion can be redone", "[SpaceMouseCalibration][Wizard]")
{
    Wizard wiz;
    CHECK_FALSE(wiz.can_redo());
    wiz.redo();
    CHECK(wiz.stage() == Stage::Intro);
    wiz.start(0.);
    for (int i = 0; i <= 160; ++i)
        wiz.feed(Raw{i % 2 != 0 ? 200 : -200, 0, 0, 0, 0, 0}, i * 0.01);
    REQUIRE(wiz.result().error == Error::NotStill);
    CHECK_FALSE(wiz.can_redo());
    wiz.redo();
    CHECK(wiz.stage() == Stage::Failed);
}

TEST_CASE("An axis moving during the rest stage fails the wizard", "[SpaceMouseCalibration][Wizard]")
{
    Wizard wiz;
    wiz.start(0.);
    for (int i = 0; i <= 160; ++i)
        wiz.feed(Raw{i % 2 != 0 ? 200 : -200, 0, 0, 0, 0, 0}, i * 0.01);
    CHECK(wiz.stage() == Stage::Failed);
    CHECK(wiz.result().error == Error::NotStill);
    CHECK_FALSE(wiz.can_confirm());
}

TEST_CASE("The rest stage keeps measuring until it has enough readings", "[SpaceMouseCalibration][Wizard]")
{
    Wizard wiz;
    wiz.start(0.);
    wiz.feed(Raw{}, 0.);
    wiz.feed(Raw{}, 1.6); // the rest time is over, but two readings are not enough
    CHECK(wiz.stage() == Stage::Rest);
    CHECK_FALSE(wiz.can_confirm());
    for (int i = 0; i < MinRestSamples; ++i)
        wiz.feed(Raw{}, 1.7 + i * 0.01);
    CHECK(wiz.can_confirm());
}

TEST_CASE("The rest stage waits for Confirm", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.rest_noisy(dev, 1.0);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl, 0, nullptr, false);
    CHECK_FALSE(wiz.can_confirm()); // 1.0 s of the 1.5 s rest time
    CHECK_FALSE(wiz.confirm(1.0));
    CHECK(wiz.stage() == Stage::Rest);

    tl.rest_noisy(dev, 2.0); // well past the rest time
    feed_all(wiz, tl, 100, nullptr, false);
    CHECK(wiz.stage() == Stage::Rest); // nothing advances on its own
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.stage() == Stage::Touch);
    CHECK_FALSE(wiz.can_confirm());
}

TEST_CASE("The touch stage waits for Confirm", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    tl.rest_noisy(dev, 1.6);
    Wizard wiz;
    wiz.start(0.);
    feed_all(wiz, tl); // confirms the rest stage as soon as it can
    REQUIRE(wiz.stage() == Stage::Touch);
    size_t fed = tl.samples.size();

    tl.touch(dev, 1.0);
    feed_all(wiz, tl, fed, nullptr, false);
    fed = tl.samples.size();
    CHECK_FALSE(wiz.can_confirm());
    CHECK_FALSE(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.stage() == Stage::Touch);

    tl.touch(dev, 2.5);
    feed_all(wiz, tl, fed, nullptr, false);
    CHECK(wiz.stage() == Stage::Touch); // nothing advances on its own
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.stage() == Stage::Motion);
    CHECK(wiz.step() == 0);
}

TEST_CASE("A motion waits for Confirm, however long the user takes", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    Wizard wiz    = wizard_in_motion(dev, tl);
    size_t fed    = tl.samples.size();
    auto feed_new = [&] {
        feed_all(wiz, tl, fed, nullptr, false);
        fed = tl.samples.size();
    };

    tl.still(dev, 0.5);
    feed_new();
    CHECK_FALSE(wiz.can_confirm()); // no motion yet
    CHECK_FALSE(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.step() == 0);

    tl.still(dev, 0.2);
    tl.motion(dev, 0, 0.6);
    tl.still(dev, 0.6);
    feed_new();
    CHECK(wiz.stage() == Stage::Motion);
    CHECK(wiz.step() == 0); // the motion is done and valid, but the wizard stays on it
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.measured_axis() == 0);
    CHECK(wiz.measured_peak() == Catch::Approx(300.).margin(2.));

    tl.still(dev, 2.0);
    feed_new();
    CHECK(wiz.step() == 0);
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.step() == 1);
    CHECK_FALSE(wiz.can_confirm());
}

TEST_CASE("Confirm is refused while the cap is held or released too early", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    Wizard wiz    = wizard_in_motion(dev, tl);
    size_t fed    = tl.samples.size();
    auto feed_new = [&] {
        feed_all(wiz, tl, fed, nullptr, false);
        fed = tl.samples.size();
    };

    tl.still(dev, 0.2);
    tl.motion(dev, 0, 0.2); // too short
    tl.still(dev, 0.6);
    feed_new();
    CHECK(wiz.early_releases() == 1);
    CHECK_FALSE(wiz.can_confirm());
    CHECK_FALSE(wiz.confirm(tl.samples.back().first));
    CHECK(wiz.step() == 0);

    tl.motion(dev, 0, 0.6); // still held at the end of the feed
    feed_new();
    CHECK(wiz.holding());
    CHECK_FALSE(wiz.can_confirm());

    tl.still(dev, 0.6);
    feed_new();
    CHECK(wiz.can_confirm());
}

TEST_CASE("Repeating a motion before Confirm replaces the measurement", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    Wizard wiz    = wizard_in_motion(dev, tl);
    size_t fed    = tl.samples.size();
    auto feed_new = [&](bool confirm) {
        feed_all(wiz, tl, fed, nullptr, confirm);
        fed = tl.samples.size();
    };

    tl.still(dev, 0.2);
    tl.motion(dev, 0, 0.6);
    tl.still(dev, 0.6);
    feed_new(false);
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.measured_peak() == Catch::Approx(300.).margin(2.));

    tl.motion_to(dev, 0, 0.7, 0.6); // a weaker second try replaces the first, it does not add to it
    tl.still(dev, 0.6);
    feed_new(false);
    CHECK(wiz.step() == 0);
    REQUIRE(wiz.can_confirm());
    CHECK(wiz.measured_peak() == Catch::Approx(210.).margin(3.));
    REQUIRE(wiz.confirm(tl.samples.back().first));

    for (int s = 1; s < StepCount; ++s)
        tl.step(dev, s);
    feed_new(true);
    REQUIRE(wiz.stage() == Stage::Review);
    REQUIRE(wiz.result().calibration.has_value());
    CHECK(wiz.result().calibration->axes[0].full_pos > 150);
    CHECK(wiz.result().calibration->axes[0].full_pos < 250);
    CHECK(wiz.result().calibration->axes[1].full_pos == 300);
}

TEST_CASE("The last Confirm ends in the review and a skip discards the waiting measurement", "[SpaceMouseCalibration][Wizard]")
{
    const SynthDevice dev;
    Timeline tl;
    Wizard wiz = wizard_in_motion(dev, tl);
    size_t fed = tl.samples.size();

    for (int s = 0; s < StepCount - 1; ++s)
        tl.step(dev, s);
    feed_all(wiz, tl, fed);
    fed = tl.samples.size();
    REQUIRE(wiz.step() == StepCount - 1);

    tl.step(dev, StepCount - 1);
    feed_all(wiz, tl, fed, nullptr, false);
    CHECK(wiz.stage() == Stage::Motion); // the last motion is measured but not accepted
    CHECK(wiz.step() == StepCount - 1);
    REQUIRE(wiz.can_confirm());
    REQUIRE(wiz.confirm(tl.samples.back().first));
    REQUIRE(wiz.stage() == Stage::Review);
    CHECK(wiz.result().calibration.has_value());

    // A measured but unconfirmed step is dropped by Skip.
    Timeline tl2;
    Wizard wiz2       = wizard_in_motion(dev, tl2);
    const size_t fed2 = tl2.samples.size();
    tl2.step(dev, 0);
    feed_all(wiz2, tl2, fed2, nullptr, false);
    REQUIRE(wiz2.can_confirm());
    wiz2.skip_axis();
    CHECK(wiz2.step() == 2);
    CHECK_FALSE(wiz2.can_confirm());
}
