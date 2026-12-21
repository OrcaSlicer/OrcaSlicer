#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "catch2/matchers/catch_matchers.hpp"
#include "slic3r/GUI/CalibrationBuiltins.hpp"
#include "slic3r/GUI/CalibrationRegistry.hpp"

#include "libslic3r/PrintConfig.hpp"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <libslic3r/calib.hpp>
#include <memory>
#include <optional>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

using Slic3r::Calib_Params;
using Slic3r::CalibMode;
using Slic3r::CalibParamsError;
using Slic3r::DynamicPrintConfig;
using Slic3r::GUI::Calibration;
using Slic3r::GUI::CalibrationEntry;
using Slic3r::GUI::CalibrationEntryHandle;
using Slic3r::GUI::CalibrationRegistry;
using Slic3r::GUI::CalibrationSession;
using Slic3r::GUI::CalibrationSessionHost;
using Slic3r::GUI::CalibrationSessionLifetime;
using Slic3r::GUI::CalibrationSessionTarget;
using Slic3r::GUI::CalibrationSubscription;
using Slic3r::GUI::DeviceCalibration;
using Slic3r::GUI::PrinterCalibration;
using Slic3r::GUI::ProjectCalibration;
using Slic3r::GUI::activate_calibration_session;
using Slic3r::GUI::calibration_default_params;
using Slic3r::GUI::check_calibration_params;
using Slic3r::GUI::find_calibration;
using Slic3r::GUI::find_calibration_session;
using Slic3r::GUI::run_calibration_wizard;

namespace {

static_assert(std::is_base_of_v<Calibration, ProjectCalibration>);
static_assert(std::is_base_of_v<Calibration, PrinterCalibration>);
static_assert(std::is_base_of_v<Calibration, DeviceCalibration>);
static_assert(std::has_virtual_destructor_v<Calibration>);

// A minimal project calibration for registry tests. The descriptor fixtures need an object whose
// identity matches the descriptor; the registry contract is what these tests exercise.
class TestCalibration final : public ProjectCalibration
{
public:
    TestCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    bool supports_mode(CalibMode) const override
    {
        if (m_on_supports_mode)
            m_on_supports_mode();
        return m_supports_mode;
    }
    Calib_Params default_params(CalibMode mode, const DynamicPrintConfig&, bool) const override
    {
        Calib_Params params = m_defaults;
        params.mode         = mode;
        return params;
    }
    CalibParamsError check(const Calib_Params&, const DynamicPrintConfig&) const override { return m_check; }
    Slic3r::GUI::CalibrationPrepareOutcome prepare(Slic3r::GUI::Plater&, const Calib_Params&,
                                                  Slic3r::GUI::Ops::Prompts) const override
    { return Slic3r::GUI::CalibrationPrepareOutcome::Failed; }
    bool open_ui(wxWindow*, Slic3r::GUI::Plater*, const CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>*) const override
    {
        if (m_on_open)
            m_on_open(entry);
        return bool(m_on_open);
    }

    void set_supports_mode(bool value) { m_supports_mode = value; }
    void set_default_params(const Calib_Params& params) { m_defaults = params; }
    void set_check(CalibParamsError error) { m_check = error; }
    void set_on_supports_mode(std::function<void()> callback) { m_on_supports_mode = std::move(callback); }
    void set_on_open(std::function<void(const CalibrationEntryHandle&)> callback) { m_on_open = std::move(callback); }

private:
    std::string           m_id;
    std::string           m_provider;
    bool                  m_supports_mode{false};
    Calib_Params          m_defaults;
    CalibParamsError      m_check{CalibParamsError::None};
    std::function<void()>                              m_on_supports_mode;
    std::function<void(const CalibrationEntryHandle&)> m_on_open;
};

// A minimal printer-connected calibration facet for hosted registry tests. The wizard itself is out of
// scope here, so the factory returns null.
class TestPrinterCalibration final : public PrinterCalibration
{
public:
    TestPrinterCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    Slic3r::GUI::CalibrationWizard* create_page(wxWindow*) const override { return nullptr; }

private:
    std::string m_id;
    std::string m_provider;
};

// A minimal device-dialog calibration facet for device registry tests. The dialog itself is out of
// scope here.
class TestDeviceCalibration final : public DeviceCalibration
{
public:
    TestDeviceCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    wxDialog* create_dialog(wxWindow*) const override { return nullptr; }
    void update_dialog(wxDialog&, Slic3r::MachineObject*) const override {}
    bool show_dialog(wxDialog&, Slic3r::MachineObject*, const Slic3r::GUI::AmsCalibrationContext*) const override
    { return false; }

private:
    std::string m_id;
    std::string m_provider;
};

// A valid wizard descriptor with the given identity, borrowed from the built-in table so the registry
// validation itself is what the test exercises. Its Calibration object carries the same identity, as
// the registry now requires.
CalibrationEntry test_entry(std::string id)
{
    CalibrationEntry entry = *Slic3r::GUI::calibration_registry().entries().front();
    entry.id               = std::move(id);
    entry.calibration      = std::make_shared<TestCalibration>(entry.id, entry.provider);
    return entry;
}

// A hosted printer-page registration, which carries a printer calibration facet and no project
// Calibration object.
CalibrationEntry test_hosted_entry(std::string id, std::string provider = Slic3r::GUI::kBuiltinCalibrationProvider,
                                   std::string panel_label = "Hosted calibration")
{
    CalibrationEntry entry;
    entry.id                  = std::move(id);
    entry.provider            = std::move(provider);
    entry.panel_label         = std::move(panel_label);
    entry.printer_calibration = std::make_shared<TestPrinterCalibration>(entry.id, entry.provider);
    return entry;
}

// A device-dialog registration with no desktop or hosted labels.
CalibrationEntry test_device_entry(std::string id, std::string provider = Slic3r::GUI::kBuiltinCalibrationProvider)
{
    CalibrationEntry entry;
    entry.id                 = std::move(id);
    entry.provider           = std::move(provider);
    entry.device_calibration = std::make_shared<TestDeviceCalibration>(entry.id, entry.provider);
    return entry;
}

std::vector<std::string> entry_ids(const CalibrationRegistry& registry)
{
    const std::vector<CalibrationEntryHandle> entries = registry.entries();
    std::vector<std::string>                  ids;
    ids.reserve(entries.size());
    for (const CalibrationEntryHandle& entry : entries)
        ids.push_back(entry->id);
    return ids;
}

// Removes a registration from the shared registry even when a check fails.
class ScopedRegistryEntry
{
public:
    ScopedRegistryEntry(CalibrationRegistry& registry, std::string id) : m_registry(registry), m_id(std::move(id)) {}
    ~ScopedRegistryEntry() { m_registry.remove(m_id); }
    ScopedRegistryEntry(const ScopedRegistryEntry&)            = delete;
    ScopedRegistryEntry& operator=(const ScopedRegistryEntry&) = delete;

private:
    CalibrationRegistry& m_registry;
    std::string          m_id;
};

} // namespace

TEST_CASE("Project, printer and device calibrations expose their identity through the Calibration base", "[CalibrationRegistry]")
{
    const TestCalibration        project("orca.calibration.test.project", "project-provider");
    const TestPrinterCalibration printer("orca.calibration.test.printer", "printer-provider");
    const TestDeviceCalibration  device("orca.calibration.test.device", "device-provider");

    const Calibration& project_base = project;
    const Calibration& printer_base = printer;
    const Calibration& device_base  = device;
    CHECK(project_base.id() == std::string_view("orca.calibration.test.project"));
    CHECK(project_base.provider() == std::string_view("project-provider"));
    CHECK(printer_base.id() == std::string_view("orca.calibration.test.printer"));
    CHECK(printer_base.provider() == std::string_view("printer-provider"));
    CHECK(device_base.id() == std::string_view("orca.calibration.test.device"));
    CHECK(device_base.provider() == std::string_view("device-provider"));
}

TEST_CASE("The calibration registry refuses a duplicate id without replacing the first entry", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.test")));
    CHECK_FALSE(registry.add(test_entry("orca.calibration.test")));

    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->id == "orca.calibration.test");
}

