#pragma once

#include "bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
// Capture on the UI thread, then write on a worker. Meshes are immutable and
// shared; editable metadata and auxiliary file contents belong to this snapshot.
class ProjectRecoverySnapshot
{
public:
    ProjectRecoverySnapshot(Model& source, const DynamicPrintConfig& config,
                            const PlateDataPtrs& plates, const std::vector<Preset*>& presets,
                            const BBLProject& project);
    bool write(const std::string& path, const std::function<bool()>& canceled = {});
    Model& model() { return m_model; }

private:
    Model m_model;
    DynamicPrintConfig m_config;
    std::vector<std::unique_ptr<PlateData>> m_plates;
    std::vector<std::unique_ptr<Preset>> m_presets;
    BBLProject m_project;
    std::vector<std::pair<std::string, std::string>> m_auxiliaries;
};
}
