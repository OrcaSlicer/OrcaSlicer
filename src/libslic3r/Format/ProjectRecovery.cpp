#include "ProjectRecovery.hpp"

#include "libslic3r/EmbossShape.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectTask.hpp"
#include "libslic3r/Utils.hpp"
#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/log/trivial.hpp>
#include <boost/nowide/fstream.hpp>
#include <boost/system/error_code.hpp>
#include <exception>
#include <functional>
#include <ios>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {
namespace {
std::string read_recovery_file(const boost::filesystem::path& path)
{
    boost::nowide::ifstream input(path.string(), std::ios::binary);
    if (!input) throw std::runtime_error("Cannot read a recovery attachment");
    std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad()) throw std::runtime_error("Cannot read a recovery attachment");
    return contents;
}
}

ProjectRecoverySnapshot::ProjectRecoverySnapshot(Model& source, const DynamicPrintConfig& config,
    const PlateDataPtrs& plates, const std::vector<Preset*>& presets, const BBLProject& project)
    : m_model(source), m_config(config)
{
    if (source.design_info) m_model.design_info = std::make_shared<ModelDesignInfo>(*source.design_info);
    if (source.model_info) m_model.model_info = std::make_shared<ModelInfo>(*source.model_info);
    if (source.profile_info) m_model.profile_info = std::make_shared<ModelProfileInfo>(*source.profile_info);
    for (auto* object : m_model.objects)
        for (auto* volume : object->volumes)
            if (volume->emboss_shape && volume->emboss_shape->svg_file) {
                auto& svg = *volume->emboss_shape->svg_file;
                if (svg.file_data) svg.file_data = std::make_shared<std::string>(*svg.file_data);
                else if (!svg.path.empty()) svg.file_data = std::make_shared<std::string>(read_recovery_file(svg.path));
            }
    m_project.project_model_id = project.project_model_id;
    m_project.project_country_code = project.project_country_code;
    for (const auto* plate : plates) {
        auto copy = std::make_unique<PlateData>(*plate);
        // These are live preview paths/markers, not captured files. Recovery
        // includes only the thumbnail whose pixels are owned by PlateData.
        copy->thumbnail_file.clear();
        copy->no_light_thumbnail_file.clear();
        copy->top_file.clear();
        copy->pick_file.clear();
        copy->pattern_bbox_file.clear();
        m_plates.emplace_back(std::move(copy));
    }
    for (const auto* preset : presets) m_presets.emplace_back(std::make_unique<Preset>(*preset));

    const boost::filesystem::path auxiliary = source.get_auxiliary_file_temp_path();
    for (boost::filesystem::recursive_directory_iterator it(auxiliary), end; it != end; ++it) {
        if (!boost::filesystem::is_regular_file(it->path())) continue;
        m_auxiliaries.emplace_back(boost::filesystem::relative(it->path(), auxiliary).generic_string(), read_recovery_file(it->path()));
    }
}

bool ProjectRecoverySnapshot::write(const std::string& path, const std::function<bool()>& canceled)
{
    if (canceled && canceled()) return false;
    const CNumericLocalesSetter locale;
    const auto directory = boost::filesystem::path(path).parent_path() / boost::filesystem::unique_path("recovery-%%%%-%%%%");
    // The exporter needs scratch files. Never reuse the live model's backup
    // directory or invoke its UI-thread backup cleanup from this worker.
    ScopeGuard cleanup([this, directory] {
        m_model.set_backup_path("detach");
        boost::system::error_code ec;
        boost::filesystem::remove_all(directory, ec);
    });
    try {
        m_model.set_backup_path(directory.string());
        m_model.get_backup_path();
        for (const auto& [name, contents] : m_auxiliaries) {
            if (canceled && canceled()) return false;
            const auto file = directory / "Auxiliaries" / name;
            boost::filesystem::create_directories(file.parent_path());
            boost::nowide::ofstream output(file.string(), std::ios::binary);
            output.write(contents.data(), contents.size());
            output.close();
            if (!output) return false;
        }
        StoreParams params;
        params.path = path;
        params.model = &m_model;
        params.config = &m_config;
        params.project = &m_project;
        params.proFn = [&canceled](int, int, int, bool& cancel) { cancel = canceled && canceled(); };
        params.strategy = SaveStrategy::SplitModel | SaveStrategy::ShareMesh | SaveStrategy::Silence | SaveStrategy::Zip64;
        for (const auto& plate : m_plates) {
            params.plate_data_list.push_back(plate.get());
            // Reuse an existing preview; recovery must never render the canvas.
            params.thumbnail_data.push_back(&plate->plate_thumbnail);
        }
        for (const auto& preset : m_presets) params.project_presets.push_back(preset.get());
        return store_bbs_3mf(params);
    } catch (const std::exception& error) {
        BOOST_LOG_TRIVIAL(error) << "Recovery archive failed: " << error.what();
        return false;
    }
}
}
