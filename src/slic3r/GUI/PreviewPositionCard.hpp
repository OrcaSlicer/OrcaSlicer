#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "CanvasUi/Types.hpp"

namespace Slic3r {
namespace GUI {

struct PreviewOverlayLayout;

// The text of a value and the widest text it takes in this print, which its slot is sized by.
struct PositionCardValue
{
    std::string text;
    std::string widest;
};

struct PositionCardRow
{
    std::string       label;
    PositionCardValue value;
};

struct PositionCardGroup
{
    std::string                  title;
    std::vector<PositionCardRow> rows;
};

// What the position card of the timeline shows for the current move.
struct PositionCardModel
{
    std::array<PositionCardValue, 3> position;
    std::array<CanvasUi::Color, 3>   axis_colors;
    PositionCardValue                speed;
    std::optional<CanvasUi::Color>   filament_color;
    PositionCardValue                filament;
    std::optional<CanvasUi::Color>   swatch;
    PositionCardValue                detail;
    // Empty while the card is folded.
    std::vector<PositionCardGroup> groups;
    std::string                    profile_title;
    bool                           profile_available{false};
};

// The card of the current move over the timeline, right of the corner: a row with the position, the speed, the filament
// and the value of the colour scheme, and above it, unfolded, the move's properties in groups.
class PreviewPositionCard
{
public:
    bool unfolded() const { return m_unfolded; }
    // Where it was drawn; empty when it was not.
    CanvasUi::Rect render(const PositionCardModel& model, const PreviewOverlayLayout& layout);

private:
    bool m_unfolded{false};
    bool m_profile{false};
};

} // namespace GUI
} // namespace Slic3r
