#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "catch2/matchers/catch_matchers.hpp"
#include "slic3r/GUI/CalibrationBuiltins.hpp"
#include "slic3r/GUI/CalibrationBuiltinsHelpers.hpp"
#include "slic3r/GUI/CalibrationRegistry.hpp"
#include "slic3r/GUI/HostedCalibrationPage.hpp"
#include "slic3r/GUI/StagedBuild.hpp"

#include "libslic3r/PrintConfig.hpp"

#include <wx/panel.h>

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
using Slic3r::calib_default_params;
using Slic3r::check_calib_params;
using Slic3r::GUI::Calibration;
using Slic3r::GUI::CalibrationEntry;
using Slic3r::GUI::CalibrationEntryHandle;
using Slic3r::GUI::CalibrationRegistry;
using Slic3r::GUI::CalibrationSession;
using Slic3r::GUI::CalibrationSessionHost;
using Slic3r::GUI::CalibrationSessionLifetime;
using Slic3r::GUI::CalibrationSubscription;
using Slic3r::GUI::DeviceCalibration;
using Slic3r::GUI::kBuiltinCalibrationIdCornering;
using Slic3r::GUI::kBuiltinCalibrationIdDeviceExtrusion;
using Slic3r::GUI::kBuiltinCalibrationIdDeviceHardware;
using Slic3r::GUI::kBuiltinCalibrationIdFlowRatio;
using Slic3r::GUI::kBuiltinCalibrationIdInputShapingDamping;
using Slic3r::GUI::kBuiltinCalibrationIdInputShapingFrequency;
using Slic3r::GUI::kBuiltinCalibrationIdMaxVolumetric;
using Slic3r::GUI::kBuiltinCalibrationIdPressureAdvance;
using Slic3r::GUI::kBuiltinCalibrationIdPrinterFlowRate;
using Slic3r::GUI::kBuiltinCalibrationIdPrinterPressureAdvance;
using Slic3r::GUI::kBuiltinCalibrationIdRetraction;
using Slic3r::GUI::kBuiltinCalibrationIdTemperature;
using Slic3r::GUI::kBuiltinCalibrationIdVfa;
using Slic3r::GUI::HostedCalibrationPage;
using Slic3r::GUI::PrinterCalibration;
using Slic3r::GUI::ProjectCalibration;
using Slic3r::GUI::activate_calibration_session;
using Slic3r::GUI::find_calibration;
using Slic3r::GUI::find_calibration_session;
using Slic3r::GUI::run_calibration_wizard;

namespace {

static_assert(std::is_base_of_v<Calibration, ProjectCalibration>);
static_assert(std::is_base_of_v<Calibration, PrinterCalibration>);
static_assert(std::is_base_of_v<Calibration, DeviceCalibration>);
static_assert(std::has_virtual_destructor_v<Calibration>);
static_assert(std::is_base_of_v<wxPanel, HostedCalibrationPage>);
static_assert(std::is_base_of_v<Slic3r::GUI::StagedBuild, HostedCalibrationPage>);
static_assert(!std::is_abstract_v<HostedCalibrationPage>);
static_assert(std::is_same_v<decltype(&PrinterCalibration::create_page),
                             HostedCalibrationPage* (PrinterCalibration::*)(wxWindow*) const>);

// A minimal project calibration for registry tests. The descriptor fixtures need an object whose
// identity matches the descriptor; the registry contract is what these tests exercise.
class TestCalibration final : public ProjectCalibration
{
public:
    TestCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    Slic3r::GUI::Ops::Outcome<Slic3r::GUI::Ops::Done> prepare(Slic3r::GUI::Plater&, const Calib_Params&,
                                                              Slic3r::GUI::Ops::Prompts) const override
    { return Slic3r::GUI::Ops::Done{}; }
    bool open_ui(wxWindow*, Slic3r::GUI::Plater*, const CalibrationEntryHandle& entry,
                 wxWeakRef<wxDialog>*) const override
    {
        if (m_on_open)
            m_on_open(entry);
        return bool(m_on_open);
    }

    void set_on_open(std::function<void(const CalibrationEntryHandle&)> callback) { m_on_open = std::move(callback); }

private:
    std::string                                        m_id;
    std::string                                        m_provider;
    std::function<void(const CalibrationEntryHandle&)> m_on_open;
};

// A minimal printer-connected calibration facet for hosted registry tests. The hosted page itself is out
// of scope here, so the factory returns null.
class TestPrinterCalibration final : public PrinterCalibration
{
public:
    TestPrinterCalibration(std::string id, std::string provider) : m_id(std::move(id)), m_provider(std::move(provider)) {}

    std::string_view id() const override { return m_id; }
    std::string_view provider() const override { return m_provider; }
    Slic3r::GUI::HostedCalibrationPage* create_page(wxWindow*) const override { return nullptr; }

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
    const std::string provider(entry.provider());
    entry.workflow         = std::make_shared<TestCalibration>(std::move(id), provider);
    return entry;
}

// A hosted printer-page registration, which carries a printer calibration facet and no project
// Calibration object.
CalibrationEntry test_hosted_entry(std::string id, std::string provider = Slic3r::GUI::kBuiltinCalibrationProvider,
                                   std::string panel_label = "Hosted calibration")
{
    CalibrationEntry entry;
    entry.panel_label = std::move(panel_label);
    entry.workflow    = std::make_shared<TestPrinterCalibration>(std::move(id), std::move(provider));
    return entry;
}

// A device-dialog registration with no desktop or hosted labels.
CalibrationEntry test_device_entry(std::string id, std::string provider = Slic3r::GUI::kBuiltinCalibrationProvider)
{
    CalibrationEntry entry;
    entry.workflow = std::make_shared<TestDeviceCalibration>(std::move(id), std::move(provider));
    return entry;
}

std::vector<std::string> entry_ids(const CalibrationRegistry& registry)
{
    const std::vector<CalibrationEntryHandle> entries = registry.entries();
    std::vector<std::string>                  ids;
    ids.reserve(entries.size());
    for (const CalibrationEntryHandle& entry : entries)
        ids.push_back(std::string(entry->id()));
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
    CHECK(registry.entries().front()->id() == std::string_view("orca.calibration.test"));
}

TEST_CASE("The calibration registry accepts a new calibration with a unique id", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_entry("orca.calibration.custom")));
    REQUIRE(registry.add(test_entry("orca.calibration.other")));

    REQUIRE(registry.entries().size() == 2);
    const CalibrationEntryHandle custom = registry.find("orca.calibration.custom");
    REQUIRE(custom != nullptr);
    CHECK(custom->id() == std::string_view("orca.calibration.custom"));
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
    CHECK(registry.entries().front()->id() == std::string_view("orca.calibration.second"));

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
    CHECK(first->id() == std::string_view("orca.calibration.first"));

    REQUIRE(registry.add(test_entry("orca.calibration.last")));
    const CalibrationEntryHandle last = registry.find("orca.calibration.last");
    REQUIRE(last != nullptr);
    CHECK(registry.remove("orca.calibration.filler.8"));
    CHECK(registry.find("orca.calibration.first") == first);
    CHECK(registry.find("orca.calibration.last") == last);
    CHECK(first->id() == std::string_view("orca.calibration.first"));
    CHECK(last->id() == std::string_view("orca.calibration.last"));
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
    CHECK(session->entry->id() == std::string_view(id));
    REQUIRE(session->entry->project_calibration() != nullptr);
    CHECK(session->entry->project_calibration()->id() == std::string_view(id));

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

    CalibrationEntry entry = test_entry(id);
    entry.workflow         = calibration;
    REQUIRE(registry.add(std::move(entry)));

    // This is the owner a dispatch holds while it calls into the calibration.
    const std::shared_ptr<const ProjectCalibration> held = calibration;
    calibration.reset();

    CHECK(held->id() == std::string_view(id));
    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK(held->id() == std::string_view(id));
}

