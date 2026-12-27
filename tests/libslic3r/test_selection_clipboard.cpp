#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cstddef>
#include <string>
#include <string_view>
#include <variant>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SelectionClipboard.hpp"
#include "libslic3r/SelectionClipboardCodec.hpp"

using namespace Slic3r;

TEST_CASE("A selection clipboard round trips typed process overrides", "[SelectionClipboard]")
{
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Part, {}};
    settings.config.set_deserialize_strict("wall_loops", "4");
    settings.config.set_deserialize_strict("sparse_infill_density", "27%");
    settings.config.set_deserialize_strict("extruder", "0");
    const auto encoded = encode_selection_clipboard(settings);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    REQUIRE(std::holds_alternative<ClipboardProcessSettings>(*decoded));
    const auto& result = std::get<ClipboardProcessSettings>(*decoded);
    CHECK(result.source == ClipboardProcessSettings::Level::Part);
    CHECK(result.config == settings.config);
    CHECK_FALSE(result.config.has("layer_height"));
}

TEST_CASE("A selection clipboard preserves the selected height ranges", "[SelectionClipboard]")
{
    ClipboardHeightRanges source;
    source.ranges[{1.125, 4.625}].set_key_value("layer_height", new ConfigOptionFloat(0.125));
    source.ranges[{8.0, 10.0}].set_key_value("extruder", new ConfigOptionInt(3));
    const auto encoded = encode_selection_clipboard(source);
    REQUIRE(encoded);
    const auto decoded = decode_selection_clipboard(*encoded);
    REQUIRE(decoded);
    REQUIRE(std::holds_alternative<ClipboardHeightRanges>(*decoded));
    const auto& result = std::get<ClipboardHeightRanges>(*decoded);
    REQUIRE(result.ranges.size() == 2);
    CHECK_THAT(result.ranges.at({1.125, 4.625}).get().opt_float("layer_height"), Catch::Matchers::WithinAbs(0.125, 1e-12));
    CHECK(result.ranges.at({8.0, 10.0}).get().opt_int("extruder") == 3);
}

TEST_CASE("A selection clipboard rejects incomplete or invalid data", "[SelectionClipboard]")
{
    ClipboardProcessSettings settings{ClipboardProcessSettings::Level::Object, {}};
    settings.config.set_deserialize_strict("wall_loops", "4");
    const auto encoded = encode_selection_clipboard(settings);
    REQUIRE(encoded);
    for (size_t len = 0; len < encoded->size(); ++len)
        CHECK_FALSE(decode_selection_clipboard(std::string_view(*encoded).substr(0, len)));
    CHECK_FALSE(decode_selection_clipboard(*encoded + 'x'));
    auto wrong_version = *encoded;
    wrong_version[7] = 2;
    CHECK_FALSE(decode_selection_clipboard(wrong_version));
    auto wrong_kind = *encoded;
    wrong_kind[8] = 100;
    CHECK_FALSE(decode_selection_clipboard(wrong_kind));
    auto wrong_level = *encoded;
    wrong_level[9] = 10;
    CHECK_FALSE(decode_selection_clipboard(wrong_level));
    auto invalid_count = *encoded;
    invalid_count.replace(10, 4, 4, static_cast<char>(0xff));
    CHECK_FALSE(decode_selection_clipboard(invalid_count));
}
