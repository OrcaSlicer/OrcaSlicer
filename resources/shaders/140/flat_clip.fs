#version 140

const vec3 ZERO = vec3(0.0, 0.0, 0.0);

uniform vec4 uniform_color;

in vec3 clipping_planes_dots;
in vec4 clipping_box_dots;

out vec4 out_color;

void main()
{
    if (any(lessThan(clipping_planes_dots, ZERO)) || any(lessThan(clipping_box_dots, vec4(0.0))))
        discard;

    out_color = uniform_color;
}
