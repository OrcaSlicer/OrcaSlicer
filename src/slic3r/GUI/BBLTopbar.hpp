#pragma once

#include "wx/wxprec.h"
#include "wx/aui/auibar.h"

#include "SelectMachine.hpp"

#include <wx/control.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include "slic3r/GUI/DeviceCore/DevDefs.h"

class wxFrame;
class wxMenuEvent;
class wxMenuItem;
class wxMouseCaptureLostEvent;
class wxMouseEvent;
class wxWindow;

class CenteredTitle : public wxControl
{
public:
    CenteredTitle(wxWindow* parent);
    void SetTitle(const wxString& title);

    wxSize DoGetBestSize() const override;

protected:
#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

private:
    wxString m_title;
};

class BBLTopbar : public wxAuiToolBar
{
public:
    // `is_titlebar`: also shows the title and the window buttons.
    explicit BBLTopbar(wxFrame* parent, bool is_titlebar = true);
    void Init(wxFrame *parent);
    ~BBLTopbar();
    void UpdateToolbarWidth(int width);
    void Rescale();
    void OnIconize(wxAuiToolBarEvent& event);
    void OnFullScreen(wxAuiToolBarEvent& event);
    void OnCloseFrame(wxAuiToolBarEvent& event);
    void OnFileToolItem(wxAuiToolBarEvent& evt);
    void OnDropdownToolItem(wxAuiToolBarEvent& evt);
    void OnCalibToolItem(wxAuiToolBarEvent &evt);
    void OnMouseLeftDClock(wxMouseEvent& mouse);
    void OnMouseLeftDown(wxMouseEvent& event);
    void OnMouseLeftUp(wxMouseEvent& event);
    void OnMouseMotion(wxMouseEvent& event);
    void OnMouseCaptureLost(wxMouseCaptureLostEvent& event);
    void OnOpenProject(wxAuiToolBarEvent& event);
    void OnSaveProject(wxAuiToolBarEvent& event);
    void OnUndo(wxAuiToolBarEvent& event);
    void OnRedo(wxAuiToolBarEvent& event);
    void OnModelStoreClicked(wxAuiToolBarEvent& event);

    wxAuiToolBarItem* FindToolByCurrentPosition();
	
    void SetFileMenu(wxMenu* file_menu);
    wxMenu* GetFileMenu() { return m_file_menu; }
    void AddDropDownSubMenu(wxMenu* sub_menu, const wxString& title);
    void AddDropDownMenuItem(wxMenuItem* menu_item);
    wxMenu *GetTopMenu();
    wxMenu *GetCalibMenu();
    void SetTitle(wxString title);
    void SetMaximizedSize();
    void SetWindowSize();

    void EnableUndoRedoItems();
    void DisableUndoRedoItems();
    void EnableUndoRedo(bool undo, bool redo);

    void SaveNormalRect();

    void ShowCalibrationButton(bool show = true);
    // Whether the File and Calibration buttons show their text next to the icon.
    void ShowLabels(bool show);

    void sys_color_changed();

protected:
#ifdef __WXMSW__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

private:
    wxFrame* m_frame;
    const bool m_is_titlebar;
    wxAuiToolBarItem* m_file_menu_item;
    wxAuiToolBarItem* m_dropdown_menu_item;
    wxRect m_normalRect;
    wxPoint m_delta;
    wxPoint m_last_mouse_position{wxDefaultPosition};
    wxMenu m_top_menu;
    wxMenu* m_file_menu;
    wxMenu m_calib_menu;
    
    CenteredTitle*    m_title_ctrl { nullptr };
    wxString          m_titleText;

    
    wxAuiToolBarItem* m_undo_item;
    wxAuiToolBarItem* m_redo_item;
    wxAuiToolBarItem* m_calib_item;
    wxAuiToolBarItem* maximize_btn{nullptr}; // null unless the bar is the title bar


    wxBitmap maximize_bitmap;
    wxBitmap window_bitmap;

    int m_toolbar_h;

    bool m_labels_shown{true};

    bool is_title(wxAuiToolBarItem& item) const;
    void ProcessToolClick(wxMouseEvent& event);
    void PopupToolMenu(int tool_id, wxMenu& menu);
};
