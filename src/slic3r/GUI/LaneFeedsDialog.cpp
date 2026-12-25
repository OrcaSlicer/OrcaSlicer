#include "LaneFeedsDialog.hpp"

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Utils.hpp"
#include "I18N.hpp"
#include "Widgets/Button.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/ConnectionLines.hpp"
#include "Widgets/DialogButtons.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "Widgets/StateHandler.hpp"
#include "Widgets/StaticBox.hpp"
#include "Widgets/TextInput.hpp"
#include "format.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"
#include "wxExtensions.hpp"

#include <wx/brush.h>
#include <wx/colour.h>
#include <wx/containr.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/defs.h>
#include <wx/display.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/peninfobase.h>
#include <wx/scrolwin.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/string.h>
#include <wx/textctrl.h>
#include <wx/toplevel.h>
#include <wx/types.h>
#include <wx/window.h>
#include <wx/wupdlock.h>

#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/split.hpp>

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

static const wxColour CANVAS_COLOR("#F1F1F1");
static const wxColour CARD_COLOR("#FFFFFF");
static const wxColour HOTEND_COLOR("#F8F8F8");
static const wxColour BORDER_COLOR("#CECECE");
static const wxColour ACCENT_COLOR("#009688");
static const wxColour TEXT_COLOR("#262E30");
static const wxColour DIMMED_TEXT_COLOR("#6B6A6A");

static wxString toolhead_name(int toolhead) { return wxString::Format("T%d", toolhead); }

// The name on a lane card, such as "T2:3" for hotend 3 of toolhead 2, which the lane list has as "2:3".
static wxString short_name(const LaneFeed &feed)
{
    return feed.position == 0 ? toolhead_name(feed.toolhead) : wxString::Format("T%d:%d", feed.toolhead, feed.position);
}

// A target's name in a dropdown or label, with toolhead as the text for its toolhead.
static wxString feed_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead, const wxString &toolhead)
{
    if (positions_of_toolhead[size_t(feed.toolhead - 1)] < 2)
        return toolhead;
    if (positions_of_toolhead.size() == 1)
        return feed.position == 0 ? _L("Any hotend") : format_wxstr(_L("Hotend %1%"), feed.position);
    if (feed.position == 0)
        // TRN %1% is a toolhead, such as "T1" or "Toolhead 1".
        return format_wxstr(_L("%1%, any hotend"), toolhead);
    // TRN %1% is a toolhead, such as "T1" or "Toolhead 1", and %2% the number of a hotend on it.
    return format_wxstr(_L("%1%, hotend %2%"), toolhead, feed.position);
}

static wxString full_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead)
{
    return feed_name(feed, positions_of_toolhead, format_wxstr(_L("Toolhead %1%"), feed.toolhead));
}

// Whether a lane can feed a target, where position 0 on either side is any hotend of the toolhead.
static bool can_feed(const LaneFeed &lane, const LaneFeed &target)
{
    return lane.toolhead == target.toolhead && (lane.position == 0 || target.position == 0 || lane.position == target.position);
}

// A card that can't be focused, so that the Tab key moves between the controls on it.
class CardBox : public wxNavigationEnabled<StaticBox>
{
public:
    explicit CardBox(wxWindow *parent)
    {
        Create(parent);
        m_container.DisableSelfFocus();
    }
};

LaneFeedsModel::LaneFeedsModel(std::string text, std::vector<int> positions_of_toolhead, std::vector<LaneFeed> default_lanes)
    : m_positions(std::move(positions_of_toolhead)), m_default_lanes(std::move(default_lanes)), m_original_text(text)
{
    read(std::move(text), Source::Unreadable);
}

void LaneFeedsModel::read(std::string text, Source source_if_invalid)
{
    m_text = std::move(text);
    if (m_text.find_first_not_of(" \t\r\n") == std::string::npos) {
        m_source = Source::Default;
        m_lanes  = m_default_lanes;
        return;
    }
    m_lanes  = parse_lane_feed_list(m_text, m_positions);
    m_source = m_lanes.empty() ? source_if_invalid : Source::List;
    if (m_source != Source::Invalid)
        return;
    std::vector<std::string> texts;
    boost::split(texts, m_text, boost::is_any_of(","));
    texts.resize(std::min(texts.size(), MAXIMUM_EXTRUDER_NUMBER));
    for (const std::string &entry : texts) {
        const std::vector<LaneFeed> lane = parse_lane_feed_list(entry, m_positions);
        m_lanes.push_back(lane.empty() ? LaneFeed() : lane.front());
    }
}

std::vector<std::string> LaneFeedsModel::entries() const
{
    std::vector<std::string> texts;
    boost::split(texts, m_text, boost::is_any_of(","));
    texts.resize(m_lanes.size());
    for (size_t i = 0; i < m_lanes.size(); ++i)
        if (m_lanes[i].toolhead > 0)
            texts[i] = lane_feed_list_text({m_lanes[i]});
    return texts;
}

void LaneFeedsModel::write(const std::vector<std::string> &entries) { read(boost::join(entries, ","), Source::Invalid); }