TEST_CASE("A non-CalibMode project calibration implements only prepare and open_ui", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    auto calibration = std::make_shared<TestCalibration>("example.custom", "custom-provider");
    int  opens       = 0;
    calibration->set_on_open([&opens](const CalibrationEntryHandle&) { ++opens; });

    CalibrationEntry entry = test_entry("example.custom");
    entry.workflow         = calibration;
    REQUIRE(registry.add(std::move(entry)));

    const CalibrationEntryHandle handle = registry.find("example.custom");
    REQUIRE(handle != nullptr);
    REQUIRE(handle->project_calibration() == calibration);
    CHECK(registry.find("example.custom") == handle);
    CHECK(run_calibration_wizard(handle, nullptr, nullptr));
    CHECK(opens == 1);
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
    CHECK(snapshot[0]->id() == std::string_view("orca.calibration.first"));
    CHECK(snapshot[1]->id() == std::string_view("orca.calibration.second"));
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
    auto original = std::make_shared<TestCalibration>(std::string(entry.id()), std::string(entry.provider()));
    original->set_on_open([&](const CalibrationEntryHandle&) { ++original_calls; });
    entry.workflow = original;
    REQUIRE(registry.add(std::move(entry)));
    const CalibrationEntryHandle resolved = registry.find("orca.calibration.watched");
    REQUIRE(resolved != nullptr);
    REQUIRE(registry.remove("orca.calibration.watched"));
    REQUIRE(registry.add(test_entry("orca.calibration.watched")));

    CHECK(run_calibration_wizard(resolved, nullptr, nullptr));
    CHECK(original_calls == 1);
}

TEST_CASE("Overlapping calibration providers keep their own entries and dispatch", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    const auto first  = std::make_shared<TestCalibration>("orca.calibration.test.overlap.first", "first-provider");
    const auto second = std::make_shared<TestCalibration>("orca.calibration.test.overlap.second", "second-provider");

    CalibrationEntry first_entry  = test_entry(std::string(first->id()));
    first_entry.workflow          = first;
    CalibrationEntry second_entry = test_entry(std::string(second->id()));
    second_entry.workflow         = second;
    REQUIRE(registry.add(std::move(first_entry)));
    REQUIRE(registry.add(std::move(second_entry)));

    const CalibrationEntryHandle first_handle  = registry.find(first->id());
    const CalibrationEntryHandle second_handle = registry.find(second->id());
    REQUIRE(first_handle != nullptr);
    REQUIRE(second_handle != nullptr);
    CHECK(first_handle != second_handle);
    REQUIRE(first_handle->project_calibration() == first);
    REQUIRE(second_handle->project_calibration() == second);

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
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.open.replaced";

    const auto selected = std::make_shared<TestCalibration>(id, "orca");
    CalibrationEntry selected_entry = test_entry(id);
    selected_entry.workflow         = selected;
    REQUIRE(registry.add(std::move(selected_entry)));
    CalibrationEntryHandle selected_handle = registry.find(id);
    REQUIRE(selected_handle != nullptr);
    std::weak_ptr<const CalibrationEntry> weak_observed = selected_handle;

    const auto replacement = std::make_shared<TestCalibration>(id, "orca");
    int replacement_opens = 0;
    replacement->set_on_open([&replacement_opens](const CalibrationEntryHandle&) { ++replacement_opens; });

    int selected_opens = 0;
    selected->set_on_open([&](const CalibrationEntryHandle& opened) {
        ++selected_opens;
        CalibrationEntry replacement_entry = test_entry(id);
        replacement_entry.workflow         = replacement;
        const CalibrationEntryHandle installed = registry.replace(id, std::move(replacement_entry));
        REQUIRE(installed != nullptr);
        CHECK(installed != selected_handle);
        CHECK(installed != opened);
        selected_handle.reset();
        CHECK(selected_handle == nullptr);
        CHECK_FALSE(weak_observed.expired());
        REQUIRE(opened != nullptr);
        CHECK(opened->id() == std::string_view(id));
        REQUIRE(opened->project_calibration() != nullptr);
        CHECK(opened->project_calibration() == selected);
    });

    CHECK(run_calibration_wizard(selected_handle, nullptr, nullptr));
    CHECK(selected_opens == 1);
    CHECK(replacement_opens == 0);
    CHECK(selected_handle == nullptr);
    // The replaced base entry stays registered as a stack layer while the replacement is visible.
    CHECK_FALSE(weak_observed.expired());
    const CalibrationEntryHandle current = registry.find(id);
    REQUIRE(current != nullptr);
    CHECK(current->project_calibration() == replacement);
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
    CHECK(registry.find(kBuiltinCalibrationIdTemperature) != nullptr);
}

TEST_CASE("The calibration registry refuses a duplicate built-in id without changing the original", "[CalibrationRegistry]")
{
    CalibrationRegistry&    registry    = Slic3r::GUI::calibration_registry();
    const CalibrationEntryHandle temperature = registry.find(kBuiltinCalibrationIdTemperature);
    REQUIRE(temperature != nullptr);

    CalibrationEntry duplicate = *temperature;
    CHECK_FALSE(registry.add(std::move(duplicate)));
    CHECK(registry.find(kBuiltinCalibrationIdTemperature) == temperature);
}

TEST_CASE("Pressure advance calibration accepts fine ranges through the shared parameter rules", "[CalibrationRegistry]")
{
    const DynamicPrintConfig printer = DynamicPrintConfig::full_print_config();
    for (CalibMode mode : {CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern}) {
        Calib_Params params;
        params.mode  = mode;
        params.start = 0.0;
        params.end   = 1.0;
        params.step  = 0.001;
        CHECK(check_calib_params(params, printer) == CalibParamsError::None);
    }
    CHECK(find_calibration(kBuiltinCalibrationIdPressureAdvance) != nullptr);
}

TEST_CASE("A calibration entry reads its identity from its workflow", "[CalibrationRegistry]")
{
    CalibrationEntry entry = test_entry("orca.calibration.test");
    CHECK(entry.id() == std::string_view("orca.calibration.test"));
    CHECK(entry.provider() == std::string_view(Slic3r::GUI::kBuiltinCalibrationProvider));

    entry.workflow = std::make_shared<TestCalibration>("orca.calibration.other", "other-provider");
    CHECK(entry.id() == std::string_view("orca.calibration.other"));
    CHECK(entry.provider() == std::string_view("other-provider"));
}

