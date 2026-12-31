///|/ libvgcode is released under the terms of the AGPLv3 or higher
///|/
#include "SegmentCulling.hpp"
#include "../include/ParallelBlocks.hpp"
#include "../include/PathVertex.hpp"
#include "../include/Types.hpp"
#include "OpenGLUtils.hpp"
#include "Utils.hpp"

#include <tbb/parallel_for.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace libvgcode {

// The box around everything the shaders draw for the segment from vertex id on: the extrusion, its caps and the ribbon
// it casts its shadow with.
static AABox segment_box(const std::vector<PathVertex>& vertices, size_t id, float travels_radius, float wipes_radius, const Vec3& layer_up)
{
    const PathVertex& a = vertices[id];
    const PathVertex& b = vertices[std::min(id + 1, vertices.size() - 1)];
    float width = std::max(a.width, b.width);
    float height = std::max(a.height, b.height);
    float bias = 0.0f;
    if (a.is_travel())
        width = height = travels_radius;
    else if (a.is_wipe()) {
        width = height = wipes_radius;
        bias = WIPES_BIAS;
    }

    const Vec3 pos_a = drawn_position(a, layer_up);
    const Vec3 pos_b = drawn_position(b, layer_up);
    AABox box;
    const float across = width + 0.5f * height + bias;
    // the caps and the turned sides of a sloped segment, or of any in a tilted layer, reach further up
    const bool level = pos_b[2] == pos_a[2] && layer_up == Vec3{ 0.0f, 0.0f, 1.0f };
    const float upwards = (level ? 0.25f * width + 0.5f * height : width + height) + bias;
    const Vec3 margin = { across, across, upwards };
    for (size_t i = 0; i < 3; ++i) {
        box[0][i] = std::min(pos_a[i], pos_b[i]) - margin[i];
        box[1][i] = std::max(pos_a[i], pos_b[i]) + margin[i];
    }
    return box;
}

std::vector<SegmentChunk> make_segment_chunks(const std::vector<uint32_t>& segments, size_t split_at,
    const std::vector<PathVertex>& vertices, float travels_radius, float wipes_radius, const Vec3& layer_up)
{
    // a test costs about as much as drawing a few thousand segments, so smaller chunks cost more than they save
    const size_t min_count = std::max<size_t>(2048, segments.size() / 2048);
    const size_t max_count = 2 * min_count;

    std::vector<SegmentChunk> chunks;
    auto add = [&](size_t first, size_t last) {
        SegmentChunk chunk;
        chunk.first = first;
        chunk.count = last - first;
        chunks.push_back(chunk);
    };

    // The runs of one layer, type and role end where the next one differs, and at split_at.
    std::vector<std::vector<size_t>> run_ends(parallel_blocks_count(segments.size()));
    for_each_block(segments.size(), [&](size_t block, size_t block_first, size_t block_last) {
        for (size_t i = std::max<size_t>(block_first, 1); i < block_last; ++i) {
            const PathVertex& v = vertices[segments[i - 1]];
            const PathVertex& other = vertices[segments[i]];
            if (i == split_at || other.layer_id != v.layer_id || other.type != v.type || other.role != v.role)
                run_ends[block].push_back(i);
        }
    });
    if (!run_ends.empty())
        run_ends.back().push_back(segments.size());

    // of the current chunk
    size_t first = 0;
    size_t run_first = 0;
    auto add_run = [&](size_t run_last) {
        const bool is_long = run_last - run_first >= min_count;
        if (first < run_first && (is_long || run_first == split_at || run_first - first >= min_count)) {
            add(first, run_first);
            first = run_first;
        }
        if (is_long) {
            const size_t count = run_last - run_first;
            const size_t pieces = (count + max_count - 1) / max_count;
            for (size_t i = 0; i < pieces; ++i)
                add(run_first + count * i / pieces, run_first + count * (i + 1) / pieces);
            first = run_last;
        }
        run_first = run_last;
    };
    for (const std::vector<size_t>& ends : run_ends) {
        for (const size_t run_last : ends)
            add_run(run_last);
    }
    if (first < segments.size())
        add(first, segments.size());

    tbb::parallel_for(size_t(0), chunks.size(), [&](size_t id) {
        SegmentChunk& chunk = chunks[id];
        chunk.box = segment_box(vertices, segments[chunk.first], travels_radius, wipes_radius, layer_up);
        for (size_t i = chunk.first + 1; i < chunk.first + chunk.count; ++i) {
            const AABox box = segment_box(vertices, segments[i], travels_radius, wipes_radius, layer_up);
            for (size_t j = 0; j < 3; ++j) {
                chunk.box[0][j] = std::min(chunk.box[0][j], box[0][j]);
                chunk.box[1][j] = std::max(chunk.box[1][j], box[1][j]);
            }
        }
    });
    return chunks;
}

