#include "libslic3r/Config.hpp"
#include "UiInspector.hpp"

#include "CanvasTarget.hpp"
#include "McpTools.hpp"
#include "WindowNames.hpp"
#include "ModalTracker.hpp"
#include "ScreenCapture.hpp"
#include "WindowControl.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/BBLTopbar.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/CommandTypes.hpp"
#include "slic3r/GUI/CustomHitTargets.hpp"
#include "slic3r/GUI/GLCanvas3D.hpp"
#include "slic3r/GUI/ExtraRenderers.hpp"
#include "slic3r/GUI/GLToolbar.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_ObjectList.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/ImageGrid.h"
#include "slic3r/GUI/Gizmos/GLGizmoBase.hpp"
#include "slic3r/GUI/Gizmos/GLGizmoPainterBase.hpp"
#include "slic3r/GUI/Gizmos/GLGizmoSVG.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/Jobs/Worker.hpp"
#include "slic3r/GUI/KeyChord.hpp"
#include "slic3r/GUI/MainFrame.hpp"
#include "slic3r/GUI/MeshUtils.hpp"
#include "slic3r/GUI/ObjectDataViewModel.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/GUI/Plater.hpp"
#include "slic3r/GUI/SceneRaycaster.hpp"
#include "slic3r/GUI/Selection.hpp"
#include "slic3r/GUI/SyntheticInput.hpp"
#include "slic3r/GUI/Widgets/Button.hpp"
#include "slic3r/GUI/Widgets/CheckBox.hpp"
#include "slic3r/GUI/Widgets/SideButton.hpp"
#include "slic3r/GUI/Widgets/ComboBox.hpp"
#include "slic3r/GUI/Widgets/DropDown.hpp"
#include "slic3r/GUI/Widgets/LabeledCheckBox.hpp"
#include "slic3r/GUI/Widgets/RadioBox.hpp"
#include "slic3r/GUI/Widgets/RadioGroup.hpp"
#include "slic3r/GUI/Widgets/SpinInput.hpp"
#include "slic3r/GUI/Widgets/StepCtrl.hpp"
#include "slic3r/GUI/Widgets/SwitchButton.hpp"
#include "slic3r/GUI/Widgets/TabCtrl.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "libslic3r/AABBMesh.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"
#include "UiRefs.hpp"
#include "WebPages.hpp"
#ifdef SLIC3R_CAD
#include "slic3r/GUI/CAD/DesignCanvas.hpp"
#include "slic3r/GUI/CAD/DesignPanel.hpp"
#include "slic3r/GUI/CAD/DesignRowList.hpp"
#endif

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <wx/anybutton.h>
#include <wx/app.h>
#include <wx/button.h>
#include <wx/chartype.h>
#include <wx/checkbox.h>
#include <wx/checklst.h>
#include <wx/choice.h>
#include <wx/combobox.h>
#include <wx/ctrlsub.h>
#include <wx/dataview.h>
#include <wx/defs.h>
#include <wx/dialog.h>
#include <wx/dvrenderers.h>
#include <wx/event.h>
#include <wx/evtloop.h>
#include <wx/gdicmn.h>
#include <wx/glcanvas.h>
#include <wx/grid.h>
#include <wx/kbdstate.h>
#include <wx/listbase.h>
#include <wx/listbox.h>
#include <wx/listctrl.h>
#include <wx/menu.h>
#include <wx/mousestate.h>
#include <wx/notebook.h>
#include <wx/popupwin.h>
#include <wx/radiobut.h>
#include <wx/scrolwin.h>
#include <wx/simplebook.h>
#include <wx/slider.h>
#include <wx/spinbutt.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/tglbtn.h>
#include <wx/toplevel.h>
#include <wx/arrstr.h>
#include <wx/aui/floatpane.h>
#include <wx/bookctrl.h>
#include <wx/tracker.h>
#include <wx/utils.h>
#include <wx/variant.h>
#include <wx/weakref.h>
#include <wx/webview.h>
#include <wx/window.h>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI { namespace Mcp {

using nlohmann::json;

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string short_class(const wxWindow* w)
{
    std::string c = class_name(w);
    if (const auto lt = c.find('<'); lt != std::string::npos)
        c = c.substr(0, lt);
    if (const auto colon = c.rfind("::"); colon != std::string::npos)
        c = c.substr(colon + 2);
    return c;
}

// A name wx gives every window of a class, or the window's class itself: it says nothing.
bool is_default_name(const std::string& name, const wxWindow* w)
{
    // wx's *NameStr defaults (wxPanelNameStr, wxGaugeNameStr, wxStaticBoxNameStr...) and Orca's own.
    static const std::set<std::string> defaults{
        "panel",        "frame",         "dialog",         "button",      "text",          "staticText",  "checkbox",     "check",
        "radioButton",  "radioBox",      "comboBox",       "choice",      "listBox",       "GLCanvas",    "notebook",     "wxSpinCtrl",
        "wxSpinCtrlDouble", "wxSpinButton", "slider",      "scrollBar",   "scrolledWindow", "bitmapButton", "toggle",     "staticBitmap",
        "staticBox",    "groupBox",      "gauge",          "hyperlink",   "dataviewCtrl",  "listCtrl",    "treeCtrl",     "grid",
        "htmlWindow",   "richText",      "searchCtrl",     "filepicker",  "dirpicker",     "colourpicker", "fontpicker",  "calendar",
        "datectrl",     "timectrl",      "webView",        "wxWebView",   "staticLine",    "splitter",    "toolbar",      "statusBar",
        "control",      "auiToolBar",    "simplebook",     "book",        "listbook",      "choicebook",  "treebook",     "toolbook",
        "collapsiblePane", "animationctrl", "activityindicator", "wxHeaderCtrl", "mediaCtrl", ""};
    return defaults.count(name) != 0 || name == short_class(w);
}

} // namespace

std::string kind_of(wxWindow* w)
{
    if (dynamic_cast<wxPopupWindow*>(w) != nullptr)
        return "popup";
    if (dynamic_cast<wxDialog*>(w) != nullptr)
        return "dialog";
    if (dynamic_cast<wxTopLevelWindow*>(w) != nullptr)
        return "window";
    if (dynamic_cast<wxGLCanvas*>(w) != nullptr)
        return "canvas";
    if (dynamic_cast<wxWebView*>(w) != nullptr)
        return "webview";
    if (dynamic_cast<::Button*>(w) != nullptr || dynamic_cast<wxButton*>(w) != nullptr || dynamic_cast<::SideButton*>(w) != nullptr)
        return "button";
    // A LabeledCheckBox is one checkbox with its own label, not the CheckBox and the label it is made of.
    if (dynamic_cast<wxCheckBox*>(w) != nullptr || dynamic_cast<::LabeledCheckBox*>(w) != nullptr)
        return "checkbox";
    if (dynamic_cast<wxBitmapToggleButton*>(w) != nullptr || dynamic_cast<wxToggleButton*>(w) != nullptr)
        return "toggle";
    if (dynamic_cast<wxRadioButton*>(w) != nullptr)
        return "radio";
    if (dynamic_cast<::ComboBox*>(w) != nullptr || dynamic_cast<wxComboBox*>(w) != nullptr)
        return "combo";
    if (dynamic_cast<wxChoice*>(w) != nullptr)
        return "choice";
    if (dynamic_cast<::SpinInput*>(w) != nullptr || dynamic_cast<wxSpinCtrl*>(w) != nullptr || dynamic_cast<wxSpinCtrlDouble*>(w) != nullptr)
        return "spin";
    if (dynamic_cast<::TextInput*>(w) != nullptr || dynamic_cast<wxTextCtrl*>(w) != nullptr)
        return "text";
    if (dynamic_cast<wxSlider*>(w) != nullptr)
        return "slider";
    if (dynamic_cast<wxListBox*>(w) != nullptr || dynamic_cast<wxDataViewCtrl*>(w) != nullptr || dynamic_cast<wxGrid*>(w) != nullptr ||
        dynamic_cast<wxListCtrl*>(w) != nullptr)
        return "list";
#ifdef SLIC3R_CAD
    if (dynamic_cast<DesignRowList*>(w) != nullptr)
        return "list";
#endif
    if (is_row_list(w))
        return "list";
    if (dynamic_cast<wxBookCtrlBase*>(w) != nullptr)
        return "tabs";
    if (dynamic_cast<wxStaticText*>(w) != nullptr)
        return "label";
    // Custom-drawn controls (Orca's StaticBox family and the like) show a label but have no
    // class of their own here. Windows gives a window created without a label its name as its text,
    // so a label that is the window's own default name (a bare panel's "panel") is none.
    const wxString label = w->GetLabel();
    if (w->GetChildren().empty() && !label.empty() && !(label == w->GetName() && is_default_name(into_u8(label), w)))
        return "control";
    return {};
}

namespace {

wxTextEntry* text_entry(wxWindow* w)
{
    if (dynamic_cast<::ComboBox*>(w) != nullptr)
        return nullptr; // a TextInput too, but its value is the selection
    if (auto* ti = dynamic_cast<::TextInput*>(w))
        return ti->GetTextCtrl();
    return dynamic_cast<wxTextEntry*>(w);
}

// A wxBookCtrlBase whose pages a person picks by their titles; a wxSimplebook shows none.
bool has_page_titles(const wxBookCtrlBase& book)
{
    if (dynamic_cast<const wxSimplebook*>(&book) != nullptr)
        return false;
    for (size_t i = 0; i < book.GetPageCount(); ++i)
        if (!book.GetPageText(i).empty())
            return true;
    return false;
}

} // namespace

SelectorOption selector_option(wxWindow* w)
{
    if (dynamic_cast<::Button*>(w) == nullptr || w->GetParent() == nullptr)
        return {};
    wxWindow* parent = w->GetParent();
    if (auto* group = dynamic_cast<::RadioGroup*>(parent)) {
        // Its options' labels are its buttons, in order, each beside its radio icon.
        int index = 0;
        for (wxWindow* child : group->GetChildren()) {
            if (child == w)
                return {group, index, group->GetSelection() == index};
            if (dynamic_cast<::Button*>(child) != nullptr)
                ++index;
        }
        return {};
    }
    if (auto* tabs = dynamic_cast<::TabCtrl*>(parent)) {
        for (unsigned int i = 0; i < tabs->GetCount(); ++i)
            if (tabs->GetItemButton(i) == w)
                return {tabs, int(i), tabs->GetSelection() == int(i)};
        return {};
    }
    // A MultiSwitchButton keeps its option buttons in a scrolled window of its own.
    if (auto* multi = dynamic_cast<::MultiSwitchButton*>(parent->GetParent())) {
        for (unsigned int i = 0; i < multi->GetCount(); ++i)
            if (multi->GetButton(i) == w)
                return {multi, int(i), multi->GetSelection() == int(i)};
    }
    return {};
}

std::string selector_option_label(wxWindow* button)
{
    wxString label = wxStripMenuCodes(button->GetLabel());
    if (label.Trim().Trim(false).empty())
        label = button->GetToolTipText().BeforeFirst('\n');
    label.Replace("\n", " ");
    return into_u8(label);
}

std::optional<SelectorChoices> selector_choices(wxWindow* w)
{
    SelectorChoices out;
    auto option = [](wxWindow* button) { return button != nullptr ? selector_option_label(button) : std::string(); };
    if (auto* group = dynamic_cast<::RadioGroup*>(w)) {
        for (wxWindow* child : group->GetChildren())
            if (dynamic_cast<::Button*>(child) != nullptr)
                out.options.push_back(option(child));
        out.selected = group->GetSelection();
    } else if (auto* tabs = dynamic_cast<::TabCtrl*>(w)) {
        for (unsigned int i = 0; i < tabs->GetCount(); ++i)
            out.options.push_back(option(tabs->GetItemButton(i)));
        out.selected = tabs->GetSelection();
    } else if (auto* multi = dynamic_cast<::MultiSwitchButton*>(w)) {
        for (unsigned int i = 0; i < multi->GetCount(); ++i)
            out.options.push_back(option(multi->GetButton(i)));
        out.selected = multi->GetSelection();
    } else if (auto* sw = dynamic_cast<::SwitchButton*>(w); sw != nullptr && !sw->GetLabelAt(0).empty()) {
        out.options  = {into_u8(sw->GetLabelAt(0)), into_u8(sw->GetLabelAt(1))};
        out.selected = sw->GetValue() ? 1 : 0;
    } else if (auto* book = dynamic_cast<wxBookCtrlBase*>(w); book != nullptr && has_page_titles(*book)) {
        for (size_t i = 0; i < book->GetPageCount(); ++i)
            out.options.push_back(into_u8(book->GetPageText(i)));
        out.selected = book->GetSelection();
    } else
        return std::nullopt;
    return out;
}

std::string value_of(wxWindow* w)
{
    if (auto* web = dynamic_cast<wxWebView*>(w))
        return redact_url(into_u8(web->GetCurrentURL()));
    // A switch with a label at each end shows which one it is on.
    if (auto* sw = dynamic_cast<::SwitchButton*>(w); sw != nullptr && !sw->GetLabelAt(0).empty())
        return into_u8(sw->GetLabelAt(sw->GetValue() ? 1 : 0));
    if (auto* spin = dynamic_cast<::SpinInput*>(w))
        return std::to_string(spin->GetValue());
    if (auto* spin = dynamic_cast<wxSpinCtrl*>(w))
        return std::to_string(spin->GetValue());
    if (auto* spin = dynamic_cast<wxSpinCtrlDouble*>(w))
        return std::to_string(spin->GetValue());
    if (auto* slider = dynamic_cast<wxSlider*>(w))
        return std::to_string(slider->GetValue());
    if (auto* items = dynamic_cast<wxItemContainer*>(w); items != nullptr && dynamic_cast<wxListBox*>(w) == nullptr) {
        const int sel = items->GetSelection();
        if (sel != wxNOT_FOUND)
            return into_u8(items->GetString(unsigned(sel)));
    }
    if (wxTextEntry* te = text_entry(w))
        return into_u8(te->GetValue());
    return {};
}

wxWindow* check_part(wxWindow* w)
{
    if (dynamic_cast<::LabeledCheckBox*>(w) != nullptr)
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<::CheckBox*>(child) != nullptr)
                return child;
    return w;
}

int checked_of(wxWindow* w)
{
    if (wxWindow* check = check_part(w); check != w)
        return checked_of(check);
    if (const SelectorOption option = selector_option(w); option.selector != nullptr)
        return option.selected ? 1 : 0;
    if (auto* c = dynamic_cast<wxCheckBox*>(w)) {
        if (c->Is3State() && c->Get3StateValue() == wxCHK_UNDETERMINED)
            return 2;
        return c->GetValue() ? 1 : 0;
    }
    // A setting's checkbox shows neither state while the setting is unset (a nullable bool).
    if (auto* c = dynamic_cast<::CheckBox*>(w); c != nullptr && c->IsHalfChecked())
        return 2;
    if (auto* t = dynamic_cast<wxBitmapToggleButton*>(w))
        return t->GetValue() ? 1 : 0;
    if (auto* t = dynamic_cast<wxToggleButton*>(w))
        return t->GetValue() ? 1 : 0;
    if (auto* r = dynamic_cast<wxRadioButton*>(w))
        return r->GetValue() ? 1 : 0;
    return -1;
}

namespace {

// The text left of a control on its row: how Orca's forms label their fields.
std::string row_label(wxWindow* w)
{
    wxWindow* parent = w->GetParent();
    if (parent == nullptr)
        return {};
    const wxRect r  = w->GetRect();
    const int    cy = r.y + r.height / 2;
    wxWindow*    best    = nullptr;
    int          best_dx = INT_MAX;
    for (wxWindow* sib : parent->GetChildren()) {
        if (sib == w || !sib->IsShown() || sib->GetLabel().Trim().empty())
            continue;
        if (dynamic_cast<wxStaticText*>(sib) == nullptr && kind_of(sib) != "control")
            continue;
        const wxRect s = sib->GetRect();
        if (s.GetRight() > r.x || cy < s.y || cy > s.GetBottom())
            continue;
        if (r.x - s.GetRight() < best_dx) {
            best_dx = r.x - s.GetRight();
            best    = sib;
        }
    }
    if (best == nullptr)
        return {};
    wxString label = best->GetLabel();
    label.Replace("\n", " ");
    return into_u8(label.Trim().Trim(false));
}

} // namespace

std::string option_label(const std::string& key)
{
    const ConfigOptionDef* def = print_config_def.get(key.substr(0, key.find('[')));
    return def == nullptr || def->label.empty() ? std::string() : into_u8(_(def->label));
}

std::string label_of(wxWindow* w)
{
    // A popup has no title, and a drop-down list's tooltip is the hovered item's.
    if (dynamic_cast<wxPopupWindow*>(w) != nullptr)
        return {};
    // A selector's option by the name the dialog message and label lookup give it, in full.
    if (selector_option(w).selector != nullptr)
        return selector_option_label(w);
    if (auto* tlw = dynamic_cast<wxTopLevelWindow*>(w))
        return into_u8(tlw->GetTitle());
    // Input fields are named by the setting they edit or the label on their row; their own label is
    // a unit ("mm") or nothing.
    const std::string kind = kind_of(w);
    if (kind == "text" || kind == "spin" || kind == "combo" || kind == "choice" || kind == "slider" || kind == "toggle" ||
        ((kind == "checkbox" || kind == "radio") && w->GetLabel().Trim().empty())) {
        if (const std::string key = option_key_of(w); !key.empty())
            if (std::string l = option_label(key); !l.empty())
                return l;
        if (std::string l = row_label(w); !l.empty())
            return l;
    }
    // A text field with neither takes its hint less the closing dots, before a text control's GetLabel() (its text on
    // Windows) and its tooltip, after a TextInput's own label (a unit); a TextInput's inner field takes none.
    const bool own_label = dynamic_cast<::TextInput*>(w) != nullptr && !w->GetLabel().Trim().empty();
    if (kind == "text" && !own_label && dynamic_cast<::TextInput*>(w->GetParent()) == nullptr)
        if (wxTextEntry* te = text_entry(w); te != nullptr && !te->GetHint().Trim().empty()) {
            wxString hint = te->GetHint().Trim(), bare;
            return into_u8(hint.EndsWith("...", &bare) || hint.EndsWith(wxString::FromUTF8("\xE2\x80\xA6"), &bare) ? bare : hint);
        }
    wxString label = w->GetLabel();
    if (label.Trim().Trim(false).empty() && dynamic_cast<wxStaticText*>(w) == nullptr) {
        // Icon buttons say what they do in their tooltip.
        label = w->GetToolTipText().BeforeFirst('\n');
        if (label.StartsWith(_L("parameter name") + ": "))
            label.clear();
    }
    label.Replace("\n", " ");
    return into_u8(wxStripMenuCodes(label));
}

// Orca's setting fields have a "parameter name: <option key>" line in their tooltip.
std::string option_key_of(wxWindow* w)
{
    auto from_tooltip = [](wxWindow* x) -> std::string {
        const wxString prefix = _L("parameter name") + ": ";
        for (const wxString& line : wxSplit(x->GetToolTipText(), '\n', '\0')) {
            if (!line.StartsWith(prefix))
                continue;
            const std::string key = into_u8(line.Mid(prefix.length()).Trim());
            const bool ok = !key.empty() && std::all_of(key.begin(), key.end(), [](unsigned char c) {
                return std::isalnum(c) || c == '_' || c == '[' || c == ']';
            });
            return ok ? key : std::string();
        }
        return {};
    };
    if (std::string key = from_tooltip(w); !key.empty())
        return key;
    // TextInput and SpinInput put the tooltip on their inner text control.
    if (dynamic_cast<::TextInput*>(w) != nullptr || dynamic_cast<::SpinInput*>(w) != nullptr)
        for (wxWindow* child : w->GetChildren())
            if (std::string key = from_tooltip(child); !key.empty())
                return key;
    return {};
}

std::string meaningful_name(wxWindow* w)
{
    const std::string name = into_u8(w->GetName());
    return is_default_name(name, w) ? std::string() : name;
}

namespace {

wxPoint client_pos_in_tlw(wxWindow* w)
{
    wxWindow* tlw = wxGetTopLevelParent(w);
    if (tlw == nullptr || tlw == w)
        return {0, 0};
    return w->ClientToScreen(wxPoint(0, 0)) - tlw->ClientToScreen(wxPoint(0, 0));
}

// Shown top-level windows: the main frame first, then the others (modal dialogs last, in the
// order they opened).
std::vector<wxTopLevelWindow*> top_level_windows(ModalTracker& modals)
{
    std::vector<wxTopLevelWindow*> out;
    if (wxGetApp().mainframe != nullptr && wxGetApp().mainframe->IsShown())
        out.push_back(wxGetApp().mainframe);
    const auto& stack = modals.stack();
    for (wxWindow* w : wxTopLevelWindows) {
        auto* tlw = dynamic_cast<wxTopLevelWindow*>(w);
        if (tlw == nullptr || !tlw->IsShown() || tlw == wxGetApp().mainframe || tlw->GetName() == kHiddenFromAutomation)
            continue;
        if (std::find(stack.begin(), stack.end(), tlw) != stack.end())
            continue;
        out.push_back(tlw);
    }
    for (wxDialog* d : stack)
        if (d->IsShown())
            out.push_back(d);
    return out;
}

// A menu item's label as automation names it, without the key shown after it (MainFrame::menu_item_label()), so
// a menu path is the same on every platform. Only a GUI_App has a main window: the unit tests run menus under a
// plain wxApp.
std::string menu_label(const wxMenuItem& item)
{
    const auto*      app   = dynamic_cast<const GUI_App*>(wxTheApp);
    const MainFrame* frame = app != nullptr ? app->mainframe : nullptr;
    return into_u8(frame != nullptr ? frame->menu_item_label(item) : item.GetItemLabelText());
}

// The menus of the main window: its menu bar on macOS, the title bar's File and dropdown menus
// elsewhere.
std::vector<std::pair<std::string, wxMenu*>> main_menus()
{
    std::vector<std::pair<std::string, wxMenu*>> out;
    MainFrame* frame = wxGetApp().mainframe;
    if (frame == nullptr)
        return out;
    if (wxMenuBar* bar = frame->GetMenuBar(); bar != nullptr) {
        for (size_t i = 0; i < bar->GetMenuCount(); ++i)
            out.emplace_back(into_u8(wxStripMenuCodes(bar->GetMenuLabel(i))), bar->GetMenu(i));
        return out;
    }
    if (BBLTopbar* topbar = frame->topbar()) {
        if (wxMenu* file = topbar->GetFileMenu())
            out.emplace_back(into_u8(_L("File")), file);
        if (wxMenu* top = topbar->GetTopMenu())
            for (wxMenuItem* item : top->GetMenuItems())
                if (item->IsSubMenu())
                    out.emplace_back(menu_label(*item), item->GetSubMenu());
    }
    return out;
}

// The menu `menu` is a submenu of, at any depth, or `menu` itself.
wxMenu& menu_root(wxMenu& menu)
{
    wxMenu* root = &menu;
    while (root->GetParent() != nullptr)
        root = root->GetParent();
    return *root;
}

// Finds a menu item by id under the main menus, with its label path.
wxMenuItem* find_menu_item(int id, std::string* path)
{
    std::function<wxMenuItem*(wxMenu*, const std::string&)> search = [&](wxMenu* menu, const std::string& prefix) -> wxMenuItem* {
        for (wxMenuItem* item : menu->GetMenuItems()) {
            if (item->IsSeparator())
                continue;
            const std::string here = prefix + ">" + menu_label(*item);
            if (item->GetId() == id && !item->IsSubMenu()) {
                if (path)
                    *path = here;
                return item;
            }
            if (item->IsSubMenu())
                if (wxMenuItem* found = search(item->GetSubMenu(), here))
                    return found;
        }
        return nullptr;
    };
    for (const auto& [label, menu] : main_menus())
        if (wxMenuItem* found = search(menu, label))
            return found;
    return nullptr;
}

wxMenuItem* find_menu_path(const std::string& wanted, int& id)
{
    std::function<wxMenuItem*(wxMenu*, const std::string&)> search = [&](wxMenu* menu, const std::string& prefix) -> wxMenuItem* {
        for (wxMenuItem* item : menu->GetMenuItems()) {
            if (item->IsSeparator())
                continue;
            const std::string here = prefix + ">" + menu_label(*item);
            if (!item->IsSubMenu() && lower(here) == lower(wanted)) {
                id = item->GetId();
                return item;
            }
            if (item->IsSubMenu())
                if (wxMenuItem* found = search(item->GetSubMenu(), here))
                    return found;
        }
        return nullptr;
    };
    for (const auto& [label, menu] : main_menus())
        if (wxMenuItem* found = search(menu, label))
            return found;
    return nullptr;
}

// What a menu appends to the label of the item in use, which menu paths may leave out.
std::string current_marker() { return " (" + _u8L("current") + ")"; }

// The items of a popup menu, a submenu before its items, with the paths automation names them by.
std::vector<MenuEntry> menu_entries(wxMenu& menu)
{
    std::vector<MenuEntry>                        entries;
    std::function<void(wxMenu&, int, bool)> walk = [&](wxMenu& m, int parent, bool enabled) {
        for (wxMenuItem* item : m.GetMenuItems()) {
            if (item->IsSeparator())
                continue;
            MenuEntry e;
            e.label     = menu_label(*item);
            e.parent    = parent;
            e.id        = item->GetId();
            e.enabled   = enabled && item->IsEnabled();
            e.checkable = item->IsCheckable();
            e.checked   = e.checkable && item->IsChecked();
            e.submenu   = item->IsSubMenu();
            entries.push_back(e);
            if (e.submenu)
                walk(*item->GetSubMenu(), int(entries.size()) - 1, e.enabled);
        }
    };
    walk(menu, -1, true);
    name_menu_entries(entries, current_marker());
    return entries;
}

// Native controls act on what the system tells them, not on wx mouse events sent to them, so a
// click at a point of one does nothing.
bool is_native_control(wxWindow* w)
{
    return dynamic_cast<wxAnyButton*>(w) != nullptr || dynamic_cast<wxCheckBox*>(w) != nullptr || dynamic_cast<wxChoice*>(w) != nullptr ||
           dynamic_cast<wxComboBox*>(w) != nullptr || dynamic_cast<wxTextCtrl*>(w) != nullptr;
}

} // namespace

std::string no_modal_dialog(ModalTracker& modals)
{
    std::string open;
    for (wxTopLevelWindow* tlw : top_level_windows(modals))
        if (tlw != wxGetApp().mainframe && dynamic_cast<wxDialog*>(tlw) != nullptr)
            open += (open.empty() ? "\"" : ", \"") + label_of(tlw) + "\"";
    if (open.empty())
        return "No modal dialog is open";
    return "No modal dialog is open. Open without blocking the app: " + open + ". window_list lists such a window with its ref: "
           "window_screenshot captures it with the ref as target, widget_list reads it alone with the ref as target, and the window's own "
           "close button or keyboard_press Escape with its ref as target closes it";
}

