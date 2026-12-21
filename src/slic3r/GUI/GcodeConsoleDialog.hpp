#pragma once

#include "GUI_Utils.hpp"

#include <wx/gdicmn.h>
#include <wx/timer.h>

#include <cstddef>
#include <string>

class Button;
class wxTextCtrl;

namespace Slic3r {

class MachineObject;

namespace GUI {

// The Device tab's G-code console for an OPCP printer: a log of the lines sent and the printer's
// refusals, and an input whose text goes to the printer as one print.gcode_line when the person
// presses Enter or Send (OPCP 05, print.gcode_line). The input takes several lines, as a pasted
// script, and sends them together. The window belongs to one printer and closes once another one is
// selected; it reads the log the printer's MachineObject keeps, so a refusal that arrives while it is
// closed shows when it opens again.
class GcodeConsoleDialog : public DPIDialog
{
public:
    GcodeConsoleDialog(wxWindow* parent, MachineObject& printer);

    const std::string& dev_id() const { return m_dev_id; }

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    // The selected printer while it is this console's, else null.
    MachineObject* printer() const;
    // Shows the lines the log gained, and takes input only while the printer is connected and takes
    // the command; closes the window once another printer is selected.
    void update();
    void send();

    std::string m_dev_id;
    wxTextCtrl* m_log   = nullptr;
    wxTextCtrl* m_input = nullptr;
    Button*     m_send  = nullptr;
    wxTimer     m_timer;
    // MachineObject::console_lines_logged when the log was last brought up to date.
    std::size_t m_shown_lines = 0;
};

}} // namespace Slic3r::GUI