bool LaneFeedsModel::can_add() const { return m_lanes.size() < MAXIMUM_EXTRUDER_NUMBER; }

void LaneFeedsModel::add()
{
    if (!can_add())
        return;
    LaneFeed lane;
    lane.toolhead = 1;
    std::vector<std::string> texts = entries();
    texts.push_back(lane_feed_list_text({lane}));
    write(texts);
}

void LaneFeedsModel::remove(size_t lane)
{
    if (lane >= m_lanes.size())
        return;
    if (m_lanes.size() == 1) {
        reset();
        return;
    }
    std::vector<std::string> texts = entries();
    texts.erase(texts.begin() + lane);
    write(texts);
}

void LaneFeedsModel::set(size_t lane, const LaneFeed &feed)
{
    if (lane >= m_lanes.size() || m_lanes[lane] == feed)
        return;
    std::vector<std::string> texts = entries();
    texts[lane] = lane_feed_list_text({feed});
    write(texts);
}

void LaneFeedsModel::reset() { read({}, Source::Default); }

void LaneFeedsModel::set_text(const std::string &text)
{
    if (text != m_original_text && text.find_first_not_of(" \t\r\n") == std::string::npos)
        reset();
    else
        read(text, text == m_original_text ? Source::Unreadable : Source::Invalid);
}

std::string lane_numbers_text(const std::vector<int> &lanes)
{
    std::string text;
    for (size_t first = 0, last = 0; first < lanes.size(); first = last + 1) {
        for (last = first; last + 1 < lanes.size() && lanes[last + 1] == lanes[last] + 1;)
            ++last;
        // Two lanes read better as "2, 3" than as "2-3".
        if (last == first + 1)
            last = first;
        if (!text.empty())
            text += ", ";
        text += std::to_string(lanes[first]);
        if (last > first)
            text += '-' + std::to_string(lanes[last]);
    }
    return text;
}

wxString lane_feeds_summary(const std::string &text, const std::vector<int> &positions_of_toolhead)
{
    const LaneFeedsModel model(text, positions_of_toolhead, {});
    if (model.source() == LaneFeedsModel::Source::Default)
        return _L("Default");
    if (model.source() == LaneFeedsModel::Source::Unreadable)
        return _L("Can't be read");

    const int      lane_count = int(model.lanes().size());
    const wxString lanes      = format_wxstr(_L_PLURAL("%1% lane", "%1% lanes", lane_count), lane_count);
    wxString       targets;
    if (positions_of_toolhead.size() == 1) {
        std::set<int> hotends;
        for (const LaneFeed &lane : model.lanes())
            hotends.insert(lane.position);
        const int count = hotends.count(0) != 0 ? positions_of_toolhead.front() : int(hotends.size());
        targets         = format_wxstr(_L_PLURAL("%1% hotend", "%1% hotends", count), count);
    } else {
        std::set<int> toolheads;
        for (const LaneFeed &lane : model.lanes())
            toolheads.insert(lane.toolhead);
        const int count = int(toolheads.size());
        targets         = format_wxstr(_L_PLURAL("%1% toolhead", "%1% toolheads", count), count);
    }
    // TRN A list of two counts, such as "5 lanes, 3 toolheads".
    return format_wxstr(_L("%1%, %2%"), lanes, targets);
}

static std::vector<int> lanes_of_target(const std::vector<LaneFeed> &lanes, const LaneFeed &target)
{
    std::vector<int> numbers;
    for (size_t i = 0; i < lanes.size(); ++i)
        if (can_feed(lanes[i], target))
            numbers.push_back(int(i) + 1);
    return numbers;
}

wxString lane_selection_text(const LaneFeedsModel &model, int lane, const LaneFeed &target)
{
    const std::vector<int>      &positions = model.positions_of_toolhead();
    const std::vector<LaneFeed> &lanes     = model.lanes();
    if (lane >= 0 && size_t(lane) < lanes.size()) {
        const LaneFeed &feed = lanes[size_t(lane)];
        if (feed.toolhead == 0)
            return format_wxstr(_L("Lane %1% can't be read"), lane + 1);
        // TRN %1% is a lane number and %2% what the lane feeds, such as "Toolhead 1".
        return format_wxstr(_L("Lane %1% → %2%"), lane + 1, full_name(feed, positions));
    }
    if (target.toolhead == 0)
        return {};
    // A selected rack stands for all its hotends, including the ones a lane names.
    const wxString         name    = target.position == 0 ? format_wxstr(_L("Toolhead %1%"), target.toolhead) : full_name(target, positions);
    const std::vector<int> numbers = lanes_of_target(lanes, target);
    const int              count   = int(numbers.size());
    if (count == 0)
        // TRN %1% is a toolhead or hotend, such as "Toolhead 1".
        return format_wxstr(_L("%1% → no lanes"), name);
    // TRN %1% is a toolhead or hotend, such as "Toolhead 1", %2% a count and %3% the lane numbers, such as "1-4, 7".
    return format_wxstr(_L_PLURAL("%1% → %2% lane (%3%)", "%1% → %2% lanes (%3%)", count), name, count, lane_numbers_text(numbers));
}

