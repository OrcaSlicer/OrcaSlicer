#include "libslic3r/libslic3r.h"
#include "libslic3r/Platform.hpp"
#include "GLShadersManager.hpp"
#include "3DScene.hpp"
#include "GUI_App.hpp"

#include <cassert>
#include <cstddef>
#include <algorithm>
#include <string>
#include <initializer_list>
#include <memory>
#include "slic3r/GUI/OpenGLManager.hpp"
#include <string_view>
#include <utility>
using namespace std::literals;

#include <glad/gl.h>

namespace Slic3r {

std::pair<bool, std::string> GLShadersManager::init()
{
    std::string error;

    auto append_shader = [this, &error](const std::string& name, const GLShaderProgram::ShaderFilenames& filenames,
        const std::initializer_list<std::string_view> &defines = {}) {
        m_shaders.push_back(std::make_unique<GLShaderProgram>());
        if (!m_shaders.back()->init_from_files(name, filenames, defines)) {
            error += name + "\n";
            // if any error happens while initializating the shader, we remove it from the list
            m_shaders.pop_back();
            return false;
        }
        return true;
    };

    assert(m_shaders.empty());

    bool valid = true;

#if SLIC3R_OPENGL_ES
    const std::string prefix = "ES/";
    // used to render wireframed triangles
    valid &= append_shader("wireframe", { prefix + "wireframe.vs", prefix + "wireframe.fs" });
#else
    const std::string prefix = GUI::wxGetApp().is_gl_version_greater_or_equal_to(3, 1) ? "140/" : "110/";
#endif // SLIC3R_OPENGL_ES
    // imgui shader
    valid &= append_shader("imgui", { prefix + "imgui.vs", prefix + "imgui.fs" });
    // basic shader, used to render all what was previously rendered using the immediate mode
    valid &= append_shader("flat", { prefix + "flat.vs", prefix + "flat.fs" });
    // basic shader with plane clipping, used to render volumes in picking pass
    valid &= append_shader("flat_clip", { prefix + "flat_clip.vs", prefix + "flat_clip.fs" });
    // copies a depth texture into the bound depth buffer, used by the G-code preview's solid model
    // to cast its cut faces into the shadow map
    valid &= append_shader("depth_copy", { prefix + "depth_copy.vs", prefix + "depth_copy.fs" });
    // basic shader for textures, used to render textures
    valid &= append_shader("flat_texture", { prefix + "flat_texture.vs", prefix + "flat_texture.fs" });
    // used to apply post-processing antialiasing in screen space
    valid &= append_shader("fxaa", { prefix + "fxaa.vs", prefix + "fxaa.fs" });
    // used to apply screen-space ambient occlusion in post process
    valid &= append_shader("ssao", { prefix + "ssao.vs", prefix + "ssao.fs" });
    // used to render 3D scene background
    valid &= append_shader("background", { prefix + "background.vs", prefix + "background.fs" });
#if SLIC3R_OPENGL_ES
    // used to render dashed lines
    valid &= append_shader("dashed_lines", { prefix + "dashed_lines.vs", prefix + "dashed_lines.fs" });
#else
    if (GUI::OpenGLManager::get_gl_info().is_core_profile())
        // used to render thick and/or dashed lines
        valid &= append_shader("dashed_thick_lines", { prefix + "dashed_thick_lines.vs", prefix + "dashed_thick_lines.fs", prefix + "dashed_thick_lines.gs" });
#endif // SLIC3R_OPENGL_ES
    // used to render bed axes and model, selection hints, gcode sequential view marker model, preview shells, options in gcode preview
    valid &= append_shader("gouraud_light", { prefix + "gouraud_light.vs", prefix + "gouraud_light.fs" });
    //used to render thumbnail
    valid &= append_shader("thumbnail", { prefix + "thumbnail.vs", prefix + "thumbnail.fs"});
    // used to render printbed
    valid &= append_shader("printbed", { prefix + "printbed.vs", prefix + "printbed.fs" });
#if !SLIC3R_OPENGL_ES
    // used to cast the object shadow map onto the build plate (realistic view)
    valid &= append_shader("printbed_shadow", { prefix + "printbed_shadow.vs", prefix + "printbed_shadow.fs" });
    // used to draw the printable area as a textured build sheet (realistic view)
    valid &= append_shader("printbed_surface", { prefix + "printbed_surface.vs", prefix + "printbed_surface.fs" });
#endif // !SLIC3R_OPENGL_ES
    valid &= append_shader("hotbed", {prefix + "hotbed.vs", prefix + "hotbed.fs"});
    // used to render options in gcode preview
    if (GUI::wxGetApp().is_gl_version_greater_or_equal_to(3, 3)) {
        valid &= append_shader("gouraud_light_instanced", { prefix + "gouraud_light_instanced.vs", prefix + "gouraud_light_instanced.fs" });
    }

    // used to render objects in 3d editor
    valid &= append_shader("gouraud", { prefix + "gouraud.vs", prefix + "gouraud.fs" });
    // used to render objects in 3d editor with phong shading
    valid &= append_shader("phong", { prefix + "phong.vs", prefix + "phong.fs" });
    // used to render objects as translucent, edge weighted surfaces in the X-Ray view
    valid &= append_shader("xray", { prefix + "xray.vs", prefix + "xray.fs" });
#if !SLIC3R_OPENGL_ES
    // used to outline the selected volumes, see SelectionOutline
    valid &= append_shader("outline_mask", { prefix + "outline_mask.vs", prefix + "outline_mask.fs" });
    valid &= append_shader("outline_edges", { prefix + "background.vs", prefix + "outline_edges.fs" });
    valid &= append_shader("outline", { prefix + "background.vs", prefix + "outline.fs" });
#endif // !SLIC3R_OPENGL_ES
    // used to render variable layers heights in 3d editor
    valid &= append_shader("variable_layer_height", { prefix + "variable_layer_height.vs", prefix + "variable_layer_height.fs" });
    // used to render highlight contour around selected triangles inside the multi-material gizmo
    valid &= append_shader("mm_contour", { prefix + "mm_contour.vs", prefix + "mm_contour.fs" });
    // Used to render painted triangles inside the multi-material gizmo. Triangle normals are computed inside fragment shader.
    // For Apple's on Arm CPU computed triangle normals inside fragment shader using dFdx and dFdy has the opposite direction.
    // Because of this, objects had darker colors inside the multi-material gizmo.
    // Based on https://stackoverflow.com/a/66206648, the similar behavior was also spotted on some other devices with Arm CPU.
    // Since macOS 12 (Monterey), this issue with the opposite direction on Apple's Arm CPU seems to be fixed, and computed
    // triangle normals inside fragment shader have the right direction.
    if (platform_flavor() == PlatformFlavor::OSXOnArm && wxPlatformInfo::Get().GetOSMajorVersion() < 12)
        valid &= append_shader("mm_gouraud", { prefix + "mm_gouraud.vs", prefix + "mm_gouraud.fs" }, { "FLIP_TRIANGLE_NORMALS"sv });
    else
        valid &= append_shader("mm_gouraud", { prefix + "mm_gouraud.vs", prefix + "mm_gouraud.fs" });
    // Fast shaded preview for the texture displacement gizmo (see libslic3r/TextureDisplacement.hpp).
    valid &= append_shader("texture_displacement_shaded", { prefix + "texture_displacement_shaded.vs", prefix + "texture_displacement_shaded.fs" });
    // UV-check overlay for the same gizmo: a procedural checker or a distortion heatmap over the
    // painted patch, to sanity-check the unwrap.
    valid &= append_shader("texture_displacement_uvcheck", { prefix + "texture_displacement_uvcheck.vs", prefix + "texture_displacement_uvcheck.fs" });

#if !SLIC3R_OPENGL_ES
    if (GUI::OpenGLManager::get_gl_info().is_version_greater_or_equal_to(4, 3)) {
        // ORCA: the path tracer's programs take the driver seconds to build where it has not cached them. They
        // are built in its own threads where it can, so that the app starts without waiting for them, see
        // PathTraceRenderer::poll_shaders().
        const auto start_shader = [this, &error](const std::string& name, const GLShaderProgram::ShaderFilenames& filenames, std::initializer_list<std::string_view> defines = {}) {
            m_shaders.push_back(std::make_unique<GLShaderProgram>());
            if (!m_shaders.back()->start_init_from_files(name, filenames, defines)) {
                error += name + "\n";
                m_shaders.pop_back();
            }
        };
        GLShaderProgram::ShaderFilenames compute_shader{};
        compute_shader[static_cast<size_t>(GLShaderProgram::EShaderType::Compute)] = "430/pathtrace.comp";
        start_shader("pathtrace_compute_prepare", compute_shader, { std::string_view("PT_PREPARE") });
        start_shader("pathtrace_compute_preview", compute_shader, { std::string_view("PT_PREVIEW") });
        compute_shader[static_cast<size_t>(GLShaderProgram::EShaderType::Compute)] = "430/pathtrace_denoise.comp";
        start_shader("pathtrace_denoise", compute_shader);
        start_shader("pathtrace_composite", { "430/pathtrace_composite.vs", "430/pathtrace_composite.fs" });
    }
#endif // !SLIC3R_OPENGL_ES

    return { valid, error };
}

void GLShadersManager::shutdown()
{
    m_shaders.clear();
}

GLShaderProgram* GLShadersManager::get_shader(const std::string& shader_name)
{
    auto it = std::find_if(m_shaders.begin(), m_shaders.end(), [&shader_name](std::unique_ptr<GLShaderProgram>& p) { return p->get_name() == shader_name; });
    return (it != m_shaders.end()) ? it->get() : nullptr;
}

GLShaderProgram* GLShadersManager::get_current_shader()
{
    GLint id = 0;
    glsafe(::glGetIntegerv(GL_CURRENT_PROGRAM, &id));
    if (id == 0)
        return nullptr;

    auto it = std::find_if(m_shaders.begin(), m_shaders.end(), [id](std::unique_ptr<GLShaderProgram>& p) { return static_cast<GLint>(p->get_id()) == id; });
    return (it != m_shaders.end()) ? it->get() : nullptr;
}

} // namespace Slic3r

