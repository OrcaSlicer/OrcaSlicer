#include "GcodeConsoleDialog.hpp"

#include "DeviceCore/DevConsole.h"
#include "DeviceCore/DevManager.h"
#include "DeviceManager.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/LabeledCheckBox.hpp"
#include "Widgets/StateColor.hpp"
#include "format.hpp"

#include <slic3r/GUI/GUI_Utils.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <wx/clipbrd.h>
#include <wx/colour.h>
#include <wx/dataobj.h>
#include <wx/datetime.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/font.h>
#include <wx/gdicmn.h>
#include <wx/longlong.h>
#include <wx/sizer.h>
#include <wx/srchctrl.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/types.h>
#include <wx/unichar.h>

#include <algorithm>
#include <initializer_list>
#include <optional>
#include <wx/toplevel.h>
#include <wx/timer.h>
#include <wx/wupdlock.h>

namespace Slic3r { namespace GUI {

namespace {
// How often the window reads the console and the printer's state. The entries of several reports are drawn
// together, however often the printer sends them.
constexpr int kRefreshMs = 250;
// The log is written anew once this many of its rows are of entries the console no longer keeps.
constexpr std::size_t kSpareRows = 1000;
// Kept for the app's lifetime so the view and switches survive closing the window.
bool s_show_source       = true;
bool s_hide_temperatures = true;
bool s_errors_only       = false;

wxDateTime local_time(std::int64_t utc_ms) { return wxDateTime(wxLongLong(static_cast<wxLongLong_t>(utc_ms))); }

int day_number(const wxDateTime& time)
{
    const wxDateTime::Tm tm = time.GetTm();
    return tm.year * 10000 + (tm.mon + 1) * 100 + tm.mday;
}

wxString day_name(const wxDateTime& time)
{
    // TRN The date above a day's lines in the G-code console. %1% is the weekday, %2% the day of the month and
    // %3% the month, as in "Sunday 20 December".
    return format_wxstr(_L("%1% %2% %3%"), wxDateTime::GetWeekDayName(time.GetWeekDay()), int(time.GetDay()),
                        wxDateTime::GetMonthName(time.GetMonth()));
}

// The mark in front of an entry's text, two characters wide.
wxString entry_mark(const DevConsoleEntry& entry)
{
    if (entry.is_command())
        return "> ";
    switch (entry.level) {
    case DevConsoleEntry::Level::Error: return "!!";
    case DevConsoleEntry::Level::Warning: return "! ";
    default: return wxString::FromUTF8("\xE2\x86\x90 "); // a left arrow
    }
}
} // namespace

GcodeConsoleDialog::GcodeConsoleDialog(wxWindow* parent, MachineObject& printer)
    // TRN The title of a window in which the user sends G-code commands to a printer.
    : DPIDialog(parent ? parent : static_cast<wxWindow*>(wxGetApp().mainframe), wxID_ANY, _L("G-code Console"), wxDefaultPosition,
                wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
    , m_dev_id(printer.get_dev_id())
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    const wxFont mono(wxFontInfo(Label::Body_13.GetPointSize()).Family(wxFONTFAMILY_TELETYPE));

    auto* sizer = new wxBoxSizer(wxVERTICAL);

    // Automation finds the console's controls by their names.
    auto* top_row = new wxBoxSizer(wxHORIZONTAL);
    // TRN A switch in the G-code console: it adds a column that tells where each line comes from: "firmware",
    // "service" or "client".
    m_show_source = new LabeledCheckBox(this, _L("Show source"));
    m_show_source->SetName("console_show_source");
    m_show_source->SetToolTip(_L("Show where each line comes from: the printer's firmware, its own service, or a client that sent a command."));
    m_show_source->SetValue(s_show_source);
    // TRN A switch in the G-code console: it hides the lines in which the printer reports its temperatures.
    m_hide_temperatures = new LabeledCheckBox(this, _L("Hide temperatures"));
    m_hide_temperatures->SetName("console_hide_temperatures");
    m_hide_temperatures->SetToolTip(_L("Hide the lines in which the printer reports its temperatures, such as its answer to M105."));
    m_hide_temperatures->SetValue(s_hide_temperatures);
    for (LabeledCheckBox* box : {m_show_source, m_hide_temperatures})
        box->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
            s_show_source       = m_show_source->GetValue();
            s_hide_temperatures = m_hide_temperatures->GetValue();
            redraw();
        });
    top_row->Add(m_show_source, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(16));
    top_row->Add(m_hide_temperatures, 0, wxALIGN_CENTER_VERTICAL);
    top_row->AddStretchSpacer();