LaneFeedsDialog::LaneFeedsDialog(wxWindow *parent, LaneFeedsModel model)
    : DPIDialog(parent, wxID_ANY, _L("Toolhead each lane feeds"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER)
    , m_model(std::move(model))
{
    SetBackgroundColour(*wxWHITE);
    SetFont(Label::Body_14);

    const std::vector<int> &positions = m_model.positions_of_toolhead();
    for (size_t i = 0; i < positions.size(); ++i)
        for (int position = 0; position <= (positions[i] > 1 ? positions[i] : 0); ++position) {
            LaneFeed feed;
            feed.toolhead = int(i) + 1;
            feed.position = position;
            m_choices.push_back(feed);
        }

    auto *sizer  = new wxBoxSizer(wxVERTICAL);
    auto *header = new wxPanel(this);
    header->SetBackgroundColour(CANVAS_COLOR);
    auto *header_row = new wxBoxSizer(wxHORIZONTAL);
    m_add            = new Button(header, _L("Add lane"));
    m_add->SetStyle(ButtonStyle::Confirm, ButtonType::Choice);
    m_add->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        m_model.add();
        update_lanes();
        // Selects the new lane and scrolls to its card.
        m_lane_cards.back().feed->SetFocus();
    });
    m_selection = new Label(header, Label::Body_13, wxString(), wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END);
    // Keeps a long text from widening the dialog.
    m_selection->SetMinSize(wxSize(FromDIP(40), m_selection->GetTextExtent("0").y));
    header_row->Add(new Label(header, Label::Head_14, _L("Lanes")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(14));
    header_row->Add(m_selection, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(12));
    header_row->Add(m_add, 0, wxALL, FromDIP(8));
    header->SetSizer(header_row);
    sizer->Add(header, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    m_scroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxHSCROLL | wxVSCROLL | wxTAB_TRAVERSAL);
    m_scroll->SetBackgroundColour(CANVAS_COLOR);
    m_scroll->SetScrollRate(FromDIP(10), FromDIP(10));
    sizer->Add(m_scroll, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));

    auto *text_row   = new wxBoxSizer(wxHORIZONTAL);
    auto *text_label = new Label(this, Label::Body_14, _L("Lane list"));
    m_text_input     = new ::TextInput(this, wxString(), wxString(), wxString(), wxDefaultPosition, wxSize(-1, FromDIP(26)));
    m_text_input->GetTextCtrl()->SetHint(_L("Default"));
    m_text_input->Bind(wxEVT_TEXT, [this](wxCommandEvent &) { on_text_typed(); });
    m_text_input->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent &) {
        if (m_ok->IsEnabled())
            EndModal(wxID_OK);
    });
    text_row->Add(text_label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
    text_row->Add(m_text_input, 1, wxALIGN_CENTER_VERTICAL);
    sizer->Add(text_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    auto *hint_row = new wxBoxSizer(wxHORIZONTAL);
    m_hint_warning = new wxStaticBitmap(this, wxID_ANY, create_scaled_bitmap("obj_warning", this, 16));
    m_hint         = new Label(this, Label::Body_13);
    m_hint->SetForegroundColour(DIMMED_TEXT_COLOR);
    hint_row->Add(m_hint_warning, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    hint_row->Add(m_hint, 1, wxALIGN_CENTER_VERTICAL);
    sizer->Add(hint_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

    auto *buttons = new DialogButtons(this, {"Reset", "OK", "Cancel"}, "", 1 /*left_aligned*/);
    m_ok          = buttons->GetOK();
    buttons->GetButtonFromIndex(0)->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) {
        m_model.reset();
        m_selected_lane = -1;
        update_lanes();
    });
    m_ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_OK); });
    buttons->GetCANCEL()->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_CANCEL); });
    sizer->Add(buttons, 0, wxEXPAND);

    build_canvas();
    update_lanes();
    SetSizer(sizer);
    Bind(wxEVT_SIZE, [this](wxSizeEvent &event) {
        wrap_hint(GetClientSize().x - FromDIP(24));
        event.Skip();
    });
    fit_to_content();
    CenterOnParent();
    wxGetApp().UpdateDlgDarkUI(this);
    // Focus on a dropdown would select its lane.
    m_ok->SetFocus();
}

void LaneFeedsDialog::on_dpi_changed(const wxRect &)
{
    // Rescale() fits the field to the current height of its text control.
    wxTextCtrl *text = m_text_input->GetTextCtrl();
    text->SetSize(wxSize(-1, text->GetMinSize().y));
    m_text_input->Rescale();
    m_text_input->SetMinSize(wxSize(-1, FromDIP(26)));
    m_hint_warning->SetBitmap(create_scaled_bitmap("obj_warning", this, 16));
    m_add->Rescale();
    m_selection->SetMinSize(wxSize(FromDIP(40), m_selection->GetTextExtent("0").y));
    build_canvas();
    wxGetApp().UpdateDarkUIWin(m_scroll);
    m_scroll->SetScrollRate(FromDIP(10), FromDIP(10));
    m_card_area   = wxSize();
    m_fitted_size = GetClientSize();
    fit_to_content();
    Refresh();
}

