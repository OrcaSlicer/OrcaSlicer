#include "ComboBox.hpp"
#include "Label.hpp"

#include "slic3r/GUI/Widgets/TextInput.hpp"
#include <utility>
#include <functional>
#include "slic3r/GUI/Widgets/DropDown.hpp"
#include <wx/clntdata.h>
#include <vector>
#include <string>
#include <wx/arrstr.h>
#include <cstddef>
#include <wx/containr.h>
#include <wx/dcgraph.h>
#include <wx/textctrl.h>
#include <wx/string.h>
#include <wx/gdicmn.h>
#include <wx/event.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"

BEGIN_EVENT_TABLE(ComboBox, TextInput)

EVT_LEFT_DOWN(ComboBox::mouseDown)
EVT_LEFT_DCLICK(ComboBox::mouseDown)
//EVT_MOUSEWHEEL(ComboBox::mouseWheelMoved)
EVT_KEY_DOWN(ComboBox::keyDown)

// catch paint events
END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

static wxWindow *GetScrollParent(wxWindow *pWindow)
{
    wxWindow *pWin = pWindow;
    while (pWin->GetParent()) {
        auto pWin2 = pWin->GetParent();
        if (auto top = dynamic_cast<wxScrollHelper *>(pWin2))
            return dynamic_cast<wxWindow *>(pWin);
        pWin = pWin2;
    }
    return nullptr;
}

ComboBox::ComboBox(wxWindow *parent,
                   wxWindowID      id,
                   const wxString &value,
                   const wxPoint & pos,
                   const wxSize &  size,
                   int             n,
                   const wxString  choices[],
                   long            style)
    : drop(items)
{
    if ((style & wxALIGN_MASK) == 0 && (style & wxCB_READONLY))
        style |= wxALIGN_RIGHT;
    text_off = style & CB_NO_TEXT;
    TextInput::Create(parent, "", value, (style & CB_NO_DROP_ICON) ? "" : "drop_down", pos, size,
                      style | wxTE_PROCESS_ENTER);
    SetSidebarDropdown((style & CB_NO_DROP_ICON) == 0);
    drop.Create(this, style & DD_STYLE_MASK);

    if (style & wxCB_READONLY) {
        GetTextCtrl()->Hide();
        TextInput::SetFont(Label::Body_14);
        TextInput::SetBorderColor(StateColor(std::make_pair(0xDBDBDB, (int) StateColor::Disabled),
            std::make_pair(0x009688, (int) StateColor::Hovered),
            std::make_pair(0xDBDBDB, (int) StateColor::Normal)));
        TextInput::SetBackgroundColor(StateColor(std::make_pair(0xF0F0F1, (int) StateColor::Disabled),
            std::make_pair(0xE5F0EE, (int) StateColor::Focused), // ORCA updated background color for focused item
            std::make_pair(*wxWHITE, (int) StateColor::Normal)));
        TextInput::SetLabelColor(StateColor(
            std::make_pair(0x6B6B6B, (int) StateColor::Disabled), // ORCA: Use same color for disabled text on combo boxes
            std::make_pair(0x262E30, (int) StateColor::Normal)));
    }
    if (auto scroll = GetScrollParent(this))
        scroll->Bind(wxEVT_MOVE, &ComboBox::onMove, this);
    drop.Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &e) {
        SetSelection(e.GetInt());
        e.SetEventObject(this);
        e.SetId(GetId());
        GetEventHandler()->ProcessEvent(e);
    });
    drop.Bind(EVT_DROPDOWN_ITEM_ACTION, [this](wxCommandEvent &e) {
        e.SetEventObject(this);
        e.SetId(GetId());
        GetEventHandler()->ProcessEvent(e);
    });
    drop.Bind(EVT_DISMISS, [this](auto &) {
        drop_down = false;
        wxCommandEvent e(wxEVT_COMBOBOX_CLOSEUP);
        GetEventHandler()->ProcessEvent(e);
    });
    for (int i = 0; i < n; ++i) Append(choices[i]);
}

int ComboBox::GetSelection() const {
    return drop.GetSelection();
}

