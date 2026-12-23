#pragma once

#include <string>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/file.h>
#include <wx/grid.h>
#include <wx/strconv.h>
#include <wx/string.h>

// Steps of the curve editor dialog that need no application, so the GUI tests use them without the dialog.
namespace Slic3r::GUI::CurveEditorUtils {

// Escape first abandons only the active cell edit; other dialog changes remain intact.
inline bool cancel_cell_edit(wxGrid& grid)
{
    if (!grid.IsCellEditControlEnabled()) return false;
    auto* editor = grid.GetCellEditor(grid.GetGridCursorRow(), grid.GetGridCursorCol());
    editor->Reset();
    editor->DecRef();
    grid.DisableCellEditControl();
    grid.SetFocus();
    return true;
}

enum class HistoryStep { None, Undo, Redo };

// Ctrl+Z undoes; Ctrl+Y and Ctrl+Shift+Z redo. Ctrl is the Command key on macOS.
inline HistoryStep history_step(const wxKeyEvent& event)
{
    if (!event.CmdDown() || event.AltDown()) return HistoryStep::None;
    const int key = event.GetKeyCode();
    if (key == 'Z' || key == 'z') return event.ShiftDown() ? HistoryStep::Redo : HistoryStep::Undo;
    return (key == 'Y' || key == 'y') && !event.ShiftDown() ? HistoryStep::Redo : HistoryStep::None;
}

// The file steps of CSV import and export, apart from the dialogs that choose the path.
inline bool read_csv_file(const wxString& path, std::string& text)
{
    wxFile file(path);
    wxString content;
    if (!file.IsOpened() || !file.ReadAll(&content, wxConvUTF8)) return false;
    text = content.utf8_string();
    return true;
}

// Commit a complete temporary file so a failed write preserves an existing CSV.
inline bool write_csv_file(const wxString& path, const std::string& text)
{
    wxTempFile file(path);
    return file.IsOpened() && file.Write(wxString::FromUTF8(text), wxConvUTF8) && file.Commit();
}

enum class ClipboardText { Read, None, Failed };

// The text to paste. None when the clipboard has no text; Failed when its text cannot be read, as while another
// program holds the clipboard. wxClipboard opens even then, on Windows; only reading its data tells.
inline ClipboardText read_clipboard_text(wxClipboard& clipboard, std::string& text)
{
    const wxClipboardLocker lock(&clipboard);
    if (!lock) return ClipboardText::Failed;
    // The format wxTextDataObject reads. On GTK this check also accepts a source offering only a plain STRING.
    if (!clipboard.IsSupported(wxDF_UNICODETEXT)) return ClipboardText::None;
    wxTextDataObject data;
    if (!clipboard.GetData(data)) return ClipboardText::Failed;
    // Up to the null character that some programs put after their text.
    text = data.GetText().utf8_str().data();
    return ClipboardText::Read;
}

} // namespace Slic3r::GUI::CurveEditorUtils
