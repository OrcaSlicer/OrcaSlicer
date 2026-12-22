#include "DropDown.hpp"
#include "Label.hpp"
#include "Button.hpp"
#include "TextInput.hpp"
#include "slic3r/GUI/DesignTokens.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "slic3r/GUI/Typography.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/GUI_Utils.hpp"
#include "slic3r/GUI/I18N.hpp"
#include "slic3r/GUI/ProductionFleet.hpp"
#include "slic3r/GUI/format.hpp"
#include "libslic3r/ProductionPlanning.hpp"
#include "libslic3r/Utils.hpp"
#include <wx/bitmap.h>
#include <wx/colour.h>
#include <wx/image.h>
#include <wx/brush.h>
#include <wx/control.h>
#include <wx/dialog.h>
#include <wx/frame.h>
#include <wx/graphics.h>
#include <wx/pen.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/textctrl.h>
#include <wx/tokenzr.h>
#include <wx/tooltip.h>
#include <wx/timer.h>
#include <wx/weakref.h>


#include <cassert>
#include <algorithm>
#include <charconv>
#include <map>
#include <string>
#include <system_error>
#include <boost/date_time/posix_time/posix_time_types.hpp>
#include <cstdio>
#include "slic3r/GUI/Widgets/PopupWindow.hpp"
#include <vector>
#include <utility>
#include <iterator>
#include <wx/dc.h>
#include <wx/dcclient.h>
#include <wx/display.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/event.h>
#include <wx/popupwin.h>
#include <wx/stattext.h>
#include <wx/gdicmn.h>
#include <wx/localedefs.h>
#include <wx/window.h>
#include <wx/utils.h>

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

#include <set>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/StateHandler.hpp"
#include "slic3r/GUI/PrinterScanDialog.hpp"
#include "slic3r/GUI/wxExtensions.hpp"

namespace {
// Approximate names are for searching and tooltips. The swatch uses the reported RGB.
wxString filament_color_name(const wxColour& color)
{
    const auto hsv = wxImage::RGBtoHSV(wxImage::RGBValue(color.Red(), color.Green(), color.Blue()));
    if (hsv.value < 0.19) return _L("Black");
    if (hsv.saturation < 0.16) return hsv.value > 0.87 ? _L("White") : _L("Gray");
    const double hue = hsv.hue * 360;
    if ((hue >= 330 || hue < 20) && hsv.value > 0.72 && hsv.saturation < 0.65) return _L("Pink");
    if (hue < 14 || hue >= 345) return _L("Red");
    if (hue < 52 && hsv.value < 0.66) return _L("Brown");
    if (hue < 44) return _L("Orange");
    if (hue < 68) return _L("Yellow");
    if (hue < 160) return _L("Green");
    if (hue < 195) return _L("Cyan");
    if (hue < 255) return _L("Blue");
    if (hue < 315) return _L("Purple");
    return _L("Pink");
}

std::pair<wxString, wxString> filament_location(const std::string& slot)
{
    const auto colon = slot.find(':');
    if (colon == std::string::npos) return {};
    const auto* end = slot.data() + slot.size();
    unsigned position = 0;
    const auto parsed = std::from_chars(slot.data() + colon + 1, end, position);
    if (parsed.ec != std::errc() || parsed.ptr != end) return {};
    const auto source = slot.substr(0, colon);
    using Slic3r::GUI::format_wxstr;
    if (source == "external") return {_L("External spool"), position == 254 ? "2" : "1"};
    if (source == "tool") return {{}, format_wxstr(_L("Tool %1%"), position + 1)};
    if (source == "gate") return {_L("MMU"), format_wxstr(_L("Slot %1%"), position + 1)};
    if (source == "slot") return {format_wxstr(_L("Box %1%"), position / 4 + 1), format_wxstr(_L("Slot %1%"), position % 4 + 1)};
    if (source == "cfs") return {format_wxstr(_L("CFS %1%"), position / 4 + 1), format_wxstr(_L("Slot %1%"), position % 4 + 1)};
    unsigned feeder = 0;
    const auto id = std::from_chars(slot.data(), slot.data() + colon, feeder);
    if (id.ec != std::errc() || id.ptr != slot.data() + colon) return {};
    const wxString group = feeder >= 128 ? format_wxstr(_L("AMS HT %1%"), feeder - 127) : format_wxstr(_L("AMS %1%"), feeder + 1);
    return {group, format_wxstr(_L("Slot %1%"), position + 1)};
}
} // namespace

// A transient popup cannot reliably take typing focus: macOS shows a non-activating
// panel and GTK maps an unmanaged window under pointer grabs. A frameless modeless
// dialog activates normally on every port, so the search field gets keyboard focus,
// and it closes like a popup by hiding on deactivation. The item container and
// event relay stay in DropDown. Wayland places top-level windows itself, so there
// the dialog may not sit directly beside its anchor.
class PrinterDropDownDialog final : public Slic3r::GUI::DPIDialog
{
    struct Filament {
        wxColour color;
        wxString material;
        wxString color_name;
        wxString search;
        wxString group;
        wxString location;
        bool operator==(const Filament& other) const
        {
            return color == other.color && material == other.material && group == other.group && location == other.location;
        }
    };
    struct Row {
        int index;
        wxString heading;
        bool disclosure = false;
        int filament = -1;
        std::vector<int> preview;
    };
    struct PreviewLayout {
        std::vector<wxRect> swatches;
        wxRect more;
        wxString more_label;
    };
    DropDown* m_owner;
    wxWeakRef<wxWindow> m_frame;
    TextInput* m_search;
    wxScrolledWindow* m_list;
    Button* m_clear;
    Button* m_back;
    Button* m_edit;
    Button* m_manage;
    Button* m_fleet;
    std::vector<Row> m_rows;
    std::map<std::string, std::vector<Filament>> m_filaments;
    std::string m_detail_destination;
    wxString m_detail_title;
    wxString m_printer_query;
    int m_printer_scroll = 0;
    int m_printer_active = -1;
    int m_active = -1;
    int m_hover = -1;
    bool m_opening = false;
    bool m_dismissing = false;
    bool m_profiles_expanded = false;
    // Cached status and filament reports can change while the picker is open.
    wxTimer m_status_timer;
    // Resolved once per theme or DPI change instead of for every painted row.
    wxFont m_body_font;
    wxFont m_caption_font;
    wxFont m_strong_font;