EBoxPlace place_box(const AABox& box, const Mat4x4& view_projection, const std::array<float, 4>& clipping_plane)
{
    // the least and the most a linear function takes over the box
    auto bounds = [&box](float x, float y, float z, float w) {
        const std::array<float, 3> n = { x, y, z };
        std::array<float, 2> ret = { w, w };
        for (size_t i = 0; i < 3; ++i) {
            const float a = n[i] * box[0][i];
            const float b = n[i] * box[1][i];
            ret[0] += std::min(a, b);
            ret[1] += std::max(a, b);
        }
        return ret;
    };

    if (bounds(clipping_plane[0], clipping_plane[1], clipping_plane[2], clipping_plane[3])[1] < 0.0f)
        return EBoxPlace::Outside;

    const Mat4x4& m = view_projection;
    // -w <= x, y, z <= w in clip space; the near plane last
    for (size_t axis = 0; axis < 3; ++axis) {
        if (bounds(m[3] - m[axis], m[7] - m[4 + axis], m[11] - m[8 + axis], m[15] - m[12 + axis])[1] < 0.0f)
            return EBoxPlace::Outside;
        const std::array<float, 2> low = bounds(m[3] + m[axis], m[7] + m[4 + axis], m[11] + m[8 + axis], m[15] + m[12 + axis]);
        if (low[1] < 0.0f)
            return EBoxPlace::Outside;
        if (axis == 2 && low[0] <= 0.0f)
            return EBoxPlace::AtNearPlane;
    }
    return EBoxPlace::Inside;
}

#ifndef ENABLE_OPENGL_ES

static Mat4x4 multiply(const Mat4x4& a, const Mat4x4& b)
{
    Mat4x4 ret{};
    for (size_t col = 0; col < 4; ++col) {
        for (size_t row = 0; row < 4; ++row) {
            for (size_t i = 0; i < 4; ++i)
                ret[4 * col + row] += a[4 * i + row] * b[4 * col + i];
        }
    }
    return ret;
}

void SegmentCulling::init(unsigned int shader_id)
{
    m_shader_id = shader_id;
    m_uni_view_matrix = glGetUniformLocation(shader_id, "view_matrix");
    m_uni_projection_matrix = glGetUniformLocation(shader_id, "projection_matrix");
    glcheck();
    assert(m_uni_view_matrix != -1 && m_uni_projection_matrix != -1);
    m_query_target = GLAD_GL_VERSION_3_3 ? GL_ANY_SAMPLES_PASSED : GL_SAMPLES_PASSED;
}

void SegmentCulling::shutdown()
{
    reset();
    if (m_shader_id != 0) {
        glsafe(glDeleteProgram(m_shader_id));
        m_shader_id = 0;
    }
}