TEST_CASE("A desktop calibration entry needs its object", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    CalibrationEntry entry = test_entry("orca.calibration.test");
    entry.workflow         = std::shared_ptr<const ProjectCalibration>{};
    CHECK_FALSE(registry.add(entry));
    CHECK(registry.entries().empty());

    REQUIRE(registry.add(test_entry("orca.calibration.test")));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->project_calibration() != nullptr);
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
    REQUIRE(hosted[0]->printer_calibration() != nullptr);
    REQUIRE(hosted[1]->printer_calibration() != nullptr);
    CHECK(hosted[0]->printer_calibration()->id() == hosted[0]->id());
    CHECK(hosted[1]->printer_calibration()->id() == hosted[1]->id());
}

TEST_CASE("A removed hosted calibration stays alive through a retained handle", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.pressure")));
    REQUIRE(registry.add(test_hosted_entry("orca.calibration.test.hosted.flow")));

    const CalibrationEntryHandle retained = registry.find("orca.calibration.test.hosted.pressure");
    REQUIRE(retained != nullptr);
    const std::shared_ptr<const PrinterCalibration> facet = retained->printer_calibration();
    REQUIRE(facet != nullptr);

    REQUIRE(registry.remove("orca.calibration.test.hosted.pressure"));

    CHECK(registry.find("orca.calibration.test.hosted.pressure") == nullptr);
    const std::vector<CalibrationEntryHandle> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 1);
    CHECK(hosted[0]->id() == std::string_view("orca.calibration.test.hosted.flow"));

    // The retained handle still owns the removed entry and its printer calibration facet.
    REQUIRE(retained != nullptr);
    CHECK(retained->id() == std::string_view("orca.calibration.test.hosted.pressure"));
    CHECK(retained->printer_calibration() == facet);
    REQUIRE(retained->printer_calibration() != nullptr);
    CHECK(retained->printer_calibration()->id() == retained->id());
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
    CHECK(old_handle->id() == std::string_view(target));
    CHECK(old_handle->panel_label == "First page");

    REQUIRE(registry.add(test_hosted_entry(target, Slic3r::GUI::kBuiltinCalibrationProvider, "New page")));
    CHECK(changes == 4);
    const CalibrationEntryHandle new_handle = registry.find(target);
    REQUIRE(new_handle != nullptr);
    CHECK(new_handle != old_handle);
    CHECK(new_handle->panel_label == "New page");
    CHECK(old_handle->panel_label == "First page");
    CHECK(new_handle->printer_calibration() != old_handle->printer_calibration());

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

TEST_CASE("A hosted calibration requires a printer calibration with an identity", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry missing_facet = test_hosted_entry("orca.calibration.test.hosted.flow");
    missing_facet.workflow         = std::shared_ptr<const PrinterCalibration>{};
    CHECK_FALSE(registry.add(missing_facet));

    CalibrationEntry empty_id = test_hosted_entry("");
    CHECK_FALSE(registry.add(empty_id));

    CalibrationEntry empty_provider = test_hosted_entry("orca.calibration.test.hosted.flow", "");
    CHECK_FALSE(registry.add(empty_provider));

    CHECK(registry.entries().empty());

    CalibrationEntry matched = test_hosted_entry("orca.calibration.test.hosted.flow");
    REQUIRE(registry.add(matched));
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front()->printer_calibration() != nullptr);
}

TEST_CASE("A hosted calibration is not a project calibration", "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        id       = "orca.calibration.test.hosted.flow";
    const ScopedRegistryEntry cleanup(registry, id);
    REQUIRE(registry.add(test_hosted_entry(id)));

    const CalibrationEntryHandle entry = registry.find(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->project_calibration() == nullptr);
    CHECK(entry->printer_calibration() != nullptr);
    CHECK(find_calibration(id) == nullptr);
}

TEST_CASE("The built-in calibration registry identifies the nine menu wizards by stable ids", "[CalibrationRegistry]")
{
    struct Expected
    {
        CalibrationSessionLifetime lifetime;
        const char* id;
    };
    const Expected expected[] = {
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdTemperature},
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdMaxVolumetric},
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdPressureAdvance},
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdFlowRatio},
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdRetraction},
        {CalibrationSessionLifetime::Fresh, kBuiltinCalibrationIdCornering},
        {CalibrationSessionLifetime::Fresh, kBuiltinCalibrationIdInputShapingFrequency},
        {CalibrationSessionLifetime::Fresh, kBuiltinCalibrationIdInputShapingDamping},
        {CalibrationSessionLifetime::Cached, kBuiltinCalibrationIdVfa},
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
        CHECK(entry.id() == std::string_view(item.id));
        CHECK(entry.provider() == std::string_view("orca"));
        CHECK(entry.id().rfind("orca.calibration.", 0) == 0);
        CHECK(entry.printer_calibration() == nullptr);
        CHECK(entry.device_calibration() == nullptr);
        CHECK(entry.lifetime == item.lifetime);
        CHECK(entry.menu_group.empty());
        CHECK(entry.translate_metadata);
        CHECK(registry.find(item.id) == handle);

        const std::optional<CalibrationSession> session = find_calibration_session(item.id);
        REQUIRE(session.has_value());
        REQUIRE(session->entry != nullptr);
        CHECK(session->entry->project_calibration() != nullptr);
        CHECK(session->entry->id() == std::string_view(item.id));
    }

    // The hosted printer pages follow the desktop wizards, then the device dialogs.
    for (int i = 0; i < 2; ++i) {
        REQUIRE(entry_it != entries.end());
        CHECK((*entry_it)->printer_calibration() != nullptr);
        CHECK((*entry_it)->project_calibration() == nullptr);
        ++entry_it;
    }
    REQUIRE(entry_it != entries.end());
    CHECK((*entry_it)->id() == std::string_view(kBuiltinCalibrationIdDeviceHardware));
    CHECK((*entry_it)->device_calibration() != nullptr);
    CHECK((*entry_it)->project_calibration() == nullptr);
    ++entry_it;
    REQUIRE(entry_it != entries.end());
    CHECK((*entry_it)->id() == std::string_view(kBuiltinCalibrationIdDeviceExtrusion));
    CHECK((*entry_it)->device_calibration() != nullptr);
    CHECK((*entry_it)->project_calibration() == nullptr);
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

    REQUIRE(devices[0]->id() == std::string_view(kBuiltinCalibrationIdDeviceHardware));
    CHECK(devices[0]->provider() == std::string_view("orca"));
    REQUIRE(devices[0]->device_calibration() != nullptr);
    CHECK(devices[0]->device_calibration()->id() == devices[0]->id());
    CHECK(devices[0]->device_calibration()->provider() == devices[0]->provider());
    CHECK(devices[0]->project_calibration() == nullptr);
    CHECK(devices[0]->printer_calibration() == nullptr);
    CHECK(devices[0]->menu_label.empty());
    CHECK(devices[0]->panel_label.empty());
    CHECK(devices[0]->lifetime == CalibrationSessionLifetime::Cached);
    CHECK(registry.find(kBuiltinCalibrationIdDeviceHardware) == devices[0]);

    REQUIRE(devices[1]->id() == std::string_view(kBuiltinCalibrationIdDeviceExtrusion));
    CHECK(devices[1]->provider() == std::string_view("orca"));
    REQUIRE(devices[1]->device_calibration() != nullptr);
    CHECK(devices[1]->device_calibration()->id() == devices[1]->id());
    CHECK(devices[1]->device_calibration()->provider() == devices[1]->provider());
    CHECK(devices[1]->project_calibration() == nullptr);
    CHECK(devices[1]->printer_calibration() == nullptr);
    CHECK(devices[1]->menu_label.empty());
    CHECK(devices[1]->panel_label.empty());
    CHECK(devices[1]->lifetime == CalibrationSessionLifetime::Cached);
    CHECK(registry.find(kBuiltinCalibrationIdDeviceExtrusion) == devices[1]);
}