    // TRN A button in the G-code console: it copies the log shown in this window.
    m_copy = new Button(this, _L("Copy"));
    m_copy->SetName("console_copy");
    m_copy->SetToolTip(_L("Copy the log shown in this window."));
    m_copy->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
    m_copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { copy_log(); });
    top_row->Add(m_copy, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));

    // TRN A button in the G-code console: it clears the log shown in this window, not the printer's own console.
    m_clear = new Button(this, _L("Clear"));
    m_clear->SetName("console_clear");
    m_clear->SetToolTip(_L("Clear the log in this window. The printer keeps its own copy."));
    m_clear->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
    m_clear->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { clear_log(); });
    top_row->Add(m_clear, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(top_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));

    auto* filter_row = new wxBoxSizer(wxHORIZONTAL);
    // TRN A button in the G-code console: shows every entry.
    m_all_view = new Button(this, _L("All"), "", wxBORDER_NONE);
    m_all_view->SetName("console_view_all");
    m_all_view->SetToolTip(_L("Show all entries."));
    // TRN A button in the G-code console: shows only error entries.
    m_errors_view = new Button(this, _L("Errors"), "", wxBORDER_NONE);
    m_errors_view->SetName("console_view_errors");
    m_errors_view->SetToolTip(_L("Show only error entries."));
    for (Button* button : {m_all_view, m_errors_view}) {
        button->SetStyle(ButtonStyle::Regular, ButtonType::Compact);
        button->SetAccessibleRole(ButtonAccessibleRole::RadioButton);
    }
    m_all_view->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { set_errors_only(false); });
    m_errors_view->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { set_errors_only(true); });
    set_errors_only(s_errors_only);
    filter_row->Add(m_all_view, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    filter_row->Add(m_errors_view, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));

    // TRN A filter field in the G-code console: it keeps the entries whose text contains what is typed and
    // highlights the matches.
    m_search = new wxSearchCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER);
    m_search->SetName("console_search");
    m_search->SetDescriptiveText(_L("Filter log"));
    m_search->ShowCancelButton(true);
    filter_row->Add(m_search, 1, wxALIGN_CENTER_VERTICAL);
    sizer->Add(filter_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));

    m_search->Bind(wxEVT_COMMAND_TEXT_UPDATED, [this](wxCommandEvent&) {
        m_search_query = m_search->GetValue().Lower();
        redraw();
    });

    m_log = new wxTextCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY | wxTE_RICH2);
    m_log->SetName("console_output");
    m_log->SetFont(mono);
    // Its own colour, so that an inactive window's tint does not set it apart from that of the text.
    m_log->SetBackgroundColour(*wxWHITE);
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
    SetSize(FromDIP(wxSize(700, 500)));
    CenterOnParent();

    Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) {
        m_timer.Stop();
        Destroy();
    });
    m_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent&) { update(); }, m_timer.GetId());
    m_timer.Start(kRefreshMs);

    apply_theme();
    redraw_log(printer.console());
    update();
    m_input->SetFocus();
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

    if (m_dark != wxGetApp().dark_mode()) {
        apply_theme();
        redraw_log(obj->console());
    } else {
        update_log(obj->console());
    }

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
    // The command and its answer show at the end of the log, wherever the person was reading.
    m_log->SetInsertionPointEnd();
    m_log->ShowPosition(m_log->GetLastPosition());
    update();
}