    static wxColour color(Slic3r::GUI::DesignSystem::ColorRole role)
    {
        return wxColour(Slic3r::GUI::DesignSystem::color_hex(role, Slic3r::GUI::wxGetApp().dark_mode()));
    }
    int height(const Row& row) const
    {
        if (row.filament >= 0) return FromDIP(30);
        if (row.disclosure) return FromDIP(38);
        if (row.index < 0) return FromDIP(28);
        return FromDIP(row.preview.empty() ? 54 : 72);
    }
    const std::vector<Filament>& filaments(const std::string& destination) const
    {
        static const std::vector<Filament> empty;
        const auto found = m_filaments.find(destination);
        return found == m_filaments.end() ? empty : found->second;
    }
    bool read_filaments()
    {
        std::map<std::string, std::vector<Filament>> reports;
        for (const auto& printer : Slic3r::GUI::production_printers()) {
            if (!printer.connected || printer.destination.empty() || printer.filaments.empty()) continue;
            auto& slots = reports[printer.destination];
            for (const auto& slot : printer.filaments) {
                const wxColour swatch(Slic3r::GUI::from_u8(slot.color));
                const wxString material = Slic3r::GUI::from_u8(slot.material);
                const wxString name = filament_color_name(swatch);
                const auto [group, location] = filament_location(slot.slot);
                wxString search = swatch.GetAsString(wxC2S_HTML_SYNTAX) + " " + name + " " + material;
                if (name == _L("Gray")) search += " " + _L("Grey");
                slots.push_back({swatch, material, name, search.Lower(), group, location});
            }
        }
        if (reports == m_filaments) return false;
        m_filaments = std::move(reports);
        return true;
    }
    PreviewLayout preview_layout(const Row& row, int y, int width) const
    {
        const auto& item = m_owner->items[row.index];
        const auto& slots = filaments(item.printer_destination);
        const int left = FromDIP(item.icon.IsOk() ? 60 : 10);
        const int right = width - FromDIP(item.action_icon.IsOk() ? 60 : 30);
        const int gap = FromDIP(8);
        constexpr int max_visible = 2;
        const int wanted = std::min(max_visible, int(row.preview.size()));
        const auto more_label = [&](int count) { return Slic3r::GUI::format_wxstr(_L("+%1% more"), slots.size() - count); };
        PreviewLayout layout;
        const auto measure = [&](const wxString& text) {
            int width = 0;
            m_list->GetTextExtent(text, &width, nullptr, nullptr, nullptr, &m_caption_font);
            return width;
        };
        int more_width = wanted < int(slots.size()) ? measure(more_label(wanted)) + gap : 0;
        int count = wanted;
        if (count == 2 && right - left - more_width < FromDIP(106)) {
            count = 1;
            more_width = measure(more_label(count)) + gap;
        }
        const int cell = std::max(FromDIP(24), (right - left - more_width) / std::max(1, count));
        int x = left;
        for (int i = 0; i < count; ++i) {
            const int desired = FromDIP(16) + measure(slots[row.preview[i]].material) + gap;
            const int room = right - more_width - x - (count - i - 1) * cell;
            const int swatch_width = std::min(desired, std::max(FromDIP(16), room));
            layout.swatches.emplace_back(x, y + FromDIP(47), swatch_width, FromDIP(22));
            x += swatch_width;
        }
        if (count < int(slots.size())) {
            layout.more_label = more_label(count);
            layout.more = {x, y + FromDIP(47), std::max(0, std::min(more_width, right - x)), FromDIP(22)};
        }
        return layout;
    }
    void paint_filament(wxDC& dc, const Filament& filament, const wxRect& bounds)
    {
        using namespace Slic3r::GUI::DesignSystem;
        dc.SetBrush(wxBrush(filament.color));
        dc.SetPen(wxPen(color(ColorRole::InkMuted), FromDIP(1)));
        dc.DrawCircle(bounds.x + FromDIP(5), bounds.y + bounds.height / 2, FromDIP(5));
        const int inset = FromDIP(15);
        const wxString label = wxControl::Ellipsize(filament.material, dc, wxELLIPSIZE_END, std::max(1, bounds.width - inset));
        dc.DrawText(label, bounds.x + inset, bounds.y + (bounds.height - dc.GetCharHeight()) / 2);
    }
    wxString filament_tip(const Filament& filament) const
    {
        return Slic3r::GUI::format_wxstr(_L_CONTEXT("%1% %2%", "Color and filament type"), filament.color_name, filament.material)
            + " · " + filament.color.GetAsString(wxC2S_HTML_SYNTAX);
    }
    wxString tip_at(int row, const wxPoint& point)
    {
        if (row < 0) return {};
        const auto& entry = m_rows[row];
        if (entry.filament >= 0) return filament_tip(filaments(m_detail_destination)[entry.filament]);
        if (entry.index < 0) return {};
        const auto& item = m_owner->items[entry.index];
        if (!entry.preview.empty()) {
            const auto pos = m_list->CalcUnscrolledPosition(point);
            const int top = row_y(row);
            if (pos.y >= top + FromDIP(47) && pos.y < top + height(entry)) {
                const auto layout = preview_layout(entry, top, m_list->GetClientSize().x);
                if (layout.more.Contains(pos)) return _L("View loaded filament");
                const auto& slots = filaments(item.printer_destination);
                for (size_t i = 0; i < layout.swatches.size(); ++i)
                    if (layout.swatches[i].Contains(pos)) return filament_tip(slots[entry.preview[i]]);
            }
        }
        return item.status_provider ? item.text + "\n" + item.status_provider().subtitle : item.tip;
    }
    int row_y(int row) const
    {
        int y = 0;
        for (int i = 0; i < row; ++i) y += height(m_rows[i]);
        return y;
    }
    bool selectable(int row) const
    {
        return m_owner && row >= 0 && row < int(m_rows.size()) &&
               (m_rows[row].filament >= 0 || m_rows[row].disclosure || (m_rows[row].index >= 0 &&
                !(m_owner->items[m_rows[row].index].style & (DD_ITEM_STYLE_DISABLED | DD_ITEM_STYLE_SPLIT_ITEM))));
    }
    int hit(const wxPoint& point) const
    {
        const auto pt = m_list->CalcUnscrolledPosition(point);
        if (point.x < 0 || point.x >= m_list->GetClientSize().x || point.y < 0 || point.y >= m_list->GetClientSize().y)
            return -1;
        int y = 0;
        for (int i = 0; i < int(m_rows.size()); ++i) {
            y += height(m_rows[i]);
            if (pt.y < y) return i;
        }
        return -1;
    }
    void ensure_visible()
    {
        if (m_active < 0) return;
        const int top = row_y(m_active), bottom = top + height(m_rows[m_active]);
        const int scroll = m_list->GetViewStart().y * FromDIP(4);
        const int visible = m_list->GetClientSize().y;
        if (top < scroll) m_list->Scroll(0, top / FromDIP(4));
        else if (bottom > scroll + visible) m_list->Scroll(0, (bottom - visible + FromDIP(3)) / FromDIP(4));
    }
    void step(int direction)
    {
        int candidate = m_active < 0 && direction < 0 ? 0 : m_active;
        for (int i = 0; i < int(m_rows.size()); ++i) {
            candidate = (candidate + direction + int(m_rows.size())) % int(m_rows.size());
            if (selectable(candidate)) {
                m_active = candidate;
                const int filament = m_rows[candidate].filament;
                if (filament >= 0) m_list->SetName(filament_tip(filaments(m_detail_destination)[filament]));
                ensure_visible();
                m_list->Refresh();
                return;
            }
        }
    }
    void choose(int row, bool action = false)
    {
        if (!selectable(row)) return;
        if (m_rows[row].filament >= 0) return;
        if (m_rows[row].disclosure) {
            // Re-layout after the input handler returns, keeping this popup open.
            CallAfter([this] {
                if (!m_owner || !IsShown()) return;
                m_profiles_expanded = !m_profiles_expanded;
                rebuild();
                for (int i = 0; i < int(m_rows.size()); ++i)
                    if (m_rows[i].disclosure) { m_active = i; break; }
                if (m_profiles_expanded && m_active >= 0)
                    m_list->Scroll(0, row_y(m_active) / FromDIP(4));
                else
                    ensure_visible();
                m_list->SetFocus();
                m_list->Refresh();
            });
            return;
        }
        const int index = m_rows[row].index;
        const wxString identity = m_owner->items[index].text;
        wxWeakRef<DropDown> owner(m_owner);
        if (!action) dismiss(true);
        // Dismissal notifies the owner, which may destroy it.
        if (!owner) return;
        // A selection can rebuild the whole sidebar. Never dispatch on the mouse stack.
        owner->CallAfter([owner, index, identity, action] {
            if (!owner || owner->IsBeingDeleted() || index >= int(owner->items.size()) || owner->items[index].text != identity)
                return;
            if (action) owner->sendDropDownActionEvent(index);
            else {
                wxCommandEvent event(wxEVT_COMBOBOX, owner->GetId());
                event.SetEventObject(owner.get());
                event.SetInt(index);
                event.SetString(identity);
                owner->GetEventHandler()->ProcessEvent(event);
            }
            if (owner && owner->printer_popup && owner->printer_popup->IsShown())
                owner->printer_popup->rebuild();
        });
    }
    void open_filaments(int row)
    {
        if (row < 0 || m_rows[row].preview.empty()) return;
        const auto& item = m_owner->items[m_rows[row].index];
        m_detail_destination = item.printer_destination;
        m_detail_title = item.popup_label.empty() ? item.text : item.popup_label;
        m_printer_query = m_search->GetTextCtrl()->GetValue();
        m_printer_scroll = m_list->GetViewStart().y;
        m_printer_active = m_rows[row].index;
        m_search->GetTextCtrl()->ChangeValue("");
        update_search_prompt();
        m_active = -1;
        rebuild();
        m_list->Scroll(0, 0);
        m_search->GetTextCtrl()->SetFocus();
    }
    void close_filaments()
    {
        m_detail_destination.clear();
        m_search->GetTextCtrl()->ChangeValue(m_printer_query);
        update_search_prompt();
        rebuild(true, m_printer_active);
        m_list->Scroll(0, m_printer_scroll);
        ensure_visible();
        m_search->GetTextCtrl()->SetFocus();
    }
    void update_search_prompt()
    {
        const bool detail = !m_detail_destination.empty();
        auto* search = m_search->GetTextCtrl();
        search->SetHint(detail ? _L("Find filament…") : _L("Find a printer or filament…"));
        search->SetName(detail ? _L("Find filament") : _L("Find a printer or filament"));
        m_list->SetName(detail ? _L("Loaded filament") : _L("Choose printer"));
    }
    void footer(bool edit)
    {
        if (!m_owner) return;
        auto callback = edit ? m_owner->printer_edit_action : m_owner->printer_manage_action;
        wxWeakRef<wxWindow> opener(m_owner->GetParent());
        dismiss(false);
        if (callback && opener) opener->CallAfter([opener, callback] {
            if (opener && !opener->IsBeingDeleted()) callback();
        });
    }
    void key(wxKeyEvent& event)
    {
        if (event.HasAnyModifiers()) { event.Skip(); return; }
        const bool list_focus = wxWindow::FindFocus() == m_search->GetTextCtrl() || wxWindow::FindFocus() == m_list;
        switch (event.GetKeyCode()) {
        case WXK_ESCAPE:
            if (!m_detail_destination.empty()) close_filaments();
            else dismiss(true);
            return;
        case WXK_DOWN: if (list_focus) { step(1); return; } break;
        case WXK_UP: if (list_focus) { step(-1); return; } break;
        case WXK_LEFT:
        case WXK_RIGHT:
            if (list_focus && m_active >= 0 && m_rows[m_active].disclosure) {
                if (m_profiles_expanded != (event.GetKeyCode() == WXK_RIGHT)) choose(m_active);
                return;
            }
            if (wxWindow::FindFocus() == m_list && m_active >= 0 && !m_rows[m_active].preview.empty() &&
                event.GetKeyCode() == WXK_RIGHT) {
                open_filaments(m_active);
                return;
            }
            break;
        case WXK_SPACE:
            if (wxWindow::FindFocus() == m_list && m_active >= 0 && m_rows[m_active].disclosure) {
                choose(m_active); return;
            }
            break;
        case WXK_RETURN:
        case WXK_NUMPAD_ENTER:
            // Let focused footer buttons handle their own command.
            if (list_focus) {
                choose(m_active); return;
            }
            break;
        default: break;
        }
        event.Skip();
    }
    void paint_list(wxPaintEvent&)
    {
        using namespace Slic3r::GUI::DesignSystem;
        wxAutoBufferedPaintDC paint(m_list);
        m_list->PrepareDC(paint);
        wxGCDC dc(paint);
        dc.SetBackground(wxBrush(color(ColorRole::SurfaceRaised)));
        dc.Clear();
        if (!m_owner) return;
        const int width = m_list->GetClientSize().x;
        int y = 0;
        const int visible_top = m_list->CalcUnscrolledPosition(wxPoint(0, 0)).y;
        const int visible_bottom = visible_top + m_list->GetClientSize().y;
        if (m_rows.empty()) {
            dc.SetFont(m_body_font);
            dc.SetTextForeground(color(ColorRole::InkMuted));
            dc.DrawText(m_search->GetTextCtrl()->GetValue().empty() ? _L("No printers available.") : _L("No printers match your search."),
                        FromDIP(10), FromDIP(18));
        }
        for (int r = 0; r < int(m_rows.size()); ++r) {
            const Row& row = m_rows[r];
            if (y > visible_bottom) break;
            if (y + height(row) < visible_top) { y += height(row); continue; }
            if (row.filament >= 0) {
                const auto& slot = filaments(m_detail_destination)[row.filament];
                if (r == m_active || r == m_hover) {
                    dc.SetPen(r == m_active ? wxPen(color(ColorRole::Focus), FromDIP(1)) : *wxTRANSPARENT_PEN);
                    dc.SetBrush(wxBrush(color(ColorRole::SurfaceHover)));
                    dc.DrawRoundedRectangle(FromDIP(1), y + FromDIP(1), width - FromDIP(2), height(row) - FromDIP(2), FromDIP(6));
                }
                dc.SetFont(m_caption_font);
                dc.SetTextForeground(color(ColorRole::InkMuted));
                const int left = FromDIP(12);
                const int location_width = FromDIP(78);
                dc.DrawText(wxControl::Ellipsize(slot.location, dc, wxELLIPSIZE_END, location_width - FromDIP(8)),
                            left, y + (height(row) - dc.GetCharHeight()) / 2);
                dc.SetTextForeground(color(ColorRole::Ink));
                paint_filament(dc, slot, {left + location_width, y, width - left - location_width - FromDIP(12), height(row)});
                y += height(row);
                continue;
            }
            if (row.index < 0) {
                if (row.disclosure) {
                    dc.SetPen(wxPen(color(r == m_active ? ColorRole::Focus : ColorRole::Line), FromDIP(1)));
                    dc.SetBrush(wxBrush(color(r == m_hover || r == m_active ? ColorRole::SurfaceHover : ColorRole::SurfaceRaised)));
                    dc.DrawRoundedRectangle(FromDIP(1), y + FromDIP(2), width - FromDIP(2), height(row) - FromDIP(4), FromDIP(6));
                    const int x = FromDIP(17), mid = y + height(row) / 2;
                    dc.SetPen(wxPen(color(ColorRole::InkMuted), FromDIP(2)));
                    if (m_profiles_expanded) {
                        dc.DrawLine(x - FromDIP(4), mid - FromDIP(2), x, mid + FromDIP(2));
                        dc.DrawLine(x, mid + FromDIP(2), x + FromDIP(4), mid - FromDIP(2));
                    } else {
                        dc.DrawLine(x - FromDIP(2), mid - FromDIP(4), x + FromDIP(2), mid);
                        dc.DrawLine(x + FromDIP(2), mid, x - FromDIP(2), mid + FromDIP(4));
                    }
                }
                dc.SetFont(row.disclosure ? m_body_font : m_caption_font);
                dc.SetTextForeground(color(row.disclosure ? ColorRole::Ink : ColorRole::InkMuted));
                const int left = FromDIP(row.disclosure ? 32 : 10);
                dc.DrawText(wxControl::Ellipsize(row.heading, dc, wxELLIPSIZE_END, width - left - FromDIP(10)),
                            left, y + FromDIP(row.disclosure ? 10 : 6));
                y += height(row); continue;
            }
            const auto& item = m_owner->items[row.index];
            const bool selected = row.index == m_owner->selection;
            const bool disabled = item.style & DD_ITEM_STYLE_DISABLED;
            const bool dimmed = item.style & DD_ITEM_STYLE_DIMMED;
            if (selected || r == m_hover || r == m_active) {
                dc.SetPen(*wxTRANSPARENT_PEN);
                dc.SetBrush(wxBrush(color(selected ? ColorRole::AccentSoft : ColorRole::SurfaceHover)));
                dc.DrawRoundedRectangle(0, y + FromDIP(2), width, height(row) - FromDIP(4), FromDIP(7));
            }
            if (r == m_active && !selected) {
                dc.SetBrush(*wxTRANSPARENT_BRUSH);
                dc.SetPen(wxPen(color(ColorRole::Focus), FromDIP(1)));
                dc.DrawRoundedRectangle(FromDIP(1), y + FromDIP(3), width - FromDIP(2), height(row) - FromDIP(6), FromDIP(6));
            }
            const wxColour ink = color(disabled ? ColorRole::InkDisabled : selected ? ColorRole::AccentInk : dimmed ? ColorRole::InkMuted : ColorRole::Ink);
            int left = FromDIP(10);
            if (item.icon.IsOk()) {
                const wxSize size = item.icon.GetLogicalSize();
                const int slot = FromDIP(40);
                dc.DrawBitmap(item.icon, left + (slot - size.x) / 2, y + (height(row) - size.y) / 2, true);
                left += slot + FromDIP(10);
            }
            const int right = FromDIP(item.action_icon.IsOk() ? 60 : 30);
            const wxString label = item.popup_label.empty() ? item.text : item.popup_label;
            const auto status = item.status_provider ? item.status_provider() : DropDown::ItemStatus{item.text_static_tips};
            const wxString& subtitle = status.subtitle;
            dc.SetFont(m_strong_font);
            dc.SetTextForeground(ink);
            dc.DrawText(wxControl::Ellipsize(label, dc, wxELLIPSIZE_END, std::max(1, width - left - right)),
                        left, y + FromDIP(subtitle.empty() ? 17 : 9));
            if (!subtitle.empty()) {
                int subtitle_left = left;
                if (item.status_provider) {
                    using Indicator = DropDown::ItemStatus::Indicator;
                    // Connection indicators use the requested green/red convention;
                    // the general success/danger palette is teal/vermilion.
                    const bool dark = Slic3r::GUI::wxGetApp().dark_mode();
                    const wxColour dot = status.indicator == Indicator::positive ? wxColour(dark ? "#4ADE80" : "#15803D") :
                        status.indicator == Indicator::negative ? wxColour(dark ? "#F87171" : "#DC2626") : color(ColorRole::InkMuted);
                    dc.SetPen(*wxTRANSPARENT_PEN);
                    dc.SetBrush(wxBrush(dot));
                    dc.DrawCircle(left + FromDIP(4), y + FromDIP(37), FromDIP(3));
                    subtitle_left += FromDIP(13);
                }
                dc.SetFont(m_caption_font);
                dc.SetTextForeground(selected ? ink : color(disabled ? ColorRole::InkDisabled : ColorRole::InkMuted));
                dc.DrawText(wxControl::Ellipsize(subtitle, dc, wxELLIPSIZE_END, std::max(1, width - subtitle_left - right)), subtitle_left, y + FromDIP(30));
            }
            if (!row.preview.empty()) {
                const auto layout = preview_layout(row, y, width);
                const auto& slots = filaments(item.printer_destination);
                dc.SetFont(m_caption_font);
                dc.SetTextForeground(selected ? ink : color(ColorRole::Ink));
                for (size_t i = 0; i < layout.swatches.size(); ++i)
                    paint_filament(dc, slots[row.preview[i]], layout.swatches[i]);
                if (!layout.more.IsEmpty()) {
                    const wxColour link = color(ColorRole::AccentInk);
                    const wxString label = wxControl::Ellipsize(layout.more_label, dc, wxELLIPSIZE_END, layout.more.width);
                    const int top = layout.more.y + (layout.more.height - dc.GetCharHeight()) / 2;
                    dc.SetTextForeground(link);
                    dc.DrawText(label, layout.more.x, top);
                    dc.SetPen(wxPen(link, FromDIP(1)));
                    const int baseline = top + dc.GetCharHeight() - FromDIP(1);
                    dc.DrawLine(layout.more.x, baseline, layout.more.x + dc.GetTextExtent(label).x, baseline);
                }
            }
            if (selected) {
                const int x = width - FromDIP(item.action_icon.IsOk() ? 46 : 18), mid = y + height(row) / 2;
                dc.SetPen(wxPen(ink, FromDIP(2)));
                dc.DrawLine(x - FromDIP(4), mid, x - FromDIP(1), mid + FromDIP(3));
                dc.DrawLine(x - FromDIP(1), mid + FromDIP(3), x + FromDIP(5), mid - FromDIP(4));
            }
            if (item.action_icon.IsOk()) {
                const wxSize size = item.action_icon.GetLogicalSize();
                dc.DrawBitmap(item.action_icon, width - FromDIP(20) - size.x / 2, y + (height(row) - size.y) / 2, true);
            }
            y += height(row);
        }
    }
    void frame_show(wxShowEvent& event) { if (!event.IsShown()) dismiss(false); event.Skip(); }
    void frame_iconize(wxIconizeEvent& event) { if (event.IsIconized()) dismiss(false); event.Skip(); }
    void apply_theme()
    {
        using namespace Slic3r::GUI::DesignSystem;
        m_body_font = font(TypeStyle::Body);
        m_caption_font = font(TypeStyle::Caption);
        m_strong_font = font(TypeStyle::BodyStrong);
        const wxColour raised = color(ColorRole::SurfaceRaised);
        const auto icon = [this](const char* name) {
            const wxBitmap source = create_scaled_bitmap(Slic3r::resources_dir() + "/design-system/icons/" + name, this, 16);
            if (!source.IsOk()) return wxNullBitmap;
            wxImage image = source.ConvertToImage();
            const wxColour tint = color(ColorRole::InkMuted);
            image.SetRGB(wxRect(0, 0, image.GetWidth(), image.GetHeight()), tint.Red(), tint.Green(), tint.Blue());
            wxBitmap result(image);
            result.SetScaleFactor(source.GetScaleFactor());
            return result;
        };
        m_search->SetIcon_1(icon("search"));
        m_edit->SetIcon(icon("settings-2"));
        m_manage->SetIcon(icon("sliders-horizontal"));
        m_fleet->SetIcon(icon("printer"));
        SetBackgroundColour(raised);
        m_list->SetBackgroundColour(raised);
        StateColor bg(raised), ink(color(ColorRole::Ink));
        bg = StateColor::resolved(bg); ink = StateColor::resolved(ink);
        m_search->SetBackgroundColor(bg);
        m_search->SetBorderColor(StateColor::resolved(StateColor(
            std::make_pair(color(ColorRole::Focus), int(StateColor::Focused)),
            std::make_pair(color(ColorRole::Line), int(StateColor::Normal)))));
        m_search->SetTextColor(ink);
        m_search->GetTextCtrl()->SetBackgroundColour(raised);
        m_search->GetTextCtrl()->SetForegroundColour(color(ColorRole::Ink));
        m_search->SetFont(m_body_font);
        for (Button* button : {m_back, m_clear, m_fleet, m_edit, m_manage}) {
            StateColor background(std::make_pair(color(ColorRole::SurfaceHover), int(StateColor::Hovered)),
                                  std::make_pair(raised, int(StateColor::Normal)));
            background = StateColor::resolved(background);
            button->SetBackgroundColor(background);
            button->SetBorderWidth(0);
            button->SetCornerRadius(FromDIP(6));
            button->SetTextColor(ink);
            button->SetFont(m_body_font);
            button->SetMinSize(FromDIP(wxSize(0, 34)));
        }
        m_clear->SetTextColor(StateColor::resolved(color(ColorRole::AccentInk)));
        m_search->SetCornerRadius(FromDIP(7));
        m_list->Refresh(); Refresh();
    }
    void on_dpi_changed(const wxRect&) override
    {
        m_search->Rescale();
        m_list->SetScrollRate(0, FromDIP(4));
        apply_theme(); rebuild();
        GetSizer()->SetSizeHints(this);
    }
    void on_sys_color_changed() override { apply_theme(); }

public:
    explicit PrinterDropDownDialog(DropDown* owner)
        : Slic3r::GUI::DPIDialog(owner->GetParent(), wxID_ANY, _L("Choose printer"), wxDefaultPosition, wxDefaultSize,
                                 wxBORDER_NONE | wxFRAME_NO_TASKBAR | wxFRAME_FLOAT_ON_PARENT | wxFRAME_SHAPED), m_owner(owner)
    {
        m_status_timer.SetOwner(this);
        Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
            if (!m_owner || !IsShown() || Slic3r::GUI::wxGetApp().is_closing()) return;
            if (read_filaments()) rebuild(false);
            else m_list->Refresh();
        }, m_status_timer.GetId());
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetBackgroundColour(color(Slic3r::GUI::DesignSystem::ColorRole::SurfaceRaised));
        auto* layout = new wxBoxSizer(wxVERTICAL);
        m_back = new Button(this, _L("Back to printers"));
        m_back->SetStyle(ButtonStyle::Regular, ButtonType::Expanded);
        m_back->SetCenter(false);
        layout->Add(m_back, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(8));
        m_back->Hide();
        m_search = new TextInput(this, "", "", "", wxDefaultPosition, FromDIP(wxSize(280, 36)), wxTE_PROCESS_ENTER);
        m_search->SetSidebarStyle();
        layout->Add(m_search, 0, wxEXPAND | wxALL, FromDIP(8));
        m_list = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxVSCROLL);
        m_list->SetBackgroundStyle(wxBG_STYLE_PAINT);
        m_list->SetScrollRate(0, FromDIP(4));
        update_search_prompt();
        layout->Add(m_list, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(8));
        m_clear = new Button(this, _L("Clear search"));
        m_edit = new Button(this, _L("Edit profile…"));
        m_manage = new Button(this, _L("Add/remove profiles…"));
        m_fleet = new Button(this, _L("Manage printers…"));
        for (Button* button : {m_clear, m_fleet, m_edit, m_manage}) {
            button->SetStyle(ButtonStyle::Regular, ButtonType::Expanded);
            button->SetCenter(false);
            layout->Add(button, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(8));
        }
        layout->AddSpacer(FromDIP(8));
        SetSizerAndFit(layout);
        Bind(wxEVT_CHAR_HOOK, &PrinterDropDownDialog::key, this);
        Bind(wxEVT_ACTIVATE, [this](wxActivateEvent& event) {
            if (event.GetActive() && IsShown()) m_search->GetTextCtrl()->SetFocus();
            else if (!event.GetActive() && !m_opening && !m_dismissing) dismiss(false);
            event.Skip();
        });
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& event) {
            if (event.CanVeto()) { event.Veto(); dismiss(true); }
            else event.Skip();
        });
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxAutoBufferedPaintDC paint(this);
            wxGCDC dc(paint);
            dc.SetBackground(wxBrush(GetBackgroundColour())); dc.Clear();
            dc.SetPen(wxPen(color(Slic3r::GUI::DesignSystem::ColorRole::Line), FromDIP(1)));
            dc.SetBrush(wxBrush(GetBackgroundColour()));
            dc.DrawRoundedRectangle(0, 0, GetClientSize().x, GetClientSize().y, FromDIP(12));
        });
        m_search->Bind(wxEVT_TEXT, [this](wxCommandEvent& event) { rebuild(); event.Skip(); });
        m_list->Bind(wxEVT_PAINT, &PrinterDropDownDialog::paint_list, this);
        m_list->Bind(wxEVT_MOTION, [this](wxMouseEvent& event) {
            if (!m_owner || !IsShown()) { event.Skip(); return; }
            const int row = hit(event.GetPosition());
            const int hover = selectable(row) ? row : -1;
            if (hover != m_hover) {
                m_hover = hover;
                m_list->Refresh();
            }
            const wxString tip = tip_at(row, event.GetPosition());
            if (const auto* tooltip = m_list->GetToolTip(); !tooltip || tip != tooltip->GetTip()) {
                if (!tip.empty()) m_list->SetToolTip(tip);
                else if (tooltip) m_list->UnsetToolTip();
            }
            event.Skip();
        });
        m_list->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& event) { m_hover = -1; m_list->Refresh(); event.Skip(); });
        m_list->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& event) {
            if (!IsShown() || !m_owner) { event.Skip(); return; }
            const int row = hit(event.GetPosition());
            if (row >= 0 && !m_rows[row].preview.empty() &&
                preview_layout(m_rows[row], row_y(row), m_list->GetClientSize().x).more.Contains(m_list->CalcUnscrolledPosition(event.GetPosition()))) {
                open_filaments(row);
            } else if (row >= 0 && m_rows[row].filament >= 0) {
                m_active = row;
                m_list->SetName(filament_tip(filaments(m_detail_destination)[m_rows[row].filament]));
                m_list->SetFocus();
                m_list->Refresh();
            } else if (selectable(row)) {
                const bool action = !m_rows[row].disclosure && m_owner->items[m_rows[row].index].action_icon.IsOk() &&
                    event.GetX() >= m_list->GetClientSize().x - FromDIP(40);
                choose(row, action);
            }
            event.Skip();
        });
        m_back->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { close_filaments(); event.Skip(); });
        m_clear->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { m_search->GetTextCtrl()->SetValue(""); m_search->GetTextCtrl()->SetFocus(); event.Skip(); });
        m_fleet->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) {
            event.Skip();
            dismiss(false);
            Slic3r::GUI::wxGetApp().CallAfter([] { Slic3r::GUI::open_printer_devices(); });
        });
        m_edit->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { footer(true); event.Skip(); });
        m_manage->Bind(wxEVT_BUTTON, [this](wxCommandEvent& event) { footer(false); event.Skip(); });
        m_frame = wxGetTopLevelParent(owner->GetParent());
        if (m_frame) {
            m_frame->Bind(wxEVT_SHOW, &PrinterDropDownDialog::frame_show, this);
            m_frame->Bind(wxEVT_ICONIZE, &PrinterDropDownDialog::frame_iconize, this);
        }
        Slic3r::GUI::wxGetApp().UpdateDlgDarkUI(this);
        apply_theme();
    }
    ~PrinterDropDownDialog() override
    {
        if (m_owner && m_owner->printer_popup == this) m_owner->printer_popup = nullptr;
        detach();
    }
    void detach()
    {
        m_status_timer.Stop();
        if (m_frame) {
            m_frame->Unbind(wxEVT_SHOW, &PrinterDropDownDialog::frame_show, this);
            m_frame->Unbind(wxEVT_ICONIZE, &PrinterDropDownDialog::frame_iconize, this);
        }
        m_frame = nullptr;
        m_owner = nullptr;
    }
    void hide_without_notify()
    {
        m_status_timer.Stop();
        m_dismissing = true;
        Hide();
        m_dismissing = false;
    }
    void dismiss(bool focus)
    {
        if (!IsShown() || m_dismissing) return;
        wxWeakRef<wxWindow> opener(m_owner ? m_owner->GetParent() : nullptr);
        hide_without_notify();
        if (m_owner) m_owner->OnDismiss();
        if (focus && opener && !opener->IsBeingDeleted() && opener->IsShownOnScreen()) opener->SetFocus();
    }
    void rebuild(bool size_popup = true, int restore_index = -1)
    {
        if (!m_owner) return;
        const wxString query = m_search->GetTextCtrl()->GetValue().Lower().Strip(wxString::both);
        std::vector<wxString> terms;
        for (wxStringTokenizer tokenizer(query); tokenizer.HasMoreTokens();) terms.push_back(tokenizer.GetNextToken());
        const auto matches = [&](const Filament& slot) {
            return std::all_of(terms.begin(), terms.end(), [&](const auto& term) { return slot.search.Contains(term); });
        };
        const bool detail = !m_detail_destination.empty();
        const int old_index = restore_index >= 0 ? restore_index :
            (m_active >= 0 && m_active < int(m_rows.size()) ? m_rows[m_active].index : m_owner->selection);
        const int old_filament = m_active >= 0 && m_active < int(m_rows.size()) ? m_rows[m_active].filament : -1;
        m_rows.clear(); m_active = m_hover = -1;
        m_list->UnsetToolTip();
        bool profiles = false;
        if (detail) {
            m_rows.push_back({-1, m_detail_title});
            const auto& slots = filaments(m_detail_destination);
            wxString last_group;
            for (int i = 0; i < int(slots.size()); ++i) {
                const auto& slot = slots[i];
                if (!matches(slot)) continue;
                if (!slot.group.empty() && slot.group != last_group) m_rows.push_back({-1, slot.group});
                last_group = slot.group;
                m_rows.push_back({-1, {}, false, i});
                if (i == old_filament) m_active = int(m_rows.size()) - 1;
            }
            if (m_rows.size() == 1)
                m_rows.push_back({-1, slots.empty() ? _L("Loaded filament is unavailable.") : _L("No filament matches your search.")});
        } else {
            wxString pending_heading, last_group;
            int visible_choices = 0;
            for (int i = 0; i < int(m_owner->items.size()); ++i) {
                const auto& item = m_owner->items[i];
                if (i == m_owner->printer_footer_index) continue;
                if (item.style & DD_ITEM_STYLE_COLLAPSIBLE) {
                    if (visible_choices == 0) {
                        if (!pending_heading.empty()) m_rows.push_back({-1, pending_heading});
                        m_rows.push_back({-1, query.empty() ? _L("No saved printers yet.") : _L("No printers match your search.")});
                    }
                    pending_heading.clear(); last_group.clear();
                    m_rows.push_back({-1, item.text, true});
                    profiles = true;
                    continue;
                }
                if (profiles && !m_profiles_expanded) continue;
                if (item.style & DD_ITEM_STYLE_SPLIT_ITEM) { pending_heading = item.text; continue; }
                const auto& slots = filaments(item.printer_destination);
                const wxString match = (item.text + " " + item.popup_label + " " + item.alias + " " + item.group_label + " " + item.text_static_tips).Lower();
                if (!query.empty() && !match.Contains(query) && !std::any_of(slots.begin(), slots.end(), matches)) continue;
                if (!pending_heading.empty()) { m_rows.push_back({-1, pending_heading}); pending_heading.clear(); last_group.clear(); }
                if (!profiles && !item.group_label.empty() && item.group_key != last_group) {
                    m_rows.push_back({-1, item.group_label}); last_group = item.group_key;
                }
                Row row{i, {}};
                for (int slot = 0; slot < int(slots.size()); ++slot)
                    if (matches(slots[slot])) row.preview.push_back(slot);
                for (int slot = 0; slot < int(slots.size()); ++slot)
                    if (!matches(slots[slot])) row.preview.push_back(slot);
                m_rows.push_back(std::move(row));
                ++visible_choices;
                if (i == old_index) m_active = int(m_rows.size()) - 1;
            }
        }
        if (!selectable(m_active)) { m_active = -1; step(1); }
        const int total = m_rows.empty() ? FromDIP(64) : row_y(int(m_rows.size()));
        m_list->SetVirtualSize(wxSize(std::max(1, m_list->GetClientSize().x), total));
        m_back->Show(detail);
        m_clear->Show(!query.empty());
        m_fleet->Show(!detail);
        m_edit->Show(!detail && m_profiles_expanded && bool(m_owner->printer_edit_action));
        m_manage->Show(!detail && m_profiles_expanded && bool(m_owner->printer_manage_action));
        Layout(); m_list->Refresh();
        if (size_popup && IsShown()) position_popup();
    }
    void refresh_style() { apply_theme(); }
    void position_popup()
    {
        wxWindow* anchor = m_owner->printer_popup_anchor ? m_owner->printer_popup_anchor.get() : m_owner->GetParent();
        const wxRect screen = wxDisplay(anchor).GetClientArea();
        const int width = std::min(screen.width - FromDIP(16), std::max(anchor->GetSize().x, FromDIP(280)));
        const int footer = FromDIP(60 + 34 + (m_clear->IsShown() ? 34 : 0) + (m_edit->IsShown() ? 34 : 0) + (m_manage->IsShown() ? 34 : 0));
        const int list_height = std::min(FromDIP(360), std::max(FromDIP(64), row_y(int(m_rows.size()))));
        const int height = std::min(screen.height - FromDIP(16), list_height + footer);
        SetMinSize(wxSize(width, height)); SetSize(wxSize(width, height));
#ifdef __WXGTK__
        // A reopened window was mapped at its previous size; let it shrink as well as grow.
        if (width > 0 && height > 0)
            gtk_window_resize(GTK_WINDOW(m_widget), width, height);
#endif
        Layout();
        wxPoint origin = anchor->ClientToScreen(wxPoint(0, anchor->GetSize().y + FromDIP(6)));
        if (origin.y + height > screen.GetBottom()) origin.y = anchor->ClientToScreen(wxPoint(0, 0)).y - height - FromDIP(6);
        origin.x = std::clamp(origin.x, screen.x, screen.GetRight() - width + 1);
        origin.y = std::clamp(origin.y, screen.y, screen.GetBottom() - height + 1);
        SetPosition(origin);
        if (auto* renderer = wxGraphicsRenderer::GetDefaultRenderer()) {
            auto shape = renderer->CreatePath();
            shape.AddRoundedRectangle(0, 0, width, height, FromDIP(12)); SetShape(shape);
        }
    }
    void open()
    {
        if (!m_owner || IsShown() || !m_owner->GetParent()->IsShownOnScreen()) return;
        apply_theme();
        m_profiles_expanded = false;
        m_detail_destination.clear();
        m_search->GetTextCtrl()->ChangeValue("");
        update_search_prompt();
        read_filaments();
        rebuild();
        position_popup();
        ensure_visible();
        m_opening = true;
        Show();
        m_opening = false;
        if (std::any_of(m_owner->items.begin(), m_owner->items.end(), [](const auto& item) { return bool(item.status_provider); }))
            m_status_timer.Start(1000);
        m_search->GetTextCtrl()->SetFocus();
    }
};

