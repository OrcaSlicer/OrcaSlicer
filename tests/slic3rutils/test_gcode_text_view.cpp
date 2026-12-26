// The preview UI is linked by slic3rutils_tests.
#ifdef WIN32
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <Windows.h>
    // Match the GUI precompiled header: wx/msw/wrapcctl.h needs HDITEM from CommCtrl.h.
    #include <CommCtrl.h>
#endif

// Keep navigation helpers internal while testing their production definitions in this TU.
// This supplies GCodeViewer to the test executable instead of its object in libslic3r_gui.
#include "slic3r/GUI/GCodeViewer.cpp"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <cstdint>
#include <algorithm>
#include <limits>
#include <cstddef>
#include <vector>
#include <string>
#include <ios>
#include <iterator>
#include <optional>
#include <utility>

#include <boost/nowide/fstream.hpp>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <wx/slider.h>

#include "test_utils.hpp"
#include "libvgcode/include/PathVertex.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/include/Viewer.hpp"
#include "slic3r/GUI/GCodeViewer.hpp"
#include "slic3r/GUI/ImGuiWrapper.hpp"
#include "slic3r/GUI/IMSlider.hpp"

namespace Slic3r::GUI {

// Test-only access to the private viewport and selection, without public state getters.
struct GCodeTextViewTestAccess
{
    using Window = GCodeViewer::SequentialView::GCodeWindow;
    using Viewport = Window::GCodeTextView;

    static std::pair<uint64_t, uint64_t> visible_lines(const Window& window)
    {
        return {window.m_viewport.first_line(), window.m_viewport.last_line()};
    }
    static void scroll_to(Window& window, uint64_t first_line) { window.m_viewport.scroll_to(first_line); }
    static void confirm_navigation(Window& window, uint64_t current_line) { window.on_navigation_succeeded(current_line); }
    static uint64_t selected_line_id(const Window& window) { return window.m_selected_line_id; }
};

} // namespace Slic3r::GUI

using Slic3r::GUI::GCodeTextViewTestAccess;
using GCodeTextView = GCodeTextViewTestAccess::Viewport;

TEST_CASE("G-code text bounds include the first and last source lines", "[GCodeTextView]")
{
    const uint64_t count = GENERATE(uint64_t(1), uint64_t(3), uint64_t(100));
    GCodeTextView view;
    view.update(count, 20, 1);
    CHECK(view.first_line() == 1);
    CHECK(view.last_line() == std::min(count, uint64_t(20)));
    view.scroll(std::numeric_limits<int>::max());
    CHECK(view.last_line() == count);
    view.scroll(std::numeric_limits<int>::min());
    CHECK(view.first_line() == 1);
}

TEST_CASE("Empty and zero-height G-code viewports have no readable row", "[GCodeTextView]")
{
    GCodeTextView view;
    view.update(0, 20, 0);
    CHECK(view.last_line() == 0);
    view.scroll(3);
    CHECK(view.first_line() == 1);
    view.update(100, 0, 100);
    CHECK(view.last_line() == 0);
    CHECK(view.first_line() == 1);
}

TEST_CASE("G-code browsing does not follow path updates until explicitly resumed", "[GCodeTextView]")
{
    GCodeTextView view;
    view.update(100, 10, 50);
    CHECK(view.first_line() == 45);
    view.scroll(3);
    CHECK_FALSE(view.following());
    view.update(100, 10, 80);
    CHECK(view.first_line() == 48);
    view.resume_following();
    view.update(100, 10, 80);
    CHECK(view.first_line() == 75);
}

TEST_CASE("G-code browsing survives resize and resets for another result", "[GCodeTextView]")
{
    GCodeTextView view;
    view.update(100, 10, 1);
    view.scroll_to(85);
    view.update(100, 12, 1);
    CHECK(view.first_line() == 85);
    view.update(100, 30, 1);
    CHECK(view.first_line() == 71);
    CHECK(view.last_line() == 100);
    view.reset();
    view.update(3, 30, 3);
    CHECK(view.following());
    CHECK(view.first_line() == 1);
    CHECK(view.last_line() == 3);
}

TEST_CASE("Programmatic preview slider updates do not count as user input", "[GCodeTextView]")
{
    Slic3r::GUI::IMSlider slider(0, 9, 0, 9, wxSL_HORIZONTAL);
    slider.SetHigherValue(5);
    CHECK(slider.is_dirty());
    CHECK_FALSE(slider.consume_user_interaction());
    slider.SetSelectionSpan(0, 4);
    CHECK_FALSE(slider.consume_user_interaction());
    slider.switch_one_layer_mode();
    CHECK(slider.consume_user_interaction());
    CHECK_FALSE(slider.consume_user_interaction());
}