TEST_CASE("The calibration registry accepts a new calibration with a unique id", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.custom")));
    REQUIRE(registry.add(test_entry("orca.calibration.other")));

    REQUIRE(registry.entries().size() == 2);
    const CalibrationEntryHandle custom = registry.find("orca.calibration.custom");
    REQUIRE(custom != nullptr);
    CHECK(custom->id == "orca.calibration.custom");
    CHECK(registry.find("orca.calibration.other") != nullptr);
    CHECK(registry.find("orca.calibration.unknown") == nullptr);
}

TEST_CASE("The calibration registry removes an entry by stable id", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.first")));
    REQUIRE(registry.add(test_entry("orca.calibration.second")));

    CHECK(registry.remove("orca.calibration.first"));
    CHECK(registry.find("orca.calibration.first") == nullptr);
    CHECK(registry.find("orca.calibration.second") != nullptr);
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->id == "orca.calibration.second");

    CHECK_FALSE(registry.remove("orca.calibration.first"));
    CHECK_FALSE(registry.remove("orca.calibration.unknown"));
    CHECK(registry.entries().size() == 1);
}

TEST_CASE("The calibration registry keeps an entry handle stable while other entries change", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.first")));
    const CalibrationEntryHandle first = registry.find("orca.calibration.first");
    REQUIRE(first != nullptr);

    for (int i = 0; i < 16; ++i)
        REQUIRE(registry.add(test_entry("orca.calibration.filler." + std::to_string(i))));
    CHECK(registry.find("orca.calibration.first") == first);
    CHECK(first->id == "orca.calibration.first");

    REQUIRE(registry.add(test_entry("orca.calibration.last")));
    const CalibrationEntryHandle last = registry.find("orca.calibration.last");
    REQUIRE(last != nullptr);
    CHECK(registry.remove("orca.calibration.filler.8"));
    CHECK(registry.find("orca.calibration.first") == first);
    CHECK(registry.find("orca.calibration.last") == last);
    CHECK(first->id == "orca.calibration.first");
    CHECK(last->id == "orca.calibration.last");
}

TEST_CASE("A removed calibration entry stays alive through a retained session", "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        id       = "orca.calibration.test.session";
    const ScopedRegistryEntry cleanup(registry, id);

    REQUIRE(registry.add(test_entry(id)));
    const std::optional<CalibrationSession> session = find_calibration_session(id);
    REQUIRE(session.has_value());
    REQUIRE(session->entry != nullptr);

    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK_FALSE(find_calibration_session(id).has_value());

    // The retained session still owns the entry and its calibration object.
    REQUIRE(session->entry != nullptr);
    CHECK(session->entry->id == id);
    REQUIRE(session->entry->calibration != nullptr);
    CHECK(session->entry->calibration->id() == std::string_view(id));

    int                  activations = 0;
    CalibrationSessionHost host;
    host.activate_dialog = [&activations](const CalibrationSession& retained) {
        ++activations;
        return retained.entry != nullptr;
    };
    CHECK(host.activate_dialog(*session));
    CHECK(activations == 1);
}

TEST_CASE("A calibration held for dispatch survives its entry's removal", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.dispatch";

    auto calibration = std::make_shared<TestCalibration>(id, "orca");
    calibration->set_supports_mode(true);
    calibration->set_on_supports_mode([&registry, &id] { registry.remove(id); });

    CalibrationEntry entry = test_entry(id);
    entry.calibration      = calibration;
    REQUIRE(registry.add(std::move(entry)));

    // This is the owner a dispatch holds while it calls into the calibration.
    const std::shared_ptr<const ProjectCalibration> held = calibration;
    calibration.reset();

    CHECK(held->supports_mode(CalibMode::Calib_Temp_Tower));
    CHECK(registry.find(id) == nullptr);
    CHECK(held->id() == std::string_view(id));
}

TEST_CASE("A mode lookup survives an entry removing itself from its predicate", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.reentrant";

    auto calibration = std::make_shared<TestCalibration>(id, "orca");
    calibration->set_supports_mode(true);
    calibration->set_on_supports_mode([&registry, &id] { registry.remove(id); });

    CalibrationEntry entry = test_entry(id);
    entry.calibration      = calibration;
    REQUIRE(registry.add(std::move(entry)));

    CHECK(registry.find(CalibMode::Calib_Temp_Tower) == nullptr);
    CHECK(registry.find(id) == nullptr);
}

TEST_CASE("A calibration entry snapshot survives reentrant removal", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.first")));
    REQUIRE(registry.add(test_entry("orca.calibration.second")));

    const std::vector<CalibrationEntryHandle> snapshot = registry.entries();
    REQUIRE(snapshot.size() == 2);

    REQUIRE(registry.remove("orca.calibration.first"));
    REQUIRE(snapshot[0] != nullptr);
    CHECK(snapshot[0]->id == "orca.calibration.first");
    CHECK(snapshot[1]->id == "orca.calibration.second");
    CHECK(registry.entries().size() == 1);
}

TEST_CASE("The calibration registry owns a runtime entry's metadata", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    std::string label      = "Custom calibration";
    std::string tooltip    = "Custom tooltip";
    std::string submenu    = "Custom group";
    std::string menu_group = "Custom menu group";

    CalibrationEntry entry    = test_entry("orca.calibration.custom");
    entry.menu_label          = label;
    entry.tooltip             = tooltip;
    entry.submenu             = submenu;
    entry.menu_group          = menu_group;
    entry.translate_metadata  = false;
    REQUIRE(registry.add(std::move(entry)));

    label.assign("changed");
    tooltip.assign("changed");
    submenu.assign("changed");
    menu_group.assign("changed");

    const CalibrationEntryHandle stored = registry.find("orca.calibration.custom");
    REQUIRE(stored != nullptr);
    CHECK(stored->menu_label == "Custom calibration");
    CHECK(stored->tooltip == "Custom tooltip");
    CHECK(stored->submenu == "Custom group");
    CHECK(stored->menu_group == "Custom menu group");
    CHECK_FALSE(stored->translate_metadata);
}

TEST_CASE("The calibration registry notifies subscribers only when an entry changes", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    int                changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    REQUIRE(registry.add(test_entry("orca.calibration.watched")));
    CHECK(changes == 1);

    CHECK_FALSE(registry.add(test_entry("orca.calibration.watched")));
    CHECK(changes == 1);

    CHECK_FALSE(registry.remove("orca.calibration.unknown"));
    CHECK(changes == 1);

    CHECK(registry.remove("orca.calibration.watched"));
    CHECK(changes == 2);
}

TEST_CASE("A calibration subscriber may remove an entry while being notified", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    int                changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&] {
        ++changes;
        registry.remove("orca.calibration.first");
    });

    REQUIRE(registry.add(test_entry("orca.calibration.first")));
    REQUIRE(registry.add(test_entry("orca.calibration.second")));
    CHECK(changes == 3);
    CHECK(registry.find("orca.calibration.first") == nullptr);
    CHECK(registry.find("orca.calibration.second") != nullptr);
}

TEST_CASE("A destroyed calibration subscription stops receiving changes", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    int                changes = 0;
    {
        const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });
        REQUIRE(registry.add(test_entry("orca.calibration.watched")));
        CHECK(changes == 1);
    }

    REQUIRE(registry.add(test_entry("orca.calibration.other")));
    CHECK(changes == 1);
}

TEST_CASE("Independent menu and hosted panel subscribers observe hosted registration until they unsubscribe", "[CalibrationRegistry]")
{
    // These are independent registry consumers; actual GUI refresh behavior is outside this test.
    CalibrationRegistry    registry;
    int                    menu_changes  = 0;
    int                    panel_changes = 0;
    CalibrationSubscription menu  = registry.subscribe([&menu_changes] { ++menu_changes; });
    CalibrationSubscription panel = registry.subscribe([&panel_changes] { ++panel_changes; });

    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.watched")));
    CHECK(menu_changes == 1);
    CHECK(panel_changes == 1);

    CHECK_FALSE(registry.add(test_hosted_entry("orca.calibration.test.hosted.watched")));
    CHECK(menu_changes == 1);
    CHECK(panel_changes == 1);

    panel = CalibrationSubscription{};
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.other")));
    CHECK(menu_changes == 2);
    CHECK(panel_changes == 1);

    menu = CalibrationSubscription{};
    REQUIRE(registry.remove("orca.calibration.test.hosted.other"));
    CHECK(menu_changes == 2);
    CHECK(panel_changes == 1);
}

