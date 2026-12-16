#include "GcodeConsoleDialog.hpp"

#include "DeviceCore/DevManager.h"
#include "DeviceManager.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"

#include <slic3r/GUI/GUI_Utils.hpp>
#include <cstddef>
#include <string>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/textctrl.h>

#include <algorithm>
#include <deque>
#include <wx/toplevel.h>
#include <wx/timer.h>

namespace Slic3r { namespace GUI {

namespace {
// How often the window reads the log and the printer's state.
constexpr int kRefreshMs = 250;
} // namespace

GcodeConsoleDialog::GcodeConsoleDialog(wxWindow* parent, MachineObject& printer)
    // TRN The title of a window in which the user sends G-code commands to a printer and reads its answers.
    : DPIDialog(parent ? parent : static_cast<wxWindow*>(wxGetApp().mainframe), wxID_ANY, _L("G-code Console"), wxDefaultPosition,
                wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
    , m_dev_id(printer.get_dev_id())
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    const wxFont mono(wxFontInfo(Label::Body_13.GetPointSize()).Family(wxFONTFAMILY_TELETYPE));

    auto* sizer = new wxBoxSizer(wxVERTICAL);

    m_log = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2);
    // Automation finds the console's controls by these names.
    m_log->SetName("console_output");
    m_log->SetFont(mono);
    m_log->SetMinSize(wxSize(FromDIP(520), FromDIP(280)));
    sizer->Add(m_log, 1, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));

    auto* input_sizer = new wxBoxSizer(wxHORIZONTAL);
    // One line high, it takes a pasted script whole, which a single-line field would cut at its first
    // line break on some platforms; Enter sends instead of starting a line.
    m_input = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_PROCESS_ENTER);
    m_input->SetName("console_input");
    m_input->SetFont(mono);
    m_input->SetMinSize(wxSize(-1, m_input->GetCharHeight() + FromDIP(12)));
    m_input->SetToolTip(_L("Type a G-code command or paste several lines, then press Enter to send them to the printer."));
    m_input->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { send(); });
    input_sizer->Add(m_input, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

    // TRN A button that sends the typed G-code to the printer.
    m_send = new Button(this, _L("Send"));
    m_send->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_send->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { send(); });
    input_sizer->Add(m_send, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(input_sizer, 0, wxEXPAND | wxALL, FromDIP(10));

    SetSizerAndFit(sizer);
    CenterOnParent();

    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) {
        m_timer.Stop();
        Destroy();
    });
    m_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update(); }, m_timer.GetId());
    m_timer.Start(kRefreshMs);
    update();

    wxGetApp().UpdateDlgDarkUI(this);
}

MachineObject* GcodeConsoleDialog::printer() const
{
    DeviceManager* devices  = wxGetApp().getDeviceManager();
    MachineObject* selected = devices ? devices->get_selected_machine() : nullptr;
    return selected && selected->get_dev_id() == m_dev_id ? selected : nullptr;
}

void GcodeConsoleDialog::update()
{
    MachineObject* obj = printer();
    if (obj == nullptr) {
        // Another printer is selected, or none: the console was this one's.
        m_timer.Stop();
        Destroy();
        return;
    }

    const std::deque<MachineObject::ConsoleLine>& log   = obj->console_log;
    const std::size_t                             total = obj->console_lines_logged;
    // Lines the log dropped before the window read them are gone.
    for (std::size_t i = std::max(m_shown_lines, total - log.size()); i < total; ++i) {
        const MachineObject::ConsoleLine& line = log[i - (total - log.size())];
        const std::string text = line.kind == MachineObject::ConsoleLine::Kind::Sent ? "> " + line.text : line.text;
        m_log->AppendText(from_u8(text) + "\n");
    }
    m_shown_lines = total;

    const bool usable = obj->is_connected() && !obj->is_connecting() && obj->offers_command("print.gcode_line");
    if (m_input->IsEnabled() != usable) {
        m_input->Enable(usable);
        m_send->Enable(usable);
    }
}

void GcodeConsoleDialog::send()
{
    MachineObject* obj = printer();
    if (obj == nullptr || !m_send->IsEnabled())
        return;
    if (obj->command_console_gcode(into_u8(m_input->GetValue())) == 0)
        m_input->Clear();
    update();
}

void GcodeConsoleDialog::on_dpi_changed(const wxRect& /*suggested_rect*/)
{
    m_log->SetMinSize(wxSize(FromDIP(520), FromDIP(280)));
    m_input->SetMinSize(wxSize(-1, m_input->GetCharHeight() + FromDIP(12)));
    m_send->Rescale();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

}} // namespace Slic3r::GUI
