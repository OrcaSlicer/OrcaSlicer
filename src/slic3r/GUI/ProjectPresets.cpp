#include "ProjectPresets.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Operations/PresetOps.hpp"
#include "Plater.hpp"
#include "Tab.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/Label.hpp"
#include "wxExtensions.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/miniz_extension.hpp"

#include <algorithm>
#include <cstddef>
#include <exception>
#include <memory>
#include <miniz.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <boost/log/trivial.hpp>

#include <wx/colour.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/window.h>

namespace Slic3r::GUI {
namespace {

std::string shown_name(const Preset& preset) { return preset.alias.empty() ? preset.name : preset.alias; }

std::string first_string(const Preset& preset, const char* key)
{
    const auto* opt = preset.config.option<ConfigOptionStrings>(key);
    return opt == nullptr || opt->values.empty() ? std::string() : opt->values.front();
}

// The name a filament has for every printer: "Generic PLA" of "Generic PLA @System".
std::string filament_alias(const PresetCollection& filaments, const std::string& name)
{
    if (const Preset* preset = filaments.find_preset(name); preset != nullptr && !preset->alias.empty())
        return preset->alias;
    return name.substr(0, name.find(" @"));
}

bool is_selectable(const Preset& preset)
{
    return preset.is_visible && !preset.is_default && !preset.is_external && !preset.is_project_embedded;
}

std::vector<const Preset*> user_first(std::vector<const Preset*> presets)
{
    std::stable_partition(presets.begin(), presets.end(), [](const Preset* preset) { return !preset->is_system; });
    return presets;
}

bool contains(const std::vector<const Preset*>& presets, const std::string& name)
{
    return std::any_of(presets.begin(), presets.end(), [&name](const Preset* preset) { return preset->name == name; });
}

std::string suggest_printer(const PresetBundle& bundle)
{
    const std::vector<const Preset*> printers = selectable_printers(bundle);
    if (contains(printers, bundle.printers.get_selected_preset().name))
        return bundle.printers.get_selected_preset().name;
    if (const Preset* parent = bundle.printers.get_selected_preset_parent(); parent != nullptr && contains(printers, parent->name))
        return parent->name;
    return printers.empty() ? std::string() : printers.front()->name;
}

std::string suggest_process(const PresetBundle& bundle, AppConfig& config, const Preset& printer)
{
    const std::vector<const Preset*> processes = selectable_presets(bundle.prints, bundle, printer);
    const auto*                      preferred = printer.config.option<ConfigOptionString>("default_print_profile");
    for (const std::string& name : {bundle.prints.get_selected_preset().name, config.get_printer_setting(printer.name, PRESET_PRINT_NAME),
                                    preferred == nullptr ? std::string() : preferred->value})
        if (contains(processes, name))
            return name;
    return processes.empty() ? std::string() : processes.front()->name;
}

std::string suggest_filament(const PresetBundle& bundle, const std::vector<const Preset*>& filaments, const ProjectPresetNames::Filament& slot)
{
    if (contains(filaments, slot.name))
        return slot.name;
    const std::string alias = filament_alias(bundle.filaments, slot.name);
    for (const Preset* preset : filaments)
        if (shown_name(*preset) == alias)
            return preset->name;
    for (const std::string& current : bundle.filament_presets)
        if (const Preset* preset = bundle.filaments.find_preset(current);
            preset != nullptr && contains(filaments, current) && first_string(*preset, "filament_type") == slot.type)
            return current;
    for (const Preset* preset : filaments)
        if (first_string(*preset, "filament_type") == slot.type)
            return preset->name;
    return filaments.empty() ? std::string() : filaments.front()->name;
}

// Makes the changes of a project's preset count as unsaved where its parent is not installed to compare with.
class OfferedChanges
{
public:
    OfferedChanges(PresetCollection& presets, const std::vector<std::string>& changes, const std::string& target_name) : m_presets(presets)
    {
        const Preset* target = presets.find_preset(target_name, false, true);
        Preset&       saved  = presets.get_selected_preset();
        if (target == nullptr || !saved.is_external || changes.empty())
            return;
        m_name   = saved.name;
        m_config = saved.config;
        for (const std::string& key : changes) {
            const ConfigOption* project_value = saved.config.option(key);
            const ConfigOption* target_value  = target->config.option(key);
            if (project_value == nullptr || target_value == nullptr)
                continue;
            std::unique_ptr<ConfigOption> value(target_value->clone());
            // A nozzle variant the target lacks is compared with its first one.
            if (auto* values = dynamic_cast<ConfigOptionVectorBase*>(value.get()); values != nullptr && !values->empty())
                values->resize(static_cast<const ConfigOptionVectorBase*>(project_value)->size());
            saved.config.set_key_value(key, value.release());
        }
        presets.update_dirty();
    }
    ~OfferedChanges()
    {
        if (Preset* preset = m_name.empty() ? nullptr : m_presets.find_preset(m_name, false, true); preset != nullptr)
            preset->config = m_config;
    }
    OfferedChanges(const OfferedChanges&)            = delete;
    OfferedChanges& operator=(const OfferedChanges&) = delete;

private:
    PresetCollection&  m_presets;
    std::string        m_name;
    DynamicPrintConfig m_config;
};

} // namespace

std::optional<ProjectPresetNames> read_project_preset_names(const std::string& path)
{
    mz_zip_archive archive;
    mz_zip_zero_struct(&archive);
    if (!open_zip_reader(&archive, path))
        return std::nullopt;
    std::string text;
    {
        ScopeGuard close_archive([&archive]() { close_zip_reader(&archive); });
        size_t     size = 0;
        void*      data = mz_zip_reader_extract_file_to_heap(&archive, "Metadata/project_settings.config", &size, 0);
        if (data == nullptr)
            return std::nullopt;
        text.assign(static_cast<const char*>(data), size);
        mz_free(data);
    }
    try {
        const nlohmann::json settings = nlohmann::json::parse(text);
        const auto           list     = [&settings](const char* key) { return settings.value(key, std::vector<std::string>()); };
        const auto           at       = [](const std::vector<std::string>& values, size_t idx) { return idx < values.size() ? values[idx] : std::string(); };

        ProjectPresetNames names;
        names.printer = settings.value("printer_settings_id", std::string());
        names.process = settings.value("print_settings_id", std::string());
        // The process first, then a filament per slot.
        const std::vector<std::string> changes = list("different_settings_to_system");
        unescape_strings_cstyle(at(changes, 0), names.process_changes);
        unescape_strings_cstyle(at(changes, 1), names.filament_changes);
        const std::vector<std::string> filaments = list("filament_settings_id"), types = list("filament_type"),
                                       colors = list("filament_colour"), mixed = list("filament_is_mixed");
        for (size_t idx = 0; idx < std::max(filaments.size(), colors.size()); ++idx)
            names.filaments.push_back({at(filaments, idx), at(types, idx), at(colors, idx), at(mixed, idx) == "1"});
        if (names.printer.empty() || names.filaments.empty())
            return std::nullopt;
        return names;
    } catch (const std::exception& err) {
        BOOST_LOG_TRIVIAL(warning) << __FUNCTION__ << ": " << err.what();
        return std::nullopt;
    }
}

std::vector<const Preset*> selectable_printers(const PresetBundle& bundle)
{
    std::vector<const Preset*> printers;
    for (const Preset& preset : bundle.printers.get_presets())
        if (is_selectable(preset) && preset.printer_technology() == ptFFF)
            printers.push_back(&preset);
    return user_first(std::move(printers));
}

std::vector<const Preset*> selectable_presets(const PresetCollection& presets, const PresetBundle& bundle, const Preset& printer)
{
    const PresetWithVendorProfile printer_with_vendor = bundle.printers.get_preset_with_vendor_profile(printer);
    std::vector<const Preset*>    compatible;
    for (const Preset& preset : presets.get_presets())
        if (is_selectable(preset) && is_compatible_with_printer(presets.get_preset_with_vendor_profile(preset), printer_with_vendor))
            compatible.push_back(&preset);
    return user_first(std::move(compatible));
}

ProjectPresetSelection suggest_project_presets(const PresetBundle& bundle, AppConfig& config, const ProjectPresetNames& project,
                                               const std::string& printer)
{
    ProjectPresetSelection selection;
    selection.printer    = printer.empty() ? suggest_printer(bundle) : printer;
    const Preset* preset = bundle.printers.find_preset(selection.printer);
    if (preset == nullptr)
        return selection;
    selection.process = suggest_process(bundle, config, *preset);
    const std::vector<const Preset*> filaments = selectable_presets(bundle.filaments, bundle, *preset);
    for (const ProjectPresetNames::Filament& slot : project.filaments)
        selection.filaments.push_back(slot.mixed ? std::string() : suggest_filament(bundle, filaments, slot));
    return selection;
}

void use_project_presets(const ProjectPresetNames& project, const ProjectPresetSelection& selection)
{
    PresetBundle& bundle = *wxGetApp().preset_bundle;
    if (bundle.printers.find_preset(selection.printer) == nullptr || bundle.prints.find_preset(selection.process) == nullptr)
        return;

    const OfferedChanges process_changes(bundle.prints, project.process_changes, selection.process);
    const OfferedChanges filament_changes(bundle.filaments, project.filament_changes, selection.filaments.empty() ? std::string() : selection.filaments.front());

    // Switching the printer keeps the filaments and takes the process remembered for it.
    bundle.printers.discard_current_changes();
    for (size_t idx = 0; idx < std::min(selection.filaments.size(), bundle.filament_presets.size()); ++idx)
        if (!selection.filaments[idx].empty())
            bundle.filament_presets[idx] = selection.filaments[idx];
    wxGetApp().app_config->set_printer_setting(selection.printer, PRESET_PRINT_NAME, selection.process);
    using namespace Ops;
    // The question closed without an answer transfers nothing.
    if (!select_preset({PresetKind::Printer, selection.printer, PresetChanges::Ask}))
        select_preset({PresetKind::Printer, selection.printer, PresetChanges::Discard});
    // With remember_printer_config off, it takes the printer's default process.
    if (bundle.prints.get_selected_preset_name() != selection.process)
        select_preset({PresetKind::Process, selection.process, PresetChanges::Transfer});
}

ProjectPresetsPanel::ProjectPresetsPanel(wxWindow* parent, const ProjectPresetNames& project)
    : wxScrolledWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxTAB_TRAVERSAL), m_project(project)
{
    SetBackgroundColour(parent->GetBackgroundColour());
    SetScrollRate(0, FromDIP(10));

    auto* grid = new wxFlexGridSizer(3, FromDIP(6), FromDIP(12));
    grid->AddGrowableCol(2, 1);
    const auto add_text = [this, grid](const wxString& text, const wxFont& font, int width = -1) {
        auto* label = new wxStaticText(this, wxID_ANY, text, wxDefaultPosition, wxDefaultSize, width < 0 ? 0 : wxST_ELLIPSIZE_END);
        label->SetFont(font);
        label->SetForegroundColour(wxColour("#363636"));
        if (width > 0) {
            label->SetMinSize(wxSize(FromDIP(width), -1));
            label->SetMaxSize(wxSize(FromDIP(width), -1));
            label->SetToolTip(text);
        }
        grid->Add(label, 0, wxALIGN_CENTER_VERTICAL);
    };
    const auto add_choice = [this, grid](Choice& choice) {
        choice.combo = new ::ComboBox(this, wxID_ANY, "", wxDefaultPosition, wxSize(FromDIP(260), -1), 0, nullptr, wxCB_READONLY);
        grid->Add(choice.combo, 1, wxEXPAND);
    };
    constexpr int project_width = 240;

    grid->AddSpacer(0);
    add_text(_L("Project preset"), Label::Head_14);
    add_text(_L("Replace with"), Label::Head_14);
    add_text(_L("Printer"), Label::Body_14);
    add_text(from_u8(project.printer), Label::Body_14, project_width);
    add_choice(m_printer);
    add_text(_L("Process"), Label::Body_14);
    add_text(from_u8(project.process), Label::Body_14, project_width);
    add_choice(m_process);
    m_filaments.resize(project.filaments.size());
    for (size_t idx = 0; idx < project.filaments.size(); ++idx) {
        if (project.filaments[idx].mixed)
            continue;
        auto* swatch = new wxStaticBitmap(this, wxID_ANY, wxNullBitmap);
        m_swatches.push_back(swatch);
        grid->Add(swatch, 0, wxALIGN_CENTER_VERTICAL);
        add_text(from_u8(project.filaments[idx].name), Label::Body_14, project_width);
        add_choice(m_filaments[idx]);
    }
    SetSizer(grid);

    const ProjectPresetSelection suggested = suggest_project_presets(*wxGetApp().preset_bundle, *wxGetApp().app_config, m_project);
    fill(m_printer, selectable_printers(*wxGetApp().preset_bundle), suggested.printer);
    update_for_printer(suggested.printer);
    m_printer.combo->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& event) {
        update_for_printer(selected(m_printer));
        event.Skip();
    });
    rescale();
}