TEST_CASE("A calibration subscription is safe to destroy after its registry", "[CalibrationRegistry]")
{
    CalibrationSubscription subscription;
    {
        CalibrationRegistry registry;
        subscription = registry.subscribe([] {});
    }
    SUCCEED("the registry is gone and the subscription is destroyed afterwards");
}

TEST_CASE("A calibration subscriber may unsubscribe while it is being notified", "[CalibrationRegistry]")
{
    CalibrationRegistry     registry;
    int                     changes = 0;
    CalibrationSubscription subscription;
    subscription = registry.subscribe([&] {
        ++changes;
        subscription = CalibrationSubscription{};
    });

    REQUIRE(registry.add(test_entry("orca.calibration.watched")));
    CHECK(changes == 1);

    REQUIRE(registry.add(test_entry("orca.calibration.other")));
    CHECK(changes == 1);
}

TEST_CASE("A calibration subscriber can unsubscribe another during notification", "[CalibrationRegistry]")
{
    CalibrationRegistry     registry;
    CalibrationSubscription later;
    int                     later_calls = 0;
    const CalibrationSubscription first = registry.subscribe([&] {
        later = CalibrationSubscription{};
    });
    later = registry.subscribe([&] { ++later_calls; });

    REQUIRE(registry.add(test_entry("orca.calibration.watched")));
    CHECK(later_calls == 0);
}

TEST_CASE("A calibration subscriber removed during nested notification is not called", "[CalibrationRegistry]")
{
    CalibrationRegistry     registry;
    CalibrationSubscription later;
    int                     first_calls = 0;
    int                     later_calls = 0;
    const CalibrationSubscription first = registry.subscribe([&] {
        if (++first_calls == 1)
            registry.remove("orca.calibration.watched");
        else
            later = CalibrationSubscription{};
    });
    later = registry.subscribe([&] { ++later_calls; });

    REQUIRE(registry.add(test_entry("orca.calibration.watched")));
    CHECK(first_calls == 2);
    CHECK(later_calls == 0);
}

TEST_CASE("A calibration wizard dispatch uses its resolved registration", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    CalibrationEntry entry = test_entry("orca.calibration.watched");
    int original_calls = 0;
    auto original = std::make_shared<TestCalibration>(entry.id, entry.provider);
    original->set_on_open([&](const CalibrationEntryHandle&) { ++original_calls; });
    entry.calibration = original;
    REQUIRE(registry.add(std::move(entry)));
    const CalibrationEntryHandle resolved = registry.find("orca.calibration.watched");
    REQUIRE(resolved != nullptr);
    REQUIRE(registry.remove("orca.calibration.watched"));
    REQUIRE(registry.add(test_entry("orca.calibration.watched")));

    CHECK(run_calibration_wizard(resolved, nullptr, nullptr));
    CHECK(original_calls == 1);
}

TEST_CASE("Overlapping calibration providers keep their own defaults and checks", "[CalibrationRegistry]")
{
    using Catch::Matchers::WithinAbs;
    CalibrationRegistry registry;
    const CalibMode    mode = CalibMode::Calib_Temp_Tower;

    const auto first  = std::make_shared<TestCalibration>("orca.calibration.test.overlap.first", "first-provider");
    const auto second = std::make_shared<TestCalibration>("orca.calibration.test.overlap.second", "second-provider");
    for (const std::shared_ptr<TestCalibration>& calibration : {first, second})
        calibration->set_supports_mode(true);

    Calib_Params first_defaults;
    first_defaults.start = 210;
    first_defaults.end   = 190;
    first->set_default_params(first_defaults);
    first->set_check(CalibParamsError::Range);
    Calib_Params second_defaults;
    second_defaults.start = 240;
    second_defaults.end   = 200;
    second->set_default_params(second_defaults);
    second->set_check(CalibParamsError::None);

    CalibrationEntry first_entry  = test_entry(std::string(first->id()));
    first_entry.provider          = std::string(first->provider());
    first_entry.calibration       = first;
    CalibrationEntry second_entry = test_entry(std::string(second->id()));
    second_entry.provider         = std::string(second->provider());
    second_entry.calibration      = second;
    REQUIRE(registry.add(std::move(first_entry)));
    REQUIRE(registry.add(std::move(second_entry)));

    const CalibrationEntryHandle first_handle  = registry.find(first->id());
    const CalibrationEntryHandle second_handle = registry.find(second->id());
    REQUIRE(first_handle != nullptr);
    REQUIRE(second_handle != nullptr);
    CHECK(first_handle != second_handle);
    CHECK(registry.find(mode) == first_handle);
    REQUIRE(first_handle->calibration != nullptr);
    REQUIRE(second_handle->calibration != nullptr);

    const DynamicPrintConfig printer;
    const Calib_Params first_params  = first_handle->calibration->default_params(mode, printer);
    const Calib_Params second_params = second_handle->calibration->default_params(mode, printer);
    CHECK_THAT(first_params.start, WithinAbs(210.0, 1e-9));
    CHECK_THAT(second_params.start, WithinAbs(240.0, 1e-9));
    CHECK(first_handle->calibration->check(first_params, printer) == CalibParamsError::Range);
    CHECK(second_handle->calibration->check(second_params, printer) == CalibParamsError::None);

    int first_opens  = 0;
    int second_opens = 0;
    first->set_on_open([&first_opens](const CalibrationEntryHandle&) { ++first_opens; });
    second->set_on_open([&second_opens](const CalibrationEntryHandle&) { ++second_opens; });
    CHECK(run_calibration_wizard(second_handle, nullptr, nullptr));
    CHECK(first_opens == 0);
    CHECK(second_opens == 1);
}

TEST_CASE("A calibration wizard keeps the selected entry when its open callback replaces it", "[CalibrationRegistry]")
{
    using Catch::Matchers::WithinAbs;
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.open.replaced";

    const auto selected = std::make_shared<TestCalibration>(id, "orca");
    selected->set_supports_mode(true);
    Calib_Params selected_defaults;
    selected_defaults.start = 210;
    selected_defaults.end   = 190;
    selected->set_default_params(selected_defaults);
    selected->set_check(CalibParamsError::Range);
    CalibrationEntry selected_entry = test_entry(id);
    selected_entry.calibration      = selected;
    REQUIRE(registry.add(std::move(selected_entry)));
    CalibrationEntryHandle selected_handle = registry.find(id);
    REQUIRE(selected_handle != nullptr);
    std::weak_ptr<const CalibrationEntry> weak_observed = selected_handle;

    const auto replacement = std::make_shared<TestCalibration>(id, "orca");
    replacement->set_supports_mode(true);
    Calib_Params replacement_defaults;
    replacement_defaults.start = 240;
    replacement_defaults.end   = 200;
    replacement->set_default_params(replacement_defaults);
    replacement->set_check(CalibParamsError::None);
    int replacement_opens = 0;
    replacement->set_on_open([&replacement_opens](const CalibrationEntryHandle&) { ++replacement_opens; });

    int selected_opens = 0;
    selected->set_on_open([&](const CalibrationEntryHandle& opened) {
        ++selected_opens;
        REQUIRE(registry.remove(id));
        CalibrationEntry replacement_entry = test_entry(id);
        replacement_entry.calibration      = replacement;
        REQUIRE(registry.add(std::move(replacement_entry)));
        selected_handle.reset();
        CHECK(selected_handle == nullptr);
        CHECK_FALSE(weak_observed.expired());
        REQUIRE(opened != nullptr);
        CHECK(opened->id == id);
        REQUIRE(opened->calibration != nullptr);
        CHECK(opened->calibration == selected);
        const DynamicPrintConfig printer;
        const Calib_Params defaults = opened->calibration->default_params(CalibMode::Calib_Temp_Tower, printer);
        CHECK_THAT(defaults.start, WithinAbs(210.0, 1e-9));
        CHECK(opened->calibration->check(defaults, printer) == CalibParamsError::Range);
    });

    CHECK(run_calibration_wizard(selected_handle, nullptr, nullptr));
    CHECK(selected_opens == 1);
    CHECK(replacement_opens == 0);
    CHECK(selected_handle == nullptr);
    CHECK(weak_observed.expired());
    const CalibrationEntryHandle current = registry.find(id);
    REQUIRE(current != nullptr);
    CHECK(current->calibration == replacement);
}