void LaneFeedsDialog::on_sys_color_changed()
{
    build_canvas();
    fit_to_content();
    wxGetApp().UpdateDlgDarkUI(this);
    Refresh();
}

bool LaneFeedsDialog::has_rack() const
{
    const std::vector<int> &positions = m_model.positions_of_toolhead();
    return std::any_of(positions.begin(), positions.end(), [](int count) { return count > 1; });
}

wxString LaneFeedsDialog::choice_name(const LaneFeed &feed) const
{
    return feed_name(feed, m_model.positions_of_toolhead(), toolhead_name(feed.toolhead));
}

void LaneFeedsDialog::build_canvas()
{
    m_scroll->DestroyChildren();
    m_lane_cards.clear();
    m_target_cards.clear();
    m_racks.clear();

    m_canvas = new wxPanel(m_scroll);
    m_canvas->SetBackgroundColour(CANVAS_COLOR);
    m_canvas->SetBackgroundStyle(wxBG_STYLE_PAINT);
    m_canvas->Bind(wxEVT_PAINT, &LaneFeedsDialog::paint_canvas, this);
    m_canvas->Bind(wxEVT_SIZE, [this](wxSizeEvent &event) {
        m_canvas->Refresh();
        event.Skip();
    });
    m_canvas->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &event) {
        LaneFeed target;
        for (const Rack &rack : m_racks)
            if (wxRect(rack.area->GetPosition(), rack.area->GetSize()).Contains(event.GetPosition()))
                target.toolhead = rack.toolhead;
        select_target(target);
        event.Skip();
    });

    int text_width = 0;
    m_canvas->SetFont(Label::Body_12);
    for (const LaneFeed &feed : m_choices)
        text_width = std::max(text_width, m_canvas->GetTextExtent(short_name(feed)).x);
    m_canvas->SetFont(Label::Head_13);
    const int number_width = m_canvas->GetTextExtent(wxString::Format("%d", int(MAXIMUM_EXTRUDER_NUMBER))).x;
    m_card_width           = std::max(text_width + FromDIP(48), number_width + FromDIP(40));

    auto *root = new wxBoxSizer(wxVERTICAL);
    m_lane_row = new wxBoxSizer(wxHORIZONTAL);
    m_warning  = new wxStaticBitmap(m_canvas, wxID_ANY, create_scaled_bitmap("obj_warning", m_canvas, 16));
    m_message  = new Label(m_canvas, Label::Body_13);

    m_lane_row->AddStretchSpacer();
    m_lane_row->Add(m_warning, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_lane_row->Add(m_message, 0, wxALIGN_CENTER_VERTICAL);
    m_lane_row->AddStretchSpacer();
    root->Add(m_lane_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(14));

    root->AddStretchSpacer();
    m_line_room = root->AddSpacer(0);

    auto *toolheads = new wxBoxSizer(wxHORIZONTAL);
    build_toolheads(toolheads);
    root->Add(toolheads, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(14));
    m_canvas->SetSizer(root);

    auto *scroll_sizer = new wxBoxSizer(wxVERTICAL);
    scroll_sizer->Add(m_canvas, 1, wxEXPAND);
    m_scroll->SetSizer(scroll_sizer);

    update_cards();
}

