#include "PluginCalibrationDialog.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "MsgDialog.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"

#include <wx/colour.h>
#include <wx/event.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

namespace Slic3r { namespace GUI {
namespace {

class PluginCalibrationDialog : public DPIDialog
{
public:
    PluginCalibrationDialog(wxWindow *parent, const std::vector<PluginCalibrationEntry> &entries,
                            const PluginCalibrationPrepare &prepare)
        : DPIDialog(parent, wxID_ANY, _L("Plugin calibration"), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER),
          m_entries(entries), m_prepare(prepare)
    {
        SetBackgroundColour(*wxWHITE);
        SetFont(Label::Body_14);

        auto *sizer = new wxBoxSizer(wxVERTICAL);
        auto *content = new wxBoxSizer(wxVERTICAL);
        content->Add(new wxStaticText(this, wxID_ANY, _L("Calibration")), 0, wxBOTTOM, FromDIP(6));
        m_choice = new ::ComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, 0, nullptr, wxCB_READONLY);
        for (const auto &entry : entries) {
            m_choice->Append(from_u8(entry.label));
            m_parameters.push_back(entry.defaults_json);
        }
        content->Add(m_choice, 0, wxEXPAND | wxBOTTOM, FromDIP(14));
        auto *slot_note = new wxStaticText(this, wxID_ANY,
            _L("Plugin calibrations use filament slot 1. Slot selection is not available yet."));
        slot_note->Wrap(FromDIP(480));
        content->Add(slot_note, 0, wxBOTTOM, FromDIP(14));
        content->Add(new wxStaticText(this, wxID_ANY, _L("Parameters (JSON)")), 0, wxBOTTOM, FromDIP(6));
        m_editor = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                  wxSize(FromDIP(480), FromDIP(220)), wxTE_MULTILINE);
        content->Add(m_editor, 1, wxEXPAND);
        if (entries.empty())
            content->Add(new wxStaticText(this, wxID_ANY, _L("No plugin calibrations available.")),
                         0, wxTOP, FromDIP(10));
        sizer->Add(content, 1, wxEXPAND | wxALL, FromDIP(16));

        auto *buttons = new DialogButtons(this, {L("Prepare"), "Cancel"}, _L("Prepare"));
        auto *prepare_button = buttons->GetFIRST();
        prepare_button->Enable(!entries.empty() && bool(prepare));
        buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_CANCEL); });
        prepare_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
            if (m_selected == wxNOT_FOUND || !m_prepare)
                return;
            std::string error;
            if (m_prepare(m_entries[m_selected], into_u8(m_editor->GetValue()), error)) {
                EndModal(wxID_OK);
            } else {
                ErrorDialog dialog(this, error.empty() ? _L("Failed to prepare calibration.") : from_u8(error), false);
                dialog.ShowModal();
            }
        });
        sizer->Add(buttons, 0, wxEXPAND);

        m_choice->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &event) {
            if (m_selected != wxNOT_FOUND)
                m_parameters[m_selected] = into_u8(m_editor->GetValue());
            m_selected = m_choice->GetSelection();
            if (m_selected != wxNOT_FOUND)
                m_editor->ChangeValue(from_u8(m_parameters[m_selected]));
            event.Skip();
        });
        if (!entries.empty()) {
            m_selected = 0;
            m_choice->SetSelection(0);
            m_editor->ChangeValue(from_u8(m_parameters[0]));
        } else {
            m_choice->Disable();
            m_editor->Disable();
        }

        SetSizerAndFit(sizer);
        sizer->SetSizeHints(this);
        CenterOnParent();
        wxGetApp().UpdateDlgDarkUI(this);
    }

protected:
    void on_dpi_changed(const wxRect &) override
    {
        m_choice->Rescale();
        m_editor->SetMinSize(wxSize(FromDIP(480), FromDIP(220)));
        GetSizer()->SetSizeHints(this);
        Layout();
    }

private:
    const std::vector<PluginCalibrationEntry> &m_entries;
    const PluginCalibrationPrepare &m_prepare;
    std::vector<std::string> m_parameters;
    ::ComboBox *m_choice = nullptr;
    wxTextCtrl *m_editor = nullptr;
    int m_selected = wxNOT_FOUND;
};

} // namespace

bool show_plugin_calibration_dialog(wxWindow *parent, const std::vector<PluginCalibrationEntry> &entries,
                                    const PluginCalibrationPrepare &prepare)
{
    PluginCalibrationDialog dialog(parent, entries, prepare);
    return dialog.ShowModal() == wxID_OK;
}

}} // namespace Slic3r::GUI
