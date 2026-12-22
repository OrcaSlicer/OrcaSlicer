#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>
#include <wx/string.h>
#include "CurveEditorDialog.hpp"
#include "libslic3r/CurveModel.hpp"

class MultiSwitchButton;
class wxPanel;
class wxWindow;

namespace Slic3r::GUI {

// The editor of the overhang speed models of a process, one curve for each nozzle variant, picked with a row of
// buttons as on the tab. Each curve is shown in % of the wall speed or in mm/s.
class OverhangSpeedModelDialog : public CurveEditorDialog
{
public:
    // An entry of the per-variant option.
    struct Column
    {
        // The saved curve.
        std::string value;
        // The outer wall speed in mm/s, 0 when unknown.
        double wall_speed = 0.;
        // The curve Reset to defaults loads.
        std::string defaults;
        // The overhang in % that fully supported walls may read from slicing inaccuracy, 0 for none.
        double supported_limit = 0.;
    };
    // A button of the variant switch and the entry it edits. Variants may share an entry.
    struct Variant
    {
        wxString label;
        size_t   column = 0;
    };
    // Shows the variant selected. With one variant, no switch.
    OverhangSpeedModelDialog(wxWindow* parent, std::vector<Column> columns, std::vector<Variant> variants,
                             size_t selected);
    // The curves of all entries, as OK left them.
    std::vector<std::string> values() const;
    // Whether OK changed any curve.
    bool values_modified() const;

private:
    void on_mode_changed() override;
    void select_variant(int selection);
    void select_unit(int selection);
    // The axes, the reference line, the shaded range, the note and the unit switch of the curve shown.
    void show_variant();

    std::vector<Column> m_columns;
    std::vector<Variant> m_variants;
    // The models of the entries shown before. The entry shown has none here: the editor holds its model.
    std::vector<std::unique_ptr<CurveModel>> m_models;
    size_t m_column;
    size_t m_variant;
    MultiSwitchButton* m_variant_switch = nullptr;
    MultiSwitchButton* m_unit_switch = nullptr;
    // The unit label and switch, which shows the switch's tooltip while the switch is disabled.
    wxPanel* m_unit_box = nullptr;
    // Set while a switch is set back or set to the curve shown, which sends no change of the curve.
    bool m_setting_switch = false;
};

} // namespace Slic3r::GUI
