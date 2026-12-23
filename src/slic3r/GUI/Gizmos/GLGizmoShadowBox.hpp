#pragma once

#include "GLGizmoBase.hpp"

#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLTexture.hpp"
#include "slic3r/GUI/IconManager.hpp"

#include "libslic3r/ObjectID.hpp"
#include "libslic3r/ShadowBox.hpp"

#include <wx/event.h>

#include <map>
#include <string>

namespace Slic3r {
class ModelObject;

namespace GUI {
class GLCanvas3D;

// Makes a shadow projection lamp from a picture and keeps editing the object it made: the panel shows
// what the lamp does to the wall as a setting moves, and the object's meshes are rebuilt when the edit
// is finished. What a lamp was built from is kept on the lamp itself (ModelVolume::shadow_lamp), so it
// can be edited again after an undo, as a copy, and in a project opened later.
class GLGizmoShadowBox : public GLGizmoBase
{
public:
    GLGizmoShadowBox(GLCanvas3D &parent, const std::string &icon_filename, unsigned int sprite_id);

    // What the panel's Load button does once a file is chosen: the picture is read and sized to the
    // lamp, and the lamp is put on the plate, or the one being edited rebuilt. On failure, why.
    bool load_picture_file(const std::string &path, std::string &error);

protected:
    bool        on_init() override;
    std::string on_get_name() const override;
    bool        on_is_activable() const override;
    bool        on_mouse(const wxMouseEvent &mouse_event) override;
    void        on_set_state() override;
    // The light of an assembled lamp and what it leaves on the wall, around the lamp on the plate.
    void        on_render() override;
    void        on_render_input_window(float x, float y, float bottom_limit) override;

private:
    // Follows the selection: a selected lamp is edited, and so is one whose design an undo or redo
    // changed under the panel. Anything else starts a new one.
    void         sync_target();
    ModelObject *target_object() const;
    void         choose_picture();
    bool         load_picture(const std::string &path);
    void         retrace();
    void         rebuild();
    // Puts the lamp on the plate, or rebuilds the one being edited.
    void         apply();
    void         add_to_plate();
    void         update_target();
    // The wall as m_result leaves it, as a texture. False when there is none to show.
    bool         update_preview_texture();
    // Drawn to fit a square of that side, and large in a tooltip under the pointer.
    void         render_preview(float side);

    // The pixels of the picture in the panel, when it was traced from pixels in this session.
    const ShadowBox::GrayImage *pixels() const;

    ShadowBox::Design          m_design;
    ObjectID                   m_target;         // the lamp being edited, none for a new design
    // What the edited lamp's walls said it was made from when the panel last read or wrote it: the
    // model keeps the design, so that undo, copies and saved projects carry it.
    std::string                m_design_text;
    // Raster pictures loaded this session by file name: they are traced again when the threshold moves.
    std::map<std::string, ShadowBox::GrayImage> m_images;
    bool                       m_new_lamp{false}; // the panel starts another lamp, whatever is selected
    ShadowBox::Result          m_result;
    bool                       m_result_valid{false};
    GLTexture                  m_preview;        // the wall as m_result leaves it
    bool                       m_preview_valid{false};
    bool                       m_show_light{true}; // in the scene, for a lamp that stands assembled
    GLModel                    m_light_ball;
    bool                       m_more{false};    // Pro: the panel shows the settings rarely changed
    float                      m_body_h{0.f};    // the panel's scrolling part and its footer, as last drawn
    float                      m_footer_h{0.f};
    IconManager                m_icons;          // the pencil after each slider
    IconManager::Icons         m_edit_icon;
    bool                       m_edit_icon_tried{false};
    std::string                m_type_request;   // the slider to turn into a box to type in
    std::string                m_error;
    bool                       m_build_failed{false}; // m_error tells of the last rebuild
};

} // namespace GUI
} // namespace Slic3r
