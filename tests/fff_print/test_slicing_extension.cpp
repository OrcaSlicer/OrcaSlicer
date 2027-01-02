#include <catch2/catch_test_macros.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SlicingExtension.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include <boost/filesystem/operations.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

constexpr const char *PROBE = "test_probe";

// What the probe does and what it saw.
struct Probe
{
    std::atomic<int> layers_seen{0};
    bool             refuse         = false;
    bool             seen_inactive  = false;
    bool             drop_infill    = false;
    bool             rewrite        = false;
    bool             fail_at_finish = false;
    double           time_at_finish = 0.;
};

class ProbeExtension final : public SlicingExtension
{
public:
    explicit ProbeExtension(Probe &probe) : m_probe(probe) {}

    std::string id() const override { return PROBE; }

    StringObjectException validate(const Print &, bool active) const override
    {
        m_probe.seen_inactive |= !active;
        StringObjectException err;
        if (m_probe.refuse)
            err.string = "refused by the probe";
        return err;
    }

    void after_perimeters(Layer &layer) const override
    {
        ++m_probe.layers_seen;
        if (m_probe.drop_infill)
            for (LayerRegion *region : layer.regions()) {
                region->fill_surfaces.clear();
                region->fill_expolygons.clear();
                region->fill_no_overlap_expolygons.clear();
            }
    }

    std::string gcode_before_first_tool(const Print &, const SlicingExtensionGCodeState &) const override { return "PROBE_PRIME\n"; }

    std::string layer_gcode(const Print &, const std::vector<SlicingExtensionLayer> &layers, const SlicingExtensionGCodeState &) const override
    {
        std::string gcode = ";PROBE_COMMENT\n";
        for (const SlicingExtensionLayer &layer : layers)
            for (size_t i = 0; i < layer.shifts.size(); ++i)
                // A speed and a fan command that the cooling filter would rewrite.
                gcode += "G1 X1 Y1 E1 F123456 ; PROBE_MOVE\nM106 S77\n";
        return gcode;
    }

    std::optional<std::string> finish_gcode(const Print &, const SlicingExtensionGCodeState &state, const std::string &gcode,
                                            std::vector<size_t> &new_lines) const override
    {
        if (state.statistics != nullptr)
            m_probe.time_at_finish = state.statistics->modes[size_t(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        if (m_probe.fail_at_finish)
            throw SlicingError("the probe found a problem");
        if (!m_probe.rewrite)
            return std::nullopt;
        // Two lines in front of the file, and one behind every line.
        std::string out = "; PROBE_HEADER\n; PROBE_HEADER\n";
        size_t      line = 2;
        for (size_t begin = 0; begin < gcode.size();) {
            const size_t end = std::min(gcode.find('\n', begin), gcode.size());
            out.append(gcode, begin, end - begin);
            out += "\n;\n";
            new_lines.push_back(line + 1);
            line += 2;
            begin = end + 1;
        }
        return out;
    }

private:
    Probe &m_probe;
};

class RegisteredProbe
{
public:
    RegisteredProbe() { register_slicing_extension(std::make_unique<ProbeExtension>(probe)); }
    ~RegisteredProbe() { unregister_slicing_extension(PROBE); }
    RegisteredProbe(const RegisteredProbe &) = delete;
    RegisteredProbe& operator=(const RegisteredProbe &) = delete;

    Probe probe;
};

DynamicPrintConfig config_with(const std::string &extension)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"slicing_extension", extension}, {"layer_height", "0.2"}, {"initial_layer_print_height", "0.2"}});
    return config;
}

size_t count(const std::string &text, const std::string &what)
{
    size_t n = 0;
    for (size_t pos = text.find(what); pos != std::string::npos; pos = text.find(what, pos + 1))
        ++n;
    return n;
}

// The G-code without comments, which hold the time of the export.
std::string commands(const std::string &gcode)
{
    std::string out;
    for (size_t begin = 0; begin < gcode.size();) {
        const size_t end = std::min(gcode.find('\n', begin), gcode.size());
        if (gcode[begin] != ';')
            out.append(gcode, begin, end - begin + 1);
        begin = end + 1;
    }
    return out;
}

StringObjectException validation_error(const std::string &extension)
{
    Print print;
    Model model;
    init_print({cube(4)}, print, model, config_with(extension));
    return print.validate();
}

} // namespace

TEST_CASE("Printers use no slicing extension by default", "[SlicingExtension]")
{
    CHECK(DynamicPrintConfig::full_print_config().opt_string("slicing_extension").empty());
    CHECK(find_slicing_extension("") == nullptr);
}

TEST_CASE("A registered slicing extension leaves other printers alone", "[SlicingExtension]")
{
    const std::string without = slice({cube(4)}, config_with(""));
    RegisteredProbe   registered;
    registered.probe.fail_at_finish = true;
    CHECK(commands(slice({cube(4)}, config_with(""))) == commands(without));
    CHECK(registered.probe.layers_seen == 0);
}

