#include "ChromaStackView.hpp"

#include <algorithm>
#include <libslic3r/Point.hpp>
#include <cstddef>
#include <array>
#include <string>

#include <glad/gl.h>

#include "libslic3r/ChromaStack.hpp"
#include "libslic3r/Color.hpp"
#include "slic3r/GUI/3DScene.hpp"
#include "slic3r/GUI/Camera.hpp"
#include "slic3r/GUI/GLModel.hpp"
#include "slic3r/GUI/GLShader.hpp"
#include "slic3r/GUI/GUI_App.hpp"
#include "slic3r/GUI/Plater.hpp"

namespace Slic3r { namespace GUI {

void chroma_set_stack_uniforms(GLShaderProgram &shader, const ChromaStack &stack, const Transform3d &view_matrix,
                               float base_z)
{
    // The plate's picture plane, or the bottom of the model a picture is painted on: what the stack is
    // counted up from whichever way up it prints.
    shader.set_uniform("base_z", base_z);
    shader.set_uniform("layer_height", std::max(1e-3f, stack.layer_height_mm));

    // The stack itself, for the shader to composite per fragment. The base goes into the bottom band,
    // which is the filament it prints in and which the model treats as opaque anyway.
    const int count = std::min(int(stack.bands.size()), int(CHROMA_MAX_BANDS));
    shader.set_uniform("band_count", count);
    shader.set_uniform("backlit_scale", chroma_backlit_layer_density(1.f, 1.f) / chroma_layer_density(1.f, 1.f));
    shader.set_uniform("total_layers", float(stack.total_layers()));
    // Printed picture down, the stack is read from the top: the painted face is the plate's underside
    // and the base is above it, so what a fragment is seen through is the filament over it. Only a
    // generated plate can be face down - a picture painted onto somebody's model is printed whichever
    // way up that model is - so the flag is the plate's, not the stack's.
    shader.set_uniform("stack_flipped", (stack.plate.generated && stack.plate.orientation == ChromaOrientation::FaceDown) ? 1 : 0);
    for (int i = 0; i < count; ++i) {
        const ChromaBand &band = stack.bands[size_t(i)];
        const std::string idx  = "[" + std::to_string(i) + "]";
        shader.set_uniform(("band_color" + idx).c_str(), band.filament.color);
        shader.set_uniform(("band_color_lin" + idx).c_str(), chroma_srgb_to_linear(band.filament.color));
        shader.set_uniform(("band_density" + idx).c_str(), chroma_layer_density(band.filament.td_mm, stack.layer_height_mm));
        shader.set_uniform(("band_layers" + idx).c_str(), float(band.layers + (i == 0 ? std::max(0, stack.base_layers) : 0)));
        // How shiny the filament is, from its name: a silk throws a highlight a matte one does not.
        const ChromaFinish finish = chroma_finish_from_name(band.filament.name);
        shader.set_uniform(("band_gloss" + idx).c_str(), finish == ChromaFinish::Matte  ? 0.35f :
                                                         finish == ChromaFinish::Glossy ? 2.5f :
                                                                                          1.f);
        // The effects, set for every band whether or not it has one, since GL keeps the last value:
        // a band that does not shift turns into its own colour, and one that does not glow gives off
        // black.
        const ChromaFilament &f     = band.filament;
        const ColorRGB        shift = f.effect == ChromaEffect::ColorShift ? f.effect_color : f.color;
        shader.set_uniform(("band_shift" + idx).c_str(), shift);
        shader.set_uniform(("band_shift_lin" + idx).c_str(), chroma_srgb_to_linear(shift));
        shader.set_uniform(("band_glow_lin" + idx).c_str(),
                           f.effect == ChromaEffect::Glow ? chroma_srgb_to_linear(f.effect_color) : ColorRGB(0.f, 0.f, 0.f));
    }

    // The direction the stack is built along, in eye space: what the view ray's path through it is
    // measured against, and the whole reason this is composited here rather than looked up.
    const Vec3d axis = view_matrix.matrix().block(0, 0, 3, 3) * Vec3d(0., 0., 1.);
    shader.set_uniform("stack_axis", Vec3f(axis.normalized().cast<float>()));
    // How translucent the print reads, from the filament on top - the one the light has to get through
    // before any of the stack below it shows. An opaque stack must not glow at its edges.
    const float td = count > 0 ? std::clamp(stack.bands[size_t(count - 1)].filament.td_mm, 0.5f, 12.f) : 1.f;
    shader.set_uniform("translucency", std::clamp((td - 1.f) / 7.f, 0.f, 1.f));

    // Which way the light comes, and the lamp it comes from. Set on every pass, front lit included: GL
    // leaves an unset uniform at zero, so a stack switched to back lit without these would render black.
    shader.set_uniform("lighting_mode", int(stack.lighting));
    shader.set_uniform("led_color", Vec3f(stack.led_color.r(), stack.led_color.g(), stack.led_color.b()));
    shader.set_uniform("led_intensity", std::max(0.f, stack.led_intensity));
    shader.set_uniform("lighting_balance", std::clamp(stack.lighting_balance, 0.f, 1.f));
}

bool render_chroma_stack(GLModel &model, const ChromaStack &stack, const Transform3d &world, float base_z,
                         const std::array<float, 4> &clipping_plane, const std::array<float, 2> &z_range)
{
    GLShaderProgram *shader = wxGetApp().get_shader("chromastack");
    if (shader == nullptr || stack.bands.empty() || !model.is_initialized())
        return false;

    const Camera      &camera        = wxGetApp().plater()->get_camera();
    const Transform3d &view_matrix   = camera.get_view_matrix();
    const Matrix3d     normal_matrix = world.matrix().block(0, 0, 3, 3).inverse().transpose();

    shader->start_using();
    shader->set_uniform("view_model_matrix", view_matrix * world);
    shader->set_uniform("projection_matrix", camera.get_projection_matrix());
    shader->set_uniform("view_normal_matrix", Matrix3d(view_matrix.matrix().block(0, 0, 3, 3) * normal_matrix));
    shader->set_uniform("volume_world_matrix", world);
    shader->set_uniform("world_normal_matrix", Matrix3f(normal_matrix.cast<float>()));
    shader->set_uniform("clipping_plane", clipping_plane);
    shader->set_uniform("z_range", z_range);

    chroma_set_stack_uniforms(*shader, stack, view_matrix, base_z);

    // The Texture tool's extras, all off: the colours and nothing over them.
    shader->set_uniform("layer_limit", 0.f);
    shader->set_uniform("alpha", 1.f);
    shader->set_uniform("see_through", 0);
    shader->set_uniform("slicer_view", 0);
    shader->set_uniform("lights_off", 0);
    shader->set_uniform("error_enabled", 0);
    shader->set_uniform("scatter_enabled", 0);
    shader->set_uniform("chroma_debug", 0);

    // Over the part's own surface, which was drawn first at the same depth.
    glsafe(::glDepthFunc(GL_LEQUAL));
    model.render();
    glsafe(::glDepthFunc(GL_LESS));
    shader->stop_using();
    return true;
}

}} // namespace Slic3r::GUI
