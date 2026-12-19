#ifndef GL_GIZMO_UTIL_HPP
#define GL_GIZMO_UTIL_HPP

#include <map>
#include <utility>
#include <vector>
#include <string>
#include <wx/string.h>
#include "imgui.h"

namespace Slic3r::GUI {

// Forward declaration
class ImGuiWrapper;
class GLCanvas3D;

namespace GLGizmoUtils {

	// Renders a tooltip button using the provided shortcuts
	void render_tooltip_button(
		ImGuiWrapper* imgui_wrapper, const GLCanvas3D& canvas, const std::vector<std::pair<wxString, wxString>>& shortcuts, float x, float y);

    void render_wiki_buttons(
        ImGuiWrapper* imgui_wrapper, const GLCanvas3D& canvas, const char*  wiki_url, const char* video_url = "");
    bool render_wiki_guide_button(const GLCanvas3D& canvas, float scale, const char* url = "");
    bool render_video_guide_button(const GLCanvas3D& canvas, float scale, const char* url = "");

    // Draws a warning band and icon, leaving the cursor after the icon on the same line.
    // content_height: height of the content that follows, if taller than one frame.
    // Returns true while the band is hovered.
    bool render_warning_row(const GLCanvas3D& canvas, float content_height = 0.f);
    // Warning row with text only. wrap_width: width of the whole row, 0 = no wrap.
    void render_warning_text(const GLCanvas3D& canvas, const std::string& text, float wrap_width = 0.f);
    void render_warning_text(const GLCanvas3D& canvas, const wxString& text, float wrap_width = 0.f);
    // Warning row with a button and a text, the tooltip shows over the whole row.
    // item_name names the button for automation. Returns true when the button is clicked.
    bool render_warning_action(const GLCanvas3D& canvas, const wxString& button_label, const wxString& text,
                               const wxString& tooltip, const std::string& item_name);
	
	// Sets up ImGui to render buttons that are right-aligned within the current window, using the provided labels to calculate spacing.
	void begin_right_aligned_buttons(const std::vector<wxString>& labels);

	void push_orca_button_style();

	void pop_orca_button_style();

    bool toolbar_circular_button(ImTextureID textureID, const char* id, float scale);


} // namespace GLGizmoUtils
} // namespace Slic3r::GUI

#endif // GL_GIZMO_UTIL_HPP