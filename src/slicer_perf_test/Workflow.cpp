#include "Workflow.hpp"
#include "PlateMembership.hpp"
#include "U1Config.hpp"

#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Thread.hpp"
#include "libslic3r/Utils.hpp"

#include <tbb/global_control.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#include <Windows.h>
#include <Psapi.h>
#else
#include <sys/resource.h>
#endif

namespace SlicerPerfTest {
namespace {

using Json  = nlohmann::json;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }

Json native_memory()
{
    Json result = {{"peak_commit_bytes", nullptr}, {"peak_working_set_bytes", nullptr}};
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        result["peak_commit_bytes"]      = counters.PeakPagefileUsage;
        result["peak_working_set_bytes"] = counters.PeakWorkingSetSize;
    }
    result["source"] = "Windows GetProcessMemoryInfo: PeakPagefileUsage and PeakWorkingSetSize";
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#ifdef __APPLE__
        result["peak_working_set_bytes"] = uint64_t(usage.ru_maxrss);
#else
        result["peak_working_set_bytes"] = uint64_t(usage.ru_maxrss) * 1024;
#endif
    }
    result["source"] = "getrusage: peak resident set; native peak commit unavailable";
#endif
    return result;
}

struct ImportedMetadata
{
    Slic3r::PlateDataPtrs        plates;
    std::vector<Slic3r::Preset*> presets;

    ~ImportedMetadata()
    {
        for (auto* plate : plates)
            delete plate;
        for (auto* preset : presets)
            delete preset;
    }
};

struct PlateLayout
{
    int           width;
    int           depth;
    int           columns;
    Slic3r::Vec2d minimum;

    PlateLayout(const Slic3r::Pointfs& bed, size_t count)
    {
        if (bed.size() < 3 || count == 0)
            throw std::runtime_error("Missing native bed/plate layout");
        const float root = std::sqrt(float(count)), rounded = std::round(root);
        columns      = root > rounded ? int(rounded) + 1 : int(rounded);
        minimum      = bed.front();
        auto maximum = bed.front();
        for (const auto& point : bed) {
            minimum = minimum.cwiseMin(point);
            maximum = maximum.cwiseMax(point);
        }
        width = int(maximum.x() - minimum.x());
        depth = int(maximum.y() - minimum.y());
        if (width <= 0 || depth <= 0)
            throw std::runtime_error("Invalid plate dimensions");
    }

    Slic3r::Vec3d origin(size_t index) const
    {
        return {(int(index) % columns) * (width * 1.2), -(int(index) / columns) * (depth * 1.2), 0.};
    }
};

Json rebase_plates(Slic3r::Model&               model,
                   const Slic3r::PlateDataPtrs& plates,
                   const PlateInstanceIds&      ids,
                   const PlateLayout&           before,
                   const PlateLayout&           after)
{
    using namespace Slic3r;
    std::map<int, std::vector<std::pair<ModelObject*, ModelInstance*>>> instances;
    for (auto* object : model.objects)
        for (auto* instance : object->instances)
            instances[instance->loaded_id].emplace_back(object, instance);
    struct Change
    {
        ModelObject*   object;
        ModelInstance* instance;
        Vec3d          offset;
    };
    std::vector<Change> changes;
    std::set<int>       assigned;
    Json                offsets = Json::array();
    for (size_t index = 0; index < plates.size(); ++index) {
        const auto* plate = plates[index];
        if (!plate || plate->plate_index != int(index))
            throw std::runtime_error("Cannot rebase an invalid plate index");
        const Vec2d bed_shift = after.minimum - before.minimum;
        const Vec3d delta     = after.origin(index) - before.origin(index) + Vec3d(bed_shift.x(), bed_shift.y(), 0.);
        offsets.push_back({{"plate_id", index + 1}, {"translation", {delta.x(), delta.y(), delta.z()}}});
        for (const int id : ids[index]) {
            const auto found = instances.find(id);
            if (!assigned.insert(id).second || found == instances.end() || found->second.size() != 1)
                throw std::runtime_error("Cannot uniquely resolve plate instance membership before U1 conversion");
            if (delta != Vec3d::Zero()) {
                const auto item = found->second.front();
                changes.push_back({item.first, item.second, item.second->get_offset() + delta});
            }
        }
    }
    // Resolve and validate every membership first; changing a printer never rearranges or scales a mesh.
    for (const auto& change : changes) {
        change.instance->set_offset(change.offset);
        change.object->invalidate_bounding_box();
    }
    return {{"translated_instances", changes.size()},
            {"plate_offsets", offsets},
            {"policy", "preserve plate-local placement relative to bed minimum; translation only"}};
}