TEST_CASE("The built-in calibration registry exposes the hosted printer wizard pages in panel order", "[CalibrationRegistry]")
{
    const CalibrationRegistry&                registry = Slic3r::GUI::calibration_registry();
    const std::vector<CalibrationEntryHandle> hosted   = registry.hosted_pages();
    REQUIRE(hosted.size() == 2);

    REQUIRE(hosted[0]->id() == std::string_view(kBuiltinCalibrationIdPrinterPressureAdvance));
    CHECK(hosted[0]->provider() == std::string_view("orca"));
    REQUIRE(hosted[0]->printer_calibration() != nullptr);
    CHECK(hosted[0]->printer_calibration()->id() == hosted[0]->id());
    CHECK(hosted[0]->printer_calibration()->provider() == hosted[0]->provider());
    CHECK(hosted[0]->menu_label.empty());
    CHECK(hosted[0]->panel_label == "Flow Dynamics");
    CHECK(hosted[0]->translate_metadata);

    CHECK(hosted[1]->id() == std::string_view(kBuiltinCalibrationIdPrinterFlowRate));
    CHECK(hosted[1]->provider() == std::string_view("orca"));
    REQUIRE(hosted[1]->printer_calibration() != nullptr);
    CHECK(hosted[1]->printer_calibration()->id() == hosted[1]->id());
    CHECK(hosted[1]->printer_calibration()->provider() == hosted[1]->provider());
    CHECK(hosted[1]->menu_label.empty());
    CHECK(hosted[1]->panel_label == "Flow ratio");
    CHECK(hosted[1]->translate_metadata);

    CHECK(registry.find(kBuiltinCalibrationIdPrinterPressureAdvance) == hosted[0]);
    CHECK(registry.find(kBuiltinCalibrationIdPrinterFlowRate) == hosted[1]);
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
    CHECK(hosted[0]->id() == std::string_view(kBuiltinCalibrationIdPrinterPressureAdvance));
    CHECK(hosted[1]->id() == std::string_view(kBuiltinCalibrationIdPrinterFlowRate));
    REQUIRE(hosted[2]->id() == std::string_view(id));
    CHECK(hosted[2] == registry.find(id));
    CHECK(hosted[2]->panel_label == "Third hosted calibration");
    CHECK_FALSE(hosted[2]->translate_metadata);
    REQUIRE(hosted[2]->printer_calibration() != nullptr);
    CHECK(hosted[2]->printer_calibration()->id() == std::string_view(id));
}

TEST_CASE("A device calibration requires a workflow object and no desktop metadata", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;

    CalibrationEntry no_facet = test_device_entry("orca.calibration.test.device.empty");
    no_facet.workflow         = std::shared_ptr<const DeviceCalibration>{};
    CHECK_FALSE(registry.add(no_facet));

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

    CalibrationEntry empty_id = test_device_entry("");
    CHECK_FALSE(registry.add(empty_id));
    CalibrationEntry empty_provider = test_device_entry("orca.calibration.test.device.flow", "");
    CHECK_FALSE(registry.add(empty_provider));
    CHECK(registry.entries().empty());

    CalibrationEntry matched = test_device_entry("orca.calibration.test.device.flow");
    REQUIRE(registry.add(std::move(matched)));
    REQUIRE(registry.entries().size() == 1);
    const CalibrationEntryHandle handle = registry.entries().front();
    REQUIRE(handle->device_calibration() != nullptr);
    CHECK(handle->project_calibration() == nullptr);
    CHECK(handle->printer_calibration() == nullptr);
    CHECK(handle->device_calibration()->id() == handle->id());
    CHECK(handle->device_calibration()->provider() == handle->provider());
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
    CHECK(devices[0]->id() == std::string_view("orca.calibration.test.order.device.first"));
    CHECK(devices[1]->id() == std::string_view("orca.calibration.test.order.device.second"));
    CHECK(devices[0] == registry.find("orca.calibration.test.order.device.first"));
    CHECK(devices[1] == registry.find("orca.calibration.test.order.device.second"));
}

TEST_CASE("A removed device calibration stays alive through a retained handle and re-registration makes a distinct entry",
          "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.device.reregister";

    CalibrationEntry first_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> first_facet = first_entry.device_calibration();
    REQUIRE(registry.add(std::move(first_entry)));
    const CalibrationEntryHandle first_handle = registry.find(id);
    REQUIRE(first_handle != nullptr);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs()[0] == first_handle);

    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK(registry.device_dialogs().empty());
    REQUIRE(first_handle->device_calibration() != nullptr);
    CHECK(first_handle->device_calibration() == first_facet);
    CHECK(first_handle->id() == std::string_view(id));

    CalibrationEntry second_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> second_facet = second_entry.device_calibration();
    REQUIRE(registry.add(std::move(second_entry)));
    const CalibrationEntryHandle second_handle = registry.find(id);
    REQUIRE(second_handle != nullptr);
    CHECK(second_handle != first_handle);
    REQUIRE(second_handle->device_calibration() != nullptr);
    CHECK(second_handle->device_calibration() == second_facet);
    CHECK(second_handle->device_calibration() != first_facet);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs()[0] == second_handle);
}

