#version 140

const vec3 ZERO = vec3(0.0, 0.0, 0.0);
// ORCA: the color the overhangs are marked with
uniform vec3 overhang_color;
const vec3 LightBlue = vec3(0.73, 1.0, 1.0);
const float EPSILON = 0.0001;

#define INTENSITY_CORRECTION 0.6
#define PHONG_BRIGHTNESS     1.0

// normalized values for (-0.6/1.31, 0.6/1.31, 1./1.31)
const vec3 LIGHT_TOP_DIR = vec3(-0.4574957, 0.4574957, 0.7624929);
#define LIGHT_TOP_DIFFUSE    (0.85 * INTENSITY_CORRECTION)   
#define LIGHT_TOP_SPECULAR   (0.35 * INTENSITY_CORRECTION)   
#define LIGHT_TOP_SHININESS  32.0                           

// normalized values for (1./1.43, 0.2/1.43, 1./1.43)
const vec3 LIGHT_FRONT_DIR = vec3(0.6985074, 0.1397015, 0.6985074);
#define LIGHT_FRONT_DIFFUSE  (0.35 * INTENSITY_CORRECTION)   
#define LIGHT_FRONT_SPECULAR (0.12 * INTENSITY_CORRECTION)   
#define LIGHT_FRONT_SHININESS 16.0                           

#define INTENSITY_AMBIENT    0.25                            
#define WINDOW_REFLECTION_INTENSITY 0.30                    

struct PrintVolumeDetection
{
    // 0 = rectangle, 1 = circle, 2 = custom, 3 = invalid
    int type;
    // type = 0 (rectangle):
    // x = min.x, y = min.y, z = max.x, w = max.y
    // type = 1 (circle):
    // x = center.x, y = center.y, z = radius
    vec4 xy_data;
    // x = min z, y = max z
    vec2 z_data;
};

struct SlopeDetection
{
    bool actived;
    float normal_z;
    mat3 volume_world_normal_matrix;
    vec3 up_direction;
};

uniform vec4 uniform_color;
uniform bool use_color_clip_plane;
uniform bool use_color_clip_cylinder;
uniform vec4 uniform_color_clip_plane_1;
uniform vec4 uniform_color_clip_plane_2;
uniform SlopeDetection slope;

// ORCA: a part of a translucent filament, drawn as its print would show in premultiplied color, see
// GLVolumeCollection::render(). It catches a highlight only with translucent_gloss, in realistic view.
uniform bool translucent_filament;
uniform bool translucent_gloss;

uniform PrintVolumeDetection print_volume;

uniform bool enable_ssao;
// 1 = the Design tab's studio lighting (studio_shade below); 0 = the two-light model above, which
// every other canvas keeps. world_up_eye is world +Z in eye space, for the hemisphere ambient.
uniform int lighting_model;
uniform vec3 world_up_eye;

// Depth-based shadow map (object-on-object and self shadows). shadow_intensity == 0 disables it.
uniform sampler2D shadow_map;
uniform mat4 shadow_light_vp;
uniform float shadow_intensity;
uniform float shadow_map_texel;
// ORCA: realistic view - static shadows also light the scene from their fixed light.
uniform bool use_static_light;
uniform vec3 static_light_dir;
vec3 top_light_dir() { return use_static_light ? static_light_dir : LIGHT_TOP_DIR; }

// ORCA: realistic view - a studio environment reflected on the objects. env_map is an equirectangular
// (latitude-longitude) image with world +Z at its top row; env_view_to_world turns eye-space directions
// into world ones, so the environment stays fixed in the scene while the camera turns.
uniform sampler2D env_map;
uniform bool use_env_map;
uniform mat3 env_view_to_world;
// An orthographic camera's view rays are parallel, along eye-space +Z, so a flat face reflects one direction.
uniform bool env_ortho;
// Share of the reflection facing the surface and at grazing angles, as glossy plastic.
#define ENV_REFLECTANCE         0.18
#define ENV_REFLECTANCE_GRAZING 0.75
// Widens the footprint the mip level is chosen for, blurring the reflection a little as on a glossy rather
// than a mirror finish.
#define ENV_BLUR                2.0