TEST_CASE("G-code navigation resolves source gaps and keeps complete command groups", "[GCodeTextView][GCodeNavigation]")
{
    const std::vector<uint32_t> ids{10, 10, 20, 20, 20, 30};
    const auto [requested, expected_line, first, last] = GENERATE(
        table<uint32_t, uint32_t, size_t, size_t>({
            {1, 10, 0, 1}, {10, 10, 0, 1}, {19, 10, 0, 1},
            {20, 20, 2, 4}, {21, 20, 2, 4}, {1000, 30, 5, 5}}));
    const auto target = Slic3r::GUI::find_gcode_navigation_target(requested, ids.size(),
        [&](size_t i) { return ids[i]; }, true);
    REQUIRE(target.has_value());
    CHECK(target->line_id == expected_line);
    CHECK(target->first_vertex == first);
    CHECK(target->last_vertex == last);
}

TEST_CASE("G-code navigation rejects missing source identities", "[GCodeTextView][GCodeNavigation]")
{
    const auto zero = [](size_t) { return uint32_t(0); };
    CHECK_FALSE(Slic3r::GUI::find_gcode_navigation_target(1, 0, zero, true));
    CHECK_FALSE(Slic3r::GUI::find_gcode_navigation_target(0, 3, zero, true));
    CHECK_FALSE(Slic3r::GUI::find_gcode_navigation_target(1, 3, zero, true));
    const std::vector<uint32_t> ids{0, 0, 10, 10};
    const auto target = Slic3r::GUI::find_gcode_navigation_target(1, ids.size(),
        [&](size_t i) { return ids[i]; }, true);
    REQUIRE(target.has_value());
    CHECK(target->first_vertex == 2);
    CHECK(target->last_vertex == 3);
}

TEST_CASE("G-code navigation falls back safely for nonmonotonic source identities", "[GCodeTextView][GCodeNavigation]")
{
    const std::vector<uint32_t> ids{10, 10, 30, 20, 20, 30};
    const auto target = Slic3r::GUI::find_gcode_navigation_target(25, ids.size(),
        [&](size_t i) { return ids[i]; }, false);
    REQUIRE(target.has_value());
    CHECK(target->line_id == 20);
    CHECK(target->first_vertex == 3);
    CHECK(target->last_vertex == 4);
    const auto leading = Slic3r::GUI::find_gcode_navigation_target(1, ids.size(),
        [&](size_t i) { return ids[i]; }, false);
    REQUIRE(leading.has_value());
    CHECK(leading->line_id == 10);
}

TEST_CASE("Ordered G-code navigation does not scan the whole file", "[GCodeTextView][GCodeNavigation]")
{
    size_t reads = 0;
    const auto target = Slic3r::GUI::find_gcode_navigation_target(12345, 1000000000,
        [&](size_t i) { ++reads; return uint32_t(i / 2 + 1); }, true);
    REQUIRE(target.has_value());
    CHECK(target->line_id == 12345);
    CHECK(target->last_vertex == 24689);
    CHECK(reads < 80);
}

TEST_CASE("G-code command categories include their geometry and event types only", "[GCodeTextView][GCodeNavigation]")
{
    std::vector<libvgcode::PathVertex> vertices(4);
    vertices[0].type = vertices[1].type = libvgcode::EMoveType::Extrude;
    vertices[0].role = vertices[1].role = libvgcode::EGCodeExtrusionRole::Perimeter;
    vertices[2].type = libvgcode::EMoveType::Seam;
    vertices[3].type = libvgcode::EMoveType::Travel;
    const auto categories = Slic3r::GUI::gcode_navigation_categories({10, 0, 2},
        [&](size_t i) -> const libvgcode::PathVertex& { return vertices[i]; });
    CHECK(categories.roles[size_t(libvgcode::EGCodeExtrusionRole::Perimeter)]);
    CHECK_FALSE(categories.roles[size_t(libvgcode::EGCodeExtrusionRole::InternalInfill)]);
    CHECK(categories.options[size_t(libvgcode::EOptionType::Seams)]);
    CHECK_FALSE(categories.options[size_t(libvgcode::EOptionType::Travels)]);
    CHECK_FALSE(categories.options[size_t(libvgcode::EOptionType::Retractions)]);
}

