#pragma once

#include "Types.hpp"

struct ImDrawList;

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

// A bar along the bottom edge of the canvas, across its whole width: opaque, square, without a shadow or an
// outline on the canvas edges, and with a divider on the side of the scene. It is part of the scene's frame
// rather than a panel over the scene. Open from construction to destruction, as a card is.
class DockedBar
{
public:
    DockedBar(const char* id, const Rect& rect);
    ~DockedBar();
    DockedBar(const DockedBar&)            = delete;
    DockedBar& operator=(const DockedBar&) = delete;

private:
    Rect        m_rect;
    ImDrawList* m_list{nullptr};
};

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