in vec3 clipping_planes_dots;
in float color_clip_plane_dot;
in float color_clip_cylinder_dist;

in vec4 world_pos;
in float world_normal_z;
in vec3 eye_normal;
in vec3 eye_position;

// ORCA: the view ray crosses two shells of the part, the front and the back one, of two 0.45 mm walls each,
// longer at grazing angles, and the opacity of the filament is that of 0.4 mm of it, as in the G-code preview.
vec4 translucent_filament_color(vec3 diffuse, float alpha, vec3 highlight, float cos_view)
{
    float a = 1.0 - pow(1.0 - alpha, 2.0 * 0.9 / 0.4 / max(cos_view, 0.25));
    return vec4(diffuse * a + highlight, a);
}

out vec4 out_color;

float compute_ssao_factor(vec3 normal, vec3 view_dir, vec3 eye_pos)
{
    vec3 normal_dx = dFdx(normal);
    vec3 normal_dy = dFdy(normal);
    float normal_variation = clamp(length(normal_dx) + length(normal_dy), 0.0, 1.0);

    float depth_gradient = clamp(length(vec2(dFdx(eye_pos.z), dFdy(eye_pos.z))) * 0.8, 0.0, 1.0);

    float cavity = clamp(normal_variation * 0.70 + depth_gradient * 0.60, 0.0, 1.0);
    float cavity_mask = smoothstep(0.25, 0.75, cavity);
    float ao_strength = pow(cavity, 1.15) * cavity_mask;
    return clamp(1.0 - ao_strength * 0.90, 0.25, 1.0);
}

float soft_circle(vec2 p, vec2 center, float radius, float blur)
{
    float dist = distance(p, center);
    return 1.0 - smoothstep(radius - blur, radius, dist);
}

vec3 compute_window_reflection(vec3 normal, vec3 view_dir)
{
    const vec3 LIGHT_TOP_DIR = vec3(-0.4574957, 0.4574957, 0.7624929);
    
    vec3 light_dir = normalize(LIGHT_TOP_DIR);
    vec3 reflect_light = normalize(reflect(-light_dir, normal));
    
    // UV coordinates for the reflection
    vec2 uv = (reflect_light.xy / (1.0 + max(reflect_light.z, 0.3))) * 2.2;
    
    vec2 grad = fwidth(uv) * 0.8;
    float blur = 0.12 + grad.x * 1.5;
    
    // === CIRCULAR WINDOW (porthole style) ===
    // Single round window, no bars
    vec2 window_center = vec2(0.0, 0.0);
    float window_radius = 0.5;  // Radius of the circular window
    
    float window_light = soft_circle(uv, window_center, window_radius, blur);
    
    // No bars - just pure circular glass
    float bars = 1.0;
    

    float fresnel = pow(1.0 - max(dot(normal, view_dir), 0.0), 1.2);
    float facing = smoothstep(-0.4, 0.6, reflect_light.z);
    

    float intensity = window_light * bars * (0.15 + 0.15 * fresnel) * facing;
    intensity = clamp(intensity, 0.0, 0.25);

    return vec3(intensity);
}