void SegmentCulling::reset()
{
    for (View& view : m_views) {
        for (Queries& queries : view.queries) {
            if (!queries.ids.empty())
                glsafe(glDeleteQueries(static_cast<GLsizei>(queries.ids.size()), queries.ids.data()));
        }
        view = View();
    }
    std::vector<SegmentChunk>().swap(m_chunks);
    if (m_vao_id != 0) {
        glsafe(glDeleteVertexArrays(1, &m_vao_id));
        m_vao_id = 0;
    }
    for (unsigned int* id : { &m_vbo_id, &m_ibo_id }) {
        if (*id != 0) {
            glsafe(glDeleteBuffers(1, id));
            *id = 0;
        }
    }
}

void SegmentCulling::set_chunks(std::vector<SegmentChunk>&& chunks)
{
    reset();
    m_chunks = std::move(chunks);
    if (m_chunks.empty())
        return;
    for (View& view : m_views)
        view.visible.assign(m_chunks.size(), 0);

    std::vector<Vec3> corners;
    corners.reserve(8 * m_chunks.size());
    for (const SegmentChunk& chunk : m_chunks) {
        for (size_t i = 0; i < 8; ++i)
            corners.push_back({ chunk.box[i & 1][0], chunk.box[(i >> 1) & 1][1], chunk.box[(i >> 2) & 1][2] });
    }
    // drawn with face culling off, so the winding does not matter
    static constexpr const std::array<uint16_t, 36> INDICES = {
        0, 1, 3, 0, 3, 2, 4, 5, 7, 4, 7, 6, // bottom, top
        0, 1, 5, 0, 5, 4, 2, 3, 7, 2, 7, 6, // front, back
        0, 2, 6, 0, 6, 4, 1, 3, 7, 1, 7, 5  // left, right
    };

    int curr_vertex_array = 0;
    int curr_array_buffer = 0;
    glsafe(glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &curr_vertex_array));
    glsafe(glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &curr_array_buffer));
    glsafe(glGenVertexArrays(1, &m_vao_id));
    glsafe(glBindVertexArray(m_vao_id));
    glsafe(glGenBuffers(1, &m_vbo_id));
    glsafe(glBindBuffer(GL_ARRAY_BUFFER, m_vbo_id));
    glsafe(glBufferData(GL_ARRAY_BUFFER, corners.size() * sizeof(Vec3), corners.data(), GL_STATIC_DRAW));
    glsafe(glEnableVertexAttribArray(0));
    glsafe(glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, nullptr));
    glsafe(glGenBuffers(1, &m_ibo_id));
    glsafe(glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ibo_id));
    glsafe(glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(INDICES), INDICES.data(), GL_STATIC_DRAW));
    glsafe(glBindVertexArray(curr_vertex_array));
    glsafe(glBindBuffer(GL_ARRAY_BUFFER, curr_array_buffer));
}

bool SegmentCulling::is_worth_it(size_t segments_count)
{
#ifdef __APPLE__
    // its OpenGL, on top of Metal, reads the tests back on the CPU before drawing what depends on them
    return false;
#else
    return segments_count >= 1000000;
#endif // __APPLE__
}

void SegmentCulling::read_back(View& view)
{
    // from the oldest frame to the latest one the GPU is done with. Only the oldest is waited for, as its queries are
    // needed again.
    for (size_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        Queries& queries = view.queries[(view.next + i) % FRAMES_IN_FLIGHT];
        if (!queries.pending)
            continue;
        const size_t count = queries.group_ends.size();
        unsigned int available = GL_TRUE;
        if (i > 0)
            glsafe(glGetQueryObjectuiv(queries.ids[count - 1], GL_QUERY_RESULT_AVAILABLE, &available));
        if (available == GL_FALSE)
            break;
        size_t first = 0;
        for (size_t j = 0; j < count; ++j) {
            unsigned int passed = 0;
            glsafe(glGetQueryObjectuiv(queries.ids[j], GL_QUERY_RESULT, &passed));
            for (; first < queries.group_ends[j]; ++first)
                view.visible[queries.chunks[first]] = passed != 0;
        }
        queries.pending = false;
    }
}