// Stable English gizmo names for refs and locators: the names Orca uses for the gizmos it names,
// and the enum's own for the rest.
std::string gizmo_name(int type)
{
    if (std::string name = get_name_from_gizmo_etype(GLGizmosManager::EType(type)); !name.empty())
        return name;
    switch (type) {
    case GLGizmosManager::Svg: return "SVG";
    case GLGizmosManager::Measure: return "Measure";
    case GLGizmosManager::Assembly: return "Assembly";
    case GLGizmosManager::Simplify: return "Simplify";
    case GLGizmosManager::BrimEars: return "Brim Ears";
    default: return "Gizmo " + std::to_string(type);
    }
}

namespace {

// A gizmo by its gizmo_name() or by the English title its toolbar button shows where that differs
// (Support Painting for FdmSupports), ignoring case.
GLGizmosManager::EType gizmo_from_name(const std::string& name)
{
    static const std::pair<const char*, GLGizmosManager::EType> titles[]{
        {"lay on face", GLGizmosManager::Flatten},          {"mesh boolean", GLGizmosManager::MeshBoolean},
        {"support painting", GLGizmosManager::FdmSupports}, {"seam painting", GLGizmosManager::Seam},
        {"paint-on fuzzy skin", GLGizmosManager::FuzzySkin}, {"emboss", GLGizmosManager::Emboss}};
    const std::string wanted = lower(name);
    for (const auto& [title, type] : titles)
        if (wanted == title)
            return type;
    for (int t = 0; t < int(GLGizmosManager::Undefined); ++t)
        if (lower(gizmo_name(GLGizmosManager::EType(t))) == wanted)
            return GLGizmosManager::EType(t);
    return GLGizmosManager::Undefined;
}

// The mouse tools' modifiers, named as in keyboard_press's chords so both mean the same keys: ctrl (or cmd) is
// the shortcut modifier, Command on macOS, and rawctrl is the macOS Control key.
int parse_modifiers(const std::vector<std::string>& mods)
{
    int modifiers = wxMOD_NONE;
    for (const std::string& m : mods) {
        const int modifier = KeyChord::parse_modifier(m);
        if (modifier == wxMOD_NONE)
            throw ToolFailure("Unknown modifier " + m + " (ctrl, cmd, rawctrl, shift, alt)");
        modifiers |= modifier;
    }
    return modifiers;
}

void set_modifiers(wxKeyboardState& state, int modifiers)
{
    state.SetControlDown((modifiers & wxMOD_CONTROL) != 0);
    state.SetShiftDown((modifiers & wxMOD_SHIFT) != 0);
    state.SetAltDown((modifiers & wxMOD_ALT) != 0);
#ifdef __APPLE__
    // Elsewhere raw control is Ctrl itself, so setting it would undo SetControlDown.
    state.SetRawControlDown((modifiers & wxMOD_RAW_CONTROL) != 0);
#endif
}

std::vector<int> modifier_keys(int modifiers)
{
    std::vector<int> keys;
    if (modifiers & wxMOD_CONTROL)
        keys.push_back(WXK_CONTROL); // Command on macOS
#ifdef __APPLE__
    if (modifiers & wxMOD_RAW_CONTROL)
        keys.push_back(WXK_RAW_CONTROL);
#endif
    if (modifiers & wxMOD_SHIFT)
        keys.push_back(WXK_SHIFT);
    if (modifiers & wxMOD_ALT)
        keys.push_back(WXK_ALT);
    return keys;
}

bool send(wxWindow* target, wxEvent& evt)
{
    evt.SetEventObject(target);
    return target->GetEventHandler()->ProcessEvent(evt);
}

void command(wxWindow* w, wxEventType type, int int_value = 0, const wxString& string_value = {})
{
    wxCommandEvent evt(type, w->GetId());
    evt.SetInt(int_value);
    evt.SetString(string_value);
    send(w, evt);
}

wxMouseEvent mouse_event(wxEventType type, const wxPoint& pos, bool left, bool right, bool middle, int modifiers)
{
    wxMouseEvent evt(type);
    evt.SetPosition(pos);
    evt.SetLeftDown(left);
    evt.SetRightDown(right);
    evt.SetMiddleDown(middle);
    set_modifiers(evt, modifiers);
    return evt;
}

// Scrolls every scrolled ancestor so `w` is in view, as a person would before using it.
void scroll_into_view(wxWindow* w)
{
    for (wxWindow* p = w->GetParent(); p != nullptr && !p->IsTopLevel(); p = p->GetParent()) {
        auto* scroller = dynamic_cast<wxScrollHelperBase*>(p);
        if (scroller == nullptr)
            continue;
        const wxPoint pos    = w->GetScreenPosition() - p->GetScreenPosition();
        const wxSize  client = p->GetClientSize();
        if (pos.y >= 0 && pos.y + w->GetSize().y <= client.y)
            continue;
        int ppu_x = 0, ppu_y = 0, view_x = 0, view_y = 0;
        scroller->GetScrollPixelsPerUnit(&ppu_x, &ppu_y);
        scroller->GetViewStart(&view_x, &view_y);
        if (ppu_y <= 0)
            continue;
        const int units = std::max(0, (view_y * ppu_y + pos.y - client.y / 3) / ppu_y);
#ifdef __WXGTK__
        // Moving the scrollbar, as the mouse wheel does: after wxScrollHelper::Scroll() GTK leaves
        // the panel's native labels unpainted.
        if (GtkWidget* widget = static_cast<GtkWidget*>(p->GetHandle()); widget != nullptr && GTK_IS_SCROLLED_WINDOW(widget)) {
            gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(widget)), units);
            continue;
        }
#endif
        scroller->Scroll(-1, units);
        p->Update();
    }
}

// Keys held in SyntheticInput for one gesture, for code that asks the system which keys are down
// (the object list's Ctrl/Shift multi-select); released however the gesture ends.
struct HeldKeys
{
    explicit HeldKeys(const std::vector<int>& keys)
    {
        for (int k : keys)
            if (!SyntheticInput::is_key_down(k)) {
                SyntheticInput::press_key(k);
                m_pressed.push_back(k);
            }
        m_view_only = SyntheticInput::set_view_only(false);
    }
    ~HeldKeys()
    {
        for (int k : m_pressed)
            SyntheticInput::release_key(k);
        SyntheticInput::release_mouse();
        SyntheticInput::set_view_only(m_view_only);
    }
    HeldKeys(const HeldKeys&)            = delete;
    HeldKeys& operator=(const HeldKeys&) = delete;

private:
    // Leaves out the keys an earlier gesture still holds, which outlast this input.
    std::vector<int> m_pressed;
    bool             m_view_only = false;
};

// A mouse click on a plain window, at its centre or at the point the options give: down, up, and the
// double-click or context-menu event a real click produces.
void click_window(wxWindow* w, const ClickOptions& o)
{
    const int      mods = parse_modifiers(o.modifiers);
    HeldKeys       held(modifier_keys(mods));
    const wxSize   size = w->GetClientSize();
    const wxPoint  pos  = o.at_point ? wxPoint(o.x, o.y) : wxPoint(size.x / 2, size.y / 2);
    const bool     right = o.button == "right", middle = o.button == "middle", left = !right && !middle;
    const auto     down  = left ? wxEVT_LEFT_DOWN : right ? wxEVT_RIGHT_DOWN : wxEVT_MIDDLE_DOWN;
    const auto     up    = left ? wxEVT_LEFT_UP : right ? wxEVT_RIGHT_UP : wxEVT_MIDDLE_UP;
    wxMouseEvent   d     = mouse_event(down, pos, left, right, middle, mods);
    send(w, d);
    wxMouseEvent u = mouse_event(up, pos, false, false, false, mods);
    send(w, u);
    if (o.double_click && left) {
        wxMouseEvent dc = mouse_event(wxEVT_LEFT_DCLICK, pos, true, false, false, mods);
        send(w, dc);
        wxMouseEvent u2 = mouse_event(wxEVT_LEFT_UP, pos, false, false, false, mods);
        send(w, u2);
    }
#ifndef __WXOSX__
    // On macOS wx makes the context menu event itself from a right press its handlers pass on, as for a
    // real click; elsewhere it comes from the system.
    if (right) {
        wxContextMenuEvent menu(wxEVT_CONTEXT_MENU, w->GetId(), w->ClientToScreen(pos));
        send(w, menu);
    }
#endif
}

// Where CanvasMouse queues its events during UiInspector::start_natural(), else null.
UiInspector::GestureSteps* s_queued_steps = nullptr;

bool is_live_canvas(GLCanvas3D* canvas);

// The synthesized mouse or key event being sent, else null.
const wxEvent* s_sent_event = nullptr;

struct SentEvent
{
    explicit SentEvent(const wxEvent& evt) : outer(std::exchange(s_sent_event, &evt)) {}
    ~SentEvent() { s_sent_event = outer; }
    SentEvent(const SentEvent&)            = delete;
    SentEvent& operator=(const SentEvent&) = delete;

    const wxEvent* const outer;
};

// What a person does while a natural gesture runs and the filters below keep from its canvas, since it would end the
// gesture's drag. The canvas gets a press with its release or neither, so what was dropped stays dropped until it is
// let go, also once the gesture has ended.
struct RealInput
{
    bool                  ignore     = false;
    bool                  lost_focus = false; // the canvas lost the focus while ignored
    std::set<int>         buttons;            // pressed while ignored, and not let go yet
    std::set<wxEventType> touch;              // the touchpad gestures begun or continued while ignored
    std::set<int>         keys;               // pressed while ignored, and not let go yet
    std::set<int>         canvas_keys;        // a person's, down in the canvas since before the gesture

    bool waits_for_release() const { return !buttons.empty() || !touch.empty() || !keys.empty(); }
} s_real_input;

void filter_real_mouse(wxMouseEvent& evt)
{
    if (&evt == s_sent_event) {
        evt.Skip();
        return;
    }
    std::set<int>& buttons = s_real_input.buttons;
    const int      button  = evt.GetButton();
    bool           drop    = false;
    if (button == wxMOUSE_BTN_NONE) {
        // A button let go outside the canvas sends no release here.
        const wxMouseState now = wxGetMouseState();
        for (auto it = buttons.begin(); it != buttons.end();) {
            const auto b = wxMouseButton(*it);
            it           = evt.ButtonIsDown(b) || now.ButtonIsDown(b) ? std::next(it) : buttons.erase(it);
        }
        drop = s_real_input.ignore || !buttons.empty();
    } else if (evt.ButtonUp()) {
        drop = buttons.erase(button) > 0;
    } else if (s_real_input.ignore || !buttons.empty()) {
        buttons.insert(button);
        drop = true;
    }
    if (!drop)
        evt.Skip();
}

void filter_real_touch(wxGestureEvent& evt)
{
    std::set<wxEventType>& touch = s_real_input.touch;
    if (evt.IsGestureStart())
        touch.erase(evt.GetEventType());
    if (s_real_input.ignore)
        touch.insert(evt.GetEventType());
    const bool drop = touch.count(evt.GetEventType()) != 0;
    if (evt.IsGestureEnd())
        touch.erase(evt.GetEventType());
    if (!drop)
        evt.Skip();
}

void filter_real_key(wxKeyEvent& evt)
{
    const int  key  = evt.GetKeyCode();
    const bool up   = evt.GetEventType() == wxEVT_KEY_UP;
    bool       drop = false;
    if (&evt != s_sent_event) {
        if (up) {
            drop = s_real_input.keys.erase(key) > 0 || s_real_input.ignore;
        } else {
            if (s_real_input.ignore && s_real_input.canvas_keys.count(key) == 0)
                s_real_input.keys.insert(key);
            drop = s_real_input.ignore || s_real_input.keys.count(key) != 0;
        }
    }
    if (!drop)
        evt.Skip();
}

void filter_lost_focus(wxFocusEvent& evt)
{
    // The window that takes the focus gets the key-ups.
    s_real_input.keys.clear();
    if (s_real_input.ignore)
        s_real_input.lost_focus = true;
    else
        evt.Skip();
}

// The canvas takes the capture again at the next event of a drag.
void filter_lost_capture(wxMouseCaptureLostEvent& evt)
{
    if (!s_real_input.ignore)
        evt.Skip();
}

void filter_real_input(wxGLCanvas& canvas, bool on)
{
    const auto filter = [&canvas, on](const auto& type, auto handler) {
        if (on)
            canvas.Bind(type, handler);
        else
            canvas.Unbind(type, handler);
    };
    for (const wxEventTypeTag<wxMouseEvent>& type :
         {wxEVT_LEFT_DOWN, wxEVT_LEFT_UP, wxEVT_LEFT_DCLICK, wxEVT_MIDDLE_DOWN, wxEVT_MIDDLE_UP, wxEVT_MIDDLE_DCLICK, wxEVT_RIGHT_DOWN,
          wxEVT_RIGHT_UP, wxEVT_RIGHT_DCLICK, wxEVT_MOTION, wxEVT_ENTER_WINDOW, wxEVT_LEAVE_WINDOW, wxEVT_MOUSEWHEEL})
        filter(type, &filter_real_mouse);
    filter(wxEVT_GESTURE_PAN, &filter_real_touch);
    filter(wxEVT_GESTURE_ZOOM, &filter_real_touch);
    filter(wxEVT_GESTURE_ROTATE, &filter_real_touch);
    filter(wxEVT_KEY_DOWN, &filter_real_key);
    filter(wxEVT_KEY_UP, &filter_real_key);
    filter(wxEVT_KILL_FOCUS, &filter_lost_focus);
    filter(wxEVT_MOUSE_CAPTURE_LOST, &filter_lost_capture);
}

// Delivers synthesized mouse events to a 3D canvas, drawing a frame after each so ImGui sees the
// hover, the press and the release on separate frames, as with a real mouse. Its modifiers are
// pressed as a keyboard does, with a key-down event each before the gesture and a key-up after it,
// so gizmos that switch modes on the key (Measure's Shift point picking) see them.
// While s_queued_steps is set, it queues each event there instead and draws no frame.
class CanvasMouse
{
public:
    // `keys_down`: the modifiers' keys are already down, held by an earlier gesture.
    CanvasMouse(GLCanvas3D& canvas, int mods, bool keys_down = false)
        : m_canvas(&canvas), m_mods(mods), m_queued(s_queued_steps != nullptr)
    {
        if (!m_queued)
            SyntheticInput::set_view_only(false);
        if (keys_down)
            return;
        int down = wxMOD_NONE;
        for (int k : modifier_keys(m_mods)) {
            down |= modifier_of(k);
            run([queued = m_queued, k, down](GLCanvas3D* canvas) {
                SyntheticInput::press_key(k);
                if (canvas != nullptr)
                    key_event(*canvas, queued, wxEVT_KEY_DOWN, k, down);
            });
        }
    }
    ~CanvasMouse()
    {
        if (!m_keep_held) {
            int down = m_mods;
            for (int k : modifier_keys(m_mods)) {
                down &= ~modifier_of(k);
                run(
                    [queued = m_queued, k, down](GLCanvas3D* canvas) {
                        SyntheticInput::release_key(k);
                        if (canvas != nullptr)
                            key_event(*canvas, queued, wxEVT_KEY_UP, k, down);
                    },
                    true);
            }
            run([](GLCanvas3D*) { SyntheticInput::clear(); }, true);
        }
        if (!m_queued) {
            SyntheticInput::set_view_only(m_keep_held);
            m_canvas->set_as_dirty();
        }
    }
    // A press that a later call releases: the button and the modifier keys stay down for code that
    // asks for their state, until UiInspector::release_held() ends the gesture.
    void keep_held() { m_keep_held = true; }
    void event(wxEventType type, const wxPoint& pos, bool left, bool right, bool middle, int wheel = 0)
    {
        const bool up    = type == wxEVT_LEFT_UP || type == wxEVT_RIGHT_UP || type == wxEVT_MIDDLE_UP;
        const bool press = type == wxEVT_LEFT_DOWN || type == wxEVT_RIGHT_DOWN || type == wxEVT_MIDDLE_DOWN || type == wxEVT_LEFT_DCLICK;
        run([queued = m_queued, mods = m_mods, type, pos, left, right, middle, wheel](GLCanvas3D* canvas) {
            if (canvas == nullptr)
                return;
            wxGLCanvas*  glc = canvas->get_wxglcanvas();
            wxMouseEvent evt = mouse_event(type, pos, left, right, middle, mods);
            if (type == wxEVT_MOUSEWHEEL) {
                evt.m_wheelRotation = wheel;
                evt.m_wheelDelta    = 120;
                evt.m_wheelAxis     = wxMOUSE_WHEEL_VERTICAL;
            }
            wxMouseState state;
            state.SetPosition(glc->ClientToScreen(pos));
            state.SetLeftDown(left);
            state.SetRightDown(right);
            state.SetMiddleDown(middle);
            SyntheticInput::set_mouse(state);
#ifdef __WXMSW__
            // After the real pointer has left, GLCanvas3D::on_mouse() resets the position after every event until a pointer
            // enters, and a frame finds nothing under the gesture. The enter event can move the keyboard focus to the view.
            if (type == wxEVT_MOTION && !left && !right && !middle && glc->HasFocus() && canvas->get_local_mouse_position().x() == -1.) {
                wxMouseEvent    enter = mouse_event(wxEVT_ENTER_WINDOW, pos, false, false, false, mods);
                const SentEvent sent(enter);
                send(glc, enter);
            }
#endif
            {
                const SentEvent sent(evt);
                send(glc, evt);
            }
            if (!queued)
                canvas->render();
        }, up, press ? 1 : up ? -1 : 0);
    }

private:
    static int modifier_of(int key)
    {
        switch (key) {
        case WXK_CONTROL: return wxMOD_CONTROL;
#ifdef __APPLE__
        case WXK_RAW_CONTROL: return wxMOD_RAW_CONTROL;
#endif
        case WXK_SHIFT: return wxMOD_SHIFT;
        case WXK_ALT: return wxMOD_ALT;
        default: return wxMOD_NONE;
        }
    }
    // Runs `step` now, or queues it to run later with null for a canvas closed by then, so a step copies what it reads
    // instead of using this object.
    template<class Step> void run(Step step, bool release = false, int button = 0) const
    {
        if (!m_queued) {
            step(m_canvas);
            return;
        }
        s_queued_steps->push_back({[canvas = m_canvas, step] { step(is_live_canvas(canvas) ? canvas : nullptr); }, release, button});
    }
    // A modifier key's own event, carrying the modifiers down once it has happened.
    static void key_event(GLCanvas3D& canvas, bool queued, wxEventType type, int key, int down)
    {
        wxKeyEvent evt(type);
        evt.m_keyCode = key;
        set_modifiers(evt, down);
        {
            const SentEvent sent(evt);
            send(canvas.get_wxglcanvas(), evt);
        }
        if (!queued)
            canvas.render();
    }

    GLCanvas3D* m_canvas;
    int         m_mods;
    bool        m_queued;
    bool        m_keep_held = false;
};

// Gives the canvas the focus before a gesture that presses a button, and before its modifiers go down.
// A real press on a window in the background activates it, so the canvas has the focus by the time the press
// arrives. A synthesized press reaches a background app as it is, and the canvas taking the focus on the press
// makes Windows move the focus away and back: the kill-focus handler then drops the ImGui item being pressed and
// releases the held modifiers, and the click is lost.
// A key sent to the canvas gets it first too (UiInspector::key()), since a real one reaches only the window
// holding the focus.
void focus_for_press(GLCanvas3D& canvas)
{
    wxGLCanvas* glc = canvas.get_wxglcanvas();
    if (glc != nullptr && wxWindow::FindFocus() != glc)
        glc->SetFocus();
}

// The pointer arriving with no modifier held, as a person moves onto a spot before holding Shift to
// click it: gizmos that prepare on hover (Measure's point picking) see the spot first.
void hover(GLCanvas3D& canvas, const wxPoint& pos)
{
    CanvasMouse m(canvas, wxMOD_NONE);
    m.event(wxEVT_MOTION, pos, false, false, false);
}

void canvas_click(GLCanvas3D& canvas, const wxPoint& pos, const ClickOptions& o)
{
    focus_for_press(canvas);
    const int mods = parse_modifiers(o.modifiers);
    if (mods != wxMOD_NONE)
        hover(canvas, pos);
    CanvasMouse m(canvas, mods);
    const bool  right = o.button == "right", middle = o.button == "middle", left = !right && !middle;
    m.event(wxEVT_MOTION, pos, false, false, false);
    m.event(left ? wxEVT_LEFT_DOWN : right ? wxEVT_RIGHT_DOWN : wxEVT_MIDDLE_DOWN, pos, left, right, middle);
    m.event(left ? wxEVT_LEFT_UP : right ? wxEVT_RIGHT_UP : wxEVT_MIDDLE_UP, pos, false, false, false);
    if (o.double_click && left) {
        m.event(wxEVT_LEFT_DCLICK, pos, true, false, false);
        m.event(wxEVT_LEFT_UP, pos, false, false, false);
    }
}

// Canvas client coordinates (logical) of a point in ImGui coordinates.
wxPoint imgui_to_canvas(GLCanvas3D& canvas, float x, float y)
{
    const float scale = canvas.get_scale();
    return {int(std::lround(x / scale)), int(std::lround(y / scale))};
}

// Kinds of ImGui items that hold a value a person types or picks.
bool is_imgui_field(const std::string& kind)
{
    return kind == "slider" || kind == "drag" || kind == "input" || kind == "multiline" || kind == "combo";
}

// What a listed ImGui item is: its widget kind, else a checkbox or a button.
std::string imgui_kind(const ImGuiWrapper::RecordedItem& item)
{
    if (!item.kind.empty())
        return item.kind;
    return (item.flags & ImGuiItemStatusFlags_Checkable) != 0 ? "checkbox" : "button";
}

// What an item shows as its value: a field's recorded value, or for a combo drawn as a button (the
// Text gizmo's font list) the button's own label.
std::string imgui_value(const ImGuiWrapper::RecordedItem& item)
{
    return item.value.empty() && item.kind == "combo" ? clean_imgui_label(item.label) : item.value;
}

// Whether an item is in the popup of a combo or a popup-list (ImGui names those windows
// "##Combo_NN" and "##Popup_XXXXXXXX", and their children after them).
bool in_popup(const ImGuiWrapper::RecordedItem& item)
{
    return item.window.rfind("##Combo", 0) == 0 || item.window.rfind("##Popup", 0) == 0;
}

// What a click at logical pixel `pixel` of `canvas` would reach instead of its target, described for
// a reason: the ImGui window over the pixel, unless it is `own` (the window of the ImGui item the
// click is for) or one of `own`'s children; for a click on the scene (no `own`), also an open popup,
// which takes any click to close itself. Empty when the click reaches its target. Judged on a frame
// drawn now, whose windows ImGui hands the click's events to, or on the last one drawn while events are
// queued, since a natural gesture draws none.
std::string covered_by(GLCanvas3D& canvas, const wxPoint& pixel, const std::string& own = {})
{
    ImGuiWrapper* imgui = wxGetApp().imgui();
    if (imgui == nullptr || ImGui::GetCurrentContext() == nullptr)
        return {};
    if (s_queued_steps == nullptr) {
        canvas.set_as_dirty();
        canvas.render();
    }
    const float  scale = canvas.get_scale();
    ImGuiWindow* hit   = imgui_window_at(ImVec2(float(pixel.x) * scale, float(pixel.y) * scale));
    ImGuiWindow* mine  = own.empty() ? nullptr : ImGui::FindWindowByName(own.c_str());
    if (hit != nullptr && mine != nullptr && hit->RootWindow == mine->RootWindow)
        return {};
    const ImGuiContext& g     = *ImGui::GetCurrentContext();
    ImGuiWindow*        cover = hit != nullptr ? hit : own.empty() && g.OpenPopupStack.Size > 0 ? g.OpenPopupStack.back().Window : nullptr;
    if (cover == nullptr)
        return {};
    return imgui_window_description(cover->RootWindow->Name, imgui->recorded_texts(&canvas), imgui->recorded_items(&canvas));
}

// The camera `canvas` was last drawn with.
CanvasView canvas_view(GLCanvas3D& canvas)
{
    const Camera& camera = wxGetApp().plater()->get_camera();
    CanvasView    view;
    view.view       = camera.get_view_matrix();
    view.projection = camera.get_projection_matrix();
    view.viewport   = camera.get_viewport();
    view.scale      = canvas.get_scale();
    return view;
}

