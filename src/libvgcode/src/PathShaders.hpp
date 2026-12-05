#pragma once

// Diamond-prism construction adapted from Snapmaker Orca v2.4.1 gpu_path.vs,
// AGPL-3.0-or-later. Porca supplies its existing palettes, layer treatment,
// tone, transparency, section cuts and studio-lighting fragment programs.
#include <cstddef>
#include <string>

namespace libvgcode {

inline const char* path_vertex_shader()
{
    return R"GLSL(#version 150
uniform mat4 view_matrix;
uniform mat4 projection_matrix;
uniform vec3 camera_position;
uniform samplerBuffer position_tex;
uniform samplerBuffer height_width_angle_tex;
uniform samplerBuffer color_tex;
uniform usamplerBuffer segment_index_tex;
uniform int first_instance;
uniform int instances_count;
uniform int segments_per_instance;
uniform bool reverse_order;
uniform ivec2 boundary_nodes;
uniform vec4 boundary_position_a, boundary_position_b;
uniform ivec2 lit_layers;
uniform int grey_below_layer;
uniform float dim_brightness;
uniform int kept_vertex;
uniform vec3 light_top_dir;
#ifdef OPAQUE_FAST_PATH
const float gloss_strength = 0.0;
#else
uniform float gloss_strength;
#endif
uniform vec4 clipping_plane;
out vec3 world_position;
flat out int segment_id;
flat out ivec4 path_nodes;
flat out float alpha;
#ifndef DEPTH_ONLY
out vec3 color, color_direct, shadow_normal, cut_color_direct;
#endif
vec4 path_dimensions(int id) {
    return texelFetch(height_width_angle_tex, id);
}
vec4 path_position(int id) {
    vec4 p = id == boundary_nodes.x ? boundary_position_a : id == boundary_nodes.y ? boundary_position_b : texelFetch(position_tex, id);
    p.z -= path_dimensions(path_nodes.y).z;
    return p;
}
vec3 decode_color(vec3 c, int id, int layer) {
    vec3 rgb = round(255.0 * c);
    if (id != kept_vertex && layer != lit_layers.x && layer != lit_layers.y) {
        if (dim_brightness >= 0.0) rgb = floor(rgb * dim_brightness);
        else if (layer < grey_below_layer) rgb = vec3(64.0);
    }
    return rgb / 255.0;
}
float diffuse_light(vec3 n) {
    return 0.48 * max(dot(n, light_top_dir), 0.0) + 0.12 * max(dot(n, vec3(0.6985074, 0.1397015, 0.6985074)), 0.0);
}
float direct_light(vec3 p, vec3 n) {
    return diffuse_light(n) + 0.15 * pow(max(dot(-normalize(p), reflect(-light_top_dir, n)), 0.0), 20.0);
}
void main() {
    int segment = gl_InstanceID * segments_per_instance + gl_VertexID / 10;
    if (segment >= instances_count) { gl_Position = vec4(2.0, 2.0, 2.0, 1.0); return; }
    int vertex = gl_VertexID % 10;
    int instance = first_instance + (reverse_order ? instances_count - 1 - segment : segment);
    path_nodes = ivec4(texelFetch(segment_index_tex, instance));
    segment_id = path_nodes.x;
    vec4 pa = path_position(path_nodes.x), pb = path_position(path_nodes.y);
    vec3 line = pb.xyz - pa.xyz;
    float line_length = length(line);
    vec3 dir = line_length < 1e-6 ? vec3(1.0, 0.0, 0.0) : line / line_length;
    vec3 right = vec3(dir.y, -dir.x, 0.0);
    if (dot(right, right) < 1e-8) right = cross(vec3(1.0, 0.0, 0.0), dir);
    right = normalize(right);
    vec3 up = normalize(cross(right, dir));
    bool start = vertex < 4 || vertex > 7;
    int id = start ? path_nodes.x : path_nodes.y;
    vec3 center = start ? pa.xyz : pb.xyz;
    vec4 dimensions = path_dimensions(path_nodes.y);
    vec3 d_up = 0.5 * dimensions.x * up, d_right = 0.5 * dimensions.y * right;
    int corner = vertex % 4;
    vec3 normal = corner == 0 ? up : corner == 1 ? right : corner == 2 ? -up : -right;
    vec3 position = center + (corner == 0 ? d_up : corner == 1 ? d_right : corner == 2 ? -d_up : -d_right);
    if (vertex > 7) {
        // The previous segment's side closes the outside of a connected turn.
        // At a free end, fold the fill into the start cap.
        vec3 prev_dir = path_nodes.z < 0 || path_nodes.x == boundary_nodes.x ? dir : pa.xyz - path_position(path_nodes.z).xyz;
        prev_dir = dot(prev_dir, prev_dir) > 1e-12 ? normalize(prev_dir) : dir;
        vec3 prev_right = vec3(prev_dir.y, -prev_dir.x, 0.0);
        prev_right = dot(prev_right, prev_right) > 1e-8 ? normalize(prev_right) : right;
        normal = vertex == 8 ? -prev_right : prev_right;
        position = pa.xyz + 0.5 * dimensions.y * normal;
    }
    world_position = position;
    vec3 eye = (view_matrix * vec4(position, 1.0)).xyz;
    eye.z += dimensions.w;
    gl_Position = projection_matrix * vec4(eye, 1.0);
#ifdef OPAQUE_FAST_PATH
    alpha = 1.0;
#else
    alpha = texelFetch(color_tex, path_nodes.x).a;
    if (alpha < 1.0) {
        vec3 view_dir = normalize(center - camera_position);
        float path = 1.0 / max(abs(dot(view_dir, up)) / max(dimensions.x, 1e-6) + abs(dot(view_dir, right)) / max(dimensions.y, 1e-6), 1e-3);
        alpha = min(1.0 - pow(1.0 - alpha, min(path / 0.4, 16.0)), 0.999);
    }
#endif
#ifndef DEPTH_ONLY
    vec3 eye_normal = mat3(view_matrix) * normal;
    vec3 base = decode_color(texelFetch(color_tex, id).rgb, id, int(path_position(id).w));
    color = base * 0.35;
    color_direct = base * ((alpha < 1.0 || gloss_strength > 0.0) ? diffuse_light(eye_normal) : direct_light(eye, eye_normal));
    shadow_normal = eye_normal;
    vec3 cut_normal = mat3(view_matrix) * -clipping_plane.xyz;
    cut_color_direct = base * ((alpha < 1.0 || gloss_strength > 0.0) ? diffuse_light(cut_normal) : direct_light(eye, cut_normal));
#endif
}
)GLSL";
}

