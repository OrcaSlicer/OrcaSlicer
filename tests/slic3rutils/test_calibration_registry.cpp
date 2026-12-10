#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "catch2/matchers/catch_matchers.hpp"
#include "slic3r/GUI/CalibrationRegistry.hpp"

#include "libslic3r/PrintConfig.hpp"

#include <initializer_list>
#include <libslic3r/calib.hpp>
#include <memory>
#include <optional>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Slic3r::Calib_Params;
using Slic3r::CalibMode;
using Slic3r::CalibParamsError;
using Slic3r::DynamicPrintConfig;
using Slic3r::GUI::CalibKind;
using Slic3r::GUI::Calibration;
using Slic3r::GUI::CalibrationEntry;
using Slic3r::GUI::CalibrationHostedPage;
using Slic3r::GUI::CalibrationRegistry;
using Slic3r::GUI::CalibrationSession;
using Slic3r::GUI::CalibrationSessionHost;
using Slic3r::GUI::CalibrationSessionLifetime;
using Slic3r::GUI::CalibrationSessionTarget;
using Slic3r::GUI::activate_calibration_session;
using Slic3r::GUI::calibration_default_params;
using Slic3r::GUI::check_calibration_params;
using Slic3r::GUI::find_calibration;
using Slic3r::GUI::find_calibration_session;

namespace {

// A minimal calibration for registry tests. The descriptor fixtures need an object whose identity
// matches the descriptor; the registry contract is what these tests exercise.
class TestCalibration final : public Calibration
{
public:
    TestCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    bool supports_mode(CalibMode) const override { return false; }
    Calib_Params default_params(CalibMode, const DynamicPrintConfig&, bool) const override { return Calib_Params{}; }
    CalibParamsError check(const Calib_Params&, const DynamicPrintConfig&) const override { return CalibParamsError::None; }
    Slic3r::GUI::CalibrationPrepareOutcome prepare(Slic3r::GUI::Plater&, const Calib_Params&,
                                                  Slic3r::GUI::Ops::Prompts) const override
    { return Slic3r::GUI::CalibrationPrepareOutcome::Failed; }
    bool open_ui(wxWindow*, Slic3r::GUI::Plater*, Slic3r::GUI::CalibrationSessionLifetime,
                 wxWeakRef<wxDialog>*) const override
    { return false; }

private:
    std::string m_id;
    std::string m_provider;
};

// A valid wizard descriptor with the given identity, borrowed from the built-in table so the registry
// validation itself is what the test exercises. Its Calibration object carries the same identity, as
// the registry now requires.
CalibrationEntry test_entry(std::string id, CalibKind kind)
{
    CalibrationEntry entry = Slic3r::GUI::calibration_registry().entries().front();
    entry.id               = std::move(id);
    entry.kind             = kind;
    entry.calibration      = std::make_shared<TestCalibration>(entry.id, entry.provider);
    return entry;
}

} // namespace

TEST_CASE("The calibration registry refuses a duplicate id without replacing the first entry", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.test", CalibKind::Temperature)));
    CHECK_FALSE(registry.add(test_entry("orca.calibration.test", CalibKind::VFA)));

    REQUIRE(registry.entries().size() == 1);
    REQUIRE(registry.entries().front().kind.has_value());
    CHECK(*registry.entries().front().kind == CalibKind::Temperature);
}

TEST_CASE("Pressure advance calibration accepts fine ranges through the shared interface", "[CalibrationRegistry]")
{
    const DynamicPrintConfig printer = DynamicPrintConfig::full_print_config();
    for (CalibMode mode : {CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern}) {
        Calib_Params params;
        params.mode  = mode;
        params.start = 0.0;
        params.end   = 1.0;
        params.step  = 0.001;
        const Calibration* calibration = find_calibration(mode);
        REQUIRE(calibration != nullptr);
        CHECK(calibration->check(params, printer) == CalibParamsError::None);
        CHECK(check_calibration_params(params, printer) == CalibParamsError::None);
    }
}

TEST_CASE("The calibration registry refuses a second wizard with the same kind", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.first", CalibKind::Temperature)));
    CHECK_FALSE(registry.add(test_entry("orca.calibration.second", CalibKind::Temperature)));

    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front().id == "orca.calibration.first");
}