void ComboBox::SetSelection(int n)
{
    if (n == drop.selection)
        return;
    drop.SetSelection(n);
    SetLabel(drop.GetValue());
    if (drop.selection >= 0 && drop.iconSize.y > 0 && items[drop.selection].icon_textctrl.IsOk()) {
        if (m_keep_drop_arrow) {
            SetIcon("drop_down");
            SetIcon_1(items[drop.selection].icon_textctrl);
        } else {
            SetIcon(items[drop.selection].icon_textctrl);
        }
    } else {
        SetIcon("drop_down");
        if (m_keep_drop_arrow)
            SetIcon_1(wxNullBitmap);
    }

    if (drop.selection >= 0) {
        SetStaticTips(items[drop.selection].text_static_tips, wxNullBitmap);
    } else {
        SetStaticTips(wxEmptyString, wxNullBitmap);
    }

}

void ComboBox::SelectAndNotify(int n) {
    SetSelection(n);
    sendComboBoxEvent();
}

void ComboBox::Rescale()
{
    TextInput::Rescale();
    drop.Rescale();
}

wxString ComboBox::GetValue() const
{
    return drop.GetSelection() >= 0 ? drop.GetValue() : GetLabel();
}

void ComboBox::SetValue(const wxString &value)
{
    drop.SetValue(value);
    SetLabel(value);
    if (drop.selection >= 0 && drop.iconSize.y > 0 && items[drop.selection].icon_textctrl.IsOk()) {
        if (m_keep_drop_arrow) {
            SetIcon("drop_down");
            SetIcon_1(items[drop.selection].icon_textctrl);
        } else {
            SetIcon(items[drop.selection].icon_textctrl);
        }
    } else {
        SetIcon("drop_down");
        if (m_keep_drop_arrow)
            SetIcon_1(wxNullBitmap);
    }

    if (drop.selection >= 0) {
        SetStaticTips(items[drop.selection].text_static_tips, wxNullBitmap);
    } else {
        SetStaticTips(wxEmptyString, wxNullBitmap);
    }
}

void ComboBox::SetLabel(const wxString &value)
{
    if (GetTextCtrl()->IsShown() || text_off)
        GetTextCtrl()->SetValue(value);
    else {
        if (is_replace_text_to_image) {
            auto new_value = value;
            if (new_value.starts_with(replace_text)) {
                new_value.Replace(replace_text, "", false); // replace first text
                TextInput::SetIcon_1(image_for_text);
                TextInput::SetLabel(new_value);
                return;
            }
        }
        TextInput::SetIcon_1("");
        TextInput::SetLabel(value);
    }
}

wxString ComboBox::GetLabel() const
{
    if (GetTextCtrl()->IsShown() || text_off)
        return GetTextCtrl()->GetValue();
    else
        return TextInput::GetLabel();
}

int ComboBox::GetFlag(unsigned int n)
{
    if (n >= items.size())
        return -1;
    return items[n].flag;
}

void ComboBox::SetFlag(unsigned int n, int value) {
    if (n >= items.size()) return;
    items[n].flag = value;
    drop.Invalidate();
}

void ComboBox::SetTextLabel(const wxString& label)
{
    TextInput::SetLabel(label);
}

wxString ComboBox::GetTextLabel() const
{
    return TextInput::GetLabel();
}

bool ComboBox::SetFont(wxFont const& font)
{
    if (HasSidebarStyle())
        return TextInput::SetFont(font);
    if (GetTextCtrl() && GetTextCtrl()->IsShown())
        return GetTextCtrl()->SetFont(font);
    else
        return TextInput::SetFont(font);
}

int ComboBox::Append(const wxString &item, const wxBitmap &bitmap, int style)
{
    if (bitmap.IsOk()) {
        return Append(item, bitmap, nullptr, style);
    }
    return Append(item, wxNullBitmap, nullptr, style);
}

int ComboBox::Append(const wxString &text,
                     const wxBitmap &bitmap,
                     void *          clientData,
                     int style)
{
    if (bitmap.IsOk()) {
        return Append(text, bitmap, wxString{}, clientData, style);
    }
    return Append(text, wxNullBitmap, wxString{}, clientData, style);
}

int ComboBox::Append(const wxString &text, const wxBitmap &bitmap, const wxString &group, void *clientData, int style)
{
    return Append(text, bitmap, group, group, clientData, style);
}