TEST_CASE("Adding and removing a dynamic calibration leaves the built-ins unchanged", "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::vector<std::string> before = entry_ids(registry);

    const ScopedRegistryEntry cleanup(registry, "orca.calibration.test.dynamic");
    CalibrationEntry          dynamic_entry = test_entry("orca.calibration.test.dynamic");
    REQUIRE(registry.add(std::move(dynamic_entry)));

    const std::vector<std::string> after = entry_ids(registry);
    REQUIRE(after.size() == before.size() + 1);
    CHECK(std::equal(before.begin(), before.end(), after.begin()));
    CHECK(after.back() == "orca.calibration.test.dynamic");
    CHECK(registry.find("orca.calibration.temperature") != nullptr);
}

TEST_CASE("The calibration registry refuses a duplicate built-in id without changing the original", "[CalibrationRegistry]")
{
    CalibrationRegistry&    registry    = Slic3r::GUI::calibration_registry();
    const CalibrationEntryHandle temperature = registry.find("orca.calibration.temperature");
    REQUIRE(temperature != nullptr);

    CalibrationEntry duplicate = *temperature;
    CHECK_FALSE(registry.add(std::move(duplicate)));
    CHECK(registry.find("orca.calibration.temperature") == temperature);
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
        const std::shared_ptr<const ProjectCalibration> calibration = find_calibration(mode);
        REQUIRE(calibration != nullptr);
        CHECK(calibration->check(params, printer) == CalibParamsError::None);
        CHECK(check_calibration_params(params, printer) == CalibParamsError::None);
    }
}

TEST_CASE("The calibration registry refuses an entry whose calibration identity disagrees", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry wrong_id = test_entry("orca.calibration.test");
    wrong_id.calibration      = std::make_shared<TestCalibration>("orca.calibration.other", wrong_id.provider);
    CHECK_FALSE(registry.add(wrong_id));
    CHECK(registry.entries().empty());

    CalibrationEntry wrong_provider = test_entry("orca.calibration.test");
    wrong_provider.calibration      = std::make_shared<TestCalibration>(wrong_provider.id, "other");
    CHECK_FALSE(registry.add(wrong_provider));
    CHECK(registry.entries().empty());

    CHECK(registry.add(test_entry("orca.calibration.test")));
    CHECK(registry.entries().size() == 1);
}

TEST_CASE("A desktop calibration entry needs its object", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    CalibrationEntry entry = test_entry("orca.calibration.test");
    entry.calibration      = nullptr;
    CHECK_FALSE(registry.add(entry));
    CHECK(registry.entries().empty());

    REQUIRE(registry.add(test_entry("orca.calibration.test")));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->calibration != nullptr);
}

TEST_CASE("Hosted calibrations keep their registration order among desktop entries", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.desktop.first")));
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.flow")));
    REQUIRE(registry.add(test_entry("orca.calibration.desktop.second")));
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.pressure")));

    const std::vector<std::string> ids = entry_ids(registry);
    const std::vector<std::string> expected_ids = {
        "orca.calibration.desktop.first",
        "orca.calibration.test.hosted.flow",
        "orca.calibration.desktop.second",
        "orca.calibration.test.hosted.pressure",
    };
    CHECK(ids == expected_ids);

    const std::vector<CalibrationEntryHandle> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 2);
    CHECK(hosted[0] == registry.find("orca.calibration.test.hosted.flow"));
    CHECK(hosted[1] == registry.find("orca.calibration.test.hosted.pressure"));
    REQUIRE(hosted[0]->printer_calibration != nullptr);
    REQUIRE(hosted[1]->printer_calibration != nullptr);
    CHECK(hosted[0]->printer_calibration->id() == std::string_view(hosted[0]->id));
    CHECK(hosted[1]->printer_calibration->id() == std::string_view(hosted[1]->id));
}

TEST_CASE("A removed hosted calibration stays alive through a retained handle", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.pressure")));
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.flow")));

    const CalibrationEntryHandle retained = registry.find("orca.calibration.test.hosted.pressure");
    REQUIRE(retained != nullptr);
    const std::shared_ptr<const PrinterCalibration> facet = retained->printer_calibration;
    REQUIRE(facet != nullptr);

    REQUIRE(registry.remove("orca.calibration.test.hosted.pressure"));

    CHECK(registry.find("orca.calibration.test.hosted.pressure") == nullptr);
    const std::vector<CalibrationEntryHandle> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 1);
    CHECK(hosted[0]->id == "orca.calibration.test.hosted.flow");

    // The retained handle still owns the removed entry and its printer calibration facet.
    REQUIRE(retained != nullptr);
    CHECK(retained->id == "orca.calibration.test.hosted.pressure");
    CHECK(retained->printer_calibration == facet);
    REQUIRE(retained->printer_calibration != nullptr);
    CHECK(retained->printer_calibration->id() == std::string_view(retained->id));
}

TEST_CASE("Re-registering a removed hosted calibration notifies and creates a distinct handle", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    int                 changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    const std::string target   = "orca.calibration.test.hosted.reregister";
    const std::string survivor = "orca.calibration.test.hosted.survivor";
    REQUIRE(registry.add(test_hosted_entry(target, Slic3r::GUI::kBuiltinCalibrationProvider, "First page")));
    REQUIRE(registry.add(test_hosted_entry(survivor, Slic3r::GUI::kBuiltinCalibrationProvider, "Survivor page")));
    CHECK(changes == 2);

    const CalibrationEntryHandle old_handle = registry.find(target);
    REQUIRE(old_handle != nullptr);
    const std::vector<CalibrationEntryHandle> initial_pages = registry.hosted_pages();
    REQUIRE(initial_pages.size() == 2);
    CHECK(initial_pages[0] == old_handle);
    CHECK(initial_pages[1] == registry.find(survivor));

    REQUIRE(registry.remove(target));
    CHECK(changes == 3);
    CHECK(registry.find(target) == nullptr);
    const std::vector<CalibrationEntryHandle> surviving_pages = registry.hosted_pages();
    REQUIRE(surviving_pages.size() == 1);
    CHECK(surviving_pages[0] == registry.find(survivor));
    CHECK(old_handle->id == target);
    CHECK(old_handle->panel_label == "First page");

    REQUIRE(registry.add(test_hosted_entry(target, Slic3r::GUI::kBuiltinCalibrationProvider, "New page")));
    CHECK(changes == 4);
    const CalibrationEntryHandle new_handle = registry.find(target);
    REQUIRE(new_handle != nullptr);
    CHECK(new_handle != old_handle);
    CHECK(new_handle->panel_label == "New page");
    CHECK(old_handle->panel_label == "First page");
    CHECK(new_handle->printer_calibration != old_handle->printer_calibration);

    // The surviving entry keeps its earlier position; the re-registered entry appends.
    const std::vector<CalibrationEntryHandle> pages = registry.hosted_pages();
    REQUIRE(pages.size() == 2);
    CHECK(pages[0] == registry.find(survivor));
    CHECK(pages[1] == new_handle);
}

TEST_CASE("A hosted calibration requires a panel label and refuses a menu label", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry missing_panel_label = test_hosted_entry("orca.calibration.test.hosted.flow");
    missing_panel_label.panel_label.clear();
    CHECK_FALSE(registry.add(missing_panel_label));

    CalibrationEntry labelled = test_hosted_entry("orca.calibration.test.hosted.flow");
    labelled.menu_label       = "Flow rate";
    CHECK_FALSE(registry.add(labelled));
    CHECK(registry.entries().empty());

    labelled.menu_label.clear();
    REQUIRE(registry.add(labelled));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->menu_label.empty());
}

