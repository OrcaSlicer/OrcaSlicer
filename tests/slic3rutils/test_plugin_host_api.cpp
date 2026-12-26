// why: keep the Windows headers ahead of libslic3r. Model.hpp pulls in Format/STEP.hpp, and
// OCCT's Standard_Macro.hxx defines NOUSER and NOGDI on Windows so that windows.h does not
// collide with OCCT's identifiers. Defined that early they also hide the USER and GDI
// declarations, and the wx MSW headers Field.hpp reaches (wx/wxprec.h -> wx/msw/private.h)
// need WNDPROC, RGB and the ::GetWindowRect family. Including windows.h first, as
// libslic3r_gui does through pchheader.hpp or win_platform.hpp, keeps them.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    #include <CommCtrl.h>
#endif

#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <stdexcept>
#include <libslic3r/Model.hpp>
#include <libslic3r/PresetBundle.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <slic3r/GUI/DockPanel.hpp>
#include <slic3r/GUI/AuiPaneLayout.hpp>
#include <slic3r/GUI/OptionsGroup.hpp>
#include <slic3r/GUI/Widgets/WebHosting.hpp>

#include <map>
#include <utility>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include "plugin_test_utils.hpp"
#include <pybind11/gil.h>
#include <pybind11/pytypes.h>
#include <pybind11/cast.h>
#include "python_test_support.hpp"

#include <pybind11/embed.h>
#include <pybind11/eval.h>
#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <nlohmann/json.hpp>
#include <slic3r/GUI/Mcp/McpTools.hpp>
#include <slic3r/plugin/PluginOperations.hpp>
#include <slic3r/plugin/host/PluginHostLayout.hpp>

#include <regex>
#include <set>
#include <string>
#include <vector>

#include <wx/string.h>
#include <wx/uri.h>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <pybind11/detail/common.h>

namespace py = pybind11;

namespace {

// import_orca_module() lives in python_test_support.hpp (shared with
// test_slicing_pipeline_bindings.cpp).

bool has_attr(const py::handle& object, const char* name)
{
    return py::hasattr(object, name);
}

} // namespace

TEST_CASE("Plugin host API exposes host-owned bundle and preset surface to Python", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::module_ orca = import_orca_module();
    REQUIRE(has_attr(orca, "host"));

    py::object host = orca.attr("host");
    REQUIRE(has_attr(host, "PresetBundle"));
    REQUIRE(has_attr(host, "Preset"));
    REQUIRE(has_attr(host, "PresetCollection"));
    REQUIRE(has_attr(host, "Model"));
    REQUIRE(has_attr(host, "ModelObject"));
    REQUIRE(has_attr(host, "Plater"));
    REQUIRE(has_attr(host, "preset"));
    py::object preset = host.attr("preset");
    REQUIRE(has_attr(preset, "bundles"));
    py::object bundles = preset.attr("bundles");
    CHECK(has_attr(bundles, "list_ids"));
    CHECK(has_attr(bundles, "reload_local"));
    CHECK_FALSE(has_attr(host, "reload_local_bundle"));
    CHECK_FALSE(has_attr(host, "list_bundle_ids"));

    py::object preset_bundle_type = host.attr("PresetBundle");
    CHECK(has_attr(preset_bundle_type, "prints"));
    CHECK(has_attr(preset_bundle_type, "printers"));
    CHECK(has_attr(preset_bundle_type, "filaments"));
    CHECK(has_attr(preset_bundle_type, "current_process_preset"));
    CHECK(has_attr(preset_bundle_type, "current_printer_preset"));
    CHECK(has_attr(preset_bundle_type, "current_filament_preset_names"));
    CHECK(has_attr(preset_bundle_type, "current_filament_presets"));
    CHECK(has_attr(preset_bundle_type, "full_config_value"));

    py::object preset_collection_type = host.attr("PresetCollection");
    CHECK(has_attr(preset_collection_type, "get_edited_preset"));
    CHECK(has_attr(preset_collection_type, "get_selected_preset"));
    CHECK(has_attr(preset_collection_type, "get_selected_preset_name"));
    CHECK(has_attr(preset_collection_type, "edited_preset"));
    CHECK(has_attr(preset_collection_type, "selected_preset"));
    CHECK(has_attr(preset_collection_type, "selected_preset_name"));

    py::object preset_type = host.attr("Preset");
    CHECK(has_attr(preset_type, "name"));
    CHECK(has_attr(preset_type, "type"));
    CHECK(has_attr(preset_type, "is_default"));
    CHECK(has_attr(preset_type, "is_system"));
    CHECK(has_attr(preset_type, "is_user"));
    CHECK(has_attr(preset_type, "is_from_bundle"));
    CHECK(has_attr(preset_type, "config_value"));

    Slic3r::PresetBundle bundle;
    Slic3r::Preset&      printer_preset = bundle.printers.get_edited_preset();
    Slic3r::Preset&      process_preset = bundle.prints.get_edited_preset();
    Slic3r::Preset&      filament_preset = bundle.filaments.get_edited_preset();

    printer_preset.config.set("printer_model", "Plugin Host Test Printer", true);
    bundle.filament_presets = { filament_preset.name, filament_preset.name, "missing filament preset" };

    py::object py_bundle = py::cast(&bundle, py::return_value_policy::reference);

    CHECK(py_bundle.attr("current_printer_preset")().attr("name").cast<std::string>() == printer_preset.name);
    CHECK(py_bundle.attr("current_print_preset")().attr("name").cast<std::string>() == process_preset.name);
    CHECK(py_bundle.attr("current_process_preset")().attr("name").cast<std::string>() == process_preset.name);
    CHECK(py_bundle.attr("current_printer_preset")().attr("is_default").cast<bool>() == printer_preset.is_default);
    CHECK(py_bundle.attr("current_printer_preset")().attr("is_user")().cast<bool>() == printer_preset.is_user());
    CHECK(py_bundle.attr("current_printer_preset")().attr("config_value")("printer_model").cast<std::string>() == "Plugin Host Test Printer");
    CHECK(py_bundle.attr("current_printer_preset")().attr("config_value")("missing_test_key").is_none());

    py::list filament_names = py_bundle.attr("current_filament_preset_names")();
    REQUIRE(py::len(filament_names) == 3);
    CHECK(filament_names[0].cast<std::string>() == filament_preset.name);
    CHECK(filament_names[1].cast<std::string>() == filament_preset.name);
    CHECK(filament_names[2].cast<std::string>() == "missing filament preset");

    py::list filament_presets = py_bundle.attr("current_filament_presets")();
    REQUIRE(py::len(filament_presets) == 3);
    CHECK_FALSE(filament_presets[0].is_none());
    CHECK(filament_presets[0].attr("name").cast<std::string>() == filament_preset.name);
    CHECK_FALSE(filament_presets[1].is_none());
    CHECK(filament_presets[1].attr("name").cast<std::string>() == filament_preset.name);
    CHECK(filament_presets[2].is_none());

    py::object printers = py_bundle.attr("printers");
    py::object prints = py_bundle.attr("prints");
    py::object filaments = py_bundle.attr("filaments");
    CHECK(printers.attr("get_edited_preset")().attr("name").cast<std::string>() == printer_preset.name);
    CHECK(prints.attr("get_edited_preset")().attr("name").cast<std::string>() == process_preset.name);
    CHECK(filaments.attr("get_edited_preset")().attr("name").cast<std::string>() == filament_preset.name);
    CHECK(printers.attr("get_selected_preset_name")().cast<std::string>() == bundle.printers.get_selected_preset_name());
    CHECK(printers.attr("get_selected_preset")().attr("name").cast<std::string>() == bundle.printers.get_selected_preset().name);
    CHECK(printers.attr("selected_preset_name")().cast<std::string>() == bundle.printers.get_selected_preset_name());
    CHECK(printers.attr("edited_preset")().attr("name").cast<std::string>() == printer_preset.name);
    CHECK(printers.attr("find_preset")(printer_preset.name).attr("name").cast<std::string>() == printer_preset.name);
}

