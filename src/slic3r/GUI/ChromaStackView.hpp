#ifndef slic3r_ChromaStackView_hpp_
#define slic3r_ChromaStackView_hpp_

// The colours a ChromaStack prints, drawn on a mesh by the "chromastack" shader.
//
// The Texture tool draws them while a picture is being made, with its own extras over them (the
// error image, light scattering, a layer limit, debug views). The Prepare tab draws the same colours
// on every part that carries a stack once the tool is closed, baked or not, because the swaps that
// make them are already on the object and the plain filament colour it would otherwise show is not
// what will print. Both set the stack's part of the shader here, so the two cannot drift apart.

#include <array>

#include "libslic3r/Point.hpp"

namespace Slic3r {
struct ChromaStack;
class GLShaderProgram;

namespace GUI {
class GLModel;

// Every uniform of the "chromastack" shader that the stack decides: its bands and their optics, the
// layer height and how many layers there are, which way the stack is read, and the light. The shader
// must be in use. `view_matrix` is the camera's; `base_z` is the world Z the stack is counted up from,
// the bottom of the object it is printed on.
void chroma_set_stack_uniforms(GLShaderProgram &shader, const ChromaStack &stack, const Transform3d &view_matrix,
                               float base_z);

// Draws `model`, placed by `world`, in the colours `stack` prints, with none of the Texture tool's
// extras. `clipping_plane` and `z_range` are the canvas's, so a section view cuts the colours where it
// cuts the part. Returns false, drawing nothing, when the shader or the stack is missing.
bool render_chroma_stack(GLModel &model, const ChromaStack &stack, const Transform3d &world, float base_z,
                         const std::array<float, 4> &clipping_plane, const std::array<float, 2> &z_range);

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_ChromaStackView_hpp_
