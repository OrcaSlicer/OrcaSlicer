#pragma once

#include "GUI_Utils.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <wx/gdicmn.h>
#include <wx/string.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

class Button;
class ComboBox;
class Label;
class StaticBox;
class TextInput;
class wxBoxSizer;
class wxPaintEvent;
class wxPanel;
class wxRect;
class wxScrolledWindow;
class wxSizerItem;
class wxStaticBitmap;
class wxWindow;

namespace Slic3r { namespace GUI {

// The lanes a lane_feeds text gives, and the text after the user edits them.
class LaneFeedsModel
{
public:
    enum class Source {
        Default,    // the text is empty, and the lanes are the ones an empty text stands for
        List,       // the lanes are the text's
        Unreadable, // the original text is no valid list, so there are no lanes
        Invalid,    // the typed text is no valid list, and a lane whose entry can't be read has toolhead 0
    };

    LaneFeedsModel(std::string text, std::vector<int> positions_of_toolhead, std::vector<LaneFeed> default_lanes);

    const std::vector<LaneFeed> &lanes() const { return m_lanes; }
    const std::vector<int>      &positions_of_toolhead() const { return m_positions; }
    Source                       source() const { return m_source; }
    // The text as it was read or typed, until an edit changes a lane.
    const std::string           &text() const { return m_text; }

    bool can_add() const;
    // Adds a lane that feeds toolhead 1.
    void add();
    // Removing the last lane does the same as reset().
    void remove(size_t lane);
    void set(size_t lane, const LaneFeed &feed);
    void reset();
    void set_text(const std::string &text);

private:
    void read(std::string text, Source source_if_invalid);
    // The text of each lane.
    std::vector<std::string> entries() const;
    void write(const std::vector<std::string> &entries);

    std::vector<int>      m_positions;
    std::vector<LaneFeed> m_default_lanes;
    std::string           m_original_text;
    std::string           m_text;
    std::vector<LaneFeed> m_lanes;
    Source                m_source{Source::Default};
};

// Lane numbers for a label, such as "1-4, 7" for 1, 2, 3, 4 and 7.
std::string lane_numbers_text(const std::vector<int> &lanes);

// A short description of a lane_feeds text, such as "5 lanes, 3 toolheads".
wxString lane_feeds_summary(const std::string &text, const std::vector<int> &positions_of_toolhead);

// What the selected lane feeds, or the lanes that can feed the selected target, such as "Toolhead 1 → 2 lanes (1, 2)".
// Empty without a selection, which is a negative lane and a target with toolhead 0.
wxString lane_selection_text(const LaneFeedsModel &model, int lane, const LaneFeed &target);

// Edits a lane_feeds text as typed text or as cards for the lanes and toolheads, with lines between them.
class LaneFeedsDialog : public DPIDialog
{
public:
    LaneFeedsDialog(wxWindow *parent, LaneFeedsModel model);

    const std::string &text() const { return m_model.text(); }

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;
    void on_sys_color_changed() override;

private:
    struct LaneCard
    {
        StaticBox      *box{nullptr};
        ::Label        *title{nullptr};
        wxStaticBitmap *warning{nullptr}; // shown when the lane's entry can't be read
        ::Button       *remove{nullptr};
        ::ComboBox     *feed{nullptr};
    };
    // A toolhead, or one hotend of a rack.
    struct TargetCard
    {
        LaneFeed   feed;
        StaticBox *box{nullptr};
        ::Label   *lanes{nullptr};
    };
    struct Rack
    {
        int         toolhead{0};
        wxBoxSizer *area{nullptr};
    };

    // Whether target is a toolhead with a rack, where the canvas draws one border around the toolhead and its hotends.
    bool     holds_rack(const LaneFeed &target) const;
    // The name of a target in the list of a lane's dropdown.
    wxString choice_name(const LaneFeed &feed) const;
    void     build_canvas();
    void     build_toolheads(wxBoxSizer *row);
    void     add_target_card(wxBoxSizer *row, const LaneFeed &target);
    void     add_lane_card();
    // Selecting a lane or a target clears the other selection.
    void     select_lane(int lane);
    void     select_target(const LaneFeed &target);
    // The selected target or what the selected lane feeds, with toolhead 0 for none.
    LaneFeed selected_feed() const;
    bool     is_selected(size_t lane) const;
    void     scroll_to_lane(size_t lane);
    // Shows the model's text and lanes.
    void     update_lanes();
    // Shows the model's lanes, adding and removing cards as needed.
    void     update_cards();
    void     on_text_typed();
    void     update_hint();
    void     update_selection();
    // Fits the dialog to its content, unless the user resized it. Returns whether the card area grew.
    bool     fit_to_content();
    void     wrap_hint(int width);
    void     paint_canvas(wxPaintEvent &event);

    LaneFeedsModel          m_model;
    std::vector<LaneFeed>   m_choices; // what a lane can feed, in the order of its dropdown
    int                     m_selected_lane{-1};
    LaneFeed                m_selected_target; // toolhead 0 when no target is selected
    int                     m_card_width{0};
    wxSize                  m_card_area;   // the size the dialog makes room for
    wxSize                  m_fitted_size; // the client size fit_to_content() set last

    wxScrolledWindow       *m_scroll{nullptr};
    wxPanel                *m_canvas{nullptr};
    wxBoxSizer             *m_lane_row{nullptr};
    wxSizerItem            *m_line_room{nullptr};
    wxStaticBitmap         *m_warning{nullptr};
    ::Label                *m_message{nullptr};
    ::Button               *m_add{nullptr};
    ::Label                *m_selection{nullptr};
    ::TextInput            *m_text_input{nullptr};
    wxStaticBitmap         *m_hint_warning{nullptr};
    ::Label                *m_hint{nullptr};
    ::Button               *m_ok{nullptr};
    std::vector<LaneCard>   m_lane_cards;
    std::vector<TargetCard> m_target_cards;
    std::vector<Rack>       m_racks;
};

}} // namespace Slic3r::GUI
