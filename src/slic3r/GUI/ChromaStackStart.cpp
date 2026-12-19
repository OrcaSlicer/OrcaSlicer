#include "ChromaStackStart.hpp"

#include <cstddef>

#include <wx/string.h>

#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "Plater.hpp"
#include "Selection.hpp"
#include "Gizmos/GLGizmoTextureDisplacement.hpp"
#include "Gizmos/GLGizmosManager.hpp"

namespace Slic3r { namespace GUI {

void start_chroma_stack()
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr || plater->canvas3D() == nullptr)
        return;
    GLCanvas3D *canvas = plater->canvas3D();
    auto       *gizmo  = dynamic_cast<GLGizmoTextureDisplacement *>(canvas->get_gizmos_manager().get_gizmo(GLGizmosManager::TextureDisplacement));
    if (gizmo == nullptr)
        return;

    // A whole object selected: the tool opens on it, as the Texture tool's own button would, and the
    // picture is painted onto the face the user picks there.
    const Selection &selection = canvas->get_selection();
    if ((selection.is_single_full_object() || selection.is_single_full_instance()) && selection.get_object_idx() >= 0 &&
        size_t(selection.get_object_idx()) < plater->model().objects.size()) {
        gizmo->open_chroma_mode();
        return;
    }

    // Nothing to put it on: a plate is made, blank until a picture is chosen on the card, and the tool
    // opens on it like on any other object.
    gizmo->start_chroma_stack(ChromaStartChoices{});
}

}} // namespace Slic3r::GUI
