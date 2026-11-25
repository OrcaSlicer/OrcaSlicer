#include "Slider.hpp"

#include <algorithm>
#include <optional>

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
    const Availability& availability = options.availability;
    const Hit      h      = hit(id, ImVec2(options.width > 0.f ? options.width : m.slider_width, slider_height(m)), availability);
    const float    radius = 0.5f * m.slider_thumb;
    const float    left   = h.min.x + radius;
    const float    right  = h.max.x - radius;
    const float    middle = 0.5f * (h.min.y + h.max.y);

    const float before = value;
    if (availability.enabled && h.held && right > left && max > min)
        value = min + std::clamp((ImGui::GetIO().MousePos.x - left) / (right - left), 0.f, 1.f) * (max - min);
    value = std::clamp(value, std::min(min, max), std::max(min, max));

    const float  f       = max > min ? (value - min) / (max - min) : 0.f;
    const float  thumb_x = left + f * (right - left);
    const float  half    = 0.5f * m.slider_track;
    ImDrawList&  list    = *ImGui::GetWindowDrawList();
    // The empty part keeps 3:1 to the card, so that the length of the scale reads at either end.
    list.AddRectFilled(ImVec2(left, middle - half), ImVec2(right, middle + half), u32(faded(t.muted_foreground, 0.75f)), half);
    const Color value_color = availability.enabled ? t.primary_strong : t.disabled_foreground;
    list.AddRectFilled(ImVec2(left, middle - half), ImVec2(thumb_x, middle + half), u32(value_color), half);
    if (const std::optional<Color> tint = state_tint(t, availability.enabled && h.hovered, availability.enabled && h.held))
        list.AddCircleFilled(ImVec2(thumb_x, middle), radius + m.px(space<4>()), u32(*tint), 24);
    list.AddCircleFilled(ImVec2(thumb_x, middle), radius, u32(t.card), 24);
    list.AddCircle(ImVec2(thumb_x, middle), radius - 0.5f * m.focus_ring, u32(value_color), 24, m.focus_ring);

    if (availability.enabled && h.hovered && !h.held && !options.tooltip.empty())
        item_tooltip(options.tooltip);
    else
        reason_tooltip(availability);
    return value != before;
}

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
