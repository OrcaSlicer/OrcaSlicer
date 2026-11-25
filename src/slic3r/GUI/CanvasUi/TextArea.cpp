#include "TextArea.hpp"

#include <string>

#include <imgui/imgui.h>
#include <imgui/imgui_stdlib.h>

#include "Availability.hpp"
#include "ComponentParts.hpp"
#include "Context.hpp"
#include "Font.hpp"
#include "ImGuiBridge.hpp"
#include "Theme.hpp"
#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

using namespace detail;

bool text_area(const char* id, std::string& text, const TextAreaOptions& options)
{
    const Availability& availability = options.availability;
    push_field_style();
    if (!availability.enabled)
        ImGui::PushStyleColor(ImGuiCol_Text, im(theme().disabled_foreground));
    ImFont* const mono = options.code ? face_of(Context::current()->mono_font(MonoStyle::Regular, MonoSize::Code)) : nullptr;
    if (mono != nullptr)
        ImGui::PushFont(mono);
    if (options.focus && ImGui::IsWindowAppearing())
        ImGui::SetKeyboardFocusHere();
    const ImGuiInputTextFlags flags = availability.enabled ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_ReadOnly;
    const bool edited = ImGui::InputTextMultiline(id, &text, im(options.size), flags) && availability.enabled;
    text_cursor(availability);
    if (mono != nullptr)
        ImGui::PopFont();
    if (!availability.enabled)
        ImGui::PopStyleColor();
    focus_ring();
    pop_field_style();
    reason_tooltip(availability);
    return edited;
}

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
