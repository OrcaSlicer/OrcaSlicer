#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCode/OutputEnvelope.hpp"
#include "libslic3r/GCode/PrintFlowHooks.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"
#include "test_helpers.hpp"
#include <cstddef>
#include <initializer_list>
#include <string>

using namespace Slic3r;

namespace {

constexpr std::size_t npos = std::string::npos;

// Exports a 20 mm cube, or two of them 60 mm apart, for a Bambu or a generic machine.
std::string export_cube(bool                                                bambu,
                        std::initializer_list<ConfigBase::SetDeserializeItem> items,
                        const ThumbnailsGeneratorCallback                  &thumbnail_cb = nullptr,
                        const Calib_Params                                 *calib        = nullptr,
                        bool                                                two_cubes    = false)
{
    Print print;
    Model model;
    if (two_cubes) {
        Test::place_two_cubes_apart(60., items, print, model);
    } else {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict(items);
        Test::init_print({Test::cube(20)}, print, model, config);
    }
    print.set_machine(Machine::from_bambu_flag(bambu));
    if (calib != nullptr)
        print.set_calib_params(*calib);
    return Test::gcode(print, nullptr, thumbnail_cb);
}

// One solid 16x16 image for every requested size.
ThumbnailsList solid_thumbnail(const ThumbnailsParams &)
{
    ThumbnailData data;
    data.set(16, 16);
    data.pixels.assign(16 * 16 * 4, 200);
    return {data};
}

} // namespace

TEST_CASE("Each layout puts the header, config block, thumbnails and statistics where its printers read them", "[GCodeExport]")
{
    const bool bambu             = GENERATE(false, true);
    const bool skip_config_block = GENERATE(false, true);
    const bool btt               = GENERATE(false, true);
    CAPTURE(bambu, skip_config_block, btt);
    const std::string gcode = export_cube(bambu,
                                          {{"thumbnails", btt ? "16x16/BTT_TFT" : "16x16/PNG"},
                                           {"gcode_skip_config_block", skip_config_block ? "1" : "0"}},
                                          solid_thumbnail);

    const std::size_t executable_start = gcode.find("; EXECUTABLE_BLOCK_START");
    const std::size_t executable_end   = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(executable_start != npos);
    REQUIRE(executable_end != npos);

    // A BTT TFT reads its thumbnail from the top of the file, so the header block is left out.
    const std::size_t header_start = gcode.find("; HEADER_BLOCK_START");
    const std::size_t header_end   = gcode.find("; HEADER_BLOCK_END");
    CHECK((header_start != npos) == !btt);
    if (header_start != npos) {
        const std::size_t bambu_time = gcode.find("; total estimated time:");
        CHECK((bambu_time != npos) == bambu);
        if (bambu_time != npos) {
            CHECK(bambu_time > header_start);
            CHECK(bambu_time < header_end);
        }
    }
    CHECK((gcode.find("estimated printing time", executable_end) != npos) == !bambu);

    // Bambu printers read the config block from the top of the file, the others from the bottom.
    const std::size_t config_start = gcode.find("; CONFIG_BLOCK_START");
    CHECK((config_start == npos) == skip_config_block);
    if (config_start != npos) {
        CHECK((config_start < executable_start) == bambu);
        CHECK((config_start > executable_end) == !bambu);
    }

    // The config block at the top of a Bambu file takes the place of the thumbnails.
    const char *thumbnail_token = btt ? "; bigtree thumbnail end" : "thumbnail begin";
    const bool        thumbnails_written = !bambu || skip_config_block;
    const std::size_t thumbnail_pos      = gcode.find(thumbnail_token);
    CHECK((thumbnail_pos != npos) == thumbnails_written);
    if (thumbnail_pos != npos)
        CHECK(thumbnail_pos < executable_start);

    CHECK((gcode.find("; total filament used [g] =", executable_end) != npos) == !bambu);
}