TEST_CASE("The calibration registry refuses an entry whose calibration identity disagrees", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry wrong_id = test_entry("orca.calibration.test", CalibKind::Temperature);
    wrong_id.calibration      = std::make_shared<TestCalibration>("orca.calibration.other", wrong_id.provider);
    CHECK_FALSE(registry.add(wrong_id));
    CHECK(registry.entries().empty());

    CalibrationEntry wrong_provider = test_entry("orca.calibration.test", CalibKind::Temperature);
    wrong_provider.calibration      = std::make_shared<TestCalibration>(wrong_provider.id, "other");
    CHECK_FALSE(registry.add(wrong_provider));
    CHECK(registry.entries().empty());

    CHECK(registry.add(test_entry("orca.calibration.test", CalibKind::Temperature)));
    CHECK(registry.entries().size() == 1);
}

TEST_CASE("A desktop calibration entry needs its object, not a mandatory dialog factory", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    CalibrationEntry entry = test_entry("orca.calibration.test", CalibKind::Temperature);
    entry.create_dialog = nullptr;

    REQUIRE(registry.add(entry));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front().calibration != nullptr);
}

TEST_CASE("The built-in calibration registry identifies the nine menu wizards by stable ids", "[CalibrationRegistry]")
{
    struct Expected
    {
        CalibKind kind;
        CalibrationSessionLifetime lifetime;
        const char* id;
    };
    const Expected expected[] = {
        {CalibKind::Temperature, CalibrationSessionLifetime::Cached, "orca.calibration.temperature"},
        {CalibKind::MaxVolumetric, CalibrationSessionLifetime::Cached, "orca.calibration.max_volumetric"},
        {CalibKind::PressureAdvance, CalibrationSessionLifetime::Cached, "orca.calibration.pressure_advance"},
        {CalibKind::FlowRatio, CalibrationSessionLifetime::Cached, "orca.calibration.flow_ratio"},
        {CalibKind::Retraction, CalibrationSessionLifetime::Cached, "orca.calibration.retraction"},
        {CalibKind::Cornering, CalibrationSessionLifetime::Fresh, "orca.calibration.cornering"},
        {CalibKind::InputShapingFreq, CalibrationSessionLifetime::Fresh, "orca.calibration.input_shaping.frequency"},
        {CalibKind::InputShapingDamp, CalibrationSessionLifetime::Fresh, "orca.calibration.input_shaping.damping"},
        {CalibKind::VFA, CalibrationSessionLifetime::Cached, "orca.calibration.vfa"},
    };

    const CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    REQUIRE(registry.entries().size() == 11);

    for (const Expected& item : expected) {
        INFO(item.id);
        const CalibrationEntry* entry = registry.find(item.id);
        REQUIRE(entry != nullptr);
        CHECK(entry->provider == "orca");
        CHECK(entry->id.rfind("orca.calibration.", 0) == 0);
        CHECK_FALSE(entry->hosted_page.has_value());
        REQUIRE(entry->kind.has_value());
        CHECK(*entry->kind == item.kind);
        CHECK(entry->lifetime == item.lifetime);
        CHECK(entry->create_dialog != nullptr);
        CHECK(registry.find(item.kind) == entry);
    }

    // The calibration guide is an external link, not a calibration session.
    CHECK(registry.find("orca.calibration.guide") == nullptr);
}

TEST_CASE("The built-in calibration registry exposes the hosted printer wizard pages in panel order", "[CalibrationRegistry]")
{
    const CalibrationRegistry& registry               = Slic3r::GUI::calibration_registry();
    const std::vector<const CalibrationEntry*> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 2);

    REQUIRE(hosted[0]->kind.has_value());
    CHECK(*hosted[0]->kind == CalibKind::PressureAdvancePage);
    CHECK(hosted[0]->id == "orca.calibration.printer.pressure_advance");
    CHECK(hosted[0]->provider == "orca");
    REQUIRE(hosted[0]->hosted_page.has_value());
    CHECK(*hosted[0]->hosted_page == CalibrationHostedPage::PressureAdvance);
    CHECK(hosted[0]->create_dialog == nullptr);
    CHECK(hosted[0]->menu_label == nullptr);

    REQUIRE(hosted[1]->kind.has_value());
    CHECK(*hosted[1]->kind == CalibKind::FlowRatePage);
    CHECK(hosted[1]->id == "orca.calibration.printer.flow_rate");
    CHECK(hosted[1]->provider == "orca");
    REQUIRE(hosted[1]->hosted_page.has_value());
    CHECK(*hosted[1]->hosted_page == CalibrationHostedPage::FlowRate);
    CHECK(hosted[1]->create_dialog == nullptr);
    CHECK(hosted[1]->menu_label == nullptr);

    CHECK(registry.find("orca.calibration.printer.pressure_advance") == hosted[0]);
    CHECK(registry.find("orca.calibration.printer.flow_rate") == hosted[1]);
    CHECK(registry.find(CalibKind::PressureAdvancePage) == hosted[0]);
    CHECK(registry.find(CalibKind::FlowRatePage) == hosted[1]);
}

