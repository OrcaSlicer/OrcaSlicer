#include "TextField.hpp"

#include <string>

#include <imgui/imgui.h>
#include <imgui/imgui_stdlib.h>

#include "Availability.hpp"
#include "ComponentParts.hpp"
#include "ImGuiBridge.hpp"
#include "Theme.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

using namespace detail;

bool text_field(const char* id, std::string& text, const TextFieldOptions& options)
{
    const Availability& availability = options.availability;
    push_field_style();
    if (!availability.enabled)
        ImGui::PushStyleColor(ImGuiCol_Text, im(theme().disabled_foreground));
    if (options.focus && ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(options.width);
    const ImGuiInputTextFlags flags = ImGuiInputTextFlags_AutoSelectAll | (availability.enabled ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_ReadOnly);
    ImGui::InputText(id, &text, flags);
    // A single line gives the keyboard up on Enter.
    const bool entered = availability.enabled && ImGui::IsItemDeactivated() &&
                         (ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_Enter), false) || ImGui::IsKeyPressed(ImGui::GetKeyIndex(ImGuiKey_KeyPadEnter), false));
    text_cursor(availability);
    if (!availability.enabled)
        ImGui::PopStyleColor();
    focus_ring();
    pop_field_style();
    reason_tooltip(availability);
    return entered;
}

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
