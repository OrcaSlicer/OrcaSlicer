#pragma once

#include "Config.hpp"
#include "PlatePrintSetup.hpp"
#include "PrintConfig.hpp"

#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

// The plates whose process settings a project holds. PartPlateList implements it.
class ProcessSettingsPlates
{
public:
    virtual ~ProcessSettingsPlates() = default;
    virtual int plate_count() const = 0;
    virtual PlatePrintSetup& plate_setup(int plate) = 0;
    virtual const PlatePrintSetup& plate_setup(int plate) const = 0;
    // The plate's native options, which apply over its resolved settings.
    virtual DynamicPrintConfig& plate_options(int plate) = 0;
    virtual const DynamicPrintConfig& plate_options(int plate) const = 0;
    virtual const std::string& plate_stage(int plate) const = 0;
    // An installed process preset's settings; null when this computer lacks it.
    virtual const DynamicPrintConfig* process_preset(const std::string& name) const = 0;
    // The plate's slice no longer matches its settings.
    virtual void invalidate_plate(int plate) = 0;
};

// What an edit changes: a plate's own values, the existing settings of its stage
// or project, or the named shared settings it is linked to.
enum class ProcessSettingsTarget { Plate, Stage, Project, Shared };

// The layer below a plate's own values that supplies a setting.
struct ProcessValueSource
{
    enum class Layer { Preset, Shared, Stage, Project };
    Layer layer {Layer::Preset};
    // The shared settings' name, or the stage's identifier.
    std::string name;
};

// What a project, stage, shared or batch editor shows: its first plate's values
// and the baseline below it, plus the keys whose value or baseline differs
// between its plates. Values are empty when the editor has no plates.
struct ProcessScopeView
{
    DynamicPrintConfig values;
    DynamicPrintConfig inherited;
    std::vector<std::string> mixed;
    std::vector<std::string> mixed_inherited;
};

// A plate's place in the cascade: its setup, native options and stage.
struct PlateProcessCascade
{
    PlatePrintSetup setup;
    DynamicPrintConfig options;
    std::string stage;
};

// A checked change to the project's process settings. Nothing changes until
// ProjectProcessSettings::apply() receives a ready edit.
class ProcessSettingsEdit
{
public:
    enum class Status {
        Ready,
        Unavailable,  // The target does not exist for this plate.
        Unresolvable, // A plate's settings cannot be resolved at all.
        Rejected,     // `plate` cannot take its new values; `key` and `error` name the first problem.
    };
    Status status {Status::Unavailable};
    int plate {-1};
    std::string key;
    std::string error;
    bool ready() const { return status == Status::Ready; }
    bool has_writes() const { return !m_writes.empty(); }

private:
    friend class ProjectProcessSettings;
    struct Write
    {
        int plate;
        PlatePrintSetup setup;
        DynamicPrintConfig options;
        bool changed;
    };
    ProcessSettingsScopes m_catalog;
    std::vector<Write> m_writes;
};

// A one-time edit of chosen plates. It shows and patches the plates as they
// were when it began, and applies only while they still are.
class ProcessSettingsBatch
{
public:
    std::vector<int> plates;
    DynamicPrintConfig draft; // Every chosen value becomes an explicit value of each plate.

private:
    friend class ProjectProcessSettings;
    std::vector<PlateProcessCascade> m_source;
    ProcessSettingsScopes m_catalog;
};

// The job a new plate's setup is derived from.
struct JobSetupSource
{
    enum class Kind {
        Copy,    // Another job of this project, added outside any stage.
        Import,  // A job from another project: its resolved values become its own.
        Printer, // A saved printer's defaults, captured once its plate is active.
        Replan,  // A planned job placed on `target`, moved to `printer` when set.
    };
    Kind kind {Kind::Copy};
    PlatePrintSetup setup;      // Copy, Import and Replan: the source job.
    DynamicPrintConfig options; // Import and Replan: its native plate options.
    PlatePrintSetup target;     // Replan: the receiving plate's current setup.
    std::optional<DynamicPrintConfig> printer;
};

// The project's process settings: each plate's fallback, explicit values and
// source, and the project's catalog of existing project/stage settings and
// named shared settings. Every write to a plate's process state goes through
// here. An edit is checked for every affected plate before anything changes,
// and is applied as a whole or not at all; the caller supplies its undo step.
class ProjectProcessSettings
{
public:
    explicit ProjectProcessSettings(ProcessSettingsPlates& plates) : m_plates(plates) {}

    const ProcessSettingsScopes& catalog() const { return m_catalog; }
    // The serialized catalog carried by the project's first saved plate; empty without one.
    std::string saved_catalog() const;
    // Reads a saved catalog, checking the stages it names and the links of `plates`.
    // Throws before anything changes when it cannot be restored.
    static ProcessSettingsScopes read_catalog(const std::string& saved, const std::vector<WorkspaceStage>& stages,
                                              const std::vector<const PlatePrintSetup*>& plates);
    void replace_catalog(ProcessSettingsScopes catalog = {}) { m_catalog = std::move(catalog); }
    void forget_stage(const std::string& id) { m_catalog.stages.erase(id); }

