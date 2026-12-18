#ifndef GL_GIZMO_UTIL_HPP
#define GL_GIZMO_UTIL_HPP

#include <map>
#include <utility>
#include <vector>
#include <string>
#include <wx/string.h>
#include "imgui.h"

namespace Slic3r {
class ModelObject;
class DynamicPrintConfig;
namespace UndoRedo { enum class SnapshotType : unsigned char; }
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

    // Draws the band and the icon of a warning row and leaves the cursor after the icon, on the same line.
    // content_height is the height of what follows, when it is taller than one frame.
    // Returns true when the mouse is over the row's band.
    bool render_warning_row(const GLCanvas3D& canvas, float content_height = 0.f);
    // A warning row holding only text. wrap_width is the width of the whole row, 0 for no wrapping.
    void render_warning_text(const GLCanvas3D& canvas, const std::string& text, float wrap_width = 0.f);
    void render_warning_text(const GLCanvas3D& canvas, const wxString& text, float wrap_width = 0.f);
	
	// Sets up ImGui to render buttons that are right-aligned within the current window, using the provided labels to calculate spacing.
	void begin_right_aligned_buttons(const std::vector<wxString>& labels);

	void push_orca_button_style();

	void pop_orca_button_style();

	void push_warning_button_style();
	void pop_warning_button_style();

    bool toolbar_circular_button(ImTextureID textureID, const char* id, float scale);

    // Applies options to the object's own config, switches the sidebar to object settings and
    // highlights focus_key there. The object is expected to be the selected one.
    // snapshot_type: GizmoAction for a gizmo whose actions are merged into one undo step when it
    // closes (the painting gizmos), Action otherwise.
    void set_object_options_and_show(const ModelObject* mo, const DynamicPrintConfig& options,
                                     const std::string& focus_key, const std::string& snapshot_name,
                                     UndoRedo::SnapshotType snapshot_type);

} // namespace GLGizmoUtils
} // namespace Slic3r::GUI

#endif // GL_GIZMO_UTIL_HPP