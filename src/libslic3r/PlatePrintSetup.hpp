#pragma once

#include "PrintConfig.hpp"
#include "BoundingBox.hpp"
#include "Point.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <map>
#include <utility>
#include <vector>

namespace Slic3r {

class Model;
class PresetBundle;

// Workspace display clearances, in millimetres. A bed's side controls sit to
// its right and its title panel above it; stages also use the title allowance.
// Stage frames keep a margin around their beds and a gap from other stages.
inline constexpr double workspace_controls_clearance = 80.;
inline constexpr double workspace_title_clearance = 100.;
inline constexpr double workspace_stage_margin = 60.;
inline constexpr double workspace_stage_gap = 20.;
// Saved workspace coordinates, stage frame sizes and stage counts stay within these.
inline constexpr double workspace_coordinate_limit = 100000.;
inline constexpr double workspace_stage_min_size = 200.;
inline constexpr size_t workspace_stage_capacity = 256;

// Display clearance is independent of the grid encoded in Orca/Bambu projects.
Vec2d workspace_plate_stride(double width, double depth);
// Orca's grid uses its integer plate size, so fractional bed sizes are truncated.
Vec2d orca_plate_origin(int index, int count, double width, double depth);

// How a plate's settings resolve below its own explicit values.
enum class ProcessSource {
    Following,   // An older project's plate: its preset, then the existing project and stage settings.
    Independent, // Its process preset alone.
    Linked,      // Its process preset, then named shared settings.
};

// A plate's process fallback, explicit values and source. ProjectProcessSettings
// owns every change to them.
class PlateProcess
{
public:
    const DynamicPrintConfig& base() const { return m_base; }
    const DynamicPrintConfig& overrides() const { return m_overrides; }
    ProcessSource source() const { return m_source; }
    // The named shared settings a linked plate follows; empty otherwise.
    const std::string& shared() const { return m_shared; }
    // An older setup has no fallback until its cascade is first written.
    bool initialized() const { return !m_base.empty(); }

    template<class Archive> void serialize(Archive& ar) { ar(m_base, m_overrides, m_source, m_shared); }

private:
    friend class ProjectProcessSettings;
    friend struct PlatePrintSetup;
    DynamicPrintConfig m_base;
    DynamicPrintConfig m_overrides;
    ProcessSource m_source {ProcessSource::Following};
    std::string m_shared;
};

// The editable setup belongs to a plate. The application's preset bundle is only
// the editing context for the selected plate, never the owner of all plate jobs.
struct PlatePrintSetup
{
    DynamicPrintConfig config;
    std::string destination;
    std::string destination_name;
    PlateProcess process;