DropDown::~DropDown()
{
    if (printer_popup) {
        printer_popup->hide_without_notify();
        printer_popup->detach();
        printer_popup->Destroy();
        printer_popup = nullptr;
    }
}

void DropDown::SetPrinterPopupStyle(bool enabled)
{
    if (printer_popup_style == enabled) return;
    if (IsPopupShown()) DismissAndNotify();
    printer_popup_style = enabled;
}

void DropDown::SetPrinterPopupActions(std::function<void()> edit, std::function<void()> manage)
{
    printer_edit_action = std::move(edit);
    printer_manage_action = std::move(manage);
}

bool DropDown::IsPopupShown() const
{
    return printer_popup_style ? printer_popup && printer_popup->IsShown() : IsShown();
}

wxDEFINE_EVENT(EVT_DISMISS, wxCommandEvent);
wxDEFINE_EVENT(EVT_DROPDOWN_ITEM_ACTION, wxCommandEvent);

BEGIN_EVENT_TABLE(DropDown, PopupWindow)

EVT_LEFT_DOWN(DropDown::mouseDown)
EVT_LEFT_UP(DropDown::mouseReleased)
EVT_MOUSE_CAPTURE_LOST(DropDown::mouseCaptureLost)
EVT_MOTION(DropDown::mouseMove)
EVT_MOUSEWHEEL(DropDown::mouseWheelMoved)

