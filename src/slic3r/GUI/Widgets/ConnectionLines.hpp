#pragma once

#include <wx/colour.h>
#include <wx/gdicmn.h>

#include <vector>

class wxDC;

namespace Slic3r { namespace GUI {

// A line from the bottom edge of a box in an upper row to the top edge of a box in a lower row.
struct ConnectionLine
{
    int source_x{0};
    int target_id{0};    // lines with the same target_id end side by side on that box
    int target_left{0};  // the part of the box's top edge where a line can end
    int target_right{0};
    int target_y{0};
    wxColour color;
    int      width{1};
    bool     dashed{false};
    bool     in_front{false}; // drawn over the lines that are not
};

// The corner points of each line, in the order given: two for a straight line, four for one that goes down, across and
// down. The horizontal parts lie between top and bottom, each at its own height, in an order that avoids crossings.
// The ends of lines on one box are up to spacing pixels apart. A line whose ends are no more than that apart is straight,
// and starts above its end instead of at source_x.
std::vector<std::vector<wxPoint>> route_connection_lines(const std::vector<ConnectionLine> &lines, int top, int bottom, int spacing);

void draw_connection_lines(wxDC &dc, const std::vector<ConnectionLine> &lines, int top, int bottom, int spacing);

}} // namespace Slic3r::GUI
