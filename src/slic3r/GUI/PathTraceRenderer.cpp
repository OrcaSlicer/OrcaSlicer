#include "PathTraceRenderer.hpp"
#include "GLCanvas3D.hpp"

#include <glad/gl.h>
#include <imgui/imgui.h>
#include <Eigen/Core>
#include <Eigen/Dense>
#include <boost/container_hash/hash.hpp>
#include <boost/log/trivial.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/BuildVolume.hpp"
#include "libslic3r/Color.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Model.hpp"
#include "libslic3r/PathTracer.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Tesselate.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libvgcode/include/Types.hpp"
#include "libvgcode/include/Viewer.hpp"

#include "3DBed.hpp"
#include "3DScene.hpp"
#include "Camera.hpp"
#include "GCodeViewer.hpp"
#include "FrameProfiler.hpp"
#include "GLModel.hpp"
#include "GLShader.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "ImGuiWrapper.hpp"
#include "NotificationManager.hpp"
#include "OpenGLManager.hpp"
#include "PartPlate.hpp"
#include "Plater.hpp"
#include "slic3r/GUI/Gizmos/GLGizmosManager.hpp"
#include "slic3r/GUI/MeshUtils.hpp"

namespace Slic3r {
namespace GUI {

namespace {

// Linear albedo of the bed where the path tracer sees it in reflections and indirect light; the
// bed itself is rasterized. Dark like the default plates, so that objects do not mirror a bright bed
// the viewer cannot see.
const std::array<float, 4> PLATE_ALBEDO = { 0.045f, 0.048f, 0.055f, 1.0f };

static const auto s_srgb_lut = []() {
    std::array<float, 256> lut;
    for (int i = 0; i < 256; ++i) {
        float c = float(i) / 255.0f;
        lut[size_t(i)] = (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
    }
    return lut;
}();

inline float srgb_to_linear(float c)
{
    int idx = std::clamp(int(std::lround(c * 255.0f)), 0, 255);
    return s_srgb_lut[size_t(idx)];
}

Vec4f to_linear_albedo(float r, float g, float b, float a = 1.0f)
{
    return Vec4f{srgb_to_linear(r), srgb_to_linear(g), srgb_to_linear(b), std::clamp(a, 0.0f, 1.0f)};
}

// Linear albedo of a filament color as the rasterizer shows it in Prepare, and libvgcode in Preview:
// near black lifted and a least opacity kept, see adjust_color_for_rendering().
Vec4f to_shown_albedo(const ColorRGBA& color, float alpha)
{
    const ColorRGBA shown = adjust_color_for_rendering(ColorRGBA(color.r(), color.g(), color.b(), alpha));
    return to_linear_albedo(shown.r(), shown.g(), shown.b(), shown.a());
}

Vec4f resolve_extruder_albedo(int extruder_id, const GLVolume* vol, const std::vector<ColorRGBA>& extruder_colors)
{
    float alpha = 1.0f;
    if (vol != nullptr)
        alpha = std::min(alpha, vol->color.a());
    if (!extruder_colors.empty() && extruder_id > 0) {
        const int idx = std::clamp(extruder_id - 1, 0, int(extruder_colors.size()) - 1);
        const ColorRGBA& c = extruder_colors[size_t(idx)];
        return to_shown_albedo(c, std::min(alpha, c.a()));
    }
    if (vol != nullptr)
        return to_shown_albedo(vol->color, alpha);
    if (!extruder_colors.empty()) {
        const ColorRGBA& c = extruder_colors.front();
        return to_shown_albedo(c, std::min(alpha, c.a()));
    }
    return to_linear_albedo(0.75f, 0.77f, 0.80f, alpha);
}

std::vector<PreviewFilamentColor> build_preview_filament_colors(
    libvgcode::EViewType view_type,
    const std::vector<ColorRGBA>& extruder_colors)
{
    const bool by_filament = (view_type == libvgcode::EViewType::Summary ||
                              view_type == libvgcode::EViewType::ColorPrint ||
                              view_type == libvgcode::EViewType::Tool);
    if (!by_filament || extruder_colors.empty())
        return {};
    std::vector<PreviewFilamentColor> out;
    out.reserve(extruder_colors.size());
    for (const ColorRGBA& c : extruder_colors) {
        const ColorRGBA shown = adjust_color_for_rendering(c);
        const auto clamp48 = [](float v) -> uint8_t {
            return std::max(static_cast<uint8_t>(v * 255.0f), uint8_t(48));
        };
        const Vec4f lin = to_linear_albedo(shown.r(), shown.g(), shown.b(), 1.0f);
        out.push_back({ {clamp48(shown.r()), clamp48(shown.g()), clamp48(shown.b())},
                        Vec3f{lin.x(), lin.y(), lin.z()} });
    }
    return out;
}

Vec3f resolve_preview_linear_rgb(
    const std::vector<PreviewFilamentColor>& filament_colors,
    uint8_t extruder_id,
    uint8_t r, uint8_t g, uint8_t b)
{
    // libvgcode::convert() clamps every RGB channel to >= 48/255, desaturating vivid filaments
    // compared to Prepare. When the libvgcode color matches the clamped extruder color, use the
    // unclamped Prepare linear RGB; custom M600 colors and non-filament views keep libvgcode's RGB.
    if (size_t(extruder_id) < filament_colors.size()) {
        const auto& entry = filament_colors[size_t(extruder_id)];
        if (std::abs(int(r) - int(entry.clamped_rgb[0])) <= 1 &&
            std::abs(int(g) - int(entry.clamped_rgb[1])) <= 1 &&
            std::abs(int(b) - int(entry.clamped_rgb[2])) <= 1)
            return entry.linear_rgb;
    }
    const Vec4f lin = to_linear_albedo(float(r) / 255.0f, float(g) / 255.0f, float(b) / 255.0f, 1.0f);
    return {lin.x(), lin.y(), lin.z()};
}

// Draws the [0, u] x [0, v] corner of a texture, its first row on top, over the whole viewport with
// the flat_texture shader, leaving the blend state set by the caller untouched. quad is the canvas'
// full-screen quad, texture coordinates [0, 1] from its bottom left corner: it is stretched so that
// the corner fills the viewport.
void render_pathtrace_fullscreen_texture(GLModel& quad, unsigned int tex_id, float u, float v)
{
    GLShaderProgram* shader = wxGetApp().get_shader("flat_texture");
    if (shader == nullptr || tex_id == 0 || !quad.is_initialized() || u <= 0.0f || v <= 0.0f)
        return;

    Transform3d stretch = Transform3d::Identity();
    stretch.translate(Vec3d(1.0 / u - 1.0, 1.0 - 1.0 / v, 0.0));
    stretch.scale(Vec3d(1.0 / u, -1.0 / v, 1.0));

    // The vertical flip turns the quad's back to the viewer.
    const GLboolean cull_face = ::glIsEnabled(GL_CULL_FACE);
    glsafe(::glDisable(GL_CULL_FACE));
    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, (GLuint)tex_id));
    shader->start_using();
    shader->set_uniform("view_model_matrix", stretch);
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    quad.render();
    shader->stop_using();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    if (cull_face)
        glsafe(::glEnable(GL_CULL_FACE));
}

// Draws the [0, active_size] top-left sub-rect of a display texture over the whole viewport with the
// dedicated pathtrace_composite shader (UV-clamped bilinear or 5-tap Catmull-Rom bicubic upscale and
// exact color scaling), falling back to flat_texture if the shader is unavailable.
void render_pathtrace_composite_texture(GLModel& quad,
                                        unsigned int tex_id,
                                        const std::array<unsigned int, 2>& active_size,
                                        const std::array<unsigned int, 2>& tex_extent,
                                        bool use_bicubic,
                                        float color_scale)
{
    if (tex_id == 0 || !quad.is_initialized() || active_size[0] == 0 || active_size[1] == 0)
        return;

    GLShaderProgram* shader = wxGetApp().get_shader("pathtrace_composite");
    if (shader != nullptr && shader->is_building())
        shader->poll_build();
    if (shader == nullptr || shader->is_building() || shader->get_id() == 0) {
        const float u = float(active_size[0]) / float(std::max(1u, tex_extent[0]));
        const float v = float(active_size[1]) / float(std::max(1u, tex_extent[1]));
        render_pathtrace_fullscreen_texture(quad, tex_id, u, v);
        return;
    }

    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, (GLuint)tex_id));
    shader->start_using();
    shader->set_uniform("view_model_matrix", Transform3d::Identity());
    shader->set_uniform("projection_matrix", Transform3d::Identity());
    shader->set_uniform("tex", 0);
    shader->set_uniform("u_active_size", Vec2f(float(active_size[0]), float(active_size[1])));
    shader->set_uniform("u_tex_extent", Vec2f(float(std::max(1u, tex_extent[0])), float(std::max(1u, tex_extent[1]))));
    shader->set_uniform("u_use_bicubic", use_bicubic ? 1 : 0);
    shader->set_uniform("u_color_scale", color_scale);
    quad.render();
    shader->stop_using();
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
}

// The user chose path tracing, so say why the rasterizer is showing the scene instead.
void notify_pathtrace_fallback()
{
    wxGetApp().plater()->get_notification_manager()->push_notification(
        _u8L("This scene needs more memory than is available for path tracing. It is shown with the regular renderer until it changes."));
}

// What a BLAS is shared by: a part has one mesh for all the instances of its object, from the ID of its
// ModelVolume, while each wipe tower, without one, is on its own.
std::pair<size_t, size_t> pathtrace_part_key(const GLVolume& volume)
{
    return volume.is_wipe_tower ? volume.geometry_id : std::make_pair(volume.geometry_id.first, size_t(0));
}

// A vertex id as the bits of the float the GPU triangle carries it in.
float vertex_id_bits(uint32_t vertex_id)
{
    float bits;
    std::memcpy(&bits, &vertex_id, sizeof(float));
    return bits;
}

// Whether the view colors each move by a value of its own, so that collinear moves can differ in color.
// No default: a new view has to be sorted in here.
bool view_colored_per_move(libvgcode::EViewType view_type)
{
    switch (view_type) {
    case libvgcode::EViewType::Speed:
    case libvgcode::EViewType::ActualSpeed:
    case libvgcode::EViewType::VolumetricFlowRate:
    case libvgcode::EViewType::ActualVolumetricFlowRate:
    case libvgcode::EViewType::FanSpeed:
    case libvgcode::EViewType::Temperature:
    case libvgcode::EViewType::PressureAdvance:
    case libvgcode::EViewType::Acceleration:
    case libvgcode::EViewType::Jerk:
    case libvgcode::EViewType::Overhang:
        return true;
    case libvgcode::EViewType::Summary:
    case libvgcode::EViewType::FeatureType:
    case libvgcode::EViewType::ColorPrint:
    case libvgcode::EViewType::Height:
    case libvgcode::EViewType::Width:
    case libvgcode::EViewType::LayerTimeLinear:
    case libvgcode::EViewType::LayerTimeLogarithmic:
    case libvgcode::EViewType::Tool:
    case libvgcode::EViewType::COUNT:
        break;
    }
    return false;
}

void combine_matrix(size_t& seed, const Transform3d& transform)
{
    const auto& matrix = transform.matrix();
    boost::hash_range(seed, matrix.data(), matrix.data() + matrix.size());
}

// Whether OpenGL reported running out of memory since it was last asked. glsafe() only asks in debug
// builds.
bool gl_out_of_memory()
{
    bool out_of_memory = false;
    for (GLenum error = ::glGetError(); error != GL_NO_ERROR; error = ::glGetError())
        out_of_memory = out_of_memory || error == GL_OUT_OF_MEMORY;
    return out_of_memory;
}

// Whether the GPU has the memory for an allocation, whatever errors came before it. The allocation
// goes without glsafe(), at whose error a debug build would stop.
template<typename Allocate>
bool gl_allocates(Allocate&& allocate)
{
    gl_out_of_memory();
    allocate();
    return !gl_out_of_memory();
}

// Stores a buffer of the scene on the GPU, false if it has no memory for it.
bool upload_storage_buffer(unsigned int& buffer, size_t size, const void* data, GLenum usage)
{
    if (buffer == 0)
        glsafe(::glGenBuffers(1, &buffer));
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer));
    return gl_allocates([&]() { ::glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(size), data, usage); });
}

bool upload_km_palette_buffer(unsigned int& buffer, const std::vector<std::array<float, 4>>& materials)
{
    std::vector<PathTraceGpuKmEntry> km;
    km.reserve(std::max<size_t>(materials.size(), 1));
    if (materials.empty()) {
        km.push_back(compute_path_trace_km_entry(0.72f, 0.72f, 0.72f));
    } else {
        for (const std::array<float, 4>& m : materials)
            km.push_back(compute_path_trace_km_entry(m[0], m[1], m[2]));
    }
    return upload_storage_buffer(buffer, km.size() * sizeof(PathTraceGpuKmEntry), km.data(), GL_DYNAMIC_DRAW);
}

struct PackedMaterialKey {
    uint32_t r{0};
    uint32_t g{0};
    uint32_t b{0};
    uint32_t meta{0};
    uint32_t alpha{0};
    uint32_t ext_tag{UINT32_MAX};

    bool operator==(const PackedMaterialKey& o) const
    {
        return r == o.r && g == o.g && b == o.b && meta == o.meta && alpha == o.alpha && ext_tag == o.ext_tag;
    }
};

uint32_t normalized_float_bits(float f)
{
    if (f == 0.0f)
        return 0u;
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

float pack_shading_meta(float roughness, int sss_mode, bool is_marker)
{
    return roughness + 2.0f * float(sss_mode) + (is_marker ? 8.0f : 0.0f);
}

PackedMaterialKey make_material_key(const std::array<float, 4>& rgba_meta, float alpha, uint32_t ext_tag = UINT32_MAX)
{
    return {
        normalized_float_bits(rgba_meta[0]),
        normalized_float_bits(rgba_meta[1]),
        normalized_float_bits(rgba_meta[2]),
        normalized_float_bits(rgba_meta[3]),
        normalized_float_bits(alpha),
        ext_tag
    };
}

// Open-addressed deduplicating palette builder with a 1-entry inline hot cache for runs of identical extrusions.
class MaterialPaletteBuilder
{
public:
    explicit MaterialPaletteBuilder(size_t initial_buckets = 1024) : m_slots(initial_buckets, UINT32_MAX) {}

    uint32_t add(const std::array<float, 4>& rgba_meta, float alpha = 1.0f, uint32_t rep_vid = UINT32_MAX, uint32_t ext_tag = UINT32_MAX)
    {
        const PackedMaterialKey k = make_material_key(rgba_meta, alpha, ext_tag);
        if (m_has_last && k == m_last_key)
            return m_last_id;
        if (m_materials.size() * 2 >= m_slots.size())
            rehash(m_slots.size() * 2);
        const size_t mask = m_slots.size() - 1;
        size_t pos = size_t(hash_key(k)) & mask;
        while (m_slots[pos] != UINT32_MAX) {
            const uint32_t existing = m_slots[pos];
            if (m_keys[existing] == k) {
                m_last_key = k;
                m_last_id = existing;
                m_has_last = true;
                return existing;
            }
            pos = (pos + 1) & mask;
        }
        const uint32_t id = uint32_t(m_materials.size());
        m_keys.push_back(k);
        m_materials.push_back(rgba_meta);
        m_alphas.push_back(alpha);
        m_rep_vids.push_back(rep_vid);
        m_ext_tags.push_back(ext_tag);
        m_slots[pos] = id;
        m_last_key = k;
        m_last_id = id;
        m_has_last = true;
        return id;
    }

    const std::vector<std::array<float, 4>>& materials() const { return m_materials; }
    std::vector<std::array<float, 4>> take_materials() { return std::move(m_materials); }
    std::vector<float> take_alphas() { return std::move(m_alphas); }
    std::vector<uint32_t> take_rep_vids() { return std::move(m_rep_vids); }
    std::vector<uint32_t> take_ext_tags() { return std::move(m_ext_tags); }

private:
    static uint64_t hash_key(const PackedMaterialKey& k)
    {
        uint64_t h = uint64_t(k.r) * 0x9E3779B97F4A7C15ull ^ uint64_t(k.g) * 0xBF58476D1CE4E5B9ull;
        h ^= uint64_t(k.b) * 0x94D049BB133111EBull ^ (uint64_t(k.meta) << 32) ^ uint64_t(k.alpha);
        h ^= uint64_t(k.ext_tag) * 0x517CC1B727220A95ull;
        h ^= h >> 30;
        return h;
    }

    void rehash(size_t new_cap)
    {
        m_slots.assign(new_cap, UINT32_MAX);
        const size_t mask = new_cap - 1;
        for (uint32_t i = 0; i < uint32_t(m_keys.size()); ++i) {
            size_t pos = size_t(hash_key(m_keys[i])) & mask;
            while (m_slots[pos] != UINT32_MAX)
                pos = (pos + 1) & mask;
            m_slots[pos] = i;
        }
    }

    std::vector<uint32_t> m_slots;
    std::vector<PackedMaterialKey> m_keys;
    std::vector<std::array<float, 4>> m_materials;
    std::vector<float> m_alphas;
    std::vector<uint32_t> m_rep_vids;
    std::vector<uint32_t> m_ext_tags;
    PackedMaterialKey m_last_key{};
    uint32_t m_last_id{0};
    bool m_has_last{false};
};

struct PaletteEntrySpec
{
    std::array<float, 4> rgba_meta{};
    float alpha{1.0f};
    uint32_t rep_vid{UINT32_MAX};
    uint32_t ext_tag{UINT32_MAX};
};

struct PaletteChunkSlice
{
    size_t offset{0};
    size_t count{0};
    std::vector<std::array<float, 4>> local_mats;
    std::vector<float> local_alphas;
    std::vector<uint32_t> local_rep_vids;
    std::vector<uint32_t> local_ext_tags;
};

template<typename EntryFn>
void pack_palette_chunks(size_t base_offset,
                         size_t count,
                         EntryFn&& entry_fn,
                         std::vector<uint32_t>& indices,
                         std::vector<PaletteChunkSlice>& out_slices)
{
    if (count == 0)
        return;
    constexpr size_t CHUNK = 65536;
    const size_t num_chunks = (count + CHUNK - 1) / CHUNK;
    const size_t slice_base = out_slices.size();
    out_slices.resize(slice_base + num_chunks);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_chunks),
        [&](const tbb::blocked_range<size_t>& crange) {
            for (size_t c = crange.begin(); c < crange.end(); ++c) {
                const size_t beg = c * CHUNK;
                const size_t end = std::min(count, beg + CHUNK);
                MaterialPaletteBuilder builder(256);
                for (size_t i = beg; i < end; ++i) {
                    const PaletteEntrySpec spec = entry_fn(i);
                    indices[base_offset + i] = builder.add(spec.rgba_meta, spec.alpha, spec.rep_vid, spec.ext_tag);
                }
                PaletteChunkSlice& slice = out_slices[slice_base + c];
                slice.offset = base_offset + beg;
                slice.count = end - beg;
                slice.local_mats = builder.take_materials();
                slice.local_alphas = builder.take_alphas();
                slice.local_rep_vids = builder.take_rep_vids();
                slice.local_ext_tags = builder.take_ext_tags();
            }
        });
}

void finalize_palette_slices(const std::vector<PaletteChunkSlice>& slices,
                             std::vector<std::array<float, 4>>& materials,
                             std::vector<float>& alphas,
                             std::vector<uint32_t>& rep_vids,
                             std::vector<uint32_t>& indices)
{
    materials.clear();
    alphas.clear();
    rep_vids.clear();
    if (slices.empty())
        return;
    MaterialPaletteBuilder global_builder(2048);
    std::vector<std::vector<uint32_t>> remap(slices.size());
    for (size_t s = 0; s < slices.size(); ++s) {
        const auto& local_mats = slices[s].local_mats;
        const auto& local_alphas = slices[s].local_alphas;
        const auto& local_rep_vids = slices[s].local_rep_vids;
        const auto& local_ext_tags = slices[s].local_ext_tags;
        remap[s].resize(local_mats.size());
        for (size_t li = 0; li < local_mats.size(); ++li)
            remap[s][li] = global_builder.add(local_mats[li], local_alphas[li], local_rep_vids[li], local_ext_tags[li]);
    }
    materials = global_builder.take_materials();
    alphas = global_builder.take_alphas();
    rep_vids = global_builder.take_rep_vids();

    tbb::parallel_for(tbb::blocked_range<size_t>(0, slices.size()),
        [&](const tbb::blocked_range<size_t>& srange) {
            for (size_t s = srange.begin(); s < srange.end(); ++s) {
                const size_t off = slices[s].offset;
                const size_t cnt = slices[s].count;
                const auto& r = remap[s];
                for (size_t i = 0; i < cnt; ++i)
                    indices[off + i] = r[indices[off + i]];
            }
        });
}

uint32_t preview_extruder_palette_tag(libvgcode::EViewType view_type, const libvgcode::PathVertex& v)
{
    if (view_type == libvgcode::EViewType::Tool)
        return uint32_t(v.extruder_id);
    if (view_type == libvgcode::EViewType::Summary)
        return (uint32_t(v.extruder_id) << 16) | uint32_t(v.color_id & 0xFFFFu);
    return UINT32_MAX;
}

bool is_preview_palette_by_extruder(libvgcode::EViewType view_type,
                                    const std::vector<libvgcode::PathVertex>& vertices,
                                    const std::vector<std::array<float, 4>>& materials,
                                    const std::vector<uint32_t>& rep_vids)
{
    if (view_type != libvgcode::EViewType::Tool && view_type != libvgcode::EViewType::Summary)
        return false;
    if (materials.empty() || materials.size() != rep_vids.size())
        return false;
    std::set<uint32_t> seen_tags;
    for (size_t m = 0; m < rep_vids.size(); ++m) {
        const uint32_t vid = rep_vids[m];
        if (vid == UINT32_MAX)
            continue;
        if (vid >= vertices.size())
            return false;
        const auto& v = vertices[vid];
        if (v.is_option() || v.is_travel() || v.is_wipe() || materials[m][3] >= 8.0f)
            continue;
        const uint32_t tag = preview_extruder_palette_tag(view_type, v);
        if (!seen_tags.insert(tag).second)
            return false;
    }
    return true;
}

// Triangles of a plate's surface, tagged as the bed: the path tracer only bounces light off it, the
// rasterizer draws it.
std::vector<PathTraceTriangle> plate_triangles_for_pathtrace(const PartPlate& plate)
{
    const ExPolygon plate_polygon(Polygon::new_scale(plate.get_shape()));
    const std::vector<Vec3d> plate_surface = triangulate_expolygon_3d(plate_polygon, -0.03f, NORMALS_UP);
    const Vec4f plate_marker{-2.0f, 0.42f, 0.48f, 1.0f};
    std::vector<PathTraceTriangle> triangles;
    triangles.reserve(plate_surface.size() / 3);
    for (size_t i = 0; i + 2 < plate_surface.size(); i += 3) {
        PathTraceTriangle triangle;
        triangle.a = plate_surface[i].cast<float>();
        triangle.b = plate_surface[i + 1].cast<float>();
        triangle.c = plate_surface[i + 2].cast<float>();
        triangle.albedo = plate_marker;
        triangles.push_back(std::move(triangle));
    }
    return triangles;
}

// Subsurface scattering family of a filament type: -1 for filled filaments (carbon, glass, wood,
// metal), which do not scatter, otherwise the sss mode the type scatters with, 0 if unknown.
int filament_sss_family(std::string filament_type)
{
    for (char& c : filament_type)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const auto contains_any = [&filament_type](std::initializer_list<const char*> tokens) {
        for (const char* t : tokens) {
            if (filament_type.find(t) != std::string::npos)
                return true;
        }
        return false;
    };
    if (contains_any({"CF", "GF", "CARBON", "GLASS", "WOOD", "METAL"}))
        return -1;
    if (contains_any({"PA", "NYLON", "PP", "PEBA", "WAX"}))
        return 3;
    if (contains_any({"PET", "PCT", "TPU", "TPE", "PVA", "BVOH", "PC", "PMMA"}))
        return 2;
    if (contains_any({"PLA", "PHA"}))
        return 1;
    return 0;
}

// Subsurface scattering family of each extruder's filament. Reads the preset bundle, so it must run
// on the GUI thread, once per frame rather than per triangle.
std::vector<int> build_extruder_sss_families()
{
    std::vector<int> families;
    if (const PresetBundle* bundle = wxGetApp().preset_bundle) {
        families.reserve(bundle->filament_presets.size());
        for (const std::string& preset_name : bundle->filament_presets) {
            const Preset* preset = bundle->filaments.find_preset(preset_name, true);
            const std::string type = preset != nullptr ? preset->config.get_filament_type() : std::string();
            families.push_back(filament_sss_family(type.empty() ? "PLA" : type));
        }
    }
    return families;
}

// SSS mode of a triangle: its extruder's filament family, unless the color is near black, which
// scatters nothing visible, or nearly opaque translucent, which scatters strongly.
int sss_mode_for_extruder(const std::vector<int>& families, size_t extruder_idx, float opacity, const Vec3f& linear_rgb)
{
    // An extruder without a preset falls back to PLA.
    const int family = extruder_idx < families.size() ? families[extruder_idx] : 1;
    // Test peak RGB channel rather than Rec.709 luminance so saturated blue filaments keep SSS enabled.
    const float max_channel = std::max({linear_rgb.x(), linear_rgb.y(), linear_rgb.z()});
    if (family < 0 || max_channel < 0.05f)
        return 0;
    if (opacity < 0.98f && opacity >= 0.85f)
        return 3;
    return family;
}

// The longest piece of a line in the BVH of the preview. A diagonal line has a box much larger than
// itself, which overlaps many others: limiting diagonal pieces to 4 mm shrinks the empty volume of
// the boxes up to 20 times, while lines along an axis run up to 20 mm.
float max_segment_length(const Vec3f& delta)
{
    const float len_sq = delta.squaredNorm();
    const float diag_factor = len_sq > 1e-6f ? std::clamp(2.0f * std::abs(delta.x() * delta.y()) / len_sq, 0.0f, 1.0f) : 0.0f;
    return 20.0f + (4.0f - 20.0f) * diag_factor;
}

// The options the rasterized preview draws as points, which the path tracer draws as double cones.
constexpr std::array<libvgcode::EOptionType, 7> PREVIEW_MARKER_OPTIONS = {
    libvgcode::EOptionType::Seams,       libvgcode::EOptionType::Retractions,  libvgcode::EOptionType::Unretractions,
    libvgcode::EOptionType::ToolChanges, libvgcode::EOptionType::ColorChanges, libvgcode::EOptionType::PausePrints,
    libvgcode::EOptionType::CustomGCodes };
// The opacity the triangles of a marker, travel or wipe carry: 2 plus how much nearer, in mm, the
// shader takes their hits than they are, the offset toward the eye the rasterizer gives them. They
// are opaque and cast no shadow.
float preview_overlay_opacity(const libvgcode::PathVertex& v)
{
    return 2.0f + (v.is_option() ? 0.1f : v.is_wipe() ? 0.05f : 0.0f);
}

// The path tracer's programs, which the shader manager builds in the background; nullptr where one is
// missing.
std::array<GLShaderProgram*, 3> pathtrace_shaders()
{
    return {
        wxGetApp().get_shader("pathtrace_compute_prepare"),
        wxGetApp().get_shader("pathtrace_compute_preview"),
        wxGetApp().get_shader("pathtrace_denoise")
    };
}

bool pathtrace_shaders_built()
{
    const std::array<GLShaderProgram*, 3> shaders = pathtrace_shaders();
    return std::all_of(shaders.begin(), shaders.end(),
                       [](const GLShaderProgram* s) { return s != nullptr && !s->is_building() && s->get_id() != 0; });
}

// The progressive passes dispatch the image in square tiles of this many pixels on each side.
constexpr uint32_t PT_TILE_SIZE = 128u;
static_assert(PT_TILE_SIZE % 8u == 0u && PT_TILE_SIZE % 4u == 0u);

// One side of the image of the progressive passes, at a share of the full render size.
uint32_t progressive_extent(uint32_t full, float scale)
{
    return std::clamp(uint32_t(std::lround(float(full) * scale)), 1u, full);
}

void close_shader_notification(NotificationType type)
{
    if (NotificationManager* notifications = wxGetApp().plater() != nullptr ? wxGetApp().plater()->get_notification_manager() : nullptr) {
        notifications->stop_delayed_notifications_of_type(type);
        notifications->close_notification_of_type(type);
    }
}

struct LazyShader {
    std::unique_ptr<GLShaderProgram> program;
    bool failed{false};
};

// Per-OpenGL-context working image and lazy-shader pool shared between canvases (Prepare and Preview),
// so only the two resolved display images stay per canvas while accumulation, denoiser, interactive,
// reprojection buffers, and lazily compiled compute shaders exist once per GL context and survive
// re-slices and scene clears.
struct SharedImagePool {
    unsigned int accumulation_image{0};
    unsigned int trans_accumulation_image{0};
    unsigned int aux_normal_depth_image{0};
    unsigned int aux_albedo_image{0};
    unsigned int moment_image{0};
    unsigned int layer_albedo_image{0};
    std::array<unsigned int, 2> layer_cache_size{0, 0};
    std::array<unsigned int, 4> denoise_images{0, 0, 0, 0};
    std::array<unsigned int, 2> full_size{0, 0};

    unsigned int interactive_display_image{0};
    unsigned int interactive_trans_display_image{0};
    std::array<unsigned int, 4> history_images{0, 0, 0, 0};
    unsigned int history_moment_image{0};
    unsigned int history_layer_albedo_image{0};
    std::array<unsigned int, 2> history_layer_size{0, 0};
    std::array<unsigned int, 2> interactive_size{0, 0};

    // Private linear-space prefiltered environment map (GL_R11F_G11F_B10F) and CPU-integrated L2 SH
    // irradiance/pi coefficients derived from Plater's sRGB env map (leaving Plater's texture untouched).
    unsigned int source_env_map_id{0};
    std::string source_env_map_setting;
    unsigned int linear_env_tex{0};
    std::array<Vec3f, 9> env_sh{};

    // Context-shared lazy path tracer compute shaders (Prepare and Preview keep separate opaque slots).
    LazyShader filament_layers_shader;
    LazyShader prepare_opaque_shader;
    LazyShader preview_opaque_shader;
    LazyShader opaque_filament_layers_shader;
    LazyShader layer_cache_read_shader;
    LazyShader opaque_layer_cache_read_shader;
    LazyShader layer_cache_filter_shader;
    LazyShader interactive_layer_walk_shader;
    LazyShader opaque_interactive_layer_walk_shader;
    LazyShader interactive_layer_read_shader;
    LazyShader opaque_interactive_layer_read_shader;
    LazyShader opacity_patch_shader;