TEST_CASE("Replacing a device calibration by id stacks replacements and restores the previous layer when removed",
          "[CalibrationRegistry]")
{
    CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    const std::string    id       = "orca.calibration.test.device.replace";
    const ScopedRegistryEntry cleanup(registry, id);
    REQUIRE(registry.add(test_device_entry(id)));
    const CalibrationEntryHandle original = registry.find(id);
    REQUIRE(original != nullptr);
    const std::shared_ptr<const DeviceCalibration> original_facet = original->device_calibration();
    REQUIRE(original_facet != nullptr);

    int                          changes = 0;
    CalibrationEntryHandle       seen;
    const CalibrationSubscription subscription = registry.subscribe([&] {
        ++changes;
        seen = registry.find(id);
    });

    const std::vector<CalibrationEntryHandle> devices_before = registry.device_dialogs();
    const size_t                              device_count   = devices_before.size();
    CHECK(std::find(devices_before.begin(), devices_before.end(), original) != devices_before.end());

    CalibrationEntry a_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> a_facet = a_entry.device_calibration();
    const CalibrationEntryHandle a = registry.replace(id, std::move(a_entry));
    REQUIRE(a != nullptr);
    CHECK(a != original);
    CHECK(changes == 1);
    CHECK(seen == a);
    const CalibrationEntryHandle current_a = registry.find(id);
    REQUIRE(current_a != nullptr);
    CHECK(current_a == a);
    CHECK(current_a->id() == std::string_view(id));
    CHECK(current_a->device_calibration() == a_facet);
    CHECK(original->id() == std::string_view(id));
    CHECK(original->device_calibration() == original_facet);
    const std::vector<CalibrationEntryHandle> devices_a = registry.device_dialogs();
    REQUIRE(devices_a.size() == device_count);
    CHECK(std::find(devices_a.begin(), devices_a.end(), a) != devices_a.end());
    CHECK(std::find(devices_a.begin(), devices_a.end(), original) == devices_a.end());

    CalibrationEntry b_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> b_facet = b_entry.device_calibration();
    const CalibrationEntryHandle b = registry.replace(id, std::move(b_entry));
    REQUIRE(b != nullptr);
    CHECK(b != a);
    CHECK(b != original);
    CHECK(changes == 2);
    CHECK(seen == b);
    const CalibrationEntryHandle current_b = registry.find(id);
    REQUIRE(current_b != nullptr);
    CHECK(current_b == b);
    CHECK(current_b->device_calibration() == b_facet);
    CHECK(a->device_calibration() == a_facet);
    CHECK(original->device_calibration() == original_facet);
    const std::vector<CalibrationEntryHandle> devices_b = registry.device_dialogs();
    REQUIRE(devices_b.size() == device_count);
    CHECK(std::find(devices_b.begin(), devices_b.end(), b) != devices_b.end());
    CHECK(std::find(devices_b.begin(), devices_b.end(), a) == devices_b.end());
    CHECK(std::find(devices_b.begin(), devices_b.end(), original) == devices_b.end());

    int                   activations = 0;
    CalibrationEntryHandle activated;
    CalibrationSessionHost host;
    host.activate_device = [&](const CalibrationSession& session) {
        ++activations;
        activated = session.entry;
        return true;
    };
    CHECK(activate_calibration_session(id, host));
    CHECK(activations == 1);
    REQUIRE(activated == b);
    REQUIRE(activated->device_calibration() == b_facet);

    // Removing the hidden layer A leaves B visible and A's handle valid.
    CHECK(registry.remove(a));
    CHECK(changes == 3);
    CHECK(registry.find(id) == b);
    CHECK(b->device_calibration() == b_facet);
    CHECK(a->id() == std::string_view(id));
    CHECK(a->device_calibration() == a_facet);
    const std::vector<CalibrationEntryHandle> devices_a_removed = registry.device_dialogs();
    REQUIRE(devices_a_removed.size() == device_count);
    CHECK(std::find(devices_a_removed.begin(), devices_a_removed.end(), b) != devices_a_removed.end());
    CHECK(std::find(devices_a_removed.begin(), devices_a_removed.end(), a) == devices_a_removed.end());
    CHECK_FALSE(registry.remove(a));
    CHECK(changes == 3);

    // Removing B reveals the original entry again.
    CHECK(registry.remove(b));
    CHECK(changes == 4);
    const CalibrationEntryHandle restored = registry.find(id);
    REQUIRE(restored != nullptr);
    CHECK(restored == original);
    CHECK(restored->id() == std::string_view(id));
    CHECK(restored->device_calibration() == original_facet);
    CHECK(b->id() == std::string_view(id));
    CHECK(b->device_calibration() == b_facet);
    const std::vector<CalibrationEntryHandle> devices_restored = registry.device_dialogs();
    REQUIRE(devices_restored.size() == device_count);
    CHECK(std::find(devices_restored.begin(), devices_restored.end(), original) != devices_restored.end());
    CHECK(std::find(devices_restored.begin(), devices_restored.end(), b) == devices_restored.end());
    CHECK(std::find(devices_restored.begin(), devices_restored.end(), a) == devices_restored.end());
}

TEST_CASE("Removing stacked device replacements in reverse order reveals the previous layer each time",
          "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.device.replace.reverse";
    REQUIRE(registry.add(test_device_entry(id)));
    const CalibrationEntryHandle original = registry.find(id);
    REQUIRE(original != nullptr);

    CalibrationEntry a_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> a_facet = a_entry.device_calibration();
    const CalibrationEntryHandle a = registry.replace(id, std::move(a_entry));
    REQUIRE(a != nullptr);
    CHECK(a != original);

    CalibrationEntry b_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> b_facet = b_entry.device_calibration();
    const CalibrationEntryHandle b = registry.replace(id, std::move(b_entry));
    REQUIRE(b != nullptr);
    CHECK(b != a);
    CHECK(registry.find(id) == b);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs().front() == b);

    CHECK(registry.remove(b));
    CHECK(registry.find(id) == a);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs().front() == a);
    CHECK(a->device_calibration() == a_facet);
    CHECK(b->device_calibration() == b_facet);
    CHECK_FALSE(registry.remove(b));

    CHECK(registry.remove(a));
    CHECK(registry.find(id) == original);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs().front() == original);
    CHECK(original->device_calibration() != nullptr);
    CHECK(a->device_calibration() == a_facet);
}

TEST_CASE("Removing a calibration by id clears its whole replacement stack with one notification", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.stack.remove.id";
    REQUIRE(registry.add(test_device_entry(id)));
    const CalibrationEntryHandle base = registry.find(id);
    REQUIRE(base != nullptr);
    const CalibrationEntryHandle a = registry.replace(id, test_device_entry(id));
    REQUIRE(a != nullptr);
    const CalibrationEntryHandle b = registry.replace(id, test_device_entry(id));
    REQUIRE(b != nullptr);
    CHECK(registry.find(id) == b);

    int                          changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    CHECK(registry.remove(id));
    CHECK(changes == 1);
    CHECK(registry.find(id) == nullptr);
    CHECK(registry.entries().empty());
    CHECK_FALSE(registry.remove(id));
    CHECK_FALSE(registry.remove(base));
    CHECK_FALSE(registry.remove(a));
    CHECK_FALSE(registry.remove(b));
    CHECK(changes == 1);

    CHECK(base->id() == std::string_view(id));
    CHECK(a->id() == std::string_view(id));
    CHECK(b->id() == std::string_view(id));
    REQUIRE(base->device_calibration() != nullptr);
    REQUIRE(a->device_calibration() != nullptr);
    REQUIRE(b->device_calibration() != nullptr);

    REQUIRE(registry.add(test_device_entry(id)));
    CHECK(changes == 2);
    const CalibrationEntryHandle readded = registry.find(id);
    REQUIRE(readded != nullptr);
    CHECK(readded != base);
    CHECK(readded != a);
    CHECK(readded != b);
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front() == readded);
}

TEST_CASE("Removing the final calibration layer by handle erases its registration group", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.stack.remove.last";
    REQUIRE(registry.add(test_entry(id)));
    const CalibrationEntryHandle base = registry.find(id);
    REQUIRE(base != nullptr);
    const CalibrationEntryHandle replacement = registry.replace(id, test_entry(id));
    REQUIRE(replacement != nullptr);
    CHECK(replacement != base);

    CHECK(registry.remove(replacement));
    CHECK(registry.find(id) == base);
    REQUIRE(registry.entries().size() == 1);
    CHECK(registry.entries().front() == base);

    CHECK(registry.remove(base));
    CHECK(registry.find(id) == nullptr);
    CHECK(registry.entries().empty());
    CHECK_FALSE(registry.remove(base));
    CHECK(base->id() == std::string_view(id));
    CHECK(replacement->id() == std::string_view(id));

    REQUIRE(registry.add(test_entry(id)));
    const CalibrationEntryHandle readded = registry.find(id);
    REQUIRE(readded != nullptr);
    CHECK(readded != base);
    CHECK(readded != replacement);
}