// The logical pixel of `canvas` showing a point of the model: {object, instance, volume} and either
// `point` (with `frame` "part", the part's mesh coordinates, or "world", the scene's) or `spot`.
// With `check` "surface" a click there must land on that part at that point (see check_surface()).
wxPoint target_pixel(GLCanvas3D& canvas, const json& target, const std::string& check, double tolerance)
{
    if (!target.is_object())
        throw ToolFailure("A model target is {object, instance, part, point | spot}");
    const int oi = target.value("object", -1), ii = target.value("instance", 0), vi = target.value("part", 0);
    const std::string what = "object " + std::to_string(oi) + " instance " + std::to_string(ii) + " part " + std::to_string(vi);
    // The instance the open gizmo works on draws its parts itself, even while their scene entries are
    // inactive (the painters deactivate them).
    GLGizmosManager& gizmos    = canvas.get_gizmos_manager();
    const Selection& selection = canvas.get_selection();
    const bool       gizmo     = gizmos.get_current_type() != GLGizmosManager::Undefined;
    auto             own       = [&](const GLVolume* v) {
        return gizmo && v->object_idx() == selection.get_object_idx() && v->instance_idx() == selection.get_instance_idx();
    };
    const GLVolume* shown = nullptr;
    for (const GLVolume* v : canvas.get_volumes().volumes)
        if (v->object_idx() == oi && v->instance_idx() == ii && v->volume_idx() == vi && !v->is_wipe_tower)
            shown = v;
    // The assemble view shows only the objects selected when it opened, and clears `visible` on the rest.
    if (shown == nullptr || shown->mesh_raycaster == nullptr || !shown->visible || (!shown->is_active && !own(shown)))
        throw ToolFailure(what + " is not shown in the " + std::string(canvas_name(&canvas)) +
                          " view (object_list lists objects and parts; the assemble view shows the objects selected when it opened)");
    const Transform3d world = shown->world_matrix();
    const AABBMesh&   mesh  = shown->mesh_raycaster->get_aabb_mesh();

    Vec3d point;
    if (target.contains("spot") && target.contains("point"))
        throw ToolFailure("Give the model target point or spot, not both");
    if (target.contains("spot")) {
        const std::string spot = target["spot"].get<std::string>();
        const auto        hit  = spot_point(mesh, world, spot);
        if (!hit)
            throw ToolFailure("No " + spot + " spot on " + what + " (spot: top, bottom, front, back, left, right)");
        point = *hit;
    } else if (target.contains("point")) {
        const json& p = target["point"];
        if (!p.is_array() || p.size() != 3)
            throw ToolFailure("point is [x, y, z]");
        point = Vec3d(p[0].get<double>(), p[1].get<double>(), p[2].get<double>());
        const std::string frame = target.value("frame", "part");
        if (frame == "part")
            point = world * point;
        else if (frame != "world")
            throw ToolFailure("frame is part or world");
    } else {
        throw ToolFailure("A model target needs point or spot");
    }

    const CanvasView view      = canvas_view(canvas);
    const auto       projected = project_point(view, point);
    if (!projected)
        throw ToolFailure("The point of " + what + " is off screen; turn or zoom the camera with view_set");
    // Events carry whole logical pixels: the click goes through this one, not the projected point.
    const wxPoint pixel(int(std::lround(projected->x())), int(std::lround(projected->y())));

    if (check == "surface") {
        // What a person sees (surface_meshes()): other inactive parts are hidden, other modifiers and
        // negative parts are see-through, and gizmo geometry takes clicks as it would from a person.
        // The manager hands the plane out flipped, for drawing; the gizmos' own raycasts use it as
        // the object clipper holds it.
        std::optional<ClippingPlane> clip;
        if (gizmo)
            if (const auto drawn = gizmos.get_clipping_plane())
                clip = drawn->inverted_normal();
        const std::vector<SurfaceMesh> meshes = surface_meshes(canvas.get_volumes().volumes, shown, own);
        BoundingBoxf3                  target_box;
        for (const Vec3f& vertex : mesh.vertices())
            target_box.merge(world * vertex.cast<double>());
        std::vector<Polygon> beds;
        PartPlateList&       plates = wxGetApp().plater()->get_partplate_list();
        for (int i = 0; i < plates.get_plate_count(); ++i)
            if (PartPlate* plate = plates.get_plate(i))
                beds.push_back(Polygon::new_scale(plate->get_shape()));
        const double      limit = tolerance > 0. ? tolerance : std::max(0.1, 0.01 * target_box.size().norm());
        const std::string why   = check_surface(point, pixel_ray(view, Vec2d(pixel.x, pixel.y)), meshes, clip ? &*clip : nullptr, beds, limit);
        if (!why.empty())
            throw ToolFailure("A click at the point of " + what + " would miss it: " + why +
                              ". Turn the camera with view_set, or pass check:\"point\" for a point off the surface");
    } else if (check != "point") {
        throw ToolFailure("check is surface or point");
    }
    return pixel;
}

// Whether the selection is one SVG part, the only selection the SVG gizmo opens on.
bool selection_is_svg_part(GLCanvas3D& canvas)
{
    const GLVolume* gl_volume = get_selected_gl_volume(canvas.get_selection());
    const Model*    model     = canvas.get_selection().get_model();
    if (gl_volume == nullptr || model == nullptr)
        return false;
    const ModelVolume* volume = get_model_volume(*gl_volume, model->objects);
    return volume != nullptr && GLGizmoSVG::is_svg(*volume);
}

// Whether a press at logical `pixel` lands on a part of the selected instance, the object a painting
// gizmo paints.
bool press_hits_selection(GLCanvas3D& canvas, const wxPoint& pixel)
{
    const Selection& selection     = canvas.get_selection();
    const auto [origin, direction] = pixel_ray(canvas_view(canvas), Vec2d(pixel.x, pixel.y));
    for (const GLVolume* v : canvas.get_volumes().volumes)
        if (v->object_idx() == selection.get_object_idx() && v->instance_idx() == selection.get_instance_idx() && !v->is_modifier &&
            v->mesh_raycaster != nullptr) {
            const Transform3d inverse = v->world_matrix().inverse();
            if (v->mesh_raycaster->get_aabb_mesh().query_ray_hit(inverse * origin, (inverse.linear() * direction).normalized()).is_hit())
                return true;
        }
    return false;
}

// The first logical pixel of a stroke from `from` through `stops` that lands on the object being
// painted, the place to start a stroke whose press misses it.
std::optional<wxPoint> first_hit_on_stroke(GLCanvas3D& canvas, wxPoint from, const std::vector<wxPoint>& stops)
{
    for (const wxPoint& to : stops) {
        const int n = std::max(std::abs(to.x - from.x), std::abs(to.y - from.y));
        for (int i = 1; i <= n; ++i) {
            const wxPoint p(from.x + int(std::lround(double(to.x - from.x) * i / n)), from.y + int(std::lround(double(to.y - from.y) * i / n)));
            if (press_hits_selection(canvas, p))
                return p;
        }
        from = to;
    }
    return std::nullopt;
}

} // namespace

const char* canvas_name(GLCanvas3D* canvas)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr || canvas == nullptr)
        return "";
    if (canvas == plater->get_view3D_canvas3D())
        return "3d";
    if (canvas == plater->get_preview_canvas3D())
        return "preview";
    if (canvas == plater->get_assmeble_canvas3D())
        return "assemble";
    if (canvas == design_canvas())
        return "design";
    return "";
}

GLCanvas3D* canvas_by_name(const std::string& name)
{
    Plater* plater = wxGetApp().plater();
    if (plater == nullptr)
        return nullptr;
    if (name == "preview")
        return plater->get_preview_canvas3D();
    if (name == "assemble")
        return plater->get_assmeble_canvas3D();
    if (name == "design")
        return design_canvas();
    if (name == "3d" || name.empty())
        return plater->get_view3D_canvas3D();
    return nullptr;
}

namespace {

bool is_live_canvas(GLCanvas3D* canvas)
{
    const auto canvases = ui_canvases();
    return canvas != nullptr && std::find(canvases.begin(), canvases.end(), canvas) != canvases.end();
}

} // namespace

bool canvas_idle(GLCanvas3D* canvas)
{
    return !is_live_canvas(canvas) || (!canvas->has_frame_pending() && (wxTheApp == nullptr || !wxTheApp->HasPendingEvents()));
}

namespace {

static_assert(kPlateIconCount == int(PartPlate::GRABBER_COUNT), "plate icon names follow PartPlate's picking actions");

// The plates and plate icons the Prepare view can pick now, by bed picking id. PartPlate registers
// the icons it shows (settings where plate settings are offered, filament_map on two-nozzle Bambu
// printers, imex_mode on IDEX printers), and other plates are inactive while they are hidden, so the
// registry says what a click can reach.
std::set<int> plate_picking_ids(GLCanvas3D& canvas)
{
    std::set<int> ids;
    if (const auto* items = canvas.get_raycasters_for_picking(SceneRaycaster::EType::Bed))
        for (const std::shared_ptr<SceneRaycasterItem>& item : *items)
            if (item->is_active())
                ids.insert(SceneRaycaster::decode_id(SceneRaycaster::EType::Bed, item->get_id()));
    return ids;
}

// A plate as the object list names it: "Plate 2", with its own name after it.
std::string plate_label(PartPlate& plate)
{
    std::string label = _u8L("Plate") + " " + std::to_string(plate.get_index() + 1);
    if (!plate.get_plate_name().empty())
        label += " (" + plate.get_plate_name() + ")";
    return label;
}

} // namespace

std::vector<GLCanvas3D*> live_canvases()
{
    std::vector<GLCanvas3D*> out;
    if (Plater* plater = wxGetApp().plater())
        for (GLCanvas3D* c : {plater->get_view3D_canvas3D(), plater->get_preview_canvas3D(), plater->get_assmeble_canvas3D()})
            if (c != nullptr)
                out.push_back(c);
    return out;
}

GLCanvas3D* design_canvas()
{
#ifdef SLIC3R_CAD
    if (DesignPanel* design = DesignPanel::if_built())
        if (DesignCanvas* view = design->mcp_viewport())
            return view->gl_canvas();
#endif
    return nullptr;
}

std::vector<GLCanvas3D*> ui_canvases()
{
    std::vector<GLCanvas3D*> out = live_canvases();
    if (GLCanvas3D* design = design_canvas())
        out.push_back(design);
    return out;
}

GLCanvas3D* shown_canvas()
{
#ifdef SLIC3R_CAD
    if (MainFrame* frame = wxGetApp().mainframe; frame != nullptr && frame->shown_design_panel() != nullptr)
        return design_canvas();
#endif
    Plater* plater = wxGetApp().plater();
    return plater != nullptr ? plater->get_current_canvas3D() : nullptr;
}

// ---- popups and rows of lists -----------------------------------------------------------------

wxWindow* owning_window(wxWindow* w)
{
    wxWindow* top = w != nullptr ? wxGetTopLevelParent(w) : nullptr;
    while (dynamic_cast<wxPopupWindow*>(top) != nullptr && top->GetParent() != nullptr)
        top = wxGetTopLevelParent(top->GetParent());
    return top;
}

bool skipped_by_walks(const wxWindow* w) { return w->GetName() == kHiddenFromAutomation; }

bool hidden_from_automation(const wxWindow* w)
{
    for (const wxWindow* at = w; at != nullptr; at = at->GetParent()) {
        if (at->GetName() == kHiddenFromAutomation)
            return true;
        // A popup belongs to the window that opened it; any other top-level window ends the chain.
        if (at->IsTopLevel() && dynamic_cast<const wxPopupWindow*>(at) == nullptr)
            return false;
    }
    return false;
}

std::string within_of(wxWindow* w)
{
    wxWindow* top = owning_window(w);
    return top != nullptr && top != wxGetApp().mainframe ? label_of(top) : std::string();
}

std::vector<wxWindow*> popups_of(wxWindow* top)
{
    std::vector<wxWindow*> out;
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        for (wxWindow* child : w->GetChildren()) {
            if (dynamic_cast<wxTopLevelWindow*>(child) != nullptr || !child->IsShown() || skipped_by_walks(child))
                continue;
            if (dynamic_cast<wxPopupWindow*>(child) != nullptr)
                out.push_back(child);
            visit(child);
        }
    };
    if (top != nullptr)
        visit(top);
    return out;
}

namespace {

std::string joined(const std::vector<std::string>& parts, const char* separator)
{
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i)
        out += (i == 0 ? "" : separator) + parts[i];
    return out;
}

// The object list's columns by model column (ColumnNumber): it shows no header, so they are named here.
const char* const kObjectListColumns[] = {"Name", "Height", "Printable", "Filament", "Support", "Color", "Sinking", "Editing"};

std::vector<wxDataViewColumn*> shown_columns(wxDataViewCtrl& ctrl)
{
    std::vector<wxDataViewColumn*> out;
    for (unsigned i = 0; i < ctrl.GetColumnCount(); ++i)
        if (wxDataViewColumn* c = ctrl.GetColumn(i); c != nullptr && !c->IsHidden())
            out.push_back(c);
    return out;
}

std::string column_name(wxDataViewCtrl& ctrl, const wxDataViewColumn& col, std::size_t pos)
{
    if (dynamic_cast<ObjectList*>(&ctrl) != nullptr && col.GetModelColumn() < std::size(kObjectListColumns))
        return kObjectListColumns[col.GetModelColumn()];
    wxString title = col.GetTitle();
    const std::string name = into_u8(title.Trim().Trim(false));
    return name.empty() ? "#" + std::to_string(pos + 1) : name;
}

// The column `name` picks (see list_columns()), or the first shown one for none.
wxDataViewColumn* data_view_column(wxDataViewCtrl& ctrl, const std::string& name)
{
    const std::vector<wxDataViewColumn*> cols = shown_columns(ctrl);
    if (cols.empty())
        throw ToolFailure("The list shows no columns");
    if (name.empty())
        return cols.front();
    for (std::size_t i = 0; i < cols.size(); ++i)
        if (lower(column_name(ctrl, *cols[i], i)) == lower(name))
            return cols[i];
    throw ToolFailure("The list has no column \"" + name + "\"", {{"columns", list_columns(&ctrl)}});
}

// A cell's text as it shows: outside macOS the compare presets and unsaved changes trees draw theirs from
// markup (<b>, <span color="...">), whose tags and entities are not shown. Other text is kept as it is.
std::string shown_text(const wxString& value)
{
    const std::string text = into_u8(value);
    if (text.empty() || text.front() != '<')
        return text;
    static constexpr std::pair<std::string_view, char> entities[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}, {"&quot;", '"'}, {"&apos;", '\''}};
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '<') {
            if ((i = text.find('>', i)) == std::string::npos)
                return text;
            continue;
        }
        char c = text[i];
        if (c == '&')
            for (const auto& [entity, plain] : entities)
                if (text.compare(i, entity.size(), entity) == 0) {
                    c = plain;
                    i += entity.size() - 1;
                    break;
                }
        out += c;
    }
    return out;
}

// The text a data view cell shows, or for a checkbox cell nothing, its state going to `checked` (the
// row's first). Icon cells show nothing.
std::optional<std::string> cell_text(wxDataViewModel& model, const wxDataViewItem& item, unsigned col, int& checked)
{
    wxVariant v;
    model.GetValue(v, item, col);
    const wxString type = v.GetType();
    if (type == "bool") {
        if (checked < 0)
            checked = v.GetBool() ? 1 : 0;
        return std::nullopt;
    }
    if (type == "string")
        return shown_text(v.GetString());
    if (type == "wxDataViewIconText") {
        wxDataViewIconText text;
        text << v;
        return shown_text(text.GetText());
    }
    if (type == "DataViewBitmapText") {
        DataViewBitmapText text;
        text << v;
        return shown_text(text.GetText());
    }
    if (type == "long" || type == "double")
        return into_u8(v.MakeString());
    return std::nullopt;
}

// What an object list row stands for, by the indices object_list uses.
std::string object_row_note(ObjectDataViewModel& model, const wxDataViewItem& item)
{
    int            plate  = -1;
    const ItemType type   = model.GetItemType(item, plate);
    const std::string object = "object " + std::to_string(model.GetObjectIdByItem(item));
    switch (type) {
    case itPlate: return plate >= 0 ? "plate " + std::to_string(plate) : "outside the plates";
    case itObject: return object;
    case itVolume: {
        const std::string part = object + " part " + std::to_string(model.GetVolumeIdByItem(item));
        switch (model.GetVolumeType(item)) {
        case ModelVolumeType::NEGATIVE_VOLUME: return part + ", negative";
        case ModelVolumeType::PARAMETER_MODIFIER: return part + ", modifier";
        case ModelVolumeType::SUPPORT_BLOCKER: return part + ", support_blocker";
        case ModelVolumeType::SUPPORT_ENFORCER: return part + ", support_enforcer";
        default: return part;
        }
    }
    case itInstanceRoot: return "instances of " + object;
    case itInstance: return object + " instance " + std::to_string(model.GetInstanceIdByItem(item));
    case itSettings: return "settings of " + object_row_note(model, model.GetParent(item));
    case itLayerRoot: return "layer ranges of " + object;
    case itLayer: {
        const auto range = model.GetLayerRangeByItem(item);
        char       text[64];
        std::snprintf(text, sizeof(text), " layer range %g-%g", range.first, range.second);
        return object + text;
    }
    case itInfo: return "info of " + object;
    default: return {};
    }
}

void data_view_rows(wxDataViewCtrl& ctrl, std::vector<ListRow>& out, std::size_t limit)
{
    wxDataViewModel* model = ctrl.GetModel();
    if (model == nullptr)
        return;
    const std::vector<wxDataViewColumn*> cols    = shown_columns(ctrl);
    auto*                                objects = dynamic_cast<ObjectDataViewModel*>(model);
    // Collapsed branches too, unless the rows are limited: acting on a row expands the branches above it.
    const bool limited = limit != std::numeric_limits<std::size_t>::max();
    std::function<void(const wxDataViewItem&, const std::vector<std::string>&, int, bool)> add =
        [&](const wxDataViewItem& parent, const std::vector<std::string>& above, int depth, bool shown) {
            wxDataViewItemArray children;
            model->GetChildren(parent, children);
            for (const wxDataViewItem& item : children) {
                if (out.size() >= limit)
                    return;
                ListRow row;
                row.path = above;
                bool labelled = false;
                for (wxDataViewColumn* col : cols) {
                    const std::optional<std::string> text = cell_text(*model, item, col->GetModelColumn(), row.checked);
                    if (!text)
                        continue;
                    if (!labelled)
                        row.path.push_back(*text);
                    else if (!text->empty())
                        row.value += (row.value.empty() ? "" : " | ") + *text;
                    labelled = true;
                }
                if (!labelled)
                    row.path.emplace_back();
                if (objects != nullptr) {
                    row.note = object_row_note(*objects, item);
                    // A plate's, an object's, a part's or a height range's settings of its own show as the icon that
                    // resets them.
                    const auto* node     = static_cast<const ObjectDataViewModelNode*>(item.GetID());
                    const bool  settable = (objects->GetItemType(item) & (itPlate | itObject | itVolume | itLayer)) != 0;
                    if (node != nullptr && settable && node->IsActionEnabled())
                        row.note += ", has settings";
                }
                row.selected = ctrl.IsSelected(item);
                row.shown    = shown;
                row.depth    = depth;
                row.item     = item;
                const std::vector<std::string> path = row.path;
                out.push_back(std::move(row));
                if (model->IsContainer(item) && (!limited || (shown && ctrl.IsExpanded(item))))
                    add(item, path, depth + 1, shown && ctrl.IsExpanded(item));
            }
        };
    add(wxDataViewItem(nullptr), {}, 0, true);
}

void list_box_rows(wxListBox& box, std::vector<ListRow>& out, std::size_t limit)
{
    auto* checks = dynamic_cast<wxCheckListBox*>(&box);
    for (unsigned i = 0; i < box.GetCount() && out.size() < limit; ++i) {
        ListRow row;
        row.path     = {into_u8(box.GetString(i))};
        row.checked  = checks == nullptr ? -1 : checks->IsChecked(i) ? 1 : 0;
        row.selected = box.IsSelected(int(i));
        row.index    = int(i);
        out.push_back(std::move(row));
    }
}

// A drop-down list's items; one of a group, which shows in a sublist, has the group's label above it.
// The picked item is the checked one.
void drop_down_rows(DropDown& drop, std::vector<ListRow>& out, std::size_t limit)
{
    if (drop.IsSubList())
        return; // its main list has the same items
    const std::vector<DropDown::Item>& items = drop.GetItems();
    for (std::size_t i = 0; i < items.size() && out.size() < limit; ++i) {
        const DropDown::Item& item = items[i];
        if ((item.style & DD_ITEM_STYLE_SPLIT_ITEM) != 0)
            continue;
        ListRow row;
        if (!item.group_key.IsEmpty()) {
            row.path.push_back(into_u8(item.group_label.IsEmpty() ? item.group_key : item.group_label));
            row.note = "in " + row.path.back();
        }
        row.path.push_back(into_u8(item.text));
        row.enabled = (item.style & DD_ITEM_STYLE_DISABLED) == 0;
        row.checked = drop.GetSelection() == int(i) ? 1 : -1;
        row.index   = int(i);
        out.push_back(std::move(row));
    }
}

// A table's column titles as its header shows them, without a sort indicator ("Name ↑↓" in the object
// settings table); empty for a hidden or untitled column. A table that hides its column labels draws
// its titles as its first row, so they are read from there.
std::vector<std::string> grid_titles(wxGrid& grid)
{
    const bool               header_row = grid.GetColLabelSize() == 0;
    std::vector<std::string> out(std::size_t(std::max(grid.GetNumberCols(), 0)));
    for (int c = 0; c < int(out.size()); ++c) {
        if (!grid.IsColShown(c) || (header_row && grid.GetNumberRows() == 0))
            continue;
        wxString title = header_row ? grid.GetCellValue(0, c) : grid.GetColLabelValue(c);
        title.Trim();
        while (title.EndsWith(wxString::FromUTF8("\u2191")) || title.EndsWith(wxString::FromUTF8("\u2193")))
            title.RemoveLast().Trim();
        out[std::size_t(c)] = into_u8(title);
    }
    return out;
}

// A cell's text without the indent a table may draw parts with; a checkbox cell's state.
std::string grid_cell(wxGrid& grid, int row, int col)
{
    wxGridTableBase* table = grid.GetTable();
    if (table->GetTypeName(row, col) == wxGRID_VALUE_BOOL && table->CanGetValueAs(row, col, wxGRID_VALUE_BOOL))
        return table->GetValueAsBool(row, col) ? "yes" : "no";
    wxString text = grid.GetCellValue(row, col);
    return into_u8(text.Trim().Trim(false));
}

// The column a table row is named and clicked by: its "Name" column, else its first titled one.
int grid_name_column(const std::vector<std::string>& titles)
{
    const auto name = std::find(titles.begin(), titles.end(), "Name");
    if (name != titles.end())
        return int(name - titles.begin());
    const auto titled = std::find_if(titles.begin(), titles.end(), [](const std::string& t) { return !t.empty(); });
    return titled == titles.end() ? -1 : int(titled - titles.begin());
}

// A table's rows, read-only: named by their "Name" cell, else by their row label where the table
// shows one, else by their first titled cell, with every titled cell as the value.
void grid_rows(wxGrid& grid, std::vector<ListRow>& out, std::size_t limit)
{
    if (grid.GetTable() == nullptr)
        return;
    const std::vector<std::string> titles = grid_titles(grid);
    const bool                     named  = std::find(titles.begin(), titles.end(), "Name") != titles.end();
    const int                      name   = grid_name_column(titles);
    for (int r = grid.GetColLabelSize() == 0 ? 1 : 0; r < grid.GetNumberRows() && out.size() < limit; ++r) {
        if (!grid.IsRowShown(r))
            continue;
        ListRow                  row;
        std::vector<std::string> cells;
        for (int c = 0; c < int(titles.size()); ++c)
            if (!titles[c].empty())
                cells.push_back(grid_cell(grid, r, c));
        row.path     = {!named && grid.GetRowLabelSize() > 0 ? into_u8(grid.GetRowLabelValue(r)) : name >= 0 ? grid_cell(grid, r, name) : std::string()};
        row.value    = joined(cells, " | ");
        row.selected = grid.GetGridCursorRow() == r;
        row.index    = r;
        out.push_back(std::move(row));
    }
}

// A report list's column titles, "#n" for an untitled one; nothing for the other list modes, whose
// items have only their text.
std::vector<std::string> list_ctrl_columns(wxListCtrl& list)
{
    std::vector<std::string> out;
    if (!list.InReportView())
        return out;
    for (int c = 0; c < list.GetColumnCount(); ++c) {
        wxListItem column;
        column.SetMask(wxLIST_MASK_TEXT);
        list.GetColumn(c, column);
        wxString title = column.GetText();
        title.Trim().Trim(false);
        out.push_back(title.empty() ? "#" + std::to_string(c + 1) : into_u8(title));
    }
    return out;
}

// A list control's items: named by their first column, with the other columns as the value.
void list_ctrl_rows(wxListCtrl& list, std::vector<ListRow>& out, std::size_t limit)
{
    const int columns = list.InReportView() ? list.GetColumnCount() : 1;
    for (long i = 0; i < list.GetItemCount() && out.size() < limit; ++i) {
        ListRow                  row;
        std::vector<std::string> cells;
        for (int c = 1; c < columns; ++c)
            cells.push_back(into_u8(list.GetItemText(i, c)));
        row.path     = {into_u8(list.GetItemText(i, 0))};
        row.value    = joined(cells, " | ");
        row.selected = list.GetItemState(i, wxLIST_STATE_SELECTED) != 0;
        row.index    = int(i);
        out.push_back(std::move(row));
    }
}

#ifdef SLIC3R_CAD
// The Design tab's feature tree and body lists: each row with the tips of its action icons, which
// `column` names.
void design_rows(DesignRowList& list, std::vector<ListRow>& out)
{
    const std::vector<DesignRowList::Row>& rows = list.rows();
    for (std::size_t i = 0; i < rows.size(); ++i) {
        ListRow                  row;
        std::vector<std::string> tips;
        for (const DesignRowList::Action& action : rows[i].actions)
            if (!action.icon.empty())
                tips.push_back(into_u8(action.tip));
        row.path     = {into_u8(rows[i].label)};
        row.note     = tips.empty() ? std::string() : "actions: " + joined(tips, " | ");
        row.selected = list.selection() == int(i);
        row.index    = int(i);
        out.push_back(std::move(row));
    }
}
#endif

// A step indicator's steps (the calibration's, a filament change's), in order: the current one and the
// ones done before it are noted. They show progress and take no click.
bool is_step_list(wxWindow* w) { return dynamic_cast<::StepIndicator*>(w) != nullptr || dynamic_cast<::FilamentStepIndicator*>(w) != nullptr; }

void step_rows(::StepCtrlBase& steps, std::vector<ListRow>& out, std::size_t limit)
{
    const int current = steps.GetSelection();
    for (unsigned i = 0; i < steps.GetCount() && out.size() < limit; ++i) {
        wxString text = steps.GetItemText(i);
        text.Replace("\n", " ");
        ListRow row;
        row.path  = {into_u8(text)};
        row.note  = int(i) == current ? "current" : int(i) < current ? "done" : "";
        row.index = int(i);
        out.push_back(std::move(row));
    }
}

// The Storage tab's cards, by file or folder name, a folder's noted so, with the buttons a card's hover
// bar shows, which `column` names.
void image_grid_rows(ImageGrid& grid, std::vector<ListRow>& out, std::size_t limit)
{
    for (std::size_t i = 0; i < grid.ItemCount() && out.size() < limit; ++i) {
        std::vector<std::string> actions;
        for (const wxString& action : grid.ItemActions(i))
            actions.push_back(into_u8(action));
        std::vector<std::string> notes;
        if (grid.ItemIsFolder(i))
            notes.emplace_back("folder");
        if (!actions.empty())
            notes.push_back("actions: " + joined(actions, " | "));
        ListRow row;
        row.path     = {grid.ItemName(i)};
        row.note     = joined(notes, ", ");
        row.selected = grid.ItemSelected(i);
        row.index    = int(i);
        out.push_back(std::move(row));
    }
}

// A card is pressed as a click on it, or on its button `column`, does.
json click_image_grid_row(ImageGrid& grid, const ListRow& row, const std::string& column, const ClickOptions& o)
{
    if (o.button != "left" || o.double_click || !o.modifiers.empty())
        throw ToolFailure("A card takes a plain left click, on itself or with column on one of its buttons");
    if (column.empty()) {
        grid.ClickItem(std::size_t(row.index));
        return {{"clicked", row.path.back()}};
    }
    if (!grid.PressItemAction(std::size_t(row.index), from_u8(column)))
        throw ToolFailure("\"" + row.path.back() + "\" has no button \"" + column + "\"", {{"actions", row.note}});
    return {{"clicked", row.path.back()}, {"action", column}};
}