// catch paint events
EVT_PAINT(DropDown::paintEvent)

END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

DropDown::DropDown(std::vector<Item> &items)
    : items(items)
    , state_handler(this)
    , border_color(0xDBDBDB)
    , text_color(std::make_pair(0x909090, (int) StateColor::Disabled),
        std::make_pair(0x363636, (int) StateColor::Normal))
    , selector_border_color(std::make_pair(0x009688, (int) StateColor::Hovered),
        std::make_pair(*wxWHITE, (int) StateColor::Normal))
    , selector_background_color(std::make_pair(0xBFE1DE, (int) StateColor::Checked), // ORCA updated background color for checked item
        std::make_pair(*wxWHITE, (int) StateColor::Normal))
{
}

DropDown::DropDown(wxWindow *parent, std::vector<Item> &items, long style)
    : DropDown(items)
{
    Create(parent, style);
}

void DropDown::Create(wxWindow *parent, long style)
{
    PopupWindow::Create(parent, wxPU_CONTAINS_CONTROLS);
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetBackgroundColour(*wxWHITE);
    state_handler.attach({&border_color, &text_color, &selector_border_color, &selector_background_color});
    state_handler.update_binds();
    if ((style & DD_NO_CHECK_ICON) == 0)
        check_bitmap = ScalableBitmap(this, "checked", 16);
    arrow_bitmap = ScalableBitmap(this, "hms_arrow", 16);
    text_off = style & DD_NO_TEXT;

    // BBS set default font
    SetFont(Label::Body_14);
#ifdef __WXOSX__
    // PopupWindow releases mouse on idle, which may cause various problems,
    //  such as losting mouse move, and dismissing soon on first LEFT_DOWN event.
    Bind(wxEVT_IDLE, [] (wxIdleEvent & evt) {});
#endif
}

