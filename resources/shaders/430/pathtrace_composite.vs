#version 430

uniform mat4 view_model_matrix;
uniform mat4 projection_matrix;

in vec3 v_position;
in vec2 v_tex_coord;

out vec2 v_uv;

void main()
{
    // Flip V so row 0 of the path-traced image maps to the top of the viewport with standard
    // front-face winding (no negative Y scale inversion needed).
    v_uv = vec2(v_tex_coord.x, 1.0 - v_tex_coord.y);
    gl_Position = projection_matrix * view_model_matrix * vec4(v_position, 1.0);
}