void GcodeConsoleDialog::copy_log()
{
    wxClipboardLocker lock;
    if (!lock || m_log->IsEmpty())
        return;
    auto* data = new wxTextDataObject(m_log->GetValue());
    if (!wxTheClipboard->SetData(data))
        delete data;
}

void GcodeConsoleDialog::clear_log()
{
    MachineObject* obj = printer();
    if (obj == nullptr)
        return;
    obj->clear_console();
    redraw_log(obj->console());
}

void GcodeConsoleDialog::redraw()
{
    if (MachineObject* obj = printer())
        redraw_log(obj->console());
}

bool GcodeConsoleDialog::matches_filter(const DevConsoleEntry& entry) const
{
    if (m_hide_temperatures->GetValue() && entry.is_temperature_report())
        return false;
    if (s_errors_only && entry.level != DevConsoleEntry::Level::Error)
        return false;
    return m_search_query.empty() || wxString::FromUTF8(entry.text).Lower().find(m_search_query) != wxString::npos;
}

void GcodeConsoleDialog::set_errors_only(bool errors_only)
{
    const bool changed = s_errors_only != errors_only;
    s_errors_only      = errors_only;
    m_all_view->SetValue(!errors_only);
    m_errors_view->SetValue(errors_only);
    if (changed)
        redraw();
}

void GcodeConsoleDialog::style_view_buttons()
{
    StateColor background(
        std::make_pair(wxColour("#26A69A"), int(StateColor::Checked) | int(StateColor::Hovered)),
        std::make_pair(wxColour("#009688"), int(StateColor::Checked)),
        std::make_pair(wxColour("#E5F0EE"), int(StateColor::Hovered)),
        std::make_pair(GetBackgroundColour(), int(StateColor::Normal)));
    background.setTakeFocusedAsHovered(false);
    const wxColour   text_colour("#323A3D");
    const StateColor text(
        std::make_pair(wxColour("#FEFEFE"), int(StateColor::Checked)),
        std::make_pair(text_colour, int(StateColor::Hovered)),
        std::make_pair(text_colour, int(StateColor::Normal)));
    StateColor border(
        std::make_pair(m_dark ? wxColour("#5EEAD4") : wxColour("#0F766E"), int(StateColor::Focused)),
        std::make_pair(GetBackgroundColour(), int(StateColor::Normal)));
    border.setTakeFocusedAsHovered(false);
    for (Button* button : {m_all_view, m_errors_view}) {
        button->SetBorderWidth(FromDIP(1));
        button->SetBorderColor(border);
        button->SetBackgroundColor(background);
        button->SetTextColor(text);
        button->Refresh();
    }
}

void GcodeConsoleDialog::apply_theme()
{
    wxGetApp().UpdateDlgDarkUI(this);
    m_dark                        = wxGetApp().dark_mode();
    m_colours.background          = m_log->GetBackgroundColour();
    m_colours.text                = m_dark ? wxColour("#B8C5D1") : wxColour("#41505F");
    m_colours.time                = m_dark ? wxColour("#8593A7") : wxColour("#64748B");
    m_colours.command             = m_dark ? wxColour("#5EEAD4") : wxColour("#0F766E");
    m_colours.error               = m_dark ? wxColour("#FDA4AF") : wxColour("#BE123C");
    m_colours.warning             = m_dark ? wxColour("#F2C46D") : wxColour("#8A5A00");
    m_colours.firmware            = m_colours.text;
    m_colours.firmware_background = m_dark ? wxColour("#3E3E45") : wxColour("#E2E8EE");
    m_colours.service             = m_dark ? wxColour("#C9B0FF") : wxColour("#6338B0");
    m_colours.service_background  = m_dark ? wxColour("#33265A") : wxColour("#ECE4FA");
    m_colours.client              = m_colours.command;
    m_colours.client_background   = m_dark ? wxColour("#17433E") : wxColour("#DCF3EF");
    m_colours.highlight           = m_dark ? wxColour("#6B5200") : wxColour("#FDE68A");
    m_colours.highlight_text      = m_dark ? wxColour("#FFF7D6") : wxColour("#1F2937");
    style_view_buttons();
}

