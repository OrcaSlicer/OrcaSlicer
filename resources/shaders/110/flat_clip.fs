#version 110

const vec3 ZERO = vec3(0.0, 0.0, 0.0);

uniform vec4 uniform_color;

varying vec3 clipping_planes_dots;
varying vec4 clipping_box_dots;

void main()
{
    if (any(lessThan(clipping_planes_dots, ZERO)) || any(lessThan(clipping_box_dots, vec4(0.0))))
        discard;

    gl_FragColor = uniform_color;
}
