#pragma once

#include "GUI_Utils.hpp"

#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/string.h>
#include <wx/timer.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

class Button;
class LabeledCheckBox;
class wxSearchCtrl;
class wxTextAttr;
class wxTextCtrl;

namespace Slic3r {

class DevConsole;
struct DevConsoleEntry;
class MachineObject;

namespace GUI {

// The Device tab's G-code console for an OPCP printer: what the printer prints and the commands its clients
// send (OPCP 04, Console output), the refusals of those sent from here, and an input whose text goes to the
// printer as one print.gcode_line when the person presses Enter or Send (OPCP 05, print.gcode_line). The
// input takes several lines, as a pasted script, and sends them together. The window belongs to one printer
// and closes once another one is selected; it reads the console the printer's MachineObject keeps, so what
// was printed while it is closed shows when it opens again.
class GcodeConsoleDialog : public DPIDialog
{
public:
    GcodeConsoleDialog(wxWindow* parent, MachineObject& printer);

    const std::string& dev_id() const { return m_dev_id; }

protected:
    void on_dpi_changed(const wxRect& suggested_rect) override;

private:
    // The log's colours for the current theme.
    struct Colours
    {
        wxColour background, text, time, command, error, warning;
        wxColour firmware, firmware_background, service, service_background, client, client_background;
        wxColour highlight, highlight_text;
    };

    // The selected printer while it is this console's, else null.
    MachineObject* printer() const;
    // Shows the entries the printer's console gained, and takes input only while the printer is connected and
    // takes the command; closes the window once another printer is selected.
    void update();
    void send();
    // Copies the log as shown in this window to the clipboard.
    void copy_log();
    // Clears the log in this window without touching the printer's console, so that only later entries show.
    void clear_log();
    // Writes the log anew for this window's printer.
    void redraw();
    // Whether an entry passes the search, the switches and the All/Errors view.
    bool matches_filter(const DevConsoleEntry& entry) const;
    void set_errors_only(bool errors_only);

    // Brings the log up to date. While the person has scrolled up or selected text the new entries wait, so
    // that what they read or copy stays in place.
    void update_log(const DevConsole& console);
    // Writes the log anew, for a switch, another theme or once it has grown too long. It stays about where it was
    // scrolled to, or at its end.
    void redraw_log(const DevConsole& console);
    // Adds the console's entries from `number` on, and notes that the log is up to date.
    void append_entries(const DevConsole& console, std::size_t number);
    // Adds `entry`, the console's entry `number` counted from its first one ever, unless a switch hides it.
    void append_entry(const DevConsoleEntry& entry, std::size_t number);
    void append_text(const wxString& text, const wxColour& colour, const wxColour& background);
    // Marks the search's matches in `text`, which starts at `offset` in the log, with the highlight colour.
    void highlight_matches(long offset, const wxString& text);
    wxTextAttr text_style(const wxColour& colour, const wxColour& background) const;
    void style_view_buttons();
    // Where the row starts in the log's text; the end of the log for the row after the last.
    long row_position(std::size_t row) const;
    // Sets m_source, m_text_indent and m_line_break for the switches and the font.
    void measure_columns();
    // Whether the end of the log is below what the window shows. Always false on macOS, where wx does not
    // tell, so the log always follows its end there.
    bool is_scrolled_up() const;
    void apply_theme();

    std::string      m_dev_id;
    wxTextCtrl*      m_log               = nullptr;
    wxTextCtrl*      m_input             = nullptr;
    wxSearchCtrl*    m_search            = nullptr;
    Button*          m_all_view          = nullptr;
    Button*          m_errors_view       = nullptr;
    Button*          m_copy              = nullptr;
    Button*          m_clear             = nullptr;
    Button*          m_send              = nullptr;
    LabeledCheckBox* m_show_source       = nullptr;
    LabeledCheckBox* m_hide_temperatures = nullptr;
    wxTimer          m_timer;
    Colours          m_colours;
    bool             m_dark = false;

    // What stands between an entry's mark and its text: the name of its source, and the spaces that bring the
    // text of every entry to one column. Empty while the source is not shown.
    struct SourceName
    {
        wxString text, gap;
    };
    struct SourceColumn
    {
        SourceName firmware, service, client;
        wxString   blank;
    };
    SourceColumn m_source;
    int          m_text_indent = 0;
    // What starts each further line of an entry: a line break and the spaces that bring the line under the
    // first one, in the text copied from the log too.
    wxString m_line_break;

    // DevConsole::total() when the log was last brought up to date.
    std::size_t m_shown_total = 0;
    // What each row of the log shows: the number of a console entry and which of its lines. A day's row has
    // those of the row below it.
    using Row = std::pair<std::size_t, std::size_t>;
    std::vector<Row> m_rows;
    wxString m_search_query;
    // The local date of the last entry shown, as yyyymmdd.
    int m_last_day = 0;
};

}} // namespace Slic3r::GUI
