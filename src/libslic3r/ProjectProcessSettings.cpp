#include "ProjectProcessSettings.hpp"

#include "Config.hpp"
#include "Exception.hpp"
#include "I18N.hpp"

#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <exception>
#include <utility>

namespace Slic3r {

namespace {
constexpr size_t shared_capacity = 256;

[[noreturn]] void unsupported(const std::string& key)
{
    BOOST_LOG_TRIVIAL(error) << "Cannot restore project or stage print setting " << key;
    throw RuntimeError(_u8L("This project's print settings can't be restored by this version of Porca."));
}

std::string option_text(const DynamicPrintConfig& config, const char* key)
{
    const auto* option = config.option(key);
    return option ? option->serialize() : std::string{};
}

std::string preset_name(const DynamicPrintConfig& config)
{
    const auto* option = config.option<ConfigOptionString>("print_settings_id");
    return option ? option->value : std::string{};
}

bool compatible(const DynamicPrintConfig& config, const SharedProcessSetup& shared)
{
    return config.has("printer_settings_id") && config.has("nozzle_diameter") && !shared.printer.empty() &&
        option_text(config, "printer_settings_id") == shared.printer && option_text(config, "nozzle_diameter") == shared.nozzles;
}

// The plate's fallback and the settings its source supplies above it.
DynamicPrintConfig inherited_settings(const PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    const auto& process = setup.process;
    auto result = process.base();
    if (process.source() == ProcessSource::Linked) {
        const auto shared = catalog.shared.find(process.shared());
        if (shared == catalog.shared.end() || !compatible(setup.config, shared->second)) unsupported("shared printer");
        result.apply(shared->second.settings);
    } else if (process.source() == ProcessSource::Following) {
        result.apply(catalog.project);
        const auto found = catalog.stages.find(stage);
        if (found != catalog.stages.end()) result.apply(found->second);
    }
    return result;
}

DynamicPrintConfig resolved_settings(const PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    auto result = inherited_settings(setup, catalog, stage);
    result.apply(setup.process.overrides());
    return result;
}

// Brings a plate's config to its cascade values. Only values that change are
// written and checked, so a plate that already has its values reports no errors.
PlateProcessEdit resolve_plate(const PlateProcessCascade& plate, const ProcessSettingsScopes& catalog)
{
    const auto values = resolved_settings(plate.setup, catalog, plate.stage);
    DynamicPrintConfig changes;
    for (const auto& key : values.keys()) {
        const auto* current = plate.options.option(key);
        if (!current) current = plate.setup.config.option(key);
        if (!current || *current != *values.option(key)) changes.set_key_value(key, values.option(key)->clone());
    }
    auto result = prepare_plate_process_edit(plate.setup.config, plate.options, changes);
    // A plate keeping its values is not checked; an older conflict is not this edit's.
    if (changes.empty()) result.errors.clear();
    return result;
}

bool contains(const std::vector<std::string>& keys, const std::string& key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// A batch starts from the selected plates' actual effective values.
ProcessScopeView batch_view(const std::vector<PlateProcessCascade>& plates, const ProcessSettingsScopes& catalog,
                            const DynamicPrintConfig& draft)
{
    ProcessScopeView result;
    if (plates.empty()) return result;
    auto effective = [&](const PlateProcessCascade& plate) {
        auto config = plate.setup.config;
        config.apply(resolved_settings(plate.setup, catalog, plate.stage));
        config.apply(plate.options);
        return config;
    };
    result.inherited = effective(plates.front());
    for (size_t i = 1; i < plates.size(); ++i) {
        const auto other = effective(plates[i]);
        for (const auto& key : plate_process_edit_keys()) {
            const auto* first = result.inherited.option(key);
            const auto* value = other.option(key);
            if (first && (!value || *first != *value) && !contains(result.mixed_inherited, key))
                result.mixed_inherited.push_back(key);
        }
    }
    result.values = result.inherited;
    result.values.apply(draft);
    for (const auto& key : result.mixed_inherited) if (!draft.has(key)) result.mixed.push_back(key);
    return result;
}

// An existing project (empty `stage`) or stage editor.
ProcessScopeView scope_view(const std::vector<PlateProcessCascade>& plates, const ProcessSettingsScopes& catalog,
                            const std::string& stage)
{
    // The Project editor shows project defaults, not any stage's; its baseline is
    // each plate's preset. A Stage editor's baseline includes the project defaults.
    auto shown = catalog;
    auto parent = catalog;
    if (stage.empty()) {
        shown.stages.clear();
        parent = {};
    } else
        parent.stages.erase(stage);
    // Only the first plate's complete settings are shown; the others are compared.
    struct Member
    {
        const DynamicPrintConfig* config;
        DynamicPrintConfig values;
        DynamicPrintConfig inherited;
    };
    std::vector<Member> members;
    for (const auto& plate : plates)
        if (stage.empty() || plate.stage == stage)
            members.push_back({&plate.setup.config, inherited_settings(plate.setup, shown, stage),
                               inherited_settings(plate.setup, parent, stage)});
    ProcessScopeView result;
    if (members.empty()) return result;
    auto mixed = [&members](bool baseline) {
        // A setting outside a plate's cascade keeps the plate's configured value.
        auto option = [baseline](const Member& member, const std::string& key) {
            const auto* value = (baseline ? member.inherited : member.values).option(key);
            return value ? value : member.config->option(key);
        };
        std::vector<std::string> keys;
        for (const auto& key : plate_process_edit_keys()) {
            const auto* first = option(members.front(), key);
            if (first && std::any_of(members.begin(), members.end(), [&](const Member& member) {
                const auto* value = option(member, key);
                return !value || *value != *first;
            })) keys.push_back(key);
        }
        return keys;
    };
    result.mixed = mixed(false);
    result.mixed_inherited = mixed(true);
    result.values = *members.front().config;
    result.values.apply(members.front().values);
    result.inherited = *members.front().config;
    result.inherited.apply(members.front().inherited);
    return result;
}

void reject(ProcessSettingsEdit& edit, int plate, const PlateProcessEdit& resolved)
{
    edit.status = ProcessSettingsEdit::Status::Rejected;
    edit.plate = plate;
    edit.key = resolved.errors.begin()->first;
    edit.error = resolved.errors.begin()->second;
}
} // namespace

void ProjectProcessSettings::detach(PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    auto& process = setup.process;
    const auto values = resolved_settings(setup, catalog, stage);
    for (const auto& key : values.keys()) {
        const auto* base = process.m_base.option(key);
        if (!base || *base != *values.option(key) || process.m_overrides.has(key))
            process.m_overrides.set_key_value(key, values.option(key)->clone());
    }
    process.m_source = ProcessSource::Independent;
    process.m_shared.clear();
}

void ProjectProcessSettings::initialize(PlateProcess& process, const DynamicPrintConfig& config,
                                        const DynamicPrintConfig& preset, const DynamicPrintConfig& options)
{
    if (process.initialized()) return;
    for (const auto& key : plate_process_edit_keys()) {
        const auto* current = options.option(key);
        if (!current) current = config.option(key);
        if (!current) continue;
        const auto* base = preset.option(key);
        process.m_base.set_key_value(key, (base ? base : current)->clone());
        // Missing presets cannot establish which old values were intentional edits.
        if (!base || options.has(key) || *base != *current)
            process.m_overrides.set_key_value(key, current->clone());
    }
}

std::string ProjectProcessSettings::saved_catalog() const
{
    return m_catalog.empty() ? std::string{} : m_catalog.serialize();
}

ProcessSettingsScopes ProjectProcessSettings::read_catalog(const std::string& saved, const std::vector<WorkspaceStage>& stages,
                                                           const std::vector<const PlatePrintSetup*>& plates)
{
    auto catalog = ProcessSettingsScopes::deserialize(saved);
    for (const auto& entry : catalog.stages)
        if (std::none_of(stages.begin(), stages.end(), [&](const auto& stage) { return stage.id == entry.first; })) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": print settings belong to missing stage " << entry.first;
            throw RuntimeError(_u8L("This project's print settings are damaged and can't be opened."));
        }
    for (const auto* plate : plates)
        if (plate->process.source() == ProcessSource::Linked) inherited_settings(*plate, catalog, {});
    return catalog;
}

PlateProcessCascade ProjectProcessSettings::cascade(int plate) const
{
    PlateProcessCascade result{m_plates.plate_setup(plate), m_plates.plate_options(plate), m_plates.plate_stage(plate)};
    auto& setup = result.setup;
    if (setup.empty() || setup.process.initialized()) return result;
    const auto* preset = m_plates.process_preset(preset_name(setup.config));
    initialize(setup.process, setup.config, preset ? *preset : DynamicPrintConfig{}, result.options);
    // Without existing project or stage settings, there is nothing to follow.
    if (m_catalog.project.empty() && m_catalog.stages.empty()) setup.process.m_source = ProcessSource::Independent;
    return result;
}

std::vector<PlateProcessCascade> ProjectProcessSettings::cascades() const
{
    std::vector<PlateProcessCascade> result;
    for (int i = 0; i < m_plates.plate_count(); ++i) result.push_back(cascade(i));
    return result;
}

PlatePrintSetup ProjectProcessSettings::setup(int plate) const { return cascade(plate).setup; }

DynamicPrintConfig ProjectProcessSettings::inherited(int plate) const
{
    const auto plate_cascade = cascade(plate);
    return inherited_settings(plate_cascade.setup, m_catalog, plate_cascade.stage);
}

ProcessValueSource ProjectProcessSettings::source_of(int plate, const std::string& key) const
{
    const auto& process = m_plates.plate_setup(plate).process;
    if (process.source() == ProcessSource::Linked) {
        const auto shared = m_catalog.shared.find(process.shared());
        if (shared != m_catalog.shared.end() && (key.empty() || shared->second.settings.has(key)))
            return {ProcessValueSource::Layer::Shared, shared->second.name};
    } else if (process.source() == ProcessSource::Following) {
        const auto& stage = m_plates.plate_stage(plate);
        const auto found = m_catalog.stages.find(stage);
        if (key.empty()) {
            if (!m_catalog.project.empty() || found != m_catalog.stages.end()) return {ProcessValueSource::Layer::Project, {}};
        } else if (found != m_catalog.stages.end() && found->second.has(key))
            return {ProcessValueSource::Layer::Stage, stage};
        else if (m_catalog.project.has(key))
            return {ProcessValueSource::Layer::Project, {}};
    }
    return {};
}

const SharedProcessSetup* ProjectProcessSettings::linked(int plate) const
{
    const auto& process = m_plates.plate_setup(plate).process;
    const auto found = m_catalog.shared.find(process.shared());
    return process.source() == ProcessSource::Linked && found != m_catalog.shared.end() ? &found->second : nullptr;
}

bool ProjectProcessSettings::can_link(int plate, const std::string& shared) const
{
    const auto found = m_catalog.shared.find(shared);
    return found != m_catalog.shared.end() && compatible(m_plates.plate_setup(plate).config, found->second);
}

bool ProjectProcessSettings::can_share() const { return m_catalog.shared.size() < shared_capacity; }

size_t ProjectProcessSettings::followers(const std::string& shared) const
{
    size_t count = 0;
    for (int i = 0; i < m_plates.plate_count(); ++i)
        if (m_plates.plate_setup(i).process.shared() == shared) ++count;
    return count;
}

bool ProjectProcessSettings::accepts_stage(int plate, const std::string& stage) const
{
    if (m_catalog.project.empty() && m_catalog.stages.empty()) return true;
    auto moved = cascade(plate);
    moved.stage = stage;
    return resolve_plate(moved, m_catalog).errors.empty();
}

ProcessScopeView ProjectProcessSettings::view(ProcessSettingsTarget target, int plate) const
{
    if (target == ProcessSettingsTarget::Shared) {
        const auto* shared = linked(plate);
        if (!shared) return {};
        const auto setup = this->setup(plate);
        ProcessScopeView view;
        view.inherited = setup.config;
        view.inherited.apply(setup.process.base());
        view.values = view.inherited;
        view.values.apply(shared->settings);
        return view;
    }
    auto plates = cascades();
    // The editors compare inherited values; a plate's native options are its own.
    for (auto& entry : plates) entry.options.clear();
    return scope_view(plates, m_catalog, target == ProcessSettingsTarget::Stage ? m_plates.plate_stage(plate) : std::string{});
}

ProcessScopeView ProjectProcessSettings::view(const ProcessSettingsBatch& batch) const
{
    return batch_view(batch.m_source, batch.m_catalog, batch.draft);
}

DynamicPrintConfig ProjectProcessSettings::settings(ProcessSettingsTarget target, int plate) const
{
    switch (target) {
    case ProcessSettingsTarget::Plate: break;
    case ProcessSettingsTarget::Project: return m_catalog.project;
    case ProcessSettingsTarget::Shared: {
        const auto* shared = linked(plate);
        return shared ? shared->settings : DynamicPrintConfig{};
    }
    case ProcessSettingsTarget::Stage: {
        const auto stage = m_catalog.stages.find(m_plates.plate_stage(plate));
        return stage == m_catalog.stages.end() ? DynamicPrintConfig{} : stage->second;
    }
    }
    return {};
}

ProcessSettingsEdit ProjectProcessSettings::resolve(std::vector<PlateProcessCascade> plates, ProcessSettingsScopes catalog) const
{
    ProcessSettingsEdit edit;
    for (int i = 0; i < int(plates.size()); ++i) {
        auto resolved = resolve_plate(plates[i], catalog);
        if (!resolved.errors.empty()) {
            reject(edit, i, resolved);
            return edit;
        }
        // Clearing a native plate value changes the plate even when its config already matches.
        const bool changed = resolved.changed || !(resolved.overrides == m_plates.plate_options(i));
        plates[i].setup.config = std::move(resolved.config);
        edit.m_writes.push_back({i, std::move(plates[i].setup), std::move(resolved.overrides), changed});
    }
    edit.status = ProcessSettingsEdit::Status::Ready;
    edit.m_catalog = std::move(catalog);
    return edit;
}

ProcessSettingsEdit ProjectProcessSettings::prepare(ProcessSettingsTarget target, int plate, const std::string& key,
                                                    const ConfigOption* value) const
{
    try {
        auto plates = cascades();
        auto catalog = m_catalog;
        auto& current = plates.at(plate);
        if (target == ProcessSettingsTarget::Stage && current.stage.empty()) return {};
        if (target == ProcessSettingsTarget::Shared && !linked(plate)) return {};
        auto& patch = target == ProcessSettingsTarget::Project ? catalog.project :
            target == ProcessSettingsTarget::Stage ? catalog.stages[current.stage] :
            target == ProcessSettingsTarget::Shared ? catalog.shared.at(current.setup.process.shared()).settings :
            current.setup.process.m_overrides;
        if (key.empty()) patch.clear();
        else if (value) patch.set_key_value(key, value->clone());
        else patch.erase(key);
        if (target == ProcessSettingsTarget::Plate && !value) {
            if (key.empty()) for (const auto& option : plate_process_edit_keys()) current.options.erase(option);
            else current.options.erase(key);
        }
        return resolve(std::move(plates), std::move(catalog));
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare(const ProcessSettingsBatch& batch) const
{
    try {
        auto plates = cascades();
        // Every chosen value is an explicit plate choice, including a value equal
        // to today's shared value. Future shared edits must not undo a batch edit.
        for (int i : batch.plates) plates.at(i).setup.process.m_overrides.apply(batch.draft);
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_share(int plate, const std::string& name) const
{
    try {
        auto plates = cascades();
        auto catalog = m_catalog;
        auto& setup = plates.at(plate).setup;
        SharedProcessSetup shared{name, option_text(setup.config, "printer_settings_id"),
                                  option_text(setup.config, "nozzle_diameter"), option_text(setup.config, "print_settings_id"),
                                  resolved_settings(setup, catalog, plates[plate].stage)};
        if (!compatible(setup.config, shared)) unsupported("shared printer");
        const auto id = boost::uuids::to_string(boost::uuids::random_generator()());
        catalog.shared.emplace(id, std::move(shared));
        setup.process.m_source = ProcessSource::Linked;
        setup.process.m_shared = id;
        setup.process.m_overrides.clear();
        return resolve(std::move(plates), std::move(catalog));
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_link(int plate, const std::string& shared) const
{
    if (!can_link(plate, shared)) return {};
    try {
        auto plates = cascades();
        auto& current = plates.at(plate);
        // Converting old project/stage following is explicit and preserves its values.
        if (current.setup.process.source() == ProcessSource::Following) detach(current.setup, m_catalog, current.stage);
        current.setup.process.m_source = ProcessSource::Linked;
        current.setup.process.m_shared = shared;
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_detach(int plate) const
{
    try {
        auto plates = cascades();
        auto& current = plates.at(plate);
        detach(current.setup, m_catalog, current.stage);
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_reset(int plate) const
{
    ProcessSettingsEdit edit;
    try {
        auto checked = cascade(plate);
        checked.setup.process.m_overrides.clear();
        for (const auto& key : plate_process_edit_keys()) checked.options.erase(key);
        auto resolved = resolve_plate(checked, m_catalog);
        if (!resolved.errors.empty()) {
            reject(edit, plate, resolved);
            return edit;
        }
        // The stored setup keeps its own cascade state: an older setup stays uninitialized.
        auto setup = m_plates.plate_setup(plate);
        setup.process.m_overrides.clear();
        setup.config.apply(inherited_settings(checked.setup, m_catalog, checked.stage));
        const bool changed = resolved.changed || !(checked.options == m_plates.plate_options(plate));
        edit.m_writes.push_back({plate, std::move(setup), std::move(checked.options), changed});
        edit.m_catalog = m_catalog;
        edit.status = ProcessSettingsEdit::Status::Ready;
    } catch (const std::exception&) {
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
    }
    return edit;
}

bool ProjectProcessSettings::apply(ProcessSettingsEdit edit, const std::function<void()>& show)
{
    if (!edit.ready() || m_writing) return false;
    std::vector<ProcessSettingsEdit::Write> previous;
    for (const auto& write : edit.m_writes)
        previous.push_back({write.plate, m_plates.plate_setup(write.plate), m_plates.plate_options(write.plate), false});
    auto previous_catalog = m_catalog;
    struct Writing
    {
        bool& flag;
        explicit Writing(bool& flag) : flag(flag) { flag = true; }
        ~Writing() { flag = false; }
    };
    try {
        Writing writing(m_writing);
        m_catalog = std::move(edit.m_catalog);
        for (auto& write : edit.m_writes) {
            m_plates.plate_setup(write.plate) = std::move(write.setup);
            m_plates.plate_options(write.plate) = std::move(write.options);
            if (write.changed) m_plates.invalidate_plate(write.plate);
        }
        if (show) show();
    } catch (const std::exception&) {
        m_catalog = std::move(previous_catalog);
        for (auto& write : previous) {
            m_plates.plate_setup(write.plate) = std::move(write.setup);
            m_plates.plate_options(write.plate) = std::move(write.options);
        }
        return false;
    }
    return true;
}

bool ProjectProcessSettings::refresh()
{
    if (m_catalog.empty()) return true;
    // Unlike an edit, membership has already changed: resolution errors propagate.
    auto edit = resolve(cascades(), m_catalog);
    return edit.ready() && apply(std::move(edit));
}

ProcessSettingsBatch ProjectProcessSettings::begin_batch(const std::vector<int>& plates) const
{
    ProcessSettingsBatch batch;
    for (int index : plates) {
        if (index < 0 || index >= m_plates.plate_count()) continue;
        batch.plates.push_back(index);
        batch.m_source.push_back(cascade(index));
    }
    batch.m_catalog = m_catalog;
    return batch;
}

bool ProjectProcessSettings::batch_current(const ProcessSettingsBatch& batch) const
{
    if (m_catalog.serialize() != batch.m_catalog.serialize()) return false;
    for (size_t n = 0; n < batch.plates.size(); ++n) {
        const int i = batch.plates[n];
        if (i >= m_plates.plate_count()) return false;
        const auto& source = batch.m_source[n];
        if (setup(i).serialize() != source.setup.serialize() || !(m_plates.plate_options(i) == source.options) ||
            m_plates.plate_stage(i) != source.stage)
            return false;
    }
    return true;
}

std::optional<PlateProcessEdit> ProjectProcessSettings::record(int plate, const DynamicPrintConfig& edited,
                                                               const DynamicPrintConfig* preset)
{
    auto& setup = m_plates.plate_setup(plate);
    auto& process = setup.process;
    if (!process.initialized()) return std::nullopt;
    const auto& stage = m_plates.plate_stage(plate);
    if (process.m_source == ProcessSource::Linked) {
        const auto shared = m_catalog.shared.find(process.m_shared);
        if (shared == m_catalog.shared.end() || !compatible(edited, shared->second)) detach(setup, m_catalog, stage);
    }
    if (!preset) {
        const auto parent = inherited_settings(setup, m_catalog, stage);
        for (const auto& key : plate_process_edit_keys()) {
            const auto* next = edited.option(key);
            const auto* old = setup.config.option(key);
            if (!next || !old || *next == *old) continue;
            if (process.m_source == ProcessSource::Following && parent.has(key) && *next == *parent.option(key))
                process.m_overrides.erase(key);
            else
                process.m_overrides.set_key_value(key, next->clone());
        }
        return std::nullopt;
    }
    // A preset switch loads raw preset values, which are not edits. Replace only
    // the plate's fallback and show the values its cascade resolves to.
    if (process.m_source == ProcessSource::Linked) detach(setup, m_catalog, stage);
    for (const auto& key : plate_process_edit_keys())
        if (const auto* value = preset->option(key)) process.m_base.set_key_value(key, value->clone());
    PlateProcessCascade switched{setup, m_plates.plate_options(plate), stage};
    switched.setup.config = edited;
    auto resolved = resolve_plate(switched, m_catalog);
    m_plates.plate_options(plate) = std::move(resolved.overrides);
    resolved.overrides.clear();
    return resolved;
}

void ProjectProcessSettings::record_option(int plate, const std::string& key, const ConfigOption* value)
{
    auto& process = m_plates.plate_setup(plate).process;
    if (!process.initialized() || !contains(plate_process_edit_keys(), key)) return;
    if (value) process.m_overrides.set_key_value(key, value->clone());
    else process.m_overrides.erase(key);
}

PlatePrintSetup ProjectProcessSettings::derive(const JobSetupSource& source) const
{
    using Kind = JobSetupSource::Kind;
    switch (source.kind) {
    case Kind::Printer: {
        PlatePrintSetup setup;
        setup.process.m_source = ProcessSource::Independent;
        return setup;
    }
    case Kind::Copy: {
        // A new plate has no stage, so it takes the values its source resolves to outside one.
        auto setup = source.setup;
        if (setup.process.initialized()) {
            const auto resolved = prepare_plate_process_edit(setup.config, {}, resolved_settings(setup, m_catalog, {}));
            if (resolved.errors.empty()) setup.config = resolved.config;
            else setup.process.m_overrides.apply_only(setup.config, plate_process_edit_keys());
        }
        return setup;
    }
    case Kind::Import: {
        // Imported jobs keep their resolved intent rather than adopting this
        // project's defaults through foreign inheritance links.
        auto setup = source.setup;
        if (setup.empty()) return setup;
        auto& process = setup.process;
        initialize(process, setup.config, {}, source.options);
        process.m_overrides.apply_only(setup.config, plate_process_edit_keys());
        process.m_overrides.apply(source.options);
        for (const auto& key : process.m_overrides.keys())
            if (!contains(plate_process_edit_keys(), key)) process.m_overrides.erase(key);
        process.m_source = ProcessSource::Independent;
        process.m_shared.clear();
        return setup;
    }
    case Kind::Replan: {
        // A job keeps its own cascade and plate overrides. One moved to another
        // printer takes that printer's resolved settings: its cascade stays when
        // the process preset stayed, and otherwise starts from the new process
        // preset so only real differences become plate edits.
        auto setup = source.target;
        setup.config = source.printer ? *source.printer : source.setup.config;
        auto& process = setup.process;
        if (!source.printer || preset_name(*source.printer) == preset_name(source.setup.config)) {
            process.m_base = source.setup.process.base();
            process.m_overrides = source.setup.process.overrides();
        } else {
            process.m_base.clear();
            process.m_overrides.clear();
            const auto* preset = m_plates.process_preset(preset_name(setup.config));
            initialize(process, setup.config, preset ? *preset : DynamicPrintConfig{}, source.options);
        }
        return setup;
    }
    }
    return source.setup;
}

} // namespace Slic3r
