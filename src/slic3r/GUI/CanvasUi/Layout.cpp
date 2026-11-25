#include "Layout.hpp"

#include <cstddef>
#include <vector>

#include <imgui/imgui.h>

#include "ImGuiBridge.hpp"
#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

void place(const Point& pos) { ImGui::SetCursorScreenPos(im(pos)); }

ItemClip::ItemClip(const Rect& rect) { ImGui::PushClipRect(im(rect.min()), im(rect.max()), true); }

ItemClip::~ItemClip() { ImGui::PopClipRect(); }

std::vector<float> footer_lefts(float right, const std::vector<float>& widths, float gap)
{
    std::vector<float> lefts(widths.size());
    for (size_t i = widths.size(); i-- > 0;) {
        right -= widths[i];
        lefts[i] = right;
        right -= gap;
    }
    return lefts;
}

Group::Group() { ImGui::BeginGroup(); }

Group::~Group() { ImGui::EndGroup(); }

ScopedId::ScopedId(int id) { ImGui::PushID(id); }

ScopedId::~ScopedId() { ImGui::PopID(); }

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