std::optional<ListRow> find_row(wxWindow& list, const std::vector<std::string>& path, int twin)
{
    for (ListRow& row : list_rows(&list))
        if (row.path == path && row.twin == twin)
            return std::move(row);
    return std::nullopt;
}

json selected_rows(wxWindow& list)
{
    json out = json::array();
    for (const ListRow& row : list_rows(&list))
        if (row.selected)
            out.push_back(joined(row.path, ">"));
    return out;
}

void swallow_selection(wxDataViewEvent&) {}

// Sets a data view's selection as a click does, and tells its owner once, for the clicked row. The
// controls report a selection they are given differently (macOS each change it makes on the way, GTK
// and the generic control none), and a click reports it once.
void select_rows(wxDataViewCtrl& ctrl, const wxDataViewItemArray& selection, const wxDataViewItem& clicked)
{
    ctrl.Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, &swallow_selection);
    ctrl.SetSelections(selection);
    if (ctrl.IsSelected(clicked))
        ctrl.SetCurrentItem(clicked);
    ctrl.Unbind(wxEVT_DATAVIEW_SELECTION_CHANGED, &swallow_selection);
    wxDataViewEvent changed(wxEVT_DATAVIEW_SELECTION_CHANGED, &ctrl, clicked);
    send(&ctrl, changed);
}

json click_data_view_row(wxDataViewCtrl& ctrl, const ListRow& row, const std::string& column, const ClickOptions& o)
{
    const bool        right = o.button == "right";
    wxDataViewColumn* col   = data_view_column(ctrl, column);
    const int         mods  = parse_modifiers(o.modifiers);
    HeldKeys          held(modifier_keys(mods));
    ctrl.EnsureVisible(row.item, col); // expands the branches above it and scrolls to it
    scroll_into_view(&ctrl);
    const wxRect cell = ctrl.GetItemRect(row.item, col);
    // A row the list ends with can be only partly shown, its rect reaching past the list's edge: a click at
    // the middle of that rect is a click outside the list, which its owner ignores.
    const wxRect shown = cell.IsEmpty() ? wxRect() : cell.Intersect(ctrl.GetClientRect());
    if (shown.IsEmpty())
        throw ToolFailure("\"" + row.path.back() + "\" can't be scrolled into the list's view; make the window taller with window_set size");
    // The pointer stays on the cell for the click: the object list acts on the cell under it (Printable
    // toggles printability, Editing resets the row's settings).
    wxMouseState pointer;
    pointer.SetPosition(ctrl.ClientToScreen(wxPoint(shown.x + shown.width / 2, shown.y + shown.height / 2)));
    SyntheticInput::set_mouse(pointer);

    // A right click selects an unselected row only; Ctrl toggles a row in the selection, Shift selects
    // the shown rows from the current one.
    if (!right || !ctrl.IsSelected(row.item)) {
        wxDataViewItemArray selection;
        if (right || !ctrl.HasFlag(wxDV_MULTIPLE) || (mods & (wxMOD_CONTROL | wxMOD_SHIFT)) == 0) {
            selection.Add(row.item);
        } else if ((mods & wxMOD_CONTROL) != 0) {
            ctrl.GetSelections(selection);
            if (const int at = selection.Index(row.item); at != wxNOT_FOUND)
                selection.RemoveAt(std::size_t(at));
            else
                selection.Add(row.item);
        } else {
            const std::vector<ListRow> rows   = list_rows(&ctrl);
            const wxDataViewItem       anchor = ctrl.GetCurrentItem().IsOk() ? ctrl.GetCurrentItem() : row.item;
            int                        from = -1, to = -1;
            for (int i = 0; i < int(rows.size()); ++i) {
                if (rows[i].item == anchor)
                    from = i;
                if (rows[i].item == row.item)
                    to = i;
            }
            if (from < 0)
                from = to;
            for (int i = std::min(from, to); i <= std::max(from, to); ++i)
                if (rows[std::size_t(i)].shown)
                    selection.Add(rows[std::size_t(i)].item);
        }
        select_rows(ctrl, selection, row.item);
    }
#ifdef __WXOSX__
    // The native list acts on a click in an editable icon cell by starting to edit it, which the object
    // list turns into the column's action; elsewhere the owner acts on the cell under the pointer when
    // the selection changes.
    if (!right && !o.double_click && !column.empty() && col->GetRenderer() != nullptr &&
        dynamic_cast<wxDataViewBitmapRenderer*>(col->GetRenderer()) != nullptr && col->GetRenderer()->GetMode() == wxDATAVIEW_CELL_EDITABLE) {
        wxDataViewEvent edit(wxEVT_DATAVIEW_ITEM_EDITING_STARTED, &ctrl, col, row.item);
        send(&ctrl, edit);
    }
#endif
    if (o.double_click && !right) {
        wxDataViewEvent activated(wxEVT_DATAVIEW_ITEM_ACTIVATED, &ctrl, col, row.item);
        send(&ctrl, activated);
    }
    if (right) {
        wxDataViewEvent menu(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, &ctrl, col, row.item);
        send(&ctrl, menu);
    }
    return {{"clicked", joined(row.path, ">")}, {"selected", selected_rows(ctrl)}};
}

// Selects a list control's item as a click does: the list control sends wxEVT_LIST_ITEM_SELECTED for
// it (natively on Windows, from the generic control's highlighting elsewhere).
json click_list_ctrl_row(wxListCtrl& list, const ListRow& row, const ClickOptions& o)
{
    const bool right = o.button == "right";
    const long n     = row.index;
    const int  mods  = parse_modifiers(o.modifiers);
    const long state = wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED;
    if (!right || list.GetItemState(n, wxLIST_STATE_SELECTED) == 0) {
        if (!list.HasFlag(wxLC_SINGLE_SEL) && !right && (mods & (wxMOD_CONTROL | wxMOD_SHIFT)) != 0)
            list.SetItemState(n, list.GetItemState(n, wxLIST_STATE_SELECTED) != 0 ? 0 : state, state);
        else {
            for (long i = 0; i < list.GetItemCount(); ++i)
                if (i != n && list.GetItemState(i, wxLIST_STATE_SELECTED) != 0)
                    list.SetItemState(i, 0, wxLIST_STATE_SELECTED);
            list.SetItemState(n, state, state);
        }
        list.EnsureVisible(n);
    }
    auto item_event = [&](wxEventType type) {
        wxListEvent evt(type, list.GetId());
        evt.m_itemIndex = n;
        send(&list, evt);
    };
    if (o.double_click && !right)
        item_event(wxEVT_LIST_ITEM_ACTIVATED);
    if (right)
        item_event(wxEVT_LIST_ITEM_RIGHT_CLICK);
    return {{"clicked", joined(row.path, ">")}, {"selected", selected_rows(list)}};
}

json click_list_box_row(wxListBox& box, const ListRow& row, const ClickOptions& o)
{
    const bool     right = o.button == "right";
    const int      n     = row.index;
    const int      mods  = parse_modifiers(o.modifiers);
    const wxString text  = box.GetString(unsigned(n));
    if (!right || !box.IsSelected(n)) {
        if (box.HasMultipleSelection() && !right && (mods & (wxMOD_CONTROL | wxMOD_SHIFT)) != 0) {
            if (box.IsSelected(n))
                box.Deselect(n);
            else
                box.SetSelection(n);
        } else {
            if (box.HasMultipleSelection())
                box.DeselectAll();
            box.SetSelection(n);
        }
        command(&box, wxEVT_LISTBOX, n, text);
    }
    if (o.double_click && !right)
        command(&box, wxEVT_LISTBOX_DCLICK, n, text);
    if (right) {
        // As from the keyboard: the menu is for the selection.
        wxContextMenuEvent menu(wxEVT_CONTEXT_MENU, box.GetId(), wxDefaultPosition);
        send(&box, menu);
    }
    return {{"clicked", joined(row.path, ">")}, {"selected", selected_rows(box)}};
}

json click_grid_row(wxGrid& grid, const ListRow& row, const std::string& column, const ClickOptions& o)
{
    if (o.button != "left" || o.double_click)
        throw ToolFailure("A table row takes a single left click, which makes its cell the current one; the table is read-only here");
    const std::vector<std::string> titles = grid_titles(grid);
    int                            col    = grid_name_column(titles);
    if (!column.empty()) {
        col = -1;
        for (int c = 0; c < int(titles.size()); ++c)
            if (!titles[c].empty() && lower(titles[c]) == lower(column))
                col = c;
        if (col < 0)
            throw ToolFailure("The table has no column \"" + column + "\"", {{"columns", list_columns(&grid)}});
    }
    grid.GoToCell(row.index, std::max(col, 0)); // sends wxEVT_GRID_SELECT_CELL, as a click does
    return {{"clicked", joined(row.path, ">")}, {"column", col >= 0 ? titles[std::size_t(col)] : std::string()}};
}

#ifdef SLIC3R_CAD
// A click at the row's centre, or at its action icon whose tip `column` gives, through the list's own
// mouse handlers.
json click_design_row(DesignRowList& list, const ListRow& row, const std::string& column, const ClickOptions& o)
{
    const int n = row.index;
    if (!list.IsRowVisible(std::size_t(n)))
        list.ScrollToRow(std::size_t(n));
    wxRect cell = list.GetItemRect(std::size_t(n));
    if (!column.empty()) {
        const std::vector<DesignRowList::Action>& actions = list.rows()[std::size_t(n)].actions;
        std::size_t                               i       = 0;
        while (i < actions.size() && (actions[i].icon.empty() || lower(into_u8(actions[i].tip)) != lower(column)))
            ++i;
        if (i == actions.size())
            throw ToolFailure("\"" + row.path.back() + "\" has no action icon \"" + column + "\"", {{"actions", row.note}});
        cell = list.action_rect(n, i);
    }
    if (cell.IsEmpty())
        throw ToolFailure("\"" + row.path.back() + "\" can't be scrolled into the list's view");
    ClickOptions at = o;
    at.at_point     = true;
    at.x            = cell.x + cell.width / 2;
    at.y            = cell.y + cell.height / 2;
    click_window(&list, at);
    return {{"clicked", joined(row.path, ">")}};
}
#endif

} // namespace

std::vector<ListRow> list_rows(wxWindow* list, std::size_t limit)
{
    std::vector<ListRow> out;
    if (auto* view = dynamic_cast<wxDataViewCtrl*>(list))
        data_view_rows(*view, out, limit);
    else if (auto* box = dynamic_cast<wxListBox*>(list))
        list_box_rows(*box, out, limit);
    else if (auto* drop = dynamic_cast<DropDown*>(list))
        drop_down_rows(*drop, out, limit);
    else if (auto* grid = dynamic_cast<wxGrid*>(list))
        grid_rows(*grid, out, limit);
    else if (auto* items = dynamic_cast<wxListCtrl*>(list))
        list_ctrl_rows(*items, out, limit);
#ifdef SLIC3R_CAD
    else if (auto* design = dynamic_cast<DesignRowList*>(list))
        design_rows(*design, out);
#endif
    else if (auto* grid = dynamic_cast<ImageGrid*>(list))
        image_grid_rows(*grid, out, limit);
    else if (is_step_list(list))
        step_rows(*static_cast<::StepCtrlBase*>(list), out, limit);
    // Rows with the same labels are told apart by their order.
    std::map<std::vector<std::string>, int> seen;
    for (ListRow& row : out)
        row.twin = seen[row.path]++;
    return out;
}

bool is_row_list(wxWindow* w)
{
#ifdef SLIC3R_CAD
    if (dynamic_cast<DesignRowList*>(w) != nullptr)
        return true;
#endif
    return dynamic_cast<wxDataViewCtrl*>(w) != nullptr || dynamic_cast<wxListBox*>(w) != nullptr || dynamic_cast<DropDown*>(w) != nullptr ||
           dynamic_cast<wxGrid*>(w) != nullptr || dynamic_cast<wxListCtrl*>(w) != nullptr || dynamic_cast<ImageGrid*>(w) != nullptr ||
           is_step_list(w);
}

std::vector<std::string> list_columns(wxWindow* list)
{
    std::vector<std::string> out;
    if (auto* view = dynamic_cast<wxDataViewCtrl*>(list)) {
        const std::vector<wxDataViewColumn*> cols = shown_columns(*view);
        for (std::size_t i = 0; i < cols.size(); ++i)
            out.push_back(column_name(*view, *cols[i], i));
    } else if (auto* grid = dynamic_cast<wxGrid*>(list)) {
        for (const std::string& title : grid_titles(*grid))
            if (!title.empty())
                out.push_back(title);
    } else if (auto* items = dynamic_cast<wxListCtrl*>(list))
        out = list_ctrl_columns(*items);
    return out;
}

std::vector<std::pair<wxWindow*, ListRow>> find_rows(const std::vector<wxWindow*>& roots, const std::vector<std::string>& wanted)
{
    std::vector<std::pair<wxWindow*, ListRow>> out;
    const std::string                          current = current_marker();
    std::function<void(wxWindow*)>             visit   = [&](wxWindow* w) {
        if (!w->IsShownOnScreen())
            return;
        if (is_row_list(w))
            for (ListRow& row : list_rows(w))
                if (wanted.empty() || row_matches(row.path, wanted, current))
                    out.emplace_back(w, std::move(row));
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && dynamic_cast<wxPopupWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    for (wxWindow* root : roots) {
        visit(root);
        for (wxWindow* popup : popups_of(root))
            visit(popup);
    }
    return out;
}

json click_row(wxWindow& list, const ListRow& row, const std::string& column, const ClickOptions& o)
{
    if (!list.IsShownOnScreen())
        throw ToolFailure("The list is no longer shown; call widget_list again");
    if (!list.IsEnabled())
        throw ToolFailure("The list is disabled");
    if (!row.enabled)
        throw ToolFailure("\"" + row.path.back() + "\" is disabled");
    if (o.at_point)
        throw ToolFailure("x/y don't go with a row; name its cell with column");
    if (o.button != "left" && o.button != "right")
        throw ToolFailure("A row takes a left or right click");
    if (auto* view = dynamic_cast<wxDataViewCtrl*>(&list))
        return click_data_view_row(*view, row, column, o);
    if (auto* grid = dynamic_cast<wxGrid*>(&list))
        return click_grid_row(*grid, row, column, o);
#ifdef SLIC3R_CAD
    if (auto* design = dynamic_cast<DesignRowList*>(&list))
        return click_design_row(*design, row, column, o);
#endif
    if (auto* grid = dynamic_cast<ImageGrid*>(&list))
        return click_image_grid_row(*grid, row, column, o);
    if (is_step_list(&list))
        throw ToolFailure("A step indicator's steps show how far a process got; they take no click");
    if (!column.empty())
        throw ToolFailure("This list's rows are clicked whole; leave out column");
    if (auto* box = dynamic_cast<wxListBox*>(&list))
        return click_list_box_row(*box, row, o);
    if (auto* items = dynamic_cast<wxListCtrl*>(&list))
        return click_list_ctrl_row(*items, row, o);
    if (auto* drop = dynamic_cast<DropDown*>(&list)) {
        if (o.button != "left" || o.double_click || !o.modifiers.empty())
            throw ToolFailure("A drop-down list's row takes a plain left click, which picks it");
        if (!drop->ClickItem(row.index))
            throw ToolFailure("\"" + row.path.back() + "\" can't be picked");
        return {{"clicked", joined(row.path, ">")}};
    }
    throw ToolFailure("Not a list");
}

json input_row(wxWindow& list, const ListRow& row, const std::string& column, const json& value)
{
    if (!list.IsShownOnScreen())
        throw ToolFailure("The list is no longer shown; call widget_list again");
    if (!list.IsEnabled())
        throw ToolFailure("The list is disabled");
    if (dynamic_cast<wxGrid*>(&list) != nullptr)
        throw ToolFailure("Table cells are read-only here; edit object settings with settings_set {target: \"object\"}");
    const std::string text = value.is_string() ? lower(value.get<std::string>()) : value.dump();
    if (!value.is_boolean() && text != "true" && text != "false" && text != "1" && text != "0")
        throw ToolFailure("A row takes true or false, for its checkbox");
    const bool want = value.is_boolean() ? value.get<bool>() : (text == "true" || text == "1");
    if (auto* view = dynamic_cast<wxDataViewCtrl*>(&list)) {
        // The checkbox cell: the column named, else the row's first.
        wxDataViewModel*               model = view->GetModel();
        std::vector<wxDataViewColumn*> cols  = column.empty() ? shown_columns(*view) : std::vector<wxDataViewColumn*>{data_view_column(*view, column)};
        for (wxDataViewColumn* col : cols) {
            wxVariant now;
            model->GetValue(now, row.item, col->GetModelColumn());
            if (now.GetType() != "bool")
                continue;
            view->EnsureVisible(row.item, col);
            // What the toggle renderer does on a click; the model's notifier tells the owner
            // (wxEVT_DATAVIEW_ITEM_VALUE_CHANGED).
            if (now.GetBool() != want)
                model->ChangeValue(wxVariant(want), row.item, col->GetModelColumn());
            model->GetValue(now, row.item, col->GetModelColumn());
            return {{"row", joined(row.path, ">")}, {"checked", now.GetBool()}};
        }
    } else if (auto* checks = dynamic_cast<wxCheckListBox*>(&list)) {
        const unsigned n = unsigned(row.index);
        if (checks->IsChecked(n) != want) {
            checks->Check(n, want);
            command(checks, wxEVT_CHECKLISTBOX, int(n), checks->GetString(n));
        }
        return {{"row", joined(row.path, ">")}, {"checked", checks->IsChecked(n)}};
    }
    throw ToolFailure("This row has no checkbox; use widget_click");
}

// ---- snapshot ---------------------------------------------------------------------------------

bool UiInspector::push(UiNode node, UiTarget target, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& o)
{
    if (!o.query.empty()) {
        const std::string q = lower(o.query);
        if (lower(node.label).find(q) == std::string::npos && lower(node.value).find(q) == std::string::npos &&
            lower(node.name).find(q) == std::string::npos && lower(node.cls).find(q) == std::string::npos && lower(node.kind) != q &&
            lower(node.option).find(q) == std::string::npos)
            return false;
    }
    const bool web = target.kind == UiTarget::Kind::WebElement;
    if (web ? int(m_web_nodes) >= o.max_web_nodes : int(nodes.size() - m_web_nodes) >= o.max_nodes) {
        ++omitted;
        return false;
    }
    if (web)
        ++m_web_nodes;
    node.ref = add_ref(std::move(target));
    nodes.push_back(std::move(node));
    return true;
}

std::string UiInspector::add_ref(UiTarget target)
{
    const uint64_t generation = m_ui_generation();
    std::function<bool()> alive;
    char                  kind = 'w';
    switch (target.kind) {
    case UiTarget::Kind::Window: {
        wxWeakRef<wxWindow> weak = target.window;
        const int           page = target.page;
        const std::string   text = target.name;
        alive = [weak, page, text] {
            wxWindow* w = weak.get();
            if (w == nullptr || page < 0)
                return w != nullptr;
            auto* book = dynamic_cast<wxBookCtrlBase*>(w);
            return book != nullptr && page < int(book->GetPageCount()) && into_u8(book->GetPageText(size_t(page))) == text;
        };
        break;
    }
    case UiTarget::Kind::MenuItem: {
        kind = 'm';
        const int id = target.menu_id;
        const std::string path = target.menu_path;
        alive = [id, path] {
            std::string now;
            return find_menu_item(id, &now) != nullptr && now == path;
        };
        break;
    }
    case UiTarget::Kind::ToolbarItem: {
        kind = 't';
        GLCanvas3D* canvas = target.canvas;
        const std::string name = target.name;
        alive = [canvas, name] { return is_live_canvas(canvas) && canvas->get_main_toolbar().get_item(name) != nullptr; };
        break;
    }
    case UiTarget::Kind::Gizmo: {
        kind = 'z';
        GLCanvas3D* canvas = target.canvas;
        alive = [canvas] { return is_live_canvas(canvas); };
        break;
    }
    case UiTarget::Kind::Row: {
        kind  = 'r';
        alive = [weak = target.window, path = target.row_path, twin = target.row_twin] {
            wxWindow* w = weak.get();
            return w != nullptr && find_row(*w, path, twin).has_value();
        };
        break;
    }
    case UiTarget::Kind::PlateIcon: {
        kind  = 'p';
        alive = [canvas = target.canvas, id = target.plate * kPlateIconCount + target.plate_action] {
            return is_live_canvas(canvas) && plate_picking_ids(*canvas).count(id) > 0;
        };
        break;
    }
    case UiTarget::Kind::ImGuiItem: {
        kind = 'g';
        GLCanvas3D* canvas = target.canvas;
        alive = [canvas, id = target.imgui_id, name = target.imgui_name, window = target.imgui_window, twins = target.imgui_twins] {
            return is_live_canvas(canvas) && wxGetApp().imgui() != nullptr &&
                   imgui_find_item(wxGetApp().imgui()->recorded_items(canvas), id, name, window, twins).has_value();
        };
        break;
    }
    case UiTarget::Kind::WebElement: {
        // The page says whether the element is still there when the ref is used.
        kind  = 'd';
        alive = [weak = target.window] { return weak.get() != nullptr && weak->IsShownOnScreen(); };
        break;
    }
    }
    return m_refs.add(kind, generation, std::move(target), std::move(alive));
}

void UiInspector::add_menus(wxMenu* menu, const std::string& path, wxWindow* frame, int depth, std::vector<UiNode>& nodes,
                            std::size_t& omitted, const SnapshotOptions& o)
{
    for (wxMenuItem* item : menu->GetMenuItems()) {
        if (item->IsSeparator())
            continue;
        const std::string label = menu_label(*item);
        const std::string here  = path + ">" + label;
        UiNode node;
        node.kind    = item->IsSubMenu() ? "menu" : "menu_item";
        node.label   = label;
        node.enabled = menu_item_reachable(*item);
        node.depth   = depth;
        if (item->IsCheckable())
            node.checked = item->IsChecked() ? 1 : 0;
        if (item->IsSubMenu()) {
            // Submenus are listed for structure; their items carry the refs.
            if (o.query.empty() && int(nodes.size() - m_web_nodes) < o.max_nodes) {
                node.ref = "-";
                nodes.push_back(node);
            }
            add_menus(item->GetSubMenu(), here, frame, depth + 1, nodes, omitted, o);
            continue;
        }
        UiTarget t;
        t.kind      = UiTarget::Kind::MenuItem;
        t.window    = frame;
        t.menu_id   = item->GetId();
        t.menu_path = here;
        t.locator   = {{"menu", here}};
        push(std::move(node), std::move(t), nodes, omitted, o);
    }
}

void UiInspector::add_canvas_items(GLCanvas3D& canvas, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& o)
{
    // Plate icons and ImGui items are what the last frame drew. A canvas that changed since (a new
    // project, a tab just shown) waits for its paint, which a Wayland compositor holds back until its
    // frame callback, so it is drawn now and the items match it.
    if (canvas.get_wxglcanvas()->IsShownOnScreen()) {
        canvas.set_as_dirty();
        canvas.render();
    }
    const std::string cname   = canvas_name(&canvas);
    bool              changed = false;
    for (GLToolbarItem* item : toolbar_items(canvas.get_main_toolbar(), &changed)) {
        if (item == nullptr || item->is_separator() || !canvas.get_main_toolbar().is_item_visible(item->get_name()))
            continue;
        UiNode node;
        node.kind    = "gltoolbar";
        node.label   = item->get_tooltip().substr(0, item->get_tooltip().find('\n'));
        node.name    = item->get_name();
        node.enabled = !item->is_disabled();
        node.checked = item->is_pressed() ? 1 : -1;
        node.depth   = depth;
        UiTarget t;
        t.kind    = UiTarget::Kind::ToolbarItem;
        t.window  = canvas.get_wxglcanvas();
        t.canvas  = &canvas;
        t.name    = item->get_name();
        t.locator = {{"gltoolbar", item->get_name()}, {"canvas", cname}};
        push(std::move(node), std::move(t), nodes, omitted, o);
    }
    if (changed)
        canvas.set_as_dirty();
    GLGizmosManager& gizmos = canvas.get_gizmos_manager();
    if (gizmos.is_enabled())
        for (int type = 0; type < int(GLGizmosManager::Undefined); ++type) {
            GLGizmoBase* g = gizmos.get_gizmo(GLGizmosManager::EType(type));
            if (g == nullptr)
                continue;
            // The toolbar's gizmos, and on the Prepare canvas the two that open from the object list
            // while they can open now: Simplify, and SVG on a selected SVG part.
            const bool on_toolbar = gizmos.is_on_toolbar(GLGizmosManager::EType(type));
            const bool prepare    = cname == std::string("3d");
            if (!on_toolbar && !(prepare && type == GLGizmosManager::Simplify && g->is_activable()) &&
                !(prepare && type == GLGizmosManager::Svg && selection_is_svg_part(canvas)))
                continue;
            UiNode node;
            node.kind    = "gizmo";
            node.label   = gizmo_name(type);
            node.enabled = g->is_activable();
            node.checked = gizmos.get_current_type() == GLGizmosManager::EType(type) ? 1 : 0;
            node.note    = on_toolbar ? "toolbar" : "no toolbar icon";
            node.depth   = depth;
            UiTarget t;
            t.kind    = UiTarget::Kind::Gizmo;
            t.window  = canvas.get_wxglcanvas();
            t.canvas  = &canvas;
            t.gizmo   = type;
            t.name    = node.label;
            t.locator = {{"gizmo", node.label}, {"canvas", cname}};
            push(std::move(node), std::move(t), nodes, omitted, o);
        }
    // The Prepare view's plates, then the current plate's icons; a plate_icon locator reaches the
    // icons of any plate.
    if (cname == std::string("3d")) {
        PartPlateList&      plates  = wxGetApp().plater()->get_partplate_list();
        const std::set<int> shown   = plate_picking_ids(canvas);
        const int           current = plates.get_curr_plate_index();
        auto add = [&](int plate, int action) {
            if (shown.count(plate * kPlateIconCount + action) == 0)
                return;
            UiNode node;
            node.kind  = "plate_icon";
            node.label = action == 0 ? plate_label(*plates.get_plate(plate)) : plate_icon_name(action);
            node.name  = action == 0 ? "plate" : "";
            node.note  = "plate " + std::to_string(plate) + (action == 0 && plate == current ? ", current" : "");
            if (action == plate_icon_action("lock"))
                node.checked = plates.is_locked(plate) ? 1 : 0;
            node.depth = depth;
            UiTarget t;
            t.kind         = UiTarget::Kind::PlateIcon;
            t.window       = canvas.get_wxglcanvas();
            t.canvas       = &canvas;
            t.name         = plate_icon_name(action);
            t.plate        = plate;
            t.plate_action = action;
            t.locator      = {{"plate_icon", t.name}, {"plate", plate}};
            push(std::move(node), std::move(t), nodes, omitted, o);
        };
        for (int plate = 0; plate < plates.get_plate_count(); ++plate)
            add(plate, 0);
        for (int action = 1; action < kPlateIconCount; ++action)
            add(current, action);
    }
    if (o.include_imgui && wxGetApp().imgui() != nullptr)
        add_imgui_items(canvas, depth, nodes, omitted, o);
}

// The ImGui windows of a canvas's last frame, each with its items and text in reading order. Text
// is listed for reading only: it has no ref and no locator matches it.
void UiInspector::add_imgui_items(GLCanvas3D& canvas, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& o)
{
    const std::string cname  = canvas_name(&canvas);
    const auto        items  = wxGetApp().imgui()->recorded_items(&canvas);
    const auto        texts  = wxGetApp().imgui()->recorded_texts(&canvas);
    const auto        labels = imgui_display_labels(items, texts);

    // A window's items and texts, row by row (by their middles: a label sits lower than its field's
    // frame) and left to right.
    struct Entry
    {
        float       y, x; // middle, left
        int         item; // index into items, or -1 for texts[text]
        std::size_t text;
    };
    std::vector<std::string>                   windows;
    std::map<std::string, std::vector<Entry>> entries;
    auto add = [&](const std::string& window, Entry e) {
        if (entries.find(window) == entries.end())
            windows.push_back(window);
        entries[window].push_back(e);
    };
    for (std::size_t i = 0; i < items.size(); ++i)
        if (!labels[i].empty() || !imgui_item_name(items[i]).empty())
            add(items[i].window, {items[i].y + items[i].h / 2.f, items[i].x, int(i), 0});
    for (std::size_t i = 0; i < texts.size(); ++i)
        add(texts[i].window, {texts[i].y + texts[i].h / 2.f, texts[i].x, -1, i});

    // Nodes without a ref (window headers, text) obey the query and the node limit too.
    auto push_plain = [&](UiNode node) {
        if (!o.query.empty()) {
            const std::string q = lower(o.query);
            if (lower(node.label).find(q) == std::string::npos && lower(node.kind) != q)
                return;
        }
        if (int(nodes.size() - m_web_nodes) >= o.max_nodes) {
            ++omitted;
            return;
        }
        node.ref = "-";
        nodes.push_back(std::move(node));
    };
    // The name the code gave a window (a popup's), else its ImGui name's label.
    auto window_label = [&](const std::string& window) {
        for (const Entry& e : entries[window]) {
            const std::string& named = e.item < 0 ? texts[e.text].window_name : items[std::size_t(e.item)].window_name;
            if (!named.empty())
                return named;
        }
        return imgui_window_label(window);
    };
    for (const std::string& window : windows) {
        UiNode header;
        header.kind  = "imgui_window";
        header.label = window_label(window);
        header.depth = depth;
        // A child window is "<parent>/<name>_<8 hex digits>"; its name says which part of the panel it is.
        if (const auto slash = window.rfind('/'); slash != std::string::npos) {
            const std::string child = window.substr(slash + 1);
            const std::string stem  = child.size() > 9 ? child.substr(0, child.size() - 9) : child;
            header.name             = imgui_label_name(stem).empty() ? clean_imgui_label(stem) : imgui_label_name(stem);
        }
        if (ImGuiWindow* w = ImGui::GetCurrentContext() != nullptr ? ImGui::FindWindowByName(window.c_str()) : nullptr) {
            const wxPoint at = imgui_to_canvas(canvas, w->Pos.x, w->Pos.y);
            const wxPoint br = imgui_to_canvas(canvas, w->Pos.x + w->Size.x, w->Pos.y + w->Size.y);
            header.x = at.x, header.y = at.y, header.w = br.x - at.x, header.h = br.y - at.y;
            if (w->ScrollMax.y > 0.f)
                header.note = "scroll " + std::to_string(int(w->Scroll.y)) + "/" + std::to_string(int(w->ScrollMax.y)) +
                              "; mouse_gesture wheel over it scrolls it";
        }
        push_plain(std::move(header));

        std::vector<Entry>& list = entries[window];
        std::stable_sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) { return a.y < b.y; });
        for (auto row = list.begin(); row != list.end();) {
            const auto end = std::find_if(row, list.end(), [&](const Entry& e) { return e.y - row->y > 4.f; });
            std::stable_sort(row, end, [](const Entry& a, const Entry& b) { return a.x < b.x; });
            row = end;
        }
        for (const Entry& e : list) {
            if (e.item < 0) {
                const ImGuiWrapper::RecordedText& text = texts[e.text];
                UiNode node;
                node.kind  = "text";
                node.label = text.text;
                std::replace(node.label.begin(), node.label.end(), '\n', ' ');
                node.depth = depth + 1;
                const wxPoint at = imgui_to_canvas(canvas, text.x, text.y);
                const wxPoint br = imgui_to_canvas(canvas, text.x + text.w, text.y + text.h);
                node.x = at.x, node.y = at.y, node.w = br.x - at.x, node.h = br.y - at.y;
                push_plain(std::move(node));
                continue;
            }
            const ImGuiWrapper::RecordedItem& item = items[std::size_t(e.item)];
            const std::string                 name = imgui_item_name(item);
            const wxPoint at = imgui_to_canvas(canvas, item.x, item.y);
            const wxPoint br = imgui_to_canvas(canvas, item.x + item.w, item.y + item.h);
            UiNode        node;
            node.kind  = "imgui";
            node.cls   = imgui_kind(item);
            node.label = labels[std::size_t(e.item)];
            node.name  = name == node.label ? std::string() : name;
            node.value = imgui_value(item);
            node.focused = item.focused;
            node.enabled = !item.disabled;
            if (item.flags & ImGuiItemStatusFlags_Checkable)
                node.checked = (item.flags & ImGuiItemStatusFlags_Checked) ? 1 : 0;
            if ((node.cls == "slider" || node.cls == "drag") && (item.flags & ImGuiItemStatusFlags_Inputable) == 0)
                node.note = "no typing";
            if (item.clipped)
                node.note += std::string(node.note.empty() ? "" : ", ") + "clipped: widget_click and widget_set_value scroll it into view";
            node.depth = depth + 1;
            node.x = at.x, node.y = at.y, node.w = br.x - at.x, node.h = br.y - at.y;
            UiTarget t;
            t.kind         = UiTarget::Kind::ImGuiItem;
            t.window       = canvas.get_wxglcanvas();
            t.canvas       = &canvas;
            t.imgui_id     = item.id;
            t.imgui_label  = node.label.empty() ? name : node.label;
            t.imgui_name   = name;
            t.imgui_window = item.window;
            t.imgui_twins  = imgui_twins(items, name, item.window);
            t.x = item.x, t.y = item.y, t.w = item.w, t.h = item.h;
            // The shown label when no other item in its window shares it, else the name when that is
            // unique, else both (Cut's "Keep" checkboxes, named by their row); locator_for() adds an
            // index when even both repeat.
            const std::string wlabel = imgui_item_window(item);
            int               same_label = 0, same_name = 0;
            for (std::size_t j = 0; j < items.size(); ++j)
                if (imgui_item_window(items[j]) == wlabel) {
                    same_label += labels[j] == node.label ? 1 : 0;
                    same_name += imgui_item_name(items[j]) == name ? 1 : 0;
                }
            if (!node.label.empty() && (same_label == 1 || name.empty()))
                t.locator = {{"imgui", node.label}};
            else if (node.label.empty() || same_name == 1)
                t.locator = {{"imgui_name", name}};
            else
                t.locator = {{"imgui", node.label}, {"imgui_name", name}};
            if (!wlabel.empty())
                t.locator["window"] = wlabel;
            t.locator["canvas"] = cname;
            push(std::move(node), std::move(t), nodes, omitted, o);
        }
    }
}