int ComboBox::Append(const wxString &text,
                     const wxBitmap &bitmap,
                     const wxString &group_key,
                     const wxString &group_label,
                     void *clientData,
                     int style)
{
    auto valid_bit_map = bitmap.IsOk() ? bitmap : wxNullBitmap;
    Item item{text, wxEmptyString, valid_bit_map, valid_bit_map, wxNullBitmap, clientData, group_key, group_label};
    item.style = style;
    items.push_back(item);
    SetClientDataType(wxClientData_Void);
    drop.Invalidate();
    return items.size() - 1;
}

int ComboBox::SetItems(const std::vector<DropDown::Item>& the_items)
{
    items = the_items;
    drop.Invalidate();
    return items.size() - 1;
}

void ComboBox::DoClear()
{
    SetIcon("drop_down");
    items.clear();
    drop.Invalidate(true);
}

void ComboBox::DoDeleteOneItem(unsigned int pos)
{
    if (pos >= items.size()) return;
    items.erase(items.begin() + pos);
    drop.Invalidate(true);
}

void ComboBox::ForceDropdownOpen()
{
    if (!IsEnabled() || items.empty())
        return;

    if (!drop_down) {
        drop.need_sync = true;
        drop.messureSize();
        drop.autoPosition();
        drop_down = true;
        drop.Popup(&drop);

        wxCommandEvent e(wxEVT_COMBOBOX_DROPDOWN);
        GetEventHandler()->ProcessEvent(e);
    }
}

void ComboBox::CloseDropdown()
{
    if (drop.IsPopupShown())
        drop.DismissAndNotify();
}

unsigned int ComboBox::GetCount() const { return items.size(); }

void ComboBox::set_replace_text(wxString text, wxString image_name)
{
    replace_text = text;
    image_for_text = image_name;
    is_replace_text_to_image  = true;
}

wxString ComboBox::GetString(unsigned int n) const
{ return n < items.size() ? items[n].text : wxString{}; }

void ComboBox::SetString(unsigned int n, wxString const &value)
{
    if (n >= items.size()) return;
    items[n].text = value;
    drop.Invalidate();
    if (n == drop.GetSelection()) SetLabel(value);
}

wxString ComboBox::GetItemTooltip(unsigned int n) const
{
    if (n >= items.size()) return wxString();
    return items[n].tip;
}

void ComboBox::SetItemTooltip(unsigned int n, wxString const &value) {
    if (n >= items.size()) return;
    items[n].tip = value;
    if (n == drop.GetSelection()) drop.SetToolTip(value);
}

wxString ComboBox::GetItemAlias(unsigned int n) const
{
    if (n >= items.size()) return wxString();
    return items[n].alias;
}

void ComboBox::SetItemAlias(unsigned int n, wxString const &value)
{
    if (n >= items.size()) return;
    items[n].alias = value;
}

void ComboBox::SetItemSubtitle(unsigned int n, const wxString& subtitle)
{
    if (n >= items.size()) return;
    items[n].text_static_tips = subtitle;
    drop.Invalidate();
}

void ComboBox::SetItemStatusProvider(unsigned int n, std::function<DropDown::ItemStatus()> provider)
{
    if (n >= items.size()) return;
    items[n].status_provider = std::move(provider);
    drop.Invalidate();
}

void ComboBox::SetPrinterPopupItemLabel(unsigned int n, const wxString& label)
{
    if (n >= items.size()) return;
    items[n].popup_label = label;
    drop.Invalidate();
}

void ComboBox::SetPrinterPopupItemDestination(unsigned int n, const std::string& destination)
{
    if (n >= items.size()) return;
    items[n].printer_destination = destination;
    drop.Invalidate();
}

wxBitmap ComboBox::GetItemBitmap(unsigned int n) { return items[n].icon; }

void ComboBox::SetItemBitmap(unsigned int n, wxBitmap const &bitmap)
{
    if (n >= items.size()) return;
    items[n].icon = bitmap.IsOk() ? bitmap : wxNullBitmap;
    drop.Invalidate();
}

void ComboBox::SetItemActionBitmap(unsigned int n, wxBitmap const &bitmap)
{
    if (n >= items.size()) return;
    items[n].action_icon = bitmap.IsOk() ? bitmap : wxNullBitmap;
    drop.Invalidate();
}

