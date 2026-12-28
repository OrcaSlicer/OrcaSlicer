#pragma once

#include <filesystem>
#include <nlohmann/json.hpp>

namespace SlicerPerfTest {

struct WorkflowOptions
{
    std::filesystem::path input;
    std::filesystem::path resources;
    std::filesystem::path output;
    unsigned int          run                = 1;
    unsigned int          preprocess_threads = 0;
};

// One invocation owns one fresh process. Failed plates remain in the report;
// successful_export_ms includes only plates that completed export_gcode().
nlohmann::json run_workflow(const WorkflowOptions& options);
void           write_json(const std::filesystem::path& path, const nlohmann::json& report);

} // namespace SlicerPerfTest