TEST_CASE("A hosted calibration requires one matching printer calibration facet", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry missing_facet = test_hosted_entry("orca.calibration.test.hosted.flow");
    missing_facet.printer_calibration = nullptr;
    CHECK_FALSE(registry.add(missing_facet));

    CalibrationEntry both_facets = test_entry("orca.calibration.test.hosted.hybrid");
    both_facets.printer_calibration = std::make_shared<TestPrinterCalibration>(both_facets.id, both_facets.provider);
    CHECK_FALSE(registry.add(both_facets));

    CalibrationEntry wrong_id = test_hosted_entry("orca.calibration.test.hosted.flow");
    wrong_id.printer_calibration = std::make_shared<TestPrinterCalibration>("orca.calibration.other", wrong_id.provider);
    CHECK_FALSE(registry.add(wrong_id));

    CalibrationEntry wrong_provider = test_hosted_entry("orca.calibration.test.hosted.flow");
    wrong_provider.printer_calibration = std::make_shared<TestPrinterCalibration>(wrong_provider.id, "other");
    CHECK_FALSE(registry.add(wrong_provider));

    CalibrationEntry empty_id = test_hosted_entry("");
    CHECK_FALSE(registry.add(empty_id));

    CalibrationEntry empty_provider = test_hosted_entry("orca.calibration.test.hosted.flow", "");
    CHECK_FALSE(registry.add(empty_provider));

    CHECK(registry.entries().empty());

    CalibrationEntry matched = test_hosted_entry("orca.calibration.test.hosted.flow");
    REQUIRE(registry.add(matched));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->printer_calibration != nullptr);
}

TEST_CASE("A hosted calibration does not match a project mode", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.flow")));

    CHECK(registry.find("orca.calibration.test.hosted.flow") != nullptr);
    CHECK(registry.find(CalibMode::Calib_Flow_Rate) == nullptr);
    CHECK(registry.find(CalibMode::Calib_None) == nullptr);
}

TEST_CASE("The built-in calibration registry identifies the nine menu wizards by stable ids", "[CalibrationRegistry]")
{
    struct Expected
    {
        CalibrationSessionLifetime lifetime;
        const char* id;
    };
    const Expected expected[] = {
        {CalibrationSessionLifetime::Cached, "orca.calibration.temperature"},
        {CalibrationSessionLifetime::Cached, "orca.calibration.max_volumetric"},
        {CalibrationSessionLifetime::Cached, "orca.calibration.pressure_advance"},
        {CalibrationSessionLifetime::Cached, "orca.calibration.flow_ratio"},
        {CalibrationSessionLifetime::Cached, "orca.calibration.retraction"},
        {CalibrationSessionLifetime::Fresh, "orca.calibration.cornering"},
        {CalibrationSessionLifetime::Fresh, "orca.calibration.input_shaping.frequency"},
        {CalibrationSessionLifetime::Fresh, "orca.calibration.input_shaping.damping"},
        {CalibrationSessionLifetime::Cached, "orca.calibration.vfa"},
    };

    const CalibrationRegistry&                registry = Slic3r::GUI::calibration_registry();
    const std::vector<CalibrationEntryHandle> entries  = registry.entries();
    REQUIRE(entries.size() == 13);

    // The desktop wizards come first, in menu order, as the top bar and native menu populate them.
    auto entry_it = entries.begin();
    for (const Expected& item : expected) {
        INFO(item.id);
        REQUIRE(entry_it != entries.end());
        const CalibrationEntryHandle& handle = *entry_it++;
        const CalibrationEntry&       entry  = *handle;
        CHECK(entry.id == item.id);
        CHECK(entry.provider == "orca");
        CHECK(entry.id.rfind("orca.calibration.", 0) == 0);
        CHECK(entry.printer_calibration == nullptr);
        CHECK(entry.device_calibration == nullptr);
        CHECK(entry.lifetime == item.lifetime);
        CHECK(entry.menu_group.empty());
        CHECK(entry.translate_metadata);
        CHECK(registry.find(item.id) == handle);

        const std::optional<CalibrationSession> session = find_calibration_session(item.id);
        REQUIRE(session.has_value());
        CHECK(session->target == CalibrationSessionTarget::Dialog);
        REQUIRE(session->entry != nullptr);
        CHECK(session->entry->id == item.id);
    }

    // The hosted printer pages follow the desktop wizards, then the device dialogs.
    for (int i = 0; i < 2; ++i) {
        REQUIRE(entry_it != entries.end());
        CHECK((*entry_it)->printer_calibration != nullptr);
        CHECK((*entry_it)->calibration == nullptr);
        ++entry_it;
    }
    REQUIRE(entry_it != entries.end());
    CHECK((*entry_it)->id == "orca.calibration.device.hardware");
    CHECK((*entry_it)->device_calibration != nullptr);
    CHECK((*entry_it)->calibration == nullptr);
    ++entry_it;
    REQUIRE(entry_it != entries.end());
    CHECK((*entry_it)->id == "orca.calibration.device.extrusion");
    CHECK((*entry_it)->device_calibration != nullptr);
    CHECK((*entry_it)->calibration == nullptr);
    ++entry_it;
    CHECK(entry_it == entries.end());

    // The calibration guide is an external link, not a calibration session.
    CHECK(registry.find("orca.calibration.guide") == nullptr);
}

TEST_CASE("The built-in device calibration dialogs are ordered and expose their identity", "[CalibrationRegistry]")
{
    const CalibrationRegistry&                 registry = Slic3r::GUI::calibration_registry();
    const std::vector<CalibrationEntryHandle> devices  = registry.device_dialogs();
    REQUIRE(devices.size() == 2);

    REQUIRE(devices[0]->id == "orca.calibration.device.hardware");
    CHECK(devices[0]->provider == "orca");
    REQUIRE(devices[0]->device_calibration != nullptr);
    CHECK(devices[0]->device_calibration->id() == std::string_view(devices[0]->id));
    CHECK(devices[0]->device_calibration->provider() == std::string_view(devices[0]->provider));
    CHECK(devices[0]->calibration == nullptr);
    CHECK(devices[0]->printer_calibration == nullptr);
    CHECK(devices[0]->menu_label.empty());
    CHECK(devices[0]->panel_label.empty());
    CHECK(devices[0]->lifetime == CalibrationSessionLifetime::Cached);
    CHECK(registry.find("orca.calibration.device.hardware") == devices[0]);

    REQUIRE(devices[1]->id == "orca.calibration.device.extrusion");
    CHECK(devices[1]->provider == "orca");
    REQUIRE(devices[1]->device_calibration != nullptr);
    CHECK(devices[1]->device_calibration->id() == std::string_view(devices[1]->id));
    CHECK(devices[1]->device_calibration->provider() == std::string_view(devices[1]->provider));
    CHECK(devices[1]->calibration == nullptr);
    CHECK(devices[1]->printer_calibration == nullptr);
    CHECK(devices[1]->menu_label.empty());
    CHECK(devices[1]->panel_label.empty());
    CHECK(devices[1]->lifetime == CalibrationSessionLifetime::Cached);
    CHECK(registry.find("orca.calibration.device.extrusion") == devices[1]);
}

