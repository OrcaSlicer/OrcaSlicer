// Same include order as test_dev_nozzle_system.cpp: Windows.h first on Windows, and wx/timer.h before
// DeviceManager.hpp.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
#endif

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <boost/filesystem/path.hpp>
#include <wx/timer.h>

#include "libslic3r/Utils.hpp"
#include "slic3r/GUI/DeviceManager.hpp"
#include "slic3r/GUI/DeviceCore/DevFilaBlackList.h"

using namespace Slic3r;

namespace {

// The blacklist is read once into a static and kept, from whatever resources_dir() was then. Read it again from the
// repository's resources/printers/filaments_blacklist.json, so another test's resources can't stand in for it.
struct RepoBlacklist
{
    std::string previous{resources_dir()};

    RepoBlacklist()
    {
        set_resources_dir(boost::filesystem::path(PROFILES_DIR).parent_path().string());
        DevFilaBlacklist::filaments_blacklist = nlohmann::json();
        DevFilaBlacklist::load_filaments_blacklist_config();
    }
    ~RepoBlacklist() { set_resources_dir(previous); }

    RepoBlacklist(const RepoBlacklist&)            = delete;
    RepoBlacklist& operator=(const RepoBlacklist&) = delete;
};

using Fila = DevFilaBlacklist::AutoFlowCaliFilament;

const Fila tpu_75a{"TPU", "Bambu TPU 75A (2.85mm)", "Bambu Lab"};
const Fila tpu_generic{"TPU", "Generic TPU", "Generic"};
const Fila tpu_unnamed{"TPU", "", ""}; // no preset name
const Fila pla{"PLA", "Bambu PLA Basic", "Bambu Lab"};
const Fila abs_generic{"ABS", "Generic ABS", "Generic"};

bool locked(const std::string& model, const std::vector<Fila>& filaments)
{
    return !DevFilaBlacklist::GetAutoFlowCaliProhibition(model, filaments).empty();
}

} // namespace

// The Send dialog locks Flow Dynamics Calibration Off when every filament of the print matches a prohibition with
// calib_mode "auto_pa" in resources/printers/filaments_blacklist.json. Bambu Studio's copy of that rule names the
// H2D (O1D), H2D Pro (O1E), A2L (N9), H3C (N10) and P3C (N11).
TEST_CASE("Automatic flow calibration is ruled out for a TPU-only print on the printers Bambu Studio lists", "[DevFilaBlacklist]")
{
    RepoBlacklist blacklist;
    for (const std::string model : {"O1D", "O1E", "N9", "N10", "N11"}) {
        INFO(model);
        CHECK(locked(model, {tpu_75a}));
        CHECK(locked(model, {tpu_generic}));
        CHECK(locked(model, {tpu_unnamed}));
        CHECK(locked(model, {tpu_75a, tpu_generic}));
    }
}

TEST_CASE("Automatic flow calibration stays open while any filament of the print can be calibrated", "[DevFilaBlacklist]")
{
    RepoBlacklist blacklist;
    for (const std::string model : {"O1D", "O1E", "N9", "N10", "N11"}) {
        INFO(model);
        CHECK_FALSE(locked(model, {pla, tpu_75a}));
        CHECK_FALSE(locked(model, {tpu_75a, pla}));
        CHECK_FALSE(locked(model, {tpu_generic, abs_generic, tpu_unnamed}));
    }
}

TEST_CASE("Automatic flow calibration stays open for other filaments and other printers", "[DevFilaBlacklist]")
{
    RepoBlacklist blacklist;
    CHECK_FALSE(locked("N10", {pla}));
    CHECK_FALSE(locked("N10", {abs_generic}));
    CHECK_FALSE(locked("N10", {}));                // nothing to calibrate is no reason to lock it
    CHECK_FALSE(locked("O1C", {tpu_generic}));     // H2C
    CHECK_FALSE(locked("BL-P001", {tpu_generic})); // X1C

    // only the calib_mode rules count: "TPU is not supported by AMS." (slot "ams") does not lock it
    const wxString reason = DevFilaBlacklist::GetAutoFlowCaliProhibition("N10", {tpu_generic});
    CHECK(reason.ToStdString().find("AMS") == std::string::npos);
}