TEST_CASE("Removing a null calibration handle is refused without notification", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    int                 changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    CHECK_FALSE(registry.remove(nullptr));
    CHECK_FALSE(registry.remove({}));
    CHECK_FALSE(registry.remove(CalibrationEntryHandle{}));
    CHECK(changes == 0);
}

TEST_CASE("An invalid calibration replacement is rejected without changing the registry", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "orca.calibration.test.device.invalid";
    REQUIRE(registry.add(test_device_entry(id)));
    const CalibrationEntryHandle original = registry.find(id);
    REQUIRE(original != nullptr);

    int changes = 0;
    const CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    CHECK_FALSE(registry.add(test_device_entry(id)));
    CHECK(registry.replace("orca.calibration.test.device.unknown",
                           test_device_entry("orca.calibration.test.device.unknown")) == nullptr);
    CHECK(registry.find("orca.calibration.test.device.unknown") == nullptr);

    CalibrationEntry bad_metadata = test_device_entry(id);
    bad_metadata.menu_label = "Calibration";
    CHECK(registry.replace(id, bad_metadata) == nullptr);

    CalibrationEntry missing_facet = test_device_entry(id);
    missing_facet.workflow = std::shared_ptr<const DeviceCalibration>{};
    CHECK(registry.replace(id, missing_facet) == nullptr);

    CalibrationEntry wrong_id = test_device_entry("orca.calibration.test.device.other");
    CHECK(registry.replace(id, std::move(wrong_id)) == nullptr);
    CHECK(registry.find("orca.calibration.test.device.other") == nullptr);

    CHECK(changes == 0);
    CHECK(registry.find(id) == original);
    REQUIRE(registry.device_dialogs().size() == 1);
    CHECK(registry.device_dialogs().front() == original);
}

TEST_CASE("Replacing a project calibration by id updates id lookup and dispatch", "[CalibrationRegistry]")
{
    CalibrationRegistry registry;
    const std::string   id = "example.calibration.replace";
    REQUIRE(registry.add(test_entry(id)));
    const CalibrationEntryHandle original = registry.find(id);
    REQUIRE(original != nullptr);

    auto replacement_calibration = std::make_shared<TestCalibration>(id, "replacement-provider");
    int opens = 0;
    replacement_calibration->set_on_open([&opens](const CalibrationEntryHandle&) { ++opens; });
    CalibrationEntry replacement_entry = test_entry(id);
    replacement_entry.workflow         = replacement_calibration;
    const CalibrationEntryHandle installed = registry.replace(id, std::move(replacement_entry));
    REQUIRE(installed != nullptr);
    CHECK(installed != original);
    const CalibrationEntryHandle current = registry.find(id);
    REQUIRE(current != nullptr);
    CHECK(current == installed);
    CHECK(current != original);
    CHECK(current->provider() == std::string_view("replacement-provider"));
    CHECK(current->project_calibration() == replacement_calibration);
    CHECK(registry.entries().size() == 1);
    CHECK(registry.entries().front() == current);
    CHECK(run_calibration_wizard(current, nullptr, nullptr));
    CHECK(opens == 1);
}

TEST_CASE("The calibration session boundary dispatches device sessions only to the device callback", "[CalibrationRegistry]")
{
    const std::optional<CalibrationSession> hardware = find_calibration_session(kBuiltinCalibrationIdDeviceHardware);
    REQUIRE(hardware.has_value());
    REQUIRE(hardware->entry != nullptr);
    CHECK(hardware->entry->device_calibration() != nullptr);
    CHECK(hardware->entry->id() == std::string_view(kBuiltinCalibrationIdDeviceHardware));

    const std::optional<CalibrationSession> extrusion = find_calibration_session(kBuiltinCalibrationIdDeviceExtrusion);
    REQUIRE(extrusion.has_value());
    REQUIRE(extrusion->entry != nullptr);
    CHECK(extrusion->entry->device_calibration() != nullptr);
    CHECK(extrusion->entry->id() == std::string_view(kBuiltinCalibrationIdDeviceExtrusion));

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
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->id() == std::string_view(expected_device_id));
        CHECK(session.entry->device_calibration() != nullptr);
        return true;
    };

    expected_device_id = kBuiltinCalibrationIdDeviceHardware;
    CHECK(activate_calibration_session(expected_device_id, host));
    expected_device_id = kBuiltinCalibrationIdDeviceExtrusion;
    CHECK(activate_calibration_session(expected_device_id, host));
    CHECK(devices_activated == 2);
    CHECK(dialogs_activated == 0);
    CHECK(pages_activated == 0);

    CalibrationSessionHost dialog_only;
    dialog_only.activate_dialog = host.activate_dialog;
    CHECK_FALSE(activate_calibration_session(kBuiltinCalibrationIdDeviceHardware, dialog_only));
    CHECK(dialogs_activated == 0);
}

TEST_CASE("Device activation retains the resolved registration through replacement and reentrant dispatch",
          "[CalibrationRegistry]")
{
    CalibrationRegistry&     registry = Slic3r::GUI::calibration_registry();
    const std::string        id       = "orca.calibration.test.device.session.replaced";
    const ScopedRegistryEntry cleanup(registry, id);

    CalibrationEntry original_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> original_facet = original_entry.device_calibration();
    REQUIRE(registry.add(std::move(original_entry)));
    const CalibrationEntryHandle original_handle = registry.find(id);
    REQUIRE(original_handle != nullptr);

    CalibrationEntry replacement_entry = test_device_entry(id);
    const std::shared_ptr<const DeviceCalibration> replacement_facet = replacement_entry.device_calibration();

    int                    outer_callbacks     = 0;
    int                    reentrant_callbacks = 0;
    int                    dialog_callbacks    = 0;
    int                    page_callbacks      = 0;
    CalibrationEntryHandle observed_outer;
    CalibrationEntryHandle observed_reentrant;
    CalibrationEntryHandle installed;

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
            installed = registry.replace(id, std::move(replacement_entry));
            REQUIRE(installed != nullptr);
            CHECK(installed != original_handle);
            CHECK(session.entry == original_handle);
            CHECK(session.entry->device_calibration() == original_facet);
            // Reentrant dispatch resolves the replacement while the original callback is running.
            CHECK(activate_calibration_session(id, host));
        } else {
            ++reentrant_callbacks;
            observed_reentrant = session.entry;
            CHECK(session.entry != original_handle);
            CHECK(session.entry == installed);
            CHECK(session.entry == registry.find(id));
            CHECK(session.entry->device_calibration() == replacement_facet);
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
    CHECK(observed_outer->device_calibration() == original_facet);
    REQUIRE(observed_reentrant != nullptr);
    CHECK(observed_reentrant != original_handle);
    CHECK(observed_reentrant == installed);
    CHECK(observed_reentrant->device_calibration() == replacement_facet);
    const CalibrationEntryHandle current = registry.find(id);
    REQUIRE(current != nullptr);
    CHECK(current == installed);
    CHECK(current == observed_reentrant);
    CHECK(current != observed_outer);
    CHECK(original_handle->id() == std::string_view(id));
    CHECK(original_handle->device_calibration() == original_facet);
}

