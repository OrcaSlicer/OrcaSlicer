#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <random>
#include <ratio>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/FilamentGroup.hpp"
#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

namespace {

struct NozzleSpec
{
    std::string      diameter;
    NozzleVolumeType volume_type;
    int              extruder;
};

// A flush-mode grouping context for the nozzles given, with `filaments` filaments spread over `layers` layers.
FilamentGroupContext grouping_context(const std::vector<NozzleSpec> &nozzles, const std::vector<int> &capacity, int filaments, int layers,
                                      unsigned seed)
{
    std::mt19937 rng(seed);
    FilamentGroupContext ctx{};

    int extruders = 0;
    for (size_t g = 0; g < nozzles.size(); ++g) {
        MultiNozzleUtils::NozzleInfo info;
        info.diameter    = nozzles[g].diameter;
        info.volume_type = nozzles[g].volume_type;
        info.extruder_id = nozzles[g].extruder;
        info.group_id    = int(g);
        ctx.nozzle_info.nozzle_list.push_back(info);
        ctx.nozzle_info.extruder_nozzle_list[nozzles[g].extruder].push_back(int(g));
        extruders = std::max(extruders, nozzles[g].extruder + 1);
    }
    ctx.nozzle_info.per_nozzle_capacity = capacity;

    ctx.machine_info.max_group_size.assign(extruders, filaments);
    ctx.machine_info.prefer_non_model_filament.assign(extruders, false);
    ctx.machine_info.master_extruder_id = 0;
    ctx.machine_info.machine_filament_info.resize(extruders);

    std::uniform_real_distribution<float> flush(10.f, 600.f);
    std::vector<std::vector<float>> matrix(filaments, std::vector<float>(filaments, 0.f));
    for (int i = 0; i < filaments; ++i)
        for (int j = 0; j < filaments; ++j)
            if (i != j)
                matrix[i][j] = flush(rng);
    ctx.model_info.flush_matrix.assign(extruders, matrix);
    ctx.model_info.unprintable_filaments.resize(extruders);

    // Every filament prints on some layer; each layer prints two to four of them.
    std::uniform_int_distribution<int> pick(0, filaments - 1), per_layer(std::min(2, filaments), std::min(4, filaments));
    for (int layer = 0; layer < layers; ++layer) {
        std::set<unsigned int> used{unsigned(layer % filaments)};
        const int count = per_layer(rng);
        while (int(used.size()) < count)
            used.insert(unsigned(pick(rng)));
        ctx.model_info.layer_filaments.emplace_back(used.begin(), used.end());
    }

    std::uniform_int_distribution<int> channel(0, 255);
    for (int f = 0; f < filaments; ++f) {
        FilamentGroupUtils::FilamentInfo info;
        info.color = FilamentGroupUtils::Color(channel(rng), channel(rng), channel(rng));
        info.type  = "PLA";
        info.is_support = false;
        ctx.model_info.filament_info.push_back(info);
        ctx.model_info.filament_ids.push_back("GFA00");
    }

    ctx.group_info.total_filament_num = filaments;
    ctx.group_info.max_gap_threshold  = 0.01;
    ctx.group_info.mode               = FGMode::FlushMode;
    ctx.group_info.strategy           = FGStrategy::BestCost;
    ctx.group_info.filament_volume_map.assign(filaments, int(nvtHybrid));

    ctx.speed_info.change_time_params  = {14.5f, 14.5f, 29.f, 29.f};
    ctx.speed_info.ams_preload_enabled.assign(extruders, false);
    return ctx;
}

ExhaustiveSearch unlimited(bool skip_equivalent, bool respect_capacity)
{
    ExhaustiveSearch search;
    search.limit            = std::numeric_limits<long long>::max();
    search.skip_equivalent  = skip_equivalent;
    search.respect_capacity = respect_capacity;
    return search;
}

// Distinct groupings of n filaments onto the nozzles, counted by brute force: two assignments are the same grouping when
// each set of filaments sits on a nozzle of the same class. Only assignments within the capacities count, if asked.
long long brute_force_groupings(const std::vector<int> &klass, const std::vector<int> &capacity, int n, bool within_capacity)
{
    const int k = int(klass.size());
    std::set<std::vector<std::pair<int, std::vector<int>>>> seen;
    std::vector<int> labels(n, 0);
    long long total = 1;
    for (int i = 0; i < n; ++i)
        total *= k;
    for (long long index = 0; index < total; ++index) {
        long long rest = index;
        std::vector<std::vector<int>> on(k);
        for (int i = 0; i < n; ++i) {
            on[rest % k].push_back(i);
            rest /= k;
        }
        bool fits = true;
        for (int g = 0; g < k && within_capacity; ++g)
            if (g < int(capacity.size()) && capacity[g] >= 0 && int(on[g].size()) > capacity[g])
                fits = false;
        if (!fits)
            continue;
        std::vector<std::pair<int, std::vector<int>>> grouping;
        for (int g = 0; g < k; ++g)
            if (!on[g].empty())
                grouping.emplace_back(klass[g], on[g]);
        std::sort(grouping.begin(), grouping.end());
        seen.insert(grouping);
    }
    return (long long)seen.size();
}

const std::vector<NozzleSpec> KINDS = {{"0.4", nvtStandard, 0}, {"0.6", nvtHighFlow, 0}, {"0.4", nvtHighFlow, 0}};

} // namespace

