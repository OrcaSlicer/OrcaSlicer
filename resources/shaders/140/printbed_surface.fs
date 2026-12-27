#version 140

// ORCA: realistic view - the bed drawn as a textured build sheet. A procedural height field, anchored to the
// plate, tilts the normal of each fragment of its top faces, and the sheet is lit by the lights phong.fs lights
// the objects with. Each layer of grain fades out where its cells shrink to a few pixels across, so from afar the
// sheet turns smooth rather than shimmering. Seen at a grazing angle, the sheet is shaded at several points along
// the view and averaged, as anisotropic filtering does a texture, and the grain shows its depth: the slopes facing
// away lie darker behind the bumps, and the sheet's sheen breaks into streaks.

const vec3 WHITE = vec3(1.0, 1.0, 1.0);

#define INTENSITY_CORRECTION 0.6
// normalized values for (-0.6/1.31, 0.6/1.31, 1./1.31)
const vec3 LIGHT_TOP_DIR = vec3(-0.4574957, 0.4574957, 0.7624929);
#define LIGHT_TOP_DIFFUSE    (0.85 * INTENSITY_CORRECTION)
// normalized values for (1./1.43, 0.2/1.43, 1./1.43)
const vec3 LIGHT_FRONT_DIR = vec3(0.6985074, 0.1397015, 0.6985074);
#define LIGHT_FRONT_DIFFUSE  (0.35 * INTENSITY_CORRECTION)
#define INTENSITY_AMBIENT    0.25

// The sheet is darker than the bed it lies on.
#define SHEET_TONE      0.7
// A broad, faint sheen, which the grain breaks up into glints.
#define SHEEN_SPECULAR  0.16
#define SHEEN_SHININESS 14.0
// Cell sizes in mm: the grain, a finer grain over it, and the faint blotches of the sheet's tone.
#define GRAIN_COARSE    0.9
#define GRAIN_FINE      0.375
#define MOTTLE          12.0
// How steep the grain is, and how much lighter its tops and the blotches are.
#define GRAIN_SLOPE     0.55
#define GRAIN_TONE      0.45
#define MOTTLE_TONE     0.10
// At a grazing angle: the reflection of the room the sheet takes on, and how much darker the hidden slopes are.
#define GRAZING_SHEEN   0.35
#define GRAZING_DEPTH   0.6
// The most points a fragment is shaded at, along the view.
#define MAX_TAPS        8

struct PrintVolumeDetection
{
    // 0 = rectangle, 1 = circle, anything else = none
    int type;
    // type = 0 (rectangle): x = min.x, y = min.y, z = max.x, w = max.y
    // type = 1 (circle): x = center.x, y = center.y, z = radius
    vec4 xy_data;
};

uniform vec4 uniform_color;
// The area every nozzle reaches, on a printer with several; the rest is lighter, as on the bed (hotbed.fs).
uniform PrintVolumeDetection print_volume;
// World to eye space rotation, for the normals.
uniform mat3 view_normal_matrix;
// The corner of the plate the grain is anchored to, so it moves with the plate.
uniform vec2 surface_origin;
// Whether the faces drawn are those the sheet covers, which take the grain, or the rest of the bed.
uniform bool grain;
// Static shadows light the scene from their fixed light, in eye space.
uniform bool use_static_light;
uniform vec3 static_light_dir;

in vec2 world_xy;
in vec3 world_normal;
in vec3 eye_position;

out vec4 out_color;

// A pseudo random point of [0, 1)^2 for each cell corner, from fract() alone, as sin() loses precision on some GPUs.
vec2 cell_hash(vec2 cell)
{
    vec3 q = fract(cell.xyx * vec3(0.1239, 0.1427, 0.1061));
    q += dot(q, q.yzx + 27.71);
    return fract(vec2(q.x + q.y, q.y + q.z) * q.zx);
}

// Gradient noise of p in x, about [-0.7, 0.7], and its derivatives in yz. The quintic fade keeps the derivatives
// continuous across cells.
vec3 grain_noise(vec2 p)
{
    vec2 i = floor(p);
    vec2 f = p - i;
    vec2 u  = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    vec2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    vec2 ga = cell_hash(i) * 2.0 - 1.0;
    vec2 gb = cell_hash(i + vec2(1.0, 0.0)) * 2.0 - 1.0;
    vec2 gc = cell_hash(i + vec2(0.0, 1.0)) * 2.0 - 1.0;
    vec2 gd = cell_hash(i + vec2(1.0, 1.0)) * 2.0 - 1.0;
    float va = dot(ga, f);
    float vb = dot(gb, f - vec2(1.0, 0.0));
    float vc = dot(gc, f - vec2(0.0, 1.0));
    float vd = dot(gd, f - vec2(1.0, 1.0));
    float k = va - vb - vc + vd;
    float value = va + u.x * (vb - va) + u.y * (vc - va) + u.x * u.y * k;
    vec2 grad = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.x * u.y * (ga - gb - gc + gd)
              + du * (vec2(vb - va, vc - va) + u.yx * k);
    return vec3(value, grad);
}