TEST_CASE("Each built-in desktop calibration exposes one object with the entry's identity", "[CalibrationRegistry]")
{
    const char* const expected[] = {
        kBuiltinCalibrationIdTemperature,
        kBuiltinCalibrationIdMaxVolumetric,
        kBuiltinCalibrationIdPressureAdvance,
        kBuiltinCalibrationIdFlowRatio,
        kBuiltinCalibrationIdRetraction,
        kBuiltinCalibrationIdCornering,
        kBuiltinCalibrationIdInputShapingFrequency,
        kBuiltinCalibrationIdInputShapingDamping,
        kBuiltinCalibrationIdVfa,
    };

    const CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    for (const char* id : expected) {
        INFO(id);
        const CalibrationEntryHandle entry = registry.find(id);
        REQUIRE(entry != nullptr);
        REQUIRE(entry->project_calibration() != nullptr);
        CHECK(entry->project_calibration()->id() == std::string_view(id));
        CHECK(entry->project_calibration()->provider() == entry->provider());
        CHECK(entry->project_calibration()->provider() == std::string_view("orca"));
        CHECK(find_calibration(id) == entry->project_calibration());
    }

    CHECK(find_calibration("orca.calibration.unknown") == nullptr);
}

TEST_CASE("Each built-in desktop calibration is its concrete class", "[CalibrationRegistry]")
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
        {kBuiltinCalibrationIdTemperature, true, false, false, false, false, false, false, false, false},
        {kBuiltinCalibrationIdMaxVolumetric, false, true, false, false, false, false, false, false, false},
        {kBuiltinCalibrationIdPressureAdvance, false, false, true, false, false, false, false, false, false},
        {kBuiltinCalibrationIdFlowRatio, false, false, false, true, false, false, false, false, false},
        {kBuiltinCalibrationIdRetraction, false, false, false, false, true, false, false, false, false},
        {kBuiltinCalibrationIdCornering, false, false, false, false, false, true, false, false, false},
        {kBuiltinCalibrationIdInputShapingFrequency, false, false, false, false, false, false, true, false, false},
        {kBuiltinCalibrationIdInputShapingDamping, false, false, false, false, false, false, false, true, false},
        {kBuiltinCalibrationIdVfa, false, false, false, false, false, false, false, false, true},
    };

    const CalibrationRegistry& registry = Slic3r::GUI::calibration_registry();
    for (const Expected& item : expected) {
        INFO(item.id);
        const CalibrationEntryHandle entry = registry.find(item.id);
        REQUIRE(entry != nullptr);
        REQUIRE(entry->project_calibration() != nullptr);
        const ProjectCalibration& calibration = *entry->project_calibration();
        CHECK((dynamic_cast<const Slic3r::GUI::CalibTempTower*>(&calibration) != nullptr) == item.temp_tower);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibMaxVolSpeed*>(&calibration) != nullptr) == item.max_vol_speed);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibPressureAdvanceTest*>(&calibration) != nullptr) == item.pressure_advance);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibFlowRate*>(&calibration) != nullptr) == item.flow_rate);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibRetraction*>(&calibration) != nullptr) == item.retraction);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibCornering*>(&calibration) != nullptr) == item.cornering);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibInputShapingFreq*>(&calibration) != nullptr) == item.input_shaping_freq);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibInputShapingDamp*>(&calibration) != nullptr) == item.input_shaping_damp);
        CHECK((dynamic_cast<const Slic3r::GUI::CalibVFA*>(&calibration) != nullptr) == item.vfa);
    }
}

TEST_CASE("The built-in calibration modes supply their dialog defaults", "[CalibrationRegistry]")
{
    using Catch::Matchers::WithinAbs;
    const DynamicPrintConfig printer;

    const Calib_Params temperature = calib_default_params(CalibMode::Calib_Temp_Tower, printer);
    CHECK(temperature.mode == CalibMode::Calib_Temp_Tower);
    CHECK_THAT(temperature.start, WithinAbs(230.0, 1e-9));
    CHECK_THAT(temperature.end, WithinAbs(190.0, 1e-9));
    CHECK_THAT(temperature.step, WithinAbs(5.0, 1e-9));

    const Calib_Params max_volumetric = calib_default_params(CalibMode::Calib_Vol_speed_Tower, printer);
    CHECK(max_volumetric.mode == CalibMode::Calib_Vol_speed_Tower);
    CHECK_THAT(max_volumetric.start, WithinAbs(5.0, 1e-9));
    CHECK_THAT(max_volumetric.end, WithinAbs(20.0, 1e-9));
    CHECK_THAT(max_volumetric.step, WithinAbs(0.5, 1e-9));

    const Calib_Params pa_tower = calib_default_params(CalibMode::Calib_PA_Tower, printer);
    CHECK(pa_tower.mode == CalibMode::Calib_PA_Tower);
    CHECK_THAT(pa_tower.end, WithinAbs(0.1, 1e-9));
    CHECK_THAT(pa_tower.step, WithinAbs(0.002, 1e-9));
    CHECK_FALSE(pa_tower.print_numbers);

    const Calib_Params pa_pattern = calib_default_params(CalibMode::Calib_PA_Pattern, printer);
    CHECK_THAT(pa_pattern.end, WithinAbs(0.08, 1e-9));
    CHECK_THAT(pa_pattern.step, WithinAbs(0.005, 1e-9));
    CHECK(pa_pattern.print_numbers);

    const Calib_Params pa_bowden = calib_default_params(CalibMode::Calib_PA_Tower, printer, true);
    CHECK_THAT(pa_bowden.end, WithinAbs(1.0, 1e-9));
    CHECK_THAT(pa_bowden.step, WithinAbs(0.02, 1e-9));

    const Calib_Params flow = calib_default_params(CalibMode::Calib_Flow_Rate, printer);
    CHECK(flow.mode == CalibMode::Calib_Flow_Rate);
    CHECK(flow.is_linear);
    CHECK(flow.pass == 1);
    CHECK(flow.pattern == Slic3r::ipArchimedeanChords);
    CHECK_FALSE(temperature.is_linear);

    const Calib_Params raw;
    CHECK_FALSE(raw.is_linear);

    const Calib_Params retraction = calib_default_params(CalibMode::Calib_Retraction_tower, printer);
    CHECK_THAT(retraction.start, WithinAbs(0.0, 1e-9));
    CHECK_THAT(retraction.end, WithinAbs(2.0, 1e-9));
    CHECK_THAT(retraction.step, WithinAbs(0.1, 1e-9));

    const Calib_Params frequency = calib_default_params(CalibMode::Calib_Input_shaping_freq, printer);
    CHECK_THAT(frequency.freqStartX, WithinAbs(15.0, 1e-9));
    CHECK_THAT(frequency.freqEndX, WithinAbs(110.0, 1e-9));
    CHECK_THAT(frequency.start, WithinAbs(0.15, 1e-9));

    const Calib_Params damping = calib_default_params(CalibMode::Calib_Input_shaping_damp, printer);
    CHECK_THAT(damping.freqStartX, WithinAbs(30.0, 1e-9));
    CHECK_THAT(damping.start, WithinAbs(0.0, 1e-9));
    CHECK_THAT(damping.end, WithinAbs(0.4, 1e-9));

    const Calib_Params cornering = calib_default_params(CalibMode::Calib_Cornering, printer);
    CHECK_THAT(cornering.start, WithinAbs(1.0, 1e-9));
    CHECK_THAT(cornering.end, WithinAbs(15.0, 1e-9));

    const Calib_Params vfa = calib_default_params(CalibMode::Calib_VFA_Tower, printer);
    CHECK_THAT(vfa.start, WithinAbs(40.0, 1e-9));
    CHECK_THAT(vfa.end, WithinAbs(200.0, 1e-9));
    CHECK_THAT(vfa.step, WithinAbs(10.0, 1e-9));
}