int ComboBox::DoInsertItems(const wxArrayStringsAdapter &items,
                            unsigned int                 pos,
                            void **                      clientData,
                            wxClientDataType             type)
{
    if (pos > this->items.size()) return -1;
    for (int i = 0; i < items.GetCount(); ++i) {
        Item item { items[i], wxEmptyString, wxNullBitmap, wxNullBitmap, wxNullBitmap, clientData ? clientData[i] : NULL };
        this->items.insert(this->items.begin() + pos, item);
        ++pos;
    }
    drop.Invalidate(true);
    return pos - 1;
}

void *ComboBox::DoGetItemClientData(unsigned int n) const { return n < items.size() ? items[n].data : NULL; }

void ComboBox::DoSetItemClientData(unsigned int n, void *data)
{
    if (n < items.size())
        items[n].data = data;
}

void ComboBox::mouseDown(wxMouseEvent &event)
{
    if (!IsEnabled()) { return; } /*on mac, the event may triggered even disabled*/

    SetFocus();
    if (drop_down) {
        if (drop.HasPrinterPopupStyle())
            drop.DismissAndNotify();
        else
            drop.Hide();
    } else if (!items.empty() && drop.HasDismissLongTime()) {
        drop.autoPosition();
        drop_down = true;
        drop.Popup(&drop);
        wxCommandEvent e(wxEVT_COMBOBOX_DROPDOWN);
        GetEventHandler()->ProcessEvent(e);
    }
}

void ComboBox::mouseWheelMoved(wxMouseEvent &event)
{
    event.Skip();
    if (drop_down) return;
    auto delta = event.GetWheelRotation() < 0 ? 1 : -1;
    unsigned int n = GetSelection() + delta;
    if (n < GetCount()) {
        SetSelection((int) n);
        sendComboBoxEvent();
    }
}

void ComboBox::keyDown(wxKeyEvent& event)
{
    if (drop.HasPrinterPopupStyle() &&
        (event.GetKeyCode() == WXK_UP || event.GetKeyCode() == WXK_DOWN)) {
        ForceDropdownOpen();
        return;
    }
    switch (event.GetKeyCode()) {
        case WXK_RETURN:
        case WXK_SPACE:
            if (drop_down) {
                drop.DismissAndNotify();
            } else if (!items.empty() && drop.HasDismissLongTime()) {
                drop.autoPosition();
                drop_down = true;
                drop.Popup();
                wxCommandEvent e(wxEVT_COMBOBOX_DROPDOWN);
                GetEventHandler()->ProcessEvent(e);
            }
            break;
        case WXK_UP:
        case WXK_DOWN:
        case WXK_LEFT:
        case WXK_RIGHT: {
            // Step over disabled rows: the mouse cannot select them either.
            const int step = (event.GetKeyCode() == WXK_UP || event.GetKeyCode() == WXK_LEFT) ? -1 : 1;
            int       n    = GetSelection() + step;
            while (n >= 0 && n < int(items.size()) && (items[n].style & DD_ITEM_STYLE_DISABLED))
                n += step;
            if (n < 0 || n >= int(items.size()))
                break;
            SetSelection(n);
            sendComboBoxEvent();
            break;
        }
        case WXK_TAB:
            HandleAsNavigationKey(event);
            break;
        default:
            event.Skip();
            break;
    }
}

void ComboBox::onMove(wxMoveEvent &event)
{
    event.Skip();
    if (drop.HasPrinterPopupStyle())
        CloseDropdown();
    else
        drop.Hide();
}

void ComboBox::OnEdit()
{
    auto value = GetTextCtrl()->GetValue();
    SetValue(value);
}

#ifdef __WIN32__

WXLRESULT ComboBox::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    if (nMsg == WM_GETDLGCODE) {
        return DLGC_WANTALLKEYS;
    }
    return TextInput::MSWWindowProc(nMsg, wParam, lParam);
}

#endif

void ComboBox::sendComboBoxEvent()
{
    wxCommandEvent event(wxEVT_COMBOBOX, GetId());
    event.SetEventObject(this);
    event.SetInt(drop.GetSelection());
    event.SetString(drop.GetValue());
    GetEventHandler()->ProcessEvent(event);
}