void DropDown::Invalidate(bool clear)
{
    if (clear) {
        selection = hover_item = -1;
        offset = wxPoint();
    }
    assert(selection < (int) items.size());
    need_sync = true;
    if (printer_popup && printer_popup->IsShown()) printer_popup->rebuild();
}

void DropDown::SetSelection(int n)
{
    if (n >= (int) items.size())
        n = -1;
    if (selection == n) return;
    selection = n;
    if (need_sync) { // for icon Size
        messureSize();
        need_sync = true;
    }
    if (subDropDown)
        subDropDown->SetSelection(n);
    if (printer_popup && printer_popup->IsShown()) printer_popup->rebuild();
    paintNow();
}

wxString DropDown::GetValue() const
{
    return selection >= 0 ? items[selection].text : wxString();
}

void DropDown::SetValue(const wxString &value)
{
    auto i    = std::find_if(items.begin(), items.end(), [&value](Item & item) { return item.text == value; });
    selection = i == items.end() ? -1 : std::distance(items.begin(), i);
}

void DropDown::SetCornerRadius(double radius)
{
    this->radius = radius;
    paintNow();
}

void DropDown::SetBorderColor(StateColor const &color)
{
    if (printer_popup) printer_popup->refresh_style();
    border_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetSelectorBorderColor(StateColor const &color)
{
    selector_border_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetTextColor(StateColor const &color)
{
    text_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetSelectorBackgroundColor(StateColor const &color)
{
    selector_background_color = color;
    state_handler.update_binds();
    paintNow();
}

void DropDown::SetUseContentWidth(bool use, bool limit_max_content_width)
{
    if (use_content_width == use)
        return;
    use_content_width = use;
    this->limit_max_content_width = limit_max_content_width;
    need_sync = true;
    messureSize();
}

void DropDown::SetAlignIcon(bool align) { align_icon = align; }

void DropDown::Rescale()
{
    if (printer_popup) printer_popup->refresh_style();
    need_sync = true;
}

bool DropDown::HasDismissLongTime()
{
    auto now = boost::posix_time::microsec_clock::universal_time();
    return !IsPopupShown() &&
        (now - dismissTime).total_milliseconds() >= 20;
}

void DropDown::Popup(wxWindow *focus)
{
    if (printer_popup_style) {
        if (!printer_popup) printer_popup = new PrinterDropDownDialog(this);
        printer_popup->open();
        if (!printer_popup->IsShown()) OnDismiss();
        return;
    }
#ifdef __WXGTK__
    if (!mainDropDown && m_widget) {
        // Data-view cell editors can receive focus before wxGTK infers a
        // native popup parent, so provide the current toplevel explicitly.
        GtkWindow *transient_parent = nullptr;
        for (wxWindow *win = GetParent(); win; win = win->GetParent()) {
            GtkWidget *widget = static_cast<GtkWidget *>(win->GetHandle());
            if (!widget)
                continue;
            GtkWidget *top = gtk_widget_get_toplevel(widget);
            if (GTK_IS_WINDOW(top)) {
                transient_parent = GTK_WINDOW(top);
                break;
            }
        }
        if (transient_parent)
            gtk_window_set_transient_for(GTK_WINDOW(m_widget), transient_parent);
    }
#endif
    PopupWindow::Popup(focus);
}

void DropDown::paintEvent(wxPaintEvent& evt)
{
    // depending on your system you may need to look at double-buffered dcs
    wxBufferedPaintDC dc(this);
    render(dc);
}

/*
 * Alternatively, you can use a clientDC to paint on the panel
 * at any time. Using this generally does not free you from
 * catching paint events, since it is possible that e.g. the window
 * manager throws away your drawing when the window comes to the
 * background, and expects you will redraw it when the window comes
 * back (by sending a paint event).
 */
void DropDown::paintNow()
{
    // depending on your system you may need to look at double-buffered dcs
    //wxClientDC dc(this);
    //render(dc);
    Refresh();
}

static wxSize GetBmpSize(wxBitmap & bmp)
{
    if (!bmp.IsOk())
        return wxSize(0, 0);
#ifdef __APPLE__
    return bmp.GetScaledSize();
#else
    return bmp.GetSize();
#endif
}

// The x-range [first, second) of the column at the right of the rows that holds the items' action
// icons, empty when no item has one. render() draws the icons in it and mouseReleased() hit-tests
// clicks against it, so the drawn icon and its clickable area always match.
std::pair<int, int> DropDown::actionColumn() const
{
    if (actionIconWidth <= 0)
        return {0, 0};
    int right = rowSize.x;
    if (rowSize.y * count > GetSize().y) // position bar
        right -= 6;
    return {right - actionIconWidth - FromDIP(16), right};
}

static void _DrawSplitItem(const wxWindow* w, wxDC& dc, wxString split_text, wxPoint start_pt, int item_width, int item_height)
{
    // save dc
    auto pre_clr = dc.GetTextForeground();
    auto pre_pen = dc.GetPen();
    dc.SetTextForeground(wxColour(172, 172, 172));//GRAY 500
    dc.SetPen(wxColour(166, 169, 170));//GRAY 400
    // miner font
    auto font = w->GetFont();
    font.SetPointSize(font.GetPointSize() - 3);
    dc.SetFont(font);

    int spacing = w->FromDIP(8);

    if (!split_text.empty())// Paiting: text + spacing + line + spacing
    {
        int max_content_width = item_width - start_pt.x - 2 * spacing;
        wxSize tSize = dc.GetMultiLineTextExtent(split_text);
        if (tSize.x > max_content_width)
        {
            split_text = wxControl::Ellipsize(split_text, dc, wxELLIPSIZE_END, max_content_width);
            tSize = dc.GetMultiLineTextExtent(split_text);
        }

        dc.SetFont(font);
        dc.DrawText(split_text, start_pt);

        int line_width = item_width - start_pt.x - tSize.x - 2 * spacing;
        int line_y = start_pt.y + (tSize.GetHeight() / 2);
        dc.DrawLine(start_pt.x + tSize.x + spacing, line_y, start_pt.x + tSize.x + line_width + spacing, line_y);// draw right line
    }
    else// Paiting: line + spacing
    {
        int line_y = start_pt.y + (item_height / 2);
        int line_width = item_width - start_pt.x - spacing;
        dc.DrawLine(start_pt.x, line_y, start_pt.x + line_width, line_y);// draw line
    }

    // restore dc
    dc.SetTextForeground(pre_clr);
    dc.SetPen(pre_pen);
    dc.SetFont(w->GetFont());
}

/*
 * Here we do the actual rendering. I put it in a separate
 * method so that it can work no matter what type of DC
 * (e.g. wxPaintDC or wxClientDC) is used.
 */
void DropDown::render(wxDC &dc)
{
    if (items.size() == 0) return;
    int states = state_handler.states();
    if (subDropDown)
        states |= subDropDown->state_handler.states();
    dc.SetPen(wxPen(border_color.colorForStates(states)));
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(GetBackgroundColour())));
    // if (GetWindowStyle() & wxBORDER_NONE)
    //    dc.SetPen(wxNullPen);

    // draw background
    wxSize size = GetSize();
    if (radius == 0)
        dc.DrawRectangle(0, 0, size.x, size.y);
    else
        dc.DrawRoundedRectangle(0, 0, size.x, size.y, radius);

    int selected_item = selectedItem();
    int hover_index   = hoverIndex();

    // draw hover rectangle
    wxRect rcContent = {{0, offset.y}, rowSize};
    if (hover_item >= 0 && (states & StateColor::Hovered) && (hover_index < 0 || !(items[hover_index].style & DD_ITEM_STYLE_SPLIT_ITEM))) {
        rcContent.y += rowSize.y * hover_item;
        if (rcContent.GetBottom() > 0 && rcContent.y < size.y) {
            if (selected_item == hover_item)
                dc.SetBrush(wxBrush(selector_background_color.colorForStates(states | StateColor::Checked)));
            dc.SetPen(wxPen(selector_border_color.colorForStates(states)));
            rcContent.Deflate(4, 1);
            dc.DrawRectangle(rcContent);
            rcContent.Inflate(4, 1);
        }
        rcContent.y = offset.y;
    }
    // draw checked rectangle
    if (selected_item >= 0 && (selected_item != hover_item || (states & StateColor::Hovered) == 0)) {
        rcContent.y += rowSize.y * selected_item;
        if (rcContent.GetBottom() > 0 && rcContent.y < size.y) {
            dc.SetBrush(wxBrush(selector_background_color.colorForStates(states | StateColor::Checked)));
            dc.SetPen(wxPen(selector_background_color.colorForStates(states)));
            rcContent.Deflate(4, 1);
            dc.DrawRectangle(rcContent);
            rcContent.Inflate(4, 1);
        }
        rcContent.y = offset.y;
    }
    dc.SetBrush(*wxTRANSPARENT_BRUSH);
    {
        wxSize offset = (rowSize - textSize) / 2;
        rcContent.Deflate(0, offset.y);
    }

    // draw position bar
    if (rowSize.y * count > size.y) {
        int    height = rowSize.y * count;
        wxRect rect = {size.x - 6, -offset.y * size.y / height, 4,
                       size.y * size.y / height};
        dc.SetPen(wxPen(border_color.defaultColor()));
        dc.SetBrush(wxBrush(*wxLIGHT_GREY));
        dc.DrawRoundedRectangle(rect, 2);
        rcContent.width -= 6;
    }

    // draw check icon
    rcContent.x += 5;
    rcContent.width -= 5;
    if (check_bitmap.bmp().IsOk()) {
        auto szBmp = check_bitmap.GetBmpSize();
        if (selected_item >= 0) {
            wxPoint pt = rcContent.GetLeftTop();
            pt.y += (rcContent.height - szBmp.y) / 2;
            pt.y += rowSize.y * selected_item;
            if (pt.y + szBmp.y > 0 && pt.y < size.y)
                dc.DrawBitmap(check_bitmap.bmp(), pt);
        }
        rcContent.x += szBmp.x + 5;
        rcContent.width -= szBmp.x + 5;
    }

    const auto action_column = actionColumn();
    if (action_column.second > action_column.first)
        rcContent.width = action_column.first - rcContent.x;

    std::set<wxString> groups;
    // draw texts & icons
    int index = 0;
    for (int i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        int states2 = states;
        if ((item.style & DD_ITEM_STYLE_DISABLED) != 0)
            states2 &= ~StateColor::Enabled;
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group_key.IsEmpty()) {
                if (groups.find(item.group_key) != groups.end())
                    continue;
                groups.insert(item.group_key);
                if (!item.group_key.IsEmpty()) {
                    bool disabled = true;
                    for (int j = i + 1; j < items.size(); ++j) {
                        if (items[j].group_key == item.group_key && (items[j].style & DD_ITEM_STYLE_DISABLED) == 0) {
                            disabled = false;
                            break;
                        }
                    }
                    if (!disabled)
                        states2 |= StateColor::Enabled;
                }
            }
        } else {
            if (item.group_key != group)
                continue;
        }
        bool is_hover = index == hover_item;
        ++index;
        if (rcContent.GetBottom() < 0) {
            rcContent.y += rowSize.y;
            continue;
        }
        if (rcContent.y > size.y) break;
        wxPoint pt   = rcContent.GetLeftTop();

        if (item.style & DD_ITEM_STYLE_SPLIT_ITEM) {
            _DrawSplitItem(this, dc, item.text, pt, rowSize.GetWidth(), rowSize.GetHeight());
            rcContent.y += rowSize.GetHeight();
            continue;
        }

        auto &  icon  = item.icon;
        auto size2 = GetBmpSize(icon);
        if (iconSize.x > 0) {
            if (icon.IsOk()) {
                pt.y += (rcContent.height - size2.y) / 2;
                dc.DrawBitmap(icon, pt);
            }
            pt.x += iconSize.x + 5;
            pt.y = rcContent.y;
        } else if (icon.IsOk()) {
            pt.y += (rcContent.height - size2.y) / 2;
            dc.DrawBitmap(icon, pt);
            pt.x += size2.x + 5;
            pt.y = rcContent.y;
        }
        auto text = group.IsEmpty()
                        ? (item.group_key.IsEmpty() ? item.text : item.group_label)
                        : item.text;
        if (item.action_icon.IsOk()) {
            auto action_size = GetBmpSize(item.action_icon);
            wxPoint action_pt(action_column.second - action_size.x - FromDIP(8),
                              rcContent.y + (rcContent.height - action_size.y) / 2);
            dc.DrawBitmap(item.action_icon, action_pt);
        }

        if (!text_off && !text.IsEmpty()) {
            wxSize tSize = dc.GetMultiLineTextExtent(text);
            if (pt.x + tSize.x > rcContent.GetRight()) {
                int max_text_width = rcContent.GetRight() - pt.x;
                if (max_text_width <= 0) {
                    text.clear();
                } else {
                    if (is_hover && item.tip.IsEmpty())
                        SetToolTip(text);
                    text = wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, max_text_width);
                }
            }
            pt.y += (rcContent.height - textSize.y) / 2;
            dc.SetFont(GetFont());
            // Dimmed items stay selectable, so they only borrow the disabled text tone rather
            // than taking the disabled state itself.
            const int text_states = (item.style & DD_ITEM_STYLE_DIMMED) ? (states2 & ~StateColor::Enabled) : states2;
            dc.SetTextForeground(text_color.colorForStates(text_states));
            dc.DrawText(text, pt);
            if (group.IsEmpty() && !item.group_key.IsEmpty()) {
                auto szBmp = arrow_bitmap.GetBmpSize();
                pt.x = rcContent.GetRight() - szBmp.x - 5;
                pt.y = rcContent.y + (rcContent.height - szBmp.y) / 2;
                dc.DrawBitmap(arrow_bitmap.bmp(), pt);
            }
        }
        rcContent.y += rowSize.y;
    }
}

