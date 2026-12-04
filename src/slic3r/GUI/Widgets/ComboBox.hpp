#ifndef slic3r_GUI_ComboBox_hpp_
#define slic3r_GUI_ComboBox_hpp_

#include "TextInput.hpp"
#include "DropDown.hpp"
#include <wx/containr.h>
#include <wx/ctrlsub.h>
#include <vector>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/gdicmn.h>
#include <cstddef>
#include <wx/arrstr.h>
#include <wx/clntdata.h>
#include <wx/event.h>
#include <functional>
#include <string>
#include <utility>

#define CB_NO_DROP_ICON DD_NO_CHECK_ICON
#define CB_NO_TEXT DD_NO_TEXT

class ComboBox : public wxWindowWithItems<TextInput, wxItemContainer>
{
    typedef DropDown::Item Item;
    std::vector<Item>      items;

    DropDown               drop;
    bool     drop_down = false;
    bool     text_off = false;
    bool     is_replace_text_to_image = false;
    bool     m_keep_drop_arrow = false;  // When true, item icon goes to icon_1, keeping drop_down arrow
    wxString replace_text;
    wxString image_for_text;

public:
    ComboBox(wxWindow *      parent,
             wxWindowID      id,
             const wxString &value     = wxEmptyString,
             const wxPoint & pos       = wxDefaultPosition,
             const wxSize &  size      = wxDefaultSize,
             int             n         = 0,
             const wxString  choices[] = NULL,
             long            style     = 0);

    DropDown & GetDropDown() { return drop; }

    void SetPrinterPopupStyle(bool enabled = true) { drop.SetPrinterPopupStyle(enabled); }
    bool HasPrinterPopupStyle() const { return drop.HasPrinterPopupStyle(); }
    void SetPrinterPopupActions(std::function<void()> edit, std::function<void()> manage)
    { drop.SetPrinterPopupActions(std::move(edit), std::move(manage)); }
    void SetPrinterPopupFooterIndex(int index) { drop.SetPrinterPopupFooterIndex(index); }
    void SetPrinterPopupAnchor(wxWindow* anchor) { drop.SetPrinterPopupAnchor(anchor); }

    // When true, item icon is shown as icon_1 (secondary), preserving drop_down arrow.
    // Note: item bitmaps are set via raw wxBitmap (not ScalableBitmap), so they won't
    // auto-rescale on DPI change. Caller should recreate items after DPI change.
    void SetKeepDropArrow(bool keep) { m_keep_drop_arrow = keep; }

    virtual bool SetFont(wxFont const & font) override;

public:
    int Append(const wxString &item, const wxBitmap &bitmap = wxNullBitmap, int item_style = 0);
    int Append(const wxString &item, const wxBitmap &bitmap, void *clientData, int item_style = 0);
    int Append(const wxString &item, const wxBitmap &bitmap, const wxString &group, void *clientData = nullptr, int item_style = 0);
    int Append(const wxString& item,
               const wxBitmap& bitmap,
               const wxString& group_key,
               const wxString& group_label,
               void* clientData = nullptr,
               int item_style   = 0);

    int SetItems(const std::vector<DropDown::Item>& the_items);

    void set_replace_text(wxString text, wxString image_name);
    unsigned int GetCount() const override;

    int  GetSelection() const override;

    void SetSelection(int n) override;

    void SelectAndNotify(int n);

    virtual void Rescale() override;

    wxString GetValue() const;
    void     SetValue(const wxString &value);

    void SetLabel(const wxString &label) override;
    wxString GetLabel() const override;

    int GetFlag(unsigned int n);
    void SetFlag(unsigned int n, int value);

    void SetTextLabel(const wxString &label);
    wxString GetTextLabel() const;

    wxString GetString(unsigned int n) const override;
    void     SetString(unsigned int n, wxString const &value) override;

    wxString GetItemTooltip(unsigned int n) const;
    void     SetItemTooltip(unsigned int n, wxString const &value);

    wxString GetItemAlias(unsigned int n) const;
    void     SetItemAlias(unsigned int n, wxString const &value);
    void SetItemSubtitle(unsigned int n, const wxString& subtitle);
    void SetItemStatusProvider(unsigned int n, std::function<DropDown::ItemStatus()> provider);
    void SetPrinterPopupItemDestination(unsigned int n, const std::string& destination);
    void SetPrinterPopupItemLabel(unsigned int n, const wxString& label);

    wxBitmap GetItemBitmap(unsigned int n);
    void     SetItemBitmap(unsigned int n, wxBitmap const &bitmap);
    void     SetItemActionBitmap(unsigned int n, wxBitmap const &bitmap);
    bool     is_drop_down(){return drop_down;}
    void     DeleteOneItem(unsigned int pos) { DoDeleteOneItem(pos); }

    void ForceDropdownOpen();
    void CloseDropdown();

protected:
    virtual int  DoInsertItems(const wxArrayStringsAdapter &items,
                               unsigned int                 pos,
                               void **                      clientData,
                               wxClientDataType             type) override;
    virtual void DoClear() override;

    void DoDeleteOneItem(unsigned int pos) override;

    void *DoGetItemClientData(unsigned int n) const override;
    void  DoSetItemClientData(unsigned int n, void *data) override;

    void OnEdit() override;

    void sendComboBoxEvent();

#ifdef __WIN32__
    WXLRESULT MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

private:

    // some useful events
    void mouseDown(wxMouseEvent &event);
    void mouseWheelMoved(wxMouseEvent &event);
    void keyDown(wxKeyEvent &event);
    void onMove(wxMoveEvent &event);

    DECLARE_EVENT_TABLE()
};

#endif // !slic3r_GUI_ComboBox_hpp_
