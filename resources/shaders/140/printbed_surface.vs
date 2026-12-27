#version 140

uniform mat4 view_model_matrix;
uniform mat4 projection_matrix;
uniform mat4 volume_world_matrix;

in vec3 v_position;
in vec3 v_normal;

out vec2 world_xy;
out vec3 world_normal;
out vec3 eye_position;

void main()
{
    world_xy = (volume_world_matrix * vec4(v_position, 1.0)).xy;
    // The bed is only ever moved, never turned or scaled, so its normals keep their direction.
    world_normal = (volume_world_matrix * vec4(v_normal, 0.0)).xyz;
    vec4 position = view_model_matrix * vec4(v_position, 1.0);
    eye_position = position.xyz;
    gl_Position = projection_matrix * position;
}