    const PathTraceRenderer* owner{nullptr};
    std::vector<PathTraceRenderer*> renderers;
    std::vector<const PathTraceRenderer*> active_users;

    std::array<LazyShader*, 12> all_lazy_shaders()
    {
        return {
            &filament_layers_shader,
            &prepare_opaque_shader,
            &preview_opaque_shader,
            &opaque_filament_layers_shader,
            &layer_cache_read_shader,
            &opaque_layer_cache_read_shader,
            &layer_cache_filter_shader,
            &interactive_layer_walk_shader,
            &opaque_interactive_layer_walk_shader,
            &interactive_layer_read_shader,
            &opaque_interactive_layer_read_shader,
            &opacity_patch_shader
        };
    }

    void release_lazy_shaders(bool gl_current)
    {
        if (filament_layers_shader.program != nullptr && filament_layers_shader.program->is_building())
            close_shader_notification(NotificationType::PathTraceFilamentLayersBuilding);
        for (LazyShader* slot : all_lazy_shaders()) {
            if (gl_current)
                slot->program.reset();
            else
                (void) slot->program.release();
            slot->failed = false;
        }
    }

    void release_layer_cache_gl_resources()
    {
        if (layer_albedo_image != 0) {
            glsafe(::glDeleteTextures(1, &layer_albedo_image));
            layer_albedo_image = 0;
        }
        layer_cache_size = {0, 0};
        if (history_layer_albedo_image != 0) {
            glsafe(::glDeleteTextures(1, &history_layer_albedo_image));
            history_layer_albedo_image = 0;
        }
        history_layer_size = {0, 0};
    }

    void release_full_gl_resources()
    {
        release_layer_cache_gl_resources();
        for (unsigned int* tex : { &accumulation_image, &trans_accumulation_image,
                                   &aux_normal_depth_image, &aux_albedo_image, &moment_image,
                                   &denoise_images[0], &denoise_images[1],
                                   &denoise_images[2], &denoise_images[3] }) {
            if (*tex != 0) {
                glsafe(::glDeleteTextures(1, tex));
                *tex = 0;
            }
        }
        full_size = {0, 0};
        owner = nullptr;
    }

    void release_interactive_gl_resources()
    {
        for (unsigned int* tex : { &interactive_display_image, &interactive_trans_display_image,
                                   &history_images[0], &history_images[1],
                                   &history_images[2], &history_images[3],
                                   &history_moment_image, &history_layer_albedo_image }) {
            if (*tex != 0) {
                glsafe(::glDeleteTextures(1, tex));
                *tex = 0;
            }
        }
        history_layer_size = {0, 0};
        interactive_size = {0, 0};
        owner = nullptr;
    }

    void release_env_map_gl_resources()
    {
        if (linear_env_tex != 0) {
            glsafe(::glDeleteTextures(1, &linear_env_tex));
            linear_env_tex = 0;
        }
        source_env_map_id = 0;
        source_env_map_setting.clear();
        env_sh = {};
    }

    void release_gl_resources()
    {
        release_full_gl_resources();
        release_interactive_gl_resources();
        release_env_map_gl_resources();
    }
};

std::vector<std::pair<const void*, SharedImagePool>>& shared_image_pools()
{
    static auto* pools = new std::vector<std::pair<const void*, SharedImagePool>>();
    return *pools;
}

SharedImagePool* find_shared_pool(const void* key)
{
    if (key == nullptr)
        return nullptr;
    for (auto& [k, pool] : shared_image_pools()) {
        if (k == key)
            return &pool;
    }
    return nullptr;
}

SharedImagePool* register_renderer_in_pool(const void* key, PathTraceRenderer* renderer)
{
    if (key == nullptr || renderer == nullptr)
        return nullptr;
    auto& pools = shared_image_pools();
    SharedImagePool* found = find_shared_pool(key);
    if (found == nullptr) {
        pools.emplace_back(key, SharedImagePool{});
        found = &pools.back().second;
    }
    if (std::find(found->renderers.begin(), found->renderers.end(), renderer) == found->renderers.end())
        found->renderers.push_back(renderer);
    return found;
}

void unregister_renderer_from_pool(const void* key, const PathTraceRenderer* renderer, bool gl_current = false)
{
    if (key == nullptr || renderer == nullptr)
        return;
    auto& pools = shared_image_pools();
    for (size_t i = 0; i < pools.size(); ++i) {
        if (pools[i].first != key)
            continue;
        SharedImagePool& pool = pools[i].second;
        if (pool.owner == renderer)
            pool.owner = nullptr;
        pool.active_users.erase(std::remove(pool.active_users.begin(), pool.active_users.end(), renderer), pool.active_users.end());
        pool.renderers.erase(std::remove(pool.renderers.begin(), pool.renderers.end(), renderer), pool.renderers.end());
        if (pool.renderers.empty()) {
            if (gl_current)
                pool.release_gl_resources();
            pool.release_lazy_shaders(gl_current);
            pools.erase(pools.begin() + std::ptrdiff_t(i));
        }
        return;
    }
}

GLShaderProgram* poll_shared_lazy_shader(GLCanvas3D& canvas, LazyShader& slot, const char* name, const char* filename,
                                         std::initializer_list<std::string_view> defines,
                                         bool schedule_frame = true,
                                         std::optional<NotificationType> building_notification = std::nullopt)
{
    if (slot.program == nullptr && !slot.failed) {
        GLShaderProgram::ShaderFilenames filenames{};
        filenames[static_cast<size_t>(GLShaderProgram::EShaderType::Compute)] = filename;
        auto shader = std::make_unique<GLShaderProgram>();
        if (shader->start_init_from_files(name, filenames, defines)) {
            slot.program = std::move(shader);
            // Only a build that takes a while is worth a notification (skip if loaded from binary cache).
            if (building_notification.has_value() && slot.program->is_building()) {
                if (NotificationManager* notifications = wxGetApp().plater() != nullptr ? wxGetApp().plater()->get_notification_manager() : nullptr)
                    notifications->push_delayed_notification(*building_notification, [] { return true; }, 500, 0);
            }
        } else {
            slot.failed = true;
        }
    }
    if (slot.program != nullptr && slot.program->is_building()) {
        if (!slot.program->poll_build()) {
            if (schedule_frame)
                canvas.schedule_extra_frame(100);
            return nullptr;
        }
        if (building_notification.has_value())
            close_shader_notification(*building_notification);
        if (slot.program->get_id() == 0) {
            slot.program.reset();
            slot.failed = true;
        }
    }
    return slot.program.get();
}

bool allocate_texture_2d(unsigned int& tex, uint32_t width, uint32_t height, GLint internal_format, GLenum type, GLint filter)
{
    if (tex == 0)
        glsafe(::glGenTextures(1, &tex));
    glsafe(::glBindTexture(GL_TEXTURE_2D, tex));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
    const GLenum format = (internal_format == GL_R32F || internal_format == GL_R16F) ? GL_RED
                        : (internal_format == GL_RG32F || internal_format == GL_RG16F) ? GL_RG
                        : GL_RGBA;
    return gl_allocates([&]() {
        ::glTexImage2D(GL_TEXTURE_2D, 0, internal_format, GLsizei(width), GLsizei(height), 0, format, type, nullptr);
    });
}

bool pool_needs_realloc(const std::array<unsigned int, 2>& cur_size, uint32_t req_w, uint32_t req_h)
{
    return cur_size[0] == 0 || cur_size[1] == 0 ||
           cur_size[0] < req_w || cur_size[1] < req_h ||
           cur_size[0] > req_w + req_w / 4u || cur_size[1] > req_h + req_h / 4u;
}

// Integrates L2 Spherical Harmonics (irradiance / pi) in world Z-up space from an equirectangular
// linear RGB image matching pathtrace.comp:env_map_uv() (v = 0 at +Z, u = atan(y, x)/(2*pi) + 0.5).
// Returned coefficients are pre-multiplied by basis and Ramamoorthi-Hanrahan (A_l / pi) constants
// for direct 9-FMA evaluation in pathtrace.comp:sky_irradiance().
std::array<Vec3f, 9> integrate_equirect_env_sh(const std::vector<Vec3f>& linear_rgb, int width, int height)
{
    std::array<Vec3f, 9> sh{};
    for (Vec3f& v : sh)
        v = Vec3f::Zero();
    if (width <= 0 || height <= 0 || linear_rgb.size() < size_t(width) * size_t(height))
        return sh;

    std::array<Vec3d, 9> acc{};
    for (Vec3d& v : acc)
        v = Vec3d::Zero();

    const double d_phi = (2.0 * PI) / double(width);
    const double d_theta = PI / double(height);
    std::vector<double> cos_phi(static_cast<size_t>(width));
    std::vector<double> sin_phi(static_cast<size_t>(width));
    for (int x = 0; x < width; ++x) {
        const double u = (double(x) + 0.5) / double(width);
        const double phi = (u - 0.5) * 2.0 * PI;
        cos_phi[size_t(x)] = std::cos(phi);
        sin_phi[size_t(x)] = std::sin(phi);
    }

    double total_omega = 0.0;
    for (int y = 0; y < height; ++y) {
        const double v = (double(y) + 0.5) / double(height);
        const double theta = v * PI;
        const double sin_t = std::sin(theta);
        const double cos_t = std::cos(theta);
        const double row_omega = d_phi * d_theta * sin_t;
        total_omega += row_omega * double(width);
        const size_t row_off = size_t(y) * size_t(width);
        for (int x = 0; x < width; ++x) {
            const Vec3f& c = linear_rgb[row_off + size_t(x)];
            const Vec3d rad(double(c.x()) * row_omega, double(c.y()) * row_omega, double(c.z()) * row_omega);
            const double dx = sin_t * cos_phi[size_t(x)];
            const double dy = sin_t * sin_phi[size_t(x)];
            const double dz = cos_t;
            acc[0] += rad;
            acc[1] += rad * dy;
            acc[2] += rad * dz;
            acc[3] += rad * dx;
            acc[4] += rad * (dx * dy);
            acc[5] += rad * (dy * dz);
            acc[6] += rad * (3.0 * dz * dz - 1.0);
            acc[7] += rad * (dx * dz);
            acc[8] += rad * (dx * dx - dy * dy);
        }
    }

    const double norm = (total_omega > 1e-12) ? ((4.0 * PI) / total_omega) : 1.0;
    const std::array<double, 9> k = {
        1.0 / (4.0 * PI),
        1.0 / (2.0 * PI),
        1.0 / (2.0 * PI),
        1.0 / (2.0 * PI),
        15.0 / (16.0 * PI),
        15.0 / (16.0 * PI),
        5.0 / (64.0 * PI),
        15.0 / (16.0 * PI),
        15.0 / (64.0 * PI)
    };
    for (size_t i = 0; i < 9; ++i)
        sh[i] = (acc[i] * (norm * k[i])).cast<float>();
    return sh;
}

// Downsamples an equirectangular linear RGB image to (dst_w, dst_h) via linear area box averaging.
std::vector<Vec3f> downsample_linear_equirect(const std::vector<Vec3f>& src, int src_w, int src_h, int dst_w, int dst_h)
{
    std::vector<Vec3f> dst(size_t(dst_w) * size_t(dst_h), Vec3f::Zero());
    const float sx = float(src_w) / float(dst_w);
    const float sy = float(src_h) / float(dst_h);
    for (int y = 0; y < dst_h; ++y) {
        const int y0 = std::clamp(int(std::floor(float(y) * sy)), 0, src_h - 1);
        const int y1 = std::clamp(int(std::ceil(float(y + 1) * sy)), y0 + 1, src_h);
        for (int x = 0; x < dst_w; ++x) {
            const int x0 = std::clamp(int(std::floor(float(x) * sx)), 0, src_w - 1);
            const int x1 = std::clamp(int(std::ceil(float(x + 1) * sx)), x0 + 1, src_w);
            Vec3f sum = Vec3f::Zero();
            int count = 0;
            for (int yy = y0; yy < y1; ++yy) {
                const size_t row = size_t(yy) * size_t(src_w);
                for (int xx = x0; xx < x1; ++xx) {
                    sum += src[row + size_t(xx)];
                    ++count;
                }
            }
            dst[size_t(y) * size_t(dst_w) + size_t(x)] = (count > 0) ? Vec3f(sum / float(count)) : Vec3f(Vec3f::Zero());
        }
    }
    return dst;
}

// Lazily reads back Plater's sRGB env map (leaving Plater's texture untouched), integrates linear
// L2 SH irradiance/pi coefficients on CPU, and uploads a private linear GL_R11F_G11F_B10F texture
// with linear-space prefiltered mipmaps so bright studio strips do not darken across mip levels.
bool prepare_linear_env_map(SharedImagePool& pool, unsigned int source_env_map_id, const std::string& env_map_setting)
{
    if (source_env_map_id == 0)
        return false;
    if (pool.linear_env_tex != 0 && pool.source_env_map_id == source_env_map_id && pool.source_env_map_setting == env_map_setting)
        return true;

    glsafe(::glActiveTexture(GL_TEXTURE6));
    glsafe(::glBindTexture(GL_TEXTURE_2D, source_env_map_id));
    GLint src_w = 0;
    GLint src_h = 0;
    glsafe(::glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &src_w));
    glsafe(::glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &src_h));
    if (src_w <= 0 || src_h <= 0) {
        glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
        glsafe(::glActiveTexture(GL_TEXTURE0));
        return false;
    }

    std::vector<uint8_t> rgba(size_t(src_w) * size_t(src_h) * 4u);
    glsafe(::glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data()));
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));

    std::array<float, 256> srgb_lut{};
    for (size_t i = 0; i < 256; ++i)
        srgb_lut[i] = std::pow(float(i) / 255.0f, 2.2f);

    const size_t pixel_count = size_t(src_w) * size_t(src_h);
    std::vector<Vec3f> src_linear(pixel_count);
    for (size_t i = 0; i < pixel_count; ++i) {
        src_linear[i] = Vec3f(srgb_lut[rgba[4u * i + 0u]],
                              srgb_lut[rgba[4u * i + 1u]],
                              srgb_lut[rgba[4u * i + 2u]]);
    }

    const std::array<Vec3f, 9> sh = integrate_equirect_env_sh(src_linear, src_w, src_h);

    int mip_w = std::min(int(src_w), 512);
    int mip_h = std::min(int(src_h), 256);
    std::vector<Vec3f> mip = (mip_w == src_w && mip_h == src_h)
        ? std::move(src_linear)
        : downsample_linear_equirect(src_linear, src_w, src_h, mip_w, mip_h);

    if (pool.linear_env_tex == 0)
        glsafe(::glGenTextures(1, &pool.linear_env_tex));
    glsafe(::glBindTexture(GL_TEXTURE_2D, pool.linear_env_tex));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE));
    glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0));

    int level = 0;
    bool ok = true;
    while (true) {
        ok = gl_allocates([&]() {
            ::glTexImage2D(GL_TEXTURE_2D, level, GL_R11F_G11F_B10F, GLsizei(mip_w), GLsizei(mip_h),
                           0, GL_RGB, GL_FLOAT, mip.data());
        });
        if (!ok || (mip_w == 1 && mip_h == 1))
            break;
        const int next_w = std::max(1, mip_w / 2);
        const int next_h = std::max(1, mip_h / 2);
        mip = downsample_linear_equirect(mip, mip_w, mip_h, next_w, next_h);
        mip_w = next_w;
        mip_h = next_h;
        ++level;
    }

    if (ok) {
        glsafe(::glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level));
        pool.source_env_map_id = source_env_map_id;
        pool.source_env_map_setting = env_map_setting;
        pool.env_sh = sh;
    } else {
        glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
        pool.release_env_map_gl_resources();
    }
    glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    glsafe(::glActiveTexture(GL_TEXTURE0));
    return ok;
}

} // namespace

bool PathTraceRenderer::is_available()
{
    // Before OpenGLManager::init_gl() runs (e.g. during MainFrame startup), GLAD function pointers
    // are still null and querying GL_VERSION through GLInfo::detect() would dereference nullptr.
    if (!OpenGLManager::get_gl_info().is_detected() || !wxGetApp().is_gl_version_greater_or_equal_to(4, 3))
        return false;
    // A program that failed to build has no id.
    const std::array<GLShaderProgram*, 3> shaders = pathtrace_shaders();
    return std::all_of(shaders.begin(), shaders.end(),
                       [](const GLShaderProgram* s) { return s != nullptr && (s->is_building() || s->get_id() != 0); });
}

void PathTraceRenderer::poll_shaders()
{
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key != nullptr ? m_shared_pool_key : static_cast<const void*>(m_canvas.m_context));
    if (!is_chosen()) {
        if (m_waiting_for_shaders)
            close_shader_notification(NotificationType::PathTraceBuilding);
        if (pool != nullptr && pool->filament_layers_shader.program != nullptr && pool->filament_layers_shader.program->is_building())
            close_shader_notification(NotificationType::PathTraceFilamentLayersBuilding);
        m_waiting_for_shaders = false;
        return;
    }
    for (GLShaderProgram* shader : pathtrace_shaders()) {
        if (shader != nullptr)
            shader->poll_build();
    }
    if (GLShaderProgram* composite = wxGetApp().get_shader("pathtrace_composite"); composite != nullptr && composite->is_building())
        composite->poll_build();
    if (pool != nullptr && pool->filament_layers_shader.program != nullptr && pool->filament_layers_shader.program->is_building()) {
        if (!pool->filament_layers_shader.program->poll_build()) {
            m_canvas.schedule_extra_frame(100);
        } else {
            close_shader_notification(NotificationType::PathTraceFilamentLayersBuilding);
            if (pool->filament_layers_shader.program->get_id() == 0) {
                pool->filament_layers_shader.program.reset();
                pool->filament_layers_shader.failed = true;
            }
        }
    }
    if (!pathtrace_shaders_built() && is_available()) {
        if (!m_waiting_for_shaders) {
            // Only a build that takes a while is worth a notification, one for all the canvases waiting.
            NotificationManager* notifications = wxGetApp().plater() != nullptr ? wxGetApp().plater()->get_notification_manager() : nullptr;
            if (notifications != nullptr && !notifications->has_notification_of_type(NotificationType::PathTraceBuilding)) {
                notifications->stop_delayed_notifications_of_type(NotificationType::PathTraceBuilding);
                notifications->push_delayed_notification(NotificationType::PathTraceBuilding, [] { return true; }, 500, 0);
            }
        }
        m_waiting_for_shaders = true;
        m_canvas.schedule_extra_frame(100);
    } else if (m_waiting_for_shaders) {
        m_waiting_for_shaders = false;
        close_shader_notification(NotificationType::PathTraceBuilding);
    }
}

bool PathTraceRenderer::is_chosen() const
{
    // Only these views of an FFF printer have a path traced branch in _render_scene().
    if ((m_canvas.m_canvas_type != GLCanvas3D::ECanvasType::CanvasView3D && m_canvas.m_canvas_type != GLCanvas3D::ECanvasType::CanvasPreview) ||
        m_canvas.current_printer_technology() != ptFFF)
        return false;
    const AppConfig* cfg = wxGetApp().app_config;
    return cfg != nullptr && cfg->get(SETTING_OPENGL_SHADING_MODEL) == "pathtrace" && m_canvas._is_realistic_view_enabled() && is_available();
}

bool PathTraceRenderer::is_selected() const
{
    return is_chosen() && pathtrace_shaders_built();
}

bool PathTraceRenderer::is_enabled() const
{
    if (!is_selected())
        return false;
    const GLGizmosManager::EType gizmo = m_canvas.m_gizmos.get_current_type();
    if (gizmo == GLGizmosManager::Seam ||
        gizmo == GLGizmosManager::FdmSupports ||
        gizmo == GLGizmosManager::FuzzySkin ||
        gizmo == GLGizmosManager::MmSegmentation ||
        gizmo == GLGizmosManager::PaintedModifier ||
        gizmo == GLGizmosManager::Cut)
        return false;
    // The layer height editor and X-Ray draw the objects through their own shaders, as the painting
    // gizmos do, and the cut gizmo colors the two halves of the object it cuts.
    if (m_canvas.m_picking_enabled && m_canvas.m_layers_editing.is_enabled() && m_canvas.m_layers_editing.last_object_id != -1 &&
        m_canvas.m_layers_editing.object_max_z() > 0.0f)
        return false;
    return !m_canvas._is_xray_view_active();
}

bool PathTraceRenderer::draws_volume(const GLVolume& volume)
{
    // A hidden object is drawn as a grey ghost, by the rasterizer.
    return !volume.is_modifier && volume.printable && volume.visible;
}

bool PathTraceRenderer::is_frame_final() const
{
    // A path traced frame is final once it has converged. An empty scene has nothing to converge.
    return !m_bvh_future.valid() && (m_volume_blas.empty() || m_gpu_samples > m_max_samples);
}

void PathTraceRenderer::stop_worker()
{
    if (m_bvh_cancel_token)
        m_bvh_cancel_token->store(true);
    if (m_bvh_future.valid())
        m_bvh_future.wait();
}

// Out of line, as the destructor: the shader programs are owned by the shared GL context pool.
PathTraceRenderer::PathTraceRenderer(GLCanvas3D& canvas) : m_canvas(canvas) {}

PathTraceRenderer::~PathTraceRenderer()
{
    unregister_renderer_from_pool(m_shared_pool_key, this, false);
}

// The program is built the first time the preference asks for it, which takes the driver seconds where it
// has not cached it. Where the driver builds in threads of its own, the path tracer renders without the walk
// until it is done, and a notification says so, instead of the view hanging.
GLShaderProgram* PathTraceRenderer::filament_layers_shader()
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    return poll_shared_lazy_shader(m_canvas, pool->filament_layers_shader, "pathtrace_compute_filament_layers", "430/pathtrace.comp",
                                   { std::string_view("PT_PREVIEW"), std::string_view("FILAMENT_LAYERS") },
                                   true, NotificationType::PathTraceFilamentLayersBuilding);
}

GLShaderProgram* PathTraceRenderer::opaque_shader(bool is_preview, bool filament_layers)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    LazyShader& slot = filament_layers ? pool->opaque_filament_layers_shader
                                       : (is_preview ? pool->preview_opaque_shader : pool->prepare_opaque_shader);
    const std::string_view mode_def = is_preview ? std::string_view("PT_PREVIEW") : std::string_view("PT_PREPARE");
    if (filament_layers) {
        return poll_shared_lazy_shader(m_canvas, slot, "pathtrace_compute_preview_layers_opaque", "430/pathtrace.comp",
                                       { mode_def, std::string_view("FILAMENT_LAYERS"), std::string_view("PT_OPAQUE_ONLY") });
    }
    return poll_shared_lazy_shader(m_canvas, slot, is_preview ? "pathtrace_compute_preview_opaque" : "pathtrace_compute_prepare_opaque", "430/pathtrace.comp",
                                   { mode_def, std::string_view("PT_OPAQUE_ONLY") });
}

GLShaderProgram* PathTraceRenderer::layer_cache_read_shader(bool opaque_only)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    LazyShader& slot = opaque_only ? pool->opaque_layer_cache_read_shader : pool->layer_cache_read_shader;
    if (opaque_only) {
        return poll_shared_lazy_shader(m_canvas, slot, "pathtrace_compute_preview_layer_cache_opaque", "430/pathtrace.comp",
                                       { std::string_view("PT_PREVIEW"), std::string_view("PT_LAYER_CACHE_READ"), std::string_view("PT_OPAQUE_ONLY") });
    }
    return poll_shared_lazy_shader(m_canvas, slot, "pathtrace_compute_preview_layer_cache", "430/pathtrace.comp",
                                   { std::string_view("PT_PREVIEW"), std::string_view("PT_LAYER_CACHE_READ") });
}

GLShaderProgram* PathTraceRenderer::layer_cache_filter_shader()
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    return poll_shared_lazy_shader(m_canvas, pool->layer_cache_filter_shader, "pathtrace_layer_filter", "430/pathtrace_layer_filter.comp", {}, false);
}

GLShaderProgram* PathTraceRenderer::interactive_layer_walk_shader(bool opaque_only)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    if (opaque_only) {
        return poll_shared_lazy_shader(m_canvas, pool->opaque_interactive_layer_walk_shader,
                                       "pathtrace_compute_preview_interactive_layer_walk_opaque", "430/pathtrace.comp",
                                       { std::string_view("PT_PREVIEW"), std::string_view("PT_INTERACTIVE_LAYER_WALK"),
                                         std::string_view("PT_OPAQUE_ONLY") });
    }
    return poll_shared_lazy_shader(m_canvas, pool->interactive_layer_walk_shader, "pathtrace_compute_preview_interactive_layer_walk", "430/pathtrace.comp",
                                   { std::string_view("PT_PREVIEW"), std::string_view("PT_INTERACTIVE_LAYER_WALK") });
}

GLShaderProgram* PathTraceRenderer::interactive_layer_read_shader(bool opaque_only)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    LazyShader& slot = opaque_only ? pool->opaque_interactive_layer_read_shader : pool->interactive_layer_read_shader;
    if (opaque_only) {
        return poll_shared_lazy_shader(m_canvas, slot, "pathtrace_compute_preview_interactive_layer_read_opaque", "430/pathtrace.comp",
                                       { std::string_view("PT_PREVIEW"), std::string_view("PT_LAYER_CACHE_READ"),
                                         std::string_view("PT_INTERACTIVE_LAYER_REPROJ"), std::string_view("PT_OPAQUE_ONLY") });
    }
    return poll_shared_lazy_shader(m_canvas, slot, "pathtrace_compute_preview_interactive_layer_read", "430/pathtrace.comp",
                                   { std::string_view("PT_PREVIEW"), std::string_view("PT_LAYER_CACHE_READ"),
                                     std::string_view("PT_INTERACTIVE_LAYER_REPROJ") });
}

GLShaderProgram* PathTraceRenderer::opacity_patch_shader(bool wait_ready)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return nullptr;
    GLShaderProgram* shader = poll_shared_lazy_shader(m_canvas, pool->opacity_patch_shader,
                                                      "pathtrace_opacity_patch", "430/pathtrace_opacity_patch.comp", {}, false);
    if (wait_ready && shader == nullptr && pool->opacity_patch_shader.program != nullptr && !pool->opacity_patch_shader.failed) {
        while (pool->opacity_patch_shader.program->is_building()) {
            if (pool->opacity_patch_shader.program->poll_build())
                break;
            std::this_thread::yield();
        }
        if (pool->opacity_patch_shader.program->get_id() == 0) {
            pool->opacity_patch_shader.program.reset();
            pool->opacity_patch_shader.failed = true;
            return nullptr;
        }
        shader = pool->opacity_patch_shader.program.get();
    }
    return shader;
}

void PathTraceRenderer::patch_triangle_opacities_gpu(const std::vector<float>& palette_opacities)
{
    if (m_gpu_prim_count == 0 || m_gpu_triangle_buffer == 0 || m_gpu_shading_buffer == 0 || palette_opacities.empty())
        return;
    GLShaderProgram* shader = opacity_patch_shader(true);
    if (shader == nullptr)
        return;

    upload_storage_buffer(m_gpu_opacity_palette_buffer,
                          palette_opacities.size() * sizeof(float),
                          palette_opacities.data(),
                          GL_DYNAMIC_DRAW);
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));

    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_gpu_triangle_buffer));
    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, m_gpu_shading_buffer));
    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, m_gpu_opacity_palette_buffer));

    shader->start_using();
    const int loc = shader->get_uniform_location("u_prim_count");
    if (loc >= 0)
        glsafe(::glUniform1ui(loc, GLuint(m_gpu_prim_count)));
    glsafe(::glDispatchCompute((GLuint(m_gpu_prim_count) + 255u) / 256u, 1, 1));
    glsafe(::glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT));
    shader->stop_using();

    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0));
    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0));
    glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, 0));
}

void PathTraceRenderer::filter_layer_albedo_cache(uint32_t width, uint32_t height)
{
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key);
    GLShaderProgram* shader = layer_cache_filter_shader();
    if (pool == nullptr || shader == nullptr || pool->layer_albedo_image == 0 || pool->denoise_images[0] == 0)
        return;

    shader->start_using();
    shader->set_uniform("image_size", std::array<int, 2>{int(width), int(height)});
    shader->set_uniform("layer_albedo_tex", 0);
    shader->set_uniform("normal_depth_tex", 1);
    shader->set_uniform("albedo_tex", 2);

    glsafe(::glActiveTexture(GL_TEXTURE0));
    glsafe(::glBindTexture(GL_TEXTURE_2D, pool->layer_albedo_image));
    glsafe(::glActiveTexture(GL_TEXTURE1));
    glsafe(::glBindTexture(GL_TEXTURE_2D, pool->aux_normal_depth_image));
    glsafe(::glActiveTexture(GL_TEXTURE2));
    glsafe(::glBindTexture(GL_TEXTURE_2D, pool->aux_albedo_image));
    glsafe(::glBindImageTexture(0, pool->denoise_images[0], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F));

    glsafe(::glDispatchCompute((width + 7u) / 8u, (height + 7u) / 8u, 1));
    glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));

    glsafe(::glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F));
    for (int i = 2; i >= 0; --i) {
        glsafe(::glActiveTexture(GL_TEXTURE0 + GLenum(i)));
        glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    }
    shader->stop_using();

    // Both layer_albedo_image and denoise_images[0] are full_size RGBA16F GL_NEAREST textures; swap
    // handles zero-copy instead of issuing glCopyImageSubData.
    if (pool->layer_cache_size == pool->full_size) {
        std::swap(pool->layer_albedo_image, pool->denoise_images[0]);
    } else {
        glsafe(::glCopyImageSubData(pool->denoise_images[0], GL_TEXTURE_2D, 0, 0, 0, 0,
                                    pool->layer_albedo_image, GL_TEXTURE_2D, 0, 0, 0, 0,
                                    GLsizei(width), GLsizei(height), 1));
        glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));
    }
    m_layer_cache_filtered = true;
}

bool PathTraceRenderer::has_gpu_resources() const
{
    return m_gpu_node_buffer != 0 || m_gpu_triangle_buffer != 0 ||
           m_gpu_shading_buffer != 0 || m_gpu_material_buffer != 0 || m_gpu_km_buffer != 0 ||
           m_gpu_opacity_palette_buffer != 0 || m_gpu_normal_buffer != 0 ||
           m_gpu_instance_buffer != 0 || m_gpu_tlas_buffer != 0 ||
           m_gpu_display_image != 0 || m_gpu_trans_display_image != 0 ||
           m_gpu_timer_queries[0] != 0;
}