// rgb = the environment reflected by the surface, a = the share of the light it reflects, which the
// diffuse color gives up.
vec4 env_reflection(vec3 normal, vec3 view_dir)
{
    vec3 r = normalize(env_view_to_world * reflect(-view_dir, normal));
    // atan(0, 0) is undefined: straight up or down, any longitude is the same point of the map.
    float lon = (abs(r.x) + abs(r.y) > 1e-6) ? atan(r.y, r.x) : 0.0;
    vec2 uv = vec2(lon * 0.15915494 + 0.5, acos(clamp(r.z, -1.0, 1.0)) * 0.31830989);
    // The longitude jumps from 1 to 0 at the back of the map; derivatives taken across the jump would pick the
    // smallest mip level and draw a line there. Each one is taken instead of whichever of it and a longitude with
    // its jump on the opposite side changes less. All derivatives are taken before choosing, in uniform control flow.
    float u_alt = fract(uv.x + 0.5);
    vec2 dx = vec2(dFdx(uv.x), dFdx(uv.y));
    vec2 dy = vec2(dFdy(uv.x), dFdy(uv.y));
    float dx_alt = dFdx(u_alt);
    float dy_alt = dFdy(u_alt);
    if (abs(dx_alt) < abs(dx.x)) dx.x = dx_alt;
    if (abs(dy_alt) < abs(dy.x)) dy.x = dy_alt;
    // The map stretches a row toward the poles, where the longitude changes fast yet its texels hardly do.
    float stretch = sqrt(max(1.0 - r.z * r.z, 0.0));
    dx.x *= stretch;
    dy.x *= stretch;
    vec3 env = textureGrad(env_map, uv, dx * ENV_BLUR, dy * ENV_BLUR).rgb;
    // The back of a surface, seen where a mesh is open, reflects as its front does.
    float fresnel = pow(1.0 - min(abs(dot(normal, view_dir)), 1.0), 5.0);
    float k = mix(ENV_REFLECTANCE, ENV_REFLECTANCE_GRAZING, fresnel);
    return vec4(env * k, k);
}

// Returns a lighting multiplier in [1 - shadow_intensity, 1]: < 1 where the fragment is
// occluded from the light in the shadow map. 3x3 PCF softens the edges.
float shadow_shade()
{
    if (shadow_intensity <= 0.0)
        return 1.0;

    vec4 lp = shadow_light_vp * world_pos;
    vec3 proj = lp.xyz / lp.w;
    proj = proj * 0.5 + 0.5;
    if (proj.z > 1.0)
        return 1.0;

    // Slope-scaled depth bias: larger where the surface grazes / faces away from the light. This
    // suppresses self-shadow acne without discarding real shadows cast by other objects onto
    // back-facing surfaces (e.g. the shaded back/tip of a cone sitting inside a larger shadow).
    float NdotL = dot(normalize(eye_normal), top_light_dir());
    float bias = mix(0.0004, 0.004, clamp(1.0 - NdotL, 0.0, 1.0));
    // 5x5 PCF: softens shadow edges into a smooth penumbra and blurs residual facet acne.
    float sum = 0.0;
    for (int x = -2; x <= 2; ++x) {
        for (int y = -2; y <= 2; ++y) {
            float closest = texture(shadow_map, proj.xy + vec2(float(x), float(y)) * shadow_map_texel).r;
            sum += (proj.z - bias > closest) ? 1.0 : 0.0;
        }
    }
    return 1.0 - shadow_intensity * (sum / 25.0);
}

// Studio lighting for the Design tab. The default model lights every face from near the camera,
// so the sides of a part come out in nearly the same tone and its form is hard to read. This one
// separates faces by their orientation in the WORLD (a sky/ground hemisphere: up-facing faces
// cool and bright, down-facing ones warm and dark), keeps a strong key light from the upper left
// and a weak fill from the right, gives a plastic-like highlight, and darkens the base colour
// toward the silhouette while adding a faint sheen there, so curved faces read as round.
vec3 studio_shade(vec3 base, vec3 n, vec3 v)
{
    vec3 key  = normalize(vec3(-0.45, 0.60, 0.66));
    vec3 fill = normalize(vec3(0.70, -0.15, 0.70));
    float hemi = 0.5 + 0.5 * dot(n, normalize(world_up_eye));
    vec3 ambient = mix(vec3(0.16, 0.15, 0.14), vec3(0.40, 0.42, 0.46), hemi);
    float kd = max(dot(n, key), 0.0);
    float fd = max(dot(n, fill), 0.0);
    vec3 diffuse = ambient + vec3(0.60) * kd + vec3(0.20) * fd;
    float spec = 0.28 * pow(max(dot(n, normalize(key + v)), 0.0), 48.0)
               + 0.06 * pow(max(dot(n, normalize(fill + v)), 0.0), 24.0);
    float rim = pow(1.0 - clamp(dot(n, v), 0.0, 1.0), 3.0);
    return base * diffuse * (1.0 - 0.30 * rim) + vec3(spec + 0.08 * rim);
}

