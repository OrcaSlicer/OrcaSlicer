///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#ifndef VGCODE_SEGMENTCULLING_HPP
#define VGCODE_SEGMENTCULLING_HPP

#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace libvgcode {

//
// ORCA: a run of the enabled segments, drawn or left out as a whole, and the box around what is drawn of it.
//
struct SegmentChunk
{
    size_t first{ 0 };
    size_t count{ 0 };
    AABox box{ Vec3{ 0.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 0.0f } };
};

//
// Splits the enabled segments, vertex indices in ascending order, into chunks. No chunk crosses the segment at
// split_at. Chunks end where the layer or the role changes, so that a long infill is not in one box with the walls
// around it, except for runs too short to be worth a chunk of their own. The layers are stacked along layer_up.
//
std::vector<SegmentChunk> make_segment_chunks(const std::vector<uint32_t>& segments, size_t split_at,
    const std::vector<PathVertex>& vertices, float travels_radius, float wipes_radius, const Vec3& layer_up);

//
// Whether a box is outside of the view or on the side cut away by the clipping plane, and whether it reaches the near
// plane, where its faces are cut open.
//
enum class EBoxPlace : uint8_t { Outside, Inside, AtNearPlane };
EBoxPlace place_box(const AABox& box, const Mat4x4& view_projection, const std::array<float, 4>& clipping_plane);

#ifndef ENABLE_OPENGL_ES
//
// ORCA: draws the chunks of the enabled segments that are not hidden behind others. The GPU decides, within the frame:
// the boxes of the chunks are tested against the depth of what is drawn already, and a chunk is drawn if any of its box
// shows. The picture is that of drawing all of them. See docs/HLSD/gcode-preview-culling.md.
//
class SegmentCulling
{
public:
    // What was seen last time tells what to draw first, so each draw of a frame keeps its own.
    enum class EView : uint8_t { Camera, Light, LightTranslucent, COUNT };

    struct DrawParams
    {
        EView view{ EView::Camera };
        const Mat4x4& view_matrix;
        const Mat4x4& projection_matrix;
        const std::array<float, 4>& clipping_plane;
        // the enabled segments to draw, first and count
        std::array<size_t, 2> range{ 0, 0 };
        // the last ones first
        bool reverse_order{ false };
        // the program and the vertex array draw needs
        unsigned int shader_id{ 0 };
        unsigned int vao_id{ 0 };
        // draws the enabled segments from first on
        std::function<void(size_t first, size_t count)> draw;
    };

    // shader_id: a program built from Segments_Box_Vertex_Shader
    void init(unsigned int shader_id);
    void shutdown();
    void reset();
    void set_chunks(std::vector<SegmentChunk>&& chunks);
    bool has_chunks() const { return !m_chunks.empty(); }

    // Whether to test that many segments: with fewer, it may cost more than it saves.
    static bool is_worth_it(size_t segments_count);
    // Needs the chunks.
    void render(const DrawParams& params);

    size_t size_in_bytes_cpu() const;
    size_t size_in_bytes_gpu() const;

private:
    // The tests of one frame, read back in a later one. A test covers a group of chunks, which ends before
    // its entry in group_ends.
    struct Queries
    {
        std::vector<unsigned int> ids;
        std::vector<uint32_t> chunks;
        std::vector<uint32_t> group_ends;
        bool pending{ false };
    };
    static constexpr size_t FRAMES_IN_FLIGHT = 3;
    struct View
    {
        std::array<Queries, FRAMES_IN_FLIGHT> queries;
        size_t next{ 0 };
        size_t frame{ 0 };
        std::vector<uint8_t> visible;
    };

    void read_back(View& view);

    std::array<View, static_cast<size_t>(EView::COUNT)> m_views;
    std::vector<SegmentChunk> m_chunks;
    unsigned int m_shader_id{ 0 };
    int m_uni_view_matrix{ -1 };
    int m_uni_projection_matrix{ -1 };
    unsigned int m_query_target{ 0 };
    unsigned int m_vao_id{ 0 };
    unsigned int m_vbo_id{ 0 };
    unsigned int m_ibo_id{ 0 };
};
#endif // ENABLE_OPENGL_ES

} // namespace libvgcode

#endif // VGCODE_SEGMENTCULLING_HPP