int DropDown::hoverIndex()
{
    if (hover_item < 0)
        return -1;
    // BUG FIX: Can't take the shortcut if subDropDown exists (which means there are groups)
    // because we need to detect group headers which return negative indices
    if (count == items.size() && subDropDown == nullptr)
        return hover_item;
    int index = -1;
    std::set<wxString> groups;
    for (int i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group_key.IsEmpty()) {
                if (groups.find(item.group_key) == groups.end())
                    groups.insert(item.group_key);
                else
                    continue;
            }
        } else {
            if (item.group_key != group)
                continue;
        }
        if (++index == hover_item)
            return (item.group_key.IsEmpty() || !group.IsEmpty()) ? i : -i - 2;
    }
    return -1;
}

int DropDown::selectedItem()
{
    if (selection < 0)
        return -1;
    // BUG FIX: Can't take the shortcut if subDropDown exists (which means there are groups)
    // because the visual position differs from the actual item index when groups are shown
    if (count == items.size() && subDropDown == nullptr)
        return selection;
    auto & sel = items[selection];
    if (group.IsEmpty() ? !sel.group_key.IsEmpty() : sel.group_key != group)
        return -1;
    if (selection == 0)
        return 0;
    int                index = 0;
    std::set<wxString> groups;
    for (size_t i = 0; i < selection; ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group_key.IsEmpty()) {
                if (groups.find(item.group_key) == groups.end())
                    groups.insert(item.group_key);
                else
                    continue;
            }
        } else {
            if (item.group_key != group)
                continue;
        }
        ++index;
    }
    return index;
}

