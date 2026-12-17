#include "DockedBar.hpp"

#include <imgui/imgui.h>

#include "Context.hpp"
#include "ImGuiBridge.hpp"
#include "Metrics.hpp"
#include "Theme.hpp"
#include "Types.hpp"

namespace Slic3r {
namespace GUI {
namespace CanvasUi {

DockedBar::DockedBar(const char* id, const Rect& rect) : m_rect(rect)
{
    const Context&         ui    = *Context::current();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollWithMouse |
                                   ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::SetNextWindowPos(im(rect.min()), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(rect.width(), rect.height()), ImGuiCond_Always);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, im(ui.theme().card));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.f, 0.f));
    ImGui::Begin(id, nullptr, flags);
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor();
    m_list = ImGui::GetWindowDrawList();
    ImGui::PushStyleColor(ImGuiCol_Text, im(ui.theme().foreground));
    ImGui::PushID(id);
}

DockedBar::~DockedBar()
{
    const Context& ui = *Context::current();
    m_list->AddRectFilled(ImVec2(m_rect.left, m_rect.top), ImVec2(m_rect.right, m_rect.top + ui.metrics().outline), u32(ui.theme().card_border));
    ImGui::PopID();
    ImGui::PopStyleColor();
    ImGui::End();
}

} // namespace CanvasUi
} // namespace GUI
} // namespace Slic3r