TEST_CASE("Each built-in desktop calibration exposes one object with the entry's identity", "[CalibrationRegistry]")
{
    struct Expected
    {
        const char* id;
        CalibMode mode;
    };
    const Expected expected[] = {
        {"orca.calibration.temperature", CalibMode::Calib_Temp_Tower},
        {"orca.calibration.max_volumetric", CalibMode::Calib_Vol_speed_Tower},
        {"orca.calibration.pressure_advance", CalibMode::Calib_PA_Tower},
        {"orca.calibration.flow_ratio", CalibMode::Calib_Flow_Rate},
        {"orca.calibration.retraction", CalibMode::Calib_Retraction_tower},
        {"orca.calibration.cornering", CalibMode::Calib_Cornering},
        {"orca.calibration.input_shaping.frequency", CalibMode::Calib_Input_shaping_freq},
        {"orca.calibration.input_shaping.damping", CalibMode::Calib_Input_shaping_damp},
        {"orca.calibration.vfa", CalibMode::Calib_VFA_Tower},
    };

    const CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    for (const Expected& item : expected) {
        INFO(item.id);
        const CalibrationEntry* entry = registry.find(item.id);
        REQUIRE(entry != nullptr);
        REQUIRE(entry->calibration != nullptr);
        CHECK(entry->calibration->id() == std::string_view(item.id));
        CHECK(entry->calibration->provider() == std::string_view(entry->provider));
        CHECK(entry->calibration->provider() == std::string_view("orca"));
        CHECK(entry->calibration->supports_mode(item.mode));
        CHECK(find_calibration(item.id) == entry->calibration.get());
        CHECK(find_calibration(item.mode) == entry->calibration.get());
    }

    CHECK(find_calibration("orca.calibration.unknown") == nullptr);
    CHECK(find_calibration(CalibMode::Calib_None) == nullptr);
}

TEST_CASE("The pressure advance calibration owns its three modes only", "[CalibrationRegistry]")
{
    const Calibration* calibration = find_calibration("orca.calibration.pressure_advance");
    REQUIRE(calibration != nullptr);
    CHECK(calibration->supports_mode(CalibMode::Calib_PA_Tower));
    CHECK(calibration->supports_mode(CalibMode::Calib_PA_Line));
    CHECK(calibration->supports_mode(CalibMode::Calib_PA_Pattern));
    CHECK_FALSE(calibration->supports_mode(CalibMode::Calib_Temp_Tower));
    CHECK_FALSE(calibration->supports_mode(CalibMode::Calib_Flow_Rate));
}

TEST_CASE("The registered calibrations supply their dialog defaults", "[CalibrationRegistry]")
{
    using Catch::Matchers::WithinAbs;
    const DynamicPrintConfig printer;

    const Calib_Params temperature = calibration_default_params(CalibMode::Calib_Temp_Tower, printer);
    CHECK(temperature.mode == CalibMode::Calib_Temp_Tower);
    CHECK_THAT(temperature.start, WithinAbs(230.0, 1e-9));
    CHECK_THAT(temperature.end, WithinAbs(190.0, 1e-9));

    const Calib_Params max_volumetric = calibration_default_params(CalibMode::Calib_Vol_speed_Tower, printer);
    CHECK(max_volumetric.mode == CalibMode::Calib_Vol_speed_Tower);
    CHECK_THAT(max_volumetric.start, WithinAbs(5.0, 1e-9));
    CHECK_THAT(max_volumetric.end, WithinAbs(20.0, 1e-9));
    CHECK_THAT(max_volumetric.step, WithinAbs(0.5, 1e-9));

    const Calib_Params pa_tower = calibration_default_params(CalibMode::Calib_PA_Tower, printer);
    CHECK(pa_tower.mode == CalibMode::Calib_PA_Tower);
    CHECK_THAT(pa_tower.end, WithinAbs(0.1, 1e-9));
    CHECK_THAT(pa_tower.step, WithinAbs(0.002, 1e-9));
    CHECK_FALSE(pa_tower.print_numbers);

    const Calib_Params pa_pattern = calibration_default_params(CalibMode::Calib_PA_Pattern, printer);
    CHECK_THAT(pa_pattern.end, WithinAbs(0.08, 1e-9));
    CHECK_THAT(pa_pattern.step, WithinAbs(0.005, 1e-9));
    CHECK(pa_pattern.print_numbers);

    const Calib_Params pa_bowden = calibration_default_params(CalibMode::Calib_PA_Tower, printer, true);
    CHECK_THAT(pa_bowden.end, WithinAbs(1.0, 1e-9));
    CHECK_THAT(pa_bowden.step, WithinAbs(0.02, 1e-9));

    const Calib_Params flow = calibration_default_params(CalibMode::Calib_Flow_Rate, printer);
    CHECK(flow.mode == CalibMode::Calib_Flow_Rate);
    CHECK_FALSE(flow.is_linear);
    CHECK(flow.pass == 1);
    CHECK(flow.pattern == Slic3r::ipArchimedeanChords);

    const Calib_Params retraction = calibration_default_params(CalibMode::Calib_Retraction_tower, printer);
    CHECK_THAT(retraction.start, WithinAbs(0.0, 1e-9));
    CHECK_THAT(retraction.end, WithinAbs(2.0, 1e-9));
    CHECK_THAT(retraction.step, WithinAbs(0.1, 1e-9));

    const Calib_Params frequency = calibration_default_params(CalibMode::Calib_Input_shaping_freq, printer);
    CHECK_THAT(frequency.freqStartX, WithinAbs(15.0, 1e-9));
    CHECK_THAT(frequency.freqEndX, WithinAbs(110.0, 1e-9));
    CHECK_THAT(frequency.start, WithinAbs(0.15, 1e-9));

    const Calib_Params damping = calibration_default_params(CalibMode::Calib_Input_shaping_damp, printer);
    CHECK_THAT(damping.freqStartX, WithinAbs(30.0, 1e-9));
    CHECK_THAT(damping.start, WithinAbs(0.0, 1e-9));
    CHECK_THAT(damping.end, WithinAbs(0.4, 1e-9));

    const Calib_Params cornering = calibration_default_params(CalibMode::Calib_Cornering, printer);
    CHECK_THAT(cornering.start, WithinAbs(1.0, 1e-9));
    CHECK_THAT(cornering.end, WithinAbs(15.0, 1e-9));

    const Calib_Params vfa = calibration_default_params(CalibMode::Calib_VFA_Tower, printer);
    CHECK_THAT(vfa.start, WithinAbs(40.0, 1e-9));
    CHECK_THAT(vfa.end, WithinAbs(200.0, 1e-9));
    CHECK_THAT(vfa.step, WithinAbs(10.0, 1e-9));
}

