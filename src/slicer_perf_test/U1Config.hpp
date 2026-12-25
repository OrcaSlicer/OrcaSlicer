#ifndef slicer_perf_test_U1Config_hpp_
#define slicer_perf_test_U1Config_hpp_

#include <filesystem>
#include <string>
#include <vector>

namespace Slic3r {
class DynamicPrintConfig;
}

namespace SlicerPerfTest {

struct U1Conversion
{
    bool                     converted = false;
    std::string              source_printer;
    std::string              target_preset;
    std::vector<std::string> changed_keys;
};

// Preset setup is serial: native preset loading temporarily uses isolated data directories.
U1Conversion apply_u1_printer(Slic3r::DynamicPrintConfig&  config,
                              const std::filesystem::path& resources,
                              const std::filesystem::path& owned_workspace);

// Use only after a conversion, on the full config obtained by merging plate overrides.
// Existing U1 projects and their plate configs need no overlay.
void apply_u1_printer_options(Slic3r::DynamicPrintConfig& config, const Slic3r::DynamicPrintConfig& converted_project);

std::filesystem::path resolve_resources(const std::filesystem::path& requested, const std::filesystem::path& executable);

} // namespace SlicerPerfTest

#endif