    bool empty() const { return config.empty(); }
    void capture(const PresetBundle& bundle);
    void activate(PresetBundle& bundle, const std::string& plate_name) const;
    // The project's process catalog, when given, is carried by the first saved plate.
    std::string serialize(const std::string& process_catalog = {}) const;
    static PlatePrintSetup deserialize(const std::string& value, std::string* process_catalog = nullptr);
};

// Undo snapshots. A non-member, so that it never competes with serialize(catalog).
template<class Archive> void serialize(Archive& ar, PlatePrintSetup& setup)
{
    ar(setup.config, setup.destination, setup.destination_name, setup.process);
}

// Upstream code reads a plate's prime tower position from the workspace's
// wipe_tower_x/y arrays at the plate's index. A stored setup keeps only its own
// plate's position, which reads the same at every index, so renumbering plates
// never gives one plate another's tower. The index-shaped arrays are built only
// where they are read: the editing bundle and saved files.

// The position the plate at `index` reads; nothing when the config has no tower.
std::optional<Vec2d> plate_tower_position(const DynamicPrintConfig& config, int index);
// Makes `position` the plate's own, in the form a stored setup keeps.
void set_plate_tower_position(DynamicPrintConfig& config, const Vec2d& position);
// Keeps only the position the plate at `index` reads.
void keep_plate_tower_position(DynamicPrintConfig& config, int index);
// Each plate's own position at its index. A plate without one keeps its entry.
void set_plate_tower_positions(DynamicPrintConfig& config, const std::vector<std::optional<Vec2d>>& positions);

// What a plate's objects give its slice, by the identities and edit stamps Print
// compares before it keeps a result: each instance on the plate, in project order,
// with its placement, and its object's parts, settings, paint, variable layer
// heights, height ranges and brim ears. `instances` holds (object, instance) indices.
using PlateModelState = std::vector<std::uint64_t>;
PlateModelState plate_model_state(const Model& model, const std::set<std::pair<int, int>>& instances);

// What each valid slice result was produced from, by the Print that holds it. Undo
// and redo restore every plate's settings and objects while each Print keeps the
// result sliced before the jump, so a restored plate keeps that result only when it
// holds what the result was produced from.
class PlateSliceSources
{
public:
    // Resolves the settings of plates without their own setup: the workspace's
    // presets, which a jump leaves as they are. Without it, a jump that gives plates
    // their own setups or takes them away clears their results.
    void share(std::function<DynamicPrintConfig()> shared) { m_shared = std::move(shared); }
    // Print `print` holds a valid result sliced on the plate at `plate` from its own
    // setup (empty when it uses the shared presets), its plate options (bed type,
    // sequences, filament maps) and its objects.
    void record(int print, int plate, const DynamicPrintConfig& setup, const DynamicPrintConfig& options, PlateModelState objects);
    // Whether the plate at `plate`, holding Print `print`, keeps its result.
    // Connection details and other plates' tower positions do not change a result;
    // the plate's own tower position does, whichever form its setup keeps it in.
    bool keeps(int print, int plate, const DynamicPrintConfig& setup, const DynamicPrintConfig& options,
               const PlateModelState& objects) const;

private:
    const DynamicPrintConfig* shared() const;

    struct Source
    {
        int plate {-1};
        DynamicPrintConfig setup;
        DynamicPrintConfig options;
        PlateModelState objects;
    };
    std::map<int, Source> m_sources;
    std::function<DynamicPrintConfig()> m_shared;
    mutable std::optional<DynamicPrintConfig> m_shared_config;
};

struct SharedProcessSetup
{
    std::string name;
    std::string printer;
    std::string nozzles;
    std::string preset;
    DynamicPrintConfig settings;
    template<class Archive> void serialize(Archive& ar) { ar(name, printer, nozzles, preset, settings); }
};

struct ProcessSettingsScopes
{
    DynamicPrintConfig project;
    std::map<std::string, DynamicPrintConfig> stages;
    std::map<std::string, SharedProcessSetup> shared;
    bool empty() const { return project.empty() && stages.empty() && shared.empty(); }
    template<class Archive> void serialize(Archive& ar) { ar(project, stages, shared); }
    std::string serialize() const;
    static ProcessSettingsScopes deserialize(const std::string& value);
};

// Bulk edits are patches to process settings, never copies of a printer or palette.
const std::vector<std::string>& plate_process_edit_keys();
struct PlateProcessEdit
{
    DynamicPrintConfig config;
    DynamicPrintConfig overrides;
    std::map<std::string, std::string> errors;
    bool changed {false};
};
PlateProcessEdit prepare_plate_process_edit(const DynamicPrintConfig& config,
                                          const DynamicPrintConfig& overrides,
                                          const DynamicPrintConfig& changes);

// Stages organize the workspace only; print settings and destinations remain on plates.
struct WorkspaceStage
{
    std::string id;
    std::string name;
    Vec2d position {Vec2d::Zero()};
    // Relative to position, so moving a stage carries its manually sized area.
    // An undefined frame keeps the original automatic sizing behavior.
    BoundingBoxf frame;

    template<class Archive> void serialize(Archive& ar) { ar(id, name, position, frame); }
};

// A safe identifier, a visible name and an anchor and optional frame within
// the workspace limits. Saving, restoring and every layout edit use this check.
bool valid_workspace_stage(const WorkspaceStage& stage);
std::string serialize_workspace_stages(const std::vector<WorkspaceStage>& stages);
std::vector<WorkspaceStage> deserialize_workspace_stages(const std::string& value);

} // namespace Slic3r