void SegmentCulling::render(const DrawParams& params)
{
    const size_t range_first = params.range[0];
    const size_t range_last = params.range[0] + params.range[1];
    if (range_first == range_last)
        return;
    assert(!m_chunks.empty());

    View& view = m_views[static_cast<size_t>(params.view)];
    read_back(view);

    // the part of a chunk in the range
    auto part = [&](const SegmentChunk& chunk) -> std::array<size_t, 2> {
        return { std::max(chunk.first, range_first), std::min(chunk.first + chunk.count, range_last) };
    };

    // The chunks seen last time are drawn right away, as they hide most of the others, and so are the ones whose box
    // cannot be tested. The others are tested first. The ones drawn are tested too, one frame in RETEST_FRAMES, to find
    // out when they get hidden.
    static constexpr size_t RETEST_FRAMES = 4;
    std::vector<uint32_t> hidden;
    std::vector<uint32_t> retested;
    std::vector<std::array<size_t, 2>> draws;
    const Mat4x4 view_projection = multiply(params.projection_matrix, params.view_matrix);
    const size_t frame = view.frame++;
    auto consider = [&](size_t i) {
        const EBoxPlace place = place_box(m_chunks[i].box, view_projection, params.clipping_plane);
        if (place == EBoxPlace::Outside) {
            view.visible[i] = 0;
            return;
        }
        if (place == EBoxPlace::Inside) {
            if (view.visible[i] == 0) {
                hidden.push_back(static_cast<uint32_t>(i));
                return;
            }
            if ((frame + i) % RETEST_FRAMES == 0)
                retested.push_back(static_cast<uint32_t>(i));
        }
        const std::array<size_t, 2> p = part(m_chunks[i]);
        if (!draws.empty() && draws.back()[1] == p[0])
            draws.back()[1] = p[1];
        else if (!draws.empty() && draws.back()[0] == p[1])
            draws.back()[0] = p[0];
        else
            draws.push_back(p);
    };
    const size_t begin = std::partition_point(m_chunks.begin(), m_chunks.end(),
        [&](const SegmentChunk& c) { return c.first + c.count <= range_first; }) - m_chunks.begin();
    const size_t end = std::partition_point(m_chunks.begin() + begin, m_chunks.end(),
        [&](const SegmentChunk& c) { return c.first < range_last; }) - m_chunks.begin();
    // the ones out of the range may be hidden when they come back
    std::fill(view.visible.begin(), view.visible.begin() + begin, uint8_t(0));
    std::fill(view.visible.begin() + end, view.visible.end(), uint8_t(0));
    if (params.reverse_order) {
        for (size_t i = end; i > begin; --i)
            consider(i - 1);
    }
    else {
        for (size_t i = begin; i < end; ++i)
            consider(i);
    }
    for (const std::array<size_t, 2>& d : draws)
        params.draw(d[0], d[1] - d[0]);

    if (hidden.empty() && retested.empty())
        return;

    // A test costs the GPU as much as drawing a few thousand segments, so the hidden chunks are tested in groups, and
    // drawn as such where one of them shows. Farther groups are tested after the nearer ones are drawn, in steps of
    // twice the size: when the layer slider jumps, the first few layers it uncovers hide all of those below.
    Queries& queries = view.queries[view.next];
    view.next = (view.next + 1) % FRAMES_IN_FLIGHT;
    queries.chunks = hidden;
    queries.group_ends.clear();
    // the first group of each step
    std::vector<size_t> steps;
    for (size_t first = 0, size = 16; first < hidden.size(); first += size, size *= 2) {
        steps.push_back(queries.group_ends.size());
        const size_t last = std::min(first + size, hidden.size());
        const size_t group_size = std::min<size_t>(size / 4, 32);
        for (size_t group_end = first; group_end < last;) {
            group_end = std::min(group_end + group_size, last);
            queries.group_ends.push_back(static_cast<uint32_t>(group_end));
        }
    }
    const size_t hidden_groups = queries.group_ends.size();
    steps.push_back(hidden_groups);
    // the ones drawn already, after all the others
    for (uint32_t chunk : retested) {
        queries.chunks.push_back(chunk);
        queries.group_ends.push_back(static_cast<uint32_t>(queries.chunks.size()));
    }
    const size_t groups = queries.group_ends.size();
    steps.push_back(groups);
    if (queries.ids.size() < groups) {
        const size_t count = queries.ids.size();
        queries.ids.resize(groups);
        glsafe(glGenQueries(static_cast<GLsizei>(groups - count), &queries.ids[count]));
    }
    queries.pending = true;

    glsafe(glUseProgram(m_shader_id));
    glsafe(glUniformMatrix4fv(m_uni_view_matrix, 1, GL_FALSE, params.view_matrix.data()));
    glsafe(glUniformMatrix4fv(m_uni_projection_matrix, 1, GL_FALSE, params.projection_matrix.data()));

    std::array<GLboolean, 4> color_mask = { GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE };
    GLboolean depth_mask = GL_TRUE;
    glsafe(glGetBooleanv(GL_COLOR_WRITEMASK, color_mask.data()));
    glsafe(glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask));
    // it would push the boxes back, past what they hold
    const bool polygon_offset = glIsEnabled(GL_POLYGON_OFFSET_FILL);

    auto group_first = [&queries](size_t group) { return group == 0 ? size_t(0) : static_cast<size_t>(queries.group_ends[group - 1]); };
    for (size_t step = 0; step + 1 < steps.size(); ++step) {
        if (steps[step] == steps[step + 1])
            continue;
        glsafe(glUseProgram(m_shader_id));
        glsafe(glBindVertexArray(m_vao_id));
        glsafe(glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE));
        glsafe(glDepthMask(GL_FALSE));
        if (polygon_offset)
            glsafe(glDisable(GL_POLYGON_OFFSET_FILL));
        for (size_t group = steps[step]; group < steps[step + 1]; ++group) {
            glsafe(glBeginQuery(m_query_target, queries.ids[group]));
            for (size_t i = group_first(group); i < queries.group_ends[group]; ++i)
                glsafe(glDrawElementsBaseVertex(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, nullptr, static_cast<GLint>(8 * queries.chunks[i])));
            glsafe(glEndQuery(m_query_target));
        }
        if (polygon_offset)
            glsafe(glEnable(GL_POLYGON_OFFSET_FILL));
        glsafe(glDepthMask(depth_mask));
        glsafe(glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]));
        glsafe(glBindVertexArray(params.vao_id));
        glsafe(glUseProgram(params.shader_id));

        for (size_t group = steps[step]; group < std::min(steps[step + 1], hidden_groups); ++group) {
            glsafe(glBeginConditionalRender(queries.ids[group], GL_QUERY_WAIT));
            for (size_t i = group_first(group); i < queries.group_ends[group]; ++i) {
                const std::array<size_t, 2> p = part(m_chunks[queries.chunks[i]]);
                params.draw(p[0], p[1] - p[0]);
            }
            glsafe(glEndConditionalRender());
        }
    }
}

size_t SegmentCulling::size_in_bytes_cpu() const
{
    size_t ret = STDVEC_MEMSIZE(m_chunks, SegmentChunk);
    for (const View& view : m_views) {
        ret += STDVEC_MEMSIZE(view.visible, uint8_t);
        for (const Queries& queries : view.queries)
            ret += STDVEC_MEMSIZE(queries.ids, unsigned int) + STDVEC_MEMSIZE(queries.chunks, uint32_t) + STDVEC_MEMSIZE(queries.group_ends, uint32_t);
    }
    return ret;
}

size_t SegmentCulling::size_in_bytes_gpu() const
{
    return m_chunks.empty() ? 0 : 8 * m_chunks.size() * sizeof(Vec3) + 36 * sizeof(uint16_t);
}

#endif // ENABLE_OPENGL_ES

} // namespace libvgcode
