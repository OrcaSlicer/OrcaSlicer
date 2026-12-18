#ifndef GL_GIZMO_UTIL_HPP
#define GL_GIZMO_UTIL_HPP

#include <map>
#include <utility>
#include <vector>
#include <string>
#include <wx/string.h>
#include "imgui.h"
#include <memory>

namespace Slic3r {
class ModelObject;
class ConfigOption;
}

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

    // Returns true when the mouse is over the row's band.
    bool render_warning_row(const GLCanvas3D& canvas, float scale, float content_height = 0.f);
	
	// Sets up ImGui to render buttons that are right-aligned within the current window, using the provided labels to calculate spacing.
	void begin_right_aligned_buttons(const std::vector<wxString>& labels);

	void push_orca_button_style();

	void pop_orca_button_style();

	void push_warning_button_style();
	void pop_warning_button_style();

    bool toolbar_circular_button(ImTextureID textureID, const char* id, float scale);

    using ObjectOptions = std::vector<std::pair<std::string, std::shared_ptr<ConfigOption>>>;

    // Sets options on the object's own config, selects the object, switches the sidebar to object
    // settings and highlights the first option.
    void set_object_options_and_show(ModelObject* mo, const ObjectOptions& options, const std::string& snapshot_name);
    void set_object_option_and_show(ModelObject* mo, const std::string& opt_key,
                                    std::shared_ptr<ConfigOption> value, const std::string& snapshot_name);

} // namespace GLGizmoUtils
} // namespace Slic3r::GUI

#endif // GL_GIZMO_UTIL_HPP