TEST_CASE("Plugin host API exposes the editable preset category handles and guards them before Orca app initialization",
          "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host   = import_orca_module().attr("host");
    py::object preset = host.attr("preset");

    REQUIRE(has_attr(preset, "PresetEditor"));
    REQUIRE(has_attr(preset, "process"));
    REQUIRE(has_attr(preset, "printer"));
    REQUIRE(has_attr(preset, "filament"));

    py::object process  = preset.attr("process");
    py::object printer  = preset.attr("printer");
    py::object filament = preset.attr("filament");

    CHECK(process.attr("type").cast<Slic3r::Preset::Type>() == Slic3r::Preset::TYPE_PRINT);
    CHECK(printer.attr("type").cast<Slic3r::Preset::Type>() == Slic3r::Preset::TYPE_PRINTER);
    CHECK(filament.attr("type").cast<Slic3r::Preset::Type>() == Slic3r::Preset::TYPE_FILAMENT);
    for (const py::object& editor : { process, printer, filament })
        CHECK(has_attr(editor, "update"));

    // With no wx application the call must fail cleanly, like the rest of host.preset, and must not
    // be mistaken for a missing attribute or an argument error.
    for (const py::object& editor : { process, printer, filament }) {
        try {
            editor.attr("update")("layer_height", "0.25");
            FAIL("preset editor update unexpectedly succeeded without a wx application");
        } catch (const py::error_already_set& error) {
            CHECK(error.matches(PyExc_RuntimeError));
            CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
        }
    }
}