void UiInspector::walk(wxWindow* w, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& o)
{
    if (o.visible_only && !w->IsShownOnScreen())
        return;
    const std::string kind = kind_of(w);
    const std::string name = meaningful_name(w);
    std::string       label = label_of(w);
    const bool        top   = dynamic_cast<wxTopLevelWindow*>(w) != nullptr;
    const bool        popup = kind == "popup";
    const bool interesting  = top || (!kind.empty() && (kind != "label" || !label.empty())) || !name.empty();
    const bool        list  = is_row_list(w);
    int        child_depth  = depth;
    if (interesting) {
        UiNode node;
        node.kind    = kind.empty() ? "panel" : kind;
        node.cls     = short_class(w);
        node.value   = value_of(w);
        node.label   = label == node.value ? std::string() : label;
        node.name    = name;
        node.option  = option_key_of(w);
        node.enabled = check_part(w)->IsEnabled();
        node.focused = wxWindow::FindFocus() == w;
        node.checked = checked_of(w);
        node.depth   = depth;
        if (list)
            if (const std::vector<std::string> columns = list_columns(w); columns.size() > 1)
                node.note = "columns: " + joined(columns, " | ");
        if (kind == "webview")
            if (auto page = o.pages.find(w); page != o.pages.end()) {
                if (page->second.contains("note"))
                    node.note = page->second["note"].get<std::string>();
                else if (page->second.value("ready", std::string("complete")) != "complete")
                    node.note = "loading";
            }
        const wxPoint pos  = top || popup ? w->GetScreenPosition() : client_pos_in_tlw(w);
        const wxSize  size = w->GetSize();
        node.x = pos.x, node.y = pos.y, node.w = size.x, node.h = size.y;
        UiTarget t;
        t.kind   = UiTarget::Kind::Window;
        t.window = w;
        wxWindow* tlw = owning_window(w);
        // A web view's class differs per platform (WebKit, WebView2), so its locator names the kind.
        t.locator = {{"class", kind == "webview" ? kind : node.cls}};
        if (!label.empty())
            t.locator["label"] = label;
        if (!name.empty())
            t.locator["name"] = name;
        if (!node.option.empty())
            t.locator = {{"option", node.option}};
        // The main window's title follows the project name, so its widgets are found without it.
        if (tlw != nullptr && tlw != w && tlw != wxGetApp().mainframe)
            t.locator["within"] = label_of(tlw);
        push(std::move(node), std::move(t), nodes, omitted, o);
        child_depth = depth + 1;
    }
    // The parts the control draws itself, each listed as a checkbox of its own: a publish row's tick has
    // no window a walk would find. Listed even when the control is not a node of its own (OG_CustomCtrl is
    // a plain panel): its parts are what a tool reaches.
    if (auto* targets = dynamic_cast<CustomHitTargets*>(w)) {
        const wxPoint base  = client_pos_in_tlw(w);
        wxWindow*     owner = owning_window(w);
        for (const CustomHitTargets::Target& part : targets->hit_targets()) {
            if (part.rect.IsEmpty())
                continue;
            UiNode child;
            child.kind    = "checkbox";
            child.cls     = short_class(w);
            child.label   = into_u8(part.label);
            child.name    = part.name;
            child.option  = part.name;
            child.enabled = part.enabled;
            child.checked = part.checked ? 1 : 0;
            child.depth   = child_depth;
            // The part's rect is logical, as the control draws it; the node's position is in device
            // pixels, as every other node's is.
            const wxPoint offset(w->FromDIP(part.rect.x), w->FromDIP(part.rect.y));
            child.x = base.x + offset.x, child.y = base.y + offset.y;
            child.w = w->FromDIP(part.rect.GetWidth()), child.h = w->FromDIP(part.rect.GetHeight());
            UiTarget pt;
            pt.kind    = UiTarget::Kind::Window;
            pt.window  = w;
            pt.part    = part.name;
            pt.locator = {{"part", part.name}};
            if (owner != nullptr && owner != w && owner != wxGetApp().mainframe)
                pt.locator["within"] = label_of(owner);
            push(std::move(child), std::move(pt), nodes, omitted, o);
        }
    }
    if (top && w == wxGetApp().mainframe && o.include_menus) {
        const auto menus = main_menus();
        // Each menu tree's handlers run once: Windows' top bar holds the menus after File in one menu.
        std::set<wxMenu*> updated;
        for (const auto& entry : menus)
            if (updated.insert(&menu_root(*entry.second)).second)
                update_menu_ui(*entry.second, *w);
        for (const auto& [label_text, menu] : menus) {
            if (o.query.empty() && int(nodes.size() - m_web_nodes) < o.max_nodes) {
                UiNode m;
                m.ref   = "-";
                m.kind  = "menu";
                m.label = label_text;
                m.depth = child_depth;
                nodes.push_back(m);
            }
            add_menus(menu, label_text, w, child_depth + 1, nodes, omitted, o);
        }
    }
    if (kind == "canvas")
        for (GLCanvas3D* canvas : ui_canvases())
            if (canvas->get_wxglcanvas() == w)
                add_canvas_items(*canvas, child_depth, nodes, omitted, o);
    // A notebook's pages, so one can be picked by its tab.
    if (auto* book = dynamic_cast<wxBookCtrlBase*>(w); book != nullptr && kind == "tabs")
        for (size_t i = 0; i < book->GetPageCount(); ++i) {
            UiNode page;
            page.kind    = "tab";
            page.label   = into_u8(book->GetPageText(i));
            page.checked = book->GetSelection() == int(i) ? 1 : 0;
            page.depth   = child_depth;
            UiTarget t;
            t.kind    = UiTarget::Kind::Window;
            t.window  = book;
            t.page    = int(i);
            t.name    = page.label;
            t.locator = {{"tab", page.label}};
            if (wxWindow* tlw = owning_window(book); tlw != nullptr && tlw != wxGetApp().mainframe)
                t.locator["within"] = label_of(tlw);
            push(std::move(page), std::move(t), nodes, omitted, o);
        }
    // A list's rows; row locators find them again by their labels (locator_for()).
    if (list)
        for (ListRow& r : list_rows(w)) {
            UiNode row;
            row.kind    = "row";
            row.label   = r.path.back();
            row.value   = r.value;
            row.checked = r.checked;
            row.enabled = r.enabled && w->IsEnabled();
            row.note    = r.selected ? (r.note.empty() ? "selected" : r.note + ", selected") : r.note;
            row.depth   = child_depth + r.depth;
            UiTarget t;
            t.kind     = UiTarget::Kind::Row;
            t.window   = w;
            t.row_path = std::move(r.path);
            t.row_twin = r.twin;
            push(std::move(row), std::move(t), nodes, omitted, o);
        }
    if (auto* web = dynamic_cast<wxWebView*>(w); web != nullptr && interesting)
        add_page(*web, child_depth, nodes, omitted, o);
    // Web views and canvases are listed by their own means; Orca's composite inputs are one
    // control to the agent, not their inner text field and buttons, nor a labelled checkbox's check
    // and label; a table's inner windows are its rows.
    if (kind == "webview" || kind == "canvas" || kind == "text" || kind == "spin" || kind == "combo" || kind == "checkbox" ||
        dynamic_cast<wxGrid*>(w) != nullptr)
        return;
    // Popups are listed after the window they belong to (snapshot()).
    for (wxWindow* child : w->GetChildren())
        if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && dynamic_cast<wxPopupWindow*>(child) == nullptr && !skipped_by_walks(child))
            walk(child, child_depth, nodes, omitted, o);
}

// A page's elements as the tool read them before the walk (SnapshotOptions::pages), under its web
// view; refs to them carry the page's document, which the page checks at use.
void UiInspector::add_page(wxWebView& web, int depth, std::vector<UiNode>& nodes, std::size_t& omitted, const SnapshotOptions& o)
{
    const auto it = o.pages.find(&web);
    if (it == o.pages.end() || !it->second.contains("nodes"))
        return;
    const json&       page   = it->second;
    const std::string doc    = page.value("doc", std::string());
    const std::string within = within_of(&web);
    for (PageNode& p : page_nodes(page, depth, client_pos_in_tlw(&web), page_scale(&web, page.value("dpr", 1.0)))) {
        UiTarget t;
        t.kind       = UiTarget::Kind::WebElement;
        t.window     = &web;
        t.web_key    = std::move(p.key);
        t.web_doc    = doc;
        t.web_kind   = p.node.kind;
        t.web_label  = p.node.label;
        t.web_within = within;
        push(std::move(p.node), std::move(t), nodes, omitted, o);
    }
    omitted += page.value("omitted", std::size_t(0));
}

std::vector<wxWindow*> UiInspector::snapshot_roots(const SnapshotOptions& o)
{
    std::vector<wxWindow*> roots;
    // A window, then the popups that opened from it, before any window above it.
    auto with_popups = [&roots](wxWindow* top) {
        roots.push_back(top);
        for (wxWindow* popup : popups_of(top))
            roots.push_back(popup);
    };
    if (o.root == "dialog") {
        if (wxDialog* d = m_modals.top())
            with_popups(d);
        else
            throw ToolFailure(no_modal_dialog(m_modals));
    } else if (o.root == "main") {
        if (wxGetApp().mainframe == nullptr)
            throw ToolFailure("The main window is not up yet");
        with_popups(wxGetApp().mainframe);
    } else if (o.root == "popup") {
        for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
            for (wxWindow* popup : popups_of(tlw))
                roots.push_back(popup);
    } else if (o.root == "all" || o.root.empty()) {
        for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
            with_popups(tlw);
    } else {
        const UiTarget t = resolve(json(o.root));
        if (t.kind != UiTarget::Kind::Window || t.window.get() == nullptr)
            throw ToolFailure("target must be all, main, dialog, popup or the ref of a window");
        roots.push_back(t.window.get());
    }
    return roots;
}

std::vector<wxWebView*> UiInspector::snapshot_pages(const SnapshotOptions& o, std::vector<wxWebView*>* behind)
{
    std::vector<wxWebView*> out;
    wxDialog*               top = m_modals.top();
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        if (!w->IsShownOnScreen() || hidden_from_automation(w))
            return;
        if (auto* web = dynamic_cast<wxWebView*>(w)) {
            // A page under a modal dialog takes no input, so it is not read.
            if (top == nullptr || owning_window(web) == top)
                out.push_back(web);
            else if (behind != nullptr)
                behind->push_back(web);
            return;
        }
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && dynamic_cast<wxPopupWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    if (o.include_web)
        for (wxWindow* root : snapshot_roots(o))
            visit(root);
    return out;
}

std::vector<wxWebView*> UiInspector::web_views(const std::string& within)
{
    std::vector<wxWebView*> out;
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        if (!w->IsShownOnScreen())
            return;
        if (auto* web = dynamic_cast<wxWebView*>(w)) {
            out.push_back(web);
            return;
        }
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
        if (within.empty() || label_of(tlw) == within)
            visit(tlw);
    return out;
}

json UiInspector::snapshot(const SnapshotOptions& o)
{
    std::vector<UiNode> nodes;
    std::size_t         omitted = 0;
    m_web_nodes                 = 0;
    for (wxWindow* root : snapshot_roots(o))
        walk(root, 0, nodes, omitted, o);
    json out{{"tree", format_snapshot(nodes, omitted)}, {"nodes", nodes.size()}};
    if (omitted > 0)
        out["omitted"] = omitted;
    json dialogs = m_modals.snapshot();
    if (!dialogs.empty())
        out["dialogs"] = std::move(dialogs);
    return out;
}

namespace {

// Whether `w` shows a web view, outside the windows and panes hidden from automation.
bool shows_web_view(wxWindow* w)
{
    if (dynamic_cast<wxWebView*>(w) != nullptr)
        return w->IsShownOnScreen();
    for (wxWindow* child : w->GetChildren())
        if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && dynamic_cast<wxPopupWindow*>(child) == nullptr && child->IsShown() &&
            !skipped_by_walks(child) && shows_web_view(child))
            return true;
    return false;
}

} // namespace

json UiInspector::window_entry(wxTopLevelWindow& tlw, bool modal)
{
    const bool        main  = &tlw == wxGetApp().mainframe;
    auto*             dlg   = dynamic_cast<wxDialog*>(&tlw);
    const std::string title = label_of(&tlw);
    json w{{"title", title},
           {"kind", main ? "main" : dynamic_cast<wxAuiFloatingFrame*>(&tlw) != nullptr ? "panel" : dlg != nullptr ? "dialog" : "window"},
           {"modal", modal}};
    if (tlw.GetName() == kHiddenFromAutomation) {
        w["hidden"] = true;
    } else if (dlg != nullptr && is_native_dialog(dlg)) {
        // dialog_answer answers it; no other tool reaches into it.
        w["native"] = true;
    } else {
        // The locator widget_list gives the window, so a journal records the same.
        UiTarget t;
        t.kind    = UiTarget::Kind::Window;
        t.window  = &tlw;
        t.locator = {{"class", short_class(&tlw)}};
        if (!title.empty())
            t.locator["label"] = title;
        if (const std::string name = meaningful_name(&tlw); !name.empty())
            t.locator["name"] = name;
        w["ref"] = add_ref(std::move(t));
        w["web"] = shows_web_view(&tlw);
        if (window_positions_known()) {
            const wxPoint pos = tlw.GetScreenPosition();
            w["x"] = pos.x, w["y"] = pos.y;
        }
        const wxSize size = window_size(tlw);
        w["width"] = size.x, w["height"] = size.y;
        w["state"] = window_state(tlw);
        // The main window's style leaves wxRESIZE_BORDER out on macOS, where a person resizes it all the same.
        w["resizable"] = main || tlw.HasFlag(wxRESIZE_BORDER);
    }
    return w;
}

json UiInspector::windows()
{
    const std::vector<wxDialog*>& modals = m_modals.stack();
    json                          out    = json::array();
    if (wxGetApp().mainframe != nullptr && wxGetApp().mainframe->IsShown())
        out.push_back(window_entry(*wxGetApp().mainframe, false));
    for (wxWindow* w : wxTopLevelWindows) {
        auto* tlw = dynamic_cast<wxTopLevelWindow*>(w);
        if (tlw == nullptr || !tlw->IsShown() || tlw == wxGetApp().mainframe || std::find(modals.begin(), modals.end(), tlw) != modals.end())
            continue;
        // A window hidden from automation is the only modal one the tracker leaves off its stack.
        auto* dlg = dynamic_cast<wxDialog*>(tlw);
        out.push_back(window_entry(*tlw, dlg != nullptr && dlg->IsModal()));
    }
    // A native dialog may not report itself shown while its box is up.
    for (wxDialog* d : modals)
        if (d->IsShown() || is_native_dialog(d))
            out.push_back(window_entry(*d, true));
    return out;
}

// ---- resolution -------------------------------------------------------------------------------