    // A plate's setup with its cascade, which an older setup derives from its
    // process preset and native options until the cascade is first written.
    PlatePrintSetup setup(int plate) const;
    // The values below the plate's own: its fallback and the settings it follows.
    DynamicPrintConfig inherited(int plate) const;
    // The layer supplying `key`, or with an empty key the plate's overall source.
    ProcessValueSource source_of(int plate, const std::string& key = {}) const;
    // The shared settings a linked plate follows; null otherwise.
    const SharedProcessSetup* linked(int plate) const;
    // Linking needs the printer profile and nozzles the shared settings were made with.
    bool can_link(int plate, const std::string& shared) const;
    bool can_share() const;
    size_t followers(const std::string& shared) const;
    // Whether the plate's settings still resolve when it belongs to `stage`.
    bool accepts_stage(int plate, const std::string& stage) const;

    // The Shared or Stage editor of `plate`; otherwise the existing project settings' editor.
    ProcessScopeView view(ProcessSettingsTarget target, int plate) const;
    ProcessScopeView view(const ProcessSettingsBatch& batch) const;
    // The values `target` of `plate` sets itself: Stage, Project or Shared.
    DynamicPrintConfig settings(ProcessSettingsTarget target, int plate) const;

    // Sets `key` of `target`, or without a value returns it to the inherited
    // value; an empty key returns every setting. A plate also drops its native
    // options for the returned settings.
    ProcessSettingsEdit prepare(ProcessSettingsTarget target, int plate, const std::string& key,
                                const ConfigOption* value) const;
    ProcessSettingsEdit prepare(const ProcessSettingsBatch& batch) const;
    DynamicPrintConfig copy_print_settings(int plate) const;
    ProcessSettingsEdit prepare_paste(int plate, const DynamicPrintConfig& copied) const;
    // Captures the plate's resolved settings as new named shared settings it follows.
    ProcessSettingsEdit prepare_share(int plate, const std::string& name) const;
    // Follows existing shared settings, keeping the plate's explicit values.
    ProcessSettingsEdit prepare_link(int plate, const std::string& shared) const;
    // Stops following shared or existing project/stage settings, keeping the plate's values.
    ProcessSettingsEdit prepare_detach(int plate) const;
    // Returns only this plate to its inherited values, leaving its cascade and
    // every other plate as they are.
    ProcessSettingsEdit prepare_reset(int plate) const;
    // Writes a ready edit and invalidates the plates whose values changed, then
    // runs `show`. An exception from `show` restores every plate and the
    // catalog, and the edit returns false.
    bool apply(ProcessSettingsEdit edit, const std::function<void()>& show = {});
    // While an edit is written, bundle changes are not the active plate's edits.
    bool writing() const { return m_writing; }
    // Resolves every plate again after stage membership changed; false, without
    // changes, when a plate cannot take its values.
    bool refresh();

    ProcessSettingsBatch begin_batch(const std::vector<int>& plates) const;
    bool batch_current(const ProcessSettingsBatch& batch) const;

    // The editing context stored `edited` for an initialized plate. An edited
    // value becomes an explicit plate value; a following plate drops one that
    // returns to its inherited value. Another printer or nozzle detaches a link.
    // With `preset`, the plate chose that process preset: it replaces only the
    // fallback, and the resolved config the bundle must show is returned with
    // any conflict it keeps as chosen.
    std::optional<PlateProcessEdit> record(int plate, const DynamicPrintConfig& edited,
                                           const DynamicPrintConfig* preset);
    // A native plate option that is also a process setting stays an explicit value.
    void record_option(int plate, const std::string& key, const ConfigOption* value);

    PlatePrintSetup derive(const JobSetupSource& source) const;

    template<class Archive> void serialize(Archive& ar) { ar(m_catalog); }

private:
    // Keeps resolved values and explicit pins when leaving an existing source.
    static void detach(PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage);
    // Derives a fallback from `preset`; values it lacks or that differ become explicit.
    static void initialize(PlateProcess& process, const DynamicPrintConfig& config, const DynamicPrintConfig& preset,
                           const DynamicPrintConfig& options);
    PlateProcessCascade cascade(int plate) const;
    std::vector<PlateProcessCascade> cascades() const;
    ProcessSettingsEdit resolve(std::vector<PlateProcessCascade> plates, ProcessSettingsScopes catalog) const;

    ProcessSettingsPlates& m_plates;
    ProcessSettingsScopes m_catalog;
    bool m_writing {false};
};

// What a plate's own print setting does when the plate moves to another printer.
enum class PrinterChangeRule {
    Keep,  // How the part should print: walls, infill, supports, brim, seams, layer height.
    Reset, // Tuned to a printer, nozzle or material: line widths, flow, speeds, compensation.
};

// One row for every setting a plate can keep as its own value. A setting without
// a row resets.
const std::vector<std::pair<std::string, PrinterChangeRule>>& printer_change_rules();

// What moving a plate to another printer would change. Reviewing changes nothing.
struct PrinterChangeReview
{
    std::vector<std::string> kept;  // Settings whose plate value stays on the new printer.
    std::vector<std::string> reset; // Settings that take the new printer's value.
    // What the kept values break on the new printer, by setting. Nothing is corrected.
    std::map<std::string, std::string> invalid;
    std::vector<size_t> filaments; // Filament slots the new printer cannot use.
    bool empty() const { return kept.empty() && reset.empty() && invalid.empty() && filaments.empty(); }
};

// Reviews moving a plate with the effective settings `plate` to `printer`: the new
// printer's settings with the process preset it would select. Imported values,
// preset values and edits follow the same rules; only values that differ from the
// new printer's are listed. The same printer profile and nozzles change nothing.
// `fits` answers whether the new printer can use a filament preset.
PrinterChangeReview review_printer_change(const DynamicPrintConfig& plate, const DynamicPrintConfig& printer,
                                          const std::function<bool(const std::string&)>& fits);

} // namespace Slic3r