TEST_CASE("The registered calibrations supply their dialog check", "[CalibrationRegistry]")
{
    const DynamicPrintConfig printer;

    Calib_Params temperature = calibration_default_params(CalibMode::Calib_Temp_Tower, printer);
    CHECK(check_calibration_params(temperature, printer) == CalibParamsError::None);
    temperature.end = temperature.start;
    CHECK(check_calibration_params(temperature, printer) == CalibParamsError::Range);

    Calib_Params pattern = calibration_default_params(CalibMode::Calib_PA_Pattern, printer);
    pattern.accelerations = {100.0};
    pattern.speeds        = {200.0};
    CHECK(check_calibration_params(pattern, printer) == CalibParamsError::AccelBelowSpeed);
    pattern.accelerations = {300.0};
    CHECK(check_calibration_params(pattern, printer) == CalibParamsError::None);

    // No registry entry claims this mode, so the library's rule remains the fallback.
    const Calib_Params unsupported;
    CHECK(unsupported.mode == CalibMode::Calib_None);
    CHECK(check_calibration_params(unsupported, printer) == CalibParamsError::None);
}

TEST_CASE("The calibration session boundary dispatches the dialog and hosted page targets", "[CalibrationRegistry]")
{
    const std::optional<CalibrationSession> dialog_session = find_calibration_session(CalibKind::Temperature);
    REQUIRE(dialog_session.has_value());
    CHECK(dialog_session->target == CalibrationSessionTarget::Dialog);

    const std::optional<CalibrationSession> page_session = find_calibration_session(CalibKind::PressureAdvancePage);
    REQUIRE(page_session.has_value());
    CHECK(page_session->target == CalibrationSessionTarget::HostedPage);

    int dialogs_activated = 0;
    int pages_activated   = 0;
    CalibrationSessionHost host;
    host.activate_dialog = [&](const CalibrationSession& session) {
        ++dialogs_activated;
        CHECK(session.target == CalibrationSessionTarget::Dialog);
        return true;
    };
    host.activate_page = [&](const CalibrationSession& session) {
        ++pages_activated;
        CHECK(session.target == CalibrationSessionTarget::HostedPage);
        return true;
    };

    CHECK(activate_calibration_session(CalibKind::Temperature, host));
    CHECK(activate_calibration_session(CalibKind::PressureAdvancePage, host));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 1);

    CalibrationSessionHost dialog_only;
    dialog_only.activate_dialog = host.activate_dialog;
    CHECK_FALSE(activate_calibration_session(CalibKind::FlowRatePage, dialog_only));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 1);
}
