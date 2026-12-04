#version 140

uniform vec4 uniform_color;
uniform float emission_factor;

// x = tainted, y = specular;
in vec2 intensity;
in vec4 clipping_box_dots;

out vec4 out_color;

void main()
{
    if (any(lessThan(clipping_box_dots, vec4(0.0))))
        discard;
    out_color = vec4(vec3(intensity.y) + uniform_color.rgb * (intensity.x + emission_factor), uniform_color.a);
}