TEST_CASE("The built-in calibration registry exposes the hosted printer wizard pages in panel order", "[CalibrationRegistry]")
{
    const CalibrationRegistry&                registry = Slic3r::GUI::calibration_registry();
    const std::vector<CalibrationEntryHandle> hosted   = registry.hosted_pages();
    REQUIRE(hosted.size() == 2);

    REQUIRE(hosted[0]->id == "orca.calibration.printer.pressure_advance");
    CHECK(hosted[0]->provider == "orca");
    REQUIRE(hosted[0]->printer_calibration != nullptr);
    CHECK(hosted[0]->printer_calibration->id() == std::string_view(hosted[0]->id));
    CHECK(hosted[0]->printer_calibration->provider() == std::string_view(hosted[0]->provider));
    CHECK(hosted[0]->menu_label.empty());
    CHECK(hosted[0]->panel_label == "Flow Dynamics");
    CHECK(hosted[0]->translate_metadata);

    CHECK(hosted[1]->id == "orca.calibration.printer.flow_rate");
    CHECK(hosted[1]->provider == "orca");
    REQUIRE(hosted[1]->printer_calibration != nullptr);
    CHECK(hosted[1]->printer_calibration->id() == std::string_view(hosted[1]->id));
    CHECK(hosted[1]->printer_calibration->provider() == std::string_view(hosted[1]->provider));
    CHECK(hosted[1]->menu_label.empty());
    CHECK(hosted[1]->panel_label == "Flow ratio");
    CHECK(hosted[1]->translate_metadata);

    CHECK(registry.find("orca.calibration.printer.pressure_advance") == hosted[0]);
    CHECK(registry.find("orca.calibration.printer.flow_rate") == hosted[1]);
}

TEST_CASE("A third hosted calibration registers after the built-ins with its own panel metadata", "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        id       = "orca.calibration.test.hosted.third";
    const ScopedRegistryEntry cleanup(registry, id);

    std::string      panel_label = "Third hosted calibration";
    CalibrationEntry third       = test_hosted_entry(id, Slic3r::GUI::kBuiltinCalibrationProvider, panel_label);
    third.translate_metadata     = false;
    REQUIRE(registry.add(std::move(third)));
    panel_label.assign("changed");

    const std::vector<CalibrationEntryHandle> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 3);
    CHECK(hosted[0]->id == "orca.calibration.printer.pressure_advance");
    CHECK(hosted[1]->id == "orca.calibration.printer.flow_rate");
    REQUIRE(hosted[2]->id == id);
    CHECK(hosted[2] == registry.find(id));
    CHECK(hosted[2]->panel_label == "Third hosted calibration");
    CHECK_FALSE(hosted[2]->translate_metadata);
    REQUIRE(hosted[2]->printer_calibration != nullptr);
    CHECK(hosted[2]->printer_calibration->id() == std::string_view(id));
}

TEST_CASE("A device calibration requires one matching facet and no desktop metadata", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry no_facet = test_device_entry("orca.calibration.test.device.empty");
    no_facet.device_calibration = nullptr;
    CHECK_FALSE(registry.add(no_facet));

    CalibrationEntry project_and_device = test_entry("orca.calibration.test.device.hybrid.project");
    project_and_device.device_calibration =
        std::make_shared<TestDeviceCalibration>(project_and_device.id, project_and_device.provider);
    CHECK_FALSE(registry.add(project_and_device));

    CalibrationEntry hosted_and_device = test_hosted_entry("orca.calibration.test.device.hybrid.hosted");
    hosted_and_device.device_calibration =
        std::make_shared<TestDeviceCalibration>(hosted_and_device.id, hosted_and_device.provider);
    CHECK_FALSE(registry.add(hosted_and_device));

    const auto metadata = [](CalibrationEntry entry, auto&& set_metadata) {
        set_metadata(entry);
        return entry;
    };
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.menu_label = "Calibration"; })));
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.panel_label = "Calibration"; })));
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.tooltip = "Calibration"; })));
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.menubar_tooltip = "Calibration"; })));
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.submenu = "Calibration"; })));
    CHECK_FALSE(registry.add(metadata(test_device_entry("orca.calibration.test.device.meta"),
                                      [](CalibrationEntry& entry) { entry.menu_group = "Calibration"; })));

    CalibrationEntry wrong_id = test_device_entry("orca.calibration.test.device.flow");
    wrong_id.device_calibration = std::make_shared<TestDeviceCalibration>("orca.calibration.other", wrong_id.provider);
    CHECK_FALSE(registry.add(wrong_id));

    CalibrationEntry wrong_provider = test_device_entry("orca.calibration.test.device.flow");
    wrong_provider.device_calibration = std::make_shared<TestDeviceCalibration>(wrong_provider.id, "other");
    CHECK_FALSE(registry.add(wrong_provider));

    CalibrationEntry empty_id = test_device_entry("");
    CHECK_FALSE(registry.add(empty_id));
    CalibrationEntry empty_provider = test_device_entry("orca.calibration.test.device.flow", "");
    CHECK_FALSE(registry.add(empty_provider));
    CHECK(registry.entries().empty());

    CalibrationEntry matched = test_device_entry("orca.calibration.test.device.flow");
    REQUIRE(registry.add(std::move(matched)));
    REQUIRE(registry.entries().size() == 1);
    const CalibrationEntryHandle handle = registry.entries().front();
    REQUIRE(handle->device_calibration != nullptr);
    CHECK(handle->calibration == nullptr);
    CHECK(handle->printer_calibration == nullptr);
    CHECK(handle->device_calibration->id() == std::string_view(handle->id));
    CHECK(handle->device_calibration->provider() == std::string_view(handle->provider));
}

TEST_CASE("Device dialogs are discovered in registration order among all entry kinds", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.test.order.project")));
    REQUIRE(registry.add(test_device_entry("orca.calibration.test.order.device.first")));
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.order.hosted")));
    REQUIRE(registry.add(test_device_entry("orca.calibration.test.order.device.second")));

    const std::vector<CalibrationEntryHandle> devices = registry.device_dialogs();
    REQUIRE(devices.size() == 2);
    CHECK(devices[0]->id == "orca.calibration.test.order.device.first");
    CHECK(devices[1]->id == "orca.calibration.test.order.device.second");
    CHECK(devices[0] == registry.find("orca.calibration.test.order.device.first"));
    CHECK(devices[1] == registry.find("orca.calibration.test.order.device.second"));
}

TEST_CASE("A removed device calibration stays alive through a retained handle and re-registration makes a distinct entry",
          "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.device.reregister";

    CalibrationEntry first_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> first_facet = first_entry.device_calibration;
    REQUIRE(registry.add(std::move(first_entry)));
    const CalibrationEntryHandle first_handle = registry.find(id);
    REQUIRE(first_handle != nullptr);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs()[0] == first_handle);

    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK(registry.device_dialogs().empty());
    REQUIRE(first_handle->device_calibration != nullptr);
    CHECK(first_handle->device_calibration == first_facet);
    CHECK(first_handle->id == id);

    CalibrationEntry second_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> second_facet = second_entry.device_calibration;
    REQUIRE(registry.add(std::move(second_entry)));
    const CalibrationEntryHandle second_handle = registry.find(id);
    REQUIRE(second_handle != nullptr);
    CHECK(second_handle != first_handle);
    REQUIRE(second_handle->device_calibration != nullptr);
    CHECK(second_handle->device_calibration == second_facet);
    CHECK(second_handle->device_calibration != first_facet);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs()[0] == second_handle);
}

TEST_CASE("The calibration session boundary dispatches device sessions only to the device callback", "[CalibrationRegistry]")
{
    const std::optional<CalibrationSession> hardware = find_calibration_session("orca.calibration.device.hardware");
    REQUIRE(hardware.has_value());
    CHECK(hardware->target == CalibrationSessionTarget::DeviceDialog);
    REQUIRE(hardware->entry != nullptr);
    CHECK(hardware->entry->id == "orca.calibration.device.hardware");

    const std::optional<CalibrationSession> extrusion = find_calibration_session("orca.calibration.device.extrusion");
    REQUIRE(extrusion.has_value());
    CHECK(extrusion->target == CalibrationSessionTarget::DeviceDialog);
    REQUIRE(extrusion->entry != nullptr);
    CHECK(extrusion->entry->id == "orca.calibration.device.extrusion");

    int         dialogs_activated = 0;
    int         pages_activated   = 0;
    int         devices_activated = 0;
    std::string expected_device_id;
    CalibrationSessionHost host;
    host.activate_dialog = [&](const CalibrationSession&) {
        ++dialogs_activated;
        return true;
    };
    host.activate_page = [&](const CalibrationSession&) {
        ++pages_activated;
        return true;
    };
    host.activate_device = [&](const CalibrationSession& session) {
        ++devices_activated;
        CHECK(session.target == CalibrationSessionTarget::DeviceDialog);
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->id == expected_device_id);
        CHECK(session.entry->device_calibration != nullptr);
        return true;
    };

    expected_device_id = "orca.calibration.device.hardware";
    CHECK(activate_calibration_session(expected_device_id, host));
    expected_device_id = "orca.calibration.device.extrusion";
    CHECK(activate_calibration_session(expected_device_id, host));
    CHECK(devices_activated == 2);
    CHECK(dialogs_activated == 0);
    CHECK(pages_activated == 0);

    CalibrationSessionHost dialog_only;
    dialog_only.activate_dialog = host.activate_dialog;
    CHECK_FALSE(activate_calibration_session("orca.calibration.device.hardware", dialog_only));
    CHECK(dialogs_activated == 0);
}