void main()
{
    if (any(lessThan(clipping_planes_dots, ZERO)))
        discard;

    vec4 color;
    if (use_color_clip_plane) {
        color.rgb = (color_clip_plane_dot < 0.0) ? uniform_color_clip_plane_1.rgb : uniform_color_clip_plane_2.rgb;
        color.a = uniform_color.a;
    }
    else if (use_color_clip_cylinder) {
        color.rgb = (color_clip_cylinder_dist < 0.0) ? uniform_color_clip_plane_1.rgb : uniform_color_clip_plane_2.rgb;
        color.a = uniform_color.a;
    }
    else
        color = uniform_color;

    if (slope.actived) {
         if(world_pos.z<0.1&&world_pos.z>-0.1)
         {
                color.rgb = LightBlue;
                color.a = 0.8;
         }
         else if( world_normal_z < slope.normal_z - EPSILON)
         {
            // ORCA optimized blend amount for overhang color
            color.rgb = color.rgb * 0.65 + overhang_color * 0.35;
            color.a = 1.0;
         }
    }

    vec3 pv_check_min = ZERO;
    vec3 pv_check_max = ZERO;
    if (print_volume.type == 0) {
        pv_check_min = world_pos.xyz - vec3(print_volume.xy_data.x, print_volume.xy_data.y, print_volume.z_data.x);
        pv_check_max = world_pos.xyz - vec3(print_volume.xy_data.z, print_volume.xy_data.w, print_volume.z_data.y);
    }
    else if (print_volume.type == 1) {
        float delta_radius = print_volume.xy_data.z - distance(world_pos.xy, print_volume.xy_data.xy);
        pv_check_min = vec3(delta_radius, 0.0, world_pos.z - print_volume.z_data.x);
        pv_check_max = vec3(0.0, 0.0, world_pos.z - print_volume.z_data.y);
    }
    color.rgb = (any(lessThan(pv_check_min, ZERO)) || any(greaterThan(pv_check_max, ZERO))) ? mix(color.rgb, ZERO, 0.3333) : color.rgb;

    vec3 normal = normalize(eye_normal);
    vec3 view_dir = normalize(-eye_position);

    float NdotL_top = max(dot(normal, top_light_dir()), 0.0);
    float diffuse = INTENSITY_AMBIENT + NdotL_top * LIGHT_TOP_DIFFUSE;
    vec3 half_top = normalize(top_light_dir() + view_dir);
    float specular = LIGHT_TOP_SPECULAR * pow(max(dot(normal, half_top), 0.0), LIGHT_TOP_SHININESS);

    float NdotL_front = max(dot(normal, LIGHT_FRONT_DIR), 0.0);
    diffuse += NdotL_front * LIGHT_FRONT_DIFFUSE;
    vec3 half_front = normalize(LIGHT_FRONT_DIR + view_dir);
    specular += LIGHT_FRONT_SPECULAR * pow(max(dot(normal, half_front), 0.0), LIGHT_FRONT_SHININESS);
    vec3 window_reflection = compute_window_reflection(normal, view_dir);
    // The environment map, when on, replaces the window reflection.
    vec3 reflection = window_reflection;
    float diffuse_share = 1.0;
    if (use_env_map) {
        vec4 env = env_reflection(normal, env_ortho ? vec3(0.0, 0.0, 1.0) : view_dir);
        reflection = env.rgb;
        diffuse_share = 1.0 - env.a;
    }

    // SSAO is applied in post-process pass. Keep base lighting unchanged here.

    float shade = shadow_shade();
    vec3 lit = (lighting_model == 1) ? studio_shade(color.rgb, normal, view_dir)
                                     : (vec3(specular) + reflection + color.rgb * diffuse * diffuse_share) * PHONG_BRIGHTNESS;

    if (translucent_filament)
        out_color = translucent_filament_color(clamp(color.rgb * diffuse * diffuse_share * PHONG_BRIGHTNESS * shade, vec3(0.0), vec3(1.0)), color.a,
                                               translucent_gloss ? (vec3(specular) + reflection) * PHONG_BRIGHTNESS * shade : ZERO,
                                               abs(dot(normal, view_dir)));
    else
        out_color = vec4(clamp(lit * shade, vec3(0.0), vec3(1.0)), color.a);
}