void PathTraceRenderer::release_scene_gl_resources()
{
    m_layer_cache_filtered = false;
    m_gpu_prim_count = 0;
    if (m_gpu_node_buffer != 0 || m_gpu_triangle_buffer != 0 ||
        m_gpu_shading_buffer != 0 || m_gpu_material_buffer != 0 || m_gpu_km_buffer != 0 ||
        m_gpu_opacity_palette_buffer != 0 ||
        m_gpu_instance_buffer != 0 || m_gpu_tlas_buffer != 0 || m_gpu_normal_buffer != 0) {
        const unsigned int buffers[] = {
            m_gpu_node_buffer,
            m_gpu_triangle_buffer,
            m_gpu_shading_buffer,
            m_gpu_material_buffer,
            m_gpu_km_buffer,
            m_gpu_opacity_palette_buffer,
            m_gpu_instance_buffer,
            m_gpu_tlas_buffer,
            m_gpu_normal_buffer
        };
        glsafe(::glDeleteBuffers(9, buffers));
        m_gpu_normal_buffer = 0;
        m_gpu_node_buffer = 0;
        m_gpu_triangle_buffer = 0;
        m_gpu_shading_buffer = 0;
        m_gpu_material_buffer = 0;
        m_gpu_km_buffer = 0;
        m_gpu_opacity_palette_buffer = 0;
        m_gpu_instance_buffer = 0;
        m_gpu_tlas_buffer = 0;
    }
    if (m_gpu_display_image != 0) {
        glsafe(::glDeleteTextures(1, &m_gpu_display_image));
        m_gpu_display_image = 0;
    }
    if (m_gpu_trans_display_image != 0) {
        glsafe(::glDeleteTextures(1, &m_gpu_trans_display_image));
        m_gpu_trans_display_image = 0;
    }
    m_gpu_image_size = {0, 0};
    m_gpu_interactive_size = {0, 0};
    m_gpu_display_size = {0, 0};
    if (m_gpu_timer_queries[0] != 0) {
        glsafe(::glDeleteQueries(GLsizei(m_gpu_timer_queries.size()), m_gpu_timer_queries.data()));
        m_gpu_timer_queries.fill(0);
        m_gpu_timer_query_in_flight.fill(false);
        m_gpu_timer_query_idx = 0;
        ++m_gpu_timer_epoch;
    }
    if (SharedImagePool* pool = find_shared_pool(m_shared_pool_key)) {
        if (pool->owner == this)
            pool->owner = nullptr;
        pool->active_users.erase(std::remove(pool->active_users.begin(), pool->active_users.end(), this), pool->active_users.end());
        if (pool->active_users.empty())
            pool->release_gl_resources();
    }
    forget_uploads();
}

void PathTraceRenderer::release_gl_resources()
{
    release_scene_gl_resources();
    unregister_renderer_from_pool(m_shared_pool_key, this, true);
    m_shared_pool_key = nullptr;
}

void PathTraceRenderer::forget_uploads()
{
    m_gpu_scene_signature = 0;
    m_transform_signature = 0;
    m_requested_signature = 0;
    clear_and_shrink(m_gpu_instances);
    m_any_instance_partly_inside = false;
    m_any_instance_slice_error = false;
    m_prev_tiles_per_frame = 0;
    m_gpu_ms_per_tile = 0.0f;
    m_gpu_ms_per_tile_filter.clear();
    m_history.valid = false;
    m_just_resolved_in_step = false;
    m_sss_families_cached = false;
    m_cached_preview_layers_sig = 0;
    reset_accumulation();
}

void PathTraceRenderer::release_scene_only(bool gl_current)
{
    stop_worker();
    m_bvh_future = std::future<SceneBuildResult>();
    m_bvh_job_signature = 0;
    if (gl_current)
        release_scene_gl_resources();
    else
        forget_uploads();
    free_cpu_scene();
    m_geom_signature = 0;
    m_preview_color_signature = 0;
}

void PathTraceRenderer::prune_part_blas_cache()
{
    for (auto it = m_part_blas_cache.begin(); it != m_part_blas_cache.end(); ) {
        if (!it->second || it->second->mesh_guard.expired()) {
            if (it->second)
                m_part_blas_cache_bytes -= std::min(m_part_blas_cache_bytes, it->second->bytes);
            it = m_part_blas_cache.erase(it);
        } else {
            ++it;
        }
    }
    while (m_part_blas_cache_bytes > PART_BLAS_CACHE_MAX_BYTES && !m_part_blas_cache.empty()) {
        auto victim = m_part_blas_cache.begin();
        for (auto it = std::next(victim); it != m_part_blas_cache.end(); ++it) {
            if (it->second->lru_tick < victim->second->lru_tick)
                victim = it;
        }
        m_part_blas_cache_bytes -= std::min(m_part_blas_cache_bytes, victim->second->bytes);
        m_part_blas_cache.erase(victim);
    }
}

void PathTraceRenderer::release_scene(bool gl_current)
{
    release_scene_only(gl_current);
    m_part_blas_cache.clear();
    m_part_blas_cache_bytes = 0;
    if (!gl_current)
        return;
    // Check the shared pool before querying is_chosen(): during startup Plater::on_config_change()
    // calls reset_gcode_toolpaths() before GLAD is initialized, when no pool exists yet.
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key != nullptr ? m_shared_pool_key : static_cast<const void*>(m_canvas.m_context));
    if (pool == nullptr || is_chosen())
        return;
    // Free hidden canvases' scenes as soon as path tracing is turned off instead of holding their
    // VRAM until those tabs are next visited.
    const std::vector<PathTraceRenderer*> siblings = pool->renderers;
    for (PathTraceRenderer* other : siblings) {
        if (other != nullptr && other != this && !other->is_chosen() &&
            (other->has_gpu_resources() || other->m_geom_signature != 0 || other->m_bvh_future.valid())) {
            other->release_scene_only(true);
        }
    }
}

bool PathTraceRenderer::evict_other_scenes()
{
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key);
    if (pool == nullptr)
        return false;
    bool evicted = false;
    const std::vector<PathTraceRenderer*> siblings = pool->renderers;
    for (PathTraceRenderer* other : siblings) {
        if (other != nullptr && other != this && other->has_gpu_resources()) {
            other->release_scene_only(true);
            evicted = true;
        }
    }
    return evicted;
}

void PathTraceRenderer::free_cpu_scene()
{
    m_gpu_scene = PathTraceGpuScene();
    m_gpu_prim_count = 0;
    clear_and_shrink(m_gpu_materials);
    clear_and_shrink(m_gpu_material_alphas);
    clear_and_shrink(m_gpu_material_indices);
    clear_and_shrink(m_prepare_material_ext_id);
    clear_and_shrink(m_prepare_material_alpha);
    m_preview_palette_view_type = libvgcode::EViewType::COUNT;
    m_preview_palette_by_extruder = false;
    clear_and_shrink(m_preview_palette_rep_vid);
    m_scene_has_translucent = false;
    clear_and_shrink(m_volume_blas);
    clear_and_shrink(m_gpu_tri_vertex_id);
    clear_and_shrink(m_cached_sss_families);
    m_sss_families_cached = false;
    clear_and_shrink(m_cached_preview_layer_zs);
    m_cached_preview_layers_sig = 0;
    m_cached_preview_layers_sorted = false;
    m_prev_tiles_per_frame = 0;
}

const std::vector<double>& PathTraceRenderer::preview_layer_zs()
{
    const size_t layers_count = m_canvas.m_gcode_viewer.get_layers_count();
    if (m_cached_preview_layers_sig == 0 || m_cached_preview_layer_zs.size() != layers_count) {
        m_cached_preview_layer_zs = m_canvas.m_gcode_viewer.get_layers_zs();
        m_cached_preview_layers_sorted = !m_cached_preview_layer_zs.empty() &&
                                         std::is_sorted(m_cached_preview_layer_zs.begin(), m_cached_preview_layer_zs.end());
        m_cached_preview_layers_sig = (m_geom_signature != 0) ? m_geom_signature : 1;
    }
    return m_cached_preview_layer_zs;
}

void PathTraceRenderer::reset_accumulation()
{
    m_gpu_samples = 0;
    m_tile_cursor = 0;
    m_last_resolved_samples = 0;
    // The full resolution display image no longer shows this view.
    m_gpu_display_size = {0, 0};
    m_just_resolved_in_step = false;
    m_layer_cache_filtered = false;
    ++m_gpu_timer_epoch;
}

void PathTraceRenderer::render_fps_overlay(ImGuiWrapper& imgui) const
{
    if (m_gpu_display_image != 0) {
        const uint32_t display_spp = (m_gpu_samples <= 1) ? m_gpu_samples : (m_gpu_samples - 1);
        // The resolution of the progressive passes, where they render below the full render size.
        const std::string scale = m_progressive_scale < 1.0f ? ", " + std::to_string(int(std::lround(m_progressive_scale * 100.0f))) + "%" : "";
        if (m_gpu_samples >= m_max_samples + 1u) {
            imgui.text(std::string("PT: GPU [Converged: ") + std::to_string(m_max_samples) + " spp" + scale + "]");
        } else if (m_is_interactive) {
            imgui.text(std::string("PT: GPU [Interactive: 1 spp]"));
        } else {
            imgui.text(std::string("PT: GPU [") + std::to_string(display_spp) + " / " + std::to_string(m_max_samples) + " spp" + scale + "]");
        }
        if (!m_gpu_dispatch_full_res_ms.empty() || !m_gpu_dispatch_interactive_ms.empty()) {
            char time_buf[128];
            snprintf(time_buf, sizeof(time_buf), "PT GPU: Full %.2f ms | Orbit %.2f ms",
                     !m_gpu_dispatch_full_res_ms.empty() ? m_gpu_dispatch_full_res_ms.value() : m_gpu_dispatch_time_ms,
                     m_gpu_dispatch_interactive_ms.value());
            imgui.text(std::string(time_buf));
            // Keep the width of the widest times, so that the overlay does not resize as they change.
            const float reserved = ImGui::CalcTextSize("PT GPU: Full 000.00 ms | Orbit 000.00 ms").x;
            const float used = ImGui::CalcTextSize(time_buf).x;
            if (used < reserved) {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::Dummy(ImVec2(reserved - used, 0.0f));
            }
        }
    } else if (m_bvh_future.valid() || !m_volume_blas.empty()) {
        imgui.text(std::string("PT: GPU [Initializing]"));
    }
}

namespace {

struct ExpandedPreview
{
    std::vector<PathTraceBead> preview_beads;
    std::vector<uint32_t> source_bead_vertex_id;
    std::vector<float> source_bead_tag_z;
    std::vector<float> source_bead_role;
    std::vector<PathTraceTriangle> preview_triangles;
    std::vector<uint32_t> source_tri_vertex_id;
    std::vector<float> source_tri_tag_z;
    std::vector<float> source_tri_role;
    std::vector<float> source_tri_opacity;
};

template<typename RawPreviewData>
ExpandedPreview expand_raw_preview(const RawPreviewData& raw_data, const std::vector<int>& extruder_sss_families, const std::atomic<bool>* cancel_token)
{
    ExpandedPreview out;
    if (!raw_data.vertices || !raw_data.colors)
        return out;
    const auto& vertices = *raw_data.vertices;
    const auto& colors = *raw_data.colors;
    const size_t total_vertices = vertices.size();
    if (total_vertices <= 1 || colors.size() < total_vertices)
        return out;

    struct ToolpathSegment
    {
        Vec3f p0;
        Vec3f p1;
        float width;
        float height;
        uint32_t vertex_id;
        libvgcode::EGCodeExtrusionRole role;
        uint8_t extruder_id{0};
    };

    auto try_merge_collinear = [&](ToolpathSegment& prev,
                                   const libvgcode::PathVertex& next,
                                   const Vec3f& p0,
                                   const Vec3f& p1,
                                   const Vec3f& delta,
                                   float curr_len,
                                   float seg_max_len) -> bool {
        const auto& prev_v = vertices[prev.vertex_id];
        if (prev_v.extruder_id != next.extruder_id ||
            prev_v.layer_id != next.layer_id ||
            prev.role != next.role ||
            std::abs(prev.width - next.width) >= 1e-3f ||
            std::abs(prev.height - next.height) >= 1e-3f ||
            (prev.p1 - p0).squaredNorm() >= 1e-6f)
            return false;
        const Vec3f prev_vec = prev.p1 - prev.p0;
        const float prev_len = prev_vec.norm();
        if (prev_len <= 1e-5f || (prev_len + curr_len) > seg_max_len)
            return false;
        const Vec3f prev_dir = prev_vec / prev_len;
        const Vec3f curr_dir = delta / curr_len;
        if (prev_dir.dot(curr_dir) <= 0.99995f)
            return false;
        const Vec3f total_dir = (p1 - prev.p0).normalized();
        const float perp_dist_sq = ((prev.p1 - prev.p0) - (prev.p1 - prev.p0).dot(total_dir) * total_dir).squaredNorm();
        if (perp_dist_sq >= 1e-6f)
            return false;
        if (raw_data.merge_by_color) {
            const auto& prev_rgba = colors[prev.vertex_id];
            const auto& next_rgba = colors[&next - vertices.data()];
            if (prev_rgba[0] != next_rgba[0] || prev_rgba[1] != next_rgba[1] || prev_rgba[2] != next_rgba[2])
                return false;
        }
        prev.p1 = p1;
        return true;
    };

    constexpr size_t SEG_CHUNK = 32768;
    const size_t pair_count = total_vertices - 1;
    const size_t num_seg_chunks = (pair_count + SEG_CHUNK - 1) / SEG_CHUNK;
    struct SegmentChunk
    {
        std::vector<ToolpathSegment> segs;
        bool first_subdivided{false};
    };
    std::vector<SegmentChunk> seg_chunks(num_seg_chunks);
    std::atomic<bool> cancelled{false};

    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_seg_chunks, 1),
        [&](const tbb::blocked_range<size_t>& chunk_range) {
            for (size_t c = chunk_range.begin(); c < chunk_range.end(); ++c) {
                if (cancelled.load(std::memory_order_relaxed) ||
                    (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))) {
                    cancelled.store(true, std::memory_order_relaxed);
                    return;
                }
                const size_t i_begin = c * SEG_CHUNK;
                const size_t i_end = std::min(pair_count, i_begin + SEG_CHUNK);
                SegmentChunk& sc = seg_chunks[c];
                sc.segs.reserve(std::min<size_t>(SEG_CHUNK, i_end - i_begin));
                for (size_t i = i_begin; i < i_end; ++i) {
                    if ((i & 8191u) == 0u && cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)) {
                        cancelled.store(true, std::memory_order_relaxed);
                        return;
                    }
                    const auto& curr = vertices[i];
                    const auto& next = vertices[i + 1];
                    if (!curr.is_extrusion() || !next.is_extrusion() || next.width <= 0.0f || next.height <= 0.0f)
                        continue;
                    const size_t role_idx = size_t(next.role);
                    if (role_idx >= raw_data.role_visible.size() || !raw_data.role_visible[role_idx])
                        continue;
                    const float z_shift = 0.5f * next.height;
                    const Vec3f p0{curr.position[0], curr.position[1], curr.position[2] - z_shift};
                    const Vec3f p1{next.position[0], next.position[1], next.position[2] - z_shift};
                    const Vec3f delta = p1 - p0;
                    const float curr_len_sq = delta.squaredNorm();
                    if (curr_len_sq < 1e-8f)
                        continue;
                    const float curr_len = std::sqrt(curr_len_sq);
                    const float seg_max_len = max_segment_length(delta);

                    if (!sc.segs.empty() && curr_len < seg_max_len &&
                        try_merge_collinear(sc.segs.back(), next, p0, p1, delta, curr_len, seg_max_len))
                        continue;

                    if (curr_len > seg_max_len) {
                        if (sc.segs.empty())
                            sc.first_subdivided = true;
                        const int pieces = std::min(64, int(std::ceil(curr_len / seg_max_len)));
                        const Vec3f step = delta * (1.0f / float(pieces));
                        Vec3f sub_p0 = p0;
                        for (int p = 0; p < pieces; ++p) {
                            const Vec3f sub_p1 = (p + 1 == pieces) ? p1 : (p0 + step * float(p + 1));
                            sc.segs.push_back(ToolpathSegment{sub_p0, sub_p1, next.width, next.height, uint32_t(i + 1), next.role, next.extruder_id});
                            sub_p0 = sub_p1;
                        }
                    } else {
                        sc.segs.push_back(ToolpathSegment{p0, p1, next.width, next.height, uint32_t(i + 1), next.role, next.extruder_id});
                    }
                }
            }
        });

    if (cancelled.load(std::memory_order_relaxed) || (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)))
        return {};

    size_t total_segments = 0;
    for (const SegmentChunk& sc : seg_chunks)
        total_segments += sc.segs.size();
    std::vector<ToolpathSegment> segments;
    segments.reserve(total_segments);
    for (SegmentChunk& sc : seg_chunks) {
        if (sc.segs.empty())
            continue;
        size_t start_idx = 0;
        if (!segments.empty() && !sc.first_subdivided) {
            const ToolpathSegment& head = sc.segs.front();
            const Vec3f delta = head.p1 - head.p0;
            const float curr_len = delta.norm();
            const float seg_max_len = max_segment_length(delta);
            if (curr_len < seg_max_len &&
                try_merge_collinear(segments.back(), vertices[head.vertex_id], head.p0, head.p1, delta, curr_len, seg_max_len)) {
                start_idx = 1;
            }
        }
        segments.insert(segments.end(), sc.segs.begin() + std::ptrdiff_t(start_idx), sc.segs.end());
        std::vector<ToolpathSegment>().swap(sc.segs);
    }

    if (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed))
        return {};

    out.preview_beads.resize(segments.size());
    out.source_bead_vertex_id.resize(segments.size());
    out.source_bead_tag_z.resize(segments.size());
    out.source_bead_role.resize(segments.size());

    tbb::parallel_for(tbb::blocked_range<size_t>(0, segments.size(), 8192),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t s = range.begin(); s < range.end(); ++s) {
                const ToolpathSegment& seg = segments[s];
                const Vec4f def_lin = to_linear_albedo(0.75f, 0.77f, 0.80f, 1.0f);
                float seg_opacity = 1.0f;
                Vec3f seg_rgb{def_lin.x(), def_lin.y(), def_lin.z()};
                if (seg.vertex_id < colors.size()) {
                    const auto& rgba = colors[seg.vertex_id];
                    seg_rgb = resolve_preview_linear_rgb(raw_data.filament_colors, seg.extruder_id, rgba[0], rgba[1], rgba[2]);
                    seg_opacity = std::clamp(float(rgba[3]) / 255.0f, 0.0f, 1.0f);
                }
                const float roughness = 0.35f;
                const size_t ext_idx = (seg.extruder_id > 0) ? size_t(seg.extruder_id - 1) : 0;
                const int sss_mode = sss_mode_for_extruder(extruder_sss_families, ext_idx, seg_opacity, seg_rgb);
                const Vec3f lift{0.0f, 0.0f, seg.role == libvgcode::EGCodeExtrusionRole::Ironing ? 1e-3f : 0.0f};
                PathTraceBead bead;
                bead.p0 = seg.p0 + lift;
                bead.p1 = seg.p1 + lift;
                bead.width = std::max(seg.width, 0.02f);
                bead.height = std::max(seg.height, 0.02f);
                bead.albedo = Vec4f{seg_rgb.x(), seg_rgb.y(), seg_rgb.z(), seg_opacity};
                out.preview_beads[s] = bead;
                out.source_bead_vertex_id[s] = seg.vertex_id;
                out.source_bead_tag_z[s] = seg.p0.z() + 0.5f * seg.height;
                out.source_bead_role[s] = roughness + float(sss_mode) * 2.0f;
            }
        });

    struct TriBuf
    {
        std::vector<PathTraceTriangle> tris;
        std::vector<uint32_t> vertex_id;
        std::vector<float> tag_z;
        std::vector<float> role;
        std::vector<float> opacity;

        void push(const Vec3f& pA, const Vec3f& pB, const Vec3f& pC, const Vec4f& albedo,
                  uint32_t vid, float tz, const libvgcode::PathVertex& v) {
            PathTraceTriangle tri;
            tri.a = pA; tri.b = pB; tri.c = pC;
            tri.albedo = albedo;
            tris.push_back(tri);
            vertex_id.push_back(vid);
            tag_z.push_back(tz);
            role.push_back(0.35f);
            opacity.push_back(preview_overlay_opacity(v));
        }
    };

    auto append_tri_chunks = [&](std::vector<TriBuf>& chunks) {
        size_t base_offset = out.preview_triangles.size();
        std::vector<size_t> offsets(chunks.size(), 0);
        size_t added = 0;
        for (size_t c = 0; c < chunks.size(); ++c) {
            offsets[c] = base_offset + added;
            added += chunks[c].tris.size();
        }
        if (added == 0)
            return;
        const size_t new_total = base_offset + added;
        out.preview_triangles.resize(new_total);
        out.source_tri_vertex_id.resize(new_total);
        out.source_tri_tag_z.resize(new_total);
        out.source_tri_role.resize(new_total);
        out.source_tri_opacity.resize(new_total);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, chunks.size(), 1),
            [&](const tbb::blocked_range<size_t>& r) {
                for (size_t c = r.begin(); c < r.end(); ++c) {
                    const TriBuf& src = chunks[c];
                    if (src.tris.empty())
                        continue;
                    const size_t dst = offsets[c];
                    std::copy(src.tris.begin(), src.tris.end(), out.preview_triangles.begin() + std::ptrdiff_t(dst));
                    std::copy(src.vertex_id.begin(), src.vertex_id.end(), out.source_tri_vertex_id.begin() + std::ptrdiff_t(dst));
                    std::copy(src.tag_z.begin(), src.tag_z.end(), out.source_tri_tag_z.begin() + std::ptrdiff_t(dst));
                    std::copy(src.role.begin(), src.role.end(), out.source_tri_role.begin() + std::ptrdiff_t(dst));
                    std::copy(src.opacity.begin(), src.opacity.end(), out.source_tri_opacity.begin() + std::ptrdiff_t(dst));
                }
            });
    };

    if (raw_data.any_marker) {
        constexpr int sides = 16;
        std::array<float, sides + 1> cos_tab{};
        std::array<float, sides + 1> sin_tab{};
        for (int s = 0; s <= sides; ++s) {
            const float ang = 2.0f * float(PI) * float(s) / float(sides);
            cos_tab[size_t(s)] = std::cos(ang);
            sin_tab[size_t(s)] = std::sin(ang);
        }
        const size_t num_m_chunks = (total_vertices + SEG_CHUNK - 1) / SEG_CHUNK;
        std::vector<TriBuf> marker_chunks(num_m_chunks);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_m_chunks, 1),
            [&](const tbb::blocked_range<size_t>& chunk_range) {
                for (size_t c = chunk_range.begin(); c < chunk_range.end(); ++c) {
                    const size_t i_begin = c * SEG_CHUNK;
                    const size_t i_end = std::min(total_vertices, i_begin + SEG_CHUNK);
                    TriBuf& buf = marker_chunks[c];
                    for (size_t i = i_begin; i < i_end; ++i) {
                        if ((i & 8191u) == 0u && cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)) {
                            cancelled.store(true, std::memory_order_relaxed);
                            return;
                        }
                        if (cancelled.load(std::memory_order_relaxed))
                            return;
                        const auto& v = vertices[i];
                        if (!v.is_option())
                            continue;
                        const size_t option = size_t(libvgcode::move_type_to_option(v.type));
                        if (option >= raw_data.marker_visible.size() || !raw_data.marker_visible[option])
                            continue;
                        const Vec4f& marker_color = raw_data.marker_albedo[option];
                        const float h = (v.height > 0.01f ? v.height : 0.20f);
                        const float w = (v.width > 0.01f ? v.width : 0.45f);
                        const float half_h = h * raw_data.marker_scale[option];
                        const float r = w * raw_data.marker_scale[option];
                        const Vec3f center{v.position[0], v.position[1], v.position[2] - 0.5f * h};
                        const Vec3f top = center + Vec3f(0.0f, 0.0f, half_h);
                        const Vec3f bot = center - Vec3f(0.0f, 0.0f, half_h);
                        for (int s = 0; s < sides; ++s) {
                            const Vec3f p0 = center + Vec3f(r * cos_tab[size_t(s)], r * sin_tab[size_t(s)], 0.0f);
                            const Vec3f p1 = center + Vec3f(r * cos_tab[size_t(s + 1)], r * sin_tab[size_t(s + 1)], 0.0f);
                            buf.push(top, p0, p1, marker_color, uint32_t(i), center.z(), v);
                            buf.push(bot, p1, p0, marker_color, uint32_t(i), center.z(), v);
                        }
                    }
                }
            });
        if (cancelled.load(std::memory_order_relaxed) || (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)))
            return {};
        append_tri_chunks(marker_chunks);
    }

    if (raw_data.travels_visible || raw_data.wipes_visible) {
        std::vector<TriBuf> overlay_chunks(num_seg_chunks);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_seg_chunks, 1),
            [&](const tbb::blocked_range<size_t>& chunk_range) {
                for (size_t c = chunk_range.begin(); c < chunk_range.end(); ++c) {
                    const size_t i_begin = c * SEG_CHUNK;
                    const size_t i_end = std::min(pair_count, i_begin + SEG_CHUNK);
                    TriBuf& buf = overlay_chunks[c];
                    for (size_t i = i_begin; i < i_end; ++i) {
                        if ((i & 8191u) == 0u && cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)) {
                            cancelled.store(true, std::memory_order_relaxed);
                            return;
                        }
                        if (cancelled.load(std::memory_order_relaxed))
                            return;
                        const auto& curr = vertices[i];
                        const auto& next = vertices[i + 1];
                        const bool next_is_travel = next.is_travel();
                        const bool next_is_wipe = next.is_wipe();
                        if (curr.type != next.type || !((raw_data.travels_visible && next_is_travel) || (raw_data.wipes_visible && next_is_wipe)))
                            continue;
                        const Vec3f p0{curr.position[0], curr.position[1], curr.position[2]};
                        const Vec3f p1{next.position[0], next.position[1], next.position[2]};
                        const Vec3f delta = p1 - p0;
                        const float len = delta.norm();
                        if (len < 1e-5f)
                            continue;
                        const float half = 0.5f * (next_is_travel ? libvgcode::DEFAULT_TRAVELS_RADIUS_MM : libvgcode::DEFAULT_WIPES_RADIUS_MM);
                        const Vec3f dir = delta / len;
                        Vec3f right = dir.cross(Vec3f::UnitZ());
                        right = right.norm() > 1e-4f ? right.normalized() : Vec3f::UnitX();
                        const Vec3f wr = right * half;
                        const Vec3f wu = right.cross(dir) * half;
                        const auto& rgba = colors[i + 1];
                        const Vec4f albedo = to_linear_albedo(float(rgba[0]) / 255.0f, float(rgba[1]) / 255.0f, float(rgba[2]) / 255.0f, 1.0f);
                        const float tag_z = std::max(p0.z(), p1.z());
                        const auto add_quad = [&](const Vec3f& p00, const Vec3f& p10, const Vec3f& p11, const Vec3f& p01) {
                            buf.push(p00, p10, p11, albedo, uint32_t(i + 1), tag_z, next);
                            buf.push(p00, p11, p01, albedo, uint32_t(i + 1), tag_z, next);
                        };

                        const Vec3f start = p0 - dir * half;
                        const Vec3f end = p1 + dir * half;
                        const int pieces = std::min(64, int(std::ceil((len + 2.0f * half) / max_segment_length(delta))));
                        for (int p = 0; p < pieces; ++p) {
                            const Vec3f a = start + (end - start) * (float(p) / float(pieces));
                            const Vec3f b = start + (end - start) * (float(p + 1) / float(pieces));
                            add_quad(a + wr, b + wr, b + wu, a + wu);
                            add_quad(a + wu, b + wu, b - wr, a - wr);
                            add_quad(a - wr, b - wr, b - wu, a - wu);
                            add_quad(a - wu, b - wu, b + wr, a + wr);
                        }
                        add_quad(start + wr, start + wu, start - wr, start - wu);
                        add_quad(end + wu, end + wr, end - wu, end - wr);
                    }
                }
            });
        if (cancelled.load(std::memory_order_relaxed) || (cancel_token != nullptr && cancel_token->load(std::memory_order_relaxed)))
            return {};
        append_tri_chunks(overlay_chunks);
    }
    return out;
}

} // namespace