TEST_CASE("A Bambu print starts its first filament and opens the spaghetti detector before the layers", "[GCodeExport]")
{
    const bool        bambu          = GENERATE(false, true);
    const std::string print_sequence = GENERATE("by layer", "by object");
    const bool        scan           = GENERATE(false, true);
    CAPTURE(bambu, print_sequence, scan);
    const std::string gcode = export_cube(bambu, {{"machine_start_gcode", ";START_MARKER"},
                                                  {"print_sequence", print_sequence},
                                                  {"scan_first_layer", scan ? "1" : "0"}},
                                          nullptr, nullptr, true);

    const std::size_t start_marker = gcode.find(";START_MARKER");
    const std::string layer_tag    = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change, bambu);
    const std::size_t first_layer  = gcode.find(layer_tag);
    const std::size_t last_layer   = gcode.rfind(layer_tag);
    const std::size_t end          = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(start_marker != npos);
    REQUIRE(first_layer != npos);
    REQUIRE(end != npos);

    CHECK((gcode.find(";VT0", start_marker) != npos) == bambu);

    const std::size_t detector_on = gcode.find("M981 S1");
    CHECK((detector_on != npos) == bambu);
    if (detector_on != npos)
        CHECK(detector_on < first_layer);
    const std::size_t detector_off = gcode.find("M981 S0");
    CHECK((detector_off != npos) == bambu);
    if (detector_off != npos) {
        CHECK(detector_off > last_layer);
        CHECK(detector_off < end);
    }

    // The scan is bracketed by a retract and an unretract so the nozzle does not ooze while it waits.
    const std::size_t scan_pos = gcode.find("M976 S1 P1");
    const bool scan_expected = bambu && scan;
    CHECK((scan_pos != npos) == scan_expected);
    if (scan_pos != npos) {
        const std::size_t retract   = gcode.rfind("\nG1 E-", scan_pos);
        const std::size_t unretract = gcode.find("\nG1 E", scan_pos);
        CHECK(retract != npos);
        CHECK(retract > gcode.rfind("\nG1 X", scan_pos));
        CHECK(unretract != npos);
        CHECK(unretract < gcode.find("\nG1 X", scan_pos));
    }
}

TEST_CASE("A pressure-advance line calibration closes the spaghetti detector without opening it", "[GCodeExport]")
{
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Line;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;
    const std::string gcode = export_cube(true, {}, nullptr, &params);

    CHECK(gcode.find("M981 S0") != npos);
    CHECK(gcode.find("M981 S1") == npos);
}

TEST_CASE("Each output layout answers where its blocks go", "[GCodeExport]")
{
    const bool bambu = GENERATE(false, true);
    const OutputEnvelope &envelope = output_envelope(Machine::from_bambu_flag(bambu));

    CHECK(envelope.writes_estimated_time_in_header() == bambu);
    CHECK(envelope.writes_config_block_before_gcode() == bambu);
    CHECK(envelope.writes_summary_after_config_block() == !bambu);
    CHECK(std::string(envelope.layer_z_comment_format()) == (bambu ? "; Z_HEIGHT: %g\n" : ";Z:%g\n"));
}

TEST_CASE("Print-flow hooks emit only what the machine's traits register", "[GCodeExport]")
{
    const bool bambu = GENERATE(false, true);
    const bool scan  = GENERATE(false, true);

    DynamicPrintConfig dyn = DynamicPrintConfig::full_print_config();
    dyn.set_deserialize_strict({{"scan_first_layer", scan ? "1" : "0"}});
    PrintConfig config;
    config.apply(dyn, true);

    const PrintFlowHooks hooks(Machine::from_bambu_flag(bambu));

    const auto has = [](const std::string &text, const char *token) { return text.find(token) != npos; };
    const bool scan_expected = bambu && scan;
    CHECK(has(hooks.before_layers(config), "M981 S1") == bambu);
    CHECK(has(hooks.before_second_layer(config), "M976 S1 P1") == scan_expected);
    CHECK(has(hooks.after_layers(config), "M981 S0") == bambu);
}