inline void replace_path_shader_text(std::string& source, const std::string& before, const std::string& after)
{
    size_t at = 0;
    while ((at = source.find(before, at)) != std::string::npos) {
        source.replace(at, before.size(), after);
        at += after.size();
    }
}

inline std::string path_fragment_shader(const char* existing)
{
    std::string source(existing);
    // Reuse Porca's section caps, OIT and lighting against explicit endpoints,
    // rather than assuming that a segment's endpoints are adjacent table rows.
    replace_path_shader_text(source, "segment_id + 1", "path_nodes.y");
    replace_path_shader_text(source, "texelFetch(position_tex, segment_id)", "path_position(path_nodes.x)");
    replace_path_shader_text(source, "texelFetch(position_tex, path_nodes.y)", "path_position(path_nodes.y)");
    replace_path_shader_text(source, "texelFetch(height_width_angle_tex, segment_id)", "path_dimensions(path_nodes.y)");
    replace_path_shader_text(source, "texelFetch(height_width_angle_tex, path_nodes.y)", "path_dimensions(path_nodes.y)");
    const size_t joint_start = source.find("bool beyond_joint(");
    const size_t joint_end = source.find("void main()", joint_start);
    source.replace(joint_start, joint_end - joint_start, R"GLSL(bool beyond_joint(int id, vec3 pos, vec3 line_dir, int step) {
    int other = step < 0 ? path_nodes.z : path_nodes.w;
    if (other < 0 || id == boundary_nodes.x || id == boundary_nodes.y) return false;
    vec3 dir = float(step) * (path_position(other).xyz - pos);
    vec3 n = dot(dir, dir) > 1e-8 ? normalize(dir) + line_dir : vec3(0.0);
    return dot(n, n) > 1e-4 && float(step) * dot(normalize(n), world_position - pos) > 0.02;
}
)GLSL");
    // Declarations must follow the existing sampler declarations.
    const size_t main = source.find("float shadow_shade(");
    source.insert(main, R"GLSL(flat in ivec4 path_nodes;
uniform ivec2 boundary_nodes;
uniform vec4 boundary_position_a, boundary_position_b;
vec4 path_dimensions(int id) {
    return texelFetch(height_width_angle_tex, id);
}
vec4 path_position(int id) {
    vec4 p = id == boundary_nodes.x ? boundary_position_a : id == boundary_nodes.y ? boundary_position_b : texelFetch(position_tex, id);
    p.z -= path_dimensions(path_nodes.y).z;
    return p;
}
)GLSL");
    return source;
}

} // namespace libvgcode