// The share of a layer of cells of the given size that stays: it fades out as its cells shrink from five samples
// to two, below which it would only shimmer. footprint is the mm between two samples.
float layer_share(float footprint, float cell)
{
    return 1.0 - smoothstep(0.2, 0.45, footprint / cell);
}

// The sheet of the given color, where the grain gives it this eye space normal and raises it by height.
// facing is how squarely the view meets the sheet, 1 from straight above, 0 along it.
vec3 shade(vec3 color, vec3 normal, float height, vec3 view_dir, vec3 light_dir, vec3 up_dir, float facing)
{
    float diffuse = INTENSITY_AMBIENT + LIGHT_TOP_DIFFUSE * max(dot(normal, light_dir), 0.0)
                  + LIGHT_FRONT_DIFFUSE * max(dot(normal, LIGHT_FRONT_DIR), 0.0);
    float specular = SHEEN_SPECULAR * pow(max(dot(normal, normalize(light_dir + view_dir)), 0.0), SHEEN_SHININESS);
    // Toward grazing, the sheet reflects more of the room, as any surface does: the bumps tilting up catch its
    // bright upper part, those tilting down its dark floor.
    float sky = smoothstep(-0.1, 0.5, dot(reflect(-view_dir, normal), up_dir));
    specular += GRAZING_SHEEN * pow(1.0 - facing, 5.0) * sky;
    // A slope facing away from the view lies behind the bump in front of it.
    float hidden = 1.0 - smoothstep(-0.15, 0.25, dot(normal, view_dir));
    return (color * (1.0 + GRAIN_TONE * height) * diffuse + vec3(specular)) * (1.0 - GRAZING_DEPTH * hidden);
}

bool outside_print_volume(vec2 pos)
{
    if (print_volume.type == 0)
        return any(lessThan(pos, print_volume.xy_data.xy)) || any(greaterThan(pos, print_volume.xy_data.zw));
    if (print_volume.type == 1)
        return distance(pos, print_volume.xy_data.xy) > print_volume.xy_data.z;
    return false;
}

void main()
{
    vec3 base_normal = normalize(world_normal);
    // The grain covers the faces of the sheet looking up; its edges and the rest of the bed stay smooth.
    float top = grain ? smoothstep(0.9, 0.99, base_normal.z) : 0.0;

    vec2 p = world_xy - surface_origin;
    // A pixel covers an ellipse of the plate, which stretches along the view as the view turns to grazing. The grain
    // fades by the ellipse's short axis, and the pixel is shaded at taps spread along its long axis, so the grain keeps
    // its contrast across the view without shimmering along it.
    vec2 dx = dFdx(p);
    vec2 dy = dFdy(p);
    float lx = length(dx);
    float ly = length(dy);
    vec2 major = (lx > ly) ? dx : dy;
    float major_len = max(max(lx, ly), 1e-6);
    float minor_len = max(abs(dx.x * dy.y - dx.y * dy.x) / major_len, 1e-6);
    int taps = int(clamp(ceil(major_len / minor_len), 1.0, float(MAX_TAPS)));
    float footprint = max(minor_len, major_len / float(taps));
    float coarse_share = top * layer_share(footprint, GRAIN_COARSE);
    float fine_share   = top * 0.5 * layer_share(footprint, GRAIN_FINE);
    float mottle = top * grain_noise(p / MOTTLE + vec2(-5.3, 23.1)).x;

    vec3 color = uniform_color.rgb * SHEET_TONE * (1.0 + MOTTLE_TONE * mottle);
    if (outside_print_volume(world_xy))
        color = mix(color, WHITE, 0.3333);

    vec3 view_dir = normalize(-eye_position);
    vec3 light_dir = use_static_light ? static_light_dir : LIGHT_TOP_DIR;
    vec3 up_dir = view_normal_matrix * vec3(0.0, 0.0, 1.0);
    float facing = clamp(dot(view_normal_matrix * base_normal, view_dir), 0.0, 1.0);

    vec3 lit = vec3(0.0);
    for (int i = 0; i < MAX_TAPS; ++i) {
        if (i >= taps)
            break;
        vec2 q = p + major * ((float(i) + 0.5) / float(taps) - 0.5);
        vec3 coarse = grain_noise(q / GRAIN_COARSE);
        vec3 fine   = grain_noise(q / GRAIN_FINE + vec2(37.2, 11.9));
        float height = coarse_share * coarse.x + fine_share * fine.x;
        vec2 slope = GRAIN_SLOPE * (coarse_share * coarse.yz + fine_share * fine.yz);
        vec3 normal = normalize(view_normal_matrix * (base_normal + vec3(-slope, 0.0)));
        lit += shade(color, normal, height, view_dir, light_dir, up_dir, facing);
    }

    out_color = vec4(clamp(lit / float(taps), 0.0, 1.0), uniform_color.a);
}
