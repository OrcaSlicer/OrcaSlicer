#include <catch2/catch_all.hpp>

#include <algorithm>
#include <vector>

#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Support/SupportComparison.hpp"

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

DynamicPrintConfig comparison_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "enable_support", "0" },
                                    { "support_type", "normal(auto)" },
                                    { "support_style", "default" },
                                    { "bridge_no_support", "0" },
                                    { "use_relative_e_distances", "0" },
                                    { "layer_height", "0.2" },
                                    { "initial_layer_print_height", "0.2" },
                                    { "support_top_z_distance", "0.2" },
                                    { "support_bottom_z_distance", "0.2" },
                                    { "filament_density", "1.24" } });
    return config;
}

// A table: a 40 x 40 mm top, 2 mm thick, on a 10 x 10 mm leg, 10 mm tall. 1500 mm2 of it overhangs the bed.
TriangleMesh table()
{
    TriangleMesh mesh = make_cube(10., 10., 10.);
    mesh.translate(15.f, 15.f, 0.f);
    TriangleMesh top = make_cube(40., 40., 2.);
    top.translate(0.f, 0.f, 10.f);
    mesh.merge(top);
    return mesh;
}

} // namespace

TEST_CASE("Support variants keep the choice of automatic or manual supports", "[SupportComparison]")
{
    DynamicPrintConfig config = comparison_config();
    config.set_deserialize_strict("support_type", GENERATE("normal(auto)", "tree(auto)", "normal(manual)", "tree(manual)"));
    const bool automatic = is_auto(config.opt_enum<SupportType>("support_type"));

    const std::vector<SupportVariant> variants = support_variants(config);
    REQUIRE(variants.size() == 7);
    CHECK_FALSE(variants.front().enabled);
    for (const SupportVariant &variant : variants)
        CHECK(is_auto(variant.type) == automatic);
    // What the config prints is one of them, with or without supports.
    CHECK(support_variant(config) == variants.front());
    config.set_deserialize_strict("enable_support", "1");
    CHECK(std::count(variants.begin(), variants.end(), support_variant(config)) == 1);
}

TEST_CASE("Comparing supports slices each type", "[SupportComparison]")
{
    const DynamicPrintConfig config = comparison_config();
    Print print;
    Model model;
    init_print({ table() }, print, model, config);

    SupportComparison comparison(print, config);
    double unsupported_time = 0., unsupported_weight = 0.;
    for (const SupportVariant &variant : support_variants(config)) {
        CAPTURE(variant.enabled, int(variant.type), int(variant.style));
        const SupportVariantResult result = comparison.slice(variant);
        REQUIRE(result.error == "");
        if (! variant.enabled) {
            unsupported_time   = result.print_time;
            unsupported_weight = result.total_weight;
            CHECK(result.support_weight == 0.);
            CHECK(result.contact_area == 0.);
        } else {
            CHECK(result.support_weight > 0.);
            CHECK(result.print_time > unsupported_time);
            CHECK(result.total_weight > unsupported_weight);
            CHECK(result.contact_area > 0.);
        }
    }
    // The source print is left alone.
    CHECK_FALSE(print.objects().front()->config().enable_support.value);
}

TEST_CASE("The contact area is what supports print against the model", "[SupportComparison]")
{
    DynamicPrintConfig config = comparison_config();
    // Solid interfaces cover the overhang of the table, 1500 mm2.
    config.set_deserialize_strict("support_interface_spacing", "0");
    Print print;
    Model model;
    init_print({ table() }, print, model, config);
    SupportComparison comparison(print, config);
    CHECK_THAT(comparison.slice({ true, stNormalAuto, smsGrid }).contact_area, Catch::Matchers::WithinRel(1500., 0.03));
    // Tree supports leave short bridges out.
    const double tree = comparison.slice({ true, stTreeAuto, smsTreeSlim }).contact_area;
    CHECK(tree > 0.);
    CHECK(tree < 1500.);
}

TEST_CASE("A compared type prints as it does when it is set", "[SupportComparison]")
{
    DynamicPrintConfig config = comparison_config();
    const SupportVariant variant = GENERATE(SupportVariant{ true, stNormalAuto, smsSnug }, SupportVariant{ true, stTreeAuto, smsTreeSlim },
                                            SupportVariant{ true, stTreeAuto, smsTreeOrganic });
    CAPTURE(int(variant.style));

    Print source;
    Model source_model;
    init_print({ table() }, source, source_model, config);
    SupportComparison comparison(source, config);
    // After another type, so that steps are reused.
    comparison.slice({ true, stTreeAuto, smsTreeStrong });
    const SupportVariantResult compared = comparison.slice(variant);

    set_support_variant(config, variant);
    Print print;
    Model model;
    init_print({ table() }, print, model, config);
    gcode(print);
    CHECK_THAT(compared.total_weight, Catch::Matchers::WithinRel(print.print_statistics().total_weight, 1e-6));
    CHECK_THAT(compared.contact_area, Catch::Matchers::WithinRel(support_contact_area(print), 1e-6));
}

TEST_CASE("Objects with their own support settings are compared", "[SupportComparison]")
{
    const DynamicPrintConfig config = comparison_config();
    Print print;
    Model model;
    init_print({ table() }, print, model, config);
    ModelConfig &object_config = model.objects.front()->config;

    SECTION("an object with another type of its own follows the comparison, also after the run without supports") {
        object_config.set_key_value("enable_support", new ConfigOptionBool(true));
        object_config.set_key_value("support_type", new ConfigOptionEnum<SupportType>(stTreeAuto));
        print.apply(model, config);
        SupportComparison comparison(print, config);
        CHECK(comparison.slice({ false, stNormalAuto, smsGrid }).support_weight == 0.);
        const double grid = comparison.slice({ true, stNormalAuto, smsGrid }).support_weight;
        const double slim = comparison.slice({ true, stTreeAuto, smsTreeSlim }).support_weight;
        CHECK(grid > 0.);
        CHECK(slim > 0.);
        CHECK(grid != slim);
    }
    SECTION("an object with supports turned off stays without") {
        object_config.set_key_value("enable_support", new ConfigOptionBool(false));
        print.apply(model, config);
        SupportComparison comparison(print, config);
        CHECK(comparison.slice({ true, stNormalAuto, smsGrid }).support_weight == 0.);
    }
}

TEST_CASE("A cancelled comparison stops", "[SupportComparison]")
{
    const DynamicPrintConfig config = comparison_config();
    Print print;
    Model model;
    init_print({ table() }, print, model, config);
    SupportComparison comparison(print, config);
    comparison.cancel();
    CHECK_THROWS_AS(comparison.slice({ true, stNormalAuto, smsGrid }), CanceledException);
}
