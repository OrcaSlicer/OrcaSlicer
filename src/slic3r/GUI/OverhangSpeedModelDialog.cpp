#include "OverhangSpeedModelDialog.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/window.h>
#include "libslic3r/CurveModel.hpp"
#include "libslic3r/GCode/OverhangSpeedModel.hpp"
#include "CurveEditorDialog.hpp"
#include "CurveEditorPanel.hpp"
#include "I18N.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/SwitchButton.hpp"
#include "format.hpp"

namespace Slic3r::GUI {
namespace {

std::unique_ptr<CurveModel> make_model(const OverhangSpeedModelDialog::Column& column)
{
    return std::make_unique<OverhangSpeedModel>(column.value, column.wall_speed, column.defaults);
}

CurveEditorAppearance speed_appearance(const OverhangSpeedModel& model, double supported_limit)
{
    const double anchor = model.anchor();
    // xgettext:no-c-format, no-boost-format
    const wxString overhang = _L("Overhang (%)");
    // xgettext:no-c-format, no-boost-format
    const wxString speed = model.unit() == OverhangSpeedUnit::Percent ? _L("Speed (%)") : _L("Speed (mm/s)");
    return {overhang, speed, anchor, wxString::FromUTF8(CurveModel::format_number(anchor)), 0., anchor,
            0., std::max(supported_limit, 0.)};
}

MultiSwitchButton* make_switch(wxWindow* parent, const std::vector<wxString>& options)
{
    auto* buttons = new MultiSwitchButton(parent);
    buttons->SetFont(Label::Body_12);
    buttons->SetFitToOptions();
    // SetOptions sizes the switch to its buttons, AppendOption does not.
    buttons->SetOptions(options);
    return buttons;
}

} // namespace

OverhangSpeedModelDialog::OverhangSpeedModelDialog(wxWindow* parent, std::vector<Column> columns,
                                                   std::vector<Variant> variants, size_t selected)
    : CurveEditorDialog(parent, _L("Overhang Speed Model"),
                        // xgettext:no-c-format, no-boost-format
                        _L("Drag points on the graph or edit them in the table. 0% overhang is a fully supported "
                           "wall, 100% a wall over nothing."),
                        speed_appearance(OverhangSpeedModel(columns[variants[selected].column].value,
                                                            columns[variants[selected].column].wall_speed,
                                                            columns[variants[selected].column].defaults),
                                         columns[variants[selected].column].supported_limit),
                        make_model(columns[variants[selected].column]), "overhang_speed_model_editor"),
      m_columns(std::move(columns)), m_variants(std::move(variants)), m_column(m_variants[selected].column),
      m_variant(selected)
{
    m_models.resize(m_columns.size());
    // One line of help in a smaller font leaves the graph the room of the header's controls.
    set_help_font(Label::Body_13);
    set_reset_tooltip(_L("Load the curve of the parent preset's separate overhang speeds, at the wall and bridge "
                         "speeds of these settings."));
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    if (m_variants.size() > 1) {
        std::vector<wxString> labels;
        for (const Variant& variant : m_variants)
            labels.push_back(variant.label);
        m_variant_switch = make_switch(header(), labels);
        // Before the binding: SetSelection sends the change.
        m_variant_switch->SetSelection(int(m_variant));
        for (unsigned int option = 0; option < m_variant_switch->GetCount(); ++option)
            m_variant_switch->GetButton(option)->SetToolTip(_L("The nozzle variant whose curve the editor shows."));
        m_variant_switch->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, [this](wxCommandEvent& event) {
            event.Skip();
            select_variant(event.GetInt());
        });
        rescale_on_change(m_variant_switch, [buttons = m_variant_switch] { buttons->Rescale(); });
        row->Add(m_variant_switch, 0, wxALIGN_CENTER_VERTICAL);
    }
    row->AddStretchSpacer();
    // A disabled window shows no tooltip on Windows: the box around the unit switch shows it then.
    m_unit_box = new wxPanel(header());
    m_unit_box->SetBackgroundColour(*wxWHITE);
    auto* unit_row = new wxBoxSizer(wxHORIZONTAL);
    auto* unit_label = new wxStaticText(m_unit_box, wxID_ANY, _L("Speed unit"));
    unit_label->SetFont(Label::Body_12);
    unit_label->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#363636")));
    unit_row->Add(unit_label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    m_unit_switch = make_switch(m_unit_box, {"%", _L("mm/s")});
    m_unit_switch->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, [this](wxCommandEvent& event) {
        event.Skip();
        select_unit(event.GetInt());
    });
    rescale_on_change(m_unit_switch, [buttons = m_unit_switch] { buttons->Rescale(); });
    unit_row->Add(m_unit_switch, 0, wxALIGN_CENTER_VERTICAL);
    m_unit_box->SetSizer(unit_row);
    row->Add(m_unit_box, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
    header()->SetSizer(row);
    show_variant();
    // Without the variant switch the unit switch would leave a row nearly empty.
    show_header(m_variant_switch == nullptr);
    fit_content_height();
}

std::vector<std::string> OverhangSpeedModelDialog::values() const
{
    std::vector<std::string> values;
    for (size_t column = 0; column < m_columns.size(); ++column) {
        const CurveModel* model = column == m_column ? &this->model() : m_models[column].get();
        values.push_back(model ? static_cast<const OverhangSpeedModel*>(model)->value() : m_columns[column].value);
    }
    return values;
}

bool OverhangSpeedModelDialog::values_modified() const
{
    const std::vector<std::string> edited = values();
    for (size_t column = 0; column < m_columns.size(); ++column)
        if (edited[column] != m_columns[column].value)
            return true;
    return false;
}

void OverhangSpeedModelDialog::select_variant(int selection)
{
    if (m_setting_switch || selection < 0 || size_t(selection) >= m_variants.size() ||
        size_t(selection) == m_variant)
        return;
    const size_t column = m_variants[size_t(selection)].column;
    if (column != m_column) {
        std::unique_ptr<CurveModel>& model = m_models[column];
        if (!model)
            model = make_model(m_columns[column]);
        if (!swap_model(model)) {
            // The rows of the curve shown do not read: it stays, and the editor says why.
            m_setting_switch = true;
            m_variant_switch->SetSelection(int(m_variant));
            m_setting_switch = false;
            return;
        }
        // The editor handed back the model of the curve shown before.
        m_models[m_column] = std::move(model);
        m_column = column;
    }
    m_variant = size_t(selection);
    show_variant();
    // An empty model adds a line under the graph.
    fit_content_height();
}

void OverhangSpeedModelDialog::select_unit(int selection)
{
    if (m_setting_switch)
        return;
    auto& model = static_cast<OverhangSpeedModel&>(this->model());
    const auto unit = selection == 0 ? OverhangSpeedUnit::Percent : OverhangSpeedUnit::MillimetersPerSecond;
    if (unit != model.unit() &&
        !rewrite_rows([&model, unit](Rows& rows) { return model.convert_rows(rows, unit); })) {
        // A row that does not hold numbers does not convert: the editor says which.
        m_setting_switch = true;
        m_unit_switch->SetSelection(model.unit() == OverhangSpeedUnit::Percent ? 0 : 1);
        m_setting_switch = false;
        return;
    }
    show_variant();
}

void OverhangSpeedModelDialog::on_mode_changed() { show_variant(); }

void OverhangSpeedModelDialog::show_variant()
{
    const auto& model = static_cast<const OverhangSpeedModel&>(this->model());
    const double limit = m_columns[m_column].supported_limit;
    set_appearance(speed_appearance(model, limit));
    m_setting_switch = true;
    m_unit_switch->SetSelection(model.unit() == OverhangSpeedUnit::Percent ? 0 : 1);
    m_setting_switch = false;
    const bool convertible = model.wall_speed() > 0.;
    const wxString unit_tooltip = convertible ?
        _L("Speeds in percent of the wall speed or in mm/s. Switching converts the points.") :
        _L("This nozzle variant has no wall speed, so its points cannot be converted.");
    m_unit_box->SetToolTip(unit_tooltip);
    m_unit_switch->Enable(convertible);
    for (unsigned int option = 0; option < m_unit_switch->GetCount(); ++option) {
        m_unit_switch->GetButton(option)->Enable(convertible);
        m_unit_switch->GetButton(option)->SetToolTip(unit_tooltip);
    }
    set_note(limit > 0. ?
        // TRN %1% is an overhang in percent, such as 3.2. The percent sign follows it.
        format_wxstr(_L("Up to %1%%% (hatched), slicing inaccuracy also reads as overhang on fully supported "
                        "walls: a speed set there slows those walls too."),
                     CurveModel::format_number(std::round(limit * 10.) / 10.)) :
        wxString());
}

} // namespace Slic3r::GUI
