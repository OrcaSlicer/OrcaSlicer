#include "Slider.hpp"

#include <algorithm>

#include <imgui/imgui.h>

#include "Availability.hpp"
#include "ComponentParts.hpp"
#include "ImGuiBridge.hpp"
#include "Metrics.hpp"
#include "Theme.hpp"
#include "Tokens.hpp"
#include "Tooltip.hpp"
#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

using namespace detail;

float slider_height(const Metrics& metrics) { return metrics.control_height; }

bool slider(const char* id, float& value, float min, float max, const SliderOptions& options)
{
    const Metrics& m      = metrics();
    const Theme&   t      = theme();
    const Hit      h      = hit(id, ImVec2(m.slider_width, slider_height(m)), Availability{});
    const float    radius = 0.5f * m.slider_thumb;
    const float    left   = h.min.x + radius;
    const float    right  = h.max.x - radius;
    const float    middle = 0.5f * (h.min.y + h.max.y);

    const float before = value;
    if (h.held && right > left && max > min)
        value = min + std::clamp((ImGui::GetIO().MousePos.x - left) / (right - left), 0.f, 1.f) * (max - min);
    value = std::clamp(value, std::min(min, max), std::max(min, max));

    const float  f       = max > min ? (value - min) / (max - min) : 0.f;
    const float  thumb_x = left + f * (right - left);
    const float  half    = 0.5f * m.slider_track;
    ImDrawList&  list    = *ImGui::GetWindowDrawList();
    list.AddRectFilled(ImVec2(left, middle - half), ImVec2(right, middle + half), u32(t.secondary_hover), half);
    list.AddRectFilled(ImVec2(left, middle - half), ImVec2(thumb_x, middle + half), u32(t.primary_strong), half);
    if (h.hovered || h.held)
        list.AddCircleFilled(ImVec2(thumb_x, middle), radius + m.px(space<4>()), u32(h.held ? t.selection : t.accent), 24);
    list.AddCircleFilled(ImVec2(thumb_x, middle), radius, u32(t.card), 24);
    list.AddCircle(ImVec2(thumb_x, middle), radius - 0.5f * m.focus_ring, u32(t.primary_strong), 24,
                   m.focus_ring);

    if (h.hovered && !options.tooltip.empty())
        item_tooltip(options.tooltip);
    return value != before;
}

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