PathTraceRenderer::SceneBuildResult PathTraceRenderer::build_scene_async(
    BvhJob job,
    std::shared_ptr<std::atomic<bool>> cancel_token)
{
    SceneBuildResult result;
    result.geom_signature = job.geom_signature;
    result.color_signature = job.color_signature;

    if (cancel_token && cancel_token->load(std::memory_order_relaxed))
        return {};

    // Appends a bottom level BVH of Preview to the scene, its node and primitive indices offset to
    // their place there. Toolpaths and seam markers have no vertex normals.
    const auto append_blas = [&result](PathTraceGpuScene& local) {
        if (result.gpu_scene.nodes.empty() && result.gpu_scene.triangles.empty()) {
            VolumeBlas blas;
            blas.root_node = 0;
            blas.node_count = uint32_t(local.nodes.size());
            blas.tri_offset = 0;
            blas.tri_count = uint32_t(local.triangles.size());
            blas.local_bounds_min = Vec3f(local.nodes[0].bounds_min[0], local.nodes[0].bounds_min[1], local.nodes[0].bounds_min[2]);
            blas.local_bounds_max = Vec3f(local.nodes[0].bounds_max[0], local.nodes[0].bounds_max[1], local.nodes[0].bounds_max[2]);
            result.gpu_scene.nodes = std::move(local.nodes);
            result.gpu_scene.triangles = std::move(local.triangles);
            return blas;
        }
        if (local.nodes.size() > 1 && (result.gpu_scene.nodes.size() & 1u) != 0u)
            result.gpu_scene.nodes.emplace_back();
        VolumeBlas blas;
        blas.root_node = uint32_t(result.gpu_scene.nodes.size());
        blas.node_count = uint32_t(local.nodes.size());
        blas.tri_offset = uint32_t(result.gpu_scene.triangles.size());
        blas.tri_count = uint32_t(local.triangles.size());
        blas.local_bounds_min = Vec3f(local.nodes[0].bounds_min[0], local.nodes[0].bounds_min[1], local.nodes[0].bounds_min[2]);
        blas.local_bounds_max = Vec3f(local.nodes[0].bounds_max[0], local.nodes[0].bounds_max[1], local.nodes[0].bounds_max[2]);
        for (PathTraceGpuNode& node : local.nodes) {
            if (node.is_leaf())
                node.left_or_first += int32_t(blas.tri_offset);
            else if (node.left_or_first >= 0)
                node.left_or_first += int32_t(blas.root_node);
        }
        result.gpu_scene.nodes.insert(result.gpu_scene.nodes.end(), local.nodes.begin(), local.nodes.end());
        result.gpu_scene.triangles.insert(result.gpu_scene.triangles.end(), local.triangles.begin(), local.triangles.end());
        return blas;
    };

    // Direct pre-BVH / chunked palette builders (without allocating intermediate PathTraceGpuShading arrays).
    std::vector<PaletteChunkSlice> preview_palette_slices;
    MaterialPaletteBuilder fixed_prepare_palette(64);
    std::map<size_t, uint32_t> prepare_ext_slot;
    std::shared_ptr<const std::vector<libvgcode::PathVertex>> preview_vertices;
    const libvgcode::EViewType preview_view_type = job.raw_preview.view_type;

    if (job.is_preview) {
        preview_vertices = job.raw_preview.vertices;
        ExpandedPreview expanded = expand_raw_preview(job.raw_preview, job.extruder_sss_families, cancel_token.get());
        job.raw_preview.vertices.reset();
        job.raw_preview.colors.reset();
        if (cancel_token && cancel_token->load(std::memory_order_relaxed))
            return {};
        if (expanded.preview_beads.empty() && expanded.preview_triangles.empty())
            return result;

        // The toolpaths, one bead per segment, in an instance of their own: its BVH holds beads.
        PathTraceGpuScene beads = build_path_trace_gpu_scene(expanded.preview_beads, cancel_token.get(), false);
        if (cancel_token && cancel_token->load(std::memory_order_relaxed))
            return {};
        if (!beads.nodes.empty()) {
            const size_t base_id = result.gpu_tri_vertex_id.size();
            const size_t tri_offset = result.gpu_scene.triangles.size();
            const size_t count = beads.triangles.size();
            result.gpu_tri_vertex_id.resize(base_id + count);
            result.gpu_material_indices.resize(tri_offset + count);
            std::atomic<bool> beads_translucent{false};
            tbb::parallel_for(tbb::blocked_range<size_t>(0, count),
                [&](const tbb::blocked_range<size_t>& range) {
                    bool local_translucent = false;
                    for (size_t i = range.begin(); i < range.end(); ++i) {
                        const size_t src_idx = beads.original_indices[i];
                        const uint32_t vid = expanded.source_bead_vertex_id[src_idx];
                        beads.triangles[i].a[3] = expanded.source_bead_tag_z[src_idx];
                        beads.triangles[i].b[3] = vertex_id_bits(vid);
                        const float op = beads.triangles[i].c[3];
                        if (op >= 0.005f && op < 0.96f)
                            local_translucent = true;
                        result.gpu_tri_vertex_id[base_id + i] = vid;
                    }
                    if (local_translucent)
                        beads_translucent.store(true, std::memory_order_relaxed);
                });
            if (beads_translucent.load(std::memory_order_relaxed))
                result.has_translucent = true;
            const auto& verts = *preview_vertices;
            pack_palette_chunks(tri_offset, count,
                [&](size_t i) -> PaletteEntrySpec {
                    const size_t src_idx = beads.original_indices[i];
                    const Vec4f& alb = expanded.preview_beads[src_idx].albedo;
                    const uint32_t vid = expanded.source_bead_vertex_id[src_idx];
                    const uint32_t ext_tag = (vid < verts.size()) ? preview_extruder_palette_tag(preview_view_type, verts[vid]) : UINT32_MAX;
                    return {{alb.x(), alb.y(), alb.z(), expanded.source_bead_role[src_idx]}, beads.triangles[i].c[3], vid, ext_tag};
                },
                result.gpu_material_indices, preview_palette_slices);
            VolumeBlas blas = append_blas(beads);
            blas.beads = true;
            result.volume_blas.push_back(blas);
        }
        expanded.preview_beads.clear();
        expanded.preview_beads.shrink_to_fit();

        // The markers, travels and wipes, triangles exempt from shadows (facet kind 4).
        if (!expanded.preview_triangles.empty()) {
            PathTraceGpuScene triangles = build_path_trace_gpu_scene(expanded.preview_triangles, cancel_token.get(), false, false);
            if (cancel_token && cancel_token->load(std::memory_order_relaxed))
                return {};
            if (!triangles.nodes.empty()) {
                const size_t base_id = result.gpu_tri_vertex_id.size();
                const size_t tri_offset = result.gpu_scene.triangles.size();
                const size_t count = triangles.triangles.size();
                result.gpu_tri_vertex_id.resize(base_id + count);
                result.gpu_material_indices.resize(tri_offset + count);
                std::atomic<bool> tris_translucent{false};
                tbb::parallel_for(tbb::blocked_range<size_t>(0, count),
                    [&](const tbb::blocked_range<size_t>& range) {
                        bool local_translucent = false;
                        for (size_t i = range.begin(); i < range.end(); ++i) {
                            const size_t src_idx = triangles.original_indices[i];
                            const uint32_t vid = expanded.source_tri_vertex_id[src_idx];
                            triangles.triangles[i].a[3] = expanded.source_tri_tag_z[src_idx];
                            triangles.triangles[i].b[3] = vertex_id_bits(vid);
                            const float op = expanded.source_tri_opacity[src_idx];
                            triangles.triangles[i].c[3] = op;
                            if (op >= 0.005f && op < 0.96f)
                                local_translucent = true;
                            result.gpu_tri_vertex_id[base_id + i] = vid;
                        }
                        if (local_translucent)
                            tris_translucent.store(true, std::memory_order_relaxed);
                    });
                if (tris_translucent.load(std::memory_order_relaxed))
                    result.has_translucent = true;
                pack_palette_chunks(tri_offset, count,
                    [&](size_t i) -> PaletteEntrySpec {
                        const size_t src_idx = triangles.original_indices[i];
                        const Vec4f& alb = expanded.preview_triangles[src_idx].albedo;
                        const uint32_t vid = expanded.source_tri_vertex_id[src_idx];
                        return {{alb.x(), alb.y(), alb.z(), expanded.source_tri_role[src_idx] + 8.0f}, expanded.source_tri_opacity[src_idx], vid, UINT32_MAX};
                    },
                    result.gpu_material_indices, preview_palette_slices);
                result.volume_blas.push_back(append_blas(triangles));
            }
            expanded.preview_triangles.clear();
            expanded.preview_triangles.shrink_to_fit();
        }
    } else {
        std::vector<uint32_t> fixed_to_global;
        auto alloc_slot = [&](size_t ext_id, const std::array<float, 4>& mat, float alpha) -> uint32_t {
            if (ext_id > 0 && ext_id != SIZE_MAX) {
                auto [it, inserted] = prepare_ext_slot.emplace(ext_id, uint32_t(result.gpu_materials.size()));
                if (inserted) {
                    result.gpu_materials.push_back(mat);
                    result.prepare_material_ext_id.push_back(ext_id);
                    result.prepare_material_alpha.push_back(alpha);
                }
                return it->second;
            }
            const uint32_t fid = fixed_prepare_palette.add(mat, alpha);
            if (fid >= fixed_to_global.size()) {
                fixed_to_global.resize(fid + 1);
                fixed_to_global[fid] = uint32_t(result.gpu_materials.size());
                result.gpu_materials.push_back(mat);
                result.prepare_material_ext_id.push_back(SIZE_MAX);
                result.prepare_material_alpha.push_back(alpha);
            }
            return fixed_to_global[fid];
        };

        const size_t num_groups = job.raw_volume_groups.size();
        std::vector<std::vector<uint32_t>> group_chunk_mat_ids(num_groups);
        std::vector<std::vector<float>> group_chunk_opacities(num_groups);
        for (size_t g = 0; g < num_groups; ++g) {
            const auto& raw_group = job.raw_volume_groups[g];
            if (raw_group.chunks.empty())
                continue;
            group_chunk_mat_ids[g].reserve(raw_group.chunks.size());
            group_chunk_opacities[g].reserve(raw_group.chunks.size());
            const size_t chunks_to_alloc = (raw_group.cached_blas != nullptr) ? 1u : raw_group.chunks.size();
            for (size_t c = 0; c < chunks_to_alloc; ++c) {
                const auto& chunk = raw_group.chunks[c];
                const size_t ext_id = chunk.extruder_id;
                const size_t ext_idx = (ext_id > 0) ? (ext_id - 1) : 0;
                const float op = std::clamp(chunk.albedo[3], 0.0f, 1.0f);
                if (op >= 0.005f && op < 0.96f)
                    result.has_translucent = true;
                const Vec3f rgb{chunk.albedo[0], chunk.albedo[1], chunk.albedo[2]};
                const int sss_mode = sss_mode_for_extruder(job.extruder_sss_families, ext_idx, op, rgb);
                const uint32_t mat_id = alloc_slot(ext_id, {rgb.x(), rgb.y(), rgb.z(), pack_shading_meta(0.35f, sss_mode, false)}, op);
                group_chunk_mat_ids[g].push_back(mat_id);
                group_chunk_opacities[g].push_back(op);
            }
        }

        struct BuiltPrepareGroup
        {
            PathTraceGpuScene local_scene;
            std::vector<uint32_t> local_mat_ids;
            std::shared_ptr<CachedPartBlas> new_cached;
            PartBlasCacheKey cache_key;
            std::shared_ptr<const CachedPartBlas> reused_cached;
            uint32_t reused_mat_id{0};
            float reused_opacity{1.0f};
            std::pair<size_t, size_t> part_key{0, 0};
            uint32_t node_offset{0};
            uint32_t tri_offset{0};
            bool valid{false};
        };
        std::vector<BuiltPrepareGroup> built_groups(num_groups);

        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_groups, 1),
            [&](const tbb::blocked_range<size_t>& grange) {
                for (size_t g = grange.begin(); g < grange.end(); ++g) {
                    if (cancel_token && cancel_token->load(std::memory_order_relaxed))
                        return;
                    auto& raw_group = job.raw_volume_groups[g];
                    if (raw_group.chunks.empty())
                        continue;

                    BuiltPrepareGroup& out_g = built_groups[g];
                    out_g.part_key = raw_group.part_key;

                    if (raw_group.cached_blas != nullptr) {
                        out_g.reused_cached = std::move(raw_group.cached_blas);
                        out_g.reused_mat_id = group_chunk_mat_ids[g][0];
                        out_g.reused_opacity = group_chunk_opacities[g][0];
                        raw_group.chunks.clear();
                        raw_group.chunks.shrink_to_fit();
                        out_g.valid = !out_g.reused_cached->nodes.empty() && !out_g.reused_cached->triangles.empty();
                        continue;
                    }

                    size_t total_faces = 0;
                    for (const auto& chunk : raw_group.chunks) {
                        const indexed_triangle_set& src_its = chunk.shared_mesh ? chunk.shared_mesh->its : chunk.its;
                        total_faces += src_its.indices.size();
                    }
                    if (total_faces == 0) {
                        raw_group.chunks.clear();
                        raw_group.chunks.shrink_to_fit();
                        continue;
                    }

                    std::shared_ptr<const TriangleMesh> single_shared_mesh =
                        (raw_group.cache_eligible && raw_group.chunks.size() == 1) ? raw_group.chunks[0].shared_mesh : nullptr;
                    std::vector<PathTraceTriangle> grp_triangles;
                    std::vector<uint32_t> grp_tri_mats;
                    grp_triangles.reserve(total_faces);
                    grp_tri_mats.reserve(total_faces);
                    for (size_t c = 0; c < raw_group.chunks.size(); ++c) {
                        auto& chunk = raw_group.chunks[c];
                        const indexed_triangle_set& src_its = chunk.shared_mesh ? chunk.shared_mesh->its : chunk.its;
                        if (!src_its.indices.empty() && !src_its.vertices.empty()) {
                            append_path_trace_triangles(grp_triangles, src_its, chunk.albedo, job.smooth_normals);
                            grp_tri_mats.insert(grp_tri_mats.end(), src_its.indices.size(), group_chunk_mat_ids[g][c]);
                        }
                        chunk.shared_mesh.reset();
                        chunk.its.vertices.clear();
                        chunk.its.vertices.shrink_to_fit();
                        chunk.its.indices.clear();
                        chunk.its.indices.shrink_to_fit();
                    }
                    raw_group.chunks.clear();
                    raw_group.chunks.shrink_to_fit();
                    if (grp_triangles.empty())
                        continue;

                    PathTraceGpuScene local_scene = build_path_trace_gpu_scene(grp_triangles, cancel_token.get(), true, false);
                    grp_triangles.clear();
                    grp_triangles.shrink_to_fit();
                    if (cancel_token && cancel_token->load(std::memory_order_relaxed))
                        return;
                    if (local_scene.nodes.empty() || local_scene.triangles.empty())
                        continue;

                    for (auto& tri : local_scene.triangles) {
                        tri.a[3] = -1.0f;
                        tri.b[3] = vertex_id_bits(UINT32_MAX);
                        tri.c[3] = std::clamp(tri.c[3], 0.0f, 1.0f);
                    }

                    if (single_shared_mesh != nullptr && !(cancel_token && cancel_token->load(std::memory_order_relaxed))) {
                        auto cached = std::make_shared<CachedPartBlas>();
                        cached->nodes = local_scene.nodes;
                        cached->triangles = local_scene.triangles;
                        cached->normals = local_scene.normals;
                        cached->mesh_guard = single_shared_mesh;
                        cached->bytes = cached->nodes.size() * sizeof(PathTraceGpuNode) +
                                        cached->triangles.size() * sizeof(PathTraceGpuTriangle) +
                                        cached->normals.size() * sizeof(PathTraceGpuNormals);
                        out_g.new_cached = std::move(cached);
                        out_g.cache_key = raw_group.cache_key;
                    }

                    out_g.local_mat_ids.resize(local_scene.triangles.size());
                    for (size_t i = 0; i < local_scene.triangles.size(); ++i)
                        out_g.local_mat_ids[i] = grp_tri_mats[size_t(local_scene.original_indices[i])];
                    clear_and_shrink(local_scene.original_indices);
                    out_g.local_scene = std::move(local_scene);
                    out_g.valid = true;
                }
            });

        if (cancel_token && cancel_token->load(std::memory_order_relaxed))
            return {};

        std::vector<size_t> valid_indices;
        valid_indices.reserve(num_groups);
        size_t total_nodes = result.gpu_scene.nodes.size();
        size_t total_tris = result.gpu_scene.triangles.size();
        size_t total_normals = result.gpu_scene.normals.size();

        for (size_t g = 0; g < num_groups; ++g) {
            BuiltPrepareGroup& bg = built_groups[g];
            if (!bg.valid)
                continue;
            const auto& nodes = bg.reused_cached ? bg.reused_cached->nodes : bg.local_scene.nodes;
            const auto& tris = bg.reused_cached ? bg.reused_cached->triangles : bg.local_scene.triangles;
            const auto& norms = bg.reused_cached ? bg.reused_cached->normals : bg.local_scene.normals;
            if (nodes.size() > 1 && (total_nodes & 1u) != 0u)
                ++total_nodes;
            bg.node_offset = uint32_t(total_nodes);
            bg.tri_offset = uint32_t(total_tris);
            total_nodes += nodes.size();
            total_tris += tris.size();
            total_normals += norms.size();

            VolumeBlas blas;
            blas.root_node = bg.node_offset;
            blas.node_count = uint32_t(nodes.size());
            blas.tri_offset = bg.tri_offset;
            blas.tri_count = uint32_t(tris.size());
            blas.local_bounds_min = Vec3f(nodes[0].bounds_min[0], nodes[0].bounds_min[1], nodes[0].bounds_min[2]);
            blas.local_bounds_max = Vec3f(nodes[0].bounds_max[0], nodes[0].bounds_max[1], nodes[0].bounds_max[2]);
            blas.part_key = bg.part_key;
            blas.plate_idx = -1;
            result.volume_blas.push_back(blas);

            if (bg.reused_cached)
                ++result.cached_parts_reused;
            if (bg.new_cached)
                result.new_cached_blas.emplace_back(bg.cache_key, std::move(bg.new_cached));
            valid_indices.push_back(g);
        }

        if (valid_indices.size() == 1 && result.gpu_scene.nodes.empty() && result.gpu_scene.triangles.empty() &&
            !built_groups[valid_indices[0]].reused_cached) {
            BuiltPrepareGroup& bg = built_groups[valid_indices[0]];
            result.gpu_scene.nodes = std::move(bg.local_scene.nodes);
            result.gpu_scene.triangles = std::move(bg.local_scene.triangles);
            result.gpu_scene.normals = std::move(bg.local_scene.normals);
            result.gpu_material_indices = std::move(bg.local_mat_ids);
        } else if (!valid_indices.empty()) {
            result.gpu_scene.nodes.resize(total_nodes);
            result.gpu_scene.triangles.resize(total_tris);
            result.gpu_scene.normals.resize(total_normals);
            result.gpu_material_indices.resize(total_tris);

            tbb::parallel_for(tbb::blocked_range<size_t>(0, valid_indices.size(), 1),
                [&](const tbb::blocked_range<size_t>& vrange) {
                    for (size_t vi = vrange.begin(); vi < vrange.end(); ++vi) {
                        BuiltPrepareGroup& bg = built_groups[valid_indices[vi]];
                        const uint32_t n_off = bg.node_offset;
                        const uint32_t t_off = bg.tri_offset;
                        if (bg.reused_cached) {
                            const CachedPartBlas& cached = *bg.reused_cached;
                            for (size_t i = 0; i < cached.nodes.size(); ++i) {
                                PathTraceGpuNode node = cached.nodes[i];
                                if (node.is_leaf())
                                    node.left_or_first += int32_t(t_off);
                                else if (node.left_or_first >= 0)
                                    node.left_or_first += int32_t(n_off);
                                result.gpu_scene.nodes[n_off + i] = node;
                            }
                            for (size_t i = 0; i < cached.triangles.size(); ++i) {
                                PathTraceGpuTriangle tri = cached.triangles[i];
                                tri.c[3] = bg.reused_opacity;
                                result.gpu_scene.triangles[t_off + i] = tri;
                            }
                            std::copy(cached.normals.begin(), cached.normals.end(), result.gpu_scene.normals.begin() + std::ptrdiff_t(t_off));
                            std::fill_n(result.gpu_material_indices.begin() + std::ptrdiff_t(t_off), cached.triangles.size(), bg.reused_mat_id);
                        } else {
                            for (size_t i = 0; i < bg.local_scene.nodes.size(); ++i) {
                                PathTraceGpuNode node = bg.local_scene.nodes[i];
                                if (node.is_leaf())
                                    node.left_or_first += int32_t(t_off);
                                else if (node.left_or_first >= 0)
                                    node.left_or_first += int32_t(n_off);
                                result.gpu_scene.nodes[n_off + i] = node;
                            }
                            std::copy(bg.local_scene.triangles.begin(), bg.local_scene.triangles.end(),
                                      result.gpu_scene.triangles.begin() + std::ptrdiff_t(t_off));
                            std::copy(bg.local_scene.normals.begin(), bg.local_scene.normals.end(),
                                      result.gpu_scene.normals.begin() + std::ptrdiff_t(t_off));
                            std::copy(bg.local_mat_ids.begin(), bg.local_mat_ids.end(),
                                      result.gpu_material_indices.begin() + std::ptrdiff_t(t_off));
                            bg.local_scene = PathTraceGpuScene();
                            clear_and_shrink(bg.local_mat_ids);
                        }
                    }
                });
        }
        result.gpu_material_alphas = result.prepare_material_alpha;
    }

    uint32_t plate_mat_id = 0;
    bool have_plate_mat = false;
    for (auto& plate_data : job.plate_groups) {
        if (cancel_token && cancel_token->load(std::memory_order_relaxed))
            return {};
        if (plate_data.triangles.empty())
            continue;

        PathTraceGpuScene plate_scene = build_path_trace_gpu_scene(plate_data.triangles, cancel_token.get(), !job.is_preview, false);
        plate_data.triangles.clear();
        plate_data.triangles.shrink_to_fit();
        if (plate_scene.nodes.empty() || plate_scene.triangles.empty())
            continue;

        if (plate_scene.nodes.size() > 1 && (result.gpu_scene.nodes.size() & 1u) != 0u)
            result.gpu_scene.nodes.emplace_back();
        const uint32_t cur_node_offset = uint32_t(result.gpu_scene.nodes.size());
        const uint32_t cur_tri_offset = uint32_t(result.gpu_scene.triangles.size());
        for (auto& node : plate_scene.nodes) {
            if (node.is_leaf()) {
                node.left_or_first += int32_t(cur_tri_offset);
            } else if (node.left_or_first >= 0) {
                node.left_or_first += int32_t(cur_node_offset);
            }
        }
        for (auto& tri : plate_scene.triangles) {
            tri.a[3] = -2.0f;
            tri.b[3] = vertex_id_bits(UINT32_MAX);
            tri.c[3] = 1.0f;
        }
        VolumeBlas blas;
        blas.root_node = cur_node_offset;
        blas.node_count = uint32_t(plate_scene.nodes.size());
        blas.tri_offset = cur_tri_offset;
        blas.tri_count = uint32_t(plate_scene.triangles.size());
        blas.local_bounds_min = Vec3f(plate_scene.nodes[0].bounds_min[0], plate_scene.nodes[0].bounds_min[1], plate_scene.nodes[0].bounds_min[2]);
        blas.local_bounds_max = Vec3f(plate_scene.nodes[0].bounds_max[0], plate_scene.nodes[0].bounds_max[1], plate_scene.nodes[0].bounds_max[2]);
        blas.plate_idx = plate_data.plate_idx;
        result.volume_blas.push_back(blas);

        const size_t plate_count = plate_scene.triangles.size();
        result.gpu_scene.nodes.insert(result.gpu_scene.nodes.end(), plate_scene.nodes.begin(), plate_scene.nodes.end());
        result.gpu_scene.triangles.insert(result.gpu_scene.triangles.end(), plate_scene.triangles.begin(), plate_scene.triangles.end());
        result.gpu_scene.normals.insert(result.gpu_scene.normals.end(), plate_scene.normals.begin(), plate_scene.normals.end());
        if (job.is_preview) {
            result.gpu_tri_vertex_id.resize(cur_tri_offset + plate_count, UINT32_MAX);
            result.gpu_material_indices.resize(cur_tri_offset + plate_count);
            pack_palette_chunks(cur_tri_offset, plate_count,
                [](size_t) -> PaletteEntrySpec { return {{ PLATE_ALBEDO[0], PLATE_ALBEDO[1], PLATE_ALBEDO[2], 0.35f }, 1.0f, UINT32_MAX, UINT32_MAX}; },
                result.gpu_material_indices, preview_palette_slices);
        } else {
            if (!have_plate_mat) {
                plate_mat_id = uint32_t(result.gpu_materials.size());
                result.gpu_materials.push_back({ PLATE_ALBEDO[0], PLATE_ALBEDO[1], PLATE_ALBEDO[2], 0.35f });
                result.prepare_material_ext_id.push_back(SIZE_MAX);
                result.prepare_material_alpha.push_back(1.0f);
                result.gpu_material_alphas.push_back(1.0f);
                have_plate_mat = true;
            }
            result.gpu_material_indices.resize(cur_tri_offset + plate_count, plate_mat_id);
        }
    }

    // Cancelled during the last build, the scene misses a part. The signature would still let it
    // through if the scene changed back meanwhile.
    if (cancel_token && cancel_token->load(std::memory_order_relaxed))
        return {};
    if (job.is_preview) {
        finalize_palette_slices(preview_palette_slices,
                                result.gpu_materials,
                                result.gpu_material_alphas,
                                result.preview_palette_rep_vid,
                                result.gpu_material_indices);
        result.preview_palette_view_type = preview_view_type;
        result.preview_palette_by_extruder = preview_vertices &&
            is_preview_palette_by_extruder(preview_view_type, *preview_vertices, result.gpu_materials, result.preview_palette_rep_vid);
    }
    return result;
}

void PathTraceRenderer::extract_preview_toolpaths(
    BvhJob& job,
    const std::vector<ColorRGBA>& extruder_colors,
    bool plate_visible,
    PartPlate* current_plate) const
{
    if (m_canvas.m_gcode_viewer.has_data() && m_canvas.m_gcode_viewer.get_vertices_count() > 1) {
        // Capture zero-copy immutable snapshots of vertex geometry and legend-resolved colors on
        // the GUI thread in O(1), then run segment merging and primitive generation off-thread.
        job.raw_preview.view_type = m_canvas.m_gcode_viewer.get_view_type();
        job.raw_preview.merge_by_color = view_colored_per_move(job.raw_preview.view_type);
        job.raw_preview.travels_visible = m_canvas.m_gcode_viewer.is_option_visible(libvgcode::EOptionType::Travels);
        job.raw_preview.wipes_visible = m_canvas.m_gcode_viewer.is_option_visible(libvgcode::EOptionType::Wipes);
        for (size_t k = 0; k < PREVIEW_MARKER_OPTIONS.size(); ++k) {
            const size_t option = size_t(PREVIEW_MARKER_OPTIONS[k]);
            job.raw_preview.marker_visible[option] = m_canvas.m_gcode_viewer.is_option_visible(PREVIEW_MARKER_OPTIONS[k]);
            job.raw_preview.any_marker = job.raw_preview.any_marker || job.raw_preview.marker_visible[option];
            const ColorRGBA color = m_canvas.m_gcode_viewer.get_option_color(PREVIEW_MARKER_OPTIONS[k]);
            job.raw_preview.marker_albedo[option] = to_linear_albedo(color.r(), color.g(), color.b(), 1.0f);
            job.raw_preview.marker_scale[option] = 1.0f - 0.06f * float(k);
        }
        for (size_t r = 0; r < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++r) {
            job.raw_preview.role_visible[r] = m_canvas.m_gcode_viewer.is_extrusion_role_drawn(static_cast<libvgcode::EGCodeExtrusionRole>(r));
        }
        job.raw_preview.vertices = m_canvas.m_gcode_viewer.get_gcode_vertices_snapshot();
        job.raw_preview.colors = m_canvas.m_gcode_viewer.get_gcode_colors_snapshot();
        job.raw_preview.filament_colors = build_preview_filament_colors(m_canvas.m_gcode_viewer.get_view_type(), extruder_colors);

        if (plate_visible && current_plate != nullptr)
            job.plate_groups.push_back({0, plate_triangles_for_pathtrace(*current_plate)});
    }
}

void PathTraceRenderer::extract_prepare_volumes(
    BvhJob& job,
    const std::vector<ColorRGBA>& extruder_colors,
    bool plate_visible,
    PartPlateList& plate_list)
{
    if (m_canvas.m_model == nullptr)
        return;

    prune_part_blas_cache();

    // The meshes shade as smoothly as the rasterized realistic view does; record the raw meshes on
    // the GUI thread and compute face/vertex normals asynchronously in build_scene_async().
    job.smooth_normals = wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_PHONG_SMOOTH_NORMALS);

    auto collect_volume_chunks = [&](const GLVolume* volume, std::vector<BvhJob::RawMeshChunk>& out_chunks) {
        if (volume->is_wipe_tower) {
            const auto* wt = dynamic_cast<const GLWipeTowerVolume*>(volume);
            if (wt == nullptr)
                return;
            const std::vector<ColorRGBA>& wt_colors = wt->colors();
            for (size_t c = 0; c < wt->its_per_color.size(); ++c) {
                const indexed_triangle_set& its = wt->its_per_color[c];
                if (its.indices.empty())
                    continue;
                const ColorRGBA& col = wt_colors[c];
                out_chunks.push_back({its, nullptr, to_shown_albedo(col, col.a()), 0u});
            }
        } else {
            const int object_idx = volume->object_idx();
            const int volume_idx = volume->volume_idx();
            if (object_idx < 0 || object_idx >= int(m_canvas.m_model->objects.size()))
                return;
            const ModelObject* object = m_canvas.m_model->objects[object_idx];
            if (object == nullptr || volume_idx < 0 || volume_idx >= int(object->volumes.size()))
                return;
            const ModelVolume* model_volume = object->volumes[volume_idx];
            if (model_volume == nullptr || model_volume->mesh().its.indices.empty())
                return;
            const int base_extruder = model_volume->extruder_id() > 0 ? model_volume->extruder_id() : volume->extruder_id;
            const uint32_t base_ext_id = (base_extruder > 0) ? uint32_t(base_extruder) : 1u;
            if (!model_volume->mmu_segmentation_facets.empty()) {
                std::vector<indexed_triangle_set> its_per_color;
                model_volume->mmu_segmentation_facets.get_facets(*model_volume, its_per_color);
                for (size_t color_idx = 0; color_idx < its_per_color.size(); ++color_idx) {
                    if (its_per_color[color_idx].indices.empty())
                        continue;
                    const uint32_t ext_id = (color_idx == 0) ? base_ext_id : uint32_t(color_idx);
                    out_chunks.push_back({
                        std::move(its_per_color[color_idx]),
                        nullptr,
                        resolve_extruder_albedo(int(ext_id), volume, extruder_colors),
                        ext_id
                    });
                }
            } else {
                const std::shared_ptr<const TriangleMesh>& shared_mesh = model_volume->get_mesh_shared_ptr();
                out_chunks.push_back({
                    {},
                    shared_mesh,
                    resolve_extruder_albedo(int(base_ext_id), volume, extruder_colors),
                    base_ext_id
                });
            }
        }
    };

    // Modifiers and unprintable parts are no part of the print: the rasterizer draws them over the
    // path traced image, see "overlays" in _render_objects().
    std::set<std::pair<size_t, size_t>> extracted_parts;
    for (const GLVolume* volume : m_canvas.m_volumes.volumes) {
        if (volume == nullptr || !volume->is_active || !draws_volume(*volume))
            continue;
        const std::pair<size_t, size_t> part_key = pathtrace_part_key(*volume);
        if (!extracted_parts.insert(part_key).second)
            continue;
        BvhJob::RawVolumeGroup raw_group;
        raw_group.part_key = part_key;
        collect_volume_chunks(volume, raw_group.chunks);
        if (!raw_group.chunks.empty()) {
            if (raw_group.chunks.size() == 1 && raw_group.chunks[0].shared_mesh != nullptr) {
                const TriangleMesh* mptr = raw_group.chunks[0].shared_mesh.get();
                raw_group.cache_key = {mptr, mptr->its.vertices.size(), mptr->its.indices.size(), mptr->its.vertices.data(), job.smooth_normals};
                raw_group.cache_eligible = true;
                auto it = m_part_blas_cache.find(raw_group.cache_key);
                if (it != m_part_blas_cache.end() && it->second) {
                    if (std::shared_ptr<const TriangleMesh> alive = it->second->mesh_guard.lock(); alive && alive.get() == mptr) {
                        it->second->lru_tick = ++m_part_blas_lru_counter;
                        raw_group.cached_blas = it->second;
                    } else {
                        m_part_blas_cache_bytes -= std::min(m_part_blas_cache_bytes, it->second->bytes);
                        m_part_blas_cache.erase(it);
                    }
                }
            }
            job.raw_volume_groups.push_back(std::move(raw_group));
        }
    }

    if (!job.raw_volume_groups.empty() && plate_visible) {
        for (size_t p_idx = 0; p_idx < plate_list.get_plate_count(); ++p_idx) {
            const PartPlate* plate = plate_list.get_plate(int(p_idx));
            if (plate == nullptr)
                continue;
            std::vector<PathTraceTriangle> plate_triangles = plate_triangles_for_pathtrace(*plate);
            if (!plate_triangles.empty())
                job.plate_groups.push_back({int(p_idx), std::move(plate_triangles)});
        }
    }
}