TEST_CASE("Rebuilt move slider mappings retain vertex values rather than old tick indices", "[GCodeTextView][GCodeNavigation]")
{
    Slic3r::GUI::IMSlider slider(0, 2, 0, 2, wxSL_HORIZONTAL);
    slider.SetSliderValues({11, 21, 31});
    REQUIRE(slider.GetTickFromValue(21) == 1);
    slider.SetSliderValues({1, 6, 11, 21, 31});
    slider.SetMaxValue(4);
    CHECK(slider.GetTickFromValue(21) == 3);
    slider.SetLowerValue(slider.GetTickFromValue(21));
    slider.SetHigherValue(slider.GetTickFromValue(11));
    CHECK(slider.GetLowerValue() == 2);
    CHECK(slider.GetHigherValue() == 2);
    CHECK_FALSE(slider.consume_user_interaction());
}

TEST_CASE("G-code navigation enables global categories idempotently without changing others", "[GCodeTextView][GCodeNavigation]")
{
    libvgcode::Viewer viewer;
    const auto role = libvgcode::EGCodeExtrusionRole::Perimeter;
    const auto option = libvgcode::EOptionType::Travels;
    if (viewer.is_extrusion_role_visible(role))
        viewer.toggle_extrusion_role_visibility(role);
    if (viewer.is_option_visible(option))
        viewer.toggle_option_visibility(option);
    const bool other_role = viewer.is_extrusion_role_visible(libvgcode::EGCodeExtrusionRole::InternalInfill);
    const bool other_option = viewer.is_option_visible(libvgcode::EOptionType::Retractions);
    Slic3r::GUI::GCodeNavigationCategories categories;
    categories.roles[size_t(role)] = true;
    categories.options[size_t(option)] = true;
    Slic3r::GUI::enable_gcode_navigation_categories(viewer, categories);
    Slic3r::GUI::enable_gcode_navigation_categories(viewer, categories);
    CHECK(viewer.is_extrusion_role_visible(role));
    CHECK(viewer.is_option_visible(option));
    CHECK(viewer.is_extrusion_role_visible(libvgcode::EGCodeExtrusionRole::InternalInfill) == other_role);
    CHECK(viewer.is_option_visible(libvgcode::EOptionType::Retractions) == other_option);
    viewer.toggle_option_visibility(option);
    CHECK_FALSE(viewer.is_option_visible(option));
}

namespace {

// Exercise the real mapped-file text widget and its ImGui hit testing without OpenGL or a wx app.
struct TextFrames
{
    ScopedTemporaryFile file{".gcode"};
    Slic3r::GUI::ImGuiWrapper imgui;
    Slic3r::GUI::GCodeViewer::SequentialView::GCodeWindow window;
    std::vector<size_t> line_ends;

    explicit TextFrames(size_t count = 100, const std::string& suffix = {}, const std::string& newline = "\n", size_t suffix_rows = std::numeric_limits<size_t>::max())
    {
        imgui.set_display_size(800.f, 600.f);
        unsigned char* pixels = nullptr;
        int width = 0, height = 0;
        ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        boost::nowide::ofstream output(file.string(), std::ios::binary);
        size_t offset = 0;
        for (size_t i = 1; i <= count; ++i) {
            const std::string line = "G1 X" + std::to_string(i) + " ; source row" + (i <= suffix_rows ? suffix : std::string()) + newline;
            output << line;
            offset += line.size();
            line_ends.push_back(offset);
        }
        output.close();
        window.load_gcode(file.string(), line_ends);
        frame();
        frame();
    }

    void frame(uint64_t current = 50, std::string* rendered_text = nullptr)
    {
        ImGui::NewFrame();
        std::optional<ScopedTemporaryFile> log;
        if (rendered_text != nullptr) {
            log.emplace(".log");
            // EndTooltip() finishes logging and clears the memory buffer; retain the output in a file.
            ImGui::LogToFile(-1, log->string().c_str());
        }
        window.render(imgui, 20.f, 580.f, 750.f, current);
        if (rendered_text != nullptr) {
            ImGui::LogFinish();
            boost::nowide::ifstream input(log->string(), std::ios::binary);
            rendered_text->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        }
        ImGui::EndFrame();
    }