UiTarget UiInspector::resolve(const json& target)
{
    if (target.is_string()) {
        std::string     err;
        const UiTarget* t = m_refs.resolve(target.get<std::string>(), m_ui_generation(), err);
        if (t == nullptr)
            throw ToolFailure(err);
        UiTarget out = *t;
        // The item may have moved since the snapshot, changed its id with its label, or been renamed by
        // its place ("Layer 3" becoming "Layer 2" when a layer before it goes).
        if (out.kind == UiTarget::Kind::ImGuiItem) {
            const auto items = wxGetApp().imgui()->recorded_items(out.canvas);
            if (const auto at = imgui_find_item(items, out.imgui_id, out.imgui_name, out.imgui_window, out.imgui_twins)) {
                const ImGuiWrapper::RecordedItem& item = items[*at];
                out.imgui_id   = item.id;
                out.imgui_name = imgui_item_name(item);
                out.x = item.x, out.y = item.y, out.w = item.w, out.h = item.h;
            }
        }
        return out;
    }
    if (!target.is_object())
        throw ToolFailure("target must be a ref from widget_list or a locator object");
    // A ref written the way locators are, {ref: "w12"}.
    if (target.size() == 1 && target.contains("ref") && target["ref"].is_string())
        return resolve(target["ref"]);
    if (is_web_locator(target))
        throw ToolFailure("A {css} or {web} locator names an element of a web page, which widget_click, widget_set_value, keyboard_press, "
                          "mouse_gesture and webview_run_javascript take; here give a widget's ref or locator");

    UiTarget t;
    t.locator = target;
    if (target.contains("menu")) {
        int         id   = -1;
        const std::string path = target["menu"].get<std::string>();
        if (find_menu_path(path, id) == nullptr)
            throw ToolFailure("No menu item " + path + " (widget_list lists them)");
        t.kind      = UiTarget::Kind::MenuItem;
        t.window    = wxGetApp().mainframe;
        t.menu_id   = id;
        t.menu_path = path;
        return t;
    }
    if (target.contains("plate_icon")) {
        Plater* plater = wxGetApp().plater();
        t.kind         = UiTarget::Kind::PlateIcon;
        t.canvas       = plater != nullptr ? plater->get_view3D_canvas3D() : nullptr;
        if (t.canvas == nullptr)
            throw ToolFailure("No Prepare view");
        t.window       = t.canvas->get_wxglcanvas();
        t.name         = target["plate_icon"].is_string() ? target["plate_icon"].get<std::string>() : std::string();
        t.plate_action = plate_icon_action(t.name);
        if (t.plate_action < 0) {
            json names = json::array();
            for (int a = 0; a < kPlateIconCount; ++a)
                names.push_back(plate_icon_name(a));
            throw ToolFailure("No plate icon \"" + t.name + "\"", {{"plate_icons", names}});
        }
        if (!target.contains("plate") || !target["plate"].is_number_integer())
            throw ToolFailure("A plate_icon locator needs plate, the 0-based plate index");
        t.plate          = target["plate"].get<int>();
        const int plates = plater->get_partplate_list().get_plate_count();
        if (t.plate < 0 || t.plate >= plates)
            throw ToolFailure(no_such_plate(t.plate, plates));
        return t;
    }
    const bool imgui = target.contains("imgui") || target.contains("imgui_name");
    if (target.contains("gltoolbar") || target.contains("gizmo") || imgui) {
        t.canvas = canvas_by_name(target.value("canvas", imgui ? "" : "3d"));
        if (t.canvas == nullptr)
            throw ToolFailure("No such canvas");
        t.window = t.canvas->get_wxglcanvas();
        if (target.contains("gltoolbar")) {
            t.kind = UiTarget::Kind::ToolbarItem;
            t.name = target["gltoolbar"].get<std::string>();
            if (t.canvas->get_main_toolbar().get_item(t.name) == nullptr)
                throw ToolFailure("No toolbar item " + t.name);
            return t;
        }
        if (target.contains("gizmo")) {
            t.kind  = UiTarget::Kind::Gizmo;
            t.name  = target["gizmo"].get<std::string>();
            t.gizmo = int(gizmo_from_name(t.name));
            if (t.gizmo == int(GLGizmosManager::Undefined)) {
                json names = json::array();
                for (int g = 0; g < int(GLGizmosManager::Undefined); ++g)
                    names.push_back(gizmo_name(g));
                throw ToolFailure("No gizmo " + t.name, {{"gizmos", names}});
            }
            t.name = gizmo_name(t.gizmo); // replies name it as app_state does
            return t;
        }
        // ImGui item: search the named canvas, or every canvas when none was named.
        const auto matches = match_imgui(target);
        const int  index   = target.value("index", -1);
        if (matches.empty())
            throw ToolFailure("No ImGui item matches " + target.dump() + " in the last frame; show its panel first (widget_list lists them)");
        if (matches.size() > 1 && index < 0)
            throw ToolFailure(std::to_string(matches.size()) + " ImGui items match " + target.dump() + "; add \"index\" (0-based) or use a ref");
        if (index >= int(matches.size()))
            throw ToolFailure("index " + std::to_string(index) + " is past the " + std::to_string(matches.size()) + " matches");
        const auto& [canvas, item] = matches[index < 0 ? 0 : std::size_t(index)];
        t.kind         = UiTarget::Kind::ImGuiItem;
        t.canvas       = canvas;
        t.window       = canvas->get_wxglcanvas();
        t.imgui_id     = item.id;
        t.imgui_label  = target.contains("imgui") ? target["imgui"].get<std::string>() : target["imgui_name"].get<std::string>();
        t.imgui_name   = imgui_item_name(item);
        t.imgui_window = item.window;
        t.imgui_twins  = imgui_twins(wxGetApp().imgui()->recorded_items(canvas), t.imgui_name, item.window);
        t.x = item.x, t.y = item.y, t.w = item.w, t.h = item.h;
        return t;
    }

    const int index = target.value("index", -1);
    if (target.contains("part")) {
        const std::string name    = target["part"].get<std::string>();
        const auto        matches = match_parts(target);
        if (matches.empty())
            throw ToolFailure("No shown control draws a part \"" + name + "\"; call widget_list");
        if (matches.size() > 1 && index < 0)
            throw ToolFailure(std::to_string(matches.size()) + " controls draw a part \"" + name +
                              "\"; add \"within\" (the window's title) or use a ref");
        if (index >= int(matches.size()))
            throw ToolFailure("index " + std::to_string(index) + " is past the " + std::to_string(matches.size()) + " matches");
        t.kind   = UiTarget::Kind::Window;
        t.window = matches[index < 0 ? 0 : std::size_t(index)];
        t.part   = name;
        return t;
    }
    if (target.contains("row")) {
        const auto matches = match_rows(target);
        if (matches.empty()) {
            // The rows a person would look at instead: those whose label holds the one asked for.
            const std::string wanted = lower(row_segments(target["row"]).back());
            json              similar = json::array(), any = json::array();
            for (const auto& [list, row] : match_rows(json{{"row", json::array()}, {"within", target.value("within", "")}})) {
                const std::string path = joined(row.path, ">");
                if (!row.path.back().empty() && similar.size() < 30 && lower(row.path.back()).find(wanted) != std::string::npos)
                    similar.push_back(path);
                if (any.size() < 30)
                    any.push_back(path);
            }
            // The object list, the list agents look for most, is hidden until the sidebar's
            // Global/Objects switch is on Objects.
            if (any.empty())
                throw ToolFailure("No shown list has any rows; the Prepare sidebar's object list shows when its Global/Objects "
                                  "switch, the SwitchButton widget_list labels \"Process\", is on Objects (click it)");
            throw ToolFailure("No shown list has a row " + target["row"].dump() + "; call widget_list", {{"rows", similar.empty() ? any : similar}});
        }
        if (matches.size() > 1 && index < 0)
            throw ToolFailure(std::to_string(matches.size()) + " rows match " + target.dump() + "; add \"index\" (0-based) or use a ref");
        if (index >= int(matches.size()))
            throw ToolFailure("index " + std::to_string(index) + " is past the " + std::to_string(matches.size()) + " matches");
        const auto& [list, row] = matches[index < 0 ? 0 : std::size_t(index)];
        t.kind     = UiTarget::Kind::Row;
        t.window   = list;
        t.row_path = row.path;
        t.row_twin = row.twin;
        t.column   = target.value("column", "");
        return t;
    }
    if (target.contains("tab")) {
        const auto matches = match_tabs(target);
        if (matches.empty())
            throw ToolFailure("No tab " + target.dump() + "; call widget_list");
        if (matches.size() > 1 && index < 0)
            throw ToolFailure(std::to_string(matches.size()) + " tabs match " + target.dump() + "; add \"index\" (0-based) or use a ref");
        if (index >= int(matches.size()))
            throw ToolFailure("index " + std::to_string(index) + " is past the " + std::to_string(matches.size()) + " matches");
        const auto& [book, page] = matches[index < 0 ? 0 : std::size_t(index)];
        t.kind   = UiTarget::Kind::Window;
        t.window = book;
        t.page   = page;
        t.name   = into_u8(book->GetPageText(size_t(page)));
        return t;
    }

    // A wx window by option key, class, label or name, optionally within a titled top-level window.
    if (!target.contains("option") && !target.contains("class") && !target.contains("label") && !target.contains("name"))
        throw ToolFailure("A locator needs option, label, name or class (or part, menu, tab, row, gltoolbar, gizmo, imgui, "
                          "imgui_name)");
    const std::vector<wxWindow*> matches = match_windows(target);
    if (matches.empty())
        throw ToolFailure("Nothing matches " + target.dump() + "; call widget_list");
    if (matches.size() > 1 && index < 0)
        throw ToolFailure(std::to_string(matches.size()) + " elements match " + target.dump() + "; add \"index\" (0-based) or use a ref");
    if (index >= int(matches.size()))
        throw ToolFailure("index " + std::to_string(index) + " is past the " + std::to_string(matches.size()) + " matches");
    t.kind   = UiTarget::Kind::Window;
    t.window = matches[index < 0 ? 0 : std::size_t(index)];
    return t;
}

std::vector<wxWindow*> UiInspector::match_windows(const json& locator)
{
    const std::string option = locator.value("option", "");
    const std::string cls    = locator.value("class", "");
    const std::string label  = locator.value("label", "");
    const std::string name   = locator.value("name", "");
    const std::string within = locator.value("within", "");
    std::vector<wxWindow*> matches;
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        if (!w->IsShownOnScreen())
            return;
        if ((option.empty() || option_key_of(w) == option) &&
            (cls.empty() || short_class(w) == cls || (cls == "webview" && dynamic_cast<wxWebView*>(w) != nullptr)) &&
            (label.empty() || label_of(w) == label || value_of(w) == label) && (name.empty() || into_u8(w->GetName()) == name)) {
            matches.push_back(w);
            if (!option.empty())
                return; // not the inner text control too
        }
        if (check_part(w) != w)
            return; // a labelled checkbox's check and label are parts of it, matched as it
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
        if (within.empty() || label_of(tlw) == within)
            visit(tlw);
    if (matches.size() > 1 && !locator.contains("class")) {
        // A row's label and the field it names share the text; the field is what an agent acts on.
        std::vector<wxWindow*> controls;
        for (wxWindow* w : matches) {
            const std::string k = kind_of(w);
            if (k != "label" && k != "control" && k != "window" && k != "dialog" && !k.empty())
                controls.push_back(w);
        }
        if (controls.size() == 1)
            return controls;
    }
    return matches;
}

// {imgui: <label>} finds items by the label they are listed by, {imgui_name: <name>} by name, and
// both together by both; text is never matched.
std::vector<std::pair<GLCanvas3D*, ImGuiWrapper::RecordedItem>> UiInspector::match_imgui(const json& locator)
{
    const bool        by_label = locator.contains("imgui"), by_name = locator.contains("imgui_name");
    const std::string label    = locator.value("imgui", ""), name = locator.value("imgui_name", "");
    const std::string window   = locator.value("window", "");
    std::vector<GLCanvas3D*> canvases = ui_canvases();
    if (locator.contains("canvas")) {
        GLCanvas3D* named = canvas_by_name(locator["canvas"].get<std::string>());
        canvases          = named != nullptr ? std::vector<GLCanvas3D*>{named} : std::vector<GLCanvas3D*>{};
    }
    std::vector<std::pair<GLCanvas3D*, ImGuiWrapper::RecordedItem>> out;
    for (GLCanvas3D* c : canvases) {
        // A hidden canvas keeps the items of the last frame it drew.
        if (!c->get_wxglcanvas()->IsShownOnScreen())
            continue;
        const auto items  = wxGetApp().imgui()->recorded_items(c);
        const auto labels = by_label ? imgui_display_labels(items, wxGetApp().imgui()->recorded_texts(c)) : std::vector<std::string>();
        for (std::size_t i = 0; i < items.size(); ++i)
            if ((!by_label || labels[i] == label) && (!by_name || imgui_item_name(items[i]) == name) &&
                (window.empty() || imgui_item_window(items[i]) == window))
                out.emplace_back(c, items[i]);
    }
    return out;
}

// {row: <labels>} finds rows of the shown lists by the last labels of their paths; an empty array finds
// every row.
std::vector<std::pair<wxWindow*, ListRow>> UiInspector::match_rows(const json& locator)
{
    const std::string      within = locator.value("within", "");
    std::vector<wxWindow*> roots;
    for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
        if (within.empty() || label_of(tlw) == within)
            roots.push_back(tlw);
    const json& row = locator["row"];
    return find_rows(roots, row.is_array() && row.empty() ? std::vector<std::string>() : row_segments(row));
}

std::vector<std::pair<wxBookCtrlBase*, int>> UiInspector::match_tabs(const json& locator)
{
    const std::string text   = locator["tab"].get<std::string>();
    const std::string within = locator.value("within", "");
    std::vector<std::pair<wxBookCtrlBase*, int>> out;
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        if (!w->IsShownOnScreen())
            return;
        if (auto* book = dynamic_cast<wxBookCtrlBase*>(w))
            for (size_t i = 0; i < book->GetPageCount(); ++i)
                if (into_u8(book->GetPageText(i)) == text)
                    out.emplace_back(book, int(i));
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
        if (within.empty() || label_of(tlw) == within)
            visit(tlw);
    return out;
}

std::vector<wxWindow*> UiInspector::match_parts(const json& locator)
{
    const std::string name   = locator["part"].get<std::string>();
    const std::string within = locator.value("within", "");
    std::vector<wxWindow*> out;
    std::function<void(wxWindow*)> visit = [&](wxWindow* w) {
        if (!w->IsShownOnScreen())
            return;
        if (auto* targets = dynamic_cast<CustomHitTargets*>(w)) {
            for (const CustomHitTargets::Target& part : targets->hit_targets())
                if (part.name == name) {
                    out.push_back(w);
                    break;
                }
        }
        for (wxWindow* child : w->GetChildren())
            if (dynamic_cast<wxTopLevelWindow*>(child) == nullptr && !skipped_by_walks(child))
                visit(child);
    };
    for (wxTopLevelWindow* tlw : top_level_windows(m_modals))
        if (within.empty() || label_of(tlw) == within)
            visit(tlw);
    return out;
}

json UiInspector::locator_for(const UiTarget& t)
{
    // A page element's locator comes from its page, which the tool asks (see Tools/GuiTools.cpp).
    if (t.kind == UiTarget::Kind::WebElement)
        return t.locator;
    json loc = t.locator;
    if (loc.is_object()) // a row's is built below
        loc.erase("index");
    int position = -1, count = 0;
    if (t.kind == UiTarget::Kind::ImGuiItem && (loc.contains("imgui") || loc.contains("imgui_name"))) {
        auto find = [&] {
            const auto matches = match_imgui(loc);
            count              = int(matches.size());
            for (int i = 0; i < count; ++i)
                if (matches[i].first == t.canvas && matches[i].second.id == t.imgui_id)
                    position = i;
        };
        find();
        // A ref taken while an item showed another label (Text's font button) or had another name
        // ("Layer 3", now "Layer 2") no longer finds it that way; its current name does.
        if (position < 0 && !t.imgui_name.empty()) {
            loc.erase("imgui");
            loc["imgui_name"] = t.imgui_name;
            find();
        }
    } else if (t.kind == UiTarget::Kind::Row) {
        // The row's whole path, which names it after other rows come and go, with its cell and window.
        loc = {{"row", row_locator(t.row_path)}};
        if (!t.column.empty())
            loc["column"] = t.column;
        if (wxWindow* top = owning_window(t.window.get()); top != nullptr && top != wxGetApp().mainframe)
            loc["within"] = label_of(top);
        const auto matches = match_rows(loc);
        count              = int(matches.size());
        for (int i = 0, twin = 0; i < count; ++i)
            if (matches[i].first == t.window.get() && matches[i].second.path == t.row_path && twin++ == t.row_twin)
                position = i;
    } else if (!t.part.empty()) {
        const auto matches = match_parts(json{{"part", t.part}});
        count              = int(matches.size());
        for (int i = 0; i < count; ++i)
            if (matches[i] == t.window.get())
                position = i;
    } else if (t.kind == UiTarget::Kind::Window && t.page >= 0 && loc.contains("tab")) {
        const auto matches = match_tabs(loc);
        count              = int(matches.size());
        for (int i = 0; i < count; ++i)
            if (matches[i].first == t.window.get() && matches[i].second == t.page)
                position = i;
    } else if (t.kind == UiTarget::Kind::Window && t.page < 0 && !loc.contains("menu")) {
        const auto matches = match_windows(loc);
        count              = int(matches.size());
        for (int i = 0; i < count; ++i)
            if (matches[i] == t.window.get())
                position = i;
    }
    if (count > 1 && position >= 0)
        loc["index"] = position;
    return loc;
}

void UiInspector::reveal(UiTarget& target)
{
    if (wxWindow* w = target.kind == UiTarget::Kind::Window ? target.window.get() : nullptr)
        scroll_into_view(w);
    if (target.kind != UiTarget::Kind::ImGuiItem)
        return;
    // The item where a frame drawn now puts it: a panel that just opened can still be settling its
    // size. A clipped item is scrolled to the middle of its window, then of each window it is a child
    // of, until it shows. ImGui applies a scroll at the window's next Begin(), so each step takes a
    // frame to apply and one to draw the item where it now is. A window that just appeared clips all
    // of its items in its first frame, which only sizes it: up to two more frames come first.
    target.canvas->set_as_dirty();
    target.canvas->render();
    ImGuiWrapper::RecordedItem item = imgui_record(target);
    for (int frame = 0; item.clipped && frame < 2; ++frame) {
        target.canvas->set_as_dirty();
        target.canvas->render();
        item = imgui_record(target);
    }
    // A scroll can carry the item past the middle. ImGui truncates line positions toward zero, so a
    // row a fraction of a pixel high takes a pixel more above the screen's top edge than below it,
    // and the item moves a pixel further for each row the scroll takes past that edge: Text's font
    // list puts a font 200 rows down 200 px below where it was aimed. So each window is scrolled
    // again from where the item landed until it shows or moves no more.
    constexpr int max_scroll_steps = 4;
    for (ImGuiWindow* w = ImGui::FindWindowByName(item.window.c_str()); item.clipped && w != nullptr;
         w = (w->Flags & ImGuiWindowFlags_ChildWindow) != 0 ? w->ParentWindow : nullptr) {
        for (int step = 0; item.clipped && w->ScrollMax.y > 0.f && step < max_scroll_steps; ++step) {
            const float landed = item.y;
            ImGui::SetScrollFromPosY(w, item.y + item.h / 2.f - w->Pos.y, 0.5f);
            for (int frame = 0; frame < 2; ++frame) {
                target.canvas->set_as_dirty();
                target.canvas->render();
            }
            item = imgui_record(target);
            if (item.y == landed) // the window scrolls no further that way
                break;
        }
    }
    if (item.clipped)
        throw ToolFailure("\"" + target.imgui_label + "\" is outside the visible part of its panel, which does not scroll to it; "
                          "make the window taller with window_set size");
    target.x = item.x, target.y = item.y, target.w = item.w, target.h = item.h;
}

ImGuiWrapper::RecordedItem UiInspector::imgui_record(const UiTarget& t) const
{
    if (!is_live_canvas(t.canvas) || wxGetApp().imgui() == nullptr)
        throw ToolFailure("The 3D view of the ImGui item is gone");
    const auto items = wxGetApp().imgui()->recorded_items(t.canvas);
    if (const auto at = imgui_find_item(items, t.imgui_id, t.imgui_name, t.imgui_window, t.imgui_twins))
        return items[*at];
    throw ToolFailure("\"" + t.imgui_label + "\" is no longer shown; call widget_list again");
}

GLCanvas3D* UiInspector::canvas_of(const UiTarget* target) const
{
    if (target != nullptr && target->canvas != nullptr && is_live_canvas(target->canvas))
        return target->canvas;
    if (target != nullptr && target->window.get() != nullptr)
        for (GLCanvas3D* c : ui_canvases())
            if (c->get_wxglcanvas() == target->window.get())
                return c;
    return target == nullptr ? shown_canvas() : nullptr;
}

// ---- actions ----------------------------------------------------------------------------------

bool UiInspector::place_row(const UiTarget& t)
{
    auto* ctrl = t.kind == UiTarget::Kind::Row ? dynamic_cast<wxDataViewCtrl*>(t.window.get()) : nullptr;
    const std::optional<ListRow> row = ctrl != nullptr ? find_row(*ctrl, t.row_path, t.row_twin) : std::nullopt;
    if (!row)
        return true; // nothing to place; the click says why
    wxDataViewColumn* col = data_view_column(*ctrl, t.column);
    ctrl->EnsureVisible(row->item, col);
    scroll_into_view(ctrl);
    return !ctrl->GetItemRect(row->item, col).IsEmpty();
}

json UiInspector::click(const UiTarget& t, const ClickOptions& o)
{
    switch (t.kind) {
    case UiTarget::Kind::WebElement:
        throw ToolFailure("A page element is clicked through its page, not as a widget");
    case UiTarget::Kind::MenuItem: {
        wxMenuItem* item = find_menu_item(t.menu_id, nullptr);
        if (item == nullptr || item->GetMenu() == nullptr)
            throw ToolFailure("The menu item is gone; call widget_list again");
        return run_menu_item(*item, *wxGetApp().mainframe, t.menu_path);
    }
    case UiTarget::Kind::ToolbarItem: {
        GLToolbar& tb = t.canvas->get_main_toolbar();
        toolbar_items(tb);
        GLToolbarItem* item = tb.get_item(t.name);
        if (item == nullptr)
            throw ToolFailure("The toolbar item is gone");
        // A hidden item has no icon to click, and pressing a hidden toggable one disables the rest. An item folded into
        // its group's button is not hidden: the group's list shows it.
        if (!tb.is_item_visible(t.name)) {
            if (!t.canvas->is_toolbar_item_available(t.name))
                throw ToolFailure("The toolbar item " + t.name + " is not on the toolbar for the current printer");
            throw ToolFailure("The toolbar item " + t.name + " is hidden; show it in View > Customize Toolbar");
        }
        if (item->is_disabled())
            throw ToolFailure("The toolbar item " + t.name + " is disabled");
        // The toolbar ignores actions while another togglable item is pressed.
        for (GLToolbarItem* other : tb.get_items())
            if (other != nullptr && other != item && other->is_pressed() && (other->is_left_toggable() || other->is_right_toggable()))
                throw ToolFailure("Close " + other->get_name() + " first: the toolbar ignores clicks while it is active");
        const bool was   = item->is_pressed();
        const bool right = o.button == "right";
        if (o.button == "middle")
            throw ToolFailure("Toolbar items take a left or right click");
        if (right)
            tb.force_right_action(tb.get_item_id(t.name), *t.canvas);
        else
            tb.force_left_action(tb.get_item_id(t.name), *t.canvas);
        t.canvas->set_as_dirty();
        t.canvas->render();
        if ((right ? item->is_right_toggable() : item->is_left_toggable()) && item->is_pressed() == was)
            throw ToolFailure("The toolbar did not react to " + t.name);
        return {{"clicked", t.name}, {"pressed", item->is_pressed()}};
    }
    case UiTarget::Kind::Gizmo: {
        if (o.button != "left" || o.double_click)
            throw ToolFailure("A gizmo opens with a single left click");
        GLGizmosManager& gizmos = t.canvas->get_gizmos_manager();
        const auto       type   = GLGizmosManager::EType(t.gizmo);
        GLGizmoBase*     g      = gizmos.get_gizmo(type);
        if (g == nullptr || !gizmos.is_enabled())
            throw ToolFailure("The " + t.name + " gizmo is not available in this view");
        if (!g->is_activable() && gizmos.get_current_type() != type)
            throw ToolFailure("The " + t.name + " gizmo cannot be opened now (select an object first?)");
        // What the gizmo's toolbar icon does, which for Text starts creating a text part when no text
        // is selected; the caller waits for that job.
        const GLGizmosManager::ToolbarClick outcome = gizmos.click_toolbar_icon(type);
        // Two frames: a panel's first one only sizes it, so its items are where they show from the second.
        for (int frame = 0; frame < 2; ++frame) {
            t.canvas->set_as_dirty();
            t.canvas->render();
        }
        switch (outcome) {
        case GLGizmosManager::ToolbarClick::Opened: return {{"gizmo", t.name}, {"active", true}};
        case GLGizmosManager::ToolbarClick::Closed: return {{"gizmo", t.name}, {"active", false}};
        case GLGizmosManager::ToolbarClick::CreationStarted: return {{"gizmo", t.name}, {"creating", true}};
        case GLGizmosManager::ToolbarClick::Nothing: break;
        }
        if (type == GLGizmosManager::Svg)
            throw ToolFailure("The SVG gizmo opens on a selected SVG part: select one, or add one with object_add_svg");
        throw ToolFailure("The " + t.name + " gizmo did not open (select an object first?)");
    }
    case UiTarget::Kind::ImGuiItem: {
        UiTarget shown = t;
        reveal(shown);
        const wxPoint pos = imgui_to_canvas(*shown.canvas, shown.x + shown.w / 2.f, shown.y + shown.h / 2.f);
        if (const std::string cover = covered_by(*shown.canvas, pos, shown.imgui_window); !cover.empty())
            throw ToolFailure("\"" + shown.imgui_label + "\" is under " + cover +
                              ", which would take the click; close it, or enlarge the window with window_set size");
        if (imgui_record(shown).disabled)
            throw ToolFailure("\"" + shown.imgui_label + "\" is disabled");
        canvas_click(*shown.canvas, pos, o);
        return {{"clicked", shown.imgui_label}, {"at", {pos.x, pos.y}}};
    }
    case UiTarget::Kind::Row: {
        wxWindow*                    list = t.window.get();
        const std::optional<ListRow> row  = list != nullptr ? find_row(*list, t.row_path, t.row_twin) : std::nullopt;
        if (!row)
            throw ToolFailure("The row is gone; call widget_list again");
        return click_row(*list, *row, t.column, o);
    }
    case UiTarget::Kind::PlateIcon: {
        // What the canvas does for a click on the icon's picking id, refused where the canvas takes
        // no plate clicks.
        GLCanvas3D& canvas = *t.canvas;
        if (!is_live_canvas(t.canvas) || !canvas.get_wxglcanvas()->IsShownOnScreen())
            throw ToolFailure("Plate icons are on the Prepare view; view_set {\"tab\": \"prepare\"} first");
        if (o.button == "middle" || o.double_click || o.at_point)
            throw ToolFailure("A plate icon takes a single left or right click");
        if (canvas.is_layers_editing_enabled())
            throw ToolFailure("Plate icons take no clicks while variable layer height is being edited; close it with "
                              "widget_click {\"target\": {\"gltoolbar\": \"layersediting\"}} first");
        if (const auto open = canvas.get_gizmos_manager().get_current_type(); open != GLGizmosManager::Undefined)
            throw ToolFailure("Close the " + gizmo_name(open) + " gizmo first: plate icons take no clicks while it is open");
        Plater&        plater = *wxGetApp().plater();
        PartPlateList& plates = plater.get_partplate_list();
        if (t.plate >= plates.get_plate_count())
            throw ToolFailure(no_such_plate(t.plate, plates.get_plate_count()));
        const int id = t.plate * kPlateIconCount + t.plate_action;
        if (plate_picking_ids(canvas).count(id) == 0)
            throw ToolFailure("Plate " + std::to_string(t.plate) + " shows no " + t.name + " icon");
        const bool right   = o.button == "right";
        const bool arrange = t.plate_action == plate_icon_action("arrange");
        const bool job     = arrange || t.plate_action == plate_icon_action("orient");
        Worker&    worker  = plater.get_ui_job_worker();
        const bool idle    = worker.is_idle();
        // The arrange icon does nothing while this flag is set, which an arrange that was cancelled
        // or failed leaves behind.
        const bool arrange_stuck = arrange && plater.m_arrange_running.load();
        // A right click's plate menu is listed or run by the caller; where it would open matters only
        // to a menu that is shown.
        const wxSize size = canvas.get_wxglcanvas()->GetClientSize();
        canvas.click_plate(id, right, Vec2d(size.x / 2., size.y / 2.));
        canvas.set_as_dirty();
        json out{{"clicked", t.name}, {"plate", t.plate}};
        if (right)
            return out;
        if (t.plate_action == 0 || t.plate_action == plate_icon_action("move_to_front") || t.plate_action == plate_icon_action("delete"))
            out["current"] = plates.get_curr_plate_index();
        if (t.plate_action == plate_icon_action("delete"))
            out["plates"] = plates.get_plate_count();
        if (t.plate_action == plate_icon_action("lock"))
            out["locked"] = plates.is_locked(t.plate);
        if (t.plate_action == plate_icon_action("imex_mode"))
            out["imex_mode"] = plates.get_plate(t.plate)->get_imex_mode();
        if (job) {
            out["started"] = idle && !worker.is_idle();
            if (!out["started"].get<bool>() && arrange_stuck)
                out["note"] = "The arrange icon does nothing after an arrange was cancelled or failed, until another arrange "
                              "finishes; arrange with object_arrange";
        }
        return out;
    }
    case UiTarget::Kind::Window: break;
    }

    wxWindow* w = t.window.get();
    if (w == nullptr)
        throw ToolFailure("The element is gone; call widget_list again");
    // A control's update-UI handlers set its state at idle (Compare presets' Transfer), so they run first, as the next
    // idle would: a click right after the change that enables the control finds it enabled, as a person's would.
    w->UpdateWindowUI();
    if (!t.part.empty()) {
        // A drawn part is clicked by its name: the control finds where it is, so a row a rule hides or
        // the filter removes is never clicked at a stale point.
        auto* targets = dynamic_cast<CustomHitTargets*>(w);
        if (targets == nullptr)
            throw ToolFailure("The element is gone; call widget_list again");
        if (o.button != "left" || o.at_point || o.double_click || !o.modifiers.empty())
            throw ToolFailure("A drawn part takes a plain left click, without x/y: widget_click names it, and it has none of "
                              "the modifiers or the double click");
        for (const CustomHitTargets::Target& part : targets->hit_targets())
            if (part.name == t.part) {
                if (!part.enabled)
                    throw ToolFailure("\"" + t.part + "\" is disabled");
                if (!targets->set_hit_target(t.part, !part.checked))
                    throw ToolFailure("\"" + t.part + "\" is gone; call widget_list again");
                return {{ "clicked", t.part }, { "checked", !part.checked }};
            }
        throw ToolFailure("\"" + t.part + "\" is gone; call widget_list again");
    }
    if (!check_part(w)->IsEnabled())
        throw ToolFailure("The element is disabled");
    scroll_into_view(w);
    if (t.page >= 0) {
        auto* book = dynamic_cast<wxBookCtrlBase*>(w);
        if (book == nullptr || t.page >= int(book->GetPageCount()))
            throw ToolFailure("The tab is gone; call widget_list again");
        book->SetSelection(size_t(t.page)); // sends the page-changing and page-changed events
        return {{"clicked", t.name}, {"page", t.page}};
    }
    if (o.at_point && dynamic_cast<wxGLCanvas*>(w) == nullptr && is_native_control(w))
        throw ToolFailure("x/y clicks a point of a custom-drawn widget; this is a native control, so use widget_click without x/y");
    struct KeepPointer
    {
        const UiInspector* ui = nullptr;
        ~KeepPointer()
        {
            if (ui != nullptr)
                ui->keep_click_pointer();
        }
    } keep_pointer;
#ifdef __WXMSW__
    // on_idle(), bound only while menus are captured, releases the pointer; a 3D view's click moves its own.
    if (m_capturing_menus && dynamic_cast<wxGLCanvas*>(w) == nullptr) {
        const wxSize size = w->GetClientSize();
        hold_click_pointer(w->ClientToScreen(o.at_point ? wxPoint(o.x, o.y) : wxPoint(size.x / 2, size.y / 2)));
        keep_pointer.ui = this;
    }
#endif
    // A person's press focuses a text field, and a synthesized one does not.
    if (auto* field = dynamic_cast<wxWindow*>(text_entry(w)))
        field->SetFocus();
    if (o.at_point && dynamic_cast<wxGLCanvas*>(w) == nullptr) {
        click_window(w, o);
        return {{"clicked", label_of(w)}, {"at", {o.x, o.y}}};
    }
    if (dynamic_cast<wxGLCanvas*>(w) != nullptr) {
        GLCanvas3D* canvas = canvas_of(&t);
        if (canvas == nullptr)
            throw ToolFailure("Not a 3D canvas");
        const wxSize  size = w->GetClientSize();
        const wxPoint pos  = o.at_point ? wxPoint(o.x, o.y) : wxPoint(size.x / 2, size.y / 2);
        canvas_click(*canvas, pos, o);
        return {{"clicked", "canvas"}, {"at", {pos.x, pos.y}}};
    }
    const bool plain_left = o.button == "left" && !o.double_click && o.modifiers.empty();
    if (plain_left) {
        // Controls whose owners listen to command events get exactly the event a click produces.
        if (kind_of(w) == "button") {
            command(w, wxEVT_BUTTON);
            return {{"clicked", label_of(w)}};
        }
        if (auto* c = dynamic_cast<wxCheckBox*>(w)) {
            c->SetValue(!c->GetValue());
            command(w, wxEVT_CHECKBOX, c->GetValue() ? 1 : 0);
            return {{"clicked", label_of(w)}, {"checked", c->GetValue()}};
        }
        // A labelled checkbox's check sends the panel's wxEVT_CHECKBOX once it toggles, as a click on it does. Its
        // handler may close the dialog, so the reply is read first.
        if (auto* check = dynamic_cast<wxBitmapToggleButton*>(check_part(w)); check != nullptr && check != w) {
            const bool checked = !check->GetValue();
            json       reply   = {{"clicked", label_of(w)}, {"checked", checked}};
            check->SetValue(checked);
            command(check, wxEVT_TOGGLEBUTTON, checked ? 1 : 0);
            return reply;
        }
        if (auto* tb = dynamic_cast<wxBitmapToggleButton*>(w)) {
            tb->SetValue(!tb->GetValue());
            command(w, wxEVT_TOGGLEBUTTON, tb->GetValue() ? 1 : 0);
            return {{"clicked", label_of(w)}, {"checked", tb->GetValue()}};
        }
        if (auto* tb = dynamic_cast<wxToggleButton*>(w)) {
            tb->SetValue(!tb->GetValue());
            command(w, wxEVT_TOGGLEBUTTON, tb->GetValue() ? 1 : 0);
            return {{"clicked", label_of(w)}, {"checked", tb->GetValue()}};
        }
        if (auto* r = dynamic_cast<wxRadioButton*>(w)) {
            r->SetValue(true);
            command(w, wxEVT_RADIOBUTTON, 1);
            return {{"clicked", label_of(w)}};
        }
    }
    click_window(w, o);
    return {{"clicked", label_of(w)}};
}