void DropDown::messureSize()
{
    if (printer_popup_style) return;
    if (!need_sync) return;
    textSize = wxSize();
    iconSize = wxSize();
    actionIconWidth = 0;
    count = 0;
    wxClientDC dc(GetParent() ? GetParent() : this);
    dc.SetFont(GetFont());
    std::set<wxString> groups;
    for (size_t i = 0; i < items.size(); ++i) {
        auto &item = items[i];
        // Skip by group
        if (group.IsEmpty()) {
            if (!item.group_key.IsEmpty()) {
                if (groups.find(item.group_key) == groups.end())
                    groups.insert(item.group_key);
                else
                    continue;
            }
        } else {
            if (item.group_key != group)
                continue;
        }
        ++count;
        wxSize size1;
        if (!text_off) {
            auto text = group.IsEmpty()
                        ? (item.group_key.IsEmpty() ? item.text : item.group_label)
                        : item.text;
            size1 = dc.GetMultiLineTextExtent(text);
            if (group.IsEmpty() && !item.group_key.IsEmpty())
                size1.x += 5 + arrow_bitmap.GetBmpWidth();
        }
        if (item.icon.IsOk()) {
            wxSize size2 = GetBmpSize(item.icon);
            if (size2.x > iconSize.x)
                iconSize = size2;
            if (!align_icon) {
                size1.x += size2.x + (text_off ? 0 : 5);
            }
        }
        if (item.action_icon.IsOk())
            actionIconWidth = std::max(actionIconWidth, GetBmpSize(item.action_icon).x);
        if (size1.x > textSize.x) textSize = size1;
    }
    // Every row leaves room for the action column, as render() and actionColumn() lay it out.
    if (actionIconWidth > 0)
        textSize.x += actionIconWidth + FromDIP(16);
    if (!align_icon) iconSize.x = 0;
    wxSize szContent = textSize;
    if (szContent.x < FromDIP(120) && !use_content_width)
        szContent.x = FromDIP(120);
    szContent.x += 10;
    if (check_bitmap.bmp().IsOk()) {
        auto szBmp = check_bitmap.GetBmpSize();
        szContent.x += szBmp.x + 5;
    }
    if (iconSize.x > 0) szContent.x += iconSize.x + (text_off ? 0 : 5);
    if (iconSize.y > szContent.y) szContent.y = iconSize.y;
    szContent.y += 10;
    if (count > 15) szContent.x += 6;
    if (GetParent() && group.IsEmpty()) {
        auto x = GetParent()->GetSize().x;
        if (x > 0 && (!use_content_width || x > szContent.x))
            szContent.x = x;
    }
    rowSize = szContent;
    if (limit_max_content_width) {
        wxSize parent_size = GetParent()->GetSize();
        if (rowSize.x > parent_size.x * 2) {
            rowSize.x = 2 * parent_size.x;
            szContent = rowSize;
        }
    }
    szContent.y *= std::min((size_t) 15, std::max(count, (size_t) 1));
    szContent.y += items.size() > 15 ? rowSize.y / 2 : 0;
    wxWindow::SetSize(szContent);
#ifdef __WXGTK__
    // Gtk has a wrapper window for popup widget
    if (szContent.x > 0 && szContent.y > 0)
        gtk_window_resize (GTK_WINDOW (m_widget), szContent.x, szContent.y);
#endif
    if (!groups.empty() && subDropDown == nullptr) {
        subDropDown = new DropDown(items);
        subDropDown->mainDropDown = this;
        subDropDown->check_bitmap      = check_bitmap;
        subDropDown->text_off          = text_off;
        subDropDown->use_content_width = true;
        subDropDown->Create(GetParent());
#ifdef __WXGTK__
        // Orca: On Wayland, while the sub holds an xdg_popup grab, motion events for
        // the cursor over main may not be delivered (Mutter drops motion
        // outside the grabbing surface). Poll on idle and synthesize a
        // mouseMove on main so its hover highlight tracks and it can dismiss
        // the sub when the cursor leaves the parent (group) item.
        DropDown* sub = subDropDown;
        sub->Bind(wxEVT_IDLE, [sub](wxIdleEvent& e) {
            e.Skip();
            if (!sub->IsShown() || !sub->mainDropDown->IsShown())
                return;
            wxPoint screen_pt = wxGetMousePosition();
            if (sub->GetScreenRect().Contains(screen_pt) || !sub->mainDropDown->GetScreenRect().Contains(screen_pt))
                return;
            wxPoint main_pt = sub->mainDropDown->ScreenToClient(screen_pt);
            wxMouseEvent ev(wxEVT_MOTION);
            ev.SetEventObject(sub->mainDropDown);
            ev.m_x = main_pt.x;
            ev.m_y = main_pt.y;
            sub->mainDropDown->mouseMove(ev);
            e.RequestMore();
        });
        // Orca: the submenu holds the GTK grab, so GTK gives it the wheel events of the whole
        // chain. GDK names the window under the cursor, so re-emit main's events on main.
        g_signal_connect(sub->m_widget, "event", G_CALLBACK(+[](GtkWidget *, GdkEvent *event, gpointer data) -> gboolean {
            auto *sub = static_cast<DropDown *>(data);
            DropDown *main = sub->mainDropDown;
            if (event->type != GDK_SCROLL || !main || !main->IsShown() || !sub->IsShown())
                return FALSE;
            gpointer owner = nullptr;
            if (event->any.window)
                gdk_window_get_user_data(event->any.window, &owner);
            GtkWidget *widget   = (owner && GTK_IS_WIDGET(owner)) ? GTK_WIDGET(owner) : nullptr;
            bool       for_main = widget && (widget == main->m_widget || gtk_widget_is_ancestor(widget, main->m_widget));
            bool       for_sub  = widget && (widget == sub->m_widget || gtk_widget_is_ancestor(widget, sub->m_widget));
            if (!for_main && for_sub) {
                // The compositor may keep the pointer focus on the submenu while the cursor is over main.
                wxPoint pt((int) event->scroll.x, (int) event->scroll.y);
                if (sub->GetClientRect().Contains(pt))
                    return FALSE;
                wxPoint off = sub->GetScreenRect().GetTopLeft() - main->GetScreenRect().GetTopLeft();
                event->scroll.x += off.x;
                event->scroll.y += off.y;
                for_main = true;
            }
            if (!for_main)
                return FALSE;
            // wx connects its mouse handlers to GetConnectWidget(), the inner widget of the popup.
            gtk_propagate_event(main->GetConnectWidget(), event);
            return TRUE;
        }), sub);
#endif
        subDropDown->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent &e) {
            e.SetEventObject(this);
            e.SetId(GetId());
            GetEventHandler()->ProcessEvent(e);
        });
        subDropDown->Bind(EVT_DROPDOWN_ITEM_ACTION, [this](wxCommandEvent &e) {
            e.SetEventObject(this);
            e.SetId(GetId());
            GetEventHandler()->ProcessEvent(e);
        });
    }
    need_sync = false;
}