void ProjectPresetsPanel::fill(Choice& choice, const std::vector<const Preset*>& presets, const std::string& selected)
{
    choice.combo->Clear();
    choice.names.clear();
    for (const Preset* preset : presets) {
        choice.combo->Append(from_u8(shown_name(*preset)));
        choice.names.push_back(preset->name);
    }
    const auto it = std::find(choice.names.begin(), choice.names.end(), selected);
    if (it != choice.names.end())
        choice.combo->SetSelection(int(it - choice.names.begin()));
}

void ProjectPresetsPanel::update_for_printer(const std::string& printer)
{
    const PresetBundle& bundle = *wxGetApp().preset_bundle;
    const Preset*       preset = bundle.printers.find_preset(printer);
    if (preset == nullptr)
        return;
    const ProjectPresetSelection suggested = suggest_project_presets(bundle, *wxGetApp().app_config, m_project, printer);
    fill(m_process, selectable_presets(bundle.prints, bundle, *preset), suggested.process);
    const std::vector<const Preset*> filaments = selectable_presets(bundle.filaments, bundle, *preset);
    for (size_t idx = 0; idx < m_filaments.size(); ++idx)
        if (m_filaments[idx].combo != nullptr)
            fill(m_filaments[idx], filaments, suggested.filaments[idx]);
}