void PathTraceRenderer::update_instances_and_tlas(size_t transform_signature)
{
    m_gpu_instances.clear();
    m_any_instance_partly_inside = false;
    m_any_instance_slice_error = false;
    // The flags are those of the object views (pathtrace.comp, slope_active).
    const auto add_instance = [this](const VolumeBlas& blas, const Transform3d& world_trafo, uint32_t flags) {
        PathTraceGpuInstance inst;
        inst.data[0] = blas.root_node;
        inst.data[1] = blas.node_count;
        inst.data[2] = blas.tri_offset;
        inst.data[3] = blas.tri_count;

        const Transform3d inv_trafo = world_trafo.inverse();
        const Eigen::Matrix4f m_inv = inv_trafo.matrix().cast<float>();
        const bool is_identity = m_inv.isApprox(Eigen::Matrix4f::Identity(), 1e-5f);
        const Eigen::Matrix3f m_local_to_world = world_trafo.linear().cast<float>();

        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                inst.world_to_local[col * 4 + row] = m_inv(row, col);
            }
        }
        for (int col = 0; col < 3; ++col) {
            for (int row = 0; row < 3; ++row) {
                inst.local_to_world[col * 4 + row] = m_local_to_world(row, col);
            }
        }
        inst.local_to_world[12] = float(flags);
        inst.local_to_world[15] = 1.0f;

        Vec3f world_min = Vec3f::Constant(std::numeric_limits<float>::max());
        Vec3f world_max = Vec3f::Constant(std::numeric_limits<float>::lowest());
        for (int c = 0; c < 8; ++c) {
            Vec3f pt(
                (c & 1) ? blas.local_bounds_max.x() : blas.local_bounds_min.x(),
                (c & 2) ? blas.local_bounds_max.y() : blas.local_bounds_min.y(),
                (c & 4) ? blas.local_bounds_max.z() : blas.local_bounds_min.z()
            );
            Vec3f world_pt = (world_trafo * pt.cast<double>()).cast<float>();
            world_min = world_min.cwiseMin(world_pt);
            world_max = world_max.cwiseMax(world_pt);
        }
        inst.bounds_min = {world_min.x(), world_min.y(), world_min.z(), (blas.plate_idx >= 0) ? -2.0f : (blas.beads ? 2.0f : 1.0f)};
        inst.bounds_max = {world_max.x(), world_max.y(), world_max.z(), is_identity ? 1.0f : 0.0f};
        m_gpu_instances.push_back(inst);
    };

    // The toolpaths and the plates stand where they are, and every copy of a part uses the BLAS of the part.
    std::map<std::pair<size_t, size_t>, const VolumeBlas*> part_blases;
    for (const VolumeBlas& blas : m_volume_blas) {
        if (blas.node_count == 0 || blas.tri_count == 0)
            continue;
        if (blas.part_key == std::pair<size_t, size_t>(0, 0))
            add_instance(blas, Transform3d::Identity(), 0);
        else
            part_blases[blas.part_key] = &blas;
    }
    constexpr uint32_t INSTANCE_PARTLY_INSIDE = 1;
    constexpr uint32_t INSTANCE_WIPE_TOWER = 2;
    constexpr uint32_t INSTANCE_SLICE_ERROR = 4;
    for (const GLVolume* v : m_canvas.m_volumes.volumes) {
        if (v == nullptr || !v->is_active || !draws_volume(*v))
            continue;
        const auto it = part_blases.find(pathtrace_part_key(*v));
        if (it != part_blases.end()) {
            m_any_instance_partly_inside = m_any_instance_partly_inside || v->partly_inside;
            m_any_instance_slice_error = m_any_instance_slice_error || v->slice_error;
            add_instance(*it->second, v->world_matrix(), (v->partly_inside ? INSTANCE_PARTLY_INSIDE : 0u) |
                                                         (v->is_wipe_tower ? INSTANCE_WIPE_TOWER : 0u) |
                                                         (v->slice_error ? INSTANCE_SLICE_ERROR : 0u));
        }
    }

    if (m_gpu_instance_buffer == 0)
        glsafe(::glGenBuffers(1, &m_gpu_instance_buffer));
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_instance_buffer));
    glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                          m_gpu_instances.size() * sizeof(PathTraceGpuInstance),
                          m_gpu_instances.data(),
                          GL_DYNAMIC_DRAW));
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));

    struct TlasBuildNode {
        Vec3f bounds_min{Vec3f::Constant(std::numeric_limits<float>::max())};
        Vec3f bounds_max{Vec3f::Constant(std::numeric_limits<float>::lowest())};
        int left{-1};
        int right{-1};
        int inst_idx{-1};
        int split_axis{0};
    };

    std::vector<TlasBuildNode> tlas_build_nodes;
    const size_t num_insts = m_gpu_instances.size();
    if (num_insts > 0) {
        std::vector<int> inst_indices(num_insts);
        std::iota(inst_indices.begin(), inst_indices.end(), 0);

        const auto compute_inst_centroid = [&](int idx) -> Vec3f {
            const auto& inst = m_gpu_instances[size_t(idx)];
            return Vec3f(0.5f * (inst.bounds_min[0] + inst.bounds_max[0]),
                         0.5f * (inst.bounds_min[1] + inst.bounds_max[1]),
                         0.5f * (inst.bounds_min[2] + inst.bounds_max[2]));
        };

        const auto half_area = [](const Vec3f& mn, const Vec3f& mx) -> float {
            const Vec3f e = (mx - mn).cwiseMax(Vec3f::Zero());
            return e.x() * e.y() + e.y() * e.z() + e.z() * e.x();
        };

        std::vector<int> scratch_indices;
        std::vector<int> best_order;
        std::vector<Vec3f> prefix_min;
        std::vector<Vec3f> prefix_max;

        std::function<int(size_t, size_t)> build_tlas_node = [&](size_t first, size_t count) -> int {
            const int node_idx = int(tlas_build_nodes.size());
            tlas_build_nodes.emplace_back();

            Vec3f b_min = Vec3f::Constant(std::numeric_limits<float>::max());
            Vec3f b_max = Vec3f::Constant(std::numeric_limits<float>::lowest());
            Vec3f c_min = Vec3f::Constant(std::numeric_limits<float>::max());
            Vec3f c_max = Vec3f::Constant(std::numeric_limits<float>::lowest());

            for (size_t i = first; i < first + count; ++i) {
                const int inst_id = inst_indices[i];
                const auto& inst = m_gpu_instances[size_t(inst_id)];
                const Vec3f i_min(inst.bounds_min[0], inst.bounds_min[1], inst.bounds_min[2]);
                const Vec3f i_max(inst.bounds_max[0], inst.bounds_max[1], inst.bounds_max[2]);
                b_min = b_min.cwiseMin(i_min);
                b_max = b_max.cwiseMax(i_max);
                const Vec3f cent = 0.5f * (i_min + i_max);
                c_min = c_min.cwiseMin(cent);
                c_max = c_max.cwiseMax(cent);
            }

            tlas_build_nodes[node_idx].bounds_min = b_min;
            tlas_build_nodes[node_idx].bounds_max = b_max;

            if (count <= 1) {
                tlas_build_nodes[node_idx].inst_idx = inst_indices[first];
                return node_idx;
            }

            if (count == 2) {
                const Vec3f c_ext = c_max - c_min;
                int axis = 0;
                if (c_ext.y() > c_ext.x() && c_ext.y() >= c_ext.z())
                    axis = 1;
                else if (c_ext.z() > c_ext.x() && c_ext.z() >= c_ext.y())
                    axis = 2;
                if (compute_inst_centroid(inst_indices[first + 1])[axis] < compute_inst_centroid(inst_indices[first])[axis])
                    std::swap(inst_indices[first], inst_indices[first + 1]);
                tlas_build_nodes[node_idx].split_axis = axis;
                const int left_id = build_tlas_node(first, 1);
                const int right_id = build_tlas_node(first + 1, 1);
                tlas_build_nodes[node_idx].left = left_id;
                tlas_build_nodes[node_idx].right = right_id;
                return node_idx;
            }

            // Exact 3-axis SAH sweep across all instance split positions.
            int best_axis = 0;
            size_t best_split = count / 2;
            float best_cost = std::numeric_limits<float>::infinity();
            scratch_indices.resize(count);
            best_order.resize(count);
            prefix_min.resize(count);
            prefix_max.resize(count);

            for (int axis = 0; axis < 3; ++axis) {
                std::copy_n(inst_indices.begin() + std::ptrdiff_t(first), count, scratch_indices.begin());
                std::sort(scratch_indices.begin(), scratch_indices.end(), [&](int a, int b) {
                    return compute_inst_centroid(a)[axis] < compute_inst_centroid(b)[axis];
                });

                Vec3f run_min = Vec3f::Constant(std::numeric_limits<float>::max());
                Vec3f run_max = Vec3f::Constant(std::numeric_limits<float>::lowest());
                for (size_t i = 0; i < count; ++i) {
                    const auto& inst = m_gpu_instances[size_t(scratch_indices[i])];
                    run_min = run_min.cwiseMin(Vec3f(inst.bounds_min[0], inst.bounds_min[1], inst.bounds_min[2]));
                    run_max = run_max.cwiseMax(Vec3f(inst.bounds_max[0], inst.bounds_max[1], inst.bounds_max[2]));
                    prefix_min[i] = run_min;
                    prefix_max[i] = run_max;
                }

                Vec3f suf_min = Vec3f::Constant(std::numeric_limits<float>::max());
                Vec3f suf_max = Vec3f::Constant(std::numeric_limits<float>::lowest());
                bool axis_improved = false;
                for (size_t split = count - 1; split > 0; --split) {
                    const auto& inst = m_gpu_instances[size_t(scratch_indices[split])];
                    suf_min = suf_min.cwiseMin(Vec3f(inst.bounds_min[0], inst.bounds_min[1], inst.bounds_min[2]));
                    suf_max = suf_max.cwiseMax(Vec3f(inst.bounds_max[0], inst.bounds_max[1], inst.bounds_max[2]));
                    const float cost = half_area(prefix_min[split - 1], prefix_max[split - 1]) * float(split) +
                                       half_area(suf_min, suf_max) * float(count - split);
                    if (cost < best_cost) {
                        best_cost = cost;
                        best_axis = axis;
                        best_split = split;
                        axis_improved = true;
                    }
                }
                if (axis_improved)
                    std::copy_n(scratch_indices.begin(), count, best_order.begin());
            }

            if (std::isfinite(best_cost)) {
                std::copy_n(best_order.begin(), count, inst_indices.begin() + std::ptrdiff_t(first));
            } else {
                const Vec3f c_ext = c_max - c_min;
                best_axis = 0;
                if (c_ext.y() > c_ext.x() && c_ext.y() >= c_ext.z())
                    best_axis = 1;
                else if (c_ext.z() > c_ext.x() && c_ext.z() >= c_ext.y())
                    best_axis = 2;
                best_split = count / 2;
                std::nth_element(inst_indices.begin() + std::ptrdiff_t(first),
                                 inst_indices.begin() + std::ptrdiff_t(first + best_split),
                                 inst_indices.begin() + std::ptrdiff_t(first + count),
                                 [&](int a, int b) {
                                     return compute_inst_centroid(a)[best_axis] < compute_inst_centroid(b)[best_axis];
                                 });
            }

            tlas_build_nodes[node_idx].split_axis = best_axis;
            const int left_id = build_tlas_node(first, best_split);
            const int right_id = build_tlas_node(first + best_split, count - best_split);
            tlas_build_nodes[node_idx].left = left_id;
            tlas_build_nodes[node_idx].right = right_id;
            return node_idx;
        };

        build_tlas_node(0, num_insts);
    }

    std::vector<PathTraceGpuNode> tlas_gpu_nodes;
    if (!tlas_build_nodes.empty()) {
        tlas_gpu_nodes.resize(tlas_build_nodes.size() > 1 ? tlas_build_nodes.size() + 1 : 1);
        std::vector<int> new_indices(tlas_build_nodes.size(), -1);
        std::vector<int> queue;
        queue.reserve(tlas_build_nodes.size());
        queue.push_back(0);
        new_indices[0] = 0;
        size_t next_child_idx = tlas_build_nodes.size() > 1 ? 2 : 1;
        size_t head = 0;

        while (head < queue.size()) {
            const int u = queue[head++];
            const TlasBuildNode& src = tlas_build_nodes[u];
            const int dst_idx = new_indices[u];
            PathTraceGpuNode& dst = tlas_gpu_nodes[dst_idx];

            for (int a = 0; a < 3; ++a) {
                dst.bounds_min[a] = src.bounds_min[a];
                dst.bounds_max[a] = src.bounds_max[a];
            }

            if (src.inst_idx >= 0) {
                dst.left_or_first = int32_t(src.inst_idx);
                dst.count_and_axis = 1u;
            } else {
                const int left_dst = int(next_child_idx);
                const int right_dst = int(next_child_idx + 1);
                next_child_idx += 2;

                dst.left_or_first = left_dst;
                dst.count_and_axis = uint32_t(src.split_axis) << 30;

                if (src.left >= 0) {
                    new_indices[src.left] = left_dst;
                    queue.push_back(src.left);
                }
                if (src.right >= 0) {
                    new_indices[src.right] = right_dst;
                    queue.push_back(src.right);
                }
            }
        }
        tlas_gpu_nodes.resize(next_child_idx);
    }

    if (m_gpu_tlas_buffer == 0)
        glsafe(::glGenBuffers(1, &m_gpu_tlas_buffer));
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_tlas_buffer));
    glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                          tlas_gpu_nodes.size() * sizeof(PathTraceGpuNode),
                          tlas_gpu_nodes.data(),
                          GL_DYNAMIC_DRAW));
    glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));

    m_transform_signature = transform_signature;
}

void PathTraceRenderer::render_composite(const Size& canvas_size, const std::function<void()>& draw_under)
{
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key);
    // The interactive image stays on screen until the first full resolution sample is complete. One
    // started again at another scale keeps the image of the last.
    const bool show_interactive = m_gpu_display_size[0] == 0 && m_gpu_interactive_size[0] > 0 && pool != nullptr && pool->owner == this;
    const unsigned int color_tex = show_interactive ? pool->interactive_display_image : m_gpu_display_image;
    const unsigned int bed_tex = show_interactive ? pool->interactive_trans_display_image : m_gpu_trans_display_image;
    const std::array<unsigned int, 2>& size = show_interactive ? m_gpu_interactive_size : m_gpu_display_size;
    const std::array<unsigned int, 2>& tex_extent = show_interactive ? pool->interactive_size : m_gpu_image_size;
    const uint32_t viewport_w = uint32_t(std::max(1, canvas_size.get_width()));
    const uint32_t viewport_h = uint32_t(std::max(1, canvas_size.get_height()));
    const bool upscale_color = viewport_w > size[0] || viewport_h > size[1];

    glsafe(::glDisable(GL_DEPTH_TEST));
    // Pass 1: modulate the rasterized bed by the path traced irradiance ratio. The texture holds
    // bed * (128 / 255) in RGBA8, scaled by 255 / 256 in pathtrace_composite so GL_DST_COLOR,
    // GL_SRC_COLOR (2 * src * dst) maps exact 128/255 to an exact 1.0 identity pass-through while
    // allowing both darkening (shadows) and brightening/tinting (indirect light).
    glsafe(::glEnable(GL_BLEND));
    glsafe(::glBlendFuncSeparate(GL_DST_COLOR, GL_SRC_COLOR, GL_ZERO, GL_ONE));
    render_pathtrace_composite_texture(m_canvas.m_background, bed_tex, size, tex_extent, false, 255.0f / 256.0f);
    if (draw_under) {
        glsafe(::glDisable(GL_BLEND));
        glsafe(::glEnable(GL_DEPTH_TEST));
        draw_under();
        glsafe(::glDisable(GL_DEPTH_TEST));
        glsafe(::glEnable(GL_BLEND));
    }
    // Pass 2: path traced objects over the modulated bed, in premultiplied color, which stays right
    // when the image is scaled up. Destination alpha stays at 1, or a Wayland compositor would treat
    // the edges of the objects as window transparency.
    glsafe(::glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA));
    render_pathtrace_composite_texture(m_canvas.m_background, color_tex, size, tex_extent, upscale_color, 1.0f);
    glsafe(::glDisable(GL_BLEND));
    glsafe(::glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA));
    glsafe(::glEnable(GL_DEPTH_TEST));
}

void PathTraceRenderer::resolve_image(GLShaderProgram& shader, const Camera& source_camera, bool interactive, uint32_t width, uint32_t height, uint32_t samples, int input_set)
{
    SharedImagePool* pool = find_shared_pool(m_shared_pool_key);
    if (pool == nullptr)
        return;
    // Progressive and reprojected interactive images follow per-pixel luminance variance, which
    // limits the filter by itself: it blends what is still noisy and leaves converged edges and
    // texture alone. Single-sample frames (and freshly disoccluded interactive pixels, handled per
    // pixel in the shader) have zero temporal variance and fall back to a wide luminance edge stop.
    const bool use_variance = samples >= 2;
    const float sqrt_samples = std::sqrt(float(std::max(1u, samples)));
    const float strength = interactive ? 1.0f : std::min(1.0f, 4.0f / sqrt_samples);
    // Interactive orbit frames run 2 a-trous passes (steps 1, 2); progressive/final run 3 (steps 1, 2, 4).
    const int passes = interactive ? 2 : 3;

    // Scaled camera basis matching pathtrace.comp NDC for symmetric point-to-plane depth stops.
    const bool is_ortho = source_camera.get_type() == Camera::EType::Ortho;
    const float aspect = float(width) / float(std::max(1u, height));
    const float scale_y = is_ortho
        ? (0.5f * float(source_camera.get_near_height()))
        : std::tan(float(source_camera.get_fov()) * 3.14159265358979323846f / 360.0f);
    const Vec3f cam_right = source_camera.get_dir_right().cast<float>().normalized() * (aspect * scale_y);
    const Vec3f cam_up = source_camera.get_dir_up().cast<float>().normalized() * scale_y;
    const Vec3f cam_forward = source_camera.get_dir_forward().cast<float>().normalized();

    const std::array<unsigned int, 4> inputs = (input_set == 0)
        ? std::array<unsigned int, 4>{ pool->accumulation_image, pool->trans_accumulation_image,
                                      pool->aux_normal_depth_image, pool->aux_albedo_image }
        : pool->history_images;
    for (size_t i = 0; i < inputs.size(); ++i) {
        glsafe(::glActiveTexture(GL_TEXTURE0 + GLenum(i)));
        glsafe(::glBindTexture(GL_TEXTURE_2D, inputs[i]));
    }
    glsafe(::glActiveTexture(GL_TEXTURE6));
    glsafe(::glBindTexture(GL_TEXTURE_2D, input_set == 0 ? pool->moment_image : pool->history_moment_image));
    glsafe(::glBindImageTexture(2, interactive ? pool->interactive_display_image : m_gpu_display_image,
                                0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8));
    glsafe(::glBindImageTexture(3, interactive ? pool->interactive_trans_display_image : m_gpu_trans_display_image,
                                0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8));

    shader.start_using();
    shader.set_uniform("accumulation_tex", 0);
    shader.set_uniform("bed_accumulation_tex", 1);
    shader.set_uniform("normal_depth_tex", 2);
    shader.set_uniform("albedo_tex", 3);
    shader.set_uniform("color_in_tex", 4);
    shader.set_uniform("bed_in_tex", 5);
    shader.set_uniform("moment_tex", 6);
    shader.set_uniform("use_variance", use_variance);
    shader.set_uniform("image_size", std::array<int, 2>{ int(width), int(height) });
    shader.set_uniform("strength", strength);
    shader.set_uniform("luminance_sigma", samples <= 1 ? 6.0f : 0.05f + 1.5f / sqrt_samples);
    shader.set_uniform("camera_right", cam_right);
    shader.set_uniform("camera_up", cam_up);
    shader.set_uniform("camera_forward", cam_forward);
    shader.set_uniform("is_ortho", is_ortho ? 1 : 0);
    for (int pass = 0; pass < passes; ++pass) {
        // Ping-pong: each pass writes one set of images and reads the other.
        const size_t out_set = size_t(pass % 2);
        const size_t in_set = 1 - out_set;
        glsafe(::glActiveTexture(GL_TEXTURE4));
        glsafe(::glBindTexture(GL_TEXTURE_2D, pool->denoise_images[in_set]));
        glsafe(::glActiveTexture(GL_TEXTURE5));
        glsafe(::glBindTexture(GL_TEXTURE_2D, pool->denoise_images[2 + in_set]));
        glsafe(::glBindImageTexture(0, pool->denoise_images[out_set], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F));
        glsafe(::glBindImageTexture(1, pool->denoise_images[2 + out_set], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F));
        shader.set_uniform("step_size", passes == 1 ? 0 : (1 << pass));
        shader.set_uniform("first_pass", pass == 0);
        shader.set_uniform("final_pass", pass == passes - 1);
        glsafe(::glDispatchCompute((width + 7u) / 8u, (height + 7u) / 8u, 1));
        glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));
    }
    shader.stop_using();

    for (int unit = 6; unit >= 0; --unit) {
        glsafe(::glActiveTexture(GL_TEXTURE0 + GLenum(unit)));
        glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
    }
    for (GLuint unit = 0; unit < 4; ++unit)
        glsafe(::glBindImageTexture(unit, 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, unit < 2 ? GL_RGBA16F : GL_RGBA8));
}

PathTraceRenderer::QualitySettings PathTraceRenderer::quality_settings() const
{
    std::string pt_quality = "medium";
    float resolution_scale = 1.0f;
    if (const AppConfig* cfg = wxGetApp().app_config) {
        const std::string q = cfg->get(SETTING_OPENGL_PATHTRACE_QUALITY);
        if (!q.empty())
            pt_quality = q;
        const std::string resolution = cfg->get(SETTING_OPENGL_PATHTRACE_RESOLUTION);
        resolution_scale = resolution == "auto" ? 0.0f : resolution == "75" ? 0.75f : resolution == "50" ? 0.5f : 1.0f;
    }

    uint32_t cfg_max_samples = 128u;
    int cfg_bounces = 2;
    int max_trans_bounces = 8;
    int shadow_max_hits = 8;
    int quality_preset = 1;
    // GPU time per frame of the progressive passes, which leaves the rest of a 60 Hz frame to the
    // rasterizer and the UI, and the range of the interactive resolution. Dense close-ups of toolpaths
    // need the low end of that range to keep orbiting at the 8 ms target.
    float tile_budget_ms = 10.0f;
    float min_orbit_scale = 0.18f;
    float max_orbit_scale = 1.00f;
    float adaptive_error = 2.0f;
    // Power-of-2 Owen-Sobol sample count for the Kubelka-Munk FILAMENT_LAYERS walk before
    // subsequent progressive samples reuse the accumulated mixed albedo.
    int layer_cache_samples = 16;
    // Measured on an RTX 4090 in a dense toolpath view, a sample at the full render size took 18 ms on
    // Medium and 150 ms on High with light through filament layers.
    float auto_sample_ms = 60.0f;

    if (pt_quality == "low") {
        cfg_max_samples = 64u;
        cfg_bounces = 1;
        max_trans_bounces = 4;
        shadow_max_hits = 4;
        quality_preset = 0;
        tile_budget_ms = 8.0f;
        min_orbit_scale = 0.15f;
        max_orbit_scale = 0.75f;
        adaptive_error = 4.0f;
        layer_cache_samples = 16;
        auto_sample_ms = 40.0f;
    } else if (pt_quality == "high") {
        cfg_max_samples = 256u;
        cfg_bounces = 2;
        max_trans_bounces = 12;
        shadow_max_hits = 8;
        quality_preset = 2;
        tile_budget_ms = 12.0f;
        min_orbit_scale = 0.20f;
        max_orbit_scale = 1.00f;
        adaptive_error = 1.0f;
        layer_cache_samples = 32;
        auto_sample_ms = 120.0f;
    } else {
        // Bounce rays start inside dense toolpaths and run incoherent, at several times the cost of
        // camera rays: on Medium the second bounce took a third of a toolpath sample, for half a
        // percent of its brightness. In Prepare it took a quarter of a sample of a Benchy filling the
        // view, for 0.7 steps of 8 bit sRGB on average. High keeps it.
        cfg_bounces = 1;
    }
    return { cfg_max_samples, cfg_bounces, max_trans_bounces, shadow_max_hits, quality_preset, tile_budget_ms, min_orbit_scale, max_orbit_scale, adaptive_error, layer_cache_samples, resolution_scale, auto_sample_ms };
}

// A scene this GPU cannot hold leaves an empty one at its signature: the rasterizer stands in until
// the geometry changes, without building it again every frame.
bool PathTraceRenderer::give_up_on_scene(size_t geom_signature, const char* reason)
{
    BOOST_LOG_TRIVIAL(warning) << "Path tracer: falling back to the rasterizer, " << reason;
    notify_pathtrace_fallback();
    release_scene();
    m_geom_signature = geom_signature;
    return false;
}