TEST_CASE("Slicing extension ids are unique", "[SlicingExtension]")
{
    RegisteredProbe registered;
    Probe           other;
    CHECK_THROWS_AS(register_slicing_extension(std::make_unique<ProbeExtension>(other)), InvalidArgument);
}

TEST_CASE("A print is refused if the slicing extension of its printer is missing", "[SlicingExtension]")
{
    CHECK(validation_error("no_such_extension").opt_key == "slicing_extension");
    CHECK(validation_error("").opt_key != "slicing_extension");
}

TEST_CASE("A slicing extension can refuse prints of any printer", "[SlicingExtension]")
{
    RegisteredProbe registered;
    registered.probe.refuse = true;
    CHECK(validation_error(PROBE).string == "refused by the probe");
    CHECK_FALSE(registered.probe.seen_inactive);
    CHECK(validation_error("").string == "refused by the probe");
    CHECK(registered.probe.seen_inactive);
}

TEST_CASE("A slicing extension changes every layer after its walls", "[SlicingExtension]")
{
    RegisteredProbe registered;
    registered.probe.drop_infill = true;
    Print print;
    init_and_process_print({cube(4)}, print, config_with(PROBE));
    const PrintObject &object = *print.objects().front();
    REQUIRE(object.layer_count() == 20);
    CHECK(registered.probe.layers_seen == 20);
    for (const Layer *layer : object.layers())
        for (const LayerRegion *region : layer->regions()) {
            CHECK_FALSE(region->perimeters.empty());
            CHECK(region->fills.empty());
        }
}

TEST_CASE("The G-code of a slicing extension is written unchanged after each layer", "[SlicingExtension]")
{
    RegisteredProbe   registered;
    const std::string gcode = slice({cube(4), cube(4)}, config_with(PROBE));
    // Not in one piece, as progress commands can come after any move.
    CHECK(count(gcode, "\nG1 X1 Y1 E1 F123456 ; PROBE_MOVE\n") == 2 * 20);
    CHECK(count(gcode, "\nM106 S77\n") == 2 * 20);
    CHECK(count(gcode, "\n;PROBE_COMMENT\n") == 20);
    CHECK(count(gcode, "\nPROBE_PRIME\n") == 1);
    CHECK(gcode.find("PROBE_PRIME") < gcode.find("PROBE_MOVE"));
    CHECK(count(gcode, "EXTENSION|") == 0);
}

TEST_CASE("Moves after hidden G-code get back their speed", "[SlicingExtension]")
{
    const std::string hidden = hide_extension_gcode("G1 X1 F9000\n;TYPE:Custom\n");
    CHECK(hidden.find("\n;TYPE:") == std::string::npos);
    CHECK(reveal_extension_gcode("G1 X0 F1200 ; F1\nM104 F7\n" + hidden + "G1 X2\n") ==
          "G1 X0 F1200 ; F1\nM104 F7\nG1 X1 F9000\n;TYPE:Custom\nG1 F1200\nG1 X2\n");
    CHECK(reveal_extension_gcode("G1 X0 F1200\n") == "G1 X0 F1200\n");
}

TEST_CASE("The preview follows a file rewritten by a slicing extension", "[SlicingExtension]")
{
    RegisteredProbe registered;
    registered.probe.rewrite = true;
    Print print;
    init_and_process_print({cube(4)}, print, config_with(PROBE));
    GCodeProcessorResult result;
    const std::string    written = gcode(print, &result);

    CHECK(written.rfind("; PROBE_HEADER\n; PROBE_HEADER\n", 0) == 0);
    REQUIRE(result.lines_ends.size() == count(written, "\n"));
    size_t extrusions = 0;
    size_t wrong      = 0;
    for (const GCodeProcessorResult::MoveVertex &move : result.moves) {
        if (move.type != EMoveType::Extrude || move.gcode_id < 2)
            continue;
        REQUIRE(move.gcode_id <= result.lines_ends.size());
        ++extrusions;
        if (written.compare(result.lines_ends[move.gcode_id - 2], 1, "G") != 0)
            ++wrong;
    }
    CHECK(extrusions > 100);
    CHECK(wrong == 0);
    CHECK(registered.probe.time_at_finish > 0.);
}

TEST_CASE("No file is written if a slicing extension finds a problem", "[SlicingExtension]")
{
    RegisteredProbe registered;
    registered.probe.fail_at_finish = true;
    Print print;
    init_and_process_print({cube(4)}, print, config_with(PROBE));
    const ScopedTemporaryFile file(".gcode");
    CHECK_THROWS_AS(print.export_gcode(file.string(), nullptr, nullptr), SlicingError);
    CHECK_FALSE(boost::filesystem::exists(file.string()));
    CHECK_FALSE(boost::filesystem::exists(file.string() + ".tmp"));
}