bool GcodeConsoleDialog::is_scrolled_up() const
{
    // The log ends with an empty row.
    return m_log->PositionToCoords(m_log->GetLastPosition()).y >= m_log->GetClientSize().GetHeight();
}

void GcodeConsoleDialog::update_log(const DevConsole& console)
{
    if (console.total() == m_shown_total)
        return;
    long from = 0, to = 0;
    m_log->GetSelection(&from, &to);
    if (from != to || is_scrolled_up())
        return;
    const std::size_t first = console.total() - console.entries().size();
    const auto        kept  = std::lower_bound(m_rows.begin(), m_rows.end(), Row{first, 0});
    if (std::size_t(kept - m_rows.begin()) > kSpareRows)
        redraw_log(console);
    else
        append_entries(console, m_shown_total);
}

void GcodeConsoleDialog::append_entries(const DevConsole& console, std::size_t number)
{
    // Entries the console dropped before the window read them are gone.
    const std::size_t first = console.total() - console.entries().size();
    for (number = std::max({number, first, console.visible_from()}); number < console.total(); ++number)
        append_entry(console.entries()[number - first], number);
    m_shown_total = console.total();
}

void GcodeConsoleDialog::redraw_log(const DevConsole& console)
{
    // The row to bring back into view. ShowPosition() leaves a row at the bottom on GTK, which scrolls down
    // to it from the start, and at the top on Windows, so the row is taken from there.
    std::optional<Row> anchor;
    if (is_scrolled_up()) {
#ifdef __WXGTK__
        const int y = m_log->GetClientSize().GetHeight() - FromDIP(4);
#else
        const int y = FromDIP(4);
#endif
        long position = 0;
        if (m_log->HitTest(wxPoint(FromDIP(4), y), &position) != wxTE_HT_UNKNOWN) {
            const std::size_t row = m_log->GetRange(0, position).Freq('\n');
            if (row < m_rows.size())
                anchor = m_rows[row];
        }
    }

    {
        const wxWindowUpdateLocker frozen(m_log);
        measure_columns();
        m_log->Clear();
        m_rows.clear();
        m_last_day = 0;
        append_entries(console, 0);
    }
    m_log->ShowPosition(anchor ? row_position(std::lower_bound(m_rows.begin(), m_rows.end(), *anchor) - m_rows.begin()) :
                                 m_log->GetLastPosition());
}

void GcodeConsoleDialog::measure_columns()
{
    m_source          = {};
    m_text_indent     = m_log->GetTextExtent("00:00:00  !! ").x;
    const int  space  = std::max(1, m_log->GetTextExtent(" ").x);
    const auto spaces = [space](int width) { return wxString(' ', (width + space / 2) / space); };
    if (m_show_source->GetValue()) {
        // TRN Where a line in the G-code console comes from: the printer's firmware. The words stand in a column.
        m_source.firmware.text = " " + _L_CONTEXT("firmware", "Source of a console line") + " ";
        // TRN Where a line in the G-code console comes from: the printer's own service, a program that runs beside
        // the firmware.
        m_source.service.text = " " + _L_CONTEXT("service", "Source of a console line") + " ";
        // TRN Where a line in the G-code console comes from: a client of the printer, such as this app or a web
        // page, that sent it as a command.
        m_source.client.text = " " + _L_CONTEXT("client", "Source of a console line") + " ";

        const auto width  = [this](const SourceName& name) { return m_log->GetTextExtent(name.text).x; };
        const int  column = std::max({width(m_source.firmware), width(m_source.service), width(m_source.client)}) + space;
        for (SourceName* name : {&m_source.firmware, &m_source.service, &m_source.client})
            name->gap = spaces(column - width(*name));
        m_source.blank = spaces(column);
        m_text_indent += column;
    }
    m_line_break = "\n" + spaces(m_text_indent);
}

