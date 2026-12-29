#version 140

uniform bool ban_light;
uniform vec4 uniform_color;
uniform float emission_factor;

// ORCA: a thumbnail is small and is shown over any background, so a translucent filament keeps at
// least this opacity in it, or a clear one would leave it nearly empty. An opaque one stays opaque.
// thumbnail_opacity() in 3DScene.cpp is the same rule, keep the two in step.
const float MIN_OPACITY = 0.2;

// x = tainted, y = specular;
in vec2 intensity;
//varying float drop;
in vec4 world_pos;

out vec4 out_color;

void main()
{
    if (world_pos.z < 0.0)
        discard;
    if(ban_light){
       out_color = uniform_color;
    } else{
       out_color = vec4(vec3(intensity.y) + uniform_color.rgb * (intensity.x + emission_factor), mix(MIN_OPACITY, 1.0, uniform_color.a));
    }
}