void PathTraceRenderer::update_scene_colors(const std::vector<ColorRGBA>& extruder_colors, const std::vector<int>& sss_families, size_t preview_color_signature)
{
    bool any_opacity_changed = false;
    bool has_translucent = false;

    if (m_canvas.m_canvas_type != GLCanvas3D::ECanvasType::CanvasPreview && !m_prepare_material_ext_id.empty()) {
        // Prepare stores one palette slot per extruder: update materials in O(palette) without scanning all triangles.
        std::vector<bool> slot_alpha_changed(m_gpu_materials.size(), false);
        for (size_t m = 0; m < m_gpu_materials.size(); ++m) {
            const size_t ext_id = m_prepare_material_ext_id[m];
            if (ext_id == 0 || ext_id == SIZE_MAX) {
                const float op = (m < m_prepare_material_alpha.size()) ? m_prepare_material_alpha[m] : 1.0f;
                if (op >= 0.005f && op < 0.96f)
                    has_translucent = true;
                continue;
            }
            const Vec4f lin_albedo = resolve_extruder_albedo(int(ext_id), nullptr, extruder_colors);
            const size_t ext_idx = (ext_id > 0) ? (ext_id - 1) : 0;
            const int sss_mode = sss_mode_for_extruder(sss_families, ext_idx, lin_albedo.w(), Vec3f{lin_albedo.x(), lin_albedo.y(), lin_albedo.z()});
            m_gpu_materials[m] = {lin_albedo.x(), lin_albedo.y(), lin_albedo.z(), pack_shading_meta(0.35f, sss_mode, false)};
            const float op = std::clamp(lin_albedo.w(), 0.0f, 1.0f);
            if (op >= 0.005f && op < 0.96f)
                has_translucent = true;
            if (std::abs(op - m_prepare_material_alpha[m]) > 1e-4f) {
                m_prepare_material_alpha[m] = op;
                slot_alpha_changed[m] = true;
                any_opacity_changed = true;
            }
        }
        m_gpu_material_alphas = m_prepare_material_alpha;
        m_scene_has_translucent = has_translucent;
        if (any_opacity_changed && !m_gpu_scene.triangles.empty() && !m_gpu_material_indices.empty()) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, m_gpu_scene.triangles.size()),
                [&](const tbb::blocked_range<size_t>& range) {
                    for (size_t i = range.begin(); i < range.end(); ++i) {
                        const uint32_t m = m_gpu_material_indices[i];
                        if (m < slot_alpha_changed.size() && slot_alpha_changed[m])
                            m_gpu_scene.triangles[i].c[3] = m_prepare_material_alpha[m];
                    }
                });
        }
        if (m_gpu_scene_signature == m_geom_signature) {
            if (m_gpu_material_buffer != 0) {
                const std::array<float, 4> no_mat{0.0f, 0.0f, 0.0f, 0.0f};
                glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_material_buffer));
                glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                                      std::max(m_gpu_materials.size() * sizeof(std::array<float, 4>), size_t(16)),
                                      m_gpu_materials.empty() ? no_mat.data() : m_gpu_materials.front().data(),
                                      GL_DYNAMIC_DRAW));
            }
            if (m_gpu_km_buffer != 0)
                upload_km_palette_buffer(m_gpu_km_buffer, m_gpu_materials);
            glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));
            if (any_opacity_changed)
                patch_triangle_opacities_gpu(m_prepare_material_alpha);
        }
        m_preview_color_signature = preview_color_signature;
        return;
    }

    if (m_canvas.m_canvas_type != GLCanvas3D::ECanvasType::CanvasPreview) {
        m_preview_color_signature = preview_color_signature;
        return;
    }

    const size_t prim_count = m_gpu_tri_vertex_id.size();
    if (prim_count == 0) {
        m_preview_color_signature = preview_color_signature;
        return;
    }

    const std::shared_ptr<const std::vector<libvgcode::PathVertex>> vertices_snap =
        m_canvas.m_gcode_viewer.get_gcode_vertices_snapshot();
    if (!vertices_snap || vertices_snap->empty()) {
        m_preview_color_signature = preview_color_signature;
        return;
    }
    const auto& vertices = *vertices_snap;
    const libvgcode::EViewType view_type = m_canvas.m_gcode_viewer.get_view_type();
    const std::vector<PreviewFilamentColor> preview_fil_colors =
        build_preview_filament_colors(view_type, extruder_colors);

    // O(palette) fast-path for Summary/Tool filament color or opacity edits when every extrusion
    // palette slot maps 1-to-1 to a unique extruder/color_id without per-layer splits.
    if (view_type == m_preview_palette_view_type &&
        m_preview_palette_by_extruder &&
        !m_gpu_materials.empty() &&
        m_preview_palette_rep_vid.size() == m_gpu_materials.size() &&
        m_gpu_material_alphas.size() == m_gpu_materials.size()) {
        for (size_t m = 0; m < m_gpu_materials.size(); ++m) {
            const uint32_t vid = m_preview_palette_rep_vid[m];
            if (vid == UINT32_MAX || vid >= vertices.size()) {
                const float op = m_gpu_material_alphas[m];
                if (op >= 0.005f && op < 0.96f)
                    has_translucent = true;
                continue;
            }
            const libvgcode::PathVertex& v = vertices[vid];
            const libvgcode::Color c = m_canvas.m_gcode_viewer.get_gcode_vertex_color(v);
            if (v.is_option() || v.is_travel() || v.is_wipe()) {
                const Vec4f lin = to_linear_albedo(float(c[0]) / 255.0f, float(c[1]) / 255.0f, float(c[2]) / 255.0f, 1.0f);
                m_gpu_materials[m] = {lin.x(), lin.y(), lin.z(), pack_shading_meta(0.35f, 0, true)};
                continue;
            }
            const uint8_t a = m_canvas.m_gcode_viewer.get_gcode_vertex_alpha(v);
            const float opacity = std::clamp(float(a) / 255.0f, 0.0f, 1.0f);
            if (opacity >= 0.005f && opacity < 0.96f)
                has_translucent = true;
            const Vec3f lin_rgb = resolve_preview_linear_rgb(preview_fil_colors, v.extruder_id, c[0], c[1], c[2]);
            const size_t ext_idx = (v.extruder_id > 0) ? size_t(v.extruder_id - 1) : 0;
            const int sss_mode = sss_mode_for_extruder(sss_families, ext_idx, opacity, lin_rgb);
            m_gpu_materials[m] = {lin_rgb.x(), lin_rgb.y(), lin_rgb.z(), pack_shading_meta(0.35f, sss_mode, false)};
            if (std::abs(m_gpu_material_alphas[m] - opacity) > 1e-4f) {
                m_gpu_material_alphas[m] = opacity;
                any_opacity_changed = true;
            }
        }
        m_scene_has_translucent = has_translucent;
        if (any_opacity_changed && !m_gpu_scene.triangles.empty() && m_gpu_material_indices.size() >= m_gpu_scene.triangles.size()) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, m_gpu_scene.triangles.size()),
                [&](const tbb::blocked_range<size_t>& range) {
                    for (size_t i = range.begin(); i < range.end(); ++i) {
                        if (m_gpu_scene.triangles[i].c[3] > 1.5f)
                            continue;
                        const uint32_t m = m_gpu_material_indices[i];
                        if (m < m_gpu_material_alphas.size())
                            m_gpu_scene.triangles[i].c[3] = m_gpu_material_alphas[m];
                    }
                });
        }
        if (m_gpu_scene_signature == m_geom_signature) {
            if (m_gpu_material_buffer != 0) {
                const std::array<float, 4> no_mat{0.0f, 0.0f, 0.0f, 0.0f};
                glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_material_buffer));
                glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                                      std::max(m_gpu_materials.size() * sizeof(std::array<float, 4>), size_t(16)),
                                      m_gpu_materials.empty() ? no_mat.data() : m_gpu_materials.front().data(),
                                      GL_DYNAMIC_DRAW));
            }
            if (m_gpu_km_buffer != 0)
                upload_km_palette_buffer(m_gpu_km_buffer, m_gpu_materials);
            glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));
            if (any_opacity_changed)
                patch_triangle_opacities_gpu(m_gpu_material_alphas);
        }
        m_preview_color_signature = preview_color_signature;
        return;
    }

    // Parallel fallback for view-type switches and per-layer M600 color overrides.
    const bool had_translucent = m_scene_has_translucent;
    const std::vector<std::array<float, 4>> old_materials = m_gpu_materials;
    const std::vector<float> old_alphas = m_gpu_material_alphas;
    const std::vector<uint32_t> old_indices = m_gpu_material_indices;

    std::vector<uint32_t> new_indices(prim_count, 0u);
    std::vector<PaletteChunkSlice> slices;
    std::atomic<bool> atomic_translucent{false};
    std::atomic<bool> atomic_opacity_changed{false};

    pack_palette_chunks(0, prim_count,
        [&](size_t i) -> PaletteEntrySpec {
            const uint32_t v_id = m_gpu_tri_vertex_id[i];
            if (v_id == UINT32_MAX || v_id >= vertices.size()) {
                if (i < old_indices.size() && old_indices[i] < old_materials.size()) {
                    const uint32_t om = old_indices[i];
                    const float oa = (om < old_alphas.size()) ? old_alphas[om] : 1.0f;
                    return {old_materials[om], oa, UINT32_MAX, UINT32_MAX};
                }
                return {{PLATE_ALBEDO[0], PLATE_ALBEDO[1], PLATE_ALBEDO[2], 0.35f}, 1.0f, UINT32_MAX, UINT32_MAX};
            }
            const libvgcode::PathVertex& v = vertices[v_id];
            const libvgcode::Color c = m_canvas.m_gcode_viewer.get_gcode_vertex_color(v);
            if (v.is_option() || v.is_travel() || v.is_wipe()) {
                const Vec4f lin = to_linear_albedo(float(c[0]) / 255.0f, float(c[1]) / 255.0f, float(c[2]) / 255.0f, 1.0f);
                return {{lin.x(), lin.y(), lin.z(), pack_shading_meta(0.35f, 0, true)}, preview_overlay_opacity(v), v_id, UINT32_MAX};
            }
            const uint8_t a = m_canvas.m_gcode_viewer.get_gcode_vertex_alpha(v);
            const float opacity = std::clamp(float(a) / 255.0f, 0.0f, 1.0f);
            if (opacity >= 0.005f && opacity < 0.96f)
                atomic_translucent.store(true, std::memory_order_relaxed);
            if (i < old_indices.size() && old_indices[i] < old_alphas.size() &&
                std::abs(old_alphas[old_indices[i]] - opacity) > 1e-4f)
                atomic_opacity_changed.store(true, std::memory_order_relaxed);
            const Vec3f lin_rgb = resolve_preview_linear_rgb(preview_fil_colors, v.extruder_id, c[0], c[1], c[2]);
            const size_t ext_idx = (v.extruder_id > 0) ? size_t(v.extruder_id - 1) : 0;
            const int sss_mode = sss_mode_for_extruder(sss_families, ext_idx, opacity, lin_rgb);
            const uint32_t ext_tag = preview_extruder_palette_tag(view_type, v);
            return {{lin_rgb.x(), lin_rgb.y(), lin_rgb.z(), pack_shading_meta(0.35f, sss_mode, false)}, opacity, v_id, ext_tag};
        },
        new_indices, slices);

    std::vector<std::array<float, 4>> new_materials;
    std::vector<float> new_alphas;
    std::vector<uint32_t> new_rep_vids;
    finalize_palette_slices(slices, new_materials, new_alphas, new_rep_vids, new_indices);

    has_translucent = atomic_translucent.load(std::memory_order_relaxed);
    any_opacity_changed = had_translucent || has_translucent || atomic_opacity_changed.load(std::memory_order_relaxed);

    m_scene_has_translucent = has_translucent;
    m_gpu_materials = std::move(new_materials);
    m_gpu_material_alphas = std::move(new_alphas);
    m_preview_palette_rep_vid = std::move(new_rep_vids);
    m_gpu_material_indices = std::move(new_indices);
    m_preview_palette_view_type = view_type;
    m_preview_palette_by_extruder = is_preview_palette_by_extruder(view_type, vertices, m_gpu_materials, m_preview_palette_rep_vid);

    if (any_opacity_changed && !m_gpu_scene.triangles.empty() && m_gpu_material_indices.size() >= m_gpu_scene.triangles.size()) {
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_gpu_scene.triangles.size()),
            [&](const tbb::blocked_range<size_t>& range) {
                for (size_t i = range.begin(); i < range.end(); ++i) {
                    if (m_gpu_scene.triangles[i].c[3] > 1.5f)
                        continue;
                    const uint32_t m = m_gpu_material_indices[i];
                    if (m < m_gpu_material_alphas.size())
                        m_gpu_scene.triangles[i].c[3] = m_gpu_material_alphas[m];
                }
            });
    }

    if (m_gpu_shading_buffer != 0 && m_gpu_scene_signature == m_geom_signature) {
        // Orphan the shading SSBO via glBufferData instead of stalling on glBufferSubData while
        // previous frames may still read it on the GPU.
        glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_shading_buffer));
        glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                              m_gpu_material_indices.size() * sizeof(uint32_t),
                              m_gpu_material_indices.data(),
                              GL_DYNAMIC_DRAW));
        if (m_gpu_material_buffer != 0) {
            const std::array<float, 4> no_mat{0.0f, 0.0f, 0.0f, 0.0f};
            glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_gpu_material_buffer));
            glsafe(::glBufferData(GL_SHADER_STORAGE_BUFFER,
                                  std::max(m_gpu_materials.size() * sizeof(std::array<float, 4>), size_t(16)),
                                  m_gpu_materials.empty() ? no_mat.data() : m_gpu_materials.front().data(),
                                  GL_DYNAMIC_DRAW));
        }
        if (m_gpu_km_buffer != 0)
            upload_km_palette_buffer(m_gpu_km_buffer, m_gpu_materials);
        glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));
        if (any_opacity_changed)
            patch_triangle_opacities_gpu(m_gpu_material_alphas);
    }
    m_preview_color_signature = preview_color_signature;
}

bool PathTraceRenderer::upload_scene(size_t geom_signature)
{
    const PathTraceGpuScene& scene = m_gpu_scene;
    const auto bytes = [](const auto& buffer) { return buffer.size() * sizeof(buffer[0]); };
    GLint64 max_block_size = 0;
    glsafe(::glGetInteger64v(GL_MAX_SHADER_STORAGE_BLOCK_SIZE, &max_block_size));
    const size_t largest_buffer = std::max({ bytes(scene.nodes), bytes(scene.triangles), bytes(m_gpu_material_indices),
                                             bytes(m_gpu_materials), bytes(scene.normals) });
    if (max_block_size > 0 && largest_buffer > size_t(max_block_size))
        return give_up_on_scene(geom_signature, "the scene exceeds the largest shader storage block of this GPU");

    // Without shading normals the binding still needs a buffer, which the shader never reads.
    const PathTraceGpuNormals no_normals{};
    const std::array<float, 4> no_mat{0.0f, 0.0f, 0.0f, 0.0f};
    const auto try_upload = [&]() {
        const bool ok =
            upload_storage_buffer(m_gpu_node_buffer, bytes(scene.nodes), scene.nodes.data(), GL_STATIC_DRAW) &&
            upload_storage_buffer(m_gpu_triangle_buffer, bytes(scene.triangles), scene.triangles.data(), GL_DYNAMIC_DRAW) &&
            upload_storage_buffer(m_gpu_shading_buffer, bytes(m_gpu_material_indices), m_gpu_material_indices.data(), GL_DYNAMIC_DRAW) &&
            upload_storage_buffer(m_gpu_material_buffer, std::max(bytes(m_gpu_materials), sizeof(no_mat)),
                                  m_gpu_materials.empty() ? no_mat.data() : m_gpu_materials.front().data(), GL_DYNAMIC_DRAW) &&
            upload_km_palette_buffer(m_gpu_km_buffer, m_gpu_materials) &&
            upload_storage_buffer(m_gpu_normal_buffer, std::max(bytes(scene.normals), sizeof(PathTraceGpuNormals)),
                                  scene.normals.empty() ? no_normals.data() : scene.normals.front().data(), GL_STATIC_DRAW);
        glsafe(::glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0));
        return ok;
    };
    if (!try_upload() && (!evict_other_scenes() || !try_upload()))
        return give_up_on_scene(geom_signature, "out of GPU memory for the scene");

    m_gpu_scene_signature = m_geom_signature;
    m_gpu_prim_count = scene.triangles.size();
    m_gpu_has_vertex_normals = !scene.normals.empty() && scene.normals.size() == scene.triangles.size();
    // Pre-warm the tiny opacity-patch compute shader asynchronously so opacity edits patch directly
    // on GPU without retaining CPU triangle buffers.
    (void) opacity_patch_shader(false);
    // Free CPU copies of geometry buffers once uploaded; opacity changes patch m_gpu_triangle_buffer
    // directly on GPU via pathtrace_opacity_patch.comp.
    clear_and_shrink(m_gpu_scene.nodes);
    clear_and_shrink(m_gpu_scene.triangles);
    clear_and_shrink(m_gpu_scene.normals);
    clear_and_shrink(m_gpu_scene.original_indices);
    if (m_canvas.m_canvas_type != GLCanvas3D::ECanvasType::CanvasPreview)
        clear_and_shrink(m_gpu_material_indices);
    return true;
}

bool PathTraceRenderer::allocate_display_images(uint32_t full_width, uint32_t full_height, size_t geom_signature)
{
    const auto try_alloc = [&]() {
        glsafe(::glActiveTexture(GL_TEXTURE0));
        const bool ok =
            allocate_texture_2d(m_gpu_display_image, full_width, full_height, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR) &&
            allocate_texture_2d(m_gpu_trans_display_image, full_width, full_height, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR);
        glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
        return ok;
    };
    if (!try_alloc() && (!evict_other_scenes() || !try_alloc()))
        return give_up_on_scene(geom_signature, "out of GPU memory for the images");

    m_gpu_image_size = {full_width, full_height};
    m_gpu_interactive_size = {0, 0};
    m_history.valid = false;
    reset_accumulation();
    return true;
}

bool PathTraceRenderer::acquire_shared_images(uint32_t full_width, uint32_t full_height,
                                              uint32_t max_interactive_width, uint32_t max_interactive_height,
                                              size_t geom_signature, bool need_layer_cache)
{
    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);
    if (pool == nullptr)
        return give_up_on_scene(geom_signature, "out of GPU memory for the images");

    // Register before potential eviction so releasing another tab never deletes this pool.
    if (std::find(pool->active_users.begin(), pool->active_users.end(), this) == pool->active_users.end())
        pool->active_users.push_back(this);

    const bool need_full = (pool->accumulation_image == 0 || pool_needs_realloc(pool->full_size, full_width, full_height));
    const bool need_interactive = (pool->interactive_display_image == 0 ||
                                   pool_needs_realloc(pool->interactive_size, max_interactive_width, max_interactive_height));
    const uint32_t alloc_full_w = need_full ? std::max(full_width, pool->full_size[0]) : pool->full_size[0];
    const uint32_t alloc_full_h = need_full ? std::max(full_height, pool->full_size[1]) : pool->full_size[1];
    // When shrinking (>25% smaller), use the requested dimensions instead of keeping the oversized max.
    const uint32_t target_full_w = (pool->full_size[0] > full_width + full_width / 4u || pool->full_size[1] > full_height + full_height / 4u)
        ? full_width : alloc_full_w;
    const uint32_t target_full_h = (pool->full_size[0] > full_width + full_width / 4u || pool->full_size[1] > full_height + full_height / 4u)
        ? full_height : alloc_full_h;
    const bool shrink_inter = pool->interactive_size[0] > max_interactive_width + max_interactive_width / 4u ||
                              pool->interactive_size[1] > max_interactive_height + max_interactive_height / 4u;
    const uint32_t target_inter_w = shrink_inter ? max_interactive_width : std::max(max_interactive_width, pool->interactive_size[0]);
    const uint32_t target_inter_h = shrink_inter ? max_interactive_height : std::max(max_interactive_height, pool->interactive_size[1]);
    const bool need_layer_alloc = need_layer_cache &&
        (pool->layer_albedo_image == 0 ||
         pool->layer_cache_size[0] != target_full_w || pool->layer_cache_size[1] != target_full_h);
    const bool need_inter_layer_alloc = need_layer_cache &&
        (pool->history_layer_albedo_image == 0 ||
         pool->history_layer_size[0] != target_inter_w || pool->history_layer_size[1] != target_inter_h);
    if (need_full || need_interactive || need_layer_alloc || need_inter_layer_alloc) {

        const auto try_alloc_pool = [&]() {
            bool ok = true;
            glsafe(::glActiveTexture(GL_TEXTURE0));
            if (need_full) {
                if (!need_layer_cache)
                    pool->release_layer_cache_gl_resources();
                ok = ok &&
                     allocate_texture_2d(pool->accumulation_image, target_full_w, target_full_h, GL_RGBA32F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->trans_accumulation_image, target_full_w, target_full_h, GL_RGBA32F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->aux_normal_depth_image, target_full_w, target_full_h, GL_RGBA16F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->aux_albedo_image, target_full_w, target_full_h, GL_RGBA8, GL_UNSIGNED_BYTE, GL_NEAREST) &&
                     allocate_texture_2d(pool->moment_image, target_full_w, target_full_h, GL_RG32F, GL_FLOAT, GL_NEAREST);
                for (unsigned int& tex : pool->denoise_images)
                    ok = ok && allocate_texture_2d(tex, target_full_w, target_full_h, GL_RGBA16F, GL_FLOAT, GL_NEAREST);
            }
            if (need_layer_alloc) {
                ok = ok &&
                     allocate_texture_2d(pool->layer_albedo_image, target_full_w, target_full_h, GL_RGBA16F, GL_FLOAT, GL_NEAREST);
            }
            if (need_interactive) {
                ok = ok &&
                     allocate_texture_2d(pool->interactive_display_image, target_inter_w, target_inter_h, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR) &&
                     allocate_texture_2d(pool->interactive_trans_display_image, target_inter_w, target_inter_h, GL_RGBA8, GL_UNSIGNED_BYTE, GL_LINEAR) &&
                     allocate_texture_2d(pool->history_images[0], target_inter_w, target_inter_h, GL_RGBA32F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->history_images[1], target_inter_w, target_inter_h, GL_RGBA32F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->history_images[2], target_inter_w, target_inter_h, GL_RGBA16F, GL_FLOAT, GL_NEAREST) &&
                     allocate_texture_2d(pool->history_images[3], target_inter_w, target_inter_h, GL_RGBA8, GL_UNSIGNED_BYTE, GL_NEAREST) &&
                     allocate_texture_2d(pool->history_moment_image, target_inter_w, target_inter_h, GL_RG32F, GL_FLOAT, GL_NEAREST);
            }
            if (need_inter_layer_alloc) {
                ok = ok &&
                     allocate_texture_2d(pool->history_layer_albedo_image, target_inter_w, target_inter_h, GL_RGBA16F, GL_FLOAT, GL_NEAREST);
            }
            glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            return ok;
        };

        if (!try_alloc_pool() && (!evict_other_scenes() || !try_alloc_pool())) {
            pool->release_gl_resources();
            return give_up_on_scene(geom_signature, "out of GPU memory for the images");
        }

        if (need_full) {
            pool->full_size = {target_full_w, target_full_h};
            pool->owner = nullptr;
            m_history.valid = false;
            m_gpu_interactive_size = {0, 0};
            m_layer_cache_filtered = false;
            m_gpu_samples = m_gpu_display_size[0] > 0 ? 1u : 0u;
            m_tile_cursor = 0;
            m_last_resolved_samples = 0;
        }
        if (need_layer_alloc) {
            pool->layer_cache_size = {target_full_w, target_full_h};
            m_layer_cache_filtered = false;
            m_history.valid = false;
        }
        if (need_interactive) {
            pool->interactive_size = {target_inter_w, target_inter_h};
            m_history.valid = false;
            m_gpu_interactive_size = {0, 0};
        }
        if (need_inter_layer_alloc) {
            pool->history_layer_size = {target_inter_w, target_inter_h};
            m_history.valid = false;
        }
    }

    pool->owner = this;
    return true;
}

int PathTraceRenderer::count_in_flight_gpu_timers() const
{
    int count = 0;
    for (const bool in_flight : m_gpu_timer_query_in_flight) {
        if (in_flight)
            ++count;
    }
    return count;
}

void PathTraceRenderer::read_back_gpu_times(int write_query_idx, uint32_t full_width, float min_orbit_scale, float max_orbit_scale, float tile_budget_ms)
{
    // Read back the GPU time of completed dispatches without ever blocking the GUI thread on
    // in-flight queries (including the oldest slot at offset == 0).
    for (int offset = 0; offset < GPU_TIMER_SLOTS; ++offset) {
        const int slot = (write_query_idx + offset) % GPU_TIMER_SLOTS;
        if (!m_gpu_timer_query_in_flight[size_t(slot)])
            continue;
        GLint available = 0;
        glsafe(::glGetQueryObjectiv(m_gpu_timer_queries[size_t(2 * slot + 1)], GL_QUERY_RESULT_AVAILABLE, &available));
        if (!available)
            continue;
        GLuint64 begin_ns = 0;
        GLuint64 end_ns = 0;
        glsafe(::glGetQueryObjectui64v(m_gpu_timer_queries[size_t(2 * slot)], GL_QUERY_RESULT, &begin_ns));
        glsafe(::glGetQueryObjectui64v(m_gpu_timer_queries[size_t(2 * slot + 1)], GL_QUERY_RESULT, &end_ns));
        const float elapsed_ms = float(double(end_ns > begin_ns ? end_ns - begin_ns : 0) * 1e-6);
        m_gpu_dispatch_time_ms = elapsed_ms;
        if (m_gpu_timer_is_interactive[size_t(slot)]) {
            const bool first_measurement = m_gpu_dispatch_interactive_ms.empty();
            m_gpu_dispatch_interactive_ms.add(elapsed_ms);
            // The cost of an interactive frame follows its pixel count, so the scale that meets
            // the 8 ms target follows from the one measured at once. Clamp the divisor rather than
            // skipping sub-0.2 ms frames (otherwise fast GPUs freeze at the initial floor); jump
            // most of the way on the first timed frame, then damp upward steps gradually.
            if (elapsed_ms > 0.0f && full_width > 0) {
                const float measured_scale = float(m_gpu_timer_res[size_t(slot)][0]) / float(full_width);
                const float ideal_scale = measured_scale * std::sqrt(8.0f / std::max(elapsed_ms, 0.2f));
                const float next_scale = ideal_scale < m_dynamic_orbit_scale
                    ? ideal_scale
                    : (first_measurement
                        ? 0.85f * ideal_scale
                        : m_dynamic_orbit_scale + 0.25f * (ideal_scale - m_dynamic_orbit_scale));
                m_dynamic_orbit_scale = std::clamp(next_scale, min_orbit_scale, max_orbit_scale);
            }
        } else {
            m_gpu_dispatch_full_res_ms.add(elapsed_ms);
            // Ignore progressive tile timings from an earlier phase epoch (e.g. FILAMENT_LAYERS Phase 1).
            if (m_gpu_timer_slot_epoch[size_t(slot)] == m_gpu_timer_epoch) {
                // Short end-of-sample tails fill too few multiprocessors to extrapolate per-tile cost,
                // unless they still exceeded the frame budget on their own.
                const bool skip_short = m_gpu_timer_short_tail[size_t(slot)] && elapsed_ms < tile_budget_ms;
                if (m_gpu_timer_tiles[size_t(slot)] > 0 && !skip_short) {
                    const bool urgent_cutback = elapsed_ms > 1.35f * tile_budget_ms;
                    m_gpu_ms_per_tile = m_gpu_ms_per_tile_filter.add(elapsed_ms / float(m_gpu_timer_tiles[size_t(slot)]), urgent_cutback);
                }
            }
        }
        m_gpu_timer_query_in_flight[size_t(slot)] = false;
    }
}

bool PathTraceRenderer::choose_progressive_scale(uint32_t full_width, uint32_t full_height, float target_sample_ms)
{
    // A sample at the full render size that takes the GPU longer than the target leaves the image noisy
    // for long on a slower GPU. The GPU time of a sample follows its pixel count, so the scale that meets
    // it follows from the time per tile, down to half the size on each side, below which the image turns
    // visibly soft.
    constexpr float min_scale = 0.5f;
    if (m_progressive_scale_chosen || m_gpu_ms_per_tile <= 0.0f)
        return false;
    m_progressive_scale_chosen = true;
    const float full_sample_ms = m_gpu_ms_per_tile * float(full_width) * float(full_height) / float(PT_TILE_SIZE * PT_TILE_SIZE);
    const float ideal = std::clamp(std::sqrt(target_sample_ms / std::max(full_sample_ms, 1e-3f)), min_scale, 1.0f);
    // In steps of 5%, and only on a clear change: a scale that changed from one camera position to the
    // next would change the sharpness of the image with it.
    const float stepped = std::floor(ideal * 20.0f + 1e-3f) / 20.0f;
    // Allow returning all the way to 100% once clearly below the budget: at 90% or 95%,
    // m_progressive_scale + 0.125 exceeds 1.0 and would otherwise trap the scale below 100%.
    const bool recover_full = m_progressive_scale < 1.0f && full_sample_ms <= target_sample_ms * 0.85f;
    if (!recover_full && stepped > m_progressive_scale - 0.075f && stepped < m_progressive_scale + 0.125f)
        return false;
    m_progressive_scale = recover_full ? 1.0f : stepped;
    return true;
}

bool PathTraceRenderer::can_step_without_present() const
{
    if (!is_enabled() || m_waiting_for_shaders || m_bvh_future.valid() || m_bvh_job_signature != 0)
        return false;
    if (m_is_interactive || m_gpu_samples == 0 || m_gpu_samples >= (m_max_samples + 1u))
        return false;
    if (m_gpu_display_image == 0)
        return false;
    const SharedImagePool* pool = find_shared_pool(m_shared_pool_key);
    if (pool == nullptr || pool->owner != this)
        return false;
    return m_gpu_display_size[0] > 0 || (pool->interactive_display_image != 0 && m_gpu_interactive_size[0] > 0);
}

PathTraceRenderer::StepResult PathTraceRenderer::step_progressive(const Camera& source_camera, const Size& canvas_size)
{
    StepResult step = StepResult::NeedFullRender;
    render_impl(source_camera, canvas_size, {}, true, step);
    return step;
}

bool PathTraceRenderer::render(const Camera& source_camera, const Size& canvas_size, const std::function<void()>& draw_under)
{
    StepResult step = StepResult::NeedFullRender;
    return render_impl(source_camera, canvas_size, draw_under, false, step);
}