TEST_CASE("The exhaustive search counts each grouping of identical nozzles once", "[FilamentGroup][Exhaustive]")
{
    std::mt19937 rng(7);
    for (int round = 0; round < 40; ++round) {
        const int k = std::uniform_int_distribution<int>(2, 5)(rng);
        const int n = std::uniform_int_distribution<int>(1, 6)(rng);
        std::vector<NozzleSpec> nozzles;
        std::vector<int>        klass;
        for (int g = 0; g < k; ++g) {
            const int kind = std::uniform_int_distribution<int>(0, 2)(rng);
            nozzles.push_back(KINDS[kind]);
            klass.push_back(kind);
        }
        std::vector<int> capacity;
        if (round % 2 == 1) {
            for (int g = 0; g < k; ++g)
                capacity.push_back(std::uniform_int_distribution<int>(1, 3)(rng));
            // Nozzles of different capacity are different classes.
            for (int g = 0; g < k; ++g)
                klass[g] = klass[g] * 10 + capacity[g];
        }
        // Nozzle 0 is on a side of its own, so it is never interchangeable with another.
        klass[0] = -1;
        CAPTURE(round, k, n);

        // At least one layer per filament, so that every filament prints.
        FilamentGroup fg(grouping_context(nozzles, capacity, n, std::max(4, n), unsigned(round)));
        fg.set_exhaustive_search(unlimited(true, true));
        CHECK(fg.count_exhaustive_groupings(false) == brute_force_groupings(klass, capacity, n, false));
        if (!capacity.empty())
            CHECK(fg.count_exhaustive_groupings(true) == brute_force_groupings(klass, capacity, n, true));
    }
}

TEST_CASE("The exhaustive search finds the grouping a walk over every assignment finds", "[FilamentGroup][Exhaustive]")
{
    std::mt19937 rng(11);
    for (int round = 0; round < 60; ++round) {
        const int k = std::uniform_int_distribution<int>(2, 5)(rng);
        const int n = std::uniform_int_distribution<int>(2, 6)(rng);
        std::vector<NozzleSpec> nozzles;
        for (int g = 0; g < k; ++g)
            nozzles.push_back(KINDS[std::uniform_int_distribution<int>(0, 2)(rng)]);
        std::vector<int> capacity;
        if (round % 2 == 1)
            for (int g = 0; g < k; ++g)
                capacity.push_back(std::uniform_int_distribution<int>(1, 3)(rng));
        CAPTURE(round, k, n, capacity);

        const FilamentGroupContext ctx = grouping_context(nozzles, capacity, n, 30, unsigned(1000 + round));

        FilamentGroup every(ctx);
        every.set_exhaustive_search(unlimited(false, false));
        int every_cost = 0;
        const std::vector<int> expected = every.calc_filament_group(&every_cost);

        FilamentGroup skipping(ctx);
        skipping.set_exhaustive_search(unlimited(true, true));
        int skipping_cost = 0;
        CHECK(skipping.calc_filament_group(&skipping_cost) == expected);
        CHECK(skipping_cost == every_cost);
        CHECK(skipping.get_memoryed_groups() == every.get_memoryed_groups());
    }
}

TEST_CASE("Eight filaments on a full rack of identical hotends get the exhaustive search", "[FilamentGroup][Exhaustive]")
{
    // Nine hotends on one toolhead: eight 0.4 Standard, one holding four filaments, and a TPU 2.85 hotend.
    std::vector<NozzleSpec> nozzles(8, {"0.4", nvtStandard, 0});
    nozzles.push_back({"0.4", nvtTPU285, 0});
    const std::vector<int> capacity = {4, 1, 1, 1, 1, 1, 1, 1, 1};
    const FilamentGroupContext ctx  = grouping_context(nozzles, capacity, 8, 40, 3);

    FilamentGroup fg(ctx);
    CHECK(fg.count_exhaustive_groupings(true) < ExhaustiveSearch{}.limit);
    CHECK(fg.runs_exhaustive_search());

    FilamentGroup every(ctx);
    every.set_exhaustive_search(unlimited(false, false));
    CHECK(fg.calc_filament_group() == every.calc_filament_group());
}