    ImVec2 row_point(size_t row) const
    {
        const ImGuiWindow* w = ImGui::FindWindowByName("G-code");
        const auto [first, last] = GCodeTextViewTestAccess::visible_lines(window);
        const float count = float(last - first + 1);
        const float text_height = ImGui::CalcTextSize("0").y;
        const ImGuiStyle& style = ImGui::GetStyle();
        const float first_y = w->Pos.y + 0.5f * (560.f - count * text_height - (count - 1.f) * style.ItemSpacing.y);
        return ImVec2(w->Pos.x + style.WindowPadding.x + 4.f,
            first_y + float(row) * (text_height + style.ItemSpacing.y) + 0.5f * text_height);
    }
};

} // namespace

TEST_CASE("G-code row clicks emit one source request without moving the viewport", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto before = GCodeTextViewTestAccess::visible_lines(f.window);
    ImGui::GetIO().MousePos = f.row_point(2);
    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    CHECK_FALSE(f.window.take_requested_line());
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    const auto request = f.window.take_requested_line();
    REQUIRE(request.has_value());
    CHECK(*request == before.first + 2);
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == *request);
    CHECK_FALSE(f.window.take_requested_line());
    f.frame(80);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first == before.first);
    f.window.resume_following();
    f.frame(80);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first > before.first);
}

TEST_CASE("G-code row clicks preserve the row position when navigation removes the top pin", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto [initial_first, initial_last] = GCodeTextViewTestAccess::visible_lines(f.window);
    const auto count = initial_last - initial_first + 1;
    enum class Scenario { TopPin, EndOfFile, BottomPin, FallbackOutside, NavigationFails };
    const auto scenario = GENERATE(Scenario::TopPin, Scenario::EndOfFile, Scenario::BottomPin,
        Scenario::FallbackOutside, Scenario::NavigationFails);
    CAPTURE(scenario);
    const bool at_end = scenario == Scenario::EndOfFile;
    const bool bottom_pin = scenario == Scenario::BottomPin;
    const bool resolves_outside = scenario == Scenario::FallbackOutside;
    const bool navigation_fails = scenario == Scenario::NavigationFails;
    const auto current = bottom_pin ? uint64_t(100) : uint64_t(1);
    const auto first = at_end ? f.line_ends.size() - (count - 1) + 1 : initial_first;
    const auto row = f.row_point(3);
    const auto clicked_line = first + (bottom_pin ? 3 : 2);

    // Render once with the pin so scrolling can reach the reduced viewport's EOF.
    GCodeTextViewTestAccess::scroll_to(f.window, initial_first);
    f.frame(current);
    GCodeTextViewTestAccess::scroll_to(f.window, first);
    f.frame(current);
    REQUIRE(GCodeTextViewTestAccess::visible_lines(f.window).first == first);

    auto click = [&](uint64_t move) {
        ImGui::GetIO().MousePos = row;
        ImGui::GetIO().MouseDown[0] = true;
        f.frame(move);
        ImGui::GetIO().MouseDown[0] = false;
        f.frame(move);
        return f.window.take_requested_line();
    };

    REQUIRE(click(current) == clicked_line);
    const uint64_t resolved = (resolves_outside || navigation_fails) ? current : clicked_line;
    if (!navigation_fails)
        GCodeTextViewTestAccess::confirm_navigation(f.window, resolved);
    f.frame(resolved);
    const bool compensates = !bottom_pin && !resolves_outside && !navigation_fails;
    const auto [first_after, last_after] = GCodeTextViewTestAccess::visible_lines(f.window);
    CHECK(first_after == first - compensates);
    if (at_end)
        CHECK(last_after == 100);
    CHECK(click(resolved) == clicked_line);
}

TEST_CASE("G-code clicks cover both halves of the row gap across the text pane", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto [first, last] = GCodeTextViewTestAccess::visible_lines(f.window);
    REQUIRE(last > first + 2);
    const ImGuiWindow* pane = ImGui::FindWindowByName("G-code");
    const ImGuiStyle& style = ImGui::GetStyle();
    const float left = pane->Pos.x + 1.f;
    const float number = f.row_point(1).x;
    const float right = pane->Rect().Max.x - style.ScrollbarSize - 1.f;
    const float x = GENERATE_COPY(left, number, right);
    const float half_height = ImGui::CalcTextSize("0").y * 0.5f;
    const float quarter_gap = style.ItemSpacing.y * 0.25f;
    const float upper = f.row_point(1).y + half_height + quarter_gap;
    const float lower = f.row_point(2).y - half_height - quarter_gap;
    for (const auto& [y, expected] : {std::pair{upper, first + 1}, std::pair{lower, first + 2}}) {
        ImGui::GetIO().MousePos = ImVec2(x, y);
        ImGui::GetIO().MouseDown[0] = true;
        f.frame();
        CHECK_FALSE(f.window.take_requested_line());
        ImGui::GetIO().MouseDown[0] = false;
        f.frame();
        CHECK(f.window.take_requested_line() == expected);
        CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == expected);
    }
}