// Only this newly created, literal child of this run's output is removed.
struct ScratchCleanup
{
    std::filesystem::path output;
    std::filesystem::path scratch;

    ~ScratchCleanup()
    {
        std::error_code error;
        const auto      parent = std::filesystem::weakly_canonical(output, error);
        if (error)
            return;
        const auto child = std::filesystem::weakly_canonical(scratch, error);
        if (!error && child.parent_path() == parent && child.filename() == "scratch")
            std::filesystem::remove_all(child, error);
    }
};

} // namespace

void write_json(const std::filesystem::path& path, const Json& report)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << report.dump(2) << '\n';
    stream.flush();
    if (!stream)
        throw std::runtime_error("Cannot write report: " + path.u8string());
}

Json run_workflow(const WorkflowOptions& options)
{
    using namespace Slic3r;
    const auto started   = Clock::now();
    Json       report    = {{"schema", "SlicerPerfTestRun-v1"},
                            {"input", options.input.u8string()},
                            {"run", options.run},
                            {"output_dir", options.output.u8string()},
                            {"preprocess_threads_requested", options.preprocess_threads},
                            {"preprocessor", "native linked libslic3r"},
                            {"plates", Json::array()}};
    double     import_ms = 0., conversion_ms = 0., apply_ms = 0., process_ms = 0., export_ms = 0.;
    size_t     successful = 0, skipped = 0, empty = 0;
    try {
        const auto scratch = options.output / "scratch";
        if (!std::filesystem::create_directory(scratch))
            throw std::runtime_error("Scratch directory already exists: " + scratch.u8string());
        ScratchCleanup cleanup{options.output, scratch};
        set_temporary_dir(scratch.u8string());
        set_resources_dir(options.resources.u8string());
        set_logging_level(2);
        name_tbb_thread_pool_threads_set_locale();

        std::unique_ptr<tbb::global_control> preprocessing;
        const auto                           limit_preprocessing = [&] {
            if (options.preprocess_threads && !preprocessing)
                preprocessing = std::make_unique<tbb::global_control>(tbb::global_control::max_allowed_parallelism,
                                                                                                options.preprocess_threads);
        };
        limit_preprocessing();
        report["preprocess_parallelism"] = tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism);
        auto               mark          = Clock::now();
        DynamicPrintConfig project_config;
        project_config.apply(FullPrintConfig::defaults());
        ConfigSubstitutionContext substitutions(ForwardCompatibilitySubstitutionRule::EnableSilent);
        ImportedMetadata          metadata;
        bool                      is_bbl = false;
        Model                     model  = Model::read_from_file(options.input.u8string(), &project_config, &substitutions,
                                                                 LoadStrategy::AddDefaultInstances | LoadStrategy::LoadModel | LoadStrategy::LoadConfig |
                                                                     LoadStrategy::Silence,
                                                                 &metadata.plates, &metadata.presets, &is_bbl, nullptr, nullptr, nullptr, nullptr, 0);
        project_config.normalize_fdm();
        if (metadata.plates.empty()) {
            auto* plate = new PlateData();
            metadata.plates.push_back(plate);
            plate->plate_index = 0;
            int id             = 1;
            for (auto* object : model.objects)
                for (size_t index = 0; index < object->instances.size(); ++index) {
                    object->instances[index]->loaded_id = id;
                    plate->obj_inst_map.emplace(id, std::make_pair(int(index), id));
                    ++id;
                }
            report["plate_metadata_fallback"] = "Plain 3MF: one logical plate, all original instances, stable sequential loaded IDs";
        }
        const auto  instance_ids        = resolve_plate_instances(options.input, model, metadata.plates, is_bbl);
        const auto* original_bed_option = project_config.option<ConfigOptionPoints>("printable_area");
        if (!original_bed_option)
            throw std::runtime_error("Missing original printable_area");
        const PlateLayout original_layout(original_bed_option->values, metadata.plates.size());
        import_ms             = elapsed_ms(mark);
        mark                  = Clock::now();
        const auto conversion = apply_u1_printer(project_config, options.resources, options.output);
        project_config.normalize_fdm();
        conversion_ms                  = elapsed_ms(mark);
        report["printer"]              = {{"converted", conversion.converted},
                                          {"source_printer", conversion.source_printer},
                                          {"target_preset", conversion.target_preset},
                                          {"changed_keys", conversion.changed_keys}};
        report["config_substitutions"] = substitutions.substitutions.size();
        report["plate_count"]          = metadata.plates.size();

        const auto* bed_option = project_config.option<ConfigOptionPoints>("printable_area");
        if (!bed_option || bed_option->values.size() < 3 || metadata.plates.empty())
            throw std::runtime_error("The 3MF has no usable native plate/bed metadata");
        const auto bed = bed_option->values;
        // Same integer dimensions, float square-root rounding, and 20% gap as PartPlate/CLI.
        const PlateLayout layout(bed, metadata.plates.size());
        if (conversion.converted)
            report["printer"]["plate_rebase"] = rebase_plates(model, metadata.plates, instance_ids, original_layout, layout);
        for (auto* object : model.objects)
            for (auto* instance : object->instances)
                instance->use_loaded_id_for_label = true;

        for (size_t index = 0; index < metadata.plates.size(); ++index) {
            const int   plate_id = int(index) + 1;
            Json        row      = {{"plate_id", plate_id}};
            std::string phase    = "apply";
            mark                 = Clock::now();
            try {
                limit_preprocessing();
                const PlateData* plate = metadata.plates[index];
                if (!plate || plate->plate_index != int(index))
                    throw std::runtime_error("Native plate index mismatch");
                const Vec3d origin   = layout.origin(index);
                row["origin"]        = {origin.x(), origin.y(), origin.z()};
                Pointfs global_shape = bed;
                for (auto& point : global_shape)
                    point += Vec2d(origin.x(), origin.y());
                model.curr_plate_index = int(index);
                BuildVolume build_volume(global_shape, project_config.opt_float("printable_height"));
                model.update_print_volume_state(build_volume);
                std::set<int> expected_ids, actual_ids;
                for (const int id : instance_ids[index])
                    if (!expected_ids.insert(id).second)
                        throw std::runtime_error("Duplicate instance membership in plate metadata");
                std::map<int, size_t> assigned_matches;
                size_t                assigned_printable = 0;
                bool                  assigned_outside   = false;
                for (const auto* object : model.objects)
                    for (const auto* instance : object->instances) {
                        if (instance->is_printable())
                            actual_ids.insert(instance->loaded_id);
                        if (expected_ids.count(instance->loaded_id)) {
                            ++assigned_matches[instance->loaded_id];
                            if (object->printable && instance->printable) {
                                ++assigned_printable;
                                assigned_outside = assigned_outside || instance->print_volume_state != ModelInstancePVS_Inside;
                            }
                        }
                    }
                row["expected_metadata_instances"]  = expected_ids.size();
                row["assigned_printable_instances"] = assigned_printable;
                row["selected_printable_instances"] = actual_ids.size();
                for (int id : expected_ids)
                    if (assigned_matches[id] != 1)
                        throw std::runtime_error("Metadata instance ID is missing or ambiguous");
                if (assigned_outside)
                    throw std::runtime_error("Assigned printable geometry is partly or wholly outside the U1 build volume; plate skipped");
                for (int id : actual_ids)
                    if (!expected_ids.count(id))
                        throw std::runtime_error("BuildVolume selected an instance assigned to another plate");
                row["loaded_instance_ids"] = actual_ids;
                if (expected_ids.empty()) {
                    if (!actual_ids.empty())
                        throw std::runtime_error("Metadata-empty plate contains printable geometry");
                    row["status"] = "empty";
                    ++empty;
                } else {
                    if (actual_ids.empty())
                        throw std::runtime_error("No printable instances in this nonempty plate");
                    DynamicPrintConfig config = project_config;
                    config.apply(plate->config);
                    if (conversion.converted)
                        apply_u1_printer_options(config, project_config);
                    Print print;
                    print.set_status_silent();
                    print.set_plate_index(int(index));
                    print.set_plate_origin(origin);
                    print.apply(model, config);
                    print.is_BBL_printer() = config.opt_string("printer_model").rfind("Bambu Lab", 0) == 0;
                    // Initialize these global tables after apply(), including this plate's overrides.
                    Model::setExtruderParams(config, int(config.option<ConfigOptionFloats>("filament_diameter")->values.size()));
                    Model::setPrintSpeedTable(config, print.config());
                    const auto validation = print.validate();
                    if (!validation.string.empty())
                        throw std::runtime_error("Native validation: " + validation.string);
                    row["apply_ms"] = elapsed_ms(mark);
                    apply_ms += row["apply_ms"].get<double>();
                    phase = "process";
                    mark  = Clock::now();
                    print.process();
                    row["process_ms"] = elapsed_ms(mark);
                    process_ms += row["process_ms"].get<double>();
                    preprocessing.reset();
                    row["export_parallelism"] = tbb::global_control::active_value(tbb::global_control::max_allowed_parallelism);
                    phase                     = "export";
                    GCodeProcessorResult result{};
                    const auto           requested = options.output / ("plate_" + std::to_string(plate_id) + ".gcode");
                    mark                           = Clock::now();
                    const auto exported            = print.export_gcode(requested.u8string(), &result, nullptr);
                    row["export_ms"]               = elapsed_ms(mark);
                    export_ms += row["export_ms"].get<double>();
                    row["memory_api_return"] = native_memory();
                    row["gcode"]             = exported;
                    row["move_count"]        = result.moves.size();
                    row["status"]            = "ok";
                    ++successful;
                }
            } catch (const std::exception& error) {
                row["status"]          = "skipped";
                row["failed_phase"]    = phase;
                row["error"]           = error.what();
                row["failed_phase_ms"] = elapsed_ms(mark);
                row["memory_error"]    = native_memory();
                ++skipped;
            }
            std::cout << "Plate " << plate_id << ": " << row["status"].get<std::string>();
            if (row.contains("export_ms"))
                std::cout << ", export " << row["export_ms"].get<double>() << " ms";
            if (row.contains("error"))
                std::cout << ", " << row["error"].get<std::string>();
            std::cout << '\n';
            report["plates"].push_back(std::move(row));
            write_json(options.output / "result.json", report);
        }
    } catch (const std::exception& error) {
        report["error"] = error.what();
    }
    report["totals"] =
        {{"import_ms", import_ms},          {"u1_conversion_ms", conversion_ms}, {"apply_ms", apply_ms},
         {"process_ms", process_ms},        {"successful_export_ms", export_ms}, {"observed_workflow_ms", elapsed_ms(started)},
         {"successful_plates", successful}, {"skipped_plates", skipped},         {"empty_plates", empty}};
    report["memory"]            = native_memory();
    report["memory_definition"] = "Cumulative OS peak for this fresh process, including import, U1 preset loading, slicing and all plates; "
                                  "not an export-only peak. null means this platform/OS query does not provide the metric.";
    report["complete"]          = !report.contains("error") && skipped == 0 && successful > 0;
    report["status"]            = report.contains("error") || successful == 0 ? "error" : skipped ? "partial" : "complete";
    return report;
}

} // namespace SlicerPerfTest
