#version 110

uniform bool ban_light;
uniform vec4 uniform_color;
uniform float emission_factor;

// ORCA: a thumbnail is small and is shown over any background, so a translucent filament keeps at
// least this opacity in it, or a clear one would leave it nearly empty. An opaque one stays opaque.
// thumbnail_opacity() in 3DScene.cpp is the same rule, keep the two in step.
const float MIN_OPACITY = 0.2;

// x = tainted, y = specular;
varying vec2 intensity;
//varying float drop;
varying vec4 world_pos;

void main()
{
    if (world_pos.z < 0.0)
        discard;
    if(ban_light){
       gl_FragColor = uniform_color;
    } else{
       gl_FragColor = vec4(vec3(intensity.y) + uniform_color.rgb * (intensity.x + emission_factor), mix(MIN_OPACITY, 1.0, uniform_color.a));
    }
}
