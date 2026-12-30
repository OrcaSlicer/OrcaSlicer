#include "LaneFeedsModel.hpp"

#include "I18N.hpp"
#include "format.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <wx/string.h>

#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/split.hpp>

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace GUI {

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

wxString lane_feed_short_name(const LaneFeed &feed)
{
    return feed.position == 0 ? wxString::Format("T%d", feed.toolhead) : wxString::Format("T%d:%d", feed.toolhead, feed.position);
}

// The name of a target, with toolhead as the text for its toolhead.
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

wxString lane_feed_choice_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead)
{
    return feed_name(feed, positions_of_toolhead, wxString::Format("T%d", feed.toolhead));
}

wxString lane_feed_full_name(const LaneFeed &feed, const std::vector<int> &positions_of_toolhead)
{
    return feed_name(feed, positions_of_toolhead, format_wxstr(_L("Toolhead %1%"), feed.toolhead));
}

bool lane_can_feed(const LaneFeed &lane, const LaneFeed &target)
{
    return lane.toolhead == target.toolhead && (lane.position == 0 || target.position == 0 || lane.position == target.position);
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

std::vector<int> lanes_feeding(const std::vector<LaneFeed> &lanes, const LaneFeed &target)
{
    std::vector<int> numbers;
    for (size_t i = 0; i < lanes.size(); ++i)
        if (lane_can_feed(lanes[i], target))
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
        return format_wxstr(_L("Lane %1% → %2%"), lane + 1, lane_feed_full_name(feed, positions));
    }
    if (target.toolhead == 0)
        return {};
    // A selected rack stands for all its hotends, including the ones a lane names.
    const wxString         name    = target.position == 0 ? format_wxstr(_L("Toolhead %1%"), target.toolhead) : lane_feed_full_name(target, positions);
    const std::vector<int> numbers = lanes_feeding(lanes, target);
    const int              count   = int(numbers.size());
    if (count == 0)
        // TRN %1% is a toolhead or hotend, such as "Toolhead 1".
        return format_wxstr(_L("%1% → no lanes"), name);
    // TRN %1% is a toolhead or hotend, such as "Toolhead 1", %2% a count and %3% the lane numbers, such as "1-4, 7".
    return format_wxstr(_L_PLURAL("%1% → %2% lane (%3%)", "%1% → %2% lanes (%3%)", count), name, count, lane_numbers_text(numbers));
}

}} // namespace Slic3r::GUI
