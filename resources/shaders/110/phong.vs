#version 110

const vec3 ZERO = vec3(0.0, 0.0, 0.0);

struct SlopeDetection
{
    bool actived;
    float normal_z;
    mat3 volume_world_normal_matrix;
    vec3 up_direction;
};

uniform mat4 view_model_matrix;
uniform mat4 projection_matrix;
uniform mat3 view_normal_matrix;
uniform mat4 volume_world_matrix;
uniform SlopeDetection slope;

// Clipping plane, x = min z, y = max z. Used by the FFF and SLA previews to clip with a top / bottom plane.
uniform vec2 z_range;
// Clipping plane - general orientation. Used by the SLA gizmo.
uniform vec4 clipping_plane;
// Color clip plane - general orientation. Used by the cut gizmo.
uniform vec4 color_clip_plane;
// Color clip cylinder - the cut gizmo's concentric mode. xyz = axis direction (world,
// normalized), w = radius; a distance below the radius takes the first clip color.
uniform vec3 color_clip_cylinder_center;
uniform vec4 color_clip_cylinder_axis_radius;

attribute vec3 v_position;
attribute vec3 v_normal;

varying vec3 clipping_planes_dots;
varying float color_clip_plane_dot;
varying float color_clip_cylinder_dist;

varying vec4 world_pos;
varying float world_normal_z;
varying vec3 eye_normal;
varying vec3 eye_position;

void main()
{
    // First transform the normal into camera space and normalize the result.
    eye_normal = normalize(view_normal_matrix * v_normal);

    vec4 position = view_model_matrix * vec4(v_position, 1.0);
    eye_position = position.xyz;

    // Point in homogenous coordinates.
    world_pos = volume_world_matrix * vec4(v_position, 1.0);

    // dot product of world normal with up direction, used for slope shading
    world_normal_z = slope.actived ? dot(normalize(slope.volume_world_normal_matrix * v_normal), slope.up_direction) : 0.0;

    gl_Position = projection_matrix * position;
    // Fill in the scalars for fragment shader clipping. Fragments with any of these components lower than zero are discarded.
    clipping_planes_dots = vec3(dot(world_pos, clipping_plane), world_pos.z - z_range.x, z_range.y - world_pos.z);
    color_clip_plane_dot = dot(world_pos, color_clip_plane);
    vec3 color_clip_cylinder_rel = world_pos.xyz - color_clip_cylinder_center;
    vec3 color_clip_cylinder_perp = color_clip_cylinder_rel
        - color_clip_cylinder_axis_radius.xyz * dot(color_clip_cylinder_rel, color_clip_cylinder_axis_radius.xyz);
    color_clip_cylinder_dist = length(color_clip_cylinder_perp) - color_clip_cylinder_axis_radius.w;
}