TEST_CASE("Only truncated G-code rows show full source tooltips independently of selection", "[GCodeTextView][GCodeTextWidget]")
{
    const std::string suffix = GENERATE(std::string(), std::string(240, 'x') + u8"  100% original spacing  完整注释");
    TextFrames f(100, suffix);
    const auto before = GCodeTextViewTestAccess::visible_lines(f.window);
    const auto has_tooltip = [] {
        const auto& windows = ImGui::GetCurrentContext()->Windows;
        return std::any_of(windows.begin(), windows.end(), [](const ImGuiWindow* window) {
            return window->Active && (window->Flags & ImGuiWindowFlags_Tooltip) != 0;
        });
    };
    const auto source = [&](size_t row) {
        return "G1 X" + std::to_string(before.first + row) + " ; source row" + suffix;
    };
    std::string rendered;
    ImGui::GetIO().MousePos = f.row_point(1);
    f.frame();
    f.frame(50, &rendered);
    CHECK(has_tooltip() == !suffix.empty());
    if (!suffix.empty())
        CHECK(rendered.find(source(1)) != std::string::npos);
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == 0);
    CHECK_FALSE(f.window.take_requested_line());

    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    REQUIRE(f.window.take_requested_line() == before.first + 1);

    // Hover the empty right edge of another row rather than its rendered text.
    ImGui::GetIO().MousePos = ImVec2(750.f - ImGui::GetStyle().WindowPadding.x -
        ImGui::GetStyle().ScrollbarSize - ImGui::GetStyle().ItemSpacing.x - 2.f, f.row_point(3).y);
    f.frame();
    f.frame(50, &rendered);
    CHECK(has_tooltip() == !suffix.empty());
    if (!suffix.empty())
        CHECK(rendered.find(source(3)) != std::string::npos);
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == before.first + 1);
    CHECK_FALSE(f.window.take_requested_line());
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window) == before);

    ImGui::GetIO().MousePos = ImVec2(0, 0);
    f.frame();
    CHECK_FALSE(has_tooltip());
}

TEST_CASE("G-code tooltips retain the complete last line with any line ending", "[GCodeTextView][GCodeTextWidget]")
{
    const std::string newline = GENERATE(std::string("\n"), std::string("\r\n"), std::string());
    const std::string suffix = std::string(240, 'x') + " 100% END_OF_LINE";
    TextFrames f(1, suffix, newline);
    ImGui::GetIO().MousePos = f.row_point(0);
    f.frame();
    std::string rendered;
    f.frame(50, &rendered);
    CHECK(rendered.find("G1 X1 ; source row" + suffix) != std::string::npos);
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == 0);
    CHECK_FALSE(f.window.take_requested_line());
}

TEST_CASE("G-code wheel browsing captures only input over the text window", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto before = GCodeTextViewTestAccess::visible_lines(f.window);
    ImGui::GetIO().MousePos = f.row_point(2);
    ImGui::GetIO().MouseWheel = -1.f;
    f.frame();
    CHECK(ImGui::GetIO().WantCaptureMouse);
    f.frame(80);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first == before.first + 3);
    const auto scrolled = GCodeTextViewTestAccess::visible_lines(f.window);
    ImGui::GetIO().MousePos = ImVec2(0, 0);
    ImGui::GetIO().MouseWheel = -1.f;
    f.frame(80);
    CHECK_FALSE(ImGui::GetIO().WantCaptureMouse);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window) == scrolled);
    CHECK_FALSE(f.window.take_requested_line());
}