std::string ProjectPresetsPanel::selected(const Choice& choice) const
{
    const int idx = choice.combo == nullptr ? -1 : choice.combo->GetSelection();
    return idx < 0 || size_t(idx) >= choice.names.size() ? std::string() : choice.names[idx];
}

ProjectPresetSelection ProjectPresetsPanel::selection() const
{
    ProjectPresetSelection selection{selected(m_printer), selected(m_process), {}};
    for (const Choice& choice : m_filaments)
        selection.filaments.push_back(selected(choice));
    return selection;
}

void ProjectPresetsPanel::rescale()
{
    size_t swatch = 0;
    for (size_t idx = 0; idx < m_project.filaments.size(); ++idx)
        if (m_filaments[idx].combo != nullptr) {
            const std::string& color = m_project.filaments[idx].color;
            if (const wxBitmap* icon = get_extruder_color_icon(color.empty() ? "#FFFFFF" : color, std::to_string(idx + 1), FromDIP(20), FromDIP(20)))
                m_swatches[swatch]->SetBitmap(*icon);
            ++swatch;
            m_filaments[idx].combo->Rescale();
        }
    m_printer.combo->Rescale();
    m_process.combo->Rescale();
    fit_height();
}

void ProjectPresetsPanel::fit_height()
{
    const wxSize size = GetSizer()->CalcMin();
    SetMinSize(wxSize(size.x + FromDIP(20), std::min(size.y, FromDIP(360))));
    FitInside();
}

} // namespace Slic3r::GUI
