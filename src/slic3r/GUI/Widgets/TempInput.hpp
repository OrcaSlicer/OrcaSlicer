#ifndef slic3r_GUI_TempInput_hpp_
#define slic3r_GUI_TempInput_hpp_

#include "../wxExtensions.hpp"
#include <wx/anybutton.h>
#include <wx/event.h>
#include <wx/containr.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <wx/string.h>
#include <wx/popupwin.h>
#include <string>
#include <wx/checklst.h>
#include <wx/dc.h>
#include <wx/textctrl.h>
#include <wx/stattext.h>
#include "StaticBox.hpp"

#include <optional>
#include <unordered_set>

class wxDC;
class wxPopupTransientWindow;
class wxStaticText;
class wxWindow;

wxDECLARE_EVENT(wxCUSTOMEVT_SET_TEMP_FINISH, wxCommandEvent);

enum TempInputType {
    TEMP_OF_MAIN_NOZZLE_TYPE,
    TEMP_OF_DEPUTY_NOZZLE_TYPE,
    TEMP_OF_NORMAL_TYPE,
    TEMP_OF_TOOLHEAD_NOZZLE_TYPE // one toolhead of several, with a badge naming it (SetBadgeText)
};

class TempInput : public wxNavigationEnabled<StaticBox>
{
    bool   hover;

    bool           m_read_only{false};
    bool           m_on_changing {false};
    // The text Enter sent since the field took the focus: leaving the field sends it only if it changed after.
    std::optional<wxString> m_sent_on_enter;
    wxSize         labelSize;
    ScalableBitmap normal_icon;
    ScalableBitmap actice_icon;
    ScalableBitmap degree_icon;
    ScalableBitmap round_scale_hint_icon;/*the size hint of icon, use to compute size*/

    StateColor   label_color;
    StateColor   text_color;

    wxTextCtrl *  text_ctrl;
    wxStaticText *warning_text;

    int  max_temp     = 0;
    int  min_temp     = 0;
    std::unordered_set<int> additional_temps;
    bool warning_mode = false;
    TempInputType m_input_type = TEMP_OF_NORMAL_TYPE;
    wxString      m_display_id_text; // optional badge (T1, T2, ...) beside the icon
    wxString      m_badge_text;        // TEMP_OF_TOOLHEAD_NOZZLE_TYPE only
    bool          m_badge_active{false};
    int           m_extruder_id{0};
    wxString      m_settled_text; // the target last shown or sent; the text differs while the user is typing another

    // Badge shown over the round icon: L/R for Bambu's main/deputy nozzle, or the explicit tool id.
    wxString badge_text() const;
    bool     has_tool_id_badge() const
    {
        return m_input_type == TEMP_OF_NORMAL_TYPE && !m_display_id_text.IsEmpty();
    }
    int      badge_width(wxDC &dc) const;

    int              padding_left    = 0;
    static const int TempInputWidth  = 200;
    static const int TempInputHeight = 50;
public:
    enum WarningType {
        WARNING_TOO_HIGH,
        WARNING_TOO_LOW,
        WARNING_UNKNOWN,
    };

    TempInput();

    TempInput(wxWindow *     parent,
              int            type,
              wxString       text,
              TempInputType  input_type,
              wxString       label       = "",
              wxString       normal_icon = "",
              wxString       actice_icon = "",
              const wxPoint &pos         = wxDefaultPosition,
              const wxSize & size        = wxDefaultSize,
              long           style       = 0);

public:
    void Create(wxWindow *     parent,
                wxString       text,
                wxString       label       = "",
                wxString       normal_icon = "",
                wxString       actice_icon = "",
                const wxPoint &pos         = wxDefaultPosition,
                const wxSize & size        = wxDefaultSize,
                long           style       = 0);


    wxPopupTransientWindow *wdialog{nullptr};
    int  temp_type;
    bool actice = false;
    wxString                currentTemp;


    wxString erasePending(wxString &str);

    void SetTagTemp(int temp);
    void SetTagTemp(wxString temp);

    void SetCurrTemp(int temp);
    void SetCurrTemp(wxString temp);
    void SetCurrType(TempInputType type);

    // TEMP_OF_TOOLHEAD_NOZZLE_TYPE: the badge text ("T1"), and the toolhead's id, which wxCUSTOMEVT_SET_TEMP_FINISH carries
    void SetBadgeText(const wxString& text);
    void SetBadgeActive(bool active); // the active toolhead's badge is highlighted
    void SetExtruderId(int id) { m_extruder_id = id; }
    int  GetExtruderId() const { return m_extruder_id; }

    bool AllisNum(std::string str);
    void SetFinish();
    // Whether the user has typed a target that is not sent yet, which a status update must not overwrite
    bool IsEditing() const { return text_ctrl->HasFocus() && text_ctrl->GetValue() != m_settled_text; }
    void Warning(bool warn, WarningType type = WARNING_UNKNOWN);
    void SetIconActive();
    void SetIconNormal();

   void SetReadOnly(bool ro) { m_read_only = ro; }

    void SetMaxTemp(int temp);
    void SetMinTemp(int temp);
    void AddTemp(int temp) { additional_temps.insert(temp); };

    int GetType() { return temp_type; }

    wxString GetTagTemp() { return text_ctrl->GetValue(); }
    wxString GetCurrTemp() { return GetLabel(); }
    int get_max_temp() { return max_temp; }
    int get_min_temp() const { return min_temp; }
    void SetLabel(const wxString &label) override;
    // Tool identity shown in the round badge (for printers with more than two toolheads).
    void SetDisplayIdText(const wxString &text);

    void SetTextColor(StateColor const &color);

    void SetLabelColor(StateColor const &color);

    virtual void Rescale();

    virtual bool Enable(bool enable = true) override;

    virtual void SetMinSize(const wxSize &size) override;

    wxTextCtrl *GetTextCtrl() { return text_ctrl; }

    wxTextCtrl const *GetTextCtrl() const { return text_ctrl; }

    bool  IsOnChanging() const { return m_on_changing; }
    void  SetOnChanging() { m_on_changing = true; }
    void  ReSetOnChanging() { m_on_changing = false; }

protected:
    virtual void DoSetSize(int x, int y, int width, int height, int sizeFlags = wxSIZE_AUTO) override;

    void DoSetToolTipText(wxString const &tip) override;

private:
    void ResetWaringDlg();
    bool CheckIsValidVal(bool show_warning);

    void paintEvent(wxPaintEvent &evt);

    void render(wxDC &dc);

	void messureMiniSize();
    void messureSize();
    // The width the badge or round icon takes before the current temperature, without the gap after it

    // some useful events
    void mouseMoved(wxMouseEvent &event);
    void mouseWheelMoved(wxMouseEvent &event);
    void mouseEnterWindow(wxMouseEvent &event);
    void mouseLeaveWindow(wxMouseEvent &event);
    void keyPressed(wxKeyEvent &event);
    void keyReleased(wxKeyEvent &event);

    DECLARE_EVENT_TABLE()
};

#endif // !slic3r_GUI_TempInput_hpp_