TEST_CASE("Clicking an offscreen G-code move scrolls its row into view", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const uint64_t current = GENERATE(uint64_t(1), uint64_t(100));
    const auto [first, last] = GCodeTextViewTestAccess::visible_lines(f.window);
    REQUIRE(first > 1);
    REQUIRE(last < 100);
    const ImVec2 sticky_point = f.row_point(current == 1 ? 0 : last - first);

    auto& io = ImGui::GetIO();
    io.MousePos = f.row_point(2);
    io.MouseWheel = -1.f;
    f.frame();
    const auto scrolled_first = GCodeTextViewTestAccess::visible_lines(f.window).first;

    std::string rendered;
    f.frame(current, &rendered);
    const auto [sticky_first, sticky_last] = GCodeTextViewTestAccess::visible_lines(f.window);
    CHECK(sticky_first == scrolled_first);
    CHECK(sticky_last - sticky_first + 1 == last - first);
    CHECK(rendered.find("X" + std::to_string(current)) != std::string::npos);

    io.MousePos = sticky_point;
    io.MouseDown[0] = true;
    f.frame(current);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first == scrolled_first);
    CHECK_FALSE(f.window.take_requested_line());
    io.MouseDown[0] = false;
    f.frame(current);
    CHECK_FALSE(f.window.take_requested_line());
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == 0);

    f.frame(current);
    const auto [revealed_first, revealed_last] = GCodeTextViewTestAccess::visible_lines(f.window);
    CHECK(revealed_first <= current);
    CHECK(revealed_last >= current);
    CHECK(revealed_last - revealed_first == last - first);
}

TEST_CASE("G-code browsing keeps the window from shrinking under the pointer", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f(100, std::string(80, 'W'), "\n", 1);
    f.frame(3);
    const auto* w = ImGui::FindWindowByName("G-code");
    const float wide = w->Size.x;
    ImGui::GetIO().MousePos = f.row_point(1);
    ImGui::GetIO().MouseWheel = -1.f;
    f.frame(3);
    f.frame(3);
    CHECK(w->Size.x >= wide);
    CHECK(ImGui::GetIO().WantCaptureMouse);
    ImGui::GetIO().MouseWheel = -1.f;
    f.frame(3);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first == 7);
    ImGui::GetIO().MousePos = ImVec2(0, 0);
    f.frame(3);
    CHECK(w->Size.x < wide);
}

TEST_CASE("The G-code scrollbar reaches the last mapped source row", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const ImGuiWindow* w = ImGui::FindWindowByName("G-code");
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::GetIO().MousePos = ImVec2(w->Rect().Max.x - 0.5f * style.ScrollbarSize,
        w->Rect().Max.y - 4.f);
    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).second == 100);
    CHECK_FALSE(f.window.take_requested_line());
}

TEST_CASE("Holding a G-code scrollbar still does not request extra frames", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto* w = ImGui::FindWindowByName("G-code");
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::GetIO().MousePos = ImVec2(w->Rect().Max.x - 0.5f * style.ScrollbarSize,
        w->Rect().Max.y - 4.f);
    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    REQUIRE(f.imgui.requires_extra_frame());
    const auto scrolled = GCodeTextViewTestAccess::visible_lines(f.window);
    REQUIRE(scrolled.second == 100);
    for (int i = 0; i < 3; ++i) {
        f.imgui.reset_requires_extra_frame();
        f.frame();
        CHECK_FALSE(f.imgui.requires_extra_frame());
        CHECK(GCodeTextViewTestAccess::visible_lines(f.window) == scrolled);
    }
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    f.imgui.reset_requires_extra_frame();
    ImGui::GetIO().MouseWheel = -1.f;
    f.frame();
    CHECK_FALSE(f.imgui.requires_extra_frame());
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window) == scrolled);
}

TEST_CASE("Loading another G-code result cancels a row click that began on the old result", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    ImGui::GetIO().MousePos = f.row_point(2);
    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    f.window.reset();
    f.window.load_gcode(f.file.string(), f.line_ends);
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    CHECK_FALSE(f.window.take_requested_line());
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == 0);
}

TEST_CASE("Short mapped G-code files render their first and last rows safely", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f(3);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first == 1);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).second == 3);
}

TEST_CASE("Changing plates resets G-code browsing even when the file mapping is reused", "[GCodeTextView][GCodeTextWidget]")
{
    TextFrames f;
    const auto before = GCodeTextViewTestAccess::visible_lines(f.window);
    ImGui::GetIO().MousePos = f.row_point(2);
    ImGui::GetIO().MouseDown[0] = true;
    f.frame();
    ImGui::GetIO().MouseDown[0] = false;
    f.frame();
    REQUIRE(GCodeTextViewTestAccess::selected_line_id(f.window) != 0);
    f.window.reset_view();
    CHECK(GCodeTextViewTestAccess::selected_line_id(f.window) == 0);
    CHECK_FALSE(f.window.take_requested_line());
    f.frame(80);
    CHECK(GCodeTextViewTestAccess::visible_lines(f.window).first > before.first);
}
