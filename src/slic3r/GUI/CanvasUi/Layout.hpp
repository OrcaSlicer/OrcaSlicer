#pragma once

#include <vector>

#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

// Where the next component starts, in screen pixels.
void place(const Point& pos);
// The left edges of buttons along the bottom of a popover, in their order, gap apart and ending at right.
std::vector<float> footer_lefts(float right, const std::vector<float>& widths, float gap);

// What the scope draws in the window being drawn, and where its components and zones take the pointer, cut to the rectangle.
class ItemClip
{
public:
    explicit ItemClip(const Rect& rect);
    ~ItemClip();
    ItemClip(const ItemClip&)            = delete;
    ItemClip& operator=(const ItemClip&) = delete;
};

// The components of the scope stacked from where the first one is placed, their left edges in line.
class Group
{
public:
    Group();
    ~Group();
    Group(const Group&)            = delete;
    Group& operator=(const Group&) = delete;
};

// Ids of the scope's components made unique within it, as for the components of one item of a list.
class ScopedId
{
public:
    explicit ScopedId(int id);
    ~ScopedId();
    ScopedId(const ScopedId&)            = delete;
    ScopedId& operator=(const ScopedId&) = delete;
};

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