void GcodeConsoleDialog::append_entry(const DevConsoleEntry& entry, std::size_t number)
{
    if (!matches_filter(entry))
        return;

    const wxDateTime time = local_time(entry.time);
    if (const int day = day_number(time); day != m_last_day) {
        m_last_day = day;
        append_text(day_name(time) + " " + wxString(wxUniChar(0x2500), 24) + "\n", m_colours.time, m_colours.background);
        m_rows.emplace_back(number, 0);
    }

    using Origin = DevConsoleEntry::Origin;
    using Level  = DevConsoleEntry::Level;
    const wxColour& colour = entry.is_command()            ? m_colours.command :
                             entry.level == Level::Error   ? m_colours.error :
                             entry.level == Level::Warning ? m_colours.warning :
                                                             m_colours.text;

    append_text(time.Format("%H:%M:%S") + "  ", m_colours.time, m_colours.background);
    append_text(entry_mark(entry) + " ", colour, m_colours.background);
    wxString   gap         = m_source.blank;
    const auto append_name = [this, &gap](const SourceName& name, const wxColour& text, const wxColour& background) {
        append_text(name.text, text, background);
        gap = name.gap;
    };
    if (!gap.empty()) {
        switch (entry.origin) {
        case Origin::Firmware: append_name(m_source.firmware, m_colours.firmware, m_colours.firmware_background); break;
        case Origin::Service: append_name(m_source.service, m_colours.service, m_colours.service_background); break;
        case Origin::Client:
        case Origin::Sent: append_name(m_source.client, m_colours.client, m_colours.client_background); break;
        case Origin::Notice: break;
        }
    }
    wxString text = from_u8(entry.text);
    text.Replace("\n", m_line_break);
    const long start = m_log->GetLastPosition();
    append_text(gap + text + "\n", colour, m_colours.background);
    if (!m_search_query.empty())
        highlight_matches(start + static_cast<long>(gap.length()), text);
    for (std::size_t line = 0; line < entry.line_count(); ++line)
        m_rows.emplace_back(number, line);
}

wxTextAttr GcodeConsoleDialog::text_style(const wxColour& colour, const wxColour& background) const
{
    // A style keeps what it leaves unset from the one before, so each sets everything the log varies.
    wxTextAttr style(colour, background);
    // The first indent keeps the text off the frame, the second puts the rest of a long line under its text.
    // Both are in tenths of a millimetre. macOS ignores them.
    const auto tenths_of_mm = [dpi = std::max(1, GetDPI().x)](int pixels) { return pixels * 254 / dpi; };
    style.SetLeftIndent(tenths_of_mm(FromDIP(6)), tenths_of_mm(m_text_indent));
    return style;
}

void GcodeConsoleDialog::append_text(const wxString& text, const wxColour& colour, const wxColour& background)
{
    m_log->SetDefaultStyle(text_style(colour, background));
    m_log->AppendText(text);
}

void GcodeConsoleDialog::highlight_matches(long offset, const wxString& text)
{
    const wxString lower = text.Lower();
    const wxTextAttr style = text_style(m_colours.highlight_text, m_colours.highlight);
    for (std::size_t pos = lower.find(m_search_query); pos != wxString::npos;
         pos = lower.find(m_search_query, pos + m_search_query.length()))
        m_log->SetStyle(offset + static_cast<long>(pos), offset + static_cast<long>(pos + m_search_query.length()), style);
}

long GcodeConsoleDialog::row_position(std::size_t row) const
{
    const wxString text     = m_log->GetValue();
    std::size_t    position = 0;
    for (; row > 0; --row)
        position = text.find('\n', position) + 1;
    return static_cast<long>(position);
}

void GcodeConsoleDialog::on_dpi_changed(const wxRect& /*suggested_rect*/)
{
    m_log->SetMinSize(wxSize(FromDIP(520), FromDIP(280)));
    m_input->SetMinSize(wxSize(-1, m_input->GetCharHeight() + FromDIP(12)));
    m_all_view->Rescale();
    m_errors_view->Rescale();
    style_view_buttons();
    m_copy->Rescale();
    m_clear->Rescale();
    m_send->Rescale();
    m_show_source->Rescale();
    m_hide_temperatures->Rescale();
    redraw();
    GetSizer()->SetSizeHints(this);
    Refresh();
}

}} // namespace Slic3r::GUI
