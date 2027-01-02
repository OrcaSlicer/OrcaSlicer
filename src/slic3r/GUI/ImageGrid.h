//
//  ImageGrid.h
//  libslic3r_gui
//
//  Created by cmguo on 2021/12/7.
//

#ifndef ImageGrid_h
#define ImageGrid_h

#include <wx/event.h>
#include <boost/smart_ptr/shared_ptr.hpp>
#include <wx/string.h>
#include <string>
#include <cstddef>
#include <utility>
#include <vector>
#include <wx/gdicmn.h>
#include <wx/colour.h>
#include <wx/window.h>
#include <wx/timer.h>
#include <wx/arrstr.h>
#include <boost/shared_ptr.hpp>

#include "Widgets/StateColor.hpp"
#include "wxExtensions.hpp"

class Button;
class Label;

class PrinterFileSystem;

wxDECLARE_EVENT(EVT_ITEM_ACTION, wxCommandEvent);

// What a card's button asks for in EVT_ITEM_ACTION's int, with the card's index, or -1 for the
// selection, in its extra long: a delete, a file card's second and third buttons (a model's Print and
// Download, a video's Download, Play and Open Folder, a download's Cancel and Retry), and in a listing
// with directories a file's move and a folder's opening and removal.
enum ImageGridAction {
    ITEM_ACTION_DELETE        = 0,
    ITEM_ACTION_SECOND        = 1,
    ITEM_ACTION_THIRD         = 2,
    ITEM_ACTION_MOVE          = 3,
    ITEM_ACTION_OPEN_FOLDER   = 4,
    ITEM_ACTION_DELETE_FOLDER = 5,
};

namespace Slic3r {

class MachineObject;

namespace GUI {

class ImageGrid : public wxWindow
{
public:
    ImageGrid(wxWindow * parent);

    void SetFileSystem(boost::shared_ptr<PrinterFileSystem> file_sys);

    void SetStatus(ScalableBitmap const & icon, wxString const &msg);

    boost::shared_ptr<PrinterFileSystem> GetFileSystem() { return m_file_sys; }

    void SetFileType(int type, std::string const &storage);

    void SetGroupMode(int mode);

    void SetSelecting(bool selecting);

    bool IsSelecting() { return m_selecting; }

    void DoActionOnSelection(int action);

    void ShowDownload(bool show);

    // Whether a model file's card offers Print while the storage supports printing stored files.
    void ShowPrint(bool show);

    // Whether a model file's card offers Move and a folder's card Delete folder.
    void ShowStorageActions(bool move, bool delete_folder);

    // The cards as automation reads and presses them, by their place in the file list: each file's name (a
    // year's or a month's card, the date it shows), whether it is selected, and the buttons its hover bar
    // shows, which a press acts on as a click does.
    size_t        ItemCount() const;
    std::string   ItemName(size_t index) const;
    bool          ItemSelected(size_t index) const;
    bool          ItemIsFolder(size_t index) const;
    wxArrayString ItemActions(size_t index) const;
    // Does what a click on the card's button `label` does; false when the card shows no such button.
    bool          PressItemAction(size_t index, const wxString &label);
    // Does what a click on the card does: toggles its selection while selecting, else opens its group or
    // its folder.
    void          ClickItem(size_t index);

public:
    void Rescale();

protected:
    void Select(size_t index);

    void DoAction(size_t index, int action);

    void UpdateFileSystem();

    void UpdateLayout();

    void UpdateFocusRange();

    std::pair<int, size_t> HitTest(wxPoint const &pt);

    struct CardButton
    {
        wxString label;
        int      action; // an ImageGridAction
    };

    // The action of the hovered `button` of the card at `index`, or -1 when it draws no such button.
    int ButtonAction(size_t index, int button) const;

    // The buttons the card at `index` draws when hovered, left to right, the text its bar shows
    // otherwise, and the bar's colour state. Only a card of the file list without groups draws them.
    std::vector<CardButton> CardButtons(size_t index, wxString *idle_text = nullptr, int *states = nullptr) const;

protected:

    void changedEvent(wxCommandEvent& evt);

    void paintEvent(wxPaintEvent& evt);

    size_t firstItem(wxSize const &size, wxPoint &off);

    wxBitmap createAlphaBitmap(wxSize size, wxColour color, int alpha1, int alpha2);

    wxBitmap createShadowBorder(wxSize size, wxColour color, int radius, int shadow);

    wxBitmap createCircleBitmap(wxSize size, int borderWidth, int percent, wxColour fillColor, wxColour borderColor = wxTransparentColour);

    void render(wxDC &dc);

    void renderContent1(wxDC &dc, wxPoint const &pt, int index, bool hit);

    void renderContent2(wxDC &dc, wxPoint const &pt, int index, bool hit);

    void renderButtons(wxDC &dc, wxArrayString const &texts, wxRect const &rect, size_t hit, int states);

    void renderText(wxDC &dc, wxString const &text, wxRect const &rect, int states);

    void renderText2(wxDC &dc, wxString text, wxRect const &rect);

    void renderIconText(wxDC &dc, ScalableBitmap const & icon, wxString text, wxRect const &rect);

    // some useful events
    void mouseMoved(wxMouseEvent& event);
    void mouseWheelMoved(wxMouseEvent& event);
    void mouseEnterWindow(wxMouseEvent& event);
    void mouseLeaveWindow(wxMouseEvent& event);
    void mouseDown(wxMouseEvent& event);
    void mouseReleased(wxMouseEvent& event);
    void resize(wxSizeEvent& event);

    DECLARE_EVENT_TABLE()

private:
    boost::shared_ptr<PrinterFileSystem> m_file_sys;
    ScalableBitmap m_status_icon;
    wxString m_status_msg;

    ScalableBitmap m_checked_icon;
    ScalableBitmap m_unchecked_icon;
    ScalableBitmap m_model_time_icon;
    ScalableBitmap m_model_weight_icon;
    StateColor     m_buttonBackgroundColor;
    StateColor m_buttonTextColor;

    bool m_hovered = false;
    bool m_pressed = false;

    wxTimer m_timer;
    wxBitmap m_title_mask;
    wxBitmap m_border_mask;
    wxBitmap m_buttons_background;
    wxBitmap m_buttons_background_checked;
    // wxBitmap   m_button_background;

    bool m_selecting = false;
    bool m_show_download = false;
    bool m_show_print = false;
    bool m_show_move = false;
    bool m_show_delete_folder = false;

    enum HitType {
        HIT_NONE,
        HIT_ITEM,
        HIT_ACTION, // implicit HTI_ITEM
        HIT_MODE,
        HIT_STATUS
    };
    int     m_hit_type = HIT_NONE;
    size_t  m_hit_item = size_t(-1);

    int m_scroll_offset = 0;
    int m_row_offset = 0; // 1/4 row height
    int m_row_count = 0; // 1/4 row height
    int m_col_count = 1;
    wxSize m_cell_size;
    wxSize m_border_size;
    wxRect m_content_rect;
};

}}

#endif /* ImageGrid_h */
