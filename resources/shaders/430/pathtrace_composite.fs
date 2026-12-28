#version 430

uniform sampler2D tex;
uniform vec2 u_active_size;
uniform vec2 u_tex_extent;
uniform int u_use_bicubic;
uniform float u_color_scale;

in vec2 v_uv;

out vec4 out_color;

vec4 sample_catmull_rom_5tap(vec2 texel_pos, vec2 inv_extent, vec2 uv_min, vec2 uv_max)
{
    vec2 tc = floor(texel_pos - 0.5) + 0.5;
    vec2 f = texel_pos - tc;
    vec2 f2 = f * f;

    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f2 * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f2 * (-0.5 + 0.5 * f);

    vec2 w12 = w1 + w2;
    vec2 offset12 = w2 / max(w12, vec2(1e-5));

    vec2 tc0  = clamp((tc - 1.0) * inv_extent, uv_min, uv_max);
    vec2 tc12 = clamp((tc + offset12) * inv_extent, uv_min, uv_max);
    vec2 tc3  = clamp((tc + 2.0) * inv_extent, uv_min, uv_max);

    float wt0 = w12.x * w0.y;
    float wt1 = w0.x  * w12.y;
    float wt2 = w12.x * w12.y;
    float wt3 = w3.x  * w12.y;
    float wt4 = w12.x * w3.y;

    vec4 sum = texture(tex, vec2(tc12.x, tc0.y))  * wt0
             + texture(tex, vec2(tc0.x,  tc12.y)) * wt1
             + texture(tex, vec2(tc12.x, tc12.y)) * wt2
             + texture(tex, vec2(tc3.x,  tc12.y)) * wt3
             + texture(tex, vec2(tc12.x, tc3.y))  * wt4;

    vec4 c = sum / (wt0 + wt1 + wt2 + wt3 + wt4);
    c.a = clamp(c.a, 0.0, 1.0);
    // Keep premultiplied RGB within [0, alpha] after negative-lobe Catmull-Rom filtering.
    c.rgb = clamp(c.rgb, vec3(0.0), vec3(c.a));
    return c;
}

void main()
{
    vec2 inv_extent = 1.0 / max(u_tex_extent, vec2(1.0));
    vec2 active_size = max(u_active_size, vec2(1.0));
    vec2 uv_min = vec2(0.5) * inv_extent;
    vec2 uv_max = max(active_size - vec2(0.5), vec2(0.5)) * inv_extent;
    vec2 texel_pos = v_uv * active_size;

    vec4 c = (u_use_bicubic != 0)
        ? sample_catmull_rom_5tap(texel_pos, inv_extent, uv_min, uv_max)
        : texture(tex, clamp(texel_pos * inv_extent, uv_min, uv_max));

    out_color = vec4(c.rgb * u_color_scale, c.a);
}