json UiInspector::input(const UiTarget& t, const json& value, bool submit)
{
    if (t.kind == UiTarget::Kind::WebElement)
        throw ToolFailure("A page element is set through its page, not as a widget");
    if (t.kind == UiTarget::Kind::ImGuiItem)
        return imgui_input(t, value, submit);
    if (t.kind == UiTarget::Kind::Row) {
        wxWindow*                    list = t.window.get();
        const std::optional<ListRow> row  = list != nullptr ? find_row(*list, t.row_path, t.row_twin) : std::nullopt;
        if (!row)
            throw ToolFailure("The row is gone; call widget_list again");
        return input_row(*list, *row, t.column, value);
    }
    if (t.kind != UiTarget::Kind::Window || t.window.get() == nullptr)
        throw ToolFailure("widget_set_value works on controls, list rows and ImGui fields");
    wxWindow* w = t.window.get();
    w->UpdateWindowUI(); // its state as the next idle sets it, as for a click
    if (!t.part.empty()) {
        auto* targets = dynamic_cast<CustomHitTargets*>(w);
        if (targets == nullptr)
            throw ToolFailure("The element is gone; call widget_list again");
        const std::string shown = value.is_string() ? value.get<std::string>() : value.is_boolean() ? (value.get<bool>() ? "1" : "0") : value.dump();
        const bool        want  = value.is_boolean() ? value.get<bool>() : (shown == "1" || lower(shown) == "true");
        if (!targets->set_hit_target(t.part, want))
            throw ToolFailure("\"" + t.part + "\" is gone or disabled; call widget_list again");
        return {{ "checked", want }};
    }
    if (!check_part(w)->IsEnabled())
        throw ToolFailure("The control is disabled");
    scroll_into_view(w);
    const std::string text = value.is_string() ? value.get<std::string>() : value.is_boolean() ? (value.get<bool>() ? "1" : "0") : value.dump();

    if (checked_of(w) >= 0) {
        const bool want = value.is_boolean() ? value.get<bool>() : (text == "1" || lower(text) == "true");
        // An option, as a radio button, is unselected by selecting another; a click would only select it again.
        if (!want && checked_of(w) == 1 && (selector_option(w).selector != nullptr || dynamic_cast<wxRadioButton*>(w) != nullptr ||
                      dynamic_cast<Slic3r::GUI::RadioBox*>(w) != nullptr))
            throw ToolFailure("An option is unselected by selecting another one; widget_set_value true on that one");
        if ((checked_of(w) == 1) != want)
            click(t, ClickOptions{});
        return {{"checked", checked_of(w) == 1}};
    }
    if (auto* spin = dynamic_cast<::SpinInput*>(w)) {
        spin->SetValue(value.is_number() ? value.get<int>() : std::stoi(text));
        command(w, wxEVT_SPINCTRL, spin->GetValue());
        return {{"value", spin->GetValue()}};
    }
    if (auto* spin = dynamic_cast<wxSpinCtrl*>(w)) {
        spin->SetValue(value.is_number() ? value.get<int>() : std::stoi(text));
        wxSpinEvent evt(wxEVT_SPINCTRL, w->GetId());
        evt.SetPosition(spin->GetValue());
        send(w, evt);
        return {{"value", spin->GetValue()}};
    }
    if (auto* spin = dynamic_cast<wxSpinCtrlDouble*>(w)) {
        spin->SetValue(value.is_number() ? value.get<double>() : std::stod(text));
        wxSpinDoubleEvent evt(wxEVT_SPINCTRLDOUBLE, w->GetId(), spin->GetValue());
        send(w, evt);
        return {{"value", spin->GetValue()}};
    }
    if (auto* slider = dynamic_cast<wxSlider*>(w)) {
        slider->SetValue(value.is_number() ? value.get<int>() : std::stoi(text));
        command(w, wxEVT_SLIDER, slider->GetValue());
        return {{"value", slider->GetValue()}};
    }
    if (auto* items = dynamic_cast<wxItemContainer*>(w); items != nullptr && (dynamic_cast<wxChoice*>(w) != nullptr ||
                                                                             dynamic_cast<wxComboBox*>(w) != nullptr ||
                                                                             dynamic_cast<::ComboBox*>(w) != nullptr ||
                                                                             dynamic_cast<wxListBox*>(w) != nullptr)) {
        int index = value.is_number_integer() ? value.get<int>() : items->FindString(from_u8(text), true);
        if (index == wxNOT_FOUND || index < 0 || index >= int(items->GetCount())) {
            json options = json::array();
            for (unsigned i = 0; i < items->GetCount() && i < 50; ++i)
                options.push_back(into_u8(items->GetString(i)));
            throw ToolFailure("\"" + text + "\" is not one of the options", {{"options", options}});
        }
        items->SetSelection(index);
        const wxEventType type = dynamic_cast<wxChoice*>(w) != nullptr ? wxEVT_CHOICE : dynamic_cast<wxListBox*>(w) != nullptr ? wxEVT_LISTBOX : wxEVT_COMBOBOX;
        command(w, type, index, items->GetString(unsigned(index)));
        return {{"selected", into_u8(items->GetString(unsigned(index)))}, {"index", index}};
    }
    if (wxTextEntry* te = text_entry(w)) {
        wxWindow* field = dynamic_cast<wxWindow*>(te);
        te->SetValue(from_u8(text)); // sends wxEVT_TEXT
        if (submit && field != nullptr) {
            command(field, wxEVT_TEXT_ENTER, 0, from_u8(text));
            // Orca's setting fields commit when they lose the focus.
            wxFocusEvent lost(wxEVT_KILL_FOCUS, field->GetId());
            send(field, lost);
        }
        return {{"value", into_u8(te->GetValue())}};
    }
    throw ToolFailure("This element (" + short_class(w) + ") takes no input; use widget_click");
}

// Sets an ImGui control the way a person does, chosen by its kind, and reads the value back.
json UiInspector::imgui_input(UiTarget t, const json& value, bool submit)
{
    reveal(t);
    const ImGuiWrapper::RecordedItem item = imgui_record(t);
    const std::string kind = imgui_kind(item);
    const std::string text = value.is_string() ? value.get<std::string>() : value.is_boolean() ? (value.get<bool>() ? "true" : "false") : value.dump();
    if ((item.flags & ImGuiItemStatusFlags_Checkable) != 0) {
        const bool want = value.is_boolean() ? value.get<bool>() : (text == "1" || lower(text) == "true");
        if (((item.flags & ImGuiItemStatusFlags_Checked) != 0) != want) {
            click(t, ClickOptions{});
            // A canvas menu item draws its state before it acts on the click, so the new state shows a frame later.
            t.canvas->set_as_dirty();
            t.canvas->render();
        }
        const bool now = (imgui_record(t).flags & ImGuiItemStatusFlags_Checked) != 0;
        if (now != want)
            return {{"checked", now}, {"awaiting", want}};
        return {{"checked", now}};
    }

    if (kind == "combo") {
        // Open it, then click the option, which its popup lists from the next frame on.
        if ((item.flags & ImGuiItemStatusFlags_Opened) == 0) {
            click(t, ClickOptions{});
            // A new popup sizes itself on its first frame; its options are where they show from the next.
            t.canvas->set_as_dirty();
            t.canvas->render();
        }
        // The options: the popup's items that show a label or were named as options (a filtered list's
        // search field and clear button are neither), picked by text or by 0-based index.
        const auto items  = wxGetApp().imgui()->recorded_items(t.canvas);
        const auto labels = imgui_display_labels(items, wxGetApp().imgui()->recorded_texts(t.canvas));
        json       options = json::array();
        UiTarget   option  = t;
        option.imgui_id    = 0;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (!in_popup(items[i]) || imgui_kind(items[i]) == "input" || (labels[i].empty() && items[i].kind != "option"))
                continue;
            const std::string shown = labels[i].empty() ? imgui_item_name(items[i]) : labels[i];
            const bool        wanted = value.is_number_integer() ? value.get<int>() == int(options.size()) :
                                                                   (shown == text || imgui_item_name(items[i]) == text);
            options.push_back(shown);
            if (option.imgui_id == 0 && wanted) {
                option.imgui_id     = items[i].id;
                option.imgui_label  = shown;
                option.imgui_name   = imgui_item_name(items[i]);
                option.imgui_window = items[i].window;
                option.x = items[i].x, option.y = items[i].y, option.w = items[i].w, option.h = items[i].h;
            }
        }
        if (option.imgui_id == 0) {
            key(nullptr, "Escape", "");
            throw ToolFailure("\"" + text + "\" is not one of the options of \"" + t.imgui_label + "\"", {{"options", options}});
        }
        click(option, ClickOptions{});
        // A list that can't use the option (Text's font list on a font it can't load) drops it and
        // stays open.
        bool open = false, listed = false;
        for (const auto& i : wxGetApp().imgui()->recorded_items(t.canvas))
            if (in_popup(i)) {
                open   = true;
                listed = listed || i.id == option.imgui_id;
            }
        if (open) {
            key(nullptr, "Escape", "");
            throw ToolFailure(listed ? "The options of \"" + t.imgui_label + "\" are still open after picking \"" + option.imgui_label + "\"" :
                                       "\"" + t.imgui_label + "\" did not take \"" + option.imgui_label + "\" and dropped it from its options");
        }
        // A list shortens a long option to fit ("Academy Engraved L .."); the combo shows it whole.
        const std::string shown  = imgui_value(imgui_record(t));
        std::string       picked = option.imgui_label;
        if (const auto dots = picked.rfind(" .."); dots != std::string::npos && dots + 3 == picked.size())
            picked.resize(dots);
        if (shown.compare(0, picked.size(), picked) != 0)
            throw ToolFailure("\"" + t.imgui_label + "\" shows \"" + shown + "\" after picking \"" + option.imgui_label + "\"", {{"value", shown}});
        return {{"selected", shown}};
    }

    // A slider is set through the number field beside it when it has one, as Orca pairs them.
    UiTarget field = t;
    std::string field_kind = kind;
    if (kind == "slider") {
        float best = FLT_MAX;
        for (const auto& i : wxGetApp().imgui()->recorded_items(t.canvas)) {
            const std::string k  = imgui_kind(i);
            const float       cy = i.y + i.h / 2.f;
            if (i.window != item.window || (k != "drag" && k != "input") || i.x < item.x + item.w - 1.f || cy < item.y || cy > item.y + item.h)
                continue;
            if (i.x - item.x < best) {
                best               = i.x - item.x;
                field.imgui_id     = i.id;
                field.imgui_name   = imgui_item_name(i);
                field.imgui_window = i.window;
                field.x = i.x, field.y = i.y, field.w = i.w, field.h = i.h;
                field_kind = k;
            }
        }
        if (field_kind == "slider" && (item.flags & ImGuiItemStatusFlags_Inputable) == 0)
            throw ToolFailure("\"" + t.imgui_label + "\" is a slider that takes no typing and has no number field beside it; drag it with mouse_gesture");
    }
    if (field_kind != "input" && field_kind != "multiline" && field_kind != "drag" && field_kind != "slider")
        throw ToolFailure("\"" + t.imgui_label + "\" is a " + field_kind + ", which takes no typed value; use widget_click");

    // A Ctrl+click turns a slider or drag into a text field; an input field takes a plain click.
    ClickOptions focus;
    if (field_kind == "drag" || field_kind == "slider")
        focus.modifiers = {"ctrl"};
    click(field, focus);
    // Select all and delete it, so an empty value empties the field too.
    key(&field, "Ctrl+A", "");
    key(&field, "Delete", "");
    if (field_kind == "multiline") {
        // Return adds a line, so it goes between lines and never after the last; the gizmo applies
        // the text as it changes.
        std::size_t start = 0;
        for (;;) {
            const std::size_t end = text.find('\n', start);
            key(&field, "", text.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos)
                break;
            key(&field, "Return", "");
            start = end + 1;
        }
    } else {
        key(&field, "", text);
        if (!submit)
            return {{"typed", value}, {"note", "Not submitted: the field keeps the text until Return or a click elsewhere"}};
        key(&field, "Return", "");
    }
    const std::string shown = imgui_record(field).value;
    // A field can show the edit it took in its own terms (the Move panel's Object coordinates measure from the place
    // the object moved to, an angle may read as an equal one) or bounded: what it shows is the reply, with the text
    // typed beside it, and no error, which would have a caller make the edit again.
    if (!imgui_value_matches(shown, field_kind == "multiline" ? json(text) : value))
        return {{"value", shown},
                {"typed", text},
                {"note", "The field shows another value than the one typed: it shows the edit in its own terms or bounded it. Read the "
                         "model back to see what changed."}};
    return {{"value", shown}};
}

wxWindow* UiInspector::key_target(const UiTarget* t) const
{
    if (t != nullptr)
        return t->window.get();
    wxWindow* focus = wxWindow::FindFocus();
    // Focus left in a window the tools don't see (the Run Script panel) is no target for keys.
    if (focus != nullptr && hidden_from_automation(focus))
        focus = nullptr;
    if (wxDialog* top = m_modals.top())
        return focus != nullptr && owning_window(focus) == top ? focus : top;
    if (focus != nullptr)
        return focus;
    GLCanvas3D* canvas = canvas_of(nullptr);
    return canvas != nullptr ? canvas->get_wxglcanvas() : nullptr;
}

json UiInspector::key(const UiTarget* t, const std::string& chord_text, const std::string& text)
{
    if (t != nullptr && t->kind == UiTarget::Kind::WebElement)
        throw ToolFailure("Keys reach a page element through its page, not as a widget");
    wxWindow* target = key_target(t);
    if (target == nullptr)
        throw ToolFailure("No window to send keys to");
    if (t != nullptr)
        scroll_into_view(target);
    // A 3D view draws a frame after each key, so ImGui fields take what was typed.
    GLCanvas3D* canvas = nullptr;
    if (dynamic_cast<wxGLCanvas*>(target) != nullptr)
        for (GLCanvas3D* c : ui_canvases())
            if (c->get_wxglcanvas() == target)
                canvas = c;
    // The panels' shortcut handling reads the focus as the place keys are typed (the Design tab leaves
    // them to a focused text field), and a real key comes from there. Without this, a key for the 3D
    // view would be judged by wherever the focus was left, such as the field of a dialog that closed
    // while the app was behind another.
    if (canvas != nullptr)
        focus_for_press(*canvas);

    auto deliver = [&](int key_code, int modifiers, wxChar uni) {
        auto make = [&](wxEventType type) {
            wxKeyEvent evt(type);
            evt.m_keyCode = key_code;
            evt.m_uniChar = uni;
            set_modifiers(evt, modifiers);
            evt.SetEventObject(target);
            return evt;
        };
        std::vector<int> codes = modifier_keys(modifiers);
        codes.push_back(key_code);
        HeldKeys held(codes);
        bool     handled = false;
        if (key_code != 0) {
            // As a real key press: CHAR_HOOK goes to the target first and travels up through its
            // parents (wxKeyEvent propagates it) to the top-level window, or stops at a dialog, so the
            // hooks of the panels holding the target see it. A hook that allows the next event lets
            // KEY_DOWN through, as on every port.
            wxKeyEvent hook = make(wxEVT_CHAR_HOOK);
            handled         = target->GetEventHandler()->ProcessEvent(hook) && !hook.IsNextEventAllowed();
        }
        if (!handled && key_code != 0) {
            wxKeyEvent      down = make(wxEVT_KEY_DOWN);
            const SentEvent sent(down);
            handled = target->GetEventHandler()->ProcessEvent(down);
        }
        if (!handled && uni != WXK_NONE) {
            wxKeyEvent ch = make(wxEVT_CHAR);
            target->GetEventHandler()->ProcessEvent(ch);
        }
        if (canvas != nullptr)
            canvas->render();
        SyntheticInput::release_key(key_code);
        if (key_code != 0) {
            wxKeyEvent      up = make(wxEVT_KEY_UP);
            const SentEvent sent(up);
            target->GetEventHandler()->ProcessEvent(up);
        }
        if (canvas != nullptr)
            canvas->render();
    };

    if (!chord_text.empty()) {
        const auto chord = KeyChord::parse(chord_text);
        if (!chord || !chord->valid())
            throw ToolFailure("Cannot parse key chord \"" + chord_text + "\" (examples: Ctrl+S, Shift+Tab, Escape, Return, Delete, F5, Left)");
        wxChar uni = WXK_NONE;
        if (chord->key == WXK_RETURN || chord->key == WXK_TAB || chord->key == WXK_ESCAPE || chord->key == WXK_BACK)
            uni = wxChar(chord->key);
        else if (chord->key >= 32 && chord->key < 127 && (chord->modifiers & (wxMOD_CONTROL | wxMOD_ALT)) == 0)
            uni = wxChar((chord->modifiers & wxMOD_SHIFT) ? chord->key : std::tolower(chord->key));
        deliver(chord->key, chord->modifiers, uni);
    }
    for (wxChar c : from_u8(text)) {
        const int code = (c >= 'a' && c <= 'z') ? int(c - 'a' + 'A') : (c < 127 ? int(c) : 0);
        deliver(code, 0, c);
    }
    return {{"sent", chord_text.empty() ? json(nullptr) : json(chord_text)}, {"typed", text}, {"to", short_class(target)}};
}

json UiInspector::mouse(GLCanvas3D& canvas, const json& g, const std::string& owner)
{
    const std::string action = g.value("action", "click");
    static const std::set<std::string> actions{"move", "down", "up", "click", "drag", "wheel"};
    if (actions.count(action) == 0)
        throw ToolFailure("Unknown mouse action " + action + " (move, down, up, click, drag, wheel)");
    const std::vector<std::string> mod_names = g.value("modifiers", std::vector<std::string>{});
    const int         mods   = parse_modifiers(mod_names);
    const std::string button = g.value("button", "left");
    const bool        right = button == "right", middle = button == "middle", left = !right && !middle;
    const wxEventType down  = left ? wxEVT_LEFT_DOWN : right ? wxEVT_RIGHT_DOWN : wxEVT_MIDDLE_DOWN;
    const wxEventType up    = left ? wxEVT_LEFT_UP : right ? wxEVT_RIGHT_UP : wxEVT_MIDDLE_UP;

    // Every point is resolved before the first event, so a bad one leaves no button held and no
    // stroke half drawn.
    const bool by_pixel = g.contains("x") || g.contains("y");
    const std::string check     = g.value("check", "surface");
    const double      tolerance = g.value("tolerance", 0.);
    json              pixels    = json::array();
    const bool        design    = canvas_name(&canvas) == std::string("design");
    auto pixel_of = [&](const json& p) {
        if (p.is_array() && p.size() != 2)
            throw ToolFailure("A pixel is [x, y]");
        if (!p.is_array() && design)
            throw ToolFailure("Points of the model name Prepare objects; on the Design view give x/y (body_describe gives faces)");
        const wxPoint px = p.is_array() ? wxPoint(p[0].get<int>(), p[1].get<int>()) : target_pixel(canvas, p, check, tolerance);
        pixels.push_back({px.x, px.y});
        return px;
    };
    if (by_pixel == g.contains("at"))
        throw ToolFailure(by_pixel ? "Give the position as x and y or as at, not both" : "Give the position as x and y, or as at");
    const wxPoint        from = by_pixel ? wxPoint(g.value("x", 0), g.value("y", 0)) : pixel_of(g["at"]);
    std::vector<wxPoint> stops; // where a drag goes after `from`
    if (by_pixel)
        pixels.push_back({from.x, from.y});
    if (action == "drag") {
        for (const json& p : g.value("waypoints", json::array()))
            stops.push_back(pixel_of(p));
        if (g.contains("to"))
            stops.push_back(pixel_of(g["to"]));
        if (stops.empty())
            throw ToolFailure("drag needs to or waypoints");
    }
    // A gesture that starts at a model point under an ImGui window or a notification would go to that
    // instead, so it is refused. A press held from before goes on to the scene wherever it moves, and
    // a pixel given as x and y is the client's to aim, ImGui panels included.
    const bool continues_held = m_held && m_held->canvas == &canvas && (action == "move" || action == "up");
    if (!by_pixel && !continues_held)
        if (const std::string cover = covered_by(canvas, from); !cover.empty())
            throw ToolFailure("The model point at pixel (" + std::to_string(from.x) + ", " + std::to_string(from.y) + ") is under " + cover +
                              ", which would take the " + (action == "move" ? "pointer" : action == "wheel" ? "wheel" : "click") +
                              "; turn or zoom the camera with view_set, or close it");
    // A painting gizmo takes a press only on the object it paints. One that misses falls through to the
    // canvas, which turns or pans the camera as the user's mouse settings say, and the stroke paints nothing.
    if ((action == "down" || action == "drag") && !design && dynamic_cast<GLGizmoPainterBase*>(canvas.get_gizmos_manager().get_current()) != nullptr &&
        !press_hits_selection(canvas, from)) {
        const std::string missed = "The press at pixel (" + std::to_string(from.x) + ", " + std::to_string(from.y) +
                                   ") misses the object being painted, so it would move the camera instead of painting. ";
        if (const auto hit = first_hit_on_stroke(canvas, from, stops))
            throw ToolFailure(missed + "The stroke first reaches the object at pixel (" + std::to_string(hit->x) + ", " +
                              std::to_string(hit->y) + "): start it there");
        throw ToolFailure(missed + "Start the stroke on the object (at a model point, or a pixel inside its object_list {\"screen\": true} "
                                   "box that shows the object), and turn the camera with view_set camera or orbit");
    }
    json out{{"action", action}, {"canvas", canvas_name(&canvas)}, {"pixels", pixels}};

    // A press an earlier `down` left held: a `move` drags with it and an `up` releases it; any other
    // gesture releases it first.
    if (m_held && (m_held->canvas != &canvas || (action != "move" && action != "up")))
        release_held(nullptr);
    if (m_held) {
        const HeldGesture h = *m_held;
        CanvasMouse       m(canvas, h.mods, true);
        if (action == "move") {
            m.keep_held();
            m_held->pos = from;
            m.event(wxEVT_MOTION, from, h.left, h.right, h.middle);
            out["held"] = true;
        } else {
            m_held.reset();
            m.event(h.left ? wxEVT_LEFT_UP : h.right ? wxEVT_RIGHT_UP : wxEVT_MIDDLE_UP, from, false, false, false);
        }
        return out;
    }

    if (action == "click") {
        ClickOptions o;
        o.button       = button;
        o.double_click = g.value("double", false);
        o.modifiers    = mod_names;
        canvas_click(canvas, from, o);
        return out;
    }
    if (action == "down" || action == "drag")
        focus_for_press(canvas);
    if (mods != wxMOD_NONE && (action == "down" || action == "drag"))
        hover(canvas, from);
    CanvasMouse m(canvas, mods);
    if (action == "move") {
        m.event(wxEVT_MOTION, from, false, false, false);
    } else if (action == "down") {
        m.keep_held();
        m_held = HeldGesture{&canvas, from, mods, left, right, middle, owner, s_queued_steps == nullptr};
        m.event(wxEVT_MOTION, from, false, false, false);
        m.event(down, from, left, right, middle);
        out["held"] = true;
    } else if (action == "up") {
        m.event(up, from, false, false, false);
    } else if (action == "drag") {
        const int steps = std::clamp(g.value("steps", 10), 1, 200);
        m.event(wxEVT_MOTION, from, false, false, false);
        m.event(down, from, left, right, middle);
        wxPoint at = from;
        for (const wxPoint& to : stops) {
            for (int i = 1; i <= steps; ++i)
                m.event(wxEVT_MOTION, wxPoint(at.x + (to.x - at.x) * i / steps, at.y + (to.y - at.y) * i / steps), left, right, middle);
            at = to;
        }
        m.event(up, at, false, false, false);
    } else { // wheel
        // A person turns the wheel where the pointer is, without moving it first. ImGui's pointer is shared by the
        // canvases, so it has to be there too.
        const Vec2d  at    = Vec2d(from.x, from.y) * canvas.get_scale();
        const ImVec2 imgui = ImGui::GetCurrentContext() != nullptr ? ImGui::GetIO().MousePos : ImVec2(-FLT_MAX, -FLT_MAX);
        const bool   there = (canvas.get_local_mouse_position() - at).norm() <= 0.5 && (Vec2d(imgui.x, imgui.y) - at).norm() <= 0.5;
        if (s_queued_steps == nullptr || !there)
            m.event(wxEVT_MOTION, from, false, false, false);
        m.event(wxEVT_MOUSEWHEEL, from, false, false, false, g.value("delta", 1) * 120);
    }
    return out;
}

