#pragma once

#include "PrintConfig.hpp"
#include "BoundingBox.hpp"
#include "Point.hpp"
#include <cstddef>
#include <string>
#include <map>
#include <vector>

namespace Slic3r {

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
