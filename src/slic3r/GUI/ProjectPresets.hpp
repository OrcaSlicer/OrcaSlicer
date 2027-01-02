#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include <wx/scrolwin.h>

class ComboBox;
class wxStaticBitmap;
class wxWindow;

namespace Slic3r {

class AppConfig;
class Preset;
class PresetBundle;
class PresetCollection;

namespace GUI {

// The presets a 3MF project was saved with.
struct ProjectPresetNames
{
    struct Filament
    {
        std::string name;
        std::string type;
        std::string color;
        bool        mixed = false; // made of other slots, without a preset of its own
    };
    std::string              printer;
    std::string              process;
    std::vector<Filament>    filaments; // one per slot
    // The settings that differ from the system presets, for the process and the first filament.
    std::vector<std::string> process_changes;
    std::vector<std::string> filament_changes;
};

// The presets to open a project with in place of its own.
struct ProjectPresetSelection
{
    std::string              printer;
    std::string              process;
    std::vector<std::string> filaments; // one per slot of the project, empty for a mixed one
};

// Reads the names without loading the project; none for a 3MF without the settings of a project.
std::optional<ProjectPresetNames> read_project_preset_names(const std::string& path);

// The presets a project can be opened with: installed or made by the user, the user's first.
std::vector<const Preset*> selectable_printers(const PresetBundle& bundle);
std::vector<const Preset*> selectable_presets(const PresetCollection& presets, const PresetBundle& bundle, const Preset& printer);

// The current presets where they fit the printer (default: the current one), and per slot the same filament or one of its type.
ProjectPresetSelection suggest_project_presets(const PresetBundle& bundle, AppConfig& config, const ProjectPresetNames& project,
                                               const std::string& printer = {});

// Switches the open project to the presets, asking which of its changes to transfer.
void use_project_presets(const ProjectPresetNames& project, const ProjectPresetSelection& selection);

// A printer, a process and a filament per slot to choose, next to the ones in the project.
class ProjectPresetsPanel : public wxScrolledWindow
{
public:
    ProjectPresetsPanel(wxWindow* parent, const ProjectPresetNames& project);

    ProjectPresetSelection selection() const;
    void                   rescale();

private:
    struct Choice
    {
        ::ComboBox*              combo = nullptr; // null for a mixed filament
        std::vector<std::string> names;
    };
    void        fill(Choice& choice, const std::vector<const Preset*>& presets, const std::string& selected);
    void        update_for_printer(const std::string& printer);
    void        fit_height();
    std::string selected(const Choice& choice) const;

    ProjectPresetNames           m_project;
    Choice                       m_printer;
    Choice                       m_process;
    std::vector<Choice>          m_filaments;
    std::vector<wxStaticBitmap*> m_swatches;
};

} // namespace GUI
} // namespace Slic3r