TEST_CASE("Device activation retains the resolved registration through replacement and reentrant dispatch",
          "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        id       = "orca.calibration.test.device.session.replaced";
    const ScopedRegistryEntry cleanup(registry, id);

    CalibrationEntry original_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> original_facet = original_entry.device_calibration;
    REQUIRE(registry.add(std::move(original_entry)));
    const CalibrationEntryHandle original_handle = registry.find(id);
    REQUIRE(original_handle != nullptr);

    CalibrationEntry replacement_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> replacement_facet = replacement_entry.device_calibration;

    int                    outer_callbacks     = 0;
    int                    reentrant_callbacks = 0;
    int                    dialog_callbacks    = 0;
    int                    page_callbacks      = 0;
    CalibrationEntryHandle observed_outer;
    CalibrationEntryHandle observed_reentrant;

    CalibrationSessionHost host;
    host.activate_dialog = [&dialog_callbacks](const CalibrationSession&) {
        ++dialog_callbacks;
        return true;
    };
    host.activate_page = [&page_callbacks](const CalibrationSession&) {
        ++page_callbacks;
        return true;
    };
    host.activate_device = [&](const CalibrationSession& session) {
        REQUIRE(session.entry != nullptr);
        if (session.entry == original_handle) {
            ++outer_callbacks;
            observed_outer = session.entry;
            REQUIRE(registry.remove(id));
            REQUIRE(registry.add(std::move(replacement_entry)));
            CHECK(session.entry == original_handle);
            CHECK(session.entry->device_calibration == original_facet);
            // Reentrant dispatch resolves the replacement while the original callback is running.
            CHECK(activate_calibration_session(id, host));
        } else {
            ++reentrant_callbacks;
            observed_reentrant = session.entry;
            CHECK(session.entry != original_handle);
            CHECK(session.entry == registry.find(id));
            CHECK(session.entry->device_calibration == replacement_facet);
        }
        return true;
    };

    CHECK(activate_calibration_session(id, host));
    CHECK(outer_callbacks == 1);
    CHECK(reentrant_callbacks == 1);
    CHECK(dialog_callbacks == 0);
    CHECK(page_callbacks == 0);
    REQUIRE(observed_outer != nullptr);
    CHECK(observed_outer == original_handle);
    CHECK(observed_outer->device_calibration == original_facet);
    REQUIRE(observed_reentrant != nullptr);
    CHECK(observed_reentrant != original_handle);
    CHECK(observed_reentrant->device_calibration == replacement_facet);
    const CalibrationEntryHandle current = registry.find(id);
    REQUIRE(current != nullptr);
    CHECK(current == observed_reentrant);
    CHECK(current != observed_outer);
    CHECK(original_handle->id == id);
    CHECK(original_handle->device_calibration == original_facet);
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
        const CalibrationEntryHandle entry = registry.find(item.id);
        REQUIRE(entry != nullptr);
        REQUIRE(entry->calibration != nullptr);
        CHECK(entry->calibration->id() == std::string_view(item.id));
        CHECK(entry->calibration->provider() == std::string_view(entry->provider));
        CHECK(entry->calibration->provider() == std::string_view("orca"));
        CHECK(entry->calibration->supports_mode(item.mode));
        CHECK(find_calibration(item.id) == entry->calibration);
        CHECK(find_calibration(item.mode) == entry->calibration);
    }

    CHECK(find_calibration("orca.calibration.unknown") == nullptr);
    CHECK(find_calibration(CalibMode::Calib_None) == nullptr);
}

TEST_CASE("Each built-in desktop calibration is its concrete class with its exact modes", "[CalibrationRegistry]")
{
    struct Expected
    {
        const char* id;
        bool        temp_tower;
        bool        max_vol_speed;
        bool        pressure_advance;
        bool        flow_rate;
        bool        retraction;
        bool        cornering;
        bool        input_shaping_freq;
        bool        input_shaping_damp;
        bool        vfa;
    };
    const Expected expected[] = {
        {"orca.calibration.temperature", true, false, false, false, false, false, false, false, false},
        {"orca.calibration.max_volumetric", false, true, false, false, false, false, false, false, false},
        {"orca.calibration.pressure_advance", false, false, true, false, false, false, false, false, false},
        {"orca.calibration.flow_ratio", false, false, false, true, false, false, false, false, false},
        {"orca.calibration.retraction", false, false, false, false, true, false, false, false, false},
        {"orca.calibration.cornering", false, false, false, false, false, true, false, false, false},
        {"orca.calibration.input_shaping.frequency", false, false, false, false, false, false, true, false, false},
        {"orca.calibration.input_shaping.damping", false, false, false, false, false, false, false, true, false},
        {"orca.calibration.vfa", false, false, false, false, false, false, false, false, true},
    };

    const CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    for (const Expected& item : expected) {
        INFO(item.id);
        const CalibrationEntryHandle entry = registry.find(item.id);
        REQUIRE(entry != nullptr);
        REQUIRE(entry->calibration != nullptr);
        const ProjectCalibration& calibration = *entry->calibration;
        CHECK((dynamic_cast<const Slic3r::GUI::CalibTempTower*>(&calibration) != nullptr) == item.temp_tower);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibMaxVolSpeed*>(&calibration) != nullptr) == item.max_vol_speed);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibPressureAdvance*>(&calibration) != nullptr) == item.pressure_advance);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibFlowRate*>(&calibration) != nullptr) == item.flow_rate);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibRetraction*>(&calibration) != nullptr) == item.retraction);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibCornering*>(&calibration) != nullptr) == item.cornering);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibInputShapingFreq*>(&calibration) != nullptr) == item.input_shaping_freq);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibInputShapingDamp*>(&calibration) != nullptr) == item.input_shaping_damp);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibVFA*>(&calibration) != nullptr) == item.vfa);
        CHECK(calibration.supports_mode(CalibMode::Calib_None) == false);
    }

    const std::shared_ptr<const ProjectCalibration> pressure_advance = find_calibration("orca.calibration.pressure_advance");
    REQUIRE(pressure_advance != nullptr);
    CHECK(pressure_advance->supports_mode(CalibMode::Calib_PA_Tower));
    CHECK(pressure_advance->supports_mode(CalibMode::Calib_PA_Line));
    CHECK(pressure_advance->supports_mode(CalibMode::Calib_PA_Pattern));
    const std::shared_ptr<const ProjectCalibration> temperature = find_calibration("orca.calibration.temperature");
    REQUIRE(temperature != nullptr);
    CHECK(temperature->supports_mode(CalibMode::Calib_Temp_Tower));
    CHECK_FALSE(temperature->supports_mode(CalibMode::Calib_Flow_Rate));
}