bool PathTraceRenderer::render_impl(const Camera& source_camera, const Size& canvas_size, const std::function<void()>& draw_under, bool step_only, StepResult& out_step)
{
    out_step = StepResult::NeedFullRender;
    const bool was_just_resolved = m_just_resolved_in_step;
    m_just_resolved_in_step = false;
    if (step_only && (!is_enabled() || m_waiting_for_shaders || m_bvh_future.valid() || m_bvh_job_signature != 0 ||
                      m_canvas.m_camera_movement || m_canvas.m_mouse.dragging || m_canvas.m_gizmos.is_dragging() ||
                      m_gpu_samples == 0 || m_gpu_display_image == 0))
        return false;
    size_t geom_signature = 0;
    const auto combine_geom = [&geom_signature](const auto& value) { boost::hash_combine(geom_signature, value); };

    size_t transform_signature = 0;
    const auto combine_transform = [&transform_signature](const auto& value) { boost::hash_combine(transform_signature, value); };

    const std::vector<ColorRGBA> extruder_colors =
        (wxGetApp().plater() != nullptr) ? wxGetApp().plater()->get_extruders_colors() : std::vector<ColorRGBA>{};
    if (!m_sss_families_cached || (!step_only && !m_canvas.m_camera_movement && !m_canvas.m_mouse.dragging)) {
        m_cached_sss_families = build_extruder_sss_families();
        m_sss_families_cached = true;
    }
    const std::vector<int>& sss_families = m_cached_sss_families;

    combine_geom(size_t(m_canvas.m_canvas_type));
    combine_geom(size_t(wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_PHONG_SMOOTH_NORMALS)));
    float preview_z_max = 1e10f;
    int preview_move_min = -1;
    int preview_move_max = -1;
    size_t preview_color_signature = 0;
    const auto combine_color = [&preview_color_signature](const auto& value) { boost::hash_combine(preview_color_signature, value); };
    for (const ColorRGBA& c : extruder_colors) {
        combine_color(c.r());
        combine_color(c.g());
        combine_color(c.b());
        combine_color(c.a());
    }
    // Another type of filament in the same color scatters differently.
    for (const int family : sss_families)
        combine_color(family);
    if (m_canvas.m_model != nullptr && m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasView3D) {
        for (const GLVolume* volume : m_canvas.m_volumes.volumes) {
            if (volume == nullptr)
                continue;
            combine_color(volume->color.r());
            combine_color(volume->color.g());
            combine_color(volume->color.b());
            combine_color(volume->color.a());
        }
    }
    combine_color(size_t(m_canvas.m_gcode_viewer.is_translucent_filaments()));

    PartPlateList& plate_list = wxGetApp().plater()->get_partplate_list();
    PartPlate* current_plate = plate_list.get_curr_plate();
    const bool plate_visible = m_canvas.is_bed_visible() && current_plate != nullptr;
    combine_geom(size_t(plate_visible));
    if (plate_visible) {
        combine_geom(size_t(plate_list.get_plate_count()));
        if (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasView3D) {
            for (size_t p_idx = 0; p_idx < plate_list.get_plate_count(); ++p_idx) {
                if (const PartPlate* pl = plate_list.get_plate(int(p_idx))) {
                    for (const Vec2d& point : pl->get_shape()) {
                        combine_geom(point.x());
                        combine_geom(point.y());
                    }
                }
            }
        } else {
            for (const Vec2d& point : current_plate->get_shape()) {
                combine_geom(point.x());
                combine_geom(point.y());
            }
        }
    }

    if (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview) {
        const libvgcode::EViewType view_type = m_canvas.m_gcode_viewer.get_view_type();
        combine_color(size_t(view_type));
        // Which moves merge into a run depends on these views, see extract_preview_toolpaths().
        combine_geom(view_colored_per_move(view_type) ? size_t(view_type) + 1 : 0);
        if (view_type == libvgcode::EViewType::Overhang) {
            const libvgcode::Viewer& raw_viewer = m_canvas.m_gcode_viewer.get_viewer();
            const size_t pct = size_t(raw_viewer.is_overhang_percentage());
            const size_t log_scale = size_t(raw_viewer.is_overhang_logarithmic());
            combine_color(pct);
            combine_color(log_scale);
            combine_geom(pct);
            combine_geom(log_scale);
        }
        combine_geom(m_canvas.m_gcode_viewer.get_vertices_count());
        combine_geom(m_canvas.m_gcode_viewer.get_layers_count());
        const BoundingBoxf3& gcode_bb = m_canvas.m_gcode_viewer.get_paths_bounding_box();
        for (double v : {gcode_bb.min.x(), gcode_bb.min.y(), gcode_bb.min.z(), gcode_bb.max.x(), gcode_bb.max.y(), gcode_bb.max.z()})
            combine_geom(v);
        for (size_t r = 0; r < libvgcode::GCODE_EXTRUSION_ROLES_COUNT; ++r)
            combine_geom(size_t(m_canvas.m_gcode_viewer.is_extrusion_role_drawn(libvgcode::EGCodeExtrusionRole(r))));
        for (const libvgcode::EOptionType option : PREVIEW_MARKER_OPTIONS)
            combine_geom(size_t(m_canvas.m_gcode_viewer.is_option_visible(option)));
        combine_geom(size_t(m_canvas.m_gcode_viewer.is_option_visible(libvgcode::EOptionType::Travels)));
        combine_geom(size_t(m_canvas.m_gcode_viewer.is_option_visible(libvgcode::EOptionType::Wipes)));
        if (m_canvas.m_gcode_viewer.has_data() && m_canvas.m_gcode_viewer.get_vertices_count() > 0) {
            const libvgcode::Interval& visible_range = m_canvas.m_gcode_viewer.get_gcode_view_visible_range();
            const libvgcode::Interval& full_range    = m_canvas.m_gcode_viewer.get_gcode_view_full_range();
            const uint32_t min_v = m_canvas.m_gcode_viewer.is_top_layer_only_view_range()
                ? uint32_t(full_range[0])
                : uint32_t(visible_range[0]);
            const uint32_t max_v = uint32_t(visible_range[1]);
            // The moves hide what the sliders hide, as in the rasterized preview. The top of the visible
            // layers also culls the boxes of the BVH, but only where each layer lies above the one before:
            // a print by object starts every object at the bed again. Nor while the travels show, whose
            // z hops rise above it.
            preview_move_min = int(min_v);
            preview_move_max = int(max_v);
            const size_t layers_cache_sig = (geom_signature != 0) ? geom_signature : 1;
            if (layers_cache_sig != m_cached_preview_layers_sig ||
                m_cached_preview_layer_zs.size() != m_canvas.m_gcode_viewer.get_layers_count()) {
                m_cached_preview_layer_zs = m_canvas.m_gcode_viewer.get_layers_zs();
                m_cached_preview_layers_sorted = !m_cached_preview_layer_zs.empty() &&
                                                 std::is_sorted(m_cached_preview_layer_zs.begin(), m_cached_preview_layer_zs.end());
                m_cached_preview_layers_sig = layers_cache_sig;
            }
            if (!m_cached_preview_layer_zs.empty() && m_cached_preview_layers_sorted &&
                !m_canvas.m_gcode_viewer.is_option_visible(libvgcode::EOptionType::Travels)) {
                const auto& layers_range = m_canvas.m_gcode_viewer.get_layers_z_range();
                const size_t max_idx = std::min<size_t>(std::max(layers_range[0], layers_range[1]), m_cached_preview_layer_zs.size() - 1);
                if (max_idx + 1 < m_cached_preview_layer_zs.size())
                    preview_z_max = float(0.5 * (m_cached_preview_layer_zs[max_idx] + m_cached_preview_layer_zs[max_idx + 1]));
            }
        }
    } else if (m_canvas.m_model != nullptr) {
        combine_geom(m_canvas.m_model->objects.size());
        for (const GLVolume* volume : m_canvas.m_volumes.volumes) {
            if (volume == nullptr)
                continue;
            combine_geom(volume->geometry_id.first);
            combine_geom(volume->geometry_id.second);
            combine_geom(volume->model.vertices_count());
            combine_geom(volume->model.indices_count());
            combine_geom(size_t(volume->is_active));
            combine_geom(size_t(volume->printable));
            combine_geom(size_t(volume->visible));
            combine_geom(size_t(volume->is_modifier));
            combine_geom(size_t(volume->extruder_id));
            combine_geom(size_t(volume->is_wipe_tower));
            if (volume->is_wipe_tower) {
                const auto* wt = dynamic_cast<const GLWipeTowerVolume*>(volume);
                if (wt != nullptr) {
                    combine_geom(wt->model_per_colors.size());
                    for (const auto& m : wt->model_per_colors) {
                        combine_geom(m.vertices_count());
                        combine_geom(m.indices_count());
                    }
                    for (const auto& c : wt->colors()) {
                        combine_geom(c.r());
                        combine_geom(c.g());
                        combine_geom(c.b());
                        combine_geom(c.a());
                    }
                }
                const BoundingBoxf3& bb = volume->bounding_box();
                combine_geom(bb.min.x());
                combine_geom(bb.min.y());
                combine_geom(bb.min.z());
                combine_geom(bb.max.x());
                combine_geom(bb.max.y());
                combine_geom(bb.max.z());
            }
            const int object_idx = volume->object_idx();
            const int volume_idx = volume->volume_idx();
            if (object_idx >= 0 && object_idx < int(m_canvas.m_model->objects.size()) && m_canvas.m_model->objects[object_idx] != nullptr &&
                volume_idx >= 0 && volume_idx < int(m_canvas.m_model->objects[object_idx]->volumes.size()) &&
                m_canvas.m_model->objects[object_idx]->volumes[volume_idx] != nullptr) {
                const ModelVolume* mv = m_canvas.m_model->objects[object_idx]->volumes[volume_idx];
                combine_geom(size_t(mv->extruder_id()));
                combine_geom(size_t(mv->mmu_segmentation_facets.timestamp()));
                // A replaced mesh can have the same counts.
                combine_geom(mv->get_mesh_shared_ptr().get());
            }
        }
    }
    if (geom_signature == 0)
        geom_signature = 1;
    if (preview_color_signature == 0)
        preview_color_signature = 1;

    combine_transform(geom_signature);
    if (m_canvas.m_model != nullptr && m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasView3D) {
        for (const GLVolume* volume : m_canvas.m_volumes.volumes) {
            if (volume == nullptr || !volume->is_active)
                continue;
            combine_matrix(transform_signature, volume->world_matrix());
            combine_transform(size_t(volume->partly_inside));
            combine_transform(size_t(volume->slice_error));
        }
    }
    if (transform_signature == 0)
        transform_signature = 1;

    if (m_bvh_future.valid()) {
        if (step_only)
            return false;
        if (m_bvh_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            SceneBuildResult result;
            try {
                result = m_bvh_future.get();
            } catch (const std::bad_alloc&) {
                // Taken for an empty scene, the rasterizer stands in until the geometry changes.
                // Uncaught, std::bad_alloc on the GUI thread ends the application.
                BOOST_LOG_TRIVIAL(error) << "Path tracer: out of memory building the scene";
                result.geom_signature = m_bvh_job_signature;
                if (result.geom_signature == geom_signature)
                    notify_pathtrace_fallback();
            }
            if (!result.new_cached_blas.empty()) {
                for (auto& [key, entry] : result.new_cached_blas) {
                    if (!entry || entry->mesh_guard.expired())
                        continue;
                    entry->lru_tick = ++m_part_blas_lru_counter;
                    auto [it, inserted] = m_part_blas_cache.emplace(key, entry);
                    if (inserted) {
                        m_part_blas_cache_bytes += entry->bytes;
                    } else if (it->second) {
                        m_part_blas_cache_bytes -= std::min(m_part_blas_cache_bytes, it->second->bytes);
                        it->second = entry;
                        m_part_blas_cache_bytes += entry->bytes;
                    }
                }
                prune_part_blas_cache();
            }
            if (result.geom_signature == geom_signature) {
                m_gpu_scene = std::move(result.gpu_scene);
                m_gpu_materials = std::move(result.gpu_materials);
                m_gpu_material_alphas = std::move(result.gpu_material_alphas);
                m_gpu_material_indices = std::move(result.gpu_material_indices);
                m_prepare_material_ext_id = std::move(result.prepare_material_ext_id);
                m_prepare_material_alpha = std::move(result.prepare_material_alpha);
                m_preview_palette_view_type = result.preview_palette_view_type;
                m_preview_palette_by_extruder = result.preview_palette_by_extruder;
                m_preview_palette_rep_vid = std::move(result.preview_palette_rep_vid);
                m_scene_has_translucent = result.has_translucent;
                m_volume_blas = std::move(result.volume_blas);
                m_gpu_tri_vertex_id = std::move(result.gpu_tri_vertex_id);
                m_geom_signature = geom_signature;
                m_preview_color_signature = result.color_signature;
                m_transform_signature = 0; // force instance rebuild
            }
            m_bvh_job_signature = 0;
        } else if (m_bvh_job_signature == geom_signature) {
            // Still building the BVH in background: fall back to rasterized view. Every poll redraws
            // that whole view, which a long build need not do at the full frame rate.
            m_canvas.schedule_extra_frame(50);
            return false;
        } else {
            // Scene changed while previous build was running: cancel it
            if (m_bvh_cancel_token)
                m_bvh_cancel_token->store(true);
            m_canvas.schedule_extra_frame(16);
            return false;
        }
    }

    if (geom_signature != m_geom_signature) {
        if (step_only)
            return false;
        if (m_bvh_future.valid()) {
            if (m_bvh_cancel_token)
                m_bvh_cancel_token->store(true);
            m_canvas.schedule_extra_frame(16);
            return false;
        }

        free_cpu_scene();

        BvhJob job;
        job.geom_signature = geom_signature;
        job.color_signature = preview_color_signature;
        job.is_preview = (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview);
        job.extruder_sss_families = sss_families;

        // Out of memory, the scene stays empty at its signature, as for a failed build below.
        try {
            if (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview) {
                extract_preview_toolpaths(job, extruder_colors, plate_visible, current_plate);
            } else if (m_canvas.m_model != nullptr) {
                extract_prepare_volumes(job, extruder_colors, plate_visible, plate_list);
            }
        } catch (const std::bad_alloc&) {
            // First give back what was extracted: the log and the notification need memory too.
            job = BvhJob();
            BOOST_LOG_TRIVIAL(error) << "Path tracer: out of memory extracting the scene";
            notify_pathtrace_fallback();
            m_geom_signature = geom_signature;
            return false;
        }

        auto cancel_token = std::make_shared<std::atomic<bool>>(false);
        m_bvh_cancel_token = cancel_token;
        m_bvh_job_signature = geom_signature;
        m_bvh_future = std::async(std::launch::async, [job = std::move(job), cancel_token]() mutable {
            return build_scene_async(std::move(job), cancel_token);
        });

        m_canvas.schedule_extra_frame(16);
        return false;
    }

    if (m_volume_blas.empty()) {
        if (step_only)
            return false;
        // Nothing to trace. The geometry signature stays, it stands for this empty scene.
        release_scene_gl_resources();
        return false;
    }

    if ((!m_gpu_tri_vertex_id.empty() || !m_prepare_material_ext_id.empty()) && m_preview_color_signature != preview_color_signature) {
        if (step_only)
            return false;
        update_scene_colors(extruder_colors, sss_families, preview_color_signature);
    }

    size_t signature = transform_signature;
    const auto combine = [&signature](const auto& value) { boost::hash_combine(signature, value); };
    combine(preview_color_signature);
    const QualitySettings quality = quality_settings();

    const bool glossy_toolpaths = wxGetApp().app_config == nullptr || wxGetApp().app_config->get_bool(SETTING_OPENGL_REALISTIC_GLOSS);
    const bool textured_bed = wxGetApp().app_config != nullptr && wxGetApp().app_config->get_bool(SETTING_OPENGL_REALISTIC_TEXTURED_BED);
    combine(size_t(quality.cfg_bounces));
    combine(size_t(quality.quality_preset));
    combine(quality.resolution_scale);
    combine(size_t(m_canvas._shadow_mode()));
    combine(size_t(glossy_toolpaths));
    combine(size_t(textured_bed));
    const std::string env_map_setting = (!m_canvas.m_studio_lighting && wxGetApp().app_config != nullptr)
        ? wxGetApp().app_config->get(SETTING_OPENGL_REALISTIC_ENV_MAP)
        : std::string(SETTING_OPENGL_REALISTIC_ENV_MAP_DISABLED);
    combine(env_map_setting);
    const auto colors_by_filament = [](libvgcode::EViewType type) {
        return type == libvgcode::EViewType::Summary || type == libvgcode::EViewType::ColorPrint || type == libvgcode::EViewType::Tool;
    };
    const bool filament_layers_wanted = m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview && wxGetApp().app_config != nullptr &&
                                        wxGetApp().app_config->get_bool(SETTING_OPENGL_PATHTRACE_FILAMENT_LAYERS) &&
                                        colors_by_filament(m_canvas.m_gcode_viewer.get_view_type());
    if (!filament_layers_wanted) {
        if (SharedImagePool* sp = find_shared_pool(m_shared_pool_key != nullptr ? m_shared_pool_key : static_cast<const void*>(m_canvas.m_context));
            sp != nullptr && sp->filament_layers_shader.program != nullptr && sp->filament_layers_shader.program->is_building())
            close_shader_notification(NotificationType::PathTraceFilamentLayersBuilding);
    }
    const bool filament_layers = filament_layers_wanted && filament_layers_shader() != nullptr;
    combine(size_t(filament_layers));
    combine(preview_z_max);
    combine(preview_move_min);
    combine(preview_move_max);
    const ClippingPlane clip_plane = m_canvas._get_volumes_clipping_plane();
    const bool clipping_active = clip_plane.is_active();
    combine(size_t(clipping_active));
    if (clipping_active) {
        for (double v : clip_plane.get_data())
            combine(v);
    }
    // The greying and dimming of the layers around the ones the sliders show, by the moves of the layers
    // as the rasterized preview does by their ids: the heights of the layers repeat in a print by object.
    libvgcode::LayerShading layer_shading;
    std::array<int, 4> lit_layer_moves{ 1, 0, 1, 0 }; // two empty ranges of moves
    int grey_below_move = 0;
    if (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview) {
        layer_shading = m_canvas.m_gcode_viewer.get_layer_shading();
        const libvgcode::Viewer& raw_viewer = m_canvas.m_gcode_viewer.get_viewer();
        const size_t layers_count = raw_viewer.get_layers_count();
        const auto moves_of = [&raw_viewer, layers_count](int layer) {
            if (layer < 0 || size_t(layer) >= layers_count)
                return std::array<int, 2>{ 1, 0 };
            const libvgcode::Interval r = raw_viewer.get_layer_vertex_range(size_t(layer));
            return std::array<int, 2>{ int(r[0]), int(r[1]) };
        };
        const std::array<int, 2> lit_0 = moves_of(layer_shading.lit_layers[0]);
        const std::array<int, 2> lit_1 = moves_of(layer_shading.lit_layers[1]);
        lit_layer_moves = { lit_0[0], lit_0[1], lit_1[0], lit_1[1] };
        grey_below_move = layer_shading.grey_below_layer > 0 ? std::max(moves_of(layer_shading.grey_below_layer)[0], 0) : 0;
    }
    for (int move : lit_layer_moves)
        combine(move);
    combine(grey_below_move);
    combine(layer_shading.dim_brightness);
    combine(layer_shading.kept_vertex);
    // The object views of Prepare, see slope_active in pathtrace.comp.
    const bool object_views = m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasView3D;
    const GLVolumeCollection::PrintVolume& print_volume = m_canvas.m_volumes.get_print_volume();
    const bool slope_active = object_views && m_canvas.m_volumes.is_slope_GlobalActive();
    const float slope_normal_z = slope_active ? m_canvas.m_volumes.get_selection_support_normal_z() : 0.0f;
    const Vec3f slope_up = build_plate_tilt_up_direction().cast<float>();
    std::array<float, 3> printable_heights{ 0.0f, 0.0f, 0.0f };
    if (object_views) {
        // As in GLVolumeCollection::render(): only with a printable height per extruder of two extruders.
        const auto* heights = wxGetApp().preset_bundle->printers.get_edited_preset().config.option<ConfigOptionFloatsNullable>("extruder_printable_height");
        if (heights != nullptr && heights->values.size() > 1)
            printable_heights = { 2.0f, float(heights->values[0]), float(heights->values[1]) };
    }
    combine(size_t(slope_active));
    combine(slope_normal_z);
    for (int i = 0; i < 3; ++i)
        combine(slope_up[i]);
    combine(object_views ? print_volume.type : -1);
    for (float v : print_volume.data)
        combine(v);
    for (float v : print_volume.zs)
        combine(v);
    for (float v : printable_heights)
        combine(v);
    // The camera passing below the bed hides it, which no history may carry over.
    combine(size_t(!source_camera.is_looking_downward()));
    // Everything but the camera: the interactive history stays valid while only the camera moves.
    const size_t history_signature = signature;
    combine_matrix(signature, source_camera.get_view_matrix());
    combine_matrix(signature, source_camera.get_projection_matrix());
    combine(size_t(canvas_size.get_width()));
    combine(size_t(canvas_size.get_height()));
    if (signature == 0)
        signature = 1;

    const auto now_tp = std::chrono::steady_clock::now();
    if (signature != m_requested_signature) {
        if (step_only)
            return false;
        if (m_requested_signature != 0)
            m_last_change_time = now_tp;
        m_requested_signature = signature;
        reset_accumulation();
        // A fixed scale applies at once. The automatic one keeps the last choice, as the next view
        // usually costs about the same, and is checked again on the first tiles.
        m_progressive_scale_chosen = quality.resolution_scale > 0.0f;
        if (m_progressive_scale_chosen)
            m_progressive_scale = quality.resolution_scale;
    }
    constexpr int64_t INTERACTIVE_HYSTERESIS_MS = 80;
    const int64_t since_change_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - m_last_change_time).count();
    const bool recent_change = since_change_ms < INTERACTIVE_HYSTERESIS_MS;
    const bool interactive = m_canvas.m_camera_movement || m_canvas.m_mouse.dragging || m_canvas.m_gizmos.is_dragging() || recent_change;
    if (step_only && (interactive || recent_change || m_gpu_samples == 0))
        return false;

    m_max_samples = quality.cfg_max_samples;
    m_is_interactive = interactive;

    // All baseline variants are built, see is_selected().
    const bool is_preview = (m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview);
    GLShaderProgram* denoise_shader = wxGetApp().get_shader("pathtrace_denoise");
    if (denoise_shader == nullptr)
        return false;

    if (m_shared_pool_key == nullptr && m_canvas.m_context != nullptr)
        m_shared_pool_key = m_canvas.m_context;
    SharedImagePool* pool = register_renderer_in_pool(m_shared_pool_key, this);

    if (step_only) {
        if (pool == nullptr || pool->owner != this ||
            m_gpu_scene_signature != m_geom_signature || m_transform_signature != transform_signature || m_gpu_instances.empty())
            return false;
    }

    if (m_gpu_scene_signature != m_geom_signature && !upload_scene(geom_signature))
        return false;

    if (m_gpu_instances.empty() || m_transform_signature != transform_signature) {
        update_instances_and_tlas(transform_signature);
    }

    if (m_gpu_instances.empty())
        return false;


    auto quantize_orbit_extent = [&](float raw_scale, uint32_t full_w, uint32_t full_h) {
        const float clamped = std::clamp(raw_scale, quality.min_orbit_scale, quality.max_orbit_scale);
        const float quantized = std::round(clamped * 20.0f) * 0.05f;
        return std::pair<uint32_t, uint32_t>{
            std::clamp(uint32_t(std::lround(float(full_w) * quantized)), 1u, full_w),
            std::clamp(uint32_t(std::lround(float(full_h) * quantized)), 1u, full_h)
        };
    };

    // Full render size, at most 1440 pixels on the long side, and the interactive size within it.
    const uint32_t canvas_width = uint32_t(std::max(1, canvas_size.get_width()));
    const uint32_t canvas_height = uint32_t(std::max(1, canvas_size.get_height()));
    const float full_scale = std::min(1.0f, 1440.0f / float(std::max(canvas_width, canvas_height)));
    const uint32_t full_width = std::max(1u, uint32_t(std::lround(float(canvas_width) * full_scale)));
    const uint32_t full_height = std::max(1u, uint32_t(std::lround(float(canvas_height) * full_scale)));
    auto [interactive_width, interactive_height] = quantize_orbit_extent(m_dynamic_orbit_scale, full_width, full_height);
    const auto [max_inter_w, max_inter_h] = quantize_orbit_extent(quality.max_orbit_scale, full_width, full_height);
    const uint32_t max_interactive_width = std::max(interactive_width, max_inter_w);
    const uint32_t max_interactive_height = std::max(interactive_height, max_inter_h);

    // Only the two resolved display images stay per canvas; switching between tabs keeps them ready
    // to composite while sharing the heavier working buffers.
    const uint32_t target_max_samples = interactive ? 1u : (quality.cfg_max_samples + 1u);
    if (step_only) {
        const bool has_display = m_gpu_display_size[0] > 0 || (pool->interactive_display_image != 0 && m_gpu_interactive_size[0] > 0);
        if (m_gpu_display_image == 0 || m_gpu_image_size[0] != full_width || m_gpu_image_size[1] != full_height ||
            !has_display || m_gpu_samples >= target_max_samples || ImGui::IsAnyItemActive())
            return false;
    }
    if ((m_gpu_display_image == 0 || m_gpu_image_size[0] != full_width || m_gpu_image_size[1] != full_height) &&
        !allocate_display_images(full_width, full_height, geom_signature))
        return false;
    if (pool == nullptr || pool->owner != this) {
        m_history.valid = false;
        m_gpu_interactive_size = {0, 0};
        m_layer_cache_filtered = false;
        if (m_gpu_display_size[0] == 0) {
            // The shared interactive image belongs to another tab now and this canvas has no
            // resolved display image yet, so force a fresh interactive pass even while interactive
            // (where target_max_samples == 1).
            m_gpu_samples = 0;
            m_tile_cursor = 0;
            m_last_resolved_samples = 0;
        } else if (m_gpu_samples < target_max_samples) {
            m_gpu_samples = 1u;
            m_tile_cursor = 0;
            m_last_resolved_samples = 0;
        }
    }

    const bool imgui_interacting =
        ImGui::GetCurrentContext() != nullptr && (ImGui::IsAnyItemHovered() || ImGui::IsAnyItemActive());
    const bool user_interacting = m_canvas.has_recent_user_input(250) || imgui_interacting;
    const float stationary_budget_ms = std::min(quality.tile_budget_ms * 1.25f, 10.0f);
    const float base_budget_ms = std::min(quality.tile_budget_ms, 9.0f);
    const float interacting_budget_ms = std::min(quality.tile_budget_ms, 5.0f);

    const bool defer_imgui_active = !interactive && m_gpu_samples >= 1 && ImGui::IsAnyItemActive();
    bool defer_dispatch = defer_imgui_active;

    // Sections of the frame profiler, so that the overlay splits the path tracing time.
    // Keep all four marks emitted on every full-present frame so the Performance Monitor row count
    // never flickers when compute work is deferred.
    if (!step_only)
        m_canvas.m_frame_profiler.mark("pt setup");
    const bool skip_resolved_step = !step_only && was_just_resolved && !interactive &&
                                    m_gpu_samples > 0 && m_gpu_display_image != 0 && m_gpu_display_size[0] > 0;
    bool resolve_interactive = false;
    bool resolve_full = false;
    bool filter_layer_cache = false;
    uint32_t filter_layer_w = 0;
    uint32_t filter_layer_h = 0;
    bool traced_step = false;
    bool interactive_history = false;
    int interactive_resolve_set = 0;
    bool close_interactive_timer = false;
    int interactive_timer_idx = 0;
    if (!defer_dispatch && !skip_resolved_step && m_gpu_samples < target_max_samples) do {
        if (!acquire_shared_images(full_width, full_height, max_interactive_width, max_interactive_height, geom_signature, filament_layers))
            return false;
        pool = find_shared_pool(m_shared_pool_key);
        if (pool == nullptr)
            return false;

        // Evaluate after pool ownership checks and acquire_shared_images() so resets to
        // m_gpu_samples are reflected in interactive_pass and shader specialization.
        // Nothing on screen yet after a reset: start with the cheap interactive pass, never with a
        // full resolution frame in a single dispatch.
        const bool interactive_pass = interactive || m_gpu_samples == 0;
        // In progressive FILAMENT_LAYERS passes past layer_cache_samples, switch to the lean cache-reader
        // shader (no Kubelka-Munk walk code in the kernel) once compiled, falling back to mode 2 in the
        // FILAMENT_LAYERS shader while compiling.
        const bool use_layer_cache_phase2 = filament_layers && !interactive_pass && quality.layer_cache_samples > 0 &&
                                            m_gpu_samples > uint32_t(quality.layer_cache_samples);
        if (filament_layers) {
            (void) layer_cache_read_shader(!m_scene_has_translucent);
            (void) layer_cache_filter_shader();
            (void) interactive_layer_walk_shader(!m_scene_has_translucent);
            (void) interactive_layer_read_shader(!m_scene_has_translucent);
        }
        GLShaderProgram* compute_shader = nullptr;
        bool using_lean_layer_cache_shader = false;
        if (use_layer_cache_phase2) {
            compute_shader = layer_cache_read_shader(!m_scene_has_translucent);
            if (compute_shader == nullptr && !m_scene_has_translucent)
                compute_shader = layer_cache_read_shader(false);
            using_lean_layer_cache_shader = (compute_shader != nullptr);
        }
        if (compute_shader == nullptr && !m_scene_has_translucent)
            compute_shader = opaque_shader(is_preview, filament_layers);
        if (compute_shader == nullptr)
            compute_shader = filament_layers ? filament_layers_shader() : wxGetApp().get_shader(is_preview ? "pathtrace_compute_preview" : "pathtrace_compute_prepare");
        if (compute_shader == nullptr)
            return false;

        if (m_gpu_timer_queries[0] == 0) {
            glsafe(::glGenQueries(GLsizei(m_gpu_timer_queries.size()), m_gpu_timer_queries.data()));
            m_gpu_timer_query_in_flight.fill(false);
            m_gpu_timer_query_idx = 0;
        }

        const int write_query_idx = m_gpu_timer_query_idx;
        const float readback_budget_ms = user_interacting
            ? interacting_budget_ms
            : (since_change_ms >= 300 ? stationary_budget_ms : base_budget_ms);
        read_back_gpu_times(write_query_idx, full_width, quality.min_orbit_scale, quality.max_orbit_scale, readback_budget_ms);

        // Input-aware and latency-bounded in-flight cap:
        // - During recent pointer/keyboard/UI interaction, keep at most 1 <=5 ms dispatch in flight.
        // - When stationary, bound queued compute (1 for >11.5 ms, 2 for <=11.5 ms, 3 for <6.5 ms;
        //   always < GPU_TIMER_SLOTS) so GPU stays fed across Windows' 15.6 ms tick without letting
        //   cold orbit-start or SwapBuffers() stall behind ~30 ms of queued compute.
        const float recent_ms = !m_gpu_dispatch_full_res_ms.empty() ? m_gpu_dispatch_full_res_ms.value() : m_gpu_dispatch_time_ms;
        int max_in_flight = 2;
        if (user_interacting || recent_ms > 11.5f)
            max_in_flight = 1;
        else if (recent_ms > 0.0f && recent_ms < 6.5f)
            max_in_flight = std::min(3, GPU_TIMER_SLOTS - 1);
        const bool gpu_queue_busy = count_in_flight_gpu_timers() >= max_in_flight || m_gpu_timer_query_in_flight[size_t(write_query_idx)];
        if (gpu_queue_busy) {
            if (step_only) {
                out_step = StepResult::DeferredGpuBusy;
                return true;
            }
            const bool has_presentable_display = m_gpu_display_size[0] > 0 ||
                (pool->interactive_display_image != 0 && m_gpu_interactive_size[0] > 0);
            if (!interactive_pass && has_presentable_display) {
                defer_dispatch = true;
                break;
            }
        }
        const bool record_timer = !m_gpu_timer_query_in_flight[size_t(write_query_idx)];

        const auto [updated_w, updated_h] = quantize_orbit_extent(m_dynamic_orbit_scale, full_width, full_height);
        interactive_width = updated_w;
        interactive_height = updated_h;
        // A new automatic scale starts the first sample again, before its tiles mix two sizes.
        if (!interactive_pass && choose_progressive_scale(full_width, full_height, quality.auto_sample_ms)) {
            m_gpu_samples = 1;
            m_tile_cursor = 0;
            m_last_resolved_samples = 0;
            m_layer_cache_filtered = false;
        }

        PathTraceCamera camera;
        camera.position = source_camera.get_position().cast<float>();
        camera.right = source_camera.get_dir_right().cast<float>();
        camera.up = source_camera.get_dir_up().cast<float>();
        camera.forward = source_camera.get_dir_forward().cast<float>();
        camera.orthographic = source_camera.get_type() == Camera::EType::Ortho;
        if (camera.orthographic)
            camera.orthographic_height = float(source_camera.get_near_height());
        else
            camera.vertical_fov_degrees = float(source_camera.get_fov());

        // Interactive frames ping-pong between Set 0 (primary images) and Set 1 (history_images) to
        // eliminate glCopyImageSubData. Progressive passes always write Set 0.
        const bool use_history = interactive_pass && m_history.valid && m_history.scene_signature == history_signature;
        GLShaderProgram* walk_shader = nullptr;
        if (filament_layers && use_history) {
            walk_shader = interactive_layer_walk_shader(!m_scene_has_translucent);
            if (walk_shader == nullptr && !m_scene_has_translucent)
                walk_shader = interactive_layer_walk_shader(false);
            if (walk_shader != nullptr) {
                GLShaderProgram* lean_shader = interactive_layer_read_shader(!m_scene_has_translucent);
                if (lean_shader == nullptr && !m_scene_has_translucent)
                    lean_shader = interactive_layer_read_shader(false);
                if (lean_shader != nullptr) {
                    compute_shader = lean_shader;
                    using_lean_layer_cache_shader = true;
                } else {
                    walk_shader = nullptr;
                }
            }
        }
        const bool interactive_fl_two_pass = (walk_shader != nullptr);

        const int history_read_set = m_history.valid ? m_history.read_set : 1;
        const int interactive_write_set = 1 - history_read_set;
        const int compute_write_set = interactive_pass ? interactive_write_set : 0;
        if (!interactive_pass && m_history.read_set == 0)
            m_history.valid = false;

        if (compute_write_set == 0) {
            glsafe(::glBindImageTexture(0, pool->accumulation_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
            glsafe(::glBindImageTexture(1, pool->aux_normal_depth_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F));
            glsafe(::glBindImageTexture(2, pool->trans_accumulation_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
            glsafe(::glBindImageTexture(3, pool->aux_albedo_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8));
            glsafe(::glBindImageTexture(4, pool->moment_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32F));
        } else {
            glsafe(::glBindImageTexture(0, pool->history_images[0], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
            glsafe(::glBindImageTexture(1, pool->history_images[2], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F));
            glsafe(::glBindImageTexture(2, pool->history_images[1], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
            glsafe(::glBindImageTexture(3, pool->history_images[3], 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8));
            glsafe(::glBindImageTexture(4, pool->history_moment_image, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32F));
        }
        if (filament_layers)
            glsafe(::glBindImageTexture(5, compute_write_set == 0 ? pool->layer_albedo_image : pool->history_layer_albedo_image,
                                        0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F));

        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_gpu_node_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_gpu_triangle_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, m_gpu_instance_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, m_gpu_shading_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, m_gpu_normal_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, m_gpu_tlas_buffer));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, m_gpu_material_buffer));
        if (filament_layers && (!using_lean_layer_cache_shader || interactive_fl_two_pass))
            glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_gpu_km_buffer));

        const uint32_t render_width = interactive_pass ? interactive_width : progressive_extent(full_width, m_progressive_scale);
        const uint32_t render_height = interactive_pass ? interactive_height : progressive_extent(full_height, m_progressive_scale);
        const Vec3f camera_right = camera.right.normalized();
        const Vec3f camera_up = camera.up.normalized();
        const Vec3f camera_forward = camera.forward.normalized();
        const std::array<float, 4> clip_uniform = clipping_active
            ? std::array<float, 4>{float(clip_plane.get_data()[0]), float(clip_plane.get_data()[1]),
                                   float(clip_plane.get_data()[2]), float(clip_plane.get_data()[3])}
            : std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f};
        const float camera_half_fov =
            camera.orthographic ? 0.0f : std::tan(camera.vertical_fov_degrees * 3.14159265358979323846f / 360.0f);
        const int interactive_frame_id = interactive_pass ? int(++m_history.frame & 0xFFFFu) : 0;

        if (interactive_fl_two_pass) {
            const PathTraceCamera& history_camera = m_history.camera;
            const float history_half_fov =
                history_camera.orthographic ? 0.0f : std::tan(history_camera.vertical_fov_degrees * 3.14159265358979323846f / 360.0f);
            glsafe(::glActiveTexture(GL_TEXTURE2));
            glsafe(::glBindTexture(GL_TEXTURE_2D, history_read_set == 0 ? pool->aux_normal_depth_image : pool->history_images[2]));
            glsafe(::glActiveTexture(GL_TEXTURE3));
            glsafe(::glBindTexture(GL_TEXTURE_2D, history_read_set == 0 ? pool->aux_albedo_image : pool->history_images[3]));
            glsafe(::glActiveTexture(GL_TEXTURE5));
            glsafe(::glBindTexture(GL_TEXTURE_2D, history_read_set == 0 ? pool->layer_albedo_image : pool->history_layer_albedo_image));
            glsafe(::glActiveTexture(GL_TEXTURE0));
            // Transient guide image (denoise_images[0] is free before resolve_image) for 2x2 sibling
            // disocclusion borrow in Pass B.
            glsafe(::glBindImageTexture(6, pool->denoise_images[0], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F));

            if (record_timer)
                glsafe(::glQueryCounter(m_gpu_timer_queries[2 * write_query_idx], GL_TIMESTAMP));

            walk_shader->start_using();
            walk_shader->set_uniform("image_size", std::array<int, 2>{int(render_width), int(render_height)});
            walk_shader->set_uniform("camera_position", camera.position);
            walk_shader->set_uniform("camera_right", camera_right);
            walk_shader->set_uniform("camera_up", camera_up);
            walk_shader->set_uniform("camera_forward", camera_forward);
            walk_shader->set_uniform("camera_half_fov", camera_half_fov);
            walk_shader->set_uniform("camera_orthographic_height", camera.orthographic_height);
            walk_shader->set_uniform("camera_orthographic", camera.orthographic);
            walk_shader->set_uniform("z_max", preview_z_max);
            walk_shader->set_uniform("move_min", preview_move_min);
            walk_shader->set_uniform("move_max", preview_move_max);
            walk_shader->set_uniform("clipping_plane", clip_uniform);
            walk_shader->set_uniform("bed_hidden", !source_camera.is_looking_downward());
            walk_shader->set_uniform("textured_bed", textured_bed);
            walk_shader->set_uniform("lit_layer_moves", lit_layer_moves);
            walk_shader->set_uniform("grey_below_move", grey_below_move);
            walk_shader->set_uniform("layer_dim", layer_shading.dim_brightness);
            walk_shader->set_uniform("kept_vertex", layer_shading.kept_vertex);
            walk_shader->set_uniform("instance_count", int(m_gpu_instances.size()));
            walk_shader->set_uniform("quality_preset", quality.quality_preset);
            walk_shader->set_uniform("is_interactive_pass", true);
            walk_shader->set_uniform("history_valid", true);
            walk_shader->set_uniform("interactive_frame", interactive_frame_id);
            walk_shader->set_uniform("history_size", std::array<int, 2>{int(m_history.size[0]), int(m_history.size[1])});
            walk_shader->set_uniform("history_camera_position", history_camera.position);
            walk_shader->set_uniform("history_camera_right", history_camera.right);
            walk_shader->set_uniform("history_camera_up", history_camera.up);
            walk_shader->set_uniform("history_camera_forward", history_camera.forward);
            walk_shader->set_uniform("history_camera_half_fov", history_half_fov);
            walk_shader->set_uniform("history_camera_orthographic_height", history_camera.orthographic_height);
            walk_shader->set_uniform("history_camera_orthographic", history_camera.orthographic);
            walk_shader->set_uniform("history_normal_depth_tex", 2);
            walk_shader->set_uniform("history_albedo_tex", 3);
            walk_shader->set_uniform("history_layer_albedo_tex", 5);

            const GLuint walk_w = (render_width + 1u) / 2u;
            const GLuint walk_h = (render_height + 1u) / 2u;
            glsafe(::glDispatchCompute((walk_w + 7u) / 8u, (walk_h + 3u) / 4u, 1));
            glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));
            walk_shader->stop_using();
            glsafe(::glBindImageTexture(6, pool->denoise_images[0], 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F));
        }

        const unsigned int env_map_id = (!m_canvas.m_studio_lighting && wxGetApp().plater() != nullptr)
            ? wxGetApp().plater()->get_realistic_env_map_id()
            : 0;
        const bool env_map_ready = (env_map_id != 0) && prepare_linear_env_map(*pool, env_map_id, env_map_setting);
        compute_shader->start_using();
        compute_shader->set_uniform("image_size", std::array<int, 2>{int(render_width), int(render_height)});
        compute_shader->set_uniform("camera_position", camera.position);
        compute_shader->set_uniform("camera_right", camera_right);
        compute_shader->set_uniform("camera_up", camera_up);
        compute_shader->set_uniform("camera_forward", camera_forward);
        compute_shader->set_uniform("camera_half_fov", camera_half_fov);
        compute_shader->set_uniform("camera_orthographic_height", camera.orthographic_height);
        compute_shader->set_uniform("camera_orthographic", camera.orthographic);
        // The interactive pass runs the same path tracer as the progressive one, so that the image
        // keeps its look while orbiting, with one indirect bounce.
        compute_shader->set_uniform("max_bounces", interactive_pass ? std::min(quality.cfg_bounces, 1) : quality.cfg_bounces);
        compute_shader->set_uniform("z_max", preview_z_max);
        compute_shader->set_uniform("move_min", preview_move_min);
        compute_shader->set_uniform("move_max", preview_move_max);
        compute_shader->set_uniform("clipping_plane", clip_uniform);
        const Vec3f light_dir = m_canvas._key_light_dir_world(source_camera.get_view_matrix().matrix().block<3, 3>(0, 0)).cast<float>();
        // The front light of the shaders, which turns with the camera.
        const Vec3f fill_dir = (0.6985074f * camera_right + 0.1397015f * camera_up - 0.6985074f * camera_forward).normalized();
        compute_shader->set_uniform("light_direction_uniform", light_dir);
        compute_shader->set_uniform("fill_direction_uniform", fill_dir);
        compute_shader->set_uniform("glossy_toolpaths", glossy_toolpaths);
        compute_shader->set_uniform("use_env_map", env_map_ready);
        compute_shader->set_uniform("env_map", 6);
        if (env_map_ready) {
            static_assert(sizeof(std::array<Vec3f, 9>) == 27u * sizeof(float));
            const int sh_loc = compute_shader->get_uniform_location("env_sh");
            if (sh_loc >= 0)
                glsafe(::glUniform3fv(sh_loc, 9, pool->env_sh[0].data()));
            glsafe(::glActiveTexture(GL_TEXTURE6));
            glsafe(::glBindTexture(GL_TEXTURE_2D, pool->linear_env_tex));
            glsafe(::glActiveTexture(GL_TEXTURE0));
        }
        compute_shader->set_uniform("shadows_enabled", m_canvas._shadow_mode() != GLCanvas3D::EShadowMode::Off);
        compute_shader->set_uniform("is_preview_canvas", m_canvas.m_canvas_type == GLCanvas3D::ECanvasType::CanvasPreview);
        compute_shader->set_uniform("bed_hidden", !source_camera.is_looking_downward());
        compute_shader->set_uniform("textured_bed", textured_bed);
        const Vec2d bed_origin = m_canvas.m_bed.build_volume().valid()
            ? m_canvas.m_bed.build_volume().bounding_volume2d().min
            : Vec2d::Zero();
        compute_shader->set_uniform("bed_surface_origin", std::array<float, 2>{ float(bed_origin.x()), float(bed_origin.y()) });
        compute_shader->set_uniform("lit_layer_moves", lit_layer_moves);
        compute_shader->set_uniform("grey_below_move", grey_below_move);
        compute_shader->set_uniform("layer_dim", layer_shading.dim_brightness);
        compute_shader->set_uniform("kept_vertex", layer_shading.kept_vertex);
        const bool any_object_tint = object_views &&
            (slope_active ||
             m_any_instance_slice_error ||
             (m_any_instance_partly_inside && print_volume.type >= 0) ||
             printable_heights[0] >= 1.0f);
        compute_shader->set_uniform("any_object_tint", any_object_tint);
        compute_shader->set_uniform("slope_active", slope_active);
        compute_shader->set_uniform("slope_normal_z", slope_normal_z);
        compute_shader->set_uniform("slope_up", slope_up);
        compute_shader->set_uniform("print_volume_type", object_views ? print_volume.type : -1);
        compute_shader->set_uniform("print_volume_xy", print_volume.data);
        compute_shader->set_uniform("print_volume_z", print_volume.zs);
        compute_shader->set_uniform("extruder_printable_heights", printable_heights);
        compute_shader->set_uniform("instance_count", int(m_gpu_instances.size()));
        compute_shader->set_uniform("has_vertex_normals", m_gpu_has_vertex_normals);
        compute_shader->set_uniform("max_trans_bounces", quality.max_trans_bounces);
        compute_shader->set_uniform("shadow_max_hits", quality.shadow_max_hits);
        compute_shader->set_uniform("quality_preset", quality.quality_preset);
        // A pixel's variance is too rough an estimate before an eighth of its samples.
        compute_shader->set_uniform("adaptive_error", quality.adaptive_error);
        compute_shader->set_uniform("adaptive_min_samples", int(quality.cfg_max_samples / 8u));
        if (filament_layers && !using_lean_layer_cache_shader) {
            const int layer_cache_mode = interactive_pass
                ? 1
                : (quality.layer_cache_samples <= 0 ? 0 : (use_layer_cache_phase2 ? 2 : 1));
            compute_shader->set_uniform("layer_cache_mode", layer_cache_mode);
        }

        if (record_timer) {
            m_gpu_timer_is_interactive[write_query_idx] = interactive_pass;
            m_gpu_timer_res[write_query_idx] = {render_width, render_height};
        }
        if (interactive_pass) {
            // Reproject the previous interactive frame, unless the scene changed since.
            interactive_history = use_history;
            const PathTraceCamera& history_camera = m_history.camera;
            // With a world-fixed key light (Static/Off shadows), diffuse lighting does not move
            // with the camera: allow a deeper temporal window during slow/steady motion and tighten
            // toward 6 during rapid spins or fast panning/zooming so specular and parallax stay crisp.
            float history_max_samples = 6.0f;
            if (m_canvas._shadow_mode() != GLCanvas3D::EShadowMode::Orbit) {
                float t_motion = 1.0f;
                if (use_history) {
                    const float cos_rot = std::clamp(camera_forward.dot(history_camera.forward), 0.0f, 1.0f);
                    const float t_rot = std::clamp((cos_rot - 0.9945f) / (0.99985f - 0.9945f), 0.0f, 1.0f);
                    const BoundingBoxf3& scene_box = source_camera.get_scene_box();
                    const float ref_dist = camera.orthographic
                        ? std::max(camera.orthographic_height, 10.0f)
                        : (scene_box.defined
                            ? std::max(10.0f, (camera.position - scene_box.center().cast<float>()).norm())
                            : std::max(10.0f, 0.5f * float(source_camera.get_near_z() + source_camera.get_far_z())));
                    const float parallax = (camera.position - history_camera.position).norm() / ref_dist;
                    const float t_trans = std::clamp((0.105f - parallax) / (0.105f - 0.017f), 0.0f, 1.0f);
                    t_motion = std::min(t_rot, t_trans);
                }
                history_max_samples = 6.0f + 6.0f * t_motion;
            }
            compute_shader->set_uniform("history_valid", use_history);
            compute_shader->set_uniform("interactive_frame", interactive_frame_id);
            compute_shader->set_uniform("history_max_samples", history_max_samples);
            compute_shader->set_uniform("history_size", std::array<int, 2>{int(m_history.size[0]), int(m_history.size[1])});
            compute_shader->set_uniform("history_camera_position", history_camera.position);
            compute_shader->set_uniform("history_camera_right", history_camera.right);
            compute_shader->set_uniform("history_camera_up", history_camera.up);
            compute_shader->set_uniform("history_camera_forward", history_camera.forward);
            compute_shader->set_uniform("history_camera_half_fov",
                history_camera.orthographic ? 0.0f : std::tan(history_camera.vertical_fov_degrees * 3.14159265358979323846f / 360.0f));
            compute_shader->set_uniform("history_camera_orthographic_height", history_camera.orthographic_height);
            compute_shader->set_uniform("history_camera_orthographic", history_camera.orthographic);
            compute_shader->set_uniform("history_accumulation_tex", 0);
            compute_shader->set_uniform("history_bed_tex", 1);
            compute_shader->set_uniform("history_normal_depth_tex", 2);
            compute_shader->set_uniform("history_albedo_tex", 3);
            compute_shader->set_uniform("history_moment_tex", 4);
            const std::array<unsigned int, 5> history_tex = (history_read_set == 0)
                ? std::array<unsigned int, 5>{ pool->accumulation_image, pool->trans_accumulation_image,
                                              pool->aux_normal_depth_image, pool->aux_albedo_image,
                                              pool->moment_image }
                : std::array<unsigned int, 5>{ pool->history_images[0], pool->history_images[1],
                                              pool->history_images[2], pool->history_images[3],
                                              pool->history_moment_image };
            for (size_t i = 0; i < history_tex.size(); ++i) {
                glsafe(::glActiveTexture(GL_TEXTURE0 + GLenum(i)));
                glsafe(::glBindTexture(GL_TEXTURE_2D, history_tex[i]));
            }
            if (interactive_fl_two_pass) {
                compute_shader->set_uniform("history_layer_albedo_tex", 5);
                glsafe(::glActiveTexture(GL_TEXTURE5));
                glsafe(::glBindTexture(GL_TEXTURE_2D, history_read_set == 0 ? pool->layer_albedo_image : pool->history_layer_albedo_image));
            }
            glsafe(::glActiveTexture(GL_TEXTURE0));

            compute_shader->set_uniform("is_interactive_pass", true);
            compute_shader->set_uniform("sample_start", 0);
            compute_shader->set_uniform("sample_count", 1);

            if (record_timer && !interactive_fl_two_pass)
                glsafe(::glQueryCounter(m_gpu_timer_queries[2 * write_query_idx], GL_TIMESTAMP));

            const GLuint groups_x = (render_width + 7u) / 8u;
            const GLuint groups_y = (render_height + 3u) / 4u;
            glsafe(::glDispatchCompute(groups_x, groups_y, 1));
            glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));


            m_gpu_samples = 1;
            m_tile_cursor = 0;
            m_last_resolved_samples = 0;
            const uint32_t full_tiles_x = (full_width + PT_TILE_SIZE - 1u) / PT_TILE_SIZE;
            const uint32_t full_tiles_y = (full_height + PT_TILE_SIZE - 1u) / PT_TILE_SIZE;
            const uint32_t full_total_tiles = std::max(1u, full_tiles_x * full_tiles_y);
            // Interactive FILAMENT_LAYERS Pass A walks 1/4 pixels x 12 layers while progressive Phase 1
            // walks 100% pixels x 32 layers (and m_prev_tiles_per_frame may reflect fast Phase 2).
            const float warm_scale = filament_layers ? 0.25f : 1.0f;
            uint32_t warm_tiles = m_prev_tiles_per_frame > 0u
                ? std::max(4u, uint32_t(std::floor(float(m_prev_tiles_per_frame) * 0.5f * warm_scale)))
                : 4u;
            if (!m_gpu_dispatch_interactive_ms.empty() && interactive_width > 0u && interactive_height > 0u) {
                const float est_full_ms = std::max(0.1f, m_gpu_dispatch_interactive_ms.value()) *
                    (float(full_width) * float(full_height) / (float(interactive_width) * float(interactive_height)));
                const uint32_t est_tiles = std::clamp(
                    uint32_t(std::floor(0.5f * warm_scale * float(full_total_tiles) * quality.tile_budget_ms / est_full_ms)),
                    4u, full_total_tiles);
                warm_tiles = m_prev_tiles_per_frame > 0u ? std::min(warm_tiles, est_tiles) : est_tiles;
            }
            m_tiles_per_frame = std::clamp(warm_tiles, 4u, full_total_tiles);
            m_gpu_dispatch_full_res_ms.clear();
            m_gpu_ms_per_tile = 0.0f;
            m_gpu_ms_per_tile_filter.clear();
            ++m_gpu_timer_epoch;
            if (record_timer) {
                m_gpu_timer_tiles[write_query_idx] = 0;
                m_gpu_timer_short_tail[write_query_idx] = false;
            }
            m_gpu_interactive_size = {render_width, render_height};
            resolve_interactive = true;
            interactive_resolve_set = interactive_write_set;

            for (int i = interactive_fl_two_pass ? 5 : 4; i >= 0; --i) {
                glsafe(::glActiveTexture(GL_TEXTURE0 + GLenum(i)));
                glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            }
            // The ping-pong destination just written becomes the history for the next interactive frame.
            m_history.valid = true;
            m_history.read_set = interactive_write_set;
            m_history.scene_signature = history_signature;
            m_history.size = {render_width, render_height};
            m_history.camera = camera;
            m_history.camera.right = camera_right;
            m_history.camera.up = camera_up;
            m_history.camera.forward = camera_forward;
        } else {
            const uint32_t tiles_x = (render_width + PT_TILE_SIZE - 1u) / PT_TILE_SIZE;
            const uint32_t tiles_y = (render_height + PT_TILE_SIZE - 1u) / PT_TILE_SIZE;
            const uint32_t total_tiles = tiles_x * tiles_y;

            uint32_t stride = std::max(1u, uint32_t(std::lround(float(total_tiles) * 0.6180339887f)));
            while (std::gcd(stride, total_tiles) != 1u) {
                ++stride;
            }

            // Fast GPUs finish a full sample well under the frame budget; pack multiple samples into
            // one dispatch so frame intervals do not cap convergence. Once steady, allow a slightly
            // deeper batch on non-resolving dispatches, while withholding the 1.25x boost on frames
            // that will also run filter_layer_cache or 3-pass resolve_image denoise.
            constexpr uint32_t MAX_SAMPLES_PER_FRAME = 16u;
            const uint32_t max_tile_samples = total_tiles * MAX_SAMPLES_PER_FRAME;
            const bool will_complete_sample = (m_tile_cursor + std::min(m_tiles_per_frame, total_tiles)) >= total_tiles;
            const uint32_t est_samples = (m_tile_cursor == 0u && m_gpu_samples > 1u && m_tiles_per_frame >= total_tiles)
                ? std::max(1u, std::min(m_tiles_per_frame / total_tiles, MAX_SAMPLES_PER_FRAME))
                : 1u;
            const uint32_t est_completed = (m_gpu_samples > 0u ? (m_gpu_samples - 1u) : 0u) + est_samples;
            const uint32_t est_resolve_interval = (est_completed <= 16u) ? 1u
                                                : (est_completed <= 64u) ? 2u : 4u;
            const bool will_resolve_or_filter = will_complete_sample && (
                (m_gpu_samples + est_samples) >= target_max_samples ||
                est_completed < m_last_resolved_samples ||
                (est_completed - m_last_resolved_samples) >= est_resolve_interval ||
                (filament_layers && !m_layer_cache_filtered && quality.layer_cache_samples > 0 &&
                 est_completed == uint32_t(quality.layer_cache_samples)));
            const float effective_budget_ms = user_interacting
                ? interacting_budget_ms
                : ((since_change_ms >= 300 && !will_resolve_or_filter) ? stationary_budget_ms : base_budget_ms);

            if (m_gpu_ms_per_tile > 0.0f) {
                // Grow briskly, rounding up so growth cannot stall at total_tiles - 1; cut back at once when over budget.
                const float ms_per_tile = std::max(0.001f, m_gpu_ms_per_tile);
                uint32_t ideal_tiles = std::clamp(uint32_t(std::floor(effective_budget_ms / ms_per_tile)), 1u, max_tile_samples);
                if (ideal_tiles > total_tiles) {
                    const float multi_budget_ms = std::max(effective_budget_ms - 1.0f, 0.85f * effective_budget_ms);
                    const uint32_t multi_ideal = uint32_t(std::floor(multi_budget_ms / ms_per_tile));
                    ideal_tiles = std::clamp(multi_ideal, total_tiles, max_tile_samples);
                }
                m_tiles_per_frame = ideal_tiles <= m_tiles_per_frame
                    ? ideal_tiles
                    : std::clamp(uint32_t(std::ceil(0.4f * float(m_tiles_per_frame) + 0.6f * float(ideal_tiles))), 1u, max_tile_samples);
                if (!user_interacting)
                    m_prev_tiles_per_frame = m_tiles_per_frame;
            }

            uint32_t sample_count = 1u;
            if (m_tile_cursor == 0u && m_gpu_ms_per_tile > 0.0f && m_gpu_samples > 1u && m_tiles_per_frame >= total_tiles) {
                const uint32_t remaining = target_max_samples - m_gpu_samples;
                sample_count = std::clamp(m_tiles_per_frame / total_tiles, 1u, std::min(remaining, MAX_SAMPLES_PER_FRAME));
                const uint32_t adaptive_start = quality.cfg_max_samples / 8u + 1u;
                if (quality.adaptive_error > 0.0f && m_gpu_samples < adaptive_start)
                    sample_count = std::min(sample_count, adaptive_start - m_gpu_samples);
                if (filament_layers && quality.layer_cache_samples > 0) {
                    const uint32_t layer_phase2_start = uint32_t(quality.layer_cache_samples) + 1u;
                    if (m_gpu_samples < layer_phase2_start)
                        sample_count = std::min(sample_count, layer_phase2_start - m_gpu_samples);
                }
            }

            compute_shader->set_uniform("is_interactive_pass", false);
            compute_shader->set_uniform("sample_start", int(m_gpu_samples));
            compute_shader->set_uniform("sample_count", int(sample_count));

            if (record_timer)
                glsafe(::glQueryCounter(m_gpu_timer_queries[2 * write_query_idx], GL_TIMESTAMP));

            const uint32_t target_tiles = std::min(m_tiles_per_frame, total_tiles);
            const uint32_t count = m_tile_cursor < total_tiles
                ? std::min(target_tiles, total_tiles - m_tile_cursor)
                : 0u;
            if (record_timer)
                m_gpu_timer_short_tail[write_query_idx] = (sample_count == 1u && count > 0u && count < target_tiles && (m_tile_cursor + count >= total_tiles));
            if (count > 0u) {
                // All tiles of the frame go in one dispatch; work group z computes its tile from the schedule.
                compute_shader->set_uniform("tile_schedule",
                    std::array<int, 4>{int(m_tile_cursor), int(stride), int(total_tiles), int(tiles_x)});
                glsafe(::glDispatchCompute(PT_TILE_SIZE / 8u, PT_TILE_SIZE / 4u, count));
                m_tile_cursor += count;
                traced_step = true;
            }

            if (record_timer) {
                m_gpu_timer_tiles[write_query_idx] = count * sample_count;
                m_gpu_timer_slot_epoch[write_query_idx] = m_gpu_timer_epoch;
            }

            glsafe(::glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT));

            if (m_tile_cursor >= total_tiles) {
                m_tile_cursor = 0;
                m_gpu_samples += sample_count;
                const uint32_t completed_samples = m_gpu_samples - 1u;
                if (filament_layers && !m_layer_cache_filtered && quality.layer_cache_samples > 0 &&
                    completed_samples == uint32_t(quality.layer_cache_samples)) {
                    filter_layer_cache = true;
                    filter_layer_w = render_width;
                    filter_layer_h = render_height;
                    // Phase 2 (PT_LAYER_CACHE_READ) is much faster than Phase 1: reset tile timing
                    // and bump epoch so stale Phase-1 queries do not slow Phase-2 ramp-up.
                    m_gpu_ms_per_tile_filter.clear();
                    ++m_gpu_timer_epoch;
                }
                // Denoise every sample early for responsiveness, then throttle as variance stabilizes
                // so later samples refresh every 2 or 4 spp while always resolving the final sample.
                const uint32_t resolve_interval = (completed_samples <= 16u) ? 1u
                                                : (completed_samples <= 64u) ? 2u : 4u;
                if (m_gpu_samples >= target_max_samples ||
                    completed_samples < m_last_resolved_samples ||
                    (completed_samples - m_last_resolved_samples) >= resolve_interval) {
                    // The display only takes whole samples, so it never shows tiles at different sample counts.
                    resolve_full = true;
                    m_last_resolved_samples = completed_samples;
                }
            }
        }

        if (env_map_ready) {
            glsafe(::glActiveTexture(GL_TEXTURE6));
            glsafe(::glBindTexture(GL_TEXTURE_2D, 0));
            glsafe(::glActiveTexture(GL_TEXTURE0));
        }
        compute_shader->stop_using();

        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, 0));
        glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, 0));
        if (filament_layers) {
            if (!using_lean_layer_cache_shader || interactive_fl_two_pass)
                glsafe(::glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, 0));
            glsafe(::glBindImageTexture(5, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F));
        }
        if (interactive_fl_two_pass)
            glsafe(::glBindImageTexture(6, 0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA16F));
        glsafe(::glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
        glsafe(::glBindImageTexture(1, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA16F));
        glsafe(::glBindImageTexture(2, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F));
        glsafe(::glBindImageTexture(3, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA8));
        glsafe(::glBindImageTexture(4, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RG32F));
        // The end timestamp goes after the images are unbound: right after the dispatches the
        // driver may write it before they have run, which made a 100 ms frame read as 6 ms.
        // Interactive frames close the timer after resolve_image so m_dynamic_orbit_scale budgets total GPU time.
        if (record_timer) {
            if (interactive_pass) {
                close_interactive_timer = true;
                interactive_timer_idx = write_query_idx;
            } else {
                glsafe(::glQueryCounter(m_gpu_timer_queries[2 * write_query_idx + 1], GL_TIMESTAMP));
                m_gpu_timer_query_in_flight[write_query_idx] = true;
                m_gpu_timer_query_idx = (write_query_idx + 1) % GPU_TIMER_SLOTS;
            }
        }
    } while (false);

    if (!step_only)
        m_canvas.m_frame_profiler.mark("pt trace");
    if (filter_layer_cache)
        filter_layer_albedo_cache(filter_layer_w, filter_layer_h);
    if (!defer_dispatch && !skip_resolved_step) {
        if (resolve_interactive) {
            // Blended with its history, an interactive frame holds a few samples per pixel.
            resolve_image(*denoise_shader, source_camera, true, interactive_width, interactive_height, interactive_history ? 4u : 1u, interactive_resolve_set);
            if (close_interactive_timer) {
                glsafe(::glQueryCounter(m_gpu_timer_queries[2 * interactive_timer_idx + 1], GL_TIMESTAMP));
                m_gpu_timer_query_in_flight[interactive_timer_idx] = true;
                m_gpu_timer_query_idx = (interactive_timer_idx + 1) % GPU_TIMER_SLOTS;
            }
        } else if (resolve_full) {
            m_gpu_display_size = {progressive_extent(full_width, m_progressive_scale), progressive_extent(full_height, m_progressive_scale)};
            resolve_image(*denoise_shader, source_camera, false, m_gpu_display_size[0], m_gpu_display_size[1], m_gpu_samples - 1u, 0);
        }
    }
    if (!step_only)
        m_canvas.m_frame_profiler.mark("pt denoise");

    if (step_only) {
        if (resolve_full) {
            glsafe(::glFlush());
            m_just_resolved_in_step = true;
            out_step = StepResult::ResolvedNeedPresent;
            return true;
        }
        if (traced_step)
            glsafe(::glFlush());
        if (m_gpu_samples < target_max_samples)
            m_canvas.request_pathtrace_frame();
        out_step = StepResult::AccumulatedNoResolve;
        return true;
    }

    if (defer_imgui_active) {
        m_canvas.schedule_extra_frame(16);
    } else if (defer_dispatch) {
        m_canvas.schedule_pathtrace_step_deferred();
    } else if (m_gpu_samples < target_max_samples) {
        m_canvas.request_pathtrace_frame();
    } else if (recent_change) {
        m_canvas.schedule_extra_frame(int(std::clamp<int64_t>(INTERACTIVE_HYSTERESIS_MS - since_change_ms + 2, 10, 40)));
    }

    render_composite(canvas_size, draw_under);
    m_canvas.m_frame_profiler.mark("pt composite");
    return true;
}

} // namespace GUI
} // namespace Slic3r

