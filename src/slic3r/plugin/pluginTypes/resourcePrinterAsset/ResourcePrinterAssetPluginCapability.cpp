#include "ResourcePrinterAssetPluginCapability.hpp"
#include "ResourcePrinterAssetPluginCapabilityTrampoline.hpp"

#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>

#include <boost/log/trivial.hpp>

#include <memory>
#include <slic3r/plugin/PythonPluginInterface.hpp>
#include <string>

namespace py = pybind11;

namespace Slic3r {

void ResourcePrinterAssetPluginCapability::RegisterBindings(pybind11::module_& module)
{
    BOOST_LOG_TRIVIAL(debug) << "Registering orca.resource_printer_asset bindings";

    auto printer_asset = module.def_submodule("resource_printer_asset", "Plugin resource printer asset API");

    py::class_<ResourcePrinterAssetPluginCapability, PluginCapabilityInterface, PyResourcePrinterAssetPluginCapabilityTrampoline,
               std::shared_ptr<ResourcePrinterAssetPluginCapability>>(
        printer_asset, "ResourcePrinterAssetPluginCapabilityBase",
        "Base for a resource printer asset capability: a pack of bed models (.stl) and bed textures (.png, .svg)\n"
        "offered in the Bed Shape dialog. A printer preset refers to a file of the pack as\n"
        "orcacloud-asset/<plugin id>/<file>, and every machine resolves that to its own installed copy.")
        .def(py::init<>())
        .def("get_type", &ResourcePrinterAssetPluginCapability::get_type, "Return PluginType.ResourcePrinterAsset.")
        .def("get_asset_dir", &ResourcePrinterAssetPluginCapability::get_asset_dir,
             "Required. Return the path of the folder holding the pack's files. Called once when the plugin\n"
             "loads. The folder must be inside the plugin's own folder; its .stl, .png and .svg files are used,\n"
             "without subfolders and at most 16 of them, and a name a reference cannot hold is left out. An\n"
             "empty string, a folder that fails these checks or a raised exception leaves the pack without files.");
}

} // namespace Slic3r
