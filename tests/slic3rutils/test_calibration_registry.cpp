#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include "slic3r/GUI/CalibrationRegistry.hpp"

#include <optional>
#include <string>
#include <utility>
#include <vector>

using Slic3r::GUI::CalibKind;
using Slic3r::GUI::CalibrationEntry;
using Slic3r::GUI::CalibrationHostedPage;
using Slic3r::GUI::CalibrationRegistry;
using Slic3r::GUI::CalibrationSession;
using Slic3r::GUI::CalibrationSessionHost;
using Slic3r::GUI::CalibrationSessionLifetime;
using Slic3r::GUI::CalibrationSessionTarget;
using Slic3r::GUI::activate_calibration_session;
using Slic3r::GUI::find_calibration_session;

namespace {

// A valid wizard descriptor with the given identity, borrowed from the built-in table so the registry
// validation itself is what the test exercises.
CalibrationEntry test_entry(std::string id, CalibKind kind)
{
    CalibrationEntry entry = Slic3r::GUI::calibration_registry().entries().front();
    entry.id               = std::move(id);
    entry.kind             = kind;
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

TEST_CASE("The calibration registry refuses a second wizard with the same kind", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.first", CalibKind::Temperature)));
    CHECK_FALSE(registry.add(test_entry("orca.calibration.second", CalibKind::Temperature)));

    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front().id == "orca.calibration.first");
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