json UiInspector::start_natural(GLCanvas3D& canvas, const json& g, const std::string& owner)
{
    wxGLCanvas&        window = *canvas.get_wxglcanvas();
    const wxMouseState real   = wxGetMouseState();
    if ((!m_held && canvas.has_mouse_capture()) ||
        (real.ButtonIsDown(wxMOUSE_BTN_ANY) && window.GetScreenRect().Contains(real.GetPosition())))
        throw ToolFailure("A person is holding a mouse button in that 3D view; try again once they have let go");
    NaturalGesture gesture;
    gesture.id      = ++m_natural_ids;
    gesture.canvas  = &canvas;
    gesture.pressed = m_held ? 1 : 0;
    json out;
    {
        s_queued_steps = &gesture.steps;
        Slic3r::ScopeGuard restore([] { s_queued_steps = nullptr; });
        out = mouse(canvas, g, owner);
    }
    m_natural = std::move(gesture);
    // The last gesture's filter is still on when it waits for a release.
    filter_real_input(window, false);
    filter_real_input(window, true);
    s_real_input.ignore      = true;
    s_real_input.lost_focus  = false;
    s_real_input.canvas_keys.clear();
    for (const int key : GLCanvas3D::keys_down())
        if (!SyntheticInput::is_key_down(key))
            s_real_input.canvas_keys.insert(key);
    return out;
}

void UiInspector::deliver_next()
{
    if (!m_natural || m_natural->next == m_natural->steps.size())
        return;
    // Counted before it runs, since the view has had the event even when its handler throws.
    const GestureStep step = m_natural->steps[m_natural->next++];
    m_natural->pressed += step.button;
    if (step.button > 0 && m_held)
        m_held->pressed = true;
    SyntheticInput::set_view_only(false);
    Slic3r::ScopeGuard view_only([] { SyntheticInput::set_view_only(true); });
    step.run();
}

void UiInspector::end_natural(uint64_t id, bool completed)
{
    if (!m_natural || m_natural->id != id)
        return;
    NaturalGesture gesture = std::move(*m_natural);
    m_natural.reset();
    s_real_input.ignore = false;
    // macOS sends no key-up for a key let go while Command is held.
    for (auto it = s_real_input.keys.begin(); it != s_real_input.keys.end();)
        it = wxGetKeyState(wxKeyCode(*it)) ? std::next(it) : s_real_input.keys.erase(it);
    if (is_live_canvas(gesture.canvas) && !s_real_input.waits_for_release())
        filter_real_input(*gesture.canvas->get_wxglcanvas(), false);
    SyntheticInput::set_view_only(completed && m_held);
    if (!completed) {
        // A right button let go here can open the view's menu, which no call reads.
        ui_activity("mouse_gesture", true);
        Slic3r::ScopeGuard acted([this] { ui_activity("mouse_gesture", false); });
        for (; gesture.next < gesture.steps.size(); ++gesture.next) {
            const GestureStep& step = gesture.steps[gesture.next];
            if (!step.release || (step.button < 0 && gesture.pressed <= 0))
                continue;
            gesture.pressed += step.button;
            step.run();
        }
        release_held(nullptr);
    }
    // get_key_state() also counts a key a held press has down, which gets its key-up when the press ends.
    for (const int key : std::exchange(s_real_input.canvas_keys, {}))
        if (is_live_canvas(gesture.canvas) && !get_key_state(wxKeyCode(key))) {
            wxKeyEvent up(wxEVT_KEY_UP);
            up.m_keyCode = key;
            const SentEvent sent(up);
            send(gesture.canvas->get_wxglcanvas(), up);
        }
    if (!s_real_input.lost_focus || !is_live_canvas(gesture.canvas))
        return;
    if (wxGLCanvas* window = gesture.canvas->get_wxglcanvas(); !window->HasFocus()) {
        wxFocusEvent lost(wxEVT_KILL_FOCUS, window->GetId());
        send(window, lost);
    }
}

void UiInspector::release_held(const std::string* owner)
{
    if (!m_held || (owner != nullptr && m_held->owner != *owner))
        return;
    const HeldGesture h = *m_held;
    m_held.reset();
    if (!is_live_canvas(h.canvas)) {
        SyntheticInput::clear();
        return;
    }
    // A right button let go can open the view's menu, which would show on the screen when no closure is running or the
    // one running has called leave_menus(). A queued button-up runs in a closure of its own.
    const bool acts = s_queued_steps == nullptr;
    if (acts)
        ui_activity("mouse_gesture", true);
    Slic3r::ScopeGuard acted([this, acts] {
        if (acts)
            ui_activity("mouse_gesture", false);
    });
    CanvasMouse m(*h.canvas, h.mods, true);
    if (h.pressed)
        m.event(h.left ? wxEVT_LEFT_UP : h.right ? wxEVT_RIGHT_UP : wxEVT_MIDDLE_UP, h.pos, false, false, false);
}

void UiInspector::hold_click_pointer(const wxPoint& screen_pos)
{
    // A click while the last one's pointer is still held keeps what was held before that one.
    std::optional<wxMouseState> before = click_pointer_held()              ? m_click_pointer->before :
                                         SyntheticInput::is_mouse_held() ? std::optional<wxMouseState>(get_mouse_state()) :
                                                                           std::nullopt;
    m_click_pointer = ClickPointer{screen_pos, std::move(before), std::chrono::steady_clock::now()};
    keep_click_pointer();
}

bool UiInspector::click_pointer_held() const
{
    if (!m_click_pointer || !SyntheticInput::is_mouse_held())
        return false;
    const wxMouseState held = get_mouse_state();
    return held.GetPosition() == m_click_pointer->pos && !held.ButtonIsDown(wxMOUSE_BTN_ANY);
}

void UiInspector::release_click_pointer()
{
    // A gesture that set the pointer since the click keeps it.
    if (click_pointer_held()) {
        if (m_click_pointer->before)
            SyntheticInput::set_mouse(*m_click_pointer->before);
        else
            SyntheticInput::release_mouse();
    }
    m_click_pointer.reset();
}

void UiInspector::keep_click_pointer() const
{
    if (!m_click_pointer)
        return;
    wxMouseState pointer;
    pointer.SetPosition(m_click_pointer->pos);
    SyntheticInput::set_mouse(pointer);
}

// ---- popup and context menus ------------------------------------------------------------------

void UiInspector::capture_menus(bool on)
{
    if (on == m_capturing_menus)
        return;
    m_capturing_menus = on;
    SyntheticInput::set_menu_capture(on ? std::function<bool(wxMenu&, wxWindow&)>([this](wxMenu& menu, wxWindow& owner) { return on_menu(menu, owner); }) :
                                          nullptr);
    if (wxTheApp == nullptr)
        return;
    if (on) {
        wxTheApp->Bind(wxEVT_IDLE, &UiInspector::on_idle, this);
    } else {
        wxTheApp->Unbind(wxEVT_IDLE, &UiInspector::on_idle, this);
        release_click_pointer();
    }
}

void UiInspector::ui_activity(const std::string& tool, bool running)
{
    if (running) {
        m_menu_windows.push_back({wxEventLoopBase::GetActive(), tool});
        return;
    }
    // Closures end in the reverse order they start, so the newest one running is ending.
    const auto it = std::find_if(m_menu_windows.rbegin(), m_menu_windows.rend(), [](const MenuWindow& w) { return w.running; });
    if (it == m_menu_windows.rend())
        return;
    MenuWindow ended = std::move(*it);
    m_menu_windows.erase(std::next(it).base());
    if (!ended.acts)
        return;
    ended.running    = false;
    ended.ended      = std::chrono::steady_clock::now();
    ended.menus_open = shown_menus().size();
    // It covers what an earlier one in its loop still waited for.
    m_menu_windows.erase(std::remove_if(m_menu_windows.begin(), m_menu_windows.end(),
                                        [&ended](const MenuWindow& w) { return !w.running && w.loop == ended.loop; }),
                         m_menu_windows.end());
    m_menu_windows.push_back(std::move(ended));
}

void UiInspector::leave_menus()
{
    const auto it = std::find_if(m_menu_windows.rbegin(), m_menu_windows.rend(), [](const MenuWindow& w) { return w.running; });
    if (it != m_menu_windows.rend())
        it->acts = false;
    if (wxTheApp != nullptr && wxTheApp->HasPendingEvents())
        return;
    m_menu_windows.erase(std::remove_if(m_menu_windows.begin(), m_menu_windows.end(),
                                        [loop = wxEventLoopBase::GetActive()](const MenuWindow& w) { return !w.running && w.loop == loop; }),
                         m_menu_windows.end());
}

void UiInspector::on_idle(wxIdleEvent& event)
{
    event.Skip();
    // Idle comes once the queue is drained, so the events and CallAfter()s a call queued, and those
    // they queued, have run. Past kMenuWindowGrace the window is closed anyway (on_menu() ignores it
    // even before an idle comes), so that a person's menus show again while something keeps queuing
    // events.
    const bool queued = wxTheApp != nullptr && wxTheApp->HasPendingEvents();
    const auto now    = std::chrono::steady_clock::now();
    m_menu_windows.erase(std::remove_if(m_menu_windows.begin(), m_menu_windows.end(),
                                        [&](const MenuWindow& w) { return !w.running && (!queued || now - w.ended > kMenuWindowGrace); }),
                         m_menu_windows.end());
    if (m_click_pointer && (!queued || now - m_click_pointer->at > kMenuWindowGrace))
        release_click_pointer();
    // Without more idle, a held pointer would wait for the next event, which may be a person's.
    if (m_click_pointer)
        event.RequestMore();
}

int UiInspector::arm_menu(const std::string& path)
{
    MenuCapture c;
    c.token = ++m_menu_tokens;
    c.path  = path;
    c.loop  = wxEventLoopBase::GetActive();
    const auto window = std::find_if(m_menu_windows.rbegin(), m_menu_windows.rend(),
                                     [&c](const MenuWindow& w) { return w.loop == c.loop && w.running; });
    if (window != m_menu_windows.rend())
        c.tool = window->tool;
    m_menu_captures.push_back(std::move(c));
    return m_menu_tokens;
}

UiInspector::MenuCapture* UiInspector::menu_capture(int token)
{
    const auto it = std::find_if(m_menu_captures.begin(), m_menu_captures.end(), [token](const MenuCapture& c) { return c.token == token; });
    return it == m_menu_captures.end() ? nullptr : &*it;
}

json UiInspector::disarm_menu(int token)
{
    MenuCapture* found = menu_capture(token);
    if (found == nullptr)
        return json::object();
    const MenuCapture c = std::move(*found);
    drop_menu(token);
    if (!c.error.empty())
        throw ToolFailure(c.error, c.details);
    if (!c.fired) {
        if (!c.path.empty())
            throw ToolFailure("The input opened no menu, so \"" + c.path +
                              "\" was not run. A right click shows none on empty space while objects are selected, in the "
                              "Preview, or while a gizmo is open.");
        return json::object();
    }
    json out = c.result;
    if (c.closed > 0)
        out["menus_closed"] = c.closed;
    return out;
}

void UiInspector::drop_menu(int token)
{
    m_menu_captures.erase(std::remove_if(m_menu_captures.begin(), m_menu_captures.end(), [token](const MenuCapture& c) { return c.token == token; }),
                          m_menu_captures.end());
}

json UiInspector::closed_menus() const
{
    json       out = json::array();
    const auto now = std::chrono::steady_clock::now();
    for (const ClosedMenu& m : m_closed_menus) {
        json entry{{"tool", m.tool}, {"ago_s", std::chrono::duration_cast<std::chrono::seconds>(now - m.at).count()}};
        entry.update(m.listing);
        out.push_back(std::move(entry));
    }
    return out;
}

bool UiInspector::on_menu(wxMenu& menu, wxWindow& owner)
{
    wxEventLoopBase* const loop   = wxEventLoopBase::GetActive();
    const auto             now    = std::chrono::steady_clock::now();
    const auto             window = std::find_if(m_menu_windows.rbegin(), m_menu_windows.rend(), [&](const MenuWindow& w) {
        return w.acts && w.loop == loop &&
               (w.running || (now - w.ended <= kMenuWindowGrace && shown_menus().size() >= w.menus_open));
    });
    const auto capture = std::find_if(m_menu_captures.rbegin(), m_menu_captures.rend(), [loop](const MenuCapture& c) { return c.loop == loop; });
    // A capture still waiting for its input's menu takes it however late the input's events run: on a
    // busy machine a click's handler can run well after the window closed.
    const bool waiting = capture != m_menu_captures.rend() && !capture->fired;
    if (window == m_menu_windows.rend() && !waiting)
        return false; // no call is acting in this loop: a person's menu
    const std::string tool = window != m_menu_windows.rend() ? window->tool : capture->tool;

    // What wxWindowBase::PopupMenu() does before it shows a menu: the menu's wxEVT_UPDATE_UI handlers,
    // which find them through the invoking window, set each item's state as a person would see it.
    wxMenuInvokingWindowSetter invoker(menu, &owner);
    menu.UpdateUI();
    const std::vector<MenuEntry> entries = menu_entries(menu);
    if (capture == m_menu_captures.rend() || capture->fired) {
        if (capture != m_menu_captures.rend())
            ++capture->closed;
        m_closed_menus.push_back({tool, std::chrono::steady_clock::now(), menu_listing(entries)});
        if (m_closed_menus.size() > 3)
            m_closed_menus.pop_front();
        return true;
    }
    capture->fired  = true;
    capture->result = {{"popup_menu", menu_listing(entries)}};
    if (capture->path.empty())
        return true;
    const MenuEntry* entry = find_menu_entry(entries, capture->path, current_marker(), capture->error, capture->details);
    if (entry == nullptr)
        return true;
    capture->result = {{"ran", entry->path}};
    const int         token = capture->token, id = entry->id;
    const std::string ran   = entry->path;
    // As a pick from a shown menu: a check item toggles and a radio item is checked before the event.
    wxMenu*     holder = nullptr;
    wxMenuItem* item   = menu.FindItem(id, &holder);
    int         checked = -1;
    if (item->IsCheckable()) {
        item->Check(item->GetKind() == wxITEM_RADIO || !item->IsChecked());
        checked = item->IsChecked() ? 1 : 0;
    }
    // The command may open a dialog whose loop runs this call's later closures, which end the
    // capture, so it is looked up again afterwards instead of being held.
    if (!holder->SendEvent(id, checked))
        if (MenuCapture* c = menu_capture(token)) {
            c->result = json();
            c->error  = "Nothing handled \"" + ran + "\"";
        }
    return true;
}

std::vector<std::string> imgui_display_labels(const std::vector<ImGuiWrapper::RecordedItem>& items,
                                              const std::vector<ImGuiWrapper::RecordedText>& texts)
{
    std::vector<std::string> out(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        out[i] = clean_imgui_label(items[i].label);
        if (!out[i].empty() || !is_imgui_field(items[i].kind))
            continue;
        // The nearest text left of the field whose middle is on the field's row...
        const ImGuiWrapper::RecordedItem& field = items[i];
        const ImGuiWrapper::RecordedText* best  = nullptr;
        for (const ImGuiWrapper::RecordedText& text : texts) {
            const float cy = text.y + text.h / 2.f;
            if (text.window != field.window || text.x + text.w > field.x + 1.f || cy < field.y || cy > field.y + field.h)
                continue;
            if (best == nullptr || text.x + text.w > best->x + best->w)
                best = &text;
        }
        if (best == nullptr)
            continue;
        // ...unless another field sits between them: the text labels the first field after it.
        const bool first = std::none_of(items.begin(), items.end(), [&](const ImGuiWrapper::RecordedItem& other) {
            const float cy = other.y + other.h / 2.f;
            return &other != &field && other.window == field.window && is_imgui_field(other.kind) && other.x >= best->x + best->w - 1.f &&
                   other.x < field.x && cy >= field.y && cy <= field.y + field.h;
        });
        if (first)
            out[i] = clean_imgui_label(best->text);
    }
    return out;
}

bool UiInspector::imgui_checked(const UiTarget& t)
{
    if (is_live_canvas(t.canvas)) {
        t.canvas->set_as_dirty();
        t.canvas->render();
    }
    return (imgui_record(t).flags & ImGuiItemStatusFlags_Checked) != 0;
}

std::string imgui_item_name(const ImGuiWrapper::RecordedItem& item)
{
    return item.name.empty() ? imgui_label_name(item.label) : item.name;
}

std::string imgui_item_window(const ImGuiWrapper::RecordedItem& item)
{
    return item.window_name.empty() ? imgui_window_label(item.window) : item.window_name;
}

int imgui_twins(const std::vector<ImGuiWrapper::RecordedItem>& items, const std::string& name, const std::string& window)
{
    if (name.empty())
        return 0;
    return int(std::count_if(items.begin(), items.end(),
                             [&](const ImGuiWrapper::RecordedItem& i) { return i.window == window && imgui_item_name(i) == name; }));
}

std::optional<std::size_t> imgui_find_item(const std::vector<ImGuiWrapper::RecordedItem>& items,
                                           unsigned                                        id,
                                           const std::string&                              name,
                                           const std::string&                              window,
                                           int                                             twins)
{
    const int same_name = imgui_twins(items, name, window);
    if (twins > 0 && same_name != twins && std::max(twins, same_name) > 1)
        return std::nullopt;
    std::optional<std::size_t> named;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (items[i].id == id)
            return i;
        if (!name.empty() && items[i].window == window && imgui_item_name(items[i]) == name)
            named = i;
    }
    return same_name == 1 ? named : std::nullopt;
}

bool imgui_value_matches(const std::string& shown, const json& wanted)
{
    const std::string text = wanted.is_string() ? wanted.get<std::string>() : wanted.dump();
    if (shown == text)
        return true;
    // Numbers: the shown one printed with some decimals, and maybe a unit after it.
    char*        end   = nullptr;
    const double want  = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0')
        return false;
    const char*  begin = shown.c_str();
    const double got   = std::strtod(begin, &end);
    if (end == begin)
        return false;
    const char* dot      = std::find(begin, static_cast<const char*>(end), '.');
    const int   decimals = dot == end ? 0 : int(end - dot - 1);
    return std::abs(got - want) <= 0.5 * std::pow(10., -decimals) + 1e-9;
}

ImGuiWindow* imgui_window_at(const ImVec2& pos)
{
    // ImGui's own search (FindHoveredWindow()), run for a position the mouse is not at yet.
    ImGuiContext* g = ImGui::GetCurrentContext();
    if (g == nullptr)
        return nullptr;
    const ImVec2 padding        = g->Style.TouchExtraPadding;
    const ImVec2 resize_padding = g->IO.ConfigWindowsResizeFromEdges ? g->WindowsHoverPadding : padding;
    for (int i = g->Windows.Size - 1; i >= 0; --i) {
        ImGuiWindow* w = g->Windows[i];
        if (!w->Active || w->Hidden || (w->Flags & ImGuiWindowFlags_NoMouseInputs) != 0)
            continue;
        const bool fixed = (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) != 0;
        ImRect     bb(w->OuterRectClipped);
        bb.Expand(fixed ? padding : resize_padding);
        if (!bb.Contains(pos))
            continue;
        if (w->HitTestHoleSize.x != 0) {
            const ImVec2 hole(w->Pos.x + float(w->HitTestHoleOffset.x), w->Pos.y + float(w->HitTestHoleOffset.y));
            if (ImRect(hole, ImVec2(hole.x + float(w->HitTestHoleSize.x), hole.y + float(w->HitTestHoleSize.y))).Contains(pos))
                continue;
        }
        return w;
    }
    return nullptr;
}

std::string imgui_window_description(const std::string&                             window,
                                     const std::vector<ImGuiWrapper::RecordedText>& texts,
                                     const std::vector<ImGuiWrapper::RecordedItem>& items)
{
    // NotificationManager names its windows "!!Ntfctn<id>"; their text tells which one it is.
    if (window.rfind("!!Ntfctn", 0) == 0) {
        for (const ImGuiWrapper::RecordedText& t : texts) {
            if (t.text.empty() || (t.window != window && t.window.rfind(window + "/", 0) != 0))
                continue;
            std::string text = t.text.substr(0, t.text.find('\n'));
            if (text.size() > 60) {
                std::size_t cut = 57; // not inside a UTF-8 sequence
                while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
                    --cut;
                text = text.substr(0, cut) + "...";
            }
            return "the notification \"" + text + "\"";
        }
        return "a notification";
    }
    const auto in_window = [&](const std::string& w) { return w == window || w.rfind(window + "/", 0) == 0; };
    std::string label     = imgui_window_label(window);
    for (const ImGuiWrapper::RecordedText& t : texts)
        if (!t.window_name.empty() && in_window(t.window)) {
            label = t.window_name;
            break;
        }
    for (const ImGuiWrapper::RecordedItem& i : items)
        if (!i.window_name.empty() && in_window(i.window)) {
            label = i.window_name;
            break;
        }
    return label.empty() ? std::string("an ImGui window") : "the \"" + label + "\" window";
}

std::vector<SurfaceMesh> surface_meshes(const std::vector<GLVolume*>&             volumes,
                                        const GLVolume*                           target,
                                        const std::function<bool(const GLVolume*)>& own)
{
    std::vector<SurfaceMesh> meshes;
    for (const GLVolume* v : volumes) {
        if (v->mesh_raycaster == nullptr || !v->visible || (v->is_modifier && v != target) || (!v->is_active && !own(v)))
            continue;
        meshes.push_back({&v->mesh_raycaster->get_aabb_mesh(), v->world_matrix(), v == target, own(v),
                          "object " + std::to_string(v->object_idx()) + " instance " + std::to_string(v->instance_idx()) + " part " +
                              std::to_string(v->volume_idx())});
    }
    return meshes;
}

const std::vector<GLToolbarItem*>& toolbar_items(GLToolbar& toolbar, bool* changed)
{
    const bool any = toolbar.update_items_state();
    if (changed != nullptr)
        *changed = any;
    return toolbar.get_items();
}

void update_menu_ui(wxMenu& menu, wxWindow& frame)
{
    // A submenu opens from its parent, whose opening already ran the handlers of the whole tree.
    menu_root(menu).UpdateUI(frame.GetEventHandler());
}

bool menu_item_reachable(const wxMenuItem& item)
{
    if (!item.IsEnabled())
        return false;
    const wxMenu* menu = item.GetMenu();
    for (const wxMenu* parent = menu->GetParent(); parent != nullptr; menu = parent, parent = parent->GetParent())
        for (const wxMenuItem* entry : parent->GetMenuItems())
            if (entry->GetSubMenu() == menu && !entry->IsEnabled())
                return false;
    if (const wxMenuBar* bar = menu->GetMenuBar())
        for (size_t i = 0; i < bar->GetMenuCount(); ++i)
            if (bar->GetMenu(i) == menu)
                return bar->IsEnabledTop(i);
    return true;
}

json run_menu_item(wxMenuItem& item, wxWindow& frame, const std::string& path)
{
    wxMenu* const owner = item.GetMenu();
    update_menu_ui(*owner, frame);
    if (!menu_item_reachable(item))
        throw ToolFailure("The menu item " + path + " is disabled");
    int checked = -1;
    if (item.IsCheckable()) {
        item.Check(!item.IsChecked());
        checked = item.IsChecked() ? 1 : 0;
    }
    if (!owner->SendEvent(item.GetId(), checked)) {
        wxCommandEvent evt(wxEVT_MENU, item.GetId());
        evt.SetInt(checked);
        send(&frame, evt);
    }
    return {{"clicked", path}};
}

}}} // namespace Slic3r::GUI::Mcp
