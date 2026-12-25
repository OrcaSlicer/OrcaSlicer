#pragma once

#include "libslic3r/PrintConfig.hpp"

#include <wx/string.h>

#include <cstddef>
#include <string>
#include <vector>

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

// The name on a lane card, such as "T2:3" for hotend 3 of toolhead 2, which the lane list has as "2:3".
wxString lane_feed_short_name(const LaneFeed &feed);
// The name in a list of targets, such as "T2, hotend 3", without the toolhead where the printer has only one.
wxString lane_feed_choice_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead);
// The same with the toolhead written out, such as "Toolhead 2, hotend 3".
wxString lane_feed_full_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead);

// Whether a lane can feed a target, where position 0 on either side is any hotend of the toolhead.
bool lane_can_feed(const LaneFeed &lane, const LaneFeed &target);
// The numbers of the lanes that can feed the target, counted from 1.
std::vector<int> lanes_feeding(const std::vector<LaneFeed> &lanes, const LaneFeed &target);

// Lane numbers for a label, such as "1-4, 7" for 1, 2, 3, 4 and 7.
std::string lane_numbers_text(const std::vector<int> &lanes);

// A short description of a lane_feeds text, such as "5 lanes, 3 toolheads".
wxString lane_feeds_summary(const std::string &text, const std::vector<int> &positions_of_toolhead);

// What the selected lane feeds, or the lanes that can feed the selected target, such as "Toolhead 1 → 2 lanes (1, 2)".
// Empty without a selection, which is a negative lane and a target with toolhead 0.
wxString lane_selection_text(const LaneFeedsModel &model, int lane, const LaneFeed &target);

}} // namespace Slic3r::GUI