void DropDown::autoPosition()
{
    if (printer_popup_style) return;
    messureSize();
    if (mainDropDown) {
        const auto& parent = *mainDropDown;
        const wxRect bounds = parent.GetScreenRect();
        const wxRect screen = wxDisplay(&parent).GetClientArea();
        wxSize size = GetSize();
        size.x = std::min(size.x, screen.width);
        size.y = std::min(size.y, screen.height);
        if (size.y < rowSize.y * int(count) && count <= 15)
            size.x = std::min(size.x + 6, screen.width);
        if (size != GetSize()) wxWindow::SetSize(size);
        offset = wxPoint();

        // The hovered row belongs to the parent, whose icons may make its
        // rows a different height from the submenu's.
        const int row_top = parent.ClientToScreen(wxPoint(0, parent.offset.y + parent.hover_item * parent.rowSize.y)).y;
        const int left = bounds.GetLeft() + 1 - size.x;
        const int right = bounds.GetRight();
        const bool prefer_left = GetLayoutDirection() == wxLayout_RightToLeft;
        int x = prefer_left ? left : right;
        if (prefer_left && left < screen.GetLeft()) x = right;
        if (!prefer_left && right + size.x > screen.x + screen.width) x = left;
        // A clamped submenu still meets the opener along the side of the row.
        Move(std::clamp(x, screen.x, screen.x + screen.width - size.x),
             std::clamp(row_top, screen.y, screen.y + screen.height - size.y), wxSIZE_NO_ADJUSTMENTS);
        return;
    }
    wxPoint pos = GetParent()->ClientToScreen(wxPoint(0, -6));
    const wxSize off(0, GetParent()->GetSize().y + 12);
    wxPoint old = GetPosition();
    wxSize size = GetSize();
    Position(pos, off);
    if (old != GetPosition()) {
        size = rowSize;
        size.y *= std::min((size_t) 15, count);
        size.y += count > 15 ? rowSize.y / 2 : 0;
        if (size != GetSize()) {
            wxWindow::SetSize(size);
            offset = wxPoint();
            Position(pos, off);
        }
    }
    if (GetPosition().y > pos.y) {
        // may exceed
        auto drect = wxDisplay(GetParent()).GetGeometry();
        if (GetPosition().y + size.y + 10 > drect.GetBottom()) {
            int available_height = drect.GetBottom() - GetPosition().y - 10;
            if (available_height < rowSize.y * 2)
                return;
            if (use_content_width && count <= 15) size.x += 6;
            size.y = available_height;
            wxWindow::SetSize(size);
            if (selection >= 0) {
                if (offset.y + rowSize.y * (selection + 1) > size.y)
                    offset.y = size.y - rowSize.y * (selection + 1);
                else if (offset.y + rowSize.y * selection < 0)
                    offset.y = -rowSize.y * selection;
            }
        }
    }
}

void DropDown::mouseDown(wxMouseEvent& event)
{
    // Receivce unexcepted LEFT_DOWN on Mac after OnDismiss
    if (!IsShown())
        return;
    // force calc hover item again
    mouseMove(event);
    pressedDown = true;
    CaptureMouse();
    dragStart   = event.GetPosition();
}

void DropDown::mouseReleased(wxMouseEvent& event)
{
    if (pressedDown) {
        dragStart = wxPoint();
        pressedDown = false;
        if (HasCapture())
            ReleaseMouse();
        if (hover_item < 0)
            return;
        if (hover_item >= 0 && (subDropDown == nullptr || subDropDown->group.empty())) { // not moved
            int index = hoverIndex();
            if (index >= 0 && items[index].action_icon.IsOk()) {
                const auto action_column = actionColumn();
                if (event.GetX() >= action_column.first && event.GetX() < action_column.second) {
                    sendDropDownActionEvent(index);
                    paintNow();
                    return;
                }
            }
            sendDropDownEvent();
            if (mainDropDown)
                mainDropDown->hover_item = -1; // To Dismiss mainDropDown
            DismissAndNotify();
        } else if (subDropDown && !subDropDown->IsShown())
            subDropDown->Popup(subDropDown);
    }
}

void DropDown::mouseCaptureLost(wxMouseCaptureLostEvent &event)
{
    wxMouseEvent evt;
    mouseReleased(evt);
}

void DropDown::mouseMove(wxMouseEvent &event)
{
    wxPoint pt  = event.GetPosition();
#ifdef __WXOSX__
    if (mainDropDown) {
        auto size = GetSize();
        if (pt.x < 0 || pt.y < 0 || pt.x >= size.x || pt.y >= size.y) {
            auto diff = GetPosition() - mainDropDown->GetPosition();
            event.SetX(pt.x + diff.x);
            event.SetY(pt.y + diff.y);
            mainDropDown->mouseMove(event);
            return;
        }
    }
#endif
    if (pressedDown) {
        wxPoint pt2 = offset + pt - dragStart;
        wxSize  size = GetSize();
        dragStart    = pt;
        if (pt2.y > 0)
            pt2.y = 0;
        else if (pt2.y + rowSize.y * int(count) < size.y)
            pt2.y = size.y - rowSize.y * int(count);
        if (pt2.y != offset.y) {
            offset = pt2;
            hover_item = -1; // moved
        } else {
            return;
        }
    }
    if (!pressedDown || hover_item >= 0) {
        int hover = (pt.y - offset.y) / rowSize.y;
        if (hover >= (int) count) hover = -1;
        if (hover == hover_item) return;
        hover_item = hover;
        int index  = hoverIndex();
        if (index < -1) {
            auto & drop = *subDropDown;
            drop.group  = items[-index - 2].group_key;
            drop.need_sync = true;
            drop.messureSize();
#ifdef __WXGTK__
            // wxGTK wraps popup contents in a native GtkWindow. Make the submenu
            // transient for the currently mapped parent popup window before
            // positioning/showing it, so wlroots/Hyprland sees the topmost parent.
            if (m_widget && drop.m_widget)
                gtk_window_set_transient_for(GTK_WINDOW(drop.m_widget), GTK_WINDOW(m_widget));
#endif
            drop.autoPosition();
            drop.paintNow();
            if (!drop.IsShown())
                drop.Popup(&drop);
        } else if (index >= 0) {
            if (subDropDown) {
                subDropDown->group.clear();
                if (subDropDown->IsShown())
                    subDropDown->Dismiss();
            }
            SetToolTip(items[index].tip);
        }
    }
    paintNow();
}

void DropDown::mouseWheelMoved(wxMouseEvent &event)
{
    auto delta = event.GetWheelRotation();
    wxSize  size  = GetSize();
    wxPoint pt2   = offset + wxPoint{0, delta};
    if (pt2.y > 0)
        pt2.y = 0;
    else if (pt2.y + rowSize.y * int(count) < size.y)
        pt2.y = size.y - rowSize.y * int(count);
    if (pt2.y != offset.y) {
        offset = pt2;
    } else {
        return;
    }
    int hover = (event.GetPosition().y - offset.y) / rowSize.y;
    if (hover >= (int) count) hover = -1;
    if (subDropDown && !pressedDown) {
        if (subDropDown->IsShown()) subDropDown->Dismiss();
        subDropDown->group.clear();
        hover_item = -1;
        mouseMove(event);
        return;
    }
    if (hover != hover_item) {
        hover_item = hover;
        if (auto index = hoverIndex(); index >= 0)
            SetToolTip(items[index].tip);
    }
    paintNow();
}

// currently unused events
void DropDown::sendDropDownEvent()
{
    int index = hoverIndex();
    if (index < 0 || (items[index].style & DD_ITEM_STYLE_DISABLED))
        return;
    wxCommandEvent event(wxEVT_COMBOBOX, GetId());
    event.SetEventObject(this);
    event.SetInt(index);
    event.SetString(items[index].text);
    GetEventHandler()->ProcessEvent(event);
}

bool DropDown::ClickItem(int n)
{
    // A group's sublist picks through its main list, which the pick closes, as a release over the
    // sublist does.
    if (mainDropDown)
        return mainDropDown->ClickItem(n);
    if (n < 0 || n >= int(items.size()) || (items[n].style & (DD_ITEM_STYLE_DISABLED | DD_ITEM_STYLE_SPLIT_ITEM)))
        return false;
    if (subDropDown && subDropDown->IsShown())
        subDropDown->Dismiss();
    wxCommandEvent event(wxEVT_COMBOBOX, GetId());
    event.SetEventObject(this);
    event.SetInt(n);
    event.SetString(items[n].text);
    GetEventHandler()->ProcessEvent(event);
    DismissAndNotify();
    return true;
}

void DropDown::sendDropDownActionEvent(int index)
{
    if (index < 0 || index >= int(items.size()) || (items[index].style & DD_ITEM_STYLE_DISABLED))
        return;
    wxCommandEvent event(EVT_DROPDOWN_ITEM_ACTION, GetId());
    event.SetEventObject(this);
    event.SetInt(index);
    event.SetString(items[index].text);
    GetEventHandler()->ProcessEvent(event);
}

void DropDown::Dismiss()
{
    if (printer_popup_style) {
        // DismissAndNotify supplies OnDismiss exactly once to the normal ComboBox relay.
        if (printer_popup) printer_popup->hide_without_notify();
        return;
    }
    if (subDropDown && subDropDown->IsShown())
        return;
    PopupWindow::Dismiss();
}

bool DropDown::ShouldDismissOnTopWindowDeactivate()
{
    // On Wayland, mapping a chained xdg_popup with grab makes the parent
    // toplevel inactive, which would otherwise cascade-dismiss the whole
    // chain. Skip when our chain peer is shown.
    return !((mainDropDown && mainDropDown->IsShown()) ||
             (subDropDown  && subDropDown->IsShown()));
}

void DropDown::OnDismiss()
{
    if (mainDropDown) {

        const wxPoint& mouse_pos = wxGetMousePosition();
        if (!mainDropDown->GetScreenRect().Contains(mouse_pos))
            mainDropDown->DismissAndNotify();
        else
#ifdef __WIN32__
            SetActiveWindow(mainDropDown->GetHandle());
#else
            ;
#endif
        return;
    }
    if (subDropDown && subDropDown->IsShown())
        return;
    dismissTime = boost::posix_time::microsec_clock::universal_time();
    hover_item  = -1;
    wxCommandEvent e(EVT_DISMISS);
    GetEventHandler()->ProcessEvent(e);
}