TEST_CASE("The pressure advance calibration owns its three modes only", "[CalibrationRegistry]")
{
    const std::shared_ptr<const ProjectCalibration> calibration = find_calibration("orca.calibration.pressure_advance");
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
    CHECK(flow.is_linear);
    CHECK(flow.pass == 1);
    CHECK(flow.pattern == Slic3r::ipArchimedeanChords);
    CHECK_FALSE(temperature.is_linear);

    const Calib_Params raw;
    CHECK_FALSE(raw.is_linear);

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

TEST_CASE("The calibration session boundary dispatches the dialog and hosted page targets by id", "[CalibrationRegistry]")
{
    const std::optional<CalibrationSession> dialog_session = find_calibration_session("orca.calibration.temperature");
    REQUIRE(dialog_session.has_value());
    CHECK(dialog_session->target == CalibrationSessionTarget::Dialog);
    REQUIRE(dialog_session->entry != nullptr);
    CHECK(dialog_session->entry->id == "orca.calibration.temperature");

    const std::optional<CalibrationSession> page_session = find_calibration_session("orca.calibration.printer.pressure_advance");
    REQUIRE(page_session.has_value());
    CHECK(page_session->target == CalibrationSessionTarget::HostedPage);
    REQUIRE(page_session->entry != nullptr);
    CHECK(page_session->entry->id == "orca.calibration.printer.pressure_advance");

    const std::optional<CalibrationSession> flow_page_session = find_calibration_session("orca.calibration.printer.flow_rate");
    REQUIRE(flow_page_session.has_value());
    CHECK(flow_page_session->target == CalibrationSessionTarget::HostedPage);
    REQUIRE(flow_page_session->entry != nullptr);
    CHECK(flow_page_session->entry->id == "orca.calibration.printer.flow_rate");

    CHECK_FALSE(find_calibration_session("orca.calibration.unknown").has_value());

    int         dialogs_activated = 0;
    int         pages_activated   = 0;
    std::string expected_dialog_id;
    std::string expected_page_id;
    CalibrationSessionHost host;
    host.activate_dialog = [&](const CalibrationSession& session) {
        ++dialogs_activated;
        CHECK(session.target == CalibrationSessionTarget::Dialog);
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->id == expected_dialog_id);
        return true;
    };
    host.activate_page = [&](const CalibrationSession& session) {
        ++pages_activated;
        CHECK(session.target == CalibrationSessionTarget::HostedPage);
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->id == expected_page_id);
        return true;
    };

    expected_dialog_id = "orca.calibration.temperature";
    CHECK(activate_calibration_session(expected_dialog_id, host));
    expected_page_id = "orca.calibration.printer.pressure_advance";
    CHECK(activate_calibration_session(expected_page_id, host));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 1);

    expected_page_id = "orca.calibration.printer.flow_rate";
    CHECK(activate_calibration_session(expected_page_id, host));
    CHECK(pages_activated == 2);

    CalibrationSessionHost dialog_only;
    dialog_only.activate_dialog = host.activate_dialog;
    CHECK_FALSE(activate_calibration_session("orca.calibration.printer.flow_rate", dialog_only));
    CHECK_FALSE(activate_calibration_session("orca.calibration.unknown", host));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 2);
}

TEST_CASE("A desktop calibration requires a label and preserves literal metadata", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry missing_id = test_entry("orca.calibration.test.metadata");
    missing_id.id.clear();
    CHECK_FALSE(registry.add(missing_id));

    CalibrationEntry missing_provider = test_entry("orca.calibration.test.metadata");
    missing_provider.provider.clear();
    CHECK_FALSE(registry.add(missing_provider));

    CalibrationEntry missing_label = test_entry("orca.calibration.test.metadata");
    missing_label.menu_label.clear();
    CHECK_FALSE(registry.add(missing_label));
    CHECK(registry.entries().empty());

    std::string label      = "Custom & Co α";
    std::string tooltip    = "Tip & more";
    std::string menu_group = "plugin";
    CalibrationEntry entry = test_entry("orca.calibration.test.metadata");
    entry.menu_label       = label;
    entry.tooltip          = tooltip;
    entry.menu_group       = menu_group;
    entry.translate_metadata = false;
    entry.lifetime         = CalibrationSessionLifetime::Fresh;
    REQUIRE(registry.add(std::move(entry)));

    label.assign("changed");
    tooltip.assign("changed");
    menu_group.assign("changed");

    const CalibrationEntryHandle stored = registry.find("orca.calibration.test.metadata");
    REQUIRE(stored != nullptr);
    CHECK(stored->menu_label == "Custom & Co α");
    CHECK(stored->tooltip == "Tip & more");
    CHECK(stored->menu_group == "plugin");
    CHECK_FALSE(stored->translate_metadata);
    CHECK(stored->lifetime == CalibrationSessionLifetime::Fresh);
}

TEST_CASE("A runtime desktop calibration keeps its menu group in registration order after the built-ins",
          "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        first_id  = "orca.calibration.test.runtime.group.first";
    const std::string        second_id = "orca.calibration.test.runtime.group.second";
    const ScopedRegistryEntry first_cleanup(registry, first_id);
    const ScopedRegistryEntry second_cleanup(registry, second_id);

    const auto runtime_entry = [](const std::string& id, const std::string& provider, const std::string& label,
                                  const std::string& group) {
        CalibrationEntry entry = *Slic3r::GUI::calibration_registry().entries().front();
        entry.id               = id;
        entry.provider         = provider;
        entry.menu_label       = label;
        entry.tooltip          = "Plugin calibration";
        entry.menu_group       = group;
        entry.translate_metadata = false;
        entry.lifetime         = CalibrationSessionLifetime::Fresh;
        entry.calibration      = std::make_shared<TestCalibration>(id, provider);
        return entry;
    };

    REQUIRE(registry.add(runtime_entry(first_id, "plugin_a", "A & B", "plugin")));
    REQUIRE(registry.add(runtime_entry(second_id, "plugin_b", "C & D", "plugin")));

    const std::vector<CalibrationEntryHandle> entries = registry.entries();
    const std::ptrdiff_t first_pos = std::find_if(entries.begin(), entries.end(), [&first_id](const CalibrationEntryHandle& entry) {
        return entry->id == first_id;
    }) - entries.begin();
    const std::ptrdiff_t second_pos = std::find_if(entries.begin(), entries.end(), [&second_id](const CalibrationEntryHandle& entry) {
        return entry->id == second_id;
    }) - entries.begin();
    const std::ptrdiff_t last_builtin_pos =
        std::find_if(entries.begin(), entries.end(), [](const CalibrationEntryHandle& entry) {
            return entry->id == "orca.calibration.device.extrusion";
        }) - entries.begin();

    REQUIRE(last_builtin_pos < static_cast<std::ptrdiff_t>(entries.size()));
    REQUIRE(first_pos < static_cast<std::ptrdiff_t>(entries.size()));
    REQUIRE(second_pos < static_cast<std::ptrdiff_t>(entries.size()));
    CHECK(last_builtin_pos < first_pos);
    CHECK(first_pos < second_pos);

    const CalibrationEntryHandle first = registry.find(first_id);
    REQUIRE(first != nullptr);
    CHECK(first->provider == "plugin_a");
    CHECK(first->menu_label == "A & B");
    CHECK(first->tooltip == "Plugin calibration");
    CHECK(first->menu_group == "plugin");
    CHECK_FALSE(first->translate_metadata);
    CHECK(first->lifetime == CalibrationSessionLifetime::Fresh);

    CHECK(registry.remove(first_id));
    CHECK(registry.remove(second_id));
}

TEST_CASE("Re-registering a removed desktop calibration creates a distinct entry and keeps the old handle",
          "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.desktop.reregister";

    CalibrationEntry first_entry = test_entry(id);
    first_entry.menu_label       = "First & label";
    const std::shared_ptr<const ProjectCalibration> first_calibration = first_entry.calibration;
    REQUIRE(registry.add(std::move(first_entry)));
    const CalibrationEntryHandle first_handle = registry.find(id);
    REQUIRE(first_handle != nullptr);

    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK(first_handle->menu_label == "First & label");
    CHECK(first_handle->calibration == first_calibration);

    CalibrationEntry second_entry = test_entry(id);
    second_entry.menu_label       = "Second & label";
    const std::shared_ptr<const ProjectCalibration> second_calibration = second_entry.calibration;
    REQUIRE(registry.add(std::move(second_entry)));
    const CalibrationEntryHandle second_handle = registry.find(id);
    REQUIRE(second_handle != nullptr);
    CHECK(second_handle != first_handle);
    CHECK(second_handle->menu_label == "Second & label");
    CHECK(second_handle->calibration == second_calibration);
    CHECK(second_handle->calibration != first_calibration);
    CHECK(first_handle->menu_label == "First & label");
}