void LaneFeedsDialog::build_toolheads(wxBoxSizer *row)
{
    const std::vector<int> &positions = m_model.positions_of_toolhead();
    const auto select_on_click = [this](wxWindow *window, const LaneFeed &feed) {
        window->Bind(wxEVT_LEFT_DOWN, [this, feed](wxMouseEvent &event) {
            select_target(feed);
            event.Skip();
        });
    };
    const auto add_card = [this, select_on_click](wxBoxSizer *cards, const LaneFeed &feed, const wxString &name, bool in_rack) {
        TargetCard card;
        card.feed = feed;
        card.box  = new CardBox(m_canvas);
        card.box->SetBackgroundColor(StateColor(in_rack ? HOTEND_COLOR : CARD_COLOR));
        card.box->SetCornerRadius(FromDIP(6));
        if (in_rack)
            card.box->SetBackgroundColour(CARD_COLOR); // what shows outside the rounded corners

        auto *sizer = new wxBoxSizer(wxVERTICAL);
        sizer->AddSpacer(FromDIP(8));
        if (!in_rack) {
            auto *icon = new wxStaticBitmap(card.box, wxID_ANY, create_scaled_bitmap("single_nozzle_n", card.box, 40));
            icon->SetBackgroundColour(CARD_COLOR);
            sizer->Add(icon, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, FromDIP(4));
        }
        sizer->Add(new Label(card.box, Label::Head_13, name), 0, wxALIGN_CENTER_HORIZONTAL);
        int width = m_card_width;
        if (in_rack) {
            auto *caption = new Label(card.box, Label::Body_12, _L("Hotend"));
            sizer->Add(caption, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP(2));
            width = std::max(width, caption->GetBestSize().x + FromDIP(12));
        }
        card.lanes = new Label(card.box, Label::Body_12, wxString(), wxALIGN_CENTRE_HORIZONTAL | wxST_NO_AUTORESIZE);
        card.lanes->SetForegroundColour(DIMMED_TEXT_COLOR);
        card.lanes->SetMinSize(wxSize(width - FromDIP(5), card.lanes->GetTextExtent("0").y));
        sizer->Add(card.lanes, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP | wxBOTTOM, FromDIP(4));
        sizer->AddSpacer(FromDIP(4));
        card.box->SetSizer(sizer);
        card.box->SetMinSize(wxSize(width, sizer->GetMinSize().y));
        select_on_click(card.box, feed);
        for (wxWindow *child : card.box->GetChildren())
            select_on_click(child, feed);
        cards->Add(card.box, 0, wxLEFT | wxRIGHT, FromDIP(4));
        m_target_cards.push_back(card);
    };

    for (size_t i = 0; i < positions.size(); ++i) {
        LaneFeed feed;
        feed.toolhead       = int(i) + 1;
        const wxString name = toolhead_name(feed.toolhead);
        if (positions[i] < 2) {
            add_card(row, feed, name, false);
            continue;
        }
        // The canvas paints the rack's box, so that lines can go through it to a hotend.
        Rack rack;
        rack.toolhead = feed.toolhead;
        rack.area     = new wxBoxSizer(wxVERTICAL);
        auto *hotends = new wxBoxSizer(wxHORIZONTAL);
        for (feed.position = 1; feed.position <= positions[i]; ++feed.position)
            add_card(hotends, feed, wxString::Format("%d", feed.position), true);
        rack.area->Add(hotends, 0, wxALL, FromDIP(12));
        auto *title  = new wxBoxSizer(wxHORIZONTAL);
        auto *icon   = new wxStaticBitmap(m_canvas, wxID_ANY, create_scaled_bitmap("single_nozzle_n", m_canvas, 24));
        auto *label  = new Label(m_canvas, Label::Head_13, name);
        icon->SetBackgroundColour(CARD_COLOR);
        label->SetBackgroundColour(CARD_COLOR);
        feed.position = 0;
        select_on_click(icon, feed);
        select_on_click(label, feed);
        title->Add(icon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
        title->Add(label, 0, wxALIGN_CENTER_VERTICAL);
        rack.area->Add(title, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
        row->Add(rack.area, 0, wxLEFT | wxRIGHT, FromDIP(4));
        m_racks.push_back(rack);
    }
}

void LaneFeedsDialog::add_lane_card()
{
    const size_t lane = m_lane_cards.size();
    LaneCard     card;
    card.box = new CardBox(m_canvas);
    card.box->SetBackgroundColor(StateColor(CARD_COLOR));
    card.box->SetCornerRadius(FromDIP(6));
    card.title   = new Label(card.box, Label::Head_13, wxString::Format("%d", int(lane) + 1));
    card.title->SetToolTip(format_wxstr(_L("Lane %1%"), lane + 1));
    card.warning = new wxStaticBitmap(card.box, wxID_ANY, create_scaled_bitmap("obj_warning", card.box, 16));
    card.warning->SetBackgroundColour(CARD_COLOR);
    card.warning->SetToolTip(_L("The entry for this lane can't be read."));
    card.remove  = new Button(card.box, wxString(), "im_text_search_close", 0, 12);
    card.remove->SetStyle(ButtonStyle::Regular, ButtonType::Icon);
    card.remove->SetPaddingSize(FromDIP(wxSize(3, 3)));
    card.remove->SetMinSize(FromDIP(wxSize(20, 20)));
    card.remove->SetBackgroundColor(StateColor(std::make_pair(wxColour("#D4D4D4"), int(StateColor::Hovered)),
                                               std::make_pair(CARD_COLOR, int(StateColor::Normal))));
    card.remove->SetBorderColor(StateColor(std::make_pair(ACCENT_COLOR, int(StateColor::Focused)),
                                           std::make_pair(CARD_COLOR, int(StateColor::Normal))));
    card.remove->SetToolTip(format_wxstr(_L("Remove lane %1%"), lane + 1));
    card.feed = new ::ComboBox(card.box, wxID_ANY, wxString(), wxDefaultPosition, FromDIP(wxSize(40, 26)), 0, nullptr, wxCB_READONLY);
    card.feed->SetFont(Label::Body_12);
    // The Tab key reaches the dropdown first, which scrolls to its card.
    card.feed->MoveBeforeInTabOrder(card.remove);
    card.feed->GetDropDown().SetUseContentWidth(true);
    for (const LaneFeed &feed : m_choices)
        card.feed->Append(choice_name(feed));

    auto *title = new wxBoxSizer(wxHORIZONTAL);
    title->Add(card.title, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(4));
    title->Add(card.remove, 0, wxALIGN_CENTER_VERTICAL);
    auto *feed_row = new wxBoxSizer(wxHORIZONTAL);
    feed_row->Add(card.warning, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
    feed_row->Add(card.feed, 1);
    auto *sizer = new wxBoxSizer(wxVERTICAL);
    sizer->Add(title, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(6));
    sizer->Add(feed_row, 0, wxEXPAND | wxALL, FromDIP(6));
    card.box->SetSizer(sizer);
    card.box->SetMinSize(wxSize(m_card_width, sizer->GetMinSize().y));

    // update_lanes() can destroy the card of the control that sent the event.
    card.remove->Bind(wxEVT_BUTTON, [this, lane](wxCommandEvent &) {
        CallAfter([this, lane] {
            m_model.remove(lane);
            m_selected_lane = -1;
            update_lanes();
        });
    });
    card.feed->Bind(wxEVT_COMBOBOX, [this, lane](wxCommandEvent &event) {
        CallAfter([this, lane, feed = m_choices[size_t(event.GetSelection())]] {
            m_model.set(lane, feed);
            select_lane(int(lane));
            update_lanes();
        });
    });
    card.feed->Bind(wxEVT_SET_FOCUS, [this, lane](wxFocusEvent &event) {
        select_lane(int(lane));
        scroll_to_lane(lane);
        event.Skip();
    });
    for (wxWindow *window : {static_cast<wxWindow *>(card.box), static_cast<wxWindow *>(card.title), static_cast<wxWindow *>(card.feed)})
        window->Bind(wxEVT_LEFT_DOWN, [this, lane](wxMouseEvent &event) {
            select_lane(int(lane));
            event.Skip();
        });

    m_lane_row->Insert(m_lane_row->GetItemCount() - 1, card.box, 0, wxLEFT | wxRIGHT, FromDIP(4));
    m_lane_cards.push_back(card);
    wxGetApp().UpdateDarkUIWin(card.box);
}

void LaneFeedsDialog::select_lane(int lane)
{
    if (m_selected_lane == lane && m_selected_target.toolhead == 0)
        return;
    m_selected_lane   = lane;
    m_selected_target = LaneFeed();
    update_selection();
}

void LaneFeedsDialog::select_target(const LaneFeed &target)
{
    m_selected_lane   = -1;
    m_selected_target = target;
    update_selection();
}

LaneFeed LaneFeedsDialog::selected_feed() const
{
    const std::vector<LaneFeed> &lanes = m_model.lanes();
    return m_selected_lane >= 0 && size_t(m_selected_lane) < lanes.size() ? lanes[size_t(m_selected_lane)] : m_selected_target;
}

bool LaneFeedsDialog::is_selected(size_t lane) const
{
    return m_selected_target.toolhead > 0 ? can_feed(m_model.lanes()[lane], m_selected_target) : int(lane) == m_selected_lane;
}

// wxScrolledWindow doesn't scroll to a focused window on a child panel, such as a lane card's dropdown.
void LaneFeedsDialog::scroll_to_lane(size_t lane)
{
    const wxRect card  = m_lane_cards[lane].box->GetRect();
    const int    left  = m_scroll->CalcUnscrolledPosition(wxPoint(0, 0)).x;
    const int    width = m_scroll->GetClientSize().x;
    const int    step  = FromDIP(10);
    if (card.x < left)
        m_scroll->Scroll(card.x / step, wxDefaultCoord);
    else if (card.x + card.width > left + width)
        m_scroll->Scroll((card.x + card.width - width + step - 1) / step, wxDefaultCoord);
}

void LaneFeedsDialog::update_lanes()
{
    wxWindowUpdateLocker lock(this);
    // ChangeValue() moves the cursor of a user who is typing.
    if (into_u8(m_text_input->GetTextCtrl()->GetValue()) != m_model.text())
        m_text_input->GetTextCtrl()->ChangeValue(from_u8(m_model.text()));
    update_hint();
    update_cards();
    if (fit_to_content() && IsShown())
        CenterOnParent();
}

void LaneFeedsDialog::update_cards()
{
    const std::vector<LaneFeed> &lanes      = m_model.lanes();
    const LaneFeedsModel::Source source     = m_model.source();
    const bool                   is_default = source == LaneFeedsModel::Source::Default;

    while (m_lane_cards.size() < lanes.size())
        add_lane_card();
    while (m_lane_cards.size() > lanes.size()) {
        m_lane_cards.back().box->Destroy();
        m_lane_cards.pop_back();
    }

    for (size_t i = 0; i < lanes.size(); ++i) {
        const auto choice = std::find(m_choices.begin(), m_choices.end(), lanes[i]);
        const bool can_be_read = choice != m_choices.end();
        m_lane_cards[i].feed->SetSelection(can_be_read ? int(std::distance(m_choices.begin(), choice)) : -1);
        if (can_be_read) {
            m_lane_cards[i].feed->SetTextLabel(short_name(lanes[i]));
            m_lane_cards[i].feed->SetToolTip(full_name(lanes[i], m_model.positions_of_toolhead()));
        } else
            m_lane_cards[i].feed->UnsetToolTip();
        m_lane_cards[i].warning->Show(!can_be_read);
        m_lane_cards[i].box->Layout();
        m_lane_cards[i].box->SetBorderStyle(is_default ? wxPENSTYLE_SHORT_DASH : wxPENSTYLE_SOLID);
        m_lane_cards[i].title->SetForegroundColour(StateColor::darkModeColorFor(TEXT_COLOR));
        m_lane_cards[i].title->Refresh();
    }

    for (const TargetCard &card : m_target_cards) {
        const std::vector<int> numbers = lanes_of_target(lanes, card.feed);
        const int              count   = int(numbers.size());
        card.lanes->SetLabel(lanes.empty() ? wxString() : wxString::Format("%d", count));
        if (numbers.empty())
            card.lanes->UnsetToolTip();
        else
            // TRN %1% is a list of lane numbers, such as "1-4, 7".
            card.lanes->SetToolTip(format_wxstr(_L_PLURAL("Lane %1%", "Lanes %1%", count), lane_numbers_text(numbers)));
    }

    m_line_room->AssignSpacer(0, FromDIP(std::clamp(24 + 10 * int(lanes.size()), 96, 360)));

    const bool one_toolhead = m_model.positions_of_toolhead().size() == 1;
    wxString   message;
    if (source == LaneFeedsModel::Source::Unreadable)
        message = format_wxstr(_L("The saved list can't be read: %1%"), wxControl::EscapeMnemonics(from_u8(m_model.text())));
    else if (lanes.empty())
        message = one_toolhead ? _L("No lanes are listed. The filament grouping picks the hotend for each filament.") :
                                 _L("No lanes are listed. The filament grouping picks the toolhead for each filament.");
    m_message->SetLabel(message);
    m_message->Wrap(FromDIP(420));
    m_message->Show(!message.empty());
    m_warning->Show(source == LaneFeedsModel::Source::Unreadable);
    m_add->Enable(m_model.can_add());

    update_selection();
}

void LaneFeedsDialog::on_text_typed()
{
    m_model.set_text(into_u8(m_text_input->GetTextCtrl()->GetValue()));
    m_selected_lane = -1;
    update_lanes();
}

void LaneFeedsDialog::update_hint()
{
    const LaneFeedsModel::Source source = m_model.source();
    wxString                     hint;
    if (source == LaneFeedsModel::Source::Invalid) {
        const std::vector<LaneFeed> examples(m_choices.begin(), m_choices.begin() + std::min<size_t>(m_choices.size(), 3));
        // TRN %1% is an example of a list, such as "1,2,3".
        hint = format_wxstr(_L("This list can't be read. For each lane, enter what it feeds, separated by commas, such as %1%."),
                            lane_feed_list_text(examples));
    } else if (source == LaneFeedsModel::Source::Unreadable)
        hint = _L("Correct the lane list, or add a lane to start a new one. The saved list stays as it is until you make a change and click OK.");
    else if (source == LaneFeedsModel::Source::Default)
        hint = m_model.lanes().empty() ? _L("This is the default. Add a lane to set your own list.") :
                                         _L("This is the default. Change or add a lane to set your own list.");
    else if (m_model.positions_of_toolhead().size() == 1)
        hint = _L("Pick the hotend each lane feeds, or Any hotend for a lane that can feed all of them.");
    else
        hint = _L("Pick the toolhead each lane feeds. Filament 1 prints from lane 1, filament 2 from lane 2 and so on.");
    m_hint->SetLabel(hint);
    // The end of a wxWindowUpdateLocker doesn't repaint the dialog, where the hint moves aside for the icon.
    if (m_hint_warning->Show(source == LaneFeedsModel::Source::Invalid))
        Refresh();
    m_ok->Enable(source != LaneFeedsModel::Source::Invalid);
}

void LaneFeedsDialog::update_selection()
{
    for (size_t i = 0; i < m_lane_cards.size(); ++i) {
        const bool selected = is_selected(i);
        m_lane_cards[i].box->SetBorderWidth(FromDIP(selected ? 2 : 1));
        m_lane_cards[i].box->SetBorderColor(StateColor(selected ? ACCENT_COLOR : BORDER_COLOR));
    }
    for (const TargetCard &card : m_target_cards) {
        const bool selected = selected_feed() == card.feed;
        card.box->SetBorderWidth(FromDIP(selected ? 2 : 1));
        card.box->SetBorderColor(StateColor(selected ? ACCENT_COLOR : BORDER_COLOR));
    }
    const wxString selection = lane_selection_text(m_model, m_selected_lane, m_selected_target);
    m_selection->SetLabel(selection);
    if (selection.empty())
        m_selection->UnsetToolTip();
    else
        m_selection->SetToolTip(selection);
    m_canvas->Refresh();
}

bool LaneFeedsDialog::fit_to_content()
{
    if (GetSizer() == nullptr)
        return false;
    const wxRect screen  = wxDisplay(IsShown() ? static_cast<wxWindow *>(this) : GetParent()).GetClientArea();
    const wxSize content = m_canvas->GetSizer()->GetMinSize();
    const wxSize most(screen.width * 9 / 10, screen.height * 9 / 10 - FromDIP(240));
    wxSize       size = content;
    if (content.x > most.x)
        size.y += wxSystemSettings::GetMetric(wxSYS_HSCROLL_Y, this);
    size.IncTo(FromDIP(wxSize(880, 360)));
    size.DecTo(most);
    // The card area never shrinks, so the buttons stay in place while lanes are removed.
    size.IncTo(m_card_area);
    const bool   is_fitted = !IsShown() || GetClientSize() == m_fitted_size;
    const bool   grows     = is_fitted && size != m_card_area;
    const wxSize old_size  = GetSize();
    m_card_area            = size;

    // SetSizeHints() would keep the user from making the dialog smaller than its content, which can scroll.
    const wxSize least = FromDIP(wxSize(480, 240));
    m_scroll->SetMinSize(least);
    wrap_hint(least.x);
    SetMinSize(GetSizer()->ComputeFittingWindowSize(this));
    if (is_fitted) {
        m_scroll->SetMinSize(size);
        wrap_hint(size.x);
        SetClientSize(GetSizer()->ComputeFittingClientSize(this));
        m_fitted_size = GetClientSize();
        m_scroll->SetMinSize(least);
    }
    wrap_hint(GetClientSize().x - FromDIP(24));
    Layout();
    m_scroll->FitInside();
    m_scroll->Layout();
    m_canvas->Layout();
    // The end of a wxWindowUpdateLocker repaints a dialog's children, not the dialog.
    if (GetSize() != old_size)
        Refresh();
    return grows;
}

void LaneFeedsDialog::wrap_hint(int width)
{
    m_hint->Wrap(width - (m_hint_warning->IsShown() ? m_hint_warning->GetBestSize().x + FromDIP(8) : 0));
}

void LaneFeedsDialog::paint_canvas(wxPaintEvent &)
{
    wxAutoBufferedPaintDC paint_dc(m_canvas);
    paint_dc.SetBackground(wxBrush(StateColor::darkModeColorFor(CANVAS_COLOR)));
    paint_dc.Clear();
    wxGCDC dc(paint_dc);

    const std::vector<LaneFeed> &lanes = m_model.lanes();

    for (const Rack &rack : m_racks) {
        LaneFeed any_hotend;
        any_hotend.toolhead = rack.toolhead;
        const bool selected = selected_feed() == any_hotend;
        dc.SetBrush(wxBrush(StateColor::darkModeColorFor(CARD_COLOR)));
        dc.SetPen(wxPen(StateColor::darkModeColorFor(selected ? ACCENT_COLOR : BORDER_COLOR), FromDIP(selected ? 2 : 1)));
        dc.DrawRoundedRectangle(wxRect(rack.area->GetPosition(), rack.area->GetSize()), FromDIP(6));
    }
    if (m_lane_cards.empty() || m_lane_cards.size() != lanes.size())
        return;

    const bool     is_default = m_model.source() == LaneFeedsModel::Source::Default;
    const wxColour line_color = wxGetApp().dark_mode() ? wxColour(137, 141, 152) : wxColour(166, 171, 175);
    const int      inset      = FromDIP(8);
    int            top        = 0;
    int            bottom     = m_canvas->GetSize().y;

    std::vector<ConnectionLine> lines;
    for (size_t i = 0; i < lanes.size(); ++i) {
        if (lanes[i].toolhead == 0)
            continue;
        const wxRect lane = m_lane_cards[i].box->GetRect();
        wxRect       target;
        for (const TargetCard &card : m_target_cards)
            if (card.feed == lanes[i])
                target = card.box->GetRect();
        for (const Rack &rack : m_racks)
            if (rack.toolhead == lanes[i].toolhead) {
                const wxRect area(rack.area->GetPosition(), rack.area->GetSize());
                bottom = std::min(bottom, area.y);
                if (lanes[i].position == 0)
                    target = area;
            }
        top    = std::max(top, lane.y + lane.height);
        bottom = std::min(bottom, target.y);

        ConnectionLine line;
        line.source_x     = lane.x + lane.width / 2;
        line.target_id    = int(std::distance(m_choices.begin(), std::find(m_choices.begin(), m_choices.end(), lanes[i])));
        line.target_left  = target.x + inset;
        line.target_right = target.x + target.width - inset;
        line.target_y     = target.y;
        line.color        = is_selected(i) ? ACCENT_COLOR : line_color;
        line.width        = FromDIP(is_selected(i) || lanes[i] == selected_feed() ? 4 : 2);
        line.dashed       = is_default;
        line.in_front     = is_selected(i);
        lines.push_back(line);
    }
    draw_connection_lines(dc, lines, top, bottom, FromDIP(12));
}

}} // namespace Slic3r::GUI