// 7^8 assignments is within the estimate's reach, so the estimate (8,006) decides, as before.
TEST_CASE("Eight filaments on one nozzle plus six identical ones stay on the exhaustive search", "[FilamentGroup][Exhaustive]")
{
    std::vector<NozzleSpec> nozzles(1, {"0.4", nvtStandard, 0});
    for (int i = 0; i < 6; ++i)
        nozzles.push_back({"0.4", nvtStandard, 1});
    const FilamentGroupContext ctx = grouping_context(nozzles, {}, 8, 20, 1);
    FilamentGroup fg(ctx);
    CHECK(fg.count_exhaustive_groupings(false) == 21110);
    CHECK(fg.runs_exhaustive_search());
}

// 3^9 = 19,683 assignments, all distinct, is within the estimate's reach and over its threshold, so k-medoids runs,
// as before, though the exact count is under the limit.
TEST_CASE("Nine filaments on three different nozzles stay on k-medoids", "[FilamentGroup][Exhaustive]")
{
    const std::vector<NozzleSpec> nozzles = {{"0.4", nvtStandard, 0}, {"0.4", nvtHighFlow, 1}, {"0.4", nvtStandard, 1}};
    const FilamentGroupContext    ctx     = grouping_context(nozzles, {}, 9, 20, 1);
    FilamentGroup fg(ctx);
    CHECK(fg.count_exhaustive_groupings(false) == 19683);
    CHECK_FALSE(fg.runs_exhaustive_search());
}

// Times the grouping of the cases the limit decides, at several limits. Not run by default:
// libslic3r_tests "[GroupingTiming]"
TEST_CASE("Grouping time at several exhaustive search limits", "[.][GroupingTiming]")
{
    std::vector<NozzleSpec> h3c_mixed = {{"0.4", nvtStandard, 0}, {"0.6", nvtHighFlow, 0}, {"0.4", nvtStandard, 0},
                                         {"0.6", nvtHighFlow, 0}, {"0.4", nvtStandard, 0}, {"0.4", nvtStandard, 0},
                                         {"0.4", nvtStandard, 0}, {"0.4", nvtTPU285, 0},   {"0.2", nvtStandard, 0}};
    std::vector<NozzleSpec> h2c(1, {"0.4", nvtStandard, 0});
    for (int i = 0; i < 6; ++i)
        h2c.push_back({"0.4", nvtStandard, 1});

    struct Case { const char *name; std::vector<NozzleSpec> nozzles; std::vector<int> capacity; int filaments; };
    const std::vector<Case> cases = {
        {"H3C mixed, AMS hotend holds 4, 6 filaments", h3c_mixed, {4, 1, 1, 1, 1, 1, 1, 1, 1}, 6},
        {"H3C mixed, AMS hotend holds 4, 7 filaments", h3c_mixed, {4, 1, 1, 1, 1, 1, 1, 1, 1}, 7},
        {"H3C mixed, AMS hotend holds 4, 8 filaments", h3c_mixed, {4, 1, 1, 1, 1, 1, 1, 1, 1}, 8},
        {"H3C mixed, AMS hotend holds 4, 10 filaments", h3c_mixed, {4, 1, 1, 1, 1, 1, 1, 1, 1}, 10},
        {"H3C mixed, one filament per hotend, 8 filaments", h3c_mixed, std::vector<int>(9, 1), 8},
        {"H2C, 7 filaments", h2c, {}, 7},
        {"H2C, 8 filaments", h2c, {}, 8},
    };
    for (const Case &c : cases) {
        const FilamentGroupContext ctx = grouping_context(c.nozzles, c.capacity, c.filaments, 300, 5);
        for (long long limit : {0LL, 10000LL, 25000LL, 50000LL, 100000LL}) {
            FilamentGroup fg(ctx);
            ExhaustiveSearch search;
            search.limit = limit;
            fg.set_exhaustive_search(search);
            const long long visits = fg.count_exhaustive_groupings(!c.capacity.empty());
            int  cost  = 0;
            auto start = std::chrono::steady_clock::now();
            fg.calc_filament_group(&cost);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            WARN(c.name << " | limit " << limit << " | groupings " << visits << (visits >= limit ? "+" : "") << " | "
                        << (fg.runs_exhaustive_search() ? "exhaustive" : "k-medoids") << " | " << ms << " ms | flush " << cost);
        }
    }
}