TEST_CASE("The built-in calibration modes supply their dialog check", "[CalibrationRegistry]")
{
    const DynamicPrintConfig printer;

    Calib_Params temperature = calib_default_params(CalibMode::Calib_Temp_Tower, printer);
    CHECK(check_calib_params(temperature, printer) == CalibParamsError::None);
    temperature.end = temperature.start;
    CHECK(check_calib_params(temperature, printer) == CalibParamsError::Range);

    Calib_Params pattern = calib_default_params(CalibMode::Calib_PA_Pattern, printer);
    pattern.accelerations = {100.0};
    pattern.speeds        = {200.0};
    CHECK(check_calib_params(pattern, printer) == CalibParamsError::AccelBelowSpeed);
    pattern.accelerations = {300.0};
    CHECK(check_calib_params(pattern, printer) == CalibParamsError::None);

    // No test claims this mode, so the library's rule remains the fallback.
    const Calib_Params unsupported;
    CHECK(unsupported.mode == CalibMode::Calib_None);
    CHECK(check_calib_params(unsupported, printer) == CalibParamsError::None);
}

TEST_CASE("Built-in calibration preparation refusals carry reasons", "[CalibrationRegistry]")
{
    using Slic3r::GUI::Ops::Refusal;
    using Slic3r::GUI::Ops::RefusalKind;

    const Refusal wrong_mode = Slic3r::GUI::calibration_wrong_mode_refusal();
    CHECK(wrong_mode.kind == RefusalKind::Precondition);
    CHECK(std::string_view(wrong_mode.code) == std::string_view("wrong_mode"));
    CHECK_FALSE(wrong_mode.english().empty());

    const Refusal cancelled = Slic3r::GUI::calibration_cancelled_refusal();
    CHECK(cancelled.kind == RefusalKind::Failed);
    CHECK(std::string_view(cancelled.code) == std::string_view("cancelled"));
    CHECK_FALSE(cancelled.english().empty());

    const Refusal filament = Slic3r::GUI::calibration_filament_refusal();
    CHECK(filament.kind == RefusalKind::Failed);
    CHECK(std::string_view(filament.code) == std::string_view("filament_not_selected"));
    CHECK_FALSE(filament.english().empty());

    const Refusal model = Slic3r::GUI::calibration_model_not_loaded_refusal();
    CHECK(model.kind == RefusalKind::Failed);
    CHECK(std::string_view(model.code) == std::string_view("model_not_loaded"));
    CHECK_FALSE(model.english().empty());

    Calib_Params belt_params;
    belt_params.start = 250.0;
    belt_params.end   = 210.0;
    const Refusal belt_model = Slic3r::GUI::calibration_belt_temperature_tower_refusal(belt_params);
    CHECK(belt_model.kind == RefusalKind::Precondition);
    CHECK(std::string_view(belt_model.code) == std::string_view("no_belt_model"));
    CHECK(belt_model.english().find("250") != std::string::npos);
    CHECK(belt_model.english().find("210") != std::string::npos);
    CHECK_FALSE(belt_model.english().empty());

    const Refusal belt_method = Slic3r::GUI::calibration_belt_pa_method_refusal();
    CHECK(belt_method.kind == RefusalKind::Precondition);
    CHECK(std::string_view(belt_method.code) == std::string_view("belt_method"));
    CHECK_FALSE(belt_method.english().empty());
}

TEST_CASE("The calibration session boundary dispatches the dialog and hosted page targets by id", "[CalibrationRegistry]")
{
    const std::optional<CalibrationSession> dialog_session = find_calibration_session(kBuiltinCalibrationIdTemperature);
    REQUIRE(dialog_session.has_value());
    REQUIRE(dialog_session->entry != nullptr);
    CHECK(dialog_session->entry->project_calibration() != nullptr);
    CHECK(dialog_session->entry->id() == std::string_view(kBuiltinCalibrationIdTemperature));

    const std::optional<CalibrationSession> page_session = find_calibration_session(kBuiltinCalibrationIdPrinterPressureAdvance);
    REQUIRE(page_session.has_value());
    REQUIRE(page_session->entry != nullptr);
    CHECK(page_session->entry->printer_calibration() != nullptr);
    CHECK(page_session->entry->id() == std::string_view(kBuiltinCalibrationIdPrinterPressureAdvance));

    const std::optional<CalibrationSession> flow_page_session = find_calibration_session(kBuiltinCalibrationIdPrinterFlowRate);
    REQUIRE(flow_page_session.has_value());
    REQUIRE(flow_page_session->entry != nullptr);
    CHECK(flow_page_session->entry->printer_calibration() != nullptr);
    CHECK(flow_page_session->entry->id() == std::string_view(kBuiltinCalibrationIdPrinterFlowRate));

    CHECK_FALSE(find_calibration_session("orca.calibration.unknown").has_value());

    int         dialogs_activated = 0;
    int         pages_activated   = 0;
    std::string expected_dialog_id;
    std::string expected_page_id;
    CalibrationSessionHost host;
    host.activate_dialog = [&](const CalibrationSession& session) {
        ++dialogs_activated;
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->project_calibration() != nullptr);
        CHECK(session.entry->id() == std::string_view(expected_dialog_id));
        return true;
    };
    host.activate_page = [&](const CalibrationSession& session) {
        ++pages_activated;
        REQUIRE(session.entry != nullptr);
        CHECK(session.entry->printer_calibration() != nullptr);
        CHECK(session.entry->id() == std::string_view(expected_page_id));
        return true;
    };

    expected_dialog_id = kBuiltinCalibrationIdTemperature;
    CHECK(activate_calibration_session(expected_dialog_id, host));
    expected_page_id = kBuiltinCalibrationIdPrinterPressureAdvance;
    CHECK(activate_calibration_session(expected_page_id, host));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 1);

    expected_page_id = kBuiltinCalibrationIdPrinterFlowRate;
    CHECK(activate_calibration_session(expected_page_id, host));
    CHECK(pages_activated == 2);

    CalibrationSessionHost dialog_only;
    dialog_only.activate_dialog = host.activate_dialog;
    CHECK_FALSE(activate_calibration_session(kBuiltinCalibrationIdPrinterFlowRate, dialog_only));
    CHECK_FALSE(activate_calibration_session("orca.calibration.unknown", host));
    CHECK(dialogs_activated == 1);
    CHECK(pages_activated == 2);
}