TEST_CASE("Plugin host API exposes the filament slot form of preset update and guards it", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host   = import_orca_module().attr("host");
    py::object preset = host.attr("preset");

    // The filament editor accepts update(slot_number, key, value) as well as update(key, value); with
    // no wx application it reaches the same clean failure as the rest of host.preset. The slot
    // validation and the switch/cancel path need a running app, so they are not exercised here.
    try {
        preset.attr("filament").attr("update")(1, "layer_height", "0.25");
        FAIL("slot-addressed filament update unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }

    // The process and printer editors accept only update(key, value); the slot form is rejected
    // before any application access, naming the editor that does accept it.
    for (const char* name : { "process", "printer" }) {
        CAPTURE(name);
        try {
            preset.attr(name).attr("update")(1, "layer_height", "0.25");
            FAIL("slot-addressed update on a non-filament editor unexpectedly succeeded");
        } catch (const py::error_already_set& error) {
            CHECK(error.matches(PyExc_ValueError));
            CHECK(std::string(error.what()).find("only available on") != std::string::npos);
        }
    }
}

TEST_CASE("Plugin host API exposes staged preset update transactions", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object preset = import_orca_module().attr("host").attr("preset");
    py::object transaction_type = preset.attr("PresetTransaction");
    py::object result_type = preset.attr("PresetUpdateResult");

    CHECK(has_attr(transaction_type, "set"));
    CHECK(has_attr(transaction_type, "commit"));
    CHECK(has_attr(result_type, "target_name"));
    CHECK(has_attr(result_type, "selection_changed"));
    CHECK(has_attr(result_type, "slot_assignment_changed"));
    CHECK(has_attr(result_type, "shared_slots"));

    for (const char* name : { "process", "printer" }) {
        CAPTURE(name);
        py::object editor = preset.attr(name);
        CHECK(has_attr(editor, "begin_update"));
        try {
            editor.attr("begin_update")();
            FAIL("begin_update unexpectedly succeeded without a wx application");
        } catch (const py::error_already_set& error) {
            CHECK(error.matches(PyExc_RuntimeError));
            CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
        }
    }

    py::object filament = preset.attr("filament");
    CHECK(has_attr(filament, "begin_update"));
    try {
        filament.attr("begin_update")(1);
        FAIL("filament begin_update unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }
}

TEST_CASE("A settings group resolves an option's id from its option map", "[PluginHost]")
{
    using Slic3r::GUI::option_id_in_map;
    using Slic3r::GUI::t_opt_map;

    // The map ConfigOptionsGroup::get_option leaves: a scalar option, and a per-extruder option
    // whose entries carry their index.
    t_opt_map options;
    options.emplace("layer_height", std::make_pair(std::string("layer_height"), -1));
    options.emplace("nozzle_diameter#0", std::make_pair(std::string("nozzle_diameter"), 0));
    options.emplace("nozzle_diameter#1", std::make_pair(std::string("nozzle_diameter"), 1));

    // A negative index resolves a scalar option and yields its own (negative) index.
    int index = -1;
    CHECK(option_id_in_map(options, "layer_height", index) == "layer_height");
    CHECK(index == -1);

    // A negative index on a vector option matches several entries, so it resolves to nothing.
    index = -1;
    CHECK(option_id_in_map(options, "nozzle_diameter", index).empty());

    // An explicit index selects that entry.
    index = 1;
    CHECK(option_id_in_map(options, "nozzle_diameter", index) == "nozzle_diameter#1");
    CHECK(index == 1);

    // An index no entry carries, and a key the map does not own, resolve to nothing.
    index = 7;
    CHECK(option_id_in_map(options, "nozzle_diameter", index).empty());
    index = -1;
    CHECK(option_id_in_map(options, "wall_loops", index).empty());

    const t_opt_map empty;
    CHECK(option_id_in_map(empty, "layer_height", index).empty());
}

TEST_CASE("Plugin host API reports unavailable GUI objects before Orca app initialization", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");
    py::object bundles = host.attr("preset").attr("bundles");

    for (const char* function_name : { "preset_bundle", "plater", "model", "app_info", "selected_printer" }) {
        CAPTURE(function_name);
        try {
            host.attr(function_name)();
            FAIL("host accessor unexpectedly succeeded without a wx application");
        } catch (const py::error_already_set& error) {
            CHECK(error.matches(PyExc_RuntimeError));
            CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
        }
    }

    try {
        bundles.attr("reload_local")("test-bundle");
        FAIL("host.preset.bundles.reload_local unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }

    try {
        bundles.attr("list_ids")();
        FAIL("host.preset.bundles.list_ids unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }
}

TEST_CASE("Plugin host API reports no GL details before the 3D view exists", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");

    CHECK(host.attr("gl_info")().is_none());

    py::object plater_type = host.attr("Plater");
    CHECK(has_attr(plater_type, "project_path"));
    CHECK(has_attr(plater_type, "export_3mf_copy"));
}

TEST_CASE("Plugin host API exposes the UI module and guards it before Orca app initialization", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");
    REQUIRE(has_attr(host, "ui"));

    py::object ui = host.attr("ui");
    CHECK(has_attr(ui, "message"));
    CHECK_FALSE(has_attr(ui, "show_dialog"));
    CHECK(has_attr(ui, "create_window"));
    CHECK(has_attr(ui, "WINDOW_MODELESS"));
    CHECK(has_attr(ui, "WINDOW_MODAL"));
    CHECK(ui.attr("WINDOW_MODELESS").cast<long>() == 0);
    CHECK(ui.attr("WINDOW_MODAL").cast<long>() == 1);
    CHECK(has_attr(ui, "UiWindow"));
    CHECK(has_attr(ui, "create_dock_panel"));
    CHECK(has_attr(ui, "UiDockPanel"));

    // With no wx application the UI calls marshal to a main thread that does not
    // exist here; they must fail cleanly with a clear error, not crash.
    try {
        ui.attr("message")("hello");
        FAIL("orca.host.ui.message unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }

    try {
        ui.attr("create_dock_panel")("<p>panel</p>");
        FAIL("orca.host.ui.create_dock_panel unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
        CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
    }

    // Positional arguments follow create_window(): width and height come straight after the title.
    try {
        ui.attr("create_dock_panel")("<p>panel</p>", "Panel", 400, 300);
        FAIL("orca.host.ui.create_dock_panel unexpectedly succeeded without a wx application");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_RuntimeError));
    }

    // An unknown dock position is rejected before the application is needed.
    try {
        ui.attr("create_dock_panel")("<p>panel</p>", py::arg("dock") = "top");
        FAIL("orca.host.ui.create_dock_panel accepted an unknown dock position");
    } catch (const py::error_already_set& error) {
        CHECK(error.matches(PyExc_ValueError));
    }
}

TEST_CASE("Plugin pane names identify the plugin and title without layout delimiters", "[PluginHost]")
{
    using Slic3r::GUI::plugin_pane_name;

    CHECK(plugin_pane_name("dock_demo", "Scene") == "plugin:dock_demo:Scene");
    CHECK(plugin_pane_name("key", "a|b;c=d\\e").find_first_of("|;=\\") == std::string::npos);
}

TEST_CASE("A pane's saved layout entry is found by pane name", "[PluginHost]")
{
    using Slic3r::GUI::aui_pane_layout_entry;

    const std::string sidebar = "name=sidebar;caption=;state=2099196;dir=4;layer=0;row=0;pos=0;bestw=390;besth=900";
    // The caption holds an escaped '|', which must not end the entry.
    const std::string plugin  = "name=plugin:demo:Scene;caption=Scene \\| stats;state=2099198;dir=2;layer=0;row=1;pos=0;bestw=320;besth=480";
    const std::string layout  = "layout3|" + sidebar + "|" + plugin + "|dock_size(4,0,0)=392|";

    CHECK(aui_pane_layout_entry(layout, "plugin:demo:Scene") == plugin);
    CHECK(aui_pane_layout_entry(layout, "sidebar") == sidebar);
    CHECK(aui_pane_layout_entry(layout, "plugin:demo").empty());
    CHECK(aui_pane_layout_entry("", "plugin:demo:Scene").empty());
}

TEST_CASE("A reloaded plugin page is recognised by its base URL, fragment aside", "[PluginHost]")
{
    using namespace Slic3r::GUI::web_hosting;

    // A resources path holding a space, which the web view may report escaped differently.
    const Slic3r::ScopedResourcesDir resources("web content check");

    // The swapped-in page, then after an in-page anchor and a reload.
    CHECK(is_content_url(content_base_url()));
    CHECK(is_content_url(content_base_url() + "#tab2"));
    const wxString unescaped = wxURI::Unescape(content_base_url());
    REQUIRE(unescaped != content_base_url());
    CHECK(is_content_url(unescaped));
    CHECK(is_content_url(unescaped + "#tab2"));
    // A page the plugin linked to keeps its own URL and must be left alone.
    CHECK_FALSE(is_content_url(content_base_url() + "guide.html"));
    CHECK_FALSE(is_content_url("https://example.com/"));
    CHECK_FALSE(is_content_url(""));
}

TEST_CASE("A reloaded plugin page is recognised when the resources path holds a '#'", "[PluginHost]")
{
    using namespace Slic3r::GUI::web_hosting;

    const Slic3r::ScopedResourcesDir resources("web#content check");

    CHECK(is_content_url(content_base_url()));
    CHECK(is_content_url(content_base_url() + "#tab2"));
    CHECK_FALSE(is_content_url(content_base_url() + "guide.html"));
}

TEST_CASE("Plugin host API exposes model geometry and structure to Python", "[PluginHost][Python]")
{
    using Catch::Matchers::WithinAbs;
    using Catch::Matchers::WithinRel;

    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");
    REQUIRE(has_attr(host, "BoundingBox"));
    REQUIRE(has_attr(host, "Model"));
    REQUIRE(has_attr(host, "ModelInstance"));
    REQUIRE(has_attr(host, "ModelVolume"));
    REQUIRE(has_attr(host, "ModelVolumeType"));

    py::object volume_type_enum = host.attr("ModelVolumeType");
    CHECK(has_attr(volume_type_enum, "ModelPart"));
    CHECK(has_attr(volume_type_enum, "ParameterModifier"));
    CHECK(has_attr(volume_type_enum, "SupportEnforcer"));

    // Build a model in C++: one object with a 10x20x30 mm printable part, a small
    // modifier volume, and a single instance shifted on the bed.
    Slic3r::Model        model;
    Slic3r::ModelObject* object = model.add_object();
    object->name                = "Plugin Host Test Cube";

    Slic3r::ModelVolume* part = object->add_volume(Slic3r::make_cube(10.0, 20.0, 30.0));
    part->name                = "cube part";
    Slic3r::ModelVolume* modifier = object->add_volume(Slic3r::make_cube(2.0, 2.0, 2.0),
                                                       Slic3r::ModelVolumeType::PARAMETER_MODIFIER);
    modifier->name = "fit modifier";

    Slic3r::ModelInstance* instance = object->add_instance();
    instance->set_offset(Slic3r::Vec3d(5.0, 6.0, 0.0));

    py::object py_model = py::cast(&model, py::return_value_policy::reference);

    // Model surface.
    CHECK(py_model.attr("object_count")().cast<size_t>() == 1);
    CHECK(py_model.attr("id")().cast<size_t>() == model.id().id);
    CHECK(py_model.attr("bounding_box")().attr("defined").cast<bool>());

    // Object surface.
    py::object py_object = py_model.attr("object")(0);
    CHECK(py_object.attr("name").cast<std::string>() == "Plugin Host Test Cube");
    CHECK(py_object.attr("id")().cast<size_t>() == object->id().id);
    CHECK(py_object.attr("instance_count")().cast<size_t>() == 1);
    CHECK(py_object.attr("volume_count")().cast<size_t>() == 2);
    CHECK(py::len(py_object.attr("instances")()) == 1);
    CHECK(py::len(py_object.attr("volumes")()) == 2);
    CHECK(py_object.attr("is_multiparts")().cast<bool>());

    // Intrinsic (untransformed) object size must match the printable part's dimensions.
    py::object obj_size = py_object.attr("raw_mesh_bounding_box")().attr("size");
    REQUIRE_THAT(obj_size[py::int_(0)].cast<double>(), WithinAbs(10.0, 1e-3));
    REQUIRE_THAT(obj_size[py::int_(1)].cast<double>(), WithinAbs(20.0, 1e-3));
    REQUIRE_THAT(obj_size[py::int_(2)].cast<double>(), WithinAbs(30.0, 1e-3));

    // Instance surface.
    py::object py_instance = py_object.attr("instance")(0);
    py::object inst_offset = py_instance.attr("offset")();
    REQUIRE_THAT(inst_offset[py::int_(0)].cast<double>(), WithinAbs(5.0, 1e-6));
    REQUIRE_THAT(inst_offset[py::int_(1)].cast<double>(), WithinAbs(6.0, 1e-6));
    REQUIRE_THAT(inst_offset[py::int_(2)].cast<double>(), WithinAbs(0.0, 1e-6));
    CHECK(py_instance.attr("id")().cast<size_t>() == instance->id().id);

    // Volume surface — part.
    py::object py_part = py_object.attr("volume")(0);
    CHECK(py_part.attr("name").cast<std::string>() == "cube part");
    CHECK(py_part.attr("is_model_part")().cast<bool>());
    CHECK_FALSE(py_part.attr("is_modifier")().cast<bool>());
    CHECK(py_part.attr("type")().cast<Slic3r::ModelVolumeType>() == Slic3r::ModelVolumeType::MODEL_PART);
    CHECK(py_part.attr("facets_count")().cast<size_t>() == 12);
    REQUIRE_THAT(py_part.attr("volume")().cast<double>(), WithinRel(6000.0, 1e-2));

    // Volume surface — modifier.
    py::object py_modifier = py_object.attr("volume")(1);
    CHECK(py_modifier.attr("is_modifier")().cast<bool>());
    CHECK_FALSE(py_modifier.attr("is_model_part")().cast<bool>());
    CHECK(py_modifier.attr("type")().cast<Slic3r::ModelVolumeType>() == Slic3r::ModelVolumeType::PARAMETER_MODIFIER);
}

TEST_CASE("Plugin host API exposes TriangleMesh geometry to Python", "[PluginHost][Python]")
{
    using Catch::Matchers::WithinAbs;
    using Catch::Matchers::WithinRel;

    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");
    REQUIRE(has_attr(host, "TriangleMesh"));

    py::object mesh_type = host.attr("TriangleMesh");
    for (const char* member : { "vertex_count", "triangle_count", "facets_count", "is_empty",
                                "vertices", "triangles", "face_normals", "vertex", "triangle",
                                "volume", "bounding_box", "is_manifold" }) {
        CAPTURE(member);
        CHECK(has_attr(mesh_type, member));
    }

    // A 10 x 20 x 30 mm box: 8 vertices, 12 triangles.
    Slic3r::Model        model;
    Slic3r::ModelObject* object = model.add_object();
    object->add_volume(Slic3r::make_cube(10.0, 20.0, 30.0));
    Slic3r::ModelInstance* instance = object->add_instance();
    instance->set_offset(Slic3r::Vec3d(5.0, 6.0, 0.0));

    py::object py_object = py::cast(object, py::return_value_policy::reference);
    py::object py_volume = py_object.attr("volume")(0);
    py::object mesh      = py_volume.attr("mesh")();

    // Deterministic, numpy-free surface.
    CHECK(mesh.attr("vertex_count")().cast<size_t>() == 8);
    CHECK(mesh.attr("triangle_count")().cast<size_t>() == 12);
    CHECK(mesh.attr("facets_count")().cast<size_t>() == 12);
    CHECK_FALSE(mesh.attr("is_empty")().cast<bool>());
    CHECK(mesh.attr("is_manifold")().cast<bool>());
    REQUIRE_THAT(mesh.attr("volume")().cast<double>(), WithinRel(6000.0, 1e-2));

    py::object bbox_size = mesh.attr("bounding_box")().attr("size");
    REQUIRE_THAT(bbox_size[py::int_(0)].cast<double>(), WithinAbs(10.0, 1e-3));
    REQUIRE_THAT(bbox_size[py::int_(1)].cast<double>(), WithinAbs(20.0, 1e-3));
    REQUIRE_THAT(bbox_size[py::int_(2)].cast<double>(), WithinAbs(30.0, 1e-3));

    py::object vertex0 = mesh.attr("vertex")(0);
    REQUIRE(py::len(vertex0) == 3);
    py::object triangle0 = mesh.attr("triangle")(0);
    REQUIRE(py::len(triangle0) == 3);
    for (int k = 0; k < 3; ++k) {
        int idx = triangle0[py::int_(k)].cast<int>();
        CHECK(idx >= 0);
        CHECK(idx < 8);
    }
    CHECK_THROWS_AS(mesh.attr("vertex")(8), py::error_already_set);
    CHECK_THROWS_AS(mesh.attr("triangle")(12), py::error_already_set);

    // numpy path: exercised when numpy is importable, otherwise assert the clear
    // "numpy required" error so the absent path is itself covered.
    bool have_numpy = false;
    try {
        py::module_::import("numpy");
        have_numpy = true;
    } catch (const py::error_already_set&) {
        have_numpy = false;
    }

    if (!have_numpy) {
        WARN("numpy unavailable in unit-test interpreter; asserting the numpy-absent error path");
        try {
            mesh.attr("vertices")();
            FAIL("vertices() must raise ImportError when numpy is unavailable");
        } catch (const py::error_already_set& error) {
            CHECK(error.matches(PyExc_ImportError));
            CHECK(std::string(error.what()).find("numpy is required") != std::string::npos);
        }
        return;
    }

    py::object vertices = mesh.attr("vertices")();
    CHECK(vertices.attr("shape").cast<py::tuple>()[py::int_(0)].cast<size_t>() == 8);
    CHECK(vertices.attr("shape").cast<py::tuple>()[py::int_(1)].cast<size_t>() == 3);
    CHECK(vertices.attr("dtype").attr("name").cast<std::string>() == "float32");
    CHECK_FALSE(vertices.attr("flags").attr("writeable").cast<bool>());
    CHECK_FALSE(vertices.attr("base").is_none()); // zero-copy view keeps an owner alive
    CHECK_THROWS_AS(vertices.attr("__setitem__")(py::make_tuple(0, 0), py::float_(1.0)), py::error_already_set);

    py::object triangles = mesh.attr("triangles")();
    CHECK(triangles.attr("shape").cast<py::tuple>()[py::int_(0)].cast<size_t>() == 12);
    CHECK(triangles.attr("shape").cast<py::tuple>()[py::int_(1)].cast<size_t>() == 3);
    CHECK(triangles.attr("dtype").attr("name").cast<std::string>() == "int32");
    CHECK_FALSE(triangles.attr("flags").attr("writeable").cast<bool>());

    py::object face_normals = mesh.attr("face_normals")();
    CHECK(face_normals.attr("shape").cast<py::tuple>()[py::int_(0)].cast<size_t>() == 12);
    CHECK(face_normals.attr("dtype").attr("name").cast<std::string>() == "float32");

    // World-space transform matrices.
    py::object volume_matrix = py_volume.attr("matrix")();
    CHECK(volume_matrix.attr("shape").cast<py::tuple>()[py::int_(0)].cast<size_t>() == 4);
    CHECK(volume_matrix.attr("shape").cast<py::tuple>()[py::int_(1)].cast<size_t>() == 4);
    CHECK(volume_matrix.attr("dtype").attr("name").cast<std::string>() == "float64");

    py::object instance_matrix = py_object.attr("instance")(0).attr("matrix")();
    CHECK(instance_matrix.attr("shape").cast<py::tuple>()[py::int_(0)].cast<size_t>() == 4);
    // Instance offset (5, 6, 0) must land in the matrix translation column.
    REQUIRE_THAT(instance_matrix.attr("__getitem__")(py::make_tuple(0, 3)).cast<double>(), WithinAbs(5.0, 1e-6));
    REQUIRE_THAT(instance_matrix.attr("__getitem__")(py::make_tuple(1, 3)).cast<double>(), WithinAbs(6.0, 1e-6));
}

TEST_CASE("a script reads the catalog", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::module_ orca = import_orca_module();
    // An operation a plugin offers is among the commands while it is offered.
    Slic3r::PluginOperation op;
    op.plugin_key  = "catalog_reader";
    op.name        = "measure";
    op.description = "Measures the plate.";
    op.changes     = false;
    Slic3r::PluginOperations::instance().add(op);
    py::dict scope;
    try {
        py::exec(R"PY(
import orca
tools = orca.host.tools
state = tools.describe("app_state")
commands = tools.list()
names = [entry["name"] for entry in commands]
fields = sorted(commands[0])
plugin_fields = sorted(next(entry for entry in commands if entry["name"] == "plugin.catalog_reader.measure"))
operation = tools.describe("plugin.catalog_reader.measure")
try:
    tools.describe("nope")
    unknown = None
except tools.ToolError as error:
    unknown = (str(error), error.details)
try:
    tools.describe("app_stat")
    mistyped = None
except tools.ToolError as error:
    mistyped = error.details
)PY",
                 scope);
    } catch (...) {
        Slic3r::PluginOperations::instance().remove_plugin("catalog_reader");
        throw;
    }
    Slic3r::PluginOperations::instance().remove_plugin("catalog_reader");

    CHECK(scope["state"]["read_only"].cast<bool>());
    CHECK(scope["state"]["key"].cast<std::string>() == "app_state");
    CHECK(scope["state"].contains("input_schema"));
    CHECK(py::len(scope["commands"]) >= 53);
    const std::vector<std::string> list_fields{"description", "group", "listed", "name", "read_only", "title"};
    CHECK(scope["fields"].cast<std::vector<std::string>>() == list_fields);
    CHECK(scope["plugin_fields"].cast<std::vector<std::string>>() == list_fields);
    const auto names = scope["names"].cast<std::vector<std::string>>();
    for (const char* name : {"app_state", "object_mirror", "plugin.catalog_reader.measure"}) {
        CAPTURE(name);
        CHECK(std::count(names.begin(), names.end(), name) == 1);
    }
    CHECK(scope["operation"]["group"].cast<std::string>() == "Plugins");
    CHECK(scope["operation"]["read_only"].cast<bool>());
    REQUIRE_FALSE(scope["unknown"].is_none());
    CHECK(scope["unknown"].cast<py::tuple>()[0].cast<std::string>() == "Unknown tool: nope");
    const py::dict details = scope["unknown"].cast<py::tuple>()[1].cast<py::dict>();
    REQUIRE(details.contains("did_you_mean"));
    CHECK(py::isinstance<py::list>(details["did_you_mean"]));
    REQUIRE_FALSE(scope["mistyped"].is_none());
    const auto close = scope["mistyped"]["did_you_mean"].cast<std::vector<std::string>>();
    REQUIRE_FALSE(close.empty());
    CHECK(close.front() == "app_state");

    // script_describe_api documents both, as it does every function of the package.
    std::set<std::string> documented;
    for (const nlohmann::json& entry : Slic3r::GUI::Mcp::python_api_reference())
        if (entry["kind"] == "function" && !entry["doc"].get<std::string>().empty())
            documented.insert(entry["name"].get<std::string>());
    CHECK(documented.count("orca.host.tools.list") == 1);
    CHECK(documented.count("orca.host.tools.describe") == 1);
}

TEST_CASE("every public member of the orca package has documentation and named parameters", "[PluginHost][Python]")
{
    // script_list_api and script_describe_api serve this documentation to agents writing scripts and plugins: a member without it, or
    // with a parameter pybind11 names argN, is one they can only guess at. A constant's documentation is
    // the documentation that names it, and a class's goes on with what its constructors say; an enum's
    // constructor takes one of the values its documentation lists.
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    const py::module_        orca = import_orca_module();
    const py::object         cleandoc = py::module_::import("inspect").attr("cleandoc");
    const std::regex         positional(R"(\barg\d+\b)");
    const std::regex         takes_arguments(R"(\w\((?!\)))");
    std::vector<std::string> undocumented;
    std::vector<std::string> unnamed;
    std::vector<std::string> constructors;
    for (const nlohmann::json& entry : Slic3r::GUI::Mcp::python_api_reference()) {
        const std::string name      = entry["name"].get<std::string>();
        const std::string signature = entry["signature"].get<std::string>();
        const std::string doc       = entry["doc"].get<std::string>();
        if (doc.empty())
            undocumented.push_back(name);
        if (std::regex_search(signature, positional))
            unnamed.push_back(name);
        if (entry["kind"] == "class" && std::regex_search(signature, takes_arguments)) {
            py::object cls = orca;
            for (std::size_t from = name.find('.') + 1, dot = 0; dot != std::string::npos; from = dot + 1) {
                dot = name.find('.', from);
                cls = cls.attr(name.substr(from, dot - from).c_str());
            }
            const py::object own = cls.attr("__doc__");
            if (!py::hasattr(cls, "__members__") && doc == cleandoc(own.is_none() ? py::str("") : own).cast<std::string>())
                constructors.push_back(name);
        }
    }
    CHECK(undocumented == std::vector<std::string>{});
    CHECK(unnamed == std::vector<std::string>{});
    CHECK(constructors == std::vector<std::string>{});
}

namespace {

namespace layout = Slic3r::layout;

// One 10 x 20 x 30 mm object with two instances, at x = 0 and x = 50.
struct LayoutModel
{
    Slic3r::Model        model;
    Slic3r::ModelObject* object = nullptr;

    LayoutModel()
    {
        object = model.add_object();
        object->add_volume(Slic3r::make_cube(10.0, 20.0, 30.0));
        object->add_instance()->set_offset(Slic3r::Vec3d(0.0, 0.0, 0.0));
        object->add_instance()->set_offset(Slic3r::Vec3d(50.0, 0.0, 0.0));
    }

    uint64_t               object_id() const { return object->id().id; }
    uint64_t               instance_id(std::size_t i) const { return object->instances[i]->id().id; }
    Slic3r::ModelInstance& instance(std::size_t i) const { return *object->instances[i]; }

    // Every instance's transform and printable flag, to tell an untouched model.
    std::vector<std::pair<Slic3r::Transform3d, bool>> state() const
    {
        std::vector<std::pair<Slic3r::Transform3d, bool>> out;
        for (const Slic3r::ModelInstance* instance : object->instances)
            out.emplace_back(instance->get_matrix(), instance->printable);
        return out;
    }

    layout::LayoutApplied apply(const layout::LayoutOps& ops, const layout::PlateLocks& locks = {})
    {
        return layout::apply_layout(model, layout::plan_layout(model, ops, locks));
    }
};

bool same_state(const std::vector<std::pair<Slic3r::Transform3d, bool>>& a, const std::vector<std::pair<Slic3r::Transform3d, bool>>& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!a[i].first.matrix().isApprox(b[i].first.matrix(), 1e-12) || a[i].second != b[i].second)
            return false;
    return true;
}

layout::TransformSpec offset_spec(const Slic3r::Vec3d& offset, bool drop = false)
{
    layout::TransformSpec spec;
    spec.offset      = offset;
    spec.drop_to_bed = drop;
    return spec;
}

std::array<double, 16> row_major(const Slic3r::Transform3d& transform)
{
    std::array<double, 16> rows{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            rows[std::size_t(r * 4 + c)] = transform.matrix()(r, c);
    return rows;
}

// The name of the exception `code` raises, run with `scope` as its globals; empty when it raises none.
std::string raised(const char* code, py::dict scope)
{
    try {
        py::exec(code, scope);
        return {};
    } catch (const py::error_already_set& error) {
        return py::str(error.type().attr("__name__")).cast<std::string>();
    }
}

} // namespace

TEST_CASE("Plugin host API exposes the plate layout edit and guards it before Orca app initialization", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;
    py::object host = import_orca_module().attr("host");

    py::object plater = host.attr("Plater");
    for (const char* name : {"project_revision", "plates", "begin_layout_edit"}) {
        CAPTURE(name);
        CHECK(has_attr(plater, name));
    }
    REQUIRE(has_attr(host, "LayoutTransaction"));
    REQUIRE(has_attr(host, "LayoutEditResult"));
    for (const char* name : {"set_instance_transform", "set_instance_printable", "add_instance", "commit", "label",
                             "expected_revision", "committed"}) {
        CAPTURE(name);
        CHECK(has_attr(host.attr("LayoutTransaction"), name));
    }
    for (const char* name : {"moved_instances", "added_instances", "updated_printable", "project_revision"}) {
        CAPTURE(name);
        CHECK(has_attr(host.attr("LayoutEditResult"), name));
    }

    // Without an app every entry point fails cleanly, and staging is all a transaction can do.
    const auto not_initialized = [](const std::function<void()>& call) {
        try {
            call();
            FAIL("unexpectedly succeeded without a wx application");
        } catch (const std::runtime_error& error) {
            CHECK(std::string(error.what()).find("OrcaSlicer application is not initialized") != std::string::npos);
        }
    };
    {
        py::gil_scoped_release nogil;
        not_initialized([] { layout::live_project_revision(); });
        not_initialized([] { layout::live_plates(); });
        not_initialized([] { layout::begin_layout_edit("x", std::nullopt); });
        not_initialized([] { layout::LayoutTransaction().commit(); });
    }

    layout::LayoutTransaction staged;
    py::dict                  scope;
    scope["tx"] = py::cast(&staged, py::return_value_policy::reference);
    CHECK(raised("tx.commit()", scope) == "RuntimeError");
    CHECK_FALSE(staged.committed);
}

TEST_CASE("A layout transaction stages from Python, with or without numpy", "[PluginHost][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire    gil;
    py::object                host = import_orca_module().attr("host");
    layout::LayoutTransaction tx;
    py::dict                  scope;
    scope["tx"] = py::cast(&tx, py::return_value_policy::reference);

    // A list of rows needs no numpy; a tuple of tuples neither.
    CHECK(raised("tx.set_instance_transform(1, 2, matrix=[[1, 0.5, 0, 10], [0, 1, 0, 20], [0, 0, 1, 0], [0, 0, 0, 1]])", scope).empty());
    CHECK(raised("tx.set_instance_transform(1, 3, matrix=((1, 0, 0, 0), (0, 1, 0, 0), (0, 0, 1, 0), (0, 0, 0, 1)), drop_to_bed=True)", scope).empty());
    CHECK(raised("tx.set_instance_transform(1, 4, offset=(1, 2, 3), rotation=[0, 0, 1.5], scaling_factor=(2, 2, 2), mirror=(-1, 1, 1))", scope).empty());
    CHECK(raised("tx.set_instance_printable(1, 2, False)", scope).empty());
    CHECK(raised("tx.add_instance(1)", scope).empty());
    CHECK(raised("tx.add_instance(1, source_instance_id=3, offset=(5, 6, 0), printable=True, drop_to_bed=True)", scope).empty());
    REQUIRE(tx.ops.moves.size() == 3);
    CHECK(tx.ops.moves[0].object_id == 1);
    CHECK(tx.ops.moves[0].instance_id == 2);
    REQUIRE(tx.ops.moves[0].transform.matrix);
    CHECK(tx.ops.moves[0].transform.matrix->matrix()(0, 1) == 0.5);
    CHECK(tx.ops.moves[0].transform.matrix->matrix()(1, 3) == 20.0);
    CHECK(tx.ops.moves[1].transform.drop_to_bed);
    CHECK_FALSE(tx.ops.moves[2].transform.matrix);
    CHECK(*tx.ops.moves[2].transform.offset == Slic3r::Vec3d(1, 2, 3));
    CHECK(*tx.ops.moves[2].transform.mirror == Slic3r::Vec3d(-1, 1, 1));
    REQUIRE(tx.ops.printables.size() == 1);
    CHECK_FALSE(tx.ops.printables[0].printable);
    REQUIRE(tx.ops.adds.size() == 2);
    CHECK(tx.ops.adds[0].source_instance_id == 0);
    CHECK_FALSE(tx.ops.adds[0].transform.has_transform());
    CHECK_FALSE(tx.ops.adds[0].printable);
    CHECK(tx.ops.adds[1].source_instance_id == 3);
    CHECK(*tx.ops.adds[1].printable);
    CHECK(tx.ops.adds[1].transform.drop_to_bed);

    // Every refusal is raised while staging, and stages nothing.
    for (const char* code : {
             "tx.set_instance_transform(1, 2, offset=(0, 0, 0))",                      // a second transform
             "tx.set_instance_printable(1, 2, True)",                                  // a second printable flag
             "tx.set_instance_transform(0, 9, offset=(0, 0, 0))",                      // not an id
             "tx.set_instance_transform(9, -1, offset=(0, 0, 0))",
             "tx.set_instance_printable(-3, 9, True)",
             "tx.add_instance(0)",
             "tx.add_instance(9, source_instance_id=-1)",
             "tx.set_instance_transform(9, 9)",                                        // nothing to set
             "tx.set_instance_transform(9, 9, matrix=[[1,0,0,0],[0,1,0,0],[0,0,1,0],[0,0,0,1]], offset=(1, 0, 0))",
             "tx.set_instance_transform(9, 9, offset=(float('nan'), 0, 0))",
             "tx.set_instance_transform(9, 9, rotation=(0, float('inf'), 0))",
             "tx.set_instance_transform(9, 9, matrix=[[1,0,0,0],[0,1,0,0],[0,0,0,0],[0,0,0,1]])",   // singular
             "tx.set_instance_transform(9, 9, matrix=[[1,0,0,0],[0,1,0,0],[0,0,1,0],[0,0,1,1]])",   // not affine
             "tx.set_instance_transform(9, 9, matrix=[[1,0,0,0],[0,1,0,0],[0,0,1,0]])",             // 3 rows
             "tx.set_instance_transform(9, 9, matrix=[[1,0,0],[0,1,0],[0,0,1],[0,0,0]])",           // 3 columns
             "tx.set_instance_transform(9, 9, offset=(1, 2))",
             "tx.set_instance_transform(9, 9, scaling_factor=(1, 0, 1))",
             "tx.set_instance_transform(9, 9, scaling_factor=(1, -2, 1))",
             "tx.set_instance_transform(9, 9, mirror=(1, 0.5, 1))",
             "tx.add_instance(9, scaling_factor=(0, 1, 1))",
         }) {
        CAPTURE(code);
        CHECK(raised(code, scope) == "ValueError");
    }
    CHECK(raised("tx.set_instance_transform(9, 9, offset='abc')", scope) == "TypeError");
    CHECK(raised("tx.set_instance_transform(9, 9, offset=('1', 0, 0))", scope) == "TypeError");
    CHECK(raised("tx.set_instance_transform(9, 9, matrix=5)", scope) == "TypeError");
    CHECK(tx.ops.moves.size() == 3);
    CHECK(tx.ops.printables.size() == 1);
    CHECK(tx.ops.adds.size() == 2);

    // A numpy array, when numpy is there.
    if (raised("import numpy", scope).empty()) {
        CHECK(raised("tx.set_instance_transform(1, 5, matrix=numpy.eye(4), mirror=None)", scope).empty());
        CHECK(raised("tx.set_instance_transform(1, 6, offset=numpy.array([1.0, 2.0, 3.0]))", scope).empty());
        CHECK(raised("tx.set_instance_transform(1, 7, matrix=numpy.eye(3))", scope) == "ValueError");
        REQUIRE(tx.ops.moves.size() == 5);
        CHECK(tx.ops.moves[3].transform.matrix->matrix().isIdentity());
        CHECK(*tx.ops.moves[4].transform.offset == Slic3r::Vec3d(1, 2, 3));
    }

    // A committed transaction takes nothing more.
    tx.committed = true;
    for (const char* code : {"tx.set_instance_transform(1, 8, offset=(0, 0, 0))", "tx.set_instance_transform(1, 8, offset=(1, 2))",
                             "tx.set_instance_printable(1, 8, True)", "tx.add_instance(1)", "tx.commit()"}) {
        CAPTURE(code);
        CHECK(raised(code, scope) == "RuntimeError");
    }
}

TEST_CASE("A layout plan moves instances by matrix or by components", "[PluginHost]")
{
    using Catch::Matchers::WithinAbs;

    SECTION("a matrix is kept as given, skew included")
    {
        LayoutModel             m;
        Slic3r::Transform3d     skewed = Slic3r::Transform3d::Identity();
        skewed.matrix().row(0) << 1.0, 0.5, 0.0, 10.0;
        skewed.matrix().row(1) << 0.0, 1.0, 0.0, 20.0;
        skewed.matrix().row(2) << 0.0, 0.0, 2.0, 0.0;
        layout::LayoutOps ops;
        ops.moves.push_back({m.object_id(), m.instance_id(1),
                             layout::make_transform_spec(row_major(skewed), {}, {}, {}, {}, false, true)});
        const layout::LayoutApplied applied = m.apply(ops);
        CHECK(m.instance(1).get_matrix().matrix().isApprox(skewed.matrix(), 1e-12));
        CHECK(m.instance(1).get_transformation().has_skew());
        CHECK(m.instance(0).get_offset() == Slic3r::Vec3d(0, 0, 0));
        REQUIRE(applied.moved.size() == 1);
        CHECK(applied.moved[0] == std::make_pair(m.object_id(), m.instance_id(1)));
        CHECK(applied.placed == std::vector<std::pair<int, int>>{{0, 1}});
        CHECK(applied.objects == std::vector<int>{0});
    }

    SECTION("a rotation matrix turns the instance")
    {
        LayoutModel         m;
        Slic3r::Transform3d turned = Slic3r::Geometry::rotation_transform(Slic3r::Vec3d(0.0, 0.0, PI / 2));
        turned.translation()       = Slic3r::Vec3d(30.0, 40.0, 0.0);
        layout::LayoutOps ops;
        ops.moves.push_back({m.object_id(), m.instance_id(0), layout::make_transform_spec(row_major(turned), {}, {}, {}, {}, false, true)});
        m.apply(ops);
        CHECK_THAT(m.instance(0).get_rotation().z(), WithinAbs(PI / 2, 1e-9));
        CHECK(m.instance(0).get_offset().isApprox(Slic3r::Vec3d(30.0, 40.0, 0.0)));
    }

    SECTION("components replace only themselves")
    {
        LayoutModel m;
        m.instance(1).set_rotation(Slic3r::Vec3d(0.0, 0.0, 0.25));
        layout::LayoutOps ops;
        ops.moves.push_back({m.object_id(), m.instance_id(1), offset_spec(Slic3r::Vec3d(70.0, 5.0, 0.0))});
        m.apply(ops);
        CHECK(m.instance(1).get_offset().isApprox(Slic3r::Vec3d(70.0, 5.0, 0.0)));
        CHECK_THAT(m.instance(1).get_rotation().z(), WithinAbs(0.25, 1e-9));

        layout::LayoutOps turn;
        turn.moves.push_back({m.object_id(), m.instance_id(1),
                              layout::make_transform_spec({}, {}, Slic3r::Vec3d(0.0, 0.0, 1.0), {}, {}, false, true)});
        m.apply(turn);
        CHECK_THAT(m.instance(1).get_rotation().z(), WithinAbs(1.0, 1e-9));
        CHECK(m.instance(1).get_offset().isApprox(Slic3r::Vec3d(70.0, 5.0, 0.0)));

        layout::LayoutOps mirror;
        mirror.moves.push_back({m.object_id(), m.instance_id(1),
                                layout::make_transform_spec({}, {}, {}, {}, Slic3r::Vec3d(-1.0, 1.0, 1.0), false, true)});
        m.apply(mirror);
        CHECK(m.instance(1).get_mirror().isApprox(Slic3r::Vec3d(-1.0, 1.0, 1.0)));

        // Setting the scale keeps the mirror.
        layout::LayoutOps scale;
        scale.moves.push_back({m.object_id(), m.instance_id(1),
                               layout::make_transform_spec({}, {}, {}, Slic3r::Vec3d(2.0, 3.0, 4.0), {}, false, true)});
        m.apply(scale);
        CHECK(m.instance(1).get_scaling_factor().isApprox(Slic3r::Vec3d(2.0, 3.0, 4.0)));
        CHECK(m.instance(1).get_mirror().isApprox(Slic3r::Vec3d(-1.0, 1.0, 1.0)));
        CHECK_THAT(m.instance(1).get_rotation().z(), WithinAbs(1.0, 1e-9));
        CHECK(m.instance(1).get_offset().isApprox(Slic3r::Vec3d(70.0, 5.0, 0.0)));
    }

    SECTION("drop_to_bed rests the instance on the bed, and only when asked")
    {
        LayoutModel       m;
        layout::LayoutOps ops;
        ops.moves.push_back({m.object_id(), m.instance_id(0), offset_spec(Slic3r::Vec3d(0.0, 0.0, 5.0), true)});
        ops.moves.push_back({m.object_id(), m.instance_id(1), offset_spec(Slic3r::Vec3d(50.0, 0.0, 5.0), false)});
        m.apply(ops);
        CHECK_THAT(m.object->instance_bounding_box(0).min.z(), WithinAbs(0.0, 1e-9));
        CHECK_THAT(m.instance(1).get_offset().z(), WithinAbs(5.0, 1e-9));
        CHECK_THAT(m.object->instance_bounding_box(1).min.z(), WithinAbs(5.0, 1e-9));
    }
}

TEST_CASE("A layout plan adds instances and sets printable flags", "[PluginHost]")
{
    using Catch::Matchers::WithinAbs;

    SECTION("a copy gets a new id, the source's properties and its own transform")
    {
        LayoutModel m;
        m.instance(1).printable = false;
        m.instance(1).set_rotation(Slic3r::Vec3d(0.0, 0.0, 0.5));
        layout::LayoutOps ops;
        ops.adds.push_back({m.object_id(), m.instance_id(1), offset_spec(Slic3r::Vec3d(0.0, 100.0, 0.0)), std::nullopt});
        ops.adds.push_back({m.object_id(), 0, {}, true});
        const layout::LayoutApplied applied = m.apply(ops);
        REQUIRE(m.object->instances.size() == 4);
        REQUIRE(applied.added.size() == 2);
        CHECK(applied.added[0].object_id == m.object_id());
        CHECK(applied.added[0].object_index == 0);
        CHECK(applied.added[0].instance_index == 2);
        CHECK(applied.added[0].instance_id == m.instance_id(2));
        CHECK(applied.added[1].instance_index == 3);
        std::set<uint64_t> ids;
        for (std::size_t i = 0; i < 4; ++i)
            ids.insert(m.instance_id(i));
        CHECK(ids.size() == 4);

        CHECK_FALSE(m.instance(2).printable);
        CHECK(m.instance(2).get_offset().isApprox(Slic3r::Vec3d(0.0, 100.0, 0.0)));
        CHECK_THAT(m.instance(2).get_rotation().z(), WithinAbs(0.5, 1e-9));
        CHECK_THAT(m.object->instance_bounding_box(2).min.y(), WithinAbs(m.object->instance_bounding_box(1).min.y() + 100.0, 1e-9));
        CHECK(m.instance(3).printable);
        CHECK(m.instance(3).get_matrix().isApprox(m.instance(0).get_matrix()));

        // The copies are lined up in the assembly view, not left on their source.
        CHECK(m.instance(2).is_assemble_initialized());
        CHECK(m.instance(2).get_assemble_offset().x() > m.instance(1).get_assemble_offset().x());
    }

    SECTION("a source that the same batch moves is copied from where it was")
    {
        LayoutModel m;
        m.instance(1).printable = false;
        layout::LayoutOps ops;
        // The copy is staged first and the move second, and the other way around: both copy the instance as it was.
        ops.adds.push_back({m.object_id(), m.instance_id(1), {}, std::nullopt});
        ops.moves.push_back({m.object_id(), m.instance_id(1), offset_spec(Slic3r::Vec3d(120.0, 0.0, 0.0))});
        ops.printables.push_back({m.object_id(), m.instance_id(1), true});
        ops.adds.push_back({m.object_id(), m.instance_id(1), {}, std::nullopt});
        m.apply(ops);
        REQUIRE(m.object->instances.size() == 4);
        CHECK(m.instance(1).get_offset().isApprox(Slic3r::Vec3d(120.0, 0.0, 0.0)));
        CHECK(m.instance(1).printable);
        for (std::size_t copy : {2, 3}) {
            CAPTURE(copy);
            CHECK(m.instance(copy).get_offset().isApprox(Slic3r::Vec3d(50.0, 0.0, 0.0)));
            CHECK_FALSE(m.instance(copy).printable);
        }
    }

    SECTION("a copy can be dropped to the bed")
    {
        LayoutModel       m;
        layout::LayoutOps ops;
        ops.adds.push_back({m.object_id(), 0, offset_spec(Slic3r::Vec3d(0.0, 60.0, 8.0), true), std::nullopt});
        ops.adds.push_back({m.object_id(), 0, offset_spec(Slic3r::Vec3d(0.0, 90.0, 8.0), false), std::nullopt});
        m.apply(ops);
        CHECK_THAT(m.object->instance_bounding_box(2).min.z(), WithinAbs(0.0, 1e-9));
        CHECK_THAT(m.object->instance_bounding_box(3).min.z(), WithinAbs(8.0, 1e-9));
    }

    SECTION("printable flags")
    {
        LayoutModel       m;
        layout::LayoutOps ops;
        ops.printables.push_back({m.object_id(), m.instance_id(0), false});
        const layout::LayoutApplied applied = m.apply(ops);
        CHECK_FALSE(m.instance(0).printable);
        CHECK(m.instance(1).printable);
        CHECK(applied.printable == std::vector<std::pair<uint64_t, uint64_t>>{{m.object_id(), m.instance_id(0)}});
        CHECK(applied.placed.empty());
    }
}

TEST_CASE("A layout plan refuses before changing anything", "[PluginHost]")
{
    LayoutModel       m;
    const auto        before = m.state();
    const auto        refuse = [&](const layout::LayoutOps& ops, const layout::PlateLocks& locks, bool invalid_argument) {
        if (invalid_argument)
            CHECK_THROWS_AS(layout::plan_layout(m.model, ops, locks), std::invalid_argument);
        else
            CHECK_THROWS_AS(layout::plan_layout(m.model, ops, locks), std::runtime_error);
        CHECK(same_state(m.state(), before));
        CHECK(m.object->instances.size() == 2);
    };
    // Each batch starts with an edit that would apply, so a refusal of a later one shows nothing is applied.
    const auto batch = [&] {
        layout::LayoutOps ops;
        ops.moves.push_back({m.object_id(), m.instance_id(0), offset_spec(Slic3r::Vec3d(5.0, 5.0, 0.0))});
        ops.printables.push_back({m.object_id(), m.instance_id(0), false});
        ops.adds.push_back({m.object_id(), 0, {}, std::nullopt});
        return ops;
    };

    SECTION("an object or instance that is not there")
    {
        const uint64_t missing = std::numeric_limits<uint32_t>::max();
        layout::LayoutOps ops = batch();
        ops.moves.push_back({missing, m.instance_id(1), offset_spec(Slic3r::Vec3d::Zero())});
        refuse(ops, {}, true);

        ops = batch();
        ops.moves.push_back({m.object_id(), missing, offset_spec(Slic3r::Vec3d::Zero())});
        refuse(ops, {}, true);

        // An instance id of another object.
        Slic3r::ModelObject* other = m.model.add_object();
        other->add_volume(Slic3r::make_cube(1.0, 1.0, 1.0));
        other->add_instance();
        ops = batch();
        ops.printables.push_back({m.object_id(), other->instances[0]->id().id, true});
        refuse(ops, {}, true);

        ops = batch();
        ops.adds.push_back({missing, 0, {}, std::nullopt});
        refuse(ops, {}, true);

        ops = batch();
        ops.adds.push_back({m.object_id(), missing, {}, std::nullopt});
        refuse(ops, {}, true);
    }

    SECTION("an instance on a locked plate, or a placement into one")
    {
        layout::PlateLocks locks;
        // Instance 1 stands on a locked plate, which covers x > 40.
        locks.instance_locked = [](int object, int instance) { return object == 0 && instance == 1; };
        locks.box_locked      = [](const Slic3r::BoundingBoxf3& box) { return box.max.x() > 40.0; };

        layout::LayoutOps ops = batch();
        ops.moves.push_back({m.object_id(), m.instance_id(1), offset_spec(Slic3r::Vec3d(0.0, 50.0, 0.0))});
        refuse(ops, locks, false);

        ops = batch();
        ops.moves.push_back({m.object_id(), m.instance_id(0), offset_spec(Slic3r::Vec3d(45.0, 0.0, 0.0))});
        refuse(ops, locks, false);

        // A copy of an instance on a locked plate lands on it.
        ops = batch();
        ops.adds.push_back({m.object_id(), m.instance_id(1), {}, std::nullopt});
        refuse(ops, locks, false);

        ops = batch();
        ops.adds.push_back({m.object_id(), 0, offset_spec(Slic3r::Vec3d(100.0, 0.0, 0.0)), std::nullopt});
        refuse(ops, locks, false);

        // The batch alone stays clear of the locked plate and applies; a printable flag on a locked plate is allowed.
        ops = batch();
        ops.printables.push_back({m.object_id(), m.instance_id(1), false});
        CHECK_NOTHROW(m.apply(ops, locks));
        CHECK_FALSE(m.instance(1).printable);
    }
}

TEST_CASE("A layout transaction refuses conflicting and invalid edits while staging", "[PluginHost]")
{
    layout::LayoutTransaction tx;
    tx.set_instance_transform(1, 2, offset_spec(Slic3r::Vec3d::Zero()));
    CHECK_THROWS_AS(tx.set_instance_transform(1, 2, offset_spec(Slic3r::Vec3d::Ones())), std::invalid_argument);
    CHECK_THROWS_AS(tx.set_instance_transform(1, 3, layout::TransformSpec{}), std::invalid_argument);
    CHECK_THROWS_AS(tx.set_instance_transform(0, 3, offset_spec(Slic3r::Vec3d::Zero())), std::invalid_argument);
    tx.set_instance_printable(1, 2, false);
    CHECK_THROWS_AS(tx.set_instance_printable(1, 2, true), std::invalid_argument);
    CHECK_THROWS_AS(tx.add_instance(-1, 0, {}, std::nullopt), std::invalid_argument);
    tx.add_instance(1, 0, {}, std::nullopt);
    tx.add_instance(1, 0, {}, std::nullopt); // several copies of one instance are fine
    CHECK(tx.ops.moves.size() == 1);
    CHECK(tx.ops.printables.size() == 1);
    CHECK(tx.ops.adds.size() == 2);

    CHECK_THROWS_AS(layout::validated_matrix({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 2}), std::invalid_argument);
    CHECK_THROWS_AS(layout::validated_matrix({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1e-13, 0, 0, 0, 0, 1}), std::invalid_argument);
    CHECK_NOTHROW(layout::validated_matrix({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1e-7, 1}));
    CHECK(layout::validated_mirror(Slic3r::Vec3d(1.0 + 1e-10, -1.0, 1.0)) == Slic3r::Vec3d(1.0, -1.0, 1.0));
    CHECK_THROWS_AS(layout::validated_mirror(Slic3r::Vec3d(0.0, 1.0, 1.0)), std::invalid_argument);
    CHECK_THROWS_AS(layout::validated_scaling_factor(Slic3r::Vec3d(1.0, 1e-10, 1.0)), std::invalid_argument);

    tx.committed = true;
    CHECK_THROWS_AS(tx.set_instance_transform(1, 4, offset_spec(Slic3r::Vec3d::Zero())), std::runtime_error);
    CHECK_THROWS_AS(tx.set_instance_printable(1, 4, true), std::runtime_error);
    CHECK_THROWS_AS(tx.add_instance(1, 0, {}, std::nullopt), std::runtime_error);
    CHECK_THROWS_AS(tx.commit(), std::runtime_error);
}
